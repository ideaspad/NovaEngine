#include "runtime_app.hpp"

#include <atomic>
#include <math.h>
#include <new>
#include <stdio.h>
#include <string.h>

#include "batcher2d.hpp"
#include "camera2d.hpp"
#include "canvas_composer.hpp"
#include "kernel.hpp"
#include "graphics2d.hpp"
#include "hash/hash.hpp"
#include "host.hpp"
#include "localization.hpp"
#include "math/pcg32.hpp"
#include "vfx.hpp"
#include "vfx_canvas_output.hpp"
#include "vfx_data_loader.hpp"
#include "world/world.hpp"
#include "world/world_sync.hpp"

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
#include "ui.hpp"
#include "ui_window_stack.hpp"
#endif

#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
#include "ai_probe.hpp"
#endif

namespace nova::runtime2d {
namespace {

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
#include "runtime2d_ui_assets.inc"
#endif

inline constexpr uint16_t kWorldCanvasId = 1u;
inline constexpr uint16_t kScreenCanvasId = 2u;
inline constexpr uint16_t kPrimaryViewportId = 1u;
inline constexpr uint64_t kHudLocaleConsumerOwner = 1u;
inline constexpr uint64_t kWindowStackLocaleConsumerOwner = 2u;
inline constexpr uint64_t kHudUiTargetId = UINT64_C(0x100000000);
inline constexpr const char* kDefaultInternalBuildId = "nova-r2d-dev";

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
// Frozen HUD declarative binding schema for C15 LoadBoundDocument / SetBoundText (64-hex lowercase SHA-256).
inline constexpr const char* kRuntimeHudSchemaSha256 =
    "6e6f7661723264687564736368656d6176313030303030303030303030303031";
inline constexpr uint64_t kHudFieldTitle = 1001u;
inline constexpr uint64_t kHudFieldLevel = 1002u;
inline constexpr uint64_t kHudFieldScore = 1003u;
inline constexpr uint64_t kHudFieldStatus = 1004u;
inline constexpr uint64_t kHudFieldActionLabel = 1005u;
inline constexpr uint64_t kHudFieldLocaleLabel = 1006u;
inline constexpr uint64_t kHudFieldRestartLabel = 1007u;
inline constexpr uint32_t kHudObserveFlag = (1u << 3u);
inline constexpr uint64_t kHudTextExactTypeGuid = UINT64_C(0xE2000001);
inline constexpr uint64_t kHudInt32ExactTypeGuid = UINT64_C(0xE1000001);
#endif

[[nodiscard]] pal::SuspendReason ToPalSuspendReason(HostSuspendReason reason) noexcept {
    return static_cast<pal::SuspendReason>(static_cast<uint32_t>(reason));
}

[[nodiscard]] InputMappingPolicy ToInputMappingPolicy(RuntimeInputMappingPolicy policy) noexcept {
    switch (policy) {
        case RuntimeInputMappingPolicy::ExplicitRequired:
            return InputMappingPolicy::ExplicitRequired;
        case RuntimeInputMappingPolicy::ExplicitNoBindings:
            return InputMappingPolicy::ExplicitNoBindings;
        case RuntimeInputMappingPolicy::LegacyDefaultFallback:
            return InputMappingPolicy::LegacyDefaultFallback;
    }
    return static_cast<InputMappingPolicy>(static_cast<uint8_t>(policy));
}

std::atomic<uint64_t> gNextRuntimeSessionId{1u};

const char* kDefaultEnUsCsv =
    "key,text,args,note\n"
    "hud.title,Nova2D Runtime,,HUD\n"
    "hud.level,\"Stage {level}\",level:number,HUD\n"
    "hud.score,\"Score: {score}\",score:number,HUD\n"
    "hud.status.running,Running,,HUD\n"
    "hud.status.paused,Paused,,HUD\n"
    "hud.status.focus_lost,Focus Lost,,HUD\n"
    "hud.btn.action,Action,,HUD\n"
    "hud.btn.locale,中文,,HUD\n"
    "hud.btn.restart,Reset,,HUD\n"
    "hud.fallback_tag,EN_FALLBACK_OK,,HUD\n";

const char* kDefaultZhHansCsv =
    "key,text,args,note\n"
    "hud.title,星枢二维运行时,,HUD\n"
    "hud.level,\"关卡 {level}\",level:number,HUD\n"
    "hud.score,\"得分: {score}\",score:number,HUD\n"
    "hud.status.running,运行中,,HUD\n"
    "hud.status.paused,已暂停,,HUD\n"
    "hud.status.focus_lost,已失焦,,HUD\n"
    "hud.btn.action,触发,,HUD\n"
    "hud.btn.locale,EN,,HUD\n"
    "hud.btn.restart,重置,,HUD\n";

const char* kDefaultZhHantCsv =
    "key,text,args,note\n"
    "hud.title,星樞二維運行時,,HUD\n"
    "hud.level,\"關卡 {level}\",level:number,HUD\n"
    "hud.score,\"得分: {score}\",score:number,HUD\n"
    "hud.status.running,運行中,,HUD\n"
    "hud.status.paused,已暫停,,HUD\n"
    "hud.status.focus_lost,已失焦,,HUD\n"
    "hud.btn.action,觸發,,HUD\n"
    "hud.btn.locale,EN,,HUD\n"
    "hud.btn.restart,重置,,HUD\n";

[[nodiscard]] Error MakeRuntimeError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("Runtime2D.App"), StringView(message), position};
}

[[nodiscard]] bool IsSafeGameId(StringView s) noexcept {
    if (s.IsEmpty() || s.Size() > 47u || s.Data() == nullptr) {
        return false;
    }
    for (size_t i = 0u; i < s.Size(); ++i) {
        const char c = s.Data()[i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                        c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool IsValidBoundedUtf8(const char* buf, size_t cap, StringView& outView) noexcept {
    if (buf == nullptr || cap == 0u) {
        return false;
    }
    size_t len = 0u;
    while (len < cap && buf[len] != '\0') {
        ++len;
    }
    if (len == cap) {
        return false;
    }
    outView = StringView(buf, len);
    return outView.CheckUtf8().IsValid();
}

rhi::TextureHandle ResolveRuntimeVfxTexture(void* userData, StringView key) noexcept {
    const auto* renderer = static_cast<const Renderer2D*>(userData);
    if (renderer == nullptr) {
        return rhi::TextureHandle{};
    }
    if (key == StringView("trail") || key == StringView("tex/trail")) {
        return renderer->TrailTexture();
    }
    if (key == StringView("white") || key == StringView("tex/white")) {
        return renderer->WhiteTexture();
    }
    if (key == StringView("sprite") || key == StringView("tex/sprite")) {
        return renderer->SpriteAtlasTexture();
    }
    return renderer->ParticleTexture();
}

rhi::SamplerHandle ResolveRuntimeVfxSampler(void* userData, StringView) noexcept {
    const auto* renderer = static_cast<const Renderer2D*>(userData);
    return renderer != nullptr ? renderer->NearestSampler() : rhi::SamplerHandle{};
}

rhi::RenderPipelineHandle ResolveRuntimeVfxPipeline(void* userData, StringView key) noexcept {
    const auto* renderer = static_cast<const Renderer2D*>(userData);
    if (renderer == nullptr) {
        return rhi::RenderPipelineHandle{};
    }
    if (key == StringView("mesh") || key == StringView("trail")) {
        return renderer->MeshAlphaPipeline();
    }
    return renderer->QuadAlphaPipeline();
}

class TrackedDomainAllocator final : public IAllocator {
public:
    using ClockFn = uint64_t (*)(void*) noexcept;

    TrackedDomainAllocator() noexcept : m_instanceId(NextAllocatorInstanceId()) {}

    void Bind(TrackedMemorySession* session, MemoryDomainId domain, ClockFn clockFn, void* clockCtx) noexcept {
        m_session = session;
        m_domain = domain;
        m_clockFn = clockFn;
        m_clockCtx = clockCtx;
    }

    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        if (m_session == nullptr || m_domain == kInvalidMemoryDomain) {
            return nullptr;
        }
        const uint64_t monotonicNs = m_clockFn != nullptr ? m_clockFn(m_clockCtx) : 0u;
        return m_session->Allocate(m_domain, sizeBytes, alignment, monotonicNs);
    }

    bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        if (m_session == nullptr || m_domain == kInvalidMemoryDomain) {
            return false;
        }
        const uint64_t monotonicNs = m_clockFn != nullptr ? m_clockFn(m_clockCtx) : 0u;
        const TrackedRelease result = m_session->Release(m_domain, ptr, sizeBytes, alignment, monotonicNs);
        // C02-01 contract: ReleasedUnaccounted MUST return true so callers never double-free.
        return result != TrackedRelease::Rejected;
    }

    uint64_t InstanceId() const noexcept override { return m_instanceId; }

private:
    uint64_t m_instanceId = 0u;
    TrackedMemorySession* m_session = nullptr;
    MemoryDomainId m_domain = kInvalidMemoryDomain;
    ClockFn m_clockFn = nullptr;
    void* m_clockCtx = nullptr;
};

void CopyUtf8(char* dst, size_t cap, StringView src) noexcept {
    if (dst == nullptr || cap == 0u) {
        return;
    }
    if (src.Data() == nullptr || src.Size() == 0u) {
        dst[0] = '\0';
        return;
    }
    const size_t n = src.Size() < (cap - 1u) ? src.Size() : (cap - 1u);
    memcpy(dst, src.Data(), n);
    dst[n] = '\0';
}

uint32_t FloatToCanonicalBits(float v) noexcept {
    if (v == 0.0f) {
        return 0u; // normalize -0.0f
    }
    uint32_t bits = 0u;
    memcpy(&bits, &v, sizeof(bits));
    return bits;
}

class HashBuilder {
public:
    void U8(uint8_t v) noexcept { Bytes(&v, sizeof(v)); }
    void U32(uint32_t v) noexcept { Bytes(&v, sizeof(v)); }
    void I32(int32_t v) noexcept { Bytes(&v, sizeof(v)); }
    void U64(uint64_t v) noexcept { Bytes(&v, sizeof(v)); }
    void I64(int64_t v) noexcept { Bytes(&v, sizeof(v)); }
    void F32(float v) noexcept { U32(FloatToCanonicalBits(v)); }
    void Str(StringView s) noexcept {
        U32(static_cast<uint32_t>(s.Size()));
        if (s.Size() > 0u && s.Data() != nullptr) {
            Bytes(s.Data(), s.Size());
        }
    }
    [[nodiscard]] uint64_t Finish() const noexcept { return m_hash; }

private:
    void Bytes(const void* data, size_t n) noexcept { m_hash = Hash64(data, n, m_hash); }
    uint64_t m_hash = UINT64_C(0xCBF29CE484222325);
};

// Compatibility helper for legacy/script-driven level-advance requests.
// Isolated out of generic FixedDecision so CustomSimulation retains full level/scene ownership.
void ApplyCompatScriptLevelAdvance(WorldSnapshotData& state, const ScriptTickOutput* scriptOut) noexcept {
    if (scriptOut != nullptr && scriptOut->requestLevelAdvance) {
        ++state.levelId;
        snprintf(state.sceneName, sizeof(state.sceneName), "stage_%02u", state.levelId);
    }
}

// Generic default 2D sandbox simulation (legacy compatibility policy ONLY; never selected under ExplicitRequired).
// Demonstrates player movement, jump, collectible crystal pickup, sentinel patrol, offscreen landmark, and levels.
class DefaultSandboxSimulation final : public IGameSimulation {
public:
    Result<void> OnReset(WorldSnapshotData& state, uint32_t levelId, StringView sceneName) noexcept override {
        state.levelId = levelId == 0u ? 1u : levelId;
        CopyUtf8(state.sceneName, sizeof(state.sceneName), sceneName.IsEmpty() ? StringView("stage_01") : sceneName);
        state.simTick = 0u;
        state.score = 0;
        state.levelProgress = 0;
        state.actionCount = 0u;
        state.jumpCount = 0u;
        state.cameraX = 320.0f;
        state.cameraY = 192.0f;
        state.cameraZoom = 1.0f;
        state.cameraRotation = 0.0f;
        state.actorCount = 6u;

        Pcg32 rng;
        rng.Seed(state.rngState != 0u ? state.rngState : (UINT64_C(0xA5A50000) ^ state.levelId),
                 state.rngInc != 0u ? state.rngInc : 1u);

        // Actor 0: Player hero
        ActorState2D& hero = state.actors[0];
        hero = ActorState2D{};
        hero.active = true;
        hero.uuidHigh = 1u;
        hero.uuidLow = 100u;
        hero.kind = 1u;
        hero.x = 180.0f + static_cast<float>((state.levelId - 1u) * 24u);
        hero.y = 220.0f;
        hero.width = 28.0f;
        hero.height = 28.0f;
        hero.hp = 100;
        hero.colorRgba = render::PackRGBA8(255u, 255u, 255u, 255u);
        hero.atlasTile = 0u;

        // Actors 1..3: Collectible crystals
        const float crystalCoords[3][2] = {{260.0f, 220.0f}, {380.0f, 180.0f}, {490.0f, 260.0f}};
        for (uint32_t i = 0u; i < 3u; ++i) {
            ActorState2D& c = state.actors[1u + i];
            c = ActorState2D{};
            c.active = true;
            c.uuidHigh = 1u;
            c.uuidLow = 200u + i;
            c.kind = 2u;
            c.x = crystalCoords[i][0] + static_cast<float>(rng.NextU32() % 9u) - 4.0f;
            c.y = crystalCoords[i][1];
            c.width = 22.0f;
            c.height = 22.0f;
            c.hp = 1;
            c.colorRgba = render::PackRGBA8(255u, 255u, 255u, 255u);
            c.atlasTile = 1u;
        }

        // Actor 4: Patrolling sentinel
        ActorState2D& sent = state.actors[4];
        sent = ActorState2D{};
        sent.active = true;
        sent.uuidHigh = 1u;
        sent.uuidLow = 300u;
        sent.kind = 3u;
        sent.x = 420.0f;
        sent.y = 148.0f;
        sent.vx = 60.0f + static_cast<float>(state.levelId) * 12.0f;
        sent.width = 26.0f;
        sent.height = 26.0f;
        sent.hp = 50;
        sent.colorRgba = render::PackRGBA8(255u, 255u, 255u, 255u);
        sent.atlasTile = 2u;

        // Actor 5: Far offscreen landmark (guarantees Camera2D frustum culling is exercised every frame)
        ActorState2D& farMark = state.actors[5];
        farMark = ActorState2D{};
        farMark.active = true;
        farMark.uuidHigh = 1u;
        farMark.uuidLow = 400u;
        farMark.kind = 4u;
        farMark.x = 2400.0f;
        farMark.y = 1800.0f;
        farMark.width = 32.0f;
        farMark.height = 32.0f;
        farMark.colorRgba = render::PackRGBA8(180u, 120u, 240u, 255u);
        farMark.atlasTile = 3u;

        state.rngState = rng.State();
        state.rngInc = rng.Increment();
        return Result<void>::Success();
    }

    Result<void> OnFixedTick(WorldSnapshotData& state, const SimulationInput& input,
                             const ScriptTickOutput* scriptOut) noexcept override {
        if (state.actorCount == 0u || !state.actors[0].active) {
            ApplyCompatScriptLevelAdvance(state, scriptOut);
            return Result<void>::Success();
        }
        Pcg32 rng;
        rng.Restore(Pcg32State{state.rngState, state.rngInc});

        const float speedMult = (scriptOut != nullptr && scriptOut->speedMultiplier > 0.0f)
                                    ? scriptOut->speedMultiplier
                                    : 1.0f;
        ActorState2D& hero = state.actors[0];
        const float moveSpeed = 160.0f * speedMult;
        hero.vx = input.move.x * moveSpeed;
        hero.vy = input.move.y * moveSpeed;

        if (input.jumpJustPressed || input.jumpBuffered) {
            ++state.jumpCount;
            hero.custom[0] = 12; // jump impulse ticks
        }
        if (hero.custom[0] > 0) {
            hero.vy -= 90.0f;
            --hero.custom[0];
        }

        hero.x += hero.vx * input.fixedDt;
        hero.y += hero.vy * input.fixedDt;
        if (hero.x < 32.0f) {
            hero.x = 32.0f;
        } else if (hero.x > 608.0f) {
            hero.x = 608.0f;
        }
        if (hero.y < 112.0f) {
            hero.y = 112.0f;
        } else if (hero.y > 356.0f) {
            hero.y = 356.0f;
        }

        if (input.primaryJustPressed || input.uiActionTriggered) {
            ++state.actionCount;
            state.score += 10;
            state.levelProgress += 5;
        }
        if (scriptOut != nullptr) {
            state.score += scriptOut->scoreDelta;
            state.levelProgress += scriptOut->progressDelta;
        }

        // Patrol sentinel & check collectibles deterministically
        for (uint32_t i = 1u; i < state.actorCount; ++i) {
            ActorState2D& a = state.actors[i];
            if (!a.active) {
                continue;
            }
            if (a.kind == 2u) {
                const float dx = a.x - hero.x;
                const float dy = a.y - hero.y;
                if (dx * dx + dy * dy <= 28.0f * 28.0f) {
                    state.score += 25;
                    state.levelProgress += 20;
                    // Deterministic respawn inside arena
                    a.x = 80.0f + static_cast<float>(rng.NextU32() % 480u);
                    a.y = 128.0f + static_cast<float>(rng.NextU32() % 200u);
                }
            } else if (a.kind == 3u) {
                a.x += a.vx * input.fixedDt;
                if (a.x < 64.0f) {
                    a.x = 64.0f;
                    a.vx = fabsf(a.vx);
                } else if (a.x > 576.0f) {
                    a.x = 576.0f;
                    a.vx = -fabsf(a.vx);
                }
            }
        }

        state.rngState = rng.State();
        state.rngInc = rng.Increment();
        ApplyCompatScriptLevelAdvance(state, scriptOut);
        return Result<void>::Success();
    }
};

// Pure data/script-driven 2D simulation (SimulationMode::ScriptDriven):
// ZERO built-in +10 score, +5 progress, crystal pickup, patrol, auto-follow, or first-actor rules.
// All gameplay rules are driven exclusively by the project's .das script (with score/levelProgress
// kept solely as version-compatible carriers).
class ScriptDrivenSimulation final : public IGameSimulation {
public:
    Result<void> OnReset(WorldSnapshotData& state, uint32_t levelId, StringView sceneName) noexcept override {
        state.levelId = levelId == 0u ? 1u : levelId;
        CopyUtf8(state.sceneName, sizeof(state.sceneName), sceneName.IsEmpty() ? StringView("stage_01") : sceneName);
        state.simTick = 0u;
        state.score = 0;
        state.levelProgress = 0;
        state.actionCount = 0u;
        state.jumpCount = 0u;
        state.cameraX = 320.0f;
        state.cameraY = 192.0f;
        state.cameraZoom = 1.0f;
        state.cameraRotation = 0.0f;
        state.actorCount = 0u;
        return Result<void>::Success();
    }

    Result<void> OnFixedTick(WorldSnapshotData& state, const SimulationInput&,
                             const ScriptTickOutput* scriptOut) noexcept override {
        if (scriptOut != nullptr) {
            state.score += scriptOut->scoreDelta;
            state.levelProgress += scriptOut->progressDelta;
        }
        ApplyCompatScriptLevelAdvance(state, scriptOut);
        return Result<void>::Success();
    }
};

class ContextAllocatorAdapter final : public IAllocator {
public:
    explicit ContextAllocatorAdapter(AllocatorContext ctx) noexcept : m_ctx(ctx) {}
    void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        return m_ctx.allocate(m_ctx.state, sizeBytes, alignment);
    }
    bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        return m_ctx.deallocate(m_ctx.state, ptr, sizeBytes, alignment);
    }
    uint64_t InstanceId() const noexcept override { return m_ctx.instanceId; }

private:
    AllocatorContext m_ctx{};
};

// Platform host services backing nova::EngineApp (owns clock, PAL LifecycleCoordinator, key release bridge).
class RuntimeHostServices final : public pal::IClock,
                                  public pal::IVfs,
                                  public pal::IAsyncVFS,
                                  public pal::ILifecycle,
                                  public pal::IInputBridge {
public:
    explicit RuntimeHostServices(AllocatorContext allocCtx, AllocatorContext ioAllocCtx) noexcept
        : asyncQueue(ioAllocCtx), m_adapter(allocCtx) {}

    pal::PlatformHostServices Services() noexcept {
        return {this, &m_adapter, this, this, this, nullptr, this, nullptr};
    }

    double NowMonotonicSeconds() const override { return nowSeconds; }
    pal::CapabilityInfo Query(pal::Capability feature) const override {
        if (feature == pal::Capability::Glyph && glyphAvailable) {
            return {pal::Availability::Available, 1u};
        }
        return {pal::Availability::Unsupported, 0u};
    }
    void PumpControl() override { ++controlPumps; }
    bool Paused() const override { return lifecycle.Paused(); }
    uint64_t Revision() const override { return lifecycle.Revision(); }
    void ReleaseKeys() override {
        ++keyReleaseCalls;
        if (onReleaseKeys != nullptr) {
            onReleaseKeys(onReleaseKeysCtx);
        }
    }
    Result<Array<uint8_t>> ReadFileSync(StringView) override {
        return Result<Array<uint8_t>>::Failure(
            MakeRuntimeError(ErrorCode::UnsupportedPlatform, "sync vfs unsupported in runtime host", 1u));
    }
    Result<void> WriteUser(StringView, Span<const uint8_t>) override {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::UnsupportedPlatform, "user storage write unsupported in runtime host", 3u));
    }
    Result<pal::Ticket> ReadFileAsync(StringView path, pal::ReadCallback callback) override {
        return asyncQueue.ReadFileAsync(path, std::move(callback));
    }
    bool Cancel(pal::Ticket ticket) override { return asyncQueue.Cancel(ticket); }
    void Pump() override {
        ++ioPumps;
        asyncQueue.Pump();
    }

    pal::LifecycleTransition SetManualPaused(bool p) noexcept { return lifecycle.SetManualPaused(p); }
    pal::LifecycleTransition SetSuspendReason(pal::SuspendReason reason, bool active) noexcept {
        return lifecycle.SetReason(reason, active, this);
    }

    pal::LifecycleCoordinator lifecycle;
    pal::AsyncReadQueue asyncQueue;
    void* onReleaseKeysCtx = nullptr;
    void (*onReleaseKeys)(void* ctx) noexcept = nullptr;
    double nowSeconds = 0.0;
    bool glyphAvailable = false;
    uint64_t controlPumps = 0u;
    uint64_t ioPumps = 0u;
    uint64_t keyReleaseCalls = 0u;

private:
    ContextAllocatorAdapter m_adapter;
};

[[nodiscard]] vfx::EmitterDesc MakeDefaultTrailEmitter(rhi::TextureHandle trailTex,
                                                       rhi::TextureHandle particleTex) noexcept {
    vfx::EmitterDesc d{};
    d.emitterId = 901u;
    d.simulation.maxParticles = 32u;
    d.simulation.localSpace = false;
    d.simulation.simMode = vfx::SimMode::CpuOnly;
    d.simulation.dimensionMode = 2u;
    d.simulation.seed = UINT64_C(0x55AA2468ACE01357);
    d.simulation.streamId = 17u;
    d.attributeMask = vfx::Attr_Position | vfx::Attr_Velocity | vfx::Attr_Color | vfx::Attr_Age | vfx::Attr_Lifetime |
                      vfx::Attr_Size | vfx::Attr_Rotation | vfx::Attr_SubUV;
    d.spawnRate = 96.0f;
    d.bursts[0] = vfx::BurstEntry{0.0f, 4u, 1u, 0.1f};
    d.burstCount = 1u;
    d.lifetimeMin = 0.25f;
    d.lifetimeMax = 0.45f;
    d.initShape.kind = vfx::InitShapeKind::Circle;
    d.initShape.radius = 6.0f;
    d.velocityMin = vfx::Vec3(-24.0f, -24.0f, 0.0f);
    d.velocityMax = vfx::Vec3(24.0f, 24.0f, 0.0f);
    d.radialSpeedMin = 4.0f;
    d.radialSpeedMax = 16.0f;
    d.initialSizeMin = Vec2(8.0f, 8.0f);
    d.initialSizeMax = Vec2(14.0f, 14.0f);
    d.initialColorRGBA = render::PackRGBA8(255u, 212u, 72u, 255u);
    d.defaultZDepth = 0.35f;
    d.gravity = vfx::Vec3(0.0f, 12.0f, 0.0f);
    d.drag = 0.12f;
    d.sizeOverLife.keys[0] = vfx::SizeKey{0.0f, Vec2(10.0f, 10.0f)};
    d.sizeOverLife.keys[1] = vfx::SizeKey{1.0f, Vec2(6.0f, 6.0f)};
    d.sizeOverLife.keyCount = 2u;
    d.colorOverLife.keys[0] = vfx::ColorKey{0.0f, render::PackRGBA8(255u, 236u, 96u, 255u)};
    d.colorOverLife.keys[1] = vfx::ColorKey{1.0f, render::PackRGBA8(64u, 180u, 255u, 200u)};
    d.colorOverLife.keyCount = 2u;
    d.subUv.columns = 2u;
    d.subUv.rows = 2u;
    d.subUv.frameCount = 4u;
    d.subUv.loop = true;

    d.ribbon.enabled = true;
    d.ribbon.maxPoints = 16u;
    d.ribbon.pointLifetime = 0.50f;
    d.ribbon.minVertexDistance = 2.0f;
    d.ribbon.widthStart = 14.0f;
    d.ribbon.widthEnd = 5.0f;
    d.ribbon.colorStartRGBA = render::PackRGBA8(72u, 228u, 255u, 255u);
    d.ribbon.colorEndRGBA = render::PackRGBA8(40u, 112u, 255u, 200u);
    d.ribbon.zDepth = 0.42f;

    d.outputs[0] = vfx::OutputConfig{};
    d.outputs[0].type = vfx::OutputType::CanvasTrail;
    d.outputs[0].canvasTarget = vfx::CanvasTarget::WorldCanvas;
    d.outputs[0].texture = trailTex;
    d.outputs[0].sortingLayer = 1;
    d.outputs[0].zIndex = 0;
    d.outputs[0].zDepth = 0.42f;

    d.outputs[1] = vfx::OutputConfig{};
    d.outputs[1].type = vfx::OutputType::CanvasQuad;
    d.outputs[1].canvasTarget = vfx::CanvasTarget::WorldCanvas;
    d.outputs[1].texture = particleTex;
    d.outputs[1].sortingLayer = 1;
    d.outputs[1].zIndex = 1;
    d.outputs[1].zDepth = 0.35f;

    d.outputCount = 2u;
    return d;
}

} // namespace

struct Runtime2DAppImpl {
    // Declare MemoryAccounting, TrackedMemorySession, and domain allocators FIRST so they strictly
    // outlive every subsystem member (LocalizationServer, WorldManager, SyncPlanner, Renderer2D, EngineApp).
    AllocatorContext parentAllocator{};
    void* monotonicClockContext = nullptr;
    uint64_t (*monotonicClockNs)(void* ctx) noexcept = nullptr;
    mutable std::atomic<uint64_t> lastMonotonicNs{1u};

    MemoryAccounting memLedger;
    MemoryDomainId domRoot = kInvalidMemoryDomain;
    MemoryDomainId domRuntime = kInvalidMemoryDomain;
    MemoryDomainId domRender = kInvalidMemoryDomain;
    MemoryDomainId domUi = kInvalidMemoryDomain;
    MemoryDomainId domJobs = kInvalidMemoryDomain;
    TrackedMemorySession memSession;
    bool domainsReady = false;
    bool implBodyAccounted = false;
    bool implBodyDeregisterFault = false;
    bool subsystemsShutDown = false;
    uint64_t implObjectBytes = 0u;

    TrackedDomainAllocator runtimeAllocObj;
    TrackedDomainAllocator renderAllocObj;
    TrackedDomainAllocator uiAllocObj;
    TrackedDomainAllocator jobsAllocObj;
    AllocatorContext allocator{};
    AllocatorContext renderAllocator{};
    AllocatorContext uiAllocator{};
    AllocatorContext jobsAllocator{};
    mutable TrackedMemorySnapshot memSnapScratch{};

    rhi::IDevice* device = nullptr;
    // Borrowed; owned by host/caller until Runtime2DApp::Shutdown() completes.
    IScriptHost2D* scriptHost = nullptr;
    // Active simulation entry: points to caller-owned IGameSimulation, scriptDrivenSim, or defaultSim.
    IGameSimulation* activeSim = nullptr;
    ResolvedDriverBinding driverBinding{};
    SimulationMode simulationMode = SimulationMode::DefaultSandbox;
    DefaultSandboxSimulation defaultSim;
    ScriptDrivenSimulation scriptDrivenSim;

    uint32_t width = kDefaultViewportWidth;
    uint32_t height = kDefaultViewportHeight;
    float dpr = 1.0f;
    float maxDpr = 2.0f;
    camera::ScaleMode scaleMode = camera::ScaleMode::Expand;
    camera::SafeAreaPolicy safeAreaPolicy = camera::SafeAreaPolicy::WorldFullBleed_UIInset;
    camera::SafeAreaInsets safeAreaInsets{};
    double fixedDt = kDefaultFixedDt;
    bool headless = false;
    bool uiEnabled = false;
    bool deviceLost = false;
    uint64_t pendingDeviceRecoveryGen = 0u;
    uint64_t pendingSuspendHostUs = 0u;
    Result<void> lastReleaseKeysResult = Result<void>::Success();
    uint64_t initialRngSeed = UINT64_C(0x9E3779B97F4A7C15);
    uint64_t runtimeSessionId = 1u;
    char buildIdStorage[64]{};
    bool explicitSessionIdentity = false;
    uint64_t presentFrameId = 0u;

    // Optional C22-02 observation/validation hooks from ProjectConfig.
    void* postUpdatePluginContext = nullptr;
    Result<void> (*postUpdatePluginHook)(void* ctx, uint64_t attemptTick) noexcept = nullptr;
    void* visibilityJobHookContext = nullptr;
    Result<void> (*visibilityJobHook)(void* ctx, uint64_t attemptTick, uint32_t actorIndex) noexcept = nullptr;

    // Kernel + PAL Host Services (P0-3 / C04-01)
    Unique<RuntimeHostServices> hostServices;
    pal::FrameClock frameClock;
    Unique<EngineApp> kernel;
    uint64_t jobRequestSeq = 0u;
    uint64_t jobsDispatched = 0u;
    uint64_t jobsCompleted = 0u;

    // Persistent JobSystem batches for zero steady-state heap allocations (C03-01).
    Unique<jobs::Batch> visibilityBatch;
    Unique<jobs::Batch> workerPassBatch;
    uint32_t visibilityJobGrain = kMaxActors;
    struct VisibilityInput {
        Transform2D world{};
        float width = 0.0f;
        float height = 0.0f;
        bool active = false;
    };
    VisibilityInput frozenVisibilityActors[kMaxActors]{};

    // Input (P0-3 / C14-01) + pause/modal barrier context tokens (P1-02 / C16-01 UiWindowStack)
    InputSystem2D input;
    input::ContextToken pauseContextToken;
    input::ContextToken modalUiContextToken;
    uint64_t uiRouteSeq = 0u;
    uint64_t modalBarrierChangeCount = 0u;
    bool hudPressActive = false;
    bool hudPressClickEligible = false;
    uint64_t hudPressPointerId = 0u;
    bool hudPressIsTouch = false;
    Vec2 hudPressStartDesign{};
    uint64_t hudPressSurfaceVersion = 0u;
    uint64_t hudPressLocaleGen = 0u;
    uint32_t hudPressWindowDepth = 0u;
    uint64_t hudPressWorldKey = 0u;
    uint64_t lastRoutedPointerTarget = 0u;
    bool lastRoutedClickEligible = false;

    // Scene + WorldManager + SyncPlanner (C06-01) + Camera2D + VFX + Localization + Diagnostics
    Unique<WorldManager> worldManager;
    Unique<scene::SyncPlanner> syncPlanner;
    WorldKey activeWorldKey = 0u;
    uint64_t worldDataVersion = 1u;
    FixedArray<scene::EntitySpec, kMaxActors> candidateEntitySpecs{};
    uint32_t candidateEntitySpecCount = 0u;
    FixedArray<scene::EntitySpec, kMaxActors> backupEntitySpecs{};
    uint32_t backupEntitySpecCount = 0u;
    mutable FixedArray<scene::EntitySpec, kMaxActors> validateSpecsScratch{};

    camera::Camera2DSystem camera;
    camera::Camera2DSystem stepCameraBackup;
    camera::ScreenAdapter screenAdapter;
    camera::CameraViewCache2D cameraViewCache{camera};

    vfx::VfxSystem vfxSystem;
    CanvasQuadOutput2D vfxQuadOut;
    CanvasTrailOutput2D vfxTrailOut;
    VfxOutputResourceSet vfxOutputSet;
    vfx::EffectInstanceHandle vfxHandle{};
    vfx::LoadedEmitterAsset loadedVfxEmitter{};
    bool hasLoadedVfxEmitter = false;
    vfx::LoadedEffectAsset loadedVfxEffect;
    bool hasLoadedVfxEffect = false;
    uint64_t vfxOutputGeneration = 0u;
    VfxRenderStats lastVfxRenderStats{};
    bool vfxPositionOverrideActive = false;
    Vec2 vfxPositionOverride{};

    // Fixed-step gameplay visibility (VisibilityPassTag::FixedStepGameplay) — NEVER overwritten by display frames.
    ActorVisibilityResult actorVisibility[kMaxActors]{};
    uint32_t actorVisibilityCount = 0u;
    uint64_t lastVisibilityHash = 0u;
    bool visibilityReadyForFrame = false;
    VisibilityPassStats fixedVisibilityStats{};
    uint64_t nextFixedVisSeq = 0u;

    // Visual-interpolated culling (VisibilityPassTag::VisualInterpolated) — computed read-only in StageExtract.
    ActorVisibilityResult visualVisibility[kMaxActors]{};
    uint32_t visualVisibilityCount = 0u;
    uint64_t visualVisibilityHash = 0u;
    VisibilityPassStats visualVisibilityStats{};
    uint64_t nextVisualVisSeq = 0u;

    // Staged visibility for the in-progress fixed step (published only in onCommit).
    ActorVisibilityResult candidateActorVisibility[kMaxActors]{};
    uint32_t candidateActorVisibilityCount = 0u;
    uint64_t candidateVisibilityHash = 0u;
    bool candidateVisibilityValid = false;

    // C22-04 Read-only StageExtract -> StageRender handoff state & cost breakdown.
    ExtractedFrameSnapshotInfo lastExtractedSnapshot{};
    RenderStageCostStats lastRenderStageCostStats{};
    uint64_t nextExtractSeq = 0u;
    bool extractedFrameReady = false;
    rhi::TextureViewHandle extractedTargetOverride{};
    uint64_t extractedUiGraphicsCpuBefore = 0u;
    uint64_t extractedUiGraphicsCpuAfter = 0u;
    bool extractedUiFrameBegun = false;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    ui::UiLocaleView extractedHudView{};
#endif
    bool failNextExtractForTest = false;
    bool failNextVfxRebuildForTest = false;

    Unique<i18n::LocalizationServer> loc;
    struct HudText {
        char title[96]{};
        char level[64]{};
        char score[96]{};
        char status[96]{};
        char action[48]{};
        char locale[48]{};
        char restart[48]{};
    };
    HudText hudText{};
    // Fallback checked consumer when UI is disabled (headless / enableUi == false).
    struct TextOnlyLocaleConsumer final : i18n::ICheckedLocaleConsumer {
        explicit TextOnlyLocaleConsumer(Runtime2DAppImpl& owner) noexcept : app(owner) {}
        Result<void> PrepareLocale(const i18n::LocaleSnapshot& candidate,
                                   const i18n::LocaleSnapshot&) override {
            recoveryError = Error{};
            pendingGen = 0u;
            Result<void> r = app.BuildHudText(staged, &candidate);
            if (r.IsOk()) {
                pendingGen = candidate.generation;
            }
            return r;
        }
        Result<void> ValidateBeforeCommit(const i18n::LocaleSnapshot& candidate) noexcept override {
            if (pendingGen == 0u || candidate.generation != pendingGen) {
                return Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::StaleLease, "text locale candidate mismatch", 96u));
            }
            return Result<void>::Success();
        }
        void CommitLocale(const i18n::LocaleSnapshot& candidate) noexcept override {
            app.hudText = staged;
            generation = candidate.generation;
            pendingGen = 0u;
        }
        void RollbackLocale(const i18n::LocaleSnapshot&) noexcept override { pendingGen = 0u; }
        uint64_t AppliedGeneration() const noexcept override { return generation; }
        Error RecoveryError() const noexcept override { return recoveryError; }
        Runtime2DAppImpl& app;
        HudText staged{};
        uint64_t generation = 0u;
        uint64_t pendingGen = 0u;
        Error recoveryError{};
    } textOnlyLocaleConsumer{*this};
    bool textOnlyLocaleAttached = false;

    Renderer2D renderer;
    render::CanvasComposer composer;
    render::Graphics2D graphics;
    render::Batcher2D batcher;
    rhi::TextureViewHandle overrideColorView{};
    UiRenderCostStats lastUiRenderCostStats{};
    uint64_t totalUiBatchNotifications = 0u;

    diag::StructuredLogger logger;
    diag::FailureCaptureBuffer failureCapture;
    diag::CrashMarkerRecord crashMarker{};

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
#if defined(__EMSCRIPTEN__)
    Unique<ui::WebCanvasGlyphRasterizer> ownedWebRasterizer;
#else
    Unique<ui::DesktopGlyphRasterizer> ownedDesktopRasterizer;
#endif
    ui::IGlyphRasterizer* activeRasterizer = nullptr;
    ui::UiSystem uiSystem;
    ui::UiWindowStack uiWindowStack;
    ui::UiWindowPrepareTicket preparingWindows[ui::UiWindowStack::kMaxWindowStackDepth]{};

    Result<ui::UiWindowPrepareTicket> BeginWorldWindow(const ui::UiWindowDesc& desc, bool preload) noexcept {
        auto result = uiWindowStack.BeginPushWindow(desc, preload);
        if (result.IsOk()) {
            preparingWindows[result.Value().handle.slot - 1u] = result.Value();
        }
        return result;
    }

    void OnWindowWorldChanged() noexcept {
        if (!uiWindowStack.IsInitialized()) {
            return;
        }
        // Cancel only uncommitted pushes. Active overlays may span a level change.
        for (const auto& ticket : preparingWindows) {
            if (ticket.IsValid() && uiWindowStack.GetWindowState(ticket.handle) == ui::UiWindowState::Preparing) {
                (void)uiWindowStack.CancelPreparingWindow(ticket);
            }
        }
        uiWindowStack.OnWorldChanged(activeWorldKey);
    }

    ui::UiContextHandle uiWindowStackCtx{};
    ui::UiContextHandle uiCtx{};
    ui::UiDocumentHandle uiDoc{};
    ui::UiElementHandle elHudBar{};
    ui::UiElementHandle elHudTitle{};
    ui::UiElementHandle elHudLevel{};
    ui::UiElementHandle elHudScore{};
    ui::UiElementHandle elHudStatus{};
    ui::UiElementHandle elActionBtn{};
    ui::UiElementHandle elLocaleBtn{};
    ui::UiElementHandle elRestartBtn{};
    ui::UiElementHandle hudPressElement{};

    // Persistent owned HUD RML source + optional candidate RML override & test fault state.
    Array<char> hudRmlBuffer;
    Array<char> hudCandidateRmlOverride;
    bool hudLastFieldFaultForTest = false;
    uint32_t lastLocalePrepareBoundWrites = 0u;
    uint64_t hudContextCounter = 0u;
    bool hudLocaleAttached = false;
    bool windowStackLocaleAttached = false;
    Span<const UiWindowLocaleReloadItem> pendingWindowLocaleOverrides{};

    struct HudElementSet {
        ui::UiElementHandle bar{};
        ui::UiElementHandle title{};
        ui::UiElementHandle level{};
        ui::UiElementHandle score{};
        ui::UiElementHandle status{};
        ui::UiElementHandle actionBtn{};
        ui::UiElementHandle localeBtn{};
        ui::UiElementHandle restartBtn{};
    };

    // C15-01 checked HUD locale consumer: stages an isolated candidate UiContext + LoadBoundDocument,
    // writes all 7 bound fields via SetBoundText, validates glyphs via RequireText and button hit targets
    // via IsHitTarget, and exchanges handles without failure inside CommitLocale.
    class RuntimeHudLocaleConsumer final
        : public ui::UiLocaleConsumer<i18n::ICheckedLocaleConsumer, i18n::LocaleSnapshot> {
    public:
        RuntimeHudLocaleConsumer(ui::UiSystem& ui, Runtime2DAppImpl& owner) noexcept
            : UiLocaleConsumer(ui), m_app(owner) {}

        [[nodiscard]] const HudText& StagedHudText() const noexcept { return m_stagedText; }
        [[nodiscard]] const HudElementSet& StagedElements() const noexcept { return m_stagedElements; }

    protected:
        Result<void> BuildLocale(ui::UiSystem& ui, const i18n::LocaleSnapshot& candidate,
                                 ui::UiLocaleView& out) noexcept override {
            m_app.lastLocalePrepareBoundWrites = 0u;
            m_stagedElements = HudElementSet{};
            m_stagedWorldKey = m_app.activeWorldKey;
            m_stagedSurfaceVersion = m_app.screenAdapter.MetricsRevision();

            Result<void> textRes = m_app.BuildHudText(m_stagedText, &candidate);
            if (textRes.IsErr()) {
                return textRes;
            }

            char ctxName[48]{};
            snprintf(ctxName, sizeof(ctxName), "hud_ctx_%llu",
                     static_cast<unsigned long long>(++m_app.hudContextCounter));
            Result<ui::UiContextHandle> ctxRes =
                ui.CreateContext(StringView(ctxName), static_cast<int32_t>(m_app.width),
                                 static_cast<int32_t>(m_app.height), m_app.dpr);
            if (ctxRes.IsErr()) {
                return ctxRes.GetError();
            }
            out.context = ctxRes.Value();

            Result<void> step = ui.SetDispatchContext(out.context, m_app.activeWorldKey, m_app.state.simTick + 1u, 1u);
            if (step.IsErr()) {
                return step;
            }
            step = ui.BeginStep(out.context, m_app.state.simTick + 1u);
            if (step.IsErr()) {
                return step;
            }

            const bool faultLast = m_app.hudLastFieldFaultForTest;
            const ui::UiProperty props[7] = {
                {kHudFieldTitle, StringView("String"), kHudTextExactTypeGuid, kHudObserveFlag, StringView("")},
                {kHudFieldLevel, StringView("String"), kHudTextExactTypeGuid, kHudObserveFlag, StringView("")},
                {kHudFieldScore, StringView("String"), kHudTextExactTypeGuid, kHudObserveFlag, StringView("")},
                {kHudFieldStatus, StringView("String"), kHudTextExactTypeGuid, kHudObserveFlag, StringView("")},
                {kHudFieldActionLabel, StringView("String"), kHudTextExactTypeGuid, kHudObserveFlag, StringView("")},
                {kHudFieldLocaleLabel, StringView("String"), kHudTextExactTypeGuid, kHudObserveFlag, StringView("")},
                {kHudFieldRestartLabel, faultLast ? StringView("Int32") : StringView("String"),
                 faultLast ? kHudInt32ExactTypeGuid : kHudTextExactTypeGuid, kHudObserveFlag,
                 faultLast ? StringView("0") : StringView("")},
            };
            const ui::UiBinding bindings[7] = {
                {kHudFieldTitle, StringView("hud"), StringView("title_text"), StringView("String"),
                 kHudTextExactTypeGuid, ui::UiFieldType::Text},
                {kHudFieldLevel, StringView("hud"), StringView("level_text"), StringView("String"),
                 kHudTextExactTypeGuid, ui::UiFieldType::Text},
                {kHudFieldScore, StringView("hud"), StringView("score_text"), StringView("String"),
                 kHudTextExactTypeGuid, ui::UiFieldType::Text},
                {kHudFieldStatus, StringView("hud"), StringView("status_text"), StringView("String"),
                 kHudTextExactTypeGuid, ui::UiFieldType::Text},
                {kHudFieldActionLabel, StringView("hud"), StringView("action_label"), StringView("String"),
                 kHudTextExactTypeGuid, ui::UiFieldType::Text},
                {kHudFieldLocaleLabel, StringView("hud"), StringView("locale_label"), StringView("String"),
                 kHudTextExactTypeGuid, ui::UiFieldType::Text},
                {kHudFieldRestartLabel, StringView("hud"), StringView("restart_label"),
                 faultLast ? StringView("Int32") : StringView("String"),
                 faultLast ? kHudInt32ExactTypeGuid : kHudTextExactTypeGuid,
                 faultLast ? ui::UiFieldType::Int32 : ui::UiFieldType::Text},
            };
            const ui::UiActionBinding actions[3] = {
                {StringView("hud"), StringView("ui_action"), kUiActionPrimary},
                {StringView("hud"), StringView("ui_locale"), kUiActionToggleLocale},
                {StringView("hud"), StringView("ui_restart"), kUiActionRestart},
            };

            const uint64_t hudScopeKey = m_app.runtimeSessionId != 0u ? m_app.runtimeSessionId : 1u;
            (void)ui.SetDispatchContext(out.context, hudScopeKey, m_app.state.simTick + 1u, 1u);

            const StringView rmlView =
                !m_app.hudCandidateRmlOverride.IsEmpty()
                    ? StringView(m_app.hudCandidateRmlOverride.Data(), m_app.hudCandidateRmlOverride.Size())
                    : StringView(m_app.hudRmlBuffer.Data(), m_app.hudRmlBuffer.Size());
            ui::UiBindingError bindErr{};
            Result<ui::UiDocumentHandle> docRes = ui.LoadBoundDocument(
                out.context, rmlView, StringView("default_hud.rml"), StringView(kRuntimeHudSchemaSha256),
                StringView(kRuntimeHudSchemaSha256), Span<const ui::UiProperty>(props, 7u),
                Span<const ui::UiBinding>(bindings, 7u), Span<const ui::UiActionBinding>(actions, 3u), bindErr);
            if (docRes.IsErr()) {
                return docRes.GetError();
            }
            out.document = docRes.Value();

            // Write all 7 localized fields sequentially through C15 SetBoundText so a real write failure
            // on the last item occurs AFTER the first 6 items have been written to the isolated candidate DOM.
            const uint64_t fieldIds[7] = {kHudFieldTitle,       kHudFieldLevel,       kHudFieldScore,
                                          kHudFieldStatus,      kHudFieldActionLabel, kHudFieldLocaleLabel,
                                          kHudFieldRestartLabel};
            const StringView fieldVals[7] = {
                StringView(m_stagedText.title),   StringView(m_stagedText.level),
                StringView(m_stagedText.score),   StringView(m_stagedText.status),
                StringView(m_stagedText.action),  StringView(m_stagedText.locale),
                StringView(m_stagedText.restart),
            };
            for (uint32_t i = 0u; i < 7u; ++i) {
                step = ui.SetBoundText(out.document, fieldIds[i], fieldVals[i]);
                if (step.IsErr()) {
                    return step;
                }
                ++m_app.lastLocalePrepareBoundWrites;
            }

            // Preflight every required localized string run into the dynamic glyph atlas at actual size & DPR.
            for (uint32_t i = 0u; i < 7u; ++i) {
                if (!fieldVals[i].IsEmpty()) {
                    step = RequireText(fieldVals[i], 16, m_app.dpr);
                    if (step.IsErr()) {
                        return step;
                    }
                }
            }

            if (auto e = ui.FindElementById(out.context, out.document, StringView("hud_bar")); e.IsOk()) {
                m_stagedElements.bar = e.Value();
            }
            if (auto e = ui.FindElementById(out.context, out.document, StringView("hud_title")); e.IsOk()) {
                m_stagedElements.title = e.Value();
            }
            if (auto e = ui.FindElementById(out.context, out.document, StringView("hud_level")); e.IsOk()) {
                m_stagedElements.level = e.Value();
            }
            if (auto e = ui.FindElementById(out.context, out.document, StringView("hud_score")); e.IsOk()) {
                m_stagedElements.score = e.Value();
            }
            if (auto e = ui.FindElementById(out.context, out.document, StringView("hud_status")); e.IsOk()) {
                m_stagedElements.status = e.Value();
            }
            if (auto e = ui.FindElementById(out.context, out.document, StringView("action_btn")); e.IsOk()) {
                m_stagedElements.actionBtn = e.Value();
            }
            if (auto e = ui.FindElementById(out.context, out.document, StringView("locale_btn")); e.IsOk()) {
                m_stagedElements.localeBtn = e.Value();
            }
            if (auto e = ui.FindElementById(out.context, out.document, StringView("restart_btn")); e.IsOk()) {
                m_stagedElements.restartBtn = e.Value();
            }

            // Pick interactive anchor for UiLocaleConsumer::Valid (IsHitTarget rejects hidden/occluded buttons).
            if (m_stagedElements.actionBtn.IsValid()) {
                out.anchor = m_stagedElements.actionBtn;
            } else if (m_stagedElements.localeBtn.IsValid()) {
                out.anchor = m_stagedElements.localeBtn;
            } else if (m_stagedElements.restartBtn.IsValid()) {
                out.anchor = m_stagedElements.restartBtn;
            } else if (m_stagedElements.bar.IsValid()) {
                out.anchor = m_stagedElements.bar;
            } else {
                out.anchor = m_stagedElements.title;
            }
            return Result<void>::Success();
        }

        Result<void> ValidateOwner(const i18n::LocaleSnapshot&, const ui::UiLocaleView&) noexcept override {
            if (m_app.activeWorldKey != m_stagedWorldKey ||
                m_app.screenAdapter.MetricsRevision() != m_stagedSurfaceVersion) {
                return Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::StaleLease, "HUD locale world or surface version drifted", 97u));
            }
            // Verify all present interactive HUD buttons are genuine hit targets (rejects display:none/hidden).
            if (m_stagedElements.actionBtn.IsValid() && !m_app.uiSystem.IsHitTarget(m_stagedElements.actionBtn)) {
                return Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::InvalidState, "HUD action_btn is not hit-testable", 98u));
            }
            if (m_stagedElements.localeBtn.IsValid() && !m_app.uiSystem.IsHitTarget(m_stagedElements.localeBtn)) {
                return Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::InvalidState, "HUD locale_btn is not hit-testable", 98u));
            }
            if (m_stagedElements.restartBtn.IsValid() && !m_app.uiSystem.IsHitTarget(m_stagedElements.restartBtn)) {
                return Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::InvalidState, "HUD restart_btn is not hit-testable", 98u));
            }
            return Result<void>::Success();
        }

    private:
        Runtime2DAppImpl& m_app;
        HudText m_stagedText{};
        HudElementSet m_stagedElements{};
        uint64_t m_stagedWorldKey = 0u;
        uint64_t m_stagedSurfaceVersion = 0u;
    };

    // C16-01 checked UiWindowStack locale consumer participating in the same C13 transaction as HUD.
    class RuntimeWindowStackLocaleConsumer final
        : public ui::UiWindowStackLocaleConsumer<i18n::ICheckedLocaleConsumer, i18n::LocaleSnapshot> {
    public:
        RuntimeWindowStackLocaleConsumer(ui::UiWindowStack& stack, Runtime2DAppImpl& owner) noexcept
            : UiWindowStackLocaleConsumer(stack), m_app(owner) {}

    protected:
        Result<void> BuildRefreshRequest(const i18n::LocaleSnapshot& candidate, const i18n::LocaleSnapshot&,
                                         ui::UiLocaleRefreshRequest& outRequest) noexcept override {
            m_stagedWorldKey = m_app.activeWorldKey;
            m_overrideCount = 0u;
            const Span<const UiWindowLocaleReloadItem> items = m_app.pendingWindowLocaleOverrides;
            for (size_t i = 0u; i < items.Size() && m_overrideCount < m_overrideSpecs.Size(); ++i) {
                ui::UiWindowReloadSpec& spec = m_overrideSpecs[m_overrideCount++];
                spec = ui::UiWindowReloadSpec{};
                spec.windowId = items[i].windowId;
                spec.rmlContent = items[i].rmlContent;
                spec.isInlineRml = !items[i].rmlContent.IsEmpty();
                spec.reloadDocument = items[i].reloadDocument;
                spec.stylePathOrContent = items[i].styleContent;
                spec.applyStyle = items[i].applyStyle && !items[i].styleContent.IsEmpty();
                spec.isInlineStyle = spec.applyStyle;
                spec.requiredHitElementIds = items[i].requiredHitElementIds;
            }
            outRequest = ui::UiLocaleRefreshRequest{};
            outRequest.localeTag = candidate.uiLocale.Tag();
            outRequest.localeGeneration = candidate.generation;
            outRequest.overrides = Span<const ui::UiWindowReloadSpec>(m_overrideSpecs.Data(), m_overrideCount);
            outRequest.verifyCriticalHitTargets = true;
            return Result<void>::Success();
        }

        Result<void> ValidateOwner(const i18n::LocaleSnapshot&) noexcept override {
            if (m_app.activeWorldKey != m_stagedWorldKey) {
                return Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::StaleLease, "window stack locale world key drifted", 99u));
            }
            return Result<void>::Success();
        }

    private:
        Runtime2DAppImpl& m_app;
        FixedArray<ui::UiWindowReloadSpec, ui::UiWindowStack::kMaxWindowStackDepth> m_overrideSpecs{};
        uint32_t m_overrideCount = 0u;
        uint64_t m_stagedWorldKey = 0u;
    };

    Unique<RuntimeHudLocaleConsumer> hudLocaleConsumer;
    Unique<RuntimeWindowStackLocaleConsumer> windowStackLocaleConsumer;
#endif

    // Authoritative world state + staged candidate + rollback backups (heap-resident, 0 stack / 0 steady-state alloc)
    WorldSnapshotData state{};
    WorldSnapshotData stepBackupState{};
    WorldSnapshotData candidateState{};
    WorldSnapshotData levelScratchPrev{};
    WorldSnapshotData levelScratchCand{};
    ScriptFieldKV stepScriptBackup[kMaxScriptFields]{};
    uint32_t stepScriptBackupCount = 0u;
    bool stepHasScriptBackup = false;
    bool stepScriptMutated = false;
    uint64_t stepInputTick = 0u;
    bool stepInputBegun = false;
    bool stepSceneSynced = false;
    bool stepCameraStepped = false;
    bool stepVfxTransformSet = false;
    Vec2 stepPrevVfxAnchor{};
    float stepPendingVfxDt = 0.0f;
    bool stepHasPendingVfx = false;
    bool stepLocaleChanged = false;
    bool stepWasRestart = false;
    bool stepActive = false;

    SimulationInput currentStepInput{};
    ScriptTickOutput lastScriptOut{};
    ScriptTickOutput candidateScriptOut{};
    bool pendingUiAction = false;
    bool pendingUiLocaleToggle = false;
    bool pendingUiRestart = false;

    // P1-02: Transactional UI action queue bound to fixed-step commit/rollback.
    // Actions drained from UiSystem enter pendingUiActionQueue, are staged for the current step,
    // permanently confirmed ONLY in OnFixedStepCommit, and restored to the front on OnFixedStepRollback.
    static constexpr uint32_t kMaxBufferedUiActions = 32u;
    uint32_t pendingUiActionQueue[kMaxBufferedUiActions]{};
    uint32_t pendingUiActionCount = 0u;
    uint32_t stagedStepUiActions[kMaxBufferedUiActions]{};
    uint32_t stagedStepUiActionCount = 0u;
    bool stepUiActionsStaged = false;

    // P0-02: Staged level/restart candidate held until OnFixedStepCommit so PostUpdate failure
    // rolls back completely without ever replacing activeWorldKey, SceneWorld, VFX, or UiWindowStack.
    struct StagedLevelCandidate {
        bool active = false;
        WorldKey nextWorldKey = 0u;
        WorldSnapshotData state{};
        Unique<SceneWorld> scene;
        vfx::EffectInstanceHandle vfxHandle{};

        void Reset() noexcept {
            active = false;
            nextWorldKey = 0u;
            scene.Reset();
            vfxHandle = vfx::EffectInstanceHandle{};
        }
    };
    StagedLevelCandidate stagedLevel{};

#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
    struct DevProbePresentationAdapter final : public probe::Presentation {
        Runtime2DAppImpl* app = nullptr;
        probe::Element elems[8]{};

        explicit DevProbePresentationAdapter(Runtime2DAppImpl* owner) noexcept : app(owner) {}

        probe::Layout Query(probe::ViewState) override {
            probe::Layout out{};
            if (app == nullptr) {
                return out;
            }
            out.width = app->width;
            out.height = app->height;
            out.metricsRevision = app->screenAdapter.MetricsRevision();
            const uint64_t locGen = app->loc ? app->loc->Generation() : 0u;
            out.layoutRevision = locGen > 0u ? locGen : 1u;

            uint32_t count = 0u;
            auto pushElem = [&](StringView id, StringView tag, StringView text, int x, int y, int w, int h,
                                bool visible, bool clickable) noexcept {
                if (count < 8u) {
                    elems[count++] = probe::Element{id, tag, text, x, y, w, h, visible, clickable};
                }
            };
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
            auto queryRect = [&](ui::UiElementHandle el, int& x, int& y, int& w, int& h) noexcept {
                x = 0;
                y = 0;
                w = 0;
                h = 0;
                if (app->uiEnabled && app->uiSystem.IsInitialized() && el.IsValid()) {
                    Result<ui::UiRectI> r = app->uiSystem.GetElementRect(el);
                    if (r.IsOk()) {
                        x = r.Value().x;
                        y = r.Value().y;
                        w = r.Value().width;
                        h = r.Value().height;
                    }
                }
            };
            int x = 0, y = 0, w = 0, h = 0;
            queryRect(app->elHudTitle, x, y, w, h);
            pushElem(StringView("hud_title"), StringView("div"), StringView(app->hudText.title), x, y, w, h, true,
                     false);
            queryRect(app->elHudScore, x, y, w, h);
            pushElem(StringView("hud_score"), StringView("div"), StringView(app->hudText.score), x, y, w, h, true,
                     false);
            queryRect(app->elActionBtn, x, y, w, h);
            pushElem(StringView("ui_action"), StringView("button"), StringView(app->hudText.action), x, y, w, h,
                     true, true);
            queryRect(app->elLocaleBtn, x, y, w, h);
            pushElem(StringView("ui_locale"), StringView("button"), StringView(app->hudText.locale), x, y, w, h,
                     true, true);
            queryRect(app->elRestartBtn, x, y, w, h);
            pushElem(StringView("ui_restart"), StringView("button"), StringView(app->hudText.restart), x, y, w, h,
                     true, true);
#else
            pushElem(StringView("hud_title"), StringView("div"), StringView(app->hudText.title), 0, 0,
                     static_cast<int>(app->width), 32, true, false);
            pushElem(StringView("hud_score"), StringView("div"), StringView(app->hudText.score), 0, 32,
                     static_cast<int>(app->width), 32, true, false);
#endif
            out.elements = Span<const probe::Element>(elems, count);
            return out;
        }
    };

    struct DevProbeGpuCaptureAdapter final : public probe::GpuCaptureSource {
        Runtime2DAppImpl* app = nullptr;
        Array<uint8_t> readbackPixels;
        uint64_t lastSubmittedFrameId = 0u;
        uint64_t activeTaskId = 0u;
        uint64_t activeSessionId = 0u;
        uint64_t activeWorldEpoch = 0u;
        uint64_t activeWorldKey = 0u;
        uint64_t activeInputSeq = 0u;
        uint64_t activeSimTick = 0u;
        uint64_t activeDomVersion = 0u;
        uint64_t activeDeviceEpoch = 0u;
        uint64_t activeFrameId = 0u;
        bool activePending = false;
        DevObservationFaultMode faultMode = DevObservationFaultMode::None;

        DevProbeGpuCaptureAdapter(Runtime2DAppImpl* owner, AllocatorContext alloc) noexcept
            : app(owner), readbackPixels(alloc) {}

        probe::CaptureSource Source() const noexcept override {
            if (app != nullptr && app->device != nullptr &&
                app->device->GetBackendType() == rhi::BackendType::Vulkan) {
                return probe::CaptureSource::GpuVulkan;
            }
            return probe::CaptureSource::GpuWebGL2;
        }

        bool SupportsReadback() const noexcept override {
            return app != nullptr && app->renderer.IsInitialized() && !app->deviceLost && app->device != nullptr &&
                   !app->device->IsLost();
        }

        uint64_t DeviceEpoch() const noexcept override {
            if (app == nullptr || app->deviceLost || app->device == nullptr || app->device->IsLost() ||
                app->renderer.IsDeviceLost()) {
                return 0u;
            }
            return static_cast<uint64_t>(app->renderer.DeviceGeneration());
        }

        uint64_t LastSubmittedFrameId() const noexcept override { return lastSubmittedFrameId; }

        Result<void> SubmitGpuCapture(const probe::GpuCaptureRequest& req) override {
            if (app == nullptr || app->deviceLost || app->device == nullptr || app->device->IsLost() ||
                app->renderer.IsDeviceLost()) {
                return Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::DeviceLost, "GPU device lost during dev observation submit", 95u));
            }
            if (faultMode == DevObservationFaultMode::FailSubmit) {
                faultMode = DevObservationFaultMode::None;
                return Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::InternalError, "injected dev observation submit failure", 96u));
            }
            const size_t reqBytes = static_cast<size_t>(app->width) * static_cast<size_t>(app->height) * 4u;
            if (reqBytes == 0u || !app->renderer.ColorTexture().IsValid()) {
                return Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::InvalidState, "offscreen color texture unavailable for capture", 97u));
            }
            if (readbackPixels.Capacity() < reqBytes && !readbackPixels.Reserve(reqBytes)) {
                return Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::OutOfMemory, "dev observation staging buffer alloc failed", 98u));
            }
            while (readbackPixels.Size() < reqBytes) {
                (void)readbackPixels.TryPushBack(0u);
            }
            // Monotonic submitted frame id across resets/re-entry; strictly binds to committed frame.
            const uint64_t minNext = app->presentFrameId > lastSubmittedFrameId ? app->presentFrameId
                                                                                : (lastSubmittedFrameId + 1u);
            lastSubmittedFrameId = minNext > lastSubmittedFrameId ? minNext : (lastSubmittedFrameId + 1u);
            activeTaskId = req.taskId;
            activeSessionId = req.sessionId;
            activeWorldEpoch = req.worldEpoch;
            activeWorldKey = req.worldKey;
            activeInputSeq = req.inputSeq;
            activeSimTick = req.simTick;
            activeDomVersion = req.domVersion;
            activeDeviceEpoch = req.expectedDeviceEpoch;
            activeFrameId = lastSubmittedFrameId;
            activePending = true;
            app->renderer.RequestReadback();
            return Result<void>::Success();
        }

        Result<probe::Pixels> PollGpuCapture(uint64_t taskId) override {
            if (!activePending || taskId != activeTaskId || app == nullptr) {
                return Result<probe::Pixels>::Failure(
                    MakeRuntimeError(ErrorCode::InvalidHandle, "unknown or inactive GPU capture task", 99u));
            }
            if (faultMode == DevObservationFaultMode::FailReadbackOnPoll) {
                faultMode = DevObservationFaultMode::None;
                activePending = false;
                app->renderer.CancelPendingReadback();
                return Result<probe::Pixels>::Failure(
                    MakeRuntimeError(ErrorCode::DeviceLost, "injected GPU readback poll failure", 100u));
            }
            const size_t reqBytes = static_cast<size_t>(app->width) * static_cast<size_t>(app->height) * 4u;
            if (readbackPixels.Size() < reqBytes) {
                activePending = false;
                return Result<probe::Pixels>::Failure(
                    MakeRuntimeError(ErrorCode::OutOfCapacity, "dev observation readback buffer undersized", 101u));
            }
            const Result<void> rb = app->renderer.ReadbackRGBA8(Span<uint8_t>(readbackPixels.Data(), reqBytes));
            if (rb.IsErr()) {
                activePending = false;
                return rb.GetError();
            }
            probe::Pixels px{};
            px.frameId = (faultMode == DevObservationFaultMode::StaleFrameIdOnPoll && activeFrameId > 1u)
                             ? (activeFrameId - 1u)
                             : activeFrameId;
            px.worldEpoch = (faultMode == DevObservationFaultMode::StaleWorldEpochOnPoll)
                                ? (activeWorldEpoch + 99u)
                                : activeWorldEpoch;
            faultMode = DevObservationFaultMode::None;
            px.tick = activeSimTick;
            px.deviceEpoch = activeDeviceEpoch;
            px.width = app->width;
            px.height = app->height;
            px.rgba = Span<const uint8_t>(readbackPixels.Data(), reqBytes);
            px.source = Source();
            px.gpuReadback = true;
            px.sessionId = activeSessionId;
            px.inputSeq = activeInputSeq;
            px.domVersion = activeDomVersion;
            px.stagingBytes = static_cast<uint64_t>(reqBytes);
            activePending = false;
            return px;
        }

        void CancelGpuCapture(uint64_t taskId) noexcept override {
            if (activePending && (taskId == 0u || taskId == activeTaskId)) {
                activePending = false;
                if (app != nullptr) {
                    app->renderer.CancelPendingReadback();
                }
            }
            readbackPixels.Reset();
        }
    };

    Unique<DevProbePresentationAdapter> devProbePresentation;
    Unique<DevProbeGpuCaptureAdapter> devProbeGpuCapture;
    Unique<probe::LocalProbe> devProbe;
    bool devProbeActive = false;
    uint64_t devProbeNextReqId = 1u;
    uint64_t devProbeBundleDigest = 0u;
    uint64_t devProbeLastFrameId = 0u;
    uint64_t devProbeStaleRejected = 0u;
#endif
    bool hasStepError = false;
    bool hasRenderError = false;
    bool worldQuarantined = false;
    bool hasRecoveryError = false;
    Error lastStepError{};
    Error recoveryError{};
    char lastFatalError[256]{};
    uint64_t worldStateHash = 0u;
    uint64_t committedStepCount = 0u;
    uint64_t rolledBackStepCount = 0u;
    uint32_t lastStepActorCount = 0u;
    uint32_t lastStepStructureChanges = 0u;
    uint64_t lastStepCandidateBytes = 0u;
    uint64_t lastStepJobWaitNs = 0u;
    FixedStepFrameReport lastFrameReport{};
    RenderFrameStats lastRenderStats{};

    static uint64_t SampleClockStatic(void* raw) noexcept {
        return raw != nullptr ? static_cast<const Runtime2DAppImpl*>(raw)->SampleMonotonicNs() : 0u;
    }

    uint64_t SampleMonotonicNs() const noexcept {
        if (monotonicClockNs != nullptr) {
            const uint64_t supplied = monotonicClockNs(monotonicClockContext);
            const uint64_t prev = lastMonotonicNs.load(std::memory_order_relaxed);
            const uint64_t next = supplied >= prev ? supplied : prev;
            lastMonotonicNs.store(next, std::memory_order_relaxed);
            return next;
        }
        uint64_t candidate = lastMonotonicNs.fetch_add(1u, std::memory_order_relaxed) + 1u;
        if (hostServices && hostServices->nowSeconds > 0.0) {
            const double nsD = hostServices->nowSeconds * 1000000000.0;
            if (nsD > 0.0 && nsD < 1.8e19) {
                const uint64_t hostNs = static_cast<uint64_t>(nsD);
                if (hostNs > candidate) {
                    lastMonotonicNs.store(hostNs, std::memory_order_relaxed);
                    candidate = hostNs;
                }
            }
        }
        return candidate;
    }

    explicit Runtime2DAppImpl(AllocatorContext parentAlloc, void* clockCtx,
                              uint64_t (*clockFn)(void*) noexcept) noexcept
        : parentAllocator(parentAlloc),
          monotonicClockContext(clockCtx),
          monotonicClockNs(clockFn),
          domRoot(memLedger.CreateDomain("runtime2d_root")),
          domRuntime(domRoot != kInvalidMemoryDomain ? memLedger.CreateDomain("runtime2d", domRoot)
                                                     : kInvalidMemoryDomain),
          domRender(domRoot != kInvalidMemoryDomain ? memLedger.CreateDomain("render2d", domRoot)
                                                    : kInvalidMemoryDomain),
          domUi(domRoot != kInvalidMemoryDomain ? memLedger.CreateDomain("ui2d", domRoot) : kInvalidMemoryDomain),
          domJobs(domRoot != kInvalidMemoryDomain ? memLedger.CreateDomain("jobs2d", domRoot) : kInvalidMemoryDomain),
          memSession(memLedger, parentAlloc) {
        domainsReady = (domRoot != kInvalidMemoryDomain) && (domRuntime != kInvalidMemoryDomain) &&
                       (domRender != kInvalidMemoryDomain) && (domUi != kInvalidMemoryDomain) &&
                       (domJobs != kInvalidMemoryDomain);
        if (domainsReady) {
            runtimeAllocObj.Bind(&memSession, domRuntime, &SampleClockStatic, this);
            renderAllocObj.Bind(&memSession, domRender, &SampleClockStatic, this);
            uiAllocObj.Bind(&memSession, domUi, &SampleClockStatic, this);
            jobsAllocObj.Bind(&memSession, domJobs, &SampleClockStatic, this);
            allocator = runtimeAllocObj.Context();
            renderAllocator = renderAllocObj.Context();
            uiAllocator = uiAllocObj.Context();
            jobsAllocator = jobsAllocObj.Context();
            implObjectBytes = sizeof(Runtime2DAppImpl);
            if (memLedger.OnAllocate(domRuntime, implObjectBytes, implObjectBytes)) {
                implBodyAccounted = true;
            }
        }
    }

    [[nodiscard]] SceneWorld* ActiveSceneWorld() const noexcept {
        return (worldManager && activeWorldKey != 0u) ? worldManager->Find(activeWorldKey) : nullptr;
    }

    static constexpr scene::SyncOptions DefaultSyncOptions() noexcept {
        scene::SyncOptions opts{};
        opts.maxHierarchyDepth = 0u;
        opts.validateTargets = false;
        opts.requireInvertibleParents = false;
        opts.rejectPendingCommands = true;
        return opts;
    }

    void DiscardRolledBackInputCandidate() noexcept {
        if (input.IsInitialized() && input.StepPhase() == input::StepPhase::RollbackPendingRetry) {
            (void)input.DiscardCandidate();
        }
    }

    void EnterWorldQuarantine(Error primaryErr, Error recErr) noexcept {
        worldQuarantined = true;
        hasStepError = true;
        if (lastStepError.IsOk()) {
            lastStepError = primaryErr;
        }
        hasRecoveryError = true;
        recoveryError = recErr;
        worldStateHash = 0u;
        snprintf(lastFatalError, sizeof(lastFatalError), "world quarantined: primary=[%.*s] recovery=[%.*s]",
                 static_cast<int>(lastStepError.message.Size()),
                 lastStepError.message.Data() != nullptr ? lastStepError.message.Data() : "",
                 static_cast<int>(recoveryError.message.Size()),
                 recoveryError.message.Data() != nullptr ? recoveryError.message.Data() : "");

        // C23-01: Confirmed unrecoverable fault latches FailureCaptureBuffer + CrashMarker BEFORE ordinary log.
        memSession.CopySnapshot(memSnapScratch);
        diag::FailureCaptureInput cap{};
        cap.errorCode = recoveryError.code != ErrorCode::Ok ? recoveryError.code : lastStepError.code;
        cap.frameId = presentFrameId;
        cap.simTick = state.simTick;
        cap.worldKey = activeWorldKey;
        cap.memoryHighWaterBytes = memSnapScratch.global.peakActiveBytes;
        cap.diagnosticsSelfBytes = sizeof(logger) + sizeof(failureCapture) + sizeof(crashMarker);
        cap.buildId = StringView(buildIdStorage);
        cap.rawMessage = StringView(lastFatalError);
        (void)failureCapture.CaptureSignalSafe(cap);
        diag::CrashMarkerStateMachine::MarkConfirmedCrash(crashMarker, cap.errorCode, state.simTick);

        LogEvent(diag::LogLevel::Fatal, StringView("Runtime2D.Recovery"), StringView("rt.world_quarantined"),
                 StringView(lastFatalError), recoveryError.code);
    }

    void ClearWorldQuarantine() noexcept {
        worldQuarantined = false;
        hasRecoveryError = false;
        recoveryError = Error{};
        hasStepError = false;
        hasRenderError = false;
        lastStepError = Error{};
        lastFatalError[0] = '\0';
    }

    void SyncLastFrameReportFromKernel() noexcept {
        FixedStepFrameReport out{};
        if (kernel) {
            const FrameReport& kr = kernel->LastFrameReport();
            out.startTick = kr.startTick;
            out.endTick = kr.endTick;
            out.requestedSteps = kr.requestedSteps;
            out.committedSteps = kr.committedSteps;
            out.beginAccumulatorTicks = kr.beginAccumulatorTicks;
            out.inputTicks = kr.inputTicks;
            out.endAccumulatorTicks = kr.endAccumulatorTicks;
            out.clampDroppedTicks = kr.clampDroppedTicks;
            out.substepDroppedTicks = kr.substepDroppedTicks;
            out.fixedStepTicks = kernel->FixedStepTicks();
            out.pendingBacklogSeconds = kernel->PendingBacklogSeconds();
            out.droppedBacklogSeconds = kernel->DroppedBacklogSeconds();
            out.realtime = kr.realtime;
            out.suppressed = kr.suppressed;
            out.hasError = kr.hasError;
            out.failedStage = static_cast<uint8_t>(kr.failedStage);
            out.failedAttemptTick = kr.failedAttemptTick;
            out.firstError = kr.firstError;
        }
        out.hasRecoveryError = hasRecoveryError;
        out.recoveryError = recoveryError;
        out.worldQuarantined = worldQuarantined;
        out.worldKey = activeWorldKey;
        out.lastStepActorCount = lastStepActorCount;
        out.lastStepStructureChanges = lastStepStructureChanges;
        out.lastStepCandidateBytes = lastStepCandidateBytes;
        out.lastStepJobWaitNs = lastStepJobWaitNs;
        lastFrameReport = out;
    }

    uint64_t SampleMonotonicMs() const noexcept {
        return SampleMonotonicNs() / UINT64_C(1000000);
    }

    void LogEvent(diag::LogLevel level, StringView category, StringView locKey, StringView msg,
                  ErrorCode code = ErrorCode::Ok) noexcept {
        logger.Log(level, category, code, locKey, msg, {}, SampleMonotonicMs(), presentFrameId, state.simTick,
                   activeWorldKey);
    }

    Result<uint64_t> ExecuteDeterministicJobBatch(uint32_t itemCount, uint32_t grain) noexcept {
        if (!kernel || !workerPassBatch || itemCount == 0u) {
            return Result<uint64_t>::Success(0u);
        }
        const uint32_t clamped = itemCount <= 256u ? itemCount : 256u;
        const uint32_t effGrain = grain > 0u ? grain : 1u;
        uint32_t inputs[256]{};
        uint32_t values[256]{};
        jobs::Fact sorted[256]{};
        for (uint32_t i = 0u; i < clamped; ++i) {
            inputs[i] = static_cast<uint32_t>((state.simTick * 31u + i * 17u + state.levelId * 7u) & 0xFFFFFFFFu);
        }

        struct JobPassCtx {
            uint64_t tick = 0u;
            uint32_t level = 1u;
        } ctx{state.simTick, state.levelId};

        // C03-01 contract: Fact.producerOrder MUST be a stable producer ID (NEVER chunk index `node`)
        // so changing `grain` (e.g. 64 vs 2) produces bit-for-bit identical sorted facts and values.
        auto transform = [](void* raw, unsigned /*node*/, jobs::Chunk range, Span<const uint32_t> in,
                            Span<jobs::Output> out) -> Result<void> {
            const auto* jc = static_cast<const JobPassCtx*>(raw);
            for (size_t i = 0u; i < in.Size(); ++i) {
                const uint32_t globalIdx = static_cast<uint32_t>(range.start + i);
                const uint32_t v = (in[i] ^ 0x9E3779B9u) * 2654435761u + globalIdx;
                out[i].value = v;
                out[i].fact = jobs::Fact{jc->tick, 1u, 0u, jc->level, globalIdx};
            }
            return Result<void>::Success();
        };

        const uint64_t session = worldManager ? worldManager->Session() : runtimeSessionId;
        const jobs::Identity ticket{session, activeWorldKey, ++jobRequestSeq, worldDataVersion};
        Result<void> r = workerPassBatch->ParallelFor(kernel->Jobs(), ticket, Span<const uint32_t>(inputs, clamped),
                                                      clamped, transform, &ctx, effGrain);
        if (r.IsErr()) {
            return r.GetError();
        }
        r = workerPassBatch->Finish(ticket, Span<uint32_t>(values, clamped), Span<jobs::Fact>(sorted, clamped));
        if (r.IsErr()) {
            return r.GetError();
        }
        const jobs::Metrics m = kernel->Jobs().Last();
        jobsDispatched += m.claimed;
        jobsCompleted += m.returned;
        uint64_t acc = UINT64_C(0xCBF29CE484222325);
        for (uint32_t i = 0u; i < clamped; ++i) {
            acc = Hash64(&values[i], sizeof(values[i]), acc);
            acc = Hash64(&sorted[i], sizeof(sorted[i]), acc);
        }
        return Result<uint64_t>::Success(acc);
    }

    Result<void> FreezeVisibilityInputs(const WorldSnapshotData& source, const SceneWorld& scene) noexcept {
        for (uint32_t i = 0u; i < source.actorCount && i < kMaxActors; ++i) {
            const ActorState2D& actor = source.actors[i];
            VisibilityInput& item = frozenVisibilityActors[i];
            item.active = actor.active;
            if (!actor.active) {
                continue;
            }
            // Match FrozenScene2DSnapshot::ExtractFromScene, including parent transforms.
            const auto* node = scene.Tree().Get(scene.Resolve(EntityUUID{actor.uuidHigh, actor.uuidLow}));
            if (node == nullptr) {
                return MakeRuntimeError(ErrorCode::InvalidHandle, "actor missing from refreshed hierarchy", i);
            }
            item.world = node->worldMatrix;
            item.width = actor.width;
            item.height = actor.height;
        }
        return Result<void>::Success();
    }

    Result<uint64_t> ExecuteActorVisibilityJobPass(const WorldSnapshotData& sourceState, const SceneWorld& scene,
                                                   const camera::Camera2DSystem& sourceCamera) noexcept {
        candidateVisibilityValid = false;
        const uint32_t n = sourceState.actorCount <= kMaxActors ? sourceState.actorCount : kMaxActors;
        if (!kernel || !visibilityBatch || !worldManager || activeWorldKey == 0u || n == 0u) {
            candidateActorVisibilityCount = n;
            candidateVisibilityHash = 0u;
            candidateVisibilityValid = true;
            return Result<uint64_t>::Success(0u);
        }

        render::ViewBounds2D viewBounds{};
        bool hasViewBounds = false;
        if (const camera::Camera2DSnapshot* camSnap = sourceCamera.TryPeekPublishedSnapshot(kPrimaryViewportId);
            camSnap != nullptr && camSnap->valid) {
            Result<render::ViewBounds2D> vb = render::ComputeCameraViewBounds2D(*camSnap, camera::CameraSample::FixedTick);
            if (vb.IsOk()) {
                viewBounds = vb.Value();
                hasViewBounds = true;
            }
        }
        if (!hasViewBounds) {
            viewBounds.worldAabb = Rect2(Vec2(0.0f, 0.0f), Vec2(static_cast<float>(width), static_cast<float>(height)));
            viewBounds.worldCorners[0] = Vec2(0.0f, 0.0f);
            viewBounds.worldCorners[1] = Vec2(static_cast<float>(width), 0.0f);
            viewBounds.worldCorners[2] = Vec2(static_cast<float>(width), static_cast<float>(height));
            viewBounds.worldCorners[3] = Vec2(0.0f, static_cast<float>(height));
            viewBounds.valid = true;
            hasViewBounds = true;
        }

        // Freeze actor inputs before dispatching across JobSystem (C03-01).
        Result<void> freeze = FreezeVisibilityInputs(sourceState, scene);
        if (freeze.IsErr()) {
            return freeze.GetError();
        }

        uint32_t inputs[kMaxActors]{};
        uint32_t packedValues[kMaxActors]{};
        jobs::Fact sorted[kMaxActors]{};
        ActorVisibilityResult localResults[kMaxActors]{};
        for (uint32_t i = 0u; i < n; ++i) {
            inputs[i] = i;
        }

        Result<WorldTicket> wtRes = worldManager->BeginWorldRequest(activeWorldKey, worldDataVersion);
        if (wtRes.IsErr()) {
            return wtRes.GetError();
        }
        const WorldTicket worldTicket = wtRes.Value();

        struct VisibilityJobCtx {
            const VisibilityInput* actors = nullptr;
            ActorVisibilityResult* results = nullptr;
            render::ViewBounds2D view{};
            bool hasView = false;
            uint64_t tick = 0u;
            void* hookCtx = nullptr;
            Result<void> (*hookFn)(void*, uint64_t, uint32_t) noexcept = nullptr;
        } ctx{frozenVisibilityActors, localResults, viewBounds, hasViewBounds, sourceState.simTick,
              visibilityJobHookContext, visibilityJobHook};

        // C03-01 contract: Fact.producerOrder MUST NOT be chunk index `node`; use stable producer order 1u
        // and frozen entity index as sourceKey so grain 64 vs 2 produces identical sorted facts.
        auto transform = [](void* raw, unsigned /*node*/, jobs::Chunk range, Span<const uint32_t> in,
                            Span<jobs::Output> out) -> Result<void> {
            auto* vc = static_cast<VisibilityJobCtx*>(raw);
            for (size_t i = 0u; i < in.Size(); ++i) {
                const uint32_t idx = in[i];
                if (vc->hookFn != nullptr) {
                    Result<void> hr = vc->hookFn(vc->hookCtx, vc->tick, idx);
                    if (hr.IsErr()) {
                        return hr;
                    }
                }
                const VisibilityInput& a = vc->actors[idx];
                ActorVisibilityResult res{};
                res.actorIndex = idx;
                res.active = a.active;
                if (a.active) {
                    const Transform2D& tr = a.world;
                    const Rect2 localRect(Vec2(-0.5f * a.width, -0.5f * a.height), Vec2(a.width, a.height));
                    res.worldBounds = render::ComputeTransformedRectBounds2D(tr, localRect);
                    res.visible = !vc->hasView || render::IsBoundsVisible2D(res.worldBounds, vc->view);
                    const uint32_t b0 = FloatToCanonicalBits(res.worldBounds.position.x);
                    const uint32_t b1 = FloatToCanonicalBits(res.worldBounds.position.y);
                    const uint32_t b2 = FloatToCanonicalBits(res.worldBounds.size.x);
                    const uint32_t b3 = FloatToCanonicalBits(res.worldBounds.size.y);
                    const uint32_t mix = (b0 ^ (b1 * 2654435761u) ^ (b2 * 2246822519u) ^ (b3 * 3266489917u)) &
                                         0x7FFFFFFFu;
                    res.boundsHash = mix;
                } else {
                    res.visible = false;
                    res.boundsHash = 0u;
                }
                vc->results[idx] = res;
                out[i].value = (res.boundsHash << 1u) | (res.visible ? 1u : 0u);
                out[i].fact = jobs::Fact{vc->tick, 1u, 1u, static_cast<uint64_t>(idx),
                                         static_cast<uint32_t>(range.start + i)};
            }
            return Result<void>::Success();
        };

        const uint32_t effGrain = (visibilityJobGrain > 0u && visibilityJobGrain <= kMaxActors) ? visibilityJobGrain
                                                                                                : kMaxActors;
        const uint64_t tStartNs = SampleMonotonicNs();
        const jobs::Identity ticket{worldTicket.session, worldTicket.world, ++jobRequestSeq, worldTicket.version};
        Result<void> r = visibilityBatch->ParallelFor(kernel->Jobs(), ticket, Span<const uint32_t>(inputs, n), n,
                                                      transform, &ctx, effGrain);
        if (r.IsErr()) {
            return r.GetError();
        }
        // Re-verify live world identity on finish (prevents stale/canceled batches from writing).
        const jobs::Identity currentId{worldManager->Session(), activeWorldKey, ticket.request, worldDataVersion};
        r = visibilityBatch->Finish(currentId, Span<uint32_t>(packedValues, n), Span<jobs::Fact>(sorted, n));
        const uint64_t tEndNs = SampleMonotonicNs();
        lastStepJobWaitNs = tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u;
        if (r.IsErr()) {
            return r.GetError();
        }
        Result<void> consumed = worldManager->ConsumeWorldTicket(worldTicket);
        if (consumed.IsErr()) {
            return consumed.GetError();
        }

        const jobs::Metrics m = kernel->Jobs().Last();
        jobsDispatched += m.claimed;
        jobsCompleted += m.returned;

        uint64_t acc = UINT64_C(0xCBF29CE484222325);
        for (uint32_t i = 0u; i < n; ++i) {
            acc = Hash64(&packedValues[i], sizeof(packedValues[i]), acc);
        }

        candidateActorVisibilityCount = n;
        for (uint32_t i = 0u; i < n; ++i) {
            candidateActorVisibility[i] = localResults[i];
        }
        candidateVisibilityHash = acc;
        candidateVisibilityValid = true;
        return Result<uint64_t>::Success(acc);
    }

    // C22-04: Read-only visual-interpolated culling pass for StageExtract (VisibilityPassTag::VisualInterpolated).
    // Never mutates committed world state or overwrites FixedStepGameplay visibility results.
    Result<uint64_t> ExecuteVisualCullingPass(const WorldSnapshotData& sourceState, const SceneWorld& scene) noexcept {
        const uint32_t n = sourceState.actorCount <= kMaxActors ? sourceState.actorCount : kMaxActors;
        visualVisibilityStats.tag = VisibilityPassTag::VisualInterpolated;
        visualVisibilityStats.worldKey = activeWorldKey;
        visualVisibilityStats.simTick = sourceState.simTick;
        visualVisibilityStats.passSeq = ++nextVisualVisSeq;
        visualVisibilityStats.actorCount = n;
        if (!kernel || !visibilityBatch || !worldManager || activeWorldKey == 0u || n == 0u) {
            visualVisibilityCount = 0u;
            visualVisibilityHash = 0u;
            visualVisibilityStats.visibleCount = 0u;
            visualVisibilityStats.culledCount = 0u;
            visualVisibilityStats.visibilityHash = 0u;
            renderer.ApplyJobVisibilityResults(Span<const ActorVisibilityResult>{}, 0u);
            return Result<uint64_t>::Success(0u);
        }

        render::ViewBounds2D viewBounds{};
        bool hasViewBounds = false;
        if (const camera::Camera2DSnapshot* camSnap = camera.TryPeekPublishedSnapshot(kPrimaryViewportId);
            camSnap != nullptr && camSnap->valid) {
            Result<render::ViewBounds2D> vb =
                render::ComputeCameraViewBounds2D(*camSnap, camera::CameraSample::InterpolatedVisual);
            if (vb.IsOk()) {
                viewBounds = vb.Value();
                hasViewBounds = true;
            }
        }
        if (!hasViewBounds) {
            viewBounds.worldAabb = Rect2(Vec2(0.0f, 0.0f), Vec2(static_cast<float>(width), static_cast<float>(height)));
            viewBounds.worldCorners[0] = Vec2(0.0f, 0.0f);
            viewBounds.worldCorners[1] = Vec2(static_cast<float>(width), 0.0f);
            viewBounds.worldCorners[2] = Vec2(static_cast<float>(width), static_cast<float>(height));
            viewBounds.worldCorners[3] = Vec2(0.0f, static_cast<float>(height));
            viewBounds.valid = true;
            hasViewBounds = true;
        }

        Result<void> freeze = FreezeVisibilityInputs(sourceState, scene);
        if (freeze.IsErr()) {
            return freeze.GetError();
        }

        uint32_t inputs[kMaxActors]{};
        uint32_t packedValues[kMaxActors]{};
        jobs::Fact sorted[kMaxActors]{};
        ActorVisibilityResult localResults[kMaxActors]{};
        for (uint32_t i = 0u; i < n; ++i) {
            inputs[i] = i;
        }

        Result<WorldTicket> wtRes = worldManager->BeginWorldRequest(activeWorldKey, worldDataVersion);
        if (wtRes.IsErr()) {
            return wtRes.GetError();
        }
        const WorldTicket worldTicket = wtRes.Value();

        struct VisualCullCtx {
            const VisibilityInput* actors = nullptr;
            ActorVisibilityResult* results = nullptr;
            render::ViewBounds2D view{};
            bool hasView = false;
            uint64_t tick = 0u;
        } ctx{frozenVisibilityActors, localResults, viewBounds, hasViewBounds, sourceState.simTick};

        auto transform = [](void* raw, unsigned /*node*/, jobs::Chunk range, Span<const uint32_t> in,
                            Span<jobs::Output> out) -> Result<void> {
            auto* vc = static_cast<VisualCullCtx*>(raw);
            for (size_t i = 0u; i < in.Size(); ++i) {
                const uint32_t idx = in[i];
                const VisibilityInput& a = vc->actors[idx];
                ActorVisibilityResult res{};
                res.actorIndex = idx;
                res.active = a.active;
                if (a.active) {
                    const Transform2D& tr = a.world;
                    const Rect2 localRect(Vec2(-0.5f * a.width, -0.5f * a.height), Vec2(a.width, a.height));
                    res.worldBounds = render::ComputeTransformedRectBounds2D(tr, localRect);
                    res.visible = !vc->hasView || render::IsBoundsVisible2D(res.worldBounds, vc->view);
                    const uint32_t b0 = FloatToCanonicalBits(res.worldBounds.position.x);
                    const uint32_t b1 = FloatToCanonicalBits(res.worldBounds.position.y);
                    const uint32_t b2 = FloatToCanonicalBits(res.worldBounds.size.x);
                    const uint32_t b3 = FloatToCanonicalBits(res.worldBounds.size.y);
                    res.boundsHash = (b0 ^ (b1 * 2654435761u) ^ (b2 * 2246822519u) ^ (b3 * 3266489917u)) & 0x7FFFFFFFu;
                } else {
                    res.visible = false;
                    res.boundsHash = 0u;
                }
                vc->results[idx] = res;
                out[i].value = (res.boundsHash << 1u) | (res.visible ? 1u : 0u);
                out[i].fact = jobs::Fact{vc->tick, 2u, 1u, static_cast<uint64_t>(idx),
                                         static_cast<uint32_t>(range.start + i)};
            }
            return Result<void>::Success();
        };

        const uint32_t effGrain = (visibilityJobGrain > 0u && visibilityJobGrain <= kMaxActors) ? visibilityJobGrain
                                                                                                : kMaxActors;
        const jobs::Identity ticket{worldTicket.session, worldTicket.world, ++jobRequestSeq, worldTicket.version};
        Result<void> r = visibilityBatch->ParallelFor(kernel->Jobs(), ticket, Span<const uint32_t>(inputs, n), n,
                                                      transform, &ctx, effGrain);
        if (r.IsErr()) {
            return r.GetError();
        }
        const jobs::Identity currentId{worldManager->Session(), activeWorldKey, ticket.request, worldDataVersion};
        r = visibilityBatch->Finish(currentId, Span<uint32_t>(packedValues, n), Span<jobs::Fact>(sorted, n));
        if (r.IsErr()) {
            return r.GetError();
        }
        Result<void> consumed = worldManager->ConsumeWorldTicket(worldTicket);
        if (consumed.IsErr()) {
            return consumed.GetError();
        }

        const jobs::Metrics m = kernel->Jobs().Last();
        jobsDispatched += m.claimed;
        jobsCompleted += m.returned;

        uint64_t acc = UINT64_C(0xCBF29CE484222325);
        uint32_t visCnt = 0u;
        uint32_t cullCnt = 0u;
        for (uint32_t i = 0u; i < n; ++i) {
            acc = Hash64(&packedValues[i], sizeof(packedValues[i]), acc);
            visualVisibility[i] = localResults[i];
            if (localResults[i].active) {
                if (localResults[i].visible) {
                    ++visCnt;
                } else {
                    ++cullCnt;
                }
            }
        }
        visualVisibilityCount = n;
        visualVisibilityHash = acc;
        visualVisibilityStats.visibleCount = visCnt;
        visualVisibilityStats.culledCount = cullCnt;
        visualVisibilityStats.visibilityHash = acc;
        renderer.ApplyJobVisibilityResults(Span<const ActorVisibilityResult>(visualVisibility, n),
                                           visualVisibilityHash);
        return Result<uint64_t>::Success(acc);
    }

    Result<void> ValidateWorldSnapshot(const WorldSnapshotData& snap) const noexcept {
        if (snap.schemaVersion == 1u) {
            return Result<void>::Failure(MakeRuntimeError(
                ErrorCode::VersionMismatch,
                "snapshot schema v1 retired under ADR-0020 (custom animation removed); expected schemaVersion=2", 50u));
        }
        if (snap.schemaVersion != kWorldSnapshotSchemaVersion) {
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::VersionMismatch, "unsupported snapshot schemaVersion; expected 2", 50u));
        }
        if (snap.levelId == 0u) {
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::InvalidArgument, "invalid snapshot levelId", 50u));
        }
        StringView gameIdView{};
        StringView sceneView{};
        StringView localeView{};
        if (!IsValidBoundedUtf8(snap.gameId, sizeof(snap.gameId), gameIdView) ||
            !IsValidBoundedUtf8(snap.sceneName, sizeof(snap.sceneName), sceneView) ||
            !IsValidBoundedUtf8(snap.activeLocale, sizeof(snap.activeLocale), localeView)) {
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::InvalidEncoding, "snapshot string not bounded UTF-8", 51u));
        }
        if (!gameIdView.IsEmpty() && !IsSafeGameId(gameIdView)) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid snapshot gameId", 52u));
        }
        if (!isfinite(snap.cameraX) || !isfinite(snap.cameraY) || !isfinite(snap.cameraZoom) ||
            snap.cameraZoom <= 0.0f || !isfinite(snap.cameraRotation)) {
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::InvalidArgument, "invalid snapshot camera state", 53u));
        }
        if (snap.actorCount > kMaxActors || snap.scriptFieldCount > kMaxScriptFields) {
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::OutOfCapacity, "snapshot actor or scriptField count out of range", 54u));
        }
        for (uint32_t i = 0u; i < snap.scriptFieldCount; ++i) {
            for (uint32_t j = 0u; j < i; ++j) {
                if (snap.scriptFields[i].fieldId == snap.scriptFields[j].fieldId) {
                    return Result<void>::Failure(
                        MakeRuntimeError(ErrorCode::DuplicateKey, "duplicate script fieldId in snapshot", 55u));
                }
            }
        }
        return ValidateSceneActors(snap);
    }

    static constexpr uint32_t kSceneCapacity = kMaxActors + 8u;

    static Result<void> ProjectActorsToSpecs(const WorldSnapshotData& snap,
                                             FixedArray<scene::EntitySpec, kMaxActors>& outSpecs,
                                             uint32_t& outCount) noexcept {
        outCount = 0u;
        if (snap.actorCount > kMaxActors) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfCapacity, "actor count out of range", 54u));
        }
        for (uint32_t i = 0u; i < snap.actorCount; ++i) {
            const ActorState2D& a = snap.actors[i];
            if (!a.active) {
                continue;
            }
            if (!isfinite(a.x) || !isfinite(a.y) || !isfinite(a.vx) || !isfinite(a.vy) || !isfinite(a.width) ||
                !isfinite(a.height) || !isfinite(a.rotation) || a.width < 0.0f || a.height < 0.0f) {
                return Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::InvalidArgument, "invalid actor transform or bounds in snapshot", 56u));
            }
            scene::EntitySpec spec{};
            spec.id = EntityUUID{a.uuidHigh, a.uuidLow};
            spec.parent = EntityUUID{a.parentUuidHigh, a.parentUuidLow};
            spec.local = Transform2D::Translation(Vec2(a.x, a.y));
            spec.data = Attributes{snap.score, EntityUUID{a.parentUuidHigh, a.parentUuidLow}};
            outSpecs[outCount++] = spec;
        }
        return Result<void>::Success();
    }

    Result<void> ValidateSceneActors(const WorldSnapshotData& snap) const noexcept {
        uint32_t specCount = 0u;
        Result<void> proj = ProjectActorsToSpecs(snap, validateSpecsScratch, specCount);
        if (proj.IsErr()) {
            return proj;
        }
        if (!syncPlanner) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "SyncPlanner uninitialized", 58u));
        }
        Result<scene::SyncStats> validated = syncPlanner->Validate(
            Span<const scene::EntitySpec>(validateSpecsScratch.Data(), specCount), kSceneCapacity,
            DefaultSyncOptions());
        if (validated.IsErr()) {
            return validated.GetError();
        }
        return Result<void>::Success();
    }

    Result<void> BuildCandidateSceneWorld(const WorldSnapshotData& snap, WorldKey nextKey,
                                          Unique<SceneWorld>& outWorld) noexcept {
        if (!syncPlanner) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "SyncPlanner uninitialized", 10u));
        }
        uint32_t specCount = 0u;
        Result<void> proj = ProjectActorsToSpecs(snap, validateSpecsScratch, specCount);
        if (proj.IsErr()) {
            return proj;
        }
        Unique<SceneWorld> candidate = MakeUnique<SceneWorld>(allocator, nextKey, allocator, kSceneCapacity);
        if (!candidate) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "SceneWorld alloc failed", 10u));
        }
        Result<void> r = candidate->Initialize();
        if (r.IsErr()) {
            return r;
        }
        Result<scene::SyncStats> pop = syncPlanner->PopulateCandidate(
            *candidate, Span<const scene::EntitySpec>(validateSpecsScratch.Data(), specCount), DefaultSyncOptions());
        if (pop.IsErr()) {
            return pop.GetError();
        }
        outWorld = std::move(candidate);
        return Result<void>::Success();
    }

    // Isolates legacy first-actor VFX anchoring from generic ScriptDriven / CustomSimulation paths.
    [[nodiscard]] Vec2 ResolveVfxAnchorForDriver(const WorldSnapshotData& snap) const noexcept {
        if (vfxPositionOverrideActive) {
            return vfxPositionOverride;
        }
        if (driverBinding.usesLegacySandboxPolicy) {
            if (snap.actorCount > 0u && snap.actors[0].active) {
                return Vec2(snap.actors[0].x, snap.actors[0].y);
            }
            return Vec2(320.0f, 192.0f);
        }
        return Vec2(snap.cameraX, snap.cameraY);
    }

    // Legacy sandbox policy ONLY: auto-follows actor[0] as player hero.
    void ApplyLegacySandboxCameraGather(const WorldSnapshotData& snap) noexcept {
        if (!driverBinding.usesLegacySandboxPolicy) {
            return;
        }
        if (snap.actorCount > 0u && snap.actors[0].active) {
            (void)camera.SetFollowTarget(kPrimaryViewportId, Vec2(snap.actors[0].x, snap.actors[0].y),
                                         Vec2(snap.actors[0].vx, snap.actors[0].vy));
        }
    }

    // Advances Camera2DSystem according to resolved driver boundary:
    // - LegacyDefaultSandbox: steps legacy follow controller and writes camera back to candidate WorldSnapshotData.
    // - ScriptDriven / CustomSimulation: publishes simulation-owned camera state directly without auto-follow.
    Result<void> StepCameraForCurrentDriver(WorldSnapshotData& targetState, float dt) noexcept {
        if (driverBinding.usesLegacySandboxPolicy) {
            Result<void> r = camera.StepControllerFixedTick(kPrimaryViewportId, dt);
            if (r.IsErr()) {
                return r;
            }
            if (const camera::Camera2DSnapshot* csnap = camera.TryPeekPublishedSnapshot(kPrimaryViewportId)) {
                targetState.cameraX = csnap->fixedState.position.x;
                targetState.cameraY = csnap->fixedState.position.y;
                targetState.cameraZoom = csnap->fixedState.zoom;
                targetState.cameraRotation = csnap->fixedState.rotation;
            }
            return Result<void>::Success();
        }
        camera::Camera2DState nextCam{};
        nextCam.position = Vec2(targetState.cameraX, targetState.cameraY);
        nextCam.zoom = (isfinite(targetState.cameraZoom) && targetState.cameraZoom > 0.0f) ? targetState.cameraZoom
                                                                                           : 1.0f;
        nextCam.rotation = isfinite(targetState.cameraRotation) ? targetState.cameraRotation : 0.0f;
        nextCam.clampToBounds = false;
        return camera.StepFixedTick(kPrimaryViewportId, nextCam);
    }

    Result<void> SpawnCandidateVfx(uint64_t targetWorldKey, float px, float py, vfx::EffectInstanceHandle& outHandle,
                                   const vfx::CompiledEmitter* overrideEmitter = nullptr) noexcept {
        outHandle = vfx::EffectInstanceHandle{};
        const uint64_t worldKey = targetWorldKey != 0u ? targetWorldKey : 1u;
        if (overrideEmitter != nullptr) {
            Result<vfx::EffectInstanceHandle> spawned =
                vfxSystem.SpawnEmitter(*overrideEmitter, worldKey, vfx::Vec3(px, py, 0.0f));
            if (spawned.IsErr()) {
                return spawned.GetError();
            }
            outHandle = spawned.Value();
            return Result<void>::Success();
        }
        if (hasLoadedVfxEffect && loadedVfxEffect.IsValid()) {
            Result<vfx::EffectInstanceHandle> spawned =
                vfxSystem.SpawnEffect(loadedVfxEffect.Compiled(), worldKey, vfx::Vec3(px, py, 0.0f));
            if (spawned.IsErr()) {
                return spawned.GetError();
            }
            outHandle = spawned.Value();
            return Result<void>::Success();
        }
        if (hasLoadedVfxEmitter && loadedVfxEmitter.IsValid()) {
            Result<vfx::EffectInstanceHandle> spawned =
                vfxSystem.SpawnEmitter(loadedVfxEmitter.compiled, worldKey, vfx::Vec3(px, py, 0.0f));
            if (spawned.IsErr()) {
                return spawned.GetError();
            }
            outHandle = spawned.Value();
            return Result<void>::Success();
        }
        const vfx::EmitterDesc em = MakeDefaultTrailEmitter(renderer.TrailTexture(), renderer.ParticleTexture());
        const vfx::EffectAssetDesc assetDesc{UINT64_C(0x5202), Span<const vfx::EmitterDesc>(&em, 1u)};
        Result<vfx::CompiledEffectAsset> compiled = vfx::CompileEffectAsset(assetDesc, allocator);
        if (compiled.IsErr()) {
            return compiled.GetError();
        }
        Result<vfx::EffectInstanceHandle> spawned =
            vfxSystem.SpawnEffect(compiled.Value(), worldKey, vfx::Vec3(px, py, 0.0f));
        if (spawned.IsErr()) {
            return spawned.GetError();
        }
        outHandle = spawned.Value();
        return Result<void>::Success();
    }

    void CommitCandidateVfx(uint64_t committedWorldKey, vfx::EffectInstanceHandle nextHandle,
                            uint64_t restoredSteps) noexcept {
        if (committedWorldKey != 0u && committedWorldKey != vfxSystem.ActiveWorldKey()) {
            vfxSystem.SetActiveWorld(committedWorldKey, true);
        } else if (vfxHandle.IsValid() && vfxHandle != nextHandle) {
            (void)vfxSystem.StopEffect(vfxHandle, true);
            (void)vfxSystem.DestroyEffect(vfxHandle);
        }
        vfxHandle = nextHandle;
        vfxQuadOut.Reset();
        vfxTrailOut.Reset();
        state.vfxStepCount = restoredSteps;
        if (vfxOutputSet.ActiveDeviceGeneration() > 0u && !deviceLost && renderer.IsInitialized()) {
            (void)StageAndCommitVfxOutputSet(++vfxOutputGeneration, false);
        }
    }

    void RefreshLoadedVfxOutputHandles() noexcept {
        if (hasLoadedVfxEmitter && loadedVfxEmitter.IsValid()) {
            vfx::EmitterDesc& desc = loadedVfxEmitter.compiled.desc;
            for (uint32_t i = 0u; i < desc.outputCount && i < vfx::kMaxOutputsPerEmitter; ++i) {
                vfx::OutputConfig& outCfg = desc.outputs[i];
                if (i < loadedVfxEmitter.outputKeyCount) {
                    const vfx::VfxOutputResourceKeys& keys = loadedVfxEmitter.outputKeys[i];
                    outCfg.texture = ResolveRuntimeVfxTexture(&renderer, keys.textureKey.View());
                    outCfg.sampler = ResolveRuntimeVfxSampler(&renderer, keys.samplerKey.View());
                    outCfg.pipeline = ResolveRuntimeVfxPipeline(&renderer, keys.pipelineKey.View());
                } else {
                    outCfg.texture = (outCfg.type == vfx::OutputType::CanvasTrail) ? renderer.TrailTexture()
                                                                                    : renderer.ParticleTexture();
                    outCfg.sampler = renderer.NearestSampler();
                    outCfg.pipeline = (outCfg.type == vfx::OutputType::CanvasTrail) ? renderer.MeshAlphaPipeline()
                                                                                     : renderer.QuadAlphaPipeline();
                }
            }
        }
        if (vfxOutputSet.ActiveDeviceGeneration() > 0u && !deviceLost && renderer.IsInitialized()) {
            (void)StageAndCommitVfxOutputSet(++vfxOutputGeneration, false);
        }
    }

    Result<void> StageAndCommitVfxOutputSet(uint64_t nextGen, bool honorFaultInjection) noexcept {
        if (!renderer.IsInitialized() || renderer.IsDeviceLost()) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::DeviceLost, "renderer unavailable for VFX rebuild", 64u));
        }
        VfxOutputFallbackKeys fb{};
        (void)fb.textureKey.TrySet(StringView("particle"));
        (void)fb.samplerKey.TrySet(StringView("nearest"));
        (void)fb.instancedPipelineKey.TrySet(StringView("quad"));
        (void)fb.meshPipelineKey.TrySet(StringView("mesh"));

        Array<VfxOutputBindingSpec> specs(allocator);
        const uint32_t instGen = vfxHandle.IsValid() ? vfxHandle.generation : 0u;
        if (instGen != 0u) {
            size_t reserveCount = 4u;
            if (hasLoadedVfxEffect && loadedVfxEffect.IsValid()) {
                reserveCount = loadedVfxEffect.Compiled().Emitters().Size() * vfx::kMaxOutputsPerEmitter;
            } else if (hasLoadedVfxEmitter && loadedVfxEmitter.IsValid()) {
                reserveCount = loadedVfxEmitter.compiled.desc.outputCount;
            }
            if (reserveCount < 4u) {
                reserveCount = 4u;
            }
            if (!specs.Reserve(reserveCount)) {
                return Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::OutOfMemory, "VFX output spec reserve failed", 65u));
            }
            if (hasLoadedVfxEffect && loadedVfxEffect.IsValid()) {
                const Span<const vfx::CompiledEmitter> emitters = loadedVfxEffect.Compiled().Emitters();
                const Span<const vfx::LoadedEmitterOutputKeys> keyTable = loadedVfxEffect.EmitterOutputKeys();
                for (uint32_t e = 0u; e < static_cast<uint32_t>(emitters.Size()); ++e) {
                    const vfx::EmitterDesc& ed = emitters[e].desc;
                    for (uint32_t o = 0u; o < ed.outputCount && o < vfx::kMaxOutputsPerEmitter; ++o) {
                        VfxOutputBindingSpec sp{};
                        sp.instanceGeneration = instGen;
                        sp.emitterIndex = e;
                        sp.outputIndex = o;
                        sp.baseConfig = ed.outputs[o];
                        if (e < static_cast<uint32_t>(keyTable.Size()) && o < keyTable[e].outputCount) {
                            sp.resourceKeys = keyTable[e].outputs[o];
                        } else {
                            (void)sp.resourceKeys.textureKey.TrySet(
                                ed.outputs[o].type == vfx::OutputType::CanvasTrail ? StringView("trail")
                                                                                   : StringView("particle"));
                            (void)sp.resourceKeys.pipelineKey.TrySet(
                                ed.outputs[o].type == vfx::OutputType::CanvasTrail ? StringView("mesh")
                                                                                   : StringView("quad"));
                        }
                        if (!specs.TryPushBack(sp)) {
                            return Result<void>::Failure(
                                MakeRuntimeError(ErrorCode::OutOfMemory, "VFX output spec push failed", 65u));
                        }
                    }
                }
            } else if (hasLoadedVfxEmitter && loadedVfxEmitter.IsValid()) {
                const vfx::EmitterDesc& ed = loadedVfxEmitter.compiled.desc;
                for (uint32_t o = 0u; o < ed.outputCount && o < vfx::kMaxOutputsPerEmitter; ++o) {
                    VfxOutputBindingSpec sp{};
                    sp.instanceGeneration = instGen;
                    sp.emitterIndex = 0u;
                    sp.outputIndex = o;
                    sp.baseConfig = ed.outputs[o];
                    if (o < loadedVfxEmitter.outputKeyCount) {
                        sp.resourceKeys = loadedVfxEmitter.outputKeys[o];
                    } else {
                        (void)sp.resourceKeys.textureKey.TrySet(
                            ed.outputs[o].type == vfx::OutputType::CanvasTrail ? StringView("trail")
                                                                               : StringView("particle"));
                        (void)sp.resourceKeys.pipelineKey.TrySet(
                            ed.outputs[o].type == vfx::OutputType::CanvasTrail ? StringView("mesh")
                                                                               : StringView("quad"));
                    }
                    if (!specs.TryPushBack(sp)) {
                        return Result<void>::Failure(
                            MakeRuntimeError(ErrorCode::OutOfMemory, "VFX output spec push failed", 65u));
                    }
                }
            } else {
                // Default built-in 2-output trail + quad emitter.
                for (uint32_t o = 0u; o < 2u; ++o) {
                    VfxOutputBindingSpec sp{};
                    sp.instanceGeneration = instGen;
                    sp.emitterIndex = 0u;
                    sp.outputIndex = o;
                    sp.baseConfig.type = (o == 0u) ? vfx::OutputType::CanvasTrail : vfx::OutputType::CanvasQuad;
                    (void)sp.resourceKeys.textureKey.TrySet(o == 0u ? StringView("trail") : StringView("particle"));
                    (void)sp.resourceKeys.pipelineKey.TrySet(o == 0u ? StringView("mesh") : StringView("quad"));
                    if (!specs.TryPushBack(sp)) {
                        return Result<void>::Failure(
                            MakeRuntimeError(ErrorCode::OutOfMemory, "VFX default spec push failed", 65u));
                    }
                }
            }
        }

        struct ResolverCtx {
            const Renderer2D* renderer = nullptr;
            bool failOnPipeline = false;
            uint32_t pipelineCalls = 0u;
            uint32_t totalExpectedPipelines = 0u;
        } rctx{&renderer, honorFaultInjection && failNextVfxRebuildForTest, 0u,
               2u + static_cast<uint32_t>(specs.Size())};

        VfxOutputDeviceResolver resolver{};
        resolver.userData = &rctx;
        resolver.resolveTexture = [](void* ud, StringView key, vfx::OutputType type) noexcept -> Result<rhi::TextureHandle> {
            const auto* rc = static_cast<const ResolverCtx*>(ud);
            rhi::TextureHandle h =
                !key.IsEmpty() ? ResolveRuntimeVfxTexture(const_cast<Renderer2D*>(rc->renderer), key)
                               : (type == vfx::OutputType::CanvasTrail ? rc->renderer->TrailTexture()
                                                                       : rc->renderer->ParticleTexture());
            if (!h.IsValid()) {
                return Result<rhi::TextureHandle>::Failure(
                    MakeRuntimeError(ErrorCode::InvalidHandle, "VFX texture resolve failed", 66u));
            }
            return Result<rhi::TextureHandle>::Success(h);
        };
        resolver.resolveSampler = [](void* ud, StringView key, vfx::OutputType) noexcept -> Result<rhi::SamplerHandle> {
            const auto* rc = static_cast<const ResolverCtx*>(ud);
            const rhi::SamplerHandle h = ResolveRuntimeVfxSampler(const_cast<Renderer2D*>(rc->renderer), key);
            if (!h.IsValid()) {
                return Result<rhi::SamplerHandle>::Failure(
                    MakeRuntimeError(ErrorCode::InvalidHandle, "VFX sampler resolve failed", 67u));
            }
            return Result<rhi::SamplerHandle>::Success(h);
        };
        resolver.resolvePipeline = [](void* ud, StringView key,
                                      vfx::OutputType type) noexcept -> Result<rhi::RenderPipelineHandle> {
            auto* rc = static_cast<ResolverCtx*>(ud);
            ++rc->pipelineCalls;
            if (rc->failOnPipeline && rc->pipelineCalls >= rc->totalExpectedPipelines) {
                return Result<rhi::RenderPipelineHandle>::Failure(
                    MakeRuntimeError(ErrorCode::InternalError, "injected VFX final pipeline rebuild failure", 68u));
            }
            rhi::RenderPipelineHandle h{};
            if (!key.IsEmpty()) {
                h = ResolveRuntimeVfxPipeline(const_cast<Renderer2D*>(rc->renderer), key);
            } else {
                h = (type == vfx::OutputType::CanvasTrail) ? rc->renderer->MeshAlphaPipeline()
                                                           : rc->renderer->QuadAlphaPipeline();
            }
            if (!h.IsValid()) {
                return Result<rhi::RenderPipelineHandle>::Failure(
                    MakeRuntimeError(ErrorCode::InvalidHandle, "VFX pipeline resolve failed", 68u));
            }
            return Result<rhi::RenderPipelineHandle>::Success(h);
        };

        Result<void> st = vfxOutputSet.StageRebuild(nextGen, fb, specs.AsSpan(), resolver);
        if (honorFaultInjection && failNextVfxRebuildForTest) {
            failNextVfxRebuildForTest = false;
        }
        if (st.IsErr()) {
            lastVfxRenderStats.outputState = static_cast<VfxOutputState>(static_cast<uint8_t>(vfxOutputSet.State()));
            return st;
        }
        Result<void> cm = vfxOutputSet.CommitRebuildAtFrameBoundary(&vfxSystem);
        lastVfxRenderStats.outputState = static_cast<VfxOutputState>(static_cast<uint8_t>(vfxOutputSet.State()));
        lastVfxRenderStats.activeDeviceGeneration = vfxOutputSet.ActiveDeviceGeneration();
        lastVfxRenderStats.bindingCount = static_cast<uint32_t>(vfxOutputSet.ActiveBindings().Size());
        lastVfxRenderStats.isMultiEmitterEffect = hasLoadedVfxEffect && loadedVfxEffect.IsValid();
        lastVfxRenderStats.emitterCount =
            lastVfxRenderStats.isMultiEmitterEffect
                ? static_cast<uint32_t>(loadedVfxEffect.Compiled().Emitters().Size())
                : 1u;
        return cm;
    }

    void CancelCandidateVfx(vfx::EffectInstanceHandle& candidateHandle) noexcept {
        if (candidateHandle.IsValid()) {
            (void)vfxSystem.StopEffect(candidateHandle, true);
            (void)vfxSystem.DestroyEffect(candidateHandle);
            candidateHandle = vfx::EffectInstanceHandle{};
        }
    }

    void CancelHudPress() noexcept {
        hudPressActive = false;
        hudPressClickEligible = false;
        hudPressPointerId = 0u;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        hudPressElement = ui::UiElementHandle{};
#endif
    }

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    [[nodiscard]] ui::UiElementHandle FindHudInteractiveElement(int32_t designX, int32_t designY) const noexcept {
        if (!uiEnabled || !uiSystem.IsInitialized() || !uiCtx.IsValid()) {
            return ui::UiElementHandle{};
        }
        const ui::UiElementHandle candidates[3]{elActionBtn, elLocaleBtn, elRestartBtn};
        for (uint32_t i = 0u; i < 3u; ++i) {
            const ui::UiElementHandle el = candidates[i];
            if (!el.IsValid() || !uiSystem.IsHitTarget(el)) {
                continue;
            }
            Result<ui::UiRectI> r = uiSystem.GetElementRect(el);
            if (r.IsOk() && r.Value().Contains(designX, designY)) {
                return el;
            }
        }
        return ui::UiElementHandle{};
    }

    void DrainPausedHudActions() noexcept {
        if (!uiEnabled || !uiSystem.IsInitialized() || !uiCtx.IsValid()) {
            return;
        }
        ui::UiActionEvent pausedEvents[16]{};
        const size_t n = uiSystem.DrainActionEvents(uiCtx, Span<ui::UiActionEvent>(pausedEvents, 16u));
        for (size_t i = 0u; i < n; ++i) {
            if (pausedEvents[i].actionId == kUiActionToggleLocale && loc) {
                const StringView cur(state.activeLocale);
                const StringView next =
                    (cur == StringView("zh-Hans")) ? StringView("en-US") : StringView("zh-Hans");
                if (SwitchLocaleTransactional(next).IsOk()) {
                    CopyUtf8(state.activeLocale, sizeof(state.activeLocale), next);
                    (void)RecomputeCanonicalHash();
                }
            }
        }
    }
#endif

    [[nodiscard]] bool IsHudPressStillValid(uint64_t pointerId) const noexcept {
        if (!hudPressActive || hudPressPointerId != pointerId) {
            return false;
        }
        if (hudPressSurfaceVersion != screenAdapter.MetricsRevision() || hudPressWorldKey != activeWorldKey) {
            return false;
        }
        const uint64_t curLocGen = loc ? loc->Generation() : 0u;
        if (hudPressLocaleGen != curLocGen) {
            return false;
        }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        const uint32_t curDepth = uiWindowStack.IsInitialized() ? uiWindowStack.GetStackDepth() : 0u;
        if (hudPressWindowDepth != curDepth) {
            return false;
        }
        if (hudPressElement.IsValid() && !uiSystem.IsHitTarget(hudPressElement)) {
            return false;
        }
#endif
        return true;
    }

    [[nodiscard]] bool HitTestHudElement(int32_t designX, int32_t designY) const noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (!uiEnabled || !uiSystem.IsInitialized() || !uiCtx.IsValid()) {
            return false;
        }
        if (FindHudInteractiveElement(designX, designY).IsValid()) {
            return true;
        }
        if (elHudBar.IsValid()) {
            Result<ui::UiRectI> r = uiSystem.GetElementRect(elHudBar);
            if (r.IsOk() && r.Value().Contains(designX, designY)) {
                return true;
            }
        }
#else
        (void)designX;
        (void)designY;
#endif
        return false;
    }

    void OnModalBarrierChanged(bool modalActive, int32_t /*barrierIndex*/) noexcept {
        ++modalBarrierChangeCount;
        CancelHudPress();
        if (!input.IsInitialized()) {
            return;
        }
        if (modalActive && !modalUiContextToken.Active()) {
            input::InputContext ctx{};
            ctx.priority = 900;
            ctx.mode = input::ContextBlockMode::BlockLower;
            Result<input::ContextToken> tok = input.PushContext(ctx);
            if (tok.IsOk()) {
                modalUiContextToken = std::move(tok.Value());
                input.ClearPointerDown();
            }
        } else if (!modalActive && modalUiContextToken.Active()) {
            input.PopContext(modalUiContextToken);
        }
    }

    static void OnWindowStackCancelTarget(void* userData, uint64_t targetId) noexcept {
        auto* self = static_cast<Runtime2DAppImpl*>(userData);
        if (self != nullptr && self->input.IsInitialized() && targetId != 0u) {
            (void)self->input.CancelTarget(targetId);
        }
    }

    static void OnWindowStackCancelAllCaptures(void* userData, bool uiOnly) noexcept {
        auto* self = static_cast<Runtime2DAppImpl*>(userData);
        if (self != nullptr) {
            self->CancelHudPress();
            if (self->input.IsInitialized()) {
                (void)self->input.CancelAllCaptures(uiOnly);
            }
        }
    }

    static void OnWindowStackModalBarrierChanged(void* userData, bool modalActive, int32_t barrierIndex) noexcept {
        auto* self = static_cast<Runtime2DAppImpl*>(userData);
        if (self != nullptr) {
            self->OnModalBarrierChanged(modalActive, barrierIndex);
        }
    }

    static uint64_t RouteHitTestCallback(void* userData, Vec2 designPos) noexcept {
        auto* self = static_cast<Runtime2DAppImpl*>(userData);
        if (self == nullptr) {
            return 0u;
        }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        const int32_t ix = static_cast<int32_t>(floorf(designPos.x));
        const int32_t iy = static_cast<int32_t>(floorf(designPos.y));
        if (self->uiWindowStack.IsInitialized() && self->uiWindowStack.GetStackDepth() > 0u) {
            const uint64_t wsTarget = self->uiWindowStack.HitTestTargetId(ix, iy);
            if (wsTarget != 0u) {
                return wsTarget;
            }
        }
        if (self->HitTestHudElement(ix, iy)) {
            return kHudUiTargetId;
        }
#else
        (void)designPos;
#endif
        return 0u;
    }

    static void RoutePointerCallback(void* userData, const input::PointerEvent& ev) noexcept {
        auto* self = static_cast<Runtime2DAppImpl*>(userData);
        if (self != nullptr) {
            self->lastRoutedPointerTarget = ev.target;
            self->lastRoutedClickEligible = ev.clickEligible;
        }
    }

    static void OnHostReleaseKeysStatic(void* userData) noexcept {
        auto* self = static_cast<Runtime2DAppImpl*>(userData);
        if (self != nullptr) {
            self->HandleHostReleaseKeys();
        }
    }

    void HandleHostReleaseKeys() noexcept {
        CancelHudPress();
        DiscardRolledBackInputCandidate();
        if (loc) {
            loc->PointerGate().InvalidateForGeneration(loc->InteractionGeneration() + 1u);
        }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (uiWindowStack.IsInitialized()) {
            uiWindowStack.OnWindowFocusLost();
        }
#endif
        if (input.IsInitialized()) {
            lastReleaseKeysResult = input.OnHostSuspend(pendingSuspendHostUs, true);
        } else {
            lastReleaseKeysResult = Result<void>::Success();
        }
    }

    void CollectRetiredHudLayouts() noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (hudLocaleConsumer && device != nullptr && !deviceLost && !device->IsLost()) {
            device->Poll();
            (void)hudLocaleConsumer->CollectRetired(*device);
        }
#endif
    }

    Result<void> SwitchLocaleTransactional(StringView nextLocale,
                                           Span<const UiWindowLocaleReloadItem> windowOverrides = {}) noexcept {
        if (!loc) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "LocalizationServer uninitialized"));
        }
        CollectRetiredHudLayouts();
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        pendingWindowLocaleOverrides = windowOverrides;
#else
        (void)windowOverrides;
#endif
        Result<void> r = loc->SetActiveLocale(nextLocale);
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        pendingWindowLocaleOverrides = {};
        hudCandidateRmlOverride.Clear();
#endif
        if (r.IsErr()) {
            return r;
        }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (uiEnabled && hudLocaleConsumer) {
            hudText = hudLocaleConsumer->StagedHudText();
            const HudElementSet& els = hudLocaleConsumer->StagedElements();
            elHudBar = els.bar;
            elHudTitle = els.title;
            elHudLevel = els.level;
            elHudScore = els.score;
            elHudStatus = els.status;
            elActionBtn = els.actionBtn;
            elLocaleBtn = els.localeBtn;
            elRestartBtn = els.restartBtn;
            const ui::UiLocaleView view = hudLocaleConsumer->AcquireView();
            if (view.context.IsValid()) {
                uiCtx = view.context;
                uiDoc = view.document;
                (void)uiSystem.BeginStep(uiCtx, state.simTick + 1u);
                (void)hudLocaleConsumer->ReleaseView(view.document);
            }
            CollectRetiredHudLayouts();
        }
#endif
        CancelHudPress();
        if (input.IsInitialized()) {
            (void)input.CancelAllCaptures(true);
        }
        return Result<void>::Success();
    }

    Result<void> ApplyWorldSnapshotTransactional(const WorldSnapshotData& candidate, bool clearHeldInput) noexcept {
        if (!worldManager || !syncPlanner || activeWorldKey == 0u) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "WorldManager uninitialized", 50u));
        }
        // Phase 1: Full pre-validation (ZERO mutation to live state on any error).
        Result<void> valid = ValidateWorldSnapshot(candidate);
        if (valid.IsErr()) {
            LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Snapshot"), StringView("rt.snapshot_invalid"),
                     valid.GetError().message, valid.GetError().code);
            return valid;
        }

        // Capture rollback checkpoints BEFORE entering candidate build (C20-01: export failure aborts immediately
        // unless recovering explicitly from an already-quarantined world).
        ScriptFieldKV prevScriptFields[kMaxScriptFields]{};
        uint32_t prevScriptFieldCount = 0u;
        bool hasScriptBackup = false;
        if (!worldQuarantined && scriptHost != nullptr && scriptHost->CurrentVersion() > 0u) {
            Result<void> exp =
                scriptHost->ExportState(Span<ScriptFieldKV>(prevScriptFields, kMaxScriptFields), prevScriptFieldCount);
            if (exp.IsErr()) {
                LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Script"),
                         StringView("rt.snapshot_script_backup_error"), exp.GetError().message, exp.GetError().code);
                return exp;
            }
            hasScriptBackup = true;
        }

        // Phase 2: Shadow build SceneWorld with WorldManager next 64-bit WorldKey & replacement VFX BEFORE live mutation.
        Result<WorldKey> nextKeyRes = worldManager->NextReplacementKey(activeWorldKey);
        if (nextKeyRes.IsErr()) {
            LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Snapshot"), StringView("rt.world_key_overflow"),
                     nextKeyRes.GetError().message, nextKeyRes.GetError().code);
            return nextKeyRes.GetError();
        }
        const WorldKey nextSceneKey = nextKeyRes.Value();

        Unique<SceneWorld> candidateScene;
        Result<void> r = BuildCandidateSceneWorld(candidate, nextSceneKey, candidateScene);
        if (r.IsErr()) {
            LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Snapshot"), StringView("rt.snapshot_scene_failed"),
                     r.GetError().message, r.GetError().code);
            return r;
        }

        // Snapshot restoration runs outside fixed steps. Stage camera and jobs before touching
        // VFX, locale consumers or script fields, including the camera publication generation.
        camera::Camera2DSystem candidateCamera = camera;
        camera::Camera2DState nextCamState{};
        nextCamState.position = Vec2(candidate.cameraX, candidate.cameraY);
        nextCamState.zoom = candidate.cameraZoom > 0.0f ? candidate.cameraZoom : 1.0f;
        nextCamState.rotation = candidate.cameraRotation;
        r = candidateCamera.SetCameraState(kPrimaryViewportId, nextCamState);
        if (r.IsOk()) {
            r = candidateCamera.TeleportCamera(kPrimaryViewportId, nextCamState.position);
        }
        if (r.IsErr()) {
            return r;
        }
        auto visibility = ExecuteActorVisibilityJobPass(candidate, *candidateScene, candidateCamera);
        if (visibility.IsErr()) {
            LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Jobs"), StringView("rt.snapshot_vis_job_error"),
                     visibility.GetError().message, visibility.GetError().code);
            return visibility.GetError();
        }

        const Vec2 vfxAnchor = ResolveVfxAnchorForDriver(candidate);
        vfx::EffectInstanceHandle candidateVfx{};
        r = SpawnCandidateVfx(nextSceneKey, vfxAnchor.x, vfxAnchor.y, candidateVfx);
        if (r.IsErr()) {
            candidateVisibilityValid = false;
            return r;
        }

        char prevLocale[32]{};
        CopyUtf8(prevLocale, sizeof(prevLocale), StringView(state.activeLocale));

        bool localeChanged = false;
        bool scriptImported = false;
        auto rollbackExternal = [&](Error primaryErr) noexcept {
            candidateVisibilityValid = false;
            CancelCandidateVfx(candidateVfx);
            if (scriptImported && scriptHost != nullptr) {
                if (hasScriptBackup) {
                    Result<void> sr =
                        scriptHost->ImportState(Span<const ScriptFieldKV>(prevScriptFields, prevScriptFieldCount));
                    if (sr.IsErr()) {
                        EnterWorldQuarantine(primaryErr, sr.GetError());
                    }
                } else if (!worldQuarantined) {
                    EnterWorldQuarantine(primaryErr, MakeRuntimeError(ErrorCode::InvalidState,
                                                                      "missing script backup during snapshot rollback",
                                                                      82u));
                }
            }
            if (localeChanged && loc && prevLocale[0] != '\0') {
                (void)SwitchLocaleTransactional(StringView(prevLocale));
            }
        };

        if (loc && candidate.activeLocale[0] != '\0' && StringView(candidate.activeLocale) != StringView(prevLocale)) {
            r = SwitchLocaleTransactional(StringView(candidate.activeLocale));
            if (r.IsErr()) {
                rollbackExternal(r.GetError());
                return r;
            }
            localeChanged = true;
        }

        if (scriptHost != nullptr) {
            r = scriptHost->ImportState(Span<const ScriptFieldKV>(candidate.scriptFields, candidate.scriptFieldCount));
            if (r.IsErr()) {
                rollbackExternal(r.GetError());
                return r;
            }
            scriptImported = true;
        }

        // Phase 3: Atomic WorldManager::Replace (invalidates old WorldKey ONLY on success!).
        Result<WorldKey> replaced = worldManager->Replace(activeWorldKey, candidateScene);
        if (replaced.IsErr()) {
            rollbackExternal(replaced.GetError());
            return replaced.GetError();
        }
        activeWorldKey = replaced.Value();
        ++worldDataVersion;

        CommitCandidateVfx(activeWorldKey, candidateVfx, candidate.vfxStepCount);
        camera = candidateCamera;
        state = candidate;
        ClearWorldQuarantine();
        DiscardRolledBackInputCandidate();
        CancelHudPress();
        ClearBufferedUiActions();
        if (hostServices) {
            hostServices->asyncQueue.SetOwner(runtimeSessionId, activeWorldKey, worldDataVersion, true);
        }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        OnWindowWorldChanged();
#endif

        (void)RefreshLocalizedHudStrings();
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (uiEnabled && uiSystem.IsInitialized() && uiCtx.IsValid()) {
            ui::UiActionEvent scratch[16]{};
            (void)uiSystem.DrainActionEvents(uiCtx, Span<ui::UiActionEvent>(scratch, 16u));
            (void)uiSystem.BeginStep(uiCtx, state.simTick + 1u);
            (void)uiSystem.UpdateContext(uiCtx, 0.0);
        }
#endif
        if (clearHeldInput && input.AnyActionHeld()) {
            (void)input.OnFocusLost();
        }
        visibilityReadyForFrame = false;
        PublishCandidateVisibilityForActiveWorld();
        (void)RecomputeCanonicalHash();
        SyncDevObservationWorldReset(state.rngState);
        return Result<void>::Success();
    }

    void ClearBufferedUiActions() noexcept {
        pendingUiActionCount = 0u;
        stagedStepUiActionCount = 0u;
        stepUiActionsStaged = false;
        pendingUiAction = false;
        pendingUiLocaleToggle = false;
        pendingUiRestart = false;
    }

    void EnqueuePendingUiAction(uint32_t actionId) noexcept {
        if (pendingUiActionCount < kMaxBufferedUiActions) {
            pendingUiActionQueue[pendingUiActionCount++] = actionId;
        }
    }

    void RestoreStagedUiActionsOnRollback() noexcept {
        if (!stepUiActionsStaged) {
            return;
        }
        if (stagedStepUiActionCount > 0u) {
            uint32_t merged[kMaxBufferedUiActions]{};
            uint32_t mergedCount = 0u;
            for (uint32_t i = 0u; i < stagedStepUiActionCount && mergedCount < kMaxBufferedUiActions; ++i) {
                merged[mergedCount++] = stagedStepUiActions[i];
            }
            for (uint32_t i = 0u; i < pendingUiActionCount && mergedCount < kMaxBufferedUiActions; ++i) {
                merged[mergedCount++] = pendingUiActionQueue[i];
            }
            for (uint32_t i = 0u; i < mergedCount; ++i) {
                pendingUiActionQueue[i] = merged[i];
            }
            pendingUiActionCount = mergedCount;
        }
        stagedStepUiActionCount = 0u;
        stepUiActionsStaged = false;
    }

    void PublishCandidateVisibilityForActiveWorld() noexcept {
        if (!candidateVisibilityValid) {
            return;
        }
        actorVisibilityCount = candidateActorVisibilityCount;
        uint32_t visCnt = 0u;
        uint32_t cullCnt = 0u;
        for (uint32_t i = 0u; i < actorVisibilityCount; ++i) {
            actorVisibility[i] = candidateActorVisibility[i];
            if (actorVisibility[i].active) {
                if (actorVisibility[i].visible) {
                    ++visCnt;
                } else {
                    ++cullCnt;
                }
            }
        }
        lastVisibilityHash = candidateVisibilityHash;
        fixedVisibilityStats.tag = VisibilityPassTag::FixedStepGameplay;
        fixedVisibilityStats.worldKey = activeWorldKey;
        fixedVisibilityStats.simTick = state.simTick;
        fixedVisibilityStats.passSeq = ++nextFixedVisSeq;
        fixedVisibilityStats.actorCount = actorVisibilityCount;
        fixedVisibilityStats.visibleCount = visCnt;
        fixedVisibilityStats.culledCount = cullCnt;
        fixedVisibilityStats.visibilityHash = lastVisibilityHash;
        renderer.ApplyJobVisibilityResults(Span<const ActorVisibilityResult>(actorVisibility, actorVisibilityCount),
                                           lastVisibilityHash);
        visibilityReadyForFrame = true;
        candidateVisibilityValid = false;
    }

    void DisableDevObservationImpl() noexcept {
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
        if (devProbe) {
            (void)devProbe->Close();
            devProbe.Reset();
        }
        if (devProbeGpuCapture) {
            devProbeGpuCapture->CancelGpuCapture(0u);
            devProbeGpuCapture.Reset();
        }
        devProbePresentation.Reset();
        devProbeActive = false;
        devProbeBundleDigest = 0u;
#endif
    }

    void SyncDevObservationWorldReset(uint64_t seed) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
        if (!devProbeActive || !devProbe) {
            return;
        }
        const probe::Session info = devProbe->Info();
        const probe::Request req{info.sessionId, info.worldEpoch, devProbeNextReqId++};
        (void)devProbe->ResetWithSeed(req, seed != 0u ? seed : UINT64_C(1));
#else
        (void)seed;
#endif
    }

    // P0-02: Prepares a complete restart/level candidate inside FixedDecision WITHOUT replacing
    // activeWorldKey, SceneWorld, VFX, or UiWindowStack until OnFixedStepCommit!
    Result<void> PrepareStagedRestartInStep(uint32_t levelId, StringView sceneName) noexcept {
        if (!worldManager || !syncPlanner || activeWorldKey == 0u) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "WorldManager uninitialized", 30u));
        }
        if (stagedLevel.vfxHandle.IsValid()) {
            CancelCandidateVfx(stagedLevel.vfxHandle);
        }
        stagedLevel.Reset();

        stagedLevel.state = stepBackupState;
        // Preserve any same-step locale switch already staged on candidateState.
        CopyUtf8(stagedLevel.state.activeLocale, sizeof(stagedLevel.state.activeLocale),
                 StringView(candidateState.activeLocale));
        stagedLevel.state.rngState =
            initialRngSeed ^ (static_cast<uint64_t>(levelId) * UINT64_C(0x9E3779B97F4A7C15));
        stagedLevel.state.rngInc = 1u;

        Result<void> r = activeSim->OnReset(stagedLevel.state, levelId, sceneName);
        CopyUtf8(stagedLevel.state.gameId, sizeof(stagedLevel.state.gameId), StringView(stepBackupState.gameId));
        CopyUtf8(stagedLevel.state.activeLocale, sizeof(stagedLevel.state.activeLocale),
                 StringView(candidateState.activeLocale));
        if (r.IsErr()) {
            stagedLevel.Reset();
            return r;
        }

        r = ValidateWorldSnapshot(stagedLevel.state);
        if (r.IsErr()) {
            stagedLevel.Reset();
            return r;
        }

        Result<WorldKey> nextKeyRes = worldManager->NextReplacementKey(activeWorldKey);
        if (nextKeyRes.IsErr()) {
            stagedLevel.Reset();
            return nextKeyRes.GetError();
        }
        const WorldKey nextSceneKey = nextKeyRes.Value();

        r = BuildCandidateSceneWorld(stagedLevel.state, nextSceneKey, stagedLevel.scene);
        if (r.IsErr()) {
            stagedLevel.Reset();
            return r;
        }

        const Vec2 vfxAnchor = ResolveVfxAnchorForDriver(stagedLevel.state);
        r = SpawnCandidateVfx(nextSceneKey, vfxAnchor.x, vfxAnchor.y, stagedLevel.vfxHandle);
        if (r.IsErr()) {
            stagedLevel.Reset();
            return r;
        }

        if (scriptHost != nullptr) {
            Result<void> sr = scriptHost->Reset();
            // Mark script mutated even if Reset failed partway so rollback restores stepScriptBackup.
            stepScriptMutated = true;
            if (sr.IsErr()) {
                CancelCandidateVfx(stagedLevel.vfxHandle);
                stagedLevel.Reset();
                return sr;
            }
            stagedLevel.state.scriptVersion = scriptHost->CurrentVersion();
            uint32_t sfCount = 0u;
            Result<void> postExp = scriptHost->ExportState(
                Span<ScriptFieldKV>(stagedLevel.state.scriptFields, kMaxScriptFields), sfCount);
            if (postExp.IsErr()) {
                CancelCandidateVfx(stagedLevel.vfxHandle);
                stagedLevel.Reset();
                return postExp;
            }
            stagedLevel.state.scriptFieldCount = sfCount;
        }

        if (!stepCameraStepped) {
            stepCameraBackup = camera;
            stepCameraStepped = true;
        }
        camera::Camera2DState nextCamState{};
        nextCamState.position = Vec2(stagedLevel.state.cameraX, stagedLevel.state.cameraY);
        nextCamState.zoom = stagedLevel.state.cameraZoom > 0.0f ? stagedLevel.state.cameraZoom : 1.0f;
        nextCamState.rotation = stagedLevel.state.cameraRotation;
        r = camera.SetCameraState(kPrimaryViewportId, nextCamState);
        if (r.IsOk()) {
            r = camera.TeleportCamera(kPrimaryViewportId, nextCamState.position);
        }
        if (r.IsErr()) {
            CancelCandidateVfx(stagedLevel.vfxHandle);
            stagedLevel.Reset();
            return r;
        }

        stagedLevel.nextWorldKey = nextSceneKey;
        stagedLevel.active = true;
        candidateState = stagedLevel.state;
        stepWasRestart = true;
        return Result<void>::Success();
    }

    Result<void> LoadLevelTransactional(uint32_t levelId, StringView sceneName) noexcept {
        if (!worldManager || !syncPlanner || activeWorldKey == 0u) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "WorldManager uninitialized", 30u));
        }
        levelScratchPrev = state;

        // C20-01 contract: capture restorable script backup BEFORE entering candidate reset;
        // export failure aborts immediately without invoking OnReset or Reset() (except when recovering from quarantine).
        ScriptFieldKV prevScriptFields[kMaxScriptFields]{};
        uint32_t prevScriptFieldCount = 0u;
        bool hasScriptBackup = false;
        if (!worldQuarantined && scriptHost != nullptr && scriptHost->CurrentVersion() > 0u) {
            Result<void> exp =
                scriptHost->ExportState(Span<ScriptFieldKV>(prevScriptFields, kMaxScriptFields), prevScriptFieldCount);
            if (exp.IsErr()) {
                lastStepError = exp.GetError();
                CopyUtf8(lastFatalError, sizeof(lastFatalError), lastStepError.message);
                LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Script"),
                         StringView("rt.reset_script_backup_error"), StringView(lastFatalError), lastStepError.code);
                return exp;
            }
            hasScriptBackup = true;
        }

        levelScratchCand = levelScratchPrev;
        levelScratchCand.rngState = initialRngSeed ^ (static_cast<uint64_t>(levelId) * UINT64_C(0x9E3779B97F4A7C15));
        levelScratchCand.rngInc = 1u;
        Result<void> r = activeSim->OnReset(levelScratchCand, levelId, sceneName);
        CopyUtf8(levelScratchCand.gameId, sizeof(levelScratchCand.gameId), StringView(levelScratchPrev.gameId));
        CopyUtf8(levelScratchCand.activeLocale, sizeof(levelScratchCand.activeLocale),
                 StringView(levelScratchPrev.activeLocale));
        if (r.IsErr()) {
            lastStepError = r.GetError();
            CopyUtf8(lastFatalError, sizeof(lastFatalError), lastStepError.message);
            LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Scene"), StringView("rt.level_reset_error"),
                     StringView(lastFatalError), lastStepError.code);
            return r;
        }

        r = ValidateWorldSnapshot(levelScratchCand);
        if (r.IsErr()) {
            lastStepError = r.GetError();
            CopyUtf8(lastFatalError, sizeof(lastFatalError), lastStepError.message);
            LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Scene"), StringView("rt.level_validate_error"),
                     StringView(lastFatalError), lastStepError.code);
            return r;
        }

        Result<WorldKey> nextKeyRes = worldManager->NextReplacementKey(activeWorldKey);
        if (nextKeyRes.IsErr()) {
            lastStepError = nextKeyRes.GetError();
            CopyUtf8(lastFatalError, sizeof(lastFatalError), lastStepError.message);
            return nextKeyRes.GetError();
        }
        const WorldKey nextSceneKey = nextKeyRes.Value();

        Unique<SceneWorld> candidateScene;
        r = BuildCandidateSceneWorld(levelScratchCand, nextSceneKey, candidateScene);
        if (r.IsErr()) {
            return r;
        }

        const Vec2 vfxAnchor = ResolveVfxAnchorForDriver(levelScratchCand);
        vfx::EffectInstanceHandle candidateVfx{};
        r = SpawnCandidateVfx(nextSceneKey, vfxAnchor.x, vfxAnchor.y, candidateVfx);
        if (r.IsErr()) {
            return r;
        }

        bool scriptResetMutated = false;
        auto rollbackResetScript = [&](Error primaryErr) noexcept {
            CancelCandidateVfx(candidateVfx);
            if (scriptResetMutated && scriptHost != nullptr) {
                if (hasScriptBackup) {
                    Result<void> sr =
                        scriptHost->ImportState(Span<const ScriptFieldKV>(prevScriptFields, prevScriptFieldCount));
                    if (sr.IsErr()) {
                        EnterWorldQuarantine(primaryErr, sr.GetError());
                    }
                } else if (!worldQuarantined) {
                    EnterWorldQuarantine(
                        primaryErr,
                        MakeRuntimeError(ErrorCode::InvalidState, "missing script backup during reset rollback", 83u));
                }
            }
        };

        // P0-02 / C20-01: Never swallow scriptHost->Reset() OR post-Reset ExportState() errors!
        if (scriptHost != nullptr) {
            Result<void> sr = scriptHost->Reset();
            if (sr.IsErr()) {
                CancelCandidateVfx(candidateVfx);
                if (hasScriptBackup) {
                    Result<void> restoreRes =
                        scriptHost->ImportState(Span<const ScriptFieldKV>(prevScriptFields, prevScriptFieldCount));
                    if (restoreRes.IsErr()) {
                        EnterWorldQuarantine(sr.GetError(), restoreRes.GetError());
                    }
                }
                lastStepError = sr.GetError();
                const StringView diagText = scriptHost->LastDiagnostic();
                if (!worldQuarantined) {
                    CopyUtf8(lastFatalError, sizeof(lastFatalError),
                             !diagText.IsEmpty() ? diagText : lastStepError.message);
                }
                LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Script"), StringView("rt.script_reset_error"),
                         StringView(lastFatalError), lastStepError.code);
                return sr;
            }
            scriptResetMutated = true;
            levelScratchCand.scriptVersion = scriptHost->CurrentVersion();
            uint32_t sfCount = 0u;
            Result<void> postExp = scriptHost->ExportState(
                Span<ScriptFieldKV>(levelScratchCand.scriptFields, kMaxScriptFields), sfCount);
            if (postExp.IsErr()) {
                lastStepError = postExp.GetError();
                CopyUtf8(lastFatalError, sizeof(lastFatalError), lastStepError.message);
                rollbackResetScript(lastStepError);
                LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Script"),
                         StringView("rt.reset_post_export_error"), StringView(lastFatalError), lastStepError.code);
                return postExp;
            }
            levelScratchCand.scriptFieldCount = sfCount;
        }

        camera::Camera2DState prevCamState{};
        prevCamState.position = Vec2(levelScratchPrev.cameraX, levelScratchPrev.cameraY);
        prevCamState.zoom = levelScratchPrev.cameraZoom > 0.0f ? levelScratchPrev.cameraZoom : 1.0f;
        prevCamState.rotation = levelScratchPrev.cameraRotation;

        camera::Camera2DState nextCamState{};
        nextCamState.position = Vec2(levelScratchCand.cameraX, levelScratchCand.cameraY);
        nextCamState.zoom = levelScratchCand.cameraZoom > 0.0f ? levelScratchCand.cameraZoom : 1.0f;
        nextCamState.rotation = levelScratchCand.cameraRotation;
        r = camera.SetCameraState(kPrimaryViewportId, nextCamState);
        if (r.IsOk()) {
            r = camera.TeleportCamera(kPrimaryViewportId, nextCamState.position);
        }
        if (r.IsErr()) {
            (void)camera.SetCameraState(kPrimaryViewportId, prevCamState);
            (void)camera.TeleportCamera(kPrimaryViewportId, prevCamState.position);
            rollbackResetScript(r.GetError());
            return r;
        }

        // Validate candidate visibility job pass BEFORE WorldManager::Replace so any visibilityJobHook failure
        // aborts cleanly with zero mutation to activeWorldKey, SceneWorld, VFX, or UiWindowStack!
        candidateVisibilityValid = false;
        Result<uint64_t> visRes =
            ExecuteActorVisibilityJobPass(levelScratchCand, *candidateScene, camera);
        if (visRes.IsErr()) {
            (void)camera.SetCameraState(kPrimaryViewportId, prevCamState);
            (void)camera.TeleportCamera(kPrimaryViewportId, prevCamState.position);
            rollbackResetScript(visRes.GetError());
            lastStepError = visRes.GetError();
            CopyUtf8(lastFatalError, sizeof(lastFatalError), lastStepError.message);
            LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Jobs"), StringView("rt.level_vis_job_error"),
                     StringView(lastFatalError), lastStepError.code);
            return visRes.GetError();
        }

        // Atomic WorldManager::Replace (old WorldKey invalidated ONLY on success).
        Result<WorldKey> replaced = worldManager->Replace(activeWorldKey, candidateScene);
        if (replaced.IsErr()) {
            candidateVisibilityValid = false;
            (void)camera.SetCameraState(kPrimaryViewportId, prevCamState);
            (void)camera.TeleportCamera(kPrimaryViewportId, prevCamState.position);
            rollbackResetScript(replaced.GetError());
            return replaced.GetError();
        }
        activeWorldKey = replaced.Value();
        ++worldDataVersion;

        CommitCandidateVfx(activeWorldKey, candidateVfx, 0u);
        state = levelScratchCand;
        ClearWorldQuarantine();
        DiscardRolledBackInputCandidate();
        CancelHudPress();
        ClearBufferedUiActions();
        if (hostServices) {
            hostServices->asyncQueue.SetOwner(runtimeSessionId, activeWorldKey, worldDataVersion, true);
        }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        OnWindowWorldChanged();
#endif

        (void)RefreshLocalizedHudStrings();
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (uiEnabled && uiSystem.IsInitialized() && uiCtx.IsValid()) {
            ui::UiActionEvent scratch[16]{};
            (void)uiSystem.DrainActionEvents(uiCtx, Span<ui::UiActionEvent>(scratch, 16u));
            (void)uiSystem.BeginStep(uiCtx, 1u);
            (void)uiSystem.UpdateContext(uiCtx, 0.0);
        }
#endif
        visibilityReadyForFrame = false;
        PublishCandidateVisibilityForActiveWorld();
        (void)RecomputeCanonicalHash();
        SyncDevObservationWorldReset(state.rngState);
        LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Scene"), StringView("rt.level_load"),
                 StringView(state.sceneName));
        return Result<void>::Success();
    }

    Result<void> ConfigureScreenAdapter() noexcept {
        camera::ScreenAdapterConfig scfg{};
        scfg.designWidth = static_cast<float>(width);
        scfg.designHeight = static_cast<float>(height);
        scfg.scaleMode = scaleMode;
        scfg.safePolicy = safeAreaPolicy;
        scfg.maxDpr = maxDpr > 0.0f ? maxDpr : 2.0f;
        scfg.renderScale = 1.0f;

        camera::SurfaceMetrics metrics{};
        metrics.logicalWidth = width;
        metrics.logicalHeight = height;
        metrics.rawDpr = dpr > 0.0f ? dpr : 1.0f;
        metrics.safeArea = safeAreaInsets;

        const camera::NormalizedViewport fullViewport{};
        Result<void> r = screenAdapter.CommitSurface(metrics, scfg, fullViewport);
        if (r.IsOk()) {
            if (!camera.HasViewport(kPrimaryViewportId)) {
                r = camera.RegisterViewport(kPrimaryViewportId, scfg, fullViewport);
            }
            if (r.IsOk()) {
                r = camera.CommitViewport(kPrimaryViewportId, metrics, scfg, fullViewport);
            }
        }
        if (r.IsOk() && input.IsInitialized()) {
            r = input.SetSurface(screenAdapter);
        }
        return r;
    }

    Result<scene::SyncStats> UpdateSceneTransforms(const WorldSnapshotData& targetState) noexcept {
        SceneWorld* sw = ActiveSceneWorld();
        if (sw == nullptr || !syncPlanner) {
            return Result<scene::SyncStats>::Failure(
                MakeRuntimeError(ErrorCode::InvalidState, "active SceneWorld or SyncPlanner unavailable", 58u));
        }
        Result<void> proj = ProjectActorsToSpecs(targetState, candidateEntitySpecs, candidateEntitySpecCount);
        if (proj.IsErr()) {
            return proj.GetError();
        }
        return syncPlanner->Sync(
            *sw, Span<const scene::EntitySpec>(candidateEntitySpecs.Data(), candidateEntitySpecCount),
            DefaultSyncOptions());
    }

    Result<void> RespawnVfxFresh(uint64_t restoredSteps = 0u) noexcept {
        if (vfxHandle.IsValid()) {
            (void)vfxSystem.StopEffect(vfxHandle, true);
            (void)vfxSystem.DestroyEffect(vfxHandle);
            vfxHandle = vfx::EffectInstanceHandle{};
        }
        const uint64_t worldKey = activeWorldKey != 0u ? activeWorldKey : 1u;
        vfxSystem.ClearAllTrails(worldKey);
        vfxQuadOut.Reset();
        vfxTrailOut.Reset();

        const vfx::EmitterDesc em = MakeDefaultTrailEmitter(renderer.TrailTexture(), renderer.ParticleTexture());
        const vfx::EffectAssetDesc assetDesc{UINT64_C(0x5202), Span<const vfx::EmitterDesc>(&em, 1u)};
        Result<vfx::CompiledEffectAsset> compiled = vfx::CompileEffectAsset(assetDesc, allocator);
        if (compiled.IsErr()) {
            return compiled.GetError();
        }
        const Vec2 vfxAnchor = ResolveVfxAnchorForDriver(state);
        Result<vfx::EffectInstanceHandle> spawned =
            vfxSystem.SpawnEffect(compiled.Value(), worldKey, vfx::Vec3(vfxAnchor.x, vfxAnchor.y, 0.0f));
        if (spawned.IsErr()) {
            return spawned.GetError();
        }
        vfxHandle = spawned.Value();
        state.vfxStepCount = restoredSteps;
        return Result<void>::Success();
    }

    Result<void> BuildHudText(HudText& text, const i18n::LocaleSnapshot* snapshot) noexcept {
        if (!loc) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "LocalizationServer uninitialized"));
        }
        const i18n::LocArg lvlArg = i18n::LocArg::FromInt(StringView("level"), static_cast<int64_t>(state.levelId));
        Result<String> lvlStr = loc->FormatRequired(i18n::LocKey{"hud.level"}, Span<const i18n::LocArg>(&lvlArg, 1u), snapshot);
        if (lvlStr.IsErr()) {
            return lvlStr.GetError();
        }
        const i18n::LocArg scoreArg = i18n::LocArg::FromInt(StringView("score"), static_cast<int64_t>(state.score));
        Result<String> scoreStr =
            loc->FormatRequired(i18n::LocKey{"hud.score"}, Span<const i18n::LocArg>(&scoreArg, 1u), snapshot);
        if (scoreStr.IsErr()) {
            return scoreStr.GetError();
        }

        const bool hostBlocked = hostServices && hostServices->lifecycle.HostBlocked();
        const bool manualPaused = hostServices && hostServices->lifecycle.ManualPaused();
        const char* statusKey = hostBlocked ? "hud.status.focus_lost"
                                            : (manualPaused ? "hud.status.paused" : "hud.status.running");
        // Validate dormant status keys during locale preparation as well. A missing key
        // must not first surface when focus is lost or the game pauses.
        const char* keys[]{"hud.title", statusKey, "hud.btn.action", "hud.btn.locale", "hud.btn.restart",
                           "hud.status.running", "hud.status.paused", "hud.status.focus_lost"};
        StringView labels[5]{};
        const size_t count = snapshot != nullptr ? 8u : 5u;
        for (size_t i = 0u; i < count; ++i) {
            auto match = loc->ResolveRequired(i18n::LocKey{keys[i]}, snapshot);
            if (match.IsErr()) {
                return match.GetError();
            }
            if (i < 5u) {
                labels[i] = match.Value().entry->text.View();
            }
        }
        const auto& [title, status, action, locale, restart] = labels;
        if (title.Size() >= sizeof(text.title) || lvlStr.Value().View().Size() >= sizeof(text.level) ||
            scoreStr.Value().View().Size() >= sizeof(text.score) || status.Size() >= sizeof(text.status) ||
            action.Size() >= sizeof(text.action) || locale.Size() >= sizeof(text.locale) ||
            restart.Size() >= sizeof(text.restart)) {
            return MakeRuntimeError(ErrorCode::InvalidArgument, "localized HUD field exceeds UTF-8 capacity");
        }
        CopyUtf8(text.title, sizeof(text.title), title);
        CopyUtf8(text.level, sizeof(text.level), lvlStr.Value().View());
        CopyUtf8(text.score, sizeof(text.score), scoreStr.Value().View());
        CopyUtf8(text.status, sizeof(text.status), status);
        CopyUtf8(text.action, sizeof(text.action), action);
        CopyUtf8(text.locale, sizeof(text.locale), locale);
        CopyUtf8(text.restart, sizeof(text.restart), restart);
        return Result<void>::Success();
    }

    Result<void> RestoreHudText() noexcept {
        auto restored = BindHudText(hudText, true);
        if (restored.IsErr()) {
            const Error& error = restored.GetError();
            CopyUtf8(lastFatalError, sizeof(lastFatalError), error.message);
            LogEvent(diag::LogLevel::Error, StringView("Runtime2D.I18n"), StringView("rt.hud_rollback_failed"),
                     StringView(lastFatalError), error.code);
        }
        return restored;
    }

    Result<void> PrepareHudText(HudText& staged, const i18n::LocaleSnapshot* snapshot) noexcept {
        auto r = BuildHudText(staged, snapshot);
        if (r.IsErr()) {
            return r;
        }
        // Ordinary frames defer layout to the existing UI pass. A locale switch must finish layout before commit.
        r = BindHudText(staged, snapshot != nullptr);
        if (r.IsErr()) {
            // PublishSnapshot only rolls back previously prepared consumers.
            auto restored = RestoreHudText();
            if (restored.IsErr()) {
                return restored;
            }
        }
        return r;
    }

    Result<void> RefreshLocalizedHudStrings() noexcept {
        HudText staged{};
        auto r = PrepareHudText(staged, nullptr);
        if (r.IsOk()) {
            hudText = staged;
        } else {
            LogEvent(diag::LogLevel::Error, StringView("Runtime2D.I18n"), StringView("rt.hud_refresh_failed"),
                     r.GetError().message, r.GetError().code);
        }
        return r;
    }

    Result<void> BindHudText(const HudText& text, bool updateLayout) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (uiEnabled && uiSystem.IsInitialized() && uiCtx.IsValid() && uiDoc.IsValid()) {
            Result<void> r = uiSystem.SetBoundText(uiDoc, kHudFieldTitle, StringView(text.title));
            if (r.IsOk()) {
                r = uiSystem.SetBoundText(uiDoc, kHudFieldLevel, StringView(text.level));
            }
            if (r.IsOk()) {
                r = uiSystem.SetBoundText(uiDoc, kHudFieldScore, StringView(text.score));
            }
            if (r.IsOk()) {
                r = uiSystem.SetBoundText(uiDoc, kHudFieldStatus, StringView(text.status));
            }
            if (r.IsOk()) {
                r = uiSystem.SetBoundText(uiDoc, kHudFieldActionLabel, StringView(text.action));
            }
            if (r.IsOk()) {
                r = uiSystem.SetBoundText(uiDoc, kHudFieldLocaleLabel, StringView(text.locale));
            }
            if (r.IsOk()) {
                r = uiSystem.SetBoundText(uiDoc, kHudFieldRestartLabel, StringView(text.restart));
            }
            if (r.IsOk() && updateLayout) {
                r = uiSystem.UpdateContext(uiCtx, 0.0);
            }
            return r;
        }
#else
        (void)text;
        (void)updateLayout;
#endif
        return Result<void>::Success();
    }

    uint64_t RecomputeCanonicalHash() noexcept {
        if (worldQuarantined) {
            worldStateHash = 0u;
            return 0u;
        }
        HashBuilder h;
        h.Str(StringView(state.gameId));
        h.U32(state.levelId);
        h.Str(StringView(state.sceneName));
        h.Str(StringView(state.activeLocale));
        h.U64(state.simTick);
        h.U64(state.rngState);
        h.U64(state.rngInc);
        h.I32(state.score);
        h.I32(state.levelProgress);
        h.U32(state.actionCount);
        h.U32(state.jumpCount);
        h.F32(state.cameraX);
        h.F32(state.cameraY);
        h.F32(state.cameraZoom);
        h.F32(state.cameraRotation);
        h.U64(state.vfxStepCount);
        h.U32(state.scriptVersion);
        h.U32(state.scriptFieldCount);
        for (uint32_t i = 0u; i < state.scriptFieldCount && i < kMaxScriptFields; ++i) {
            h.U64(state.scriptFields[i].fieldId);
            h.I64(state.scriptFields[i].value);
        }
        const uint32_t n = state.actorCount <= kMaxActors ? state.actorCount : kMaxActors;
        h.U32(n);
        for (uint32_t i = 0u; i < n; ++i) {
            const ActorState2D& a = state.actors[i];
            h.U8(a.active ? 1u : 0u);
            if (!a.active) {
                continue;
            }
            h.U64(a.uuidHigh);
            h.U64(a.uuidLow);
            h.U64(a.parentUuidHigh);
            h.U64(a.parentUuidLow);
            h.U32(a.kind);
            h.U32(a.flags);
            h.F32(a.x);
            h.F32(a.y);
            h.F32(a.vx);
            h.F32(a.vy);
            h.F32(a.width);
            h.F32(a.height);
            h.F32(a.rotation);
            h.I32(a.hp);
            h.U32(a.colorRgba);
            h.U32(a.atlasTile);
            for (uint32_t c = 0u; c < 4u; ++c) {
                h.I64(a.custom[c]);
            }
        }
        worldStateHash = h.Finish();
        return worldStateHash;
    }

    void AbortStepInStage(Error error, StringView category, StringView locKey,
                          StringView diagOverride = StringView()) noexcept {
        if (!hasStepError) {
            hasStepError = true;
            lastStepError = error;
            CopyUtf8(lastFatalError, sizeof(lastFatalError),
                     !diagOverride.IsEmpty() ? diagOverride : error.message);
            LogEvent(diag::LogLevel::Error, category, locKey, StringView(lastFatalError), error.code);
        }
        if (kernel) {
            kernel->AbortFrame(lastStepError);
        }
    }

    // ---- Kernel Fixed-Step Commit & Rollback Boundaries (C04-01 / C22-02) ----
    // Invoked ONLY after ALL First / FixedUpdate / PostUpdate callbacks across ALL plugins
    // succeed and EngineApp has finalized m_tick and accumulator deduction. Allocation-free.
    void OnFixedStepCommit(uint64_t /*committedTick*/) noexcept {
        if (!stepActive) {
            return;
        }
        // P1-02: Permanently confirm this step's staged UI actions ONLY at OnFixedStepCommit.
        stagedStepUiActionCount = 0u;
        stepUiActionsStaged = false;

        if (stepWasRestart) {
            if (stagedLevel.active && worldManager && stagedLevel.scene) {
                Result<WorldKey> replaced = worldManager->Replace(activeWorldKey, stagedLevel.scene);
                if (replaced.IsOk()) {
                    activeWorldKey = replaced.Value();
                    ++worldDataVersion;
                    CommitCandidateVfx(activeWorldKey, stagedLevel.vfxHandle, 0u);
                    stagedLevel.vfxHandle = vfx::EffectInstanceHandle{};
                    state = stagedLevel.state;
                    ClearWorldQuarantine();
                    DiscardRolledBackInputCandidate();
                    CancelHudPress();
                    ClearBufferedUiActions();
                    if (hostServices) {
                        hostServices->asyncQueue.SetOwner(runtimeSessionId, activeWorldKey, worldDataVersion, true);
                    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
                    OnWindowWorldChanged();
#endif
                    (void)RefreshLocalizedHudStrings();
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
                    if (uiEnabled && uiSystem.IsInitialized() && uiCtx.IsValid()) {
                        ui::UiActionEvent scratch[16]{};
                        (void)uiSystem.DrainActionEvents(uiCtx, Span<ui::UiActionEvent>(scratch, 16u));
                        (void)uiSystem.BeginStep(uiCtx, state.simTick + 1u);
                        (void)uiSystem.UpdateContext(uiCtx, 0.0);
                    }
#endif
                    visibilityReadyForFrame = false;
                    PublishCandidateVisibilityForActiveWorld();
                    SyncDevObservationWorldReset(state.rngState);
                    LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Scene"), StringView("rt.level_load"),
                             StringView(state.sceneName));
                } else {
                    if (stagedLevel.vfxHandle.IsValid()) {
                        CancelCandidateVfx(stagedLevel.vfxHandle);
                    }
                    EnterWorldQuarantine(replaced.GetError(), replaced.GetError());
                }
                stagedLevel.Reset();
            }
            if (stepInputBegun) {
                (void)input.CommitStep(stepInputTick);
                stepInputBegun = false;
            }
            ++committedStepCount;
            stepActive = false;
            stepWasRestart = false;
            stepHasScriptBackup = false;
            stepScriptMutated = false;
            stepSceneSynced = false;
            stepCameraStepped = false;
            stepVfxTransformSet = false;
            stepHasPendingVfx = false;
            stepLocaleChanged = false;
            candidateVisibilityValid = false;
            (void)RecomputeCanonicalHash();
            return;
        }

        // Advance VFX only at the confirmed step boundary (never double-stepped on PostUpdate rollback).
        if (stepHasPendingVfx) {
            Result<void> vfxStepRes = vfxSystem.StepFixed(1u, stepPendingVfxDt);
            if (vfxStepRes.IsOk()) {
                ++candidateState.vfxStepCount;
            } else {
                LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Vfx"), StringView("rt.vfx_step_commit_error"),
                         vfxStepRes.GetError().message, vfxStepRes.GetError().code);
            }
            stepHasPendingVfx = false;
        }

        if (stepInputBegun) {
            (void)input.CommitStep(stepInputTick);
            stepInputBegun = false;
        }

        state = candidateState;
        lastScriptOut = candidateScriptOut;

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (uiEnabled && uiSystem.IsInitialized() && uiCtx.IsValid()) {
            (void)uiSystem.BeginStep(uiCtx, state.simTick + 1u);
        }
#endif

        PublishCandidateVisibilityForActiveWorld();

        (void)RecomputeCanonicalHash();
        ++committedStepCount;

        stepActive = false;
        stepHasScriptBackup = false;
        stepScriptMutated = false;
        stepSceneSynced = false;
        stepCameraStepped = false;
        stepVfxTransformSet = false;
        stepLocaleChanged = false;
        stepWasRestart = false;
    }

    // Invoked if First / FixedUpdate / ANY PostUpdate callback (including visibility or successor plugin)
    // calls AbortFrame or Shutdown interrupts the step. Restores every staged subsystem; quarantines world
    // if restoring script/scene state itself fails.
    void OnFixedStepRollback(uint64_t /*committedTick*/, Stage /*failedStage*/, Error firstError) noexcept {
        ++rolledBackStepCount;
        if (!hasStepError) {
            hasStepError = true;
            lastStepError = firstError;
            CopyUtf8(lastFatalError, sizeof(lastFatalError), firstError.message);
            LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Step"), StringView("rt.step_rollback"),
                     StringView(lastFatalError), firstError.code);
        }

        candidateVisibilityValid = false;
        stepHasPendingVfx = false;

        // P0-02: Discard staged level/restart candidate cleanly without ever touching activeWorldKey or SceneWorld!
        if (stagedLevel.active || stagedLevel.vfxHandle.IsValid() || stagedLevel.scene) {
            if (stagedLevel.vfxHandle.IsValid()) {
                CancelCandidateVfx(stagedLevel.vfxHandle);
            }
            stagedLevel.Reset();
        }

        if (stepVfxTransformSet && vfxHandle.IsValid()) {
            (void)vfxSystem.SetEffectTransform(vfxHandle, vfx::Vec3(stepPrevVfxAnchor.x, stepPrevVfxAnchor.y, 0.0f),
                                               0.0f, Vec2(1.0f, 1.0f));
            stepVfxTransformSet = false;
        }

        if (stepCameraStepped) {
            camera = stepCameraBackup;
            stepCameraStepped = false;
        }

        if (stepSceneSynced) {
            SceneWorld* sw = ActiveSceneWorld();
            if (sw != nullptr && syncPlanner) {
                Result<scene::SyncStats> rev = syncPlanner->Sync(
                    *sw, Span<const scene::EntitySpec>(backupEntitySpecs.Data(), backupEntitySpecCount),
                    DefaultSyncOptions());
                if (rev.IsErr()) {
                    EnterWorldQuarantine(lastStepError, rev.GetError());
                }
            } else {
                EnterWorldQuarantine(
                    lastStepError,
                    MakeRuntimeError(ErrorCode::InvalidState, "missing SceneWorld during rollback", 84u));
            }
            stepSceneSynced = false;
        }

        if (stepLocaleChanged && loc) {
            Result<void> locRev = SwitchLocaleTransactional(StringView(stepBackupState.activeLocale));
            if (locRev.IsErr()) {
                EnterWorldQuarantine(lastStepError, locRev.GetError());
            }
            stepLocaleChanged = false;
        }

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (uiEnabled && uiSystem.IsInitialized() && uiCtx.IsValid()) {
            uiSystem.DiscardPendingFields(uiCtx);
        }
#endif

        if (stepScriptMutated && scriptHost != nullptr) {
            if (!stepHasScriptBackup) {
                EnterWorldQuarantine(
                    lastStepError,
                    MakeRuntimeError(ErrorCode::InvalidState, "missing script backup during step rollback", 85u));
            } else {
                Result<void> sr =
                    scriptHost->ImportState(Span<const ScriptFieldKV>(stepScriptBackup, stepScriptBackupCount));
                if (sr.IsErr()) {
                    EnterWorldQuarantine(lastStepError, sr.GetError());
                }
            }
            stepScriptMutated = false;
        }

        if (stepInputBegun) {
            (void)input.RollbackStep(stepInputTick);
            stepInputBegun = false;
        }

        // P1-02: Return this step's staged UI click/restart/locale actions to pendingUiActionQueue so they are
        // never silently lost on failure and execute exactly once upon retry!
        RestoreStagedUiActionsOnRollback();
        pendingUiAction = false;
        pendingUiLocaleToggle = false;
        pendingUiRestart = false;

        state = stepBackupState;
        candidateState = stepBackupState;
        lastScriptOut = ScriptTickOutput{};
        candidateScriptOut = ScriptTickOutput{};

        stepActive = false;
        stepHasScriptBackup = false;
        stepWasRestart = false;
    }

    // ---- Kernel Stage Callbacks ----
    void StageFirst(float dt) noexcept {
        if (hasStepError) {
            return;
        }
        if (worldQuarantined) {
            AbortStepInStage(
                MakeRuntimeError(ErrorCode::InvalidState, "world quarantined; explicit snapshot or level recovery required",
                                 80u),
                StringView("Runtime2D.Recovery"), StringView("rt.world_quarantined"));
            return;
        }

        stepActive = true;
        stepHasScriptBackup = false;
        stepScriptMutated = false;
        stepInputBegun = false;
        stepSceneSynced = false;
        stepCameraStepped = false;
        stepVfxTransformSet = false;
        stepHasPendingVfx = false;
        stepLocaleChanged = false;
        stepWasRestart = false;
        candidateVisibilityValid = false;
        lastStepStructureChanges = 0u;
        lastStepCandidateBytes = sizeof(WorldSnapshotData);
        lastStepJobWaitNs = 0u;

        stepBackupState = state;
        candidateState = state;
        ++candidateState.simTick;
        pendingUiAction = false;
        pendingUiLocaleToggle = false;
        pendingUiRestart = false;

        // C20-01: capture restorable script backup BEFORE entering candidate; export failure aborts immediately.
        if (scriptHost != nullptr && scriptHost->CurrentVersion() > 0u) {
            stepScriptBackupCount = 0u;
            Result<void> exp =
                scriptHost->ExportState(Span<ScriptFieldKV>(stepScriptBackup, kMaxScriptFields), stepScriptBackupCount);
            if (exp.IsErr()) {
                AbortStepInStage(exp.GetError(), StringView("Runtime2D.Script"),
                                 StringView("rt.script_backup_export_error"));
                return;
            }
            stepHasScriptBackup = true;
            stepBackupState.scriptFieldCount = stepScriptBackupCount;
            for (uint32_t i = 0u; i < stepScriptBackupCount && i < kMaxScriptFields; ++i) {
                stepBackupState.scriptFields[i] = stepScriptBackup[i];
            }
        }

        // Snapshot pre-step scene entity specs so PostUpdate rollback can restore SceneWorld with 0 heap alloc.
        (void)ProjectActorsToSpecs(stepBackupState, backupEntitySpecs, backupEntitySpecCount);

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        // A rolled-back batch owns this retry. Leave newer HUD events in the UI queue for
        // the next step so a restart cannot bypass the failed action in FixedDecision.
        if (pendingUiActionCount == 0u && uiEnabled && uiSystem.IsInitialized() && uiCtx.IsValid()) {
            ui::UiActionEvent events[16]{};
            const size_t count = uiSystem.DrainActionEvents(uiCtx, Span<ui::UiActionEvent>(events, 16u));
            for (size_t i = 0u; i < count; ++i) {
                EnqueuePendingUiAction(events[i].actionId);
            }
        }
#endif
        // P1-02: Stage buffered UI actions for this fixed step; permanently confirmed only in OnFixedStepCommit,
        // and restored intact to pendingUiActionQueue on OnFixedStepRollback.
        // Same-step merge rule: identical action kinds in one step coalesce to a single per-step trigger.
        stagedStepUiActionCount = 0u;
        for (uint32_t i = 0u; i < pendingUiActionCount && i < kMaxBufferedUiActions; ++i) {
            const uint32_t aid = pendingUiActionQueue[i];
            stagedStepUiActions[stagedStepUiActionCount++] = aid;
            if (aid == kUiActionPrimary) {
                pendingUiAction = true;
            } else if (aid == kUiActionToggleLocale) {
                pendingUiLocaleToggle = true;
            } else if (aid == kUiActionRestart) {
                pendingUiRestart = true;
            }
        }
        pendingUiActionCount = 0u;
        stepUiActionsStaged = true;

        stepInputTick = input.Router().Tick() + 1u;
        Result<const input::ActionFrame*> begun = input.BeginStep(stepInputTick);
        if (begun.IsErr()) {
            AbortStepInStage(begun.GetError(), StringView("Runtime2D.Input"), StringView("rt.input_step_error"));
            return;
        }
        stepInputBegun = true;
        currentStepInput = input.BuildSimulationInput(candidateState.simTick, dt, pendingUiAction);
        if (currentStepInput.jumpBuffered) {
            (void)input.ConsumeBuffered(kActionJump);
        }
    }

    void FixedDecision(float) noexcept {
        if (hasStepError || !stepActive) {
            return;
        }
        if (pendingUiLocaleToggle && loc) {
            const StringView cur(candidateState.activeLocale);
            const StringView next = (cur == StringView("zh-Hans")) ? StringView("en-US") : StringView("zh-Hans");
            if (SwitchLocaleTransactional(next).IsOk()) {
                CopyUtf8(candidateState.activeLocale, sizeof(candidateState.activeLocale), next);
                stepLocaleChanged = true;
            }
        }
        if (pendingUiRestart) {
            char sceneBuf[48]{};
            CopyUtf8(sceneBuf, sizeof(sceneBuf), StringView(state.sceneName));
            // P0-02: Stage restart candidate WITHOUT replacing activeWorldKey / SceneWorld / VFX / UiWindowStack
            // before OnFixedStepCommit, so any PostUpdate failure rolls back cleanly!
            Result<void> rr = PrepareStagedRestartInStep(state.levelId, StringView(sceneBuf));
            if (rr.IsErr()) {
                AbortStepInStage(rr.GetError(), StringView("Runtime2D.Scene"), StringView("rt.ui_restart_error"));
                return;
            }
            return;
        }

        candidateScriptOut = ScriptTickOutput{};
        const ScriptTickOutput* scriptPtr = nullptr;
        if (scriptHost != nullptr && scriptHost->CurrentVersion() > 0u) {
            ScriptTickInput sin{};
            sin.simTick = candidateState.simTick;
            sin.moveX = currentStepInput.move.x;
            sin.moveY = currentStepInput.move.y;
            sin.jumpPressed = currentStepInput.jumpJustPressed || currentStepInput.jumpBuffered;
            sin.primaryPressed = currentStepInput.primaryJustPressed;
            sin.secondaryPressed = currentStepInput.secondaryJustPressed;
            sin.uiActionClicked = currentStepInput.uiActionTriggered;
            sin.levelId = candidateState.levelId;

            // P0-02 / C20-01: Capture Step() result; on error abort immediately (scriptHost leaves old fields intact).
            Result<void> scriptRes = scriptHost->Step(sin, candidateScriptOut);
            if (scriptRes.IsErr()) {
                candidateScriptOut = ScriptTickOutput{};
                AbortStepInStage(scriptRes.GetError(), StringView("Runtime2D.Script"), StringView("rt.script_error"),
                                 scriptHost->LastDiagnostic());
                return;
            }
            stepScriptMutated = true;

            candidateState.scriptVersion = candidateScriptOut.scriptVersion;
            uint32_t sfCount = 0u;
            Result<void> expRes = scriptHost->ExportState(
                Span<ScriptFieldKV>(candidateState.scriptFields, kMaxScriptFields), sfCount);
            if (expRes.IsErr()) {
                AbortStepInStage(expRes.GetError(), StringView("Runtime2D.Script"),
                                 StringView("rt.script_post_export_error"), scriptHost->LastDiagnostic());
                return;
            }
            candidateState.scriptFieldCount = sfCount;
            scriptPtr = &candidateScriptOut;
        }

        if (activeSim != nullptr) {
            Result<void> simRes = activeSim->OnFixedTick(candidateState, currentStepInput, scriptPtr);
            if (simRes.IsErr()) {
                AbortStepInStage(simRes.GetError(), StringView("Runtime2D.Sim"), StringView("rt.sim_error"));
                return;
            }
        }
    }

    void FixedStructuralCommit(float) noexcept {
        if (hasStepError || !stepActive || stepWasRestart) {
            return;
        }
        Result<scene::SyncStats> synced = UpdateSceneTransforms(candidateState);
        if (synced.IsErr()) {
            AbortStepInStage(synced.GetError(), StringView("Runtime2D.Scene"), StringView("rt.scene_sync_error"));
            return;
        }
        stepSceneSynced = true;
        const scene::SyncStats& st = synced.Value();
        lastStepActorCount = st.desiredCount;
        lastStepStructureChanges = st.removedCount + st.spawnedCount + st.reparentedCount + st.localUpdatedCount;
    }

    void FixedHierarchy(float) noexcept {
        if (hasStepError || !stepActive || stepWasRestart) {
            return;
        }
        if (SceneWorld* sw = ActiveSceneWorld()) {
            Result<unsigned> refreshed = sw->Refresh();
            if (refreshed.IsErr()) {
                AbortStepInStage(refreshed.GetError(), StringView("Runtime2D.Scene"),
                                 StringView("rt.scene_hierarchy_error"));
            }
        }
    }

    void FixedGatherInputs(float) noexcept {
        if (hasStepError || !stepActive || stepWasRestart) {
            return;
        }
        if (!stepCameraStepped) {
            stepCameraBackup = camera;
            stepCameraStepped = true;
        }
        ApplyLegacySandboxCameraGather(candidateState);
    }

    void FixedSimulate(float dt) noexcept {
        if (hasStepError || !stepActive || stepWasRestart) {
            return;
        }
        if (!stepCameraStepped) {
            stepCameraBackup = camera;
            stepCameraStepped = true;
        }
        Result<void> camRes = StepCameraForCurrentDriver(candidateState, dt);
        if (camRes.IsErr()) {
            AbortStepInStage(camRes.GetError(), StringView("Runtime2D.Camera"), StringView("rt.camera_step_error"));
            return;
        }

        // C18-01 contract: explicitly check SetEffectTransform and StepFixed preconditions;
        // propagate any error to the current fixed step so vfxStepCount only increments on confirmed success.
        if (vfxHandle.IsValid()) {
            stepPrevVfxAnchor = ResolveVfxAnchorForDriver(stepBackupState);
            const Vec2 vfxAnchor = ResolveVfxAnchorForDriver(candidateState);
            Result<void> trRes = vfxSystem.SetEffectTransform(vfxHandle, vfx::Vec3(vfxAnchor.x, vfxAnchor.y, 0.0f),
                                                              0.0f, Vec2(1.0f, 1.0f));
            if (trRes.IsErr()) {
                AbortStepInStage(trRes.GetError(), StringView("Runtime2D.Vfx"), StringView("rt.vfx_transform_error"));
                return;
            }
            stepVfxTransformSet = true;
        }
        Result<void> preVfx = vfxSystem.StepFixed(0u, dt);
        if (preVfx.IsErr()) {
            AbortStepInStage(preVfx.GetError(), StringView("Runtime2D.Vfx"), StringView("rt.vfx_step_error"));
            return;
        }
        stepPendingVfxDt = dt;
        stepHasPendingVfx = true;
    }

    void StagePostUpdate(float) noexcept {
        if (hasStepError || !stepActive) {
            return;
        }
        // Real JobSystem ParallelFor pass: computes per-actor world AABB & frustum visibility into staging buffers
        // for BOTH normal steps and staged in-step restarts. Failure propagates to AbortFrame -> OnFixedStepRollback.
        const SceneWorld* scene = stepWasRestart ? stagedLevel.scene.Get() : ActiveSceneWorld();
        if (scene == nullptr) {
            AbortStepInStage(MakeRuntimeError(ErrorCode::InvalidState, "visibility scene unavailable"),
                             StringView("Runtime2D.Scene"), StringView("rt.job_vis_error"));
            return;
        }
        Result<uint64_t> visRes = ExecuteActorVisibilityJobPass(candidateState, *scene, camera);
        if (visRes.IsErr()) {
            AbortStepInStage(visRes.GetError(), StringView("Runtime2D.Jobs"), StringView("rt.job_vis_error"));
            return;
        }
    }

    void StageUpdate(float dt) noexcept {
        if (hostServices && hostServices->Paused() && input.IsInitialized()) {
            (void)input.PumpOnly();
        }
        (void)camera.StepVisualFrame(kPrimaryViewportId, 1.0f, dt);
        (void)RefreshLocalizedHudStrings();
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (uiEnabled && uiSystem.IsInitialized()) {
            // While manually paused (and not host-blocked), menus remain responsive on the visual clock
            // while gameplay-only HUD action events (kUiActionPrimary) are discarded so they never leak on resume.
            if (hostServices && hostServices->lifecycle.ManualPaused() && !hostServices->lifecycle.HostBlocked() &&
                uiCtx.IsValid()) {
                ui::UiActionEvent pausedEvents[16]{};
                const size_t n = uiSystem.DrainActionEvents(uiCtx, Span<ui::UiActionEvent>(pausedEvents, 16u));
                for (size_t i = 0u; i < n; ++i) {
                    if (pausedEvents[i].actionId == kUiActionToggleLocale && loc) {
                        const StringView cur(state.activeLocale);
                        const StringView next =
                            (cur == StringView("zh-Hans")) ? StringView("en-US") : StringView("zh-Hans");
                        if (SwitchLocaleTransactional(next).IsOk()) {
                            CopyUtf8(state.activeLocale, sizeof(state.activeLocale), next);
                            (void)RecomputeCanonicalHash();
                        }
                    }
                }
            }
            if (uiCtx.IsValid()) {
                (void)uiSystem.UpdateContext(uiCtx, static_cast<double>(dt));
            }
            if (uiWindowStackCtx.IsValid() && uiWindowStack.IsInitialized() && uiWindowStack.GetStackDepth() > 0u) {
                (void)uiSystem.UpdateContext(uiWindowStackCtx, static_cast<double>(dt));
            }
            CollectRetiredHudLayouts();
        }
#endif
    }

    void DiscardExtractedCandidateFrame() noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (extractedUiFrameBegun && uiEnabled && uiSystem.IsInitialized()) {
            // C15 §6.3: Unsubmitted UI recording MUST explicitly finalize to release pending atlas pins.
            uiSystem.NotifyBatchSubmitted({}, true);
            ++totalUiBatchNotifications;
        }
        extractedUiFrameBegun = false;
        if (extractedHudView.document.IsValid() && hudLocaleConsumer) {
            (void)hudLocaleConsumer->ReleaseView(extractedHudView.document);
            CollectRetiredHudLayouts();
        }
        extractedHudView = ui::UiLocaleView{};
#else
        extractedUiFrameBegun = false;
#endif
        extractedFrameReady = false;
        extractedTargetOverride = rhi::TextureViewHandle{};
    }

    // C22-04 StageExtract: Builds a read-only render frame snapshot from committed world, asset, camera, VFX, and UI
    // state WITHOUT mutating simulation state, advancing simTick, or generating a full WorldSnapshotData recovery copy.
    Result<void> StageExtractImpl(rhi::TextureViewHandle targetOverride) noexcept {
        DiscardExtractedCandidateFrame();
        if (deviceLost || device == nullptr || device->IsLost() || renderer.IsDeviceLost()) {
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::DeviceLost, "device lost; call RebindDevice before extracting frame", 60u));
        }
        if (failNextExtractForTest) {
            failNextExtractForTest = false;
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::InternalError, "injected StageExtract failure", 69u));
        }
        SceneWorld* sw = ActiveSceneWorld();
        if (!renderer.IsInitialized() || sw == nullptr) {
            return Result<void>::Success();
        }

        const uint64_t tExtractStartNs = SampleMonotonicNs();

        // 1. Visual-interpolated culling (VisibilityPassTag::VisualInterpolated) — strictly separate from
        //    FixedStepGameplay visibility results (never overwrites actorVisibility / fixedVisibilityStats).
        Result<uint64_t> visRes = ExecuteVisualCullingPass(state, *sw);
        if (visRes.IsErr()) {
            return visRes.GetError();
        }

        // 2. Begin read-only Graphics2D stream on WorldCanvas.
        graphics.BeginFrame();
        renderer.ConfigureGraphics(graphics);
        Result<void> step = composer.ActivateCanvas(graphics, kWorldCanvasId);
        if (step.IsErr()) {
            return step;
        }

        // Draw arena backdrop quad (ensures deterministic clear/backdrop even before actors).
        render::DrawSubmitOptions bgOpts{};
        bgOpts.pipeline = renderer.QuadAlphaPipeline();
        bgOpts.sampler = renderer.NearestSampler();
        bgOpts.sortingLayer = -10;
        bgOpts.zIndex = 0;
        step = graphics.DrawRect(Rect2(Vec2(12.0f, 98.0f), Vec2(static_cast<float>(width) - 24.0f,
                                                                static_cast<float>(height) - 110.0f)),
                                 render::PackRGBA8(18u, 28u, 46u, 255u), 0.0f, 0.9f, bgOpts);
        if (step.IsErr()) {
            return step;
        }

        // 3. Build candidate SceneSpriteBindings from committed read-only state & filter using VisualInterpolated results.
        FixedArray<render::SceneSpriteBinding, kMaxActors> candidateBindings{};
        FixedArray<uint32_t, kMaxActors> candidateActorIndices{};
        uint32_t candidateCount = 0u;
        const uint32_t n = state.actorCount <= kMaxActors ? state.actorCount : kMaxActors;
        for (uint32_t i = 0u; i < n; ++i) {
            const ActorState2D& a = state.actors[i];
            if (!a.active) {
                continue;
            }
            const EntityHandle h = sw->Resolve(EntityUUID{a.uuidHigh, a.uuidLow});
            if (!h.IsValid()) {
                continue;
            }
            render::SceneSpriteBinding sb{};
            sb.entity = h;
            sb.stableOrder = 100u + i;
            sb.visual.size = Vec2(a.width, a.height);
            sb.visual.pivot = Vec2(0.5f, 0.5f);
            sb.visual.texture = renderer.SpriteAtlasTexture();
            sb.visual.sampler = renderer.NearestSampler();
            sb.visual.pipeline = renderer.QuadAlphaPipeline();
            sb.visual.colorRGBA = a.colorRgba;
            sb.visual.sortingLayer = 0;
            sb.visual.zIndex = static_cast<int16_t>(a.kind);
            sb.visual.visible = true;
            const uint32_t tile = a.atlasTile & 3u;
            const float u0 = (tile & 1u) ? 0.5f : 0.0f;
            const float v0 = (tile & 2u) ? 0.5f : 0.0f;
            sb.visual.uvRect = Rect2(Vec2(u0, v0), Vec2(0.5f, 0.5f));
            candidateBindings[candidateCount] = sb;
            candidateActorIndices[candidateCount] = i;
            ++candidateCount;
        }

        FixedArray<render::SceneSpriteBinding, kMaxActors> visibleBindings{};
        const uint32_t visibleCount = renderer.FilterVisibleBindings(
            Span<const render::SceneSpriteBinding>(candidateBindings.Data(), candidateCount),
            Span<const uint32_t>(candidateActorIndices.Data(), candidateCount),
            Span<render::SceneSpriteBinding>(visibleBindings.Data(), kMaxActors));

        render::FrozenScene2DSnapshot frozen;
        step = frozen.ExtractFromScene(*sw, Span<const render::SceneSpriteBinding>(visibleBindings.Data(), visibleCount),
                                       allocator);
        if (step.IsErr()) {
            return step;
        }

        Result<uint32_t> emitted = graphics.EmitFrozenSnapshot(frozen, nullptr);
        if (emitted.IsErr()) {
            return emitted.GetError();
        }
        visibilityReadyForFrame = false;

        // 4. C18-01: Extract VFX2D quads + trails onto WorldCanvas via VfxOutputResourceSet + viewport coarse culling.
        camera::CameraView2D vfxCamView{};
        bool hasVfxCamView = false;
        if (const camera::Camera2DSnapshot* camSnap = camera.TryPeekPublishedSnapshot(kPrimaryViewportId);
            camSnap != nullptr && camSnap->valid) {
            Result<camera::CameraView2D> cv =
                cameraViewCache.Resolve(camSnap->Token(), camera::CameraSample::InterpolatedVisual);
            if (cv.IsOk() && cv.Value().projection.valid) {
                vfxCamView = cv.Value();
                hasVfxCamView = true;
            }
        }

        VfxCanvasExtractionContext vfxCtx{};
        vfxCtx.graphics = &graphics;
        vfxCtx.composer = &composer;
        vfxCtx.worldCanvasId = kWorldCanvasId;
        vfxCtx.screenCanvasId = kScreenCanvasId;
        vfxCtx.fallbackTexture = renderer.ParticleTexture();
        vfxCtx.fallbackSampler = renderer.NearestSampler();
        vfxCtx.fallbackInstancedPipeline = renderer.QuadAlphaPipeline();
        vfxCtx.fallbackMeshPipeline = renderer.MeshAlphaPipeline();
        vfxCtx.outputSet = &vfxOutputSet;
        vfxCtx.deviceLost = deviceLost || vfxOutputSet.IsDeviceLost();
        vfxCtx.enableViewportCulling = true;
        if (hasVfxCamView) {
            vfxCtx.worldCameraView = &vfxCamView;
        } else {
            vfxCtx.hasExplicitViewportRect = true;
            vfxCtx.explicitViewportRect =
                Rect2(Vec2(0.0f, 0.0f), Vec2(static_cast<float>(width), static_cast<float>(height)));
        }

        vfx::RenderExtractionContext rex{};
        rex.viewportId = kPrimaryViewportId;
        rex.worldKey = activeWorldKey != 0u ? activeWorldKey : 1u;
        rex.renderFrameIndex = state.simTick;
        rex.userData = &vfxCtx;
        step = vfxSystem.Extract(rex);
        if (step.IsErr()) {
            return step;
        }

        lastVfxRenderStats.outputState = static_cast<VfxOutputState>(static_cast<uint8_t>(vfxOutputSet.State()));
        lastVfxRenderStats.activeDeviceGeneration = vfxOutputSet.ActiveDeviceGeneration();
        lastVfxRenderStats.isMultiEmitterEffect = hasLoadedVfxEffect && loadedVfxEffect.IsValid();
        lastVfxRenderStats.emitterCount =
            lastVfxRenderStats.isMultiEmitterEffect
                ? static_cast<uint32_t>(loadedVfxEffect.Compiled().Emitters().Size())
                : 1u;
        lastVfxRenderStats.bindingCount = static_cast<uint32_t>(vfxOutputSet.ActiveBindings().Size());
        lastVfxRenderStats.outputsEvaluated = vfxCtx.outputsEvaluated;
        lastVfxRenderStats.outputsCulled = vfxCtx.outputsCulled;
        lastVfxRenderStats.outputsConservativeDrawn = vfxCtx.outputsConservativeDrawn;
        lastVfxRenderStats.outputsSkippedDeviceLost = vfxCtx.outputsSkippedDeviceLost;
        lastVfxRenderStats.particlesTraversed = vfxCtx.particlesTraversed;
        lastVfxRenderStats.trailPointsTraversed = vfxCtx.trailPointsTraversed;
        lastVfxRenderStats.totalUploadBytes = vfxCtx.TotalUploadBytes();
        lastVfxRenderStats.totalEstimatedCoveragePx2 = vfxCtx.TotalEstimatedCoveragePx2();

        // 5. Direct UI submission into primary `graphics` on kScreenCanvasId (zero scratch copy).
        uint32_t extractedUiDraws = 0u;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        extractedHudView = ui::UiLocaleView{};
        extractedUiFrameBegun = false;
        extractedUiGraphicsCpuBefore = graphics.CpuCopyBytes();
        if (uiEnabled && uiSystem.IsInitialized()) {
            CollectRetiredHudLayouts();
            if (hudLocaleConsumer) {
                extractedHudView = hudLocaleConsumer->AcquireView();
            }
            const ui::UiContextHandle activeHudCtx =
                extractedHudView.context.IsValid() ? extractedHudView.context : uiCtx;
            const bool hasWindowStackDraws =
                uiWindowStackCtx.IsValid() && uiWindowStack.IsInitialized() && uiWindowStack.GetStackDepth() > 0u;

            if (activeHudCtx.IsValid() || hasWindowStackDraws) {
                step = composer.ActivateCanvas(graphics, kScreenCanvasId);
                if (step.IsOk()) {
                    graphics.SetDefaultPipelines(renderer.QuadPremulPipeline(), renderer.MeshPremulPipeline());
                    graphics.SetDefaultSampler(renderer.NearestSampler());
                    graphics.SetWhiteTexture(renderer.WhiteTexture());
                    uiSystem.BeginFrame();
                    extractedUiFrameBegun = true;
                    const size_t itemsBeforeUi = graphics.Items().Size();
                    if (activeHudCtx.IsValid()) {
                        step = uiSystem.RenderContext(activeHudCtx, &graphics);
                    }
                    if (step.IsOk() && hasWindowStackDraws) {
                        step = uiSystem.RenderContext(uiWindowStackCtx, &graphics);
                    }
                    if (step.IsOk()) {
                        extractedUiDraws = static_cast<uint32_t>(graphics.Items().Size() - itemsBeforeUi);
                        rhi::SubmissionToken uploadTok{};
                        Result<uint32_t> flushed = uiSystem.FlushAtlasUploads(&uploadTok);
                        if (flushed.IsErr()) {
                            step = flushed.GetError();
                        }
                    }
                    renderer.ConfigureGraphics(graphics);
                }
            }
        }
        extractedUiGraphicsCpuAfter = graphics.CpuCopyBytes();
#endif
        if (step.IsErr()) {
            DiscardExtractedCandidateFrame();
            return step;
        }

        const uint64_t tExtractEndNs = SampleMonotonicNs();
        const AssetTextureStateInfo texState = renderer.AssetTextureState();

        // Publish immutable read-only extracted render frame metadata for StageRender.
        ExtractedFrameSnapshotInfo info{};
        info.valid = true;
        info.extractSeq = ++nextExtractSeq;
        info.worldKey = activeWorldKey;
        info.simTick = state.simTick;
        info.surfaceVersion = screenAdapter.MetricsRevision();
        info.viewportWidth = width;
        info.viewportHeight = height;
        info.safeAreaRect = screenAdapter.Layout().uiSafeLogicalRect;
        info.assetPublishedVersion = texState.publishedVersion;
        info.assetLeaseSequence = texState.leaseSequence;
        info.deviceGeneration = renderer.DeviceGeneration();
        info.extractedSpriteCount = visibleCount;
        info.extractedUiDrawCount = extractedUiDraws;
        info.extractedVfxActive = vfxHandle.IsValid() && vfxSystem.IsAlive(vfxHandle);
        info.vfxOutputsEvaluated = vfxCtx.outputsEvaluated;
        info.vfxOutputsCulled = vfxCtx.outputsCulled;
        info.vfxOutputsConservativeDrawn = vfxCtx.outputsConservativeDrawn;
        info.vfxOutputsSkippedDeviceLost = vfxCtx.outputsSkippedDeviceLost;
        info.vfxParticlesTraversed = vfxCtx.particlesTraversed;
        info.vfxTrailPointsTraversed = vfxCtx.trailPointsTraversed;
        info.vfxUploadBytes = vfxCtx.TotalUploadBytes();
        info.vfxEstimatedCoveragePx2 = vfxCtx.TotalEstimatedCoveragePx2();
        info.fixedVisibility = fixedVisibilityStats;
        info.visualVisibility = visualVisibilityStats;
        info.stageCosts.extractDurationNs = tExtractEndNs >= tExtractStartNs ? (tExtractEndNs - tExtractStartNs) : 0u;
        info.stageCosts.timingAvailable = true;

        lastExtractedSnapshot = info;
        lastRenderStageCostStats = info.stageCosts;
        extractedTargetOverride = targetOverride;
        extractedFrameReady = true;
        return Result<void>::Success();
    }

    // C22-04 StageRender: Consumes ONLY the read-only extracted render frame snapshot via unified C09/C10 Renderer2D.
    // On failure, discards candidate frame (never advances presentFrameId or replays simulation).
    Result<void> StageRenderImpl() noexcept {
        if (!extractedFrameReady) {
            return Result<void>::Success();
        }
        if (deviceLost || device == nullptr || device->IsLost() || renderer.IsDeviceLost()) {
            DiscardExtractedCandidateFrame();
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::DeviceLost, "device lost; call RebindDevice before rendering", 60u));
        }
        // Re-validate snapshot identity (worldKey, deviceGeneration, surfaceVersion) before encoding/submitting.
        if (!lastExtractedSnapshot.valid || lastExtractedSnapshot.worldKey != activeWorldKey ||
            lastExtractedSnapshot.deviceGeneration != renderer.DeviceGeneration() ||
            lastExtractedSnapshot.surfaceVersion != screenAdapter.MetricsRevision()) {
            DiscardExtractedCandidateFrame();
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::StaleLease, "extracted render frame snapshot became stale before render", 70u));
        }

        const rhi::ColorF clearColor{0.05f, 0.08f, 0.14f, 1.0f};
        Result<void> step = renderer.RenderFrame(graphics, batcher, clearColor, &lastRenderStats, extractedTargetOverride);
        const RenderGraphTelemetry tel = renderer.LastRenderGraphTelemetry();
        lastExtractedSnapshot.stageCosts.renderGraphCompileNs = tel.renderGraphCompileNs;
        lastExtractedSnapshot.stageCosts.encodeDurationNs = tel.encodeDurationNs;
        lastExtractedSnapshot.stageCosts.presentDurationNs = tel.presentDurationNs;
        lastRenderStageCostStats = lastExtractedSnapshot.stageCosts;

        if (step.IsOk()) {
            ++presentFrameId;
        }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (extractedUiFrameBegun && uiEnabled && uiSystem.IsInitialized()) {
            const Span<const render::DrawBatch2D> batches = batcher.Batches();
            const rhi::SubmissionToken lastSubmittedTok =
                tel.lastValidPrefixToken.IsValid() ? tel.lastValidPrefixToken : lastRenderStats.submissionToken;
            const uint32_t chunksSubmitted = tel.lastSucceededSegments;

            uint32_t uiChunksNotified = 0u;
            rhi::SubmissionToken lastSuccessfulUiTok{};
            if (chunksSubmitted > 0u && lastSubmittedTok.IsValid()) {
                rhi::TextureHandle sampledTex[32]{};
                uint32_t sampledCount = 0u;
                bool frameHasUi = false;
                for (size_t bi = 0u; bi < batches.Size(); ++bi) {
                    const render::DrawBatch2D& b = batches[bi];
                    if (b.key.canvasId != kScreenCanvasId) {
                        continue;
                    }
                    frameHasUi = true;
                    for (uint32_t s = 0u; s < b.textureSlotCount && s < render::kMaxTextureSlotsPerBatch; ++s) {
                        const rhi::TextureHandle tex = b.textureSlots[s];
                        if (!tex.IsValid()) {
                            continue;
                        }
                        bool dup = false;
                        for (uint32_t k = 0u; k < sampledCount; ++k) {
                            if (sampledTex[k] == tex) {
                                dup = true;
                                break;
                            }
                        }
                        if (!dup && sampledCount < 32u) {
                            sampledTex[sampledCount++] = tex;
                        }
                    }
                }
                const bool isLastChunkOfOkFrame = step.IsOk();
                if (frameHasUi || isLastChunkOfOkFrame) {
                    uiSystem.NotifyBatchSubmitted(
                        lastSubmittedTok, isLastChunkOfOkFrame,
                        Span<const rhi::TextureHandle>(sampledTex, sampledCount));
                    ++totalUiBatchNotifications;
                    uiChunksNotified = chunksSubmitted;
                    lastSuccessfulUiTok = lastSubmittedTok;
                }
                if (step.IsErr()) {
                    // Partial segment submission failure: preserve committed prefix token, then finalize unsubmitted pins.
                    uiSystem.NotifyBatchSubmitted({}, true);
                    ++totalUiBatchNotifications;
                }
            } else if (step.IsOk() && lastSubmittedTok.IsValid()) {
                uiSystem.NotifyBatchSubmitted(lastSubmittedTok, true);
                ++totalUiBatchNotifications;
                uiChunksNotified = 1u;
                lastSuccessfulUiTok = lastSubmittedTok;
            } else {
                uiSystem.NotifyBatchSubmitted({}, true);
                ++totalUiBatchNotifications;
            }

            if (extractedHudView.document.IsValid() && hudLocaleConsumer) {
                (void)hudLocaleConsumer->ReleaseView(extractedHudView.document, lastSuccessfulUiTok);
                CollectRetiredHudLayouts();
            }

            const ui::UiRenderStats urs = uiSystem.GetRenderStats();
            lastUiRenderCostStats.uiScratchCopyBytes = 0u;
            lastUiRenderCostStats.uiScratchCopyDraws = 0u;
            lastUiRenderCostStats.graphics2DDirectCpuBytes =
                extractedUiGraphicsCpuAfter >= extractedUiGraphicsCpuBefore
                    ? (extractedUiGraphicsCpuAfter - extractedUiGraphicsCpuBefore)
                    : 0u;
            lastUiRenderCostStats.uiCpuTransformBytes = urs.cpuTransformBytes;
            lastUiRenderCostStats.uiTextureUploadBytes = urs.textureUploadBytes;
            lastUiRenderCostStats.uiGeometryUploadBytes = urs.geometryUploadBytes;
            lastUiRenderCostStats.uiGeometryCacheHits = urs.geometryCacheHits;
            lastUiRenderCostStats.uiGeometryRequests = urs.geometryRequests;
            lastUiRenderCostStats.uiBatchNotifications = totalUiBatchNotifications;
            lastUiRenderCostStats.uiPageSamples = urs.pageSamples;
            lastUiRenderCostStats.uiSubmittedChunksLastFrame = uiChunksNotified;
        } else if (extractedHudView.document.IsValid() && hudLocaleConsumer) {
            (void)hudLocaleConsumer->ReleaseView(extractedHudView.document);
            CollectRetiredHudLayouts();
        }
        extractedHudView = ui::UiLocaleView{};
#endif
        extractedUiFrameBegun = false;
        extractedFrameReady = false;
        extractedTargetOverride = rhi::TextureViewHandle{};
        return step;
    }

    Result<void> ExtractAndRender(rhi::TextureViewHandle targetOverride) noexcept {
        Result<void> step = StageExtractImpl(targetOverride);
        if (step.IsErr()) {
            return step;
        }
        return StageRenderImpl();
    }

    void StageExtract(float) noexcept {
        if (hasStepError) {
            return;
        }
        Result<void> r = StageExtractImpl(overrideColorView);
        if (r.IsErr()) {
            hasRenderError = true;
            lastStepError = r.GetError();
            CopyUtf8(lastFatalError, sizeof(lastFatalError), lastStepError.message);
            LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Extract"), StringView("rt.extract_error"),
                     StringView(lastFatalError), lastStepError.code);
            if (kernel) {
                kernel->AbortFrame(lastStepError);
            }
        }
    }
    void StageRender(float) noexcept {
        if (hasStepError || hasRenderError || !extractedFrameReady) {
            DiscardExtractedCandidateFrame();
            return;
        }
        Result<void> r = StageRenderImpl();
        if (r.IsErr()) {
            const Error error = r.GetError();
            if (!detail::IsFrameSlotBackpressure(error)) {
                hasRenderError = true;
                lastStepError = error;
                CopyUtf8(lastFatalError, sizeof(lastFatalError), error.message);
                LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Render"), StringView("rt.render_error"),
                         StringView(lastFatalError), error.code);
            }
            // Render runs after fixed-step commit. Report a rejected present to
            // the caller without replaying ticks or latching a fatal slot error.
            if (kernel) {
                kernel->AbortFrame(error);
            }
        }
    }
    void StageLast(float) noexcept {}
};

namespace {

class Runtime2DPlugin final : public IPlugin {
public:
    explicit Runtime2DPlugin(Runtime2DAppImpl* owner) noexcept : m_owner(owner) {}
    StringView Name() const override { return StringView("Nova.Runtime2D"); }

    Result<void> Build(PluginContext& ctx) override {
        Result<void> r = ctx.RegisterStageSystem(
            Stage::First, StringView("Runtime2D.First"),
            {[](void* p, float dt) { static_cast<Runtime2DAppImpl*>(p)->StageFirst(dt); }, m_owner});
        if (r.IsOk()) {
            r = ctx.RegisterFixedSystem(
                FixedPhase::Decision, StringView("Runtime2D.Decision"),
                {[](void* p, float dt) { static_cast<Runtime2DAppImpl*>(p)->FixedDecision(dt); }, m_owner});
        }
        if (r.IsOk()) {
            r = ctx.RegisterFixedSystem(
                FixedPhase::StructuralCommit, StringView("Runtime2D.Commit"),
                {[](void* p, float dt) { static_cast<Runtime2DAppImpl*>(p)->FixedStructuralCommit(dt); }, m_owner});
        }
        if (r.IsOk()) {
            r = ctx.RegisterFixedSystem(
                FixedPhase::Hierarchy, StringView("Runtime2D.Hierarchy"),
                {[](void* p, float dt) { static_cast<Runtime2DAppImpl*>(p)->FixedHierarchy(dt); }, m_owner});
        }
        if (r.IsOk()) {
            r = ctx.RegisterFixedSystem(
                FixedPhase::GatherInputs, StringView("Runtime2D.GatherInputs"),
                {[](void* p, float dt) { static_cast<Runtime2DAppImpl*>(p)->FixedGatherInputs(dt); }, m_owner});
        }
        if (r.IsOk()) {
            r = ctx.RegisterFixedSystem(
                FixedPhase::Simulate, StringView("Runtime2D.Simulate"),
                {[](void* p, float dt) { static_cast<Runtime2DAppImpl*>(p)->FixedSimulate(dt); }, m_owner});
        }
        if (r.IsOk()) {
            r = ctx.RegisterStageSystem(
                Stage::PostUpdate, StringView("Runtime2D.PostUpdate"),
                {[](void* p, float dt) { static_cast<Runtime2DAppImpl*>(p)->StagePostUpdate(dt); }, m_owner});
        }
        if (r.IsOk()) {
            r = ctx.RegisterStageSystem(
                Stage::Update, StringView("Runtime2D.Update"),
                {[](void* p, float dt) { static_cast<Runtime2DAppImpl*>(p)->StageUpdate(dt); }, m_owner});
        }
        if (r.IsOk()) {
            r = ctx.RegisterStageSystem(
                Stage::Extract, StringView("Runtime2D.Extract"),
                {[](void* p, float dt) { static_cast<Runtime2DAppImpl*>(p)->StageExtract(dt); }, m_owner});
        }
        if (r.IsOk()) {
            r = ctx.RegisterStageSystem(
                Stage::Render, StringView("Runtime2D.Render"),
                {[](void* p, float dt) { static_cast<Runtime2DAppImpl*>(p)->StageRender(dt); }, m_owner});
        }
        if (r.IsOk()) {
            r = ctx.RegisterStageSystem(
                Stage::Last, StringView("Runtime2D.Last"),
                {[](void* p, float dt) { static_cast<Runtime2DAppImpl*>(p)->StageLast(dt); }, m_owner});
        }
        if (r.IsOk()) {
            r = ctx.RegisterFixedStepCommit(
                {[](void* p, uint64_t committedTick) {
                    static_cast<Runtime2DAppImpl*>(p)->OnFixedStepCommit(committedTick);
                },
                 m_owner},
                {[](void* p, uint64_t committedTick, Stage failedStage, Error firstError) {
                    static_cast<Runtime2DAppImpl*>(p)->OnFixedStepRollback(committedTick, failedStage, firstError);
                },
                 m_owner});
        }
        return r;
    }

private:
    Runtime2DAppImpl* m_owner = nullptr;
};

// Optional successor EngineApp plugin registered strictly AFTER Nova.Runtime2D in Stage::PostUpdate.
// Exercises C04-01 cross-plugin PostUpdate failure -> Runtime2D::OnFixedStepRollback.
class Runtime2DPostUpdateObserverPlugin final : public IPlugin {
public:
    explicit Runtime2DPostUpdateObserverPlugin(Runtime2DAppImpl* owner) noexcept : m_owner(owner) {}
    StringView Name() const override { return StringView("Nova.Runtime2D.PostUpdateObserver"); }
    Span<const StringView> Dependencies() const override {
        static const StringView kDeps[1] = {StringView("Nova.Runtime2D")};
        return Span<const StringView>(kDeps, 1u);
    }

    Result<void> Build(PluginContext& ctx) override {
        return ctx.RegisterStageSystem(
            Stage::PostUpdate, StringView("Runtime2D.PostUpdateObserver"),
            {[](void* p, float) {
                auto* app = static_cast<Runtime2DAppImpl*>(p);
                if (app == nullptr || app->hasStepError || app->postUpdatePluginHook == nullptr) {
                    return;
                }
                const uint64_t attemptTick = app->candidateState.simTick;
                Result<void> hr = app->postUpdatePluginHook(app->postUpdatePluginContext, attemptTick);
                if (hr.IsErr()) {
                    app->AbortStepInStage(hr.GetError(), StringView("Runtime2D.PostUpdateObserver"),
                                          StringView("rt.post_update_observer_error"));
                }
            },
             m_owner},
            1000);
    }

private:
    Runtime2DAppImpl* m_owner = nullptr;
};

} // namespace

ResolvedDriverBinding InspectDriverSelection(const ProjectConfig& config) noexcept {
    ResolvedDriverBinding out{};
    out.runtimeMode = config.runtimeMode;
    out.declaredMode = config.simulationMode;
    out.effectiveMode = SimulationMode::Unspecified;
    out.policy = config.driverPolicy;
    out.driverKind = ResolvedDriverKind::None;
    out.simulationOwnership = SimulationOwnership::None;
    out.hasScriptHost = (config.scriptHost != nullptr);
    out.hasCustomSimulation = (config.simulation != nullptr);
    out.usesLegacySandboxPolicy = false;
    out.explicitModeDeclared = config.simulationModeExplicit;

    if (config.runtimeMode != RuntimeMode::Runtime2D) {
        out.status = DriverSelectionStatus::UnsupportedRuntimeMode;
        return out;
    }
    if (config.driverPolicy != DriverSelectionPolicy::LegacyCompatible &&
        config.driverPolicy != DriverSelectionPolicy::ExplicitRequired) {
        out.status = DriverSelectionStatus::ConflictingDriverDeclaration;
        return out;
    }
    if (config.simulationMode != SimulationMode::DefaultSandbox &&
        config.simulationMode != SimulationMode::ScriptDriven &&
        config.simulationMode != SimulationMode::CustomSimulation &&
        config.simulationMode != SimulationMode::Unspecified) {
        out.status = DriverSelectionStatus::UndeclaredSimulationMode;
        return out;
    }
    if (config.simulationMode == SimulationMode::Unspecified) {
        out.status = DriverSelectionStatus::UndeclaredSimulationMode;
        return out;
    }

    if (config.simulation != nullptr) {
        if (config.simulationMode == SimulationMode::ScriptDriven) {
            out.status = DriverSelectionStatus::ConflictingDriverDeclaration;
            return out;
        }
        if (config.simulationMode == SimulationMode::DefaultSandbox && config.simulationModeExplicit) {
            out.status = DriverSelectionStatus::ConflictingDriverDeclaration;
            return out;
        }
        if (config.driverPolicy == DriverSelectionPolicy::ExplicitRequired &&
            config.simulationMode != SimulationMode::CustomSimulation) {
            out.status = DriverSelectionStatus::UndeclaredSimulationMode;
            return out;
        }
        out.status = DriverSelectionStatus::Ok;
        out.effectiveMode = SimulationMode::CustomSimulation;
        out.driverKind = ResolvedDriverKind::CustomSimulation;
        out.simulationOwnership = SimulationOwnership::CallerOwnedSimulation;
        out.usesLegacySandboxPolicy = false;
        out.explicitModeDeclared = (config.simulationMode == SimulationMode::CustomSimulation);
        return out;
    }

    if (config.simulationMode == SimulationMode::CustomSimulation) {
        out.status = DriverSelectionStatus::MissingCustomSimulation;
        return out;
    }

    if (config.simulationMode == SimulationMode::ScriptDriven) {
        if (config.driverPolicy == DriverSelectionPolicy::ExplicitRequired) {
            const bool hasReadyScript =
                config.scriptHost != nullptr &&
                (!config.dasScriptSource.IsEmpty() || config.scriptHost->CurrentVersion() > 0u);
            if (!hasReadyScript) {
                out.status = DriverSelectionStatus::MissingScriptHost;
                return out;
            }
        }
        out.status = DriverSelectionStatus::Ok;
        out.effectiveMode = SimulationMode::ScriptDriven;
        out.driverKind = ResolvedDriverKind::ScriptDriven;
        out.simulationOwnership = SimulationOwnership::RuntimeInternalScriptAdapter;
        out.usesLegacySandboxPolicy = false;
        out.explicitModeDeclared = true;
        return out;
    }

    // config.simulation == nullptr && config.simulationMode == SimulationMode::DefaultSandbox
    if (config.driverPolicy == DriverSelectionPolicy::ExplicitRequired) {
        out.status = DriverSelectionStatus::LegacySandboxForbidden;
        return out;
    }

    out.status = DriverSelectionStatus::Ok;
    out.effectiveMode = SimulationMode::DefaultSandbox;
    out.driverKind = ResolvedDriverKind::LegacyDefaultSandbox;
    out.simulationOwnership = SimulationOwnership::RuntimeInternalLegacySandbox;
    out.usesLegacySandboxPolicy = true;
    out.explicitModeDeclared = config.simulationModeExplicit;
    return out;
}

Result<ResolvedDriverBinding> ResolveDriverSelection(const ProjectConfig& config) noexcept {
    const ResolvedDriverBinding binding = InspectDriverSelection(config);
    switch (binding.status) {
        case DriverSelectionStatus::Ok:
            return Result<ResolvedDriverBinding>::Success(binding);
        case DriverSelectionStatus::UnsupportedRuntimeMode: {
            const char* msg = "stage=driver_selection: unsupported runtimeMode; expected RuntimeMode::Runtime2D";
            if (config.runtimeMode == RuntimeMode::RetiredStatic) {
                msg = "stage=driver_selection: retired runtimeMode 'static' is forbidden; use RuntimeMode::Runtime2D";
            } else if (config.runtimeMode == RuntimeMode::RetiredFull2D) {
                msg = "stage=driver_selection: retired runtimeMode 'full-2d' is forbidden; use RuntimeMode::Runtime2D";
            }
            return Result<ResolvedDriverBinding>::Failure(
                MakeRuntimeError(ErrorCode::IncompatibleContent, msg, 70u));
        }
        case DriverSelectionStatus::UndeclaredSimulationMode:
            return Result<ResolvedDriverBinding>::Failure(MakeRuntimeError(
                ErrorCode::InvalidArgument,
                "stage=driver_selection: undeclared simulationMode; explicit ScriptDriven or CustomSimulation required",
                71u));
        case DriverSelectionStatus::LegacySandboxForbidden:
            return Result<ResolvedDriverBinding>::Failure(MakeRuntimeError(
                ErrorCode::IncompatibleContent,
                "stage=driver_selection: DefaultSandbox is forbidden under ExplicitRequired; migrate to ScriptDriven "
                "or CustomSimulation",
                72u));
        case DriverSelectionStatus::ConflictingDriverDeclaration:
            return Result<ResolvedDriverBinding>::Failure(MakeRuntimeError(
                ErrorCode::InvalidArgument,
                "stage=driver_selection: conflicting driver declaration between ProjectConfig::simulation and "
                "simulationMode",
                73u));
        case DriverSelectionStatus::MissingScriptHost:
            return Result<ResolvedDriverBinding>::Failure(MakeRuntimeError(
                ErrorCode::MissingDependency,
                "stage=driver_selection: SimulationMode::ScriptDriven requires an active scriptHost with loaded script",
                74u));
        case DriverSelectionStatus::MissingCustomSimulation:
            return Result<ResolvedDriverBinding>::Failure(MakeRuntimeError(
                ErrorCode::MissingDependency,
                "stage=driver_selection: SimulationMode::CustomSimulation requires non-null ProjectConfig::simulation",
                75u));
    }
    return Result<ResolvedDriverBinding>::Failure(
        MakeRuntimeError(ErrorCode::InternalError, "stage=driver_selection: invalid driver selection status", 76u));
}

Runtime2DApp::~Runtime2DApp() {
    Shutdown();
}

Result<void> Runtime2DApp::Initialize(const ProjectConfig& config) noexcept {
    Shutdown();
    if (m_impl != nullptr || m_retainedImplStorage != nullptr) {
        return Result<void>::Failure(MakeRuntimeError(
            ErrorCode::InvalidState,
            "stage=init: previous Runtime2DApp instance retains unreleased memory; call DrainRetainedMemory/Shutdown "
            "first",
            1u));
    }
    if (!config.allocator.IsValid() || config.device == nullptr || config.width == 0u || config.height == 0u) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "stage=init: invalid ProjectConfig", 1u));
    }
    if (!IsSafeGameId(config.gameId)) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "stage=init: invalid gameId identifier", 2u));
    }

    // C23-01: Strict diagnostic session identity validation (never truncate buildId, never fall back to gameId).
    const bool hasExplicitIdentity =
        config.requireExplicitSessionIdentity || !config.buildId.IsEmpty() || config.sessionId != 0u;
    if (hasExplicitIdentity) {
        const ErrorCode idErr = diag::ValidateSessionIdentity(
            diag::SessionIdentity{config.gameId, config.buildId, config.sessionId});
        if (idErr != ErrorCode::Ok) {
            return Result<void>::Failure(MakeRuntimeError(
                idErr, "stage=session_identity: invalid buildId (1..63B no NUL/CRLF) or zero sessionId", 2u));
        }
    }

    Result<ResolvedDriverBinding> resolvedDriver = ResolveDriverSelection(config);
    if (resolvedDriver.IsErr()) {
        return resolvedDriver.GetError();
    }

    void* mem = config.allocator.AllocateRaw(sizeof(Runtime2DAppImpl), alignof(Runtime2DAppImpl));
    if (mem == nullptr) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "stage=init: Runtime2DAppImpl alloc failed", 3u));
    }
    m_allocator = config.allocator;
    m_impl = new (mem) Runtime2DAppImpl(config.allocator, config.monotonicClockContext, config.monotonicClockNs);
    if (!m_impl->domainsReady || !m_impl->implBodyAccounted) {
        const Error err =
            !m_impl->domainsReady
                ? MakeRuntimeError(ErrorCode::OutOfCapacity, "stage=init: memory domain creation failed", 4u)
                : MakeRuntimeError(ErrorCode::Overflow, "stage=init: Runtime2DAppImpl ledger accounting failed", 4u);
        Shutdown();
        return Result<void>::Failure(err);
    }

    m_impl->explicitSessionIdentity = hasExplicitIdentity;
    if (hasExplicitIdentity) {
        m_impl->runtimeSessionId = config.sessionId;
        memcpy(m_impl->buildIdStorage, config.buildId.Data(), config.buildId.Size());
        m_impl->buildIdStorage[config.buildId.Size()] = '\0';
    } else {
        m_impl->runtimeSessionId = gNextRuntimeSessionId.fetch_add(1u, std::memory_order_relaxed);
        CopyUtf8(m_impl->buildIdStorage, sizeof(m_impl->buildIdStorage), StringView(kDefaultInternalBuildId));
    }
    m_impl->presentFrameId = 0u;
    m_impl->device = config.device;
    m_impl->scriptHost = config.scriptHost;
    m_impl->driverBinding = resolvedDriver.Value();
    m_impl->simulationMode = m_impl->driverBinding.effectiveMode;
    m_impl->postUpdatePluginContext = config.postUpdatePluginContext;
    m_impl->postUpdatePluginHook = config.postUpdatePluginHook;
    m_impl->visibilityJobHookContext = config.visibilityJobHookContext;
    m_impl->visibilityJobHook = config.visibilityJobHook;
    switch (m_impl->driverBinding.driverKind) {
        case ResolvedDriverKind::CustomSimulation:
            m_impl->activeSim = config.simulation;
            break;
        case ResolvedDriverKind::ScriptDriven:
            m_impl->activeSim = &m_impl->scriptDrivenSim;
            break;
        case ResolvedDriverKind::LegacyDefaultSandbox:
            m_impl->activeSim = &m_impl->defaultSim;
            break;
        case ResolvedDriverKind::None:
            m_impl->activeSim = nullptr;
            break;
    }
    m_impl->width = config.width;
    m_impl->height = config.height;
    m_impl->dpr = config.dpr > 0.0f ? config.dpr : 1.0f;
    m_impl->maxDpr = config.maxDpr > 0.0f ? config.maxDpr : 2.0f;
    m_impl->scaleMode = config.scaleMode;
    m_impl->safeAreaPolicy = config.safeAreaPolicy;
    m_impl->safeAreaInsets = config.safeAreaInsets;
    m_impl->fixedDt = config.fixedDeltaSeconds > 0.0 ? config.fixedDeltaSeconds : kDefaultFixedDt;
    m_impl->headless = config.headless;
    m_impl->initialRngSeed = config.initialRngSeed;
    m_impl->state.levelId = config.initialLevelId == 0u ? 1u : config.initialLevelId;

    // 1. Diagnostics session (single TryBeginSession per launch) & PAL hostServices & core domain services.
    m_impl->logger.Reset();
    m_impl->failureCapture.Reset();
    const ErrorCode markerErr = diag::CrashMarkerStateMachine::TryBeginSession(
        m_impl->crashMarker, m_impl->runtimeSessionId, StringView(m_impl->buildIdStorage));
    Result<void> step = markerErr == ErrorCode::Ok
                            ? Result<void>::Success()
                            : Result<void>::Failure(MakeRuntimeError(
                                  markerErr, "stage=session_identity: CrashMarkerStateMachine::TryBeginSession failed",
                                  2u));
    if (step.IsOk()) {
        m_impl->hostServices = MakeUnique<RuntimeHostServices>(m_impl->allocator, m_impl->jobsAllocator, m_impl->allocator);
        if (!m_impl->hostServices) {
            step = Result<void>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "stage=pal: RuntimeHostServices alloc failed", 15u));
        } else {
            m_impl->hostServices->onReleaseKeysCtx = m_impl;
            m_impl->hostServices->onReleaseKeys = &Runtime2DAppImpl::OnHostReleaseKeysStatic;
        }
    }
    if (step.IsOk()) {
        m_impl->loc = MakeUnique<i18n::LocalizationServer>(m_impl->allocator, m_impl->allocator);
        if (!m_impl->loc) {
            step = Result<void>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "stage=localization: LocalizationServer alloc failed", 5u));
        }
    }
    if (step.IsOk()) {
        m_impl->worldManager =
            MakeUnique<WorldManager>(m_impl->allocator, m_impl->allocator, m_impl->runtimeSessionId, 1u);
        if (!m_impl->worldManager) {
            step = Result<void>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "stage=scene: WorldManager alloc failed", 6u));
        }
    }
    if (step.IsOk()) {
        m_impl->syncPlanner = MakeUnique<scene::SyncPlanner>(m_impl->allocator, m_impl->allocator);
        if (!m_impl->syncPlanner) {
            step = Result<void>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "stage=scene: SyncPlanner alloc failed", 7u));
        } else {
            step = m_impl->syncPlanner->Reserve(Runtime2DAppImpl::kSceneCapacity);
        }
    }
    if (step.IsOk()) {
        Result<WorldKey> initKey = m_impl->worldManager->Create(Runtime2DAppImpl::kSceneCapacity);
        if (initKey.IsErr()) {
            step = initKey.GetError();
        } else {
            m_impl->activeWorldKey = initKey.Value();
            if (m_impl->hostServices) {
                m_impl->hostServices->asyncQueue.SetOwner(m_impl->runtimeSessionId, m_impl->activeWorldKey,
                                                          m_impl->worldDataVersion, false);
            }
        }
    }
    if (step.IsOk()) {
        m_impl->visibilityBatch = MakeUnique<jobs::Batch>(m_impl->jobsAllocator, m_impl->jobsAllocator);
        m_impl->workerPassBatch = MakeUnique<jobs::Batch>(m_impl->jobsAllocator, m_impl->jobsAllocator);
        if (!m_impl->visibilityBatch || !m_impl->workerPassBatch) {
            step = Result<void>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "stage=jobs: Job Batch alloc failed", 8u));
        }
    }

    // 2. Renderer2D + optional external PNG sprite texture + Graphics2D + Batcher2D + CanvasComposer
    //    (C15 §6.4: uiScratchGraphics eliminated; UI draws directly into primary graphics on kScreenCanvasId).
    if (step.IsOk()) {
        Renderer2DConfig rcfg{};
        rcfg.allocator = m_impl->renderAllocator;
        rcfg.device = config.device;
        rcfg.readbackProvider = config.readbackProvider;
        rcfg.width = config.width;
        rcfg.height = config.height;
        rcfg.colorFormat = config.colorFormat;
        rcfg.createOffscreenTarget = config.createOffscreenTarget;
        rcfg.buildId = StringView(m_impl->buildIdStorage);
        rcfg.sessionId = m_impl->runtimeSessionId != 0u ? m_impl->runtimeSessionId : 1u;
        rcfg.clockContext = m_impl;
        rcfg.clockNowNs = &Runtime2DAppImpl::SampleClockStatic;
        step = m_impl->renderer.Initialize(rcfg);
    }
    if (step.IsOk() && !config.externalSpritePngPath.IsEmpty()) {
        char pathBuf[512]{};
        CopyUtf8(pathBuf, sizeof(pathBuf), config.externalSpritePngPath);
        step = m_impl->renderer.LoadExternalSpriteTexture(pathBuf);
    } else if (step.IsOk() && !config.externalSpritePngBytes.IsEmpty()) {
        step = m_impl->renderer.LoadExternalSpriteTextureFromPngBytes(config.externalSpritePngBytes);
    }
    if (step.IsOk()) {
        step = m_impl->composer.RegisterWorldCanvas(kWorldCanvasId, kPrimaryViewportId,
                                                    render::kWorldCanvasDefaultOrder);
    }
    if (step.IsOk()) {
        step = m_impl->composer.RegisterScreenCanvas(kScreenCanvasId, kPrimaryViewportId,
                                                     render::kScreenCanvasDefaultOrder);
    }
    if (step.IsOk()) {
        step = m_impl->graphics.Initialize(m_impl->renderAllocator, 512u, 2048u, 4096u);
    }
    if (step.IsOk()) {
        step = m_impl->batcher.Initialize(m_impl->renderAllocator, 512u, 2048u, 4096u);
    }
    if (step.IsOk()) {
        m_impl->renderer.ConfigureGraphics(m_impl->graphics);
    }

    // 3. InputSystem2D (explicit mapping policy + C14 RouteHooks) + C11 ScreenAdapter & Camera2DSystem
    if (step.IsOk()) {
        InputSystemConfig icfg{};
        icfg.allocator = m_impl->allocator;
        icfg.scope = input::InputScope{1u, 1u, 0u};
        icfg.mappingPolicy = ToInputMappingPolicy(config.inputMappingPolicy);
        icfg.customActions = config.customActions;
        icfg.customBindings = config.customBindings;
        icfg.routeHooks.context = m_impl;
        icfg.routeHooks.hitTest = &Runtime2DAppImpl::RouteHitTestCallback;
        icfg.routeHooks.pointer = &Runtime2DAppImpl::RoutePointerCallback;
        step = m_impl->input.Initialize(icfg);
    }
    if (step.IsOk()) {
        step = m_impl->ConfigureScreenAdapter();
    }
    if (step.IsOk()) {
        camera::Camera2DState camState{};
        camState.position = Vec2(static_cast<float>(config.width) * 0.5f, static_cast<float>(config.height) * 0.5f);
        camState.zoom = 1.0f;
        camState.clampToBounds = false;
        step = m_impl->camera.SetCameraState(kPrimaryViewportId, camState);
    }
    if (step.IsOk() && m_impl->driverBinding.usesLegacySandboxPolicy) {
        camera::Follow2DConfig fcfg{};
        fcfg.dampingTauSeconds = 0.2f;
        camera::Shake2DConfig scfg{};
        step = m_impl->camera.ConfigureController(kPrimaryViewportId, fcfg, scfg);
    }

    // 5. LocalizationServer (zh-Hant -> zh-Hans -> en-US fallback chain; locale activated after UI consumers attach)
    if (step.IsOk()) {
        step = m_impl->loc->AddLocaleNode(StringView("en-US"));
    }
    if (step.IsOk()) {
        step = m_impl->loc->AddLocaleNode(StringView("zh-Hans"));
    }
    if (step.IsOk()) {
        step = m_impl->loc->AddLocaleNode(StringView("zh-Hant"));
    }
    if (step.IsOk()) {
        step = m_impl->loc->AddFallbackEdge(StringView("zh-Hant"), StringView("zh-Hans"));
    }
    if (step.IsOk()) {
        step = m_impl->loc->AddFallbackEdge(StringView("zh-Hans"), StringView("en-US"));
    }
    if (step.IsOk()) {
        step = m_impl->loc->BuildFallbackGraph();
    }
    if (step.IsOk()) {
        const StringView enCsv = config.enUsCsvOverride.IsEmpty() ? StringView(kDefaultEnUsCsv) : config.enUsCsvOverride;
        step = m_impl->loc->LoadStringTable(StringView("en-US"), enCsv, i18n::StringTableFormat::Csv);
    }
    if (step.IsOk()) {
        const StringView zhCsv =
            config.zhHansCsvOverride.IsEmpty() ? StringView(kDefaultZhHansCsv) : config.zhHansCsvOverride;
        step = m_impl->loc->LoadStringTable(StringView("zh-Hans"), zhCsv, i18n::StringTableFormat::Csv);
    }
    if (step.IsOk()) {
        const StringView zhHantCsv =
            config.zhHantCsvOverride.IsEmpty() ? StringView(kDefaultZhHantCsv) : config.zhHantCsvOverride;
        step = m_impl->loc->LoadStringTable(StringView("zh-Hant"), zhHantCsv, i18n::StringTableFormat::Csv);
    }

    // 6. VFX2D System
    if (step.IsOk()) {
        step = m_impl->vfxQuadOut.Initialize(m_impl->allocator, 128u);
    }
    if (step.IsOk()) {
        step = m_impl->vfxTrailOut.Initialize(m_impl->allocator, 64u);
    }
    if (step.IsOk()) {
        step = m_impl->vfxSystem.Initialize(m_impl->allocator, config.device->GetCaps(), 16u);
    }
    if (step.IsOk()) {
        step = m_impl->vfxSystem.RegisterOutput(&m_impl->vfxQuadOut);
    }
    if (step.IsOk()) {
        step = m_impl->vfxSystem.RegisterOutput(&m_impl->vfxTrailOut);
    }
    if (step.IsOk()) {
        m_impl->vfxSystem.SetActiveWorld(m_impl->activeWorldKey != 0u ? m_impl->activeWorldKey : 1u, true);
        m_impl->vfxOutputGeneration = 1u;
        step = m_impl->vfxOutputSet.Initialize(m_impl->allocator, m_impl->vfxOutputGeneration);
    }

    // 7. Optional RmlUi 6.1 HUD (C15 LoadBoundDocument + UiLocaleConsumer) + C16 UiWindowStack (joint C13 publish)
    const StringView initLoc = config.initialLocale.IsEmpty() ? StringView("zh-Hans") : config.initialLocale;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (step.IsOk() && config.enableUi) {
        ui::IGlyphRasterizer* rast = static_cast<ui::IGlyphRasterizer*>(config.glyphRasterizer);
        if (rast == nullptr) {
#if defined(__EMSCRIPTEN__)
            // Use real browser Canvas2D rasterizer when available (Chrome/WebGL2); in headless Node.js
            // without DOM Canvas, leave nullptr so UiSystem selects its deterministic replay fixture (missingCount=0).
            if (ui::IsWebCanvasGlyphAvailable()) {
                m_impl->ownedWebRasterizer = MakeUnique<ui::WebCanvasGlyphRasterizer>(m_impl->uiAllocator, m_impl->dpr);
                rast = m_impl->ownedWebRasterizer.Get();
            }
#else
            m_impl->ownedDesktopRasterizer = MakeUnique<ui::DesktopGlyphRasterizer>(m_impl->uiAllocator);
            rast = m_impl->ownedDesktopRasterizer.Get();
#endif
        }
        m_impl->activeRasterizer = rast;

        ui::UiSystemConfig ucfg{};
        ucfg.allocator = m_impl->uiAllocator;
        ucfg.device = config.device;
        ucfg.graphics2D = &m_impl->graphics;
        ucfg.rasterizer = rast;
        ucfg.atlasConfig.pageWidth = 512u;
        ucfg.atlasConfig.pageHeight = 512u;
        ucfg.atlasConfig.maxPages = 2u;
        ucfg.atlasConfig.paddingPx = 1u;
        ucfg.uiCanvasId = kScreenCanvasId;
        ucfg.uiCanvasOrder = render::kScreenCanvasDefaultOrder;
        ucfg.uiViewportId = kPrimaryViewportId;
        ucfg.meshSubmitMode = ui::UiMeshSubmitMode::CpuTransformed;
        step = m_impl->uiSystem.Initialize(ucfg);
        if (step.IsOk() && m_impl->activeRasterizer == nullptr) {
            m_impl->activeRasterizer = m_impl->uiSystem.GetDesktopRasterizer();
        }
        if (step.IsOk()) {
            const StringView rcss =
                config.rcssOverrideUtf8.IsEmpty()
                    ? StringView(reinterpret_cast<const char*>(defaultHudRcssBytes), sizeof(defaultHudRcssBytes))
                    : config.rcssOverrideUtf8;
            step = m_impl->uiSystem.SetMemoryFile(StringView("default_hud.rcss"), rcss);
        }
        if (step.IsOk()) {
            const StringView rml =
                config.rmlOverrideUtf8.IsEmpty()
                    ? StringView(reinterpret_cast<const char*>(defaultHudRmlBytes), sizeof(defaultHudRmlBytes))
                    : config.rmlOverrideUtf8;
            m_impl->hudRmlBuffer = Array<char>(m_impl->uiAllocator);
            m_impl->hudCandidateRmlOverride = Array<char>(m_impl->uiAllocator);
            if (!m_impl->hudRmlBuffer.Reserve(rml.Size())) {
                step = Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::OutOfMemory, "stage=ui: hudRmlBuffer alloc failed", 12u));
            } else {
                for (size_t i = 0u; i < rml.Size(); ++i) {
                    (void)m_impl->hudRmlBuffer.TryPushBack(rml.Data()[i]);
                }
            }
        }
        if (step.IsOk()) {
            Result<ui::UiContextHandle> wsCtx = m_impl->uiSystem.CreateContext(
                StringView("window_stack_ctx"), static_cast<int32_t>(config.width), static_cast<int32_t>(config.height),
                m_impl->dpr);
            if (wsCtx.IsErr()) {
                step = wsCtx.GetError();
            } else {
                m_impl->uiWindowStackCtx = wsCtx.Value();
            }
        }
        if (step.IsOk()) {
            ui::UiWindowStackConfig wcfg{};
            wcfg.allocator = m_impl->uiAllocator;
            wcfg.uiSystem = &m_impl->uiSystem;
            wcfg.context = m_impl->uiWindowStackCtx;
            wcfg.initialLocaleTag = initLoc;
            wcfg.initialLocaleGeneration = 0u;
            wcfg.initialSurfaceVersion = m_impl->screenAdapter.MetricsRevision();
            wcfg.initialWorldKey = m_impl->activeWorldKey;
            wcfg.callbacks.userData = m_impl;
            wcfg.callbacks.onCancelTarget = &Runtime2DAppImpl::OnWindowStackCancelTarget;
            wcfg.callbacks.onCancelAllCaptures = &Runtime2DAppImpl::OnWindowStackCancelAllCaptures;
            wcfg.callbacks.onModalBarrierChanged = &Runtime2DAppImpl::OnWindowStackModalBarrierChanged;
            step = m_impl->uiWindowStack.Initialize(wcfg);
        }
        if (step.IsOk()) {
            m_impl->hudLocaleConsumer = MakeUnique<Runtime2DAppImpl::RuntimeHudLocaleConsumer>(
                m_impl->uiAllocator, m_impl->uiSystem, *m_impl);
            m_impl->windowStackLocaleConsumer = MakeUnique<Runtime2DAppImpl::RuntimeWindowStackLocaleConsumer>(
                m_impl->uiAllocator, m_impl->uiWindowStack, *m_impl);
            if (!m_impl->hudLocaleConsumer || !m_impl->windowStackLocaleConsumer) {
                step = Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::OutOfMemory, "stage=ui: locale consumer alloc failed", 13u));
            }
        }
        if (step.IsOk()) {
            m_impl->uiEnabled = true;
            step = m_impl->loc->AttachCheckedConsumer(kHudLocaleConsumerOwner, m_impl->hudLocaleConsumer.Get());
            if (step.IsOk()) {
                m_impl->hudLocaleAttached = true;
                step = m_impl->loc->AttachCheckedConsumer(kWindowStackLocaleConsumerOwner,
                                                          m_impl->windowStackLocaleConsumer.Get());
            }
            if (step.IsOk()) {
                m_impl->windowStackLocaleAttached = true;
            }
        }
    }
#endif
    if (step.IsOk() && !m_impl->uiEnabled) {
        step = m_impl->loc->AttachCheckedConsumer(kHudLocaleConsumerOwner, &m_impl->textOnlyLocaleConsumer);
        if (step.IsOk()) {
            m_impl->textOnlyLocaleAttached = true;
        }
    }
    if (step.IsOk()) {
        step = m_impl->SwitchLocaleTransactional(initLoc);
        if (step.IsOk()) {
            CopyUtf8(m_impl->state.activeLocale, sizeof(m_impl->state.activeLocale), initLoc);
        }
    }

    // 8. Optional script source load (borrowed scriptHost owned by host/caller)
    if (step.IsOk() && m_impl->scriptHost != nullptr && !config.dasScriptSource.IsEmpty()) {
        const StringView sname = config.dasScriptName.IsEmpty() ? StringView("game_rules.das") : config.dasScriptName;
        step = m_impl->scriptHost->LoadSource(sname, config.dasScriptSource);
    }
    if (step.IsOk() && m_impl->driverBinding.driverKind == ResolvedDriverKind::ScriptDriven &&
        m_impl->driverBinding.policy == DriverSelectionPolicy::ExplicitRequired &&
        (m_impl->scriptHost == nullptr || m_impl->scriptHost->CurrentVersion() == 0u)) {
        step = Result<void>::Failure(MakeRuntimeError(
            ErrorCode::MissingDependency, "stage=script: script-driven mode has no active script after LoadSource",
            74u));
    }

    // 9. Initialize nova::EngineApp with RuntimeHostServices + Runtime2DPlugin + configurable JobSystem workers
    if (step.IsOk()) {
        m_impl->hostServices->glyphAvailable = m_impl->uiEnabled;
        EngineConfig ecfg{};
        ecfg.fixedDeltaSeconds = m_impl->fixedDt;
        ecfg.maxFrameDelta = config.maxFrameDelta > 0.0 ? config.maxFrameDelta : kDefaultMaxFrameDelta;
        ecfg.maxSubSteps = config.maxSubSteps > 0u ? config.maxSubSteps : kDefaultMaxSubSteps;
        ecfg.headless = config.headless;
#if defined(__EMSCRIPTEN__)
        ecfg.workers = 0u;
#else
        ecfg.workers = config.workerThreadCount;
#endif

        m_impl->kernel = MakeUnique<EngineApp>(m_impl->allocator, ecfg);
        if (!m_impl->kernel) {
            step = Result<void>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "stage=kernel: EngineApp alloc failed", 16u));
        }
    }
    if (step.IsOk()) {
        step = m_impl->kernel->Inject(m_impl->hostServices->Services());
    }
    if (step.IsOk()) {
        void* pMem = m_impl->allocator.allocate(m_impl->allocator.state, sizeof(Runtime2DPlugin),
                                                alignof(Runtime2DPlugin));
        if (pMem == nullptr) {
            step = Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "Runtime2DPlugin alloc failed", 17u));
        } else {
            IPlugin* rawPlugin = new (pMem) Runtime2DPlugin(m_impl);
            Unique<IPlugin> plugin(
                rawPlugin,
                [](IPlugin* p, void* ctx) noexcept {
                    if (p != nullptr && ctx != nullptr) {
                        auto* allocCtx = static_cast<AllocatorContext*>(ctx);
                        p->~IPlugin();
                        allocCtx->deallocate(allocCtx->state, p, sizeof(Runtime2DPlugin), alignof(Runtime2DPlugin));
                    }
                },
                &m_impl->allocator);
            step = m_impl->kernel->AddPlugin(std::move(plugin));
        }
    }
    if (step.IsOk() && m_impl->postUpdatePluginHook != nullptr) {
        void* obsMem = m_impl->allocator.AllocateRaw(sizeof(Runtime2DPostUpdateObserverPlugin),
                                                     alignof(Runtime2DPostUpdateObserverPlugin));
        if (obsMem == nullptr) {
            step = Result<void>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "Runtime2DPostUpdateObserverPlugin alloc failed", 18u));
        } else {
            IPlugin* rawObs = new (obsMem) Runtime2DPostUpdateObserverPlugin(m_impl);
            Unique<IPlugin> obsPlugin(
                rawObs,
                [](IPlugin* p, void* ctx) noexcept {
                    if (p != nullptr && ctx != nullptr) {
                        auto* allocCtx = static_cast<AllocatorContext*>(ctx);
                        p->~IPlugin();
                        (void)allocCtx->DeallocateRaw(p, sizeof(Runtime2DPostUpdateObserverPlugin),
                                                      alignof(Runtime2DPostUpdateObserverPlugin));
                    }
                },
                &m_impl->allocator);
            step = m_impl->kernel->AddPlugin(std::move(obsPlugin));
        }
    }
    if (step.IsOk()) {
        step = m_impl->kernel->Initialize();
    }

    // 10. Reset initial game level & world state
    if (step.IsOk()) {
        CopyUtf8(m_impl->state.gameId, sizeof(m_impl->state.gameId), config.gameId);
        m_impl->state.rngState = config.initialRngSeed;
        m_impl->state.rngInc = 1u;
        step = LoadLevel(config.initialLevelId, config.initialSceneName);
    }

    if (step.IsErr()) {
        Shutdown();
        return step;
    }

    m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D"), StringView("rt.init"),
                     StringView("Runtime2DApp initialized"));
    return Result<void>::Success();
}

void Runtime2DApp::Shutdown() noexcept {
    if (m_impl != nullptr) {
        if (!m_impl->subsystemsShutDown) {
            // C05-01 / C22-05 shutdown order:
            //   1. Close intake: close dev observation, cancel pending readback, begin async VFS shutdown,
            //      detach host callbacks, cancel HUD press & buffered UI actions, and drain kernel + jobs.
            //   2. Cancel any staged level candidate, wait GPU idle (ONLY if device is not lost),
            //      detach locale consumers, tear down UI / VFX / World / Renderer / Input / Loc.
            //   3. Record clean session end (preserving any confirmed crash flag).
            //   4. Release hostServices LAST before reclaiming tracked memory domains.
            m_impl->DisableDevObservationImpl();
            m_impl->renderer.CancelPendingReadback();
            if (m_impl->hostServices) {
                m_impl->hostServices->onReleaseKeys = nullptr;
                m_impl->hostServices->onReleaseKeysCtx = nullptr;
                m_impl->hostServices->asyncQueue.BeginShutdown();
            }
            m_impl->CancelHudPress();
            m_impl->ClearBufferedUiActions();

            if (m_impl->kernel) {
                m_impl->kernel->Shutdown();
                m_impl->kernel.Reset();
            }
            // Release borrowed caller/host pointers after fixed-step systems have stopped; never destroy them here.
            m_impl->activeSim = nullptr;
            m_impl->scriptHost = nullptr;
            m_impl->postUpdatePluginContext = nullptr;
            m_impl->postUpdatePluginHook = nullptr;
            m_impl->visibilityJobHookContext = nullptr;
            m_impl->visibilityJobHook = nullptr;

            // Cancel any staged in-step level candidate before VFX/World teardown.
            if (m_impl->stagedLevel.vfxHandle.IsValid()) {
                m_impl->CancelCandidateVfx(m_impl->stagedLevel.vfxHandle);
            }
            m_impl->stagedLevel.Reset();

            // Destroy persistent JobSystem batches after kernel/jobs have drained.
            m_impl->visibilityBatch.Reset();
            m_impl->workerPassBatch.Reset();

            if (m_impl->device != nullptr && !m_impl->device->IsLost()) {
                (void)m_impl->device->WaitIdle();
            }

            if (m_impl->loc) {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
                if (m_impl->windowStackLocaleAttached) {
                    m_impl->loc->DetachConsumer(kWindowStackLocaleConsumerOwner);
                    m_impl->windowStackLocaleAttached = false;
                }
                if (m_impl->hudLocaleAttached) {
                    m_impl->loc->DetachConsumer(kHudLocaleConsumerOwner);
                    m_impl->hudLocaleAttached = false;
                }
#endif
                if (m_impl->textOnlyLocaleAttached) {
                    m_impl->loc->DetachConsumer(kHudLocaleConsumerOwner);
                    m_impl->textOnlyLocaleAttached = false;
                }
            }

            m_impl->DiscardExtractedCandidateFrame();
            // Release Renderer2D cached BindGroups/TextureViews referencing UI glyph atlases BEFORE UiSystem tears down.
            m_impl->renderer.ReleaseExternalTextureViews();
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
            m_impl->windowStackLocaleConsumer.Reset();
            m_impl->hudLocaleConsumer.Reset();
            m_impl->hudRmlBuffer.Reset();
            m_impl->hudCandidateRmlOverride.Reset();
            m_impl->uiCtx = ui::UiContextHandle{};
            m_impl->uiDoc = ui::UiDocumentHandle{};
            m_impl->uiWindowStackCtx = ui::UiContextHandle{};
            if (m_impl->uiWindowStack.IsInitialized()) {
                m_impl->uiWindowStack.SetCallbacks(ui::UiWindowStackCallbacks{});
                m_impl->uiWindowStack.Shutdown();
            }
            if (m_impl->uiSystem.IsInitialized()) {
                m_impl->uiSystem.Shutdown();
            }
#if defined(__EMSCRIPTEN__)
            m_impl->ownedWebRasterizer.Reset();
#else
            m_impl->ownedDesktopRasterizer.Reset();
#endif
            m_impl->activeRasterizer = nullptr;
            m_impl->uiEnabled = false;
#endif

            if (m_impl->vfxHandle.IsValid()) {
                (void)m_impl->vfxSystem.StopEffect(m_impl->vfxHandle, true);
                (void)m_impl->vfxSystem.DestroyEffect(m_impl->vfxHandle);
                m_impl->vfxHandle = vfx::EffectInstanceHandle{};
            }
            m_impl->hasLoadedVfxEmitter = false;
            m_impl->loadedVfxEmitter = vfx::LoadedEmitterAsset{};
            m_impl->hasLoadedVfxEffect = false;
            m_impl->loadedVfxEffect = vfx::LoadedEffectAsset{};
            m_impl->vfxOutputSet.Reset();
            m_impl->vfxSystem.Shutdown();
            m_impl->vfxQuadOut.Reset();
            m_impl->vfxTrailOut.Reset();

            if (m_impl->worldManager && m_impl->activeWorldKey != 0u) {
                (void)m_impl->worldManager->Stop(m_impl->activeWorldKey);
                m_impl->activeWorldKey = 0u;
            }
            m_impl->worldManager.Reset();
            m_impl->syncPlanner.Reset();

            m_impl->batcher.Reset();
            m_impl->graphics.ResetState();
            m_impl->renderer.Shutdown();
            if (m_impl->device != nullptr && !m_impl->device->IsLost()) {
                (void)m_impl->device->WaitIdle();
                m_impl->device->CollectGarbage();
            }

            m_impl->modalUiContextToken.Reset();
            m_impl->pauseContextToken.Reset();
            m_impl->input.Shutdown();
            m_impl->loc.Reset();

            m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D"), StringView("rt.shutdown"),
                             StringView("Runtime2DApp clean shutdown"));
            diag::CrashMarkerStateMachine::EndSessionCleanly(m_impl->crashMarker, m_impl->state.simTick);

            // C05-01: Release hostServices LAST after all subsystems & diagnostics have drained cleanly.
            m_impl->hostServices.Reset();

            m_impl->subsystemsShutDown = true;
        }

        // C02-01 contract: drain any retained failed-undo blocks before destroying impl/session.
        // If DrainRetained() still fails, retain m_impl intact so the caller can retry after allocator recovery.
        if (!m_impl->memSession.DrainRetained()) {
            return;
        }

        if (m_impl->implBodyAccounted && m_impl->implObjectBytes > 0u) {
            const bool deregOk =
                m_impl->memLedger.OnFree(m_impl->domRuntime, m_impl->implObjectBytes, m_impl->implObjectBytes);
            if (!deregOk) {
                m_impl->implBodyDeregisterFault = true;
            }
            m_impl->implBodyAccounted = false;
            m_impl->implObjectBytes = 0u;
        }

        void* rawImpl = m_impl;
        m_impl->~Runtime2DAppImpl();
        m_impl = nullptr;
        if (!m_allocator.DeallocateRaw(rawImpl, sizeof(Runtime2DAppImpl), alignof(Runtime2DAppImpl))) {
            // C02-01 contract: keep raw pointer & original parent context for retry without re-destructing!
            m_retainedImplStorage = rawImpl;
            m_retainedImplBytes = sizeof(Runtime2DAppImpl);
            m_retainedImplAlign = alignof(Runtime2DAppImpl);
            return;
        }
        m_allocator = AllocatorContext{};
        return;
    }

    if (m_retainedImplStorage != nullptr) {
        if (m_allocator.DeallocateRaw(m_retainedImplStorage, m_retainedImplBytes, m_retainedImplAlign)) {
            m_retainedImplStorage = nullptr;
            m_retainedImplBytes = 0u;
            m_retainedImplAlign = 0u;
            m_allocator = AllocatorContext{};
        }
        return;
    }

    m_allocator = AllocatorContext{};
}

bool Runtime2DApp::IsInitialized() const noexcept {
    return m_impl != nullptr && !m_impl->subsystemsShutDown && m_impl->kernel && m_impl->kernel->Published();
}

Result<void> Runtime2DApp::AdvanceFrame(double realDeltaSeconds) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 20u));
    }
    if (m_impl->worldQuarantined) {
        m_impl->SyncLastFrameReportFromKernel();
        m_impl->lastFrameReport.committedSteps = 0u;
        m_impl->lastFrameReport.requestedSteps = 0u;
        m_impl->lastFrameReport.hasError = true;
        m_impl->lastFrameReport.worldQuarantined = true;
        m_impl->lastFrameReport.firstError = m_impl->lastStepError;
        m_impl->lastFrameReport.hasRecoveryError = m_impl->hasRecoveryError;
        m_impl->lastFrameReport.recoveryError = m_impl->recoveryError;
        return Result<void>::Failure(MakeRuntimeError(
            ErrorCode::InvalidState, "world quarantined; explicit snapshot or level recovery required", 80u));
    }
    if (m_impl->deviceLost || m_impl->device == nullptr || m_impl->device->IsLost() || m_impl->renderer.IsDeviceLost()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost; call RebindDevice before advancing frame", 20u));
    }
    m_impl->hasStepError = false;
    m_impl->hasRenderError = false;
    m_impl->lastStepError = Error{};
    m_impl->lastFatalError[0] = '\0';
    Result<void> r = m_impl->kernel->Tick(realDeltaSeconds);
    m_impl->SyncLastFrameReportFromKernel();
    if (r.IsOk() && (m_impl->hasStepError || m_impl->hasRenderError)) {
        return Result<void>::Failure(m_impl->lastStepError);
    }
    return r;
}

Result<void> Runtime2DApp::AdvanceToMonotonicTime(double nowSeconds) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 21u));
    }
    m_impl->hostServices->nowSeconds = nowSeconds;
    const double dt = m_impl->frameClock.Sample(m_impl->hostServices->Services());
    return AdvanceFrame(dt);
}

Result<void> Runtime2DApp::StepFixedTicks(uint32_t count) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 22u));
    }
    if (m_impl->worldQuarantined) {
        m_impl->SyncLastFrameReportFromKernel();
        m_impl->lastFrameReport.committedSteps = 0u;
        m_impl->lastFrameReport.requestedSteps = count;
        m_impl->lastFrameReport.hasError = true;
        m_impl->lastFrameReport.worldQuarantined = true;
        m_impl->lastFrameReport.firstError = m_impl->lastStepError;
        m_impl->lastFrameReport.hasRecoveryError = m_impl->hasRecoveryError;
        m_impl->lastFrameReport.recoveryError = m_impl->recoveryError;
        return Result<void>::Failure(MakeRuntimeError(
            ErrorCode::InvalidState, "world quarantined; explicit snapshot or level recovery required", 80u));
    }
    if (m_impl->deviceLost || m_impl->device == nullptr || m_impl->device->IsLost() || m_impl->renderer.IsDeviceLost()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost; call RebindDevice before stepping", 22u));
    }
    m_impl->hasStepError = false;
    m_impl->hasRenderError = false;
    m_impl->lastStepError = Error{};
    m_impl->lastFatalError[0] = '\0';
    Result<void> r = m_impl->kernel->StepFixedTicks(count);
    m_impl->SyncLastFrameReportFromKernel();
    if (r.IsOk() && (m_impl->hasStepError || m_impl->hasRenderError)) {
        return Result<void>::Failure(m_impl->lastStepError);
    }
    return r;
}

namespace {

[[nodiscard]] uint64_t CombineHostUsHiLo(uint32_t hi, uint32_t lo) noexcept {
    return (static_cast<uint64_t>(hi) << 32u) | static_cast<uint64_t>(lo);
}

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
[[nodiscard]] ui::UiPointerButton ToUiPointerButton(uint32_t buttonCode) noexcept {
    if (buttonCode == MouseLeft) {
        return ui::UiPointerButton::Primary;
    }
    if (buttonCode == 3u) {
        return ui::UiPointerButton::Middle;
    }
    return ui::UiPointerButton::Secondary;
}
#endif

} // namespace

void Runtime2DApp::SetPaused(bool paused) noexcept {
    if (m_impl != nullptr && m_impl->hostServices) {
        const pal::LifecycleTransition tr = m_impl->hostServices->SetManualPaused(paused);
        if (m_impl->input.IsInitialized()) {
            if (paused) {
                m_impl->DiscardRolledBackInputCandidate();
                m_impl->CancelHudPress();
                // P1-02 (docs/input.md §4): block gameplay actions, cancel buffered presses, and engage Release Latch.
                if (!m_impl->pauseContextToken.Active()) {
                    input::InputContext ctx{};
                    ctx.priority = 1000;
                    ctx.mode = input::ContextBlockMode::BlockLower;
                    Result<input::ContextToken> tok = m_impl->input.PushContext(ctx);
                    if (tok.IsOk()) {
                        m_impl->pauseContextToken = std::move(tok.Value());
                    }
                }
                m_impl->input.ClearPointerDown();
                (void)m_impl->input.PumpOnly();
            } else if (tr.manualPauseChanged || m_impl->pauseContextToken.Active()) {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
                // Drop any queued gameplay HUD action clicked while paused before lifting pauseContextToken.
                m_impl->DrainPausedHudActions();
#endif
                // PopContext pumps queued events while still blocked so keys pressed during pause remain latched
                // until physically released and pressed again.
                m_impl->input.PopContext(m_impl->pauseContextToken);
            }
        }
        (void)m_impl->RefreshLocalizedHudStrings();
        m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Lifecycle"),
                         paused ? StringView("rt.pause") : StringView("rt.resume"),
                         paused ? StringView("paused") : StringView("resumed"));
    }
}

bool Runtime2DApp::IsPaused() const noexcept {
    return IsManualPaused();
}

bool Runtime2DApp::IsManualPaused() const noexcept {
    return m_impl != nullptr && m_impl->hostServices && m_impl->hostServices->lifecycle.ManualPaused();
}

bool Runtime2DApp::IsHostBlocked() const noexcept {
    return m_impl != nullptr && m_impl->hostServices && m_impl->hostServices->lifecycle.HostBlocked();
}

bool Runtime2DApp::CanAcceptUiInput() const noexcept {
    return m_impl != nullptr && m_impl->hostServices && m_impl->hostServices->lifecycle.CanAcceptUiInput() &&
           !IsDeviceLost();
}

bool Runtime2DApp::CanAcceptGameplayInput() const noexcept {
    return m_impl != nullptr && m_impl->hostServices && m_impl->hostServices->lifecycle.CanAcceptGameplayInput() &&
           !IsDeviceLost();
}

Result<void> Runtime2DApp::SetSuspendReason(HostSuspendReason reason, bool active, uint64_t hostUs) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 23u));
    }
    const pal::SuspendReason palReason = ToPalSuspendReason(reason);
    if (palReason == pal::SuspendReason::None) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid HostSuspendReason", 23u));
    }
    m_impl->pendingSuspendHostUs = hostUs;
    m_impl->lastReleaseKeysResult = Result<void>::Success();
    const pal::LifecycleTransition tr = m_impl->hostServices->SetSuspendReason(palReason, active);
    Result<void> r = m_impl->lastReleaseKeysResult;
    if (tr.reasonChanged) {
        (void)m_impl->RefreshLocalizedHudStrings();
        if (tr.becameHostBlocked) {
            m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Lifecycle"), StringView("rt.host_suspend"),
                             StringView("host suspended; released latched inputs"));
        } else if (tr.becameHostUnblocked) {
            m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Lifecycle"), StringView("rt.host_resume"),
                             StringView("host resumed"));
        }
    }
    return r;
}

Result<void> Runtime2DApp::SetSuspendReasonHiLo(HostSuspendReason reason, bool active, uint32_t hostUsHi,
                                                uint32_t hostUsLo) noexcept {
    return SetSuspendReason(reason, active, CombineHostUsHiLo(hostUsHi, hostUsLo));
}

uint64_t Runtime2DApp::LifecycleRevision() const noexcept {
    return (m_impl != nullptr && m_impl->hostServices) ? m_impl->hostServices->lifecycle.Revision() : 0u;
}

uint64_t Runtime2DApp::HostSuspendTransitionCount() const noexcept {
    return (m_impl != nullptr && m_impl->hostServices) ? m_impl->hostServices->lifecycle.HostSuspendTransitions() : 0u;
}

uint64_t Runtime2DApp::HostResumeTransitionCount() const noexcept {
    return (m_impl != nullptr && m_impl->hostServices) ? m_impl->hostServices->lifecycle.HostResumeTransitions() : 0u;
}

uint64_t Runtime2DApp::InputReleaseTransitionCount() const noexcept {
    return (m_impl != nullptr && m_impl->hostServices) ? m_impl->hostServices->lifecycle.InputReleaseTransitions() : 0u;
}

Result<void> Runtime2DApp::OnFocusLost(uint64_t hostUs) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 23u));
    }
    Result<void> r = SetSuspendReason(HostSuspendReason::Blur, true, hostUs);
    m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Lifecycle"), StringView("rt.focus_lost"),
                     StringView("window focus lost; synthesized key releases"));
    return r;
}

Result<void> Runtime2DApp::OnFocusGained(uint64_t hostUs) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 24u));
    }
    Result<void> r = SetSuspendReason(HostSuspendReason::Blur, false, hostUs);
    m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Lifecycle"), StringView("rt.focus_gained"),
                     StringView("window focus gained"));
    return r;
}

bool Runtime2DApp::IsFocused() const noexcept {
    return m_impl != nullptr && m_impl->hostServices && !m_impl->hostServices->lifecycle.HostBlocked();
}

void Runtime2DApp::OnDeviceLost() noexcept {
    if (!IsInitialized()) {
        return;
    }
    m_impl->deviceLost = true;
    m_impl->pendingDeviceRecoveryGen = 0u;
    m_impl->overrideColorView = rhi::TextureViewHandle{};
    m_impl->pendingSuspendHostUs = 0u;
    if (m_impl->hostServices) {
        (void)m_impl->hostServices->SetSuspendReason(pal::SuspendReason::DeviceLost, true);
    }
    if (m_impl->input.IsInitialized()) {
        m_impl->DiscardRolledBackInputCandidate();
        m_impl->input.ClearPointerDown();
    }
    m_impl->ClearBufferedUiActions();
    m_impl->DiscardExtractedCandidateFrame();
    m_impl->vfxOutputSet.MarkDeviceLost(&m_impl->vfxSystem);
    m_impl->lastVfxRenderStats.outputState =
        static_cast<VfxOutputState>(static_cast<uint8_t>(m_impl->vfxOutputSet.State()));
    // Release Renderer2D cached BindGroups and external TextureViews BEFORE UiSystem detaches its glyph atlases.
    m_impl->renderer.OnDeviceLost();
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiEnabled && m_impl->uiSystem.IsInitialized()) {
        (void)m_impl->uiSystem.RebindDevice(nullptr);
    }
#endif
    if (m_impl->device != nullptr && !m_impl->device->IsLost()) {
        m_impl->device->CollectGarbage();
    }
    m_impl->device = nullptr;
    m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Device"), StringView("rt.device_lost"),
                     StringView("GPU device lost; detached old device resources while preserving game state"));
}

Result<void> Runtime2DApp::RebindDevice(rhi::IDevice* newDevice, IReadbackProvider* readbackProvider) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 61u));
    }
    if (newDevice == nullptr) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "null newDevice for RebindDevice", 62u));
    }
    if (newDevice->IsLost()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::DeviceLost, "replacement device is already lost", 63u));
    }

    const uint64_t recoveryGen =
        m_impl->hostServices ? m_impl->hostServices->lifecycle.BeginDeviceRecovery() : 0u;
    m_impl->pendingDeviceRecoveryGen = recoveryGen;
    auto failRecovery = [&]() noexcept {
        if (recoveryGen != 0u && m_impl->hostServices) {
            (void)m_impl->hostServices->lifecycle.FailDeviceRecovery(recoveryGen);
        }
        m_impl->pendingDeviceRecoveryGen = 0u;
    };

    if (m_impl->device != nullptr && !m_impl->deviceLost) {
        m_impl->renderer.ReleaseExternalTextureViews();
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (m_impl->uiEnabled && m_impl->uiSystem.IsInitialized()) {
            (void)m_impl->uiSystem.RebindDevice(nullptr);
        }
#endif
        if (!m_impl->device->IsLost()) {
            m_impl->device->CollectGarbage();
        }
    }

    Result<void> r = m_impl->renderer.RebindDevice(newDevice, readbackProvider);
    if (r.IsErr()) {
        m_impl->deviceLost = true;
        m_impl->device = nullptr;
        failRecovery();
        return r;
    }

    m_impl->device = newDevice;
    m_impl->overrideColorView = rhi::TextureViewHandle{};
    m_impl->renderer.ConfigureGraphics(m_impl->graphics);

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiEnabled && m_impl->uiSystem.IsInitialized()) {
        r = m_impl->uiSystem.RebindDevice(newDevice);
        if (r.IsOk() && m_impl->uiCtx.IsValid()) {
            r = m_impl->uiSystem.UpdateContext(m_impl->uiCtx, 0.0);
        }
        if (r.IsOk() && m_impl->uiWindowStackCtx.IsValid()) {
            r = m_impl->uiSystem.UpdateContext(m_impl->uiWindowStackCtx, 0.0);
        }
        if (r.IsErr()) {
            failRecovery();
            OnDeviceLost();
            return r;
        }
        m_impl->CollectRetiredHudLayouts();
    }
#endif

    // C18-01 transactional VFX device rebuild via VfxOutputResourceSet:
    // Re-resolve all fallback & per-(instanceGeneration, emitterIndex, outputIndex) handles onto the new device
    // WITHOUT destroying or respawning live VFX instances so active particles/trails render on frame 1!
    // On any rebuild failure, stay in safe retryable DeviceLost state with zero duplicate sim steps/events.
    m_impl->vfxSystem.SetDeviceCaps(newDevice->GetCaps());
    if (!m_impl->vfxHandle.IsValid() || !m_impl->vfxSystem.IsAlive(m_impl->vfxHandle)) {
        const Vec2 vfxAnchor = m_impl->ResolveVfxAnchorForDriver(m_impl->state);
        vfx::EffectInstanceHandle nextVfx{};
        r = m_impl->SpawnCandidateVfx(m_impl->activeWorldKey, vfxAnchor.x, vfxAnchor.y, nextVfx);
        if (r.IsErr()) {
            failRecovery();
            OnDeviceLost();
            return r;
        }
        m_impl->CommitCandidateVfx(m_impl->activeWorldKey, nextVfx, m_impl->state.vfxStepCount);
    }
    r = m_impl->StageAndCommitVfxOutputSet(++m_impl->vfxOutputGeneration, true);
    if (r.IsErr()) {
        failRecovery();
        OnDeviceLost();
        return r;
    }
    m_impl->RefreshLoadedVfxOutputHandles();

    m_impl->deviceLost = false;
    if (recoveryGen != 0u && m_impl->hostServices) {
        (void)m_impl->hostServices->lifecycle.CompleteDeviceRecovery(recoveryGen, true);
    }
    m_impl->pendingDeviceRecoveryGen = 0u;
    m_impl->hasRenderError = false;
    m_impl->lastStepError = Error{};
    m_impl->lastFatalError[0] = '\0';
    m_impl->visibilityReadyForFrame = false;
    m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Device"), StringView("rt.device_rebound"),
                     StringView("GPU device rebound; game state preserved"));
    return Result<void>::Success();
}

bool Runtime2DApp::IsDeviceLost() const noexcept {
    return m_impl != nullptr && (m_impl->deviceLost || m_impl->renderer.IsDeviceLost());
}

void Runtime2DApp::SetReadbackProvider(IReadbackProvider* provider) noexcept {
    if (m_impl != nullptr) {
        m_impl->renderer.SetReadbackProvider(provider);
    }
}

Result<void> Runtime2DApp::FeedKey(uint32_t keyCode, bool down, bool repeat, uint64_t hostUs) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 25u));
    }
    if (IsDeviceLost()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost; key input rejected until RebindDevice", 25u));
    }
    if (IsHostBlocked()) {
        // Keep physical key release state in sync without allowing presses while host-blocked.
        if (!down) {
            m_impl->DiscardRolledBackInputCandidate();
            Result<void> r = m_impl->input.FeedKey(keyCode, false, repeat, hostUs);
            if (r.IsOk()) {
                (void)m_impl->input.PumpOnly();
            }
            return r;
        }
        return Result<void>::Success();
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        Result<ui::UiKeyRouteResult> uiKey =
            m_impl->uiWindowStack.ProcessKeyEvent(keyCode, down, ++m_impl->uiRouteSeq);
        if (uiKey.IsOk()) {
            if (uiKey.Value().blockedByModal) {
                // Keep InputRouter physical/latch state synchronized while blocked by modalUiContextToken so
                // keys held during a modal dialog stay latched after PopUiWindow() until released and re-pressed.
                m_impl->DiscardRolledBackInputCandidate();
                Result<void> r = m_impl->input.FeedKey(keyCode, down, repeat, hostUs);
                if (r.IsOk()) {
                    (void)m_impl->input.PumpOnly();
                }
                return r;
            }
            if (uiKey.Value().consumedByUi) {
                return Result<void>::Success();
            }
        }
    }
#endif
    m_impl->DiscardRolledBackInputCandidate();
    Result<void> r = m_impl->input.FeedKey(keyCode, down, repeat, hostUs);
    if (r.IsOk() && IsPaused()) {
        // Route immediately under pauseContextToken so paused keys are latched and never accumulate in RawQueue.
        (void)m_impl->input.PumpOnly();
    }
    return r;
}

Result<void> Runtime2DApp::FeedKeyHiLo(uint32_t keyCode, bool down, bool repeat, uint32_t hostUsHi,
                                       uint32_t hostUsLo) noexcept {
    return FeedKey(keyCode, down, repeat, CombineHostUsHiLo(hostUsHi, hostUsLo));
}

Result<void> Runtime2DApp::FeedPointerMove(float logicalX, float logicalY, uint64_t pointerId,
                                           uint64_t hostUs) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 26u));
    }
    if (IsDeviceLost()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost; pointer move rejected until RebindDevice", 26u));
    }
    if (IsHostBlocked()) {
        return Result<void>::Success();
    }
    const camera::HostToDesignResult mapped = m_impl->screenAdapter.HostToDesign(Vec2(logicalX, logicalY));
    const int32_t ix = mapped.IsInside() ? static_cast<int32_t>(floorf(mapped.designPos.x)) : -1;
    const int32_t iy = mapped.IsInside() ? static_cast<int32_t>(floorf(mapped.designPos.y)) : -1;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        Result<ui::UiInputRouteResult> route = m_impl->uiWindowStack.ProcessPointerMove(
            static_cast<uint32_t>(pointerId), ix, iy, ++m_impl->uiRouteSeq);
        if (route.IsOk() && (route.Value().blockedByModal || route.Value().consumed)) {
            return Result<void>::Success();
        }
    } else if (m_impl->uiEnabled && m_impl->uiSystem.IsInitialized() && m_impl->uiCtx.IsValid()) {
        if (m_impl->hudPressActive && m_impl->hudPressPointerId == pointerId) {
            if (!m_impl->IsHudPressStillValid(pointerId)) {
                m_impl->CancelHudPress();
            } else if (!mapped.IsInside()) {
                m_impl->hudPressClickEligible = false;
            } else if (m_impl->hudPressElement.IsValid()) {
                Result<ui::UiRectI> rect = m_impl->uiSystem.GetElementRect(m_impl->hudPressElement);
                if (rect.IsErr() || !rect.Value().Contains(ix, iy)) {
                    m_impl->hudPressClickEligible = false;
                }
            }
        }
        if (mapped.IsInside()) {
            (void)m_impl->uiSystem.ProcessPointerMove(m_impl->uiCtx, ix, iy, 0u);
        }
    }
#endif
    if (IsPaused()) {
        return Result<void>::Success();
    }
    m_impl->DiscardRolledBackInputCandidate();
    return m_impl->input.FeedPointerMove(logicalX, logicalY, pointerId, hostUs);
}

Result<void> Runtime2DApp::FeedPointerMoveHiLo(float logicalX, float logicalY, uint64_t pointerId, uint32_t hostUsHi,
                                               uint32_t hostUsLo) noexcept {
    return FeedPointerMove(logicalX, logicalY, pointerId, CombineHostUsHiLo(hostUsHi, hostUsLo));
}

Result<void> Runtime2DApp::FeedPointerButton(uint32_t buttonCode, bool down, float logicalX, float logicalY,
                                             uint64_t pointerId, uint64_t hostUs) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 27u));
    }
    if (IsDeviceLost()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost; pointer button rejected until RebindDevice", 27u));
    }
    if (IsHostBlocked()) {
        return Result<void>::Success();
    }
    const camera::HostToDesignResult mapped = m_impl->screenAdapter.HostToDesign(Vec2(logicalX, logicalY));
    const int32_t ix = mapped.IsInside() ? static_cast<int32_t>(floorf(mapped.designPos.x)) : -1;
    const int32_t iy = mapped.IsInside() ? static_cast<int32_t>(floorf(mapped.designPos.y)) : -1;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        // C16-01: forward UiPointerButton directly to UiWindowStack (single-capture anti-takeover,
        // secondary-button isolation, backdrop close, and modal barrier callback all live in UiWindowStack).
        const ui::UiPointerButton uiBtn = ToUiPointerButton(buttonCode);
        Result<ui::UiInputRouteResult> route =
            down ? m_impl->uiWindowStack.ProcessPointerDown(static_cast<uint32_t>(pointerId), uiBtn, ix, iy,
                                                            ++m_impl->uiRouteSeq)
                 : m_impl->uiWindowStack.ProcessPointerUp(static_cast<uint32_t>(pointerId), uiBtn, ix, iy,
                                                          ++m_impl->uiRouteSeq);
        if (route.IsErr()) {
            return route.GetError();
        }
        if (route.Value().backdropClosedWindow && m_impl->uiWindowStackCtx.IsValid()) {
            (void)m_impl->uiSystem.UpdateContext(m_impl->uiWindowStackCtx, 0.0);
        }
        if (route.Value().blockedByModal || route.Value().consumed || route.Value().secondaryButtonIgnored) {
            return Result<void>::Success();
        }
    } else if (m_impl->uiEnabled && m_impl->uiSystem.IsInitialized() && m_impl->uiCtx.IsValid()) {
        // Generic HUD pointer capture & click routing (C14/C15): no hardcoded host button dispatch.
        if (buttonCode == MouseLeft) {
            if (down) {
                if (mapped.IsInside() && !m_impl->hudPressActive) {
                    const ui::UiElementHandle hitEl = m_impl->FindHudInteractiveElement(ix, iy);
                    if (hitEl.IsValid()) {
                        m_impl->hudPressActive = true;
                        m_impl->hudPressClickEligible = true;
                        m_impl->hudPressPointerId = pointerId;
                        m_impl->hudPressIsTouch = false;
                        m_impl->hudPressStartDesign = mapped.designPos;
                        m_impl->hudPressSurfaceVersion = m_impl->screenAdapter.MetricsRevision();
                        m_impl->hudPressLocaleGen = m_impl->loc ? m_impl->loc->Generation() : 0u;
                        m_impl->hudPressWindowDepth = m_impl->uiWindowStack.IsInitialized()
                                                          ? m_impl->uiWindowStack.GetStackDepth()
                                                          : 0u;
                        m_impl->hudPressWorldKey = m_impl->activeWorldKey;
                        m_impl->hudPressElement = hitEl;
                        (void)m_impl->uiSystem.ProcessPointerMove(m_impl->uiCtx, ix, iy, 0u);
                    }
                }
            } else if (m_impl->hudPressActive) {
                if (m_impl->hudPressPointerId == pointerId) {
                    bool eligible = m_impl->IsHudPressStillValid(pointerId) && m_impl->hudPressClickEligible &&
                                    mapped.IsInside();
                    if (eligible && m_impl->hudPressElement.IsValid()) {
                        Result<ui::UiRectI> rect = m_impl->uiSystem.GetElementRect(m_impl->hudPressElement);
                        eligible = rect.IsOk() && rect.Value().Contains(ix, iy);
                    }
                    m_impl->CancelHudPress();
                    if (eligible) {
                        (void)m_impl->uiSystem.ProcessPointerClick(m_impl->uiCtx, ix, iy, ++m_impl->uiRouteSeq);
                        if (IsPaused()) {
                            m_impl->DrainPausedHudActions();
                        }
                    }
                }
            }
        }
    }
#endif
    if (IsPaused()) {
        m_impl->input.ClearPointerDown();
        return Result<void>::Success();
    }
    m_impl->DiscardRolledBackInputCandidate();
    return m_impl->input.FeedPointerButton(buttonCode, down, logicalX, logicalY, pointerId, hostUs);
}

Result<void> Runtime2DApp::FeedPointerButtonHiLo(uint32_t buttonCode, bool down, float logicalX, float logicalY,
                                                 uint64_t pointerId, uint32_t hostUsHi, uint32_t hostUsLo) noexcept {
    return FeedPointerButton(buttonCode, down, logicalX, logicalY, pointerId, CombineHostUsHiLo(hostUsHi, hostUsLo));
}

Result<void> Runtime2DApp::FeedTouch(input::EventKind kind, float logicalX, float logicalY, uint64_t pointerId,
                                     uint64_t hostUs, uint32_t code) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 27u));
    }
    if (IsDeviceLost()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost; touch input rejected until RebindDevice", 27u));
    }
    if (IsHostBlocked()) {
        return Result<void>::Success();
    }
    if (kind == input::EventKind::Cancel) {
        return FeedPointerCancel(pointerId, logicalX, logicalY, hostUs, true, code);
    }
    const camera::HostToDesignResult mapped = m_impl->screenAdapter.HostToDesign(Vec2(logicalX, logicalY));
    const int32_t ix = mapped.IsInside() ? static_cast<int32_t>(floorf(mapped.designPos.x)) : -1;
    const int32_t iy = mapped.IsInside() ? static_cast<int32_t>(floorf(mapped.designPos.y)) : -1;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        Result<ui::UiInputRouteResult> route = Result<ui::UiInputRouteResult>::Success(ui::UiInputRouteResult{});
        if (kind == input::EventKind::Down) {
            route = m_impl->uiWindowStack.ProcessPointerDown(static_cast<uint32_t>(pointerId),
                                                             ui::UiPointerButton::Primary, ix, iy,
                                                             ++m_impl->uiRouteSeq);
        } else if (kind == input::EventKind::TouchMove) {
            route = m_impl->uiWindowStack.ProcessPointerMove(static_cast<uint32_t>(pointerId), ix, iy,
                                                             ++m_impl->uiRouteSeq);
        } else if (kind == input::EventKind::Up) {
            route = m_impl->uiWindowStack.ProcessPointerUp(static_cast<uint32_t>(pointerId),
                                                           ui::UiPointerButton::Primary, ix, iy,
                                                           ++m_impl->uiRouteSeq);
        }
        if (route.IsErr()) {
            return route.GetError();
        }
        if (route.Value().blockedByModal || route.Value().consumed) {
            return Result<void>::Success();
        }
    } else if (m_impl->uiEnabled && m_impl->uiSystem.IsInitialized() && m_impl->uiCtx.IsValid()) {
        if (kind == input::EventKind::Down) {
            if (mapped.IsInside() && !m_impl->hudPressActive) {
                const ui::UiElementHandle hitEl = m_impl->FindHudInteractiveElement(ix, iy);
                if (hitEl.IsValid()) {
                    m_impl->hudPressActive = true;
                    m_impl->hudPressClickEligible = true;
                    m_impl->hudPressPointerId = pointerId;
                    m_impl->hudPressIsTouch = true;
                    m_impl->hudPressStartDesign = mapped.designPos;
                    m_impl->hudPressSurfaceVersion = m_impl->screenAdapter.MetricsRevision();
                    m_impl->hudPressLocaleGen = m_impl->loc ? m_impl->loc->Generation() : 0u;
                    m_impl->hudPressWindowDepth =
                        m_impl->uiWindowStack.IsInitialized() ? m_impl->uiWindowStack.GetStackDepth() : 0u;
                    m_impl->hudPressWorldKey = m_impl->activeWorldKey;
                    m_impl->hudPressElement = hitEl;
                }
            }
        } else if (kind == input::EventKind::TouchMove) {
            if (m_impl->hudPressActive && m_impl->hudPressPointerId == pointerId) {
                if (!m_impl->IsHudPressStillValid(pointerId)) {
                    m_impl->CancelHudPress();
                } else if (!mapped.IsInside()) {
                    m_impl->hudPressClickEligible = false;
                } else if (m_impl->hudPressElement.IsValid()) {
                    Result<ui::UiRectI> rect = m_impl->uiSystem.GetElementRect(m_impl->hudPressElement);
                    if (rect.IsErr() || !rect.Value().Contains(ix, iy)) {
                        m_impl->hudPressClickEligible = false;
                    }
                }
            }
        } else if (kind == input::EventKind::Up) {
            if (m_impl->hudPressActive && m_impl->hudPressPointerId == pointerId) {
                bool eligible = m_impl->IsHudPressStillValid(pointerId) && m_impl->hudPressClickEligible &&
                                mapped.IsInside();
                if (eligible && m_impl->hudPressElement.IsValid()) {
                    Result<ui::UiRectI> rect = m_impl->uiSystem.GetElementRect(m_impl->hudPressElement);
                    eligible = rect.IsOk() && rect.Value().Contains(ix, iy);
                }
                m_impl->CancelHudPress();
                if (eligible) {
                    (void)m_impl->uiSystem.ProcessPointerClick(m_impl->uiCtx, ix, iy, ++m_impl->uiRouteSeq);
                    if (IsPaused()) {
                        m_impl->DrainPausedHudActions();
                    }
                }
            }
        }
    }
#endif
    if (IsPaused()) {
        m_impl->input.ClearPointerDown();
        return Result<void>::Success();
    }
    m_impl->DiscardRolledBackInputCandidate();
    return m_impl->input.FeedTouch(kind, logicalX, logicalY, pointerId, hostUs, code);
}

Result<void> Runtime2DApp::FeedTouchHiLo(input::EventKind kind, float logicalX, float logicalY, uint64_t pointerId,
                                         uint32_t hostUsHi, uint32_t hostUsLo, uint32_t code) noexcept {
    return FeedTouch(kind, logicalX, logicalY, pointerId, CombineHostUsHiLo(hostUsHi, hostUsLo), code);
}

Result<void> Runtime2DApp::FeedPointerCancel(uint64_t pointerId, float logicalX, float logicalY, uint64_t hostUs,
                                             bool isTouch, uint32_t code) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 27u));
    }
    if (IsDeviceLost()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost; pointer cancel rejected until RebindDevice", 27u));
    }
    if (m_impl->hudPressActive && (pointerId == 0u || m_impl->hudPressPointerId == pointerId)) {
        // Web may send a generic pointer-button Down and a typed touch Cancel. Route
        // cancellation to the same logical device that owns this HUD capture.
        if (pointerId == m_impl->hudPressPointerId) {
            isTouch = m_impl->hudPressIsTouch;
        }
        m_impl->CancelHudPress();
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        (void)m_impl->uiWindowStack.ProcessPointerCancel(static_cast<uint32_t>(pointerId), ++m_impl->uiRouteSeq);
    }
#endif
    m_impl->DiscardRolledBackInputCandidate();
    return m_impl->input.FeedPointerCancel(pointerId, logicalX, logicalY, hostUs, isTouch, code);
}

Result<void> Runtime2DApp::FeedPointerCancelHiLo(uint64_t pointerId, float logicalX, float logicalY, uint32_t hostUsHi,
                                                 uint32_t hostUsLo, bool isTouch, uint32_t code) noexcept {
    return FeedPointerCancel(pointerId, logicalX, logicalY, CombineHostUsHiLo(hostUsHi, hostUsLo), isTouch, code);
}

Result<bool> Runtime2DApp::ClickPointer(int32_t x, int32_t y, uint64_t sequence, uint64_t hostUs) noexcept {
    if (!IsInitialized()) {
        return Result<bool>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 28u));
    }
    if (IsDeviceLost()) {
        return Result<bool>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost; pointer click rejected until RebindDevice", 28u));
    }
    if (IsHostBlocked()) {
        return Result<bool>::Success(false);
    }
    const camera::HostToDesignResult mapped =
        m_impl->screenAdapter.HostToDesign(Vec2(static_cast<float>(x), static_cast<float>(y)));
    if (!mapped.IsInside()) {
        return Result<bool>::Success(false);
    }
    const int32_t dx = static_cast<int32_t>(floorf(mapped.designPos.x));
    const int32_t dy = static_cast<int32_t>(floorf(mapped.designPos.y));
    const uint64_t clickSeq = sequence != 0u ? sequence : ++m_impl->uiRouteSeq;
    if (clickSeq > m_impl->uiRouteSeq) {
        m_impl->uiRouteSeq = clickSeq;
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        Result<ui::UiInputRouteResult> route = m_impl->uiWindowStack.ProcessPointerClick(dx, dy, clickSeq);
        if (route.IsErr()) {
            return route.GetError();
        }
        if (route.Value().backdropClosedWindow && m_impl->uiWindowStackCtx.IsValid()) {
            (void)m_impl->uiSystem.UpdateContext(m_impl->uiWindowStackCtx, 0.0);
        }
        if (route.Value().blockedByModal || route.Value().consumed) {
            return Result<bool>::Success(route.Value().triggeredClick || route.Value().consumed);
        }
    }
#endif
    if (!IsPaused()) {
        (void)m_impl->input.FeedPointerButton(MouseLeft, true, static_cast<float>(x), static_cast<float>(y), 1u, hostUs);
        (void)m_impl->input.FeedPointerButton(MouseLeft, false, static_cast<float>(x), static_cast<float>(y), 1u,
                                              hostUs == 0u ? 0u : hostUs + 10u);
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiEnabled && m_impl->uiSystem.IsInitialized() && m_impl->uiCtx.IsValid()) {
        Result<bool> clicked = m_impl->uiSystem.ProcessPointerClick(m_impl->uiCtx, dx, dy, clickSeq);
        if (clicked.IsOk() && IsPaused()) {
            m_impl->DrainPausedHudActions();
        }
        return clicked;
    }
#else
    (void)clickSeq;
#endif
    return Result<bool>::Success(false);
}

Result<bool> Runtime2DApp::ProcessBackAction(uint64_t sequence) noexcept {
    if (!IsInitialized()) {
        return Result<bool>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 29u));
    }
    if (IsHostBlocked()) {
        return Result<bool>::Success(false);
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiWindowStack.IsInitialized() && m_impl->uiWindowStack.GetStackDepth() > 0u) {
        const uint64_t seq = sequence != 0u ? sequence : ++m_impl->uiRouteSeq;
        Result<ui::UiBackActionResult> res = m_impl->uiWindowStack.ProcessBackAction(seq);
        if (res.IsErr()) {
            return res.GetError();
        }
        if (res.Value().closedWindow && m_impl->uiWindowStackCtx.IsValid()) {
            (void)m_impl->uiSystem.UpdateContext(m_impl->uiWindowStackCtx, 0.0);
        }
        return Result<bool>::Success(res.Value().handled || res.Value().blockedByModal);
    }
#else
    (void)sequence;
#endif
    return Result<bool>::Success(false);
}

Result<void> Runtime2DApp::LoadLevel(uint32_t levelId, StringView sceneName) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 30u));
    }
    return m_impl->LoadLevelTransactional(levelId, sceneName);
}

Result<void> Runtime2DApp::Restart() noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 31u));
    }
    char sceneBuf[48]{};
    CopyUtf8(sceneBuf, sizeof(sceneBuf), StringView(m_impl->state.sceneName));
    return LoadLevel(m_impl->state.levelId, StringView(sceneBuf));
}

Result<void> Runtime2DApp::SetLocale(StringView localeTag) noexcept {
    return SetLocaleWithWindowOverrides(localeTag, {});
}

Result<void> Runtime2DApp::SetLocaleWithWindowOverrides(
    StringView localeTag, Span<const UiWindowLocaleReloadItem> windowOverrides) noexcept {
    if (!IsInitialized() || !m_impl->loc) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 32u));
    }
    Result<void> r = m_impl->SwitchLocaleTransactional(localeTag, windowOverrides);
    if (r.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.I18n"), StringView("rt.locale_switch_failed"),
                         r.GetError().message, r.GetError().code);
        return r;
    }
    CopyUtf8(m_impl->state.activeLocale, sizeof(m_impl->state.activeLocale), localeTag);
    (void)m_impl->RecomputeCanonicalHash();
    m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.I18n"), StringView("rt.locale_switch"), localeTag);
    return Result<void>::Success();
}

void Runtime2DApp::SetHudLocaleCandidateRmlOverride(StringView rmlUtf8) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl == nullptr) {
        return;
    }
    m_impl->hudCandidateRmlOverride.Clear();
    if (!rmlUtf8.IsEmpty() && m_impl->hudCandidateRmlOverride.Reserve(rmlUtf8.Size())) {
        for (size_t i = 0u; i < rmlUtf8.Size(); ++i) {
            (void)m_impl->hudCandidateRmlOverride.TryPushBack(rmlUtf8.Data()[i]);
        }
    }
#else
    (void)rmlUtf8;
#endif
}

void Runtime2DApp::SetHudLastFieldFaultForTest(bool enable) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl != nullptr) {
        m_impl->hudLastFieldFaultForTest = enable;
    }
#else
    (void)enable;
#endif
}

uint32_t Runtime2DApp::LastLocalePrepareBoundWrites() const noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    return m_impl != nullptr ? m_impl->lastLocalePrepareBoundWrites : 0u;
#else
    return 0u;
#endif
}

uint64_t Runtime2DApp::LocaleGeneration() const noexcept {
    return (m_impl != nullptr && m_impl->loc) ? m_impl->loc->Generation() : 0u;
}

uint64_t Runtime2DApp::HudLocaleAppliedGeneration() const noexcept {
    if (m_impl == nullptr) {
        return 0u;
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->hudLocaleConsumer) {
        return m_impl->hudLocaleConsumer->AppliedGeneration();
    }
#endif
    return m_impl->textOnlyLocaleConsumer.AppliedGeneration();
}

uint64_t Runtime2DApp::WindowStackLocaleAppliedGeneration() const noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl != nullptr && m_impl->windowStackLocaleConsumer) {
        return m_impl->windowStackLocaleConsumer->AppliedGeneration();
    }
#endif
    return 0u;
}

StringView Runtime2DApp::GetLocalizedText(StringView locKey) const noexcept {
    if (m_impl == nullptr || !m_impl->loc) {
        return StringView();
    }
    return m_impl->loc->Get(i18n::LocKey{locKey});
}

void Runtime2DApp::SetOverrideColorView(rhi::TextureViewHandle view) noexcept {
    if (m_impl != nullptr) {
        m_impl->overrideColorView = view;
    }
}

Result<void> Runtime2DApp::RenderFrame(rhi::TextureViewHandle overrideColorView) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 33u));
    }
    const rhi::TextureViewHandle target =
        overrideColorView.IsValid() ? overrideColorView : m_impl->overrideColorView;
    return m_impl->ExtractAndRender(target);
}

Result<void> Runtime2DApp::Resize(uint32_t width, uint32_t height, float dpr) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid Resize", 34u));
    }
    return UpdateSurface(width, height, dpr, m_impl->safeAreaInsets, m_impl->safeAreaPolicy, m_impl->scaleMode);
}

Result<void> Runtime2DApp::UpdateSurface(uint32_t width, uint32_t height, float dpr, camera::SafeAreaInsets safeArea,
                                         camera::SafeAreaPolicy policy, camera::ScaleMode scaleMode) noexcept {
    if (!IsInitialized() || width == 0u || height == 0u || !isfinite(dpr) || dpr <= 0.0f) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid UpdateSurface", 34u));
    }
    // P1-01 / C11-01: Rebuild renderer target and commit ScreenAdapter + Camera2D atomically
    // BEFORE publishing new surface dimensions/safe-area/UI context sizes; rollback cleanly on any failure.
    const uint32_t prevWidth = m_impl->width;
    const uint32_t prevHeight = m_impl->height;
    const float prevDpr = m_impl->dpr;
    const camera::SafeAreaInsets prevSafeArea = m_impl->safeAreaInsets;
    const camera::SafeAreaPolicy prevPolicy = m_impl->safeAreaPolicy;
    const camera::ScaleMode prevScaleMode = m_impl->scaleMode;
    const bool dimsChanged = (width != prevWidth || height != prevHeight);

    Result<void> r = Result<void>::Success();
    if (dimsChanged) {
        r = m_impl->renderer.Resize(width, height);
        if (r.IsErr()) {
            return r;
        }
    }

    m_impl->width = width;
    m_impl->height = height;
    m_impl->dpr = dpr;
    m_impl->safeAreaInsets = safeArea;
    m_impl->safeAreaPolicy = policy;
    m_impl->scaleMode = scaleMode;
    r = m_impl->ConfigureScreenAdapter();
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (r.IsOk() && m_impl->uiEnabled && m_impl->uiSystem.IsInitialized()) {
        if (m_impl->uiCtx.IsValid()) {
            r = m_impl->uiSystem.ResizeContext(m_impl->uiCtx, static_cast<int32_t>(width), static_cast<int32_t>(height),
                                               m_impl->dpr);
            if (r.IsOk()) {
                r = m_impl->uiSystem.UpdateContext(m_impl->uiCtx, 0.0);
            }
        }
        if (r.IsOk() && m_impl->uiWindowStackCtx.IsValid()) {
            r = m_impl->uiSystem.ResizeContext(m_impl->uiWindowStackCtx, static_cast<int32_t>(width),
                                               static_cast<int32_t>(height), m_impl->dpr);
            if (r.IsOk()) {
                r = m_impl->uiSystem.UpdateContext(m_impl->uiWindowStackCtx, 0.0);
            }
        }
    }
#endif
    if (r.IsErr()) {
        m_impl->width = prevWidth;
        m_impl->height = prevHeight;
        m_impl->dpr = prevDpr;
        m_impl->safeAreaInsets = prevSafeArea;
        m_impl->safeAreaPolicy = prevPolicy;
        m_impl->scaleMode = prevScaleMode;
        if (dimsChanged) {
            (void)m_impl->renderer.Resize(prevWidth, prevHeight);
        }
        (void)m_impl->ConfigureScreenAdapter();
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (m_impl->uiEnabled && m_impl->uiSystem.IsInitialized()) {
            if (m_impl->uiCtx.IsValid()) {
                (void)m_impl->uiSystem.ResizeContext(m_impl->uiCtx, static_cast<int32_t>(prevWidth),
                                                     static_cast<int32_t>(prevHeight), prevDpr);
                (void)m_impl->uiSystem.UpdateContext(m_impl->uiCtx, 0.0);
            }
            if (m_impl->uiWindowStackCtx.IsValid()) {
                (void)m_impl->uiSystem.ResizeContext(m_impl->uiWindowStackCtx, static_cast<int32_t>(prevWidth),
                                                     static_cast<int32_t>(prevHeight), prevDpr);
                (void)m_impl->uiSystem.UpdateContext(m_impl->uiWindowStackCtx, 0.0);
            }
        }
#endif
        return r;
    }

    // C05 / C11 / C13 / C14 / C16: bump surface generation and cancel stale presses/captures on surface change.
    if (m_impl->hostServices) {
        (void)m_impl->hostServices->lifecycle.OnSurfaceChanged(nullptr);
    }
    m_impl->CancelHudPress();
    if (m_impl->input.IsInitialized()) {
        (void)m_impl->input.CancelAllCaptures(false);
    }
    if (m_impl->loc) {
        m_impl->loc->NotifyLayoutRotation();
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiWindowStack.IsInitialized()) {
        m_impl->uiWindowStack.OnSurfaceChanged(m_impl->screenAdapter.MetricsRevision());
    }
#endif
    m_impl->visibilityReadyForFrame = false;
    return Result<void>::Success();
}

Result<void> Runtime2DApp::SetSafeAreaInsets(camera::SafeAreaInsets safeArea) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 34u));
    }
    return UpdateSurface(m_impl->width, m_impl->height, m_impl->dpr, safeArea, m_impl->safeAreaPolicy,
                         m_impl->scaleMode);
}

uint64_t Runtime2DApp::SurfaceVersion() const noexcept {
    return m_impl != nullptr ? m_impl->screenAdapter.MetricsRevision() : 0u;
}

camera::ScreenLayout Runtime2DApp::CurrentScreenLayout() const noexcept {
    return m_impl != nullptr ? m_impl->screenAdapter.Layout() : camera::ScreenLayout{};
}

Result<Vec2> Runtime2DApp::ScreenToWorld(Vec2 hostLogicalPos, camera::CameraSample sample) const noexcept {
    if (!IsInitialized()) {
        return Result<Vec2>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 34u));
    }
    Result<camera::SnapshotToken> tok = m_impl->camera.GetSnapshotToken(kPrimaryViewportId);
    if (tok.IsErr()) {
        return tok.GetError();
    }
    return m_impl->camera.ScreenToWorld2D(tok.Value(), hostLogicalPos, sample);
}

Result<Vec2> Runtime2DApp::HostToUiDesign(Vec2 hostLogicalPos) const noexcept {
    if (!IsInitialized()) {
        return Result<Vec2>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 34u));
    }
    const camera::HostToDesignResult mapped = m_impl->screenAdapter.HostToDesign(hostLogicalPos);
    if (!mapped.IsInside()) {
        return Result<Vec2>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "host point outside viewport", 34u));
    }
    return Result<Vec2>::Success(mapped.designPos);
}

void Runtime2DApp::RequestReadback() noexcept {
    if (m_impl != nullptr) {
        m_impl->renderer.RequestReadback();
    }
}

Result<void> Runtime2DApp::ReadbackRGBA8(Span<uint8_t> outRgba) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 35u));
    }
    Result<void> r = m_impl->renderer.ReadbackRGBA8(outRgba);
    m_impl->lastRenderStats.waitIdleCalls = m_impl->renderer.WaitIdleCallCount();
    m_impl->lastRenderStats.readbackCount = m_impl->renderer.ReadbackCount();
    return r;
}

Result<bool> Runtime2DApp::ConsumePendingReadback(Span<uint8_t> outRgba) noexcept {
    if (!IsInitialized()) {
        return Result<bool>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 36u));
    }
    Result<bool> r = m_impl->renderer.ConsumePendingReadback(outRgba);
    m_impl->lastRenderStats.waitIdleCalls = m_impl->renderer.WaitIdleCallCount();
    m_impl->lastRenderStats.readbackCount = m_impl->renderer.ReadbackCount();
    return r;
}

Result<void> Runtime2DApp::LoadExternalSpriteTexture(const char* pngPath) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 37u));
    }
    Result<void> r = m_impl->renderer.LoadExternalSpriteTexture(pngPath);
    if (r.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Texture"), StringView("rt.tex_load_failed"),
                         r.GetError().message, r.GetError().code);
    } else {
        m_impl->RefreshLoadedVfxOutputHandles();
        m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Texture"), StringView("rt.tex_loaded"),
                         pngPath != nullptr ? StringView(pngPath) : StringView(""));
    }
    return r;
}

Result<void> Runtime2DApp::LoadExternalSpriteTextureFromPngBytes(Span<const uint8_t> pngBytes) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 38u));
    }
    Result<void> r = m_impl->renderer.LoadExternalSpriteTextureFromPngBytes(pngBytes);
    if (r.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Texture"), StringView("rt.tex_load_failed"),
                         r.GetError().message, r.GetError().code);
    } else {
        m_impl->RefreshLoadedVfxOutputHandles();
        m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Texture"), StringView("rt.tex_loaded"),
                         StringView("memory_png"));
    }
    return r;
}

Result<void> Runtime2DApp::LoadExternalSpriteTextureRGBA8(uint32_t width, uint32_t height,
                                                          Span<const uint8_t> rgbaPixels) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 39u));
    }
    Result<void> r = m_impl->renderer.LoadExternalSpriteTextureRGBA8(width, height, rgbaPixels);
    if (r.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Texture"), StringView("rt.tex_load_failed"),
                         r.GetError().message, r.GetError().code);
    } else {
        m_impl->RefreshLoadedVfxOutputHandles();
        m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Texture"), StringView("rt.tex_loaded"),
                         StringView("rgba8"));
    }
    return r;
}

Result<void> Runtime2DApp::LoadCookedSpriteBundle(StringView manifestJson, uint64_t rootGuid,
                                                  Span<const CookedArtifactBlob> blobs) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 39u));
    }
    Result<void> r = m_impl->renderer.LoadCookedSpriteBundle(manifestJson, rootGuid, blobs);
    if (r.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Asset"), StringView("rt.cooked_load_failed"),
                         r.GetError().message, r.GetError().code);
    } else {
        m_impl->RefreshLoadedVfxOutputHandles();
        m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Asset"), StringView("rt.cooked_loaded"),
                         StringView("cooked_bundle"));
    }
    return r;
}

Result<StagedSpriteUploadTicket> Runtime2DApp::StageExternalSpriteUploadRGBA8(
    uint32_t width, uint32_t height, Span<const uint8_t> rgbaPixels) noexcept {
    if (!IsInitialized()) {
        return Result<StagedSpriteUploadTicket>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 39u));
    }
    return m_impl->renderer.StageExternalSpriteUploadRGBA8(width, height, rgbaPixels);
}

Result<void> Runtime2DApp::FinishStagedSpriteUpload(StagedSpriteUploadTicket ticket) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 39u));
    }
    Result<void> r = m_impl->renderer.FinishStagedSpriteUpload(ticket);
    if (r.IsOk()) {
        m_impl->RefreshLoadedVfxOutputHandles();
    }
    return r;
}

void Runtime2DApp::AcquireSpriteReaderLease() noexcept {
    if (IsInitialized()) {
        m_impl->renderer.AcquireSpriteReaderLease();
    }
}

void Runtime2DApp::ReleaseSpriteReaderLease() noexcept {
    if (IsInitialized()) {
        m_impl->renderer.ReleaseSpriteReaderLease();
    }
}

void Runtime2DApp::ReclaimRetiredTextures() noexcept {
    if (IsInitialized()) {
        m_impl->renderer.ReclaimRetiredTextures();
    }
}

AssetTextureStateInfo Runtime2DApp::AssetTextureState() const noexcept {
    return IsInitialized() ? m_impl->renderer.AssetTextureState() : AssetTextureStateInfo{};
}

Result<void> Runtime2DApp::LoadShaderWarmupManifest(StringView manifestJson, Span<const StringView> requiredVariantKeys,
                                                    Span<const uint8_t> projectBundleBytes,
                                                    bool rejectStaleDiskCache) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 40u));
    }
    Result<void> r = m_impl->renderer.LoadShaderWarmupManifest(manifestJson, requiredVariantKeys, projectBundleBytes,
                                                               rejectStaleDiskCache);
    if (r.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Shader"), StringView("rt.warmup_rejected"),
                         r.GetError().message, r.GetError().code);
    } else {
        m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Shader"), StringView("rt.warmup_loaded"),
                         StringView("warmup_manifest"));
    }
    return r;
}

ShaderWarmupStats Runtime2DApp::LastShaderWarmupStats() const noexcept {
    return IsInitialized() ? m_impl->renderer.LastShaderWarmupStats() : ShaderWarmupStats{};
}

Result<void> Runtime2DApp::LoadVfxEmitterJson(StringView emitterJsonUtf8) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 42u));
    }
    vfx::VfxLoadOptions opts{};
    opts.tier = vfx::VfxQualityTier::High;
    opts.resolver.userData = &m_impl->renderer;
    opts.resolver.resolveTexture = &ResolveRuntimeVfxTexture;
    opts.resolver.resolveSampler = &ResolveRuntimeVfxSampler;
    opts.resolver.resolvePipeline = &ResolveRuntimeVfxPipeline;

    Result<vfx::LoadedEmitterAsset> parsed = vfx::LoadEmitterFromJson(emitterJsonUtf8, opts);
    if (parsed.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Vfx"), StringView("rt.vfx_json_failed"),
                         parsed.GetError().message, parsed.GetError().code);
        return parsed.GetError();
    }
    // C18-01 transactional replacement: prefer in-place ReplaceEmitter (invalidates old handle on success,
    // preserves old emitter intact on any failure).
    if (m_impl->vfxHandle.IsValid() && m_impl->vfxSystem.IsAlive(m_impl->vfxHandle)) {
        Result<vfx::EffectInstanceHandle> rep =
            m_impl->vfxSystem.ReplaceEmitter(m_impl->vfxHandle, parsed.Value().compiled);
        if (rep.IsErr()) {
            m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Vfx"), StringView("rt.vfx_replace_failed"),
                             rep.GetError().message, rep.GetError().code);
            return rep.GetError();
        }
        m_impl->loadedVfxEmitter = parsed.Value();
        m_impl->hasLoadedVfxEmitter = true;
        m_impl->hasLoadedVfxEffect = false;
        m_impl->loadedVfxEffect = vfx::LoadedEffectAsset{};
        m_impl->vfxHandle = rep.Value();
        m_impl->vfxQuadOut.Reset();
        m_impl->vfxTrailOut.Reset();
        m_impl->state.vfxStepCount = 0u;
        (void)m_impl->StageAndCommitVfxOutputSet(++m_impl->vfxOutputGeneration, false);
    } else {
        const Vec2 vfxAnchor = m_impl->ResolveVfxAnchorForDriver(m_impl->state);
        vfx::EffectInstanceHandle candidateVfx{};
        Result<void> r =
            m_impl->SpawnCandidateVfx(m_impl->activeWorldKey, vfxAnchor.x, vfxAnchor.y, candidateVfx,
                                      &parsed.Value().compiled);
        if (r.IsErr()) {
            return r;
        }
        m_impl->loadedVfxEmitter = parsed.Value();
        m_impl->hasLoadedVfxEmitter = true;
        m_impl->hasLoadedVfxEffect = false;
        m_impl->loadedVfxEffect = vfx::LoadedEffectAsset{};
        m_impl->CommitCandidateVfx(m_impl->activeWorldKey, candidateVfx, 0u);
    }
    (void)m_impl->RecomputeCanonicalHash();
    m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Vfx"), StringView("rt.vfx_json_loaded"),
                     m_impl->loadedVfxEmitter.name.View());
    return Result<void>::Success();
}

Result<void> Runtime2DApp::LoadVfxEffectJson(StringView effectJsonUtf8, uint32_t qualityTier) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 42u));
    }
    if (qualityTier >= static_cast<uint32_t>(vfx::VfxQualityTier::Count)) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid VFX quality tier", 42u));
    }
    vfx::VfxLoadOptions opts{};
    opts.tier = static_cast<vfx::VfxQualityTier>(qualityTier);
    opts.resolver.userData = &m_impl->renderer;
    opts.resolver.resolveTexture = &ResolveRuntimeVfxTexture;
    opts.resolver.resolveSampler = &ResolveRuntimeVfxSampler;
    opts.resolver.resolvePipeline = &ResolveRuntimeVfxPipeline;

    Result<vfx::LoadedEffectAsset> parsed = vfx::LoadEffectFromJson(effectJsonUtf8, m_impl->allocator, opts);
    if (parsed.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Vfx"), StringView("rt.vfx_effect_json_failed"),
                         parsed.GetError().message, parsed.GetError().code);
        return parsed.GetError();
    }

    const Vec2 vfxAnchor = m_impl->ResolveVfxAnchorForDriver(m_impl->state);
    const uint64_t worldKey = m_impl->activeWorldKey != 0u ? m_impl->activeWorldKey : 1u;
    Result<vfx::EffectInstanceHandle> spawned =
        m_impl->vfxSystem.SpawnEffect(parsed.Value().Compiled(), worldKey, vfx::Vec3(vfxAnchor.x, vfxAnchor.y, 0.0f));
    if (spawned.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Vfx"), StringView("rt.vfx_effect_spawn_failed"),
                         spawned.GetError().message, spawned.GetError().code);
        return spawned.GetError();
    }

    m_impl->loadedVfxEffect = std::move(parsed.Value());
    m_impl->hasLoadedVfxEffect = true;
    m_impl->hasLoadedVfxEmitter = false;
    m_impl->loadedVfxEmitter = vfx::LoadedEmitterAsset{};
    m_impl->CommitCandidateVfx(worldKey, spawned.Value(), 0u);
    (void)m_impl->RecomputeCanonicalHash();
    m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Vfx"), StringView("rt.vfx_effect_json_loaded"),
                     m_impl->loadedVfxEffect.Name());
    return Result<void>::Success();
}

uint64_t Runtime2DApp::ActiveVfxEmitterHash() const noexcept {
    if (m_impl == nullptr) {
        return 0u;
    }
    if (m_impl->hasLoadedVfxEffect && m_impl->loadedVfxEffect.IsValid()) {
        return m_impl->loadedVfxEffect.DataHash();
    }
    if (m_impl->hasLoadedVfxEmitter && m_impl->loadedVfxEmitter.IsValid()) {
        return m_impl->loadedVfxEmitter.dataHash;
    }
    return 0u;
}

StringView Runtime2DApp::ActiveVfxEmitterName() const noexcept {
    if (m_impl == nullptr) {
        return StringView();
    }
    if (m_impl->hasLoadedVfxEffect && m_impl->loadedVfxEffect.IsValid()) {
        return m_impl->loadedVfxEffect.Name();
    }
    if (m_impl->hasLoadedVfxEmitter && m_impl->loadedVfxEmitter.IsValid()) {
        return m_impl->loadedVfxEmitter.name.View();
    }
    return StringView();
}

VfxRenderStats Runtime2DApp::LastVfxRenderStats() const noexcept {
    if (m_impl == nullptr) {
        return VfxRenderStats{};
    }
    VfxRenderStats out = m_impl->lastVfxRenderStats;
    out.outputState = static_cast<VfxOutputState>(static_cast<uint8_t>(m_impl->vfxOutputSet.State()));
    out.activeDeviceGeneration = m_impl->vfxOutputSet.ActiveDeviceGeneration();
    out.bindingCount = static_cast<uint32_t>(m_impl->vfxOutputSet.ActiveBindings().Size());
    return out;
}

Result<void> Runtime2DApp::SetActiveVfxPositionForTest(float x, float y) noexcept {
    if (!IsInitialized() || !m_impl->vfxHandle.IsValid()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "no active VFX instance", 42u));
    }
    m_impl->vfxPositionOverrideActive = true;
    m_impl->vfxPositionOverride = Vec2(x, y);
    return m_impl->vfxSystem.SetEffectTransform(m_impl->vfxHandle, vfx::Vec3(x, y, 0.0f));
}

#if NOVA_RUNTIME2D_HAS_UI && !defined(NOVA_SHIPPING)
Result<uint64_t> BeginWindowForTest(Runtime2DApp& app, StringView id, StringView rml) noexcept {
    ui::UiWindowDesc desc{};
    desc.windowId = id;
    desc.rmlContent = rml;
    desc.isInlineRml = true;
    desc.mode = ui::UiWindowMode::Modal;
    auto result = app.m_impl->BeginWorldWindow(desc, true);
    if (result.IsErr()) {
        return result.GetError();
    }
    return Result<uint64_t>::Success(result.Value().requestSeq);
}

Result<void> CompleteWindowForTest(Runtime2DApp& app, uint64_t sequence) noexcept {
    for (const auto& ticket : app.m_impl->preparingWindows) {
        if (ticket.requestSeq == sequence) {
            auto result = app.m_impl->uiWindowStack.CompletePushWindow(ticket);
            if (result.IsErr()) {
                return result.GetError();
            }
            return Result<void>::Success();
        }
    }
    return MakeRuntimeError(ErrorCode::StaleLease, "window request superseded");
}

bool WindowPreparingForTest(Runtime2DApp& app, StringView id) noexcept {
    return app.m_impl->uiWindowStack.GetWindowState(id) == ui::UiWindowState::Preparing;
}
#endif

Result<void> Runtime2DApp::PushUiWindow(const UiWindowRequest& request) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 43u));
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (!m_impl->uiEnabled || !m_impl->uiWindowStack.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 44u));
    }
    ui::UiWindowDesc desc{};
    desc.windowId = request.windowId;
    desc.mode = static_cast<ui::UiWindowMode>(static_cast<uint8_t>(request.mode));
    desc.rmlContent = request.rmlContent;
    desc.isInlineRml = true;
    if (!request.styleContent.IsEmpty()) {
        desc.stylePathOrContent = request.styleContent;
        desc.applyInitialStyle = true;
        desc.isInlineStyle = true;
    }
    desc.defaultFocusElementId = request.defaultFocusElementId;
    desc.backdropElementId = request.backdropElementId;
    desc.handleBackAction = request.handleBackAction;
    desc.closeOnBackdropClick = request.closeOnBackdropClick;
    desc.requiredHitElementIds = request.requiredHitElementIds;

    auto prepared = m_impl->BeginWorldWindow(desc, false);
    if (prepared.IsErr()) {
        return prepared.GetError();
    }
    auto pushed = m_impl->uiWindowStack.CompletePushWindow(prepared.Value());
    if (pushed.IsErr()) {
        return pushed.GetError();
    }
    m_impl->CancelHudPress();
    if (m_impl->uiWindowStackCtx.IsValid()) {
        (void)m_impl->uiSystem.UpdateContext(m_impl->uiWindowStackCtx, 0.0);
    }
    return Result<void>::Success();
#else
    (void)request;
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "UI disabled at build time", 45u));
#endif
}

Result<void> Runtime2DApp::PushUiWindow(StringView windowId, StringView rmlContent, UiLayerMode mode,
                                        StringView styleContent) noexcept {
    UiWindowRequest req{};
    req.windowId = windowId;
    req.mode = mode;
    req.rmlContent = rmlContent;
    req.styleContent = styleContent;
    return PushUiWindow(req);
}

Result<void> Runtime2DApp::PopUiWindow() noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 46u));
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (!m_impl->uiEnabled || !m_impl->uiWindowStack.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 47u));
    }
    Result<void> r = m_impl->uiWindowStack.PopWindow();
    if (r.IsOk()) {
        m_impl->CancelHudPress();
        if (m_impl->uiWindowStackCtx.IsValid()) {
            (void)m_impl->uiSystem.UpdateContext(m_impl->uiWindowStackCtx, 0.0);
        }
    }
    return r;
#else
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "UI disabled at build time", 48u));
#endif
}

Result<void> Runtime2DApp::CloseUiWindow(StringView windowId) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 49u));
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (!m_impl->uiEnabled || !m_impl->uiWindowStack.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 50u));
    }
    Result<void> r = m_impl->uiWindowStack.CloseWindow(windowId);
    if (r.IsOk()) {
        m_impl->CancelHudPress();
        if (m_impl->uiWindowStackCtx.IsValid()) {
            (void)m_impl->uiSystem.UpdateContext(m_impl->uiWindowStackCtx, 0.0);
        }
    }
    return r;
#else
    (void)windowId;
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "UI disabled at build time", 51u));
#endif
}

uint32_t Runtime2DApp::UiWindowStackDepth() const noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl != nullptr && m_impl->uiWindowStack.IsInitialized()) {
        return m_impl->uiWindowStack.GetStackDepth();
    }
#endif
    return 0u;
}

bool Runtime2DApp::HasActiveModalUiWindow() const noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl != nullptr && m_impl->uiWindowStack.IsInitialized()) {
        return m_impl->uiWindowStack.HasActiveModalBarrier();
    }
#endif
    return false;
}

StringView Runtime2DApp::TopUiWindowId() const noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl != nullptr && m_impl->uiWindowStack.IsInitialized()) {
        return m_impl->uiWindowStack.GetTopWindowId();
    }
#endif
    return StringView();
}

uint32_t Runtime2DApp::WorkerThreadCount() const noexcept {
    return (m_impl != nullptr && m_impl->kernel) ? static_cast<uint32_t>(m_impl->kernel->Jobs().Workers()) : 0u;
}

Result<uint64_t> Runtime2DApp::RunWorkerJobPass(uint32_t itemCount) noexcept {
    if (!IsInitialized()) {
        return Result<uint64_t>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 40u));
    }
    const uint32_t grain = itemCount >= 8u ? (itemCount / 8u) : 1u;
    return m_impl->ExecuteDeterministicJobBatch(itemCount, grain);
}

Result<uint64_t> Runtime2DApp::RunWorkerJobPassWithGrain(uint32_t itemCount, uint32_t grain) noexcept {
    if (!IsInitialized()) {
        return Result<uint64_t>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 40u));
    }
    return m_impl->ExecuteDeterministicJobBatch(itemCount, grain);
}

void Runtime2DApp::SetVisibilityJobGrain(uint32_t grain) noexcept {
    if (m_impl != nullptr && grain > 0u && grain <= kMaxActors) {
        m_impl->visibilityJobGrain = grain;
    }
}

uint32_t Runtime2DApp::VisibilityJobGrain() const noexcept {
    return m_impl != nullptr ? m_impl->visibilityJobGrain : kMaxActors;
}

Result<RuntimeWorldTicket> Runtime2DApp::BeginWorldJobTicket() noexcept {
    if (!IsInitialized() || !m_impl->worldManager || m_impl->activeWorldKey == 0u) {
        return Result<RuntimeWorldTicket>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 41u));
    }
    Result<WorldTicket> wt = m_impl->worldManager->BeginWorldRequest(m_impl->activeWorldKey, m_impl->worldDataVersion);
    if (wt.IsErr()) {
        return wt.GetError();
    }
    const WorldTicket& t = wt.Value();
    return Result<RuntimeWorldTicket>::Success(RuntimeWorldTicket{t.session, t.world, t.request, t.version});
}

Result<void> Runtime2DApp::CompleteWorldJobTicket(const RuntimeWorldTicket& ticket) noexcept {
    if (!IsInitialized() || !m_impl->worldManager) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 41u));
    }
    const WorldTicket wt{ticket.session, ticket.worldKey, ticket.request, ticket.version};
    return m_impl->worldManager->ConsumeWorldTicket(wt);
}

uint64_t Runtime2DApp::ActiveWorldKey() const noexcept {
    return m_impl != nullptr ? m_impl->activeWorldKey : 0u;
}

Result<void> Runtime2DApp::ExecuteStepBoundaryReload(const StepBoundaryReloadOps& ops) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 90u));
    }
    if (m_impl->worldQuarantined) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "cannot reload while world is quarantined", 90u));
    }
    if (m_impl->stepActive) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "reload must execute at a fixed-step boundary", 91u));
    }
    if (ops.publish == nullptr) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "StepBoundaryReloadOps::publish is required", 92u));
    }

    // Step 1: Capture baseline and pre-reload script backup BEFORE touching candidate/live dispatch.
    const uint64_t baseline =
        (m_impl->activeWorldKey * UINT64_C(0x9E3779B97F4A7C15)) ^ (m_impl->state.simTick << 16u) ^
        m_impl->worldDataVersion;

    ScriptFieldKV prevScriptFields[kMaxScriptFields]{};
    uint32_t prevScriptFieldCount = 0u;
    bool hasScriptBackup = false;
    if (ops.syncScriptFieldsAfterPublish && m_impl->scriptHost != nullptr &&
        m_impl->scriptHost->CurrentVersion() > 0u) {
        Result<void> exp = m_impl->scriptHost->ExportState(
            Span<ScriptFieldKV>(prevScriptFields, kMaxScriptFields), prevScriptFieldCount);
        if (exp.IsErr()) {
            return exp;
        }
        hasScriptBackup = true;
    }

    // Step 2: Prepare isolated candidate (old active image/context remains intact).
    if (ops.prepare != nullptr) {
        Result<void> pr = ops.prepare(ops.context, baseline);
        if (pr.IsErr()) {
            return pr;
        }
    }

    auto abortCandidate = [&]() noexcept {
        if (ops.abort != nullptr) {
            ops.abort(ops.context);
        }
    };

    // Step 3 (C21-01 order): Stop old dispatch -> Drain in-flight work/leases -> Re-verify baseline & validate.
    if (ops.stop != nullptr) {
        Result<void> sr = ops.stop(ops.context);
        if (sr.IsErr()) {
            abortCandidate();
            return sr;
        }
    }

    if (m_impl->kernel && m_impl->kernel->Jobs().Busy()) {
        Result<void> jr = m_impl->kernel->Jobs().CancelAndDrain();
        if (jr.IsErr()) {
            abortCandidate();
            return jr;
        }
    }

    if (ops.drain != nullptr) {
        Result<void> dr = ops.drain(ops.context);
        if (dr.IsErr()) {
            abortCandidate();
            return dr;
        }
    }

    const uint64_t currentBaseline =
        (m_impl->activeWorldKey * UINT64_C(0x9E3779B97F4A7C15)) ^ (m_impl->state.simTick << 16u) ^
        m_impl->worldDataVersion;
    if (currentBaseline != baseline) {
        abortCandidate();
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::VersionMismatch, "world baseline changed before reload publish", 93u));
    }

    if (ops.validate != nullptr) {
        Result<void> vr = ops.validate(ops.context);
        if (vr.IsErr()) {
            abortCandidate();
            return vr;
        }
    }

    // Step 4: Step-boundary zero-allocation Publish (unique commit point).
    Result<void> pub = ops.publish(ops.context, currentBaseline);
    if (pub.IsErr()) {
        abortCandidate();
        return pub;
    }

    // Step 5: Sync published script version & fields (never swallow post-publish ExportState error).
    if (ops.syncScriptFieldsAfterPublish && m_impl->scriptHost != nullptr &&
        m_impl->scriptHost->CurrentVersion() > 0u) {
        ScriptFieldKV nextFields[kMaxScriptFields]{};
        uint32_t nextCount = 0u;
        Result<void> postExp =
            m_impl->scriptHost->ExportState(Span<ScriptFieldKV>(nextFields, kMaxScriptFields), nextCount);
        if (postExp.IsErr()) {
            if (hasScriptBackup) {
                Result<void> restore = m_impl->scriptHost->ImportState(
                    Span<const ScriptFieldKV>(prevScriptFields, prevScriptFieldCount));
                if (restore.IsErr()) {
                    m_impl->EnterWorldQuarantine(postExp.GetError(), restore.GetError());
                }
            }
            return postExp;
        }
        m_impl->state.scriptVersion = m_impl->scriptHost->CurrentVersion();
        m_impl->state.scriptFieldCount = nextCount;
        for (uint32_t i = 0u; i < nextCount && i < kMaxScriptFields; ++i) {
            m_impl->state.scriptFields[i] = nextFields[i];
        }
    }
    (void)m_impl->RecomputeCanonicalHash();

    // Step 6 (C21-01 order): Post-commit Cleanup is separate from Publish and NEVER replays Publish.
    if (ops.cleanup != nullptr) {
        Result<void> cl = ops.cleanup(ops.context);
        if (cl.IsErr()) {
            m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Reload"),
                             StringView("rt.reload_cleanup_deferred"), cl.GetError().message, cl.GetError().code);
            return cl;
        }
    }
    return Result<void>::Success();
}

FixedStepFrameReport Runtime2DApp::LastFrameReport() const noexcept {
    return m_impl != nullptr ? m_impl->lastFrameReport : FixedStepFrameReport{};
}

bool Runtime2DApp::IsWorldQuarantined() const noexcept {
    return m_impl != nullptr && m_impl->worldQuarantined;
}

Error Runtime2DApp::LastRecoveryError() const noexcept {
    return m_impl != nullptr ? m_impl->recoveryError : Error{};
}

uint64_t Runtime2DApp::CommittedStepCount() const noexcept {
    return m_impl != nullptr ? m_impl->committedStepCount : 0u;
}

uint64_t Runtime2DApp::RolledBackStepCount() const noexcept {
    return m_impl != nullptr ? m_impl->rolledBackStepCount : 0u;
}

bool Runtime2DApp::CopyMemorySnapshot(TrackedMemorySnapshot& out) const noexcept {
    if (m_impl == nullptr) {
        return false;
    }
    m_impl->memSession.CopySnapshot(out);
    return true;
}

bool Runtime2DApp::DrainRetainedMemory() noexcept {
    if (m_impl != nullptr) {
        const bool drained = m_impl->memSession.DrainRetained();
        if (drained && m_impl->subsystemsShutDown) {
            Shutdown();
            return m_impl == nullptr && m_retainedImplStorage == nullptr;
        }
        return drained;
    }
    if (m_retainedImplStorage != nullptr) {
        Shutdown();
        return m_retainedImplStorage == nullptr;
    }
    return true;
}

bool Runtime2DApp::HasRetainedMemory() const noexcept {
    if (m_retainedImplStorage != nullptr) {
        return true;
    }
    if (m_impl != nullptr) {
        m_impl->memSession.CopySnapshot(m_impl->memSnapScratch);
        return m_impl->memSnapScratch.retained > 0u;
    }
    return false;
}

SimulationMode Runtime2DApp::ActiveSimulationMode() const noexcept {
    return m_impl != nullptr ? m_impl->simulationMode : SimulationMode::DefaultSandbox;
}

ResolvedDriverBinding Runtime2DApp::ActiveDriverBinding() const noexcept {
    if (m_impl == nullptr) {
        ResolvedDriverBinding none{};
        none.status = DriverSelectionStatus::UndeclaredSimulationMode;
        none.declaredMode = SimulationMode::Unspecified;
        none.effectiveMode = SimulationMode::Unspecified;
        none.driverKind = ResolvedDriverKind::None;
        none.simulationOwnership = SimulationOwnership::None;
        return none;
    }
    return m_impl->driverBinding;
}

Span<const ActorVisibilityResult> Runtime2DApp::LastActorVisibility() const noexcept {
    if (m_impl == nullptr || m_impl->actorVisibilityCount == 0u) {
        return Span<const ActorVisibilityResult>{};
    }
    return Span<const ActorVisibilityResult>(m_impl->actorVisibility, m_impl->actorVisibilityCount);
}

Span<const ActorVisibilityResult> Runtime2DApp::LastVisualActorVisibility() const noexcept {
    if (m_impl == nullptr || m_impl->visualVisibilityCount == 0u) {
        return Span<const ActorVisibilityResult>{};
    }
    return Span<const ActorVisibilityResult>(m_impl->visualVisibility, m_impl->visualVisibilityCount);
}

VisibilityPassStats Runtime2DApp::LastFixedStepVisibilityStats() const noexcept {
    return m_impl != nullptr ? m_impl->fixedVisibilityStats : VisibilityPassStats{};
}

VisibilityPassStats Runtime2DApp::LastVisualVisibilityStats() const noexcept {
    return m_impl != nullptr ? m_impl->visualVisibilityStats : VisibilityPassStats{};
}

ExtractedFrameSnapshotInfo Runtime2DApp::LastExtractedSnapshot() const noexcept {
    return m_impl != nullptr ? m_impl->lastExtractedSnapshot : ExtractedFrameSnapshotInfo{};
}

RenderStageCostStats Runtime2DApp::LastRenderStageCostStats() const noexcept {
    return m_impl != nullptr ? m_impl->lastRenderStageCostStats : RenderStageCostStats{};
}

RenderGraphTelemetry Runtime2DApp::LastRenderGraphTelemetry() const noexcept {
    return IsInitialized() ? m_impl->renderer.LastRenderGraphTelemetry() : RenderGraphTelemetry{};
}

uint32_t Runtime2DApp::ActiveDeviceGeneration() const noexcept {
    return IsInitialized() ? m_impl->renderer.DeviceGeneration() : 0u;
}

void Runtime2DApp::SetRenderGraphFaultModeForTest(RenderGraphFaultMode mode) noexcept {
    if (IsInitialized()) {
        m_impl->renderer.SetRenderGraphFaultMode(mode);
    }
}

void Runtime2DApp::SetExtractFaultForTest(bool failNextExtract) noexcept {
    if (m_impl != nullptr) {
        m_impl->failNextExtractForTest = failNextExtract;
    }
}

void Runtime2DApp::SetVfxRebuildFaultForTest(bool failNextRebuild) noexcept {
    if (m_impl != nullptr) {
        m_impl->failNextVfxRebuildForTest = failNextRebuild;
    }
}

StringView Runtime2DApp::LastError() const noexcept {
    if (m_impl == nullptr || m_impl->lastFatalError[0] == '\0') {
        return StringView();
    }
    return StringView(m_impl->lastFatalError);
}

void Runtime2DApp::ClearLastError() noexcept {
    if (m_impl != nullptr) {
        m_impl->hasStepError = false;
        m_impl->hasRenderError = false;
        m_impl->lastStepError = Error{};
        m_impl->lastFatalError[0] = '\0';
    }
}

WorldSnapshotData Runtime2DApp::ExportWorldSnapshot() const noexcept {
    if (m_impl == nullptr || m_impl->worldQuarantined) {
        return WorldSnapshotData{};
    }
    WorldSnapshotData snap = m_impl->state;
    if (m_impl->scriptHost != nullptr && m_impl->scriptHost->CurrentVersion() > 0u) {
        ScriptFieldKV exportedFields[kMaxScriptFields]{};
        uint32_t sfCount = 0u;
        if (m_impl->scriptHost->ExportState(Span<ScriptFieldKV>(exportedFields, kMaxScriptFields), sfCount).IsOk()) {
            snap.scriptFieldCount = sfCount;
            for (uint32_t i = 0u; i < sfCount && i < kMaxScriptFields; ++i) {
                snap.scriptFields[i] = exportedFields[i];
            }
        }
        snap.scriptVersion = m_impl->scriptHost->CurrentVersion();
    }
    return snap;
}

Result<WorldSnapshotData> Runtime2DApp::TryExportWorldSnapshot() const noexcept {
    if (m_impl == nullptr) {
        return Result<WorldSnapshotData>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 38u));
    }
    if (m_impl->worldQuarantined) {
        return Result<WorldSnapshotData>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "cannot export snapshot from quarantined world", 80u));
    }
    WorldSnapshotData snap = m_impl->state;
    if (m_impl->scriptHost != nullptr && m_impl->scriptHost->CurrentVersion() > 0u) {
        uint32_t sfCount = 0u;
        Result<void> exp =
            m_impl->scriptHost->ExportState(Span<ScriptFieldKV>(snap.scriptFields, kMaxScriptFields), sfCount);
        if (exp.IsErr()) {
            return exp.GetError();
        }
        snap.scriptFieldCount = sfCount;
        snap.scriptVersion = m_impl->scriptHost->CurrentVersion();
    }
    return Result<WorldSnapshotData>::Success(snap);
}

Result<void> Runtime2DApp::ApplyWorldSnapshot(const WorldSnapshotData& snapshot) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 38u));
    }
    return m_impl->ApplyWorldSnapshotTransactional(snapshot, true);
}

uint64_t Runtime2DApp::ComputeWorldStateHash() const noexcept {
    return m_impl != nullptr ? m_impl->RecomputeCanonicalHash() : 0u;
}

RuntimeSnapshot Runtime2DApp::Snapshot() const noexcept {
    RuntimeSnapshot s{};
    if (m_impl == nullptr) {
        return s;
    }
    s.simTick = m_impl->state.simTick;
    s.kernelTick = m_impl->kernel ? m_impl->kernel->CurrentTick() : 0u;
    s.droppedBacklogSeconds = m_impl->kernel ? m_impl->kernel->DroppedBacklogSeconds() : 0.0;
    s.paused = IsPaused();
    s.focused = IsFocused();

    CopyUtf8(s.gameId, sizeof(s.gameId), StringView(m_impl->state.gameId));
    s.levelId = m_impl->state.levelId;
    CopyUtf8(s.sceneName, sizeof(s.sceneName), StringView(m_impl->state.sceneName));
    CopyUtf8(s.activeLocale, sizeof(s.activeLocale), StringView(m_impl->state.activeLocale));

    s.score = m_impl->state.score;
    s.levelProgress = m_impl->state.levelProgress;
    for (uint32_t i = 0u; i < m_impl->state.actorCount && i < kMaxActors; ++i) {
        if (m_impl->state.actors[i].active) {
            ++s.activeActorCount;
        }
    }
    if (m_impl->state.actorCount > 0u && m_impl->state.actors[0].active) {
        s.primaryActorX = m_impl->state.actors[0].x;
        s.primaryActorY = m_impl->state.actors[0].y;
    }
    s.cameraX = m_impl->state.cameraX;
    s.cameraY = m_impl->state.cameraY;
    s.cameraZoom = m_impl->state.cameraZoom;

    if (m_impl->vfxHandle.IsValid()) {
        if (const vfx::ParticleBufferSoA* pb = m_impl->vfxSystem.TryGetParticleBuffer(m_impl->vfxHandle)) {
            s.vfxAliveParticles = pb->aliveCount;
        }
        if (const vfx::RibbonTrailBuffer* rt = m_impl->vfxSystem.TryGetRibbonTrail(m_impl->vfxHandle)) {
            s.vfxTrailPoints = static_cast<uint32_t>(rt->points.Size());
        }
    }
    s.vfxStepCount = m_impl->state.vfxStepCount;

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiEnabled && m_impl->uiSystem.IsInitialized()) {
        if (const ui::DynamicGlyphAtlas* atlas = m_impl->uiSystem.GetAtlas()) {
            s.uiGlyphsRasterized = atlas->Stats().glyphsRasterized;
        }
        if (m_impl->activeRasterizer != nullptr) {
            s.uiRasterizerBackend = static_cast<uint32_t>(m_impl->activeRasterizer->BackendKind());
        }
        s.uiDrawCommands = m_impl->lastRenderStats.meshDraws;
    }
#endif

    s.scriptVersion = m_impl->state.scriptVersion;
    s.diagLogEmitted = m_impl->logger.TotalEmitted();
    s.worldStateHash = m_impl->worldStateHash;

    s.hasFatalError = (m_impl->hasStepError || m_impl->hasRenderError);
    CopyUtf8(s.fatalError, sizeof(s.fatalError), StringView(m_impl->lastFatalError));

    s.workerThreadCount = m_impl->kernel ? static_cast<uint32_t>(m_impl->kernel->Jobs().Workers()) : 0u;
    s.jobsDispatched = m_impl->jobsDispatched;
    s.jobsCompleted = m_impl->jobsCompleted;

    s.externalSpriteLoaded = m_impl->renderer.HasExternalSpriteTexture();
    s.spriteTextureWidth = m_impl->renderer.SpriteAtlasWidth();
    s.spriteTextureHeight = m_impl->renderer.SpriteAtlasHeight();

    CopyUtf8(s.hudTitleUtf8, sizeof(s.hudTitleUtf8), StringView(m_impl->hudText.title));
    CopyUtf8(s.hudScoreUtf8, sizeof(s.hudScoreUtf8), StringView(m_impl->hudText.score));
    CopyUtf8(s.hudStatusUtf8, sizeof(s.hudStatusUtf8), StringView(m_impl->hudText.status));
    CopyUtf8(s.hudLevelUtf8, sizeof(s.hudLevelUtf8), StringView(m_impl->hudText.level));

    s.lastRenderStats = m_impl->lastRenderStats;
    s.lastRenderStats.waitIdleCalls = m_impl->renderer.WaitIdleCallCount();
    s.lastRenderStats.readbackCount = m_impl->renderer.ReadbackCount();

    {
        // C02-01 contract: read all per-domain & global stats from ONE consistent CopySnapshot().
        m_impl->memSession.CopySnapshot(m_impl->memSnapScratch);
        const TrackedMemorySnapshot& ms = m_impl->memSnapScratch;
        const MemoryGlobalStats& gmem = ms.global;
        const MemoryDomainStats& rtStats = ms.domains[m_impl->domRuntime];
        const MemoryDomainStats& renStats = ms.domains[m_impl->domRender];
        const MemoryDomainStats& uiStats = ms.domains[m_impl->domUi];
        const MemoryDomainStats& jobStats = ms.domains[m_impl->domJobs];

        s.memory.globalActiveBytes = gmem.activeBytes;
        s.memory.globalPeakActiveBytes = gmem.peakActiveBytes;
        s.memory.globalFailureCount = gmem.failureCount;
        s.memory.runtimeActiveBytes = rtStats.activeBytes;
        s.memory.runtimePeakBytes = rtStats.peakActiveBytes;
        s.memory.renderActiveBytes = renStats.activeBytes;
        s.memory.renderPeakBytes = renStats.peakActiveBytes;
        s.memory.uiActiveBytes = uiStats.activeBytes;
        s.memory.uiPeakBytes = uiStats.peakActiveBytes;
        s.memory.jobsActiveBytes = jobStats.activeBytes;
        s.memory.jobsPeakBytes = jobStats.peakActiveBytes;
    }
    s.memory.gpuResourceBytes = m_impl->renderer.TrackedGpuResourceBytes();
    s.memory.includesUnmanagedThirdParty = false;

    s.simulationMode = m_impl->simulationMode;
    s.uiWindowStackDepth = UiWindowStackDepth();
    s.uiModalActive = HasActiveModalUiWindow();
    s.deviceLost = m_impl->deviceLost || m_impl->renderer.IsDeviceLost();
    s.vfxEmitterHash = ActiveVfxEmitterHash();
    return s;
}

HudLayoutInfo Runtime2DApp::QueryHudLayout() const noexcept {
    HudLayoutInfo info{};
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl != nullptr && m_impl->uiEnabled && m_impl->uiSystem.IsInitialized() && m_impl->uiCtx.IsValid()) {
        auto copyBox = [&](ui::UiElementHandle el, HudBox& out) {
            if (!el.IsValid()) {
                return;
            }
            Result<ui::UiRectI> r = m_impl->uiSystem.GetElementRect(el);
            if (r.IsOk()) {
                out = HudBox{r.Value().x, r.Value().y, r.Value().width, r.Value().height};
            }
        };
        copyBox(m_impl->elHudBar, info.bar);
        copyBox(m_impl->elHudTitle, info.title);
        copyBox(m_impl->elHudLevel, info.level);
        copyBox(m_impl->elHudScore, info.score);
        copyBox(m_impl->elHudStatus, info.status);
        copyBox(m_impl->elActionBtn, info.actionBtn);
        copyBox(m_impl->elLocaleBtn, info.localeBtn);
        copyBox(m_impl->elRestartBtn, info.restartBtn);

        ui::UiDomSnapshot dom{};
        if (m_impl->uiSystem.CaptureDomSnapshot(m_impl->uiCtx, m_impl->uiDoc, m_impl->uiAllocator, dom).IsOk()) {
            info.domNodeCount = static_cast<uint32_t>(dom.nodes.Size());
            info.domOverflowCount = dom.overflowCount;
        }
    }
#endif
    return info;
}

rhi::TextureHandle Runtime2DApp::ColorTexture() const noexcept {
    return m_impl != nullptr ? m_impl->renderer.ColorTexture() : rhi::TextureHandle{};
}

const Renderer2D* Runtime2DApp::Renderer() const noexcept {
    return m_impl != nullptr ? &m_impl->renderer : nullptr;
}

const InputSystem2D* Runtime2DApp::Input() const noexcept {
    return m_impl != nullptr ? &m_impl->input : nullptr;
}

StringView Runtime2DApp::ActiveBuildId() const noexcept {
    return m_impl != nullptr ? StringView(m_impl->buildIdStorage) : StringView();
}

uint64_t Runtime2DApp::ActiveSessionId() const noexcept {
    return m_impl != nullptr ? m_impl->runtimeSessionId : 0u;
}

uint64_t Runtime2DApp::PresentFrameId() const noexcept {
    return m_impl != nullptr ? m_impl->presentFrameId : 0u;
}

uint64_t Runtime2DApp::ModalBarrierChangeCount() const noexcept {
    return m_impl != nullptr ? m_impl->modalBarrierChangeCount : 0u;
}

UiRenderCostStats Runtime2DApp::LastUiRenderCostStats() const noexcept {
    return m_impl != nullptr ? m_impl->lastUiRenderCostStats : UiRenderCostStats{};
}

const diag::StructuredLogger* Runtime2DApp::Logger() const noexcept {
    return m_impl != nullptr ? &m_impl->logger : nullptr;
}

const diag::FailureCaptureBuffer* Runtime2DApp::FailureCapture() const noexcept {
    return m_impl != nullptr ? &m_impl->failureCapture : nullptr;
}

const diag::CrashMarkerRecord* Runtime2DApp::CrashMarker() const noexcept {
    return m_impl != nullptr ? &m_impl->crashMarker : nullptr;
}

const MemoryAccounting* Runtime2DApp::MemoryLedger() const noexcept {
    return m_impl != nullptr ? &m_impl->memLedger : nullptr;
}

uint32_t Runtime2DApp::QueryActiveSceneEntities(Span<ActiveSceneEntityInfo> outEntities) const noexcept {
    if (!IsInitialized() || outEntities.IsEmpty()) {
        return 0u;
    }
    const SceneWorld* sw = m_impl->ActiveSceneWorld();
    if (sw == nullptr) {
        return 0u;
    }
    const uint32_t n = m_impl->state.actorCount <= kMaxActors ? m_impl->state.actorCount : kMaxActors;
    uint32_t written = 0u;
    for (uint32_t i = 0u; i < n && written < outEntities.Size(); ++i) {
        const ActorState2D& a = m_impl->state.actors[i];
        if (!a.active) {
            continue;
        }
        const EntityUUID uuid{a.uuidHigh, a.uuidLow};
        const EntityHandle h = sw->Resolve(uuid);
        ActiveSceneEntityInfo info{};
        info.uuidHigh = a.uuidHigh;
        info.uuidLow = a.uuidLow;
        info.rawHandle = h.raw;
        info.alive = sw->Entities().IsAlive(h);
        outEntities[written++] = info;
    }
    return written;
}

bool Runtime2DApp::IsSceneEntityAlive(uint64_t rawHandle) const noexcept {
    if (!IsInitialized() || rawHandle == 0u) {
        return false;
    }
    const SceneWorld* sw = m_impl->ActiveSceneWorld();
    if (sw == nullptr) {
        return false;
    }
    EntityHandle h{};
    h.raw = rawHandle;
    return sw->Entities().IsAlive(h);
}

uint32_t Runtime2DApp::PendingUiActionCount() const noexcept {
    return m_impl != nullptr ? m_impl->pendingUiActionCount : 0u;
}

namespace {

struct AsyncReadCallbackBinding {
    AllocatorContext allocator{};
    void* userCtx = nullptr;
    void (*userFn)(void* ctx, RuntimeAsyncReadTicket ticket, ErrorCode err, Span<const uint8_t> bytes) noexcept =
        nullptr;
};

void InvokeAsyncReadBinding(void* rawCtx, pal::Ticket ticket, Result<Array<uint8_t>>&& payload) noexcept {
    auto* b = static_cast<AsyncReadCallbackBinding*>(rawCtx);
    if (b == nullptr || b->userFn == nullptr) {
        return;
    }
    const RuntimeAsyncReadTicket rt{ticket.session, ticket.world, ticket.request, ticket.version};
    if (payload.IsOk()) {
        const Array<uint8_t>& bytes = payload.Value();
        b->userFn(b->userCtx, rt, ErrorCode::Ok, Span<const uint8_t>(bytes.Data(), bytes.Size()));
    } else {
        b->userFn(b->userCtx, rt, payload.GetError().code, Span<const uint8_t>{});
    }
}

void DestroyAsyncReadBinding(void* rawCtx) noexcept {
    auto* b = static_cast<AsyncReadCallbackBinding*>(rawCtx);
    if (b == nullptr) {
        return;
    }
    AllocatorContext alloc = b->allocator;
    b->~AsyncReadCallbackBinding();
    if (alloc.IsValid()) {
        (void)alloc.DeallocateRaw(b, sizeof(AsyncReadCallbackBinding), alignof(AsyncReadCallbackBinding));
    }
}

} // namespace

Result<RuntimeAsyncReadTicket> Runtime2DApp::SubmitAsyncRead(
    StringView path, uint64_t declaredBytes, void* callbackCtx,
    void (*callbackFn)(void* ctx, RuntimeAsyncReadTicket ticket, ErrorCode err,
                       Span<const uint8_t> bytes) noexcept) noexcept {
    if (!IsInitialized() || !m_impl->hostServices) {
        return Result<RuntimeAsyncReadTicket>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized for SubmitAsyncRead", 102u));
    }
    if (callbackFn == nullptr) {
        return Result<RuntimeAsyncReadTicket>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "null callbackFn for SubmitAsyncRead", 103u));
    }
    void* mem = m_impl->allocator.AllocateRaw(sizeof(AsyncReadCallbackBinding), alignof(AsyncReadCallbackBinding));
    if (mem == nullptr) {
        return Result<RuntimeAsyncReadTicket>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "AsyncReadCallbackBinding alloc failed", 104u));
    }
    auto* binding = new (mem) AsyncReadCallbackBinding{m_impl->allocator, callbackCtx, callbackFn};
    pal::ReadCallback cb(&InvokeAsyncReadBinding, binding, &DestroyAsyncReadBinding);
    Result<pal::Ticket> tr = m_impl->hostServices->asyncQueue.Submit(path, declaredBytes, std::move(cb));
    if (tr.IsErr()) {
        return tr.GetError();
    }
    const pal::Ticket& t = tr.Value();
    return Result<RuntimeAsyncReadTicket>::Success(RuntimeAsyncReadTicket{t.session, t.world, t.request, t.version});
}

bool Runtime2DApp::CompleteAsyncReadProducerForTest(RuntimeAsyncReadTicket ticket, ErrorCode err,
                                                    Span<const uint8_t> payload) noexcept {
    if (!IsInitialized() || !m_impl->hostServices) {
        return false;
    }
    const pal::Ticket pt{ticket.session, ticket.world, ticket.request, ticket.version};
    if (err != ErrorCode::Ok) {
        return m_impl->hostServices->asyncQueue.CompleteFromProducer(
            pt, Result<Array<uint8_t>>::Failure(MakeRuntimeError(err, "async read producer error", 105u)));
    }
    Array<uint8_t> copy(m_impl->allocator);
    if (!payload.IsEmpty()) {
        if (!copy.Reserve(payload.Size())) {
            return false;
        }
        for (size_t i = 0u; i < payload.Size(); ++i) {
            if (!copy.TryPushBack(payload[i])) {
                return false;
            }
        }
    }
    return m_impl->hostServices->asyncQueue.CompleteFromProducer(pt, Result<Array<uint8_t>>::Success(std::move(copy)));
}

bool Runtime2DApp::CancelAsyncRead(RuntimeAsyncReadTicket ticket) noexcept {
    if (!IsInitialized() || !m_impl->hostServices) {
        return false;
    }
    return m_impl->hostServices->asyncQueue.Cancel(
        pal::Ticket{ticket.session, ticket.world, ticket.request, ticket.version});
}

void Runtime2DApp::PumpAsyncReads() noexcept {
    if (IsInitialized() && m_impl->hostServices) {
        m_impl->hostServices->Pump();
    }
}

RuntimeAsyncReadMetrics Runtime2DApp::AsyncReadMetrics() const noexcept {
    RuntimeAsyncReadMetrics out{};
    if (m_impl == nullptr || !m_impl->hostServices) {
        return out;
    }
    const pal::AsyncReadMetrics& m = m_impl->hostServices->asyncQueue.Metrics();
    out.activeSlots = m.activeSlots;
    out.retiredSlots = m.retiredSlots;
    out.inFlightProducers = m.inFlightProducers;
    out.reservedBytes = m.reservedBytes;
    out.acceptedCount = m.acceptedCount;
    out.deliveredCount = m.deliveredCount;
    out.canceledCount = m.canceledCount;
    out.discardedCount = m.discardedCount;
    out.lateRetiredDrops = m.lateRetiredDrops;
    out.rejectedClosed = m.rejectedClosed;
    out.closed = m_impl->hostServices->asyncQueue.IsClosed();
    out.drained = m_impl->hostServices->asyncQueue.IsDrained();
    return out;
}

ActiveModulesReport Runtime2DApp::QueryActiveModules() const noexcept {
    ActiveModulesReport rep{};
    rep.buildProfile = static_cast<uint8_t>(diag::CurrentBuildProfile());
#if (defined(NOVA_SHIPPING) && NOVA_SHIPPING) || NOVA_DIAG_IS_SHIPPING
    rep.shippingProfile = true;
#else
    rep.shippingProfile = false;
#endif
#if NOVA_DIAG_ENABLE_DEBUG_DRAW
    rep.debugDrawCompiled = true;
#else
    rep.debugDrawCompiled = false;
#endif
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    rep.scopedCpuZoneCompiled = true;
#else
    rep.scopedCpuZoneCompiled = false;
#endif
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
    rep.aiProbeCompiled = true;
#else
    rep.aiProbeCompiled = false;
#endif
    if (IsInitialized()) {
        rep.rhiDevice = (m_impl->device != nullptr && !m_impl->deviceLost);
        rep.uiSystem = m_impl->uiEnabled;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        rep.uiWindowStack = m_impl->uiEnabled && m_impl->uiWindowStack.IsInitialized();
#endif
        rep.scriptHost = (m_impl->scriptHost != nullptr);
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
        rep.aiProbeActive = m_impl->devProbeActive;
#endif
        rep.workerThreadCount = m_impl->kernel ? static_cast<uint32_t>(m_impl->kernel->Jobs().Workers()) : 0u;
        rep.deviceGeneration = m_impl->renderer.DeviceGeneration();
        rep.sessionId = m_impl->runtimeSessionId;
        rep.worldKey = m_impl->activeWorldKey;
        CopyUtf8(rep.buildId, sizeof(rep.buildId), StringView(m_impl->buildIdStorage));
    }
    return rep;
}

Result<void> Runtime2DApp::EnableDevObservation(uint64_t bundleDigest) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
    if (!IsInitialized()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized for EnableDevObservation", 106u));
    }
    if (bundleDigest == 0u) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "non-zero bundleDigest required", 107u));
    }
    m_impl->DisableDevObservationImpl();

    m_impl->devProbePresentation =
        MakeUnique<Runtime2DAppImpl::DevProbePresentationAdapter>(m_impl->allocator, m_impl);
    m_impl->devProbeGpuCapture =
        MakeUnique<Runtime2DAppImpl::DevProbeGpuCaptureAdapter>(m_impl->allocator, m_impl, m_impl->renderAllocator);
    m_impl->devProbe = MakeUnique<probe::LocalProbe>(m_impl->allocator);
    if (!m_impl->devProbePresentation || !m_impl->devProbeGpuCapture || !m_impl->devProbe) {
        m_impl->DisableDevObservationImpl();
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "dev observation adapter alloc failed", 108u));
    }

    probe::Config pcfg{};
    pcfg.sessionId = m_impl->runtimeSessionId != 0u ? m_impl->runtimeSessionId : 1u;
    pcfg.bundleDigest = bundleDigest;
    pcfg.profile = probe::BuildProfile::Development;
    pcfg.protocolVersion = 1u;
    pcfg.permissions = probe::kAll;
    pcfg.local = true;
    pcfg.dom = m_impl->devProbePresentation.Get();
    pcfg.gpuCapture = m_impl->devProbeGpuCapture.Get();
    pcfg.buildId = StringView(m_impl->buildIdStorage);
    pcfg.diagnostics =
        probe::DiagnosticsSources{&m_impl->logger, &m_impl->failureCapture, &m_impl->crashMarker, nullptr, nullptr};
    pcfg.clockNs = &Runtime2DAppImpl::SampleClockStatic;
    pcfg.clockUser = m_impl;

    const uint64_t seed = m_impl->state.rngState != 0u ? m_impl->state.rngState : UINT64_C(1);
    Result<probe::Session> openRes = m_impl->devProbe->Open(m_impl->allocator, pcfg, seed);
    if (openRes.IsErr()) {
        m_impl->DisableDevObservationImpl();
        return openRes.GetError();
    }
    m_impl->devProbeActive = true;
    m_impl->devProbeBundleDigest = bundleDigest;
    m_impl->devProbeNextReqId = 1u;
    return Result<void>::Success();
#else
    (void)bundleDigest;
    return Result<void>::Failure(
        MakeRuntimeError(ErrorCode::UnsupportedPlatform, "dev observation stripped in Shipping profile", 106u));
#endif
}

void Runtime2DApp::DisableDevObservation() noexcept {
    if (m_impl != nullptr) {
        m_impl->DisableDevObservationImpl();
    }
}

Result<DevObservationTicket> Runtime2DApp::BeginDevGpuObservation(uint32_t maxWidth) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
    if (!IsInitialized() || !m_impl->devProbeActive || !m_impl->devProbe || !m_impl->devProbeGpuCapture) {
        return Result<DevObservationTicket>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "dev observation not enabled", 109u));
    }
    const probe::Session info = m_impl->devProbe->Info();
    const uint64_t reqId = m_impl->devProbeNextReqId++;
    const probe::Request req{info.sessionId, info.worldEpoch, reqId};
    Result<uint64_t> capRes = m_impl->devProbe->CaptureFrameGpu(req, maxWidth);
    if (capRes.IsErr()) {
        return capRes.GetError();
    }
    DevObservationTicket ticket{};
    ticket.sessionId = info.sessionId;
    ticket.worldEpoch = info.worldEpoch;
    ticket.worldKey = m_impl->activeWorldKey;
    ticket.requestId = capRes.Value();
    ticket.submittedFrameId = m_impl->devProbeGpuCapture->LastSubmittedFrameId();
    ticket.deviceEpoch = m_impl->devProbeGpuCapture->DeviceEpoch();
    return Result<DevObservationTicket>::Success(ticket);
#else
    (void)maxWidth;
    return Result<DevObservationTicket>::Failure(
        MakeRuntimeError(ErrorCode::UnsupportedPlatform, "dev observation stripped in Shipping profile", 109u));
#endif
}

Result<DevObservationFrameSummary> Runtime2DApp::CompleteDevGpuObservation(DevObservationTicket ticket) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
    if (!IsInitialized() || !m_impl->devProbeActive || !m_impl->devProbe) {
        if (m_impl != nullptr) {
            ++m_impl->devProbeStaleRejected;
        }
        return Result<DevObservationFrameSummary>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "dev observation not enabled", 110u));
    }
    if (!ticket.IsValid() || ticket.sessionId != m_impl->runtimeSessionId ||
        ticket.worldKey != m_impl->activeWorldKey) {
        ++m_impl->devProbeStaleRejected;
        return Result<DevObservationFrameSummary>::Failure(
            MakeRuntimeError(ErrorCode::StaleLease, "stale session or worldKey for dev observation ticket", 111u));
    }
    const probe::Request req{ticket.sessionId, ticket.worldEpoch, ticket.requestId};
    Result<probe::Frame> frRes = m_impl->devProbe->CompleteGpuFrame(req);
    if (frRes.IsErr()) {
        ++m_impl->devProbeStaleRejected;
        return frRes.GetError();
    }
    const probe::Frame& f = frRes.Value();
    DevObservationFrameSummary out{};
    out.valid = true;
    out.taskId = f.taskId;
    out.frameId = f.frameId;
    out.simTick = m_impl->state.simTick;
    out.deviceEpoch = f.deviceEpoch;
    out.sessionId = f.sessionId;
    out.worldEpoch = f.worldEpoch;
    out.worldKey = m_impl->activeWorldKey;
    out.domVersion = f.domVersion;
    out.metricsRevision = f.metricsRevision;
    out.stateHash = f.stateHash;
    out.runtimeWorldStateHash = m_impl->worldStateHash;
    out.frozenElementCount = f.frozenDom.valid ? static_cast<uint32_t>(f.frozenDom.elements.Size()) : 0u;
    out.pngBytes = static_cast<uint32_t>(f.png.Size());
    out.sourceWidth = f.metrics.sourceWidth;
    out.sourceHeight = f.metrics.sourceHeight;
    out.captureSource = static_cast<uint8_t>(f.source);
    out.gpuReadback = f.gpuReadback;
    CopyUtf8(out.buildId, sizeof(out.buildId), StringView(f.buildId));
    m_impl->devProbeLastFrameId = f.frameId;
    return Result<DevObservationFrameSummary>::Success(out);
#else
    (void)ticket;
    return Result<DevObservationFrameSummary>::Failure(
        MakeRuntimeError(ErrorCode::UnsupportedPlatform, "dev observation stripped in Shipping profile", 110u));
#endif
}

Result<void> Runtime2DApp::ResetDevObservation(uint64_t seed) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
    if (!IsInitialized() || !m_impl->devProbeActive || !m_impl->devProbe) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "dev observation not enabled", 112u));
    }
    const probe::Session info = m_impl->devProbe->Info();
    const probe::Request req{info.sessionId, info.worldEpoch, m_impl->devProbeNextReqId++};
    return m_impl->devProbe->ResetWithSeed(req, seed != 0u ? seed : UINT64_C(1));
#else
    (void)seed;
    return Result<void>::Failure(
        MakeRuntimeError(ErrorCode::UnsupportedPlatform, "dev observation stripped in Shipping profile", 112u));
#endif
}

void Runtime2DApp::SetDevObservationFaultForTest(DevObservationFaultMode mode) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
    if (m_impl != nullptr && m_impl->devProbeGpuCapture) {
        m_impl->devProbeGpuCapture->faultMode = mode;
    }
#else
    (void)mode;
#endif
}

DevObservationStats Runtime2DApp::QueryDevObservationStats() const noexcept {
    DevObservationStats out{};
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
    out.compiled = true;
    if (m_impl != nullptr) {
        out.active = m_impl->devProbeActive;
        out.staleCallbacksRejected = m_impl->devProbeStaleRejected;
        out.lastFrameId = m_impl->devProbeLastFrameId;
        if (m_impl->devProbeActive && m_impl->devProbe) {
            const probe::ObservationStats ps = m_impl->devProbe->Stats();
            out.inFlightCaptures = ps.inFlightCaptures;
            out.completedCaptures = ps.completedCaptures;
            out.canceledCaptures = ps.canceledCaptures;
            out.failedCaptures = ps.failedCaptures;
            out.peakObservationBytes = ps.peakObservationBytes;
            out.probeWorldEpoch = m_impl->devProbe->Info().worldEpoch;
        }
    }
#endif
    return out;
}

} // namespace nova::runtime2d
