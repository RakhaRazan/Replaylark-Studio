# Replaylark v1.2.0

**"A play button that takes flight."**

Replaylark is a portable, local-first football tactical video analysis studio for Windows 10/11 (x64). Designed from the ground up to run smoothly on 2015-era laptops as well as modern workstations, Replaylark combines match tagging, 3D turf-keyed telestration, 2D animated tactical boards, dual-screen presentation, and automated PDF reporting in a single zero-install folder.

---

## Core Workspaces & Presenter Mode

1. **Tagging Studio**
   - Customizable JSON coding boards (`Pro_Tactical.json`, `Simple_Youth.json`) with single-key hotkeys, pre/post-roll and toggle recording, team/player qualifiers, and instant clip review.
   - Multi-column filter/sorter and Sportscode-compatible `.xml` / `.csv` import and export.
2. **Video Editor & 3D Telestration**
   - `Static`, `Hybrid 3D` (pitch-anchored perspective), and `Dynamic 3D` (camera-motion and player-tracked) drawing modes.
   - GLSL 3.30 turf keying shader so pitch overlays sit naturally beneath players, plus reusable Drawing States, Stop-Frame holds, multi-track timeline editing, and WASAPI voice-over recording.
3. **2D Tactical Board**
   - Parametric FIFA (`105x68m`) and Futsal (`40x20m`) pitch blueprints with animated player tokens, ball trajectories, passing lanes, and shaded zones.
   - Insert animated board clips directly onto the video timeline or export standalone `.mp4` and `.png` diagrams.
4. **Auto PDF Report Studio**
   - Automatically aggregates match statistics, phase charts, annotated storyboard frames, 2D board snapshots, and optional QR metadata into clean A4 PDF reports (`Minimalist Light` and `Dark Brief` templates).
5. **Dual-Screen Presenter Mode**
   - Shared-OpenGL-context borderless/fullscreen program output for external monitors or projectors ("Extend Display") without editor chrome, with safe hot-unplug recovery.

---

## System Requirements

| Component | Minimum (2015 Baseline - Tier 0/1) | Recommended (Modern - Tier 2) |
| :--- | :--- | :--- |
| **OS** | Windows 10 / 11 (64-bit) | Windows 10 / 11 (64-bit) |
| **CPU** | Dual/Quad-Core x64 (SSE4.2) | 4+ Physical Cores x64 (AVX2) |
| **RAM** | 8 GB | 16 GB+ |
| **GPU** | OpenGL 3.3 Core (GTX 950/1050 2 GB, RX 460, Intel HD 530, or CPU-only fallback) | DirectX 12 / OpenGL 3.3+ GPU with 6 GB+ VRAM (NVENC / AMF / QSV) |
| **Storage** | ~250 MB for app + project media space | SSD recommended for 1080p60 / 4K media |

- **Automatic 3-Tier Adaptation:** Hardware decode (`D3D11VA`/`DXVA2`), hardware encode (`NVENC`/`AMF`/`QSV`), and DirectML AI automatically fall back to CPU software decode, LGPL `libopenh264` encode, and 0-VRAM classical OpenCV tracking when hardware acceleration is unavailable.

---

## Supported Media & Export Formats

- **Video Inputs:** `.mp4`, `.mov`, `.mkv`, `.avi`, `.ts`, `.m2ts`, `.mts`, `.mxf`, `.webm` (H.264, H.265/HEVC, VP9, AV1, ProRes; VFR-safe frame-accurate seeking via `PacketIndex` + optional 720p Auto-Proxy).
- **Tactical Data Interop:** Sportscode `.xml` (import/export), RFC-4180 `.csv` (export).
- **Exports:** `.mp4` / `.mkv` / `.mov` (H.264/H.265 + AAC audio), `.png` (annotated stills & 2D boards), `.pdf` (multi-page A4 tactical reports).

---

## Quickstart

1. **Extract** `Replaylark-v1.2.0-Windows-x64-Portable.zip` anywhere (USB drive, desktop, or `Program Files`). No installer or administrator rights required.
2. **Launch** by double-clicking `Replaylark.exe`.
   - If the folder is writable, projects, cache, settings, and logs stay portable inside `./data/` and `./logs/`.
   - If placed in a read-only folder (such as `Program Files`), Replaylark automatically redirects writable data to `%LOCALAPPDATA%\Replaylark\`.
3. **Optional AI Tracking Weights:** Place optional `.onnx` models (`yolo11n_football.onnx` and/or `pitch_keypoints_lite.onnx`) inside `./models/` (see `models/README.txt`). Replaylark works fully out-of-the-box without them using 0-VRAM classical tracking.

---

## Localization (13 Languages)

Replaylark ships with full UI and report localization across 13 LTR languages using native Windows System Font Merging:

- Bahasa Indonesia (`id`)
- English (`en`)
- Espanol (`es`)
- Francais (`fr`)
- Deutsch (`de`)
- Italiano (`it`)
- Portugues (`pt`)
- Nederlands (`nl`)
- Russkiy (`ru`)
- Tieng Viet (`vi`)
- Nihongo (`ja`)
- Hangugeo (`ko`)
- Zhongwen (`zh`)

**Independent PDF Output Language:** The PDF Report Studio lets you choose a report output language independently from the active UI language (for example, edit in Bahasa Indonesia and export a match report in English or Japanese).

---

## Licensing

- **Replaylark Core:** Released under the [MIT License](LICENSE).
- **FFmpeg & Third-Party Libraries:** FFmpeg is dynamically linked via LGPLv2.1+ shared DLLs in `./runtime/` (no GPL `libx264`/`libx265` components bundled). See [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt) for full third-party license notices.
