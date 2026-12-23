#!/usr/bin/env python3
"""Compare FP32 and quantized YOLOX-Nano: person accuracy, speed and memory.

Needs COCO val2017 under media/coco (val2017/ and annotations/instances_val2017.json).
Creates the INT8 models in models/ and writes results/quantization/<stamp>-<commit>.json.
"""
import argparse
import datetime
import hashlib
import json
import platform
import statistics
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MODELS = ["fp32", "int8_minmax", "int8_percentile", "a16w8"]


def run(*cmd):
    done = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    if done.returncode != 0:
        sys.exit(f"{' '.join(cmd)} failed:\n{done.stdout[-2000:]}\n{done.stderr[-2000:]}")
    return done.stdout.strip()


def in_tools(script):
    return run("docker", "run", "--rm", "-e", "PYTHONDONTWRITEBYTECODE=1",
               "-v", f"{ROOT}/tools/quantize:/work:ro", "-v", f"{ROOT}/media/coco:/coco:ro",
               "-v", f"{ROOT}/models:/models", "edge-quantize", "sh", "-c", script)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--iterations", type=int, default=500)
    ap.add_argument("--repeat", type=int, default=3, help="speed runs per model")
    args = ap.parse_args()
    commit = run("git", "rev-parse", "--short", "HEAD")
    dirty = bool(run("git", "status", "--porcelain", "--untracked-files=no"))

    run("docker", "build", "-q", "-t", "edge-quantize", "tools/quantize")
    run("docker", "compose", "build", "edge")
    in_tools("python quantize.py && cp /opt/yolox_nano.onnx /models/yolox_nano_fp32.onnx")
    paths = " ".join(f"/models/yolox_nano_{m}.onnx" for m in MODELS)
    print("evaluating accuracy (several minutes) ...", flush=True)
    accuracy = [json.loads(line) for line in in_tools(f"python evaluate.py {paths}").splitlines()
                if line.startswith("{")]

    speed = {m: [] for m in MODELS}
    for _ in range(args.repeat):  # alternate the models so drift affects all of them
        for model in MODELS:
            out = run("docker", "run", "--rm", "--cpus", "2", "--memory", "512m",
                      "-v", f"{ROOT}/models:/models:ro", "--entrypoint", "bench", "edge-cam-app",
                      f"/models/yolox_nano_{model}.onnx", str(args.iterations))
            speed[model].append(json.loads(out.splitlines()[-1]))

    rows = []
    for model, scores in zip(MODELS, accuracy):
        median = {k: statistics.median(r[k] for r in speed[model]) for k in speed[model][0]}
        data = (ROOT / "models" / f"yolox_nano_{model}.onnx").read_bytes()
        rows.append({"model": model, "file_bytes": len(data),
                     "sha256": hashlib.sha256(data).hexdigest(),
                     "person_ap": scores["person_ap"], "person_ap50": scores["person_ap50"],
                     "evaluation_images": scores["images"], **median,
                     "speed_runs": speed[model]})
        print(json.dumps({k: v for k, v in rows[-1].items() if k != "speed_runs"}), flush=True)

    cpu = (run("sysctl", "-n", "machdep.cpu.brand_string") if platform.system() == "Darwin"
           else platform.machine())
    out = ROOT / "results" / "quantization"
    out.mkdir(parents=True, exist_ok=True)
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    path = out / f"{stamp}-{commit}.json"
    path.write_text(json.dumps({"commit": commit, "uncommitted_changes": dirty, "host_cpu": cpu,
                                "limits": "cpus=2 mem=512m", "threads": 2,
                                "calibration_images": {"int8_minmax": 200, "int8_percentile": 64, "a16w8": 200}, "real_hardware": False,
                                "models": rows}, indent=2) + "\n")
    print(f"saved to {path.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
