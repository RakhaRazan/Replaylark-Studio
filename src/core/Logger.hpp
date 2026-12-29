#pragma once

#include "core/Types.hpp"

#include <spdlog/spdlog.h>

#include <filesystem>
#include <memory>
#include <utility>

namespace replaylark {

class Logger {
public:
    static Result<void> initialize(const std::filesystem::path& logs_dir);
    static void shutdown();

    static std::shared_ptr<spdlog::logger> get();

    template <typename... Args>
    static void info(spdlog::format_string_t<Args...> fmt, Args&&... args) {
        if (auto lg = get()) {
            lg->info(fmt, std::forward<Args>(args)...);
        }
    }

    template <typename... Args>
    static void warn(spdlog::format_string_t<Args...> fmt, Args&&... args) {
        if (auto lg = get()) {
            lg->warn(fmt, std::forward<Args>(args)...);
        }
    }

    template <typename... Args>
    static void error(spdlog::format_string_t<Args...> fmt, Args&&... args) {
        if (auto lg = get()) {
            lg->error(fmt, std::forward<Args>(args)...);
        }
    }

private:
    static void installCrashHandler(const std::filesystem::path& logs_dir);
};

} // namespace replaylark
