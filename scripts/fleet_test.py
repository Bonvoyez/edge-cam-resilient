#!/usr/bin/env python3
"""Break three virtual devices in different ways and time how fast the receiver notices.

Writes results/fleet/<time>-<commit>.json. Needs media/sample.mp4.
"""
import datetime
import json
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
COMPOSE = ["docker", "compose", "-p", "edge-fleet", "-f", "docker-compose.yml",
           "-f", "docker-compose.fleet.yml"]
DEVICES = ["edge-1", "edge-2", "edge-3"]


def compose(*args):
    return subprocess.run([*COMPOSE, *args], cwd=ROOT, text=True, check=True,
                          capture_output=True, timeout=1800).stdout


def changes():
    """(unix time, device, state) for every state change the receiver logged."""
    found = []
    for line in compose("logs", "--no-log-prefix", "--timestamps", "receiver").splitlines():
        if "[fleet] " not in line:
            continue
        stamp, rest = line.split(" ", 1)
        fields = dict(part.split("=") for part in rest.split()[1:])
        when = datetime.datetime.fromisoformat(stamp[:19] + "+00:00").timestamp()
        when += float("0" + stamp[19:].rstrip("Z"))
        found.append((when, fields["device"], fields["state"]))
    return found


def expect(name, devices, state, action, limit=60):
    """Runs the action and returns seconds until each device is logged in the state."""
    before = len(changes())
    start = time.time()
    action()
    while time.time() - start < limit:
        seen = {d: t - start for t, d, s in changes()[before:] if s == state and d in devices}
        if len(seen) == len(devices):
            result = {d: round(seen[d], 1) for d in devices}
            print(f"{name}: {state} after {result}", flush=True)
            return {"fault": name, "state": state, "seconds": result}
        time.sleep(1)
    sys.exit(f"{name}: {devices} not {state} within {limit}s\n{compose('logs', 'receiver')}")


def main():
    if not (ROOT / "media" / "sample.mp4").exists():
        sys.exit("media/sample.mp4 is missing")
    commit = subprocess.check_output(["git", "rev-parse", "--short", "HEAD"], cwd=ROOT,
                                     text=True).strip()
    dirty = bool(subprocess.check_output(["git", "status", "--porcelain", "--untracked-files=no"],
                                         cwd=ROOT, text=True).strip())
    compose("down", "-v")
    steps = []
    try:
        steps.append(expect("start", DEVICES, "ok", lambda: compose("up", "-d", "--build"), 180))
        time.sleep(20)
        false_alarms = [c for c in changes() if c[2] != "ok"]
        steps.append(expect("process killed (edge-2)", ["edge-2"], "down",
                            lambda: compose("kill", "edge-2")))
        steps.append(expect("restarted (edge-2)", ["edge-2"], "ok",
                            lambda: compose("start", "edge-2")))
        steps.append(expect("process frozen (edge-3)", ["edge-3"], "down",
                            lambda: compose("pause", "edge-3")))
        steps.append(expect("unfrozen (edge-3)", ["edge-3"], "ok",
                            lambda: compose("unpause", "edge-3")))
        steps.append(expect("camera stopped", DEVICES, "stalled",
                            lambda: compose("stop", "camera")))
        steps.append(expect("camera started", DEVICES, "ok",
                            lambda: compose("start", "camera")))
    finally:
        compose("down", "-v")
    result = {"commit": commit, "uncommitted_changes": dirty, "report_interval_s": 5,
              "false_alarms_before_first_fault": len(false_alarms), "steps": steps}
    out = ROOT / "results" / "fleet"
    out.mkdir(parents=True, exist_ok=True)
    name = datetime.datetime.now().strftime("%Y%m%d-%H%M%S") + f"-{commit}.json"
    (out / name).write_text(json.dumps(result, indent=2) + "\n")
    print(out / name)


if __name__ == "__main__":
    main()
