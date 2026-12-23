#include "web_shell.hpp"

#if defined(__EMSCRIPTEN__)

#include <emscripten.h>

#include <math.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

#include "host.hpp"
#include "key_codes.hpp"
#include "math/vec2.hpp"
#include "screen_adapter.hpp"
#include "tick/timeline.hpp"
#include "webgl2_device.hpp"
#include "world/world.hpp"

using namespace nova::rhi;
using namespace nova::rhi::webgl2;

namespace nova::shell {
namespace {

constexpr uint64_t kFnvOffset64 = UINT64_C(1469598103934665603);
constexpr uint64_t kFnvPrime64 = UINT64_C(1099511628211);
constexpr uint32_t kFnvOffset32 = 2166136261u;
constexpr uint32_t kFnvPrime32 = 16777619u;
constexpr int32_t kBridgeSlots = 8;
constexpr uint32_t kMaxBridgeCapacity = 64u * 1024u * 1024u;
constexpr uint32_t kMaxSurfaceDimension = 16384u;
constexpr float kMaxSurfaceDpr = 16.0f;
constexpr uint32_t kMaxHeldKeys = 64u;
constexpr uint32_t kMaxActiveTouches = 16u;
constexpr uint32_t kValidSuspendMask = static_cast<uint32_t>(pal::SuspendReason::Blur) |
                                       static_cast<uint32_t>(pal::SuspendReason::Hidden) |
                                       static_cast<uint32_t>(pal::SuspendReason::PageSuspend) |
                                       static_cast<uint32_t>(pal::SuspendReason::HostSuspend) |
                                       static_cast<uint32_t>(pal::SuspendReason::DeviceLost) |
                                       static_cast<uint32_t>(pal::SuspendReason::SurfaceLost);

constexpr bool IsSingleSuspendReason(uint32_t bit) noexcept {
    return bit != 0u && (bit & (bit - 1u)) == 0u && (bit & kValidSuspendMask) == bit;
}

uint64_t Mix64(uint64_t hash, uint64_t value) noexcept {
    for (int i = 0; i < 8; ++i) {
        hash ^= (value >> (i * 8)) & 0xFFu;
        hash *= kFnvPrime64;
    }
    return hash;
}

uint32_t Fnv32(const uint8_t* data, uint32_t size) noexcept {
    uint32_t hash = kFnvOffset32;
    for (uint32_t i = 0; i < size; ++i) {
        hash ^= data[i];
        hash *= kFnvPrime32;
    }
    return hash;
}

int32_t ErrorStatus(ErrorCode code) noexcept {
    return -static_cast<int32_t>(code);
}

bool IsFiniteDouble(double value) noexcept {
    return isfinite(value) != 0;
}

bool IsFiniteFloat(float value) noexcept {
    return isfinite(value) != 0;
}

bool ParseNonNegativeRevision(double raw, uint64_t& out) noexcept {
    if (!IsFiniteDouble(raw) || raw < 0.0 || raw > 9007199254740991.0) {
        return false;
    }
    out = static_cast<uint64_t>(raw);
    return true;
}

EM_JS(void, NovaCallReentrantCallback, (uint32_t offset, uint32_t length), {
    if (typeof globalThis !== 'undefined' && typeof globalThis.novaReentrantCallback === 'function') {
        globalThis.novaReentrantCallback(offset >>> 0, length >>> 0);
    }
});

} // namespace

struct WebShell::Impl {
    enum class TicketState : uint8_t { Free = 0, Pending, Committed, Expired, Released };
    struct BridgeTicket {
        int32_t id = 0;
        uint64_t session = 0;
        uint64_t generation = 0;
        uint8_t* staging = nullptr;
        uint32_t capacity = 0;
        uint32_t length = 0;
        uint32_t stagingFrees = 0;
        TicketState state = TicketState::Free;
    };

    struct TouchContact {
        int32_t touchId = 0;
        uint64_t pressRevision = 0;
        double designX = 0.0;
        double designY = 0.0;
        bool active = false;
    };

    struct ShellInputBridge final : pal::IInputBridge {
        Impl* owner = nullptr;
        void ReleaseKeys() override {
            if (owner != nullptr) {
                owner->ReleaseAllInputsInternal();
            }
        }
    };

    HeapAllocator heap;
    Unique<WebGL2Device> device;
    pal::LifecycleCoordinator lifecycle;
    ShellInputBridge inputBridge;
    bool ready = false;
    bool preserveDrawingBuffer = false;
    uint32_t logicalWidth = 0;
    uint32_t logicalHeight = 0;
    uint32_t physicalWidth = 0;
    uint32_t physicalHeight = 0;
    float dpr = 1.0f;
    camera::SafeAreaInsets safeArea{};
    uint64_t nextFirstFrameAttempt = 0;

    camera::ScreenAdapter adapter;
    bool adapterConfigured = false;
    uint64_t surfaceRevision = 0;
    int32_t activePointerId = 0;
    uint64_t pressRevision = 0;
    uint64_t captureCleared = 0;
    uint64_t staleRejects = 0;
    uint64_t acceptedClicks = 0;
    uint64_t pointerEvents = 0;
    double lastDesignX = 0.0;
    double lastDesignY = 0.0;

    // WP-05 aligned input state (fixed storage, zero hot-path allocations).
    FixedArray<uint32_t, kMaxHeldKeys> heldKeys{};
    uint32_t heldKeyCount = 0;
    uint8_t activeModifiers = input::kModNone;
    uint64_t keyEvents = 0;
    uint64_t keyReleasesOnSuspend = 0;
    uint64_t wheelEvents = 0;
    double lastWheelDeltaX = 0.0;
    double lastWheelDeltaY = 0.0;
    FixedArray<TouchContact, kMaxActiveTouches> touches{};
    uint32_t activeTouchCount = 0;
    uint64_t touchEvents = 0;

    Unique<SceneWorld> world;
    Unique<Timeline> timeline;
    TimelineConfig simConfig{};
    uint32_t simHz = 60;
    uint64_t simSeed = 42;
    uint64_t simSequence = 0;
    uint64_t simHash = kFnvOffset64;
    uint64_t tickCalls = 0;
    uint32_t renderCalls = 0;
    bool clockStarted = false;
    double lastNowMs = 0.0;
    double lastDeltaSeconds = 0.0;
    Array<uint8_t> pixelBuffer;
    uint8_t lastPixel[4] = {0, 0, 0, 0};

    FixedArray<BridgeTicket, kBridgeSlots> tickets{};
    int32_t nextTicketId = 0;
    uint64_t currentSession = 1;
    uint8_t* result = nullptr;
    uint32_t resultSize = 0;
    uint32_t resultCapacity = 0;
    uint32_t resultDigest = kFnvOffset32;
    void* retained[8]{};
    uint32_t retainedSizes[8]{};
    uint32_t retainedCount = 0;
    uint64_t bridgeStaleRejects = 0;
    uint64_t stagingFrees = 0;
    uint64_t safeReleases = 0;
    uint32_t pendingTickets = 0;

    Impl() : pixelBuffer() {
        inputBridge.owner = this;
        pixelBuffer = Array<uint8_t>(heap.Context());
    }
    ~Impl() {
        ReleaseRetained();
        if (result != nullptr) {
            (void)heap.Deallocate(result, resultCapacity, 16);
            result = nullptr;
        }
        for (int i = 0; i < kBridgeSlots; ++i) {
            BridgeTicket& ticket = tickets[i];
            if (ticket.staging != nullptr) {
                (void)heap.Deallocate(ticket.staging, ticket.capacity, 16);
                ticket.staging = nullptr;
            }
        }
        timeline.Reset();
        world.Reset();
        device.Reset();
        pixelBuffer.Reset();
    }

    static Result<void> OnTickHash(void* context, const SceneWorld&) noexcept {
        auto* self = static_cast<Impl*>(context);
        if (self == nullptr || !self->timeline) {
            return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("WebShell"),
                                               StringView("timeline unavailable"), 0});
        }
        const TickState& state = self->timeline->State();
        self->simHash = Mix64(self->simHash, state.tick);
        self->simHash = Mix64(self->simHash, static_cast<uint64_t>(static_cast<uint32_t>(state.total)));
        self->simHash = Mix64(self->simHash, static_cast<uint64_t>(static_cast<uint32_t>(state.position)));
        self->simHash = Mix64(self->simHash, static_cast<uint64_t>(static_cast<uint32_t>(state.remainder)));
        self->simHash = Mix64(self->simHash, static_cast<uint64_t>(state.random));
        self->simHash = Mix64(self->simHash, static_cast<uint64_t>(state.delivered));
        return Result<void>::Success();
    }

    struct ReplaySink {
        const Timeline* timeline = nullptr;
        uint64_t hash = kFnvOffset64;
    };
    static Result<void> OnReplayTick(void* context, const SceneWorld&) noexcept {
        auto* self = static_cast<ReplaySink*>(context);
        if (self == nullptr || self->timeline == nullptr) {
            return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("WebShell"),
                                               StringView("replay timeline unavailable"), 0});
        }
        const TickState& state = self->timeline->State();
        self->hash = Mix64(self->hash, state.tick);
        self->hash = Mix64(self->hash, static_cast<uint64_t>(static_cast<uint32_t>(state.total)));
        self->hash = Mix64(self->hash, static_cast<uint64_t>(static_cast<uint32_t>(state.position)));
        self->hash = Mix64(self->hash, static_cast<uint64_t>(static_cast<uint32_t>(state.remainder)));
        self->hash = Mix64(self->hash, static_cast<uint64_t>(state.random));
        self->hash = Mix64(self->hash, static_cast<uint64_t>(state.delivered));
        return Result<void>::Success();
    }

    void ReleaseAllInputsInternal() noexcept {
        if (heldKeyCount > 0u) {
            keyReleasesOnSuspend += heldKeyCount;
            heldKeyCount = 0u;
        }
        activeModifiers = input::kModNone;

        bool hadCapture = false;
        if (activePointerId != 0) {
            activePointerId = 0;
            pressRevision = 0;
            hadCapture = true;
        }
        for (uint32_t i = 0; i < kMaxActiveTouches; ++i) {
            if (touches[i].active) {
                touches[i] = TouchContact{};
                hadCapture = true;
            }
        }
        activeTouchCount = 0u;
        if (hadCapture) {
            ++captureCleared;
        }
    }

    void ApplySuspendReason(pal::SuspendReason reason, bool active) noexcept {
        const pal::LifecycleTransition transition = lifecycle.SetReason(reason, active, &inputBridge);
        if (transition.becameHostBlocked || transition.shouldReleaseInput) {
            clockStarted = false;
        }
        if (transition.becameHostUnblocked) {
            clockStarted = false;
        }
    }

    void HandleContextLost() noexcept {
        lifecycle.InvalidateFirstFrameAttempt();
        ApplySuspendReason(pal::SuspendReason::DeviceLost, true);
    }

    bool HandleContextRestored() noexcept {
        if (!ready || !device || !lifecycle.HasReason(pal::SuspendReason::DeviceLost)) {
            return false;
        }
        if (device->IsContextLost()) {
            return false;
        }
        const uint64_t candidateGeneration = lifecycle.BeginDeviceRecovery();
        if (candidateGeneration == 0u) {
            return false;
        }
        device->InvalidateStateCache();
        // Arm the first-frame redraw gate BEFORE clearing DeviceLost so input stays
        // closed across the transition until PerformFirstFrameRedraw() confirms FBO 0.
        const uint64_t attemptId = ++nextFirstFrameAttempt;
        lifecycle.BeginAwaitingFirstFrame(attemptId);
        const pal::LifecycleTransition completed =
            lifecycle.CompleteDeviceRecovery(candidateGeneration, /*redrawVerified=*/true);
        if (!completed.reasonChanged && lifecycle.HasReason(pal::SuspendReason::DeviceLost)) {
            (void)lifecycle.FailDeviceRecovery(candidateGeneration);
            lifecycle.InvalidateFirstFrameAttempt();
            return false;
        }
        clockStarted = false;
        return true;
    }

    bool PerformFirstFrameRedraw() noexcept {
        if (!ready || !device || !lifecycle.IsAwaitingFirstFrame() || lifecycle.HostBlocked()) {
            return false;
        }
        if (device->IsContextLost()) {
            HandleContextLost();
            return false;
        }
        // If a surface resize invalidated the prior attempt ID while still awaiting
        // the first frame, arm a fresh attempt ID for the current surface generation.
        uint64_t attemptId = lifecycle.PendingFirstFrameId();
        if (attemptId == 0u) {
            attemptId = ++nextFirstFrameAttempt;
            lifecycle.BeginAwaitingFirstFrame(attemptId);
        }
        const uint64_t devGen = lifecycle.DeviceGeneration();
        const uint64_t surfGen = lifecycle.SurfaceGeneration();
        if (!RenderCurrentFrame()) {
            lifecycle.InvalidateFirstFrameAttempt();
            return false;
        }
        if (device->IsContextLost() || lifecycle.HostBlocked()) {
            lifecycle.InvalidateFirstFrameAttempt();
            return false;
        }
        (void)lifecycle.ConfirmFirstFrame(attemptId, devGen, surfGen);
        clockStarted = false;
        return !lifecycle.IsAwaitingFirstFrame();
    }

    void ReleaseRetained() noexcept {
        for (uint32_t i = 0; i < retainedCount; ++i) {
            if (retained[i] != nullptr) {
                (void)heap.Deallocate(retained[i], retainedSizes[i], 16);
                retained[i] = nullptr;
                retainedSizes[i] = 0;
            }
        }
        retainedCount = 0;
    }

    bool CommitBridgeResult(const uint8_t* data, uint32_t length) noexcept {
        if (length > resultCapacity) {
            if (result != nullptr) {
                (void)heap.Deallocate(result, resultCapacity, 16);
                result = nullptr;
            }
            const uint32_t nextCapacity = length < 256u ? 256u : length;
            void* memory = heap.Allocate(nextCapacity, 16);
            if (memory == nullptr) {
                resultCapacity = 0;
                resultSize = 0;
                resultDigest = kFnvOffset32;
                return false;
            }
            result = static_cast<uint8_t*>(memory);
            resultCapacity = nextCapacity;
        }
        if (length != 0 && result != nullptr) {
            memcpy(result, data, length);
        }
        resultSize = length;
        resultDigest = Fnv32(data, length);
        return true;
    }

    BridgeTicket* FindTicket(int32_t id) noexcept {
        if (id <= 0) {
            return nullptr;
        }
        for (int i = 0; i < kBridgeSlots; ++i) {
            if (tickets[i].id == id && tickets[i].state != TicketState::Free) {
                return &tickets[i];
            }
        }
        return nullptr;
    }
    const BridgeTicket* FindTicket(int32_t id) const noexcept {
        if (id <= 0) {
            return nullptr;
        }
        for (int i = 0; i < kBridgeSlots; ++i) {
            if (tickets[i].id == id && tickets[i].state != TicketState::Free) {
                return &tickets[i];
            }
        }
        return nullptr;
    }

    void ReleaseStagingOnce(BridgeTicket& ticket) noexcept {
        if (ticket.staging != nullptr) {
            (void)heap.Deallocate(ticket.staging, ticket.capacity, 16);
            ticket.staging = nullptr;
            ++ticket.stagingFrees;
            ++stagingFrees;
        }
    }

    int32_t BeginBridge(uint32_t capacity) noexcept {
        if (capacity == 0 || capacity > kMaxBridgeCapacity) {
            return ErrorStatus(ErrorCode::InvalidArgument);
        }
        if (nextTicketId == INT32_MAX || pendingTickets >= static_cast<uint32_t>(kBridgeSlots)) {
            return ErrorStatus(ErrorCode::OutOfCapacity);
        }
        int slotIndex = -1;
        for (int i = 0; i < kBridgeSlots; ++i) {
            if (tickets[i].state == TicketState::Free) {
                slotIndex = i;
                break;
            }
        }
        // Recycle the oldest terminal (non-Pending) slot when all 8 slots have been used historically,
        // while still rejecting a 9th concurrent Pending ticket with OutOfCapacity.
        if (slotIndex < 0) {
            int32_t oldestId = INT32_MAX;
            for (int i = 0; i < kBridgeSlots; ++i) {
                if (tickets[i].state != TicketState::Pending && tickets[i].staging == nullptr &&
                    tickets[i].id < oldestId) {
                    oldestId = tickets[i].id;
                    slotIndex = i;
                }
            }
        }
        if (slotIndex < 0) {
            return ErrorStatus(ErrorCode::OutOfCapacity);
        }
        void* staging = heap.Allocate(capacity, 16);
        if (staging == nullptr) {
            return ErrorStatus(ErrorCode::OutOfMemory);
        }
        BridgeTicket& ticket = tickets[slotIndex];
        ticket.id = ++nextTicketId;
        ticket.session = currentSession;
        ticket.generation = static_cast<uint64_t>(ticket.id);
        ticket.staging = static_cast<uint8_t*>(staging);
        ticket.capacity = capacity;
        ticket.length = 0;
        ticket.stagingFrees = 0;
        ticket.state = TicketState::Pending;
        ++pendingTickets;
        printf("WEB02 begin ticket=%d session=%llu capacity=%u stagingFrees=%u\n", ticket.id,
               static_cast<unsigned long long>(ticket.session), ticket.capacity, ticket.stagingFrees);
        return ticket.id;
    }

    int32_t GrowBridge(uint32_t bytes) noexcept {
        if (bytes == 0 || retainedCount >= 8) {
            return ErrorStatus(ErrorCode::OutOfCapacity);
        }
        void* block = heap.Allocate(bytes, 16);
        if (block == nullptr) {
            return ErrorStatus(ErrorCode::OutOfMemory);
        }
        retained[retainedCount] = block;
        retainedSizes[retainedCount] = bytes;
        ++retainedCount;
        return 0;
    }

    int32_t CommitBridge(int32_t ticketId, uint32_t length) noexcept {
        BridgeTicket* ticket = FindTicket(ticketId);
        if (ticket == nullptr) {
            ++bridgeStaleRejects;
            printf("WEB02 stale_commit ticket=%d found=0 rejected=%llu\n", ticketId,
                   static_cast<unsigned long long>(bridgeStaleRejects));
            return ErrorStatus(ErrorCode::StaleLease);
        }
        if (ticket->session != currentSession || ticket->state == TicketState::Expired) {
            ++bridgeStaleRejects;
            printf("WEB02 stale_commit ticket=%d session=%llu current=%llu state=%u rejected=%llu\n", ticketId,
                   static_cast<unsigned long long>(ticket->session),
                   static_cast<unsigned long long>(currentSession), static_cast<unsigned>(ticket->state),
                   static_cast<unsigned long long>(bridgeStaleRejects));
            return ErrorStatus(ErrorCode::StaleLease);
        }
        if (ticket->state != TicketState::Pending) {
            printf("WEB02 duplicate_commit ticket=%d state=%u\n", ticketId, static_cast<unsigned>(ticket->state));
            return ErrorStatus(ErrorCode::InvalidState);
        }
        if (length > ticket->capacity) {
            return ErrorStatus(ErrorCode::InvalidArgument);
        }
        if (ticket->staging == nullptr && length != 0) {
            return ErrorStatus(ErrorCode::InvalidState);
        }
        if (!CommitBridgeResult(ticket->staging != nullptr ? ticket->staging : reinterpret_cast<const uint8_t*>(""),
                                length)) {
            return ErrorStatus(ErrorCode::OutOfMemory);
        }
        ticket->length = length;
        ticket->state = TicketState::Committed;
        ReleaseStagingOnce(*ticket);
        if (pendingTickets > 0) {
            --pendingTickets;
        }
        printf("WEB02 commit ticket=%d session=%llu length=%u size=%u digest=%08x freed=%u totalFrees=%llu\n",
               ticketId, static_cast<unsigned long long>(ticket->session), length, resultSize, resultDigest,
               ticket->stagingFrees, static_cast<unsigned long long>(stagingFrees));
        return 0;
    }

    int32_t ReleaseBridge(int32_t ticketId) noexcept {
        BridgeTicket* ticket = FindTicket(ticketId);
        if (ticket == nullptr) {
            ++safeReleases;
            printf("WEB02 release_safe ticket=%d not_found=1 safeReleases=%llu\n", ticketId,
                   static_cast<unsigned long long>(safeReleases));
            return 0;
        }
        if (ticket->state == TicketState::Pending) {
            ReleaseStagingOnce(*ticket);
            ticket->state = TicketState::Released;
            if (pendingTickets > 0) {
                --pendingTickets;
            }
            printf("WEB02 release ticket=%d pending=1 stagingFrees=%u totalFrees=%llu\n", ticketId,
                   ticket->stagingFrees, static_cast<unsigned long long>(stagingFrees));
            return 0;
        }
        ++safeReleases;
        printf("WEB02 release_safe ticket=%d state=%u stagingFrees=%u safeReleases=%llu\n", ticketId,
               static_cast<unsigned>(ticket->state), ticket->stagingFrees,
               static_cast<unsigned long long>(safeReleases));
        return 0;
    }

    uint32_t NewBridgeSession() noexcept {
        ++currentSession;
        uint32_t expired = 0;
        for (int i = 0; i < kBridgeSlots; ++i) {
            BridgeTicket& ticket = tickets[i];
            if (ticket.state == TicketState::Pending) {
                ReleaseStagingOnce(ticket);
                ticket.state = TicketState::Expired;
                expired++;
                if (pendingTickets > 0) {
                    --pendingTickets;
                }
            }
        }
        resultSize = 0;
        resultDigest = kFnvOffset32;
        printf("WEB02 session new=%llu expired=%u stagingFrees=%llu pending=%u\n",
               static_cast<unsigned long long>(currentSession), expired,
               static_cast<unsigned long long>(stagingFrees), pendingTickets);
        return static_cast<uint32_t>(currentSession);
    }

    // Default FBO 0 presentation path: zero GPU readbacks, zero glGetError() polling,
    // zero busy-wait fences (Polls asynchronously to retire completed submissions).
    bool RenderCurrentFrame() noexcept {
        if (!device || !lifecycle.CanAcquireSurface()) {
            return false;
        }
        if (device->IsContextLost()) {
            HandleContextLost();
            return false;
        }
        device->Poll();
        auto cleared = device->ClearDefaultFramebuffer(ColorF{0.12f, 0.34f, 0.56f, 1.0f}, 1.0f);
        if (!cleared) {
            if (device->IsContextLost()) {
                HandleContextLost();
            }
            printf("WEB01 render_error code=%d\n", static_cast<int>(cleared.Code()));
            return false;
        }
        ++renderCalls;
        return true;
    }

    bool ConfigureSim(uint32_t hz, uint64_t seed) noexcept {
        if (hz == 0 || hz > 1000) {
            return false;
        }
        Unique<SceneWorld> nextWorld = MakeUnique<SceneWorld>(heap.Context(), PackWorld(1, 1), heap.Context());
        if (!nextWorld) {
            return false;
        }
        auto init = nextWorld->Initialize();
        if (!init) {
            return false;
        }
        Unique<Timeline> nextTimeline = MakeUnique<Timeline>(heap.Context(), heap.Context());
        if (!nextTimeline) {
            return false;
        }
        ReplayHeader header{};
        header.hz = hz;
        header.seed = seed;
        header.stream = 54;
        Unique<InputLog> empty = MakeUnique<InputLog>(heap.Context(), header);
        if (!empty) {
            return false;
        }
        auto configured = nextTimeline->Configure(header, *empty, false);
        if (!configured) {
            printf("WEB01 configure_error\n");
            return false;
        }
        nextTimeline->onTick = Timeline::Observer{&Impl::OnTickHash, this};
        world = std::move(nextWorld);
        timeline = std::move(nextTimeline);
        simHz = hz;
        simSeed = seed;
        simSequence = 0;
        simHash = kFnvOffset64;
        lastDeltaSeconds = 0.0;
        clockStarted = false;
        simConfig = TimelineConfig{};
        simConfig.fixedDeltaSeconds = 1.0 / static_cast<double>(hz);
        simConfig.maxFrameDelta = 0.05;
        simConfig.maxSubSteps = 4;
        simConfig.headless = false;
        ApplySuspendReason(pal::SuspendReason::Hidden, false);
        return true;
    }

    bool ScheduleSimInput(uint64_t targetTick, int32_t amount) noexcept {
        if (!world || !timeline) {
            return false;
        }
        ExternalCommand command{};
        command.targetTick = targetTick;
        command.sourceOrder = 0;
        command.sequence = ++simSequence;
        command.amount = amount;
        return timeline->Submit(command).IsOk();
    }

    void TickWeb(double nowMs, bool visible) noexcept {
        ++tickCalls;
        if (!ready || !world || !timeline || !device) {
            return;
        }
        ApplySuspendReason(pal::SuspendReason::Hidden, !visible);
        if (device->IsContextLost()) {
            HandleContextLost();
            return;
        }
        if (lifecycle.IsAwaitingFirstFrame()) {
            if (!lifecycle.HostBlocked()) {
                (void)PerformFirstFrameRedraw();
            }
            return;
        }
        if (lifecycle.HostBlocked()) {
            clockStarted = false;
            return;
        }
        if (lifecycle.ManualPaused()) {
            clockStarted = false;
            (void)RenderCurrentFrame();
            return;
        }
        if (!IsFiniteDouble(nowMs)) {
            return;
        }
        double dt = 0.0;
        if (!clockStarted) {
            clockStarted = true;
            lastNowMs = nowMs;
            dt = 0.0;
        } else {
            double deltaMs = nowMs - lastNowMs;
            if (!IsFiniteDouble(deltaMs) || deltaMs < 0.0 || deltaMs > 1000.0) {
                deltaMs = 0.0;
            }
            lastNowMs = nowMs;
            dt = deltaMs / 1000.0;
            if (dt > simConfig.maxFrameDelta) {
                dt = simConfig.maxFrameDelta;
            }
        }
        lastDeltaSeconds = dt;
        auto frame = timeline->Frame(*world, dt, false, simConfig);
        if (!frame) {
            printf("WEB01 frame_error code=%d\n", static_cast<int>(frame.Code()));
            return;
        }
        (void)RenderCurrentFrame();
    }

    void RunWeb01Tests() noexcept {
        struct ScriptedInput {
            uint64_t tick;
            int32_t amount;
        };
        const double stepMs = 1000.0 / 60.0;
        const ScriptedInput inputs[5] = {{5, 1}, {10, -1}, {15, 2}, {30, -1}, {45, 3}};
        auto scheduleAll = [&]() -> bool {
            for (int i = 0; i < 5; ++i) {
                if (!ScheduleSimInput(inputs[i].tick, inputs[i].amount)) {
                    return false;
                }
            }
            return true;
        };

        // Scenario A: 60 one-tick frames pumped from explicit wall-clock samples.
        if (!ConfigureSim(60, 42) || !scheduleAll()) {
            printf("WEB01 pump_a setup_failed=1\n");
            return;
        }
        for (int i = 0; i <= 60; ++i) {
            TickWeb(static_cast<double>(i) * stepMs, true);
        }
        const uint64_t tickA = timeline ? timeline->State().tick : 0;
        const int32_t totalA = timeline ? timeline->State().total : 0;
        const uint64_t fpA = simHash;
        const double droppedA = timeline ? timeline->Dropped() : 0.0;
        printf("WEB01_PUMP_A ticks=%llu total=%d dropped=%.9f fingerprint=%016llx\n",
               static_cast<unsigned long long>(tickA), totalA, droppedA,
               static_cast<unsigned long long>(fpA));

        // Scenario B: same input log but different display-frame grouping (2 ticks/frame).
        if (!ConfigureSim(60, 42) || !scheduleAll()) {
            printf("WEB01 pump_b setup_failed=1\n");
            return;
        }
        TickWeb(0.0, true);
        for (int i = 1; i <= 30; ++i) {
            TickWeb(static_cast<double>(i) * (2.0 * stepMs), true);
        }
        const uint64_t tickB = timeline ? timeline->State().tick : 0;
        const int32_t totalB = timeline ? timeline->State().total : 0;
        const uint64_t fpB = simHash;
        printf("WEB01_PUMP_B ticks=%llu total=%d fingerprint=%016llx\n",
               static_cast<unsigned long long>(tickB), totalB,
               static_cast<unsigned long long>(fpB));

        // Authoritative replay: live-recorded InputLog replayed via StepFixedTicks.
        // Heap-allocate replay Timeline to stay well within wasm32's 64 KiB stack budget.
        uint64_t fpReplay = 0;
        bool replayOk = false;
        if (timeline) {
            const InputLog& liveLog = timeline->Log();
            Unique<SceneWorld> replayWorld =
                MakeUnique<SceneWorld>(heap.Context(), PackWorld(2, 1), heap.Context());
            Unique<Timeline> replayTimeline = MakeUnique<Timeline>(heap.Context(), heap.Context());
            if (replayWorld && replayTimeline) {
                auto init = replayWorld->Initialize();
                ReplaySink sink{replayTimeline.Get(), kFnvOffset64};
                const ReplayHeader header = liveLog.Header();
                auto configured = replayTimeline->Configure(header, liveLog, true);
                if (init.IsOk() && configured.IsOk() && tickA <= UINT32_MAX) {
                    replayTimeline->onTick = Timeline::Observer{&Impl::OnReplayTick, &sink};
                    auto stepped = replayTimeline->StepFixedTicks(*replayWorld, static_cast<uint32_t>(tickA));
                    fpReplay = sink.hash;
                    replayOk = stepped.IsOk() && fpReplay == fpA && replayTimeline->State().total == totalA &&
                               replayTimeline->State().tick == tickA;
                }
            }
        }
        printf("WEB01_REPLAY ticks=%llu total=%d fingerprint=%016llx match=%d\n",
               static_cast<unsigned long long>(tickA), totalA, static_cast<unsigned long long>(fpReplay),
               replayOk ? 1 : 0);

        // Hidden tab -> visible after a 5,000 ms wall-clock gap: delta must reset.
        if (!ConfigureSim(60, 42)) {
            printf("WEB01 visibility setup_failed=1\n");
            return;
        }
        const double base = 1000.0;
        TickWeb(base, true);
        for (int i = 1; i <= 10; ++i) {
            TickWeb(base + static_cast<double>(i) * stepMs, true);
        }
        const uint64_t beforeHidden = timeline ? timeline->State().tick : 0;
        const double droppedBefore = timeline ? timeline->Dropped() : 0.0;
        ApplySuspendReason(pal::SuspendReason::Hidden, true);
        const double lastBeforeHidden = base + 10.0 * stepMs;
        TickWeb(lastBeforeHidden + 1000.0, false);
        TickWeb(lastBeforeHidden + 2000.0, false);
        const uint64_t hiddenTicks = timeline ? timeline->State().tick : 0;
        const double resumeTimestamp = lastBeforeHidden + 2000.0 + 5000.0;
        TickWeb(resumeTimestamp, true);
        const uint64_t resumeTicks = timeline ? timeline->State().tick : 0;
        const double resumeDelta = lastDeltaSeconds;
        const double droppedAfterResume = timeline ? timeline->Dropped() : 0.0;
        TickWeb(resumeTimestamp + stepMs, true);
        const uint64_t nextTicks = timeline ? timeline->State().tick : 0;
        const bool visibleOk = hiddenTicks == beforeHidden && beforeHidden == 10 && resumeTicks == beforeHidden &&
                               resumeDelta == 0.0 && droppedAfterResume == droppedBefore &&
                               nextTicks == resumeTicks + 1;
        printf("WEB01_HIDDEN_GAP hidden_ticks=%llu resume_ticks=%llu resume_advance=%llu next_advance=%llu "
               "resume_delta=%.9f dropped_delta=%.9f match=%d\n",
               static_cast<unsigned long long>(hiddenTicks), static_cast<unsigned long long>(resumeTicks),
               static_cast<unsigned long long>(resumeTicks - beforeHidden),
               static_cast<unsigned long long>(nextTicks - resumeTicks), resumeDelta,
               droppedAfterResume - droppedBefore, visibleOk ? 1 : 0);
        const bool groupingOk = tickA == tickB && tickB == 60 && totalA == totalB && fpA == fpB;
        printf("WEB01 PASS pump_a_ticks=%llu pump_b_ticks=%llu frame_grouping_match=%d replay_match=%d "
               "visibility_gap_match=%d render_calls=%u pass=%d\n",
               static_cast<unsigned long long>(tickA), static_cast<unsigned long long>(tickB),
               groupingOk ? 1 : 0, replayOk ? 1 : 0, visibleOk ? 1 : 0, renderCalls,
               (groupingOk && replayOk && visibleOk) ? 1 : 0);
    }

    int32_t FindHeldKey(uint32_t keyCode) const noexcept {
        for (uint32_t i = 0; i < heldKeyCount; ++i) {
            if (heldKeys[i] == keyCode) {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    }

    TouchContact* FindTouch(int32_t touchId) noexcept {
        for (uint32_t i = 0; i < kMaxActiveTouches; ++i) {
            if (touches[i].active && touches[i].touchId == touchId) {
                return &touches[i];
            }
        }
        return nullptr;
    }

    const TouchContact* FindTouch(int32_t touchId) const noexcept {
        for (uint32_t i = 0; i < kMaxActiveTouches; ++i) {
            if (touches[i].active && touches[i].touchId == touchId) {
                return &touches[i];
            }
        }
        return nullptr;
    }
};

WebShell::WebShell() noexcept {
    void* storage = malloc(sizeof(Impl));
    if (storage != nullptr) {
        m_impl = new (storage) Impl();
    }
}
WebShell::~WebShell() {
    if (m_impl != nullptr) {
        m_impl->~Impl();
        free(m_impl);
        m_impl = nullptr;
    }
}

Result<void> WebShell::Initialize(StringView canvasSelector, uint32_t logicalWidth, uint32_t logicalHeight, float dpr,
                                  bool preserveDrawingBuffer) noexcept {
    if (!m_impl) {
        return Error{ErrorCode::OutOfMemory, StringView("WebShell"), StringView("impl allocation failed"), 0};
    }
    if (m_impl->ready) {
        return Error{ErrorCode::InvalidState, StringView("WebShell"), StringView("already initialized"), 0};
    }
    if (logicalWidth == 0 || logicalHeight == 0 || logicalWidth > kMaxSurfaceDimension ||
        logicalHeight > kMaxSurfaceDimension || !IsFiniteFloat(dpr) || !(dpr > 0.0f) || dpr > kMaxSurfaceDpr) {
        return Error{ErrorCode::InvalidArgument, StringView("WebShell"), StringView("invalid surface dimensions"), 0};
    }
    Impl& p = *m_impl;
    WebGL2DeviceDesc desc{};
    desc.canvasSelector = canvasSelector;
    desc.width = logicalWidth;
    desc.height = logicalHeight;
    desc.antialias = false;
    desc.alpha = false;
    desc.depth = true;
    desc.stencil = false;
    desc.preserveDrawingBuffer = preserveDrawingBuffer;
    desc.highPerformance = false;
    String diagnostic(p.heap.Context());
    auto created = WebGL2Device::Create(p.heap.Context(), desc, &diagnostic);
    if (!created) {
        printf("WEB00 device_create_error code=%d message=%.*s\n", static_cast<int>(created.Code()),
               static_cast<int>(diagnostic.View().Size()),
               diagnostic.View().Data() ? diagnostic.View().Data() : "");
        return created.GetError();
    }
    p.device = std::move(created.Value());
    p.preserveDrawingBuffer = preserveDrawingBuffer;
    const WebGL2ContextInfo& info = p.device->GetContextInfo();
    printf("WEB00 device=WebGL2 drawingBuffer=%ux%u maxTexture=%d maxTextureImageUnits=%d version=%s renderer=%s\n",
           info.drawingBufferWidth, info.drawingBufferHeight, info.maxTextureSize, info.maxTextureImageUnits,
           info.version, info.renderer);
    camera::ScreenAdapterConfig config{};
    config.designWidth = 1280.0f;
    config.designHeight = 720.0f;
    config.scaleMode = camera::ScaleMode::Expand;
    config.safePolicy = camera::SafeAreaPolicy::Ignore;
    config.maxDpr = 2.0f;
    config.renderScale = 1.0f;
    camera::NormalizedViewport viewport{};
    auto configured = p.adapter.Configure(config, viewport);
    if (!configured) {
        printf("WEB03 adapter_configure_error code=%d\n", static_cast<int>(configured.Code()));
        p.device.Reset();
        return configured.GetError();
    }
    p.adapterConfigured = true;
    if (!p.ConfigureSim(60, 42)) {
        p.device.Reset();
        return Error{ErrorCode::InternalError, StringView("WebShell"), StringView("simulation init failed"), 0};
    }
    p.ready = true;
    if (CommitSurface(logicalWidth, logicalHeight, dpr) == 0) {
        p.ready = false;
        p.adapterConfigured = false;
        p.timeline.Reset();
        p.world.Reset();
        p.device.Reset();
        return Error{ErrorCode::InvalidArgument, StringView("WebShell"), StringView("surface metrics rejected"), 0};
    }
    return Result<void>::Success();
}

void WebShell::Shutdown() noexcept {
    if (!m_impl) {
        return;
    }
    m_impl->ready = false;
    m_impl->adapterConfigured = false;
    m_impl->clockStarted = false;
    m_impl->nextFirstFrameAttempt = 0;
    m_impl->ReleaseAllInputsInternal();
    m_impl->lifecycle = pal::LifecycleCoordinator{};
    m_impl->timeline.Reset();
    m_impl->world.Reset();
    m_impl->device.Reset();
    m_impl->pixelBuffer.Reset();
    m_impl->ReleaseRetained();
}

bool WebShell::Ready() const noexcept {
    return m_impl && m_impl->ready;
}

void WebShell::SetVisible(bool visible) noexcept {
    if (!m_impl) {
        return;
    }
    m_impl->ApplySuspendReason(pal::SuspendReason::Hidden, !visible);
}

void WebShell::SetSuspendReason(uint32_t reasonBit, bool active) noexcept {
    if (!m_impl || !IsSingleSuspendReason(reasonBit)) {
        return;
    }
    const pal::SuspendReason reason = static_cast<pal::SuspendReason>(reasonBit);
    if (reason == pal::SuspendReason::DeviceLost) {
        if (active) {
            m_impl->HandleContextLost();
        } else {
            (void)m_impl->HandleContextRestored();
        }
        return;
    }
    m_impl->ApplySuspendReason(reason, active);
}

void WebShell::SetManualPaused(bool paused) noexcept {
    if (!m_impl) {
        return;
    }
    const pal::LifecycleTransition transition = m_impl->lifecycle.SetManualPaused(paused);
    if (transition.manualPauseChanged) {
        m_impl->clockStarted = false;
    }
}

uint32_t WebShell::ActiveSuspendReasons() const noexcept {
    return m_impl ? m_impl->lifecycle.ActiveReasons() : 0u;
}
bool WebShell::IsHostBlocked() const noexcept {
    return m_impl ? m_impl->lifecycle.HostBlocked() : true;
}
bool WebShell::IsManualPaused() const noexcept {
    return m_impl && m_impl->lifecycle.ManualPaused();
}
bool WebShell::IsPaused() const noexcept {
    return m_impl ? m_impl->lifecycle.Paused() : true;
}
bool WebShell::IsAwaitingFirstFrame() const noexcept {
    return m_impl && m_impl->lifecycle.IsAwaitingFirstFrame();
}
bool WebShell::CanAcceptInput() const noexcept {
    return m_impl && m_impl->ready && m_impl->lifecycle.CanAcceptUiInput();
}
uint64_t WebShell::DeviceGeneration() const noexcept {
    return m_impl ? m_impl->lifecycle.DeviceGeneration() : 0u;
}
void WebShell::OnContextLost() noexcept {
    if (m_impl) {
        m_impl->HandleContextLost();
    }
}
bool WebShell::OnContextRestored() noexcept {
    return m_impl && m_impl->HandleContextRestored();
}
bool WebShell::RedrawAndConfirmFirstFrame() noexcept {
    return m_impl && m_impl->PerformFirstFrameRedraw();
}

void WebShell::Tick(double nowMs, bool visible) noexcept {
    if (m_impl) {
        m_impl->TickWeb(nowMs, visible);
    }
}

void WebShell::ConfigureSimulation(uint32_t hz, uint64_t seed) noexcept {
    if (m_impl) {
        (void)m_impl->ConfigureSim(hz, seed);
    }
}

bool WebShell::ScheduleInput(uint64_t targetTick, int32_t amount) noexcept {
    return m_impl && m_impl->ScheduleSimInput(targetTick, amount);
}

void WebShell::RunDeterministicWeb01Tests() noexcept {
    if (m_impl) {
        m_impl->RunWeb01Tests();
    }
}

uint64_t WebShell::SimulationTick() const noexcept {
    if (!m_impl || !m_impl->timeline) {
        return 0;
    }
    return m_impl->timeline->State().tick;
}
int32_t WebShell::SimulationTotal() const noexcept {
    if (!m_impl || !m_impl->timeline) {
        return 0;
    }
    return m_impl->timeline->State().total;
}
double WebShell::SimulationDropped() const noexcept {
    if (!m_impl || !m_impl->timeline) {
        return 0.0;
    }
    return m_impl->timeline->Dropped();
}
double WebShell::LastDeltaSeconds() const noexcept {
    return m_impl ? m_impl->lastDeltaSeconds : 0.0;
}
uint32_t WebShell::RenderCalls() const noexcept {
    return m_impl ? m_impl->renderCalls : 0;
}
uint64_t WebShell::TickCalls() const noexcept {
    return m_impl ? m_impl->tickCalls : 0;
}

bool WebShell::CapturePixel() noexcept {
    if (!m_impl || !m_impl->ready || !m_impl->device) {
        return false;
    }
    Impl& p = *m_impl;
    if (p.device->IsContextLost() || !p.lifecycle.CanAcquireSurface()) {
        return false;
    }
    const WebGL2ContextInfo& info = p.device->GetContextInfo();
    const uint32_t w = info.drawingBufferWidth;
    const uint32_t h = info.drawingBufferHeight;
    if (w == 0 || h == 0) {
        return false;
    }
    // Overflow-safe byte count check for wasm32 (32-bit size_t).
    constexpr size_t kMaxPixels = SIZE_MAX / 4u;
    if (static_cast<size_t>(w) > kMaxPixels || static_cast<size_t>(h) > (kMaxPixels / static_cast<size_t>(w))) {
        return false;
    }
    const size_t required = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
    if (p.pixelBuffer.Capacity() < required && !p.pixelBuffer.Reserve(required)) {
        return false;
    }
    if (p.pixelBuffer.Data() == nullptr) {
        return false;
    }
    // When preserveDrawingBuffer is false (Shipping-aligned default), refresh the
    // Default FBO 0 color buffer immediately before on-demand diagnostic readback
    // without touching renderCalls or invoking readback in the rAF loop.
    if (!p.preserveDrawingBuffer) {
        auto cleared = p.device->ClearDefaultFramebuffer(ColorF{0.12f, 0.34f, 0.56f, 1.0f}, 1.0f);
        if (!cleared) {
            printf("WEB01 pixel_clear_error code=%d\n", static_cast<int>(cleared.Code()));
            return false;
        }
    }
    auto read = p.device->ReadDefaultFramebufferRGBA8TopLeft(Span<uint8_t>(p.pixelBuffer.Data(), required));
    if (!read) {
        printf("WEB01 pixel_read_error code=%d\n", static_cast<int>(read.Code()));
        return false;
    }
    p.lastPixel[0] = p.pixelBuffer.Data()[0];
    p.lastPixel[1] = p.pixelBuffer.Data()[1];
    p.lastPixel[2] = p.pixelBuffer.Data()[2];
    p.lastPixel[3] = p.pixelBuffer.Data()[3];
    printf("WEB01 pixel rgba=(%u,%u,%u,%u) size=%ux%u\n", static_cast<unsigned>(p.lastPixel[0]),
           static_cast<unsigned>(p.lastPixel[1]), static_cast<unsigned>(p.lastPixel[2]),
           static_cast<unsigned>(p.lastPixel[3]), w, h);
    return true;
}

const uint8_t* WebShell::LastPixel() const noexcept {
    return m_impl ? m_impl->lastPixel : nullptr;
}

int32_t WebShell::BridgeBegin(uint32_t capacity) noexcept {
    return m_impl ? m_impl->BeginBridge(capacity) : ErrorStatus(ErrorCode::InvalidState);
}
int32_t WebShell::BridgeGrow(uint32_t bytes) noexcept {
    return m_impl ? m_impl->GrowBridge(bytes) : ErrorStatus(ErrorCode::InvalidState);
}
int32_t WebShell::BridgeCommit(int32_t ticket, uint32_t length) noexcept {
    return m_impl ? m_impl->CommitBridge(ticket, length) : ErrorStatus(ErrorCode::InvalidState);
}
int32_t WebShell::BridgeRelease(int32_t ticket) noexcept {
    return m_impl ? m_impl->ReleaseBridge(ticket) : ErrorStatus(ErrorCode::InvalidState);
}
uint32_t WebShell::BridgeNewSession() noexcept {
    return m_impl ? m_impl->NewBridgeSession() : 0;
}
int32_t WebShell::BridgeReentrant(int32_t ticket, uint32_t length) noexcept {
    if (!m_impl) {
        return ErrorStatus(ErrorCode::InvalidState);
    }
    Impl::BridgeTicket* entry = m_impl->FindTicket(ticket);
    if (!entry) {
        return ErrorStatus(ErrorCode::InvalidHandle);
    }
    if (entry->state != Impl::TicketState::Pending || entry->session != m_impl->currentSession) {
        return ErrorStatus(ErrorCode::StaleLease);
    }
    if (length > entry->capacity) {
        return ErrorStatus(ErrorCode::InvalidArgument);
    }
    const uint32_t offset = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(entry->staging));
    NovaCallReentrantCallback(offset, length);
    const int32_t committed = m_impl->CommitBridge(ticket, length);
    printf("WEB02 reentrant ticket=%d offset=%u length=%u commit=%d\n", ticket, offset, length, committed);
    return committed;
}

uint32_t WebShell::BridgeTicketOffset(int32_t ticket) const noexcept {
    if (!m_impl) {
        return 0;
    }
    const Impl::BridgeTicket* entry = m_impl->FindTicket(ticket);
    if (!entry || entry->state != Impl::TicketState::Pending || entry->staging == nullptr) {
        return 0;
    }
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(entry->staging));
}
uint32_t WebShell::BridgeTicketCapacity(int32_t ticket) const noexcept {
    if (!m_impl) {
        return 0;
    }
    const Impl::BridgeTicket* entry = m_impl->FindTicket(ticket);
    return entry && entry->state == Impl::TicketState::Pending ? entry->capacity : 0;
}
uint32_t WebShell::BridgeSession() const noexcept {
    return m_impl ? static_cast<uint32_t>(m_impl->currentSession) : 0;
}
uint32_t WebShell::BridgeResultSize() const noexcept {
    return m_impl ? m_impl->resultSize : 0;
}
uint32_t WebShell::BridgeResultDigest() const noexcept {
    return m_impl ? m_impl->resultDigest : 0;
}
int32_t WebShell::BridgeResultByte(uint32_t index) const noexcept {
    if (!m_impl || !m_impl->result || index >= m_impl->resultSize) {
        return -1;
    }
    return static_cast<int32_t>(m_impl->result[index]);
}
uint64_t WebShell::BridgeStaleRejects() const noexcept {
    return m_impl ? m_impl->bridgeStaleRejects : 0;
}
uint64_t WebShell::BridgeStagingFrees() const noexcept {
    return m_impl ? m_impl->stagingFrees : 0;
}
uint64_t WebShell::BridgeSafeReleases() const noexcept {
    return m_impl ? m_impl->safeReleases : 0;
}
void WebShell::BridgeReleaseRetained() noexcept {
    if (m_impl) {
        m_impl->ReleaseRetained();
    }
}

uint64_t WebShell::CommitSurface(uint32_t logicalWidth, uint32_t logicalHeight, float dpr) noexcept {
    return CommitSurfaceWithSafeArea(logicalWidth, logicalHeight, dpr, 0.0f, 0.0f, 0.0f, 0.0f);
}

uint64_t WebShell::CommitSurfaceWithSafeArea(uint32_t logicalWidth, uint32_t logicalHeight, float dpr, float safeTop,
                                             float safeBottom, float safeLeft, float safeRight) noexcept {
    if (!m_impl || !m_impl->adapterConfigured) {
        return 0;
    }
    Impl& p = *m_impl;
    if (logicalWidth == 0 || logicalHeight == 0) {
        if (p.ready) {
            p.ApplySuspendReason(pal::SuspendReason::SurfaceLost, true);
        }
        return 0;
    }
    if (logicalWidth > kMaxSurfaceDimension || logicalHeight > kMaxSurfaceDimension || !IsFiniteFloat(dpr) ||
        !(dpr > 0.0f) || dpr > kMaxSurfaceDpr || !IsFiniteFloat(safeTop) || !IsFiniteFloat(safeBottom) ||
        !IsFiniteFloat(safeLeft) || !IsFiniteFloat(safeRight) || safeTop < 0.0f || safeBottom < 0.0f ||
        safeLeft < 0.0f || safeRight < 0.0f) {
        return 0;
    }
    const uint64_t oldRevision = p.surfaceRevision;
    camera::SurfaceMetrics metrics{};
    metrics.revision = 0;
    metrics.logicalWidth = logicalWidth;
    metrics.logicalHeight = logicalHeight;
    metrics.physicalWidth = static_cast<uint32_t>(static_cast<float>(logicalWidth) * dpr + 0.5f);
    metrics.physicalHeight = static_cast<uint32_t>(static_cast<float>(logicalHeight) * dpr + 0.5f);
    metrics.rawDpr = dpr;
    metrics.safeArea = camera::SafeAreaInsets{safeTop, safeBottom, safeLeft, safeRight};
    metrics.occlusionCount = 0;
    auto committed = p.adapter.CommitMetrics(metrics);
    if (!committed) {
        printf("WEB03 surface_commit_error code=%d\n", static_cast<int>(committed.Code()));
        return 0;
    }
    p.surfaceRevision = p.adapter.MetricsRevision();
    p.logicalWidth = logicalWidth;
    p.logicalHeight = logicalHeight;
    p.physicalWidth = metrics.physicalWidth;
    p.physicalHeight = metrics.physicalHeight;
    p.dpr = dpr;
    p.safeArea = metrics.safeArea;
    const camera::ScreenLayout& layout = p.adapter.Layout();
    const bool hadActivePointer = (p.activePointerId != 0) || (p.activeTouchCount > 0u);
    (void)p.lifecycle.OnSurfaceChanged(&p.inputBridge);
    if (p.lifecycle.HasReason(pal::SuspendReason::SurfaceLost)) {
        p.ApplySuspendReason(pal::SuspendReason::SurfaceLost, false);
    }
    if (p.device && !p.device->IsContextLost()) {
        p.device->InvalidateStateCache();
    }
    if (hadActivePointer) {
        printf("WEB03 midpress_cancel old_rev=%llu new_rev=%llu capture_cleared=%llu\n",
               static_cast<unsigned long long>(oldRevision), static_cast<unsigned long long>(p.surfaceRevision),
               static_cast<unsigned long long>(p.captureCleared));
    }
    printf("WEB03 surface rev=%llu logical=%ux%u physical=%ux%u dpr=%.1f framebuffer=%ux%u scale=%.6f\n",
           static_cast<unsigned long long>(p.surfaceRevision), logicalWidth, logicalHeight, metrics.physicalWidth,
           metrics.physicalHeight, static_cast<double>(dpr), layout.framebufferSize.width,
           layout.framebufferSize.height, static_cast<double>(layout.scaleFactor));
    return p.surfaceRevision;
}

int32_t WebShell::PointerDown(double cssX, double cssY, int32_t pointerId, uint64_t revision) noexcept {
    if (!m_impl) {
        return ErrorStatus(ErrorCode::InvalidState);
    }
    if (!IsFiniteDouble(cssX) || !IsFiniteDouble(cssY)) {
        return ErrorStatus(ErrorCode::InvalidArgument);
    }
    Impl& p = *m_impl;
    ++p.pointerEvents;
    if (revision != p.surfaceRevision) {
        ++p.staleRejects;
        printf("WEB03 pointer_down stale event_rev=%llu current_rev=%llu rejected=%llu\n",
               static_cast<unsigned long long>(revision), static_cast<unsigned long long>(p.surfaceRevision),
               static_cast<unsigned long long>(p.staleRejects));
        return ErrorStatus(ErrorCode::StaleLease);
    }
    if (!p.adapterConfigured) {
        return ErrorStatus(ErrorCode::InvalidState);
    }
    if (!p.lifecycle.CanAcceptUiInput()) {
        return 0;
    }
    camera::HostToDesignResult mapped =
        p.adapter.HostToDesign(Vec2(static_cast<float>(cssX), static_cast<float>(cssY)));
    if (!mapped.IsInside()) {
        printf("WEB03 pointer_down outside pointer=%d\n", pointerId);
        return 0;
    }
    p.activePointerId = pointerId;
    p.pressRevision = revision;
    p.lastDesignX = static_cast<double>(mapped.designPos.x);
    p.lastDesignY = static_cast<double>(mapped.designPos.y);
    printf("WEB03 pointer_down rev=%llu pointer=%d css=(%.1f,%.1f) design=(%.3f,%.3f)\n",
           static_cast<unsigned long long>(revision), pointerId, cssX, cssY, p.lastDesignX, p.lastDesignY);
    return 1;
}

int32_t WebShell::PointerMove(double cssX, double cssY, int32_t pointerId, uint64_t revision) noexcept {
    if (!m_impl) {
        return ErrorStatus(ErrorCode::InvalidState);
    }
    if (!IsFiniteDouble(cssX) || !IsFiniteDouble(cssY)) {
        return ErrorStatus(ErrorCode::InvalidArgument);
    }
    Impl& p = *m_impl;
    ++p.pointerEvents;
    if (revision != p.surfaceRevision) {
        ++p.staleRejects;
        printf("WEB03 pointer_move stale event_rev=%llu current_rev=%llu rejected=%llu\n",
               static_cast<unsigned long long>(revision), static_cast<unsigned long long>(p.surfaceRevision),
               static_cast<unsigned long long>(p.staleRejects));
        return ErrorStatus(ErrorCode::StaleLease);
    }
    if (p.activePointerId == 0 || p.activePointerId != pointerId) {
        return 0;
    }
    camera::HostToDesignResult mapped =
        p.adapter.HostToDesign(Vec2(static_cast<float>(cssX), static_cast<float>(cssY)));
    if (mapped.IsInside()) {
        p.lastDesignX = static_cast<double>(mapped.designPos.x);
        p.lastDesignY = static_cast<double>(mapped.designPos.y);
    }
    return mapped.IsInside() ? 1 : 0;
}

int32_t WebShell::PointerUp(double cssX, double cssY, int32_t pointerId, uint64_t revision) noexcept {
    if (!m_impl) {
        return ErrorStatus(ErrorCode::InvalidState);
    }
    if (!IsFiniteDouble(cssX) || !IsFiniteDouble(cssY)) {
        return ErrorStatus(ErrorCode::InvalidArgument);
    }
    Impl& p = *m_impl;
    ++p.pointerEvents;
    if (revision != p.surfaceRevision) {
        ++p.staleRejects;
        printf("WEB03 pointer_up stale event_rev=%llu current_rev=%llu rejected=%llu\n",
               static_cast<unsigned long long>(revision), static_cast<unsigned long long>(p.surfaceRevision),
               static_cast<unsigned long long>(p.staleRejects));
        return ErrorStatus(ErrorCode::StaleLease);
    }
    if (p.activePointerId == 0 || p.activePointerId != pointerId) {
        return 0;
    }
    camera::HostToDesignResult mapped =
        p.adapter.HostToDesign(Vec2(static_cast<float>(cssX), static_cast<float>(cssY)));
    bool click = mapped.IsInside() && revision == p.pressRevision;
    if (click) {
        ++p.acceptedClicks;
    }
    p.activePointerId = 0;
    p.pressRevision = 0;
    printf("WEB03 pointer_up rev=%llu pointer=%d click=%d clicks=%llu\n", static_cast<unsigned long long>(revision),
           pointerId, click ? 1 : 0, static_cast<unsigned long long>(p.acceptedClicks));
    return click ? 1 : 0;
}

int32_t WebShell::PointerCancel(int32_t pointerId, uint64_t revision) noexcept {
    if (!m_impl) {
        return ErrorStatus(ErrorCode::InvalidState);
    }
    Impl& p = *m_impl;
    ++p.pointerEvents;
    if (revision != p.surfaceRevision) {
        ++p.staleRejects;
        return ErrorStatus(ErrorCode::StaleLease);
    }
    bool cleared = false;
    if (p.activePointerId != 0 && p.activePointerId == pointerId) {
        p.activePointerId = 0;
        p.pressRevision = 0;
        cleared = true;
    }
    if (Impl::TouchContact* contact = p.FindTouch(pointerId)) {
        *contact = Impl::TouchContact{};
        if (p.activeTouchCount > 0u) {
            --p.activeTouchCount;
        }
        cleared = true;
    }
    if (cleared) {
        ++p.captureCleared;
        printf("WEB03 pointer_cancel pointer=%d count=%llu\n", pointerId,
               static_cast<unsigned long long>(p.captureCleared));
        return 1;
    }
    return 0;
}

void WebShell::CancelCapture() noexcept {
    if (!m_impl) {
        return;
    }
    Impl& p = *m_impl;
    bool cleared = false;
    if (p.activePointerId != 0) {
        p.activePointerId = 0;
        p.pressRevision = 0;
        cleared = true;
    }
    for (uint32_t i = 0; i < kMaxActiveTouches; ++i) {
        if (p.touches[i].active) {
            p.touches[i] = Impl::TouchContact{};
            cleared = true;
        }
    }
    p.activeTouchCount = 0u;
    if (cleared) {
        ++p.captureCleared;
        printf("WEB03 capture_cancelled count=%llu\n", static_cast<unsigned long long>(p.captureCleared));
    }
}

uint32_t WebShell::KeyCodeFromW3c(StringView w3cCode) noexcept {
    return input::ControlCodeFromW3cCode(w3cCode);
}

int32_t WebShell::KeyDown(uint32_t keyCode, bool repeat, uint8_t modifiers) noexcept {
    if (!m_impl) {
        return ErrorStatus(ErrorCode::InvalidState);
    }
    if (keyCode == 0u) {
        return ErrorStatus(ErrorCode::InvalidArgument);
    }
    Impl& p = *m_impl;
    ++p.keyEvents;
    if (!p.lifecycle.CanAcceptUiInput()) {
        return 0;
    }
    p.activeModifiers = static_cast<uint8_t>((modifiers & input::kModAll) | input::ModifierBitForCode(keyCode));
    const int32_t existing = p.FindHeldKey(keyCode);
    if (existing >= 0) {
        (void)repeat;
        return 1;
    }
    if (p.heldKeyCount >= kMaxHeldKeys) {
        return ErrorStatus(ErrorCode::OutOfCapacity);
    }
    p.heldKeys[p.heldKeyCount++] = keyCode;
    return 1;
}

int32_t WebShell::KeyUp(uint32_t keyCode, uint8_t modifiers) noexcept {
    if (!m_impl) {
        return ErrorStatus(ErrorCode::InvalidState);
    }
    if (keyCode == 0u) {
        return ErrorStatus(ErrorCode::InvalidArgument);
    }
    Impl& p = *m_impl;
    ++p.keyEvents;
    const int32_t existing = p.FindHeldKey(keyCode);
    if (existing >= 0) {
        const uint32_t idx = static_cast<uint32_t>(existing);
        p.heldKeys[idx] = p.heldKeys[p.heldKeyCount - 1u];
        p.heldKeys[p.heldKeyCount - 1u] = 0u;
        --p.heldKeyCount;
    }
    const uint8_t clearedBit = input::ModifierBitForCode(keyCode);
    uint8_t retainedModBits = 0u;
    for (uint32_t i = 0; i < p.heldKeyCount; ++i) {
        retainedModBits |= input::ModifierBitForCode(p.heldKeys[i]);
    }
    p.activeModifiers = static_cast<uint8_t>(
        ((modifiers & input::kModAll) & static_cast<uint8_t>(~clearedBit)) | retainedModBits);
    return existing >= 0 ? 1 : 0;
}

int32_t WebShell::Wheel(double deltaX, double deltaY, double cssX, double cssY, uint8_t modifiers,
                        uint64_t revision) noexcept {
    if (!m_impl) {
        return ErrorStatus(ErrorCode::InvalidState);
    }
    if (!IsFiniteDouble(deltaX) || !IsFiniteDouble(deltaY) || !IsFiniteDouble(cssX) || !IsFiniteDouble(cssY)) {
        return ErrorStatus(ErrorCode::InvalidArgument);
    }
    Impl& p = *m_impl;
    if (revision != p.surfaceRevision) {
        ++p.staleRejects;
        return ErrorStatus(ErrorCode::StaleLease);
    }
    if (!p.adapterConfigured) {
        return ErrorStatus(ErrorCode::InvalidState);
    }
    if (!p.lifecycle.CanAcceptUiInput()) {
        return 0;
    }
    const camera::HostToDesignResult mapped =
        p.adapter.HostToDesign(Vec2(static_cast<float>(cssX), static_cast<float>(cssY)));
    if (mapped.IsInside()) {
        p.lastDesignX = static_cast<double>(mapped.designPos.x);
        p.lastDesignY = static_cast<double>(mapped.designPos.y);
    }
    p.activeModifiers = static_cast<uint8_t>(modifiers & input::kModAll);
    p.lastWheelDeltaX = deltaX;
    p.lastWheelDeltaY = deltaY;
    ++p.wheelEvents;
    return 1;
}

int32_t WebShell::TouchDown(int32_t touchId, double cssX, double cssY, uint64_t revision) noexcept {
    if (!m_impl) {
        return ErrorStatus(ErrorCode::InvalidState);
    }
    if (!IsFiniteDouble(cssX) || !IsFiniteDouble(cssY)) {
        return ErrorStatus(ErrorCode::InvalidArgument);
    }
    Impl& p = *m_impl;
    ++p.touchEvents;
    if (revision != p.surfaceRevision) {
        ++p.staleRejects;
        return ErrorStatus(ErrorCode::StaleLease);
    }
    if (!p.adapterConfigured) {
        return ErrorStatus(ErrorCode::InvalidState);
    }
    if (!p.lifecycle.CanAcceptUiInput()) {
        return 0;
    }
    const camera::HostToDesignResult mapped =
        p.adapter.HostToDesign(Vec2(static_cast<float>(cssX), static_cast<float>(cssY)));
    if (!mapped.IsInside()) {
        return 0;
    }
    Impl::TouchContact* slot = p.FindTouch(touchId);
    const bool isNew = (slot == nullptr);
    if (isNew) {
        for (uint32_t i = 0; i < kMaxActiveTouches; ++i) {
            if (!p.touches[i].active) {
                slot = &p.touches[i];
                break;
            }
        }
        if (slot == nullptr) {
            return ErrorStatus(ErrorCode::OutOfCapacity);
        }
        ++p.activeTouchCount;
    }
    slot->touchId = touchId;
    slot->pressRevision = revision;
    slot->designX = static_cast<double>(mapped.designPos.x);
    slot->designY = static_cast<double>(mapped.designPos.y);
    slot->active = true;
    p.lastDesignX = slot->designX;
    p.lastDesignY = slot->designY;
    return 1;
}

int32_t WebShell::TouchMove(int32_t touchId, double cssX, double cssY, uint64_t revision) noexcept {
    if (!m_impl) {
        return ErrorStatus(ErrorCode::InvalidState);
    }
    if (!IsFiniteDouble(cssX) || !IsFiniteDouble(cssY)) {
        return ErrorStatus(ErrorCode::InvalidArgument);
    }
    Impl& p = *m_impl;
    ++p.touchEvents;
    if (revision != p.surfaceRevision) {
        ++p.staleRejects;
        return ErrorStatus(ErrorCode::StaleLease);
    }
    Impl::TouchContact* slot = p.FindTouch(touchId);
    if (slot == nullptr) {
        return 0;
    }
    const camera::HostToDesignResult mapped =
        p.adapter.HostToDesign(Vec2(static_cast<float>(cssX), static_cast<float>(cssY)));
    if (mapped.IsInside()) {
        slot->designX = static_cast<double>(mapped.designPos.x);
        slot->designY = static_cast<double>(mapped.designPos.y);
        p.lastDesignX = slot->designX;
        p.lastDesignY = slot->designY;
    }
    return mapped.IsInside() ? 1 : 0;
}

int32_t WebShell::TouchUp(int32_t touchId, double cssX, double cssY, uint64_t revision) noexcept {
    if (!m_impl) {
        return ErrorStatus(ErrorCode::InvalidState);
    }
    if (!IsFiniteDouble(cssX) || !IsFiniteDouble(cssY)) {
        return ErrorStatus(ErrorCode::InvalidArgument);
    }
    Impl& p = *m_impl;
    ++p.touchEvents;
    if (revision != p.surfaceRevision) {
        ++p.staleRejects;
        return ErrorStatus(ErrorCode::StaleLease);
    }
    Impl::TouchContact* slot = p.FindTouch(touchId);
    if (slot == nullptr) {
        return 0;
    }
    const camera::HostToDesignResult mapped =
        p.adapter.HostToDesign(Vec2(static_cast<float>(cssX), static_cast<float>(cssY)));
    const bool click = mapped.IsInside() && revision == slot->pressRevision;
    if (click) {
        ++p.acceptedClicks;
    }
    *slot = Impl::TouchContact{};
    if (p.activeTouchCount > 0u) {
        --p.activeTouchCount;
    }
    return click ? 1 : 0;
}

int32_t WebShell::TouchCancel(int32_t touchId, uint64_t revision) noexcept {
    if (!m_impl) {
        return ErrorStatus(ErrorCode::InvalidState);
    }
    Impl& p = *m_impl;
    ++p.touchEvents;
    if (revision != p.surfaceRevision) {
        ++p.staleRejects;
        return ErrorStatus(ErrorCode::StaleLease);
    }
    Impl::TouchContact* slot = p.FindTouch(touchId);
    if (slot == nullptr) {
        return 0;
    }
    *slot = Impl::TouchContact{};
    if (p.activeTouchCount > 0u) {
        --p.activeTouchCount;
    }
    ++p.captureCleared;
    return 1;
}

void WebShell::ReleaseAllInputs() noexcept {
    if (m_impl) {
        m_impl->ReleaseAllInputsInternal();
    }
}

bool WebShell::IsKeyHeld(uint32_t keyCode) const noexcept {
    return m_impl && keyCode != 0u && m_impl->FindHeldKey(keyCode) >= 0;
}
uint32_t WebShell::HeldKeyCount() const noexcept {
    return m_impl ? m_impl->heldKeyCount : 0u;
}
uint8_t WebShell::ActiveModifiers() const noexcept {
    return m_impl ? m_impl->activeModifiers : input::kModNone;
}
uint64_t WebShell::KeyEvents() const noexcept {
    return m_impl ? m_impl->keyEvents : 0u;
}
uint64_t WebShell::KeyReleasesOnSuspend() const noexcept {
    return m_impl ? m_impl->keyReleasesOnSuspend : 0u;
}
uint64_t WebShell::WheelEvents() const noexcept {
    return m_impl ? m_impl->wheelEvents : 0u;
}
double WebShell::LastWheelDeltaX() const noexcept {
    return m_impl ? m_impl->lastWheelDeltaX : 0.0;
}
double WebShell::LastWheelDeltaY() const noexcept {
    return m_impl ? m_impl->lastWheelDeltaY : 0.0;
}
uint32_t WebShell::ActiveTouchCount() const noexcept {
    return m_impl ? m_impl->activeTouchCount : 0u;
}
bool WebShell::IsTouchActive(int32_t touchId) const noexcept {
    return m_impl && m_impl->FindTouch(touchId) != nullptr;
}
double WebShell::TouchDesignX(int32_t touchId) const noexcept {
    if (!m_impl) {
        return 0.0;
    }
    const Impl::TouchContact* slot = m_impl->FindTouch(touchId);
    return slot ? slot->designX : 0.0;
}
double WebShell::TouchDesignY(int32_t touchId) const noexcept {
    if (!m_impl) {
        return 0.0;
    }
    const Impl::TouchContact* slot = m_impl->FindTouch(touchId);
    return slot ? slot->designY : 0.0;
}
uint64_t WebShell::TouchEvents() const noexcept {
    return m_impl ? m_impl->touchEvents : 0u;
}

uint64_t WebShell::SurfaceRevision() const noexcept {
    return m_impl ? m_impl->surfaceRevision : 0;
}
double WebShell::LastDesignX() const noexcept {
    return m_impl ? m_impl->lastDesignX : 0.0;
}
double WebShell::LastDesignY() const noexcept {
    return m_impl ? m_impl->lastDesignY : 0.0;
}
int32_t WebShell::ActivePointerId() const noexcept {
    return m_impl ? m_impl->activePointerId : 0;
}
uint64_t WebShell::CaptureCleared() const noexcept {
    return m_impl ? m_impl->captureCleared : 0;
}
uint64_t WebShell::StaleRejects() const noexcept {
    return m_impl ? m_impl->staleRejects : 0;
}
uint64_t WebShell::AcceptedClicks() const noexcept {
    return m_impl ? m_impl->acceptedClicks : 0;
}
uint32_t WebShell::LogicalWidth() const noexcept {
    return m_impl ? m_impl->logicalWidth : 0;
}
uint32_t WebShell::LogicalHeight() const noexcept {
    return m_impl ? m_impl->logicalHeight : 0;
}
uint32_t WebShell::PhysicalWidth() const noexcept {
    return m_impl ? m_impl->physicalWidth : 0;
}
uint32_t WebShell::PhysicalHeight() const noexcept {
    return m_impl ? m_impl->physicalHeight : 0;
}

} // namespace nova::shell

// ---------------------------------------------------------------------------
// Emscripten C ABI exports (module._nova_web_*)
// ---------------------------------------------------------------------------
static nova::shell::WebShell g_webShell;

extern "C" {

EMSCRIPTEN_KEEPALIVE int nova_web_shell_init(int logicalWidth, int logicalHeight, double dpr) {
    if (logicalWidth <= 0 || logicalHeight <= 0 || isfinite(dpr) == 0 || !(dpr > 0.0)) {
        return nova::shell::WebShell::StatusFromError(nova::ErrorCode::InvalidArgument);
    }
    auto result = g_webShell.Initialize(nova::StringView("#nova-canvas"), static_cast<uint32_t>(logicalWidth),
                                        static_cast<uint32_t>(logicalHeight), static_cast<float>(dpr));
    return result.IsOk() ? 0 : -static_cast<int>(result.Code());
}

EMSCRIPTEN_KEEPALIVE void nova_web_shell_shutdown() {
    g_webShell.Shutdown();
}

EMSCRIPTEN_KEEPALIVE void nova_web_shell_tick(double nowMs, int visible) {
    g_webShell.Tick(nowMs, visible != 0);
}

EMSCRIPTEN_KEEPALIVE void nova_web_shell_set_visible(int visible) {
    g_webShell.SetVisible(visible != 0);
}

EMSCRIPTEN_KEEPALIVE void nova_web_shell_set_suspend_reason(int reasonBit, int active) {
    if (reasonBit <= 0) {
        return;
    }
    g_webShell.SetSuspendReason(static_cast<uint32_t>(reasonBit), active != 0);
}

EMSCRIPTEN_KEEPALIVE void nova_web_shell_set_manual_paused(int paused) {
    g_webShell.SetManualPaused(paused != 0);
}

EMSCRIPTEN_KEEPALIVE int nova_web_shell_active_suspend_reasons() {
    return static_cast<int>(g_webShell.ActiveSuspendReasons());
}

EMSCRIPTEN_KEEPALIVE int nova_web_shell_is_host_blocked() {
    return g_webShell.IsHostBlocked() ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE int nova_web_shell_is_manual_paused() {
    return g_webShell.IsManualPaused() ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE int nova_web_shell_is_paused() {
    return g_webShell.IsPaused() ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE int nova_web_shell_is_awaiting_first_frame() {
    return g_webShell.IsAwaitingFirstFrame() ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE int nova_web_shell_can_accept_input() {
    return g_webShell.CanAcceptInput() ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE double nova_web_shell_device_generation() {
    return static_cast<double>(g_webShell.DeviceGeneration());
}

EMSCRIPTEN_KEEPALIVE void nova_web_shell_on_context_lost() {
    g_webShell.OnContextLost();
}

EMSCRIPTEN_KEEPALIVE int nova_web_shell_on_context_restored() {
    return g_webShell.OnContextRestored() ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE int nova_web_shell_redraw_first_frame() {
    return g_webShell.RedrawAndConfirmFirstFrame() ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE int nova_web_shell_configure_sim(int hz, int seed) {
    if (hz <= 0 || seed < 0) {
        return nova::shell::WebShell::StatusFromError(nova::ErrorCode::InvalidArgument);
    }
    g_webShell.ConfigureSimulation(static_cast<uint32_t>(hz), static_cast<uint64_t>(seed));
    return g_webShell.Ready() ? 0 : -1;
}

EMSCRIPTEN_KEEPALIVE int nova_web_shell_schedule_input(int targetTick, int amount) {
    if (targetTick < 0) {
        return -1;
    }
    return g_webShell.ScheduleInput(static_cast<uint64_t>(targetTick), static_cast<int32_t>(amount)) ? 0 : -1;
}

EMSCRIPTEN_KEEPALIVE void nova_web_shell_run_web01_tests() {
    g_webShell.RunDeterministicWeb01Tests();
}

EMSCRIPTEN_KEEPALIVE int nova_web_shell_sim_tick() {
    return static_cast<int>(g_webShell.SimulationTick());
}
EMSCRIPTEN_KEEPALIVE int nova_web_shell_sim_total() {
    return g_webShell.SimulationTotal();
}
EMSCRIPTEN_KEEPALIVE double nova_web_shell_sim_dropped() {
    return g_webShell.SimulationDropped();
}
EMSCRIPTEN_KEEPALIVE double nova_web_shell_last_delta() {
    return g_webShell.LastDeltaSeconds();
}
EMSCRIPTEN_KEEPALIVE int nova_web_shell_render_calls() {
    return static_cast<int>(g_webShell.RenderCalls());
}
EMSCRIPTEN_KEEPALIVE double nova_web_shell_tick_calls() {
    return static_cast<double>(g_webShell.TickCalls());
}
EMSCRIPTEN_KEEPALIVE int nova_web_shell_capture_pixel() {
    return g_webShell.CapturePixel() ? 1 : 0;
}
EMSCRIPTEN_KEEPALIVE int nova_web_shell_pixel_r() {
    const uint8_t* pixel = g_webShell.LastPixel();
    return pixel ? pixel[0] : 0;
}
EMSCRIPTEN_KEEPALIVE int nova_web_shell_pixel_g() {
    const uint8_t* pixel = g_webShell.LastPixel();
    return pixel ? pixel[1] : 0;
}
EMSCRIPTEN_KEEPALIVE int nova_web_shell_pixel_b() {
    const uint8_t* pixel = g_webShell.LastPixel();
    return pixel ? pixel[2] : 0;
}
EMSCRIPTEN_KEEPALIVE int nova_web_shell_pixel_a() {
    const uint8_t* pixel = g_webShell.LastPixel();
    return pixel ? pixel[3] : 0;
}

EMSCRIPTEN_KEEPALIVE int nova_web_bridge_begin(int capacity) {
    if (capacity <= 0) {
        return nova::shell::WebShell::StatusFromError(nova::ErrorCode::InvalidArgument);
    }
    return g_webShell.BridgeBegin(static_cast<uint32_t>(capacity));
}
EMSCRIPTEN_KEEPALIVE int nova_web_bridge_grow(int bytes) {
    if (bytes <= 0) {
        return nova::shell::WebShell::StatusFromError(nova::ErrorCode::InvalidArgument);
    }
    return g_webShell.BridgeGrow(static_cast<uint32_t>(bytes));
}
EMSCRIPTEN_KEEPALIVE int nova_web_bridge_commit(int ticket, int length) {
    if (length < 0) {
        return nova::shell::WebShell::StatusFromError(nova::ErrorCode::InvalidArgument);
    }
    return g_webShell.BridgeCommit(ticket, static_cast<uint32_t>(length));
}
EMSCRIPTEN_KEEPALIVE int nova_web_bridge_release(int ticket) {
    return g_webShell.BridgeRelease(ticket);
}
EMSCRIPTEN_KEEPALIVE int nova_web_bridge_new_session() {
    return static_cast<int>(g_webShell.BridgeNewSession());
}
EMSCRIPTEN_KEEPALIVE int nova_web_bridge_reentrant(int ticket, int length) {
    if (length < 0) {
        return nova::shell::WebShell::StatusFromError(nova::ErrorCode::InvalidArgument);
    }
    return g_webShell.BridgeReentrant(ticket, static_cast<uint32_t>(length));
}
EMSCRIPTEN_KEEPALIVE int nova_web_bridge_ticket_offset(int ticket) {
    return static_cast<int>(g_webShell.BridgeTicketOffset(ticket));
}
EMSCRIPTEN_KEEPALIVE int nova_web_bridge_ticket_capacity(int ticket) {
    return static_cast<int>(g_webShell.BridgeTicketCapacity(ticket));
}
EMSCRIPTEN_KEEPALIVE int nova_web_bridge_session() {
    return static_cast<int>(g_webShell.BridgeSession());
}
EMSCRIPTEN_KEEPALIVE int nova_web_bridge_result_size() {
    return static_cast<int>(g_webShell.BridgeResultSize());
}
EMSCRIPTEN_KEEPALIVE double nova_web_bridge_result_digest() {
    return static_cast<double>(g_webShell.BridgeResultDigest());
}
EMSCRIPTEN_KEEPALIVE int nova_web_bridge_result_byte(int index) {
    if (index < 0) {
        return -1;
    }
    return g_webShell.BridgeResultByte(static_cast<uint32_t>(index));
}
EMSCRIPTEN_KEEPALIVE double nova_web_bridge_stale_rejects() {
    return static_cast<double>(g_webShell.BridgeStaleRejects());
}
EMSCRIPTEN_KEEPALIVE double nova_web_bridge_staging_frees() {
    return static_cast<double>(g_webShell.BridgeStagingFrees());
}
EMSCRIPTEN_KEEPALIVE double nova_web_bridge_safe_releases() {
    return static_cast<double>(g_webShell.BridgeSafeReleases());
}
EMSCRIPTEN_KEEPALIVE void nova_web_bridge_release_retained() {
    g_webShell.BridgeReleaseRetained();
}

EMSCRIPTEN_KEEPALIVE double nova_web_shell_configure_surface(int logicalWidth, int logicalHeight, double dpr) {
    if (logicalWidth < 0 || logicalHeight < 0 || isfinite(dpr) == 0 || !(dpr > 0.0)) {
        return 0.0;
    }
    return static_cast<double>(g_webShell.CommitSurface(
        static_cast<uint32_t>(logicalWidth), static_cast<uint32_t>(logicalHeight), static_cast<float>(dpr)));
}
EMSCRIPTEN_KEEPALIVE double nova_web_shell_configure_surface_safe(int logicalWidth, int logicalHeight, double dpr,
                                                                  double safeTop, double safeBottom, double safeLeft,
                                                                  double safeRight) {
    if (logicalWidth < 0 || logicalHeight < 0 || isfinite(dpr) == 0 || !(dpr > 0.0)) {
        return 0.0;
    }
    return static_cast<double>(g_webShell.CommitSurfaceWithSafeArea(
        static_cast<uint32_t>(logicalWidth), static_cast<uint32_t>(logicalHeight), static_cast<float>(dpr),
        static_cast<float>(safeTop), static_cast<float>(safeBottom), static_cast<float>(safeLeft),
        static_cast<float>(safeRight)));
}
EMSCRIPTEN_KEEPALIVE double nova_web_shell_surface_revision() {
    return static_cast<double>(g_webShell.SurfaceRevision());
}
EMSCRIPTEN_KEEPALIVE int nova_web_pointer_down(double cssX, double cssY, int pointerId, double revision) {
    uint64_t rev = 0;
    if (!nova::shell::ParseNonNegativeRevision(revision, rev)) {
        return nova::shell::WebShell::StatusFromError(nova::ErrorCode::StaleLease);
    }
    return g_webShell.PointerDown(cssX, cssY, pointerId, rev);
}
EMSCRIPTEN_KEEPALIVE int nova_web_pointer_move(double cssX, double cssY, int pointerId, double revision) {
    uint64_t rev = 0;
    if (!nova::shell::ParseNonNegativeRevision(revision, rev)) {
        return nova::shell::WebShell::StatusFromError(nova::ErrorCode::StaleLease);
    }
    return g_webShell.PointerMove(cssX, cssY, pointerId, rev);
}
EMSCRIPTEN_KEEPALIVE int nova_web_pointer_up(double cssX, double cssY, int pointerId, double revision) {
    uint64_t rev = 0;
    if (!nova::shell::ParseNonNegativeRevision(revision, rev)) {
        return nova::shell::WebShell::StatusFromError(nova::ErrorCode::StaleLease);
    }
    return g_webShell.PointerUp(cssX, cssY, pointerId, rev);
}
EMSCRIPTEN_KEEPALIVE int nova_web_pointer_cancel(int pointerId, double revision) {
    uint64_t rev = 0;
    if (!nova::shell::ParseNonNegativeRevision(revision, rev)) {
        return nova::shell::WebShell::StatusFromError(nova::ErrorCode::StaleLease);
    }
    return g_webShell.PointerCancel(pointerId, rev);
}
EMSCRIPTEN_KEEPALIVE void nova_web_pointer_cancel_capture() {
    g_webShell.CancelCapture();
}

EMSCRIPTEN_KEEPALIVE int nova_web_key_down(int keyCode, int repeat, int modifiers) {
    if (keyCode <= 0 || modifiers < 0) {
        return nova::shell::WebShell::StatusFromError(nova::ErrorCode::InvalidArgument);
    }
    return g_webShell.KeyDown(static_cast<uint32_t>(keyCode), repeat != 0,
                              static_cast<uint8_t>(static_cast<uint32_t>(modifiers) & 0xFFu));
}
EMSCRIPTEN_KEEPALIVE int nova_web_key_up(int keyCode, int modifiers) {
    if (keyCode <= 0 || modifiers < 0) {
        return nova::shell::WebShell::StatusFromError(nova::ErrorCode::InvalidArgument);
    }
    return g_webShell.KeyUp(static_cast<uint32_t>(keyCode),
                            static_cast<uint8_t>(static_cast<uint32_t>(modifiers) & 0xFFu));
}
EMSCRIPTEN_KEEPALIVE int nova_web_wheel(double deltaX, double deltaY, double cssX, double cssY, int modifiers,
                                        double revision) {
    uint64_t rev = 0;
    if (!nova::shell::ParseNonNegativeRevision(revision, rev)) {
        return nova::shell::WebShell::StatusFromError(nova::ErrorCode::StaleLease);
    }
    if (modifiers < 0) {
        return nova::shell::WebShell::StatusFromError(nova::ErrorCode::InvalidArgument);
    }
    return g_webShell.Wheel(deltaX, deltaY, cssX, cssY, static_cast<uint8_t>(static_cast<uint32_t>(modifiers) & 0xFFu),
                            rev);
}
EMSCRIPTEN_KEEPALIVE int nova_web_touch_down(int touchId, double cssX, double cssY, double revision) {
    uint64_t rev = 0;
    if (!nova::shell::ParseNonNegativeRevision(revision, rev)) {
        return nova::shell::WebShell::StatusFromError(nova::ErrorCode::StaleLease);
    }
    return g_webShell.TouchDown(touchId, cssX, cssY, rev);
}
EMSCRIPTEN_KEEPALIVE int nova_web_touch_move(int touchId, double cssX, double cssY, double revision) {
    uint64_t rev = 0;
    if (!nova::shell::ParseNonNegativeRevision(revision, rev)) {
        return nova::shell::WebShell::StatusFromError(nova::ErrorCode::StaleLease);
    }
    return g_webShell.TouchMove(touchId, cssX, cssY, rev);
}
EMSCRIPTEN_KEEPALIVE int nova_web_touch_up(int touchId, double cssX, double cssY, double revision) {
    uint64_t rev = 0;
    if (!nova::shell::ParseNonNegativeRevision(revision, rev)) {
        return nova::shell::WebShell::StatusFromError(nova::ErrorCode::StaleLease);
    }
    return g_webShell.TouchUp(touchId, cssX, cssY, rev);
}
EMSCRIPTEN_KEEPALIVE int nova_web_touch_cancel(int touchId, double revision) {
    uint64_t rev = 0;
    if (!nova::shell::ParseNonNegativeRevision(revision, rev)) {
        return nova::shell::WebShell::StatusFromError(nova::ErrorCode::StaleLease);
    }
    return g_webShell.TouchCancel(touchId, rev);
}
EMSCRIPTEN_KEEPALIVE void nova_web_input_release_all() {
    g_webShell.ReleaseAllInputs();
}
EMSCRIPTEN_KEEPALIVE int nova_web_key_is_held(int keyCode) {
    if (keyCode <= 0) {
        return 0;
    }
    return g_webShell.IsKeyHeld(static_cast<uint32_t>(keyCode)) ? 1 : 0;
}
EMSCRIPTEN_KEEPALIVE int nova_web_key_held_count() {
    return static_cast<int>(g_webShell.HeldKeyCount());
}
EMSCRIPTEN_KEEPALIVE int nova_web_active_modifiers() {
    return static_cast<int>(g_webShell.ActiveModifiers());
}
EMSCRIPTEN_KEEPALIVE double nova_web_key_events() {
    return static_cast<double>(g_webShell.KeyEvents());
}
EMSCRIPTEN_KEEPALIVE double nova_web_key_releases_on_suspend() {
    return static_cast<double>(g_webShell.KeyReleasesOnSuspend());
}
EMSCRIPTEN_KEEPALIVE double nova_web_wheel_events() {
    return static_cast<double>(g_webShell.WheelEvents());
}
EMSCRIPTEN_KEEPALIVE double nova_web_wheel_last_x() {
    return g_webShell.LastWheelDeltaX();
}
EMSCRIPTEN_KEEPALIVE double nova_web_wheel_last_y() {
    return g_webShell.LastWheelDeltaY();
}
EMSCRIPTEN_KEEPALIVE int nova_web_touch_active_count() {
    return static_cast<int>(g_webShell.ActiveTouchCount());
}
EMSCRIPTEN_KEEPALIVE int nova_web_touch_is_active(int touchId) {
    return g_webShell.IsTouchActive(touchId) ? 1 : 0;
}
EMSCRIPTEN_KEEPALIVE double nova_web_touch_design_x(int touchId) {
    return g_webShell.TouchDesignX(touchId);
}
EMSCRIPTEN_KEEPALIVE double nova_web_touch_design_y(int touchId) {
    return g_webShell.TouchDesignY(touchId);
}
EMSCRIPTEN_KEEPALIVE double nova_web_touch_events() {
    return static_cast<double>(g_webShell.TouchEvents());
}

EMSCRIPTEN_KEEPALIVE double nova_web_pointer_last_x() {
    return g_webShell.LastDesignX();
}
EMSCRIPTEN_KEEPALIVE double nova_web_pointer_last_y() {
    return g_webShell.LastDesignY();
}
EMSCRIPTEN_KEEPALIVE int nova_web_pointer_active_id() {
    return g_webShell.ActivePointerId();
}
EMSCRIPTEN_KEEPALIVE double nova_web_shell_capture_cleared() {
    return static_cast<double>(g_webShell.CaptureCleared());
}
EMSCRIPTEN_KEEPALIVE double nova_web_shell_stale_rejects() {
    return static_cast<double>(g_webShell.StaleRejects());
}
EMSCRIPTEN_KEEPALIVE double nova_web_shell_accepted_clicks() {
    return static_cast<double>(g_webShell.AcceptedClicks());
}
EMSCRIPTEN_KEEPALIVE int nova_web_shell_logical_w() {
    return static_cast<int>(g_webShell.LogicalWidth());
}
EMSCRIPTEN_KEEPALIVE int nova_web_shell_logical_h() {
    return static_cast<int>(g_webShell.LogicalHeight());
}
EMSCRIPTEN_KEEPALIVE int nova_web_shell_physical_w() {
    return static_cast<int>(g_webShell.PhysicalWidth());
}
EMSCRIPTEN_KEEPALIVE int nova_web_shell_physical_h() {
    return static_cast<int>(g_webShell.PhysicalHeight());
}

} // extern "C"

int main() {
    return 0;
}

#endif // __EMSCRIPTEN__
