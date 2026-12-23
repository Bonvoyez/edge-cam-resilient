"""Person AP on the COCO val2017 images that were not used for calibration.

  evaluate.py <model.onnx> [...]    prints one JSON line per model
"""
import contextlib
import io
import json
import sys

import numpy as np
import onnxruntime as ort
from pycocotools.coco import COCO
from pycocotools.cocoeval import COCOeval

from common import ANNOTATIONS, IMAGES, SIZE, preprocess, split

SCORE_THRESHOLD = 0.001  # low on purpose: AP needs the whole precision-recall curve
NMS_IOU = 0.65
PERSON = 1  # COCO category id


def grid():
    cells, strides = [], []
    for stride in (8, 16, 32):
        n = SIZE // stride
        y, x = np.mgrid[0:n, 0:n]
        cells.append(np.stack((x, y), -1).reshape(-1, 2))
        strides.append(np.full((n * n, 1), stride))
    return np.concatenate(cells), np.concatenate(strides)


def nms(boxes, scores):
    order, kept = scores.argsort()[::-1], []
    area = (boxes[:, 2] - boxes[:, 0]) * (boxes[:, 3] - boxes[:, 1])
    while order.size:
        i, rest = order[0], order[1:]
        kept.append(i)
        lo = np.maximum(boxes[i, :2], boxes[rest, :2])
        hi = np.minimum(boxes[i, 2:], boxes[rest, 2:])
        inter = np.prod(np.clip(hi - lo, 0, None), axis=1)
        order = rest[inter / (area[i] + area[rest] - inter + 1e-9) <= NMS_IOU]
    return kept


def main():
    images = split()[1]
    with contextlib.redirect_stdout(io.StringIO()):
        truth = COCO(ANNOTATIONS)
    cells, strides = grid()
    for model in sys.argv[1:]:
        session = ort.InferenceSession(model, providers=["CPUExecutionProvider"])
        found = []
        for image in images:
            tensor, scale = preprocess(f"{IMAGES}/{image['file_name']}")
            out = session.run(None, {"images": tensor})[0][0]
            score = out[:, 4] * out[:, 5]
            keep = score > SCORE_THRESHOLD
            if not keep.any():
                continue
            center = (out[keep, :2] + cells[keep]) * strides[keep] / scale
            size = np.exp(out[keep, 2:4]) * strides[keep] / scale
            boxes = np.concatenate((center - size / 2, center + size / 2), axis=1)
            score = score[keep]
            for i in nms(boxes, score):
                x1, y1, x2, y2 = (float(v) for v in boxes[i])
                found.append({"image_id": image["id"], "category_id": PERSON,
                              "bbox": [x1, y1, x2 - x1, y2 - y1], "score": float(score[i])})
        result = {"model": model.rsplit("/", 1)[-1], "images": len(images),
                  "person_ap": 0.0, "person_ap50": 0.0}
        if found:
            with contextlib.redirect_stdout(io.StringIO()):
                ev = COCOeval(truth, truth.loadRes(found), "bbox")
                ev.params.imgIds = [i["id"] for i in images]
                ev.params.catIds = [PERSON]
                ev.evaluate()
                ev.accumulate()
                ev.summarize()
            result["person_ap"] = round(100 * float(ev.stats[0]), 2)
            result["person_ap50"] = round(100 * float(ev.stats[1]), 2)
        print(json.dumps(result), flush=True)


if __name__ == "__main__":
    main()
