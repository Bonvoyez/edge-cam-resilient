#!/usr/bin/env python3
"""Print the state of every device the receiver has heard from.

Extra arguments are passed to `docker compose`, for example `-p name`.
"""
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def main():
    out = subprocess.run(["docker", "compose", *sys.argv[1:], "exec", "-T", "receiver",
                          "cat", "/data/fleet.json"], cwd=ROOT, text=True, capture_output=True)
    if out.returncode != 0:
        sys.exit(out.stderr.strip())
    print(f"{'device':<12}{'state':<9}{'report':>8}{'frame':>9}{'unsent':>8}{'memory':>10}{'temp':>8}{'version':>9}{'rolled back':>13}")
    for name, d in json.loads(out.stdout).items():
        temp = "-" if d["temp_mc"] < 0 else f"{d['temp_mc'] / 1000:.1f}C"
        print(f"{name:<12}{d['state']:<9}{d['seconds_since_report']:>7.0f}s"
              f"{d['frame_age_ms']:>7}ms{d['unsent']:>8}{d['rss_kb'] / 1024:>8.0f}MB{temp:>8}"
              f"{d['version']:>9}{d['rolled_back']:>13}")


if __name__ == "__main__":
    main()
