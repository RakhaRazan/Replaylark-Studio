#!/usr/bin/env python3
"""
Replaylark Optional ONNX AI Model Installer
===========================================

Exports official pretrained YOLO11n to static-shape FP32 ONNX for Replaylark's
DirectML GPU / CPU OnnxDetectorTracker + ByteTrack pipeline:

  Target: <repo_root>/models/yolo11n_football.onnx
  Input:  [1, 3, 640, 640] float32 RGB normalized to [0..1]
  Output: [1, 84, 8400] float32 (COCO-80: class 0=person, class 32=sports ball)

Usage (run from a temporary venv so the repository stays spotless):
  python tools/install_optional_models.py --models-dir ./models
"""

import argparse
import os
import shutil
import sys
import tempfile
from pathlib import Path

import numpy as np


def validate_onnx_model(model_path: Path) -> None:
    import onnxruntime as ort

    avail = ort.get_available_providers()
    print(f"[validate] Available ORT providers: {avail}")

    test_providers = []
    if "DmlExecutionProvider" in avail:
        test_providers.append(("DirectML", ["DmlExecutionProvider"]))
    test_providers.append(("CPU", ["CPUExecutionProvider"]))

    dummy = np.zeros((1, 3, 640, 640), dtype=np.float32)

    for label, providers in test_providers:
        so = ort.SessionOptions()
        so.graph_optimization_level = ort.GraphOptimizationLevel.ORT_ENABLE_ALL
        so.execution_mode = ort.ExecutionMode.ORT_SEQUENTIAL
        if label == "DirectML":
            so.enable_mem_pattern = False

        sess = ort.InferenceSession(str(model_path), sess_options=so, providers=providers)
        active = sess.get_providers()
        in0 = sess.get_inputs()[0]
        out0 = sess.get_outputs()[0]

        if list(in0.shape) != [1, 3, 640, 640]:
            raise RuntimeError(f"Unexpected input shape {in0.shape}, expected [1, 3, 640, 640]")
        if len(out0.shape) != 3 or out0.shape[0] != 1:
            raise RuntimeError(f"Unexpected output shape {out0.shape}, expected 3D [1, 4+C, N]")

        outputs = sess.run([out0.name], {in0.name: dummy})
        arr = outputs[0]
        if not np.all(np.isfinite(arr)):
            raise RuntimeError(f"Non-finite values returned by {label} provider")

        print(
            f"[validate] {label} PASS | active={active} | "
            f"in={in0.name}{in0.shape} ({in0.type}) -> out={out0.name}{list(arr.shape)}"
        )
        del sess


def install_yolo11n(models_dir: Path, work_dir: Path, opset: int = 17) -> Path:
    from ultralytics import YOLO

    models_dir.mkdir(parents=True, exist_ok=True)
    target_path = models_dir / "yolo11n_football.onnx"

    prev_cwd = os.getcwd()
    try:
        os.chdir(str(work_dir))
        print("[export] Loading official pretrained yolo11n.pt...")
        model = YOLO("yolo11n.pt")

        print(f"[export] Exporting static FP32 ONNX (imgsz=640, opset={opset}, dynamic=False)...")
        exported = model.export(
            format="onnx",
            imgsz=640,
            opset=opset,
            dynamic=False,
            half=False,
            simplify=False,
        )
        exported_path = Path(str(exported)).resolve()
        if not exported_path.is_file():
            raise FileNotFoundError(f"Ultralytics export did not produce {exported_path}")

        tmp_target = target_path.with_suffix(".onnx.tmp")
        shutil.copy2(exported_path, tmp_target)
        os.replace(tmp_target, target_path)
    finally:
        os.chdir(prev_cwd)

    size_mb = target_path.stat().st_size / (1024.0 * 1024.0)
    print(f"[install] Wrote {target_path} ({size_mb:.2f} MB)")
    validate_onnx_model(target_path)
    return target_path


def main() -> int:
    parser = argparse.ArgumentParser(description="Install optional Replaylark ONNX AI models.")
    default_models = Path(__file__).resolve().parent.parent / "models"
    parser.add_argument(
        "--models-dir",
        type=Path,
        default=default_models,
        help="Destination models directory (default: <repo_root>/models)",
    )
    parser.add_argument(
        "--opset",
        type=int,
        default=17,
        help="ONNX opset version (default: 17)",
    )
    args = parser.parse_args()

    with tempfile.TemporaryDirectory(prefix="replaylark_model_work_") as td:
        install_yolo11n(args.models_dir.resolve(), Path(td), opset=args.opset)

    print("[done] Optional ONNX model installation and validation complete.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
