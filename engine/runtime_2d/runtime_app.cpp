#include "runtime_app_internal.hpp"

#include "asset_manager.hpp"
#include "display_metrics.hpp"
#include "haptics.hpp"
#include "presentation/sprites/sprite_types.hpp"
#include "png_decoder_2d.hpp"
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
#include "accounting/host_memory_trim.hpp"
#include "accounting/memory_residency.hpp"
#endif

namespace nova::runtime2d {

#if NOVA_DIAG_ENABLE_HEAVY_TRACE
[[nodiscard]] bool QueryRuntime2DMemoryResidencyReport(const Runtime2DApp& app,
                                                       MemoryDomainResidencyReport& outReport) noexcept;
[[nodiscard]] asset::AssetManager::ResidencyBreakdown QueryRuntime2DAssetResidencyBreakdown(
    const Runtime2DApp& app) noexcept;
#endif

using namespace internal;

namespace internal {
[[nodiscard]] Result<void> CreateRuntimeJobPipelineState(Runtime2DAppImpl& impl, int32_t configuredPolicy,
                                                         uint32_t visibilityGrain, uint32_t transformGrain,
                                                         uint32_t entityCapacity) noexcept;
void DestroyRuntimeJobPipelineState(Runtime2DAppImpl& impl) noexcept;
void UpdateRuntimeJobPipelineConfig(Runtime2DAppImpl& impl, int32_t configuredPolicy, uint32_t visibilityGrain,
                                    uint32_t transformGrain) noexcept;
[[nodiscard]] RuntimeJobDiagnostics BuildRuntimeJobDiagnostics(const Runtime2DAppImpl& impl) noexcept;

[[nodiscard]] Result<void> CreateRuntimeAssetMemoryState(Runtime2DAppImpl& impl) noexcept;
void DestroyRuntimeAssetMemoryState(Runtime2DAppImpl& impl) noexcept;
void ReleaseRuntimeDomainHookSlot(const void* implRaw) noexcept;
[[nodiscard]] Result<void> TrackRuntimeCoreUiAsset(Runtime2DAppImpl& impl, uint64_t guid, asset::AssetType type,
                                                   Span<const uint8_t> bytes,
                                                   asset::AssetResidencyTier tier) noexcept;
[[nodiscard]] Result<void> TrackRuntimeInitialProjectTexture(Runtime2DAppImpl& impl, uint64_t assetId, uint32_t width,
                                                             uint32_t height, Span<const uint8_t> rgbaPixels) noexcept;
void CommitStagedWave12FeelOps(Runtime2DAppImpl& owner) noexcept;
void CommitRuntimeWave12HapticsPulse(Runtime2DAppImpl& impl, uint32_t slotIndex, float lowFreqMotor,
                                     float highFreqMotor, uint32_t durationMs) noexcept;
void CancelRuntimeWave12AllHaptics(Runtime2DAppImpl& impl) noexcept;
} // namespace internal

namespace {

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
inline constexpr uint64_t kCoreHudRmlAssetGuid = UINT64_C(0xF001000000000001);
inline constexpr uint64_t kCoreHudRcssAssetGuid = UINT64_C(0xF001000000000002);
inline constexpr uint64_t kCoreUiFontAtlasAssetGuid = UINT64_C(0xF001000000000003);

[[nodiscard]] uint64_t ProjectUiFileAssetGuid(StringView path) noexcept {
    const uint64_t hash =
        (!path.IsEmpty() && path.Data() != nullptr) ? Fnv1a64(path.Data(), path.Size()) : UINT64_C(1);
    const uint64_t masked = hash & UINT64_C(0x0000FFFFFFFFFFFF);
    return UINT64_C(0xF002000000000000) | (masked != 0u ? masked : UINT64_C(1));
}
#endif

std::atomic<uint64_t> gNextRuntimeSessionId{1u};

// Each initialization owns a distinct version seed, even when host session IDs repeat.
// Runtime worlds start at the same key and advance key generation and version together.
// Equal keys imply equal increments. Reserve the full generation range to avoid wrap.
[[nodiscard]] uint64_t NextWorldVersionSeed() noexcept {
    static std::atomic<uint64_t> last{0u};
    uint64_t value = last.load(std::memory_order_relaxed);
    while (value < UINT64_MAX - kMaxWorldGeneration) {
        if (last.compare_exchange_weak(value, value + 1u, std::memory_order_relaxed)) {
            return value + 1u;
        }
    }
    return 0u;
}

#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && NOVA_RUNTIME2D_HAS_AI_PROBE && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
[[nodiscard]] uint64_t NextDevObservationId() noexcept {
    // Multiple runtime instances may deliberately use the same external session ID.
    // Never recycle the ticket nonce when a probe or its owning runtime is re-opened.
    static std::atomic<uint64_t> last{0u};
    uint64_t value = last.load(std::memory_order_relaxed);
    while (value != UINT64_MAX) {
        if (last.compare_exchange_weak(value, value + 1u, std::memory_order_relaxed)) {
            return value + 1u;
        }
    }
    return 0u;
}
#endif

[[nodiscard]] Result<void> RegisterInitialProjectTextures(Runtime2DAppImpl& app,
                                                          Span<const InitialProjectTexturePng> images) noexcept {
    constexpr size_t kMaxImages = 64u;
    constexpr size_t kMaxBytes = 32u * 1024u * 1024u;
    constexpr uint32_t kMaxDimension = 4096u;
    if (images.Size() > kMaxImages || (!images.IsEmpty() && images.Data() == nullptr)) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid initial project texture list");
    }
    app.projectAtlases = Array<internal::ProjectAtlasPage>(app.renderAllocator);
    app.vfxProjectTextures = Array<internal::VfxProjectTextureAlias>(app.renderAllocator);
    for (size_t i = 0u; i < images.Size(); ++i) {
        const auto& image = images[i];
        const uint32_t position = static_cast<uint32_t>(i + 1u);
        if (image.assetId == 0u || image.width == 0u || image.width > kMaxDimension ||
            image.height == 0u || image.height > kMaxDimension ||
            image.png.Data() == nullptr || image.png.IsEmpty() || image.png.Size() > kMaxBytes) {
            return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid initial project texture", position);
        }
        for (size_t j = 0u; j < i; ++j) {
            if (images[j].assetId == image.assetId) {
                return MakeRuntimeError(ErrorCode::InvalidArgument, "duplicate initial project texture ID", position);
            }
        }
        // A PNG path may be longer than the VFX format allows. It remains
        // usable by numeric sprite ID. Never truncate it into a different key.
        if (!image.assetPath.IsEmpty() && image.assetPath.Size() < vfx::kMaxVfxKeyBytes) {
            internal::VfxProjectTextureAlias alias{};
            alias.assetId = image.assetId;
            const auto n = image.assetPath.Size();
            const auto* path = image.assetPath.Data();
            if (!path || n < 4u || path[n - 4u] != '.' ||
                (path[n - 3u] != 'p' && path[n - 3u] != 'P') ||
                (path[n - 2u] != 'n' && path[n - 2u] != 'N') ||
                (path[n - 1u] != 'g' && path[n - 1u] != 'G') || !alias.key.TrySet(image.assetPath)) {
                return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid initial project PNG path", position);
            }
            // TryPushBack never grows a Foundation array. Reserve on the first named image.
            if (!app.vfxProjectTextures.Reserve(images.Size()) || !app.vfxProjectTextures.TryPushBack(alias)) {
                return MakeRuntimeError(ErrorCode::OutOfMemory, "initial project texture keys", position);
            }
        }
        if (!image.tiles.IsEmpty()) {
            if (image.tiles.Data() == nullptr || image.tiles.Size() > ::nova::presentation::sprites::kMaxAtlasTiles) {
                return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid initial project tile table", position);
            }
            internal::ProjectAtlasPage page{};
            page.assetId = image.assetId;
            page.width = image.width;
            page.height = image.height;
            page.tiles = Array<ProjectAtlasTile>(app.renderAllocator);
            if (!page.tiles.Reserve(image.tiles.Size())) {
                return MakeRuntimeError(ErrorCode::OutOfMemory, "initial project tiles", position);
            }
            for (size_t j = 0u; j < image.tiles.Size(); ++j) {
                const auto& tile = image.tiles[j];
                if ((j != 0u && image.tiles[j - 1u].index >= tile.index) || tile.x >= image.width ||
                    tile.y >= image.height || tile.width == 0u || tile.height == 0u ||
                    tile.width > image.width - tile.x || tile.height > image.height - tile.y) {
                    return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid initial project tile", position);
                }
                if (!page.tiles.TryPushBack(tile)) {
                    return MakeRuntimeError(ErrorCode::OutOfMemory, "initial project tile copy", position);
                }
            }
            if (!app.projectAtlases.Reserve(images.Size()) || !app.projectAtlases.TryPushBack(std::move(page))) {
                return MakeRuntimeError(ErrorCode::OutOfMemory, "initial project atlas", position);
            }
        }
    }
    // All table metadata is validated and owned before the first upload.
    for (size_t i = 0u; i < images.Size(); ++i) {
        const auto& image = images[i];
        const uint32_t position = static_cast<uint32_t>(i + 1u);
        auto decoded = nova::runtime2d::detail::DecodePngRGBA8(app.renderAllocator, image.png);
        if (decoded.IsErr()) {
            return MakeRuntimeError(decoded.Code(), "initial project PNG decode failed", position);
        }
        if (decoded.Value().width != image.width || decoded.Value().height != image.height) {
            return MakeRuntimeError(ErrorCode::InvalidArgument, "initial project PNG size mismatch", position);
        }
        const auto uploaded = app.renderer.RegisterProjectTextureRGBA8(
            image.assetId, image.width, image.height, decoded.Value().rgba.AsSpan(), image.premultiplied);
        if (uploaded.IsErr()) {
            return MakeRuntimeError(uploaded.Code(), "initial project texture upload failed", position);
        }
        const auto tracked = TrackRuntimeInitialProjectTexture(app, image.assetId, image.width, image.height,
                                                               decoded.Value().rgba.AsSpan());
        if (tracked.IsErr()) {
            return MakeRuntimeError(tracked.Code(), "initial project texture residency tracking failed", position);
        }
    }
    return Result<void>::Success();
}

#if NOVA_DIAG_ENABLE_HEAVY_TRACE
struct TelemetryTrimSlot {
    const Runtime2DAppImpl* owner = nullptr;
    uint64_t observedEvictedBytes = 0u;
    uint64_t observedEvictionCount = 0u;
    uint64_t observedRendererTrimPasses = 0u;
    uint64_t lastTrimReclaimedBytes = 0u;
    uint32_t lastTrimSkippedPinnedPools = 0u;
    bool hasTrimStats = false;
};

constexpr size_t kMaxTelemetryTrimSlots = 32u;
std::atomic<bool> gTelemetryResidencyLock{false};
MemoryDomainResidencyReport gTelemetryResidencyScratch{};
TelemetryTrimSlot gTelemetryTrimSlots[kMaxTelemetryTrimSlots]{};

struct TelemetrySpinGuard {
    explicit TelemetrySpinGuard(std::atomic<bool>& lock) noexcept : m_lock(lock) {
        while (m_lock.exchange(true, std::memory_order_acquire)) {
        }
    }
    ~TelemetrySpinGuard() noexcept { m_lock.store(false, std::memory_order_release); }
    TelemetrySpinGuard(const TelemetrySpinGuard&) = delete;
    TelemetrySpinGuard& operator=(const TelemetrySpinGuard&) = delete;

    std::atomic<bool>& m_lock;
};

TelemetryTrimSlot* FindOrCreateTelemetryTrimSlotLocked(const Runtime2DAppImpl* owner) noexcept {
    if (owner == nullptr) {
        return nullptr;
    }
    TelemetryTrimSlot* emptySlot = nullptr;
    for (size_t i = 0u; i < kMaxTelemetryTrimSlots; ++i) {
        if (gTelemetryTrimSlots[i].owner == owner) {
            return &gTelemetryTrimSlots[i];
        }
        if (emptySlot == nullptr && gTelemetryTrimSlots[i].owner == nullptr) {
            emptySlot = &gTelemetryTrimSlots[i];
        }
    }
    if (emptySlot != nullptr) {
        *emptySlot = TelemetryTrimSlot{};
        emptySlot->owner = owner;
    }
    return emptySlot;
}

void ReleaseTelemetryTrimSlot(const Runtime2DAppImpl* owner) noexcept {
    if (owner == nullptr) {
        return;
    }
    TelemetrySpinGuard guard(gTelemetryResidencyLock);
    for (size_t i = 0u; i < kMaxTelemetryTrimSlots; ++i) {
        if (gTelemetryTrimSlots[i].owner == owner) {
            gTelemetryTrimSlots[i] = TelemetryTrimSlot{};
            break;
        }
    }
}

void ObserveRuntimeTrimStats(const Runtime2DApp& app, const Runtime2DAppImpl* impl, bool invokedFromTrimDrain,
                             MemoryTrimResult& outLastTrim, bool& outHasTrim) noexcept {
    outLastTrim = MemoryTrimResult{};
    outHasTrim = false;
    if (impl == nullptr) {
        return;
    }
    const asset::AssetManager::ResidencyBreakdown assetBd = QueryRuntime2DAssetResidencyBreakdown(app);
    const AssetTrimReport& rtTrim = impl->assetTrim;
    const uint64_t rendererTrimBytes =
        rtTrim.releasedRenderBytes > 0u
            ? rtTrim.releasedRenderBytes
            : (rtTrim.evictedPayloadBytes + rtTrim.droppedUploadScratchBytes);

    TelemetrySpinGuard guard(gTelemetryResidencyLock);
    TelemetryTrimSlot* slot = FindOrCreateTelemetryTrimSlotLocked(impl);
    if (slot == nullptr) {
        return;
    }

    uint64_t deltaReclaimed = 0u;
    bool newTrimObserved = false;
    if (assetBd.totalEvictedBytes > slot->observedEvictedBytes) {
        deltaReclaimed += (assetBd.totalEvictedBytes - slot->observedEvictedBytes);
        slot->observedEvictedBytes = assetBd.totalEvictedBytes;
        newTrimObserved = true;
    }
    if (assetBd.totalEvictionCount > slot->observedEvictionCount) {
        slot->observedEvictionCount = assetBd.totalEvictionCount;
        newTrimObserved = true;
    }
    if (rtTrim.passes > slot->observedRendererTrimPasses) {
        deltaReclaimed = (rendererTrimBytes <= UINT64_MAX - deltaReclaimed) ? (deltaReclaimed + rendererTrimBytes)
                                                                             : UINT64_MAX;
        slot->observedRendererTrimPasses = rtTrim.passes;
        newTrimObserved = true;
    }

    if (newTrimObserved) {
        slot->lastTrimReclaimedBytes = deltaReclaimed;
        slot->lastTrimSkippedPinnedPools = assetBd.totalTierPinnedBytes > 0u ? 1u : 0u;
        slot->hasTrimStats = true;
    } else if (invokedFromTrimDrain && assetBd.totalTierPinnedBytes > 0u) {
        if (slot->lastTrimSkippedPinnedPools == 0u) {
            slot->lastTrimSkippedPinnedPools = 1u;
        }
        slot->hasTrimStats = true;
    }

    if (slot->hasTrimStats) {
        outLastTrim.reclaimedBytes = slot->lastTrimReclaimedBytes;
        outLastTrim.skippedPinnedPools = slot->lastTrimSkippedPinnedPools;
        outHasTrim = true;
    }
}

static uint64_t ReadProfileClock(Runtime2DAppImpl& app) noexcept {
    return app.monotonicClockNs ? app.monotonicClockNs(app.monotonicClockContext) : 0u;
}
#endif

// ============================================================================
// Wave 12: Private Aux State for FrameTimingRing, PalHapticsController, and
// DisplayMetricsTransaction (allocated via Runtime2DAppImpl::allocator; zero leaks).
// ============================================================================

struct Wave12HapticsSinkBridge final : pal::IHapticsSink {
    IRuntimeHapticsSink* userSink = nullptr;

    void ApplyMotorState(uint32_t slotIndex, uint64_t deviceGeneration, pal::HapticsMotorState motors) override {
        if (userSink != nullptr) {
            userSink->ApplyMotorState(slotIndex, deviceGeneration,
                                      RuntimeHapticsMotorState{motors.lowFreqMotor, motors.highFreqMotor});
        }
    }
};

struct Wave12AuxState {
    FrameTimingRing frameTimingRing{};
    Wave12HapticsSinkBridge hapticsBridge{};
    pal::PalHapticsController haptics;
    pal::DisplayMetricsTransaction displayMetrics{};
    uint64_t lastCommittedSurfaceVersion = 0u;

    // Per-padSlot UI-consumed gamepad button tracking (zero-STL, bounded to kMaxRuntimeGamepadSlots).
    // Bits 0..63 track codes 0..63 (covering canonical gamepad buttons 1..17); navMask tracks
    // encoded UiGamepadNavAction codes (0x1000..0x1007). Held Confirm/Cancel masks ensure
    // DisconnectGamepadInput and host-blocked transitions cleanly release held UI gamepad state.
    uint64_t uiConsumedGamepadButtons[kMaxRuntimeGamepadSlots]{};
    uint8_t uiConsumedGamepadNavMask[kMaxRuntimeGamepadSlots]{};
    uint8_t uiHeldGamepadConfirmSlotMask = 0u;
    uint8_t uiHeldGamepadCancelSlotMask = 0u;
    // UiWindowStack::ProcessGamepadNavigation returns early when stack depth is 0 without forwarding
    // Confirm/Cancel release to UiSystem (whose activeDocument is null while empty). Remember a pending
    // UiSystem release so the next active window never inherits a stale held flag inside UiSystem.
    bool uiSystemPendingConfirmRelease = false;
    bool uiSystemPendingCancelRelease = false;

    bool frameTimingActive = false;
    bool simStepActive = false;
    bool renderStageActive = false;
    uint64_t frameStartNs = 0u;
    uint64_t simStepStartNs = 0u;
    uint64_t simAccumNs = 0u;
    uint64_t renderStartNs = 0u;
    uint64_t renderAccumNs = 0u;

    Wave12AuxState() noexcept : haptics(&hapticsBridge) {}

    void BeginFrameTiming(uint64_t nowNs) noexcept {
        frameTimingActive = true;
        simStepActive = false;
        renderStageActive = false;
        frameStartNs = nowNs;
        simStepStartNs = 0u;
        simAccumNs = 0u;
        renderStartNs = 0u;
        renderAccumNs = 0u;
    }

    void BeginSimStep(uint64_t nowNs) noexcept {
        if (!frameTimingActive) {
            return;
        }
        simStepActive = true;
        simStepStartNs = nowNs;
    }

    void EndSimStep(uint64_t nowNs) noexcept {
        if (!frameTimingActive || !simStepActive) {
            return;
        }
        if (nowNs >= simStepStartNs) {
            simAccumNs += (nowNs - simStepStartNs);
        }
        simStepActive = false;
    }

    void BeginRenderStage(uint64_t nowNs) noexcept {
        if (!frameTimingActive) {
            return;
        }
        renderStageActive = true;
        renderStartNs = nowNs;
    }

    void EndRenderStage(uint64_t nowNs) noexcept {
        if (!frameTimingActive || !renderStageActive) {
            return;
        }
        if (nowNs >= renderStartNs) {
            renderAccumNs += (nowNs - renderStartNs);
        }
        renderStageActive = false;
    }

    void EndFrameTiming(uint64_t nowNs, uint32_t fixedStepsExecuted, bool wasHitstop) noexcept {
        if (!frameTimingActive) {
            return;
        }
        if (simStepActive) {
            EndSimStep(nowNs);
        }
        if (renderStageActive) {
            EndRenderStage(nowNs);
        }
        const uint64_t simUs = simAccumNs / UINT64_C(1000);
        const uint64_t renderUs = renderAccumNs / UINT64_C(1000);
        uint64_t totalUs = (nowNs >= frameStartNs) ? ((nowNs - frameStartNs) / UINT64_C(1000)) : 0u;
        if (simUs <= UINT64_MAX - renderUs) {
            const uint64_t minTotalUs = simUs + renderUs;
            if (totalUs < minTotalUs) {
                totalUs = minTotalUs;
            }
        }
        frameTimingRing.Record(simUs, renderUs, totalUs, fixedStepsExecuted, wasHitstop);
        frameTimingActive = false;
    }

    void CancelFrameTiming() noexcept {
        frameTimingActive = false;
        simStepActive = false;
        renderStageActive = false;
    }
};

constexpr size_t kMaxWave12AuxSlots = 256u;

struct Wave12AuxSlot {
    const Runtime2DAppImpl* owner = nullptr;
    Wave12AuxState* state = nullptr;
};

std::atomic<bool> gWave12AuxLock{false};
Wave12AuxSlot gWave12AuxSlots[kMaxWave12AuxSlots]{};

struct Wave12SpinGuard {
    explicit Wave12SpinGuard(std::atomic<bool>& lock) noexcept : m_lock(lock) {
        while (m_lock.exchange(true, std::memory_order_acquire)) {
        }
    }
    ~Wave12SpinGuard() noexcept { m_lock.store(false, std::memory_order_release); }
    Wave12SpinGuard(const Wave12SpinGuard&) = delete;
    Wave12SpinGuard& operator=(const Wave12SpinGuard&) = delete;

    std::atomic<bool>& m_lock;
};

[[nodiscard]] Wave12AuxState* LookupWave12AuxState(const Runtime2DAppImpl* owner) noexcept {
    if (owner == nullptr) {
        return nullptr;
    }
    Wave12SpinGuard guard(gWave12AuxLock);
    for (size_t i = 0u; i < kMaxWave12AuxSlots; ++i) {
        if (gWave12AuxSlots[i].owner == owner) {
            return gWave12AuxSlots[i].state;
        }
    }
    return nullptr;
}

[[nodiscard]] bool RegisterWave12AuxState(const Runtime2DAppImpl* owner, Wave12AuxState* state) noexcept {
    Wave12SpinGuard guard(gWave12AuxLock);
    for (size_t i = 0u; i < kMaxWave12AuxSlots; ++i) {
        if (gWave12AuxSlots[i].owner == owner) {
            gWave12AuxSlots[i].state = state;
            return true;
        }
    }
    for (size_t i = 0u; i < kMaxWave12AuxSlots; ++i) {
        if (gWave12AuxSlots[i].owner == nullptr) {
            gWave12AuxSlots[i].owner = owner;
            gWave12AuxSlots[i].state = state;
            return true;
        }
    }
    return false;
}

[[nodiscard]] Wave12AuxState* UnregisterWave12AuxState(const Runtime2DAppImpl* owner) noexcept {
    if (owner == nullptr) {
        return nullptr;
    }
    Wave12SpinGuard guard(gWave12AuxLock);
    for (size_t i = 0u; i < kMaxWave12AuxSlots; ++i) {
        if (gWave12AuxSlots[i].owner == owner) {
            Wave12AuxState* st = gWave12AuxSlots[i].state;
            gWave12AuxSlots[i].owner = nullptr;
            gWave12AuxSlots[i].state = nullptr;
            return st;
        }
    }
    return nullptr;
}

void DestroyWave12AuxState(Runtime2DAppImpl& impl) noexcept {
    Wave12AuxState* aux = UnregisterWave12AuxState(&impl);
    if (aux != nullptr) {
        // Emit zero motor state to any attached hardware sink BEFORE detaching so rumble never gets stranded!
        aux->haptics.CancelAll();
        aux->hapticsBridge.userSink = nullptr;
        aux->haptics.SetSink(nullptr);
        aux->~Wave12AuxState();
        (void)impl.allocator.DeallocateRaw(aux, sizeof(Wave12AuxState), alignof(Wave12AuxState));
    }
}

[[nodiscard]] Result<void> CreateWave12AuxState(Runtime2DAppImpl& impl) noexcept {
    DestroyWave12AuxState(impl);
    void* mem = impl.allocator.AllocateRaw(sizeof(Wave12AuxState), alignof(Wave12AuxState));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "wave12 aux state alloc failed", 15u));
    }
    auto* aux = new (mem) Wave12AuxState();
    if (!RegisterWave12AuxState(&impl, aux)) {
        aux->~Wave12AuxState();
        (void)impl.allocator.DeallocateRaw(aux, sizeof(Wave12AuxState), alignof(Wave12AuxState));
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfCapacity, "wave12 aux registry full", 15u));
    }
    return Result<void>::Success();
}

void SyncWave12HapticsLifecycle(const Runtime2DAppImpl& impl) noexcept {
    Wave12AuxState* aux = LookupWave12AuxState(&impl);
    if (aux == nullptr || !impl.hostServices) {
        return;
    }
    const pal::LifecycleCoordinator& lc = impl.hostServices->lifecycle;
    const bool paused = lc.ManualPaused();
    const bool focusLost = lc.HasReason(pal::SuspendReason::Blur);
    const bool occluded =
        lc.HasReason(pal::SuspendReason::DeviceLost) || lc.HasReason(pal::SuspendReason::SurfaceLost);
    const bool background = lc.HasReason(pal::SuspendReason::Hidden) ||
                            lc.HasReason(pal::SuspendReason::PageSuspend) ||
                            lc.HasReason(pal::SuspendReason::HostSuspend);
    aux->haptics.SyncSuspendState(focusLost, paused, occluded, background);
}

void SeedWave12InitialDisplayMetrics(Runtime2DAppImpl& impl) noexcept {
    Wave12AuxState* aux = LookupWave12AuxState(&impl);
    if (aux == nullptr) {
        return;
    }
    pal::DisplayMetricsSnapshot initDm{};
    initDm.logicalWidth = impl.width;
    initDm.logicalHeight = impl.height;
    initDm.physicalWidth = 0u;
    initDm.physicalHeight = 0u;
    initDm.dpiScale = impl.dpr > 0.0f ? impl.dpr : 1.0f;
    initDm.safeArea = {impl.safeAreaInsets.top, impl.safeAreaInsets.bottom, impl.safeAreaInsets.left,
                       impl.safeAreaInsets.right};
    initDm.orientation = (impl.width >= impl.height) ? pal::DisplayOrientation::LandscapeLeft
                                                     : pal::DisplayOrientation::Portrait;
    initDm.displayId = 0u;
    if (aux->displayMetrics.StageDisplayMetrics(initDm).IsOk()) {
        (void)aux->displayMetrics.CommitDisplayMetrics();
    }
    aux->lastCommittedSurfaceVersion = impl.screenAdapter.MetricsRevision();
}

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
// Canonical NovaEngine gamepad button control codes (matching tools/project_builder/nova_builder/action_map.py
// _GAMEPAD_BUTTONS and engine/runtime_2d/tests/test_input_transaction.cpp).
inline constexpr uint32_t kGamepadButtonSouth = 1u;
inline constexpr uint32_t kGamepadButtonEast = 2u;
inline constexpr uint32_t kGamepadButtonDpadUp = 13u;
inline constexpr uint32_t kGamepadButtonDpadDown = 14u;
inline constexpr uint32_t kGamepadButtonDpadLeft = 15u;
inline constexpr uint32_t kGamepadButtonDpadRight = 16u;

[[nodiscard]] bool TryMapGamepadButtonToUiNavAction(uint32_t code, ui::UiGamepadNavAction& outAction) noexcept {
    if (ui::UiWindowStack::TryDecodeGamepadNavKeyCode(code, outAction)) {
        return true;
    }
    switch (code) {
        case kGamepadButtonDpadUp:
            outAction = ui::UiGamepadNavAction::Up;
            return true;
        case kGamepadButtonDpadDown:
            outAction = ui::UiGamepadNavAction::Down;
            return true;
        case kGamepadButtonDpadLeft:
            outAction = ui::UiGamepadNavAction::Left;
            return true;
        case kGamepadButtonDpadRight:
            outAction = ui::UiGamepadNavAction::Right;
            return true;
        case kGamepadButtonSouth:
            outAction = ui::UiGamepadNavAction::Confirm;
            return true;
        case kGamepadButtonEast:
            outAction = ui::UiGamepadNavAction::Cancel;
            return true;
        default:
            return false;
    }
}

void SyncRuntimeUiGamepadModality(Runtime2DAppImpl& impl) noexcept {
    if (!impl.uiEnabled) {
        return;
    }
    if (impl.uiWindowStack.IsInitialized()) {
        (void)impl.uiWindowStack.SetInputModality(ui::UiInputModality::Gamepad);
    } else if (impl.uiCtx.IsValid()) {
        (void)impl.uiSystem.SetInputModality(impl.uiCtx, ui::UiInputModality::Gamepad);
    }
}

[[nodiscard]] bool IsUiGamepadButtonConsumed(const Runtime2DAppImpl& impl, uint32_t padSlot, uint32_t code) noexcept {
    const Wave12AuxState* aux = LookupWave12AuxState(&impl);
    if (aux == nullptr || padSlot >= kMaxRuntimeGamepadSlots) {
        return false;
    }
    ui::UiGamepadNavAction encoded = ui::UiGamepadNavAction::Up;
    if (ui::UiWindowStack::TryDecodeGamepadNavKeyCode(code, encoded)) {
        return (aux->uiConsumedGamepadNavMask[padSlot] & static_cast<uint8_t>(1u << static_cast<uint8_t>(encoded))) !=
               0u;
    }
    if (code < 64u) {
        return (aux->uiConsumedGamepadButtons[padSlot] & (UINT64_C(1) << code)) != 0u;
    }
    return false;
}

void MarkUiGamepadButtonConsumed(Runtime2DAppImpl& impl, uint32_t padSlot, uint32_t code) noexcept {
    Wave12AuxState* aux = LookupWave12AuxState(&impl);
    if (aux == nullptr || padSlot >= kMaxRuntimeGamepadSlots) {
        return;
    }
    ui::UiGamepadNavAction encoded = ui::UiGamepadNavAction::Up;
    if (ui::UiWindowStack::TryDecodeGamepadNavKeyCode(code, encoded)) {
        aux->uiConsumedGamepadNavMask[padSlot] |= static_cast<uint8_t>(1u << static_cast<uint8_t>(encoded));
        return;
    }
    if (code < 64u) {
        aux->uiConsumedGamepadButtons[padSlot] |= (UINT64_C(1) << code);
    }
}

void ClearUiGamepadButtonConsumed(Runtime2DAppImpl& impl, uint32_t padSlot, uint32_t code) noexcept {
    Wave12AuxState* aux = LookupWave12AuxState(&impl);
    if (aux == nullptr || padSlot >= kMaxRuntimeGamepadSlots) {
        return;
    }
    ui::UiGamepadNavAction encoded = ui::UiGamepadNavAction::Up;
    if (ui::UiWindowStack::TryDecodeGamepadNavKeyCode(code, encoded)) {
        aux->uiConsumedGamepadNavMask[padSlot] &=
            static_cast<uint8_t>(~(1u << static_cast<uint8_t>(encoded)));
        return;
    }
    if (code < 64u) {
        aux->uiConsumedGamepadButtons[padSlot] &= ~(UINT64_C(1) << code);
    }
}

[[nodiscard]] bool HasUiGamepadHeldActionForSlot(const Runtime2DAppImpl& impl, uint32_t padSlot,
                                                 ui::UiGamepadNavAction action) noexcept {
    const Wave12AuxState* aux = LookupWave12AuxState(&impl);
    if (aux == nullptr || padSlot >= kMaxRuntimeGamepadSlots) {
        return false;
    }
    const uint8_t bit = static_cast<uint8_t>(1u << padSlot);
    if (action == ui::UiGamepadNavAction::Confirm) {
        return (aux->uiHeldGamepadConfirmSlotMask & bit) != 0u;
    }
    if (action == ui::UiGamepadNavAction::Cancel) {
        return (aux->uiHeldGamepadCancelSlotMask & bit) != 0u;
    }
    return false;
}

[[nodiscard]] bool HasAnyUiGamepadHeldAction(const Runtime2DAppImpl& impl, ui::UiGamepadNavAction action) noexcept {
    const Wave12AuxState* aux = LookupWave12AuxState(&impl);
    if (aux == nullptr) {
        return false;
    }
    if (action == ui::UiGamepadNavAction::Confirm) {
        return aux->uiHeldGamepadConfirmSlotMask != 0u;
    }
    if (action == ui::UiGamepadNavAction::Cancel) {
        return aux->uiHeldGamepadCancelSlotMask != 0u;
    }
    return false;
}

void MarkUiGamepadHeldActionForSlot(Runtime2DAppImpl& impl, uint32_t padSlot,
                                    ui::UiGamepadNavAction action) noexcept {
    Wave12AuxState* aux = LookupWave12AuxState(&impl);
    if (aux == nullptr || padSlot >= kMaxRuntimeGamepadSlots) {
        return;
    }
    const uint8_t bit = static_cast<uint8_t>(1u << padSlot);
    if (action == ui::UiGamepadNavAction::Confirm) {
        aux->uiHeldGamepadConfirmSlotMask |= bit;
    } else if (action == ui::UiGamepadNavAction::Cancel) {
        aux->uiHeldGamepadCancelSlotMask |= bit;
    }
}

void ClearUiGamepadHeldActionForSlot(Runtime2DAppImpl& impl, uint32_t padSlot,
                                     ui::UiGamepadNavAction action) noexcept {
    Wave12AuxState* aux = LookupWave12AuxState(&impl);
    if (aux == nullptr || padSlot >= kMaxRuntimeGamepadSlots) {
        return;
    }
    const uint8_t bit = static_cast<uint8_t>(1u << padSlot);
    if (action == ui::UiGamepadNavAction::Confirm) {
        aux->uiHeldGamepadConfirmSlotMask &= static_cast<uint8_t>(~bit);
    } else if (action == ui::UiGamepadNavAction::Cancel) {
        aux->uiHeldGamepadCancelSlotMask &= static_cast<uint8_t>(~bit);
    }
}

void MarkUiSystemPendingGamepadRelease(Runtime2DAppImpl& impl, ui::UiGamepadNavAction action) noexcept {
    Wave12AuxState* aux = LookupWave12AuxState(&impl);
    if (aux == nullptr) {
        return;
    }
    if (action == ui::UiGamepadNavAction::Confirm) {
        aux->uiSystemPendingConfirmRelease = true;
    } else if (action == ui::UiGamepadNavAction::Cancel) {
        aux->uiSystemPendingCancelRelease = true;
    }
}

void FlushUiSystemPendingGamepadRelease(Runtime2DAppImpl& impl, ui::UiGamepadNavAction action) noexcept {
    Wave12AuxState* aux = LookupWave12AuxState(&impl);
    if (aux == nullptr || !impl.uiEnabled || !impl.uiCtx.IsValid()) {
        return;
    }
    if (action == ui::UiGamepadNavAction::Confirm && aux->uiSystemPendingConfirmRelease) {
        aux->uiSystemPendingConfirmRelease = false;
        if (impl.uiSystem.GetInputModalityState(impl.uiCtx).activeModality == ui::UiInputModality::Gamepad) {
            (void)impl.uiSystem.ProcessGamepadNavigation(impl.uiCtx, ui::UiGamepadNavAction::Confirm, false, 0u);
        }
    } else if (action == ui::UiGamepadNavAction::Cancel && aux->uiSystemPendingCancelRelease) {
        aux->uiSystemPendingCancelRelease = false;
        if (impl.uiSystem.GetInputModalityState(impl.uiCtx).activeModality == ui::UiInputModality::Gamepad) {
            (void)impl.uiSystem.ProcessGamepadNavigation(impl.uiCtx, ui::UiGamepadNavAction::Cancel, false, 0u);
        }
    }
}

void DispatchUiGamepadHeldReleaseIfGamepadModality(Runtime2DAppImpl& impl, ui::UiGamepadNavAction action) noexcept {
    if (!impl.uiEnabled) {
        return;
    }
    if (impl.uiWindowStack.IsInitialized()) {
        if (impl.uiWindowStack.GetInputModalityState().activeModality == ui::UiInputModality::Gamepad) {
            if (impl.uiWindowStack.GetStackDepth() == 0u) {
                MarkUiSystemPendingGamepadRelease(impl, action);
            }
            (void)impl.uiWindowStack.ProcessGamepadNavigation(action, false, ++impl.uiRouteSeq);
        }
    } else if (impl.uiCtx.IsValid()) {
        if (impl.uiSystem.GetInputModalityState(impl.uiCtx).activeModality == ui::UiInputModality::Gamepad) {
            (void)impl.uiSystem.ProcessGamepadNavigation(impl.uiCtx, action, false, ++impl.uiRouteSeq);
        }
    }
}

void ReleaseUiGamepadButtonStateForSlot(Runtime2DAppImpl& impl, uint32_t padSlot, uint32_t code) noexcept {
    ClearUiGamepadButtonConsumed(impl, padSlot, code);
    ui::UiGamepadNavAction navAction = ui::UiGamepadNavAction::Up;
    if (!TryMapGamepadButtonToUiNavAction(code, navAction)) {
        return;
    }
    if (navAction != ui::UiGamepadNavAction::Confirm && navAction != ui::UiGamepadNavAction::Cancel) {
        return;
    }
    if (HasUiGamepadHeldActionForSlot(impl, padSlot, navAction)) {
        ClearUiGamepadHeldActionForSlot(impl, padSlot, navAction);
        if (!HasAnyUiGamepadHeldAction(impl, navAction)) {
            DispatchUiGamepadHeldReleaseIfGamepadModality(impl, navAction);
        }
    }
}

void ReleaseAllUiGamepadStateForSlot(Runtime2DAppImpl& impl, uint32_t padSlot) noexcept {
    Wave12AuxState* aux = LookupWave12AuxState(&impl);
    if (aux == nullptr || padSlot >= kMaxRuntimeGamepadSlots) {
        return;
    }
    aux->uiConsumedGamepadButtons[padSlot] = 0u;
    aux->uiConsumedGamepadNavMask[padSlot] = 0u;
    const uint8_t bit = static_cast<uint8_t>(1u << padSlot);
    const bool hadConfirm = (aux->uiHeldGamepadConfirmSlotMask & bit) != 0u;
    const bool hadCancel = (aux->uiHeldGamepadCancelSlotMask & bit) != 0u;
    aux->uiHeldGamepadConfirmSlotMask &= static_cast<uint8_t>(~bit);
    aux->uiHeldGamepadCancelSlotMask &= static_cast<uint8_t>(~bit);
    if (hadConfirm && aux->uiHeldGamepadConfirmSlotMask == 0u) {
        DispatchUiGamepadHeldReleaseIfGamepadModality(impl, ui::UiGamepadNavAction::Confirm);
    }
    if (hadCancel && aux->uiHeldGamepadCancelSlotMask == 0u) {
        DispatchUiGamepadHeldReleaseIfGamepadModality(impl, ui::UiGamepadNavAction::Cancel);
    }
}

void ResetAllUiGamepadState(Runtime2DAppImpl& impl, bool dispatchDirectUiSystemRelease) noexcept {
    Wave12AuxState* aux = LookupWave12AuxState(&impl);
    if (aux == nullptr) {
        return;
    }
    const bool hadConfirm = aux->uiHeldGamepadConfirmSlotMask != 0u;
    const bool hadCancel = aux->uiHeldGamepadCancelSlotMask != 0u;
    for (uint32_t i = 0u; i < kMaxRuntimeGamepadSlots; ++i) {
        aux->uiConsumedGamepadButtons[i] = 0u;
        aux->uiConsumedGamepadNavMask[i] = 0u;
    }
    aux->uiHeldGamepadConfirmSlotMask = 0u;
    aux->uiHeldGamepadCancelSlotMask = 0u;
    if (impl.uiEnabled && impl.uiWindowStack.IsInitialized() && impl.uiWindowStack.GetStackDepth() == 0u) {
        if (hadConfirm) {
            aux->uiSystemPendingConfirmRelease = true;
        }
        if (hadCancel) {
            aux->uiSystemPendingCancelRelease = true;
        }
    }
    if (dispatchDirectUiSystemRelease && impl.uiEnabled && !impl.uiWindowStack.IsInitialized() &&
        impl.uiCtx.IsValid() &&
        impl.uiSystem.GetInputModalityState(impl.uiCtx).activeModality == ui::UiInputModality::Gamepad) {
        if (hadConfirm) {
            (void)impl.uiSystem.ProcessGamepadNavigation(impl.uiCtx, ui::UiGamepadNavAction::Confirm, false,
                                                         ++impl.uiRouteSeq);
        }
        if (hadCancel) {
            (void)impl.uiSystem.ProcessGamepadNavigation(impl.uiCtx, ui::UiGamepadNavAction::Cancel, false,
                                                         ++impl.uiRouteSeq);
        }
    }
}
#endif

// Cross-branch CORE-01 compatibility helper (zero-STL C++20 requires): compiles standalone on 09c7af2
// and forwards all 6 extended ProjectConfig -> InputSystemConfig fields once merged with r19-core01-e2e.
template <typename DstConfig, typename SrcConfig>
void ForwardExtendedInputConfig(DstConfig& dst, const SrcConfig& src) noexcept {
    (void)dst;
    (void)src;
    if constexpr (requires {
                      dst.hasGlobalAnalogCalibration = src.hasAnalogCalibration;
                      dst.analogStickConfig = src.analogCalibration;
                  }) {
        dst.hasGlobalAnalogCalibration = src.hasAnalogCalibration;
        if (src.hasAnalogCalibration) {
            dst.analogStickConfig = src.analogCalibration;
        }
    }
    if constexpr (requires { dst.actionAnalogCalibrations = src.actionAnalogCalibrations; }) {
        dst.actionAnalogCalibrations = src.actionAnalogCalibrations;
    }
    if constexpr (requires { dst.inputProfiles = src.inputProfiles; }) {
        dst.inputProfiles = src.inputProfiles;
    }
    if constexpr (requires { dst.comboPatterns = src.comboPatterns; }) {
        dst.comboPatterns = src.comboPatterns;
    }
    if constexpr (requires { dst.initialInputProfile = src.initialInputProfile; }) {
        dst.initialInputProfile = src.initialInputProfile;
    }
}

void SyncWave12DisplayMetricsFromSurface(const Runtime2DAppImpl& impl, Wave12AuxState& aux) noexcept {
    const uint64_t currentSurfaceVersion = impl.screenAdapter.MetricsRevision();
    if (currentSurfaceVersion == aux.lastCommittedSurfaceVersion) {
        return;
    }
    if (aux.displayMetrics.HasStagedDisplayMetrics()) {
        return;
    }
    pal::DisplayMetricsSnapshot prev{};
    const bool hadCommitted = aux.displayMetrics.HasCommittedDisplayMetrics();
    if (hadCommitted) {
        prev = aux.displayMetrics.CommittedDisplayMetrics();
    }
    pal::DisplayMetricsSnapshot surfaceDm{};
    surfaceDm.logicalWidth = impl.width;
    surfaceDm.logicalHeight = impl.height;
    surfaceDm.physicalWidth = 0u;
    surfaceDm.physicalHeight = 0u;
    surfaceDm.dpiScale = impl.dpr > 0.0f ? impl.dpr : 1.0f;
    surfaceDm.safeArea = {impl.safeAreaInsets.top, impl.safeAreaInsets.bottom, impl.safeAreaInsets.left,
                          impl.safeAreaInsets.right};
    const bool isLandscape = impl.width >= impl.height;
    if (hadCommitted && isLandscape && prev.orientation == pal::DisplayOrientation::LandscapeRight) {
        surfaceDm.orientation = pal::DisplayOrientation::LandscapeRight;
    } else if (hadCommitted && !isLandscape && prev.orientation == pal::DisplayOrientation::PortraitUpsideDown) {
        surfaceDm.orientation = pal::DisplayOrientation::PortraitUpsideDown;
    } else {
        surfaceDm.orientation =
            isLandscape ? pal::DisplayOrientation::LandscapeLeft : pal::DisplayOrientation::Portrait;
    }
    surfaceDm.displayId = hadCommitted ? prev.displayId : 0u;
    if (aux.displayMetrics.StageDisplayMetrics(surfaceDm).IsOk() &&
        aux.displayMetrics.CommitDisplayMetrics().IsOk()) {
        aux.lastCommittedSurfaceVersion = currentSurfaceVersion;
    }
}

#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
void OnRuntimeSpineStepEvents(void* context, const scene::PresentationScene&, EntityRef entity, uint64_t sequence,
                              Span<const spine_2d::SpineAnimationEvent> events) noexcept {
    if (context == nullptr || events.IsEmpty()) {
        return;
    }
    auto* impl = static_cast<Runtime2DAppImpl*>(context);
    if (!impl->livePresentation.bundle) {
        return;
    }
    LivePresentationBundle& b = *impl->livePresentation.bundle;
    if (b.spineEventVfxTriggers.RuleCount() == 0u || b.liveVfxSlots.IsEmpty()) {
        return;
    }

    static constexpr uint32_t kMaxTouchedSlots = 64u;
    FixedArray<LiveVfxSlot*, kMaxTouchedSlots> touchedSlots{};
    uint32_t touchedCount = 0u;
    auto trackSlot = [&](LiveVfxSlot* slot) noexcept -> bool {
        for (uint32_t i = 0u; i < touchedCount; ++i) {
            if (touchedSlots[i] == slot) {
                return true;
            }
        }
        if (touchedCount >= kMaxTouchedSlots) {
            return false;
        }
        touchedSlots[touchedCount++] = slot;
        return true;
    };
    auto rollbackTouched = [&]() noexcept {
        for (uint32_t i = 0u; i < touchedCount; ++i) {
            if (touchedSlots[i] != nullptr) {
                touchedSlots[i]->instance.RollbackOverrides();
            }
        }
        touchedCount = 0u;
    };

    const uint64_t spineInstanceId = entity.local.raw != 0u ? entity.local.raw : UINT64_C(1);
    const Span<const SpineEventVfxTriggerRule> rules = b.spineEventVfxTriggers.Rules();
    uint64_t stagedBursts = 0u;

    for (size_t ei = 0u; ei < events.Size(); ++ei) {
        const spine_2d::SpineAnimationEvent& ev = events[ei];
        const StringView evName = ev.name.View();
        if (evName.IsEmpty()) {
            continue;
        }
        const uint64_t effectiveSeq = ev.advanceSeq != 0u ? ev.advanceSeq : sequence;
        if (effectiveSeq != 0u) {
            bool duplicate = b.spineEventVfxTriggers.WasEventDispatched(
                spineInstanceId, effectiveSeq, ev.playbackId, ev.trackIndex, ev.loopIndex, ev.sourceOrder);
            if (!duplicate) {
                for (size_t prev = 0u; prev < ei; ++prev) {
                    const spine_2d::SpineAnimationEvent& pev = events[prev];
                    const uint64_t prevSeq = pev.advanceSeq != 0u ? pev.advanceSeq : sequence;
                    if (prevSeq == effectiveSeq && pev.playbackId == ev.playbackId &&
                        pev.trackIndex == ev.trackIndex && pev.loopIndex == ev.loopIndex &&
                        pev.sourceOrder == ev.sourceOrder) {
                        duplicate = true;
                        break;
                    }
                }
            }
            if (duplicate) {
                ++b.spineEventVfxDuplicatesSkipped;
                continue;
            }
        }

        for (size_t ri = 0u; ri < rules.Size(); ++ri) {
            const SpineEventVfxTriggerRule& rule = rules[ri];
            if (!rule.eventName.Equals(evName)) {
                continue;
            }
            LiveVfxSlot* target = nullptr;
            for (auto& slot : b.liveVfxSlots.AsSpan()) {
                if (!slot.active || !slot.instance.IsInitialized() || slot.instanceId != rule.vfxInstanceId) {
                    continue;
                }
                if (rule.expectedPlayGeneration != 0u && slot.playGeneration != rule.expectedPlayGeneration) {
                    continue;
                }
                target = &slot;
                break;
            }
            if (target == nullptr) {
                continue;
            }
            if (!trackSlot(target)) {
                rollbackTouched();
                return;
            }
            if (target->instance.StageExplicitBurst(rule.burstCount, rule.emitterIndex).IsErr()) {
                rollbackTouched();
                return;
            }
            if (rule.tintOverride != 0u && target->instance.StageTint(rule.tintOverride).IsErr()) {
                rollbackTouched();
                return;
            }
            ++stagedBursts;
        }
    }

    for (uint32_t i = 0u; i < touchedCount; ++i) {
        if (touchedSlots[i]->instance.CommitOverrides().IsErr()) {
            for (uint32_t j = i + 1u; j < touchedCount; ++j) {
                touchedSlots[j]->instance.RollbackOverrides();
            }
            return;
        }
    }
    b.spineEventVfxBurstsTriggered += stagedBursts;
    for (size_t ei = 0u; ei < events.Size(); ++ei) {
        const spine_2d::SpineAnimationEvent& ev = events[ei];
        if (ev.name.View().IsEmpty()) {
            continue;
        }
        const uint64_t effectiveSeq = ev.advanceSeq != 0u ? ev.advanceSeq : sequence;
        if (effectiveSeq != 0u) {
            b.spineEventVfxTriggers.RecordEventDispatched(spineInstanceId, effectiveSeq, ev.playbackId, ev.trackIndex,
                                                          ev.loopIndex, ev.sourceOrder);
        }
    }
}
#endif

void SyncRuntimeSpineEventObserver(Runtime2DAppImpl& impl) noexcept {
    if (!impl.livePresentation.bundle) {
        return;
    }
    LivePresentationBundle& b = *impl.livePresentation.bundle;
    if (b.spineEventVfxWorldKey != impl.activeWorldKey) {
        b.spineEventVfxTriggers.ResetDispatchHistory();
        b.spineEventVfxWorldKey = impl.activeWorldKey;
    }
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
    if (b.spineActors) {
        b.spineActors->SetStepEventObserver(&impl, &OnRuntimeSpineStepEvents);
    }
#endif
}

void Wave12OnSimStepBegin(Runtime2DAppImpl& impl) noexcept {
    if (Wave12AuxState* aux = LookupWave12AuxState(&impl)) {
        aux->BeginSimStep(impl.SampleMonotonicNs());
    }
}

void Wave12OnSimStepEnd(Runtime2DAppImpl& impl) noexcept {
    if (Wave12AuxState* aux = LookupWave12AuxState(&impl)) {
        aux->EndSimStep(impl.SampleMonotonicNs());
    }
}

void Wave12OnRenderStageBegin(Runtime2DAppImpl& impl) noexcept {
    if (Wave12AuxState* aux = LookupWave12AuxState(&impl)) {
        aux->BeginRenderStage(impl.SampleMonotonicNs());
    }
}

void Wave12OnRenderStageEnd(Runtime2DAppImpl& impl) noexcept {
    if (Wave12AuxState* aux = LookupWave12AuxState(&impl)) {
        aux->EndRenderStage(impl.SampleMonotonicNs());
    }
}

void Wave12OnStageUpdateTail(Runtime2DAppImpl& impl, float dt) noexcept {
    const FrameTimeView ft =
        impl.kernel ? impl.kernel->CurrentFrameTime() : FrameTimeView{impl.fixedDt, dt, dt, 1.0f, 1.0, false};
    const bool worldPaused = impl.hostServices && impl.hostServices->Paused();
    const bool hostBlocked = impl.hostServices && impl.hostServices->lifecycle.HostBlocked();
    // During hitstop, StageUpdate passed ft.visualDt == 0 to camera.StepVisualFrame so fixed gameplay
    // stays frozen; advance camera trauma shake on uiUnscaledDt so impact shake flows smoothly while
    // keeping paused & zero-dt invariance strictly intact.
    if (ft.hitstopActive && !worldPaused && !hostBlocked && ft.uiUnscaledDt > 0.0f) {
        const float clampedAlpha =
            impl.presentingExplicitTick ? 1.0f : fminf(1.0f, fmaxf(0.0f, ft.interpolationAlpha));
        (void)impl.camera.StepVisualFrame(kPrimaryViewportId, clampedAlpha, ft.uiUnscaledDt);
    }
    if (Wave12AuxState* aux = LookupWave12AuxState(&impl)) {
        if (ft.uiUnscaledDt > 0.0f) {
            (void)aux->haptics.Tick(static_cast<double>(ft.uiUnscaledDt));
        }
    }
}

[[nodiscard]] bool IsValidRuntimeDisplayOrientation(RuntimeDisplayOrientation orientation) noexcept {
    return orientation == RuntimeDisplayOrientation::Unknown || orientation == RuntimeDisplayOrientation::Portrait ||
           orientation == RuntimeDisplayOrientation::PortraitUpsideDown ||
           orientation == RuntimeDisplayOrientation::LandscapeLeft ||
           orientation == RuntimeDisplayOrientation::LandscapeRight;
}

[[nodiscard]] pal::DisplayMetricsSnapshot ToPalDisplayMetrics(const RuntimeDisplayMetricsSnapshot& src) noexcept {
    pal::DisplayMetricsSnapshot dst{};
    dst.logicalWidth = src.logicalWidth;
    dst.logicalHeight = src.logicalHeight;
    dst.physicalWidth = src.physicalWidth;
    dst.physicalHeight = src.physicalHeight;
    dst.dpiScale = src.dpiScale;
    dst.safeArea = {src.safeArea.top, src.safeArea.bottom, src.safeArea.left, src.safeArea.right};
    dst.orientation = static_cast<pal::DisplayOrientation>(static_cast<uint8_t>(src.orientation));
    dst.displayId = src.displayId;
    dst.metricsGeneration = src.metricsGeneration;
    return dst;
}

[[nodiscard]] RuntimeDisplayMetricsSnapshot FromPalDisplayMetrics(const pal::DisplayMetricsSnapshot& src) noexcept {
    RuntimeDisplayMetricsSnapshot dst{};
    dst.logicalWidth = src.logicalWidth;
    dst.logicalHeight = src.logicalHeight;
    dst.physicalWidth = src.physicalWidth;
    dst.physicalHeight = src.physicalHeight;
    dst.dpiScale = src.dpiScale;
    dst.safeArea = {src.safeArea.top, src.safeArea.bottom, src.safeArea.left, src.safeArea.right};
    dst.orientation = static_cast<RuntimeDisplayOrientation>(static_cast<uint8_t>(src.orientation));
    dst.displayId = src.displayId;
    dst.metricsGeneration = src.metricsGeneration;
    return dst;
}

template <void (Runtime2DAppImpl::*run)(float) noexcept>
void RunStage(void* context, float dt) {
    auto& app = *static_cast<Runtime2DAppImpl*>(context);
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    const uint64_t start = ReadProfileClock(app);
#endif
    (app.*run)(dt);
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    using StageId = diag::FrameProfiler::Stage;
    constexpr StageId stage = run == &Runtime2DAppImpl::FixedSimulate ? StageId::Simulate :
                              run == &Runtime2DAppImpl::StageExtract ? StageId::Extract : StageId::Render;
    app.frameProfiler.RecordStage(stage, start, ReadProfileClock(app));
#endif
}

class Runtime2DPlugin final : public IPlugin {
public:
    explicit Runtime2DPlugin(Runtime2DAppImpl* owner) noexcept : m_owner(owner) {}
    StringView Name() const override { return StringView("Nova.Runtime2D"); }

    Result<void> Build(PluginContext& ctx) override {
        Result<void> r = ctx.RegisterStageSystem(
            Stage::First, StringView("Runtime2D.First"),
            {[](void* p, float dt) {
                auto* app = static_cast<Runtime2DAppImpl*>(p);
                Wave12OnSimStepBegin(*app);
                app->StageFirst(dt);
            },
             m_owner});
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
                {&RunStage<&Runtime2DAppImpl::FixedSimulate>, m_owner});
        }
        if (r.IsOk()) {
            r = ctx.RegisterStageSystem(
                Stage::PostUpdate, StringView("Runtime2D.PostUpdate"),
                {[](void* p, float dt) { static_cast<Runtime2DAppImpl*>(p)->StagePostUpdate(dt); }, m_owner});
        }
        if (r.IsOk()) {
            r = ctx.RegisterStageSystem(
                Stage::Update, StringView("Runtime2D.Update"),
                {[](void* p, float dt) {
                    auto* app = static_cast<Runtime2DAppImpl*>(p);
                    SyncRuntimeSpineEventObserver(*app);
                    app->StageUpdate(dt);
                    Wave12OnStageUpdateTail(*app, dt);
                },
                 m_owner});
        }
        if (r.IsOk()) {
            r = ctx.RegisterStageSystem(
                Stage::Extract, StringView("Runtime2D.Extract"),
                {[](void* p, float dt) {
                    auto* app = static_cast<Runtime2DAppImpl*>(p);
                    Wave12OnRenderStageBegin(*app);
                    RunStage<&Runtime2DAppImpl::StageExtract>(p, dt);
                },
                 m_owner});
        }
        if (r.IsOk()) {
            r = ctx.RegisterStageSystem(
                Stage::Render, StringView("Runtime2D.Render"),
                {[](void* p, float dt) {
                    auto* app = static_cast<Runtime2DAppImpl*>(p);
                    RunStage<&Runtime2DAppImpl::StageRender>(p, dt);
                    Wave12OnRenderStageEnd(*app);
                },
                 m_owner});
        }
        if (r.IsOk()) {
            r = ctx.RegisterStageSystem(
                Stage::Last, StringView("Runtime2D.Last"),
                {[](void* p, float dt) { static_cast<Runtime2DAppImpl*>(p)->StageLast(dt); }, m_owner});
        }
        if (r.IsOk()) {
            r = ctx.RegisterFixedStepCommit(
                {[](void* p, uint64_t committedTick) {
                    auto* app = static_cast<Runtime2DAppImpl*>(p);
                    if (app->stepActive && !app->stepWasRestart) {
                        CommitStagedWave12FeelOps(*app);
                    }
                    app->OnFixedStepCommit(committedTick);
                    Wave12OnSimStepEnd(*app);
                },
                 m_owner},
                {[](void* p, uint64_t committedTick, Stage failedStage, Error firstError) {
                    auto* app = static_cast<Runtime2DAppImpl*>(p);
                    app->OnFixedStepRollback(committedTick, failedStage, firstError);
                    Wave12OnSimStepEnd(*app);
                },
                 m_owner},
                {[](void* p, uint64_t) { return static_cast<Runtime2DAppImpl*>(p)->SealFixedStep(); }, m_owner});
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
                const uint64_t attemptTick = app->candidateMeta.simTick;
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

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
bool IsRmlIdentStart(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool IsRmlIdentChar(char c) noexcept {
    return IsRmlIdentStart(c) || (c >= '0' && c <= '9');
}

bool IsRmlSpace(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

size_t FindSubstrView(StringView hay, StringView needle, size_t start) noexcept {
    if (needle.IsEmpty() || start >= hay.Size() || needle.Size() > hay.Size() - start) {
        return hay.Size();
    }
    const size_t limit = hay.Size() - needle.Size();
    for (size_t i = start; i <= limit; ++i) {
        bool match = true;
        for (size_t j = 0u; j < needle.Size(); ++j) {
            if (hay.Data()[i + j] != needle.Data()[j]) {
                match = false;
                break;
            }
        }
        if (match) {
            return i;
        }
    }
    return hay.Size();
}

// Register inline RCSS override under "default_hud.rcss" and any <link ... href="...">
// stylesheet referenced by rmlOverrideUtf8 (e.g. "hud.rcss").
Result<void> RegisterRcssForRmlLinks(ui::UiSystem& uiSystem, StringView rml, StringView rcss) noexcept {
    Result<void> step = uiSystem.SetMemoryFile(StringView("default_hud.rcss"), rcss);
    if (step.IsOk()) {
        step = uiSystem.SetMemoryFile(StringView("hud.rcss"), rcss);
    }
    if (step.IsErr() || rml.IsEmpty()) {
        return step;
    }
    size_t pos = 0u;
    while (pos < rml.Size() && step.IsOk()) {
        const size_t linkPos = FindSubstrView(rml, StringView("<link"), pos);
        if (linkPos >= rml.Size()) {
            break;
        }
        const size_t endTag = FindSubstrView(rml, StringView(">"), linkPos + 5u);
        if (endTag >= rml.Size()) {
            break;
        }
        const StringView tag(rml.Data() + linkPos, endTag - linkPos);
        const size_t hrefPos = FindSubstrView(tag, StringView("href="), 0u);
        if (hrefPos < tag.Size() && hrefPos + 5u < tag.Size()) {
            size_t q = hrefPos + 5u;
            while (q < tag.Size() && IsRmlSpace(tag.Data()[q])) {
                ++q;
            }
            if (q < tag.Size() && (tag.Data()[q] == '"' || tag.Data()[q] == '\'')) {
                const char quote = tag.Data()[q++];
                const size_t valStart = q;
                while (q < tag.Size() && tag.Data()[q] != quote) {
                    ++q;
                }
                if (q > valStart) {
                    const StringView href(tag.Data() + valStart, q - valStart);
                    if (href != StringView("default_hud.rcss") && href != StringView("hud.rcss")) {
                        step = uiSystem.SetMemoryFile(href, rcss);
                    }
                }
            }
        }
        pos = endTag + 1u;
    }
    return step;
}

Result<void> ValidateProjectUiFile(StringView path, StringView contentUtf8) noexcept {
    // UiFixedText<128> and script window commands must preserve the exact same path.
    if (path.IsEmpty() || path.Size() >= 128u || path.ContainsEmbeddedNul() || !path.CheckUtf8().IsValid() ||
        contentUtf8.IsEmpty() || contentUtf8.ContainsEmbeddedNul() || !contentUtf8.CheckUtf8().IsValid()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid UI path or content", 44u));
    }
    size_t start = 0u;
    for (size_t i = 0u; i <= path.Size(); ++i) {
        if (i < path.Size() && path[i] != '/') {
            if (path[i] == '\\' || path[i] == ':' || static_cast<uint8_t>(path[i]) < 32u) {
                return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid UI path byte", 44u));
            }
            continue;
        }
        const StringView segment(path.Data() + start, i - start);
        if (segment.IsEmpty() || segment == "." || segment == "..") {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid UI path segment", 44u));
        }
        start = i + 1u;
    }
    const bool rml = path.EndsWith(".rml");
    if (!rml && !path.EndsWith(".rcss")) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "unknown UI file extension", 44u));
    }
    return {};
}

// A declaration renders as empty until the first explicit write sets its type.
// Leave that choice open even if on_reset did not write the field.
Result<void> AutoBindInlineRmlDeclarations(ui::UiWindowStack& stack, StringView rml) noexcept {
    if (rml.IsEmpty()) {
        return Result<void>::Success();
    }
    StringView modelName{};
    const size_t dmPos = FindSubstrView(rml, StringView("data-model="), 0u);
    if (dmPos < rml.Size()) {
        size_t q = dmPos + 11u;
        while (q < rml.Size() && IsRmlSpace(rml.Data()[q])) {
            ++q;
        }
        if (q < rml.Size() && (rml.Data()[q] == '"' || rml.Data()[q] == '\'')) {
            const char quote = rml.Data()[q++];
            const size_t start = q;
            while (q < rml.Size() && rml.Data()[q] != quote) {
                ++q;
            }
            if (q > start) {
                modelName = StringView(rml.Data() + start, q - start);
            }
        }
    }
    if (modelName.IsEmpty()) {
        return Result<void>::Success();
    }

    Result<void> step = stack.EnsureDataModel(modelName);
    if (step.IsErr()) {
        return step;
    }

    size_t pos = 0u;
    while (pos < rml.Size() && step.IsOk()) {
        const size_t open = FindSubstrView(rml, StringView("{{"), pos);
        if (open >= rml.Size()) {
            break;
        }
        const size_t close = FindSubstrView(rml, StringView("}}"), open + 2u);
        if (close >= rml.Size()) {
            break;
        }
        size_t s = open + 2u;
        size_t e = close;
        while (s < e && IsRmlSpace(rml.Data()[s])) {
            ++s;
        }
        while (e > s && IsRmlSpace(rml.Data()[e - 1u])) {
            --e;
        }
        if (e > s && IsRmlIdentStart(rml.Data()[s])) {
            bool allIdent = true;
            for (size_t k = s + 1u; k < e; ++k) {
                if (!IsRmlIdentChar(rml.Data()[k])) {
                    allIdent = false;
                    break;
                }
            }
            if (allIdent) {
                const StringView field(rml.Data() + s, e - s);
                step = stack.DeclareTemplateField(modelName, field);
            }
        }
        pos = close + 2u;
    }

    uint32_t nextCustomActionId = 2000u;
    pos = 0u;
    while (pos < rml.Size() && step.IsOk()) {
        const size_t evPos = FindSubstrView(rml, StringView("data-event-"), pos);
        if (evPos >= rml.Size()) {
            break;
        }
        const size_t eqPos = FindSubstrView(rml, StringView("="), evPos + 11u);
        if (eqPos >= rml.Size()) {
            break;
        }
        size_t q = eqPos + 1u;
        while (q < rml.Size() && IsRmlSpace(rml.Data()[q])) {
            ++q;
        }
        if (q < rml.Size() && (rml.Data()[q] == '"' || rml.Data()[q] == '\'')) {
            const char quote = rml.Data()[q++];
            const size_t valStart = q;
            while (q < rml.Size() && rml.Data()[q] != quote) {
                ++q;
            }
            size_t aStart = valStart;
            while (aStart < q && IsRmlSpace(rml.Data()[aStart])) {
                ++aStart;
            }
            size_t aEnd = aStart;
            if (aEnd < q && IsRmlIdentStart(rml.Data()[aEnd])) {
                ++aEnd;
                while (aEnd < q && IsRmlIdentChar(rml.Data()[aEnd])) {
                    ++aEnd;
                }
                const StringView act(rml.Data() + aStart, aEnd - aStart);
                uint32_t actionId = 0u;
                if (act == StringView("ui_action")) {
                    actionId = kUiActionPrimary;
                } else if (act == StringView("ui_locale")) {
                    actionId = kUiActionToggleLocale;
                } else if (act == StringView("ui_restart")) {
                    actionId = kUiActionRestart;
                } else {
                    actionId = nextCustomActionId++;
                }
                step = stack.BindModelAction(modelName, act, actionId);
            }
            pos = q + 1u;
        } else {
            pos = eqPos + 1u;
        }
    }
    return step;
}

// ResetWorld preloads hidden RML documents before committing model writes.
// Reserve the template names first so RmlUi can parse expressions immediately.
Result<void> BindInitialProjectUiFiles(Runtime2DAppImpl& app, Span<const InitialProjectUiFile> files) noexcept {
    if (!files.IsEmpty() && !files.Data()) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "null initial UI file table");
    }
    for (size_t i = 0u; i < files.Size(); ++i) {
        const auto& file = files[i];
        const uint32_t position = static_cast<uint32_t>(i + 1u);
        auto result = ValidateProjectUiFile(file.path, file.contentUtf8);
        if (result.IsOk()) {
            for (size_t j = 0u; j < i; ++j) {
                if (file.path == files[j].path) {
                    return MakeRuntimeError(ErrorCode::DuplicateKey, "duplicate initial UI file path", position);
                }
            }
            result = app.uiSystem.SetMemoryFile(file.path, file.contentUtf8);
        }
        if (result.IsOk() && file.path.EndsWith(".rml")) {
            result = AutoBindInlineRmlDeclarations(app.uiWindowStack, file.contentUtf8);
        }
        if (result.IsErr()) {
            Error error = result.GetError();
            error.position = position;
            return error;
        }
    }
    return {};
}
#endif

[[nodiscard]] Result<void> ConfigureScriptLevels(Runtime2DAppImpl& app, Span<const RuntimeLevelAsset> table) noexcept {
    if (table.IsEmpty()) return {};
    if (table.Size() > 256u) return MakeRuntimeError(ErrorCode::OutOfCapacity, "script level table exceeds 256 entries", 0u);
    if (!table.Data()) return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid script level table", 0u);
    auto state = MakeUnique<ScriptLevelReads>(app.allocator, app.allocator);
    if (!state || !state->assets.Reserve(table.Size())) {
        return MakeRuntimeError(ErrorCode::OutOfMemory, "script level table allocation failed", 0u);
    }
    for (size_t i = 0; i < table.Size(); ++i) {
        const auto& src = table[i];
        ScriptLevelReads::Entry entry{};
        const uint32_t at = static_cast<uint32_t>(i + 1u);
        for (size_t j = 0; j < 32u; ++j) entry.digest.bytes[j] = src.sha256[j];
        if (!src.levelId || src.sceneName.IsEmpty() || src.sceneName.Size() >= sizeof(entry.scene) ||
            !src.sceneName.CheckUtf8().IsValid() || src.sceneName.ContainsEmbeddedNul() ||
            src.path.Size() >= sizeof(entry.path) || !src.path.StartsWith("res://") || !src.path.EndsWith(".json") ||
            !src.bytes || src.bytes > 4u * 1024u * 1024u || entry.digest.IsZero()) {
            return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid script level asset", at);
        }
        const auto path = pal::Normalize(src.path, app.allocator);
        if (!path) return path.GetError();
        if (path.Value().name.View() != src.path) {
            return MakeRuntimeError(ErrorCode::InvalidArgument, "noncanonical script level path", at);
        }
        for (const auto& prior : state->assets) {
            if (src.levelId == prior.id || src.path == prior.path) {
                return MakeRuntimeError(ErrorCode::DuplicateKey, "duplicate script level asset", at);
            }
        }
        CopyUtf8(entry.scene, sizeof(entry.scene), src.sceneName);
        CopyUtf8(entry.path, sizeof(entry.path), src.path);
        entry.id = src.levelId;
        entry.size = src.bytes;
        if (!state->assets.TryPushBack(entry)) return MakeRuntimeError(ErrorCode::OutOfMemory, "script level copy", at);
    }
    app.scriptLevels = std::move(state);
    return {};
}

void ReceiveScriptLevel(void* context, RuntimeAsyncReadTicket ticket, ErrorCode error,
                        Span<const uint8_t> bytes) noexcept {
    auto& state = *static_cast<ScriptLevelReads*>(context);
    if (!state.Current(ticket)) return;
    if (error != ErrorCode::Ok) {
        state.Finish(error);
    } else if (!state.selected || bytes.Size() != state.selected->size ||
               !(presentation::ComputeSha256(bytes) == state.selected->digest)) {
        state.Finish(ErrorCode::IncompatibleContent);
    } else {
        // Never retain borrowed bytes or replace a world inside the PAL callback.
        state.status.phase = ScriptLevelReadPhase::Ready;
    }
}

void ReleaseScriptRead(Runtime2DAppImpl& app, ScriptLevelReads& state) noexcept {
    if (!state.retire.IsValid()) return;
    const auto old = state.retire;
    state.retire = {};
    (void)app.hostServices->asyncQueue.Cancel({old.session, old.world, old.request, old.version});
    const auto hooks = app.hostServices->producerHooks;
    if (hooks.onCancel) hooks.onCancel(hooks.context, old);
}

// Called between frames. The outgoing step has committed before any producer is notified.
void DriveScriptLevels(Runtime2DApp& app, Runtime2DAppImpl& impl, bool beforeFrame) noexcept {
    auto& state = *impl.scriptLevels;
    if (state.dispatching) return;
    state.dispatching = true;
    ReleaseScriptRead(impl, state);
    if (state.status.phase == ScriptLevelReadPhase::Queued) {
        if (!impl.hostServices->producerHooks.onSubmit) {
            state.Finish(ErrorCode::UnsupportedPlatform);
        } else {
            const auto result = app.SubmitAsyncRead(state.selected->path, state.selected->size, &state, ReceiveScriptLevel);
            if (!result) {
                state.Finish(result.Code());
            }
        }
    }
    if (beforeFrame && state.status.phase == ScriptLevelReadPhase::Ready) {
        state.applying = true;
        const auto switched = impl.LoadLevelTransactional(state.selected->id, state.selected->scene);
        state.applying = false;
        state.Finish(switched.Code());
        if (switched && state.resume) app.SetPaused(false);
    }
    state.dispatching = false;
}

} // namespace

// ============================================================================
// Runtime2DAppImpl Constructor & Core Lifecycle Helpers
// ============================================================================

Runtime2DAppImpl::Runtime2DAppImpl(AllocatorContext parentAlloc, void* clockCtx,
                                   uint64_t (*clockFn)(void*) noexcept) noexcept
    : parentAllocator(parentAlloc),
      monotonicClockContext(clockCtx),
      monotonicClockNs(clockFn),
      memSession(memLedger, parentAlloc),
      frozenVisibilityActors(parentAlloc),
      actorVisibility(parentAlloc),
      candidateActorVisibility(parentAlloc),
      visualVisibility(parentAlloc),
      jobScratchInputs(parentAlloc),
      jobScratchValues(parentAlloc),
      jobScratchFacts(parentAlloc),
      syncSpecsScratch(parentAlloc),
      stepEntityBackup(parentAlloc),
      extractBindingsScratch(parentAlloc),
      extractIndicesScratch(parentAlloc),
      visibleBindingsScratch(parentAlloc),
      registeredLocales(parentAlloc)
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
      ,
      preparingWindows(parentAlloc),
      hudRmlBuffer(parentAlloc),
      hudCandidateRmlOverride(parentAlloc)
#endif
{
    domRoot = memLedger.CreateDomain("runtime2d_root");
    if (domRoot == kInvalidMemoryDomain) {
        return;
    }
    domRuntime = memLedger.CreateDomain("runtime2d", domRoot);
    domRender = memLedger.CreateDomain("render2d", domRoot);
    domUi = memLedger.CreateDomain("ui2d", domRoot);
    domJobs = memLedger.CreateDomain("jobs2d", domRoot);
    domainsReady = (domRoot != kInvalidMemoryDomain) && (domRuntime != kInvalidMemoryDomain) &&
                   (domRender != kInvalidMemoryDomain) && (domUi != kInvalidMemoryDomain) &&
                   (domJobs != kInvalidMemoryDomain);
    if (domainsReady) {
        runtimeDomainAlloc.Bind(&memSession, domRuntime, &SampleClockStatic, this);
        renderDomainAlloc.Bind(&memSession, domRender, &SampleClockStatic, this);
        uiDomainAlloc.Bind(&memSession, domUi, &SampleClockStatic, this);
        jobsDomainAlloc.Bind(&memSession, domJobs, &SampleClockStatic, this);
        allocator = runtimeDomainAlloc.Context();
        renderAllocator = renderDomainAlloc.Context();
        uiAllocator = uiDomainAlloc.Context();
        jobsAllocator = jobsDomainAlloc.Context();
        implObjectBytes = sizeof(Runtime2DAppImpl);
        if (memLedger.OnAllocate(domRuntime, implObjectBytes, implObjectBytes)) {
            implBodyAccounted = true;
        }
    }

    // Rebind internal heap arrays onto the tracked domain allocators.
    frozenVisibilityActors = Array<VisibilityInput>(jobsAllocator);
    actorVisibility = Array<ActorVisibilityResult>(jobsAllocator);
    candidateActorVisibility = Array<ActorVisibilityResult>(jobsAllocator);
    visualVisibility = Array<ActorVisibilityResult>(jobsAllocator);
    jobScratchInputs = Array<uint32_t>(jobsAllocator);
    jobScratchValues = Array<uint32_t>(jobsAllocator);
    jobScratchFacts = Array<jobs::Fact>(jobsAllocator);
    syncSpecsScratch = Array<scene::EntitySpec>(allocator);
    stepEntityBackup = Array<SceneEntityBackup>(allocator);
    extractBindingsScratch = Array<render::SceneSpriteBinding>(renderAllocator);
    extractIndicesScratch = Array<uint32_t>(renderAllocator);
    visibleBindingsScratch = Array<render::SceneSpriteBinding>(renderAllocator);
    registeredLocales = Array<RegisteredLocaleTable>(allocator);
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    preparingWindows = Array<ui::UiWindowPrepareTicket>(uiAllocator);
    hudRmlBuffer = Array<char>(uiAllocator);
    hudCandidateRmlOverride = Array<char>(uiAllocator);
#endif
}

uint64_t Runtime2DAppImpl::SampleMonotonicNs() const noexcept {
    if (monotonicClockNs != nullptr) {
        return monotonicClockNs(monotonicClockContext);
    }
    return fallbackClockNs.fetch_add(UINT64_C(100000), std::memory_order_relaxed) + UINT64_C(100000);
}

void Runtime2DAppImpl::LogEvent(diag::LogLevel level, StringView category, StringView locKey, StringView msg,
                                ErrorCode code) noexcept {
    logger.Log(level, category, code, locKey, msg, {}, SampleMonotonicMs(), presentFrameId, meta.simTick,
               activeWorldKey);
}

void Runtime2DAppImpl::DiscardRolledBackInputCandidate() noexcept {
    if (input.IsInitialized() && input.StepPhase() == input::StepPhase::RollbackPendingRetry) {
        (void)input.DiscardCandidate();
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
        devCandidateRaw = 0u;
#endif
    }
}

void Runtime2DAppImpl::EnterWorldQuarantine(Error primaryErr, Error recErr) noexcept {
    worldQuarantined = true;
    hasRecoveryError = true;
    recoveryError = recErr;
    if (!hasStepError) {
        hasStepError = true;
        lastStepError = primaryErr;
    }
    CopyUtf8(lastFatalError, sizeof(lastFatalError), recErr.message);
    // C23-01: Confirmed unrecoverable fault latches FailureCaptureBuffer + CrashMarker BEFORE ordinary log.
    memSession.CopySnapshot(memSnapScratch);
    diag::FailureCaptureInput cap{};
    cap.errorCode = recoveryError.code != ErrorCode::Ok ? recoveryError.code : lastStepError.code;
    cap.frameId = presentFrameId;
    cap.simTick = meta.simTick;
    cap.worldKey = activeWorldKey;
    cap.memoryTrusted = memSnapScratch.trust.GlobalTrusted();
    cap.memoryHighWaterBytes = memSnapScratch.ReportGlobal().peakActiveBytes;
    cap.diagnosticsSelfBytes = sizeof(logger) + sizeof(failureCapture) + sizeof(crashMarker);
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    cap.diagnosticsSelfBytes += sizeof(frameProfiler);
#endif
    cap.buildId = StringView(buildIdStorage);
    cap.rawMessage = StringView(lastFatalError);
    (void)failureCapture.CaptureSignalSafe(cap);
    diag::CrashMarkerStateMachine::MarkConfirmedCrash(crashMarker, cap.errorCode, meta.simTick);
    LogEvent(diag::LogLevel::Fatal, StringView("Runtime2D.Recovery"), StringView("rt.world_quarantined"),
             StringView(lastFatalError), recErr.code);
}

void Runtime2DAppImpl::ClearTransientError() noexcept {
    hasStepError = false;
    hasRenderError = false;
    lastStepError = Error{};
    lastFatalError[0] = '\0';
}

void Runtime2DAppImpl::ClearWorldQuarantine() noexcept {
    worldQuarantined = false;
    hasRecoveryError = false;
    recoveryError = Error{};
}

void Runtime2DAppImpl::SyncLastFrameReportFromKernel() noexcept {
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

void Runtime2DAppImpl::OnHostReleaseKeysStatic(void* userData) noexcept {
    auto* self = static_cast<Runtime2DAppImpl*>(userData);
    if (self != nullptr) {
        self->HandleHostReleaseKeys();
    }
}

void Runtime2DAppImpl::HandleHostReleaseKeys() noexcept {
    primaryOrigins = {};
    CancelHudPress();
    if (input.IsInitialized()) {
        DiscardRolledBackInputCandidate();
        lastReleaseKeysResult = input.OnHostSuspend(pendingSuspendHostUs, false);
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    for (auto& bits : uiConsumedKeys) bits = 0u;
    ResetAllUiGamepadState(*this, /*dispatchDirectUiSystemRelease=*/true);
    if (uiWindowStack.IsInitialized()) {
        uiWindowStack.OnWindowFocusLost();
        if (hostServices && hostServices->lifecycle.ManualPaused() && !legacyHudFixtureEnabled) {
            // A paused menu action queued before focus loss must not run on reactivation.
            while (uiWindowStack.DrainActionEvents({uiActionScratch, internal::kMaxBufferedUiActions}) != 0u) {
            }
            uiWindowStack.BeginStep(meta.simTick + 1u);
        }
    }
#endif
}

void Runtime2DAppImpl::DisableDevObservationImpl() noexcept {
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
    devProbeLastFrameId = 0u;
#endif
}

void Runtime2DAppImpl::SyncDevObservationWorldReset(uint64_t seed) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
    if (!devProbeActive || !devProbe) {
        return;
    }
    const probe::Session info = devProbe->Info();
    const probe::Request req{info.sessionId, info.worldEpoch, NextDevObservationId()};
    devProbeLastFrameId = 0u;
    if (!req.requestId || devProbe->ResetWithSeed(req, seed != 0u ? seed : UINT64_C(1)).IsErr()) {
        // Once the world commits, never leave a pending capture attached to the old world.
        DisableDevObservationImpl();
    }
#else
    (void)seed;
#endif
}

#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
probe::WorldSnapshotView Runtime2DAppImpl::DevProbePresentationAdapter::QueryWorld() {
    probe::WorldSnapshotView snapshot{};
    observedEntities.Clear();
    if (!app) {
        return snapshot;
    }
    snapshot.tick = app->meta.simTick;
    snapshot.worldKey = app->activeWorldKey;
    snapshot.stateHash = app->worldStateHash;
    snapshot.revision = app->presentFrameId + 1u;
    snapshot.inputAvailable = false;
    // No action acceptance/consumption counters. Expose only the committed raw sequence.
    snapshot.inputLastSequence = app->devCommittedRaw;
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    const auto& latest = app->frameProfiler.Latest();
    const auto cpu = app->frameProfiler.Metrics().QueryMetric(diag::FrameProfiler::CpuTickMs);
    if (latest.presentedFrame && latest.presentedFrame == app->presentFrameId &&
        latest.worldKey == snapshot.worldKey && latest.simTick == snapshot.tick && cpu.IsAvailable()) {
        snapshot.stats.cpuFrameMs = Optional<double>(cpu.value);
    }
#endif
    const SceneWorld* world = app->ActiveSceneWorld();
    if (!world) {
        return snapshot;
    }
    const auto& entities = world->Entities();
    snapshot.stats.aliveEntities = static_cast<uint32_t>(entities.AliveCount());
    if (!observedEntities.Reserve(snapshot.stats.aliveEntities)) {
        snapshot.entitiesComplete = false;
        return snapshot;
    }
    for (uint32_t i = 0; i < entities.Capacity(); ++i) {
        const auto handle = entities.At(i);
        if (!handle.IsValid() || !entities.IsAlive(handle)) {
            continue;
        }
        probe::ObservedEntity e{};
        e.handle = handle.raw;
        if (const auto* observedMeta = world->GetMeta(handle)) {
            e.name = observedMeta->name.View();
            e.tag = observedMeta->tag.View();
        }
        if (const auto* node = world->Tree().Get(handle)) {
            e.posX = node->worldMatrix.m02;
            e.posY = node->worldMatrix.m12;
        }
        if (!observedEntities.TryPushBack(e)) {
            snapshot.entitiesComplete = false;
            break;
        }
    }
    snapshot.entities = Span<const probe::ObservedEntity>(observedEntities.Data(), observedEntities.Size());
    return snapshot;
}

probe::Layout Runtime2DAppImpl::DevProbePresentationAdapter::Query(probe::ViewState) {
    probe::Layout l{};
    if (app == nullptr) {
        return l;
    }
    l.width = app->width;
    l.height = app->height;
    l.metricsRevision = app->screenAdapter.MetricsRevision();
    l.layoutRevision = 0u;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    // Keep the DOM snapshot alive while Probe copies the borrowed strings.
    auto& stack = app->uiWindowStack;
    if (app->uiEnabled && stack.IsInitialized()) {
        const StringView top = stack.GetTopWindowId();
        elems.Clear();
        if (!top.IsEmpty() && stack.CaptureWindowDomSnapshot(top, app->uiAllocator, dom).IsOk() &&
            elems.Reserve(dom.nodes.Size())) {
            for (size_t i = 0u; i < dom.nodes.Size(); ++i) {
                const ui::UiDomNodeSnapshot& node = dom.nodes.Data()[i];
                const ui::UiRectI& r = node.hitRect;
                (void)elems.TryPushBack(probe::Element{node.id.View(), node.tag.View(), node.text.View(),
                                                       r.x, r.y, r.width, r.height, node.visible, node.clickable});
            }
            l.layoutRevision = dom.layoutVersion;
            l.elements = Span<const probe::Element>(elems.Data(), elems.Size());
        }
    }
#endif
    return l;
}

probe::CaptureSource Runtime2DAppImpl::DevProbeGpuCaptureAdapter::Source() const noexcept {
    if (app == nullptr || app->device == nullptr) {
        return probe::CaptureSource::None;
    }
    switch (app->device->GetBackendType()) {
        case rhi::BackendType::WebGL2:
            return probe::CaptureSource::GpuWebGL2;
        case rhi::BackendType::Vulkan:
            return probe::CaptureSource::GpuVulkan;
        case rhi::BackendType::Metal:
            return probe::CaptureSource::GpuMetal;
        case rhi::BackendType::D3D12:
            return probe::CaptureSource::GpuD3D12;
        case rhi::BackendType::Null:
        default:
            return probe::CaptureSource::SoftwareOffscreen;
    }
}

bool Runtime2DAppImpl::DevProbeGpuCaptureAdapter::SupportsReadback() const noexcept {
    return app != nullptr && !app->deviceLost && app->device != nullptr && !app->device->IsLost();
}

uint64_t Runtime2DAppImpl::DevProbeGpuCaptureAdapter::DeviceEpoch() const noexcept {
    return SupportsReadback() ? static_cast<uint64_t>(app->renderer.DeviceGeneration()) : 0u;
}

Result<void> Runtime2DAppImpl::DevProbeGpuCaptureAdapter::SubmitGpuCapture(const probe::GpuCaptureRequest& req) {
    if (app == nullptr || app->deviceLost || app->device == nullptr || app->device->IsLost()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost during SubmitGpuCapture", 109u));
    }
    if (faultMode == DevObservationFaultMode::FailSubmit) {
        faultMode = DevObservationFaultMode::None;
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InternalError, "injected SubmitGpuCapture failure", 109u));
    }
    const uint32_t w = app->width;
    const uint32_t h = app->height;
    const size_t bytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
    pendingRgba.Clear();
    if (!pendingRgba.Reserve(bytes)) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "GPU capture buffer OOM", 109u));
    }
    for (size_t i = 0u; i < bytes; ++i) {
        (void)pendingRgba.TryPushBack(0u);
    }
    Result<void> rb = app->renderer.ReadbackRGBA8(Span<uint8_t>(pendingRgba.Data(), bytes));
    if (rb.IsErr()) {
        pendingRgba.Clear();
        return rb;
    }
    pendingReq = req;
    pendingWidth = w;
    pendingHeight = h;
    pendingValid = true;
    activePendingTaskId = req.taskId;
    activePendingDeviceEpoch = DeviceEpoch();
    // Freeze the successful runtime presentation, not the count of capture requests.
    lastSubmittedFrameId = app->presentFrameId;
    return Result<void>::Success();
}

Result<probe::Pixels> Runtime2DAppImpl::DevProbeGpuCaptureAdapter::PollGpuCapture(uint64_t taskId) {
    if (!pendingValid || taskId != activePendingTaskId || app == nullptr || app->deviceLost ||
        app->device == nullptr || DeviceEpoch() != activePendingDeviceEpoch) {
        pendingValid = false;
        return Result<probe::Pixels>::Failure(
            MakeRuntimeError(ErrorCode::StaleLease, "stale GPU capture poll", 110u));
    }
    if (faultMode == DevObservationFaultMode::FailReadbackOnPoll) {
        faultMode = DevObservationFaultMode::None;
        pendingValid = false;
        return Result<probe::Pixels>::Failure(
            MakeRuntimeError(ErrorCode::InternalError, "injected PollGpuCapture failure", 110u));
    }
    probe::Pixels px{};
    px.frameId = (faultMode == DevObservationFaultMode::StaleFrameIdOnPoll) ? (lastSubmittedFrameId - 1u)
                                                                            : lastSubmittedFrameId;
    px.tick = pendingReq.simTick;
    px.deviceEpoch = activePendingDeviceEpoch;
    px.width = pendingWidth;
    px.height = pendingHeight;
    px.rgba = Span<const uint8_t>(pendingRgba.Data(), pendingRgba.Size());
    px.source = Source();
    px.gpuReadback = (px.source != probe::CaptureSource::SoftwareOffscreen);
    px.sessionId = pendingReq.sessionId;
    px.worldEpoch = (faultMode == DevObservationFaultMode::StaleWorldEpochOnPoll) ? (pendingReq.worldEpoch + 99u)
                                                                                   : pendingReq.worldEpoch;
    faultMode = DevObservationFaultMode::None;
    px.inputSeq = pendingReq.inputSeq;
    px.domVersion = pendingReq.domVersion;
    px.stagingBytes = pendingRgba.Size();
    pendingValid = false;
    return Result<probe::Pixels>::Success(px);
}

void Runtime2DAppImpl::DevProbeGpuCaptureAdapter::CancelGpuCapture(uint64_t) noexcept {
    pendingValid = false;
    pendingRgba.Clear();
}
#endif

// ============================================================================
// Driver Selection (DefaultSandboxSimulation COMPLETELY REMOVED per RFC-0012 WP-11!)
// ============================================================================

ResolvedDriverBinding InspectDriverSelection(const ProjectConfig& config) noexcept {
    ResolvedDriverBinding out{};
    out.policy = config.driverPolicy;
    out.declaredMode = config.simulationMode;
    out.effectiveMode = config.simulationMode;
    out.explicitModeDeclared = config.simulationModeExplicit;
    out.hasCustomSimulation = config.simulation != nullptr;
    out.hasScriptHost = config.scriptHost != nullptr;

    if (config.runtimeMode != RuntimeMode::Runtime2D) {
        out.status = DriverSelectionStatus::UnsupportedRuntimeMode;
        out.driverKind = ResolvedDriverKind::None;
        out.simulationOwnership = SimulationOwnership::None;
        return out;
    }

    if (config.simulationMode == SimulationMode::DefaultSandbox) {
        out.status = config.simulation != nullptr ? DriverSelectionStatus::ConflictingDriverDeclaration
                                                  : DriverSelectionStatus::LegacySandboxForbidden;
        out.driverKind = ResolvedDriverKind::None;
        out.simulationOwnership = SimulationOwnership::None;
        return out;
    }

    if (config.simulationMode == SimulationMode::Unspecified) {
        if (config.driverPolicy == DriverSelectionPolicy::ExplicitRequired || !config.simulationModeExplicit) {
            out.status = DriverSelectionStatus::UndeclaredSimulationMode;
            out.driverKind = ResolvedDriverKind::None;
            out.simulationOwnership = SimulationOwnership::None;
            return out;
        }
        out.status = DriverSelectionStatus::LegacySandboxForbidden;
        out.driverKind = ResolvedDriverKind::None;
        out.simulationOwnership = SimulationOwnership::None;
        return out;
    }

    if (config.simulationMode == SimulationMode::CustomSimulation) {
        if (config.simulation == nullptr) {
            out.status = DriverSelectionStatus::MissingCustomSimulation;
            out.driverKind = ResolvedDriverKind::None;
            out.simulationOwnership = SimulationOwnership::None;
            return out;
        }
        out.status = DriverSelectionStatus::Ok;
        out.driverKind = ResolvedDriverKind::CustomSimulation;
        out.simulationOwnership = SimulationOwnership::CallerOwnedSimulation;
        return out;
    }

    if (config.simulationMode == SimulationMode::ScriptDriven) {
        if (config.simulation != nullptr) {
            out.status = DriverSelectionStatus::ConflictingDriverDeclaration;
            out.driverKind = ResolvedDriverKind::None;
            out.simulationOwnership = SimulationOwnership::None;
            return out;
        }
        if (config.scriptHost == nullptr ||
            (config.dasScriptSource.IsEmpty() && config.scriptHost->CurrentVersion() == 0u)) {
            out.status = DriverSelectionStatus::MissingScriptHost;
            out.driverKind = ResolvedDriverKind::None;
            out.simulationOwnership = SimulationOwnership::None;
            return out;
        }
        out.status = DriverSelectionStatus::Ok;
        out.driverKind = ResolvedDriverKind::ScriptDriven;
        out.simulationOwnership = SimulationOwnership::RuntimeInternalScriptAdapter;
        return out;
    }

    out.status = DriverSelectionStatus::UndeclaredSimulationMode;
    out.driverKind = ResolvedDriverKind::None;
    out.simulationOwnership = SimulationOwnership::None;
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
            return Result<ResolvedDriverBinding>::Failure(MakeRuntimeError(ErrorCode::IncompatibleContent, msg, 70u));
        }
        case DriverSelectionStatus::UndeclaredSimulationMode:
            return Result<ResolvedDriverBinding>::Failure(MakeRuntimeError(
                ErrorCode::InvalidArgument,
                "stage=driver_selection: undeclared simulationMode; explicit ScriptDriven or CustomSimulation required",
                71u));
        case DriverSelectionStatus::LegacySandboxForbidden:
            return Result<ResolvedDriverBinding>::Failure(MakeRuntimeError(
                ErrorCode::IncompatibleContent,
                "stage=driver_selection: DefaultSandbox has been removed (RFC-0012 WP-11); use ScriptDriven or "
                "CustomSimulation",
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

// ============================================================================
// Worker-Thread Policy Inspection & Validation (C03 / C22)
// ============================================================================

ResolvedWorkerThreadConfig InspectWorkerThreadPolicy(int32_t policy) noexcept {
    ResolvedWorkerThreadConfig out{};
    out.requestedPolicy = policy;
    out.hardwareConcurrency = jobs::HardwareConcurrency();
    out.valid = jobs::IsValidWorkerPolicy(policy);
    if (!out.valid) {
        return out;
    }
    out.resolvedWorkers = jobs::ResolveWorkerCount(policy);
#if defined(__EMSCRIPTEN__) || (defined(NOVA_SINGLE_THREADED) && NOVA_SINGLE_THREADED)
    out.clampedForPlatform = (policy != 0);
#else
    const uint32_t available = out.hardwareConcurrency > 1u ? (out.hardwareConcurrency - 1u) : 0u;
    const uint32_t capped = available > jobs::kMaxWorkers ? jobs::kMaxWorkers : available;
    if (policy == static_cast<int32_t>(WorkerThreadPolicy::Auto)) {
        out.clampedForPlatform = (available > jobs::kMaxWorkers) || (out.hardwareConcurrency <= 1u);
    } else if (policy > 0) {
        out.clampedForPlatform = (static_cast<uint32_t>(policy) > capped);
    }
#endif
    return out;
}

Result<ResolvedWorkerThreadConfig> ResolveWorkerThreadPolicy(int32_t policy) noexcept {
    const ResolvedWorkerThreadConfig info = InspectWorkerThreadPolicy(policy);
    if (!info.valid) {
        return Result<ResolvedWorkerThreadConfig>::Failure(MakeRuntimeError(
            ErrorCode::InvalidArgument,
            "stage=jobs_config: invalid worker thread policy (expected Auto=-1, InlineZero=0, or 1..8)", 16u));
    }
    return Result<ResolvedWorkerThreadConfig>::Success(info);
}

// ============================================================================
// Runtime2DApp Lifecycle (Initialize, Shutdown, AdvanceFrame, Pause/Suspend, DeviceLost/Rebind)
// ============================================================================

Runtime2DApp::~Runtime2DApp() { Shutdown(); }

Result<void> Runtime2DApp::Initialize(const ProjectConfig& config) noexcept {
    return InitializeWithPackage(config, nullptr, nullptr);
}

Result<void> Runtime2DApp::InitializeWithWorkers(const ProjectConfig& config,
                                                 const WorkerThreadConfig& workerConfig) noexcept {
    if (!jobs::JobSystem::CanWait()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "stage=init: worker startup requires a waitable owner", 1u);
    }
    Result<ResolvedWorkerThreadConfig> resolvedWorkers = ResolveWorkerThreadPolicy(workerConfig.policy);
    if (resolvedWorkers.IsErr()) {
        return resolvedWorkers.GetError();
    }
    if (workerConfig.visibilityChunkSize == 0u || workerConfig.transformChunkSize == 0u) {
        return MakeRuntimeError(ErrorCode::InvalidArgument,
                                "stage=jobs_config: visibilityChunkSize and transformChunkSize must be > 0", 16u);
    }
    ProjectConfig merged = config;
    merged.workerThreadCount = static_cast<uint32_t>(workerConfig.policy);
    return InitializeInternal(merged, nullptr, nullptr, workerConfig.visibilityChunkSize,
                              workerConfig.transformChunkSize);
}

Result<void> Runtime2DApp::InitializeWithPackage(const ProjectConfig& config, PackageMount mount,
                                                 void* context) noexcept {
    return InitializeInternal(config, mount, context, 64u, 64u);
}

Result<void> Runtime2DApp::InitializeInternal(const ProjectConfig& config, PackageMount mount, void* context,
                                              uint32_t visibilityChunkSize, uint32_t transformChunkSize) noexcept {
    if (!jobs::JobSystem::CanWait()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "stage=init: worker startup requires a waitable owner", 1u);
    }
    if (m_impl && m_impl->mountingPackage) {
        return MakeRuntimeError(ErrorCode::InvalidState, "stage=package: recursive initialization", 1u);
    }
    const int32_t requestedWorkerPolicy = static_cast<int32_t>(config.workerThreadCount);
    Result<ResolvedWorkerThreadConfig> resolvedWorkers = ResolveWorkerThreadPolicy(requestedWorkerPolicy);
    if (resolvedWorkers.IsErr()) {
        return resolvedWorkers.GetError();
    }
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

    const uint64_t worldVersion = NextWorldVersionSeed();
    if (worldVersion == 0u) {
        return MakeRuntimeError(ErrorCode::Overflow, "runtime ticket versions exhausted", 2u);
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

    m_impl->worldDataVersion = worldVersion;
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
    m_impl->enableCompatibilityEmitter = config.enableCompatibilityEmitter;
    m_impl->postUpdatePluginContext = config.postUpdatePluginContext;
    m_impl->postUpdatePluginHook = config.postUpdatePluginHook;
    m_impl->visibilityJobHookContext = config.visibilityJobHookContext;
    m_impl->visibilityJobHook = config.visibilityJobHook;
    m_impl->sceneEntityCapacity =
        config.sceneEntityCapacity >= 64u ? config.sceneEntityCapacity : kDefaultSceneEntityCapacity;
    m_impl->legacyHudFixtureEnabled = config.enableLegacyHudFixture;
    m_impl->prepareHudLocale = config.prepareHudLocale;
    m_impl->hudUserData = config.hudUserData;

    if (m_impl->driverBinding.driverKind == ResolvedDriverKind::CustomSimulation) {
        m_impl->activeSim = config.simulation;
    } else if (m_impl->driverBinding.driverKind == ResolvedDriverKind::ScriptDriven) {
        m_impl->activeSim = &m_impl->scriptDrivenSim;
    } else {
        m_impl->activeSim = nullptr;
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
    m_impl->meta.levelId = config.initialLevelId == 0u ? 1u : config.initialLevelId;

    // 1. Diagnostics, PAL hostServices, LocalizationServer, WorldManager, SyncPlanner, ScriptWorldContext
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
        step = CreateRuntimeAssetMemoryState(*m_impl);
    }
    if (step.IsOk()) {
        step = CreateWave12AuxState(*m_impl);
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
            step = m_impl->syncPlanner->Reserve(m_impl->sceneEntityCapacity);
        }
    }
    if (step.IsOk()) {
        Result<WorldKey> initKey = m_impl->worldManager->Create(m_impl->sceneEntityCapacity);
        if (initKey.IsErr()) {
            step = initKey.GetError();
        } else {
            m_impl->activeWorldKey = initKey.Value();
            if (SceneWorld* sw = m_impl->ActiveSceneWorld()) {
                step = sw->Reserve2DComponents(m_impl->sceneEntityCapacity);
            }
            if (step.IsOk() && m_impl->hostServices) {
                m_impl->hostServices->asyncQueue.SetOwner(m_impl->runtimeSessionId, m_impl->activeWorldKey,
                                                          m_impl->worldDataVersion, false);
            }
        }
    }
    if (step.IsOk()) {
        m_impl->workerPassBatch = MakeUnique<jobs::Batch>(m_impl->jobsAllocator, m_impl->jobsAllocator);
        m_impl->scriptWorldCtx = MakeUnique<ScriptWorldContextAdapter>(m_impl->allocator, m_impl->allocator);
        if (!m_impl->workerPassBatch || !m_impl->scriptWorldCtx) {
            step = Result<void>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "stage=jobs: workerPassBatch/scriptWorldCtx alloc failed", 8u));
        } else if (!m_impl->syncSpecsScratch.Reserve(m_impl->sceneEntityCapacity) ||
                   !m_impl->stepEntityBackup.Reserve(m_impl->sceneEntityCapacity) ||
                   !m_impl->frozenVisibilityActors.Reserve(m_impl->sceneEntityCapacity) ||
                   !m_impl->actorVisibility.Reserve(m_impl->sceneEntityCapacity) ||
                   !m_impl->candidateActorVisibility.Reserve(m_impl->sceneEntityCapacity) ||
                   !m_impl->visualVisibility.Reserve(m_impl->sceneEntityCapacity) ||
                   // A source-loaded interpreter only knows its world ABI after LoadSource.
                   // Reserve before mutating the external host, as for a preloaded world host.
                   (m_impl->scriptHost != nullptr &&
                    (!config.dasScriptSource.IsEmpty() || m_impl->scriptHost->SupportsWorldContext()) &&
                    !m_impl->scriptWorldCtx->Reserve(m_impl->sceneEntityCapacity))) {
            step = Result<void>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "stage=scene: candidate storage reserve failed", 8u));
        } else {
            step = CreateRuntimeJobPipelineState(*m_impl, requestedWorkerPolicy, visibilityChunkSize,
                                                 transformChunkSize, m_impl->sceneEntityCapacity);
        }
    }

    // 2. Renderer2D + Graphics2D + Batcher2D + CanvasComposer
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
        rcfg.shaderManifestV2 = config.shaderManifestV2;
        rcfg.builtinNvsh = config.builtinNvsh;
        step = m_impl->renderer.Initialize(rcfg);
    }
    if (step.IsOk()) {
        step = RegisterInitialProjectTextures(*m_impl, config.initialProjectTextures);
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

    // 3. InputSystem2D + ScreenAdapter + Camera2DSystem
    if (step.IsOk()) {
        InputSystemConfig icfg{};
        icfg.allocator = m_impl->allocator;
        icfg.scope = input::InputScope{m_impl->runtimeSessionId, m_impl->activeWorldKey, 0u};
        icfg.mappingPolicy = ToInputMappingPolicy(config.inputMappingPolicy);
        icfg.customActions = config.customActions;
        icfg.customBindings = config.customBindings;
        ForwardExtendedInputConfig(icfg, config);
        icfg.routeHooks.context = m_impl;
        icfg.routeHooks.hitTest = &Runtime2DAppImpl::RouteHitTestCallback;
        icfg.routeHooks.pointer = &Runtime2DAppImpl::RoutePointerCallback;
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
        icfg.routeHooks.record = [](void* context, const input::RawEvent& raw) noexcept {
            auto& app = *static_cast<Runtime2DAppImpl*>(context);
            using Kind = input::EventKind;
            const Kind kind = raw.event.kind;
            // PumpOnly also runs while the host or game is suspended. Such samples
            // must not become the next gameplay step's raw watermark on resume.
            const bool suspended = app.hostServices && (app.hostServices->lifecycle.ManualPaused() ||
                                                        app.hostServices->lifecycle.HostBlocked());
            if (suspended || kind == Kind::FocusLost || kind == Kind::Resync) {
                app.devPumpedRaw = 0u;
            } else if (kind != Kind::Connect && kind != Kind::Disconnect) {
                app.devPumpedRaw = raw.sequence;
            }
        };
#endif
        step = m_impl->input.Initialize(icfg);
        if (step && config.modalInputGroup != 0u) {
            // Reserve modal bindings even on a headless host. A group only scopes
            // conflicts in ActionMap and would otherwise also run during gameplay.
            input::InputContext reserved{};
            reserved.priority = 800;
            reserved.mode = input::ContextBlockMode::ConsumeMatched;
            reserved.contextGroup = config.modalInputGroup;
            auto token = m_impl->input.PushContext(reserved);
            if (!token) {
                step = token.GetError();
            } else {
                m_impl->modalInputGroup = config.modalInputGroup;
                m_impl->reservedModalActions = std::move(token.Value());
            }
        }
    }
    if (step.IsOk()) {
        step = m_impl->ConfigureScreenAdapter();
    }
    if (step.IsOk()) {
        SeedWave12InitialDisplayMetrics(*m_impl);
        SyncWave12HapticsLifecycle(*m_impl);
    }
    if (step.IsOk()) {
        camera::Camera2DState camState{};
        camState.position = Vec2(static_cast<float>(config.width) * 0.5f, static_cast<float>(config.height) * 0.5f);
        camState.zoom = 1.0f;
        camState.clampToBounds = false;
        step = m_impl->camera.SetCameraState(kPrimaryViewportId, camState);
    }

    // 4. LocalizationServer — ZERO hardcoded built-in languages! Register only project-supplied locales
    //    (plus the requested initialLocale node so SetActiveLocale always succeeds cleanly).
    const StringView initLoc = config.initialLocale.IsEmpty() ? StringView("en-US") : config.initialLocale;
    if (step.IsOk() && !config.enUsCsvOverride.IsEmpty()) {
        step = m_impl->RegisterLocaleCsvInternal(StringView("en-US"), config.enUsCsvOverride);
    }
    if (step.IsOk() && !config.zhHansCsvOverride.IsEmpty()) {
        step = m_impl->RegisterLocaleCsvInternal(StringView("zh-Hans"), config.zhHansCsvOverride);
    }
    if (step.IsOk() && !config.zhHantCsvOverride.IsEmpty()) {
        step = m_impl->RegisterLocaleCsvInternal(StringView("zh-Hant"), config.zhHantCsvOverride);
    }
    const auto tables = config.initialLocaleTables;
    if (step.IsOk() && !tables.IsEmpty()) {
        if (tables.Data() == nullptr) {
            step = MakeRuntimeError(ErrorCode::InvalidArgument, "null initial locale tables", 32u);
        } else if (tables.Size() > i18n::LocalizationServer::kMaxTables - m_impl->registeredLocales.Size()) {
            step = MakeRuntimeError(ErrorCode::OutOfCapacity, "too many initial locale tables", 32u);
        }
        for (size_t i = 0u; step.IsOk() && i < tables.Size(); ++i) {
            const auto& table = tables[i];
            if (table.tag.IsEmpty() || table.tag.Size() >= 32u || table.tag.Data() == nullptr ||
                table.csv.IsEmpty() || table.csv.Size() > 16u * 1024u * 1024u || table.csv.Data() == nullptr ||
                table.tag.ContainsEmbeddedNul()) {
                step = MakeRuntimeError(ErrorCode::InvalidArgument, "invalid initial locale table", 32u);
                break;
            }
            for (size_t j = 0u; j < m_impl->registeredLocales.Size(); ++j) {
                if (StringView(m_impl->registeredLocales.Data()[j].localeTag) == table.tag) {
                    step = MakeRuntimeError(ErrorCode::InvalidArgument, "duplicate initial locale", 32u);
                    break;
                }
            }
            if (step.IsOk()) {
                step = m_impl->RegisterLocaleCsvInternal(table.tag, table.csv);
            }
        }
    }
    if (step.IsOk()) {
        bool hasInitLoc = false;
        for (size_t i = 0u; i < m_impl->registeredLocales.Size(); ++i) {
            if (StringView(m_impl->registeredLocales.Data()[i].localeTag) == initLoc) {
                hasInitLoc = true;
                break;
            }
        }
        if (!hasInitLoc && m_impl->registeredLocales.IsEmpty()) {
            // A project without strings still needs a valid (empty) root table.
            step = m_impl->RegisterLocaleCsvInternal(initLoc, StringView("key,text,args,note\n"));
        } else if (!hasInitLoc) {
            step = Result<void>::Failure(
                MakeRuntimeError(ErrorCode::NotFound, "initial locale not registered by project", 32u));
        }
    }

    // Build once after every project locale and fallback edge has been registered.
    if (step.IsOk()) {
        const auto edges = config.localeFallbacks;
        if (!edges.IsEmpty() && edges.Data() == nullptr) {
            step = MakeRuntimeError(ErrorCode::InvalidArgument, "null locale fallback edges", 32u);
        }
        for (size_t i = 0; step.IsOk() && i < edges.Size(); ++i) {
            const auto& edge = edges.Data()[i];
            step = m_impl->loc->AddFallbackEdge(edge.from, edge.to);
        }
        if (step.IsOk()) {
            step = edges.IsEmpty() ? m_impl->loc->BuildProjectFallbackGraph() : m_impl->loc->BuildFallbackGraph();
        }
    }

    // 5. VFX2D System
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

    // 6. Unified Single-Context UiWindowStack (optional Layer 0 HUD ONLY when explicitly supplied!)
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (step.IsOk() && config.enableUi) {
        ui::IGlyphRasterizer* rast = static_cast<ui::IGlyphRasterizer*>(config.glyphRasterizer);
        if (rast == nullptr) {
#if defined(__EMSCRIPTEN__)
            if (ui::IsWebCanvasGlyphAvailable()) {
                // RmlUi resolves dp against the context DPR and supplies font sizes in
                // backing pixels. Applying the startup DPR again clips fixed-pixel text.
                m_impl->ownedWebRasterizer = MakeUnique<ui::WebCanvasGlyphRasterizer>(m_impl->uiAllocator, 1.0f);
                rast = m_impl->ownedWebRasterizer.Get();
            }
#elif !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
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
        if (step.IsOk()) {
            // Font provider changes and glyph eviction can originate below WindowStack.
            // Invalidate here without re-emitting a notification into the same bridge.
            m_impl->uiSystem.SetTextureInvalidationCallback(
                [](void* data, rhi::TextureHandle, ui::UiBridgeTextureInvalidationReason reason) noexcept {
                    if (reason == ui::UiBridgeTextureInvalidationReason::FontChanged ||
                        reason == ui::UiBridgeTextureInvalidationReason::GlyphPageEvicted) {
                        auto& renderer = static_cast<Runtime2DAppImpl*>(data)->renderer;
                        if (renderer.IsInitialized()) {
                            renderer.InvalidateAllExternalTextureViews();
                        }
                    }
                },
                m_impl);
        }
#if NOVA_UI_ENABLE_DESKTOP_RASTERIZER
        if (step.IsOk() && m_impl->activeRasterizer == nullptr) {
            m_impl->activeRasterizer = m_impl->uiSystem.GetDesktopRasterizer();
        }
#endif
        if (step.IsOk() && !config.rcssOverrideUtf8.IsEmpty()) {
            step = RegisterRcssForRmlLinks(m_impl->uiSystem, config.rmlOverrideUtf8, config.rcssOverrideUtf8);
        }
        if (step.IsOk()) {
            Result<ui::UiContextHandle> wsCtx = m_impl->uiSystem.CreateContext(
                StringView("runtime2d_ui_ctx"), static_cast<int32_t>(config.width), static_cast<int32_t>(config.height),
                m_impl->dpr);
            if (wsCtx.IsErr()) {
                step = wsCtx.GetError();
            } else {
                m_impl->uiCtx = wsCtx.Value();
                step = m_impl->ApplyUiViewport(m_impl->screenAdapter);
            }
        }
        if (step.IsOk()) {
            ui::UiWindowStackConfig wcfg{};
            wcfg.allocator = m_impl->uiAllocator;
            wcfg.uiSystem = &m_impl->uiSystem;
            wcfg.context = m_impl->uiCtx;
            wcfg.initialLocaleTag = initLoc;
            wcfg.initialLocaleGeneration = 0u;
            wcfg.initialSurfaceVersion = m_impl->screenAdapter.MetricsRevision();
            wcfg.initialWorldKey = m_impl->activeWorldKey;
            wcfg.callbacks.userData = m_impl;
            wcfg.callbacks.onCancelTarget = &Runtime2DAppImpl::OnWindowStackCancelTarget;
            wcfg.callbacks.onCancelAllCaptures = &Runtime2DAppImpl::OnWindowStackCancelAllCaptures;
            wcfg.callbacks.onModalBarrierChanged = &Runtime2DAppImpl::OnWindowStackModalBarrierChanged;
            wcfg.callbacks.onExternalTextureInvalidated = &Runtime2DAppImpl::OnWindowStackExternalTextureInvalidated;
            wcfg.localeResolver.userData = m_impl;
            wcfg.localeResolver.resolveText = &Runtime2DAppImpl::ResolveLocaleTextCallback;
            if (!m_impl->preparingWindows.Reserve(ui::UiWindowStack::kMaxWindowStackDepth)) {
                step = Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::OutOfMemory, "stage=ui: window ticket reserve failed", 13u));
            } else {
                step = m_impl->uiWindowStack.Initialize(wcfg);
            }
        }
        if (step.IsOk()) {
            step = BindInitialProjectUiFiles(*m_impl, config.initialProjectUiFiles);
        }
        if (step.IsOk() && config.configureHud != nullptr) {
            step = config.configureHud(m_impl->uiWindowStack);
            if (step.IsOk() && !config.rmlOverrideUtf8.IsEmpty()) {
                ui::UiWindowDesc hudDesc{};
                hudDesc.windowId = StringView("hud");
                hudDesc.mode = ui::UiWindowMode::Overlay;
                hudDesc.rmlContent = config.rmlOverrideUtf8;
                hudDesc.isInlineRml = true;
                hudDesc.handleBackAction = false;
                hudDesc.isHudLayer = true;
                Result<ui::UiWindowHandle> pushedHud = m_impl->uiWindowStack.PushWindow(hudDesc);
                if (pushedHud.IsErr()) {
                    step = pushedHud.GetError();
                }
            }
        }
        if (step.IsOk()) {
            m_impl->windowStackLocaleConsumer = MakeUnique<Runtime2DAppImpl::RuntimeWindowStackLocaleConsumer>(
                m_impl->uiAllocator, m_impl->uiWindowStack, *m_impl);
            if (!m_impl->windowStackLocaleConsumer) {
                step = Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::OutOfMemory, "stage=ui: locale consumer alloc failed", 13u));
            }
        }
        if (step.IsOk()) {
            m_impl->uiEnabled = true;
            step = m_impl->loc->AttachCheckedConsumer(kWindowStackLocaleConsumerOwner,
                                                      m_impl->windowStackLocaleConsumer.Get());
            if (step.IsOk()) {
                m_impl->windowStackLocaleAttached = true;
            }
        }
        if (step.IsOk()) {
            // Pin core UI font atlas descriptor & core HUD/project UI documents in C12 AssetManager (0 B overshoot).
            const uint8_t kCoreFontAtlasDescriptor[] = {
                'N', 'B', 'L', '1',
                0x00u, 0x02u, // pageWidth = 512
                0x00u, 0x02u, // pageHeight = 512
                0x02u, 0x01u, // maxPages = 2, paddingPx = 1
            };
            step = TrackRuntimeCoreUiAsset(*m_impl, kCoreUiFontAtlasAssetGuid, asset::AssetType::Blob,
                                           Span<const uint8_t>(kCoreFontAtlasDescriptor, sizeof(kCoreFontAtlasDescriptor)),
                                           asset::AssetResidencyTier::Pinned);
        }
        if (step.IsOk() && !config.rmlOverrideUtf8.IsEmpty() && config.rmlOverrideUtf8.Data() != nullptr) {
            step = TrackRuntimeCoreUiAsset(
                *m_impl, kCoreHudRmlAssetGuid, asset::AssetType::UIDocument,
                Span<const uint8_t>(reinterpret_cast<const uint8_t*>(config.rmlOverrideUtf8.Data()),
                                    config.rmlOverrideUtf8.Size()),
                asset::AssetResidencyTier::Pinned);
        }
        if (step.IsOk() && !config.rcssOverrideUtf8.IsEmpty() && config.rcssOverrideUtf8.Data() != nullptr) {
            step = TrackRuntimeCoreUiAsset(
                *m_impl, kCoreHudRcssAssetGuid, asset::AssetType::UIStyle,
                Span<const uint8_t>(reinterpret_cast<const uint8_t*>(config.rcssOverrideUtf8.Data()),
                                    config.rcssOverrideUtf8.Size()),
                asset::AssetResidencyTier::Pinned);
        }
        for (size_t i = 0u; step.IsOk() && i < config.initialProjectUiFiles.Size(); ++i) {
            const auto& f = config.initialProjectUiFiles.Data()[i];
            if (!f.contentUtf8.IsEmpty() && f.contentUtf8.Data() != nullptr) {
                const asset::AssetType uiType =
                    f.path.EndsWith(".rml") ? asset::AssetType::UIDocument : asset::AssetType::UIStyle;
                step = TrackRuntimeCoreUiAsset(
                    *m_impl, ProjectUiFileAssetGuid(f.path), uiType,
                    Span<const uint8_t>(reinterpret_cast<const uint8_t*>(f.contentUtf8.Data()), f.contentUtf8.Size()),
                    asset::AssetResidencyTier::Pinned);
            }
        }
    }
#endif
    if (step.IsOk() && !m_impl->uiEnabled && !config.initialProjectUiFiles.IsEmpty()) {
        step = MakeRuntimeError(ErrorCode::UnsupportedPlatform, "initial project UI files require UI");
    }
    if (step.IsOk() && !m_impl->uiEnabled) {
        step = m_impl->loc->AttachCheckedConsumer(kHudLocaleConsumerOwner, &m_impl->textOnlyLocaleConsumer);
        if (step.IsOk()) {
            m_impl->textOnlyLocaleAttached = true;
        }
    }
    if (step.IsOk()) {
        step = m_impl->SwitchLocaleTransactional(initLoc);
        if (step.IsOk()) {
            CopyUtf8(m_impl->meta.activeLocale, sizeof(m_impl->meta.activeLocale), initLoc);
        }
    }

    // 7. Optional script source load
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

    // 8. Initialize EngineApp with RuntimeHostServices + Runtime2DPlugin
    if (step.IsOk()) {
        m_impl->hostServices->glyphAvailable = m_impl->uiEnabled;
        EngineConfig ecfg{};
        ecfg.fixedDeltaSeconds = m_impl->fixedDt;
        ecfg.maxFrameDelta = config.maxFrameDelta > 0.0 ? config.maxFrameDelta : kDefaultMaxFrameDelta;
        ecfg.maxSubSteps = config.maxSubSteps > 0u ? config.maxSubSteps : kDefaultMaxSubSteps;
        ecfg.headless = config.headless;
        ecfg.workers = resolvedWorkers.Value().resolvedWorkers;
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
        void* pMem = m_impl->allocator.AllocateRaw(sizeof(Runtime2DPlugin), alignof(Runtime2DPlugin));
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
                        (void)allocCtx->DeallocateRaw(p, sizeof(Runtime2DPlugin), alignof(Runtime2DPlugin));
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

    if (step.IsOk() && mount != nullptr) {
        // Keep the call on this stack so the host need not persist its boot
        // buffers across a partially initialized public session.
        m_impl->mountingPackage = true;
        step = mount(context, *this);
        m_impl->mountingPackage = false;
        if (step.IsOk() && m_impl->cancelPackageMount) {
            step = MakeRuntimeError(ErrorCode::InvalidState, "stage=package: startup cancelled", 1u);
        }
    }

    if (step && !config.scriptLevelAssets.IsEmpty()) step = ConfigureScriptLevels(*m_impl, config.scriptLevelAssets);

    // 9. Initial game level & world state
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    const bool deferInlineHud = m_impl->uiEnabled && config.configureHud == nullptr && !config.rmlOverrideUtf8.IsEmpty();
#endif
    if (step.IsOk()) {
        CopyUtf8(m_impl->meta.gameId, sizeof(m_impl->meta.gameId), config.gameId);
        m_impl->meta.rngState = config.initialRngSeed;
        m_impl->meta.rngInc = 1u;
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        m_impl->inlineHudPending = deferInlineHud;
#endif
        step = LoadLevel(config.initialLevelId, config.initialSceneName);
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        m_impl->inlineHudPending = false;
#endif
    }
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
    // During initialization, visual setup is also required for a usable host.
    if (step && m_impl->livePresentation.bundle && !m_impl->livePresentation.bundle->lastSpineAdvance.IsOk()) {
        step = m_impl->livePresentation.bundle->lastSpineAdvance;
    }
#endif

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    // RenderFrame can precede the first fixed step. Resolve the committed
    // model values now without advancing any UI clocks.
    if (step.IsOk() && m_impl->uiEnabled && !config.initialProjectUiFiles.IsEmpty() &&
        m_impl->uiWindowStack.GetStackDepth() != 0u) {
        step = m_impl->uiWindowStack.Update(0.0);
    }
    // For inline RML HUDs without a custom configureHud hook, bind declarations & push HUD
    // AFTER LoadLevel/on_reset so script stage_ui_bind_{i32,f32,bool,text} types win first.
    if (step.IsOk() && deferInlineHud) {
        step = AutoBindInlineRmlDeclarations(m_impl->uiWindowStack, config.rmlOverrideUtf8);
        if (step.IsOk()) {
            ui::UiWindowDesc hudDesc{};
            hudDesc.windowId = StringView("hud");
            hudDesc.mode = ui::UiWindowMode::Overlay;
            hudDesc.rmlContent = config.rmlOverrideUtf8;
            hudDesc.isInlineRml = true;
            hudDesc.handleBackAction = false;
            hudDesc.isHudLayer = true;
            Result<ui::UiWindowHandle> pushedHud = m_impl->uiWindowStack.PushWindow(hudDesc);
            if (pushedHud.IsErr()) {
                step = pushedHud.GetError();
            }
        }
    }
#endif

    if (step.IsErr()) {
        Shutdown();
        return step;
    }

    m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D"), StringView("rt.init"),
                     StringView("Runtime2DApp initialized"));
    {
        char workerDiagMsg[160]{};
        const uint32_t actualWorkers = m_impl->kernel ? m_impl->kernel->Jobs().Workers() : 0u;
        const ResolvedWorkerThreadConfig& rw = resolvedWorkers.Value();
        const int diagLen = snprintf(
            workerDiagMsg, sizeof(workerDiagMsg),
            "jobs_init requestedPolicy=%d resolvedWorkers=%u actualWorkers=%u hwConcurrency=%u clamped=%d",
            static_cast<int>(rw.requestedPolicy), static_cast<unsigned>(rw.resolvedWorkers),
            static_cast<unsigned>(actualWorkers), static_cast<unsigned>(rw.hardwareConcurrency),
            rw.clampedForPlatform ? 1 : 0);
        if (diagLen > 0) {
            const size_t msgLen = static_cast<size_t>(diagLen) < sizeof(workerDiagMsg)
                                      ? static_cast<size_t>(diagLen)
                                      : (sizeof(workerDiagMsg) - 1u);
            m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Jobs"), StringView("rt.jobs_init"),
                             StringView(workerDiagMsg, msgLen));
        }
    }
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    m_scriptReloadGeneration = 0u;
    m_lastScriptReloadDurationUs = 0u;
    m_scriptStructuredErrorCount = 0u;
#endif
    return Result<void>::Success();
}

Result<void> Runtime2DApp::RegisterProjectUiFile(StringView path, StringView contentUtf8) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (!IsInitialized() || !m_impl->uiEnabled || CommittedStepCount() != 0u) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI registration outside boot", 43u));
    }
    auto validated = ValidateProjectUiFile(path, contentUtf8);
    if (validated.IsErr()) {
        return validated;
    }
    const bool rml = path.EndsWith(".rml");
    Result<void> step = m_impl->uiSystem.SetMemoryFile(path, contentUtf8);
    if (step.IsOk() && rml) {
        // on_reset has already registered typed fields. Only add missing bindings.
        step = AutoBindInlineRmlDeclarations(m_impl->uiWindowStack, contentUtf8);
    }
    if (step.IsOk() && !contentUtf8.IsEmpty() && contentUtf8.Data() != nullptr) {
        step = TrackRuntimeCoreUiAsset(
            *m_impl, ProjectUiFileAssetGuid(path), rml ? asset::AssetType::UIDocument : asset::AssetType::UIStyle,
            Span<const uint8_t>(reinterpret_cast<const uint8_t*>(contentUtf8.Data()), contentUtf8.Size()),
            asset::AssetResidencyTier::Pinned);
    }
    return step;
#else
    (void)path;
    (void)contentUtf8;
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "UI disabled at build time", 45u));
#endif
}

void Runtime2DApp::Shutdown() noexcept {
    if (m_impl && m_impl->scriptLevels && m_impl->scriptLevels->dispatching) return;
    if (m_impl && m_impl->updatingSurface) {
        // Surface callbacks borrow the renderer and context until publication
        // or rollback. The owner retries shutdown after returning to the host.
        return;
    }
    if (m_impl && m_impl->mountingPackage) {
        // Defer disposal until the host releases any borrowed references.
        m_impl->cancelPackageMount = true;
        return;
    }
    if (m_impl != nullptr) {
        if (!m_impl->subsystemsShutDown) {
            // A callback can request shutdown while its frame still borrows the
            // kernel, staged input and host services. Drain before tearing them
            // down. The owner retries Shutdown after the frame has returned.
            if (m_impl->kernel) {
                m_impl->kernel->Shutdown();
                if (!m_impl->kernel->Stopped()) {
                    return;
                }
            }
            m_impl->DisableDevObservationImpl();
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
            ReleaseTelemetryTrimSlot(m_impl);
#endif
            m_impl->renderer.CancelPendingReadback();
            if (m_impl->hostServices) {
                m_impl->hostServices->onReleaseKeys = nullptr;
                m_impl->hostServices->onReleaseKeysCtx = nullptr;
                if (m_impl->scriptLevels) {
                    m_impl->scriptLevels->dispatching = true;
                    m_impl->scriptLevels->Invalidate();
                    ReleaseScriptRead(*m_impl, *m_impl->scriptLevels);
                }
                m_impl->hostServices->producerHooks = RuntimeAsyncReadProducerHooks{};
                m_impl->hostServices->asyncQueue.BeginShutdown();
            }
            m_impl->CancelHudPress();
            m_impl->primaryOrigins = {};
            m_impl->ClearBufferedUiActions();

            m_impl->kernel.Reset();
            m_impl->activeSim = nullptr;
            m_impl->scriptHost = nullptr;
            m_impl->postUpdatePluginContext = nullptr;
            m_impl->postUpdatePluginHook = nullptr;
            m_impl->visibilityJobHookContext = nullptr;
            m_impl->visibilityJobHook = nullptr;

            if (m_impl->stagedTransition.pendingVfxGeneration != 0u) {
                m_impl->CancelCandidateVfx(m_impl->stagedTransition.pendingVfxGeneration);
            }
            m_impl->stagedTransition.Reset();

            m_impl->workerPassBatch.Reset();
            m_impl->scriptWorldCtx.Reset();
            m_impl->legacySimScratch.Reset();

            if (m_impl->device != nullptr && !m_impl->device->IsLost()) {
                (void)m_impl->device->WaitIdle();
            }

            if (m_impl->loc) {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
                if (m_impl->windowStackLocaleAttached) {
                    m_impl->loc->DetachConsumer(kWindowStackLocaleConsumerOwner);
                    m_impl->windowStackLocaleAttached = false;
                }
#endif
                if (m_impl->textOnlyLocaleAttached) {
                    m_impl->loc->DetachConsumer(kHudLocaleConsumerOwner);
                    m_impl->textOnlyLocaleAttached = false;
                }
            }

            m_impl->DiscardExtractedCandidateFrame();
            m_impl->renderer.ReleaseExternalTextureViews();
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
            m_impl->windowStackLocaleConsumer.Reset();
            m_impl->hudRmlBuffer.Reset();
            m_impl->hudCandidateRmlOverride.Reset();
            m_impl->preparingWindows.Reset();
            m_impl->uiCtx = ui::UiContextHandle{};
            if (m_impl->uiSystem.IsInitialized()) {
                m_impl->uiSystem.SetTextureInvalidationCallback(nullptr, nullptr);
            }
            if (m_impl->uiWindowStack.IsInitialized()) {
                m_impl->uiWindowStack.SetCallbacks(ui::UiWindowStackCallbacks{});
                m_impl->uiWindowStack.Shutdown();
            }
            if (m_impl->uiSystem.IsInitialized()) {
                m_impl->uiSystem.Shutdown();
            }
#if defined(__EMSCRIPTEN__)
            m_impl->ownedWebRasterizer.Reset();
#elif !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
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
            m_impl->projectAtlases.Reset();
            m_impl->vfxProjectTextures.Reset();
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
            m_impl->ShutdownLivePresentation(true);
            m_impl->renderer.Shutdown();
            if (m_impl->device != nullptr && !m_impl->device->IsLost()) {
                (void)m_impl->device->WaitIdle();
                m_impl->device->CollectGarbage();
            }

            m_impl->reservedModalActions.Reset();
            m_impl->pauseContextToken.Reset();
            m_impl->input.Shutdown();
            m_impl->registeredLocales.Reset();
            m_impl->loc.Reset();

            m_impl->frozenVisibilityActors.Reset();
            m_impl->actorVisibility.Reset();
            m_impl->candidateActorVisibility.Reset();
            m_impl->visualVisibility.Reset();
            m_impl->jobScratchInputs.Reset();
            m_impl->jobScratchValues.Reset();
            m_impl->jobScratchFacts.Reset();
            m_impl->syncSpecsScratch.Reset();
            m_impl->stepEntityBackup.Reset();
            m_impl->extractBindingsScratch.Reset();
            m_impl->extractIndicesScratch.Reset();
            m_impl->visibleBindingsScratch.Reset();
            DestroyRuntimeJobPipelineState(*m_impl);
            DestroyWave12AuxState(*m_impl);

            m_impl->scriptLevels.Reset();
            m_impl->hostServices.Reset();
            DestroyRuntimeAssetMemoryState(*m_impl);
            m_impl->subsystemsShutDown = true;
        }

        if (!m_impl->memSession.DrainRetained(m_impl->SampleMonotonicNs()) ||
            !m_impl->memSession.BeginFinalTeardown(m_finalReleases)) {
            return;
        }
        m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D"), StringView("rt.shutdown"),
                         StringView("Runtime2DApp subsystems shut down"));
        diag::CrashMarkerStateMachine::EndSessionCleanly(m_impl->crashMarker, m_impl->meta.simTick);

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
        ReleaseRuntimeDomainHookSlot(rawImpl);
        if (!m_finalReleases.DrainDetached(m_allocator) ||
            !m_allocator.DeallocateRaw(rawImpl, sizeof(Runtime2DAppImpl), alignof(Runtime2DAppImpl))) {
            m_retainedImplStorage = rawImpl;
            m_retainedImplBytes = sizeof(Runtime2DAppImpl);
            m_retainedImplAlign = alignof(Runtime2DAppImpl);
            return;
        }
        m_allocator = AllocatorContext{};
        return;
    }

    if (m_retainedImplStorage != nullptr) {
        if (m_finalReleases.DrainDetached(m_allocator) &&
            m_allocator.DeallocateRaw(m_retainedImplStorage, m_retainedImplBytes, m_retainedImplAlign)) {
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

bool Runtime2DApp::CanDriveWorld() const noexcept {
    return IsInitialized() && !m_impl->mountingPackage && !m_impl->updatingSurface &&
           (!m_impl->scriptLevels || !m_impl->scriptLevels->dispatching);
}

Result<void> Runtime2DApp::AdvanceFrame(double realDeltaSeconds) noexcept {
    if (!CanDriveWorld()) {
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
        m_impl->lastFrameResult.code = RuntimeFrameResultCode::Failed;
        m_impl->lastFrameResult.firstError = MakeRuntimeError(
            ErrorCode::InvalidState, "world quarantined; explicit snapshot or level recovery required", 80u);
        return Result<void>::Failure(m_impl->lastFrameResult.firstError);
    }
    if (m_impl->deviceLost || m_impl->device == nullptr || m_impl->device->IsLost() || m_impl->renderer.IsDeviceLost()) {
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
        m_impl->frameProfiler.OnDeviceLost();
#endif
        m_impl->lastFrameResult.code = RuntimeFrameResultCode::Failed;
        m_impl->lastFrameResult.firstError =
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost; call RebindDevice before advancing frame", 20u);
        return Result<void>::Failure(m_impl->lastFrameResult.firstError);
    }
    if (m_impl->scriptLevels) {
        DriveScriptLevels(*this, *m_impl, true);
        if (m_impl->worldQuarantined) return m_impl->lastStepError;
    }
    m_impl->ClearTransientError();
    m_impl->lastFrameResult = RuntimeFrameResult{};
    m_impl->lastFrameResult.code = RuntimeFrameResultCode::NoOutput;
    m_impl->lastFrameResult.sessionId = m_impl->runtimeSessionId;
    m_impl->lastFrameResult.worldKey = m_impl->activeWorldKey;
    m_impl->lastFrameResult.surfaceVersion = m_impl->screenAdapter.MetricsRevision();
    m_impl->lastFrameResult.deviceGeneration = m_impl->renderer.DeviceGeneration();

#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    const uint64_t beforePresent = m_impl->presentFrameId;
    m_impl->frameProfiler.Begin(realDeltaSeconds, ReadProfileClock(*m_impl));
#endif
    Wave12AuxState* wave12Aux = LookupWave12AuxState(m_impl);
    const uint64_t prevTimingRecorded =
        (m_impl->kernel && m_impl->kernel->FrameTiming()) ? m_impl->kernel->FrameTiming()->TotalRecorded() : 0u;
    if (wave12Aux != nullptr) {
        wave12Aux->BeginFrameTiming(m_impl->SampleMonotonicNs());
    }
    Result<void> r = m_impl->kernel->Tick(realDeltaSeconds);
    if (wave12Aux != nullptr) {
        const uint64_t nextTimingRecorded =
            (m_impl->kernel && m_impl->kernel->FrameTiming()) ? m_impl->kernel->FrameTiming()->TotalRecorded() : 0u;
        if (nextTimingRecorded > prevTimingRecorded) {
            const FrameReport& kr = m_impl->kernel->LastFrameReport();
            wave12Aux->EndFrameTiming(m_impl->SampleMonotonicNs(), kr.committedSteps, kr.wasHitstop);
        } else {
            wave12Aux->CancelFrameTiming();
        }
    }
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    const uint64_t tickEndNs = ReadProfileClock(*m_impl);
#endif
    m_impl->SyncLastFrameReportFromKernel();
    if (m_impl->pendingPauseRequest) {
        const bool pv = m_impl->pendingPauseValue;
        m_impl->pendingPauseRequest = false;
        SetPaused(pv);
    }
    if (m_impl->scriptLevels) DriveScriptLevels(*this, *m_impl, false);
    m_impl->lastFrameResult.committedSteps = m_impl->lastFrameReport.committedSteps;
    m_impl->lastFrameResult.frameId = m_impl->presentFrameId;
    m_impl->lastFrameResult.simTick = m_impl->meta.simTick;
    m_impl->lastFrameResult.worldKey = m_impl->activeWorldKey;
    m_impl->lastFrameResult.surfaceVersion = m_impl->screenAdapter.MetricsRevision();
    m_impl->lastFrameResult.deviceGeneration = m_impl->renderer.DeviceGeneration();
    m_impl->lastFrameResult.directToDefaultFramebuffer = m_impl->renderer.LastFrameUsedDirectTarget();
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    m_impl->frameProfiler.End(tickEndNs, {0u, m_impl->presentFrameId != beforePresent ? m_impl->presentFrameId : 0u,
                                         m_impl->activeWorldKey, m_impl->meta.simTick, m_impl->renderer.DeviceGeneration()},
                              m_impl->lastFrameReport.committedSteps);
    if (r.IsOk() && !m_impl->hasStepError && !m_impl->hasRenderError) {
        PublishSubsystemTelemetry();
    }
#endif

    if (r.IsOk() && (m_impl->hasStepError || m_impl->hasRenderError)) {
        m_impl->lastFrameResult.code = RuntimeFrameResultCode::Failed;
        m_impl->lastFrameResult.firstError = m_impl->lastStepError;
        m_impl->lastFrameResult.firstErrorStage = m_impl->lastFrameReport.failedStage;
        return Result<void>::Failure(m_impl->lastStepError);
    }
    if (r.IsErr()) {
        if (detail::IsPresentationBackpressure(r.GetError())) {
            m_impl->lastFrameResult.code = RuntimeFrameResultCode::FrameSlotBusy;
        } else {
            m_impl->lastFrameResult.code = RuntimeFrameResultCode::Failed;
        }
        m_impl->lastFrameResult.firstError = r.GetError();
        m_impl->lastFrameResult.firstErrorStage = m_impl->lastFrameReport.failedStage;
    }
    return r;
}

RuntimeFrameResultCode Runtime2DApp::AdvanceFrameWithResult(double realDeltaSeconds) noexcept {
    if (!CanDriveWorld()) {
        return RuntimeFrameResultCode::Failed;
    }
    const Result<void> result = AdvanceFrame(realDeltaSeconds);
    if (result.IsErr()) {
        m_impl->lastFrameResult.code = detail::IsPresentationBackpressure(result.GetError())
                                           ? RuntimeFrameResultCode::FrameSlotBusy : RuntimeFrameResultCode::Failed;
        m_impl->lastFrameResult.firstError = result.GetError();
    }
    return m_impl->lastFrameResult.code;
}

Result<void> Runtime2DApp::AdvanceToMonotonicTime(double nowSeconds) noexcept {
    if (!CanDriveWorld()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 21u));
    }
    m_impl->hostServices->nowSeconds = nowSeconds;
    const double dt = m_impl->frameClock.Sample(m_impl->hostServices->Services());
    return AdvanceFrame(dt);
}

Result<void> Runtime2DApp::StepFixedTicks(uint32_t count) noexcept {
    if (!CanDriveWorld()) {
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
    if (m_impl->scriptLevels) {
        DriveScriptLevels(*this, *m_impl, true);
        if (m_impl->worldQuarantined) return m_impl->lastStepError;
    }
    m_impl->ClearTransientError();
    m_impl->presentingExplicitTick = true;
    Wave12AuxState* wave12Aux = LookupWave12AuxState(m_impl);
    const uint64_t prevTimingRecorded =
        (m_impl->kernel && m_impl->kernel->FrameTiming()) ? m_impl->kernel->FrameTiming()->TotalRecorded() : 0u;
    if (wave12Aux != nullptr) {
        wave12Aux->BeginFrameTiming(m_impl->SampleMonotonicNs());
    }
    Result<void> r = m_impl->kernel->StepFixedTicks(count);
    if (wave12Aux != nullptr) {
        const uint64_t nextTimingRecorded =
            (m_impl->kernel && m_impl->kernel->FrameTiming()) ? m_impl->kernel->FrameTiming()->TotalRecorded() : 0u;
        if (nextTimingRecorded > prevTimingRecorded) {
            const FrameReport& kr = m_impl->kernel->LastFrameReport();
            wave12Aux->EndFrameTiming(m_impl->SampleMonotonicNs(), kr.committedSteps, kr.wasHitstop);
        } else {
            wave12Aux->CancelFrameTiming();
        }
    }
    if (m_impl->scriptLevels) DriveScriptLevels(*this, *m_impl, false);
    m_impl->presentingExplicitTick = false;
    m_impl->SyncLastFrameReportFromKernel();
    if (m_impl->pendingPauseRequest) {
        const bool pv = m_impl->pendingPauseValue;
        m_impl->pendingPauseRequest = false;
        SetPaused(pv);
    }
    if (r.IsOk() && (m_impl->hasStepError || m_impl->hasRenderError)) {
        return Result<void>::Failure(m_impl->lastStepError);
    }
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    if (r.IsOk()) {
        PublishSubsystemTelemetry();
    }
#endif
    return r;
}

void Runtime2DApp::SetPaused(bool paused) noexcept {
    if (m_impl != nullptr && !m_impl->mountingPackage && m_impl->hostServices) {
        const pal::LifecycleTransition tr = m_impl->hostServices->SetManualPaused(paused);
        SyncWave12HapticsLifecycle(*m_impl);
        if (m_impl->input.IsInitialized()) {
            if (paused) {
                m_impl->DiscardRolledBackInputCandidate();
                m_impl->CancelHudPress();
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
                m_impl->DrainPausedHudActions();
#endif
                m_impl->input.PopContext(m_impl->pauseContextToken);
            }
        }
        (void)m_impl->RefreshLocalizedHudStrings();
        m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Lifecycle"),
                         paused ? StringView("rt.pause") : StringView("rt.resume"),
                         paused ? StringView("paused") : StringView("resumed"));
    }
}

bool Runtime2DApp::IsPaused() const noexcept { return IsManualPaused(); }
bool Runtime2DApp::IsManualPaused() const noexcept {
    return m_impl != nullptr && m_impl->hostServices && m_impl->hostServices->lifecycle.ManualPaused();
}
bool Runtime2DApp::IsHostBlocked() const noexcept {
    return m_impl != nullptr && m_impl->hostServices && m_impl->hostServices->lifecycle.HostBlocked();
}
bool Runtime2DApp::CanDeferInputRelease(bool entering, const Result<void>& notification) const noexcept {
    return entering && notification.Code() == ErrorCode::OutOfCapacity && IsHostBlocked() &&
           m_impl->hostServices->lifecycle.InputReleasePending() &&
           m_impl->lastReleaseKeysResult.Code() == ErrorCode::OutOfCapacity;
}
bool Runtime2DApp::CanAcceptUiInput() const noexcept {
    return m_impl != nullptr && !m_impl->mountingPackage && m_impl->hostServices &&
           m_impl->hostServices->lifecycle.CanAcceptUiInput() &&
           !IsDeviceLost();
}
bool Runtime2DApp::CanAcceptGameplayInput() const noexcept {
    return m_impl != nullptr && !m_impl->mountingPackage && m_impl->hostServices &&
           m_impl->hostServices->lifecycle.CanAcceptGameplayInput() &&
           !IsDeviceLost();
}

Result<void> Runtime2DApp::SetSuspendReason(HostSuspendReason reason, bool active, uint64_t hostUs) noexcept {
    if (!CanDriveWorld()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 23u));
    }
    const pal::SuspendReason palReason = ToPalSuspendReason(reason);
    if (palReason == pal::SuspendReason::None) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid HostSuspendReason", 23u));
    }
    m_impl->pendingSuspendHostUs = hostUs;
    m_impl->lastReleaseKeysResult = Result<void>::Success();
    const pal::LifecycleTransition tr = m_impl->hostServices->SetSuspendReason(
        palReason, active, &m_impl->lastReleaseKeysResult);
    SyncWave12HapticsLifecycle(*m_impl);
    Result<void> r = m_impl->lastReleaseKeysResult;
    if (r.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Lifecycle"), StringView("rt.release_pending"),
                         StringView("input release pending until next lifecycle notification"), r.Code());
    }
    if (tr.reasonChanged) {
        (void)m_impl->RefreshLocalizedHudStrings();
        if (tr.becameHostBlocked) {
            m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Lifecycle"), StringView("rt.host_suspend"),
                             StringView("host suspended"));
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
    if (!CanDriveWorld()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 23u));
    }
    Result<void> r = SetSuspendReason(HostSuspendReason::Blur, true, hostUs);
    m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Lifecycle"), StringView("rt.focus_lost"),
                     StringView("window focus lost"));
    return r;
}

Result<void> Runtime2DApp::OnFocusGained(uint64_t hostUs) noexcept {
    if (!CanDriveWorld()) {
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
    if (!CanDriveWorld()) {
        return;
    }
    m_impl->deviceLost = true;
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    m_impl->frameProfiler.OnDeviceLost();
#endif
    m_impl->pendingDeviceRecoveryGen = 0u;
    m_impl->overrideColorView = rhi::TextureViewHandle{};
    m_impl->pendingSuspendHostUs = 0u;
    if (m_impl->hostServices) {
        m_impl->lastReleaseKeysResult = Result<void>::Success();
        (void)m_impl->hostServices->SetSuspendReason(
            pal::SuspendReason::DeviceLost, true, &m_impl->lastReleaseKeysResult);
    }
    SyncWave12HapticsLifecycle(*m_impl);
    if (m_impl->input.IsInitialized()) {
        m_impl->DiscardRolledBackInputCandidate();
        m_impl->input.ClearPointerDown();
    }
    m_impl->ClearBufferedUiActions();
    m_impl->DiscardExtractedCandidateFrame();
    m_impl->vfxOutputSet.MarkDeviceLost(&m_impl->vfxSystem);
    m_impl->lastVfxRenderStats.outputState =
        static_cast<VfxOutputState>(static_cast<uint8_t>(m_impl->vfxOutputSet.State()));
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
    if (!CanDriveWorld()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 61u));
    }
    if (newDevice == nullptr) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "null newDevice for RebindDevice", 62u));
    }
    if (newDevice->IsLost()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::DeviceLost, "replacement device is already lost", 63u));
    }

    // Reject an incompatible replacement before abandoning UI views and the old package lease.
    const Result<void> valid = m_impl->renderer.ValidateReplacementDevice(newDevice);
    if (valid.IsErr()) {
        return valid;
    }
    if (m_impl->hostServices && m_impl->hostServices->lifecycle.InputReleasePending() &&
        m_impl->hostServices->lifecycle.HasReason(pal::SuspendReason::DeviceLost)) {
        m_impl->lastReleaseKeysResult = Result<void>::Success();
        (void)m_impl->hostServices->SetSuspendReason(
            pal::SuspendReason::DeviceLost, true, &m_impl->lastReleaseKeysResult);
        if (m_impl->lastReleaseKeysResult.IsErr()) {
            return m_impl->lastReleaseKeysResult;
        }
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
    if (m_impl->livePresentation.bundle && m_impl->livePresentation.bundle->lastReboundHadError) {
        const auto error = m_impl->livePresentation.bundle->lastReboundError;
        failRecovery();
        OnDeviceLost();
        return error;
    }
    m_impl->overrideColorView = rhi::TextureViewHandle{};
    m_impl->renderer.ConfigureGraphics(m_impl->graphics);

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiEnabled && m_impl->uiSystem.IsInitialized()) {
        r = m_impl->uiSystem.RebindDevice(newDevice);
        if (r.IsOk() && m_impl->uiCtx.IsValid()) {
            r = m_impl->uiSystem.UpdateContext(m_impl->uiCtx, 0.0);
        }
        if (r.IsErr()) {
            failRecovery();
            OnDeviceLost();
            return r;
        }
    }
#endif

    m_impl->vfxSystem.SetDeviceCaps(newDevice->GetCaps());
    const bool needSpawn = !m_impl->vfxHandle.IsValid() || !m_impl->vfxSystem.IsAlive(m_impl->vfxHandle);
    uint32_t nextVfx = 0u;
    if (needSpawn) {
        const Vec2 anchor = m_impl->ResolveVfxAnchorForMeta(m_impl->meta);
        r = m_impl->SpawnCandidateVfx(m_impl->activeWorldKey, anchor.x, anchor.y, nextVfx);
    }
    VfxOutputResourceSet outputs;
    if (r.IsOk()) {
        r = m_impl->PrepareVfxOutputSet(outputs, needSpawn ? nextVfx : m_impl->vfxHandle.generation,
                                        m_impl->hasLoadedVfxEffect ? &m_impl->loadedVfxEffect : nullptr,
                                        m_impl->hasLoadedVfxEmitter ? &m_impl->loadedVfxEmitter : nullptr);
    }
    if (r.IsErr()) {
        m_impl->CancelCandidateVfx(nextVfx);
        failRecovery();
        OnDeviceLost();
        return r;
    }
    if (needSpawn) {
        m_impl->CommitCandidateVfx(m_impl->activeWorldKey, nextVfx, m_impl->meta.vfxStepCount, std::move(outputs));
    } else {
        m_impl->CommitVfxOutputSet(std::move(outputs));
    }

    m_impl->deviceLost = false;
    if (recoveryGen != 0u && m_impl->hostServices) {
        (void)m_impl->hostServices->lifecycle.CompleteDeviceRecovery(recoveryGen, true);
    }
    SyncWave12HapticsLifecycle(*m_impl);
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

uint64_t Runtime2DApp::ActiveWorldKey() const noexcept {
    return m_impl != nullptr ? m_impl->activeWorldKey : 0u;
}

Result<void> Runtime2DApp::ExecuteStepBoundaryReload(const StepBoundaryReloadOps& ops) noexcept {
    if (!CanDriveWorld()) {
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

#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    const uint64_t reloadStartNs = m_impl->SampleMonotonicNs();
    auto recordReloadTelemetry = [&](bool succeeded) noexcept {
        const uint64_t reloadEndNs = m_impl->SampleMonotonicNs();
        m_lastScriptReloadDurationUs =
            (reloadEndNs >= reloadStartNs) ? ((reloadEndNs - reloadStartNs) / UINT64_C(1000)) : 0u;
        if (succeeded) {
            ++m_scriptReloadGeneration;
        } else {
            ++m_scriptStructuredErrorCount;
        }
        PublishSubsystemTelemetry();
    };
#endif

    const uint64_t baseline =
        (m_impl->activeWorldKey * UINT64_C(0x9E3779B97F4A7C15)) ^ (m_impl->meta.simTick << 16u) ^
        m_impl->worldDataVersion;

    // Preflight the old state before any stop/drain side effects.
    const uint32_t previousVersion = ops.syncScriptFieldsAfterPublish && m_impl->scriptHost
        ? m_impl->scriptHost->CurrentVersion() : 0u;
    if (previousVersion != 0u) {
        ScriptFieldKV prevScriptFields[kMaxScriptFields]{};
        uint32_t prevCount = 0u;
        auto exp = ExportCheckedScriptFields(*m_impl->scriptHost, prevScriptFields, prevCount);
        if (exp.IsErr()) {
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
            recordReloadTelemetry(false);
#endif
            return exp;
        }
    }

    if (ops.prepare != nullptr) {
        Result<void> pr = ops.prepare(ops.context, baseline);
        if (pr.IsErr()) {
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
            recordReloadTelemetry(false);
#endif
            return pr;
        }
    }

    auto abortCandidate = [&]() noexcept {
        if (ops.abort != nullptr) {
            ops.abort(ops.context);
        }
    };

    if (ops.stop != nullptr) {
        Result<void> sr = ops.stop(ops.context);
        if (sr.IsErr()) {
            abortCandidate();
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
            recordReloadTelemetry(false);
#endif
            return sr;
        }
    }
    if (m_impl->kernel && m_impl->kernel->Jobs().Busy()) {
        Result<void> jr = m_impl->kernel->Jobs().CancelAndDrain();
        if (jr.IsErr()) {
            abortCandidate();
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
            recordReloadTelemetry(false);
#endif
            return jr;
        }
    }
    if (ops.drain != nullptr) {
        Result<void> dr = ops.drain(ops.context);
        if (dr.IsErr()) {
            abortCandidate();
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
            recordReloadTelemetry(false);
#endif
            return dr;
        }
    }

    const uint64_t currentBaseline =
        (m_impl->activeWorldKey * UINT64_C(0x9E3779B97F4A7C15)) ^ (m_impl->meta.simTick << 16u) ^
        m_impl->worldDataVersion;
    if (currentBaseline != baseline) {
        abortCandidate();
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
        recordReloadTelemetry(false);
#endif
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::VersionMismatch, "world baseline changed before reload publish", 93u));
    }

    if (ops.validate != nullptr) {
        Result<void> vr = ops.validate(ops.context);
        if (vr.IsErr()) {
            abortCandidate();
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
            recordReloadTelemetry(false);
#endif
            return vr;
        }
    }

    Result<void> pub = ops.publish(ops.context, currentBaseline);
    if (pub.IsErr()) {
        abortCandidate();
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
        recordReloadTelemetry(false);
#endif
        return pub;
    }

    // Publishing installs a new program. Restoring the old fields cannot
    // undo it, and retired host resources must be cleaned exactly once.
    auto cleanupPublished = [&]() noexcept -> Result<void> {
        if (!ops.cleanup) return {};
        const auto result = ops.cleanup(ops.context);
        if (result.IsErr()) {
            m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Reload"),
                             StringView("rt.reload_cleanup_deferred"), result.GetError().message, result.Code());
        }
        return result;
    };
    if (ops.syncScriptFieldsAfterPublish && m_impl->scriptHost != nullptr &&
        (previousVersion != 0u || m_impl->scriptHost->CurrentVersion() != 0u)) {
        const uint32_t nextVersion = m_impl->scriptHost->CurrentVersion();
        ScriptFieldKV nextFields[kMaxScriptFields]{};
        uint32_t nextCount = 0u;
        auto sync = ExportCheckedScriptFields(*m_impl->scriptHost, nextFields, nextCount);
        if (sync.IsOk() && (!nextVersion || nextVersion != m_impl->scriptHost->CurrentVersion())) {
            sync = MakeRuntimeError(ErrorCode::VersionMismatch, "script version changed during export", 94u);
        }
        if (sync.IsErr()) {
            m_impl->EnterWorldQuarantine(sync.GetError(), sync.GetError());
            (void)cleanupPublished();
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
            recordReloadTelemetry(false);
#endif
            return sync;
        }
        m_impl->meta.scriptVersion = nextVersion;
        m_impl->meta.scriptFieldCount = nextCount;
        for (uint32_t i = 0u; i < nextCount; ++i) {
            m_impl->meta.scriptFields[i] = nextFields[i];
        }
    }
    (void)m_impl->RecomputeCanonicalHash();
    const Result<void> cleanRes = cleanupPublished();
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    recordReloadTelemetry(true);
#endif
    return cleanRes;
}

// ============================================================================
// Inspection, Snapshot Export, Memory & Queries
// ============================================================================

FixedStepFrameReport Runtime2DApp::LastFrameReport() const noexcept {
    return m_impl != nullptr ? m_impl->lastFrameReport : FixedStepFrameReport{};
}
bool Runtime2DApp::IsWorldQuarantined() const noexcept { return m_impl != nullptr && m_impl->worldQuarantined; }
Error Runtime2DApp::LastRecoveryError() const noexcept { return m_impl != nullptr ? m_impl->recoveryError : Error{}; }
uint64_t Runtime2DApp::CommittedStepCount() const noexcept { return m_impl != nullptr ? m_impl->committedStepCount : 0u; }
uint64_t Runtime2DApp::RolledBackStepCount() const noexcept { return m_impl != nullptr ? m_impl->rolledBackStepCount : 0u; }

bool Runtime2DApp::CopyMemorySnapshot(TrackedMemorySnapshot& out) const noexcept {
    if (m_impl == nullptr) {
        return false;
    }
    m_impl->memSession.CopySnapshot(out);
    return true;
}

bool Runtime2DApp::DrainRetainedMemory() noexcept {
    if (m_impl != nullptr) {
        const bool drained = m_impl->memSession.DrainRetained(m_impl->SampleMonotonicNs());
        if (drained && m_impl->subsystemsShutDown) {
            Shutdown();
            return m_impl == nullptr && m_retainedImplStorage == nullptr;
        }
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
        if (IsInitialized()) {
            MemoryTrimResult trimSnap{};
            bool hasTrim = false;
            ObserveRuntimeTrimStats(*this, m_impl, true, trimSnap, hasTrim);
            if (m_telemetryCollector != nullptr) {
                PublishSubsystemTelemetry();
            }
        }
#endif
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
    return m_impl != nullptr ? m_impl->simulationMode : SimulationMode::Unspecified;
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
    return Span<const ActorVisibilityResult>(m_impl->actorVisibility.Data(), m_impl->actorVisibilityCount);
}

Span<const ActorVisibilityResult> Runtime2DApp::LastVisualActorVisibility() const noexcept {
    if (m_impl == nullptr || m_impl->visualVisibilityCount == 0u) {
        return Span<const ActorVisibilityResult>{};
    }
    return Span<const ActorVisibilityResult>(m_impl->visualVisibility.Data(), m_impl->visualVisibilityCount);
}

Result<void> Runtime2DApp::ReconfigureWorkerThreads(int32_t policy) noexcept {
    WorkerThreadConfig cfg{};
    cfg.policy = policy;
    cfg.visibilityChunkSize = VisibilityJobGrain() > 0u ? VisibilityJobGrain() : 64u;
    cfg.transformChunkSize = TransformJobGrain() > 0u ? TransformJobGrain() : 64u;
    return ReconfigureWorkerThreads(cfg);
}

Result<void> Runtime2DApp::ReconfigureWorkerThreads(const WorkerThreadConfig& workerConfig) noexcept {
    if (!IsInitialized() || !m_impl->kernel) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "stage=jobs_reconfigure: Runtime2DApp not initialized", 16u));
    }
    if (!jobs::JobSystem::CanWait()) {
        return Result<void>::Failure(MakeRuntimeError(
            ErrorCode::InvalidState,
            "stage=jobs_reconfigure: cannot reconfigure worker threads inside job callback or NoWaitScope", 16u));
    }
    if (m_impl->stepActive || m_impl->mountingPackage || m_impl->kernel->Jobs().Busy()) {
        return Result<void>::Failure(MakeRuntimeError(
            ErrorCode::InvalidState, "stage=jobs_reconfigure: cannot reconfigure while step or job batch is active",
            16u));
    }
    Result<ResolvedWorkerThreadConfig> resolved = ResolveWorkerThreadPolicy(workerConfig.policy);
    if (resolved.IsErr()) {
        return resolved.GetError();
    }
    if (workerConfig.visibilityChunkSize == 0u || workerConfig.transformChunkSize == 0u) {
        return Result<void>::Failure(MakeRuntimeError(
            ErrorCode::InvalidArgument,
            "stage=jobs_reconfigure: visibilityChunkSize and transformChunkSize must be > 0", 16u));
    }
    Result<void> reconf = m_impl->kernel->Jobs().Reconfigure(m_impl->jobsAllocator, workerConfig.policy);
    if (reconf.IsErr()) {
        return reconf;
    }
    m_impl->visibilityJobGrain = workerConfig.visibilityChunkSize;
    UpdateRuntimeJobPipelineConfig(*m_impl, workerConfig.policy, workerConfig.visibilityChunkSize,
                                   workerConfig.transformChunkSize);
    m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Jobs"), StringView("rt.jobs_reconfigure"),
                     StringView("JobSystem worker pool reconfigured"));
    return Result<void>::Success();
}

RuntimeJobDiagnostics Runtime2DApp::QueryJobDiagnostics() const noexcept {
    if (m_impl == nullptr) {
        RuntimeJobDiagnostics out{};
        out.hardwareConcurrency = jobs::HardwareConcurrency();
        return out;
    }
    return BuildRuntimeJobDiagnostics(*m_impl);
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
StringView Runtime2DApp::LastError() const noexcept {
    if (m_impl == nullptr || m_impl->lastFatalError[0] == '\0') {
        return StringView();
    }
    return StringView(m_impl->lastFatalError);
}
void Runtime2DApp::ClearLastError() noexcept {
    if (m_impl != nullptr) {
        m_impl->ClearTransientError();
    }
}

WorldSnapshotData Runtime2DApp::ExportWorldSnapshot() const noexcept {
    WorldSnapshotData snap{};
    if (m_impl == nullptr || m_impl->worldQuarantined) {
        return snap;
    }
    const SceneWorld* sw = m_impl->ActiveSceneWorld();
    if (sw != nullptr) {
        (void)m_impl->ExportSceneWorldToSnapshot(*sw, m_impl->meta, snap, false);
    }
    if (m_impl->scriptHost != nullptr && m_impl->scriptHost->CurrentVersion() > 0u) {
        // Legacy callers have no error channel. Preserve the last complete
        // snapshot on a rejected or partially written host export.
        ScriptFieldKV fields[kMaxScriptFields]{};
        uint32_t sfCount = 0u;
        if (ExportCheckedScriptFields(*m_impl->scriptHost, fields, sfCount).IsOk()) {
            for (uint32_t i = 0u; i < sfCount; ++i) snap.scriptFields[i] = fields[i];
            snap.scriptFieldCount = sfCount;
            snap.scriptVersion = m_impl->scriptHost->CurrentVersion();
        }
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
    const SceneWorld* sw = m_impl->ActiveSceneWorld();
    if (sw == nullptr) {
        return Result<WorldSnapshotData>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "active SceneWorld unavailable", 38u));
    }
    Unique<WorldSnapshotData> heapSnap = MakeUnique<WorldSnapshotData>(m_impl->allocator);
    if (!heapSnap) {
        return Result<WorldSnapshotData>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "snapshot export OOM", 38u));
    }
    Result<void> ex = m_impl->ExportSceneWorldToSnapshot(*sw, m_impl->meta, *heapSnap, true);
    if (ex.IsErr()) {
        return ex.GetError();
    }
    if (m_impl->scriptHost != nullptr && m_impl->scriptHost->CurrentVersion() > 0u) {
        uint32_t sfCount = 0u;
        Result<void> exp =
            ExportCheckedScriptFields(*m_impl->scriptHost, heapSnap->scriptFields, sfCount);
        if (exp.IsErr()) {
            return exp.GetError();
        }
        heapSnap->scriptFieldCount = sfCount;
        heapSnap->scriptVersion = m_impl->scriptHost->CurrentVersion();
    }
    return Result<WorldSnapshotData>::Success(*heapSnap);
}

RuntimeSnapshot Runtime2DApp::Snapshot() const noexcept {
    RuntimeSnapshot s{};
    if (m_impl == nullptr) {
        return s;
    }
    s.simTick = m_impl->meta.simTick;
    s.kernelTick = m_impl->kernel ? m_impl->kernel->CurrentTick() : 0u;
    s.droppedBacklogSeconds = m_impl->kernel ? m_impl->kernel->DroppedBacklogSeconds() : 0.0;
    s.paused = IsPaused();
    s.focused = IsFocused();

    CopyUtf8(s.gameId, sizeof(s.gameId), StringView(m_impl->meta.gameId));
    s.levelId = m_impl->meta.levelId;
    CopyUtf8(s.sceneName, sizeof(s.sceneName), StringView(m_impl->meta.sceneName));
    CopyUtf8(s.activeLocale, sizeof(s.activeLocale), StringView(m_impl->meta.activeLocale));

    s.score = m_impl->meta.score;
    s.levelProgress = m_impl->meta.levelProgress;

    if (const SceneWorld* sw = m_impl->ActiveSceneWorld()) {
        const auto& pool = sw->Entities();
        const uint32_t cap = pool.Capacity();
        bool foundPrimary = false;
        for (uint32_t slot = 0u; slot < cap; ++slot) {
            const EntityHandle h = pool.At(slot);
            if (!h.IsValid() || !pool.IsAlive(h)) {
                continue;
            }
            const MetaComponent* mc = sw->GetMeta(h);
            if (mc != nullptr && !mc->active) {
                continue;
            }
            ++s.activeActorCount;
            if (!foundPrimary) {
                if (const auto* node = sw->Tree().Get(h)) {
                    s.primaryActorX = node->local.m02;
                    s.primaryActorY = node->local.m12;
                    foundPrimary = true;
                }
            }
        }
    }
    s.cameraX = m_impl->meta.cameraX;
    s.cameraY = m_impl->meta.cameraY;
    s.cameraZoom = m_impl->meta.cameraZoom;

    if (m_impl->vfxHandle.IsValid()) {
        const uint32_t count = m_impl->hasLoadedVfxEffect
            ? static_cast<uint32_t>(m_impl->loadedVfxEffect.Compiled().Emitters().Size()) : 1u;
        for (uint32_t i = 0u; i < count; ++i) {
            if (const auto* particles = m_impl->vfxSystem.TryGetParticleBuffer(m_impl->vfxHandle, i)) {
                s.vfxAliveParticles += particles->aliveCount;
            }
            if (const auto* trail = m_impl->vfxSystem.TryGetRibbonTrail(m_impl->vfxHandle, i)) {
                s.vfxTrailPoints += static_cast<uint32_t>(trail->points.Size());
            }
        }
    }
    s.vfxStepCount = m_impl->meta.vfxStepCount;

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiEnabled && m_impl->uiSystem.IsInitialized()) {
        if (const ui::DynamicGlyphAtlas* atlas = m_impl->uiSystem.GetAtlas()) {
            s.uiGlyphsRasterized = atlas->Stats().glyphsRasterized;
        }
        if (m_impl->activeRasterizer != nullptr) {
            s.uiRasterizerBackend = static_cast<uint32_t>(m_impl->activeRasterizer->BackendKind());
        }
        // Count only draws added by the UI pass. World meshes include Spine and VFX.
        if (LastSubmissionToken().IsValid()) {
            s.uiDrawCommands = m_impl->lastExtractedSnapshot.extractedUiDrawCount;
        }
    }
#endif

    s.scriptVersion = m_impl->meta.scriptVersion;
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
        m_impl->memSession.CopySnapshot(m_impl->memSnapScratch);
        const TrackedMemorySnapshot& ms = m_impl->memSnapScratch;
        const MemoryGlobalStats& gmem = ms.ReportGlobal();
        s.memory.globalTrusted = ms.trust.GlobalTrusted();
        s.memory.invalidDomains = ms.trust.invalidDomains;
        const MemoryDomainStats& rtStats = ms.ReportDomain(m_impl->domRuntime);
        const MemoryDomainStats& renStats = ms.ReportDomain(m_impl->domRender);
        const MemoryDomainStats& uiStats = ms.ReportDomain(m_impl->domUi);
        const MemoryDomainStats& jobStats = ms.ReportDomain(m_impl->domJobs);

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
    if (m_impl != nullptr && m_impl->uiEnabled && m_impl->uiWindowStack.IsInitialized() &&
        m_impl->uiWindowStack.HasHudWindow()) {
        const StringView hudId = m_impl->uiWindowStack.GetHudWindowId();
        auto copyBox = [&](const char* elId, HudBox& out) {
            Result<ui::UiRectI> r = m_impl->uiWindowStack.GetWindowElementRect(hudId, StringView(elId));
            if (r.IsOk()) {
                out = HudBox{r.Value().x, r.Value().y, r.Value().width, r.Value().height};
            }
        };
        copyBox("hud_bar", info.bar);
        copyBox("hud_title", info.title);
        copyBox("hud_level", info.level);
        copyBox("hud_score", info.score);
        copyBox("hud_status", info.status);
        copyBox("action_btn", info.actionBtn);
        copyBox("locale_btn", info.localeBtn);
        copyBox("restart_btn", info.restartBtn);

        ui::UiDomSnapshot dom{};
        if (m_impl->uiWindowStack.CaptureWindowDomSnapshot(hudId, m_impl->uiAllocator, dom).IsOk()) {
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
const Renderer2D* Runtime2DApp::Renderer() const noexcept { return m_impl != nullptr ? &m_impl->renderer : nullptr; }
const InputSystem2D* Runtime2DApp::Input() const noexcept { return m_impl != nullptr ? &m_impl->input : nullptr; }
StringView Runtime2DApp::ActiveBuildId() const noexcept {
    return m_impl != nullptr ? StringView(m_impl->buildIdStorage) : StringView();
}
uint64_t Runtime2DApp::ActiveSessionId() const noexcept { return m_impl != nullptr ? m_impl->runtimeSessionId : 0u; }
uint64_t Runtime2DApp::PresentFrameId() const noexcept { return m_impl != nullptr ? m_impl->presentFrameId : 0u; }
uint64_t Runtime2DApp::ModalBarrierChangeCount() const noexcept {
    return m_impl != nullptr ? m_impl->modalBarrierChangeCount : 0u;
}
UiRenderCostStats Runtime2DApp::LastUiRenderCostStats() const noexcept {
    return m_impl != nullptr ? m_impl->lastUiRenderCostStats : UiRenderCostStats{};
}
bool Runtime2DApp::QueryUiGlyphStats(UiGlyphStats& out) const noexcept {
    out = {};
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (IsInitialized() && m_impl->uiEnabled && m_impl->uiSystem.IsInitialized()) {
        const ui::UiRenderStats stats = m_impl->uiSystem.GetRenderStats();
        out = {stats.glyphPageFullRebuilds, stats.regularWaitIdleCount, stats.glyphPageDirtyUploads};
        return true;
    }
#endif
    return false;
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
    const auto& pool = sw->Entities();
    const uint32_t cap = pool.Capacity();
    uint32_t written = 0u;
    for (uint32_t slot = 0u; slot < cap && written < outEntities.Size(); ++slot) {
        const EntityHandle h = pool.At(slot);
        if (!h.IsValid() || !pool.IsAlive(h)) {
            continue;
        }
        const EntityUUID eu = sw->Id(h);
        ActiveSceneEntityInfo info{};
        info.uuidHigh = eu.high;
        info.uuidLow = eu.low;
        info.rawHandle = h.raw;
        info.alive = true;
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

// ============================================================================
// Formal AsyncVFS Producer Entry (RFC-0012 WP-11 / @g15-web-host Contract)
// ============================================================================

ScriptLevelReadStatus Runtime2DApp::ScriptLevelRead() const noexcept {
    return IsInitialized() && m_impl->scriptLevels ? m_impl->scriptLevels->status : ScriptLevelReadStatus{};
}

void Runtime2DApp::SetAsyncReadProducerHooks(RuntimeAsyncReadProducerHooks hooks) noexcept {
    if (m_impl != nullptr && m_impl->hostServices) {
        if (m_impl->scriptLevels) {
            auto& state = *m_impl->scriptLevels;
            const auto old = m_impl->hostServices->producerHooks;
            if (state.dispatching) return;
            if (old.context != hooks.context || old.onSubmit != hooks.onSubmit || old.onCancel != hooks.onCancel) {
                state.dispatching = true;
                if (state.status.phase == ScriptLevelReadPhase::Reading) state.Invalidate();
                ReleaseScriptRead(*m_impl, state);
                state.dispatching = false;
            }
        }
        m_impl->hostServices->producerHooks = hooks;
    }
}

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
    const RuntimeAsyncReadTicket rt{t.session, t.world, t.request, t.version};
    // A producer may complete and pump synchronously inside onSubmit.
    if (callbackFn == ReceiveScriptLevel && m_impl->scriptLevels && callbackCtx == m_impl->scriptLevels.Get()) {
        auto& state = *m_impl->scriptLevels;
        state.status.ticket = rt;
        state.status.phase = ScriptLevelReadPhase::Reading;
    }
    if (m_impl->hostServices->producerHooks.onSubmit != nullptr) {
        Result<void> submitRes = m_impl->hostServices->producerHooks.onSubmit(
            m_impl->hostServices->producerHooks.context, rt, path, declaredBytes);
        if (submitRes.IsErr()) {
            // Dispatch failed. No producer will return this reservation. Also handles
            // a synchronous completion already queued or delivered from onSubmit.
            auto& queue = m_impl->hostServices->asyncQueue;
            if (!queue.CancelRequest(t, true)) {
                // Reentrant cancellation may already have retired this exact ticket.
                (void)queue.ReleaseRetiredProducer(t);
            }
            return submitRes.GetError();
        }
    }
    return Result<RuntimeAsyncReadTicket>::Success(rt);
}

bool Runtime2DApp::CompleteAsyncRead(RuntimeAsyncReadTicket ticket, ErrorCode err,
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
        if (payload.Data() == nullptr || !copy.Reserve(payload.Size())) {
            return m_impl->hostServices->asyncQueue.CompleteFromProducer(
                pt, Result<Array<uint8_t>>::Failure(MakeRuntimeError(
                        payload.Data() == nullptr ? ErrorCode::InvalidArgument : ErrorCode::OutOfMemory,
                        "async read payload copy failed", 105u)));
        }
        for (size_t i = 0u; i < payload.Size(); ++i) {
            if (!copy.TryPushBack(payload[i])) {
                return m_impl->hostServices->asyncQueue.CompleteFromProducer(
                    pt, Result<Array<uint8_t>>::Failure(MakeRuntimeError(
                            ErrorCode::OutOfMemory, "async read payload copy failed", 105u)));
            }
        }
    }
    return m_impl->hostServices->asyncQueue.CompleteFromProducer(pt, Result<Array<uint8_t>>::Success(std::move(copy)));
}

bool Runtime2DApp::CompleteAsyncReadHiLo(uint32_t sessionHi, uint32_t sessionLo, uint32_t worldHi, uint32_t worldLo,
                                         uint32_t requestHi, uint32_t requestLo, uint32_t versionHi, uint32_t versionLo,
                                         ErrorCode err, Span<const uint8_t> payload) noexcept {
    RuntimeAsyncReadTicket t{};
    t.session = CombineHostUsHiLo(sessionHi, sessionLo);
    t.world = CombineHostUsHiLo(worldHi, worldLo);
    t.request = CombineHostUsHiLo(requestHi, requestLo);
    t.version = CombineHostUsHiLo(versionHi, versionLo);
    return CompleteAsyncRead(t, err, payload);
}

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
bool Runtime2DApp::CompleteAsyncReadProducerForTest(RuntimeAsyncReadTicket ticket, ErrorCode err,
                                                    Span<const uint8_t> payload) noexcept {
    return CompleteAsyncRead(ticket, err, payload);
}
#endif

bool Runtime2DApp::CancelAsyncRead(RuntimeAsyncReadTicket ticket) noexcept {
    if (!IsInitialized() || !m_impl->hostServices) {
        return false;
    }
    const bool canceled = m_impl->hostServices->asyncQueue.Cancel(
        pal::Ticket{ticket.session, ticket.world, ticket.request, ticket.version});
    if (canceled && m_impl->scriptLevels && m_impl->scriptLevels->Current(ticket)) {
        m_impl->scriptLevels->Finish(ErrorCode::Canceled);
    }
    if (canceled && m_impl->hostServices->producerHooks.onCancel != nullptr) {
        m_impl->hostServices->producerHooks.onCancel(m_impl->hostServices->producerHooks.context, ticket);
    }
    return canceled;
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

// ============================================================================
// Dev Observation (AI Probe — strictly compiled out when NOVA_SHIPPING=1)
// ============================================================================

#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && NOVA_RUNTIME2D_HAS_AI_PROBE && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
static uint64_t ObservationPresentation(Runtime2DAppImpl* app, bool hasCurrentSubmission) noexcept {
    const auto& extract = app->lastExtractedSnapshot;
    if (!hasCurrentSubmission || !extract.valid || extract.extractSeq != app->devPresentedExtract ||
        extract.worldKey != app->activeWorldKey || extract.simTick != app->meta.simTick ||
        app->devExtractedHash != app->worldStateHash || app->devExtractedRaw != app->devCommittedRaw) {
        return 0u;
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
    // A paused world can replace its top document without changing the simulation.
    if (app->uiEnabled && app->uiWindowStack.IsInitialized()) {
        const auto& stack = app->uiWindowStack;
        const auto top = stack.GetTopWindowId();
        const auto submitted = app->submittedUiLayout;
        ui::UiWindowInfo current{};
        if ((top.IsEmpty() && submitted.documentVersion != 0u) ||
            (!top.IsEmpty() &&
             (!stack.GetWindowInfo(top, current) || !current.visible ||
              current.documentVersion != submitted.documentVersion ||
              app->uiSystem.GetContextStats(stack.GetContext()).layoutVersion != submitted.layoutRevision))) {
            return 0u;
        }
    }
#endif
    return app->presentFrameId;
}
#endif

#if NOVA_DIAG_ENABLE_HEAVY_TRACE
diag::FrameProfiler* Runtime2DApp::DevFrameProfiler() noexcept {
    return IsInitialized() ? &m_impl->frameProfiler : nullptr;
}

void Runtime2DApp::AttachTelemetryCollector(diag::TelemetryCollector* collector) noexcept {
    m_telemetryCollector = collector;
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
    if (m_impl != nullptr && m_impl->devProbeActive && m_impl->devProbe) {
        m_impl->devProbe->SetTelemetryCollector(collector);
    }
#endif
}

diag::TelemetryCollector* Runtime2DApp::QueryTelemetryCollector() const noexcept {
    return m_telemetryCollector;
}

void Runtime2DApp::PublishSubsystemTelemetry() noexcept {
    if (m_telemetryCollector == nullptr || !IsInitialized()) {
        return;
    }

    // 1. JobPoolTelemetry (from live JobSystem / RuntimeJobDiagnostics).
    const RuntimeJobDiagnostics jobDiag = QueryJobDiagnostics();
    diag::JobPoolTelemetry jobSnap{};
    jobSnap.requestedPolicy = jobDiag.configuredPolicy;
    jobSnap.activeWorkers = jobDiag.activeWorkerCount;
    jobSnap.waves = jobDiag.waves;
    jobSnap.claimed = jobDiag.claimed;
    jobSnap.returned = jobDiag.returned;
    jobSnap.stolen = jobDiag.stolen;
    jobSnap.queuePeak = jobDiag.queuePeak;
    NOVA_TELEMETRY_UPDATE_JOBS(*m_telemetryCollector, jobSnap);

    // 2. UiSubsystemTelemetry (theme ID, text layout epoch, color emoji glyphs, virtual lists, toasts).
    diag::UiSubsystemTelemetry uiSnap{};
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->uiEnabled) {
        if (m_impl->uiSystem.IsInitialized()) {
            uiSnap.textLayoutEpoch = m_impl->uiSystem.GetTextLayoutEpoch();
            if (const ui::DynamicGlyphAtlas* atlas = m_impl->uiSystem.GetAtlas(); atlas != nullptr) {
                uiSnap.colorEmojiGlyphCount = atlas->Stats().liveColorGlyphCount;
            }
        }
        if (m_impl->uiWindowStack.IsInitialized()) {
            const ui::UiThemeState themeSt = m_impl->uiWindowStack.GetThemeState();
            CopyUtf8(uiSnap.activeThemeId, sizeof(uiSnap.activeThemeId), themeSt.activeThemeId.View());
            const ui::UiToastStats toastSt = m_impl->uiWindowStack.GetToastStats();
            uiSnap.activeToastCount = toastSt.activeVisibleCount;
        }
        const ScriptUiStateFeedback uiFb = QueryScriptUiStateFeedback(*this);
        if (uiSnap.activeThemeId[0] == '\0' && !uiFb.ActiveThemeId().IsEmpty()) {
            CopyUtf8(uiSnap.activeThemeId, sizeof(uiSnap.activeThemeId), uiFb.ActiveThemeId());
        }
        uiSnap.virtualListActiveCount = uiFb.activeVirtualListCount;
        if (uiSnap.activeToastCount == 0u) {
            uiSnap.activeToastCount = uiFb.activeToastCount;
        }
    }
#endif
    NOVA_TELEMETRY_UPDATE_UI(*m_telemetryCollector, uiSnap);

    // 3. VfxSubsystemTelemetry (active VFX instances, GPU/CPU groups, dropped spawns, fallbacks).
    diag::VfxSubsystemTelemetry vfxSnap{};
    if (m_impl->vfxSystem.IsInitialized()) {
        vfxSnap.activeInstances = m_impl->vfxSystem.ActiveInstanceCount();
        const vfx::VfxStepCostStats& cost = m_impl->vfxSystem.LastStepCost();
        const vfx::CascadeCounters& cascade = m_impl->vfxSystem.GetCascadeCounters();
        uint64_t dropped = cost.spawnDropped + cascade.droppedDepthCap + cascade.droppedQueueCap +
                           cascade.droppedStepQuota + cascade.droppedInstancePoolCap +
                           cascade.droppedStaleOrWorldSwitch + cascade.droppedMissingTemplate;
        if (m_impl->vfxHandle.IsValid() && m_impl->vfxSystem.IsAlive(m_impl->vfxHandle)) {
            const Result<vfx::VfxInstanceTelemetry> instTel =
                m_impl->vfxSystem.QueryInstanceTelemetry(m_impl->vfxHandle);
            if (instTel.IsOk()) {
                vfxSnap.activeGpuGroups += instTel.Value().gpuEmitterCount;
                vfxSnap.activeCpuGroups += instTel.Value().cpuEmitterCount;
                if (instTel.Value().droppedSpawns > cost.spawnDropped) {
                    dropped += (instTel.Value().droppedSpawns - cost.spawnDropped);
                }
            }
        }
        vfxSnap.droppedSpawns += dropped;
        const vfx::SimCapabilityReport& capRep = m_impl->vfxSystem.LastCapabilityReport();
        if (capRep.diagnostic == vfx::CapabilityDiagnosticCode::FallbackToCpu) {
            vfxSnap.fallbackCount += 1u;
        }
    }
    if (m_impl->livePresentation.bundle) {
        const auto& b = *m_impl->livePresentation.bundle;
        for (size_t i = 0u; i < b.liveVfxSlots.Size(); ++i) {
            const auto& slot = b.liveVfxSlots.Data()[i];
            if (!slot.active) {
                continue;
            }
            ++vfxSnap.activeInstances;
            if (slot.gpu.Active()) {
                ++vfxSnap.activeGpuGroups;
            } else {
                ++vfxSnap.activeCpuGroups;
            }
        }
        vfxSnap.droppedSpawns += b.rejectedVfxAdvances;
        vfxSnap.fallbackCount += static_cast<uint64_t>(b.forceGpuRejected);
    }
    NOVA_TELEMETRY_UPDATE_VFX(*m_telemetryCollector, vfxSnap);

    // 4. ScriptHotReloadTelemetry (reload generation, last reload duration, structured errors, active aliases).
    diag::ScriptHotReloadTelemetry scriptSnap{};
    uint64_t hostReloadGen = 0u;
    uint32_t bindingErrors = 0u;
    if (m_impl->scriptHost != nullptr) {
        const uint32_t ver = m_impl->scriptHost->CurrentVersion();
        if (ver > 1u) {
            hostReloadGen = static_cast<uint64_t>(ver - 1u);
        }
        bindingErrors = m_impl->scriptHost->BindingFailureCount();
    } else if (m_impl->meta.scriptVersion > 1u) {
        hostReloadGen = static_cast<uint64_t>(m_impl->meta.scriptVersion - 1u);
    }
    scriptSnap.reloadGeneration =
        (m_scriptReloadGeneration >= hostReloadGen) ? m_scriptReloadGeneration : hostReloadGen;
    scriptSnap.lastReloadDurationUs = m_lastScriptReloadDurationUs;
    scriptSnap.structuredErrorCount = m_scriptStructuredErrorCount + bindingErrors;
    scriptSnap.activeAliasCount = m_impl->meta.scriptFieldCount;
    NOVA_TELEMETRY_UPDATE_SCRIPTING(*m_telemetryCollector, scriptSnap);

    // 5. MemoryResidencyTelemetry (live 8-bucket allocation size histogram + host trim stats).
    MemoryTrimResult lastTrim{};
    bool hasTrim = false;
    ObserveRuntimeTrimStats(*this, m_impl, false, lastTrim, hasTrim);
    diag::MemoryResidencyTelemetry memSnap{};
    bool hasResidency = false;
    {
        TelemetrySpinGuard guard(gTelemetryResidencyLock);
        if (QueryRuntime2DMemoryResidencyReport(*this, gTelemetryResidencyScratch)) {
            lastTrim.refusedHostReturnRetries = gTelemetryResidencyScratch.GlobalRefusedFreeRetryCount();
            memSnap = diag::BuildMemoryResidencyTelemetry(&gTelemetryResidencyScratch, hasTrim ? &lastTrim : nullptr);
            hasResidency = true;
        }
    }
    if (hasResidency) {
        NOVA_TELEMETRY_UPDATE_MEMORY_RESIDENCY(*m_telemetryCollector, memSnap);
    }

    // 6. FrameTimingTelemetry (live 120-frame timing ring percentiles, hitstop, and time scale).
    const RuntimeFrameTimingSummary totalTiming = QueryFrameTimingSummary(RuntimeFrameTimingMetric::Total);
    diag::FrameTimingTelemetry timingSnap{};
    timingSnap.p50Us = totalTiming.p50Us;
    timingSnap.p95Us = totalTiming.p95Us;
    timingSnap.p99Us = totalTiming.p99Us;
    timingSnap.maxUs = totalTiming.maxUs;
    if (isfinite(totalTiming.meanUs) && totalTiming.meanUs > 0.0) {
        timingSnap.meanUs = static_cast<uint64_t>(totalTiming.meanUs + 0.5);
    }
    timingSnap.sampleCount = totalTiming.sampleCount;
    const double hitstopRemSec = GameplayHitstopRemainingSeconds();
    timingSnap.hitstopActive = IsGameplayHitstopActive() || (isfinite(hitstopRemSec) && hitstopRemSec > 0.0);
    const double scale = GameplayTimeScale();
    if (isfinite(scale) && scale >= 0.0) {
        const double scaledMilli = scale * 1000.0 + 0.5;
        timingSnap.timeScaleMilli =
            scaledMilli >= static_cast<double>(UINT32_MAX) ? UINT32_MAX : static_cast<uint32_t>(scaledMilli);
    } else {
        timingSnap.timeScaleMilli = 1000u;
    }
    NOVA_TELEMETRY_UPDATE_FRAME_TIMING(*m_telemetryCollector, timingSnap);

    // 7. RenderBatchShaderTelemetry (live BatchBreakStats + ShaderWarmup / PSO cache telemetry).
    const render::BatchBreakStats batchStats = m_impl->renderer.QueryLastBatchBreakStats();
    const ShaderWarmupStats warmup = m_impl->renderer.LastShaderWarmupStats();
    diag::RenderBatchShaderTelemetry rbsSnap{};
    rbsSnap.totalBatches = batchStats.totalBatches;
    rbsSnap.mergedDrawCalls = batchStats.mergedDrawCalls;
    rbsSnap.breaksByTexture = batchStats.breaksByTexture;
    rbsSnap.breaksByPipeline = batchStats.breaksByPipeline;
    rbsSnap.breaksByBlend = batchStats.breaksByBlend;
    rbsSnap.breaksByScissorClip = batchStats.breaksByScissorClip;
    uint64_t managedMaterials = 0u;
    if (m_impl->livePresentation.bundle) {
        managedMaterials = static_cast<uint64_t>(m_impl->livePresentation.bundle->autoManagedMaterialCount);
    }
    const uint64_t warmedEntries = static_cast<uint64_t>(warmup.builtinPipelinesCreated) +
                                   static_cast<uint64_t>(warmup.projectEntriesWarmed) + managedMaterials;
    rbsSnap.psoPrewarmHits = warmup.pipelineIndexHits;
    rbsSnap.psoCacheHits = warmup.pipelineIndexHits + warmedEntries;
    rbsSnap.psoColdCompiles = warmup.pipelineIndexMisses;
    rbsSnap.psoMaxColdCompileUs = 0u;
    NOVA_TELEMETRY_UPDATE_RENDER_BATCH_SHADER(*m_telemetryCollector, rbsSnap);
}

bool Runtime2DApp::QueryPresentedRawInputSequence(uint64_t& out) const noexcept {
    out = 0u;
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && NOVA_RUNTIME2D_HAS_AI_PROBE && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
    if (IsInitialized() && ObservationPresentation(m_impl, LastSubmissionToken().IsValid())) {
        out = m_impl->devExtractedRaw;
        return true;
    }
#endif
    return false;
}

Result<String> Runtime2DApp::InspectDevSceneJson() noexcept {
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && NOVA_RUNTIME2D_HAS_AI_PROBE
    if (!IsInitialized() || !m_impl->devProbeActive || !m_impl->devProbe) {
        return Result<String>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "dev observation not enabled", 113u));
    }
    const probe::Session info = m_impl->devProbe->Info();
    const uint64_t reqId = NextDevObservationId();
    if (!reqId) {
        return MakeRuntimeError(ErrorCode::Overflow, "observation request IDs exhausted", 113u);
    }
    const auto observed = m_impl->devProbe->InspectPresentedSceneJson(
        {info.sessionId, info.worldEpoch, reqId},
        ObservationPresentation(m_impl, LastSubmissionToken().IsValid()));
    if (observed.IsErr()) {
        return observed.GetError();
    }
    // The caller can keep the observation beyond Shutdown. The probe's tracked
    // allocator, like the rest of the runtime domains, dies with m_impl.
    String detached(m_allocator);
    if (!detached.TryAssign(observed.Value().View())) {
        return Result<String>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "dev snapshot copy", 113u));
    }
    return Result<String>::Success(std::move(detached));
#else
    return Result<String>::Failure(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "dev probe unavailable", 113u));
#endif
}
#endif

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
    pcfg.permissions = probe::Inspect | probe::Dom | probe::Capture | probe::Reset;
    pcfg.local = true;
    pcfg.dom = m_impl->devProbePresentation.Get();
    pcfg.worldSource = m_impl->devProbePresentation.Get();
    pcfg.gpuCapture = m_impl->devProbeGpuCapture.Get();
    pcfg.buildId = StringView(m_impl->buildIdStorage);
    pcfg.diagnostics =
        probe::DiagnosticsSources{&m_impl->logger, &m_impl->failureCapture, &m_impl->crashMarker, nullptr,
                                  &m_impl->frameProfiler.Metrics(), &m_impl->frameProfiler,
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
                                  m_telemetryCollector
#else
                                  nullptr
#endif
        };
    // The synthetic ordering clock used by logs is not a performance clock.
    pcfg.clockNs = m_impl->monotonicClockNs;
    pcfg.clockUser = m_impl->monotonicClockContext;

    const uint64_t seed = m_impl->meta.rngState != 0u ? m_impl->meta.rngState : UINT64_C(1);
    Result<probe::Session> openRes = m_impl->devProbe->Open(m_impl->allocator, pcfg, seed);
    if (openRes.IsErr()) {
        m_impl->DisableDevObservationImpl();
        return openRes.GetError();
    }
    m_impl->devProbeActive = true;
    m_impl->devProbeBundleDigest = bundleDigest;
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
    const bool gpu = m_impl->devProbeGpuCapture->Source() != probe::CaptureSource::SoftwareOffscreen;
    const uint64_t frameId = gpu ? ObservationPresentation(m_impl, LastSubmissionToken().IsValid()) : 0u;
    if (gpu && !IsDeviceLost() && !frameId) {
        return Result<DevObservationTicket>::Failure(
            MakeRuntimeError(ErrorCode::StaleLease, "no matching presented frame for observation", 109u));
    }
    const probe::Session info = m_impl->devProbe->Info();
    const uint64_t reqId = NextDevObservationId();
    if (!reqId) {
        return MakeRuntimeError(ErrorCode::Overflow, "observation request IDs exhausted", 109u);
    }
    const probe::Request req{info.sessionId, info.worldEpoch, reqId};
    Result<uint64_t> capRes = frameId ? m_impl->devProbe->CapturePresentedFrameGpu(req, maxWidth, frameId)
                                      : m_impl->devProbe->CaptureFrameGpu(req, maxWidth);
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
        ticket.worldKey != m_impl->activeWorldKey || !m_impl->devProbeGpuCapture ||
        ticket.requestId != m_impl->devProbeGpuCapture->activePendingTaskId ||
        ticket.worldEpoch != m_impl->devProbe->Info().worldEpoch ||
        ticket.submittedFrameId != m_impl->devProbeGpuCapture->LastSubmittedFrameId() ||
        ticket.deviceEpoch != m_impl->devProbeGpuCapture->activePendingDeviceEpoch) {
        ++m_impl->devProbeStaleRejected;
        return Result<DevObservationFrameSummary>::Failure(
            MakeRuntimeError(ErrorCode::StaleLease, "stale identity for dev observation ticket", 111u));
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
    out.simTick = f.tick;
    out.deviceEpoch = f.deviceEpoch;
    out.sessionId = f.sessionId;
    out.worldEpoch = f.worldEpoch;
    out.worldKey = f.worldKey;
    out.domVersion = f.domVersion;
    out.metricsRevision = f.metricsRevision;
    out.stateHash = f.stateHash;
    out.runtimeWorldStateHash = f.stateHash;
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
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "dev observation not enabled", 112u));
    }
    const probe::Session info = m_impl->devProbe->Info();
    const probe::Request req{info.sessionId, info.worldEpoch, NextDevObservationId()};
    if (!req.requestId) {
        return MakeRuntimeError(ErrorCode::Overflow, "observation request IDs exhausted", 112u);
    }
    auto result = m_impl->devProbe->ResetWithSeed(req, seed != 0u ? seed : UINT64_C(1));
    if (result.IsOk()) {
        m_impl->devProbeLastFrameId = 0u;
    }
    return result;
#else
    (void)seed;
    return Result<void>::Failure(
        MakeRuntimeError(ErrorCode::UnsupportedPlatform, "dev observation stripped in Shipping profile", 112u));
#endif
}

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
void Runtime2DApp::SetDevObservationFaultForTest(DevObservationFaultMode mode) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1)
    if (m_impl != nullptr && m_impl->devProbeGpuCapture) {
        m_impl->devProbeGpuCapture->faultMode = mode;
    }
#else
    (void)mode;
#endif
}
#endif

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

// ============================================================================
// Wave 12: Hitstop / Slow-Mo Time-Scale, 120-Frame Timing Ring, Gamepad Haptics
// & Transactional Display Metrics
// ============================================================================

namespace internal {

void CommitRuntimeWave12HapticsPulse(Runtime2DAppImpl& impl, uint32_t slotIndex, float lowFreqMotor,
                                     float highFreqMotor, uint32_t durationMs) noexcept {
    Wave12AuxState* aux = LookupWave12AuxState(&impl);
    if (aux == nullptr) {
        return;
    }
    pal::HapticsPulseRequest req{};
    req.slotIndex = slotIndex;
    req.lowFreqMotor = lowFreqMotor;
    req.highFreqMotor = highFreqMotor;
    req.durationMs = durationMs;
    req.expectedGeneration = 0u;
    (void)aux->haptics.RequestPulse(req);
}

void CancelRuntimeWave12AllHaptics(Runtime2DAppImpl& impl) noexcept {
    if (Wave12AuxState* aux = LookupWave12AuxState(&impl)) {
        aux->haptics.CancelAll();
    }
}

} // namespace internal

Result<void> Runtime2DApp::SetGameplayTimeScale(double scale) noexcept {
    if (!IsInitialized() || !m_impl->kernel) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized for SetGameplayTimeScale", 120u));
    }
    Result<void> r = m_impl->kernel->SetTimeScale(scale);
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    if (r.IsOk() && m_telemetryCollector != nullptr) {
        PublishSubsystemTelemetry();
    }
#endif
    return r;
}

Result<void> Runtime2DApp::TriggerGameplayHitstop(double unscaledDurationSec, RuntimeHitstopPolicy policy) noexcept {
    if (!IsInitialized() || !m_impl->kernel) {
        return Result<void>::Failure(MakeRuntimeError(
            ErrorCode::InvalidState, "Runtime2DApp not initialized for TriggerGameplayHitstop", 121u));
    }
    if (policy != RuntimeHitstopPolicy::ExtendMax && policy != RuntimeHitstopPolicy::AccumulateClamped &&
        policy != RuntimeHitstopPolicy::Replace) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid RuntimeHitstopPolicy", 121u));
    }
    Result<void> r =
        m_impl->kernel->TriggerHitstop(unscaledDurationSec, static_cast<HitstopPolicy>(static_cast<uint8_t>(policy)));
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    if (r.IsOk() && m_telemetryCollector != nullptr) {
        PublishSubsystemTelemetry();
    }
#endif
    return r;
}

void Runtime2DApp::ClearGameplayHitstop() noexcept {
    if (IsInitialized() && m_impl->kernel) {
        m_impl->kernel->ClearHitstop();
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
        if (m_telemetryCollector != nullptr) {
            PublishSubsystemTelemetry();
        }
#endif
    }
}

double Runtime2DApp::GameplayTimeScale() const noexcept {
    return (m_impl != nullptr && m_impl->kernel) ? m_impl->kernel->TimeScale() : 1.0;
}

bool Runtime2DApp::IsGameplayHitstopActive() const noexcept {
    return (m_impl != nullptr && m_impl->kernel) ? m_impl->kernel->IsHitstopActive() : false;
}

double Runtime2DApp::GameplayHitstopRemainingSeconds() const noexcept {
    return (m_impl != nullptr && m_impl->kernel) ? m_impl->kernel->HitstopRemainingSeconds() : 0.0;
}

RuntimeFrameTimingSummary Runtime2DApp::QueryFrameTimingSummary(RuntimeFrameTimingMetric metric) const noexcept {
    RuntimeFrameTimingSummary out{};
    out.capacity = static_cast<uint32_t>(FrameTimingRing::kCapacity);
    const Wave12AuxState* aux = LookupWave12AuxState(m_impl);
    if (aux == nullptr) {
        return out;
    }
    FrameTimingMetric kMetric = FrameTimingMetric::Total;
    if (metric == RuntimeFrameTimingMetric::Sim) {
        kMetric = FrameTimingMetric::Sim;
    } else if (metric == RuntimeFrameTimingMetric::Render) {
        kMetric = FrameTimingMetric::Render;
    }
    const FrameTimingSummary ks = aux->frameTimingRing.ComputeSummary(kMetric);
    out.p50Us = ks.p50Us;
    out.p95Us = ks.p95Us;
    out.p99Us = ks.p99Us;
    out.maxUs = ks.maxUs;
    out.meanUs = ks.meanUs;
    out.sampleCount = ks.sampleCount;
    out.capacity = aux->frameTimingRing.Capacity();
    out.totalRecorded = aux->frameTimingRing.TotalRecorded();
    out.hitstopFrameCount = aux->frameTimingRing.HitstopFrameCount();
    return out;
}

void Runtime2DApp::ResetFrameTiming() noexcept {
    if (Wave12AuxState* aux = LookupWave12AuxState(m_impl)) {
        aux->frameTimingRing.Reset();
    }
    if (m_impl != nullptr && m_impl->kernel) {
        m_impl->kernel->ResetFrameTiming();
    }
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    if (IsInitialized() && m_telemetryCollector != nullptr) {
        PublishSubsystemTelemetry();
    }
#endif
}

Result<uint64_t> Runtime2DApp::SyncGamepadConnection(uint32_t slotIndex, bool connected, uint64_t hostDeviceId,
                                                     bool hapticsSupported) noexcept {
    if (!IsInitialized()) {
        return Result<uint64_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized for SyncGamepadConnection", 122u));
    }
    Wave12AuxState* aux = LookupWave12AuxState(m_impl);
    if (aux == nullptr) {
        return Result<uint64_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "haptics controller uninitialized", 122u));
    }
    return connected ? aux->haptics.ConnectGamepad(slotIndex, hostDeviceId, hapticsSupported)
                     : aux->haptics.DisconnectGamepad(slotIndex);
}

Result<void> Runtime2DApp::TriggerGamepadHaptics(const RuntimeHapticsPulseRequest& request) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized for TriggerGamepadHaptics", 123u));
    }
    Wave12AuxState* aux = LookupWave12AuxState(m_impl);
    if (aux == nullptr) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "haptics controller uninitialized", 123u));
    }
    pal::HapticsPulseRequest palReq{};
    palReq.slotIndex = request.slotIndex;
    palReq.lowFreqMotor = request.lowFreqMotor;
    palReq.highFreqMotor = request.highFreqMotor;
    palReq.durationMs = request.durationMs;
    palReq.expectedGeneration = request.expectedGeneration;
    return aux->haptics.RequestPulse(palReq);
}

Result<void> Runtime2DApp::TriggerGamepadHaptics(uint32_t slotIndex, float lowFreqMotor, float highFreqMotor,
                                                 uint32_t durationMs, uint64_t expectedGeneration) noexcept {
    RuntimeHapticsPulseRequest req{};
    req.slotIndex = slotIndex;
    req.lowFreqMotor = lowFreqMotor;
    req.highFreqMotor = highFreqMotor;
    req.durationMs = durationMs;
    req.expectedGeneration = expectedGeneration;
    return TriggerGamepadHaptics(req);
}

Result<void> Runtime2DApp::CancelGamepadHaptics(uint32_t slotIndex) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized for CancelGamepadHaptics", 123u));
    }
    Wave12AuxState* aux = LookupWave12AuxState(m_impl);
    if (aux == nullptr) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "haptics controller uninitialized", 123u));
    }
    return aux->haptics.CancelSlot(slotIndex);
}

void Runtime2DApp::CancelAllGamepadHaptics() noexcept {
    if (Wave12AuxState* aux = LookupWave12AuxState(m_impl)) {
        aux->haptics.CancelAll();
    }
}

void Runtime2DApp::AttachHapticsSink(IRuntimeHapticsSink* sink) noexcept {
    if (Wave12AuxState* aux = LookupWave12AuxState(m_impl)) {
        if (aux->hapticsBridge.userSink != nullptr && aux->hapticsBridge.userSink != sink) {
            aux->haptics.CancelAll();
        }
        aux->hapticsBridge.userSink = sink;
        aux->haptics.SetSink(sink != nullptr ? &aux->hapticsBridge : nullptr);
    }
}

bool Runtime2DApp::IsGamepadHapticsMuted() const noexcept {
    const Wave12AuxState* aux = LookupWave12AuxState(m_impl);
    return aux != nullptr && aux->haptics.IsMuted();
}

uint32_t Runtime2DApp::ActiveGamepadRumbleCount() const noexcept {
    const Wave12AuxState* aux = LookupWave12AuxState(m_impl);
    return aux != nullptr ? aux->haptics.ActiveRumbleCount() : 0u;
}

RuntimeHapticsMotorState Runtime2DApp::QueryGamepadHapticsMotors(uint32_t slotIndex) const noexcept {
    const Wave12AuxState* aux = LookupWave12AuxState(m_impl);
    if (aux == nullptr) {
        return RuntimeHapticsMotorState{};
    }
    const pal::HapticsMotorState m = aux->haptics.CurrentMotors(slotIndex);
    return RuntimeHapticsMotorState{m.lowFreqMotor, m.highFreqMotor};
}

RuntimeDisplayMetricsSnapshot Runtime2DApp::QueryDisplayMetrics() const noexcept {
    Wave12AuxState* aux = LookupWave12AuxState(m_impl);
    if (aux == nullptr) {
        return RuntimeDisplayMetricsSnapshot{};
    }
    SyncWave12DisplayMetricsFromSurface(*m_impl, *aux);
    if (!aux->displayMetrics.HasCommittedDisplayMetrics()) {
        return RuntimeDisplayMetricsSnapshot{};
    }
    return FromPalDisplayMetrics(aux->displayMetrics.CommittedDisplayMetrics());
}

Result<uint64_t> Runtime2DApp::StageDisplayMetrics(const RuntimeDisplayMetricsSnapshot& candidate) noexcept {
    if (!IsInitialized()) {
        return Result<uint64_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized for StageDisplayMetrics", 124u));
    }
    if (!IsValidRuntimeDisplayOrientation(candidate.orientation)) {
        return Result<uint64_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid RuntimeDisplayOrientation", 124u));
    }
    Wave12AuxState* aux = LookupWave12AuxState(m_impl);
    if (aux == nullptr) {
        return Result<uint64_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "display metrics transaction uninitialized", 124u));
    }
    SyncWave12DisplayMetricsFromSurface(*m_impl, *aux);
    return aux->displayMetrics.StageDisplayMetrics(ToPalDisplayMetrics(candidate));
}

Result<RuntimeDisplayMetricsSnapshot> Runtime2DApp::CommitDisplayMetrics(bool applyToSurface) noexcept {
    if (!IsInitialized()) {
        return Result<RuntimeDisplayMetricsSnapshot>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized for CommitDisplayMetrics", 125u));
    }
    Wave12AuxState* aux = LookupWave12AuxState(m_impl);
    if (aux == nullptr) {
        return Result<RuntimeDisplayMetricsSnapshot>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "display metrics transaction uninitialized", 125u));
    }
    const pal::DisplayMetricsSnapshot* pending = aux->displayMetrics.PendingDisplayMetrics();
    if (pending == nullptr) {
        return Result<RuntimeDisplayMetricsSnapshot>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "no staged display metrics to commit", 125u));
    }
    if (applyToSurface) {
        if (IsDeviceLost()) {
            (void)aux->displayMetrics.RollbackDisplayMetrics();
            return Result<RuntimeDisplayMetricsSnapshot>::Failure(MakeRuntimeError(
                ErrorCode::DeviceLost, "device lost during display metrics commit; staged transaction rolled back",
                125u));
        }
        const camera::SafeAreaInsets safeArea{pending->safeArea.top, pending->safeArea.bottom, pending->safeArea.left,
                                              pending->safeArea.right};
        Result<void> surfaceRes = UpdateSurface(pending->logicalWidth, pending->logicalHeight, pending->dpiScale,
                                                safeArea, m_impl->safeAreaPolicy, m_impl->scaleMode);
        if (surfaceRes.IsErr()) {
            (void)aux->displayMetrics.RollbackDisplayMetrics();
            return surfaceRes.GetError();
        }
    }
    Result<pal::DisplayMetricsSnapshot> committed = aux->displayMetrics.CommitDisplayMetrics();
    if (committed.IsErr()) {
        return committed.GetError();
    }
    if (applyToSurface) {
        aux->lastCommittedSurfaceVersion = m_impl->screenAdapter.MetricsRevision();
    }
    return Result<RuntimeDisplayMetricsSnapshot>::Success(FromPalDisplayMetrics(committed.Value()));
}

bool Runtime2DApp::RollbackDisplayMetrics() noexcept {
    Wave12AuxState* aux = LookupWave12AuxState(m_impl);
    return aux != nullptr && aux->displayMetrics.RollbackDisplayMetrics();
}

size_t Runtime2DApp::StagedDisplayMetricsCount() const noexcept {
    const Wave12AuxState* aux = LookupWave12AuxState(m_impl);
    return aux != nullptr ? aux->displayMetrics.StagedCount() : 0u;
}

Result<RuntimeDisplayMetricsSnapshot> Runtime2DApp::StageAndCommitDisplayMetrics(
    const RuntimeDisplayMetricsSnapshot& candidate, bool applyToSurface) noexcept {
    Result<uint64_t> staged = StageDisplayMetrics(candidate);
    if (staged.IsErr()) {
        return staged.GetError();
    }
    return CommitDisplayMetrics(applyToSurface);
}

// ============================================================================
// CORE-08: Runtime-owned Spine Animation Event -> VFX Burst Trigger Rules
// ============================================================================

Result<void> Runtime2DApp::RegisterSpineEventVfxTrigger(StringView eventName, uint64_t vfxInstanceId,
                                                        uint32_t burstCount, uint32_t tintOverride,
                                                        uint32_t emitterIndex,
                                                        uint32_t expectedPlayGeneration) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(
            ErrorCode::InvalidState, "Runtime2DApp not initialized for RegisterSpineEventVfxTrigger", 126u));
    }
    Result<LivePresentationBundle*> ready = m_impl->EnsureLivePresentationReady();
    if (ready.IsErr()) {
        return ready.GetError();
    }
    LivePresentationBundle& b = *ready.Value();
    Result<void> r = b.spineEventVfxTriggers.SetRule(eventName, vfxInstanceId, burstCount, tintOverride, emitterIndex,
                                                     expectedPlayGeneration);
    if (r.IsOk()) {
        SyncRuntimeSpineEventObserver(*m_impl);
    }
    return r;
}

bool Runtime2DApp::RemoveSpineEventVfxTrigger(StringView eventName, uint64_t vfxInstanceId,
                                              uint32_t emitterIndex) noexcept {
    if (!IsInitialized() || !m_impl->livePresentation.bundle) {
        return false;
    }
    return m_impl->livePresentation.bundle->spineEventVfxTriggers.RemoveRule(eventName, vfxInstanceId, emitterIndex);
}

void Runtime2DApp::ClearSpineEventVfxTriggers() noexcept {
    if (IsInitialized() && m_impl->livePresentation.bundle) {
        m_impl->livePresentation.bundle->spineEventVfxTriggers.Clear();
    }
}

uint32_t Runtime2DApp::SpineEventVfxTriggerCount() const noexcept {
    if (!IsInitialized() || !m_impl->livePresentation.bundle) {
        return 0u;
    }
    return m_impl->livePresentation.bundle->spineEventVfxTriggers.RuleCount();
}

uint64_t Runtime2DApp::SpineEventVfxBurstsTriggered() const noexcept {
    if (!IsInitialized() || !m_impl->livePresentation.bundle) {
        return 0u;
    }
    return m_impl->livePresentation.bundle->spineEventVfxBurstsTriggered;
}

// ============================================================================
// CORE-46 GAP-46-01: Gamepad Raw Input Ingestion & Modality Synchronization
// ============================================================================

Result<input::DeviceId> Runtime2DApp::ConnectGamepadInput(uint64_t hostUs) noexcept {
    if (!IsInitialized()) {
        return Result<input::DeviceId>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized for ConnectGamepadInput", 127u));
    }
    return m_impl->input.ConnectGamepad(hostUs);
}

Result<void> Runtime2DApp::DisconnectGamepadInput(input::DeviceId device, uint64_t hostUs) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(
            ErrorCode::InvalidState, "Runtime2DApp not initialized for DisconnectGamepadInput", 127u));
    }
    const Result<uint32_t> padSlotRes = m_impl->input.Router().PadSlot(device);
    Result<void> r = m_impl->input.DisconnectGamepad(device, hostUs);
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (r.IsOk() && padSlotRes.IsOk()) {
        ReleaseAllUiGamepadStateForSlot(*m_impl, padSlotRes.Value());
    }
#else
    (void)padSlotRes;
#endif
    return r;
}

Result<void> Runtime2DApp::FeedGamepadButton(input::DeviceId device, uint32_t code, bool down,
                                             uint64_t hostUs) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized for FeedGamepadButton", 128u));
    }
    if (IsDeviceLost()) {
        return Result<void>::Failure(MakeRuntimeError(
            ErrorCode::DeviceLost, "device lost; gamepad button input rejected until RebindDevice", 128u));
    }
    if (code == 0u) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "malformed gamepad button control code", 128u));
    }
    const Result<uint32_t> padSlotRes = m_impl->input.Router().PadSlot(device);
    if (padSlotRes.IsErr()) {
        return padSlotRes.GetError();
    }
    const uint32_t padSlot = padSlotRes.Value();
    if (IsHostBlocked()) {
        if (!down) {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
            ReleaseUiGamepadButtonStateForSlot(*m_impl, padSlot, code);
#endif
            m_impl->DiscardRolledBackInputCandidate();
            Result<void> r = m_impl->input.FeedGamepadButton(device, code, false, hostUs);
            return r ? m_impl->input.PumpOnly() : r;
        }
        return Result<void>::Success();
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    const bool wasUiConsumed = IsUiGamepadButtonConsumed(*m_impl, padSlot, code);
    if (!down) {
        ClearUiGamepadButtonConsumed(*m_impl, padSlot, code);
    }
    if (m_impl->uiEnabled) {
        if (down) {
            SyncRuntimeUiGamepadModality(*m_impl);
        }
        ui::UiGamepadNavAction navAction = ui::UiGamepadNavAction::Up;
        const bool isNavButton = TryMapGamepadButtonToUiNavAction(code, navAction);
        if (m_impl->uiWindowStack.IsInitialized()) {
            const bool hasWindows = m_impl->uiWindowStack.GetStackDepth() > 0u;
            const bool inGamepadModality =
                m_impl->uiWindowStack.GetInputModalityState().activeModality == ui::UiInputModality::Gamepad;
            const bool hadHeldAction = !down && isNavButton &&
                                       HasUiGamepadHeldActionForSlot(*m_impl, padSlot, navAction);
            if (isNavButton && (down ? hasWindows : (inGamepadModality && (hasWindows || hadHeldAction)))) {
                if (!down) {
                    ClearUiGamepadHeldActionForSlot(*m_impl, padSlot, navAction);
                }
                const bool skipSharedRelease = !down && HasAnyUiGamepadHeldAction(*m_impl, navAction);
                if (!skipSharedRelease) {
                    const uint32_t depthBefore = m_impl->uiWindowStack.GetStackDepth();
                    if (down && depthBefore > 0u &&
                        (navAction == ui::UiGamepadNavAction::Confirm ||
                         navAction == ui::UiGamepadNavAction::Cancel)) {
                        FlushUiSystemPendingGamepadRelease(*m_impl, navAction);
                    } else if (!down && depthBefore == 0u &&
                               (navAction == ui::UiGamepadNavAction::Confirm ||
                                navAction == ui::UiGamepadNavAction::Cancel)) {
                        MarkUiSystemPendingGamepadRelease(*m_impl, navAction);
                    }
                    Result<ui::UiKeyRouteResult> navRes =
                        m_impl->uiWindowStack.ProcessGamepadNavigation(navAction, down, ++m_impl->uiRouteSeq);
                    if (!navRes) {
                        return navRes.GetError();
                    }
                    if (down && hasWindows &&
                        (navAction == ui::UiGamepadNavAction::Confirm ||
                         navAction == ui::UiGamepadNavAction::Cancel)) {
                        MarkUiGamepadHeldActionForSlot(*m_impl, padSlot, navAction);
                    }
                    if (m_impl->uiWindowStack.GetStackDepth() != depthBefore) {
                        m_impl->renderer.InvalidateAllExternalTextureViews();
                        const auto updated = m_impl->uiWindowStack.Update(0.0);
                        if (!updated) {
                            return updated.GetError();
                        }
                    }
                    if (IsPaused() && m_impl->legacyHudFixtureEnabled) {
                        m_impl->DrainPausedHudActions();
                    }
                    const bool modalDelivery = navRes.Value().blockedByModal && !navRes.Value().consumedByControl &&
                                               m_impl->modalInputGroup != 0u;
                    if (!modalDelivery && (navRes.Value().blockedByModal || navRes.Value().consumedByUi)) {
                        if (down) {
                            MarkUiGamepadButtonConsumed(*m_impl, padSlot, code);
                            return Result<void>::Success();
                        }
                        // UI focus/modal may have changed between Down and Up; forward release for anti-sticky safety.
                        Result<void> release = m_impl->input.FeedGamepadButton(device, code, false, hostUs);
                        return release && m_impl->input.StepPhase() == input::StepPhase::Idle
                                   ? m_impl->input.PumpOnly()
                                   : release;
                    }
                }
            } else {
                if (!down && isNavButton) {
                    ClearUiGamepadHeldActionForSlot(*m_impl, padSlot, navAction);
                }
                if (hasWindows && m_impl->uiWindowStack.HasActiveModalBarrier() && m_impl->modalInputGroup == 0u) {
                    if (down) {
                        MarkUiGamepadButtonConsumed(*m_impl, padSlot, code);
                        return Result<void>::Success();
                    }
                    Result<void> release = m_impl->input.FeedGamepadButton(device, code, false, hostUs);
                    return release && m_impl->input.StepPhase() == input::StepPhase::Idle
                               ? m_impl->input.PumpOnly()
                               : release;
                }
            }
        } else if (isNavButton && m_impl->uiCtx.IsValid()) {
            const bool inGamepadModality =
                m_impl->uiSystem.GetInputModalityState(m_impl->uiCtx).activeModality == ui::UiInputModality::Gamepad;
            if (down || inGamepadModality) {
                const Result<bool> navRes =
                    m_impl->uiSystem.ProcessGamepadNavigation(m_impl->uiCtx, navAction, down, ++m_impl->uiRouteSeq);
                if (navRes.IsOk() && navRes.Value()) {
                    if (down) {
                        MarkUiGamepadButtonConsumed(*m_impl, padSlot, code);
                        MarkUiGamepadHeldActionForSlot(*m_impl, padSlot, navAction);
                        return Result<void>::Success();
                    }
                    ClearUiGamepadHeldActionForSlot(*m_impl, padSlot, navAction);
                    Result<void> release = m_impl->input.FeedGamepadButton(device, code, false, hostUs);
                    return release && m_impl->input.StepPhase() == input::StepPhase::Idle
                               ? m_impl->input.PumpOnly()
                               : release;
                }
            }
            if (!down) {
                ClearUiGamepadHeldActionForSlot(*m_impl, padSlot, navAction);
            }
        }
    }
    // A window can auto-close before Up (even leaving stack depth 0). Never let a duplicate Down while
    // still held bleed into gameplay before the button is released.
    if (down && wasUiConsumed) {
        return Result<void>::Success();
    }
#else
    (void)padSlot;
#endif
    Result<void> r = m_impl->input.FeedGamepadButton(device, code, down, hostUs);
    return r && IsPaused() && m_impl->input.StepPhase() == input::StepPhase::Idle ? m_impl->input.PumpOnly() : r;
}

Result<void> Runtime2DApp::FeedGamepadAxis(input::DeviceId device, uint32_t code, float x, float y,
                                           uint64_t hostUs) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized for FeedGamepadAxis", 129u));
    }
    if (IsDeviceLost()) {
        return Result<void>::Failure(MakeRuntimeError(
            ErrorCode::DeviceLost, "device lost; gamepad axis input rejected until RebindDevice", 129u));
    }
    if (!isfinite(x) || !isfinite(y)) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "non-finite gamepad axis input", 129u));
    }
    if (IsHostBlocked()) {
        return Result<void>::Success();
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if ((fabsf(x) > 0.0f || fabsf(y) > 0.0f) && m_impl->input.Router().PadSlot(device).IsOk()) {
        SyncRuntimeUiGamepadModality(*m_impl);
    }
#endif
    if (IsPaused()) {
        return Result<void>::Success();
    }
    return m_impl->input.FeedGamepadAxis(device, code, x, y, hostUs);
}

Result<void> Runtime2DApp::FeedGamepadStick(input::DeviceId device, uint32_t code, float rawX, float rawY,
                                            uint64_t hostUs) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized for FeedGamepadStick", 130u));
    }
    if (IsDeviceLost()) {
        return Result<void>::Failure(MakeRuntimeError(
            ErrorCode::DeviceLost, "device lost; gamepad stick input rejected until RebindDevice", 130u));
    }
    if (!isfinite(rawX) || !isfinite(rawY)) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "non-finite gamepad stick input", 130u));
    }
    if (IsHostBlocked()) {
        return Result<void>::Success();
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if ((fabsf(rawX) > 0.0f || fabsf(rawY) > 0.0f) && m_impl->input.Router().PadSlot(device).IsOk()) {
        SyncRuntimeUiGamepadModality(*m_impl);
    }
#endif
    if (IsPaused()) {
        return Result<void>::Success();
    }
    return m_impl->input.FeedGamepadStick(device, code, rawX, rawY, hostUs);
}

Result<void> Runtime2DApp::FeedGamepadStick(input::DeviceId device, uint32_t code, float rawX, float rawY,
                                            const input::AnalogStickConfig& config, uint64_t hostUs) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized for FeedGamepadStick", 130u));
    }
    if (IsDeviceLost()) {
        return Result<void>::Failure(MakeRuntimeError(
            ErrorCode::DeviceLost, "device lost; gamepad stick input rejected until RebindDevice", 130u));
    }
    if (!isfinite(rawX) || !isfinite(rawY) || !input::IsValidAnalogStickConfig(config)) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid gamepad stick input or config", 130u));
    }
    if (IsHostBlocked()) {
        return Result<void>::Success();
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if ((fabsf(rawX) > 0.0f || fabsf(rawY) > 0.0f) && m_impl->input.Router().PadSlot(device).IsOk()) {
        SyncRuntimeUiGamepadModality(*m_impl);
    }
#endif
    if (IsPaused()) {
        return Result<void>::Success();
    }
    return m_impl->input.FeedGamepadStick(device, code, rawX, rawY, config, hostUs);
}

} // namespace nova::runtime2d
