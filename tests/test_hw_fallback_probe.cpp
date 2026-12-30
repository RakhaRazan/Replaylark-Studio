// Replaylark Phase 8, Step 8.1 - Hardware Fallback, Path Hygiene & Corrupt-Input Stress Tests
// Covers Audit Gates A2 (Bounded Memory), A4 (Read-Only Fallback & Unicode/NTFS), A5 (Corrupt Media)

#include "board2d/BoardAnimator.hpp"
#include "board2d/BoardDocument.hpp"
#include "core/HardwareCapabilities.hpp"
#include "core/PortablePaths.hpp"
#include "core/SettingsManager.hpp"
#include "data/XmlInterchange.hpp"
#include "media/FrameRingBuffer.hpp"
#include "media/MediaProbe.hpp"
#include "media/PacketIndex.hpp"
#include "media/VideoDecoder.hpp"
#include "render/VideoEncoder.hpp"
#include "report/PdfReportWriter.hpp"
#include "report/ReportDataAggregator.hpp"
#include "vision/ClassicalTracker.hpp"
#include "vision/OnnxDetectorTracker.hpp"

#include <gtest/gtest.h>
#include <opencv2/imgproc.hpp>

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace replaylark;

class TempTestDir {
public:
    explicit TempTestDir(const std::wstring& prefix) {
        const std::filesystem::path base = std::filesystem::temp_directory_path();
        path_ = base / (prefix + L"_" + std::to_wstring(::GetCurrentProcessId()));
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
        std::filesystem::create_directories(path_, ec);
    }

    ~TempTestDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

HardwareCapabilities makeTier0CpuCaps() {
    HardwareCapabilities caps;
    caps.selected_gpu.name = "Microsoft Basic Render Driver";
    caps.selected_gpu.vendor = GpuVendor::Microsoft;
    caps.selected_gpu.is_software = true;
    caps.selected_gpu.dedicated_vram_mb = 0;
    caps.cpu_physical_cores = 2;
    caps.cpu_logical_cores = 4;
    caps.total_ram_mb = 8192;
    caps.available_ram_mb = 4096;
    caps.tier = HardwareTier::Tier0_LegacyCpu;
    caps.defaults = HardwareProbe::buildDefaults(caps.tier, caps.selected_gpu.vendor);
    return caps;
}

Result<void> encodeSyntheticBoardMp4(
    const std::filesystem::path& out_path,
    const HardwareCapabilities& caps,
    int width,
    int height,
    int frame_count
) {
    board2d::BoardDocument doc = board2d::BoardDocument::createDefault();

    render::VideoEncoderConfig enc_cfg;
    enc_cfg.output_path = out_path;
    enc_cfg.width = width;
    enc_cfg.height = height;
    enc_cfg.fps_num = 25;
    enc_cfg.fps_den = 1;
    enc_cfg.video_bitrate_bps = 800000;
    enc_cfg.container = render::VideoContainer::Mp4;
    enc_cfg.codec_pref = render::VideoCodecPreference::H264;
    enc_cfg.preferred_encoder = "openh264";
    enc_cfg.include_audio = false;
    enc_cfg.hw_caps = caps;

    render::VideoEncoder encoder;
    auto open_res = encoder.open(enc_cfg);
    if (!open_res.ok()) {
        return open_res;
    }

    std::vector<uint8_t> rgba;
    for (int i = 0; i < frame_count; ++i) {
        const TimecodeMs t_ms = static_cast<TimecodeMs>(i) * 40;
        const board2d::BoardFrameState st = board2d::BoardAnimator::evaluateAt(doc, t_ms);
        auto ren_res = board2d::BoardAnimator::renderFrameToRgba(st, width, height, rgba, true);
        if (!ren_res.ok()) {
            encoder.abort();
            return ren_res;
        }
        auto push_res = encoder.pushVideoFrameRgba(rgba.data(), width * 4, i);
        if (!push_res.ok()) {
            encoder.abort();
            return push_res;
        }
    }

    return encoder.finalize();
}

} // namespace

// ---------------------------------------------------------------------------
// 1. Tier 0 / CPU-Only Simulation (2015 Baseline Fallback)
// ---------------------------------------------------------------------------
TEST(HwFallbackProbe, Tier0CpuOnlyFullPipeline) {
    TempTestDir tmp(L"replaylark_test_tier0");
    const HardwareCapabilities tier0 = makeTier0CpuCaps();

    EXPECT_EQ(tier0.tier, HardwareTier::Tier0_LegacyCpu);
    EXPECT_EQ(tier0.defaults.decoder_mode, "sw");
    EXPECT_EQ(tier0.defaults.ring_buffer_frames, 16);

    // 1a. BoardAnimator + VideoEncoder (forced openh264 CPU path)
    const std::filesystem::path mp4_path = tmp.path() / L"tier0_board_clip.mp4";
    const auto enc_res = encodeSyntheticBoardMp4(mp4_path, tier0, 320, 180, 20);
    ASSERT_TRUE(enc_res.ok()) << enc_res.error().message;
    ASSERT_TRUE(std::filesystem::exists(mp4_path));
    EXPECT_GT(std::filesystem::file_size(mp4_path), 0u);

    // 1b. VideoDecoder forced software decode with bounded 16-frame ring buffer
    media::VideoDecoder decoder;
    const auto dec_open = decoder.open(mp4_path, tier0, "software", 16);
    ASSERT_TRUE(dec_open.ok()) << dec_open.error().message;
    EXPECT_EQ(decoder.activeDecoderBackend(), media::DecoderBackend::Software);
    EXPECT_LE(decoder.ringBufferCapacity(), 16u);

    const auto f0 = decoder.seekToFrame(0);
    ASSERT_TRUE(f0.ok()) << f0.error().message;
    ASSERT_NE(f0.value(), nullptr);
    EXPECT_EQ(f0.value()->width, 320);
    EXPECT_EQ(f0.value()->height, 180);

    const auto f_mid = decoder.seekToFrame(10);
    ASSERT_TRUE(f_mid.ok()) << f_mid.error().message;
    EXPECT_LE(decoder.bufferMemoryBytes(), media::FrameRingBuffer::kHardMaxBytes);
    decoder.close();

    // 1c. ClassicalTracker (classical_kcf, 0 MB VRAM)
    vision::ClassicalTracker tracker(vision::ClassicalTrackerAlgorithm::KCF);
    EXPECT_EQ(tracker.vramEstimateMb(), 0u);

    cv::Mat frame1(240, 320, CV_8UC3, cv::Scalar(40, 120, 40));
    cv::rectangle(frame1, cv::Rect(100, 90, 28, 52), cv::Scalar(220, 50, 50), cv::FILLED);
    cv::circle(frame1, cv::Point(114, 98), 7, cv::Scalar(230, 210, 190), cv::FILLED);

    const auto init_res = tracker.init(frame1, RectF{98.0f, 88.0f, 32.0f, 56.0f});
    ASSERT_TRUE(init_res.ok()) << init_res.error().message;

    cv::Mat frame2(240, 320, CV_8UC3, cv::Scalar(40, 120, 40));
    cv::rectangle(frame2, cv::Rect(106, 92, 28, 52), cv::Scalar(220, 50, 50), cv::FILLED);
    cv::circle(frame2, cv::Point(120, 100), 7, cv::Scalar(230, 210, 190), cv::FILLED);

    RectF tracked_box{};
    float conf = 0.0f;
    const bool updated = tracker.update(frame2, tracked_box, conf);
    EXPECT_TRUE(updated);
    EXPECT_GT(tracked_box.w, 10.0f);
    EXPECT_GT(tracked_box.h, 10.0f);
    EXPECT_EQ(tracker.vramEstimateMb(), 0u);

    // 1d. PdfReportWriter on CPU-only Tier 0
    board2d::BoardDocument bdoc = board2d::BoardDocument::createDefault();
    report::ReportDataModel model;
    model.match.title = "Tier 0 CPU Fallback Match";
    model.match.home_team = "Home FC";
    model.match.away_team = "Away United";
    model.match.match_date = "2026-12-30";
    model.match.total_clips = 1;
    model.match.total_duration_ms = 800;
    model.phase_counts["Attack"] = 1;
    model.tag_counts["Counter Press"] = 1;
    model.positive_count = 1;
    model.board2d_docs[bdoc.id] = bdoc;

    report::ReportItem item;
    item.id = "item_t0_1";
    item.kind = report::ReportItemKind::Board2dKeyframe;
    item.title = "Counter Press";
    item.category = "Attack";
    item.sentiment_flag = SentimentFlag::Positive;
    item.timestamp_label = "00:00";
    item.notes = "Tier 0 CPU fallback verification";
    item.optional_qr_url = "https://replaylark.local/clip/t0";
    item.board2d_doc_id = bdoc.id;
    item.board2d_step_index = 0;
    model.items.push_back(item);

    report::PdfReportConfig pdf_cfg;
    pdf_cfg.output_language = "en";
    pdf_cfg.template_id = "minimalist_light";
    pdf_cfg.layout = report::StoryboardLayout::TwoPerPage;
    pdf_cfg.include_summary_charts = true;
    pdf_cfg.include_timestamps = true;
    pdf_cfg.include_qr = true;
    pdf_cfg.assets_dir = std::filesystem::path(L"assets");
    pdf_cfg.locales_dir = std::filesystem::path(L"assets") / L"locales";
    pdf_cfg.project_dir = tmp.path();

    const std::filesystem::path pdf_path = tmp.path() / L"tier0_report.pdf";
    const auto pdf_res = report::PdfReportWriter::generatePdf(model, pdf_cfg, pdf_path, nullptr);
    ASSERT_TRUE(pdf_res.ok()) << pdf_res.error().message;
    EXPECT_GE(pdf_res.value().page_count, 1);
    EXPECT_GT(pdf_res.value().file_size_bytes, 1024u);
}

// ---------------------------------------------------------------------------
// 2. Read-Only Folder Fallback (Audit Gate A4)
// ---------------------------------------------------------------------------
TEST(HwFallbackProbe, ReadOnlyFolderFallsBackToLocalAppData) {
    TempTestDir tmp(L"replaylark_test_ro");

    // Simulate a non-writable portable root by blocking <root>/data directory creation
    // with a regular file named "data" (deterministic without requiring admin ACLs).
    const std::filesystem::path fake_master = tmp.path() / L"locked_portable";
    std::filesystem::create_directories(fake_master);
    {
        std::ofstream blocker(fake_master / L"data", std::ios::binary);
        blocker << "read-only-blocker";
    }

    PortablePaths paths;
    const auto init_res = paths.initialize(fake_master);
    ASSERT_TRUE(init_res.ok()) << init_res.error().message;
    EXPECT_FALSE(paths.isPortable());
    EXPECT_EQ(paths.storageMode(), StorageMode::LocalAppDataFallback);

    const std::string writable_utf8 = PortablePaths::wideToUtf8(paths.writableRoot().wstring());
    EXPECT_NE(writable_utf8.find("Replaylark"), std::string::npos);

    // Atomically write and reload settings JSON inside the fallback directory (using a unique
    // probe filename so we never overwrite a user's real settings.json).
    const std::filesystem::path probe_settings =
        paths.dataDir() / (L"settings_fallback_probe_" + std::to_wstring(::GetCurrentProcessId()) + L".json");

    SettingsManager sm;
    sm.mutableSettings().ui_language = "en";
    sm.mutableSettings().decode_backend = "sw";
    sm.mutableSettings().ring_buffer_frames = 16;

    const auto save_res = sm.save(probe_settings);
    ASSERT_TRUE(save_res.ok()) << save_res.error().message;

    SettingsManager sm_reloaded;
    const auto load_res = sm_reloaded.load(probe_settings);
    ASSERT_TRUE(load_res.ok()) << load_res.error().message;
    EXPECT_EQ(sm_reloaded.settings().ui_language, "en");
    EXPECT_EQ(sm_reloaded.settings().decode_backend, "sw");
    EXPECT_EQ(sm_reloaded.settings().ring_buffer_frames, 16);

    std::error_code ec;
    std::filesystem::remove(probe_settings, ec);
    EXPECT_FALSE(std::filesystem::exists(probe_settings, ec));
}

// ---------------------------------------------------------------------------
// 3. Unicode & NTFS Filename Safety (Audit Gate A4)
// ---------------------------------------------------------------------------
TEST(HwFallbackProbe, UnicodePathsAndHostileNtfsSanitization) {
    TempTestDir tmp(L"replaylark_test_unicode");
    const HardwareCapabilities tier0 = makeTier0CpuCaps();

    // 3a. Open/save real media file with Unicode characters: Pertandingan_日本語_2026.mp4
    const std::wstring unicode_name = PortablePaths::utf8ToWide("Pertandingan_\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E_2026.mp4");
    const std::filesystem::path unicode_mp4 = tmp.path() / unicode_name;

    const auto enc_res = encodeSyntheticBoardMp4(unicode_mp4, tier0, 320, 180, 10);
    ASSERT_TRUE(enc_res.ok()) << enc_res.error().message;
    ASSERT_TRUE(std::filesystem::exists(unicode_mp4));

    const auto probe_res = media::MediaProbe::probe(unicode_mp4);
    ASSERT_TRUE(probe_res.ok()) << probe_res.error().message;
    EXPECT_EQ(probe_res.value().width, 320);
    EXPECT_EQ(probe_res.value().height, 180);

    media::VideoDecoder dec;
    const auto open_res = dec.open(unicode_mp4, tier0, "software", 16);
    ASSERT_TRUE(open_res.ok()) << open_res.error().message;
    const auto f0 = dec.seekToFrame(0);
    ASSERT_TRUE(f0.ok()) << f0.error().message;
    dec.close();

    // 3b. Hostile NTFS filename sanitization (path traversal, reserved device names, illegal chars)
    const std::string hostile1 = PortablePaths::sanitizeNtfsFilenameUtf8("../../CON.mp4");
    const std::string hostile2 = PortablePaths::sanitizeNtfsFilenameUtf8("a:b*c?.pdf");
    const std::string hostile3 = PortablePaths::sanitizeNtfsFilenameUtf8("CON.mp4");
    const std::string hostile4 = PortablePaths::sanitizeNtfsFilenameUtf8("NUL");
    const std::string hostile5 = PortablePaths::sanitizeNtfsFilenameUtf8("LPT1.xml");

    EXPECT_EQ(hostile1.find(".."), std::string::npos);
    EXPECT_EQ(hostile1.find('/'), std::string::npos);
    EXPECT_EQ(hostile1.find('\\'), std::string::npos);

    EXPECT_EQ(hostile2.find(':'), std::string::npos);
    EXPECT_EQ(hostile2.find('*'), std::string::npos);
    EXPECT_EQ(hostile2.find('?'), std::string::npos);
    EXPECT_NE(hostile2.find(".pdf"), std::string::npos);

    EXPECT_EQ(hostile3, "_CON.mp4");
    EXPECT_EQ(hostile4, "_NUL");
    EXPECT_EQ(hostile5, "_LPT1.xml");
}

// ---------------------------------------------------------------------------
// 4. Corrupt & Edge-Case Media Resilience (Audit Gate A5)
// ---------------------------------------------------------------------------
TEST(HwFallbackProbe, CorruptInputsReturnTypedErrorsZeroCrash) {
    TempTestDir tmp(L"replaylark_test_corrupt");
    const HardwareCapabilities tier0 = makeTier0CpuCaps();

    // 0-byte MP4
    const std::filesystem::path zero_mp4 = tmp.path() / L"empty_zero.mp4";
    {
        std::ofstream ofs(zero_mp4, std::ios::binary);
    }

    // Truncated / corrupt MP4 header
    const std::filesystem::path trunc_mp4 = tmp.path() / L"truncated_header.mp4";
    {
        std::ofstream ofs(trunc_mp4, std::ios::binary);
        const char junk[] = "\x00\x00\x00\x18" "ftypisom\x00\x00\x02\x00" "corrupt_moov";
        ofs.write(junk, sizeof(junk) - 1);
    }

    // Malformed XML
    const std::filesystem::path bad_xml = tmp.path() / L"malformed.xml";
    {
        std::ofstream ofs(bad_xml, std::ios::binary);
        ofs << "<file><ALL_INSTANCES><instance><ID>42<start>not_a_number";
    }

    // Malformed JSON
    const std::filesystem::path bad_json = tmp.path() / L"malformed_settings.json";
    {
        std::ofstream ofs(bad_json, std::ios::binary);
        ofs << "{ \"schema_version\": \"1.0.0\", \"general\": [broken ";
    }

    // Missing ONNX model
    const std::filesystem::path missing_onnx = tmp.path() / L"does_not_exist_yolo.onnx";

    // MediaProbe
    const auto p_zero = media::MediaProbe::probe(zero_mp4);
    EXPECT_FALSE(p_zero.ok());
    EXPECT_NE(p_zero.error().code, ErrorCode::Ok);

    const auto p_trunc = media::MediaProbe::probe(trunc_mp4);
    EXPECT_FALSE(p_trunc.ok());
    EXPECT_NE(p_trunc.error().code, ErrorCode::Ok);

    // PacketIndex
    const auto idx_zero = media::PacketIndex::buildFromFile(zero_mp4);
    EXPECT_FALSE(idx_zero.ok());
    EXPECT_NE(idx_zero.error().code, ErrorCode::Ok);

    const auto idx_trunc = media::PacketIndex::buildFromFile(trunc_mp4);
    EXPECT_FALSE(idx_trunc.ok());
    EXPECT_NE(idx_trunc.error().code, ErrorCode::Ok);

    // VideoDecoder
    media::VideoDecoder dec;
    const auto dec_zero = dec.open(zero_mp4, tier0, "software", 16);
    EXPECT_FALSE(dec_zero.ok());
    EXPECT_NE(dec_zero.error().code, ErrorCode::Ok);

    const auto dec_trunc = dec.open(trunc_mp4, tier0, "software", 16);
    EXPECT_FALSE(dec_trunc.ok());
    EXPECT_NE(dec_trunc.error().code, ErrorCode::Ok);

    // XmlInterchange (missing file + malformed XML)
    const auto xml_missing = XmlInterchange::importSportscodeXml(tmp.path() / L"missing.xml");
    EXPECT_FALSE(xml_missing.ok());
    EXPECT_NE(xml_missing.error().code, ErrorCode::Ok);

    const auto xml_bad = XmlInterchange::importSportscodeXml(bad_xml);
    // Either returns a typed error or safely yields 0 clips without throwing/crashing.
    if (xml_bad.ok()) {
        EXPECT_TRUE(xml_bad.value().empty());
    } else {
        EXPECT_NE(xml_bad.error().code, ErrorCode::Ok);
    }

    // SettingsManager malformed JSON
    SettingsManager sm;
    const auto json_res = sm.load(bad_json);
    EXPECT_FALSE(json_res.ok());
    EXPECT_EQ(json_res.error().code, ErrorCode::ParseError);

    // OnnxDetectorTracker missing .onnx file
    vision::OnnxDetectorTracker onnx;
    const auto onnx_res = onnx.loadModel(missing_onnx);
    EXPECT_FALSE(onnx_res.ok());
    EXPECT_EQ(onnx_res.error().code, ErrorCode::ModelNotFound);
    EXPECT_FALSE(onnx.isModelLoaded());
}

// ---------------------------------------------------------------------------
// 5. Bounded Memory Ceiling under 100 Rapid Random Seeks (Audit Gate A2)
// ---------------------------------------------------------------------------
TEST(HwFallbackProbe, FrameRingBufferStrictMemoryCapUnder100Seeks) {
    // 1080p YUV420P frame = 1920*1080*1.5 = 3,110,400 bytes (~2.97 MB).
    constexpr int kW = 1920;
    constexpr int kH = 1080;
    constexpr size_t kFrameCap = 16;
    constexpr size_t kByteCap = 32ull * 1024ull * 1024ull; // 32 MB tight cap (strictly <= 256 MB)

    media::FrameRingBuffer ring(kFrameCap, kByteCap);
    EXPECT_LE(ring.maxBytes(), media::FrameRingBuffer::kHardMaxBytes);

    std::mt19937_64 rng(20261230ull);
    std::uniform_int_distribution<int64_t> seek_dist(0, 10000);

    for (int seek = 0; seek < 100; ++seek) {
        const int64_t target = seek_dist(rng);
        if (!ring.get(target)) {
            auto frame = std::make_shared<media::DecodedVideoFrame>();
            frame->frame_index = target;
            frame->time_ms = target * 33;
            frame->width = kW;
            frame->height = kH;
            frame->pixel_format = media::VideoPixelFormat::YUV420P;
            frame->stride_y = kW;
            frame->stride_u = kW / 2;
            frame->stride_v = kW / 2;
            frame->plane_y.assign(static_cast<size_t>(kW * kH), static_cast<uint8_t>(seek & 0xFF));
            frame->plane_u.assign(static_cast<size_t>((kW / 2) * (kH / 2)), 128);
            frame->plane_v.assign(static_cast<size_t>((kW / 2) * (kH / 2)), 128);

            ASSERT_TRUE(ring.put(std::move(frame)));
        }

        EXPECT_LE(ring.frameCount(), kFrameCap);
        EXPECT_LE(ring.memoryBytes(), kByteCap);
        EXPECT_LE(ring.memoryBytes(), media::FrameRingBuffer::kHardMaxBytes);
    }

    // Also verify default constructor enforces <= 256 MB hard cap even if larger limit requested.
    media::FrameRingBuffer default_ring(24, 1024ull * 1024ull * 1024ull);
    EXPECT_LE(default_ring.maxBytes(), media::FrameRingBuffer::kHardMaxBytes);
}

// ---------------------------------------------------------------------------
// 7. Default Cold-Start Language ("en"), Corrupt/Unknown Fallback & Persistence
// ---------------------------------------------------------------------------
TEST(HwFallbackProbe, DefaultLanguageIsEnglishAndPersistsExplicitSelection) {
    TempTestDir tmp(L"replaylark_test_default_lang");

    // 1. Missing settings.json -> ui_language == "en" and report_language == "en"
    {
        SettingsManager sm;
        const auto res = sm.load(tmp.path() / L"nonexistent_settings.json");
        ASSERT_TRUE(res.ok()) << res.error().message;
        EXPECT_EQ(sm.settings().ui_language, "en");
        EXPECT_EQ(sm.settings().report_language, "en");
    }

    // 2. Corrupt/empty settings.json -> returns ParseError and keeps "en"
    {
        const std::filesystem::path corrupt = tmp.path() / L"corrupt.json";
        std::ofstream ofs(corrupt, std::ios::binary);
        ofs << "{ not valid json";
        ofs.close();

        SettingsManager sm;
        const auto res = sm.load(corrupt);
        EXPECT_FALSE(res.ok());
        EXPECT_EQ(sm.settings().ui_language, "en");
        EXPECT_EQ(sm.settings().report_language, "en");
    }

    // 3. Unknown locale code "xx" -> falls back to "en"
    {
        const std::filesystem::path unknown_loc = tmp.path() / L"unknown_locale.json";
        std::ofstream ofs(unknown_loc, std::ios::binary);
        ofs << R"({"schema_version":"1.0.0","general":{"ui_language":"xx","report_language":"xx"}})";
        ofs.close();

        SettingsManager sm;
        const auto res = sm.load(unknown_loc);
        ASSERT_TRUE(res.ok()) << res.error().message;
        EXPECT_EQ(sm.settings().ui_language, "en");
        EXPECT_EQ(sm.settings().report_language, "en");
    }

    // 4. Explicit save of "id" persists across reload
    {
        const std::filesystem::path saved = tmp.path() / L"saved_id.json";
        SettingsManager sm_save;
        sm_save.mutableSettings().ui_language = "id";
        sm_save.mutableSettings().report_language = "id";
        ASSERT_TRUE(sm_save.save(saved).ok());

        SettingsManager sm_reload;
        ASSERT_TRUE(sm_reload.load(saved).ok());
        EXPECT_EQ(sm_reload.settings().ui_language, "id");
        EXPECT_EQ(sm_reload.settings().report_language, "id");
    }
}
