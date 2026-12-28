# Technical spec: edge-cam-resilient

The shared reference for people and AI agents (Claude Code, Antigravity) working on this project.
If the code and this document disagree, **the code is the current state**; fix the document in the same task.

- **[Decided]** already agreed or implemented
- **[Proposed]** initial design, not yet implemented. Change it if you have a better reason, and record it in §12.

## 1. Goal

A C++ video analytics system that **does not lose events** when the network drops and resources are scarce.
What sets it apart is system stability, not the AI model.

Four results that must be produced:

1. FP32 vs INT8: speed, memory, accuracy
2. Single thread vs multi-thread: latency p50/p95
3. After a 10-minute outage and forced process kills: lost and duplicated events
4. 72-hour run: memory growth and restart count

### Extended goal: operate a fleet of edge devices [Proposed]

The target is AIoT work, so the project should grow from one camera program into **a system that deploys and operates edge devices**. The code so far is the device side. The four results above still come first.

| Priority | Addition | Done when |
|---|---|---|
| 1 | Delivery and loss verification (T7–T9, T11) | A fault matrix states, per scenario, how many events were lost or duplicated |
| 2 | Fleet management (T12, T13) | Several virtual devices report health; config and model can be updated remotely and rolled back |
| 3 | On-device performance (T5, T14) | INT8 comparison; several cameras on 2 CPUs with a stated degradation policy |
| 4 | One run on a real ARM board | The same scripts run on hardware |

Candidate headline, filled in only with measured values: "Handled __ cameras on a 2-CPU device; __ events lost under the defined conditions across __ injected faults."

## 2. Rules [Decided]

- Results contain **only measured values**. No estimates or expectations.
- Every figure records the CPU model, container limits, input video conditions and commit hash.
- Keep the "not verified on real hardware" label on virtual-environment results. Do not report QEMU speeds as performance.
- No face recognition, LLM chatbot or app until the four results exist.
- Do not spend much time on model training.
- Do not commit `media/`, `models/` or database files. Never push footage of people to the repo.

## 3. Environment [Decided]

| Item | Value |
|---|---|
| Development machine | MacBook, Apple M5 (ARM64) |
| Runtime | Docker Desktop, linux/arm64 containers |
| Language | C++17, CMake |
| Video | FFmpeg libraries (Ubuntu 24.04: libavcodec 60) |
| Inference | ONNX Runtime 1.32.0 C++ API, CPU |
| Model | YOLOX-Nano (YOLOX 0.1.1rc0 release) |
| Fake camera | MediaMTX v1.22.1 (`-ffmpeg` image, pinned by digest) |
| Edge limits | 2 CPUs, 512MB RAM |

The host has no FFmpeg or CMake. **Build and run inside containers.**

```bash
docker compose up --build          # run
docker compose logs -f edge        # logs
docker compose down                # clean up
```

## 4. Current state

### Files

| File | Role |
|---|---|
| `src/main.cpp` | RTSP connect/reconnect, decoding, receive and inference threads, per-second log |
| `src/queue.hpp`, `tests/queue_test.cpp` | Drop-oldest queue and its test (run during the image build) |
| `src/store.{hpp,cpp}`, `tests/store_test.cpp` | SQLite event log and its test |
| `src/event.{hpp,cpp}`, `tests/event_test.cpp` | enter/exit event logic and its tests |
| `src/snapshot.{hpp,cpp}` | Saves frames with boxes (debug) |
| `src/detector.{hpp,cpp}` | Preprocessing, ONNX inference, output decoding, NMS |
| `CMakeLists.txt` | Build (`ORT_DIR` defaults to `/opt/onnxruntime`) |
| `docker/Dockerfile` | Fetches ORT and the model with pinned checksums, then builds |
| `docker-compose.yml` | `camera` and `edge` services |
| `config/mediamtx.yml`, `scripts/camera.sh` | Loop `media/sample.mp4` (encoded once at start, then looped without decoding), or a test pattern if absent |
| `src/health.*`, `src/health_reporter.*` | Device health report and fleet state (T12) |
| `scripts/fleet.py`, `scripts/fleet_test.py`, `docker-compose.fleet.yml` | Three virtual devices, status table and fault detection test (T12) |
| `src/update.*`, `scripts/push_update.py`, `scripts/update_test.py` | Config and model updates with rollback (T13) |
| `scripts/camera_test.py` | 1, 2, 4 and 8 camera streams on one device (T14) |
| `scripts/soak_test.py` | Long run: samples memory, restarts and disconnects, then compares logged and received event ids (T10) |

### Behavior [Decided]

- Receives RTSP over TCP. A read that does not finish within 5 seconds is aborted, and it reconnects 1 second later.
- `PIPELINE=multi` (default): receive/decode and inference run on different threads. `single`: one thread (baseline). ORT uses 2 intra-op threads.
- `QUEUE_SIZE` (default 2): when full, the oldest frame is dropped. `INFER_DELAY_MS` (default 0): simulates slow inference.
- Log: `[edge] fps= frames= dropped= reconnects= infer_ms= latency_ms= persons= score=`
  - `fps` and `frames` count frames that **finished inference**.
  - `latency_ms` is the window maximum of the time from when a frame was due (stream timestamp + smallest receive delay on this connection) until detection finished. Unread backlog in socket buffers is included; the constant camera-to-edge transport floor is not.
  - `infer_ms` is the window mean of preprocessing + inference + postprocessing. `persons` is the **highest count in a single frame** in the window.
- Environment variables: `RTSP_URL` (required, or the first argument), `MODEL_PATH` (default `/opt/models/yolox_nano.onnx`), `LATENCY_CSV` (per-frame CSV path, empty = off), `WARMUP_S` (no CSV rows and no artificial delay at the start)
- ONNX Runtime telemetry is disabled (`ORT_DISABLE_TELEMETRY=1` in the image).
- Latency measurement: `./scripts/measure_latency.py` writes per-frame CSVs, `summary.csv` and `conditions.json` to `results/latency/<run>/`. Test-pattern runs are git-ignored.

### Model input and output [Decided]

- Input `images`: 1x3x416x416, **BGR, 0–255 (no normalization)**, top-left aligned letterbox, padding 114
- Output `output`: 1x3549x85, values before grid decoding
  - `xy = (out + grid) * stride`, `wh = exp(out) * stride`, strides 8/16/32
  - score = objectness × class[0] (person)
- Score threshold 0.4, NMS IoU 0.45 (constants in code)

### Verified and not verified

| Verified | Not verified |
|---|---|
| linux/arm64 build and run | Detection accuracy on a labeled set |
| linux/amd64 build and run (cloud container, native) | |
| Person detection, checked by eye on 40 snapshots of two sample videos | |
| Reconnection after stopping or pausing the camera | Long runs |
| Latency, single vs multi, on `people-detection.mp4` | Latency including event logic |

### Known issues

- In `single` mode, backlog keeps growing when inference is slower than the frame interval (33ms). This is the intended baseline. After tens of seconds MediaMTX starts discarding frames and then disconnects the slow reader, so single-mode p50/p95 depend on the run length; always report it. `dropped` counts only the edge queue, not frames the server discarded.
- Some of the frames that arrive in a burst right after start or reconnect are dropped.
- If `detect()` fails, the process exits with code 1 and compose restarts it.
- `DESCRIBE failed: 404` may appear once at startup, because the edge connects before the camera publishes. The retry resolves it.
- No status log is printed while disconnected or stalled.
- Only the queue, the event logic and the store have automated tests.
- Heavily cut-off people (at the frame edge, or only a leg visible) were missed in 2 of 40 snapshots. The 2 s exit timeout covers short misses.
- Fixed: the fake camera used to stall for about 0.55 s at each loop (it decoded while looping), raising `latency_ms`. It now loops already-encoded packets; a 90 s check with a 20 s clip on amd64 showed no gap over 150 ms. Latency results from before this change were measured within one pass of the clip.
- Joining the looped stream can print `Missing reference picture` once at connect time.
- `SNAPSHOT_DIR`, `SNAPSHOT_EVERY`, `SNAPSHOT_LIMIT` save frames with boxes (debug only).

## 5. Target architecture [Proposed]

```mermaid
flowchart LR
    C[Camera RTSP] --> R[Receive/decode thread]
    R -->|latest-frame queue| I[Inference thread]
    I -->|detections| J[Event logic]
    J -->|INSERT| DB[(SQLite)]
    DB --> P[Publish thread]
    P -->|MQTT QoS 1| B[Mosquitto] --> U[Dashboard]
```

Core principle: **write an event to disk first, then send it.** A failed send or a killed process must not erase it.

## 6. Threads and frame drop [Decided; the publish thread is Proposed]

- Receive/decode, inference and publishing each get one thread.
- The receive→inference queue has a fixed size (start with 1–2). When full it **drops the oldest frame** and counts the drop.
- Decoding is never skipped. H.264 frames depend on earlier ones, so frames are dropped after decoding.
- On shutdown every thread must wake up and be joined.
- **Keep a baseline:** the single-thread behavior stays available (`PIPELINE=single|multi`).

## 7. Events [Decided]

One event is "a person appeared", not "a frame with a person".

- `enter`: detected in at least 3 of the last 5 processed frames
- `exit`: nothing detected for 2 seconds, measured from the time frames were received (monotonic clock)
- A frame arriving after a gap of 2 seconds or more first ends the current visit, and older hits are discarded. While no frames arrive at all (camera down), no exit is emitted until they resume.
- No exit is emitted on shutdown.
- `persons` and `score` are the highest values in the entering window (`enter`) or during the visit (`exit`).
- No object tracking or ROI at first.
- The logic lives in `src/event.{hpp,cpp}` and is tested without video or a model (`tests/event_test.cpp`).
- Each event is stored (§8), then logged: `[edge] event id= type= ts_ms= persons= score=`. `id` is `<DEVICE_ID, default edge-1>-<process start ms>-<n>`.
- Checked by eye against one-frame-per-second sheets: `people-detection.mp4` gave 4 visits / 8 events, `one-by-one-person-detection.mp4` gave 6 visits / 12 events, matching the footage. These are easy clips (fixed camera, clear gaps between visits).

## 8. Storage and delivery [Decided]

```sql
CREATE TABLE events (
  seq        INTEGER PRIMARY KEY AUTOINCREMENT,
  event_id   TEXT NOT NULL UNIQUE,   -- <device_id>-<boot_id>-<n>
  type       TEXT NOT NULL,          -- enter | exit
  ts_ms      INTEGER NOT NULL,       -- UTC epoch ms
  persons    INTEGER NOT NULL,
  score      REAL NOT NULL,
  sent_at_ms INTEGER                 -- NULL means not sent
);
```

- Implemented in `src/store.{hpp,cpp}`: WAL mode, `synchronous=FULL` (events are rare, so syncing every commit is affordable). The log line for an event is printed only after the commit.
- Database path `DB_PATH` (default `/data/events.db`) on the named volume `edge-data`. `docker compose down -v` deletes it.
- A storage failure ends the process with exit code 1; that event is lost and compose restarts the program.
- `scripts/kill_test.py`: 20 SIGKILLs at random moments (seed 1, commit `0251840`) gave 36 logged and 36 stored events, 0 missing, 0 duplicates, integrity ok. This does not cover power loss, a kill between the decision and the commit, or delivery.
- After a kill during a visit, the new process emits a new `enter`, so the old `enter` never gets an `exit`.
- No retention or size limit yet (T7).
- MQTT topics: `edge/<device_id>/events` and `edge/<device_id>/ack`, QoS 1. `device_id` is limited to letters, digits, `-` and `_`.
- Payload: `{"event_id","type","ts_ms","persons","score"}` (`src/message.{hpp,cpp}`).
- `src/publisher.{hpp,cpp}` sends unsent events oldest first in batches of up to `BATCH_SIZE` (default 50, one JSON object per line), one batch in flight, on its own thread and database connection. It sets `sent_at_ms` **only when the receiver acknowledges that it stored the event**; a broker PUBACK is not enough, because the broker drops messages nobody is subscribed to. Without an acknowledgement within 5 s it sends again.
- `src/receiver.cpp` stores a batch in one transaction, each `event_id` once, then acknowledges it with the last id (also for duplicates). A batch with a malformed line is rejected whole.
- Backlog limit `MAX_UNSENT` (default 10000): the oldest unsent events are dropped and counted in the `dropped` table. The newest 10000 delivered events are kept.
- `MQTT_HOST` empty disables sending.
- The broker has no authentication or TLS and publishes no port on the host. This is acceptable only on the local virtual network.
- `scripts/outage_test.py` (commit `9f4bb55`): 600 s uplink cut, 3 SIGKILLs, receiver down 30 s more: 106 stored, 106 received, 0 lost, 0 stored twice, longest delay 695 s. One run.

### Crash points [Decided]

- `CRASH_AT=<name>` makes the process exit at once (`_exit(137)`) on the `CRASH_AFTER`th pass; unset, it does nothing. Names: `before_commit`, `after_commit`, `after_publish` (handed to the MQTT library, possibly not yet on the wire), `before_mark_sent`, `receiver_before_ack`.
- `scripts/crash_test.py` with `src/crash_driver.cpp` (commit `2858227`, result `results/crash/20261223-132940-2858227.json`): no committed event lost or stored twice in 467 crashes. Uncommitted events are lost (100 of 546 at `before_commit`; 10 and 4 at the two sender points, where the storing thread was interrupted).
- MQTT sockets and the broker use TCP_NODELAY. Without it, delivery took about 85 ms per event; with it, 2-3 ms (short local runs).

### Delay and loss [measured]

- `scripts/netem_test.py` runs `tc` from a helper container (`docker/netem.Dockerfile`) in the network namespace of the edge and broker, so application containers need no `NET_ADMIN`.
- Result (commit `7b0eb25`, `results/netem/20261223-135315-7b0eb25.json`): nothing lost or stored twice; drain rate falls from about 1000 /s to 3.2 /s with 100 ms delay.
- **Decided (owner):** batches with one acknowledgement (§8). Drain rate with 100 ms delay went from 3.2 /s to 155 /s (commit `cb11df3`, `results/netem/20261223-141040-cb11df3.json`). Crash test (`results/crash/20261223-141713-cb11df3.json`) and outage test (`results/outage/20261223-142949-cb11df3.json`) were rerun on the same commit.
- Open: the 500 ms polling delay for new events.

### Quantization [measured]

- Tools in `tools/quantize/` (ONNX Runtime 1.32.0, QDQ, per-channel weights, opset raised to 13), `src/bench.cpp` and `scripts/quantize_report.py`. Result: `results/quantization/20261223-153616-c0488df.json` (commit `c0488df`).
- 8-bit activations cost accuracy (AP 38.5 to 1.3 with min-max, 27.9 with percentile ranges). Keeping the output layers in FP32 did not help (`results/quantization/20261223-151719-897362d.json`). 16-bit activations keep accuracy (38.4) but run slower than FP32.
- **Decided (owner):** the edge keeps FP32. At about 11 ms per inference it is well within the frame interval of the 12 fps sample video, so there is no reason yet to give up accuracy. INT8 with percentile ranges stays an option for a slower device or more cameras (T14).

### Updates (T13)

- Topic `edge/<device_id>/update`, retained, QoS 1. Payload: `u1 <version> <score threshold> <model bytes>\n` followed by the model (none keeps the current one). The broker's `max_packet_size` is raised for this.
- A version not higher than one already received is ignored. The state is written to `/data/update/` before the program exits to restart.
- Trial: `UPDATE_TRIAL_FRAMES` (100) frames after the first 5, mean inference at most `UPDATE_MAX_INFER_MS` (200). A second start without a commit rolls back; a stop by SIGTERM allows one more try.
- The health report carries the committed and the last rolled-back version. No authentication or signature: local test network only.

## 9. Measurement and fault injection [Proposed]

Measurement scripts go in `scripts/`; raw results (CSV) and conditions go in `results/`.

| Result | Method | Definitions and cautions |
|---|---|---|
| FP32 vs INT8 | Repeated runs with the same video and limits | Separate inference-only speed from end-to-end. Memory is container usage. Accuracy is AP on a labeled set (e.g. the person class of COCO val2017) |
| Latency p50/p95 | From when a frame was due until the decision is done (detection only for now; add event logic after T2) | Use a monotonic clock. Report the number of dropped frames too |
| Loss and duplicates | Compare generated `event_id`s (DB) with received ones (receiver log) | loss = generated − unique received; duplicates = total received − unique received |
| 72 hours | Record container memory and restart count every minute | Use `caffeinate` so the Mac does not sleep. Mark the initial warm-up period separately |

- `scripts/soak_test.py` (default 72 h, one sample a minute) writes `samples.csv`, `conditions.json` and `summary.json` to `results/soak/<run>/`. Memory is the process RSS and anonymous memory; the first 10 minutes are left out of the memory and latency figures. Restarts are Docker's automatic restart count. It stops the camera at the end, then compares the event ids in the edge log with the receiver database. A forced restart was checked to show up in the count (2-3 minute runs, amd64).
- 30-minute trial (commit `014e817`, `results/soak/20261223-153318-014e817`; amd64 cloud container on an Intel Xeon, not the Mac): no restarts, edge RSS 88860 kB in every sample after warm-up, one disconnect at startup only, largest per-frame latency after warm-up 102 ms, 290 events logged and 290 received. A trial of the tool, not result 4.
- Long run (commit `f482042`, `results/soak/20261223-170525-f482042`; same kind of cloud container): stopped at 59 h 19 m of 72 by a container restart. No restarts before that, edge RSS 83,876 → 85,180 kB, receiver RSS 7,004 → 9,600 kB, no disconnects after warm-up, 34,400 events logged and 34,400 received (compared after the restart). 6 of 3,550 minutes had a frame over 500 ms (worst 2,058 ms; cause not checked). A full 72-hour run has not been done.
- INT8 calibration data and evaluation data must not overlap. Quantizing the YOLOX output head can cost a lot of accuracy, so also compare with it excluded.
- **The 10-minute outage cuts the edge↔broker link.** The camera is assumed to be on site. Split the compose network into `camera-net` and `uplink-net`, and cut only the uplink with `docker network disconnect`.
- Use `tc netem` for delay and loss. It needs `NET_ADMIN` and `iproute2`. netem applies to **outgoing packets** by default, so loss on incoming video must be set on the camera side.
- Force kills with `docker kill` (SIGKILL), repeated at different moments.

## 10. Task list

Work from the top. Put your name under `Owner` before starting.

| ID | Task | Main files | Done when | Owner | Status |
|---|---|---|---|---|---|
| T1 | Verify detection on footage of people | `src/detector.cpp` | Results for frames with and without people are checked by eye (save images with boxes) | Claude Code | Done (checked by eye, not an accuracy measurement) |
| T2 | Event logic + unit tests | `src/event.*`, `tests/` | enter/exit tests pass on fake detection sequences | Claude Code | Done |
| T3 | Thread separation + drop policy | `src/main.cpp`, `src/queue.hpp` | single/multi switch, drop count logged, clean shutdown | Claude Code | Done |
| T4 | Latency p50/p95 measurement | `src/`, `scripts/`, `results/` | CSV for result 2 | Claude Code | Rerun with event logic on an amd64 cloud container; not rerun on the Mac |
| T5 | INT8 conversion and comparison | `tools/quantize/` | Table for result 1 | Claude Code | Done |
| T6 | SQLite storage | `src/store.*` | Stored events survive a forced kill | Claude Code | Done |
| T7 | MQTT publish and retry | `src/publisher.*`, `docker-compose.yml` | Everything arrives after the broker goes down and comes back | Claude Code | Done |
| T8 | Receiver + simple dashboard | `dashboard/` | Removes duplicates, lists events | | Receiver done; dashboard open |
| T9 | Fault injection scripts | `scripts/`, `results/` | Result 3 | Claude Code | Done |
| T10 | 72-hour test | `scripts/`, `results/` | Result 4 | Claude Code | Partial run of 59 h 19 m recorded; full 72 hours not done |
| T11 | Crash-point injection | `src/`, `scripts/` | The process is killed at named points (before commit, after publish, before marking sent) in repeated automated runs | Claude Code | Done |
| T12 | Device health and fleet view | `src/`, `scripts/`, `docker-compose.fleet.yml` | Several virtual devices show up with status; a dead one is detected | Claude Code | Done with a terminal table (no web view; that needs T8). One test run on amd64, not on the Mac |
| T13 | Remote config and model update with rollback | `src/`, `scripts/` | A bad update is rolled back automatically | Claude Code | Done for load failure, slow inference and death during the trial. One run on amd64; hang during the trial not handled |
| T14 | Several cameras on one device | `src/` | Per-camera drop policy, measured with 1, 2, 4 and 8 streams | Claude Code | Done on amd64: one queue of 2 per camera, served in turn. Not run on the Mac |

Order: T7, T8, T9, T11, then T12, T13, then T5, T14. T10 runs last on the finished system.

Several tasks touch `src/main.cpp` and `docker-compose.yml`, so **only one task edits them at a time**.

## 11. Collaboration

- Before starting: `git pull`, then update owner and status in §10.
- One branch per task, such as `feat/T2-event`. Merge into `main` through a PR.
- When two agents work at once, use **separate folders**. Never share one working folder.

```bash
git worktree add ../edge-cam-T5 -b feat/T5-int8
```

- When finishing: check the container build and run, and list **what was verified and what was not** in the PR.
- Where possible, the other agent reviews the PR.
- Design decisions belong to the project owner: an agent lays out the options and trade-offs, the owner chooses, and §12 records why.

Code rules: manage C/C++ resources with RAII, no warnings under `-Wall -Wextra`, comments and documentation in English, pin dependency and model versions.

## 12. Decision log

| Date | Decision | Reason |
|---|---|---|
| 2026-12-21 | Use FFmpeg libraries directly instead of OpenCV | Direct control over timeouts and reconnection |
| 2026-12-21 | Use QEMU to check amd64 compatibility | The development machine is ARM64 |
| 2026-12-21 | Full backlog drops the oldest unsent event (owner's choice) | Simple to verify; recent state matters most after recovery. An intrusion-alarm use might prefer keeping the oldest |
| 2026-12-21 | Delivery is confirmed by the receiver, not by broker PUBACK | A receiver that is down must not lose events |
| 2026-12-23 | Send events in batches, one acknowledgement per batch (owner's choice over one-at-a-time and several in flight) | Fewer round trips on slow links while order and simple tracking stay |
| 2026-12-24 | Edge keeps the FP32 model (owner's choice over INT8 and further INT8 work) | INT8 was faster but lost at least 10.6 AP points in the settings tried; FP32 is fast enough for now |
| 2026-12-21 | SQLite `synchronous=FULL` | Few writes; an event must survive once logged |
