# Clean-Room Research R4: Background Task System and 2-Pass Video Stabilization

> Scope: Read-only clean-room analysis of MediaEditor Community (MEC v0.9.9) focusing exclusively on `BackgroundTask.h`, `BackgroundTask.cpp`, `BgtaskVidstab.cpp`, the underlying async task runtime (`imgui/addon/BaseUtils/Include/ThreadUtils.h` and `Src/ThreadUtils.cpp`), and direct call-site integration in `MecProject.cpp`, `MediaEditor.cpp`, and `MediaTimeline.cpp`. No MEC source code is copied; all mechanisms are documented as architectural specifications and critique for independent MIT C++20 re-implementation in Replaylark.

---

## 1. Critical License Trap & Clean-Room Verdict

### 1.1 Explicit Verification: GPL `libvidstab` Dependency Trap
- **Confirmed GPL trap in `BgtaskVidstab.cpp`**: `BgtaskVidstab.cpp` contains **zero** native C++ motion estimation, outlier rejection, trajectory smoothing, or image warping math. Every stabilization operation is delegated to two FFmpeg `AVFilterGraph` strings:
  - Pass 1 (`SetupVidstabDetectFilterGraph`, line 1159):
    `vidstabdetect=result=<transforms.trf>:shakiness=...:accuracy=...:stepsize=...:mincontrast=...`
  - Pass 2 (`SetupVidstabTransformFilterGraph`, line 1266):
    `vidstabtransform=input=<transforms.trf>:smoothing=...:optalgo=...:maxshift=...:maxangle=...:crop=...:invert=...:relative=...:zoom=...:optzoom=...:zoomspeed=...:interpol=...`
- **No fallback in `MediaCore/`**: A full scan of `MediaCore/` confirms zero custom stabilization or motion-tracking helpers.
- **License impact**: In FFmpeg, both `vf_vidstabdetect` and `vf_vidstabtransform` wrap `libvidstab`, which is licensed under **GPL v2+** only. Enabling them requires building FFmpeg with `--enable-gpl --enable-libvidstab`, converting the FFmpeg build from LGPL to GPL.
- **Replaylark compliance rule**: Replaylark (MIT application + dynamically linked LGPL FFmpeg) **must never** invoke `vidstabdetect` or `vidstabtransform` and **must never** link `libvidstab`. All stabilization math must be implemented natively in MIT C++20 using OpenCV (Apache 2.0) and GLSL 3.30 Core.

---

## 2. Background Task Architecture (`BackgroundTask.h/.cpp`, `ThreadUtils.h/.cpp`, `MecProject.cpp`)

### 2.1 Class Hierarchy & Factory Pattern
- `SysUtils::AsyncTask` (`ThreadUtils.h`): abstract interface defining `operator()()`, state accessors, `Cancel()`, `WaitDone()`, and `WaitState(state, timeoutMs)`.
- `SysUtils::BaseAsyncTask` (`ThreadUtils.h/.cpp`): template-method base class implementing the execution wrapper:
  1. Sets `m_bRunning = true`.
  2. Runs `_BeforeTaskProc()` -> `_TaskProc()` -> `_AfterTaskProc()`.
  3. On any `false` return, calls `SetState(FAILED)` and resets `m_bRunning = false`.
  4. On all `true` returns, calls `SetState(DONE)` and resets `m_bRunning = false`.
- `MEC::BackgroundTask : public SysUtils::BaseAsyncTask` (`BackgroundTask.h`):
  - Factory: `BackgroundTask::CreateBackgroundTask(jnTask, hSettings)` (`BackgroundTask.cpp`) dispatches on JSON `"type"` (only `"Vidstab"` is implemented).
  - UI/Control extensions: `Pause()`, `IsPaused()`, `Resume()`, `DrawContent(viewSize)`, `DrawContentCompact()`, `GetTaskDir()`, `SaveAsJson(jnTask)`, `Save(path)`, `GetError()`, `SetLogLevel()`.
  - Host callback bridge (`BackgroundTask::Callbacks`): `OnAddMediaItem(hParser)` and `OnCheckMediaItemImported(strPath)`, implemented by `MEC::Project`.

### 2.2 State Machine & Cooperative Cancellation
- **States** (`AsyncTask::State`): `WAITING (0)`, `PROCESSING (1)`, `DONE (2)`, `FAILED (3)`, `CANCELLED (4)`.
- **Allowed transitions** (`BaseAsyncTask::SetState()`, guarded by `m_mtxLock`):
  - `WAITING -> PROCESSING | CANCELLED`
  - `PROCESSING -> DONE | FAILED | CANCELLED`
  - Terminal states (`DONE`, `FAILED`, `CANCELLED`) reject further transitions unless `bForce == true`.
  - `IsStopped()` returns `(IsDone() || IsFailed() || IsCancelled()) && !m_bRunning`.
- **Cooperative cancellation**:
  - `Cancel()` acquires `m_mtxLock`; if state is `WAITING` or `PROCESSING`, sets `m_eState = CANCELLED`.
  - Worker loops poll `while (!IsCancelled())`.
  - **Pause/Resume** (in `BgtaskVidstab`): uses two non-atomic booleans (`m_bPause`, `m_bPauseCheckPointHit`). When `m_bPause` is true, the worker sets `m_bPauseCheckPointHit = true` and loops on `sleep_for(THREAD_IDLE_TIME)`.

### 2.3 Threading, Priority & Scheduling (`ThreadPoolExecutor`)
- **Two-tier executor design** (`ThreadUtils.cpp`):
  - `DefaultThreadPoolExecutorImpl` owns a dispatcher thread (`_ExecutorProc`) and a list of `ThreadExecutorImpl` workers, each owning one dedicated `std::thread` and a 1-slot local task list (`m_iMaxWaitTaskCnt = 1`).
  - Default global pool (`GetDefaultInstance()`): `min=8`, `max=12`, `maxWaiting=12`.
  - Background task pool (`MediaEditor.cpp`, line 11501): `CreateInstance("MecBgtaskExctor")` leaves `m_uMinExecutorCnt = 0`, `m_uMaxExecutorCnt = 0` (**unbounded worker thread creation** on simultaneous tasks) and `m_uMaxWaitingTaskCnt = 0`.
- **No priority queue**: tasks are stored in a plain FIFO `std::list<AsyncTask::Holder>`. There is no OS thread priority lowering (`THREAD_PRIORITY_BELOW_NORMAL` / `nice`) to protect realtime playback.
- **Polling instead of condition variables**: `DefaultThreadPoolExecutorImpl`, `ThreadExecutorImpl`, `WaitDone()`, and `WaitState()` all spin on `this_thread::sleep_for(2 ms)` instead of `std::condition_variable`.

### 2.4 Persistence & Project Reload Lifecycle
- Each task gets a dedicated directory: `<project_dir>/<name>-<16-hex-tick-hash>/`, containing `task.json`, `transforms.trf`, and `TaskOutput.mp4`.
- `MEC::Project::Save()` saves each task's `task.json` and stores the path array in project JSON under `"bg_tasks"`.
- `MEC::Project::Open()` reloads each `task.json`, instantiates the task, immediately calls `hTask->Pause()`, and enqueues it into `m_hBgtaskExctor` so the user must manually resume unfinished work.
- Stage checkpoints (`is_vidstab_detect_done`, `is_vidstab_transform_done`) allow skipping Pass 1 on resume if `transforms.trf` was already completed.

### 2.5 Architectural Bugs & Race Conditions Identified in MEC
1. **Cancellation corrupts stage checkpoints (`BgtaskVidstab.cpp` lines 952, 1071)**: Breaking out of Pass 1 on `IsCancelled()` still executes `m_bVidstabDetectFinished = true;` and then skips Pass 2 and still executes `m_bVidstabTransformFinished = true;`. On save/UI refresh, the task falsely reports transform completion even though `TaskOutput.mp4` was never written.
2. **State mismatch on cancelled return (`ThreadUtils.h` line 77)**: When `_TaskProc()` exits early due to cancellation and returns `true`, `BaseAsyncTask::operator()` calls `SetState(DONE)`, which fails with an error log because `CANCELLED -> DONE` is disallowed.
3. **Reloading a failed task fails to set `FAILED` (`BgtaskVidstab.cpp` line 575)**: On `is_task_failed == true`, `Initialize()` calls `SetState(DONE)` (without `bForce`), which is both the wrong state and rejected from `WAITING`.
4. **Data races on control/progress fields**: `m_eState`, `m_bRunning`, `m_fProgress`, `m_bPause`, and `m_bPauseCheckPointHit` are read across UI and worker threads without `std::atomic` or mutexes (except writes inside `SetState`/`Cancel`).
5. **Project close race (`MecProject.cpp` line 175)**: `Project::Close()` calls `hTask->Cancel()` without `hTask->WaitDone()`, then immediately calls `Save()`, racing against active worker threads.

---

## 3. Deep Analysis of `BgtaskVidstab.cpp` (2-Pass Stabilization Pipeline)

### 3.1 Pass 1: Motion Estimation (`vidstabdetect`)
- **Frame decoding & ingestion**:
  - Creates a standalone `MediaCore::VideoClip` for `[clip_start_offset, clip_start_offset + clip_length]` (supports both video files and image sequences).
  - Iterates frame index `i64FrmIdx = 0, 1, ...`, computing timestamp `i64ReadPos = round(i64FrmIdx * 1000.0 * den / num)` and calling `m_hVclip->ReadSourceFrame(i64ReadPos, bEof, true)`.
  - Frame conversion: `AVFRAME` is cloned; `AVFRAME_HOLDER` is shared; `ImMat` on GPU is converted to CPU `AVFrame` via `ImMatToAVFrameConverter`, while CPU `ImMat` is wrapped via `ImMatWrapper_AVFrame`.
- **Preprocessing / scaling**:
  - **No analysis downscaling**: `SetupVidstabDetectFilterGraph()` scales frames to `VideoOutWidth x VideoOutHeight` (`bicubic` if upscaling, `area` if downscaling) and converts to `AV_PIX_FMT_YUV420P`. Because `MediaTimeline.cpp` sets `use_src_attr = true`, 1080p/4K clips are analyzed at full native resolution.
- **Detection parameters exposed to FFmpeg `vidstabdetect`**:
  - `shakiness` (range 1-10; class default `7`, UI dialog default `5`): controls search range / field size.
  - `accuracy` (range 1-15; class default `10`, UI dialog default `15`): controls number of local measurement fields.
  - `stepsize` (range 1-32; class default `12`, UI dialog default `6`): coarse search grid step before 1-pixel refinement.
  - `mincontrast` (range 0.0-1.0; class default `0.1`, UI dialog default `0.3`): local measurement blocks below this contrast threshold are discarded (crucial on flat grass/sky).
  - **Note on validation bugs**: `Initialize()` lines 311, 325, and 462 use logical `||` instead of `&&` (e.g., `numValue >= 1 || numValue <= 10`), making range checks always pass; line 325 also checks `<= 10` instead of `<= 15` for `accuracy`.
- **Underlying algorithm & `.trf` format** (delegated to `libvidstab`):
  - Places a grid of local measurement fields over luma, rejects low-contrast blocks, finds local shift vectors, rejects foreground outliers via median/MAD-like consistency relative to the dominant global motion, and solves a 2D similarity transform (`dx, dy, da, zoom`).
  - Serializes per-frame local motion vectors and transforms into plain-text `transforms.trf` (`VSMotionDetect` format).
  - **Windows path bug**: `m_strTrfPath` is interpolated raw into `vidstabdetect=result=<path>` without escaping Windows drive-letter colons or backslashes, which breaks FFmpeg's `:` option delimiter on Windows.

### 3.2 Pass 2: Trajectory Smoothing, Warping & Output (`vidstabtransform`)
- **Re-decode & filtergraph**:
  - Resets clip via `m_hVclip->SeekTo(0)` and decodes every frame a second time.
  - Feeds `vidstabtransform` with:
    - `smoothing` (frames; class default `20`, UI default `10`): window of `2 * smoothing + 1` frames for low-pass filtering cumulative camera path.
    - `optalgo`: `0 = gauss` (Gaussian kernel low-pass, default) or `1 = avg` (box moving average). No tripod lock mode is exposed in UI (though `vidstabtransform` supports `tripod` in FFmpeg, MEC omits it).
    - `maxshift` (`-1` = unlimited, or max pixel translation) and `maxangle` (`-1` = unlimited, or max rotation in radians; note UI slider in `MediaTimeline.cpp` line 10688 labels `0..180` degrees but passes the raw value without degree-to-radian conversion!).
    - `crop`: `0 = keep` (fill exposed border with previous frame pixels) or `1 = black` (black border).
    - `relative`: `true` (transforms are frame-to-frame deltas integrated into cumulative trajectory).
    - `zoom` (static preset zoom %), `optzoom` (`0 = disabled`, `1 = optimal static zoom` across clip, `2 = optimal adaptive zoom` per frame), and `zoomspeed` (`0..5`, max zoom % change per frame in adaptive mode; default `0.25`).
    - `interpol`: `0 = no` (nearest), `1 = linear`, `2 = bilinear` (default), `3 = bicubic`.
- **Feedback into timeline playback & export (Offline Destructive Bake)**:
  - `BgtaskVidstab` does **not** attach stabilization metadata to the timeline clip.
  - Instead, it encodes a standalone MP4 (`TaskOutput.mp4`) using `MediaEncoder`.
  - **Hardcoded encoder bug (`SetupEncoder`, line 1326)**: Although `Initialize()` parses `videnc_codec`, `videnc_pixfmt`, `videnc_bitrate`, and `videnc_extra_opts` from JSON, `SetupEncoder()` completely ignores them and hardcodes `h264`, `20 Mbps`, `profile=high`, BT.709 (`colorspace/color_trc/color_primaries = 1`).
  - **No audio stream**: `TaskOutput.mp4` is video-only; original clip audio is dropped.
  - **Manual re-import**: Once finished, the user clicks the Media Bank button (`ICON_BANK`) in `DrawContent()`, triggering `m_pCb->OnAddMediaItem(hParser)` to import `TaskOutput.mp4` as a separate asset. Adjusting any smoothing or zoom parameter requires re-running Pass 2 and re-encoding the entire file.

### 3.3 Memory Footprint, Threading & Error Handling on Edge Cases
- **Memory footprint**: Low-to-moderate (~1-2 active `AVFrame` buffers in the task loop plus `VideoClip` read-ahead queue and H.264 encoder GOP reference frames). No full-clip frame buffering in RAM.
- **Corrupt / short clip failure modes**:
  - **Infinite loop on corrupt/dropped frame**: If `ReadSourceFrame()` returns `nullptr` with `bEof == false`, `i64FrmIdx` is never incremented (`i64FrmIdx++` is inside `if (hFgInfrmPtr)`), causing an infinite loop on the same timestamp.
  - **Division by zero**: `i64ReadPos / i64ClipDur` divides by zero if `i64ClipDur == 0` (corrupt metadata / 0-length clip).
  - **Missing EOF filtergraph flush**: Neither Pass 1 nor Pass 2 sends `av_buffersrc_add_frame(m_pBufsrcCtx, nullptr)` at EOF, nor drains `av_buffersink_get_frame()` in a `while` loop. Any frames buffered inside the filtergraph at clip end are silently lost, and `transforms.trf` may miss trailing frames.
  - **Progress accuracy**: Hardcoded 50%/50% split between Pass 1 and Pass 2 regardless of whether Pass 2 H.264 encoding is 3x-5x slower than Pass 1 detection.

---

## 4. Clean-Room Design for Replaylark: 2-Pass Sideline Football Stabilization

### 4.1 Design Goals & Hardware Constraints
- **License**: 100% MIT C++20 + OpenCV (Apache 2.0) + dynamically linked LGPL FFmpeg (decode/encode only). Zero GPL `libvidstab`.
- **Target hardware**: 2015 8 GB RAM laptops (2-4 CPU cores, Intel HD 5500 / OpenGL 3.30 Core, shared system RAM / 0-VRAM budget).
- **Non-destructive workflow**: Pass 1 produces a tiny motion curve persisted in SQLite (`ProjectDatabase`) or a binary sidecar; Pass 2 computes the smoothed warp curve on CPU in `< 5 ms` and applies it live in the existing GLSL 3.30 Core shader with **zero intermediate video transcodes**, **zero extra VRAM textures/FBOs**, and **instant slider feedback**.

### 4.2 Background Task Runtime Improvements (Replacing MEC's Polling Pool)
Replaylark already has `replaylark::ThreadPool` and C++20 `std::stop_token` (as used in `CameraMotionTracker::trackSequenceAsync`). For background media jobs (stabilization, proxy generation, waveform extraction):
1. **Strict concurrency cap**: Dedicated background lane with `max_workers = 1` (or `max(1, hw_threads / 2 - 1)` at `THREAD_PRIORITY_BELOW_NORMAL` on Windows) so 1080p playback never starves.
2. **Condition-variable wakeup**: Zero 2 ms sleep polling; use `std::condition_variable_any` with `std::stop_token`.
3. **Atomic state & progress**: `std::atomic<TaskState>` and `std::atomic<float>` progress; clean separation between `CANCELLED` and `DONE` (never overwrite `CANCELLED` with `DONE` or mark stage flags complete on abort).
4. **Clean shutdown**: Always `request_stop()` + join/wait before closing `ProjectDatabase` or deleting task workspaces.

### 4.3 Pass 1: Sideline Football Motion Estimation (OpenCV + `CameraMotionTracker`)
Reuses and extends `replaylark::vision::CameraMotionTracker` (`src/vision/CameraMotionTracker.hpp`):

1. **Zero-RGB Luma Extraction & Proxy Downscale**:
   - Decode frames sequentially via LGPL FFmpeg (`avcodec_receive_frame`).
   - Extract the `Y` (luma) plane directly from `AV_PIX_FMT_YUV420P` / `NV12` (zero YUV-to-BGR conversion unless turf masking needs chroma) and downscale via `cv::resize(..., cv::INTER_AREA)` to analysis resolution `640x360` (or `480x270` on 2-core CPUs).
   - Memory per analysis frame: `640 * 360 * 1 byte = 230 KB` (2 frames in flight = `< 0.5 MB` RAM).
2. **Sideline Football Outlier Rejection (Players & Ball Filtering)**:
   - Sideline football footage has two unique hazards: (a) 22 moving players + ball occupying the center of the frame, and (b) large low-texture green turf regions.
   - **Spatial grid feature seeding**: Divide the analysis frame into a `4x3` (or `6x4`) grid and run `cv::goodFeaturesToTrack` (`max_corners = 240`, `quality_level = 0.01`, `min_distance_px = 12`) with a per-cell quota so corners are anchored on static pitch lines, penalty box markings, touchlines, ad boards, and stadium railings rather than clustering on one moving player group.
   - **Foreground exclusion mask**: Reuse `CameraMotionTracker::buildFieldFeatureMask()` plus an optional lightweight temporal motion mask (dilated `|Y_t - Y_{t-1}|` after coarse shift) or jersey-color non-turf blob exclusion inside the pitch polygon.
   - **Forward-Backward Pyramidal LK Flow**: Track corners `t-1 -> t` and `t -> t-1` with `cv::calcOpticalFlowPyrLK` (`winSize = 21`, `maxLevel = 3`). Immediately reject points where forward-backward error `||p - p_fb|| > 1.0 px`.
   - **4-DOF Similarity Model + RANSAC**: Fit a 4-DOF partial affine transform `(dx, dy, da, ds)` using `cv::estimateAffinePartial2D(pts_prev, pts_curr, inliers, cv::RANSAC, 2.5, 2000, 0.995)`.
     - *Why 4-DOF instead of full 8-DOF homography?* Full homography is needed for pitch-plane tactical projection (`CameraMotionTracker`), but for video stabilization on a panning sideline camera, 4-DOF similarity prevents perspective keystone breathing when players or depth parallax (near touchline vs far stands) contaminate vertical features.
   - **Sanity validation & corrupt-frame fallback**: Reuse `CameraMotionConfig` thresholds (`min_inliers >= 12`, `|ds - 1.0| <= max_scale_jump`, `|da| <= 0.15 rad`). If a frame fails validation (whip-pan, referee blocking lens, decode error), record `(0, 0, 0, 1.0)` with `confidence = 0.0` and `low_confidence = true` rather than crashing or looping infinitely.
3. **Compact Serialization (SQLite / Binary Sidecar)**:
   - Store one record per frame:
     `struct StabFrameMotion { int64_t frame_index; int64_t pts_ms; float dx, dy, da, log_ds; uint16_t inliers; float confidence; };` (32 bytes/frame).
   - A 10-minute 30 fps sideline half-clip (18,000 frames) occupies only `576 KB` in SQLite (`clip_stabilization_motion` table) or a `.rlstab` file, with zero multi-gigabyte intermediate MP4s.

### 4.4 Pass 2: CPU Trajectory Smoothing & Border-Free Dynamic Zoom (`< 5 ms`)
Because Pass 1 records are tiny (`< 1 MB`), Pass 2 runs entirely in memory on CPU whenever the user adjusts stabilization settings:

1. **Cumulative Camera Trajectory**:
   - Integrate frame-to-frame deltas (normalized to frame width/height so transforms are resolution-independent between 360p analysis, 1080p playback, and 4K export):
     - `X[t] = sum_{i=1..t} dx[i]`
     - `Y[t] = sum_{i=1..t} dy[i]`
     - `A[t] = sum_{i=1..t} da[i]`
     - `S[t] = sum_{i=1..t} log_ds[i]` (log-domain so multiplicative zoom is linear)
2. **Smoothing Modes**:
   - **Gaussian Low-Pass (Default Pan Smooth)**: Convolve `X, Y, A, S` with a symmetric 1D Gaussian kernel of radius `R` frames (`sigma = max(1.0, R / 3.0)`) using reflect-101 boundary padding (`X[-k] = 2*X[0] - X[k]`) to preserve pan velocity at clip endpoints without edge snapping.
   - **Constant-Velocity Football Pan Mode (Recommended Preset)**: Apply a Savitzky-Golay degree-2 (or double-pass exponential + velocity trend) filter so sustained horizontal pans following a long ball down the wing do not lag behind or rubber-band at the end of the pan.
   - **Tripod / Tactical Lock Mode**: Set target trajectory to the median or anchor frame `(X_0, Y_0, A_0, S_0)` with soft clamping for fixed-tripod high-angle footage.
3. **Correction Transform & Clamping**:
   - Compute residual correction: `cdx = X_smooth - X`, `cdy = Y_smooth - Y`, `cda = A_smooth - A`, `cds = exp(S_smooth - S)`.
   - Clamp `cdx, cdy` to `max_shift_norm` and `cda` to `max_angle_rad` (converted properly from UI degrees to radians!).
   - On `low_confidence` frames (or scene cuts where `|dx| > cut_thresh`), smoothly decay correction toward identity using a short 5-frame feather so cuts never produce violent jumps.
4. **Exact Corner-Projection Dynamic Zoom (Zero Black Borders, No Over-Zoom)**:
   - For each frame `t`, construct the inverse 2D similarity matrix `M_inv(t)` mapping normalized output corners `(-0.5, -0.5), (+0.5, -0.5), (+0.5, +0.5), (-0.5, +0.5)` into source coordinates.
   - Compute the exact minimum uniform zoom `z_req(t) >= 1.0` needed to pull all 4 transformed corners back inside `[-0.5, +0.5]^2`:
     `z_req(t) = max_{c in 4 corners} max(2 * |u_c|, 2 * |v_c|)`.
   - Apply one of three border policies:
     - **Static Optimal Zoom**: `z(t) = min(max_zoom_cap, max_t z_req(t))`.
     - **Adaptive Smooth Zoom (Default for Football)**: Forward-backward asymmetric envelope over `z_req(t)` with max zoom rate `zoom_speed` (e.g., `0.15%` per frame) so zoom rises smoothly *before* a shake peak and relaxes gently afterward without distracting breathing.
     - **Hard Cap + Correction Backoff**: Enforce `max_zoom_cap` (default `1.12` = 12% max crop, preserving player detail). If `z_req(t) > max_zoom_cap` on an extreme tripod kick, scale down `(cdx, cdy, cda)` by `alpha(t) in [0, 1]` via 1-step bisection so the corners stay inside `[0, 1]^2` at `max_zoom_cap` - **guaranteeing zero black borders without over-zooming**.

### 4.5 Zero-VRAM GLSL 3.30 Core Playback & Consistent Export
- **Realtime Timeline Playback (0 extra VRAM)**:
  - For the current frame `t`, compute the `3x3` UV transform matrix `u_stab_uv_matrix` on CPU (incorporating aspect ratio correction `W/H` so rotation `cda` does not shear non-square UV coordinates).
  - Pass `uniform mat3 u_stab_uv_matrix;` (36 bytes) into Replaylark's existing GLSL 3.30 Core video quad shader:
    ```glsl
    vec2 src_uv = (u_stab_uv_matrix * vec3(v_uv, 1.0)).xy;
    ```
  - Sample the existing uploaded video texture directly with hardware `GL_LINEAR` (or optional 4-tap Catmull-Rom bicubic in fragment shader).
  - **VRAM delta: 0 bytes** (no offscreen FBO, no intermediate texture, no CPU readback). Runs at 60 fps effortlessly on 2015 Intel HD 5500 integrated graphics.
- **Export Consistency**:
  - **GPU export path**: renders through the exact same GLSL 3.30 Core shader into the export FBO.
  - **CPU export path**: converts the same normalized `(cdx, cdy, cda, z)` into an OpenCV `2x3` pixel affine matrix and calls `cv::warpAffine(src, dst, M_px, dst.size(), cv::INTER_CUBIC, cv::BORDER_REPLICATE)`.
  - Original audio streams remain untouched and synchronized on the timeline; final export is a single-generation encode.

---

## 5. Summary Comparison: MEC `BgtaskVidstab` vs. Replaylark Clean-Room Design

| Dimension | MEC v0.9.9 (`BgtaskVidstab.cpp`) | Replaylark Clean-Room Target |
| :--- | :--- | :--- |
| **License Compliance** | **GPL trap**: calls FFmpeg `vidstabdetect` / `vidstabtransform` (`libvidstab` GPL v2+) | **100% MIT + LGPL FFmpeg**: OpenCV (Apache 2.0) + GLSL 3.30 Core |
| **Pass 1 Resolution** | Full source resolution (`use_src_attr=true`, e.g., 1080p/4K) | Luma-only `640x360` proxy (`< 0.5 MB` RAM) |
| **Foreground Rejection** | Generic `libvidstab` contrast/block consistency | Sideline football grid-seeded LK + FB-check + turf/player mask + 4-DOF RANSAC |
| **Pass 2 Output Model** | Destructive 20 Mbps H.264 MP4 bake (`TaskOutput.mp4`), audio dropped, manual re-import | Non-destructive `< 1 MB` curve in SQLite; `< 5 ms` CPU smooth; live GLSL `mat3` warp |
| **VRAM Overhead (Playback)** | N/A (plays pre-baked MP4) | **0 bytes extra VRAM** (1 `mat3` uniform in existing quad shader) |
| **Border Policy** | `optzoom` static/adaptive or `keep`/`black` crop | Exact 4-corner projection + smooth adaptive zoom + `max_zoom_cap` backoff (zero black edges) |
| **Task Concurrency / Cancel** | Unbounded threads, 2 ms sleep polling, cancellation corrupts checkpoint flags | Capped low-priority worker, `std::stop_token` + CV, atomic state/progress |
