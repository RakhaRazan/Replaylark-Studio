Replaylark Optional AI Models Directory (./models/)
===================================================

Replaylark runs 100% out-of-the-box with zero extra downloads using its
0-VRAM Classical OpenCV player tracker and manual/semi-automatic pitch
calibration. No .onnx weights are bundled in the core portable ZIP or
tracked in Git.

To enable optional DirectML GPU (or CPU) AI detection and auto-calibration,
place compatible ONNX Runtime weights in this folder:

1. Multi-Player & Ball Detection (YOLO11 + ByteTrack)
   - Filename: yolo11n_football.onnx
   - Usage: Enables DirectML GPU (Tier 1/2) or CPU multi-player + ball
     detection and ByteTrack association in Workspace 2 and CLI pipelines.
   - Input tensor:  [1, 3, 640, 640] FP32 NCHW, letterboxed (114,114,114),
                    RGB order normalized to [0.0, 1.0] (no mean/std).
   - Output tensor: [1, 4+C, N] or [1, N, 4+C] FP32 (e.g. [1, 84, 8400] for
                    COCO-80 where class 0=person, class 32=sports ball; or
                    custom football class layouts).
   - Quick install (recommended, uses a temporary venv outside the repo):
       python -m venv %TEMP%\replaylark_onnx_export
       %TEMP%\replaylark_onnx_export\Scripts\python.exe -m pip install ultralytics onnx onnxruntime-directml
       %TEMP%\replaylark_onnx_export\Scripts\python.exe tools\install_optional_models.py --models-dir .\models

2. Automatic Pitch Keypoint Calibration (Optional)
   - Filename: pitch_keypoints_lite.onnx
   - Usage: Enhances one-click "Auto-Detect Pitch" homography alignment.
     When absent, Replaylark cleanly uses classical Hough line detection
     + dominant pitch-line angle calibration and 4-point manual assist.
   - Input tensor:  [1, 3, S, S] FP32 NCHW (S in 128..1280, default 320),
                    letterboxed (114,114,114), RGB normalized to [0.0, 1.0].
   - Output tensor:
       Layout A: [1, K, 3] -> (x, y, conf) in [0..1] or [0..S] pixels
       Layout B: [1, K, H, W] -> per-landmark heatmaps (H, W >= 8)
   - Canonical landmark order (K = 12, PitchModel FIFA 105x68m keys):
       0:  corner_tl
       1:  corner_tr
       2:  corner_br
       3:  corner_bl
       4:  halfway_top
       5:  halfway_bottom
       6:  center_spot
       7:  penalty_box_left_top_inner
       8:  penalty_box_left_bottom_inner
       9:  penalty_box_right_top_inner
       10: penalty_box_right_bottom_inner
       11: penalty_spot_left
   - Export note: To use an external SoccerNet or Roboflow 32-keypoint pitch
     pose model, map its landmark indices onto the 12 canonical keys above
     and export a static-shape FP32 ONNX (opset 17) as pitch_keypoints_lite.onnx.

Notes:
- You can also select a custom .onnx model path in Studio Settings ->
  04 Vision & Tracking.
- If a model file is absent or incompatible, Replaylark automatically falls
  back to classical OpenCV tracking with zero crash.
