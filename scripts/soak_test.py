#!/usr/bin/env python3
"""Run the whole system for a long time and record memory, restarts and reconnects.

Every interval one row goes to samples.csv, so an interrupted run keeps what it measured.
At the end the camera is stopped, the backlog is given time to drain, and the event ids
the edge logged are compared with the ids the receiver stored.

Runs in its own compose project with empty volumes, which are removed afterwards.
The host must not sleep: on macOS this starts `caffeinate`, but keep the lid open and
the power cable connected.
"""
import argparse
import csv
import datetime
import hashlib
import json
import os
import platform
import re
import shutil
import signal
import sqlite3
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PROJECT = "edge-soak"
SERVICES = ["camera", "broker", "receiver", "edge"]
# cgroup v2 (Docker Desktop) first, then v1.
PROBE = ("grep -E '^(VmRSS|Threads):' /proc/1/status; echo Fds: $(ls /proc/1/fd | wc -l); "
         "cd /sys/fs/cgroup; "
         "if [ -f memory.current ]; then echo Cgroup: $(cat memory.current); "
         "grep '^anon ' memory.stat; "
         "else echo Cgroup: $(cat memory/memory.usage_in_bytes); "
         "sed -n 's/^total_rss /anon /p' memory/memory.stat; fi")
STATUS = re.compile(r"\[edge\] fps=([\d.]+) frames=\d+ dropped=(\d+) reconnects=\d+ "
                    r"infer_ms=([\d.]+) latency_ms=(\d+)")
EVENT = re.compile(r"\[edge\] event id=(\S+) ")
FIELDS = (["time", "elapsed_s", "gap_s"]
          + [f"{s}_{k}" for s in SERVICES for k in ("running", "restarts", "oom")]
          + [f"{s}_{k}" for s in ("edge", "receiver")
             for k in ("rss_kb", "threads", "fds", "cgroup_bytes", "anon_bytes")]
          + ["status_lines", "fps_mean", "infer_ms_mean", "latency_ms_max", "dropped",
             "disconnects", "events", "backlog_drops", "errors"])


class Failed(Exception):
    pass


def run(*cmd, timeout=60, merge=False):
    try:
        done = subprocess.run(cmd, cwd=ROOT, text=True, timeout=timeout, errors="replace",
                              stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT if merge else subprocess.PIPE)
    except subprocess.TimeoutExpired:
        raise Failed(f"{' '.join(cmd[:4])}: timed out")
    if done.returncode != 0:
        raise Failed(f"{' '.join(cmd[:4])}: {(done.stderr or done.stdout).strip()[-300:]}")
    return done.stdout.strip()


def compose(*args, timeout=60):
    return run("docker", "compose", "-p", PROJECT, *args, timeout=timeout)


class Log:
    """Reads only the lines of a container log that were not seen before."""

    def __init__(self, container):
        self.container = container
        self.last = ""

    def new_lines(self):
        since = ["--since", self.last] if self.last else []
        text = run("docker", "logs", "--timestamps", *since, self.container,
                   timeout=300, merge=True)
        stamped = sorted(line.split(" ", 1) for line in text.splitlines() if " " in line)
        fresh = [(stamp, line) for stamp, line in stamped if stamp > self.last]
        if fresh:
            self.last = fresh[-1][0]
        return [line for _, line in fresh]


def sample(ids, edge_log, logged, row):
    errors = []
    for service, container in ids.items():
        try:
            state = json.loads(run("docker", "inspect", "-f",
                                   "[{{json .State.Running}},{{.RestartCount}},"
                                   "{{json .State.OOMKilled}}]", container))
            row[f"{service}_running"], row[f"{service}_restarts"], row[f"{service}_oom"] = (
                int(state[0]), state[1], int(state[2]))
        except (Failed, ValueError) as e:
            errors.append(str(e))
    for service in ("edge", "receiver"):
        try:
            out = run("docker", "exec", ids[service], "sh", "-c", PROBE)
            values = {line.split()[0].rstrip(":"): int(line.split()[1])
                      for line in out.splitlines()}
            row[f"{service}_rss_kb"] = values["VmRSS"]
            row[f"{service}_threads"] = values["Threads"]
            row[f"{service}_fds"] = values["Fds"]
            row[f"{service}_cgroup_bytes"] = values["Cgroup"]
            row[f"{service}_anon_bytes"] = values["anon"]
        except (Failed, ValueError, KeyError, IndexError) as e:
            errors.append(f"{service} probe: {e}")
    try:
        lines = edge_log.new_lines()
        status = [m.groups() for m in map(STATUS.search, lines) if m]
        found = [m.group(1) for m in map(EVENT.search, lines) if m]
        logged.update(found)
        row["status_lines"] = len(status)
        if status:
            row["fps_mean"] = round(sum(float(s[0]) for s in status) / len(status), 2)
            row["dropped"] = status[-1][1]
            row["infer_ms_mean"] = round(sum(float(s[2]) for s in status) / len(status), 2)
            row["latency_ms_max"] = max(int(s[3]) for s in status)
        row["disconnects"] = sum("[edge] disconnected" in line for line in lines)
        row["events"] = len(found)
        row["backlog_drops"] = sum("backlog full" in line for line in lines)
    except Failed as e:
        errors.append(str(e))
    row["errors"] = "; ".join(errors)


def slope_per_hour(points):
    """Least-squares slope of (seconds, value) points, per hour."""
    if len(points) < 2:
        return None
    mean_x = sum(x for x, _ in points) / len(points)
    mean_y = sum(y for _, y in points) / len(points)
    spread = sum((x - mean_x) ** 2 for x, _ in points)
    if not spread:
        return None
    return sum((x - mean_x) * (y - mean_y) for x, y in points) / spread * 3600


def summarize(rows, warmup_s, interval):
    after = [r for r in rows if r["elapsed_s"] >= warmup_s]
    result = {"samples": len(rows), "samples_after_warmup": len(after),
              "duration_s": rows[-1]["elapsed_s"] if rows else 0,
              "samples_with_errors": sum(bool(r.get("errors")) for r in rows),
              "gaps_over_2_intervals": sum(r["gap_s"] > 2 * interval for r in rows)}
    for service in SERVICES:
        seen = [r[f"{service}_restarts"] for r in rows if f"{service}_restarts" in r]
        result[f"{service}_restarts"] = max(seen) if seen else None
        result[f"{service}_samples_not_running"] = sum(
            r.get(f"{service}_running") == 0 for r in rows)
        result[f"{service}_oom_samples"] = sum(r.get(f"{service}_oom") == 1 for r in rows)
    for name in [f"{s}_{k}" for s in ("edge", "receiver")
                 for k in ("rss_kb", "anon_bytes", "threads", "fds")]:
        points = [(r["elapsed_s"], r[name]) for r in after if name in r]
        if points:
            slope = slope_per_hour(points)
            result[name] = {"first": points[0][1], "last": points[-1][1],
                            "max": max(v for _, v in points),
                            "slope_per_hour": None if slope is None else round(slope, 1)}
    result["disconnects"] = sum(r.get("disconnects", 0) for r in rows)
    result["disconnects_after_warmup"] = sum(r.get("disconnects", 0) for r in after)
    result["backlog_drops"] = sum(r.get("backlog_drops", 0) for r in rows)
    latencies = [r["latency_ms_max"] for r in after if "latency_ms_max" in r]
    result["latency_ms_max"] = max(latencies) if latencies else None
    return result


def received_ids(ids):
    with tempfile.TemporaryDirectory() as tmp:
        run("docker", "cp", f"{ids['receiver']}:/data/.", tmp, timeout=300)
        db = sqlite3.connect(os.path.join(tmp, "received.db"))
        found = {row[0] for row in db.execute("SELECT event_id FROM events")}
        db.close()
    return found


def cpu_name():
    try:
        if platform.system() == "Darwin":
            return run("sysctl", "-n", "machdep.cpu.brand_string")
        for line in Path("/proc/cpuinfo").read_text().splitlines():
            if line.startswith("model name"):
                return line.split(":", 1)[1].strip()
    except (Failed, OSError):
        pass
    return platform.processor() or "unknown"


def conditions(args, video, ids):
    limits = json.loads(run("docker", "inspect", "-f",
                            "[{{.HostConfig.NanoCpus}},{{.HostConfig.Memory}}]", ids["edge"]))
    return {
        "commit": run("git", "rev-parse", "--short", "HEAD"),
        "uncommitted_changes": bool(run("git", "status", "--porcelain",
                                        "--untracked-files=no")),
        "host_cpu": cpu_name(),
        "docker": run("docker", "info", "-f",
                      "{{.ServerVersion}} {{.Architecture}} cpus={{.NCPU}} mem={{.MemTotal}}"),
        "edge_cpus": limits[0] / 1e9,
        "edge_mem_limit_bytes": limits[1],
        "video": ({"name": video.name,
                   "sha256": hashlib.sha256(video.read_bytes()).hexdigest()}
                  if video.exists() else "test pattern"),
        "minutes": args.minutes, "interval_s": args.interval,
        "warmup_minutes": args.warmup_minutes,
    }


def stop(signum, frame):
    raise KeyboardInterrupt


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--minutes", type=float, default=72 * 60, help="run length")
    ap.add_argument("--interval", type=float, default=60, help="seconds between samples")
    ap.add_argument("--warmup-minutes", type=float, default=10,
                    help="samples before this are left out of memory and latency figures")
    ap.add_argument("--drain", type=int, default=60,
                    help="seconds to deliver the backlog after the camera stops")
    ap.add_argument("--allow-test-pattern", action="store_true",
                    help="run without media/sample.mp4 (a functional check, not a result)")
    args = ap.parse_args()

    video = ROOT / "media" / "sample.mp4"
    if not video.exists() and not args.allow_test_pattern:
        sys.exit("media/sample.mp4 is missing (see --allow-test-pattern)")

    signal.signal(signal.SIGTERM, stop)
    if shutil.which("caffeinate"):
        subprocess.Popen(["caffeinate", "-ims", "-w", str(os.getpid())])

    commit = run("git", "rev-parse", "--short", "HEAD")
    name = datetime.datetime.now().strftime("%Y%m%d-%H%M%S") + "-" + commit
    if not video.exists():
        name += "-testpattern"
    out = ROOT / "results" / "soak" / name

    rows, logged, info, summary = [], set(), {}, None
    compose("down", "-v")
    try:
        compose("up", "-d", "--build", timeout=1800)
        ids = {s: compose("ps", "-a", "-q", s) for s in SERVICES}
        edge_log = Log(ids["edge"])
        info = conditions(args, video, ids)
        out.mkdir(parents=True)
        (out / "conditions.json").write_text(json.dumps(info, indent=2) + "\n")
        print(f"writing to {out.relative_to(ROOT)}", flush=True)

        interrupted = False
        with open(out / "samples.csv", "w", newline="") as f:
            writer = csv.DictWriter(f, FIELDS)
            writer.writeheader()
            start = previous = time.time()
            end = start + args.minutes * 60
            try:
                while previous < end:
                    time.sleep(max(0, min(previous + args.interval, end) - time.time()))
                    now = time.time()
                    row = {"time": datetime.datetime.now().astimezone().isoformat("T", "seconds"),
                           "elapsed_s": round(now - start), "gap_s": round(now - previous, 1)}
                    previous = now
                    sample(ids, edge_log, logged, row)
                    writer.writerow(row)
                    f.flush()
                    rows.append(row)
                    print(f"{row['elapsed_s']}s edge_rss_kb={row.get('edge_rss_kb')} "
                          f"restarts={row.get('edge_restarts')} "
                          f"disconnects={row.get('disconnects')} {row['errors']}", flush=True)
            except KeyboardInterrupt:
                interrupted = True
                print("interrupted, finishing up", flush=True)

        summary = summarize(rows, args.warmup_minutes * 60, args.interval)
        summary["interrupted"] = interrupted
        compose("stop", "camera")
        time.sleep(args.drain)
        logged.update(m.group(1) for m in map(EVENT.search, edge_log.new_lines()) if m)
        received = received_ids(ids)
        summary["events_logged"] = len(logged)
        summary["events_received"] = len(received)
        summary["events_not_received"] = len(logged - received)
    finally:
        if summary is not None and out.exists():
            (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
        compose("down", "-v", timeout=300)
    print(json.dumps(summary, indent=2))


if __name__ == "__main__":
    main()
