"""Build a static TensorRT motion + visibility model from the pinned vs-mlrt RIFE v2 export."""
import argparse
import hashlib
import os
from pathlib import Path
import sys

parser = argparse.ArgumentParser()
parser.add_argument("--work", type=Path, default=Path(__file__).resolve().parents[2] / "work")
parser.add_argument("--output", type=Path)
parser.add_argument("--portable", action="store_true")
args = parser.parse_args()
work = args.work.resolve()
out = args.output or work / "external/quick"
deps = work / "quick/deps"
sys.path[:0] = [str(deps), str(work / "rife/deps")]
paths = [deps / "nvidia/cuda_runtime/bin", deps / "tensorrt_libs"]
dirs = [os.add_dll_directory(str(p)) for p in paths]
os.environ["PATH"] = os.pathsep.join(map(str, paths)) + os.pathsep + os.environ["PATH"]
import numpy as np
import onnx
from onnx import helper as oh, numpy_helper, TensorProto
import tensorrt_bindings as trt

W, H = 512, 288
data = (work / "rife/rife_v4.22_lite.onnx").read_bytes()
if hashlib.sha256(data).hexdigest() != "2a1eca144923e6f5d9b10c07f8355883361ae378d67539e50bba1616effaa0cc":
    raise ValueError("Expected vs-mlrt rife_v2/rife_v4.22_lite.onnx")
model = onnx.load_model_from_string(data)
g = model.graph
nodes = list(g.node)
# Fixed multiples of 32 need no input padding. Replace the dynamic shape,
# scatter and normalized coordinate subgraph with its exact constant grids.
def constant(name, array):
    g.initializer.append(numpy_helper.from_array(np.asarray(array), name))

constant("/Gather_3_output_0", np.int64(H))
constant("/Gather_4_output_0", np.int64(W))
x, y = np.meshgrid(np.linspace(-1, 1, W), np.linspace(-1, 1, H))
constant("/Concat_8_output_0", np.stack((x,y))[None].astype("f4"))
constant("/Reshape_6_output_0", np.array([2/(W-1),2/(H-1)],"f4").reshape(1,2,1,1))
constant("split8", np.array([7,1], "i8"))
del g.input[:], g.output[:], g.node[:], g.value_info[:]
def io(name):
    return oh.make_tensor_value_info(name, TensorProto.FLOAT, [1,H,W,8])
g.input.append(io("pair8"))
g.output.append(io("fields8"))
g.node.extend([
    oh.make_node("Transpose",["pair8"],["nchw"],perm=[0,3,1,2]),
    oh.make_node("Split",["nchw","split8"],["/Pad_output_0","zero"],axis=1),
])
# Keep the full four-stage IFNet. Expose the two inverse flow vectors (px)
# and the sigmoid mask before the final grid_sample so D3D can warp full-res RGB.
g.node.extend(nodes[202:510])
g.node.append(nodes[515])
g.node.extend([
    oh.make_node("Concat",["/Add_5_output_0","/Sigmoid_output_0","zero","zero","zero"],
                 ["packed"],axis=1),
    oh.make_node("Transpose",["packed"],["fields8"],perm=[0,2,3,1]),
])
onnx.checker.check_model(model)
logger = trt.Logger(trt.Logger.WARNING)
builder = trt.Builder(logger)
net = builder.create_network(0)
parser = trt.OnnxParser(net, logger)
if not parser.parse(model.SerializeToString()):
    raise ValueError([str(parser.get_error(i)) for i in range(parser.num_errors)])
cfg = builder.create_builder_config()
if args.portable:
    cfg.hardware_compatibility_level = trt.HardwareCompatibilityLevel.AMPERE_PLUS
cfg.set_flag(trt.BuilderFlag.FP16)
cfg.set_flag(trt.BuilderFlag.PREFER_PRECISION_CONSTRAINTS)
cfg.set_memory_pool_limit(trt.MemoryPoolType.WORKSPACE, 384 << 20)
cfg.builder_optimization_level = 3
net.get_input(0).dtype = trt.float16
net.get_output(0).dtype = trt.float16
for i in range(net.num_layers):
    layer = net.get_layer(i)
    if layer.type == trt.LayerType.GRID_SAMPLE:
        layer.precision = trt.float32
print("Building RIFE 4.22 Lite", net.get_input(0).shape, net.get_output(0).shape, flush=True)
plan = builder.build_serialized_network(net, cfg)
if plan is None:
    raise RuntimeError("RIFE build failed")
if args.portable:
    with trt.Runtime(logger) as runtime:
        engine = runtime.deserialize_cuda_engine(plan)
        if not engine or engine.hardware_compatibility_level != trt.HardwareCompatibilityLevel.AMPERE_PLUS:
            raise RuntimeError("RIFE plan hardware compatibility check failed")
        del engine
out.mkdir(parents=True, exist_ok=True)
file = out / f"rife422-lite-{W}x{H}.plan"
tmp = file.with_suffix(".tmp")
tmp.write_bytes(bytes(plan))
tmp.replace(file)
print(file)
