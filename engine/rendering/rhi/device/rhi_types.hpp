#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "memory/allocator.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/optional.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"

#if !defined(NOVA_RHI_ENABLE_TEST_HOOKS)
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
#define NOVA_RHI_ENABLE_TEST_HOOKS 0
#else
#define NOVA_RHI_ENABLE_TEST_HOOKS 1
#endif
#endif

namespace nova::rhi {

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using i32 = int32_t;
using i64 = int64_t;
using usize = size_t;

inline constexpr u32 kInvalidIndex32 = 0xFFFFFFFFu;
inline constexpr u32 kMaxFramesInFlight = 3;
inline constexpr u32 kDefaultMaxBindGroups = 4;
inline constexpr u32 kDefaultMaxBindingsPerBindGroup = 16;
inline constexpr u32 kDefaultMaxColorAttachments = 4;
inline constexpr u32 kDefaultMaxVertexBuffers = 8;
inline constexpr u32 kDefaultMaxVertexAttributes = 16;
inline constexpr u32 kDefaultMaxSampledTexturesPerStage = 8;
inline constexpr u32 kDefaultUploadRingBytes = 4u * 1024u * 1024u;
inline constexpr u32 kCommandRecordAlignment = 64u;

// Driver text is owned by the current device. Missing fields disable disk hits.
struct ShaderCacheIdentity {
    u32 vendorId = 0u;
    u32 deviceId = 0u;
    StringView driverVersion{};

    [[nodiscard]] bool IsAvailable() const noexcept {
        return vendorId != 0u && deviceId != 0u && !driverVersion.IsEmpty() &&
               driverVersion != StringView("0") && driverVersion != StringView("0.0.0") &&
               driverVersion != StringView("0.0.0.0");
    }
};

enum class BackendType : u8 {
    Auto = 0,
    Null = 1,
    WebGL2 = 2,
    Vulkan = 3,
    D3D12 = 4,
    Metal = 5,
    WebGPU = 6,
};

// A backend number identifies an encoding family, not the full deployment profile.
// In particular, Android GLES3 and WebGL2 both use value 2 for ESSL.
enum class GraphicsProfile : u8 {
    Invalid,
    WebWebGL2,
    AndroidGLES3,
    AndroidVulkan,
    WindowsD3D12,
    IosMetal,
};

// One stage's offline Metal binding. This is a value, not a serialized record.
struct MetalBindingRemap {
    u32 group = 0;
    u32 binding = 0;
    u32 element = 0;
    u32 kind = 0; // 1 buffer, 2 texture, 3 sampler
    u32 index = 0;
};

// Only resolved package identities are legal here. CLI defaults belong to the exporter.
[[nodiscard]] inline GraphicsProfile ResolveGraphicsProfile(StringView target, StringView backend) noexcept {
    if (target == StringView("web") && backend == StringView("WebGL2")) {
        return GraphicsProfile::WebWebGL2;
    }
    if (target == StringView("android")) {
        if (backend == StringView("GLES3")) {
            return GraphicsProfile::AndroidGLES3;
        }
        if (backend == StringView("Vulkan")) {
            return GraphicsProfile::AndroidVulkan;
        }
    }
    if (target == StringView("windows") && backend == StringView("D3D12")) {
        return GraphicsProfile::WindowsD3D12;
    }
    if (target == StringView("ios") && backend == StringView("Metal")) {
        return GraphicsProfile::IosMetal;
    }
    return GraphicsProfile::Invalid;
}

[[nodiscard]] constexpr BackendType GraphicsBackend(GraphicsProfile profile) noexcept {
    switch (profile) {
        case GraphicsProfile::WebWebGL2:
        case GraphicsProfile::AndroidGLES3: return BackendType::WebGL2;
        case GraphicsProfile::AndroidVulkan: return BackendType::Vulkan;
        case GraphicsProfile::WindowsD3D12: return BackendType::D3D12;
        case GraphicsProfile::IosMetal: return BackendType::Metal;
        case GraphicsProfile::Invalid: break;
    }
    return BackendType::Auto;
}

[[nodiscard]] inline const char* BackendTypeName(BackendType type) noexcept {
    switch (type) {
        case BackendType::Auto: return "Auto";
        case BackendType::Null: return "Null";
        case BackendType::WebGL2: return "WebGL2";
        case BackendType::Vulkan: return "Vulkan";
        case BackendType::D3D12: return "D3D12";
        case BackendType::Metal: return "Metal";
        case BackendType::WebGPU: return "WebGPU";
    }
    return "Unknown";
}

enum class DeviceTier : u8 {
    Tier0 = 0,
    Tier1 = 1,
    Tier2 = 2,
    Tier3 = 3,
};

[[nodiscard]] inline const char* DeviceTierName(DeviceTier tier) noexcept {
    switch (tier) {
        case DeviceTier::Tier0: return "Tier0";
        case DeviceTier::Tier1: return "Tier1";
        case DeviceTier::Tier2: return "Tier2";
        case DeviceTier::Tier3: return "Tier3";
    }
    return "Unknown";
}

enum class Feature : u64 {
    None = 0,
    Compute = UINT64_C(1) << 0,
    StorageBuffer = UINT64_C(1) << 1,
    StorageTexture = UINT64_C(1) << 2,
    PushConstants = UINT64_C(1) << 3,
    BaseVertexFirstInst = UINT64_C(1) << 4,
    TimestampQuery = UINT64_C(1) << 5,
    OcclusionQuery = UINT64_C(1) << 6,
    PipelineStatistics = UINT64_C(1) << 7,
    TextureCompressionBC = UINT64_C(1) << 8,
    TextureCompressionETC2 = UINT64_C(1) << 9,
    TextureCompressionASTC = UINT64_C(1) << 10,
    ShaderFloat16 = UINT64_C(1) << 11,
    Bindless = UINT64_C(1) << 12,
    MultiDrawIndirect = UINT64_C(1) << 13,
    IndirectDrawCount = UINT64_C(1) << 14,
    AsyncCompute = UINT64_C(1) << 15,
    DedicatedTransferQueue = UINT64_C(1) << 16,
    ResourceAliasing = UINT64_C(1) << 17,
    Subgroup = UINT64_C(1) << 18,
    MeshShader = UINT64_C(1) << 19,
    RayTracing = UINT64_C(1) << 20,
    RayQuery = UINT64_C(1) << 21,
    VariableRateShading = UINT64_C(1) << 22,
};

[[nodiscard]] constexpr Feature operator|(Feature a, Feature b) noexcept {
    return static_cast<Feature>(static_cast<u64>(a) | static_cast<u64>(b));
}
[[nodiscard]] constexpr Feature operator&(Feature a, Feature b) noexcept {
    return static_cast<Feature>(static_cast<u64>(a) & static_cast<u64>(b));
}
[[nodiscard]] constexpr Feature& operator|=(Feature& a, Feature b) noexcept {
    a = a | b;
    return a;
}
[[nodiscard]] constexpr bool HasFeature(Feature set, Feature bit) noexcept {
    return (static_cast<u64>(set) & static_cast<u64>(bit)) != 0;
}
[[nodiscard]] const char* FeatureName(Feature feature) noexcept;
[[nodiscard]] u32 AppendFeatureNames(Feature set, const char** outNames, u32 capacity) noexcept;

struct Limits {
    u32 maxTextureDimension2D = 4096;
    u32 maxTextureDimension3D = 256;
    u32 maxTextureArrayLayers = 256;
    u32 maxBindGroups = kDefaultMaxBindGroups;
    u32 maxBindingsPerBindGroup = kDefaultMaxBindingsPerBindGroup;
    u32 maxSampledTexturesPerShaderStage = kDefaultMaxSampledTexturesPerStage;
    u32 maxColorAttachments = kDefaultMaxColorAttachments;
    u32 maxVertexBuffers = kDefaultMaxVertexBuffers;
    u32 maxVertexAttributes = kDefaultMaxVertexAttributes;
    u64 maxBufferSize = UINT64_C(256) * 1024u * 1024u;
    u64 maxUniformBufferBindingSize = 16384;
    u64 maxStorageBufferBindingSize = 0;
    u32 minUniformBufferOffsetAlignment = 256;
    u32 minStorageBufferOffsetAlignment = 256;
    u32 maxComputeWorkgroupSizeX = 0;
    u32 maxComputeWorkgroupSizeY = 0;
    u32 maxComputeWorkgroupSizeZ = 0;
    u32 maxPushConstantSize = 0;
    u32 maxBindlessResources = 0;
    // Per-stage texture unit limits and vertex/readback capability metadata.
    // When hasPerStageTextureUnitLimits is true, 0 means the stage truly has
    // zero texture units (never masked behind maxSampledTexturesPerShaderStage).
    u32 maxVertexTextureImageUnits = 0;
    u32 maxFragmentTextureImageUnits = 0;
    u32 maxCombinedTextureImageUnits = 0;
    u32 maxVertexBufferStride = 4096u;
    u64 maxVertexBufferOffset = 0xFFFFFFFFull;
    u32 readbackRowAlignment = 1u;
    u32 readbackOffsetAlignment = 1u;
    bool hasPerStageTextureUnitLimits = false;
    bool supportsIntegerVertexAttributes = true;
    bool supportsInstancedStepRate = true;
    bool supportsVertexBufferOffset = true;
    bool supportsAsyncReadback = false;
    bool supportsDrawIndexedIndirect = false;
    bool isLiveHardwareReport = false;
};

[[nodiscard]] constexpr u32 EffectiveVertexTextureUnits(const Limits& limits) noexcept {
    return limits.hasPerStageTextureUnitLimits ? limits.maxVertexTextureImageUnits
                                               : limits.maxSampledTexturesPerShaderStage;
}

[[nodiscard]] constexpr u32 EffectiveFragmentTextureUnits(const Limits& limits) noexcept {
    return limits.hasPerStageTextureUnitLimits ? limits.maxFragmentTextureImageUnits
                                               : limits.maxSampledTexturesPerShaderStage;
}

[[nodiscard]] constexpr u32 EffectiveCombinedTextureUnits(const Limits& limits) noexcept {
    if (limits.hasPerStageTextureUnitLimits) {
        return limits.maxCombinedTextureImageUnits;
    }
    const u64 doubled = static_cast<u64>(limits.maxSampledTexturesPerShaderStage) * 2u;
    return doubled > static_cast<u64>(UINT32_MAX) ? UINT32_MAX : static_cast<u32>(doubled);
}

struct BufferValidRange {
    u64 offset = 0;
    u64 size = 0;
};

struct TextureStageCapabilities {
    u32 maxVertexTextureUnits = 0;
    u32 maxFragmentTextureUnits = 0;
    u32 maxCombinedTextureUnits = 0;
    bool hasPerStageLimits = false;
};

struct VertexInputCapabilities {
    u32 maxVertexBuffers = 0;
    u32 maxVertexAttributes = 0;
    u32 maxVertexBufferStride = 0;
    u64 maxVertexBufferOffset = 0;
    bool supportsIntegerAttributes = false;
    bool supportsInstancedStepRate = false;
    bool supportsVertexBufferOffset = false;
};

struct SampleableFormatSupport {
    bool rgba8Unorm = false;
    bool rgba8UnormSrgb = false;
    bool r8Unorm = false;
    bool r32Float = false;
    bool r32FloatLinearFilter = false;
    bool rgba16Float = false;
    bool d24UnormS8Uint = false;
    bool d32Float = false;
};

struct ReadbackCapabilities {
    u32 rowAlignment = 1u;
    u32 offsetAlignment = 1u;
    bool supportsAsyncReadback = false;
};

struct GraphicsCapabilityReport {
    BackendType backend = BackendType::Null;
    DeviceTier tier = DeviceTier::Tier0;
    bool isLiveHardwareReport = false;
    TextureStageCapabilities textureStages{};
    VertexInputCapabilities vertexInput{};
    SampleableFormatSupport formats{};
    ReadbackCapabilities readback{};
    bool supportsDrawIndexedIndirect = false;
};

struct AnalyticDualStreamRequirement {
    u32 minVertexTextureUnits = 1u;
    u32 minFragmentTextureUnits = 1u;
    u32 minCombinedTextureUnits = 2u;
    u32 minVertexBuffers = 2u;
    u32 minVertexAttributes = 10u;
    u32 minVertexBufferStride = 64u;
    u64 minVertexBufferOffset = 64u;
    bool requireIntegerVertexAttributes = true;
    bool requireInstancedStepRate = true;
    bool requireR32FloatSampleable = true;
    bool requireRgba8Sampleable = true;
};

enum AnalyticDualStreamMissingBits : u32 {
    kMissingVertexTextureUnits = 1u << 0,
    kMissingFragmentTextureUnits = 1u << 1,
    kMissingCombinedTextureUnits = 1u << 2,
    kMissingVertexBuffers = 1u << 3,
    kMissingVertexAttributes = 1u << 4,
    kMissingVertexBufferStride = 1u << 5,
    kMissingVertexBufferOffset = 1u << 6,
    kMissingIntegerVertexAttributes = 1u << 7,
    kMissingInstancedStepRate = 1u << 8,
    kMissingR32FloatSampleable = 1u << 9,
    kMissingRgba8Sampleable = 1u << 10,
};

struct AnalyticDualStreamCheckResult {
    bool supported = false;
    u32 missingMask = 0;
};

[[nodiscard]] AnalyticDualStreamCheckResult CheckAnalyticDualStreamCapabilities(
        const GraphicsCapabilityReport& report,
        const AnalyticDualStreamRequirement& req = AnalyticDualStreamRequirement{}) noexcept;

enum class DrawDispatchKind : u8 {
    SkipZero = 0,
    NonInstanced = 1,
    Instanced = 2,
};

[[nodiscard]] constexpr DrawDispatchKind SelectDrawDispatchByLayout(bool layoutHasPerInstanceSlot, u32 elementCount,
                                                                    u32 instanceCount) noexcept {
    if (elementCount == 0u || instanceCount == 0u) {
        return DrawDispatchKind::SkipZero;
    }
    return (layoutHasPerInstanceSlot || instanceCount > 1u) ? DrawDispatchKind::Instanced
                                                            : DrawDispatchKind::NonInstanced;
}

struct Rect2U {
    u32 x0 = 0;
    u32 y0 = 0;
    u32 x1 = 0;
    u32 y1 = 0;
};

[[nodiscard]] bool IsRectCoveredByUnion2D(Span<const Rect2U> regions, Rect2U target) noexcept;

#if defined(__clang__) || defined(__GNUC__)
#define NOVA_RHI_COLD_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_RHI_COLD_NOINLINE __declspec(noinline)
#else
#define NOVA_RHI_COLD_NOINLINE
#endif

[[nodiscard]] NOVA_RHI_COLD_NOINLINE Error MakeRhiShippingError(ErrorCode code, u32 position = 0) noexcept;

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
#define NOVA_RHI_MAKE_ERROR(code, domain, msg, pos) ::nova::rhi::MakeRhiShippingError((code), (pos))
#else
#define NOVA_RHI_MAKE_ERROR(code, domain, msg, pos) \
    ::nova::Error{(code), ::nova::StringView(domain), ::nova::StringView(msg), (pos)}
#endif

// Explicit availability: an unsupported/unknown capability is reported as
// Unavailable, never silently confused with a supported zero limit.
enum class CapabilityStatus : u8 {
    Supported = 0,
    Unsupported,
    Unavailable,
};

struct FormatCapabilities {
    CapabilityStatus status = CapabilityStatus::Unsupported;
    bool sampled = false;
    bool linearFilter = false;
    bool renderAttachment = false;
    bool blendable = false;
    bool storage = false;
    bool copySrc = false;
    bool copyDst = false;
    bool vertex = false;
    u8 msaaSampleMask = 0;
};

struct AdapterDescriptor {
    BackendType backend = BackendType::Auto;
    DeviceTier tier = DeviceTier::Tier0;
    Feature features = Feature::None;
    Limits limits{};
};

struct DeviceRequirements {
    BackendType backend = BackendType::Auto;
    Feature requiredFeatures = Feature::None;
    Feature optionalFeatures = Feature::None;
    Limits requiredLimits{};
    bool checkLimits = true;
};

struct RequirementMismatch {
    bool backendMismatch = false;
    BackendType requestedBackend = BackendType::Auto;
    BackendType actualBackend = BackendType::Auto;
    Feature missingFeatures = Feature::None;
    Feature missingOptionalFeatures = Feature::None;
    u32 failedLimitCount = 0;
    FixedArray<const char*, 12> failedLimitFields{};
    FixedArray<u64, 12> failedLimitRequested{};
    FixedArray<u64, 12> failedLimitActual{};
};

struct RequirementReport {
    bool satisfied = true;
    RequirementMismatch mismatch{};
};

enum class BufferUsage : u32 {
    None = 0,
    CopySrc = 1u << 0,
    CopyDst = 1u << 1,
    Vertex = 1u << 2,
    Index = 1u << 3,
    Uniform = 1u << 4,
    Storage = 1u << 5,
    Indirect = 1u << 6,
    MapRead = 1u << 7,
    MapWrite = 1u << 8,
    AccelerationStructure = 1u << 9,
};

[[nodiscard]] constexpr BufferUsage operator|(BufferUsage a, BufferUsage b) noexcept {
    return static_cast<BufferUsage>(static_cast<u32>(a) | static_cast<u32>(b));
}
[[nodiscard]] constexpr BufferUsage operator&(BufferUsage a, BufferUsage b) noexcept {
    return static_cast<BufferUsage>(static_cast<u32>(a) & static_cast<u32>(b));
}
[[nodiscard]] constexpr bool HasUsage(BufferUsage set, BufferUsage bit) noexcept {
    return (static_cast<u32>(set) & static_cast<u32>(bit)) != 0;
}

enum class TextureUsage : u32 {
    None = 0,
    Sampled = 1u << 0,
    ColorAttachment = 1u << 1,
    DepthStencilAttachment = 1u << 2,
    Storage = 1u << 3,
    CopySrc = 1u << 4,
    CopyDst = 1u << 5,
    Present = 1u << 6,
};

[[nodiscard]] constexpr TextureUsage operator|(TextureUsage a, TextureUsage b) noexcept {
    return static_cast<TextureUsage>(static_cast<u32>(a) | static_cast<u32>(b));
}
[[nodiscard]] constexpr TextureUsage operator&(TextureUsage a, TextureUsage b) noexcept {
    return static_cast<TextureUsage>(static_cast<u32>(a) & static_cast<u32>(b));
}
[[nodiscard]] constexpr bool HasUsage(TextureUsage set, TextureUsage bit) noexcept {
    return (static_cast<u32>(set) & static_cast<u32>(bit)) != 0;
}

enum class ShaderStage : u32 {
    None = 0,
    Vertex = 1u << 0,
    Fragment = 1u << 1,
    Compute = 1u << 2,
};

[[nodiscard]] constexpr ShaderStage operator|(ShaderStage a, ShaderStage b) noexcept {
    return static_cast<ShaderStage>(static_cast<u32>(a) | static_cast<u32>(b));
}
[[nodiscard]] constexpr bool HasStage(ShaderStage set, ShaderStage bit) noexcept {
    return (static_cast<u32>(set) & static_cast<u32>(bit)) != 0;
}

enum class MemoryType : u8 {
    Auto = 0,
    GPUOnly,
    CPUToGPU,
    GPUToCPU,
};

[[nodiscard]] inline const char* MemoryTypeName(MemoryType type) noexcept {
    switch (type) {
        case MemoryType::Auto: return "Auto";
        case MemoryType::GPUOnly: return "GPUOnly";
        case MemoryType::CPUToGPU: return "CPUToGPU";
        case MemoryType::GPUToCPU: return "GPUToCPU";
    }
    return "Unknown";
}

struct Extent2D {
    u32 width = 1;
    u32 height = 1;
};

struct Extent3D {
    u32 width = 1;
    u32 height = 1;
    u32 depth = 1;
};

struct Origin3D {
    u32 x = 0;
    u32 y = 0;
    u32 z = 0;
};

// RHI viewport uses top-left origin and [0, 1] NDC depth.
struct ViewportRect {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    float minDepth = 0.0f;
    float maxDepth = 1.0f;
};

struct Rect2D {
    i32 x = 0;
    i32 y = 0;
    u32 width = 0;
    u32 height = 0;
};

struct ColorF {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    float a = 1.0f;
};

enum class Format : u16 {
    Undefined = 0,
    R8Unorm,
    RG8Unorm,
    RGBA8Unorm,
    RGBA8Srgb,
    BGRA8Unorm,
    BGRA8Srgb,
    R16Float,
    RG16Float,
    RGBA16Float,
    R32Float,
    R32Uint,
    RGB10A2Unorm,
    RG11B10Float,
    D16Unorm,
    D24UnormS8Uint,
    D32Float,
    BC1RGBAUnorm,
    BC2RGBAUnorm,
    BC3RGBAUnorm,
    BC4RUnorm,
    BC5RGUnorm,
    BC6HRGBUfloat,
    BC7RGBAUnorm,
    ETC2RGB8Unorm,
    ETC2RGBA8Unorm,
    ASTC4x4Unorm,
};

enum class LoadOp : u8 {
    Load = 0,
    Clear,
    Discard,
};

enum class StoreOp : u8 {
    Store = 0,
    Discard,
};

enum class IndexFormat : u8 {
    Uint16 = 0,
    Uint32,
};

enum class FilterMode : u8 {
    Nearest = 0,
    Linear,
};

enum class AddressMode : u8 {
    ClampToEdge = 0,
    Repeat,
    MirrorRepeat,
};

enum class CompareOp : u8 {
    Never = 0,
    Less,
    Equal,
    LessEqual,
    Greater,
    NotEqual,
    GreaterEqual,
    Always,
};

enum class PrimitiveTopology : u8 {
    TriangleList = 0,
    TriangleStrip,
    LineList,
    PointList,
};

enum class CullMode : u8 {
    None = 0,
    Front,
    Back,
};

enum class FrontFace : u8 {
    CounterClockwise = 0,
    Clockwise,
};

enum class TextureDimension : u8 {
    Dim1D = 1,
    Dim2D = 2,
    Dim3D = 3,
};

enum class TextureAspect : u8 {
    Color = 0,
    Depth,
    Stencil,
    All,
};

enum class TextureViewType : u8 {
    Default = 0,
    D1,
    D2,
    D2Array,
    Cube,
    CubeArray,
    D3,
};

struct SubresourceRange {
    TextureAspect aspect = TextureAspect::Color;
    u32 baseMipLevel = 0;
    u32 mipLevelCount = 1;
    u32 baseArrayLayer = 0;
    u32 layerCount = 1;
};

enum class AttachmentType : u8 {
    Color = 0,
    DepthStencil,
};

struct CommandEncoderDescriptor {
    StringView label;
    usize arenaCapacityBytes = 64u * 1024u;
    u32 commandLimit = 4096;
};

namespace detail {

class RawPodVec {
public:
    RawPodVec() noexcept = default;
    explicit RawPodVec(AllocatorContext allocator) noexcept : m_allocator(allocator) {}

    void Clear() noexcept { m_size = 0; }
    void PopBack() noexcept {
        if (m_size > 0u) {
            --m_size;
        }
    }
    void Reset(size_t elemSize, size_t alignment) noexcept;
    [[nodiscard]] bool Reserve(size_t newCapacity, size_t elemSize, size_t alignment) noexcept;
    [[nodiscard]] bool TryPushBack(const void* elem, size_t elemSize) noexcept;
    [[nodiscard]] bool AssignCopy(const void* source, size_t count, size_t elemSize, size_t alignment) noexcept;
    void MoveFrom(RawPodVec& other, size_t elemSize, size_t alignment) noexcept;

    [[nodiscard]] AllocatorContext GetAllocator() const noexcept { return m_allocator; }
    [[nodiscard]] size_t Size() const noexcept { return m_size; }
    [[nodiscard]] size_t Capacity() const noexcept { return m_capacity; }
    [[nodiscard]] bool IsEmpty() const noexcept { return m_size == 0u; }
    [[nodiscard]] void* Data() noexcept { return m_data; }
    [[nodiscard]] const void* Data() const noexcept { return m_data; }

private:
    AllocatorContext m_allocator{};
    void* m_data = nullptr;
    size_t m_size = 0;
    size_t m_capacity = 0;
};

template <typename T>
class PodVec {
    static_assert(std::is_trivially_copyable_v<T>, "PodVec requires a trivially copyable type");

public:
    PodVec() noexcept = default;
    explicit PodVec(AllocatorContext allocator) noexcept : m_raw(allocator) {}
    ~PodVec() { Reset(); }

    PodVec(const PodVec&) = delete;
    PodVec& operator=(const PodVec&) = delete;

    PodVec(PodVec&& other) noexcept { m_raw.MoveFrom(other.m_raw, sizeof(T), alignof(T)); }

    PodVec& operator=(PodVec&& other) noexcept {
        if (this != &other) {
            m_raw.MoveFrom(other.m_raw, sizeof(T), alignof(T));
        }
        return *this;
    }

    void Clear() noexcept { m_raw.Clear(); }
    void PopBack() noexcept { m_raw.PopBack(); }
    void Reset() noexcept { m_raw.Reset(sizeof(T), alignof(T)); }
    [[nodiscard]] bool Reserve(size_t newCapacity) noexcept {
        return m_raw.Reserve(newCapacity, sizeof(T), alignof(T));
    }
    [[nodiscard]] bool TryPushBack(const T& value) noexcept { return m_raw.TryPushBack(&value, sizeof(T)); }
    [[nodiscard]] bool AssignCopy(const T* source, size_t count) noexcept {
        return m_raw.AssignCopy(source, count, sizeof(T), alignof(T));
    }

    [[nodiscard]] AllocatorContext GetAllocator() const noexcept { return m_raw.GetAllocator(); }
    [[nodiscard]] size_t Size() const noexcept { return m_raw.Size(); }
    [[nodiscard]] size_t Capacity() const noexcept { return m_raw.Capacity(); }
    [[nodiscard]] bool IsEmpty() const noexcept { return m_raw.IsEmpty(); }
    [[nodiscard]] T* Data() noexcept { return static_cast<T*>(m_raw.Data()); }
    [[nodiscard]] const T* Data() const noexcept { return static_cast<const T*>(m_raw.Data()); }
    [[nodiscard]] T* TryGet(size_t index) noexcept { return index < Size() ? Data() + index : nullptr; }
    [[nodiscard]] const T* TryGet(size_t index) const noexcept { return index < Size() ? Data() + index : nullptr; }
    [[nodiscard]] Span<T> AsSpan() noexcept { return Span<T>(Data(), Size()); }
    [[nodiscard]] Span<const T> AsSpan() const noexcept { return Span<const T>(Data(), Size()); }

private:
    RawPodVec m_raw;
};

} // namespace detail

} // namespace nova::rhi
