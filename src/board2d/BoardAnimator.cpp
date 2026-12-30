#include "board2d/BoardAnimator.hpp"

#include <ft2build.h>
#include FT_FREETYPE_H

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <unordered_map>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace replaylark::board2d {

namespace {

constexpr double kPi = 3.14159265358979323846;

cv::Scalar parseHexBgra(const std::string& hex, uint8_t alpha = 255) noexcept {
    if (hex.size() < 7 || hex[0] != '#') {
        return cv::Scalar(138, 29, 51, alpha); // Indigo fallback in BGRA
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
    return cv::Scalar(b, g, r, alpha);
}

cv::Point toCvPt(Vec2 p) noexcept {
    return cv::Point(
        static_cast<int>(std::lround(p.x)),
        static_cast<int>(std::lround(p.y))
    );
}

void drawDashedPolyline(
    cv::Mat& img,
    const std::vector<Vec2>& pts,
    const cv::Scalar& color,
    int thickness,
    float dash_len_px,
    float gap_len_px
) {
    if (pts.size() < 2) {
        return;
    }
    const float cycle = std::max(2.0f, dash_len_px + gap_len_px);
    float dist_acc = 0.0f;
    for (size_t i = 0; i + 1 < pts.size(); ++i) {
        const Vec2 a = pts[i];
        const Vec2 b = pts[i + 1];
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float seg_len = std::hypot(dx, dy);
        if (seg_len < 0.5f) {
            continue;
        }
        const float ux = dx / seg_len;
        const float uy = dy / seg_len;
        float pos = 0.0f;
        while (pos < seg_len) {
            const float phase = std::fmod(dist_acc, cycle);
            if (phase < dash_len_px) {
                const float draw_len = std::min(dash_len_px - phase, seg_len - pos);
                const Vec2 p0{a.x + ux * pos, a.y + uy * pos};
                const Vec2 p1{a.x + ux * (pos + draw_len), a.y + uy * (pos + draw_len)};
                cv::line(img, toCvPt(p0), toCvPt(p1), color, thickness, cv::LINE_AA);
                pos += draw_len;
                dist_acc += draw_len;
            } else {
                const float skip_len = std::min(cycle - phase, seg_len - pos);
                pos += skip_len;
                dist_acc += skip_len;
            }
        }
    }
}

// Thread-safe FreeType typography helper for broadcast-grade 2D board rendering.
class BoardFontRenderer {
public:
    static BoardFontRenderer& instance() {
        static BoardFontRenderer inst;
        return inst;
    }

    struct TextMetrics {
        int width = 0;
        int height = 0;
        int ascent = 0;
        int descent = 0;
    };

    TextMetrics measure(const std::string& utf8_text, int pixel_size) {
        std::lock_guard<std::mutex> lock(mutex_);
        ensureInitialized();
        TextMetrics m;
        if (face_ == nullptr || utf8_text.empty()) {
            return m;
        }
        const int sz = std::max(8, pixel_size);
        FT_Set_Pixel_Sizes(face_, 0, static_cast<FT_UInt>(sz));
        const auto cps = decodeUtf8(utf8_text);
        int max_top = 0;
        int max_below = 0;
        for (uint32_t cp : cps) {
            if (FT_Load_Char(face_, static_cast<FT_ULong>(cp), FT_LOAD_DEFAULT) == 0) {
                const FT_GlyphSlot slot = face_->glyph;
                m.width += static_cast<int>(slot->advance.x >> 6);
                const int top = static_cast<int>(slot->metrics.horiBearingY >> 6);
                const int h = static_cast<int>(slot->metrics.height >> 6);
                const int below = std::max(0, h - top);
                max_top = std::max(max_top, top);
                max_below = std::max(max_below, below);
            }
        }
        m.ascent = max_top > 0 ? max_top : static_cast<int>(std::lround(sz * 0.72));
        m.descent = max_below;
        m.height = m.ascent + m.descent;
        return m;
    }

    bool drawBgra(
        cv::Mat& bgra,
        const std::string& utf8_text,
        int pixel_size,
        int start_x,
        int baseline_y,
        const cv::Scalar& color_bgra,
        bool drop_shadow = false
    ) {
        std::lock_guard<std::mutex> lock(mutex_);
        ensureInitialized();
        if (face_ == nullptr || bgra.empty() || utf8_text.empty()) {
            return false;
        }
        const int sz = std::max(8, pixel_size);
        FT_Set_Pixel_Sizes(face_, 0, static_cast<FT_UInt>(sz));
        const auto cps = decodeUtf8(utf8_text);

        auto renderPass = [&](int ox, int oy, uint8_t b, uint8_t g, uint8_t r, float alpha_mul) {
            int pen_x = start_x + ox;
            for (uint32_t cp : cps) {
                if (FT_Load_Char(face_, static_cast<FT_ULong>(cp), FT_LOAD_RENDER) != 0) {
                    continue;
                }
                const FT_GlyphSlot slot = face_->glyph;
                const FT_Bitmap& bmp = slot->bitmap;
                const int gx = pen_x + slot->bitmap_left;
                const int gy = baseline_y + oy - slot->bitmap_top;

                for (unsigned int row = 0; row < bmp.rows; ++row) {
                    const int py = gy + static_cast<int>(row);
                    if (py < 0 || py >= bgra.rows) {
                        continue;
                    }
                    uint8_t* drow = bgra.ptr<uint8_t>(py);
                    const uint8_t* srow = bmp.buffer + static_cast<size_t>(row) * static_cast<size_t>(bmp.pitch);
                    for (unsigned int col = 0; col < bmp.width; ++col) {
                        const int px = gx + static_cast<int>(col);
                        if (px < 0 || px >= bgra.cols) {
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
                            static_cast<float>(b) / 255.0f,
                            static_cast<float>(g) / 255.0f,
                            static_cast<float>(r) / 255.0f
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

        const float base_a = std::clamp(static_cast<float>(color_bgra[3]) / 255.0f, 0.0f, 1.0f);
        if (drop_shadow) {
            const int sh = std::max(1, sz / 16);
            renderPass(sh, sh, 12, 12, 14, 0.72f * base_a);
        }
        renderPass(
            0,
            0,
            static_cast<uint8_t>(std::clamp(std::lround(color_bgra[0]), 0L, 255L)),
            static_cast<uint8_t>(std::clamp(std::lround(color_bgra[1]), 0L, 255L)),
            static_cast<uint8_t>(std::clamp(std::lround(color_bgra[2]), 0L, 255L)),
            base_a
        );
        return true;
    }

private:
    BoardFontRenderer() = default;
    ~BoardFontRenderer() noexcept {
        if (face_ != nullptr) {
            FT_Done_Face(face_);
            face_ = nullptr;
        }
        if (lib_ != nullptr) {
            FT_Done_FreeType(lib_);
            lib_ = nullptr;
        }
    }

    static std::vector<uint32_t> decodeUtf8(const std::string& s) {
        std::vector<uint32_t> out;
        out.reserve(s.size());
        size_t i = 0;
        while (i < s.size()) {
            const uint8_t c = static_cast<uint8_t>(s[i]);
            if (c < 0x80) {
                out.push_back(c);
                ++i;
            } else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
                uint32_t cp = ((c & 0x1Fu) << 6) | (static_cast<uint8_t>(s[i + 1]) & 0x3Fu);
                out.push_back(cp);
                i += 2;
            } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
                uint32_t cp = ((c & 0x0Fu) << 12) |
                              ((static_cast<uint8_t>(s[i + 1]) & 0x3Fu) << 6) |
                              (static_cast<uint8_t>(s[i + 2]) & 0x3Fu);
                out.push_back(cp);
                i += 3;
            } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
                uint32_t cp = ((c & 0x07u) << 18) |
                              ((static_cast<uint8_t>(s[i + 1]) & 0x3Fu) << 12) |
                              ((static_cast<uint8_t>(s[i + 2]) & 0x3Fu) << 6) |
                              (static_cast<uint8_t>(s[i + 3]) & 0x3Fu);
                out.push_back(cp);
                i += 4;
            } else {
                ++i;
            }
        }
        return out;
    }

    void ensureInitialized() noexcept {
        if (attempted_) {
            return;
        }
        attempted_ = true;
        if (FT_Init_FreeType(&lib_) != 0) {
            lib_ = nullptr;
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

        std::error_code ec;
        for (const auto& p : candidates) {
            if (!std::filesystem::exists(p, ec) || ec) {
                continue;
            }
            const std::string utf8_p = p.string();
            if (FT_New_Face(lib_, utf8_p.c_str(), 0, &face_) == 0) {
                return;
            }
            face_ = nullptr;
        }
    }

    std::mutex mutex_;
    bool attempted_ = false;
    FT_Library lib_ = nullptr;
    FT_Face face_ = nullptr;
};

void fillRoundedRectBgra(
    cv::Mat& img,
    cv::Rect r,
    int radius,
    const cv::Scalar& fill_bgra,
    const cv::Scalar* border_bgra = nullptr,
    int border_thickness = 1
) {
    if (r.width <= 0 || r.height <= 0) {
        return;
    }
    const int rad = std::clamp(radius, 0, std::min(r.width, r.height) / 2);
    const int x0 = std::max(0, r.x);
    const int y0 = std::max(0, r.y);
    const int x1 = std::min(img.cols, r.x + r.width);
    const int y1 = std::min(img.rows, r.y + r.height);
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    cv::Mat mask(y1 - y0, x1 - x0, CV_8UC1, cv::Scalar(0));
    const int rw = x1 - x0;
    const int rh = y1 - y0;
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

    const float base_a = std::clamp(static_cast<float>(fill_bgra[3]) / 255.0f, 0.0f, 1.0f);
    for (int y = 0; y < rh; ++y) {
        const uint8_t* mrow = mask.ptr<uint8_t>(y);
        uint8_t* drow = img.ptr<uint8_t>(y0 + y);
        for (int x = 0; x < rw; ++x) {
            const float sa = (static_cast<float>(mrow[x]) / 255.0f) * base_a;
            if (sa <= 0.001f) {
                continue;
            }
            const int dx = (x0 + x) * 4;
            for (int c = 0; c < 3; ++c) {
                const float dc = static_cast<float>(drow[dx + c]);
                const float sc = static_cast<float>(fill_bgra[c]);
                drow[dx + c] = static_cast<uint8_t>(std::clamp(std::lround(sc * sa + dc * (1.0f - sa)), 0L, 255L));
            }
            drow[dx + 3] = 255;
        }
    }

    if (border_bgra != nullptr && border_thickness > 0) {
        std::vector<std::vector<cv::Point>> contours;
        cv::findContours(mask, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_NONE);
        for (auto& pts : contours) {
            for (auto& pt : pts) {
                pt.x += x0;
                pt.y += y0;
            }
        }
        cv::polylines(img, contours, true, *border_bgra, border_thickness, cv::LINE_AA);
    }
}

void drawArrowHead(
    cv::Mat& img,
    Vec2 tail_dir_from,
    Vec2 tip,
    const cv::Scalar& color,
    float head_len_px
) {
    const float dx = tip.x - tail_dir_from.x;
    const float dy = tip.y - tail_dir_from.y;
    const float len = std::hypot(dx, dy);
    if (len < 1.0f) {
        return;
    }
    const float ux = dx / len;
    const float uy = dy / len;
    const float px = -uy;
    const float py = ux;

    const float half_w = head_len_px * 0.48f;
    const Vec2 base{tip.x - ux * head_len_px, tip.y - uy * head_len_px};
    const std::vector<cv::Point> tri = {
        toCvPt(tip),
        toCvPt(Vec2{base.x + px * half_w, base.y + py * half_w}),
        toCvPt(Vec2{base.x - px * half_w, base.y - py * half_w})
    };
    cv::fillConvexPoly(img, tri, color, cv::LINE_AA);
    cv::polylines(img, tri, true, cv::Scalar(18, 16, 15, 220), 1, cv::LINE_AA);
}

void drawPitchMarkingsCv(cv::Mat& img, const BoardPitchRect& rect, PitchMode mode) {
    const float L = rect.pitch_length_m;
    const float W = rect.pitch_width_m;
    const cv::Scalar line_col(242, 245, 242, 255); // Crisp pitch white (BGRA)
    const int lw = std::max(1, static_cast<int>(std::lround(std::min(rect.w, rect.h) * 0.0035f)));

    auto lineM = [&](Vec2 a_m, Vec2 b_m) {
        cv::line(img, toCvPt(rect.pitchToPixel(a_m)), toCvPt(rect.pitchToPixel(b_m)), line_col, lw, cv::LINE_AA);
    };
    auto rectM = [&](float x0, float y0, float x1, float y1) {
        lineM({x0, y0}, {x1, y0});
        lineM({x1, y0}, {x1, y1});
        lineM({x1, y1}, {x0, y1});
        lineM({x0, y1}, {x0, y0});
    };
    auto circleM = [&](Vec2 center_m, float radius_m, bool filled = false) {
        const cv::Point c = toCvPt(rect.pitchToPixel(center_m));
        const int r = std::max(2, static_cast<int>(std::lround(rect.metersToPixels(radius_m))));
        cv::circle(img, c, r, line_col, filled ? cv::FILLED : lw, cv::LINE_AA);
    };
    auto arcM = [&](Vec2 center_m, float radius_m, double start_rad, double end_rad, int segs = 28) {
        std::vector<cv::Point> pts;
        pts.reserve(static_cast<size_t>(segs) + 1u);
        for (int i = 0; i <= segs; ++i) {
            const double ang = start_rad + (end_rad - start_rad) * (static_cast<double>(i) / static_cast<double>(segs));
            const float px = center_m.x + static_cast<float>(std::cos(ang)) * radius_m;
            const float py = center_m.y + static_cast<float>(std::sin(ang)) * radius_m;
            pts.push_back(toCvPt(rect.pitchToPixel({px, py})));
        }
        cv::polylines(img, pts, false, line_col, lw, cv::LINE_AA);
    };

    // Subtle alternating mowed turf stripes (domain canvas colors).
    const int stripe_count = (mode == PitchMode::HalfPitch) ? 6 : 10;
    const cv::Scalar grass_a(58, 126, 46, 255); // BGRA rich pitch green
    const cv::Scalar grass_b(51, 114, 40, 255);
    for (int i = 0; i < stripe_count; ++i) {
        const float x0 = (static_cast<float>(i) / static_cast<float>(stripe_count)) * L;
        const float x1 = (static_cast<float>(i + 1) / static_cast<float>(stripe_count)) * L;
        const Vec2 p0 = rect.pitchToPixel({x0, 0.0f});
        const Vec2 p1 = rect.pitchToPixel({x1, W});
        const int rx0 = static_cast<int>(std::floor(std::min(p0.x, p1.x)));
        const int ry0 = static_cast<int>(std::floor(std::min(p0.y, p1.y)));
        const int rx1 = static_cast<int>(std::ceil(std::max(p0.x, p1.x)));
        const int ry1 = static_cast<int>(std::ceil(std::max(p0.y, p1.y)));
        cv::rectangle(img, cv::Point(rx0, ry0), cv::Point(rx1, ry1), (i % 2 == 0) ? grass_a : grass_b, cv::FILLED);
    }

    // Outer boundary.
    rectM(0.0f, 0.0f, L, W);

    if (mode == PitchMode::HalfPitch) {
        // Half-pitch: attacking goal on right (x = L), halfway line on left (x = 0).
        const float pa_d = 16.5f;
        const float pa_w = 40.32f;
        const float ga_d = 5.5f;
        const float ga_w = 18.32f;
        const float goal_w = 7.32f;
        const float p_spot = 11.0f;
        const float cy = W * 0.5f;

        rectM(L - pa_d, cy - pa_w * 0.5f, L, cy + pa_w * 0.5f);
        rectM(L - ga_d, cy - ga_w * 0.5f, L, cy + ga_w * 0.5f);
        circleM({L - p_spot, cy}, 0.35f, true);

        // FIFA 9.15 m penalty D-arc outside right 18-yard box (strictly x <= L - pa_d).
        const double d_alpha = std::acos(static_cast<double>(pa_d - p_spot) / 9.15);
        arcM({L - p_spot, cy}, 9.15f, kPi - d_alpha, kPi + d_alpha, 28);

        // FIFA 1.0 m corner quarter-arcs on goal-line corners (and halfway touchline corners for visual parity).
        arcM({L, 0.0f}, 1.0f, kPi * 0.5, kPi, 16);
        arcM({L, W}, 1.0f, kPi, kPi * 1.5, 16);

        // Half center circle at x = 0.
        arcM({0.0f, cy}, 9.15f, -kPi * 0.5, kPi * 0.5, 32);

        // Goal frame on right.
        rectM(L, cy - goal_w * 0.5f, L + 1.8f, cy + goal_w * 0.5f);
        return;
    }

    // Full pitch variants (Full11v11, Futsal, MiniSoccer).
    const float cy = W * 0.5f;
    const float cx = L * 0.5f;
    lineM({cx, 0.0f}, {cx, W});

    const float cc_r = (mode == PitchMode::Futsal) ? 3.0f
                     : (mode == PitchMode::MiniSoccer) ? 6.0f
                     : 9.15f;
    circleM({cx, cy}, cc_r, false);
    circleM({cx, cy}, std::max(0.25f, L * 0.0035f), true);

    const float pa_d = (mode == PitchMode::Futsal) ? 6.0f
                     : (mode == PitchMode::MiniSoccer) ? 10.0f
                     : 16.5f;
    const float pa_w = (mode == PitchMode::Futsal) ? 12.0f
                     : (mode == PitchMode::MiniSoccer) ? 22.0f
                     : 40.32f;
    const float ga_d = (mode == PitchMode::Futsal) ? 0.0f
                     : (mode == PitchMode::MiniSoccer) ? 3.5f
                     : 5.5f;
    const float ga_w = (mode == PitchMode::Futsal) ? 0.0f
                     : (mode == PitchMode::MiniSoccer) ? 10.0f
                     : 18.32f;
    const float p_spot = (mode == PitchMode::Futsal) ? 6.0f
                       : (mode == PitchMode::MiniSoccer) ? 8.0f
                       : 11.0f;
    const float goal_w = (mode == PitchMode::Futsal) ? 3.0f
                       : (mode == PitchMode::MiniSoccer) ? 5.0f
                       : 7.32f;

    // Left & right penalty areas.
    rectM(0.0f, cy - pa_w * 0.5f, pa_d, cy + pa_w * 0.5f);
    rectM(L - pa_d, cy - pa_w * 0.5f, L, cy + pa_w * 0.5f);

    if (ga_d > 0.0f && ga_w > 0.0f) {
        rectM(0.0f, cy - ga_w * 0.5f, ga_d, cy + ga_w * 0.5f);
        rectM(L - ga_d, cy - ga_w * 0.5f, L, cy + ga_w * 0.5f);
    }

    // Penalty spots.
    circleM({p_spot, cy}, std::max(0.22f, L * 0.003f), true);
    circleM({L - p_spot, cy}, std::max(0.22f, L * 0.003f), true);

    // FIFA 9.15 m penalty D-arcs (clipped strictly outside pa_d) and 1.0 m corner quarter-arcs.
    if (mode == PitchMode::Full11v11) {
        const double d_alpha = std::acos(static_cast<double>(pa_d - p_spot) / 9.15);
        arcM({p_spot, cy}, 9.15f, -d_alpha, d_alpha, 28);
        arcM({L - p_spot, cy}, 9.15f, kPi - d_alpha, kPi + d_alpha, 28);

        // Four 1.0 m corner quarter-arcs.
        arcM({0.0f, 0.0f}, 1.0f, 0.0, kPi * 0.5, 16);
        arcM({L, 0.0f}, 1.0f, kPi * 0.5, kPi, 16);
        arcM({L, W}, 1.0f, kPi, kPi * 1.5, 16);
        arcM({0.0f, W}, 1.0f, kPi * 1.5, kPi * 2.0, 16);
    }

    // Subtle goal frames outside touchline.
    const float gd = std::max(1.0f, L * 0.018f);
    rectM(-gd, cy - goal_w * 0.5f, 0.0f, cy + goal_w * 0.5f);
    rectM(L, cy - goal_w * 0.5f, L + gd, cy + goal_w * 0.5f);
}

} // namespace

Vec2 BoardPitchRect::pitchToPixel(Vec2 pitch_m) const noexcept {
    const float u = pitch_m.x / std::max(0.001f, pitch_length_m);
    const float v = pitch_m.y / std::max(0.001f, pitch_width_m);
    if (orientation == PitchOrientation::Vertical) {
        return Vec2{
            x + v * w,
            y + (1.0f - u) * h
        };
    }
    return Vec2{
        x + u * w,
        y + v * h
    };
}

Vec2 BoardPitchRect::pixelToPitch(Vec2 pixel_pos) const noexcept {
    const float nx = (pixel_pos.x - x) / std::max(1.0f, w);
    const float ny = (pixel_pos.y - y) / std::max(1.0f, h);
    if (orientation == PitchOrientation::Vertical) {
        return Vec2{
            (1.0f - ny) * pitch_length_m,
            nx * pitch_width_m
        };
    }
    return Vec2{
        nx * pitch_length_m,
        ny * pitch_width_m
    };
}

float BoardPitchRect::metersToPixels(float meters) const noexcept {
    if (orientation == PitchOrientation::Vertical) {
        return meters * (h / std::max(0.001f, pitch_length_m));
    }
    return meters * (w / std::max(0.001f, pitch_length_m));
}

Vec2 BoardAnimator::evaluateQuadraticBezier(Vec2 p0, Vec2 ctrl, Vec2 p1, float t) noexcept {
    const float u = std::clamp(t, 0.0f, 1.0f);
    const float inv = 1.0f - u;
    return Vec2{
        inv * inv * p0.x + 2.0f * inv * u * ctrl.x + u * u * p1.x,
        inv * inv * p0.y + 2.0f * inv * u * ctrl.y + u * u * p1.y
    };
}

BoardPitchRect BoardAnimator::computePitchRect(
    float canvas_x,
    float canvas_y,
    float canvas_w,
    float canvas_h,
    float pitch_length_m,
    float pitch_width_m,
    PitchOrientation orientation,
    float padding_px
) noexcept {
    const float usable_w = std::max(40.0f, canvas_w - padding_px * 2.0f);
    const float usable_h = std::max(40.0f, canvas_h - padding_px * 2.0f);

    const float aspect = (orientation == PitchOrientation::Vertical)
        ? (pitch_width_m / std::max(0.001f, pitch_length_m))
        : (pitch_length_m / std::max(0.001f, pitch_width_m));

    float pw = usable_w;
    float ph = pw / std::max(0.05f, aspect);
    if (ph > usable_h) {
        ph = usable_h;
        pw = ph * aspect;
    }

    BoardPitchRect r;
    r.x = canvas_x + (canvas_w - pw) * 0.5f;
    r.y = canvas_y + (canvas_h - ph) * 0.5f;
    r.w = pw;
    r.h = ph;
    r.pitch_length_m = pitch_length_m;
    r.pitch_width_m = pitch_width_m;
    r.orientation = orientation;
    return r;
}

BoardFrameState BoardAnimator::evaluateStep(const BoardDocument& doc, size_t step_index) {
    BoardFrameState st;
    st.pitch_mode = doc.pitch_mode;
    st.orientation = doc.orientation;
    st.pitch_length_m = doc.pitchLengthMeters();
    st.pitch_width_m = doc.pitchWidthMeters();
    st.home_color_hex = doc.home_color_hex;
    st.home_text_hex = doc.home_text_hex;
    st.away_color_hex = doc.away_color_hex;
    st.away_text_hex = doc.away_text_hex;

    if (doc.keyframes.empty()) {
        st.ball.x_m = st.pitch_length_m * 0.5f;
        st.ball.y_m = st.pitch_width_m * 0.5f;
        return st;
    }

    const size_t idx = std::min(step_index, doc.keyframes.size() - 1);
    const auto& kf = doc.keyframes[idx];
    st.ball = kf.ball;
    st.players = kf.players;
    st.annotations = kf.annotations;
    st.caption = kf.caption;
    st.active_step_index = idx;
    st.step_progress = 0.0f;
    return st;
}

BoardFrameState BoardAnimator::evaluateAt(const BoardDocument& doc, TimecodeMs time_ms) {
    if (doc.keyframes.empty()) {
        return evaluateStep(doc, 0);
    }
    if (doc.keyframes.size() == 1 || time_ms <= 0) {
        return evaluateStep(doc, 0);
    }

    const TimecodeMs total_ms = doc.totalDurationMs();
    const TimecodeMs clamped_ms = std::clamp<TimecodeMs>(time_ms, 0, total_ms);

    TimecodeMs cursor_ms = 0;
    size_t seg_idx = doc.keyframes.size() - 1;
    TimecodeMs seg_dur = std::clamp(
        doc.keyframes.back().duration_ms,
        BoardDocument::kMinStepDurationMs,
        BoardDocument::kMaxStepDurationMs
    );

    for (size_t i = 0; i < doc.keyframes.size(); ++i) {
        const TimecodeMs d = std::clamp(
            doc.keyframes[i].duration_ms,
            BoardDocument::kMinStepDurationMs,
            BoardDocument::kMaxStepDurationMs
        );
        if (clamped_ms < cursor_ms + d || i + 1 == doc.keyframes.size()) {
            seg_idx = i;
            seg_dur = d;
            break;
        }
        cursor_ms += d;
    }

    if (seg_idx + 1 >= doc.keyframes.size()) {
        BoardFrameState last_st = evaluateStep(doc, doc.keyframes.size() - 1);
        last_st.step_progress = 1.0f;
        return last_st;
    }

    const auto& kf_a = doc.keyframes[seg_idx];
    const auto& kf_b = doc.keyframes[seg_idx + 1];
    const float raw_t = std::clamp(
        static_cast<float>(clamped_ms - cursor_ms) / static_cast<float>(std::max<TimecodeMs>(1, seg_dur)),
        0.0f,
        1.0f
    );
    const float t = telestration::AnimationEvaluator::applyEasing(raw_t, kf_a.easing);

    BoardFrameState st;
    st.pitch_mode = doc.pitch_mode;
    st.orientation = doc.orientation;
    st.pitch_length_m = doc.pitchLengthMeters();
    st.pitch_width_m = doc.pitchWidthMeters();
    st.home_color_hex = doc.home_color_hex;
    st.home_text_hex = doc.home_text_hex;
    st.away_color_hex = doc.away_color_hex;
    st.away_text_hex = doc.away_text_hex;
    st.active_step_index = seg_idx;
    st.step_progress = raw_t;
    st.annotations = kf_a.annotations;
    st.caption = kf_a.caption;

    // Interpolate ball (quadratic Bezier if curve_ctrl is set on target or source, else linear).
    const Vec2 b0{kf_a.ball.x_m, kf_a.ball.y_m};
    const Vec2 b1{kf_b.ball.x_m, kf_b.ball.y_m};
    const std::optional<Vec2>& b_ctrl = kf_b.ball.curve_ctrl.has_value()
        ? kf_b.ball.curve_ctrl
        : kf_a.ball.curve_ctrl;
    const Vec2 b_pos = b_ctrl.has_value()
        ? evaluateQuadraticBezier(b0, *b_ctrl, b1, t)
        : Vec2{b0.x + (b1.x - b0.x) * t, b0.y + (b1.y - b0.y) * t};
    st.ball.x_m = b_pos.x;
    st.ball.y_m = b_pos.y;

    // Build lookup of destination players by token ID.
    std::unordered_map<std::string, const BoardPlayerToken*> next_map;
    next_map.reserve(kf_b.players.size());
    for (const auto& p : kf_b.players) {
        next_map[p.id] = &p;
    }

    st.players.reserve(kf_a.players.size());
    for (const auto& pa : kf_a.players) {
        BoardPlayerToken interp = pa;
        interp.curve_ctrl.reset();
        const auto it = next_map.find(pa.id);
        if (it != next_map.end()) {
            const BoardPlayerToken& pb = *it->second;
            const Vec2 p0{pa.x_m, pa.y_m};
            const Vec2 p1{pb.x_m, pb.y_m};
            const std::optional<Vec2>& ctrl = pb.curve_ctrl.has_value()
                ? pb.curve_ctrl
                : pa.curve_ctrl;
            const Vec2 pos = ctrl.has_value()
                ? evaluateQuadraticBezier(p0, *ctrl, p1, t)
                : Vec2{p0.x + (p1.x - p0.x) * t, p0.y + (p1.y - p0.y) * t};
            interp.x_m = pos.x;
            interp.y_m = pos.y;
        }
        st.players.push_back(std::move(interp));
    }

    return st;
}

Result<void> BoardAnimator::renderFrameToRgba(
    const BoardFrameState& state,
    int width,
    int height,
    std::vector<uint8_t>& out_rgba,
    bool show_caption
) {
    if (width <= 0 || height <= 0) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "BoardAnimator::renderFrameToRgba requires positive width and height"
        );
    }

    // Neutral dark studio canvas (#0F1012) in BGRA.
    cv::Mat bgra(height, width, CV_8UC4, cv::Scalar(18, 16, 15, 255));

    const float caption_reserve = (show_caption && !state.caption.empty()) ? 52.0f : 0.0f;
    const float pad = std::max(16.0f, static_cast<float>(std::min(width, height)) * 0.045f);
    const BoardPitchRect rect = computePitchRect(
        0.0f,
        0.0f,
        static_cast<float>(width),
        static_cast<float>(height) - caption_reserve,
        state.pitch_length_m,
        state.pitch_width_m,
        state.orientation,
        pad
    );

    // 1. Pitch turf and crisp anti-aliased markings.
    drawPitchMarkingsCv(bgra, rect, state.pitch_mode);

    const float scale_ref = std::min(rect.w, rect.h);
    const int stroke_w = std::max(2, static_cast<int>(std::lround(scale_ref * 0.0055f)));

    // 2. Per-step annotations (zones underneath arrows/lines/callouts).
    for (const auto& ann : state.annotations) {
        if (ann.type != BoardAnnotationType::ZonePolygon || ann.points_m.size() < 3) {
            continue;
        }
        std::vector<cv::Point> poly;
        poly.reserve(ann.points_m.size());
        for (const auto& pm : ann.points_m) {
            poly.push_back(toCvPt(rect.pitchToPixel(pm)));
        }
        const cv::Scalar col = parseHexBgra(ann.color_hex, 255);
        cv::Mat overlay = bgra.clone();
        cv::fillPoly(overlay, std::vector<std::vector<cv::Point>>{poly}, col, cv::LINE_AA);
        const double alpha = std::clamp(static_cast<double>(ann.opacity), 0.05, 0.85);
        cv::addWeighted(overlay, alpha, bgra, 1.0 - alpha, 0.0, bgra);
        cv::polylines(bgra, poly, true, col, std::max(1, stroke_w - 1), cv::LINE_AA);
    }

    for (const auto& ann : state.annotations) {
        const cv::Scalar col = parseHexBgra(ann.color_hex, 255);
        if (ann.type == BoardAnnotationType::ConnectedLine && ann.points_m.size() >= 2) {
            std::vector<Vec2> px_pts;
            px_pts.reserve(ann.points_m.size());
            for (const auto& pm : ann.points_m) {
                px_pts.push_back(rect.pitchToPixel(pm));
            }
            if (ann.dashed) {
                drawDashedPolyline(bgra, px_pts, col, stroke_w, 12.0f, 8.0f);
            } else {
                for (size_t i = 0; i + 1 < px_pts.size(); ++i) {
                    cv::line(bgra, toCvPt(px_pts[i]), toCvPt(px_pts[i + 1]), col, stroke_w, cv::LINE_AA);
                }
            }
        } else if (ann.type == BoardAnnotationType::ArrowPath && ann.points_m.size() >= 2) {
            const Vec2 p0 = rect.pitchToPixel(ann.points_m.front());
            const Vec2 p1 = rect.pitchToPixel(ann.points_m.back());
            std::vector<Vec2> curve_pts;
            if (ann.curve_ctrl.has_value()) {
                const Vec2 c = rect.pitchToPixel(*ann.curve_ctrl);
                constexpr int kSegs = 24;
                curve_pts.reserve(kSegs + 1);
                for (int i = 0; i <= kSegs; ++i) {
                    const float t = static_cast<float>(i) / static_cast<float>(kSegs);
                    curve_pts.push_back(evaluateQuadraticBezier(p0, c, p1, t));
                }
            } else {
                curve_pts.reserve(ann.points_m.size());
                for (const auto& pm : ann.points_m) {
                    curve_pts.push_back(rect.pitchToPixel(pm));
                }
            }

            const float head_len = std::max(15.0f, scale_ref * 0.033f);
            const Vec2 tip = curve_pts.back();
            Vec2 dir_from = curve_pts.front();
            for (size_t i = curve_pts.size() - 1; i > 0; --i) {
                if (std::hypot(tip.x - curve_pts[i - 1].x, tip.y - curve_pts[i - 1].y) >= 4.0f) {
                    dir_from = curve_pts[i - 1];
                    break;
                }
            }

            // Trim shaft slightly before tip so dashes/strokes meet the filled arrowhead cleanly.
            std::vector<Vec2> shaft_pts = curve_pts;
            const float dx = tip.x - dir_from.x;
            const float dy = tip.y - dir_from.y;
            const float seg_len = std::hypot(dx, dy);
            if (seg_len > head_len * 0.7f) {
                const float trim = head_len * 0.65f;
                shaft_pts.back() = Vec2{
                    tip.x - (dx / seg_len) * trim,
                    tip.y - (dy / seg_len) * trim
                };
            }

            if (ann.dashed) {
                drawDashedPolyline(bgra, shaft_pts, col, stroke_w, 12.0f, 8.0f);
            } else {
                for (size_t i = 0; i + 1 < shaft_pts.size(); ++i) {
                    cv::line(bgra, toCvPt(shaft_pts[i]), toCvPt(shaft_pts[i + 1]), col, stroke_w, cv::LINE_AA);
                }
            }
            // Always draw a crisp solid filled triangular arrowhead at the destination tip (solid or dashed).
            drawArrowHead(bgra, dir_from, tip, col, head_len);
        } else if (ann.type == BoardAnnotationType::TextCallout && !ann.points_m.empty() && !ann.text.empty()) {
            const Vec2 anchor = rect.pitchToPixel(ann.points_m.front());
            const int font_px = std::max(14, static_cast<int>(std::lround(scale_ref * 0.028f)));
            const auto tm = BoardFontRenderer::instance().measure(ann.text, font_px);
            const int pad_x = 12;
            const int pad_y = 7;
            const int box_w = std::max(24, tm.width + pad_x * 2);
            const int box_h = std::max(22, tm.height + pad_y * 2);
            const int rx = std::clamp(static_cast<int>(std::lround(anchor.x)) - box_w / 2, 6, std::max(6, width - box_w - 6));
            const int ry = std::clamp(static_cast<int>(std::lround(anchor.y)) - box_h / 2, 6, std::max(6, height - box_h - 6));
            fillRoundedRectBgra(bgra, cv::Rect(rx, ry, box_w, box_h), 6, cv::Scalar(18, 16, 15, 224), &col, 1);
            const int text_x = rx + (box_w - tm.width) / 2;
            const int baseline_y = ry + (box_h - tm.height) / 2 + tm.ascent;
            if (!BoardFontRenderer::instance().drawBgra(bgra, ann.text, font_px, text_x, baseline_y, cv::Scalar(255, 255, 255, 255), true)) {
                const double font_scale = std::max(0.45, static_cast<double>(scale_ref) / 900.0);
                cv::putText(bgra, ann.text, cv::Point(rx + pad_x, ry + box_h - pad_y),
                            cv::FONT_HERSHEY_SIMPLEX, font_scale, cv::Scalar(255, 255, 255, 255), 1, cv::LINE_AA);
            }
        }
    }

    // 3. Player tokens with shadow, kit fill, white rim, and centered FreeType jersey number.
    const int token_r = std::max(10, static_cast<int>(std::lround(scale_ref * 0.028f)));
    const int num_px = std::max(11, static_cast<int>(std::lround(token_r * 1.05f)));
    const cv::Scalar home_fill = parseHexBgra(state.home_color_hex, 255);
    const cv::Scalar home_txt = parseHexBgra(state.home_text_hex, 255);
    const cv::Scalar away_fill = parseHexBgra(state.away_color_hex, 255);
    const cv::Scalar away_txt = parseHexBgra(state.away_text_hex, 255);

    for (const auto& pl : state.players) {
        const cv::Point center = toCvPt(rect.pitchToPixel({pl.x_m, pl.y_m}));
        cv::circle(bgra, cv::Point(center.x + 2, center.y + 3), token_r, cv::Scalar(10, 12, 10, 180), cv::FILLED, cv::LINE_AA);
        const cv::Scalar& fill = (pl.team == TeamSide::Home) ? home_fill : away_fill;
        const cv::Scalar& txt = (pl.team == TeamSide::Home) ? home_txt : away_txt;
        cv::circle(bgra, center, token_r, fill, cv::FILLED, cv::LINE_AA);
        cv::circle(bgra, center, token_r, cv::Scalar(248, 248, 248, 255), 2, cv::LINE_AA);

        if (!pl.num.empty()) {
            const auto tm = BoardFontRenderer::instance().measure(pl.num, num_px);
            const int tx = center.x - tm.width / 2;
            const int by = center.y + tm.ascent / 2 - 1;
            if (!BoardFontRenderer::instance().drawBgra(bgra, pl.num, num_px, tx, by, txt, false)) {
                const double num_scale = std::max(0.42, static_cast<double>(token_r) / 28.0);
                int baseline = 0;
                const cv::Size tsz = cv::getTextSize(pl.num, cv::FONT_HERSHEY_SIMPLEX, num_scale, 2, &baseline);
                cv::putText(bgra, pl.num, cv::Point(center.x - tsz.width / 2, center.y + tsz.height / 2),
                            cv::FONT_HERSHEY_SIMPLEX, num_scale, txt, 2, cv::LINE_AA);
            }
        }
    }

    // 4. Ball token.
    const int ball_r = std::max(6, static_cast<int>(std::lround(token_r * 0.56f)));
    const cv::Point ball_pt = toCvPt(rect.pitchToPixel({state.ball.x_m, state.ball.y_m}));
    cv::circle(bgra, cv::Point(ball_pt.x + 2, ball_pt.y + 2), ball_r, cv::Scalar(10, 12, 10, 190), cv::FILLED, cv::LINE_AA);
    cv::circle(bgra, ball_pt, ball_r, cv::Scalar(252, 252, 252, 255), cv::FILLED, cv::LINE_AA);
    cv::circle(bgra, ball_pt, ball_r, cv::Scalar(28, 28, 32, 255), 2, cv::LINE_AA);
    cv::circle(bgra, ball_pt, std::max(2, ball_r / 3), cv::Scalar(32, 32, 36, 255), cv::FILLED, cv::LINE_AA);

    // 5. Optional subtle broadcast caption bar at bottom (FreeType Inter-SemiBold).
    if (show_caption && !state.caption.empty()) {
        const int bar_h = std::max(40, static_cast<int>(std::lround(static_cast<float>(height) * 0.062f)));
        const int bar_y = std::max(0, height - bar_h - 8);
        const cv::Scalar border_col(72, 68, 66, 255);
        fillRoundedRectBgra(
            bgra,
            cv::Rect(24, bar_y, std::max(40, width - 48), bar_h),
            8,
            cv::Scalar(24, 22, 21, 238),
            &border_col,
            1
        );
        const int cap_px = std::max(15, static_cast<int>(std::lround(static_cast<float>(height) * 0.025f)));
        const auto tm = BoardFontRenderer::instance().measure(state.caption, cap_px);
        const int tx = std::max(36, (width - tm.width) / 2);
        const int by = bar_y + (bar_h - tm.height) / 2 + tm.ascent;
        if (!BoardFontRenderer::instance().drawBgra(bgra, state.caption, cap_px, tx, by, cv::Scalar(245, 245, 244, 255), false)) {
            const double cap_scale = std::max(0.5, static_cast<double>(height) / 1150.0);
            int baseline = 0;
            const cv::Size tsz = cv::getTextSize(state.caption, cv::FONT_HERSHEY_SIMPLEX, cap_scale, 1, &baseline);
            cv::putText(
                bgra,
                state.caption,
                cv::Point(std::max(36, (width - tsz.width) / 2), bar_y + (bar_h + tsz.height) / 2 - 2),
                cv::FONT_HERSHEY_SIMPLEX,
                cap_scale,
                cv::Scalar(244, 244, 242, 255),
                1,
                cv::LINE_AA
            );
        }
    }

    // Convert BGRA -> RGBA into out_rgba.
    out_rgba.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);
    cv::Mat rgba_mat(height, width, CV_8UC4, out_rgba.data());
    cv::cvtColor(bgra, rgba_mat, cv::COLOR_BGRA2RGBA);
    return Result<void>::success();
}

} // namespace replaylark::board2d
