"""Validate the hardware target and bindings of trusted, locally built release plans."""
from pathlib import Path
import os
import sys

deps = Path(sys.argv[1]).resolve() / "deps"
sys.path.insert(0, str(deps))
paths = [deps / "nvidia/cuda_runtime/bin", deps / "tensorrt_libs"]
dirs = [os.add_dll_directory(str(p)) for p in paths]
os.environ["PATH"] = os.pathsep.join(map(str, paths)) + os.pathsep + os.environ["PATH"]
import tensorrt_bindings as trt

if trt.__version__ != "10.13.3.9":
    raise RuntimeError(f"Unexpected TensorRT version {trt.__version__}")

log = trt.Logger(trt.Logger.WARNING)
runtime = trt.Runtime(log)
directory = Path(sys.argv[2])
for name in sys.argv[3:]:
    plan = directory / name
    w, h = map(int, plan.stem.rsplit("-", 1)[1].split("x"))
    model = runtime.deserialize_cuda_engine(plan.read_bytes())
    if not model or model.hardware_compatibility_level != trt.HardwareCompatibilityLevel.AMPERE_PLUS:
        raise RuntimeError(f"{name} needs a portable rebuild")
    if model.num_io_tensors != 2:
        raise RuntimeError(f"Unexpected binding count in {name}")
    layout = (("pair8", (1,h,w,8)), ("fields8", (1,h,w,8))) if name.startswith("rife") else (
        ("rgb8", (1,h,w,8)), ("tiles32", (1,h//2,w//2,32)))
    for (key, shape), mode in zip(layout, (trt.TensorIOMode.INPUT, trt.TensorIOMode.OUTPUT)):
        if (model.get_tensor_mode(key) != mode or model.get_tensor_dtype(key) != trt.float16
                or model.get_tensor_format(key) != trt.TensorFormat.LINEAR
                or tuple(model.get_tensor_shape(key)) != shape):
            raise RuntimeError(f"Unexpected binding {key} in {name}")
    print("Verified AMPERE_PLUS", name)
    del model
