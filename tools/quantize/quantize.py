"""Static quantization of YOLOX-Nano.

  int8_minmax      8-bit activations, ranges from the minimum and maximum seen
  int8_percentile  8-bit activations, ranges that ignore the largest 0.1% of values
  a16w8            16-bit activations, 8-bit weights
"""
import onnx
from onnx import version_converter
from onnxruntime.quantization import (CalibrationDataReader, CalibrationMethod, QuantFormat,
                                      QuantType, quantize_static)
from onnxruntime.quantization.shape_inference import quant_pre_process

from common import IMAGES, preprocess, split

SOURCE = "/opt/yolox_nano.onnx"
PREPARED = "/models/yolox_nano_prepared.onnx"


class Calibration(CalibrationDataReader):
    def __init__(self, limit=None):
        self.paths = iter([f"{IMAGES}/{i['file_name']}" for i in split()[0]][:limit])

    def get_next(self):
        path = next(self.paths, None)
        return None if path is None else {"images": preprocess(path)[0]}


# name -> (calibration images, extra arguments). Percentile calibration keeps every
# intermediate value in memory, so it uses fewer images.
VARIANTS = {
    "int8_minmax": (None, {}),
    "int8_percentile": (64, {"calibrate_method": CalibrationMethod.Percentile,
                             "extra_options": {"CalibPercentile": 99.9}}),
    "a16w8": (None, {"activation_type": QuantType.QInt16}),
}


def main():
    # Per-channel quantization needs opset 13 (the axis attribute); the released model is older.
    onnx.save(version_converter.convert_version(onnx.load(SOURCE), 13), PREPARED)
    quant_pre_process(PREPARED, PREPARED, skip_symbolic_shape=True)  # shapes are static
    for name, (images, extra) in VARIANTS.items():
        out = f"/models/yolox_nano_{name}.onnx"
        options = {"quant_format": QuantFormat.QDQ, "per_channel": True,
                   "activation_type": QuantType.QUInt8, "weight_type": QuantType.QInt8, **extra}
        quantize_static(PREPARED, out, Calibration(images), **options)
        print(f"{name} -> {out}")


if __name__ == "__main__":
    main()
