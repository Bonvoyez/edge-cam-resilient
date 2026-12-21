#!/bin/sh
# MediaMTX가 실행한다. 영상 파일을 실시간 속도로 반복 송출한다.
# RTSP_PORT, MTX_PATH는 MediaMTX가 넣어 준다.
if [ -f /media/sample.mp4 ]; then
    set -- -re -stream_loop -1 -i /media/sample.mp4
else
    set -- -re -f lavfi -i testsrc=size=640x480:rate=30
fi

exec ffmpeg -hide_banner -loglevel warning "$@" \
    -an -c:v libx264 -preset ultrafast -tune zerolatency -pix_fmt yuv420p -g 30 \
    -f rtsp -rtsp_transport tcp "rtsp://localhost:${RTSP_PORT}/${MTX_PATH}"
