#!/usr/bin/env python3
"""Measure one edge device with 1, 2, 4 and 8 camera streams on the same 2 CPUs.

Every stream is a separate connection to the fake camera. Writes per-frame CSVs,
summary.csv and conditions.json to results/cameras/<run>/. Needs media/sample.mp4.
"""
import argparse
import csv
import datetime
import hashlib
import json
import os
import statistics
import subprocess
import sys
import time

from measure_latency import ROOT, host_cpu, percentile, run


def summarize(path, cameras):
    with open(path, newline="") as f:
        rows = list(csv.DictReader(f))
    span = float(rows[-1]["done_s"]) - float(rows[0]["done_s"])
    per_camera = []
    for camera in range(cameras):
        mine = [r for r in rows if int(r["camera"]) == camera]
        if len(mine) < 2:
            sys.exit(f"{path}: camera {camera} has {len(mine)} frames")
        received = int(mine[-1]["seq"]) - int(mine[0]["seq"]) + 1
        per_camera.append({"fps": (len(mine) - 1) / span,
                           "dropped_share": 1 - len(mine) / received,
                           "p95": percentile([float(r["latency_ms"]) for r in mine], 95),
                           "reconnects": len({r["session"] for r in mine}) - 1})
    latency = [float(r["latency_ms"]) for r in rows]
    return {
        "frames": len(rows),
        "total_fps": round((len(rows) - 1) / span, 1),
        "camera_fps_min": round(min(c["fps"] for c in per_camera), 2),
        "camera_fps_max": round(max(c["fps"] for c in per_camera), 2),
        "dropped_percent": round(100 * statistics.mean(c["dropped_share"] for c in per_camera), 1),
        "latency_p50_ms": round(percentile(latency, 50), 1),
        "latency_p95_ms": round(percentile(latency, 95), 1),
        "worst_camera_p95_ms": round(max(c["p95"] for c in per_camera), 1),
        "reconnects": sum(c["reconnects"] for c in per_camera),
        "infer_mean_ms": round(statistics.mean(float(r["infer_ms"]) for r in rows), 1),
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cameras", type=int, nargs="+", default=[1, 2, 4, 8])
    ap.add_argument("--seconds", type=int, default=30, help="measured time per run")
    ap.add_argument("--warmup", type=int, default=10)
    ap.add_argument("--repeat", type=int, default=3)
    ap.add_argument("--delay", type=int, default=0,
                    help="artificial inference delay in ms, to overload the device")
    args = ap.parse_args()

    sample = ROOT / "media" / "sample.mp4"
    if not sample.exists():
        sys.exit("media/sample.mp4 is missing")
    commit = run("git", "rev-parse", "--short", "HEAD")
    dirty = bool(run("git", "status", "--porcelain", "--untracked-files=no"))
    name = f"{datetime.datetime.now().strftime('%Y%m%d-%H%M%S')}-{commit}"
    out = ROOT / "results" / "cameras" / name
    out.mkdir(parents=True)
    run("docker", "compose", "build", "edge")
    conditions = {"commit": commit, "uncommitted_changes": dirty, "host_cpu": host_cpu(),
                  "limits": "cpus=2 mem=512m", "seconds": args.seconds,
                  "warmup_s": args.warmup, "queue_per_camera": 2, "infer_delay_ms": args.delay,
                  "input_sha256": hashlib.sha256(sample.read_bytes()).hexdigest(),
                  "real_hardware": False}
    (out / "conditions.json").write_text(json.dumps(conditions, indent=2) + "\n")

    results = []
    try:
        for rep in range(1, args.repeat + 1):
            for n in args.cameras:
                case = f"cameras{n}-run{rep}"
                env = dict(os.environ, RTSP_URL=",".join(["rtsp://camera:8554/cam"] * n),
                           WARMUP_S=str(args.warmup), QUEUE_SIZE="2", PIPELINE="multi",
                           INFER_DELAY_MS=str(args.delay), LATENCY_CSV=f"/results/cameras/{name}/{case}.csv")
                print(f"running {case} ...", flush=True)
                run("docker", "compose", "up", "-d", "--force-recreate", env=env)
                time.sleep(args.warmup + args.seconds)
                container = run("docker", "compose", "ps", "-q", "edge")
                memory = run("docker", "stats", "--no-stream", "--format",
                             "{{.MemUsage}};{{.CPUPerc}}", container).split(";")
                run("docker", "compose", "stop", "edge")
                if run("docker", "inspect", "-f", "{{.RestartCount}}", container) != "0":
                    sys.exit(f"{case}: edge restarted during the run")
                results.append({"cameras": n, "run": rep,
                                **summarize(out / f"{case}.csv", n),
                                "memory": memory[0].split("/")[0].strip(), "cpu": memory[1]})
    finally:
        subprocess.run(["docker", "compose", "down"], cwd=ROOT, capture_output=True)

    with open(out / "summary.csv", "w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=list(results[0]))
        writer.writeheader()
        writer.writerows(results)
    print((out / "summary.csv").read_text())
    print(f"saved to {out.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
