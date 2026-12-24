#pragma once
#include <foundation.hpp>

namespace nova::runtime2d {
struct ProjectConfig;
class Runtime2DApp;
} // namespace nova::runtime2d

namespace nova::native {
inline constexpr size_t kMaxManifestIdentifierLength = 128u;
inline constexpr size_t kMaxManifestPathLength = 512u;
inline constexpr size_t kManifestSha256HexLength = 64u;
inline constexpr int32_t kMinManifestWorkerThreadsPolicy = -1;
inline constexpr int32_t kMaxManifestWorkerThreads = 8;

struct ManifestFields {
    StringView target;
    StringView backend;
    StringView gameId;
    StringView buildId;
    StringView apiSchemaSha256;
};

[[nodiscard]] inline bool IsValidTargetBackend(StringView target, StringView backend) noexcept {
    if (target == StringView("windows")) {
        return backend == StringView("D3D12");
    }
    if (target == StringView("android")) {
        return backend == StringView("GLES3") || backend == StringView("Vulkan");
    }
    if (target == StringView("ios")) {
        return backend == StringView("Metal");
    }
    return false;
}

[[nodiscard]] constexpr bool IsValidManifestIdentifier(StringView value) noexcept {
    if (value.IsEmpty() || value.Size() > kMaxManifestIdentifierLength || value.Data() == nullptr) {
        return false;
    }
    for (size_t i = 0; i < value.Size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(value[i]);
        const bool isAlphaNum =
            (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        const bool isPunct = (c == '.' || c == '_' || c == '-' || c == ':' || c == '+');
        if (!isAlphaNum && !isPunct) {
            return false;
        }
        if (c == '.' && i + 1u < value.Size() && value[i + 1u] == '.') {
            return false;
        }
    }
    return true;
}

[[nodiscard]] constexpr bool IsValidManifestSha256(StringView hex) noexcept {
    if (hex.Size() != kManifestSha256HexLength || hex.Data() == nullptr) {
        return false;
    }
    for (size_t i = 0; i < hex.Size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(hex[i]);
        const bool isHex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!isHex) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] constexpr bool IsValidManifestRelativePath(StringView path) noexcept {
    if (path.IsEmpty() || path.Size() > kMaxManifestPathLength || path.Data() == nullptr) {
        return false;
    }
    if (path[0] == '/' || path[path.Size() - 1u] == '/') {
        return false;
    }
    size_t segStart = 0u;
    for (size_t i = 0; i <= path.Size(); ++i) {
        const bool atEnd = (i == path.Size());
        const unsigned char c = atEnd ? static_cast<unsigned char>('/') : static_cast<unsigned char>(path[i]);
        if (!atEnd) {
            if (c < 0x20u || c == 0x7Fu || c == '\\' || c == ':') {
                return false;
            }
        }
        if (c == '/') {
            const size_t segLen = i - segStart;
            if (segLen == 0u) {
                return false;
            }
            if ((segLen == 1u && path[segStart] == '.') ||
                (segLen == 2u && path[segStart] == '.' && path[segStart + 1u] == '.')) {
                return false;
            }
            segStart = i + 1u;
        }
    }
    return true;
}

[[nodiscard]] constexpr bool IsValidManifestWorkerThreadsPolicy(int32_t policy) noexcept {
    return policy >= kMinManifestWorkerThreadsPolicy && policy <= kMaxManifestWorkerThreads;
}

[[nodiscard]] inline Result<void> ValidateManifestFields(const ManifestFields& fields) noexcept {
    if (!IsValidTargetBackend(fields.target, fields.backend)) {
        return Error{ErrorCode::InvalidArgument, "NativePackage", "invalid target/backend manifest field"};
    }
    if (!IsValidManifestIdentifier(fields.gameId)) {
        return Error{ErrorCode::InvalidArgument, "NativePackage", "invalid gameId manifest field"};
    }
    if (!IsValidManifestIdentifier(fields.buildId)) {
        return Error{ErrorCode::InvalidArgument, "NativePackage", "invalid buildId manifest field"};
    }
    if (!fields.apiSchemaSha256.IsEmpty() && !IsValidManifestSha256(fields.apiSchemaSha256)) {
        return Error{ErrorCode::InvalidArgument, "NativePackage", "invalid apiSchemaSha256 manifest field"};
    }
    return Result<void>::Success();
}

[[nodiscard]] StringView Target() noexcept;
[[nodiscard]] StringView Backend() noexcept;
[[nodiscard]] StringView BuildId() noexcept;
[[nodiscard]] Error PackageError() noexcept;
// One owner-thread session. The shell owns allocator, device, input and surface.
// Prepare before Initialize, Ready before the first step. On any failure unwind
// the app first, then Shutdown, before releasing the allocator or retrying.
[[nodiscard]] bool Prepare(runtime2d::ProjectConfig& config) noexcept;
[[nodiscard]] bool Ready(runtime2d::Runtime2DApp& app) noexcept;
void Shutdown() noexcept;

[[nodiscard]] inline Result<void> ValidatePackageIdentity() noexcept {
    if (!IsValidTargetBackend(Target(), Backend())) {
        return Error{ErrorCode::InvalidArgument, "NativePackage", "invalid package target/backend"};
    }
    if (!IsValidManifestIdentifier(BuildId())) {
        return Error{ErrorCode::InvalidArgument, "NativePackage", "invalid package buildId"};
    }
    return Result<void>::Success();
}
} // namespace nova::native
