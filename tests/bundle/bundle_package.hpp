#pragma once

// CROSS-01: frozen-shell bundle package format, runtime file map, SHA-256
// digest verification and manifest dependency/traversal checks. Zero-STL.

#include <foundation.hpp>

namespace nova::bundle_test {

struct Sha256Digest {
    uint8_t bytes[32]{};
};
static_assert(sizeof(Sha256Digest) == 32u, "Sha256Digest must be exactly 32 bytes");

[[nodiscard]] Sha256Digest Sha256(Span<const uint8_t> data) noexcept;
// Returns 64 lowercase hexadecimal characters, or empty String on OOM.
[[nodiscard]] String Sha256Hex(AllocatorContext allocator, Span<const uint8_t> data) noexcept;
[[nodiscard]] bool Sha256HexMatches(Span<const uint8_t> data, StringView expectedHex) noexcept;

// Runtime file map populated by the frozen shell host (native file read or
// browser fetch after shell build); bundles are never embedded in the shell.
class VirtualFs {
public:
    static constexpr uint32_t kMaxFiles = 96;
    static_assert(kMaxFiles > 0u, "VirtualFs::kMaxFiles must be non-zero");
    explicit VirtualFs(AllocatorContext allocator) noexcept : m_allocator(allocator) {}
    VirtualFs(const VirtualFs&) = delete;
    VirtualFs& operator=(const VirtualFs&) = delete;
    VirtualFs(VirtualFs&&) = delete;
    VirtualFs& operator=(VirtualFs&&) = delete;

    [[nodiscard]] Result<void> RegisterFile(StringView bundle, StringView virtualPath,
                                            Span<const uint8_t> bytes) noexcept;
    [[nodiscard]] const Array<uint8_t>* Find(StringView bundle, StringView virtualPath) const noexcept;
    [[nodiscard]] bool HasBundle(StringView bundle) const noexcept;
    void Clear() noexcept;
    [[nodiscard]] uint32_t Count() const noexcept { return m_count; }

private:
    struct Entry {
        String bundle;
        String path;
        Array<uint8_t> bytes;
        bool used = false;
    };
    AllocatorContext m_allocator;
    FixedArray<Entry, kMaxFiles> m_entries{};
    uint32_t m_count = 0;
};

struct PackageFileDecl {
    static constexpr size_t kSha256HexLength = 64u;
    String path;
    char sha256[kSha256HexLength + 1u]{};
    uint32_t size = 0;
    bool used = false;
    static_assert(sizeof(sha256) == 65u, "PackageFileDecl::sha256 must hold 64 hex chars plus NUL");

    PackageFileDecl() noexcept = default;
    explicit PackageFileDecl(AllocatorContext allocator) noexcept : path(allocator) {}
    PackageFileDecl(PackageFileDecl&&) noexcept = default;
    PackageFileDecl& operator=(PackageFileDecl&&) noexcept = default;
    PackageFileDecl(const PackageFileDecl&) = delete;
    PackageFileDecl& operator=(const PackageFileDecl&) = delete;
};

struct BundlePackage {
    static constexpr uint32_t kMaxFiles = 16;
    static constexpr uint32_t kMaxDynamicDependencies = 8;
    static_assert(kMaxFiles > 0u && kMaxDynamicDependencies > 0u, "BundlePackage capacities must be non-zero");
    uint32_t packageFormat = 0;
    uint32_t version = 0;
    String bundleId;
    String gameId;
    String ruleset;
    String entry;
    String rules;
    FixedArray<String, kMaxDynamicDependencies> dynamicDependencies{};
    uint32_t dynamicDependencyCount = 0;
    FixedArray<PackageFileDecl, kMaxFiles> files{};
    uint32_t fileCount = 0;

    BundlePackage() noexcept = default;
    explicit BundlePackage(AllocatorContext allocator) noexcept;
    BundlePackage(BundlePackage&&) noexcept = default;
    BundlePackage& operator=(BundlePackage&&) noexcept = default;
    BundlePackage(const BundlePackage&) = delete;
    BundlePackage& operator=(const BundlePackage&) = delete;

    [[nodiscard]] const PackageFileDecl* FindFile(StringView path) const noexcept;
    [[nodiscard]] bool IsDynamicDependency(StringView path) const noexcept;
};

[[nodiscard]] bool IsSafeIdentifier(StringView text) noexcept;
[[nodiscard]] bool IsSafeVirtualPath(StringView path) noexcept;
// Parse package.json (the bundle manifest with dynamic dependency declarations
// and per-file SHA-256/size). Does not touch the active host state.
[[nodiscard]] Result<BundlePackage> ParseBundlePackage(AllocatorContext allocator, StringView json) noexcept;
// Validates package schema, safe res:// paths (rejects path traversal),
// declared dynamic dependencies, file presence, size and SHA-256 digests.
[[nodiscard]] Result<BundlePackage> ValidateBundlePackage(AllocatorContext allocator, const VirtualFs& fs,
                                                          StringView bundle) noexcept;

[[nodiscard]] Result<Span<const uint8_t>> ReadBundleFile(const VirtualFs& fs, StringView bundle,
                                                         StringView virtualPath) noexcept;

[[nodiscard]] const char* ErrorCodeText(ErrorCode code) noexcept;

} // namespace nova::bundle_test
