#pragma once

#include <atomic>
#include <math.h>
#include "live_vfx_backend.hpp"
#include "renderer_2d.hpp"
#include "vfx_cpu_runtime.hpp"

namespace nova::runtime2d::internal {

// NEF1 uses 1 / stepHz rather than a rounded number of ns per step. Keep
// elapsed ns * Hz in the slot so even whole overdue steps survive a capped
// frame. A new play never inherits another instance's phase or backlog.
struct LiveVfxClock {
    static constexpr uint64_t kUnitsPerStep = UINT64_C(1000000000);
    static constexpr uint32_t kMaxStepsPerFrame = 4u;
    uint64_t pending = 0;
    uint16_t stepHz = 0;

    [[nodiscard]] bool Plan(uint64_t dtNs, uint32_t& steps, uint64_t& nextPending) const noexcept {
        steps = 0;
        nextPending = pending;
        if (dtNs == 0) return true;
        if (stepHz == 0 || dtNs > (UINT64_MAX - pending) / stepHz) return false;
        const uint64_t total = pending + dtNs * stepHz;
        const uint64_t due = total / kUnitsPerStep;
        steps = due > kMaxStepsPerFrame ? kMaxStepsPerFrame : static_cast<uint32_t>(due);
        nextPending = total - steps * kUnitsPerStep;
        return true;
    }
};

// One counter per linked runtime, shared by all apps. Relaxed ordering only
// reserves unique keys. Backend submission and retirement remain serialized.
[[nodiscard]] inline uint64_t ReserveLiveVfxLeaseKey(std::atomic<uint64_t>& last) noexcept {
    uint64_t observed = last.load(std::memory_order_relaxed);
    while (observed != UINT64_MAX) {
        if (last.compare_exchange_weak(observed, observed + 1u, std::memory_order_relaxed)) {
            return observed + 1u;
        }
    }
    return 0u;
}

// A lease is owned by exactly one live slot, including during compact/move and
// rollback. Keep the request after device loss to rebuild from absolute age.
class LiveGpuBurst {
public:
    LiveGpuBurst() noexcept = default;
    ~LiveGpuBurst() { Detach(); }
    LiveGpuBurst(const LiveGpuBurst&) = delete;
    LiveGpuBurst& operator=(const LiveGpuBurst&) = delete;
    LiveGpuBurst(LiveGpuBurst&& other) noexcept { *this = std::move(other); }
    LiveGpuBurst& operator=(LiveGpuBurst&& other) noexcept {
        if (&other != this) {
            Detach();
            m_backend = other.m_backend;
            m_leaseKey = other.m_leaseKey;
            m_request = other.m_request;
            m_renderer = other.m_renderer;
            m_image = other.m_image;
            m_lastCommittedStep = other.m_lastCommittedStep;
            m_stoppedBeforeBirth = other.m_stoppedBeforeBirth;
            m_origin = other.m_origin;
            m_order = other.m_order;
            other.m_backend = {};
            other.m_leaseKey = 0u;
            other.m_request = {};
            other.m_image = {};
        }
        return *this;
    }

    [[nodiscard]] bool Active() const noexcept { return m_request.instanceId != 0u; }
    [[nodiscard]] bool Finished() const noexcept {
        return m_stoppedBeforeBirth || m_request.step >= m_request.EndStep();
    }
    [[nodiscard]] bool AcceptsTailPolicy(bool keepTail) const noexcept {
        return m_request.historyCapacity == 0u || m_request.keepTail == keepTail;
    }
    // This layout has exactly one birth. A stop before its committed birth
    // drains immediately. Once born, both source and retained history survive
    // until their natural expiry, including across a detached backend.
    void StopEmission() noexcept {
        if (m_lastCommittedStep < m_request.firstStep) m_stoppedBeforeBirth = true;
    }
    void SetOrigin(Vec2 origin) noexcept { m_origin = origin; }
    void Advance(uint32_t steps) noexcept { m_request.step += steps; }

    void Detach() noexcept {
        if (m_backend.IsBound()) {
            if (m_image.texture.IsValid()) {
                m_renderer->InvalidateExternalTextureView(m_image.texture);
            }
            m_backend.retire(m_backend.context, m_leaseKey, m_request.playGeneration);
            m_leaseKey = 0u;
            m_backend = {};
            m_image = {};
        }
    }

    // Checks the whole plan before touching the backend. This executor cannot
    // drop curves, feedback edges, secondary outputs or unsupported history.
    [[nodiscard]] Result<void> Start(const vfx::Nef1Plan& plan, const LiveVfxBackend& backend,
                                     Renderer2D& renderer, uint64_t world, uint64_t id,
                                     uint32_t generation, Vec2 origin, vfx::VfxPlayOptions options = {}) noexcept {
        if (plan.Nodes().Size() != 1u || plan.Outputs().Size() != 1u || plan.Bursts().Size() != 1u ||
            !plan.AlphaKeys().IsEmpty()) {
            return Unsupported();
        }
        return StartNode(plan, 0u, backend, renderer, world, id, generation, origin, options);
    }

    // Starts one eligible node inside a single- or multi-node NEF1 plan on the live GPU burst path
    // under the shared (world, instanceId, playGeneration) identity.
    [[nodiscard]] Result<void> StartNode(const vfx::Nef1Plan& plan, uint32_t nodeRow, const LiveVfxBackend& backend,
                                         Renderer2D& renderer, uint64_t world, uint64_t id,
                                         uint32_t generation, Vec2 origin, vfx::VfxPlayOptions options = {}) noexcept {
        if (!backend.IsBound() || nodeRow >= plan.Nodes().Size()) {
            return Unsupported();
        }
        auto node = plan.Nodes()[nodeRow];
        if (node.outputs.count != 1u || node.bursts.count != 1u || node.alphaKeys.count != 0u ||
            node.deathEdges.count != 0u) {
            return Unsupported();
        }
        const uint32_t outputRow = node.outputs.first;
        const uint32_t burstRow = node.bursts.first;
        if (outputRow >= plan.Outputs().Size() || burstRow >= plan.Bursts().Size()) {
            return Unsupported();
        }
        const auto& outRow = plan.Outputs()[outputRow];
        if ((outRow.bundledCandidates & vfx::Nef1Path_Compute) == 0u) {
            return Unsupported();
        }
        // Work on local transport values. The shared plan and shader layout stay immutable.
        node.velX *= options.scale;
        node.velY *= options.scale;
        node.speedLimit *= options.scale;
        node.sizeX *= options.scale;
        node.sizeY *= options.scale;
        const auto& hdr = plan.Header();
        auto burst = plan.Bursts()[burstRow];
        burst.count = options.Count(burst.count);
        const bool trail = outRow.kind == static_cast<uint8_t>(vfx::Nef1OutputKind::Trail);
        const vfx::Nef1HistoryRow* history = nullptr;
        if (trail) {
            if (outRow.historyRow < 0 || static_cast<size_t>(outRow.historyRow) >= plan.Histories().Size()) {
                return Unsupported();
            }
            history = &plan.Histories()[static_cast<size_t>(outRow.historyRow)];
        } else if (outRow.historyRow >= 0) {
            return Unsupported();
        }
        const bool timed = trail || burst.firstTimeNs != 0u;
        vfx::Nef1TimedWindow window{};
        if (timed && (!backend.supportsTimedTrail ||
                      !vfx::ResolveTimedWindow(node, burst, history, hdr.stepHz, window))) return Unsupported();
        const uint32_t layout = timed ? vfx::kNef1TimedLayoutV1 : vfx::kNef1BurstLayoutV1;
        const auto digest = timed ? vfx::Nef1TimedLayoutDigest() : vfx::Nef1BurstLayoutDigest();
        bool knownLayout = false;
        for (const auto& variant : plan.Variants()) {
            if (variant.outputRow == outputRow && variant.pathBit == vfx::Nef1Path_Compute &&
                variant.layoutId == layout && variant.variantDigest == digest) {
                knownLayout = true;
            }
        }
        if (!knownLayout || outRow.localOrder < INT16_MIN || outRow.localOrder > INT16_MAX) {
            return Unsupported();
        }
        if (burst.count == 0u || burst.count > node.maxParticles || burst.count > 4096u ||
            !isfinite(origin.x) || !isfinite(origin.y)) {
            return Unsupported();
        }
        uint64_t life = 0u;
        if (!vfx::CheckedLifetimeNsToSteps(node.lifetimeNs, hdr.stepHz, life) || life == 0u || life > UINT32_MAX) {
            return Unsupported();
        }
        const double speed = hypot(static_cast<double>(node.velX), static_cast<double>(node.velY));
        const double capped = node.speedLimit > 0.0f && speed > node.speedLimit ? node.speedLimit : speed;
        const double diameter = trail ? history->width * options.scale : hypot(static_cast<double>(node.sizeX), node.sizeY);
        const double span = diameter +
                            2.0 * capped * static_cast<double>(life - 1u) / hdr.stepHz + 2.0;
        if (!isfinite(span) || span > 1024.0) {
            return Unsupported();
        }
        const uint32_t side = (static_cast<uint32_t>(ceil(span)) + 1u) & ~1u;
        m_request = {id, world, hdr.assetGuid, 0u, renderer.DeviceGeneration(), generation,
                     burst.count, static_cast<uint32_t>(life), hdr.stepHz, side, node.velX, node.velY,
                     node.sizeX, node.sizeY, node.angularVelocity, node.speedLimit};
        m_request.firstStep = window.first;
        if (history) {
            m_request.historyCapacity = history->capacity;
            m_request.historyLifetimeSteps = window.historyLife;
            m_request.historySpacing = history->spacing * options.scale;
            m_request.historyWidth = history->width * options.scale;
            m_request.keepTail = (history->flags & vfx::Nef1HistoryFlag_KeepTail) != 0u;
        }
        m_order = outRow.localOrder;
        m_origin = origin;
        m_renderer = &renderer;
        // A successful play receipt requires a working consumer, not merely
        // capability bits. Retain its first frame for the first extraction.
        const auto rc = Evaluate(backend);
        if (rc.IsErr()) {
            Detach();
            m_request = {};
        }
        return rc;
    }

    // Detaches any lease tied to a retired device generation and prepares for rebuild on the new generation.
    void ResetForDeviceGeneration(uint64_t newDeviceGeneration, Renderer2D* newRenderer = nullptr) noexcept {
        Detach();
        m_image = {};
        if (newRenderer != nullptr) {
            m_renderer = newRenderer;
        }
        if (m_request.instanceId != 0u && newDeviceGeneration != 0u) {
            m_request.deviceGeneration = newDeviceGeneration;
        }
    }

    [[nodiscard]] Result<void> Draw(render::Graphics2D& graphics, const LiveVfxBackend& backend,
                                    uint64_t stableOrder) noexcept {
        auto ready = Evaluate(backend);
        if (ready.IsErr()) return ready;
        return DrawPrepared(graphics, stableOrder, *m_renderer, m_request.worldKey, m_request.instanceId,
                            m_request.playGeneration);
    }

    [[nodiscard]] Result<void> PrepareImage(const LiveVfxBackend& backend) noexcept { return Evaluate(backend); }

    [[nodiscard]] uint64_t CurrentStep() const noexcept { return m_request.step; }
    [[nodiscard]] uint64_t LastCommittedStep() const noexcept { return m_lastCommittedStep; }
    [[nodiscard]] uint64_t LeaseKey() const noexcept { return m_leaseKey; }
    [[nodiscard]] uint64_t DeviceGeneration() const noexcept { return m_request.deviceGeneration; }
    [[nodiscard]] uint32_t PlayGeneration() const noexcept { return m_request.playGeneration; }
    [[nodiscard]] uint64_t InstanceId() const noexcept { return m_request.instanceId; }
    [[nodiscard]] uint64_t WorldKey() const noexcept { return m_request.worldKey; }
    [[nodiscard]] uint32_t ParticleCount() const noexcept { return m_request.particleCount; }
    [[nodiscard]] uint32_t TextureSide() const noexcept { return m_request.textureSide; }
    [[nodiscard]] Vec2 Origin() const noexcept { return m_origin; }
    [[nodiscard]] int32_t LocalOrder() const noexcept { return m_order; }
    [[nodiscard]] uint32_t LastDispatchCount() const noexcept { return m_image.dispatchCount; }
    [[nodiscard]] bool IsBoundToBackend() const noexcept { return m_backend.IsBound(); }
    [[nodiscard]] rhi::TextureHandle PreparedTexture() const noexcept { return m_image.texture; }

    // All cameras consume the image published by the primary extraction. Reading it cannot acquire
    // a second lease, run compute, advance history or retire a texture used by the primary stream.
    [[nodiscard]] Result<void> ReadPrepared(const Renderer2D& renderer, uint64_t worldKey, uint64_t instanceId,
                                            uint32_t playGeneration, Rect2& dst) const noexcept {
        if (!Active() || !m_backend.IsBound() || m_renderer != &renderer || renderer.IsDeviceLost() ||
            m_request.worldKey != worldKey || m_request.instanceId != instanceId ||
            m_request.playGeneration != playGeneration || m_request.deviceGeneration != renderer.DeviceGeneration() ||
            !m_image.texture.IsValid() || m_image.deviceGeneration != m_request.deviceGeneration ||
            m_leaseKey == 0u || m_image.instanceId != m_leaseKey || m_image.playGeneration != playGeneration ||
            m_image.step != m_request.step || m_image.step != m_lastCommittedStep) {
            return Error{ErrorCode::StaleLease, "LiveVfx", "GPU image not prepared for this view"};
        }
        const float side = static_cast<float>(m_request.textureSide);
        dst = Rect2(Vec2(m_origin.x - side * 0.5f, m_origin.y - side * 0.5f), Vec2(side, side));
        return {};
    }

    [[nodiscard]] Result<void> DrawPrepared(render::Graphics2D& graphics, uint64_t stableOrder,
                                            const Renderer2D& renderer, uint64_t worldKey, uint64_t instanceId,
                                            uint32_t playGeneration) const noexcept {
        return DrawPreparedStyled(graphics, stableOrder, renderer, worldKey, instanceId, playGeneration,
                                  0xFFFFFFFFu, 1.0f, nullptr, 0.0f);
    }

    // Read-only styled draw for multi-camera reuse with dynamic tint, uniform scale, and socket transform.
    [[nodiscard]] Result<void> DrawPreparedStyled(render::Graphics2D& graphics, uint64_t stableOrder,
                                                  const Renderer2D& renderer, uint64_t worldKey, uint64_t instanceId,
                                                  uint32_t playGeneration, uint32_t tintRgba, float uniformScale,
                                                  const Vec2* originOverride = nullptr,
                                                  float rotationRad = 0.0f) const noexcept {
        if (!isfinite(uniformScale) || uniformScale <= 0.0f || !isfinite(rotationRad)) {
            return Error{ErrorCode::InvalidArgument, "LiveVfx", "invalid GPU image style override"};
        }
        Rect2 dst{};
        const auto checked = ReadPrepared(renderer, worldKey, instanceId, playGeneration, dst);
        if (!checked) return checked;
        const Vec2 center = originOverride != nullptr ? *originOverride : m_origin;
        if (!isfinite(center.x) || !isfinite(center.y)) {
            return Error{ErrorCode::InvalidArgument, "LiveVfx", "non-finite GPU image origin"};
        }
        const float side = static_cast<float>(m_request.textureSide) * uniformScale;
        dst = Rect2(Vec2(center.x - side * 0.5f, center.y - side * 0.5f), Vec2(side, side));
        render::DrawSubmitOptions opts{};
        opts.pipeline = m_renderer->QuadPremulPipeline();
        opts.sampler = m_renderer->NearestSampler();
        opts.blendMode = static_cast<uint8_t>(render::BlendMode2D::PremultipliedAlpha);
        opts.sortingLayer = 2;
        opts.zIndex = static_cast<int16_t>(m_order);
        opts.explicitStableOrder = stableOrder;
        opts.entityStableId = m_request.instanceId;
        return graphics.DrawImage(m_image.texture, Rect2(Vec2(0, 0), Vec2(1, 1)), dst, rotationRad, 0.35f,
                                  tintRgba, opts);
    }

private:
    static Error Unsupported() noexcept {
        return Error{ErrorCode::UnsupportedPlatform, StringView("LiveVfx"), StringView("unsupported GPU plan"), 0u};
    }

    [[nodiscard]] Result<void> Evaluate(const LiveVfxBackend& backend) noexcept {
        if (!backend.IsBound() || (m_request.IsTimed() && !backend.supportsTimedTrail)) return Unsupported();
        const uint64_t generation = m_renderer->DeviceGeneration();
        if (m_request.deviceGeneration != generation) {
            Detach();
            m_request.deviceGeneration = generation;
        }
        if (m_backend.IsBound() && m_image.texture.IsValid() && m_image.step == m_request.step) {
            return Result<void>::Success();
        }
        LiveVfxDispatch transport = m_request;
        if (!m_backend.IsBound()) {
            static std::atomic<uint64_t> lastKey{0u};
            transport.instanceId = ReserveLiveVfxLeaseKey(lastKey);
            if (transport.instanceId == 0u) {
                return Error{ErrorCode::OutOfCapacity, "LiveVfx", "GPU lease keys exhausted"};
            }
            const auto ready = backend.prepare(backend.context, transport);
            if (ready.IsErr()) return ready;
            m_leaseKey = transport.instanceId;
            m_backend = backend;
        }
        transport.instanceId = m_leaseKey;
        auto frame = m_backend.dispatchDraw(m_backend.context, transport);
        if (frame.IsErr()) return frame.GetError();
        const auto& image = frame.Value();
        if (!image.texture.IsValid() || image.instanceId != m_leaseKey || image.step != m_request.step ||
            image.deviceGeneration != generation || image.playGeneration != m_request.playGeneration ||
            image.dispatchCount == 0u || image.drawCount == 0u ||
            (m_image.texture.IsValid() && image.texture != m_image.texture)) {
            return Error{ErrorCode::InvalidState, StringView("LiveVfx"), StringView("stale GPU output"), 0u};
        }
        const auto mark = m_renderer->MarkLiveVfxColorTarget(image.texture, m_request.textureSide);
        if (mark.IsErr()) return mark;
        m_image = image;
        m_lastCommittedStep = image.step;
        return Result<void>::Success();
    }

    LiveVfxBackend m_backend{};
    uint64_t m_leaseKey = 0u;
    LiveVfxDispatch m_request{};
    LiveVfxImage m_image{};
    uint64_t m_lastCommittedStep = 0;
    bool m_stoppedBeforeBirth = false;
    Renderer2D* m_renderer = nullptr;
    Vec2 m_origin{};
    int32_t m_order = 0;
};

// NEF1 history retention is part of the cooked plan. Validate every output
// before mutating an emitter. A control cannot silently replace that policy.
[[nodiscard]] inline bool TryStopLiveVfx(vfx::VfxCpuEffectInstance& cpu, LiveGpuBurst& gpu, bool keepTail) noexcept {
    if (gpu.Active()) {
        if (!gpu.AcceptsTailPolicy(keepTail)) return false;
        gpu.StopEmission();
    } else {
        if (!cpu.OwnedPlan().IsValid()) return false;
        for (const auto& history : cpu.OwnedPlan().Get()->Histories()) {
            if (((history.flags & vfx::Nef1HistoryFlag_KeepTail) != 0u) != keepTail) return false;
        }
        cpu.StopEmission();
    }
    return true;
}

inline Result<void> StartLiveVfx(vfx::VfxCpuEffectInstance& cpu, LiveGpuBurst& gpu, AllocatorContext allocator,
                                  Shared<vfx::Nef1Plan> plan, uint64_t world, uint64_t id, uint32_t generation,
                                  vfx::Nef1SimMode mode, vfx::VfxInjectedCapabilities caps, Vec2 origin,
                                  bool computeEnabled, const LiveVfxBackend& backend, Renderer2D& renderer,
                                  float scale = 1.0f, uint32_t burstCount = 0u) noexcept {
    if (!plan.IsValid()) return Error{ErrorCode::InvalidArgument, "LiveVfx", "missing effect plan"};
    const vfx::VfxPlayOptions options{scale, burstCount};
    const auto checked = options.Validate(*plan.Get(), origin);
    if (checked.IsErr()) return checked;
    const auto authored = static_cast<vfx::Nef1SimMode>(plan.Get()->Header().mode);
    if (mode == vfx::Nef1SimMode::Auto) {
        mode = authored;
    } else if (authored != vfx::Nef1SimMode::Auto && mode != authored) {
        return Error{ErrorCode::UnsupportedPlatform, StringView("LiveVfx"), StringView("conflicting policies"), 0u};
    }
    if (mode != vfx::Nef1SimMode::CpuOnly && computeEnabled && backend.IsBound()) {
        vfx::VfxInjectedCapabilities gpuCaps = caps;
        gpuCaps.computePathVerified = true;
        gpuCaps.computeDirectDrawAvailable = true;
        gpuCaps.computeHistoryPageAvailable = backend.supportsTimedTrail;
        gpuCaps.computeReadbackReceiptAvailable = true;
        const auto selection = vfx::SelectExecutionPlan(*plan.Get(), vfx::Nef1SimMode::ForceGpu, gpuCaps);
        if (selection.supported && selection.groupCount == 1u &&
            selection.groups[0].selectedPath == vfx::VfxSelectedPath::ComputeGpu) {
            auto started = gpu.Start(*plan.Get(), backend, renderer, world, id, generation, origin, options);
            if (started.IsOk() || mode == vfx::Nef1SimMode::ForceGpu ||
                started.Code() != ErrorCode::UnsupportedPlatform) {
                return started;
            }
        }
    }
    if (mode == vfx::Nef1SimMode::ForceGpu) {
        return Error{ErrorCode::UnsupportedPlatform, StringView("LiveVfx"), StringView("required GPU unavailable"), 0u};
    }
    return cpu.Initialize(allocator, std::move(plan), world, id, generation, vfx::Nef1SimMode::CpuOnly, caps,
                          origin, 0u, options);
}

} // namespace nova::runtime2d::internal
