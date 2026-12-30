# Clean-Room Research R1: MediaCore Playback, Multi-Track Scheduling, and A/V Pipeline

> Scope: Read-only clean-room analysis of MediaEditor Community (MEC v0.9.9 root + `MediaCore/` monorepo checkout at commit `4c4386837d596368e483d6c2a2f09cd37788af7f`). All findings below are extracted directly from `.cpp` implementations and `CMakeLists.txt` / `LICENSE` files. No source code is copied; all mechanisms are documented as architectural specifications for independent MIT re-implementation in Replaylark.

---

## 1. License & External Libraries Audit + Strict Clean-Room Rules

### 1.1 Exact License Terms Across Root & `MediaCore/`
- **Root (`LICENSE`, `README.md`)**: GNU Lesser General Public License v3.0 (LGPL-3.0, 29 June 2007).
- **`MediaCore/` (`MediaCore/LICENSE`, `MediaCore/README.md`, `MediaCore/src/*.cpp`)**: LGPL-3.0 ("GNU Lesser General Public License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version"), copyright `2023-2024 CodeWin`.
- **External Dependencies (`CMakeLists.txt` & `MediaCore/CMakeLists.txt`)**:
  - **FFmpeg** (via `pkg-config`): `libavcodec`, `libavformat`, `libavutil`, `libswresample`, `libavfilter`, `libswscale`, `libavdevice`.
  - **SDL2** (`sdl2`): audio device output (`AudioRender_Impl_Sdl2.cpp`) and window/backend support.
  - **libass** + **fontconfig** (`MediaCore/CMakeLists.txt`): subtitle rendering and font discovery.
  - **Vulkan SDK** (optional `IMGUI_VULKAN_SHADER`): GPU color conversion (`ColorConvert_vulkan`), resize (`Resize_vulkan`), affine warp (`warpAffine_vulkan`), alpha blending (`AlphaBlending_vulkan`), and shader plugins.
  - **Internal modules**: `imgui` (fork with `ImMat` / `VkMat` / `ImMaskCreator` / `BaseUtils`), `blueprintsdk`, `MediaCore`.

### 1.2 Strict Clean-Room Rules for Replaylark (MIT + LGPL FFmpeg)
1. **Zero code or header reuse**: Do not copy, translate line-for-line, or link against MEC or `MediaCore` (LGPL-3.0 is incompatible with distributing a pure-MIT monolithic binary without LGPL-3.0 relinking/notice obligations).
2. **Ideas and algorithms only**: Only high-level state machines, queueing topologies, threshold strategies, and FFmpeg API patterns may inform Replaylark's independent design.
3. **FFmpeg LGPL-2.1+ compliance**:
   - Build FFmpeg **without** `--enable-gpl` and **without** `--enable-version3` (avoiding GPL-only filters/codecs such as `x264`/`x265` and LGPLv3 components).
   - Link FFmpeg **dynamically** (`.dll` / `.so` / `.dylib`) so end users can replace FFmpeg shared libraries, and include the FFmpeg LGPL notice and build configuration in distributed builds.
4. **Avoid LGPLv3/GPL traps**: Replace `libass`/`fontconfig` only with MIT/BSD-compatible libraries (or dynamically linked LGPL-2.1+ if ever needed), and keep Replaylark's own media engine 100% original MIT code.

---

## 2. Master Clock & A/V Sync Algorithm

### 2.1 Single-Asset Player (`MediaPlayer.h` / `MediaPlayer.cpp`)
- **Master clock selection (`MediaPlayer::GetCurrentPos()`)**:
  1. If `m_bIsSeeking == true`: returns frozen `m_playStartPos`.
  2. Else if `m_bIsAudioReady == true`:
     - Playing: returns `m_pcmStream->m_audPos` (audio-master clock, in seconds).
     - Paused: returns `m_playStartPos`.
  3. Else (video-only): wall-clock fallback via `std::chrono::steady_clock`:
     - `elapsed = duration_cast<duration<double>>(Clock::now() - m_playStartTp).count()`
     - Playing: `m_playStartPos + elapsed`; Paused: `m_playStartPos`.
- **Audio clock update (`SimplePcmStream::Read()`)**:
  - Driven directly from the SDL2 audio callback (`AudioRender_Impl_Sdl2::ReadPcm()`), which calls `m_audrdr->ReadAudioSamples(buff, readSize, pos, eof, true)` (blocking read).
  - Updates `m_audPos = (double)pos / 1000.0` (millisecond timestamp returned by `MediaReader`, **without** subtracting SDL2 hardware queue latency, even though `AudioRender_Impl_Sdl2::GetBufferedDataSize()` exists).
- **Video pull-sync (no explicit drift PID / sleep loop)**:
  - The UI render loop polls `MediaPlayer::GetFrame(GetCurrentPos(), false)`.
  - `VideoReader_Impl::ReadVideoFrameByPts(pts, eof, wait)` searches `m_vfrmQ` (sorted ascending by PTS) for the first frame with `vf->Pts() > pts`:
    - If found and not `begin()`: returns `*(--iter)` (the latest frame with `Pts() <= pts`).
    - If `iter == begin()` and `isStartFrame`: returns `*iter` (holds first frame).
    - If `iter == end()` and `!m_vfrmQ.empty()`: returns `m_vfrmQ.back()` if `pts in [back->pts, back->pts + back->dur)` or `back->isEofFrame`.
  - **Drop/hold behavior**:
    - **Hold**: If `pos == m_prevReadResult.first`, returns cached `m_prevReadResult.second` immediately without touching the queue.
    - **Drop**: If audio advances faster than video, `UpdateReadPts(pts)` advances `m_cacheRange.first`, and `ConvertMatThreadProc()` evicts any queued frames with `pts + dur < m_cacheRange.first` (when the next frame is also `<= m_cacheRange.first`).

### 2.2 Multi-Track Video Sync & Drop/Hold (`MultiTrackVideoReader.cpp`)
- Timeline position is quantized to integer frame indices:
  - `MillsecToFrameIndex(mts, mode)`: `floor` (mode 0), `round` (mode 1, used in `ConsecutiveSeek`), `ceil` (mode 2).
  - `FrameIndexToMillsec(idx)`: `round(idx * frameRate.den * 1000.0 / frameRate.num)`.
- **Playback vs precise frame selection (`FindCandidateAndRemoveDeprecatedTasks`)**:
  - When `precise == false` (realtime playback): scans `m_mixFrameTasks` for the **latest** task with `outputReady == true` and `frameIndex <= targetIndex` (forward) or `>= targetIndex` (reverse), then **discards** all earlier tasks in `m_mixFrameTasks` (`rft->SetDiscarded()`).
  - When `precise == true` (stepping/export): requires exact `mft->frameIndex == targetIndex` and, if `!nonblocking`, polls every `5 ms` until `outputReady`.
  - **Atomic drop/start arbitration (`MixFrameTask::state`)**: uses `atomic_uint8_t` with `DROP_BIT = 0x1` and `START_BIT = 0x2` via `compare_exchange_strong`. If a newer `ReadFrameTask` arrives on a track while the tail task is unstarted and droppable (`!pTailTask->IsStarted() && pTailTask->CanDrop()`), the tail task is atomically marked dropped and popped.
  - **Timestamp sanity check**: logs a warning if `abs(timestamp - vmat.time_stamp) > 0.001` seconds during track compositing.

### 2.3 Audio Sample Clock & Drift Compensation (`AudioRender_Impl_Sdl2.cpp`, `MultiTrackAudioReader.cpp`, `AudioClip.cpp`)
- **SDL2 audio device buffer sizing (`AudioRender_Impl_Sdl2::OpenDevice`)**:
  - Constants: `SDL_AUDIO_MIN_BUFFER_SIZE = 512`, `SDL_AUDIO_MAX_CALLBACKS_PER_SEC = 30`.
  - Formula: `desiredAudSpec.samples = MAX(512, 2 << log2_c(sampleRate / 30))`.
    - At `44100 Hz` or `48000 Hz`: `floor(log2(1470)) = 10` -> `2 << 10 = 2048` samples (~46.4 ms at 44.1 kHz, ~42.7 ms at 48 kHz).
  - On callback underrun (`readSize < buffSize`), tail bytes are zero-filled (`memset(buf + readSize, 0, buffSize - readSize)`).
- **Multi-track master audio sample clock (`MultiTrackAudioReader.cpp`)**:
  - Tracks exact sample counter `m_readSamples`, incremented/decremented by `amats[0].frame.w` (`m_outSamplesPerFrame`, default `1024`) on every `ReadAudioSamplesEx()`.
  - `ReadPos()` returns `round(max(0, m_readSamples) * 1000.0 / m_outSampleRate)`.
- **Per-clip drift compensation (`AudioClip.cpp`)**:
  - Constant: `MAX_ALLOWED_MISMATCH_SAMPLES = 200` (~4.5 ms at 44.1 kHz).
  - Compares `expectedReadPos = (m_readSamples / sampleRate) * 1000 + m_startOffset` against `sourceReadPos = m_hReader->GetReadPos()`.
  - `diffSamples = abs(sourceReadPos - expectedReadPos) * sampleRate / 1000`.
  - If `diffSamples > 200`:
    - **Behind target (`skip == true`)**: reads and discards `diffSamples` from `m_hReader` (warns if `skipSamples > sampleRate`).
    - **Ahead of target (`skip == false`)**: synthesizes `silenceSamples = min(diffSamples, readSamples)` zero samples, reads the remaining `readSamples - silenceSamples` from `m_hReader`, and splices them via `MatUtils::CopyAudioMatSamples()`.

---

## 3. Multi-Track Clip Scheduling & Decoder Pooling

### 3.1 Bounded Memory & Decoder Lifecycle Across 50+ Clips (`VideoClip.cpp`, `VideoTrack.cpp`, `VideoReader.cpp`)
- **Active window around playhead**: `VideoClip_VideoImpl` defines `m_wakeupRange = 1000` ms (`+-1.0 s` margin around each clip's `[start, end]`).
- **Construction-time lazy start**:
  - `bool suspend = readpos < -m_wakeupRange || readpos > Duration() + m_wakeupRange;`
  - `m_hReader->Start(suspend);` - clips far from the playhead start suspended without spawning demux/decode/convert threads or opening a decoder context.
- **Continuous playhead notification (`VideoTrack_Impl::ReadFrameProc` -> `VideoClip_VideoImpl::NotifyReadPos`)**:
  - Whenever a `ReadFrameTask` initializes at `readPos`, the track notifies every clip in `m_clips`:
    - **Evict / Suspend**: If `clipPos < -1000 || clipPos > Duration() + 1000` and reader is active -> calls `m_hReader->Suspend()` -> `ReleaseVideoResource()`:
      1. Sets `m_quitThread = true` and joins all 3 threads (`Demux`, `Decode`, `ConvertMat`).
      2. Flushes `m_vpktQ` and `m_vfrmQ`.
      3. Frees `AVCodecContext` (`avcodec_free_context`).
      4. Decrements `HwaccelManager` active decoder count for that `AVHWDeviceType`.
      5. Closes `AVFormatContext` (`avformat_close_input`), keeping only the lightweight shared `MediaParser::Holder` metadata + seek-point table.
    - **Pre-warm / Wakeup**: If `clipPos in [-1000, Duration() + 1000]` and reader is suspended:
      1. Clamps target to `[0, Duration()] + m_startOffset`, calls `m_hReader->SeekTo(seekPos)`.
      2. Calls `m_hReader->Wakeup()`, which re-opens `AVFormatContext` from `m_hParser`, sets `m_seekPosUpdated = true`, and spawns all 3 reader threads.
- **Resolution downscaling at decode/convert boundary (`VideoClip_VideoImpl`)**:
  - Unless `IsVideoSrcKeepOriginalSize()` is set, each clip configures its `VideoReader` output size to aspect-fit the timeline `outWidth x outHeight` (rounded up to even dimensions `+= dim & 0x1`), choosing `IM_INTERPOLATE_AREA` when downscaling and `IM_INTERPOLATE_BICUBIC` when upscaling.
- **Known limitation in MEC to improve in Replaylark**:
  - `AudioClip_AudioImpl` does **not** implement `NotifyReadPos()` / `Suspend()` / `Wakeup()`, and `MediaReader_Impl::Start(bool suspend)` explicitly ignores `suspend` for audio readers (`if (!suspend || !m_isVideoReader) StartAllThreads()`). On a 50+ clip timeline, MEC keeps all audio `AVFormatContext` + decoder threads open. Replaylark should apply the same `+-wakeupRange` suspend/wakeup pooling to audio clips as well.

### 3.2 Track Topology & Double-Buffered Editing (`VideoTrack.cpp`)
- `VideoTrack_Impl` maintains two clip/overlap lists:
  - `m_clips2` / `m_overlaps2` mutated on UI/edit calls under `m_clipChangeLock`, setting `m_clipChanged = true`.
  - `m_clips` / `m_overlaps` atomically swapped in by the track's `ReadFrameProc` thread (`UpdateClipState()`), sorting clips by `Start()` and flagging `m_needUpdateReadIter`.
- **Overlap invariant (`CheckClipRangeValid`)**: strictly enforces at most 2 overlapping clips at any timestamp on a single track (preventing 3-way overlaps).
- **2-Stage Multi-Track Compositing (`MultiTrackVideoReader.cpp`)**:
  - `MtvMixing` (`MixingThreadProc`): waits until `IsSourceFrameReady()` across all tracks for a `MixFrameTask`, then triggers `StartProcessing()` so each track thread runs clip filters + transforms + transitions in parallel.
  - `MtvMixing2` (`MixingThreadProc2`): waits until `IsOutputFrameReady()` across all tracks, then blends visible tracks bottom-to-top (`readFrameTaskTable.rbegin()` to `rend()`) via `VideoBlender`, followed by `BlendSubtitle()` on read.

### 3.3 Hardware Acceleration Manager (`HwaccelManager.cpp`)
- **Parallel startup probe (`Init()`)**: iterates all `av_hwdevice_iterate_types()`, spawns one probe thread per type calling `av_hwdevice_ctx_create()`, polls completion every `10 ms`, and records usability.
- **Static priority tiers (`basePriority`)**:
  - `0`: `CUDA`, `VAAPI`, `D3D11VA`, `VIDEOTOOLBOX`
  - `1`: `QSV`, `VULKAN`
  - `2`: `MEDIACODEC`
  - `3`: `VDPAU`, `DXVA2`
  - `9`: `DRM`, `OPENCL`
  - `16`: default/other
- **Dynamic load-balancing**:
  - `dynamicPriority = basePriority * 10000 + decoderCount`.
  - `IncreaseDecoderInstanceCount()` / `DecreaseDecoderInstanceCount()` update `decoderCount` and re-sort `m_devices` ascending, distributing concurrent decoders across equal-tier HW backends (e.g., CUDA + VAAPI on hybrid systems).
- **Codec quirk filter (`GetHwaccelTypesForCodec`)**: strips `vaapi` for `mjpeg` video decoding due to reversed UV planes.

---

## 4. Seeking & Scrubbing State Machine

### 4.1 Keyframe Seek vs Sequential Decode Elision (`VideoReader.cpp`)
- On `Open()`, `VideoReader` enables `MediaParser::VIDEO_SEEK_POINTS` to build an ascending keyframe PTS table (`m_aSeekPoints`).
- When `SeekTo(pos, bSeekingMode)` fires:
  1. Sets `m_seekPts = CvtMtsToPts(pos)`, `m_inSeeking = true`, `m_seekPosUpdated = true`, and updates `m_readPts` + `m_cacheRange`.
  2. In `DemuxThreadProc()`, **seek elision check**:
     - Finds the largest keyframe `i64SeekPointPts <= seekPts` in `m_aSeekPoints`.
     - Compares against `i64PktPtsTail` (last demuxed packet PTS in `ptsList`) and `i64VfrmPtsHead` (oldest decoded frame PTS in `m_vfrmQ`).
     - If `i64SeekPointPts <= i64PktPtsTail && seekPts >= i64VfrmPtsHead`: **discards the seek** (`seekOpTriggered = false; m_inSeeking = false`), avoiding decoder flush and serving the target via sequential decode or existing frame cache.
  3. Otherwise (real seek):
     - Clears `m_vpktQ` and `ptsList`, sets `needSeek = needFlushVfrmQ = true`.
     - Calls `avformat_seek_file(m_avfmtCtx, m_vidStmIdx, INT64_MIN, seekPts, seekPts, 0)`.
     - Tags the first packet after seek with `isAfterSeek = true, needFlushVfrmQ = true`; `DecodeThreadProc` flushes `avcodec_flush_buffers()` and clears `m_vfrmQ` only upon receiving that tagged packet, then clears `m_inSeeking = false`.
  4. **Overshoot recovery**: if the first packets after seek have `minPtsAfterSeek > seekPts && minPtsAfterSeek > m_readPts` (and `seekPts > m_vidStartPts`), backs off `seekPts = min(m_readPts, seekPts - m_vidfrmIntvPts * 4)` (clamped to `m_vidStartPts`) and re-triggers seek.
  5. **Dynamic seek-point discovery**: once `ptsList.size() >= 16`, inserts `minPtsAfterSeek` into `m_aSeekPoints` if not already present.

### 4.2 Interactive Scrubbing State Machine
- **Single-reader scrubbing (`VideoReader.cpp`, `MediaPlayer.cpp`)**:
  - `SeekTo(pos, true)` sets `m_bSeekingMode = true`.
  - `ConvertMatThreadProc()` skips frame eviction while `m_bSeekingMode == true`.
  - `DecodeThreadProc()` updates `m_hSeekingFlash` whenever `m_vfrmQ.empty()` or `abs(hVfrm->Pos() - m_hSeekingFlash->Pos()) >= m_seekingFlashCacheRefreshThresh` (`1000 ms`).
  - `MediaPlayer::GetFrame()` falls back to `m_vidrdr->GetSeekingFlash()` when `ReadVideoFrame()` returns null during scrubbing, preventing black flicker.
  - `MediaPlayer::Seek(pos, true)` pauses audio during drag; `Seek(pos, false)` seeks audio, flushes SDL2 queue, resets `m_pcmStream->m_audPos = pos`, and resumes if playing.
- **Multi-track video scrubbing (`MultiTrackVideoReader.cpp`)**:
  - `ConsecutiveSeek(pos)`: switches `m_inSeeking = true`, enqueues into separate `m_seekingTasks` list (clearing `m_mixFrameTasks`), sets `bypassBgNode = true` (passes `extraArgs["bypass_bg_node"] = "true"` to skip heavy background/AI filter nodes), and allows tail-dropping of unstarted tasks.
  - `FindSeekingFlashAndRemoveDeprecatedTasks(targetIndex)` returns the ready seeking task closest in `abs(frameIndex - targetIndex)` (falling back to cached `m_seekingFlash`).
  - `StopConsecutiveSeek()`: sets `m_inSeeking = false`, extracts the matching seeking task for `m_readFrameIdx` and reuses it directly as the first `MixFrameTask` if `reuseTask->TriggerStart()` succeeds, then enqueues lookahead tasks `1 .. m_szCacheFrameNum - 1`.
- **Multi-track audio scrubbing ("probe mode", `MultiTrackAudioReader.cpp`)**:
  - `SeekTo(pos, probeMode = true)` with `m_probeDuration = 200` ms.
  - Ignores scrub deltas `<= 200` ms (`fabs(m_prevSeekPos - pos) <= m_probeDuration`).
  - 4-state machine (`m_probeStage`): `0` (playing 200 ms snippet) -> `-1` (mute via `m_aeFilter->SetMuted(true)`) -> `1` (seek tracks, unmute, reset `m_probeSampleDur = 0`, return to `0`) or `-2` (idle/silent until next scrub move).

### 4.3 Lookahead Prefetch Queue Depths & Thread Synchronization
- **Queue depths & cache windows**:
  - `VideoReader`:
    - Demux packet queue: `m_vpktQMaxSize = 8`, `m_minGreaterPtsCountThanReadPos = 2` (forces demux ahead of `m_readPts` even if packet queue is at limit, handling B-frame reordering).
    - Forward frame cache window: `m_forwardCacheFrameCount = {1, 3}` (1 frame behind, 3 frames ahead).
    - Backward frame cache window: `m_backwardCacheFrameCount = {8, 1}` (8 frames behind, 1 frame ahead; backward demux walks GOP-by-GOP via `backwardReadLimitPts = minPtsAfterSeek - 1` and steps back `4 * m_vidfrmIntvPts` on stall).
    - Pending HW surfaces cap: `m_maxPendingHwfrmCnt = 2` (active only when `DONOT_CACHE_HWAVFRAME == 0`; in current `FFUtils.h`, `DONOT_CACHE_HWAVFRAME = 1` transfers HW frames immediately in `DecodeThreadProc`).
  - `MultiTrackVideoReader`: `m_szCacheFrameNum = 1` default (configurable via `SetCacheFrameNum()`); `VideoTrack` sets `m_iPreReadMaxNum = max(szCacheNum, 4)`.
  - `MultiTrackAudioReader`: `m_outputMatsMaxCount = 4` mixed frames (default `4 x 1024 = 4096` samples, ~93 ms at 44.1 kHz).
- **Thread synchronization primitives**:
  - **No `std::condition_variable`** anywhere in `MediaCore`: uses `std::mutex`, `std::recursive_mutex`, `ConditionalMutex` (toggleable `recursive_mutex` guarding HW decoder context operations when HW frames are cached), and `std::atomic` flags/counters (`m_pendingHwfrmCnt`, `frmPtrInUse`, `MixFrameTask::state`, `m_inSeeking`).
  - **Polling intervals**:
    - Worker threads sleep `THREAD_IDLE_TIME = 20` ms (`MediaCore.h`) when `idleLoop == true`.
    - Blocking reads poll every `2 ms` (`VideoReader::ReadVideoFrameByPts`, with a `3000 ms` hung-up warning) or `5 ms` (`ReadNextVideoFrame`, `MultiTrackVideoReader`, `MultiTrackAudioReader`).
  - **Replaylark takeaway**: Replace 20 ms polling loops with `std::condition_variable` wakeups to eliminate up to 20 ms wake latency per pipeline stage (3 stages x 20 ms = up to 60 ms avoidable seek latency).

---

## 5. Color Space / Pixel Format, GPU Texture Reuse, Audio Mixing, and Extractors

### 5.1 Color Space & Pixel Format Pipeline (`FFUtils.cpp`, `VideoReader.cpp`)
- **Color space & range classification (`ConvertAVFrameToImMat`, `MapAVFrameToImMat`)**:
  - `AVCOL_SPC_BT470BG` or `AVCOL_SPC_SMPTE170M` -> `IM_CS_BT601`
  - `AVCOL_SPC_BT709` -> `IM_CS_BT709`
  - `AVCOL_SPC_BT2020_NCL` or `AVCOL_SPC_BT2020_CL` -> `IM_CS_BT2020`
  - `AVCOL_SPC_RGB` (or `AVCOL_SPC_UNSPECIFIED` with `AV_PIX_FMT_FLAG_RGB`) -> `IM_CS_SRGB`
  - Fallback for unspecified non-RGB -> `IM_CS_BT709`
  - `AVCOL_RANGE_MPEG` -> `IM_CR_NARROW_RANGE`; `AVCOL_RANGE_JPEG` -> `IM_CR_FULL_RANGE`; unspecified -> full for RGB, narrow for YUV.
- **HW frame transfer (`FFUtils.cpp`, `FFUtils.h`)**:
  - `DONOT_CACHE_HWAVFRAME = 1` and `HWFRAME_MAPPING = 0`: HW frames are immediately downloaded to CPU via `av_hwframe_transfer_data()` + `av_frame_copy_props()` in `DecodeThreadProc` so GPU decoder DPB surfaces are never starved.
- **Display rotation (`VideoReader.cpp`, `Overview.cpp`)**:
  - Non-zero `displayRotation` initializes an `FFFilterGraph` with `transpose=cclock` (90 deg), `transpose=clock` (270 deg), or `hflip,vflip` (180 deg) before color conversion.
- **YUV -> RGB conversion (`AVFrameToImMatConverter::ConvertImage`)**:
  - **Vulkan path** (`IMGUI_VULKAN_SHADER` enabled; `YUV_CONVERT_PLANAR = 0`): copies planes into a CPU `ImMat` via `ConvertAVFrameToImMat()`, then invokes `ColorConvert_vulkan::ConvertColorFormat(inMat, rgbMat, m_resizeInterp)` producing `IM_CF_ABGR` in `VkMat` (`IM_DT_INT8` / `IM_DT_INT16` / `IM_DT_FLOAT16` / `IM_DT_FLOAT32`).
  - **CPU fallback (`libswscale`)**: creates `SwsContext` on format/size/colorspace change and explicitly sets `sws_setColorspaceDetails(..., sws_getCoefficients(avfrm->colorspace), ...)` so BT.601/BT.709/BT.2020 matrices are honored.

### 5.2 GPU Texture Pooling & Cross-Thread Upload (`TextureManager.cpp`)
- Three container strategies under `TextureManager_Impl`:
  1. `SingleTextureContainer`: 1:1 `ImTextureID`, auto-released on UI thread when `m_hTx.use_count() == 1`.
  2. `TexturePoolContainer`: bounded by `[minPoolSize, maxPoolSize]`. When `use_count() == 1`, textures above `minPoolSize` are destroyed (`ImDestroyTexture`), while textures within `minPoolSize` are marked `Discard()` and recycled via `Reuse()` on the next `GetFreeTexture()`.
  3. `GridTexturePoolContainer`: 2D texture atlas packing `gridSize.x * gridSize.y` sub-textures into a single `ImTextureID`, uploading tiles via `ImCopyToTexture(..., roiRect.leftTop.x, roiRect.leftTop.y, true)`.
     - *Bugs noted in MEC to avoid*: `gridY = gridIndex / m_gridSize.y` (should divide by `m_gridSize.x`) and capacity check `m_gridTxPool.size() >= m_maxTxCnt` (compares atlas count against total tile count instead of `m_maxPoolSize`).
- **Thread-safe deferred GPU upload**:
  - `RenderMatToTexture()` checks `this_thread::get_id() != m_owner->m_uiThreadId`. If called from a worker thread, it stores `m_renderMat` and invalidates `m_valid`; the actual `DoRender()` (`ImGenerateOrUpdateTexture` / `ImCopyToTexture`) executes on the UI thread inside `UpdateTextureState()`.
  - Aspect-ratio-preserving resize uses `warpAffine_vulkan` with a cached `3x2` affine matrix (`CalcWarpAffineMatrix`); non-aspect-preserving resize uses `Resize_vulkan` (`IM_INTERPOLATE_AREA` when downscaling, `IM_INTERPOLATE_BICUBIC` when upscaling).

### 5.3 Audio Resampling, Mixing, Gain/Fading & Clipping Protection
- **Per-clip resampling & reverse audio (`MediaReader.cpp`)**:
  - `SwrContext` (`swr_alloc_set_opts2` + `swr_convert`) converts decoded frames to target sample rate/channels/format with `swr_next_pts` timestamp continuity.
  - For every resampled `fwdfrm`, `GenerateBackwardAudioFrame()` pre-computes a sample-reversed `bwdfrm` (specialized loops for 1/2/4/8-byte sample sizes, both planar and interleaved) with `bwdfrm->pts = fwdfrm->pts + fwdfrm->nb_samples`.
- **Multi-track mixing (`MultiTrackAudioReader.cpp`)**:
  - Tracks output planar float (`AV_SAMPLE_FMT_FLTP`) into an FFmpeg `AVFilterGraph`: `N` `abuffer` inputs -> `amix=inputs=N:normalize=0,aformat=<outFmt>` (for libavfilter > 7.105; `:sum=1` on older builds) -> `abuffersink`.
  - Disabling `amix` auto-normalization (`normalize=0`) prevents volume drops when tracks are added/removed.
- **Master/track effects & clipping protection (`AudioEffectFilter_FFImpl.cpp`, `AudioEffectFilter.h`)**:
  - Fixed filter chain order in `AVFilterGraph`:
    1. `alimiter` (default `limit=1.0`, `attack=5 ms`, `release=50 ms`) - soft/hard peak limiting for clipping protection.
    2. `agate` (noise gate).
    3. 10-band `equalizer@i` (`f`, `w`, `g`).
    4. `acompressor` (dynamic range compressor).
    5. `volume=volume=<v>:precision=float:eval=frame`.
    6. Separate `pan` filter graph (created only when `pan.x != 0.5 || pan.y != 0.5`, using linear channel gains `(1 - x) / 0.5` and `x / 0.5`).
  - Live parameter changes are pushed via `avfilter_graph_send_command()` without recreating the graph.
  - **Gap to improve in Replaylark**: Mute/unmute and volume updates send instantaneous step commands (`0.0` or `volume`) with **no per-sample gain ramp**, and `alimiter` runs *before* `volume` in the chain (meaning post-limiter volume > 1.0 can still clip). Replaylark should place its limiter **last** (post-gain/post-mix) and apply a short 5-15 ms linear/cosine gain ramp on mute/volume/scrub transitions to prevent clicks.

### 5.4 Overview/Waveform & Snapshot Extractors (`Overview.cpp`, `Snapshot.cpp`)
- **Waveform & video overview (`Overview.cpp`)**:
  - Runs a dedicated 3-thread audio pipeline (`DemuxAudioThreadProc` -> `AudioDecodeThreadProc` -> `GenWaveformThreadProc`) with its own `AVFormatContext`.
  - Aggregates PCM into 1 (mono) or 2 (stereo) float peak arrays:
    - `aggregateSamples = max(m_minAggregateSamples, sampleRate * vidFrameInterval / m_singleFramePixels)` (default ~`9.6` samples/bucket for 48 kHz, 25 fps, 200 px/frame).
    - Per bucket, stores signed max-abs sample: `abs(chMaxWf) > abs(chMinWf) ? chMaxWf : chMinWf`, plus global `minSample` / `maxSample` and progressive `validSampleCount`.
  - `ReleaseResourceProc()` polls every `100 ms` and automatically frees all demux/decode/swr/hwaccel resources once both video overview snapshots and waveform generation finish.
- **Timeline thumbnail strip (`Snapshot.cpp`)**:
  - Supports multiple `Viewer` windows over one `Generator`, driven by `MediaParser::VIDEO_SEEK_POINTS` GOP decode tasks.
  - Cache budget: `m_maxCacheSize = ceil((floor(m_wndFrmCnt) + 2) * m_cacheFactor)`, with `m_prevWndCacheSize = (m_maxCacheSize - (floor(m_wndFrmCnt) + 2)) / 2` cached before the visible window.
  - Progressive placeholder fallback: `GetSnapshots()` fills not-yet-decoded slots with the nearest timestamp match from `Overview::GetSnapshots()` (or the previous valid frame if no overview is attached) so timeline thumbnails never flash blank while zooming or scrolling.
