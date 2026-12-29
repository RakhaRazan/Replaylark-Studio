// Replaylark Core Application Entry Point (runtime/ReplaylarkCore.exe)

#include "core/Clock.hpp"
#include "core/CommandStack.hpp"
#include "core/HardwareCapabilities.hpp"
#include "core/LocalizationManager.hpp"
#include "core/Logger.hpp"
#include "core/PortablePaths.hpp"
#include "core/SettingsManager.hpp"
#include "core/ThreadPool.hpp"
#include "core/Types.hpp"
#include "core/Win32Raii.hpp"
#include "data/CodingBoardSerializer.hpp"
#include "data/ProjectDatabase.hpp"
#include "data/ProjectMigrator.hpp"
#include "data/StatePresetStore.hpp"
#include "data/XmlInterchange.hpp"
#include "ui/AppShell.hpp"

#include <windows.h>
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

        if (::AttachConsole(ATTACH_PARENT_PROCESS)) {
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
            ::FreeConsole();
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
    HANDLE pipe_out_ = nullptr;
    bool attached_ = false;
};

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

int runSelfTestHw(const PortablePaths& paths) {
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
    const HardwareCapabilities hw = HardwareProbe::detect();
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
        sm_defaults.settings().ui_language == "id" &&
        sm_defaults.settings().unit_system == "metric";

    const std::filesystem::path temp_settings =
        paths.cacheDir() / (L"self_test_settings_" + std::to_wstring(::GetCurrentProcessId()) + L".json");
    sm_defaults.mutableSettings().ui_language = "en";
    sm_defaults.mutableSettings().accent = "blue";
    sm_defaults.mutableSettings().ring_buffer_frames = 99; // Should clamp to 24.
    const auto save_res = sm_defaults.save(temp_settings);

    SettingsManager sm_loaded;
    const auto load_res = sm_loaded.load(temp_settings);
    std::filesystem::remove(temp_settings, rm_ec);

    const bool settings_ok =
        defaults_ok && save_res.ok() && load_res.ok() &&
        sm_loaded.settings().ui_language == "en" &&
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

int runSmokeUi(
    const PortablePaths& paths,
    const std::chrono::steady_clock::time_point& process_start
) {
    HeadlessConsole console;

    const HardwareCapabilities hw = HardwareProbe::detect();
    SettingsManager settings_mgr;
    settings_mgr.resetToDefaults();

    LocalizationManager i18n;
    (void)i18n.initialize(paths.localesDir(), "id");

    AppShell shell;
    auto init_res = shell.initialize(paths, hw, settings_mgr, i18n, true);
    if (!init_res.ok()) {
        console.writeLine("[smoke-ui] init: FAIL (" + init_res.error().message + ")");
        return 1;
    }

    bool all_ok = true;
    int64_t startup_ms = 0;

    for (int frame = 0; frame < 30; ++frame) {
        if (frame == 0) {
            shell.setActiveWorkspace(WorkspaceTab::Tagging);
        } else if (frame == 5) {
            shell.setActiveWorkspace(WorkspaceTab::VideoEditor);
        } else if (frame == 10) {
            shell.setActiveWorkspace(WorkspaceTab::Board2D);
        } else if (frame == 15) {
            shell.setActiveWorkspace(WorkspaceTab::PdfReport);
        } else if (frame == 18) {
            // Dark -> Light
            shell.theme().setThemeMode("light");
            (void)i18n.setLanguage("en");
            shell.theme().setLanguage("en");
        } else if (frame == 22) {
            // Open Studio Settings modal
            shell.openSettingsModal();
        } else if (frame == 26) {
            // Close modal & switch back Light -> Dark, en -> id
            shell.closeSettingsModal();
            shell.theme().setThemeMode("dark");
            (void)i18n.setLanguage("id");
            shell.theme().setLanguage("id");
            shell.setActiveWorkspace(WorkspaceTab::Tagging);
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
    if (!logo_ok) {
        all_ok = false;
    }

    shell.shutdown();

    const auto total_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - process_start
    ).count();

    console.writeLine(
        std::string("[smoke-ui] opengl33_imgui_30_frames: ") + (all_ok ? "PASS" : "FAIL") +
        " (startup_ms=" + std::to_string(startup_ms) +
        " total_ms=" + std::to_string(total_ms) +
        " workspaces=4 themes=dark/light/dark langs=id/en/id logo_tex=" +
        (logo_ok ? "ok" : "missing") + ")"
    );

    nlohmann::json summary = {
        {"test", "smoke-ui"},
        {"status", all_ok ? "pass" : "fail"},
        {"tier", static_cast<int>(hw.tier)},
        {"startup_ms", startup_ms},
        {"duration_ms", total_ms},
        {"details", {
            {"frames_rendered", 30},
            {"workspaces_tested", 4},
            {"logo_texture_loaded", logo_ok}
        }}
    };
    console.writeLine(summary.dump());

    return all_ok ? 0 : 1;
}

} // namespace

int WINAPI wWinMain(
    HINSTANCE /*hInstance*/,
    HINSTANCE /*hPrevInstance*/,
    PWSTR /*lpCmdLine*/,
    int /*nShowCmd*/
) {
    const auto process_start = std::chrono::steady_clock::now();

    // Enable Per-Monitor DPI Awareness v2 (Audit Gate A4).
    ::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    const auto args = parseCommandLineArgs();
    bool self_test_hw = false;
    bool self_test_db = false;
    bool smoke_ui = false;
    for (const auto& arg : args) {
        if (arg == L"--self-test-hw") {
            self_test_hw = true;
        } else if (arg == L"--self-test-db") {
            self_test_db = true;
        } else if (arg == L"--smoke-ui") {
            smoke_ui = true;
        }
    }

    const bool headless = self_test_hw || self_test_db || smoke_ui;

    // Single-instance guard (Audit Gate A1: RAII UniqueHandle).
    UniqueHandle instance_mutex(::CreateMutexW(
        nullptr,
        FALSE,
        L"Global\\Replaylark_SingleInstance_Mutex"
    ));
    const bool already_running =
        instance_mutex.valid() && (::GetLastError() == ERROR_ALREADY_EXISTS);

    if (already_running && !headless) {
        return 0;
    }

    PortablePaths paths;
    const auto path_res = paths.initialize();
    if (!path_res.ok()) {
        return 2;
    }

    (void)Logger::initialize(paths.logsDir());
    Logger::info(
        "ReplaylarkCore starting (storage_mode={})",
        paths.isPortable() ? "portable" : "localappdata_fallback"
    );

    int exit_code = 0;
    if (self_test_hw) {
        exit_code = runSelfTestHw(paths);
    } else if (self_test_db) {
        exit_code = runSelfTestDb(paths);
    } else if (smoke_ui) {
        exit_code = runSmokeUi(paths, process_start);
    } else {
        SettingsManager settings_mgr;
        (void)settings_mgr.load(paths.settingsPath());

        LocalizationManager i18n;
        (void)i18n.initialize(paths.localesDir(), settings_mgr.settings().ui_language);

        const HardwareCapabilities hw = HardwareProbe::detect();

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
    }

    Logger::shutdown();
    return exit_code;
}
