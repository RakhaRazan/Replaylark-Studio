#pragma once

#include "core/Types.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace replaylark {

class LocalizationManager {
public:
    Result<void> initialize(
        const std::filesystem::path& locales_dir,
        const std::string& initial_language = "en"
    );

    Result<void> setLanguage(const std::string& lang_code);
    const std::string& currentLanguage() const noexcept { return current_language_; }

    // Translates key with Anti-Leak Guard: active -> en fallback -> humanized trailing token.
    std::string tr(const std::string& key) const;

    // Returns true if key exists in active or fallback locale dictionary (without Anti-Leak Guard).
    bool hasKey(std::string_view key) const;

    // Measurement formatting helpers (metric vs imperial).
    static std::string formatDistance(double meters, UnitSystem units = UnitSystem::Metric);
    static std::string formatSpeed(double kmh, UnitSystem units = UnitSystem::Metric);

    // Humanizes a dotted key's trailing token ("toolbar.stop_frame" -> "Stop Frame").
    static std::string humanizeFallbackKey(const std::string& key);

    size_t activeKeyCount() const noexcept { return active_strings_.size(); }
    size_t fallbackKeyCount() const noexcept { return fallback_strings_.size(); }

private:
    static Result<void> loadLocaleFile(
        const std::filesystem::path& file_path,
        std::unordered_map<std::string, std::string>& out_map
    );

    std::filesystem::path locales_dir_;
    std::string current_language_ = "en";
    std::unordered_map<std::string, std::string> fallback_strings_;
    std::unordered_map<std::string, std::string> active_strings_;
    mutable std::unordered_set<std::string> warned_keys_;
};

} // namespace replaylark
