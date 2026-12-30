# Clean-Room Research R2: Timeline Algebra, Edit State Machines, Snapping, Zoom/LOD & Serialization

> Scope: Read-only clean-room analysis of `MediaTimeline.h`, `MediaTimeline.cpp`, `MecProject.h/.cpp`, and `MediaCore/src/VideoClip.cpp` (`VideoOverlap`). All algorithms, constants, invariants, and flaws below are extracted directly from the C++ implementation. No source code is copied; this serves as an architectural specification for Replaylark's independent MIT re-implementation (C++20 engine + React/Canvas2D timeline UI).

---

## 1. Core Data Model & Invariants

### 1.1 Entities & Ownership (`MediaTimeline.h`)
- **ID Generation (`IDGenerator`)**: Monotonic `int64_t` counter seeded from `get_current_time_usec()` and persisted as `IDGenerateState` in project JSON so IDs remain unique across sessions and undo/redo.
- **Bitmask Media Types**:
  - `MEDIA_VIDEO = 0x0100` (`+1` image, `+2` image sequence), `MEDIA_AUDIO = 0x0200` (`+1` MIDI), `MEDIA_TEXT = 0x0400` (`+1` subtitle), `MEDIA_EVENT = 0x0800`, `MEDIA_DUMMY = 0x80000000` (offline/missing media placeholder).
  - Track compatibility test: `IS_SAME_TYPE(t1, t2) = ((t1) & (t2) & 0xFFFFFF00)`.
- **Clip Coordinate Model (`Clip`)**:
  - Timeline coordinates (ms, integer frame-quantized): `mStart`, `mEnd`, `Length() = mEnd - mStart`.
  - Source media trim offsets (ms): `mStartOffset` (in-point from source start), `mEndOffset` (unused tail from source end).
  - **Bounded media invariant** (video non-image & audio):
    ```
    mStartOffset >= 0
    mEndOffset   >= 0
    mEnd - mStart >= 1 frame
    (mEnd - mStart) + mStartOffset + mEndOffset == alignedSourceDuration
    ```
  - **Unbounded media** (still images & text): `mStartOffset = mEndOffset = 0`, arbitrary duration `>= 1 frame`.
  - **Frame quantization (`TimeLine::AlignTime`)**:
    ```
    frame_index_f = time * fps.num / (fps.den * 1000.0)
    frame_index   = floor | round | ceil (frame_index_f)
    aligned_ms    = round(frame_index * 1000.0 * fps.den / fps.num)
    ```
  - `TimeLine::UpdateRange()` extends `mEnd = max_clip_end + TIMELINE_OVER_LENGTH` (`5000 ms` tail pad).
- **Track (`MediaTrack`)**:
  - Holds `m_Clips` (sorted ascending by `Start()`), `m_Overlaps` (sorted ascending by `mStart`), `mLinkedTrack` (single peer track ID), `mLocked`, `mView`, `mExpanded`, `mTrackHeight`, and `AudioAttribute`.
  - Default track heights: Video `32 px`, Audio `20 px`, Text `20 px`, Event `20 px`.
- **Overlap / Transition (`Overlap`)**:
  - `{ mID, mType, mStart, mEnd, pair<int64_t, int64_t> m_Clip, mTransitionBP, mTransitionKeyPoints }`.
  - Linked to `MediaCore::VideoOverlap` / `AudioOverlap` by `mID`.
- **Linked A/V Groups (`ClipGroup`)**:
  - `{ mID, mColor, vector<int64_t> m_Grouped_Clips }`, referenced by `Clip::mGroupID` (`-1` if ungrouped).
  - `Clip::isLinkedWith(other)` returns `mGroupID != -1 && mGroupID == other->mGroupID`.
- **Markers**:
  - MEC implements **only** global timeline `mark_in` and `mark_out` (`int64_t`, `-1` = unset), draggable individually (`markMovingEntry = 0 / 1`) or as a sliding span (`markMovingEntry = 2`).
  - **Not implemented in MEC**: arbitrary named timeline markers or clip markers.

### 1.2 Design Flaws to Fix in Replaylark
- **Floating-point frame-ms drift**: Storing timeline positions in integer milliseconds (`int64_t`) and repeatedly converting `ms <-> frame_index` via `round()` causes 1 ms rounding drift at fractional frame rates (`29.97`, `23.976`, `59.94`). Replaylark should store canonical timeline positions in **exact rational ticks** (e.g. `int64_t` ticks at `LCM` / `1/90000 s` or exact frame index + audio sample index).
- **1-to-1 `mLinkedTrack` clobbering**: MEC's own comment in `MediaTimeline.cpp` notes that overwriting `pVidInsTrack->mLinkedTrack = pAudInsTrack->mID` on drop breaks previously linked tracks. Replaylark should represent A/V linking strictly at the **clip group level** (`ClipGroup`), never as a brittle track-level pointer.
- **Confirmed bugs in MEC**: `AudioClip::UpdateClip()` writes `pAudstm->sampleRate` into `mAudioChannels` (overwriting channel count); `TimeLine::Load()` checks `val.is_boolean()` before reading numeric `SortMethod`.

---

## 2. Overlap Detection, Clamping & Auto-Transition Math

### 2.1 The 2-Clip-Max Overlap Invariant
- Both UI (`MediaTimeline.cpp`) and `MediaCore` (`VideoTrack.cpp`, `VideoClip.cpp`) enforce that **at most 2 clips** may overlap at any timestamp on a single track (no 3-way overlaps).
- **Overlap definition (`VideoOverlap::HasOverlap`, `AudioOverlap::HasOverlap`)**:
  ```
  overlap_start = max(clipA.start, clipB.start)
  overlap_end   = min(clipA.end, clipB.end)
  has_overlap   = (overlap_end > overlap_start)
  ```
- **Front/Rear ordering (`VideoOverlap_Impl::Update`)**:
  - `frontClip` is whichever clip has `Start() <= other.Start()`; `rearClip` is the later-starting clip.
  - Default video transition (`DefaultVideoTransition_Impl`): Vulkan linear crossfade `alpha = 1.0 - (double)pos / overlap.Duration()` (CPU fallback: hard cut at `pos < dur / 2`).
  - Default audio transition (`DefaultAudioTransition_Impl`): hard cut returning `amat2` (no automatic crossfade unless a Blueprint `AudioFade` transition is attached).

### 2.2 Auto-Transition Lifecycle (`MediaTrack::Update`, `Overlap::IsOverlapValid`)
1. Sort `m_Clips` ascending by `Start()`.
2. Validate every existing `Overlap` in `m_Overlaps` via `IsOverlapValid(fixRange = true)`:
   - Checks both clips still exist, reside on the same track, and still intersect (`clip1.End > clip2.Start && clip2.End > clip1.Start`).
   - If valid, updates `mStart = max(s1, s2)` and `mEnd = min(e1, e2)`.
   - If invalid (clips pulled apart, trimmed away, moved cross-track, or deleted), erases from `m_Overlaps` and calls `timeline->DeleteOverlap(id)`.
3. Pairwise scan over sorted `m_Clips` (`O(N^2)`):
   - For each intersecting pair `(iter, next)`, if `FindExistOverlap(id1, id2)` exists -> calls `overlap->Update(start, id1, end, id2)` which rescales `mTransitionKeyPoints` max X to `end - start` on both UI and `MediaCore` layers.
   - Otherwise calls `CreateOverlap(...)` and re-sorts `m_Overlaps` by `mStart`.

### 2.3 Overlap Rejection & Flaws to Fix in Replaylark
- **3-way overlap check in `Clip::Moving()`**:
  ```
  simulate all track clips at (is_moving ? [s+diff, e+diff] : [s, e])
  sort simulated clips by start
  overlaps = all pairwise intersections [max(a.s, b.s), min(a.e, b.e)] where end > start
  if any two intervals in overlaps intersect (overlaps[i].end > overlaps[j].start):
      diff = 0   // HARD REJECT entire move!
  ```
  - **Flaw 1 (Hard-reject wall)**: Setting `diff = 0` instead of clamping `diff` to the exact legal boundary makes fast drags stop far short of the neighbor. Replaylark should **clamp `diff`** to the exact boundary where the 3rd-layer overlap would begin (or support explicit overwrite/ripple modes).
  - **Flaw 2 (`CanInsertClip` containment bug)**: `MediaTrack::CanInsertClip()` checks `(overlap->mStart >= pos && overlap->mStart <= pos + len) || (overlap->mEnd >= pos && overlap->mEnd <= pos + len)`. This **misses** the case where `[pos, pos + len]` is completely contained inside an existing overlap (`pos > overlap->mStart && pos + len < overlap->mEnd`). Always use standard interval intersection: `a.start < b.end && b.start < a.end`.
  - **Flaw 3 (`O(N^2)` scan)**: Since `m_Clips` is sorted by `Start()` and max overlap depth is 2, overlap detection is `O(N)` with a single adjacent-pair sweep (breaking inner loop as soon as `next.Start >= iter.End`).

---

## 3. Edit Operations State Machines

### 3.1 Trim In / Out (`Clip::Cropping`)
- **Hit-testing & Handle Width (`DrawTimeLine`)**:
  - If `clip.Length() * msPixelWidthTarget <= 20 px`: trim handles are disabled (`clipMovingPart = 3`, move-only).
  - Otherwise, clip rect is split into 3 zones (`j = 0` left trim, `j = 1` right trim, `j = 2` body move/cut):
    - `handle_width = clamp(msPixelWidthTarget / 2.0f, min(10.0f, max_handle_width), max_handle_width)`.
    - *Bug in MEC*: `max_handle_width = clipP2.x - clipP1.x / 3.0f` (missing parentheses around `clipP2.x - clipP1.x`!). Replaylark must use `(clipWidth) / 3.0f` capped at e.g. `12 px`.
- **Drag anchor accumulation**:
  - On drag start (`diffTime == 0`): records `mDragAnchorTime = (left/move ? Start() : End())`.
  - Each frame: `diffTime += io.MouseDelta.x / msPixelWidthTarget`; effective delta `diff = AlignTime(diffTime - currentEdge + mDragAnchorTime)`.
- **Left Trim (`type == 0`)**:
  - Bounded media: clamps `diff >= -mStartOffset` so `mStartOffset >= 0`.
  - Clamps `newStart < mEnd` (if `>= mEnd`, clamps to `AlignTimeToPrevFrame(mEnd)` so `Length() >= 1 frame`).
  - Updates `mStart = newStart`, `mStartOffset += diff`, and shifts clip's `mEventStack` events by `-diff` to keep keyframed effects aligned to source media time.
- **Right Trim (`type == 1`)**:
  - Bounded media: clamps `diff <= mEndOffset` so `mEndOffset >= 0`.
  - Clamps `newEnd > mStart` (if `<= mStart`, clamps to `AlignTimeToNextFrame(mStart)`).
  - Updates `mEnd = newEnd`, `mEndOffset -= diff`.
- **Flaw**: `Clip::Cropping()` does **not** check whether extending a clip creates a 3-way overlap! Only `Clip::Moving()` runs the 3-way overlap check. Replaylark must enforce overlap/collision invariants identically on both Move and Trim.

### 3.2 Split / Razor (`Clip::Cutting`)
- Activated while holding `LeftAlt` (`timeline->mIsCutting`).
- **Preconditions**: track unlocked, not dummy, `alignedTime` strictly inside `(mStart, mEnd)`, and **not inside an overlap** (`!inOverlap`).
- **Split math**:
  ```
  left_end          = pos
  left_end_offset   = orig_end_offset + (orig_end - pos)
  right_start       = pos
  right_start_offset = orig_start_offset + (pos - orig_start)
  right_end         = orig_end
  right_end_offset  = orig_end_offset
  ```
- **Group-aware split**: Collects the hovered clip plus every clip in its `ClipGroup` whose `[Start, End)` contains `alignedTime`. Creates a **new `ClipGroup`** for all right-hand halves so linked A/V stays grouped on both sides of the cut.
- **Overlap handoff**: Any existing `Overlap` referencing `mID` whose `[mStart, mEnd]` falls inside `[right_start, orig_end]` has its clip ID rewritten from `mID` to `newClipId`.
- **Flaw**: Does not split or trim `mEventStack` filter events across the cut boundary (events stay only on the left half).

### 3.3 Move, Cross-Track Drag & Multi-Clip Selection (`Clip::Moving`, `MediaTrack::SelectClip`)
- **Selection (`SelectClip`)**:
  - Click selects the clip + all clips with matching `mGroupID` when `bSelectLinked == true`.
  - `LeftShift` appends/toggles selection; `LeftShift` during hover over an overlap swaps between `mouseClip[0]` and `mouseClip[1]`.
  - Clicking empty track space (`TimeLine::Click`) clears all `bSelected`.
  - **No marquee / rubber-band box selection** in MEC.
- **Multi-clip Move**:
  - Collects all `bSelected` clips on unlocked tracks (or only `this` if `LeftCtrl` is held for single-clip override).
  - Computes bounding `[group_start, group_end]`; clamps move so `group_start + diff >= timeline->mStart` (0).
  - **Cross-track drag**:
    - Dragging below the last track (`mouseEntry == -2`) when `track->m_Clips.size() > 1` auto-creates a new track of matching type and moves the clip into it.
    - Dragging onto another unlocked track of matching type (`IS_SAME_TYPE`) checks `track->m_Overlaps` collision and calls `MovingClip(mID, fromIdx, toIdx)`.
    - *Limitation*: Cross-track drag only moves the primary dragged clip `mID`, not the rest of `moving_clips`.

### 3.4 Missing NLE Edit Modes (Required Clean-Room Additions for Replaylark)
MEC v0.9.9 does **not** implement Ripple, Rolling, Slip, or Slide edits. For Replaylark's C++20 timeline engine:
- **Ripple Delete / Ripple Trim**: Deleting `[a, b]` or trimming end by `delta` shifts all downstream clips (`clip.start >= b` on unlocked tracks, or sync-locked tracks) by `-(b - a)` / `+delta`, clamped by the tightest downstream collision on non-rippled tracks.
- **Rolling Edit**: At an edit point `T` shared by adjacent clips `A` (`A.end == T`) and `B` (`B.start == T`), shifts `T -> T + delta` by right-trimming `A` by `+delta` and left-trimming `B` by `+delta`, clamped to `delta in [max(-(A.len - 1), -B.startOffset), min(A.endOffset, B.len - 1)]`.
- **Slip Edit**: Keeps `[mStart, mEnd]` fixed on the timeline while shifting `mStartOffset += delta`, `mEndOffset -= delta`, clamped to `delta in [-mStartOffset, +mEndOffset]`.
- **Slide Edit**: Moves clip `B` between neighbors `A` and `C` by `delta`, right-trimming `A` by `+delta` and left-trimming `C` by `+delta`, clamped to `delta in [max(-(A.len - 1), -C.startOffset), min(A.endOffset, C.len - 1)]`.

---

## 4. Magnetic Snapping Algorithm

### 4.1 Exact Constants & Threshold Formula (`MediaTimeline.h`, `Clip::Cropping`, `Clip::Moving`)
- `attract_docking_pixels = 20` px (snap-in radius).
- `disattract_docking_rate = 5` (break-free hysteresis divisor: pull-out radius is `1/5` of snap-in radius, i.e., `4 px` at normal zoom).
- Minimum time floor: `frame_time = frameTime(frameRate) * 2` (2 frames).
- **Pixel-to-ms threshold**:
  ```
  attract_docking_gap = max( (int64_t)(attract_docking_pixels / msPixelWidthTarget), 2 * frameDuration )
  ```

### 4.2 Candidate Collection, Tie-Breaking & Break-Free Hysteresis
```
// 1. Candidate collection (O(M * N) in MEC)
selected_edges   = { clip.Start, clip.End for each moving clip }   // or { mStart } / { mEnd } in Cropping
unselected_edges = { clip.Start, clip.End for each non-moving clip across all tracks }

// 2. Nearest candidate tie-breaking
min_gap = INT64_MAX
for s in selected_edges:
    for u in unselected_edges:
        if abs(s - u) <= attract_docking_gap and abs(s - u) < abs(min_gap):
            min_gap = s - u
            connecting_point = s
            connected_point  = u

// 3. Hysteresis & break-free state machine
if connected_point != -1:
    dist = connecting_point + diff - connected_point
    if abs(dist) > abs(min_gap):                         // moving AWAY from snap target
        if abs(dist) < attract_docking_gap / disattract_docking_rate:
            offset_time = -diff; diff = 0; snapped = true   // stay pinned
        // else: break free, use raw diff
    else:                                                // moving TOWARD or AT snap target
        offset_time = -min_gap - diff; diff = -min_gap; snapped = true
```
- **Visual feedback**: Draws a vertical 2 px alignment guide line at `mConnectedPoints` across the full track area (bright green `IM_COL32(128, 255, 128, 255)` when `mClipConnected == true`, gray when approaching).
- **Flaws & Replaylark Improvements**:
  1. **Missing snap targets**: MEC does not include playhead (`mCurrentTime`), `mark_in`, `mark_out`, or timeline start (`0`) in `unselected_edges`. Replaylark should include playhead, markers, in/out points, and grid lines with priority weights.
  2. **Dead-code branch**: MEC's 3rd `else if (mConnectingPoints == mConnectedPoints)` is unreachable because `abs(dist) > abs(min_gap)` and `abs(dist) <= abs(min_gap)` cover all cases (when already snapped, `min_gap == 0`, so leaving enters the first `if` and applies the `1/5` break-free threshold).
  3. **Complexity**: Replace `O(M * N)` brute force with a sorted candidate array + binary search (`std::lower_bound`) for `O(M log N)`.

---

## 5. Timeline Zoom Math, Waveform/Thumbnail LOD & Undo/Redo

### 5.1 Zoom Math & Scale Bounds (`DrawTimeLine`)
- Scale unit: `msPixelWidthTarget` = **pixels per millisecond** (default `0.1f`, i.e., `100 px/sec`).
- Visible span: `visibleTime = floor(trackViewWidth / msPixelWidthTarget)`.
- **Scale bounds**:
  ```
  frame_duration      = (fps.den * 1000.0) / fps.num   // fallback 40 ms
  maxPixelWidthTarget = mSnapShotWidth / frame_duration // default 60 px / frame
  minPixelWidthTarget = min(msPixelWidthTarget, trackViewWidth / duration)
  msPixelWidthTarget  = clamp(msPixelWidthTarget, minPixelWidthTarget, maxPixelWidthTarget)
  ```
  - *Flaw*: Including `msPixelWidthTarget` inside `minPixelWidthTarget` latches the lower bound downward if the user zooms out or resizes the window. Replaylark should compute `minScale = trackViewWidth / max(duration, MIN_TIMELINE_MS)` purely from viewport width and timeline duration.
- **Cursor-anchored wheel zoom** (triggered when `overHorizonScrollBar` and mouse wheel moves):
  ```
  old_mouse_time = (mouseX - trackLeft) / old_scale + firstTime
  new_scale      = clamp(old_scale * (wheel > 0 ? 1.1f : 0.9f), minScale, maxScale)
  new_mouse_time = (mouseX - trackLeft) / new_scale + firstTime
  firstTime      = clamp(firstTime - (new_mouse_time - old_mouse_time), mStart, max(mEnd - visibleTime, mStart))
  ```
  - *Flaw*: Wheel zoom only works over the horizontal scrollbar (vertical wheel over the track area scrolls tracks vertically), and toolbar `+`/`-` buttons multiply by `2.0` / `0.5` without anchoring to playhead or cursor! Replaylark should support `Ctrl + Wheel` (cursor-anchored) anywhere over the timeline canvas and playhead-anchored zoom on toolbar `+`/`-`.
- **Ruler tick spacing**: starts at `modTimeCount = 10 ms, timeStep = 1 ms` and multiplies both by `10` until `modTimeCount * msPixelWidthTarget >= 75 px` (major tick >= 75 px apart, half-tick at `modTimeCount / 2`).

### 5.2 Thumbnail & Waveform LOD Rendering (`VideoClip::DrawContent`, `AudioClip::DrawContent`)
- **Video thumbnail strip**:
  - `VideoClip::CalcDisplayParams()` computes `mSnapHeight = mTrackHeight` and `mSnapWidth = mTrackHeight * (width * SAR.num) / (height * SAR.den)`.
  - On view scroll/zoom (`SetViewWindowStart`), calls `mhSsViewer->GetSnapshots(clipViewStartPos / 1000.0)` and uploads tiles into the shared `VIDEOCLIP_SNAPSHOT_GRID_TEXTURE_POOL_NAME` grid texture atlas.
  - `DrawContent` walks tiles left-to-right, computing exact `uvMin.x` / `uvMax.x` sub-rect crops for partially clipped first/last tiles, and maps them into the atlas `GetDisplayRoi()`. Shows a spinner if tile texture is not yet ready.
- **Audio waveform LOD (`waveFrameResample`, `PLOT_TEXTURE = 1`)**:
  - Computes visible sample window `[start_offset, start_offset + window_length]` from `Overview::Waveform` (`aggregateDuration`).
  - Stride & subsampling factor:
    ```
    sample_stride = max(1, window_length / window_width_px)
    min_zoom      = max(window_length >> 13, 16)
    zoom          = min(sample_stride, min_zoom)
    ```
  - If `sample_stride <= 16`: point-samples 1 value per pixel column.
  - If `sample_stride > 16`: computes `(min_val, max_val)` envelope per pixel column by stepping `n += zoom` (clamped to `[-1, 1]`), rasterized into a cached `mWaveformTexture` that only regenerates when `updated || !mWaveform->parseDone`.
  - **Replaylark improvement**: Instead of striding `n += zoom` (which can skip narrow transients at high zoom-out), pre-build a **hierarchical mipmap pyramid** (e.g., 256 / 1024 / 4096 / 16384 samples-per-bucket min/max pairs) and render directly on Canvas2D from the matching LOD level in `O(viewport_width)`.

### 5.3 Undo / Redo Command Architecture (`TimeLine::AddNewRecord`, `UndoOneRecord`, `RedoOneRecord`)
- **Structure**: `std::list<imgui_json::value> mHistoryRecords` with cursor `mRecordIter`. Adding a record erases `[mRecordIter, end())` (standard linear undo stack).
- **Gesture coalescing**: Interactive drags record initial state into `mOngoingActions` on mouse-down, mutate live during drag, and on mouse-release diff against initial state (discarding no-ops) to emit one compound record `{ "actions": [...] }`.
- **Supported action types (20)**:
  - Tracks: `ADD_TRACK`, `REMOVE_TRACK`, `MOVE_TRACK`, `LINK_TRACK`, `HIDE_TRACK`, `MUTE_TRACK`.
  - Clips: `ADD_CLIP`, `REMOVE_CLIP`, `MOVE_CLIP`, `CROP_CLIP`, `CUT_CLIP`.
  - Groups: `ADD_GROUP`, `REMOVE_GROUP`, `ADD_CLIP_INTO_GROUP`, `DELETE_CLIP_FROM_GROUP`.
  - Events/Blueprints: `ADD_EVENT`, `DELETE_EVENT`, `MOVE_EVENT`, `CROP_EVENT`, `BP_OPERATION`.
- **Critical Flaws to Fix in Replaylark**:
  1. **Undo/Redo re-triggers snapping**: `UndoOneRecord` and `RedoOneRecord` execute `CROP_CLIP` by calling `clip->Cropping(...)`, which runs magnetic snapping if `bMovingAttract == true`, potentially corrupting restored clip bounds! Undo/redo must apply **direct state mutations** bypassing all UI snapping/interaction logic.
  2. **Sign bug on `CROP_CLIP` Redo**: For non-video/audio clips (images/text), `startDiff = newStart - orgStart`, then Redo negates it (`_start = -startDiff`), moving the start edge in the wrong direction.
  3. **Unbounded memory**: No max history cap, and `BP_OPERATION` stores full serialized Blueprint JSON snapshots per edit. Replaylark should use typed C++20 `ICommand` objects with bounded ring/cap (e.g. 200 records) and structural-sharing / delta payloads.

---

## 6. Track Header Controls & Playback/Edit Interaction

- Implemented in `MediaTrack::DrawTrackControlBar()`:
  1. **Lock (`mLocked`)**:
     - Checked at entry of `Clip::Cropping()`, `Clip::Cutting()`, `Clip::Moving()` (both primary clip and any selected peer clips on locked tracks are skipped), and cross-track drag target validation.
     - *Note*: Toggling `mLocked` is **not** recorded in Undo/Redo history.
  2. **Hide / Mute (unified `mView` flag)**:
     - Audio tracks: `mView == false` emits `MUTE_TRACK` (`muted = true`) -> synced to `MediaCore::AudioTrack::SetMuted(true)`.
     - Video / Text tracks: `mView == false` emits `HIDE_TRACK` (`visible = false`) -> synced to `MediaCore::VideoTrack::SetVisible(false)` / subtitle track visibility.
     - Both emit undoable actions (`HIDE_TRACK` / `MUTE_TRACK`).
  3. **Expand / Zip (`mExpanded`)**: toggles track height between compact header-only (`0` custom height) and expanded (`mTrackHeight`) where thumbnails/waveforms render.
  4. **Solo (`S`)**: **Not implemented in MEC v0.9.9**. Replaylark should add independent `muted` and `soloed` booleans per audio track, where effective audibility is `(anyTrackSoloed ? track.soloed : !track.muted)`.

---

## 7. Project Serialization (`MecProject.h/.cpp` & `TimeLine::Load`/`Save`)

### 7.1 `.mep` File Format & Schema Versioning
- **Envelope (`MecProject.cpp`)**:
  - `mec_proj_version`: packed `uint32_t = (VER_MAJOR << 24) | (VER_MINOR << 16)` (current `1.0` = `0x01000000`).
  - `proj_name`: string.
  - `proj_content`: full timeline JSON object from `TimeLine::Save()`.
  - `bg_tasks`: array of file paths to external per-task JSON files (loaded paused and re-enqueued into `ThreadPoolExecutor`).
- **Legacy v0 fallback**: If `mec_proj_version` is missing on load, treats the entire JSON root as `proj_content` and derives `proj_name` from the filename.

### 7.2 Serialization Order, Asset Path Resolution & Load-Time Repair
- **Serialized top-level keys (`TimeLine::Save`)**: `MediaClip`, `MediaGroup`, `MediaOverlap`, `MediaTrack`, `AudioAttribute`, global settings (`Start`, `End`, `VideoWidth`, `VideoHeight`, `PreviewScale`, `FrameRateNum/Den`, `AudioChannels`, `AudioSampleRate`, `AudioRenderFormat`, `msPixelWidth`, `FirstTime`, `CurrentTime`, `MarkIn`, `MarkOut`, playback/UI toggles, `IDGenerateState`, export settings).
- **Load order (`TimeLine::Load`)**:
  1. Restore `IDGenerateState`, global settings, preview texture pool, and SDL2 audio device.
  2. `ConfigureDataLayer()` (initialize `MultiTrackVideoReader` + `MultiTrackAudioReader`).
  3. Load `MediaClip` -> `MediaGroup` -> `MediaOverlap` -> `MediaTrack` -> `AudioAttribute`.
  4. **Frame-rate re-alignment & invariant repair pass**: aligns every clip's `Start`, `End`, `StartOffset`, `EndOffset` to project frame rate and repairs `newEndOffset = alignedSourceDuration - (newEnd - newStart) - newStartOffset` (clamping `newStartOffset` / `newEnd` if negative).
  5. Rebuild `MediaCore` tracks/clips/filters and call `Update()`, `SeekTo(mCurrentTime)`, `SyncDataLayer(true)`.
- **Asset path resolution & Replaylark improvements**:
  - MEC stores raw absolute paths with **no relative path resolution**, **no content hash**, and **no media relink dialog**; missing media falls back to `MEDIA_DUMMY` placeholder clips.
  - Replaylark should store `{ assetId, relativePath, absolutePathHint, fileSize, partialHash }` in an explicit `assets` manifest, resolve relative-to-project first, fall back to absolute hint, and support atomic temp-file-then-rename saves (MEC writes directly to `m_projFilePath`, risking project corruption on crash).
