#pragma once

#include "core/HardwareCapabilities.hpp"
#include "core/PortablePaths.hpp"
#include "core/Types.hpp"

#include <filesystem>

namespace replaylark {

// Generates a 100% original MIT synthetic 15-second 1280x720@30fps broadcast football clip
// (assets/demo/replaylark_demo_pitch.mp4 <= 3.5 MB) plus exact pre-computed 3D pitch homography,
// HSV turf keying thresholds, 4 sample tagged clips, and a starter 3D tactical scene
// (assets/demo/demo_preset.json).
class DemoAssetGenerator {
public:
    static constexpr int kWidth = 1280;
    static constexpr int kHeight = 720;
    static constexpr int kFps = 30;
    static constexpr int kDurationSec = 15;
    static constexpr int kTotalFrames = kFps * kDurationSec;

    static Result<std::filesystem::path> generate(
        const PortablePaths& paths,
        const HardwareCapabilities& hw
    );
};

} // namespace replaylark
