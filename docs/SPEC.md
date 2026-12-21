# 기술서: edge-cam-resilient

사람과 AI 에이전트(Claude Code, Antigravity)가 함께 작업하기 위한 기준 문서입니다.
코드와 이 문서가 다르면 **코드가 현재 상태**이고, 문서를 같은 작업에서 고칩니다.

- **[확정]** 이미 정했거나 구현한 것
- **[제안]** 아직 구현 전인 초기 설계. 더 나은 근거가 있으면 바꾸고 §12에 기록합니다.

## 1. 목표

네트워크가 끊기고 자원이 부족해도 **이벤트를 잃지 않는** C++ 영상 분석 시스템.
차별점은 AI 모델이 아니라 시스템의 안정성입니다.

반드시 남길 결과 4개:

1. FP32 vs INT8: 속도, 메모리, 정확도
2. 단일 스레드 vs 멀티스레드: 지연 p50/p95
3. 10분 단절, 프로세스 강제 종료 후: 이벤트 유실·중복 건수
4. 72시간 구동: 메모리 증가량, 재시작 횟수

## 2. 지켜야 할 규칙 [확정]

- 결과에는 **실제로 잰 값만** 적습니다. 추정치와 예상치는 적지 않습니다.
- 수치에는 CPU 모델, 컨테이너 제한, 입력 영상 조건, 커밋 해시를 함께 적습니다.
- 가상환경 결과에는 "실기기 미검증"을 유지합니다. QEMU에서 잰 속도는 성능으로 쓰지 않습니다.
- 네 결과가 나오기 전에는 얼굴인식, LLM 챗봇, 앱을 넣지 않습니다.
- 모델 학습에 시간을 많이 쓰지 않습니다.
- `media/`, `models/`, DB 파일은 커밋하지 않습니다. 사람이 찍힌 영상은 리포에 올리지 않습니다.

## 3. 환경 [확정]

| 항목 | 값 |
|---|---|
| 개발 장비 | MacBook, Apple M5 (ARM64) |
| 실행 | Docker Desktop, linux/arm64 컨테이너 |
| 언어 | C++17, CMake |
| 영상 | FFmpeg 라이브러리 (Ubuntu 24.04: libavcodec 60) |
| 추론 | ONNX Runtime 1.32.0 C++ API, CPU |
| 모델 | YOLOX-Nano (YOLOX 0.1.1rc0 릴리스) |
| 가짜 카메라 | MediaMTX v1.22.1 (`-ffmpeg` 이미지, digest 고정) |
| 엣지 제한 | CPU 2코어, RAM 512MB |

호스트에는 FFmpeg와 CMake가 없습니다. **빌드와 실행은 컨테이너에서** 합니다.

```bash
docker compose up --build          # 실행
docker compose logs -f edge        # 로그
docker compose down                # 정리
```

## 4. 현재 상태

### 파일

| 파일 | 역할 |
|---|---|
| `src/main.cpp` | RTSP 접속·재접속, 디코딩, 수신·추론 스레드, 초당 로그 |
| `src/queue.hpp`, `tests/queue_test.cpp` | 가장 오래된 것을 버리는 큐와 테스트 (이미지 빌드 때 실행) |
| `src/detector.{hpp,cpp}` | 전처리, ONNX 추론, 출력 해석, NMS |
| `CMakeLists.txt` | 빌드 (`ORT_DIR` 기본값 `/opt/onnxruntime`) |
| `docker/Dockerfile` | ORT·모델을 체크섬 고정으로 받고 빌드 |
| `docker-compose.yml` | `camera`, `edge` 서비스 |
| `config/mediamtx.yml`, `scripts/camera.sh` | `media/sample.mp4` 반복 송출, 없으면 테스트 패턴 |

### 동작 [확정]

- RTSP over TCP 수신. 5초 동안 읽기가 끝나지 않으면 중단하고, 1초 뒤 재접속합니다.
- `PIPELINE=multi`(기본): 수신·디코딩과 추론을 다른 스레드에서 합니다. `single`: 한 스레드(비교 기준선). ORT intra-op 스레드 2개.
- `QUEUE_SIZE`(기본 2): 가득 차면 가장 오래된 프레임을 버립니다. `INFER_DELAY_MS`(기본 0): 느린 추론을 흉내 냅니다.
- 로그: `[edge] fps= frames= dropped= reconnects= infer_ms= lag_ms= persons= score=`
  - `fps`와 `frames`는 **추론까지 마친** 프레임입니다.
  - `lag_ms`는 영상 시각에 비해 밀린 정도의 구간 최댓값이며, 접속 중 가장 빨랐던 때를 0으로 봅니다. **수신부터 판단까지의 지연이 아닙니다.**
  - `infer_ms`는 전처리+추론+후처리의 구간 평균, `persons`는 구간 중 **한 프레임의 최대 인원**입니다.
- 환경 변수: `RTSP_URL`(필수, 또는 첫 번째 인자), `MODEL_PATH`(기본 `/opt/models/yolox_nano.onnx`)

### 모델 입출력 [확정]

- 입력 `images`: 1x3x416x416, **BGR, 0~255 (정규화 없음)**, 왼쪽 위 정렬 letterbox, 여백 114
- 출력 `output`: 1x3549x85. 격자 디코딩 전 값입니다.
  - `xy = (out + grid) * stride`, `wh = exp(out) * stride`, stride 8/16/32
  - 점수 = objectness × class[0] (사람)
- 점수 임계값 0.4, NMS IoU 0.45 (코드 상수)

### 확인한 것 / 못 한 것

| 확인함 | 확인 못 함 |
|---|---|
| linux/arm64 빌드와 실행 | **사람이 실제로 탐지되는지** |
| 테스트 패턴 640x480 30fps 수신 | 실제 영상 파일(`sample.mp4`) 입력 |
| 카메라 중지·일시정지 후 재접속 | amd64 빌드 |
| 추론이 에러 없이 실행됨 | 장시간 구동 |

### 알려진 문제

- `single`에서는 추론이 프레임 간격(33ms)보다 느리면 지연이 계속 쌓입니다. (의도한 기준선)
- 시작·재접속 직후 몰려 들어오는 프레임 일부가 버려집니다.
- `detect()`가 실패하면 종료 코드 1로 끝내고 compose의 재시작에 맡깁니다.
- 시작 직후 `DESCRIBE failed: 404`가 한 번 나올 수 있습니다. 카메라가 송출하기 전에 접속해서이며 재시도로 해결됩니다.
- 끊기거나 멈춘 동안에는 상태 로그가 나오지 않습니다.
- 자동 테스트는 큐에만 있습니다.

## 5. 목표 구조 [제안]

```mermaid
flowchart LR
    C[카메라 RTSP] --> R[수신·디코딩 스레드]
    R -->|최신 프레임 큐| I[추론 스레드]
    I -->|탐지 결과| J[이벤트 판단]
    J -->|INSERT| DB[(SQLite)]
    DB --> P[전송 스레드]
    P -->|MQTT QoS 1| B[Mosquitto] --> U[관제 화면]
```

핵심 원칙: **이벤트는 먼저 디스크에 저장하고, 그 다음에 전송합니다.** 전송 실패나 프로세스 종료가 이벤트를 지우지 않습니다.

## 6. 스레드와 프레임 드롭 [확정, 전송 스레드는 제안]

- 수신·디코딩, 추론, 전송을 각각 한 스레드로 분리합니다.
- 수신→추론 큐는 크기가 고정된 큐(시작값 1~2)이며, 가득 차면 **가장 오래된 프레임을 버립니다.** 버린 수를 셉니다.
- 디코딩은 건너뛰지 않습니다. H.264는 앞 프레임에 의존하므로 디코딩한 뒤에 버립니다.
- 종료 시 모든 스레드가 깨어나 join되어야 합니다.
- **비교 기준선을 남깁니다:** 현재의 단일 스레드 동작을 실행 옵션(`PIPELINE=single|multi`)으로 유지합니다.

## 7. 이벤트 [제안]

"사람 탐지 프레임"이 아니라 "사람이 나타난 사건"을 하나의 이벤트로 봅니다.

- `enter`: 최근 N프레임 중 M프레임 이상에서 탐지 (시작값 5 중 3)
- `exit`: T초 동안 탐지 없음 (시작값 2초)
- 객체 추적과 ROI는 처음에는 넣지 않습니다.
- 판단 로직은 영상·모델 없이 테스트할 수 있게 별도 파일(`src/event.{hpp,cpp}`)로 둡니다.

## 8. 저장과 전송 [제안]

```sql
CREATE TABLE events (
  seq        INTEGER PRIMARY KEY AUTOINCREMENT,
  event_id   TEXT NOT NULL UNIQUE,   -- <device_id>-<boot_id>-<n>
  type       TEXT NOT NULL,          -- enter | exit
  ts_ms      INTEGER NOT NULL,       -- UTC epoch ms
  persons    INTEGER NOT NULL,
  score      REAL NOT NULL,
  sent_at_ms INTEGER                 -- NULL이면 미전송
);
```

- WAL 모드. `synchronous` 값은 유실 측정 결과와 함께 정하고 기록합니다.
- MQTT 토픽: `edge/<device_id>/events`, QoS 1
- payload: `{"event_id","type","ts_ms","persons","score"}`
- **broker의 확인(PUBACK)을 받은 뒤에만** `sent_at_ms`를 기록합니다. 미전송은 `seq` 순서로 다시 보냅니다.
- QoS 1은 중복이 생길 수 있습니다. 수신 측이 `event_id`로 걸러냅니다.
- 오래된 전송 완료 이벤트는 삭제해 디스크가 무한히 늘지 않게 합니다. 미전송 이벤트의 상한과 초과 시 정책도 정해야 합니다.

## 9. 측정과 장애 주입 [제안]

측정 스크립트는 `scripts/`에, 원본 결과(CSV)와 조건은 `results/`에 둡니다.

| 결과 | 방법 | 정의와 주의 |
|---|---|---|
| FP32 vs INT8 | 같은 영상·같은 제한으로 반복 측정 | 속도는 추론만 잰 값과 전체 처리를 구분. 메모리는 컨테이너 사용량. 정확도는 라벨이 있는 평가 세트(예: COCO val2017의 person)의 AP |
| 지연 p50/p95 | 프레임을 받은 시각부터 이벤트 판단 완료까지 | monotonic clock 사용. 버린 프레임 수를 함께 적음 |
| 유실·중복 | 생성한 `event_id`(DB)와 수신한 `event_id`(수신 로그) 비교 | 유실 = 생성 − 수신(고유), 중복 = 수신 총수 − 수신 고유 |
| 72시간 | 1분마다 컨테이너 메모리와 재시작 횟수 기록 | 맥이 잠들지 않게 `caffeinate` 사용. 초기 안정화 구간을 따로 표시 |

- INT8 보정(calibration) 데이터와 평가 데이터는 겹치지 않게 합니다. YOLOX의 출력부는 양자화하면 정확도가 크게 떨어질 수 있으니 제외하는 경우도 비교합니다.
- **10분 단절은 엣지↔브로커 구간**을 끊습니다. 카메라는 현장에 함께 있다고 가정합니다. compose 네트워크를 `camera-net`과 `uplink-net`으로 나누고 `docker network disconnect`로 uplink만 끊습니다.
- 지연·손실은 `tc netem`을 씁니다. `NET_ADMIN` 권한과 `iproute2`가 필요합니다. netem은 기본적으로 **나가는 패킷**에만 적용되므로, 영상 수신 손실은 카메라 쪽에 걸어야 합니다.
- 강제 종료는 `docker kill`(SIGKILL)로 하고, 종료 시점을 바꿔 여러 번 반복합니다.

## 10. 작업 목록

위에서부터 진행합니다. `담당`에 이름을 적고 시작합니다.

| ID | 작업 | 주로 만지는 곳 | 완료 조건 | 담당 | 상태 |
|---|---|---|---|---|---|
| T1 | 사람 영상으로 탐지 검증 | `src/detector.cpp` | 사람이 있는 프레임과 없는 프레임의 결과를 눈으로 대조 (박스를 그린 이미지 저장) | | 대기 (영상 필요) |
| T2 | 이벤트 판단 + 단위 테스트 | `src/event.*`, `tests/` | 가짜 탐지 열로 enter/exit 테스트 통과 | | 대기 |
| T3 | 스레드 분리 + 드롭 정책 | `src/main.cpp`, `src/queue.hpp` | single/multi 전환, 드롭 수 로그, 정상 종료 | Claude Code | PR 검토 대기 |
| T4 | 지연 측정 p50/p95 | `src/`, `scripts/`, `results/` | 결과 2 CSV | | T3 이후 |
| T5 | INT8 변환과 비교 | `tools/quantize/` | 결과 1 표 | | 대기 |
| T6 | SQLite 저장 | `src/store.*` | 강제 종료 후 저장된 이벤트가 남음 | | T2 이후 |
| T7 | MQTT 전송·재전송 | `src/publisher.*`, `docker-compose.yml` | 브로커를 내렸다 올려도 모두 도착 | | T6 이후 |
| T8 | 수신 측 + 간단한 관제 화면 | `dashboard/` | 중복 제거, 목록 표시 | | T7과 병행 가능 |
| T9 | 장애 주입 스크립트 | `scripts/`, `results/` | 결과 3 | | T7, T8 이후 |
| T10 | 72시간 테스트 | `scripts/`, `results/` | 결과 4 | | 마지막 |

`src/main.cpp`와 `docker-compose.yml`은 여러 작업이 겹치므로 **한 번에 한 작업만** 수정합니다.

## 11. 협업 방식

- 시작 전: `git pull`, §10의 담당·상태를 갱신합니다.
- 작업마다 브랜치 하나: `feat/T2-event`. `main`에는 PR로 합칩니다.
- 두 에이전트가 동시에 작업하면 **폴더를 따로** 씁니다. 같은 작업 폴더를 함께 쓰지 않습니다.

```bash
git worktree add ../edge-cam-T5 -b feat/T5-int8
```

- 끝낼 때: 컨테이너 빌드와 실행을 확인하고, PR에 **확인한 것과 확인 못 한 것**을 나눠 적습니다.
- 다른 쪽이 만든 PR은 가능하면 상대 에이전트가 검토합니다.

코드 규칙: C/C++ 자원은 RAII로 관리, `-Wall -Wextra` 경고 없이, 주석과 문서는 한국어, 의존성과 모델은 버전 고정.

## 12. 결정 기록

| 날짜 | 결정 | 이유 |
|---|---|---|
| 2026-12-21 | OpenCV 대신 FFmpeg 라이브러리 직접 사용 | 타임아웃·재접속을 직접 제어 |
| 2026-12-21 | QEMU는 amd64 호환성 확인에 사용 | 개발 장비가 ARM64 |
