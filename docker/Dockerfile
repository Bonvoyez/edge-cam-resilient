FROM ubuntu:24.04 AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    g++ cmake make pkg-config libavformat-dev libavcodec-dev libavutil-dev
WORKDIR /src
COPY CMakeLists.txt ./
COPY src ./src
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j

FROM ubuntu:24.04
RUN apt-get update && apt-get install -y --no-install-recommends \
    libavformat60 libavcodec60 libavutil58 && rm -rf /var/lib/apt/lists/*
COPY --from=build /src/build/edge /usr/local/bin/edge
ENTRYPOINT ["edge"]
