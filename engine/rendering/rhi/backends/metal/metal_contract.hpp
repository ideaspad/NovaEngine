#pragma once

#include "device/device.hpp"
#include "device/rhi_types.hpp"
#include "sequence/array.hpp"

namespace nova::rhi::metal {

// Array::TryEmplaceBack never grows the allocation. Reserve before exposing
// any logical slot, so a failed allocation leaves previous objects intact.
template <class T> [[nodiscard]] T* EnsureSlot(Array<T>& table, u32 index) noexcept {
    if (index >= 4096) {
        return nullptr;
    }
    if (index >= table.Capacity()) {
        usize capacity = 16;
        while (capacity <= index) {
            capacity *= 2;
        }
        if (!table.Reserve(capacity)) {
            return nullptr;
        }
    }
    while (table.Size() <= index) {
        if (!table.TryEmplaceBack()) {
            return nullptr;
        }
    }
    return table.TryGet(index);
}

// RFC-0014 s.6.1. Do not derive binding slots again from the bind group order.
[[nodiscard]] inline bool ValidMapping(ShaderStage stage, Span<const MetalBindingRemap> mapping,
                                       const Limits& limits) noexcept {
    if ((stage != ShaderStage::Vertex && stage != ShaderStage::Fragment) || (mapping.Size() && !mapping.Data()) ||
        mapping.Size() > 64) {
        return false;
    }
    u32 next[] = {0, stage == ShaderStage::Vertex ? 2u : 0u, 0, 0};
    const u32 end[] = {0, 31, limits.maxSampledTexturesPerShaderStage, 16};
    for (usize i = 0; i < mapping.Size(); ++i) {
        const MetalBindingRemap& slot = mapping.Data()[i];
        if (slot.group >= limits.maxBindGroups || slot.binding >= limits.maxBindingsPerBindGroup || slot.kind < 1 ||
            slot.kind > 3 || slot.element || slot.index >= end[slot.kind] || slot.index != next[slot.kind]++) {
            return false;
        }
        if (i) {
            const MetalBindingRemap& prev = mapping.Data()[i - 1];
            if (prev.group > slot.group || (prev.group == slot.group && prev.binding >= slot.binding)) {
                return false;
            }
        }
    }
    return true;
}

enum class Completion { Pending, Ready, Fault };

// A drawable may be skipped (zero timestamp) or arrive before the GPU callback.
// The owner must also retire the queue prefix including the present command.
[[nodiscard]] constexpr Completion FirstPresentation(bool retired, double shownAt) noexcept {
    if (!retired || shownAt < 0.0) {
        return Completion::Pending;
    }
    return shownAt > 0.0 ? Completion::Ready : Completion::Fault;
}

// Each callback writes only its own event. The owner polls events from the head.
// A presentation event repeats the last successful submission's sequence number.
[[nodiscard]] constexpr Completion CheckCompletion(u32 epoch, u64 prefix, u32 eventEpoch, u64 sequence, bool present,
                                                   int state) noexcept {
    if (epoch != eventEpoch || !epoch || !sequence ||
        (present ? sequence != prefix : (prefix == UINT64_MAX || sequence != prefix + 1))) {
        return Completion::Fault;
    }
    return state == 0 ? Completion::Pending : state == 1 ? Completion::Ready : Completion::Fault;
}

// Source is a 256-byte row-aligned blit. Preserve the upper-left origin.
[[nodiscard]] inline bool Unpack(Span<const u8> source, Span<u8> rgba, u32 width, u32 height, Format format) noexcept {
    const u64 packed = static_cast<u64>(width) * 4;
    const u64 pitch = (packed + 255) & ~u64(255);
    if (!width || !height || !source.Data() || !rgba.Data() ||
        (format != Format::RGBA8Unorm && format != Format::BGRA8Unorm) || height > source.Size() / pitch ||
        height > rgba.Size() / packed) {
        return false;
    }
    const u32 red = format == Format::BGRA8Unorm ? 2 : 0;
    for (u32 y = 0; y < height; ++y) {
        const u8* src = source.Data() + y * pitch;
        u8* dst = rgba.Data() + y * packed;
        for (u32 x = 0; x < width; ++x) {
            dst[0] = src[red];
            dst[1] = src[1];
            dst[2] = src[2 - red];
            dst[3] = src[3];
            src += 4;
            dst += 4;
        }
    }
    return true;
}

// ============================================================================
// N03-M02 / RFC-0018 s.1-s.3: 4-Layer Metal Capability Model, Explicit Format
// Usage Table, Pre-Creation Validation, and Device Generation/Rebuild Contract.
// ============================================================================

inline constexpr u32 kMetalFeatureSetTableRevision = 202509u;
inline constexpr u32 kMinimumIosMajor = 15u;
inline constexpr u32 kMinimumIosMinor = 0u;
inline constexpr u32 kMetalSupportedFormatCount = 10u;

inline constexpr u8 kSampleMask1x = 1u << 0;
inline constexpr u8 kSampleMask2x = 1u << 1;
inline constexpr u8 kSampleMask4x = 1u << 2;
inline constexpr u8 kSampleMask8x = 1u << 3;

// Distinguishes provenance of every hardware observation (RFC-0018 s.2).
// Never conflate Unqueried or QueryFailed with hardware Unsupported, and never
// confuse a Feature Set Table family guarantee with a live MTLDevice query.
enum class ValueOrigin : u8 {
    Unqueried = 0,
    FamilyGuaranteed,
    LiveQueried,
    QueryFailed,
    Unsupported,
};

struct QueriedU8 {
    u8 value = 0;
    ValueOrigin origin = ValueOrigin::Unqueried;
};

struct QueriedU32 {
    u32 value = 0;
    ValueOrigin origin = ValueOrigin::Unqueried;
};

struct QueriedU64 {
    u64 value = 0;
    ValueOrigin origin = ValueOrigin::Unqueried;
};

struct QueriedBool {
    bool value = false;
    ValueOrigin origin = ValueOrigin::Unqueried;
};

enum class AppleGpuFamily : u8 {
    Unknown = 0,
    Apple1 = 1,
    Apple2 = 2,
    Apple3 = 3,
    Apple4 = 4,
    Apple5 = 5,
    Apple6 = 6,
    Apple7 = 7,
    Apple8 = 8,
    Apple9 = 9,
};

inline constexpr AppleGpuFamily kMinimumAppleGpuFamily = AppleGpuFamily::Apple3;

enum class ReadbackMode : u8 {
    Unavailable = 0,
    SynchronousOnly,
    Asynchronous,
};

enum class AdmissionStage : u8 {
    None = 0,
    Device,
    OsVersion,
    GpuFamily,
    SampleCount,
    Limits,
    FormatTable,
    Surface,
    Queue,
    Ready,
};

enum class FormatMappingKind : u8 {
    Unsupported = 0,
    Direct,
    // Logical RGBA8 offscreen; onscreen swapchain drawable uses BGRA8 with a
    // dedicated pipeline (never view reinterpretation; drawable is framebufferOnly).
    DrawableAliasBGRA8,
    // iOS lacks MTLPixelFormatDepth24Unorm_Stencil8. Internally maps to
    // Depth32Float_Stencil8 for attachment-only use; never infer copy/sample/blend.
    InternalSubstitutionD32FS8,
};

enum class PolicyRestrictionReason : u8 {
    None = 0,
    BaselineConservative,
    UnimplementedBackendFeature,
    DeviceWorkaround,
    BuildProfileLimit,
};

enum class CallbackDisposition : u8 {
    IgnoreStale = 0,
    Pending,
    Ready,
    Fault,
};

[[nodiscard]] constexpr u8 SampleCountToMask(u32 sampleCount) noexcept {
    switch (sampleCount) {
        case 1u: return kSampleMask1x;
        case 2u: return kSampleMask2x;
        case 4u: return kSampleMask4x;
        case 8u: return kSampleMask8x;
        default: return 0u;
    }
}

[[nodiscard]] constexpr u32 ComputeMaxMipLevels2D(u32 width, u32 height) noexcept {
    u32 maxDim = width > height ? width : height;
    if (maxDim == 0u) {
        return 0u;
    }
    u32 levels = 1u;
    while (maxDim > 1u) {
        maxDim >>= 1u;
        ++levels;
    }
    return levels;
}

[[nodiscard]] constexpr u32 MinU32(u32 a, u32 b) noexcept { return a < b ? a : b; }
[[nodiscard]] constexpr u32 MaxU32(u32 a, u32 b) noexcept { return a > b ? a : b; }
[[nodiscard]] constexpr u64 MinU64(u64 a, u64 b) noexcept { return a < b ? a : b; }
[[nodiscard]] constexpr u32 Min3U32(u32 a, u32 b, u32 c) noexcept { return MinU32(MinU32(a, b), c); }
[[nodiscard]] constexpr u32 Max3U32(u32 a, u32 b, u32 c) noexcept { return MaxU32(MaxU32(a, b), c); }
[[nodiscard]] constexpr u64 Min3U64(u64 a, u64 b, u64 c) noexcept { return MinU64(MinU64(a, b), c); }

// Layer 1a: Family-guaranteed floors from Apple Metal Feature Set Tables
// (RFC-0018 s.3: preserve table revision and applicable family when no direct API exists).
struct FamilyGuarantees {
    bool valid = false;
    AppleGpuFamily family = AppleGpuFamily::Unknown;
    u32 tableRevision = kMetalFeatureSetTableRevision;
    u32 maxTextureDimension2D = 0;
    u32 maxTextureDimension3D = 0;
    u32 maxTextureArrayLayers = 0;
    u32 maxColorAttachments = 0;
    u32 maxBufferBindingsPerStage = 0;
    u32 maxTexturesPerStage = 0;
    u32 maxSamplersPerStage = 0;
    u32 maxVertexAttributes = 0;
    u32 minConstantBufferOffsetAlignment = 0;
    u32 maxThreadsPerThreadgroupFloor = 0;
    u32 maxThreadgroupMemoryFloor = 0;
    u64 maxBufferLengthFloor = 0;
    bool supportsBaseVertexFirstInstance = false;
    bool supportsDepth32FloatResolve = false;
    bool supportsDepth32FloatLinearFilter = false;
    bool supportsR32FloatBlend = false;
    bool supportsSrgbReadWrite = false;
};

[[nodiscard]] constexpr FamilyGuarantees GetAppleFamilyGuarantees(AppleGpuFamily family) noexcept {
    FamilyGuarantees g{};
    g.family = family;
    g.tableRevision = kMetalFeatureSetTableRevision;
    if (static_cast<u8>(family) < static_cast<u8>(AppleGpuFamily::Apple3) ||
        static_cast<u8>(family) > static_cast<u8>(AppleGpuFamily::Apple9)) {
        return g;
    }
    g.valid = true;
    g.maxTextureDimension2D = 16384u;
    g.maxTextureDimension3D = 2048u;
    g.maxTextureArrayLayers = 2048u;
    g.maxBufferBindingsPerStage = 31u;
    g.maxSamplersPerStage = 16u;
    g.maxVertexAttributes = 31u;
    g.minConstantBufferOffsetAlignment = 4u;
    g.maxBufferLengthFloor = UINT64_C(256) * 1024u * 1024u;
    g.supportsBaseVertexFirstInstance = true;
    g.supportsDepth32FloatResolve = true;
    g.supportsDepth32FloatLinearFilter = false;
    g.supportsR32FloatBlend = false;
    g.supportsSrgbReadWrite = false;

    if (family == AppleGpuFamily::Apple3) {
        g.maxColorAttachments = 4u;
        g.maxTexturesPerStage = 31u;
        g.maxThreadsPerThreadgroupFloor = 512u;
        g.maxThreadgroupMemoryFloor = 16384u;
    } else if (family == AppleGpuFamily::Apple4 || family == AppleGpuFamily::Apple5) {
        g.maxColorAttachments = 8u;
        g.maxTexturesPerStage = 96u;
        g.maxThreadsPerThreadgroupFloor = 1024u;
        g.maxThreadgroupMemoryFloor = 32768u;
    } else {
        // Apple6..Apple9
        g.maxColorAttachments = 8u;
        g.maxTexturesPerStage = 128u;
        g.maxThreadsPerThreadgroupFloor = 1024u;
        g.maxThreadgroupMemoryFloor = 32768u;
    }
    return g;
}

// Layer 1b: Raw live device probe captured from MTLDevice / iOS runtime.
struct DeviceProbe {
    bool hasDevice = false;
    bool osApiAvailable = false;
    u32 iosMajor = 0;
    u32 iosMinor = 0;
    AppleGpuFamily highestAppleFamily = AppleGpuFamily::Unknown;
    ValueOrigin familyQueryOrigin = ValueOrigin::Unqueried;
    u32 featureSetTableRevision = kMetalFeatureSetTableRevision;

    QueriedU8 sampleCountMask{};
    QueriedU64 maxBufferLength{};
    QueriedU32 maxThreadsPerThreadgroupX{};
    QueriedU32 maxThreadsPerThreadgroupY{};
    QueriedU32 maxThreadsPerThreadgroupZ{};
    QueriedU32 maxThreadgroupMemoryLength{};
    QueriedU32 readWriteTextureTier{};
    QueriedU32 argumentBuffersTier{};
    QueriedBool supports32BitFloatFiltering{};
    QueriedBool supports32BitMsaa{};
};

[[nodiscard]] constexpr DeviceProbe MakeAppleFamilyReferenceProbe(AppleGpuFamily family, u32 iosMajor = 15u,
                                                                  u32 iosMinor = 0u) noexcept {
    DeviceProbe probe{};
    probe.hasDevice = true;
    probe.osApiAvailable = (iosMajor > kMinimumIosMajor) || (iosMajor == kMinimumIosMajor && iosMinor >= kMinimumIosMinor);
    probe.iosMajor = iosMajor;
    probe.iosMinor = iosMinor;
    probe.highestAppleFamily = family;
    probe.featureSetTableRevision = kMetalFeatureSetTableRevision;

    const FamilyGuarantees fg = GetAppleFamilyGuarantees(family);
    if (!fg.valid) {
        probe.familyQueryOrigin = ValueOrigin::Unsupported;
        return probe;
    }
    probe.familyQueryOrigin = ValueOrigin::LiveQueried;
    probe.sampleCountMask = {static_cast<u8>(kSampleMask1x | kSampleMask2x | kSampleMask4x), ValueOrigin::LiveQueried};
    probe.maxBufferLength = {fg.maxBufferLengthFloor, ValueOrigin::LiveQueried};
    probe.maxThreadsPerThreadgroupX = {fg.maxThreadsPerThreadgroupFloor, ValueOrigin::LiveQueried};
    probe.maxThreadsPerThreadgroupY = {fg.maxThreadsPerThreadgroupFloor, ValueOrigin::LiveQueried};
    probe.maxThreadsPerThreadgroupZ = {fg.maxThreadsPerThreadgroupFloor, ValueOrigin::LiveQueried};
    probe.maxThreadgroupMemoryLength = {fg.maxThreadgroupMemoryFloor, ValueOrigin::LiveQueried};
    probe.readWriteTextureTier = {
        static_cast<u8>(family) >= static_cast<u8>(AppleGpuFamily::Apple4) ? 2u : 1u, ValueOrigin::LiveQueried};
    probe.argumentBuffersTier = {
        static_cast<u8>(family) >= static_cast<u8>(AppleGpuFamily::Apple6) ? 2u : 1u, ValueOrigin::LiveQueried};
    const bool hasFloat32Filter = static_cast<u8>(family) >= static_cast<u8>(AppleGpuFamily::Apple7);
    probe.supports32BitFloatFiltering = {hasFloat32Filter,
                                         hasFloat32Filter ? ValueOrigin::LiveQueried : ValueOrigin::Unsupported};
    const bool has32BitMsaa = static_cast<u8>(family) >= static_cast<u8>(AppleGpuFamily::Apple7);
    probe.supports32BitMsaa = {has32BitMsaa, has32BitMsaa ? ValueOrigin::LiveQueried : ValueOrigin::Unsupported};
    return probe;
}

// Layer 2: What the current Metal backend (metal_device.mm) actually implements.
// Unimplemented enhancements MUST remain OFF here so Layer 4 can never advertise
// capabilities that resource creation or encoding would reject.
struct BackendImplementationCaps {
    Feature implementedFeatures = Feature::BaseVertexFirstInst;
    u32 maxTextureDimension2D = 4096u;
    u32 maxTextureDimension3D = 1u;
    u32 maxTextureArrayLayers = 1u;
    u32 maxBindGroups = kDefaultMaxBindGroups;
    u32 maxBindingsPerBindGroup = kDefaultMaxBindingsPerBindGroup;
    u32 maxSampledTexturesPerShaderStage = kDefaultMaxSampledTexturesPerStage;
    u32 maxColorAttachments = kDefaultMaxColorAttachments;
    u32 maxVertexBuffers = 2u;
    u32 maxVertexAttributes = kDefaultMaxVertexAttributes;
    u64 maxBufferSize = UINT64_C(256) * 1024u * 1024u;
    u64 maxUniformBufferBindingSize = 16384u;
    u32 minUniformBufferOffsetAlignment = 256u;
    u32 maxVertexBufferStride = 4096u;
    u64 maxVertexBufferOffset = 0xFFFFFFFFull;
    u32 readbackRowAlignment = 256u;
    u32 readbackOffsetAlignment = 4u;
    u8 supportedMsaaSampleMask = kSampleMask1x;
    u8 supportedResolveSampleMask = 0u;
    ReadbackMode readbackMode = ReadbackMode::SynchronousOnly;
    bool supportsIntegerVertexAttributes = true;
    bool supportsInstancedStepRate = true;
    bool supportsVertexBufferOffset = true;
    bool supportsDrawIndexedIndirect = false;
    bool supportsCompute = false;
    bool supportsStorageBuffer = false;
    bool supportsStorageTexture = false;
    bool supportsMemorylessAttachments = false;
    bool supportsTextureArray = false;
    bool supportsArgumentBuffers = false;
    bool supports32BitFloatLinearFilter = true;
    u32 maxSlotTableCapacity = 4096u;
    u32 maxInFlightCommands = 64u;
};

[[nodiscard]] constexpr BackendImplementationCaps DefaultBackendImplementationCaps() noexcept {
    return BackendImplementationCaps{};
}

// Layer 3: Engine / build-profile policy. Narrow-only: can restrict Layer 1 & Layer 2,
// never widen beyond what hardware and backend implementation actually support.
struct EnginePolicy {
    Feature allowedFeatures = Feature::BaseVertexFirstInst;
    u32 maxTextureDimension2D = 4096u;
    u32 maxTextureDimension3D = 1u;
    u32 maxTextureArrayLayers = 1u;
    u32 maxColorAttachments = kDefaultMaxColorAttachments;
    u32 maxSampledTexturesPerShaderStage = kDefaultMaxSampledTexturesPerStage;
    u64 maxBufferSize = UINT64_C(256) * 1024u * 1024u;
    u32 minUniformBufferOffsetAlignment = 256u;
    u8 allowedMsaaSampleMask = kSampleMask1x;
    u8 allowedResolveSampleMask = 0u;
    bool allowAsyncReadback = false;
    bool allowDrawIndexedIndirect = false;
    bool allowCompute = false;
    bool allowStorageBuffer = false;
    bool allowStorageTexture = false;
    bool allowMemorylessAttachments = false;
    bool allowTextureArray = false;
    bool allowArgumentBuffers = false;
    bool allow32BitFloatLinearFilter = false;
    PolicyRestrictionReason restrictionReason = PolicyRestrictionReason::None;
    const char* restrictionDetail = nullptr;
};

// Per-field limit provenance so isLiveHardwareReport never hides which fields
// came from live MTLDevice queries vs Apple Feature Set Table guarantees.
struct LimitOrigins {
    ValueOrigin maxTextureDimension2D = ValueOrigin::Unqueried;
    ValueOrigin maxTextureDimension3D = ValueOrigin::Unqueried;
    ValueOrigin maxTextureArrayLayers = ValueOrigin::Unqueried;
    ValueOrigin maxColorAttachments = ValueOrigin::Unqueried;
    ValueOrigin maxSampledTexturesPerShaderStage = ValueOrigin::Unqueried;
    ValueOrigin maxVertexBuffers = ValueOrigin::Unqueried;
    ValueOrigin maxVertexAttributes = ValueOrigin::Unqueried;
    ValueOrigin maxBufferSize = ValueOrigin::Unqueried;
    ValueOrigin sampleCountMask = ValueOrigin::Unqueried;
    ValueOrigin maxThreadsPerThreadgroup = ValueOrigin::Unqueried;
    ValueOrigin maxThreadgroupMemory = ValueOrigin::Unqueried;
    ValueOrigin readWriteTextureTier = ValueOrigin::Unqueried;
    ValueOrigin argumentBuffersTier = ValueOrigin::Unqueried;
    ValueOrigin float32LinearFilter = ValueOrigin::Unqueried;
};

struct FormatUsageFlags {
    bool sampled = false;
    bool linearFilter = false;
    bool blendable = false;
    bool renderAttachment = false;
    bool readWrite = false;
    bool copySrc = false;
    bool copyDst = false;
    u8 msaaSampleMask = 0;
    u8 resolveSampleMask = 0;
};

struct EffectiveFormatEntry {
    Format format = Format::Undefined;
    CapabilityStatus status = CapabilityStatus::Unsupported;
    FormatMappingKind mapping = FormatMappingKind::Unsupported;
    bool isColor = false;
    bool isDepth = false;
    bool isStencil = false;
    bool isSrgb = false;
    u8 bytesPerPixel = 0;
    FormatUsageFlags deviceUsage{};
    FormatUsageFlags backendUsage{};
    FormatUsageFlags effectiveUsage{};
    ValueOrigin linearFilterOrigin = ValueOrigin::Unqueried;
    ValueOrigin msaaOrigin = ValueOrigin::Unqueried;
    ValueOrigin readWriteOrigin = ValueOrigin::Unqueried;
};

[[nodiscard]] constexpr i32 FormatTableIndex(Format format) noexcept {
    switch (format) {
        case Format::R8Unorm: return 0;
        case Format::RG8Unorm: return 1;
        case Format::RGBA8Unorm: return 2;
        case Format::BGRA8Unorm: return 3;
        case Format::RGBA8Srgb: return 4;
        case Format::BGRA8Srgb: return 5;
        case Format::R32Float: return 6;
        case Format::RGBA16Float: return 7;
        case Format::D32Float: return 8;
        case Format::D24UnormS8Uint: return 9;
        default: return -1;
    }
}

[[nodiscard]] constexpr Format FormatAtTableIndex(u32 index) noexcept {
    constexpr Format kFormats[kMetalSupportedFormatCount] = {
        Format::R8Unorm,    Format::RG8Unorm,    Format::RGBA8Unorm,  Format::BGRA8Unorm, Format::RGBA8Srgb,
        Format::BGRA8Srgb,  Format::R32Float,    Format::RGBA16Float, Format::D32Float,   Format::D24UnormS8Uint,
    };
    return index < kMetalSupportedFormatCount ? kFormats[index] : Format::Undefined;
}

[[nodiscard]] constexpr FormatUsageFlags IntersectFormatUsage(const FormatUsageFlags& a,
                                                              const FormatUsageFlags& b) noexcept {
    FormatUsageFlags out{};
    out.sampled = a.sampled && b.sampled;
    out.linearFilter = a.linearFilter && b.linearFilter;
    out.blendable = a.blendable && b.blendable;
    out.renderAttachment = a.renderAttachment && b.renderAttachment;
    out.readWrite = a.readWrite && b.readWrite;
    out.copySrc = a.copySrc && b.copySrc;
    out.copyDst = a.copyDst && b.copyDst;
    out.msaaSampleMask = static_cast<u8>(a.msaaSampleMask & b.msaaSampleMask);
    out.resolveSampleMask = static_cast<u8>(a.resolveSampleMask & b.resolveSampleMask);
    return out;
}

[[nodiscard]] constexpr EffectiveFormatEntry BuildFormatEntry(Format format, const DeviceProbe& probe,
                                                              const FamilyGuarantees& fg,
                                                              const BackendImplementationCaps& backend,
                                                              const EnginePolicy& policy) noexcept {
    EffectiveFormatEntry entry{};
    entry.format = format;
    if (!fg.valid) {
        entry.status = CapabilityStatus::Unavailable;
        return entry;
    }

    const u8 liveSampleMask = probe.sampleCountMask.origin == ValueOrigin::LiveQueried ? probe.sampleCountMask.value : 0u;
    const u8 liveResolveMask = static_cast<u8>(liveSampleMask & ~kSampleMask1x);
    const bool liveRwTier1 =
        probe.readWriteTextureTier.origin == ValueOrigin::LiveQueried && probe.readWriteTextureTier.value >= 1u;
    const bool liveRwTier2 =
        probe.readWriteTextureTier.origin == ValueOrigin::LiveQueried && probe.readWriteTextureTier.value >= 2u;
    const bool liveFloat32Linear =
        probe.supports32BitFloatFiltering.origin == ValueOrigin::LiveQueried && probe.supports32BitFloatFiltering.value;
    const bool live32BitMsaa =
        probe.supports32BitMsaa.origin == ValueOrigin::LiveQueried && probe.supports32BitMsaa.value;

    entry.msaaOrigin = probe.sampleCountMask.origin;
    entry.readWriteOrigin = probe.readWriteTextureTier.origin;
    entry.linearFilterOrigin = ValueOrigin::FamilyGuaranteed;

    switch (format) {
        case Format::R8Unorm:
            entry.status = CapabilityStatus::Supported;
            entry.mapping = FormatMappingKind::Direct;
            entry.isColor = true;
            entry.bytesPerPixel = 1u;
            entry.deviceUsage = {true, true, true, true, liveRwTier2, true, true, liveSampleMask, liveResolveMask};
            entry.backendUsage = {true,
                                  true,
                                  true,
                                  true,
                                  backend.supportsStorageTexture,
                                  true,
                                  true,
                                  backend.supportedMsaaSampleMask,
                                  backend.supportedResolveSampleMask};
            break;
        case Format::RG8Unorm:
            entry.status = CapabilityStatus::Supported;
            entry.mapping = FormatMappingKind::Direct;
            entry.isColor = true;
            entry.bytesPerPixel = 2u;
            entry.deviceUsage = {true, true, true, true, liveRwTier2, true, true, liveSampleMask, liveResolveMask};
            entry.backendUsage = {true,
                                  true,
                                  true,
                                  true,
                                  backend.supportsStorageTexture,
                                  true,
                                  true,
                                  backend.supportedMsaaSampleMask,
                                  backend.supportedResolveSampleMask};
            break;
        case Format::RGBA8Unorm:
            entry.status = CapabilityStatus::Supported;
            entry.mapping = FormatMappingKind::DrawableAliasBGRA8;
            entry.isColor = true;
            entry.bytesPerPixel = 4u;
            entry.deviceUsage = {true, true, true, true, liveRwTier2, true, true, liveSampleMask, liveResolveMask};
            entry.backendUsage = {true,
                                  true,
                                  true,
                                  true,
                                  backend.supportsStorageTexture,
                                  true,
                                  true,
                                  backend.supportedMsaaSampleMask,
                                  backend.supportedResolveSampleMask};
            break;
        case Format::BGRA8Unorm:
            entry.status = CapabilityStatus::Supported;
            entry.mapping = FormatMappingKind::Direct;
            entry.isColor = true;
            entry.bytesPerPixel = 4u;
            entry.deviceUsage = {true, true, true, true, liveRwTier2, true, true, liveSampleMask, liveResolveMask};
            entry.backendUsage = {true,
                                  true,
                                  true,
                                  true,
                                  backend.supportsStorageTexture,
                                  true,
                                  true,
                                  backend.supportedMsaaSampleMask,
                                  backend.supportedResolveSampleMask};
            break;
        case Format::RGBA8Srgb:
        case Format::BGRA8Srgb:
            entry.status = CapabilityStatus::Supported;
            entry.mapping = FormatMappingKind::Direct;
            entry.isColor = true;
            entry.isSrgb = true;
            entry.bytesPerPixel = 4u;
            // sRGB formats do not support read-write / storage in Metal Apple3..Apple9.
            entry.readWriteOrigin = ValueOrigin::Unsupported;
            entry.deviceUsage = {
                true, true, true, true, fg.supportsSrgbReadWrite, true, true, liveSampleMask, liveResolveMask};
            entry.backendUsage = {true,
                                  true,
                                  true,
                                  true,
                                  false,
                                  true,
                                  true,
                                  backend.supportedMsaaSampleMask,
                                  backend.supportedResolveSampleMask};
            break;
        case Format::R32Float: {
            entry.status = CapabilityStatus::Supported;
            entry.mapping = FormatMappingKind::Direct;
            entry.isColor = true;
            entry.bytesPerPixel = 4u;
            entry.linearFilterOrigin = probe.supports32BitFloatFiltering.origin;
            const u8 r32Msaa = live32BitMsaa ? liveSampleMask : static_cast<u8>(liveSampleMask & kSampleMask1x);
            const u8 r32Resolve = live32BitMsaa ? liveResolveMask : 0u;
            // Apple Metal Feature Set Tables: R32Float is NOT blendable on Apple3..Apple9.
            entry.deviceUsage = {
                true, liveFloat32Linear, fg.supportsR32FloatBlend, true, liveRwTier1, true, true, r32Msaa, r32Resolve};
            // Current backend keeps R32Float sampled/copy-only (not color attachment / blendable).
            entry.backendUsage = {true,
                                  backend.supports32BitFloatLinearFilter,
                                  false,
                                  false,
                                  backend.supportsStorageTexture,
                                  true,
                                  true,
                                  backend.supportedMsaaSampleMask,
                                  backend.supportedResolveSampleMask};
            break;
        }
        case Format::RGBA16Float:
            entry.status = CapabilityStatus::Supported;
            entry.mapping = FormatMappingKind::Direct;
            entry.isColor = true;
            entry.bytesPerPixel = 8u;
            entry.deviceUsage = {true, true, true, true, liveRwTier2, true, true, liveSampleMask, liveResolveMask};
            entry.backendUsage = {true,
                                  true,
                                  true,
                                  true,
                                  backend.supportsStorageTexture,
                                  true,
                                  true,
                                  backend.supportedMsaaSampleMask,
                                  backend.supportedResolveSampleMask};
            break;
        case Format::D32Float:
            entry.status = CapabilityStatus::Supported;
            entry.mapping = FormatMappingKind::Direct;
            entry.isDepth = true;
            entry.bytesPerPixel = 4u;
            entry.readWriteOrigin = ValueOrigin::Unsupported;
            // Apple3..Apple9: Depth32Float is sampleable and renderable, NOT linear-filterable or blendable.
            entry.deviceUsage = {true,
                                 fg.supportsDepth32FloatLinearFilter,
                                 false,
                                 true,
                                 false,
                                 true,
                                 true,
                                 liveSampleMask,
                                 fg.supportsDepth32FloatResolve ? liveResolveMask : u8(0)};
            entry.backendUsage = {true,
                                  false,
                                  false,
                                  true,
                                  false,
                                  true,
                                  true,
                                  backend.supportedMsaaSampleMask,
                                  backend.supportedResolveSampleMask};
            break;
        case Format::D24UnormS8Uint:
            entry.status = CapabilityStatus::Supported;
            entry.mapping = FormatMappingKind::InternalSubstitutionD32FS8;
            entry.isDepth = true;
            entry.isStencil = true;
            entry.bytesPerPixel = 4u;
            entry.readWriteOrigin = ValueOrigin::Unsupported;
            entry.linearFilterOrigin = ValueOrigin::Unsupported;
            // Internal Depth32Float_Stencil8 substitution: attachment ONLY.
            // Never infer sampled, linearFilter, blendable, readWrite, copySrc, copyDst, or resolve.
            entry.deviceUsage = {false, false, false, true, false, false, false, liveSampleMask, 0u};
            entry.backendUsage = {false,
                                  false,
                                  false,
                                  true,
                                  false,
                                  false,
                                  false,
                                  backend.supportedMsaaSampleMask,
                                  0u};
            break;
        default:
            entry.status = CapabilityStatus::Unsupported;
            entry.mapping = FormatMappingKind::Unsupported;
            return entry;
    }

    // Layer 3 policy mask (narrow-only).
    FormatUsageFlags policyMask{};
    policyMask.sampled = true;
    policyMask.linearFilter = (format == Format::R32Float) ? policy.allow32BitFloatLinearFilter : true;
    policyMask.blendable = true;
    policyMask.renderAttachment = true;
    policyMask.readWrite = policy.allowStorageTexture;
    policyMask.copySrc = true;
    policyMask.copyDst = true;
    policyMask.msaaSampleMask = policy.allowedMsaaSampleMask;
    policyMask.resolveSampleMask = policy.allowedResolveSampleMask;

    entry.effectiveUsage = IntersectFormatUsage(IntersectFormatUsage(entry.deviceUsage, entry.backendUsage), policyMask);
    if ((entry.effectiveUsage.msaaSampleMask & kSampleMask1x) == 0u) {
        entry.status = CapabilityStatus::Unsupported;
        entry.effectiveUsage = FormatUsageFlags{};
    }
    return entry;
}

[[nodiscard]] constexpr FormatCapabilities ToPublicFormatCapabilities(const EffectiveFormatEntry& entry) noexcept {
    FormatCapabilities caps{};
    caps.status = entry.status;
    if (entry.status != CapabilityStatus::Supported) {
        return caps;
    }
    caps.sampled = entry.effectiveUsage.sampled;
    caps.linearFilter = entry.effectiveUsage.linearFilter;
    caps.renderAttachment = entry.effectiveUsage.renderAttachment;
    caps.blendable = entry.effectiveUsage.blendable;
    caps.storage = entry.effectiveUsage.readWrite;
    caps.copySrc = entry.effectiveUsage.copySrc;
    caps.copyDst = entry.effectiveUsage.copyDst;
    caps.vertex = false;
    caps.msaaSampleMask = entry.effectiveUsage.msaaSampleMask;
    return caps;
}

// Conservative unopened capabilities used before MetalDevice::Open() succeeds
// or after device loss / failed negotiation. Never claims isLiveHardwareReport
// or supportsAsyncReadback.
[[nodiscard]] constexpr DeviceCaps UnopenedMetalCaps() noexcept {
    DeviceCaps caps{};
    caps.backend = BackendType::Metal;
    caps.tier = DeviceTier::Tier1;
    caps.features = Feature::None;
    caps.limits.maxTextureDimension2D = 4096u;
    caps.limits.maxTextureDimension3D = 1u;
    caps.limits.maxTextureArrayLayers = 1u;
    caps.limits.maxVertexBuffers = 2u;
    caps.limits.maxColorAttachments = kDefaultMaxColorAttachments;
    caps.limits.maxSampledTexturesPerShaderStage = 8u;
    caps.limits.maxVertexTextureImageUnits = 0u;
    caps.limits.maxFragmentTextureImageUnits = 0u;
    caps.limits.maxCombinedTextureImageUnits = 0u;
    caps.limits.hasPerStageTextureUnitLimits = true;
    caps.limits.maxVertexBufferStride = 4096u;
    caps.limits.maxVertexBufferOffset = 0xFFFFFFFFull;
    caps.limits.readbackRowAlignment = 256u;
    caps.limits.readbackOffsetAlignment = 4u;
    caps.limits.supportsIntegerVertexAttributes = false;
    caps.limits.supportsInstancedStepRate = false;
    caps.limits.supportsVertexBufferOffset = false;
    caps.limits.supportsAsyncReadback = false;
    caps.limits.supportsDrawIndexedIndirect = false;
    caps.limits.isLiveHardwareReport = false;
    return caps;
}

// Layer 4: Final effective negotiated capabilities and diagnostics.
struct CapabilityState {
    bool admitted = false;
    bool ready = false;
    AdmissionStage firstFailureStage = AdmissionStage::None;
    const char* firstFailureField = nullptr;
    ErrorCode failureCode = ErrorCode::Ok;

    DeviceProbe probe{};
    FamilyGuarantees familyGuarantees{};
    BackendImplementationCaps backendCaps{};
    EnginePolicy enginePolicy{};
    LimitOrigins limitOrigins{};
    DeviceCaps effectiveCaps = UnopenedMetalCaps();

    ReadbackMode effectiveReadbackMode = ReadbackMode::Unavailable;
    u8 effectiveMsaaSampleMask = 0;
    u8 effectiveResolveSampleMask = 0;
    bool effectiveCompute = false;
    bool effectiveStorageBuffer = false;
    bool effectiveStorageTexture = false;
    bool effectiveMemoryless = false;
    bool effectiveTextureArray = false;
    bool effectiveArgumentBuffers = false;
    bool effectiveDrawIndexedIndirect = false;

    EffectiveFormatEntry formats[kMetalSupportedFormatCount]{};
};

[[nodiscard]] constexpr CapabilityState NegotiateCapabilities(
    const DeviceProbe& probe, const BackendImplementationCaps& backend = DefaultBackendImplementationCaps(),
    const EnginePolicy& policy = EnginePolicy{}) noexcept {
    CapabilityState state{};
    state.probe = probe;
    state.backendCaps = backend;
    state.enginePolicy = policy;
    state.effectiveCaps = UnopenedMetalCaps();

    auto fail = [&](AdmissionStage stage, const char* field, ErrorCode code) noexcept -> CapabilityState {
        state.admitted = false;
        state.ready = false;
        state.firstFailureStage = stage;
        state.firstFailureField = field;
        state.failureCode = code;
        state.effectiveCaps = UnopenedMetalCaps();
        state.effectiveReadbackMode = ReadbackMode::Unavailable;
        return state;
    };

    if (!probe.hasDevice) {
        return fail(AdmissionStage::Device, "MTLDevice", ErrorCode::UnsupportedPlatform);
    }
    const bool iosOk = probe.osApiAvailable &&
                       (probe.iosMajor > kMinimumIosMajor ||
                        (probe.iosMajor == kMinimumIosMajor && probe.iosMinor >= kMinimumIosMinor));
    if (!iosOk) {
        return fail(AdmissionStage::OsVersion, "iOSDeploymentTarget15.0", ErrorCode::UnsupportedPlatform);
    }

    if (probe.familyQueryOrigin == ValueOrigin::QueryFailed || probe.familyQueryOrigin == ValueOrigin::Unqueried) {
        return fail(AdmissionStage::GpuFamily, "supportsFamily:query", ErrorCode::UnsupportedPlatform);
    }
    const FamilyGuarantees fg = GetAppleFamilyGuarantees(probe.highestAppleFamily);
    state.familyGuarantees = fg;
    if (probe.familyQueryOrigin != ValueOrigin::LiveQueried || !fg.valid) {
        return fail(AdmissionStage::GpuFamily, "MTLGPUFamilyApple3", ErrorCode::UnsupportedPlatform);
    }

    if (probe.sampleCountMask.origin != ValueOrigin::LiveQueried ||
        (probe.sampleCountMask.value & kSampleMask1x) == 0u) {
        return fail(AdmissionStage::SampleCount, "supportsTextureSampleCount:1", ErrorCode::UnsupportedPlatform);
    }

    const u8 effectiveMsaa =
        static_cast<u8>(probe.sampleCountMask.value & backend.supportedMsaaSampleMask & policy.allowedMsaaSampleMask);
    if ((effectiveMsaa & kSampleMask1x) == 0u) {
        return fail(AdmissionStage::SampleCount, "effectiveMsaaSampleMask:1x", ErrorCode::UnsupportedPlatform);
    }

    // Buffer length: require live query or explicit failure if query failed / unsupported / zero.
    u64 hwMaxBuffer = 0u;
    if (probe.maxBufferLength.origin == ValueOrigin::LiveQueried) {
        if (probe.maxBufferLength.value < kBufferSizeAlignment) {
            return fail(AdmissionStage::Limits, "maxBufferLength", ErrorCode::UnsupportedPlatform);
        }
        hwMaxBuffer = probe.maxBufferLength.value;
        state.limitOrigins.maxBufferSize = ValueOrigin::LiveQueried;
    } else if (probe.maxBufferLength.origin == ValueOrigin::Unqueried) {
        // Conservative family-guaranteed fallback only when explicitly unqueried;
        // marks isLiveHardwareReport = false because a core live query was skipped.
        hwMaxBuffer = fg.maxBufferLengthFloor;
        state.limitOrigins.maxBufferSize = ValueOrigin::Unqueried;
    } else {
        return fail(AdmissionStage::Limits, "maxBufferLength", ErrorCode::UnsupportedPlatform);
    }

    // Record per-field provenance.
    state.limitOrigins.maxTextureDimension2D = ValueOrigin::FamilyGuaranteed;
    state.limitOrigins.maxTextureDimension3D = ValueOrigin::FamilyGuaranteed;
    state.limitOrigins.maxTextureArrayLayers = ValueOrigin::FamilyGuaranteed;
    state.limitOrigins.maxColorAttachments = ValueOrigin::FamilyGuaranteed;
    state.limitOrigins.maxSampledTexturesPerShaderStage = ValueOrigin::FamilyGuaranteed;
    state.limitOrigins.maxVertexBuffers = ValueOrigin::FamilyGuaranteed;
    state.limitOrigins.maxVertexAttributes = ValueOrigin::FamilyGuaranteed;
    state.limitOrigins.sampleCountMask = probe.sampleCountMask.origin;
    state.limitOrigins.maxThreadsPerThreadgroup = probe.maxThreadsPerThreadgroupX.origin;
    state.limitOrigins.maxThreadgroupMemory = probe.maxThreadgroupMemoryLength.origin;
    state.limitOrigins.readWriteTextureTier = probe.readWriteTextureTier.origin;
    state.limitOrigins.argumentBuffersTier = probe.argumentBuffersTier.origin;
    state.limitOrigins.float32LinearFilter = probe.supports32BitFloatFiltering.origin;

    // Intersect enhancements across Layers 1, 2, and 3 (unimplemented stay OFF).
    const bool hwHasCompute = probe.maxThreadsPerThreadgroupX.origin == ValueOrigin::LiveQueried &&
                              probe.maxThreadsPerThreadgroupX.value > 0u &&
                              probe.maxThreadsPerThreadgroupY.origin == ValueOrigin::LiveQueried &&
                              probe.maxThreadsPerThreadgroupY.value > 0u &&
                              probe.maxThreadsPerThreadgroupZ.origin == ValueOrigin::LiveQueried &&
                              probe.maxThreadsPerThreadgroupZ.value > 0u;
    const bool hwHasStorageTex =
        probe.readWriteTextureTier.origin == ValueOrigin::LiveQueried && probe.readWriteTextureTier.value >= 1u;
    const bool hwHasArgBuf =
        probe.argumentBuffersTier.origin == ValueOrigin::LiveQueried && probe.argumentBuffersTier.value >= 1u;

    state.effectiveCompute = hwHasCompute && backend.supportsCompute && policy.allowCompute &&
                             HasFeature(backend.implementedFeatures, Feature::Compute) &&
                             HasFeature(policy.allowedFeatures, Feature::Compute);
    state.effectiveStorageBuffer = backend.supportsStorageBuffer && policy.allowStorageBuffer &&
                                   HasFeature(backend.implementedFeatures, Feature::StorageBuffer) &&
                                   HasFeature(policy.allowedFeatures, Feature::StorageBuffer);
    state.effectiveStorageTexture = hwHasStorageTex && backend.supportsStorageTexture && policy.allowStorageTexture &&
                                    HasFeature(backend.implementedFeatures, Feature::StorageTexture) &&
                                    HasFeature(policy.allowedFeatures, Feature::StorageTexture);
    state.effectiveMemoryless = backend.supportsMemorylessAttachments && policy.allowMemorylessAttachments;
    state.effectiveTextureArray =
        fg.maxTextureArrayLayers > 1u && backend.supportsTextureArray && policy.allowTextureArray;
    state.effectiveArgumentBuffers = hwHasArgBuf && backend.supportsArgumentBuffers && policy.allowArgumentBuffers &&
                                     HasFeature(backend.implementedFeatures, Feature::Bindless) &&
                                     HasFeature(policy.allowedFeatures, Feature::Bindless);
    state.effectiveDrawIndexedIndirect = backend.supportsDrawIndexedIndirect && policy.allowDrawIndexedIndirect;

    state.effectiveMsaaSampleMask = effectiveMsaa;
    state.effectiveResolveSampleMask = static_cast<u8>((probe.sampleCountMask.value & ~kSampleMask1x) &
                                                       backend.supportedResolveSampleMask &
                                                       policy.allowedResolveSampleMask);

    if (backend.readbackMode == ReadbackMode::Asynchronous && policy.allowAsyncReadback) {
        state.effectiveReadbackMode = ReadbackMode::Asynchronous;
    } else if (backend.readbackMode == ReadbackMode::SynchronousOnly) {
        state.effectiveReadbackMode = ReadbackMode::SynchronousOnly;
    } else {
        state.effectiveReadbackMode = ReadbackMode::Unavailable;
    }

    // Scalar limits = min across L1, L2, L3; alignments = max across L1, L2, L3.
    const u32 effTex2D = Min3U32(fg.maxTextureDimension2D, backend.maxTextureDimension2D, policy.maxTextureDimension2D);
    const u32 effTex3D = Min3U32(fg.maxTextureDimension3D, backend.maxTextureDimension3D, policy.maxTextureDimension3D);
    const u32 effArrayLayers =
        state.effectiveTextureArray
            ? Min3U32(fg.maxTextureArrayLayers, backend.maxTextureArrayLayers, policy.maxTextureArrayLayers)
            : 1u;
    const u32 effColorAttachments =
        Min3U32(fg.maxColorAttachments, backend.maxColorAttachments, policy.maxColorAttachments);
    const u32 effVertexBuffers = MinU32(fg.maxBufferBindingsPerStage, backend.maxVertexBuffers);
    const u32 effVertexAttributes = MinU32(fg.maxVertexAttributes, backend.maxVertexAttributes);
    const u32 effTexturesPerStage =
        Min3U32(fg.maxTexturesPerStage, backend.maxSampledTexturesPerShaderStage, policy.maxSampledTexturesPerShaderStage);
    const u64 effBufferSize = Min3U64(hwMaxBuffer, backend.maxBufferSize, policy.maxBufferSize);
    const u32 effUboAlign = Max3U32(fg.minConstantBufferOffsetAlignment, backend.minUniformBufferOffsetAlignment,
                                    policy.minUniformBufferOffsetAlignment);

    if (effTex2D < 256u || effColorAttachments < 1u || effVertexBuffers < 1u || effTexturesPerStage < 1u ||
        effBufferSize < kBufferSizeAlignment) {
        return fail(AdmissionStage::Limits, "effectiveLimits", ErrorCode::UnsupportedPlatform);
    }

    // Populate explicit format usage table for all 10 supported Metal formats.
    for (u32 i = 0; i < kMetalSupportedFormatCount; ++i) {
        state.formats[i] = BuildFormatEntry(FormatAtTableIndex(i), probe, fg, backend, policy);
    }

    // Verify required baseline formats are usable before admitting device.
    const EffectiveFormatEntry& rgba8 = state.formats[FormatTableIndex(Format::RGBA8Unorm)];
    const EffectiveFormatEntry& bgra8 = state.formats[FormatTableIndex(Format::BGRA8Unorm)];
    const EffectiveFormatEntry& r8 = state.formats[FormatTableIndex(Format::R8Unorm)];
    const EffectiveFormatEntry& d32 = state.formats[FormatTableIndex(Format::D32Float)];
    const EffectiveFormatEntry& d24s8 = state.formats[FormatTableIndex(Format::D24UnormS8Uint)];
    if (rgba8.status != CapabilityStatus::Supported || !rgba8.effectiveUsage.sampled ||
        !rgba8.effectiveUsage.renderAttachment || !rgba8.effectiveUsage.blendable ||
        bgra8.status != CapabilityStatus::Supported || !bgra8.effectiveUsage.renderAttachment ||
        r8.status != CapabilityStatus::Supported || !r8.effectiveUsage.sampled ||
        d32.status != CapabilityStatus::Supported || !d32.effectiveUsage.renderAttachment ||
        d24s8.status != CapabilityStatus::Supported || !d24s8.effectiveUsage.renderAttachment) {
        return fail(AdmissionStage::FormatTable, "baselineFormats", ErrorCode::UnsupportedPlatform);
    }

    DeviceCaps caps{};
    caps.backend = BackendType::Metal;
    caps.tier = DeviceTier::Tier1;
    Feature features = Feature::None;
    if (fg.supportsBaseVertexFirstInstance && HasFeature(backend.implementedFeatures, Feature::BaseVertexFirstInst) &&
        HasFeature(policy.allowedFeatures, Feature::BaseVertexFirstInst)) {
        features = features | Feature::BaseVertexFirstInst;
    }
    if (state.effectiveCompute) {
        features = features | Feature::Compute;
    }
    if (state.effectiveStorageBuffer) {
        features = features | Feature::StorageBuffer;
    }
    if (state.effectiveStorageTexture) {
        features = features | Feature::StorageTexture;
    }
    if (state.effectiveArgumentBuffers) {
        features = features | Feature::Bindless;
    }
    caps.features = features;

    caps.limits.maxTextureDimension2D = effTex2D;
    caps.limits.maxTextureDimension3D = effTex3D;
    caps.limits.maxTextureArrayLayers = effArrayLayers;
    caps.limits.maxBindGroups = backend.maxBindGroups;
    caps.limits.maxBindingsPerBindGroup = backend.maxBindingsPerBindGroup;
    caps.limits.maxSampledTexturesPerShaderStage = effTexturesPerStage;
    caps.limits.maxColorAttachments = effColorAttachments;
    caps.limits.maxVertexBuffers = effVertexBuffers;
    caps.limits.maxVertexAttributes = effVertexAttributes;
    caps.limits.maxBufferSize = effBufferSize;
    caps.limits.maxUniformBufferBindingSize = MinU64(backend.maxUniformBufferBindingSize, effBufferSize);
    caps.limits.maxStorageBufferBindingSize = state.effectiveStorageBuffer ? effBufferSize : 0u;
    caps.limits.minUniformBufferOffsetAlignment = effUboAlign;
    caps.limits.minStorageBufferOffsetAlignment = 256u;
    caps.limits.maxComputeWorkgroupSizeX = state.effectiveCompute ? probe.maxThreadsPerThreadgroupX.value : 0u;
    caps.limits.maxComputeWorkgroupSizeY = state.effectiveCompute ? probe.maxThreadsPerThreadgroupY.value : 0u;
    caps.limits.maxComputeWorkgroupSizeZ = state.effectiveCompute ? probe.maxThreadsPerThreadgroupZ.value : 0u;
    caps.limits.maxPushConstantSize = 0u;
    caps.limits.maxBindlessResources = 0u;
    caps.limits.maxVertexTextureImageUnits = effTexturesPerStage;
    caps.limits.maxFragmentTextureImageUnits = effTexturesPerStage;
    caps.limits.maxCombinedTextureImageUnits = effTexturesPerStage * 2u;
    caps.limits.hasPerStageTextureUnitLimits = true;
    caps.limits.maxVertexBufferStride = backend.maxVertexBufferStride;
    caps.limits.maxVertexBufferOffset = backend.maxVertexBufferOffset;
    caps.limits.readbackRowAlignment = MaxU32(backend.readbackRowAlignment, 256u);
    caps.limits.readbackOffsetAlignment = MaxU32(backend.readbackOffsetAlignment, 4u);
    caps.limits.supportsIntegerVertexAttributes = backend.supportsIntegerVertexAttributes;
    caps.limits.supportsInstancedStepRate = backend.supportsInstancedStepRate;
    caps.limits.supportsVertexBufferOffset = backend.supportsVertexBufferOffset;
    caps.limits.supportsAsyncReadback = (state.effectiveReadbackMode == ReadbackMode::Asynchronous);
    caps.limits.supportsDrawIndexedIndirect = state.effectiveDrawIndexedIndirect;
    // Live hardware report is true ONLY when live MTLDevice queries succeeded
    // for core hardware properties (per-field origins remain preserved in limitOrigins).
    caps.limits.isLiveHardwareReport =
        probe.hasDevice && probe.familyQueryOrigin == ValueOrigin::LiveQueried &&
        probe.sampleCountMask.origin == ValueOrigin::LiveQueried &&
        probe.maxBufferLength.origin == ValueOrigin::LiveQueried;

    state.effectiveCaps = caps;
    state.admitted = true;
    state.ready = true;
    state.firstFailureStage = AdmissionStage::Ready;
    state.firstFailureField = nullptr;
    state.failureCode = ErrorCode::Ok;
    return state;
}

[[nodiscard]] constexpr EffectiveFormatEntry QueryFormat(const CapabilityState& state, Format format) noexcept {
    EffectiveFormatEntry entry{};
    entry.format = format;
    if (!state.ready) {
        entry.status = CapabilityStatus::Unavailable;
        return entry;
    }
    const i32 idx = FormatTableIndex(format);
    if (idx < 0) {
        entry.status = CapabilityStatus::Unsupported;
        entry.mapping = FormatMappingKind::Unsupported;
        return entry;
    }
    return state.formats[idx];
}

// ============================================================================
// Pre-Creation Validation (rejects unsupported MSAA, Storage, 3D/array, bad
// format/usage, or over-limit requests BEFORE any native Metal allocation).
// ============================================================================

[[nodiscard]] inline ErrorCode ValidateBufferDescForMetal(const CapabilityState& state, const BufferDesc& desc,
                                                          const char** outReason = nullptr) noexcept {
    auto reject = [&](ErrorCode code, const char* reason) noexcept -> ErrorCode {
        if (outReason) {
            *outReason = reason;
        }
        return code;
    };
    if (!state.ready) {
        return reject(ErrorCode::InvalidState, "Metal device not open or lost");
    }
    if (desc.size == 0u) {
        return reject(ErrorCode::InvalidArgument, "Metal buffer size is zero");
    }
    if (desc.size > UINT64_MAX - (kBufferSizeAlignment - 1u)) {
        return reject(ErrorCode::OutOfCapacity, "Metal buffer size overflow");
    }
    const u64 aligned = (desc.size + (kBufferSizeAlignment - 1u)) & ~(kBufferSizeAlignment - 1u);
    if (aligned > state.effectiveCaps.limits.maxBufferSize) {
        return reject(ErrorCode::OutOfCapacity, "Metal buffer size exceeds maxBufferSize");
    }
    if (HasUsage(desc.usage, BufferUsage::Storage) && !state.effectiveStorageBuffer) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal StorageBuffer is disabled");
    }
    if (HasUsage(desc.usage, BufferUsage::Indirect) && !state.effectiveDrawIndexedIndirect) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal Indirect buffer is disabled");
    }
    if (HasUsage(desc.usage, BufferUsage::AccelerationStructure)) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal AccelerationStructure buffer is unsupported");
    }
    return ErrorCode::Ok;
}

[[nodiscard]] inline ErrorCode ValidateTextureDescForMetal(const CapabilityState& state, const TextureDesc& desc,
                                                           bool creatingSwapchainImages,
                                                           const char** outReason = nullptr) noexcept {
    auto reject = [&](ErrorCode code, const char* reason) noexcept -> ErrorCode {
        if (outReason) {
            *outReason = reason;
        }
        return code;
    };
    if (!state.ready) {
        return reject(ErrorCode::InvalidState, "Metal device not open or lost");
    }
    if (desc.dimension != TextureDimension::Dim2D) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal backend supports 2D textures only");
    }
    if (desc.extent.width == 0u || desc.extent.height == 0u || desc.extent.depth == 0u) {
        return reject(ErrorCode::InvalidArgument, "Metal texture extent must be non-zero");
    }
    if (desc.extent.depth > state.effectiveCaps.limits.maxTextureDimension3D || desc.extent.depth != 1u) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal 3D texture depth is unsupported");
    }
    if (desc.extent.width > state.effectiveCaps.limits.maxTextureDimension2D ||
        desc.extent.height > state.effectiveCaps.limits.maxTextureDimension2D) {
        return reject(ErrorCode::OutOfCapacity, "Metal texture 2D extent exceeds effective limit");
    }
    if (desc.arrayLayers == 0u) {
        return reject(ErrorCode::InvalidArgument, "Metal texture arrayLayers must be non-zero");
    }
    if (desc.arrayLayers > state.effectiveCaps.limits.maxTextureArrayLayers || desc.arrayLayers != 1u) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal texture arrays are unsupported");
    }
    const u32 maxMips = ComputeMaxMipLevels2D(desc.extent.width, desc.extent.height);
    if (desc.mipLevels > maxMips) {
        return reject(ErrorCode::InvalidArgument, "Metal texture mipLevels exceeds mip chain");
    }

    const EffectiveFormatEntry fmt = QueryFormat(state, desc.format);
    if (fmt.status != CapabilityStatus::Supported) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal texture format unsupported");
    }
    const u8 sampleMask = SampleCountToMask(desc.sampleCount);
    if (sampleMask == 0u || (fmt.effectiveUsage.msaaSampleMask & sampleMask) == 0u) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal texture MSAA sampleCount unsupported");
    }
    if (desc.sampleCount > 1u && desc.mipLevels > 1u) {
        return reject(ErrorCode::InvalidArgument, "Metal multisampled texture cannot have mipmaps");
    }
    if (HasUsage(desc.usage, TextureUsage::Storage) && !fmt.effectiveUsage.readWrite) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal Storage texture usage unsupported");
    }
    if (HasUsage(desc.usage, TextureUsage::Present)) {
        if (!creatingSwapchainImages || desc.format != Format::RGBA8Unorm || desc.sampleCount != 1u) {
            return reject(ErrorCode::UnsupportedPlatform, "Metal Present usage restricted to swapchain RGBA8 1x");
        }
    }
    if (HasUsage(desc.usage, TextureUsage::Sampled) && !fmt.effectiveUsage.sampled) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal format does not support Sampled usage");
    }
    if (HasUsage(desc.usage, TextureUsage::ColorAttachment) && (!fmt.isColor || !fmt.effectiveUsage.renderAttachment)) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal format does not support ColorAttachment usage");
    }
    if (HasUsage(desc.usage, TextureUsage::DepthStencilAttachment) &&
        (!(fmt.isDepth || fmt.isStencil) || !fmt.effectiveUsage.renderAttachment)) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal format does not support DepthStencilAttachment usage");
    }
    if (HasUsage(desc.usage, TextureUsage::CopySrc) && !fmt.effectiveUsage.copySrc) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal format does not support CopySrc usage");
    }
    if (HasUsage(desc.usage, TextureUsage::CopyDst) && !fmt.effectiveUsage.copyDst) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal format does not support CopyDst usage");
    }
    return ErrorCode::Ok;
}

[[nodiscard]] inline ErrorCode ValidateTextureViewDescForMetal(const CapabilityState& state,
                                                               const TextureViewDesc& desc,
                                                               bool isPresentTexture,
                                                               bool creatingSwapchainImages,
                                                               const char** outReason = nullptr) noexcept {
    auto reject = [&](ErrorCode code, const char* reason) noexcept -> ErrorCode {
        if (outReason) {
            *outReason = reason;
        }
        return code;
    };
    if (!state.ready) {
        return reject(ErrorCode::InvalidState, "Metal device not open or lost");
    }
    if (desc.viewType != TextureViewType::Default && desc.viewType != TextureViewType::D2) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal backend supports 2D texture views only");
    }
    if (desc.range.baseArrayLayer != 0u || desc.range.layerCount != 1u) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal texture view array slice unsupported");
    }
    if (isPresentTexture && !creatingSwapchainImages) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal Present texture view cannot be created directly");
    }
    return ErrorCode::Ok;
}

[[nodiscard]] inline ErrorCode ValidateSamplerDescForMetal(const CapabilityState& state, const SamplerDesc& desc,
                                                           const char** outReason = nullptr) noexcept {
    auto reject = [&](ErrorCode code, const char* reason) noexcept -> ErrorCode {
        if (outReason) {
            *outReason = reason;
        }
        return code;
    };
    if (!state.ready) {
        return reject(ErrorCode::InvalidState, "Metal device not open or lost");
    }
    if (!(desc.mipLodBias == 0.0f)) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal sampler mipLodBias unsupported");
    }
    if (!(desc.maxAnisotropy >= 1.0f && desc.maxAnisotropy <= 16.0f)) {
        return reject(ErrorCode::OutOfCapacity, "Metal sampler maxAnisotropy out of [1, 16]");
    }
    return ErrorCode::Ok;
}

[[nodiscard]] inline ErrorCode ValidateRenderPipelineForMetal(const CapabilityState& state, u32 sampleCount,
                                                              u32 colorTargetCount,
                                                              const ColorTargetState* colorTargets,
                                                              Format depthFormat, u32 vertexBufferCount,
                                                              u32 vertexAttributeCount,
                                                              const char** outReason = nullptr) noexcept {
    auto reject = [&](ErrorCode code, const char* reason) noexcept -> ErrorCode {
        if (outReason) {
            *outReason = reason;
        }
        return code;
    };
    if (!state.ready) {
        return reject(ErrorCode::InvalidState, "Metal device not open or lost");
    }
    const u8 sampleMask = SampleCountToMask(sampleCount);
    if (sampleMask == 0u || (state.effectiveMsaaSampleMask & sampleMask) == 0u) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal pipeline MSAA sampleCount unsupported");
    }
    if (colorTargetCount > state.effectiveCaps.limits.maxColorAttachments) {
        return reject(ErrorCode::OutOfCapacity, "Metal pipeline colorTargetCount exceeds limit");
    }
    if (colorTargetCount > 0u && !colorTargets) {
        return reject(ErrorCode::InvalidArgument, "Metal pipeline colorTargets pointer is null");
    }
    if (vertexBufferCount > state.effectiveCaps.limits.maxVertexBuffers) {
        return reject(ErrorCode::OutOfCapacity, "Metal pipeline vertexBufferCount exceeds limit");
    }
    if (vertexAttributeCount > state.effectiveCaps.limits.maxVertexAttributes) {
        return reject(ErrorCode::OutOfCapacity, "Metal pipeline vertexAttributeCount exceeds limit");
    }
    for (u32 i = 0; i < colorTargetCount; ++i) {
        const EffectiveFormatEntry fmt = QueryFormat(state, colorTargets[i].format);
        if (fmt.status != CapabilityStatus::Supported || !fmt.isColor || !fmt.effectiveUsage.renderAttachment) {
            return reject(ErrorCode::UnsupportedPlatform, "Metal pipeline color attachment format unsupported");
        }
        if ((fmt.effectiveUsage.msaaSampleMask & sampleMask) == 0u) {
            return reject(ErrorCode::UnsupportedPlatform, "Metal pipeline color format MSAA unsupported");
        }
        if (colorTargets[i].blend.enabled && !fmt.effectiveUsage.blendable) {
            return reject(ErrorCode::UnsupportedPlatform, "Metal pipeline color format does not support blending");
        }
    }
    if (depthFormat != Format::Undefined) {
        const EffectiveFormatEntry fmt = QueryFormat(state, depthFormat);
        if (fmt.status != CapabilityStatus::Supported || !(fmt.isDepth || fmt.isStencil) ||
            !fmt.effectiveUsage.renderAttachment) {
            return reject(ErrorCode::UnsupportedPlatform, "Metal pipeline depth/stencil format unsupported");
        }
        if ((fmt.effectiveUsage.msaaSampleMask & sampleMask) == 0u) {
            return reject(ErrorCode::UnsupportedPlatform, "Metal pipeline depth format MSAA unsupported");
        }
    }
    return ErrorCode::Ok;
}

[[nodiscard]] inline ErrorCode ValidateReadbackForMetal(const CapabilityState& state, Format format, TextureUsage usage,
                                                        u32 width, u32 height, usize dstBytes, bool asyncRequested,
                                                        const char** outReason = nullptr) noexcept {
    auto reject = [&](ErrorCode code, const char* reason) noexcept -> ErrorCode {
        if (outReason) {
            *outReason = reason;
        }
        return code;
    };
    if (!state.ready) {
        return reject(ErrorCode::InvalidState, "Metal device not open or lost");
    }
    if (asyncRequested && !state.effectiveCaps.limits.supportsAsyncReadback) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal backend does not implement async readback");
    }
    if (!HasUsage(usage, TextureUsage::CopySrc) || HasUsage(usage, TextureUsage::Present)) {
        return reject(ErrorCode::InvalidArgument, "Metal readback requires offscreen CopySrc texture");
    }
    if (format != Format::RGBA8Unorm && format != Format::BGRA8Unorm) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal readback supports RGBA8Unorm/BGRA8Unorm only");
    }
    const EffectiveFormatEntry fmt = QueryFormat(state, format);
    if (fmt.status != CapabilityStatus::Supported || !fmt.effectiveUsage.copySrc) {
        return reject(ErrorCode::UnsupportedPlatform, "Metal readback format CopySrc unsupported");
    }
    if (width == 0u || height == 0u) {
        return reject(ErrorCode::InvalidArgument, "Metal readback extent must be non-zero");
    }
    const u64 packedRow = static_cast<u64>(width) * 4u;
    if (packedRow > UINT64_MAX - 255u) {
        return reject(ErrorCode::SizeOverflow, "Metal readback row pitch overflow");
    }
    const u64 pitch = (packedRow + 255u) & ~u64(255u);
    if (height > UINT64_MAX / pitch || height > UINT64_MAX / packedRow) {
        return reject(ErrorCode::SizeOverflow, "Metal readback total size overflow");
    }
    if (dstBytes < static_cast<u64>(height) * packedRow) {
        return reject(ErrorCode::InvalidArgument, "Metal readback destination buffer too small");
    }
    return ErrorCode::Ok;
}

// ============================================================================
// Device Session / Rebuild & Renegotiation State Machine (RFC-0018 s.2-s.3).
// Invalidates old callbacks, caches, and submission tokens across rebuilds.
// ============================================================================

struct DeviceSession {
    u32 generation = 0;
    u32 deviceEpoch = 0;
    u64 cacheRevision = 0;
    u64 submittedSequence = 0;
    u64 completedSequence = 0;
    bool active = false;
    bool lost = false;
    CapabilityState caps{};

    [[nodiscard]] bool Open(const DeviceProbe& probe, const EnginePolicy& policy, u32 newEpoch,
                            u32 explicitGeneration = 0u,
                            const BackendImplementationCaps& backend = DefaultBackendImplementationCaps()) noexcept {
        // Invalidate any prior generation's caches and in-flight sequence window immediately.
        ++cacheRevision;
        submittedSequence = 0u;
        completedSequence = 0u;
        active = false;

        if (newEpoch == 0u || generation == UINT32_MAX) {
            caps = CapabilityState{};
            caps.firstFailureStage = AdmissionStage::Device;
            caps.firstFailureField = "deviceEpoch";
            caps.failureCode = ErrorCode::InvalidState;
            return false;
        }
        const CapabilityState negotiated = NegotiateCapabilities(probe, backend, policy);
        caps = negotiated;
        if (!negotiated.admitted) {
            return false;
        }
        const u32 nextGen = explicitGeneration > generation ? explicitGeneration : (generation + 1u);
        if (nextGen == 0u) {
            caps.admitted = false;
            caps.ready = false;
            caps.firstFailureStage = AdmissionStage::Device;
            caps.firstFailureField = "generationOverflow";
            caps.failureCode = ErrorCode::OutOfCapacity;
            caps.effectiveCaps = UnopenedMetalCaps();
            return false;
        }
        generation = nextGen;
        deviceEpoch = newEpoch;
        lost = false;
        active = true;
        return true;
    }

    void MarkLost() noexcept {
        lost = true;
        active = false;
        caps.ready = false;
        caps.effectiveCaps.limits.isLiveHardwareReport = false;
        ++cacheRevision;
    }

    [[nodiscard]] bool RecordSubmission(SubmissionToken token) noexcept {
        if (!active || lost || token.epoch != deviceEpoch || token.value == 0u ||
            token.value != submittedSequence + 1u) {
            return false;
        }
        submittedSequence = token.value;
        return true;
    }

    [[nodiscard]] bool ValidateSubmissionToken(u32 tokenGeneration, SubmissionToken token) const noexcept {
        return active && !lost && generation != 0u && tokenGeneration == generation && token.epoch == deviceEpoch &&
               token.value > 0u && token.value <= submittedSequence;
    }

    [[nodiscard]] bool ValidateCacheEntry(u32 entryGeneration, u64 entryCacheRevision) const noexcept {
        return active && !lost && generation != 0u && entryGeneration == generation &&
               entryCacheRevision == cacheRevision;
    }

    [[nodiscard]] CallbackDisposition EvaluateCallback(u32 callbackGeneration, u32 callbackEpoch, u64 sequence,
                                                       bool present, int state) const noexcept {
        // Stale callbacks from retired generations/epochs must NEVER advance or
        // fault the current active generation.
        if (callbackGeneration == 0u || callbackGeneration != generation || callbackEpoch != deviceEpoch) {
            return CallbackDisposition::IgnoreStale;
        }
        if (!active || lost) {
            return CallbackDisposition::IgnoreStale;
        }
        const Completion comp = CheckCompletion(deviceEpoch, completedSequence, callbackEpoch, sequence, present, state);
        if (comp == Completion::Pending) {
            return CallbackDisposition::Pending;
        }
        if (comp == Completion::Ready) {
            return CallbackDisposition::Ready;
        }
        return CallbackDisposition::Fault;
    }

    [[nodiscard]] bool AdvanceCompleted(u64 sequence) noexcept {
        if (!active || lost || sequence < completedSequence || sequence > submittedSequence) {
            return false;
        }
        completedSequence = sequence;
        return true;
    }
};

} // namespace nova::rhi::metal
