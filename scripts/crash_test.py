#!/usr/bin/env python3
"""Crash the sender or the receiver at named points, many times, and count lost events.

Uses the real store, publisher and receiver with made-up events (no video). Runs in its own
compose project with empty volumes for every scenario, which are removed afterwards.

  decided   the program decided there was an event (it tried to store it)
  lost      decided but never stored by the receiver
"""
import argparse
import datetime
import json
import re
import sqlite3
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
COMPOSE = ["docker", "compose", "-p", "edge-crash"]
SENDER_POINTS = ["before_commit", "after_commit", "after_publish", "before_mark_sent"]
RECEIVER_POINT = "receiver_before_ack"

# Restarts the program immediately after every injected crash, then lets it finish cleanly.
# Anything other than the injected exit code stops the test.
SENDER_LOOP = """
i=1
while [ $i -le {crashes} ]; do
  CRASH_AT={point} CRASH_AFTER=$((2 + i % 8)) crash_driver 1000
  rc=$?
  [ $rc -eq 137 ] || {{ echo "unexpected exit $rc" >&2; exit 1; }}
  i=$((i + 1))
done
crash_driver 0
"""
RECEIVER_LOOP = """
i=1
while true; do
  CRASH_AT={point} CRASH_AFTER=$((2 + i % 8)) receiver
  rc=$?
  [ $rc -eq 137 ] || exit $rc
  i=$((i + 1))
done
"""


def run(*args, check=True):
    done = subprocess.run([*COMPOSE, *args], cwd=ROOT, capture_output=True, text=True)
    if check and done.returncode != 0:
        sys.exit(f"compose {args[0]} failed:\n{done.stdout[-2000:]}\n{done.stderr[-2000:]}")
    return done


def clean():
    """Removes this test project completely.

    `down` leaves containers started with `run` behind, and a leftover receiver from an
    interrupted run would keep its database and take part in the next one.
    """
    ids = subprocess.run(["docker", "ps", "-aq", "--filter",
                          "label=com.docker.compose.project=edge-crash"],
                         capture_output=True, text=True, check=True).stdout.split()
    if ids:
        subprocess.run(["docker", "rm", "-f", *ids], capture_output=True, check=True)
    run("down", "-v", "--remove-orphans")


def rows(service, name, tmp):
    target = Path(tmp) / service
    target.mkdir()
    run("run", "--rm", "--no-deps", "-T", "-v", f"{target}:/out", "--entrypoint", "cp",
        service, "-r", "/data/.", "/out")
    db = sqlite3.connect(target / name)
    found = [r[0] for r in db.execute("SELECT event_id FROM events")]
    db.close()
    return found


def scenario(point, crashes, receiver_events):
    clean()
    run("up", "-d", "--no-deps", "broker")
    if point == RECEIVER_POINT:
        receiver = run("run", "-d", "--no-deps", "--entrypoint", "sh", "receiver", "-c",
                       RECEIVER_LOOP.format(point=point)).stdout.strip()
        command = f"crash_driver {receiver_events}"
    else:
        run("up", "-d", "--no-deps", "receiver")
        command = SENDER_LOOP.format(point=point, crashes=crashes)
    time.sleep(2)  # let the receiver subscribe
    started = time.monotonic()
    # Small batches, so each run has many messages and the crash points are hit often.
    sender = run("run", "--rm", "--no-deps", "-T", "-e", "BATCH_SIZE=5", "--entrypoint", "sh",
                 "edge", "-c", command)

    if point == RECEIVER_POINT:
        logs = subprocess.run(["docker", "logs", receiver], capture_output=True, text=True)
        receiver_log = logs.stdout + logs.stderr
        subprocess.run(["docker", "rm", "-f", receiver], capture_output=True, check=True)
        happened = receiver_log.count(f"[crash] {point}")
    else:
        receiver_log = run("logs", "--no-log-prefix", "receiver").stdout
        run("stop", "receiver")
        happened = sender.stderr.count(f"[crash] {point}")

    decided = set(re.findall(r"^decided id=(\S+)$", sender.stdout, re.M))
    with tempfile.TemporaryDirectory() as tmp:
        stored = set(rows("edge", "events.db", tmp))
        received = rows("receiver", "received.db", tmp)
    return {
        "point": point,
        "crashes": happened,
        "decided": len(decided),
        "stored_on_sender": len(stored),
        "received": len(set(received)),
        "lost": len(decided - set(received)),
        "unexpected_received": len(set(received) - decided),  # not 0: the run was not clean
        "lost_after_commit": len(stored - set(received)),
        "duplicate_deliveries_ignored": len(re.findall(r" new=0$", receiver_log, re.M)),
        "duplicates_stored": len(received) - len(set(received)),
        "seconds": round(time.monotonic() - started),
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--crashes", type=int, default=100, help="crashes per sender point")
    ap.add_argument("--receiver-events", type=int, default=1500,
                    help="events sent while the receiver keeps crashing")
    ap.add_argument("--points", nargs="+", default=SENDER_POINTS + [RECEIVER_POINT],
                    choices=SENDER_POINTS + [RECEIVER_POINT])
    args = ap.parse_args()

    def git(*a):
        return subprocess.run(["git", *a], cwd=ROOT, capture_output=True, text=True,
                              check=True).stdout.strip()

    commit = git("rev-parse", "--short", "HEAD")
    result = {"commit": commit,
              "uncommitted_changes": bool(git("status", "--porcelain", "--untracked-files=no")),
              "real_hardware": False, "scenarios": []}
    run("build", "edge")
    try:
        for point in args.points:
            row = scenario(point, args.crashes, args.receiver_events)
            result["scenarios"].append(row)
            print(json.dumps(row), flush=True)
    finally:
        clean()

    out = ROOT / "results" / "crash"
    out.mkdir(parents=True, exist_ok=True)
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    path = out / f"{stamp}-{commit}.json"
    path.write_text(json.dumps(result, indent=2) + "\n")
    print(f"saved to {path.relative_to(ROOT)}")

    # A committed event must never be lost or stored twice. An event that is not committed yet
    # is lost when the process dies: the one being stored (before_commit), or one another
    # thread happens to be storing while the sending thread crashes.
    allowed = {
        "before_commit": lambda r: r["lost"] == r["crashes"],
        "after_commit": lambda r: r["lost"] == 0,
        "after_publish": lambda r: r["lost"] <= r["crashes"],
        "before_mark_sent": lambda r: r["lost"] <= r["crashes"],
        RECEIVER_POINT: lambda r: r["lost"] == 0,
    }
    bad = [r for r in result["scenarios"]
           if r["lost_after_commit"] or r["duplicates_stored"] or r["unexpected_received"]
           or not r["crashes"]
           or not allowed[r["point"]](r)]
    if bad:
        sys.exit(f"unexpected result at: {[r['point'] for r in bad]}")


if __name__ == "__main__":
    main()
