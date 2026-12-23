#include "metal_device.hpp"
#include "metal_contract.hpp"
#include "metal_compute_draw.hpp"
#include "commands/command_encoder.hpp"

#import <CommonCrypto/CommonDigest.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CABase.h>
#include <atomic>

#if !TARGET_OS_IOS || TARGET_OS_SIMULATOR
#error "Metal backend requires iPhoneOS"
#endif

// Retained by the callback, never dereferences a C++ owner or a borrowed surface.
@interface NovaMetalEvent : NSObject {
@public
    std::atomic<int> state;
    std::atomic<double> shownAt;
    double gpuEnd;
    bool retired;
    uint32_t generation;
    uint32_t epoch;
    uint64_t sequence;
    int64_t error;
    bool presentation;
}
@end
@implementation NovaMetalEvent
@end

namespace nova::rhi {
namespace {

std::atomic<u32> g_metalGenerationCounter{0};

[[nodiscard]] u32 NextMetalGeneration() noexcept {
    u32 current = g_metalGenerationCounter.load(std::memory_order_relaxed);
    for (;;) {
        if (current == UINT32_MAX) {
            return 0u;
        }
        const u32 next = current + 1u;
        if (g_metalGenerationCounter.compare_exchange_weak(current, next, std::memory_order_relaxed)) {
            return next;
        }
    }
}

[[nodiscard]] metal::DeviceProbe ProbeMetalDevice(id<MTLDevice> device) noexcept {
    metal::DeviceProbe probe{};
    probe.featureSetTableRevision = metal::kMetalFeatureSetTableRevision;
    if (!device) {
        probe.hasDevice = false;
        probe.familyQueryOrigin = metal::ValueOrigin::QueryFailed;
        return probe;
    }
    probe.hasDevice = true;
    if (@available(iOS 15.0, *)) {
        const NSOperatingSystemVersion os = NSProcessInfo.processInfo.operatingSystemVersion;
        probe.osApiAvailable = true;
        probe.iosMajor = os.majorVersion > 0 ? static_cast<u32>(os.majorVersion) : 0u;
        probe.iosMinor = os.minorVersion > 0 ? static_cast<u32>(os.minorVersion) : 0u;

        metal::AppleGpuFamily family = metal::AppleGpuFamily::Unknown;
#if defined(__IPHONE_17_0)
        if (@available(iOS 17.0, *)) {
            if ([device supportsFamily:MTLGPUFamilyApple9]) {
                family = metal::AppleGpuFamily::Apple9;
            }
        }
#endif
        if (family == metal::AppleGpuFamily::Unknown) {
            if ([device supportsFamily:MTLGPUFamilyApple8]) {
                family = metal::AppleGpuFamily::Apple8;
            } else if ([device supportsFamily:MTLGPUFamilyApple7]) {
                family = metal::AppleGpuFamily::Apple7;
            } else if ([device supportsFamily:MTLGPUFamilyApple6]) {
                family = metal::AppleGpuFamily::Apple6;
            } else if ([device supportsFamily:MTLGPUFamilyApple5]) {
                family = metal::AppleGpuFamily::Apple5;
            } else if ([device supportsFamily:MTLGPUFamilyApple4]) {
                family = metal::AppleGpuFamily::Apple4;
            } else if ([device supportsFamily:MTLGPUFamilyApple3]) {
                family = metal::AppleGpuFamily::Apple3;
            } else if ([device supportsFamily:MTLGPUFamilyApple2]) {
                family = metal::AppleGpuFamily::Apple2;
            } else if ([device supportsFamily:MTLGPUFamilyApple1]) {
                family = metal::AppleGpuFamily::Apple1;
            }
        }
        probe.highestAppleFamily = family;
        if (static_cast<u8>(family) >= static_cast<u8>(metal::kMinimumAppleGpuFamily)) {
            probe.familyQueryOrigin = metal::ValueOrigin::LiveQueried;
            u8 sampleMask = 0u;
            if ([device supportsTextureSampleCount:1]) {
                sampleMask |= metal::kSampleMask1x;
            }
            if ([device supportsTextureSampleCount:2]) {
                sampleMask |= metal::kSampleMask2x;
            }
            if ([device supportsTextureSampleCount:4]) {
                sampleMask |= metal::kSampleMask4x;
            }
            if ([device supportsTextureSampleCount:8]) {
                sampleMask |= metal::kSampleMask8x;
            }
            probe.sampleCountMask = {sampleMask, metal::ValueOrigin::LiveQueried};

            probe.maxBufferLength = {static_cast<u64>(device.maxBufferLength), metal::ValueOrigin::LiveQueried};
            const MTLSize tg = device.maxThreadsPerThreadgroup;
            probe.maxThreadsPerThreadgroupX = {static_cast<u32>(tg.width), metal::ValueOrigin::LiveQueried};
            probe.maxThreadsPerThreadgroupY = {static_cast<u32>(tg.height), metal::ValueOrigin::LiveQueried};
            probe.maxThreadsPerThreadgroupZ = {static_cast<u32>(tg.depth), metal::ValueOrigin::LiveQueried};
            probe.maxThreadgroupMemoryLength = {static_cast<u32>(device.maxThreadgroupMemoryLength),
                                                metal::ValueOrigin::LiveQueried};

            const MTLReadWriteTextureTier rwTier = device.readWriteTextureSupport;
            const u32 rwValue = rwTier == MTLReadWriteTextureTier2   ? 2u
                                : rwTier == MTLReadWriteTextureTier1 ? 1u
                                                                     : 0u;
            probe.readWriteTextureTier = {rwValue, metal::ValueOrigin::LiveQueried};

            const MTLArgumentBuffersTier argTier = device.argumentBuffersSupport;
            const u32 argValue = argTier == MTLArgumentBuffersTier2 ? 2u : 1u;
            probe.argumentBuffersTier = {argValue, metal::ValueOrigin::LiveQueried};

            const bool f32Filter = device.supports32BitFloatFiltering;
            probe.supports32BitFloatFiltering = {
                f32Filter, f32Filter ? metal::ValueOrigin::LiveQueried : metal::ValueOrigin::Unsupported};
            const bool msaa32 = device.supports32BitMSAA;
            probe.supports32BitMsaa = {
                msaa32, msaa32 ? metal::ValueOrigin::LiveQueried : metal::ValueOrigin::Unsupported};
        } else {
            probe.familyQueryOrigin = metal::ValueOrigin::Unsupported;
        }
    } else {
        probe.osApiAvailable = false;
        probe.familyQueryOrigin = metal::ValueOrigin::Unqueried;
    }
    return probe;
}

MTLPixelFormat Pixel(Format format) noexcept {
    switch (format) {
        case Format::R8Unorm:
            return MTLPixelFormatR8Unorm;
        case Format::RG8Unorm:
            return MTLPixelFormatRG8Unorm;
        case Format::RGBA8Unorm:
            return MTLPixelFormatRGBA8Unorm;
        case Format::BGRA8Unorm:
            return MTLPixelFormatBGRA8Unorm;
        case Format::RGBA8Srgb:
            return MTLPixelFormatRGBA8Unorm_sRGB;
        case Format::BGRA8Srgb:
            return MTLPixelFormatBGRA8Unorm_sRGB;
        case Format::RGBA16Float:
            return MTLPixelFormatRGBA16Float;
        case Format::R32Float:
            return MTLPixelFormatR32Float;
        case Format::D32Float:
            return MTLPixelFormatDepth32Float;
        // D24S8 is unavailable on iOS. Use greater depth precision internally,
        // without admitting direct copies in the external 4-byte layout.
        case Format::D24UnormS8Uint:
            return MTLPixelFormatDepth32Float_Stencil8;
        default:
            return MTLPixelFormatInvalid;
    }
}

struct Native {
    u64 raw = 0;
    u32 generation = 0;
    u64 cacheRevision = 0;
    id<MTLBuffer> buffer = nil;
    id<MTLTexture> texture = nil;
    id<MTLSamplerState> sampler = nil;
    id<MTLLibrary> library = nil;
    id<MTLFunction> function = nil;
    id<MTLRenderPipelineState> pipeline = nil;
    id<MTLRenderPipelineState> onscreen = nil;
    id<MTLDepthStencilState> depth = nil;
    Array<MetalBindingRemap> mapping;
    u8 digest[32]{};
};

struct Upload {
    id<MTLBuffer> source = nil;
    id<MTLBuffer> destination = nil;
    u64 offset = 0;
};

struct Flight {
    NovaMetalEvent* event = nil;
    id<MTLCommandBuffer> command = nil;
};

constexpr u32 kFlightCount = 64;
constexpr usize kTables = static_cast<usize>(ResourceKind::RenderPipeline) + 1;

} // namespace

struct MetalDevice::Impl {
    explicit Impl(AllocatorContext allocator) noexcept : uploads(allocator) {
        for (Array<Native>& table : tables) {
            table = Array<Native>(allocator);
        }
    }

    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    id<MTLComputePipelineState> compute = nil;
    id<MTLRenderPipelineState> computeDraw = nil;
    id<MTLBuffer> quadIndices = nil;
    CommandEncoder computeEncoder;
    CommandBuffer computeStream;
    CAMetalLayer* layer = nil;
    ISurface* surface = nullptr;
    MetalDiagnostics* diagnostics = nullptr;
    metal::DeviceSession session{};

    Array<Native> tables[kTables];
    Array<Upload> uploads;
    Flight flights[kFlightCount]{};
    NovaMetalEvent* firstPresentation = nil;
    u32 head = 0;
    u32 count = 0;
    SwapchainHandle chain{};
    SwapchainImage acquired{};
    id<CAMetalDrawable> drawable = nil;
    u64 written = 0;
    bool creatingImages = false;

    void ResetPresentation() noexcept {
        firstPresentation = nil;
        diagnostics->firstSubmittedAt = 0;
        diagnostics->firstGpuEnd = 0;
        diagnostics->firstDisplayedAt = 0;
        diagnostics->firstSkipped = false;
    }

    Native* Find(ResourceKind kind, u64 raw) noexcept {
        if (!raw || static_cast<usize>(kind) >= kTables) {
            return nullptr;
        }
        Native* object = tables[static_cast<usize>(kind)].TryGet(raw & kHandleIndexMask);
        return object && object->raw == raw ? object : nullptr;
    }

    void DropImage(MetalDevice& owner) noexcept {
        if (drawable) {
            Native* texture = Find(ResourceKind::Texture, acquired.texture.value);
            if (texture) {
                texture->texture = nil;
            }
            ErrorCode code{};
            SwapchainRecord* record = owner.m_swapchains.Find(chain, code);
            if (record) {
                record->acquired = false;
            }
            acquired = {};
            drawable = nil;
            written = 0;
        }
    }

    void Commit(id<MTLCommandBuffer> command, NovaMetalEvent* event, SubmissionToken token, bool present) {
        event->generation = session.generation;
        event->epoch = token.epoch;
        event->sequence = token.value;
        event->presentation = present;
        event->state.store(0, std::memory_order_relaxed);
        flights[(head + count) % kFlightCount] = {event, command};
        ++count;
        [command addCompletedHandler:^(id<MTLCommandBuffer> completed) {
          event->error = completed.error.code;
          if (event->presentation) {
              event->gpuEnd = completed.GPUEndTime;
          }
          event->state.store(completed.status == MTLCommandBufferStatusCompleted ? 1 : -1, std::memory_order_release);
        }];
        if (present) {
            if (!firstPresentation) {
                firstPresentation = event;
                event->shownAt.store(-1.0, std::memory_order_relaxed);
                [drawable addPresentedHandler:^(id<MTLDrawable> shown) {
                  event->shownAt.store(shown.presentedTime, std::memory_order_release);
                }];
                diagnostics->firstSubmittedAt = CACurrentMediaTime();
            }
            [command presentDrawable:drawable];
        }
        [command commit];
    }

    [[nodiscard]] bool Pipeline(MetalDevice& owner, Native& native, const RenderPipelineInfo& info);
    // nil command is a zero-write pass with the same resource and opcode checks.
    [[nodiscard]] bool Encode(const MetalDevice& owner, const CommandBuffer& commands, id<MTLCommandBuffer> command,
                              bool& touchesImage);
};

MetalDevice::MetalDevice(AllocatorContext allocator) noexcept
    : DeviceBase(allocator, metal::UnopenedMetalCaps(), DeviceDesc{}) {}

MetalDevice::~MetalDevice() {
    if (m_impl) {
        (void)WaitIdle();
        m_impl->DropImage(*this);
        m_impl->session.MarkLost();
        EnqueueAllDeferredForTeardown();
        m_impl->~Impl();
        m_allocator.DeallocateRaw(m_impl, sizeof(Impl), alignof(Impl));
        m_impl = nullptr;
    }
    m_caps = metal::UnopenedMetalCaps();
}

Result<void> MetalDevice::Open(void* nativeLayer, ISurface& surface, MetalDiagnostics& diagnostics) {
    CAMetalLayer* layer = (__bridge CAMetalLayer*)nativeLayer;
    if (!m_initialized || (m_impl && !IsLost()) || !layer || layer.pixelFormat != MTLPixelFormatBGRA8Unorm ||
        surface.PreferredFormat() != Format::RGBA8Unorm || ![NSThread isMainThread]) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "Metal layer or device state"));
    }
    if (m_impl && IsLost()) {
        // Rebuild / renegotiation after device loss: drop old resources, invalidate
        // old caches/callbacks/tokens, and move DeviceBase to a fresh device epoch.
        m_impl->DropImage(*this);
        m_impl->session.MarkLost();
        EnqueueAllDeferredForTeardown();
        m_impl->~Impl();
        m_allocator.DeallocateRaw(m_impl, sizeof(Impl), alignof(Impl));
        m_impl = nullptr;
        m_caps = metal::UnopenedMetalCaps();
        m_epochRestore.Begin(AllocateNextDeviceEpoch());
    }
    const ErrorCode restore = m_epochRestore.Resume([this](u32 epoch) noexcept {
        return ResetResourceTablesForNewEpoch(epoch);
    });
    if (restore != ErrorCode::Ok) {
        m_lostReason = restore;
        return Result<void>::Failure(MakeError(restore, restore == ErrorCode::OutOfCapacity
                                                           ? "Metal device epoch exhausted"
                                                           : "Metal resource table rebuild"));
    }
    if (IsLost()) m_lostReason = ErrorCode::DeviceLost;
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    const metal::DeviceProbe probe = ProbeMetalDevice(device);
    const u32 nextGeneration = NextMetalGeneration();
    metal::DeviceSession session{};
    if (nextGeneration == 0u || !session.Open(probe, metal::EnginePolicy{}, GetEpoch(), nextGeneration)) {
        m_caps = session.caps.effectiveCaps;
        const ErrorCode code =
            session.caps.failureCode == ErrorCode::Ok ? ErrorCode::UnsupportedPlatform : session.caps.failureCode;
        const char* reason =
            session.caps.firstFailureField ? session.caps.firstFailureField : "Metal capability admission";
        return Result<void>::Failure(MakeError(code, reason));
    }
    id<MTLCommandQueue> queue = [device newCommandQueue];
    void* storage = queue ? m_allocator.AllocateRaw(sizeof(Impl), alignof(Impl)) : nullptr;
    if (!storage) {
        m_caps = metal::UnopenedMetalCaps();
        return Result<void>::Failure(MakeError(ErrorCode::OutOfMemory, "Metal command queue"));
    }
    m_impl = new (storage) Impl(m_allocator);
    m_impl->session = session;
    m_caps = m_impl->session.caps.effectiveCaps;
    m_lost = false;
    m_lostReason = ErrorCode::Ok;
    layer.device = device;
    layer.framebufferOnly = YES;
    m_impl->device = device;
    m_impl->queue = queue;
    m_impl->surface = &surface;
    m_impl->layer = layer;
    diagnostics = {};
    m_impl->diagnostics = &diagnostics;
    return Result<void>::Success();
}

FormatCapabilities MetalDevice::GetFormatCapabilities(Format format) const noexcept {
    if (!m_impl || !m_impl->session.active || IsLost()) {
        FormatCapabilities unavailable{};
        unavailable.status = CapabilityStatus::Unavailable;
        return unavailable;
    }
    return metal::ToPublicFormatCapabilities(metal::QueryFormat(m_impl->session.caps, format));
}

template <class H, class Build> Result<H> MetalDevice::Materialize(ResourceKind kind, Result<H> result, Build build) {
    if (result.IsErr()) {
        return result;
    }
    const H handle = result.Value();
    if (m_impl) {
        Array<Native>& table = m_impl->tables[static_cast<usize>(kind)];
        Native* object = metal::EnsureSlot(table, handle.Index());
        if (!object) {
            DiscardUnpublished(handle);
            return Result<H>::Failure(MakeError(ErrorCode::OutOfMemory, "Metal object table"));
        }
        if (object->raw == handle.value) {
            return result; // Shared sampler.
        }
        if (object->raw == 0) {
            object->raw = handle.value;
            if (build(*object)) {
                return result;
            }
        }
    }
    DiscardUnpublished(handle);
    return Result<H>::Failure(
        MakeError(ErrorCode::IncompatibleContent, "Metal resource materialization", static_cast<u32>(kind)));
}

void MetalDevice::OnBackendRetire(ResourceKind kind, u64 raw, u64 idValue, SubmissionToken) noexcept {
    // Metal command buffers retain their resources until completion. Detach now
    // so a reused generation cannot shadow the old slot during deferred release.
    OnBackendDestroy(kind, raw, idValue);
}

void MetalDevice::OnBackendDestroy(ResourceKind kind, u64 raw, u64) noexcept {
    Native* object = m_impl ? m_impl->Find(kind, raw) : nullptr;
    if (object) {
        *object = Native{};
    }
}

Result<BufferHandle> MetalDevice::CreateBuffer(const BufferDesc& desc) {
    if (!m_impl || !m_impl->session.active || IsLost()) {
        return Result<BufferHandle>::Failure(
            MakeError(IsLost() ? ErrorCode::DeviceLost : ErrorCode::InvalidState, "Metal device unavailable"));
    }
    const char* reason = nullptr;
    const ErrorCode check = metal::ValidateBufferDescForMetal(m_impl->session.caps, desc, &reason);
    if (check != ErrorCode::Ok) {
        return Result<BufferHandle>::Failure(MakeError(check, reason ? reason : "Metal buffer rejected"));
    }
    return Materialize(ResourceKind::Buffer, DeviceBase::CreateBuffer(desc), [this](Native& object) {
        const NormalizedBufferDesc normalized = GetBufferDesc(BufferHandle(object.raw)).Value();
        object.generation = m_impl->session.generation;
        object.cacheRevision = m_impl->session.cacheRevision;
        object.buffer = [m_impl->device newBufferWithLength:normalized.size options:MTLResourceStorageModePrivate];
        return object.buffer != nil;
    });
}

Result<TextureHandle> MetalDevice::CreateTexture(const TextureDesc& desc) {
    if (!m_impl || !m_impl->session.active || IsLost()) {
        return Result<TextureHandle>::Failure(
            MakeError(IsLost() ? ErrorCode::DeviceLost : ErrorCode::InvalidState, "Metal device unavailable"));
    }
    const char* reason = nullptr;
    const ErrorCode check =
        metal::ValidateTextureDescForMetal(m_impl->session.caps, desc, m_impl->creatingImages, &reason);
    if (check != ErrorCode::Ok) {
        return Result<TextureHandle>::Failure(MakeError(check, reason ? reason : "Metal texture usage"));
    }
    return Materialize(ResourceKind::Texture, DeviceBase::CreateTexture(desc), [this](Native& object) {
        const NormalizedTextureDesc texture = GetTextureDesc(TextureHandle(object.raw)).Value();
        object.generation = m_impl->session.generation;
        object.cacheRevision = m_impl->session.cacheRevision;
        if (HasUsage(texture.usage, TextureUsage::Present)) {
            return true; // Resolved only inside a valid drawable lease.
        }
        MTLTextureDescriptor* config = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:Pixel(texture.format)
                                                                                          width:texture.extent.width
                                                                                         height:texture.extent.height
                                                                                      mipmapped:NO];
        config.mipmapLevelCount = texture.mipLevels;
        config.storageMode = MTLStorageModePrivate;
        MTLTextureUsage usage = MTLTextureUsagePixelFormatView;
        if (HasUsage(texture.usage, TextureUsage::Sampled)) {
            usage |= MTLTextureUsageShaderRead;
        }
        if (HasUsage(texture.usage, TextureUsage::ColorAttachment) ||
            HasUsage(texture.usage, TextureUsage::DepthStencilAttachment)) {
            usage |= MTLTextureUsageRenderTarget;
        }
        config.usage = usage;
        object.texture = [m_impl->device newTextureWithDescriptor:config];
        return object.texture != nil;
    });
}

Result<TextureViewHandle> MetalDevice::CreateTextureView(TextureHandle texture, const TextureViewDesc& desc) {
    if (!m_impl || !m_impl->session.active || IsLost()) {
        return Result<TextureViewHandle>::Failure(
            MakeError(IsLost() ? ErrorCode::DeviceLost : ErrorCode::InvalidState, "Metal device unavailable"));
    }
    const auto texResult = GetTextureDesc(texture);
    if (texResult.IsErr()) {
        return Result<TextureViewHandle>::Failure(texResult.GetError());
    }
    const char* reason = nullptr;
    const bool isPresent = HasUsage(texResult.Value().usage, TextureUsage::Present);
    const ErrorCode check = metal::ValidateTextureViewDescForMetal(m_impl->session.caps, desc, isPresent,
                                                                   m_impl->creatingImages, &reason);
    if (check != ErrorCode::Ok) {
        return Result<TextureViewHandle>::Failure(MakeError(check, reason ? reason : "Metal texture view rejected"));
    }
    return Materialize(
        ResourceKind::TextureView, DeviceBase::CreateTextureView(texture, desc), [this, texture](Native& object) {
            const Native* source = m_impl->Find(ResourceKind::Texture, texture.value);
            const NormalizedTextureDesc config = GetTextureDesc(texture).Value();
            const NormalizedTextureViewDesc view = GetTextureViewDesc(TextureViewHandle(object.raw)).Value();
            if (!source || view.viewType != TextureViewType::D2 ||
                !m_impl->session.ValidateCacheEntry(source->generation, source->cacheRevision)) {
                return false;
            }
            object.generation = m_impl->session.generation;
            object.cacheRevision = m_impl->session.cacheRevision;
            if (HasUsage(config.usage, TextureUsage::Present)) {
                return m_impl->creatingImages;
            }
            object.texture = [source->texture
                newTextureViewWithPixelFormat:Pixel(config.format)
                                  textureType:MTLTextureType2D
                                       levels:NSMakeRange(view.range.baseMipLevel, view.range.mipLevelCount)
                                       slices:NSMakeRange(0, 1)];
            return object.texture != nil;
        });
}

Result<SamplerHandle> MetalDevice::CreateSampler(const SamplerDesc& desc) {
    if (!m_impl || !m_impl->session.active || IsLost()) {
        return Result<SamplerHandle>::Failure(
            MakeError(IsLost() ? ErrorCode::DeviceLost : ErrorCode::InvalidState, "Metal device unavailable"));
    }
    const char* reason = nullptr;
    const ErrorCode check = metal::ValidateSamplerDescForMetal(m_impl->session.caps, desc, &reason);
    if (check != ErrorCode::Ok) {
        return Result<SamplerHandle>::Failure(MakeError(check, reason ? reason : "Metal sampler rejected"));
    }
    return Materialize(ResourceKind::Sampler, DeviceBase::CreateSampler(desc), [this, &desc](Native& object) {
        object.generation = m_impl->session.generation;
        object.cacheRevision = m_impl->session.cacheRevision;
        constexpr MTLSamplerAddressMode address[] = {MTLSamplerAddressModeClampToEdge, MTLSamplerAddressModeRepeat,
                                                     MTLSamplerAddressModeMirrorRepeat};
        MTLSamplerDescriptor* config = [MTLSamplerDescriptor new];
        config.sAddressMode = address[static_cast<u8>(desc.addressU)];
        config.tAddressMode = address[static_cast<u8>(desc.addressV)];
        config.rAddressMode = address[static_cast<u8>(desc.addressW)];
        config.magFilter =
            desc.magFilter == FilterMode::Linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
        config.minFilter =
            desc.minFilter == FilterMode::Linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
        config.mipFilter =
            desc.mipmapFilter == FilterMode::Linear ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNearest;
        config.maxAnisotropy = static_cast<NSUInteger>(desc.maxAnisotropy);
        if (desc.compareEnabled) {
            config.compareFunction = static_cast<MTLCompareFunction>(desc.compare);
        }
        object.sampler = [m_impl->device newSamplerStateWithDescriptor:config];
        return object.sampler != nil;
    });
}

Result<ShaderModuleHandle> MetalDevice::CreateShaderModule(const ShaderModuleDesc& desc) {
    if (!m_impl || !m_impl->session.active || IsLost()) {
        return Result<ShaderModuleHandle>::Failure(
            MakeError(IsLost() ? ErrorCode::DeviceLost : ErrorCode::InvalidState, "Metal device unavailable"));
    }
    u8 digest[32]{};
    if (desc.payloadDigest.Size() != sizeof(digest) || !desc.payloadDigest.Data() || desc.source.Size() < 4 ||
        desc.source.Size() > 64 * 1024 * 1024 || memcmp(desc.source.Data(), "MTLB", 4) != 0 ||
        (desc.stage == ShaderStage::Compute
             ? metal::ValidateComputeMapping(desc.stage, desc.metalBindings, metal::MakeApple3ComputeLimits()) !=
                   metal::ComputeContractError::Ok
             : !metal::ValidMapping(desc.stage, desc.metalBindings, GetLimits())) ||
        !CC_SHA256(desc.source.Data(), static_cast<CC_LONG>(desc.source.Size()), digest) ||
        memcmp(digest, desc.payloadDigest.Data(), sizeof(digest)) != 0) {
        return Result<ShaderModuleHandle>::Failure(
            MakeError(ErrorCode::IncompatibleContent, "Metal library digest or bindings"));
    }
    return Materialize(ResourceKind::ShaderModule, DeviceBase::CreateShaderModule(desc),
                       [this, &desc, &digest](Native& object) {
                           Array<Native>& shaders = m_impl->tables[static_cast<usize>(ResourceKind::ShaderModule)];
                           for (usize i = 0; i < shaders.Size(); ++i) {
                               const Native& cached = shaders.Data()[i];
                               if (cached.library &&
                                   m_impl->session.ValidateCacheEntry(cached.generation, cached.cacheRevision) &&
                                   !memcmp(cached.digest, digest, sizeof(digest))) {
                                   object.library = cached.library;
                                   ++m_impl->diagnostics->libraryHits;
                                   break;
                               }
                           }
                           if (!object.library) {
                               // DISPATCH_DATA_DESTRUCTOR_DEFAULT copies the borrowed bytes.
                               dispatch_data_t data = dispatch_data_create(desc.source.Data(), desc.source.Size(),
                                                                           nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
                               NSError* error = nil;
                               object.library = data ? [m_impl->device newLibraryWithData:data error:&error] : nil;
                               if (!object.library) {
                                   m_impl->diagnostics->lastError = error.code;
                                   return false;
                               }
                               ++m_impl->diagnostics->libraryLoads;
                           }
                           object.generation = m_impl->session.generation;
                           object.cacheRevision = m_impl->session.cacheRevision;
                           memcpy(object.digest, digest, sizeof(digest));
                           NSString* entry = [[NSString alloc] initWithBytes:desc.entryPoint.Data()
                                                                      length:desc.entryPoint.Size()
                                                                    encoding:NSUTF8StringEncoding];
                           object.function = entry ? [object.library newFunctionWithName:entry] : nil;
                           const MTLFunctionType type = desc.stage == ShaderStage::Compute ? MTLFunctionTypeKernel :
                               desc.stage == ShaderStage::Vertex ? MTLFunctionTypeVertex : MTLFunctionTypeFragment;
                           if (!object.function || object.function.functionType != type) {
                               return false;
                           }
                           object.mapping = Array<MetalBindingRemap>(m_allocator);
                           if (!object.mapping.Reserve(desc.metalBindings.Size())) {
                               return false;
                           }
                           for (usize i = 0; i < desc.metalBindings.Size(); ++i) {
                               if (!object.mapping.TryPushBack(desc.metalBindings.Data()[i])) {
                                   return false;
                               }
                           }
                           return true;
                       });
}

namespace {

bool MappingMatches(const Native& module, ShaderStage stage, const OwnedPipelineProgramDesc& program) {
    const Digest256& digest =
        stage == ShaderStage::Vertex ? program.vertexPayloadDigest : program.fragmentPayloadDigest;
    if (memcmp(module.digest, digest.bytes, sizeof(module.digest))) {
        return false;
    }
    usize matched = 0;
    for (usize i = 0; i < program.metalBindings.Size(); ++i) {
        const PipelineMetalBinding& entry = program.metalBindings.Data()[i];
        if (entry.stage != stage) {
            continue;
        }
        const MetalBindingRemap* slot = module.mapping.TryGet(matched++);
        const u32 kind = entry.type == BindingType::UniformBuffer    ? 1
                         : entry.type == BindingType::SampledTexture ? 2
                         : entry.type == BindingType::Sampler        ? 3
                                                                     : 0;
        if (!slot || slot->group != entry.group || slot->binding != entry.binding || slot->element != entry.element ||
            slot->index != entry.metalIndex || slot->kind != kind) {
            return false;
        }
    }
    return matched == module.mapping.Size();
}

MTLStencilDescriptor* Face(const StencilFaceState& face, const DepthStencilState& state) {
    constexpr MTLStencilOperation ops[] = {MTLStencilOperationKeep,           MTLStencilOperationZero,
                                           MTLStencilOperationReplace,        MTLStencilOperationIncrementClamp,
                                           MTLStencilOperationDecrementClamp, MTLStencilOperationInvert,
                                           MTLStencilOperationIncrementWrap,  MTLStencilOperationDecrementWrap};
    MTLStencilDescriptor* stencil = [MTLStencilDescriptor new];
    stencil.stencilCompareFunction = static_cast<MTLCompareFunction>(face.compare);
    stencil.stencilFailureOperation = ops[static_cast<u8>(face.failOp)];
    stencil.depthFailureOperation = ops[static_cast<u8>(face.depthFailOp)];
    stencil.depthStencilPassOperation = ops[static_cast<u8>(face.passOp)];
    stencil.readMask = state.stencilReadMask;
    stencil.writeMask = state.stencilWriteMask;
    return stencil;
}

void Blend(MTLRenderPipelineColorAttachmentDescriptor* attachment, const ColorTargetState& target) {
    constexpr MTLBlendFactor factors[] = {MTLBlendFactorZero,
                                          MTLBlendFactorOne,
                                          MTLBlendFactorSourceColor,
                                          MTLBlendFactorOneMinusSourceColor,
                                          MTLBlendFactorSourceAlpha,
                                          MTLBlendFactorOneMinusSourceAlpha,
                                          MTLBlendFactorDestinationColor,
                                          MTLBlendFactorOneMinusDestinationColor,
                                          MTLBlendFactorDestinationAlpha,
                                          MTLBlendFactorOneMinusDestinationAlpha};
    const BlendState& blend = target.blend;
    attachment.pixelFormat = Pixel(target.format);
    attachment.blendingEnabled = blend.enabled;
    attachment.sourceRGBBlendFactor = factors[static_cast<u8>(blend.color.srcFactor)];
    attachment.destinationRGBBlendFactor = factors[static_cast<u8>(blend.color.dstFactor)];
    attachment.sourceAlphaBlendFactor = factors[static_cast<u8>(blend.alpha.srcFactor)];
    attachment.destinationAlphaBlendFactor = factors[static_cast<u8>(blend.alpha.dstFactor)];
    attachment.rgbBlendOperation = static_cast<MTLBlendOperation>(blend.color.operation);
    attachment.alphaBlendOperation = static_cast<MTLBlendOperation>(blend.alpha.operation);
    const u8 mask = target.writeMask;
    attachment.writeMask = static_cast<MTLColorWriteMask>(((mask & 1u) << 3) | ((mask & 2u) << 1) | ((mask & 4u) >> 1) |
                                                          ((mask & 8u) >> 3));
}

} // namespace

bool MetalDevice::Impl::Pipeline(MetalDevice& owner, Native& native, const RenderPipelineInfo& info) {
    const Native* vertex = Find(ResourceKind::ShaderModule, info.vertexShader.value);
    const Native* fragment = Find(ResourceKind::ShaderModule, info.fragmentShader.value);
    if (!vertex || !fragment || !session.ValidateCacheEntry(vertex->generation, vertex->cacheRevision) ||
        !session.ValidateCacheEntry(fragment->generation, fragment->cacheRevision) || !info.hasProgramDesc ||
        info.programDesc.targetBackend != BackendType::Metal ||
        !MappingMatches(*vertex, ShaderStage::Vertex, info.programDesc) ||
        !MappingMatches(*fragment, ShaderStage::Fragment, info.programDesc) || info.sampleCount != 1) {
        return false;
    }
    MTLRenderPipelineDescriptor* config = [MTLRenderPipelineDescriptor new];
    config.vertexFunction = vertex->function;
    config.fragmentFunction = fragment->function;
    MTLVertexDescriptor* layout = [MTLVertexDescriptor vertexDescriptor];
    constexpr MTLVertexFormat formats[] = {
        MTLVertexFormatFloat,   MTLVertexFormatFloat2, MTLVertexFormatFloat3,
        MTLVertexFormatFloat4,  MTLVertexFormatUChar4, MTLVertexFormatUShort2,
        MTLVertexFormatUShort4, MTLVertexFormatUInt,   MTLVertexFormatUChar4Normalized};
    for (usize i = 0; i < info.vertexAttributes.Size(); ++i) {
        const NormalizedVertexAttribute& a = info.vertexAttributes.Data()[i];
        MTLVertexAttributeDescriptor* attribute = layout.attributes[a.location];
        attribute.bufferIndex = a.bufferSlot;
        attribute.offset = a.offset;
        attribute.format = formats[static_cast<u8>(a.format)];
    }
    for (usize i = 0; i < info.vertexBuffers.Size(); ++i) {
        const NormalizedVertexBuffer& stream = info.vertexBuffers.Data()[i];
        MTLVertexBufferLayoutDescriptor* item = layout.layouts[stream.slot];
        item.stride = stream.stride;
        item.stepFunction = stream.perInstance ? MTLVertexStepFunctionPerInstance : MTLVertexStepFunctionPerVertex;
        item.stepRate = 1;
    }
    config.vertexDescriptor = layout;
    for (u32 i = 0; i < info.colorTargetCount; ++i) {
        const ColorTargetState& color = info.colorTargets[i];
        const FormatCapabilities caps = owner.GetFormatCapabilities(color.format);
        if (!caps.renderAttachment || (color.blend.enabled && !caps.blendable)) {
            return false;
        }
        Blend(config.colorAttachments[i], color);
    }
    const DepthStencilState& depth = info.depthStencil;
    MTLDepthStencilDescriptor* descriptor = [MTLDepthStencilDescriptor new];
    if (info.depthFormat != Format::Undefined) {
        if (!owner.GetFormatCapabilities(info.depthFormat).renderAttachment) {
            return false;
        }
        config.depthAttachmentPixelFormat = Pixel(info.depthFormat);
        descriptor.depthWriteEnabled = depth.depthWriteEnabled;
        descriptor.depthCompareFunction = static_cast<MTLCompareFunction>(depth.depthCompare);
        if (IsStencilFormat(info.depthFormat)) {
            config.stencilAttachmentPixelFormat = Pixel(info.depthFormat);
        }
        if (depth.stencilEnabled) {
            descriptor.frontFaceStencil = Face(depth.stencilFront, depth);
            descriptor.backFaceStencil = Face(depth.stencilBack, depth);
        }
    }
    native.depth = [device newDepthStencilStateWithDescriptor:descriptor];
    NSError* error = nil;
    native.pipeline = [device newRenderPipelineStateWithDescriptor:config error:&error];
    if (!native.pipeline || !native.depth) {
        diagnostics->lastError = error.code;
        return false;
    }
    // The fragment returns logical RGBA. The color attachment performs the
    // storage conversion. No reinterpretation of a BGRA view as RGBA.
    if (info.colorTargetCount == 1 && info.colorFormats[0] == Format::RGBA8Unorm &&
        info.programDesc.outputOrientation == PipelineOutputOrientation::Direct) {
        config.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        native.onscreen = [device newRenderPipelineStateWithDescriptor:config error:&error];
        if (!native.onscreen) {
            diagnostics->lastError = error.code;
            return false;
        }
    }
    native.generation = session.generation;
    native.cacheRevision = session.cacheRevision;
    return true;
}

Result<RenderPipelineHandle> MetalDevice::CreateRenderPipeline(const RenderPipelineDesc& desc) {
    if (!m_impl || !m_impl->session.active || IsLost()) {
        return Result<RenderPipelineHandle>::Failure(
            MakeError(IsLost() ? ErrorCode::DeviceLost : ErrorCode::InvalidState, "Metal device unavailable"));
    }
    const char* reason = nullptr;
    const ErrorCode check = metal::ValidateRenderPipelineForMetal(
        m_impl->session.caps, desc.sampleCount, static_cast<u32>(desc.colorTargets.Size()), desc.colorTargets.Data(),
        desc.depthStencil.format, static_cast<u32>(desc.vertexLayout.buffers.Size()),
        static_cast<u32>(desc.vertexLayout.attributes.Size()), &reason);
    if (check != ErrorCode::Ok) {
        return Result<RenderPipelineHandle>::Failure(MakeError(check, reason ? reason : "Metal pipeline rejected"));
    }
    return Materialize(ResourceKind::RenderPipeline, DeviceBase::CreateRenderPipeline(desc), [this](Native& object) {
        return m_impl->Pipeline(*this, object, *GetRenderPipelineInfo(RenderPipelineHandle(object.raw)).Value());
    });
}

Result<void> MetalDevice::WriteBuffer(BufferHandle handle, u64 offset, Span<const u8> data) {
    if (!m_impl || !m_impl->session.active || IsLost()) {
        return Result<void>::Failure(
            MakeError(IsLost() ? ErrorCode::DeviceLost : ErrorCode::InvalidState, "Metal device unavailable"));
    }
    Native* object = m_impl->Find(ResourceKind::Buffer, handle.value);
    if (!object || (data.Size() && !data.Data()) || offset > object->buffer.length ||
        data.Size() > object->buffer.length - offset) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "Metal buffer write range"));
    }
    if (data.Size() == 0) {
        return ValidateAndTrackDirectBufferWrite(handle, offset, 0);
    }
    // Private destination. A same-queue blit makes repeated writes safe even
    // while an earlier submission reads this resource.
    id<MTLBuffer> staging = [m_impl->device newBufferWithBytes:data.Data()
                                                        length:data.Size()
                                                       options:MTLResourceStorageModeShared];
    if (!staging || !m_impl->uploads.Reserve(m_impl->uploads.Size() + 1)) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfMemory, "Metal staging buffer"));
    }
    const Result<void> valid = ValidateDirectBufferWrite(handle, offset, data.Size());
    if (valid.IsErr()) {
        return valid;
    }
    if (!m_impl->uploads.TryPushBack(Upload{staging, object->buffer, offset})) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfMemory, "Metal staging entry"));
    }
    CommitDirectBufferWrite(handle, offset, data.Size());
    return Result<void>::Success();
}

namespace {

void Actions(MTLRenderPassAttachmentDescriptor* attachment, id<MTLTexture> texture, LoadOp load, StoreOp store) {
    attachment.texture = texture;
    attachment.loadAction = load == LoadOp::Load    ? MTLLoadActionLoad
                            : load == LoadOp::Clear ? MTLLoadActionClear
                                                    : MTLLoadActionDontCare;
    attachment.storeAction = store == StoreOp::Store ? MTLStoreActionStore : MTLStoreActionDontCare;
}

struct RenderState {
    id<MTLRenderCommandEncoder> encoder = nil;
    const RenderPipelineInfo* pipeline = nullptr;
    BindGroupHandle groups[kDefaultMaxBindGroups]{};
    TextureHandle attachments[kMaxRenderPassColorAttachments + 1]{};
    u32 attachmentCount = 0;
    id<MTLBuffer> indices = nil;
    u64 indexOffset = 0;
    u32 stride = 0;
    MTLPrimitiveType topology = MTLPrimitiveTypeTriangle;
    bool direct = false;
    bool active = false;
    bool skip = false;

    ~RenderState() {
        [encoder endEncoding];
    }

    [[nodiscard]] bool Attached(TextureHandle texture) const noexcept {
        for (u32 i = 0; i < attachmentCount; ++i) {
            if (attachments[i] == texture) {
                return true;
            }
        }
        return false;
    }
};

} // namespace

bool MetalDevice::Impl::Encode(const MetalDevice& owner, const CommandBuffer& commands, id<MTLCommandBuffer> command,
                               bool& touchesImage) {
    RenderState state;
    const auto bind = [&]() -> bool {
        if (!state.pipeline) {
            return false;
        }
        const Array<PipelineMetalBinding>& mappings = state.pipeline->programDesc.metalBindings;
        for (usize i = 0; i < mappings.Size(); ++i) {
            const PipelineMetalBinding& slot = mappings.Data()[i];
            if (slot.group >= kDefaultMaxBindGroups) {
                return false;
            }
            const auto result = owner.GetBindGroupEntries(state.groups[slot.group]);
            if (result.IsErr()) {
                return false;
            }
            const Array<NormalizedBindGroupEntry>& entries = *result.Value();
            const BindGroupResource* resource = nullptr;
            for (usize j = 0; j < entries.Size(); ++j) {
                if (entries.Data()[j].binding == slot.binding) {
                    resource = &entries.Data()[j].resource;
                    break;
                }
            }
            if (!resource) {
                return false;
            }
            const bool vertex = slot.stage == ShaderStage::Vertex;
            const u32 index = slot.metalIndex;
            if (slot.type == BindingType::UniformBuffer && resource->kind == BindGroupResource::Kind::Buffer) {
                const Native* buffer = Find(ResourceKind::Buffer, resource->handle);
                if (!buffer || resource->offset >= buffer->buffer.length) {
                    return false;
                }
                if (vertex) {
                    [state.encoder setVertexBuffer:buffer->buffer offset:resource->offset atIndex:index];
                } else {
                    [state.encoder setFragmentBuffer:buffer->buffer offset:resource->offset atIndex:index];
                }
            } else if (slot.type == BindingType::SampledTexture &&
                       resource->kind == BindGroupResource::Kind::TextureView) {
                const Native* view = Find(ResourceKind::TextureView, resource->handle);
                const auto texture = owner.GetTextureViewTexture(TextureViewHandle(resource->handle));
                if (!view || !view->texture || texture.IsErr() || state.Attached(texture.Value())) {
                    return false;
                }
                if (vertex) {
                    [state.encoder setVertexTexture:view->texture atIndex:index];
                } else {
                    [state.encoder setFragmentTexture:view->texture atIndex:index];
                }
            } else if (slot.type == BindingType::Sampler && resource->kind == BindGroupResource::Kind::Sampler) {
                const Native* sampler = Find(ResourceKind::Sampler, resource->handle);
                if (!sampler) {
                    return false;
                }
                if (vertex) {
                    [state.encoder setVertexSamplerState:sampler->sampler atIndex:index];
                } else {
                    [state.encoder setFragmentSamplerState:sampler->sampler atIndex:index];
                }
            } else {
                return false;
            }
        }
        return true;
    };

    CommandStreamReader reader = commands.Reader();
    CommandRecordView record{};
    while (reader.Next(record)) {
        switch (record.op) {
            case CommandOp::BeginRenderPass: {
                const auto* pass = record.TryAs<CommandBeginRenderPassPayload>();
                if (!pass || state.active || pass->colorCount > kMaxRenderPassColorAttachments) {
                    return false;
                }
                state = RenderState{};
                state.active = true;
                MTLRenderPassDescriptor* setup = command ? [MTLRenderPassDescriptor renderPassDescriptor] : nil;
                for (u32 i = 0; i < pass->colorCount + (pass->hasDepth ? 1u : 0u); ++i) {
                    const bool depth = i == pass->colorCount;
                    const TextureViewHandle handle =
                        depth ? pass->depthAttachment.view : pass->colorAttachments[i].view;
                    const Native* view = Find(ResourceKind::TextureView, handle.value);
                    const auto source = owner.GetTextureViewTexture(handle);
                    if (!view || source.IsErr() || state.Attached(source.Value())) {
                        return false;
                    }
                    state.attachments[state.attachmentCount++] = source.Value();
                    id<MTLTexture> texture = view->texture;
                    if (acquired.valid && handle == acquired.view) {
                        if (depth || pass->colorCount != 1 || !drawable) {
                            return false;
                        }
                        texture = drawable.texture;
                        state.direct = true;
                        touchesImage = true;
                    }
                    if (!texture) {
                        return false;
                    }
                    if (depth) {
                        const auto& a = pass->depthAttachment;
                        Actions(setup.depthAttachment, texture, a.depthLoadOp, a.depthStoreOp);
                        setup.depthAttachment.clearDepth = a.depthClearValue;
                        if (texture.pixelFormat == MTLPixelFormatDepth32Float_Stencil8) {
                            Actions(setup.stencilAttachment, texture, a.stencilLoadOp, a.stencilStoreOp);
                            setup.stencilAttachment.clearStencil = a.stencilClearValue;
                        }
                    } else {
                        const auto& a = pass->colorAttachments[i];
                        if (a.resolveTarget || (state.direct && a.storeOp != StoreOp::Store)) {
                            return false;
                        }
                        Actions(setup.colorAttachments[i], texture, a.loadOp, a.storeOp);
                        const ColorF& c = a.clearValue;
                        setup.colorAttachments[i].clearColor = MTLClearColorMake(c.r, c.g, c.b, c.a);
                    }
                }
                state.encoder = [command renderCommandEncoderWithDescriptor:setup];
                if (command && !state.encoder) {
                    return false;
                }
                break;
            }
            case CommandOp::EndRenderPass:
                if (!state.active) {
                    return false;
                }
                [state.encoder endEncoding];
                state.encoder = nil;
                state.active = false;
                break;
            case CommandOp::SetPipeline: {
                const auto* p = record.TryAs<CommandSetPipelinePayload>();
                if (!p || !state.active) {
                    return false;
                }
                const Native* pipeline = Find(ResourceKind::RenderPipeline, p->pipeline.value);
                const auto info = owner.GetRenderPipelineInfo(p->pipeline);
                if (!pipeline || info.IsErr() || (state.direct && !pipeline->onscreen)) {
                    return false;
                }
                state.pipeline = info.Value();
                const PrimitiveState& primitive = state.pipeline->primitive;
                constexpr MTLPrimitiveType primitives[] = {MTLPrimitiveTypeTriangle, MTLPrimitiveTypeTriangleStrip,
                                                           MTLPrimitiveTypeLine, MTLPrimitiveTypePoint};
                state.topology = primitives[static_cast<u8>(primitive.topology)];
                [state.encoder setRenderPipelineState:(state.direct ? pipeline->onscreen : pipeline->pipeline)];
                [state.encoder setDepthStencilState:pipeline->depth];
                [state.encoder setStencilReferenceValue:state.pipeline->depthStencil.stencilReference];
                [state.encoder setCullMode:static_cast<MTLCullMode>(primitive.cullMode)];
                [state.encoder setFrontFacingWinding:(primitive.frontFace == FrontFace::CounterClockwise
                                                          ? MTLWindingCounterClockwise
                                                          : MTLWindingClockwise)];
                break;
            }
            case CommandOp::SetBindGroup: {
                const auto* p = record.TryAs<CommandSetBindGroupPayload>();
                if (!p || !state.active || p->group >= kDefaultMaxBindGroups || p->dynamicOffsetCount) {
                    return false;
                }
                state.groups[p->group] = p->bindGroup;
                break;
            }
            case CommandOp::SetVertexBuffer: {
                const auto* p = record.TryAs<CommandSetVertexBufferPayload>();
                const Native* buffer = p ? Find(ResourceKind::Buffer, p->buffer.value) : nullptr;
                if (!buffer || !state.active || p->slot >= 2 || p->offset >= buffer->buffer.length) {
                    return false;
                }
                [state.encoder setVertexBuffer:buffer->buffer offset:p->offset atIndex:p->slot];
                break;
            }
            case CommandOp::SetIndexBuffer: {
                const auto* p = record.TryAs<CommandSetIndexBufferPayload>();
                const Native* buffer = p ? Find(ResourceKind::Buffer, p->buffer.value) : nullptr;
                if (!buffer || !state.active || p->offset >= buffer->buffer.length) {
                    return false;
                }
                state.indices = buffer->buffer;
                state.indexOffset = p->offset;
                state.stride = p->format == IndexFormat::Uint16 ? 2 : 4;
                break;
            }
            case CommandOp::SetViewport: {
                const auto* p = record.TryAs<CommandSetViewportPayload>();
                if (!p || !state.active) {
                    return false;
                }
                const ViewportRect& v = p->viewport;
                const MTLViewport viewport{v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth};
                [state.encoder setViewport:viewport];
                break;
            }
            case CommandOp::SetScissor: {
                const auto* p = record.TryAs<CommandSetScissorPayload>();
                if (!p || !state.active || p->scissor.x < 0 || p->scissor.y < 0) {
                    return false;
                }
                const Rect2D& r = p->scissor;
                state.skip = !r.width || !r.height;
                if (!state.skip) {
                    const MTLScissorRect scissor{static_cast<u32>(r.x), static_cast<u32>(r.y), r.width, r.height};
                    [state.encoder setScissorRect:scissor];
                }
                break;
            }
            case CommandOp::Draw: {
                const auto* p = record.TryAs<CommandDrawPayload>();
                if (!p || !state.active || !bind()) {
                    return false;
                }
                if (!state.skip) {
                    [state.encoder drawPrimitives:state.topology
                                      vertexStart:p->firstVertex
                                      vertexCount:p->vertexCount
                                    instanceCount:p->instanceCount
                                     baseInstance:p->firstInstance];
                }
                break;
            }
            case CommandOp::DrawIndexed: {
                const auto* p = record.TryAs<CommandDrawIndexedPayload>();
                if (!p || !state.active || !state.indices || !bind()) {
                    return false;
                }
                const u64 first = state.indexOffset + static_cast<u64>(p->firstIndex) * state.stride;
                if (first > state.indices.length || p->indexCount > (state.indices.length - first) / state.stride) {
                    return false;
                }
                if (!state.skip) {
                    const MTLIndexType type = state.stride == 2 ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32;
                    [state.encoder drawIndexedPrimitives:state.topology
                                              indexCount:p->indexCount
                                               indexType:type
                                             indexBuffer:state.indices
                                       indexBufferOffset:first
                                           instanceCount:p->instanceCount
                                              baseVertex:p->baseVertex
                                            baseInstance:p->firstInstance];
                }
                break;
            }
            case CommandOp::CopyBufferToBuffer: {
                const auto* p = record.TryAs<CommandCopyBufferToBufferPayload>();
                const Native* src = p ? Find(ResourceKind::Buffer, p->source.value) : nullptr;
                const Native* dst = p ? Find(ResourceKind::Buffer, p->destination.value) : nullptr;
                if (state.active || !src || !dst || src == dst || p->sourceOffset > src->buffer.length ||
                    p->destinationOffset > dst->buffer.length || p->size > src->buffer.length - p->sourceOffset ||
                    p->size > dst->buffer.length - p->destinationOffset) {
                    return false;
                }
                id<MTLBlitCommandEncoder> blit = [command blitCommandEncoder];
                if (command && !blit) {
                    return false;
                }
                [blit copyFromBuffer:src->buffer
                         sourceOffset:p->sourceOffset
                             toBuffer:dst->buffer
                    destinationOffset:p->destinationOffset
                                 size:p->size];
                [blit endEncoding];
                break;
            }
            case CommandOp::CopyBufferToTexture: {
                const auto* p = record.TryAs<CommandCopyBufferToTexturePayload>();
                const Native* src = p ? Find(ResourceKind::Buffer, p->buffer.value) : nullptr;
                const Native* dst = p ? Find(ResourceKind::Texture, p->texture.value) : nullptr;
                if (state.active || !src || !dst || !dst->texture || p->texture == acquired.texture ||
                    p->extent.depth != 1 || p->arrayLayer || p->origin.z ||
                    p->mipLevel >= dst->texture.mipmapLevelCount) {
                    return false;
                }
                const auto config = owner.GetTextureDesc(p->texture);
                Extent3D extent{};
                if (config.IsErr() || ComputeMipExtent(config.Value(), p->mipLevel, extent).IsErr() ||
                    p->origin.x > extent.width || p->origin.y > extent.height || !p->extent.width ||
                    p->extent.width > extent.width - p->origin.x || !p->extent.height ||
                    p->extent.height > extent.height - p->origin.y) {
                    return false;
                }
                const u64 row = static_cast<u64>(p->extent.width) * GetFormatInfo(config.Value().format).bytesPerBlock;
                const u64 pitch = p->bytesPerRow ? p->bytesPerRow : row;
                if (!row || pitch < row || p->bufferOffset > src->buffer.length ||
                    row > src->buffer.length - p->bufferOffset ||
                    p->extent.height - 1 > (src->buffer.length - p->bufferOffset - row) / pitch) {
                    return false;
                }
                id<MTLBlitCommandEncoder> blit = [command blitCommandEncoder];
                if (command && !blit) {
                    return false;
                }
                [blit copyFromBuffer:src->buffer
                           sourceOffset:p->bufferOffset
                      sourceBytesPerRow:pitch
                    sourceBytesPerImage:0
                             sourceSize:MTLSizeMake(p->extent.width, p->extent.height, 1)
                              toTexture:dst->texture
                       destinationSlice:0
                       destinationLevel:p->mipLevel
                      destinationOrigin:MTLOriginMake(p->origin.x, p->origin.y, 0)];
                [blit endEncoding];
                break;
            }
            case CommandOp::Barriers:
                // Tracked resources, one ordered queue. The previous render/blit
                // encoder was closed, so Metal owns the inter-encoder dependency.
                if (state.active) {
                    return false;
                }
                break;
            default:
                return false;
        }
    }
    return !state.active && reader.IsAtEnd();
}

#include "metal_compute_draw.inc"

Result<void> MetalDevice::OnBackendPreflightFrame(const FramePreflightRequest& request) const noexcept {
    if (!m_impl || m_impl->count >= kFlightCount || request.segments.Size() >= kFlightCount - m_impl->count) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfCapacity, "Metal frame queue"));
    }
    for (usize i = 0; i < request.segments.Size(); ++i) {
        const CommandBuffer* commands = request.segments.Data()[i].commandBuffer;
        bool touchesImage = false;
        if (!commands || !m_impl->Encode(*this, *commands, nil, touchesImage)) {
            return Result<void>::Failure(
                MakeError(ErrorCode::IncompatibleContent, "Metal segment", static_cast<u32>(i)));
        }
    }
    return Result<void>::Success();
}

Result<SubmissionToken> MetalDevice::Submit(const CommandBuffer& commands) {
    Poll();
    SubmissionToken candidate{};
    const Result<void> ready = PrepareSubmission(commands, candidate);
    if (ready.IsErr()) {
        return Result<SubmissionToken>::Failure(ready.GetError());
    }
    if (!m_impl || m_impl->count >= kFlightCount - 1) {
        return Result<SubmissionToken>::Failure(MakeError(ErrorCode::OutOfCapacity, "Metal command queue"));
    }
    Impl& impl = *m_impl;
    bool touchesImage = false;
    if (!impl.Encode(*this, commands, nil, touchesImage)) {
        return Result<SubmissionToken>::Failure(MakeError(ErrorCode::IncompatibleContent, "Metal preflight"));
    }
    id<MTLCommandBuffer> command = [impl.queue commandBuffer];
    NovaMetalEvent* event = [NovaMetalEvent new];
    if (!command || !event) {
        return Result<SubmissionToken>::Failure(MakeError(ErrorCode::OutOfMemory, "Metal command"));
    }
    if (impl.uploads.Size()) {
        id<MTLBlitCommandEncoder> blit = [command blitCommandEncoder];
        if (!blit) {
            return Result<SubmissionToken>::Failure(MakeError(ErrorCode::OutOfMemory, "Metal blit encoder"));
        }
        for (usize i = 0; i < impl.uploads.Size(); ++i) {
            const Upload& upload = impl.uploads.Data()[i];
            [blit copyFromBuffer:upload.source
                     sourceOffset:0
                         toBuffer:upload.destination
                destinationOffset:upload.offset
                             size:upload.source.length];
        }
        [blit endEncoding];
    }
    if (!impl.Encode(*this, commands, command, touchesImage)) {
        // No commit has been made. The command buffer and all its encoders
        // can be dropped without publishing a token or a partial prefix.
        return Result<SubmissionToken>::Failure(MakeError(ErrorCode::InternalError, "Metal encode"));
    }
    impl.Commit(command, event, candidate, false);
    impl.uploads.Clear();
    if (touchesImage) {
        impl.written = candidate.value;
    }
    impl.diagnostics->submitted = candidate.value;
    const SubmissionToken published = PublishSubmission(commands, candidate);
    (void)impl.session.RecordSubmission(published);
    return Result<SubmissionToken>::Success(published);
}

void MetalDevice::Poll() noexcept {
    if (!m_impl || IsLost()) {
        return;
    }
    Impl& impl = *m_impl;
    while (impl.count) {
        Flight& flight = impl.flights[impl.head];
        NovaMetalEvent* event = flight.event;
        const int state = event->state.load(std::memory_order_acquire);
        const metal::CallbackDisposition next = impl.session.EvaluateCallback(
            event->generation, event->epoch, event->sequence, event->presentation, state);
        if (next == metal::CallbackDisposition::IgnoreStale) {
            flight = {};
            impl.head = (impl.head + 1) % kFlightCount;
            --impl.count;
            continue;
        }
        if (next == metal::CallbackDisposition::Pending) {
            break;
        }
        if (next == metal::CallbackDisposition::Fault) {
            impl.diagnostics->lastError = state ? event->error : -1;
            impl.session.MarkLost();
            m_caps.limits.isLiveHardwareReport = false;
            MarkDeviceLost(ErrorCode::DeviceLost);
            return;
        }
        (void)impl.session.AdvanceCompleted(event->sequence);
        SetCompletedSubmissionValue(event->sequence);
        impl.diagnostics->completed = event->sequence;
        event->retired = true;
        flight = {};
        impl.head = (impl.head + 1) % kFlightCount;
        --impl.count;
    }
    NovaMetalEvent* first = impl.firstPresentation;
    if (first && first->generation == impl.session.generation && !impl.diagnostics->firstDisplayedAt &&
        !impl.diagnostics->firstSkipped) {
        const double shown = first->shownAt.load(std::memory_order_acquire);
        const auto result = metal::FirstPresentation(first->retired, shown);
        if (result != metal::Completion::Pending) {
            impl.diagnostics->firstGpuEnd = first->gpuEnd;
            impl.diagnostics->firstDisplayedAt = shown;
            impl.diagnostics->firstSkipped = result == metal::Completion::Fault;
        }
    }
    CollectGarbage();
}

Result<void> MetalDevice::WaitIdle() {
    if (!m_impl) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "Metal not open"));
    }
    for (u32 i = 0; i < m_impl->count; ++i) {
        [m_impl->flights[(m_impl->head + i) % kFlightCount].command waitUntilCompleted];
    }
    Poll();
    return EnsureOperational();
}

Result<SwapchainHandle> MetalDevice::CreateSwapchain(const SwapchainDesc& desc) {
    if (!m_impl || m_impl->chain || desc.surface != m_impl->surface || desc.format != Format::RGBA8Unorm) {
        return Result<SwapchainHandle>::Failure(MakeError(ErrorCode::InvalidArgument, "Metal swapchain"));
    }
    m_impl->creatingImages = true;
    const Result<SwapchainHandle> result = DeviceBase::CreateSwapchain(desc);
    m_impl->creatingImages = false;
    if (result.IsOk()) {
        m_impl->chain = result.Value();
        m_impl->ResetPresentation();
    }
    return result;
}

Result<SwapchainImage> MetalDevice::AcquireNextImage(SwapchainHandle swapchain) {
    Poll();
    if (!m_impl || !swapchain || swapchain != m_impl->chain || m_impl->drawable) {
        return Result<SwapchainImage>::Failure(MakeError(ErrorCode::InvalidState, "Metal acquire state"));
    }
    Impl& impl = *m_impl;
    const auto acquired = DeviceBase::AcquireNextImage(swapchain);
    if (acquired.IsErr()) {
        return acquired;
    }
    ErrorCode code{};
    SwapchainRecord* record = m_swapchains.Find(swapchain, code);
    id<CAMetalDrawable> drawable = [impl.layer nextDrawable];
    if (!drawable) {
        record->acquired = false;
        ++impl.diagnostics->skippedDrawables;
        return Result<SwapchainImage>::Failure(MakeError(ErrorCode::OutOfCapacity, "Metal no drawable"));
    }
    Native* texture = impl.Find(ResourceKind::Texture, acquired.Value().texture.value);
    if (!texture || drawable.texture.width != record->extent.width ||
        drawable.texture.height != record->extent.height || drawable.texture.pixelFormat != MTLPixelFormatBGRA8Unorm ||
        drawable.texture.device != impl.device) {
        record->acquired = false;
        return Result<SwapchainImage>::Failure(MakeError(ErrorCode::SurfaceLost, "Metal drawable mismatch"));
    }
    impl.drawable = drawable;
    impl.acquired = acquired.Value();
    texture->texture = drawable.texture;
    return acquired;
}

Result<void> MetalDevice::Present(SwapchainHandle swapchain, const SwapchainImage& image, SubmissionToken token) {
    Poll();
    if (!m_impl || !m_impl->session.active || !m_impl->drawable || m_impl->chain != swapchain || !m_impl->written ||
        m_impl->written > token.value || token != LastSubmittedToken() ||
        !m_impl->session.ValidateSubmissionToken(m_impl->session.generation, token) || m_impl->count >= kFlightCount) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "Metal present token"));
    }
    // A separate ordered presentation command permits multiple rendering
    // segments. Only Present knows the successful frame's final token.
    id<MTLCommandBuffer> command = [m_impl->queue commandBuffer];
    NovaMetalEvent* event = [NovaMetalEvent new];
    if (!command || !event) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfMemory, "Metal presentation command"));
    }
    const Result<void> valid = DeviceBase::Present(swapchain, image, token);
    if (valid.IsErr()) {
        return valid;
    }
    m_impl->Commit(command, event, token, true);
    ++m_impl->diagnostics->presents;
    m_impl->DropImage(*this);
    return Result<void>::Success();
}

Result<void> MetalDevice::ReconfigureSwapchain(SwapchainHandle swapchain, u32 width, u32 height) {
    if (!m_impl || !swapchain || swapchain != m_impl->chain || !width || !height) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "Metal resize"));
    }
    m_impl->DropImage(*this);
    m_impl->creatingImages = true;
    const Result<void> result = DeviceBase::ReconfigureSwapchain(swapchain, width, height);
    m_impl->creatingImages = false;
    if (result.IsOk()) {
        m_impl->ResetPresentation();
    }
    return result;
}

Result<void> MetalDevice::DestroySwapchain(SwapchainHandle swapchain) {
    if (!m_impl || !swapchain || m_impl->chain != swapchain) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidHandle, "Metal swapchain"));
    }
    m_impl->DropImage(*this);
    const Result<void> result = DeviceBase::DestroySwapchain(swapchain);
    if (result.IsOk()) {
        m_impl->chain = {};
    }
    return result;
}

Result<void> MetalDevice::Readback(TextureHandle source, Span<u8> rgba) {
    const auto result = GetTextureDesc(source);
    const Native* object = m_impl ? m_impl->Find(ResourceKind::Texture, source.value) : nullptr;
    if (IsLost() || !m_impl || !m_impl->session.active || !object || !object->texture || result.IsErr() ||
        !rgba.Data()) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "Metal capture"));
    }
    const NormalizedTextureDesc& desc = result.Value();
    const u32 width = desc.extent.width;
    const u32 height = desc.extent.height;
    const u64 pitch = (static_cast<u64>(width) * 4 + 255) & ~u64(255);
    const char* reason = nullptr;
    const ErrorCode check = metal::ValidateReadbackForMetal(m_impl->session.caps, desc.format, desc.usage, width,
                                                            height, rgba.Size(), false, &reason);
    if (check != ErrorCode::Ok || IsResourceContentsInvalidated(ResourceKind::Texture, source.value)) {
        return Result<void>::Failure(MakeError(check != ErrorCode::Ok ? check : ErrorCode::InvalidArgument,
                                               reason ? reason : "Metal capture texture"));
    }
    id<MTLBuffer> data = [m_impl->device newBufferWithLength:pitch * height options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> command = [m_impl->queue commandBuffer];
    id<MTLBlitCommandEncoder> blit = data ? [command blitCommandEncoder] : nil;
    if (!blit) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfMemory, "Metal capture staging"));
    }
    [blit copyFromTexture:object->texture
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake(0, 0, 0)
                      sourceSize:MTLSizeMake(width, height, 1)
                        toBuffer:data
               destinationOffset:0
          destinationBytesPerRow:pitch
        destinationBytesPerImage:pitch * height];
    [blit endEncoding];
    [command commit];
    [command waitUntilCompleted];
    Poll();
    if (IsLost() || command.status != MTLCommandBufferStatusCompleted) {
        m_impl->diagnostics->lastError = command.error.code;
        m_impl->session.MarkLost();
        m_caps.limits.isLiveHardwareReport = false;
        MarkDeviceLost(ErrorCode::DeviceLost);
        return Result<void>::Failure(MakeError(ErrorCode::DeviceLost, "Metal capture failed"));
    }
    if (!metal::Unpack({static_cast<const u8*>(data.contents), data.length}, rgba, width, height, desc.format)) {
        return Result<void>::Failure(MakeError(ErrorCode::InternalError, "Metal capture unpack"));
    }
    return Result<void>::Success();
}

} // namespace nova::rhi
