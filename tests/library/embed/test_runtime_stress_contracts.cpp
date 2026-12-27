// Zero-STL (ADR-0012) live-compiled C++20 stress & negative contract suite
// exercising engine/library/ (NovaRuntime):
//   1. Dual & multi-instance isolation (2-instance + full 64-slot kRuntimeCapacity stress)
//   2. Stale / forged token rejection and ABI version/size validation
//   3. Re-entrant tick, frame boundary, stop, and peer-instance callback rejection
//   4. Cross-thread WrongThread enforcement and worker-thread PostCompletion cutoff/ordering
//   5. Input cancellation, focus generation retirement, capacity saturation, and FIFO receipt ordering
//   6. Partial-failure, multi-step drain, recoverable submit failure, and stop cleanup contracts
//   7. Zero memory leaks (global operator new/delete tracking) and zero runtime slot leaks

#include <nova/frame.hpp>
#include <nova/runtime.hpp>

#include <atomic>
#include <new>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <thread>

namespace nova {
#if defined(NOVA_RUNTIME_TESTS) && NOVA_RUNTIME_TESTS
uint32_t InspectRuntimeSlots(uint64_t& reservations) noexcept;
#endif
} // namespace nova

// ---------------------------------------------------------------------------
// Global zero-STL heap allocation tracker (verifies zero leaked blocks/bytes)
// ---------------------------------------------------------------------------
namespace {

std::atomic<uint64_t> g_totalAllocs{0};
std::atomic<uint64_t> g_liveAllocs{0};
std::atomic<uint64_t> g_liveBytes{0};

struct AllocHeader {
    size_t bytes;
    size_t magic;
};

constexpr size_t kAllocMagic = static_cast<size_t>(0x4E4F564152544D45ULL);

void* TrackedAlloc(size_t bytes) noexcept {
    const size_t size = bytes ? bytes : 1u;
    const size_t total = sizeof(AllocHeader) + size;
    if (total < size) {
        return nullptr;
    }
    auto* header = static_cast<AllocHeader*>(malloc(total));
    if (!header) {
        return nullptr;
    }
    header->bytes = size;
    header->magic = kAllocMagic;
    g_totalAllocs.fetch_add(1, std::memory_order_relaxed);
    g_liveAllocs.fetch_add(1, std::memory_order_relaxed);
    g_liveBytes.fetch_add(static_cast<uint64_t>(size), std::memory_order_relaxed);
    return static_cast<void*>(header + 1);
}

void TrackedFree(void* ptr) noexcept {
    if (!ptr) {
        return;
    }
    auto* header = static_cast<AllocHeader*>(ptr) - 1;
    if (header->magic != kAllocMagic) {
        fprintf(stderr, "FATAL: corrupted or mismatched heap allocation header\n");
        abort();
    }
    const uint64_t size = static_cast<uint64_t>(header->bytes);
    header->magic = 0;
    g_liveAllocs.fetch_sub(1, std::memory_order_relaxed);
    g_liveBytes.fetch_sub(size, std::memory_order_relaxed);
    free(header);
}

} // namespace

void* operator new(size_t bytes) {
    void* ptr = TrackedAlloc(bytes);
    if (!ptr) {
        abort();
    }
    return ptr;
}

void* operator new[](size_t bytes) {
    return ::operator new(bytes);
}

void* operator new(size_t bytes, const std::nothrow_t&) noexcept {
    return TrackedAlloc(bytes);
}

void* operator new[](size_t bytes, const std::nothrow_t&) noexcept {
    return TrackedAlloc(bytes);
}

void operator delete(void* ptr) noexcept {
    TrackedFree(ptr);
}

void operator delete[](void* ptr) noexcept {
    TrackedFree(ptr);
}

void operator delete(void* ptr, size_t) noexcept {
    TrackedFree(ptr);
}

void operator delete[](void* ptr, size_t) noexcept {
    TrackedFree(ptr);
}

void operator delete(void* ptr, const std::nothrow_t&) noexcept {
    TrackedFree(ptr);
}

void operator delete[](void* ptr, const std::nothrow_t&) noexcept {
    TrackedFree(ptr);
}

// ---------------------------------------------------------------------------
// Assertion & leak-check harness
// ---------------------------------------------------------------------------
namespace {

using namespace nova;

uint64_t g_assertions = 0;
uint32_t g_testsPassed = 0;

void CheckImpl(bool cond, const char* expr, int line) noexcept {
    ++g_assertions;
    if (!cond) {
        fprintf(stderr, "test_runtime_stress_contracts.cpp(%d): FAILED: %s\n", line, expr);
        exit(1);
    }
}

#define CHECK(expr) CheckImpl((expr), #expr, __LINE__)

void VerifyCleanBaseline(const char* phase) noexcept {
    const uint64_t liveAllocs = g_liveAllocs.load(std::memory_order_seq_cst);
    const uint64_t liveBytes = g_liveBytes.load(std::memory_order_seq_cst);
    if (liveAllocs != 0 || liveBytes != 0) {
        fprintf(stderr, "LEAK at %s: liveAllocs=%llu liveBytes=%llu\n", phase,
                static_cast<unsigned long long>(liveAllocs),
                static_cast<unsigned long long>(liveBytes));
        exit(1);
    }
#if defined(NOVA_RUNTIME_TESTS) && NOVA_RUNTIME_TESTS
    uint64_t reservations = 0;
    const uint32_t liveSlots = InspectRuntimeSlots(reservations);
    if (liveSlots != 0) {
        fprintf(stderr, "SLOT LEAK at %s: liveSlots=%u reservations=%llu\n", phase, liveSlots,
                static_cast<unsigned long long>(reservations));
        exit(1);
    }
#endif
}

struct SimpleHost {
    RuntimeToken token{};
    uint32_t starts = 0;
    uint32_t polls = 0;
    uint32_t cancels = 0;
    uint32_t drains = 0;
    uint32_t cleanups = 0;
    Status startResult = Status::Ok;
    Status pollResult = Status::Ok;
    Status cancelResult = Status::Ok;
    Status cleanupResult = Status::Ok;
    uint32_t drainPendingLeft = 0;
    uint32_t drainErrorLeft = 0;
    Status drainErrorCode = Status::Unavailable;

    static Status Lifecycle(void* ctx, RuntimeToken id, Stage stage) noexcept {
        auto& self = *static_cast<SimpleHost*>(ctx);
        CHECK(self.token == id);
        switch (stage) {
            case Stage::Start:
                ++self.starts;
                return self.startResult;
            case Stage::Poll:
                ++self.polls;
                return self.pollResult;
            case Stage::Cancel:
                ++self.cancels;
                return self.cancelResult;
            case Stage::Drain:
                ++self.drains;
                if (self.drainPendingLeft > 0) {
                    --self.drainPendingLeft;
                    return Status::Pending;
                }
                if (self.drainErrorLeft > 0) {
                    --self.drainErrorLeft;
                    return self.drainErrorCode;
                }
                return Status::Ok;
            case Stage::Cleanup:
                ++self.cleanups;
                return self.cleanupResult;
        }
        return Status::Failed;
    }

    void CreateAndStart() noexcept {
        const RuntimeConfig cfg{this, Lifecycle};
        CHECK(CreateRuntime(kRuntimeVersion, sizeof(RuntimeConfig), &cfg, token) == Status::Ok);
        CHECK(Start(token) == startResult);
    }

    void StopAndRelease() noexcept {
        CHECK(RequestStop(token) == Status::Ok);
        for (uint32_t i = 0; i < 64; ++i) {
            const Status s = Pump(token);
            RuntimeInfo info{};
            CHECK(QueryRuntime(token, info) == Status::Ok);
            if (info.state == RuntimeState::Stopped) {
                break;
            }
            (void)s;
        }
        RuntimeInfo info{};
        CHECK(QueryRuntime(token, info) == Status::Ok);
        CHECK(info.state == RuntimeState::Stopped);
        CHECK(Release(token) == Status::Ok);
    }
};

// ---------------------------------------------------------------------------
// Test 1: Dual & Multi-Instance Isolation (2-instance + full 64-slot stress)
// ---------------------------------------------------------------------------
void TestDualAndMultiInstanceIsolation() noexcept {
    const uint64_t allocsBefore = g_totalAllocs.load(std::memory_order_relaxed);

    // Part A: Dual instance isolation (frames, clocks, focus, input, requests, cross-token rejection).
    SimpleHost hostA{};
    SimpleHost hostB{};
    hostA.CreateAndStart();
    hostB.CreateAndStart();
    CHECK(hostA.token.id != hostB.token.id);

    CHECK(SetFocus(hostA.token, true) == Status::Ok);
    CHECK(SetFocus(hostB.token, false) == Status::Ok);

    InputState inA{};
    InputState inB{};
    CHECK(QueryInput(hostA.token, inA) == Status::Ok);
    CHECK(QueryInput(hostB.token, inB) == Status::Ok);
    CHECK(inA.focused && !inB.focused);

    uint64_t serialA = 0;
    uint64_t serialB = 0;
    CHECK(QueueInput(hostA.token, {inA.generation, InputKind::Press, 3, false}, serialA) == Status::Ok);
    CHECK(serialA == 1);
    CHECK(QueueInput(hostB.token, {inB.generation, InputKind::Press, 3, false}, serialB) == Status::Unavailable);

    // Begin frame on A and B with independent monotonic timestamps; cross-instance FrameTokens rejected.
    FrameToken frameA{};
    FrameToken frameB{};
    CHECK(BeginFrame(hostA.token, {1000, true}, frameA) == Status::Ok);
    CHECK(BeginFrame(hostB.token, {50000, true}, frameB) == Status::Ok);
    CHECK(frameA.runtime == hostA.token && frameA.frameId == 1);
    CHECK(frameB.runtime == hostB.token && frameB.frameId == 1);

    // Cross-instance DispatchFrame and EndFrame must fail with Stale and leave both instances intact.
    FrameReport scratchReport{};
    CHECK(DispatchFrame(hostA.token, frameB, {}) == Status::Stale);
    CHECK(DispatchFrame(hostB.token, frameA, {}) == Status::Stale);
    CHECK(EndFrame(hostA.token, frameB, scratchReport) == Status::Stale);
    CHECK(EndFrame(hostB.token, frameA, scratchReport) == Status::Stale);

    struct GameCtx {
        RuntimeToken expectedRuntime{};
        uint64_t expectedNs = 0;
        uint64_t observedElapsed = UINT64_MAX;
        uint32_t calls = 0;
        FrameToken foreignFrame{};
        bool checkForeignRoute = false;
    };
    auto gameFn = [](void* ctx, const FrameView& view) noexcept -> Status {
        auto& g = *static_cast<GameCtx*>(ctx);
        ++g.calls;
        CHECK(view.token.runtime == g.expectedRuntime);
        CHECK(view.monotonicNs == g.expectedNs);
        g.observedElapsed = view.elapsedNs;
        if (g.checkForeignRoute) {
            // Foreign instance is InFrame but not inside its own Game callback -> Conflict.
            CHECK(RouteInput(g.foreignFrame, {}) == Status::Conflict);
        }
        return Status::Ok;
    };

    GameCtx ctxA{hostA.token, 1000, UINT64_MAX, 0, frameB, true};
    GameCtx ctxB{hostB.token, 50000, UINT64_MAX, 0, frameA, true};

    CHECK(DispatchFrame(hostA.token, frameA, {&ctxA, gameFn, nullptr}) == Status::Ok);
    CHECK(DispatchFrame(hostB.token, frameB, {&ctxB, gameFn, nullptr}) == Status::Ok);
    CHECK(ctxA.calls == 1 && ctxA.observedElapsed == 0);
    CHECK(ctxB.calls == 1 && ctxB.observedElapsed == 0);

    FrameReport repA{};
    FrameReport repB{};
    CHECK(EndFrame(hostA.token, frameA, repA) == Status::Ok);
    CHECK(EndFrame(hostB.token, frameB, repB) == Status::Ok);
    CHECK(repA.entered && repA.closed && repA.token == frameA);
    CHECK(repB.entered && repB.closed && repB.token == frameB);

    // Verify independent elapsedNs on frame 2.
    ctxA.expectedNs = 1250;
    ctxA.checkForeignRoute = false;
    ctxB.expectedNs = 59000;
    ctxB.checkForeignRoute = false;
    CHECK(RunHeadlessFrame(hostA.token, {1250, true}, {&ctxA, gameFn, nullptr}, repA) == Status::Ok);
    CHECK(RunHeadlessFrame(hostB.token, {59000, true}, {&ctxB, gameFn, nullptr}, repB) == Status::Ok);
    CHECK(ctxA.observedElapsed == 250);
    CHECK(ctxB.observedElapsed == 9000);

    // Stopping A must not affect B.
    hostA.StopAndRelease();
    RuntimeInfo infoB{};
    CHECK(QueryRuntime(hostB.token, infoB) == Status::Ok);
    CHECK(infoB.state == RuntimeState::Ready);
    hostB.StopAndRelease();

    // Part B: Full kRuntimeCapacity (64) saturation + 3 generation-bump waves (192 lifecycles).
    SimpleHost pool[kRuntimeCapacity]{};
    RuntimeToken prevWaveTokens[kRuntimeCapacity]{};
    for (uint32_t wave = 0; wave < 3; ++wave) {
        for (uint32_t i = 0; i < kRuntimeCapacity; ++i) {
            pool[i] = {};
            const RuntimeConfig cfg{&pool[i], SimpleHost::Lifecycle};
            CHECK(CreateRuntime(kRuntimeVersion, sizeof(RuntimeConfig), &cfg, pool[i].token) == Status::Ok);
            if (wave > 0) {
                CHECK(pool[i].token.generation > prevWaveTokens[i].generation);
                RuntimeInfo staleInfo{};
                CHECK(QueryRuntime(prevWaveTokens[i], staleInfo) == Status::Stale);
            }
            prevWaveTokens[i] = pool[i].token;
        }
        // 65th concurrent runtime must fail with Capacity and clear output token.
        RuntimeToken overflow{999, 999};
        const RuntimeConfig extraCfg{&pool[0], SimpleHost::Lifecycle};
        CHECK(CreateRuntime(kRuntimeVersion, sizeof(RuntimeConfig), &extraCfg, overflow) == Status::Capacity);
        CHECK(overflow.id == 0 && overflow.generation == 0);

        // Start and run a headless frame on all 64 instances.
        for (uint32_t i = 0; i < kRuntimeCapacity; ++i) {
            CHECK(Start(pool[i].token) == Status::Ok);
            FrameReport rep{};
            CHECK(RunHeadlessFrame(pool[i].token, {1000ull + wave * 100ull + i, true}, {}, rep) == Status::Ok);
            CHECK(rep.closed && rep.token.frameId == 1 && rep.token.runtime == pool[i].token);
        }

        // Release in interleaved order (evens then odds) to stress slot reclamation.
        for (uint32_t pass = 0; pass < 2; ++pass) {
            for (uint32_t i = pass; i < kRuntimeCapacity; i += 2) {
                pool[i].StopAndRelease();
                CHECK(pool[i].starts == 1 && pool[i].cancels == 1 && pool[i].cleanups == 1);
            }
        }
    }

    // NovaRuntime itself must perform zero heap allocations across all 194 lifecycles.
    CHECK(g_totalAllocs.load(std::memory_order_relaxed) == allocsBefore);
    VerifyCleanBaseline("TestDualAndMultiInstanceIsolation");
    ++g_testsPassed;
}

// ---------------------------------------------------------------------------
// Test 2: Stale Token Rejection & ABI Version/Size Validation
// ---------------------------------------------------------------------------
void TestStaleTokenAndAbiValidation() noexcept {
    const uint64_t allocsBefore = g_totalAllocs.load(std::memory_order_relaxed);
    CHECK(RuntimeVersion() == kRuntimeVersion);

    // CreateRuntime invalid version/bytes/null config must clear output.
    RuntimeToken out{42, 77};
    const RuntimeConfig validCfg{};
    CHECK(CreateRuntime(0, sizeof(RuntimeConfig), &validCfg, out) == Status::Incompatible);
    CHECK(out == RuntimeToken{});
    out = {42, 77};
    CHECK(CreateRuntime(kRuntimeVersion + 1, sizeof(RuntimeConfig), &validCfg, out) == Status::Incompatible);
    CHECK(out == RuntimeToken{});
    out = {42, 77};
    CHECK(CreateRuntime(kRuntimeVersion, sizeof(RuntimeConfig) - 1, &validCfg, out) == Status::Invalid);
    CHECK(out == RuntimeToken{});
    out = {42, 77};
    CHECK(CreateRuntime(kRuntimeVersion, sizeof(RuntimeConfig), nullptr, out) == Status::Invalid);
    CHECK(out == RuntimeToken{});

    // Create, start, stop, release one instance to get a real retired token, then reuse the slot.
    SimpleHost first{};
    first.CreateAndStart();
    const RuntimeToken retired = first.token;
    first.StopAndRelease();

    SimpleHost second{};
    second.CreateAndStart();
    CHECK(second.token.id == retired.id);
    CHECK(second.token.generation == retired.generation + 1);

    // Test every stale/forged RuntimeToken variant across all runtime entry points.
    const RuntimeToken badTokens[] = {
        {0, 0},
        {0, 1},
        {1, 0},
        {kRuntimeCapacity + 1, 1},
        {UINT32_MAX, 1},
        retired,
        {second.token.id, second.token.generation + 1},
    };
    for (const RuntimeToken& bad : badTokens) {
        RuntimeInfo info{};
        RuntimeFailures failures{};
        FrameToken frame{};
        FrameReport report{};
        InputState input{};
        InputReceipt receipt{};
        RequestToken req{};
        uint64_t serial = 99;
        auto noopPrepare = [](void*, FrameToken) noexcept -> Status { return Status::Ok; };
        auto noopPublish = [](void*, FrameToken) noexcept {};
        const FrameMaintenance maint{nullptr, noopPrepare, noopPublish};
        auto noopDeliver = [](void*, RequestToken, uint64_t) noexcept -> Status { return Status::Ok; };
        auto noopSettle = [](void*, RequestToken, Status) noexcept {};
        const CompletionSink sink{nullptr, noopDeliver, noopSettle, nullptr};

        CHECK(Start(bad) == Status::Stale);
        CHECK(Pump(bad) == Status::Stale);
        CHECK(QueryRuntime(bad, info) == Status::Stale);
        CHECK(info.token == bad);
        CHECK(QueryFailures(bad, kFailureVersion, sizeof(RuntimeFailures), &failures) == Status::Stale);
        CHECK(RequestStop(bad) == Status::Stale);
        CHECK(Release(bad) == Status::Stale);
        CHECK(BindMaintenance(bad, kMaintenanceVersion, sizeof(FrameMaintenance), &maint) == Status::Stale);
        CHECK(BeginFrame(bad, {100, true}, frame) == Status::Stale);
        CHECK(DispatchFrame(bad, {bad, 1}, {}) == Status::Stale);
        CHECK(EndFrame(bad, {bad, 1}, report) == Status::Stale);
        CHECK(RunHeadlessFrame(bad, {100, true}, {}, report) == Status::Stale);
        CHECK(SetFocus(bad, true) == Status::Stale);
        CHECK(SetSuspended(bad, true) == Status::Stale);
        CHECK(QueryInput(bad, input) == Status::Stale);
        CHECK(QueueInput(bad, {1, InputKind::Press, 0, false}, serial) == Status::Stale);
        CHECK(serial == 0);
        CHECK(TakeInputReceipt(bad, receipt) == Status::Stale);
        CHECK(BeginRequest(bad, sink, req) == Status::Stale);
        CHECK(CancelRequest({bad, 1}) == Status::Stale);
        CHECK(PostCompletion({bad, 1}, 123) == Status::Stale);
    }

    // ABI checks on live token: QueryFailures, BindMaintenance, RunHeadlessFrame, monotonic clock.
    RuntimeFailures failures{};
    CHECK(QueryFailures(second.token, kFailureVersion + 1, sizeof(RuntimeFailures), &failures) == Status::Incompatible);
    CHECK(QueryFailures(second.token, kFailureVersion, sizeof(RuntimeFailures) - 1, &failures) == Status::Invalid);
    CHECK(QueryFailures(second.token, kFailureVersion, sizeof(RuntimeFailures), nullptr) == Status::Invalid);

    auto okPrepare = [](void*, FrameToken) noexcept -> Status { return Status::Ok; };
    auto okPublish = [](void*, FrameToken) noexcept {};
    const FrameMaintenance goodMaint{nullptr, okPrepare, okPublish};
    const FrameMaintenance missingPublish{nullptr, okPrepare, nullptr};
    CHECK(BindMaintenance(second.token, kMaintenanceVersion + 1, sizeof(FrameMaintenance), &goodMaint) ==
          Status::Incompatible);
    CHECK(BindMaintenance(second.token, kMaintenanceVersion, sizeof(FrameMaintenance) - 1, &goodMaint) ==
          Status::Invalid);
    CHECK(BindMaintenance(second.token, kMaintenanceVersion, sizeof(FrameMaintenance), &missingPublish) ==
          Status::Invalid);
    CHECK(BindMaintenance(second.token, kMaintenanceVersion, sizeof(FrameMaintenance), &goodMaint) == Status::Ok);
    // Double BindMaintenance rejected with Conflict.
    CHECK(BindMaintenance(second.token, kMaintenanceVersion, sizeof(FrameMaintenance), &goodMaint) == Status::Conflict);

    // RunHeadlessFrame with submit callback must return Unsupported.
    auto dummySubmit = [](void*, FrameToken) noexcept -> Status { return Status::Ok; };
    FrameReport rep{};
    CHECK(RunHeadlessFrame(second.token, {1000, true}, {nullptr, nullptr, dummySubmit}, rep) == Status::Unsupported);

    // Unavailable opportunity and non-monotonic timestamps rejected.
    FrameToken f1{};
    CHECK(BeginFrame(second.token, {1000, false}, f1) == Status::Unavailable);
    CHECK(BeginFrame(second.token, {1000, true}, f1) == Status::Ok);
    CHECK(DispatchFrame(second.token, f1, {}) == Status::Ok);
    // Double DispatchFrame rejected with Conflict.
    CHECK(DispatchFrame(second.token, f1, {}) == Status::Conflict);
    // Wrong frameId rejected with Stale.
    CHECK(EndFrame(second.token, {second.token, f1.frameId + 1}, rep) == Status::Stale);
    CHECK(EndFrame(second.token, f1, rep) == Status::Ok);
    // Completed frame token is now stale.
    CHECK(DispatchFrame(second.token, f1, {}) == Status::Stale);
    CHECK(EndFrame(second.token, f1, rep) == Status::Stale);
    // Non-monotonic timestamp (< 1000) rejected with Invalid.
    FrameToken f2{};
    CHECK(BeginFrame(second.token, {999, true}, f2) == Status::Invalid);
    CHECK(f2 == FrameToken{});

    // Release before Stopped returns Pending and preserves ownership.
    CHECK(Release(second.token) == Status::Pending);
    second.StopAndRelease();

    CHECK(g_totalAllocs.load(std::memory_order_relaxed) == allocsBefore);
    VerifyCleanBaseline("TestStaleTokenAndAbiValidation");
    ++g_testsPassed;
}

// ---------------------------------------------------------------------------
// Test 3: Re-entrant Tick, Frame Boundary, Stop, and Cross-Instance Rejection
// ---------------------------------------------------------------------------
void TestReentrantTickAndStopRejection() noexcept {
    const uint64_t allocsBefore = g_totalAllocs.load(std::memory_order_relaxed);

    SimpleHost peer{};
    peer.CreateAndStart();

    struct ReentrantHost {
        RuntimeToken self{};
        RuntimeToken peerToken{};
        uint32_t stageMask = 0;
        uint32_t prepareCalls = 0;
        uint32_t publishCalls = 0;
        uint32_t gameCalls = 0;
        uint32_t submitCalls = 0;
        uint32_t settleCalls = 0;
        bool pendingReturnTest = false;
        bool stopInSubmit = false;

        static void AssertBoundaryReentrant(RuntimeToken target) noexcept {
            FrameToken ft{};
            FrameReport rep{};
            CHECK(Pump(target) == Status::Reentrant);
            CHECK(Release(target) == Status::Reentrant);
            CHECK(BeginFrame(target, {2000, true}, ft) == Status::Reentrant);
            CHECK(RunHeadlessFrame(target, {2000, true}, {}, rep) == Status::Reentrant);
        }

        static Status Lifecycle(void* ctx, RuntimeToken id, Stage stage) noexcept {
            auto& h = *static_cast<ReentrantHost*>(ctx);
            CHECK(id == h.self);
            h.stageMask |= (1u << static_cast<uint32_t>(stage));

            // Self re-entrancy checks inside every lifecycle stage.
            AssertBoundaryReentrant(h.self);
            CHECK(Start(h.self) == Status::Reentrant);
            CHECK(SetFocus(h.self, true) == Status::Reentrant);
            CHECK(SetSuspended(h.self, true) == Status::Reentrant);
            uint64_t serial = 0;
            CHECK(QueueInput(h.self, {1, InputKind::Press, 0, false}, serial) == Status::Reentrant);
            InputReceipt receipt{};
            CHECK(TakeInputReceipt(h.self, receipt) == Status::Reentrant);

            // Peer instance boundary operations are ALSO blocked via callbackDepth!
            AssertBoundaryReentrant(h.peerToken);

            // QueryRuntime and QueryFailures remain permitted in callbacks.
            RuntimeInfo info{};
            CHECK(QueryRuntime(h.self, info) == Status::Ok);
            RuntimeFailures failures{};
            CHECK(QueryFailures(h.self, kFailureVersion, sizeof(RuntimeFailures), &failures) == Status::Ok);

            if (stage == Stage::Start) {
                return Status::Pending; // Exercise Stage::Poll too.
            }
            return Status::Ok;
        }

        static Status Prepare(void* ctx, FrameToken frame) noexcept {
            auto& h = *static_cast<ReentrantHost*>(ctx);
            ++h.prepareCalls;
            AssertBoundaryReentrant(h.self);
            AssertBoundaryReentrant(h.peerToken);
            if (frame.frameId != 0) {
                CHECK(DispatchFrame(h.self, frame, {}) == Status::Reentrant);
                FrameReport rep{};
                CHECK(EndFrame(h.self, frame, rep) == Status::Reentrant);
            }
            RequestToken req{};
            auto d = [](void*, RequestToken, uint64_t) noexcept -> Status { return Status::Ok; };
            auto s = [](void*, RequestToken, Status) noexcept {};
            CHECK(BeginRequest(h.self, {nullptr, d, s, nullptr}, req) == Status::Reentrant);
            return Status::Ok;
        }

        static void Publish(void* ctx, FrameToken frame) noexcept {
            auto& h = *static_cast<ReentrantHost*>(ctx);
            ++h.publishCalls;
            AssertBoundaryReentrant(h.self);
            AssertBoundaryReentrant(h.peerToken);
            CHECK(DispatchFrame(h.self, frame, {}) == Status::Reentrant);
            CHECK(RouteInput(frame, {}) == Status::Conflict);
        }

        static bool UiRoute(void* ctx, const InputEdge&) noexcept {
            auto& h = *static_cast<ReentrantHost*>(ctx);
            // Nested RouteInput inside ui callback must return Reentrant.
            CHECK(RouteInput({h.self, 1}, {}) == Status::Reentrant);
            AssertBoundaryReentrant(h.self);
            return true;
        }

        static Status Game(void* ctx, const FrameView& view) noexcept {
            auto& h = *static_cast<ReentrantHost*>(ctx);
            ++h.gameCalls;
            AssertBoundaryReentrant(h.self);
            AssertBoundaryReentrant(h.peerToken);
            CHECK(DispatchFrame(h.self, view.token, {}) == Status::Reentrant);
            FrameReport rep{};
            CHECK(EndFrame(h.self, view.token, rep) == Status::Reentrant);
            CHECK(SetFocus(h.self, false) == Status::Reentrant);
            CHECK(SetSuspended(h.self, true) == Status::Reentrant);

            // First RouteInput succeeds; second RouteInput in same frame fails with Conflict.
            CHECK(RouteInput(view.token, {&h, UiRoute, nullptr}) == Status::Ok);
            CHECK(RouteInput(view.token, {&h, nullptr, nullptr}) == Status::Conflict);

            // BeginRequest + CancelRequest ARE permitted inside Game, while Settle rejects BeginRequest.
            auto deliver = [](void*, RequestToken, uint64_t) noexcept -> Status { return Status::Ok; };
            auto settle = [](void* sctx, RequestToken, Status st) noexcept {
                auto& host = *static_cast<ReentrantHost*>(sctx);
                ++host.settleCalls;
                CHECK(st == Status::Cancelled);
                RequestToken nested{};
                auto d2 = [](void*, RequestToken, uint64_t) noexcept -> Status { return Status::Ok; };
                auto s2 = [](void*, RequestToken, Status) noexcept {};
                CHECK(BeginRequest(host.self, {nullptr, d2, s2, nullptr}, nested) == Status::Reentrant);
                AssertBoundaryReentrant(host.self);
            };
            RequestToken req{};
            CHECK(BeginRequest(h.self, {&h, deliver, settle, nullptr}, req) == Status::Ok);
            CHECK(CancelRequest(req) == Status::Ok);
            CHECK(h.settleCalls == 1);

            return h.pendingReturnTest ? Status::Pending : Status::Ok;
        }

        static Status Submit(void* ctx, FrameToken token) noexcept {
            auto& h = *static_cast<ReentrantHost*>(ctx);
            ++h.submitCalls;
            AssertBoundaryReentrant(h.self);
            AssertBoundaryReentrant(h.peerToken);
            CHECK(RouteInput(token, {}) == Status::Conflict);
            RequestToken req{};
            auto d = [](void*, RequestToken, uint64_t) noexcept -> Status { return Status::Ok; };
            auto s = [](void*, RequestToken, Status) noexcept {};
            CHECK(BeginRequest(h.self, {nullptr, d, s, nullptr}, req) == Status::Reentrant);
            if (h.stopInSubmit) {
                // RequestStop inside submit is allowed and promotes submit failure to terminal.
                CHECK(RequestStop(h.self) == Status::Ok);
                return Status::Pending; // Pending from synchronous submit becomes Invalid.
            }
            return Status::Ok;
        }
    };

    ReentrantHost host{};
    host.peerToken = peer.token;
    const RuntimeConfig cfg{&host, ReentrantHost::Lifecycle};
    CHECK(CreateRuntime(kRuntimeVersion, sizeof(RuntimeConfig), &cfg, host.self) == Status::Ok);
    CHECK(Start(host.self) == Status::Pending);
    CHECK(Pump(host.self) == Status::Ok); // Runs Stage::Poll -> Ready

    const FrameMaintenance maint{&host, ReentrantHost::Prepare, ReentrantHost::Publish};
    CHECK(BindMaintenance(host.self, kMaintenanceVersion, sizeof(FrameMaintenance), &maint) == Status::Ok);
    // Ready Pump invokes prepare with frameId == 0.
    CHECK(Pump(host.self) == Status::Ok);
    CHECK(host.prepareCalls == 1);

    CHECK(SetFocus(host.self, true) == Status::Ok);
    InputState inState{};
    CHECK(QueryInput(host.self, inState) == Status::Ok);
    uint64_t serial = 0;
    CHECK(QueueInput(host.self, {inState.generation, InputKind::Press, 5, false}, serial) == Status::Ok);

    // Run Frame 1 with clean Game + Submit.
    FrameToken f1{};
    CHECK(BeginFrame(host.self, {1000, true}, f1) == Status::Ok);
    CHECK(DispatchFrame(host.self, f1, {&host, ReentrantHost::Game, ReentrantHost::Submit}) == Status::Ok);
    FrameReport rep1{};
    CHECK(EndFrame(host.self, f1, rep1) == Status::Ok);
    CHECK(rep1.entered && rep1.closed && rep1.submitted);
    CHECK(host.prepareCalls == 2 && host.publishCalls == 1 && host.gameCalls == 1 && host.submitCalls == 1);

    // Run Frame 2 where Submit calls RequestStop + returns Pending (normalized to Invalid, terminal).
    host.stopInSubmit = true;
    host.settleCalls = 0;
    FrameToken f2{};
    CHECK(BeginFrame(host.self, {2000, true}, f2) == Status::Ok);
    CHECK(DispatchFrame(host.self, f2, {&host, ReentrantHost::Game, ReentrantHost::Submit}) == Status::Ok);
    FrameReport rep2{};
    CHECK(EndFrame(host.self, f2, rep2) == Status::Invalid);
    CHECK(rep2.entered && rep2.closed && !rep2.submitted && rep2.firstError == Status::Invalid);

    RuntimeInfo info{};
    CHECK(QueryRuntime(host.self, info) == Status::Ok);
    CHECK(info.state == RuntimeState::Stopping && info.stopRequested);
    RuntimeFailures failures{};
    CHECK(QueryFailures(host.self, kFailureVersion, sizeof(RuntimeFailures), &failures) == Status::Ok);
    CHECK(failures.first.point == FailurePoint::Submit && failures.first.status == Status::Invalid);

    CHECK(Pump(host.self) == Status::Ok); // Runs Cancel -> Drain -> Cleanup -> Stopped
    CHECK(Release(host.self) == Status::Ok);
    CHECK(host.stageMask == ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4)));

    peer.StopAndRelease();
    CHECK(g_totalAllocs.load(std::memory_order_relaxed) == allocsBefore);
    VerifyCleanBaseline("TestReentrantTickAndStopRejection");
    ++g_testsPassed;
}

// ---------------------------------------------------------------------------
// Test 4: Cross-Thread WrongThread & Worker-Thread PostCompletion Cutoff/Order
// ---------------------------------------------------------------------------
void TestCrossThreadAndWorkerPostCompletion() noexcept {
    SimpleHost host{};
    host.CreateAndStart();

    struct DeliveryTracker {
        uint64_t deliveredSerials[kRequestCapacity]{};
        uint64_t deliveredValues[kRequestCapacity]{};
        uint32_t deliveredCount = 0;
        uint32_t settledOk = 0;
        uint32_t settledStale = 0;
        uint32_t settledCancelled = 0;
        uint64_t staleSerial = 0;
        bool gameRan = false;
        uint32_t deliveriesBeforeGame = 0;

        static bool Alive(void* ctx, RequestToken req) noexcept {
            auto& t = *static_cast<DeliveryTracker*>(ctx);
            return req.serial != t.staleSerial;
        }

        static Status Deliver(void* ctx, RequestToken req, uint64_t value) noexcept {
            auto& t = *static_cast<DeliveryTracker*>(ctx);
            CHECK(!t.gameRan);
            CHECK(t.deliveredCount < kRequestCapacity);
            t.deliveredSerials[t.deliveredCount] = req.serial;
            t.deliveredValues[t.deliveredCount] = value;
            ++t.deliveredCount;
            return Status::Ok;
        }

        static void Settle(void* ctx, RequestToken, Status st) noexcept {
            auto& t = *static_cast<DeliveryTracker*>(ctx);
            if (st == Status::Ok) {
                ++t.settledOk;
            } else if (st == Status::Stale) {
                ++t.settledStale;
            } else if (st == Status::Cancelled) {
                ++t.settledCancelled;
            } else {
                CHECK(false);
            }
        }
    };

    DeliveryTracker tracker{};
    const CompletionSink sink{&tracker, DeliveryTracker::Deliver, DeliveryTracker::Settle, DeliveryTracker::Alive};

    // Allocate all kRequestCapacity (32) requests and verify 33rd returns Capacity.
    RequestToken reqs[kRequestCapacity]{};
    for (uint32_t i = 0; i < kRequestCapacity; ++i) {
        CHECK(BeginRequest(host.token, sink, reqs[i]) == Status::Ok);
        CHECK(reqs[i].runtime == host.token && reqs[i].serial == i + 1);
    }
    RequestToken overflowReq{host.token, 999};
    CHECK(BeginRequest(host.token, sink, overflowReq) == Status::Capacity);
    CHECK(overflowReq == RequestToken{});

    // Mark request index 2 (serial 3) as dead (alive() == false -> settles Stale without deliver).
    tracker.staleSerial = reqs[2].serial;

    // Spawn worker thread: verify WrongThread on all owner-only APIs AND post 8 completions in reverse order.
    std::atomic<uint32_t> workerFailures{0};
    const RuntimeToken tok = host.token;
    std::thread worker([&]() {
        auto wcheck = [&](bool ok) {
            if (!ok) {
                workerFailures.fetch_add(1, std::memory_order_relaxed);
            }
        };
        RuntimeInfo info{};
        RuntimeFailures fail{};
        FrameToken ft{};
        FrameReport rep{};
        InputState in{};
        InputReceipt rec{};
        RequestToken r{};
        uint64_t ser = 0;
        wcheck(Start(tok) == Status::WrongThread);
        wcheck(Pump(tok) == Status::WrongThread);
        wcheck(QueryRuntime(tok, info) == Status::WrongThread);
        wcheck(QueryFailures(tok, kFailureVersion, sizeof(RuntimeFailures), &fail) == Status::WrongThread);
        wcheck(RequestStop(tok) == Status::WrongThread);
        wcheck(Release(tok) == Status::WrongThread);
        wcheck(BeginFrame(tok, {100, true}, ft) == Status::WrongThread);
        wcheck(RunHeadlessFrame(tok, {100, true}, {}, rep) == Status::WrongThread);
        wcheck(SetFocus(tok, true) == Status::WrongThread);
        wcheck(SetSuspended(tok, true) == Status::WrongThread);
        wcheck(QueryInput(tok, in) == Status::WrongThread);
        wcheck(QueueInput(tok, {1, InputKind::Press, 0, false}, ser) == Status::WrongThread);
        wcheck(TakeInputReceipt(tok, rec) == Status::WrongThread);
        wcheck(BeginRequest(tok, sink, r) == Status::WrongThread);
        wcheck(CancelRequest(reqs[0]) == Status::WrongThread);

        // Post requests 7 down to 0 in reverse order; delivery must preserve exact posting order.
        for (int i = 7; i >= 0; --i) {
            wcheck(PostCompletion(reqs[i], 1000ull + static_cast<uint64_t>(i)) == Status::Ok);
        }
        // Duplicate post on already-posted request must fail with Conflict.
        wcheck(PostCompletion(reqs[0], 9999) == Status::Conflict);
    });
    worker.join();
    CHECK(workerFailures.load(std::memory_order_seq_cst) == 0);

    // Begin frame 1 (captures cutoff at 8 posted completions).
    FrameToken f1{};
    CHECK(BeginFrame(host.token, {1000, true}, f1) == Status::Ok);

    // Post request 8 AFTER BeginFrame (must miss frame 1 cutoff and be delivered on frame 2).
    CHECK(PostCompletion(reqs[8], 8888) == Status::Ok);

    auto gameFn = [](void* ctx, const FrameView&) noexcept -> Status {
        auto& t = *static_cast<DeliveryTracker*>(ctx);
        t.deliveriesBeforeGame = t.deliveredCount;
        t.gameRan = true;
        return Status::Ok;
    };
    CHECK(DispatchFrame(host.token, f1, {&tracker, gameFn, nullptr}) == Status::Ok);
    FrameReport rep1{};
    CHECK(EndFrame(host.token, f1, rep1) == Status::Ok);
    CHECK(tracker.gameRan);
    // 8 posted before cutoff: serial 3 settled Stale, other 7 delivered in reverse posting order (8,7,6,5,4,2,1).
    CHECK(tracker.deliveriesBeforeGame == 7);
    CHECK(tracker.deliveredCount == 7);
    CHECK(tracker.settledOk == 7);
    CHECK(tracker.settledStale == 1);
    const uint64_t expectedSerials[7] = {8, 7, 6, 5, 4, 2, 1};
    const uint64_t expectedValues[7] = {1007, 1006, 1005, 1004, 1003, 1001, 1000};
    for (uint32_t i = 0; i < 7; ++i) {
        CHECK(tracker.deliveredSerials[i] == expectedSerials[i]);
        CHECK(tracker.deliveredValues[i] == expectedValues[i]);
    }

    // Already-settled request cannot be cancelled or re-posted.
    CHECK(CancelRequest(reqs[0]) == Status::Stale);
    CHECK(PostCompletion(reqs[0], 1) == Status::Stale);

    // Frame 2 must now deliver request 8 (serial 9, value 8888) that was posted after frame 1's cutoff.
    tracker.gameRan = false;
    FrameReport rep2{};
    CHECK(RunHeadlessFrame(host.token, {2000, true}, {&tracker, gameFn, nullptr}, rep2) == Status::Ok);
    CHECK(tracker.deliveredCount == 8);
    CHECK(tracker.deliveredSerials[7] == 9);
    CHECK(tracker.deliveredValues[7] == 8888);
    CHECK(tracker.settledOk == 8);

    // Explicitly cancel request 9 (serial 10) while Ready.
    CHECK(CancelRequest(reqs[9]) == Status::Ok);
    CHECK(tracker.settledCancelled == 1);
    CHECK(CancelRequest(reqs[9]) == Status::Stale);

    // Remaining 22 unposted requests (indices 10..31) must all settle Cancelled during Stop -> Pump.
    host.StopAndRelease();
    CHECK(tracker.settledCancelled == 23); // 1 explicit + 22 drained on stop
    CHECK(tracker.settledOk + tracker.settledStale + tracker.settledCancelled == kRequestCapacity);

    // PostCompletion after stop/release returns Stale.
    CHECK(PostCompletion(reqs[31], 555) == Status::Stale);

    VerifyCleanBaseline("TestCrossThreadAndWorkerPostCompletion");
    ++g_testsPassed;
}

// ---------------------------------------------------------------------------
// Test 5: Input Cancellation, Generation Retirement, Capacity & Receipt Order
// ---------------------------------------------------------------------------
void TestInputCancellationAndReceiptOrdering() noexcept {
    const uint64_t allocsBefore = g_totalAllocs.load(std::memory_order_relaxed);
    SimpleHost host{};
    host.CreateAndStart();

    // Unfocused queue fails Unavailable.
    uint64_t serial = 0;
    CHECK(QueueInput(host.token, {1, InputKind::Press, 0, false}, serial) == Status::Unavailable);

    // Focus -> generation 1.
    CHECK(SetFocus(host.token, true) == Status::Ok);
    InputState st{};
    CHECK(QueryInput(host.token, st) == Status::Ok);
    CHECK(st.focused && !st.suspended && st.generation == 1 && st.pressed == 0 && st.captured == 0);

    // Invalid code (>= 64), invalid kind, and wrong generation rejected without changing state.
    CHECK(QueueInput(host.token, {1, InputKind::Press, 64, false}, serial) == Status::Invalid);
    CHECK(QueueInput(host.token, {1, static_cast<InputKind>(99), 0, false}, serial) == Status::Invalid);
    CHECK(QueueInput(host.token, {2, InputKind::Press, 0, false}, serial) == Status::Stale);

    // Queue 4 edges: Press(1), Capture(2), Release(1), Uncapture(2).
    CHECK(QueueInput(host.token, {1, InputKind::Press, 1, false}, serial) == Status::Ok && serial == 1);
    CHECK(QueueInput(host.token, {1, InputKind::Capture, 2, false}, serial) == Status::Ok && serial == 2);
    CHECK(QueryInput(host.token, st) == Status::Ok);
    CHECK(st.pressed == (1ull << 1) && st.captured == (1ull << 2));
    CHECK(QueueInput(host.token, {1, InputKind::Release, 1, false}, serial) == Status::Ok && serial == 3);
    CHECK(QueueInput(host.token, {1, InputKind::Uncapture, 2, false}, serial) == Status::Ok && serial == 4);
    CHECK(QueryInput(host.token, st) == Status::Ok);
    CHECK(st.pressed == 0 && st.captured == 0);

    // Route edges in frame 1: UI consumes even codes (2), Game consumes odd codes (1).
    struct RouteCtx {
        uint32_t uiSeen = 0;
        uint32_t gameSeen = 0;
    };
    auto uiFn = [](void* ctx, const InputEdge& e) noexcept -> bool {
        auto& r = *static_cast<RouteCtx*>(ctx);
        if ((e.code & 1u) == 0) {
            ++r.uiSeen;
            return true;
        }
        return false;
    };
    auto gameRouteFn = [](void* ctx, const InputEdge& e) noexcept {
        auto& r = *static_cast<RouteCtx*>(ctx);
        CHECK((e.code & 1u) == 1u);
        ++r.gameSeen;
    };
    RouteCtx rctx{};
    struct FrameDriver {
        RouteCtx* route;
        bool (*ui)(void*, const InputEdge&) noexcept;
        void (*game)(void*, const InputEdge&) noexcept;
    } driver{&rctx, uiFn, gameRouteFn};

    auto gameCb = [](void* ctx, const FrameView& view) noexcept -> Status {
        auto& d = *static_cast<FrameDriver*>(ctx);
        CHECK(RouteInput(view.token, {d.route, d.ui, d.game}) == Status::Ok);
        return Status::Ok;
    };
    FrameReport rep1{};
    CHECK(RunHeadlessFrame(host.token, {1000, true}, {&driver, gameCb, nullptr}, rep1) == Status::Ok);
    CHECK(rctx.uiSeen == 2 && rctx.gameSeen == 2);

    // Verify FIFO receipts 1..4 with exact FrameToken and Ui/Game classification.
    const InputResult expectedResults[4] = {
        InputResult::Game, InputResult::Ui, InputResult::Game, InputResult::Ui
    };
    for (uint32_t i = 0; i < 4; ++i) {
        InputReceipt rec{};
        CHECK(TakeInputReceipt(host.token, rec) == Status::Ok);
        CHECK(rec.serial == i + 1);
        CHECK(rec.frame == rep1.token);
        CHECK(rec.result == expectedResults[i]);
    }
    InputReceipt empty{};
    CHECK(TakeInputReceipt(host.token, empty) == Status::Pending);

    // Unrouted frame edges must receive InputResult::Ignored at EndFrame.
    CHECK(QueueInput(host.token, {1, InputKind::Press, 7, false}, serial) == Status::Ok && serial == 5);
    FrameReport rep2{};
    CHECK(RunHeadlessFrame(host.token, {2000, true}, {}, rep2) == Status::Ok);
    InputReceipt ign{};
    CHECK(TakeInputReceipt(host.token, ign) == Status::Ok);
    CHECK(ign.serial == 5 && ign.frame == rep2.token && ign.result == InputResult::Ignored);

    // Fill kInputCapacity (64) pending edges, verify 65th fails Capacity, then lose focus to cancel all 64 in FIFO order!
    for (uint32_t i = 0; i < kInputCapacity; ++i) {
        CHECK(QueueInput(host.token, {1, InputKind::Press, i % 64u, false}, serial) == Status::Ok);
        CHECK(serial == 6u + i);
    }
    CHECK(QueueInput(host.token, {1, InputKind::Press, 0, false}, serial) == Status::Capacity);
    CHECK(serial == 0);

    // Losing focus increments generation to 2, clears pressed/captured, and cancels all 64 edges with frameId == 0.
    CHECK(SetFocus(host.token, false) == Status::Ok);
    CHECK(QueryInput(host.token, st) == Status::Ok);
    CHECK(!st.focused && st.generation == 2 && st.pressed == 0 && st.captured == 0);

    // Old generation 1 is permanently rejected even after regaining focus!
    CHECK(SetFocus(host.token, true) == Status::Ok);
    CHECK(QueueInput(host.token, {1, InputKind::Press, 0, false}, serial) == Status::Stale);
    // Receipts are still full (64 unread receipts share the budget), so even generation 2 fails Capacity until drained!
    CHECK(QueueInput(host.token, {2, InputKind::Press, 0, false}, serial) == Status::Capacity);

    for (uint32_t i = 0; i < kInputCapacity; ++i) {
        InputReceipt rec{};
        CHECK(TakeInputReceipt(host.token, rec) == Status::Ok);
        CHECK(rec.serial == 6u + i);
        CHECK(rec.frame.runtime == host.token && rec.frame.frameId == 0);
        CHECK(rec.result == InputResult::Cancelled);
    }
    CHECK(TakeInputReceipt(host.token, empty) == Status::Pending);

    // Now generation 2 succeeds; suspend cancels it, blocks BeginFrame, and resets elapsedNs on resume!
    CHECK(QueueInput(host.token, {2, InputKind::Capture, 1, false}, serial) == Status::Ok);
    CHECK(SetSuspended(host.token, true) == Status::Ok);
    CHECK(SetFocus(host.token, true) == Status::Unavailable);
    FrameToken blocked{};
    CHECK(BeginFrame(host.token, {3000, true}, blocked) == Status::Unavailable);

    InputReceipt suspRec{};
    CHECK(TakeInputReceipt(host.token, suspRec) == Status::Ok);
    CHECK(suspRec.serial == serial && suspRec.frame.frameId == 0 && suspRec.result == InputResult::Cancelled);

    CHECK(SetSuspended(host.token, false) == Status::Ok);
    uint64_t resumedElapsed = UINT64_MAX;
    auto readElapsed = [](void* ctx, const FrameView& view) noexcept -> Status {
        *static_cast<uint64_t*>(ctx) = view.elapsedNs;
        return Status::Ok;
    };
    FrameReport rep3{};
    CHECK(RunHeadlessFrame(host.token, {9000, true}, {&resumedElapsed, readElapsed, nullptr}, rep3) == Status::Ok);
    CHECK(resumedElapsed == 0); // Clock reset on first frame after resume!
    FrameReport rep4{};
    CHECK(RunHeadlessFrame(host.token, {9500, true}, {&resumedElapsed, readElapsed, nullptr}, rep4) == Status::Ok);
    CHECK(resumedElapsed == 500);

    host.StopAndRelease();
    CHECK(g_totalAllocs.load(std::memory_order_relaxed) == allocsBefore);
    VerifyCleanBaseline("TestInputCancellationAndReceiptOrdering");
    ++g_testsPassed;
}

// ---------------------------------------------------------------------------
// Test 6: Partial-Failure, Multi-Step Drain, Recoverable Submit & Stop Cleanup
// ---------------------------------------------------------------------------
void TestPartialFailureAndStopCleanupContracts() noexcept {
    const uint64_t allocsBefore = g_totalAllocs.load(std::memory_order_relaxed);

    // Case 6A: Stop before Start (never entered -> Cancel/Drain/Cleanup are NOT called).
    {
        SimpleHost neverStarted{};
        const RuntimeConfig cfg{&neverStarted, SimpleHost::Lifecycle};
        CHECK(CreateRuntime(kRuntimeVersion, sizeof(RuntimeConfig), &cfg, neverStarted.token) == Status::Ok);
        CHECK(RequestStop(neverStarted.token) == Status::Ok);
        CHECK(Pump(neverStarted.token) == Status::Ok);
        CHECK(Release(neverStarted.token) == Status::Ok);
        CHECK(neverStarted.starts == 0 && neverStarted.cancels == 0 && neverStarted.drains == 0 &&
              neverStarted.cleanups == 0);
    }

    // Case 6B: Startup failure (Stage::Start fails) -> must still drain Cancel/Drain/Cleanup before Release.
    {
        SimpleHost startFail{};
        startFail.startResult = Status::Failed;
        startFail.drainPendingLeft = 2;
        startFail.drainErrorLeft = 2;
        startFail.drainErrorCode = Status::Unavailable;
        startFail.cancelResult = Status::Conflict;
        startFail.cleanupResult = Status::Pending; // Pending normalized to Invalid in Cleanup.

        const RuntimeConfig cfg{&startFail, SimpleHost::Lifecycle};
        CHECK(CreateRuntime(kRuntimeVersion, sizeof(RuntimeConfig), &cfg, startFail.token) == Status::Ok);
        CHECK(Start(startFail.token) == Status::Failed);
        CHECK(Release(startFail.token) == Status::Pending);

        // Pump 1 & 2: Cancel runs ONCE on Pump 1, Drain returns Pending twice.
        CHECK(Pump(startFail.token) == Status::Pending);
        CHECK(startFail.cancels == 1 && startFail.drains == 1 && startFail.cleanups == 0);
        CHECK(Pump(startFail.token) == Status::Pending);
        CHECK(startFail.cancels == 1 && startFail.drains == 2 && startFail.cleanups == 0);

        // Pump 3 & 4: Drain returns Unavailable twice (recorded in drainErrors).
        CHECK(Pump(startFail.token) == Status::Unavailable);
        CHECK(Pump(startFail.token) == Status::Unavailable);
        CHECK(Release(startFail.token) == Status::Pending);

        // Pump 5: Drain succeeds, Cleanup runs ONCE (Pending -> Invalid), transitions to Stopped.
        // Return value is first cleanupError (Cancel's Conflict).
        CHECK(Pump(startFail.token) == Status::Conflict);
        CHECK(startFail.cancels == 1 && startFail.drains == 5 && startFail.cleanups == 1);

        RuntimeInfo info{};
        CHECK(QueryRuntime(startFail.token, info) == Status::Ok);
        CHECK(info.state == RuntimeState::Stopped);
        CHECK(info.firstError == Status::Failed && info.failedStage == Stage::Start);
        CHECK(info.cleanupError == Status::Conflict);

        RuntimeFailures f{};
        CHECK(QueryFailures(startFail.token, kFailureVersion, sizeof(RuntimeFailures), &f) == Status::Ok);
        CHECK(f.first.point == FailurePoint::Start && f.first.status == Status::Failed);
        CHECK(f.cancel == Status::Conflict);
        CHECK(f.drain == Status::Unavailable && f.drainErrors == 2 && !f.drainOverflow);
        CHECK(f.cleanup == Status::Invalid);

        CHECK(Release(startFail.token) == Status::Ok);
    }

    // Case 6C: Async Poll failure (Start returns Pending, Poll returns Unavailable).
    {
        SimpleHost pollFail{};
        pollFail.startResult = Status::Pending;
        pollFail.pollResult = Status::Unavailable;
        const RuntimeConfig cfg{&pollFail, SimpleHost::Lifecycle};
        CHECK(CreateRuntime(kRuntimeVersion, sizeof(RuntimeConfig), &cfg, pollFail.token) == Status::Ok);
        CHECK(Start(pollFail.token) == Status::Pending);
        CHECK(Pump(pollFail.token) == Status::Unavailable);
        RuntimeInfo info{};
        CHECK(QueryRuntime(pollFail.token, info) == Status::Ok);
        CHECK(info.state == RuntimeState::Stopping && info.firstError == Status::Unavailable &&
              info.failedStage == Stage::Poll);
        CHECK(Pump(pollFail.token) == Status::Ok);
        CHECK(Release(pollFail.token) == Status::Ok);
    }

    // Case 6D: Recoverable Submit failure keeps runtime Ready and clears lastFrame on next BeginFrame.
    {
        SimpleHost host{};
        host.CreateAndStart();

        bool failSubmit = true;
        auto submitFn = [](void* ctx, FrameToken) noexcept -> Status {
            return *static_cast<bool*>(ctx) ? Status::Unavailable : Status::Ok;
        };

        FrameToken f1{};
        CHECK(BeginFrame(host.token, {1000, true}, f1) == Status::Ok);
        CHECK(DispatchFrame(host.token, f1, {&failSubmit, nullptr, submitFn}) == Status::Ok);
        FrameReport rep1{};
        CHECK(EndFrame(host.token, f1, rep1) == Status::Unavailable);
        CHECK(rep1.closed && !rep1.submitted && rep1.firstError == Status::Unavailable);

        RuntimeInfo info{};
        CHECK(QueryRuntime(host.token, info) == Status::Ok);
        CHECK(info.state == RuntimeState::Ready && !info.stopRequested);
        RuntimeFailures f{};
        CHECK(QueryFailures(host.token, kFailureVersion, sizeof(RuntimeFailures), &f) == Status::Ok);
        CHECK(f.first.point == FailurePoint::None);
        CHECK(f.lastFrame.point == FailurePoint::Submit && f.lastFrame.status == Status::Unavailable &&
              f.lastFrame.frameId == 1);

        // Next frame succeeds and clears lastFrame.
        failSubmit = false;
        FrameToken f2{};
        CHECK(BeginFrame(host.token, {2000, true}, f2) == Status::Ok);
        CHECK(QueryFailures(host.token, kFailureVersion, sizeof(RuntimeFailures), &f) == Status::Ok);
        CHECK(f.lastFrame.point == FailurePoint::None);
        CHECK(DispatchFrame(host.token, f2, {&failSubmit, nullptr, submitFn}) == Status::Ok);
        FrameReport rep2{};
        CHECK(EndFrame(host.token, f2, rep2) == Status::Ok);
        CHECK(rep2.closed && rep2.submitted);

        host.StopAndRelease();
    }

    // Case 6E: Delivery failure stops frame before Game enters and cancels remaining requests.
    {
        SimpleHost host{};
        host.CreateAndStart();

        struct FailDeliveryCtx {
            uint32_t settledFailed = 0;
            uint32_t settledCancelled = 0;
            bool gameEntered = false;
        } dctx{};

        auto failDeliver = [](void*, RequestToken, uint64_t) noexcept -> Status { return Status::Failed; };
        auto settle = [](void* ctx, RequestToken, Status st) noexcept {
            auto& d = *static_cast<FailDeliveryCtx*>(ctx);
            if (st == Status::Failed) {
                ++d.settledFailed;
            } else if (st == Status::Cancelled) {
                ++d.settledCancelled;
            } else {
                CHECK(false);
            }
        };
        RequestToken r1{};
        RequestToken r2{};
        CHECK(BeginRequest(host.token, {&dctx, failDeliver, settle, nullptr}, r1) == Status::Ok);
        CHECK(BeginRequest(host.token, {&dctx, failDeliver, settle, nullptr}, r2) == Status::Ok);
        CHECK(PostCompletion(r1, 1) == Status::Ok);
        CHECK(PostCompletion(r2, 2) == Status::Ok);

        auto gameFn = [](void* ctx, const FrameView&) noexcept -> Status {
            static_cast<FailDeliveryCtx*>(ctx)->gameEntered = true;
            return Status::Ok;
        };
        FrameReport rep{};
        CHECK(RunHeadlessFrame(host.token, {1000, true}, {&dctx, gameFn, nullptr}, rep) == Status::Failed);
        CHECK(!dctx.gameEntered && !rep.entered && rep.closed && rep.firstError == Status::Failed);
        CHECK(dctx.settledFailed == 1 && dctx.settledCancelled == 0);

        RuntimeFailures f{};
        CHECK(QueryFailures(host.token, kFailureVersion, sizeof(RuntimeFailures), &f) == Status::Ok);
        CHECK(f.first.point == FailurePoint::Delivery && f.first.status == Status::Failed &&
              f.first.request == r1.serial);

        // Pump settles the second request as Cancelled and completes stop.
        CHECK(Pump(host.token) == Status::Ok);
        CHECK(dctx.settledCancelled == 1);
        CHECK(Release(host.token) == Status::Ok);
    }

    // Case 6F: Game failure skips submit, cancels queued input, and transitions to Stopping.
    {
        SimpleHost host{};
        host.CreateAndStart();
        CHECK(SetFocus(host.token, true) == Status::Ok);
        uint64_t serial = 0;
        CHECK(QueueInput(host.token, {1, InputKind::Press, 4, false}, serial) == Status::Ok);

        bool submitCalled = false;
        auto gameFail = [](void*, const FrameView&) noexcept -> Status { return Status::Conflict; };
        auto submitFn = [](void* ctx, FrameToken) noexcept -> Status {
            *static_cast<bool*>(ctx) = true;
            return Status::Ok;
        };

        FrameToken ft{};
        CHECK(BeginFrame(host.token, {1000, true}, ft) == Status::Ok);
        CHECK(DispatchFrame(host.token, ft, {&submitCalled, gameFail, submitFn}) == Status::Conflict);
        FrameReport rep{};
        CHECK(EndFrame(host.token, ft, rep) == Status::Conflict);
        CHECK(rep.entered && rep.closed && !rep.submitted && !submitCalled);

        InputReceipt rec{};
        CHECK(TakeInputReceipt(host.token, rec) == Status::Ok);
        CHECK(rec.serial == serial && rec.frame == ft && rec.result == InputResult::Cancelled);

        RuntimeFailures f{};
        CHECK(QueryFailures(host.token, kFailureVersion, sizeof(RuntimeFailures), &f) == Status::Ok);
        CHECK(f.first.point == FailurePoint::Game && f.first.status == Status::Conflict && f.first.frameId == 1);

        CHECK(Pump(host.token) == Status::Ok);
        CHECK(Release(host.token) == Status::Ok);
    }

    CHECK(g_totalAllocs.load(std::memory_order_relaxed) == allocsBefore);
    VerifyCleanBaseline("TestPartialFailureAndStopCleanupContracts");
    ++g_testsPassed;
}

} // namespace

int main() {
    // Verify custom heap tracker itself catches allocation/free symmetry cleanly before runtime tests.
    {
        int* probe = new (std::nothrow) int[8];
        CHECK(probe != nullptr);
        CHECK(g_liveAllocs.load(std::memory_order_seq_cst) == 1);
        CHECK(g_liveBytes.load(std::memory_order_seq_cst) == sizeof(int) * 8);
        delete[] probe;
        VerifyCleanBaseline("HeapTrackerSelfCheck");
    }

    const uint64_t allocsBeforeSingleThreaded = g_totalAllocs.load(std::memory_order_seq_cst);
    TestDualAndMultiInstanceIsolation();
    TestStaleTokenAndAbiValidation();
    TestReentrantTickAndStopRejection();
    TestInputCancellationAndReceiptOrdering();
    TestPartialFailureAndStopCleanupContracts();
    const uint64_t runtimeHeapAllocs = g_totalAllocs.load(std::memory_order_seq_cst) - allocsBeforeSingleThreaded;
    CHECK(runtimeHeapAllocs == 0);

    // Cross-thread test uses std::thread (may perform balanced OS thread wrapper alloc/free).
    TestCrossThreadAndWorkerPostCompletion();
    VerifyCleanBaseline("FinalExit");

    uint64_t totalReservations = 0;
    uint32_t liveSlots = 0;
#if defined(NOVA_RUNTIME_TESTS) && NOVA_RUNTIME_TESTS
    liveSlots = InspectRuntimeSlots(totalReservations);
#endif
    const uint64_t liveAllocs = g_liveAllocs.load(std::memory_order_seq_cst);
    const uint64_t liveBytes = g_liveBytes.load(std::memory_order_seq_cst);
    CHECK(liveSlots == 0 && liveAllocs == 0 && liveBytes == 0);

    printf("NOVA_RUNTIME_STRESS_CONTRACTS PASS tests=%u assertions=%llu reservations=%llu "
           "liveSlots=%u liveAllocs=%llu liveBytes=%llu runtimeHeapAllocs=%llu\n",
           g_testsPassed, static_cast<unsigned long long>(g_assertions),
           static_cast<unsigned long long>(totalReservations), liveSlots,
           static_cast<unsigned long long>(liveAllocs), static_cast<unsigned long long>(liveBytes),
           static_cast<unsigned long long>(runtimeHeapAllocs));
    return 0;
}
