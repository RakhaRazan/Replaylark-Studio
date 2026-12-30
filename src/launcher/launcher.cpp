// Replaylark Thin Root Launcher (Replaylark.exe)
// Configures DLL search path to <exe_dir>\runtime and spawns runtime\ReplaylarkCore.exe
// forwarding all CLI arguments with zero console window flash.

#include <windows.h>

#include <string>
#include <vector>

namespace {

class UniqueHandle {
public:
    UniqueHandle() noexcept = default;
    explicit UniqueHandle(HANDLE h) noexcept : handle_(h) {}
    ~UniqueHandle() noexcept { reset(); }

    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;

    HANDLE get() const noexcept { return handle_; }
    bool valid() const noexcept {
        return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE;
    }

    void reset(HANDLE new_h = nullptr) noexcept {
        if (valid()) {
            ::CloseHandle(handle_);
        }
        handle_ = new_h;
    }

private:
    HANDLE handle_ = nullptr;
};

std::wstring getExecutablePath() {
    std::vector<wchar_t> buf(MAX_PATH, L'\0');
    while (true) {
        const DWORD len = ::GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return {};
        }
        if (len < buf.size() - 1) {
            return std::wstring(buf.data(), len);
        }
        if (buf.size() >= 32768) {
            return {};
        }
        buf.resize(buf.size() * 2, L'\0');
    }
}

std::wstring extractRawArguments(const wchar_t* full_cmd_line) {
    if (full_cmd_line == nullptr) {
        return {};
    }

    const wchar_t* p = full_cmd_line;
    while (*p == L' ' || *p == L'\t') {
        ++p;
    }

    if (*p == L'"') {
        ++p;
        while (*p != L'\0' && *p != L'"') {
            ++p;
        }
        if (*p == L'"') {
            ++p;
        }
    } else {
        while (*p != L'\0' && *p != L' ' && *p != L'\t') {
            ++p;
        }
    }

    while (*p == L' ' || *p == L'\t') {
        ++p;
    }

    return std::wstring(p);
}

bool isHeadlessFlagPresent(const std::wstring& args) {
    return args.find(L"--self-test-") != std::wstring::npos ||
           args.find(L"--smoke-ui") != std::wstring::npos ||
           args.find(L"--demo-analyst") != std::wstring::npos ||
           args.find(L"--full-breakdown") != std::wstring::npos ||
           args.find(L"--full-game") != std::wstring::npos ||
           args.find(L"--generate-demo-asset") != std::wstring::npos;
}

} // namespace

int WINAPI wWinMain(
    HINSTANCE /*hInstance*/,
    HINSTANCE /*hPrevInstance*/,
    PWSTR /*lpCmdLine*/,
    int nShowCmd
) {
    const std::wstring exe_path = getExecutablePath();
    if (exe_path.empty()) {
        return 10;
    }

    const size_t slash = exe_path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return 11;
    }

    const std::wstring exe_dir = exe_path.substr(0, slash);
    const std::wstring runtime_dir = exe_dir + L"\\runtime";
    const std::wstring core_exe = runtime_dir + L"\\ReplaylarkCore.exe";

    ::SetDllDirectoryW(runtime_dir.c_str());

    // Prepend <exe_dir>\runtime to PATH inherited by ReplaylarkCore.exe so delay-loaded
    // and nested native DLLs always resolve from our portable runtime directory first.
    {
        const DWORD needed = ::GetEnvironmentVariableW(L"PATH", nullptr, 0);
        std::wstring new_path = runtime_dir;
        if (needed > 1) {
            std::wstring existing(needed, L'\0');
            const DWORD copied = ::GetEnvironmentVariableW(L"PATH", existing.data(), needed);
            if (copied > 0) {
                existing.resize(copied);
                new_path += L";";
                new_path += existing;
            }
        }
        ::SetEnvironmentVariableW(L"PATH", new_path.c_str());
    }

    const std::wstring raw_args = extractRawArguments(::GetCommandLineW());
    const bool headless = isHeadlessFlagPresent(raw_args);

    bool attached_parent_console = false;
    HANDLE h_out = ::GetStdHandle(STD_OUTPUT_HANDLE);
    const DWORD out_type =
        (h_out != nullptr && h_out != INVALID_HANDLE_VALUE)
            ? ::GetFileType(h_out)
            : FILE_TYPE_UNKNOWN;
    if (headless && out_type == FILE_TYPE_UNKNOWN) {
        if (::AttachConsole(ATTACH_PARENT_PROCESS)) {
            attached_parent_console = true;
            h_out = ::GetStdHandle(STD_OUTPUT_HANDLE);
        }
    }

    std::wstring child_cmd = L"\"" + core_exe + L"\"";
    if (!raw_args.empty()) {
        child_cmd += L" ";
        child_cmd += raw_args;
    }

    std::vector<wchar_t> mutable_cmd(child_cmd.begin(), child_cmd.end());
    mutable_cmd.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = static_cast<WORD>(nShowCmd);

    if (h_out != nullptr && h_out != INVALID_HANDLE_VALUE) {
        si.dwFlags |= STARTF_USESTDHANDLES;
        si.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = h_out;
        si.hStdError = ::GetStdHandle(STD_ERROR_HANDLE);
    }

    PROCESS_INFORMATION pi{};
    const BOOL created = ::CreateProcessW(
        core_exe.c_str(),
        mutable_cmd.data(),
        nullptr,
        nullptr,
        TRUE,
        0,
        nullptr,
        exe_dir.c_str(),
        &si,
        &pi
    );

    if (!created) {
        const DWORD err = ::GetLastError();
        if (attached_parent_console) {
            ::FreeConsole();
        }
        if (!headless) {
            const std::wstring msg =
                L"Failed to launch runtime\\ReplaylarkCore.exe (Win32 error " +
                std::to_wstring(err) + L").";
            ::MessageBoxW(nullptr, msg.c_str(), L"Replaylark", MB_OK | MB_ICONERROR);
        }
        return static_cast<int>(err != 0 ? err : 12);
    }

    UniqueHandle proc_handle(pi.hProcess);
    UniqueHandle thread_handle(pi.hThread);

    ::WaitForSingleObject(proc_handle.get(), INFINITE);

    if (attached_parent_console) {
        ::FreeConsole();
    }

    DWORD exit_code = 0;
    if (!::GetExitCodeProcess(proc_handle.get(), &exit_code)) {
        return 13;
    }

    return static_cast<int>(exit_code);
}
