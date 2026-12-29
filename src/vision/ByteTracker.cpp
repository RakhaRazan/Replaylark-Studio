#include "vision/ByteTracker.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace replaylark::vision {

namespace {

constexpr float kInvalidMatchCost = 1e5f;

cv::Mat boxToMeasurement(const RectF& box) {
    const float h = std::max(box.h, 1.0f);
    const float w = std::max(box.w, 1.0f);
    const float cx = box.x + 0.5f * w;
    const float cy = box.y + 0.5f * h;
    const float aspect = w / h;

    cv::Mat z(4, 1, CV_32F);
    z.at<float>(0, 0) = cx;
    z.at<float>(1, 0) = cy;
    z.at<float>(2, 0) = aspect;
    z.at<float>(3, 0) = h;
    return z;
}

} // namespace

void ByteTracker::STrack::init(int id, const Detection& det) {
    track_id = id;
    state = TrackState::Tracked;
    box = det.box;
    score = det.score;
    class_id = det.class_id;
    age_frames = 1;
    hits = 1;
    lost_frames = 0;

    // 8-state constant-velocity model: [cx, cy, a, h, vcx, vcy, va, vh]
    // 4-measurement model: [cx, cy, a, h]
    kf.init(8, 4, 0, CV_32F);

    cv::setIdentity(kf.transitionMatrix);
    kf.transitionMatrix.at<float>(0, 4) = 1.0f;
    kf.transitionMatrix.at<float>(1, 5) = 1.0f;
    kf.transitionMatrix.at<float>(2, 6) = 1.0f;
    kf.transitionMatrix.at<float>(3, 7) = 1.0f;

    kf.measurementMatrix = cv::Mat::zeros(4, 8, CV_32F);
    kf.measurementMatrix.at<float>(0, 0) = 1.0f;
    kf.measurementMatrix.at<float>(1, 1) = 1.0f;
    kf.measurementMatrix.at<float>(2, 2) = 1.0f;
    kf.measurementMatrix.at<float>(3, 3) = 1.0f;

    // Process noise Q: responsive position/velocity, tighter aspect/height.
    kf.processNoiseCov = cv::Mat::zeros(8, 8, CV_32F);
    kf.processNoiseCov.at<float>(0, 0) = 1.0f;
    kf.processNoiseCov.at<float>(1, 1) = 1.0f;
    kf.processNoiseCov.at<float>(2, 2) = 0.01f;
    kf.processNoiseCov.at<float>(3, 3) = 1.0f;
    kf.processNoiseCov.at<float>(4, 4) = 2.0f;
    kf.processNoiseCov.at<float>(5, 5) = 2.0f;
    kf.processNoiseCov.at<float>(6, 6) = 0.005f;
    kf.processNoiseCov.at<float>(7, 7) = 0.5f;

    // Measurement noise R.
    kf.measurementNoiseCov = cv::Mat::zeros(4, 4, CV_32F);
    kf.measurementNoiseCov.at<float>(0, 0) = 1.5f;
    kf.measurementNoiseCov.at<float>(1, 1) = 1.5f;
    kf.measurementNoiseCov.at<float>(2, 2) = 0.02f;
    kf.measurementNoiseCov.at<float>(3, 3) = 2.0f;

    // Initial error covariance P (higher uncertainty on initial velocities).
    cv::setIdentity(kf.errorCovPost, cv::Scalar::all(10.0));
    kf.errorCovPost.at<float>(4, 4) = 100.0f;
    kf.errorCovPost.at<float>(5, 5) = 100.0f;
    kf.errorCovPost.at<float>(6, 6) = 1.0f;
    kf.errorCovPost.at<float>(7, 7) = 25.0f;

    const cv::Mat z = boxToMeasurement(det.box);
    kf.statePost = cv::Mat::zeros(8, 1, CV_32F);
    kf.statePost.at<float>(0, 0) = z.at<float>(0, 0);
    kf.statePost.at<float>(1, 0) = z.at<float>(1, 0);
    kf.statePost.at<float>(2, 0) = z.at<float>(2, 0);
    kf.statePost.at<float>(3, 0) = z.at<float>(3, 0);
    kf.statePre = kf.statePost.clone();
}

RectF ByteTracker::STrack::predict() {
    // Dampen aspect/height velocity slightly during occlusion so box does not explode.
    if (state == TrackState::Lost) {
        kf.statePost.at<float>(6, 0) *= 0.5f;
        kf.statePost.at<float>(7, 0) *= 0.5f;
    }
    kf.predict();
    ++age_frames;
    box = stateToBox();
    return box;
}

void ByteTracker::STrack::updateWithDetection(const Detection& det) {
    const cv::Mat z = boxToMeasurement(det.box);
    kf.correct(z);
    box = stateToBox();
    score = det.score;
    class_id = det.class_id;
    state = TrackState::Tracked;
    lost_frames = 0;
    ++hits;
}

RectF ByteTracker::STrack::stateToBox() const noexcept {
    const cv::Mat& st = kf.statePost;
    const float cx = st.at<float>(0, 0);
    const float cy = st.at<float>(1, 0);
    const float aspect = std::clamp(st.at<float>(2, 0), 0.1f, 10.0f);
    const float h = std::max(st.at<float>(3, 0), 2.0f);
    const float w = std::max(aspect * h, 2.0f);
    return RectF{cx - 0.5f * w, cy - 0.5f * h, w, h};
}

ByteTracker::ByteTracker(ByteTrackerConfig config)
    : config_(config) {}

void ByteTracker::reset() {
    tracks_.clear();
    next_track_id_ = 1;
    frame_id_ = 0;
}

float ByteTracker::computeIoU(const RectF& a, const RectF& b) noexcept {
    if (a.w <= 0.0f || a.h <= 0.0f || b.w <= 0.0f || b.h <= 0.0f) {
        return 0.0f;
    }
    const float x1 = std::max(a.x, b.x);
    const float y1 = std::max(a.y, b.y);
    const float x2 = std::min(a.x + a.w, b.x + b.w);
    const float y2 = std::min(a.y + a.h, b.y + b.h);
    const float iw = std::max(0.0f, x2 - x1);
    const float ih = std::max(0.0f, y2 - y1);
    const float inter = iw * ih;
    if (inter <= 0.0f) {
        return 0.0f;
    }
    const float area_a = a.w * a.h;
    const float area_b = b.w * b.h;
    const float denom = area_a + area_b - inter;
    return (denom > 1e-6f) ? (inter / denom) : 0.0f;
}

// Jonker-Volgenant / Kuhn-Munkres O(N^3) Hungarian solver for rectangular cost matrices.
// Returns assignment[row] = col (or -1 if row >= cols).
std::vector<int> ByteTracker::solveHungarian(
    const std::vector<std::vector<float>>& cost_matrix
) {
    const size_t n_rows = cost_matrix.size();
    if (n_rows == 0) {
        return {};
    }
    const size_t n_cols = cost_matrix[0].size();
    if (n_cols == 0) {
        return std::vector<int>(n_rows, -1);
    }

    const bool transposed = (n_rows > n_cols);
    const size_t n = transposed ? n_cols : n_rows;
    const size_t m = transposed ? n_rows : n_cols;

    std::vector<double> u(n + 1, 0.0);
    std::vector<double> v(m + 1, 0.0);
    std::vector<size_t> p(m + 1, 0);
    std::vector<size_t> way(m + 1, 0);

    for (size_t i = 1; i <= n; ++i) {
        p[0] = i;
        size_t j0 = 0;
        std::vector<double> minv(m + 1, std::numeric_limits<double>::infinity());
        std::vector<bool> used(m + 1, false);

        do {
            used[j0] = true;
            const size_t i0 = p[j0];
            double delta = std::numeric_limits<double>::infinity();
            size_t j1 = 0;

            for (size_t j = 1; j <= m; ++j) {
                if (used[j]) {
                    continue;
                }
                const double c = transposed
                    ? static_cast<double>(cost_matrix[j - 1][i0 - 1])
                    : static_cast<double>(cost_matrix[i0 - 1][j - 1]);
                const double cur = c - u[i0] - v[j];
                if (cur < minv[j]) {
                    minv[j] = cur;
                    way[j] = j0;
                }
                if (minv[j] < delta) {
                    delta = minv[j];
                    j1 = j;
                }
            }

            for (size_t j = 0; j <= m; ++j) {
                if (used[j]) {
                    u[p[j]] += delta;
                    v[j] -= delta;
                } else {
                    minv[j] -= delta;
                }
            }
            j0 = j1;
        } while (p[j0] != 0);

        do {
            const size_t j1 = way[j0];
            p[j0] = p[j1];
            j0 = j1;
        } while (j0 != 0);
    }

    std::vector<int> result(n_rows, -1);
    for (size_t j = 1; j <= m; ++j) {
        if (p[j] != 0) {
            if (transposed) {
                result[j - 1] = static_cast<int>(p[j] - 1);
            } else {
                result[p[j] - 1] = static_cast<int>(j - 1);
            }
        }
    }
    return result;
}

void ByteTracker::associateStage(
    const std::vector<size_t>& track_indices,
    const std::vector<size_t>& det_indices,
    const std::vector<Detection>& detections,
    float min_iou,
    std::vector<std::pair<size_t, size_t>>& out_matches,
    std::vector<size_t>& out_unmatched_tracks,
    std::vector<size_t>& out_unmatched_dets
) const {
    out_matches.clear();
    out_unmatched_tracks.clear();
    out_unmatched_dets.clear();

    if (track_indices.empty()) {
        out_unmatched_dets = det_indices;
        return;
    }
    if (det_indices.empty()) {
        out_unmatched_tracks = track_indices;
        return;
    }

    const size_t rows = track_indices.size();
    const size_t cols = det_indices.size();
    std::vector<std::vector<float>> cost(rows, std::vector<float>(cols, kInvalidMatchCost));

    for (size_t r = 0; r < rows; ++r) {
        const STrack& tr = tracks_[track_indices[r]];
        for (size_t c = 0; c < cols; ++c) {
            const Detection& det = detections[det_indices[c]];
            if (tr.class_id != det.class_id) {
                continue;
            }
            const float iou = computeIoU(tr.box, det.box);
            if (iou >= min_iou) {
                cost[r][c] = 1.0f - iou;
            }
        }
    }

    const std::vector<int> assignment = solveHungarian(cost);
    std::vector<bool> det_matched(cols, false);

    for (size_t r = 0; r < rows; ++r) {
        const int c = assignment[r];
        if (c >= 0 && static_cast<size_t>(c) < cols &&
            cost[r][static_cast<size_t>(c)] < (1.0f - min_iou + 1e-4f)) {
            out_matches.emplace_back(track_indices[r], det_indices[static_cast<size_t>(c)]);
            det_matched[static_cast<size_t>(c)] = true;
        } else {
            out_unmatched_tracks.push_back(track_indices[r]);
        }
    }

    for (size_t c = 0; c < cols; ++c) {
        if (!det_matched[c]) {
            out_unmatched_dets.push_back(det_indices[c]);
        }
    }
}

std::vector<TrackedObject> ByteTracker::update(const std::vector<Detection>& detections) {
    ++frame_id_;

    // 1. Predict all existing tracks forward via constant-velocity Kalman filter.
    for (auto& tr : tracks_) {
        tr.predict();
    }

    // 2. Partition detections into high-confidence (>= 0.45) and low-confidence (0.15..0.45).
    std::vector<size_t> high_dets;
    std::vector<size_t> low_dets;
    high_dets.reserve(detections.size());
    low_dets.reserve(detections.size());
    for (size_t i = 0; i < detections.size(); ++i) {
        const float sc = detections[i].score;
        if (sc >= config_.high_conf_thresh) {
            high_dets.push_back(i);
        } else if (sc >= config_.low_conf_thresh) {
            low_dets.push_back(i);
        }
    }

    // 3. Stage 1: Associate all active tracks (Tracked + Lost) with high-confidence detections.
    std::vector<size_t> all_track_indices(tracks_.size());
    std::iota(all_track_indices.begin(), all_track_indices.end(), size_t{0});

    std::vector<std::pair<size_t, size_t>> matches_1;
    std::vector<size_t> unmatched_tracks_1;
    std::vector<size_t> unmatched_high_dets;

    associateStage(
        all_track_indices,
        high_dets,
        detections,
        config_.match_iou_high,
        matches_1,
        unmatched_tracks_1,
        unmatched_high_dets
    );

    for (const auto& [tr_idx, det_idx] : matches_1) {
        tracks_[tr_idx].updateWithDetection(detections[det_idx]);
    }

    // 4. Stage 2: Associate remaining recently-tracked tracks with low-confidence detections.
    std::vector<size_t> stage2_tracks;
    std::vector<size_t> already_lost_tracks;
    for (size_t tr_idx : unmatched_tracks_1) {
        if (tracks_[tr_idx].state == TrackState::Tracked) {
            stage2_tracks.push_back(tr_idx);
        } else {
            already_lost_tracks.push_back(tr_idx);
        }
    }

    std::vector<std::pair<size_t, size_t>> matches_2;
    std::vector<size_t> unmatched_tracks_2;
    std::vector<size_t> unmatched_low_dets;

    associateStage(
        stage2_tracks,
        low_dets,
        detections,
        config_.match_iou_low,
        matches_2,
        unmatched_tracks_2,
        unmatched_low_dets
    );

    for (const auto& [tr_idx, det_idx] : matches_2) {
        tracks_[tr_idx].updateWithDetection(detections[det_idx]);
    }

    // 5. Mark unmatched tracks as Lost and increment lost_frames counter.
    for (size_t tr_idx : unmatched_tracks_2) {
        tracks_[tr_idx].state = TrackState::Lost;
        ++tracks_[tr_idx].lost_frames;
    }
    for (size_t tr_idx : already_lost_tracks) {
        tracks_[tr_idx].state = TrackState::Lost;
        ++tracks_[tr_idx].lost_frames;
    }

    // 6. Prune tracks exceeding max_lost_frames.
    tracks_.erase(
        std::remove_if(
            tracks_.begin(),
            tracks_.end(),
            [this](const STrack& tr) {
                return tr.lost_frames > config_.max_lost_frames;
            }
        ),
        tracks_.end()
    );

    // 7. Spawn new tracks for unmatched high-confidence detections.
    for (size_t det_idx : unmatched_high_dets) {
        const Detection& det = detections[det_idx];
        if (det.score >= config_.new_track_thresh) {
            STrack tr;
            tr.init(next_track_id_++, det);
            tracks_.push_back(std::move(tr));
        }
    }

    // 8. Emit active Tracked objects with bottom-center foot anchor points.
    std::vector<TrackedObject> output;
    output.reserve(tracks_.size());
    for (const auto& tr : tracks_) {
        if (tr.state == TrackState::Tracked) {
            TrackedObject obj;
            obj.track_id = tr.track_id;
            obj.box = tr.box;
            obj.foot_px = footFromBox(tr.box);
            obj.score = tr.score;
            obj.class_id = tr.class_id;
            obj.is_predicted = false;
            output.push_back(obj);
        }
    }
    return output;
}

} // namespace replaylark::vision
