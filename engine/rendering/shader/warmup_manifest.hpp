#pragma once

#include <stddef.h>
#include <stdint.h>

#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "shader/shader_artifact.hpp"
#include "shader/shader_digest.hpp"
#include "text/string.hpp"
#include "text/string_view.hpp"

namespace nova::shader {

inline constexpr uint32_t kWarmupManifestSchemaVersion = 1u;
inline constexpr size_t kMaxWarmupManifestBytes = 4u * 1024u * 1024u;
inline constexpr size_t kMaxWarmupEntries = 4096u;

// Renderer-owned costs remain outstanding even with an empty project manifest.
struct BuiltinPipeline {
    const char* name;
    uint32_t stride;
    bool premultiplied;
};

inline constexpr BuiltinPipeline kRuntime2DBuiltins[] = {
    {"Runtime2D.QuadAlpha", 48, false}, {"Runtime2D.QuadPremul", 48, true},
    {"Runtime2D.MeshAlpha", 20, false}, {"Runtime2D.MeshPremul", 20, true},
};

enum class WarmupTier : uint8_t {
    Bootstrap = 0,
    Scene = 1,
    Optional = 2,
};

[[nodiscard]] inline const char* WarmupTierName(WarmupTier tier) noexcept {
    switch (tier) {
        case WarmupTier::Bootstrap: return "bootstrap";
        case WarmupTier::Scene: return "scene";
        case WarmupTier::Optional: return "optional";
    }
    return "unknown";
}

// Runtime GPU/driver/build identity matched against pso_prewarm.json diskCacheHeader
// (docs/packaging.md §5.2). Mismatch safely invalidates disk/runtime cache rather
// than reusing stale PSOs across driver or build upgrades.
struct DiskCacheIdentity {
    uint32_t gpuVendorId = 0;
    uint32_t deviceId = 0;
    StringView driverVersion{"0.0.0"};
    rhi::BackendType backendType = rhi::BackendType::Vulkan;
    uint32_t engineCacheVersion = 1;
    StringView buildId{};
};

struct DiskCacheHeader {
    uint32_t gpuVendorId = 0;
    uint32_t deviceId = 0;
    String driverVersion;
    rhi::BackendType backendType = rhi::BackendType::Null;
    uint32_t engineCacheVersion = 0;
    String buildId;

    [[nodiscard]] bool MatchesRuntime(const DiskCacheIdentity& runtime) const noexcept;
};

struct WarmupEntry {
    String variantKey;
    String shaderHash;
    String layout;
    String vertexLayout;
    String compilerVersion;
    ShaderSurfaceKind outputOrientation = ShaderSurfaceKind::Direct;
    rhi::BackendType backend = rhi::BackendType::Null;
    WarmupTier tier = WarmupTier::Scene;
    uint32_t samplerSlots = 0;
    Digest32 binaryHash{};
    rhi::ShaderStage stage = rhi::ShaderStage::None;
    Digest32 reflectionHash{};
    bool hasOutputOrientation = false;
};

// Zero-STL parser and validated container for EXPORT-08 pso_prewarm.json
// produced by tools/project_builder/nova_builder/prewarm.py.
class WarmupManifest {
public:
    WarmupManifest() noexcept = default;
    ~WarmupManifest() noexcept { Reset(); }

    WarmupManifest(const WarmupManifest&) = delete;
    WarmupManifest& operator=(const WarmupManifest&) = delete;
    WarmupManifest(WarmupManifest&& other) noexcept = default;
    WarmupManifest& operator=(WarmupManifest&& other) noexcept = default;

    [[nodiscard]] Result<void> LoadFromJson(AllocatorContext allocator, StringView jsonText) noexcept;
    void Reset() noexcept;

    [[nodiscard]] bool IsLoaded() const noexcept { return m_loaded; }
    [[nodiscard]] uint32_t SchemaVersion() const noexcept { return m_schemaVersion; }
    [[nodiscard]] StringView Target() const noexcept { return m_target.View(); }
    [[nodiscard]] rhi::BackendType Backend() const noexcept { return m_backend; }
    [[nodiscard]] const DiskCacheHeader& Header() const noexcept { return m_header; }
    [[nodiscard]] uint32_t FilteredOutCount() const noexcept { return m_filteredOutCount; }
    [[nodiscard]] size_t EntryCount() const noexcept { return m_entries.Size(); }
    [[nodiscard]] const WarmupEntry* Entry(size_t index) const noexcept { return m_entries.TryGet(index); }
    [[nodiscard]] const WarmupEntry* Find(StringView key) const noexcept;
    // Independent reachability evidence from the caller, never inferred from EntryCount.
    [[nodiscard]] Result<void> Require(Span<const StringView> keys, WarmupTier deadline) const noexcept;
    [[nodiscard]] size_t TierCount(WarmupTier tier) const noexcept;

private:
    uint32_t m_schemaVersion = 0;
    String m_target;
    rhi::BackendType m_backend = rhi::BackendType::Null;
    DiskCacheHeader m_header{};
    Array<WarmupEntry> m_entries;
    Array<uint32_t> m_order;
    uint32_t m_filteredOutCount = 0;
    bool m_loaded = false;
};

// Prepared by the device-thread owner from current-generation pipeline descriptions.
// Borrow immutable, field-encoded bytes (never struct padding) until Reset or successful
// replacement. The index owns only the ordering. Returned slots refer to the original
// input order. Build the complete candidate before publishing its handles and index.
struct PipelineLookup {
    uint64_t low = 0;
    uint64_t high = 0;
    StringView canonical{};
};

class WarmupPipelineIndex {
public:
    [[nodiscard]] Result<void> Build(AllocatorContext allocator, Span<const PipelineLookup> rows,
                                     uint32_t epoch) noexcept;
    [[nodiscard]] Result<uint32_t> Find(const PipelineLookup& query, uint32_t epoch) const noexcept;
    [[nodiscard]] size_t IndexBytes() const noexcept { return m_order.Capacity() * sizeof(uint32_t); }
    void Reset() noexcept { m_order.Reset(); m_rows = {}; m_epoch = 0; }

private:
    Span<const PipelineLookup> m_rows{};
    Array<uint32_t> m_order;
    uint32_t m_epoch = 0;
};

[[nodiscard]] bool ParseBackendTypeName(StringView text, rhi::BackendType& outBackend) noexcept;

} // namespace nova::shader
