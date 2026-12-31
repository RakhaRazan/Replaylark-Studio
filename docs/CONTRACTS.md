# Replaylark v2.0.0 Engineering Contracts

This document locks the data schemas, interchange formats, GLSL 3.30 Core shader contracts, vision tracker interface, Hybrid WebView2 + OpenGL 3.3 runtime layout, and headless CLI self-test flags for **Replaylark v2.0.0** (`Replaylark/`).

### Hybrid v2.0.0 Runtime Layout & Portable Paths
- Root launcher `Replaylark.exe` sets the DLL search directory to `./runtime/` and invokes `runtime/ReplaylarkCore.exe`.
- `runtime/ReplaylarkCore.exe` hosts the Hybrid **WebView2 + OpenGL 3.3 Core** studio UI via strict local virtual hosts (`https://app.replaylark.local/` -> `web_ui` resolved in priority order: `<exe_dir>/web_ui`, `<app_root>/runtime/web_ui`, `<app_root>/ui-web/dist`; `https://assets.replaylark.local/` -> `<app_root>/assets/`).
- WebView2 `userDataFolder` is stored strictly inside `<writable_data_dir>/webview2_cache` (which automatically falls back to `%LOCALAPPDATA%\Replaylark\data\webview2_cache` when the application folder is read-only) and passes `--js-flags=--max-old-space-size=1024`.
- Legacy Dear ImGui shell is opt-in only via CMake `-DREPLAYLARK_BUILD_LEGACY_IMGUI=ON` (`OFF` by default).

---

## 1. SQLite3 WAL Project Database DDL

Each project lives in `<project_dir>/project.db` (portable relative path under `./data/projects/<project_id>/project.db` or fallback `%LOCALAPPDATA%\Replaylark\data\projects\<project_id>\project.db`).

### 1.1 Mandatory Connection PRAGMAs

Executed immediately on every database open:

```sql
PRAGMA journal_mode = WAL;
PRAGMA synchronous = NORMAL;
PRAGMA foreign_keys = ON;
PRAGMA busy_timeout = 5000;
PRAGMA temp_store = MEMORY;
PRAGMA cache_size = -16000;
```

### 1.2 Complete Table DDL (15 Tables)

```sql
-- 1. Schema migration tracking
CREATE TABLE IF NOT EXISTS schema_version (
    version         INTEGER PRIMARY KEY,
    applied_at_utc  TEXT NOT NULL,
    description     TEXT NOT NULL
);

-- 2. Project-level metadata (key-value + core fields)
CREATE TABLE IF NOT EXISTS project_meta (
    key             TEXT PRIMARY KEY,
    value           TEXT NOT NULL,
    updated_at_utc  TEXT NOT NULL
);

-- 3. Imported match videos and generated 720p proxies
CREATE TABLE IF NOT EXISTS media_assets (
    id                  TEXT PRIMARY KEY,
    display_name        TEXT NOT NULL,
    relative_path       TEXT NOT NULL,
    proxy_relative_path TEXT,
    container_format    TEXT NOT NULL,
    video_codec         TEXT NOT NULL,
    audio_codec         TEXT,
    width               INTEGER NOT NULL,
    height              INTEGER NOT NULL,
    fps_num             INTEGER NOT NULL,
    fps_den             INTEGER NOT NULL,
    is_vfr              INTEGER NOT NULL DEFAULT 0,
    duration_ms         INTEGER NOT NULL,
    has_audio           INTEGER NOT NULL DEFAULT 1,
    file_size_bytes     INTEGER NOT NULL,
    sha256_prefix       TEXT,
    created_at_utc      TEXT NOT NULL
);

-- 4. VFR-safe keyframe and packet seek index
CREATE TABLE IF NOT EXISTS packet_index (
    media_id        TEXT NOT NULL REFERENCES media_assets(id) ON DELETE CASCADE,
    stream_index    INTEGER NOT NULL,
    frame_number    INTEGER NOT NULL,
    pts             INTEGER NOT NULL,
    dts             INTEGER NOT NULL,
    time_ms         INTEGER NOT NULL,
    byte_offset     INTEGER NOT NULL,
    is_keyframe     INTEGER NOT NULL DEFAULT 0,
    PRIMARY KEY (media_id, stream_index, frame_number)
);

-- 5. Project-local coding boards (seeded from assets/templates/coding_boards/*.json)
CREATE TABLE IF NOT EXISTS coding_boards (
    id                      TEXT PRIMARY KEY,
    template_id             TEXT,
    name                    TEXT NOT NULL,
    description             TEXT,
    default_lead_seconds    REAL NOT NULL DEFAULT 4.0,
    default_lag_seconds     REAL NOT NULL DEFAULT 6.0,
    is_active               INTEGER NOT NULL DEFAULT 0,
    created_at_utc          TEXT NOT NULL,
    updated_at_utc          TEXT NOT NULL
);

-- 6. Individual coding buttons belonging to a coding board
CREATE TABLE IF NOT EXISTS tag_buttons (
    id              TEXT PRIMARY KEY,
    board_id        TEXT NOT NULL REFERENCES coding_boards(id) ON DELETE CASCADE,
    category_id     TEXT NOT NULL,
    category_name   TEXT NOT NULL,
    category_color  TEXT NOT NULL,
    event_id        TEXT NOT NULL,
    label           TEXT NOT NULL,
    hotkey          TEXT NOT NULL,
    mode            TEXT NOT NULL CHECK (mode IN ('toggle', 'lead_lag')),
    lead_seconds    REAL NOT NULL DEFAULT 4.0,
    lag_seconds     REAL NOT NULL DEFAULT 6.0,
    sort_order      INTEGER NOT NULL DEFAULT 0
);

-- 7. Tagged match event clips
CREATE TABLE IF NOT EXISTS tagged_clips (
    id              TEXT PRIMARY KEY,
    media_id        TEXT NOT NULL REFERENCES media_assets(id) ON DELETE CASCADE,
    board_id        TEXT REFERENCES coding_boards(id) ON DELETE SET NULL,
    button_id       TEXT REFERENCES tag_buttons(id) ON DELETE SET NULL,
    category_id     TEXT NOT NULL,
    event_code      TEXT NOT NULL,
    label           TEXT NOT NULL,
    start_ms        INTEGER NOT NULL,
    end_ms          INTEGER NOT NULL,
    team_name       TEXT,
    player_label    TEXT,
    qualifiers_json TEXT NOT NULL DEFAULT '{}',
    notes           TEXT DEFAULT '',
    color_hex       TEXT NOT NULL DEFAULT '#5B4CE6',
    created_at_utc  TEXT NOT NULL,
    updated_at_utc  TEXT NOT NULL
);

-- 8. Master timelines / playlists
CREATE TABLE IF NOT EXISTS sequences (
    id              TEXT PRIMARY KEY,
    name            TEXT NOT NULL,
    width           INTEGER NOT NULL DEFAULT 1920,
    height          INTEGER NOT NULL DEFAULT 1080,
    fps_num         INTEGER NOT NULL DEFAULT 30,
    fps_den         INTEGER NOT NULL DEFAULT 1,
    created_at_utc  TEXT NOT NULL,
    updated_at_utc  TEXT NOT NULL
);

-- 9. Ordered clips, stop-frames, and inserted 2D board strips on a sequence
CREATE TABLE IF NOT EXISTS timeline_strips (
    id                  TEXT PRIMARY KEY,
    sequence_id         TEXT NOT NULL REFERENCES sequences(id) ON DELETE CASCADE,
    strip_type          TEXT NOT NULL CHECK (strip_type IN ('video_clip', 'stop_frame', 'board2d_clip')),
    track_index         INTEGER NOT NULL DEFAULT 0,
    sort_order          INTEGER NOT NULL DEFAULT 0,
    timeline_start_ms   INTEGER NOT NULL,
    timeline_duration_ms INTEGER NOT NULL,
    media_id            TEXT REFERENCES media_assets(id) ON DELETE SET NULL,
    source_in_ms        INTEGER DEFAULT 0,
    source_out_ms       INTEGER DEFAULT 0,
    playback_rate       REAL NOT NULL DEFAULT 1.0,
    board2d_id          TEXT REFERENCES board2d_documents(id) ON DELETE SET NULL,
    tagged_clip_id      TEXT REFERENCES tagged_clips(id) ON DELETE SET NULL,
    transition_in_ms    INTEGER NOT NULL DEFAULT 0,
    transition_out_ms   INTEGER NOT NULL DEFAULT 0,
    metadata_json       TEXT NOT NULL DEFAULT '{}'
);

-- 10. Telestration drawing scenes bound to a strip or media time span
CREATE TABLE IF NOT EXISTS drawing_scenes (
    id              TEXT PRIMARY KEY,
    sequence_id     TEXT REFERENCES sequences(id) ON DELETE CASCADE,
    strip_id        TEXT REFERENCES timeline_strips(id) ON DELETE CASCADE,
    media_id        TEXT REFERENCES media_assets(id) ON DELETE CASCADE,
    name            TEXT NOT NULL,
    start_ms        INTEGER NOT NULL,
    end_ms          INTEGER NOT NULL,
    turf_key_enabled INTEGER NOT NULL DEFAULT 1,
    turf_key_json   TEXT NOT NULL DEFAULT '{}',
    created_at_utc  TEXT NOT NULL,
    updated_at_utc  TEXT NOT NULL
);

-- 11. 3x3 pitch homography keyframes for Hybrid 3D / Dynamic 3D telestration
CREATE TABLE IF NOT EXISTS homography_keyframes (
    id              TEXT PRIMARY KEY,
    scene_id        TEXT NOT NULL REFERENCES drawing_scenes(id) ON DELETE CASCADE,
    time_ms         INTEGER NOT NULL,
    matrix_json     TEXT NOT NULL,
    pitch_id        TEXT NOT NULL DEFAULT 'fifa_105x68',
    confidence      REAL NOT NULL DEFAULT 1.0,
    source          TEXT NOT NULL CHECK (source IN ('manual', 'opencv_flow', 'directml_onnx'))
);

-- 12. Tracked players or ball trajectories within a drawing scene
CREATE TABLE IF NOT EXISTS tracked_entities (
    id              TEXT PRIMARY KEY,
    scene_id        TEXT NOT NULL REFERENCES drawing_scenes(id) ON DELETE CASCADE,
    entity_type     TEXT NOT NULL CHECK (entity_type IN ('player', 'ball', 'referee', 'custom')),
    label           TEXT DEFAULT '',
    team_slot       INTEGER NOT NULL DEFAULT 0,
    tracker_backend TEXT NOT NULL CHECK (tracker_backend IN ('classical_opencv', 'directml_onnx', 'manual')),
    samples_json    TEXT NOT NULL DEFAULT '[]'
);

-- 13. Telestration graphic primitives (player_ring, spotlight, arrow_path, etc.)
CREATE TABLE IF NOT EXISTS graphic_objects (
    id                  TEXT PRIMARY KEY,
    scene_id            TEXT NOT NULL REFERENCES drawing_scenes(id) ON DELETE CASCADE,
    object_type         TEXT NOT NULL CHECK (object_type IN (
                            'player_ring', 'spotlight', 'arrow_path',
                            'zone_polygon', 'ruler_measure', 'offside_line'
                        )),
    draw_mode           TEXT NOT NULL CHECK (draw_mode IN ('static', 'hybrid_3d', 'dynamic_3d')),
    tracked_entity_id   TEXT REFERENCES tracked_entities(id) ON DELETE SET NULL,
    z_order             INTEGER NOT NULL DEFAULT 0,
    start_ms            INTEGER NOT NULL,
    end_ms              INTEGER NOT NULL,
    geometry_json       TEXT NOT NULL,
    style_json          TEXT NOT NULL,
    is_visible          INTEGER NOT NULL DEFAULT 1
);

-- 14. 2D Tactical Board documents (standalone export or inserted into timeline)
CREATE TABLE IF NOT EXISTS board2d_documents (
    id              TEXT PRIMARY KEY,
    name            TEXT NOT NULL,
    blueprint_id    TEXT NOT NULL DEFAULT 'fifa_105x68',
    duration_ms     INTEGER NOT NULL DEFAULT 6000,
    fps             INTEGER NOT NULL DEFAULT 30,
    keyframes_json  TEXT NOT NULL,
    created_at_utc  TEXT NOT NULL,
    updated_at_utc  TEXT NOT NULL
);

-- 15. PDF Report Studio documents
CREATE TABLE IF NOT EXISTS pdf_reports (
    id              TEXT PRIMARY KEY,
    title           TEXT NOT NULL,
    output_language TEXT NOT NULL DEFAULT 'en',
    template_id     TEXT NOT NULL DEFAULT 'standard_tactical',
    include_stats   INTEGER NOT NULL DEFAULT 1,
    include_qr      INTEGER NOT NULL DEFAULT 1,
    sections_json   TEXT NOT NULL DEFAULT '[]',
    last_export_rel TEXT,
    created_at_utc  TEXT NOT NULL,
    updated_at_utc  TEXT NOT NULL
);
```

### 1.3 Covering Indexes

```sql
CREATE INDEX IF NOT EXISTS idx_packet_index_media_time
    ON packet_index (media_id, stream_index, time_ms, is_keyframe);

CREATE INDEX IF NOT EXISTS idx_packet_index_media_keyframe
    ON packet_index (media_id, stream_index, is_keyframe, time_ms);

CREATE INDEX IF NOT EXISTS idx_tag_buttons_board_order
    ON tag_buttons (board_id, sort_order, hotkey);

CREATE INDEX IF NOT EXISTS idx_tagged_clips_media_span
    ON tagged_clips (media_id, start_ms, end_ms, category_id);

CREATE INDEX IF NOT EXISTS idx_timeline_strips_seq_order
    ON timeline_strips (sequence_id, track_index, sort_order, timeline_start_ms);

CREATE INDEX IF NOT EXISTS idx_drawing_scenes_span
    ON drawing_scenes (sequence_id, strip_id, start_ms, end_ms);

CREATE INDEX IF NOT EXISTS idx_homography_scene_time
    ON homography_keyframes (scene_id, time_ms);

CREATE INDEX IF NOT EXISTS idx_tracked_entities_scene
    ON tracked_entities (scene_id, entity_type);

CREATE INDEX IF NOT EXISTS idx_graphic_objects_scene_z
    ON graphic_objects (scene_id, z_order, start_ms, end_ms);
```

---

## 2. Canonical JSON Schemas

All JSON files are UTF-8 (no BOM), written atomically via `<target>.tmp` + rename.

### 2.1 `./data/settings.json`

Persists Studio Settings (tabs `01` through `06`):

```json
{
  "schema_version": "1.0.0",
  "general": {
    "ui_language": "en",
    "report_language": "en",
    "single_instance": true,
    "last_project_rel": ""
  },
  "appearance": {
    "theme": "dark",
    "accent": "indigo",
    "ui_scale": 1.0
  },
  "hardware": {
    "tier_override": "auto",
    "decode_backend": "auto",
    "encode_backend": "auto",
    "ring_buffer_frames": 20
  },
  "media": {
    "auto_proxy_enabled": true,
    "proxy_height": 720,
    "proxy_trigger_height": 1080,
    "cache_dir_rel": "./data/cache/"
  },
  "tracking": {
    "default_backend": "classical_opencv",
    "enable_directml_onnx": false,
    "models_dir_rel": "./models/"
  },
  "shortcuts": {
    "active_coding_board": "pro_tactical",
    "bindings": {
      "play_pause": "Space",
      "step_back": "Left",
      "step_forward": "Right",
      "stop_frame": "H",
      "dual_screen": "F11"
    }
  },
  "window": {
    "x": 80,
    "y": 60,
    "width": 1440,
    "height": 900,
    "maximized": false,
    "dual_screen_monitor_index": 1
  }
}
```

Enumerated field constraints:
- `appearance.theme`: `"dark"` (`Sumi Graphite` `#0F1012`) | `"light"` (`Daylight Paper` `#F7F7F5`) | `"system"`
- `appearance.accent`: `"indigo"` (Replaylark default: `#5B4CE6`/`#331D8A` + `#F8B4CB` highlight) | `"orange"` | `"green"` | `"red"` | `"blue"`
- `general.ui_language` & `general.report_language`: one of `id, en, es, fr, de, it, pt, nl, ru, vi, ja, ko, zh`. Default cold-start UI and report language is `en` (English) regardless of host OS locale; release ZIPs never bundle `settings.json`.
- `hardware.tier_override`: `"auto"` | `"tier0"` | `"tier1"` | `"tier2"`
- `hardware.decode_backend`: `"auto"` | `"d3d11va"` | `"dxva2"` | `"sw"`
- `hardware.encode_backend`: `"auto"` | `"nvenc"` | `"amf"` | `"qsv"` | `"libx264"`
- `hardware.ring_buffer_frames`: integer clamped to `[16, 24]`

### 2.2 `CodingBoardTemplate` (`assets/templates/coding_boards/*.json`)

Matches `Pro_Tactical.json` and `Simple_Youth.json`:

```json
{
  "schema_version": "1.0.0",
  "id": "string (snake_case)",
  "name": "string",
  "description": "string",
  "default_lead_seconds": 4.0,
  "default_lag_seconds": 6.0,
  "categories": [
    {
      "id": "string",
      "name": "string",
      "color": "#RRGGBB",
      "events": [
        {
          "id": "string",
          "label": "string",
          "hotkey": "single uppercase key or digit",
          "mode": "toggle | lead_lag",
          "lead_seconds": 4.0,
          "lag_seconds": 6.0
        }
      ]
    }
  ]
}
```

### 2.3 `./data/user_states.json`

Extends `assets/templates/drawing_states/Default_States.json`. Keys inside `states` are locked to `player_ring`, `spotlight`, `arrow_path`, `zone_polygon`, `ruler_measure`, `offside_line`:

```json
{
  "schema_version": "1.0.0",
  "id": "user_states",
  "name": "User Drawing States",
  "description": "User-customized telestration defaults and named presets.",
  "states": {
    "player_ring": { "mode": "hybrid_3d", "stroke_color": "#F8B4CB", "fill_color": "#331D8A", "fill_opacity": 0.18, "stroke_width": 3.0, "radius_meters": 1.15, "dashed": false, "glow": true, "turf_keying": true, "fade_in_ms": 180, "fade_out_ms": 180 },
    "spotlight": { "mode": "hybrid_3d", "dim_color": "#0F1012", "dim_opacity": 0.58, "ring_color": "#FFFFFF", "ring_width": 2.5, "radius_meters": 2.2, "feather_ratio": 0.25, "turf_keying": false, "fade_in_ms": 220, "fade_out_ms": 220 },
    "arrow_path": { "mode": "hybrid_3d", "stroke_color": "#FFD166", "stroke_width": 4.0, "head_size": 12.0, "dashed": false, "curved": true, "outline_color": "#0F1012", "outline_width": 1.2, "turf_keying": true, "animate_draw_ms": 350, "fade_out_ms": 180 },
    "zone_polygon": { "mode": "dynamic_3d", "stroke_color": "#5B4CE6", "fill_color": "#5B4CE6", "fill_opacity": 0.26, "stroke_width": 2.0, "dashed": true, "turf_keying": true, "fade_in_ms": 200, "fade_out_ms": 200 },
    "ruler_measure": { "mode": "dynamic_3d", "stroke_color": "#FFFFFF", "stroke_width": 2.2, "endpoint_radius": 4.0, "unit": "meters", "decimals": 1, "badge_bg": "#0F1012", "badge_opacity": 0.82, "text_color": "#FFFFFF", "turf_keying": true },
    "offside_line": { "mode": "dynamic_3d", "stroke_color": "#E05252", "stroke_width": 2.5, "dashed": true, "dash_length": 10.0, "gap_length": 6.0, "show_vertical_drop": true, "turf_keying": true, "fade_in_ms": 150, "fade_out_ms": 150 }
  },
  "custom_presets": [
    {
      "preset_id": "string",
      "name": "string",
      "object_type": "player_ring | spotlight | arrow_path | zone_polygon | ruler_measure | offside_line",
      "style": {}
    }
  ]
}
```

### 2.4 `board2d_documents.keyframes_json`

Pitch coordinates `(x, y)` are expressed in **meters** relative to the active pitch blueprint (`FIFA_105x68` or `Futsal_40x20`, origin `(0, 0)` at top-left pitch corner):

```json
{
  "schema_version": "1.0.0",
  "blueprint_id": "fifa_105x68",
  "duration_ms": 6000,
  "fps": 30,
  "teams": [
    { "id": "home", "name": "Home", "primary_color": "#331D8A", "text_color": "#FFFFFF" },
    { "id": "away", "name": "Away", "primary_color": "#E05252", "text_color": "#FFFFFF" }
  ],
  "keyframes": [
    {
      "time_ms": 0,
      "easing": "linear | ease_in_out",
      "players": [
        { "id": "h9", "team_id": "home", "number": "9", "x": 62.5, "y": 34.0, "facing_deg": 0.0 }
      ],
      "ball": { "x": 58.0, "y": 34.0, "z": 0.0 },
      "annotations": [
        { "type": "arrow_path", "points": [[58.0, 34.0], [72.0, 26.0]], "color": "#FFD166", "dashed": false },
        { "type": "zone_polygon", "points": [[68.0, 18.0], [88.0, 18.0], [88.0, 50.0], [68.0, 50.0]], "color": "#5B4CE6", "opacity": 0.25 }
      ]
    }
  ]
}
```

### 2.5 Locale Dictionaries (`assets/locales/*.json`)

Matches `assets/locales/en.json` and `assets/locales/id.json`. Every locale file must contain:
- `meta`: `{ "code", "name", "direction": "ltr", "version": "1.0.0" }`
- `app`: `{ "name": "replaylark", "tagline", "untitled_project" }`
- `menus`: top menu bar items (`file_*`, `edit_*`, `view_*`, `help_*`)
- `workspaces`: `tagging`, `editor`, `board2d`, `report`
- `toolbar`: playback, drawing modes, telestration tools, `turf_keying`, `insert_to_timeline`, `dual_screen`, `settings`
- `settings`: `title`, `tabs` (`01_general` through `06_shortcuts`), and section keys (`general`, `appearance`, `hardware`, `media`, `tracking`, `shortcuts`)
- `common`: `ok`, `cancel`, `apply`, `close`, `save`, `reset`, `search`, `loading`, `ready`, `error`, `warning`

Fallback rule: Any missing key in a non-English locale automatically falls back to `en.json` and logs a warning to `./logs/`; raw dotted keys (e.g. `toolbar.turf_keying`) must never be rendered in the UI.

---

## 3. Sportscode / LongoMatch XML and CSV Interchange Schema

### 3.1 XML Interchange (`<ALL_INSTANCES>/<instance>`)

Times are decimal seconds (`%.3f`) from media start. UTF-8 encoded:

```xml
<?xml version="1.0" encoding="UTF-8"?>
<file>
  <ALL_INSTANCES>
    <instance>
      <ID>1</ID>
      <start>124.500</start>
      <end>134.500</end>
      <code>Shot</code>
      <label>
        <group>Category</group>
        <text>Attacking</text>
      </label>
      <label>
        <group>Team</group>
        <text>Home</text>
      </label>
      <label>
        <group>Player</group>
        <text>#9</text>
      </label>
      <free_text>Cutback finish from right half-space</free_text>
    </instance>
  </ALL_INSTANCES>
  <ROWS>
    <row>
      <code>Shot</code>
      <R>23364</R>
      <G>19532</G>
      <B>59110</B>
    </row>
  </ROWS>
</file>
```

Note: `<ROWS>` RGB channels use 16-bit Sportscode scaling (`0..65535`, i.e., `8bit * 257`). On import, missing `<ROWS>` or `<label>` nodes are tolerated safely.

### 3.2 CSV Interchange

Header row (UTF-8, RFC 4180 quoting):

```text
id,category,code,start_sec,end_sec,duration_sec,team,player,notes
```

---

## 4. 4-Pass GLSL 3.30 Core Shader Pipeline

All shaders target `#version 330 core` (2015 OpenGL 3.3 baseline) and live in `assets/shaders/`.

| Pass | Shader File(s) | Input(s) | Output FBO | Purpose |
| :--- | :--- | :--- | :--- | :--- |
| **Pass 1** | `video_yuv_to_rgb.frag` | Y / UV (NV12) or Y / U / V (YUV420P) textures | `uVideoRgbTex` (`RGBA8`) | Color-space conversion (BT.601 / BT.709 / BT.2020) and full/limited range expansion |
| **Pass 2** | `pitch_turf_key.frag` | `uVideoRgbTex` | `uTurfMaskTex` (`R8`) | Chromatic turf matte separating grass (`1.0`) from players/lines/ball (`0.0`) |
| **Pass 3** | `telestration_3d.vert`, `telestration_3d.frag`, `offside_plane.frag` | Geometry VBOs + homography / pitch params | `uTelestrationGroundTex` (`RGBA8`), `uTelestrationTopTex` (`RGBA8`) | Renders Static, Hybrid 3D, Dynamic 3D objects and vertical offside curtain planes |
| **Pass 4** | `compositor_blend.frag` | `uVideoRgbTex`, `uTurfMaskTex`, `uTelestrationGroundTex`, `uTelestrationTopTex` | Final Viewport / Dual-Screen / Export FBO | Multiplies ground telestration by turf matte, composites spotlights and screen-space overlays |

### 4.1 Locked Uniform Names

- **Pass 1 (`video_yuv_to_rgb.frag`):**
  - `uniform sampler2D uTexY;`
  - `uniform sampler2D uTexU;` (also bound to interleaved UV when `uPixelFormat == 1` NV12)
  - `uniform sampler2D uTexV;`
  - `uniform int uPixelFormat;` (`0 = YUV420P`, `1 = NV12`, `2 = RGBA_PASSTHROUGH`)
  - `uniform int uColorSpace;` (`0 = BT601`, `1 = BT709`, `2 = BT2020`)
  - `uniform int uFullRange;` (`0 = limited`, `1 = full`)
- **Pass 2 (`pitch_turf_key.frag`):**
  - `uniform sampler2D uVideoRgbTex;`
  - `uniform vec3 uTurfHueRange;` (`x = minHue`, `y = maxHue`, `z = feather`)
  - `uniform vec2 uTurfSatMinMax;`
  - `uniform vec2 uTurfValMinMax;`
  - `uniform float uKeyStrength;` (`0.0..1.0`)
- **Pass 3 (`telestration_3d.vert` / `telestration_3d.frag` / `offside_plane.frag`):**
  - `uniform mat4 uProjection;`
  - `uniform mat3 uHomography;` (pitch-to-frame 3x3 homography; identity in `Static` mode)
  - `uniform int uDrawMode;` (`0 = Static`, `1 = Hybrid3D`, `2 = Dynamic3D`)
  - `uniform vec4 uStrokeColor;`
  - `uniform vec4 uFillColor;`
  - `uniform float uStrokeWidth;`
  - `uniform float uDashLength;`
  - `uniform float uGapLength;`
  - `uniform float uOpacity;`
  - `uniform float uTimeSec;`
  - `uniform float uOffsidePitchX;` (`offside_plane.frag` only, meters along pitch length)
  - `uniform float uCurtainHeightMeters;` (`offside_plane.frag` only, default `2.2`)
- **Pass 4 (`compositor_blend.frag`):**
  - `uniform sampler2D uVideoRgbTex;`
  - `uniform sampler2D uTurfMaskTex;`
  - `uniform sampler2D uTelestrationGroundTex;`
  - `uniform sampler2D uTelestrationTopTex;`
  - `uniform int uTurfKeyEnabled;` (`0` or `1`)
  - `uniform float uSpotlightDimOpacity;`
  - `uniform vec4 uSpotlightCircle;` (`xy = center UV`, `z = radius`, `w = feather`)

---

## 5. `IPlayerTracker` Vision Interface Contract

Defined conceptually here for Phase 5 implementation under `src/vision/`. The classical OpenCV backend (`0 VRAM`) is always available and is the default on all tiers; the DirectML ONNX backend is strictly optional.

```text
Interface: IPlayerTracker
  - backend_id() -> enum { ClassicalOpenCV, DirectMLOnnx }
  - initialize(config: TrackerConfig) -> Result<void, Error>
  - reset() -> void
  - add_seed(entity_id: string, frame_bgr: FrameView, bbox_norm: RectF) -> Result<void, Error>
  - step_frame(frame_bgr: FrameView, time_ms: int64) -> vector<TrackedSample>
  - remove_entity(entity_id: string) -> void
  - vram_budget_mb() -> uint32_t   // 0 for ClassicalOpenCV
```

### Tracked Sample Contract

- `entity_id`: matches `tracked_entities.id`
- `time_ms`: presentation timestamp in milliseconds
- `bbox_norm`: `{ x, y, w, h }` normalized `[0.0, 1.0]` in video frame space
- `foot_point_norm`: `{ x, y }` bottom-center anchor used for ground rings and homography projection
- `confidence`: float `[0.0, 1.0]` (`< 0.35` flags lost track for user keyframe assist)
- **Fallback Guarantee:** If `DirectMLOnnx` fails to load `./models/*.onnx` or exceeds GPU memory, the factory logs a warning and returns `ClassicalOpenCV` (`0 VRAM`) without crashing or blocking playback.

---

## 6. Headless Self-Test CLI Flags (`runtime/ReplaylarkCore.exe`)

All self-test flags run non-interactively (no modal dialogs), emit a single-line JSON summary to stdout, log details to `./logs/`, and exit with code `0` on pass or non-zero (`1..99`) on failure.

| CLI Flag | Target Phase | What It Verifies |
| :--- | :--- | :--- |
| `--self-test-hw` | Phase 1+ | Detects GPU/CPU adapter, selects Tier 0/1/2, verifies OpenGL 3.3 Core context creation and optional DirectML availability |
| `--self-test-db` | Phase 3+ | Creates temp SQLite3 WAL DB, runs full 15-table DDL + PRAGMAs + indexes, verifies CRUD roundtrip and cascade deletes |
| `--self-test-media` | Phase 2+ | Loads FFmpeg shared DLLs from `./runtime/`, probes HW decode (`D3D11VA`/`DXVA2` -> SW fallback), builds `PacketIndex`, verifies bounded `16-24` frame ring buffer |
| `--self-test-vision` | Phase 5+ | Runs `ClassicalOpenCV` 0-VRAM tracker on synthetic frames, verifies `0 MB` extra VRAM and graceful fallback when ONNX model is absent |
| `--self-test-render` | Phase 4+ | Compiles all 4-pass GLSL 3.30 Core shaders, renders synthetic frame through turf-key + telestration + compositor FBOs, verifies non-black deterministic checksum |
| `--self-test-v2-bridge` | v2.0.0+ | Verifies Evergreen WebView2 runtime detection, `runtime/web_ui` resolution, `appVersion == "2.0.0"`, clean cold-start `ui_language == "en"`, JSON-RPC bridge round-trip across Tagging/Editor/Timeline/Board2D/Report namespaces, and `--force-child-hwnd` fallback selection |
| `--force-child-hwnd` | v2.0.0+ | Forces the 2015 PC Child-HWND OpenGL viewport fallback instead of DirectComposition (usable in both GUI launch and `--self-test-v2-bridge`) |
| `--force-cpu` | Phase 1+ | Forces Tier 0 CPU-only mode (`sw` decode, `libopenh264` encode, `classical_kcf` 0-VRAM tracking, `data-reduced-effects="true"`) |
| `--self-test-samples [path]` | Phase 8+ | Runs the 7-stage end-to-end verification pipeline (Probe/PacketIndex, Decode/Seek/RingBuffer, Thumbs/720p Proxy, SQLite/Tagging/Sportscode XML, Vision Turf/Homography/Tracking, NLE 3D Render `.mp4`+`.png`, A4 `.pdf`) across all real videos in `<master_root>/samples/` (or `[path]`). Supports `--slice-sec <2..30>` (default `5`), `--keep-artifacts <dir>`, and `--force-cpu`. Exits `0` on 100% pass (or safe `[SKIP]` when default `samples/` is absent/empty), `1` on stage failure, `2` if explicit `[path]` is missing. |
| `--demo-analyst [path]` | Phase 8+ | Runs the full Social-Media Football Analyst Workflow Simulation across all real videos in `<master_root>/samples/` (or `[path]`), writing complete IG/X-ready deliverables (`project.db`, `01_full_tactical_breakdown.mp4`, `02_board2d_tactical_pattern.mp4`, `clips/*.mp4`, `thread_images/slide_01..05.png`, dual-language A4 PDFs, Sportscode XML/CSV, and `feature_coverage_report.json`) into `<master_root>/samples/output/<video_stem>/` (or `--output-dir <dir>`). Respects `--force-cpu` to compare GPU (`D3D11VA`/`NVENC`) vs Tier 0 CPU-only (`SW`/`libopenh264`). Exits `0` on pass, `1` on stage failure, `2` if explicit `[path]` is missing. |
| `--full-breakdown [path]` | Phase 8+ | Runs the comprehensive 5-chapter broadcast match tactical breakdown scanning the full duration (`3%` to `96%`, `2.0 s` step) of each video in `<master_root>/samples/` (or `[path]`), cleanly overwriting `<output_dir>/<video_stem>/` (`--output-dir <dir>` defaults to `<master_root>/samples/output/`) with a `~75-100 s` `1280x720@60fps` broadcast montage (`01_full_tactical_breakdown.mp4`), 2 standalone animated 2D tactical boards (`02_board2d_pattern_buildup.mp4`, `03_board2d_pattern_transition.mp4`), 5 annotated chapter clips (`clips/01..05_*.mp4`), 8 high-resolution PNG slides (`thread_images/slide_01..08_*.png`), dual-language 8-slide A4 PDFs (`report_dark_brief_id.pdf`, `report_light_print_en.pdf`), 12-moment `sportscode_tags.xml`/`tagged_clips.csv`, portable `project.db`, and `feature_coverage_report.json`. Supports `--force-cpu`. Exits `0` on pass, `1` on stage failure, `2` if explicit `[path]` is missing. |
| `--full-game <file_or_pattern>` | Phase 8+ | Runs the Detailed Full-Game Tactical Analysis engineered for full-length ~90-minute match recordings (e.g., `--full-game "sample 3"`, supporting case-insensitive stem/filename lookup inside `<master_root>/samples/`). Uses streaming 2-second RMS audio peak scanning (zero full-file audio/proxy buffering, Peak RAM `< 850 MB`), coarse-to-fine `1st Half` / `Half-Time` / `2nd Half` auto-segmentation (skipping studio/commercial breaks), 3-point continuity validation across 8 chronological match periods (`00'-12'`..`82'-90+'`), shared `OnnxDetectorTracker` + `ByteTracker` (with 0-VRAM `ClassicalTracker` fallback), and cleanly resets only `<output_dir>/<video_stem>/` (`--output-dir <dir>` defaults to `<master_root>/samples/output/`) to emit `01_full_game_tactical_breakdown.mp4` (`~135-175 s`, `1280x720@60fps`), `02_board2d_h1_pattern.mp4`, `03_board2d_h2_adjustment.mp4`, 8 chapter clips (`clips/01_h1_buildup.mp4`..`08_h2_finalthird.mp4`), 10 slides (`thread_images/slide_01..10_*.png`), 24 chronological tags in `project.db`/`sportscode_tags.xml`/`tagged_clips.csv`, dual-language 10-slide A4 PDFs (`report_dark_brief_id.pdf`, `report_light_print_en.pdf`), and `full_match_analysis.json`. Supports `--force-cpu`. Exits `0` on pass, `1` on stage failure, `2` if target pattern matches no video. |

### Standard JSON Stdout Format

```json
{
  "test": "self-test-hw",
  "status": "pass",
  "tier": 1,
  "duration_ms": 142,
  "details": {}
}
```
