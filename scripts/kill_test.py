#!/usr/bin/env python3
"""Force-kill the edge program repeatedly and check that no logged event is missing from the DB.

Runs in its own compose project, so its database volume is separate from normal runs
and is removed afterwards.
"""
import argparse
import os
import random
import re
import sqlite3
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
COMPOSE = ["docker", "compose", "-p", "edge-killtest"]


def run(*args):
    done = subprocess.run([*COMPOSE, *args], cwd=ROOT, capture_output=True, text=True)
    if done.returncode != 0:
        sys.exit(f"compose {' '.join(args)} failed:\n{done.stderr}")
    return done.stdout


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--kills", type=int, default=20)
    ap.add_argument("--min-seconds", type=float, default=5)
    ap.add_argument("--max-seconds", type=float, default=20)
    ap.add_argument("--seed", type=int, default=1)
    args = ap.parse_args()
    rng = random.Random(args.seed)

    run("down", "-v")  # start from an empty database (this test project only)
    try:
        run("up", "-d", "--build")
        for i in range(1, args.kills + 1):
            wait = rng.uniform(args.min_seconds, args.max_seconds)
            time.sleep(wait)
            run("kill", "-s", "SIGKILL", "edge")
            print(f"kill {i}/{args.kills} after {wait:.1f}s", flush=True)
            if i < args.kills:
                run("start", "edge")

        logged = re.findall(r"event id=(\S+) ", run("logs", "--no-log-prefix", "edge"))
        with tempfile.TemporaryDirectory() as tmp:
            run("cp", "edge:/data/.", tmp)
            db = sqlite3.connect(os.path.join(tmp, "events.db"))
            stored = [row[0] for row in db.execute("SELECT event_id FROM events")]
            integrity = db.execute("PRAGMA integrity_check").fetchone()[0]
            db.close()
    finally:
        run("down", "-v")

    missing = set(logged) - set(stored)
    print(f"kills={args.kills} logged={len(logged)} stored={len(stored)} "
          f"missing={len(missing)} duplicates={len(stored) - len(set(stored))} "
          f"unlogged={len(set(stored) - set(logged))} integrity={integrity}")
    if not logged:
        sys.exit("no events were produced; is media/sample.mp4 present?")
    if missing or integrity != "ok":
        sys.exit(1)


if __name__ == "__main__":
    main()
