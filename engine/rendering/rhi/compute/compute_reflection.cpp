#include "compute/compute_reflection.hpp"

namespace nova::rhi::compute {

namespace {

[[nodiscard]] Result<void> FailReflection(ErrorCode code, const char* message, u32 kernelIdx, u32 purposeIdx,
                                          u32 group, u32 binding, ComputeReflectionDiagnostic* outDiag) noexcept {
    if (outDiag != nullptr) {
        outDiag->code = code;
        outDiag->kernelIndex = kernelIdx;
        outDiag->purposeIndex = purposeIdx;
        outDiag->group = group;
        outDiag->binding = binding;
        outDiag->message = message;
    }
    return Result<void>::Failure(Error{code, StringView("RHI.Compute.Reflection"), StringView(message),
                                       kernelIdx != kInvalidIndex32 ? kernelIdx : 0u});
}

[[nodiscard]] bool RangesOverlapU64(u64 aOff, u64 aSize, u64 bOff, u64 bSize) noexcept {
    u64 aEnd = 0;
    u64 bEnd = 0;
    if (!CheckedAddU64(aOff, aSize, aEnd) || !CheckedAddU64(bOff, bSize, bEnd)) {
        return true;
    }
    return aOff < bEnd && bOff < aEnd;
}

[[nodiscard]] bool SubresourcesOverlap(const SubresourceRange& a, const SubresourceRange& b) noexcept {
    const u64 aMipEnd = static_cast<u64>(a.baseMipLevel) + a.mipLevelCount;
    const u64 bMipEnd = static_cast<u64>(b.baseMipLevel) + b.mipLevelCount;
    if (a.baseMipLevel >= bMipEnd || b.baseMipLevel >= aMipEnd) {
        return false;
    }
    const u64 aLayerEnd = static_cast<u64>(a.baseArrayLayer) + a.layerCount;
    const u64 bLayerEnd = static_cast<u64>(b.baseArrayLayer) + b.layerCount;
    if (a.baseArrayLayer >= bLayerEnd || b.baseArrayLayer >= aLayerEnd) {
        return false;
    }
    return a.aspect == TextureAspect::All || b.aspect == TextureAspect::All || a.aspect == b.aspect;
}

[[nodiscard]] constexpr bool IsValidComputeAccessMode(ComputeAccessMode mode) noexcept {
    return static_cast<u8>(mode) <= static_cast<u8>(ComputeAccessMode::ReadWrite);
}

[[nodiscard]] constexpr bool IsValidShaderStageMask(ShaderStage stages) noexcept {
    constexpr u32 kAllStages = static_cast<u32>(ShaderStage::Vertex) | static_cast<u32>(ShaderStage::Fragment) |
                               static_cast<u32>(ShaderStage::Compute);
    return (static_cast<u32>(stages) & ~kAllStages) == 0u;
}

[[nodiscard]] constexpr bool IsValidComputeCapabilityBits(ComputeCapabilityBits bits) noexcept {
    constexpr u32 kAllCaps = static_cast<u32>(ComputeCapabilityBits::Compute) |
                             static_cast<u32>(ComputeCapabilityBits::StorageBuffer) |
                             static_cast<u32>(ComputeCapabilityBits::StorageTexture) |
                             static_cast<u32>(ComputeCapabilityBits::IndirectIndexed) |
                             static_cast<u32>(ComputeCapabilityBits::Subgroup);
    return (static_cast<u32>(bits) & ~kAllCaps) == 0u;
}

[[nodiscard]] constexpr bool IsValidComputeDrawMode(ComputeDrawMode mode) noexcept {
    return mode == ComputeDrawMode::DirectInstanced || mode == ComputeDrawMode::IndirectIndexed;
}

[[nodiscard]] inline bool IsComputeCapableCaps(const ComputeCapabilities& caps) noexcept {
    if (IsBaseNonComputeProfile(caps.profile) || caps.backend == BackendType::WebGL2 ||
        caps.backend == BackendType::Auto || !caps.supportsComputeQueue) {
        return false;
    }
    if (caps.backend != BackendType::Null) {
        if (caps.profile == GraphicsProfile::Invalid || GraphicsBackend(caps.profile) != caps.backend) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline bool IsValidNonEmptyReflectionString(StringView value) noexcept {
    return !value.IsEmpty() && !value.ContainsEmbeddedNul();
}

[[nodiscard]] const ComputeKernelReflection* FindKernel(Span<const ComputeKernelReflection> kernels,
                                                        StringView idOrKey) noexcept {
    if (idOrKey.IsEmpty()) {
        return nullptr;
    }
    for (size_t i = 0; i < kernels.Size(); ++i) {
        if (kernels[i].kernelId == idOrKey || (!kernels[i].variantKey.IsEmpty() && kernels[i].variantKey == idOrKey)) {
            return &kernels[i];
        }
    }
    return nullptr;
}

} // namespace

bool IsPayloadFormatValidForProfile(GraphicsProfile profile, BackendType backend,
                                    ComputePayloadFormat format) noexcept {
    if (IsBaseNonComputeProfile(profile) || backend == BackendType::WebGL2 || backend == BackendType::Auto ||
        format == ComputePayloadFormat::Unknown) {
        return false;
    }
    if (backend == BackendType::Null) {
        return format == ComputePayloadFormat::Spirv13 || format == ComputePayloadFormat::Dxil ||
               format == ComputePayloadFormat::MetalLib;
    }
    if (profile == GraphicsProfile::AndroidVulkan && backend == BackendType::Vulkan) {
        return format == ComputePayloadFormat::Spirv13;
    }
    if (profile == GraphicsProfile::WindowsD3D12 && backend == BackendType::D3D12) {
        return format == ComputePayloadFormat::Dxil;
    }
    if (profile == GraphicsProfile::IosMetal && backend == BackendType::Metal) {
        return format == ComputePayloadFormat::MetalLib;
    }
    return false;
}

Result<void> ValidateComputeKernelReflection(const ComputeKernelReflection& kernel, const ComputeCapabilities& caps,
                                             ComputeReflectionDiagnostic* outDiag) noexcept {
    if (!IsComputeCapableCaps(caps)) {
        return FailReflection(ErrorCode::UnsupportedPlatform,
                              "compute kernel reflection rejected on non-compute profile or device", 0u,
                              kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (!IsValidNonEmptyReflectionString(kernel.kernelId) || !IsValidNonEmptyReflectionString(kernel.entryPoint) ||
        kernel.variantKey.ContainsEmbeddedNul()) {
        return FailReflection(ErrorCode::InvalidArgument,
                              "compute kernel requires valid non-empty kernelId and entryPoint", 0u, kInvalidIndex32,
                              kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (kernel.stage != ShaderStage::Compute) {
        return FailReflection(ErrorCode::IncompatibleContent, "compute kernel stage must be ShaderStage::Compute", 0u,
                              kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (!IsValidComputeCapabilityBits(kernel.requiredCapabilities)) {
        return FailReflection(ErrorCode::UnsupportedPlatform,
                              "compute kernel declares unknown requiredCapabilities bits", 0u, kInvalidIndex32,
                              kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (!HasCapabilityBit(kernel.requiredCapabilities, ComputeCapabilityBits::Compute)) {
        return FailReflection(ErrorCode::InvalidArgument,
                              "compute kernel must declare ComputeCapabilityBits::Compute", 0u, kInvalidIndex32,
                              kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (HasCapabilityBit(kernel.requiredCapabilities, ComputeCapabilityBits::StorageBuffer) &&
        !caps.supportsStorageBuffer) {
        return FailReflection(ErrorCode::UnsupportedPlatform,
                              "compute kernel requires storage buffers unsupported by device", 0u, kInvalidIndex32,
                              kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (HasCapabilityBit(kernel.requiredCapabilities, ComputeCapabilityBits::StorageTexture) &&
        !caps.supportsStorageTexture) {
        return FailReflection(ErrorCode::UnsupportedPlatform,
                              "compute kernel requires storage textures unsupported by device", 0u, kInvalidIndex32,
                              kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (HasCapabilityBit(kernel.requiredCapabilities, ComputeCapabilityBits::IndirectIndexed) &&
        !caps.supportsDrawIndexedIndirect) {
        return FailReflection(ErrorCode::UnsupportedPlatform,
                              "compute kernel requires single indirect draw unsupported by device", 0u, kInvalidIndex32,
                              kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (HasCapabilityBit(kernel.requiredCapabilities, ComputeCapabilityBits::Subgroup) && !caps.supportsSubgroup) {
        return FailReflection(ErrorCode::UnsupportedPlatform,
                              "compute kernel requires subgroup support unsupported by device", 0u, kInvalidIndex32,
                              kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (kernel.workgroupSizeX == 0u || kernel.workgroupSizeY == 0u || kernel.workgroupSizeZ == 0u) {
        return FailReflection(ErrorCode::InvalidArgument, "compute kernel workgroup size dimensions must be non-zero",
                              0u, kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    u64 xy = 0;
    u64 totalInvocations = 0;
    if (!CheckedMulU64(kernel.workgroupSizeX, kernel.workgroupSizeY, xy) ||
        !CheckedMulU64(xy, kernel.workgroupSizeZ, totalInvocations)) {
        return FailReflection(ErrorCode::SizeOverflow, "compute workgroup invocation product overflow", 0u,
                              kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (kernel.workgroupSizeX > caps.maxWorkgroupSizeX || kernel.workgroupSizeY > caps.maxWorkgroupSizeY ||
        kernel.workgroupSizeZ > caps.maxWorkgroupSizeZ || totalInvocations > caps.maxWorkgroupInvocations) {
        return FailReflection(ErrorCode::OutOfCapacity, "compute kernel workgroup size exceeds device limits", 0u,
                              kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (kernel.sharedMemoryBytes > caps.maxSharedMemoryBytes) {
        return FailReflection(ErrorCode::OutOfCapacity, "compute kernel sharedMemoryBytes exceeds device limit", 0u,
                              kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (!IsPayloadFormatValidForProfile(caps.profile, caps.backend, kernel.payloadFormat) ||
        kernel.payloadByteSize == 0u) {
        return FailReflection(ErrorCode::IncompatibleContent,
                              "compute kernel payload format or size invalid for target profile", 0u, kInvalidIndex32,
                              kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (kernel.layoutDigest.IsZero() || kernel.reflectionDigest.IsZero() || kernel.payloadDigest.IsZero()) {
        return FailReflection(ErrorCode::InvalidArgument,
                              "compute kernel digests (layout/reflection/payload) must be non-zero", 0u,
                              kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, outDiag);
    }

    u32 storageWriteBuffers = 0;
    u32 storageReadBuffers = 0;
    u32 storageTextures = 0;
    bool hasWritableOutput = false;

    for (size_t i = 0; i < kernel.bindings.Size(); ++i) {
        const ComputeBindingReflection& b = kernel.bindings[i];
        if (!IsValidComputeResourceKind(b.kind)) {
            return FailReflection(ErrorCode::IncompatibleContent, "compute binding has invalid resource kind", 0u,
                                  kInvalidIndex32, b.group, b.binding, outDiag);
        }
        if (!IsValidComputeAccessMode(b.access)) {
            return FailReflection(ErrorCode::IncompatibleContent, "compute binding has invalid access mode", 0u,
                                  kInvalidIndex32, b.group, b.binding, outDiag);
        }
        if (b.group >= kMaxComputeBindGroups || b.binding >= kMaxComputeBindingsPerGroup) {
            return FailReflection(ErrorCode::OutOfCapacity, "compute binding (group, binding) exceeds RHI limits", 0u,
                                  kInvalidIndex32, b.group, b.binding, outDiag);
        }
        if (i > 0u) {
            const ComputeBindingReflection& prev = kernel.bindings[i - 1u];
            if (b.group < prev.group || (b.group == prev.group && b.binding <= prev.binding)) {
                return FailReflection(ErrorCode::DuplicateKey,
                                      "compute bindings must be strictly ascending and unique by (group, binding)", 0u,
                                      kInvalidIndex32, b.group, b.binding, outDiag);
            }
        }
        for (size_t j = 0; j < i; ++j) {
            const ComputeBindingReflection& prev = kernel.bindings[j];
            if (ComputeResourceMetalKind(prev.kind) == ComputeResourceMetalKind(b.kind) &&
                prev.physicalSlot == b.physicalSlot) {
                return FailReflection(ErrorCode::DuplicateKey,
                                      "compute binding physicalSlot conflicts with an earlier binding", 0u,
                                      kInvalidIndex32, b.group, b.binding, outDiag);
            }
        }
        if (!IsValidShaderStageMask(b.stages) || !HasStage(b.stages, ShaderStage::Compute)) {
            return FailReflection(ErrorCode::InvalidArgument, "compute binding must include ShaderStage::Compute", 0u,
                                  kInvalidIndex32, b.group, b.binding, outDiag);
        }
        if (IsWritableStorageKind(b.kind)) {
            if (!AccessModeAllowsWrite(b.access)) {
                return FailReflection(ErrorCode::IncompatibleContent,
                                      "writable storage resource kind must declare writable access", 0u,
                                      kInvalidIndex32, b.group, b.binding, outDiag);
            }
            if (HasStage(b.stages, ShaderStage::Vertex) || HasStage(b.stages, ShaderStage::Fragment)) {
                return FailReflection(ErrorCode::InvalidArgument,
                                      "writable storage binding cannot declare vertex or fragment visibility", 0u,
                                      kInvalidIndex32, b.group, b.binding, outDiag);
            }
            hasWritableOutput = true;
        } else {
            if (b.access != ComputeAccessMode::ReadOnly) {
                return FailReflection(ErrorCode::IncompatibleContent,
                                      "read-only resource kind cannot declare writable access", 0u, kInvalidIndex32,
                                      b.group, b.binding, outDiag);
            }
        }

        if (IsBufferResourceKind(b.kind)) {
            if (b.alignment == 0u || (b.alignment & (b.alignment - 1u)) != 0u) {
                return FailReflection(ErrorCode::InvalidAlignment, "buffer binding alignment must be a power of two",
                                      0u, kInvalidIndex32, b.group, b.binding, outDiag);
            }
            if (b.minByteSize == 0u) {
                return FailReflection(ErrorCode::InvalidArgument, "buffer binding minByteSize must be non-zero", 0u,
                                      kInvalidIndex32, b.group, b.binding, outDiag);
            }
            if (b.elementStride != 0u && b.minByteSize < b.elementStride) {
                return FailReflection(ErrorCode::InvalidArgument,
                                      "buffer binding minByteSize cannot be smaller than elementStride", 0u,
                                      kInvalidIndex32, b.group, b.binding, outDiag);
            }
        }

        if (b.kind == ComputeResourceKind::ReadWriteStorageBuffer) {
            if (!HasCapabilityBit(kernel.requiredCapabilities, ComputeCapabilityBits::StorageBuffer)) {
                return FailReflection(ErrorCode::InvalidArgument,
                                      "RW storage buffer requires ComputeCapabilityBits::StorageBuffer", 0u,
                                      kInvalidIndex32, b.group, b.binding, outDiag);
            }
            if (caps.maxStorageBufferBindingSize != 0u && b.minByteSize > caps.maxStorageBufferBindingSize) {
                return FailReflection(ErrorCode::OutOfCapacity,
                                      "RW storage buffer minByteSize exceeds maxStorageBufferBindingSize", 0u,
                                      kInvalidIndex32, b.group, b.binding, outDiag);
            }
            ++storageWriteBuffers;
        } else if (b.kind == ComputeResourceKind::ReadOnlyStorageBuffer) {
            if (!HasCapabilityBit(kernel.requiredCapabilities, ComputeCapabilityBits::StorageBuffer)) {
                return FailReflection(ErrorCode::InvalidArgument,
                                      "RO storage buffer requires ComputeCapabilityBits::StorageBuffer", 0u,
                                      kInvalidIndex32, b.group, b.binding, outDiag);
            }
            if (caps.maxStorageBufferBindingSize != 0u && b.minByteSize > caps.maxStorageBufferBindingSize) {
                return FailReflection(ErrorCode::OutOfCapacity,
                                      "RO storage buffer minByteSize exceeds maxStorageBufferBindingSize", 0u,
                                      kInvalidIndex32, b.group, b.binding, outDiag);
            }
            ++storageReadBuffers;
        } else if (b.kind == ComputeResourceKind::ReadOnlyStorageTexture ||
                   b.kind == ComputeResourceKind::ReadWriteStorageTexture) {
            if (!HasCapabilityBit(kernel.requiredCapabilities, ComputeCapabilityBits::StorageTexture)) {
                return FailReflection(ErrorCode::InvalidArgument,
                                      "storage texture requires ComputeCapabilityBits::StorageTexture", 0u,
                                      kInvalidIndex32, b.group, b.binding, outDiag);
            }
            ++storageTextures;
        }
    }

    if (storageWriteBuffers > caps.maxComputeStorageWriteBuffers ||
        storageReadBuffers > caps.maxComputeStorageReadBuffers || storageTextures > caps.maxComputeStorageTextures) {
        return FailReflection(ErrorCode::OutOfCapacity, "compute kernel storage bindings exceed device limits", 0u,
                              kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (hasWritableOutput && kernel.outputLayoutDigest.IsZero()) {
        return FailReflection(ErrorCode::InvalidArgument,
                              "compute kernel with writable storage outputs must provide non-zero outputLayoutDigest",
                              0u, kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, outDiag);
    }

    return Result<void>::Success();
}

Result<void> ValidateComputePurposeReflection(const ComputePurposeReflection& purpose,
                                              Span<const ComputeKernelReflection> kernels,
                                              const ComputeCapabilities& caps,
                                              ComputeReflectionDiagnostic* outDiag) noexcept {
    if (!IsComputeCapableCaps(caps)) {
        return FailReflection(ErrorCode::UnsupportedPlatform,
                              "compute purpose reflection rejected on non-compute profile or device", kInvalidIndex32,
                              0u, kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (!IsValidNonEmptyReflectionString(purpose.purposeId) || purpose.materialPurposeId.ContainsEmbeddedNul()) {
        return FailReflection(ErrorCode::InvalidArgument, "compute purpose requires valid non-empty purposeId",
                              kInvalidIndex32, 0u, kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (!IsValidComputeDrawMode(purpose.drawMode)) {
        return FailReflection(ErrorCode::InvalidArgument, "compute purpose has invalid drawMode", kInvalidIndex32, 0u,
                              kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (purpose.stageSequence.IsEmpty()) {
        return FailReflection(ErrorCode::InvalidArgument, "compute purpose requires at least one compute stage",
                              kInvalidIndex32, 0u, kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (purpose.statePageLayoutDigest.IsZero() || purpose.outputPageLayoutDigest.IsZero()) {
        return FailReflection(ErrorCode::InvalidArgument,
                              "compute purpose state/output page layout digests must be non-zero", kInvalidIndex32, 0u,
                              kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (purpose.drawMode == ComputeDrawMode::IndirectIndexed && !caps.supportsDrawIndexedIndirect) {
        return FailReflection(ErrorCode::UnsupportedPlatform,
                              "compute purpose requests IndirectIndexed on device without single indirect draw",
                              kInvalidIndex32, 0u, kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (!purpose.vertexReadBindings.IsEmpty() && !caps.supportsStorageBuffer) {
        return FailReflection(ErrorCode::UnsupportedPlatform,
                              "compute purpose vertex storage reads require storage buffer support", kInvalidIndex32,
                              0u, kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (purpose.vertexReadBindings.Size() > caps.maxVertexStorageReadBuffers) {
        return FailReflection(ErrorCode::OutOfCapacity,
                              "compute purpose vertex storage read bindings exceed device limit", kInvalidIndex32, 0u,
                              kInvalidIndex32, kInvalidIndex32, outDiag);
    }

    bool anyStageMatchesOutputDigest = false;
    for (size_t s = 0; s < purpose.stageSequence.Size(); ++s) {
        if (!IsValidNonEmptyReflectionString(purpose.stageSequence[s])) {
            return FailReflection(ErrorCode::InvalidArgument,
                                  "compute purpose stageSequence entry must be valid and non-empty",
                                  static_cast<u32>(s), 0u, kInvalidIndex32, kInvalidIndex32, outDiag);
        }
        const ComputeKernelReflection* kernel = FindKernel(kernels, purpose.stageSequence[s]);
        if (kernel == nullptr) {
            return FailReflection(ErrorCode::MissingDependency,
                                  "compute purpose references unknown kernel in stageSequence", static_cast<u32>(s), 0u,
                                  kInvalidIndex32, kInvalidIndex32, outDiag);
        }
        if (purpose.workgroupVariant != 0u && kernel->workgroupSizeX != purpose.workgroupVariant) {
            return FailReflection(ErrorCode::IncompatibleContent,
                                  "compute kernel workgroupSizeX does not match purpose workgroupVariant",
                                  static_cast<u32>(s), 0u, kInvalidIndex32, kInvalidIndex32, outDiag);
        }
        if (kernel->outputLayoutDigest == purpose.outputPageLayoutDigest) {
            anyStageMatchesOutputDigest = true;
        }
    }
    if (!anyStageMatchesOutputDigest) {
        return FailReflection(ErrorCode::IncompatibleContent,
                              "no compute stage in purpose produces matching outputPageLayoutDigest", kInvalidIndex32,
                              0u, kInvalidIndex32, kInvalidIndex32, outDiag);
    }

    // Cross-check graphics vertex consumer storage reads against compute storage writers.
    for (size_t v = 0; v < purpose.vertexReadBindings.Size(); ++v) {
        const ComputeBindingReflection& vb = purpose.vertexReadBindings[v];
        if (vb.group >= kMaxComputeBindGroups || vb.binding >= kMaxComputeBindingsPerGroup) {
            return FailReflection(ErrorCode::OutOfCapacity, "vertex read binding (group, binding) out of range",
                                  kInvalidIndex32, 0u, vb.group, vb.binding, outDiag);
        }
        if (v > 0u) {
            const ComputeBindingReflection& prev = purpose.vertexReadBindings[v - 1u];
            if (vb.group < prev.group || (vb.group == prev.group && vb.binding <= prev.binding)) {
                return FailReflection(ErrorCode::DuplicateKey,
                                      "vertex read bindings must be strictly ascending by (group, binding)",
                                      kInvalidIndex32, 0u, vb.group, vb.binding, outDiag);
            }
        }
        for (size_t prevIdx = 0; prevIdx < v; ++prevIdx) {
            if (purpose.vertexReadBindings[prevIdx].physicalSlot == vb.physicalSlot) {
                return FailReflection(ErrorCode::DuplicateKey,
                                      "vertex read binding physicalSlot conflicts with an earlier binding",
                                      kInvalidIndex32, 0u, vb.group, vb.binding, outDiag);
            }
        }
        if (vb.kind != ComputeResourceKind::ReadOnlyStorageBuffer || vb.access != ComputeAccessMode::ReadOnly ||
            !IsValidShaderStageMask(vb.stages) || !HasStage(vb.stages, ShaderStage::Vertex)) {
            return FailReflection(ErrorCode::IncompatibleContent,
                                  "vertex consumer storage binding must be ReadOnlyStorageBuffer with Vertex visibility",
                                  kInvalidIndex32, 0u, vb.group, vb.binding, outDiag);
        }
        if (vb.alignment == 0u || (vb.alignment & (vb.alignment - 1u)) != 0u) {
            return FailReflection(ErrorCode::InvalidAlignment,
                                  "vertex read binding alignment must be a power of two", kInvalidIndex32, 0u,
                                  vb.group, vb.binding, outDiag);
        }
        if (vb.minByteSize == 0u || (vb.elementStride != 0u && vb.minByteSize < vb.elementStride)) {
            return FailReflection(ErrorCode::InvalidArgument,
                                  "vertex read binding minByteSize invalid or smaller than elementStride",
                                  kInvalidIndex32, 0u, vb.group, vb.binding, outDiag);
        }
        if (caps.maxStorageBufferBindingSize != 0u && vb.minByteSize > caps.maxStorageBufferBindingSize) {
            return FailReflection(ErrorCode::OutOfCapacity,
                                  "vertex read binding minByteSize exceeds maxStorageBufferBindingSize",
                                  kInvalidIndex32, 0u, vb.group, vb.binding, outDiag);
        }

        // Verify matching compute writer layout (stride, alignment, memberLayoutHash, minByteSize).
        bool matchedComputeWriter = false;
        for (size_t s = 0; s < purpose.stageSequence.Size() && !matchedComputeWriter; ++s) {
            const ComputeKernelReflection* kernel = FindKernel(kernels, purpose.stageSequence[s]);
            if (kernel == nullptr) {
                continue;
            }
            for (size_t k = 0; k < kernel->bindings.Size(); ++k) {
                const ComputeBindingReflection& kb = kernel->bindings[k];
                if (kb.kind != ComputeResourceKind::ReadWriteStorageBuffer) {
                    continue;
                }
                if (kb.elementStride == vb.elementStride && kb.alignment == vb.alignment &&
                    kb.memberLayoutHash == vb.memberLayoutHash && vb.minByteSize <= kb.minByteSize) {
                    matchedComputeWriter = true;
                    break;
                }
            }
        }
        if (!matchedComputeWriter) {
            return FailReflection(ErrorCode::IncompatibleContent,
                                  "vertex storage read layout (stride/alignment/hash/range) mismatches compute writer",
                                  kInvalidIndex32, 0u, vb.group, vb.binding, outDiag);
        }
    }

    return Result<void>::Success();
}

Result<void> ValidateComputeShaderSection(const ComputeShaderSectionDesc& section, const ComputeCapabilities& caps,
                                          ComputeReflectionDiagnostic* outDiag) noexcept {
    if (section.contractVersion != kComputeContractVersion ||
        section.contractTag != StringView(kComputeShaderSectionContractTag)) {
        return FailReflection(ErrorCode::VersionMismatch, "unknown compute shader section contract tag or version",
                              kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (!IsValidNonEmptyReflectionString(section.buildId) || section.buildId.Size() > 63u) {
        return FailReflection(ErrorCode::InvalidArgument, "compute shader section requires valid buildId (1..63 bytes)",
                              kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (section.targetProfile == GraphicsProfile::Invalid) {
        return FailReflection(ErrorCode::InvalidArgument,
                              "compute shader section forbids GraphicsProfile::Invalid", kInvalidIndex32,
                              kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (section.backend == BackendType::Auto) {
        return FailReflection(ErrorCode::InvalidArgument, "compute shader section forbids BackendType::Auto",
                              kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (section.backend != BackendType::Null && GraphicsBackend(section.targetProfile) != section.backend) {
        return FailReflection(ErrorCode::IncompatibleContent,
                              "compute shader section targetProfile contradicts backend", kInvalidIndex32,
                              kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (section.toolchainDigest.IsZero()) {
        return FailReflection(ErrorCode::InvalidArgument, "compute shader section requires non-zero toolchainDigest",
                              kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, outDiag);
    }

    // WebGL2 / Android GLES3 base profiles MUST carry explicit empty compute tables.
    if (IsBaseNonComputeProfile(section.targetProfile) || section.backend == BackendType::WebGL2) {
        if (!section.kernels.IsEmpty() || !section.purposes.IsEmpty()) {
            return FailReflection(ErrorCode::UnsupportedPlatform,
                                  "WebGL2/GLES3 container must have explicit empty compute kernel and purpose tables",
                                  0u, 0u, kInvalidIndex32, kInvalidIndex32, outDiag);
        }
        return Result<void>::Success();
    }

    // Explicit empty compute section is valid even on compute-capable platforms when no compute VFX is used.
    if (section.kernels.IsEmpty() && section.purposes.IsEmpty()) {
        return Result<void>::Success();
    }
    if (!IsComputeCapableCaps(caps)) {
        return FailReflection(ErrorCode::UnsupportedPlatform,
                              "non-empty compute shader section rejected on non-compute device", kInvalidIndex32,
                              kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, outDiag);
    }
    if (section.targetProfile != caps.profile && caps.backend != BackendType::Null) {
        return FailReflection(ErrorCode::IncompatibleContent,
                              "compute shader section targetProfile does not match device profile", kInvalidIndex32,
                              kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, outDiag);
    }

    for (size_t i = 0; i < section.kernels.Size(); ++i) {
        for (size_t j = 0; j < i; ++j) {
            if (section.kernels[i].kernelId == section.kernels[j].kernelId ||
                (!section.kernels[i].variantKey.IsEmpty() &&
                 section.kernels[i].variantKey == section.kernels[j].variantKey)) {
                return FailReflection(ErrorCode::DuplicateKey, "duplicate compute kernelId or variantKey in section",
                                      static_cast<u32>(i), kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, outDiag);
            }
        }
        const Result<void> kr = ValidateComputeKernelReflection(section.kernels[i], caps, outDiag);
        if (kr.IsErr()) {
            if (outDiag != nullptr) {
                outDiag->kernelIndex = static_cast<u32>(i);
            }
            return kr;
        }
    }

    for (size_t i = 0; i < section.purposes.Size(); ++i) {
        for (size_t j = 0; j < i; ++j) {
            if (section.purposes[i].purposeId == section.purposes[j].purposeId) {
                return FailReflection(ErrorCode::DuplicateKey, "duplicate compute purposeId in section",
                                      kInvalidIndex32, static_cast<u32>(i), kInvalidIndex32, kInvalidIndex32, outDiag);
            }
        }
        const Result<void> pr = ValidateComputePurposeReflection(section.purposes[i], section.kernels, caps, outDiag);
        if (pr.IsErr()) {
            if (outDiag != nullptr) {
                outDiag->purposeIndex = static_cast<u32>(i);
            }
            return pr;
        }
    }

    return Result<void>::Success();
}

Result<void> ValidateRuntimeBindingsAgainstKernel(const ComputeKernelReflection& kernel,
                                                  Span<const RuntimeComputeBinding> boundResources,
                                                  const ComputeCapabilities& caps,
                                                  ComputeReflectionDiagnostic* outDiag) noexcept {
    if (!IsComputeCapableCaps(caps)) {
        return FailReflection(ErrorCode::UnsupportedPlatform,
                              "runtime compute bindings rejected on non-compute device", 0u, kInvalidIndex32,
                              kInvalidIndex32, kInvalidIndex32, outDiag);
    }

    // Reject out-of-range and duplicate (group, binding) slots in runtime bindings.
    for (size_t i = 0; i < boundResources.Size(); ++i) {
        if (boundResources[i].group >= kMaxComputeBindGroups ||
            boundResources[i].binding >= kMaxComputeBindingsPerGroup) {
            return FailReflection(ErrorCode::OutOfCapacity, "runtime compute binding (group, binding) out of range",
                                  0u, kInvalidIndex32, boundResources[i].group, boundResources[i].binding, outDiag);
        }
        for (size_t j = 0; j < i; ++j) {
            if (boundResources[i].group == boundResources[j].group &&
                boundResources[i].binding == boundResources[j].binding) {
                return FailReflection(ErrorCode::DuplicateKey, "duplicate runtime compute binding slot", 0u,
                                      kInvalidIndex32, boundResources[i].group, boundResources[i].binding, outDiag);
            }
        }
    }

    // Check every reflected binding is present and matches kind, permission, stride, alignment, and range.
    for (size_t i = 0; i < kernel.bindings.Size(); ++i) {
        const ComputeBindingReflection& req = kernel.bindings[i];
        if (!IsValidComputeResourceKind(req.kind) || !IsValidComputeAccessMode(req.access)) {
            return FailReflection(ErrorCode::IncompatibleContent,
                                  "kernel reflection binding has invalid resource kind or access mode", 0u,
                                  kInvalidIndex32, req.group, req.binding, outDiag);
        }
        if (req.kind == ComputeResourceKind::Sampler) {
            return FailReflection(ErrorCode::UnsupportedPlatform,
                                  "sampler binding cannot be satisfied via RuntimeComputeBinding", 0u, kInvalidIndex32,
                                  req.group, req.binding, outDiag);
        }
        const RuntimeComputeBinding* found = nullptr;
        for (size_t j = 0; j < boundResources.Size(); ++j) {
            if (boundResources[j].group == req.group && boundResources[j].binding == req.binding) {
                found = &boundResources[j];
                break;
            }
        }
        if (found == nullptr) {
            return FailReflection(ErrorCode::NotFound, "missing required compute binding for kernel reflection", 0u,
                                  kInvalidIndex32, req.group, req.binding, outDiag);
        }

        const bool expectsTexture = IsTextureResourceKind(req.kind);
        if (found->isTexture != expectsTexture) {
            return FailReflection(ErrorCode::IncompatibleContent,
                                  "runtime binding resource kind (buffer vs texture) mismatches reflection", 0u,
                                  kInvalidIndex32, req.group, req.binding, outDiag);
        }

        if (!found->isTexture) {
            if (!IsValidComputeAccessMode(found->bufferAccess.access)) {
                return FailReflection(ErrorCode::IncompatibleContent,
                                      "bound buffer declares invalid ComputeAccessMode", 0u, kInvalidIndex32,
                                      req.group, req.binding, outDiag);
            }
            if (!IsValidShaderStageMask(found->bufferAccess.stages) ||
                !HasStage(found->bufferAccess.stages, ShaderStage::Compute)) {
                return FailReflection(ErrorCode::InvalidArgument,
                                      "bound compute buffer must declare ShaderStage::Compute visibility", 0u,
                                      kInvalidIndex32, req.group, req.binding, outDiag);
            }
            if (req.kind == ComputeResourceKind::ReadOnlyStorageBuffer ||
                req.kind == ComputeResourceKind::ReadWriteStorageBuffer) {
                if (!caps.supportsStorageBuffer) {
                    return FailReflection(ErrorCode::UnsupportedPlatform,
                                          "device does not support compute storage buffers", 0u, kInvalidIndex32,
                                          req.group, req.binding, outDiag);
                }
                const Result<void> accRes =
                        ValidateStorageBufferAccess(found->bufferAccess, found->bufferDesc, caps);
                if (accRes.IsErr()) {
                    return FailReflection(accRes.Code(), accRes.GetError().message.Data(), 0u, kInvalidIndex32,
                                          req.group, req.binding, outDiag);
                }
            } else {
                // UniformBuffer validation: handle, epoch, usage, bounds.
                if (!found->bufferAccess.buffer.IsValid()) {
                    return FailReflection(ErrorCode::InvalidHandle, "bound uniform buffer handle is invalid", 0u,
                                          kInvalidIndex32, req.group, req.binding, outDiag);
                }
                if (caps.deviceEpoch != 0u && found->bufferAccess.buffer.DeviceEpoch() != caps.deviceEpoch) {
                    return FailReflection(ErrorCode::CrossContext,
                                          "bound uniform buffer belongs to a different device epoch", 0u,
                                          kInvalidIndex32, req.group, req.binding, outDiag);
                }
                if (!HasUsage(found->bufferDesc.usage, BufferUsage::Uniform)) {
                    return FailReflection(ErrorCode::InvalidState, "bound uniform buffer lacks BufferUsage::Uniform",
                                          0u, kInvalidIndex32, req.group, req.binding, outDiag);
                }
                if (found->bufferAccess.byteSize == 0u) {
                    return FailReflection(ErrorCode::InvalidArgument,
                                          "bound uniform buffer access byteSize must be non-zero", 0u, kInvalidIndex32,
                                          req.group, req.binding, outDiag);
                }
                if (!CheckByteRangeU64(found->bufferDesc.size, found->bufferAccess.byteOffset,
                                       found->bufferAccess.byteSize)) {
                    return FailReflection(ErrorCode::OutOfCapacity,
                                          "bound uniform buffer access range exceeds buffer size", 0u, kInvalidIndex32,
                                          req.group, req.binding, outDiag);
                }
            }
            // Write and read permission verification:
            if (IsWritableStorageKind(req.kind)) {
                if (!AccessModeAllowsWrite(found->bufferAccess.access)) {
                    return FailReflection(ErrorCode::IncompatibleContent,
                                          "kernel requires writable storage buffer, but read-only access was bound", 0u,
                                          kInvalidIndex32, req.group, req.binding, outDiag);
                }
                if (AccessModeAllowsRead(req.access) && !AccessModeAllowsRead(found->bufferAccess.access)) {
                    return FailReflection(ErrorCode::IncompatibleContent,
                                          "kernel requires read-write storage buffer, but write-only access was bound",
                                          0u, kInvalidIndex32, req.group, req.binding, outDiag);
                }
            } else {
                if (found->bufferAccess.access != ComputeAccessMode::ReadOnly) {
                    return FailReflection(ErrorCode::IncompatibleContent,
                                          "kernel requires read-only buffer, but writable access was bound", 0u,
                                          kInvalidIndex32, req.group, req.binding, outDiag);
                }
            }
            // Stride verification:
            if (req.elementStride != 0u && found->bufferAccess.elementStride != req.elementStride) {
                return FailReflection(ErrorCode::IncompatibleContent,
                                      "bound storage buffer elementStride mismatches kernel reflection", 0u,
                                      kInvalidIndex32, req.group, req.binding, outDiag);
            }
            // Alignment & minimum byte size verification:
            if (req.alignment == 0u || (req.alignment & (req.alignment - 1u)) != 0u) {
                return FailReflection(ErrorCode::InvalidAlignment,
                                      "reflection buffer alignment must be a power of two", 0u, kInvalidIndex32,
                                      req.group, req.binding, outDiag);
            }
            const bool isStorage = (req.kind == ComputeResourceKind::ReadOnlyStorageBuffer ||
                                    req.kind == ComputeResourceKind::ReadWriteStorageBuffer);
            u32 minAlign = req.alignment;
            if (isStorage && caps.minStorageBufferOffsetAlignment > minAlign) {
                minAlign = caps.minStorageBufferOffsetAlignment;
            }
            if (found->bufferAccess.requiredAlignment > minAlign) {
                if ((found->bufferAccess.requiredAlignment & (found->bufferAccess.requiredAlignment - 1u)) != 0u) {
                    return FailReflection(ErrorCode::InvalidAlignment,
                                          "bound buffer requiredAlignment must be a power of two", 0u, kInvalidIndex32,
                                          req.group, req.binding, outDiag);
                }
                minAlign = found->bufferAccess.requiredAlignment;
            }
            if ((found->bufferAccess.byteOffset % minAlign) != 0u) {
                return FailReflection(ErrorCode::InvalidAlignment,
                                      "bound storage buffer offset violates reflection alignment", 0u, kInvalidIndex32,
                                      req.group, req.binding, outDiag);
            }
            if (found->bufferAccess.byteSize < req.minByteSize) {
                return FailReflection(ErrorCode::OutOfCapacity,
                                      "bound storage buffer byteSize is smaller than reflection minByteSize", 0u,
                                      kInvalidIndex32, req.group, req.binding, outDiag);
            }
        } else {
            if (!IsValidComputeAccessMode(found->textureAccess.access)) {
                return FailReflection(ErrorCode::IncompatibleContent,
                                      "bound texture declares invalid ComputeAccessMode", 0u, kInvalidIndex32,
                                      req.group, req.binding, outDiag);
            }
            if (!IsValidShaderStageMask(found->textureAccess.stages) ||
                !HasStage(found->textureAccess.stages, ShaderStage::Compute)) {
                return FailReflection(ErrorCode::InvalidArgument,
                                      "bound compute texture must declare ShaderStage::Compute visibility", 0u,
                                      kInvalidIndex32, req.group, req.binding, outDiag);
            }
            if (req.kind == ComputeResourceKind::ReadOnlyStorageTexture ||
                req.kind == ComputeResourceKind::ReadWriteStorageTexture) {
                const Result<void> texRes = ValidateStorageTextureAccess(found->textureAccess, found->textureDesc,
                                                                         found->textureFormatCaps, caps);
                if (texRes.IsErr()) {
                    return FailReflection(texRes.Code(), texRes.GetError().message.Data(), 0u, kInvalidIndex32,
                                          req.group, req.binding, outDiag);
                }
            } else {
                // SampledTexture validation: handles, epoch, usage, format, subresource range.
                if (!found->textureAccess.texture.IsValid() || !found->textureAccess.view.IsValid()) {
                    return FailReflection(ErrorCode::InvalidHandle, "bound sampled texture or view handle is invalid",
                                          0u, kInvalidIndex32, req.group, req.binding, outDiag);
                }
                if (caps.deviceEpoch != 0u &&
                    (found->textureAccess.texture.DeviceEpoch() != caps.deviceEpoch ||
                     found->textureAccess.view.DeviceEpoch() != caps.deviceEpoch)) {
                    return FailReflection(ErrorCode::CrossContext,
                                          "bound sampled texture belongs to a different device epoch", 0u,
                                          kInvalidIndex32, req.group, req.binding, outDiag);
                }
                if (!HasUsage(found->textureDesc.usage, TextureUsage::Sampled)) {
                    return FailReflection(ErrorCode::InvalidState,
                                          "bound sampled texture lacks TextureUsage::Sampled", 0u, kInvalidIndex32,
                                          req.group, req.binding, outDiag);
                }
                if (found->textureFormatCaps.status != CapabilityStatus::Supported ||
                    !found->textureFormatCaps.sampled) {
                    return FailReflection(ErrorCode::UnsupportedPlatform,
                                          "bound sampled texture format does not support sampling", 0u, kInvalidIndex32,
                                          req.group, req.binding, outDiag);
                }
                if (found->textureAccess.format != Format::Undefined &&
                    found->textureAccess.format != found->textureDesc.format) {
                    return FailReflection(ErrorCode::IncompatibleContent,
                                          "bound sampled texture access format mismatches texture format", 0u,
                                          kInvalidIndex32, req.group, req.binding, outDiag);
                }
                const SubresourceRange& r = found->textureAccess.range;
                if (r.mipLevelCount == 0u || r.layerCount == 0u || r.baseMipLevel >= found->textureDesc.mipLevels ||
                    r.mipLevelCount > found->textureDesc.mipLevels - r.baseMipLevel ||
                    r.baseArrayLayer >= found->textureDesc.arrayLayers ||
                    r.layerCount > found->textureDesc.arrayLayers - r.baseArrayLayer) {
                    return FailReflection(ErrorCode::OutOfCapacity,
                                          "bound sampled texture subresource range exceeds texture dimensions", 0u,
                                          kInvalidIndex32, req.group, req.binding, outDiag);
                }
            }
            if (IsWritableStorageKind(req.kind)) {
                if (!AccessModeAllowsWrite(found->textureAccess.access)) {
                    return FailReflection(ErrorCode::IncompatibleContent,
                                          "kernel requires writable storage texture, but read-only access was bound",
                                          0u, kInvalidIndex32, req.group, req.binding, outDiag);
                }
                if (AccessModeAllowsRead(req.access) && !AccessModeAllowsRead(found->textureAccess.access)) {
                    return FailReflection(ErrorCode::IncompatibleContent,
                                          "kernel requires read-write storage texture, but write-only access was bound",
                                          0u, kInvalidIndex32, req.group, req.binding, outDiag);
                }
            } else {
                if (found->textureAccess.access != ComputeAccessMode::ReadOnly) {
                    return FailReflection(ErrorCode::IncompatibleContent,
                                          "kernel requires read-only texture, but writable access was bound", 0u,
                                          kInvalidIndex32, req.group, req.binding, outDiag);
                }
            }
        }
    }

    // Intra-dispatch read/write aliasing check on overlapping buffer byte ranges / texture subresources.
    for (size_t i = 0; i < boundResources.Size(); ++i) {
        const RuntimeComputeBinding& a = boundResources[i];
        for (size_t j = i + 1u; j < boundResources.Size(); ++j) {
            const RuntimeComputeBinding& b = boundResources[j];
            if (a.isTexture != b.isTexture) {
                continue;
            }
            if (!a.isTexture) {
                if (a.bufferAccess.buffer.IsValid() && a.bufferAccess.buffer == b.bufferAccess.buffer &&
                    (AccessModeAllowsWrite(a.bufferAccess.access) || AccessModeAllowsWrite(b.bufferAccess.access)) &&
                    RangesOverlapU64(a.bufferAccess.byteOffset, a.bufferAccess.byteSize, b.bufferAccess.byteOffset,
                                     b.bufferAccess.byteSize)) {
                    return FailReflection(ErrorCode::InvalidState,
                                          "overlapping read/write storage buffer alias within same compute dispatch",
                                          0u, kInvalidIndex32, b.group, b.binding, outDiag);
                }
            } else {
                if (a.textureAccess.texture.IsValid() && a.textureAccess.texture == b.textureAccess.texture &&
                    (AccessModeAllowsWrite(a.textureAccess.access) || AccessModeAllowsWrite(b.textureAccess.access)) &&
                    SubresourcesOverlap(a.textureAccess.range, b.textureAccess.range)) {
                    return FailReflection(ErrorCode::InvalidState,
                                          "overlapping read/write storage texture alias within same compute dispatch",
                                          0u, kInvalidIndex32, b.group, b.binding, outDiag);
                }
            }
        }
    }

    return Result<void>::Success();
}

} // namespace nova::rhi::compute
