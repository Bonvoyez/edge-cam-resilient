#!/usr/bin/env python3
"""Cut the uplink, force-kill the edge program, and count lost and duplicated events.

Runs in its own compose project with empty volumes, which are removed afterwards.
An event is "lost" if the edge stored it but the receiver never did.
"""
import argparse
import datetime
import json
import os
import sqlite3
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PROJECT = "edge-outage"


def run(*cmd):
    done = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    if done.returncode != 0:
        sys.exit(f"{' '.join(cmd)} failed:\n{done.stderr}")
    return done.stdout.strip()


def compose(*args):
    return run("docker", "compose", "-p", PROJECT, *args)


def rows(service, name, tmp):
    target = os.path.join(tmp, service)
    os.mkdir(target)
    compose("cp", f"{service}:/data/.", target)
    db = sqlite3.connect(os.path.join(target, name))
    found = db.execute("SELECT event_id, sent_at_ms, ts_ms FROM events").fetchall()
    dropped = db.execute("SELECT count FROM dropped").fetchone()[0]
    db.close()
    return found, dropped


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--outage", type=int, default=600, help="seconds without uplink")
    ap.add_argument("--kills", type=int, default=3, help="forced kills during the outage")
    ap.add_argument("--receiver-down", type=int, default=30,
                    help="seconds the receiver stays stopped after the uplink returns")
    ap.add_argument("--settle", type=int, default=60, help="seconds to deliver the backlog")
    args = ap.parse_args()

    commit = run("git", "rev-parse", "--short", "HEAD")
    dirty = bool(run("git", "status", "--porcelain", "--untracked-files=no"))
    network = f"{PROJECT}_uplink-net"
    compose("down", "-v")
    try:
        compose("up", "-d", "--build")
        time.sleep(30)

        print("cutting the uplink", flush=True)
        run("docker", "network", "disconnect", network, compose("ps", "-q", "edge"))
        piece = args.outage / (args.kills + 1)
        for i in range(args.kills):
            time.sleep(piece)
            compose("kill", "-s", "SIGKILL", "edge")
            compose("start", "edge")
            # Starting a container re-attaches its configured networks; cut the uplink again.
            container = compose("ps", "-q", "edge")
            attached = run("docker", "inspect", "-f", "{{json .NetworkSettings.Networks}}",
                           container)
            if network in json.loads(attached):
                run("docker", "network", "disconnect", network, container)
            print(f"kill {i + 1}/{args.kills}", flush=True)
        time.sleep(piece)

        compose("stop", "receiver")
        run("docker", "network", "connect", network, compose("ps", "-q", "edge"))
        print("uplink restored, receiver still down", flush=True)
        time.sleep(args.receiver_down)
        compose("start", "receiver")
        time.sleep(30)
        compose("stop", "camera")  # no new events while the backlog drains
        time.sleep(args.settle)
        compose("stop", "edge", "receiver")

        with tempfile.TemporaryDirectory() as tmp:
            edge, dropped = rows("edge", "events.db", tmp)
            received, _ = rows("receiver", "received.db", tmp)
        log = compose("logs", "--no-log-prefix", "receiver")
    finally:
        compose("down", "-v")

    made = {r[0] for r in edge}
    got = {r[0] for r in received}
    result = {
        "commit": commit,
        "uncommitted_changes": dirty,
        "outage_s": args.outage,
        "kills": args.kills,
        "receiver_down_s": args.receiver_down,
        "events_stored_on_edge": len(made),
        "events_received": len(got),
        "lost": len(made - got),
        "not_marked_sent": sum(1 for r in edge if r[1] is None),
        "dropped_by_backlog_limit": dropped,
        "duplicate_deliveries_ignored": sum(1 for line in log.splitlines()
                                            if line.endswith("new=0")),
        "duplicates_stored": len(received) - len(got),
        # Shows the outage really happened: events made during it arrive late.
        "max_delivery_delay_s": round(
            max((r[1] - r[2] for r in edge if r[1] is not None), default=0) / 1000, 1),
        "real_hardware": False,
    }
    out = ROOT / "results" / "outage"
    out.mkdir(parents=True, exist_ok=True)
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    (out / f"{stamp}-{commit}.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result, indent=2))
    if not made or result["lost"] or result["duplicates_stored"]:
        sys.exit(1)


if __name__ == "__main__":
    main()
