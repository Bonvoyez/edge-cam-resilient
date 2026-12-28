# edge-cam-resilient

A virtual edge AI camera: a C++ video analytics system that **does not lose events when the network drops and resources are scarce**.

> **Status: early draft.** RTSP reception, FPS reporting, reconnection and two-thread processing work, and YOLOX-Nano inference runs.
> Checked on: linux/arm64, 640x480 30fps test pattern, automatic reconnection after stopping or pausing the camera container.
> Person detection was checked by eye on two sample videos. Not checked: amd64, long runs, detection accuracy on a labeled set.
> **Not verified on real hardware:** everything runs in a virtual environment on a laptop.

## Direction

Planned, not built yet: grow from a single camera program into a system that deploys and operates several edge devices (verified event delivery under injected faults, fleet health monitoring, remote model and config updates with rollback). Details are in [docs/SPEC.md](docs/SPEC.md).

## Architecture

```mermaid
flowchart LR
    V[Video file] --> C[Fake RTSP camera<br/>FFmpeg + MediaMTX]
    C -->|RTSP| R
    subgraph E[C++ edge program · Linux container, 2 CPUs / 512MB]
        R[Receive] --> D[INT8 person detection] --> J[Event logic] --> S[(SQLite)]
    end
    S -->|MQTT| M[Mosquitto] --> U[Dashboard]
```

Implemented so far: `fake camera → receive → person detection (FP32) → enter/exit events → SQLite → MQTT → receiver` (no dashboard yet).
Reception and inference run on separate threads, and old frames are dropped when inference falls behind. Set `PIPELINE=single` to compare with a single thread.

| Real equipment | Substitute |
|---|---|
| Camera | A video file looped over RTSP |
| Low-end board | Docker limited to 2 CPUs and 512MB RAM |
| Unstable field network | Delay, packet loss and outages reproduced with `tc netem` |
| Other CPU architecture | Build and behavior checked with QEMU |

## Running

Only Docker Desktop is required.

```bash
docker compose up --build
```

If `media/sample.mp4` exists it is looped; otherwise a test pattern is streamed.
The `edge` log prints a line like this every second (format only):

```
[edge] fps=<measured> frames=<total> dropped=<total> reconnects=<count> infer_ms=<mean> latency_ms=<worst latency> persons=<max count> score=<best score>
```

## Measuring latency

```bash
./scripts/measure_latency.py
```

Runs single and multi pipelines with and without an artificial 100ms inference delay, and writes the results under `results/latency/`.

## Long run (result 4)

```bash
./scripts/soak_test.py                 # 72 hours
./scripts/soak_test.py --minutes 30    # trial
```

Records memory, restarts, disconnects and latency every minute under `results/soak/`, and at the end checks that every logged event reached the receiver. Needs `media/sample.mp4`. On macOS it runs `caffeinate`; keep the lid open and the power connected.

## Device health

Each edge device reports every 5 seconds over MQTT: time since its last processed frame, unsent events, memory and temperature. The receiver marks it `ok`, `stalled` (no frame for 10 s) or `down` (no report for 15 s, or the broker lost the connection) and logs each change.

```bash
C="-f docker-compose.yml -f docker-compose.fleet.yml"   # three virtual devices
docker compose $C up --build -d
./scripts/fleet.py $C
./scripts/fleet_test.py          # breaks devices and times the detection
```

One run on an amd64 cloud container, not the Mac; times are from the start of the `docker compose` command ([raw result](results/fleet/20261228-092726-3b994d3.json)). No false alarm in the 20 s before the first fault.

| Fault | Detected as | After |
|---|---|---|
| Process killed | down | 0.1 s |
| Process frozen (`docker pause`) | down | 12.9 s |
| Camera stopped (three devices) | stalled | 11.0 to 14.4 s |

A device that only lost its uplink also shows as `down`: the receiver cannot tell that apart. A network cut and a restart of the receiver were not tested. The temperature sensor was not available in the container.

## Remote updates

A config (score threshold) and, optionally, a new model can be sent to one device:

```bash
./scripts/push_update.py edge-1 2 --threshold 0.5 --model new.onnx
./scripts/update_test.py         # sends good and bad updates to three devices
```

The device restarts with the new version on trial and keeps it only after 100 frames with mean inference at most 200 ms. It goes back to the previous version if the model does not load, inference is too slow, or the program dies during the trial.

One run on an amd64 cloud container, not the Mac ([raw result](results/update/20261228-123259-7bc2e73.json)):

| Update sent | Outcome |
|---|---|
| Good model and config | Kept |
| Random bytes as the model | Rolled back |
| Half of a model file | Rolled back |
| Too slow (imitated by a 1 ms limit on that device) | Rolled back |
| Process killed during the trial | Rolled back |

Limits: a model that loads and runs fast but detects badly is kept. A program that hangs during the trial is reported as `stalled` but not rolled back. The broker has no authentication, so anyone on that network can send a model: local test network only.

## Several cameras

Set `RTSP_URL` to several URLs separated by commas (up to 16). Each camera has its own queue of 2 frames, and the inference thread takes from the queues in turn, so an overloaded device slows every camera equally instead of starving one.

```bash
./scripts/camera_test.py               # 1, 2, 4 and 8 streams, 3 runs each
./scripts/camera_test.py --delay 20    # slowed down to force overload
```

Streams of the same clip from the local camera server; 2 CPUs, 512 MB; amd64 cloud container, not the Mac and not real hardware. Range over 3 runs ([raw](results/cameras/20261228-124556-b13ab08)):

| Cameras | Frames/s per camera | Dropped | Latency p50 | p95 | Memory |
|---|---|---|---|---|---|
| 1 | 12.0 | 0% | 10–12 ms | 11–17 ms | 44 MiB |
| 2 | 12.0 | 0% | 15–19 ms | 19–29 ms | 48–49 MiB |
| 4 | 11.9–12.0 | 0% | 25–28 ms | 35–62 ms | 58–59 MiB |
| 8 | 11.8–12.0 | 0–1.5% | 44–95 ms | 85–162 ms | 77–78 MiB |

Overloaded on purpose with 20 ms of extra inference time, one run ([raw](results/cameras/20261228-125553-53247c5)):

| Cameras | Frames/s per camera | Dropped | Latency p95 (worst camera) |
|---|---|---|---|
| 2 | 12.3–12.4 | 0% | 59 ms |
| 4 | 8.7 | 27% | 195 ms |
| 8 | 4.3 | 64% | 195 ms |

## Sample videos

Put a clip at `media/sample.mp4` (git-ignored). Development uses `people-detection.mp4` and `one-by-one-person-detection.mp4` from [intel-iot-devkit/sample-videos](https://github.com/intel-iot-devkit/sample-videos), licensed CC BY 4.0.

To save frames with the detected boxes drawn on them:

```bash
SNAPSHOT_DIR=/results/snapshots SNAPSHOT_EVERY=30 docker compose up --build
```

## Target results

Only measured values are filled in.

| # | Topic | What is measured | Result |
|---|---|---|---|
| 1 | Optimization | FP32 vs INT8: speed, memory, accuracy | Measured, see [below](#result-1-quantization) |
| 2 | Real-time behavior | Single vs multi-thread latency p50/p95 | [Measured, detection only](#result-2-latency) |
| 3 | Failure recovery | Lost and duplicated events after a 10-minute outage and forced kills | [106 events, 0 lost, 0 duplicated](#result-3-outage) (one run) |
| 4 | Stability | Memory growth and restart count over 72 hours | [Partial: 59 h 19 m, 0 restarts](#result-4-long-run) (one run, not the Mac) |

### Result 4: long run

One run on an amd64 cloud container (Intel Xeon, 2 CPUs and 512 MB for the edge), commit `f482042`, not the Mac and not real hardware. Planned for 72 hours; it **stopped at 59 h 19 m** when the container was restarted (cause unknown).

| Measure | Value |
|---|---|
| Container restarts, OOM kills | 0, 0 |
| Edge RSS, after 10 minutes and at the end | 83,876 kB → 85,180 kB |
| Receiver RSS, after 10 minutes and at the end | 7,004 kB → 9,600 kB |
| Edge threads and open files | 5 and 12 throughout |
| Disconnects after the first 10 minutes | 0 |
| Events logged / received | 34,400 / 34,400 |
| Largest frame latency per minute, median | 42 ms |
| Minutes with a frame over 500 ms (worst 2,058 ms) | 6 of 3,550 |

- Both memory figures rose early and then nearly stopped: the receiver stayed at 9.6 MB from about 36 hours, and the edge grew 16 kB in the last 23 hours.
- The cause of the latency spikes was not checked.
- The end-of-run comparison was made after the container restart, from the surviving logs and database, so the edge had a chance to resend anything still unsent.
- Raw data: [results/soak/20261223-170525-f482042](results/soak/20261223-170525-f482042)

### Result 1: quantization

YOLOX-Nano, person AP on 4800 COCO val2017 images not used for calibration; speed and memory with 2 CPUs, 512 MB and 2 threads (median of 3 runs of 500 inferences on a synthetic frame).

| Model | Person AP | AP50 | Inference p50 | p95 | Peak memory | File |
|---|---|---|---|---|---|---|
| FP32 | 38.5 | 65.5 | 11.1 ms | 11.7 ms | 54 MB | 3.7 MB |
| INT8, min-max ranges | 1.3 | 2.5 | 6.6 ms | 7.1 ms | 58 MB | 1.2 MB |
| INT8, percentile ranges | 27.9 | 52.2 | 6.8 ms | 7.2 ms | 58 MB | 1.2 MB |
| 16-bit activations, 8-bit weights | 38.4 | 65.5 | 18.5 ms | 19.0 ms | 73 MB | 1.2 MB |

- INT8 is about 40% faster but loses accuracy: 10.6 AP points at best in the settings tried. With 16-bit activations accuracy is kept, but it is slower than FP32. The loss comes from 8-bit activations.
- Memory did not go down with any quantized model.
- The percentile (99.9) was picked after trials on 400 of the evaluation images, so that row is slightly optimistic.
- Apple M5 (ARM64), one machine, not verified on real hardware. The edge program keeps FP32: it is fast enough for the sample video, so no accuracy is traded for speed. Raw result: [results/quantization/20261223-153616-c0488df.json](results/quantization/20261223-153616-c0488df.json)
- Reproduce with `./scripts/quantize_report.py` (needs COCO val2017 under `media/coco/`).

### Result 2: latency

From when a frame was due until **detection** finished (event logic is not implemented yet). Range over 3 runs.

| Pipeline | Added inference delay | p50 | p95 | Frames dropped |
|---|---|---|---|---|
| single | none | 16.8 ms | 18.7–19.2 ms | 0 |
| multi | none | 16.6–17.7 ms | 18.5–20.7 ms | 0 |
| single | 100 ms | 4.63–4.67 s | 8.71–8.76 s | 0 |
| multi | 100 ms | 254–255 ms | 294–295 ms | 107 of about 329 |

- Apple M5, linux/arm64 container limited to 2 CPUs and 512MB, **not verified on real hardware**
- Input: `people-detection.mp4` (768x432, 12fps) looped over RTSP; 30 s measured after 10 s warm-up; commit `8f23e2d`
- With no added delay the two pipelines perform the same. The 100 ms delay is artificial, to stand in for a slower device.
- Single-thread backlog keeps growing, so its figures depend on the 30 s run length.
- Raw data: [results/latency/20261221-173057-8f23e2d-sample](results/latency/20261221-173057-8f23e2d-sample)

Rerun with event logic, storage and sending included, on a different machine (amd64 cloud container, Intel Xeon @ 2.10GHz, 2 CPUs, 512MB), so the values are not comparable with the table above. Range over 3 runs, commit `faf5102`, [raw data](results/latency/20261223-165250-faf5102-sample).

| Pipeline | Added inference delay | p50 | p95 | Frames dropped |
|---|---|---|---|---|
| single | none | 15.3–15.7 ms | 18.0–19.5 ms | 0 |
| multi | none | 14.9–15.9 ms | 18.2–19.9 ms | 0 |
| single | 100 ms | 3.65–3.67 s | 6.76–6.96 s | 0 |
| multi | 100 ms | 241–243 ms | 280–281 ms | 80–85 of about 300 |

### Result 3: outage

10-minute uplink cut with 3 forced kills (SIGKILL) of the edge program during it; the receiver stayed down for a further 30 s after the link returned.

| Events stored on the edge | Received | Lost | Stored twice | Longest delivery delay |
|---|---|---|---|---|
| 106 | 106 | 0 | 0 | 631 s |

- One run, commit `cb11df3`, Apple M5, **not verified on real hardware**. Raw result: [results/outage/20261223-142949-cb11df3.json](results/outage/20261223-142949-cb11df3.json)
- "Lost" means stored on the edge but never received. Events that would have happened while the program was restarting, or a kill between the decision and the commit, are not counted.
- Not covered: packet loss, broker restart, power loss, a full disk.
- Reproduce with `./scripts/outage_test.py`.

### Result 3: crashes at named points

The sender or receiver was made to exit at a chosen point in the code, again and again, using the real store, publisher and receiver with made-up events (no video).

| Process dies | Crashes | Decided | Received | Lost | Committed but lost | Stored twice |
|---|---|---|---|---|---|---|
| before commit | 100 | 546 | 446 | 100 | 0 | 0 |
| after commit | 100 | 546 | 546 | 0 | 0 | 0 |
| sender, after publish | 100 | 2173 | 2164 | 9 | 0 | 0 |
| sender, before marking sent | 100 | 2181 | 2172 | 9 | 0 | 0 |
| receiver, before acknowledging | 67 | 1500 | 1500 | 0 | 0 | 0 |

- **No committed event was lost or stored twice.** An event that is not committed yet dies with the process: the one being stored (before commit), or one another thread was storing when the sending thread crashed. The test stores an event every 5 ms, far more often than a camera would.
- These are process crashes, not power loss. Commit `cb11df3` (batches of 5), Apple M5, not verified on real hardware. Raw result: [results/crash/20261223-141713-cb11df3.json](results/crash/20261223-141713-cb11df3.json)
- Reproduce with `./scripts/crash_test.py`.

### Result 3: delay and packet loss

`tc netem` on what the edge sends on the uplink and on everything the broker sends. Real store, publisher and receiver, made-up events. No event was lost or stored twice in any condition.

Events are sent in batches of up to 50 with one acknowledgement per batch. "Before" is the earlier one-event-at-a-time sender ([result](results/netem/20261223-135315-7b0eb25.json)).

| Condition | Live p50 | Live p95 | Backlog drain before | Backlog drain |
|---|---|---|---|---|
| clean | 10 ms | 514 ms | 1046 /s | 20922 /s |
| delay 100±20 ms | 570 ms | 806 ms | 3.2 /s | 155 /s |
| loss 1% | 28 ms | 514 ms | 997 /s | 7743 /s |
| loss 5% | 214 ms | 513 ms | 235 /s | 1611 /s |
| loss 20% | 459 ms | 1397 ms | 5.0 /s | 120 /s |
| delay 100±20 ms + loss 5% | 721 ms | 1676 ms | 2.3 /s | 96 /s |

- Live: 120 events, one every 500 ms; latency from creation to the receiver's acknowledgement. Backlog: 3000 events (300 in the earlier run) stored as fast as possible.
- The publisher checks for new events every 500 ms, which sets the clean p95.
- At 155 /s a full backlog of 10000 events would take about 1 minute with 100 ms delay; before, about 52 minutes (both calculated, not measured). The clean figure is limited by how fast the test stores events.
- One run each, commit `cb11df3`, Apple M5, not verified on real hardware. Raw result: [results/netem/20261223-141040-cb11df3.json](results/netem/20261223-141040-cb11df3.json)
- Reproduce with `./scripts/netem_test.py`.

## Plan

- [x] Stage 1: simplest version that receives RTSP and detects
  - [x] RTSP reception, FPS output
  - [x] YOLOX-Nano + ONNX Runtime C++ person detection
- [x] Stage 2: thread separation, queue, frame drop policy
- [x] Stage 3: INT8 conversion and comparison
- [ ] Stage 4: MQTT, local storage, retransmission, automatic restart
- [ ] Stage 5: fault injection and 72-hour test
- [ ] Stage 6: documentation, architecture diagram, demo video

No face recognition, LLM chatbot or app until the four results exist. Time goes into system stability rather than model training.

## Measurement environment and limits

- Development machine: MacBook (Apple M5, ARM64). Containers run natively as linux/arm64.
- QEMU is therefore used to check **x86-64 (amd64) compatibility**.
- Speeds measured on the laptop are not the performance of a real ARM board. Figures are reported with the CPU model and resource limits.
- Heat, power, NPU and camera drivers cannot be verified.
