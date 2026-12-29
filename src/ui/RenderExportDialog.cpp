#include "ui/RenderExportDialog.hpp"
#include "core/PortablePaths.hpp"

#include <imgui.h>
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace replaylark {

namespace {

void copyToBuf(char* dst, size_t dst_size, const std::string& src) noexcept {
    if (dst == nullptr || dst_size == 0) {
        return;
    }
    const size_t n = std::min(dst_size - 1, src.size());
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

std::string formatEtaSec(int64_t ms) {
    const int64_t secs = std::max<int64_t>(0, (ms + 500) / 1000);
    const int64_t m = secs / 60;
    const int64_t s = secs % 60;
    char buf[32] = {};
    std::snprintf(buf, sizeof(buf), "%lld:%02lld", static_cast<long long>(m), static_cast<long long>(s));
    return std::string(buf);
}

} // namespace

std::string RenderExportDialog::detectHardwareEncoderBadge(const HardwareCapabilities& hw) {
    if (hw.selected_gpu.is_software || hw.tier == HardwareTier::Tier0_LegacyCpu) {
        return "OpenH264 CPU";
    }
    switch (hw.selected_gpu.vendor) {
        case GpuVendor::Nvidia: return "NVENC";
        case GpuVendor::Amd: return "AMF";
        case GpuVendor::Intel: return "QSV";
        default: return "OpenH264 CPU";
    }
}

std::filesystem::path RenderExportDialog::showSaveFileDialog(
    const wchar_t* filter,
    const wchar_t* default_ext,
    const std::filesystem::path& initial_path
) {
    wchar_t file_buf[4096] = {};
    const std::wstring init_w = initial_path.wstring();
    const size_t n = std::min(init_w.size(), std::size(file_buf) - 1);
    std::wmemcpy(file_buf, init_w.data(), n);
    file_buf[n] = L'\0';

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(file_buf));
    ofn.lpstrDefExt = default_ext;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (::GetSaveFileNameW(&ofn) != FALSE) {
        return std::filesystem::path(file_buf);
    }
    return {};
}

void RenderExportDialog::revealInExplorer(const std::filesystem::path& file_or_dir) {
    if (file_or_dir.empty()) {
        return;
    }
    std::error_code ec;
    if (std::filesystem::is_regular_file(file_or_dir, ec)) {
        const std::wstring args = L"/select,\"" + file_or_dir.wstring() + L"\"";
        ::ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    } else {
        ::ShellExecuteW(nullptr, L"open", file_or_dir.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

void RenderExportDialog::openForMontage(const std::filesystem::path& default_dir) {
    scope_idx_ = 0;
    selected_clip_ids_.clear();
    const auto base = default_dir.empty() ? std::filesystem::current_path() : default_dir;
    copyToBuf(output_path_buf_, sizeof(output_path_buf_), PortablePaths::wideToUtf8((base / L"montage.mp4").wstring()));
    is_open_ = true;
    open_popup_req_ = true;
    disk_check_dirty_ = true;
}

void RenderExportDialog::openForSingleClip(
    const std::string& strip_id,
    const std::filesystem::path& default_dir
) {
    scope_idx_ = 1;
    selected_clip_ids_.clear();
    if (!strip_id.empty()) {
        selected_clip_ids_.push_back(strip_id);
    }
    const auto base = default_dir.empty() ? std::filesystem::current_path() : default_dir;
    copyToBuf(output_path_buf_, sizeof(output_path_buf_), PortablePaths::wideToUtf8((base / L"clips").wstring()));
    is_open_ = true;
    open_popup_req_ = true;
    disk_check_dirty_ = true;
}

void RenderExportDialog::openForStillFrame(
    TimecodeMs time_ms,
    const std::filesystem::path& default_dir
) {
    scope_idx_ = 2;
    still_time_ms_ = time_ms;
    selected_clip_ids_.clear();
    const auto base = default_dir.empty() ? std::filesystem::current_path() : default_dir;
    copyToBuf(output_path_buf_, sizeof(output_path_buf_), PortablePaths::wideToUtf8((base / L"frame.png").wstring()));
    is_open_ = true;
    open_popup_req_ = true;
    disk_check_dirty_ = true;
}

void RenderExportDialog::render(
    const timeline::SequenceModel& sequence,
    const render::OffscreenRenderContext& render_ctx,
    TimecodeMs current_playhead_ms,
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    const HardwareCapabilities& hw,
    const PortablePaths& paths
) {
    const std::string popup_id = i18n.tr("export.title") + "##render_export_modal";
    if (open_popup_req_) {
        ImGui::OpenPopup(popup_id.c_str());
        open_popup_req_ = false;
    }
    if (!is_open_) {
        return;
    }

    const ThemePalette& pal = theme.palette();
    const render::ExportProgress prog = job_queue_.latestProgress();
    const bool busy = job_queue_.isBusy();

    ImGui::SetNextWindowSize(ImVec2(540.0f, 520.0f), ImGuiCond_Appearing);
    bool open_flag = is_open_;
    if (ImGui::BeginPopupModal(popup_id.c_str(), &open_flag, ImGuiWindowFlags_NoResize)) {
        // 1. Export Scope
        if (theme.fontBold() != nullptr) ImGui::PushFont(theme.fontBold());
        ImGui::TextUnformatted(i18n.tr("export.scope").c_str());
        if (theme.fontBold() != nullptr) ImGui::PopFont();

        ImGui::BeginDisabled(busy);
        if (ImGui::RadioButton((i18n.tr("export.scope_montage") + "##exp_s0").c_str(), scope_idx_ == 0)) {
            scope_idx_ = 0;
            disk_check_dirty_ = true;
        }
        if (ImGui::RadioButton((i18n.tr("export.scope_cut_clips") + "##exp_s1").c_str(), scope_idx_ == 1)) {
            scope_idx_ = 1;
            disk_check_dirty_ = true;
        }
        if (ImGui::RadioButton((i18n.tr("export.scope_still") + "##exp_s2").c_str(), scope_idx_ == 2)) {
            scope_idx_ = 2;
            still_time_ms_ = current_playhead_ms;
            disk_check_dirty_ = true;
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        // 2. Format & Quality + Active Hardware Encoder Badge
        if (theme.fontBold() != nullptr) ImGui::PushFont(theme.fontBold());
        ImGui::TextUnformatted(i18n.tr("export.format_section").c_str());
        if (theme.fontBold() != nullptr) ImGui::PopFont();

        ImGui::SameLine();
        const std::string enc_badge = detectHardwareEncoderBadge(hw);
        ImGui::TextColored(pal.accent, "[%s: %s]", i18n.tr("export.hw_encoder").c_str(), enc_badge.c_str());

        if (scope_idx_ != 2) {
            const char* containers[] = { "MP4 (Recommended)", "MKV", "MOV" };
            ImGui::Combo((i18n.tr("export.container") + "##exp_cont").c_str(), &container_idx_, containers, 3);

            const char* codecs[] = { "H.264 Universal", "H.265 (HEVC)" };
            ImGui::Combo((i18n.tr("export.codec") + "##exp_codec").c_str(), &codec_idx_, codecs, 2);
        }

        const char* resolutions[] = { "Source Native", "1080p (1920x1080)", "720p (1280x720)" };
        ImGui::Combo((i18n.tr("export.resolution") + "##exp_res").c_str(), &resolution_idx_, resolutions, 3);

        if (scope_idx_ != 2) {
            const char* fps_opts[] = { "Source", "30 fps", "60 fps" };
            ImGui::Combo((i18n.tr("export.fps") + "##exp_fps").c_str(), &fps_idx_, fps_opts, 3);

            const std::string q_fast = i18n.tr("export.quality_fast");
            const std::string q_bal = i18n.tr("export.quality_balanced");
            const std::string q_high = i18n.tr("export.quality_high");
            const char* qualities[] = { q_fast.c_str(), q_bal.c_str(), q_high.c_str() };
            ImGui::Combo((i18n.tr("export.quality") + "##exp_qual").c_str(), &quality_idx_, qualities, 3);
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        // 3. Audio & Overlays
        if (theme.fontBold() != nullptr) ImGui::PushFont(theme.fontBold());
        ImGui::TextUnformatted(i18n.tr("export.audio_section").c_str());
        if (theme.fontBold() != nullptr) ImGui::PopFont();

        if (scope_idx_ != 2) {
            ImGui::Checkbox((i18n.tr("export.include_video_audio") + "##exp_vaud").c_str(), &include_video_audio_);
            ImGui::Checkbox((i18n.tr("export.include_music_vo") + "##exp_mvo").c_str(), &include_music_vo_);
        }
        ImGui::Checkbox((i18n.tr("export.burnout_overlay") + "##exp_burn").c_str(), &burnout_overlay_);
        ImGui::Checkbox((i18n.tr("export.play_chime") + "##exp_chime").c_str(), &play_chime_);

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        // 4. Output Destination & Free-Disk Safety Check
        ImGui::TextUnformatted(i18n.tr("export.destination").c_str());
        ImGui::SetNextItemWidth(390.0f);
        if (ImGui::InputText("##exp_out_path", output_path_buf_, sizeof(output_path_buf_))) {
            disk_check_dirty_ = true;
        }
        ImGui::SameLine();
        if (ImGui::Button((i18n.tr("export.browse") + "##exp_browse").c_str())) {
            const std::filesystem::path init_p = PortablePaths::utf8ToWide(output_path_buf_);
            std::filesystem::path picked;
            if (scope_idx_ == 2) {
                picked = showSaveFileDialog(
                    L"PNG Image (*.png)\0*.png\0JPEG Image (*.jpg)\0*.jpg\0",
                    L"png",
                    init_p
                );
            } else {
                const wchar_t* ext = (container_idx_ == 1) ? L"mkv" : (container_idx_ == 2 ? L"mov" : L"mp4");
                picked = showSaveFileDialog(
                    L"MP4 Video (*.mp4)\0*.mp4\0MKV Video (*.mkv)\0*.mkv\0MOV Video (*.mov)\0*.mov\0",
                    ext,
                    init_p
                );
            }
            if (!picked.empty()) {
                copyToBuf(output_path_buf_, sizeof(output_path_buf_), PortablePaths::wideToUtf8(picked.wstring()));
                disk_check_dirty_ = true;
            }
        }
        ImGui::EndDisabled();

        if (disk_check_dirty_) {
            const std::filesystem::path out_p = PortablePaths::utf8ToWide(output_path_buf_);
            const std::filesystem::path probe_dir = out_p.has_parent_path()
                ? out_p.parent_path()
                : paths.dataDir();
            const auto res = PortablePaths::checkFreeDiskBytes(probe_dir, 64ULL * 1024ULL * 1024ULL);
            disk_space_ok_ = res.ok() && res.value();
            disk_check_dirty_ = false;
        }
        ImGui::TextColored(
            disk_space_ok_ ? pal.positive : pal.warning,
            "%s",
            i18n.tr(disk_space_ok_ ? "export.disk_ok" : "export.disk_low").c_str()
        );

        // 5. Live Progress Bar & Actions
        ImGui::Spacing();
        if (busy || prog.status == render::ExportJobStatus::Completed ||
            prog.status == render::ExportJobStatus::Failed ||
            prog.status == render::ExportJobStatus::Cancelled) {
            char overlay_txt[128] = {};
            if (busy) {
                std::snprintf(
                    overlay_txt,
                    sizeof(overlay_txt),
                    "%.0f%%  (%lld/%lld)  ETA %s",
                    prog.progress * 100.0f,
                    static_cast<long long>(prog.current_frame),
                    static_cast<long long>(prog.total_frames),
                    formatEtaSec(prog.eta_ms).c_str()
                );
            } else if (prog.status == render::ExportJobStatus::Completed) {
                std::snprintf(overlay_txt, sizeof(overlay_txt), "%s (100%%)", i18n.tr("export.status_done").c_str());
            } else if (prog.status == render::ExportJobStatus::Cancelled) {
                std::snprintf(overlay_txt, sizeof(overlay_txt), "%s", i18n.tr("export.status_cancelled").c_str());
            } else {
                std::snprintf(overlay_txt, sizeof(overlay_txt), "%s", i18n.tr("export.status_failed").c_str());
            }
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, pal.accent);
            ImGui::ProgressBar(prog.progress, ImVec2(-1.0f, 20.0f), overlay_txt);
            ImGui::PopStyleColor();

            if (prog.status == render::ExportJobStatus::Failed && !prog.error_message.empty()) {
                ImGui::TextColored(pal.negative, "%s", prog.error_message.c_str());
            }
        }

        ImGui::Spacing();
        if (!busy) {
            ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accent_hover);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
            if (ImGui::Button((i18n.tr("export.start_render") + "##exp_start").c_str())) {
                render::ExportJobRequest req;
                req.type = (scope_idx_ == 0) ? render::ExportJobType::FullMontage
                    : (scope_idx_ == 1) ? render::ExportJobType::GenerateCutClips
                    : render::ExportJobType::StaticFrame;
                req.sequence = sequence;
                req.render_ctx = render_ctx;
                req.render_ctx.show_burnout_timecode = burnout_overlay_;
                req.output_path = PortablePaths::utf8ToWide(output_path_buf_);
                req.selected_strip_ids = selected_clip_ids_;
                req.static_frame_time_ms = still_time_ms_;
                req.shaders_dir = paths.assetsDir() / L"shaders";
                req.play_completion_chime = play_chime_;

                auto& ec = req.encoder_config;
                if (resolution_idx_ == 0) {
                    ec.width = std::max(320, sequence.metadata().width);
                    ec.height = std::max(180, sequence.metadata().height);
                } else if (resolution_idx_ == 1) {
                    ec.width = 1920;
                    ec.height = 1080;
                } else {
                    ec.width = 1280;
                    ec.height = 720;
                }
                ec.fps_num = (fps_idx_ == 2) ? 60 : (fps_idx_ == 1 ? 30 : std::max(24, sequence.metadata().fps_num));
                ec.fps_den = 1;
                ec.video_bitrate_bps = (quality_idx_ == 0) ? 4500000
                    : (quality_idx_ == 2) ? 14000000 : 8000000;
                ec.codec_pref = (codec_idx_ == 1)
                    ? render::VideoCodecPreference::H265
                    : render::VideoCodecPreference::H264;
                ec.include_audio = (include_video_audio_ || include_music_vo_);
                ec.hw_caps = hw;

                (void)job_queue_.enqueueJob(std::move(req));
            }
            ImGui::PopStyleColor(3);
        } else {
            if (ImGui::Button((i18n.tr("export.cancel_render") + "##exp_cancel").c_str())) {
                job_queue_.cancelActiveJob();
            }
        }

        if (!busy && prog.status == render::ExportJobStatus::Completed && !prog.output_files.empty()) {
            ImGui::SameLine();
            if (ImGui::Button((i18n.tr("export.open_folder") + "##exp_open_dir").c_str())) {
                revealInExplorer(prog.output_files.front());
            }
        }

        ImGui::SameLine();
        if (ImGui::Button((i18n.tr("common.close") + "##exp_close").c_str())) {
            if (!busy) {
                is_open_ = false;
                ImGui::CloseCurrentPopup();
            }
        }

        ImGui::EndPopup();
    }
    is_open_ = open_flag;
}

} // namespace replaylark
