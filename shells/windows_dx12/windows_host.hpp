#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "sequence/error.hpp"
#include "text/string_view.hpp"

namespace nova::runtime2d {
struct ProjectConfig;
class Runtime2DApp;
} // namespace nova::runtime2d

namespace nova::windows {

inline constexpr int kWindowsExitOk = 0;
inline constexpr int kWindowsExitInvalidPackage = 1;
inline constexpr int kWindowsExitInvalidCli = 2;
inline constexpr size_t kMaxWindowsShellPackageDirBytes = 512u;
inline constexpr size_t kMaxWindowsShellCmdLineBytes = 2048u;

struct GamePackage {
    StringView target{};
    StringView backend{};
    bool (*prepare)(runtime2d::ProjectConfig&) noexcept = nullptr;
    bool (*ready)(runtime2d::Runtime2DApp&) noexcept = nullptr;
    void (*shutdown)() noexcept = nullptr;
    Error (*error)() noexcept = nullptr;
    StringView packageDir{};
};

struct WindowsShellCliOptions {
    bool hasPackageDir = false;
    bool validation = false;
    bool showHelp = false;
    size_t packageDirLen = 0u;
    char packageDir[kMaxWindowsShellPackageDirBytes]{};

    [[nodiscard]] StringView PackageDirView() const noexcept {
        return hasPackageDir ? StringView(packageDir, packageDirLen) : StringView{};
    }
};

namespace host_detail {

[[nodiscard]] inline bool IsCliSpace(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

[[nodiscard]] inline bool IsAsciiAlpha(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

[[nodiscard]] inline bool IsPathSep(char c) noexcept {
    return c == '/' || c == '\\';
}

[[nodiscard]] inline Error MakeHostError(ErrorCode code, const char* msg, uint32_t pos = 0u) noexcept {
    return Error{code, StringView("Win32.Host"), StringView(msg), pos};
}

} // namespace host_detail

// Strict validation for a package directory argument (CLI or GamePackage::packageDir).
// Rejects empty/nullptr, overlong (>= 512B), embedded NUL, invalid UTF-8, control chars,
// UNC/NT device prefixes (\\server, //server, \\?\, \??\), drive-relative/ADS colons, and `..` segments.
[[nodiscard]] inline bool ValidateWindowsPackageDirArg(StringView dir) noexcept {
    if (dir.IsEmpty() || dir.Data() == nullptr || dir.Size() >= kMaxWindowsShellPackageDirBytes ||
        dir.ContainsEmbeddedNul() || !dir.CheckUtf8().IsValid()) {
        return false;
    }
    for (size_t i = 0u; i < dir.Size(); ++i) {
        const unsigned char uc = static_cast<unsigned char>(dir[i]);
        if (uc < 0x20u || uc == 0x7Fu) {
            return false;
        }
    }
    if (dir.Size() >= 2u && host_detail::IsPathSep(dir[0]) && host_detail::IsPathSep(dir[1])) {
        return false;
    }
    if (dir.Size() >= 4u && host_detail::IsPathSep(dir[0]) && dir[1] == '?' && dir[2] == '?' &&
        host_detail::IsPathSep(dir[3])) {
        return false;
    }
    const bool hasDrive = (dir.Size() >= 2u && host_detail::IsAsciiAlpha(dir[0]) && dir[1] == ':');
    for (size_t i = 0u; i < dir.Size(); ++i) {
        if (dir[i] == ':') {
            if (!hasDrive || i != 1u || dir.Size() < 3u || !host_detail::IsPathSep(dir[2])) {
                return false;
            }
        }
    }
    size_t segStart = hasDrive ? 3u : (host_detail::IsPathSep(dir[0]) ? 1u : 0u);
    for (size_t i = segStart; i <= dir.Size(); ++i) {
        if (i == dir.Size() || host_detail::IsPathSep(dir[i])) {
            const size_t segLen = i - segStart;
            if (segLen == 2u && dir[segStart] == '.' && dir[segStart + 1u] == '.') {
                return false;
            }
            segStart = i + 1u;
        }
    }
    return true;
}

// Preflight validation for GamePackage before invoking RunWindowsGame.
[[nodiscard]] inline Result<void> ValidateGamePackage(const GamePackage& package) noexcept {
    if (package.target.Data() == nullptr || package.target.ContainsEmbeddedNul() ||
        package.target != StringView("windows")) {
        return Result<void>::Failure(
            host_detail::MakeHostError(ErrorCode::InvalidArgument, "GamePackage target must be 'windows'", 1u));
    }
    if (package.backend.Data() == nullptr || package.backend.ContainsEmbeddedNul() ||
        package.backend != StringView("D3D12")) {
        return Result<void>::Failure(
            host_detail::MakeHostError(ErrorCode::InvalidArgument, "GamePackage backend must be 'D3D12'", 2u));
    }
    if (package.prepare == nullptr || package.ready == nullptr || package.shutdown == nullptr ||
        package.error == nullptr) {
        return Result<void>::Failure(
            host_detail::MakeHostError(ErrorCode::InvalidArgument, "GamePackage callbacks must be non-null", 3u));
    }
    if (!package.packageDir.IsEmpty() && !ValidateWindowsPackageDirArg(package.packageDir)) {
        return Result<void>::Failure(
            host_detail::MakeHostError(ErrorCode::InvalidArgument, "unsafe or invalid GamePackage packageDir", 4u));
    }
    return Result<void>::Success();
}

// Zero-allocation strict CLI parser for Windows shell arguments (UTF-8 command line after exe name).
// Supported flags:
//   --package-dir <path> | --package-dir=<path>  (validated via ValidateWindowsPackageDirArg)
//   --validation                                 (accepted only when allowValidation == true)
//   --help | -h                                  (requests clean help exit)
// Fails closed on unknown flags, positional args, unclosed quotes, duplicate --package-dir,
// missing/empty values, embedded NUL, invalid UTF-8, control chars, or overlong command line.
[[nodiscard]] inline Result<void> ParseWindowsShellCommandLine(StringView cmdLineUtf8,
                                                               WindowsShellCliOptions& outOptions,
                                                               bool allowValidation = false) noexcept {
    outOptions = WindowsShellCliOptions{};
    if (cmdLineUtf8.Size() >= kMaxWindowsShellCmdLineBytes) {
        return Result<void>::Failure(
            host_detail::MakeHostError(ErrorCode::OutOfCapacity, "command line exceeds maximum length", 10u));
    }
    if (cmdLineUtf8.IsEmpty()) {
        return Result<void>::Success();
    }
    if (cmdLineUtf8.Data() == nullptr || cmdLineUtf8.ContainsEmbeddedNul() || !cmdLineUtf8.CheckUtf8().IsValid()) {
        return Result<void>::Failure(
            host_detail::MakeHostError(ErrorCode::InvalidEncoding, "command line has invalid UTF-8 or NUL", 11u));
    }
    for (size_t i = 0u; i < cmdLineUtf8.Size(); ++i) {
        const unsigned char uc = static_cast<unsigned char>(cmdLineUtf8[i]);
        if ((uc < 0x20u && !host_detail::IsCliSpace(cmdLineUtf8[i])) || uc == 0x7Fu) {
            return Result<void>::Failure(
                host_detail::MakeHostError(ErrorCode::InvalidArgument, "command line contains control character", 12u));
        }
    }

    size_t pos = 0u;
    const size_t size = cmdLineUtf8.Size();
    auto nextToken = [&](char* dst, size_t cap, size_t& outLen, bool& outHasToken) noexcept -> Result<void> {
        outLen = 0u;
        outHasToken = false;
        if (dst != nullptr && cap > 0u) {
            dst[0] = '\0';
        }
        while (pos < size && host_detail::IsCliSpace(cmdLineUtf8[pos])) {
            ++pos;
        }
        if (pos >= size) {
            return Result<void>::Success();
        }
        outHasToken = true;
        bool inQuotes = false;
        while (pos < size) {
            const char c = cmdLineUtf8[pos];
            if (!inQuotes && host_detail::IsCliSpace(c)) {
                break;
            }
            if (c == '"') {
                inQuotes = !inQuotes;
                ++pos;
                continue;
            }
            if (outLen + 1u >= cap) {
                return Result<void>::Failure(host_detail::MakeHostError(
                    ErrorCode::OutOfCapacity, "CLI argument exceeds maximum token capacity", 13u));
            }
            dst[outLen++] = c;
            dst[outLen] = '\0';
            ++pos;
        }
        if (inQuotes) {
            return Result<void>::Failure(
                host_detail::MakeHostError(ErrorCode::InvalidArgument, "unterminated quote in CLI arguments", 14u));
        }
        return Result<void>::Success();
    };

    char tokenBuf[kMaxWindowsShellPackageDirBytes + 32u]{};
    const StringView kPkgPrefix("--package-dir=");
    for (;;) {
        size_t tokenLen = 0u;
        bool hasToken = false;
        Result<void> tr = nextToken(tokenBuf, sizeof(tokenBuf), tokenLen, hasToken);
        if (tr.IsErr()) {
            outOptions = WindowsShellCliOptions{};
            return tr;
        }
        if (!hasToken) {
            break;
        }
        const StringView tok(tokenBuf, tokenLen);
        if (tok == StringView("--help") || tok == StringView("-h")) {
            outOptions.showHelp = true;
            continue;
        }
        if (tok == StringView("--validation")) {
            if (!allowValidation) {
                outOptions = WindowsShellCliOptions{};
                return Result<void>::Failure(host_detail::MakeHostError(
                    ErrorCode::InvalidArgument, "--validation is disabled in shipping builds", 15u));
            }
            outOptions.validation = true;
            continue;
        }
        if (tok == StringView("--package-dir")) {
            if (outOptions.hasPackageDir) {
                outOptions = WindowsShellCliOptions{};
                return Result<void>::Failure(host_detail::MakeHostError(
                    ErrorCode::InvalidArgument, "duplicate --package-dir option", 16u));
            }
            char valBuf[kMaxWindowsShellPackageDirBytes]{};
            size_t valLen = 0u;
            bool hasVal = false;
            Result<void> vr = nextToken(valBuf, sizeof(valBuf), valLen, hasVal);
            if (vr.IsErr()) {
                outOptions = WindowsShellCliOptions{};
                return vr;
            }
            const StringView valView(valBuf, valLen);
            if (!hasVal || !ValidateWindowsPackageDirArg(valView)) {
                outOptions = WindowsShellCliOptions{};
                return Result<void>::Failure(host_detail::MakeHostError(
                    ErrorCode::InvalidArgument, "missing or unsafe path for --package-dir", 17u));
            }
            memcpy(outOptions.packageDir, valBuf, valLen);
            outOptions.packageDir[valLen] = '\0';
            outOptions.packageDirLen = valLen;
            outOptions.hasPackageDir = true;
            continue;
        }
        if (tok.StartsWith(kPkgPrefix)) {
            if (outOptions.hasPackageDir) {
                outOptions = WindowsShellCliOptions{};
                return Result<void>::Failure(host_detail::MakeHostError(
                    ErrorCode::InvalidArgument, "duplicate --package-dir option", 16u));
            }
            const StringView valView = tok.Substr(kPkgPrefix.Size(), tok.Size() - kPkgPrefix.Size());
            if (!ValidateWindowsPackageDirArg(valView)) {
                outOptions = WindowsShellCliOptions{};
                return Result<void>::Failure(host_detail::MakeHostError(
                    ErrorCode::InvalidArgument, "missing or unsafe path for --package-dir", 18u));
            }
            memcpy(outOptions.packageDir, valView.Data(), valView.Size());
            outOptions.packageDir[valView.Size()] = '\0';
            outOptions.packageDirLen = valView.Size();
            outOptions.hasPackageDir = true;
            continue;
        }
        outOptions = WindowsShellCliOptions{};
        return Result<void>::Failure(
            host_detail::MakeHostError(ErrorCode::InvalidArgument, "unknown or unexpected CLI argument", 19u));
    }
    return Result<void>::Success();
}

[[nodiscard]] int RunWindowsGame(const GamePackage& package, bool validation = false) noexcept;

} // namespace nova::windows
