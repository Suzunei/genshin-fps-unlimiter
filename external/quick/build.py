"""Build local FP16 plans for Qualcomm QuickSRNet Small 1.5x, without torch/pickle."""
import argparse
import hashlib
import os
from pathlib import Path
import sys
import zipfile

ROOT = Path(__file__).resolve().parents[2]
DEFAULT = ROOT / "work" / "quick"
DIGEST = "d82f213361f4adc4e85d47728f0a59a3be3014f8013cc6219b0f20507b75487a"


def read_weights(path):
    if hashlib.sha256(path.read_bytes()).hexdigest() != DIGEST:
        raise ValueError("Unexpected checkpoint, expected Qualcomm Small 1.5x FP32")
    # Only these eight contiguous float storages in this pinned checkpoint.
    # Never unpickle the optimizer or execute model code.
    with zipfile.ZipFile(path) as z:
        def load(index, *shape):
            return np.frombuffer(z.read(f"archive/data/{index}"), "<f4").reshape(shape)
        for i, cin in enumerate((3, 32, 32)):
            yield load(2*i, 32, cin, 3, 3), load(2*i+1, 32)
        yield load(6, 27, 128, 1, 1), load(7, 27)


def build(weights, w, h, output, portable=False):
    if w % 2 or h % 2 or not (2 <= w <= 4096 and 2 <= h <= 4096):
        raise ValueError("Use even input dimensions between 2 and 4096")
    logger = trt.Logger(trt.Logger.WARNING)
    builder = trt.Builder(logger)
    if not builder.platform_has_fast_fp16:
        raise RuntimeError("GPU does not support fast FP16")
    net = builder.create_network(1 << int(trt.NetworkDefinitionCreationFlag.STRONGLY_TYPED))
    config = builder.create_builder_config()
    if portable:
        config.hardware_compatibility_level = trt.HardwareCompatibilityLevel.AMPERE_PLUS
    config.set_memory_pool_limit(trt.MemoryPoolType.WORKSPACE, 256 << 20)
    config.profiling_verbosity = trt.ProfilingVerbosity.DETAILED
    # D3D11 sees linear NHWC buffers. Pad RGB to eight channels for half8 loads.
    src = net.add_input("rgb8", trt.float16, (1, h, w, 8))
    shuffle = net.add_shuffle(src)
    shuffle.first_transpose = (0, 3, 1, 2)
    x = shuffle.get_output(0)
    keep = []
    for i, (kernel, bias) in enumerate(weights):
        if i == 0:
            kernel = np.pad(kernel, ((0, 0), (0, 5), (0, 0), (0, 0)))
        if i == 3:
            # PixelUnshuffle(2) + 1x1 conv == stride-2 2x2 conv, with
            # channels ordered as c*4 + y*2 + x. Pad 27 outputs to 32.
            kernel = np.pad(kernel.reshape(27, 32, 2, 2), ((0, 5), (0, 0), (0, 0), (0, 0)))
            bias = np.pad(bias, (0, 5))
        keep.extend([kernel.astype(np.float16), bias.astype(np.float16)])
        layer = net.add_convolution_nd(x, 32, kernel.shape[-2:], *keep[-2:])
        layer.name = f"conv{i}"
        if i == 3:
            layer.stride_nd = (2, 2)
        else:
            layer.padding_nd = (1, 1)
        clip = net.add_activation(layer.get_output(0), trt.ActivationType.CLIP)
        clip.alpha, clip.beta = 0., 1.
        x = clip.get_output(0)
    # The D3D11 pixel shader fuses PixelShuffle(3) and RGBA8 conversion.
    shuffle = net.add_shuffle(x)
    shuffle.first_transpose = (0, 2, 3, 1)
    out = shuffle.get_output(0)
    out.name = "tiles32"
    net.mark_output(out)
    print(f"Building {w}x{h} -> {w*3//2}x{h*3//2}", flush=True)
    plan = builder.build_serialized_network(net, config)
    if plan is None:
        raise RuntimeError("TensorRT build failed")
    if portable:
        with trt.Runtime(logger) as runtime:
            engine = runtime.deserialize_cuda_engine(plan)
            if not engine or engine.hardware_compatibility_level != trt.HardwareCompatibilityLevel.AMPERE_PLUS:
                raise RuntimeError("QuickSR plan hardware compatibility check failed")
            del engine
    dest = output / f"small15-{w}x{h}.plan"
    tmp = dest.with_suffix(".tmp")
    tmp.write_bytes(bytes(plan))
    tmp.replace(dest)
    print(dest, flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("sizes", nargs="+")
    parser.add_argument("--portable", action="store_true")
    parser.add_argument("--work", type=Path, default=DEFAULT)
    parser.add_argument("--output", type=Path, default=ROOT / "work/external/quick")
    args = parser.parse_args()
    deps = args.work.resolve() / "deps"
    sys.path.insert(0, str(deps))
    paths = [deps / "nvidia/cuda_runtime/bin", deps / "tensorrt_libs"]
    dirs = [os.add_dll_directory(str(p)) for p in paths]
    os.environ["PATH"] = os.pathsep.join(map(str, paths)) + os.pathsep + os.environ["PATH"]
    import numpy as np
    import tensorrt_bindings as trt
    args.output.mkdir(parents=True, exist_ok=True)
    params = list(read_weights(args.work / "model.pth.tar"))
    for size in args.sizes:
        width, height = map(int, size.lower().split("x"))
        build(params, width, height, args.output, args.portable)
