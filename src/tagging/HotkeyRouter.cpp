#include "tagging/HotkeyRouter.hpp"

#include <algorithm>
#include <cctype>
#include <map>

namespace replaylark {

namespace {

constexpr const char* kTagOverridePrefix = "tag.";

std::string toUpperAscii(const std::string& input) {
    std::string out = input;
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return out;
}

} // namespace

std::string HotkeyRouter::normalizeKeyName(const std::string& raw_key) {
    std::string trimmed = CodingBoardModel::normalizeHotkey(raw_key);
    if (trimmed.empty()) {
        return {};
    }

    const std::string upper = toUpperAscii(trimmed);
    if (upper == "CTRL+Z") {
        return "Ctrl+Z";
    }
    if (upper == "CTRL+Y") {
        return "Ctrl+Y";
    }
    if (upper == "CTRL+S") {
        return "Ctrl+S";
    }
    return trimmed;
}

bool HotkeyRouter::isReservedCoreKey(const std::string& hotkey) {
    const std::string norm = normalizeKeyName(hotkey);
    if (norm.empty()) {
        return false;
    }
    return norm == "Space" ||
           norm == "Left" ||
           norm == "Right" ||
           norm == "J" ||
           norm == "L" ||
           norm == "Ctrl+Z" ||
           norm == "Ctrl+Y" ||
           norm == "Ctrl+S";
}

HotkeyDispatchResult HotkeyRouter::routeKey(
    const HotkeyInput& input,
    HotkeyContextMode mode,
    const CodingBoardModel& board
) const {
    HotkeyDispatchResult res;
    const std::string key = normalizeKeyName(input.key);
    if (key.empty()) {
        res.action = HotkeyActionKind::None;
        return res;
    }

    // Never fire hotkeys when text input is focused or a modal dialog is open.
    if (mode == HotkeyContextMode::TextInputFocused || input.want_text_input) {
        res.action = HotkeyActionKind::Blocked;
        res.reason = "Text input is focused";
        return res;
    }
    if (input.modal_open) {
        res.action = HotkeyActionKind::Blocked;
        res.reason = "Modal dialog is open";
        return res;
    }

    // Handle Ctrl shortcuts (Undo, Redo, Save) and block tagging on Ctrl/Alt modifiers.
    if (input.ctrl || input.alt) {
        if (input.ctrl && !input.alt && !input.shift) {
            if (key == "Z") {
                res.action = HotkeyActionKind::EditUndo;
                return res;
            }
            if (key == "Y") {
                res.action = HotkeyActionKind::EditRedo;
                return res;
            }
            if (key == "S") {
                res.action = HotkeyActionKind::FileSave;
                return res;
            }
        }
        res.action = HotkeyActionKind::Blocked;
        res.reason = "Modifier key (Ctrl/Alt) held";
        return res;
    }

    // Core transport keys are always routed before coding board triggers.
    if (key == play_pause_key_ || key == "Space") {
        res.action = HotkeyActionKind::TransportPlayPause;
        return res;
    }
    if (key == step_back_key_ || key == "Left") {
        res.action = HotkeyActionKind::TransportStepBack;
        return res;
    }
    if (key == step_forward_key_ || key == "Right") {
        res.action = HotkeyActionKind::TransportStepForward;
        return res;
    }
    if (key == shuttle_reverse_key_ || key == "J") {
        res.action = HotkeyActionKind::TransportShuttleReverse;
        return res;
    }
    if (key == shuttle_forward_key_ || key == "L") {
        res.action = HotkeyActionKind::TransportShuttleForward;
        return res;
    }

    // Coding board single-key triggers are active only in Tagging mode.
    if (mode != HotkeyContextMode::Tagging) {
        res.action = HotkeyActionKind::None;
        return res;
    }

    for (const auto& btn : board.buttons()) {
        const std::string effective = effectiveHotkeyForButton(btn);
        if (!effective.empty() && effective == key && !isReservedCoreKey(effective)) {
            res.action = HotkeyActionKind::TriggerTagButton;
            res.button_id = btn.id;
            return res;
        }
    }

    res.action = HotkeyActionKind::None;
    return res;
}

std::vector<HotkeyConflict> HotkeyRouter::validateBoardBindings(const CodingBoardModel& board) const {
    std::vector<HotkeyConflict> conflicts;
    std::map<std::string, const TagButton*> seen_keys;

    for (const auto& btn : board.buttons()) {
        const std::string hk = effectiveHotkeyForButton(btn);
        if (hk.empty()) {
            continue;
        }

        if (isReservedCoreKey(hk)) {
            HotkeyConflict c;
            c.hotkey = hk;
            c.button_id = btn.id;
            c.button_label = btn.label;
            c.is_reserved_conflict = true;
            c.message = "Hotkey '" + hk + "' on button '" + btn.label +
                        "' conflicts with a reserved core transport/edit shortcut.";
            conflicts.push_back(std::move(c));
            continue;
        }

        const auto it = seen_keys.find(hk);
        if (it != seen_keys.end()) {
            HotkeyConflict c;
            c.hotkey = hk;
            c.button_id = btn.id;
            c.button_label = btn.label;
            c.is_reserved_conflict = false;
            c.message = "Hotkey '" + hk + "' is duplicated between '" +
                        it->second->label + "' and '" + btn.label + "'.";
            conflicts.push_back(std::move(c));
        } else {
            seen_keys[hk] = &btn;
        }
    }

    return conflicts;
}

std::optional<std::string> HotkeyRouter::checkBindingConflict(
    const CodingBoardModel& board,
    const std::string& candidate_hotkey,
    const std::string& ignore_button_id
) const {
    const std::string hk = normalizeKeyName(candidate_hotkey);
    if (hk.empty()) {
        return std::nullopt;
    }

    if (isReservedCoreKey(hk)) {
        return "Hotkey '" + hk + "' is reserved for core transport or undo/save controls.";
    }

    for (const auto& btn : board.buttons()) {
        if (!ignore_button_id.empty() && btn.id == ignore_button_id) {
            continue;
        }
        if (effectiveHotkeyForButton(btn) == hk) {
            return "Hotkey '" + hk + "' is already assigned to '" + btn.label + "'.";
        }
    }

    return std::nullopt;
}

void HotkeyRouter::setButtonHotkeyOverride(const std::string& button_id, const std::string& hotkey) {
    if (button_id.empty()) {
        return;
    }
    const std::string norm = normalizeKeyName(hotkey);
    if (norm.empty()) {
        button_overrides_.erase(button_id);
    } else {
        button_overrides_[button_id] = norm;
    }
}

void HotkeyRouter::clearButtonHotkeyOverride(const std::string& button_id) {
    button_overrides_.erase(button_id);
}

std::string HotkeyRouter::effectiveHotkeyForButton(const TagButton& button) const {
    const auto it = button_overrides_.find(button.id);
    if (it != button_overrides_.end()) {
        return it->second;
    }
    return normalizeKeyName(button.hotkey);
}

void HotkeyRouter::loadOverridesFromSettings(const SettingsManager& settings) {
    button_overrides_.clear();
    const auto& bindings = settings.settings().bindings;

    auto findKey = [&](const std::string& action, const std::string& fallback) {
        const auto it = bindings.find(action);
        if (it != bindings.end() && !it->second.empty()) {
            return normalizeKeyName(it->second);
        }
        return fallback;
    };

    play_pause_key_ = findKey("play_pause", "Space");
    step_back_key_ = findKey("step_back", "Left");
    step_forward_key_ = findKey("step_forward", "Right");
    shuttle_reverse_key_ = findKey("shuttle_reverse", "J");
    shuttle_forward_key_ = findKey("shuttle_forward", "L");

    const std::string prefix(kTagOverridePrefix);
    for (const auto& [k, v] : bindings) {
        if (k.rfind(prefix, 0) == 0 && k.size() > prefix.size() && !v.empty()) {
            const std::string button_id = k.substr(prefix.size());
            button_overrides_[button_id] = normalizeKeyName(v);
        }
    }
}

void HotkeyRouter::saveOverridesToSettings(SettingsManager& settings) const {
    auto& bindings = settings.mutableSettings().bindings;

    // Remove stale tag.* overrides before writing current map.
    const std::string prefix(kTagOverridePrefix);
    for (auto it = bindings.begin(); it != bindings.end(); ) {
        if (it->first.rfind(prefix, 0) == 0) {
            it = bindings.erase(it);
        } else {
            ++it;
        }
    }

    bindings["play_pause"] = play_pause_key_;
    bindings["step_back"] = step_back_key_;
    bindings["step_forward"] = step_forward_key_;
    bindings["shuttle_reverse"] = shuttle_reverse_key_;
    bindings["shuttle_forward"] = shuttle_forward_key_;

    for (const auto& [button_id, hk] : button_overrides_) {
        if (!hk.empty()) {
            bindings[prefix + button_id] = hk;
        }
    }
}

} // namespace replaylark
