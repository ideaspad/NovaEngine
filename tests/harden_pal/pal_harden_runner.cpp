// PAL Hardening & Property-Based Regression Suite (tests/harden_pal/)
// Targets: engine/platform/core/host.hpp (IClock, FrameClock, ILifecycle, IInputBridge,
//          ISurfaceProvider, IGlyphRasterizer, PlatformHostServices, Normalize, IVfs,
//          IAsyncVFS, Ticket, HeadlessHost) and EngineApp PAL lifecycle integration.
// Strict ADR-0012 zero-STL C++20 (-Wall -Wextra -Werror -fno-rtti -fno-exceptions).

#include <kernel.hpp>

#include <limits>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

namespace nova::harden_pal {
namespace {

// ============================================================================
// Deterministic Incremental FNV-1a64 Stream & Check Harness
// ============================================================================
struct HashStream {
    uint64_t state = kFnvOffsetBasis64;

    void MixByte(uint8_t value) noexcept {
        state ^= static_cast<uint64_t>(value);
        state *= kFnvPrime64;
    }

    void MixBytes(const void* data, size_t size) noexcept {
        const uint8_t* bytes = static_cast<const uint8_t*>(data);
        if (bytes == nullptr) {
            return;
        }
        for (size_t i = 0; i < size; ++i) {
            MixByte(bytes[i]);
        }
    }

    void MixU64(uint64_t value) noexcept {
        for (uint32_t i = 0; i < 8; ++i) {
            MixByte(static_cast<uint8_t>((value >> (i * 8u)) & UINT64_C(0xFF)));
        }
    }

    void MixU32(uint32_t value) noexcept {
        for (uint32_t i = 0; i < 4; ++i) {
            MixByte(static_cast<uint8_t>((value >> (i * 8u)) & 0xFFu));
        }
    }

    void MixBool(bool value) noexcept {
        MixByte(value ? 1u : 0u);
    }

    void MixDouble(double value) noexcept {
        if (value == 0.0) {
            value = 0.0;
        }
        uint64_t bits = 0;
        memcpy(&bits, &value, sizeof(bits));
        MixU64(bits);
    }

    void MixString(StringView view) noexcept {
        MixU64(static_cast<uint64_t>(view.Size()));
        MixBytes(view.Data(), view.Size());
    }
};

struct SuiteCounters {
    uint64_t checks = 0;
    uint64_t failures = 0;
    HashStream hash;
};

#define PAL_CHECK(suite, cond, msg)                                                                                    \
    do {                                                                                                               \
        ++(suite).checks;                                                                                              \
        if (!(cond)) {                                                                                                 \
            ++(suite).failures;                                                                                        \
            fprintf(stderr, "FAIL [%s:%d] %s\n", __FILE__, __LINE__, msg);                                             \
        }                                                                                                              \
    } while (false)

// ============================================================================
// Tracked Foundation Allocator with Deterministic OOM Injection
// ============================================================================
class TrackedAllocator final : public IAllocator {
public:
    TrackedAllocator(MemoryAccounting& accounting, MemoryDomainId domain) noexcept
        : m_accounting(accounting), m_domain(domain) {}

    [[nodiscard]] uint64_t InstanceId() const noexcept override {
        return m_heap.InstanceId();
    }

    [[nodiscard]] AllocatorContext Context() noexcept {
        return MakeAllocatorContext(*this);
    }

    void ArmFailAfter(uint32_t successBeforeFail) noexcept {
        m_failArmed = true;
        m_failCountdown = successBeforeFail;
    }

    void DisarmFail() noexcept {
        m_failArmed = false;
        m_failCountdown = 0;
    }

    void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        if (m_failArmed) {
            if (m_failCountdown == 0) {
                m_failArmed = false;
                ++m_oomInjected;
                (void)m_accounting.OnAllocateFailed(m_domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                    ErrorCode::OutOfMemory);
                return nullptr;
            }
            --m_failCountdown;
        }
        void* ptr = m_heap.Allocate(sizeBytes, alignment);
        if (!ptr) {
            (void)m_accounting.OnAllocateFailed(m_domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::OutOfMemory);
            return nullptr;
        }
        (void)m_accounting.OnAllocate(m_domain, static_cast<uint64_t>(sizeBytes), static_cast<uint64_t>(sizeBytes));
        return ptr;
    }

    bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        const bool ok = m_heap.Deallocate(ptr, sizeBytes, alignment);
        if (ok) {
            (void)m_accounting.OnFree(m_domain, static_cast<uint64_t>(sizeBytes), static_cast<uint64_t>(sizeBytes));
        }
        return ok;
    }

    [[nodiscard]] uint64_t ActiveCount() const noexcept { return m_heap.ActiveCount(); }
    [[nodiscard]] uint64_t ActiveBytes() const noexcept { return m_heap.ActiveBytes(); }
    [[nodiscard]] uint64_t TotalAllocs() const noexcept { return m_heap.TotalAllocationCount(); }
    [[nodiscard]] uint64_t TotalFrees() const noexcept { return m_heap.TotalDeallocationCount(); }
    [[nodiscard]] uint64_t InvalidDeallocs() const noexcept { return m_heap.InvalidDeallocationCount(); }
    [[nodiscard]] uint64_t CrossDeallocs() const noexcept { return m_heap.CrossContextDeallocationCount(); }
    [[nodiscard]] uint64_t OomInjected() const noexcept { return m_oomInjected; }

private:
    HeapAllocator m_heap;
    MemoryAccounting& m_accounting;
    MemoryDomainId m_domain = kInvalidMemoryDomain;
    bool m_failArmed = false;
    uint32_t m_failCountdown = 0;
    uint64_t m_oomInjected = 0;
};

void CheckHostHeapClean(SuiteCounters& s, const pal::HeadlessHost& host, const char* label) {
    PAL_CHECK(s, host.heap.ActiveCount() == 0, label);
    PAL_CHECK(s, host.heap.ActiveBytes() == 0, label);
    PAL_CHECK(s, host.heap.TotalAllocationCount() == host.heap.TotalDeallocationCount(), label);
    PAL_CHECK(s, host.heap.InvalidDeallocationCount() == 0, label);
    PAL_CHECK(s, host.heap.CrossContextDeallocationCount() == 0, label);
}

// ============================================================================
// Custom Spy PAL Components for Contract & Matrix Verification
// ============================================================================
class SpyClock final : public pal::IClock {
public:
    double now = 0.0;
    mutable uint64_t calls = 0;

    double NowMonotonicSeconds() const override {
        ++calls;
        return now;
    }
};

class SpySurface final : public pal::ISurfaceProvider {
public:
    uint64_t calls = 0;
    ErrorCode nextError = ErrorCode::Ok;

    Result<void> RequestImage() override {
        ++calls;
        if (nextError == ErrorCode::Ok) {
            return {};
        }
        return Error{nextError, "SpySurface", "injected surface error"};
    }
};

class SpyGlyphRasterizer final : public pal::IGlyphRasterizer {
public:
    uint64_t calls = 0;

    Result<float> MeasureGlyph(uint32_t codepoint) override {
        ++calls;
        if (codepoint == 0 || codepoint > 0x10FFFFu || (codepoint >= 0xD800u && codepoint <= 0xDFFFu)) {
            return Error{ErrorCode::InvalidEncoding, "SpyGlyph", "invalid unicode scalar"};
        }
        return codepoint < 0x80u ? 8.0f : 16.0f;
    }
};

class SpyInputLifecycleHost final : public pal::IClock,
                                    public pal::ILifecycle,
                                    public pal::IInputBridge,
                                    public pal::ISurfaceProvider {
public:
    double now = 0.0;
    pal::CapabilityInfo imageCap{pal::Availability::Available, 1};
    uint64_t pumpCalls = 0;
    uint64_t releaseCalls = 0;
    uint64_t lastReleasedMask = 0;
    uint64_t surfaceRequests = 0;
    ErrorCode surfaceError = ErrorCode::Ok;

    double NowMonotonicSeconds() const override {
        return now;
    }

    pal::CapabilityInfo Query(pal::Capability feature) const override {
        if (feature == pal::Capability::Image) {
            return imageCap;
        }
        if (feature == pal::Capability::Storage) {
            return {pal::Availability::Available, 8};
        }
        if (feature == pal::Capability::Workers) {
            return {pal::Availability::Available, 0};
        }
        if (feature == pal::Capability::Glyph) {
            return {pal::Availability::Available, 1};
        }
        return {};
    }

    void PumpControl() override {
        ++pumpCalls;
    }

    bool Paused() const override {
        return m_paused;
    }

    uint64_t Revision() const override {
        return m_revision;
    }

    Result<void> RequestImage() override {
        ++surfaceRequests;
        if (surfaceError == ErrorCode::Ok) {
            return {};
        }
        return Error{surfaceError, "SpyHost", "surface fault"};
    }

    void ReleaseKeys() override {
        ++releaseCalls;
        lastReleasedMask = m_heldKeys;
        m_heldKeys = 0;
    }

    void PressKey(uint32_t bit) noexcept {
        if (bit < 64u && !m_paused) {
            m_heldKeys |= (UINT64_C(1) << bit);
        }
    }

    void ReleaseKey(uint32_t bit) noexcept {
        if (bit < 64u) {
            m_heldKeys &= ~(UINT64_C(1) << bit);
        }
    }

    uint64_t HeldKeys() const noexcept {
        return m_heldKeys;
    }

    void NotifyPause(bool paused) {
        if (m_paused != paused) {
            m_paused = paused;
            ++m_revision;
            if (paused) {
                ReleaseKeys();
            }
        }
    }

    void BumpRevisionOnly() noexcept {
        ++m_revision;
    }

private:
    bool m_paused = false;
    uint64_t m_revision = 0;
    uint64_t m_heldKeys = 0;
};

// ============================================================================
// Suite 1: PAL Monotonic Clock Guard & FrameClock Epoch Reset Invariants
// ============================================================================
struct ClockSuiteResult {
    SuiteCounters counters;
    uint64_t samples = 0;
};

ClockSuiteResult RunClockSuite(TrackedAllocator& alloc) {
    ClockSuiteResult out;
    SuiteCounters& s = out.counters;

    const double kPosInf = std::numeric_limits<double>::infinity();
    const double kNegInf = -std::numeric_limits<double>::infinity();
    const double kQNaN = std::numeric_limits<double>::quiet_NaN();
    const double kNegNaN = -std::numeric_limits<double>::quiet_NaN();

    auto sampleAndRecord = [&](pal::FrameClock& clk, const pal::PlatformHostServices& svc) -> double {
        const double dt = clk.Sample(svc);
        ++out.samples;
        PAL_CHECK(s, isfinite(dt) != 0, "FrameClock::Sample must always return finite double");
        PAL_CHECK(s, dt >= 0.0, "FrameClock::Sample must never return negative delta");
        s.hash.MixDouble(dt);
        return dt;
    };

    // 1A. Non-finite samples BEFORE first finite anchor must not corrupt startup state.
    {
        pal::HeadlessHost host;
        pal::PlatformHostServices svc = host.Services();
        pal::FrameClock clock;

        const double badStart[] = {kQNaN, kNegNaN, kPosInf, kNegInf};
        for (double bad : badStart) {
            host.now = bad;
            PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "Non-finite pre-start sample must return 0");
        }
        // First valid finite sample anchors m_last and MUST return 0 (not delta from 0 or NaN).
        host.now = 42.5;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "First finite sample after NaN/Inf must anchor cleanly");
        host.now = 42.625;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.125, "Delta after clean anchor must be exact 0.125");
        CheckHostHeapClean(s, host, "Suite 1A host heap clean");
    }

    // 1B. Negative initial timestamps & -0.0 normalization.
    {
        pal::HeadlessHost host;
        pal::PlatformHostServices svc = host.Services();
        pal::FrameClock clock;

        host.now = -128.5;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "Negative initial anchor returns 0");
        host.now = -128.25;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.25, "Forward step from negative anchor");
        host.now = -128.25;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "Equal negative timestamp returns 0");
        host.now = -128.5;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "Backward jump into deeper negative returns 0");
        host.now = -0.0;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 128.25, "Step from -128.25 to -0.0");
        host.now = 0.0;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "Step from -0.0 to +0.0 is zero");
        CheckHostHeapClean(s, host, "Suite 1B host heap clean");
    }

    // 1C. Monotonic high-water mark guard under backward jumps, partial recovery & mid-run NaN/Inf.
    {
        pal::HeadlessHost host;
        pal::PlatformHostServices svc = host.Services();
        pal::FrameClock clock;

        host.now = 100.0;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "Anchor at 100.0");
        host.now = 100.5;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.5, "Advance to 100.5");

        // Backward jumps of varying magnitudes must preserve high-water mark 100.5.
        const double backwardSeq[] = {100.5 - (1.0 / 1024.0), 100.0, 99.0, 0.0, -500.0, 50.0, 100.25, 100.5};
        for (double ts : backwardSeq) {
            host.now = ts;
            PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "Below/equal high-water mark must yield 0");
        }

        // Inject NaN/Inf mid-stream -> must NOT alter high-water mark 100.5.
        const double midGlitches[] = {kQNaN, kPosInf, kNegInf, kNegNaN};
        for (double bad : midGlitches) {
            host.now = bad;
            PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "Mid-stream non-finite must return 0");
        }

        // Still below high-water mark -> still 0.
        host.now = 100.25;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "Post-NaN below high-water mark still 0");

        // Cross high-water mark -> exact delta from 100.5!
        host.now = 100.75;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.25, "Crossing preserved high-water mark yields exact delta");

        // Sub-millisecond dyadic increments and large jump.
        host.now = 100.75 + (1.0 / 1024.0);
        PAL_CHECK(s, sampleAndRecord(clock, svc) == (1.0 / 1024.0), "Exact 1/1024s dyadic increment");
        host.now = 100.75 + (1.0 / 1024.0) + 1048576.0;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 1048576.0, "Large finite jump preserves exact delta");
        CheckHostHeapClean(s, host, "Suite 1C host heap clean");
    }

    // 1D. Pause/resume epoch resets, quick toggle without intermediate sample, and post-resume NaN guard.
    {
        pal::HeadlessHost host;
        pal::PlatformHostServices svc = host.Services();
        pal::FrameClock clock;

        host.now = 200.0;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "Initial anchor 200.0");
        host.now = 200.25;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.25, "Normal step 0.25");

        // Pause -> huge forward & backward jumps while paused must all yield 0.
        host.NotifyPause(true);
        host.now = 5000.0;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "Sample while paused returns 0");
        host.now = 12.0;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "Backward sample while paused returns 0");
        host.now = 9999.0;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "Forward sample while paused returns 0");

        // Resume -> first sample is NaN (must NOT consume the revision reset!).
        host.NotifyPause(false);
        host.now = kQNaN;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "Post-resume NaN returns 0");
        host.now = kPosInf;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "Post-resume +Inf returns 0");

        // First finite sample after resume + NaN MUST STILL reset epoch (even with huge jump or backward jump!).
        host.now = 10.0; // Backward relative to 200.25 and 9999.0!
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "First finite post-resume sample anchors new epoch at 10.0");
        host.now = 10.125;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.125, "Next sample after new epoch computes exact delta");

        // Quick toggle pause->resume with NO Sample in between + huge time jump (+3600s).
        host.NotifyPause(true);
        host.now = 1800.0;
        host.NotifyPause(false);
        host.now = 3610.125;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "Quick pause+resume without Sample still resets epoch");
        host.now = 3610.375;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.25, "Delta after quick toggle epoch reset");

        CheckHostHeapClean(s, host, "Suite 1D host heap clean");
    }

    // 1E. Custom ILifecycle revision bump without pausing + EngineApp Tick clamping / NaN guard.
    {
        pal::HeadlessHost baseHost;
        SpyInputLifecycleHost spy;
        pal::PlatformHostServices svc = baseHost.Services();
        svc.clock = &spy;
        svc.lifecycle = &spy;
        svc.input = &spy;
        svc.memory = &alloc;

        pal::FrameClock clock;
        spy.now = 50.0;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "Spy initial anchor");
        spy.now = 50.5;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.5, "Spy normal delta");

        // Bump revision without pausing (e.g. host clock rebase).
        spy.BumpRevisionOnly();
        spy.now = 1.0;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.0, "Revision bump without pause resets epoch");
        spy.now = 1.25;
        PAL_CHECK(s, sampleAndRecord(clock, svc) == 0.25, "Delta after revision-only epoch reset");

        // EngineApp integration: non-finite Tick rejected, negative Tick clamped, maxFrameDelta & maxSubSteps clamp.
        const uint64_t allocBefore = alloc.ActiveCount();
        Unique<EngineApp> app = MakeUnique<EngineApp>(
            alloc.Context(),
            EngineConfig{.fixedDeltaSeconds = 0.125, .maxFrameDelta = 0.25, .maxSubSteps = 2, .headless = true});
        PAL_CHECK(s, static_cast<bool>(app), "Allocate EngineApp");
        PAL_CHECK(s, app->Inject(svc).IsOk() && app->Initialize().IsOk(), "Initialize EngineApp");

        PAL_CHECK(s, app->Tick(kQNaN).Code() == ErrorCode::InvalidArgument, "EngineApp::Tick(NaN) rejected");
        PAL_CHECK(s, app->Tick(kPosInf).Code() == ErrorCode::InvalidArgument, "EngineApp::Tick(+Inf) rejected");
        PAL_CHECK(s, app->Tick(kNegInf).Code() == ErrorCode::InvalidArgument, "EngineApp::Tick(-Inf) rejected");
        PAL_CHECK(s, app->CurrentTick() == 0, "Rejected non-finite ticks did not advance tick");

        // Negative dt clamped to 0.
        PAL_CHECK(s, app->Tick(-5.0).IsOk() && app->CurrentTick() == 0, "Negative dt clamped to 0");

        // Huge real dt (1.25s) clamped to maxFrameDelta (0.25s -> 2 fixed ticks, 1.0s dropped).
        spy.now = 2.5; // delta = 1.25s
        const double sampled = sampleAndRecord(clock, svc);
        PAL_CHECK(s, sampled == 1.25, "Sampled delta 1.25s");
        PAL_CHECK(s, app->Tick(sampled).IsOk(), "EngineApp::Tick(1.25s) ok");
        PAL_CHECK(s, app->CurrentTick() == 2, "Clamped to 2 fixed ticks");
        PAL_CHECK(s, app->DroppedBacklogSeconds() == 1.0, "Dropped backlog exactly 1.0s");
        s.hash.MixU64(app->CurrentTick());
        s.hash.MixDouble(app->DroppedBacklogSeconds());

        app->Shutdown();
        app.Reset();
        PAL_CHECK(s, alloc.ActiveCount() == allocBefore, "Suite 1E zero allocator leak");
        CheckHostHeapClean(s, baseHost, "Suite 1E baseHost heap clean");
    }

    return out;
}

// ============================================================================
// Suite 2: Duplicate Suspend/Resume, PlatformHostServices & Surface Guard
// ============================================================================
struct LifecycleSuiteResult {
    SuiteCounters counters;
    uint64_t transitions = 0;
};

LifecycleSuiteResult RunLifecycleSuite(TrackedAllocator& alloc) {
    LifecycleSuiteResult out;
    SuiteCounters& s = out.counters;

    // 2A. Exhaustive 2^5 = 32 subsets of required PlatformHostServices fields.
    {
        pal::HeadlessHost host;
        const pal::PlatformHostServices full = host.Services();
        for (uint32_t mask = 0; mask < 32u; ++mask) {
            pal::PlatformHostServices candidate{};
            if ((mask & (1u << 0)) != 0u) {
                candidate.clock = full.clock;
            }
            if ((mask & (1u << 1)) != 0u) {
                candidate.memory = &alloc;
            }
            if ((mask & (1u << 2)) != 0u) {
                candidate.vfs = full.vfs;
            }
            if ((mask & (1u << 3)) != 0u) {
                candidate.io = full.io;
            }
            if ((mask & (1u << 4)) != 0u) {
                candidate.lifecycle = full.lifecycle;
            }
            const Result<void> v = candidate.Validate();
            const bool expectOk = (mask == 31u);
            PAL_CHECK(s, v.IsOk() == expectOk, "Validate() must require all 5 mandatory host services");
            if (!expectOk) {
                PAL_CHECK(s, v.Code() == ErrorCode::MissingDependency, "Missing required service -> MissingDependency");
            }
            s.hash.MixU32(mask);
            s.hash.MixU32(static_cast<uint32_t>(v.Code()));

            // Also verify EngineApp::Inject & Initialize enforce identical validation.
            Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), EngineConfig{.headless = true});
            PAL_CHECK(s, static_cast<bool>(app), "Allocate EngineApp for mask check");
            const Result<void> inj = app->Inject(candidate);
            PAL_CHECK(s, inj.IsOk() == expectOk, "EngineApp::Inject matches Validate()");
            if (!expectOk) {
                PAL_CHECK(s, app->Initialize().Code() == ErrorCode::MissingDependency,
                          "EngineApp::Initialize rejects partial host services");
            } else {
                PAL_CHECK(s, app->Initialize().IsOk(), "EngineApp::Initialize succeeds on complete services");
                app->Shutdown();
            }
        }
        CheckHostHeapClean(s, host, "Suite 2A host heap clean");
    }

    // 2B. Exhaustive 2^3 = 8 combinations of optional fields (surface, input, rasterizer).
    {
        pal::HeadlessHost host;
        SpySurface spySurface;
        SpyGlyphRasterizer spyGlyph;
        for (uint32_t mask = 0; mask < 8u; ++mask) {
            pal::PlatformHostServices svc = host.Services();
            svc.surface = ((mask & 1u) != 0u) ? static_cast<pal::ISurfaceProvider*>(&spySurface) : nullptr;
            svc.input = ((mask & 2u) != 0u) ? static_cast<pal::IInputBridge*>(&host) : nullptr;
            svc.rasterizer = ((mask & 4u) != 0u) ? static_cast<pal::IGlyphRasterizer*>(&spyGlyph) : nullptr;
            PAL_CHECK(s, svc.Validate().IsOk(), "Optional host services may be null or non-null");
            s.hash.MixU32(mask);
        }
    }

    // 2C. Exhaustive PlatformHostServices::RequestImage() & Capability query matrix.
    {
        pal::HeadlessHost host;
        PAL_CHECK(s, host.Query(pal::Capability::Image).status == pal::Availability::Unsupported &&
                         host.Query(pal::Capability::Image).value == 0,
                  "Headless Image capability is Unsupported/0");
        PAL_CHECK(s, host.Query(pal::Capability::Glyph).status == pal::Availability::Unavailable &&
                         host.Query(pal::Capability::Glyph).value == 0,
                  "Headless Glyph capability is Unavailable/0");
        PAL_CHECK(s, host.Query(pal::Capability::Storage).status == pal::Availability::Available &&
                         host.Query(pal::Capability::Storage).value == 8,
                  "Headless Storage capability is Available/8");
        PAL_CHECK(s, host.Query(pal::Capability::Workers).status == pal::Availability::Available &&
                         host.Query(pal::Capability::Workers).value == 0,
                  "Headless Workers capability is Available/0");
        PAL_CHECK(s, host.Query(static_cast<pal::Capability>(99)).status == pal::Availability::Unsupported &&
                         host.Query(static_cast<pal::Capability>(99)).value == 0,
                  "Out-of-range Capability enum returns default Unsupported/0");

        SpyInputLifecycleHost spy;
        SpySurface surface;
        pal::PlatformHostServices svc = host.Services();

        // lifecycle == nullptr -> MissingDependency, surface NOT called.
        svc.lifecycle = nullptr;
        svc.surface = &surface;
        PAL_CHECK(s, svc.RequestImage().Code() == ErrorCode::MissingDependency && surface.calls == 0,
                  "RequestImage without lifecycle -> MissingDependency");

        // Image Unsupported (even with non-null surface) -> UnsupportedPlatform, surface NOT called.
        svc.lifecycle = &spy;
        spy.imageCap = {pal::Availability::Unsupported, 0};
        PAL_CHECK(s, svc.RequestImage().Code() == ErrorCode::UnsupportedPlatform && surface.calls == 0,
                  "RequestImage Unsupported -> UnsupportedPlatform without touching surface");

        // Image Unavailable (even with non-null surface) -> SurfaceLost, surface NOT called.
        spy.imageCap = {pal::Availability::Unavailable, 0};
        PAL_CHECK(s, svc.RequestImage().Code() == ErrorCode::SurfaceLost && surface.calls == 0,
                  "RequestImage Unavailable -> SurfaceLost without touching surface");

        // Image Available, surface == nullptr -> SurfaceLost.
        spy.imageCap = {pal::Availability::Available, 1};
        svc.surface = nullptr;
        PAL_CHECK(s, svc.RequestImage().Code() == ErrorCode::SurfaceLost,
                  "RequestImage Available with null surface -> SurfaceLost");

        // Image Available, surface != nullptr -> delegates and preserves Ok / SurfaceLost / DeviceLost.
        svc.surface = &surface;
        surface.nextError = ErrorCode::Ok;
        PAL_CHECK(s, svc.RequestImage().IsOk() && surface.calls == 1, "RequestImage Ok delegates once");
        surface.nextError = ErrorCode::SurfaceLost;
        PAL_CHECK(s, svc.RequestImage().Code() == ErrorCode::SurfaceLost && surface.calls == 2,
                  "RequestImage preserves SurfaceLost");
        surface.nextError = ErrorCode::DeviceLost;
        PAL_CHECK(s, svc.RequestImage().Code() == ErrorCode::DeviceLost && surface.calls == 3,
                  "RequestImage preserves DeviceLost");
        // 2C-b. PlatformHostServices layout invariant & capability alignment (ValidateCapability + MeasureGlyph).
        static_assert(sizeof(pal::PlatformHostServices) == 8u * sizeof(void*),
                      "PlatformHostServices must preserve 8-pointer layout");
        {
            SpyGlyphRasterizer glyphSpy;
            pal::PlatformHostServices capSvc = host.Services();
            capSvc.lifecycle = nullptr;
            capSvc.rasterizer = &glyphSpy;
            PAL_CHECK(s, capSvc.ValidateCapability(pal::Capability::Glyph).Code() == ErrorCode::MissingDependency,
                      "ValidateCapability without lifecycle -> MissingDependency");
            PAL_CHECK(s, capSvc.MeasureGlyph('A').Code() == ErrorCode::MissingDependency && glyphSpy.calls == 0,
                      "MeasureGlyph without lifecycle does not call rasterizer");

            // HeadlessHost reports Glyph=Unavailable -> InvalidState (distinct from UnsupportedPlatform), no call.
            capSvc.lifecycle = &host;
            PAL_CHECK(s, capSvc.ValidateCapability(pal::Capability::Glyph).Code() == ErrorCode::InvalidState,
                      "Headless Glyph Unavailable -> InvalidState");
            PAL_CHECK(s, capSvc.MeasureGlyph('A').Code() == ErrorCode::InvalidState && glyphSpy.calls == 0,
                      "MeasureGlyph Unavailable does not touch rasterizer");
            PAL_CHECK(s, capSvc.ValidateCapability(pal::Capability::Image).Code() == ErrorCode::UnsupportedPlatform,
                      "Headless Image Unsupported -> UnsupportedPlatform");
            PAL_CHECK(s, capSvc.ValidateCapability(pal::Capability::Storage).IsOk(),
                      "Headless Storage Available with vfs -> Ok");
            capSvc.vfs = nullptr;
            PAL_CHECK(s, capSvc.ValidateCapability(pal::Capability::Storage).Code() == ErrorCode::MissingDependency,
                      "Storage Available with null vfs -> MissingDependency (forbids fake success)");
            capSvc.vfs = &host;

            // SpyHost reports Glyph=Available: null rasterizer MUST fail (never fake success!), non-null delegates!
            capSvc.lifecycle = &spy;
            capSvc.rasterizer = nullptr;
            PAL_CHECK(s, capSvc.ValidateCapability(pal::Capability::Glyph).Code() == ErrorCode::MissingDependency,
                      "Glyph Available with null rasterizer -> MissingDependency");
            PAL_CHECK(s, capSvc.MeasureGlyph('A').Code() == ErrorCode::MissingDependency,
                      "MeasureGlyph Available with null rasterizer -> MissingDependency");
            capSvc.rasterizer = &glyphSpy;
            PAL_CHECK(s, capSvc.ValidateCapability(pal::Capability::Glyph).IsOk(),
                      "Glyph Available with wired rasterizer -> Ok");
            const Result<float> gWidth = capSvc.MeasureGlyph(0x4E2Du);
            PAL_CHECK(s, gWidth.IsOk() && gWidth.Value() == 16.0f && glyphSpy.calls == 1,
                      "MeasureGlyph delegates to wired rasterizer once");
            PAL_CHECK(s, capSvc.MeasureGlyph(0u).Code() == ErrorCode::InvalidEncoding && glyphSpy.calls == 2,
                      "MeasureGlyph preserves rasterizer InvalidEncoding");
            s.hash.MixU64(glyphSpy.calls);
        }
        s.hash.MixU64(surface.calls);
    }

    // 2D. Duplicate suspend/resume idempotence & EngineApp accumulator/clock interaction.
    {
        pal::HeadlessHost host;
        pal::PlatformHostServices svc = host.Services();
        svc.memory = &alloc;
        pal::FrameClock clock;

        PAL_CHECK(s, !host.Paused() && host.Revision() == 0 && host.releases == 0, "Initial host lifecycle state");

        // Duplicate resume from initial running state -> 0 transitions, 0 key releases!
        for (unsigned i = 0; i < 6; ++i) {
            host.NotifyPause(false);
        }
        PAL_CHECK(s, !host.Paused() && host.Revision() == 0 && host.releases == 0,
                  "Duplicate NotifyPause(false) at startup is a strict no-op");

        Unique<EngineApp> app = MakeUnique<EngineApp>(
            alloc.Context(),
            EngineConfig{.fixedDeltaSeconds = 0.125, .maxFrameDelta = 0.5, .maxSubSteps = 4, .headless = true});
        PAL_CHECK(s, static_cast<bool>(app) && app->Inject(svc).IsOk() && app->Initialize().IsOk(),
                  "Initialize EngineApp for lifecycle test");

        // Anchor clock and build up partial fractional accumulator (0.0625s < 0.125s).
        host.now = 10.0;
        PAL_CHECK(s, app->Tick(clock.Sample(svc)).IsOk() && app->CurrentTick() == 0, "Anchor at 10.0");
        host.now = 10.0625;
        PAL_CHECK(s, app->Tick(clock.Sample(svc)).IsOk() && app->CurrentTick() == 0, "Accumulate 0.0625s");

        // Suspend once, then duplicate suspend 10 times.
        host.NotifyPause(true);
        ++out.transitions;
        PAL_CHECK(s, host.Paused() && host.Revision() == 1 && host.releases == 1, "First suspend bumps rev & releases");
        for (unsigned i = 0; i < 10; ++i) {
            host.NotifyPause(true);
        }
        PAL_CHECK(s, host.Paused() && host.Revision() == 1 && host.releases == 1,
                  "Duplicate NotifyPause(true) x10 must not bump rev or re-release keys");

        // While paused: Tick and StepFixedTicks still pump control/IO, do not advance tick, and clear accumulator!
        const uint64_t pumpsBefore = host.pumps;
        host.now = 500.0;
        PAL_CHECK(s, app->Tick(clock.Sample(svc)).IsOk() && app->CurrentTick() == 0, "Tick while paused -> 0 steps");
        PAL_CHECK(s, app->StepFixedTicks(7).IsOk() && app->CurrentTick() == 0, "StepFixedTicks while paused -> 0 steps");
        PAL_CHECK(s, host.pumps == pumpsBefore + 2, "Paused frames still call PumpControl");

        // Resume once, then duplicate resume 10 times.
        host.NotifyPause(false);
        ++out.transitions;
        PAL_CHECK(s, !host.Paused() && host.Revision() == 2 && host.releases == 1,
                  "First resume bumps rev to 2 without releasing keys");
        for (unsigned i = 0; i < 10; ++i) {
            host.NotifyPause(false);
        }
        PAL_CHECK(s, !host.Paused() && host.Revision() == 2 && host.releases == 1,
                  "Duplicate NotifyPause(false) x10 is a strict no-op");

        // First post-resume sample anchors new epoch (no time spike even with +250s jump).
        host.now = 750.0;
        PAL_CHECK(s, app->Tick(clock.Sample(svc)).IsOk() && app->CurrentTick() == 0, "Post-resume epoch anchor");

        // Add 0.0625s -> MUST NOT tick (proving pre-pause 0.0625s accumulator was cleared on pause!).
        host.now = 750.0625;
        PAL_CHECK(s, app->Tick(clock.Sample(svc)).IsOk() && app->CurrentTick() == 0,
                  "Pre-pause fractional accumulator was cleared");

        // Duplicate resume while already live must NOT reset FrameClock epoch!
        host.NotifyPause(false);
        host.NotifyPause(false);
        host.now = 750.125;
        PAL_CHECK(s, app->Tick(clock.Sample(svc)).IsOk() && app->CurrentTick() == 1,
                  "Duplicate resume while live preserves FrameClock epoch and advances tick");

        // Rapid alternating suspend/resume with random duplicates.
        uint64_t expectedRev = host.Revision();
        uint64_t expectedRel = host.releases;
        bool expectedPaused = host.Paused();
        for (unsigned step = 0; step < 64; ++step) {
            const bool nextPaused = ((step % 5u) == 0u || (step % 5u) == 1u);
            host.NotifyPause(nextPaused);
            if (nextPaused != expectedPaused) {
                expectedPaused = nextPaused;
                ++expectedRev;
                ++out.transitions;
                if (nextPaused) {
                    ++expectedRel;
                }
            }
            PAL_CHECK(s, host.Paused() == expectedPaused, "Paused state matches oracle");
            PAL_CHECK(s, host.Revision() == expectedRev, "Revision matches effective transitions");
            PAL_CHECK(s, host.releases == expectedRel, "Releases match effective suspend transitions");
            s.hash.MixU64(host.Revision());
            s.hash.MixU64(host.releases);
            s.hash.MixBool(host.Paused());
        }

        app->Shutdown();
        app.Reset();
        CheckHostHeapClean(s, host, "Suite 2D host heap clean");
    }

    return out;
}

// ============================================================================
// Suite 3: PAL Input Key-Release Guard on Suspend/Resume & Glyph Boundary
// ============================================================================
struct InputSuiteResult {
    SuiteCounters counters;
    uint64_t releases = 0;
};

InputSuiteResult RunInputSuite() {
    InputSuiteResult out;
    SuiteCounters& s = out.counters;

    SpyInputLifecycleHost host;

    // Press a chord of keys while active.
    host.PressKey(0);
    host.PressKey(5);
    host.PressKey(31);
    host.PressKey(63);
    const uint64_t chord = (UINT64_C(1) << 0) | (UINT64_C(1) << 5) | (UINT64_C(1) << 31) | (UINT64_C(1) << 63);
    PAL_CHECK(s, host.HeldKeys() == chord, "Held key chord recorded before suspend");

    // Duplicate resume while live must NOT release held keys.
    host.NotifyPause(false);
    host.NotifyPause(false);
    PAL_CHECK(s, host.HeldKeys() == chord && host.releaseCalls == 0, "Duplicate resume preserves held keys");

    // Suspend releases all held keys synchronously, exactly once.
    host.NotifyPause(true);
    PAL_CHECK(s, host.HeldKeys() == 0 && host.releaseCalls == 1 && host.lastReleasedMask == chord,
              "Suspend calls ReleaseKeys once and clears full key bitmask");

    // Duplicate suspend must NOT re-call ReleaseKeys; presses while paused are ignored.
    host.PressKey(12);
    host.NotifyPause(true);
    host.NotifyPause(true);
    PAL_CHECK(s, host.HeldKeys() == 0 && host.releaseCalls == 1, "Duplicate suspend does not re-fire ReleaseKeys");

    // Resume must NOT spuriously call ReleaseKeys; keys remain released until pressed again.
    host.NotifyPause(false);
    host.NotifyPause(false);
    PAL_CHECK(s, host.HeldKeys() == 0 && host.releaseCalls == 1, "Resume does not call ReleaseKeys or resurrect keys");

    // 50-cycle hold-keys -> suspend -> dup-suspend -> resume -> dup-resume stress.
    for (uint32_t cycle = 0; cycle < 50u; ++cycle) {
        const uint32_t k0 = cycle % 64u;
        const uint32_t k1 = (cycle * 7u + 3u) % 64u;
        host.PressKey(k0);
        host.PressKey(k1);
        const uint64_t expectedMask = (UINT64_C(1) << k0) | (UINT64_C(1) << k1);
        PAL_CHECK(s, host.HeldKeys() == expectedMask, "Keys held in live cycle");

        host.NotifyPause(true);
        host.NotifyPause(true);
        PAL_CHECK(s, host.HeldKeys() == 0, "All keys cleared after suspend");
        PAL_CHECK(s, host.lastReleasedMask == expectedMask, "Released mask matches previously held chord");
        PAL_CHECK(s, host.releaseCalls == static_cast<uint64_t>(cycle) + 2u, "Exact 1:1 release count per suspend");

        host.NotifyPause(false);
        host.NotifyPause(false);
        PAL_CHECK(s, host.HeldKeys() == 0, "No stuck keys after resume");
        s.hash.MixU64(host.lastReleasedMask);
        s.hash.MixU64(host.releaseCalls);
    }
    out.releases = host.releaseCalls;

    // Also verify HeadlessHost::IInputBridge direct polymorphic release and IGlyphRasterizer boundary.
    {
        pal::HeadlessHost headless;
        pal::IInputBridge* bridge = &headless;
        bridge->ReleaseKeys();
        PAL_CHECK(s, headless.releases == 1, "Direct polymorphic IInputBridge::ReleaseKeys");
        headless.NotifyPause(true);
        headless.NotifyPause(true);
        PAL_CHECK(s, headless.releases == 2, "HeadlessHost NotifyPause(true) calls ReleaseKeys once");
        CheckHostHeapClean(s, headless, "Suite 3 headless heap clean");

        SpyGlyphRasterizer glyph;
        pal::IGlyphRasterizer* iface = &glyph;
        Result<float> ascii = iface->MeasureGlyph('A');
        Result<float> cjk = iface->MeasureGlyph(0x4E2Du);
        Result<float> nul = iface->MeasureGlyph(0u);
        Result<float> surrogate = iface->MeasureGlyph(0xD800u);
        Result<float> overflow = iface->MeasureGlyph(0x110000u);
        PAL_CHECK(s, ascii.IsOk() && ascii.Value() == 8.0f, "ASCII glyph measure");
        PAL_CHECK(s, cjk.IsOk() && cjk.Value() == 16.0f, "CJK glyph measure");
        PAL_CHECK(s, nul.Code() == ErrorCode::InvalidEncoding, "NUL codepoint rejected");
        PAL_CHECK(s, surrogate.Code() == ErrorCode::InvalidEncoding, "UTF-16 surrogate rejected");
        PAL_CHECK(s, overflow.Code() == ErrorCode::InvalidEncoding, "Out-of-range codepoint rejected");
        s.hash.MixU64(glyph.calls);
    }

    return out;
}

// ============================================================================
// Suite 4: PAL Path Normalization, Malformed Inputs, OOM & VFS Capacity
// ============================================================================
struct VfsSuiteResult {
    SuiteCounters counters;
    uint64_t malformedRejected = 0;
    uint64_t oomRecovered = 0;
};

VfsSuiteResult RunVfsSuite(TrackedAllocator& alloc) {
    VfsSuiteResult out;
    SuiteCounters& s = out.counters;

    // 4A. Exhaustive malformed path rejection table with exact ErrorCode & 0 leaks.
    {
        struct BadPathCase {
            const char* data;
            size_t len;
            ErrorCode expected;
        };
        const BadPathCase badCases[] = {
            // Encoding / embedded NUL
            {"user://a\0b", 10, ErrorCode::InvalidEncoding},
            {"res://\0", 7, ErrorCode::InvalidEncoding},
            {"user://a/b\0", 11, ErrorCode::InvalidEncoding},
            {"res://\x80", 7, ErrorCode::InvalidEncoding},
            {"res://\xC0\xAF", 8, ErrorCode::InvalidEncoding},
            {"res://\xED\xA0\x80", 9, ErrorCode::InvalidEncoding},
            {"res://\xF4\x90\x80\x80", 10, ErrorCode::InvalidEncoding},
            {"res://\xE2\x82", 8, ErrorCode::InvalidEncoding},
            {"res://\xFE", 7, ErrorCode::InvalidEncoding},
            {"res://\xFF", 7, ErrorCode::InvalidEncoding},
            // Missing or invalid domain
            {"", 0, ErrorCode::InvalidArgument},
            {"res:", 4, ErrorCode::InvalidArgument},
            {"res:/a", 6, ErrorCode::InvalidArgument},
            {"RES://a", 7, ErrorCode::InvalidArgument},
            {"USER://a", 8, ErrorCode::InvalidArgument},
            {"file://a", 8, ErrorCode::InvalidArgument},
            {"http://example/a", 16, ErrorCode::InvalidArgument},
            {"/etc/passwd", 11, ErrorCode::InvalidArgument},
            {"C:/windows/win.ini", 18, ErrorCode::InvalidArgument},
            {"\\\\server\\share\\a", 16, ErrorCode::InvalidArgument},
            // Empty relative / trailing / double slash / traversal
            {"res://", 6, ErrorCode::InvalidArgument},
            {"user://", 7, ErrorCode::InvalidArgument},
            {"res:///x", 8, ErrorCode::InvalidArgument},
            {"user:///x", 9, ErrorCode::InvalidArgument},
            {"res://x/", 8, ErrorCode::InvalidArgument},
            {"user://a/b/", 11, ErrorCode::InvalidArgument},
            {"res://a//b", 10, ErrorCode::InvalidArgument},
            {"user://a///b", 12, ErrorCode::InvalidArgument},
            {"res://..", 8, ErrorCode::InvalidArgument},
            {"user://..", 9, ErrorCode::InvalidArgument},
            {"res://../x", 10, ErrorCode::InvalidArgument},
            {"res://a/..", 10, ErrorCode::InvalidArgument},
            {"res://a/../b", 12, ErrorCode::InvalidArgument},
            {"user://./../x", 13, ErrorCode::InvalidArgument},
            {"res://.", 7, ErrorCode::InvalidArgument},
            {"user://.", 8, ErrorCode::InvalidArgument},
            {"user://a/.", 10, ErrorCode::InvalidArgument},
            {"user://./.", 10, ErrorCode::InvalidArgument},
            // Forbidden segment characters (backslash, colon, control chars)
            {"res://a\\b", 9, ErrorCode::InvalidArgument},
            {"user://\\x", 9, ErrorCode::InvalidArgument},
            {"res://a:b", 9, ErrorCode::InvalidArgument},
            {"user://C:/x", 11, ErrorCode::InvalidArgument},
            {"res://user://x", 14, ErrorCode::InvalidArgument},
            {"user://a\x01" "b", 10, ErrorCode::InvalidArgument},
            {"user://a\tb", 10, ErrorCode::InvalidArgument},
            {"user://a\nb", 10, ErrorCode::InvalidArgument},
            {"user://a\rb", 10, ErrorCode::InvalidArgument},
            {"user://a\x1F" "b", 10, ErrorCode::InvalidArgument},
            {"user://a\x7F" "b", 10, ErrorCode::InvalidArgument},
        };

        const uint64_t activeBefore = alloc.ActiveCount();
        for (const BadPathCase& tc : badCases) {
            const StringView sv(tc.data, tc.len);
            Result<pal::Path> norm = pal::Normalize(sv, alloc.Context());
            PAL_CHECK(s, !norm && norm.Code() == tc.expected, "Malformed path rejected with exact ErrorCode");
            ++out.malformedRejected;
            s.hash.MixU32(static_cast<uint32_t>(norm.Code()));
        }
        PAL_CHECK(s, alloc.ActiveCount() == activeBefore, "Malformed Normalize paths leak 0 allocations");
    }

    // 4B. Valid normalization cases (dot collapsing, hidden/multi-dot, valid multi-byte UTF-8).
    {
        struct GoodPathCase {
            const char* input;
            pal::Domain expectedDomain;
            const char* expectedCanonical;
        };
        const GoodPathCase goodCases[] = {
            {"res://fixture", pal::Domain::Asset, "res://fixture"},
            {"res://././fixture", pal::Domain::Asset, "res://fixture"},
            {"res://a/./b/./c.bin", pal::Domain::Asset, "res://a/b/c.bin"},
            {"user://slot0", pal::Domain::User, "user://slot0"},
            {"user://./slot0", pal::Domain::User, "user://slot0"},
            {"user://.hidden", pal::Domain::User, "user://.hidden"},
            {"user://a..b", pal::Domain::User, "user://a..b"},
            {"user://...", pal::Domain::User, "user://..."},
            {"user://dir/sub/file-1_2.dat", pal::Domain::User, "user://dir/sub/file-1_2.dat"},
            // Valid 3-byte & 4-byte UTF-8 ("user://存档/测试_😀.sav")
            {"user://\xE5\xAD\x98\xE6\xA1\xA3/\xE6\xB5\x8B\xE8\xAF\x95_\xF0\x9F\x98\x80.sav", pal::Domain::User,
             "user://\xE5\xAD\x98\xE6\xA1\xA3/\xE6\xB5\x8B\xE8\xAF\x95_\xF0\x9F\x98\x80.sav"},
        };

        const uint64_t activeBefore = alloc.ActiveCount();
        for (const GoodPathCase& tc : goodCases) {
            Result<pal::Path> norm = pal::Normalize(tc.input, alloc.Context());
            PAL_CHECK(s, norm.IsOk(), "Valid path normalized cleanly");
            if (norm.IsOk()) {
                PAL_CHECK(s, norm.Value().domain == tc.expectedDomain, "Normalized domain matches");
                PAL_CHECK(s, norm.Value().name.View() == tc.expectedCanonical, "Normalized canonical string matches");
                s.hash.MixU32(static_cast<uint32_t>(norm.Value().domain));
                s.hash.MixString(norm.Value().name.View());
            }
        }
        PAL_CHECK(s, alloc.ActiveCount() == activeBefore, "Valid Normalize paths release cleanly");
    }

    // 4C. Deterministic OOM fault injection across every allocation step of Normalize().
    {
        const StringView longPath = "user://segment_alpha/segment_beta/segment_gamma/segment_delta/payload_file_name.bin";
        for (uint32_t failAt = 0; failAt < 8u; ++failAt) {
            const uint64_t activeBefore = alloc.ActiveCount();
            ErrorCode code = ErrorCode::Ok;
            {
                alloc.ArmFailAfter(failAt);
                Result<pal::Path> res = pal::Normalize(longPath, alloc.Context());
                alloc.DisarmFail();
                code = res.Code();
                if (!res) {
                    PAL_CHECK(s, code == ErrorCode::OutOfMemory, "Normalize OOM must return OutOfMemory");
                    ++out.oomRecovered;
                } else {
                    PAL_CHECK(s, res.Value().name.View() == longPath, "Non-OOM Normalize returns exact path");
                }
            }
            PAL_CHECK(s, alloc.ActiveCount() == activeBefore, "Normalize OOM fault leaks 0 allocations");
            s.hash.MixU32(static_cast<uint32_t>(code));
        }
        PAL_CHECK(s, out.oomRecovered >= 1u, "At least one OOM fault triggered and recovered in Normalize");
    }

    // 4D. HeadlessHost VFS capacity (8 slots), canonical alias overwrite, read-only asset & copy isolation.
    {
        pal::HeadlessHost host;

        // Read-only res:// rejected.
        const uint8_t probeBytes[] = {0xAA, 0xBB};
        PAL_CHECK(s, host.WriteUser("res://fixture", {probeBytes, 2}).Code() == ErrorCode::InvalidArgument,
                  "WriteUser to res://fixture rejected");
        PAL_CHECK(s, host.WriteUser("res://new_asset", {probeBytes, 2}).Code() == ErrorCode::InvalidArgument,
                  "WriteUser to res://new_asset rejected");

        // Built-in res://fixture untouched; unknown res:// returns NotFound.
        Result<Array<uint8_t>> fx = host.ReadFileSync("res://./fixture");
        PAL_CHECK(s, fx.IsOk() && fx.Value().Size() == 3 && fx.Value().Data()[0] == 1 && fx.Value().Data()[1] == 2 &&
                         fx.Value().Data()[2] == 3,
                  "Built-in res://fixture returns {1,2,3}");
        PAL_CHECK(s, host.ReadFileSync("res://missing").Code() == ErrorCode::NotFound, "Missing res:// -> NotFound");
        PAL_CHECK(s, host.ReadFileSync("user://missing").Code() == ErrorCode::NotFound, "Missing user:// -> NotFound");

        // Empty payload write/read.
        PAL_CHECK(s, host.WriteUser("user://slot0", Span<const uint8_t>{}).IsOk(), "Empty WriteUser succeeds");
        {
            Result<Array<uint8_t>> emptyRead = host.ReadFileSync("user://slot0");
            PAL_CHECK(s, emptyRead.IsOk() && emptyRead.Value().IsEmpty(), "Empty ReadFileSync returns size 0");
        }

        // Canonical alias overwrite reuses slot0 without consuming a second slot.
        const uint8_t aliasData[] = {0x10, 0x20, 0x30, 0x40};
        PAL_CHECK(s, host.WriteUser("user://././slot0", {aliasData, 4}).IsOk(), "Canonical alias overwrite succeeds");

        // Fill remaining 7 slots (slot1..slot7) with distinct payloads including a 2048-byte binary payload.
        uint8_t bigBuf[2048]{};
        for (size_t i = 0; i < sizeof(bigBuf); ++i) {
            bigBuf[i] = static_cast<uint8_t>((i * 37u + 13u) & 0xFFu);
        }
        PAL_CHECK(s, host.WriteUser("user://slot1", {bigBuf, sizeof(bigBuf)}).IsOk(), "Write 2048B binary file");
        for (uint32_t slot = 2; slot < 8u; ++slot) {
            char name[32]{};
            snprintf(name, sizeof(name), "user://slot%u", slot);
            const uint8_t payload[3] = {static_cast<uint8_t>(slot), static_cast<uint8_t>(slot * 11u), 0x5Au};
            PAL_CHECK(s, host.WriteUser(name, {payload, 3}).IsOk(), "Fill user file slot");
        }

        // 9th distinct user file MUST fail with OutOfCapacity!
        PAL_CHECK(s, host.WriteUser("user://slot8", {probeBytes, 2}).Code() == ErrorCode::OutOfCapacity,
                  "9th distinct user file returns OutOfCapacity");

        // Existing 8 slots remain bit-for-bit intact & overwriting existing slot while full STILL succeeds!
        {
            Result<Array<uint8_t>> r1 = host.ReadFileSync("user://slot1");
            PAL_CHECK(s, r1.IsOk() && r1.Value().Size() == sizeof(bigBuf), "2048B file intact after overflow");
            if (r1.IsOk() && r1.Value().Size() == sizeof(bigBuf)) {
                PAL_CHECK(s, memcmp(r1.Value().Data(), bigBuf, sizeof(bigBuf)) == 0, "2048B content bit-exact");
                // Mutate returned copy and verify stored file is isolated.
                r1.Value().Data()[0] ^= 0xFFu;
                Result<Array<uint8_t>> r1Again = host.ReadFileSync("user://slot1");
                PAL_CHECK(s, r1Again.IsOk() && r1Again.Value().Data()[0] == bigBuf[0],
                          "ReadFileSync returns isolated copy");
            }
        }
        const uint8_t updated7[] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01};
        PAL_CHECK(s, host.WriteUser("user://./slot7", {updated7, sizeof(updated7)}).IsOk(),
                  "Overwrite existing slot while VFS is full succeeds");
        {
            Result<Array<uint8_t>> r7 = host.ReadFileSync("user://slot7");
            PAL_CHECK(s, r7.IsOk() && r7.Value().Size() == sizeof(updated7) &&
                             memcmp(r7.Value().Data(), updated7, sizeof(updated7)) == 0,
                      "Overwritten slot7 reflects new bytes");
            s.hash.MixBytes(r7.Value().Data(), r7.Value().Size());
        }
        // res://fixture still readable while user VFS is full.
        PAL_CHECK(s, host.ReadFileSync("res://fixture").IsOk(), "res://fixture unaffected by user VFS full");
    }

    return out;
}

// ============================================================================
// Suite 5: PAL FileTicket & IAsyncVFS (Cancel, Owner Guards, Re-entrancy)
// ============================================================================
struct TicketSuiteResult {
    SuiteCounters counters;
    uint64_t delivered = 0;
    uint64_t canceled = 0;
    uint64_t discarded = 0;
    uint64_t reentrantCases = 0;
};

struct CallbackLedger {
    uint64_t created = 0;
    uint64_t destroyed = 0;
    uint64_t invoked = 0;
    uint64_t lastBytesSize = 0;
    ErrorCode lastCode = ErrorCode::Ok;
    pal::Ticket lastTicket{};
    uint64_t sumFirstBytes = 0;

    pal::ReadCallback MakeCallback() noexcept {
        ++created;
        return pal::ReadCallback{
            [](void* ctx, pal::Ticket ticket, Result<Array<uint8_t>>&& data) {
                CallbackLedger& self = *static_cast<CallbackLedger*>(ctx);
                ++self.invoked;
                self.lastTicket = ticket;
                self.lastCode = data.Code();
                if (data.IsOk()) {
                    self.lastBytesSize = static_cast<uint64_t>(data.Value().Size());
                    if (!data.Value().IsEmpty()) {
                        self.sumFirstBytes += data.Value().Data()[0];
                    }
                } else {
                    self.lastBytesSize = 0;
                }
            },
            this,
            [](void* ctx) noexcept { ++static_cast<CallbackLedger*>(ctx)->destroyed; },
        };
    }
};

struct ReentrantAction {
    enum class Kind : uint8_t {
        None,
        PumpAgain,
        SubmitNew,
        CancelOther,
        CancelSelf,
        SwitchOwnerAndSubmit,
    };

    pal::HeadlessHost* host = nullptr;
    CallbackLedger* ledger = nullptr;
    Kind kind = Kind::None;
    pal::Ticket targetTicket{};
    pal::Ticket spawnedTicket{};
    bool actionRan = false;
    bool cancelResult = false;
    bool submitSucceeded = false;
    uint64_t callbacksCreated = 0;
    uint64_t callbacksDestroyed = 0;
    uint64_t invocations = 0;

    pal::ReadCallback MakeCallback() noexcept {
        ++callbacksCreated;
        return pal::ReadCallback{
            [](void* ctx, pal::Ticket ticket, Result<Array<uint8_t>>&&) {
                ReentrantAction& act = *static_cast<ReentrantAction*>(ctx);
                ++act.invocations;
                act.actionRan = true;
                if (act.kind == Kind::PumpAgain) {
                    act.host->Pump();
                } else if (act.kind == Kind::SubmitNew) {
                    Result<pal::Ticket> sub = act.host->ReadFileAsync("res://fixture", act.ledger->MakeCallback());
                    act.submitSucceeded = sub.IsOk();
                    if (sub.IsOk()) {
                        act.spawnedTicket = sub.Value();
                    }
                } else if (act.kind == Kind::CancelOther) {
                    act.cancelResult = act.host->Cancel(act.targetTicket);
                } else if (act.kind == Kind::CancelSelf) {
                    act.cancelResult = act.host->Cancel(ticket);
                } else if (act.kind == Kind::SwitchOwnerAndSubmit) {
                    act.host->SetOwner(99, 88, 77);
                    Result<pal::Ticket> sub = act.host->ReadFileAsync("res://fixture", act.ledger->MakeCallback());
                    act.submitSucceeded = sub.IsOk();
                    if (sub.IsOk()) {
                        act.spawnedTicket = sub.Value();
                    }
                }
            },
            this,
            [](void* ctx) noexcept { ++static_cast<ReentrantAction*>(ctx)->callbacksDestroyed; },
        };
    }
};

TicketSuiteResult RunTicketSuite() {
    TicketSuiteResult out;
    SuiteCounters& s = out.counters;

    // 5A. Rejection guards (empty callback, invalid owner, invalid path) & destructor symmetry.
    {
        pal::HeadlessHost host;
        CallbackLedger ledger;

        // Empty callback rejected.
        PAL_CHECK(s, host.ReadFileAsync("res://fixture", pal::ReadCallback{}).Code() == ErrorCode::InvalidArgument,
                  "Empty ReadCallback rejected");

        // Invalid owner: session == 0, world == 0, both == 0 -> rejected AND callback destroyed once!
        host.SetOwner(0, 1, 1);
        PAL_CHECK(s, host.ReadFileAsync("res://fixture", ledger.MakeCallback()).Code() == ErrorCode::InvalidArgument,
                  "session=0 rejected");
        host.SetOwner(1, 0, 1);
        PAL_CHECK(s, host.ReadFileAsync("res://fixture", ledger.MakeCallback()).Code() == ErrorCode::InvalidArgument,
                  "world=0 rejected");
        host.SetOwner(0, 0, 0);
        PAL_CHECK(s, host.ReadFileAsync("res://fixture", ledger.MakeCallback()).Code() == ErrorCode::InvalidArgument,
                  "session=0 world=0 rejected");
        PAL_CHECK(s, ledger.created == 3 && ledger.destroyed == 3 && ledger.invoked == 0,
                  "Rejected owner callbacks destroyed once, never invoked");

        // version == 0 with non-zero session & world IS valid!
        host.SetOwner(1, 1, 0);
        Result<pal::Ticket> v0 = host.ReadFileAsync("res://fixture", ledger.MakeCallback());
        PAL_CHECK(s, v0.IsOk() && v0.Value().version == 0 && v0.Value().request == 1,
                  "version=0 valid and request IDs start at 1 (rejected calls did not consume IDs)");
        host.Pump();
        PAL_CHECK(s, ledger.invoked == 1 && ledger.destroyed == 4 && ledger.lastTicket == v0.Value(),
                  "version=0 request delivered cleanly");
        ++out.delivered;

        // Malformed path rejected synchronously AND destroys callback cleanly.
        PAL_CHECK(s, host.ReadFileAsync("res://../escape", ledger.MakeCallback()).Code() == ErrorCode::InvalidArgument,
                  "Traversal path rejected synchronously");
        PAL_CHECK(s, host.ReadFileAsync(StringView("user://a\0b", 10), ledger.MakeCallback()).Code() ==
                         ErrorCode::InvalidEncoding,
                  "Embedded NUL path rejected synchronously");
        PAL_CHECK(s, ledger.created == 6 && ledger.destroyed == 6 && ledger.invoked == 1,
                  "Malformed async callbacks destroyed once");

        // Non-existent valid path accepted asynchronously and delivers NotFound on Pump().
        Result<pal::Ticket> miss = host.ReadFileAsync("user://does_not_exist", ledger.MakeCallback());
        PAL_CHECK(s, miss.IsOk() && ledger.invoked == 1, "Missing valid path accepted async");
        host.Pump();
        PAL_CHECK(s, ledger.invoked == 2 && ledger.lastCode == ErrorCode::NotFound && ledger.destroyed == 7,
                  "Missing valid path delivers NotFound on Pump");
        ++out.delivered;

        // Caller buffer mutation right after ReadFileAsync does not affect queued path.
        char mutablePath[] = "res://fixture";
        Result<pal::Ticket> copied = host.ReadFileAsync(mutablePath, ledger.MakeCallback());
        memset(mutablePath, 'X', sizeof(mutablePath) - 1);
        PAL_CHECK(s, copied.IsOk() && ledger.invoked == 2, "ReadFileAsync does not reenter synchronously");
        host.Pump();
        PAL_CHECK(s, ledger.invoked == 3 && ledger.lastCode == ErrorCode::Ok && ledger.lastBytesSize == 3 &&
                         ledger.destroyed == 8,
                  "Queued path copy immune to caller buffer mutation");
        ++out.delivered;

        CheckHostHeapClean(s, host, "Suite 5A host heap clean");
        s.hash.MixU64(ledger.created);
        s.hash.MixU64(ledger.destroyed);
        s.hash.MixU64(ledger.sumFirstBytes);
    }

    // 5B. Exhaustive ticket cancellation, forged/stale tickets, full queue slot reuse & monotonic request IDs.
    {
        pal::HeadlessHost host;
        CallbackLedger ledger;
        host.SetOwner(10, 20, 30);

        // Basic cancel destroys callback synchronously BEFORE Pump.
        Result<pal::Ticket> t1 = host.ReadFileAsync("res://fixture", ledger.MakeCallback());
        PAL_CHECK(s, t1.IsOk() && ledger.destroyed == 0, "Pending callback alive before Cancel");

        // Forged tickets with single-field mutations must NOT cancel t1.
        const pal::Ticket forged[] = {
            {},
            {t1.Value().session + 1, t1.Value().world, t1.Value().request, t1.Value().version},
            {t1.Value().session, t1.Value().world + 1, t1.Value().request, t1.Value().version},
            {t1.Value().session, t1.Value().world, t1.Value().request + 1, t1.Value().version},
            {t1.Value().session, t1.Value().world, t1.Value().request, t1.Value().version + 1},
        };
        for (const pal::Ticket& fake : forged) {
            PAL_CHECK(s, !host.Cancel(fake), "Forged ticket Cancel must return false");
        }
        PAL_CHECK(s, ledger.destroyed == 0, "Forged cancels left live ticket untouched");

        // Exact cancel returns true and destroys callback immediately; double cancel returns false.
        PAL_CHECK(s, host.Cancel(t1.Value()), "Exact ticket Cancel returns true");
        ++out.canceled;
        PAL_CHECK(s, ledger.destroyed == 1, "Callback destroyed synchronously inside Cancel");
        PAL_CHECK(s, !host.Cancel(t1.Value()), "Duplicate Cancel returns false");
        PAL_CHECK(s, ledger.destroyed == 1, "Duplicate Cancel must not double-destroy callback");
        host.Pump();
        PAL_CHECK(s, ledger.invoked == 0 && host.discarded == 0, "Canceled ticket not invoked or counted discarded");

        // Fill all 8 pending slots -> 9th rejected OutOfCapacity (and callback destroyed once).
        pal::Ticket slots[8]{};
        for (unsigned i = 0; i < 8; ++i) {
            Result<pal::Ticket> r = host.ReadFileAsync("res://fixture", ledger.MakeCallback());
            PAL_CHECK(s, r.IsOk(), "Fill pending slot");
            slots[i] = r.Value();
            if (i > 0) {
                PAL_CHECK(s, slots[i].request > slots[i - 1].request, "Ticket request IDs strictly increasing");
            }
        }
        const uint64_t destroyedBeforeOverflow = ledger.destroyed;
        PAL_CHECK(s, host.ReadFileAsync("res://fixture", ledger.MakeCallback()).Code() == ErrorCode::OutOfCapacity,
                  "9th pending read rejected OutOfCapacity");
        PAL_CHECK(s, ledger.destroyed == destroyedBeforeOverflow + 1, "Overflow callback destroyed once");

        // Cancel first (0), middle (4), and last (7) slots -> reuse them; old tickets MUST NOT cancel new slots!
        const unsigned cancelIdx[3] = {0, 4, 7};
        pal::Ticket replacements[3]{};
        for (unsigned k = 0; k < 3; ++k) {
            PAL_CHECK(s, host.Cancel(slots[cancelIdx[k]]), "Cancel selected slot in full queue");
            ++out.canceled;
        }
        for (unsigned k = 0; k < 3; ++k) {
            Result<pal::Ticket> rep = host.ReadFileAsync("res://fixture", ledger.MakeCallback());
            PAL_CHECK(s, rep.IsOk(), "Replacement read fills freed slot");
            replacements[k] = rep.Value();
            PAL_CHECK(s, replacements[k].request > slots[7].request, "Reused slot gets strictly higher request ID");
            PAL_CHECK(s, !host.Cancel(slots[cancelIdx[k]]),
                      "Old canceled ticket cannot cancel new request occupying same internal slot");
        }
        // Full again -> next fails OutOfCapacity.
        PAL_CHECK(s, host.ReadFileAsync("res://fixture", ledger.MakeCallback()).Code() == ErrorCode::OutOfCapacity,
                  "Queue full again after slot reuse");

        // Pump delivers all 8 live reads (5 original + 3 replacements); cancel after completion returns false.
        host.Pump();
        PAL_CHECK(s, ledger.invoked == 8, "All 8 remaining reads delivered");
        out.delivered += 8;
        for (unsigned k = 0; k < 3; ++k) {
            PAL_CHECK(s, !host.Cancel(replacements[k]), "Cancel after completion returns false");
        }
        PAL_CHECK(s, ledger.created == ledger.destroyed, "All callbacks balanced in Suite 5B");
        CheckHostHeapClean(s, host, "Suite 5B host heap clean");
        s.hash.MixU64(replacements[2].request);
    }

    // 5C. Owner transitions (session, world, version) & cancel-after-owner-change before Pump.
    {
        pal::HeadlessHost host;
        CallbackLedger ledger;
        host.SetOwner(5, 6, 7);

        // Queue 2 reads; cancel #1 AFTER owner changes (should cancel cleanly without incrementing discarded),
        // leave #2 for Pump (should be discarded).
        Result<pal::Ticket> a = host.ReadFileAsync("res://fixture", ledger.MakeCallback());
        Result<pal::Ticket> b = host.ReadFileAsync("res://fixture", ledger.MakeCallback());
        PAL_CHECK(s, a.IsOk() && b.IsOk(), "Queue two reads before owner change");
        host.SetOwner(5, 6, 8); // version changed
        PAL_CHECK(s, host.Cancel(a.Value()), "Cancel stale ticket before Pump succeeds");
        ++out.canceled;
        host.Pump();
        PAL_CHECK(s, host.discarded == 1 && ledger.invoked == 0 && ledger.destroyed == 2,
                  "Only un-canceled stale read counted as discarded");
        ++out.discarded;

        // Verify each individual owner field mismatch (session, world, version, all three) triggers discard.
        const uint64_t nextOwners[4][3] = {
            {6, 6, 8},
            {6, 7, 8},
            {6, 7, 9},
            {100, 200, 300},
        };
        for (unsigned i = 0; i < 4; ++i) {
            PAL_CHECK(s, host.ReadFileAsync("res://fixture", ledger.MakeCallback()).IsOk(), "Queue stale test read");
            host.SetOwner(nextOwners[i][0], nextOwners[i][1], nextOwners[i][2]);
            host.Pump();
            ++out.discarded;
        }
        PAL_CHECK(s, host.discarded == 5 && ledger.invoked == 0 && ledger.created == ledger.destroyed,
                  "All 4 owner-dimension mismatches discarded with 0 leaks");
        CheckHostHeapClean(s, host, "Suite 5C host heap clean");
        s.hash.MixU64(host.discarded);
    }

    // 5D. Re-entrancy guardrails inside ReadCallback during Pump()!
    {
        // Case 1: Re-entrant Pump() inside callback -> no recursion, no double delivery.
        {
            pal::HeadlessHost host;
            CallbackLedger ledger;
            ReentrantAction act;
            act.host = &host;
            act.ledger = &ledger;
            act.kind = ReentrantAction::Kind::PumpAgain;
            PAL_CHECK(s, host.ReadFileAsync("res://fixture", act.MakeCallback()).IsOk(), "Queue re-entrant Pump #1");
            PAL_CHECK(s, host.ReadFileAsync("res://fixture", ledger.MakeCallback()).IsOk(), "Queue follower #2");
            host.Pump();
            PAL_CHECK(s, act.actionRan && act.invocations == 1 && act.callbacksDestroyed == 1,
                      "Re-entrant Pump callback ran once");
            PAL_CHECK(s, ledger.invoked == 1 && ledger.destroyed == 1,
                      "Follower delivered exactly once despite re-entrant Pump");
            out.delivered += 2;
            ++out.reentrantCases;
            CheckHostHeapClean(s, host, "Suite 5D-1 host heap clean");
        }

        // Case 2: Re-entrant ReadFileAsync inside callback -> deferred to NEXT Pump() (request > end).
        {
            pal::HeadlessHost host;
            CallbackLedger ledger;
            ReentrantAction act;
            act.host = &host;
            act.ledger = &ledger;
            act.kind = ReentrantAction::Kind::SubmitNew;
            PAL_CHECK(s, host.ReadFileAsync("res://fixture", act.MakeCallback()).IsOk(), "Queue re-entrant submit");
            host.Pump();
            PAL_CHECK(s, act.submitSucceeded && ledger.invoked == 0 && ledger.destroyed == 0,
                      "Re-entrantly submitted read NOT delivered in same Pump pass");
            host.Pump();
            PAL_CHECK(s, ledger.invoked == 1 && ledger.destroyed == 1 && ledger.lastTicket == act.spawnedTicket,
                      "Re-entrantly submitted read delivered cleanly on next Pump pass");
            out.delivered += 2;
            ++out.reentrantCases;
            CheckHostHeapClean(s, host, "Suite 5D-2 host heap clean");
        }

        // Case 3: Re-entrant Cancel(laterTicket) inside callback -> skips laterTicket cleanly with 0 double-destroy.
        {
            pal::HeadlessHost host;
            CallbackLedger ledger;
            ReentrantAction act;
            act.host = &host;
            act.ledger = &ledger;
            act.kind = ReentrantAction::Kind::CancelOther;
            Result<pal::Ticket> first = host.ReadFileAsync("res://fixture", act.MakeCallback());
            Result<pal::Ticket> second = host.ReadFileAsync("res://fixture", ledger.MakeCallback());
            PAL_CHECK(s, first.IsOk() && second.IsOk(), "Queue pair for re-entrant CancelOther");
            act.targetTicket = second.Value();
            host.Pump();
            PAL_CHECK(s, act.actionRan && act.cancelResult && ledger.invoked == 0 && ledger.destroyed == 1 &&
                             host.discarded == 0,
                      "Re-entrant Cancel(laterTicket) canceled before invocation with 1 destroy");
            ++out.delivered;
            ++out.canceled;
            ++out.reentrantCases;
            CheckHostHeapClean(s, host, "Suite 5D-3 host heap clean");
        }

        // Case 4: Re-entrant Cancel(selfTicket) inside own callback -> returns false, no double-destroy.
        {
            pal::HeadlessHost host;
            CallbackLedger ledger;
            ReentrantAction act;
            act.host = &host;
            act.ledger = &ledger;
            act.kind = ReentrantAction::Kind::CancelSelf;
            PAL_CHECK(s, host.ReadFileAsync("res://fixture", act.MakeCallback()).IsOk(), "Queue CancelSelf");
            host.Pump();
            PAL_CHECK(s, act.actionRan && !act.cancelResult && act.callbacksDestroyed == 1,
                      "Cancel(self) inside own callback returns false and destroys once");
            ++out.delivered;
            ++out.reentrantCases;
            CheckHostHeapClean(s, host, "Suite 5D-4 host heap clean");
        }

        // Case 5: Re-entrant SetOwner + Submit inside callback -> old queued reads discarded in SAME Pump,
        //         new-owner read deferred to NEXT Pump and delivered cleanly!
        {
            pal::HeadlessHost host;
            CallbackLedger oldLedger;
            CallbackLedger newLedger;
            ReentrantAction act;
            act.host = &host;
            act.ledger = &newLedger;
            act.kind = ReentrantAction::Kind::SwitchOwnerAndSubmit;
            host.SetOwner(1, 1, 1);
            PAL_CHECK(s, host.ReadFileAsync("res://fixture", act.MakeCallback()).IsOk(), "Queue owner switcher");
            PAL_CHECK(s, host.ReadFileAsync("res://fixture", oldLedger.MakeCallback()).IsOk(), "Queue old-owner #1");
            PAL_CHECK(s, host.ReadFileAsync("res://fixture", oldLedger.MakeCallback()).IsOk(), "Queue old-owner #2");
            host.Pump();
            PAL_CHECK(s, act.submitSucceeded && oldLedger.invoked == 0 && oldLedger.destroyed == 2 &&
                             host.discarded == 2,
                      "Old-owner queued reads discarded mid-Pump after re-entrant SetOwner");
            PAL_CHECK(s, newLedger.invoked == 0 && newLedger.destroyed == 0,
                      "New-owner read deferred until next Pump");
            host.Pump();
            PAL_CHECK(s, newLedger.invoked == 1 && newLedger.destroyed == 1 &&
                             newLedger.lastTicket == act.spawnedTicket && act.spawnedTicket.session == 99,
                      "New-owner read delivered on next Pump");
            out.delivered += 2;
            out.discarded += 2;
            ++out.reentrantCases;
            CheckHostHeapClean(s, host, "Suite 5D-5 host heap clean");
        }
    }

    // 5E. Destroying HeadlessHost with 8 active pending reads -> all 8 callbacks destroyed cleanly!
    {
        CallbackLedger ledger;
        {
            pal::HeadlessHost host;
            for (unsigned i = 0; i < 8; ++i) {
                PAL_CHECK(s, host.ReadFileAsync("res://fixture", ledger.MakeCallback()).IsOk(),
                          "Queue pending read prior to host destruction");
            }
            PAL_CHECK(s, ledger.destroyed == 0, "All 8 pending callbacks alive while host lives");
        }
        PAL_CHECK(s, ledger.created == 8 && ledger.destroyed == 8 && ledger.invoked == 0,
                  "Host destruction cleanly destroys all 8 pending callbacks without invoking them");
        s.hash.MixU64(ledger.destroyed);
    }

    s.hash.MixU64(out.delivered);
    s.hash.MixU64(out.canceled);
    s.hash.MixU64(out.discarded);
    s.hash.MixU64(out.reentrantCases);
    return out;
}

// ============================================================================
// Suite 6: Deterministic Property-Based State Machine Fuzzing with Oracle
// ============================================================================
struct FuzzSuiteResult {
    SuiteCounters counters;
    uint64_t iters = 0;
    uint64_t pauseToggles = 0;
    uint64_t clockGuards = 0;
    uint64_t ticketsProcessed = 0;
};

struct FuzzPendingEntry {
    bool active = false;
    pal::Ticket ticket{};
    uint8_t pathIdx = 0;
};

struct FuzzOracle {
    bool paused = false;
    uint64_t revision = 0;
    uint64_t releases = 0;
    uint64_t discarded = 0;

    bool clockStarted = false;
    double clockLast = 0.0;
    uint64_t clockRev = 0;

    pal::Ticket owner{1, 1, 0, 1};
    uint64_t nextRequest = 0;

    FuzzPendingEntry pending[8]{};
    pal::Ticket history[32]{};
    uint32_t historyCount = 0;
    uint32_t historyCursor = 0;

    void RecordHistory(pal::Ticket t) noexcept {
        history[historyCursor] = t;
        historyCursor = (historyCursor + 1u) % 32u;
        if (historyCount < 32u) {
            ++historyCount;
        }
    }

    double PredictSample(double now) noexcept {
        if (!isfinite(now)) {
            return 0.0;
        }
        if (!clockStarted || clockRev != revision || paused) {
            clockRev = revision;
            clockLast = now;
            clockStarted = true;
            return 0.0;
        }
        if (now <= clockLast) {
            return 0.0;
        }
        const double delta = now - clockLast;
        clockLast = now;
        return delta;
    }

    uint32_t ActivePendingCount() const noexcept {
        uint32_t count = 0;
        for (unsigned i = 0; i < 8; ++i) {
            if (pending[i].active) {
                ++count;
            }
        }
        return count;
    }
};

FuzzSuiteResult RunFuzzSuite(TrackedAllocator& alloc, uint64_t seed, uint64_t iters) {
    FuzzSuiteResult out;
    out.iters = iters;
    SuiteCounters& s = out.counters;

    Pcg32 rng(seed, UINT64_C(0x9A100006));
    const uint64_t allocBefore = alloc.ActiveCount();

    const char* kValidPaths[6] = {
        "res://fixture",
        "res://./fixture",
        "user://slot_a",
        "user://./slot_b",
        "user://slot_c",
        "user://missing_file",
    };
    const char* kBadPaths[4] = {
        "res://../escape",
        "user://a//b",
        "file://invalid",
        "user://C:/drive",
    };

    {
        pal::HeadlessHost host;
        pal::PlatformHostServices svc = host.Services();
        svc.memory = &alloc;
        pal::FrameClock clock;
        FuzzOracle oracle;
        CallbackLedger ledger;

        Unique<EngineApp> app = MakeUnique<EngineApp>(
            alloc.Context(),
            EngineConfig{.fixedDeltaSeconds = 0.125, .maxFrameDelta = 0.5, .maxSubSteps = 4, .headless = true});
        PAL_CHECK(s, static_cast<bool>(app) && app->Inject(svc).IsOk() && app->Initialize().IsOk(),
                  "Fuzz EngineApp init");

        // Pre-seed two valid user files so async reads see real user bytes as well as res://fixture and NotFound.
        const uint8_t seedA[] = {0x11, 0x22, 0x33};
        const uint8_t seedB[] = {0x44, 0x55};
        PAL_CHECK(s, host.WriteUser("user://slot_a", {seedA, sizeof(seedA)}).IsOk(), "Fuzz seed slot_a");
        PAL_CHECK(s, host.WriteUser("user://slot_b", {seedB, sizeof(seedB)}).IsOk(), "Fuzz seed slot_b");

        const double kPosInf = std::numeric_limits<double>::infinity();
        const double kQNaN = std::numeric_limits<double>::quiet_NaN();
        double currentTime = 16.0;
        host.now = currentTime;

        for (uint64_t step = 0; step < iters; ++step) {
            const uint32_t op = rng.NextU32() % 100u;

            if (op < 18u) {
                // Op 1: NotifyPause (frequent duplicate suspend/resume!)
                const bool wantPaused = (rng.NextU32() % 100u) < 50u;
                host.NotifyPause(wantPaused);
                if (oracle.paused != wantPaused) {
                    oracle.paused = wantPaused;
                    ++oracle.revision;
                    ++out.pauseToggles;
                    if (wantPaused) {
                        ++oracle.releases;
                    }
                }
                PAL_CHECK(s, host.Paused() == oracle.paused, "Fuzz Paused matches oracle");
                PAL_CHECK(s, host.Revision() == oracle.revision, "Fuzz Revision matches oracle");
                PAL_CHECK(s, host.releases == oracle.releases, "Fuzz releases matches oracle");
            } else if (op < 40u) {
                // Op 2: Clock advance / guard / NaN / Inf + FrameClock::Sample + EngineApp::Tick
                const uint32_t clkMode = rng.NextU32() % 10u;
                double sampleInput = currentTime;
                if (clkMode < 4u) {
                    // Dyadic forward step: 1/64 .. 16/64 seconds
                    const uint32_t ticks64 = 1u + (rng.NextU32() % 16u);
                    currentTime += static_cast<double>(ticks64) / 64.0;
                    sampleInput = currentTime;
                } else if (clkMode < 6u) {
                    // Backward jump!
                    const uint32_t back64 = 1u + (rng.NextU32() % 64u);
                    sampleInput = currentTime - static_cast<double>(back64) / 64.0;
                    ++out.clockGuards;
                } else if (clkMode == 6u) {
                    // Equal timestamp
                    sampleInput = currentTime;
                    ++out.clockGuards;
                } else if (clkMode == 7u) {
                    // Large positive jump (+4.0s)
                    currentTime += 4.0;
                    sampleInput = currentTime;
                } else if (clkMode == 8u) {
                    // NaN glitch
                    sampleInput = kQNaN;
                    ++out.clockGuards;
                } else {
                    // +Inf glitch
                    sampleInput = kPosInf;
                    ++out.clockGuards;
                }

                host.now = sampleInput;
                const double expectedDt = oracle.PredictSample(sampleInput);
                const double actualDt = clock.Sample(svc);
                PAL_CHECK(s, isfinite(actualDt) != 0 && actualDt >= 0.0, "Fuzz FrameClock finite non-negative");
                PAL_CHECK(s, actualDt == expectedDt, "Fuzz FrameClock delta matches oracle bit-for-bit");

                const uint64_t tickBefore = app->CurrentTick();
                // Note: EngineApp::Tick calls host.io->Pump()! Predict Pump effect on pending table first.
                uint32_t expectedDelivered = 0;
                uint32_t expectedDiscarded = 0;
                for (unsigned i = 0; i < 8; ++i) {
                    if (!oracle.pending[i].active) {
                        continue;
                    }
                    pal::Ticket expOwner = oracle.owner;
                    expOwner.request = oracle.pending[i].ticket.request;
                    if (oracle.pending[i].ticket == expOwner) {
                        ++expectedDelivered;
                    } else {
                        ++expectedDiscarded;
                    }
                    oracle.pending[i].active = false;
                }
                const uint64_t invokedBefore = ledger.invoked;
                const Result<void> tickRes = app->Tick(actualDt);
                PAL_CHECK(s, tickRes.IsOk(), "Fuzz EngineApp::Tick succeeds");
                if (oracle.paused) {
                    PAL_CHECK(s, app->CurrentTick() == tickBefore, "Fuzz EngineApp never advances tick while paused");
                } else {
                    PAL_CHECK(s, app->CurrentTick() >= tickBefore, "Fuzz EngineApp tick monotonic");
                }
                oracle.discarded += expectedDiscarded;
                out.ticketsProcessed += static_cast<uint64_t>(expectedDelivered + expectedDiscarded);
                PAL_CHECK(s, ledger.invoked == invokedBefore + expectedDelivered, "Fuzz Pump delivered exact count");
                PAL_CHECK(s, host.discarded == oracle.discarded, "Fuzz Pump discarded exact count");
                s.hash.MixDouble(actualDt);
                s.hash.MixU64(app->CurrentTick());
            } else if (op < 58u) {
                // Op 3: ReadFileAsync (valid, malformed, or full queue)
                const uint32_t kind = rng.NextU32() % 10u;
                if (kind == 0u) {
                    // Malformed path -> must fail and destroy callback once
                    const uint64_t destBefore = ledger.destroyed;
                    const char* bad = kBadPaths[rng.NextU32() % 4u];
                    Result<pal::Ticket> r = host.ReadFileAsync(bad, ledger.MakeCallback());
                    PAL_CHECK(s, !r && ledger.destroyed == destBefore + 1, "Fuzz bad async path fails cleanly");
                } else if (kind == 1u) {
                    // Empty callback -> must fail
                    Result<pal::Ticket> r = host.ReadFileAsync("res://fixture", pal::ReadCallback{});
                    PAL_CHECK(s, r.Code() == ErrorCode::InvalidArgument, "Fuzz empty callback rejected");
                } else {
                    const uint8_t pIdx = static_cast<uint8_t>(rng.NextU32() % 6u);
                    const bool ownerValid = (oracle.owner.session != 0 && oracle.owner.world != 0);
                    int freeSlot = -1;
                    for (int i = 0; i < 8; ++i) {
                        if (!oracle.pending[i].active) {
                            freeSlot = i;
                            break;
                        }
                    }
                    const uint64_t destBefore = ledger.destroyed;
                    Result<pal::Ticket> r = host.ReadFileAsync(kValidPaths[pIdx], ledger.MakeCallback());
                    if (!ownerValid) {
                        PAL_CHECK(s, r.Code() == ErrorCode::InvalidArgument && ledger.destroyed == destBefore + 1,
                                  "Fuzz invalid owner rejects async read");
                    } else if (freeSlot < 0) {
                        PAL_CHECK(s, r.Code() == ErrorCode::OutOfCapacity && ledger.destroyed == destBefore + 1,
                                  "Fuzz full queue rejects async read");
                    } else {
                        PAL_CHECK(s, r.IsOk(), "Fuzz ReadFileAsync accepted into free slot");
                        if (r.IsOk()) {
                            ++oracle.nextRequest;
                            pal::Ticket expected = oracle.owner;
                            expected.request = oracle.nextRequest;
                            PAL_CHECK(s, r.Value() == expected, "Fuzz Ticket matches monotonic oracle");
                            oracle.pending[freeSlot] = {true, r.Value(), pIdx};
                            oracle.RecordHistory(r.Value());
                            s.hash.MixU64(r.Value().request);
                        }
                    }
                }
            } else if (op < 76u) {
                // Op 4: Cancel (live pending ticket, historical stale ticket, or forged ticket)
                const uint32_t cancelKind = rng.NextU32() % 3u;
                if (cancelKind == 0u) {
                    // Pick a random slot; if active, cancel must succeed and destroy callback synchronously.
                    const unsigned slot = rng.NextU32() % 8u;
                    if (oracle.pending[slot].active) {
                        const uint64_t destBefore = ledger.destroyed;
                        const bool ok = host.Cancel(oracle.pending[slot].ticket);
                        PAL_CHECK(s, ok && ledger.destroyed == destBefore + 1, "Fuzz live Cancel succeeds & destroys");
                        // Immediate duplicate cancel must return false!
                        PAL_CHECK(s, !host.Cancel(oracle.pending[slot].ticket), "Fuzz duplicate Cancel false");
                        oracle.pending[slot].active = false;
                        ++out.ticketsProcessed;
                        s.hash.MixU64(oracle.pending[slot].ticket.request ^ UINT64_C(0xCACE1));
                    }
                } else if (cancelKind == 1u && oracle.historyCount > 0u) {
                    // Historical ticket (may be live, already canceled, or already completed)
                    const pal::Ticket target = oracle.history[rng.NextU32() % oracle.historyCount];
                    int foundSlot = -1;
                    for (int i = 0; i < 8; ++i) {
                        if (oracle.pending[i].active && oracle.pending[i].ticket == target) {
                            foundSlot = i;
                            break;
                        }
                    }
                    const bool ok = host.Cancel(target);
                    PAL_CHECK(s, ok == (foundSlot >= 0), "Fuzz historical Cancel matches active oracle");
                    if (foundSlot >= 0) {
                        oracle.pending[foundSlot].active = false;
                        ++out.ticketsProcessed;
                    }
                } else {
                    // Forged ticket with request ID never issued
                    const pal::Ticket forged{oracle.owner.session, oracle.owner.world, oracle.nextRequest + 999u,
                                             oracle.owner.version};
                    PAL_CHECK(s, !host.Cancel(forged), "Fuzz forged Cancel returns false");
                }
            } else if (op < 88u) {
                // Op 5: SetOwner transition (including occasional invalid 0 then valid)
                const uint32_t mode = rng.NextU32() % 8u;
                if (mode == 0u) {
                    oracle.owner = {0, 1, 0, oracle.owner.version};
                } else if (mode == 1u) {
                    oracle.owner = {1, 0, 0, oracle.owner.version};
                } else {
                    oracle.owner = {1u + (rng.NextU32() % 3u), 1u + (rng.NextU32() % 3u), 0, rng.NextU32() % 4u};
                }
                host.SetOwner(oracle.owner.session, oracle.owner.world, oracle.owner.version);
                s.hash.MixU64(oracle.owner.session);
                s.hash.MixU64(oracle.owner.world);
                s.hash.MixU64(oracle.owner.version);
            } else if (op < 95u) {
                // Op 6: Explicit host.Pump()
                uint32_t expectedDelivered = 0;
                uint32_t expectedDiscarded = 0;
                for (unsigned i = 0; i < 8; ++i) {
                    if (!oracle.pending[i].active) {
                        continue;
                    }
                    pal::Ticket expOwner = oracle.owner;
                    expOwner.request = oracle.pending[i].ticket.request;
                    if (oracle.pending[i].ticket == expOwner) {
                        ++expectedDelivered;
                    } else {
                        ++expectedDiscarded;
                    }
                    oracle.pending[i].active = false;
                }
                const uint64_t invokedBefore = ledger.invoked;
                host.Pump();
                oracle.discarded += expectedDiscarded;
                out.ticketsProcessed += static_cast<uint64_t>(expectedDelivered + expectedDiscarded);
                PAL_CHECK(s, ledger.invoked == invokedBefore + expectedDelivered, "Fuzz explicit Pump delivered");
                PAL_CHECK(s, host.discarded == oracle.discarded, "Fuzz explicit Pump discarded");
            } else {
                // Op 7: WriteUser overwrite on slot_a/slot_b or read-only rejection
                if ((rng.NextU32() & 1u) == 0u) {
                    const uint8_t b = static_cast<uint8_t>(step & 0xFFu);
                    PAL_CHECK(s, host.WriteUser("user://slot_a", {&b, 1}).IsOk(), "Fuzz overwrite slot_a");
                } else {
                    const uint8_t b = 0x99u;
                    PAL_CHECK(s, host.WriteUser("res://fixture", {&b, 1}).Code() == ErrorCode::InvalidArgument,
                              "Fuzz read-only res:// write rejected");
                }
            }

            // Global invariant checked EVERY step: live callbacks == oracle active pending slots!
            PAL_CHECK(s, (ledger.created - ledger.destroyed) == oracle.ActivePendingCount(),
                      "Fuzz callback live count == active pending slots");
        }

        // Final drain & clean shutdown.
        host.Pump();
        for (unsigned i = 0; i < 8; ++i) {
            oracle.pending[i].active = false;
        }
        PAL_CHECK(s, ledger.created == ledger.destroyed, "Fuzz all callbacks destroyed after final Pump");
        app->Shutdown();
        PAL_CHECK(s, app->Stopped() && app->Services() == 0 && app->Effects() == 0, "Fuzz EngineApp clean stop");
        app.Reset();
        s.hash.MixU64(ledger.created);
        s.hash.MixU64(ledger.invoked);
        s.hash.MixU64(host.discarded);
        s.hash.MixU64(host.Revision());
        s.hash.MixU64(host.releases);
    }

    PAL_CHECK(s, alloc.ActiveCount() == allocBefore, "Fuzz zero allocator leak");
    return out;
}

// ============================================================================
// Suite 7: PAL Lifecycle Reason Merging, Manual Pause Independence & Device Recovery
// ============================================================================
struct ReasonMergeSuiteResult {
    SuiteCounters counters;
    uint64_t reasonEvents = 0;
    uint64_t recoveryCycles = 0;
};

#if defined(__GNUC__) || defined(__clang__)
#define PAL_NOINLINE __attribute__((noinline))
#else
#define PAL_NOINLINE
#endif

PAL_NOINLINE ReasonMergeSuiteResult RunReasonMergeSuite(TrackedAllocator& alloc) {
    ReasonMergeSuiteResult out;
    SuiteCounters& s = out.counters;
    const uint64_t allocBefore = alloc.ActiveCount();

    // 7A. Overlapping Blur + Hidden + PageSuspend + HostSuspend with EngineApp + FrameClock.
    {
        pal::HeadlessHost host;
        pal::PlatformHostServices svc = host.Services();
        svc.memory = &alloc;
        pal::FrameClock clock;

        Unique<EngineApp> app = MakeUnique<EngineApp>(
            alloc.Context(),
            EngineConfig{.fixedDeltaSeconds = 0.125, .maxFrameDelta = 0.5, .maxSubSteps = 4, .headless = true});
        PAL_CHECK(s, static_cast<bool>(app) && app->Inject(svc).IsOk() && app->Initialize().IsOk(),
                  "7A EngineApp init");

        // Anchor clock & run 1 normal tick.
        host.now = 10.0;
        PAL_CHECK(s, app->Tick(clock.Sample(svc)).IsOk() && app->CurrentTick() == 0, "7A clock anchor");
        host.now = 10.125;
        PAL_CHECK(s, app->Tick(clock.Sample(svc)).IsOk() && app->CurrentTick() == 1, "7A live tick 1");

        // Invalid / multi-bit SuspendReason rejected as strict no-op.
        const pal::LifecycleTransition badNone = host.SetSuspendReason(pal::SuspendReason::None, true);
        const pal::LifecycleTransition badMulti =
            host.SetSuspendReason(static_cast<pal::SuspendReason>(0x3u), true);
        const pal::LifecycleTransition badOob =
            host.SetSuspendReason(static_cast<pal::SuspendReason>(1u << 20u), true);
        PAL_CHECK(s, !badNone.reasonChanged && !badMulti.reasonChanged && !badOob.reasonChanged,
                  "Invalid SuspendReason values ignored");
        PAL_CHECK(s, !host.Paused() && host.Revision() == 0 && host.releases == 0,
                  "Invalid SuspendReason does not mutate state");

        // 1st block: Blur -> closes input/stepping, releases keys ONCE, bumps revision ONCE.
        const pal::LifecycleTransition tBlur = host.SetSuspendReason(pal::SuspendReason::Blur, true);
        ++out.reasonEvents;
        PAL_CHECK(s, tBlur.reasonChanged && tBlur.becameHostBlocked && tBlur.effectivePauseChanged &&
                         tBlur.shouldReleaseInput && !tBlur.becameRunning && tBlur.revision == 1,
                  "First Blur transitions host into blocked state");
        PAL_CHECK(s, host.Paused() && host.Lifecycle().HostBlocked() && !host.Lifecycle().CanAcceptGameplayInput() &&
                         !host.Lifecycle().CanAcceptUiInput() && !host.Lifecycle().CanStepSimulation() &&
                         host.releases == 1 && host.Revision() == 1,
                  "First Blur closes input/stepping and releases keys once");

        // Duplicate Blur + overlapping Hidden + PageSuspend + HostSuspend -> NO extra releases or revision bumps!
        const pal::LifecycleTransition tBlurDup = host.SetSuspendReason(pal::SuspendReason::Blur, true);
        const pal::LifecycleTransition tHidden = host.SetSuspendReason(pal::SuspendReason::Hidden, true);
        const pal::LifecycleTransition tPage = host.SetSuspendReason(pal::SuspendReason::PageSuspend, true);
        const pal::LifecycleTransition tHost = host.SetSuspendReason(pal::SuspendReason::HostSuspend, true);
        out.reasonEvents += 4;
        PAL_CHECK(s, !tBlurDup.reasonChanged && !tBlurDup.becameHostBlocked && !tBlurDup.effectivePauseChanged,
                  "Duplicate Blur is a no-op");
        PAL_CHECK(s, tHidden.reasonChanged && !tHidden.becameHostBlocked && !tHidden.shouldReleaseInput &&
                         !tHidden.effectivePauseChanged,
                  "Overlapping Hidden does not re-cancel or bump revision");
        PAL_CHECK(s, tPage.reasonChanged && !tPage.becameHostBlocked && !tPage.shouldReleaseInput,
                  "Overlapping PageSuspend does not re-cancel");
        PAL_CHECK(s, tHost.reasonChanged && !tHost.becameHostBlocked && !tHost.shouldReleaseInput,
                  "Overlapping HostSuspend does not re-cancel");
        PAL_CHECK(s, host.releases == 1 && host.Revision() == 1 &&
                         host.Lifecycle().HostSuspendTransitions() == 1,
                  "Four overlapping suspend reasons trigger exactly 1 release & 1 revision bump");

        // Focus alone CANNOT resume while Hidden | PageSuspend | HostSuspend are active!
        const pal::LifecycleTransition tFocus = host.SetSuspendReason(pal::SuspendReason::Blur, false);
        ++out.reasonEvents;
        PAL_CHECK(s, tFocus.reasonChanged && !tFocus.becameHostUnblocked && !tFocus.becameRunning &&
                         !tFocus.effectivePauseChanged,
                  "Focus alone cannot prematurely resume");
        PAL_CHECK(s, host.Paused() && host.Lifecycle().HostBlocked() && host.Revision() == 1,
                  "Still blocked after focus alone");

        // Time advances while blocked -> 0 ticks, 0 catch-up.
        host.now = 100.0;
        PAL_CHECK(s, app->Tick(clock.Sample(svc)).IsOk() && app->CurrentTick() == 1,
                  "Blocked host does not advance ticks");

        // Clear Hidden and PageSuspend -> STILL blocked by HostSuspend.
        const pal::LifecycleTransition tVis = host.SetSuspendReason(pal::SuspendReason::Hidden, false);
        const pal::LifecycleTransition tPageShow = host.SetSuspendReason(pal::SuspendReason::PageSuspend, false);
        out.reasonEvents += 2;
        PAL_CHECK(s, tVis.reasonChanged && !tVis.becameRunning && tPageShow.reasonChanged && !tPageShow.becameRunning &&
                         host.Paused() && host.Revision() == 1,
                  "Still blocked until final reason clears");

        // Clear final reason (HostSuspend) -> single resume!
        const pal::LifecycleTransition tFinalResume = host.SetSuspendReason(pal::SuspendReason::HostSuspend, false);
        ++out.reasonEvents;
        PAL_CHECK(s, tFinalResume.reasonChanged && tFinalResume.becameHostUnblocked &&
                         tFinalResume.effectivePauseChanged && tFinalResume.becameRunning &&
                         tFinalResume.revision == 2,
                  "Clearing final host reason triggers single resume");
        PAL_CHECK(s, !host.Paused() && !host.Lifecycle().HostBlocked() && host.Revision() == 2 &&
                         host.Lifecycle().HostResumeTransitions() == 1 && host.releases == 1,
                  "Host fully running after final reason cleared");

        // Post-resume 1st frame has dt == 0 even after +120s jump; 2nd frame advances 1 tick!
        host.now = 220.0;
        PAL_CHECK(s, clock.Sample(svc) == 0.0, "First post-resume FrameClock sample returns 0");
        PAL_CHECK(s, app->Tick(0.0).IsOk() && app->CurrentTick() == 1, "First post-resume frame 0 steps");

        // Duplicate resumes while already running MUST NOT reset FrameClock!
        const pal::LifecycleTransition dupFocus = host.SetSuspendReason(pal::SuspendReason::Blur, false);
        const pal::LifecycleTransition dupVis = host.SetSuspendReason(pal::SuspendReason::Hidden, false);
        const pal::LifecycleTransition dupPage = host.SetSuspendReason(pal::SuspendReason::PageSuspend, false);
        const pal::LifecycleTransition dupHost = host.SetSuspendReason(pal::SuspendReason::HostSuspend, false);
        out.reasonEvents += 4;
        PAL_CHECK(s, !dupFocus.reasonChanged && !dupVis.reasonChanged && !dupPage.reasonChanged &&
                         !dupHost.reasonChanged && host.Revision() == 2,
                  "Duplicate resumes while running are strict no-ops");
        host.now = 220.125;
        const double postResumeDt = clock.Sample(svc);
        PAL_CHECK(s, postResumeDt == 0.125, "Duplicate resume while running preserves FrameClock epoch");
        PAL_CHECK(s, app->Tick(postResumeDt).IsOk() && app->CurrentTick() == 2,
                  "Post-resume live tick advances cleanly");

        // 7B. Player manual pause independence across overlapping host blur/hidden/resume!
        const pal::LifecycleTransition manOn = host.SetManualPaused(true);
        PAL_CHECK(s, manOn.manualPauseChanged && manOn.effectivePauseChanged && !manOn.becameHostBlocked &&
                         host.Lifecycle().ManualPaused() && !host.Lifecycle().HostBlocked() && host.Paused() &&
                         host.Lifecycle().CanAcceptUiInput() && !host.Lifecycle().CanAcceptGameplayInput() &&
                         !host.Lifecycle().CanStepSimulation() && host.releases == 1 && host.Revision() == 3,
                  "Manual pause stops simulation while keeping UI input open and not calling ReleaseKeys");
        PAL_CHECK(s, !host.SetManualPaused(true).manualPauseChanged && host.Revision() == 3,
                  "Duplicate SetManualPaused(true) is a no-op");

        // While manually paused: host blurs & hides -> releases menu keys ONCE, does not change manual pause.
        const pal::LifecycleTransition manBlur = host.SetSuspendReason(pal::SuspendReason::Blur, true);
        const pal::LifecycleTransition manHid = host.SetSuspendReason(pal::SuspendReason::Hidden, true);
        out.reasonEvents += 2;
        PAL_CHECK(s, manBlur.becameHostBlocked && manBlur.shouldReleaseInput && !manBlur.effectivePauseChanged &&
                         !manHid.shouldReleaseInput && host.releases == 2 && !host.Lifecycle().CanAcceptUiInput() &&
                         host.Lifecycle().ManualPaused() && host.Paused() && host.Revision() == 3,
                  "Host block while manually paused closes UI and releases keys once");

        // Host clears Blur & Hidden -> host unblocks (UI reopens), but ManualPaused REMAINS true!
        (void)host.SetSuspendReason(pal::SuspendReason::Blur, false);
        const pal::LifecycleTransition hostBack = host.SetSuspendReason(pal::SuspendReason::Hidden, false);
        out.reasonEvents += 2;
        PAL_CHECK(s, hostBack.becameHostUnblocked && !hostBack.becameRunning && !host.Lifecycle().HostBlocked() &&
                         host.Lifecycle().ManualPaused() && host.Paused() && host.Lifecycle().CanAcceptUiInput() &&
                         !host.Lifecycle().CanStepSimulation(),
                  "Clearing host reasons NEVER clears player manual pause");
        host.now = 300.0;
        PAL_CHECK(s, app->Tick(clock.Sample(svc)).IsOk() && app->CurrentTick() == 2,
                  "Simulation remains paused while ManualPaused is still true");
        PAL_CHECK(s, app->StepFixedTicks(5).IsOk() && app->CurrentTick() == 2,
                  "StepFixedTicks blocked while ManualPaused is true");

        // Player explicitly unpauses -> single resume, zero-dt first frame, then normal tick!
        const pal::LifecycleTransition manOff = host.SetManualPaused(false);
        PAL_CHECK(s, manOff.manualPauseChanged && manOff.effectivePauseChanged && manOff.becameRunning &&
                         !host.Lifecycle().ManualPaused() && !host.Paused() && host.Revision() == 4,
                  "Explicit SetManualPaused(false) resumes simulation");
        host.now = 400.0;
        PAL_CHECK(s, clock.Sample(svc) == 0.0 && app->Tick(0.0).IsOk() && app->CurrentTick() == 2,
                  "First frame after manual unpause anchors epoch with dt=0");
        host.now = 400.125;
        PAL_CHECK(s, app->Tick(clock.Sample(svc)).IsOk() && app->CurrentTick() == 3,
                  "Second frame after manual unpause advances tick");

        // 7C. DeviceLost two-phase recovery, failed retry, mid-recovery re-loss, SurfaceLost & OnSurfaceChanged.
        const pal::LifecycleTransition devLost1 = host.SetSuspendReason(pal::SuspendReason::DeviceLost, true);
        ++out.reasonEvents;
        PAL_CHECK(s, devLost1.reasonChanged && devLost1.becameHostBlocked && devLost1.shouldReleaseInput &&
                         devLost1.shouldStopAcquire && devLost1.deviceGeneration == 1 &&
                         !host.Lifecycle().SurfaceAvailable() && !host.Lifecycle().CanAcquireSurface() &&
                         host.releases == 3 && host.Revision() == 5,
                  "DeviceLost stops acquire, blocks host, bumps deviceGeneration to 1");

        // Duplicate DeviceLost while not recovering -> strict no-op (no gen bump, no release).
        const pal::LifecycleTransition devLostDup = host.SetSuspendReason(pal::SuspendReason::DeviceLost, true);
        ++out.reasonEvents;
        PAL_CHECK(s, !devLostDup.reasonChanged && !devLostDup.deviceRecoveryAborted &&
                         host.Lifecycle().DeviceGeneration() == 1 && host.releases == 3 && host.Revision() == 5,
                  "Duplicate DeviceLost does not bump generation or re-release");

        // Begin recovery -> keeps DeviceLost set and input/acquire CLOSED until rebuild completes!
        const uint64_t cand1 = host.Lifecycle().BeginDeviceRecovery();
        PAL_CHECK(s, cand1 == 1 && host.Lifecycle().DeviceRecoveryInProgress() &&
                         host.Lifecycle().HasReason(pal::SuspendReason::DeviceLost) &&
                         !host.Lifecycle().SurfaceAvailable() && !host.Lifecycle().CanAcceptGameplayInput(),
                  "BeginDeviceRecovery keeps DeviceLost active and input closed");

        // Failed rebuild -> allows same-generation retry, keeps input closed.
        PAL_CHECK(s, host.Lifecycle().FailDeviceRecovery(cand1) && !host.Lifecycle().DeviceRecoveryInProgress() &&
                         host.Lifecycle().DeviceGeneration() == 1 && host.Paused(),
                  "Failed device recovery keeps same generation for retry");
        const uint64_t cand1Retry = host.Lifecycle().BeginDeviceRecovery();
        PAL_CHECK(s, cand1Retry == 1 && host.Lifecycle().DeviceRecoveryInProgress(),
                  "Same-generation retry begins cleanly");

        // Mid-recovery DeviceLost -> aborts old candidate and advances deviceGeneration to 2 (no extra release/rev)!
        const pal::LifecycleTransition reLost = host.SetSuspendReason(pal::SuspendReason::DeviceLost, true);
        ++out.reasonEvents;
        PAL_CHECK(s, reLost.deviceRecoveryAborted && !reLost.becameHostBlocked && !reLost.shouldReleaseInput &&
                         reLost.deviceGeneration == 2 && !host.Lifecycle().DeviceRecoveryInProgress() &&
                         host.releases == 3 && host.Revision() == 5,
                  "Mid-recovery DeviceLost aborts stale candidate without duplicate release");

        // Stale candidate completion rejected!
        const pal::LifecycleTransition staleComplete = host.Lifecycle().CompleteDeviceRecovery(cand1Retry, true);
        PAL_CHECK(s, !staleComplete.reasonChanged && !staleComplete.becameRunning &&
                         host.Lifecycle().HasReason(pal::SuspendReason::DeviceLost) && host.Paused(),
                  "Stale device recovery candidate is rejected");

        // New recovery candidate on generation 2, overlapped with Blur!
        (void)host.SetSuspendReason(pal::SuspendReason::Blur, true);
        const uint64_t cand2 = host.Lifecycle().BeginDeviceRecovery();
        PAL_CHECK(s, cand2 == 2 && host.Lifecycle().DeviceRecoveryInProgress(), "Gen-2 recovery started");
        // Unverified redraw rejected!
        const pal::LifecycleTransition unverified = host.Lifecycle().CompleteDeviceRecovery(cand2, false);
        PAL_CHECK(s, !unverified.reasonChanged && host.Lifecycle().HasReason(pal::SuspendReason::DeviceLost),
                  "Unverified redraw cannot complete device recovery");
        // Verified redraw clears DeviceLost (SurfaceAvailable becomes true), but Blur still holds host blocked!
        const pal::LifecycleTransition gen2Done = host.Lifecycle().CompleteDeviceRecovery(cand2, true);
        ++out.recoveryCycles;
        PAL_CHECK(s, gen2Done.reasonChanged && !gen2Done.becameHostUnblocked && !gen2Done.becameRunning &&
                         !host.Lifecycle().HasReason(pal::SuspendReason::DeviceLost) &&
                         host.Lifecycle().SurfaceAvailable() && host.Lifecycle().HostBlocked() && host.Paused(),
                  "Device recovery clears DeviceLost while overlapping Blur still keeps host blocked");
        // Clearing Blur finally triggers single resume!
        const pal::LifecycleTransition afterDevFocus = host.SetSuspendReason(pal::SuspendReason::Blur, false);
        ++out.reasonEvents;
        PAL_CHECK(s, afterDevFocus.becameHostUnblocked && afterDevFocus.becameRunning && !host.Paused() &&
                         host.Revision() == 6,
                  "Clearing Blur after device recovery triggers single resume");

        // SurfaceLost & OnSurfaceChanged (rotation/resize).
        const pal::LifecycleTransition surfLost = host.SetSuspendReason(pal::SuspendReason::SurfaceLost, true);
        ++out.reasonEvents;
        PAL_CHECK(s, surfLost.reasonChanged && surfLost.shouldStopAcquire && surfLost.surfaceGeneration == 1 &&
                         !host.Lifecycle().SurfaceAvailable() && host.releases == 4,
                  "SurfaceLost stops acquire and bumps surfaceGeneration");
        const pal::LifecycleTransition surfRestored = host.SetSuspendReason(pal::SuspendReason::SurfaceLost, false);
        ++out.reasonEvents;
        PAL_CHECK(s, surfRestored.becameRunning && host.Lifecycle().SurfaceAvailable() && !host.Paused(),
                  "SurfaceLost cleared restores running state");
        const uint64_t rotGen = host.Lifecycle().OnSurfaceChanged(&host);
        PAL_CHECK(s, rotGen == 2 && host.releases == 5 && !host.Paused() && host.Lifecycle().SurfaceAvailable(),
                  "OnSurfaceChanged bumps surfaceGeneration and cancels active capture without pausing");

        // First-frame redraw gate before releasing input (RUNTIME_INTEGRATION.md):
        // - BeginAwaitingFirstFrame blocks both gameplay and UI input until exact (frameId, devGen, surfGen) matches.
        // - Wrong frameId, stale gen, surface change, or active suspend reason MUST keep input blocked.
        host.Lifecycle().BeginAwaitingFirstFrame(101u);
        PAL_CHECK(s, host.Lifecycle().IsAwaitingFirstFrame() && host.Lifecycle().PendingFirstFrameId() == 101u &&
                         host.Paused() && host.Lifecycle().CanAcquireSurface() &&
                         !host.Lifecycle().CanAcceptGameplayInput() && !host.Lifecycle().CanAcceptUiInput(),
                  "Awaiting first frame blocks both gameplay and UI input");
        const uint64_t frozenTick = app->CurrentTick();
        PAL_CHECK(s, app->StepFixedTicks(2).IsOk() && app->CurrentTick() == frozenTick,
                  "Kernel fixed steps remain frozen until a verified redraw");
        const uint64_t revBeforeConfirm = host.Revision();
        const uint64_t devGenNow = host.Lifecycle().DeviceGeneration();
        const uint64_t surfGenNow = host.Lifecycle().SurfaceGeneration();
        // Wrong frameId / deviceGen / surfaceGen rejected.
        PAL_CHECK(s, !host.Lifecycle().ConfirmFirstFrame(100u, devGenNow, surfGenNow).becameRunning &&
                         host.Lifecycle().IsAwaitingFirstFrame(),
                  "Wrong frameId cannot unlock first-frame gate");
        PAL_CHECK(s, !host.Lifecycle().ConfirmFirstFrame(101u, devGenNow + 1u, surfGenNow).becameRunning &&
                         host.Lifecycle().IsAwaitingFirstFrame(),
                  "Wrong deviceGeneration cannot unlock first-frame gate");
        PAL_CHECK(s, !host.Lifecycle().ConfirmFirstFrame(101u, devGenNow, surfGenNow + 1u).becameRunning &&
                         host.Lifecycle().IsAwaitingFirstFrame(),
                  "Wrong surfaceGeneration cannot unlock first-frame gate");
        // Surface resize during redraw invalidates pending attempt 101!
        const uint64_t rotGen2 = host.Lifecycle().OnSurfaceChanged(&host);
        PAL_CHECK(s, rotGen2 == surfGenNow + 1u && host.Lifecycle().PendingFirstFrameId() == 0u &&
                         host.Lifecycle().IsAwaitingFirstFrame(),
                  "OnSurfaceChanged invalidates in-flight first-frame attempt");
        PAL_CHECK(s, !host.Lifecycle().ConfirmFirstFrame(101u, devGenNow, rotGen2).becameRunning &&
                         host.Lifecycle().IsAwaitingFirstFrame(),
                  "Stale pre-resize frameId cannot unlock first-frame gate");
        // Blur revokes the existing attempt even if focus returns on the same surface.
        host.Lifecycle().BeginAwaitingFirstFrame(102u);
        (void)host.SetSuspendReason(pal::SuspendReason::Blur, true);
        PAL_CHECK(s, !host.Lifecycle().ConfirmFirstFrame(102u, devGenNow, rotGen2).becameRunning &&
                         host.Lifecycle().IsAwaitingFirstFrame(),
                  "HostBlocked prevents confirming first frame");
        const auto beforeRedraw = host.SetSuspendReason(pal::SuspendReason::Blur, false);
        PAL_CHECK(s, beforeRedraw.becameHostUnblocked && !beforeRedraw.becameRunning,
                  "Focus restoration alone does not signal gameplay resume");
        host.Lifecycle().BeginAwaitingFirstFrame(102u);
        PAL_CHECK(s, !host.Lifecycle().ConfirmFirstFrame(102u, devGenNow, rotGen2).becameRunning &&
                         !host.Lifecycle().CanStepSimulation() && !host.Lifecycle().CanAcceptUiInput(),
                  "A late pre-blur acknowledgement cannot reopen interaction");
        host.Lifecycle().BeginAwaitingFirstFrame(103u);
        host.Lifecycle().InvalidateFirstFrameAttempt();
        host.Lifecycle().BeginAwaitingFirstFrame(104u);
        PAL_CHECK(s, !host.Lifecycle().ConfirmFirstFrame(103u, devGenNow, rotGen2).becameRunning &&
                         host.Lifecycle().PendingFirstFrameId() == 104u,
                  "Late acknowledgement of a failed redraw cannot steal its retry");
        const pal::LifecycleTransition firstDone = host.Lifecycle().ConfirmFirstFrame(104u, devGenNow, rotGen2);
        PAL_CHECK(s, firstDone.becameRunning && firstDone.effectivePauseChanged &&
                         !host.Lifecycle().IsAwaitingFirstFrame() &&
                         host.Lifecycle().CanAcceptGameplayInput() && host.Lifecycle().CanAcceptUiInput() &&
                         host.Revision() > revBeforeConfirm,
                  "Matching first-frame confirmation unlocks input and bumps clock revision");
        // ConfirmFirstFrame under manual pause unlocks UI input without claiming effectivePauseChanged/becameRunning.
        (void)host.Lifecycle().SetManualPaused(true);
        host.Lifecycle().BeginAwaitingFirstFrame(105u);
        const pal::LifecycleTransition manualFirstDone = host.Lifecycle().ConfirmFirstFrame(105u, devGenNow, rotGen2);
        PAL_CHECK(s, !manualFirstDone.effectivePauseChanged && !manualFirstDone.becameRunning &&
                         !host.Lifecycle().IsAwaitingFirstFrame() && host.Lifecycle().CanAcceptUiInput() &&
                         !host.Lifecycle().CanAcceptGameplayInput() && host.Paused(),
                  "ConfirmFirstFrame while manually paused keeps effectivePauseChanged=false and unlocks UI");
        (void)host.Lifecycle().SetManualPaused(false);

        s.hash.MixU64(host.Revision());
        s.hash.MixU64(host.releases);
        s.hash.MixU64(host.Lifecycle().DeviceGeneration());
        s.hash.MixU64(host.Lifecycle().SurfaceGeneration());
        s.hash.MixU64(host.Lifecycle().HostSuspendTransitions());
        s.hash.MixU64(host.Lifecycle().HostResumeTransitions());

        app->Shutdown();
        app.Reset();
        CheckHostHeapClean(s, host, "Suite 7 host heap clean");
    }

    PAL_CHECK(s, alloc.ActiveCount() == allocBefore, "Suite 7 zero allocator leak");
    return out;
}

// ============================================================================
// Suite 8: 8-Slot AsyncReadQueue State Machine, Retired Slots, Exhaustion & Restart
// ============================================================================
struct AsyncSlotsSuiteResult {
    SuiteCounters counters;
    uint64_t delivered = 0;
    uint64_t retiredDrops = 0;
    uint64_t duplicateDrops = 0;
    uint64_t restarts = 0;
};

Result<Array<uint8_t>> MakeBytesResult(AllocatorContext alloc, Span<const uint8_t> src) {
    Array<uint8_t> arr(alloc);
    if (!arr.Reserve(src.Size())) {
        return Error{ErrorCode::OutOfMemory, "Test", "reserve"};
    }
    for (size_t i = 0; i < src.Size(); ++i) {
        if (!arr.TryPushBack(src[i])) {
            return Error{ErrorCode::OutOfCapacity, "Test", "push"};
        }
    }
    return arr;
}

struct QueueReentrantCtx {
    pal::AsyncReadQueue* queue = nullptr;
    AllocatorContext alloc{};
    CallbackLedger* followerLedger = nullptr;
    pal::Ticket cancelTarget{};
    pal::Ticket spawned{};
    bool selfCancelResult = true;
    bool otherCancelResult = false;
    bool submitOk = false;
    bool syncCompleteInCb = false;
    uint64_t created = 0;
    uint64_t destroyed = 0;
    uint64_t invoked = 0;

    pal::ReadCallback MakeCallback() noexcept {
        ++created;
        return pal::ReadCallback{
            [](void* raw, pal::Ticket ticket, Result<Array<uint8_t>>&&) {
                QueueReentrantCtx& ctx = *static_cast<QueueReentrantCtx*>(raw);
                ++ctx.invoked;
                // Re-entrant Pump() must be ignored; Cancel(self) must return false (already detached!).
                ctx.queue->Pump();
                ctx.selfCancelResult = ctx.queue->Cancel(ticket);
                if (ctx.cancelTarget.request != 0) {
                    ctx.otherCancelResult = ctx.queue->Cancel(ctx.cancelTarget);
                }
                if (ctx.followerLedger != nullptr) {
                    Result<pal::Ticket> next = ctx.queue->Submit("res://fixture", 3, ctx.followerLedger->MakeCallback());
                    ctx.submitOk = next.IsOk();
                    if (next.IsOk()) {
                        ctx.spawned = next.Value();
                        if (ctx.syncCompleteInCb) {
                            const uint8_t bytes[3] = {7, 8, 9};
                            (void)ctx.queue->CompleteFromProducer(next.Value(), MakeBytesResult(ctx.alloc, {bytes, 3}));
                        }
                    }
                }
            },
            this,
            [](void* raw) noexcept { ++static_cast<QueueReentrantCtx*>(raw)->destroyed; },
        };
    }
};

PAL_NOINLINE void RunAsyncSlots8A(TrackedAllocator& alloc, SuiteCounters& s, AsyncSlotsSuiteResult& out) {
    // 8A. 8-slot capacity, 9th rejected OutOfCapacity, Cancel -> Retired blocks slot reuse until producer returns!
    {
        pal::AsyncReadConfig cfg{};
        cfg.maxInFlightBytes = 1024;
        Unique<pal::AsyncReadQueue> queuePtr = MakeUnique<pal::AsyncReadQueue>(alloc.Context(), alloc.Context(), cfg);
        PAL_CHECK(s, static_cast<bool>(queuePtr), "8A allocate AsyncReadQueue");
        if (!queuePtr) {
            return;
        }
        pal::AsyncReadQueue& queue = *queuePtr;
        CallbackLedger ledger;
        queue.SetOwner(1, 1, 1, false);

        pal::Ticket tickets[8]{};
        for (unsigned i = 0; i < 8; ++i) {
            Result<pal::Ticket> r = queue.Submit("res://fixture", 128, ledger.MakeCallback());
            PAL_CHECK(s, r.IsOk(), "8A submit slot 0..7");
            tickets[i] = r.Value();
            PAL_CHECK(s, queue.SlotState(i) == pal::AsyncSlotState::InFlight, "8A slot enters InFlight");
        }
        PAL_CHECK(s, queue.Metrics().activeSlots == 8 && queue.Metrics().inFlightProducers == 8 &&
                         queue.Metrics().reservedBytes == 1024 && queue.Metrics().peakActiveSlots == 8 &&
                         queue.Metrics().peakInFlightBytes == 1024,
                  "8A metrics reflect 8 full slots & 1024B reserved");

        // 9th request rejected OutOfCapacity, callback destroyed immediately, 0 invocations!
        const uint64_t destBefore9 = ledger.destroyed;
        Result<pal::Ticket> r9 = queue.Submit("res://fixture", 0, ledger.MakeCallback());
        PAL_CHECK(s, r9.Code() == ErrorCode::OutOfCapacity && ledger.destroyed == destBefore9 + 1 &&
                         ledger.invoked == 0 && queue.Metrics().rejectedCapacity == 1,
                  "8A 9th request rejected OutOfCapacity with 0 callback");

        // Cancel slot 0 (producer still in-flight -> Retired, NOT Free! Slot & bytes MUST stay held!).
        const uint64_t destBeforeCancel = ledger.destroyed;
        PAL_CHECK(s, queue.Cancel(tickets[0]), "8A first Cancel on InFlight slot 0 returns true");
        PAL_CHECK(s, ledger.destroyed == destBeforeCancel + 1, "8A Cancel revokes & destroys callback immediately");
        PAL_CHECK(s, !queue.Cancel(tickets[0]), "8A duplicate Cancel on Retired slot 0 returns false");
        PAL_CHECK(s, queue.SlotState(0) == pal::AsyncSlotState::Retired && queue.Metrics().retiredSlots == 1 &&
                         queue.Metrics().activeSlots == 7 && queue.Metrics().inFlightProducers == 8 &&
                         queue.Metrics().reservedBytes == 1024,
                  "8A Retired slot holds slot occupancy and reserved bytes until producer returns");

        // Attempting to submit while slot 0 is Retired MUST STILL fail OutOfCapacity (cannot reuse Retired slot!).
        Result<pal::Ticket> blockedByRetired = queue.Submit("res://fixture", 0, ledger.MakeCallback());
        PAL_CHECK(s, blockedByRetired.Code() == ErrorCode::OutOfCapacity,
                  "8A Retired slot cannot be reused while producer is still in-flight");

        // Forged tickets (each of the 4 fields mutated) must NOT release or touch Retired slot 0!
        const pal::Ticket forged[4] = {
            {tickets[0].session + 1, tickets[0].world, tickets[0].request, tickets[0].version},
            {tickets[0].session, tickets[0].world + 1, tickets[0].request, tickets[0].version},
            {tickets[0].session, tickets[0].world, tickets[0].request + 99, tickets[0].version},
            {tickets[0].session, tickets[0].world, tickets[0].request, tickets[0].version + 1},
        };
        const uint8_t lateData[3] = {0xAA, 0xBB, 0xCC};
        for (const pal::Ticket& fk : forged) {
            PAL_CHECK(s, !queue.CompleteFromProducer(fk, MakeBytesResult(alloc.Context(), {lateData, 3})),
                      "8A forged completion dropped");
        }
        PAL_CHECK(s, queue.SlotState(0) == pal::AsyncSlotState::Retired && queue.Metrics().duplicateDrops == 4,
                  "8A forged completions leave Retired slot intact");

        // Late producer returns for Retired slot 0 -> drops payload, frees 128B & slot 0 -> Free!
        PAL_CHECK(s, !queue.CompleteFromProducer(tickets[0], MakeBytesResult(alloc.Context(), {lateData, 3})),
                  "8A late completion on Retired slot returns false and frees payload");
        PAL_CHECK(s, queue.SlotState(0) == pal::AsyncSlotState::Free && queue.Metrics().retiredSlots == 0 &&
                         queue.Metrics().inFlightProducers == 7 && queue.Metrics().reservedBytes == 896 &&
                         queue.Metrics().lateRetiredDrops == 1 && ledger.invoked == 0,
                  "8A Retired slot reclaimed cleanly after late producer return");

        // Now slot 0 CAN be reused with strictly higher request ID, and byte budget (128B left) is enforced!
        Result<pal::Ticket> overBudget = queue.Submit("res://fixture", 129, ledger.MakeCallback());
        PAL_CHECK(s, overBudget.Code() == ErrorCode::OutOfCapacity, "8A byte budget rejects 129B when 128B free");
        Result<pal::Ticket> reused0 = queue.Submit("res://fixture", 128, ledger.MakeCallback());
        PAL_CHECK(s, reused0.IsOk() && reused0.Value().request > tickets[7].request &&
                         queue.SlotState(0) == pal::AsyncSlotState::InFlight,
                  "8A freed slot 0 reused with higher request ID");

        // Duplicate late completion for OLD tickets[0] arrives AFTER slot 0 was reused -> must NOT corrupt reused0!
        PAL_CHECK(s, !queue.CompleteFromProducer(tickets[0], MakeBytesResult(alloc.Context(), {lateData, 3})),
                  "8A duplicate late completion for old ticket dropped safely");
        PAL_CHECK(s, queue.SlotState(0) == pal::AsyncSlotState::InFlight && queue.SlotTicket(0) == reused0.Value(),
                  "8A duplicate late completion does not touch newly allocated slot 0");

        // Cancel on Ready slot 1 frees slot & payload immediately!
        const uint8_t readyBytes[4] = {10, 20, 30, 40};
        PAL_CHECK(s, queue.CompleteFromProducer(tickets[1], MakeBytesResult(alloc.Context(), {readyBytes, 4})),
                  "8A slot 1 moves InFlight -> Ready");
        PAL_CHECK(s, queue.SlotState(1) == pal::AsyncSlotState::Ready, "8A slot 1 is Ready");
        // Duplicate completion on Ready slot 1 ignored without overwriting!
        PAL_CHECK(s, !queue.CompleteFromProducer(tickets[1], MakeBytesResult(alloc.Context(), {lateData, 3})),
                  "8A duplicate completion on Ready slot ignored");
        PAL_CHECK(s, queue.Cancel(tickets[1]) && queue.SlotState(1) == pal::AsyncSlotState::Free &&
                         !queue.Cancel(tickets[1]),
                  "8A Cancel on Ready slot frees immediately and second Cancel returns false");

        // Synchronous producer abort on slot 2 frees immediately!
        PAL_CHECK(s, queue.CancelRequest(tickets[2], true) && queue.SlotState(2) == pal::AsyncSlotState::Free,
                  "8A CancelRequest(producerAborted=true) frees InFlight slot immediately");

        // Oversized producer payload on slot 3 (> declaredBytes=128) delivers OutOfCapacity error!
        uint8_t oversized[140]{};
        PAL_CHECK(s, queue.CompleteFromProducer(tickets[3], MakeBytesResult(alloc.Context(), {oversized, 140})),
                  "8A oversized payload transitions to Ready with OutOfCapacity error");

        // Complete remaining live slots (reused0, 4, 5, 6, 7) cleanly and Pump!
        const uint8_t okBytes[3] = {1, 2, 3};
        PAL_CHECK(s, queue.CompleteFromProducer(reused0.Value(), MakeBytesResult(alloc.Context(), {okBytes, 3})),
                  "8A complete reused0");
        for (unsigned i = 4; i < 8; ++i) {
            PAL_CHECK(s, queue.CompleteFromProducer(tickets[i], MakeBytesResult(alloc.Context(), {okBytes, 3})),
                      "8A complete slot 4..7");
        }
        queue.Pump();
        PAL_CHECK(s, ledger.invoked == 6 && queue.IsDrained() && ledger.created == ledger.destroyed,
                  "8A Pump delivered all 6 remaining live slots and drained cleanly");
        out.delivered += queue.Metrics().deliveredCount;
        out.retiredDrops += queue.Metrics().lateRetiredDrops;
        out.duplicateDrops += queue.Metrics().duplicateDrops;
        s.hash.MixU64(queue.Metrics().deliveredCount);
        s.hash.MixU64(queue.Metrics().lateRetiredDrops);
        s.hash.MixU64(queue.Metrics().duplicateDrops);
    }
}

PAL_NOINLINE void RunAsyncSlots8B(TrackedAllocator& alloc, SuiteCounters& s, AsyncSlotsSuiteResult& out) {
    // 8B. Sequence exhaustion at UINT64_MAX refuses reuse even when all slots are Free!
    {
        pal::AsyncReadConfig cfg{};
        cfg.initialRequestSequence = UINT64_MAX - 2u;
        Unique<pal::AsyncReadQueue> queuePtr = MakeUnique<pal::AsyncReadQueue>(alloc.Context(), alloc.Context(), cfg);
        PAL_CHECK(s, static_cast<bool>(queuePtr), "8B allocate AsyncReadQueue");
        if (!queuePtr) {
            return;
        }
        pal::AsyncReadQueue& queue = *queuePtr;
        CallbackLedger ledger;
        queue.SetOwner(1, 1, 1, false);

        Result<pal::Ticket> tA = queue.Submit("res://fixture", 3, ledger.MakeCallback());
        Result<pal::Ticket> tB = queue.Submit("res://fixture", 3, ledger.MakeCallback());
        PAL_CHECK(s, tA.IsOk() && tA.Value().request == UINT64_MAX - 1u, "8B penultimate request ID");
        PAL_CHECK(s, tB.IsOk() && tB.Value().request == UINT64_MAX, "8B final UINT64_MAX request ID");

        // Complete & drain both slots so ALL 8 slots are Free!
        const uint8_t bytes[3] = {5, 6, 7};
        PAL_CHECK(s, queue.CompleteFromProducer(tA.Value(), MakeBytesResult(alloc.Context(), {bytes, 3})), "8B done A");
        PAL_CHECK(s, queue.CompleteFromProducer(tB.Value(), MakeBytesResult(alloc.Context(), {bytes, 3})), "8B done B");
        queue.Pump();
        PAL_CHECK(s, queue.IsDrained() && ledger.invoked == 2, "8B drained with all 8 slots Free");

        // Next submit MUST STILL fail OutOfCapacity — sequence exhaustion refuses reuse!
        const uint64_t destBefore = ledger.destroyed;
        Result<pal::Ticket> tWrap = queue.Submit("res://fixture", 3, ledger.MakeCallback());
        PAL_CHECK(s, tWrap.Code() == ErrorCode::OutOfCapacity && ledger.destroyed == destBefore + 1 &&
                         ledger.invoked == 2,
                  "8B UINT64_MAX sequence exhaustion refuses reuse with 0 callback");
        out.delivered += queue.Metrics().deliveredCount;
        s.hash.MixU64(queue.Metrics().rejectedCapacity);
    }
}

PAL_NOINLINE void RunAsyncSlots8C(TrackedAllocator& alloc, SuiteCounters& s, AsyncSlotsSuiteResult& out) {
    // 8C. Callback re-entrancy (detach before invoke, re-entrant Submit deferred even if sync-completed, per-pump budget).
    {
        pal::AsyncReadConfig cfg{};
        cfg.maxPumpDeliveryBytes = 4;
        Unique<pal::AsyncReadQueue> queuePtr = MakeUnique<pal::AsyncReadQueue>(alloc.Context(), alloc.Context(), cfg);
        PAL_CHECK(s, static_cast<bool>(queuePtr), "8C allocate AsyncReadQueue");
        if (!queuePtr) {
            return;
        }
        pal::AsyncReadQueue& queue = *queuePtr;
        CallbackLedger follower;
        CallbackLedger other;
        QueueReentrantCtx rctx;
        rctx.queue = &queue;
        rctx.alloc = alloc.Context();
        rctx.followerLedger = &follower;
        rctx.syncCompleteInCb = true;

        Result<pal::Ticket> t0 = queue.Submit("res://fixture", 3, rctx.MakeCallback());
        Result<pal::Ticket> t1 = queue.Submit("res://fixture", 3, other.MakeCallback());
        Result<pal::Ticket> t2 = queue.Submit("res://fixture", 3, other.MakeCallback());
        PAL_CHECK(s, t0.IsOk() && t1.IsOk() && t2.IsOk(), "8C submit 3 reads");
        rctx.cancelTarget = t1.Value();

        const uint8_t b3[3] = {1, 2, 3};
        PAL_CHECK(s, queue.CompleteFromProducer(t0.Value(), MakeBytesResult(alloc.Context(), {b3, 3})), "8C ready t0");
        PAL_CHECK(s, queue.CompleteFromProducer(t1.Value(), MakeBytesResult(alloc.Context(), {b3, 3})), "8C ready t1");
        PAL_CHECK(s, queue.CompleteFromProducer(t2.Value(), MakeBytesResult(alloc.Context(), {b3, 3})), "8C ready t2");

        // Pump #1: delivers t0 (3B); callback cancels t1, submits+completes spawned (request > end),
        // t2 (3B) exceeds 4B per-pump budget after t0 (3+3=6 > 4) so t2 defers to Pump #2!
        queue.Pump();
        PAL_CHECK(s, rctx.invoked == 1 && rctx.destroyed == 1 && !rctx.selfCancelResult && rctx.otherCancelResult &&
                         rctx.submitOk,
                  "8C t0 detached before invoke, Cancel(self)=false, Cancel(t1)=true, Submit inside cb ok");
        PAL_CHECK(s, follower.invoked == 0 && other.invoked == 0 && other.destroyed == 1,
                  "8C spawned read deferred to next Pump; t1 canceled; t2 deferred by per-pump byte budget");

        // Pump #2: delivers spawned (slot 0, 3B); t2 (slot 2, 3B) deferred to Pump #3 by 4B budget.
        queue.Pump();
        PAL_CHECK(s, follower.invoked == 1 && follower.lastTicket == rctx.spawned && other.invoked == 0,
                  "8C Pump #2 delivers callback-spawned read");

        // Pump #3: delivers t2 cleanly.
        queue.Pump();
        PAL_CHECK(s, other.invoked == 1 && other.destroyed == 2 && queue.IsDrained(),
                  "8C Pump #3 delivers budget-deferred t2 and drains cleanly");
        out.delivered += queue.Metrics().deliveredCount;
        s.hash.MixU64(queue.Metrics().pumpCalls);
    }
}

PAL_NOINLINE void RunAsyncSlots8D(TrackedAllocator& alloc, SuiteCounters& s, AsyncSlotsSuiteResult& out) {
    // 8D. World switch with same-slot late arrival MUST NOT write or notify new world!
    {
        Unique<pal::AsyncReadQueue> queuePtr =
            MakeUnique<pal::AsyncReadQueue>(alloc.Context(), alloc.Context(), pal::AsyncReadConfig{});
        PAL_CHECK(s, static_cast<bool>(queuePtr), "8D allocate AsyncReadQueue");
        if (!queuePtr) {
            return;
        }
        pal::AsyncReadQueue& queue = *queuePtr;
        CallbackLedger world1Ledger;
        CallbackLedger world2Ledger;
        queue.SetOwner(1, 100, 1, false);

        Result<pal::Ticket> w1t = queue.Submit("res://fixture", 256, world1Ledger.MakeCallback());
        PAL_CHECK(s, w1t.IsOk() && queue.SlotState(0) == pal::AsyncSlotState::InFlight, "8D world 1 read on slot 0");

        // Switch world 100 -> 200: revokes world 1 callback immediately, retires slot 0 until producer returns!
        queue.SetOwner(1, 200, 1, true);
        PAL_CHECK(s, world1Ledger.destroyed == 1 && world1Ledger.invoked == 0 &&
                         queue.SlotState(0) == pal::AsyncSlotState::Retired && queue.Metrics().reservedBytes == 256,
                  "8D world switch revokes callback immediately and retires in-flight slot 0");

        // World 2 submits read -> gets slot 1 (slot 0 is Retired!).
        Result<pal::Ticket> w2t1 = queue.Submit("res://fixture", 64, world2Ledger.MakeCallback());
        PAL_CHECK(s, w2t1.IsOk() && queue.SlotState(0) == pal::AsyncSlotState::Retired &&
                         queue.SlotState(1) == pal::AsyncSlotState::InFlight,
                  "8D world 2 cannot overwrite Retired slot 0");

        // World 1 late producer returns -> drops old bytes, frees slot 0, zero effect on world 2!
        const uint8_t oldWorldBytes[2] = {0xDE, 0xAD};
        PAL_CHECK(s, !queue.CompleteFromProducer(w1t.Value(), MakeBytesResult(alloc.Context(), {oldWorldBytes, 2})),
                  "8D late world-1 result dropped");
        PAL_CHECK(s, queue.SlotState(0) == pal::AsyncSlotState::Free && world1Ledger.invoked == 0 &&
                         world2Ledger.invoked == 0 && queue.Metrics().reservedBytes == 64,
                  "8D late world-1 result freed slot 0 without touching world 2");

        // World 2 reuses slot 0, then a DUPLICATE late world-1 completion arrives for slot 0!
        Result<pal::Ticket> w2t0 = queue.Submit("res://fixture", 64, world2Ledger.MakeCallback());
        PAL_CHECK(s, w2t0.IsOk() && queue.SlotState(0) == pal::AsyncSlotState::InFlight,
                  "8D world 2 reuses freed slot 0");
        PAL_CHECK(s, !queue.CompleteFromProducer(w1t.Value(), MakeBytesResult(alloc.Context(), {oldWorldBytes, 2})),
                  "8D duplicate late world-1 result on reused slot 0 rejected by full 4-field Ticket");

        // World 2 completions deliver exact world-2 bytes (0x42 + 0x55)!
        const uint8_t w2BytesA[2] = {0x42, 0x01};
        const uint8_t w2BytesB[2] = {0x55, 0x02};
        PAL_CHECK(s, queue.CompleteFromProducer(w2t0.Value(), MakeBytesResult(alloc.Context(), {w2BytesA, 2})),
                  "8D complete w2t0");
        PAL_CHECK(s, queue.CompleteFromProducer(w2t1.Value(), MakeBytesResult(alloc.Context(), {w2BytesB, 2})),
                  "8D complete w2t1");
        queue.Pump();
        PAL_CHECK(s, world1Ledger.invoked == 0 && world2Ledger.invoked == 2 &&
                         world2Ledger.sumFirstBytes == (0x42u + 0x55u) && queue.IsDrained(),
                  "8D world 2 receives only world-2 bytes; old world never wrote new instance");
        out.delivered += queue.Metrics().deliveredCount;
        out.retiredDrops += queue.Metrics().lateRetiredDrops;
        out.duplicateDrops += queue.Metrics().duplicateDrops;
        s.hash.MixU64(world2Ledger.sumFirstBytes);
    }
}

PAL_NOINLINE void RunAsyncSlots8E(TrackedAllocator& alloc, SuiteCounters& s, AsyncSlotsSuiteResult& out) {
    // 8E. Shutdown with active InFlight + Ready reads -> drain -> Restart -> same path readable!
    {
        Unique<pal::AsyncReadQueue> queuePtr =
            MakeUnique<pal::AsyncReadQueue>(alloc.Context(), alloc.Context(), pal::AsyncReadConfig{});
        PAL_CHECK(s, static_cast<bool>(queuePtr), "8E allocate AsyncReadQueue");
        if (!queuePtr) {
            return;
        }
        pal::AsyncReadQueue& queue = *queuePtr;
        CallbackLedger s1Ledger;
        CallbackLedger s2Ledger;
        queue.SetOwner(1, 1, 1, false);

        Result<pal::Ticket> tIn0 = queue.Submit("res://fixture", 32, s1Ledger.MakeCallback());
        Result<pal::Ticket> tIn1 = queue.Submit("res://fixture", 32, s1Ledger.MakeCallback());
        Result<pal::Ticket> tRd0 = queue.Submit("res://fixture", 32, s1Ledger.MakeCallback());
        Result<pal::Ticket> tRd1 = queue.Submit("res://fixture", 32, s1Ledger.MakeCallback());
        PAL_CHECK(s, tIn0.IsOk() && tIn1.IsOk() && tRd0.IsOk() && tRd1.IsOk(), "8E submit 4 reads before shutdown");

        const uint8_t preBytes[3] = {1, 2, 3};
        PAL_CHECK(s, queue.CompleteFromProducer(tRd0.Value(), MakeBytesResult(alloc.Context(), {preBytes, 3})),
                  "8E make tRd0 Ready");
        PAL_CHECK(s, queue.CompleteFromProducer(tRd1.Value(), MakeBytesResult(alloc.Context(), {preBytes, 3})),
                  "8E make tRd1 Ready");

        // BeginShutdown: revokes all 4 callbacks immediately, frees 2 Ready, retires 2 InFlight!
        queue.BeginShutdown();
        PAL_CHECK(s, queue.IsClosed() && !queue.IsDrained() && s1Ledger.destroyed == 4 && s1Ledger.invoked == 0 &&
                         queue.Metrics().activeSlots == 0 && queue.Metrics().retiredSlots == 2 &&
                         queue.Metrics().inFlightProducers == 2 && queue.Metrics().reservedBytes == 64,
                  "8E BeginShutdown revokes all callbacks, frees Ready, retains InFlight as Retired");

        // Duplicate BeginShutdown is idempotent.
        queue.BeginShutdown();
        PAL_CHECK(s, s1Ledger.destroyed == 4 && queue.Metrics().retiredSlots == 2, "8E duplicate BeginShutdown no-op");

        // New reads rejected while closed; Restart rejected while producers still in-flight!
        const uint64_t s2DestBefore = s2Ledger.destroyed;
        PAL_CHECK(s, queue.Submit("res://fixture", 3, s2Ledger.MakeCallback()).Code() == ErrorCode::InvalidState &&
                         s2Ledger.destroyed == s2DestBefore + 1,
                  "8E Submit while closed rejected with 0 callback");
        PAL_CHECK(s, queue.Restart(2, 1, 1).Code() == ErrorCode::InvalidState,
                  "8E Restart refused while Retired producers still in-flight");

        // Both late producers return (one via CompleteFromProducer, one via ReleaseRetiredProducer) -> drained!
        PAL_CHECK(s, !queue.CompleteFromProducer(tIn0.Value(), MakeBytesResult(alloc.Context(), {preBytes, 3})),
                  "8E late tIn0 dropped on shutdown");
        PAL_CHECK(s, queue.ReleaseRetiredProducer(tIn1.Value()), "8E late tIn1 released on shutdown");
        PAL_CHECK(s, queue.IsDrained() && queue.Metrics().reservedBytes == 0, "8E queue fully drained");

        // Restart with invalid owner rejected; valid Restart succeeds and preserves monotonic request IDs!
        const uint64_t seqBeforeRestart = queue.NextRequestSequence();
        PAL_CHECK(s, queue.Restart(0, 1, 1).Code() == ErrorCode::InvalidArgument, "8E Restart session=0 rejected");
        PAL_CHECK(s, queue.Restart(2, 1, 1).IsOk() && !queue.IsClosed() &&
                         queue.NextRequestSequence() == seqBeforeRestart,
                  "8E Restart succeeds and preserves monotonic request sequence");
        ++out.restarts;

        // Post-restart first operation: same path "res://fixture" is readable cleanly!
        Result<pal::Ticket> afterRestart = queue.Submit("res://fixture", 3, s2Ledger.MakeCallback());
        PAL_CHECK(s, afterRestart.IsOk() && afterRestart.Value().session == 2 &&
                         afterRestart.Value().request > seqBeforeRestart,
                  "8E post-restart read on same path accepted with new session & higher request ID");
        PAL_CHECK(s, queue.IsInFlight(afterRestart.Value()) &&
                         queue.ValidateProducerTicket(afterRestart.Value(), 3).IsOk() &&
                         queue.ValidateProducerTicket(afterRestart.Value(), 4).Code() == ErrorCode::OutOfCapacity,
                  "8E ValidateProducerTicket checks InFlight state and declaredBytes cap");
        PAL_CHECK(s, queue.CompleteFromProducer(afterRestart.Value(), MakeBytesResult(alloc.Context(), {preBytes, 3})),
                  "8E post-restart producer complete");
        PAL_CHECK(s, !queue.IsInFlight(afterRestart.Value()) &&
                         queue.ValidateProducerTicket(afterRestart.Value(), 3).Code() == ErrorCode::NotFound,
                  "8E completed ticket no longer passes ValidateProducerTicket");
        queue.Pump();
        PAL_CHECK(s, s2Ledger.invoked == 1 && s2Ledger.lastCode == ErrorCode::Ok && s2Ledger.lastBytesSize == 3 &&
                         s2Ledger.lastTicket == afterRestart.Value() && s1Ledger.invoked == 0 && queue.IsDrained(),
                  "8E post-restart read on same path delivers exact bytes once");

        // Verify declaredBytes == 0 still enforces maxInFlightBytes budget (PAL §4.1.1).
        {
            pal::AsyncReadConfig budgetCfg{};
            budgetCfg.maxInFlightBytes = 16;
            Unique<pal::AsyncReadQueue> bqPtr =
                MakeUnique<pal::AsyncReadQueue>(alloc.Context(), alloc.Context(), budgetCfg);
            PAL_CHECK(s, static_cast<bool>(bqPtr), "8E allocate budgeted AsyncReadQueue");
            if (bqPtr) {
                pal::AsyncReadQueue& bq = *bqPtr;
                CallbackLedger bLedger;
                Result<pal::Ticket> zt = bq.ReadFileAsync("res://fixture", bLedger.MakeCallback());
                PAL_CHECK(s, zt.IsOk(), "8E declaredBytes=0 submit accepted");
                PAL_CHECK(s, bq.ValidateProducerTicket(zt.Value(), 16).IsOk() &&
                                 bq.ValidateProducerTicket(zt.Value(), 17).Code() == ErrorCode::OutOfCapacity,
                          "8E declaredBytes=0 ValidateProducerTicket enforces maxInFlightBytes");
                // SetOwner(..., retireExisting=false) makes IsInFlight match ValidateProducerTicket (both reject stale owner).
                bq.SetOwner(99, 99, 1, false);
                PAL_CHECK(s, !bq.IsInFlight(zt.Value()) &&
                                 bq.ValidateProducerTicket(zt.Value(), 8).Code() == ErrorCode::InvalidState,
                          "8E IsInFlight and ValidateProducerTicket both reject stale owner");
                bq.SetOwner(1, 1, 1, false);
                PAL_CHECK(s, bq.IsInFlight(zt.Value()), "8E restoring owner restores IsInFlight");
                uint8_t tooBig[20]{};
                PAL_CHECK(s, bq.CompleteFromProducer(zt.Value(), MakeBytesResult(alloc.Context(), {tooBig, 20})),
                          "8E declaredBytes=0 oversized payload moves to Ready with OutOfCapacity");
                bq.Pump();
                PAL_CHECK(s, bLedger.invoked == 1 && bLedger.lastCode == ErrorCode::OutOfCapacity && bq.IsDrained(),
                          "8E declaredBytes=0 oversized payload delivered OutOfCapacity and drained");
            }
        }

        // Also test HeadlessHost BeginShutdown -> Restart -> same path readable!
        pal::HeadlessHost host;
        CallbackLedger hl1;
        CallbackLedger hl2;
        PAL_CHECK(s, host.ReadFileAsync("res://fixture", hl1.MakeCallback()).IsOk(), "8E Headless pre-shutdown read");
        host.BeginShutdown();
        PAL_CHECK(s, hl1.destroyed == 1 && hl1.invoked == 0, "8E Headless BeginShutdown revokes pending");
        PAL_CHECK(s, host.ReadFileAsync("res://fixture", hl2.MakeCallback()).Code() == ErrorCode::InvalidState,
                  "8E Headless rejects reads while closed");
        PAL_CHECK(s, host.Restart(2, 1, 1).IsOk(), "8E Headless Restart succeeds");
        ++out.restarts;
        PAL_CHECK(s, host.ReadFileAsync("res://fixture", hl2.MakeCallback()).IsOk(), "8E Headless post-restart read");
        host.Pump();
        PAL_CHECK(s, hl2.invoked == 1 && hl2.lastBytesSize == 3 && hl1.invoked == 0,
                  "8E Headless post-restart same path delivers cleanly");
        CheckHostHeapClean(s, host, "Suite 8E HeadlessHost heap clean");

        out.delivered += queue.Metrics().deliveredCount;
        out.retiredDrops += queue.Metrics().lateRetiredDrops;
        out.duplicateDrops += queue.Metrics().duplicateDrops;
        s.hash.MixU64(afterRestart.Value().request);
        s.hash.MixU64(queue.Metrics().lateRetiredDrops);
    }
}

PAL_NOINLINE void RunAsyncSlots8F(TrackedAllocator& alloc, SuiteCounters& s, AsyncSlotsSuiteResult& out) {
    CallbackLedger original;
    CallbackLedger refill;
    pal::AsyncReadConfig cfg{};
    cfg.maxPumpDeliveryBytes = 3;
    pal::AsyncReadQueue queue(alloc.Context(), cfg);
    const uint8_t bytes[] = {1, 2, 3, 4};
    const auto submitReady = [&queue, &alloc, &bytes](CallbackLedger& ledger, size_t count) {
        Result<pal::Ticket> ticket = queue.Submit("res://fixture", count, ledger.MakeCallback());
        return ticket.IsOk() &&
               queue.CompleteFromProducer(ticket.Value(), MakeBytesResult(alloc.Context(), {bytes, count}));
    };
    // Every Pump frees just one slot. Keep refilling it, even when the oldest
    // waiting request is larger than the budget and must be delivered alone.
    for (size_t i = 0; i < pal::kAsyncReadSlots; ++i) {
        PAL_CHECK(s, submitReady(original, i + 1 == pal::kAsyncReadSlots ? 4u : 3u), "8F fill ready slots");
    }
    for (size_t i = 0; i <= pal::kAsyncReadSlots; ++i) {
        const uint64_t allocs = alloc.TotalAllocs();
        queue.Pump();
        PAL_CHECK(s, alloc.TotalAllocs() == allocs && queue.Metrics().deliveredCount == i + 1,
                  "8F each budgeted Pump delivers exactly one payload without allocating");
        if (i < pal::kAsyncReadSlots) {
            PAL_CHECK(s, submitReady(refill, 3), "8F refill freed slot");
        }
    }
    PAL_CHECK(s, original.invoked == pal::kAsyncReadSlots && original.lastBytesSize == 4,
              "8F continuous slot reuse cannot starve a waiting payload");
    for (size_t i = 1; i < pal::kAsyncReadSlots; ++i) {
        queue.Pump();
    }
    PAL_CHECK(s, queue.IsDrained() && refill.invoked == pal::kAsyncReadSlots &&
                     original.destroyed == original.created && refill.destroyed == refill.created,
              "8F all original and refill callbacks drain exactly once");
    PAL_CHECK(s, submitReady(original, 4) && submitReady(refill, 0), "8F oversized followed by empty payload");
    queue.Pump();
    PAL_CHECK(s, queue.IsDrained() && refill.lastBytesSize == 0 && refill.invoked == pal::kAsyncReadSlots + 1,
              "8F zero-byte completion costs no budget even after a single oversized delivery");
    out.delivered += queue.Metrics().deliveredCount;
    s.hash.MixU64(queue.Metrics().pumpCalls);
}

PAL_NOINLINE AsyncSlotsSuiteResult RunAsyncSlotsSuite(TrackedAllocator& alloc) {
    AsyncSlotsSuiteResult out;
    SuiteCounters& s = out.counters;
    const uint64_t allocBefore = alloc.ActiveCount();
    RunAsyncSlots8A(alloc, s, out);
    RunAsyncSlots8B(alloc, s, out);
    RunAsyncSlots8C(alloc, s, out);
    RunAsyncSlots8D(alloc, s, out);
    RunAsyncSlots8E(alloc, s, out);
    RunAsyncSlots8F(alloc, s, out);
    PAL_CHECK(s, alloc.ActiveCount() == allocBefore, "Suite 8 zero allocator leak");
    return out;
}

// ============================================================================
// Suite 9: Gamepad Connection Lifecycle & Bounded Haptics/Rumble Policy
// ============================================================================
struct SpyHapticsEvent {
    uint32_t slotIndex = 0u;
    uint64_t deviceGeneration = 0u;
    pal::HapticsMotorState motors{};
};

class SpyHapticsSink final : public pal::IHapticsSink {
public:
    static constexpr size_t kMaxRecorded = 64u;
    FixedArray<SpyHapticsEvent, kMaxRecorded> events{};
    uint64_t totalWrites = 0u;
    uint64_t zeroWrites = 0u;
    uint32_t recorded = 0u;

    void ApplyMotorState(uint32_t slotIndex, uint64_t deviceGeneration, pal::HapticsMotorState motors) override {
        ++totalWrites;
        if (!motors.IsActive()) {
            ++zeroWrites;
        }
        if (recorded < kMaxRecorded) {
            events[recorded++] = {slotIndex, deviceGeneration, motors};
        }
    }

    [[nodiscard]] SpyHapticsEvent Last() const noexcept {
        return recorded > 0u ? events[recorded - 1u] : SpyHapticsEvent{};
    }
};

struct HapticsSuiteResult {
    SuiteCounters counters;
    uint64_t transitions = 0;
    uint64_t pulses = 0;
    uint64_t autoMutes = 0;
};

PAL_NOINLINE HapticsSuiteResult RunHapticsSuite(TrackedAllocator& alloc) {
    HapticsSuiteResult out;
    SuiteCounters& s = out.counters;
    const uint64_t totalAllocsBefore = alloc.TotalAllocs();
    const uint64_t activeBefore = alloc.ActiveCount();

    const float kFNaN = std::numeric_limits<float>::quiet_NaN();
    const float kFNegNaN = -std::numeric_limits<float>::quiet_NaN();
    const float kFPosInf = std::numeric_limits<float>::infinity();
    const float kFNegInf = -std::numeric_limits<float>::infinity();
    const double kDNaN = std::numeric_limits<double>::quiet_NaN();
    const double kDPosInf = std::numeric_limits<double>::infinity();
    const double kDNegInf = -std::numeric_limits<double>::infinity();

    // 9A. Gamepad connect/disconnect lifecycle, 4-pad capacity & monotonic deviceGeneration.
    {
        SpyHapticsSink sink;
        pal::PalHapticsController ctrl(&sink);

        PAL_CHECK(s, ctrl.ConnectedCount() == 0u && ctrl.ActiveRumbleCount() == 0u && !ctrl.IsMuted(),
                  "9A initial controller state empty and unmuted");
        PAL_CHECK(s, ctrl.Slot(pal::kMaxGamepadSlots) == nullptr, "9A Slot(4) returns nullptr");
        PAL_CHECK(s, !ctrl.CurrentMotors(pal::kMaxGamepadSlots).IsActive(), "9A CurrentMotors(4) zero");
        PAL_CHECK(s, ctrl.ConnectGamepad(pal::kMaxGamepadSlots, 1u).Code() == ErrorCode::InvalidArgument,
                  "9A ConnectGamepad slot 4 rejected");
        PAL_CHECK(s, ctrl.DisconnectGamepad(pal::kMaxGamepadSlots).Code() == ErrorCode::InvalidArgument,
                  "9A DisconnectGamepad slot 4 rejected");
        PAL_CHECK(s, ctrl.CancelSlot(pal::kMaxGamepadSlots).Code() == ErrorCode::InvalidArgument,
                  "9A CancelSlot slot 4 rejected");

        for (uint32_t i = 0u; i < pal::kMaxGamepadSlots; ++i) {
            const pal::GamepadSlotState* slot = ctrl.Slot(i);
            PAL_CHECK(s, slot != nullptr && slot->slotIndex == i && !slot->connected && slot->deviceGeneration == 0u,
                      "9A initial slot state");
            const Result<uint64_t> gen = ctrl.ConnectGamepad(i, 100u + i, true);
            PAL_CHECK(s, gen.IsOk() && gen.Value() == 1u, "9A first connect bumps generation to 1");
            s.hash.MixU64(gen.Value());
        }
        PAL_CHECK(s, ctrl.ConnectedCount() == 4u && ctrl.Metrics().connectTransitions == 4u, "9A 4 pads connected");

        // Idempotent duplicate connect with same hostDeviceId does not bump generation.
        const Result<uint64_t> dupConn = ctrl.ConnectGamepad(0u, 100u, true);
        PAL_CHECK(s, dupConn.IsOk() && dupConn.Value() == 1u && ctrl.Metrics().connectTransitions == 4u,
                  "9A duplicate identical connect is idempotent");

        // Disconnect & reconnect slot 1 strictly bumps generation 1 -> 2 -> 3.
        const Result<uint64_t> disc1 = ctrl.DisconnectGamepad(1u);
        PAL_CHECK(s, disc1.IsOk() && disc1.Value() == 2u && ctrl.ConnectedCount() == 3u,
                  "9A disconnect bumps generation to 2");
        const Result<uint64_t> dupDisc1 = ctrl.DisconnectGamepad(1u);
        PAL_CHECK(s, dupDisc1.IsOk() && dupDisc1.Value() == 2u && ctrl.Metrics().disconnectTransitions == 1u,
                  "9A duplicate disconnect is idempotent");
        PAL_CHECK(s, ctrl.RequestPulse({1u, 0.5f, 0.5f, 200u, 0u}).Code() == ErrorCode::InvalidState,
                  "9A pulse on disconnected slot rejected");
        const Result<uint64_t> reconn1 = ctrl.ConnectGamepad(1u, 101u, true);
        PAL_CHECK(s, reconn1.IsOk() && reconn1.Value() == 3u && ctrl.ConnectedCount() == 4u,
                  "9A reconnect bumps generation to 3");

        // Stale expectedGeneration rejected with StaleLease; current generation accepted.
        PAL_CHECK(s, ctrl.RequestPulse({1u, 0.5f, 0.5f, 200u, 1u}).Code() == ErrorCode::StaleLease,
                  "9A stale expectedGeneration rejected");
        PAL_CHECK(s, ctrl.RequestPulse({1u, 0.5f, 0.5f, 200u, 2u}).Code() == ErrorCode::StaleLease,
                  "9A disconnected expectedGeneration rejected");
        PAL_CHECK(s, ctrl.RequestPulse({1u, 0.5f, 0.25f, 200u, 3u}).IsOk(), "9A current expectedGeneration accepted");

        // Hot-swap on occupied slot 1 while rumbling zeroes old device and bumps generation 3 -> 4 -> 5.
        const uint64_t zeroBeforeSwap = sink.zeroWrites;
        const Result<uint64_t> swapGen = ctrl.ConnectGamepad(1u, 999u, true);
        PAL_CHECK(s, swapGen.IsOk() && swapGen.Value() == 5u, "9A hot-swap bumps generation monotonically to 5");
        PAL_CHECK(s, sink.zeroWrites == zeroBeforeSwap + 1u && sink.Last().deviceGeneration == 3u &&
                         !sink.Last().motors.IsActive(),
                  "9A hot-swap immediately zeroes old pad rumble on old generation");
        PAL_CHECK(s, !ctrl.Slot(1u)->IsRumbleActive() && ctrl.Slot(1u)->hostDeviceId == 999u,
                  "9A new hot-swapped pad starts idle");

        // Unsupported haptics pad rejects pulse; revoking hapticsSupported mid-rumble zeroes motor.
        PAL_CHECK(s, ctrl.RequestPulse({2u, 0.4f, 0.4f, 500u, 0u}).IsOk(), "9A slot 2 starts rumbling");
        const uint64_t zeroBeforeUnsup = sink.zeroWrites;
        PAL_CHECK(s, ctrl.ConnectGamepad(2u, 102u, false).IsOk(), "9A slot 2 marks haptics unsupported");
        PAL_CHECK(s, sink.zeroWrites == zeroBeforeUnsup + 1u && !ctrl.Slot(2u)->IsRumbleActive(),
                  "9A revoking hapticsSupported immediately stops active rumble");
        PAL_CHECK(s, ctrl.RequestPulse({2u, 0.4f, 0.4f, 500u, 0u}).Code() == ErrorCode::UnsupportedPlatform,
                  "9A unsupported haptics slot rejects pulse");

        out.transitions += ctrl.Metrics().connectTransitions + ctrl.Metrics().disconnectTransitions;
        out.pulses += ctrl.Metrics().pulsesAccepted;
        s.hash.MixU64(swapGen.Value());
        s.hash.MixU64(ctrl.Metrics().pulsesRejectedStaleGeneration);
    }

    // 9B. Clamping, zero-pulse cancel, deterministic unscaled-dt expiry & NaN/Inf/negative rejection.
    {
        SpyHapticsSink sink;
        pal::PalHapticsController ctrl(&sink);
        PAL_CHECK(s, ctrl.ConnectGamepad(0u, 10u, true).IsOk() && ctrl.ConnectGamepad(1u, 11u, true).IsOk(),
                  "9B connect slots 0 & 1");

        // Upper-bound clamping: motors > 1.0 clamped to 1.0, durationMs > 5000 clamped to 5000.
        PAL_CHECK(s, ctrl.RequestPulse({0u, 1.75f, 99.0f, 12000u, 0u}).IsOk(), "9B oversized pulse clamped and accepted");
        PAL_CHECK(s, ctrl.Metrics().pulsesClamped == 1u, "9B clamped metric incremented");
        PAL_CHECK(s, ctrl.Slot(0u)->activeMotors.lowFreqMotor == 1.0f &&
                         ctrl.Slot(0u)->activeMotors.highFreqMotor == 1.0f &&
                         ctrl.Slot(0u)->activeDurationMs == pal::kMaxHapticsDurationMs &&
                         ctrl.Slot(0u)->remainingMs == 5000.0,
                  "9B active pulse clamped to [1,1] and 5000ms");
        PAL_CHECK(s, sink.Last().motors.lowFreqMotor == 1.0f && sink.Last().motors.highFreqMotor == 1.0f,
                  "9B sink received clamped [1,1]");

        // Fail-closed NaN / Inf / negative motor rejection MUST NOT disturb active slot 0 pulse.
        const float badMotors[] = {kFNaN, kFNegNaN, kFPosInf, kFNegInf, -0.0001f, -1.0f, -1000.0f};
        for (float bad : badMotors) {
            PAL_CHECK(s, ctrl.RequestPulse({0u, bad, 0.5f, 200u, 0u}).Code() == ErrorCode::InvalidArgument,
                      "9B bad lowFreqMotor rejected fail-closed");
            PAL_CHECK(s, ctrl.RequestPulse({0u, 0.5f, bad, 200u, 0u}).Code() == ErrorCode::InvalidArgument,
                      "9B bad highFreqMotor rejected fail-closed");
        }
        PAL_CHECK(s, ctrl.Slot(0u)->IsRumbleActive() && ctrl.Slot(0u)->remainingMs == 5000.0,
                  "9B rejected requests left active pulse untouched");

        // Fail-closed NaN / Inf / negative Tick dt MUST NOT corrupt remainingMs.
        const double badDts[] = {kDNaN, -kDNaN, kDPosInf, kDNegInf, -0.001, -10.0};
        for (double badDt : badDts) {
            PAL_CHECK(s, ctrl.Tick(badDt).Code() == ErrorCode::InvalidArgument, "9B bad Tick dt rejected fail-closed");
        }
        PAL_CHECK(s, ctrl.Slot(0u)->remainingMs == 5000.0 && ctrl.Slot(0u)->IsRumbleActive(),
                  "9B rejected Tick left remainingMs exact");

        // -0.0f normalized to +0.0f, and zero-intensity / zero-duration cancels active rumble cleanly.
        const uint64_t zeroBeforeStop = sink.zeroWrites;
        PAL_CHECK(s, ctrl.RequestPulse({0u, -0.0f, -0.0f, 300u, 0u}).IsOk(), "9B -0.0f accepted as clean stop");
        PAL_CHECK(s, !ctrl.Slot(0u)->IsRumbleActive() && sink.zeroWrites == zeroBeforeStop + 1u,
                  "9B zero motor pulse cancels active slot and emits zero");

        // Deterministic unscaled-dt expiry across two pads with different durations.
        PAL_CHECK(s, ctrl.RequestPulse({0u, 0.5f, 0.25f, 300u, 0u}).IsOk(), "9B slot 0 300ms pulse");
        PAL_CHECK(s, ctrl.RequestPulse({1u, 0.8f, 0.6f, 1000u, 0u}).IsOk(), "9B slot 1 1000ms pulse");
        PAL_CHECK(s, ctrl.Tick(0.0).IsOk() && ctrl.Slot(0u)->remainingMs == 300.0, "9B dt=0 no-op");
        PAL_CHECK(s, ctrl.Tick(0.1).IsOk() && ctrl.Tick(0.1).IsOk(), "9B two 100ms ticks");
        PAL_CHECK(s, ctrl.Slot(0u)->IsRumbleActive() && ctrl.Slot(0u)->remainingMs == 100.0 &&
                         ctrl.Slot(1u)->remainingMs == 800.0,
                  "9B remainingMs exact after 200ms");
        const uint64_t writesBeforeExpiry0 = sink.totalWrites;
        PAL_CHECK(s, ctrl.Tick(0.1).IsOk(), "9B third 100ms tick expires slot 0");
        PAL_CHECK(s, !ctrl.Slot(0u)->IsRumbleActive() && !ctrl.CurrentMotors(0u).IsActive() &&
                         ctrl.Slot(1u)->IsRumbleActive() && ctrl.Slot(1u)->remainingMs == 700.0 &&
                         sink.totalWrites == writesBeforeExpiry0 + 1u && sink.Last().slotIndex == 0u &&
                         !sink.Last().motors.IsActive(),
                  "9B slot 0 expired cleanly and emitted single zero while slot 1 continues");
        PAL_CHECK(s, ctrl.Tick(0.7).IsOk(), "9B 700ms tick expires slot 1");
        PAL_CHECK(s, ctrl.ActiveRumbleCount() == 0u && ctrl.Metrics().pulsesExpired == 2u, "9B both slots expired");

        // Repeated ticks after expiry emit ZERO extra sink writes.
        const uint64_t writesAfterExpiry = sink.totalWrites;
        PAL_CHECK(s, ctrl.Tick(0.5).IsOk() && ctrl.Tick(10.0).IsOk() && sink.totalWrites == writesAfterExpiry,
                  "9B idle ticks emit zero redundant sink writes");

        // Huge finite dt (1e300) expires bounded pulse safely without overflow/NaN.
        PAL_CHECK(s, ctrl.RequestPulse({0u, 0.25f, 0.25f, 5000u, 0u}).IsOk(), "9B 5000ms pulse");
        PAL_CHECK(s, ctrl.Tick(1e300).IsOk() && !ctrl.Slot(0u)->IsRumbleActive() && ctrl.Slot(0u)->remainingMs == 0.0,
                  "9B huge finite dt expires safely");

        out.pulses += ctrl.Metrics().pulsesAccepted;
        s.hash.MixU64(ctrl.Metrics().pulsesRejectedInvalid);
        s.hash.MixU64(ctrl.Metrics().pulsesExpired);
    }

    // 9C. Auto-mute & cancel on FocusLost, Paused, Occluded, Background, Disconnect & LifecycleCoordinator sync.
    {
        SpyHapticsSink sink;
        pal::PalHapticsController ctrl(&sink);
        PAL_CHECK(s, ctrl.ConnectGamepad(0u, 20u, true).IsOk() && ctrl.ConnectGamepad(1u, 21u, true).IsOk(),
                  "9C connect slots 0 & 1");

        // Invalid mute masks fail closed.
        PAL_CHECK(s, ctrl.SetMuteReason(pal::HapticsMuteReason::None, true).Code() == ErrorCode::InvalidArgument,
                  "9C HapticsMuteReason::None rejected");
        PAL_CHECK(s, ctrl.SetMuteReason(static_cast<pal::HapticsMuteReason>(1u << 9u), true).Code() ==
                         ErrorCode::InvalidArgument,
                  "9C unknown mute bit rejected");

        // Verify each of FocusLost, Paused, Occluded, Background independently cancels active rumble and never resumes it.
        const pal::HapticsMuteReason reasons[] = {
            pal::HapticsMuteReason::FocusLost,
            pal::HapticsMuteReason::Paused,
            pal::HapticsMuteReason::Occluded,
            pal::HapticsMuteReason::Background,
        };
        for (pal::HapticsMuteReason reason : reasons) {
            PAL_CHECK(s, ctrl.RequestPulse({0u, 0.9f, 0.7f, 2000u, 0u}).IsOk() &&
                             ctrl.RequestPulse({1u, 0.3f, 0.6f, 2000u, 0u}).IsOk(),
                      "9C start rumble on 2 slots");
            const uint64_t zeroBeforeMute = sink.zeroWrites;
            PAL_CHECK(s, ctrl.SetMuteReason(reason, true).IsOk(), "9C activate mute reason");
            PAL_CHECK(s, ctrl.IsMuted() && ctrl.HasMuteReason(reason) && ctrl.ActiveRumbleCount() == 0u &&
                             !ctrl.CurrentMotors(0u).IsActive() && !ctrl.CurrentMotors(1u).IsActive() &&
                             sink.zeroWrites == zeroBeforeMute + 2u,
                      "9C mute immediately cancels and zeroes all active pads");
            PAL_CHECK(s, ctrl.RequestPulse({0u, 0.5f, 0.5f, 500u, 0u}).Code() == ErrorCode::InvalidState,
                      "9C pulse rejected while muted");
            PAL_CHECK(s, ctrl.Tick(0.25).IsOk() && ctrl.ActiveRumbleCount() == 0u, "9C tick while muted stays silent");
            PAL_CHECK(s, ctrl.SetMuteReason(reason, false).IsOk() && !ctrl.IsMuted(), "9C clear mute reason");
            PAL_CHECK(s, ctrl.ActiveRumbleCount() == 0u && !ctrl.Slot(0u)->IsRumbleActive() &&
                             !ctrl.Slot(1u)->IsRumbleActive(),
                      "9C unmuting must never resurrect cancelled rumble");
            s.hash.MixU32(static_cast<uint32_t>(reason));
        }

        // Overlapping reasons stay muted until the last reason clears.
        ctrl.OnFocusLost(true);
        ctrl.OnPaused(true);
        ctrl.OnOccluded(true);
        ctrl.OnBackground(true);
        ctrl.OnFocusLost(false);
        ctrl.OnPaused(false);
        ctrl.OnOccluded(false);
        PAL_CHECK(s, ctrl.IsMuted() && ctrl.RequestPulse({0u, 0.4f, 0.4f, 200u, 0u}).Code() == ErrorCode::InvalidState,
                  "9C still muted while Background remains active");
        ctrl.OnBackground(false);
        PAL_CHECK(s, !ctrl.IsMuted() && ctrl.RequestPulse({0u, 0.4f, 0.4f, 500u, 0u}).IsOk() &&
                         ctrl.RequestPulse({1u, 0.6f, 0.2f, 500u, 0u}).IsOk(),
                  "9C unmuted after final reason cleared; new pulses accepted");

        // Disconnect slot 0 while both slots rumble: zeroes slot 0 only, leaves slot 1 running.
        const uint64_t zeroBeforeDisc = sink.zeroWrites;
        PAL_CHECK(s, ctrl.DisconnectGamepad(0u).IsOk(), "9C disconnect active slot 0");
        PAL_CHECK(s, sink.zeroWrites == zeroBeforeDisc + 1u && sink.Last().slotIndex == 0u &&
                         !sink.Last().motors.IsActive() && !ctrl.Slot(0u)->IsRumbleActive() &&
                         ctrl.Slot(1u)->IsRumbleActive(),
                  "9C disconnect auto-mutes only disconnected slot while other pad keeps rumbling");

        // SyncHapticsWithLifecycle mirrors LifecycleCoordinator (Blur/Hidden/HostSuspend/ManualPause).
        pal::LifecycleCoordinator lifecycle;
        pal::SyncHapticsWithLifecycle(ctrl, lifecycle);
        PAL_CHECK(s, !ctrl.IsMuted() && ctrl.Slot(1u)->IsRumbleActive(), "9C running lifecycle keeps slot 1 active");
        (void)lifecycle.SetReason(pal::SuspendReason::Blur, true);
        pal::SyncHapticsWithLifecycle(ctrl, lifecycle);
        PAL_CHECK(s, ctrl.IsMuted() && ctrl.HasMuteReason(pal::HapticsMuteReason::FocusLost) &&
                         ctrl.ActiveRumbleCount() == 0u,
                  "9C SyncHapticsWithLifecycle Blur -> FocusLost cancels rumble");
        (void)lifecycle.SetManualPaused(true);
        (void)lifecycle.SetReason(pal::SuspendReason::Blur, false);
        pal::SyncHapticsWithLifecycle(ctrl, lifecycle);
        PAL_CHECK(s, ctrl.IsMuted() && !ctrl.HasMuteReason(pal::HapticsMuteReason::FocusLost) &&
                         ctrl.HasMuteReason(pal::HapticsMuteReason::Paused),
                  "9C SyncHapticsWithLifecycle preserves Paused after Blur clears");
        (void)lifecycle.SetManualPaused(false);
        pal::SyncHapticsWithLifecycle(ctrl, lifecycle);
        PAL_CHECK(s, !ctrl.IsMuted() && ctrl.RequestPulse({1u, 0.2f, 0.2f, 100u, 0u}).IsOk(),
                  "9C SyncHapticsWithLifecycle unmutes once lifecycle fully running");

        out.autoMutes += ctrl.Metrics().pulsesCanceledByMute + ctrl.Metrics().pulsesCanceledByDisconnect;
        out.pulses += ctrl.Metrics().pulsesAccepted;
        s.hash.MixU64(ctrl.Metrics().pulsesCanceledByMute);
        s.hash.MixU64(ctrl.Metrics().pulsesCanceledByDisconnect);
        s.hash.MixU64(sink.zeroWrites);
    }

    PAL_CHECK(s, alloc.TotalAllocs() == totalAllocsBefore && alloc.ActiveCount() == activeBefore,
              "Suite 9 strictly zero heap allocations");
    return out;
}

// ============================================================================
// Suite 10: Safe-Area & DPI Scale Change Transaction Queue
// ============================================================================
struct DisplayMetricsSuiteResult {
    SuiteCounters counters;
    uint64_t commits = 0;
    uint64_t rollbacks = 0;
    uint64_t rejections = 0;
};

PAL_NOINLINE DisplayMetricsSuiteResult RunDisplayMetricsSuite(TrackedAllocator& alloc) {
    DisplayMetricsSuiteResult out;
    SuiteCounters& s = out.counters;
    const uint64_t totalAllocsBefore = alloc.TotalAllocs();
    const uint64_t activeBefore = alloc.ActiveCount();

    const float kFNaN = std::numeric_limits<float>::quiet_NaN();
    const float kFNegNaN = -std::numeric_limits<float>::quiet_NaN();
    const float kFPosInf = std::numeric_limits<float>::infinity();
    const float kFNegInf = -std::numeric_limits<float>::infinity();

    pal::DisplayMetricsTransaction tx;

    // 10A. Initial state & empty commit/rollback semantics.
    PAL_CHECK(s, !tx.HasCommittedDisplayMetrics() && !tx.HasStagedDisplayMetrics() && tx.StagedCount() == 0u &&
                     tx.MetricsGeneration() == 0u && tx.PendingDisplayMetrics() == nullptr &&
                     tx.StagedAt(0u) == nullptr,
              "10A initial transaction state");
    PAL_CHECK(s, tx.CommitDisplayMetrics().Code() == ErrorCode::InvalidState && tx.MetricsGeneration() == 0u,
              "10A empty CommitDisplayMetrics rejected without bumping generation");
    PAL_CHECK(s, tx.CommitNextDisplayMetrics().Code() == ErrorCode::InvalidState && tx.MetricsGeneration() == 0u,
              "10A empty CommitNextDisplayMetrics rejected");
    PAL_CHECK(s, !tx.RollbackDisplayMetrics() && tx.Stats().rollbackCount == 0u,
              "10A empty RollbackDisplayMetrics returns false");

    // 10B. Stage -> Commit atomic publication with physical extent derivation.
    pal::DisplayMetricsSnapshot desktop1080{};
    desktop1080.logicalWidth = 1920u;
    desktop1080.logicalHeight = 1080u;
    desktop1080.dpiScale = 1.0f;
    desktop1080.orientation = pal::DisplayOrientation::LandscapeLeft;
    desktop1080.displayId = 1u;
    desktop1080.metricsGeneration = 777u; // Transaction must ignore caller-provided generation.

    const Result<uint64_t> tok1 = tx.StageDisplayMetrics(desktop1080);
    PAL_CHECK(s, tok1.IsOk() && tok1.Value() == 1u && tx.HasStagedDisplayMetrics() && tx.StagedCount() == 1u &&
                     !tx.HasCommittedDisplayMetrics() && tx.MetricsGeneration() == 0u,
              "10B staged metrics do not mutate committed state before commit");
    PAL_CHECK(s, tx.PendingDisplayMetrics() != nullptr && tx.PendingDisplayMetrics()->physicalWidth == 1920u &&
                     tx.PendingDisplayMetrics()->physicalHeight == 1080u &&
                     tx.PendingDisplayMetrics()->metricsGeneration == 0u,
              "10B staged physical dimensions derived cleanly");

    const Result<pal::DisplayMetricsSnapshot> commit1 = tx.CommitDisplayMetrics();
    PAL_CHECK(s, commit1.IsOk() && commit1.Value().metricsGeneration == 1u && tx.HasCommittedDisplayMetrics() &&
                     tx.MetricsGeneration() == 1u && !tx.HasStagedDisplayMetrics() &&
                     tx.CommittedDisplayMetrics().physicalWidth == 1920u &&
                     tx.CommittedDisplayMetrics().physicalHeight == 1080u &&
                     tx.CommittedDisplayMetrics().dpiScale == 1.0f && tx.CommittedDisplayMetrics().displayId == 1u,
              "10B first commit publishes atomically at generation 1");
    s.hash.MixU64(commit1.Value().metricsGeneration);

    // 10C. Multi-monitor DPI transition coalescing (never publish half-updated intermediate monitor move).
    pal::DisplayMetricsSnapshot intermediateDpi = tx.CommittedDisplayMetrics();
    intermediateDpi.dpiScale = 1.5f;
    intermediateDpi.physicalWidth = 0u;
    intermediateDpi.physicalHeight = 0u;
    intermediateDpi.displayId = 2u;

    pal::DisplayMetricsSnapshot finalMonitor2{};
    finalMonitor2.logicalWidth = 2560u;
    finalMonitor2.logicalHeight = 1440u;
    finalMonitor2.dpiScale = 1.5f;
    finalMonitor2.orientation = pal::DisplayOrientation::LandscapeLeft;
    finalMonitor2.displayId = 2u;

    PAL_CHECK(s, tx.StageDisplayMetrics(intermediateDpi).IsOk() && tx.StageDisplayMetrics(finalMonitor2).IsOk(),
              "10C stage intermediate and final monitor-2 DPI snapshots");
    PAL_CHECK(s, tx.StagedCount() == 2u && tx.CommittedDisplayMetrics().displayId == 1u &&
                     tx.CommittedDisplayMetrics().dpiScale == 1.0f && tx.MetricsGeneration() == 1u,
              "10C committed metrics stay coherent on monitor 1 until commit");

    const Result<pal::DisplayMetricsSnapshot> commit2 = tx.CommitDisplayMetrics();
    PAL_CHECK(s, commit2.IsOk() && commit2.Value().metricsGeneration == 2u && commit2.Value().displayId == 2u &&
                     commit2.Value().dpiScale == 1.5f && commit2.Value().physicalWidth == 3840u &&
                     commit2.Value().physicalHeight == 2160u && tx.Stats().coalescedCount == 1u &&
                     !tx.HasStagedDisplayMetrics(),
              "10C CommitDisplayMetrics coalesces intermediate move and publishes coherent monitor 2 at gen 2");

    // 10D. Mobile notch rotation atomic transition (portrait -> landscape) + rollback test.
    pal::DisplayMetricsSnapshot mobilePortrait{};
    mobilePortrait.logicalWidth = 390u;
    mobilePortrait.logicalHeight = 844u;
    mobilePortrait.dpiScale = 3.0f;
    mobilePortrait.safeArea = {59.0f, 34.0f, 0.0f, 0.0f};
    mobilePortrait.orientation = pal::DisplayOrientation::Portrait;
    mobilePortrait.displayId = 3u;

    PAL_CHECK(s, tx.StageDisplayMetrics(mobilePortrait).IsOk(), "10D stage portrait notch metrics");
    const Result<pal::DisplayMetricsSnapshot> commit3 = tx.CommitDisplayMetrics();
    PAL_CHECK(s, commit3.IsOk() && commit3.Value().metricsGeneration == 3u &&
                     commit3.Value().physicalWidth == 1170u && commit3.Value().physicalHeight == 2532u &&
                     commit3.Value().SafeViewportWidth() == 390.0f && commit3.Value().SafeViewportHeight() == 751.0f,
              "10D portrait commit gen 3 exact");

    pal::DisplayMetricsSnapshot mobileLandscape{};
    mobileLandscape.logicalWidth = 844u;
    mobileLandscape.logicalHeight = 390u;
    mobileLandscape.dpiScale = 3.0f;
    mobileLandscape.safeArea = {-0.0f, 21.0f, 59.0f, 59.0f};
    mobileLandscape.orientation = pal::DisplayOrientation::LandscapeLeft;
    mobileLandscape.displayId = 3u;

    PAL_CHECK(s, tx.StageDisplayMetrics(mobileLandscape).IsOk(), "10D stage rotated landscape notch metrics");
    // Rollback simulates swapchain/surface rebuild failure: must preserve portrait gen 3 untouched!
    PAL_CHECK(s, tx.RollbackDisplayMetrics(), "10D rollback staged rotation");
    PAL_CHECK(s, !tx.HasStagedDisplayMetrics() && tx.MetricsGeneration() == 3u &&
                     tx.CommittedDisplayMetrics().orientation == pal::DisplayOrientation::Portrait &&
                     tx.CommittedDisplayMetrics().safeArea.top == 59.0f &&
                     tx.CommittedDisplayMetrics().safeArea.left == 0.0f && tx.Stats().rollbackCount == 1u,
              "10D rollback preserves previous committed geometry without advancing generation");
    PAL_CHECK(s, !tx.RollbackDisplayMetrics(), "10D second rollback is idempotent false");

    // Re-stage and commit rotation cleanly -> gen 4.
    PAL_CHECK(s, tx.StageDisplayMetrics(mobileLandscape).IsOk(), "10D re-stage landscape notch metrics");
    const Result<pal::DisplayMetricsSnapshot> commit4 = tx.CommitDisplayMetrics();
    PAL_CHECK(s, commit4.IsOk() && commit4.Value().metricsGeneration == 4u &&
                     commit4.Value().orientation == pal::DisplayOrientation::LandscapeLeft &&
                     commit4.Value().safeArea.top == 0.0f && commit4.Value().safeArea.left == 59.0f &&
                     commit4.Value().SafeViewportWidth() == 726.0f && commit4.Value().SafeViewportHeight() == 369.0f,
              "10D landscape rotation published atomically at gen 4");

    // 10E. FIFO CommitNextDisplayMetrics stepping.
    {
        pal::DisplayMetricsSnapshot stepA = mobilePortrait;
        stepA.displayId = 10u;
        pal::DisplayMetricsSnapshot stepB = mobileLandscape;
        stepB.displayId = 11u;
        PAL_CHECK(s, tx.StageDisplayMetrics(stepA).IsOk() && tx.StageDisplayMetrics(stepB).IsOk() &&
                         tx.StagedCount() == 2u,
                  "10E stage 2 FIFO entries");
        const Result<pal::DisplayMetricsSnapshot> next1 = tx.CommitNextDisplayMetrics();
        PAL_CHECK(s, next1.IsOk() && next1.Value().displayId == 10u && next1.Value().metricsGeneration == 5u &&
                         tx.StagedCount() == 1u,
                  "10E CommitNext commits front entry at gen 5");
        const Result<pal::DisplayMetricsSnapshot> next2 = tx.CommitNextDisplayMetrics();
        PAL_CHECK(s, next2.IsOk() && next2.Value().displayId == 11u && next2.Value().metricsGeneration == 6u &&
                         tx.StagedCount() == 0u,
                  "10E CommitNext commits second entry at gen 6");
    }

    // 10F. Exhaustive fail-closed validation (DPI, safe-area bounds, NaN/Inf, dimensions, overflow, queue full).
    {
        const pal::DisplayMetricsSnapshot savedCommitted = tx.CommittedDisplayMetrics();
        const uint64_t savedGen = tx.MetricsGeneration();

        // Stage one valid entry so we prove invalid stages never corrupt existing staged entries either!
        PAL_CHECK(s, tx.StageDisplayMetrics(desktop1080).IsOk() && tx.StagedCount() == 1u,
                  "10F pre-stage valid entry before negative tests");

        // Bad dpiScale values.
        const float badDpis[] = {0.0f, -0.0f, -1.0f, -0.001f, kFNaN, kFNegNaN, kFPosInf, kFNegInf};
        for (float badDpi : badDpis) {
            pal::DisplayMetricsSnapshot bad = desktop1080;
            bad.dpiScale = badDpi;
            PAL_CHECK(s, tx.StageDisplayMetrics(bad).Code() == ErrorCode::InvalidArgument,
                      "10F invalid dpiScale rejected");
        }
        {
            pal::DisplayMetricsSnapshot overflowDpi = desktop1080;
            overflowDpi.dpiScale = 1e20f;
            PAL_CHECK(s, tx.StageDisplayMetrics(overflowDpi).Code() == ErrorCode::Overflow,
                      "10F overflowing dpiScale rejected");
        }

        // Bad viewport logical / partial physical dimensions.
        {
            pal::DisplayMetricsSnapshot badW = desktop1080;
            badW.logicalWidth = 0u;
            PAL_CHECK(s, tx.StageDisplayMetrics(badW).Code() == ErrorCode::InvalidArgument, "10F zero width rejected");

            pal::DisplayMetricsSnapshot badH = desktop1080;
            badH.logicalHeight = 0u;
            PAL_CHECK(s, tx.StageDisplayMetrics(badH).Code() == ErrorCode::InvalidArgument, "10F zero height rejected");

            pal::DisplayMetricsSnapshot partialPhys1 = desktop1080;
            partialPhys1.physicalWidth = 1920u;
            partialPhys1.physicalHeight = 0u;
            PAL_CHECK(s, tx.StageDisplayMetrics(partialPhys1).Code() == ErrorCode::InvalidArgument,
                      "10F partial physicalWidth rejected");

            pal::DisplayMetricsSnapshot partialPhys2 = desktop1080;
            partialPhys2.physicalWidth = 0u;
            partialPhys2.physicalHeight = 1080u;
            PAL_CHECK(s, tx.StageDisplayMetrics(partialPhys2).Code() == ErrorCode::InvalidArgument,
                      "10F partial physicalHeight rejected");
        }

        // Bad safe-area insets: NaN, Inf, negative, or exceeding logical viewport bounds.
        const pal::DisplaySafeAreaInsets badInsets[] = {
            {kFNaN, 0.0f, 0.0f, 0.0f},
            {0.0f, kFNegNaN, 0.0f, 0.0f},
            {0.0f, 0.0f, kFPosInf, 0.0f},
            {0.0f, 0.0f, 0.0f, kFNegInf},
            {-1.0f, 0.0f, 0.0f, 0.0f},
            {0.0f, -0.5f, 0.0f, 0.0f},
            {0.0f, 0.0f, -0.01f, 0.0f},
            {0.0f, 0.0f, 0.0f, -10.0f},
            {540.0f, 540.0f, 0.0f, 0.0f},   // top + bottom == logicalHeight (0 usable height)
            {1081.0f, 0.0f, 0.0f, 0.0f},    // top > logicalHeight
            {0.0f, 0.0f, 960.0f, 960.0f},   // left + right == logicalWidth (0 usable width)
            {0.0f, 0.0f, 1000.0f, 1000.0f}, // left + right > logicalWidth
        };
        for (const pal::DisplaySafeAreaInsets& inset : badInsets) {
            pal::DisplayMetricsSnapshot bad = desktop1080;
            bad.safeArea = inset;
            PAL_CHECK(s, tx.StageDisplayMetrics(bad).Code() == ErrorCode::InvalidArgument,
                      "10F invalid or out-of-bounds safe-area rejected");
        }

        // Verify committed state, generation, and previously staged entry all survived untouched!
        PAL_CHECK(s, tx.StagedCount() == 1u && tx.MetricsGeneration() == savedGen &&
                         tx.CommittedDisplayMetrics() == savedCommitted,
                  "10F failed stages leave committed and existing staged state completely untouched");

        // Fill remaining 7 slots to reach kMaxStagedDisplayMetrics (8), then verify 9th returns OutOfCapacity.
        for (size_t k = 1u; k < pal::kMaxStagedDisplayMetrics; ++k) {
            pal::DisplayMetricsSnapshot sItem = desktop1080;
            sItem.displayId = static_cast<uint32_t>(100u + k);
            PAL_CHECK(s, tx.StageDisplayMetrics(sItem).IsOk(), "10F stage up to capacity 8");
        }
        PAL_CHECK(s, tx.StagedCount() == pal::kMaxStagedDisplayMetrics &&
                         tx.Stats().peakQueueDepth == pal::kMaxStagedDisplayMetrics,
                  "10F queue at full capacity 8");
        PAL_CHECK(s, tx.StageDisplayMetrics(desktop1080).Code() == ErrorCode::OutOfCapacity &&
                         tx.Stats().rejectedCapacityCount == 1u && tx.StagedCount() == pal::kMaxStagedDisplayMetrics,
                  "10F 9th stage fails closed with OutOfCapacity");
        PAL_CHECK(s, tx.RollbackDisplayMetrics() && tx.StagedCount() == 0u && tx.MetricsGeneration() == savedGen,
                  "10F rollback drains full queue without advancing generation");
        PAL_CHECK(s, tx.StageDisplayMetrics(desktop1080).IsOk() && tx.CommitDisplayMetrics().IsOk() &&
                         tx.MetricsGeneration() == savedGen + 1u,
                  "10F queue usable again after rollback");
    }

    out.commits = tx.Stats().committedCount;
    out.rollbacks = tx.Stats().rollbackCount;
    out.rejections = tx.Stats().rejectedInvalidCount + tx.Stats().rejectedCapacityCount;
    s.hash.MixU64(tx.MetricsGeneration());
    s.hash.MixU64(out.commits);
    s.hash.MixU64(out.rollbacks);
    s.hash.MixU64(out.rejections);

    PAL_CHECK(s, alloc.TotalAllocs() == totalAllocsBefore && alloc.ActiveCount() == activeBefore,
              "Suite 10 strictly zero heap allocations");
    return out;
}

bool ParseU64(const char* text, uint64_t& out) noexcept {
    if (!text || text[0] == '\0') {
        return false;
    }
    char* end = nullptr;
    const unsigned long long val = strtoull(text, &end, 0);
    if (!end || *end != '\0') {
        return false;
    }
    out = static_cast<uint64_t>(val);
    return true;
}

} // namespace
} // namespace nova::harden_pal

int main(int argc, char** argv) {
    using namespace nova;
    using namespace nova::harden_pal;

    uint64_t seed = UINT64_C(0x202612159A100006);
    uint64_t iters = 2000;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            if (!ParseU64(argv[++i], seed)) {
                fprintf(stderr, "Invalid --seed argument\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--iters") == 0 && i + 1 < argc) {
            if (!ParseU64(argv[++i], iters) || iters < 500) {
                fprintf(stderr, "Invalid --iters argument (must be >= 500)\n");
                return 2;
            }
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    MemoryAccounting accounting;
    const MemoryDomainId rootDomain = accounting.CreateDomain("PalHardenRoot");
    const MemoryDomainId palDomain = accounting.CreateDomain("PalHardenSuite", rootDomain);
    if (rootDomain == kInvalidMemoryDomain || palDomain == kInvalidMemoryDomain) {
        fprintf(stderr, "FAIL: CreateDomain failed\n");
        return 1;
    }

    TrackedAllocator alloc(accounting, palDomain);

    const ClockSuiteResult sClock = RunClockSuite(alloc);
    const LifecycleSuiteResult sLifecycle = RunLifecycleSuite(alloc);
    const InputSuiteResult sInput = RunInputSuite();
    const VfsSuiteResult sVfs = RunVfsSuite(alloc);
    const TicketSuiteResult sTicket = RunTicketSuite();
    const FuzzSuiteResult sFuzz = RunFuzzSuite(alloc, seed, iters);
    const ReasonMergeSuiteResult sReasonMerge = RunReasonMergeSuite(alloc);
    const AsyncSlotsSuiteResult sAsyncSlots = RunAsyncSlotsSuite(alloc);
    const HapticsSuiteResult sHaptics = RunHapticsSuite(alloc);
    const DisplayMetricsSuiteResult sDisplayMetrics = RunDisplayMetricsSuite(alloc);

    const MemoryGlobalStats globalStats = accounting.Global();
    const MemoryDomainStats domainStats = accounting.Stats(palDomain);

    const bool allocBalanced = (alloc.ActiveCount() == 0) && (alloc.ActiveBytes() == 0) &&
                               (alloc.TotalAllocs() == alloc.TotalFrees()) && (alloc.TotalAllocs() > 0) &&
                               (alloc.InvalidDeallocs() == 0) && (alloc.CrossDeallocs() == 0) &&
                               (globalStats.activeBytes == 0) && (globalStats.reservedBytes == 0) &&
                               (globalStats.pendingFreeBytes == 0) &&
                               (domainStats.allocationCount == domainStats.releaseCount);

    const uint64_t totalChecks = sClock.counters.checks + sLifecycle.counters.checks + sInput.counters.checks +
                                 sVfs.counters.checks + sTicket.counters.checks + sFuzz.counters.checks +
                                 sReasonMerge.counters.checks + sAsyncSlots.counters.checks + sHaptics.counters.checks +
                                 sDisplayMetrics.counters.checks;
    uint64_t totalFailures = sClock.counters.failures + sLifecycle.counters.failures + sInput.counters.failures +
                             sVfs.counters.failures + sTicket.counters.failures + sFuzz.counters.failures +
                             sReasonMerge.counters.failures + sAsyncSlots.counters.failures +
                             sHaptics.counters.failures + sDisplayMetrics.counters.failures;
    if (!allocBalanced) {
        ++totalFailures;
    }

    HashStream overall;
    overall.MixU64(sClock.counters.hash.state);
    overall.MixU64(sLifecycle.counters.hash.state);
    overall.MixU64(sInput.counters.hash.state);
    overall.MixU64(sVfs.counters.hash.state);
    overall.MixU64(sTicket.counters.hash.state);
    overall.MixU64(sFuzz.counters.hash.state);
    overall.MixU64(sReasonMerge.counters.hash.state);
    overall.MixU64(sAsyncSlots.counters.hash.state);
    overall.MixU64(sHaptics.counters.hash.state);
    overall.MixU64(sDisplayMetrics.counters.hash.state);

    printf("SUITE_CLOCK checks=%llu failures=%llu samples=%llu hash=%016llx\n",
           static_cast<unsigned long long>(sClock.counters.checks),
           static_cast<unsigned long long>(sClock.counters.failures), static_cast<unsigned long long>(sClock.samples),
           static_cast<unsigned long long>(sClock.counters.hash.state));
    printf("SUITE_LIFECYCLE checks=%llu failures=%llu transitions=%llu hash=%016llx\n",
           static_cast<unsigned long long>(sLifecycle.counters.checks),
           static_cast<unsigned long long>(sLifecycle.counters.failures),
           static_cast<unsigned long long>(sLifecycle.transitions),
           static_cast<unsigned long long>(sLifecycle.counters.hash.state));
    printf("SUITE_INPUT checks=%llu failures=%llu releases=%llu hash=%016llx\n",
           static_cast<unsigned long long>(sInput.counters.checks),
           static_cast<unsigned long long>(sInput.counters.failures), static_cast<unsigned long long>(sInput.releases),
           static_cast<unsigned long long>(sInput.counters.hash.state));
    printf("SUITE_VFS checks=%llu failures=%llu malformed_rejected=%llu oom_recovered=%llu hash=%016llx\n",
           static_cast<unsigned long long>(sVfs.counters.checks),
           static_cast<unsigned long long>(sVfs.counters.failures),
           static_cast<unsigned long long>(sVfs.malformedRejected),
           static_cast<unsigned long long>(sVfs.oomRecovered),
           static_cast<unsigned long long>(sVfs.counters.hash.state));
    printf("SUITE_TICKET checks=%llu failures=%llu delivered=%llu canceled=%llu discarded=%llu reentrant=%llu "
           "hash=%016llx\n",
           static_cast<unsigned long long>(sTicket.counters.checks),
           static_cast<unsigned long long>(sTicket.counters.failures),
           static_cast<unsigned long long>(sTicket.delivered), static_cast<unsigned long long>(sTicket.canceled),
           static_cast<unsigned long long>(sTicket.discarded), static_cast<unsigned long long>(sTicket.reentrantCases),
           static_cast<unsigned long long>(sTicket.counters.hash.state));
    printf("SUITE_FUZZ checks=%llu failures=%llu iters=%llu pause_toggles=%llu clock_guards=%llu tickets=%llu "
           "hash=%016llx\n",
           static_cast<unsigned long long>(sFuzz.counters.checks),
           static_cast<unsigned long long>(sFuzz.counters.failures), static_cast<unsigned long long>(sFuzz.iters),
           static_cast<unsigned long long>(sFuzz.pauseToggles), static_cast<unsigned long long>(sFuzz.clockGuards),
           static_cast<unsigned long long>(sFuzz.ticketsProcessed),
           static_cast<unsigned long long>(sFuzz.counters.hash.state));
    printf("SUITE_REASON_MERGE checks=%llu failures=%llu reason_events=%llu recovery_cycles=%llu hash=%016llx\n",
           static_cast<unsigned long long>(sReasonMerge.counters.checks),
           static_cast<unsigned long long>(sReasonMerge.counters.failures),
           static_cast<unsigned long long>(sReasonMerge.reasonEvents),
           static_cast<unsigned long long>(sReasonMerge.recoveryCycles),
           static_cast<unsigned long long>(sReasonMerge.counters.hash.state));
    printf("SUITE_ASYNC_SLOTS checks=%llu failures=%llu delivered=%llu retired_drops=%llu duplicate_drops=%llu "
           "restarts=%llu hash=%016llx\n",
           static_cast<unsigned long long>(sAsyncSlots.counters.checks),
           static_cast<unsigned long long>(sAsyncSlots.counters.failures),
           static_cast<unsigned long long>(sAsyncSlots.delivered),
           static_cast<unsigned long long>(sAsyncSlots.retiredDrops),
           static_cast<unsigned long long>(sAsyncSlots.duplicateDrops),
           static_cast<unsigned long long>(sAsyncSlots.restarts),
           static_cast<unsigned long long>(sAsyncSlots.counters.hash.state));
    printf("SUITE_HAPTICS checks=%llu failures=%llu transitions=%llu pulses=%llu auto_mutes=%llu hash=%016llx\n",
           static_cast<unsigned long long>(sHaptics.counters.checks),
           static_cast<unsigned long long>(sHaptics.counters.failures),
           static_cast<unsigned long long>(sHaptics.transitions), static_cast<unsigned long long>(sHaptics.pulses),
           static_cast<unsigned long long>(sHaptics.autoMutes),
           static_cast<unsigned long long>(sHaptics.counters.hash.state));
    printf("SUITE_DISPLAY_METRICS checks=%llu failures=%llu commits=%llu rollbacks=%llu rejections=%llu hash=%016llx\n",
           static_cast<unsigned long long>(sDisplayMetrics.counters.checks),
           static_cast<unsigned long long>(sDisplayMetrics.counters.failures),
           static_cast<unsigned long long>(sDisplayMetrics.commits),
           static_cast<unsigned long long>(sDisplayMetrics.rollbacks),
           static_cast<unsigned long long>(sDisplayMetrics.rejections),
           static_cast<unsigned long long>(sDisplayMetrics.counters.hash.state));
    printf("ALLOC_DETAIL total_allocs=%llu total_frees=%llu active_count=%llu active_bytes=%llu "
           "invalid_deallocs=%llu cross_deallocs=%llu oom_injected=%llu\n",
           static_cast<unsigned long long>(alloc.TotalAllocs()), static_cast<unsigned long long>(alloc.TotalFrees()),
           static_cast<unsigned long long>(alloc.ActiveCount()), static_cast<unsigned long long>(alloc.ActiveBytes()),
           static_cast<unsigned long long>(alloc.InvalidDeallocs()),
           static_cast<unsigned long long>(alloc.CrossDeallocs()), static_cast<unsigned long long>(alloc.OomInjected()));
    printf("NOVA_PAL_HARDEN_PASS seed=0x%016llx iters=%llu checks=%llu failures=%llu alloc_balanced=%d "
           "active_count=%llu active_bytes=%llu invalid_deallocs=%llu cross_deallocs=%llu overall_hash=%016llx\n",
           static_cast<unsigned long long>(seed), static_cast<unsigned long long>(iters),
           static_cast<unsigned long long>(totalChecks), static_cast<unsigned long long>(totalFailures),
           allocBalanced ? 1 : 0, static_cast<unsigned long long>(alloc.ActiveCount()),
           static_cast<unsigned long long>(alloc.ActiveBytes()),
           static_cast<unsigned long long>(alloc.InvalidDeallocs()),
           static_cast<unsigned long long>(alloc.CrossDeallocs()), static_cast<unsigned long long>(overall.state));

    return totalFailures == 0 ? 0 : 1;
}
