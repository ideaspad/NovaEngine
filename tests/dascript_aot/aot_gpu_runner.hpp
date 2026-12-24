#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "aot_assets.hpp"
#include "aot_bridge.hpp"
#include "batcher2d.hpp"
#include "device/device.hpp"
#include "device/device_base.hpp"
#include "graphics2d.hpp"
#include "hash/hash.hpp"
#include "memory/allocator.hpp"
#include "resources/descriptors.hpp"

namespace nova::aot_test {

inline constexpr uint32_t kTotalTicks = 80u;
inline constexpr uint32_t kCaptureCount = 5u; // ticks 1, 24, 48, 80, plus perturbed tick 48
inline constexpr uint32_t kCaptureTicks[4] = {1u, 24u, 48u, 80u};
inline constexpr uint32_t kPerturbTick = 12u;
inline constexpr uint32_t kPerturbCaptureTick = 48u;
inline constexpr uint32_t kPanicInjectTick = 30u;
inline constexpr uint32_t kMinVisibleColors = 8u;

static_assert(kFrameWidth > 0u && kFrameHeight > 0u);
static_assert(static_cast<uint64_t>(kFrameWidth) * static_cast<uint64_t>(kFrameHeight) * 4ull ==
              static_cast<uint64_t>(kFrameBytes));
static_assert(kCaptureCount == 5u);
static_assert(kMaxSprites > 0u && sizeof(render::Instance2D) == 48u);
static_assert(static_cast<uint64_t>(kMaxSprites) <= (UINT64_MAX / sizeof(render::Instance2D)));
static_assert(kTotalTicks == 80u && kPerturbTick < kPerturbCaptureTick && kPerturbCaptureTick <= kTotalTicks);

inline HeapAllocator g_heap;
inline uint8_t g_capturedFrames[kCaptureCount][kFrameBytes]{};
inline uint8_t g_parityScratchFrame[kFrameBytes]{};
inline uint64_t g_capturedFrameHashes[kCaptureCount]{};
inline StepDigestTrace g_primaryTrace{};

[[nodiscard]] inline constexpr bool IsFiniteF32(float v) noexcept {
    const uint32_t bits = __builtin_bit_cast(uint32_t, v);
    return (bits & 0x7F800000u) != 0x7F800000u;
}

[[nodiscard]] inline bool ValidateRenderBatch(const RenderBatch& batch) noexcept {
    if (batch.count <= 0 || batch.count > static_cast<int32_t>(kMaxSprites)) {
        fprintf(stderr, "ERROR ValidateRenderBatch: out-of-range sprite count=%d (max=%u)\n",
                batch.count, static_cast<unsigned>(kMaxSprites));
        return false;
    }
    if (batch.batchChecksum == 0u) {
        fprintf(stderr, "ERROR ValidateRenderBatch: zero batchChecksum\n");
        return false;
    }
    for (int32_t i = 0; i < batch.count; ++i) {
        const RenderSpriteCmd& cmd = batch.items[i];
        if (!IsFiniteF32(cmd.x) || !IsFiniteF32(cmd.y) || !IsFiniteF32(cmd.w) || !IsFiniteF32(cmd.h) ||
            !IsFiniteF32(cmd.zDepth) || !IsFiniteF32(cmd.cornerRadius) ||
            cmd.w <= 0.0f || cmd.h <= 0.0f || cmd.cornerRadius < 0.0f ||
            (cmd.blendMode != 0 && cmd.blendMode != 1)) {
            fprintf(stderr, "ERROR ValidateRenderBatch: invalid sprite[%d] w=%f h=%f r=%f blend=%d\n",
                    i, static_cast<double>(cmd.w), static_cast<double>(cmd.h),
                    static_cast<double>(cmd.cornerRadius), cmd.blendMode);
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline bool ValidateGameStateInvariants(const GameState& state, int32_t expectedTick) noexcept {
    if (state.tick != expectedTick ||
        state.worldKey != kDefaultWorldKey ||
        state.playerEntity != kDefaultPlayerEntity ||
        state.stateChecksum == 0u ||
        state.hp < 0 || state.hp > 5 ||
        state.stamina < 0 || state.stamina > 100 ||
        state.status < 0 || state.status > 2 ||
        state.score < 0 || state.coinsCollected < 0 || state.enemiesHit < 0) {
        fprintf(stderr, "ERROR ValidateGameStateInvariants: tick=%d(exp=%d) hp=%d stam=%d status=%d score=%d\n",
                state.tick, expectedTick, state.hp, state.stamina, state.status, state.score);
        return false;
    }
    return true;
}

[[nodiscard]] inline uint32_t CountDistinctColorsCapped(const uint8_t* rgba, size_t byteLen,
                                                        uint32_t cap) noexcept {
    if (rgba == nullptr || byteLen < 4u || (byteLen % 4u) != 0u || cap == 0u) {
        return 0u;
    }
    constexpr uint32_t kMaxTracked = 16u;
    const uint32_t limit = (cap < kMaxTracked) ? cap : kMaxTracked;
    uint32_t palette[kMaxTracked]{};
    uint32_t count = 0u;
    for (size_t off = 0u; off < byteLen; off += 4u) {
        const uint32_t px = static_cast<uint32_t>(rgba[off + 0u]) |
                            (static_cast<uint32_t>(rgba[off + 1u]) << 8u) |
                            (static_cast<uint32_t>(rgba[off + 2u]) << 16u) |
                            (static_cast<uint32_t>(rgba[off + 3u]) << 24u);
        bool seen = false;
        for (uint32_t j = 0u; j < count; ++j) {
            if (palette[j] == px) {
                seen = true;
                break;
            }
        }
        if (!seen) {
            palette[count++] = px;
            if (count >= limit) {
                return count;
            }
        }
    }
    return count;
}

inline bool CheckStatus(const Error& err, const char* what) noexcept {
    if (err.code == ErrorCode::Ok) {
        return true;
    }
    fprintf(stderr, "ERROR %s: code=%u pos=%u msg=%.*s\n", what, static_cast<unsigned>(err.code),
            static_cast<unsigned>(err.position),
            static_cast<int>(err.message.Size()), err.message.Data());
    return false;
}

template <typename T>
inline bool CheckResult(const Result<T>& res, const char* what) noexcept {
    if (res.IsOk()) {
        return true;
    }
    return CheckStatus(res.GetError(), what);
}

inline InputSample DeterministicInputForTick(uint32_t tick, bool perturbed) noexcept {
    InputSample in{};
    if (tick <= 16u) {
        in.moveX = 1;
        in.moveY = (tick <= 10u) ? -1 : 0;
        in.action = (tick == 4u || tick == 10u || tick == 15u) ? 1 : ((tick == 12u) ? 2 : 0);
    } else if (tick <= 32u) {
        in.moveX = (tick <= 24u) ? 1 : 0;
        in.moveY = 1;
        in.action = (tick == 18u || tick == 24u || tick == 30u) ? 1 : ((tick == 22u) ? 3 : 0);
    } else if (tick <= 52u) {
        in.moveX = -1;
        in.moveY = (tick <= 42u) ? 1 : -1;
        in.action = (tick == 36u || tick == 42u || tick == 48u) ? 1 : ((tick == 45u) ? 2 : 0);
    } else if (tick <= 68u) {
        in.moveX = 1;
        in.moveY = -1;
        in.action = (tick == 56u || tick == 62u) ? 3 : 0;
    } else {
        in.moveX = (tick % 2u == 0u) ? 1 : 0;
        in.moveY = 1;
        in.action = (tick == 72u || tick == 78u) ? 1 : 0;
    }
    if (perturbed && tick == kPerturbTick) {
        in.moveX = -1;
        in.moveY = 1;
        in.action = 1;
    }
    return in;
}

inline bool HeapIsClean() noexcept {
    const uint64_t activeCount = g_heap.ActiveCount();
    const uint64_t activeBytes = g_heap.ActiveBytes();
    const uint64_t invalidFree = g_heap.InvalidDeallocationCount() + g_heap.CrossContextDeallocationCount();
    printf("ALLOC activeCount=%llu activeBytes=%llu invalidFree=%llu\n",
           static_cast<unsigned long long>(activeCount),
           static_cast<unsigned long long>(activeBytes),
           static_cast<unsigned long long>(invalidFree));
    return activeCount == 0u && activeBytes == 0u && invalidFree == 0u;
}

inline bool DeviceCountsClean(const rhi::DeviceBase& dev) noexcept {
    const size_t totalLive = dev.LiveBufferCount() + dev.LiveTextureCount() + dev.LiveTextureViewCount() +
                             dev.LiveSamplerCount() + dev.LiveShaderCount() + dev.LiveBindGroupCount() +
                             dev.LiveBindGroupLayoutCount() + dev.LivePipelineLayoutCount() +
                             dev.LiveRenderPipelineCount() + dev.LiveFenceCount() + dev.LiveSwapchainCount();
    const size_t pending = dev.PendingDeferredCount();
    printf("RHI_CLEAN live=%llu pending=%llu\n", static_cast<unsigned long long>(totalLive),
           static_cast<unsigned long long>(pending));
    return totalLive == 0u && pending == 0u;
}

inline rhi::ColorF UnpackClearColor(uint32_t rgba) noexcept {
    return rhi::ColorF{
        static_cast<float>(render::UnpackColorR(rgba)) / 255.0f,
        static_cast<float>(render::UnpackColorG(rgba)) / 255.0f,
        static_cast<float>(render::UnpackColorB(rgba)) / 255.0f,
        static_cast<float>(render::UnpackColorA(rgba)) / 255.0f,
    };
}

struct Gpu2DResources {
    rhi::TextureHandle colorTex{};
    rhi::TextureViewHandle colorView{};
    rhi::TextureHandle whiteTex{};
    rhi::SamplerHandle sampler{};
    rhi::BufferHandle instanceBuf{};
    rhi::PipelineLayoutHandle pipeLayout{};
    rhi::ShaderModuleHandle vs{};
    rhi::ShaderModuleHandle fs{};
    rhi::RenderPipelineHandle opaquePipe{};
    rhi::RenderPipelineHandle alphaPipe{};

    [[nodiscard]] bool HasLiveHandles() const noexcept {
        return colorTex.IsValid() || colorView.IsValid() || whiteTex.IsValid() || sampler.IsValid() ||
               instanceBuf.IsValid() || pipeLayout.IsValid() || vs.IsValid() || fs.IsValid() ||
               opaquePipe.IsValid() || alphaPipe.IsValid();
    }

    bool Create(rhi::IDevice& dev) noexcept {
        if (HasLiveHandles()) {
            (void)Destroy(dev);
        }
        if (!CreateInternal(dev)) {
            (void)Destroy(dev);
            return false;
        }
        return true;
    }

    bool Destroy(rhi::IDevice& dev) noexcept {
        bool ok = true;
        if (opaquePipe.IsValid()) {
            ok = CheckResult(dev.DestroyRenderPipeline(opaquePipe), "DestroyPipeline(opaque)") && ok;
            opaquePipe = {};
        }
        if (alphaPipe.IsValid()) {
            ok = CheckResult(dev.DestroyRenderPipeline(alphaPipe), "DestroyPipeline(alpha)") && ok;
            alphaPipe = {};
        }
        if (fs.IsValid()) {
            ok = CheckResult(dev.DestroyShaderModule(fs), "DestroyShader(fs)") && ok;
            fs = {};
        }
        if (vs.IsValid()) {
            ok = CheckResult(dev.DestroyShaderModule(vs), "DestroyShader(vs)") && ok;
            vs = {};
        }
        if (pipeLayout.IsValid()) {
            ok = CheckResult(dev.DestroyPipelineLayout(pipeLayout), "DestroyPipelineLayout") && ok;
            pipeLayout = {};
        }
        if (instanceBuf.IsValid()) {
            ok = CheckResult(dev.DestroyBuffer(instanceBuf), "DestroyBuffer") && ok;
            instanceBuf = {};
        }
        if (sampler.IsValid()) {
            ok = CheckResult(dev.DestroySampler(sampler), "DestroySampler") && ok;
            sampler = {};
        }
        if (whiteTex.IsValid()) {
            ok = CheckResult(dev.DestroyTexture(whiteTex), "DestroyTexture(white)") && ok;
            whiteTex = {};
        }
        if (colorView.IsValid()) {
            ok = CheckResult(dev.DestroyTextureView(colorView), "DestroyTextureView(color)") && ok;
            colorView = {};
        }
        if (colorTex.IsValid()) {
            ok = CheckResult(dev.DestroyTexture(colorTex), "DestroyTexture(color)") && ok;
            colorTex = {};
        }
        ok = CheckResult(dev.WaitIdle(), "WaitIdle(destroy)") && ok;
        dev.Poll();
        return ok;
    }

private:
    bool CreateInternal(rhi::IDevice& dev) noexcept {
        rhi::TextureDesc td{};
        td.dimension = rhi::TextureDimension::Dim2D;
        td.extent = {kFrameWidth, kFrameHeight, 1u};
        td.mipLevels = 1u;
        td.arrayLayers = 1u;
        td.sampleCount = 1u;
        td.format = rhi::Format::RGBA8Unorm;
        td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
        auto texRes = dev.CreateTexture(td);
        if (!CheckResult(texRes, "CreateTexture(color)")) {
            return false;
        }
        colorTex = texRes.Value();

        rhi::TextureViewDesc vd{};
        auto viewRes = dev.CreateTextureView(colorTex, vd);
        if (!CheckResult(viewRes, "CreateTextureView(color)")) {
            return false;
        }
        colorView = viewRes.Value();

        rhi::TextureDesc wtd{};
        wtd.dimension = rhi::TextureDimension::Dim2D;
        wtd.extent = {1u, 1u, 1u};
        wtd.mipLevels = 1u;
        wtd.arrayLayers = 1u;
        wtd.sampleCount = 1u;
        wtd.format = rhi::Format::RGBA8Unorm;
        wtd.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        auto whiteRes = dev.CreateTexture(wtd);
        if (!CheckResult(whiteRes, "CreateTexture(white)")) {
            return false;
        }
        whiteTex = whiteRes.Value();

        rhi::SamplerDesc sd{};
        auto sampRes = dev.CreateSampler(sd);
        if (!CheckResult(sampRes, "CreateSampler")) {
            return false;
        }
        sampler = sampRes.Value();

        rhi::BufferDesc bd{};
        bd.size = static_cast<uint64_t>(kMaxSprites) * sizeof(render::Instance2D);
        bd.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
        bd.memory = rhi::MemoryType::GPUOnly;
        auto bufRes = dev.CreateBuffer(bd);
        if (!CheckResult(bufRes, "CreateBuffer(instance)")) {
            return false;
        }
        instanceBuf = bufRes.Value();

        rhi::PipelineLayoutDesc pld{};
        auto plRes = dev.CreatePipelineLayout(pld);
        if (!CheckResult(plRes, "CreatePipelineLayout")) {
            return false;
        }
        pipeLayout = plRes.Value();

        const auto shaders = OfflineSprite2DShaders();
        auto vsRes = dev.CreateShaderModule({"sprite2d.vert", rhi::ShaderStage::Vertex, "main", shaders.vertex});
        if (!CheckResult(vsRes, "CreateShaderModule(vert)")) {
            return false;
        }
        vs = vsRes.Value();

        auto fsRes = dev.CreateShaderModule({"sprite2d.frag", rhi::ShaderStage::Fragment, "main", shaders.fragment});
        if (!CheckResult(fsRes, "CreateShaderModule(frag)")) {
            return false;
        }
        fs = fsRes.Value();

        // Bind exact 48-byte Instance2D layout (offset 28 as Uint8x4 for WebGL2 compatibility).
        rhi::VertexBufferLayout vbuf{0u, sizeof(render::Instance2D), true};
        rhi::VertexAttribute vattrs[5] = {
            rhi::VertexAttribute{0u, 0u, rhi::VertexFormat::Float32x4, offsetof(render::Instance2D, x)},
            rhi::VertexAttribute{1u, 0u, rhi::VertexFormat::Float32x2, offsetof(render::Instance2D, rotation)},
            rhi::VertexAttribute{2u, 0u, rhi::VertexFormat::Uint8x4, offsetof(render::Instance2D, colorRGBA)},
            rhi::VertexAttribute{3u, 0u, rhi::VertexFormat::Uint8x4, offsetof(render::Instance2D, packedFlags)},
            rhi::VertexAttribute{4u, 0u, rhi::VertexFormat::Float32x4, offsetof(render::Instance2D, u0)},
        };

        auto makePipe = [&](bool blendEnabled, rhi::RenderPipelineHandle& outPipe, const char* tag) -> bool {
            rhi::ColorTargetState colorTarget{};
            colorTarget.format = rhi::Format::RGBA8Unorm;
            colorTarget.writeMask = 0x0Fu;
            colorTarget.blend.enabled = blendEnabled;
            if (blendEnabled) {
                colorTarget.blend.color.srcFactor = rhi::BlendFactor::SrcAlpha;
                colorTarget.blend.color.dstFactor = rhi::BlendFactor::OneMinusSrcAlpha;
                colorTarget.blend.color.operation = rhi::BlendOp::Add;
                colorTarget.blend.alpha.srcFactor = rhi::BlendFactor::One;
                colorTarget.blend.alpha.dstFactor = rhi::BlendFactor::Zero;
                colorTarget.blend.alpha.operation = rhi::BlendOp::Add;
            }
            rhi::RenderPipelineDesc desc{};
            desc.layout = pipeLayout;
            desc.vertexShader = vs;
            desc.fragmentShader = fs;
            desc.vertexLayout.buffers = Span<const rhi::VertexBufferLayout>(&vbuf, 1u);
            desc.vertexLayout.attributes = Span<const rhi::VertexAttribute>(vattrs, 5u);
            desc.primitive.topology = rhi::PrimitiveTopology::TriangleList;
            desc.primitive.cullMode = rhi::CullMode::None;
            desc.colorTargets = Span<const rhi::ColorTargetState>(&colorTarget, 1u);
            auto res = dev.CreateRenderPipeline(desc);
            if (!CheckResult(res, tag)) {
                return false;
            }
            outPipe = res.Value();
            return true;
        };

        return makePipe(false, opaquePipe, "CreateRenderPipeline(opaque)") &&
               makePipe(true, alphaPipe, "CreateRenderPipeline(alpha)");
    }
};

template <typename DeviceType, typename ReadFn>
inline bool RunEquivalenceSuite(DeviceType& device, ReadFn readback, const char* backendName) noexcept {
    if (backendName == nullptr || backendName[0] == '\0') {
        fprintf(stderr, "ERROR RunEquivalenceSuite: empty backendName\n");
        return false;
    }

    const BridgeInfo info = QueryScriptBridgeInfo();
    const StringView src = EmbeddedGameplayDasSource();
    if (info.modeName == nullptr || info.modeName[0] == '\0' ||
        info.gameStateSize != sizeof(GameState) ||
        info.renderBatchSize != sizeof(RenderBatch) ||
        info.pointerSize != sizeof(void*) ||
        info.runtimeCompilerPresent != (info.mode == ScriptMode::Interpreter) ||
        src.Data() == nullptr || src.Size() == 0u) {
        fprintf(stderr, "ERROR RunEquivalenceSuite: invalid BridgeInfo or embedded script\n");
        return false;
    }

    memset(g_capturedFrames, 0, sizeof(g_capturedFrames));
    memset(g_parityScratchFrame, 0, sizeof(g_parityScratchFrame));
    memset(g_capturedFrameHashes, 0, sizeof(g_capturedFrameHashes));

    printf("SUITE backend=%s mode=%s ptrSize=%u stateSize=%u batchSize=%u compiler=%d scriptLen=%u\n",
           backendName, info.modeName, info.pointerSize, info.gameStateSize, info.renderBatchSize,
           info.runtimeCompilerPresent ? 1 : 0, static_cast<unsigned>(src.Size()));

    if (device.PollGlError() != 0u || device.IsContextLost()) {
        fprintf(stderr, "ERROR RunEquivalenceSuite: dirty initial GL state before suite\n");
        return false;
    }

    if (InitializeScriptBridge(src.Data(), static_cast<uint32_t>(src.Size())) != kOk) {
        fprintf(stderr, "InitializeScriptBridge failed\n");
        return false;
    }

    const BridgeEdgeCaseReport edgeReport = GetLastEdgeCaseReport();
    if (!edgeReport.passed || !edgeReport.uuid128RoundTripOk || !edgeReport.uuid128HighBitSensitiveOk ||
        !edgeReport.nullHandleRejectedOk || !edgeReport.staleHandleRejectedOk || !edgeReport.emptyWorldStepOk ||
        !edgeReport.unboundWorldRejectedOk || !edgeReport.errorRollbackParityOk || edgeReport.summaryDigest == 0u) {
        fprintf(stderr, "Bridge edge-case self-checks failed\n");
        ShutdownScriptBridge();
        return false;
    }

    // Negative checks: policy guard, missing worldKey/entity/UUID bindings (zero state pollution).
    const int32_t policyRc = VerifyPolicyGuard();
    const int32_t expectedPolicyRc = info.runtimeCompilerPresent ? kPolicyRejected : kUnsupported;
    if (policyRc != expectedPolicyRc) {
        fprintf(stderr, "VerifyPolicyGuard returned %d, expected %d\n", policyRc, expectedPolicyRc);
        ShutdownScriptBridge();
        return false;
    }
    GameState badState{};
    badState.score = 12345;
    const GameState badStateSnap = badState;
    const int32_t missingRc = ResetGameplay(badState, kDefaultSeed, 0u, kDefaultPlayerEntity);
    const int32_t missingEntityRc = ResetGameplay(badState, kDefaultSeed, kDefaultWorldKey, 0u);
    const int32_t missingUuidHiRc = ResetGameplayUuid128(badState, kDefaultSeed, Uuid128{0u, kDefaultPlayerEntity});
    const int32_t missingUuidLoRc = ResetGameplayUuid128(badState, kDefaultSeed, Uuid128{kDefaultWorldKey, 0u});
    if (missingRc != kMissingBinding || missingEntityRc != kMissingBinding ||
        missingUuidHiRc != kMissingBinding || missingUuidLoRc != kMissingBinding ||
        !BytesEqual(&badState, &badStateSnap, sizeof(GameState))) {
        fprintf(stderr, "ResetGameplay negative checks failed: world=%d entity=%d hi=%d lo=%d\n",
                missingRc, missingEntityRc, missingUuidHiRc, missingUuidLoRc);
        ShutdownScriptBridge();
        return false;
    }
    printf("NEG_CHECKS policyRc=%d missingBindingRc=%d\n", policyRc, missingRc);

    bool ok = false;
    {
        Gpu2DResources gpu{};
        render::Graphics2D graphics;
        render::Batcher2D batcher;

        ok = gpu.Create(device) &&
             CheckResult(graphics.Initialize(g_heap.Context(), 128u, 256u, 384u), "Graphics2D.Initialize") &&
             CheckResult(batcher.Initialize(g_heap.Context(), 128u, 256u, 384u), "Batcher2D.Initialize");

        auto renderAndCapture = [&](const RenderBatch& batch, uint32_t captureSlot, uint32_t tick,
                                    const char* tag, bool doGpuSubmit, uint8_t* customDst = nullptr,
                                    bool emitFrameLog = true) -> bool {
            if (!ValidateRenderBatch(batch)) {
                return false;
            }
            if (doGpuSubmit && customDst == nullptr && captureSlot >= kCaptureCount) {
                fprintf(stderr, "ERROR renderAndCapture: captureSlot=%u out of range\n",
                        static_cast<unsigned>(captureSlot));
                return false;
            }

            graphics.BeginFrame();
            graphics.SetActiveCanvas(1u, render::kWorldCanvasDefaultOrder, 0u, 1u);
            graphics.SetDefaultPipelines(gpu.opaquePipe, gpu.opaquePipe);
            graphics.SetDefaultSampler(gpu.sampler);
            graphics.SetWhiteTexture(gpu.whiteTex);

            const int32_t count = batch.count;
            for (int32_t i = 0; i < count; ++i) {
                const RenderSpriteCmd& cmd = batch.items[i];
                render::DrawSubmitOptions opts{};
                opts.pipeline = (cmd.blendMode == 0) ? gpu.alphaPipe : gpu.opaquePipe;
                opts.sampler = gpu.sampler;
                opts.blendMode = static_cast<uint8_t>(cmd.blendMode == 0 ? render::BlendMode2D::Alpha
                                                                         : render::BlendMode2D::Opaque);
                opts.sortingLayer = static_cast<int16_t>(cmd.sortingLayer);
                opts.zIndex = static_cast<int16_t>(cmd.zIndex);
                opts.entityStableId = static_cast<uint64_t>(cmd.entityId);
                opts.isOpaque = (cmd.blendMode != 0);
                const Rect2 dst(Vec2(cmd.x, cmd.y), Vec2(cmd.w, cmd.h));
                if (!CheckResult(graphics.DrawRect(dst, cmd.colorRGBA, cmd.cornerRadius, cmd.zDepth, opts),
                                 "Graphics2D.DrawRect")) {
                    return false;
                }
            }

            render::BatcherConfig bcfg{};
            bcfg.maxTextureSlots = 4u;
            if (!CheckResult(batcher.Compile(graphics, bcfg), "Batcher2D.Compile")) {
                return false;
            }
            if (batcher.Stats().batchCount == 0u) {
                fprintf(stderr, "ERROR Batcher2D.Compile emitted 0 batches for %d sprites\n", count);
                return false;
            }
            if (!doGpuSubmit) {
                return true;
            }

            render::BatchSubmitConfig scfg{};
            scfg.device = &device;
            scfg.colorTarget = gpu.colorView;
            scfg.targetExtent = {kFrameWidth, kFrameHeight};
            scfg.instanceGpuBuffer = gpu.instanceBuf;
            scfg.initialColorLoadOp = rhi::LoadOp::Clear;
            scfg.clearColor = UnpackClearColor(batch.clearColorRGBA);
            scfg.completeFinalSubmission = true;
            auto submitRes = batcher.SubmitToDevice(graphics, scfg);
            if (!CheckResult(submitRes, "Batcher2D.SubmitToDevice")) {
                return false;
            }
            const uint64_t expectedUploadBytes = static_cast<uint64_t>(count) * sizeof(render::Instance2D);
            const uint64_t maxUploadBytes = static_cast<uint64_t>(kMaxSprites) * sizeof(render::Instance2D);
            if (submitRes.Value().drawCallsEncoded == 0u ||
                submitRes.Value().uploadBytes != expectedUploadBytes ||
                submitRes.Value().uploadBytes > maxUploadBytes) {
                fprintf(stderr, "ERROR SubmitToDevice metrics mismatch draws=%u upload=%llu expected=%llu\n",
                        static_cast<unsigned>(submitRes.Value().drawCallsEncoded),
                        static_cast<unsigned long long>(submitRes.Value().uploadBytes),
                        static_cast<unsigned long long>(expectedUploadBytes));
                return false;
            }

            uint8_t* dstPtr = (customDst != nullptr) ? customDst : g_capturedFrames[captureSlot];
            memset(dstPtr, 0, kFrameBytes);
            Span<rhi::u8> dst(dstPtr, kFrameBytes);
            if (!CheckResult(readback(device, gpu.colorTex, dst), "Readback")) {
                return false;
            }
            const rhi::u32 stepGlErr = device.PollGlError();
            if (stepGlErr != 0u || device.IsContextLost()) {
                fprintf(stderr, "ERROR WebGL2 after capture tag=%s glErr=%u lost=%d\n",
                        tag, stepGlErr, device.IsContextLost() ? 1 : 0);
                return false;
            }
            const uint64_t pixelHash = Hash64(dstPtr, kFrameBytes, UINT64_C(0xE02A0701));
            const uint32_t distinctColors = CountDistinctColorsCapped(dstPtr, kFrameBytes, kMinVisibleColors);
            if (pixelHash == 0u || distinctColors < kMinVisibleColors) {
                fprintf(stderr, "ERROR Readback content guard failed tag=%s hash=%016llx colors=%u\n",
                        tag, static_cast<unsigned long long>(pixelHash), static_cast<unsigned>(distinctColors));
                return false;
            }
            if (emitFrameLog) {
                g_capturedFrameHashes[captureSlot] = pixelHash;
                printf("FRAME tag=%s tick=%u sprites=%d batches=%u draws=%u uploadBytes=%llu orderHash=%016llx "
                       "batchHash=%016llx pixelHash=%016llx\n",
                       tag, static_cast<unsigned>(tick), count,
                       static_cast<unsigned>(batcher.Stats().batchCount),
                       static_cast<unsigned>(submitRes.Value().drawCallsEncoded),
                       static_cast<unsigned long long>(submitRes.Value().uploadBytes),
                       static_cast<unsigned long long>(batcher.LastOrderHash()),
                       static_cast<unsigned long long>(batch.batchChecksum),
                       static_cast<unsigned long long>(pixelHash));
            }
            return true;
        };

        // Pre-primary bad-tick and stale-handle rollback checks on an isolated state so primaryTrace stays clean.
        if (ok) {
            GameState badTickState{};
            if (ResetGameplay(badTickState, kDefaultSeed, kDefaultWorldKey, kDefaultPlayerEntity) != kOk) {
                fprintf(stderr, "ResetGameplay(badTickState) failed\n");
                ok = false;
            } else {
                const GameState snap = badTickState;
                RenderBatch dummyBatch{};
                const int32_t badTickRc = StepGameplay(badTickState, 99, InputSample{}, dummyBatch);
                const bool bad99Ok = (badTickRc == kBadTick) &&
                                     BytesEqual(&badTickState, &snap, sizeof(GameState)) &&
                                     (dummyBatch.count == 0) && (dummyBatch.batchChecksum == 0u);
                const int32_t bad0Rc = StepGameplay(badTickState, 0, InputSample{}, dummyBatch);
                const int32_t badNegRc = StepGameplay(badTickState, -1, InputSample{}, dummyBatch);
                const EntityHandle staleHandle = EntityHandle::FromU64(kDefaultPlayerEntity ^ (UINT64_C(1) << 32u));
                const int32_t staleRc =
                    StepGameplayWithHandleCheck(badTickState, 1, InputSample{}, dummyBatch, staleHandle);
                const int32_t nullHandleRc =
                    StepGameplayWithHandleCheck(badTickState, 1, InputSample{}, dummyBatch, kNullEntityHandle);
                if (!bad99Ok || bad0Rc != kBadTick || badNegRc != kBadTick ||
                    staleRc != kStaleEntityHandle || nullHandleRc != kMissingBinding ||
                    !BytesEqual(&badTickState, &snap, sizeof(GameState))) {
                    fprintf(stderr, "Pre-run rollback checks failed: bad99=%d bad0=%d badNeg=%d stale=%d null=%d\n",
                            badTickRc, bad0Rc, badNegRc, staleRc, nullHandleRc);
                    ok = false;
                }
                printf("BAD_TICK_RC=%d\n", badTickRc);
            }
        }

        // Primary 80-tick deterministic run.
        g_primaryTrace = StepDigestTrace{};
        GameState primaryFinalState{};
        uint64_t primaryTrajectoryHash = 0u;
        uint64_t tick48StateChecksum = 0u;
        if (ok) {
            GameState state{};
            if (ResetGameplay(state, kDefaultSeed, kDefaultWorldKey, kDefaultPlayerEntity) != kOk) {
                fprintf(stderr, "ResetGameplay failed\n");
                ok = false;
            }

            uint64_t trajectoryHash = UINT64_C(14695981039346656037);
            uint32_t nextCaptureIdx = 0u;
            bool panicVerified = false;

            for (uint32_t tick = 1u; ok && tick <= kTotalTicks; ++tick) {
                const InputSample in = DeterministicInputForTick(tick, false);
                RenderBatch batch{};
                const int32_t rc = StepGameplay(state, static_cast<int32_t>(tick), in, batch);
                if (rc != kOk) {
                    fprintf(stderr, "StepGameplay tick=%u failed rc=%d\n", static_cast<unsigned>(tick), rc);
                    ok = false;
                    break;
                }
                if (!ValidateGameStateInvariants(state, static_cast<int32_t>(tick)) || !ValidateRenderBatch(batch)) {
                    ok = false;
                    break;
                }
                const StepDigest stepDig = GetLastStepDigest();
                if (stepDig.tick != static_cast<int32_t>(tick) || stepDig.rc != kOk ||
                    stepDig.scriptStateChecksum != state.stateChecksum ||
                    stepDig.scriptBatchChecksum != batch.batchChecksum ||
                    stepDig.canonicalStateDigest != ComputeCanonicalGameStateDigest(state) ||
                    stepDig.canonicalBatchDigest != ComputeCanonicalRenderBatchDigest(batch)) {
                    fprintf(stderr, "ERROR StepDigest parity mismatch at tick=%u\n", static_cast<unsigned>(tick));
                    ok = false;
                    break;
                }

                // Mix per-tick state & batch checksums into trajectory fingerprint.
                const uint64_t words[2] = {state.stateChecksum, batch.batchChecksum};
                trajectoryHash = Hash64(words, sizeof(words), trajectoryHash);

                if (tick == kPerturbCaptureTick) {
                    tick48StateChecksum = state.stateChecksum;
                }

                const bool isCapture = (nextCaptureIdx < 4u && tick == kCaptureTicks[nextCaptureIdx]);
                const char* tag = (nextCaptureIdx == 0u)   ? "tick01"
                                  : (nextCaptureIdx == 1u) ? "tick24"
                                  : (nextCaptureIdx == 2u) ? "tick48"
                                                           : "tick80";
                ok = renderAndCapture(batch, nextCaptureIdx, tick, tag, isCapture);
                if (isCapture) {
                    printf("TICK_STATE tick=%u score=%d hp=%d stamina=%d coins=%d hits=%d px=%d py=%d "
                           "status=%d stateHash=%016llx\n",
                           static_cast<unsigned>(tick), state.score, state.hp, state.stamina,
                           state.coinsCollected, state.enemiesHit, state.playerX, state.playerY,
                           state.status, static_cast<unsigned long long>(state.stateChecksum));
                    ++nextCaptureIdx;
                }

                // Inject panic at tick 30 and verify zero state corruption + clean continuation at tick 31.
                if (ok && tick == kPanicInjectTick) {
                    const uint64_t beforeHash = state.stateChecksum;
                    const GameState snapshot = state;
                    const int32_t panicRc = TriggerScriptPanic(state);
                    const bool unchanged = (memcmp(&state, &snapshot, sizeof(GameState)) == 0) &&
                                           (state.stateChecksum == beforeHash);
                    printf("PANIC_RECOVERY tick=%u panicRc=%d unchanged=%d\n",
                           static_cast<unsigned>(tick), panicRc, unchanged ? 1 : 0);
                    if (panicRc != kScriptPanic || !unchanged) {
                        ok = false;
                    } else {
                        panicVerified = true;
                    }
                }
            }
            printf("TRAJECTORY ticks=%u finalScore=%d finalHp=%d coins=%d hits=%d panicOk=%d trajectoryHash=%016llx\n",
                   static_cast<unsigned>(kTotalTicks), state.score, state.hp, state.coinsCollected,
                   state.enemiesHit, panicVerified ? 1 : 0,
                   static_cast<unsigned long long>(trajectoryHash));
            g_primaryTrace = GetLastStepTrace();
            primaryFinalState = state;
            primaryTrajectoryHash = trajectoryHash;
            ok = ok && panicVerified && (nextCaptureIdx == 4u) &&
                 (g_primaryTrace.count == kTotalTicks) && (g_primaryTrace.totalRecorded == kTotalTicks);
        }

        // In-process deterministic replay parity: repeat all 80 ticks and re-render tick 80 on live WebGL2 GPU
        // into scratch storage to verify 100% trace parity + 0-pixel-diff GPU repeatability.
        if (ok) {
            GameState replayState{};
            uint64_t replayTrajectoryHash = UINT64_C(14695981039346656037);
            if (ResetGameplay(replayState, kDefaultSeed, kDefaultWorldKey, kDefaultPlayerEntity) != kOk) {
                fprintf(stderr, "ResetGameplay(replay) failed\n");
                ok = false;
            }
            for (uint32_t tick = 1u; ok && tick <= kTotalTicks; ++tick) {
                const InputSample in = DeterministicInputForTick(tick, false);
                RenderBatch batch{};
                if (StepGameplay(replayState, static_cast<int32_t>(tick), in, batch) != kOk) {
                    ok = false;
                    break;
                }
                const uint64_t words[2] = {replayState.stateChecksum, batch.batchChecksum};
                replayTrajectoryHash = Hash64(words, sizeof(words), replayTrajectoryHash);
                const bool submitTick80 = (tick == kTotalTicks);
                ok = renderAndCapture(batch, 3u, tick, "replay80", submitTick80, g_parityScratchFrame, false);
            }
            if (ok) {
                const StepDigestTrace& replayTrace = GetLastStepTrace();
                const StepDivergenceReport cmp = CompareStepTraces(g_primaryTrace, replayTrace);
                const bool stateMatch = BytesEqual(&replayState, &primaryFinalState, sizeof(GameState)) &&
                                        (replayTrajectoryHash == primaryTrajectoryHash);
                const bool gpuRepeatMatch = BytesEqual(g_parityScratchFrame, g_capturedFrames[3u], kFrameBytes);
                const rhi::u32 parityGlErr = device.PollGlError();
                if (!cmp.identical || !stateMatch || !gpuRepeatMatch || parityGlErr != 0u || device.IsContextLost()) {
                    char summary[256]{};
                    (void)FormatDivergenceSummary(cmp, summary, sizeof(summary));
                    fprintf(stderr, "ERROR DETERMINISM_PARITY failed: %s stateMatch=%d gpuMatch=%d glErr=%u\n",
                            summary, stateMatch ? 1 : 0, gpuRepeatMatch ? 1 : 0, parityGlErr);
                    ok = false;
                } else {
                    printf("DETERMINISM_PARITY ticks=%u traceIdentical=1 stateMatch=1 gpuRepeatDiffBytes=0 glErr=0\n",
                           static_cast<unsigned>(kTotalTicks));
                }
            }
        }

        // Controlled negative run: perturb input at tick 12 and render tick 48 to prove pixels react to script input.
        if (ok) {
            GameState negState{};
            if (ResetGameplay(negState, kDefaultSeed, kDefaultWorldKey, kDefaultPlayerEntity) != kOk) {
                ok = false;
            }
            for (uint32_t tick = 1u; ok && tick <= kPerturbCaptureTick; ++tick) {
                const InputSample in = DeterministicInputForTick(tick, true);
                RenderBatch batch{};
                if (StepGameplay(negState, static_cast<int32_t>(tick), in, batch) != kOk) {
                    ok = false;
                    break;
                }
                const bool isCap = (tick == kPerturbCaptureTick);
                ok = renderAndCapture(batch, 4u, tick, "perturbed48", isCap);
            }
            const bool stateDiffers = (negState.stateChecksum != tick48StateChecksum);
            const bool pixelDiffers = (g_capturedFrameHashes[4u] != g_capturedFrameHashes[2u]);
            printf("NEGATIVE_PERTURB tick=%u stateHash=%016llx basePixelHash=%016llx negPixelHash=%016llx differs=%d\n",
                   static_cast<unsigned>(kPerturbCaptureTick),
                   static_cast<unsigned long long>(negState.stateChecksum),
                   static_cast<unsigned long long>(g_capturedFrameHashes[2u]),
                   static_cast<unsigned long long>(g_capturedFrameHashes[4u]),
                   pixelDiffers ? 1 : 0);
            ok = ok && stateDiffers && pixelDiffers;
        }

        const bool destroyed = gpu.Destroy(device);
        const bool devClean = DeviceCountsClean(device);
        const rhi::u32 teardownGlErr = device.PollGlError();
        if (teardownGlErr != 0u || device.IsContextLost()) {
            fprintf(stderr, "ERROR WebGL2 after teardown glErr=%u lost=%d\n",
                    teardownGlErr, device.IsContextLost() ? 1 : 0);
            ok = false;
        }
        ok = ok && destroyed && devClean;
    }

    ShutdownScriptBridge();
    {
        GameState postShutdown{};
        RenderBatch postBatch{};
        const int32_t resetAfterShutdown =
            ResetGameplay(postShutdown, kDefaultSeed, kDefaultWorldKey, kDefaultPlayerEntity);
        const int32_t stepAfterShutdown = StepGameplay(postShutdown, 1, InputSample{}, postBatch);
        if (resetAfterShutdown != kNotReady || stepAfterShutdown != kNotReady) {
            fprintf(stderr, "ERROR post-shutdown guard failed: reset=%d step=%d\n",
                    resetAfterShutdown, stepAfterShutdown);
            ok = false;
        }
    }
    return ok;
}

} // namespace nova::aot_test
