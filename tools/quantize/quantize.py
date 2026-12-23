"""Static INT8 quantization of YOLOX-Nano, in variants that keep more of the output in FP32.

  full         everything is quantized
  head_ops     the operations after the last convolutions stay FP32
  head         the last convolutions stay FP32 as well
"""
import onnx
from onnx import version_converter
from onnxruntime.quantization import (CalibrationDataReader, QuantFormat, QuantType,
                                      quantize_static)
from onnxruntime.quantization.shape_inference import quant_pre_process

from common import IMAGES, preprocess, split

SOURCE = "/opt/yolox_nano.onnx"
PREPARED = "/models/yolox_nano_prepared.onnx"


class Calibration(CalibrationDataReader):
    def __init__(self):
        self.paths = iter([f"{IMAGES}/{i['file_name']}" for i in split()[0]])

    def get_next(self):
        path = next(self.paths, None)
        return None if path is None else {"images": preprocess(path)[0]}


def head_nodes(path, include_last_convs):
    """Node names between the model output and the last convolutions."""
    graph = onnx.load(path).graph
    producer = {out: node for node in graph.node for out in node.output}
    names, pending = set(), [graph.output[0].name]
    while pending:
        node = producer.get(pending.pop())
        if node is None or node.name in names:
            continue
        if node.op_type == "Conv":
            if include_last_convs:
                names.add(node.name)
            continue
        names.add(node.name)
        pending.extend(node.input)
    return sorted(names)


def main():
    # Per-channel quantization needs opset 13 (the axis attribute); the released model is older.
    onnx.save(version_converter.convert_version(onnx.load(SOURCE), 13), PREPARED)
    quant_pre_process(PREPARED, PREPARED, skip_symbolic_shape=True)  # shapes are static
    variants = {"full": [], "head_ops": head_nodes(PREPARED, False),
                "head": head_nodes(PREPARED, True)}
    for name, excluded in variants.items():
        out = f"/models/yolox_nano_int8_{name}.onnx"
        quantize_static(PREPARED, out, Calibration(), quant_format=QuantFormat.QDQ,
                        per_channel=True, activation_type=QuantType.QUInt8,
                        weight_type=QuantType.QInt8, nodes_to_exclude=excluded)
        print(f"{name}: {len(excluded)} nodes kept in FP32 -> {out}")


if __name__ == "__main__":
    main()
