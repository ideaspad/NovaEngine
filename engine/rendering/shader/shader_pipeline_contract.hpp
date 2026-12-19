#pragma once

#include <stddef.h>
#include <stdint.h>

#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/error.hpp"
#include "shader/shader_package.hpp"
#include "text/string_view.hpp"

namespace nova::shader {

// Frozen layout constants aligned with presentation contracts (P00.a / P02.a).
inline constexpr uint32_t kQuadInstanceStrideBytes = 48u;
inline constexpr uint32_t kQuadInlineParamStrideBytes = 4u;
inline constexpr uint32_t kMeshVertexStrideBytes = 20u;
inline constexpr uint32_t kMeshTwoColorTintStrideBytes = 4u;
inline constexpr uint32_t kAnalyticBirthStrideBytes = 64u;
inline constexpr uint32_t kViewportUboByteSize = 32u;
inline constexpr uint32_t kAnalyticEmitterUboByteSize = 128u;
inline constexpr uint32_t kMaterialMaxFixedTextures = 4u;
inline constexpr uint32_t kMaterialMaxFixedConstantBytes = 256u;
inline constexpr uint32_t kCurveTextureExpectedWidth = 256u;
inline constexpr uint32_t kCurveTextureMaxRecordsPerRow = 64u;

// Unified pipeline purpose classification across base, extended, analytic, custom project, and compute passes.
enum class ShaderPipelinePurpose : uint8_t {
    Unknown = 0,
    QuadBase = 1,            // 48B per-instance stream (slot 0)
    QuadExtendedInline = 2,  // 48B per-instance (slot 0) + 4B u32 inline word (slot 1)
    QuadExtendedPaged = 3,   // 48B per-instance (slot 0) + 4B u32 param-page row (slot 1) + group 3 param page
    MeshBase = 4,            // 20B per-vertex stream (slot 0)
    MeshExtended = 5,        // 20B per-vertex stream (slot 0) + optional tint/param stream or extra attributes
    AnalyticParticle = 6,    // 20B local geom (slot 0) + 64B birth stream (slot 1) + 128B VS UBO (+ optional curve tex)
    CustomGraphics = 7,      // Validated TD-019 project shaderPasses graphics pipeline
    ComputeKernel = 8,       // Compute stage + workgroup + storage access (non-ESSL v3 only)
};

[[nodiscard]] inline const char* ShaderPipelinePurposeName(ShaderPipelinePurpose purpose) noexcept {
    switch (purpose) {
        case ShaderPipelinePurpose::Unknown: return "Unknown";
        case ShaderPipelinePurpose::QuadBase: return "QuadBase";
        case ShaderPipelinePurpose::QuadExtendedInline: return "QuadExtendedInline";
        case ShaderPipelinePurpose::QuadExtendedPaged: return "QuadExtendedPaged";
        case ShaderPipelinePurpose::MeshBase: return "MeshBase";
        case ShaderPipelinePurpose::MeshExtended: return "MeshExtended";
        case ShaderPipelinePurpose::AnalyticParticle: return "AnalyticParticle";
        case ShaderPipelinePurpose::CustomGraphics: return "CustomGraphics";
        case ShaderPipelinePurpose::ComputeKernel: return "ComputeKernel";
    }
    return "Unknown";
}

struct PipelineContractSummary {
    ShaderPipelinePurpose purpose = ShaderPipelinePurpose::Unknown;
    ShaderSurfaceKind orientation = ShaderSurfaceKind::Direct;
    uint32_t vertexBufferCount = 0;
    uint32_t vertexAttributeCount = 0;
    uint32_t vsTextureUnitCount = 0;
    uint32_t fsTextureUnitCount = 0;
    uint32_t combinedTextureUnitCount = 0;
    uint32_t materialFixedTextureCount = 0;
    uint32_t materialConstantBytes = 0;
    bool usesParamPage = false;
    bool usesCurveTexture = false;
    bool usesStencil = false;
    bool usesStorageRead = false;
    bool hasIntegerAttributes = false;
    bool valid = false;
};

// Returns natural bit width per component for PackageVertexFormat (8, 16, or 32).
[[nodiscard]] uint32_t PackageVertexFormatBitWidth(PackageVertexFormat fmt) noexcept;

// Validate an attribute format against expected scalar type, component count, and exact bit width.
// Rejects float-for-uint substitution (e.g. Float32 for Uint32) and narrow integer widths (Uint8x4/Uint16x2).
[[nodiscard]] Result<void> ValidateIntegerAttributeWidth(PackageVertexFormat format,
                                                         ReflectionScalar expectedScalar,
                                                         uint32_t expectedComponents,
                                                         uint32_t requiredBitWidth) noexcept;

// Checked 64-bit byte-range check for vertex/instance/birth stream binding segments.
// Rejects stride == 0, stride % 4 != 0, offset > capacity, or offset + count * stride > capacity.
[[nodiscard]] Result<void> ValidateVertexStreamRange(uint64_t bufferCapacityBytes,
                                                     uint64_t segmentByteOffset,
                                                     uint32_t strideBytes,
                                                     uint32_t elementCount) noexcept;

// Checked bounds preflight for paged material parameter textures (V02 / material.md §4).
// Rejects OOB reads against BOTH physical page height AND actually written row count (writtenRowCount).
[[nodiscard]] Result<void> ValidateParamPageRange(uint32_t pageWidthTexels,
                                                  uint32_t pageHeightRows,
                                                  uint32_t bytesPerRow,
                                                  uint32_t writtenRowCount,
                                                  uint32_t firstReadRow,
                                                  uint32_t readRowCount) noexcept;

// Validate analytic particle curve texture contract (particle-analytic.md §3.1: R32Float, 256 cols, <= 64 records/row).
[[nodiscard]] Result<void> ValidateCurveTextureContract(uint32_t width,
                                                        uint32_t height,
                                                        rhi::Format format,
                                                        uint32_t rowIndex,
                                                        uint32_t recordCount) noexcept;

// Validate fixed material UBO block size at (group, binding) against expected byte size.
// Rejects missing UBO, non-buffer kind, or reflected byte size mismatch (e.g. 12B vs 16B -> shader_program).
[[nodiscard]] Result<void> ValidateFixedMaterialUboSize(const ShaderPackageManifest& manifest,
                                                        size_t pipelineIndex,
                                                        uint32_t group,
                                                        uint32_t binding,
                                                        uint32_t expectedByteSize,
                                                        ShaderPackageDiagnostic* outDiag = nullptr) noexcept;

// Classify a validated graphics pipeline in manifest into its unified purpose family.
[[nodiscard]] ShaderPipelinePurpose ClassifyPipelinePurpose(const ShaderPackageManifest& manifest,
                                                            size_t pipelineIndex) noexcept;

// Inspect and validate a graphics pipeline against unified layout, stride, integer-width,
// stage-access, resource-range, slot-conflict, and orientation rules.
[[nodiscard]] Result<void> InspectGraphicsPipelineContract(const ShaderPackageManifest& manifest,
                                                           size_t pipelineIndex,
                                                           PipelineContractSummary& outSummary,
                                                           ShaderPackageDiagnostic* outDiag = nullptr) noexcept;

// Validate a graphics pipeline, optionally enforcing an exact expected ShaderPipelinePurpose.
[[nodiscard]] Result<void> ValidateUnifiedGraphicsPipeline(
        const ShaderPackageManifest& manifest,
        size_t pipelineIndex,
        ShaderPipelinePurpose expectedPurpose = ShaderPipelinePurpose::Unknown,
        ShaderPackageDiagnostic* outDiag = nullptr) noexcept;

// Strict validator for dual-stream 20B geom + 64B birth analytic particle pipelines (particle-analytic.md §2).
[[nodiscard]] Result<void> ValidateAnalyticParticlePipeline(const ShaderPackageManifest& manifest,
                                                            size_t pipelineIndex,
                                                            bool requireCurveTexture = false,
                                                            ShaderPackageDiagnostic* outDiag = nullptr) noexcept;

// Strict validator for 48B + 4B extended quad material pipelines (inline word or Group 3 param page).
[[nodiscard]] Result<void> ValidateQuadExtendedPipeline(const ShaderPackageManifest& manifest,
                                                        size_t pipelineIndex,
                                                        bool requireParamPage = false,
                                                        ShaderPackageDiagnostic* outDiag = nullptr) noexcept;

// Strict validator for a compute pipeline entry in a unified v3 manifest (non-ESSL only).
[[nodiscard]] Result<void> ValidateUnifiedComputePipeline(const ShaderPackageManifest& manifest,
                                                          size_t computePipelineIndex,
                                                          ShaderPackageDiagnostic* outDiag = nullptr) noexcept;

// Strict cross-stage validator between a compute writer pipeline and a graphics VS reader pipeline.
// Verifies matching storage binding (group, binding), exact byteSize, and exact member offsets/types/strides.
[[nodiscard]] Result<void> ValidateComputeGraphicsPairing(const ShaderPackageManifest& manifest,
                                                          size_t computePipelineIndex,
                                                          size_t graphicsPipelineIndex,
                                                          ShaderPackageDiagnostic* outDiag = nullptr) noexcept;

// Load a strict unified v3 shader container (rejecting legacy schemaVersion < 3 as shader_schema).
[[nodiscard]] Result<void> LoadUnifiedShaderContainerV3(AllocatorContext allocator,
                                                        StringView canonicalJsonBytes,
                                                        ShaderPackageManifest& outManifest,
                                                        ShaderPackageDiagnostic* outDiag = nullptr) noexcept;

} // namespace nova::shader
