#!/usr/bin/env python3
"""Measure latency p50/p95 for the single and multi pipelines under the same conditions.

Writes per-frame CSVs, summary.csv and conditions.json to results/latency/<run>/.
"""
import argparse
import csv
import datetime
import hashlib
import json
import math
import os
import platform
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def run(*cmd, env=None):
    done = subprocess.run(cmd, cwd=ROOT, env=env, capture_output=True, text=True)
    if done.returncode != 0:
        sys.exit(f"{' '.join(cmd)} failed:\n{done.stderr}")
    return done.stdout.strip()


def percentile(values, p):
    """Nearest-rank percentile."""
    ordered = sorted(values)
    return ordered[max(0, math.ceil(p / 100 * len(ordered)) - 1)]


def summarize(path):
    with open(path, newline="") as f:
        rows = list(csv.DictReader(f))
    if len(rows) < 2:
        sys.exit(f"{path}: not enough frames measured")
    latency = [float(r["latency_ms"]) for r in rows]
    proc = [float(r["proc_ms"]) for r in rows]
    span = float(rows[-1]["done_s"]) - float(rows[0]["done_s"])
    received = int(rows[-1]["seq"]) - int(rows[0]["seq"]) + 1
    return {
        "frames": len(rows),
        # The camera server disconnects a reader that stays too slow.
        "reconnects": len({r["session"] for r in rows}) - 1,
        "dropped": received - len(rows),
        "fps": round((len(rows) - 1) / span, 2),
        "latency_p50_ms": round(percentile(latency, 50), 1),
        "latency_p95_ms": round(percentile(latency, 95), 1),
        "proc_p50_ms": round(percentile(proc, 50), 1),
        "proc_p95_ms": round(percentile(proc, 95), 1),
        "infer_mean_ms": round(sum(float(r["infer_ms"]) for r in rows) / len(rows), 1),
    }


def clip_seconds(path):
    return float(run("docker", "compose", "run", "--rm", "--no-deps", "-T",
                     "--entrypoint", "ffprobe", "camera", "-v", "error",
                     "-show_entries", "format=duration", "-of", "csv=p=0",
                     f"/media/{path.name}"))


def host_cpu():
    if platform.system() == "Darwin":
        return run("sysctl", "-n", "machdep.cpu.brand_string")
    return platform.processor() or platform.machine()


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--seconds", type=int, default=30, help="measured time per run")
    ap.add_argument("--warmup", type=int, default=10, help="seconds excluded at the start")
    ap.add_argument("--delays", type=int, nargs="+", default=[0, 100],
                    help="artificial inference delays in ms")
    ap.add_argument("--repeat", type=int, default=1)
    args = ap.parse_args()

    sample = ROOT / "media" / "sample.mp4"
    label = "sample" if sample.exists() else "testpattern"
    # The fake camera stalls briefly when the clip loops, which would show up as latency.
    if sample.exists() and args.warmup + args.seconds + 5 > clip_seconds(sample):
        sys.exit("warm-up + seconds must be at least 5s shorter than media/sample.mp4")
    commit = run("git", "rev-parse", "--short", "HEAD")
    dirty = bool(run("git", "status", "--porcelain", "--untracked-files=no"))
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    name = f"{stamp}-{commit}-{label}"
    out = ROOT / "results" / "latency" / name
    out.mkdir(parents=True)

    run("docker", "compose", "build", "edge")
    conditions = {
        "commit": commit,
        "uncommitted_changes": dirty,
        "host_cpu": host_cpu(),
        "limits": "cpus=2 mem=512m",
        "input": "media/sample.mp4" if label == "sample" else "test pattern 640x480 30fps",
        "input_sha256": hashlib.sha256(sample.read_bytes()).hexdigest() if label == "sample" else None,
        "seconds": args.seconds,
        "warmup_s": args.warmup,
        "real_hardware": False,
    }
    (out / "conditions.json").write_text(json.dumps(conditions, indent=2) + "\n")

    results = []
    try:
        for rep in range(1, args.repeat + 1):
            for delay in args.delays:
                for pipeline in ("single", "multi"):
                    case = f"{pipeline}-delay{delay}-run{rep}"
                    env = dict(os.environ, PIPELINE=pipeline, INFER_DELAY_MS=str(delay),
                               WARMUP_S=str(args.warmup), QUEUE_SIZE="2",
                               LATENCY_CSV=f"/results/latency/{name}/{case}.csv")
                    print(f"running {case} ...", flush=True)
                    run("docker", "compose", "up", "-d", "--force-recreate", env=env)
                    time.sleep(args.warmup + args.seconds)
                    container = run("docker", "compose", "ps", "-q", "edge")
                    run("docker", "compose", "stop", "edge")
                    if run("docker", "inspect", "-f", "{{.RestartCount}}", container) != "0":
                        sys.exit(f"{case}: edge restarted during the run")
                    results.append({"pipeline": pipeline, "infer_delay_ms": delay, "run": rep,
                                    **summarize(out / f"{case}.csv")})
    finally:
        run("docker", "compose", "down")

    with open(out / "summary.csv", "w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=list(results[0]))
        writer.writeheader()
        writer.writerows(results)
    print((out / "summary.csv").read_text())
    print(f"saved to {out.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
