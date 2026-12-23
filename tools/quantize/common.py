"""Data split and preprocessing shared by quantization and evaluation.

The preprocessing mirrors src/detector.cpp (top-left letterbox, pad 114, BGR 0-255), except
that images are resized with OpenCV here and with swscale in the edge program.
"""
import json
import random

import cv2
import numpy as np

SIZE = 416
ANNOTATIONS = "/coco/annotations/instances_val2017.json"
IMAGES = "/coco/val2017"
CALIBRATION_IMAGES = 200
SEED = 0


def split():
    """(calibration, evaluation) image records; the two never overlap."""
    with open(ANNOTATIONS) as f:
        images = sorted(json.load(f)["images"], key=lambda i: i["id"])
    chosen = {i["id"] for i in random.Random(SEED).sample(images, CALIBRATION_IMAGES)}
    return ([i for i in images if i["id"] in chosen],
            [i for i in images if i["id"] not in chosen])


def preprocess(path):
    image = cv2.imread(path)
    scale = min(SIZE / image.shape[1], SIZE / image.shape[0])
    w, h = int(image.shape[1] * scale), int(image.shape[0] * scale)
    canvas = np.full((SIZE, SIZE, 3), 114, dtype=np.uint8)
    canvas[:h, :w] = cv2.resize(image, (w, h), interpolation=cv2.INTER_LINEAR)
    return canvas.transpose(2, 0, 1)[None].astype(np.float32), scale
