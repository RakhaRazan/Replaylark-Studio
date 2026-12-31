#pragma once

#include "telestration/GraphicObject.hpp"

#include <ft2build.h>
#include FT_FREETYPE_H

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <list>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace replaylark::render {

class TelestrationTextRasterizer {
public:
    TelestrationTextRasterizer() = default;
    ~TelestrationTextRasterizer() noexcept { shutdown(); }

    TelestrationTextRasterizer(const TelestrationTextRasterizer&) = delete;
    TelestrationTextRasterizer& operator=(const TelestrationTextRasterizer&) = delete;

    void ensureInitialized() noexcept {
        if (init_attempted_) return;
        init_attempted_ = true;
        if (FT_Init_FreeType(&lib_) != 0) {
            lib_ = nullptr;
            return;
        }
        std::filesystem::path exe_dir;
#ifdef _WIN32
        wchar_t exe_buf[MAX_PATH] = {};
        if (GetModuleFileNameW(nullptr, exe_buf, MAX_PATH) > 0) {
            exe_dir = std::filesystem::path(exe_buf).parent_path();
        }
#endif
        auto tryLoad = [&](const std::vector<std::filesystem::path>& candidates, FT_Face& out_face) {
            std::error_code ec;
            for (const auto& p : candidates) {
                if (p.empty() || !std::filesystem::exists(p, ec) || ec) continue;
                const std::string s = p.string();
                if (FT_New_Face(lib_, s.c_str(), 0, &out_face) == 0) {
                    return;
                }
                out_face = nullptr;
            }
        };

        std::vector<std::filesystem::path> bold_candidates;
        std::vector<std::filesystem::path> reg_candidates;
        if (!exe_dir.empty()) {
            bold_candidates.push_back(exe_dir / L"assets" / L"fonts" / L"Inter-SemiBold.ttf");
            bold_candidates.push_back(exe_dir.parent_path() / L"assets" / L"fonts" / L"Inter-SemiBold.ttf");
            bold_candidates.push_back(exe_dir.parent_path().parent_path() / L"assets" / L"fonts" / L"Inter-SemiBold.ttf");
            reg_candidates.push_back(exe_dir / L"assets" / L"fonts" / L"Inter-Regular.ttf");
            reg_candidates.push_back(exe_dir.parent_path() / L"assets" / L"fonts" / L"Inter-Regular.ttf");
            reg_candidates.push_back(exe_dir.parent_path().parent_path() / L"assets" / L"fonts" / L"Inter-Regular.ttf");
        }
        bold_candidates.emplace_back(L"assets/fonts/Inter-SemiBold.ttf");
        bold_candidates.emplace_back(L"../assets/fonts/Inter-SemiBold.ttf");
        bold_candidates.emplace_back(L"C:\\Windows\\Fonts\\segoeuib.ttf");
        bold_candidates.emplace_back(L"C:\\Windows\\Fonts\\arialbd.ttf");
        bold_candidates.emplace_back(L"C:\\Windows\\Fonts\\segoeui.ttf");

        reg_candidates.emplace_back(L"assets/fonts/Inter-Regular.ttf");
        reg_candidates.emplace_back(L"../assets/fonts/Inter-Regular.ttf");
        reg_candidates.emplace_back(L"C:\\Windows\\Fonts\\segoeui.ttf");
        reg_candidates.emplace_back(L"C:\\Windows\\Fonts\\arial.ttf");

        tryLoad(bold_candidates, face_bold_);
        tryLoad(reg_candidates, face_regular_);
        if (!face_regular_) face_regular_ = face_bold_;
        if (!face_bold_) face_bold_ = face_regular_;

        std::vector<std::filesystem::path> cjk_candidates = {
            L"C:\\Windows\\Fonts\\msyhbd.ttc",
            L"C:\\Windows\\Fonts\\msyh.ttc",
            L"C:\\Windows\\Fonts\\meiryob.ttc",
            L"C:\\Windows\\Fonts\\malgunbd.ttf",
            L"C:\\Windows\\Fonts\\YuGothB.ttc"
        };
        tryLoad(cjk_candidates, face_cjk_);
    }

    void shutdown() noexcept {
        sprite_lru_map_.clear();
        sprite_lru_order_.clear();
        if (face_cjk_) {
            FT_Done_Face(face_cjk_);
            face_cjk_ = nullptr;
        }
        if (face_regular_ && face_regular_ != face_bold_) {
            FT_Done_Face(face_regular_);
        }
        face_regular_ = nullptr;
        if (face_bold_) {
            FT_Done_Face(face_bold_);
            face_bold_ = nullptr;
        }
        if (lib_) {
            FT_Done_FreeType(lib_);
            lib_ = nullptr;
        }
        init_attempted_ = false;
    }

    size_t spriteCacheSize() const noexcept { return sprite_lru_map_.size(); }

    static std::string computeCacheKey(
        int width,
        int height,
        const std::vector<telestration::RenderCommand>& cmds
    ) {
        std::ostringstream ss;
        ss << width << 'x' << height << '|';
        for (const auto& c : cmds) {
            if (c.overlay_text.empty() || c.opacity <= 0.02f) continue;
            ss << (c.is_text_callout ? 'T' : 'L') << ':'
               << c.overlay_text << '@'
               << static_cast<int>(std::lround(c.overlay_anchor_px.x * 2.0f)) << ','
               << static_cast<int>(std::lround(c.overlay_anchor_px.y * 2.0f)) << ','
               << static_cast<int>(std::lround(c.rotation_deg * 10.0f)) << ','
               << c.font_size_px << ','
               << (c.font_bold ? 1 : 0) << ','
               << static_cast<int>(std::lround(c.opacity * 100.0f)) << ','
               << (c.text_bg_enabled ? 1 : 0) << ','
               << (c.text_border_enabled ? 1 : 0) << ','
               << static_cast<int>(std::lround(c.text_color.r * 255.0f)) << ','
               << static_cast<int>(std::lround(c.text_color.g * 255.0f)) << ','
               << static_cast<int>(std::lround(c.text_color.b * 255.0f)) << ','
               << static_cast<int>(std::lround(c.text_bg_color.r * 255.0f)) << ','
               << static_cast<int>(std::lround(c.text_bg_color.g * 255.0f)) << ','
               << static_cast<int>(std::lround(c.text_bg_color.b * 255.0f)) << ','
               << static_cast<int>(std::lround(c.text_bg_color.a * 255.0f)) << ','
               << static_cast<int>(std::lround(c.primary_color.r * 255.0f)) << ','
               << static_cast<int>(std::lround(c.primary_color.g * 255.0f)) << ','
               << static_cast<int>(std::lround(c.primary_color.b * 255.0f)) << ';';
        }
        return ss.str();
    }

    // Renders all overlay_text commands (TextCallout, RulerMeasure, PlayerRing badges) onto canvas_rgba (CV_8UC4).
    void renderCommands(
        cv::Mat& canvas_rgba,
        const std::vector<telestration::RenderCommand>& cmds
    ) {
        if (canvas_rgba.empty() || cmds.empty()) return;
        ensureInitialized();
        const int target_w = canvas_rgba.cols;
        const int target_h = canvas_rgba.rows;
        const float res_scale = static_cast<float>(target_h) / 720.0f;

        for (const auto& tcmd : cmds) {
            if (tcmd.overlay_text.empty() || tcmd.opacity <= 0.02f) continue;

            const bool is_callout = tcmd.is_text_callout ||
                (tcmd.shape_type == 1 && !tcmd.use_homography && !tcmd.use_turf_key);
            const int anchor_x = static_cast<int>(std::lround(std::clamp(
                tcmd.overlay_anchor_px.x, 12.0f, static_cast<float>(std::max(13, target_w - 12))
            )));
            const int anchor_y = static_cast<int>(std::lround(std::clamp(
                tcmd.overlay_anchor_px.y, 12.0f, static_cast<float>(std::max(13, target_h - 12))
            )));

            const float base_px = is_callout
                ? static_cast<float>(std::clamp(tcmd.font_size_px, 14, 96))
                : 21.0f;
            const int pixel_size = std::max(12, static_cast<int>(std::lround(base_px * res_scale)));
            FT_Face primary_face = tcmd.font_bold ? face_bold_ : face_regular_;

            const auto toByte = [](float v) -> uint8_t {
                return static_cast<uint8_t>(std::clamp(std::lround(v * 255.0f), 0L, 255L));
            };
            const uint8_t fg_r = toByte(tcmd.text_color.r);
            const uint8_t fg_g = toByte(tcmd.text_color.g);
            const uint8_t fg_b = toByte(tcmd.text_color.b);
            const uint8_t bg_r = toByte(tcmd.text_bg_color.r);
            const uint8_t bg_g = toByte(tcmd.text_bg_color.g);
            const uint8_t bg_b = toByte(tcmd.text_bg_color.b);
            const uint8_t acc_rgb[3] = {
                toByte(tcmd.primary_color.r),
                toByte(tcmd.primary_color.g),
                toByte(tcmd.primary_color.b)
            };
            const uint8_t border_rgb[3] = {
                is_callout ? uint8_t{96} : acc_rgb[0],
                is_callout ? uint8_t{102} : acc_rgb[1],
                is_callout ? uint8_t{118} : acc_rgb[2]
            };

            const float alpha = std::clamp(tcmd.opacity, 0.0f, 1.0f);
            const float bg_alpha = std::clamp(tcmd.text_bg_color.a, 0.0f, 1.0f) * alpha;

            // Bounded 64-entry LRU FreeType bitmap cache keyed by (text, fontSize, bold, colors, bgOpacity, style).
            // Static text callouts NEVER re-rasterize FreeType glyphs across frames.
            const std::string sprite_key = buildSpriteCacheKey(
                tcmd.overlay_text,
                pixel_size,
                tcmd.font_bold,
                is_callout,
                tcmd.text_bg_enabled,
                tcmd.text_border_enabled,
                fg_r, fg_g, fg_b,
                bg_r, bg_g, bg_b,
                toByte(bg_alpha),
                acc_rgb[0], acc_rgb[1], acc_rgb[2],
                toByte(alpha)
            );

            const cv::Mat* cached_sprite = lookupSpriteLru(sprite_key);
            cv::Mat local_sprite;
            if (cached_sprite == nullptr) {
                const auto lines = splitLines(tcmd.overlay_text);
                int max_line_w = 0;
                int line_h = pixel_size;
                int ascent = static_cast<int>(std::lround(pixel_size * 0.78));
                std::vector<int> line_widths;
                line_widths.reserve(lines.size());
                for (const auto& ln : lines) {
                    const auto m = measureUtf8(primary_face, ln, pixel_size);
                    max_line_w = std::max(max_line_w, m.width);
                    line_h = std::max(line_h, m.height);
                    ascent = std::max(ascent, m.ascent);
                    line_widths.push_back(m.width);
                }
                const int line_gap = std::max(3, pixel_size / 5);
                const int total_text_h = static_cast<int>(lines.size()) * line_h +
                    std::max(0, static_cast<int>(lines.size()) - 1) * line_gap;

                const int pad_x = is_callout
                    ? std::max(12, static_cast<int>(std::lround(16.0f * res_scale)))
                    : std::max(9, static_cast<int>(std::lround(11.0f * res_scale)));
                const int pad_y = is_callout
                    ? std::max(6, static_cast<int>(std::lround(9.0f * res_scale)))
                    : std::max(4, static_cast<int>(std::lround(5.0f * res_scale)));
                const int accent_w = (is_callout && tcmd.text_bg_enabled)
                    ? std::max(3, static_cast<int>(std::lround(4.0f * res_scale)))
                    : 0;
                const int radius = is_callout
                    ? std::max(5, static_cast<int>(std::lround(8.0f * res_scale)))
                    : std::max(4, static_cast<int>(std::lround(6.0f * res_scale)));

                const int pill_w = std::max(24, max_line_w + pad_x * 2 + accent_w);
                const int pill_h = std::max(20, total_text_h + pad_y * 2);

                const int margin = 4;
                local_sprite.create(pill_h + margin * 2, pill_w + margin * 2, CV_8UC4);
                local_sprite.setTo(cv::Scalar(0, 0, 0, 0));

                if (tcmd.text_bg_enabled && bg_alpha > 0.01f) {
                    fillRoundedRect(
                        local_sprite,
                        cv::Rect(margin, margin, pill_w, pill_h),
                        radius,
                        bg_r, bg_g, bg_b,
                        bg_alpha,
                        accent_w > 0 ? acc_rgb : nullptr,
                        accent_w,
                        tcmd.text_border_enabled ? border_rgb : nullptr,
                        (is_callout ? 0.50f : 0.65f) * alpha
                    );
                }

                int cur_y = margin + pad_y + ascent;
                for (size_t li = 0; li < lines.size(); ++li) {
                    const int text_x = margin + accent_w + pad_x + (max_line_w - line_widths[li]) / 2;
                    drawUtf8At(
                        local_sprite, primary_face, lines[li], pixel_size, text_x, cur_y,
                        fg_r, fg_g, fg_b, true, 10, 10, 12, alpha
                    );
                    cur_y += line_h + line_gap;
                }
                cached_sprite = insertSpriteLru(sprite_key, std::move(local_sprite));
            }

            const cv::Mat& sprite = *cached_sprite;

            if (std::abs(tcmd.rotation_deg) > 0.05f) {
                const float rad = std::abs(tcmd.rotation_deg) * 3.14159265358979323846f / 180.0f;
                const int rot_w = std::max(sprite.cols, static_cast<int>(std::ceil(
                    sprite.cols * std::cos(rad) + sprite.rows * std::sin(rad))) + 4);
                const int rot_h = std::max(sprite.rows, static_cast<int>(std::ceil(
                    sprite.cols * std::sin(rad) + sprite.rows * std::cos(rad))) + 4);
                cv::Mat rot_mat = cv::getRotationMatrix2D(
                    cv::Point2f(sprite.cols * 0.5f, sprite.rows * 0.5f),
                    -static_cast<double>(tcmd.rotation_deg),
                    1.0
                );
                rot_mat.at<double>(0, 2) += (rot_w - sprite.cols) * 0.5;
                rot_mat.at<double>(1, 2) += (rot_h - sprite.rows) * 0.5;
                cv::Mat rotated;
                cv::warpAffine(
                    sprite, rotated, rot_mat, cv::Size(rot_w, rot_h),
                    cv::INTER_LINEAR, cv::BORDER_CONSTANT, cv::Scalar(0, 0, 0, 0)
                );
                const int dx = anchor_x - rot_w / 2;
                const int dy = anchor_y - rot_h / 2;
                blendSprite(canvas_rgba, rotated, dx, dy);
            } else {
                const int dx = std::clamp(anchor_x - sprite.cols / 2, 4, std::max(4, target_w - sprite.cols - 4));
                const int dy = std::clamp(anchor_y - sprite.rows / 2, 4, std::max(4, target_h - sprite.rows - 4));
                blendSprite(canvas_rgba, sprite, dx, dy);
            }
        }
    }

private:
    struct Metrics {
        int width = 0;
        int height = 0;
        int ascent = 0;
    };

    static std::vector<std::string> splitLines(const std::string& s) {
        std::vector<std::string> out;
        std::string cur;
        for (char ch : s) {
            if (ch == '\r') continue;
            if (ch == '\n') {
                out.push_back(cur);
                cur.clear();
            } else {
                cur.push_back(ch);
            }
        }
        out.push_back(cur);
        return out;
    }

    static std::vector<uint32_t> decodeUtf8(const std::string& s) {
        std::vector<uint32_t> cps;
        const size_t n = s.size();
        size_t i = 0;
        while (i < n) {
            const uint8_t b0 = static_cast<uint8_t>(s[i]);
            if (b0 < 0x80) {
                cps.push_back(b0);
                ++i;
            } else if ((b0 & 0xE0) == 0xC0 && i + 1 < n) {
                const uint32_t cp = ((b0 & 0x1F) << 6) | (static_cast<uint8_t>(s[i + 1]) & 0x3F);
                cps.push_back(cp);
                i += 2;
            } else if ((b0 & 0xF0) == 0xE0 && i + 2 < n) {
                const uint32_t cp = ((b0 & 0x0F) << 12) |
                    ((static_cast<uint8_t>(s[i + 1]) & 0x3F) << 6) |
                    (static_cast<uint8_t>(s[i + 2]) & 0x3F);
                cps.push_back(cp);
                i += 3;
            } else if ((b0 & 0xF8) == 0xF0 && i + 3 < n) {
                const uint32_t cp = ((b0 & 0x07) << 18) |
                    ((static_cast<uint8_t>(s[i + 1]) & 0x3F) << 12) |
                    ((static_cast<uint8_t>(s[i + 2]) & 0x3F) << 6) |
                    (static_cast<uint8_t>(s[i + 3]) & 0x3F);
                cps.push_back(cp);
                i += 4;
            } else {
                cps.push_back('?');
                ++i;
            }
        }
        return cps;
    }

    FT_Face selectFaceForCodepoint(FT_Face primary, uint32_t cp) const noexcept {
        if (primary && FT_Get_Char_Index(primary, static_cast<FT_ULong>(cp)) != 0) {
            return primary;
        }
        if (face_cjk_ && FT_Get_Char_Index(face_cjk_, static_cast<FT_ULong>(cp)) != 0) {
            return face_cjk_;
        }
        return primary ? primary : face_cjk_;
    }

    Metrics measureUtf8(FT_Face primary, const std::string& text, int pixel_size) const noexcept {
        Metrics m;
        const int sz = std::max(10, pixel_size);
        if (!primary && !face_cjk_) {
            m.width = static_cast<int>(text.size()) * (sz * 6 / 10);
            m.ascent = static_cast<int>(std::lround(sz * 0.78));
            m.height = sz;
            return m;
        }
        int max_top = 0;
        int max_below = 0;
        for (uint32_t cp : decodeUtf8(text)) {
            FT_Face f = selectFaceForCodepoint(primary, cp);
            if (!f) continue;
            FT_Set_Pixel_Sizes(f, 0, static_cast<FT_UInt>(sz));
            if (FT_Load_Char(f, static_cast<FT_ULong>(cp), FT_LOAD_DEFAULT) == 0) {
                const FT_GlyphSlot slot = f->glyph;
                m.width += static_cast<int>(slot->advance.x >> 6);
                const int top = static_cast<int>(slot->metrics.horiBearingY >> 6);
                const int h = static_cast<int>(slot->metrics.height >> 6);
                max_top = std::max(max_top, top);
                max_below = std::max(max_below, std::max(0, h - top));
            }
        }
        m.ascent = max_top > 0 ? max_top : static_cast<int>(std::lround(sz * 0.75));
        m.height = std::max(sz, m.ascent + max_below);
        return m;
    }

    void drawUtf8At(
        cv::Mat& canvas_rgba,
        FT_Face primary,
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
        float alpha_mul
    ) const {
        if (canvas_rgba.empty() || text.empty()) return;
        const int sz = std::max(10, pixel_size);
        if (!primary && !face_cjk_) {
            const double scale = std::max(0.45, static_cast<double>(sz) / 28.0);
            const int thick = std::max(1, static_cast<int>(std::lround(scale * 1.8)));
            if (drop_shadow) {
                cv::putText(canvas_rgba, text, cv::Point(start_x + 2, baseline_y + 2),
                    cv::FONT_HERSHEY_DUPLEX, scale, cv::Scalar(sh_r, sh_g, sh_b, 200), thick, cv::LINE_AA);
            }
            cv::putText(canvas_rgba, text, cv::Point(start_x, baseline_y),
                cv::FONT_HERSHEY_DUPLEX, scale,
                cv::Scalar(fg_r, fg_g, fg_b, static_cast<int>(alpha_mul * 255.0f)), thick, cv::LINE_AA);
            return;
        }

        const auto cps = decodeUtf8(text);
        auto drawPass = [&](int ox, int oy, uint8_t r, uint8_t g, uint8_t b, float a_mul) {
            int pen_x = start_x + ox;
            for (uint32_t cp : cps) {
                FT_Face f = selectFaceForCodepoint(primary, cp);
                if (!f) continue;
                FT_Set_Pixel_Sizes(f, 0, static_cast<FT_UInt>(sz));
                if (FT_Load_Char(f, static_cast<FT_ULong>(cp), FT_LOAD_RENDER) != 0) continue;
                const FT_GlyphSlot slot = f->glyph;
                const FT_Bitmap& bmp = slot->bitmap;
                const int gx = pen_x + slot->bitmap_left;
                const int gy = baseline_y + oy - slot->bitmap_top;

                for (unsigned int row = 0; row < bmp.rows; ++row) {
                    const int py = gy + static_cast<int>(row);
                    if (py < 0 || py >= canvas_rgba.rows) continue;
                    uint8_t* drow = canvas_rgba.ptr<uint8_t>(py);
                    const uint8_t* srow = bmp.buffer + static_cast<size_t>(row) * static_cast<size_t>(bmp.pitch);
                    for (unsigned int col = 0; col < bmp.width; ++col) {
                        const int px = gx + static_cast<int>(col);
                        if (px < 0 || px >= canvas_rgba.cols) continue;
                        const float sa = (static_cast<float>(srow[col]) / 255.0f) * a_mul;
                        if (sa <= 0.002f) continue;
                        const int di = px * 4;
                        const float da = static_cast<float>(drow[di + 3]) / 255.0f;
                        const float out_a = sa + da * (1.0f - sa);
                        if (out_a <= 0.001f) continue;
                        const float sr = static_cast<float>(r) / 255.0f;
                        const float sg = static_cast<float>(g) / 255.0f;
                        const float sb = static_cast<float>(b) / 255.0f;
                        const float dr = static_cast<float>(drow[di + 0]) / 255.0f;
                        const float dg = static_cast<float>(drow[di + 1]) / 255.0f;
                        const float db = static_cast<float>(drow[di + 2]) / 255.0f;
                        drow[di + 0] = static_cast<uint8_t>(std::clamp(std::lround(((sr * sa + dr * da * (1.0f - sa)) / out_a) * 255.0f), 0L, 255L));
                        drow[di + 1] = static_cast<uint8_t>(std::clamp(std::lround(((sg * sa + dg * da * (1.0f - sa)) / out_a) * 255.0f), 0L, 255L));
                        drow[di + 2] = static_cast<uint8_t>(std::clamp(std::lround(((sb * sa + db * da * (1.0f - sa)) / out_a) * 255.0f), 0L, 255L));
                        drow[di + 3] = static_cast<uint8_t>(std::clamp(std::lround(out_a * 255.0f), 0L, 255L));
                    }
                }
                pen_x += static_cast<int>(slot->advance.x >> 6);
            }
        };

        if (drop_shadow) {
            drawPass(2, 2, sh_r, sh_g, sh_b, alpha_mul * 0.75f);
        }
        drawPass(0, 0, fg_r, fg_g, fg_b, alpha_mul);
    }

    static void fillRoundedRect(
        cv::Mat& canvas_rgba,
        cv::Rect rect,
        int radius,
        uint8_t r,
        uint8_t g,
        uint8_t b,
        float fill_alpha,
        const uint8_t* left_accent_rgb,
        int left_accent_w,
        const uint8_t* border_rgb,
        float border_alpha
    ) {
        const int x0 = std::max(0, rect.x);
        const int y0 = std::max(0, rect.y);
        const int x1 = std::min(canvas_rgba.cols, rect.x + rect.width);
        const int y1 = std::min(canvas_rgba.rows, rect.y + rect.height);
        if (x0 >= x1 || y0 >= y1) return;

        const int w = x1 - x0;
        const int h = y1 - y0;
        const int rad = std::clamp(radius, 0, std::min(w, h) / 2);

        cv::Mat mask(h, w, CV_8UC1, cv::Scalar(0));
        if (rad <= 0) {
            mask.setTo(255);
        } else {
            cv::rectangle(mask, cv::Rect(rad, 0, w - 2 * rad, h), cv::Scalar(255), cv::FILLED);
            cv::rectangle(mask, cv::Rect(0, rad, w, h - 2 * rad), cv::Scalar(255), cv::FILLED);
            cv::circle(mask, cv::Point(rad, rad), rad, cv::Scalar(255), cv::FILLED, cv::LINE_AA);
            cv::circle(mask, cv::Point(w - rad - 1, rad), rad, cv::Scalar(255), cv::FILLED, cv::LINE_AA);
            cv::circle(mask, cv::Point(rad, h - rad - 1), rad, cv::Scalar(255), cv::FILLED, cv::LINE_AA);
            cv::circle(mask, cv::Point(w - rad - 1, h - rad - 1), rad, cv::Scalar(255), cv::FILLED, cv::LINE_AA);
        }

        for (int y = 0; y < h; ++y) {
            const uint8_t* mrow = mask.ptr<uint8_t>(y);
            uint8_t* drow = canvas_rgba.ptr<uint8_t>(y0 + y);
            for (int x = 0; x < w; ++x) {
                const float ma = static_cast<float>(mrow[x]) / 255.0f;
                if (ma <= 0.002f) continue;
                const bool in_acc = (left_accent_rgb != nullptr && x < left_accent_w);
                const uint8_t cr = in_acc ? left_accent_rgb[0] : r;
                const uint8_t cg = in_acc ? left_accent_rgb[1] : g;
                const uint8_t cb = in_acc ? left_accent_rgb[2] : b;
                const float sa = ma * (in_acc ? std::min(1.0f, fill_alpha + 0.14f) : fill_alpha);
                const int di = (x0 + x) * 4;
                drow[di + 0] = cr;
                drow[di + 1] = cg;
                drow[di + 2] = cb;
                drow[di + 3] = static_cast<uint8_t>(std::clamp(std::lround(sa * 255.0f), 0L, 255L));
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

    static void blendSprite(cv::Mat& dst, const cv::Mat& src, int dst_x, int dst_y) {
        const int x0 = std::max(0, dst_x);
        const int y0 = std::max(0, dst_y);
        const int x1 = std::min(dst.cols, dst_x + src.cols);
        const int y1 = std::min(dst.rows, dst_y + src.rows);
        if (x0 >= x1 || y0 >= y1) return;
        for (int y = y0; y < y1; ++y) {
            const uint8_t* srow = src.ptr<uint8_t>(y - dst_y);
            uint8_t* drow = dst.ptr<uint8_t>(y);
            for (int x = x0; x < x1; ++x) {
                const int si = (x - dst_x) * 4;
                const float sa = static_cast<float>(srow[si + 3]) / 255.0f;
                if (sa <= 0.002f) continue;
                const int di = x * 4;
                const float da = static_cast<float>(drow[di + 3]) / 255.0f;
                const float out_a = sa + da * (1.0f - sa);
                if (out_a <= 0.001f) continue;
                for (int c = 0; c < 3; ++c) {
                    const float sc = static_cast<float>(srow[si + c]) / 255.0f;
                    const float dc = static_cast<float>(drow[di + c]) / 255.0f;
                    drow[di + c] = static_cast<uint8_t>(std::clamp(
                        std::lround(((sc * sa + dc * da * (1.0f - sa)) / out_a) * 255.0f), 0L, 255L
                    ));
                }
                drow[di + 3] = static_cast<uint8_t>(std::clamp(std::lround(out_a * 255.0f), 0L, 255L));
            }
        }
    }

    static constexpr size_t kMaxSpriteCacheEntries = 64;

    struct SpriteLruEntry {
        cv::Mat rgba;
        std::list<std::string>::iterator lru_it;
    };

    static std::string buildSpriteCacheKey(
        const std::string& text,
        int pixel_size,
        bool bold,
        bool is_callout,
        bool bg_enabled,
        bool border_enabled,
        uint8_t fg_r, uint8_t fg_g, uint8_t fg_b,
        uint8_t bg_r, uint8_t bg_g, uint8_t bg_b,
        uint8_t bg_a,
        uint8_t acc_r, uint8_t acc_g, uint8_t acc_b,
        uint8_t alpha_b
    ) {
        std::string key;
        key.reserve(text.size() + 48);
        key.append(text);
        key.push_back('|');
        char buf[64];
        const int n = std::snprintf(
            buf, sizeof(buf),
            "%d:%d:%d:%d:%d:%02X%02X%02X:%02X%02X%02X%02X:%02X%02X%02X:%02X",
            pixel_size, bold ? 1 : 0, is_callout ? 1 : 0,
            bg_enabled ? 1 : 0, border_enabled ? 1 : 0,
            fg_r, fg_g, fg_b, bg_r, bg_g, bg_b, bg_a,
            acc_r, acc_g, acc_b, alpha_b
        );
        if (n > 0) {
            key.append(buf, static_cast<size_t>(n));
        }
        return key;
    }

    const cv::Mat* lookupSpriteLru(const std::string& key) {
        auto it = sprite_lru_map_.find(key);
        if (it == sprite_lru_map_.end()) {
            return nullptr;
        }
        sprite_lru_order_.splice(sprite_lru_order_.begin(), sprite_lru_order_, it->second.lru_it);
        return &it->second.rgba;
    }

    const cv::Mat* insertSpriteLru(const std::string& key, cv::Mat&& sprite) {
        auto it = sprite_lru_map_.find(key);
        if (it != sprite_lru_map_.end()) {
            it->second.rgba = std::move(sprite);
            sprite_lru_order_.splice(sprite_lru_order_.begin(), sprite_lru_order_, it->second.lru_it);
            return &it->second.rgba;
        }
        while (sprite_lru_map_.size() >= kMaxSpriteCacheEntries && !sprite_lru_order_.empty()) {
            const std::string& victim = sprite_lru_order_.back();
            sprite_lru_map_.erase(victim);
            sprite_lru_order_.pop_back();
        }
        sprite_lru_order_.push_front(key);
        auto [ins_it, _] = sprite_lru_map_.emplace(
            key,
            SpriteLruEntry{std::move(sprite), sprite_lru_order_.begin()}
        );
        return &ins_it->second.rgba;
    }

    bool init_attempted_ = false;
    FT_Library lib_ = nullptr;
    FT_Face face_bold_ = nullptr;
    FT_Face face_regular_ = nullptr;
    FT_Face face_cjk_ = nullptr;

    std::list<std::string> sprite_lru_order_;
    std::unordered_map<std::string, SpriteLruEntry> sprite_lru_map_;
};

} // namespace replaylark::render
