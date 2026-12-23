#!/usr/bin/env python3
"""Add delay and packet loss to the uplink with tc netem and measure delivery.

Uses the real store, publisher, broker and receiver with made-up events (no video).
Each condition runs twice in a fresh project that is removed afterwards:

  live     events arrive at a steady rate; latency is from creation to acknowledgement
  backlog  events are stored all at once; the rate at which they drain is measured
"""
import argparse
import datetime
import json
import math
import sqlite3
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PROJECT = "edge-netem"
CONDITIONS = {
    "clean": "",
    "delay100ms": "delay 100ms 20ms",
    "loss1": "loss 1%",
    "loss5": "loss 5%",
    "loss20": "loss 20%",
    "delay100ms-loss5": "delay 100ms 20ms loss 5%",
}


def run(*cmd):
    done = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    if done.returncode != 0:
        sys.exit(f"{' '.join(cmd)} failed:\n{done.stdout[-2000:]}\n{done.stderr[-2000:]}")
    return done.stdout.strip()


def compose(*args):
    return run("docker", "compose", "-p", PROJECT, *args)


def clean():
    """Also removes containers started with `run`, which `down` leaves behind."""
    ids = run("docker", "ps", "-aq", "--filter",
              f"label=com.docker.compose.project={PROJECT}").split()
    if ids:
        run("docker", "rm", "-f", *ids)
    compose("down", "-v", "--remove-orphans")


def in_network_of(container, script):
    return run("docker", "run", "--rm", "--net", f"container:{container}",
               "--cap-add", "NET_ADMIN", "edge-netem", "sh", "-c", script)


def add_netem(edge, broker, spec):
    """Applies to what the edge sends on the uplink and to everything the broker sends."""
    networks = json.loads(run("docker", "inspect", "-f", "{{json .NetworkSettings.Networks}}",
                              edge))
    address = networks[f"{PROJECT}_uplink-net"]["IPAddress"]
    device = in_network_of(edge, "ip -o -4 addr show | "
                                 f"awk '$4 ~ \"^{address}/\" {{print $2}}'")
    for container, dev in ((edge, device), (broker, "eth0")):
        in_network_of(container, f"tc qdisc add dev {dev} root netem {spec}")


def query(container, name, sql, tmp):
    target = Path(tmp) / name
    target.mkdir()
    run("docker", "cp", f"{container}:/data/.", str(target))
    db = sqlite3.connect(target / name)
    found = db.execute(sql).fetchall()
    db.close()
    return found


def deliver(spec, count, interval_ms):
    clean()
    compose("up", "-d", "--no-deps", "broker", "receiver")
    edge = compose("run", "-d", "--no-deps", "--entrypoint", "sleep", "edge", "infinity")
    if spec:
        add_netem(edge, compose("ps", "-q", "broker"), spec)
    time.sleep(3)  # let the receiver subscribe
    run("docker", "exec", "-e", f"DRIVER_INTERVAL_MS={interval_ms}", edge,
        "crash_driver", str(count))
    receiver = compose("ps", "-q", "receiver")
    compose("stop", "receiver")
    with tempfile.TemporaryDirectory() as tmp:
        sent = query(edge, "events.db", "SELECT event_id, ts_ms, sent_at_ms FROM events", tmp)
        got = [r[0] for r in query(receiver, "received.db", "SELECT event_id FROM events", tmp)]
    ids = {r[0] for r in sent}
    return sent, {"events": len(ids), "lost": len(ids - set(got)),
                  "stored_twice": len(got) - len(set(got)),
                  "unexpected": len(set(got) - ids)}


def percentile(values, p):
    """Nearest-rank percentile."""
    ordered = sorted(values)
    return ordered[max(0, math.ceil(p / 100 * len(ordered)) - 1)]


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--conditions", nargs="+", default=list(CONDITIONS), choices=list(CONDITIONS))
    ap.add_argument("--live-events", type=int, default=120)
    ap.add_argument("--live-interval-ms", type=int, default=500)
    ap.add_argument("--backlog-events", type=int, default=3000)
    args = ap.parse_args()

    result = {
        "commit": run("git", "rev-parse", "--short", "HEAD"),
        "uncommitted_changes": bool(run("git", "status", "--porcelain",
                                        "--untracked-files=no")),
        "real_hardware": False,
        "netem_on": "edge uplink egress and broker egress",
        "live_interval_ms": args.live_interval_ms,
        "conditions": [],
    }
    run("docker", "build", "-q", "-t", "edge-netem", "-f", "docker/netem.Dockerfile", "docker")
    compose("build", "edge")
    try:
        for name in args.conditions:
            spec = CONDITIONS[name]
            sent, live = deliver(spec, args.live_events, args.live_interval_ms)
            latency = [s - t for _, t, s in sent if s is not None]
            sent, backlog = deliver(spec, args.backlog_events, 0)
            times = [s for _, _, s in sent if s is not None]
            row = {
                "condition": name,
                "netem": spec,
                "live": {**live, "latency_p50_ms": percentile(latency, 50),
                         "latency_p95_ms": percentile(latency, 95),
                         "latency_max_ms": max(latency)},
                # Events of the first batch share one time stamp, so they start the clock.
                "backlog": {**backlog, "delivered_per_s": round(
                    sum(t > min(times) for t in times) / ((max(times) - min(times)) / 1000), 1)},
            }
            result["conditions"].append(row)
            print(json.dumps(row), flush=True)
    finally:
        clean()

    out = ROOT / "results" / "netem"
    out.mkdir(parents=True, exist_ok=True)
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    path = out / f"{stamp}-{result['commit']}.json"
    path.write_text(json.dumps(result, indent=2) + "\n")
    print(f"saved to {path.relative_to(ROOT)}")
    if any(r[k][f] for r in result["conditions"] for k in ("live", "backlog")
           for f in ("lost", "stored_twice", "unexpected")):
        sys.exit("events were lost, duplicated or unexpected")


if __name__ == "__main__":
    main()
