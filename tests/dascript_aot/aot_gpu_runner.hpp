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

inline HeapAllocator g_heap;
inline uint8_t g_capturedFrames[kCaptureCount][kFrameBytes]{};
inline uint64_t g_capturedFrameHashes[kCaptureCount]{};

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

    bool Create(rhi::IDevice& dev) noexcept {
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
        return ok;
    }
};

template <typename DeviceType, typename ReadFn>
inline bool RunEquivalenceSuite(DeviceType& device, ReadFn readback, const char* backendName) noexcept {
    const BridgeInfo info = QueryScriptBridgeInfo();
    const StringView src = EmbeddedGameplayDasSource();
    printf("SUITE backend=%s mode=%s ptrSize=%u stateSize=%u batchSize=%u compiler=%d scriptLen=%u\n",
           backendName, info.modeName, info.pointerSize, info.gameStateSize, info.renderBatchSize,
           info.runtimeCompilerPresent ? 1 : 0, static_cast<unsigned>(src.Size()));

    if (InitializeScriptBridge(src.Data(), static_cast<uint32_t>(src.Size())) != kOk) {
        fprintf(stderr, "InitializeScriptBridge failed\n");
        return false;
    }

    // Negative checks: policy guard, missing worldKey/entity binding, bad tick.
    const int32_t policyRc = VerifyPolicyGuard();
    const int32_t expectedPolicyRc = info.runtimeCompilerPresent ? kPolicyRejected : kUnsupported;
    if (policyRc != expectedPolicyRc) {
        fprintf(stderr, "VerifyPolicyGuard returned %d, expected %d\n", policyRc, expectedPolicyRc);
        ShutdownScriptBridge();
        return false;
    }
    GameState badState{};
    const int32_t missingRc = ResetGameplay(badState, kDefaultSeed, 0u, kDefaultPlayerEntity);
    if (missingRc != kMissingBinding) {
        fprintf(stderr, "ResetGameplay(worldKey=0) returned %d, expected %d\n", missingRc, kMissingBinding);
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
                                    const char* tag, bool doGpuSubmit) -> bool {
            graphics.BeginFrame();
            graphics.SetActiveCanvas(1u, render::kWorldCanvasDefaultOrder, 0u, 1u);
            graphics.SetDefaultPipelines(gpu.opaquePipe, gpu.opaquePipe);
            graphics.SetDefaultSampler(gpu.sampler);
            graphics.SetWhiteTexture(gpu.whiteTex);

            const int32_t count = (batch.count >= 0 && batch.count <= static_cast<int32_t>(kMaxSprites))
                                      ? batch.count
                                      : 0;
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

            Span<rhi::u8> dst(g_capturedFrames[captureSlot], kFrameBytes);
            if (!CheckResult(readback(device, gpu.colorTex, dst), "Readback")) {
                return false;
            }
            const uint64_t pixelHash = Hash64(g_capturedFrames[captureSlot], kFrameBytes, UINT64_C(0xE02A0701));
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
            return true;
        };

        // Primary 80-tick deterministic run.
        if (ok) {
            GameState state{};
            if (ResetGameplay(state, kDefaultSeed, kDefaultWorldKey, kDefaultPlayerEntity) != kOk) {
                fprintf(stderr, "ResetGameplay failed\n");
                ok = false;
            }
            // Bad tick check before tick 1.
            RenderBatch dummyBatch{};
            const int32_t badTickRc = StepGameplay(state, 99, InputSample{}, dummyBatch);
            if (badTickRc != kBadTick) {
                fprintf(stderr, "StepGameplay(badTick=99) returned %d, expected %d\n", badTickRc, kBadTick);
                ok = false;
            }
            printf("BAD_TICK_RC=%d\n", badTickRc);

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

                // Mix per-tick state & batch checksums into trajectory fingerprint.
                const uint64_t words[2] = {state.stateChecksum, batch.batchChecksum};
                trajectoryHash = Hash64(words, sizeof(words), trajectoryHash);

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
            ok = ok && panicVerified && (nextCaptureIdx == 4u);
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
            const bool pixelDiffers = (g_capturedFrameHashes[4u] != g_capturedFrameHashes[2u]);
            printf("NEGATIVE_PERTURB tick=%u stateHash=%016llx basePixelHash=%016llx negPixelHash=%016llx differs=%d\n",
                   static_cast<unsigned>(kPerturbCaptureTick),
                   static_cast<unsigned long long>(negState.stateChecksum),
                   static_cast<unsigned long long>(g_capturedFrameHashes[2u]),
                   static_cast<unsigned long long>(g_capturedFrameHashes[4u]),
                   pixelDiffers ? 1 : 0);
            ok = ok && pixelDiffers;
        }

        const bool destroyed = gpu.Destroy(device);
        const bool devClean = DeviceCountsClean(device);
        ok = ok && destroyed && devClean;
    }

    ShutdownScriptBridge();
    return ok;
}

} // namespace nova::aot_test
