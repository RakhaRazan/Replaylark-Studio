#pragma once

#include "board2d/BoardDocument.hpp"
#include "core/Types.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace replaylark::board2d {

struct BoardPitchRect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 100.0f;
    float h = 65.0f;
    float pitch_length_m = 105.0f;
    float pitch_width_m = 68.0f;
    PitchOrientation orientation = PitchOrientation::Horizontal;

    Vec2 pitchToPixel(Vec2 pitch_m) const noexcept;
    Vec2 pixelToPitch(Vec2 pixel_pos) const noexcept;
    float metersToPixels(float meters) const noexcept;
};

struct BoardFrameState {
    PitchMode pitch_mode = PitchMode::Full11v11;
    PitchOrientation orientation = PitchOrientation::Horizontal;
    float pitch_length_m = 105.0f;
    float pitch_width_m = 68.0f;

    std::string home_color_hex = "#331D8A";
    std::string home_text_hex = "#FFFFFF";
    std::string away_color_hex = "#E05252";
    std::string away_text_hex = "#FFFFFF";

    BoardBallState ball;
    std::vector<BoardPlayerToken> players;
    std::vector<BoardAnnotation> annotations;
    std::string caption;

    size_t active_step_index = 0;
    float step_progress = 0.0f;
};

class BoardAnimator {
public:
    // Evaluates quadratic Bezier B(t) = (1-t)^2*p0 + 2(1-t)t*ctrl + t^2*p1.
    static Vec2 evaluateQuadraticBezier(Vec2 p0, Vec2 ctrl, Vec2 p1, float t) noexcept;

    // Computes aspect-preserved pitch rectangle inside a canvas of (canvas_x, canvas_y, canvas_w, canvas_h).
    static BoardPitchRect computePitchRect(
        float canvas_x,
        float canvas_y,
        float canvas_w,
        float canvas_h,
        float pitch_length_m,
        float pitch_width_m,
        PitchOrientation orientation,
        float padding_px = 24.0f
    ) noexcept;

    // Evaluates smooth interpolated BoardFrameState at time_ms in [0 .. doc.totalDurationMs()].
    static BoardFrameState evaluateAt(const BoardDocument& doc, TimecodeMs time_ms);

    // Evaluates exact snapshot of a specific keyframe step.
    static BoardFrameState evaluateStep(const BoardDocument& doc, size_t step_index);

    // Renders BoardFrameState into a top-down RGBA8 buffer (width * height * 4 bytes) using
    // CPU anti-aliased OpenCV vector drawing (0 MB extra VRAM, safe on Tier 0 hardware).
    static Result<void> renderFrameToRgba(
        const BoardFrameState& state,
        int width,
        int height,
        std::vector<uint8_t>& out_rgba,
        bool show_caption = true
    );
};

} // namespace replaylark::board2d
