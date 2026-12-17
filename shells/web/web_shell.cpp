#include "web_shell.hpp"

#if defined(__EMSCRIPTEN__)

#include <emscripten.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

#include "kernel.hpp"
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

uint64_t Mix64(uint64_t hash, uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        hash ^= (value >> (i * 8)) & 0xFFu;
        hash *= kFnvPrime64;
    }
    return hash;
}

uint32_t Fnv32(const uint8_t* data, uint32_t size) {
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

EM_JS(void, NovaCallReentrantCallback, (int offset, int length), {
    if (typeof globalThis !== 'undefined' && typeof globalThis.novaReentrantCallback === 'function') {
        globalThis.novaReentrantCallback(offset, length);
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

    HeapAllocator heap;
    Unique<WebGL2Device> device;
    bool ready = false;
    uint32_t logicalWidth = 0;
    uint32_t logicalHeight = 0;
    uint32_t physicalWidth = 0;
    uint32_t physicalHeight = 0;
    float dpr = 1.0f;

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

    Unique<SceneWorld> world;
    EngineConfig simConfig{};
    uint32_t simHz = 60;
    uint64_t simSeed = 42;
    uint64_t simSequence = 0;
    uint64_t simHash = kFnvOffset64;
    uint64_t tickCalls = 0;
    uint32_t renderCalls = 0;
    bool hidden = false;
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
        world.Reset();
        device.Reset();
        pixelBuffer.Reset();
    }

    static Result<void> OnTickHash(void* context, const SceneWorld& sceneWorld) noexcept {
        auto* self = static_cast<Impl*>(context);
        const TickState& state = sceneWorld.time.State();
        self->simHash = Mix64(self->simHash, state.tick);
        self->simHash = Mix64(self->simHash, static_cast<uint64_t>(static_cast<uint32_t>(state.total)));
        self->simHash = Mix64(self->simHash, static_cast<uint64_t>(static_cast<uint32_t>(state.position)));
        self->simHash = Mix64(self->simHash, static_cast<uint64_t>(static_cast<uint32_t>(state.remainder)));
        self->simHash = Mix64(self->simHash, static_cast<uint64_t>(state.random));
        self->simHash = Mix64(self->simHash, static_cast<uint64_t>(state.delivered));
        return Result<void>::Success();
    }

    struct ReplaySink {
        uint64_t hash = kFnvOffset64;
    };
    static Result<void> OnReplayTick(void* context, const SceneWorld& sceneWorld) noexcept {
        auto* self = static_cast<ReplaySink*>(context);
        const TickState& state = sceneWorld.time.State();
        self->hash = Mix64(self->hash, state.tick);
        self->hash = Mix64(self->hash, static_cast<uint64_t>(static_cast<uint32_t>(state.total)));
        self->hash = Mix64(self->hash, static_cast<uint64_t>(static_cast<uint32_t>(state.position)));
        self->hash = Mix64(self->hash, static_cast<uint64_t>(static_cast<uint32_t>(state.remainder)));
        self->hash = Mix64(self->hash, static_cast<uint64_t>(state.random));
        self->hash = Mix64(self->hash, static_cast<uint64_t>(state.delivered));
        return Result<void>::Success();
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
        int slotIndex = -1;
        for (int i = 0; i < kBridgeSlots; ++i) {
            if (tickets[i].state == TicketState::Free) {
                slotIndex = i;
                break;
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
        if (retainedCount < 8) {
            retained[retainedCount] = block;
            retainedSizes[retainedCount] = bytes;
            ++retainedCount;
        }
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

    bool RenderCurrentFrame() noexcept {
        if (!device) {
            return false;
        }
        auto cleared = device->ClearDefaultFramebuffer(ColorF{0.12f, 0.34f, 0.56f, 1.0f}, 1.0f);
        if (!cleared) {
            printf("WEB01 render_error code=%s\n", "");
            return false;
        }
        ++renderCalls;
        return true;
    }

    bool ConfigureSim(uint32_t hz, uint64_t seed) noexcept {
        if (hz == 0 || hz > 1000) {
            return false;
        }
        Unique<SceneWorld> next = MakeUnique<SceneWorld>(heap.Context(), PackWorld(1, 1), heap.Context());
        if (!next) {
            return false;
        }
        auto init = next->Initialize();
        if (!init) {
            return false;
        }
        world = std::move(next);
        simHz = hz;
        simSeed = seed;
        simSequence = 0;
        simHash = kFnvOffset64;
        lastDeltaSeconds = 0.0;
        clockStarted = false;
        hidden = false;
        simConfig = EngineConfig{};
        simConfig.fixedDeltaSeconds = 1.0 / static_cast<double>(hz);
        simConfig.maxFrameDelta = 0.05;
        simConfig.maxSubSteps = 4;
        simConfig.headless = false;
        ReplayHeader header{};
        header.hz = hz;
        header.seed = seed;
        header.stream = 54;
        InputLog empty(header);
        auto configured = world->time.Configure(header, empty, false);
        if (!configured) {
            printf("WEB01 configure_error\n");
            return false;
        }
        world->time.onTick = Timeline::Observer{&Impl::OnTickHash, this};
        return true;
    }

    bool ScheduleSimInput(uint64_t targetTick, int32_t amount) noexcept {
        if (!world) {
            return false;
        }
        ExternalCommand command{};
        command.targetTick = targetTick;
        command.sourceOrder = 0;
        command.sequence = ++simSequence;
        command.amount = amount;
        return world->time.Submit(command).IsOk();
    }

    void TickWeb(double nowMs, bool visible) noexcept {
        ++tickCalls;
        if (!ready || !world || !device) {
            return;
        }
        if (!visible) {
            if (!hidden) {
                hidden = true;
                clockStarted = false;
            }
            return;
        }
        if (hidden) {
            hidden = false;
            clockStarted = false;
        }
        double dt = 0.0;
        if (!clockStarted) {
            clockStarted = true;
            lastNowMs = nowMs;
            dt = 0.0;
        } else {
            double deltaMs = nowMs - lastNowMs;
            if (!(deltaMs >= 0.0) || deltaMs > 1000.0) {
                deltaMs = 0.0;
            }
            lastNowMs = nowMs;
            dt = deltaMs / 1000.0;
            if (dt > simConfig.maxFrameDelta) {
                dt = simConfig.maxFrameDelta;
            }
        }
        lastDeltaSeconds = dt;
        auto frame = world->time.Frame(*world, dt, false, simConfig);
        if (!frame) {
            printf("WEB01 frame_error\n");
            return;
        }
        RenderCurrentFrame();
    }

    void RunWeb01Tests() noexcept {
        const double stepMs = 1000.0 / 60.0;
        const uint64_t inputs[5][2] = {{5, 1}, {10, static_cast<uint64_t>(-1)}, {15, 2}, {30, static_cast<uint64_t>(-1)},
                                       {45, 3}};
        auto scheduleAll = [&]() -> bool {
            for (int i = 0; i < 5; ++i) {
                const int32_t amount = static_cast<int32_t>(inputs[i][1]);
                if (!ScheduleSimInput(inputs[i][0], amount)) {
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
        const uint64_t tickA = world ? world->time.State().tick : 0;
        const int32_t totalA = world ? world->time.State().total : 0;
        const uint64_t fpA = simHash;
        const double droppedA = world ? world->time.Dropped() : 0.0;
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
        const uint64_t tickB = world ? world->time.State().tick : 0;
        const int32_t totalB = world ? world->time.State().total : 0;
        const uint64_t fpB = simHash;
        printf("WEB01_PUMP_B ticks=%llu total=%d fingerprint=%016llx\n",
               static_cast<unsigned long long>(tickB), totalB,
               static_cast<unsigned long long>(fpB));

        // Authoritative replay: live-recorded InputLog replayed via StepFixedTicks.
        uint64_t fpReplay = 0;
        bool replayOk = false;
        if (world) {
            InputLog liveLog = world->time.Log();
            Unique<SceneWorld> replayWorld =
                MakeUnique<SceneWorld>(heap.Context(), PackWorld(2, 1), heap.Context());
            if (replayWorld) {
                auto init = replayWorld->Initialize();
                ReplaySink sink{};
                ReplayHeader header = liveLog.Header();
                auto configured = replayWorld->time.Configure(header, liveLog, true);
                if (init.IsOk() && configured.IsOk() && tickA <= UINT32_MAX) {
                    replayWorld->time.onTick = Timeline::Observer{&Impl::OnReplayTick, &sink};
                    auto stepped = replayWorld->time.StepFixedTicks(*replayWorld, static_cast<uint32_t>(tickA));
                    fpReplay = sink.hash;
                    replayOk = stepped.IsOk() && fpReplay == fpA && replayWorld->time.State().total == totalA &&
                               replayWorld->time.State().tick == tickA;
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
        const uint64_t beforeHidden = world ? world->time.State().tick : 0;
        const double droppedBefore = world ? world->time.Dropped() : 0.0;
        hidden = true;
        clockStarted = false;
        const double lastBeforeHidden = base + 10.0 * stepMs;
        TickWeb(lastBeforeHidden + 1000.0, false);
        TickWeb(lastBeforeHidden + 2000.0, false);
        const uint64_t hiddenTicks = world ? world->time.State().tick : 0;
        const double resumeTimestamp = lastBeforeHidden + 2000.0 + 5000.0;
        TickWeb(resumeTimestamp, true);
        const uint64_t resumeTicks = world ? world->time.State().tick : 0;
        const double resumeDelta = lastDeltaSeconds;
        const double droppedAfterResume = world ? world->time.Dropped() : 0.0;
        TickWeb(resumeTimestamp + stepMs, true);
        const uint64_t nextTicks = world ? world->time.State().tick : 0;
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
};

WebShell::WebShell() noexcept : m_impl(new Impl()) {}
WebShell::~WebShell() {
    delete m_impl;
    m_impl = nullptr;
}

Result<void> WebShell::Initialize(StringView canvasSelector, uint32_t logicalWidth, uint32_t logicalHeight,
                                  float dpr) noexcept {
    if (!m_impl || m_impl->ready) {
        return Error{ErrorCode::InvalidState, StringView("WebShell"), StringView("already initialized"), 0};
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
    desc.preserveDrawingBuffer = true;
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
        return configured.GetError();
    }
    p.adapterConfigured = true;
    if (!p.ConfigureSim(60, 42)) {
        return Error{ErrorCode::InternalError, StringView("WebShell"), StringView("simulation init failed"), 0};
    }
    p.ready = true;
    if (CommitSurface(logicalWidth, logicalHeight, dpr) == 0) {
        p.ready = false;
        return Error{ErrorCode::InvalidArgument, StringView("WebShell"), StringView("surface metrics rejected"), 0};
    }
    return Result<void>::Success();
}

void WebShell::Shutdown() noexcept {
    if (!m_impl) {
        return;
    }
    m_impl->ready = false;
    m_impl->world.Reset();
    m_impl->device.Reset();
    m_impl->ReleaseRetained();
}

bool WebShell::Ready() const noexcept {
    return m_impl && m_impl->ready;
}

void WebShell::SetVisible(bool visible) noexcept {
    if (!m_impl) {
        return;
    }
    if (!visible) {
        m_impl->hidden = true;
        m_impl->clockStarted = false;
    } else if (m_impl->hidden) {
        m_impl->hidden = false;
        m_impl->clockStarted = false;
    }
}

void WebShell::Tick(double nowMs, bool visible) noexcept {
    if (m_impl) {
        m_impl->TickWeb(nowMs, visible);
    }
}

void WebShell::ConfigureSimulation(uint32_t hz, uint64_t seed) noexcept {
    if (m_impl) {
        m_impl->ConfigureSim(hz, seed);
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
    if (!m_impl || !m_impl->world) {
        return 0;
    }
    return m_impl->world->time.State().tick;
}
int32_t WebShell::SimulationTotal() const noexcept {
    if (!m_impl || !m_impl->world) {
        return 0;
    }
    return m_impl->world->time.State().total;
}
double WebShell::SimulationDropped() const noexcept {
    if (!m_impl || !m_impl->world) {
        return 0.0;
    }
    return m_impl->world->time.Dropped();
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
    if (!m_impl || !m_impl->device) {
        return false;
    }
    Impl& p = *m_impl;
    const WebGL2ContextInfo& info = p.device->GetContextInfo();
    const uint32_t w = info.drawingBufferWidth;
    const uint32_t h = info.drawingBufferHeight;
    if (w == 0 || h == 0) {
        return false;
    }
    const size_t required = static_cast<size_t>(w) * h * 4u;
    if (p.pixelBuffer.Capacity() < required && !p.pixelBuffer.Reserve(required)) {
        return false;
    }
    if (p.pixelBuffer.Data() == nullptr) {
        return false;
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
    if (!m_impl || !m_impl->FindTicket(ticket)) {
        return ErrorStatus(ErrorCode::InvalidHandle);
    }
    Impl::BridgeTicket* entry = m_impl->FindTicket(ticket);
    if (!entry || entry->state != Impl::TicketState::Pending || entry->session != m_impl->currentSession) {
        return ErrorStatus(ErrorCode::StaleLease);
    }
    const uint32_t offset = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(entry->staging));
    NovaCallReentrantCallback(static_cast<int>(offset), static_cast<int>(length));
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
    if (!m_impl || !m_impl->adapterConfigured || logicalWidth == 0 || logicalHeight == 0 || !(dpr > 0.0f)) {
        return 0;
    }
    Impl& p = *m_impl;
    const uint64_t oldRevision = p.surfaceRevision;
    camera::SurfaceMetrics metrics{};
    metrics.revision = 0;
    metrics.logicalWidth = logicalWidth;
    metrics.logicalHeight = logicalHeight;
    metrics.physicalWidth = static_cast<uint32_t>(static_cast<float>(logicalWidth) * dpr + 0.5f);
    metrics.physicalHeight = static_cast<uint32_t>(static_cast<float>(logicalHeight) * dpr + 0.5f);
    metrics.rawDpr = dpr;
    metrics.safeArea = {};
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
    const camera::ScreenLayout& layout = p.adapter.Layout();
    if (p.activePointerId != 0) {
        p.activePointerId = 0;
        p.pressRevision = 0;
        ++p.captureCleared;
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

void WebShell::CancelCapture() noexcept {
    if (!m_impl) {
        return;
    }
    Impl& p = *m_impl;
    if (p.activePointerId != 0) {
        p.activePointerId = 0;
        p.pressRevision = 0;
        ++p.captureCleared;
        printf("WEB03 capture_cancelled count=%llu\n", static_cast<unsigned long long>(p.captureCleared));
    }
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

EMSCRIPTEN_KEEPALIVE int nova_web_shell_configure_sim(int hz, int seed) {
    g_webShell.ConfigureSimulation(static_cast<uint32_t>(hz), static_cast<uint64_t>(seed));
    return g_webShell.Ready() ? 0 : -1;
}

EMSCRIPTEN_KEEPALIVE int nova_web_shell_schedule_input(int targetTick, int amount) {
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
    return g_webShell.BridgeBegin(static_cast<uint32_t>(capacity));
}
EMSCRIPTEN_KEEPALIVE int nova_web_bridge_grow(int bytes) {
    return g_webShell.BridgeGrow(static_cast<uint32_t>(bytes));
}
EMSCRIPTEN_KEEPALIVE int nova_web_bridge_commit(int ticket, int length) {
    return g_webShell.BridgeCommit(ticket, static_cast<uint32_t>(length));
}
EMSCRIPTEN_KEEPALIVE int nova_web_bridge_release(int ticket) {
    return g_webShell.BridgeRelease(ticket);
}
EMSCRIPTEN_KEEPALIVE int nova_web_bridge_new_session() {
    return static_cast<int>(g_webShell.BridgeNewSession());
}
EMSCRIPTEN_KEEPALIVE int nova_web_bridge_reentrant(int ticket, int length) {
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
    return g_webShell.BridgeResultByte(index < 0 ? 0u : static_cast<uint32_t>(index));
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
    return static_cast<double>(
        g_webShell.CommitSurface(static_cast<uint32_t>(logicalWidth), static_cast<uint32_t>(logicalHeight),
                                 static_cast<float>(dpr)));
}
EMSCRIPTEN_KEEPALIVE double nova_web_shell_surface_revision() {
    return static_cast<double>(g_webShell.SurfaceRevision());
}
EMSCRIPTEN_KEEPALIVE int nova_web_pointer_down(double cssX, double cssY, int pointerId, double revision) {
    return g_webShell.PointerDown(cssX, cssY, pointerId, static_cast<uint64_t>(revision));
}
EMSCRIPTEN_KEEPALIVE int nova_web_pointer_move(double cssX, double cssY, int pointerId, double revision) {
    return g_webShell.PointerMove(cssX, cssY, pointerId, static_cast<uint64_t>(revision));
}
EMSCRIPTEN_KEEPALIVE int nova_web_pointer_up(double cssX, double cssY, int pointerId, double revision) {
    return g_webShell.PointerUp(cssX, cssY, pointerId, static_cast<uint64_t>(revision));
}
EMSCRIPTEN_KEEPALIVE void nova_web_pointer_cancel_capture() {
    g_webShell.CancelCapture();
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
