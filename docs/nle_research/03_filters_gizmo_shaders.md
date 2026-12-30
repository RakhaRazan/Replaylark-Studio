# Clean-Room Research R3: Filter Stacks, Keyframe Curves, Transform Gizmo & OpenGL 3.30 Shader Architecture

> Scope: Read-only clean-room analysis of `Event.h/.cpp`, `EventStackFilter.h/.cpp`, `VideoTransformFilterUiCtrl.h/.cpp`, `MediaCore/src/VideoTransformFilter_Base.h` & `VideoTransformFilter_VkImpl.cpp`, `imgui/addon/ImNewCurve/ImNewCurve.cpp`, `blueprintsdk/`, and `plugin/nodes/`. All formulas, invariants, bugs, and shader patterns below are extracted directly from the C++ and GLSL sources. No code is copied; this serves as an architectural specification for Replaylark (C++20 + OpenGL 3.30 Core + React CanvasHud).

---

## 1. Non-Destructive Filter / Event Stack (`Event.h/.cpp`, `EventStackFilter.h/.cpp`)

### 1.1 Data Structure, Z-Order & Active Time-Range Evaluation
- **Event model (`Event_Base`)**:
  - Each event owns `{ m_id, m_start, m_end, m_z, m_status }`, a `BluePrint::BluePrintUI* m_pBp` (node graph), and an `ImGui::KeyPointEditor* m_pKp` (parameter animation curves).
  - **Ordering invariant (`EVENT_ORDER_COMPARATOR`)**: sorted ascending by `(z, start)` inside `std::list<Event::Holder> m_eventList`.
  - **No-overlap per Z-lane (`CheckEventOverlapped`)**: two events on the same `z` lane may not intersect (`start < e.End() && end > e.Start()`). Enforced on `AddNewEvent`, `ChangeEventRange`, `MoveEvent`, and `EnrollEvent`.
- **Sequential evaluation (`VideoEventStackFilter_Impl::FilterImage`, `AudioEventStackFilter_Impl::FilterPcm`)**:
  - Given clip-local timestamp `pos`:
    1. Scans `m_eventList` in `(z, start)` order and collects all events where `pos >= e->Start() && pos < e->End()`.
    2. Chains them sequentially (`outM = pEvt->FilterImage(outM, pos - pEvt->Start())`), passing **event-local time** `t_evt = pos - e->Start()` and event duration `e->Length()`.
    3. Inside each `VideoEvent_Impl::FilterImage`:
       - Evaluates every curve in `m_pKp` at `t_evt` (`GetValueByDim(i, pos, DIM_X)`) and pushes values into named Blueprint filter inputs (`Blueprint_SetFilter(name, value)`).
       - Executes `m_pBp->Blueprint_RunFilter(inMat, outMat, t_evt, Length())`.
       - If masks (`m_ahMaskCreators`) exist: renders each anti-aliased float32 mask at `i64Tick = t_evt`, combines them via pixel-wise `MatUtils::Max(mCombinedMask, mMask)`, and blends `outMat` over `inMat` using `m_hBlender->Blend(outMat, inMat, mCombinedMask)`.
- **No dirty-flag frame caching**: `EventStackFilter` re-evaluates all active Blueprint graphs on every `FilterImage()` call; dirty tracking only exists at the `MultiTrackVideoReader::RefreshTrackView()` level (invalidating cached `MixFrameTask`s on Blueprint change callbacks).

### 1.2 Keyframe Storage & Exact Curve Interpolation Math (`ImNewCurve.cpp`)
- **Storage**: `std::list<KeyPoint::Holder> m_aKeyPoints`, sorted by `t` (`float` tick). Each `KeyPoint` holds `ValType val` (`ImVec4`: `x, y, z` values + `w` time) and `CurveType type`.
- **Lookup complexity**: `O(K)` linear scan in `Curve::CalcPointVal(t)` iterating `itKp0, itKp1` until `fTick >= p1->t && fTick < p2->t`. Clamps to `front()->val` for `fTick <= head` and `back()->val` for `fTick >= tail`.
- **Supported interpolation types (28 preset easings, NO true Bezier/Hermite tangents)**:
  - Normalized `u = clamp((t - edge0) / (edge1 - edge0), 0.0, 1.0)`:
  - `Hold`: `0` (holds `p1` until `p2`)
  - `Step`: `(u > 0.5) ? 1 : 0` (midpoint jump)
  - `Linear`: `u`
  - `Smooth`: `u * u * (3 - 2 * u)` (cubic Hermite smoothstep with zero endpoint tangents)
  - `Quad / Cubic / Sine / Exp / Circ / Elastic / Back / Bounce` (`In`, `Out`, `InOut`, standard Penner easing formulas with `s = 1.70158`, `s2 = s * 1.525`).
  - Final value: `ImLerp(p1->val, p2->val, SmoothStep(p1->t, p2->t, fTick, type))`, optionally clamped to `[m_tMinVal, m_tMaxVal]` via `FLAGS_CLIP_MIN` / `FLAGS_CLIP_MAX`.
- **Left-trim interaction**:
  - `Clip::Cropping()` (left trim by `diff`) calls `mEventStack->MoveAllEvents(-diff)` so filter events remain locked to source media frames.
  - `VideoTransformFilter_Base::UpdateClipRange()` detects `i64NewStartOffset != m_i64ClipStartOffset` and calls `PanKeyPoints({0, 0, 0, oldStartOffset - newStartOffset})` on all 6 transform curves (`PosOffset`, `CropLT`, `CropRB`, `Scale`, `Rotation`, `Opacity`).

### 1.3 Flaws & Simplifications for Replaylark
1. **Midpoint curve-type discontinuity bug in `ImNewCurve.cpp`**: `CalcPointVal` selects `type = (fTick - p1->t) < (p2->t - fTick) ? p1->type : p2->type`. Whenever `p1->type != p2->type`, the interpolated value **jumps discontinuously at the midpoint**! Replaylark must bind segment interpolation strictly to the outgoing keyframe `p1->interp`.
2. **Replace `std::list` + `O(K)` scan**: Store keyframes in a sorted `std::vector<Keyframe>` with `O(log K)` `std::upper_bound` lookup.
3. **Add real Cubic Bezier & Monotonic Hermite (Fritsch-Carlson)**: Beyond Penner presets, support explicit `(outTangent, inTangent)` cubic Bezier segments solved via 4-iteration Newton-Raphson on `x(s) = t`, with horizontal tangent clamping (`x_c1 >= x_0`, `x_c2 <= x_1`) so curves remain single-valued functions of time.
4. **Drop the visual Blueprint node-graph for clip effects**: Executing a general flow-graph VM (`BluePrintUI`) per frame per event adds heavy JSON serialization, thread-safety mutexes, and UI complexity. Replaylark should use a **flat ordered Effect Stack** (`std::vector<EffectInstance>`) with optional per-effect mask and `[start, end)` range.

---

## 2. Transform Filter & On-Canvas Gizmo Math

### 2.1 Forward & Inverse Affine Transform Matrices (`VideoTransformFilter_Base.h`, `VideoTransformFilter_VkImpl.cpp`)
- **4 Aspect-Fit Modes (`CalcAspectFitScale`)**:
  - `FIT` (letterbox/pillarbox): uniform scale `min(outW / inW, outH / inH)`.
  - `FILL` (cover): uniform scale `max(outW / inW, outH / inH)`.
  - `CROP` (1:1 native pixels): `(1.0, 1.0)`.
  - `STRETCH`: `(outW / inW, outH / inH)`.
  - `finalScale = aspectFitScale * (keepAspectRatio ? (scaleX, scaleX) : (scaleX, scaleY))`.
- **Position Offset Normalization**:
  - `PosOffsetCurve` stores normalized ratios `posOffRatio in [-1, 1]`, mapped to output pixels via:
    ```
    posOffsetPx.x = round((inW * finalScale.x + outW) * posOffRatio.x / 2.0)
    posOffsetPx.y = round((inH * finalScale.y + outH) * posOffRatio.y / 2.0)
    ```
    (So `posOffRatio = +-1.0` places the scaled image just completely off-screen at the left/right/top/bottom border!)
- **Crop Invariant**:
  - Stored as normalized ratios `cropL, cropT, cropR, cropB in [0, 1]`, converted to input pixels `u32Crop* = round(inDim * ratio)`.
  - Inverted-crop swap guard: if `cropL + cropR >= inW`, swaps to `(inW - cropR, inW - cropL)` (same for `T/B`).
- **Forward Corner Transform (`CalcCornerPoints`, used by Gizmo UI)**:
  1. Start with cropped input corners `C_in[0..3]` (TL, TR, BR, BL): `(cropL, cropT)`, `(inW - cropR, cropT)`, `(inW - cropR, inH - cropB)`, `(cropL, inH - cropB)`.
  2. Center at input origin: `p = C_in[i] - (inW/2, inH/2)`.
  3. Scale: `p *= finalScale`.
  4. Rotate by `rad = -angle * pi / 180`: `x' = cos(rad)*p.x + sin(rad)*p.y`, `y' = -sin(rad)*p.x + cos(rad)*p.y`.
  5. Translate: `C_out[i] = p' + posOffsetPx` (origin at output canvas center).
- **Inverse Affine Matrix (`VideoTransformFilter_VkImpl::_filterImage`, output pixel -> input pixel)**:
  ```
  invSx   = 1.0 / (finalScaleX + eps)
  invSy   = 1.0 / (finalScaleY + eps)
  rad     = angle * pi / 180.0
  a00     =  cos(rad) * invSx
  b01     =  sin(rad) * invSx
  b10     =  sin(rad) * invSy
  a11     =  cos(rad) * invSy
  offX    = (posOffX / outW) * (outW + inW * finalScaleX) / 2.0 + (outW - inW) / 2.0
  offY    = (posOffY / outH) * (outH + inH * finalScaleY) / 2.0 + (outH - inH) / 2.0
  cx      = inW / 2.0 + offX
  cy      = inH / 2.0 + offY
  M_inv   = [ a00,  b01,  (1 - a00)*cx - b01*cy - offX ]
            [-b10,  a11,  b10*cx + (1 - a11)*cy - offY ]
  ```
  - **Pass-through fast path**: skips warp shader completely when `finalScale == (1,1)`, `inSize == outSize`, `crop == 0`, `angle == 0`, `posOffset == (0,0)`.
- **Confirmed bugs in MEC `VideoTransformFilter_Base.h`**:
  - Line 303: `SetPosOffsetY()` mistakenly calls `SetPosOffsetRatioX(fPosOffRatioY)` instead of `SetPosOffsetRatioY()`.
  - Line 1673: `UpdateParamsByKeyFrames()` checks `if (tKpVal.x != m_fRotateAngle)` before assigning `m_fOpacity = tKpVal.x` (copy-paste typo!).

### 2.2 On-Canvas Gizmo Hit-Testing & Drag Math (`VideoTransformFilterUiCtrl.cpp`)
- **Canvas projection**: `uiCorner[i] = imageCorner[i] * (imageViewSize / outSize) + imageViewCenter`.
- **Hit-testing priority** (first match wins, hit radius = `grabberRadius (5) + border (1.5) + extend (5) = 11.5 px` AABB):
  1. 4 corner scale circles (`HT_TOP_LEFT`, `HT_TOP_RIGHT`, `HT_BOTTOM_RIGHT`, `HT_BOTTOM_LEFT`).
  2. 4 edge-midpoint crop diamonds (`HT_LEFT`, `HT_TOP`, `HT_RIGHT`, `HT_BOTTOM`), drawn rotated by `-angle + 45 deg`.
  3. Center rotation circle (`HT_CENTER` at `(TL + BR) / 2`).
  4. Interior move region (`HT_AREA`) via point-in-convex-polygon test (`CheckPointInsidePolygon`).
- **Transformed-space drag math**:
  - **Move (`HT_AREA`)**: `deltaOut = mouseDelta / uiScale` -> `ChangePosOffset(tick, deltaOut.x, deltaOut.y)`.
  - **Crop (`HT_LEFT/TOP/RIGHT/BOTTOM`)**: projects total drag vector `(mousePos - opBeginMousePos) / uiScale` onto the rotated local axis using `cos(moveRad - rotRad)` (L/R) or `sin(moveRad - rotRad)` (T/B), divides by `inDim * finalScale`, and adds to `m_fOpBeginParamVal`.
  - **Anchor-pinned corner scale (`HT_TOP_LEFT`, etc.)**:
    1. Projects `xyDelta = oppositeCornerAnchor - newHandlePos` onto rotated local basis `(cos(rot), sin(rot))` and `(-sin(rot), cos(rot))` to get `(newW, newH)` clamped `>= 0`.
    2. Calls `ChangeScaleToFitOutputSize(tick, newW, newH)`.
    3. Re-runs `CalcCornerPoints(tick, newCorners)` and applies `ChangePosOffset(tick, opBeginAnchor - newCorners[oppositeIdx])` so the opposite corner stays **pinned in place** even with non-zero crop and rotation.
  - **Center-pinned rotation (`HT_CENTER`)**: computes `atan2(dy, dx)` delta from drag-start vector, calls `SetRotation()`, then compensates `ChangePosOffset(oldCenter - newCenter)` so rotating a cropped image pivots cleanly around its visible cropped center.
- **Auto-keyframing behavior**: When `m_bEnableKeyFramesOn* == true`, every `Set*`/`Change*` at `i64Tick` calls `curve->AddPoint(..., bOverwriteIfExists = true)`, auto-inserting or updating a keyframe at the playhead. When `false`, edits always overwrite the single keyframe at `m_tTimeRange.x` (and disabling keyframes collapses the curve down to the value at `m_tTimeRange.x`).
- **Replaylark improvement**: Expose an explicit **anchor/pivot point** `(pivotX, pivotY)` in normalized layer space (default `(0.5, 0.5)`) and place the rotation handle on a short stalk above the top edge (standard NLE convention) so the center handle can be used to drag the pivot point instead of competing with `HT_AREA`.

---

## 3. Plugin Catalog, Declarative Descriptors & OpenGL 3.30 Core Shader Translation

### 3.1 Inventory Audited in `plugin/nodes/`
- **Video Filters (47)**: `ALM`, `BarrelDistortion`, `Bilateral`, `Binary`, `Box`, `Brightness`, `Canny`, `CAS`, `Chromakey`, `ColorBalance`, `ColorCurve`, `ColorInvert`, `Contrast`, `Crop`, `Deband`, `Deinterlace`, `Dilation`, `Distortion`, `Emboss`, `Erosion`, `Exposure`, `Flip`, `Gamma`, `GaussianBlur`, `Glass`, `Guided`, `Hatch`, `HQDN3D`, `Hue`, `Kuwahara`, `Laplacian`, `Lut3D`, `PixeLate`, `RadicalBlur`, `Saturation`, `Sketch`, `SmartDenoise`, `SmudgeBlur`, `Sobel`, `USM`, `Vibrance`, `WarpAffine`, `WarpPerspective`, `Whitebalance`.
- **Video Effects (6)**: `Jitter`, `Lighting`, `Soul`, `Star`, `Sway`, `WaterRipple`.
- **Video Transitions (69)**: `Alpha`, `Blur`, `BookFlip`, `Bounce`, `BowTie`, `Burn`, `BurnOut`, `ButterflyWave`, `CannabisLeaf`, `CircleBlur`, `CircleCrop`, `ColorPhase`, `ColourDistance`, `CrazyParametric`, `Crosshatch`, `CrossWarp`, `CrossZoom`, `Cube`, `DirectionalScaled`, `DirectionalWarp`, `Dissolve`, `DoomScreen`, `Door`, `Doorway`, `Dreamy`, `DreamyZoom`, `Edge`, `Fade`, `Flyeye`, `GlitchDisplace`, `GlitchMemories`, `GridFlip`, `Heart`, `Hexagonalize`, `KaleidoScope`, `Luma`, `LuminanceMelt`, `Morph`, `Mosaic`, `Move`, `MultiplyBlend`, `PageCurl`, `Perlin`, `Pinwheel`, `Pixelize`, `Polar`, `PolkaDots`, `Radial`, `RandomSquares`, `Rectangle`, `Ripple`, `Rolls`, `RotateScale`, `RotateScaleVanish`, `SimpleZoom`, `SimpleZoomOut`, `Slider`, `SquaresWire`, `Squeeze`, `StaticWipe`, `StereoViewer`, `Swap`, `Swirl`, `WaterDrop`, `Wind`, `WindowBlinds`, `WindowSlice`, `Wipe`, `ZoomInCircles`.
- **Audio Filters & Transitions (4)**: `AudioGain`, `AudioEqualizer`, `AudioAecho`, `AudioFade`.

### 3.2 Declarative Parameter Descriptor Pattern (`blueprintsdk/include/Node.h`, `ExposureNode`, `AudioGainNode`)
- MEC nodes register metadata via `BP_NODE_DYNAMIC_WITH_NAME(Class, Name, Author, Version, ApiVer, NodeType, NodeStyle, "Category#Subcategory")`, declare typed pins (`MatPin`, `FloatPin`, `FlowPin`), and manually duplicate parameter UI/bounds/reset/keyframe-button/JSON Load+Save in every `.cpp` file (`DrawCustomLayout`, `Load`, `Save`).
- **Replaylark improvement (Single Source of Truth)**: Replace per-node UI/JSON boilerplate with a pure declarative `EffectDescriptor` struct:
  ```cpp
  struct ParamDesc {
      std::string id, label, unit;
      ParamType type; // Float, Int, Bool, Enum, ColorRGBA, Vec2, FilePath
      double defaultVal, minVal, maxVal, step;
      bool animatable;
      std::vector<std::string> enumLabels;
  };
  ```
  One C++20 registry automatically drives JSON serialization, keyframe curve creation, uniform binding, and React Inspector controls.

### 3.3 Core Video Filter, Compositing & Transition Math -> OpenGL 3.30 Core GLSL
MEC's Vulkan shaders are compute shaders (`gl_GlobalInvocationID.xy`, SSBO `readonly/writeonly buffer`, `push_constant`, `float16_t` `sfp`) which require Vulkan or OpenGL 4.3+. Every core NLE filter and transition translates cleanly to **OpenGL 3.30 Core fragment shaders** (`#version 330 core`, fullscreen triangle, `sampler2D` + `uniform`s) for 60 fps on 2015 Intel HD GPUs:

1. **Exposure (`Exposure_shader.h`)**:
   - Formula: `rgb = clamp(color.rgb * exp2(u_exposure), 0.0, 1.0)`.
   - GL 3.30: combine Exposure + Brightness + Contrast + Saturation + Vibrance + Gamma + WhiteBalance into a **single uber-grade fragment pass** (1 FBO draw instead of 7 separate passes!).
2. **CAS Sharpen (`CAS_shader.h`)**:
   - Samples 3x3 neighborhood `(a..i)` around center `e`. Per channel:
     - `mn = min(d,e,f,b,h) + min(mn,a,c,g,i)`, `mx = max(d,e,f,b,h) + max(mx,a,c,g,i)`.
     - `amp = sqrt(clamp(min(mn, 2.0 - mx) / max(mx, 1e-5), 0.0, 1.0))`.
     - `w = amp / u_strength` (negative sharpening weight in standard AMD CAS `-1/lerp(8,5,sharpness)`; MEC uses positive `strength` as denominator).
     - `out = ((b + d + f + h) * w + e) / (1.0 + 4.0 * w)`.
   - GL 3.30: 9 `textureOffset` / `texture(u_tex, v_uv + offset * u_texelSize)` taps in one fragment pass.
3. **Separable Gaussian Blur (`GaussianBlur.cpp`)**:
   - 1D kernel `k[i] = exp(-(x*x) / (2 * sigma^2))` normalized (`sigma = ((ksize - 1) * 0.5 - 1) * 0.3 + 0.8` when `sigma <= 0`).
   - GL 3.30: 2-pass ping-pong FBO (horizontal + vertical) using hardware bilinear tap-pairing to halve texture fetches.
4. **Chroma Key (`ChromaKey_shader.h`)**:
   - 4-pass pipeline in MEC: (1) luma-normalized color distance `extractColor` -> `alpha = clamp(pow(max((len(c1 - c2) - cutoffMin) * scale, 0.0), exp), 0.0, 1.0)`, (2) 3x3 Gaussian blur on alpha (`sigma = 0.8`), (3) unsharp mask sharpen on alpha (`current * amount + blurred * (1 - amount)`), (4) green despill `if ((r + b) * 0.5 < g) g = (r + b) * 0.5`.
   - GL 3.30: Pass 1 writes matte to `GL_R8`/`GL_R16F` FBO; Pass 2 optional matte blur/sharpen; Pass 3 composite + despill (extended to arbitrary hue key color, not hardcoded green!).
5. **Alpha Compositing & Premultiplied Alpha (`AlphaBlending_shader.h`)**:
   - **Flaw in MEC**: `AlphaBlending_shader.h` uses straight alpha `mix(src1.rgb, src2.rgb, src2.a * p.alpha)` and `out_a = 1 - (1 - a1) * (1 - a2)`, which causes dark edge halos when compositing translucent layers over translucent backgrounds.
   - **Replaylark GL 3.30 rule**: Premultiply RGB by alpha at the edge of decode/transform/mask (`rgb *= a`), composite with hardware `glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA)` (exact Porter-Duff Over: `C_out = C_src + C_dst * (1 - a_src)`), and unpremultiply only before straight-alpha color-grade ops if needed.
6. **Transitions (`Dissolve_shader.h`, `Wipe_shader.h`, `Slider_shader.h`)**:
   - **Wipe**: `s = dir==0 ? uv.x : dir==1 ? 1-uv.x : dir==2 ? 1-uv.y : uv.y`; `mix(from, to, smoothstep(u_progress - feather, u_progress + feather, s))` (adding `feather` avoids hard-edge aliasing present in MEC's `step()`).
   - **Dissolve (burn-luma)**: `burn = 0.3 + 0.7 * dot(from.rgb, vec3(0.299, 0.587, 0.114))`; transitions where `burn < u_progress`, with glowing edge band `1 - smoothstep(0, line_width, burn - u_progress)`.
   - **Slider / Push**: remaps `uv` inside `[xc1, xc1 + rad] x [yc1, yc1 + rad]` to sample incoming/outgoing clip cleanly using `sampler2D` (`GL_CLAMP_TO_EDGE`).
   - All transitions share a single GL 3.30 contract: `uniform sampler2D u_from; uniform sampler2D u_to; uniform float u_progress;`.

### 3.4 Audio Filter & Transition Math (`AudioGain`, `AudioFade`)
- **`AudioGainNode`**: `out = clamp(in * gain, -1.0, 1.0)` (scalar per buffer, hard-clipped).
- **`AudioFadeNode`**: `fade = 1.0 - progress; out = clamp(in1 * fade + in2 * (1.0 - fade), -1.0, 1.0)`.
- **Flaws to fix in Replaylark**:
  1. **Zipper noise**: MEC applies one constant `fade`/`gain` scalar per audio buffer (~23 ms at 1024 samples / 44.1 kHz). Replaylark must **linearly ramp gain per sample** across the buffer (`g[i] = g_start + (g_end - g_start) * i / N`).
  2. **-3 dB linear crossfade dip**: Replaylark should default audio crossfades to **equal-power** (`w_out = cos(t * pi / 2)`, `w_in = sin(t * pi / 2)` where `w_out^2 + w_in^2 = 1`), with linear and S-curve as selectable options.
  3. **Hard clipping**: Do not `clip(-1, 1)` inside intermediate clip gain/fade nodes; keep 32-bit float headroom through the mixer and apply a single **post-mix lookahead limiter** on the master bus.
