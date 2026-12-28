#!/usr/bin/env python3
"""Send good and bad updates to three virtual devices and check what each ends up running.

edge-2 is given an inference limit it cannot meet, to stand for a model that is too slow.
Writes results/update/<time>-<commit>.json. Needs media/sample.mp4.
"""
import datetime
import json
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from push_update import push

ROOT = Path(__file__).resolve().parent.parent
FILES = ["-p", "edge-update", "-f", "docker-compose.yml", "-f", "docker-compose.fleet.yml"]


def compose(*args, files=FILES):
    return subprocess.run(["docker", "compose", *files, *args], cwd=ROOT, text=True, check=True,
                          capture_output=True, timeout=1800).stdout


def fleet():
    return json.loads(compose("exec", "-T", "receiver", "cat", "/data/fleet.json"))


def wait(device, version, rolled_back, limit=120):
    start = time.time()
    state = None
    while time.time() - start < limit:
        try:
            state = fleet().get(device)
        except (subprocess.CalledProcessError, ValueError):
            pass
        if state and (state["state"], state["version"], state["rolled_back"]) == (
                "ok", version, rolled_back):
            return round(time.time() - start, 1)
        time.sleep(1)
    sys.exit(f"{device}: expected version {version}, rolled back {rolled_back}; got {state}\n"
             f"{compose('logs', '--tail', '40', device)}")


def main():
    if not (ROOT / "media" / "sample.mp4").exists():
        sys.exit("media/sample.mp4 is missing")
    commit = subprocess.check_output(["git", "rev-parse", "--short", "HEAD"], cwd=ROOT,
                                     text=True).strip()
    dirty = bool(subprocess.check_output(["git", "status", "--porcelain", "--untracked-files=no"],
                                         cwd=ROOT, text=True).strip())
    cases = []
    with tempfile.TemporaryDirectory() as tmp:
        # A third file only for this test: the strict limit on edge-2.
        strict = Path(tmp) / "strict.yml"
        strict.write_text('services:\n  edge-2:\n    environment:\n      UPDATE_MAX_INFER_MS: "1"\n')
        files = [*FILES, "--project-directory", str(ROOT), "-f", str(strict)]
        compose("down", "-v", files=files)
        try:
            compose("up", "-d", "--build", files=files)
            for device in ("edge-1", "edge-2", "edge-3"):
                wait(device, 0, 0)
            model_path = Path(tmp) / "model.onnx"
            compose("cp", "edge:/opt/models/yolox_nano.onnx", str(model_path))
            model = model_path.read_bytes()

            def case(name, device, version, expect_version, expect_rolled_back, **update):
                push(device, version, compose=FILES, **update)
                seconds = wait(device, expect_version, expect_rolled_back)
                print(f"{name}: {device} runs version {expect_version} after {seconds}s",
                      flush=True)
                cases.append({"case": name, "device": device, "sent": version,
                              "running": expect_version, "rolled_back": expect_rolled_back,
                              "seconds": seconds})

            case("good model and config", "edge-1", 1, 1, 0, threshold=0.5, model=model)
            case("damaged model file", "edge-1", 2, 1, 2, model=os.urandom(100_000))
            case("half of a model file", "edge-1", 3, 1, 3, model=model[:len(model) // 2])
            case("too slow", "edge-2", 1, 0, 1, model=model)

            push("edge-3", 1, model=model, compose=FILES)
            start = time.time()
            while "on trial" not in compose("logs", "edge-3"):
                if time.time() - start > 60:
                    sys.exit("edge-3 never started its trial")
                time.sleep(0.2)
            compose("kill", "edge-3")
            if "update committed" in compose("logs", "edge-3"):
                sys.exit("edge-3 finished its trial before it could be killed")
            compose("start", "edge-3")
            seconds = wait("edge-3", 0, 1)
            print(f"killed during trial: edge-3 runs version 0 after {seconds}s")
            cases.append({"case": "killed during trial", "device": "edge-3", "sent": 1,
                          "running": 0, "rolled_back": 1, "seconds": seconds})

            time.sleep(10)
            # "ok" right after a restart does not show that frames are processed again.
            final = {name: {k: d[k] for k in ("state", "version", "rolled_back", "frames")}
                     for name, d in fleet().items()}
            if any(d["state"] != "ok" or d["frames"] < 30 for d in final.values()):
                sys.exit(f"a device is not processing frames: {final}")
            edge_log = compose("logs", "--no-log-prefix", "edge", "edge-2", "edge-3")
            updates = [line for line in edge_log.splitlines() if "[edge] update" in line]
        finally:
            compose("down", "-v", files=files)
    result = {"commit": commit, "uncommitted_changes": dirty, "cases": cases, "final": final,
              "edge_log": updates}
    out = ROOT / "results" / "update"
    out.mkdir(parents=True, exist_ok=True)
    name = datetime.datetime.now().strftime("%Y%m%d-%H%M%S") + f"-{commit}.json"
    (out / name).write_text(json.dumps(result, indent=2) + "\n")
    print(out / name)


if __name__ == "__main__":
    main()
