#pragma once

#include <stddef.h>
#include <stdint.h>

#include "compute/compute_types.hpp"
#include "device/rhi_types.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"

namespace nova::rhi::compute {

inline constexpr const char* kComputeShaderSectionContractTag = "nova.shader.compute.v3";

// Resource kinds aligned with P02/P08 unified container schemaVersion=3.
enum class ComputeResourceKind : u8 {
    UniformBuffer = 0,
    SampledTexture = 1,
    Sampler = 2,
    ReadOnlyStorageBuffer = 3,
    ReadWriteStorageBuffer = 4,
    ReadOnlyStorageTexture = 5,
    ReadWriteStorageTexture = 6,
};

[[nodiscard]] constexpr bool IsStorageResourceKind(ComputeResourceKind kind) noexcept {
    return kind == ComputeResourceKind::ReadOnlyStorageBuffer ||
           kind == ComputeResourceKind::ReadWriteStorageBuffer ||
           kind == ComputeResourceKind::ReadOnlyStorageTexture ||
           kind == ComputeResourceKind::ReadWriteStorageTexture;
}

[[nodiscard]] constexpr bool IsWritableStorageKind(ComputeResourceKind kind) noexcept {
    return kind == ComputeResourceKind::ReadWriteStorageBuffer ||
           kind == ComputeResourceKind::ReadWriteStorageTexture;
}

[[nodiscard]] constexpr bool IsBufferResourceKind(ComputeResourceKind kind) noexcept {
    return kind == ComputeResourceKind::UniformBuffer ||
           kind == ComputeResourceKind::ReadOnlyStorageBuffer ||
           kind == ComputeResourceKind::ReadWriteStorageBuffer;
}

[[nodiscard]] constexpr bool IsTextureResourceKind(ComputeResourceKind kind) noexcept {
    return kind == ComputeResourceKind::SampledTexture ||
           kind == ComputeResourceKind::ReadOnlyStorageTexture ||
           kind == ComputeResourceKind::ReadWriteStorageTexture;
}

[[nodiscard]] constexpr bool IsValidComputeResourceKind(ComputeResourceKind kind) noexcept {
    return static_cast<u8>(kind) <= static_cast<u8>(ComputeResourceKind::ReadWriteStorageTexture);
}

// Metal binding table kind code aligned with P02 #42:
// buffer/storage_buffer_* -> 1, texture/storage_texture_* -> 2, sampler -> 3, invalid -> 0.
[[nodiscard]] constexpr u32 ComputeResourceMetalKind(ComputeResourceKind kind) noexcept {
    if (IsBufferResourceKind(kind)) {
        return 1u;
    }
    if (IsTextureResourceKind(kind)) {
        return 2u;
    }
    if (kind == ComputeResourceKind::Sampler) {
        return 3u;
    }
    return 0u;
}

enum class ComputePayloadFormat : u8 {
    Unknown = 0,
    Spirv13 = 1,
    Dxil = 2,
    MetalLib = 3,
};

enum class ComputeDrawMode : u8 {
    DirectInstanced = 0,
    IndirectIndexed = 1,
};

// Reflection binding record (particle-compute.md §2, aligned with P02/P08).
// Entries in a kernel or purpose MUST be sorted uniquely by (group, binding).
struct ComputeBindingReflection {
    u32 group = 0;
    u32 binding = 0;
    ComputeResourceKind kind = ComputeResourceKind::UniformBuffer;
    ComputeAccessMode access = ComputeAccessMode::ReadOnly;
    ShaderStage stages = ShaderStage::Compute;
    u32 alignment = 4;
    u64 minByteSize = 0;
    u32 elementStride = 0;
    u32 physicalSlot = 0;
    u64 memberLayoutHash = 0;
};

// Reflection record for one compute kernel stage (particle-compute.md §2).
struct ComputeKernelReflection {
    StringView variantKey{};
    StringView kernelId{};
    StringView entryPoint{};
    ShaderStage stage = ShaderStage::Compute;
    u32 workgroupSizeX = 0;
    u32 workgroupSizeY = 0;
    u32 workgroupSizeZ = 0;
    u32 sharedMemoryBytes = 0;
    ComputeCapabilityBits requiredCapabilities = ComputeCapabilityBits::Compute;
    ComputePayloadFormat payloadFormat = ComputePayloadFormat::Unknown;
    u64 payloadByteSize = 0;
    Digest256 layoutDigest{};
    Digest256 reflectionDigest{};
    Digest256 payloadDigest{};
    Digest256 outputLayoutDigest{};
    Span<const ComputeBindingReflection> bindings{};
};

// Compute purpose record linking compute stages, state/output layout digests,
// draw mode, and paired graphics vertex-read storage bindings.
struct ComputePurposeReflection {
    StringView purposeId{};
    u32 effectVersion = 1;
    u32 dependencyGroupId = 0;
    u64 attributeMask = 0;
    Span<const StringView> stageSequence{};
    u32 workgroupVariant = 64;
    Digest256 statePageLayoutDigest{};
    Digest256 outputPageLayoutDigest{};
    StringView materialPurposeId{};
    ComputeDrawMode drawMode = ComputeDrawMode::DirectInstanced;
    Span<const ComputeBindingReflection> vertexReadBindings{};
};

// Optional compute section inside the unified v3 shader container.
// WebGL2 and Android GLES3 MUST provide empty kernels and purposes tables.
struct ComputeShaderSectionDesc {
    u32 contractVersion = kComputeContractVersion;
    StringView contractTag = StringView(kComputeShaderSectionContractTag);
    StringView buildId{};
    GraphicsProfile targetProfile = GraphicsProfile::Invalid;
    BackendType backend = BackendType::Auto;
    Digest256 toolchainDigest{};
    Span<const ComputeKernelReflection> kernels{};
    Span<const ComputePurposeReflection> purposes{};
};

struct ComputeReflectionDiagnostic {
    ErrorCode code = ErrorCode::Ok;
    u32 kernelIndex = kInvalidIndex32;
    u32 purposeIndex = kInvalidIndex32;
    u32 group = kInvalidIndex32;
    u32 binding = kInvalidIndex32;
    const char* message = "";
};

// Runtime binding slot pairing (group, binding) with a concrete storage buffer or texture access.
struct RuntimeComputeBinding {
    u32 group = 0;
    u32 binding = 0;
    bool isTexture = false;
    StorageBufferAccessDesc bufferAccess{};
    NormalizedBufferDesc bufferDesc{};
    StorageTextureAccessDesc textureAccess{};
    NormalizedTextureDesc textureDesc{};
    FormatCapabilities textureFormatCaps{};
};

[[nodiscard]] bool IsPayloadFormatValidForProfile(GraphicsProfile profile, BackendType backend,
                                                  ComputePayloadFormat format) noexcept;

[[nodiscard]] Result<void> ValidateComputeKernelReflection(
        const ComputeKernelReflection& kernel, const ComputeCapabilities& caps,
        ComputeReflectionDiagnostic* outDiag = nullptr) noexcept;

[[nodiscard]] Result<void> ValidateComputePurposeReflection(
        const ComputePurposeReflection& purpose, Span<const ComputeKernelReflection> kernels,
        const ComputeCapabilities& caps, ComputeReflectionDiagnostic* outDiag = nullptr) noexcept;

[[nodiscard]] Result<void> ValidateComputeShaderSection(
        const ComputeShaderSectionDesc& section, const ComputeCapabilities& caps,
        ComputeReflectionDiagnostic* outDiag = nullptr) noexcept;

// Validates that runtime bound storage buffers/textures exactly satisfy a compute kernel's
// reflection (missing binding, kind mismatch, write-permission mismatch, stride/minSize/alignment,
// and intra-dispatch overlapping read/write aliasing).
[[nodiscard]] Result<void> ValidateRuntimeBindingsAgainstKernel(
        const ComputeKernelReflection& kernel, Span<const RuntimeComputeBinding> boundResources,
        const ComputeCapabilities& caps, ComputeReflectionDiagnostic* outDiag = nullptr) noexcept;

} // namespace nova::rhi::compute
