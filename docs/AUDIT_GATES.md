# Replaylark v1.0.0 Audit Gates and Verification Matrix

This document defines the mandatory static and runtime quality gates (**A1-A5**) for **Replaylark** targeting the 2015 / GTX 1050 2 GB / 8 GB RAM baseline, plus the 6-point pre-release manual verification matrix. No phase (Phases 1-8) may be marked complete while any applicable gate fails.

---

## 1. Mandatory Quality Gates (A1-A5)

### A1 - Memory and Handle Safety

Every native resource must be owned by a deterministic RAII wrapper with move semantics and zero raw owning pointers across subsystem boundaries:

- **FFmpeg:** Custom `std::unique_ptr` deleters for `AVFormatContext` (`avformat_close_input` / `avformat_free_context`), `AVCodecContext` (`avcodec_free_context`), `AVFrame` (`av_frame_free`), `AVPacket` (`av_packet_free`), `SwsContext` (`sws_freeContext`), `SwrContext` (`swr_free`), and `AVBufferRef` (`av_buffer_unref`).
- **OpenGL 3.3 Core:** RAII classes for `GLuint` textures, framebuffers (FBO), vertex arrays (VAO), vertex buffers (VBO), and shader programs; destructors assert valid context or queue deferred deletion on the owning context thread.
- **SQLite3:** RAII wrappers for `sqlite3*` (`sqlite3_close_v2`) and `sqlite3_stmt*` (`sqlite3_finalize`), plus RAII transaction guards that auto-rollback on scope exit unless explicitly committed.
- **Win32:** RAII `UniqueHandle` closing `HANDLE` (`CloseHandle`) for process handles, file handles, and the single-instance mutex (`Global\Replaylark_SingleInstance_Mutex`).
- **Verification:** Zero handle leaks across 100 open/close media cycles and 50 project reload cycles (checked via Windows Task Manager / `GetProcessHandleCount` and CRT debug heap in debug builds).

### A2 - Bounded Memory and GPU Budget

- **Frame Ring Buffer Cap:** `FrameRingBuffer` must strictly enforce the configured `16-24` frame limit during rapid 1080p and 4K timeline scrubbing. Oldest frames outside the playhead window are evicted before decoding new frames.
- **System RAM Ceiling:** Active 720p/1080p playback and scrubbing must stay `< 850 MB` working set RAM (leaving ample headroom on 8 GB Windows 10/11 systems).
- **VRAM Ceiling (Classical Path):** Baseline OpenGL 3.3 rendering (video textures + 4-pass FBOs + UI atlas + 0-VRAM Classical OpenCV tracking) must remain `< 350 MB` VRAM (`150-350 MB` typical), ensuring smooth operation on 2 GB GTX 1050 / GTX 950 / RX 460 cards.
- **Auto-Proxy Enforcement:** Tier 0 automatically triggers 720p proxy generation for >=1080p60 or 4K inputs; proxy files are stored under `./data/cache/` (or `<project_dir>/cache/`) and respect cache cleanup.
- **Verification:** Automated `--self-test-media`, `--self-test-vision`, and `--self-test-render` plus 10-minute continuous scrub soak test verifying flat RAM/VRAM curves.

### A3 - Brand, Anti-Theme-Leak, and Multi-Language Integrity

- **Zero Hardcoded UI Colors:** Zero hardcoded `IM_COL32(...)` calls for theme-dependent UI chrome (backgrounds, borders, buttons, text). All UI colors must be pulled from the active `StudioTheme` palette (`Sumi Graphite` `#0F1012` / `Daylight Paper` `#F7F7F5` / `System`) and the 5 accent swatches (`indigo` default `#5B4CE6`/`#331D8A` + `#F8B4CB` subtle lark highlight, `orange`, `green`, `red`, `blue`).
- **Anti-Theme-Leak Rule:** Video viewport borders, pitch footage backgrounds, 2D board canvases, and PDF preview pages remain 95% neutral with zero color cast.
- **Crisp Top-Bar Brand Mark:** The Replaylark logo in the top bar must be rendered via a pre-rasterized, mipmapped/linear-filtered OpenGL texture (`assets/logo-mark-dark.svg` in dark mode, `assets/logo-mark-light.svg` in light mode) vertically centered beside the lowercase `replaylark` wordmark. Never draw the logo with jagged `ImDrawList` triangle/circle primitives.
- **Zero Raw i18n Keys:** No dotted localization keys (e.g., `settings.tabs.01_general`) may ever appear in any workspace, menu, tooltip, or dialog.
- **Zero Clipped Buttons Across Key Locales:** Layout widths and tab bars must accommodate longer strings (notably `de` and `id`) and CJK glyph metrics (`ja`, `ko`, `zh`) without text truncation or overlapping controls across `id`, `en`, `de`, `ja`, `ko`, and `zh`.

### A4 - Win32 Portability and Path Hygiene

- **Long Path & Unicode Support:** All filesystem calls use UTF-16 `std::wstring` with `\\?\` prefix handling for paths exceeding `MAX_PATH` (260 chars), supporting non-ASCII match/folder names (Japanese, Korean, Chinese, Cyrillic, Vietnamese, accented Latin).
- **Read-Only Fallback:** If the portable `Replaylark/` folder is not writable (e.g. `Program Files` or locked USB), `Replaylark.exe` transparently redirects writable state (`data/`, `logs/`, `settings.json`) to `%LOCALAPPDATA%\Replaylark\` and logs the active storage mode.
- **Atomic Persistence:** All JSON (`settings.json`, `user_states.json`, exported templates) writes go to `<file>.tmp`, flush to disk, and atomically replace the target (`MoveFileExW` with `MOVEFILE_REPLACE_EXISTING`).
- **NTFS Filename Sanitization:** Exported `.mp4`, `.png`, `.pdf`, `.xml`, `.csv` filenames strip/replace reserved characters (`<>:"/\|?*`), trailing dots/spaces, and reserved Windows device names (`CON`, `PRN`, `AUX`, `NUL`, `COM1-9`, `LPT1-9`).
- **Zero-Console Startup:** Both `Replaylark.exe` and `runtime/ReplaylarkCore.exe` link with `/SUBSYSTEM:WINDOWS` (`WIN32`) so no black console window flashes on launch (headless `--self-test-*` attaches to parent console if present).
- **High-DPI v2 and Monitor Recovery:** Per-Monitor DPI Awareness v2 enabled via manifest (`100%` to `200%` scaling without blur). On startup, saved window bounds are validated against active `EnumDisplayMonitors` rectangles; off-screen coordinates reset cleanly onto the primary monitor.
- **Zero Hardcoded Developer Paths:** Static scan confirms zero occurrences of absolute developer drive or home-directory paths anywhere in configs, templates, shaders, or source code.

### A5 - Crash and Corrupt-Media Resilience

- **Corrupt / Truncated Media:** Importing a 0-byte, truncated, or header-corrupted `.mp4`, `.ts`, `.mkv`, or `.mov` must display a localized non-fatal error banner and never crash or leave orphan `media_assets` rows.
- **Missing Audio Streams:** Video-only captures (common in tactical wide-angle cameras and screen recordings) must play, scrub, hold stop-frames, and export `.mp4` cleanly without blocking on `miniaudio` clock sync.
- **VFR Recordings:** Variable frame rate captures (e.g. phone/screen recordings) must rely on `packet_index` PTS timestamps so audio/video sync, tagged clip boundaries, and telestration keyframes never drift.
- **Dual-Screen Hot-Unplug:** Disconnecting the secondary display while Dual-Screen Presenter Mode is active must cleanly close the presenter window, release shared viewport resources without invalidating the main OpenGL context, and notify the user without crashing.

---

## 2. Per-Phase Gate Enforcement

| Phase | Required Quality Gates | Required Headless CLI Self-Tests |
| :--- | :--- | :--- |
| **Phase 1 - Launcher & Core Shell** | A1, A3, A4 | `--self-test-hw` |
| **Phase 2 - Media Engine & Auto-Proxy** | A1, A2, A4, A5 | `--self-test-hw`, `--self-test-media` |
| **Phase 3 - SQLite & Tagging Studio** | A1, A3, A4 | `--self-test-db` |
| **Phase 4 - Telestration & Turf Keying** | A1, A2, A3 | `--self-test-render` |
| **Phase 5 - Classical Vision & DirectML** | A1, A2, A5 | `--self-test-vision` |
| **Phase 6 - 2D Tactical Board & Timeline** | A1, A2, A3, A4 | `--self-test-db`, `--self-test-render` |
| **Phase 7 - Dual-Screen & PDF Report** | A1, A3, A4, A5 | `--self-test-render` |
| **Phase 8 - Hardening & Packaging** | A1, A2, A3, A4, A5 + 6-Point Matrix | All 5 (`hw`, `db`, `media`, `vision`, `render`) |

---

## 3. 6-Point Pre-Release Manual Verification Matrix

All 6 test cases must be executed and signed off before tagging `v1.0.0`:

| # | Test Scenario | Environment / Setup | Pass Criteria |
| :--- | :--- | :--- | :--- |
| **1** | **Clean Standard User Launch** | Clean Windows 10/11 Standard User account (no admin rights, no dev tools or Visual Studio installed) | `Replaylark.exe` launches with zero console flash, zero missing DLL errors, single-instance mutex blocks duplicate launch and focuses existing window |
| **2** | **Read-Only `Program Files` Launch** | Copy `Replaylark/` into read-only `Program Files\Replaylark\`, launch as Standard User | App starts cleanly, redirects `settings.json`, `data/`, and `logs/` to `%LOCALAPPDATA%\Replaylark\`, saves project and settings without permission errors |
| **3** | **Legacy GPU / CPU-Only Fallback** | Tier 0 (CPU/2015 iGPU or forced `--tier0`) and Tier 1 (GTX 1050 2 GB baseline) | Hardware decode falls back cleanly to SW if unsupported; `libx264` export succeeds; classical OpenCV tracking runs at `0 MB` extra VRAM; total RAM `< 850 MB`, VRAM `< 350 MB` |
| **4** | **Dual-Screen Hot-Unplug** | Extend Display active with Presenter Mode open on Monitor 2; physically unplug HDMI/DP cable during playback | Presenter window closes gracefully, main editor continues playing without OpenGL error or crash, status toast informs user; restarting app restores window on Monitor 1 |
| **5** | **1080p / 4K VFR Render Test** | Import VFR 1080p60 and 4K `.mp4` + video-only `.ts`; add tags, Hybrid 3D turf-keyed telestration, Stop-Frame, and inserted 2D Board clip; export `.mp4` and `.pdf` | Accurate frame scrubbing via `packet_index`, zero A/V drift, turf keying renders under players, stop-frame holds exact duration, exported `.mp4` and `.pdf` open cleanly in external viewers |
| **6** | **13-Language Visual Spot Check** | Cycle UI across `id, en, es, fr, de, it, pt, nl, ru, vi, ja, ko, zh` at `100%` and `150%` DPI; generate PDF report in a different language than UI | All glyphs render cleanly via Windows System Font Merging (zero missing `???` boxes), zero raw dotted keys, zero clipped buttons in `de`/`id`/`ja`/`ko`/`zh`, independent PDF output language verified |
