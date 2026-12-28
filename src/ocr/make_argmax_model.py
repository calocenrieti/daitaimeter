"""Derive the ArgMax recognizer the DLL uses for every execution provider.

The PP-OCR recognizer emits the full CTC logits tensor ``[N, steps, classes]``. With
``classes = 18710`` that is ~96 MB at batch 32, and copying it back to the CPU dominates the
frame time. Appending ArgMax/ReduceMax to the graph shrinks the output to ``[N, steps]`` so
only the winning class and its probability cross the bus. The DLL uses this derived model
everywhere, including DirectML on the capture adapter, where only the input tensor stays on
the GPU.

Usage:
    python src/ocr/make_argmax_model.py                     # derive + verify
    python src/ocr/make_argmax_model.py --no-verify         # derive only
"""

from __future__ import annotations

import argparse
import pathlib
import sys

import numpy as np
import onnx
from onnx import helper, numpy_helper, TensorProto

REPO = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_SOURCE = REPO / "model" / "PP-OCRv6_small_rec_fp16.onnx"
DEFAULT_TARGET = REPO / "model" / "PP-OCRv6_small_rec_argmax_fp16.onnx"


def derive(source: pathlib.Path, target: pathlib.Path) -> None:
    model = onnx.load(str(source))
    graph = model.graph

    if len(graph.output) != 1:
        raise SystemExit(f"expected a single logits output, found {len(graph.output)}")
    logits = graph.output[0]
    dims = logits.type.tensor_type.shape.dim
    if len(dims) != 3:
        raise SystemExit(f"expected a 3-D logits output, found {len(dims)} dimensions")

    # Reuse the symbolic names so the derived model keeps the same dynamic axes.
    batch_name = dims[0].dim_param or str(dims[0].dim_value)
    steps_name = dims[2].dim_param or str(dims[2].dim_value)

    graph.node.append(
        helper.make_node("ArgMax", [logits.name], ["best_index"], axis=2, keepdims=0)
    )
    graph.node.append(
        helper.make_node(
            "ReduceMax", [logits.name], ["best_value"], axes=[2], keepdims=0
        )
    )

    del graph.output[:]
    graph.output.append(
        helper.make_tensor_value_info(
            "best_index", TensorProto.INT64, [batch_name, steps_name]
        )
    )
    graph.output.append(
        helper.make_tensor_value_info(
            "best_value", TensorProto.FLOAT, [batch_name, steps_name]
        )
    )

    onnx.checker.check_model(model)
    target.parent.mkdir(parents=True, exist_ok=True)
    onnx.save(model, str(target))
    print(f"wrote {target} ({len(graph.node)} nodes)")


def verify(source: pathlib.Path, target: pathlib.Path, batch: int) -> None:
    import onnxruntime as ort

    rng = np.random.default_rng(0)
    x = rng.standard_normal((batch, 3, 48, 320), dtype=np.float32)

    base = ort.InferenceSession(str(source), providers=["CPUExecutionProvider"])
    derived = ort.InferenceSession(str(target), providers=["CPUExecutionProvider"])

    logits = base.run(None, {"x": x})[0]
    index, value = derived.run(None, {"x": x})

    expected_index = logits.argmax(axis=2)
    expected_value = logits.max(axis=2)

    if not np.array_equal(index, expected_index):
        raise SystemExit("argmax mismatch between the base and derived models")
    if not np.allclose(value, expected_value, rtol=0, atol=0):
        raise SystemExit("max-value mismatch between the base and derived models")

    print(
        f"verified: batch {batch} argmax and max value match exactly "
        f"(logits {logits.nbytes / 1e6:.1f} MB -> outputs "
        f"{(index.nbytes + value.nbytes) / 1e3:.1f} KB)"
    )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=pathlib.Path, default=DEFAULT_SOURCE)
    parser.add_argument("--target", type=pathlib.Path, default=DEFAULT_TARGET)
    parser.add_argument("--batch", type=int, default=4, help="verification batch size")
    parser.add_argument("--no-verify", action="store_true")
    args = parser.parse_args()

    derive(args.source, args.target)
    if not args.no_verify:
        verify(args.source, args.target, args.batch)
    return 0


if __name__ == "__main__":
    sys.exit(main())