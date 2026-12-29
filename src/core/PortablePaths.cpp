#include "core/PortablePaths.hpp"
#include "core/Win32Raii.hpp"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <cwctype>
#include <limits>
#include <vector>

namespace replaylark {

namespace {

bool equalsIgnoreCaseAscii(const std::wstring& a, const wchar_t* b) {
    size_t i = 0;
    for (; b[i] != L'\0'; ++i) {
        if (i >= a.size()) {
            return false;
        }
        const wchar_t ca = static_cast<wchar_t>(std::towupper(a[i]));
        const wchar_t cb = static_cast<wchar_t>(std::towupper(b[i]));
        if (ca != cb) {
            return false;
        }
    }
    return i == a.size();
}

bool isReservedNtfsDeviceName(const std::wstring& stem) {
    static constexpr std::array<const wchar_t*, 22> kReserved = {
        L"CON", L"PRN", L"AUX", L"NUL",
        L"COM1", L"COM2", L"COM3", L"COM4", L"COM5", L"COM6", L"COM7", L"COM8", L"COM9",
        L"LPT1", L"LPT2", L"LPT3", L"LPT4", L"LPT5", L"LPT6", L"LPT7", L"LPT8", L"LPT9"
    };
    for (const wchar_t* reserved : kReserved) {
        if (equalsIgnoreCaseAscii(stem, reserved)) {
            return true;
        }
    }
    return false;
}

} // namespace

std::string PortablePaths::wideToUtf8(const std::wstring& wide) {
    if (wide.empty()) {
        return {};
    }
    const int needed = ::WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
        nullptr, 0, nullptr, nullptr
    );
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    ::WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
        out.data(), needed, nullptr, nullptr
    );
    return out;
}

std::wstring PortablePaths::utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = ::MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
        nullptr, 0
    );
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    ::MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
        out.data(), needed
    );
    return out;
}

std::wstring PortablePaths::toWin32LongPath(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::path abs_path = std::filesystem::absolute(path, ec);
    std::wstring native = (ec ? path : abs_path).lexically_normal().wstring();

    if (native.size() < 240) {
        return native;
    }
    if (native.rfind(L"\\\\?\\", 0) == 0) {
        return native;
    }
    if (native.rfind(L"\\\\", 0) == 0) {
        return L"\\\\?\\UNC\\" + native.substr(2);
    }
    return L"\\\\?\\" + native;
}

Result<std::filesystem::path> PortablePaths::resolveExecutablePath() {
    std::vector<wchar_t> buffer(MAX_PATH, L'\0');
    while (true) {
        const DWORD len = ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (len == 0) {
            return Result<std::filesystem::path>::failure(
                ErrorCode::IoError,
                "GetModuleFileNameW failed"
            );
        }
        if (len < buffer.size() - 1) {
            return Result<std::filesystem::path>::success(
                std::filesystem::path(std::wstring(buffer.data(), len))
            );
        }
        if (buffer.size() >= 32768) {
            return Result<std::filesystem::path>::failure(
                ErrorCode::IoError,
                "Executable path exceeds Win32 maximum length"
            );
        }
        buffer.resize(buffer.size() * 2, L'\0');
    }
}

Result<std::filesystem::path> PortablePaths::resolveLocalAppDataReplaylark() {
    UniqueCoTaskMem<wchar_t> folder_path;
    const HRESULT hr = ::SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, folder_path.put());
    if (FAILED(hr) || !folder_path) {
        return Result<std::filesystem::path>::failure(
            ErrorCode::IoError,
            "SHGetKnownFolderPath(FOLDERID_LocalAppData) failed"
        );
    }
    return Result<std::filesystem::path>::success(
        std::filesystem::path(folder_path.get()) / L"Replaylark"
    );
}

bool PortablePaths::probeDirectoryWritable(const std::filesystem::path& dir) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        return false;
    }

    const DWORD pid = ::GetCurrentProcessId();
    const std::filesystem::path probe_file =
        dir / (L".replaylark_write_probe_" + std::to_wstring(pid) + L".tmp");
    const std::wstring long_probe = toWin32LongPath(probe_file);

    UniqueHandle hFile(::CreateFileW(
        long_probe.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
        nullptr
    ));
    if (!hFile.valid()) {
        return false;
    }

    const char marker = '1';
    DWORD written = 0;
    const BOOL ok = ::WriteFile(hFile.get(), &marker, 1, &written, nullptr);
    hFile.reset();
    return ok == TRUE && written == 1;
}

Result<void> PortablePaths::initialize() {
    auto exe_res = resolveExecutablePath();
    if (!exe_res.ok()) {
        return Result<void>::failure(exe_res.error().code, exe_res.error().message);
    }

    exe_path_ = exe_res.value();
    std::filesystem::path exe_dir = exe_path_.parent_path();

    // If running from <master_root>/runtime/ReplaylarkCore.exe, walk up one level.
    const std::wstring parent_name = exe_dir.filename().wstring();
    if (equalsIgnoreCaseAscii(parent_name, L"runtime")) {
        master_root_ = exe_dir.parent_path();
    } else {
        master_root_ = exe_dir;
    }

    runtime_dir_ = master_root_ / L"runtime";
    assets_dir_ = master_root_ / L"assets";
    locales_dir_ = assets_dir_ / L"locales";
    models_dir_ = master_root_ / L"models";

    // Probe write access in <master_root>/data/.
    const std::filesystem::path portable_data = master_root_ / L"data";
    if (probeDirectoryWritable(portable_data)) {
        storage_mode_ = StorageMode::Portable;
        writable_root_ = master_root_;
    } else {
        auto fallback_res = resolveLocalAppDataReplaylark();
        if (!fallback_res.ok()) {
            return Result<void>::failure(
                ErrorCode::AccessDenied,
                "Portable folder is read-only and LocalAppData fallback failed"
            );
        }
        storage_mode_ = StorageMode::LocalAppDataFallback;
        writable_root_ = fallback_res.value();
    }

    data_dir_ = writable_root_ / L"data";
    projects_dir_ = data_dir_ / L"projects";
    cache_dir_ = data_dir_ / L"cache";
    logs_dir_ = writable_root_ / L"logs";

    std::error_code ec;
    std::filesystem::create_directories(data_dir_, ec);
    std::filesystem::create_directories(projects_dir_, ec);
    std::filesystem::create_directories(cache_dir_, ec);
    std::filesystem::create_directories(logs_dir_, ec);
    if (ec) {
        return Result<void>::failure(
            ErrorCode::IoError,
            "Failed to create writable directories: " + ec.message()
        );
    }

    return Result<void>::success();
}

Result<void> PortablePaths::atomicWriteText(
    const std::filesystem::path& path,
    const std::string& content
) {
    if (path.empty()) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "Target path is empty");
    }

    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            return Result<void>::failure(
                ErrorCode::IoError,
                "Failed to create parent directory: " + ec.message()
            );
        }
    }

    const DWORD pid = ::GetCurrentProcessId();
    std::filesystem::path tmp_path = path;
    tmp_path += L".tmp." + std::to_wstring(pid);

    const std::wstring long_tmp = toWin32LongPath(tmp_path);
    const std::wstring long_dst = toWin32LongPath(path);

    {
        UniqueHandle hFile(::CreateFileW(
            long_tmp.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr
        ));
        if (!hFile.valid()) {
            return Result<void>::failure(
                ErrorCode::IoError,
                "Failed to open temp file for atomic write (Win32 error " +
                    std::to_string(::GetLastError()) + ")"
            );
        }

        size_t total_written = 0;
        while (total_written < content.size()) {
            const size_t remaining = content.size() - total_written;
            const DWORD chunk = static_cast<DWORD>(
                std::min<size_t>(remaining, 1024u * 1024u)
            );
            DWORD written = 0;
            if (!::WriteFile(hFile.get(), content.data() + total_written, chunk, &written, nullptr)) {
                const DWORD err = ::GetLastError();
                hFile.reset();
                ::DeleteFileW(long_tmp.c_str());
                return Result<void>::failure(
                    ErrorCode::IoError,
                    "WriteFile failed during atomic write (Win32 error " + std::to_string(err) + ")"
                );
            }
            total_written += written;
        }

        if (!::FlushFileBuffers(hFile.get())) {
            const DWORD err = ::GetLastError();
            hFile.reset();
            ::DeleteFileW(long_tmp.c_str());
            return Result<void>::failure(
                ErrorCode::IoError,
                "FlushFileBuffers failed during atomic write (Win32 error " + std::to_string(err) + ")"
            );
        }
    }

    if (!::MoveFileExW(
            long_tmp.c_str(),
            long_dst.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD err = ::GetLastError();
        ::DeleteFileW(long_tmp.c_str());
        return Result<void>::failure(
            ErrorCode::IoError,
            "MoveFileExW failed during atomic write (Win32 error " + std::to_string(err) + ")"
        );
    }

    return Result<void>::success();
}

Result<bool> PortablePaths::checkFreeDiskBytes(
    const std::filesystem::path& path,
    uint64_t required_bytes
) {
    std::filesystem::path probe = path;
    std::error_code ec;
    while (!probe.empty() && !std::filesystem::exists(probe, ec)) {
        if (!probe.has_parent_path() || probe.parent_path() == probe) {
            break;
        }
        probe = probe.parent_path();
    }
    if (probe.empty()) {
        return Result<bool>::failure(ErrorCode::InvalidArgument, "Unable to resolve existing path");
    }

    const std::wstring probe_w = toWin32LongPath(probe);
    ULARGE_INTEGER free_bytes_available{};
    if (!::GetDiskFreeSpaceExW(probe_w.c_str(), &free_bytes_available, nullptr, nullptr)) {
        return Result<bool>::failure(
            ErrorCode::IoError,
            "GetDiskFreeSpaceExW failed (Win32 error " + std::to_string(::GetLastError()) + ")"
        );
    }

    // 1.5x safety margin with overflow protection.
    const uint64_t half = required_bytes / 2u;
    const uint64_t required_with_margin =
        (required_bytes > (std::numeric_limits<uint64_t>::max)() - half)
            ? (std::numeric_limits<uint64_t>::max)()
            : (required_bytes + half);

    return Result<bool>::success(free_bytes_available.QuadPart >= required_with_margin);
}

std::wstring PortablePaths::sanitizeNtfsFilename(const std::wstring& name) {
    std::wstring clean;
    clean.reserve(name.size());

    // Replace illegal NTFS characters and control characters (< 0x20).
    for (wchar_t ch : name) {
        if (ch < 0x20 ||
            ch == L'<' || ch == L'>' || ch == L':' || ch == L'"' ||
            ch == L'/' || ch == L'\\' || ch == L'|' || ch == L'?' || ch == L'*') {
            clean.push_back(L'_');
        } else {
            clean.push_back(ch);
        }
    }

    // Collapse any path traversal sequences ("..").
    size_t pos = 0;
    while ((pos = clean.find(L"..", pos)) != std::wstring::npos) {
        clean.replace(pos, 2, L"_");
        pos += 1;
    }

    // Trim leading/trailing whitespace and trailing dots (disallowed on NTFS).
    while (!clean.empty() && (clean.front() == L' ' || clean.front() == L'\t')) {
        clean.erase(clean.begin());
    }
    while (!clean.empty() && (clean.back() == L' ' || clean.back() == L'\t' || clean.back() == L'.')) {
        clean.pop_back();
    }

    if (clean.empty()) {
        return L"untitled";
    }

    // Check reserved Windows device names (stem before first dot).
    const size_t dot_pos = clean.find(L'.');
    const std::wstring stem = (dot_pos == std::wstring::npos) ? clean : clean.substr(0, dot_pos);
    if (isReservedNtfsDeviceName(stem)) {
        clean.insert(clean.begin(), L'_');
    }

    // Cap single filename component safely below 255 characters.
    if (clean.size() > 200) {
        clean.resize(200);
        while (!clean.empty() && (clean.back() == L' ' || clean.back() == L'.')) {
            clean.pop_back();
        }
    }

    return clean.empty() ? L"untitled" : clean;
}

std::string PortablePaths::sanitizeNtfsFilenameUtf8(const std::string& name) {
    return wideToUtf8(sanitizeNtfsFilename(utf8ToWide(name)));
}

} // namespace replaylark
