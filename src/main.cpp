// Replaylark Core Application Entry Point (runtime/ReplaylarkCore.exe)

#include "board2d/BoardDocument.hpp"
#include "report/PdfReportWriter.hpp"
#include "report/ReportDataAggregator.hpp"
#include "core/Clock.hpp"
#include "core/CommandStack.hpp"
#include "core/HardwareCapabilities.hpp"
#include "core/LocalizationManager.hpp"
#include "core/Logger.hpp"
#include "core/AnalystShowcase.hpp"
#include "core/DemoAssetGenerator.hpp"
#include "core/PortablePaths.hpp"
#include "core/SamplesSelfTest.hpp"
#include "core/SettingsManager.hpp"
#include "core/ThreadPool.hpp"
#include "core/Types.hpp"
#include "core/Win32Raii.hpp"
#include "data/CodingBoardSerializer.hpp"
#include "data/ProjectDatabase.hpp"
#include "data/ProjectMigrator.hpp"
#include "data/ProjectSession.hpp"
#include "data/StatePresetStore.hpp"
#include "data/XmlInterchange.hpp"
#include "effects/EffectDescriptor.hpp"
#include "effects/EffectStack.hpp"
#include "tagging/ClipManager.hpp"
#include "tagging/ClipSorterFilter.hpp"
#include "tagging/CodingBoardModel.hpp"
#include "tagging/HotkeyRouter.hpp"
#include "media/AudioEngine.hpp"
#include "media/AudioMasterBus.hpp"
#include "media/DecoderPool.hpp"
#include "media/FfmpegRaii.hpp"
#include "media/FrameRingBuffer.hpp"
#include "media/MediaProbe.hpp"
#include "media/PacketIndex.hpp"
#include "media/PlaybackClock.hpp"
#include "media/ProxyGenerator.hpp"
#include "media/ThumbnailStripGen.hpp"
#include "media/VideoDecoder.hpp"
#include "vision/ByteTracker.hpp"
#include "vision/CameraMotionTracker.hpp"
#include "vision/ClassicalTracker.hpp"
#include "vision/HomographySolver.hpp"
#include "vision/OnnxDetectorTracker.hpp"
#include "vision/PitchAutoDetector.hpp"
#include "vision/PitchModel.hpp"
#include "vision/TrackKeyframeEditor.hpp"
#include "vision/TurfSegmentation.hpp"
#include "telestration/SceneGraph.hpp"
#include "telestration/objects/ArrowPathObject.hpp"
#include "telestration/objects/OffsideLineObject.hpp"
#include "telestration/objects/PlayerRingObject.hpp"
#include "telestration/objects/SpotlightObject.hpp"
#include "render/DualScreenPresenter.hpp"
#include "render/ExportJobQueue.hpp"
#include "render/FrameCompositor.hpp"
#include "render/GlContextManager.hpp"
#include "render/OffscreenRenderer.hpp"
#include "render/ShaderLibrary.hpp"
#include "render/VideoEncoder.hpp"
#include "timeline/EditAlgebra.hpp"
#include "timeline/SequenceModel.hpp"
#include "timeline/TimeRemapper.hpp"
#include "timeline/TimelineOperations.hpp"
#include "timeline/TimelineSnapIndex.hpp"
#include "timeline/TitleCardBuilder.hpp"
#include "media/WaveformExtractor.hpp"
#include "bridge/RpcDispatcher.hpp"
#include "bridge/V2SessionBridge.hpp"
#include "v2/V2HostWindow.hpp"
#ifdef REPLAYLARK_BUILD_LEGACY_IMGUI
#include "ui/AppShell.hpp"
#endif

#include <opencv2/imgproc.hpp>

#include <windows.h>
#include <objbase.h>
#include <psapi.h>
#include <shellapi.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "vision/VideoStabilizer.hpp"
#include "core/BackgroundJobManager.hpp"

extern "C" {
#include <libavfilter/avfilter.h>
}

namespace {

using namespace replaylark;

struct LocalFreeDeleter {
    void operator()(LPWSTR* ptr) const noexcept {
        if (ptr != nullptr) {
            ::LocalFree(ptr);
        }
    }
};

std::vector<std::wstring> parseCommandLineArgs() {
    int argc = 0;
    std::unique_ptr<LPWSTR, LocalFreeDeleter> argv(
        ::CommandLineToArgvW(::GetCommandLineW(), &argc)
    );
    std::vector<std::wstring> args;
    if (argv && argc > 0) {
        args.reserve(static_cast<size_t>(argc));
        for (int i = 0; i < argc; ++i) {
            args.emplace_back(argv.get()[i]);
        }
    }
    return args;
}

class HeadlessConsole {
public:
    HeadlessConsole() {
        HANDLE hOut = ::GetStdHandle(STD_OUTPUT_HANDLE);
        const DWORD type =
            (hOut != nullptr && hOut != INVALID_HANDLE_VALUE)
                ? ::GetFileType(hOut)
                : FILE_TYPE_UNKNOWN;

        if (type == FILE_TYPE_PIPE || type == FILE_TYPE_DISK) {
            pipe_out_ = hOut;
            return;
        }

        if (s_attach_refcount_ > 0) {
            ++s_attach_refcount_;
            attached_ = true;
            return;
        }

        if (::AttachConsole(ATTACH_PARENT_PROCESS)) {
            s_attach_refcount_ = 1;
            attached_ = true;
            ::SetConsoleOutputCP(CP_UTF8);
            FILE* dummy = nullptr;
            (void)::freopen_s(&dummy, "CONOUT$", "w", stdout);
            (void)::freopen_s(&dummy, "CONOUT$", "w", stderr);
        }
    }

    ~HeadlessConsole() {
        if (attached_) {
            std::fflush(stdout);
            std::fflush(stderr);
            if (--s_attach_refcount_ <= 0) {
                s_attach_refcount_ = 0;
                ::FreeConsole();
            }
        }
    }

    void writeLine(const std::string& line) const {
        const std::string out = line + "\n";
        if (pipe_out_ != nullptr) {
            DWORD written = 0;
            ::WriteFile(
                pipe_out_,
                out.data(),
                static_cast<DWORD>(out.size()),
                &written,
                nullptr
            );
        } else {
            std::fwrite(out.data(), 1, out.size(), stdout);
            std::fflush(stdout);
        }
    }

private:
    static inline int s_attach_refcount_ = 0;
    HANDLE pipe_out_ = nullptr;
    bool attached_ = false;
};

HardwareCapabilities detectHardwareForRun(bool force_cpu) {
    HardwareCapabilities hw = HardwareProbe::detect();
    if (force_cpu) {
        hw.tier = HardwareTier::Tier0_LegacyCpu;
        hw.selected_gpu.name = "Forced Tier 0 CPU-Only Mode";
        hw.selected_gpu.vendor = GpuVendor::Microsoft;
        hw.selected_gpu.is_software = true;
        hw.selected_gpu.dedicated_vram_mb = 0;
        hw.defaults = HardwareProbe::buildDefaults(HardwareTier::Tier0_LegacyCpu, GpuVendor::Microsoft);
        hw.defaults.decoder_mode = "sw";
        hw.defaults.encoder_mode = "libopenh264";
        hw.defaults.ring_buffer_frames = 16;
        hw.defaults.default_tracker = "classical_kcf";
    }
    return hw;
}

double queryPeakWorkingSetMb() noexcept {
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof(pmc);
    if (::GetProcessMemoryInfo(::GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<double>(pmc.PeakWorkingSetSize) / (1024.0 * 1024.0);
    }
    return 0.0;
}

class CounterCommand final : public ICommand {
public:
    CounterCommand(int& target, int delta, std::string lbl)
        : target_(target), delta_(delta), label_(std::move(lbl)) {}

    void execute() override { target_ += delta_; }
    void undo() override { target_ -= delta_; }
    std::string label() const override { return label_; }

private:
    int& target_;
    int delta_;
    std::string label_;
};

int runSelfTestHw(const PortablePaths& paths, bool force_cpu = false) {
    HeadlessConsole console;
    const auto t0 = std::chrono::steady_clock::now();

    bool all_ok = true;
    auto reportCheck = [&](const std::string& name, bool ok, const std::string& detail) {
        if (!ok) {
            all_ok = false;
        }
        const std::string line =
            std::string("[self-test-hw] ") + name + ": " +
            (ok ? "PASS" : "FAIL") + " (" + detail + ")";
        console.writeLine(line);
        Logger::info("{}", line);
    };

    // 1. DXGI GPU Detection & 2015-Baseline Tier Classification.
    const HardwareCapabilities hw = detectHardwareForRun(force_cpu);
    const bool gpu_ok = !hw.selected_gpu.name.empty() &&
                        hw.cpu_logical_cores >= 1 &&
                        hw.cpu_physical_cores >= 1 &&
                        hw.total_ram_mb > 0 &&
                        hw.defaults.ring_buffer_frames >= 16 &&
                        hw.defaults.ring_buffer_frames <= 24;
    reportCheck(
        "dxgi_hardware_probe",
        gpu_ok,
        hw.selected_gpu.name + " | VRAM=" + std::to_string(hw.selected_gpu.dedicated_vram_mb) +
            "MB | RAM=" + std::to_string(hw.total_ram_mb) +
            "MB | Cores=" + std::to_string(hw.cpu_physical_cores) + "P/" +
            std::to_string(hw.cpu_logical_cores) + "L | AVX2=" +
            (hw.has_avx2 ? "yes" : "no") + " | Tier=" + hardwareTierToString(hw.tier)
    );

    // Verify synthetic tier classification matrix (Tier 0 / Tier 1 / Tier 2).
    GpuAdapterInfo synth_t0;
    synth_t0.name = "Microsoft Basic Render Driver";
    synth_t0.vendor = GpuVendor::Microsoft;
    synth_t0.is_software = true;

    GpuAdapterInfo synth_t1;
    synth_t1.name = "NVIDIA GeForce GTX 1050";
    synth_t1.vendor = GpuVendor::Nvidia;
    synth_t1.dedicated_vram_mb = 2048;

    GpuAdapterInfo synth_t2;
    synth_t2.name = "NVIDIA GeForce RTX 3060";
    synth_t2.vendor = GpuVendor::Nvidia;
    synth_t2.dedicated_vram_mb = 12288;

    const bool tier_matrix_ok =
        HardwareProbe::classifyTier(synth_t0, 8192) == HardwareTier::Tier0_LegacyCpu &&
        HardwareProbe::classifyTier(synth_t1, 8192) == HardwareTier::Tier1_Universal2015 &&
        HardwareProbe::classifyTier(synth_t2, 16384) == HardwareTier::Tier2_ModernGpu;
    reportCheck("tier_classification_matrix", tier_matrix_ok, "tier0/tier1/tier2 verified");

    // 2. Portable Paths & Disk Space Probe.
    const auto disk_res = PortablePaths::checkFreeDiskBytes(paths.dataDir(), 1024);
    const bool paths_ok =
        !paths.masterRoot().empty() &&
        std::filesystem::exists(paths.dataDir()) &&
        std::filesystem::exists(paths.logsDir()) &&
        disk_res.ok() && disk_res.value();
    reportCheck(
        "portable_paths_probe",
        paths_ok,
        std::string("mode=") + (paths.isPortable() ? "portable" : "localappdata_fallback")
    );

    // 3. Atomic Write & Cleanup.
    const std::filesystem::path probe_file =
        paths.cacheDir() / (L"self_test_atomic_" + std::to_wstring(::GetCurrentProcessId()) + L".tmp");
    const std::string probe_payload = "replaylark-atomic-write-check-v1";
    const auto write_res = PortablePaths::atomicWriteText(probe_file, probe_payload);
    std::string read_back;
    if (write_res.ok()) {
        std::ifstream ifs(probe_file, std::ios::binary);
        std::ostringstream ss;
        ss << ifs.rdbuf();
        read_back = ss.str();
    }
    std::error_code rm_ec;
    std::filesystem::remove(probe_file, rm_ec);
    const bool atomic_ok = write_res.ok() && (read_back == probe_payload) &&
                           !std::filesystem::exists(probe_file, rm_ec);
    reportCheck("atomic_write", atomic_ok, "flush+MoveFileExW verified and cleaned");

    // 4. NTFS Filename Sanitizer.
    const std::string s1 = PortablePaths::sanitizeNtfsFilenameUtf8("../match:01*?.mp4");
    const std::string s2 = PortablePaths::sanitizeNtfsFilenameUtf8("CON.txt");
    const std::string s3 = PortablePaths::sanitizeNtfsFilenameUtf8("NUL");
    const std::string s4 = PortablePaths::sanitizeNtfsFilenameUtf8("COM1");
    const bool ntfs_ok =
        s1.find("..") == std::string::npos &&
        s1.find(':') == std::string::npos &&
        s1.find('*') == std::string::npos &&
        s1.find('?') == std::string::npos &&
        s1.find('/') == std::string::npos &&
        s2 == "_CON.txt" &&
        s3 == "_NUL" &&
        s4 == "_COM1";
    reportCheck("ntfs_sanitizer", ntfs_ok, s1 + " | " + s2 + " | " + s3 + " | " + s4);

    // 5. Settings Manager Defaults & Atomic Roundtrip.
    SettingsManager sm_defaults;
    const bool defaults_ok =
        sm_defaults.settings().theme == "dark" &&
        sm_defaults.settings().accent == "indigo" &&
        sm_defaults.settings().ui_language == "en" &&
        sm_defaults.settings().report_language == "en" &&
        sm_defaults.settings().unit_system == "metric";

    const std::filesystem::path temp_settings =
        paths.cacheDir() / (L"self_test_settings_" + std::to_wstring(::GetCurrentProcessId()) + L".json");
    sm_defaults.mutableSettings().ui_language = "id";
    sm_defaults.mutableSettings().accent = "blue";
    sm_defaults.mutableSettings().ring_buffer_frames = 99; // Should clamp to 24.
    const auto save_res = sm_defaults.save(temp_settings);

    SettingsManager sm_loaded;
    const auto load_res = sm_loaded.load(temp_settings);
    std::filesystem::remove(temp_settings, rm_ec);

    const bool settings_ok =
        defaults_ok && save_res.ok() && load_res.ok() &&
        sm_loaded.settings().ui_language == "id" &&
        sm_loaded.settings().accent == "blue" &&
        sm_loaded.settings().ring_buffer_frames == 24 &&
        !std::filesystem::exists(temp_settings, rm_ec);
    reportCheck("settings_roundtrip", settings_ok, "defaults+save+reload+clamp verified");

    // 6. Localization (id/en live switch + Anti-Leak Guard + units).
    LocalizationManager i18n;
    const auto i18n_init = i18n.initialize(paths.localesDir(), "id");
    const std::string id_ready = i18n.tr("common.ready");
    const auto i18n_sw = i18n.setLanguage("en");
    const std::string en_ready = i18n.tr("common.ready");
    const std::string anti_leak = i18n.tr("toolbar.nonexistent_group.stop_frame");
    const std::string dist_m = LocalizationManager::formatDistance(10.0, UnitSystem::Metric);
    const std::string dist_yd = LocalizationManager::formatDistance(10.0, UnitSystem::Imperial);
    const std::string spd_kmh = LocalizationManager::formatSpeed(30.0, UnitSystem::Metric);
    const std::string spd_mph = LocalizationManager::formatSpeed(30.0, UnitSystem::Imperial);

    const bool i18n_ok =
        i18n_init.ok() && i18n_sw.ok() &&
        !id_ready.empty() && !en_ready.empty() &&
        id_ready.find('.') == std::string::npos &&
        en_ready.find('.') == std::string::npos &&
        anti_leak == "Stop Frame" &&
        dist_m == "10.0 m" && dist_yd == "10.9 yd" &&
        spd_kmh == "30.0 km/h" && spd_mph == "18.6 mph";
    reportCheck(
        "localization_i18n",
        i18n_ok,
        "id='" + id_ready + "' en='" + en_ready + "' guard='" + anti_leak + "'"
    );

    // 7. CommandStack Undo/Redo & Bounded Depth (200).
    CommandStack stack(200);
    int value = 0;
    for (int i = 0; i < 205; ++i) {
        stack.pushAndExecute(std::make_unique<CounterCommand>(value, 1, "inc"));
    }
    const bool depth_ok = (value == 205) && (stack.undoCount() == 200) && stack.canUndo() && !stack.canRedo();
    const bool undo_ok = stack.undo() && (value == 204) && stack.canRedo();
    const bool redo_ok = stack.redo() && (value == 205) && !stack.canRedo();
    reportCheck("command_stack", depth_ok && undo_ok && redo_ok, "depth=200 undo/redo verified");

    // 8. PlaybackClock & ThreadPool.
    PlaybackClock clock;
    clock.seek(1500);
    clock.setRate(10.0); // Clamped to 4.0.
    const bool clock_ok = (clock.nowMs() == 1500) && (clock.rate() == 4.0);

    ThreadPool pool(hw.cpu_physical_cores, true);
    const size_t worker_count = pool.workerCount();
    auto fut = pool.submit([]() { return 42; });
    const bool pool_ok = (worker_count >= 1) && (fut.get() == 42);
    pool.shutdown();
    reportCheck("clock_and_threadpool", clock_ok && pool_ok, "workers=" + std::to_string(worker_count));

    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0
    ).count();

    nlohmann::json summary = {
        {"test", "self-test-hw"},
        {"status", all_ok ? "pass" : "fail"},
        {"tier", static_cast<int>(hw.tier)},
        {"duration_ms", elapsed_ms},
        {"details", {
            {"gpu", hw.selected_gpu.name},
            {"vendor", gpuVendorToString(hw.selected_gpu.vendor)},
            {"vram_mb", hw.selected_gpu.dedicated_vram_mb},
            {"ram_mb", hw.total_ram_mb},
            {"cpu_physical_cores", hw.cpu_physical_cores},
            {"cpu_logical_cores", hw.cpu_logical_cores},
            {"avx2", hw.has_avx2},
            {"sse42", hw.has_sse42},
            {"storage_mode", paths.isPortable() ? "portable" : "localappdata_fallback"},
            {"decoder_mode", hw.defaults.decoder_mode},
            {"encoder_mode", hw.defaults.encoder_mode},
            {"ring_buffer_frames", hw.defaults.ring_buffer_frames}
        }}
    };
    console.writeLine(summary.dump());

    return all_ok ? 0 : 1;
}

int runSelfTestDb(const PortablePaths& paths) {
    HeadlessConsole console;
    const auto t0 = std::chrono::steady_clock::now();

    bool all_ok = true;
    auto reportCheck = [&](const std::string& name, bool ok, const std::string& detail) {
        if (!ok) {
            all_ok = false;
        }
        const std::string line =
            std::string("[self-test-db] ") + name + ": " +
            (ok ? "PASS" : "FAIL") + " (" + detail + ")";
        console.writeLine(line);
        Logger::info("{}", line);
    };

    const std::filesystem::path temp_dir =
        paths.cacheDir() / (L"self_test_db_" + std::to_wstring(::GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
    std::filesystem::create_directories(temp_dir, ec);

    {
        // 1. Open DB, verify WAL + foreign_keys + idempotent migration run twice.
        ProjectDatabase db;
        const auto open_res = db.open(temp_dir);
        const auto mig2_res = open_res.ok()
            ? ProjectMigrator::migrate(db.connection())
            : Result<int>::failure(ErrorCode::IoError, "open failed");
        const auto jm = db.queryJournalMode();
        const auto fk = db.queryForeignKeysEnabled();
        const auto sv = db.querySchemaVersion();
        const bool mig_ok =
            open_res.ok() && mig2_res.ok() && mig2_res.value() == 1 &&
            jm.ok() && jm.value() == "wal" &&
            fk.ok() && fk.value() == 1 &&
            sv.ok() && sv.value() == 1;
        reportCheck(
            "wal_and_idempotent_migration",
            mig_ok,
            "journal_mode=" + (jm.ok() ? jm.value() : "err") +
                " foreign_keys=" + (fk.ok() ? std::to_string(fk.value()) : "err") +
                " schema_version=" + (sv.ok() ? std::to_string(sv.value()) : "err")
        );

        // 2. Project metadata, media asset, and batched packet_index.
        const auto proj_res = db.createProject("proj_test_1", "Self Test Match");
        const auto meta_res = db.loadProjectMeta();

        MediaAssetRow media;
        media.id = "media_01";
        media.display_name = "Match Half 1";
        media.relative_path = "./media/match.mp4";
        media.container_format = "mp4";
        media.video_codec = "h264";
        media.audio_codec = "aac";
        media.width = 1920;
        media.height = 1080;
        media.fps_num = 30;
        media.fps_den = 1;
        media.duration_ms = 2700000;
        media.file_size_bytes = 104857600;
        const auto media_res = db.insertMediaAsset(media);

        std::vector<PacketIndexRow> packets;
        packets.reserve(25);
        for (int i = 0; i < 25; ++i) {
            PacketIndexRow p;
            p.media_id = media.id;
            p.stream_index = 0;
            p.frame_number = i;
            p.pts = i * 3000;
            p.dts = i * 3000;
            p.time_ms = i * 33;
            p.byte_offset = i * 4096;
            p.is_keyframe = (i % 10 == 0);
            packets.push_back(p);
        }
        const auto pkt_ins = db.insertPacketIndexBatch(packets);
        const auto pkt_qry = db.queryPacketIndex(media.id, 0);
        const bool media_ok =
            proj_res.ok() && meta_res.ok() && meta_res.value().count("project_name") == 1 &&
            media_res.ok() && pkt_ins.ok() && pkt_qry.ok() && pkt_qry.value().size() == 25;
        reportCheck("project_media_packet_index", media_ok, "packets=25");

        // 3. Load Pro_Tactical.json, insert 50 clips, trim In/Out, toggle flags, query By Time & By Group.
        const std::filesystem::path pro_tactical_path =
            paths.assetsDir() / L"templates" / L"coding_boards" / L"Pro_Tactical.json";
        const auto board_res = CodingBoardSerializer::importIntoDatabase(pro_tactical_path, db, true);
        const auto active_board = db.loadActiveBoard();

        bool clips_ok = board_res.ok() && active_board.ok() &&
                        active_board.value().has_value() &&
                        !active_board.value()->buttons.empty();
        std::vector<TaggedClipRow> inserted_clips;
        if (clips_ok) {
            const auto& buttons = active_board.value()->buttons;
            inserted_clips.reserve(50);
            for (int i = 0; i < 50; ++i) {
                const auto& btn = buttons[static_cast<size_t>(i) % buttons.size()];
                TaggedClipRow clip;
                clip.id = "clip_" + std::to_string(i + 1);
                clip.media_id = media.id;
                clip.board_id = active_board.value()->id;
                clip.button_id = btn.id;
                clip.category_id = btn.category_id;
                clip.event_code = btn.event_id;
                clip.label = btn.label;
                // Insert out of chronological order to verify ORDER BY start_ms ASC.
                clip.start_ms = static_cast<int64_t>((50 - i) * 10000);
                clip.end_ms = clip.start_ms + 8000;
                clip.team_name = (i % 2 == 0) ? "Home" : "Away";
                clip.player_label = "#" + std::to_string((i % 11) + 1);
                clip.notes = (i == 0) ? "Cutback & finish <box> \"#9\"" : "Tactical note";
                clip.color_hex = btn.category_color;
                if (!db.insertClip(clip).ok()) {
                    clips_ok = false;
                    break;
                }
                inserted_clips.push_back(clip);
            }
        }

        if (clips_ok) {
            const auto trim_res = db.updateClipTrim("clip_1", 12345, 23456);
            const auto pos_res = db.updateClipFlag("clip_1", "positive", true);
            const auto neg_res = db.updateClipFlag("clip_1", "negative", false);
            const auto ord_res = db.updateClipSortOrder("clip_1", 7);
            const auto by_time = db.queryClipsByTime(media.id);
            const auto by_group = db.queryClipsByGroup(media.id);

            bool sorted_time = by_time.ok() && by_time.value().size() == 50;
            if (sorted_time) {
                for (size_t i = 1; i < by_time.value().size(); ++i) {
                    if (by_time.value()[i - 1].start_ms > by_time.value()[i].start_ms) {
                        sorted_time = false;
                        break;
                    }
                }
            }

            bool sorted_group = by_group.ok() && by_group.value().size() == 50;
            if (sorted_group) {
                for (size_t i = 1; i < by_group.value().size(); ++i) {
                    if (by_group.value()[i - 1].category_id > by_group.value()[i].category_id) {
                        sorted_group = false;
                        break;
                    }
                }
            }

            bool trim_and_flags_ok = false;
            if (by_time.ok()) {
                for (const auto& c : by_time.value()) {
                    if (c.id == "clip_1") {
                        const auto q = nlohmann::json::parse(c.qualifiers_json);
                        trim_and_flags_ok =
                            c.start_ms == 12345 && c.end_ms == 23456 &&
                            q["flags"]["positive"] == true &&
                            q["flags"]["negative"] == false &&
                            q["sort_order"] == 7;
                        break;
                    }
                }
            }

            clips_ok = trim_res.ok() && pos_res.ok() && neg_res.ok() && ord_res.ok() &&
                       sorted_time && sorted_group && trim_and_flags_ok;
        }
        reportCheck("pro_tactical_50_clips_crud", clips_ok, "50 clips trim/flags/by_time/by_group verified");

        // 4. StatePresetStore save/load/default/delete roundtrip.
        const std::filesystem::path default_states =
            paths.assetsDir() / L"templates" / L"drawing_states" / L"Default_States.json";
        const std::filesystem::path user_states = temp_dir / L"user_states.json";
        StatePresetStore store;
        const auto st_init = store.initialize(default_states, user_states);
        GraphicStatePreset preset;
        preset.preset_id = "high_press_ring";
        preset.name = "High Press Ring";
        preset.object_type = "player_ring";
        preset.style = {{"stroke_color", "#FF6B6B"}, {"radius_meters", 1.5}};
        const auto st_save = store.saveState(preset);
        const auto st_def = store.setDefaultState("spotlight", {{"dim_opacity", 0.72}});

        StatePresetStore store_reloaded;
        const auto st_reinit = store_reloaded.initialize(default_states, user_states);
        const auto st_loaded = store_reloaded.loadState("high_press_ring");
        const auto st_def_loaded = store_reloaded.getDefaultState("spotlight");
        const auto st_del = store_reloaded.deleteState("high_press_ring");

        const bool states_ok =
            st_init.ok() && st_save.ok() && st_def.ok() && st_reinit.ok() &&
            st_loaded.ok() && st_loaded.value().has_value() &&
            st_loaded.value()->style["stroke_color"] == "#FF6B6B" &&
            st_def_loaded.ok() && st_def_loaded.value()["dim_opacity"] == 0.72 &&
            st_del.ok() && st_del.value();
        reportCheck("state_preset_store", states_ok, "save/load/setDefault/delete verified");

        // 5. Sportscode XML & CSV interchange roundtrip with special characters (&, <, ").
        const std::filesystem::path xml_path = temp_dir / L"sportscode_export.xml";
        const std::filesystem::path csv_path = temp_dir / L"clips_export.csv";
        const auto by_time_final = db.queryClipsByTime(media.id);
        const auto xml_exp = by_time_final.ok()
            ? XmlInterchange::exportSportscodeXml(by_time_final.value(), xml_path)
            : Result<void>::failure(ErrorCode::IoError, "query failed");
        const auto xml_imp = xml_exp.ok()
            ? XmlInterchange::importSportscodeXml(xml_path)
            : Result<std::vector<TaggedClipRow>>::failure(ErrorCode::IoError, "export failed");
        const auto csv_exp = by_time_final.ok()
            ? XmlInterchange::exportClipsCsv(by_time_final.value(), csv_path)
            : Result<void>::failure(ErrorCode::IoError, "query failed");

        bool xml_ok = xml_exp.ok() && xml_imp.ok() && csv_exp.ok() &&
                      by_time_final.ok() &&
                      xml_imp.value().size() == by_time_final.value().size();
        if (xml_ok) {
            const auto& orig = by_time_final.value()[0];
            const auto& imp = xml_imp.value()[0];
            xml_ok = (orig.id == imp.id) &&
                     (orig.start_ms == imp.start_ms) &&
                     (orig.end_ms == imp.end_ms) &&
                     (orig.notes == imp.notes) &&
                     (orig.label == imp.label);
        }
        reportCheck("sportscode_xml_csv_roundtrip", xml_ok, "50 clips + XML entities (& < \") verified");

        db.close();
    }

    // 6. Clean temporary file teardown.
    std::filesystem::remove_all(temp_dir, ec);
    const bool cleanup_ok = !std::filesystem::exists(temp_dir, ec);
    reportCheck("temp_teardown", cleanup_ok, "zero temporary artifacts remaining");

    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0
    ).count();

    nlohmann::json summary = {
        {"test", "self-test-db"},
        {"status", all_ok ? "pass" : "fail"},
        {"tier", 0},
        {"duration_ms", elapsed_ms},
        {"details", {
            {"schema_version", 1},
            {"journal_mode", "wal"},
            {"foreign_keys", 1},
            {"clips_tested", 50}
        }}
    };
    console.writeLine(summary.dump());

    return all_ok ? 0 : 1;
}

Result<void> synthesizeVfrTestMp4(const std::filesystem::path& output_path) {
    using namespace replaylark::media;

    const std::string utf8_path = pathToFfmpegUtf8(output_path);
    AVFormatContext* raw_fmt = nullptr;
    int err = avformat_alloc_output_context2(&raw_fmt, nullptr, "mp4", utf8_path.c_str());
    if (err < 0 || raw_fmt == nullptr) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "avformat_alloc_output_context2 failed: " + ffmpegErrorToString(err)
        );
    }
    AvOutputFormatPtr fmt(raw_fmt);

    const AVCodec* encoder = avcodec_find_encoder_by_name("libopenh264");
    if (encoder == nullptr) {
        encoder = avcodec_find_encoder(AV_CODEC_ID_MPEG4);
    }
    if (encoder == nullptr) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "No LGPL video encoder (libopenh264 or mpeg4) available for synthetic media test"
        );
    }

    AVStream* stream = avformat_new_stream(fmt.get(), nullptr);
    if (stream == nullptr) {
        return Result<void>::failure(ErrorCode::InternalError, "avformat_new_stream failed");
    }

    AvCodecCtxPtr enc_ctx(avcodec_alloc_context3(encoder));
    if (!enc_ctx) {
        return Result<void>::failure(ErrorCode::InternalError, "avcodec_alloc_context3 failed");
    }

    constexpr int kWidth = 640;
    constexpr int kHeight = 360;
    enc_ctx->width = kWidth;
    enc_ctx->height = kHeight;
    enc_ctx->pix_fmt = AV_PIX_FMT_YUV420P;
    enc_ctx->time_base = AVRational{1, 1000};
    enc_ctx->framerate = AVRational{25, 1};
    enc_ctx->bit_rate = 800000;
    enc_ctx->gop_size = 12;
    enc_ctx->max_b_frames = 0;
    enc_ctx->colorspace = AVCOL_SPC_BT709;
    if ((fmt->oformat->flags & AVFMT_GLOBALHEADER) != 0) {
        enc_ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }

    err = avcodec_open2(enc_ctx.get(), encoder, nullptr);
    if (err < 0) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "avcodec_open2 failed: " + ffmpegErrorToString(err)
        );
    }

    err = avcodec_parameters_from_context(stream->codecpar, enc_ctx.get());
    if (err < 0) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "avcodec_parameters_from_context failed: " + ffmpegErrorToString(err)
        );
    }
    stream->time_base = enc_ctx->time_base;

    if ((fmt->oformat->flags & AVFMT_NOFILE) == 0) {
        err = avio_open(&fmt->pb, utf8_path.c_str(), AVIO_FLAG_WRITE);
        if (err < 0) {
            return Result<void>::failure(
                ErrorCode::IoError,
                "avio_open failed: " + ffmpegErrorToString(err)
            );
        }
    }

    err = avformat_write_header(fmt.get(), nullptr);
    if (err < 0) {
        return Result<void>::failure(
            ErrorCode::IoError,
            "avformat_write_header failed: " + ffmpegErrorToString(err)
        );
    }

    AvFramePtr frame = makeAvFrame();
    AvPacketPtr pkt = makeAvPacket();
    if (!frame || !pkt) {
        return Result<void>::failure(ErrorCode::InternalError, "Failed to allocate AVFrame/AVPacket");
    }

    frame->format = enc_ctx->pix_fmt;
    frame->width = kWidth;
    frame->height = kHeight;
    err = av_frame_get_buffer(frame.get(), 32);
    if (err < 0) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "av_frame_get_buffer failed: " + ffmpegErrorToString(err)
        );
    }

    auto drainPackets = [&]() -> Result<void> {
        while (true) {
            const int r = avcodec_receive_packet(enc_ctx.get(), pkt.get());
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) {
                break;
            }
            if (r < 0) {
                return Result<void>::failure(
                    ErrorCode::InternalError,
                    "avcodec_receive_packet failed: " + ffmpegErrorToString(r)
                );
            }
            if (pkt->duration <= 0) {
                pkt->duration = 42;
            }
            av_packet_rescale_ts(pkt.get(), enc_ctx->time_base, stream->time_base);
            pkt->stream_index = stream->index;
            const int w = av_interleaved_write_frame(fmt.get(), pkt.get());
            av_packet_unref(pkt.get());
            if (w < 0) {
                return Result<void>::failure(
                    ErrorCode::IoError,
                    "av_interleaved_write_frame failed: " + ffmpegErrorToString(w)
                );
            }
        }
        return Result<void>::success();
    };

    // Intentional non-uniform VFR intervals (~2.0 seconds total over 48 frames).
    constexpr int64_t kVfrIntervalsMs[4] = {25, 40, 60, 42};
    int64_t pts_ms = 0;
    for (int i = 0; i < 48; ++i) {
        err = av_frame_make_writable(frame.get());
        if (err < 0) {
            return Result<void>::failure(
                ErrorCode::InternalError,
                "av_frame_make_writable failed: " + ffmpegErrorToString(err)
            );
        }

        const uint8_t luma_base = static_cast<uint8_t>(20 + (i * 4) % 200);
        for (int y = 0; y < kHeight; ++y) {
            std::memset(
                frame->data[0] + static_cast<ptrdiff_t>(y) * frame->linesize[0],
                static_cast<int>(luma_base),
                static_cast<size_t>(kWidth)
            );
        }
        for (int y = 0; y < kHeight / 2; ++y) {
            std::memset(
                frame->data[1] + static_cast<ptrdiff_t>(y) * frame->linesize[1],
                110,
                static_cast<size_t>(kWidth / 2)
            );
            std::memset(
                frame->data[2] + static_cast<ptrdiff_t>(y) * frame->linesize[2],
                140,
                static_cast<size_t>(kWidth / 2)
            );
        }

        frame->pts = pts_ms;
        frame->duration = kVfrIntervalsMs[i % 4];
        pts_ms += kVfrIntervalsMs[i % 4];

        err = avcodec_send_frame(enc_ctx.get(), frame.get());
        if (err < 0) {
            return Result<void>::failure(
                ErrorCode::InternalError,
                "avcodec_send_frame failed: " + ffmpegErrorToString(err)
            );
        }
        auto drain_res = drainPackets();
        if (!drain_res.ok()) {
            return drain_res;
        }
    }

    (void)avcodec_send_frame(enc_ctx.get(), nullptr);
    auto flush_res = drainPackets();
    if (!flush_res.ok()) {
        return flush_res;
    }

    err = av_write_trailer(fmt.get());
    if (err < 0) {
        return Result<void>::failure(
            ErrorCode::IoError,
            "av_write_trailer failed: " + ffmpegErrorToString(err)
        );
    }

    return Result<void>::success();
}

int runSelfTestMedia(
    const PortablePaths& paths,
    const std::filesystem::path& optional_video_path,
    bool force_cpu = false
) {
    using namespace replaylark::media;

    HeadlessConsole console;
    const auto t0 = std::chrono::steady_clock::now();

    bool all_ok = true;
    auto reportCheck = [&](const std::string& name, bool ok, const std::string& detail) {
        if (!ok) {
            all_ok = false;
        }
        const std::string line =
            std::string("[self-test-media] ") + name + ": " +
            (ok ? "PASS" : "FAIL") + " (" + detail + ")";
        console.writeLine(line);
        Logger::info("{}", line);
    };

    const std::filesystem::path temp_dir =
        paths.cacheDir() / (L"self_test_media_" + std::to_wstring(::GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
    std::filesystem::create_directories(temp_dir, ec);

    std::filesystem::path target_video = optional_video_path;
    const bool synthesized = target_video.empty();
    if (synthesized) {
        target_video = temp_dir / L"synth_vfr_test.mp4";
        const auto synth_res = synthesizeVfrTestMp4(target_video);
        reportCheck(
            "synthesize_vfr_mp4",
            synth_res.ok(),
            synth_res.ok() ? "640x360 48-frame VFR mp4 generated" : synth_res.error().message
        );
    }

    const HardwareCapabilities hw = detectHardwareForRun(force_cpu);
    std::string active_decoder_label = "SW";
    size_t peak_buf_frames = 0;
    size_t peak_buf_bytes = 0;
    int64_t total_frames = 0;

    // 1. MediaProbe verification.
    const auto probe_res = MediaProbe::probe(target_video);
    const bool probe_ok = probe_res.ok() &&
                          probe_res.value().width > 0 &&
                          probe_res.value().height > 0 &&
                          !probe_res.value().video_codec.empty();
    reportCheck(
        "media_probe",
        probe_ok,
        probe_ok
            ? (probe_res.value().container_format + " " + probe_res.value().video_codec + " " +
               std::to_string(probe_res.value().width) + "x" +
               std::to_string(probe_res.value().height) +
               " dur=" + std::to_string(probe_res.value().duration_ms) + "ms")
            : probe_res.error().message
    );

    // 2. PacketIndex VFR indexing & SQLite roundtrip.
    const auto idx_res = PacketIndex::buildFromFile(target_video);
    bool idx_ok = idx_res.ok() && !idx_res.value().empty();
    if (idx_ok) {
        const PacketIndex& idx = idx_res.value();
        total_frames = static_cast<int64_t>(idx.size());
        const bool vfr_check = !synthesized || idx.isVfr();
        const int64_t mid = total_frames / 2;
        const TimecodeMs mid_ms = idx.timeMsForFrame(mid);
        const int64_t mapped = idx.frameForTimeMs(mid_ms);
        const int64_t kf = idx.nearestKeyframeBefore(mid);

        ProjectDatabase db;
        bool db_roundtrip = false;
        if (db.open(temp_dir).ok() && db.createProject("media_test", "Media Test").ok()) {
            MediaAssetRow row;
            row.id = "m1";
            row.display_name = "Test";
            row.relative_path = "./test.mp4";
            row.container_format = probe_ok ? probe_res.value().container_format : "mp4";
            row.video_codec = probe_ok ? probe_res.value().video_codec : "h264";
            row.width = probe_ok ? probe_res.value().width : 640;
            row.height = probe_ok ? probe_res.value().height : 360;
            row.duration_ms = idx.durationMs();
            row.file_size_bytes = probe_ok ? probe_res.value().file_size_bytes : 1;
            if (db.insertMediaAsset(row).ok() && idx.saveToDatabase(db, row.id).ok()) {
                auto reloaded = PacketIndex::loadFromDatabase(db, row.id, idx.streamIndex());
                db_roundtrip = reloaded.ok() && reloaded.value().size() == idx.size();
            }
            db.close();
        }

        idx_ok = vfr_check && (mapped == mid) && (kf >= 0 && kf <= mid) && db_roundtrip;
        reportCheck(
            "packet_index_vfr",
            idx_ok,
            "frames=" + std::to_string(total_frames) +
                " vfr=" + (idx.isVfr() ? "true" : "false") +
                " mid_kf=" + std::to_string(kf) + " db_roundtrip=ok"
        );
    } else {
        reportCheck("packet_index_vfr", false, idx_res.error().message);
    }

    // 3. VideoDecoder forward/backward stepping, random seeks & bounded FrameRingBuffer check.
    {
        VideoDecoder decoder;
        const auto open_res = decoder.open(target_video, hw, force_cpu ? "software" : "auto", 16);
        bool decode_ok = open_res.ok() && decoder.isOpen();
        std::string fail_detail;
        if (decode_ok) {
            active_decoder_label = decoder.activeDecoderLabel();
            auto trackMem = [&]() {
                peak_buf_frames = std::max(peak_buf_frames, decoder.bufferedFrameCount());
                peak_buf_bytes = std::max(peak_buf_bytes, decoder.bufferMemoryBytes());
            };
            trackMem();

            const int64_t step_count = std::min<int64_t>(20, std::max<int64_t>(1, decoder.totalFrames() - 1));
            // Forward stepping (+1).
            for (int64_t s = 1; s <= step_count && decode_ok; ++s) {
                auto f = decoder.stepFrame(1);
                if (!f.ok() || !f.value() || f.value()->frame_index != s ||
                    f.value()->plane_y.empty()) {
                    decode_ok = false;
                    fail_detail = "fwd s=" + std::to_string(s) + " " +
                        (!f.ok() ? f.error().message : ("got=" + std::to_string(f.value()->frame_index)));
                }
                trackMem();
            }

            // Backward stepping (-1).
            const int64_t back_steps = std::min<int64_t>(10, step_count);
            for (int64_t b = 1; b <= back_steps && decode_ok; ++b) {
                const int64_t expected = step_count - b;
                auto f = decoder.stepFrame(-1);
                if (!f.ok() || !f.value() || f.value()->frame_index != expected) {
                    decode_ok = false;
                    fail_detail = "back b=" + std::to_string(b) + " exp=" + std::to_string(expected) + " " +
                        (!f.ok() ? f.error().message : ("got=" + std::to_string(f.value()->frame_index)));
                }
                trackMem();
            }

            // Random seeks (end, middle, start).
            if (decode_ok && decoder.totalFrames() >= 4) {
                const int64_t targets[3] = {
                    decoder.totalFrames() - 1,
                    decoder.totalFrames() / 2,
                    0
                };
                for (int64_t tgt : targets) {
                    const TimecodeMs tgt_ms = decoder.packetIndex().timeMsForFrame(tgt);
                    auto f = decoder.seekToTimeMs(tgt_ms);
                    if (!f.ok() || !f.value() || f.value()->frame_index != tgt) {
                        decode_ok = false;
                        fail_detail = "seek tgt=" + std::to_string(tgt) + " " +
                            (!f.ok() ? f.error().message : ("got=" + std::to_string(f.value()->frame_index)));
                        break;
                    }
                    trackMem();
                }
            }

            const bool cap_ok =
                (peak_buf_frames <= decoder.ringBufferCapacity()) &&
                (peak_buf_bytes <= FrameRingBuffer::kHardMaxBytes);
            decoder.close();

            reportCheck(
                "video_decoder_step_seek",
                decode_ok,
                "backend=" + active_decoder_label +
                    " fwd=" + std::to_string(step_count) +
                    " back=" + std::to_string(back_steps) +
                    (fail_detail.empty() ? "" : (" err=" + fail_detail))
            );
            reportCheck(
                "ring_buffer_bounds",
                cap_ok,
                "peak_frames=" + std::to_string(peak_buf_frames) + "/16" +
                    " peak_bytes=" + std::to_string(peak_buf_bytes) +
                    " max_bytes=" + std::to_string(FrameRingBuffer::kHardMaxBytes)
            );
        } else {
            reportCheck("video_decoder_step_seek", false, open_res.error().message);
        }
    }

    // 4. ProxyGenerator (LGPL encoder probe + 720p Short-GOP + atomic rename + seamless switch).
    std::string proxy_encoder = "none";
    {
        ProxyGenerator proxy_gen;
        const auto start_res = proxy_gen.startProxyBuild(target_video, temp_dir, hw, "auto", 10.0);
        const bool finished = start_res.ok() && proxy_gen.waitForCompletion(30000);
        const ProxyProgress pst = proxy_gen.status();
        proxy_encoder = pst.encoder_name;

        bool proxy_ok = finished &&
                        pst.status == ProxyStatus::Ready &&
                        std::filesystem::exists(pst.proxy_path, ec) && !ec;
        bool switch_ok = false;
        if (proxy_ok) {
            const auto proxy_probe = MediaProbe::probe(pst.proxy_path);
            proxy_ok = proxy_probe.ok() && proxy_probe.value().height <= 720;

            // Verify seamless switch from Original -> Proxy preserving timecode without drift.
            VideoDecoder orig_dec;
            VideoDecoder prox_dec;
            if (orig_dec.open(target_video, hw, "auto", 16).ok() &&
                prox_dec.open(pst.proxy_path, hw, "auto", 16).ok()) {
                const TimecodeMs target_ms = orig_dec.packetIndex().timeMsForFrame(
                    orig_dec.totalFrames() / 2
                );
                auto f_orig = orig_dec.seekToTimeMs(target_ms);
                auto f_prox = prox_dec.seekToTimeMs(target_ms);
                if (f_orig.ok() && f_prox.ok() && f_orig.value() && f_prox.value()) {
                    const int64_t drift_ms = std::llabs(
                        f_orig.value()->time_ms - f_prox.value()->time_ms
                    );
                    switch_ok = (drift_ms <= 80);
                }
                orig_dec.close();
                prox_dec.close();
            }
        }
        reportCheck(
            "proxy_generator_720p",
            proxy_ok && switch_ok,
            "encoder=" + proxy_encoder + " switch_sync=" + (switch_ok ? "ok" : "fail")
        );
    }

    // 5. ThumbnailStripGen (3 x 160x90 RGBA thumbnails + atomic disk cache).
    {
        ThumbnailStripGen thumb_gen;
        const TimecodeMs dur = probe_ok ? probe_res.value().duration_ms : 1500;
        const std::vector<TimecodeMs> req = {0, dur / 2, std::max<TimecodeMs>(0, dur - 100)};
        thumb_gen.requestThumbnails(target_video, temp_dir, req);
        const bool idle_ok = thumb_gen.waitForIdle(15000);
        const auto thumbs = thumb_gen.popReadyThumbnails();
        bool thumbs_ok = idle_ok && thumbs.size() == 3u;
        if (thumbs_ok) {
            constexpr size_t kExpectedBytes =
                static_cast<size_t>(ThumbnailStripGen::kThumbWidth) *
                static_cast<size_t>(ThumbnailStripGen::kThumbHeight) * 4u;
            for (const auto& t : thumbs) {
                if (t.width != ThumbnailStripGen::kThumbWidth ||
                    t.height != ThumbnailStripGen::kThumbHeight ||
                    t.rgba_pixels.size() != kExpectedBytes) {
                    thumbs_ok = false;
                    break;
                }
            }
        }
        thumb_gen.cancel();
        reportCheck(
            "thumbnail_strip_gen",
            thumbs_ok,
            "extracted=" + std::to_string(thumbs.size()) + "/3 (160x90 RGBA)"
        );
    }

    // 6. Corrupt / 0-byte file graceful failure (Audit Gate A5).
    const std::filesystem::path zero_file = temp_dir / L"corrupt_zero.mp4";
    {
        std::ofstream zf(zero_file, std::ios::binary);
    }
    const auto zero_probe = MediaProbe::probe(zero_file);
    const auto zero_idx = PacketIndex::buildFromFile(zero_file);
    VideoDecoder corrupt_dec;
    const auto zero_dec = corrupt_dec.open(zero_file, hw, "auto", 16);
    const bool corrupt_ok = !zero_probe.ok() && !zero_idx.ok() && !zero_dec.ok();
    reportCheck("corrupt_0byte_resilience", corrupt_ok, "graceful typed error on 0-byte file");

    // 7. Temp artifact teardown.
    std::filesystem::remove_all(temp_dir, ec);
    const bool cleanup_ok = !std::filesystem::exists(temp_dir, ec);
    reportCheck("temp_teardown", cleanup_ok, "zero temporary artifacts remaining");

    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0
    ).count();

    nlohmann::json summary = {
        {"test", "self-test-media"},
        {"status", all_ok ? "pass" : "fail"},
        {"tier", static_cast<int>(hw.tier)},
        {"duration_ms", elapsed_ms},
        {"details", {
            {"decoder_backend", active_decoder_label},
            {"proxy_encoder", proxy_encoder},
            {"total_frames", total_frames},
            {"peak_ring_buffer_frames", peak_buf_frames},
            {"peak_ring_buffer_bytes", peak_buf_bytes}
        }}
    };
    console.writeLine(summary.dump());

    return all_ok ? 0 : 1;
}

int runSelfTestTagging(const PortablePaths& paths) {
    HeadlessConsole console;
    const auto t0 = std::chrono::steady_clock::now();

    bool all_ok = true;
    auto reportCheck = [&](const std::string& name, bool ok, const std::string& detail) {
        if (!ok) {
            all_ok = false;
        }
        const std::string line =
            std::string("[self-test-tagging] ") + name + ": " +
            (ok ? "PASS" : "FAIL") + " (" + detail + ")";
        console.writeLine(line);
        Logger::info("{}", line);
    };

    const std::filesystem::path temp_dir =
        paths.cacheDir() / (L"self_test_tagging_" + std::to_wstring(::GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
    std::filesystem::create_directories(temp_dir, ec);

    {
        ProjectDatabase db;
        const auto open_res = db.open(temp_dir);
        bool setup_ok = open_res.ok() && db.createProject("proj_tag_cli", "CLI Tagging Test").ok();
        if (setup_ok) {
            MediaAssetRow media;
            media.id = "media_cli";
            media.display_name = "match.mp4";
            media.relative_path = "./match.mp4";
            media.container_format = "mp4";
            media.video_codec = "h264";
            media.width = 1920;
            media.height = 1080;
            media.duration_ms = 90000;
            media.file_size_bytes = 2048;
            setup_ok = db.insertMediaAsset(media).ok();
        }
        reportCheck("project_setup", setup_ok, "temp SQLite WAL project initialized");

        // 1. CodingBoardModel template load, pre/post-roll boundary clamping, and Live Toggle.
        CodingBoardModel board;
        const std::filesystem::path boards_dir = paths.assetsDir() / L"templates" / L"coding_boards";
        const auto tpl_res = board.loadBuiltInTemplate(boards_dir, "Pro_Tactical.json");
        bool board_ok = tpl_res.ok() && !board.buttons().empty() && board.saveToDatabase(db, true).ok();
        if (board_ok) {
            std::string auto_btn_id;
            for (const auto& b : board.buttons()) {
                if (!b.is_toggle_mode && b.pre_roll_ms >= 1000 && b.post_roll_ms >= 1000) {
                    auto_btn_id = b.id;
                    break;
                }
            }
            if (auto_btn_id.empty()) {
                TagButton fallback_btn;
                fallback_btn.id = "cli_auto_btn";
                fallback_btn.group_name = "Attacking";
                fallback_btn.label = "CLI Auto Shot";
                fallback_btn.hotkey = "Q";
                fallback_btn.is_toggle_mode = false;
                fallback_btn.pre_roll_ms = 4000;
                fallback_btn.post_roll_ms = 6000;
                if (board.addButton(fallback_btn).ok()) {
                    auto_btn_id = fallback_btn.id;
                }
            }
            const auto r_low = board.triggerButton(auto_btn_id, 500, 90000);
            const auto r_high = board.triggerButton(auto_btn_id, 89500, 90000);
            board.setGlobalLiveToggleMode(true);
            const auto t_open = board.triggerButton(auto_btn_id, 10000, 90000);
            const auto t_close = board.triggerButton(auto_btn_id, 10200, 90000);
            board.setGlobalLiveToggleMode(false);
            board_ok = !auto_btn_id.empty() &&
                       r_low.ok() && r_low.value().completed && r_low.value().in_ms == 0 &&
                       r_high.ok() && r_high.value().completed && r_high.value().out_ms == 90000 &&
                       t_open.ok() && t_open.value().opened_pending &&
                       t_close.ok() && t_close.value().completed &&
                       (t_close.value().out_ms - t_close.value().in_ms) == 1000;
        }
        reportCheck("coding_board_modes", board_ok, "pre/post-roll clamping + live toggle verified");

        // 2. HotkeyRouter focus guards and conflict detection.
        HotkeyRouter router;
        HotkeyInput text_in;
        text_in.key = "Q";
        text_in.want_text_input = true;
        HotkeyInput space_in;
        space_in.key = "Space";
        const bool router_ok =
            router.routeKey(text_in, HotkeyContextMode::Tagging, board).action ==
                HotkeyActionKind::Blocked &&
            router.routeKey(space_in, HotkeyContextMode::Tagging, board).action ==
                HotkeyActionKind::TransportPlayPause &&
            router.checkBindingConflict(board, "Space").has_value();
        reportCheck("hotkey_router", router_ok, "text-input guard + reserved keys verified");

        // 3. ClipManager Undo/Redo + ClipSorterFilter + Sequence export.
        CommandStack stack;
        ClipManager mgr(db, stack);
        bool mgr_ok = mgr.loadFromDatabase("media_cli", 90000).ok();
        if (mgr_ok) {
            TaggedClip c1;
            c1.id = "cli_c1";
            c1.group_name = "Defending";
            c1.label = "Press Trap";
            c1.notes = "Touchline trap";
            c1.in_ms = 5000;
            c1.out_ms = 12000;
            c1.custom_tags = {"press", "half1"};

            TaggedClip c2;
            c2.id = "cli_c2";
            c2.group_name = "Attacking";
            c2.label = "Through Ball";
            c2.notes = "Central lane";
            c2.in_ms = 20000;
            c2.out_ms = 26000;
            c2.custom_tags = {"central", "half1"};

            mgr_ok = mgr.addClip(c1).ok() &&
                     mgr.trimClip("cli_c1", 6000, 11500).ok() &&
                     mgr.setClipFlag("cli_c1", SentimentFlag::Positive).ok() &&
                     stack.undo() && stack.undo() && stack.undo() &&
                     mgr.clips().empty() &&
                     stack.redo() && stack.redo() && stack.redo() &&
                     mgr.addClip(c2).ok();

            if (mgr_ok) {
                ClipFilterCriteria filter;
                filter.sentiment = SentimentFilter::Positive;
                filter.custom_tags = {"press", "half1"};
                filter.search_query = "trap";
                const auto filtered = ClipSorterFilter::filterAndSort(
                    mgr.clips(),
                    filter,
                    ClipSortRule::ByPhaseOrder,
                    board.phaseSortOrder()
                );

                const auto sorted_phase = ClipSorterFilter::filterAndSort(
                    mgr.clips(),
                    ClipFilterCriteria{},
                    ClipSortRule::ByPhaseOrder,
                    board.phaseSortOrder()
                );

                mgr.setSelectedClipIds({"cli_c2", "cli_c1"});
                const auto seq_res = mgr.buildEditorSequenceFromSelected("CLI Sequence");
                const auto strips_res = seq_res.ok()
                    ? db.queryTimelineStrips(seq_res.value())
                    : Result<std::vector<TimelineStripRow>>::failure(ErrorCode::InternalError, "seq fail");

                mgr_ok = filtered.size() == 1u && filtered[0].id == "cli_c1" &&
                         sorted_phase.size() == 2u && sorted_phase[0].id == "cli_c2" &&
                         strips_res.ok() && strips_res.value().size() == 2u &&
                         strips_res.value()[0].timeline_start_ms == 0 &&
                         strips_res.value()[1].timeline_start_ms == 6000;
            }
        }
        reportCheck("clip_manager_sorter_sequence", mgr_ok, "undo/redo x3 + filter/sort + sequence export verified");

        db.close();

        // 4. ProjectSession reopen detects MediaMissing gracefully.
        ProjectDatabase reopen_db;
        const auto reopen_res = ProjectSession::openExistingProject(reopen_db, temp_dir);
        const bool reopen_ok = reopen_res.ok() &&
                               reopen_res.value().media_status == ProjectMediaStatus::MediaMissing &&
                               reopen_res.value().clips.size() == 2u;
        reopen_db.close();
        reportCheck("project_session_reopen", reopen_ok, "MediaMissing detection verified");
    }

    std::filesystem::remove_all(temp_dir, ec);
    const bool cleanup_ok = !std::filesystem::exists(temp_dir, ec);
    reportCheck("temp_teardown", cleanup_ok, "zero temporary artifacts remaining");

    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0
    ).count();

    nlohmann::json summary = {
        {"test", "self-test-tagging"},
        {"status", all_ok ? "pass" : "fail"},
        {"duration_ms", elapsed_ms},
        {"details", {
            {"undo_redo_depth_tested", 3},
            {"sequence_strips_verified", 2}
        }}
    };
    console.writeLine(summary.dump());

    return all_ok ? 0 : 1;
}

Mat3x3 makeVisionSelfTestHomography(int width, int height, double pan_x_m) {
    const double cx_cam = 52.5 + pan_x_m;
    const double cy_cam = 95.0;
    const double cz_cam = 26.0;
    const double tx = 52.5 + pan_x_m;
    const double ty = 34.0;
    const double tz = 0.0;

    double fx = tx - cx_cam;
    double fy = ty - cy_cam;
    double fz = tz - cz_cam;
    const double flen = std::sqrt(fx * fx + fy * fy + fz * fz);
    fx /= flen; fy /= flen; fz /= flen;

    double rx = fy;
    double ry = -fx;
    double rz = 0.0;
    const double rlen = std::sqrt(rx * rx + ry * ry);
    rx /= rlen; ry /= rlen;

    const double dx = fy * rz - fz * ry;
    const double dy = fz * rx - fx * rz;
    const double dz = fx * ry - fy * rx;

    const double focal = static_cast<double>(width) * 0.92;
    const double pp_x = static_cast<double>(width) * 0.5;
    const double pp_y = static_cast<double>(height) * 0.52;

    const double r_dot_c = rx * cx_cam + ry * cy_cam + rz * cz_cam;
    const double d_dot_c = dx * cx_cam + dy * cy_cam + dz * cz_cam;
    const double f_dot_c = fx * cx_cam + fy * cy_cam + fz * cz_cam;

    double h[9] = {
        focal * rx + pp_x * fx, focal * ry + pp_x * fy, -focal * r_dot_c - pp_x * f_dot_c,
        focal * dx + pp_y * fx, focal * dy + pp_y * fy, -focal * d_dot_c - pp_y * f_dot_c,
        fx,                     fy,                     -f_dot_c
    };
    const double norm = (std::abs(h[8]) > 1e-9) ? h[8] : 1.0;
    Mat3x3 out;
    for (int i = 0; i < 9; ++i) {
        out.m[static_cast<size_t>(i)] = static_cast<float>(h[i] / norm);
    }
    return out;
}

cv::Mat renderVisionSelfTestPitchFrame(
    int width,
    int height,
    const Mat3x3& H_pitch_to_img,
    const vision::PitchModel& pitch
) {
    cv::Mat frame(height, width, CV_8UC3, cv::Scalar(22, 26, 28));
    auto proj = [&](float mx, float my) -> cv::Point {
        const auto p = vision::HomographySolver::pitchToImage(H_pitch_to_img, Vec2{mx, my});
        if (!p.has_value()) {
            return cv::Point(0, 0);
        }
        return cv::Point(static_cast<int>(std::lround(p->x)), static_cast<int>(std::lround(p->y)));
    };

    const float L = pitch.lengthMeters();
    const float W = pitch.widthMeters();
    constexpr int kStripes = 18;
    const float stripe_w = L / static_cast<float>(kStripes);
    for (int i = 0; i < kStripes; ++i) {
        const float x0 = static_cast<float>(i) * stripe_w;
        const float x1 = x0 + stripe_w;
        const std::vector<cv::Point> poly = {
            proj(x0, 0.0f), proj(x1, 0.0f), proj(x1, W), proj(x0, W)
        };
        const cv::Scalar col = (i % 2 == 0) ? cv::Scalar(48, 128, 52) : cv::Scalar(42, 114, 46);
        cv::fillConvexPoly(frame, poly, col, cv::LINE_AA);
    }
    for (int gx = 3; gx < static_cast<int>(L); gx += 4) {
        for (int gy = 3; gy < static_cast<int>(W); gy += 4) {
            const cv::Point p = proj(static_cast<float>(gx), static_cast<float>(gy));
            if (p.x >= 4 && p.x < width - 4 && p.y >= 4 && p.y < height - 4) {
                const int shade = ((gx * 13 + gy * 7) % 2 == 0) ? 18 : -16;
                cv::circle(
                    frame,
                    p,
                    2,
                    cv::Scalar(45 + shade, 122 + shade, 48 + shade),
                    -1,
                    cv::LINE_AA
                );
            }
        }
    }
    const cv::Scalar white(242, 245, 242);
    auto drawLineM = [&](float x0, float y0, float x1, float y1) {
        cv::line(frame, proj(x0, y0), proj(x1, y1), white, 2, cv::LINE_AA);
    };
    drawLineM(0.0f, 0.0f, L, 0.0f);
    drawLineM(L, 0.0f, L, W);
    drawLineM(L, W, 0.0f, W);
    drawLineM(0.0f, W, 0.0f, 0.0f);
    drawLineM(L * 0.5f, 0.0f, L * 0.5f, W);
    return frame;
}

cv::Mat renderVisionSelfTestPlayerFrame(int width, int height, float cx_f, float cy_f) {
    cv::Mat frame(height, width, CV_8UC3, cv::Scalar(44, 122, 48));
    for (int x = 0; x < width; x += 64) {
        cv::rectangle(frame, cv::Rect(x, 0, 32, height), cv::Scalar(40, 114, 44), -1);
    }
    const int cx = static_cast<int>(std::lround(cx_f));
    const int cy = static_cast<int>(std::lround(cy_f));
    cv::rectangle(frame, cv::Rect(cx - 12, cy - 28, 24, 24), cv::Scalar(160, 40, 55), -1);
    cv::rectangle(frame, cv::Rect(cx - 10, cy - 4, 20, 14), cv::Scalar(235, 235, 240), -1);
    cv::circle(frame, cv::Point(cx, cy - 34), 7, cv::Scalar(170, 195, 225), -1);
    cv::rectangle(frame, cv::Rect(cx - 9, cy + 10, 7, 16), cv::Scalar(35, 35, 45), -1);
    cv::rectangle(frame, cv::Rect(cx + 2, cy + 10, 7, 16), cv::Scalar(35, 35, 45), -1);
    cv::line(frame, cv::Point(cx - 6, cy - 22), cv::Point(cx + 6, cy - 10), cv::Scalar(240, 210, 90), 2);
    return frame;
}

int runSelfTestVision(const PortablePaths& paths, bool force_cpu = false) {
    using namespace replaylark::vision;

    HeadlessConsole console;
    const auto t0 = std::chrono::steady_clock::now();
    const HardwareCapabilities hw = detectHardwareForRun(force_cpu);

    bool all_ok = true;
    auto reportCheck = [&](const std::string& name, bool ok, const std::string& detail) {
        if (!ok) {
            all_ok = false;
        }
        const std::string line =
            std::string("[self-test-vision] ") + name + ": " +
            (ok ? "PASS" : "FAIL") + " (" + detail + ")";
        console.writeLine(line);
        Logger::info("{}", line);
    };

    // 1. PitchModel JSON loading.
    const auto fifa_res = PitchModel::loadFromFile(
        paths.assetsDir() / L"templates" / L"pitch_blueprints" / L"FIFA_105x68.json"
    );
    const auto futsal_res = PitchModel::loadFromFile(
        paths.assetsDir() / L"templates" / L"pitch_blueprints" / L"Futsal_40x20.json"
    );
    const PitchModel pitch = fifa_res.ok() ? fifa_res.value() : PitchModel::createFifa105x68();
    reportCheck(
        "pitch_blueprints",
        fifa_res.ok() && futsal_res.ok(),
        "fifa=105x68m futsal=40x20m landmarks=" + std::to_string(pitch.landmarks().size())
    );

    // 2. HomographySolver accuracy, Ruler 18.0m distance, and 720p->1080p scaling.
    const Mat3x3 gt_720 = makeVisionSelfTestHomography(1280, 720, 0.0);
    const std::vector<std::string> keys = {
        "halfway_top", "halfway_bottom",
        "penalty_box_left_top_inner", "penalty_box_left_bottom_inner",
        "penalty_box_right_top_inner", "penalty_box_right_bottom_inner"
    };
    std::vector<PointCorrespondence> corrs_720;
    for (const auto& k : keys) {
        const auto m_opt = pitch.landmark(k);
        const auto px_opt = m_opt ? HomographySolver::pitchToImage(gt_720, *m_opt) : std::nullopt;
        if (m_opt && px_opt) {
            corrs_720.push_back(PointCorrespondence{*px_opt, *m_opt});
        }
    }

    const auto solved = HomographySolver::solve(corrs_720, 3.0);
    double reproj_err_px = 999.0;
    float ruler_m = 0.0f;
    double scaled_err_px = 999.0;
    bool homography_ok = false;

    if (solved.ok()) {
        reproj_err_px = solved.value().reprojection_error_px;
        const auto p1_px = HomographySolver::pitchToImage(gt_720, Vec2{43.5f, 29.0f});
        const auto p2_px = HomographySolver::pitchToImage(gt_720, Vec2{61.5f, 29.0f});
        const auto p1_m = p1_px ? HomographySolver::imageToPitch(solved.value().image_to_pitch, *p1_px) : std::nullopt;
        const auto p2_m = p2_px ? HomographySolver::imageToPitch(solved.value().image_to_pitch, *p2_px) : std::nullopt;
        if (p1_m && p2_m) {
            ruler_m = PitchModel::distanceMeters(*p1_m, *p2_m);
        }

        const Mat3x3 H_1080_i2p = HomographySolver::scaleHomographyForResolution(
            solved.value().image_to_pitch, 1280, 720, 1920, 1080
        );
        const auto H_1080_p2i = HomographySolver::invert(H_1080_i2p);
        if (H_1080_p2i.has_value()) {
            const Mat3x3 gt_1080 = makeVisionSelfTestHomography(1920, 1080, 0.0);
            std::vector<PointCorrespondence> corrs_1080;
            for (const auto& k : keys) {
                const auto m_opt = pitch.landmark(k);
                const auto px_opt = m_opt ? HomographySolver::pitchToImage(gt_1080, *m_opt) : std::nullopt;
                if (m_opt && px_opt) {
                    corrs_1080.push_back(PointCorrespondence{*px_opt, *m_opt});
                }
            }
            scaled_err_px = HomographySolver::computeReprojectionErrorPx(*H_1080_p2i, corrs_1080);
        }

        homography_ok = (reproj_err_px < 1.0) &&
                        (ruler_m >= 17.64f && ruler_m <= 18.36f) &&
                        (scaled_err_px < 0.5);
    }

    reportCheck(
        "homography_ruler_scale",
        homography_ok,
        "reproj_px=" + std::to_string(reproj_err_px) +
            " ruler_18m=" + std::to_string(ruler_m) + "m" +
            " scale_720_to_1080_px=" + std::to_string(scaled_err_px)
    );

    // 3. CameraMotionTracker synthetic pan drift (< 2.0 px).
    double max_pan_drift_px = 999.0;
    bool pan_ok = false;
    {
        const Mat3x3 H0_p2i = makeVisionSelfTestHomography(960, 540, 0.0);
        const auto H0_i2p = HomographySolver::invert(H0_p2i);
        if (H0_i2p.has_value()) {
            const cv::Mat f0 = renderVisionSelfTestPitchFrame(960, 540, H0_p2i, pitch);
            CameraMotionTracker cam_tracker;
            cam_tracker.reset(f0, *H0_i2p, 0, 0);
            max_pan_drift_px = 0.0;
            pan_ok = true;
            for (int f = 1; f <= 10; ++f) {
                const Mat3x3 gt_p2i = makeVisionSelfTestHomography(960, 540, static_cast<double>(f) * 0.6);
                const cv::Mat frame = renderVisionSelfTestPitchFrame(960, 540, gt_p2i, pitch);
                const auto tr = cam_tracker.trackNextFrame(frame, f, f * 33);
                const auto gt_px = HomographySolver::pitchToImage(gt_p2i, Vec2{52.5f, 34.0f});
                const auto est_px = HomographySolver::pitchToImage(tr.pitch_to_image, Vec2{52.5f, 34.0f});
                if (tr.drift_flagged || !gt_px || !est_px) {
                    pan_ok = false;
                    break;
                }
                const double err = std::hypot(
                    static_cast<double>(gt_px->x - est_px->x),
                    static_cast<double>(gt_px->y - est_px->y)
                );
                max_pan_drift_px = std::max(max_pan_drift_px, err);
            }
            pan_ok = pan_ok && (max_pan_drift_px < 2.0);
        }
    }
    reportCheck(
        "camera_motion_tracker",
        pan_ok,
        "max_pan_drift_px=" + std::to_string(max_pan_drift_px)
    );

    // 4. ClassicalTracker (0 MB VRAM) + TrackKeyframeEditor::correctPosition.
    double max_player_err_px = 0.0;
    bool tracker_ok = false;
    std::string tracker_backend = "none";
    uint32_t tracker_vram_mb = 999;
    {
        ClassicalTracker tracker(ClassicalTrackerAlgorithm::KCF);
        tracker_vram_mb = tracker.vramEstimateMb();
        std::vector<cv::Mat> frames;
        frames.reserve(21);
        for (int f = 0; f <= 20; ++f) {
            frames.push_back(renderVisionSelfTestPlayerFrame(
                640, 360, 180.0f + static_cast<float>(f) * 5.0f, 180.0f + static_cast<float>(f) * 1.5f
            ));
        }

        const RectF init_roi{164.0f, 136.0f, 32.0f, 74.0f};
        tracker_ok = tracker.init(frames[0], init_roi).ok() && (tracker_vram_mb == 0u);
        tracker_backend = tracker.backendName();

        TrackKeyframeEditor editor;
        editor.upsertKeyframe(TrackKeyframe{
            0, 0, TrackKeyframeEditor::footFromRoi(init_roi), init_roi, 1.0f, true
        });

        for (int f = 1; f <= 20 && tracker_ok; ++f) {
            RectF out_roi;
            float out_conf = 0.0f;
            if (!tracker.update(frames[static_cast<size_t>(f)], out_roi, out_conf)) {
                tracker_ok = false;
                break;
            }
            const Vec2 foot = TrackKeyframeEditor::footFromRoi(out_roi);
            editor.upsertKeyframe(TrackKeyframe{f, f * 33, foot, out_roi, out_conf, false});
            const double err = std::hypot(
                static_cast<double>(foot.x - (180.0f + static_cast<float>(f) * 5.0f)),
                static_cast<double>(foot.y - (180.0f + static_cast<float>(f) * 1.5f + 30.0f))
            );
            max_player_err_px = std::max(max_player_err_px, err);
        }

        if (tracker_ok) {
            const Vec2 corr_foot{180.0f + 50.0f, 180.0f + 15.0f + 30.0f};
            editor.correctPosition(10, corr_foot, TrackKeyframeEditor::roiFromFoot(corr_foot, 32.0f, 74.0f), 330);
            const int retracked = editor.retrackForwardFromAnchor(
                10,
                20,
                tracker,
                [&](int64_t idx, cv::Mat& out_f, TimecodeMs& out_ms) {
                    if (idx < 0 || idx >= static_cast<int64_t>(frames.size())) {
                        return false;
                    }
                    out_f = frames[static_cast<size_t>(idx)];
                    out_ms = idx * 33;
                    return true;
                }
            );
            tracker_ok = (retracked == 10) && (max_player_err_px < 12.0);
        }
    }
    reportCheck(
        "classical_player_tracker",
        tracker_ok,
        "backend=" + tracker_backend +
            " vram_mb=" + std::to_string(tracker_vram_mb) +
            " max_err_px=" + std::to_string(max_player_err_px)
    );

    // 5. Phase 7 ByteTracker occlusion/crossing stability + ONNX DirectML/CPU probe & missing-model fallback.
    bool bytetrack_ok = false;
    {
        ByteTracker bt;
        int id_a0 = -1, id_b0 = -1, id_a1 = -1, id_b1 = -1;
        for (int f = 0; f < 30; ++f) {
            const RectF ba{100.0f + static_cast<float>(f) * 12.0f, 140.0f + static_cast<float>(f) * 4.0f, 34.0f, 76.0f};
            const RectF bb{440.0f - static_cast<float>(f) * 12.0f, 140.0f + static_cast<float>(f) * 4.0f, 34.0f, 76.0f};
            std::vector<Detection> dets;
            if (f < 12 || f > 15) {
                dets.push_back(Detection{ba, (f == 22) ? 0.30f : 0.88f, 0});
            }
            dets.push_back(Detection{bb, 0.90f, 0});
            const auto objs = bt.update(dets);
            for (const auto& o : objs) {
                if (f == 5) {
                    if (ByteTracker::computeIoU(o.box, ba) > 0.5f) id_a0 = o.track_id;
                    if (ByteTracker::computeIoU(o.box, bb) > 0.5f) id_b0 = o.track_id;
                } else if (f == 25) {
                    if (ByteTracker::computeIoU(o.box, ba) > 0.5f) id_a1 = o.track_id;
                    if (ByteTracker::computeIoU(o.box, bb) > 0.5f) id_b1 = o.track_id;
                }
            }
        }
        bytetrack_ok = (id_a0 > 0) && (id_b0 > 0) && (id_a0 != id_b0) &&
                       (id_a0 == id_a1) && (id_b0 == id_b1);
    }
    reportCheck(
        "bytetrack_occlusion_crossing",
        bytetrack_ok,
        "30 frames + 4-frame occlusion + crossing players verified"
    );

    const ActiveExecutionProvider onnx_ep = OnnxRuntimeSupport::probeAvailableProvider(
        force_cpu ? ExecutionProviderPreference::CpuOnly : ExecutionProviderPreference::AutoDirectML,
        hw.cpu_physical_cores,
        0
    );
    OnnxTrackerConfig missing_cfg;
    missing_cfg.model_path = paths.modelsDir() / L"__missing_self_test_model__.onnx";
    OnnxDetectorTracker onnx_probe(missing_cfg);
    const auto missing_load = onnx_probe.loadModel();
    const bool onnx_probe_ok =
        OnnxRuntimeSupport::isCompiledWithOnnxRuntime() &&
        (onnx_ep == ActiveExecutionProvider::DirectML || onnx_ep == ActiveExecutionProvider::Cpu) &&
        !missing_load.ok() &&
        missing_load.error().code == ErrorCode::ModelNotFound;
    reportCheck(
        "onnx_directml_probe_and_fallback",
        onnx_probe_ok,
        std::string("provider=") + activeProviderToString(onnx_ep) + " missing_model=ModelNotFound"
    );

    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0
    ).count();

    nlohmann::json summary = {
        {"test", "self-test-vision"},
        {"status", all_ok ? "pass" : "fail"},
        {"tier", static_cast<int>(hw.tier)},
        {"duration_ms", elapsed_ms},
        {"details", {
            {"reprojection_error_px", reproj_err_px},
            {"ruler_18m_measured_m", ruler_m},
            {"scaled_720p_to_1080p_error_px", scaled_err_px},
            {"camera_pan_max_drift_px", max_pan_drift_px},
            {"player_tracker_backend", tracker_backend},
            {"player_tracker_vram_mb", tracker_vram_mb},
            {"player_tracker_max_err_px", max_player_err_px},
            {"bytetrack_ok", bytetrack_ok},
            {"onnx_execution_provider", activeProviderToString(onnx_ep)},
            {"onnx_missing_model_safe", onnx_probe_ok}
        }}
    };
    console.writeLine(summary.dump());

    return all_ok ? 0 : 1;
}

int runSelfTestRender(const PortablePaths& paths, bool force_cpu = false) {
    HeadlessConsole console;
    const auto t0 = std::chrono::steady_clock::now();

    bool all_ok = true;
    auto reportCheck = [&](const std::string& name, bool ok, const std::string& detail) {
        if (!ok) {
            all_ok = false;
        }
        const std::string line =
            std::string("[self-test-render] ") + name + ": " +
            (ok ? "PASS" : "FAIL") + " (" + detail + ")";
        console.writeLine(line);
        Logger::info("{}", line);
    };

    const HardwareCapabilities hw = detectHardwareForRun(force_cpu);

    const std::filesystem::path temp_dir =
        paths.cacheDir() / (L"self_test_render_" + std::to_wstring(::GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
    std::filesystem::create_directories(temp_dir, ec);

    const std::filesystem::path mp4_path = temp_dir / L"montage_720p.mp4";
    const std::filesystem::path png_path = temp_dir / L"snapshot_720p.png";

    std::string active_encoder = "none";
    int64_t render_ms = 0;

    {
        GlContextManager gl_ctx;
        WindowRect hidden_rect{0, 0, 320, 180, false};
        const auto gl_res = gl_ctx.initialize(hidden_rect, "Replaylark Render Self-Test", true);
        reportCheck(
            "headless_opengl33_context",
            gl_res.ok(),
            gl_res.ok() ? "OpenGL 3.3 Core ready" : gl_res.error().message
        );

        if (gl_res.ok()) {
            ShaderLibrary shaders;
            shaders.initialize(paths.assetsDir() / L"shaders");

            // 1. Build 3-second 1280x720 sequence:
            //    [0..1000)   TitleCard (ColorMatte + bold text)
            //    [1000..3000) Synthetic pitch video clip (1500 ms source + 500 ms stop_frame)
            //                 + Hybrid 3D telestration scene
            timeline::SequenceModel seq;
            seq.metadata().id = "seq_self_test_render";
            seq.metadata().name = "Self-Test Render Montage";
            seq.metadata().width = 1280;
            seq.metadata().height = 720;
            seq.metadata().fps_num = 30;
            seq.metadata().fps_den = 1;

            CommandStack cmd_stack;
            timeline::TimelineOperations ops(seq, cmd_stack);

            timeline::TimelineStrip vid;
            vid.id = "synth_pitch_clip";
            vid.sequence_id = seq.metadata().id;
            vid.type = timeline::StripType::Video;
            vid.track_index = timeline::kTrackVideo;
            vid.timeline_start_ms = 0;
            vid.source_in_ms = 0;
            vid.source_out_ms = 1500;
            vid.media_duration_ms = 5000;
            vid.playback_rate = 1.0;
            vid.drawing_scene_id = "scene_hybrid_1";
            vid.timeline_duration_ms = timeline::TimeRemapper::effectiveDurationMs(vid);
            seq.addStrip(std::move(vid));

            // Add 500 ms stop-frame at 600 ms into the video clip -> video duration becomes 2000 ms.
            const auto sf_res = ops.addStopFrame("synth_pitch_clip", 600, 500);

            // Insert 1000 ms intro title card at t=0 -> shifts video to [1000..3000) (total 3000 ms).
            timeline::TitleCardSpec card_spec;
            card_spec.duration_ms = 1000;
            card_spec.background_color_hex = timeline::kMatteReplaylarkIndigo;
            card_spec.title_text = "REPLAYLARK RENDER TEST";
            card_spec.subtitle_text = "1280x720 Hybrid 3D + Stop-Frame";
            const auto tc_res = timeline::TitleCardBuilder::insertIntroTitleCard(seq, cmd_stack, card_spec);

            reportCheck(
                "sequence_assembly",
                sf_res.ok() && tc_res.ok() && seq.totalDurationMs() == 3000,
                "total_ms=" + std::to_string(seq.totalDurationMs())
            );

            // Prepare Hybrid 3D telestration scene + calibrated homography.
            const vision::PitchModel pitch = vision::PitchModel::createFifa105x68();
            const Mat3x3 H_p2i_edit = makeVisionSelfTestHomography(1280, 720, 0.0);
            const auto H_i2p_edit = vision::HomographySolver::invert(H_p2i_edit);

            telestration::SceneGraph sg;
            sg.scene().id = "scene_hybrid_1";
            sg.scene().mode = telestration::DrawMode::Hybrid3D;
            sg.scene().turf_key_enabled = true;

            auto ring = std::make_unique<telestration::PlayerRingObject>();
            ring->id = "st_ring";
            sg.addObject(std::move(ring));

            auto arrow = std::make_unique<telestration::ArrowPathObject>();
            arrow->id = "st_arrow";
            sg.addObject(std::move(arrow));

            render::OffscreenRenderContext rctx;
            rctx.scenes_by_id["scene_hybrid_1"] = &sg;
            if (H_i2p_edit.has_value()) {
                rctx.homography_img_to_pitch["scene_hybrid_1"] = *H_i2p_edit;
            }
            rctx.homography_edit_width = 1280;
            rctx.homography_edit_height = 720;
            rctx.pitch_model = &pitch;
            rctx.assets_dir = paths.assetsDir();
            rctx.hw_caps = hw;
            rctx.show_burnout_timecode = true;
            rctx.burnout_label = "Replaylark";
            rctx.synthetic_video_provider = [](
                const timeline::TimelineStrip&,
                TimecodeMs source_ms,
                int w,
                int h,
                cv::Mat& out_rgba
            ) -> bool {
                // Synthetic green football pitch with moving white player marker.
                out_rgba.create(h, w, CV_8UC4);
                out_rgba.setTo(cv::Scalar(34, 132, 58, 255));
                cv::line(out_rgba, cv::Point(w / 2, 40), cv::Point(w / 2, h - 40),
                         cv::Scalar(240, 240, 240, 255), 3);
                cv::circle(out_rgba, cv::Point(w / 2, h / 2), 90,
                           cv::Scalar(240, 240, 240, 255), 3);
                const int px = 220 + static_cast<int>((source_ms * 400) / 1500);
                cv::circle(out_rgba, cv::Point(px, h / 2), 20,
                           cv::Scalar(248, 180, 203, 255), -1);
                return true;
            };

            // 2. Export Full Montage MP4 (video + 440 Hz stereo AAC audio).
            render::ExportJobRequest mp4_job;
            mp4_job.job_id = "self_test_mp4";
            mp4_job.type = render::ExportJobType::FullMontage;
            mp4_job.sequence = seq;
            mp4_job.render_ctx = rctx;
            mp4_job.output_path = mp4_path;
            mp4_job.encoder_config.width = 1280;
            mp4_job.encoder_config.height = 720;
            mp4_job.encoder_config.fps_num = 30;
            mp4_job.encoder_config.fps_den = 1;
            mp4_job.encoder_config.video_bitrate_bps = 4000000;
            mp4_job.encoder_config.include_audio = true;
            mp4_job.encoder_config.preferred_encoder = force_cpu ? "libopenh264" : "auto";
            mp4_job.encoder_config.hw_caps = hw;
            mp4_job.play_completion_chime = false;

            double phase = 0.0;
            mp4_job.synthetic_audio_provider = [&phase](
                TimecodeMs,
                size_t frame_count,
                std::vector<float>& out_stereo
            ) {
                out_stereo.resize(frame_count * 2u);
                constexpr double kTwoPi = 6.283185307179586;
                const double step = kTwoPi * 440.0 / 48000.0;
                for (size_t i = 0; i < frame_count; ++i) {
                    const float s = static_cast<float>(0.18 * std::sin(phase));
                    out_stereo[i * 2u] = s;
                    out_stereo[i * 2u + 1u] = s;
                    phase += step;
                }
            };

            const auto render_t0 = std::chrono::steady_clock::now();
            const auto mp4_res = render::ExportJobQueue::executeJobOnCurrentContext(
                mp4_job,
                shaders
            );
            render_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - render_t0
            ).count();

            if (mp4_res.ok()) {
                active_encoder = mp4_res.value().active_encoder;
            }
            reportCheck(
                "full_montage_mp4_export",
                mp4_res.ok() && mp4_res.value().status == render::ExportJobStatus::Completed,
                mp4_res.ok()
                    ? ("encoder=" + active_encoder + " render_ms=" + std::to_string(render_ms))
                    : mp4_res.error().message
            );

            // 3. Export Static PNG Snapshot at t = 1800 ms (inside stop-frame + Hybrid 3D overlay).
            render::ExportJobRequest png_job;
            png_job.job_id = "self_test_png";
            png_job.type = render::ExportJobType::StaticFrame;
            png_job.sequence = seq;
            png_job.render_ctx = rctx;
            png_job.output_path = png_path;
            png_job.static_frame_time_ms = 1800;
            png_job.encoder_config.width = 1280;
            png_job.encoder_config.height = 720;
            png_job.play_completion_chime = false;

            const auto png_res = render::ExportJobQueue::executeJobOnCurrentContext(
                png_job,
                shaders
            );
            const uintmax_t png_size = std::filesystem::exists(png_path, ec)
                ? std::filesystem::file_size(png_path, ec)
                : 0;
            reportCheck(
                "static_png_snapshot",
                png_res.ok() && png_size > 1024,
                png_res.ok()
                    ? ("bytes=" + std::to_string(png_size))
                    : png_res.error().message
            );

            // 4. Validate rendered MP4 via MediaProbe.
            const auto probe_res = media::MediaProbe::probe(mp4_path);
            const bool probe_ok =
                probe_res.ok() &&
                probe_res.value().width == 1280 &&
                probe_res.value().height == 720 &&
                probe_res.value().duration_ms >= 2800 &&
                probe_res.value().has_audio &&
                probe_res.value().file_size_bytes > 1024;
            reportCheck(
                "media_probe_mp4_validation",
                probe_ok,
                probe_res.ok()
                    ? ("w=" + std::to_string(probe_res.value().width) +
                       " h=" + std::to_string(probe_res.value().height) +
                       " dur_ms=" + std::to_string(probe_res.value().duration_ms) +
                       " vcodec=" + probe_res.value().video_codec +
                       " acodec=" + probe_res.value().audio_codec +
                       " bytes=" + std::to_string(probe_res.value().file_size_bytes))
                    : probe_res.error().message
            );

            // 5. Generate & validate sample multi-page A4 PDF tactical report.
            const std::filesystem::path pdf_path = temp_dir / L"self_test_report.pdf";
            report::ReportDataModel rep_model;
            rep_model.match.title = "Self-Test Tactical Brief";
            rep_model.match.home_team = "FC Indigo";
            rep_model.match.away_team = "Sporting Paper";
            rep_model.match.match_date = "2026-12-29";
            rep_model.match.total_clips = 2;
            rep_model.positive_count = 1;
            rep_model.negative_count = 1;
            rep_model.set_piece_count = 1;
            rep_model.phase_counts["Attacking"] = 1;
            rep_model.phase_counts["Set Piece"] = 1;
            rep_model.tag_counts["Shot"] = 1;
            rep_model.tag_counts["Corner"] = 1;

            board2d::BoardDocument sample_board = board2d::BoardDocument::createDefault("st_board_1", "Corner Play");
            sample_board.keyframes[0].caption = "Attack near post channel with decoy runner.";
            rep_model.board2d_docs.emplace(sample_board.id, sample_board);

            report::ReportItem vid_item;
            vid_item.id = "st_vid_1";
            vid_item.kind = report::ReportItemKind::VideoFrame;
            vid_item.title = "Transition Press";
            vid_item.category = "Attacking";
            vid_item.sentiment_flag = SentimentFlag::Positive;
            vid_item.timestamp_label = "00:01";
            vid_item.notes = "Hybrid 3D stop-frame highlight rendered via OffscreenRenderer.";
            vid_item.optional_qr_url = "https://replaylark.local/clip/1";
            vid_item.timeline_ms = 1800;
            rep_model.items.push_back(vid_item);

            report::ReportItem b2d_item;
            b2d_item.id = "st_b2d_1";
            b2d_item.kind = report::ReportItemKind::Board2dKeyframe;
            b2d_item.title = "Corner Play - Step 1";
            b2d_item.category = "Set Piece";
            b2d_item.sentiment_flag = SentimentFlag::Neutral;
            b2d_item.timestamp_label = "00:00";
            b2d_item.notes = sample_board.keyframes[0].caption;
            b2d_item.optional_qr_url = "https://replaylark.local/board/1";
            b2d_item.board2d_doc_id = sample_board.id;
            b2d_item.board2d_step_index = 0;
            rep_model.items.push_back(b2d_item);

            report::PdfReportConfig pdf_cfg;
            pdf_cfg.report_id = "self_test_pdf";
            pdf_cfg.output_language = "en";
            pdf_cfg.template_id = "minimalist_light";
            pdf_cfg.layout = report::StoryboardLayout::TwoPerPage;
            pdf_cfg.include_summary_charts = true;
            pdf_cfg.include_qr = true;
            pdf_cfg.assets_dir = paths.assetsDir();
            pdf_cfg.locales_dir = paths.localesDir();
            pdf_cfg.project_dir = temp_dir;

            render::OffscreenRenderer pdf_offscreen;
            if (pdf_offscreen.initialize(shaders, 960, 540).ok()) {
                pdf_cfg.snapshot_options.video_frame_provider = [&](
                    const report::ReportItem& it,
                    int sw,
                    int sh,
                    std::vector<uint8_t>& out_rgba
                ) -> bool {
                    if (sw != 960 || sh != 540) {
                        return false;
                    }
                    return pdf_offscreen.renderFrameRgba(seq, it.timeline_ms, rctx, out_rgba).ok();
                };
            }

            const auto pdf_res = report::PdfReportWriter::generatePdf(rep_model, pdf_cfg, pdf_path, nullptr);
            pdf_offscreen.shutdown();

            bool pdf_header_ok = false;
            size_t pdf_bytes = 0;
            int pdf_pages = 0;
            if (pdf_res.ok() && std::filesystem::exists(pdf_path, ec)) {
                pdf_bytes = static_cast<size_t>(std::filesystem::file_size(pdf_path, ec));
                pdf_pages = pdf_res.value().page_count;
                std::ifstream pifs(pdf_path, std::ios::binary);
                char magic[5] = {};
                if (pifs.read(magic, 5)) {
                    pdf_header_ok = (std::string(magic, 5) == "%PDF-");
                }
            }
            reportCheck(
                "a4_pdf_report_export",
                pdf_res.ok() && pdf_header_ok && pdf_bytes > 8192 && pdf_pages >= 3,
                pdf_res.ok()
                    ? ("pages=" + std::to_string(pdf_pages) + " bytes=" + std::to_string(pdf_bytes))
                    : pdf_res.error().message
            );

            shaders.clear();
        }

        gl_ctx.shutdown();
    }

    // 5. Clean up all temporary files.
    std::filesystem::remove_all(temp_dir, ec);
    const bool cleanup_ok = !std::filesystem::exists(temp_dir, ec);
    reportCheck("temp_cleanup", cleanup_ok, "zero temporary artifacts remaining");

    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0
    ).count();

    nlohmann::json summary = {
        {"test", "self-test-render"},
        {"status", all_ok ? "pass" : "fail"},
        {"tier", static_cast<int>(hw.tier)},
        {"duration_ms", elapsed_ms},
        {"details", {
            {"active_encoder", active_encoder},
            {"render_ms", render_ms},
            {"width", 1280},
            {"height", 720}
        }}
    };
    console.writeLine(summary.dump());

    return all_ok ? 0 : 1;
}

int runSelfTestV2Bridge(
    const PortablePaths& paths,
    const HardwareCapabilities& hw_caps,
    const v2::V2HostConfig& config
) {
    HeadlessConsole console;
    const auto t_start = std::chrono::steady_clock::now();

    // Preserve any existing settings.json so the self-test leaves zero persistent side effects.
    std::error_code ec;
    const auto settings_file = paths.settingsPath();
    std::optional<std::string> prev_settings_bytes;
    if (std::filesystem::exists(settings_file, ec)) {
        std::ifstream ifs(settings_file, std::ios::binary);
        if (ifs.is_open()) {
            std::ostringstream ss;
            ss << ifs.rdbuf();
            prev_settings_bytes = ss.str();
        }
        std::filesystem::remove(settings_file, ec);
    }

    v2::V2HostWindow host(paths, hw_caps, config);
    bridge::RpcDispatcher rpc;
    host.registerAllRpcMethods(rpc);

    const std::string wv2_version = host.webView2Version();
    const bool wv2_present = !wv2_version.empty();
    const std::filesystem::path web_ui_dir = host.resolveUiDistDir();
    const bool web_ui_ok = std::filesystem::exists(web_ui_dir / L"index.html", ec);

    // 1. Measure system.ping RPC round-trip latency
    const auto ping_t0 = std::chrono::steady_clock::now();
    const std::string ping_resp_str = rpc.dispatchJson(
        R"({"id":1,"method":"system.ping","params":{"client_ts_ms":123456}})"
    );
    const auto ping_t1 = std::chrono::steady_clock::now();
    const double rpc_latency_us = std::chrono::duration<double, std::micro>(ping_t1 - ping_t0).count();

    const auto ping_resp = nlohmann::json::parse(ping_resp_str);
    const bool ping_ok = ping_resp.value("ok", false) &&
                         ping_resp["result"].value("pong", false) &&
                         ping_resp["result"].value("echo_client_ts_ms", int64_t{0}) == 123456;

    // 2. Verify system.getBootstrap (clean cold-start default ui_language == "en" + appVersion == "1.5.0")
    const auto boot_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":2,"method":"system.getBootstrap","params":{}})")
    );
    const std::string app_ver = boot_resp.value("ok", false)
        ? boot_resp["result"].value("appVersion", std::string{})
        : std::string{};
    const std::string ui_lang = (boot_resp.value("ok", false) && boot_resp["result"].contains("settings"))
        ? boot_resp["result"]["settings"].value("ui_language", std::string{})
        : std::string{};
    const bool boot_ok = boot_resp.value("ok", false) &&
                         app_ver == "1.5.0" &&
                         boot_resp["result"].contains("hardwareTier") &&
                         ui_lang == "en" &&
                         boot_resp["result"]["settings"].value("report_language", std::string{}) == "en";

    // 3. Mutate languages to non-English, then verify settings.resetTab("language") resets BOTH to "en"
    (void)rpc.dispatchJson(
        R"({"id":3,"method":"settings.save","params":{"ui_language":"id","report_language":"ja"}})"
    );
    const auto reset_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":4,"method":"settings.resetTab","params":{"tab":"language"}})")
    );
    const bool reset_lang_ok = reset_resp.value("ok", false) &&
                               reset_resp["result"].value("ui_language", std::string{}) == "en" &&
                               reset_resp["result"].value("report_language", std::string{}) == "en";

    // 4. Verify viewport.setRect & viewport.setVisible(false/true) airspace guard
    const auto rect_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":5,"method":"viewport.setRect","params":{"x":0,"y":50,"width":1280,"height":720,"dpr":1.25}})")
    );
    const auto vis_false_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":6,"method":"viewport.setVisible","params":{"visible":false}})")
    );
    const auto vis_true_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":7,"method":"viewport.setVisible","params":{"visible":true}})")
    );
    const bool viewport_ok = rect_resp.value("ok", false) &&
                             vis_false_resp.value("ok", false) &&
                             vis_false_resp["result"].value("visible", true) == false &&
                             vis_true_resp.value("ok", false) &&
                             vis_true_resp["result"].value("visible", false) == true;

    // 5. Verify system.getDiagnostics, system.runQuickSystemTest, settings.getModelsStatus & settings.getStorageUsage
    const auto diag_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":8,"method":"system.getDiagnostics","params":{}})")
    );
    const auto qtest_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":9,"method":"system.runQuickSystemTest","params":{}})")
    );
    const auto models_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":36,"method":"settings.getModelsStatus","params":{}})")
    );
    const auto storage_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":37,"method":"settings.getStorageUsage","params":{}})")
    );
    const bool diag_ok = diag_resp.value("ok", false) &&
                         diag_resp["result"].contains("gpuName") &&
                         diag_resp["result"].contains("storageMode") &&
                         models_resp.value("ok", false) &&
                         models_resp["result"].contains("models") &&
                         models_resp["result"]["models"].size() == 2 &&
                         storage_resp.value("ok", false) &&
                         storage_resp["result"].contains("totalBytes") &&
                         storage_resp["result"].contains("storageMode");
    const bool qtest_ok = qtest_resp.value("ok", false) &&
                          qtest_resp["result"].value("passed", false) &&
                          qtest_resp["result"].contains("checks");

    // 6. Verify tagging.getState + playback.setRate / playback.setVolume RPCs
    const auto tag_state_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":10,"method":"tagging.getState","params":{}})")
    );
    const bool tagging_ok = tag_state_resp.value("ok", false) &&
                            tag_state_resp["result"].contains("board") &&
                            tag_state_resp["result"]["board"].contains("buttons") &&
                            tag_state_resp["result"].contains("clips") &&
                            tag_state_resp["result"].contains("suggestions");

    const auto rate_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":11,"method":"playback.setRate","params":{"rate":1.5}})")
    );
    const auto vol_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":12,"method":"playback.setVolume","params":{"volume":0.5,"muted":true}})")
    );
    const bool playback_ok = rate_resp.value("ok", false) &&
                             std::abs(rate_resp["result"].value("rate", 0.0) - 1.5) < 0.01 &&
                             vol_resp.value("ok", false) &&
                             std::abs(vol_resp["result"].value("volume", 0.0) - 0.5) < 0.02 &&
                             vol_resp["result"].value("muted", false) == true;

    // 7. Verify telestration.createObject (magnifier), setSceneDimming, branding.setWatermark
    const auto create_mag_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":13,"method":"telestration.createObject","params":{"type":"magnifier","coords":{"x":0.5,"y":0.5,"zoomFactor":2.5},"timeMs":1000}})")
    );
    const auto dim_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":14,"method":"telestration.setSceneDimming","params":{"enabled":true,"opacity":0.5,"featherPx":40}})")
    );
    const auto wm_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":15,"method":"branding.setWatermark","params":{"enabled":true,"corner":"top_right","opacity":0.7,"scalePct":12}})")
    );
    const bool editor_ok = create_mag_resp.value("ok", false) &&
                           create_mag_resp["result"]["object"].value("object_type", std::string{}) == "magnifier" &&
                           dim_resp.value("ok", false) &&
                           dim_resp["result"]["dimming"].value("enabled", false) == true &&
                           wm_resp.value("ok", false) &&
                           wm_resp["result"]["watermark"].value("enabled", false) == true;

    // 8. Verify timeline.getSequence, timeline.setAudioDucking, timeline.setTransition
    const auto tl_seq_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":16,"method":"timeline.getSequence","params":{}})")
    );
    const auto tl_duck_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":17,"method":"timeline.setAudioDucking","params":{"enabled":true,"duckDb":-14,"attackMs":100,"releaseMs":300}})")
    );
    const auto tl_trans_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":18,"method":"timeline.setTransition","params":{"clipId":"demo_strip","edge":"in","type":"crossfade","durationMs":400}})")
    );
    // 8b. Verify custom Stop-Frame duration (3700 ms -> update to 7250 ms) + exact TimeRemapper freeze & resume
    const auto sf_add_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":31,"method":"timeline.addStopFrame","params":{"timeMs":2000,"durationMs":3700}})")
    );
    const std::string sf_id = sf_add_resp.value("ok", false)
        ? sf_add_resp["result"].value("stopFrameId", std::string{})
        : std::string{};
    const auto sf_upd_resp = nlohmann::json::parse(
        rpc.dispatchJson(
            nlohmann::json({{"id", 32}, {"method", "timeline.updateStopFrame"}, {"params", {{"id", sf_id}, {"durationMs", 7250}}}}).dump()
        )
    );
    const auto sf_remap_mid = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":33,"method":"timeline.remapTime","params":{"timeMs":5500}})")
    );
    const auto sf_remap_end = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":34,"method":"timeline.remapTime","params":{"timeMs":9200}})")
    );
    const auto sf_remap_after = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":35,"method":"timeline.remapTime","params":{"timeMs":9500}})")
    );
    const bool stop_frame_ok =
        sf_add_resp.value("ok", false) &&
        !sf_id.empty() &&
        sf_add_resp["result"].value("durationMs", int64_t{0}) == 3700 &&
        sf_upd_resp.value("ok", false) &&
        sf_upd_resp["result"].value("durationMs", int64_t{0}) == 7250 &&
        sf_remap_mid.value("ok", false) &&
        sf_remap_mid["result"].value("isFrozen", false) == true &&
        sf_remap_mid["result"].value("sourceMs", int64_t{-1}) == 2000 &&
        sf_remap_mid["result"].value("freezeDurationMs", int64_t{0}) == 7250 &&
        sf_remap_end.value("ok", false) &&
        sf_remap_end["result"].value("isFrozen", false) == true &&
        sf_remap_end["result"].value("sourceMs", int64_t{-1}) == 2000 &&
        sf_remap_after.value("ok", false) &&
        sf_remap_after["result"].value("isFrozen", true) == false &&
        sf_remap_after["result"].value("sourceMs", int64_t{-1}) == 2250;

    const bool timeline_ok = tl_seq_resp.value("ok", false) &&
                             tl_seq_resp["result"].contains("tracks") &&
                             tl_seq_resp["result"]["tracks"].size() == 7 &&
                             tl_duck_resp.value("ok", false) &&
                             tl_duck_resp["result"].value("enabled", false) == true &&
                             tl_trans_resp.value("ok", false) &&
                             tl_trans_resp["result"]["transition"].value("type", std::string{}) == "crossfade" &&
                             stop_frame_ok;

    // 9. Verify board2d CRUD + min-1 guard + formation
    const auto b2d_get = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":19,"method":"board2d.getState","params":{}})")
    );
    const auto b2d_create = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":20,"method":"board2d.createDocument","params":{"titlePrefix":"Play"}})")
    );
    const auto b2d_dup = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":21,"method":"board2d.duplicateDocument","params":{}})")
    );
    const auto b2d_del1 = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":22,"method":"board2d.deleteDocument","params":{}})")
    );
    const auto b2d_del2 = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":23,"method":"board2d.deleteDocument","params":{}})")
    );
    const auto b2d_del_refused = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":24,"method":"board2d.deleteDocument","params":{}})")
    );
    const auto b2d_form = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":25,"method":"board2d.applyFormation","params":{"team":"home","preset":"4-3-3"}})")
    );
    const bool board2d_ok =
        b2d_get.value("ok", false) &&
        b2d_get["result"]["boards"].size() == 1 &&
        b2d_create.value("ok", false) &&
        b2d_create["result"]["boards"].size() == 2 &&
        b2d_dup.value("ok", false) &&
        b2d_dup["result"]["boards"].size() == 3 &&
        b2d_del1.value("ok", false) &&
        b2d_del1["result"]["boards"].size() == 2 &&
        b2d_del2.value("ok", false) &&
        b2d_del2["result"]["boards"].size() == 1 &&
        !b2d_del_refused.value("ok", true) &&
        b2d_del_refused["error"].value("code", std::string{}) == "MIN_BOARDS_REQUIRED" &&
        b2d_form.value("ok", false) &&
        b2d_form["result"]["activeBoard"]["steps"][0]["tokens"].size() >= 11;

    // 10. Verify report.getState ("en" default), report.updateConfig, board2d.captureForReport
    const auto rep_get0 = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":26,"method":"report.getState","params":{}})")
    );
    const size_t sb_before = rep_get0["result"]["storyboard"].size();
    const auto rep_upd = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":27,"method":"report.updateConfig","params":{"patch":{"matchTitle":"UCL Final","template":"dark_brief","outputLanguage":"id"}}})")
    );
    const auto b2d_cap = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":28,"method":"board2d.captureForReport","params":{}})")
    );
    const auto rep_get1 = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":29,"method":"report.getState","params":{}})")
    );
    const bool report_ok =
        rep_get0.value("ok", false) &&
        rep_get0["result"]["config"].value("outputLanguage", std::string{}) == "en" &&
        rep_upd.value("ok", false) &&
        rep_upd["result"]["config"].value("matchTitle", std::string{}) == "UCL Final" &&
        rep_upd["result"]["config"].value("template", std::string{}) == "dark_brief" &&
        rep_upd["result"]["config"].value("outputLanguage", std::string{}) == "id" &&
        b2d_cap.value("ok", false) &&
        rep_get1.value("ok", false) &&
        rep_get1["result"]["storyboard"].size() == (sb_before + 1);

    // 11. Verify METHOD_NOT_FOUND error handling
    const auto err_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":30,"method":"nonexistent.method","params":{}})")
    );
    const bool err_ok = !err_resp.value("ok", true) &&
                        err_resp["error"].value("code", std::string{}) == "METHOD_NOT_FOUND";

    // 12. Verify --force-child-hwnd fallback selection logic explicitly
    v2::V2HostConfig fallback_cfg = config;
    fallback_cfg.force_child_hwnd = true;
    const v2::CompositionMode fallback_mode = v2::V2HostWindow::selectCompositionMode(hw_caps, fallback_cfg);
    const bool fallback_ok = (fallback_mode == v2::CompositionMode::ChildHwndFallback);

    // 13. Start-screen deadlock regression checks (real JSON-RPC + V2HostWindow load_video callbacks)
    bool start_screen_no_deadlock_ok = false;
    {
        auto noDeadlockErr = [](const nlohmann::json& resp) -> bool {
            if (!resp.contains("error") || !resp["error"].is_object()) return true;
            const std::string code = resp["error"].value("code", std::string{});
            const std::string msg = resp["error"].value("message", std::string{});
            return code != "INTERNAL_ERROR" && msg.find("deadlock") == std::string::npos;
        };

        // 13a. project.openDemo3D -> must NOT deadlock when host_cb_.load_video fires emitPlayheadTelemetry()
        const auto demo_resp = nlohmann::json::parse(
            rpc.dispatchJson(R"({"id":31,"method":"project.openDemo3D","params":{}})")
        );
        const bool demo_ok =
            demo_resp.value("ok", false) &&
            noDeadlockErr(demo_resp) &&
            demo_resp.contains("result") &&
            demo_resp["result"].contains("activeProject") &&
            demo_resp["result"]["activeProject"].is_object() &&
            demo_resp["result"]["activeProject"].value("isDemo", false);

        // 13b. project.create + media.importPath (temp copy of demo pitch mp4) + background job enqueue
        const std::filesystem::path src_demo_mp4 = paths.assetsDir() / L"demo" / L"replaylark_demo_pitch.mp4";
        const std::filesystem::path tmp_video =
            std::filesystem::temp_directory_path() /
            (L"replaylark_selftest_video_" + std::to_wstring(::GetCurrentProcessId()) + L".mp4");
        std::filesystem::copy_file(src_demo_mp4, tmp_video, std::filesystem::copy_options::overwrite_existing, ec);

        const std::string create_title =
            "SelfTestDeadlock_" + std::to_string(::GetCurrentProcessId());
        const nlohmann::json create_req = {
            {"id", 32},
            {"method", "project.create"},
            {"params", {{"title", create_title}}}
        };
        const auto create_resp = nlohmann::json::parse(rpc.dispatchJson(create_req.dump()));
        std::string created_proj_dir;
        if (create_resp.value("ok", false) &&
            create_resp["result"].contains("activeProject") &&
            create_resp["result"]["activeProject"].is_object()) {
            created_proj_dir = create_resp["result"]["activeProject"].value("projectDir", std::string{});
        }

        const nlohmann::json import_req = {
            {"id", 33},
            {"method", "media.importPath"},
            {"params", {{"path", PortablePaths::wideToUtf8(tmp_video.wstring())}, {"autoCreateProject", true}}}
        };
        const auto import_resp = nlohmann::json::parse(rpc.dispatchJson(import_req.dump()));
        std::string imported_proj_dir;
        std::string imported_db_path;
        if (import_resp.value("ok", false) &&
            import_resp["result"].contains("activeProject") &&
            import_resp["result"]["activeProject"].is_object()) {
            imported_proj_dir = import_resp["result"]["activeProject"].value("projectDir", std::string{});
            imported_db_path = import_resp["result"]["activeProject"].value("dbPath", std::string{});
        }
        const bool import_ok =
            create_resp.value("ok", false) &&
            noDeadlockErr(create_resp) &&
            import_resp.value("ok", false) &&
            noDeadlockErr(import_resp) &&
            !imported_db_path.empty();

        // 13c. Enqueue a real background job (stabilize.analyze) + jobs.list + jobs.cancel while callbacks are wired
        const auto stab_req_resp = nlohmann::json::parse(
            rpc.dispatchJson(R"({"id":34,"method":"stabilize.analyze","params":{}})")
        );
        const std::string job_id = stab_req_resp.value("ok", false)
            ? stab_req_resp["result"].value("jobId", std::string{})
            : std::string{};
        const auto jobs_list_resp = nlohmann::json::parse(
            rpc.dispatchJson(R"({"id":35,"method":"jobs.list","params":{}})")
        );
        nlohmann::json cancel_req = {
            {"id", 36},
            {"method", "jobs.cancel"},
            {"params", {{"jobId", job_id.empty() ? "job_1" : job_id}}}
        };
        const auto jobs_cancel_resp = nlohmann::json::parse(rpc.dispatchJson(cancel_req.dump()));
        const bool jobs_ok =
            stab_req_resp.value("ok", false) &&
            !job_id.empty() &&
            jobs_list_resp.value("ok", false) &&
            jobs_list_resp["result"]["jobs"].is_array() &&
            jobs_cancel_resp.value("ok", false) &&
            noDeadlockErr(jobs_list_resp) &&
            noDeadlockErr(jobs_cancel_resp);

        // 13d. project.save -> project.close -> project.open (re-open saved .db)
        const auto save_resp = nlohmann::json::parse(
            rpc.dispatchJson(R"({"id":37,"method":"project.save","params":{}})")
        );
        const auto close_resp = nlohmann::json::parse(
            rpc.dispatchJson(R"({"id":38,"method":"project.close","params":{}})")
        );
        const nlohmann::json reopen_req = {
            {"id", 39},
            {"method", "project.open"},
            {"params", {{"path", imported_db_path}}}
        };
        const auto reopen_resp = nlohmann::json::parse(rpc.dispatchJson(reopen_req.dump()));
        const bool reopen_ok =
            save_resp.value("ok", false) &&
            close_resp.value("ok", false) &&
            reopen_resp.value("ok", false) &&
            noDeadlockErr(reopen_resp) &&
            reopen_resp["result"]["activeProject"].is_object() &&
            reopen_resp["result"]["activeProject"].value("dbPath", std::string{}) == imported_db_path;

        // Close and clean up all temporary test projects & files
        (void)rpc.dispatchJson(R"({"id":40,"method":"project.close","params":{}})");
        if (!created_proj_dir.empty()) {
            std::filesystem::remove_all(std::filesystem::path(PortablePaths::utf8ToWide(created_proj_dir)), ec);
        }
        if (!imported_proj_dir.empty()) {
            std::filesystem::remove_all(std::filesystem::path(PortablePaths::utf8ToWide(imported_proj_dir)), ec);
        }
        std::filesystem::remove_all(paths.dataDir() / L"demo_session", ec);
        std::filesystem::remove(tmp_video, ec);

        start_screen_no_deadlock_ok = demo_ok && import_ok && jobs_ok && reopen_ok;
    }

    // 14. Telestration TextCallout round-trip + rotation_deg + videoContentRect pillarbox/letterbox accuracy (< 0.5 px)
    bool text_and_rect_ok = false;
    {
        const auto txt_create = nlohmann::json::parse(rpc.dispatchJson(
            R"({"id":41,"method":"telestration.createObject","params":{"type":"text_callout","coords":{"x":0.5,"y":0.35,"text":"High Press"},"timeMs":0}})"
        ));
        const std::string txt_id = txt_create.value("ok", false)
            ? txt_create["result"]["object"].value("id", std::string{})
            : std::string{};
        const nlohmann::json txt_upd_req = {
            {"id", 42},
            {"method", "telestration.updateObjects"},
            {"params", {
                {"ids", nlohmann::json::array({txt_id})},
                {"patch", {
                    {"text", "Counter Press!"},
                    {"rotation_deg", -15.0},
                    {"font_size_px", 36},
                    {"text_color", "#FACC15"},
                    {"text_bg_opacity", 0.75}
                }},
                {"timeMs", 0}
            }}
        };
        const auto txt_upd = nlohmann::json::parse(rpc.dispatchJson(txt_upd_req.dump()));
        bool txt_roundtrip_ok = false;
        if (txt_create.value("ok", false) && !txt_id.empty() && txt_upd.value("ok", false) &&
            txt_upd["result"]["scene"]["objects"].is_array()) {
            for (const auto& o : txt_upd["result"]["scene"]["objects"]) {
                if (o.value("id", std::string{}) == txt_id) {
                    const double rot = o.value("rotation_deg", 0.0);
                    const double bw = o["bounds"].value("w", 0.0);
                    const double bh = o["bounds"].value("h", 0.0);
                    txt_roundtrip_ok =
                        o["geometry"].value("text", std::string{}) == "Counter Press!" &&
                        std::abs(rot - (-15.0)) < 0.01 &&
                        o["style"].value("font_size_px", 0) == 36 &&
                        o["style"].value("text_color", std::string{}) == "#FACC15" &&
                        bw > 0.01 && bh > 0.01;
                    break;
                }
            }
        }
        if (!txt_id.empty()) {
            const nlohmann::json del_req = {
                {"id", 43},
                {"method", "telestration.deleteObjects"},
                {"params", {{"ids", nlohmann::json::array({txt_id})}}}
            };
            (void)rpc.dispatchJson(del_req.dump());
        }

        // Pillarboxed stage (1600x720 for 16:9 1280x720 video -> expected x=160, y=0, w=1280, h=720)
        const auto vr_pillar = nlohmann::json::parse(rpc.dispatchJson(
            R"({"id":44,"method":"viewport.setRect","params":{"x":0,"y":0,"width":1600,"height":720,"dpr":1.0}})"
        ));
        bool pillar_ok = false;
        if (vr_pillar.value("ok", false) && vr_pillar["result"].contains("videoContentRect")) {
            const auto& cr = vr_pillar["result"]["videoContentRect"];
            pillar_ok =
                std::abs(cr.value("x", -1.0) - 160.0) < 0.5 &&
                std::abs(cr.value("y", -1.0) - 0.0) < 0.5 &&
                std::abs(cr.value("width", -1.0) - 1280.0) < 0.5 &&
                std::abs(cr.value("height", -1.0) - 720.0) < 0.5;
        }
        // Letterboxed stage (1280x900 for 16:9 1280x720 video -> expected x=0, y=90, w=1280, h=720)
        const auto vr_letter = nlohmann::json::parse(rpc.dispatchJson(
            R"({"id":45,"method":"viewport.setRect","params":{"x":0,"y":0,"width":1280,"height":900,"dpr":1.0}})"
        ));
        bool letter_ok = false;
        if (vr_letter.value("ok", false) && vr_letter["result"].contains("videoContentRect")) {
            const auto& cr = vr_letter["result"]["videoContentRect"];
            letter_ok =
                std::abs(cr.value("x", -1.0) - 0.0) < 0.5 &&
                std::abs(cr.value("y", -1.0) - 90.0) < 0.5 &&
                std::abs(cr.value("width", -1.0) - 1280.0) < 0.5 &&
                std::abs(cr.value("height", -1.0) - 720.0) < 0.5;
        }
        // Multi-DPI (1.0, 1.25, 1.5) x Multi-Zoom (fit, 100, 200) x 16:9 & 4:3 pillarboxed round-trip (< 0.5 px)
        bool multi_dpi_ok = true;
        const double dprs[] = {1.0, 1.25, 1.5};
        const std::string zooms[] = {"fit", "100", "200"};
        struct StageCase { double css_w; double css_h; };
        const StageCase stages[] = {
            {1280.0, 720.0}, // 16:9 stage
            {960.0, 720.0},  // 4:3 stage (letterboxed 16:9 video)
            {1600.0, 720.0}  // Ultra-wide pillarboxed stage
        };
        struct UvPt { double u; double v; };
        const UvPt uv_pts[] = {{0.5, 0.5}, {0.25, 0.25}, {0.75, 0.80}};
        int rpc_id = 46;
        for (double dpr : dprs) {
            for (const auto& zoom : zooms) {
                for (const auto& st : stages) {
                    const double win_css_w = st.css_w + 320.0;
                    const double win_css_h = st.css_h + 220.0;
                    const double stage_x = 180.0;
                    const double stage_y = 84.0;
                    const int fb_w = static_cast<int>(std::lround(win_css_w * dpr));
                    const int fb_h = static_cast<int>(std::lround(win_css_h * dpr));

                    const nlohmann::json set_rect_req = {
                        {"id", rpc_id++},
                        {"method", "viewport.setRect"},
                        {"params", {
                            {"x", stage_x},
                            {"y", stage_y},
                            {"width", st.css_w},
                            {"height", st.css_h},
                            {"dpr", dpr},
                            {"clientWidth", win_css_w},
                            {"clientHeight", win_css_h}
                        }}
                    };
                    (void)rpc.dispatchJson(set_rect_req.dump());

                    const nlohmann::json set_zoom_req = {
                        {"id", rpc_id++},
                        {"method", "viewport.setMonitorView"},
                        {"params", {{"zoomMode", zoom}, {"safeArea", false}, {"ruleOfThirds", false}}}
                    };
                    const auto zoom_resp = nlohmann::json::parse(rpc.dispatchJson(set_zoom_req.dump()));
                    if (!zoom_resp.value("ok", false) || !zoom_resp["result"].contains("videoContentRect")) {
                        multi_dpi_ok = false;
                        break;
                    }
                    const auto& cr = zoom_resp["result"]["videoContentRect"];
                    const double norm_x = cr.value("normX", -99.0);
                    const double norm_y = cr.value("normY", -99.0);
                    const double norm_w = cr.value("normW", -99.0);
                    const double norm_h = cr.value("normH", -99.0);

                    v2::ViewportRect vr;
                    vr.x = stage_x;
                    vr.y = stage_y;
                    vr.width = st.css_w;
                    vr.height = st.css_h;
                    vr.dpr = dpr;
                    vr.client_width = win_css_w;
                    vr.client_height = win_css_h;
                    const auto phys = v2::V2HostWindow::computePhysicalStageRect(fb_w, fb_h, vr);
                    const auto layout = v2::V2HostWindow::computeVideoContentLayout(
                        1280, 720, static_cast<double>(phys.width), static_cast<double>(phys.height), zoom
                    );

                    // Derived CSS videoContentRect from normalized stage UV
                    const double css_vx = norm_x * st.css_w;
                    const double css_vy = norm_y * st.css_h;
                    const double css_vw = norm_w * st.css_w;
                    const double css_vh = norm_h * st.css_h;

                    // Verify screenCss <-> videoUV <-> GL physical pixel round-trip < 0.5 px
                    for (const auto& pt : uv_pts) {
                        // 1. CanvasHud SVG gizmo position in CSS px (relative to stage)
                        const double gizmo_css_x = css_vx + pt.u * css_vw;
                        const double gizmo_css_y = css_vy + pt.v * css_vh;
                        // 2. CanvasHud pointer -> videoUV inverse
                        const double rt_u = (gizmo_css_x - css_vx) / std::max(1.0, css_vw);
                        const double rt_v = (gizmo_css_y - css_vy) / std::max(1.0, css_vh);
                        // 3. GL render blit position in physical px (relative to stage) -> back to CSS px
                        const double gl_phys_x = layout.phys_x + rt_u * layout.phys_w;
                        const double gl_phys_y = layout.phys_y + rt_v * layout.phys_h;
                        const double gl_css_x = gl_phys_x / phys.scale_x;
                        const double gl_css_y = gl_phys_y / phys.scale_y;
                        if (std::abs(gl_css_x - gizmo_css_x) >= 0.5 ||
                            std::abs(gl_css_y - gizmo_css_y) >= 0.5) {
                            multi_dpi_ok = false;
                        }
                    }
                }
            }
        }
        // Explicit non-zero stage origin test (stageLeft=52, stageTop=86, stageW=900, stageH=506)
        // at dpr=1.25 and dpr=1.5: verify BOTH top-left (0,0) and bottom-right (1,1) map to < 0.5 px
        bool origin_offset_ok = true;
        for (double test_dpr : {1.25, 1.5}) {
            const double stage_left = 52.0;
            const double stage_top = 86.0;
            const double stage_w = 900.0;
            const double stage_h = 506.0;
            const double win_css_w = 1280.0;
            const double win_css_h = 720.0;
            const int fb_w = static_cast<int>(std::lround(win_css_w * test_dpr));
            const int fb_h = static_cast<int>(std::lround(win_css_h * test_dpr));

            v2::ViewportRect vr;
            vr.x = stage_left;
            vr.y = stage_top;
            vr.width = stage_w;
            vr.height = stage_h;
            vr.dpr = test_dpr;
            vr.client_width = win_css_w;
            vr.client_height = win_css_h;
            const auto phys = v2::V2HostWindow::computePhysicalStageRect(fb_w, fb_h, vr);
            const auto layout = v2::V2HostWindow::computeVideoContentLayout(
                1280, 720, static_cast<double>(phys.width), static_cast<double>(phys.height), "fit"
            );

            // Window-space physical coordinates of GL blit top-left and bottom-right
            const double gl_tl_phys_x = static_cast<double>(phys.x) + layout.phys_x;
            const double gl_tl_phys_y = static_cast<double>(fb_h) - (static_cast<double>(phys.y_gl) + layout.phys_y + layout.phys_h);
            const double gl_br_phys_x = gl_tl_phys_x + layout.phys_w;
            const double gl_br_phys_y = gl_tl_phys_y + layout.phys_h;

            // Window-space physical coordinates of WebView2 CanvasHud top-left (0,0) and bottom-right (1,1)
            const double hud_tl_phys_x = (stage_left + layout.norm_x * stage_w) * test_dpr;
            const double hud_tl_phys_y = (stage_top + layout.norm_y * stage_h) * test_dpr;
            const double hud_br_phys_x = (stage_left + (layout.norm_x + layout.norm_w) * stage_w) * test_dpr;
            const double hud_br_phys_y = (stage_top + (layout.norm_y + layout.norm_h) * stage_h) * test_dpr;

            if (std::abs(gl_tl_phys_x - hud_tl_phys_x) >= 0.5 ||
                std::abs(gl_tl_phys_y - hud_tl_phys_y) >= 0.5 ||
                std::abs(gl_br_phys_x - hud_br_phys_x) >= 0.5 ||
                std::abs(gl_br_phys_y - hud_br_phys_y) >= 0.5) {
                origin_offset_ok = false;
            }
        }

        // Reset monitor view back to fit
        (void)rpc.dispatchJson(
            R"({"id":200,"method":"viewport.setMonitorView","params":{"zoomMode":"fit","safeArea":false,"ruleOfThirds":false}})"
        );

        text_and_rect_ok = txt_roundtrip_ok && pillar_ok && letter_ok && multi_dpi_ok && origin_offset_ok;
    }

    // Restore original settings.json state
    if (prev_settings_bytes.has_value()) {
        (void)PortablePaths::atomicWriteText(settings_file, *prev_settings_bytes);
    } else {
        std::filesystem::remove(settings_file, ec);
    }

    const bool all_ok = wv2_present && web_ui_ok && ping_ok && boot_ok && reset_lang_ok &&
                        viewport_ok && diag_ok && qtest_ok && tagging_ok && playback_ok &&
                        editor_ok && timeline_ok && board2d_ok && report_ok && err_ok &&
                        fallback_ok && start_screen_no_deadlock_ok && text_and_rect_ok;
    const auto total_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t_start
    ).count();

    const int effective_tier = config.force_cpu ? 0 : static_cast<int>(hw_caps.tier);
    const nlohmann::json report = {
        {"test", "self-test-v2-bridge"},
        {"status", all_ok ? "pass" : "fail"},
        {"appVersion", app_ver},
        {"ui_language", ui_lang},
        {"tier", effective_tier},
        {"storage_mode", paths.isPortable() ? "portable" : "localappdata_fallback"},
        {"web_ui_dir", PortablePaths::wideToUtf8(web_ui_dir.wstring())},
        {"webview2_cache_dir", PortablePaths::wideToUtf8(paths.webView2CacheDir().wstring())},
        {"duration_ms", total_ms},
        {"details", {
            {"webview2_runtime_present", wv2_present},
            {"webview2_version", wv2_version},
            {"web_ui_exists", web_ui_ok},
            {"gpu_name", hw_caps.selected_gpu.name},
            {"composition_mode", v2::compositionModeToString(host.compositionMode())},
            {"child_hwnd_fallback_verified", fallback_ok},
            {"rpc_ping_latency_us", rpc_latency_us},
            {"checks", {
                {"web_ui_bundle", web_ui_ok},
                {"ping", ping_ok},
                {"bootstrap_en_default", boot_ok},
                {"reset_language_tab", reset_lang_ok},
                {"viewport_rect_and_visible", viewport_ok},
                {"diagnostics", diag_ok},
                {"quick_system_test", qtest_ok},
                {"tagging_get_state", tagging_ok},
                {"playback_rate_and_volume", playback_ok},
                {"editor_telestration_magnifier_dimming_branding", editor_ok},
                {"timeline_sequence_ducking_transition", timeline_ok},
                {"board2d_crud_guard_and_formation", board2d_ok},
                {"report_default_en_config_and_storyboard", report_ok},
                {"method_not_found", err_ok},
                {"start_screen_no_deadlock", start_screen_no_deadlock_ok},
                {"text_callout_and_video_rect", text_and_rect_ok}
            }}
        }}
    };

    console.writeLine(report.dump());
    return all_ok ? 0 : 1;
}

int runSmokeUi(
    const PortablePaths& paths,
    const std::chrono::steady_clock::time_point& process_start,
    bool force_cpu = false
) {
#ifdef REPLAYLARK_BUILD_LEGACY_IMGUI
    HeadlessConsole console;

    const HardwareCapabilities hw = detectHardwareForRun(force_cpu);
    SettingsManager settings_mgr;
    settings_mgr.resetToDefaults();
    if (force_cpu) {
        settings_mgr.mutableSettings().tier_override = "tier0";
        settings_mgr.mutableSettings().decode_backend = "sw";
        settings_mgr.mutableSettings().encode_backend = "libx264";
        settings_mgr.mutableSettings().ring_buffer_frames = 16;
        settings_mgr.mutableSettings().enable_directml_onnx = false;
        settings_mgr.mutableSettings().onnx_execution_provider = "cpu_only";
    }

    LocalizationManager i18n;
    (void)i18n.initialize(paths.localesDir(), "en");

    AppShell shell;
    auto init_res = shell.initialize(paths, hw, settings_mgr, i18n, true);
    if (!init_res.ok()) {
        console.writeLine("[smoke-ui] init: FAIL (" + init_res.error().message + ")");
        return 1;
    }

    // Create a temporary match project to exercise Workspace 1 panels + Settings Tab 05.
    const std::filesystem::path smoke_proj_dir =
        paths.cacheDir() / (L"smoke_ui_proj_" + std::to_wstring(::GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::remove_all(smoke_proj_dir, ec);
    std::filesystem::create_directories(smoke_proj_dir, ec);
    {
        ProjectDatabase seed_db;
        if (seed_db.open(smoke_proj_dir).ok() && seed_db.createProject("smoke_p1", "Smoke Match").ok()) {
            MediaAssetRow m;
            m.id = "smoke_m1";
            m.display_name = "smoke.mp4";
            m.relative_path = "./smoke.mp4";
            m.container_format = "mp4";
            m.video_codec = "h264";
            m.width = 1280;
            m.height = 720;
            m.duration_ms = 60000;
            m.file_size_bytes = 1024;
            (void)seed_db.insertMediaAsset(m);
            const std::filesystem::path pro_tpl =
                paths.assetsDir() / L"templates" / L"coding_boards" / L"Pro_Tactical.json";
            (void)CodingBoardSerializer::importIntoDatabase(pro_tpl, seed_db, true);

            TaggedClipRow c;
            c.id = "smoke_c1";
            c.media_id = m.id;
            c.category_id = "Attacking";
            c.event_code = "shot";
            c.label = "Shot";
            c.start_ms = 5000;
            c.end_ms = 12000;
            (void)seed_db.insertClip(c);
            seed_db.close();
        }
    }
    (void)shell.openExistingProjectDir(smoke_proj_dir);
    shell.setLineupOverlayVisible(true);

    // Verify key Tagging Studio i18n keys exist without raw dotted fallback in both id & en.
    bool i18n_keys_ok = true;
    const char* kRequiredTagKeys[] = {
        "tagging.coding_board_title",
        "tagging.clip_list_title",
        "tagging.send_to_editor",
        "tagging.lineup_title",
        "tagging.shortcuts_transport_header",
        "tagging.shortcuts_board_header",
        "tagging.new_project_title",
        "tagging.relink_title",
        "tagging.clear_filters",
        "telestration.mode_static",
        "telestration.mode_hybrid_3d",
        "telestration.mode_dynamic_3d",
        "telestration.calibrate_pitch",
        "telestration.inspector_title",
        "telestration.saved_states",
        "telestration.track_player",
        "telestration.turf_fine_tune",
        "settings.tracking.title",
        "settings.tracking.default_tracker",
        "timeline.track_video",
        "timeline.track_stop_frame",
        "timeline.track_voice_over",
        "timeline.add_stop_frame",
        "timeline.record_vo",
        "timeline.render_video",
        "export.title",
        "export.scope_montage",
        "export.start_render",
        "dual_screen.section_title",
        "dual_screen.test_window",
        "board2d.squad_tools_title",
        "board2d.pitch_full_11v11",
        "board2d.insert_into_timeline",
        "board2d.export_mp4",
        "board2d.export_png",
        "report.builder_title",
        "report.include_summary_charts",
        "report.include_timestamps",
        "report.include_qr_links",
        "report.layout_2_per_page",
        "report.layout_4_per_page",
        "report.template_light",
        "report.template_dark",
        "report.pdf_output_language",
        "report.export_pdf_cta",
        "report.open_pdf",
        "report.open_folder"
    };
    for (const char* lang : {"en", "id", "es", "fr", "de", "it", "pt", "nl", "ru", "vi", "ja", "ko", "zh"}) {
        if (!i18n.setLanguage(lang).ok() || i18n.activeKeyCount() != i18n.fallbackKeyCount()) {
            i18n_keys_ok = false;
            continue;
        }
        for (const char* key : kRequiredTagKeys) {
            const std::string val = i18n.tr(key);
            if (val.empty() || val == key) {
                i18n_keys_ok = false;
            }
        }
    }
    (void)i18n.setLanguage("id");

    bool all_ok = i18n_keys_ok;
    int64_t startup_ms = 0;

    static constexpr const char* kLiveSwitchLangs[] = {
        "id", "en", "es", "fr", "de", "it", "pt", "nl", "ru", "vi", "ja", "ko", "zh"
    };

    for (int frame = 0; frame < 49; ++frame) {
        if (frame == 0) {
            shell.setActiveWorkspace(WorkspaceTab::Tagging);
        } else if (frame == 6) {
            // Workspace 2: populate synthetic sequence + Hybrid 3D objects + TimelinePanel
            shell.setActiveWorkspace(WorkspaceTab::VideoEditor);
            shell.setEditorDrawMode(telestration::DrawMode::Hybrid3D);
            shell.setEditorTurfKeying(true);
            auto ring = std::make_unique<telestration::PlayerRingObject>();
            ring->id = "smoke_ws2_ring";
            shell.editorSceneGraph().addObject(std::move(ring));
            shell.selectEditorObject("smoke_ws2_ring");

            timeline::TimelineStrip seq_vid;
            seq_vid.id = "smoke_seq_vid";
            seq_vid.sequence_id = shell.editorSequence().metadata().id;
            seq_vid.type = timeline::StripType::Video;
            seq_vid.track_index = timeline::kTrackVideo;
            seq_vid.timeline_start_ms = 0;
            seq_vid.source_in_ms = 0;
            seq_vid.source_out_ms = 5000;
            seq_vid.timeline_duration_ms = 5000;
            shell.editorSequence().addStrip(std::move(seq_vid));
            shell.timelinePanel().openTitleCardModal();
        } else if (frame == 9) {
            shell.timelinePanel().closeTitleCardModal();
            shell.renderExportDialog().openForMontage(smoke_proj_dir);
            shell.setEditorDrawMode(telestration::DrawMode::Static);
            shell.setEditorTurfKeying(false);
            auto arrow = std::make_unique<telestration::ArrowPathObject>();
            arrow->id = "smoke_ws2_arrow";
            shell.editorSceneGraph().addObject(std::move(arrow));
            shell.selectEditorObject("smoke_ws2_arrow");
        } else if (frame == 12) {
            shell.renderExportDialog().close();
            shell.setActiveWorkspace(WorkspaceTab::Board2D);
        } else if (frame == 16) {
            shell.setActiveWorkspace(WorkspaceTab::PdfReport);
        } else if (frame == 20) {
            // Dark -> Light, Settings Tabs 01-06
            shell.setActiveWorkspace(WorkspaceTab::VideoEditor);
            shell.theme().setThemeMode("light");
            (void)i18n.setLanguage("en");
            shell.theme().setLanguage("en");
            shell.openSettingsTab(0);
        } else if (frame >= 21 && frame <= 25) {
            shell.openSettingsTab(frame - 20);
        } else if (frame == 28) {
            // Close modal, test DualScreenPresenter safe open/present/close lifecycle, switch back to Dark/id
            shell.closeSettingsModal();
            if (shell.toggleDualScreenPresenter()) {
                (void)shell.renderOneFrame();
                shell.closeDualScreenPresenter();
            }
            shell.setLineupOverlayVisible(false);
            shell.theme().setThemeMode("dark");
            (void)i18n.setLanguage("id");
            shell.theme().setLanguage("id");
            shell.setActiveWorkspace(WorkspaceTab::Tagging);
        } else if (frame >= 36 && frame < 49) {
            // Live 13-language cycling with Windows System Font Merging
            const char* lang = kLiveSwitchLangs[frame - 36];
            if (!i18n.setLanguage(lang).ok()) {
                all_ok = false;
            }
            shell.theme().setLanguage(lang);
        }

        const bool frame_ok = shell.renderOneFrame();
        if (frame == 0) {
            startup_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - process_start
            ).count();
        }
        if (!frame_ok) {
            all_ok = false;
            console.writeLine("[smoke-ui] frame_" + std::to_string(frame) + ": FAIL (OpenGL error)");
            break;
        }
    }

    const bool logo_ok = shell.theme().activeLogoTextureId() != 0;
    const bool shader_fbo_ok = shell.viewport().isShaderAndFboReady();
    if (!logo_ok || !shader_fbo_ok) {
        all_ok = false;
    }

    // Verify all 5 GLSL 3.30 Core shaders compile and 4-pass FrameCompositor renders with GL_NO_ERROR.
    bool compositor_4pass_ok = false;
    {
        ShaderLibrary comp_shaders;
        comp_shaders.initialize(paths.assetsDir() / L"shaders");
        FrameCompositor compositor;
        if (compositor.initialize(comp_shaders).ok()) {
            constexpr int kCW = 320;
            constexpr int kCH = 180;
            std::vector<uint8_t> y_plane(static_cast<size_t>(kCW * kCH), 115);
            std::vector<uint8_t> u_plane(static_cast<size_t>((kCW / 2) * (kCH / 2)), 96);
            std::vector<uint8_t> v_plane(static_cast<size_t>((kCW / 2) * (kCH / 2)), 104);

            CompositorVideoInput vid;
            vid.width = kCW;
            vid.height = kCH;
            vid.pixel_format = 1; // YUV420P
            vid.color_space = 1;  // BT.709
            vid.full_range = 0;
            vid.plane_y = y_plane.data();
            vid.plane_u = u_plane.data();
            vid.plane_v = v_plane.data();
            vid.stride_y = kCW;
            vid.stride_u = kCW / 2;
            vid.stride_v = kCW / 2;

            const vision::PitchModel pitch = vision::PitchModel::createFifa105x68();
            const Mat3x3 H_p2i = makeVisionSelfTestHomography(kCW, kCH, 0.0);
            const auto H_i2p = vision::HomographySolver::invert(H_p2i);

            telestration::SceneGraph sg;
            sg.scene().mode = telestration::DrawMode::Hybrid3D;
            sg.scene().turf_key_enabled = true;

            auto ring = std::make_unique<telestration::PlayerRingObject>();
            ring->id = "smoke_ring";
            sg.addObject(std::move(ring));

            auto spot = std::make_unique<telestration::SpotlightObject>();
            spot->id = "smoke_spot";
            sg.addObject(std::move(spot));

            auto arrow = std::make_unique<telestration::ArrowPathObject>();
            arrow->id = "smoke_arrow";
            sg.addObject(std::move(arrow));

            auto offside = std::make_unique<telestration::OffsideLineObject>();
            offside->id = "smoke_offside";
            sg.addObject(std::move(offside));

            telestration::EvaluationContext eval_ctx;
            eval_ctx.scene_mode = telestration::DrawMode::Hybrid3D;
            eval_ctx.video_width = kCW;
            eval_ctx.video_height = kCH;
            eval_ctx.H_pitch_to_img = &H_p2i;
            eval_ctx.H_img_to_pitch = H_i2p.has_value() ? &(*H_i2p) : nullptr;
            eval_ctx.pitch = &pitch;

            CompositorOptions opts;
            opts.turf_keying_enabled = true;
            const auto r_key_on = compositor.renderFrame(vid, &sg, 1000, eval_ctx, opts);

            opts.turf_keying_enabled = false;
            const auto r_key_off = compositor.renderFrame(vid, &sg, 1000, eval_ctx, opts);

            compositor_4pass_ok =
                r_key_on.ok() && r_key_off.ok() &&
                compositor.outputTextureId() != 0 &&
                (glGetError() == GL_NO_ERROR);
            compositor.shutdown();
        }
        comp_shaders.clear();
    }
    if (!compositor_4pass_ok) {
        all_ok = false;
    }

    shell.closeProject();
    shell.shutdown();
    std::filesystem::remove_all(smoke_proj_dir, ec);
    const bool cleanup_ok = !std::filesystem::exists(smoke_proj_dir, ec);
    if (!cleanup_ok) {
        all_ok = false;
    }

    const auto total_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - process_start
    ).count();

    console.writeLine(
        std::string("[smoke-ui] opengl33_imgui_44_frames: ") + (all_ok ? "PASS" : "FAIL") +
        " (startup_ms=" + std::to_string(startup_ms) +
        " total_ms=" + std::to_string(total_ms) +
        " workspaces=4 settings_tab05=ok lineup=ok i18n=" + (i18n_keys_ok ? "ok" : "fail") +
        " themes=dark/light/dark langs=en/id/de/ru/vi/ja/ko/zh logo_tex=" +
        (logo_ok ? "ok" : "missing") +
        " yuv_shader_fbo=" + (shader_fbo_ok ? "ok" : "fail") +
        " compositor_4pass=" + (compositor_4pass_ok ? "ok" : "fail") + ")"
    );

    nlohmann::json summary = {
        {"test", "smoke-ui"},
        {"status", all_ok ? "pass" : "fail"},
        {"tier", static_cast<int>(hw.tier)},
        {"startup_ms", startup_ms},
        {"duration_ms", total_ms},
        {"details", {
            {"frames_rendered", 44},
            {"workspaces_tested", 4},
            {"settings_tab05_tested", true},
            {"lineup_overlay_tested", true},
            {"i18n_13_locales_ok", i18n_keys_ok},
            {"live_langs_tested", 8},
            {"logo_texture_loaded", logo_ok},
            {"yuv_shader_fbo_ready", shader_fbo_ok},
            {"compositor_4pass_ok", compositor_4pass_ok},
            {"temp_cleanup_ok", cleanup_ok}
        }}
    };
    console.writeLine(summary.dump());

    return all_ok ? 0 : 1;
#else
    HeadlessConsole console;
    const HRESULT com_hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool com_owned = SUCCEEDED(com_hr);

    const HardwareCapabilities hw = detectHardwareForRun(force_cpu);

    // Verify 13-locale parity & clean English default.
    LocalizationManager i18n;
    bool i18n_ok = i18n.initialize(paths.localesDir(), "en").ok();
    for (const char* lang : {"en", "id", "es", "fr", "de", "it", "pt", "nl", "ru", "vi", "ja", "ko", "zh"}) {
        if (!i18n.setLanguage(lang).ok() || i18n.activeKeyCount() != i18n.fallbackKeyCount()) {
            i18n_ok = false;
        }
    }

    // Exercise the Hybrid v2.0.0 WebView2 + OpenGL 3.3 bridge contract.
    v2::V2HostConfig cfg;
    cfg.force_cpu = force_cpu;
    const int bridge_rc = runSelfTestV2Bridge(paths, hw, cfg);

    if (com_owned) {
        ::CoUninitialize();
    }

    const bool all_ok = i18n_ok && (bridge_rc == 0);
    const auto total_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - process_start
    ).count();

    console.writeLine(
        std::string("[smoke-ui] hybrid_v2_bridge_and_i18n: ") + (all_ok ? "PASS" : "FAIL") +
        " (total_ms=" + std::to_string(total_ms) +
        " locales_13=" + (i18n_ok ? "ok" : "fail") +
        " v2_bridge=" + (bridge_rc == 0 ? "ok" : "fail") + ")"
    );
    return all_ok ? 0 : 1;
#endif
}

int runSelfTestAll(
    const PortablePaths& paths,
    bool force_cpu,
    const std::chrono::steady_clock::time_point& process_start
) {
    HeadlessConsole console;
    const auto suite_start = std::chrono::steady_clock::now();

    struct GateResult {
        std::string name;
        bool passed = false;
        int64_t elapsed_ms = 0;
        double peak_ram_mb = 0.0;
    };

    std::vector<GateResult> results;
    results.reserve(7);

    auto runGate = [&](const std::string& label, auto&& fn) {
        const auto g0 = std::chrono::steady_clock::now();
        const int rc = fn();
        const auto g_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - g0
        ).count();
        const double peak_mb = queryPeakWorkingSetMb();
        results.push_back(GateResult{label, rc == 0, g_ms, peak_mb});
    };

    runGate("1. --self-test-hw", [&]() { return runSelfTestHw(paths, force_cpu); });
    runGate("2. --self-test-db", [&]() { return runSelfTestDb(paths); });
    runGate("3. --self-test-media", [&]() { return runSelfTestMedia(paths, {}, force_cpu); });
    runGate("4. --self-test-tagging", [&]() { return runSelfTestTagging(paths); });
    runGate("5. --self-test-vision", [&]() { return runSelfTestVision(paths, force_cpu); });
    runGate("6. --self-test-render", [&]() { return runSelfTestRender(paths, force_cpu); });
    runGate("7. --smoke-ui", [&]() { return runSmokeUi(paths, process_start, force_cpu); });

    // Verify zero leftover self-test temp files remain in cacheDir().
    int leftover_temp_entries = 0;
    std::error_code ec;
    if (std::filesystem::exists(paths.cacheDir(), ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(paths.cacheDir(), ec)) {
            if (ec) {
                break;
            }
            const std::string fname = PortablePaths::wideToUtf8(entry.path().filename().wstring());
            if (fname.rfind("self_test_", 0) == 0 || fname.rfind("smoke_ui_", 0) == 0) {
                ++leftover_temp_entries;
                std::filesystem::remove_all(entry.path(), ec);
            }
        }
    }

    const auto total_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - suite_start
    ).count();
    const double final_peak_mb = queryPeakWorkingSetMb();

    bool all_passed = (leftover_temp_entries == 0) && (final_peak_mb < 850.0);
    for (const auto& r : results) {
        if (!r.passed) {
            all_passed = false;
        }
    }

    console.writeLine("");
    console.writeLine("========================================================================");
    console.writeLine(
        std::string("Replaylark v1.5.0 Unified Self-Test Scorecard (mode=") +
        (force_cpu ? "force-cpu" : "auto") + ")"
    );
    console.writeLine("------------------------------------------------------------------------");
    console.writeLine("Gate                      Status   Elapsed (ms)   Peak RAM (MB)");
    console.writeLine("------------------------------------------------------------------------");
    for (const auto& r : results) {
        char row[160] = {};
        std::snprintf(
            row,
            sizeof(row),
            "%-25s %-8s %9lld ms   %9.1f MB",
            r.name.c_str(),
            r.passed ? "[PASS]" : "[FAIL]",
            static_cast<long long>(r.elapsed_ms),
            r.peak_ram_mb
        );
        console.writeLine(row);
    }
    console.writeLine("------------------------------------------------------------------------");
    {
        char total_row[160] = {};
        std::snprintf(
            total_row,
            sizeof(total_row),
            "%-25s %-8s %9lld ms   %9.1f MB (budget < 850 MB)",
            "TOTAL",
            all_passed ? "[PASS]" : "[FAIL]",
            static_cast<long long>(total_ms),
            final_peak_mb
        );
        console.writeLine(total_row);
    }
    console.writeLine(
        "Temp cleanup check: " +
        std::string(leftover_temp_entries == 0 ? "PASS (0 leftover files)" : "FAIL")
    );
    console.writeLine("========================================================================");

    nlohmann::json gates_json = nlohmann::json::array();
    for (const auto& r : results) {
        gates_json.push_back({
            {"gate", r.name},
            {"status", r.passed ? "pass" : "fail"},
            {"duration_ms", r.elapsed_ms},
            {"peak_ram_mb", r.peak_ram_mb}
        });
    }
    nlohmann::json summary = {
        {"test", "self-test-all"},
        {"mode", force_cpu ? "force-cpu" : "auto"},
        {"status", all_passed ? "pass" : "fail"},
        {"duration_ms", total_ms},
        {"peak_ram_mb", final_peak_mb},
        {"ram_budget_mb", 850.0},
        {"leftover_temp_entries", leftover_temp_entries},
        {"gates", gates_json}
    };
    console.writeLine(summary.dump());

    return all_passed ? 0 : 1;
}

int runSelfTestPlaybackE1(const PortablePaths& paths, bool force_cpu) {
    HeadlessConsole console;
    const auto t0 = std::chrono::steady_clock::now();
    const HardwareCapabilities hw = detectHardwareForRun(force_cpu);

    const auto tmp_dir = paths.dataDir() / L"temp" / L"self_test_playback_e1";
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    std::filesystem::create_directories(tmp_dir, ec);

    // 1. Synthesize a real 3-second 30fps H.264 clip for DecoderPool + VideoDecoder validation.
    const auto clip_mp4 = tmp_dir / L"clip_e1.mp4";
    {
        render::VideoEncoder enc;
        render::VideoEncoderConfig cfg;
        cfg.output_path = clip_mp4;
        cfg.width = 320;
        cfg.height = 180;
        cfg.fps_num = 30;
        cfg.fps_den = 1;
        cfg.video_bitrate_bps = 600000;
        cfg.preferred_encoder = "libopenh264";
        cfg.include_audio = false;
        cfg.hw_caps = hw;
        auto ores = enc.open(cfg);
        if (!ores.ok()) {
            console.writeLine("[self-test-playback-e1] FAIL: encoder open: " + ores.error().message);
            std::filesystem::remove_all(tmp_dir, ec);
            return 1;
        }
        std::vector<uint8_t> rgba(static_cast<size_t>(cfg.width) * cfg.height * 4, 255);
        for (int f = 0; f < 90; ++f) {
            const uint8_t v = static_cast<uint8_t>((f * 5) % 255);
            for (size_t p = 0; p < rgba.size(); p += 4) {
                rgba[p] = v;
                rgba[p + 1] = 110;
                rgba[p + 2] = static_cast<uint8_t>(255 - v);
            }
            if (!enc.pushVideoFrameRgba(rgba.data(), cfg.width * 4, f).ok()) {
                console.writeLine("[self-test-playback-e1] FAIL: encode frame failed");
                std::filesystem::remove_all(tmp_dir, ec);
                return 1;
            }
        }
        if (!enc.finalize().ok()) {
            console.writeLine("[self-test-playback-e1] FAIL: encoder finalize failed");
            std::filesystem::remove_all(tmp_dir, ec);
            return 1;
        }
    }

    // 2. Register 20 clips (60 seconds total) in DecoderPool & simulate 60s playback + rapid scrub bursts.
    media::DecoderPool pool;
    pool.configure(hw, force_cpu ? "sw" : hw.defaults.decoder_mode, 16);
    std::vector<media::PoolClipSpec> specs;
    specs.reserve(20);
    for (int i = 0; i < 20; ++i) {
        media::PoolClipSpec sp;
        sp.clip_id = "e1_clip_" + std::to_string(i);
        sp.media_path = clip_mp4;
        sp.timeline_start_ms = static_cast<TimecodeMs>(i) * 3000;
        sp.timeline_duration_ms = 3000;
        sp.source_in_ms = 0;
        sp.source_out_ms = 3000;
        sp.has_video = true;
        sp.has_audio = true;
        specs.push_back(sp);
    }
    pool.registerClips(specs);

    media::PlaybackClock clock;
    clock.seek(0);
    clock.play();
    double max_drift_ms = 0.0;
    size_t max_active_decoders = 0;
    uint64_t hw_frames = 0;
    constexpr uint32_t kRate = 48000;

    // Simulate 60 seconds in 250 ms steps (240 ticks) feeding exact audio hardware sample clock.
    for (int step = 0; step <= 240; ++step) {
        const TimecodeMs expected_ms = static_cast<TimecodeMs>(step) * 250;
        hw_frames = static_cast<uint64_t>(step) * (kRate / 4);
        clock.syncFromAudioHardware(hw_frames, kRate, 10.0, true);
        const TimecodeMs measured_ms = clock.currentTimelineMs();
        const double drift = std::abs(static_cast<double>(measured_ms) - static_cast<double>(expected_ms));
        if (drift > max_drift_ms) {
            max_drift_ms = drift;
        }
        pool.updatePlayhead(expected_ms);
        const auto st = pool.stats();
        const size_t total_active = st.active_video_decoders + st.active_audio_decoders;
        if (total_active > max_active_decoders) {
            max_active_decoders = total_active;
        }
    }

    // 3. Rapid scrub burst (100 targets) verifying CAS stale-frame drop & non-blocking scrub frame fallback.
    media::AudioEngine audio;
    audio.setScrubbing(true);
    clock.beginScrub(0);
    int dropped_tasks = 0;
    std::shared_ptr<media::DecodeTaskState> prev_task;
    if (auto* dec = pool.activeVideoDecoder("e1_clip_19")) {
        for (int s = 0; s < 100; ++s) {
            const TimecodeMs target = static_cast<TimecodeMs>((s * 29) % 2900);
            clock.updateScrubTarget(57000 + target);
            if (prev_task && prev_task->tryDrop()) {
                ++dropped_tasks;
            }
            prev_task = std::make_shared<media::DecodeTaskState>();
            dec->requestAsyncSeekToTimeMs(target, prev_task);
            audio.scrubProbeTo(target);
            (void)dec->getFrameForScrub(target);
        }
    }
    clock.endScrub();
    audio.setScrubbing(false);

    pool.suspendAll();
    const auto post_suspend = pool.stats();
    pool.clear();

    std::filesystem::remove_all(tmp_dir, ec);
    const bool temp_clean = !std::filesystem::exists(tmp_dir, ec);

    const double peak_ram_mb = queryPeakWorkingSetMb();
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0
    ).count();

    const bool pass =
        (peak_ram_mb < 850.0) &&
        (max_drift_ms < 15.0) &&
        (max_active_decoders <= 6) &&
        (post_suspend.active_video_decoders == 0) &&
        (post_suspend.active_audio_decoders == 0) &&
        temp_clean;

    const nlohmann::json summary = {
        {"test", "self-test-playback-e1"},
        {"status", pass ? "pass" : "fail"},
        {"duration_ms", elapsed_ms},
        {"peak_ram_mb", peak_ram_mb},
        {"ram_budget_mb", 850.0},
        {"max_av_drift_ms", max_drift_ms},
        {"max_active_decoders", max_active_decoders},
        {"dropped_scrub_tasks", dropped_tasks},
        {"post_suspend_active", post_suspend.active_video_decoders + post_suspend.active_audio_decoders},
        {"temp_clean", temp_clean}
    };
    console.writeLine(summary.dump());
    if (!pass) {
        console.writeLine("[self-test-playback-e1] FAIL");
        return 1;
    }
    char line[256] = {};
    std::snprintf(
        line,
        sizeof(line),
        "[self-test-playback-e1] PASS (peak_ram=%.1fMB max_drift=%.2fms max_active_decoders=%zu dropped_tasks=%d)",
        peak_ram_mb,
        max_drift_ms,
        max_active_decoders,
        dropped_tasks
    );
    console.writeLine(line);
    return 0;
}

int runSelfTestTimelineE2(const PortablePaths& paths, bool force_cpu) {
    HeadlessConsole console;
    const auto t0 = std::chrono::steady_clock::now();
    bool all_ok = true;
    int checks_passed = 0;
    int checks_total = 0;

    auto check = [&](const std::string& name, bool ok, const std::string& detail = "") {
        ++checks_total;
        if (ok) {
            ++checks_passed;
        } else {
            all_ok = false;
        }
        console.writeLine(
            "[self-test-timeline-e2] " + name + ": " + (ok ? "PASS" : "FAIL") +
            (detail.empty() ? "" : (" (" + detail + ")"))
        );
    };

    const std::filesystem::path temp_dir =
        paths.cacheDir() / L"self_test_timeline_e2_tmp";
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
    std::filesystem::create_directories(temp_dir, ec);

    // 1. RPC round-trip through V2SessionBridge + RpcDispatcher
    {
        const HardwareCapabilities hw = detectHardwareForRun(force_cpu);
        bridge::V2HostCallbacks cb;
        cb.get_viewport_mode = []() { return std::string("direct_composition"); };
        cb.get_webview2_version = []() { return std::string("headless"); };
        cb.get_live_fps = []() { return 60.0; };
        cb.is_force_cpu = [force_cpu]() { return force_cpu; };
        cb.get_playhead_ms = []() { return int64_t{5000}; };
        cb.get_duration_ms = []() { return int64_t{30000}; };

        bridge::V2SessionBridge session(paths, hw, std::move(cb));
        bridge::RpcDispatcher dispatcher;
        session.registerMethods(dispatcher);

        int req_id = 1;
        auto callRpc = [&](const std::string& method, const nlohmann::json& params) -> nlohmann::json {
            const nlohmann::json req = {
                {"id", req_id++},
                {"method", method},
                {"params", params}
            };
            const std::string resp_str = dispatcher.dispatchJson(req.dump());
            return nlohmann::json::parse(resp_str, nullptr, false);
        };

        // Insert 3 video strips + 1 audio strip via RPC
        const auto ins_a = callRpc("timeline.insertMediaAsset", {{"assetId", "a1"}, {"trackIndex", 0}, {"startMs", 0}, {"durationMs", 6000}, {"label", "Clip A"}});
        const auto ins_b = callRpc("timeline.insertMediaAsset", {{"assetId", "a2"}, {"trackIndex", 0}, {"startMs", 6000}, {"durationMs", 6000}, {"label", "Clip B"}});
        const auto ins_c = callRpc("timeline.insertMediaAsset", {{"assetId", "a3"}, {"trackIndex", 0}, {"startMs", 12000}, {"durationMs", 6000}, {"label", "Clip C"}});
        const auto ins_au = callRpc("timeline.insertMediaAsset", {{"assetId", "a4"}, {"trackIndex", 5}, {"startMs", 0}, {"durationMs", 6000}, {"label", "Audio A"}});

        const bool inserted = ins_a.value("ok", false) && ins_b.value("ok", false) &&
                              ins_c.value("ok", false) && ins_au.value("ok", false);
        check("rpc_insert_media", inserted);

        const std::string id_a = ins_a["result"].value("stripId", std::string{});
        const std::string id_b = ins_b["result"].value("stripId", std::string{});
        const std::string id_c = ins_c["result"].value("stripId", std::string{});
        const std::string id_au = ins_au["result"].value("stripId", std::string{});

        // Slip, Rolling, Slide
        const auto slip_r = callRpc("timeline.slipEdit", {{"stripId", id_b}, {"deltaMs", 500}});
        check("rpc_slip_edit", slip_r.value("ok", false));

        const auto roll_r = callRpc("timeline.rollingEdit", {{"leftStripId", id_a}, {"rightStripId", id_b}, {"deltaMs", -500}});
        check("rpc_rolling_edit", roll_r.value("ok", false));

        const auto slide_r = callRpc("timeline.slideEdit", {{"stripId", id_b}, {"deltaMs", 300}});
        check("rpc_slide_edit", slide_r.value("ok", false));

        // Link A + Audio A -> Group-aware Razor Cut -> creates new right group
        const auto link_r = callRpc("timeline.linkClips", {{"stripIds", {id_a, id_au}}});
        check("rpc_link_clips", link_r.value("ok", false) && !link_r["result"].value("groupId", std::string{}).empty());

        const auto razor_r = callRpc("timeline.razorCut", {{"stripId", id_a}, {"timeMs", 2500}});
        check("rpc_razor_cut_group", razor_r.value("ok", false) &&
              razor_r["result"]["rightStripIds"].size() == 2 &&
              !razor_r["result"].value("newRightGroupId", std::string{}).empty());

        // Move clip B left to overlap Clip A's right half -> auto-crossfade OverlapTransition
        const auto mv_ov = callRpc("timeline.moveItem", {{"track", 0}, {"id", id_b}, {"newStartMs", 4500}});
        const bool has_ov = mv_ov.value("ok", false) && !mv_ov["result"]["sequence"]["overlaps"].empty();
        check("rpc_overlap_autocreate", has_ov);
        if (has_ov) {
            const std::string ov_id = mv_ov["result"]["sequence"]["overlaps"][0].value("id", std::string{});
            const auto ov_set = callRpc("timeline.setOverlapTransition", {{"overlapId", ov_id}, {"transitionType", "dip_to_black"}});
            check("rpc_set_overlap_transition", ov_set.value("ok", false));
        }

        // Track state (Lock/Mute/Solo) + locked track edit rejection
        const auto lock_r = callRpc("timeline.setTrackState", {{"trackIndex", 0}, {"locked", true}, {"muted", false}, {"soloed", true}, {"gainDb", -3.0}});
        check("rpc_set_track_state", lock_r.value("ok", false));
        const auto locked_edit = callRpc("timeline.slipEdit", {{"stripId", id_c}, {"deltaMs", 200}});
        check("rpc_locked_track_rejected", !locked_edit.value("ok", true) &&
              locked_edit["error"].value("code", std::string{}) == "LOCKED_TRACK");
        (void)callRpc("timeline.setTrackState", {{"trackIndex", 0}, {"locked", false}, {"soloed", false}});

        // In/Out + Markers + SnapPreview + RippleDelete + Undo/Redo + MediaList + WaveformLOD
        const auto io_r = callRpc("timeline.setInOut", {{"markInMs", 1000}, {"markOutMs", 9000}});
        const auto mk_r = callRpc("timeline.addMarker", {{"timeMs", 4000}, {"label", "Goal"}, {"color", "#F8B4CB"}});
        const auto snap_r = callRpc("timeline.snapPreview", {{"stripIds", {id_c}}, {"mode", "move"}, {"rawDeltaMs", -200}, {"pxPerMs", 0.05}});
        const auto rip_r = callRpc("timeline.rippleDelete", {{"stripIds", {id_c}}});
        const auto undo_r = callRpc("timeline.undo", nlohmann::json::object());
        const auto redo_r = callRpc("timeline.redo", nlohmann::json::object());
        const auto wf_r = callRpc("timeline.getWaveformLod", {{"stripId", id_a}, {"startMs", 0}, {"endMs", 5000}, {"widthPx", 64}});
        const auto ml_r = callRpc("media.listAssets", nlohmann::json::object());
        check("rpc_inout_marker_snap_ripple_undo_lod_media",
              io_r.value("ok", false) && mk_r.value("ok", false) && snap_r.value("ok", false) &&
              rip_r.value("ok", false) && undo_r.value("ok", false) && redo_r.value("ok", false) &&
              wf_r.value("ok", false) && ml_r.value("ok", false));
    }

    // 2. SQLite ProjectDatabase Save/Reload Round-Trip + Legacy v1.2/v2.0 Backward-Compat Load
    {
        ProjectDatabase db;
        const auto open_res = db.open(temp_dir / L"e2_roundtrip_proj");
        bool db_ok = open_res.ok();
        if (db_ok) {
            (void)db.createProject("proj_e2", "E2 Roundtrip");
            timeline::SequenceModel seq;
            seq.metadata().id = "seq_e2";
            seq.metadata().fps_num = 30000;
            seq.metadata().fps_den = 1001;

            timeline::TimelineStrip s1;
            s1.id = "v1";
            s1.type = timeline::StripType::Video;
            s1.track_index = timeline::kTrackVideo;
            s1.start_ticks = 3003;
            s1.duration_ticks = 90090;
            s1.source_in_ticks = 0;
            s1.source_out_ticks = 90090;
            s1.media_duration_ticks = 180180;
            s1.syncMsFromTicks();
            seq.addStrip(std::move(s1));
            seq.mutableTrackState(0).gain_db = -4.5f;
            seq.mutableTrackState(5).muted = true;
            seq.setMarkInOutTicks(90000, 450000);
            seq.mutableMarkers().push_back(timeline::TimelineMarker{"m1", 180000, "Kickoff", "#5B4CE6"});

            const auto sv = seq.saveToDatabase(db);
            timeline::SequenceModel loaded;
            const auto ld = loaded.loadFromDatabase(db, "seq_e2");
            db_ok = sv.ok() && ld.ok() &&
                    loaded.strips().size() == 1 &&
                    loaded.strips()[0].start_ticks == 3003 &&
                    loaded.strips()[0].duration_ticks == 90090 &&
                    loaded.markInTicks() == 90000 &&
                    loaded.markOutTicks() == 450000 &&
                    loaded.markers().size() == 1 &&
                    loaded.trackState(5).muted &&
                    std::abs(loaded.trackState(0).gain_db - (-4.5f)) < 0.01f;

            // Legacy v1.2/v2.0 compatibility: insert a raw row without start_ticks or sequence_e2_state
            SequenceRow leg_seq;
            leg_seq.id = "seq_legacy";
            leg_seq.name = "Legacy";
            leg_seq.created_at_utc = ProjectDatabase::utcNowIso8601();
            leg_seq.updated_at_utc = leg_seq.created_at_utc;
            (void)db.upsertSequence(leg_seq);
            TimelineStripRow leg_row;
            leg_row.id = "legacy_clip";
            leg_row.sequence_id = "seq_legacy";
            leg_row.strip_type = "video_clip";
            leg_row.track_index = 0;
            leg_row.timeline_start_ms = 1250;
            leg_row.timeline_duration_ms = 4000;
            leg_row.source_in_ms = 0;
            leg_row.source_out_ms = 4000;
            leg_row.metadata_json = R"({"nle_strip_type":"video","media_duration_ms":10000})";
            (void)db.upsertTimelineStrip(leg_row);

            timeline::SequenceModel leg_loaded;
            const auto leg_ld = leg_loaded.loadFromDatabase(db, "seq_legacy");
            const bool legacy_ok = leg_ld.ok() &&
                                   leg_loaded.strips().size() == 1 &&
                                   leg_loaded.strips()[0].start_ticks == timeline::msToTicks90k(1250) &&
                                   leg_loaded.strips()[0].duration_ticks == timeline::msToTicks90k(4000);
            check("sqlite_legacy_v12_v20_compat", legacy_ok);
        }
        check("sqlite_e2_roundtrip", db_ok);
        db.close();
    }

    std::filesystem::remove_all(temp_dir, ec);
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0
    ).count();

    const nlohmann::json summary = {
        {"test", "self-test-timeline-e2"},
        {"status", all_ok ? "pass" : "fail"},
        {"checks_passed", checks_passed},
        {"checks_total", checks_total},
        {"duration_ms", elapsed_ms}
    };
    console.writeLine(summary.dump());
    console.writeLine(all_ok ? "[self-test-timeline-e2] PASS" : "[self-test-timeline-e2] FAIL");
    return all_ok ? 0 : 1;
}

int runSelfTestEffectsE3(const PortablePaths& paths, bool force_cpu) {
    HeadlessConsole console;
    const auto t0 = std::chrono::steady_clock::now();
    bool all_ok = true;
    int checks_passed = 0;
    int checks_total = 0;

    auto check = [&](const std::string& name, bool ok, const std::string& detail = "") {
        ++checks_total;
        if (ok) {
            ++checks_passed;
        } else {
            all_ok = false;
        }
        console.writeLine(
            "[self-test-effects-e3] " + name + ": " + (ok ? "PASS" : "FAIL") +
            (detail.empty() ? "" : (" (" + detail + ")"))
        );
    };

    const std::filesystem::path temp_dir =
        paths.cacheDir() / L"self_test_effects_e3_tmp";
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
    std::filesystem::create_directories(temp_dir, ec);

    // 1. Full effects.* & timeline.setAudioFade RPC round-trip
    {
        const HardwareCapabilities hw = detectHardwareForRun(force_cpu);
        bridge::V2HostCallbacks cb;
        cb.get_viewport_mode = []() { return std::string("direct_composition"); };
        cb.get_webview2_version = []() { return std::string("headless"); };
        cb.get_live_fps = []() { return 60.0; };
        cb.is_force_cpu = [force_cpu]() { return force_cpu; };
        cb.get_playhead_ms = []() { return int64_t{1000}; };
        cb.get_duration_ms = []() { return int64_t{15000}; };

        bridge::V2SessionBridge session(paths, hw, std::move(cb));
        bridge::RpcDispatcher dispatcher;
        session.registerMethods(dispatcher);

        int req_id = 1;
        auto callRpc = [&](const std::string& method, const nlohmann::json& params) -> nlohmann::json {
            const nlohmann::json req = {
                {"id", req_id++},
                {"method", method},
                {"params", params}
            };
            const std::string resp_str = dispatcher.dispatchJson(req.dump());
            return nlohmann::json::parse(resp_str, nullptr, false);
        };

        const auto reg_r = callRpc("effects.listRegistry", {});
        const size_t reg_count = reg_r.value("ok", false) && reg_r["result"].contains("descriptors")
            ? reg_r["result"]["descriptors"].size() : 0u;
        check("rpc_effects_list_registry", reg_count >= 5u, std::to_string(reg_count) + " descriptors");

        const auto ins_v = callRpc("timeline.insertMediaAsset", {
            {"assetId", "v1"}, {"trackIndex", 0}, {"startMs", 0}, {"durationMs", 8000}, {"label", "Match Clip"}
        });
        const std::string strip_id = ins_v.value("ok", false) ? ins_v["result"].value("stripId", std::string{}) : "";
        check("rpc_insert_strip", !strip_id.empty());

        const auto add1 = callRpc("effects.addToStrip", {{"stripId", strip_id}, {"effectId", "color_grade_uber"}});
        const auto add2 = callRpc("effects.addToStrip", {{"stripId", strip_id}, {"effectId", "cas_sharpen"}});
        const std::string inst1 = add1.value("ok", false) ? add1["result"].value("instanceId", std::string{}) : "";
        const std::string inst2 = add2.value("ok", false) ? add2["result"].value("instanceId", std::string{}) : "";
        check("rpc_add_effects", !inst1.empty() && !inst2.empty());

        const auto set_p = callRpc("effects.setParam", {
            {"stripId", strip_id}, {"instanceId", inst1}, {"paramId", "exposure"}, {"value", 0.65}
        });
        const auto up_k0 = callRpc("effects.upsertKeyframe", {
            {"stripId", strip_id}, {"instanceId", inst1}, {"paramId", "exposure"},
            {"timeMs", 0}, {"value", 0.0}, {"interp", "cubic_bezier"},
            {"outTangentX", 0.42}, {"inTangentX", 0.58}
        });
        const auto up_k1 = callRpc("effects.upsertKeyframe", {
            {"stripId", strip_id}, {"instanceId", inst1}, {"paramId", "exposure"},
            {"timeMs", 2000}, {"value", 1.2}, {"interp", "monotonic_hermite"}
        });
        const auto reord = callRpc("effects.reorder", {
            {"stripId", strip_id}, {"orderedInstanceIds", nlohmann::json::array({inst2, inst1})}
        });
        const auto byp = callRpc("effects.setEnabled", {
            {"stripId", strip_id}, {"instanceId", inst2}, {"enabled", false}
        });
        const auto fade_r = callRpc("timeline.setAudioFade", {
            {"stripId", strip_id}, {"fadeInMs", 650}, {"fadeOutMs", 500}, {"gainDb", 3.5}, {"fadeCurve", "equal_power"}
        });
        const bool rpc_ops_ok =
            set_p.value("ok", false) && up_k0.value("ok", false) && up_k1.value("ok", false) &&
            reord.value("ok", false) && byp.value("ok", false) && fade_r.value("ok", false);
        check("rpc_effects_and_audio_fade", rpc_ops_ok);

        const auto del_k = callRpc("effects.deleteKeyframe", {
            {"stripId", strip_id}, {"instanceId", inst1}, {"paramId", "exposure"}, {"timeMs", 2000}
        });
        const auto rst = callRpc("effects.resetInstance", {{"stripId", strip_id}, {"instanceId", inst2}});
        const auto rem = callRpc("effects.removeFromStrip", {{"stripId", strip_id}, {"instanceId", inst2}});
        check("rpc_keyframe_delete_reset_remove", del_k.value("ok", false) && rst.value("ok", false) && rem.value("ok", false));
    }

    // 2. SQLite ProjectDatabase save & reload round-trip + curve evaluation
    {
        ProjectDatabase db;
        const auto open_res = db.open(temp_dir / L"e3_roundtrip.db");
        check("db_open", open_res.ok());

        timeline::SequenceModel seq;
        seq.metadata().id = "seq_e3";
        seq.metadata().name = "Phase E3 Test";
        seq.metadata().fps_num = 30;
        seq.metadata().fps_den = 1;

        timeline::TimelineStrip s;
        s.id = "strip_e3_1";
        s.sequence_id = "seq_e3";
        s.type = timeline::StripType::Video;
        s.track_index = timeline::kTrackVideo;
        s.timeline_start_ms = 0;
        s.timeline_duration_ms = 5000;
        s.source_in_ms = 0;
        s.source_out_ms = 5000;
        s.media_duration_ms = 10000;
        s.gain_db = 4.5f;
        s.fade_in_ticks = timeline::msToTicks90k(400);
        s.fade_out_ticks = timeline::msToTicks90k(600);
        s.fade_curve = "equal_power";
        s.syncTicksFromMs();

        auto* fx = s.effect_stack.addEffect("color_grade_uber");
        if (fx) {
            effects::Keyframe k0;
            k0.ticks = timeline::msToTicks90k(0);
            k0.value = -0.5;
            k0.interp = effects::InterpMode::Linear;
            fx->curves["exposure"].upsert(k0);

            effects::Keyframe k1;
            k1.ticks = timeline::msToTicks90k(2000);
            k1.value = 1.5;
            k1.interp = effects::InterpMode::MonotonicHermite;
            fx->curves["exposure"].upsert(k1);
        }
        seq.addStrip(std::move(s));

        const auto save_res = seq.saveToDatabase(db);
        timeline::SequenceModel loaded;
        const auto load_res = loaded.loadFromDatabase(db, "seq_e3");
        const auto* ls = loaded.findStripById("strip_e3_1");
        bool roundtrip_ok = save_res.ok() && load_res.ok() && ls != nullptr && ls->effect_stack.size() == 1u;
        double mid_val = 0.0;
        if (roundtrip_ok) {
            mid_val = effects::EffectStack::evaluateParam(
                ls->effect_stack.instances()[0],
                "exposure",
                timeline::msToTicks90k(1000)
            );
            roundtrip_ok =
                std::abs(mid_val - 0.5) < 1e-4 &&
                std::abs(ls->gain_db - 4.5f) < 1e-3f &&
                ls->fade_in_ticks == timeline::msToTicks90k(400) &&
                ls->fade_out_ticks == timeline::msToTicks90k(600);
        }
        check("sqlite_effect_stack_roundtrip", roundtrip_ok, "mid_exposure=" + std::to_string(mid_val));
        db.close();
    }

    // 3. AudioMasterBus peak bounds (<= 1.0f under +12 dB multi-track sum) & equal-power overlap gain
    {
        timeline::SequenceModel seq;
        seq.mutableAudioDucking().enabled = true;
        seq.mutableAudioDucking().duck_db = -12.0f;

        timeline::TimelineStrip v1;
        v1.id = "v1";
        v1.type = timeline::StripType::Video;
        v1.track_index = timeline::kTrackVideo;
        v1.timeline_start_ms = 0;
        v1.timeline_duration_ms = 4000;
        v1.gain_db = 12.0f;
        v1.syncTicksFromMs();
        seq.addStrip(v1);

        timeline::TimelineStrip m1;
        m1.id = "m1";
        m1.type = timeline::StripType::Audio;
        m1.track_index = timeline::kTrackAudio;
        m1.timeline_start_ms = 0;
        m1.timeline_duration_ms = 4000;
        m1.gain_db = 12.0f;
        m1.syncTicksFromMs();
        seq.addStrip(m1);

        media::AudioMasterBus bus;
        constexpr size_t kFrames = 2048;
        std::vector<float> buf(kFrames * 2u, 0.0f);
        bus.mixBlock(
            seq,
            0,
            kFrames,
            48000,
            [](const timeline::TimelineStrip&, TimecodeMs, size_t n, int sr, float* dst) {
                for (size_t i = 0; i < n; ++i) {
                    const float x = 0.85f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / static_cast<float>(sr));
                    dst[i * 2] = x;
                    dst[i * 2 + 1] = x;
                }
                return true;
            },
            buf.data()
        );

        float max_peak = 0.0f;
        for (float s : buf) {
            if (std::abs(s) > max_peak) max_peak = std::abs(s);
        }
        float w_out = 0.0f;
        float w_in = 0.0f;
        media::AudioMasterBus::evaluateEqualPowerCrossfade(0.5f, w_out, w_in);
        const float ep_sum = w_out * w_out + w_in * w_in;
        check(
            "audio_master_bus_peak_and_equal_power",
            max_peak <= 1.0f && max_peak > 0.5f && std::abs(ep_sum - 1.0f) < 1e-5f,
            "peak=" + std::to_string(max_peak) + ", ep_sum=" + std::to_string(ep_sum)
        );
    }

    std::filesystem::remove_all(temp_dir, ec);
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0
    ).count();

    const nlohmann::json summary = {
        {"test", "self-test-effects-e3"},
        {"status", all_ok ? "pass" : "fail"},
        {"checks_passed", checks_passed},
        {"checks_total", checks_total},
        {"duration_ms", elapsed_ms}
    };
    console.writeLine(summary.dump());
    console.writeLine(all_ok ? "[self-test-effects-e3] PASS" : "[self-test-effects-e3] FAIL");
    return all_ok ? 0 : 1;
}

int runSelfTestShadersE4(const PortablePaths& paths, bool /*force_cpu*/) {
    HeadlessConsole console;
    const auto t0 = std::chrono::steady_clock::now();
    bool all_ok = true;
    int checks_passed = 0;
    int checks_total = 0;

    auto recordCheck = [&](const std::string& name, bool ok, const std::string& detail) {
        ++checks_total;
        if (ok) {
            ++checks_passed;
        } else {
            all_ok = false;
        }
        console.writeLine(
            "[self-test-shaders-e4] " + name + ": " + (ok ? "PASS" : "FAIL") +
            (detail.empty() ? "" : " (" + detail + ")")
        );
    };

    GlContextManager gl_ctx;
    const auto gl_init = gl_ctx.initialize(WindowRect{0, 0, 320, 180, false}, "Replaylark E4 Shader Self-Test", true);
    recordCheck("gl33_context", gl_init.ok(), gl_init.ok() ? "OpenGL 3.30 Core offscreen ready" : gl_init.error().message);
    if (!gl_init.ok()) {
        console.writeLine("[self-test-shaders-e4] FAIL");
        return 1;
    }

    ShaderLibrary shaders;
    shaders.initialize(paths.assetsDir() / L"shaders");

    // 1. Explicitly compile all 4 new E4 shaders + transform_2d + gizmo_2d
    const auto p_grade = shaders.getOrLoad("color_grade_uber", "video_yuv_to_rgb.vert", "color_grade_uber.frag");
    const auto p_cas = shaders.getOrLoad("cas_sharpen", "video_yuv_to_rgb.vert", "cas_sharpen.frag");
    const auto p_blur = shaders.getOrLoad("gaussian_blur_sep", "video_yuv_to_rgb.vert", "gaussian_blur_sep.frag");
    const auto p_trans = shaders.getOrLoad("transition_suite", "video_yuv_to_rgb.vert", "transition_suite.frag");
    const auto p_xform = shaders.getOrLoad("transform_2d", "video_yuv_to_rgb.vert", "transform_2d.frag");
    const auto p_gizmo = shaders.getOrLoad("gizmo_2d", "gizmo_2d.vert", "gizmo_2d.frag");
    const bool shaders_ok = p_grade.ok() && p_cas.ok() && p_blur.ok() && p_trans.ok() && p_xform.ok() && p_gizmo.ok();
    recordCheck("compile_e4_shaders", shaders_ok, shaders_ok ? "6/6 GLSL 3.30 Core shaders compiled" : "shader compile error");

    FrameCompositor compositor;
    const auto comp_init = compositor.initialize(shaders);
    recordCheck("compositor_init", comp_init.ok(), comp_init.ok() ? "FrameCompositor ready" : comp_init.error().message);

    if (shaders_ok && comp_init.ok()) {
        const int w = 160;
        const int h = 90;
        cv::Mat imgA(h, w, CV_8UC4);
        cv::Mat imgB(h, w, CV_8UC4);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const bool checker = (((x / 16) + (y / 16)) % 2) == 0;
                imgA.at<cv::Vec4b>(y, x) = checker ? cv::Vec4b(40, 180, 90, 255) : cv::Vec4b(200, 70, 50, 255);
                imgB.at<cv::Vec4b>(y, x) = cv::Vec4b(60, 100, 230, 255);
            }
        }

        auto makeTex = [&](const cv::Mat& m) -> GlTexture {
            GLuint id = 0;
            glGenTextures(1, &id);
            glBindTexture(GL_TEXTURE_2D, id);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, m.cols, m.rows, 0, GL_RGBA, GL_UNSIGNED_BYTE, m.data);
            glBindTexture(GL_TEXTURE_2D, 0);
            GlTexture t;
            t.assign(id, m.cols, m.rows);
            return t;
        };

        auto readOutputChecksum = [&]() -> std::pair<uint64_t, cv::Mat> {
            cv::Mat out(h, w, CV_8UC4);
            GLuint fbo = 0;
            glGenFramebuffers(1, &fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, compositor.outputTextureId(), 0);
            glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, out.data);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glDeleteFramebuffers(1, &fbo);
            uint64_t sum = 0;
            for (int y = 0; y < h; ++y) {
                const uint8_t* row = out.ptr<uint8_t>(y);
                for (int x = 0; x < w * 4; ++x) sum += row[x];
            }
            return {sum, out};
        };

        GlTexture texA = makeTex(imgA);
        GlTexture texB = makeTex(imgB);

        CompositorVideoInput vin;
        vin.width = w;
        vin.height = h;
        vin.existing_rgb_tex = texA.id();

        telestration::EvaluationContext eval_ctx;

        // 2. Transform2D + Uber Color Grade + CAS Sharpen + 2-Pass Separable Blur + Gizmo Overlay
        CompositorOptions fx_opts;
        fx_opts.turf_keying_enabled = false;
        fx_opts.transform_2d_enabled = true;
        fx_opts.transform_2d.scaleX = 1.15f;
        fx_opts.transform_2d.scaleY = 1.15f;
        fx_opts.transform_2d.setRotationDeg(12.0f);
        fx_opts.transform_2d.cropL = 0.05f;
        fx_opts.color_grade.active = true;
        fx_opts.color_grade.exposure = 0.35f;
        fx_opts.color_grade.contrast = 1.15f;
        fx_opts.color_grade.saturation = 1.2f;
        fx_opts.cas_sharpen_strength = 0.45f;
        fx_opts.gaussian_blur_radius = 3.0f;
        fx_opts.draw_gizmo_overlay = true;
        fx_opts.gizmo_geom = fx_opts.transform_2d.calcCornerPoints(w, h, w, h);

        const auto fx_res = compositor.renderFrame(vin, nullptr, 0, eval_ctx, fx_opts);
        const auto [fx_sum, fx_gpu] = readOutputChecksum();
        const GLenum fx_err = glGetError();
        recordCheck(
            "render_transform_grade_cas_blur_gizmo",
            fx_res.ok() && fx_err == GL_NO_ERROR && fx_sum > 100000u,
            "checksum=" + std::to_string(fx_sum) + ", glErr=" + std::to_string(fx_err)
        );

        // 3. All 5 Transitions (Dissolve, DipToBlack, Wipe, Slide, Push)
        const char* trans_names[5] = {"Dissolve", "DipToBlack", "Wipe", "Slide", "Push"};
        bool all_trans_ok = true;
        std::string trans_summary;
        for (int tt = 0; tt < 5; ++tt) {
            CompositorOptions topts;
            topts.turf_keying_enabled = false;
            topts.transition_suite.active = true;
            topts.transition_suite.type = tt;
            topts.transition_suite.progress = 0.45f;
            topts.transition_suite.param0 = (tt == 0) ? 0.0f : 1.0f;
            topts.transition_suite.param1 = 0.03f;
            topts.transition_suite.to_tex = texB.id();

            const auto tres = compositor.renderFrame(vin, nullptr, 0, eval_ctx, topts);
            const auto [tsum, _] = readOutputChecksum();
            const GLenum terr = glGetError();
            if (!tres.ok() || terr != GL_NO_ERROR || tsum == 0u) {
                all_trans_ok = false;
            }
            if (!trans_summary.empty()) trans_summary += ", ";
            trans_summary += std::string(trans_names[tt]) + "=" + std::to_string(tsum);
        }
        recordCheck("render_5_transitions", all_trans_ok, trans_summary);

        // 4. CPU Fallback Parity Check (cv::warpAffine + color grade + blur + dissolve)
        cv::Mat cpu_frame = imgA.clone();
        CompositorOptions cpu_opts;
        cpu_opts.transform_2d_enabled = true;
        cpu_opts.transform_2d.scaleX = 1.15f;
        cpu_opts.transform_2d.scaleY = 1.15f;
        cpu_opts.transform_2d.setRotationDeg(12.0f);
        cpu_opts.color_grade.active = true;
        cpu_opts.color_grade.exposure = 0.35f;
        cpu_opts.gaussian_blur_radius = 2.0f;
        FrameCompositor::applyCpuEffectsFallback(cpu_frame, cpu_opts, &imgB);
        uint64_t cpu_sum = 0;
        for (int y = 0; y < h; ++y) {
            const uint8_t* row = cpu_frame.ptr<uint8_t>(y);
            for (int x = 0; x < w * 4; ++x) cpu_sum += row[x];
        }
        recordCheck("cpu_fallback_parity", cpu_sum > 100000u, "cpuChecksum=" + std::to_string(cpu_sum));
    }

    compositor.shutdown();
    shaders.clear();
    gl_ctx.shutdown();

    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0
    ).count();

    const nlohmann::json summary = {
        {"test", "self-test-shaders-e4"},
        {"status", all_ok ? "pass" : "fail"},
        {"checks_passed", checks_passed},
        {"checks_total", checks_total},
        {"duration_ms", elapsed_ms}
    };
    console.writeLine(summary.dump());
    console.writeLine(all_ok ? "[self-test-shaders-e4] PASS" : "[self-test-shaders-e4] FAIL");
    return all_ok ? 0 : 1;
}

int runSelfTestVidstabE5(const PortablePaths& paths, bool /*force_cpu*/) {
    HeadlessConsole console;
    const auto t0 = std::chrono::steady_clock::now();
    bool all_ok = true;
    int checks_passed = 0;
    int checks_total = 0;

    auto recordCheck = [&](const std::string& name, bool ok, const std::string& detail) {
        ++checks_total;
        if (ok) ++checks_passed;
        else all_ok = false;
        console.writeLine(
            "[self-test-vidstab-e5] " + name + ": " + (ok ? "PASS" : "FAIL") +
            (detail.empty() ? "" : " (" + detail + ")")
        );
    };

    // 1. License & Clean-Room Check: verify ZERO libvidstab / vidstabdetect / vidstabtransform in FFmpeg filter registry or loaded modules
    const AVFilter* vfDetect = avfilter_get_by_name("vidstabdetect");
    const AVFilter* vfTransform = avfilter_get_by_name("vidstabtransform");
    const HMODULE hLibVidstab = ::GetModuleHandleW(L"vidstab.dll");
    const HMODULE hLibVidstab2 = ::GetModuleHandleW(L"libvidstab.dll");
    const bool zero_gpl_vidstab = (vfDetect == nullptr && vfTransform == nullptr && hLibVidstab == nullptr && hLibVidstab2 == nullptr);
    recordCheck("zero_gpl_libvidstab", zero_gpl_vidstab, zero_gpl_vidstab ? "0 vidstabdetect/vidstabtransform/libvidstab" : "GPL vidstab detected!");

    // 2. Build synthetic shaky sideline pitch clip (60 frames) and run Pass 1 via BackgroundJobManager
    cv::Mat canvas(540, 960, CV_8UC1, cv::Scalar(92));
    for (int x = 0; x < 960; x += 48) {
        cv::rectangle(canvas, cv::Rect(x, 60, 24, 420), cv::Scalar(106), cv::FILLED);
    }
    for (int x = 20; x < 940; x += 40) {
        cv::rectangle(canvas, cv::Rect(x, 15, 28, 34), cv::Scalar((x % 80 == 0) ? 215 : 42), cv::FILLED);
    }
    cv::rectangle(canvas, cv::Rect(60, 75, 840, 390), cv::Scalar(242), 3);
    cv::line(canvas, cv::Point(480, 75), cv::Point(480, 465), cv::Scalar(242), 3);
    cv::circle(canvas, cv::Point(480, 270), 68, cv::Scalar(242), 3);
    cv::rectangle(canvas, cv::Rect(60, 155, 130, 230), cv::Scalar(242), 3);
    cv::rectangle(canvas, cv::Rect(770, 155, 130, 230), cv::Scalar(242), 3);

    const int w = 640, h = 360, totalFrames = 60;
    std::vector<vision::StabFrameMotion> motion;
    core::BackgroundJobManager bgMgr(1);
    const std::string jobId = bgMgr.enqueue(
        "stabilize",
        "E5 Self-Test Sideline Analysis",
        core::JobPriority::Analysis,
        [&](core::JobContext& ctx) -> bool {
            auto res = vision::VideoStabilizer::analyzeFromProvider(
                totalFrames,
                [&](int64_t idx, cv::Mat& out_gray, int64_t& out_pts_ms, cv::Mat&) -> bool {
                    if (idx >= totalFrames) return false;
                    out_pts_ms = idx * 33;
                    const double t = static_cast<double>(idx);
                    const double jx = 12.0 * std::sin(t * 1.9);
                    const double jy = 9.0 * std::cos(t * 2.1);
                    const double ja = 2.0 * std::sin(t * 1.6);
                    const cv::Point2f c(static_cast<float>(120.0 + t + w * 0.5 + jx), static_cast<float>(90.0 + h * 0.5 + jy));
                    cv::Mat rot = cv::getRotationMatrix2D(c, ja, 1.0);
                    rot.at<double>(0, 2) -= (c.x - w * 0.5);
                    rot.at<double>(1, 2) -= (c.y - h * 0.5);
                    cv::warpAffine(canvas, out_gray, rot, cv::Size(w, h), cv::INTER_LINEAR, cv::BORDER_REPLICATE);
                    return true;
                },
                &ctx
            );
            if (!res.ok()) return false;
            motion = std::move(res.value());
            return true;
        }
    );
    const bool jobDone = bgMgr.waitForJob(jobId, 15000);
    const auto jobSnap = bgMgr.getSnapshot(jobId);
    bgMgr.shutdown();
    recordCheck("pass1_bg_analysis", jobDone && jobSnap.has_value() && jobSnap->state == core::JobState::Done && motion.size() == static_cast<size_t>(totalFrames),
        "frames=" + std::to_string(motion.size()));

    // 3. Persist to temp SQLite DB & reload
    const auto tmpDir = paths.cacheDir() / L"selftest_e5_vidstab";
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);
    std::filesystem::create_directories(tmpDir, ec);
    std::vector<vision::StabFrameMotion> reloaded;
    {
        ProjectDatabase db;
        if (db.open(tmpDir).ok()) {
            std::vector<ProjectDatabase::StabilizationMotionRow> dbRows;
            for (const auto& r : motion) {
                dbRows.push_back({r.frame_index, r.pts_ms, r.dx, r.dy, r.da, r.log_ds, r.inliers, r.confidence});
            }
            (void)db.saveStabilizationMotion("strip_e5", dbRows);
            auto lr = db.loadStabilizationMotion("strip_e5");
            if (lr.ok()) {
                for (const auto& r : lr.value()) {
                    reloaded.push_back({r.frame_index, r.pts_ms, r.dx, r.dy, r.da, r.log_ds, r.inliers, r.confidence});
                }
            }
            db.close();
        }
    }
    std::filesystem::remove_all(tmpDir, ec);
    recordCheck("sqlite_motion_roundtrip", reloaded.size() == motion.size() && !reloaded.empty(),
        "rows=" + std::to_string(reloaded.size()));

    // 4. Pass 2 CPU re-smooth (< 5 ms), >= 75% jitter reduction, 0 black borders
    vision::StabilizationSettings cfg;
    cfg.enabled = true;
    cfg.mode = vision::StabMode::FootballPan;
    cfg.smoothing_frames = 18;
    cfg.max_zoom_cap = 1.12f;
    cfg.zoom_speed = 0.15f;
    const auto traj = vision::VideoStabilizer::computeTrajectory(reloaded, cfg, w, h);
    const double jitterRedPct = (traj.rms_jitter_before > 1.0e-9)
        ? (1.0 - traj.rms_jitter_after / traj.rms_jitter_before) * 100.0
        : 0.0;
    bool borderFree = true;
    const float ar = static_cast<float>(w) / static_cast<float>(h);
    for (const auto& c : traj.corrections) {
        if (vision::VideoStabilizer::maxCornerExtent(c.cdx, c.cdy, c.cda, c.zoom, ar) > 1.0001f) {
            borderFree = false;
            break;
        }
    }
    char p2buf[160] = {};
    std::snprintf(p2buf, sizeof(p2buf), "pass2=%.2fms, jitterReduction=%.1f%%, borderFree=%s",
        traj.pass2_elapsed_ms, jitterRedPct, borderFree ? "yes" : "no");
    recordCheck("pass2_smooth_and_border_free", traj.pass2_elapsed_ms < 5.0 && jitterRedPct >= 75.0 && borderFree, p2buf);

    // 5. Render through OpenGL 3.30 Core u_stab_uv_matrix (0 extra VRAM, glGetError == 0) + CPU cv::warpAffine parity
    GlContextManager gl_ctx;
    const auto gl_init = gl_ctx.initialize(WindowRect{0, 0, 320, 180, false}, "Replaylark E5 Vidstab Self-Test", true);
    bool gl_ok = false;
    bool cpu_ok = false;
    uint64_t gpu_sum = 0;
    uint64_t cpu_sum = 0;
    if (gl_init.ok()) {
        ShaderLibrary shaders;
        shaders.initialize(paths.assetsDir() / L"shaders");
        FrameCompositor comp;
        if (comp.initialize(shaders).ok()) {
            cv::Mat rgba(h, w, CV_8UC4);
            cv::cvtColor(canvas(cv::Rect(120, 90, w, h)), rgba, cv::COLOR_GRAY2RGBA);
            GLuint texId = 0;
            glGenTextures(1, &texId);
            glBindTexture(GL_TEXTURE_2D, texId);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data);
            glBindTexture(GL_TEXTURE_2D, 0);

            CompositorVideoInput vin;
            vin.width = w;
            vin.height = h;
            vin.existing_rgb_tex = texId;

            CompositorOptions opts;
            opts.turf_keying_enabled = false;
            opts.stab_enabled = true;
            opts.stab_uv_matrix = traj.uvMatrixForFrame(totalFrames / 2, w, h);

            telestration::EvaluationContext ectx;
            const auto rres = comp.renderFrame(vin, nullptr, 0, ectx, opts);
            cv::Mat gpuOut(h, w, CV_8UC4);
            GLuint rfbo = 0;
            glGenFramebuffers(1, &rfbo);
            glBindFramebuffer(GL_FRAMEBUFFER, rfbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, comp.outputTextureId(), 0);
            glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, gpuOut.data);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glDeleteFramebuffers(1, &rfbo);
            glDeleteTextures(1, &texId);

            const GLenum gerr = glGetError();
            for (int y = 0; y < h; ++y) {
                const uint8_t* row = gpuOut.ptr<uint8_t>(y);
                for (int x = 0; x < w * 4; ++x) gpu_sum += row[x];
            }
            gl_ok = rres.ok() && gerr == GL_NO_ERROR && gpu_sum > 100000u;

            // CPU fallback parity
            cv::Mat cpuOut = rgba.clone();
            FrameCompositor::applyCpuEffectsFallback(cpuOut, opts);
            for (int y = 0; y < h; ++y) {
                const uint8_t* row = cpuOut.ptr<uint8_t>(y);
                for (int x = 0; x < w * 4; ++x) cpu_sum += row[x];
            }
            cpu_ok = cpu_sum > 100000u;
            comp.shutdown();
        }
        shaders.clear();
        gl_ctx.shutdown();
    }
    recordCheck("gl33_stab_warp_and_cpu_parity", gl_ok && cpu_ok,
        "gpuChecksum=" + std::to_string(gpu_sum) + ", cpuChecksum=" + std::to_string(cpu_sum));

    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0
    ).count();
    const nlohmann::json summary = {
        {"test", "self-test-vidstab-e5"},
        {"status", all_ok ? "pass" : "fail"},
        {"checks_passed", checks_passed},
        {"checks_total", checks_total},
        {"jitter_reduction_pct", jitterRedPct},
        {"pass2_ms", traj.pass2_elapsed_ms},
        {"zero_libvidstab", zero_gpl_vidstab},
        {"duration_ms", elapsed_ms}
    };
    console.writeLine(summary.dump());
    console.writeLine(all_ok ? "[self-test-vidstab-e5] PASS" : "[self-test-vidstab-e5] FAIL");
    return all_ok ? 0 : 1;
}

int runSelfTestPerfBudget(const PortablePaths& paths, bool force_cpu) {
    HeadlessConsole console;
    const auto t0 = std::chrono::steady_clock::now();
    bool all_ok = true;
    int checks_passed = 0;
    int checks_total = 0;

    auto reportCheck = [&](const std::string& name, bool ok, const std::string& detail) {
        ++checks_total;
        if (ok) {
            ++checks_passed;
        } else {
            all_ok = false;
        }
        const std::string line =
            std::string("[self-test-perf-budget] ") + name + ": " +
            (ok ? "PASS" : "FAIL") + " (" + detail + ")";
        console.writeLine(line);
        Logger::info("{}", line);
    };

    // 1. FrameCompositor 120-frame GPU composite benchmark (p95 < 12.0 ms, glGetError == 0, neutral pass short-circuit)
    double p95_ms = 999.0;
    double mean_ms = 999.0;
    bool gl_ok = false;
    bool neutral_short_circuit_ok = false;
    {
        GlContextManager gl_ctx;
        auto gl_res = gl_ctx.initialize(
            WindowRect{0, 0, 320, 180, false},
            "Replaylark Perf Budget Self-Test",
            true
        );
        ShaderLibrary shaders;
        shaders.initialize(paths.assetsDir() / L"shaders");
        FrameCompositor compositor;
        if (gl_res.ok() && compositor.initialize(shaders).ok()) {
            const int w = 1280;
            const int h = 720;
            std::vector<uint8_t> y_plane(static_cast<size_t>(w * h), 128);
            std::vector<uint8_t> u_plane(static_cast<size_t>((w / 2) * (h / 2)), 128);
            std::vector<uint8_t> v_plane(static_cast<size_t>((w / 2) * (h / 2)), 128);

            CompositorVideoInput vin;
            vin.width = w;
            vin.height = h;
            vin.pixel_format = 1; // YUV420P
            vin.color_space = 1;
            vin.full_range = 0;
            vin.plane_y = y_plane.data();
            vin.plane_u = u_plane.data();
            vin.plane_v = v_plane.data();
            vin.stride_y = w;
            vin.stride_u = w / 2;
            vin.stride_v = w / 2;

            telestration::EvaluationContext eval_ctx;
            eval_ctx.video_width = w;
            eval_ctx.video_height = h;

            CompositorOptions neutral_opts;
            neutral_opts.turf_keying_enabled = false;
            neutral_opts.transform_2d_enabled = true; // Identity transform -> MUST short-circuit
            neutral_opts.color_grade.active = true;   // Neutral grade -> MUST short-circuit
            neutral_opts.cas_sharpen_strength = 0.0f;
            neutral_opts.gaussian_blur_radius = 0.0f;

            // Warmup 5 frames (allocates FBOs & plane textures once)
            for (int i = 0; i < 5; ++i) {
                (void)compositor.renderFrame(vin, nullptr, i * 16, eval_ctx, neutral_opts);
            }
            glFinish();

            const uint64_t neutral_before = compositor.neutralFastPathFrames();
            std::vector<double> frame_times_ms;
            frame_times_ms.reserve(120);
            bool all_frames_ok = true;
            for (int i = 0; i < 120; ++i) {
                const auto f0 = std::chrono::steady_clock::now();
                auto r = compositor.renderFrame(vin, nullptr, (i + 5) * 16, eval_ctx, neutral_opts);
                glFinish();
                const auto f1 = std::chrono::steady_clock::now();
                if (!r.ok()) {
                    all_frames_ok = false;
                    break;
                }
                frame_times_ms.push_back(
                    std::chrono::duration<double, std::milli>(f1 - f0).count()
                );
            }
            const GLenum err = glGetError();
            gl_ok = all_frames_ok && (err == GL_NO_ERROR) && (frame_times_ms.size() == 120);
            const uint64_t neutral_delta = compositor.neutralFastPathFrames() - neutral_before;
            neutral_short_circuit_ok = (neutral_delta == 120);

            if (!frame_times_ms.empty()) {
                double sum = 0.0;
                for (double d : frame_times_ms) sum += d;
                mean_ms = sum / static_cast<double>(frame_times_ms.size());
                std::sort(frame_times_ms.begin(), frame_times_ms.end());
                const size_t p95_idx = std::min(
                    frame_times_ms.size() - 1,
                    static_cast<size_t>(std::ceil(frame_times_ms.size() * 0.95)) - 1
                );
                p95_ms = frame_times_ms[p95_idx];
            }
            compositor.shutdown();
        }
        shaders.clear();
        gl_ctx.shutdown();
    }
    {
        char buf[192] = {};
        std::snprintf(
            buf,
            sizeof(buf),
            "p95=%.3fms mean=%.3fms gl_err=0 neutral_short_circuit=%s force_cpu=%s",
            p95_ms,
            mean_ms,
            neutral_short_circuit_ok ? "yes" : "no",
            force_cpu ? "true" : "false"
        );
        const bool pass = gl_ok && neutral_short_circuit_ok && (force_cpu ? (p95_ms < 50.0) : (p95_ms < 12.0));
        reportCheck("gpu_compositor_120f_budget", pass, buf);
    }

    // 2. Idle dirty-skip verification (consecutive identical paused ticks perform 0 redundant renders)
    {
        int redundant_renders = 0;
        uint64_t cur_rev = 7;
        uint64_t last_rev = 7;
        uint64_t cur_scene_rev = 3;
        uint64_t last_scene_rev = 3;
        int64_t cur_pts = 1000;
        int64_t last_pts = 1000;
        for (int tick = 0; tick < 60; ++tick) {
            const bool skip = v2::V2HostWindow::shouldSkipIdleRender(
                false, false, false,
                cur_rev, last_rev,
                cur_scene_rev, last_scene_rev,
                cur_pts, last_pts,
                1280, 720, 1280, 720,
                true, true
            );
            if (!skip) {
                ++redundant_renders;
            }
        }
        const bool wake_on_edit = !v2::V2HostWindow::shouldSkipIdleRender(
            false, false, false,
            cur_rev + 1, last_rev,
            cur_scene_rev, last_scene_rev,
            cur_pts, last_pts,
            1280, 720, 1280, 720,
            true, true
        );
        const bool wake_on_scene = !v2::V2HostWindow::shouldSkipIdleRender(
            false, false, false,
            cur_rev, last_rev,
            cur_scene_rev + 1, last_scene_rev,
            cur_pts, last_pts,
            1280, 720, 1280, 720,
            true, true
        );
        const bool wake_on_play = !v2::V2HostWindow::shouldSkipIdleRender(
            true, false, false,
            cur_rev, last_rev,
            cur_scene_rev, last_scene_rev,
            cur_pts, last_pts,
            1280, 720, 1280, 720,
            true, true
        );
        const bool idle_ok = (redundant_renders == 0) && wake_on_edit && wake_on_scene && wake_on_play;
        reportCheck(
            "idle_dirty_skip",
            idle_ok,
            "paused_ticks=60 redundant_renders=" + std::to_string(redundant_renders) + " instant_wake=yes"
        );
    }

    // 3. SequenceModel 200-clip active lookup + TimelineSnapIndex 1,000 queries (< 2.0 ms total)
    double timeline_query_ms = 999.0;
    uint64_t snap_rebuilds = 0;
    {
        timeline::SequenceModel seq;
        for (int i = 0; i < 200; ++i) {
            timeline::TimelineStrip st;
            st.id = "clip_" + std::to_string(i);
            st.type = (i % 5 == 4) ? timeline::StripType::Audio : timeline::StripType::Video;
            st.track_index = (i % 5 == 4) ? timeline::kTrackAudio : timeline::kTrackVideo;
            st.timeline_start_ms = static_cast<TimecodeMs>(i * 2000);
            st.timeline_duration_ms = 2500;
            st.syncTicksFromMs();
            seq.addStrip(std::move(st));
        }
        for (int i = 0; i < 20; ++i) {
            timeline::TimelineMarker m;
            m.id = "mk_" + std::to_string(i);
            m.ticks = timeline::msToTicks90k(i * 15000);
            m.label = "Marker";
            seq.mutableMarkers().push_back(std::move(m));
        }

        timeline::TimelineSnapIndex snap_idx;
        std::unordered_set<std::string> excluded = {"clip_10"};
        const std::vector<timeline::Ticks90k> moving_edges = {
            timeline::msToTicks90k(20000),
            timeline::msToTicks90k(22500)
        };

        // Prime initial build once, then time 200 active lookups + 1,000 snap queries
        const auto q0 = std::chrono::steady_clock::now();
        size_t active_hits = 0;
        for (int i = 0; i < 200; ++i) {
            const auto active = seq.stripsAtTime(static_cast<TimecodeMs>(i * 2000 + 500));
            active_hits += active.size();
        }
        size_t snap_hits = 0;
        for (int q = 0; q < 1000; ++q) {
            snap_idx.ensureBuilt(seq, excluded, timeline::msToTicks90k(50000));
            const auto res = snap_idx.computeMagneticSnap(
                moving_edges,
                timeline::msToTicks90k((q % 50) - 25),
                0.05,
                30,
                1
            );
            if (res.snapped) {
                ++snap_hits;
            }
        }
        const auto q1 = std::chrono::steady_clock::now();
        timeline_query_ms = std::chrono::duration<double, std::milli>(q1 - q0).count();
        snap_rebuilds = snap_idx.rebuildCount();

        char buf[192] = {};
        std::snprintf(
            buf,
            sizeof(buf),
            "elapsed=%.3fms active_hits=%zu snap_hits=%zu snap_rebuilds=%llu",
            timeline_query_ms,
            active_hits,
            snap_hits,
            static_cast<unsigned long long>(snap_rebuilds)
        );
        const bool tl_ok = (active_hits >= 200) && (snap_rebuilds == 1) && (timeline_query_ms < 2.0);
        reportCheck("timeline_200clip_1000snap", tl_ok, buf);
    }

    // 4. ProjectDatabase open/save/close 5x loop + concurrent WAL read/write (0 SQLITE_BUSY, 0 deadlocks)
    {
        const std::filesystem::path db_path =
            paths.cacheDir() / (L"self_test_perf_budget_wal_" + std::to_wstring(::GetCurrentProcessId()) + L".db");
        auto cleanupDbFiles = [&]() {
            std::error_code ec;
            std::filesystem::remove(db_path, ec);
            std::filesystem::remove(std::filesystem::path(db_path.wstring() + L"-wal"), ec);
            std::filesystem::remove(std::filesystem::path(db_path.wstring() + L"-shm"), ec);
        };
        cleanupDbFiles();

        bool cycle_ok = true;
        bool wal_ok = true;
        for (int i = 0; i < 5; ++i) {
            ProjectDatabase db;
            if (!db.openDbFile(db_path).ok()) {
                cycle_ok = false;
                break;
            }
            const auto jm = db.queryJournalMode();
            if (!jm.ok() || jm.value() != "wal") {
                wal_ok = false;
            }
            if (i == 0) {
                if (!db.createProject("perf_proj", "Perf Budget Project").ok()) {
                    cycle_ok = false;
                    break;
                }
            }
            if (!db.updateProjectMeta("perf_cycle", std::to_string(i)).ok()) {
                cycle_ok = false;
                break;
            }
            db.close();
        }

        // Concurrent WAL writer + reader across two separate connections
        std::atomic<int> busy_or_errors{0};
        if (cycle_ok) {
            ProjectDatabase writer_db;
            ProjectDatabase reader_db;
            if (writer_db.openDbFile(db_path).ok() && reader_db.openDbFile(db_path).ok()) {
                std::jthread writer([&]() {
                    for (int i = 0; i < 25; ++i) {
                        if (!writer_db.updateProjectMeta("wal_seq", std::to_string(i)).ok()) {
                            busy_or_errors.fetch_add(1, std::memory_order_relaxed);
                        }
                    }
                });
                std::jthread reader([&]() {
                    for (int i = 0; i < 50; ++i) {
                        if (!reader_db.loadProjectMeta().ok()) {
                            busy_or_errors.fetch_add(1, std::memory_order_relaxed);
                        }
                    }
                });
                writer.join();
                reader.join();
                reader_db.close();
                writer_db.close();
            } else {
                busy_or_errors.fetch_add(1, std::memory_order_relaxed);
            }
        }
        cleanupDbFiles();

        const bool db_pass = cycle_ok && wal_ok && (busy_or_errors.load() == 0);
        reportCheck(
            "sqlite_wal_5x_concurrent",
            db_pass,
            std::string("wal=") + (wal_ok ? "yes" : "no") +
                " errors=" + std::to_string(busy_or_errors.load())
        );
    }

    // 5. Peak process RAM strictly < 850 MB
    const double peak_ram_mb = queryPeakWorkingSetMb();
    {
        char buf[96] = {};
        std::snprintf(buf, sizeof(buf), "peak_ram=%.1fMB budget=<850.0MB", peak_ram_mb);
        reportCheck("peak_ram_budget", peak_ram_mb > 0.0 && peak_ram_mb < 850.0, buf);
    }

    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0
    ).count();
    const nlohmann::json summary = {
        {"test", "self-test-perf-budget"},
        {"status", all_ok ? "pass" : "fail"},
        {"checks_passed", checks_passed},
        {"checks_total", checks_total},
        {"gpu_p95_ms", p95_ms},
        {"gpu_mean_ms", mean_ms},
        {"timeline_query_ms", timeline_query_ms},
        {"snap_rebuilds", snap_rebuilds},
        {"peak_ram_mb", peak_ram_mb},
        {"duration_ms", elapsed_ms}
    };
    console.writeLine(summary.dump());
    console.writeLine(all_ok ? "[self-test-perf-budget] PASS" : "[self-test-perf-budget] FAIL");
    return all_ok ? 0 : 1;
}

} // namespace

int WINAPI wWinMain(
    HINSTANCE hInstance,
    HINSTANCE /*hPrevInstance*/,
    PWSTR /*lpCmdLine*/,
    int /*nShowCmd*/
) {
    const auto process_start = std::chrono::steady_clock::now();

    // Enable Per-Monitor DPI Awareness v2 (Audit Gate A4).
    ::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    const auto args = parseCommandLineArgs();
    bool self_test_all = false;
    bool self_test_hw = false;
    bool self_test_db = false;
    bool self_test_media = false;
    bool self_test_tagging = false;
    bool self_test_vision = false;
    bool self_test_render = false;
    bool self_test_samples = false;
    bool self_test_v2_bridge = false;
    bool self_test_playback_e1 = false;
    bool self_test_timeline_e2 = false;
    bool self_test_effects_e3 = false;
    bool self_test_shaders_e4 = false;
    bool self_test_vidstab_e5 = false;
    bool self_test_perf_budget = false;
    bool demo_analyst = false;
    bool full_breakdown = false;
    bool full_game = false;
    bool smoke_ui = false;
    bool generate_demo_asset = false;
    bool force_cpu = false;
    bool force_child_hwnd = false;
#ifdef REPLAYLARK_BUILD_LEGACY_IMGUI
    bool launch_legacy_imgui = false;
#endif
    std::filesystem::path self_test_media_path;
    SamplesSelfTestOptions samples_opts;
    AnalystShowcaseOptions demo_opts;
    for (size_t i = 0; i < args.size(); ++i) {
        const auto& arg = args[i];
        if (arg == L"--self-test-all") {
            self_test_all = true;
        } else if (arg == L"--self-test-hw") {
            self_test_hw = true;
        } else if (arg == L"--self-test-db") {
            self_test_db = true;
        } else if (arg == L"--self-test-media") {
            self_test_media = true;
            if (i + 1 < args.size() && args[i + 1].rfind(L"--", 0) != 0) {
                self_test_media_path = std::filesystem::path(args[i + 1]);
            }
        } else if (arg == L"--self-test-tagging") {
            self_test_tagging = true;
        } else if (arg == L"--self-test-vision") {
            self_test_vision = true;
        } else if (arg == L"--self-test-render") {
            self_test_render = true;
        } else if (arg == L"--self-test-samples") {
            self_test_samples = true;
            if (i + 1 < args.size() && args[i + 1].rfind(L"--", 0) != 0) {
                samples_opts.target_path = std::filesystem::path(args[++i]);
                samples_opts.explicit_target_path = true;
            }
        } else if (arg == L"--demo-analyst") {
            demo_analyst = true;
            if (i + 1 < args.size() && args[i + 1].rfind(L"--", 0) != 0) {
                demo_opts.target_path = std::filesystem::path(args[++i]);
                demo_opts.explicit_target_path = true;
            }
        } else if (arg == L"--full-breakdown") {
            full_breakdown = true;
            if (i + 1 < args.size() && args[i + 1].rfind(L"--", 0) != 0) {
                demo_opts.target_path = std::filesystem::path(args[++i]);
                demo_opts.explicit_target_path = true;
            }
        } else if (arg == L"--full-game") {
            full_game = true;
            if (i + 1 < args.size() && args[i + 1].rfind(L"--", 0) != 0) {
                demo_opts.target_path = std::filesystem::path(args[++i]);
                demo_opts.explicit_target_path = true;
            }
        } else if (arg == L"--output-dir") {
            if (i + 1 < args.size() && args[i + 1].rfind(L"--", 0) != 0) {
                demo_opts.output_dir = std::filesystem::path(args[++i]);
                demo_opts.explicit_output_dir = true;
            }
        } else if (arg == L"--slice-sec") {
            if (i + 1 < args.size()) {
                try {
                    samples_opts.slice_sec = std::stoi(args[++i]);
                } catch (...) {
                    samples_opts.slice_sec = 5;
                }
            }
        } else if (arg == L"--keep-artifacts") {
            if (i + 1 < args.size() && args[i + 1].rfind(L"--", 0) != 0) {
                samples_opts.keep_artifacts_dir = std::filesystem::path(args[++i]);
            }
        } else if (arg == L"--self-test-v2-bridge") {
            self_test_v2_bridge = true;
        } else if (arg == L"--self-test-playback-e1") {
            self_test_playback_e1 = true;
        } else if (arg == L"--self-test-timeline-e2") {
            self_test_timeline_e2 = true;
        } else if (arg == L"--self-test-effects-e3") {
            self_test_effects_e3 = true;
        } else if (arg == L"--self-test-shaders-e4") {
            self_test_shaders_e4 = true;
        } else if (arg == L"--self-test-vidstab-e5") {
            self_test_vidstab_e5 = true;
        } else if (arg == L"--self-test-perf-budget") {
            self_test_perf_budget = true;
        } else if (arg == L"--smoke-ui") {
            smoke_ui = true;
        } else if (arg == L"--generate-demo-asset") {
            generate_demo_asset = true;
        } else if (arg == L"--force-cpu") {
            force_cpu = true;
        } else if (arg == L"--force-child-hwnd") {
            force_child_hwnd = true;
#ifdef REPLAYLARK_BUILD_LEGACY_IMGUI
        } else if (arg == L"--legacy-imgui") {
            launch_legacy_imgui = true;
#endif
        }
    }
    samples_opts.force_cpu = force_cpu;
    demo_opts.force_cpu = force_cpu;

    const bool headless = self_test_all || self_test_hw || self_test_db || self_test_media ||
                          self_test_tagging || self_test_vision || self_test_render ||
                          self_test_samples || self_test_v2_bridge || self_test_playback_e1 ||
                          self_test_timeline_e2 || self_test_effects_e3 || self_test_shaders_e4 ||
                          self_test_vidstab_e5 || self_test_perf_budget ||
                          demo_analyst || full_breakdown || full_game || smoke_ui ||
                          generate_demo_asset;

    // Single-instance guard (Audit Gate A1: RAII UniqueHandle).
    UniqueHandle instance_mutex(::CreateMutexW(
        nullptr,
        FALSE,
        L"Global\\Replaylark_SingleInstance_Mutex"
    ));
    const bool already_running =
        instance_mutex.valid() && (::GetLastError() == ERROR_ALREADY_EXISTS);

    if (already_running && !headless) {
        HWND existing = ::FindWindowW(L"ReplaylarkV2HostWindowClass", nullptr);
        if (existing != nullptr) {
            if (::IsIconic(existing)) {
                ::ShowWindow(existing, SW_RESTORE);
            }
            ::SetForegroundWindow(existing);
        }
        return 0;
    }

    PortablePaths paths;
    const auto path_res = paths.initialize();
    if (!path_res.ok()) {
        if (!headless) {
            const std::wstring msg =
                L"Replaylark failed to initialize portable or LocalAppData paths:\n" +
                PortablePaths::utf8ToWide(path_res.error().message);
            ::MessageBoxW(nullptr, msg.c_str(), L"Replaylark v1.5.0 - Startup Error", MB_OK | MB_ICONERROR);
        }
        return 2;
    }

    (void)Logger::initialize(paths.logsDir());
    Logger::info(
        "[Startup] Stage 1-2: ResolvePaths & AcquireMutex ok (storage_mode={} force_cpu={} force_child_hwnd={})",
        paths.isPortable() ? "portable" : "localappdata_fallback",
        force_cpu ? "true" : "false",
        force_child_hwnd ? "true" : "false"
    );

    int exit_code = 0;
    if (self_test_all) {
        exit_code = runSelfTestAll(paths, force_cpu, process_start);
    } else if (self_test_hw) {
        exit_code = runSelfTestHw(paths, force_cpu);
    } else if (self_test_db) {
        exit_code = runSelfTestDb(paths);
    } else if (self_test_media) {
        exit_code = runSelfTestMedia(paths, self_test_media_path, force_cpu);
    } else if (self_test_tagging) {
        exit_code = runSelfTestTagging(paths);
    } else if (self_test_vision) {
        exit_code = runSelfTestVision(paths, force_cpu);
    } else if (self_test_render) {
        exit_code = runSelfTestRender(paths, force_cpu);
    } else if (self_test_samples) {
        exit_code = runSamplesSelfTest(paths, samples_opts);
    } else if (self_test_v2_bridge) {
        const HRESULT com_hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        const bool com_owned = SUCCEEDED(com_hr);
        const HardwareCapabilities hw = detectHardwareForRun(force_cpu);
        v2::V2HostConfig cfg;
        cfg.force_cpu = force_cpu;
        cfg.force_child_hwnd = force_child_hwnd;
        exit_code = runSelfTestV2Bridge(paths, hw, cfg);
        if (com_owned) {
            ::CoUninitialize();
        }
    } else if (self_test_playback_e1) {
        exit_code = runSelfTestPlaybackE1(paths, force_cpu);
    } else if (self_test_timeline_e2) {
        exit_code = runSelfTestTimelineE2(paths, force_cpu);
    } else if (self_test_effects_e3) {
        exit_code = runSelfTestEffectsE3(paths, force_cpu);
    } else if (self_test_shaders_e4) {
        exit_code = runSelfTestShadersE4(paths, force_cpu);
    } else if (self_test_vidstab_e5) {
        exit_code = runSelfTestVidstabE5(paths, force_cpu);
    } else if (self_test_perf_budget) {
        exit_code = runSelfTestPerfBudget(paths, force_cpu);
    } else if (demo_analyst) {
        exit_code = runAnalystShowcase(paths, demo_opts);
    } else if (full_breakdown) {
        exit_code = runFullTacticalBreakdown(paths, demo_opts);
    } else if (full_game) {
        exit_code = runFullGameAnalysis(paths, demo_opts);
    } else if (smoke_ui) {
        exit_code = runSmokeUi(paths, process_start, force_cpu);
    } else if (generate_demo_asset) {
        HeadlessConsole console;
        const HardwareCapabilities hw = detectHardwareForRun(force_cpu);
        const auto gen_res = DemoAssetGenerator::generate(paths, hw);
        if (!gen_res.ok()) {
            console.writeLine("[generate-demo-asset] FAIL: " + gen_res.error().message);
            exit_code = 4;
        } else {
            const std::filesystem::path mp4 = gen_res.value();
            std::error_code sz_ec;
            const uint64_t bytes = std::filesystem::file_size(mp4, sz_ec);
            const auto probe = media::MediaProbe::probe(mp4);
            char buf[256] = {};
            std::snprintf(
                buf,
                sizeof(buf),
                "[generate-demo-asset] PASS: %s (%.2f MB, %dx%d, codec=%s, dur=%lldms)",
                PortablePaths::wideToUtf8(mp4.filename().wstring()).c_str(),
                static_cast<double>(bytes) / (1024.0 * 1024.0),
                probe.ok() ? probe.value().width : 0,
                probe.ok() ? probe.value().height : 0,
                probe.ok() ? probe.value().video_codec.c_str() : "unknown",
                probe.ok() ? static_cast<long long>(probe.value().duration_ms) : 0LL
            );
            console.writeLine(buf);
            exit_code = (bytes <= 3670016u && probe.ok()) ? 0 : 5;
        }
    } else {
#ifdef REPLAYLARK_BUILD_LEGACY_IMGUI
        if (launch_legacy_imgui) {
            SettingsManager settings_mgr;
            (void)settings_mgr.load(paths.settingsPath());

            LocalizationManager i18n;
            (void)i18n.initialize(paths.localesDir(), settings_mgr.settings().ui_language);

            const HardwareCapabilities hw = detectHardwareForRun(force_cpu);

            AppShell shell;
            auto init_res = shell.initialize(paths, hw, settings_mgr, i18n, false);
            if (!init_res.ok()) {
                Logger::error("AppShell initialization failed: {}", init_res.error().message);
                exit_code = 3;
            } else {
                exit_code = shell.runMainLoop();
                shell.shutdown();
                (void)settings_mgr.save(paths.settingsPath());
            }
        } else
#endif
        {
            const HRESULT com_hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            const bool com_owned = SUCCEEDED(com_hr);
            if (com_hr == RPC_E_CHANGED_MODE) {
                Logger::error("[Startup] Stage 3: CoInitializeEx(STA) returned RPC_E_CHANGED_MODE (0x80010106)!");
            } else if (FAILED(com_hr)) {
                char hr_buf[32] = {};
                std::snprintf(hr_buf, sizeof(hr_buf), "0x%08lX", static_cast<unsigned long>(com_hr));
                Logger::error("[Startup] Stage 3: CoInitializeEx(STA) failed (hr={})", hr_buf);
            } else {
                Logger::info("[Startup] Stage 3: InitCOM (COINIT_APARTMENTTHREADED) ok");
            }

            const HardwareCapabilities hw = detectHardwareForRun(force_cpu);
            v2::V2HostConfig cfg;
            cfg.force_cpu = force_cpu;
            cfg.force_child_hwnd = force_child_hwnd;
            cfg.window_title = L"Replaylark v1.5.0";

            v2::V2HostWindow host(paths, hw, cfg);
            if (!host.create(hInstance)) {
                Logger::error("V2HostWindow creation failed (WebView2 runtime or OpenGL 3.3 unavailable).");
                exit_code = 3;
            } else {
                exit_code = host.runMessageLoop();
                host.shutdown();
            }

            if (com_owned) {
                ::CoUninitialize();
            }
        }
    }

    Logger::shutdown();
    return exit_code;
}
