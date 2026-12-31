#pragma once

#include "core/Types.hpp"

#include <cstdint>
#include <filesystem>
#include <string>

namespace replaylark {

enum class StorageMode {
    Portable,
    LocalAppDataFallback
};

class PortablePaths {
public:
    Result<void> initialize(const std::filesystem::path& master_root_override = {});

    const std::filesystem::path& executablePath() const noexcept { return exe_path_; }
    const std::filesystem::path& masterRoot() const noexcept { return master_root_; }
    const std::filesystem::path& runtimeDir() const noexcept { return runtime_dir_; }
    const std::filesystem::path& assetsDir() const noexcept { return assets_dir_; }
    const std::filesystem::path& localesDir() const noexcept { return locales_dir_; }
    const std::filesystem::path& modelsDir() const noexcept { return models_dir_; }

    const std::filesystem::path& writableRoot() const noexcept { return writable_root_; }
    const std::filesystem::path& dataDir() const noexcept { return data_dir_; }
    const std::filesystem::path& projectsDir() const noexcept { return projects_dir_; }
    const std::filesystem::path& cacheDir() const noexcept { return cache_dir_; }
    const std::filesystem::path& logsDir() const noexcept { return logs_dir_; }
    std::filesystem::path settingsPath() const { return data_dir_ / L"settings.json"; }
    std::filesystem::path webView2CacheDir() const { return data_dir_ / L"webview2_cache"; }

    StorageMode storageMode() const noexcept { return storage_mode_; }
    bool isPortable() const noexcept { return storage_mode_ == StorageMode::Portable; }

    // Converts path to UTF-16 Win32 long-path (adds \\?\ prefix when exceeding 240 chars).
    static std::wstring toWin32LongPath(const std::filesystem::path& path);

    // UTF-8 <-> UTF-16 helpers.
    static std::string wideToUtf8(const std::wstring& wide);
    static std::wstring utf8ToWide(const std::string& utf8);

    // Atomic write: <path>.tmp.<pid> -> FlushFileBuffers -> MoveFileExW(REPLACE | WRITE_THROUGH).
    static Result<void> atomicWriteText(
        const std::filesystem::path& path,
        const std::string& content
    );

    // Atomic file move: MoveFileExW(REPLACE_EXISTING | WRITE_THROUGH) with long-path support.
    static Result<void> atomicMoveFile(
        const std::filesystem::path& tmp_path,
        const std::filesystem::path& dst_path
    );

    // Verifies free disk space with 1.5x safety margin.
    static Result<bool> checkFreeDiskBytes(
        const std::filesystem::path& path,
        uint64_t required_bytes
    );

    // Fast deterministic 16-hex-char content fingerprint (size + head/tail 64 KB) for cache keys.
    static std::string computeFastFileHashHex(const std::filesystem::path& path);

    // Computes total bytes of regular files inside dir (returns 0 if dir does not exist).
    static uint64_t computeDirectorySizeBytes(const std::filesystem::path& dir);

    // Prunes oldest files in cache_root/{proxies,thumbs} until size <= max_bytes.
    // Never deletes protected_path. Returns bytes freed.
    static uint64_t pruneCacheLru(
        const std::filesystem::path& cache_root,
        uint64_t max_bytes,
        const std::filesystem::path& protected_path = {}
    );

    // Deletes all cached proxy/thumbnail files in cache_root except protected_path. Returns bytes freed.
    static uint64_t clearCacheDirectory(
        const std::filesystem::path& cache_root,
        const std::filesystem::path& protected_path = {}
    );

    // Sanitizes filename for NTFS (blocks .., reserved device names, illegal chars).
    static std::wstring sanitizeNtfsFilename(const std::wstring& name);
    static std::string sanitizeNtfsFilenameUtf8(const std::string& name);

    // Probes whether a directory is writable without triggering UAC.
    static bool probeDirectoryWritable(const std::filesystem::path& dir);

private:
    static Result<std::filesystem::path> resolveExecutablePath();
    static Result<std::filesystem::path> resolveLocalAppDataReplaylark();

    std::filesystem::path exe_path_;
    std::filesystem::path master_root_;
    std::filesystem::path runtime_dir_;
    std::filesystem::path assets_dir_;
    std::filesystem::path locales_dir_;
    std::filesystem::path models_dir_;

    std::filesystem::path writable_root_;
    std::filesystem::path data_dir_;
    std::filesystem::path projects_dir_;
    std::filesystem::path cache_dir_;
    std::filesystem::path logs_dir_;

    StorageMode storage_mode_ = StorageMode::Portable;
};

} // namespace replaylark
