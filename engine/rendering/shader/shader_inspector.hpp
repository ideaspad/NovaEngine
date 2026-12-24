#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "device/rhi_types.hpp"
#include "sequence/span.hpp"
#include "shader/shader_artifact.hpp"
#include "shader/shader_digest.hpp"
#include "text/string_view.hpp"

namespace nova::shader {

inline constexpr uint32_t kShaderInspectorMaxEntryPoints = 32u;
inline constexpr uint32_t kShaderInspectorMaxEntryPointNameBytes = 128u;

enum class ShaderPayloadFormatMask : uint32_t {
    None = 0u,
    Spirv13 = 1u << 0,
    GlslEs300 = 1u << 1,
    Dxil = 1u << 2,
    MetalLibrary = 1u << 3,
};

[[nodiscard]] constexpr ShaderPayloadFormatMask operator|(ShaderPayloadFormatMask a,
                                                          ShaderPayloadFormatMask b) noexcept {
    return static_cast<ShaderPayloadFormatMask>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}

[[nodiscard]] constexpr ShaderPayloadFormatMask operator&(ShaderPayloadFormatMask a,
                                                          ShaderPayloadFormatMask b) noexcept {
    return static_cast<ShaderPayloadFormatMask>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
}

constexpr ShaderPayloadFormatMask& operator|=(ShaderPayloadFormatMask& a,
                                             ShaderPayloadFormatMask b) noexcept {
    a = a | b;
    return a;
}

[[nodiscard]] constexpr bool HasPayloadFormat(ShaderPayloadFormatMask set,
                                              ShaderPayloadFormatMask bit) noexcept {
    return (static_cast<uint32_t>(set) & static_cast<uint32_t>(bit)) != 0u;
}

[[nodiscard]] constexpr ShaderPayloadFormatMask PayloadFormatToMask(ShaderPayloadFormat format) noexcept {
    switch (format) {
        case ShaderPayloadFormat::Spirv13: return ShaderPayloadFormatMask::Spirv13;
        case ShaderPayloadFormat::GlslEs300: return ShaderPayloadFormatMask::GlslEs300;
        case ShaderPayloadFormat::Dxil: return ShaderPayloadFormatMask::Dxil;
        case ShaderPayloadFormat::MetalLibrary: return ShaderPayloadFormatMask::MetalLibrary;
        case ShaderPayloadFormat::Unknown: break;
    }
    return ShaderPayloadFormatMask::None;
}

enum class ShaderPackageIntegrityStatus : uint8_t {
    Valid = 0,
    EmptyInput = 1,
    TruncatedHeader = 2,
    InvalidMagic = 3,
    UnsupportedVersion = 4,
    InvalidHeaderSize = 5,
    SizeMismatch = 6,
    InvalidBackend = 7,
    TableOutOfBounds = 8,
    ChecksumMismatch = 9,
    InvalidEntry = 10,
    InvalidStringRef = 11,
    InvalidRemapTable = 12,
    InvalidPayloadRange = 13,
    InvalidMetalLibrary = 14,
    ExceedsLimits = 15,
};

[[nodiscard]] inline const char* ShaderPackageIntegrityStatusName(ShaderPackageIntegrityStatus status) noexcept {
    switch (status) {
        case ShaderPackageIntegrityStatus::Valid: return "Valid";
        case ShaderPackageIntegrityStatus::EmptyInput: return "EmptyInput";
        case ShaderPackageIntegrityStatus::TruncatedHeader: return "TruncatedHeader";
        case ShaderPackageIntegrityStatus::InvalidMagic: return "InvalidMagic";
        case ShaderPackageIntegrityStatus::UnsupportedVersion: return "UnsupportedVersion";
        case ShaderPackageIntegrityStatus::InvalidHeaderSize: return "InvalidHeaderSize";
        case ShaderPackageIntegrityStatus::SizeMismatch: return "SizeMismatch";
        case ShaderPackageIntegrityStatus::InvalidBackend: return "InvalidBackend";
        case ShaderPackageIntegrityStatus::TableOutOfBounds: return "TableOutOfBounds";
        case ShaderPackageIntegrityStatus::ChecksumMismatch: return "ChecksumMismatch";
        case ShaderPackageIntegrityStatus::InvalidEntry: return "InvalidEntry";
        case ShaderPackageIntegrityStatus::InvalidStringRef: return "InvalidStringRef";
        case ShaderPackageIntegrityStatus::InvalidRemapTable: return "InvalidRemapTable";
        case ShaderPackageIntegrityStatus::InvalidPayloadRange: return "InvalidPayloadRange";
        case ShaderPackageIntegrityStatus::InvalidMetalLibrary: return "InvalidMetalLibrary";
        case ShaderPackageIntegrityStatus::ExceedsLimits: return "ExceedsLimits";
    }
    return "InvalidEntry";
}

struct ShaderEntryPointSummary {
    char name[kShaderInspectorMaxEntryPointNameBytes]{};
    uint16_t nameLength = 0u;
    rhi::ShaderStage stage = rhi::ShaderStage::None;
    ShaderPayloadFormat payloadFormat = ShaderPayloadFormat::Unknown;

    [[nodiscard]] StringView NameView() const noexcept {
        return StringView(name, static_cast<size_t>(nameLength));
    }
};

struct ShaderPackageInspectOptions {
    // Verify whole-bundle SHA-256 and every variant/library SHA-256 and canonical hash.
    bool verifyChecksums = true;
    // Validate SPIR-V 1.3 / DXIL DXBC / GLSL ES 3.00 / Metal MTLB payload headers.
    bool validatePayloads = true;
    // Permit inspecting legacy v1 multi-backend bundles (BackendType::Auto).
    bool allowLegacyAutoBackend = true;
};

// Bounded zero-allocation diagnostic summary for an NVSH v1 or NVSH v2 binary package.
struct ShaderPackageSummary {
    ShaderPackageIntegrityStatus integrity = ShaderPackageIntegrityStatus::EmptyInput;
    uint16_t formatVersion = 0u;
    rhi::BackendType bundleBackend = rhi::BackendType::Null;
    uint32_t totalBytes = 0u;
    uint32_t variantCount = 0u;
    uint32_t metalLibraryCount = 0u;
    uint32_t metalMinIosVersion = 0u;
    uint32_t metalMslVersion = 0u;
    rhi::ShaderStage stageMask = rhi::ShaderStage::None;
    ShaderPayloadFormatMask payloadFormatMask = ShaderPayloadFormatMask::None;
    uint32_t uniformBlockCount = 0u;
    uint32_t uniformRemapCount = 0u;
    uint32_t samplerBindingCount = 0u;
    uint32_t samplerRemapCount = 0u;
    uint32_t metalBindingCount = 0u;
    uint32_t totalBindingCount = 0u;
    uint32_t vertexAttributeCount = 0u;
    uint32_t compiledVariantCount = 0u;
    uint32_t uncompiledVariantCount = 0u;
    uint32_t totalPayloadBytes = 0u;
    uint32_t entryPointCount = 0u;
    uint32_t entryPointOverflowCount = 0u;
    uint32_t failedIndex = 0u;
    Digest32 bundleSha256{};
    ShaderEntryPointSummary entryPoints[kShaderInspectorMaxEntryPoints]{};

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return integrity == ShaderPackageIntegrityStatus::Valid;
    }

    [[nodiscard]] constexpr bool HasStage(rhi::ShaderStage bit) const noexcept {
        return rhi::HasStage(stageMask, bit);
    }

    [[nodiscard]] constexpr bool HasPayloadFormat(ShaderPayloadFormatMask bit) const noexcept {
        return nova::shader::HasPayloadFormat(payloadFormatMask, bit);
    }
};

static_assert(std::is_trivially_copyable_v<ShaderPackageSummary>,
              "ShaderPackageSummary must stay zero-alloc and trivially copyable");

// Zero-allocation fail-closed diagnostic inspector for NVSH v1 and NVSH v2 packages.
// Never mutates input bytes and never allocates heap memory.
// On any integrity failure, IsValid() is false, integrity and failedIndex identify the
// failure, and all untrusted stage/binding/entryPoint aggregates are cleared to zero.
[[nodiscard]] ShaderPackageSummary InspectShaderPackageSummary(
        Span<const uint8_t> bytes,
        const ShaderPackageInspectOptions& options = ShaderPackageInspectOptions{}) noexcept;

} // namespace nova::shader
