#pragma once

#include "core/SettingsManager.hpp"
#include "tagging/CodingBoardModel.hpp"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace replaylark {

enum class HotkeyContextMode {
    Tagging,
    Editor,
    TextInputFocused
};

struct HotkeyInput {
    std::string key;
    bool ctrl = false;
    bool alt = false;
    bool shift = false;
    bool want_text_input = false;
    bool modal_open = false;
};

enum class HotkeyActionKind {
    None,
    Blocked,
    TransportPlayPause,
    TransportStepBack,
    TransportStepForward,
    TransportShuttleReverse,
    TransportShuttleForward,
    EditUndo,
    EditRedo,
    FileSave,
    TriggerTagButton
};

struct HotkeyDispatchResult {
    HotkeyActionKind action = HotkeyActionKind::None;
    std::string button_id;
    std::string reason;
};

struct HotkeyConflict {
    std::string hotkey;
    std::string button_id;
    std::string button_label;
    std::string message;
    bool is_reserved_conflict = false;
};

class HotkeyRouter {
public:
    HotkeyRouter() = default;

    // Routes a key press based on active workspace mode and UI focus state.
    HotkeyDispatchResult routeKey(
        const HotkeyInput& input,
        HotkeyContextMode mode,
        const CodingBoardModel& board
    ) const;

    // Validates all board button hotkeys (considering overrides) against reserved keys and duplicates.
    std::vector<HotkeyConflict> validateBoardBindings(const CodingBoardModel& board) const;

    // Checks a candidate hotkey for a single button, returning a human-readable warning if conflicted.
    std::optional<std::string> checkBindingConflict(
        const CodingBoardModel& board,
        const std::string& candidate_hotkey,
        const std::string& ignore_button_id = ""
    ) const;

    // Per-button hotkey overrides persisted via SettingsManager.
    void setButtonHotkeyOverride(const std::string& button_id, const std::string& hotkey);
    void clearButtonHotkeyOverride(const std::string& button_id);
    std::string effectiveHotkeyForButton(const TagButton& button) const;

    // Transport binding overrides (core keys remain reserved for tagging safety).
    void loadOverridesFromSettings(const SettingsManager& settings);
    void saveOverridesToSettings(SettingsManager& settings) const;

    static bool isReservedCoreKey(const std::string& hotkey);
    static std::string normalizeKeyName(const std::string& raw_key);

private:
    std::map<std::string, std::string> button_overrides_; // button_id -> normalized hotkey
    std::string play_pause_key_ = "Space";
    std::string step_back_key_ = "Left";
    std::string step_forward_key_ = "Right";
    std::string shuttle_reverse_key_ = "J";
    std::string shuttle_forward_key_ = "L";
};

} // namespace replaylark
