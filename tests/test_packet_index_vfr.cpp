#include "core/HardwareCapabilities.hpp"
#include "data/ProjectDatabase.hpp"
#include "media/FrameRingBuffer.hpp"
#include "media/MediaProbe.hpp"
#include "media/PacketIndex.hpp"
#include "media/VideoDecoder.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace replaylark::media {
namespace {

std::filesystem::path makeTempTestDir(const std::wstring& suffix) {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / (L"replaylark_test_vfr_" + suffix);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

TEST(PacketIndexVfrTest, VfrLookupAndPtsSorting) {
    // Non-uniform VFR timestamps deliberately supplied out of presentation order (simulating B-frames).
    std::vector<PacketIndexEntry> raw = {
        {0, 0,    0,    0,    100, true},
        {0, 95,   30,   95,   400, false},
        {0, 25,   25,   25,   200, false},
        {0, 60,   50,   60,   300, false},
        {0, 150,  150,  150,  500, true},
        {0, 175,  175,  175,  600, false},
        {0, 240,  200,  240,  700, false},
        {0, 310,  310,  310,  800, true},
    };

    auto idx_res = PacketIndex::buildFromEntries(raw, 0, 1, 1000);
    ASSERT_TRUE(idx_res.ok()) << idx_res.error().message;
    const PacketIndex& idx = idx_res.value();

    EXPECT_EQ(idx.size(), 8u);
    EXPECT_TRUE(idx.isVfr());

    // Verify strictly sorted PTS and sequential frame_index 0..7.
    for (size_t i = 0; i < idx.size(); ++i) {
        EXPECT_EQ(idx.entry(static_cast<int64_t>(i)).frame_index, static_cast<int64_t>(i));
        if (i > 0) {
            EXPECT_GT(
                idx.entry(static_cast<int64_t>(i)).pts_ticks,
                idx.entry(static_cast<int64_t>(i - 1)).pts_ticks
            );
        }
    }

    // Exact timestamp roundtrip.
    for (int64_t i = 0; i < static_cast<int64_t>(idx.size()); ++i) {
        const TimecodeMs t = idx.timeMsForFrame(i);
        EXPECT_EQ(idx.frameForTimeMs(t), i);
    }

    // Intermediate VFR timestamps map to the active frame (greatest time_ms <= ms).
    EXPECT_EQ(idx.frameForTimeMs(-50), 0);
    EXPECT_EQ(idx.frameForTimeMs(24), 0);
    EXPECT_EQ(idx.frameForTimeMs(25), 1);
    EXPECT_EQ(idx.frameForTimeMs(59), 1);
    EXPECT_EQ(idx.frameForTimeMs(60), 2);
    EXPECT_EQ(idx.frameForTimeMs(149), 3);
    EXPECT_EQ(idx.frameForTimeMs(150), 4);
    EXPECT_EQ(idx.frameForTimeMs(9999), 7);
}

TEST(PacketIndexVfrTest, NearestKeyframeRewind) {
    // Keyframes at indices 0, 4, 7.
    std::vector<PacketIndexEntry> raw = {
        {0, 0,   0,   0,   0, true},
        {1, 33,  33,  33,  0, false},
        {2, 66,  66,  66,  0, false},
        {3, 100, 100, 100, 0, false},
        {4, 140, 140, 140, 0, true},
        {5, 190, 190, 190, 0, false},
        {6, 220, 220, 220, 0, false},
        {7, 260, 260, 260, 0, true},
        {8, 300, 300, 300, 0, false},
    };

    auto idx_res = PacketIndex::buildFromEntries(raw, 0, 1, 1000);
    ASSERT_TRUE(idx_res.ok());
    const PacketIndex& idx = idx_res.value();

    EXPECT_EQ(idx.nearestKeyframeBefore(0), 0);
    EXPECT_EQ(idx.nearestKeyframeBefore(1), 0);
    EXPECT_EQ(idx.nearestKeyframeBefore(3), 0);
    EXPECT_EQ(idx.nearestKeyframeBefore(4), 4);
    EXPECT_EQ(idx.nearestKeyframeBefore(6), 4);
    EXPECT_EQ(idx.nearestKeyframeBefore(7), 7);
    EXPECT_EQ(idx.nearestKeyframeBefore(8), 7);
    EXPECT_EQ(idx.nearestKeyframeBefore(99), 7);
}

TEST(PacketIndexVfrTest, SqlitePersistenceRoundtrip) {
    const std::filesystem::path dir = makeTempTestDir(L"sqlite_roundtrip");

    ProjectDatabase db;
    ASSERT_TRUE(db.open(dir).ok());
    ASSERT_TRUE(db.createProject("proj_vfr", "VFR Persistence Test").ok());

    MediaAssetRow asset;
    asset.id = "media_vfr_1";
    asset.display_name = "Match VFR";
    asset.relative_path = "./match.mp4";
    asset.container_format = "mp4";
    asset.video_codec = "h264";
    asset.width = 1920;
    asset.height = 1080;
    asset.fps_num = 30;
    asset.fps_den = 1;
    asset.is_vfr = true;
    asset.duration_ms = 500;
    asset.file_size_bytes = 12345;
    ASSERT_TRUE(db.insertMediaAsset(asset).ok());

    std::vector<PacketIndexEntry> entries;
    int64_t t = 0;
    for (int i = 0; i < 30; ++i) {
        PacketIndexEntry e;
        e.pts_ticks = t;
        e.dts_ticks = t;
        e.time_ms = t;
        e.byte_offset = i * 2048;
        e.is_keyframe = (i % 10 == 0);
        entries.push_back(e);
        t += (i % 2 == 0) ? 20 : 50; // VFR alternating intervals
    }

    auto built = PacketIndex::buildFromEntries(entries, 0, 1, 1000);
    ASSERT_TRUE(built.ok());
    ASSERT_TRUE(built.value().saveToDatabase(db, asset.id).ok());

    auto loaded = PacketIndex::loadFromDatabase(db, asset.id, 0, 1, 1000);
    ASSERT_TRUE(loaded.ok()) << loaded.error().message;
    EXPECT_EQ(loaded.value().size(), built.value().size());
    EXPECT_TRUE(loaded.value().isVfr());
    EXPECT_EQ(loaded.value().nearestKeyframeBefore(17), 10);
    EXPECT_EQ(loaded.value().timeMsForFrame(15), built.value().timeMsForFrame(15));

    db.close();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

TEST(PacketIndexVfrTest, FrameRingBufferBoundsAndLruEviction) {
    // Clamps requested capacity below 16 up to 16, and above 24 down to 24.
    FrameRingBuffer rb_low(4);
    EXPECT_EQ(rb_low.maxFrames(), FrameRingBuffer::kMinFrames);
    FrameRingBuffer rb_high(100);
    EXPECT_EQ(rb_high.maxFrames(), FrameRingBuffer::kMaxFrames);

    // Byte ceiling test with 16 frame cap and 10 KB byte cap.
    FrameRingBuffer rb(16, 10 * 1024);
    for (int64_t i = 0; i < 20; ++i) {
        auto frame = std::make_shared<DecodedVideoFrame>();
        frame->frame_index = i;
        frame->time_ms = i * 33;
        frame->width = 32;
        frame->height = 32;
        frame->plane_y.assign(1024, static_cast<uint8_t>(i));
        frame->plane_u.assign(512, 128);
        frame->plane_v.assign(512, 128); // Total = 2048 bytes per frame -> max 5 frames in 10 KB.
        ASSERT_TRUE(rb.put(frame));
        EXPECT_LE(rb.frameCount(), rb.maxFrames());
        EXPECT_LE(rb.memoryBytes(), 10u * 1024u);
    }

    EXPECT_EQ(rb.frameCount(), 5u);
    EXPECT_TRUE(rb.contains(19));
    EXPECT_TRUE(rb.contains(15));
    EXPECT_FALSE(rb.contains(14));
}

TEST(PacketIndexVfrTest, CorruptAndMissingFileResilience) {
    const std::filesystem::path dir = makeTempTestDir(L"corrupt");
    const std::filesystem::path missing_path = dir / L"does_not_exist.mp4";
    const std::filesystem::path zero_path = dir / L"zero_bytes.mp4";
    const std::filesystem::path garbage_path = dir / L"corrupt_header.mp4";

    {
        std::ofstream zf(zero_path, std::ios::binary);
    }
    {
        std::ofstream gf(garbage_path, std::ios::binary);
        const char junk[] = "NOT_A_VALID_MP4_HEADER_1234567890";
        gf.write(junk, sizeof(junk));
    }

    const HardwareCapabilities hw = HardwareProbe::detect();

    EXPECT_FALSE(MediaProbe::probe(missing_path).ok());
    EXPECT_FALSE(MediaProbe::probe(zero_path).ok());
    EXPECT_FALSE(MediaProbe::probe(garbage_path).ok());

    EXPECT_FALSE(PacketIndex::buildFromFile(missing_path).ok());
    EXPECT_FALSE(PacketIndex::buildFromFile(zero_path).ok());
    EXPECT_FALSE(PacketIndex::buildFromFile(garbage_path).ok());

    VideoDecoder dec;
    EXPECT_FALSE(dec.open(zero_path, hw, "auto", 16).ok());
    EXPECT_FALSE(dec.open(garbage_path, hw, "auto", 16).ok());
    EXPECT_FALSE(dec.isOpen());

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

} // namespace
} // namespace replaylark::media
