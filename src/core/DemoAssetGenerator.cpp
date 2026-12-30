#include "core/DemoAssetGenerator.hpp"

#include "core/Logger.hpp"
#include "render/VideoEncoder.hpp"

#include <nlohmann/json.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace replaylark {

namespace {

struct Vec3d {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

Vec3d sub3(Vec3d a, Vec3d b) noexcept { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
double dot3(Vec3d a, Vec3d b) noexcept { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3d cross3(Vec3d a, Vec3d b) noexcept {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}
Vec3d norm3(Vec3d v) noexcept {
    const double l = std::sqrt(dot3(v, v));
    return (l > 1e-9) ? Vec3d{v.x / l, v.y / l, v.z / l} : Vec3d{0.0, 0.0, 1.0};
}

// Elevated broadcast camera looking at the attacking right half of a FIFA 105x68m pitch.
struct BroadcastCamera {
    Vec3d pos{62.0, 92.0, 25.0};
    Vec3d right{};
    Vec3d down{};
    Vec3d forward{};
    double fx = 1080.0;
    double fy = 1080.0;
    double cx = 640.0;
    double cy = 360.0;

    BroadcastCamera() {
        const Vec3d target{72.0, 34.0, 0.0};
        const Vec3d world_up{0.0, 0.0, 1.0};
        forward = norm3(sub3(target, pos));
        right = norm3(cross3(forward, world_up));
        down = norm3(cross3(forward, right));
    }

    bool project(double x_m, double y_m, double z_m, cv::Point2d& out_px) const noexcept {
        const Vec3d rel = sub3({x_m, y_m, z_m}, pos);
        const double zc = dot3(rel, forward);
        if (zc <= 1.0) {
            return false;
        }
        const double xc = dot3(rel, right);
        const double yc = dot3(rel, down);
        out_px.x = cx + fx * (xc / zc);
        out_px.y = cy + fy * (yc / zc);
        return true;
    }

    double pixelScaleAt(double x_m, double y_m) const noexcept {
        const Vec3d rel = sub3({x_m, y_m, 0.0}, pos);
        const double zc = std::max(5.0, dot3(rel, forward));
        return fy / zc;
    }
};

cv::Point toPt(const cv::Point2d& p) noexcept {
    return cv::Point(static_cast<int>(std::lround(p.x)), static_cast<int>(std::lround(p.y)));
}

void drawPitchSegment(
    cv::Mat& bgr,
    const BroadcastCamera& cam,
    double x0, double y0, double z0,
    double x1, double y1, double z1,
    const cv::Scalar& color,
    int thickness
) {
    cv::Point2d a, b;
    if (cam.project(x0, y0, z0, a) && cam.project(x1, y1, z1, b)) {
        cv::line(bgr, toPt(a), toPt(b), color, thickness, cv::LINE_AA);
    }
}

void drawPitchArc(
    cv::Mat& bgr,
    const BroadcastCamera& cam,
    double cx_m, double cy_m, double radius_m,
    double start_deg, double end_deg,
    int segs,
    const cv::Scalar& color,
    int thickness
) {
    std::vector<cv::Point> pts;
    pts.reserve(static_cast<size_t>(segs + 1));
    for (int i = 0; i <= segs; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(segs);
        const double ang = (start_deg + (end_deg - start_deg) * t) * 3.14159265358979323846 / 180.0;
        cv::Point2d p;
        if (cam.project(cx_m + std::cos(ang) * radius_m, cy_m + std::sin(ang) * radius_m, 0.0, p)) {
            pts.push_back(toPt(p));
        }
    }
    if (pts.size() >= 2) {
        cv::polylines(bgr, pts, false, color, thickness, cv::LINE_AA);
    }
}

cv::Mat buildStaticPitchBackground(const BroadcastCamera& cam) {
    cv::Mat bgr(DemoAssetGenerator::kHeight, DemoAssetGenerator::kWidth, CV_8UC3, cv::Scalar(32, 36, 30));

    // Subtle stadium perimeter dark backdrop along the top
    cv::rectangle(bgr, cv::Rect(0, 0, DemoAssetGenerator::kWidth, 160), cv::Scalar(24, 27, 25), cv::FILLED);

    // Draw mown green turf stripes across the full 105x68m pitch (+ 4m runoff apron)
    constexpr double kBandW = 5.25;
    for (int i = -1; i <= 20; ++i) {
        const double x0 = static_cast<double>(i) * kBandW;
        const double x1 = x0 + kBandW;
        const bool light = (i % 2 == 0);
        // Clean natural grass BGR (HSV H~54, S~135, V~125-145) for crisp HSV turf keying
        const cv::Scalar grass = light ? cv::Scalar(52, 138, 66) : cv::Scalar(46, 124, 58);
        cv::Point2d p0, p1, p2, p3;
        if (cam.project(x0, -4.0, 0.0, p0) &&
            cam.project(x1, -4.0, 0.0, p1) &&
            cam.project(x1, 72.0, 0.0, p2) &&
            cam.project(x0, 72.0, 0.0, p3)) {
            const std::array<cv::Point, 4> poly = {toPt(p0), toPt(p1), toPt(p2), toPt(p3)};
            cv::fillConvexPoly(bgr, poly.data(), 4, grass, cv::LINE_AA);
        }
    }

    const cv::Scalar line_col(236, 240, 236);
    // Outer pitch boundary (FIFA 105 x 68 m)
    drawPitchSegment(bgr, cam, 0.0, 0.0, 0.0, 105.0, 0.0, 0.0, line_col, 2);
    drawPitchSegment(bgr, cam, 105.0, 0.0, 0.0, 105.0, 68.0, 0.0, line_col, 2);
    drawPitchSegment(bgr, cam, 105.0, 68.0, 0.0, 0.0, 68.0, 0.0, line_col, 2);
    drawPitchSegment(bgr, cam, 0.0, 68.0, 0.0, 0.0, 0.0, 0.0, line_col, 2);

    // Halfway line & center circle
    drawPitchSegment(bgr, cam, 52.5, 0.0, 0.0, 52.5, 68.0, 0.0, line_col, 2);
    drawPitchArc(bgr, cam, 52.5, 34.0, 9.15, 0.0, 360.0, 64, line_col, 2);
    {
        cv::Point2d cs;
        if (cam.project(52.5, 34.0, 0.0, cs)) {
            cv::circle(bgr, toPt(cs), 4, line_col, cv::FILLED, cv::LINE_AA);
        }
    }

    // Right 18-yard penalty area (88.5..105 m, 13.84..54.16 m)
    drawPitchSegment(bgr, cam, 88.5, 13.84, 0.0, 105.0, 13.84, 0.0, line_col, 2);
    drawPitchSegment(bgr, cam, 88.5, 54.16, 0.0, 105.0, 54.16, 0.0, line_col, 2);
    drawPitchSegment(bgr, cam, 88.5, 13.84, 0.0, 88.5, 54.16, 0.0, line_col, 2);

    // Right 6-yard goal area (99.5..105 m, 24.84..43.16 m)
    drawPitchSegment(bgr, cam, 99.5, 24.84, 0.0, 105.0, 24.84, 0.0, line_col, 2);
    drawPitchSegment(bgr, cam, 99.5, 43.16, 0.0, 105.0, 43.16, 0.0, line_col, 2);
    drawPitchSegment(bgr, cam, 99.5, 24.84, 0.0, 99.5, 43.16, 0.0, line_col, 2);

    // Penalty spot & D-arc
    {
        cv::Point2d ps;
        if (cam.project(94.0, 34.0, 0.0, ps)) {
            cv::circle(bgr, toPt(ps), 3, line_col, cv::FILLED, cv::LINE_AA);
        }
    }
    drawPitchArc(bgr, cam, 94.0, 34.0, 9.15, 127.0, 233.0, 32, line_col, 2);

    // 3D Goalposts & crossbar on right goal line (y = 30.34..37.66, height = 2.44 m)
    drawPitchSegment(bgr, cam, 105.0, 30.34, 0.0, 105.0, 30.34, 2.44, cv::Scalar(248, 248, 248), 3);
    drawPitchSegment(bgr, cam, 105.0, 37.66, 0.0, 105.0, 37.66, 2.44, cv::Scalar(248, 248, 248), 3);
    drawPitchSegment(bgr, cam, 105.0, 30.34, 2.44, 105.0, 37.66, 2.44, cv::Scalar(248, 248, 248), 3);
    // Subtle goal net depth lines
    const cv::Scalar net_col(200, 210, 200);
    drawPitchSegment(bgr, cam, 105.0, 30.34, 2.44, 107.0, 30.34, 2.0, net_col, 1);
    drawPitchSegment(bgr, cam, 105.0, 37.66, 2.44, 107.0, 37.66, 2.0, net_col, 1);
    drawPitchSegment(bgr, cam, 107.0, 30.34, 2.0, 107.0, 37.66, 2.0, net_col, 1);
    drawPitchSegment(bgr, cam, 107.0, 30.34, 0.0, 107.0, 30.34, 2.0, net_col, 1);
    drawPitchSegment(bgr, cam, 107.0, 37.66, 0.0, 107.0, 37.66, 2.0, net_col, 1);

    return bgr;
}

struct PlayerKeyframe {
    double t = 0.0; // seconds
    double x = 0.0;
    double y = 0.0;
};

struct SynthPlayer {
    int number = 10;
    bool is_blue = true;
    bool is_gk = false;
    std::vector<PlayerKeyframe> path;
};

cv::Point2d samplePath(const std::vector<PlayerKeyframe>& path, double t_sec) noexcept {
    if (path.empty()) return {52.5, 34.0};
    if (t_sec <= path.front().t) return {path.front().x, path.front().y};
    if (t_sec >= path.back().t) return {path.back().x, path.back().y};
    for (size_t i = 0; i + 1 < path.size(); ++i) {
        if (t_sec >= path[i].t && t_sec <= path[i + 1].t) {
            const double span = std::max(1e-6, path[i + 1].t - path[i].t);
            double u = (t_sec - path[i].t) / span;
            // Smoothstep easing for natural athletic movement
            u = u * u * (3.0 - 2.0 * u);
            return {
                path[i].x + (path[i + 1].x - path[i].x) * u,
                path[i].y + (path[i + 1].y - path[i].y) * u
            };
        }
    }
    return {path.back().x, path.back().y};
}

void drawPlayer(
    cv::Mat& bgr,
    const BroadcastCamera& cam,
    double x_m,
    double y_m,
    int number,
    bool is_blue,
    bool is_gk
) {
    cv::Point2d foot_px, head_px;
    if (!cam.project(x_m, y_m, 0.0, foot_px) || !cam.project(x_m, y_m, 1.82, head_px)) {
        return;
    }

    const double h_px = std::clamp(foot_px.y - head_px.y, 14.0, 72.0);
    const double w_px = h_px * 0.36;
    const int fx = static_cast<int>(std::lround(foot_px.x));
    const int fy = static_cast<int>(std::lround(foot_px.y));

    // Soft ground shadow ellipse
    cv::ellipse(
        bgr,
        cv::Point(fx + 2, fy + 1),
        cv::Size(std::max(3, static_cast<int>(w_px * 0.65)), std::max(2, static_cast<int>(w_px * 0.28))),
        0.0, 0.0, 360.0,
        cv::Scalar(24, 62, 30),
        cv::FILLED,
        cv::LINE_AA
    );

    const cv::Scalar jersey = is_gk
        ? cv::Scalar(40, 200, 235)
        : (is_blue ? cv::Scalar(215, 110, 35) : cv::Scalar(48, 52, 215));
    const cv::Scalar shorts = is_gk
        ? cv::Scalar(28, 30, 34)
        : (is_blue ? cv::Scalar(70, 38, 22) : cv::Scalar(235, 235, 238));
    const cv::Scalar skin(148, 178, 218);

    // Legs
    const int leg_top = fy - static_cast<int>(h_px * 0.36);
    const int leg_off = std::max(2, static_cast<int>(w_px * 0.24));
    cv::line(bgr, cv::Point(fx - leg_off, leg_top), cv::Point(fx - leg_off, fy - 1), skin, std::max(2, static_cast<int>(w_px * 0.22)), cv::LINE_AA);
    cv::line(bgr, cv::Point(fx + leg_off, leg_top), cv::Point(fx + leg_off, fy - 1), skin, std::max(2, static_cast<int>(w_px * 0.22)), cv::LINE_AA);

    // Shorts
    const int shorts_top = fy - static_cast<int>(h_px * 0.50);
    const int shorts_bot = fy - static_cast<int>(h_px * 0.31);
    const int sw = std::max(4, static_cast<int>(w_px * 0.52));
    cv::rectangle(bgr, cv::Point(fx - sw, shorts_top), cv::Point(fx + sw, shorts_bot), shorts, cv::FILLED);

    // Torso jersey
    const int torso_top = fy - static_cast<int>(h_px * 0.80);
    const int tw = std::max(5, static_cast<int>(w_px * 0.62));
    cv::rectangle(bgr, cv::Point(fx - tw, torso_top), cv::Point(fx + tw, shorts_top + 1), jersey, cv::FILLED);
    cv::rectangle(bgr, cv::Point(fx - tw, torso_top), cv::Point(fx + tw, shorts_top + 1), cv::Scalar(20, 20, 24), 1, cv::LINE_AA);

    // Head
    const int head_r = std::max(3, static_cast<int>(h_px * 0.11));
    const int head_y = fy - static_cast<int>(h_px * 0.90);
    cv::circle(bgr, cv::Point(fx, head_y), head_r, skin, cv::FILLED, cv::LINE_AA);

    // Jersey number
    char num_buf[8] = {};
    std::snprintf(num_buf, sizeof(num_buf), "%d", number);
    const double font_scale = std::clamp(h_px / 95.0, 0.28, 0.52);
    int baseline = 0;
    const cv::Size tsz = cv::getTextSize(num_buf, cv::FONT_HERSHEY_SIMPLEX, font_scale, 1, &baseline);
    cv::putText(
        bgr,
        num_buf,
        cv::Point(fx - tsz.width / 2, (torso_top + shorts_top) / 2 + tsz.height / 2),
        cv::FONT_HERSHEY_SIMPLEX,
        font_scale,
        cv::Scalar(248, 248, 250),
        1,
        cv::LINE_AA
    );
}

std::vector<SynthPlayer> buildChoreography() {
    std::vector<SynthPlayer> players;
    // Attacking Blue team (half-space through-ball progression left-to-right)
    players.push_back({6, true, false, {{0.0, 54.0, 38.0}, {4.0, 61.0, 35.0}, {10.0, 69.0, 34.0}, {15.0, 74.0, 35.0}}});
    players.push_back({8, true, false, {{0.0, 62.0, 24.0}, {4.5, 68.0, 26.0}, {10.0, 76.0, 29.0}, {15.0, 82.0, 31.0}}});
    players.push_back({10, true, false, {{0.0, 68.0, 17.0}, {5.0, 73.0, 19.0}, {9.0, 77.0, 21.0}, {15.0, 84.0, 22.0}}});
    players.push_back({9, true, false, {{0.0, 74.0, 31.0}, {6.0, 78.0, 28.0}, {11.5, 91.5, 22.5}, {15.0, 96.5, 25.0}}});
    players.push_back({7, true, false, {{0.0, 70.0, 8.0}, {7.0, 80.0, 9.5}, {15.0, 92.0, 12.0}}});
    players.push_back({11, true, false, {{0.0, 69.0, 52.0}, {7.0, 79.0, 48.0}, {15.0, 90.0, 44.0}}});
    players.push_back({2, true, false, {{0.0, 50.0, 14.0}, {8.0, 62.0, 13.0}, {15.0, 71.0, 14.0}}});
    players.push_back({4, true, false, {{0.0, 46.0, 32.0}, {8.0, 56.0, 33.0}, {15.0, 64.0, 34.0}}});

    // Defending Red team (mid-block dropping into penalty area)
    players.push_back({1, false, true, {{0.0, 102.0, 34.0}, {9.0, 102.5, 32.5}, {15.0, 101.0, 30.0}}});
    players.push_back({4, false, false, {{0.0, 80.0, 28.0}, {6.0, 83.0, 27.0}, {11.5, 90.0, 26.0}, {15.0, 95.0, 27.5}}});
    players.push_back({5, false, false, {{0.0, 80.0, 40.0}, {6.0, 84.0, 39.0}, {15.0, 94.0, 38.0}}});
    players.push_back({3, false, false, {{0.0, 78.0, 15.0}, {7.0, 82.0, 16.0}, {15.0, 91.0, 18.0}}});
    players.push_back({2, false, false, {{0.0, 79.0, 53.0}, {7.0, 84.0, 50.0}, {15.0, 93.0, 47.0}}});
    players.push_back({6, false, false, {{0.0, 71.0, 33.0}, {7.0, 76.0, 31.0}, {15.0, 85.0, 32.0}}});
    players.push_back({8, false, false, {{0.0, 70.0, 22.0}, {7.0, 75.0, 23.0}, {15.0, 84.0, 24.0}}});
    players.push_back({10, false, false, {{0.0, 69.0, 44.0}, {7.0, 76.0, 42.0}, {15.0, 86.0, 41.0}}});
    return players;
}

cv::Point2d sampleBallPosition(double t_sec) noexcept {
    static const std::vector<PlayerKeyframe> kBallPath = {
        {0.0, 54.8, 38.0},
        {2.8, 60.5, 35.5},
        {4.2, 67.5, 26.5},
        {6.2, 73.5, 19.5},
        {8.4, 77.2, 21.0},
        {11.4, 91.2, 22.6},
        {13.2, 95.8, 24.8},
        {14.8, 104.5, 35.2}
    };
    return samplePath(kBallPath, t_sec);
}

} // namespace

Result<std::filesystem::path> DemoAssetGenerator::generate(
    const PortablePaths& paths,
    const HardwareCapabilities& hw
) {
    const std::filesystem::path demo_dir = paths.assetsDir() / L"demo";
    std::error_code ec;
    std::filesystem::create_directories(demo_dir, ec);
    if (ec) {
        return Result<std::filesystem::path>::failure(
            ErrorCode::IoError,
            "Failed to create assets/demo directory: " + ec.message()
        );
    }

    const std::filesystem::path mp4_path = demo_dir / L"replaylark_demo_pitch.mp4";
    const std::filesystem::path preset_path = demo_dir / L"demo_preset.json";

    const BroadcastCamera cam;
    const cv::Mat base_pitch = buildStaticPitchBackground(cam);
    const std::vector<SynthPlayer> players = buildChoreography();

    render::VideoEncoderConfig enc_cfg;
    enc_cfg.output_path = mp4_path;
    enc_cfg.width = kWidth;
    enc_cfg.height = kHeight;
    enc_cfg.fps_num = kFps;
    enc_cfg.fps_den = 1;
    enc_cfg.video_bitrate_bps = 1150000; // ~2.1 MB for 15s (well under 3.5 MB budget)
    enc_cfg.container = render::VideoContainer::Mp4;
    enc_cfg.codec_pref = render::VideoCodecPreference::H264;
    enc_cfg.preferred_encoder = "libopenh264"; // Deterministic LGPL yuv420p everywhere
    enc_cfg.include_audio = false;
    enc_cfg.hw_caps = hw;

    render::VideoEncoder encoder;
    const auto open_res = encoder.open(enc_cfg);
    if (!open_res.ok()) {
        return Result<std::filesystem::path>::failure(open_res.error().code, open_res.error().message);
    }

    cv::Mat frame_bgr;
    cv::Mat frame_rgba;
    struct DrawActor {
        double depth_y = 0.0;
        double x = 0.0;
        double y = 0.0;
        int number = 0;
        bool is_blue = true;
        bool is_gk = false;
    };
    std::vector<DrawActor> actors;
    actors.reserve(players.size());

    for (int f = 0; f < kTotalFrames; ++f) {
        const double t_sec = static_cast<double>(f) / static_cast<double>(kFps);
        base_pitch.copyTo(frame_bgr);

        actors.clear();
        for (const auto& p : players) {
            const cv::Point2d pos = samplePath(p.path, t_sec);
            actors.push_back(DrawActor{pos.y, pos.x, pos.y, p.number, p.is_blue, p.is_gk});
        }
        // Painter's order: draw farthest from camera (smallest y) first
        std::sort(actors.begin(), actors.end(), [](const DrawActor& a, const DrawActor& b) {
            return a.depth_y < b.depth_y;
        });

        for (const auto& a : actors) {
            drawPlayer(frame_bgr, cam, a.x, a.y, a.number, a.is_blue, a.is_gk);
        }

        // Draw crisp white/black football
        const cv::Point2d bpos = sampleBallPosition(t_sec);
        const double bounce_z = (t_sec > 8.4 && t_sec < 11.4)
            ? (0.45 * std::sin(((t_sec - 8.4) / 3.0) * 3.14159265))
            : 0.12;
        cv::Point2d ball_px, ball_shadow_px;
        if (cam.project(bpos.x, bpos.y, 0.0, ball_shadow_px)) {
            cv::ellipse(frame_bgr, toPt(ball_shadow_px), cv::Size(5, 2), 0.0, 0.0, 360.0, cv::Scalar(22, 55, 28), cv::FILLED, cv::LINE_AA);
        }
        if (cam.project(bpos.x, bpos.y, bounce_z, ball_px)) {
            cv::circle(frame_bgr, toPt(ball_px), 5, cv::Scalar(250, 250, 252), cv::FILLED, cv::LINE_AA);
            cv::circle(frame_bgr, toPt(ball_px), 5, cv::Scalar(28, 30, 34), 1, cv::LINE_AA);
        }

        cv::cvtColor(frame_bgr, frame_rgba, cv::COLOR_BGR2RGBA);
        const auto push_res = encoder.pushVideoFrameRgba(
            frame_rgba.data,
            static_cast<int>(frame_rgba.step[0]),
            static_cast<int64_t>(f)
        );
        if (!push_res.ok()) {
            encoder.abort();
            return Result<std::filesystem::path>::failure(push_res.error().code, push_res.error().message);
        }
    }

    const auto fin_res = encoder.finalize();
    if (!fin_res.ok()) {
        return Result<std::filesystem::path>::failure(fin_res.error().code, fin_res.error().message);
    }

    // Export exact 4-point 3D homography correspondences + turf params + sample tags + starter 3D scene.
    const std::array<std::pair<double, double>, 4> kCalibPitchPts = {{
        {52.5, 0.0},
        {105.0, 0.0},
        {105.0, 68.0},
        {52.5, 68.0}
    }};
    nlohmann::json calib_json = nlohmann::json::array();
    for (const auto& [px_m, py_m] : kCalibPitchPts) {
        cv::Point2d img_pt;
        (void)cam.project(px_m, py_m, 0.0, img_pt);
        calib_json.push_back({
            {"image_px", {img_pt.x, img_pt.y}},
            {"pitch_m", {px_m, py_m}}
        });
    }

    nlohmann::json preset = {
        {"schema_version", "1.0.0"},
        {"video_filename", "replaylark_demo_pitch.mp4"},
        {"pitch_blueprint", "fifa_105x68"},
        {"calib_points", calib_json},
        {"turf_params", {
            {"hue_min", 40.0},
            {"hue_max", 74.0},
            {"sat_min", 0.25},
            {"val_min", 0.18},
            {"softness", 0.12}
        }},
        {"sample_clips", nlohmann::json::array({
            {
                {"label", "Build-Up"},
                {"group_name", "Attack"},
                {"player_label", "#6 Midfielder"},
                {"notes", "Progression from deep pivot into central channel"},
                {"in_ms", 0},
                {"out_ms", 3800},
                {"color_hex", "#38BDF8"}
            },
            {
                {"label", "Mid-Block"},
                {"group_name", "Defense"},
                {"player_label", "#8 Box-to-Box"},
                {"notes", "Compact red midfield shift before switch to half-space"},
                {"in_ms", 3800},
                {"out_ms", 7600},
                {"color_hex", "#F97316"}
            },
            {
                {"label", "Half-Space Run"},
                {"group_name", "Attack"},
                {"player_label", "#10 Playmaker"},
                {"notes", "Diagonal run behind center-back with curved through-ball"},
                {"in_ms", 7600},
                {"out_ms", 11500},
                {"color_hex", "#5B4CE6"}
            },
            {
                {"label", "Final Third"},
                {"group_name", "Finishing"},
                {"player_label", "#9 Striker"},
                {"notes", "First-time finish inside the 18-yard box"},
                {"in_ms", 11500},
                {"out_ms", 14900},
                {"color_hex", "#22C55E"}
            }
        })},
        {"starter_scene", {
            {"spotlight_pitch_m", {73.0, 19.0}},
            {"ring_pitch_m", {78.0, 28.0}},
            {"arrow_start_m", {73.5, 19.5}},
            {"arrow_ctrl_m", {83.0, 17.5}},
            {"arrow_end_m", {91.5, 22.5}}
        }}
    };

    const auto preset_res = PortablePaths::atomicWriteText(preset_path, preset.dump(2) + "\n");
    if (!preset_res.ok()) {
        return Result<std::filesystem::path>::failure(preset_res.error().code, preset_res.error().message);
    }

    const uint64_t sz_bytes = std::filesystem::file_size(mp4_path, ec);
    Logger::info(
        "DemoAssetGenerator: generated {} ({:.2f} MB) + demo_preset.json",
        PortablePaths::wideToUtf8(mp4_path.filename().wstring()),
        static_cast<double>(sz_bytes) / (1024.0 * 1024.0)
    );
    return Result<std::filesystem::path>::success(mp4_path);
}

} // namespace replaylark
