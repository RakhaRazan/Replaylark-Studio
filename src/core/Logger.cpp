#include "core/Logger.hpp"
#include "core/PortablePaths.hpp"
#include "core/Win32Raii.hpp"

#include <windows.h>
#include <dbghelp.h>

#include <spdlog/sinks/daily_file_sink.h>

#include <mutex>
#include <string>

namespace replaylark {

namespace {

std::mutex g_logger_mutex;
std::shared_ptr<spdlog::logger> g_logger;
std::wstring g_crash_logs_dir;

LONG WINAPI unhandledExceptionFilter(EXCEPTION_POINTERS* exception_ptrs) {
    if (!g_crash_logs_dir.empty()) {
        SYSTEMTIME st{};
        ::GetLocalTime(&st);

        wchar_t filename[128] = {};
        ::wsprintfW(
            filename,
            L"crash_%04u%02u%02u_%02u%02u%02u_%lu.dmp",
            st.wYear, st.wMonth, st.wDay,
            st.wHour, st.wMinute, st.wSecond,
            ::GetCurrentProcessId()
        );

        const std::filesystem::path dump_path =
            std::filesystem::path(g_crash_logs_dir) / filename;
        const std::wstring long_dump = PortablePaths::toWin32LongPath(dump_path);

        UniqueHandle dump_file(::CreateFileW(
            long_dump.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr
        ));

        if (dump_file.valid()) {
            MINIDUMP_EXCEPTION_INFORMATION mei{};
            mei.ThreadId = ::GetCurrentThreadId();
            mei.ExceptionPointers = exception_ptrs;
            mei.ClientPointers = FALSE;

            ::MiniDumpWriteDump(
                ::GetCurrentProcess(),
                ::GetCurrentProcessId(),
                dump_file.get(),
                MiniDumpNormal,
                exception_ptrs ? &mei : nullptr,
                nullptr,
                nullptr
            );
        }
    }

    if (auto lg = Logger::get()) {
        lg->critical("Unhandled Win32 exception captured; minidump written.");
        lg->flush();
    }

    return EXCEPTION_EXECUTE_HANDLER;
}

} // namespace

void Logger::installCrashHandler(const std::filesystem::path& logs_dir) {
    g_crash_logs_dir = logs_dir.wstring();
    ::SetUnhandledExceptionFilter(&unhandledExceptionFilter);
}

Result<void> Logger::initialize(const std::filesystem::path& logs_dir) {
    std::lock_guard<std::mutex> lock(g_logger_mutex);

    std::error_code ec;
    std::filesystem::create_directories(logs_dir, ec);
    if (ec) {
        return Result<void>::failure(
            ErrorCode::IoError,
            "Failed to create logs directory: " + ec.message()
        );
    }

    installCrashHandler(logs_dir);

    try {
        const std::filesystem::path log_file = logs_dir / L"replaylark.log";
#ifdef SPDLOG_WCHAR_FILENAMES
        const spdlog::filename_t sink_path = log_file.wstring();
#else
        const spdlog::filename_t sink_path = PortablePaths::wideToUtf8(log_file.wstring());
#endif
        auto sink = std::make_shared<spdlog::sinks::daily_file_sink_mt>(
            sink_path, 0, 0, false, 14
        );
        auto logger = std::make_shared<spdlog::logger>("replaylark", sink);
        logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] [tid %t] %v");
        logger->set_level(spdlog::level::info);
        logger->flush_on(spdlog::level::warn);

        g_logger = std::move(logger);
    } catch (const std::exception& ex) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            std::string("Failed to initialize spdlog daily sink: ") + ex.what()
        );
    }

    return Result<void>::success();
}

void Logger::shutdown() {
    std::lock_guard<std::mutex> lock(g_logger_mutex);
    if (g_logger) {
        g_logger->flush();
        g_logger.reset();
    }
    spdlog::shutdown();
}

std::shared_ptr<spdlog::logger> Logger::get() {
    std::lock_guard<std::mutex> lock(g_logger_mutex);
    return g_logger;
}

} // namespace replaylark
