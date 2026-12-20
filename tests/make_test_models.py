"""Synthetic YOLO-style ONNX models for app_core_test (tests/data/*.onnx).

Each model ignores its input (beyond a data dependency) and returns a constant
detection tensor, so the expected detections are known exactly.

Usage: python make_test_models.py tests/data   (needs numpy and onnx)
"""
import sys
import numpy as np
import onnx
from onnx import helper, TensorProto, numpy_helper

OUT = sys.argv[1]
N = 16  # anchors


def anchors(num_classes, entries):
    """entries: list of (cx, cy, w, h, [scores...]) in 640x640 input pixels."""
    data = np.zeros((N, 4 + num_classes), dtype=np.float32)
    for i, (cx, cy, w, h, scores) in enumerate(entries):
        data[i, :4] = (cx, cy, w, h)
        data[i, 4:] = scores
    return data


def build(path, data, channels_first, dynamic_output, names=None, dynamic_input=False):
    tensor = data.T[np.newaxis] if channels_first else data[np.newaxis]  # [1, C, N] or [1, N, C]
    shape = list(tensor.shape)
    in_dims = [1, 3, "h", "w"] if dynamic_input else [1, 3, 640, 640]
    x = helper.make_tensor_value_info("images", TensorProto.FLOAT, in_dims)
    nodes = [
        # z = 0 * mean(x): a runtime value shape inference cannot see through.
        helper.make_node("ReduceMean", ["images"], ["mean"], keepdims=0),
        helper.make_node("Mul", ["mean", "zero"], ["z"]),
    ]
    inits = [numpy_helper.from_array(np.array(0.0, dtype=np.float32), "zero")]
    if dynamic_output:
        # Reshape to a shape computed from z, so the output dims are unknown
        # until the model runs.
        inits += [numpy_helper.from_array(tensor.reshape(-1), "flat"),
                  numpy_helper.from_array(np.array(shape, dtype=np.float32), "shape_f")]
        nodes += [helper.make_node("Add", ["flat", "z"], ["flat_z"]),
                  helper.make_node("Add", ["shape_f", "z"], ["shape_z"]),
                  helper.make_node("Cast", ["shape_z"], ["shape_i"], to=TensorProto.INT64),
                  helper.make_node("Reshape", ["flat_z", "shape_i"], ["output0"])]
        y = helper.make_tensor_value_info("output0", TensorProto.FLOAT, ["b", "c", "n"])
    else:
        inits += [numpy_helper.from_array(tensor, "const")]
        nodes += [helper.make_node("Add", ["const", "z"], ["output0"])]
        y = helper.make_tensor_value_info("output0", TensorProto.FLOAT, shape)
    graph = helper.make_graph(nodes, "synthetic_yolo", [x], [y], inits)
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 17)])
    model.ir_version = 8
    if names is not None:
        entry = model.metadata_props.add()
        entry.key = "names"
        entry.value = "{" + ", ".join(f"{i}: '{n}'" for i, n in enumerate(names)) + "}"
    onnx.checker.check_model(model)
    onnx.save(model, path)
    print("wrote", path, "output", shape, "dynamic" if dynamic_output else "fixed")


# Model A: fixed output, channels-first [1, 6, N], 2 classes named in metadata.
#   anchor 0: class 0 at 0.90 (class 1 at 0.10)
#   anchor 1: class 0 at 0.60, class 1 at 0.55 -> class 1 survives a {1} filter
#   anchor 2: class 1 at 0.80
build(f"{OUT}/model_a.onnx",
      anchors(2, [(200, 320, 100, 100, [0.90, 0.10]),
                  (440, 320, 100, 100, [0.60, 0.55]),
                  (320, 200, 60, 60, [0.05, 0.80])]),
      channels_first=True, dynamic_output=False, names=["circle", "square"])

# Model B: dynamic output, channels-last [1, N, 7], 3 classes, no names.
build(f"{OUT}/model_b.onnx",
      anchors(3, [(320, 320, 120, 80, [0.10, 0.20, 0.70]),
                  (100, 300, 50, 50, [0.40, 0.35, 0.00])]),
      channels_first=False, dynamic_output=True)

# Model C: dynamic output with no class columns: [1, 4, N].
data = np.zeros((N, 4), dtype=np.float32)
build(f"{OUT}/model_bad.onnx", data, channels_first=True, dynamic_output=True)
