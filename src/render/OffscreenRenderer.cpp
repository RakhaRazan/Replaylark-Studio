#include "render/OffscreenRenderer.hpp"
#include "board2d/BoardAnimator.hpp"
#include "core/PortablePaths.hpp"
#include "media/VideoDecoder.hpp"
#include "timeline/TimeRemapper.hpp"
#include "timeline/TitleCardBuilder.hpp"
#include "vision/HomographySolver.hpp"

#include <nlohmann/json.hpp>

#include <ft2build.h>
#include FT_FREETYPE_H

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace replaylark::render {

namespace {

telestration::ColorRgba parseHexColor(const std::string& hex, float alpha = 1.0f) noexcept {
    telestration::ColorRgba c{0.0f, 0.0f, 0.0f, alpha};
    if (hex.size() < 7 || hex[0] != '#') {
        return c;
    }
    auto hexVal = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
        if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
        return 0;
    };
    const int r = (hexVal(hex[1]) << 4) | hexVal(hex[2]);
    const int g = (hexVal(hex[3]) << 4) | hexVal(hex[4]);
    const int b = (hexVal(hex[5]) << 4) | hexVal(hex[6]);
    c.r = static_cast<float>(r) / 255.0f;
    c.g = static_cast<float>(g) / 255.0f;
    c.b = static_cast<float>(b) / 255.0f;
    c.a = std::clamp(alpha, 0.0f, 1.0f);
    return c;
}

void parseHexRgbBytes(const std::string& hex, uint8_t& r, uint8_t& g, uint8_t& b) noexcept {
    const auto c = parseHexColor(hex, 1.0f);
    r = static_cast<uint8_t>(std::clamp(std::lround(c.r * 255.0f), 0L, 255L));
    g = static_cast<uint8_t>(std::clamp(std::lround(c.g * 255.0f), 0L, 255L));
    b = static_cast<uint8_t>(std::clamp(std::lround(c.b * 255.0f), 0L, 255L));
}

void alphaBlendRgba(
    cv::Mat& dst_rgba,
    const cv::Mat& src_rgba,
    int dst_x,
    int dst_y,
    float global_opacity
) {
    if (dst_rgba.empty() || src_rgba.empty() || global_opacity <= 0.0f) {
        return;
    }
    const int x0 = std::max(0, dst_x);
    const int y0 = std::max(0, dst_y);
    const int x1 = std::min(dst_rgba.cols, dst_x + src_rgba.cols);
    const int y1 = std::min(dst_rgba.rows, dst_y + src_rgba.rows);
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    for (int y = y0; y < y1; ++y) {
        const uint8_t* srow = src_rgba.ptr<uint8_t>(y - dst_y);
        uint8_t* drow = dst_rgba.ptr<uint8_t>(y);
        for (int x = x0; x < x1; ++x) {
            const int sx = (x - dst_x) * 4;
            const int dx = x * 4;
            const float sa = (static_cast<float>(srow[sx + 3]) / 255.0f) * global_opacity;
            if (sa <= 0.001f) {
                continue;
            }
            const float da = static_cast<float>(drow[dx + 3]) / 255.0f;
            const float out_a = sa + da * (1.0f - sa);
            if (out_a <= 0.001f) {
                continue;
            }
            for (int c = 0; c < 3; ++c) {
                const float sc = static_cast<float>(srow[sx + c]) / 255.0f;
                const float dc = static_cast<float>(drow[dx + c]) / 255.0f;
                const float oc = (sc * sa + dc * da * (1.0f - sa)) / out_a;
                drow[dx + c] = static_cast<uint8_t>(std::clamp(std::lround(oc * 255.0f), 0L, 255L));
            }
            drow[dx + 3] = static_cast<uint8_t>(std::clamp(std::lround(out_a * 255.0f), 0L, 255L));
        }
    }
}

std::string formatTimecodeMs(TimecodeMs ms) {
    const int64_t clamped = std::max<int64_t>(0, ms);
    const int64_t hours = clamped / 3600000;
    const int64_t mins = (clamped / 60000) % 60;
    const int64_t secs = (clamped / 1000) % 60;
    const int64_t millis = clamped % 1000;
    char buf[32] = {};
    std::snprintf(
        buf,
        sizeof(buf),
        "%02lld:%02lld:%02lld.%03lld",
        static_cast<long long>(hours),
        static_cast<long long>(mins),
        static_cast<long long>(secs),
        static_cast<long long>(millis)
    );
    return std::string(buf);
}

std::string toLowerExt(const std::filesystem::path& p) {
    std::string ext = p.extension().string();
    for (char& ch : ext) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return ext;
}

std::string toLowerAsciiStr(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

void fillRoundedRectRgba(
    cv::Mat& canvas_rgba,
    cv::Rect rect,
    int radius,
    uint8_t r,
    uint8_t g,
    uint8_t b,
    float alpha,
    const uint8_t* accent_rgb = nullptr,
    int accent_bar_w = 0,
    const uint8_t* border_rgb = nullptr,
    float border_alpha = 0.0f
) {
    if (canvas_rgba.empty() || rect.width <= 0 || rect.height <= 0 || alpha <= 0.001f) {
        return;
    }
    const int x0 = std::max(0, rect.x);
    const int y0 = std::max(0, rect.y);
    const int x1 = std::min(canvas_rgba.cols, rect.x + rect.width);
    const int y1 = std::min(canvas_rgba.rows, rect.y + rect.height);
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    const int rw = x1 - x0;
    const int rh = y1 - y0;
    const int rad = std::clamp(radius, 0, std::min(rw, rh) / 2);

    cv::Mat mask(rh, rw, CV_8UC1, cv::Scalar(0));
    if (rad <= 0) {
        mask.setTo(255);
    } else {
        cv::rectangle(mask, cv::Point(rad, 0), cv::Point(rw - rad - 1, rh - 1), cv::Scalar(255), cv::FILLED);
        cv::rectangle(mask, cv::Point(0, rad), cv::Point(rw - 1, rh - rad - 1), cv::Scalar(255), cv::FILLED);
        cv::circle(mask, cv::Point(rad, rad), rad, cv::Scalar(255), cv::FILLED, cv::LINE_AA);
        cv::circle(mask, cv::Point(rw - rad - 1, rad), rad, cv::Scalar(255), cv::FILLED, cv::LINE_AA);
        cv::circle(mask, cv::Point(rad, rh - rad - 1), rad, cv::Scalar(255), cv::FILLED, cv::LINE_AA);
        cv::circle(mask, cv::Point(rw - rad - 1, rh - rad - 1), rad, cv::Scalar(255), cv::FILLED, cv::LINE_AA);
    }

    const float sc_bg[3] = {
        static_cast<float>(r) / 255.0f,
        static_cast<float>(g) / 255.0f,
        static_cast<float>(b) / 255.0f
    };
    const float sc_acc[3] = {
        accent_rgb ? static_cast<float>(accent_rgb[0]) / 255.0f : sc_bg[0],
        accent_rgb ? static_cast<float>(accent_rgb[1]) / 255.0f : sc_bg[1],
        accent_rgb ? static_cast<float>(accent_rgb[2]) / 255.0f : sc_bg[2]
    };

    for (int y = 0; y < rh; ++y) {
        const uint8_t* mrow = mask.ptr<uint8_t>(y);
        uint8_t* drow = canvas_rgba.ptr<uint8_t>(y0 + y);
        for (int x = 0; x < rw; ++x) {
            const float m = static_cast<float>(mrow[x]) / 255.0f;
            if (m <= 0.001f) {
                continue;
            }
            const bool is_accent = (accent_rgb != nullptr && accent_bar_w > 0 && x < accent_bar_w);
            const float sa = m * (is_accent ? 0.96f : alpha);
            const float* sc = is_accent ? sc_acc : sc_bg;
            const int dx = (x0 + x) * 4;
            const float da = static_cast<float>(drow[dx + 3]) / 255.0f;
            const float out_a = sa + da * (1.0f - sa);
            if (out_a <= 0.001f) {
                continue;
            }
            for (int c = 0; c < 3; ++c) {
                const float dc = static_cast<float>(drow[dx + c]) / 255.0f;
                const float oc = (sc[c] * sa + dc * da * (1.0f - sa)) / out_a;
                drow[dx + c] = static_cast<uint8_t>(std::clamp(std::lround(oc * 255.0f), 0L, 255L));
            }
            drow[dx + 3] = static_cast<uint8_t>(std::clamp(std::lround(out_a * 255.0f), 0L, 255L));
        }
    }

    if (border_rgb != nullptr && border_alpha > 0.01f) {
        std::vector<std::vector<cv::Point>> contours;
        cv::findContours(mask, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_NONE);
        for (auto& pts : contours) {
            for (auto& pt : pts) {
                pt.x += x0;
                pt.y += y0;
            }
        }
        const uint8_t ba = static_cast<uint8_t>(std::clamp(std::lround(border_alpha * 255.0f), 0L, 255L));
        cv::polylines(canvas_rgba, contours, true, cv::Scalar(border_rgb[0], border_rgb[1], border_rgb[2], ba), 1, cv::LINE_AA);
    }
}

} // namespace

struct OffscreenRenderer::FreeTypeImpl {
    FT_Library lib = nullptr;
    FT_Face face = nullptr;

    struct Metrics {
        int width = 0;
        int height = 0;
        int ascent = 0;
    };

    ~FreeTypeImpl() noexcept { shutdown(); }

    void initialize() noexcept {
        if (FT_Init_FreeType(&lib) != 0) {
            lib = nullptr;
            return;
        }
        std::vector<std::filesystem::path> candidates;
#ifdef _WIN32
        wchar_t exe_buf[MAX_PATH] = {};
        if (GetModuleFileNameW(nullptr, exe_buf, MAX_PATH) > 0) {
            const std::filesystem::path exe_dir = std::filesystem::path(exe_buf).parent_path();
            candidates.push_back(exe_dir / L"assets" / L"fonts" / L"Inter-SemiBold.ttf");
            candidates.push_back(exe_dir.parent_path() / L"assets" / L"fonts" / L"Inter-SemiBold.ttf");
            candidates.push_back(exe_dir.parent_path().parent_path() / L"assets" / L"fonts" / L"Inter-SemiBold.ttf");
        }
#endif
        candidates.emplace_back(L"assets/fonts/Inter-SemiBold.ttf");
        candidates.emplace_back(L"../assets/fonts/Inter-SemiBold.ttf");
        candidates.emplace_back(L"../../assets/fonts/Inter-SemiBold.ttf");
        candidates.emplace_back(L"C:\\Windows\\Fonts\\segoeuib.ttf");
        candidates.emplace_back(L"C:\\Windows\\Fonts\\segoeui.ttf");
        candidates.emplace_back(L"C:\\Windows\\Fonts\\arialbd.ttf");
        candidates.emplace_back(L"C:\\Windows\\Fonts\\arial.ttf");

        std::error_code ec;
        for (const auto& font_path : candidates) {
            if (!std::filesystem::exists(font_path, ec) || ec) {
                continue;
            }
            const std::string p_str = font_path.string();
            if (FT_New_Face(lib, p_str.c_str(), 0, &face) == 0) {
                return;
            }
            face = nullptr;
        }
    }

    Metrics measureText(const std::string& text, int pixel_size) const noexcept {
        Metrics m;
        if (face == nullptr || text.empty()) {
            return m;
        }
        const int sz = std::max(10, pixel_size);
        FT_Set_Pixel_Sizes(face, 0, static_cast<FT_UInt>(sz));
        int max_top = 0;
        int max_below = 0;
        for (unsigned char ch : text) {
            if (FT_Load_Char(face, static_cast<FT_ULong>(ch), FT_LOAD_DEFAULT) == 0) {
                const FT_GlyphSlot slot = face->glyph;
                m.width += static_cast<int>(slot->advance.x >> 6);
                const int top = static_cast<int>(slot->metrics.horiBearingY >> 6);
                const int h = static_cast<int>(slot->metrics.height >> 6);
                max_top = std::max(max_top, top);
                max_below = std::max(max_below, std::max(0, h - top));
            }
        }
        m.ascent = max_top > 0 ? max_top : static_cast<int>(std::lround(sz * 0.72));
        m.height = m.ascent + max_below;
        return m;
    }

    void drawTextAt(
        cv::Mat& canvas_rgba,
        const std::string& text,
        int pixel_size,
        int start_x,
        int baseline_y,
        uint8_t fg_r,
        uint8_t fg_g,
        uint8_t fg_b,
        bool drop_shadow,
        uint8_t sh_r,
        uint8_t sh_g,
        uint8_t sh_b,
        float alpha_mul = 1.0f
    ) const {
        if (face == nullptr || canvas_rgba.empty() || text.empty()) {
            return;
        }
        const int sz = std::max(10, pixel_size);
        FT_Set_Pixel_Sizes(face, 0, static_cast<FT_UInt>(sz));

        auto drawPass = [&](int offset_x, int offset_y, uint8_t r, uint8_t g, uint8_t b, float a_mul) {
            int pen_x = start_x + offset_x;
            for (unsigned char ch : text) {
                if (FT_Load_Char(face, static_cast<FT_ULong>(ch), FT_LOAD_RENDER) != 0) {
                    continue;
                }
                const FT_GlyphSlot slot = face->glyph;
                const FT_Bitmap& bmp = slot->bitmap;
                const int gx = pen_x + slot->bitmap_left;
                const int gy = baseline_y + offset_y - slot->bitmap_top;

                for (unsigned int row = 0; row < bmp.rows; ++row) {
                    const int py = gy + static_cast<int>(row);
                    if (py < 0 || py >= canvas_rgba.rows) {
                        continue;
                    }
                    uint8_t* drow = canvas_rgba.ptr<uint8_t>(py);
                    const uint8_t* srow = bmp.buffer + static_cast<size_t>(row) * static_cast<size_t>(bmp.pitch);
                    for (unsigned int col = 0; col < bmp.width; ++col) {
                        const int px = gx + static_cast<int>(col);
                        if (px < 0 || px >= canvas_rgba.cols) {
                            continue;
                        }
                        const float sa = (static_cast<float>(srow[col]) / 255.0f) * a_mul;
                        if (sa <= 0.001f) {
                            continue;
                        }
                        const int dx = px * 4;
                        const float da = static_cast<float>(drow[dx + 3]) / 255.0f;
                        const float out_a = sa + da * (1.0f - sa);
                        if (out_a <= 0.001f) {
                            continue;
                        }
                        const float sc[3] = {
                            static_cast<float>(r) / 255.0f,
                            static_cast<float>(g) / 255.0f,
                            static_cast<float>(b) / 255.0f
                        };
                        for (int c = 0; c < 3; ++c) {
                            const float dc = static_cast<float>(drow[dx + c]) / 255.0f;
                            const float oc = (sc[c] * sa + dc * da * (1.0f - sa)) / out_a;
                            drow[dx + c] = static_cast<uint8_t>(std::clamp(std::lround(oc * 255.0f), 0L, 255L));
                        }
                        drow[dx + 3] = static_cast<uint8_t>(std::clamp(std::lround(out_a * 255.0f), 0L, 255L));
                    }
                }
                pen_x += static_cast<int>(slot->advance.x >> 6);
            }
        };

        if (drop_shadow) {
            const int sh_off = std::max(1, sz / 18);
            drawPass(sh_off, sh_off, sh_r, sh_g, sh_b, 0.72f * alpha_mul);
        }
        drawPass(0, 0, fg_r, fg_g, fg_b, alpha_mul);
    }

    void shutdown() noexcept {
        if (face != nullptr) {
            FT_Done_Face(face);
            face = nullptr;
        }
        if (lib != nullptr) {
            FT_Done_FreeType(lib);
            lib = nullptr;
        }
    }
};

OffscreenRenderer::OffscreenRenderer()
    : ft_(std::make_unique<FreeTypeImpl>()) {}

OffscreenRenderer::~OffscreenRenderer() noexcept {
    shutdown();
}

Result<void> OffscreenRenderer::initialize(
    ShaderLibrary& shaders,
    int target_width,
    int target_height
) {
    if (target_width <= 0 || target_height <= 0) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "OffscreenRenderer target dimensions must be positive"
        );
    }

    shutdown();

    const auto comp_res = compositor_.initialize(shaders);
    if (!comp_res) {
        return comp_res;
    }

    target_width_ = target_width;
    target_height_ = target_height;

    if (!ensurePboResources(target_width_, target_height_)) {
        shutdown();
        return Result<void>::failure(
            ErrorCode::HardwareError,
            "Failed to allocate OpenGL PBO readback resources"
        );
    }

    ft_->initialize();

    // Pre-allocate 1x1 black fallback video texture for title-card-only frames.
    const uint8_t black_px[4] = {0, 0, 0, 255};
    uploadRgbaTexture(blank_video_tex_, black_px, 1, 1);

    initialized_ = true;
    return Result<void>::success();
}

void OffscreenRenderer::shutdown() noexcept {
    decoders_.clear();
    logo_cache_.clear();
    blank_video_tex_.reset();
    synthetic_video_tex_.reset();
    transition_video_tex_.reset();
    overlay_tex_.reset();
    burnout_tex_.reset();
    lower_third_tex_.reset();
    cached_lower_third_hash_ = 0;
    watermark_tex_.reset();
    cached_watermark_path_.clear();
    cached_watermark_w_ = 0;
    cached_watermark_h_ = 0;
    releasePboResources();
    compositor_.shutdown();
    if (ft_) {
        ft_->shutdown();
    }
    initialized_ = false;
    target_width_ = 0;
    target_height_ = 0;
}

bool OffscreenRenderer::ensurePboResources(int width, int height) {
    const size_t required_bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    if (pbo_ids_[0] != 0 && pbo_byte_size_ == required_bytes && readback_fbo_ != 0) {
        return true;
    }

    releasePboResources();

    glGenFramebuffers(1, &readback_fbo_);
    glGenBuffers(2, pbo_ids_);
    if (readback_fbo_ == 0 || pbo_ids_[0] == 0 || pbo_ids_[1] == 0) {
        releasePboResources();
        return false;
    }

    for (int i = 0; i < 2; ++i) {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo_ids_[i]);
        glBufferData(
            GL_PIXEL_PACK_BUFFER,
            static_cast<GLsizeiptr>(required_bytes),
            nullptr,
            GL_STREAM_READ
        );
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);

    pbo_byte_size_ = required_bytes;
    pbo_index_ = 0;
    flip_scratch_.resize(required_bytes);
    return glGetError() == GL_NO_ERROR;
}

void OffscreenRenderer::releasePboResources() noexcept {
    if (pbo_ids_[0] != 0 || pbo_ids_[1] != 0) {
        glDeleteBuffers(2, pbo_ids_);
        pbo_ids_[0] = 0;
        pbo_ids_[1] = 0;
    }
    if (readback_fbo_ != 0) {
        glDeleteFramebuffers(1, &readback_fbo_);
        readback_fbo_ = 0;
    }
    pbo_byte_size_ = 0;
    pbo_index_ = 0;
}

void OffscreenRenderer::uploadRgbaTexture(GlTexture& tex, const uint8_t* rgba, int w, int h) {
    if (!tex.valid() || tex.width() != w || tex.height() != h) {
        GLuint id = 0;
        glGenTextures(1, &id);
        tex.assign(id, w, h);
        glBindTexture(GL_TEXTURE_2D, tex.id());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    } else {
        glBindTexture(GL_TEXTURE_2D, tex.id());
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
}

media::VideoDecoder* OffscreenRenderer::getOrOpenDecoder(
    const std::string& media_id,
    const std::filesystem::path& path,
    const HardwareCapabilities& hw_caps
) {
    const auto it = decoders_.find(media_id);
    if (it != decoders_.end()) {
        return it->second.get();
    }

    auto dec = std::make_unique<media::VideoDecoder>();
    const auto res = dec->open(path, hw_caps, "auto", 16, std::nullopt);
    if (!res) {
        return nullptr;
    }

    media::VideoDecoder* ptr = dec.get();
    decoders_.emplace(media_id, std::move(dec));
    return ptr;
}

const cv::Mat* OffscreenRenderer::getOrLoadLogoRgba(const std::filesystem::path& path) {
    const std::string key = PortablePaths::wideToUtf8(path.wstring());
    const auto it = logo_cache_.find(key);
    if (it != logo_cache_.end()) {
        return &it->second;
    }

    cv::Mat rgba;
    const auto res = timeline::TitleCardBuilder::validateAndLoadLogoImage(path, &rgba);
    if (!res || rgba.empty()) {
        return nullptr;
    }

    auto [inserted_it, _] = logo_cache_.emplace(key, std::move(rgba));
    return &inserted_it->second;
}

bool OffscreenRenderer::decodeStripFrameToRgba(
    const timeline::TimelineStrip& strip,
    TimecodeMs timeline_ms,
    const OffscreenRenderContext& ctx,
    cv::Mat& out_rgba
) {
    const TimecodeMs clamped_ms = std::clamp(
        timeline_ms,
        strip.timeline_start_ms,
        std::max(strip.timeline_start_ms, strip.timelineEndMs() - 1)
    );
    const timeline::RemapSample remap = timeline::TimeRemapper::mapTimelineToSource(strip, clamped_ms);

    if (strip.type == timeline::StripType::Board2d) {
        std::string doc_id = strip.board2d_id;
        if (doc_id.empty() && !strip.payload_json.empty()) {
            const auto pj = nlohmann::json::parse(strip.payload_json, nullptr, false);
            if (pj.is_object() && pj.contains("board2d_doc_id") && pj["board2d_doc_id"].is_string()) {
                doc_id = pj["board2d_doc_id"].get<std::string>();
            }
        }
        const auto doc_it = ctx.board2d_docs_by_id.find(doc_id);
        if (doc_it != ctx.board2d_docs_by_id.end() && doc_it->second != nullptr) {
            const TimecodeMs local_ms = std::max<TimecodeMs>(0, clamped_ms - strip.timeline_start_ms);
            const board2d::BoardFrameState bstate = board2d::BoardAnimator::evaluateAt(*doc_it->second, local_ms);
            std::vector<uint8_t> board_rgba;
            if (board2d::BoardAnimator::renderFrameToRgba(
                    bstate, target_width_, target_height_, board_rgba, true).ok() &&
                board_rgba.size() == static_cast<size_t>(target_width_) * static_cast<size_t>(target_height_) * 4u) {
                out_rgba = cv::Mat(target_height_, target_width_, CV_8UC4);
                std::memcpy(out_rgba.data, board_rgba.data(), board_rgba.size());
                return true;
            }
        }
    } else if (!strip.media_id.empty()) {
        const auto path_it = ctx.media_paths.find(strip.media_id);
        if (path_it != ctx.media_paths.end() && std::filesystem::exists(path_it->second)) {
            if (auto* dec = getOrOpenDecoder(strip.media_id, path_it->second, ctx.hw_caps)) {
                const auto frame_res = dec->seekToTimeMs(remap.source_ms);
                if (frame_res && frame_res.value()) {
                    const auto& f = *frame_res.value();
                    if (!f.plane_y.empty() && f.width > 0 && f.height > 0) {
                        cv::Mat bgr;
                        if (f.pixel_format == media::VideoPixelFormat::NV12 && !f.plane_u.empty()) {
                            cv::Mat y_mat(f.height, f.width, CV_8UC1, const_cast<uint8_t*>(f.plane_y.data()), static_cast<size_t>(f.stride_y));
                            cv::Mat uv_mat(f.height / 2, f.width / 2, CV_8UC2, const_cast<uint8_t*>(f.plane_u.data()), static_cast<size_t>(f.stride_u));
                            cv::cvtColorTwoPlane(y_mat, uv_mat, bgr, cv::COLOR_YUV2BGR_NV12);
                        } else if (!f.plane_u.empty() && !f.plane_v.empty()) {
                            cv::Mat i420(f.height + f.height / 2, f.width, CV_8UC1);
                            for (int r = 0; r < f.height; ++r) {
                                std::memcpy(i420.ptr<uint8_t>(r), f.plane_y.data() + static_cast<size_t>(r) * static_cast<size_t>(f.stride_y), static_cast<size_t>(f.width));
                            }
                            const int cw = f.width / 2;
                            const int ch = f.height / 2;
                            uint8_t* u_dst = i420.ptr<uint8_t>(f.height);
                            for (int r = 0; r < ch; ++r) {
                                std::memcpy(u_dst + static_cast<size_t>(r) * static_cast<size_t>(cw), f.plane_u.data() + static_cast<size_t>(r) * static_cast<size_t>(f.stride_u), static_cast<size_t>(cw));
                            }
                            uint8_t* v_dst = u_dst + static_cast<size_t>(cw) * static_cast<size_t>(ch);
                            for (int r = 0; r < ch; ++r) {
                                std::memcpy(v_dst + static_cast<size_t>(r) * static_cast<size_t>(cw), f.plane_v.data() + static_cast<size_t>(r) * static_cast<size_t>(f.stride_v), static_cast<size_t>(cw));
                            }
                            cv::cvtColor(i420, bgr, cv::COLOR_YUV2BGR_I420);
                        }
                        if (!bgr.empty()) {
                            cv::Mat rgba;
                            cv::cvtColor(bgr, rgba, cv::COLOR_BGR2RGBA);
                            if (rgba.cols != target_width_ || rgba.rows != target_height_) {
                                cv::resize(rgba, out_rgba, cv::Size(target_width_, target_height_), 0.0, 0.0, cv::INTER_LINEAR);
                            } else {
                                out_rgba = std::move(rgba);
                            }
                            return true;
                        }
                    }
                }
            }
        }
    }

    if (ctx.synthetic_video_provider) {
        cv::Mat synth;
        if (ctx.synthetic_video_provider(strip, remap.source_ms, target_width_, target_height_, synth) &&
            !synth.empty() && synth.cols == target_width_ && synth.rows == target_height_ && synth.channels() == 4) {
            out_rgba = std::move(synth);
            return true;
        }
    }
    return false;
}

void OffscreenRenderer::ensureLowerThirdTexture(const timeline::LowerThirdSpec& lt) {
    const uint64_t h = lt.contentHash(target_width_, target_height_);
    if (lower_third_tex_.valid() && cached_lower_third_hash_ == h) {
        return; // Zero per-frame CPU text re-rasterization
    }

    const float res_scale = static_cast<float>(target_height_) / 720.0f;
    const int title_px = std::max(16, static_cast<int>(std::lround(26.0f * res_scale)));
    const int sub_px = std::max(12, static_cast<int>(std::lround(17.0f * res_scale)));

    const auto tm_title = (ft_ && ft_->face != nullptr)
        ? ft_->measureText(lt.title, title_px)
        : FreeTypeImpl::Metrics{static_cast<int>(lt.title.size()) * (title_px * 6 / 10), title_px, static_cast<int>(std::lround(title_px * 0.72))};
    const auto tm_sub = (!lt.subtitle.empty() && ft_ && ft_->face != nullptr)
        ? ft_->measureText(lt.subtitle, sub_px)
        : FreeTypeImpl::Metrics{
            lt.subtitle.empty() ? 0 : static_cast<int>(lt.subtitle.size()) * (sub_px * 6 / 10),
            lt.subtitle.empty() ? 0 : sub_px,
            lt.subtitle.empty() ? 0 : static_cast<int>(std::lround(sub_px * 0.72))
        };

    const int accent_w = std::max(5, static_cast<int>(std::lround(6.0f * res_scale)));
    const int pad_x = std::max(14, static_cast<int>(std::lround(18.0f * res_scale)));
    const int pad_y = std::max(10, static_cast<int>(std::lround(12.0f * res_scale)));
    const int line_gap = lt.subtitle.empty() ? 0 : std::max(4, static_cast<int>(std::lround(6.0f * res_scale)));
    const int radius = std::max(6, static_cast<int>(std::lround(8.0f * res_scale)));

    const int content_w = std::max(tm_title.width, tm_sub.width);
    const int card_w = std::clamp(
        accent_w + pad_x * 2 + content_w,
        std::max(180, static_cast<int>(std::lround(220.0f * res_scale))),
        std::max(240, static_cast<int>(std::lround(static_cast<float>(target_width_) * 0.52f)))
    );
    const int card_h = std::max(44, pad_y * 2 + tm_title.height + line_gap + tm_sub.height);

    cv::Mat card_rgba(card_h, card_w, CV_8UC4, cv::Scalar(0, 0, 0, 0));
    uint8_t acc_rgb[3] = {91, 76, 230};
    parseHexRgbBytes(lt.accent_color, acc_rgb[0], acc_rgb[1], acc_rgb[2]);
    const uint8_t border_rgb[3] = {78, 82, 92};

    fillRoundedRectRgba(
        card_rgba,
        cv::Rect(0, 0, card_w, card_h),
        radius,
        15, 16, 20,
        0.88f,
        acc_rgb,
        accent_w,
        border_rgb,
        0.42f
    );

    const int text_x = accent_w + pad_x;
    const int title_baseline = pad_y + tm_title.ascent;
    if (ft_ && ft_->face != nullptr) {
        ft_->drawTextAt(card_rgba, lt.title, title_px, text_x, title_baseline, 255, 255, 255, true, 10, 10, 12, 1.0f);
        if (!lt.subtitle.empty()) {
            const int sub_baseline = pad_y + tm_title.height + line_gap + tm_sub.ascent;
            ft_->drawTextAt(card_rgba, lt.subtitle, sub_px, text_x, sub_baseline, 210, 216, 228, true, 10, 10, 12, 0.95f);
        }
    } else {
        renderTextOntoBuffer(card_rgba, lt.title, 26.0f, "#FFFFFF", true, "#0F1012", Vec2{0.08f, 0.38f}, "left");
        if (!lt.subtitle.empty()) {
            renderTextOntoBuffer(card_rgba, lt.subtitle, 17.0f, "#D2D8E4", true, "#0F1012", Vec2{0.08f, 0.72f}, "left");
        }
    }

    uploadRgbaTexture(lower_third_tex_, card_rgba.data, card_w, card_h);
    cached_lower_third_hash_ = h;
}

bool OffscreenRenderer::ensureWatermarkTexture(
    const timeline::ProjectWatermark& wm,
    const OffscreenRenderContext& ctx
) {
    if (!wm.enabled || wm.image_path.empty()) {
        return false;
    }

    std::filesystem::path wm_path = PortablePaths::utf8ToWide(wm.image_path);
    if (wm_path.is_relative()) {
        if (!ctx.project_dir.empty() && std::filesystem::exists(ctx.project_dir / wm_path)) {
            wm_path = ctx.project_dir / wm_path;
        } else if (!ctx.assets_dir.empty() && std::filesystem::exists(ctx.assets_dir / wm_path)) {
            wm_path = ctx.assets_dir / wm_path;
        }
    }

    const std::string resolved_key = PortablePaths::wideToUtf8(wm_path.wstring());
    if (watermark_tex_.valid() && cached_watermark_path_ == resolved_key) {
        return true;
    }

    const cv::Mat* img = getOrLoadLogoRgba(wm_path);
    if (img == nullptr || img->empty()) {
        return false; // Graceful no-op when watermark file is missing or unreadable
    }

    uploadRgbaTexture(watermark_tex_, img->data, img->cols, img->rows);
    cached_watermark_path_ = resolved_key;
    cached_watermark_w_ = img->cols;
    cached_watermark_h_ = img->rows;
    return true;
}

void OffscreenRenderer::renderTextOntoBuffer(
    cv::Mat& canvas_rgba,
    const std::string& text,
    float font_size_px,
    const std::string& color_hex,
    bool drop_shadow,
    const std::string& shadow_hex,
    Vec2 pos_norm,
    const std::string& horizontal_align
) {
    if (canvas_rgba.empty() || text.empty()) {
        return;
    }

    uint8_t fg_r = 255, fg_g = 255, fg_b = 255;
    uint8_t sh_r = 15, sh_g = 16, sh_b = 18;
    parseHexRgbBytes(color_hex, fg_r, fg_g, fg_b);
    parseHexRgbBytes(shadow_hex, sh_r, sh_g, sh_b);

    const float scale_factor = static_cast<float>(canvas_rgba.rows) / 1080.0f;
    const int pixel_size = std::max(12, static_cast<int>(std::lround(font_size_px * scale_factor)));

    if (!ft_ || ft_->face == nullptr) {
        // Fallback crisp OpenCV vector text if system FreeType font is unavailable.
        const double cv_scale = static_cast<double>(pixel_size) / 28.0;
        const int thickness = std::max(1, pixel_size / 18);
        int baseline = 0;
        const cv::Size sz = cv::getTextSize(text, cv::FONT_HERSHEY_SIMPLEX, cv_scale, thickness, &baseline);
        int x = static_cast<int>(std::lround(pos_norm.x * static_cast<float>(canvas_rgba.cols)));
        if (horizontal_align == "center") {
            x -= sz.width / 2;
        } else if (horizontal_align == "right") {
            x -= sz.width;
        }
        const int y = static_cast<int>(std::lround(pos_norm.y * static_cast<float>(canvas_rgba.rows))) + sz.height / 2;
        if (drop_shadow) {
            cv::putText(canvas_rgba, text, cv::Point(x + 2, y + 2), cv::FONT_HERSHEY_SIMPLEX, cv_scale,
                        cv::Scalar(sh_r, sh_g, sh_b, 220), thickness + 1, cv::LINE_AA);
        }
        cv::putText(canvas_rgba, text, cv::Point(x, y), cv::FONT_HERSHEY_SIMPLEX, cv_scale,
                    cv::Scalar(fg_r, fg_g, fg_b, 255), thickness, cv::LINE_AA);
        return;
    }

    FT_Set_Pixel_Sizes(ft_->face, 0, static_cast<FT_UInt>(pixel_size));

    // Measure total advance width first for alignment.
    int total_width = 0;
    for (unsigned char ch : text) {
        if (FT_Load_Char(ft_->face, static_cast<FT_ULong>(ch), FT_LOAD_DEFAULT) == 0) {
            total_width += static_cast<int>(ft_->face->glyph->advance.x >> 6);
        }
    }

    int start_x = static_cast<int>(std::lround(pos_norm.x * static_cast<float>(canvas_rgba.cols)));
    if (horizontal_align == "center") {
        start_x -= total_width / 2;
    } else if (horizontal_align == "right") {
        start_x -= total_width;
    }
    const int baseline_y = static_cast<int>(std::lround(pos_norm.y * static_cast<float>(canvas_rgba.rows))) +
        pixel_size / 3;

    auto drawPass = [&](int offset_x, int offset_y, uint8_t r, uint8_t g, uint8_t b, float alpha_mul) {
        int pen_x = start_x + offset_x;
        for (unsigned char ch : text) {
            if (FT_Load_Char(ft_->face, static_cast<FT_ULong>(ch), FT_LOAD_RENDER) != 0) {
                continue;
            }
            const FT_GlyphSlot slot = ft_->face->glyph;
            const FT_Bitmap& bmp = slot->bitmap;
            const int gx = pen_x + slot->bitmap_left;
            const int gy = baseline_y + offset_y - slot->bitmap_top;

            for (unsigned int row = 0; row < bmp.rows; ++row) {
                const int py = gy + static_cast<int>(row);
                if (py < 0 || py >= canvas_rgba.rows) {
                    continue;
                }
                uint8_t* drow = canvas_rgba.ptr<uint8_t>(py);
                const uint8_t* srow = bmp.buffer + static_cast<size_t>(row) * static_cast<size_t>(bmp.pitch);
                for (unsigned int col = 0; col < bmp.width; ++col) {
                    const int px = gx + static_cast<int>(col);
                    if (px < 0 || px >= canvas_rgba.cols) {
                        continue;
                    }
                    const float sa = (static_cast<float>(srow[col]) / 255.0f) * alpha_mul;
                    if (sa <= 0.001f) {
                        continue;
                    }
                    const int dx = px * 4;
                    const float da = static_cast<float>(drow[dx + 3]) / 255.0f;
                    const float out_a = sa + da * (1.0f - sa);
                    if (out_a <= 0.001f) {
                        continue;
                    }
                    const float sc[3] = {
                        static_cast<float>(r) / 255.0f,
                        static_cast<float>(g) / 255.0f,
                        static_cast<float>(b) / 255.0f
                    };
                    for (int c = 0; c < 3; ++c) {
                        const float dc = static_cast<float>(drow[dx + c]) / 255.0f;
                        const float oc = (sc[c] * sa + dc * da * (1.0f - sa)) / out_a;
                        drow[dx + c] = static_cast<uint8_t>(std::clamp(std::lround(oc * 255.0f), 0L, 255L));
                    }
                    drow[dx + 3] = static_cast<uint8_t>(std::clamp(std::lround(out_a * 255.0f), 0L, 255L));
                }
            }
            pen_x += static_cast<int>(slot->advance.x >> 6);
        }
    };

    if (drop_shadow) {
        const int sh_off = std::max(2, pixel_size / 20);
        drawPass(sh_off, sh_off, sh_r, sh_g, sh_b, 0.78f);
    }
    drawPass(0, 0, fg_r, fg_g, fg_b, 1.0f);
}

Result<void> OffscreenRenderer::readbackOutputRgba(std::vector<uint8_t>& out_rgba) {
    const GLuint out_tex = compositor_.outputTextureId();
    const int src_w = compositor_.width();
    const int src_h = compositor_.height();
    if (out_tex == 0 || src_w <= 0 || src_h <= 0 || !ensurePboResources(src_w, src_h)) {
        return Result<void>::failure(
            ErrorCode::HardwareError,
            "Offscreen output texture or PBO unavailable"
        );
    }

    glBindFramebuffer(GL_READ_FRAMEBUFFER, readback_fbo_);
    glFramebufferTexture2D(
        GL_READ_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0,
        GL_TEXTURE_2D,
        out_tex,
        0
    );

    const GLuint active_pbo = pbo_ids_[pbo_index_];
    pbo_index_ = (pbo_index_ + 1) % 2;

    glBindBuffer(GL_PIXEL_PACK_BUFFER, active_pbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, src_w, src_h, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    const void* mapped = glMapBuffer(GL_PIXEL_PACK_BUFFER, GL_READ_ONLY);
    if (mapped == nullptr) {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        return Result<void>::failure(
            ErrorCode::HardwareError,
            "glMapBuffer failed on GL_PIXEL_PACK_BUFFER"
        );
    }

    const auto* src = static_cast<const uint8_t*>(mapped);

    if (src_w == target_width_ && src_h == target_height_) {
        out_rgba.resize(pbo_byte_size_);
        // FrameCompositor shaders map UV (0,0) -> NDC (-1,-1) so FBO row 0 is already the top video row.
        std::memcpy(out_rgba.data(), src, pbo_byte_size_);
    } else {
        cv::Mat src_mat(src_h, src_w, CV_8UC4, const_cast<uint8_t*>(src));
        out_rgba.resize(static_cast<size_t>(target_width_) * static_cast<size_t>(target_height_) * 4u);
        cv::Mat dst_mat(target_height_, target_width_, CV_8UC4, out_rgba.data());
        cv::resize(src_mat, dst_mat, cv::Size(target_width_, target_height_), 0.0, 0.0, cv::INTER_LINEAR);
    }

    glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    return Result<void>::success();
}

Result<void> OffscreenRenderer::renderFrameRgba(
    const timeline::SequenceModel& sequence,
    TimecodeMs timeline_ms,
    const OffscreenRenderContext& ctx,
    std::vector<uint8_t>& out_rgba
) {
    if (!initialized_) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "OffscreenRenderer not initialized");
    }

    const auto active_strips = sequence.stripsAtTime(timeline_ms);

    const timeline::TimelineStrip* video_strip = nullptr;
    const timeline::TimelineStrip* matte_strip = nullptr;
    const timeline::TimelineStrip* telestration_strip = nullptr;
    std::vector<const timeline::TimelineStrip*> overlay_strips;

    for (const auto* s : active_strips) {
        switch (s->type) {
            case timeline::StripType::Video:
            case timeline::StripType::Board2d:
                video_strip = s;
                break;
            case timeline::StripType::ColorMatte:
                matte_strip = s;
                break;
            case timeline::StripType::Telestration:
                telestration_strip = s;
                break;
            case timeline::StripType::Text:
            case timeline::StripType::Image:
                overlay_strips.push_back(s);
                break;
            default:
                break;
        }
    }

    // 1. Prepare Video Input at full target resolution.
    CompositorVideoInput video_input;
    video_input.width = target_width_;
    video_input.height = target_height_;
    video_input.existing_rgb_tex = blank_video_tex_.id();

    std::shared_ptr<const media::DecodedVideoFrame> decoded_frame;
    TimecodeMs effective_source_ms = 0;

    if (video_strip != nullptr) {
        const timeline::RemapSample remap = timeline::TimeRemapper::mapTimelineToSource(
            *video_strip,
            timeline_ms
        );
        effective_source_ms = remap.source_ms;

        bool video_ready = false;
        if (video_strip->type == timeline::StripType::Board2d) {
            std::string doc_id = video_strip->board2d_id;
            if (doc_id.empty() && !video_strip->payload_json.empty()) {
                try {
                    const auto pj = nlohmann::json::parse(video_strip->payload_json);
                    if (pj.is_object() && pj.contains("board2d_doc_id") && pj["board2d_doc_id"].is_string()) {
                        doc_id = pj["board2d_doc_id"].get<std::string>();
                    }
                } catch (...) {
                }
            }
            const auto doc_it = ctx.board2d_docs_by_id.find(doc_id);
            if (doc_it != ctx.board2d_docs_by_id.end() && doc_it->second != nullptr) {
                const TimecodeMs local_ms = std::max<TimecodeMs>(0, timeline_ms - video_strip->timeline_start_ms);
                const board2d::BoardFrameState bstate = board2d::BoardAnimator::evaluateAt(*doc_it->second, local_ms);
                std::vector<uint8_t> board_rgba;
                if (board2d::BoardAnimator::renderFrameToRgba(
                        bstate, target_width_, target_height_, board_rgba, true).ok() &&
                    board_rgba.size() == static_cast<size_t>(target_width_) * static_cast<size_t>(target_height_) * 4u) {
                    uploadRgbaTexture(synthetic_video_tex_, board_rgba.data(), target_width_, target_height_);
                    video_input.existing_rgb_tex = synthetic_video_tex_.id();
                    video_input.width = target_width_;
                    video_input.height = target_height_;
                    video_ready = true;
                }
            }
        } else if (!video_strip->media_id.empty()) {
            const auto path_it = ctx.media_paths.find(video_strip->media_id);
            if (path_it != ctx.media_paths.end() && std::filesystem::exists(path_it->second)) {
                if (auto* dec = getOrOpenDecoder(video_strip->media_id, path_it->second, ctx.hw_caps)) {
                    const auto frame_res = dec->seekToTimeMs(effective_source_ms);
                    if (frame_res && frame_res.value()) {
                        decoded_frame = frame_res.value();
                        video_input.existing_rgb_tex = 0;
                        video_input.width = decoded_frame->width;
                        video_input.height = decoded_frame->height;
                        video_input.pixel_format =
                            (decoded_frame->pixel_format == media::VideoPixelFormat::NV12) ? 0 : 1;
                        video_input.color_space = decoded_frame->bt709 ? 1 : 0;
                        video_input.full_range = decoded_frame->full_range ? 1 : 0;
                        video_input.plane_y = decoded_frame->plane_y.data();
                        video_input.plane_u = decoded_frame->plane_u.data();
                        video_input.plane_v = decoded_frame->plane_v.empty()
                            ? nullptr
                            : decoded_frame->plane_v.data();
                        video_input.stride_y = decoded_frame->stride_y;
                        video_input.stride_u = decoded_frame->stride_u;
                        video_input.stride_v = decoded_frame->stride_v;
                        video_ready = true;
                    }
                }
            }
        }

        if (!video_ready && ctx.synthetic_video_provider) {
            cv::Mat synth_rgba;
            if (ctx.synthetic_video_provider(
                    *video_strip,
                    effective_source_ms,
                    target_width_,
                    target_height_,
                    synth_rgba) &&
                !synth_rgba.empty() &&
                synth_rgba.cols == target_width_ &&
                synth_rgba.rows == target_height_ &&
                synth_rgba.channels() == 4) {
                uploadRgbaTexture(synthetic_video_tex_, synth_rgba.data, target_width_, target_height_);
                video_input.existing_rgb_tex = synthetic_video_tex_.id();
            }
        }
    }

    // 2. Prepare CompositorOptions (ColorMatte, Telestration, Turf Keying).
    CompositorOptions options;
    options.turf_keying_enabled = false;

    if (matte_strip != nullptr) {
        options.color_matte = parseHexColor(
            matte_strip->color_matte.color_hex,
            matte_strip->color_matte.opacity
        );
    }

    const telestration::SceneGraph* active_scene = nullptr;
    std::string scene_lookup_key;
    int64_t scene_time_ms = timeline_ms;

    if (telestration_strip != nullptr) {
        scene_lookup_key = !telestration_strip->drawing_scene_id.empty()
            ? telestration_strip->drawing_scene_id
            : telestration_strip->id;
        scene_time_ms = timeline_ms - telestration_strip->timeline_start_ms;
    } else if (video_strip != nullptr && !video_strip->drawing_scene_id.empty()) {
        scene_lookup_key = video_strip->drawing_scene_id;
        scene_time_ms = timeline_ms - video_strip->timeline_start_ms;
    }

    if (!scene_lookup_key.empty()) {
        const auto sc_it = ctx.scenes_by_id.find(scene_lookup_key);
        if (sc_it != ctx.scenes_by_id.end()) {
            active_scene = sc_it->second;
        }
    }

    telestration::EvaluationContext eval_ctx;
    eval_ctx.video_width = target_width_;
    eval_ctx.video_height = target_height_;
    eval_ctx.pitch = ctx.pitch_model;

    Mat3x3 scaled_i2p = Mat3x3::identity();
    Mat3x3 scaled_p2i = Mat3x3::identity();
    bool has_homography = false;

    if (active_scene != nullptr) {
        eval_ctx.scene_mode = active_scene->scene().mode;
        options.turf_keying_enabled = active_scene->scene().turf_key_enabled;
        options.turf_params = active_scene->scene().turf_params;

        const auto h_it = ctx.homography_img_to_pitch.find(scene_lookup_key);
        if (h_it != ctx.homography_img_to_pitch.end()) {
            scaled_i2p = vision::HomographySolver::scaleHomographyForResolution(
                h_it->second,
                ctx.homography_edit_width,
                ctx.homography_edit_height,
                target_width_,
                target_height_
            );
            const auto inv = vision::HomographySolver::invert(scaled_i2p);
            if (inv.has_value()) {
                scaled_p2i = *inv;
                has_homography = true;
            }
        }
    }

    if (has_homography) {
        eval_ctx.H_img_to_pitch = &scaled_i2p;
        eval_ctx.H_pitch_to_img = &scaled_p2i;
    }

    // 3. Render Track 4 overlays (Image/Logo PNG/JPG + FreeType Text) and
    // any active telestration overlay_text labels (TextCallout, RulerMeasure, PlayerRing badges).
    std::vector<telestration::RenderCommand> scene_text_cmds;
    if (active_scene != nullptr) {
        const auto cmds = active_scene->buildRenderList(scene_time_ms, eval_ctx);
        for (const auto& cmd : cmds) {
            if (!cmd.overlay_text.empty() && cmd.opacity > 0.02f) {
                scene_text_cmds.push_back(cmd);
            }
        }
    }

    if (!overlay_strips.empty() || !scene_text_cmds.empty()) {
        cv::Mat overlay_rgba(target_height_, target_width_, CV_8UC4, cv::Scalar(0, 0, 0, 0));

        for (const auto* ov : overlay_strips) {
            if (ov->type == timeline::StripType::Image) {
                std::filesystem::path logo_p = PortablePaths::utf8ToWide(ov->image_overlay.relative_path);
                if (logo_p.is_relative()) {
                    if (!ctx.project_dir.empty() && std::filesystem::exists(ctx.project_dir / logo_p)) {
                        logo_p = ctx.project_dir / logo_p;
                    } else if (!ctx.assets_dir.empty() && std::filesystem::exists(ctx.assets_dir / logo_p)) {
                        logo_p = ctx.assets_dir / logo_p;
                    }
                }
                // Prefer crisp 256px brand logo if a legacy 64px filename is referenced.
                {
                    const std::string fname_l = toLowerAsciiStr(logo_p.filename().string());
                    if (fname_l == "logo_dark.png" || fname_l == "logo_light.png") {
                        const std::string hi_name = (fname_l == "logo_light.png")
                            ? "logo_light_256.png"
                            : "logo_dark_256.png";
                        const std::filesystem::path hi_p = logo_p.parent_path() / hi_name;
                        std::error_code ec;
                        if (std::filesystem::exists(hi_p, ec) && !ec) {
                            logo_p = hi_p;
                        }
                    }
                }
                if (const cv::Mat* logo = getOrLoadLogoRgba(logo_p)) {
                    int dst_w = std::max(8, static_cast<int>(std::lround(
                        ov->image_overlay.scale_norm.x * static_cast<float>(target_width_)
                    )));
                    // Clamp logo upscale to <= 1.25x native pixel width for razor-sharp title cards.
                    const int max_upscaled_w = std::max(8, static_cast<int>(std::lround(
                        static_cast<float>(logo->cols) * 1.25f
                    )));
                    dst_w = std::min(dst_w, max_upscaled_w);
                    const float aspect = static_cast<float>(logo->rows) /
                        std::max(1.0f, static_cast<float>(logo->cols));
                    const int dst_h = std::max(8, static_cast<int>(std::lround(
                        static_cast<float>(dst_w) * aspect
                    )));
                    cv::Mat resized;
                    const int interp = (dst_w > logo->cols) ? cv::INTER_CUBIC : cv::INTER_AREA;
                    cv::resize(*logo, resized, cv::Size(dst_w, dst_h), 0.0, 0.0, interp);
                    const int cx = static_cast<int>(std::lround(
                        ov->image_overlay.position_norm.x * static_cast<float>(target_width_)
                    )) - dst_w / 2;
                    const int cy = static_cast<int>(std::lround(
                        ov->image_overlay.position_norm.y * static_cast<float>(target_height_)
                    )) - dst_h / 2;
                    alphaBlendRgba(overlay_rgba, resized, cx, cy, ov->image_overlay.opacity);
                }
            } else if (ov->type == timeline::StripType::Text) {
                renderTextOntoBuffer(
                    overlay_rgba,
                    ov->text_overlay.text,
                    ov->text_overlay.font_size_px,
                    ov->text_overlay.color_hex,
                    ov->text_overlay.drop_shadow,
                    ov->text_overlay.shadow_color_hex,
                    ov->text_overlay.position_norm,
                    ov->text_overlay.horizontal_align
                );
            }
        }

        const float res_scale = static_cast<float>(target_height_) / 720.0f;
        for (const auto& tcmd : scene_text_cmds) {
            const bool is_text_callout = (tcmd.shape_type == 1 && !tcmd.use_homography && !tcmd.use_turf_key);
            const int anchor_x = static_cast<int>(std::lround(std::clamp(
                tcmd.overlay_anchor_px.x, 16.0f, static_cast<float>(std::max(17, target_width_ - 16))
            )));
            const int anchor_y = static_cast<int>(std::lround(std::clamp(
                tcmd.overlay_anchor_px.y, 16.0f, static_cast<float>(std::max(17, target_height_ - 16))
            )));

            const uint8_t acc_rgb[3] = {
                static_cast<uint8_t>(std::clamp(std::lround(tcmd.primary_color.r * 255.0f), 0L, 255L)),
                static_cast<uint8_t>(std::clamp(std::lround(tcmd.primary_color.g * 255.0f), 0L, 255L)),
                static_cast<uint8_t>(std::clamp(std::lround(tcmd.primary_color.b * 255.0f), 0L, 255L))
            };

            if (is_text_callout) {
                // Auto-fit broadcast callout pill: 27px at 720p, 32px horizontal padding, 8px radius, 4px left accent bar.
                const int pixel_size = std::max(14, static_cast<int>(std::lround(27.0f * res_scale)));
                const auto tm = (ft_ && ft_->face != nullptr)
                    ? ft_->measureText(tcmd.overlay_text, pixel_size)
                    : FreeTypeImpl::Metrics{
                        static_cast<int>(tcmd.overlay_text.size()) * (pixel_size * 6 / 10),
                        pixel_size,
                        static_cast<int>(std::lround(pixel_size * 0.72))
                    };
                const int pad_x = std::max(12, static_cast<int>(std::lround(16.0f * res_scale)));
                const int pad_y = std::max(6, static_cast<int>(std::lround(9.0f * res_scale)));
                const int accent_w = std::max(3, static_cast<int>(std::lround(4.0f * res_scale)));
                const int radius = std::max(5, static_cast<int>(std::lround(8.0f * res_scale)));
                const int pill_w = tm.width + pad_x * 2 + accent_w;
                const int pill_h = tm.height + pad_y * 2;
                const int px = std::clamp(anchor_x - pill_w / 2, 12, std::max(12, target_width_ - pill_w - 12));
                const int py = std::clamp(anchor_y - pill_h / 2, 12, std::max(12, target_height_ - pill_h - 12));
                const uint8_t border_rgb[3] = {72, 74, 82};
                fillRoundedRectRgba(
                    overlay_rgba,
                    cv::Rect(px, py, pill_w, pill_h),
                    radius,
                    15, 16, 18,
                    0.86f * std::clamp(tcmd.opacity, 0.0f, 1.0f),
                    acc_rgb,
                    accent_w,
                    border_rgb,
                    0.45f * std::clamp(tcmd.opacity, 0.0f, 1.0f)
                );
                const int text_x = px + accent_w + pad_x;
                const int baseline_y = py + (pill_h - tm.height) / 2 + tm.ascent;
                if (ft_ && ft_->face != nullptr) {
                    ft_->drawTextAt(
                        overlay_rgba, tcmd.overlay_text, pixel_size, text_x, baseline_y,
                        255, 255, 255, true, 10, 10, 12, std::clamp(tcmd.opacity, 0.0f, 1.0f)
                    );
                } else {
                    renderTextOntoBuffer(
                        overlay_rgba, tcmd.overlay_text, 27.0f * 1.5f, "#FFFFFF", true, "#0F1012",
                        Vec2{static_cast<float>(px + pill_w / 2) / static_cast<float>(target_width_),
                             static_cast<float>(py + pill_h / 2) / static_cast<float>(target_height_)},
                        "center"
                    );
                }
            } else {
                // Compact dark translucent pill (#0F1012 @ ~80% alpha, 6px radius) for RulerMeasure & PlayerRing labels.
                const int pixel_size = std::max(13, static_cast<int>(std::lround(20.0f * res_scale)));
                const auto tm = (ft_ && ft_->face != nullptr)
                    ? ft_->measureText(tcmd.overlay_text, pixel_size)
                    : FreeTypeImpl::Metrics{
                        static_cast<int>(tcmd.overlay_text.size()) * (pixel_size * 6 / 10),
                        pixel_size,
                        static_cast<int>(std::lround(pixel_size * 0.72))
                    };
                const int pad_x = std::max(8, static_cast<int>(std::lround(10.0f * res_scale)));
                const int pad_y = std::max(4, static_cast<int>(std::lround(5.0f * res_scale)));
                const int radius = std::max(4, static_cast<int>(std::lround(6.0f * res_scale)));
                const int pill_w = tm.width + pad_x * 2;
                const int pill_h = tm.height + pad_y * 2;
                const int px = std::clamp(anchor_x - pill_w / 2, 8, std::max(8, target_width_ - pill_w - 8));
                const int py = std::clamp(anchor_y - pill_h / 2, 8, std::max(8, target_height_ - pill_h - 8));
                fillRoundedRectRgba(
                    overlay_rgba,
                    cv::Rect(px, py, pill_w, pill_h),
                    radius,
                    15, 16, 18,
                    0.80f * std::clamp(tcmd.opacity, 0.0f, 1.0f),
                    nullptr,
                    0,
                    acc_rgb,
                    0.55f * std::clamp(tcmd.opacity, 0.0f, 1.0f)
                );
                const int text_x = px + pad_x;
                const int baseline_y = py + (pill_h - tm.height) / 2 + tm.ascent;
                if (ft_ && ft_->face != nullptr) {
                    ft_->drawTextAt(
                        overlay_rgba, tcmd.overlay_text, pixel_size, text_x, baseline_y,
                        255, 255, 255, true, 10, 10, 12, std::clamp(tcmd.opacity, 0.0f, 1.0f)
                    );
                } else {
                    renderTextOntoBuffer(
                        overlay_rgba, tcmd.overlay_text, 20.0f * 1.5f, "#FFFFFF", true, "#0F1012",
                        Vec2{static_cast<float>(px + pill_w / 2) / static_cast<float>(target_width_),
                             static_cast<float>(py + pill_h / 2) / static_cast<float>(target_height_)},
                        "center"
                    );
                }
            }
        }

        uploadRgbaTexture(overlay_tex_, overlay_rgba.data, target_width_, target_height_);
        options.overlay_tex = overlay_tex_.id();
    }

    // 4. Optional Burnout Timecode / Label Overlay.
    // Suppress burnout overlays on non-match strips (Title Card color_matte and 2D Board strips).
    const bool is_match_video_strip =
        (video_strip != nullptr && video_strip->type == timeline::StripType::Video && matte_strip == nullptr);
    if (is_match_video_strip && (ctx.show_burnout_timecode || !ctx.burnout_label.empty())) {
        cv::Mat burnout_rgba(target_height_, target_width_, CV_8UC4, cv::Scalar(0, 0, 0, 0));
        std::string line = ctx.burnout_label;
        if (ctx.show_burnout_timecode) {
            if (!line.empty()) {
                line += "  |  ";
            }
            line += formatTimecodeMs(timeline_ms);
        }

        const float res_scale = static_cast<float>(target_height_) / 720.0f;
        const int pixel_size = std::max(13, static_cast<int>(std::lround(17.5f * res_scale)));
        const auto tm = (ft_ && ft_->face != nullptr)
            ? ft_->measureText(line, pixel_size)
            : FreeTypeImpl::Metrics{
                static_cast<int>(line.size()) * (pixel_size * 6 / 10),
                pixel_size,
                static_cast<int>(std::lround(pixel_size * 0.72))
            };
        const int pad_x = std::max(10, static_cast<int>(std::lround(14.0f * res_scale)));
        const int pad_y = std::max(5, static_cast<int>(std::lround(6.0f * res_scale)));
        const int radius = std::max(4, static_cast<int>(std::lround(6.0f * res_scale)));
        const int pill_w = tm.width + pad_x * 2;
        const int pill_h = tm.height + pad_y * 2;
        // Position cleanly in bottom-left safe area (x = 0.03, y = 0.94).
        const int px = std::clamp(
            static_cast<int>(std::lround(0.03f * static_cast<float>(target_width_))),
            8,
            std::max(8, target_width_ - pill_w - 8)
        );
        const int py = std::clamp(
            static_cast<int>(std::lround(0.94f * static_cast<float>(target_height_))) - pill_h / 2,
            8,
            std::max(8, target_height_ - pill_h - 8)
        );
        const uint8_t border_rgb[3] = {80, 84, 92};
        fillRoundedRectRgba(
            burnout_rgba,
            cv::Rect(px, py, pill_w, pill_h),
            radius,
            15, 16, 18,
            0.70f,
            nullptr,
            0,
            border_rgb,
            0.35f
        );
        if (ft_ && ft_->face != nullptr) {
            ft_->drawTextAt(
                burnout_rgba,
                line,
                pixel_size,
                px + pad_x,
                py + (pill_h - tm.height) / 2 + tm.ascent,
                255, 255, 255,
                true,
                10, 10, 12,
                1.0f
            );
        } else {
            renderTextOntoBuffer(
                burnout_rgba,
                line,
                24.0f,
                "#FFFFFF",
                true,
                "#0F1012",
                Vec2{0.03f, 0.94f},
                "left"
            );
        }
        uploadRgbaTexture(burnout_tex_, burnout_rgba.data, target_width_, target_height_);
        options.burnout_tex = burnout_tex_.id();
    }

    // 5. Evaluate Clip Transitions (Crossfade / DipToBlack), Broadcast Lower-Third, and Club Watermark.
    if (video_strip != nullptr && video_strip->timeline_duration_ms > 0) {
        const TimecodeMs in_dur = video_strip->transition_in.clampedDurationMs(video_strip->timeline_duration_ms);
        const TimecodeMs out_dur = video_strip->transition_out.clampedDurationMs(video_strip->timeline_duration_ms);
        const TimecodeMs rel_in = timeline_ms - video_strip->timeline_start_ms;
        const TimecodeMs rel_out = video_strip->timelineEndMs() - timeline_ms;

        const bool in_active = (in_dur > 0 && rel_in >= 0 && rel_in < in_dur);
        const bool out_active = (!in_active && out_dur > 0 && rel_out > 0 && rel_out <= out_dur);

        if (in_active || out_active) {
            const auto& spec = in_active ? video_strip->transition_in : video_strip->transition_out;
            const TimecodeMs dur = in_active ? in_dur : out_dur;
            const float t_norm = in_active
                ? std::clamp(static_cast<float>(rel_in) / static_cast<float>(dur), 0.0f, 1.0f)
                : std::clamp(static_cast<float>(dur - rel_out) / static_cast<float>(dur), 0.0f, 1.0f);
            const timeline::TransitionEval ev = timeline::evaluateTransitionWeight(spec.type, t_norm);

            if (spec.type == timeline::TransitionType::DipToBlack) {
                options.transition_mode = 2;
                options.transition_blend = in_active ? (1.0f - ev.incoming_weight) : ev.black_fade;
                if (in_active) {
                    // Incoming half of DipToBlack: fade smoothly from black [0..1]
                    const timeline::TransitionEval in_ev = timeline::evaluateTransitionWeight(
                        timeline::TransitionType::DipToBlack,
                        0.5f + 0.5f * t_norm
                    );
                    options.transition_blend = in_ev.black_fade;
                } else {
                    // Outgoing half of DipToBlack: fade smoothly to black [0..1]
                    const timeline::TransitionEval out_ev = timeline::evaluateTransitionWeight(
                        timeline::TransitionType::DipToBlack,
                        0.5f * t_norm
                    );
                    options.transition_blend = out_ev.black_fade;
                }
            } else if (spec.type == timeline::TransitionType::Crossfade) {
                // Find adjacent video strip on kTrackVideo for Crossfade blend.
                const auto track_strips = sequence.stripsOnTrack(timeline::kTrackVideo);
                const timeline::TimelineStrip* neighbor = nullptr;
                for (size_t i = 0; i < track_strips.size(); ++i) {
                    if (track_strips[i]->id == video_strip->id) {
                        if (in_active && i > 0) {
                            neighbor = track_strips[i - 1];
                        } else if (out_active && i + 1 < track_strips.size()) {
                            neighbor = track_strips[i + 1];
                        }
                        break;
                    }
                }
                if (neighbor != nullptr) {
                    const TimecodeMs sample_ms = in_active
                        ? std::max(neighbor->timeline_start_ms, neighbor->timelineEndMs() - 1)
                        : neighbor->timeline_start_ms;
                    cv::Mat other_rgba;
                    if (decodeStripFrameToRgba(*neighbor, sample_ms, ctx, other_rgba)) {
                        uploadRgbaTexture(transition_video_tex_, other_rgba.data, target_width_, target_height_);
                        options.transition_video_tex = transition_video_tex_.id();
                        options.transition_mode = 1;
                        options.transition_blend = in_active ? ev.outgoing_weight : ev.incoming_weight;
                    }
                } else {
                    // Graceful fallback when no adjacent clip exists: smooth fade with black.
                    options.transition_mode = 2;
                    options.transition_blend = in_active ? ev.outgoing_weight : ev.incoming_weight;
                }
            }
        }
    }

    // Cached Broadcast Lower-Third overlay (zero per-frame CPU text re-rasterization).
    if (const auto* active_lt = sequence.activeLowerThirdAt(timeline_ms)) {
        const float anim_p = active_lt->evaluateAnimProgress(timeline_ms);
        if (anim_p > 0.005f) {
            ensureLowerThirdTexture(*active_lt);
            if (lower_third_tex_.valid() && lower_third_tex_.width() > 0 && lower_third_tex_.height() > 0) {
                const float tw = static_cast<float>(std::max(1, target_width_));
                const float th = static_cast<float>(std::max(1, target_height_));
                const float w_norm = static_cast<float>(lower_third_tex_.width()) / tw;
                const float h_norm = static_cast<float>(lower_third_tex_.height()) / th;
                const float margin_x = 0.035f;
                const float margin_y = 0.055f;
                const float slide_offset = (1.0f - anim_p) * 0.06f;

                float x_norm = margin_x - slide_offset;
                float y_norm = 1.0f - margin_y - h_norm;
                if (active_lt->corner == timeline::OverlayCorner::BottomRight) {
                    x_norm = (1.0f - margin_x - w_norm) + slide_offset;
                    y_norm = 1.0f - margin_y - h_norm;
                } else if (active_lt->corner == timeline::OverlayCorner::TopLeft) {
                    x_norm = margin_x - slide_offset;
                    y_norm = margin_y;
                }
                options.lower_third_tex = lower_third_tex_.id();
                options.lower_third_rect = RectF{x_norm, y_norm, w_norm, h_norm};
                options.lower_third_opacity = anim_p;
            }
        }
    }

    // Cached Club / Channel Watermark overlay.
    const auto& wm = sequence.watermark();
    if (wm.enabled && ensureWatermarkTexture(wm, ctx) && cached_watermark_w_ > 0 && cached_watermark_h_ > 0) {
        timeline::ProjectWatermark clamped_wm = wm;
        clamped_wm.clamp();
        const float tw = static_cast<float>(std::max(1, target_width_));
        const float th = static_cast<float>(std::max(1, target_height_));
        const float w_norm = clamped_wm.scale_pct / 100.0f;
        const float aspect = static_cast<float>(cached_watermark_h_) / static_cast<float>(cached_watermark_w_);
        const float h_norm = (w_norm * tw * aspect) / th;
        const float mx = static_cast<float>(clamped_wm.margin_px) / tw;
        const float my = static_cast<float>(clamped_wm.margin_px) / th;

        float x_norm = 1.0f - mx - w_norm;
        float y_norm = my;
        switch (clamped_wm.corner) {
            case timeline::OverlayCorner::TopLeft:
                x_norm = mx;
                y_norm = my;
                break;
            case timeline::OverlayCorner::TopRight:
                x_norm = 1.0f - mx - w_norm;
                y_norm = my;
                break;
            case timeline::OverlayCorner::BottomLeft:
                x_norm = mx;
                y_norm = 1.0f - my - h_norm;
                break;
            case timeline::OverlayCorner::BottomRight:
                x_norm = 1.0f - mx - w_norm;
                y_norm = 1.0f - my - h_norm;
                break;
        }
        options.watermark_tex = watermark_tex_.id();
        options.watermark_rect = RectF{x_norm, y_norm, w_norm, h_norm};
        options.watermark_opacity = clamped_wm.opacity;
    }

    // Keyframed Tactical Camera Zoom/Pan normalized crop rect (pixel-locked with 3D homography + turf keying).
    options.camera_crop_rect = sequence.evaluateCameraTransform(timeline_ms);

    // Phase E4: Populate per-clip EffectStack (Transform2D, Uber Color Grade, CAS Sharpen, Gaussian Blur)
    if (video_strip != nullptr) {
        const timeline::Ticks90k clip_local_ticks = timeline::msToTicks90k(
            std::max<TimecodeMs>(0, timeline_ms - video_strip->timeline_start_ms)
        );
        FrameCompositor::populateEffectsFromStack(
            options,
            video_strip->effect_stack,
            clip_local_ticks,
            target_width_,
            target_height_
        );
    }

    // Phase E4: Evaluate unified 5-transition suite for active OverlapTransition on kTrackVideo
    const timeline::Ticks90k now_ticks = timeline::msToTicks90k(timeline_ms);
    for (const auto& ov : sequence.overlaps()) {
        if (ov.track_index == timeline::kTrackVideo &&
            now_ticks >= ov.start_ticks && now_ticks < ov.end_ticks &&
            ov.end_ticks > ov.start_ticks) {
            const float prog = std::clamp(
                static_cast<float>(now_ticks - ov.start_ticks) /
                    static_cast<float>(ov.end_ticks - ov.start_ticks),
                0.0f,
                1.0f
            );
            int suite_type = 0; // Dissolve / Crossfade
            if (ov.transition_type == "dip_to_black") suite_type = 1;
            else if (ov.transition_type == "wipe") suite_type = 2;
            else if (ov.transition_type == "slide") suite_type = 3;
            else if (ov.transition_type == "push") suite_type = 4;

            const auto* rear_strip = sequence.findStripById(ov.rear_strip_id);
            if (rear_strip != nullptr) {
                cv::Mat rear_rgba;
                if (decodeStripFrameToRgba(*rear_strip, timeline_ms, ctx, rear_rgba)) {
                    uploadRgbaTexture(transition_video_tex_, rear_rgba.data, target_width_, target_height_);
                    options.transition_suite.active = true;
                    options.transition_suite.type = suite_type;
                    options.transition_suite.progress = prog;
                    options.transition_suite.param0 = static_cast<float>(ov.direction);
                    options.transition_suite.param1 = ov.feather;
                    options.transition_suite.to_tex = transition_video_tex_.id();
                }
            } else if (suite_type == 1) {
                options.transition_suite.active = true;
                options.transition_suite.type = 1;
                options.transition_suite.progress = prog;
            }
            break;
        }
    }

    // 6. Execute GPU FrameCompositor (enforcing locked E4 pipeline order).
    const auto render_res = compositor_.renderFrame(
        video_input,
        active_scene,
        scene_time_ms,
        eval_ctx,
        options
    );
    if (!render_res) {
        return render_res;
    }

    // 6. Readback RGBA via double-buffered PBO.
    const auto read_res = readbackOutputRgba(out_rgba);
    if (!read_res) {
        return read_res;
    }

    // 7. Apply smooth 200 ms fade-from/to-black on Title Card (color_matte) and 2D Board seams.
    const timeline::TimelineStrip* fade_strip = nullptr;
    if (matte_strip != nullptr) {
        fade_strip = matte_strip;
    } else if (video_strip != nullptr && video_strip->type == timeline::StripType::Board2d) {
        fade_strip = video_strip;
    }
    if (fade_strip != nullptr && fade_strip->timeline_duration_ms > 0) {
        const TimecodeMs fade_ms = std::min<TimecodeMs>(200, fade_strip->timeline_duration_ms / 4);
        if (fade_ms > 0) {
            const TimecodeMs rel_in = timeline_ms - fade_strip->timeline_start_ms;
            const TimecodeMs rel_out = (fade_strip->timeline_start_ms + fade_strip->timeline_duration_ms) - timeline_ms;
            float fade_mul = 1.0f;
            if (rel_in >= 0 && rel_in < fade_ms) {
                const float t = std::clamp(static_cast<float>(rel_in) / static_cast<float>(fade_ms), 0.0f, 1.0f);
                fade_mul = std::min(fade_mul, t * t * (3.0f - 2.0f * t));
            }
            if (rel_out >= 0 && rel_out < fade_ms) {
                const float t = std::clamp(static_cast<float>(rel_out) / static_cast<float>(fade_ms), 0.0f, 1.0f);
                fade_mul = std::min(fade_mul, t * t * (3.0f - 2.0f * t));
            }
            if (fade_mul < 0.999f) {
                for (size_t i = 0; i + 3 < out_rgba.size(); i += 4) {
                    out_rgba[i + 0] = static_cast<uint8_t>(std::lround(static_cast<float>(out_rgba[i + 0]) * fade_mul));
                    out_rgba[i + 1] = static_cast<uint8_t>(std::lround(static_cast<float>(out_rgba[i + 1]) * fade_mul));
                    out_rgba[i + 2] = static_cast<uint8_t>(std::lround(static_cast<float>(out_rgba[i + 2]) * fade_mul));
                }
            }
        }
    }

    return Result<void>::success();
}

Result<void> OffscreenRenderer::renderSingleFrameToImage(
    const timeline::SequenceModel& sequence,
    TimecodeMs timeline_ms,
    const OffscreenRenderContext& ctx,
    const std::filesystem::path& out_path
) {
    if (out_path.empty()) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "Output image path is empty");
    }

    std::vector<uint8_t> rgba;
    const auto render_res = renderFrameRgba(sequence, timeline_ms, ctx, rgba);
    if (!render_res) {
        return render_res;
    }

    const std::string ext = toLowerExt(out_path);
    const std::string encode_ext = (ext == ".jpg" || ext == ".jpeg") ? ".jpg" : ".png";

    cv::Mat rgba_mat(target_height_, target_width_, CV_8UC4, rgba.data());
    cv::Mat out_mat;
    if (encode_ext == ".jpg") {
        cv::cvtColor(rgba_mat, out_mat, cv::COLOR_RGBA2BGR);
    } else {
        cv::cvtColor(rgba_mat, out_mat, cv::COLOR_RGBA2BGRA);
    }

    std::vector<uint8_t> encoded_bytes;
    if (!cv::imencode(encode_ext, out_mat, encoded_bytes) || encoded_bytes.empty()) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "cv::imencode failed for snapshot image"
        );
    }

    std::error_code ec;
    if (out_path.has_parent_path()) {
        std::filesystem::create_directories(out_path.parent_path(), ec);
    }

    std::filesystem::path tmp_path = out_path;
    tmp_path += L".tmp";
    {
        std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return Result<void>::failure(ErrorCode::IoError, "Failed to open snapshot .tmp file");
        }
        ofs.write(
            reinterpret_cast<const char*>(encoded_bytes.data()),
            static_cast<std::streamsize>(encoded_bytes.size())
        );
        ofs.flush();
        if (!ofs) {
            ofs.close();
            std::filesystem::remove(tmp_path, ec);
            return Result<void>::failure(ErrorCode::IoError, "Failed to write snapshot bytes");
        }
    }

    return PortablePaths::atomicMoveFile(tmp_path, out_path);
}

} // namespace replaylark::render
