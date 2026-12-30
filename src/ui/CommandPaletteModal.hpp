#pragma once

#include "core/LocalizationManager.hpp"
#include "ui/ThemeManager.hpp"

#include <functional>
#include <string>
#include <vector>

namespace replaylark {

enum class PaletteCategory : int {
    Clips = 0,
    Workspaces = 1,
    Actions = 2,
    Settings = 3
};

struct CommandPaletteItem {
    PaletteCategory category = PaletteCategory::Actions;
    std::string id;
    std::string title;
    std::string subtitle;
    std::string search_text;
    std::string shortcut;
    const char* icon = nullptr;
    bool enabled = true;
    std::function<void()> on_execute;
};

// Global Ctrl+K Quick Action & Clip Palette modal.
class CommandPaletteModal {
public:
    CommandPaletteModal() = default;

    void open();
    void close();
    void toggle();
    bool isOpen() const noexcept { return is_open_; }

    // Call once per frame from AppShell::renderOneFrame().
    // Executes any action queued from the previous frame cleanly after popup close.
    void render(
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        const std::vector<CommandPaletteItem>& items
    );

    // Pure case-insensitive fuzzy scoring helper (prefix > word-boundary > substring > subsequence).
    // Returns 0 when query does not match candidate.
    static int fuzzyScore(const std::string& query, const std::string& candidate);

private:
    bool is_open_ = false;
    bool open_popup_req_ = false;
    bool focus_input_req_ = false;
    char query_buf_[160] = "";
    int selected_index_ = 0;
    std::string last_query_;
    std::function<void()> pending_action_;
};

} // namespace replaylark
