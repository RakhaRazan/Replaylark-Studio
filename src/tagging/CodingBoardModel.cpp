#include "tagging/CodingBoardModel.hpp"

#include "data/CodingBoardSerializer.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <utility>

namespace replaylark {

namespace {

std::string trimAscii(const std::string& raw) {
    size_t start = 0;
    while (start < raw.size() && std::isspace(static_cast<unsigned char>(raw[start])) != 0) {
        ++start;
    }
    size_t end = raw.size();
    while (end > start && std::isspace(static_cast<unsigned char>(raw[end - 1])) != 0) {
        --end;
    }
    return raw.substr(start, end - start);
}

std::string makeMetaKeyForBoard(const std::string& board_id) {
    return "coding_board_layout_" + board_id;
}

} // namespace

CodingBoardModel::CodingBoardModel()
    : phase_sort_order_(defaultPhaseSortOrder()) {}

std::vector<std::string> CodingBoardModel::defaultPhaseSortOrder() {
    return {
        "Attacking",
        "Transition",
        "Defending",
        "Set Pieces",
        "Individual"
    };
}

std::string CodingBoardModel::normalizeHotkey(const std::string& hotkey) {
    std::string trimmed = trimAscii(hotkey);
    if (trimmed.empty()) {
        return {};
    }

    std::string upper = trimmed;
    std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });

    if (upper == "SPACE" || upper == "SPACEBAR") {
        return "Space";
    }
    if (upper == "LEFT" || upper == "ARROWLEFT") {
        return "Left";
    }
    if (upper == "RIGHT" || upper == "ARROWRIGHT") {
        return "Right";
    }
    if (upper == "UP" || upper == "ARROWUP") {
        return "Up";
    }
    if (upper == "DOWN" || upper == "ARROWDOWN") {
        return "Down";
    }
    return upper;
}

void CodingBoardModel::setColumns(int columns) {
    columns_ = std::clamp(columns, kMinColumns, kMaxColumns);
}

void CodingBoardModel::setPhaseSortOrder(std::vector<std::string> order) {
    if (order.empty()) {
        phase_sort_order_ = defaultPhaseSortOrder();
    } else {
        phase_sort_order_ = std::move(order);
    }
}

void CodingBoardModel::setDefaultRollMs(TimecodeMs pre_roll_ms, TimecodeMs post_roll_ms) {
    default_pre_roll_ms_ = std::max<TimecodeMs>(0, pre_roll_ms);
    default_post_roll_ms_ = std::max<TimecodeMs>(0, post_roll_ms);
}

Result<std::string> CodingBoardModel::addButton(TagButton button) {
    if (button.label.empty()) {
        return Result<std::string>::failure(
            ErrorCode::InvalidArgument,
            "TagButton label must not be empty"
        );
    }

    if (button.id.empty()) {
        button.id = generateButtonId();
    } else if (findButtonById(button.id).has_value()) {
        return Result<std::string>::failure(
            ErrorCode::InvalidArgument,
            "Duplicate TagButton id: " + button.id
        );
    }

    button.board_id = board_id_;
    if (button.category_id.empty()) {
        button.category_id = button.group_name.empty() ? "general" : button.group_name;
    }
    if (button.group_name.empty()) {
        button.group_name = button.category_id;
    }
    if (button.event_id.empty()) {
        button.event_id = button.id;
    }
    if (button.color_hex.empty()) {
        button.color_hex = "#5B4CE6";
    }

    button.hotkey = normalizeHotkey(button.hotkey);
    button.pre_roll_ms = std::max<TimecodeMs>(0, button.pre_roll_ms);
    button.post_roll_ms = std::max<TimecodeMs>(0, button.post_roll_ms);
    button.sort_order = static_cast<int>(buttons_.size());

    const std::string created_id = button.id;
    buttons_.push_back(std::move(button));
    return Result<std::string>::success(created_id);
}

Result<void> CodingBoardModel::updateButton(const TagButton& button) {
    if (button.id.empty()) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "TagButton id must not be empty"
        );
    }
    if (button.label.empty()) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "TagButton label must not be empty"
        );
    }

    for (auto& existing : buttons_) {
        if (existing.id == button.id) {
            const int preserved_order = existing.sort_order;
            existing = button;
            existing.board_id = board_id_;
            existing.hotkey = normalizeHotkey(button.hotkey);
            existing.pre_roll_ms = std::max<TimecodeMs>(0, button.pre_roll_ms);
            existing.post_roll_ms = std::max<TimecodeMs>(0, button.post_roll_ms);
            if (existing.sort_order < 0) {
                existing.sort_order = preserved_order;
            }
            return Result<void>::success();
        }
    }

    return Result<void>::failure(
        ErrorCode::NotFound,
        "TagButton not found: " + button.id
    );
}

Result<void> CodingBoardModel::removeButton(const std::string& button_id) {
    const auto it = std::find_if(buttons_.begin(), buttons_.end(), [&](const TagButton& b) {
        return b.id == button_id;
    });
    if (it == buttons_.end()) {
        return Result<void>::failure(
            ErrorCode::NotFound,
            "TagButton not found: " + button_id
        );
    }

    buttons_.erase(it);
    pending_clips_.erase(button_id);
    normalizeSortOrders();
    return Result<void>::success();
}

Result<void> CodingBoardModel::reorderButton(const std::string& button_id, int new_index) {
    const auto it = std::find_if(buttons_.begin(), buttons_.end(), [&](const TagButton& b) {
        return b.id == button_id;
    });
    if (it == buttons_.end()) {
        return Result<void>::failure(
            ErrorCode::NotFound,
            "TagButton not found: " + button_id
        );
    }

    if (buttons_.size() <= 1) {
        normalizeSortOrders();
        return Result<void>::success();
    }

    const int clamped_index = std::clamp(new_index, 0, static_cast<int>(buttons_.size()) - 1);
    TagButton moved = std::move(*it);
    buttons_.erase(it);
    buttons_.insert(buttons_.begin() + clamped_index, std::move(moved));
    normalizeSortOrders();
    return Result<void>::success();
}

std::optional<TagButton> CodingBoardModel::findButtonById(const std::string& button_id) const {
    for (const auto& btn : buttons_) {
        if (btn.id == button_id) {
            return btn;
        }
    }
    return std::nullopt;
}

std::optional<TagButton> CodingBoardModel::findButtonByHotkey(const std::string& hotkey) const {
    const std::string normalized = normalizeHotkey(hotkey);
    if (normalized.empty()) {
        return std::nullopt;
    }
    for (const auto& btn : buttons_) {
        if (normalizeHotkey(btn.hotkey) == normalized) {
            return btn;
        }
    }
    return std::nullopt;
}

std::optional<TagButton> CodingBoardModel::findHotkeyConflict(
    const std::string& hotkey,
    const std::string& ignore_button_id
) const {
    const std::string normalized = normalizeHotkey(hotkey);
    if (normalized.empty()) {
        return std::nullopt;
    }
    for (const auto& btn : buttons_) {
        if (!ignore_button_id.empty() && btn.id == ignore_button_id) {
            continue;
        }
        if (normalizeHotkey(btn.hotkey) == normalized) {
            return btn;
        }
    }
    return std::nullopt;
}

Result<TriggerClipResult> CodingBoardModel::triggerButton(
    const std::string& button_id,
    TimecodeMs playhead_ms,
    TimecodeMs media_duration_ms
) {
    if (media_duration_ms <= 0) {
        return Result<TriggerClipResult>::failure(
            ErrorCode::InvalidArgument,
            "media_duration_ms must be > 0"
        );
    }

    const auto btn_opt = findButtonById(button_id);
    if (!btn_opt.has_value()) {
        return Result<TriggerClipResult>::failure(
            ErrorCode::NotFound,
            "TagButton not found: " + button_id
        );
    }

    const TagButton& btn = *btn_opt;
    const TimecodeMs clamped_playhead = std::clamp<TimecodeMs>(playhead_ms, 0, media_duration_ms);
    const bool use_live_toggle = global_live_toggle_mode_ || btn.is_toggle_mode;

    TriggerClipResult result;
    result.button_id = btn.id;
    result.category_id = btn.category_id;
    result.group_name = btn.group_name;
    result.event_code = btn.event_id;
    result.label = btn.label;
    result.color_hex = btn.color_hex;

    if (!use_live_toggle) {
        // Auto Pre/Post-Roll Mode: immediate bounded capture.
        TimecodeMs in_ms = std::max<TimecodeMs>(0, clamped_playhead - btn.pre_roll_ms);
        TimecodeMs out_ms = std::min<TimecodeMs>(media_duration_ms, clamped_playhead + btn.post_roll_ms);

        const TimecodeMs min_dur = std::min<TimecodeMs>(kMinAutoClipDurationMs, media_duration_ms);
        if (out_ms - in_ms < min_dur) {
            out_ms = std::min<TimecodeMs>(media_duration_ms, in_ms + min_dur);
            if (out_ms - in_ms < min_dur) {
                in_ms = std::max<TimecodeMs>(0, out_ms - min_dur);
            }
        }

        result.completed = true;
        result.opened_pending = false;
        result.in_ms = in_ms;
        result.out_ms = out_ms;
        return Result<TriggerClipResult>::success(std::move(result));
    }

    // Live Toggle Mode: first press opens pending clip, second press closes and commits.
    const auto pending_it = pending_clips_.find(btn.id);
    if (pending_it == pending_clips_.end()) {
        PendingLiveClip pending;
        pending.button_id = btn.id;
        pending.category_id = btn.category_id;
        pending.group_name = btn.group_name;
        pending.event_code = btn.event_id;
        pending.label = btn.label;
        pending.color_hex = btn.color_hex;
        pending.start_ms = clamped_playhead;
        pending_clips_[btn.id] = pending;

        result.completed = false;
        result.opened_pending = true;
        result.in_ms = clamped_playhead;
        result.out_ms = clamped_playhead;
        return Result<TriggerClipResult>::success(std::move(result));
    }

    TimecodeMs start_ms = pending_it->second.start_ms;
    TimecodeMs end_ms = clamped_playhead;
    pending_clips_.erase(pending_it);

    if (end_ms < start_ms) {
        std::swap(start_ms, end_ms);
    }

    const TimecodeMs min_toggle_dur = std::min<TimecodeMs>(
        kMinLiveToggleDurationMs,
        media_duration_ms
    );
    if (end_ms - start_ms < min_toggle_dur) {
        end_ms = std::min<TimecodeMs>(media_duration_ms, start_ms + min_toggle_dur);
        if (end_ms - start_ms < min_toggle_dur) {
            start_ms = std::max<TimecodeMs>(0, end_ms - min_toggle_dur);
        }
    }

    result.completed = true;
    result.opened_pending = false;
    result.in_ms = start_ms;
    result.out_ms = end_ms;
    return Result<TriggerClipResult>::success(std::move(result));
}

bool CodingBoardModel::hasPendingClip(const std::string& button_id) const {
    return pending_clips_.find(button_id) != pending_clips_.end();
}

std::optional<PendingLiveClip> CodingBoardModel::pendingClip(const std::string& button_id) const {
    const auto it = pending_clips_.find(button_id);
    if (it == pending_clips_.end()) {
        return std::nullopt;
    }
    return it->second;
}

void CodingBoardModel::cancelPendingClip(const std::string& button_id) {
    pending_clips_.erase(button_id);
}

void CodingBoardModel::cancelAllPendingClips() {
    pending_clips_.clear();
}

CodingBoardData CodingBoardModel::toBoardData(bool is_active) const {
    CodingBoardData data;
    data.id = board_id_;
    data.template_id = template_id_;
    data.name = name_;
    data.description = description_;
    data.default_lead_seconds = static_cast<double>(default_pre_roll_ms_) / 1000.0;
    data.default_lag_seconds = static_cast<double>(default_post_roll_ms_) / 1000.0;
    data.is_active = is_active;

    data.buttons.reserve(buttons_.size());
    for (size_t i = 0; i < buttons_.size(); ++i) {
        const auto& btn = buttons_[i];
        TagButtonRow row;
        row.id = btn.id;
        row.board_id = board_id_;
        row.category_id = btn.category_id;
        row.category_name = btn.group_name;
        row.category_color = btn.color_hex;
        row.event_id = btn.event_id;
        row.label = btn.label;
        row.hotkey = btn.hotkey;
        row.mode = btn.is_toggle_mode ? "toggle" : "lead_lag";
        row.lead_seconds = static_cast<double>(btn.pre_roll_ms) / 1000.0;
        row.lag_seconds = static_cast<double>(btn.post_roll_ms) / 1000.0;
        row.sort_order = static_cast<int>(i);
        data.buttons.push_back(std::move(row));
    }
    return data;
}

void CodingBoardModel::fromBoardData(const CodingBoardData& data) {
    board_id_ = data.id.empty() ? "board_default" : data.id;
    template_id_ = data.template_id;
    name_ = data.name;
    description_ = data.description;
    default_pre_roll_ms_ = static_cast<TimecodeMs>(std::llround(
        std::max(0.0, data.default_lead_seconds) * 1000.0
    ));
    default_post_roll_ms_ = static_cast<TimecodeMs>(std::llround(
        std::max(0.0, data.default_lag_seconds) * 1000.0
    ));

    buttons_.clear();
    pending_clips_.clear();
    buttons_.reserve(data.buttons.size());
    for (const auto& row : data.buttons) {
        TagButton btn;
        btn.id = row.id;
        btn.board_id = board_id_;
        btn.category_id = row.category_id;
        btn.group_name = row.category_name.empty() ? row.category_id : row.category_name;
        btn.color_hex = row.category_color.empty() ? "#5B4CE6" : row.category_color;
        btn.event_id = row.event_id;
        btn.label = row.label;
        btn.hotkey = normalizeHotkey(row.hotkey);
        btn.is_toggle_mode = (row.mode == "toggle");
        btn.pre_roll_ms = static_cast<TimecodeMs>(std::llround(
            std::max(0.0, row.lead_seconds) * 1000.0
        ));
        btn.post_roll_ms = static_cast<TimecodeMs>(std::llround(
            std::max(0.0, row.lag_seconds) * 1000.0
        ));
        btn.sort_order = row.sort_order;
        buttons_.push_back(std::move(btn));
    }

    std::stable_sort(buttons_.begin(), buttons_.end(), [](const TagButton& a, const TagButton& b) {
        return a.sort_order < b.sort_order;
    });
    normalizeSortOrders();
}

Result<void> CodingBoardModel::saveToDatabase(ProjectDatabase& db, bool set_active) const {
    const CodingBoardData data = toBoardData(set_active);
    auto save_res = db.saveBoard(data, set_active);
    if (!save_res.ok()) {
        return save_res;
    }

    nlohmann::json layout_json = {
        {"columns", columns_},
        {"phase_sort_order", phase_sort_order_}
    };
    return db.updateProjectMeta(makeMetaKeyForBoard(board_id_), layout_json.dump());
}

Result<bool> CodingBoardModel::loadFromDatabase(const ProjectDatabase& db) {
    auto board_res = db.loadActiveBoard();
    if (!board_res.ok()) {
        return Result<bool>::failure(board_res.error().code, board_res.error().message);
    }
    if (!board_res.value().has_value()) {
        return Result<bool>::success(false);
    }

    fromBoardData(*board_res.value());

    const auto meta_res = db.loadProjectMeta();
    if (meta_res.ok()) {
        const auto it = meta_res.value().find(makeMetaKeyForBoard(board_id_));
        if (it != meta_res.value().end()) {
            const auto parsed = nlohmann::json::parse(it->second, nullptr, false);
            if (!parsed.is_discarded() && parsed.is_object()) {
                if (parsed.contains("columns") && parsed["columns"].is_number_integer()) {
                    setColumns(parsed["columns"].get<int>());
                }
                if (parsed.contains("phase_sort_order") && parsed["phase_sort_order"].is_array()) {
                    std::vector<std::string> order;
                    for (const auto& item : parsed["phase_sort_order"]) {
                        if (item.is_string()) {
                            order.push_back(item.get<std::string>());
                        }
                    }
                    if (!order.empty()) {
                        phase_sort_order_ = std::move(order);
                    }
                }
            }
        }
    }

    return Result<bool>::success(true);
}

Result<void> CodingBoardModel::loadTemplateFromFile(const std::filesystem::path& template_path) {
    auto load_res = CodingBoardSerializer::loadFromFile(template_path);
    if (!load_res.ok()) {
        return Result<void>::failure(load_res.error().code, load_res.error().message);
    }
    fromBoardData(load_res.value());
    return Result<void>::success();
}

Result<void> CodingBoardModel::loadBuiltInTemplate(
    const std::filesystem::path& templates_dir,
    const std::string& template_filename
) {
    const std::filesystem::path full_path = templates_dir / template_filename;
    return loadTemplateFromFile(full_path);
}

void CodingBoardModel::normalizeSortOrders() {
    for (size_t i = 0; i < buttons_.size(); ++i) {
        buttons_[i].sort_order = static_cast<int>(i);
    }
}

std::string CodingBoardModel::generateButtonId() const {
    size_t idx = buttons_.size() + 1;
    while (true) {
        std::string candidate = board_id_ + "_btn_" + std::to_string(idx);
        if (!findButtonById(candidate).has_value()) {
            return candidate;
        }
        ++idx;
    }
}

} // namespace replaylark
