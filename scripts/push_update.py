#!/usr/bin/env python3
"""Send a config and, optionally, a model to one device.

    ./scripts/push_update.py edge-1 2 --threshold 0.5 --model new.onnx

The device keeps it only if it loads and runs fast enough; see docs/SPEC.md. The message
is retained, so a device that is offline gets it when it returns. Arguments after `--`
are passed to `docker compose`.
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def push(device, version, threshold=0.4, model=b"", compose=()):
    base = ["docker", "compose", *compose]
    message = f"u1 {version} {threshold} {len(model)}\n".encode() + model
    with tempfile.NamedTemporaryFile() as f:
        f.write(message)
        f.flush()
        Path(f.name).chmod(0o644)
        subprocess.run([*base, "cp", f.name, "broker:/tmp/update.bin"], cwd=ROOT, check=True,
                       capture_output=True)
    subprocess.run([*base, "exec", "-T", "broker", "mosquitto_pub", "-q", "1", "-r", "-t",
                    f"edge/{device}/update", "-f", "/tmp/update.bin"], cwd=ROOT, check=True)


def main():
    argv = sys.argv[1:]
    compose = []
    if "--" in argv:
        compose = argv[argv.index("--") + 1:]
        argv = argv[:argv.index("--")]
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("device")
    ap.add_argument("version", type=int, help="must be higher than any version sent before")
    ap.add_argument("--threshold", type=float, default=0.4)
    ap.add_argument("--model", type=Path, help="ONNX file; omit to keep the current model")
    args = ap.parse_args(argv)
    push(args.device, args.version, args.threshold,
         args.model.read_bytes() if args.model else b"", compose)


if __name__ == "__main__":
    main()
