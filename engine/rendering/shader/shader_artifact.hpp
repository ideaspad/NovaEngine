#pragma once

#include <stddef.h>
#include <stdint.h>

#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "shader/shader_digest.hpp"
#include "text/string_view.hpp"

namespace nova::shader {

// Little-endian wire magic "NVSH" (Nova Shader Artifact Bundle).
inline constexpr uint32_t kShaderBundleMagic = 0x4853564Eu;
inline constexpr uint16_t kShaderBundleVersion = 1u;
inline constexpr uint16_t kMetalBundleVersion = 2u;
inline constexpr uint32_t kShaderBundleHeaderSize = 88u;
inline constexpr uint32_t kShaderEntryWireSize = 176u;
inline constexpr uint32_t kUniformBlockRemapWireSize = 20u;
inline constexpr uint32_t kCombinedSamplerRemapWireSize = 28u;
inline constexpr uint32_t kMaxBundleVariants = 4096u;
inline constexpr uint32_t kMaxBundleRemaps = 16384u;
inline constexpr size_t kMaxBundleBytes = 64u * 1024u * 1024u;
inline constexpr uint32_t kSpirvMagic = 0x07230203u;
inline constexpr uint32_t kDxbcMagic = 0x43425844u; // "DXBC" little-endian container header (DXIL)

enum class ShaderPayloadFormat : uint8_t {
    Unknown = 0,
    Spirv13 = 1,
    GlslEs300 = 2,
    Dxil = 3,
    MetalLibrary = 4, // In-memory only. NVSH v2 has no payload format field.
};

[[nodiscard]] inline const char* ShaderPayloadFormatName(ShaderPayloadFormat format) noexcept {
    switch (format) {
        case ShaderPayloadFormat::Unknown: return "Unknown";
        case ShaderPayloadFormat::Spirv13: return "Spirv13";
        case ShaderPayloadFormat::GlslEs300: return "GlslEs300";
        case ShaderPayloadFormat::Dxil: return "Dxil";
        case ShaderPayloadFormat::MetalLibrary: return "MetalLibrary";
    }
    return "Unknown";
}

enum class ShaderSurfaceKind : uint8_t {
    Direct = 0,
    OffscreenFbo = 1,
};

[[nodiscard]] inline const char* ShaderSurfaceKindName(ShaderSurfaceKind kind) noexcept {
    switch (kind) {
        case ShaderSurfaceKind::Direct: return "Direct";
        case ShaderSurfaceKind::OffscreenFbo: return "OffscreenFbo";
    }
    return "Unknown";
}

enum class ShaderEntryFlags : uint32_t {
    None = 0,
    Compiled = 1u << 0,
    FixupClipspace = 1u << 1,
    FlipVertY = 1u << 2,
};

[[nodiscard]] constexpr ShaderEntryFlags operator|(ShaderEntryFlags a, ShaderEntryFlags b) noexcept {
    return static_cast<ShaderEntryFlags>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}

[[nodiscard]] constexpr bool HasEntryFlag(ShaderEntryFlags set, ShaderEntryFlags bit) noexcept {
    return (static_cast<uint32_t>(set) & static_cast<uint32_t>(bit)) != 0u;
}

struct UniformBlockRemap {
    uint32_t group = 0;
    uint32_t binding = 0;
    uint32_t uniformBlockIndex = 0;
    StringView blockName{};
};

struct CombinedSamplerRemap {
    uint32_t imageGroup = 0;
    uint32_t imageBinding = 0;
    uint32_t samplerGroup = 0;
    uint32_t samplerBinding = 0;
    uint32_t textureUnit = 0;
    StringView uniformName{};
};

using MetalBindingRemap = rhi::MetalBindingRemap;

// Verified read-only view of one offline-compiled shader variant.
// All StringView / Span fields borrow storage owned by ShaderArtifactBundle.
struct ShaderVariantArtifact {
    StringView shaderId{};
    StringView variantKey{};
    StringView entryPoint{};
    rhi::ShaderStage stage = rhi::ShaderStage::None;
    rhi::BackendType targetBackend = rhi::BackendType::Null;
    ShaderPayloadFormat payloadFormat = ShaderPayloadFormat::Unknown;
    ShaderSurfaceKind surfaceKind = ShaderSurfaceKind::Direct;
    bool compiled = false;
    bool fixupClipspace = false;
    bool flipVertY = false;
    uint16_t samplerSlotCount = 0;
    uint16_t uniformBlockCount = 0;
    uint16_t vertexAttributeCount = 0;
    Digest32 payloadSha256{};
    Digest32 reflectionSha256{};
    Digest32 layoutSha256{};
    uint64_t variantHash64 = 0;
    Span<const uint8_t> payload{};
    Span<const UniformBlockRemap> uniformBlocks{};
    Span<const CombinedSamplerRemap> combinedSamplers{};
    // NVSH v2 uses the full variantKey and references a shared library in payload.
    uint32_t metalLibraryIndex = 0;
    uint32_t metalMinIosVersion = 0;
    uint32_t metalMslVersion = 0;
    Span<const MetalBindingRemap> metalBindings{};
};

struct ShaderVariantInput {
    StringView shaderId{};
    StringView variantKey{};
    StringView entryPoint{};
    rhi::ShaderStage stage = rhi::ShaderStage::Vertex;
    rhi::BackendType targetBackend = rhi::BackendType::Vulkan;
    ShaderPayloadFormat payloadFormat = ShaderPayloadFormat::Spirv13;
    ShaderSurfaceKind surfaceKind = ShaderSurfaceKind::Direct;
    bool compiled = true;
    bool fixupClipspace = false;
    bool flipVertY = false;
    uint16_t samplerSlotCount = 0;
    uint16_t uniformBlockCount = 0;
    uint16_t vertexAttributeCount = 0;
    Digest32 payloadSha256{};
    Digest32 reflectionSha256{};
    Digest32 layoutSha256{};
    Span<const uint8_t> payload{};
    Span<const UniformBlockRemap> uniformBlocks{};
    Span<const CombinedSamplerRemap> combinedSamplers{};
};

struct BundleLoadOptions {
    // Reject any variant entry marked uncompiled during deserialization.
    bool rejectUncompiled = true;
    // Verify whole-bundle SHA-256 and every variant's payload SHA-256.
    bool verifyChecksums = true;
    // Validate SPIR-V 1.3 binary header / GLSL ES 3.00 profile and backend match.
    bool validatePayloads = true;
    // Legacy v1 multi-backend bundles used BackendType::Auto in the header;
    // fail closed by default per SHADER_PACKAGE.md §1 and RFC-0014 §6.
    bool allowLegacyAutoBackend = false;
    // Auto permits only v1. Metal requires explicit target versions (16:8:8).
    rhi::BackendType expectedBackend = rhi::BackendType::Auto;
    uint32_t metalMinIosVersion = 0;
    uint32_t metalMslVersion = 0;
};

[[nodiscard]] bool IsSupportedShaderBackend(rhi::BackendType backend) noexcept;
[[nodiscard]] bool IsSupportedNvshV1Backend(rhi::BackendType backend) noexcept;
[[nodiscard]] ShaderPayloadFormat ExpectedPayloadFormatForBackend(rhi::BackendType backend) noexcept;

// Deterministic 64-bit canonical hash covering variant identity, target backend,
// stage, payload format, surface orientation, entry point, layout digest, and
// payload digest. Independent of host pointer width or endianness.
[[nodiscard]] uint64_t ComputeCanonicalVariantHash64(StringView shaderId,
                                                     StringView variantKey,
                                                     StringView entryPoint,
                                                     rhi::ShaderStage stage,
                                                     rhi::BackendType targetBackend,
                                                     ShaderPayloadFormat payloadFormat,
                                                     ShaderSurfaceKind surfaceKind,
                                                     const Digest32& layoutSha256,
                                                     const Digest32& payloadSha256) noexcept;

// Validate a shader payload against its declared target backend, format, and stage.
[[nodiscard]] Result<void> ValidatePayloadForTarget(rhi::BackendType targetBackend,
                                                    ShaderPayloadFormat payloadFormat,
                                                    rhi::ShaderStage stage,
                                                    Span<const uint8_t> payload,
                                                    StringView entryPoint) noexcept;

// Deterministic little-endian binary serializer producing NVSH v1 wire bytes.
[[nodiscard]] Result<void> SerializeShaderBundle(AllocatorContext allocator,
                                                 rhi::BackendType bundleBackend,
                                                 Span<const ShaderVariantInput> variants,
                                                 Array<uint8_t>& outBytes) noexcept;

// Owns an aligned verified copy of an NVSH shader artifact bundle.
// Zero leaks on Reset() or destruction; all payload spans for SPIR-V are
// guaranteed 4-byte aligned for direct consumption by Vulkan/RHI.
class ShaderArtifactBundle {
public:
    ShaderArtifactBundle() noexcept = default;
    ~ShaderArtifactBundle() noexcept { Reset(); }

    ShaderArtifactBundle(const ShaderArtifactBundle&) = delete;
    ShaderArtifactBundle& operator=(const ShaderArtifactBundle&) = delete;
    ShaderArtifactBundle(ShaderArtifactBundle&& other) noexcept;
    ShaderArtifactBundle& operator=(ShaderArtifactBundle&& other) noexcept;

    [[nodiscard]] Result<void> LoadFromBytes(AllocatorContext allocator,
                                             Span<const uint8_t> bytes,
                                             const BundleLoadOptions& options = BundleLoadOptions{}) noexcept;

    void Reset() noexcept;

    [[nodiscard]] bool IsLoaded() const noexcept { return m_loaded; }
    [[nodiscard]] uint16_t Version() const noexcept {
        return !m_loaded ? 0u : (m_metalLibraryCount ? kMetalBundleVersion : kShaderBundleVersion);
    }
    [[nodiscard]] uint32_t MetalLibraryCount() const noexcept { return m_metalLibraryCount; }
    [[nodiscard]] rhi::BackendType BundleBackend() const noexcept { return m_bundleBackend; }
    [[nodiscard]] const Digest32& BundleSha256() const noexcept { return m_bundleSha256; }
    [[nodiscard]] size_t RawByteSize() const noexcept { return m_rawSize; }
    [[nodiscard]] Span<const uint8_t> RawBytes() const noexcept { return {m_rawBuffer, m_rawSize}; }
    [[nodiscard]] size_t VariantCount() const noexcept { return m_entries.Size(); }

    [[nodiscard]] const ShaderVariantArtifact* Entry(size_t index) const noexcept {
        return m_entries.TryGet(index);
    }

    // Lookup by variantKey + targetBackend (+ optional stage filter when stage != None).
    [[nodiscard]] const ShaderVariantArtifact* FindVariant(
            StringView variantKey,
            rhi::BackendType targetBackend,
            rhi::ShaderStage stage = rhi::ShaderStage::None) const noexcept;

    // Lookup by shaderId + variantKey + targetBackend.
    [[nodiscard]] const ShaderVariantArtifact* FindByShaderAndVariant(
            StringView shaderId,
            StringView variantKey,
            rhi::BackendType targetBackend) const noexcept;

    // Append all variants matching targetBackend to out (preserving bundle order).
    [[nodiscard]] Result<size_t> CollectVariantsForBackend(
            rhi::BackendType targetBackend,
            Array<const ShaderVariantArtifact*>& out) const noexcept;

private:
    [[nodiscard]] Result<void> LoadMetalV2(AllocatorContext allocator, Span<const uint8_t> bytes,
                                           const BundleLoadOptions& options) noexcept;
    AllocatorContext m_allocator{};
    uint8_t* m_rawBuffer = nullptr;
    size_t m_rawSize = 0;
    rhi::BackendType m_bundleBackend = rhi::BackendType::Auto;
    Digest32 m_bundleSha256{};
    Array<ShaderVariantArtifact> m_entries;
    Array<uint32_t> m_order;
    Array<UniformBlockRemap> m_uniformBlocks;
    Array<CombinedSamplerRemap> m_combinedSamplers;
    Array<MetalBindingRemap> m_metalBindings;
    Array<char> m_metalKeys;
    uint32_t m_metalLibraryCount = 0;
    bool m_loaded = false;
};

} // namespace nova::shader
