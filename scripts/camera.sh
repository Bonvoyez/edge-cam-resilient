#!/bin/sh
# Run by MediaMTX. Loops the video file at real-time speed.
# MediaMTX provides RTSP_PORT and MTX_PATH.
publish="-f rtsp -rtsp_transport tcp rtsp://localhost:${RTSP_PORT}/${MTX_PATH}"
encode="-c:v libx264 -preset ultrafast -pix_fmt yuv420p -g 30"

if [ -f /media/sample.mp4 ]; then
    # Encode once, then loop the packets without decoding them. Decoding while looping
    # stalls the stream for about half a second each time the clip restarts, because the
    # decoder is drained and refilled. No B-frames, so packets are already in send order.
    ffmpeg -hide_banner -loglevel warning -y -i /media/sample.mp4 -an $encode -bf 0 /tmp/loop.mp4 || exit 1
    exec ffmpeg -hide_banner -loglevel warning -re -stream_loop -1 -i /tmp/loop.mp4 -c copy $publish
fi

exec ffmpeg -hide_banner -loglevel warning -re -f lavfi -i testsrc=size=640x480:rate=30 \
    $encode -tune zerolatency $publish
