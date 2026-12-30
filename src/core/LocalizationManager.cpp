#include "core/LocalizationManager.hpp"
#include "core/Logger.hpp"
#include "core/PortablePaths.hpp"

#include <nlohmann/json.hpp>

#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace replaylark {

namespace {

using json = nlohmann::json;

void flattenJsonObject(
    const json& node,
    const std::string& prefix,
    std::unordered_map<std::string, std::string>& out_map
) {
    if (!node.is_object()) {
        return;
    }
    for (const auto& [k, v] : node.items()) {
        const std::string full_key = prefix.empty() ? k : (prefix + "." + k);
        if (v.is_string()) {
            out_map[full_key] = v.get<std::string>();
        } else if (v.is_object()) {
            flattenJsonObject(v, full_key, out_map);
        }
    }
}

} // namespace

Result<void> LocalizationManager::loadLocaleFile(
    const std::filesystem::path& file_path,
    std::unordered_map<std::string, std::string>& out_map
) {
    out_map.clear();
    std::ifstream ifs(file_path, std::ios::binary);
    if (!ifs.is_open()) {
        return Result<void>::failure(
            ErrorCode::NotFound,
            "Locale file not found: " + PortablePaths::wideToUtf8(file_path.wstring())
        );
    }

    std::ostringstream ss;
    ss << ifs.rdbuf();

    try {
        const json root = json::parse(ss.str());
        flattenJsonObject(root, "", out_map);
    } catch (const std::exception& ex) {
        return Result<void>::failure(
            ErrorCode::ParseError,
            std::string("Failed to parse locale JSON: ") + ex.what()
        );
    }

    return Result<void>::success();
}

Result<void> LocalizationManager::initialize(
    const std::filesystem::path& locales_dir,
    const std::string& initial_language
) {
    locales_dir_ = locales_dir;
    warned_keys_.clear();

    const std::filesystem::path en_path = locales_dir_ / L"en.json";
    auto en_res = loadLocaleFile(en_path, fallback_strings_);
    if (!en_res.ok()) {
        return en_res;
    }

    return setLanguage(initial_language);
}

Result<void> LocalizationManager::setLanguage(const std::string& lang_code) {
    const std::string target = lang_code.empty() ? "en" : lang_code;
    warned_keys_.clear();

    if (target == "en") {
        active_strings_ = fallback_strings_;
        current_language_ = "en";
        return Result<void>::success();
    }

    const std::filesystem::path file_path =
        locales_dir_ / (PortablePaths::utf8ToWide(target) + L".json");
    std::unordered_map<std::string, std::string> loaded;
    auto res = loadLocaleFile(file_path, loaded);
    if (!res.ok()) {
        // Gracefully fall back to en.json rather than leaving UI untranslated.
        active_strings_ = fallback_strings_;
        current_language_ = "en";
        return res;
    }

    active_strings_ = std::move(loaded);
    current_language_ = target;
    return Result<void>::success();
}

std::string LocalizationManager::humanizeFallbackKey(const std::string& key) {
    if (key.empty()) {
        return "Untitled";
    }
    const size_t last_dot = key.rfind('.');
    const std::string token =
        (last_dot == std::string::npos) ? key : key.substr(last_dot + 1);
    if (token.empty()) {
        return "Untitled";
    }

    std::string out;
    out.reserve(token.size());
    bool capitalize_next = true;
    for (unsigned char ch : token) {
        if (ch == '_' || ch == '-') {
            if (!out.empty() && out.back() != ' ') {
                out.push_back(' ');
            }
            capitalize_next = true;
        } else {
            if (capitalize_next) {
                out.push_back(static_cast<char>(std::toupper(ch)));
                capitalize_next = false;
            } else {
                out.push_back(static_cast<char>(std::tolower(ch)));
            }
        }
    }
    return out.empty() ? "Untitled" : out;
}

bool LocalizationManager::hasKey(std::string_view key) const {
    const std::string k(key);
    const auto it_a = active_strings_.find(k);
    if (it_a != active_strings_.end() && !it_a->second.empty()) {
        return true;
    }
    const auto it_f = fallback_strings_.find(k);
    return it_f != fallback_strings_.end() && !it_f->second.empty();
}

std::string LocalizationManager::tr(const std::string& key) const {
    if (const auto it = active_strings_.find(key);
        it != active_strings_.end() && !it->second.empty()) {
        return it->second;
    }

    if (const auto it = fallback_strings_.find(key);
        it != fallback_strings_.end() && !it->second.empty()) {
        if (warned_keys_.insert(key).second) {
            Logger::warn("Missing locale key '{}' in '{}'; falling back to en.json", key, current_language_);
        }
        return it->second;
    }

    if (warned_keys_.insert(key).second) {
        Logger::warn("Missing locale key '{}' in '{}' and en.json; humanizing token", key, current_language_);
    }
    return humanizeFallbackKey(key);
}

std::string LocalizationManager::formatDistance(double meters, UnitSystem units) {
    char buf[64] = {};
    if (units == UnitSystem::Imperial) {
        const double yards = meters * 1.0936132983;
        std::snprintf(buf, sizeof(buf), "%.1f yd", yards);
    } else {
        std::snprintf(buf, sizeof(buf), "%.1f m", meters);
    }
    return std::string(buf);
}

std::string LocalizationManager::formatSpeed(double kmh, UnitSystem units) {
    char buf[64] = {};
    if (units == UnitSystem::Imperial) {
        const double mph = kmh * 0.6213711922;
        std::snprintf(buf, sizeof(buf), "%.1f mph", mph);
    } else {
        std::snprintf(buf, sizeof(buf), "%.1f km/h", kmh);
    }
    return std::string(buf);
}

} // namespace replaylark
