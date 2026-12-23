# ONNX Runtime and the model are downloaded with pinned versions and checksums.
FROM ubuntu:24.04 AS ort-arm64
ADD --checksum=sha256:81a46251dd90da4122f4b9ceb4433f836fbc79ee1eddffca7c09033af81a1939 \
    https://github.com/microsoft/onnxruntime/releases/download/v1.32.0/onnxruntime-linux-aarch64-1.32.0.tgz /ort.tgz

FROM ubuntu:24.04 AS ort-amd64
ADD --checksum=sha256:bb169b7e374731730d2ae406fb39de7be4b315f413a9132efe896261c31bb503 \
    https://github.com/microsoft/onnxruntime/releases/download/v1.32.0/onnxruntime-linux-x64-1.32.0.tgz /ort.tgz

FROM ort-${TARGETARCH} AS ort
RUN mkdir /opt/onnxruntime && tar -xzf /ort.tgz -C /opt/onnxruntime --strip-components=1

FROM ubuntu:24.04 AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    g++ cmake make pkg-config libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libsqlite3-dev libmosquitto-dev
COPY --from=ort /opt/onnxruntime /opt/onnxruntime
WORKDIR /src
COPY CMakeLists.txt ./
COPY src ./src
COPY tests ./tests
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j \
    && ctest --test-dir build --output-on-failure

FROM ubuntu:24.04
RUN apt-get update && apt-get install -y --no-install-recommends \
    libavformat60 libavcodec60 libavutil58 libswscale7 libsqlite3-0 libmosquitto1 && mkdir /data && rm -rf /var/lib/apt/lists/*
COPY --from=ort /opt/onnxruntime/lib/ /usr/local/lib/
RUN ldconfig
ADD --checksum=sha256:c789161ed43c8269fcd4e67c67eeeb4e80c622da2eb296a20bc6007bd18a0b7d --chmod=644 \
    https://github.com/Megvii-BaseDetection/YOLOX/releases/download/0.1.1rc0/yolox_nano.onnx /opt/models/yolox_nano.onnx
COPY --from=build /src/build/edge /src/build/receiver /src/build/crash_driver /src/build/bench /usr/local/bin/
# ONNX Runtime would otherwise try to upload telemetry to Microsoft.
ENV ORT_DISABLE_TELEMETRY=1
ENTRYPOINT ["edge"]
