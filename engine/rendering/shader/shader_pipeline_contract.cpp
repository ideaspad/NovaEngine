#include "shader/shader_pipeline_contract.hpp"

#include "memory/capacity.hpp"

namespace nova::shader {

namespace {

#if defined(__GNUC__) || defined(__clang__)
#define NOVA_CONTRACT_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_CONTRACT_NOINLINE __declspec(noinline)
#else
#define NOVA_CONTRACT_NOINLINE
#endif

#if defined(__EMSCRIPTEN__) && defined(NOVA_SHIPPING) && NOVA_SHIPPING
[[nodiscard]] NOVA_CONTRACT_NOINLINE Error MakeContractErrorShipping(
        ShaderPackageDiagnostic* diag,
        ShaderPackageErrorCode pkgCode,
        ErrorCode code,
        uint32_t pos = 0u) noexcept {
    if (diag != nullptr) {
        diag->Reset();
        diag->code = pkgCode;
        diag->errorCode = code;
        diag->tableIndex = pos;
    }
    return Error{code, StringView{}, StringView{}, pos};
}
[[nodiscard]] inline Error MakeContractError(ShaderPackageDiagnostic* diag,
                                             ShaderPackageErrorCode pkgCode,
                                             ErrorCode code,
                                             const char*,
                                             uint32_t pos = 0u) noexcept {
    return MakeContractErrorShipping(diag, pkgCode, code, pos);
}
#else
[[nodiscard]] NOVA_CONTRACT_NOINLINE Error MakeContractError(ShaderPackageDiagnostic* diag,
                                      ShaderPackageErrorCode pkgCode,
                                      ErrorCode code,
                                      const char* message,
                                      uint32_t pos = 0u) noexcept {
    if (diag != nullptr) {
        diag->Reset();
        diag->code = pkgCode;
        diag->errorCode = code;
        diag->tableIndex = pos;
    }
    return Error{code, StringView(ShaderPackageErrorCodeName(pkgCode)), StringView(message), pos};
}
#endif

[[nodiscard]] const rhi::VertexBufferLayout* FindVertexBuffer(const PipelineRecordV2& pipe, uint32_t slot) noexcept {
    for (size_t i = 0; i < pipe.vertexBuffers.Size(); ++i) {
        if (pipe.vertexBuffers[i].slot == slot) {
            return pipe.vertexBuffers.TryGet(i);
        }
    }
    return nullptr;
}

[[nodiscard]] const PackageVertexAttribute* FindVertexAttribute(const PipelineRecordV2& pipe, uint32_t location) noexcept {
    for (size_t i = 0; i < pipe.vertexAttributes.Size(); ++i) {
        if (pipe.vertexAttributes[i].location == location) {
            return pipe.vertexAttributes.TryGet(i);
        }
    }
    return nullptr;
}

[[nodiscard]] const ProgramResourceEntry* FindProgramResource(const Array<ProgramResourceEntry>& layout,
                                                              uint32_t group,
                                                              uint32_t binding) noexcept {
    for (size_t i = 0; i < layout.Size(); ++i) {
        if (layout[i].group == group && layout[i].binding == binding) {
            return layout.TryGet(i);
        }
    }
    return nullptr;
}

#if !defined(__EMSCRIPTEN__) || defined(NOVA_SHADER_ENABLE_COMPUTE_PARSER)
[[nodiscard]] bool MembersMatchExact(const Array<UboMemberReflection>& a,
                                     const Array<UboMemberReflection>& b) noexcept {
    if (a.Size() != b.Size()) {
        return false;
    }
    for (size_t i = 0; i < a.Size(); ++i) {
        const UboMemberReflection& x = a[i];
        const UboMemberReflection& y = b[i];
        if (x.name.View() != y.name.View() || x.scalar != y.scalar || x.rows != y.rows ||
            x.columns != y.columns || x.offset != y.offset || x.size != y.size || x.count != y.count ||
            x.arrayStride != y.arrayStride || x.matrixStride != y.matrixStride || x.rowMajor != y.rowMajor) {
            return false;
        }
    }
    return true;
}
#endif

[[nodiscard]] bool HasColorFormatSlot(PackageVertexFormat fmt) noexcept {
    return fmt == PackageVertexFormat::Unorm8x4 || fmt == PackageVertexFormat::Uint8x4;
}

[[nodiscard]] bool MatchesQuadSlot0(const PipelineRecordV2& pipe) noexcept {
    const rhi::VertexBufferLayout* vb0 = FindVertexBuffer(pipe, 0u);
    if (vb0 == nullptr || vb0->stride != kQuadInstanceStrideBytes || !vb0->perInstance) {
        return false;
    }
    const PackageVertexAttribute* a0 = FindVertexAttribute(pipe, 0u);
    const PackageVertexAttribute* a1 = FindVertexAttribute(pipe, 1u);
    const PackageVertexAttribute* a2 = FindVertexAttribute(pipe, 2u);
    const PackageVertexAttribute* a3 = FindVertexAttribute(pipe, 3u);
    const PackageVertexAttribute* a4 = FindVertexAttribute(pipe, 4u);
    return a0 != nullptr && a0->bufferSlot == 0u && a0->format == PackageVertexFormat::Float32x4 && a0->offset == 0u &&
           a1 != nullptr && a1->bufferSlot == 0u && a1->format == PackageVertexFormat::Float32x2 && a1->offset == 16u &&
           a2 != nullptr && a2->bufferSlot == 0u && HasColorFormatSlot(a2->format) && a2->offset == 24u &&
           a3 != nullptr && a3->bufferSlot == 0u && a3->format == PackageVertexFormat::Uint32 && a3->offset == 28u &&
           a4 != nullptr && a4->bufferSlot == 0u && a4->format == PackageVertexFormat::Float32x4 && a4->offset == 32u;
}

[[nodiscard]] bool MatchesMeshSlot0(const PipelineRecordV2& pipe) noexcept {
    const rhi::VertexBufferLayout* vb0 = FindVertexBuffer(pipe, 0u);
    if (vb0 == nullptr || vb0->stride != kMeshVertexStrideBytes || vb0->perInstance) {
        return false;
    }
    const PackageVertexAttribute* a0 = FindVertexAttribute(pipe, 0u);
    const PackageVertexAttribute* a1 = FindVertexAttribute(pipe, 1u);
    const PackageVertexAttribute* a2 = FindVertexAttribute(pipe, 2u);
    return a0 != nullptr && a0->bufferSlot == 0u && a0->format == PackageVertexFormat::Float32x2 && a0->offset == 0u &&
           a1 != nullptr && a1->bufferSlot == 0u && HasColorFormatSlot(a1->format) && a1->offset == 8u &&
           a2 != nullptr && a2->bufferSlot == 0u && a2->format == PackageVertexFormat::Float32x2 && a2->offset == 12u;
}

[[nodiscard]] bool HasGroup3ParamPage(const ProgramRecordV2& prog) noexcept {
    const ProgramResourceEntry* tex = FindProgramResource(prog.materialLayout, 3u, 0u);
    const ProgramResourceEntry* smp = FindProgramResource(prog.materialLayout, 3u, 1u);
    return tex != nullptr && tex->kind == ReflectionResourceKind::Texture && (tex->stageVisibility & 2u) != 0u &&
           smp != nullptr && smp->kind == ReflectionResourceKind::Sampler && (smp->stageVisibility & 2u) != 0u;
}

[[nodiscard]] bool HasGroup1CurveTexture(const ProgramRecordV2& prog) noexcept {
    const ProgramResourceEntry* tex = FindProgramResource(prog.materialLayout, 1u, 2u);
    const ProgramResourceEntry* smp = FindProgramResource(prog.materialLayout, 1u, 3u);
    return tex != nullptr && tex->kind == ReflectionResourceKind::Texture && (tex->stageVisibility & 1u) != 0u &&
           smp != nullptr && smp->kind == ReflectionResourceKind::Sampler && (smp->stageVisibility & 1u) != 0u;
}

[[nodiscard]] bool HasAnalyticBirthSlot1(const PipelineRecordV2& pipe) noexcept {
    const rhi::VertexBufferLayout* vb1 = FindVertexBuffer(pipe, 1u);
    if (vb1 == nullptr || vb1->stride != kAnalyticBirthStrideBytes || !vb1->perInstance) {
        return false;
    }
    const PackageVertexAttribute* a3 = FindVertexAttribute(pipe, 3u);
    const PackageVertexAttribute* a4 = FindVertexAttribute(pipe, 4u);
    const PackageVertexAttribute* a5 = FindVertexAttribute(pipe, 5u);
    const PackageVertexAttribute* a6 = FindVertexAttribute(pipe, 6u);
    const PackageVertexAttribute* a7 = FindVertexAttribute(pipe, 7u);
    const PackageVertexAttribute* a8 = FindVertexAttribute(pipe, 8u);
    const PackageVertexAttribute* a9 = FindVertexAttribute(pipe, 9u);
    if (a3 == nullptr || a4 == nullptr || a5 == nullptr || a6 == nullptr || a9 == nullptr) {
        return false;
    }
    if (a3->bufferSlot != 1u || a3->format != PackageVertexFormat::Float32x4 || a3->offset != 0u ||
        a4->bufferSlot != 1u || a4->format != PackageVertexFormat::Float32x4 || a4->offset != 16u ||
        a5->bufferSlot != 1u || a5->format != PackageVertexFormat::Float32x4 || a5->offset != 32u ||
        a6->bufferSlot != 1u || a6->format != PackageVertexFormat::Uint32 || a6->offset != 48u ||
        a9->bufferSlot != 1u || a9->format != PackageVertexFormat::Uint32 || a9->offset != 60u) {
        return false;
    }
    // RNG sequence words (7 & 8) must either both be present as Uint32 @ 52/56 or both omitted (no-RNG variant).
    if ((a7 == nullptr) != (a8 == nullptr)) {
        return false;
    }
    if (a7 != nullptr) {
        if (a7->bufferSlot != 1u || a7->format != PackageVertexFormat::Uint32 || a7->offset != 52u ||
            a8->bufferSlot != 1u || a8->format != PackageVertexFormat::Uint32 || a8->offset != 56u) {
            return false;
        }
    }
    return true;
}

} // namespace

uint32_t PackageVertexFormatBitWidth(PackageVertexFormat fmt) noexcept {
    switch (fmt) {
        case PackageVertexFormat::Uint8x4:
        case PackageVertexFormat::Unorm8x4:
            return 8u;
        case PackageVertexFormat::Uint16x2:
        case PackageVertexFormat::Uint16x4:
            return 16u;
        case PackageVertexFormat::Float32:
        case PackageVertexFormat::Float32x2:
        case PackageVertexFormat::Float32x3:
        case PackageVertexFormat::Float32x4:
        case PackageVertexFormat::Uint32:
            return 32u;
    }
    return 0u;
}

Result<void> ValidateIntegerAttributeWidth(PackageVertexFormat format,
                                           ReflectionScalar expectedScalar,
                                           uint32_t expectedComponents,
                                           uint32_t requiredBitWidth) noexcept {
    if (PackageVertexFormatScalar(format) != expectedScalar) {
        return Result<void>::Failure(MakeContractError(
                nullptr, ShaderPackageErrorCode::Pipeline, ErrorCode::IncompatibleContent,
                "vertex attribute scalar type mismatch (float/uint substitution forbidden)"));
    }
    if (PackageVertexFormatComponents(format) != expectedComponents) {
        return Result<void>::Failure(MakeContractError(
                nullptr, ShaderPackageErrorCode::Pipeline, ErrorCode::IncompatibleContent,
                "vertex attribute component count mismatch"));
    }
    if (PackageVertexFormatBitWidth(format) != requiredBitWidth) {
        return Result<void>::Failure(MakeContractError(
                nullptr, ShaderPackageErrorCode::Pipeline, ErrorCode::IncompatibleContent,
                "vertex attribute integer bit width mismatch"));
    }
    return Result<void>::Success();
}

Result<void> ValidateVertexStreamRange(uint64_t bufferCapacityBytes,
                                       uint64_t segmentByteOffset,
                                       uint32_t strideBytes,
                                       uint32_t elementCount) noexcept {
    if (strideBytes == 0u || (strideBytes % 4u) != 0u) {
        return Result<void>::Failure(MakeContractError(
                nullptr, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument,
                "vertex stream stride must be a non-zero multiple of 4"));
    }
    if (segmentByteOffset > bufferCapacityBytes) {
        return Result<void>::Failure(MakeContractError(
                nullptr, ShaderPackageErrorCode::Pipeline, ErrorCode::OutOfCapacity,
                "vertex stream segment offset exceeds buffer capacity"));
    }
    if (elementCount == 0u) {
        return Result<void>::Success();
    }
    if (static_cast<uint64_t>(elementCount) > UINT64_MAX / static_cast<uint64_t>(strideBytes)) {
        return Result<void>::Failure(MakeContractError(
                nullptr, ShaderPackageErrorCode::Pipeline, ErrorCode::SizeOverflow,
                "vertex stream byte span overflow"));
    }
    const uint64_t spanBytes = static_cast<uint64_t>(elementCount) * static_cast<uint64_t>(strideBytes);
    if (spanBytes > bufferCapacityBytes - segmentByteOffset) {
        return Result<void>::Failure(MakeContractError(
                nullptr, ShaderPackageErrorCode::Pipeline, ErrorCode::OutOfCapacity,
                "vertex stream byte range exceeds buffer capacity"));
    }
    return Result<void>::Success();
}

Result<void> ValidateParamPageRange(uint32_t pageWidthTexels,
                                    uint32_t pageHeightRows,
                                    uint32_t bytesPerRow,
                                    uint32_t writtenRowCount,
                                    uint32_t firstReadRow,
                                    uint32_t readRowCount) noexcept {
    if (pageWidthTexels == 0u || pageHeightRows == 0u || bytesPerRow == 0u || (bytesPerRow % 16u) != 0u) {
        return Result<void>::Failure(MakeContractError(
                nullptr, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument,
                "invalid material param page geometry"));
    }
    size_t expectedRowBytes = 0;
    if (!CheckByteSize(pageWidthTexels, 16u, expectedRowBytes) || expectedRowBytes != bytesPerRow) {
        return Result<void>::Failure(MakeContractError(
                nullptr, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument,
                "param page bytesPerRow disagrees with RGBA32F texel width"));
    }
    if (writtenRowCount > pageHeightRows) {
        return Result<void>::Failure(MakeContractError(
                nullptr, ShaderPackageErrorCode::Pipeline, ErrorCode::OutOfCapacity,
                "param page writtenRowCount exceeds physical page height"));
    }
    if (firstReadRow > writtenRowCount || readRowCount > writtenRowCount - firstReadRow) {
        return Result<void>::Failure(MakeContractError(
                nullptr, ShaderPackageErrorCode::Pipeline, ErrorCode::OutOfCapacity,
                "param page read range accesses unwritten or out-of-bounds rows"));
    }
    return Result<void>::Success();
}

Result<void> ValidateCurveTextureContract(uint32_t width,
                                          uint32_t height,
                                          rhi::Format format,
                                          uint32_t rowIndex,
                                          uint32_t recordCount) noexcept {
    if (format != rhi::Format::R32Float) {
        return Result<void>::Failure(MakeContractError(
                nullptr, ShaderPackageErrorCode::Pipeline, ErrorCode::IncompatibleContent,
                "analytic curve texture must use R32Float format"));
    }
    if (width != kCurveTextureExpectedWidth || height == 0u || (height & (height - 1u)) != 0u) {
        return Result<void>::Failure(MakeContractError(
                nullptr, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument,
                "analytic curve texture requires width=256 and power-of-two height"));
    }
    if (rowIndex >= height) {
        return Result<void>::Failure(MakeContractError(
                nullptr, ShaderPackageErrorCode::Pipeline, ErrorCode::OutOfCapacity,
                "analytic curve rowIndex exceeds curve texture height"));
    }
    if (recordCount == 0u || recordCount > kCurveTextureMaxRecordsPerRow) {
        return Result<void>::Failure(MakeContractError(
                nullptr, ShaderPackageErrorCode::Pipeline, ErrorCode::OutOfCapacity,
                "analytic curve recordCount must be in [1, 64]"));
    }
    return Result<void>::Success();
}

Result<void> ValidateFixedMaterialUboSize(const ShaderPackageManifest& manifest,
                                          size_t pipelineIndex,
                                          uint32_t group,
                                          uint32_t binding,
                                          uint32_t expectedByteSize,
                                          ShaderPackageDiagnostic* outDiag) noexcept {
    if (!manifest.IsLoaded()) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Schema, ErrorCode::InvalidState, "manifest not loaded"));
    }
    const PipelineRecordV2* pipe = manifest.Pipeline(pipelineIndex);
    if (pipe == nullptr) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "pipelineIndex out of range"));
    }
    const ProgramRecordV2* prog = manifest.Program(pipe->programIndex);
    if (prog == nullptr) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Program, ErrorCode::NotFound, "program missing"));
    }
    const ProgramResourceEntry* ubo = FindProgramResource(prog->materialLayout, group, binding);
    if (ubo == nullptr || ubo->kind != ReflectionResourceKind::Buffer) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Program, ErrorCode::NotFound,
                "fixed material UBO missing at declared (group, binding)", static_cast<uint32_t>(pipelineIndex)));
    }
    if (ubo->byteSize != expectedByteSize) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Program, ErrorCode::IncompatibleContent,
                "fixed material UBO reflected byteSize mismatches contract", static_cast<uint32_t>(pipelineIndex)));
    }
    return Result<void>::Success();
}

ShaderPipelinePurpose ClassifyPipelinePurpose(const ShaderPackageManifest& manifest, size_t pipelineIndex) noexcept {
    if (!manifest.IsLoaded()) {
        return ShaderPipelinePurpose::Unknown;
    }
    const PipelineRecordV2* pipe = manifest.Pipeline(pipelineIndex);
    if (pipe == nullptr) {
        return ShaderPipelinePurpose::Unknown;
    }
    const ProgramRecordV2* prog = manifest.Program(pipe->programIndex);
    if (prog == nullptr) {
        return ShaderPipelinePurpose::Unknown;
    }

    if (MatchesMeshSlot0(*pipe) && pipe->vertexBuffers.Size() == 2u && HasAnalyticBirthSlot1(*pipe)) {
        return ShaderPipelinePurpose::AnalyticParticle;
    }
    if (MatchesQuadSlot0(*pipe)) {
        if (pipe->vertexBuffers.Size() == 1u && pipe->vertexAttributes.Size() == 5u) {
            return ShaderPipelinePurpose::QuadBase;
        }
        const rhi::VertexBufferLayout* vb1 = FindVertexBuffer(*pipe, 1u);
        const PackageVertexAttribute* a5 = FindVertexAttribute(*pipe, 5u);
        if (pipe->vertexBuffers.Size() == 2u && pipe->vertexAttributes.Size() == 6u &&
            vb1 != nullptr && vb1->stride == kQuadInlineParamStrideBytes && vb1->perInstance &&
            a5 != nullptr && a5->bufferSlot == 1u && a5->format == PackageVertexFormat::Uint32 && a5->offset == 0u) {
            return HasGroup3ParamPage(*prog) ? ShaderPipelinePurpose::QuadExtendedPaged
                                             : ShaderPipelinePurpose::QuadExtendedInline;
        }
    }
    if (MatchesMeshSlot0(*pipe)) {
        if (pipe->vertexBuffers.Size() == 1u && pipe->vertexAttributes.Size() == 3u) {
            return ShaderPipelinePurpose::MeshBase;
        }
        return ShaderPipelinePurpose::MeshExtended;
    }
    return ShaderPipelinePurpose::CustomGraphics;
}

Result<void> InspectGraphicsPipelineContract(const ShaderPackageManifest& manifest,
                                             size_t pipelineIndex,
                                             PipelineContractSummary& outSummary,
                                             ShaderPackageDiagnostic* outDiag) noexcept {
    outSummary = PipelineContractSummary{};
    if (!manifest.IsLoaded()) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Schema, ErrorCode::InvalidState, "manifest not loaded"));
    }
    const PipelineRecordV2* pipe = manifest.Pipeline(pipelineIndex);
    if (pipe == nullptr) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument,
                "pipelineIndex out of range", static_cast<uint32_t>(pipelineIndex)));
    }
    const ProgramRecordV2* prog = manifest.Program(pipe->programIndex);
    if (prog == nullptr) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Program, ErrorCode::NotFound,
                "pipeline program missing", static_cast<uint32_t>(pipelineIndex)));
    }
    const StageRecordV2* vs = manifest.Stage(prog->vsIndex);
    const StageRecordV2* fs = manifest.Stage(prog->fsIndex);
    if (vs == nullptr || fs == nullptr) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Stage, ErrorCode::NotFound,
                "pipeline stages missing", static_cast<uint32_t>(pipelineIndex)));
    }

    // Verify stage access & group budgets.
    uint32_t group2Textures = 0u;
    uint32_t group2ConstantBytes = 0u;
    bool usesStorageRead = false;
    for (size_t i = 0; i < prog->materialLayout.Size(); ++i) {
        const ProgramResourceEntry& r = prog->materialLayout[i];
        if (IsWritableResourceKind(r.kind)) {
            return Result<void>::Failure(MakeContractError(
                    outDiag, ShaderPackageErrorCode::Stage, ErrorCode::InvalidArgument,
                    "graphics pipeline cannot bind writable storage resources", static_cast<uint32_t>(pipelineIndex)));
        }
        if (IsStorageResourceKind(r.kind)) {
            if (manifest.Profile().isEssl) {
                return Result<void>::Failure(MakeContractError(
                        outDiag, ShaderPackageErrorCode::Target, ErrorCode::UnsupportedPlatform,
                        "ESSL graphics pipeline cannot bind storage resources", static_cast<uint32_t>(pipelineIndex)));
            }
            usesStorageRead = true;
        }
        if (r.group == 2u) {
            if (r.kind == ReflectionResourceKind::Texture) {
                ++group2Textures;
            } else if (r.kind == ReflectionResourceKind::Buffer) {
                size_t nextBytes = 0u;
                if (!CheckAddSize(group2ConstantBytes, r.byteSize, nextBytes) ||
                    nextBytes > kMaterialMaxFixedConstantBytes) {
                    return Result<void>::Failure(MakeContractError(
                            outDiag, ShaderPackageErrorCode::Program, ErrorCode::OutOfCapacity,
                            "group 2 fixed material constants exceed 256B budget", static_cast<uint32_t>(pipelineIndex)));
                }
                group2ConstantBytes = static_cast<uint32_t>(nextBytes);
            }
        }
    }
    if (group2Textures > kMaterialMaxFixedTextures) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Program, ErrorCode::OutOfCapacity,
                "group 2 fixed material textures exceed 4-texture budget", static_cast<uint32_t>(pipelineIndex)));
    }

    // Verify viewport UBO at group 1 binding 0 if present in VS.
    const ProgramResourceEntry* viewportUbo = FindProgramResource(prog->materialLayout, 1u, 0u);
    if (viewportUbo != nullptr && viewportUbo->kind == ReflectionResourceKind::Buffer &&
        viewportUbo->byteSize != kViewportUboByteSize) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Program, ErrorCode::IncompatibleContent,
                "group 1 binding 0 viewport UBO must be 32 bytes", static_cast<uint32_t>(pipelineIndex)));
    }

    bool hasIntAttrs = false;
    for (size_t i = 0; i < pipe->vertexAttributes.Size(); ++i) {
        if (PackageVertexFormatScalar(pipe->vertexAttributes[i].format) == ReflectionScalar::U32) {
            hasIntAttrs = true;
        }
    }

    outSummary.purpose = ClassifyPipelinePurpose(manifest, pipelineIndex);
    outSummary.orientation = vs->outputOrientation;
    outSummary.vertexBufferCount = static_cast<uint32_t>(pipe->vertexBuffers.Size());
    outSummary.vertexAttributeCount = static_cast<uint32_t>(pipe->vertexAttributes.Size());
    if (manifest.Profile().isEssl) {
        outSummary.vsTextureUnitCount = static_cast<uint32_t>(vs->reflection.pairs.Size());
        outSummary.fsTextureUnitCount = static_cast<uint32_t>(fs->reflection.pairs.Size());
        outSummary.combinedTextureUnitCount = static_cast<uint32_t>(prog->mapping.pairs.Size());
    } else {
        uint32_t vsTex = 0u, fsTex = 0u;
        for (size_t i = 0; i < prog->materialLayout.Size(); ++i) {
            if (IsTextureResourceKind(prog->materialLayout[i].kind)) {
                if ((prog->materialLayout[i].stageVisibility & 1u) != 0u) ++vsTex;
                if ((prog->materialLayout[i].stageVisibility & 2u) != 0u) ++fsTex;
            }
        }
        outSummary.vsTextureUnitCount = vsTex;
        outSummary.fsTextureUnitCount = fsTex;
        outSummary.combinedTextureUnitCount = vsTex + fsTex;
    }
    outSummary.materialFixedTextureCount = group2Textures;
    outSummary.materialConstantBytes = group2ConstantBytes;
    outSummary.usesParamPage = HasGroup3ParamPage(*prog);
    outSummary.usesCurveTexture = HasGroup1CurveTexture(*prog);
    outSummary.usesStencil = pipe->depthStencil.stencilEnabled;
    outSummary.usesStorageRead = usesStorageRead;
    outSummary.hasIntegerAttributes = hasIntAttrs;
    outSummary.valid = true;
    return Result<void>::Success();
}

Result<void> ValidateAnalyticParticlePipeline(const ShaderPackageManifest& manifest,
                                              size_t pipelineIndex,
                                              bool requireCurveTexture,
                                              ShaderPackageDiagnostic* outDiag) noexcept {
    PipelineContractSummary summary{};
    Result<void> base = InspectGraphicsPipelineContract(manifest, pipelineIndex, summary, outDiag);
    if (base.IsErr()) {
        return base;
    }
    const PipelineRecordV2& pipe = *manifest.Pipeline(pipelineIndex);
    const ProgramRecordV2& prog = *manifest.Program(pipe.programIndex);
    if (!MatchesMeshSlot0(pipe)) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Pipeline, ErrorCode::IncompatibleContent,
                "analytic particle slot 0 must be 20B per-vertex geometry stream", static_cast<uint32_t>(pipelineIndex)));
    }
    const rhi::VertexBufferLayout* vb1 = FindVertexBuffer(pipe, 1u);
    if (vb1 == nullptr || vb1->stride != kAnalyticBirthStrideBytes || !vb1->perInstance) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Pipeline, ErrorCode::IncompatibleContent,
                "analytic particle slot 1 must be 64B per-instance birth stream", static_cast<uint32_t>(pipelineIndex)));
    }
    if (!HasAnalyticBirthSlot1(pipe)) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Pipeline, ErrorCode::IncompatibleContent,
                "analytic particle slot 1 attributes (locations 3..9, 32-bit Uint32 at 6/7/8/9) invalid",
                static_cast<uint32_t>(pipelineIndex)));
    }
    // Check 32B viewport UBO (1,0) and 128B analytic emitter UBO (1,1) visible to VS.
    const ProgramResourceEntry* vpUbo = FindProgramResource(prog.materialLayout, 1u, 0u);
    const ProgramResourceEntry* emUbo = FindProgramResource(prog.materialLayout, 1u, 1u);
    if (vpUbo == nullptr || vpUbo->kind != ReflectionResourceKind::Buffer || vpUbo->byteSize != kViewportUboByteSize ||
        (vpUbo->stageVisibility & 1u) == 0u) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Program, ErrorCode::IncompatibleContent,
                "analytic particle requires 32B VS viewport UBO at (1,0)", static_cast<uint32_t>(pipelineIndex)));
    }
    if (emUbo == nullptr || emUbo->kind != ReflectionResourceKind::Buffer ||
        emUbo->byteSize != kAnalyticEmitterUboByteSize || (emUbo->stageVisibility & 1u) == 0u) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Program, ErrorCode::IncompatibleContent,
                "analytic particle requires 128B VS emitter UBO at (1,1)", static_cast<uint32_t>(pipelineIndex)));
    }
    if (requireCurveTexture && !summary.usesCurveTexture) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Program, ErrorCode::NotFound,
                "analytic particle requires VS curve texture and sampler at (1,2)/(1,3)",
                static_cast<uint32_t>(pipelineIndex)));
    }
    return Result<void>::Success();
}

Result<void> ValidateQuadExtendedPipeline(const ShaderPackageManifest& manifest,
                                          size_t pipelineIndex,
                                          bool requireParamPage,
                                          ShaderPackageDiagnostic* outDiag) noexcept {
    PipelineContractSummary summary{};
    Result<void> base = InspectGraphicsPipelineContract(manifest, pipelineIndex, summary, outDiag);
    if (base.IsErr()) {
        return base;
    }
    const ShaderPipelinePurpose expected =
            requireParamPage ? ShaderPipelinePurpose::QuadExtendedPaged : ShaderPipelinePurpose::QuadExtendedInline;
    if (requireParamPage && summary.purpose != ShaderPipelinePurpose::QuadExtendedPaged) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Pipeline, ErrorCode::IncompatibleContent,
                "extended paged quad requires 48B slot 0 + 4B Uint32 slot 1 + group 3 param page",
                static_cast<uint32_t>(pipelineIndex)));
    }
    if (!requireParamPage && summary.purpose != expected && summary.purpose != ShaderPipelinePurpose::QuadExtendedPaged) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Pipeline, ErrorCode::IncompatibleContent,
                "extended quad requires 48B slot 0 + 4B Uint32 slot 1 at location 5",
                static_cast<uint32_t>(pipelineIndex)));
    }
    return Result<void>::Success();
}

Result<void> ValidateUnifiedGraphicsPipeline(const ShaderPackageManifest& manifest,
                                             size_t pipelineIndex,
                                             ShaderPipelinePurpose expectedPurpose,
                                             ShaderPackageDiagnostic* outDiag) noexcept {
    PipelineContractSummary summary{};
    Result<void> res = InspectGraphicsPipelineContract(manifest, pipelineIndex, summary, outDiag);
    if (res.IsErr()) {
        return res;
    }
    if (expectedPurpose == ShaderPipelinePurpose::AnalyticParticle) {
        return ValidateAnalyticParticlePipeline(manifest, pipelineIndex, false, outDiag);
    }
    if (expectedPurpose == ShaderPipelinePurpose::QuadExtendedInline) {
        return ValidateQuadExtendedPipeline(manifest, pipelineIndex, false, outDiag);
    }
    if (expectedPurpose == ShaderPipelinePurpose::QuadExtendedPaged) {
        return ValidateQuadExtendedPipeline(manifest, pipelineIndex, true, outDiag);
    }
    if (expectedPurpose != ShaderPipelinePurpose::Unknown && summary.purpose != expectedPurpose) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Pipeline, ErrorCode::IncompatibleContent,
                "graphics pipeline purpose disagrees with expected contract", static_cast<uint32_t>(pipelineIndex)));
    }
    return Result<void>::Success();
}

Result<void> ValidateUnifiedComputePipeline(const ShaderPackageManifest& manifest,
                                            size_t computePipelineIndex,
                                            ShaderPackageDiagnostic* outDiag) noexcept {
#if !defined(__EMSCRIPTEN__) || defined(NOVA_SHADER_ENABLE_COMPUTE_PARSER)
    if (!manifest.IsLoaded()) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Schema, ErrorCode::InvalidState, "manifest not loaded"));
    }
    if (manifest.Profile().isEssl) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Target, ErrorCode::UnsupportedPlatform,
                "ESSL targets forbid compute pipelines", static_cast<uint32_t>(computePipelineIndex)));
    }
    const ComputePipelineRecord* cp = manifest.ComputePipeline(computePipelineIndex);
    if (cp == nullptr) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument,
                "computePipelineIndex out of range", static_cast<uint32_t>(computePipelineIndex)));
    }
    const StageRecordV2* cs = manifest.Stage(cp->csIndex);
    if (cs == nullptr || cs->stage != rhi::ShaderStage::Compute || cs->outputOrientation != ShaderSurfaceKind::Direct) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Stage, ErrorCode::IncompatibleContent,
                "computePipeline does not reference a valid Direct compute stage",
                static_cast<uint32_t>(computePipelineIndex)));
    }
    if (cp->workgroupSize[0] == 0u || cp->workgroupSize[1] == 0u || cp->workgroupSize[2] == 0u) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument,
                "compute workgroupSize axes must be positive", static_cast<uint32_t>(computePipelineIndex)));
    }
    size_t xy = 0u, xyz = 0u;
    if (!CheckByteSize(cp->workgroupSize[0], cp->workgroupSize[1], xy) ||
        !CheckByteSize(xy, cp->workgroupSize[2], xyz) || xyz > kMaxComputeWorkgroupThreads) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Pipeline, ErrorCode::OutOfCapacity,
                "compute workgroupSize thread count exceeds 1024", static_cast<uint32_t>(computePipelineIndex)));
    }
    return Result<void>::Success();
#else
    (void)manifest;
    return Result<void>::Failure(MakeContractError(
            outDiag, ShaderPackageErrorCode::Target, ErrorCode::UnsupportedPlatform,
            "compute pipelines disabled on WebGL2", static_cast<uint32_t>(computePipelineIndex)));
#endif
}

Result<void> ValidateComputeGraphicsPairing(const ShaderPackageManifest& manifest,
                                            size_t computePipelineIndex,
                                            size_t graphicsPipelineIndex,
                                            ShaderPackageDiagnostic* outDiag) noexcept {
#if !defined(__EMSCRIPTEN__) || defined(NOVA_SHADER_ENABLE_COMPUTE_PARSER)
    Result<void> cv = ValidateUnifiedComputePipeline(manifest, computePipelineIndex, outDiag);
    if (cv.IsErr()) {
        return cv;
    }
    PipelineContractSummary gSummary{};
    Result<void> gv = InspectGraphicsPipelineContract(manifest, graphicsPipelineIndex, gSummary, outDiag);
    if (gv.IsErr()) {
        return gv;
    }
    const ComputePipelineRecord& cp = *manifest.ComputePipeline(computePipelineIndex);
    const PipelineRecordV2& gp = *manifest.Pipeline(graphicsPipelineIndex);
    const ProgramRecordV2& prog = *manifest.Program(gp.programIndex);
    const StageRecordV2& vs = *manifest.Stage(prog.vsIndex);

    for (size_t vi = 0; vi < vs.reflection.resources.Size(); ++vi) {
        const StageReflectionResource& vr = vs.reflection.resources[vi];
        if (vr.kind != ReflectionResourceKind::StorageBufferRead) {
            continue;
        }
        const ProgramResourceEntry* sameSlotWriter = nullptr;
        bool matchedAnyWriter = false;
        for (size_t i = 0; i < cp.layout.Size(); ++i) {
            const ProgramResourceEntry& cr = cp.layout[i];
            if (cr.kind != ReflectionResourceKind::StorageBufferReadWrite) {
                continue;
            }
            if (cr.group == vr.group && cr.binding == vr.binding) {
                sameSlotWriter = &cr;
                break;
            }
            if (cr.byteSize == vr.byteSize && MembersMatchExact(vr.members, cr.members)) {
                matchedAnyWriter = true;
            }
        }
        if (sameSlotWriter != nullptr) {
            if (sameSlotWriter->byteSize != vr.byteSize || !MembersMatchExact(vr.members, sameSlotWriter->members)) {
                return Result<void>::Failure(MakeContractError(
                        outDiag, ShaderPackageErrorCode::Program, ErrorCode::IncompatibleContent,
                        "compute write storage layout mismatches graphics VS read storage layout",
                        static_cast<uint32_t>(computePipelineIndex)));
            }
        } else if (!matchedAnyWriter) {
            return Result<void>::Failure(MakeContractError(
                    outDiag, ShaderPackageErrorCode::Program, ErrorCode::NotFound,
                    "paired graphics VS storage_buffer_ro has no matching compute storage_buffer_rw layout",
                    static_cast<uint32_t>(computePipelineIndex)));
        }
    }
    return Result<void>::Success();
#else
    (void)manifest;
    (void)graphicsPipelineIndex;
    return Result<void>::Failure(MakeContractError(
            outDiag, ShaderPackageErrorCode::Target, ErrorCode::UnsupportedPlatform,
            "compute pipelines disabled on WebGL2", static_cast<uint32_t>(computePipelineIndex)));
#endif
}

Result<void> LoadUnifiedShaderContainerV3(AllocatorContext allocator,
                                          StringView canonicalJsonBytes,
                                          ShaderPackageManifest& outManifest,
                                          ShaderPackageDiagnostic* outDiag) noexcept {
    ShaderPackageManifest staged;
    Result<void> loaded = staged.LoadFromCanonicalJson(allocator, canonicalJsonBytes, outDiag);
    if (loaded.IsErr()) {
        return loaded;
    }
    if (staged.SchemaVersion() != kShaderPackageUnifiedSchemaVersion) {
        return Result<void>::Failure(MakeContractError(
                outDiag, ShaderPackageErrorCode::Schema, ErrorCode::VersionMismatch,
                "unified container reader requires schemaVersion=3 (legacy v1/v2 rejected)",
                staged.SchemaVersion()));
    }
    outManifest = static_cast<ShaderPackageManifest&&>(staged);
    return Result<void>::Success();
}

} // namespace nova::shader
