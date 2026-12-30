# Replaylark Pro NLE Algorithms & Architecture Specification

> Status: Final Clean-Room Synthesis (R5 of 5). Consolidates findings from `docs/nle_research/01_mediacore_playback.md`, `02_timeline_algebra.md`, `03_filters_gizmo_shaders.md`, and `04_vidstab_bgtasks.md` against Replaylark's current v2.0 C++20 / OpenGL 3.30 Core / React codebase. All algorithms are specified for 100% original MIT C++20 re-implementation with dynamically linked LGPL FFmpeg and Apache 2.0 OpenCV.

---

## 1. License Purity & Anti-Bug Guardrails

### 1.1 License Purity Checklist (Strictly MIT + Dynamically Linked LGPL-2.1+ FFmpeg)
1. **Zero MEC / `MediaCore` code reuse**: MEC v0.9.9 and `MediaCore` are LGPL-3.0. Replaylark must never copy, translate line-for-line, or link against MEC or `MediaCore` headers/sources. Only clean-room algorithms, state machines, and invariants may inform Replaylark's original MIT implementation.
2. **Zero GPL `libvidstab` trap (verified in R4)**: `BgtaskVidstab.cpp` delegates 100% of stabilization to FFmpeg's `vidstabdetect` and `vidstabtransform` filters, which wrap GPL v2+ `libvidstab` and require `--enable-gpl`. Replaylark must **never** invoke `vidstabdetect` or `vidstabtransform`; stabilization must be implemented natively in MIT C++20 using OpenCV (Apache 2.0) + `CameraMotionTracker` + GLSL 3.30 Core.
3. **FFmpeg LGPL-2.1+ build hygiene**:
   - Build FFmpeg strictly **without** `--enable-gpl` and **without** `--enable-version3` (excluding `libx264`, `libx265`, `libvidstab`, and LGPLv3 components).
   - Link FFmpeg dynamically (`.dll`/`.so`/`.dylib`) and ship LGPL license notices + build flags.
   - Use hardware encoders (`h264_mf`, `h264_nvenc`, `h264_qsv`, `h264_amf`) or LGPL-compatible software encoders (`libopenh264` / `mpeg4` / VP9) rather than GPL `libx264`.
4. **No LGPLv3/GPL UI or subtitle traps**: Keep Replaylark's existing FreeType / React / OpenGL 3.30 Core text & overlay stack; never pull in `libass`/`fontconfig` or Vulkan-only shader dependencies.

### 1.2 Consolidated Anti-Bug Guardrails (MEC R1-R4 Bugs Explicitly Avoided)
| Source | MEC Bug / Architectural Flaw | Replaylark Guardrail |
| :--- | :--- | :--- |
| **R1** | `AudioClip` ignores `suspend` on `Start()`, keeping 50+ audio decoders/threads open | Apply unified `+-1000 ms` active-window suspend/wakeup pooling to **both** video and audio clips |
| **R1** | Zero `std::condition_variable` in `MediaCore`; 20 ms worker sleep loops add up to 60 ms seek latency | Use `std::condition_variable_any` + `std::stop_token` across all decode/mix/background workers |
| **R1** | `AudioEffectFilter` runs `alimiter` *before* `volume` and applies step gain changes (zipper clicks) | Keep 32-bit float headroom through per-sample ramped gain/fade, run single limiter/`tanh` **post-mix** |
| **R1** | `GridTexturePoolContainer` divides `gridIndex` by `m_gridSize.y` instead of `x` and mischecks pool cap | Compute tile coordinates via `row = idx / cols; col = idx % cols` and check against `maxAtlasCount` |
| **R2** | `int64_t` millisecond storage + repeated `round()` causes 1 ms drift at `29.97` / `23.976` / `59.94` fps | Use exact rational ticks (`int64_t` at `90000` ticks/sec or rational `frame_num/frame_den`) for canonical clip math |
| **R2** | `Clip::Moving()` hard-rejects (`diff = 0`) on 3-way overlap; `Clip::Cropping()` skips 3-way overlap check; `CanInsertClip()` misses full-containment overlap | Enforce standard interval test (`a.start < b.end && b.start < a.end`) on **both** Move and Trim, clamping `diff` to exact legal boundary |
| **R2** | `UndoOneRecord` / `RedoOneRecord` calls `Clip::Cropping()`, re-triggering snapping and inverting sign on image redo | Undo/Redo applies pure structural deltas directly to `SequenceModel`, completely bypassing UI snap/drag logic |
| **R2** | `max_handle_width = clipP2.x - clipP1.x / 3.0f` (operator precedence bug); `mLinkedTrack` 1:1 pointer clobbering | Parenthesize `(clipWidth) / 3.0f` (capped at `12 px`); store A/V linking strictly as `ClipGroup` IDs |
| **R2** | `O(M * N)` brute-force snapping; missing playhead/marker targets; strided waveform skips transients | `O(M log N)` sorted-array binary search including playhead/markers/Stop-Frames; hierarchical waveform LOD pyramid |
| **R3** | `ImNewCurve.cpp` picks `p1->type` vs `p2->type` at midpoint, causing discontinuous value jump | Bind segment interpolation strictly to outgoing keyframe `k0.interp` in sorted `std::vector<Keyframe>` (`O(log K)`) |
| **R3** | `VideoTransformFilter_Base.h` typos (`SetPosOffsetY` calls `SetPosOffsetRatioX`; opacity checks `m_fRotateAngle`); straight-alpha dark halos | Unit-tested `Transform2D` struct with explicit pivot + premultiplied alpha (`GL_ONE, GL_ONE_MINUS_SRC_ALPHA`) |
| **R3** | Visual Blueprint VM per filter event adds mutex/JSON bloat; `AudioFadeNode` uses linear `-3 dB` dip per buffer | Flat ordered `EffectStack` + declarative `EffectDescriptor` registry; per-sample equal-power crossfades (`cos/sin`) |
| **R4** | `BgtaskVidstab` sets `detect_done` & `transform_done = true` even when cancelled; missing EOF filter flush; infinite loop on null frame; `||` instead of `&&` range checks; raw Windows path in filter string | Atomic `TaskState` (`CANCELLED` never overwritten by `DONE`), explicit EOF drain, frame-index advance on corrupt frame, native C++/OpenCV stabilization (no FFmpeg filter string) |

---

## 2. Concrete File-by-File Gap Matrix (Replaylark Current v2.0 vs. Target Pro NLE)

| Replaylark File | Current v2.0 Capability / Limitation | Target Clean-Room Pro NLE Algorithm (Ref R1-R4) |
| :--- | :--- | :--- |
| `src/v2/V2HostWindow.hpp`, `src/v2/V2HostWindow.cpp` | Single `VideoDecoder` + single `AudioEngine`; wall-clock `playhead_precise_ms_ += dt * rate` (A/V drift risk); synchronous `video_decoder_.seekToTimeMs()` on 60 Hz UI render thread; no audio scrub probe | **Audio-master clock** (R1 Sec 2.1/2.3) driving video pull-sampling + atomic CAS stale-frame drop (R1 Sec 2.2); multi-clip `DecoderPool` (`+-1000 ms` active window, R1 Sec 3.1); `200 ms` 4-state audio scrub probe (R1 Sec 4.2); Stop-Frame / Speed Ramp exact clock sync |
| `src/media/VideoDecoder.hpp`, `src/media/FrameRingBuffer.hpp` | Solid `std::jthread` + `std::condition_variable_any` + LRU `FrameRingBuffer` (16-24 frames, `<= 256 MB`), but every seek flushes decoder; no seek-point elision, no overshoot backoff, no suspend/wakeup lifecycle | Add `VIDEO_SEEK_POINTS` keyframe elision check (`seekPoint <= pktTail && target >= frameHead`, R1 Sec 4.1), 4-frame overshoot backoff, `Suspend()` / `Wakeup()` resource release keeping `PacketIndex` resident (R1 Sec 3.1), and seeking-flash fallback frame (R1 Sec 4.2) |
| `src/media/WaveformExtractor.hpp` | Flat single-resolution `20 buckets/sec` array; `ProTimeline.tsx` requests fixed `bins: 96` once per clip regardless of zoom | Build **4-level hierarchical min/max LOD pyramid** (`256 / 1024 / 4096 / 16384` samples/bucket, R2 Sec 5.2) cached in `.wf2` so zooming from 1 s to 3 hr renders exact transients in `O(viewport_width)` without skipping peaks |
| `src/timeline/SequenceModel.hpp`, `src/timeline/TimeRemapper.hpp` | Integer `TimecodeMs` across 7 fixed tracks; no `ClipGroup` A/V linking, no track `muted`/`soloed`/`locked` flags, no `mark_in`/`mark_out`, no `Overlap` transition entities, no per-clip `EffectStack` or stabilization curve | Add rational-tick canonical coordinates (`Ticks90k`, R2 Sec 1.2), `ClipGroup` linked A/V (J/L cuts), `TrackState { muted, soloed, locked, height }`, `mark_in`/`mark_out` + named `TimelineMarker`s, max-2 `Overlap` auto-crossfade model (R2 Sec 2), flat `EffectStack` (R3 Sec 1.3), and `StabMotionTrack` reference (R4 Sec 4.3) |
| `src/timeline/TimelineOperations.hpp` | Supports Split, Trim, Duplicate, Stop-Frame, Remove Gaps, Move with basic `computeSnappedStartMs` (no break-free hysteresis, no playhead/marker targets); missing Ripple/Rolling/Slip/Slide and max-2-overlap clamping | Implement `O(M log N)` magnetic snapping (`20 px` attract / `4 px` break-free to playhead, edges, Stop-Frames, markers, R2 Sec 4), max-2-overlap boundary clamping + auto-crossfade (R2 Sec 2.3), Ripple / Rolling / Slip / Slide / Razor (`C`) / Linked J-L Cuts (R2 Sec 3.4), and pure-delta `ICommand` Undo/Redo (R2 Sec 5.3) |
| `src/render/FrameCompositor.hpp`, `src/render/OffscreenRenderer.hpp` | 4-pass GL 3.30 pipeline (`YUV -> RGB`, `Turf Mask`, `Telestration`, `Composite`); only `Crossfade` & `DipToBlack` transitions; basic `camera_crop_rect`; straight-alpha blending; no color grading, CAS sharpen, Gaussian blur, or stabilization matrix | Upgrade to **premultiplied-alpha** compositor (R3 Sec 3.3), add `uniform mat3 u_stab_uv_matrix` (0-VRAM stabilization, R4 Sec 4.5), single-pass GL 3.30 **uber color-grade shader** (Exposure/Brightness/Contrast/Saturation/Gamma/WB), 9-tap **CAS sharpen**, 2-pass **separable Gaussian blur**, and unified transition suite (Dissolve, Dip, Wipe, Slide, Push) shared with `OffscreenRenderer` |
| `src/bridge/V2SessionBridge.hpp` | Ad-hoc background threads (`scan_thread_`, `track_thread_`, `export_poll_thread_`, `board2d_export_thread_`, `report_export_thread_`) plus `proxy_generator_` in `V2HostWindow`; no unified job queue or 2-pass stabilization | Introduce unified `BackgroundJobManager` (priority lanes, `std::stop_token`, CV wakeup, atomic progress, SQLite persistence, R4 Sec 4.2) and `StabilizationJob` (MIT OpenCV + `CameraMotionTracker` 4-DOF RANSAC + `< 5 ms` CPU smoother, R4 Sec 4.3-4.4) |
| `ui-web/src/features/timeline/ProTimeline.tsx` | Canvas2D 7-track renderer with `S` split, Stop-Frame drag resize, basic zoom/scroll, fixed 96-bin waveform; missing track header Mute/Solo/Lock, Razor (`C`), Ripple/Rolling/Slip/Slide tools, marquee multi-select, `I`/`O` range, cursor-anchored `Ctrl+Wheel` zoom, snap guide lines, and fade handles | Add track header Mute/Solo/Lock controls (R2 Sec 6), marquee multi-select, `C` Razor + Ripple/Rolling/Slip/Slide modifiers, `I`/`O` export range bar, cursor-anchored `Ctrl+Wheel` zoom (R2 Sec 5.1), 2 px snap guide line, LOD waveform rendering, and drag-able audio fade-in/out handles |
| `ui-web/src/features/editor/CanvasHud.tsx`, `EditorInspector.tsx` | Telestration handles, marquee, inline text, 4-point manual pitch calibration, and inspector for telestration/dimming/turf/branding; no on-canvas 2x3 affine Transform/Crop gizmo, no Effect Stack inspector, no Keyframe curve editor | Add interactive **Transform/Crop/Rotate Gizmo** on `CanvasHud.tsx` (4-corner opposite-pinned scale, 4-edge rotated crop, top-stalk rotation, aspect-fit modes, synced with 3D Pitch Homography & Turf Keying, R3 Sec 2.2) + declarative `EffectStack` & keyframe curve panel in `EditorInspector.tsx` (R3 Sec 3.2) |

---

## 3. 2015 PC Hard Constraints Verification

Every algorithm in this specification is verified against Replaylark's 2015 laptop target (Dual/Quad-core CPU, 8 GB system RAM, Intel HD 5500 / OpenGL 3.30 Core, Windows 10/11):

| Constraint | Hard Budget | Verification Across E1-E5 |
| :--- | :--- | :--- |
| **Total Process RAM** | **`< 850 MB`** | - **Active Decoder Pool (E1)**: `+-1000 ms` active window limits open decoders to at most 2-3 clips simultaneously (typically 1-2 video + 2 audio). `FrameRingBuffer` retains hard `<= 256 MB` cap (16-20 NV12/YUV420P 720p/1080p frames = ~25-60 MB). Suspended clips free `AVCodecContext` + `AVFormatContext`, keeping only compact `PacketIndex` (`< 2 MB` per 2-hr clip).<br>- **Waveform LOD Pyramid (E2)**: 4-level min/max pyramid at 256 base samples/bucket = `~11 MB` max for a 2-hr match on disk, `< 2 MB` resident in RAM for visible viewport.<br>- **Effect Stack & Keyframes (E3)**: Sorted `std::vector<Keyframe>` + flat `EffectInstance` list = `< 1 MB` per project.<br>- **2-Pass Stabilization (E5)**: Pass 1 processes luma-only `640x360` proxy (2 frames in flight = `0.46 MB` RAM); 10-min 30 fps motion curve = `0.58 MB` in SQLite. No intermediate MP4s.<br>- **WebView2 + Host + OpenGL FBOs**: ~250-350 MB baseline + ~45 MB FBOs -> **Peak total ~480-680 MB** (safely under `850 MB`). |
| **OpenGL Version** | **OpenGL 3.30 Core ONLY** | Zero compute shaders (`GL_COMPUTE_SHADER`), zero SSBOs, zero Vulkan-only `float16_t` extensions. All shaders (uber color-grade, 9-tap CAS sharpen, 2-pass separable Gaussian blur, 5 transition shaders, premultiplied-alpha composite, and `u_stab_uv_matrix` stabilization warp) use `#version 330 core` fullscreen-triangle fragment shaders with `sampler2D` and standard `uniform` blocks. |
| **`child_hwnd_fallback` Airspace Compatibility** | **100% compatible** | All React overlays (`CanvasHud.tsx` Transform/Crop Gizmo, `ProTimeline.tsx` popovers, `BackgroundJobsDrawer`) respect `viewportMode === "child_hwnd_fallback"` (rendering gizmo handles on WebView2 top-bar/inspector fallback or pausing native `gl_hwnd_` via `setViewportVisible(false)` when modal drawers overlap the viewport, identical to existing `V2HostWindow` airspace guards). |
| **0-VRAM / CPU Fallback (`--force-cpu`)** | **Full parity** | - **Stabilization (E5)**: Playback uses 1 `mat3` uniform (**0 extra VRAM bytes**); CPU export / `--force-cpu` uses `cv::warpAffine(..., INTER_LINEAR/CUBIC, BORDER_REPLICATE)` with the exact same 2x3 matrix.<br>- **Color / Blur / Transitions (E3/E4)**: Ping-pong FBO count capped at 2 reusable `RGBA8` FBOs (~16 MB at 1080p, shared with existing `FrameCompositor` FBOs); `--force-cpu` path runs OpenCV / SIMD CPU equivalents on `DecodedVideoFrame` with zero extra GPU allocations. |

---

## 4. 5-Phase Clean-Room Execution Roadmap (`Phase E1` -> `Phase E5`)

### Phase E1: Pro Playback Engine (Audio-Master Clock, Active-Window Decoder Pool & Scrubbing)
- **Scope & Algorithms**:
  1. **Audio-master clock + pull-sampling**: Drive `V2HostWindow` timeline clock from `AudioEngine` hardware sample counter (with smooth steady-clock fallback when audio-silent or during Stop-Frame holds). Video pull-sampling selects latest decoded frame `<= master_pts` and atomically drops stale unstarted decode tasks via `std::atomic<uint8_t>` CAS (`DROP_BIT | START_BIT`).
  2. **`+-1000 ms` active-window `DecoderPool` (Video AND Audio)**: Lazy-open clips within `[-1000 ms, duration + 1000 ms]` of playhead; suspend distant clips (joining worker threads, flushing queues, closing `AVCodecContext` + `AVFormatContext`, keeping `PacketIndex` resident).
  3. **Seek elision & overshoot backoff**: Use `PacketIndex` (`VIDEO_SEEK_POINTS`) to skip `avformat_seek_file` when target is already reachable sequentially from current demux/ring cursor; add 4-frame backoff on keyframe overshoot and seeking-flash fallback frame during drag.
  4. **200 ms audio scrub probe**: 4-state probe machine (`playing -> mute -> seek+unmute -> idle`) on `AudioEngine` when scrubbing timeline ruler, plus per-clip drift compensation (`> 200 samples` skip/pad).
  5. **Stop-Frame & Speed Ramp exact sync**: Unify `TimeRemapper::mapTimelineToSource()` with audio-master clock and `AudioEngine::setRate()` so speed ramps and Stop-Frame holds transition sample-accurately with zero clicks.
- **Files to Create / Edit**:
  - *Create*: `src/media/DecoderPool.hpp`, `src/media/DecoderPool.cpp`, `src/media/PlaybackClock.hpp`, `src/media/PlaybackClock.cpp`, `tests/test_e1_playback_engine.cpp`.
  - *Edit*: `src/media/VideoDecoder.hpp`, `src/media/VideoDecoder.cpp`, `src/media/AudioEngine.hpp`, `src/media/AudioEngine.cpp`, `src/v2/V2HostWindow.hpp`, `src/v2/V2HostWindow.cpp`.
- **RPC Additions**:
  - `playback.scrubStart`, `playback.scrubTo { timeMs, audioProbe }`, `playback.scrubEnd`.
  - Extend `telemetry.playhead` with `clockSource` (`"audio" | "wall"`), `activeDecoders`, `droppedFrames`.
- **Mandatory Exit Gates**:
  - `ctest -R test_e1_playback_engine` (verifies seek elision, 50-clip pool memory bound `<= 3` active decoders, CAS stale-frame drop, 200 ms scrub probe state transitions, Stop-Frame + Speed Ramp clock continuity).
  - `Replaylark.exe --self-test-playback-e1` (headless 60-second simulated multi-clip playback + rapid scrub stress test asserting `< 850 MB` RAM and `< 15 ms` A/V drift).

---

### Phase E2: Pro Timeline Edit Algebra, Snapping, Track Controls & Waveform LOD
- **Scope & Algorithms**:
  1. **Rational-tick precision**: Introduce `Ticks90k` (`int64_t`, 90,000 ticks/sec) as canonical timeline unit in `SequenceModel` with exact conversion helpers to/from `TimecodeMs` and project `Rational fps` (zero drift at 23.976/29.97/59.94 fps).
  2. **Max-2-overlap clamping & auto-crossfade**: Enforce standard interval overlap check (`a.start < b.end && b.start < a.end`) on both Move and Trim, clamping drag deltas to the exact legal boundary before a 3rd-layer overlap; auto-create/resize `Overlap` transition records (video dissolve + equal-power audio crossfade) on 2-clip overlaps.
  3. **`O(M log N)` magnetic snapping**: Sorted candidate index containing clip edges, playhead, Stop-Frame boundaries, `mark_in`/`mark_out`, and named timeline markers; `20 px` attract radius and `4 px` (`1/5`) break-free hysteresis, plus 2 px vertical guide line on `ProTimeline.tsx`.
  4. **Pro NLE edit modes**: Add Ripple Delete / Ripple Trim, Rolling Edit (adjacent shared edge), Slip Edit (shift source in/out), Slide Edit (shift clip between neighbors), Razor tool (`C` key + click), and `ClipGroup` linked A/V (with `Alt`-drag J/L-cut override).
  5. **Track Mute/Solo/Lock, Marquee, In/Out (`I`/`O`), Waveform LOD & Pure-Delta Undo/Redo**: Independent `muted`/`soloed`/`locked` per track (`audible = anySolo ? solo : !mute`), marquee multi-select box on `ProTimeline.tsx`, `I`/`O` export range bar, cursor-anchored `Ctrl+Wheel` zoom, 4-level hierarchical waveform LOD pyramid (`256/1024/4096/16384`), and pure-delta `ICommand` Undo/Redo (zero snap re-trigger, capped at 200 entries).
- **Files to Create / Edit**:
  - *Create*: `src/timeline/TimelineSnapIndex.hpp`, `src/timeline/TimelineSnapIndex.cpp`, `src/timeline/EditAlgebra.hpp`, `src/timeline/EditAlgebra.cpp`, `tests/test_e2_timeline_algebra.cpp`.
  - *Edit*: `src/timeline/SequenceModel.hpp`, `src/timeline/SequenceModel.cpp`, `src/timeline/TimelineOperations.hpp`, `src/timeline/TimelineOperations.cpp`, `src/media/WaveformExtractor.hpp`, `src/media/WaveformExtractor.cpp`, `src/bridge/V2SessionBridge.hpp`, `src/bridge/V2SessionBridge.cpp`, `ui-web/src/features/timeline/ProTimeline.tsx`, `ui-web/src/bridge/rpc.ts`.
- **RPC Additions**:
  - `timeline.rippleDelete`, `timeline.rollingEdit`, `timeline.slipEdit`, `timeline.slideEdit`, `timeline.razorCut`, `timeline.setTrackState { track, muted, soloed, locked }`, `timeline.setInOut { markInMs, markOutMs }`, `timeline.linkClips` / `timeline.unlinkClips`, `timeline.getWaveformLod { stripId, startMs, endMs, widthPx }`.
- **Mandatory Exit Gates**:
  - `ctest -R test_e2_timeline_algebra` (rational tick round-trip at 29.97 fps, 3-way overlap clamp on Move & Trim, `O(M log N)` snap hysteresis, Ripple/Rolling/Slip/Slide invariants, J/L cut group preservation, pure-delta Undo/Redo without snap drift, waveform LOD peak fidelity).
  - `Replaylark.exe --self-test-timeline-e2` (full RPC round-trip + SQLite save/reload verification).

---

### Phase E3: Filter Stack, Keyframe Curves & Audio Mastering
- **Scope & Algorithms**:
  1. **Flat ordered `EffectStack` + declarative `EffectDescriptor` registry**: Replace ad-hoc clip properties with `std::vector<EffectInstance>` per strip (each with `effect_id`, `enabled`, `[start_tick, end_tick)`, ordered `ParamValue` map, and optional keyframe curves), driven by a single C++20 `EffectDescriptor` registry that auto-generates JSON serialization, shader uniform bindings, and React Inspector controls.
  2. **`O(log K)` sorted-vector keyframe curves**: `KeyframeCurve` stores sorted `std::vector<Keyframe>` with `std::upper_bound` lookup. Supports `Hold`, `Linear`, `CubicBezier` (4-iteration Newton-Raphson with clamped monotonic X tangents), and `MonotonicHermite` (Fritsch-Carlson). Segment interpolation binds strictly to outgoing keyframe `k0.interp` (zero midpoint jump).
  3. **Left-trim keyframe anchoring**: Trimming a clip's left edge by `delta` shifts clip-local effect ranges and keyframe timestamps by `-delta` so animations stay locked to source video frames.
  4. **Pro Audio Mastering**: Per-clip gain + drag-able fade-in/fade-out handles on `ProTimeline.tsx`, per-sample linearly ramped gain & equal-power (`cos`/`sin`) crossfades (eliminating zipper noise and `-3 dB` dip), full 32-bit float headroom through track summing, and a single post-mix lookahead limiter/`tanh` soft-clipper integrated with `AudioDuckingProcessor` VO Auto-Ducking.
- **Files to Create / Edit**:
  - *Create*: `src/effects/EffectDescriptor.hpp`, `src/effects/EffectStack.hpp`, `src/effects/EffectStack.cpp`, `src/effects/KeyframeCurve.hpp`, `src/effects/KeyframeCurve.cpp`, `src/media/AudioMasterBus.hpp`, `src/media/AudioMasterBus.cpp`, `tests/test_e3_effects_audio.cpp`.
  - *Edit*: `src/timeline/SequenceModel.hpp`, `src/timeline/TimelineOperations.cpp`, `src/media/WaveformExtractor.cpp` (or `AudioDuckingProcessor`), `src/bridge/V2SessionBridge.hpp`, `src/bridge/V2SessionBridge.cpp`, `ui-web/src/features/editor/EditorInspector.tsx`, `ui-web/src/features/timeline/ProTimeline.tsx`.
- **RPC Additions**:
  - `effects.listRegistry`, `effects.addToStrip`, `effects.removeFromStrip`, `effects.reorder`, `effects.setParam`, `effects.upsertKeyframe`, `effects.deleteKeyframe`, `timeline.setAudioFade { stripId, fadeInMs, fadeOutMs, gain }`.
- **Mandatory Exit Gates**:
  - `ctest -R test_e3_effects_audio` (curve continuity across mixed `Hold`/`Linear`/`CubicBezier`/`MonotonicHermite` segments, left-trim keyframe anchoring, per-sample ramp click-free derivative test, equal-power `w_out^2 + w_in^2 == 1.0`, post-mix limiter `|sample| <= 1.0f` under `+12 dB` multi-track sum + VO auto-ducking).
  - `Replaylark.exe --self-test-effects-e3` (serializes/deserializes `EffectStack` + keyframes through SQLite and validates rendered audio buffer peak bounds).

---

### Phase E4: On-Canvas Transform/Crop Gizmo & GLSL 3.30 Core Shader Suite
- **Scope & Algorithms**:
  1. **2x3 Affine `Transform2D` & On-Canvas Gizmo (`CanvasHud.tsx`)**:
     - Forward/inverse 2x3 affine matrix with 4 aspect-fit modes (`FIT`, `FILL`, `CROP`, `STRETCH`), normalized crop `[L, T, R, B]` with inverted-crop swap guard, explicit pivot `(pivotX, pivotY)`, and pass-through fast path when identity.
     - Interactive gizmo on `CanvasHud.tsx` (11.5 px hit radius): 4-corner scale with **opposite-corner re-pinning** across rotation+crop, 4 rotated edge-midpoint crop diamonds, top-stalk rotation handle, and interior drag. Automatically composes with 3D Pitch Homography & Turf Keying so tactical overlays track transformed footage accurately.
  2. **Premultiplied-Alpha Compositor**: Premultiply RGB at decode/mask/transform boundaries and blend layers via `glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA)` (zero dark edge halos).
  3. **GLSL 3.30 Core Shader Suite**:
     - **Single-pass Uber Color-Grade Shader**: combines Exposure (`exp2(u_exposure)`), Brightness, Contrast, Saturation, Gamma, and White Balance into 1 fragment pass.
     - **9-tap AMD-style CAS Sharpen Shader**: contrast-adaptive sharpening in 1 fragment pass.
     - **2-pass Separable Gaussian Blur**: horizontal + vertical ping-pong FBO passes using hardware bilinear tap pairing.
     - **Unified Transition Shader Suite**: single contract (`u_from`, `u_to`, `u_progress`, `u_params`) implementing Dissolve (crossfade + luma burn), Dip-to-Black, Feathered Wipe (4 directions), Slide, and Push, shared identically between live `FrameCompositor` and `OffscreenRenderer`.
- **Files to Create / Edit**:
  - *Create*: `src/render/Transform2D.hpp`, `src/render/Transform2D.cpp`, `shaders/color_grade_uber.frag`, `shaders/cas_sharpen.frag`, `shaders/gaussian_blur_sep.frag`, `shaders/transition_suite.frag`, `ui-web/src/features/editor/TransformGizmo.tsx`, `tests/test_e4_gizmo_shaders.cpp`.
  - *Edit*: `src/render/ShaderLibrary.hpp`, `src/render/ShaderLibrary.cpp`, `src/render/FrameCompositor.hpp`, `src/render/FrameCompositor.cpp`, `src/render/OffscreenRenderer.hpp`, `src/render/OffscreenRenderer.cpp`, `src/bridge/V2SessionBridge.cpp`, `ui-web/src/features/editor/CanvasHud.tsx`, `ui-web/src/features/editor/EditorInspector.tsx`.
- **RPC Additions**:
  - `transform.getCorners { stripId, timeMs }`, `transform.setParams { stripId, timeMs, patch, autoKeyframe }`, `transition.setType { overlapId, type, durationMs, params }`.
- **Mandatory Exit Gates**:
  - `ctest -R test_e4_gizmo_shaders` (forward/inverse affine round-trip `< 1e-4 px`, opposite-corner re-pin invariance under arbitrary rotation+crop, premultiplied-alpha Porter-Duff Over math, aspect-fit bounds).
  - `Replaylark.exe --self-test-shaders-e4` (compiles all GLSL 3.30 Core shaders on real GL 3.3 context, renders uber color-grade + CAS + separable blur + 5 transitions via `OffscreenRenderer`, verifies non-black deterministic checksums and 0 GL errors).

---

### Phase E5: Unified Background Job Queue & 0-VRAM 2-Pass Sideline Stabilization
- **Scope & Algorithms**:
  1. **Unified Priority `BackgroundJobManager` & Drawer UI**:
     - Consolidates Proxy generation, Waveform LOD extraction, Auto-Suggest moment scanning, 2-Pass Stabilization, and Export into one prioritized queue (`Interactive > Export > Analysis > Proxy`) backed by `replaylark::ThreadPool` (`max_background_workers = 1` at `THREAD_PRIORITY_BELOW_NORMAL`), `std::stop_token`, `std::condition_variable_any`, atomic `TaskState` + progress, and clean shutdown (`request_stop()` + join before DB close).
  2. **MIT 2-Pass Sideline Football Stabilization (Zero GPL `libvidstab`, 0-VRAM Playback)**:
     - **Pass 1 (Background CPU, `< 0.5 MB` RAM)**: Decode luma (`Y`) directly from LGPL FFmpeg, downscale (`cv::INTER_AREA`) to `640x360`, extend `CameraMotionTracker` with `4x3` grid-seeded Shi-Tomasi corners + turf/foreground player exclusion mask + forward-backward `cv::calcOpticalFlowPyrLK` (`||p - p_fb|| <= 1.0 px`) + 4-DOF similarity RANSAC (`cv::estimateAffinePartial2D`). Persist 32-byte/frame deltas (`frame_index, pts_ms, dx, dy, da, log_ds, inliers, confidence`) into SQLite (`clip_stabilization_motion`).
     - **Pass 2 (`< 5 ms` CPU Smoother + Live GLSL 3.30 Warp)**: Integrate cumulative `(X, Y, A, S)`, smooth via Gaussian low-pass, Constant-Velocity Football Pan (Savitzky-Golay), or Tripod Lock mode; compute exact 4-corner border-free dynamic zoom `z_req(t)` with smooth adaptive rate limiting and `max_zoom_cap` (default `1.12x`) correction backoff so black edges never appear without over-zooming.
     - **Zero-VRAM Playback & Consistent Export**: Bind a single `uniform mat3 u_stab_uv_matrix` (36 bytes, 0 extra FBOs/textures) in `FrameCompositor`'s video pass; apply the identical transform in `OffscreenRenderer` (GPU or CPU `cv::warpAffine` fallback) with original audio intact.
- **Files to Create / Edit**:
  - *Create*: `src/core/BackgroundJobManager.hpp`, `src/core/BackgroundJobManager.cpp`, `src/vision/VideoStabilizer.hpp`, `src/vision/VideoStabilizer.cpp`, `ui-web/src/features/jobs/BackgroundJobsDrawer.tsx`, `tests/test_e5_bgtasks_vidstab.cpp`.
  - *Edit*: `src/vision/CameraMotionTracker.hpp`, `src/vision/CameraMotionTracker.cpp`, `src/data/ProjectDatabase.hpp`, `src/data/ProjectDatabase.cpp` (add `clip_stabilization_motion` table), `src/render/FrameCompositor.hpp`, `src/render/FrameCompositor.cpp`, `src/render/OffscreenRenderer.cpp`, `src/bridge/V2SessionBridge.hpp`, `src/bridge/V2SessionBridge.cpp`, `ui-web/src/features/editor/EditorInspector.tsx`.
- **RPC Additions**:
  - `jobs.list`, `jobs.pause { jobId }`, `jobs.resume { jobId }`, `jobs.cancel { jobId }`, `jobs.dismiss { jobId }`.
  - `stabilize.analyze { stripId, preset }`, `stabilize.setParams { stripId, mode, smoothingFrames, maxZoomPct, zoomSpeed, enabled }`, `stabilize.clear { stripId }`.
  - Event push: `telemetry.jobs` (throttled 10 Hz progress/state updates).
- **Mandatory Exit Gates**:
  - `ctest -R test_e5_bgtasks_vidstab` (priority ordering, clean `stop_token` cancellation never marking `DONE`, synthetic shaky sideline video + moving player blobs -> RMS jitter reduction `>= 75%`, 4-corner border test proving zero out-of-bounds pixels under `max_zoom_cap = 1.12x`).
  - `Replaylark.exe --self-test-vidstab-e5` (end-to-end Pass 1 analysis -> SQLite persist -> `< 5 ms` Pass 2 re-smooth -> GLSL `u_stab_uv_matrix` render + CPU fallback parity check, verifying zero `libvidstab` symbols linked).

---

## 5. Prioritized Impact Scorecard (`E1` - `E5`)

| Rank | Phase | User-Felt Editing Leap (1-10) | Engineering Effort | Risk Level | Rationale & Recommended Execution Order |
| :---: | :--- | :---: | :---: | :---: | :--- |
| **1** | **Phase E1: Pro Playback Engine** | **10 / 10** | Medium | Medium | Eliminates A/V drift, UI-thread seek stalls, and multi-clip RAM spikes immediately; foundational prerequisite for every timeline and effect interaction. |
| **2** | **Phase E2: Pro Timeline Edit Algebra** | **9.5 / 10** | Medium-High | Low-Medium | Transforms `ProTimeline.tsx` from a basic strip bar into a true NLE (magnetic snapping with hysteresis, Razor `C`, Ripple/Rolling/Slip/Slide, auto-crossfade, Track Mute/Solo/Lock, crisp LOD waveforms, bug-free Undo/Redo). |
| **3** | **Phase E5: Unified Job Queue & 2-Pass Sideline Stabilization** | **9.0 / 10** | Medium | Low-Medium | High-impact football-specific differentiator: rescues handheld sideline footage with instant non-destructive slider preview and 0-VRAM playback while unifying all background tasks into one clean drawer. |
| **4** | **Phase E4: Transform/Crop Gizmo & GLSL 3.30 Shader Suite** | **8.5 / 10** | Medium-High | Medium | Brings tactile on-canvas framing/crop/rotation, broadcast color grading, CAS sharpen, Gaussian blur, and 5 polished transitions at 60 fps on 2015 Intel HD GPUs. |
| **5** | **Phase E3: Filter Stack, Keyframe Curves & Audio Mastering** | **8.0 / 10** | Medium | Low | Unifies all clip effects and audio mastering (click-free ramps, equal-power crossfades, post-mix limiter, Bezier/Hermite curves) cleanly beneath E4's shaders and E2's timeline edits. *Note: E3's `EffectStack`/`KeyframeCurve` core can be built right before E4 so E4's shaders plug directly into the declarative registry.* |
