#pragma once

#include "board2d/BoardAnimator.hpp"
#include "board2d/BoardDocument.hpp"
#include "core/HardwareCapabilities.hpp"
#include "core/Types.hpp"
#include "timeline/SequenceModel.hpp"
#include "timeline/TimelineOperations.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace replaylark::board2d {

class BoardExporter {
public:
    // Inserts a strip_type = 'board2d' strip onto Track 0 via CommandStack.
    // Returns the created strip ID.
    static Result<std::string> insertIntoTimeline(
        const BoardDocument& doc,
        timeline::SequenceModel& sequence_model,
        timeline::TimelineOperations& timeline_ops,
        TimecodeMs insert_ms
    );

    // Evaluates doc at time_ms and renders RGBA8 frame buffer (width * height * 4 bytes).
    static Result<void> renderFrameToRgba(
        const BoardDocument& doc,
        TimecodeMs time_ms,
        int width,
        int height,
        std::vector<uint8_t>& out_rgba,
        bool show_caption = true
    );

    // Exports full animated 2D board sequence to MP4 via VideoEncoder
    // (LGPL NVENC/AMF/QSV/libopenh264 fallback, atomic .tmp rename).
    static Result<void> exportToMp4(
        const BoardDocument& doc,
        const std::filesystem::path& out_path,
        int width = 1280,
        int height = 720,
        int fps = 30,
        const HardwareCapabilities& hw_caps = {},
        const std::string& preferred_encoder = "auto"
    );

    // Exports a single keyframe step snapshot to crisp PNG (atomic .tmp rename).
    static Result<void> exportKeyframeToPng(
        const BoardDocument& doc,
        size_t step_index,
        const std::filesystem::path& out_path,
        int width = 1920,
        int height = 1080
    );
};

} // namespace replaylark::board2d
