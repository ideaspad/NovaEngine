#pragma once

// Private Runtime2D protocol shared only by implementation units.
// runtime_app.cpp owns lifecycle and kernel registration. runtime_app_sim.cpp owns fixed-step order,
// world replacement and rollback. runtime_app_render.cpp and runtime_app_input.cpp own device frames
// and input. runtime_app_ui_assets.cpp owns project resources and window services.
// runtime_script_world.cpp stages host requests. runtime_ui_transaction.cpp prepares UI tokens.
// runtime_vfx_transaction.cpp stages output and instance identity. runtime_presentation_commands.cpp
// translates a sealed visual batch into typed operations and receipts.
//
// Strictly zero-STL (ADR-0012), never included by any public header.

#include "runtime_app.hpp"
#include "scene_extract/scene_extract.hpp"
#include "presentation/vfx/live_vfx_multi_node.hpp"
#include "presentation/vfx/live_vfx_playback.hpp"
#include "presentation/vfx/live_vfx_trail.hpp"
#include "script_world_api.hpp"

#include <atomic>
#include <math.h>
#include <new>
#include <stdio.h>
#include <string.h>

#include "batcher2d.hpp"
#include "camera2d.hpp"
#include "canvas_composer.hpp"
#include "graphics2d.hpp"
#include "hash/hash.hpp"
#include "host.hpp"
#include "kernel.hpp"
#include "localization.hpp"
#include "math/pcg32.hpp"
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
#include "presentation/spine/runtime_spine.hpp"
#include "presentation/spine/runtime_spine_host.hpp"
#endif
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "presentation/presentation_scene.hpp"
#include "presentation/property/live_properties.hpp"
#include "presentation_catalog.hpp"
#include "presentation_time.hpp"
#include "quality_controller.hpp"
#include "sprite_binding_cache.hpp"
#include "sprite_extractor.hpp"
#include "sprite_extraction_scratch.hpp"
#include "targets.hpp"
#include "tween.hpp"
#include "vfx.hpp"
#include "vfx_canvas_output.hpp"
#include "vfx_cpu_runtime.hpp"
#include "vfx_data_loader.hpp"
#include "world/world.hpp"
#include "world/world_sync.hpp"

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
#include "ui.hpp"
#include "ui_presentation_rmlui_host.hpp"
#include "ui_window_stack.hpp"
#endif

#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
#include "ai_probe.hpp"
#endif

namespace nova::runtime2d::internal {

inline constexpr uint16_t kWorldCanvasId = 1u;
inline constexpr uint16_t kScreenCanvasId = 2u;
inline constexpr uint16_t kPrimaryViewportId = 1u;
inline constexpr uint64_t kHudLocaleConsumerOwner = 1u;
inline constexpr uint64_t kWindowStackLocaleConsumerOwner = 2u;
inline constexpr uint64_t kHudUiTargetId = UINT64_C(0x100000000);
inline constexpr const char* kDefaultInternalBuildId = "nova-r2d-dev";

inline constexpr uint32_t kMaxStagedSceneOps = 1024u;
inline constexpr uint32_t kMaxStagedUiOps = 256u;
inline constexpr uint32_t kMaxStagedVfxEvents = 64u;
inline constexpr uint32_t kMaxBufferedUiActions = kScriptMaxUiEventsPerStep;

[[nodiscard]] inline Error MakeRuntimeError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("Runtime2D.App"), StringView(message), position};
}

// Only checked counts may be turned back into spans for rollback or publication.
// Stage into the caller's private storage so the hot path does not allocate.
[[nodiscard]] inline Result<void> ExportCheckedScriptFields(const IScriptHost2D& host,
                                                             ScriptFieldKV (&fields)[kMaxScriptFields],
                                                             uint32_t& count) noexcept {
    const uint32_t version = host.CurrentVersion();
    uint32_t written = 0u;
    auto exported = host.ExportState(Span<ScriptFieldKV>(fields, kMaxScriptFields), written);
    if (exported.IsErr()) return exported;
    if (written > kMaxScriptFields) {
        return MakeRuntimeError(ErrorCode::OutOfCapacity, "script host exceeded export capacity", 94u);
    }
    if (host.CurrentVersion() != version) {
        return MakeRuntimeError(ErrorCode::VersionMismatch, "script version changed during export", 94u);
    }
    for (uint32_t i = 0u; i < written; ++i) {
        for (uint32_t j = 0u; j < i; ++j) {
            if (fields[i].fieldId == fields[j].fieldId) {
                return MakeRuntimeError(ErrorCode::DuplicateKey, "duplicate exported script field", i + 1u);
            }
        }
    }
    count = written;
    return {};
}

[[nodiscard]] inline pal::SuspendReason ToPalSuspendReason(HostSuspendReason reason) noexcept {
    return static_cast<pal::SuspendReason>(static_cast<uint32_t>(reason));
}

[[nodiscard]] inline InputMappingPolicy ToInputMappingPolicy(RuntimeInputMappingPolicy policy) noexcept {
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

[[nodiscard]] inline uint64_t CombineHostUsHiLo(uint32_t hi, uint32_t lo) noexcept {
    return (static_cast<uint64_t>(hi) << 32u) | static_cast<uint64_t>(lo);
}

inline void CopyUtf8(char* dst, size_t cap, StringView src) noexcept {
    if (dst == nullptr || cap == 0u) {
        return;
    }
    const size_t n = src.Size() < (cap - 1u) ? src.Size() : (cap - 1u);
    if (n > 0u && src.Data() != nullptr) {
        memcpy(dst, src.Data(), n);
    }
    dst[n] = '\0';
}

[[nodiscard]] inline uint32_t FloatToCanonicalBits(float v) noexcept {
    if (v == 0.0f) {
        return 0u;
    }
    uint32_t bits = 0u;
    memcpy(&bits, &v, sizeof(bits));
    return bits;
}

[[nodiscard]] inline bool IsSafeGameId(StringView s) noexcept {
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

[[nodiscard]] inline bool IsValidBoundedUtf8(const char* buf, size_t cap, StringView& outView) noexcept {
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

// A project atlas is owned by the application, independent of the device and
// texture handle. Pages without tiles need no table or allocation.
struct ProjectAtlasPage {
    uint64_t assetId = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;
    Array<ProjectAtlasTile> tiles;

    [[nodiscard]] const ProjectAtlasTile* Find(uint32_t index) const noexcept {
        size_t lo = 0u;
        size_t hi = tiles.Size();
        while (lo < hi) {
            const size_t mid = lo + (hi - lo) / 2u;
            if (tiles[mid].index < index) {
                lo = mid + 1u;
            } else {
                hi = mid;
            }
        }
        return lo < tiles.Size() && tiles[lo].index == index ? &tiles[lo] : nullptr;
    }
};

struct VfxProjectTextureAlias {
    uint64_t assetId = 0u;
    vfx::VfxKey key{};
};

[[nodiscard]] inline rhi::SamplerHandle ResolveRuntimeVfxSampler(const Renderer2D& renderer, StringView key) noexcept {
    if (!vfx::IsCanvasSamplerKey(key)) return {};
    return key == StringView("linear") ? renderer.LinearSampler() : renderer.NearestSampler();
}

[[nodiscard]] inline rhi::RenderPipelineHandle ResolveRuntimeVfxPipeline(const Renderer2D& renderer, StringView key,
                                                                       vfx::OutputType type) noexcept {
    if (!vfx::IsCanvasPipelineKey(key, type)) return {};
    return type == vfx::OutputType::CanvasTrail ? renderer.MeshAlphaPipeline() : renderer.QuadAlphaPipeline();
}

[[nodiscard]] vfx::EmitterDesc MakeDefaultTrailEmitter(rhi::TextureHandle trailTex,
                                                       rhi::TextureHandle particleTex) noexcept;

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
        return m_session->AllocateOwned(m_domain, sizeBytes, alignment, monotonicNs);
    }

    bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        if (m_session == nullptr || m_domain == kInvalidMemoryDomain) {
            return false;
        }
        const uint64_t monotonicNs = m_clockFn != nullptr ? m_clockFn(m_clockCtx) : 0u;
        // The object has already been destroyed. The session retains rejected
        // raw blocks for retry without invoking the object's destructor again.
        return m_session->ReleaseOwned(m_domain, ptr, sizeBytes, alignment, monotonicNs);
    }

    uint64_t InstanceId() const noexcept override { return m_instanceId; }

private:
    uint64_t m_instanceId = 0u;
    TrackedMemorySession* m_session = nullptr;
    MemoryDomainId m_domain = kInvalidMemoryDomain;
    ClockFn m_clockFn = nullptr;
    void* m_clockCtx = nullptr;
};

class HashBuilder {
public:
    void U8(uint8_t v) noexcept { m_acc = Hash64(&v, sizeof(v), m_acc); }
    void U32(uint32_t v) noexcept { m_acc = Hash64(&v, sizeof(v), m_acc); }
    void I32(int32_t v) noexcept { m_acc = Hash64(&v, sizeof(v), m_acc); }
    void U64(uint64_t v) noexcept { m_acc = Hash64(&v, sizeof(v), m_acc); }
    void I64(int64_t v) noexcept { m_acc = Hash64(&v, sizeof(v), m_acc); }
    void F32(float v) noexcept {
        const uint32_t bits = FloatToCanonicalBits(v);
        U32(bits);
    }
    void Str(StringView s) noexcept {
        U32(static_cast<uint32_t>(s.Size()));
        if (!s.IsEmpty() && s.Data() != nullptr) {
            m_acc = Hash64(s.Data(), s.Size(), m_acc);
        }
    }
    [[nodiscard]] uint64_t Finish() const noexcept { return m_acc; }

private:
    uint64_t m_acc = UINT64_C(0xCBF29CE484222325);
};

// Lightweight world metadata state (NO 64-actor array!). Entities live solely in SceneWorld!
struct WorldMetaState {
    char gameId[48]{};
    uint32_t levelId = 1u;
    char sceneName[48]{};
    char activeLocale[32]{};

    uint64_t simTick = 0u;
    uint64_t rngState = UINT64_C(0x9E3779B97F4A7C15);
    uint64_t rngInc = 1u;
    int32_t score = 0;
    int32_t levelProgress = 0;
    uint32_t actionCount = 0u;
    uint32_t jumpCount = 0u;

    float cameraX = 320.0f;
    float cameraY = 192.0f;
    float cameraZoom = 1.0f;
    float cameraRotation = 0.0f;
    uint64_t vfxStepCount = 0u;

    uint32_t scriptVersion = 0u;
    uint32_t scriptFieldCount = 0u;
    ScriptFieldKV scriptFields[kMaxScriptFields]{};
};

// Backup record for one SceneWorld entity so step rollback restores SceneWorld without copying WorldSnapshotData.
using SceneEntityBackup = nova::scene::StepEntityState;

// Pure data/script-driven 2D simulation (SimulationMode::ScriptDriven).
// DefaultSandboxSimulation has been completely removed per RFC-0012 WP-11.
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
            if (scriptOut->requestLevelAdvance) {
                ++state.levelId;
                char buf[48]{};
                snprintf(buf, sizeof(buf), "stage_%02u", state.levelId);
                CopyUtf8(state.sceneName, sizeof(state.sceneName), StringView(buf));
            }
        }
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
    pal::LifecycleTransition SetSuspendReason(pal::SuspendReason reason, bool active,
                                              const Result<void>* releaseResult = nullptr) noexcept {
        return lifecycle.SetReason(reason, active, this, releaseResult);
    }

    pal::LifecycleCoordinator lifecycle;
    pal::AsyncReadQueue asyncQueue;
    RuntimeAsyncReadProducerHooks producerHooks{};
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

// Staged scene / presentation / UI commands queued by IScriptWorldContext during a step or reset.
enum class StagedSceneOpKind : uint8_t {
    Spawn = 0u,
    Destroy = 1u,
    SetParent = 2u,
    SetLocalTransform = 3u,
    SetProps = 4u,
    SetSprite = 5u,
};

struct StagedSceneOp {
    StagedSceneOpKind kind = StagedSceneOpKind::Spawn;
    ScriptEntityUuid uuid{};
    ScriptEntityUuid parentUuid{};
    ScriptSpawnEntityDesc spawn{};
    ScriptTransform2D transform{};
    ScriptEntityPropsPatch props{};
    ScriptSpriteVisualDesc sprite{};
};

enum class StagedUiOpKind : uint8_t {
    BindInt32 = 0u,
    BindFloat32 = 1u,
    BindBool = 2u,
    BindText = 3u,
    PushWindow = 4u,
    PopWindow = 5u,
    CloseWindow = 6u,
    PopToWindow = 7u,
    LocaleSwitch = 8u,
};

struct StagedUiOp {
    StagedUiOpKind kind = StagedUiOpKind::BindInt32;
    char modelOrWinId[64]{};
    char fieldOrRml[128]{};
    char textOrStyle[256]{};
    char focusId[64]{};
    char backdropId[64]{};
    int32_t i32Val = 0;
    float f32Val = 0.0f;
    bool boolVal = false;
    bool handleBack = true;
    bool closeOnBackdrop = false;
    bool inlineRml = false;
    bool inlineStyle = false;
    UiLayerMode layerMode = UiLayerMode::Overlay;
};

struct PreparedUiOpEntry {
    StagedUiOp op{};
    bool hasPreparedTicket = false;
    bool skipOnCommit = false;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    ui::UiWindowPrepareTicket prepareTicket{};
#endif
};

struct StagedUiTransaction {
    Array<PreparedUiOpEntry> entries;
    bool active = false;

    StagedUiTransaction() noexcept = default;
    explicit StagedUiTransaction(AllocatorContext alloc) noexcept : entries(alloc) {}

    void ClearState() noexcept {
        entries.Clear();
        active = false;
    }
    void Release() noexcept {
        entries.Reset();
        active = false;
    }
};

struct StagedScriptUiActionRecord {
    uint64_t sequence = 0u;
    char windowId[64]{};
    char actionName[64]{};
    char sourceElementId[64]{};
    char arg[128]{};
    uint32_t actionId = 0u;
};

struct RegisteredLocaleTable {
    char localeTag[32]{};
    String csvUtf8;

    explicit RegisteredLocaleTable(AllocatorContext alloc) noexcept : csvUtf8(alloc) {}
};

// Full 5-group IScriptWorldContext adapter backed directly by SceneWorld + InputSystem2D + Camera2D + VFX + UiWindowStack.
class ScriptWorldContextAdapter final : public IScriptWorldContext {
public:
    explicit ScriptWorldContextAdapter(AllocatorContext alloc) noexcept
        : m_alloc(alloc),
          m_sceneOps(alloc),
          m_uiOps(alloc),
          m_vfxEvents(alloc),
          m_presentationCmds(alloc),
          m_entityCache(alloc),
          m_uiActionRecords(alloc),
          m_preparedUiTx(alloc) {}

    [[nodiscard]] bool Reserve(uint32_t entityCapacity) noexcept {
        return m_sceneOps.Reserve(kMaxStagedSceneOps) && m_uiOps.Reserve(kMaxStagedUiOps) &&
               m_vfxEvents.Reserve(kMaxStagedVfxEvents) && m_entityCache.Reserve(entityCapacity) &&
               m_uiActionRecords.Reserve(kMaxBufferedUiActions) &&
               m_preparedUiTx.entries.Reserve(kMaxStagedUiOps);
    }

    [[nodiscard]] StagedUiTransaction& PreparedUiTx() noexcept { return m_preparedUiTx; }
    [[nodiscard]] const StagedUiTransaction& PreparedUiTx() const noexcept { return m_preparedUiTx; }

    void Bind(Runtime2DAppImpl* owner, SceneWorld* targetScene, WorldMetaState* targetMeta,
              ScriptCallPhase phase, bool pausedUi = false) noexcept;
    void Unbind() noexcept;
    [[nodiscard]] bool IsBound() const noexcept {
        return m_bound;
    }
    void CommitPresentationAcks(Runtime2DAppImpl& owner) noexcept;

    [[nodiscard]] Span<const StagedSceneOp> StagedSceneOps() const noexcept { return m_sceneOps.AsSpan(); }
    [[nodiscard]] Span<const StagedUiOp> StagedUiOps() const noexcept { return m_uiOps.AsSpan(); }
    [[nodiscard]] Result<void> ResolveVfxEventAttachments() noexcept;
    [[nodiscard]] Span<const ScriptVfxEventRequest> StagedVfxEvents() const noexcept { return m_vfxEvents.AsSpan(); }
    [[nodiscard]] Span<const ScriptPresentationCmd> StagedPresentationCommands() const noexcept {
        return m_presentationCmds.AsSpan();
    }
    [[nodiscard]] const ScriptBatchBudgetTracker& PresentationBudgetTracker() const noexcept {
        return m_presentationBudget;
    }
    [[nodiscard]] bool HasCameraRequest() const noexcept { return m_hasCameraReq; }
    [[nodiscard]] ScriptCameraRequest CameraRequest() const noexcept { return m_cameraReq; }
    [[nodiscard]] bool HasLevelSwitchRequest() const noexcept { return m_hasLevelSwitch; }
    [[nodiscard]] uint32_t RequestedLevelId() const noexcept { return m_reqLevelId; }
    [[nodiscard]] StringView RequestedSceneName() const noexcept { return StringView(m_reqSceneName); }
    [[nodiscard]] bool HasRestartRequest() const noexcept { return m_hasRestart; }
    [[nodiscard]] bool HasPauseRequest() const noexcept { return m_hasPauseReq; }
    [[nodiscard]] bool RequestedPaused() const noexcept { return m_reqPaused; }

    // Group 1: Step / Input / Pointers / UI Events / RNG
    void LatchScriptFault(Error error) noexcept override { (void)Latch(error); }
    [[nodiscard]] ScriptStepInfo StepInfo() const noexcept override;
    [[nodiscard]] Result<ScriptActionState> ReadAction(uint64_t actionId) noexcept override;
    [[nodiscard]] uint32_t DeclaredActionCount() const noexcept override;
    [[nodiscard]] Result<ScriptActionState> ReadActionAt(uint32_t index) noexcept override;
    [[nodiscard]] Result<bool> IsKeyHeld(uint32_t keyCode) noexcept override;
    [[nodiscard]] uint32_t ActivePointerCount() const noexcept override;
    [[nodiscard]] Result<ScriptPointerState> ReadPointer(uint32_t index) noexcept override;
    [[nodiscard]] uint32_t UiActionEventCount() const noexcept override;
    [[nodiscard]] Result<ScriptUiActionEvent> ReadUiActionEvent(uint32_t index) noexcept override;
    [[nodiscard]] Result<uint32_t> NextRandomU32() noexcept override;
    [[nodiscard]] Result<float> NextRandomFloat01() noexcept override;
    [[nodiscard]] uint64_t CurrentRngState() const noexcept override;
    [[nodiscard]] uint64_t CurrentRngIncrement() const noexcept override;

    // Group 2: Scene & Entities
    [[nodiscard]] uint32_t EntityCount() const noexcept override;
    [[nodiscard]] uint32_t EntityCapacity() const noexcept override;
    [[nodiscard]] Result<ScriptEntityRef> FindEntityByUuid(ScriptEntityUuid uuid) noexcept override;
    [[nodiscard]] Result<ScriptEntitySnapshot> ReadEntity(ScriptEntityRef ref) noexcept override;
    [[nodiscard]] Result<ScriptEntitySnapshot> ReadEntityAt(uint32_t index) noexcept override;
    [[nodiscard]] Result<void> QueueSpawnEntity(const ScriptSpawnEntityDesc& desc) noexcept override;
    [[nodiscard]] Result<void> QueueDestroyEntity(ScriptEntityRef ref) noexcept override;
    [[nodiscard]] Result<void> QueueDestroyEntityByUuid(ScriptEntityUuid uuid) noexcept override;
    [[nodiscard]] Result<void> QueueSetParent(ScriptEntityRef child, ScriptEntityRef parent) noexcept override;
    [[nodiscard]] Result<void> QueueSetParentByUuid(ScriptEntityUuid childUuid,
                                                    ScriptEntityUuid parentUuid) noexcept override;
    [[nodiscard]] Result<void> QueueSetLocalTransform(ScriptEntityRef ref, ScriptTransform2D local) noexcept override;
    [[nodiscard]] Result<void> QueueSetLocalTransformByUuid(ScriptEntityUuid uuid,
                                                            ScriptTransform2D local) noexcept override;
    [[nodiscard]] Result<void> QueueSetEntityProps(ScriptEntityRef ref,
                                                   const ScriptEntityPropsPatch& props) noexcept override;
    [[nodiscard]] Result<void> QueueSetEntityPropsByUuid(ScriptEntityUuid uuid,
                                                         const ScriptEntityPropsPatch& props) noexcept override;

    // Group 3: Presentation / Camera / VFX
    [[nodiscard]] Result<void> StageSpriteVisual(ScriptEntityRef ref,
                                                 const ScriptSpriteVisualDesc& visual) noexcept override;
    [[nodiscard]] Result<void> StageSpriteVisualByUuid(ScriptEntityUuid uuid,
                                                       const ScriptSpriteVisualDesc& visual) noexcept override;
    [[nodiscard]] Result<void> StageCameraRequest(const ScriptCameraRequest& request) noexcept override;
    [[nodiscard]] Result<void> StageVfxEvent(const ScriptVfxEventRequest& request) noexcept override;

    // Group 4: Persistent Script Fields / UI / Localization
    [[nodiscard]] uint64_t ScriptTypeGuid() const noexcept override;
    [[nodiscard]] Result<int64_t> ReadFieldI64(uint64_t typeGuid, uint64_t fieldId,
                                               int64_t fallbackValue) noexcept override;
    [[nodiscard]] Result<double> ReadFieldF64(uint64_t typeGuid, uint64_t fieldId,
                                              double fallbackValue) noexcept override;
    [[nodiscard]] Result<bool> ReadFieldBool(uint64_t typeGuid, uint64_t fieldId,
                                             bool fallbackValue) noexcept override;
    [[nodiscard]] Result<void> WriteFieldI64(uint64_t typeGuid, uint64_t fieldId, int64_t value) noexcept override;
    [[nodiscard]] Result<void> WriteFieldF64(uint64_t typeGuid, uint64_t fieldId, double value) noexcept override;
    [[nodiscard]] Result<void> WriteFieldBool(uint64_t typeGuid, uint64_t fieldId, bool value) noexcept override;
    [[nodiscard]] Result<void> StageUiBindInt32(StringView modelName, StringView fieldName,
                                                int32_t value) noexcept override;
    [[nodiscard]] Result<void> StageUiBindFloat32(StringView modelName, StringView fieldName,
                                                  float value) noexcept override;
    [[nodiscard]] Result<void> StageUiBindBool(StringView modelName, StringView fieldName,
                                               bool value) noexcept override;
    [[nodiscard]] Result<void> StageUiBindText(StringView modelName, StringView fieldName,
                                               StringView utf8Text) noexcept override;
    [[nodiscard]] Result<void> StageUiWindowCommand(const ScriptUiWindowCommand& command) noexcept override;
    [[nodiscard]] Result<void> StageLocaleSwitch(StringView localeTag) noexcept override;
    [[nodiscard]] StringView ActiveLocaleTag() const noexcept override;
    [[nodiscard]] StringView ResolveLocalizedText(StringView localeKey) const noexcept override;

    // Group 5: Lifecycle & Error Latch
    [[nodiscard]] Result<void> RequestLevelSwitch(uint32_t levelId, StringView sceneName) noexcept override;
    [[nodiscard]] Result<void> RequestRestart() noexcept override;
    [[nodiscard]] Result<void> RequestSetPaused(bool paused) noexcept override;
    [[nodiscard]] bool HasPendingLifecycleRequest() const noexcept override;
    [[nodiscard]] ScriptErrorLatch ErrorLatch() const noexcept override { return m_latch; }

    // Group 6 (P21): Unified Presentation Ops, Receipts, First-Error & Generation
    [[nodiscard]] Result<uint32_t> StagePresentationCommand(const ScriptPresentationCmd& cmd) noexcept override;
    [[nodiscard]] uint32_t ActivePresentationReceiptCount() const noexcept override;
    [[nodiscard]] bool ReadActivePresentationReceiptAt(uint32_t index,
                                                       PresentationReceiptSummary& out) const noexcept override;
    [[nodiscard]] Result<nova::presentation::contract::CommandReceipt> QueryPresentationReceipt(
        uint64_t requestId) const noexcept override;
    [[nodiscard]] Result<void> AcknowledgePresentationReceipt(uint64_t requestId) noexcept override;
    [[nodiscard]] nova::presentation::contract::FirstError FirstErrorRecord() const noexcept override;
    void LatchFirstError(const nova::presentation::contract::FirstError& err) noexcept override;
    [[nodiscard]] uint64_t ActiveProgramGeneration() const noexcept override;
    [[nodiscard]] Result<void> ValidateTicketGeneration(
        const nova::presentation::contract::AsyncTicket& ticket) const noexcept override;

private:
    Error Latch(Error err) noexcept;
    [[nodiscard]] bool EnsureBound(Error& outErr) noexcept;
    [[nodiscard]] Result<ScriptEntityUuid> ResolveRefToUuid(ScriptEntityRef ref) noexcept;
    void RebuildEntityCache() noexcept;

    AllocatorContext m_alloc{};
    Runtime2DAppImpl* m_owner = nullptr;
    SceneWorld* m_scene = nullptr;
    WorldMetaState* m_meta = nullptr;
    ScriptCallPhase m_phase = ScriptCallPhase::FixedStep;
    uint64_t m_pendingReceiptAcks = 0u;
    bool m_bound = false;
    bool m_pausedUi = false;
    ScriptErrorLatch m_latch{};
    Array<StagedSceneOp> m_sceneOps;
    Array<StagedUiOp> m_uiOps;
    Array<ScriptVfxEventRequest> m_vfxEvents;
    Array<ScriptPresentationCmd> m_presentationCmds;
    ScriptBatchBudgetTracker m_presentationBudget{};
    Array<EntityHandle> m_entityCache;
    Array<StagedScriptUiActionRecord> m_uiActionRecords;
    StagedUiTransaction m_preparedUiTx;
    ScriptCameraRequest m_cameraReq{};
    bool m_hasCameraReq = false;
    bool m_hasLevelSwitch = false;
    uint32_t m_reqLevelId = 0u;
    char m_reqSceneName[48]{};
    bool m_hasRestart = false;
    bool m_hasPauseReq = false;
    bool m_reqPaused = false;
};

struct CandidateWorldTransition {
    bool active = false;
    WorldKey nextWorldKey = 0u;
    WorldMetaState meta{};
    Unique<SceneWorld> scene;
    Unique<scene::PresentationScene> nextPresentation;
    Unique<tween::TweenEngine> nextTweens;
    camera::Camera2DSystem cameraCopy{};
    uint32_t pendingVfxGeneration = 0u;
    VfxOutputResourceSet nextVfxOutputs;
    uint64_t restoredVfxSteps = 0u;
    bool localeChanged = false;
    char prevLocale[32]{};
    bool scriptMutated = false;
    bool hasPresentationCommands = false;
    bool hasScriptBackup = false;
    ScriptFieldKV prevScriptFields[kMaxScriptFields]{};
    uint32_t prevScriptFieldCount = 0u;
    StagedUiTransaction uiTx;

    void Reset() noexcept {
        active = false;
        nextWorldKey = 0u;
        scene.Reset();
        nextTweens.Reset();
        nextPresentation.Reset();
        pendingVfxGeneration = 0u;
        nextVfxOutputs.Reset();
        restoredVfxSteps = 0u;
        localeChanged = false;
        prevLocale[0] = '\0';
        scriptMutated = false;
        hasPresentationCommands = false;
        hasScriptBackup = false;
        prevScriptFieldCount = 0u;
        uiTx.Release();
    }
};

struct LiveVfxSlot {
    bool active = false;
    uint64_t worldKey = 0u;
    uint64_t assetGuid = 0u;
    uint64_t createdBatchTick = 0u;
    uint32_t localRef = 0u;
    uint32_t playGeneration = 1u;
    uint64_t instanceId = 0u;
    bool worldScaled = true;
    // Copy the resolved identity. Script-local references expire at batch end.
    EntityRef anchorEntity{};
    EntityUUID anchorUuid{};
    uint64_t anchorSocket = 0u;
    Vec2 anchorOffset{};
    Vec2 sampledAnchor{};
    Unique<vfx::VfxAnchorPath> anchorPath;
    bool gpuLocal = false;
    // In ns * Hz. A delayed world-space GPU burst freezes at its birth instant.
    uint64_t gpuBirthRemaining = 0u;
    vfx::VfxCpuEffectInstance instance;
    LiveGpuBurst gpu;
    LiveVfxClock clock;

    LiveVfxSlot() noexcept = default;
    ~LiveVfxSlot() = default;
    LiveVfxSlot(const LiveVfxSlot&) = delete;
    LiveVfxSlot& operator=(const LiveVfxSlot&) = delete;
    LiveVfxSlot(LiveVfxSlot&&) noexcept = default;
    LiveVfxSlot& operator=(LiveVfxSlot&&) noexcept = default;
};

struct LiveOffscreenTargetRecord {
    bool active = false;
    ::nova::presentation::targets::LogicalTargetHandle handle{};
    uint32_t width = 0u;
    uint32_t height = 0u;
    rhi::TextureHandle gpuTexture{};
    rhi::SubmissionToken gpuLastUse{};
    uint64_t contentVersion = 0u;
};

struct LiveTweenRecord {
    bool active = false;
    uint64_t worldKey = 0u;
    uint64_t createdBatchTick = 0u;
    uint32_t localRef = 0u;
    uint64_t instanceId = 0u;
    tween::PropertyBindingKey binding{};
    tween::TweenHandle handle{};
};

struct LiveUiSlotBindingRecord {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    struct DrawIdentity {
        uint32_t documentGeneration = 0u;
        uint32_t bindingGeneration = 0u;
    };
    DrawIdentity prepared{};
    DrawIdentity published{};
    uint64_t windowKey = 0u;
    uint64_t slotKey = 0u;
    uint64_t textureGuid = 0u;
    uint64_t sourceInstanceId = 0u;
    ui::UiWindowHandle window{};
    float width = 0.0f;
    float height = 0.0f;
#endif
};

// Private state holding validated ShaderPackageManifest + NVSH bundles + ShaderLibrary + PipelineCache
// for TD-019/TD-025 custom project material pipelines and automatic RebindDevice recovery.
struct ProjectMaterialRuntimeState;
void DestroyProjectMaterialRuntimeState(ProjectMaterialRuntimeState*& state, bool releaseGpuResources) noexcept;

// Renderer textures and sprite bindings are prepared on the owner thread as one unit.
// Explicit project updates take ownership of a catalog ID. A catalog may never silently
// displace a project-owned texture or remove one that an active sprite still uses.
struct CatalogTextureEntry {
    uint64_t guid = 0u;
    uint32_t variant = 0u;
    uint64_t contentVersion = 0u;
};

struct LivePresentationBundle {
    static constexpr uint32_t kMaxPresentationEntities = 256u;
    static constexpr size_t kMaxOffscreenTargets = 16u;
    static constexpr size_t kMaxReceiptEntries = 64u;
    static constexpr size_t kMaxTrackedTweens = LiveTweenPropertyBridge::kMaxTracked;
    static constexpr size_t kMaxUiSlotBindings = 64u;

    AllocatorContext allocator{};
    presentation::PresentationAssemblySession assemblySession{};
    Unique<asset::PresentationCatalogMount> catalogMount;
    presentation::MaterialPipelineRegistry materialRegistry{};
    ::nova::presentation::time::WorldClockController clockController{};
    scene::ComponentRegistry sceneComponentRegistry;
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
    Unique<RuntimeSpine> spineActors;
    // Survive array compaction and sprite rebinding. Script-local IDs expire at the batch boundary.
    struct Insertion {
        EntityRef host{};
        EntityUUID hostUuid{};
        uint32_t slot = 0u;
        EntityRef sprite{};
        uint64_t effect = 0u;
        uint32_t generation = 0u;
    };
    Array<Insertion> insertions{allocator};
    Array<::nova::presentation::sprites::SpriteDrawRequest> ordinarySprites{allocator};
    uint64_t spineWorldHash = 0u;

    [[nodiscard]] bool Inserted(EntityRef sprite, uint64_t effect = 0u, uint32_t generation = 0u) const noexcept {
        for (const auto& entry : insertions.AsSpan()) {
            if (entry.effect == effect && entry.generation == generation && entry.sprite == sprite) return true;
        }
        return false;
    }

    void PruneInsertions() noexcept {
        size_t kept = 0u;
        for (const auto& entry : insertions.AsSpan()) {
            const auto* node = presentationScene->GetNode(entry.host);
            if (!node || node->uuid != entry.hostUuid) continue;
            bool live = false;
            if (!entry.effect) {
                live = presentationScene->IsAlive(entry.sprite);
            } else {
                for (const auto& fx : liveVfxSlots.AsSpan()) {
                    if (fx.active && fx.instanceId == entry.effect && fx.playGeneration == entry.generation &&
                        fx.anchorEntity == entry.host && fx.anchorUuid == entry.hostUuid) {
                        live = true;
                        break;
                    }
                }
            }
            if (live) insertions[kept++] = entry;
        }
        while (insertions.Size() > kept) insertions.PopBack();
    }
    Error lastSpineAdvance{};
    uint32_t lastSpineWorldDraws = 0u;
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
    RuntimeSpinePreview spinePreview;
#endif
#endif
    Unique<scene::PresentationScene> presentationScene;
    Unique<tween::TweenEngine> tweenEngine;
    LiveTweenPropertyBridge tweenPropertyBridge{};
    Array<BatchEntityBinding> batchEntities;

    Array<Shared<vfx::Nef1Plan>> decodedNef1Plans;
    Array<uint64_t> decodedNef1Guids;
    uint64_t nef1CatalogVersion = 0u;
    Array<LiveVfxSlot> liveVfxSlots;
    SpineEventVfxTriggerTable spineEventVfxTriggers{};
    uint64_t spineEventVfxBurstsTriggered = 0u;
    uint64_t spineEventVfxDuplicatesSkipped = 0u;
    uint64_t spineEventVfxWorldKey = 0u;
    vfx::VfxCpuExtractionOutput cpuVfxExtractScratch;
    LiveTrailMesh trailMesh;
    uint32_t lastExtractedTrails = 0u;
    uint32_t lastExtractedGpuImages = 0u;
    uint32_t computeRouted = 0u;
    uint32_t forceGpuRejected = 0u;
    PresentationEffectMode effectMode = PresentationEffectMode::Auto;

    ::nova::presentation::targets::FenceCompletionState targetFences{1u};
    ::nova::presentation::targets::RenderTexturePool renderTexturePool{};
    FixedArray<LiveOffscreenTargetRecord, kMaxOffscreenTargets> offscreenTargets{};

    Array<CatalogTextureEntry> catalogTextures;
    ::nova::presentation::sprites::SpriteBindingCache spriteCache{};
    Array<::nova::presentation::sprites::SpriteDrawRequest> activeSpriteDraws;
    Array<BoundSpritePose> boundSpritePoses;
    ::nova::presentation::sprites::SpriteFramePlan spritePlanScratch{};
    ::nova::presentation::sprites::SpriteExtractionScratch spriteExtractionScratch{};

    ::nova::presentation::quality::QualityTierController qualityController{};

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    ui_presentation::UiPresentationBridge uiBridge{};
    FixedArray<ui_presentation::DocumentTableIdentity, ui_presentation::kMaxDocuments> uiMountedDocs{};
    FixedArray<bool, ui_presentation::kMaxDocuments> uiMountedDocActive{};
    FixedArray<ui::UiFixedText<64>, ui_presentation::kMaxDocuments> uiMountedDocWindowIds{};
    bool novaViewRegistered = false;
#endif

    Array<ScriptPresentationCmd> stagedStepCmds;
    Array<presentation::StagedPresentationCommand> stagedAssemblyCmds;
    FixedArray<nova::presentation::contract::CommandReceipt, kMaxReceiptEntries> receipts{};
    FixedArray<bool, kMaxReceiptEntries> receiptActive{};
    FixedArray<LiveTweenRecord, kMaxTrackedTweens> activeTweens{};
    FixedArray<LiveUiSlotBindingRecord, kMaxUiSlotBindings> uiSlotBindings{};
    uint64_t nextRequestId = 1u;
    bool hasResetPresentationBatch = false;
    // The script bridges expose slot + play generation without the object kind.
    // Entity, Spine and socket IDs use the first kMaxPresentationEntities slots.
    uint64_t nextPlaybackId = kMaxPresentationEntities + 1u;
    uint32_t nextVfxPlayGeneration = 1u;
    uint64_t receiptOverflowRejected = 0u;
    bool lastReboundHadError = false;
    Error lastReboundError{};
    uint64_t nextPresentationFrameId = 1u;
    uint64_t nextQualityFrameId = 1u;
    uint32_t nextTweenScopeId = 1u;
    uint32_t decodedSpriteMapCount = 0u;
    uint32_t lastObservedDeviceGeneration = 0u;

    uint64_t worldVisualAdvances = 0u;
    uint64_t uiUnscaledAdvances = 0u;
    uint64_t redrawSkippedAdvances = 0u;
    uint64_t committedBatches = 0u;
    uint64_t committedOps = 0u;
    uint64_t rolledBackBatches = 0u;
    uint64_t tweenStepsExecuted = 0u;
    uint32_t lastExtractedVfxQuads = 0u;
    uint32_t lastExtractedSpriteSegments = 0u;
    uint32_t lastExtractedSpriteItems = 0u;
    uint32_t uiNovaViewRenderCallbacks = 0u;
    uint32_t uiSlotDrawsLastFrame = 0u;
    uint32_t uiStaleTicketsRejected = 0u;
    uint32_t qualityEvaluatedWindows = 0u;
    uint32_t qualityGpuUnavailableWindows = 0u;
    uint64_t acceptedVfxLocalSteps = 0u;
    uint64_t rejectedVfxAdvances = 0u;
    ErrorCode lastVfxAdvanceError = ErrorCode::Ok;
    // Subset of acceptedVfxLocalSteps drained from existing debt after rejecting a new sample.
    uint64_t backlogOnlyVfxLocalSteps = 0u;

    // TD-025 + TD-019: Auto-mounted capability profile, catalog epoch, and managed project material pipelines.
    presentation::PresentationProfileConfig activeProfileConfig{};
    PresentationValidationCallbacks validationCallbacks{};
    ProjectMaterialRuntimeState* projectMaterialState = nullptr;
    uint64_t monotonicCatalogMountEpoch = 0u;
    uint32_t autoManagedMaterialCount = 0u;
    uint32_t autoReboundMaterialCount = 0u;
    uint32_t rejectedCatalogMountCount = 0u;
    uint32_t rejectedMaterialMountCount = 0u;

    // An unpublished fresh image has no coordinator cache slot. Keep its identity
    // across world changes while the device owns its asynchronous retirement.
    rhi::TextureHandle unpublishedOffscreenTexture{};


    [[nodiscard]] const BatchEntityBinding* FindBatchEntity(uint32_t localRef) const noexcept {
        if (!presentationScene || localRef == 0u || localRef > batchEntities.Size()) return nullptr;
        const auto& entry = batchEntities.Data()[localRef - 1u];
        const auto* node = presentationScene->GetNode(entry.entity);
        return node && node->uuid == entry.uuid ? &entry : nullptr;
    }

    void RefreshBoundSprites() noexcept {
        if (!presentationScene) return;
        size_t kept = 0u;
        for (size_t i = 0u; i < boundSpritePoses.Size(); ++i) {
            const auto& pose = boundSpritePoses.Data()[i];
            auto& draw = activeSpriteDraws.Data()[i];
            const Transform2D previous = draw.worldTransform;
            if (!ResolveSpritePose(*presentationScene, pose, draw)) {
                if (!presentationScene->IsAlive(pose.target)) continue;
            } else {
                const auto& next = draw.worldTransform;
                if (next.m00 != previous.m00 || next.m01 != previous.m01 || next.m02 != previous.m02 ||
                    next.m10 != previous.m10 || next.m11 != previous.m11 || next.m12 != previous.m12) {
                    // A finite tween sample can still overflow the cropped corners or extent.
                    // Hold only this transform. Visibility, tint and other bindings advance normally.
                    const auto resolved = spriteCache.ResolveImageRef(draw.image);
                    Rect2 bounds{};
                    if (!resolved.IsReady() || !::nova::presentation::sprites::ComputeSpriteWorldBounds(
                            resolved.source, next, draw.style, bounds)) {
                        draw.worldTransform = previous;
                    }
                }
            }
            if (i != kept) {
                boundSpritePoses.Data()[kept] = pose;
                activeSpriteDraws.Data()[kept] = draw;
            }
            ++kept;
        }
        while (boundSpritePoses.Size() > kept) {
            boundSpritePoses.PopBack();
            activeSpriteDraws.PopBack();
        }
    }

    // Vendor pages share storage with project textures but have separate lifetimes.
    [[nodiscard]] bool IsPrivateTexture(uint64_t id) const noexcept {
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
        return spineActors && spineActors->OwnsPageTexture(id);
#else
        (void)id;
        return false;
#endif
    }

    explicit LivePresentationBundle(AllocatorContext alloc) noexcept
        : allocator(alloc),
          sceneComponentRegistry(alloc),
          batchEntities(alloc),
          decodedNef1Plans(alloc),
          decodedNef1Guids(alloc),
          liveVfxSlots(alloc),
          cpuVfxExtractScratch{Array<vfx::VfxOutputExtractionView>(alloc), Array<vfx::VfxQuadInstanceCpu>(alloc),
                               Array<vfx::VfxTrailPointCpu>(alloc), 1u, 0u},
          trailMesh(alloc),
          catalogTextures(alloc),
          activeSpriteDraws(alloc),
          boundSpritePoses(alloc),
          spritePlanScratch{::nova::presentation::sprites::ViewportExtractionDesc{},
                            Array<::nova::presentation::sprites::SpriteDrawSegment>(alloc),
                            Array<::nova::presentation::sprites::SpriteOrderedDrawRecord>(alloc),
                            Array<render::Instance2D>(alloc), Array<render::Vertex2D>(alloc),
                            Array<uint16_t>(alloc), Array<uint32_t>(alloc),
                            ::nova::presentation::sprites::SpriteExtractionStats{}},
          stagedStepCmds(alloc),
          stagedAssemblyCmds(alloc) {}
};

class ProjectTextureTransaction {
public:
    ProjectTextureTransaction(Renderer2D& renderer, LivePresentationBundle& bundle, const SceneWorld* scene) noexcept
        : m_renderer(renderer), m_bundle(bundle), m_scene(scene), m_catalog(bundle.allocator) {}
    ~ProjectTextureTransaction();
    ProjectTextureTransaction(const ProjectTextureTransaction&) = delete;
    ProjectTextureTransaction& operator=(const ProjectTextureTransaction&) = delete;

    [[nodiscard]] Result<void> PrepareCatalog(const asset::PresentationCatalog& catalog,
                                               Span<const uint8_t> payload) noexcept;
    [[nodiscard]] Result<void> PrepareOverride(uint64_t id, uint32_t width, uint32_t height,
                                               Span<const uint8_t> pixels, bool premultiplied) noexcept;
    [[nodiscard]] Result<void> PrepareRemoval(uint64_t id) noexcept;
    void Commit() noexcept;

private:
    [[nodiscard]] Result<void> Begin() noexcept;
    [[nodiscard]] Result<void> Stage(uint64_t guid, uint32_t variant, uint64_t contentVersion,
                                      uint32_t width, uint32_t height, Span<const uint8_t> pixels,
                                      bool premultiplied) noexcept;
    [[nodiscard]] Result<void> RemoveBinding(uint64_t guid) noexcept;

    Renderer2D& m_renderer;
    LivePresentationBundle& m_bundle;
    const SceneWorld* m_scene;
    Array<CatalogTextureEntry> m_catalog;
    uint64_t m_explicitId = 0u;
    bool m_active = false;
};

[[nodiscard]] Result<void> RefreshProjectTextureBindings(Renderer2D& renderer, LivePresentationBundle& bundle) noexcept;

[[nodiscard]] Result<Vec2> SampleLiveVfxAnchor(LivePresentationBundle& b, const LiveVfxSlot& slot) noexcept;

// Order-preserving compaction for inactive/finished VFX slots so deterministic
// draw ordering is preserved and Shared<Nef1Plan> leases drop immediately on exit (TD-024/TD-028).
inline void ReclaimInactiveVfxSlots(LivePresentationBundle& b) noexcept {
    size_t write = 0u;
    for (size_t read = 0u; read < b.liveVfxSlots.Size(); ++read) {
        auto& slot = b.liveVfxSlots.Data()[read];
        if (!slot.active || (slot.gpu.Active() ? slot.gpu.Finished() : slot.instance.IsFinished())) {
            slot.active = false;
            continue;
        }
        if (write != read) {
            b.liveVfxSlots.Data()[write] = std::move(slot);
        }
        ++write;
    }
    while (b.liveVfxSlots.Size() > write) {
        b.liveVfxSlots.PopBack();
    }
}

struct LivePresentationRuntime {
    Unique<LivePresentationBundle> bundle;
    bool hostRegistered = false;

    LivePresentationRuntime() noexcept = default;
    ~LivePresentationRuntime() noexcept;
    LivePresentationRuntime(const LivePresentationRuntime&) = delete;
    LivePresentationRuntime& operator=(const LivePresentationRuntime&) = delete;
};

// Optional per-project table. No requests or table storage for synchronous callers.
struct ScriptLevelReads {
    explicit ScriptLevelReads(AllocatorContext allocator) noexcept : assets(allocator) {
        status.phase = ScriptLevelReadPhase::Idle;
    }
    struct Entry {
        uint32_t id = 0u;
        char scene[48]{};
        char path[256]{};
        uint32_t size = 0u;
        presentation::LayoutDigest32 digest{};
    };
    struct Intent {
        uint32_t id = 0u;
        char scene[48]{};
        bool resume = false;
    };
    Array<Entry> assets;
    Intent staged{};
    const Entry* selected = nullptr;
    ScriptLevelReadStatus status{};
    RuntimeAsyncReadTicket retire{};
    bool resume = false;
    bool dispatching = false;
    bool applying = false;
    bool held = false;
    char lastScene[48]{};

    [[nodiscard]] bool Pending() const noexcept {
        return status.phase == ScriptLevelReadPhase::Queued || status.phase == ScriptLevelReadPhase::Reading ||
               status.phase == ScriptLevelReadPhase::Ready;
    }
    [[nodiscard]] bool Current(RuntimeAsyncReadTicket t) const noexcept {
        const auto& last = status.ticket;
        return status.phase == ScriptLevelReadPhase::Reading && last.session == t.session &&
               last.world == t.world && last.request == t.request && last.version == t.version;
    }
    void Finish(ErrorCode error) noexcept {
        status.error = error;
        status.phase = error == ErrorCode::Ok ? ScriptLevelReadPhase::Applied :
                       error == ErrorCode::Canceled ? ScriptLevelReadPhase::Canceled : ScriptLevelReadPhase::Failed;
    }
    void Invalidate() noexcept {
        staged = {};
        held = false;
        if (!applying && Pending()) {
            if (status.phase == ScriptLevelReadPhase::Reading) retire = status.ticket;
            Finish(ErrorCode::Canceled);
        }
    }
    void Stage(uint32_t level, StringView scene, bool fromPaused) noexcept {
        staged.id = level;
        CopyUtf8(staged.scene, sizeof(staged.scene), scene);
        staged.resume = fromPaused;
    }
    // No I/O, allocation or producer callback in the commit path.
    void Publish() noexcept {
        if (!staged.id) {
            held = false;
            return;
        }
        const Intent next = staged;
        staged = {};
        const bool same = status.target == next.id && StringView(lastScene) == next.scene;
        const bool repeat = same && held && !next.resume;
        held = true;
        if (Pending() && same) {
            resume |= next.resume;
            return;
        }
        // A held gameplay trigger may ask every tick. Re-arm on a committed
        // step without this request, or on an explicit paused-menu action.
        if (repeat && (status.phase == ScriptLevelReadPhase::Failed ||
                       status.phase == ScriptLevelReadPhase::Canceled)) return;
        if (Pending()) {
            Invalidate();
            held = true;
            ++status.superseded;
        }
        ++status.sequence;
        status.ticket = {};
        status.target = next.id;
        CopyUtf8(lastScene, sizeof(lastScene), next.scene);
        selected = nullptr;
        for (const Entry& entry : assets) {
            if (entry.id == next.id && StringView(entry.scene) == next.scene) {
                selected = &entry;
                break;
            }
        }
        if (!selected) {
            Finish(ErrorCode::NotFound);
            return;
        }
        resume = next.resume;
        status.phase = ScriptLevelReadPhase::Queued;
        status.error = ErrorCode::Ok;
    }
};

} // namespace nova::runtime2d::internal

namespace nova::runtime2d {

struct Runtime2DAppImpl {
    // Declare MemoryAccounting, TrackedMemorySession, and domain allocators FIRST so they strictly
    // outlive every subsystem member.
    AllocatorContext parentAllocator{};
    void* monotonicClockContext = nullptr;
    uint64_t (*monotonicClockNs)(void* ctx) noexcept = nullptr;
    mutable std::atomic<uint64_t> fallbackClockNs{0u};

    MemoryAccounting::HistogramStorage memHistograms{};
    MemoryAccounting memLedger{memHistograms};
    TrackedMemorySession memSession;
    MemoryDomainId domRoot = kInvalidMemoryDomain;
    MemoryDomainId domRuntime = kInvalidMemoryDomain;
    MemoryDomainId domRender = kInvalidMemoryDomain;
    MemoryDomainId domUi = kInvalidMemoryDomain;
    MemoryDomainId domJobs = kInvalidMemoryDomain;
    bool domainsReady = false;
    bool implBodyAccounted = false;
    bool implBodyDeregisterFault = false;
    size_t implObjectBytes = 0u;
    bool subsystemsShutDown = false;
    bool mountingPackage = false;
    bool updatingSurface = false;
    bool cancelPackageMount = false;
    mutable TrackedMemorySnapshot memSnapScratch{};

    internal::TrackedDomainAllocator runtimeDomainAlloc;
    internal::TrackedDomainAllocator renderDomainAlloc;
    internal::TrackedDomainAllocator uiDomainAlloc;
    internal::TrackedDomainAllocator jobsDomainAlloc;

    AllocatorContext allocator{};
    AllocatorContext renderAllocator{};
    AllocatorContext uiAllocator{};
    AllocatorContext jobsAllocator{};

    // Diagnostics (zero-STL, C23-01)
    diag::StructuredLogger logger{};
    diag::FailureCaptureBuffer failureCapture{};
    diag::CrashMarkerRecord crashMarker{};
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    diag::FrameProfiler frameProfiler{};
#endif
    uint64_t runtimeSessionId = 1u;
    char buildIdStorage[64]{};
    bool explicitSessionIdentity = false;
    uint64_t presentFrameId = 0u;

    // Platform host services & Kernel
    Unique<internal::ScriptLevelReads> scriptLevels;
    Unique<internal::RuntimeHostServices> hostServices;
    pal::FrameClock frameClock{};
    Unique<EngineApp> kernel;

    // Authoritative subsystems
    rhi::IDevice* device = nullptr;
    rhi::TextureViewHandle overrideColorView{};
    bool deviceLost = false;
    uint64_t pendingDeviceRecoveryGen = 0u;
    uint64_t pendingSuspendHostUs = 0u;
    Result<void> lastReleaseKeysResult = Result<void>::Success();
    uint64_t initialRngSeed = UINT64_C(0x9E3779B97F4A7C15);
    uint32_t sceneEntityCapacity = kDefaultSceneEntityCapacity;

    SimulationMode simulationMode = SimulationMode::ScriptDriven;
    ResolvedDriverBinding driverBinding{};
    bool enableCompatibilityEmitter = false;
    internal::ScriptDrivenSimulation scriptDrivenSim;
    IGameSimulation* activeSim = nullptr;
    IScriptHost2D* scriptHost = nullptr;
    void* postUpdatePluginContext = nullptr;
    Result<void> (*postUpdatePluginHook)(void* ctx, uint64_t attemptTick) noexcept = nullptr;
    void* visibilityJobHookContext = nullptr;
    Result<void> (*visibilityJobHook)(void* ctx, uint64_t attemptTick, uint32_t actorIndex) noexcept = nullptr;

    uint32_t width = 640u;
    uint32_t height = 384u;
    float dpr = 1.0f;
    float maxDpr = 2.0f;
    camera::ScaleMode scaleMode = camera::ScaleMode::Expand;
    camera::SafeAreaPolicy safeAreaPolicy = camera::SafeAreaPolicy::WorldFullBleed_UIInset;
    camera::SafeAreaInsets safeAreaInsets{};
    double fixedDt = kDefaultFixedDt;
    bool headless = false;

    // Scene / Jobs / Input / Camera / Localization / VFX / Render2D
    Unique<WorldManager> worldManager;
    Unique<scene::SyncPlanner> syncPlanner;
    WorldKey activeWorldKey = 0u;
    uint64_t worldDataVersion = 1u;
    Unique<jobs::Batch> workerPassBatch;
    uint64_t jobRequestSeq = 0u;
    uint64_t jobsDispatched = 0u;
    uint64_t jobsCompleted = 0u;
    uint32_t visibilityJobGrain = 64u;

    // Heap-backed visibility arrays (supports >= 512 entities, ZERO stack spike!)
    struct VisibilityInput {
        bool active = false;
        Transform2D world = Transform2D::Identity();
        float width = 0.0f;
        float height = 0.0f;
    };
    Array<VisibilityInput> frozenVisibilityActors;
    Array<ActorVisibilityResult> actorVisibility;
    uint32_t actorVisibilityCount = 0u;
    uint64_t lastVisibilityHash = 0u;
    Array<ActorVisibilityResult> candidateActorVisibility;
    uint32_t candidateActorVisibilityCount = 0u;
    uint64_t candidateVisibilityHash = 0u;
    bool candidateVisibilityValid = false;
    bool visibilityReadyForFrame = false;

    Array<ActorVisibilityResult> visualVisibility;
    uint32_t visualVisibilityCount = 0u;
    uint64_t visualVisibilityHash = 0u;
    VisibilityPassStats fixedVisibilityStats{};
    VisibilityPassStats candidateFixedVisibilityStats{};
    VisibilityPassStats visualVisibilityStats{};
    uint64_t nextFixedVisSeq = 0u;
    uint64_t nextVisualVisSeq = 0u;

    // Heap-backed scratch buffers for deterministic job pass & SceneWorld sync/rollback (zero WASM stack bloat!)
    Array<uint32_t> jobScratchInputs;
    Array<uint32_t> jobScratchValues;
    Array<jobs::Fact> jobScratchFacts;
    Array<scene::EntitySpec> syncSpecsScratch;
    Array<internal::SceneEntityBackup> stepEntityBackup;
    nova::scene::StepCheckpoint stepCheckpoint{};
    Array<render::SceneSpriteBinding> extractBindingsScratch;
    Array<uint32_t> extractIndicesScratch;
    Array<render::SceneSpriteBinding> visibleBindingsScratch;

    InputSystem2D input;
    input::ContextToken pauseContextToken{};
    uint64_t modalBarrierChangeCount = 0u;
    uint64_t uiRouteSeq = 0u;
    bool hudPressActive = false;
    bool hudPressClickEligible = false;
    uint64_t hudPressPointerId = 0u;
    bool hudPressIsTouch = false;
    // Generic Web primary and typed touch may share a number even before
    // routing starts. Include one candidate beyond the router's capture limit
    // so the router owns its normal overflow and resynchronisation boundary.
    struct PrimaryOrigin {
        uint64_t pointer = 0u;
        input::DeviceId device{};
    };
    FixedArray<PrimaryOrigin, input::kMaxCaptures + 1u> primaryOrigins{};
    uint64_t primaryOriginResyncs = 0u;
    Vec2 hudPressStartDesign{};
    uint64_t hudPressSurfaceVersion = 0u;
    uint64_t hudPressLocaleGen = 0u;
    uint32_t hudPressWindowDepth = 0u;
    uint64_t hudPressWorldKey = 0u;

    camera::ScreenAdapter screenAdapter{};
    camera::Camera2DSystem camera{};
    camera::Camera2DSystem stepCameraBackup{};
    camera::CameraViewCache2D cameraViewCache{camera};

    Unique<i18n::LocalizationServer> loc;
    Array<internal::RegisteredLocaleTable> registeredLocales;

    Array<internal::ProjectAtlasPage> projectAtlases;
    Array<internal::VfxProjectTextureAlias> vfxProjectTextures;
    vfx::VfxSystem vfxSystem{};
    CanvasQuadOutput2D vfxQuadOut;
    CanvasTrailOutput2D vfxTrailOut;
    vfx::EffectInstanceHandle vfxHandle{};
    vfx::LoadedEmitterAsset loadedVfxEmitter{};
    bool hasLoadedVfxEmitter = false;
    vfx::LoadedEffectAsset loadedVfxEffect{};
    bool hasLoadedVfxEffect = false;
    VfxOutputResourceSet vfxOutputSet{};
    uint64_t vfxOutputGeneration = 0u;
    bool failNextVfxRebuildForTest = false;
    bool vfxPositionOverrideActive = false;
    Vec2 vfxPositionOverride{};
    VfxRenderStats lastVfxRenderStats{};

    Renderer2D renderer;
    AssetTrimReport assetTrim{};
    render::CanvasComposer composer;
    render::Graphics2D graphics;
    render::Batcher2D batcher;
    RenderFrameStats lastRenderStats{};
    RuntimeFrameResult lastFrameResult{};
    Runtime2DApp::SubmittedUiLayout extractedUiLayout{};
    Runtime2DApp::SubmittedUiLayout submittedUiLayout{};
    RuntimeClockState lastClockState{};
    bool presentingExplicitTick = false;
    ExtractedFrameSnapshotInfo lastExtractedSnapshot{};
    RenderStageCostStats lastRenderStageCostStats{};
    UiRenderCostStats lastUiRenderCostStats{};
    uint64_t nextExtractSeq = 0u;
    uint64_t totalUiBatchNotifications = 0u;
    bool extractedFrameReady = false;
    bool extractedUiFrameBegun = false;
    bool extractedUiPresentationPrepared = false;
    uint32_t extractedUiNovaViewCallbacks = 0u;
    rhi::TextureViewHandle extractedTargetOverride{};
    uint64_t extractedUiGraphicsCpuBefore = 0u;
    uint64_t extractedUiGraphicsCpuAfter = 0u;
    bool failNextExtractForTest = false;

    // 4-clock / frame state & recovery
    FixedStepFrameReport lastFrameReport{};
    bool worldQuarantined = false;
    bool hasRecoveryError = false;
    Error recoveryError{};
    uint64_t committedStepCount = 0u;
    uint64_t rolledBackStepCount = 0u;
    uint32_t lastStepActorCount = 0u;
    uint32_t lastStepStructureChanges = 0u;
    uint64_t lastStepCandidateBytes = 0u;
    uint64_t lastStepJobWaitNs = 0u;

    // Lightweight world metadata + rollback backup (ZERO 6x WorldSnapshotData copies on hot path!)
    internal::WorldMetaState meta{};
    internal::WorldMetaState stepBackupMeta{};
    internal::WorldMetaState candidateMeta{};
    Unique<WorldSnapshotData> legacySimScratch;
    Unique<internal::ScriptWorldContextAdapter> scriptWorldCtx;

    ScriptFieldKV stepScriptBackup[kMaxScriptFields]{};
    uint32_t stepScriptBackupCount = 0u;
    bool stepHasScriptBackup = false;
    bool stepScriptMutated = false;
    uint64_t stepInputTick = 0u;
    bool stepInputBegun = false;
    bool stepSceneSynced = false;
    bool stepCameraStepped = false;
    bool stepVfxPrepared = false;
    vfx::FixedStepBurst stepBursts[internal::kMaxStagedVfxEvents]{};
    uint32_t stepBurstCount = 0u;
    bool stepLocaleChanged = false;
    bool stepWasRestart = false;
    bool stepActive = false;
    bool uiRefreshPendingAfterCommit = false;
    bool pendingPauseRequest = false;
    bool pendingPauseValue = false;

    SimulationInput currentStepInput{};
    ScriptTickOutput lastScriptOut{};
    ScriptTickOutput candidateScriptOut{};
    bool pendingUiAction = false;
    bool pendingUiLocaleToggle = false;
    bool pendingUiRestart = false;

    internal::StagedScriptUiActionRecord scriptUiRecords[internal::kMaxBufferedUiActions]{};
    internal::StagedScriptUiActionRecord stagedStepUiRecords[internal::kMaxBufferedUiActions]{};
    uint32_t pendingUiActionQueue[internal::kMaxBufferedUiActions]{};
    uint32_t pendingUiActionCount = 0u;
    uint32_t stagedStepUiActions[internal::kMaxBufferedUiActions]{};
    uint32_t stagedStepUiActionCount = 0u;
    bool stepUiActionsStaged = false;

    internal::CandidateWorldTransition stagedTransition{};

    struct HudText {
        char title[96]{};
        char level[64]{};
        char score[64]{};
        char status[64]{};
        char action[64]{};
        char locale[64]{};
        char restart[64]{};
    } hudText{};

    struct TextOnlyLocaleConsumer final : i18n::ICheckedLocaleConsumer {

        Result<void> PrepareLocale(const i18n::LocaleSnapshot& candidate, const i18n::LocaleSnapshot&) noexcept override;
        Result<void> ValidateBeforeCommit(const i18n::LocaleSnapshot&) noexcept override {
            return Result<void>::Success();
        }
        void CommitLocale(const i18n::LocaleSnapshot& candidate) noexcept override {
            m_appliedGeneration = candidate.generation;
        }
        void RollbackLocale(const i18n::LocaleSnapshot&) noexcept override {}
        uint64_t AppliedGeneration() const noexcept override { return m_appliedGeneration; }
        Error RecoveryError() const noexcept override { return Error{}; }

    private:
        uint64_t m_appliedGeneration = 0u;
    };
    TextOnlyLocaleConsumer textOnlyLocaleConsumer;
    bool textOnlyLocaleAttached = false;

    bool uiEnabled = false;
    bool inlineHudPending = false;
    bool legacyHudFixtureEnabled = false;
    PrepareHudLocaleFn prepareHudLocale = nullptr;
    void* hudUserData = nullptr;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    ui::UiSystem uiSystem;
    ui::UiWindowStack uiWindowStack;
    ui::UiActionEvent uiActionScratch[internal::kMaxBufferedUiActions]{};
    Array<ui::UiWindowPrepareTicket> preparingWindows;
    ui::IGlyphRasterizer* activeRasterizer = nullptr;
#if defined(__EMSCRIPTEN__)
    Unique<ui::WebCanvasGlyphRasterizer> ownedWebRasterizer;
#elif !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    Unique<ui::DesktopGlyphRasterizer> ownedDesktopRasterizer;
#endif
    ui::UiContextHandle uiCtx{};
    [[nodiscard]] Result<void> ApplyUiViewport(const camera::ScreenAdapter& adapter) noexcept;
    Array<char> hudRmlBuffer;
    Array<char> hudCandidateRmlOverride;
    bool hudLastFieldFaultForTest = false;
    uint32_t lastLocalePrepareBoundWrites = 0u;
    bool windowStackLocaleAttached = false;
    Span<const UiWindowLocaleReloadItem> pendingWindowLocaleOverrides{};
    // Borrowed only during synchronous LocalizationServer::SetActiveLocale.
    const i18n::LocaleSnapshot* pendingWindowLocaleSnapshot = nullptr;

    class RuntimeWindowStackLocaleConsumer final
        : public ui::UiWindowStackLocaleConsumer<i18n::ICheckedLocaleConsumer, i18n::LocaleSnapshot> {
    public:
        RuntimeWindowStackLocaleConsumer(ui::UiWindowStack& stack, Runtime2DAppImpl& owner) noexcept
            : UiWindowStackLocaleConsumer(stack), m_app(owner) {}

    protected:
        Result<void> BuildRefreshRequest(const i18n::LocaleSnapshot& candidate, const i18n::LocaleSnapshot&,
                                         ui::UiLocaleRefreshRequest& outRequest) noexcept override;
        Result<void> ValidateOwner(const i18n::LocaleSnapshot&) noexcept override;

    private:
        Runtime2DAppImpl& m_app;
        FixedArray<ui::UiWindowReloadSpec, ui::UiWindowStack::kMaxWindowStackDepth> m_overrideSpecs{};
        uint32_t m_overrideCount = 0u;
        uint64_t m_stagedWorldKey = 0u;
    };
    Unique<RuntimeWindowStackLocaleConsumer> windowStackLocaleConsumer;
#endif

#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
    struct DevProbePresentationAdapter final : public probe::Presentation, public probe::WorldStateSource {
        Runtime2DAppImpl* app = nullptr;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        ui::UiDomSnapshot dom{};
#endif
        Array<probe::Element> elems;
        Array<probe::ObservedEntity> observedEntities;
        explicit DevProbePresentationAdapter(Runtime2DAppImpl* owner) noexcept
            : app(owner), elems(owner->allocator), observedEntities(owner->allocator) {}
        probe::Layout Query(probe::ViewState) override;
        probe::WorldSnapshotView QueryWorld() override;
    };

    struct DevProbeGpuCaptureAdapter final : public probe::GpuCaptureSource {
        Runtime2DAppImpl* app = nullptr;
        AllocatorContext allocator{};
        DevObservationFaultMode faultMode = DevObservationFaultMode::None;
        probe::GpuCaptureRequest pendingReq{};
        uint64_t lastSubmittedFrameId = 0u;
        uint64_t activePendingDeviceEpoch = 0u;
        uint64_t activePendingTaskId = 0u;
        bool pendingValid = false;
        Array<uint8_t> pendingRgba;
        uint32_t pendingWidth = 0u;
        uint32_t pendingHeight = 0u;

        DevProbeGpuCaptureAdapter(Runtime2DAppImpl* owner, AllocatorContext alloc) noexcept
            : app(owner), allocator(alloc), pendingRgba(alloc) {}
        probe::CaptureSource Source() const noexcept override;
        bool SupportsReadback() const noexcept override;
        uint64_t DeviceEpoch() const noexcept override;
        uint64_t LastSubmittedFrameId() const noexcept override { return lastSubmittedFrameId; }
        Result<void> SubmitGpuCapture(const probe::GpuCaptureRequest& req) override;
        Result<probe::Pixels> PollGpuCapture(uint64_t taskId) override;
        void CancelGpuCapture(uint64_t taskId) noexcept override;
    };

    Unique<DevProbePresentationAdapter> devProbePresentation;
    Unique<DevProbeGpuCaptureAdapter> devProbeGpuCapture;
    Unique<probe::LocalProbe> devProbe;
    bool devProbeActive = false;
    uint64_t devProbeBundleDigest = 0u;
    uint64_t devProbeStaleRejected = 0u;
    uint64_t devProbeLastFrameId = 0u;
    // Router records run during Pump, including PumpOnly. Only successful fixed steps publish.
    // Neither this watermark nor capture pairing belongs to authoritative state or replay.
    uint64_t devPumpedRaw = 0u;
    uint64_t devCandidateRaw = 0u;
    uint64_t devCommittedRaw = 0u;
    uint64_t devExtractedHash = 0u;
    uint64_t devExtractedRaw = 0u;
    uint64_t devPresentedExtract = 0u;
#endif

    // Error / canonical hash
    bool hasStepError = false;
    bool hasRenderError = false;
    Error lastStepError{};
    char lastFatalError[256]{};
    uint64_t worldStateHash = 0u;

    // P23 Closeout Stream 1: lazily-allocated live presentation runtime (0 startup allocations for legacy callers).
    internal::LivePresentationRuntime livePresentation;
    LiveVfxBackend liveVfxBackend{};
    presentation::PresentationProfileConfig configuredPresentationProfile{true, false, false, false, {}, {}, {}};
    bool presentationProfileConfigured = false;
    PresentationValidationCallbacks configuredPresentationValidation{};

    explicit Runtime2DAppImpl(AllocatorContext parentAlloc, void* clockCtx,
                              uint64_t (*clockFn)(void*) noexcept) noexcept;
    ~Runtime2DAppImpl() = default;

    // Shared internal helpers implemented across the 5 TUs
    [[nodiscard]] SceneWorld* ActiveSceneWorld() noexcept {
        return (worldManager && activeWorldKey != 0u) ? worldManager->Find(activeWorldKey) : nullptr;
    }
    [[nodiscard]] const SceneWorld* ActiveSceneWorld() const noexcept {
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
    static uint64_t SampleClockStatic(void* raw) noexcept {
        return raw != nullptr ? static_cast<const Runtime2DAppImpl*>(raw)->SampleMonotonicNs() : 0u;
    }
    [[nodiscard]] uint64_t SampleMonotonicNs() const noexcept;
    [[nodiscard]] uint64_t SampleMonotonicMs() const noexcept { return SampleMonotonicNs() / UINT64_C(1000000); }
    void LogEvent(diag::LogLevel level, StringView category, StringView locKey, StringView msg,
                  ErrorCode code = ErrorCode::Ok) noexcept;

    // Lifecycle & recovery (runtime_app.cpp)
    void DiscardRolledBackInputCandidate() noexcept;
    void EnterWorldQuarantine(Error primaryErr, Error recErr) noexcept;
    void ClearWorldQuarantine() noexcept;
    void ClearTransientError() noexcept;
    void SyncLastFrameReportFromKernel() noexcept;
    void DisableDevObservationImpl() noexcept;
    void SyncDevObservationWorldReset(uint64_t seed) noexcept;
    static void OnHostReleaseKeysStatic(void* userData) noexcept;
    void HandleHostReleaseKeys() noexcept;

    // Simulation, SceneWorld truth source, unified transitions & visibility (runtime_app_sim.cpp)
    [[nodiscard]] Result<uint64_t> ExecuteDeterministicJobBatch(uint32_t itemCount, uint32_t grain) noexcept;
    [[nodiscard]] Result<uint64_t> ExecuteVisibilityPass(const SceneWorld& scene,
                                                         const camera::Camera2DSystem& sourceCamera,
                                                         camera::CameraSample sample, uint64_t simTick,
                                                         bool invokeTestHook,
                                                         Array<ActorVisibilityResult>& outResults,
                                                         uint32_t& outCount, uint64_t& outHash,
                                                         VisibilityPassStats& outStats) noexcept;
    void PublishCandidateVisibilityForActiveWorld() noexcept;

    [[nodiscard]] Result<void> ValidateWorldSnapshot(const WorldSnapshotData& snap) const noexcept;
    [[nodiscard]] Result<void> PopulateSceneWorldFromSnapshot(SceneWorld& world,
                                                              const WorldSnapshotData& snap) noexcept;
    [[nodiscard]] Result<void> ExportSceneWorldToSnapshot(const SceneWorld& world,
                                                          const internal::WorldMetaState& srcMeta,
                                                          WorldSnapshotData& outSnap,
                                                          bool rejectOverCapacity) const noexcept;
    [[nodiscard]] Result<void> CaptureStepEntityBackup(const SceneWorld& world) noexcept;
    [[nodiscard]] Result<void> RestoreStepEntityBackup(SceneWorld& world) noexcept;
    [[nodiscard]] Result<void> ApplyStagedScriptOpsToScene(SceneWorld& world, internal::WorldMetaState& targetMeta,
                                                           const internal::ScriptWorldContextAdapter& ctx) noexcept;
    [[nodiscard]] Result<void> PrepareStagedScriptUiOps(const internal::ScriptWorldContextAdapter& ctx,
                                                        internal::WorldMetaState& targetMeta,
                                                        internal::StagedUiTransaction& outTx) noexcept;
    [[nodiscard]] Result<void> CommitStagedUiTransaction(internal::StagedUiTransaction& tx,
                                                         internal::WorldMetaState& targetMeta) noexcept;
    void CancelStagedUiTransaction(internal::StagedUiTransaction& tx) noexcept;
    [[nodiscard]] Result<void> ApplyStagedScriptUiOps(const internal::ScriptWorldContextAdapter& ctx,
                                                      internal::WorldMetaState& targetMeta) noexcept;

    // Unified candidate world transition pipeline (LoadLevel, StagedRestartInStep, ApplyWorldSnapshot)
    [[nodiscard]] Result<void> PrepareCandidateWorldTransition(
        internal::CandidateWorldTransition& outTrans, const internal::WorldMetaState& candidateMeta,
        const WorldSnapshotData* snapshotActors, bool runScriptReset, bool resetVfxToZero,
        uint64_t restoredVfxSteps, bool switchLocaleNow, bool deferCommit) noexcept;
    void CommitCandidateWorldTransitionNoFail(internal::CandidateWorldTransition& trans) noexcept;
    void AbortCandidateWorldTransition(internal::CandidateWorldTransition& trans, Error primaryErr) noexcept;

    [[nodiscard]] Result<void> LoadLevelTransactional(uint32_t levelId, StringView sceneName) noexcept;
    [[nodiscard]] Result<void> PrepareStagedRestartInStep(uint32_t levelId, StringView sceneName) noexcept;
    [[nodiscard]] Result<void> ApplyWorldSnapshotTransactional(const WorldSnapshotData& candidate) noexcept;

    [[nodiscard]] Vec2 ResolveVfxAnchorForMeta(const internal::WorldMetaState& m) const noexcept;
    [[nodiscard]] Result<void> StepCameraForCurrentDriver(internal::WorldMetaState& targetMeta, float dt) noexcept;
    [[nodiscard]] Result<void> SpawnCandidateVfx(uint64_t targetWorldKey, float px, float py,
                                                 uint32_t& outGeneration,
                                                 const vfx::CompiledEmitter* overrideEmitter = nullptr) noexcept;
    void CommitCandidateVfx(uint64_t committedWorldKey, uint32_t pendingGeneration,
                            uint64_t restoredSteps, VfxOutputResourceSet&& prepared) noexcept;
    void CancelCandidateVfx(uint32_t& pendingGeneration) noexcept;
    [[nodiscard]] rhi::TextureHandle ResolveVfxTexture(StringView key) const noexcept;
    [[nodiscard]] bool VfxUsesProjectTexture(uint64_t id) const noexcept;
    void ForgetVfxProjectTexture(uint64_t id) noexcept;
    void RefreshVfxProjectTexture(uint64_t id) noexcept;
    void RefreshVfxSpriteAtlas() noexcept;
    [[nodiscard]] Result<void> PrepareVfxOutputSet(VfxOutputResourceSet& candidate,
                                                   uint32_t instGen,
                                                   const vfx::LoadedEffectAsset* effect,
                                                   const vfx::LoadedEmitterAsset* emitter) noexcept;
    void CommitVfxOutputSet(VfxOutputResourceSet&& prepared) noexcept;
    [[nodiscard]] uint64_t RecomputeCanonicalHash() noexcept;
    void AbortStepInStage(Error error, StringView category, StringView locKey,
                          StringView diagOverride = StringView()) noexcept;

    void ClearBufferedUiActions() noexcept;
    void EnqueuePendingUiAction(uint32_t actionId) noexcept;
    void RestoreStagedUiActionsOnRollback() noexcept;

    // Kernel stage & commit/rollback callbacks
    [[nodiscard]] Result<void> SealFixedStep() noexcept;
    [[nodiscard]] Result<void> SealWorldTransition(internal::CandidateWorldTransition& trans) noexcept;
    void OnFixedStepCommit(uint64_t committedTick) noexcept;
    void OnFixedStepRollback(uint64_t committedTick, Stage failedStage, Error firstError) noexcept;
    void StageFirst(float dt) noexcept;
    void FixedDecision(float dt) noexcept;
    void FixedStructuralCommit(float dt) noexcept;
    void FixedHierarchy(float dt) noexcept;
    void FixedGatherInputs(float dt) noexcept;
    void FixedSimulate(float dt) noexcept;
    void StagePostUpdate(float dt) noexcept;

    // P23 live presentation runtime hooks (implemented across runtime_app_ui_assets/sim/render.cpp)
    [[nodiscard]] rhi::PipelineLayoutHandle RendererQuadPipelineLayout() const noexcept {
        return renderer.m_quadPipeLayout;
    }
    [[nodiscard]] rhi::PipelineLayoutHandle RendererMeshPipelineLayout() const noexcept {
        return renderer.m_meshPipeLayout;
    }
    [[nodiscard]] const internal::ProjectAtlasPage* FindProjectAtlas(uint64_t id) const noexcept;
    [[nodiscard]] Result<Rect2> ResolveSpriteUv(const Sprite2DComponent* sprite) const noexcept;
    [[nodiscard]] rhi::TextureHandle ResolveSpriteTexture(uint64_t id) const noexcept {
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
        if (livePresentation.bundle && livePresentation.bundle->IsPrivateTexture(id)) return {};
#endif
        return renderer.ResolveProjectTexture(id);
    }
    void RegisterPresentationHost() noexcept;
    void UnregisterPresentationHost() noexcept;
    [[nodiscard]] Result<internal::LivePresentationBundle*> EnsureLivePresentationReady() noexcept;
    [[nodiscard]] Result<void> PreparePresentationWorld(
        WorldKey key, scene::ComponentRegistry& registry, Unique<scene::PresentationScene>& sceneOut,
        Unique<tween::TweenEngine>& tweensOut) noexcept;
    [[nodiscard]] Result<rhi::TextureHandle> ReserveInitialOffscreenBacking(
        rhi::IDevice& targetDevice, WorldKey world, nova::presentation::targets::LogicalTargetHandle handle,
        uint64_t attempt) noexcept;
    void CommitInitialOffscreenBacking(rhi::TextureHandle reused) noexcept;
    [[nodiscard]] Result<void> PrepareOffscreenRetirement() noexcept;
    void CommitPresentationWorldNoFail(internal::CandidateWorldTransition& trans) noexcept;
    void RetireOffscreenWorldNoFail(WorldKey world) noexcept;
    void ShutdownLivePresentation(bool releaseGpuTextures) noexcept;
    void OnLivePresentationDeviceLost(uint32_t oldGeneration) noexcept;
    void OnLivePresentationDeviceRebound(uint32_t newGeneration, rhi::IDevice* activeDevice = nullptr) noexcept;
    [[nodiscard]] Result<void> PreflightStagedPresentationCommands(
        const internal::ScriptWorldContextAdapter& ctx, WorldKey destination = 0u) noexcept;
    void CommitStagedPresentationCommands(uint64_t committedTick) noexcept;
    void RollbackStagedPresentationCommands() noexcept;
    void AdvanceLivePresentationFrame(const FrameTimeView& ft, bool worldPaused, bool hostBlocked) noexcept;
    [[nodiscard]] Result<void> ExtractLivePresentationWorld(const camera::Camera2DSnapshot& visualCamera) noexcept;
    void RecordLivePresentationFrameTelemetry(uint64_t extractDurationNs) noexcept;

    // Render & surface (runtime_app_render.cpp)
    [[nodiscard]] Result<void> ConfigureScreenAdapter() noexcept;
    void StageUpdate(float dt) noexcept;
    void DiscardExtractedCandidateFrame() noexcept;
    [[nodiscard]] Result<void> StageExtractImpl(rhi::TextureViewHandle targetOverride) noexcept;
    [[nodiscard]] Result<void> StageRenderImpl() noexcept;
    [[nodiscard]] Result<void> ExtractAndRender(rhi::TextureViewHandle targetOverride) noexcept;
    void StageExtract(float dt) noexcept;
    void StageRender(float dt) noexcept;
    void StageLast(float dt) noexcept;

    // Input & UI routing (runtime_app_input.cpp & runtime_app_ui_assets.cpp)
    input::ContextGroupId modalInputGroup = 0u;
    input::ContextToken reservedModalActions{};
    void CancelHudPress() noexcept;
    void DrainPausedHudActions() noexcept;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    void DiscardPausedUiActions() noexcept;
    [[nodiscard]] Result<void> DispatchPausedScriptUi() noexcept;
#endif
    void OnModalBarrierChanged(bool modalActive, int32_t barrierIndex) noexcept;
    static void OnWindowStackCancelTarget(void* userData, uint64_t targetId) noexcept;
    static void OnWindowStackCancelAllCaptures(void* userData, bool uiOnly) noexcept;
    static void OnWindowStackModalBarrierChanged(void* userData, bool modalActive, int32_t barrierIndex) noexcept;
    static uint64_t RouteHitTestCallback(void* userData, Vec2 designPos) noexcept;
    static void RoutePointerCallback(void* userData, const input::PointerEvent& ev) noexcept;

    [[nodiscard]] Result<void> SwitchLocaleTransactional(
        StringView nextLocale, Span<const UiWindowLocaleReloadItem> windowOverrides = {}) noexcept;
    [[nodiscard]] Result<void> RegisterLocaleCsvInternal(StringView localeTag, StringView csvUtf8) noexcept;
    [[nodiscard]] Result<void> RefreshLocalizedHudStrings() noexcept;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    static void OnWindowStackExternalTextureInvalidated(void* userData,
                                                        const ui::UiTextureInvalidationEvent& ev) noexcept;
    static bool ResolveLocaleTextCallback(void* userData, StringView localeTag, StringView key,
                                          StringView& outText) noexcept;
    [[nodiscard]] Result<ui::UiWindowPrepareTicket> BeginWorldWindow(const ui::UiWindowDesc& desc,
                                                                     bool preload) noexcept;
    void OnWindowWorldChanged() noexcept;

    // Match InputSystem2D's tracked keyboard range. UI can consume a Down
    // before the router sees it, even if that document is later destroyed.
    uint64_t uiConsumedKeys[8]{};
#endif
};

} // namespace nova::runtime2d
