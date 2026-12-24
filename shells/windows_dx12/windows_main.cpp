#include "windows_host.hpp"

#include <native_package.hpp>

#include <stdio.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace {

[[nodiscard]] bool ConvertWideCmdLineToUtf8(const wchar_t* wideCmdLine, char* outBuf, size_t outCap,
                                            size_t& outLen) noexcept {
    outLen = 0u;
    if (outBuf == nullptr || outCap == 0u) {
        return false;
    }
    outBuf[0] = '\0';
    if (wideCmdLine == nullptr || wideCmdLine[0] == L'\0') {
        return true;
    }
    size_t wideLen = 0u;
    while (wideLen < outCap && wideCmdLine[wideLen] != L'\0') {
        ++wideLen;
    }
    if (wideLen >= outCap) {
        return false;
    }
    const int needed = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wideCmdLine, static_cast<int>(wideLen),
                                           nullptr, 0, nullptr, nullptr);
    if (needed <= 0 || static_cast<size_t>(needed) >= outCap) {
        return false;
    }
    const int written = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wideCmdLine, static_cast<int>(wideLen),
                                            outBuf, needed, nullptr, nullptr);
    if (written != needed) {
        outBuf[0] = '\0';
        return false;
    }
    outBuf[written] = '\0';
    outLen = static_cast<size_t>(written);
    return true;
}

void FlushStreams() noexcept {
    (void)fflush(stdout);
    (void)fflush(stderr);
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR cmdLine, int) {
    using namespace nova;

    char utf8CmdLine[windows::kMaxWindowsShellCmdLineBytes]{};
    size_t utf8CmdLen = 0u;
    if (!ConvertWideCmdLineToUtf8(cmdLine, utf8CmdLine, sizeof(utf8CmdLine), utf8CmdLen)) {
        fprintf(stderr, "windows/D3D12 cli error=invalid_or_overlong_utf16_cmdline\n");
        FlushStreams();
        return windows::kWindowsExitInvalidCli;
    }

#if defined(NOVA_SHIPPING) || defined(NOVA_NATIVE_PACKAGE)
    constexpr bool kAllowValidationCli = false;
#else
    constexpr bool kAllowValidationCli = true;
#endif
    windows::WindowsShellCliOptions cli{};
    const Result<void> cliRes = windows::ParseWindowsShellCommandLine(
        StringView(utf8CmdLine, utf8CmdLen), cli, kAllowValidationCli);
    if (cliRes.IsErr()) {
        const Error& err = cliRes.GetError();
        fprintf(stderr, "windows/D3D12 cli error=%u message=%.*s\n", static_cast<unsigned>(err.code),
                static_cast<int>(err.message.Size()), err.message.Data() ? err.message.Data() : "");
        FlushStreams();
        return windows::kWindowsExitInvalidCli;
    }
    if (cli.showHelp) {
        fprintf(stderr, "usage: nova_windows_dx12 [--package-dir <path>] [--help]\n");
        FlushStreams();
        return windows::kWindowsExitOk;
    }

    const Result<void> identity = native::ValidatePackageIdentity();
    if (identity.IsErr()) {
        const Error& err = identity.GetError();
        fprintf(stderr, "windows/D3D12 package identity error=%u message=%.*s\n", static_cast<unsigned>(err.code),
                static_cast<int>(err.message.Size()), err.message.Data() ? err.message.Data() : "");
        FlushStreams();
        return windows::kWindowsExitInvalidPackage;
    }

    const windows::GamePackage package{native::Target(), native::Backend(), native::Prepare, native::Ready,
                                       native::Shutdown, native::PackageError, cli.PackageDirView()};
    const Result<void> validPkg = windows::ValidateGamePackage(package);
    if (validPkg.IsErr()) {
        const Error& err = validPkg.GetError();
        fprintf(stderr, "windows/D3D12 package error=%u message=%.*s\n", static_cast<unsigned>(err.code),
                static_cast<int>(err.message.Size()), err.message.Data() ? err.message.Data() : "");
        FlushStreams();
        return windows::kWindowsExitInvalidPackage;
    }

    const int exitCode = windows::RunWindowsGame(package, cli.validation);
    FlushStreams();
    return exitCode;
}
