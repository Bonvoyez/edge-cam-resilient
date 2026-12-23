# Quantization and accuracy evaluation. Not part of the edge image.
FROM python:3.12-slim
RUN pip install --no-cache-dir onnxruntime==1.32.0 onnx==1.24.0 numpy==2.5.5 \
    opencv-python-headless==5.1.0.95 pycocotools==2.0.11
ADD --checksum=sha256:c789161ed43c8269fcd4e67c67eeeb4e80c622da2eb296a20bc6007bd18a0b7d \
    https://github.com/Megvii-BaseDetection/YOLOX/releases/download/0.1.1rc0/yolox_nano.onnx /opt/yolox_nano.onnx
WORKDIR /work
