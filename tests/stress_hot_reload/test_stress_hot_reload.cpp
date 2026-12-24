#include "dascript_reload.hpp"
#include "../dascript_runtime_lease.hpp"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <time.h>

namespace {

using namespace nova;
using namespace nova::reload;

constexpr uint32_t kTotalCycles = 50u;
constexpr ProgramId kPlayer = 11u;
constexpr ProgramId kPeer = 22u;
constexpr TypeGUID kPlayerGuid = 1011ULL;
constexpr TypeGUID kPeerGuid = 1022ULL;
constexpr EventId kEventPlayer = 101u;
constexpr EventId kEventPeer = 202u;

// Stable 64-bit field IDs with intentional low-32-bit collisions on 7.
constexpr uint64_t kFieldScore = 7ULL;
constexpr uint64_t kFieldShield = 13ULL;
constexpr uint64_t kFieldTurbo = 29ULL;
constexpr uint64_t kFieldBonus = (1ULL << 32) | 7ULL; // 4294967303
constexpr uint64_t kFieldCombo = (2ULL << 32) | 7ULL; // 8589934599

uint64_t g_checks = 0;

#define CHECK(...)                                                                                       \
    do {                                                                                                 \
        ++g_checks;                                                                                      \
        if (!(__VA_ARGS__)) {                                                                            \
            fprintf(stderr, "FAIL line=%d expr=%s phase=%s program=%u field=%llu detail=%s\n", __LINE__, \
                    #__VA_ARGS__, PhaseName(diag.phase), static_cast<unsigned>(diag.program),            \
                    static_cast<unsigned long long>(diag.fieldId), diag.detail);                         \
            return false;                                                                                \
        }                                                                                                \
    } while (false)

uint64_t NowNanoseconds() noexcept {
    struct timespec ts {};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return static_cast<uint64_t>(ts.tv_sec) * UINT64_C(1000000000) + static_cast<uint64_t>(ts.tv_nsec);
}

uint64_t QueryWasmLinearBytes() noexcept {
#if defined(__wasm__)
    return static_cast<uint64_t>(__builtin_wasm_memory_size(0)) * UINT64_C(65536);
#else
    return 0;
#endif
}

// Pure RFC 6234 SHA-256 incremental hasher (zero STL, zero heap allocation).
class Sha256 {
public:
    Sha256() noexcept { Reset(); }

    void Reset() noexcept {
        m_state[0] = 0x6a09e667u;
        m_state[1] = 0xbb67ae85u;
        m_state[2] = 0x3c6ef372u;
        m_state[3] = 0xa54ff53au;
        m_state[4] = 0x510e527fu;
        m_state[5] = 0x9b05688cu;
        m_state[6] = 0x1f83d9abu;
        m_state[7] = 0x5be0cd19u;
        m_totalBytes = 0;
        m_bufferSize = 0;
    }

    void Update(const uint8_t* data, size_t size) noexcept {
        if (data == nullptr || size == 0) {
            return;
        }
        m_totalBytes += static_cast<uint64_t>(size);
        size_t offset = 0;
        if (m_bufferSize > 0) {
            const size_t space = 64 - m_bufferSize;
            const size_t take = size < space ? size : space;
            memcpy(m_buffer + m_bufferSize, data, take);
            m_bufferSize += take;
            offset += take;
            if (m_bufferSize == 64) {
                Compress(m_buffer);
                m_bufferSize = 0;
            }
        }
        while (offset + 64 <= size) {
            Compress(data + offset);
            offset += 64;
        }
        const size_t remain = size - offset;
        if (remain > 0) {
            memcpy(m_buffer, data + offset, remain);
            m_bufferSize = remain;
        }
    }

    void UpdateU64(uint64_t value) noexcept {
        uint8_t le[8]{};
        for (size_t i = 0; i < 8; ++i) {
            le[i] = static_cast<uint8_t>((value >> (i * 8u)) & 0xFFu);
        }
        Update(le, sizeof(le));
    }

    void UpdateI64(int64_t value) noexcept { UpdateU64(static_cast<uint64_t>(value)); }

    void FinalizeHex(char out[65]) noexcept {
        const uint64_t bitLen = m_totalBytes * UINT64_C(8);
        m_buffer[m_bufferSize++] = 0x80u;
        if (m_bufferSize > 56) {
            memset(m_buffer + m_bufferSize, 0, 64 - m_bufferSize);
            Compress(m_buffer);
            m_bufferSize = 0;
        }
        memset(m_buffer + m_bufferSize, 0, 56 - m_bufferSize);
        for (int i = 0; i < 8; ++i) {
            m_buffer[56 + i] = static_cast<uint8_t>((bitLen >> ((7 - i) * 8)) & 0xFFu);
        }
        Compress(m_buffer);
        static constexpr char kHex[] = "0123456789abcdef";
        for (size_t i = 0; i < 8; ++i) {
            const uint8_t b0 = static_cast<uint8_t>((m_state[i] >> 24) & 0xFFu);
            const uint8_t b1 = static_cast<uint8_t>((m_state[i] >> 16) & 0xFFu);
            const uint8_t b2 = static_cast<uint8_t>((m_state[i] >> 8) & 0xFFu);
            const uint8_t b3 = static_cast<uint8_t>(m_state[i] & 0xFFu);
            out[i * 8 + 0] = kHex[(b0 >> 4) & 0x0Fu];
            out[i * 8 + 1] = kHex[b0 & 0x0Fu];
            out[i * 8 + 2] = kHex[(b1 >> 4) & 0x0Fu];
            out[i * 8 + 3] = kHex[b1 & 0x0Fu];
            out[i * 8 + 4] = kHex[(b2 >> 4) & 0x0Fu];
            out[i * 8 + 5] = kHex[b2 & 0x0Fu];
            out[i * 8 + 6] = kHex[(b3 >> 4) & 0x0Fu];
            out[i * 8 + 7] = kHex[b3 & 0x0Fu];
        }
        out[64] = '\0';
    }

private:
    static constexpr uint32_t RotR(uint32_t x, uint32_t n) noexcept { return (x >> n) | (x << (32u - n)); }

    void Compress(const uint8_t block[64]) noexcept {
        static constexpr uint32_t kRound[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
        };
        uint32_t w[64]{};
        for (size_t i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(block[i * 4 + 0]) << 24) |
                   (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(block[i * 4 + 2]) << 8) | static_cast<uint32_t>(block[i * 4 + 3]);
        }
        for (size_t i = 16; i < 64; ++i) {
            const uint32_t s0 = RotR(w[i - 15], 7) ^ RotR(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = RotR(w[i - 2], 17) ^ RotR(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = m_state[0];
        uint32_t b = m_state[1];
        uint32_t c = m_state[2];
        uint32_t d = m_state[3];
        uint32_t e = m_state[4];
        uint32_t f = m_state[5];
        uint32_t g = m_state[6];
        uint32_t h = m_state[7];
        for (size_t i = 0; i < 64; ++i) {
            const uint32_t s1 = RotR(e, 6) ^ RotR(e, 11) ^ RotR(e, 25);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = h + s1 + ch + kRound[i] + w[i];
            const uint32_t s0 = RotR(a, 2) ^ RotR(a, 13) ^ RotR(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t temp2 = s0 + maj;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        m_state[0] += a;
        m_state[1] += b;
        m_state[2] += c;
        m_state[3] += d;
        m_state[4] += e;
        m_state[5] += f;
        m_state[6] += g;
        m_state[7] += h;
    }

    uint32_t m_state[8]{};
    uint64_t m_totalBytes = 0;
    uint8_t m_buffer[64]{};
    size_t m_bufferSize = 0;
};

// Foundation allocator wrapper recording per-cycle watermark W_c and MemoryAccounting parity.
class TrackingAllocator final : public IAllocator {
public:
    TrackingAllocator() noexcept : m_domain(m_accounting.CreateDomain("stress_hot_reload")) {}
    ~TrackingAllocator() override = default;

    TrackingAllocator(const TrackingAllocator&) = delete;
    TrackingAllocator& operator=(const TrackingAllocator&) = delete;

    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }
    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_heap.InstanceId(); }

    void ArmFailAfter(uint32_t successfulAllocsBeforeFail) noexcept {
        m_failArmed = true;
        m_failCountdown = successfulAllocsBeforeFail;
        m_injectedFailures = 0u;
    }

    void Disarm() noexcept { m_failArmed = false; }

    [[nodiscard]] uint32_t InjectedFailures() const noexcept { return m_injectedFailures; }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        if (m_failArmed) {
            if (m_failCountdown == 0u) {
                ++m_injectedFailures;
                (void)m_accounting.OnAllocateFailed(m_domain, static_cast<uint64_t>(sizeBytes), alignment);
                return nullptr;
            }
            --m_failCountdown;
        }
        void* ptr = m_heap.Allocate(sizeBytes, alignment);
        if (ptr == nullptr) {
            (void)m_accounting.OnAllocateFailed(m_domain, static_cast<uint64_t>(sizeBytes), alignment);
            return nullptr;
        }
        (void)m_accounting.OnAllocate(m_domain, static_cast<uint64_t>(sizeBytes), static_cast<uint64_t>(sizeBytes));
        const uint64_t active = m_heap.ActiveBytes();
        if (active > m_globalPeakBytes) {
            m_globalPeakBytes = active;
        }
        if (active > m_cyclePeakBytes) {
            m_cyclePeakBytes = active;
        }
        return ptr;
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        const bool ok = m_heap.Deallocate(ptr, sizeBytes, alignment);
        if (ok) {
            (void)m_accounting.OnFree(m_domain, static_cast<uint64_t>(sizeBytes), static_cast<uint64_t>(sizeBytes));
        }
        return ok;
    }

    void ResetCyclePeak() noexcept { m_cyclePeakBytes = m_heap.ActiveBytes(); }

    [[nodiscard]] uint64_t ActiveCount() const noexcept { return m_heap.ActiveCount(); }
    [[nodiscard]] uint64_t ActiveBytes() const noexcept { return m_heap.ActiveBytes(); }
    [[nodiscard]] uint64_t CyclePeakActiveBytes() const noexcept { return m_cyclePeakBytes; }
    [[nodiscard]] uint64_t GlobalPeakActiveBytes() const noexcept { return m_globalPeakBytes; }
    [[nodiscard]] uint64_t InvalidDeallocationCount() const noexcept { return m_heap.InvalidDeallocationCount(); }
    [[nodiscard]] uint64_t CrossContextDeallocationCount() const noexcept {
        return m_heap.CrossContextDeallocationCount();
    }
    [[nodiscard]] MemoryDomainStats DomainStats() const noexcept { return m_accounting.Stats(m_domain); }
    [[nodiscard]] MemoryGlobalStats GlobalStats() const noexcept { return m_accounting.Global(); }

private:
    HeapAllocator m_heap;
    MemoryAccounting m_accounting;
    MemoryDomainId m_domain = kInvalidMemoryDomain;
    uint64_t m_cyclePeakBytes = 0;
    uint64_t m_globalPeakBytes = 0;
    bool m_failArmed = false;
    uint32_t m_failCountdown = 0u;
    uint32_t m_injectedFailures = 0u;
};

// Exact lifetime ledger for real DaScriptReloadProgram / daScript Context instances.
struct ContextLedger {
    uint64_t created = 0;
    uint64_t destroyed = 0;
    uint64_t live = 0;
    uint64_t peakLive = 0;
    uint64_t cyclePeakLive = 0;
    uint64_t prepareAttempts = 0;
    uint64_t prepareFailures = 0;

    void ResetCyclePeak() noexcept { cyclePeakLive = live; }
};

class TrackedReloadProgram final : public IReloadProgram {
public:
    TrackedReloadProgram(AllocatorContext allocator, Unique<IReloadProgram> inner, ContextLedger* ledger,
                         uint64_t* invokeCounter = nullptr, uint64_t* destroyedCounter = nullptr) noexcept
        : m_allocator(allocator),
          m_inner(static_cast<Unique<IReloadProgram>&&>(inner)),
          m_ledger(ledger),
          m_invokeCounter(invokeCounter),
          m_destroyedCounter(destroyedCounter) {
        if (m_ledger != nullptr) {
            ++m_ledger->created;
            ++m_ledger->live;
            if (m_ledger->live > m_ledger->peakLive) {
                m_ledger->peakLive = m_ledger->live;
            }
            if (m_ledger->live > m_ledger->cyclePeakLive) {
                m_ledger->cyclePeakLive = m_ledger->live;
            }
        }
    }

    ~TrackedReloadProgram() override {
        m_inner.Reset();
        if (m_destroyedCounter != nullptr) {
            ++(*m_destroyedCounter);
        }
        if (m_ledger != nullptr) {
            ++m_ledger->destroyed;
            if (m_ledger->live > 0) {
                --m_ledger->live;
            }
        }
    }

    static void DestroyAndFree(IReloadProgram* ptr, void*) noexcept {
        auto* owned = static_cast<TrackedReloadProgram*>(ptr);
        const AllocatorContext alloc = owned->m_allocator;
        owned->~TrackedReloadProgram();
        alloc.DeallocateRaw(owned, sizeof(TrackedReloadProgram), alignof(TrackedReloadProgram));
    }

    ProgramId Id() const noexcept override { return m_inner->Id(); }
    const StateSchema& Schema() const noexcept override { return m_inner->Schema(); }
    bool SupportsMethod(const MethodSignature& signature) const noexcept override {
        return m_inner->SupportsMethod(signature);
    }
    Result<void> Bind(ReloadDiagnostic& diagnostic) noexcept override { return m_inner->Bind(diagnostic); }
    Result<int32_t> Invoke(StateInstance& state, const MethodSignature& signature, int32_t argument,
                           ReloadDiagnostic& diagnostic) noexcept override {
        if (m_invokeCounter != nullptr) {
            ++(*m_invokeCounter);
        }
        return m_inner->Invoke(state, signature, argument, diagnostic);
    }

private:
    AllocatorContext m_allocator;
    Unique<IReloadProgram> m_inner;
    ContextLedger* m_ledger = nullptr;
    uint64_t* m_invokeCounter = nullptr;
    uint64_t* m_destroyedCounter = nullptr;
};

class TrackedDaScriptFactory final {
public:
    TrackedDaScriptFactory(AllocatorContext allocator, ReloadSession& session, Span<const DaScriptSource> sources,
                           ContextLedger& ledger, uint64_t* invokeCounter = nullptr,
                           uint64_t* destroyedCounter = nullptr, TrackingAllocator* oomTracker = nullptr,
                           ProgramId oomAfterProgram = 0u, uint32_t oomAfterAllocs = 0u,
                           uint64_t maxLiveContexts = 0u, uint64_t* prepareCallCounter = nullptr) noexcept
        : m_allocator(allocator),
          m_session(session),
          m_inner(allocator, session, sources),
          m_ledger(ledger),
          m_invokeCounter(invokeCounter),
          m_destroyedCounter(destroyedCounter),
          m_oomTracker(oomTracker),
          m_oomAfterProgram(oomAfterProgram),
          m_oomAfterAllocs(oomAfterAllocs),
          m_maxLiveContexts(maxLiveContexts),
          m_prepareCallCounter(prepareCallCounter) {}

    [[nodiscard]] Result<void> Register(ProgramId program, ReloadDiagnostic& diagnostic) noexcept {
        auto initial = Prepare(this, program, 1u, diagnostic);
        if (!initial) {
            return initial.GetError();
        }
        return m_session.RegisterProgram(static_cast<Unique<IReloadProgram>&&>(initial.Value()), &diagnostic);
    }

    [[nodiscard]] ProgramFactory Factory() noexcept { return {this, Prepare}; }
    [[nodiscard]] const nova::dascript::StructuredScriptDiagnostic& LastDiagnostic() const noexcept {
        return m_inner.LastDiagnostic();
    }

private:
    static Result<Unique<IReloadProgram>> Prepare(void* context, ProgramId program, uint64_t version,
                                                  ReloadDiagnostic& diagnostic) noexcept {
        auto* self = static_cast<TrackedDaScriptFactory*>(context);
        if (self->m_prepareCallCounter != nullptr) {
            ++(*self->m_prepareCallCounter);
        }
        ++self->m_ledger.prepareAttempts;
        if (self->m_maxLiveContexts != 0u && self->m_ledger.live >= self->m_maxLiveContexts) {
            ++self->m_ledger.prepareFailures;
            SetDiagnostic(diagnostic, ErrorCode::OutOfCapacity, ReloadPhase::Prepare,
                          "bounded active context ceiling reached", program);
            return diagnostic.error;
        }
        ProgramFactory innerFactory = self->m_inner.Factory();
        auto prepared = innerFactory.prepare(innerFactory.context, program, version, diagnostic);
        if (!prepared) {
            ++self->m_ledger.prepareFailures;
            return prepared.GetError();
        }
        auto tracked = MakeUnique<TrackedReloadProgram>(
            self->m_allocator, self->m_allocator, static_cast<Unique<IReloadProgram>&&>(prepared.Value()),
            &self->m_ledger, self->m_invokeCounter, self->m_destroyedCounter);
        if (!tracked) {
            SetDiagnostic(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Prepare, "tracked wrapper allocation",
                          program);
            return diagnostic.error;
        }
        if (self->m_oomTracker != nullptr && self->m_oomAfterProgram == program) {
            self->m_oomTracker->ArmFailAfter(self->m_oomAfterAllocs);
        }
        auto* raw = tracked.Release();
        return Unique<IReloadProgram>(raw, &TrackedReloadProgram::DestroyAndFree, nullptr);
    }

    AllocatorContext m_allocator;
    ReloadSession& m_session;
    DaScriptReloadFactory m_inner;
    ContextLedger& m_ledger;
    uint64_t* m_invokeCounter = nullptr;
    uint64_t* m_destroyedCounter = nullptr;
    TrackingAllocator* m_oomTracker = nullptr;
    ProgramId m_oomAfterProgram = 0u;
    uint32_t m_oomAfterAllocs = 0u;
    uint64_t m_maxLiveContexts = 0u;
    uint64_t* m_prepareCallCounter = nullptr;
};

struct SyntheticLeaseCounters {
    uint32_t initCore = 0u;
    uint32_t regModA = 0u;
    uint32_t regModB = 0u;
    uint32_t finalize = 0u;
    uint32_t shutdown = 0u;
};

SyntheticLeaseCounters g_synLease{};

void SyntheticInitCore() { ++g_synLease.initCore; }
void SyntheticRegModA() { ++g_synLease.regModA; }
void SyntheticRegModB() { ++g_synLease.regModB; }
void SyntheticFinalize() { ++g_synLease.finalize; }
void SyntheticShutdown() { ++g_synLease.shutdown; }

#if NOVA_DASCRIPT_DEV_INSPECT
struct R67DevHarness {
    uint64_t clockNs = 1000u;
    uint32_t eventCount = 0u;
    uint32_t runtimeErrorEvents = 0u;
    uint32_t reloadRejectedEvents = 0u;
    nova::dascript::DevWatchEventKind events[64]{};

    static uint64_t Clock(void* user) noexcept {
        auto* self = static_cast<R67DevHarness*>(user);
        self->clockNs += 125u;
        return self->clockNs;
    }

    static void Watch(void* user, const nova::dascript::DevWatchEvent& ev) noexcept {
        auto* self = static_cast<R67DevHarness*>(user);
        if (self->eventCount < 64u) {
            self->events[self->eventCount] = ev.kind;
        }
        ++self->eventCount;
        if (ev.kind == nova::dascript::DevWatchEventKind::RuntimeError) {
            ++self->runtimeErrorEvents;
        } else if (ev.kind == nova::dascript::DevWatchEventKind::ReloadRejected) {
            ++self->reloadRejectedEvents;
        }
    }
};
#endif

bool ModulesEqual(Span<const ModuleId> actual, const ModuleId* expected, size_t count) noexcept {
    if (actual.Size() != count) {
        return false;
    }
    for (size_t i = 0u; i < count; ++i) {
        if (actual[i] != expected[i]) {
            return false;
        }
    }
    return true;
}

bool ProgramsEqual(Span<const ProgramId> actual, const ProgramId* expected, size_t count) noexcept {
    if (actual.Size() != count) {
        return false;
    }
    for (size_t i = 0u; i < count; ++i) {
        if (actual[i] != expected[i]) {
            return false;
        }
    }
    return true;
}

struct ScriptFixture {
    char templateSource[4096]{};
    size_t length = 0;
    char stampedSource[4096]{};
    char path[128]{};

    bool Load(const char* name) noexcept {
        char relative[128]{};
        snprintf(relative, sizeof(relative), "scripts/%s.das", name);
        snprintf(path, sizeof(path), "res://%s.das", name);
        FILE* file = fopen(relative, "rb");
        if (file == nullptr) {
            return false;
        }
        const size_t bytes = fread(templateSource, 1, sizeof(templateSource) - 1, file);
        const bool ok = bytes > 0 && bytes < sizeof(templateSource) - 1 && feof(file) && !ferror(file) &&
                        memchr(templateSource, 0, bytes) == nullptr;
        fclose(file);
        if (!ok) {
            return false;
        }
        templateSource[bytes] = '\0';
        length = bytes;
        if (strncmp(templateSource, "// cycle=000", 12) != 0) {
            return false;
        }
        StampCycle(0);
        return true;
    }

    // Replaces fixed-width cycle stamp in-place so every cycle compiles unique
    // daScript text with identical byte length across all 50 cycles.
    void StampCycle(uint32_t cycle) noexcept {
        memcpy(stampedSource, templateSource, length + 1);
        char stamp[16]{};
        snprintf(stamp, sizeof(stamp), "// cycle=%03u", static_cast<unsigned>(cycle));
        memcpy(stampedSource, stamp, 12);
    }

    [[nodiscard]] DaScriptSource For(ProgramId program, TypeGUID typeGuid) const noexcept {
        return {program, typeGuid, StringView(path), StringView(stampedSource, length)};
    }
};

bool HasInt(const ReloadSession& session, InstanceHandle handle, uint64_t fieldId, int64_t expected) noexcept {
    const StateInstance* state = session.InstanceState(handle);
    const Variant* field = state != nullptr ? state->Find(fieldId) : nullptr;
    int64_t value = 0;
    return field != nullptr && field->TryGetInt64(value) && value == expected;
}

bool HasBool(const ReloadSession& session, InstanceHandle handle, uint64_t fieldId, bool expected) noexcept {
    const StateInstance* state = session.InstanceState(handle);
    const Variant* field = state != nullptr ? state->Find(fieldId) : nullptr;
    bool value = false;
    return field != nullptr && field->TryGetBool(value) && value == expected;
}

bool HasField(const ReloadSession& session, InstanceHandle handle, uint64_t fieldId) noexcept {
    const StateInstance* state = session.InstanceState(handle);
    return state != nullptr && state->Find(fieldId) != nullptr;
}

bool RunRound67Hardening(TrackingAllocator& tracker, const ScriptFixture& fV1, const ScriptFixture& fV2,
                         uint64_t& outLastRealEpoch) noexcept {
    using nova::dascript::DasRuntimeLease;
    using nova::dascript::DasRuntimeLifecycle;
    using nova::dascript::DiagnosticCategory;
    using nova::dascript::FormatStructuredDiagnostic;
    using nova::dascript::StructuredScriptDiagnostic;

    ReloadDiagnostic diag{};
    AllocatorContext allocator = tracker.Context();
    outLastRealEpoch = 0u;

    // 1. Round 7 runtime-lease lifecycle, epoch monotonicity, move ownership, module deduplication,
    //    and stale-epoch release rejection while runtime is idle (ActiveLeaseCount == 0).
    CHECK(!DasRuntimeLifecycle::IsInitialized() && DasRuntimeLifecycle::ActiveLeaseCount() == 0u &&
          DasRuntimeLifecycle::CurrentEpoch() == 0u);
    uint32_t epochChecks = 0u;
    {
        g_synLease = SyntheticLeaseCounters{};
        DasRuntimeLease leaseA(&SyntheticInitCore, &SyntheticRegModA, &SyntheticFinalize, &SyntheticShutdown);
        const uint64_t epoch1 = leaseA.Epoch();
        CHECK(leaseA.IsActive() && epoch1 > 0u && DasRuntimeLifecycle::IsInitialized() &&
              DasRuntimeLifecycle::ActiveLeaseCount() == 1u && DasRuntimeLifecycle::CurrentEpoch() == epoch1 &&
              DasRuntimeLifecycle::IsEpochActive(epoch1) && !DasRuntimeLifecycle::IsEpochActive(0u) &&
              !DasRuntimeLifecycle::IsEpochActive(epoch1 + 1u));
        CHECK(g_synLease.initCore == 1u && g_synLease.regModA == 1u && g_synLease.finalize == 1u &&
              g_synLease.shutdown == 0u);

        // Re-acquiring on an already active lease is idempotent (no refcount bump or duplicate init).
        leaseA.Acquire(&SyntheticInitCore, &SyntheticRegModA, &SyntheticFinalize, &SyntheticShutdown);
        CHECK(DasRuntimeLifecycle::ActiveLeaseCount() == 1u && g_synLease.initCore == 1u &&
              g_synLease.regModA == 1u && leaseA.Epoch() == epoch1);

        // Second lease with same module callback deduplicates module registration within the epoch.
        DasRuntimeLease leaseB(&SyntheticInitCore, &SyntheticRegModA, &SyntheticFinalize, &SyntheticShutdown);
        CHECK(leaseB.IsActive() && leaseB.Epoch() == epoch1 && DasRuntimeLifecycle::ActiveLeaseCount() == 2u &&
              g_synLease.initCore == 1u && g_synLease.regModA == 1u);

        // Third lease with distinct module callback registers that module once on the same epoch.
        DasRuntimeLease leaseC(&SyntheticInitCore, &SyntheticRegModB, &SyntheticFinalize, &SyntheticShutdown);
        CHECK(leaseC.IsActive() && leaseC.Epoch() == epoch1 && DasRuntimeLifecycle::ActiveLeaseCount() == 3u &&
              g_synLease.regModB == 1u);

        // Move construction & move assignment transfer ownership cleanly without double-release.
        DasRuntimeLease leaseD(static_cast<DasRuntimeLease&&>(leaseC));
        CHECK(!leaseC.IsActive() && leaseC.Epoch() == 0u && leaseD.IsActive() && leaseD.Epoch() == epoch1 &&
              DasRuntimeLifecycle::ActiveLeaseCount() == 3u);
        DasRuntimeLease leaseE;
        leaseE = static_cast<DasRuntimeLease&&>(leaseD);
        CHECK(!leaseD.IsActive() && leaseD.Epoch() == 0u && leaseE.IsActive() && leaseE.Epoch() == epoch1 &&
              DasRuntimeLifecycle::ActiveLeaseCount() == 3u);

        // Stale/wrong-epoch releases are rejected without touching active refcount or triggering shutdown.
        CHECK(!DasRuntimeLifecycle::ReleaseEpoch(epoch1 + 1u));
        if (epoch1 > 1u) {
            CHECK(!DasRuntimeLifecycle::ReleaseEpoch(epoch1 - 1u));
        }
        CHECK(DasRuntimeLifecycle::ActiveLeaseCount() == 3u && g_synLease.shutdown == 0u);

        leaseE.Release();
        CHECK(DasRuntimeLifecycle::ActiveLeaseCount() == 2u && g_synLease.shutdown == 0u);
        leaseB.Release();
        CHECK(DasRuntimeLifecycle::ActiveLeaseCount() == 1u && g_synLease.shutdown == 0u);
        leaseA.Release();
        CHECK(DasRuntimeLifecycle::ActiveLeaseCount() == 0u && !DasRuntimeLifecycle::IsInitialized() &&
              DasRuntimeLifecycle::CurrentEpoch() == 0u && !DasRuntimeLifecycle::IsEpochActive(epoch1) &&
              g_synLease.shutdown == 1u);

        // Stale release after shutdown is rejected cleanly.
        CHECK(!DasRuntimeLifecycle::ReleaseEpoch(epoch1) && !DasRuntimeLifecycle::ReleaseEpoch(0u) &&
              g_synLease.shutdown == 1u);

        // Re-acquiring after clean shutdown opens a strictly newer epoch and re-registers modules.
        DasRuntimeLease leaseF(&SyntheticInitCore, &SyntheticRegModA, &SyntheticFinalize, &SyntheticShutdown);
        const uint64_t epoch2 = leaseF.Epoch();
        CHECK(leaseF.IsActive() && epoch2 > epoch1 && DasRuntimeLifecycle::ActiveLeaseCount() == 1u &&
              g_synLease.initCore == 2u && g_synLease.regModA == 2u && g_synLease.finalize == 2u);
        leaseF.Release();
        CHECK(DasRuntimeLifecycle::ActiveLeaseCount() == 0u && !DasRuntimeLifecycle::IsInitialized() &&
              g_synLease.shutdown == 2u);
        epochChecks = 2u;
    }

    // 2. Round 6 corrupt dependency graph validation, diamond DAG topological determinism,
    //    and zero-leak OOM sweeps on DependencyGraph.
    uint32_t corruptGraphChecks = 0u;
    {
        // Self-cycle, 3-node cycle, unresolved imported symbol, and malformed AddModule inputs.
        DependencyGraph gSelf(allocator);
        const ModuleId selfImp[] = {10u};
        CHECK(gSelf.AddModule(10u, kPlayer, "res://self.das", {selfImp, 1}, {}, {}, &diag));
        CHECK(gSelf.Validate(&diag).Code() == ErrorCode::CyclicDependency && diag.phase == ReloadPhase::Graph &&
              diag.module == 10u);
        ++corruptGraphChecks;

        DependencyGraph gTri(allocator);
        const ModuleId i20[] = {20u};
        const ModuleId i30[] = {30u};
        const ModuleId i10[] = {10u};
        CHECK(gTri.AddModule(10u, kPlayer, "res://m10.das", {i20, 1}, {}, {}, &diag));
        CHECK(gTri.AddModule(20u, kPeer, "res://m20.das", {i30, 1}, {}, {}, &diag));
        CHECK(gTri.AddModule(30u, 33u, "res://m30.das", {i10, 1}, {}, {}, &diag));
        CHECK(gTri.Validate(&diag).Code() == ErrorCode::CyclicDependency && diag.phase == ReloadPhase::Graph);
        ++corruptGraphChecks;

        DependencyGraph gUnres(allocator);
        const StringView provBase[] = {StringView("base_sym")};
        const StringView reqMissing[] = {StringView("missing_sym")};
        CHECK(gUnres.AddModule(10u, kPlayer, "res://base.das", {}, {provBase, 1}, {}, &diag));
        CHECK(gUnres.AddModule(20u, kPeer, "res://dep.das", {i10, 1}, {}, {reqMissing, 1}, &diag));
        CHECK(gUnres.Validate(&diag).Code() == ErrorCode::MissingDependency && diag.phase == ReloadPhase::Graph &&
              diag.module == 20u);
        ++corruptGraphChecks;

        DependencyGraph gBadInput(allocator);
        const ModuleId zeroImp[] = {0u};
        const ModuleId dupImp[] = {10u, 10u};
        const StringView dupSym[] = {StringView("dup_sym"), StringView("dup_sym")};
        char overlongSym[70]{};
        memset(overlongSym, 'x', 65u);
        const StringView longSym[] = {StringView(overlongSym, 65u)};
        CHECK(gBadInput.AddModule(0u, kPlayer, "res://z.das", {}, {}, {}, &diag).Code() == ErrorCode::InvalidArgument);
        CHECK(gBadInput.AddModule(1u, 0u, "res://z.das", {}, {}, {}, &diag).Code() == ErrorCode::InvalidArgument);
        CHECK(gBadInput.AddModule(1u, kPlayer, "", {}, {}, {}, &diag).Code() == ErrorCode::InvalidArgument);
        CHECK(gBadInput.AddModule(1u, kPlayer, "res://z.das", {zeroImp, 1}, {}, {}, &diag).Code() ==
              ErrorCode::InvalidArgument);
        CHECK(gBadInput.AddModule(1u, kPlayer, "res://z.das", {dupImp, 2}, {}, {}, &diag).Code() ==
              ErrorCode::DuplicateKey);
        CHECK(gBadInput.AddModule(1u, kPlayer, "res://z.das", {}, {dupSym, 2}, {}, &diag).Code() ==
              ErrorCode::DuplicateKey);
        CHECK(gBadInput.AddModule(1u, kPlayer, "res://z.das", {}, {}, {longSym, 1}, &diag).Code() ==
              ErrorCode::InvalidArgument);
        CHECK(gBadInput.ModuleCount() == 0u);
        CHECK(gBadInput.AddModule(1u, kPlayer, "res://ok.das", {}, {}, {}, &diag));
        CHECK(gBadInput.AddModule(1u, kPeer, "res://dup.das", {}, {}, {}, &diag).Code() == ErrorCode::AlreadyExists);
        CHECK(gBadInput.ModuleCount() == 1u);
        ++corruptGraphChecks;

        // Diamond DAG topological ordering invariant across 3 distinct insertion permutations.
        const ModuleId impD[] = {100u};
        const ModuleId impBC[] = {20u, 30u};
        const ModuleId impCB[] = {30u, 20u};
        const StringView symD[] = {StringView("base_sym")};
        const StringView symB[] = {StringView("left_sym")};
        const StringView symC[] = {StringView("right_sym")};
        const StringView reqBC[] = {StringView("left_sym"), StringView("right_sym")};
        const ModuleId expectedMods[] = {100u, 20u, 30u, 10u};
        const ProgramId expectedProgs[] = {400u, 200u, 300u, 100u};
        const ModuleId expectedTopo[] = {50u, 100u, 20u, 30u, 10u};
        for (uint32_t perm = 0u; perm < 3u; ++perm) {
            DependencyGraph gDia(allocator);
            if (perm == 0u) {
                CHECK(gDia.AddModule(10u, 100u, "res://top.das", {impBC, 2}, {}, {reqBC, 2}, &diag));
                CHECK(gDia.AddModule(20u, 200u, "res://left.das", {impD, 1}, {symB, 1}, {symD, 1}, &diag));
                CHECK(gDia.AddModule(30u, 300u, "res://right.das", {impD, 1}, {symC, 1}, {symD, 1}, &diag));
                CHECK(gDia.AddModule(100u, 400u, "res://base.das", {}, {symD, 1}, {}, &diag));
                CHECK(gDia.AddModule(50u, 500u, "res://other.das", {}, {}, {}, &diag));
            } else if (perm == 1u) {
                CHECK(gDia.AddModule(100u, 400u, "res://base.das", {}, {symD, 1}, {}, &diag));
                CHECK(gDia.AddModule(30u, 300u, "res://right.das", {impD, 1}, {symC, 1}, {symD, 1}, &diag));
                CHECK(gDia.AddModule(20u, 200u, "res://left.das", {impD, 1}, {symB, 1}, {symD, 1}, &diag));
                CHECK(gDia.AddModule(10u, 100u, "res://top.das", {impCB, 2}, {}, {reqBC, 2}, &diag));
                CHECK(gDia.AddModule(50u, 500u, "res://other.das", {}, {}, {}, &diag));
            } else {
                CHECK(gDia.AddModule(50u, 500u, "res://other.das", {}, {}, {}, &diag));
                CHECK(gDia.AddModule(30u, 300u, "res://right.das", {impD, 1}, {symC, 1}, {symD, 1}, &diag));
                CHECK(gDia.AddModule(10u, 100u, "res://top.das", {impCB, 2}, {}, {reqBC, 2}, &diag));
                CHECK(gDia.AddModule(100u, 400u, "res://base.das", {}, {symD, 1}, {}, &diag));
                CHECK(gDia.AddModule(20u, 200u, "res://left.das", {impD, 1}, {symB, 1}, {symD, 1}, &diag));
            }
            const ModuleId changedBase[] = {100u};
            auto cl = gDia.ComputeChangeClosure({changedBase, 1}, &diag);
            CHECK(cl && ModulesEqual(cl.Value().modules.AsSpan(), expectedMods, 4u) &&
                  ProgramsEqual(cl.Value().programs.AsSpan(), expectedProgs, 4u));
            const ModuleId dupSeed[] = {20u, 20u};
            auto clDup = gDia.ComputeChangeClosure({dupSeed, 2}, &diag);
            const ModuleId expDupMods[] = {20u, 10u};
            const ProgramId expDupProgs[] = {200u, 100u};
            CHECK(clDup && ModulesEqual(clDup.Value().modules.AsSpan(), expDupMods, 2u) &&
                  ProgramsEqual(clDup.Value().programs.AsSpan(), expDupProgs, 2u));
            auto topo = gDia.ComputeTopologicalOrder(&diag);
            CHECK(topo && ModulesEqual(topo.Value().AsSpan(), expectedTopo, 5u));
        }

        // OOM sweep over DependencyGraph::AddModule / ComputeTopologicalOrder / ComputeChangeClosure.
        DependencyGraph gOom(allocator);
        uint32_t addOomHits = 0u;
        for (uint32_t k = 0u; k < 16u; ++k) {
            tracker.ArmFailAfter(k);
            auto res = gOom.AddModule(100u, 400u, "res://oom_base.das", {}, {symD, 1}, {}, &diag);
            tracker.Disarm();
            if (res) {
                break;
            }
            CHECK(res.Code() == ErrorCode::OutOfMemory && diag.phase == ReloadPhase::Graph && gOom.ModuleCount() == 0u);
            ++addOomHits;
        }
        CHECK(addOomHits >= 2u && gOom.ModuleCount() == 1u);
        CHECK(gOom.AddModule(20u, 200u, "res://oom_dep.das", {impD, 1}, {symB, 1}, {symD, 1}, &diag));
        uint32_t closureOomHits = 0u;
        const ModuleId chg[] = {100u};
        for (uint32_t k = 0u; k < 8u; ++k) {
            tracker.ArmFailAfter(k);
            auto res = gOom.ComputeChangeClosure({chg, 1}, &diag);
            tracker.Disarm();
            if (res) {
                break;
            }
            CHECK(res.Code() == ErrorCode::OutOfMemory && diag.phase == ReloadPhase::Graph);
            ++closureOomHits;
        }
        CHECK(closureOomHits >= 2u);
    }
    CHECK(tracker.ActiveCount() == 0u && tracker.ActiveBytes() == 0u);

    // 3. Real daScript 0.6.6 ReloadSession hardening:
    //    - Real runtime-lease epoch tracking + stale-epoch protection while programs are live
    //    - Input/path-127-vs-128/oversize/policy boundary rejections
    //    - Bounded active context cap (OutOfCapacity) + atomic rollback
    //    - Corrupt dependency graph rejection on live ReloadSession (0 factory calls, live intact)
    //    - Full OOM allocation-point sweep across PrepareFromClosure + PreparedBatchGuard rollback/commit
    //    - Dev-inspect ring-buffer wraparound (> 16 errors) + deterministic clock/watch
    ContextLedger r67Ledger{};
    uint32_t boundaryChecks = 0u;
    uint32_t sessionOomHits = 0u;
    {
        ReloadSession session(allocator);
#if NOVA_DASCRIPT_DEV_INSPECT
        R67DevHarness devHarness{};
        CHECK(nova::dascript::SetReloadDevClock(session, &R67DevHarness::Clock, &devHarness));
        CHECK(nova::dascript::RegisterReloadDevWatch(session, &R67DevHarness::Watch, &devHarness));
#endif
        DependencyGraph graph(allocator);
        const ModuleId rootMod = 1u;
        CHECK(graph.AddModule(rootMod, kPlayer, "res://r67_player.das", {}, {}, {}, &diag));
        CHECK(graph.AddModule(2u, kPeer, "res://r67_peer.das", {&rootMod, 1}, {}, {}, &diag));
        CHECK(graph.Validate(&diag));

        const DaScriptSource initSources[] = {fV1.For(kPlayer, kPlayerGuid), fV1.For(kPeer, kPeerGuid)};
        TrackedDaScriptFactory initFactory(allocator, session, {initSources, 2}, r67Ledger);
        CHECK(initFactory.Register(kPlayer, diag));
        CHECK(initFactory.Register(kPeer, diag));
        CHECK(r67Ledger.live == 2u && DasRuntimeLifecycle::IsInitialized() &&
              DasRuntimeLifecycle::ActiveLeaseCount() == 2u);
        const uint64_t realEpoch = DasRuntimeLifecycle::CurrentEpoch();
        CHECK(realEpoch > 0u && DasRuntimeLifecycle::IsEpochActive(realEpoch));
        // Stale-epoch release against live daScript runtime must fail closed and leave leases intact.
        CHECK(!DasRuntimeLifecycle::ReleaseEpoch(realEpoch + 99u));
        CHECK(DasRuntimeLifecycle::ActiveLeaseCount() == 2u && DasRuntimeLifecycle::CurrentEpoch() == realEpoch);
        outLastRealEpoch = realEpoch;

        auto hPRes = session.CreateInstance(kPlayer, &diag);
        auto hQRes = session.CreateInstance(kPeer, &diag);
        CHECK(hPRes && hQRes);
        const InstanceHandle hP = hPRes.Value();
        const InstanceHandle hQ = hQRes.Value();
        auto subPRes = session.ConnectCallback(kEventPlayer, hP, kDaScriptClick, &diag);
        auto subQRes = session.ConnectCallback(kEventPeer, hQ, kDaScriptClick, &diag);
        CHECK(subPRes && subQRes);
        const uint64_t subP = subPRes.Value();
        const uint64_t subQ = subQRes.Value();

        auto seedP = session.Call(hP, kDaScriptClick, 3, &diag);
        auto seedQ = session.Call(hQ, kDaScriptClick, 2, &diag);
        CHECK(seedP && seedP.Value() == 30 && seedQ && seedQ.Value() == 20);

        // 3a. Corrupt dependency graphs & bad changedModules rejected in Graph phase with 0 factory calls.
        {
            uint64_t facCalls = 0u;
            const DaScriptSource validBatch[] = {fV2.For(kPlayer, kPlayerGuid), fV2.For(kPeer, kPeerGuid)};
            TrackedDaScriptFactory spyFac(allocator, session, {validBatch, 2}, r67Ledger, nullptr, nullptr, nullptr,
                                          0u, 0u, 0u, &facCalls);

            DependencyGraph badCycle(allocator);
            const ModuleId m1 = 1u;
            const ModuleId m2 = 2u;
            CHECK(badCycle.AddModule(m1, kPlayer, "res://c1.das", {&m2, 1}, {}, {}, &diag));
            CHECK(badCycle.AddModule(m2, kPeer, "res://c2.das", {&m1, 1}, {}, {}, &diag));
            CHECK(session.PrepareFromClosure(badCycle, {&m1, 1}, spyFac.Factory(), &diag).Code() ==
                  ErrorCode::CyclicDependency);
            CHECK(diag.phase == ReloadPhase::Graph);

            DependencyGraph badMissing(allocator);
            const ModuleId ghost = 777u;
            CHECK(badMissing.AddModule(m1, kPlayer, "res://miss.das", {&ghost, 1}, {}, {}, &diag));
            CHECK(session.PrepareFromClosure(badMissing, {&m1, 1}, spyFac.Factory(), &diag).Code() ==
                  ErrorCode::MissingDependency);
            CHECK(diag.phase == ReloadPhase::Graph);

            // Empty / zero / unknown changedModules on valid graph also fail in Graph phase with 0 factory calls.
            const ModuleId zeroMod = 0u;
            const ModuleId unknownMod = 404u;
            CHECK(session.PrepareFromClosure(graph, {}, spyFac.Factory(), &diag).Code() == ErrorCode::InvalidArgument &&
                  diag.phase == ReloadPhase::Graph);
            CHECK(session.PrepareFromClosure(graph, {&zeroMod, 1}, spyFac.Factory(), &diag).Code() ==
                      ErrorCode::InvalidArgument &&
                  diag.phase == ReloadPhase::Graph);
            CHECK(session.PrepareFromClosure(graph, {&unknownMod, 1}, spyFac.Factory(), &diag).Code() ==
                      ErrorCode::MissingDependency &&
                  diag.phase == ReloadPhase::Graph);

            CHECK(facCalls == 0u && !session.HasPrepared() && r67Ledger.live == 2u &&
                  DasRuntimeLifecycle::ActiveLeaseCount() == 2u && session.ProgramVersion(kPlayer) == 1u &&
                  session.ProgramVersion(kPeer) == 1u && HasInt(session, hP, kFieldScore, 30) &&
                  session.IsCallbackActive(subP) && session.IsCallbackActive(subQ));
            ++corruptGraphChecks;
        }

        // 3b. Input validation boundaries: bad paths, exact 127 vs 128 path length, embedded NUL,
        //     oversize source (> 1 MiB), zero typeGuid, missing/duplicate candidate, unapproved options.
        {
            auto checkBadPeer = [&](DaScriptSource badPeer, ErrorCode expectedCode,
                                    DiagnosticCategory expectedCat) noexcept -> bool {
                const DaScriptSource batch[] = {fV2.For(kPlayer, kPlayerGuid), badPeer};
                TrackedDaScriptFactory fac(allocator, session, {batch, 2}, r67Ledger);
                auto res = session.PrepareFromClosure(graph, {&rootMod, 1}, fac.Factory(), &diag);
                CHECK(res.Code() == expectedCode && diag.phase == ReloadPhase::Prepare);
                CHECK(fac.LastDiagnostic().category == expectedCat);
                CHECK(!session.HasPrepared() && r67Ledger.live == 2u &&
                      DasRuntimeLifecycle::ActiveLeaseCount() == 2u);
                ++boundaryChecks;
                return true;
            };

            const StringView v2Text(fV2.stampedSource, fV2.length);
            CHECK(checkBadPeer({kPeer, kPeerGuid, StringView("peer.das"), v2Text},
                               ErrorCode::InvalidArgument, DiagnosticCategory::InputValidation));
            CHECK(checkBadPeer({kPeer, kPeerGuid, StringView("res://peer.txt"), v2Text},
                               ErrorCode::InvalidArgument, DiagnosticCategory::InputValidation));
            CHECK(checkBadPeer({kPeer, kPeerGuid, StringView("res://a\0b.das", 13u), v2Text},
                               ErrorCode::InvalidArgument, DiagnosticCategory::InputValidation));
            CHECK(checkBadPeer({kPeer, kPeerGuid, StringView("res://empty.das"), StringView("")},
                               ErrorCode::InvalidArgument, DiagnosticCategory::InputValidation));
            CHECK(checkBadPeer({kPeer, kPeerGuid, StringView("res://nul.das"), StringView("options gen2\0\n", 14u)},
                               ErrorCode::InvalidArgument, DiagnosticCategory::InputValidation));
            CHECK(checkBadPeer({kPeer, kInvalidTypeGuid, StringView("res://guid0.das"), v2Text},
                               ErrorCode::InvalidArgument, DiagnosticCategory::InputValidation));

            // Exact 127-byte path succeeds (then canceled); exact 128-byte path fails closed.
            char path127[128]{};
            memcpy(path127, "res://", 6u);
            memset(path127 + 6u, 'p', 117u);
            memcpy(path127 + 123u, ".das", 4u);
            path127[127] = '\0';
            {
                const DaScriptSource ok127[] = {
                    fV2.For(kPlayer, kPlayerGuid),
                    {kPeer, kPeerGuid, StringView(path127, 127u), v2Text},
                };
                TrackedDaScriptFactory fac127(allocator, session, {ok127, 2}, r67Ledger);
                CHECK(session.PrepareFromClosure(graph, {&rootMod, 1}, fac127.Factory(), &diag));
                CHECK(session.PreparedProgramCount() == 2u && r67Ledger.live == 4u &&
                      DasRuntimeLifecycle::ActiveLeaseCount() == 4u &&
                      DasRuntimeLifecycle::CurrentEpoch() == realEpoch);
                session.CancelPrepared();
                CHECK(!session.HasPrepared() && r67Ledger.live == 2u &&
                      DasRuntimeLifecycle::ActiveLeaseCount() == 2u);
                ++boundaryChecks;
            }
            char path128[129]{};
            memcpy(path128, "res://", 6u);
            memset(path128 + 6u, 'p', 118u);
            memcpy(path128 + 124u, ".das", 4u);
            path128[128] = '\0';
            CHECK(checkBadPeer({kPeer, kPeerGuid, StringView(path128, 128u), v2Text},
                               ErrorCode::InvalidArgument, DiagnosticCategory::InputValidation));

            // Oversize source (> 1 MiB) rejected before compiler invocation with zero leaks.
            {
                constexpr size_t kOversize = 1024u * 1024u + 1u;
                Array<char> huge(allocator);
                CHECK(huge.Reserve(kOversize));
                bool filled = true;
                for (size_t i = 0u; i < kOversize; ++i) {
                    if (!huge.TryPushBack(' ')) {
                        filled = false;
                        break;
                    }
                }
                CHECK(filled && huge.Size() == kOversize);
                CHECK(checkBadPeer({kPeer, kPeerGuid, StringView("res://huge.das"),
                                    StringView(huge.Data(), huge.Size())},
                                   ErrorCode::InvalidArgument, DiagnosticCategory::InputValidation));
            }

            // Missing candidate and duplicate candidate in DaScriptSource span.
            {
                const DaScriptSource missingBatch[] = {fV2.For(kPlayer, kPlayerGuid)};
                TrackedDaScriptFactory facMiss(allocator, session, {missingBatch, 1}, r67Ledger);
                CHECK(session.PrepareFromClosure(graph, {&rootMod, 1}, facMiss.Factory(), &diag).Code() ==
                          ErrorCode::MissingDependency &&
                      diag.phase == ReloadPhase::Prepare &&
                      facMiss.LastDiagnostic().category == DiagnosticCategory::InputValidation);
                CHECK(!session.HasPrepared() && r67Ledger.live == 2u);
                ++boundaryChecks;

                const DaScriptSource dupBatch[] = {
                    fV2.For(kPlayer, kPlayerGuid),
                    fV2.For(kPeer, kPeerGuid),
                    fV2.For(kPeer, kPeerGuid),
                };
                TrackedDaScriptFactory facDup(allocator, session, {dupBatch, 3}, r67Ledger);
                CHECK(session.PrepareFromClosure(graph, {&rootMod, 1}, facDup.Factory(), &diag).Code() ==
                          ErrorCode::AlreadyExists &&
                      diag.phase == ReloadPhase::Prepare &&
                      facDup.LastDiagnostic().category == DiagnosticCategory::InputValidation);
                CHECK(!session.HasPrepared() && r67Ledger.live == 2u);
                ++boundaryChecks;
            }

            // Unapproved compiler options rejected under Policy category.
            static constexpr const char kOptPersistentHeap[] =
                "options gen2\noptions persistent_heap = true\nrequire nova_reload\n"
                "[export]\ndef describe(var layout : ReloadLayout) { define_int(layout, 7ul, 0l) }\n"
                "[export]\ndef click(var draft : ReloadState; delta : int) : int { return delta }\n";
            static constexpr const char kOptStack[] =
                "options gen2\noptions stack = 1048576\nrequire nova_reload\n"
                "[export]\ndef describe(var layout : ReloadLayout) { define_int(layout, 7ul, 0l) }\n"
                "[export]\ndef click(var draft : ReloadState; delta : int) : int { return delta }\n";
            CHECK(checkBadPeer({kPeer, kPeerGuid, StringView("res://opt_heap.das"), StringView(kOptPersistentHeap)},
                               ErrorCode::CompileFailed, DiagnosticCategory::Policy));
            CHECK(checkBadPeer({kPeer, kPeerGuid, StringView("res://opt_stack.das"), StringView(kOptStack)},
                               ErrorCode::CompileFailed, DiagnosticCategory::Policy));
        }

        // 3c. Bounded active context cap (maxLiveContexts=3 with 2 live -> 2nd staged candidate hits cap,
        //     1st staged candidate rolls back cleanly, live programs & leases stay at 2).
        {
            const DaScriptSource batch[] = {fV2.For(kPlayer, kPlayerGuid), fV2.For(kPeer, kPeerGuid)};
            TrackedDaScriptFactory cappedFac(allocator, session, {batch, 2}, r67Ledger, nullptr, nullptr, nullptr,
                                             0u, 0u, 3u);
            CHECK(session.PrepareFromClosure(graph, {&rootMod, 1}, cappedFac.Factory(), &diag).Code() ==
                      ErrorCode::OutOfCapacity &&
                  diag.phase == ReloadPhase::Prepare && diag.program == kPeer);
            CHECK(!session.HasPrepared() && r67Ledger.live == 2u && r67Ledger.peakLive <= 4u &&
                  DasRuntimeLifecycle::ActiveLeaseCount() == 2u && DasRuntimeLifecycle::CurrentEpoch() == realEpoch);
            CHECK(session.ProgramVersion(kPlayer) == 1u && session.ProgramVersion(kPeer) == 1u &&
                  HasInt(session, hP, kFieldScore, 30) && HasInt(session, hQ, kFieldScore, 20));
            ++boundaryChecks;
        }

        // 3d. Full OOM allocation-point sweep across real daScript PrepareFromClosure staging +
        //     PreparedBatchGuard scope-exit rollback, concurrent-prepare rejection, and clean commit retry.
        {
            const DaScriptSource v2Batch[] = {fV2.For(kPlayer, kPlayerGuid), fV2.For(kPeer, kPeerGuid)};
            bool sweepSucceeded = false;
            uint32_t oomGraph = 0u;
            uint32_t oomPrepare = 0u;
            uint32_t oomMigOrCb = 0u;
            for (uint32_t k = 0u; k < 160u; ++k) {
                TrackedDaScriptFactory oomFac(allocator, session, {v2Batch, 2}, r67Ledger);
                tracker.ArmFailAfter(k);
                auto prep = session.PrepareFromClosure(graph, {&rootMod, 1}, oomFac.Factory(), &diag);
                tracker.Disarm();
                if (prep) {
                    sweepSucceeded = true;
                    // Verify PreparedBatchGuard rejects concurrent prepare, stays armed on failed
                    // in-flight commit, and rolls back automatically on scope exit.
                    PreparedBatchGuard guard(session);
                    CHECK(guard.Active() && session.PreparedProgramCount() == 2u && r67Ledger.live == 4u &&
                          DasRuntimeLifecycle::ActiveLeaseCount() == 4u);
                    CHECK(session.PrepareFromClosure(graph, {&rootMod, 1}, oomFac.Factory(), &diag).Code() ==
                          ErrorCode::InvalidState);
                    CallLease lease;
                    CHECK(session.BeginCall(hP, lease, &diag));
                    CHECK(guard.Commit(1u, &diag).Code() == ErrorCode::InvalidState &&
                          diag.phase == ReloadPhase::Drain && guard.Active());
                    lease.End();
                    break;
                }
                CHECK(prep.Code() == ErrorCode::OutOfMemory);
                if (diag.phase == ReloadPhase::Graph) {
                    ++oomGraph;
                } else if (diag.phase == ReloadPhase::Prepare) {
                    ++oomPrepare;
                } else if (diag.phase == ReloadPhase::Migration || diag.phase == ReloadPhase::Callback) {
                    ++oomMigOrCb;
                }
                CHECK(!session.HasPrepared() && session.PreparedProgramCount() == 0u && r67Ledger.live == 2u &&
                      DasRuntimeLifecycle::ActiveLeaseCount() == 2u &&
                      DasRuntimeLifecycle::CurrentEpoch() == realEpoch);
                CHECK(session.ProgramVersion(kPlayer) == 1u && session.ProgramVersion(kPeer) == 1u &&
                      HasInt(session, hP, kFieldScore, 30) && HasInt(session, hQ, kFieldScore, 20) &&
                      session.IsCallbackActive(subP) && session.IsCallbackActive(subQ));
                ++sessionOomHits;
            }
            CHECK(sweepSucceeded && sessionOomHits >= 8u && oomGraph >= 1u && oomPrepare >= 1u && oomMigOrCb >= 1u);
            // PreparedBatchGuard left scope without Commit -> automatic cancellation.
            CHECK(!session.HasPrepared() && r67Ledger.live == 2u && DasRuntimeLifecycle::ActiveLeaseCount() == 2u &&
                  session.ProgramVersion(kPlayer) == 1u);

            // Clean commit via PreparedBatchGuard::Commit disarms guard and activates V2 on same epoch.
            const uint64_t cancelsBefore = session.CanceledBatchCount();
            {
                TrackedDaScriptFactory okFac(allocator, session, {v2Batch, 2}, r67Ledger);
                CHECK(session.PrepareFromClosure(graph, {&rootMod, 1}, okFac.Factory(), &diag));
                PreparedBatchGuard guard(session);
                CHECK(guard.Active());
                CHECK(guard.Commit(1u, &diag));
                CHECK(!guard.Active() && !session.HasPrepared());
            }
            CHECK(session.CanceledBatchCount() == cancelsBefore && session.ProgramVersion(kPlayer) == 2u &&
                  session.ProgramVersion(kPeer) == 2u && r67Ledger.live == 2u &&
                  DasRuntimeLifecycle::ActiveLeaseCount() == 2u && DasRuntimeLifecycle::CurrentEpoch() == realEpoch);
            auto afterCommit = session.Call(hP, kDaScriptClick, 1, &diag);
            CHECK(afterCommit && afterCommit.Value() == 55 && HasInt(session, hP, kFieldScore, 55) &&
                  HasInt(session, hP, kFieldBonus, 6));
        }

        // 3e. Dev-inspect error-history ring wraparound (> 16 panics), snapshot parity, and diagnostic formatting.
        {
            for (uint32_t i = 0u; i < 18u; ++i) {
                CHECK(session.Call(hP, kDaScriptClick, -1, &diag).Code() == ErrorCode::InvalidState);
                CHECK(HasInt(session, hP, kFieldScore, 55) && HasInt(session, hP, kFieldBonus, 6));
            }
            StructuredScriptDiagnostic lastDiag{};
            CHECK(nova::dascript::QueryReloadSessionDiagnostic(session, lastDiag));
            CHECK(lastDiag.category == DiagnosticCategory::RuntimeException && lastDiag.line > 0u &&
                  lastDiag.lastKnownGoodGeneration == 2u);
#if NOVA_DASCRIPT_DEV_INSPECT
            nova::dascript::DevScriptInspectSnapshot snap{};
            CHECK(InspectReloadInstanceDevSnapshot(session, hP, kPlayer, snap));
            CHECK(snap.activeGeneration == 2u && snap.errorHistoryCount == nova::dascript::kMaxDevErrorHistory &&
                  snap.totalErrorCount >= 18u && snap.boundFieldCount == 3u);
            StructuredScriptDiagnostic smallHist[4]{};
            uint32_t histCount = 99u;
            CHECK(!nova::dascript::QueryReloadDevErrorHistory(session, {smallHist, 4u}, histCount) &&
                  histCount == 0u);
            StructuredScriptDiagnostic fullHist[nova::dascript::kMaxDevErrorHistory]{};
            CHECK(nova::dascript::QueryReloadDevErrorHistory(
                session, {fullHist, nova::dascript::kMaxDevErrorHistory}, histCount));
            CHECK(histCount == nova::dascript::kMaxDevErrorHistory &&
                  fullHist[histCount - 1u].category == DiagnosticCategory::RuntimeException);
            nova::dascript::ResetReloadDevErrorHistory(session);
            CHECK(nova::dascript::QueryReloadDevErrorHistory(
                      session, {fullHist, nova::dascript::kMaxDevErrorHistory}, histCount) &&
                  histCount == 0u);
            CHECK(devHarness.runtimeErrorEvents == 18u && devHarness.reloadRejectedEvents >= 10u);
            nova::dascript::UnregisterReloadDevWatch(session);
#endif
        }
    }
    CHECK(r67Ledger.live == 0u && r67Ledger.created == r67Ledger.destroyed && r67Ledger.created > 0u);
    CHECK(!DasRuntimeLifecycle::IsInitialized() && DasRuntimeLifecycle::ActiveLeaseCount() == 0u &&
          DasRuntimeLifecycle::CurrentEpoch() == 0u && !DasRuntimeLifecycle::IsEpochActive(outLastRealEpoch));

    // 4. Round 6/7 diagnostic invariants: ReloadDiagnostic copy/move pointer rebind & FormatStructuredDiagnostic.
    {
        ReloadDiagnostic copied{};
        ReloadDiagnostic moved{};
        {
            ReloadDiagnostic src{};
            SetDiagnostic(src, ErrorCode::VersionMismatch, ReloadPhase::Migration,
                          StringView("schema version regression"), kPlayer, 1u, kFieldScore,
                          StringView("res://r67.das"), 23u);
            CHECK(!src.IsOk() && src.error.message.Data() == src.detail);
            ReloadDiagnostic tmp(src);
            copied = tmp;
            moved = static_cast<ReloadDiagnostic&&>(tmp);
            memset(src.detail, 'Z', sizeof(src.detail) - 1u);
            src.detail[sizeof(src.detail) - 1u] = '\0';
        }
        CHECK(copied.error.message.Data() == copied.detail &&
              copied.error.message == StringView("schema version regression"));
        CHECK(moved.error.message.Data() == moved.detail &&
              moved.error.message == StringView("schema version regression"));

        // Self-aliasing SetDiagnostic preserves detail and file cleanly.
        SetDiagnostic(copied, ErrorCode::CompileFailed, ReloadPhase::Prepare, StringView(copied.detail), kPlayer, 1u,
                      kFieldScore, StringView(copied.file), 24u);
        CHECK(copied.error.message.Data() == copied.detail &&
              copied.error.message == StringView("schema version regression") &&
              strcmp(copied.file, "res://r67.das") == 0);

        // StructuredScriptDiagnostic sanitization (overflow line, embedded newline, null/zero/tiny buffers).
        StructuredScriptDiagnostic raw{};
        raw.code = ErrorCode::CompileFailed;
        raw.category = DiagnosticCategory::Syntax;
        raw.line = UINT32_MAX;
        raw.column = 77u;
        raw.fieldId = kFieldScore;
        raw.lastKnownGoodGeneration = 4u;
        nova::dascript::detail::CopyUtf8Bounded(raw.sourceFile, sizeof(raw.sourceFile), "res://san.das");
        nova::dascript::detail::CopyUtf8Bounded(raw.message, sizeof(raw.message), "first\nsecond");
        char fmt[256]{};
        const size_t n = FormatStructuredDiagnostic(raw, fmt, sizeof(fmt));
        CHECK(n > 0u && strstr(fmt, "4294967295") == nullptr && strchr(fmt, '\n') == nullptr &&
              strstr(fmt, "field=7") != nullptr && strstr(fmt, "lkg_gen=4") != nullptr);
        CHECK(FormatStructuredDiagnostic(raw, nullptr, 16u) == 0u &&
              FormatStructuredDiagnostic(raw, fmt, 0u) == 0u);
        char tiny[8]{};
        const size_t tinyN = FormatStructuredDiagnostic(raw, tiny, sizeof(tiny));
        CHECK(tinyN < sizeof(tiny) && tiny[tinyN] == '\0');
    }

    CHECK(tracker.ActiveCount() == 0u && tracker.ActiveBytes() == 0u &&
          tracker.InvalidDeallocationCount() == 0u && tracker.CrossContextDeallocationCount() == 0u);
    printf("PASS R67_HARDENING epochs=%u corrupt_graphs=%u boundaries=%u oom_sweep=%u dev_ring=16 diag_rebind=1 "
           "leaks=0\n",
           static_cast<unsigned>(epochChecks), static_cast<unsigned>(corruptGraphChecks),
           static_cast<unsigned>(boundaryChecks), static_cast<unsigned>(sessionOomHits));
    return true;
}

bool DroppedIdsContain(const MigrationStats& stats, uint64_t id) noexcept {
    for (uint32_t i = 0; i < stats.droppedIdCount; ++i) {
        if (stats.droppedIds[i] == id) {
            return true;
        }
    }
    return false;
}

bool SchemasMatch(const StateSchema& a, const StateSchema& b) noexcept {
    if (a.typeGuid != b.typeGuid || a.FieldCount() != b.FieldCount()) {
        return false;
    }
    for (size_t i = 0; i < a.FieldCount(); ++i) {
        const StateField& fa = a.fields.Data()[i];
        const StateField* fb = b.Find(fa.stableFieldId);
        if (fb == nullptr || fa.variantType != fb->variantType) {
            return false;
        }
        if (fa.variantType == VariantType::Int64) {
            int64_t va = 0;
            int64_t vb = 0;
            if (!fa.defaultValue.TryGetInt64(va) || !fb->defaultValue.TryGetInt64(vb) || va != vb) {
                return false;
            }
        } else if (fa.variantType == VariantType::Bool) {
            bool va = false;
            bool vb = false;
            if (!fa.defaultValue.TryGetBool(va) || !fb->defaultValue.TryGetBool(vb) || va != vb) {
                return false;
            }
        } else {
            return false;
        }
    }
    return true;
}

bool RegisterReflectionSchema(ClassDB& db, TypeGUID guid, const char* typeName, uint32_t version,
                              AllocatorContext allocator) noexcept {
    auto nameRes = db.InternName(StringView(typeName));
    if (!nameRes) {
        return false;
    }
    TypeInfo info;
    info.typeGuid = guid;
    info.schemaVersion = version;
    info.name = nameRes.Value();
    info.properties = Array<PropertyInfo>(allocator);
    info.methods = Array<MethodInfo>(allocator);
    info.signals = Array<SignalInfo>(allocator);

    auto addProp = [&](uint64_t id, const char* propName, Variant def) noexcept -> bool {
        auto pname = db.InternName(StringView(propName));
        if (!pname) {
            return false;
        }
        PropertyInfo prop;
        prop.stableFieldId = id;
        prop.name = pname.Value();
        prop.variantType = def.Type();
        prop.flags = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save;
        prop.defaultValue = def;
        return info.properties.Reserve(info.properties.Size() + 1) && info.properties.TryPushBack(prop);
    };

    if (version == 1u) {
        if (!addProp(kFieldScore, "score", Variant::FromInt64(0)) ||
            !addProp(kFieldShield, "shield", Variant::FromBool(true))) {
            return false;
        }
    } else if (version == 2u) {
        if (!addProp(kFieldBonus, "bonus", Variant::FromInt64(5)) ||
            !addProp(kFieldScore, "score", Variant::FromInt64(0)) ||
            !addProp(kFieldShield, "shield", Variant::FromBool(true))) {
            return false;
        }
    } else if (version == 3u) {
        if (!addProp(kFieldCombo, "combo", Variant::FromInt64(3)) ||
            !addProp(kFieldTurbo, "turbo", Variant::FromBool(false)) ||
            !addProp(kFieldScore, "score", Variant::FromInt64(0))) {
            return false;
        }
    } else {
        return false;
    }
    return db.RegisterType(info).IsOk();
}

void HashInstanceState(Sha256& hasher, const ReloadSession& session, InstanceHandle handle) noexcept {
    const StateInstance* state = session.InstanceState(handle);
    if (state == nullptr) {
        hasher.UpdateU64(0);
        return;
    }
    hasher.UpdateU64(state->TypeGuid());
    hasher.UpdateU64(static_cast<uint64_t>(state->FieldCount()));
    const Span<const StateEntry> entries = state->Entries();
    for (size_t i = 0; i < entries.Size(); ++i) {
        hasher.UpdateU64(entries[i].stableFieldId);
        hasher.UpdateU64(static_cast<uint64_t>(entries[i].value.Type()));
        int64_t iv = 0;
        bool bv = false;
        if (entries[i].value.TryGetInt64(iv)) {
            hasher.UpdateI64(iv);
        } else if (entries[i].value.TryGetBool(bv)) {
            hasher.UpdateU64(bv ? 1u : 0u);
        }
    }
}

struct TortureReport {
    uint64_t w1Bytes = 0;
    uint64_t w50Bytes = 0;
    uint64_t wMaxBytes = 0;
    uint64_t steadyBytes = 0;
    uint64_t globalPeakBytes = 0;
    uint64_t wasmLinearW1 = 0;
    uint64_t wasmLinearW50 = 0;
    uint64_t wasmLinearMax = 0;
    uint64_t contextsCreated = 0;
    uint64_t contextsDestroyed = 0;
    uint64_t contextsLeaked = 0;
    uint64_t elapsedNs = 0;
};

bool RunTorture(TrackingAllocator& tracker, ContextLedger& ledger, TortureReport& report) noexcept {
    ReloadDiagnostic diag;
    AllocatorContext allocator = tracker.Context();

    // Load all 7 real daScript .das fixtures from disk (embedded FS in wasm).
    ScriptFixture fV1, fV2, fV3, fSyntax, fType, fSig, fPolicy;
    CHECK(fV1.Load("v1") && fV2.Load("v2") && fV3.Load("v3") && fSyntax.Load("syntax_err") &&
          fType.Load("type_err") && fSig.Load("wrong_sig") && fPolicy.Load("policy_err"));

    // Phase 0: Verify reflection ClassDB schema generation & DependencyGraph negative pre-checks.
    {
        ClassDB db(allocator);
        CHECK(RegisterReflectionSchema(db, kPlayerGuid, "PlayerV1", 1u, allocator));
        CHECK(RegisterReflectionSchema(db, kPlayerGuid + 100u, "PlayerV2", 2u, allocator));
        CHECK(RegisterReflectionSchema(db, kPlayerGuid + 200u, "PlayerV3", 3u, allocator));
        auto s1 = BuildStateSchemaFromType(allocator, db, kPlayerGuid, &diag);
        auto s2 = BuildStateSchemaFromType(allocator, db, kPlayerGuid + 100u, &diag);
        auto s3 = BuildStateSchemaFromType(allocator, db, kPlayerGuid + 200u, &diag);
        CHECK(s1 && s2 && s3);
        CHECK(s1.Value().FieldCount() == 2 && s2.Value().FieldCount() == 3 && s3.Value().FieldCount() == 3);

        // Compile each version once in an isolated check session to assert ClassDB <-> daScript schema parity.
        ReloadSession checkSession(allocator);
        const DaScriptSource probeSources[] = {
            fV1.For(kPlayer, kPlayerGuid),
            fV2.For(kPlayer + 100u, kPlayerGuid + 100u),
            fV3.For(kPlayer + 200u, kPlayerGuid + 200u),
        };
        TrackedDaScriptFactory probeFactory(allocator, checkSession, {probeSources, 3}, ledger);
        CHECK(probeFactory.Register(kPlayer, diag));
        CHECK(probeFactory.Register(kPlayer + 100u, diag));
        CHECK(probeFactory.Register(kPlayer + 200u, diag));
        CHECK(SchemasMatch(*checkSession.ActiveSchema(kPlayer), s1.Value()));
        CHECK(SchemasMatch(*checkSession.ActiveSchema(kPlayer + 100u), s2.Value()));
        CHECK(SchemasMatch(*checkSession.ActiveSchema(kPlayer + 200u), s3.Value()));
        CHECK(ledger.live == 3u);

        // Negative DependencyGraph pre-check 1: missing dependency.
        DependencyGraph badMissing(allocator);
        const ModuleId missingDep = 999u;
        CHECK(badMissing.AddModule(1u, kPlayer, "res://root.das", {&missingDep, 1}, {}, {}, &diag));
        CHECK(badMissing.Validate(&diag).Code() == ErrorCode::MissingDependency && diag.phase == ReloadPhase::Graph);

        // Negative DependencyGraph pre-check 2: cyclic dependency.
        DependencyGraph badCycle(allocator);
        const ModuleId m1 = 1u;
        const ModuleId m2 = 2u;
        CHECK(badCycle.AddModule(m1, kPlayer, "res://a.das", {&m2, 1}, {}, {}, &diag));
        CHECK(badCycle.AddModule(m2, kPeer, "res://b.das", {&m1, 1}, {}, {}, &diag));
        CHECK(badCycle.Validate(&diag).Code() == ErrorCode::CyclicDependency && diag.phase == ReloadPhase::Graph);
    }
    CHECK(ledger.live == 0u && ledger.created == 3u && ledger.destroyed == 3u);
    CHECK(tracker.ActiveCount() == 0u && tracker.ActiveBytes() == 0u);
    printf("PASS PRECHECK classdb_parity=3 graph_negatives=2\n");

    // Phase 0b (CORE-26): Explicit same-generation migration, bad field table,
    // schema version mismatch, interrupted reload (OOM + cancel + drain/tick),
    // original-script continuation, publish-once retry, only-new-instance active,
    // and zero duplicate subscriptions / zero leaked resources.
    ContextLedger c26Ledger{};
    {
        constexpr TypeGUID kContractGuid = 7001ULL;
        constexpr TypeGUID kI32Guid = 257ULL;
        constexpr TypeGUID kU32Guid = 258ULL;
        constexpr TypeGUID kBoolGuid = 259ULL;
        constexpr uint64_t kTombstoneId = 99ULL;

        auto buildContractDb = [&](ClassDB& db, TypeGUID guid, uint32_t schemaVer, SchemaSemVer semVer,
                                   TypeGUID scoreExact, bool includeBonus, bool includeTombstone) noexcept -> bool {
            auto tname = db.InternName(StringView("ContractActor"));
            if (!tname) {
                return false;
            }
            TypeInfo info;
            info.typeGuid = guid;
            info.schemaVersion = schemaVer;
            info.semanticVersion = semVer;
            info.name = tname.Value();
            info.size = 32u;
            info.alignment = 8u;
            info.properties = Array<PropertyInfo>(allocator);
            info.methods = Array<MethodInfo>(allocator);
            info.signals = Array<SignalInfo>(allocator);
            info.tombstoneFieldIds = Array<uint64_t>(allocator);

            auto addProp = [&](uint64_t id, const char* propName, TypeGUID exactGuid, Variant def) noexcept -> bool {
                auto pname = db.InternName(StringView(propName));
                if (!pname) {
                    return false;
                }
                PropertyInfo prop;
                prop.stableFieldId = id;
                prop.name = pname.Value();
                prop.variantType = def.Type();
                prop.exactTypeGuid = exactGuid;
                prop.flags = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save |
                             PropertyFlags::Observe;
                prop.defaultValue = def;
                return info.properties.Reserve(info.properties.Size() + 1u) && info.properties.TryPushBack(prop);
            };

            if (includeBonus) {
                if (!addProp(kFieldBonus, "bonus", kI32Guid, Variant::FromInt64(5))) {
                    return false;
                }
            }
            if (!addProp(kFieldScore, "score", scoreExact, Variant::FromInt64(0)) ||
                !addProp(kFieldShield, "shield", kBoolGuid, Variant::FromBool(true))) {
                return false;
            }
            if (includeTombstone) {
                if (!info.tombstoneFieldIds.Reserve(1u) || !info.tombstoneFieldIds.TryPushBack(kTombstoneId)) {
                    return false;
                }
            }
            return db.RegisterType(info).IsOk() && db.Freeze().IsOk();
        };

        ClassDB dbV1(allocator);
        ClassDB dbBadExact(allocator);
        ClassDB dbDowngradeSchema(allocator);
        ClassDB dbDowngradeSemVer(allocator);
        ClassDB dbWrongGuid(allocator);
        ClassDB dbV2(allocator);
        CHECK(buildContractDb(dbV1, kContractGuid, 2u, SchemaSemVer{1u, 2u, 0u}, kI32Guid, false, true));
        CHECK(buildContractDb(dbBadExact, kContractGuid, 2u, SchemaSemVer{1u, 2u, 0u}, kU32Guid, false, true));
        CHECK(buildContractDb(dbDowngradeSchema, kContractGuid, 1u, SchemaSemVer{1u, 2u, 0u}, kI32Guid, false, true));
        CHECK(buildContractDb(dbDowngradeSemVer, kContractGuid, 2u, SchemaSemVer{1u, 1u, 0u}, kI32Guid, false, true));
        CHECK(buildContractDb(dbWrongGuid, kContractGuid + 1u, 2u, SchemaSemVer{1u, 2u, 0u}, kI32Guid, false, true));
        CHECK(buildContractDb(dbV2, kContractGuid, 3u, SchemaSemVer{1u, 3u, 0u}, kI32Guid, true, true));

        static constexpr const char kSrcV1[] =
            "options gen2\nrequire nova_reload\n"
            "[export]\ndef describe(var layout : ReloadLayout) {\n"
            "  define_int_typed(layout, 7ul, 257ul, 0l)\n"
            "  define_bool_typed(layout, 13ul, 259ul, true)\n"
            "  define_tombstone(layout, 99ul)\n"
            "}\n"
            "[export]\ndef click(var draft : ReloadState; delta : int) : int {\n"
            "  let nextScore = read_int(draft, 7ul) + int64(delta) * 10l\n"
            "  write_int(draft, 7ul, nextScore)\n"
            "  return int(nextScore)\n"
            "}\n";
        static constexpr const char kSrcBadZeroId[] =
            "options gen2\nrequire nova_reload\n"
            "[export]\ndef describe(var layout : ReloadLayout) {\n"
            "  define_int_typed(layout, 0ul, 257ul, 0l)\n"
            "  define_bool_typed(layout, 13ul, 259ul, true)\n"
            "  define_tombstone(layout, 99ul)\n"
            "}\n"
            "[export]\ndef click(var draft : ReloadState; delta : int) : int { return delta }\n";
        static constexpr const char kSrcBadDupId[] =
            "options gen2\nrequire nova_reload\n"
            "[export]\ndef describe(var layout : ReloadLayout) {\n"
            "  define_int_typed(layout, 7ul, 257ul, 0l)\n"
            "  define_int_typed(layout, 7ul, 257ul, 1l)\n"
            "  define_bool_typed(layout, 13ul, 259ul, true)\n"
            "  define_tombstone(layout, 99ul)\n"
            "}\n"
            "[export]\ndef click(var draft : ReloadState; delta : int) : int { return delta }\n";
        static constexpr const char kSrcBadTombReuse[] =
            "options gen2\nrequire nova_reload\n"
            "[export]\ndef describe(var layout : ReloadLayout) {\n"
            "  define_int_typed(layout, 7ul, 257ul, 0l)\n"
            "  define_bool_typed(layout, 13ul, 259ul, true)\n"
            "  define_int_typed(layout, 99ul, 257ul, 1l)\n"
            "  define_tombstone(layout, 99ul)\n"
            "}\n"
            "[export]\ndef click(var draft : ReloadState; delta : int) : int { return delta }\n";
        static constexpr const char kSrcBadMissingField[] =
            "options gen2\nrequire nova_reload\n"
            "[export]\ndef describe(var layout : ReloadLayout) {\n"
            "  define_int_typed(layout, 7ul, 257ul, 0l)\n"
            "  define_tombstone(layout, 99ul)\n"
            "}\n"
            "[export]\ndef click(var draft : ReloadState; delta : int) : int { return delta }\n";
        static constexpr const char kSrcBadExact[] =
            "options gen2\nrequire nova_reload\n"
            "[export]\ndef describe(var layout : ReloadLayout) {\n"
            "  define_int_typed(layout, 7ul, 258ul, 0l)\n"
            "  define_bool_typed(layout, 13ul, 259ul, true)\n"
            "  define_tombstone(layout, 99ul)\n"
            "}\n"
            "[export]\ndef click(var draft : ReloadState; delta : int) : int { return delta }\n";
        static constexpr const char kSrcBadOverflow[] =
            "options gen2\nrequire nova_reload\n"
            "[export]\ndef describe(var layout : ReloadLayout) {\n"
            "  for (i in range(1, 66)) {\n"
            "    define_int(layout, uint64(i), 0l)\n"
            "  }\n"
            "}\n"
            "[export]\ndef click(var draft : ReloadState; delta : int) : int { return delta }\n";
        static constexpr const char kSrcV2[] =
            "options gen2\nrequire nova_reload\n"
            "[export]\ndef describe(var layout : ReloadLayout) {\n"
            "  define_int_typed(layout, 4294967303ul, 257ul, 5l)\n"
            "  define_int_typed(layout, 7ul, 257ul, 0l)\n"
            "  define_bool_typed(layout, 13ul, 259ul, true)\n"
            "  define_tombstone(layout, 99ul)\n"
            "}\n"
            "[export]\ndef click(var draft : ReloadState; delta : int) : int {\n"
            "  let score = read_int(draft, 7ul)\n"
            "  let bonus = read_int(draft, 4294967303ul)\n"
            "  let nextScore = score + int64(delta) * 20l + bonus\n"
            "  write_int(draft, 7ul, nextScore)\n"
            "  write_int(draft, 4294967303ul, bonus + 1l)\n"
            "  return int(nextScore)\n"
            "}\n";

        ReloadSession session(allocator);
        DependencyGraph graph(allocator);
        const ModuleId rootMod = 1u;
        CHECK(graph.AddModule(rootMod, kPlayer, "res://c26_player.das", {}, {}, {}, &diag));
        CHECK(graph.AddModule(2u, kPeer, "res://c26_peer.das", {&rootMod, 1}, {}, {}, &diag));
        CHECK(graph.Validate(&diag));

        uint64_t v1Invokes = 0u;
        uint64_t v1Destroyed = 0u;
        const DaScriptSource initSources[] = {
            {kPlayer, kContractGuid, StringView("res://c26_v1_p.das"), StringView(kSrcV1), &dbV1},
            {kPeer, kContractGuid, StringView("res://c26_v1_q.das"), StringView(kSrcV1), &dbV1},
        };
        TrackedDaScriptFactory initFactory(allocator, session, {initSources, 2}, c26Ledger, &v1Invokes, &v1Destroyed);
        CHECK(initFactory.Register(kPlayer, diag));
        CHECK(initFactory.Register(kPeer, diag));
        CHECK(c26Ledger.live == 2u && session.ActiveProgramCount() == 2u);

        auto rP = session.CreateInstance(kPlayer, &diag);
        auto rQ = session.CreateInstance(kPeer, &diag);
        CHECK(rP && rQ);
        const InstanceHandle hP = rP.Value();
        const InstanceHandle hQ = rQ.Value();

        auto rSubP = session.ConnectCallback(kEventPlayer, hP, kDaScriptClick, &diag);
        auto rSubQ = session.ConnectCallback(kEventPeer, hQ, kDaScriptClick, &diag);
        CHECK(rSubP && rSubQ);
        const uint64_t cbPV1 = rSubP.Value();
        const uint64_t cbQV1 = rSubQ.Value();
        // Duplicate subscription must be rejected even before reload.
        CHECK(session.ConnectCallback(kEventPlayer, hP, kDaScriptClick, &diag).Code() == ErrorCode::AlreadyExists);
        CHECK(session.ActiveCallbackCount() == 2u);

        auto cInitP = session.Call(hP, kDaScriptClick, 2, &diag);
        auto cInitQ = session.Call(hQ, kDaScriptClick, 1, &diag);
        CHECK(cInitP && cInitP.Value() == 20 && cInitQ && cInitQ.Value() == 10);
        CHECK(v1Invokes == 2u && v1Destroyed == 0u);

        auto tryCandidate = [&](const char* pathP, const char* srcP, const ClassDB* dbP, TypeGUID guidP,
                                const char* pathQ, const char* srcQ, const ClassDB* dbQ, TypeGUID guidQ,
                                uint64_t* invOut = nullptr, uint64_t* dstOut = nullptr,
                                TrackingAllocator* oomTrk = nullptr, ProgramId oomProg = 0u,
                                uint32_t oomAllocs = 0u) noexcept {
            const DaScriptSource batch[] = {
                {kPlayer, guidP, StringView(pathP), StringView(srcP), dbP},
                {kPeer, guidQ, StringView(pathQ), StringView(srcQ), dbQ},
            };
            TrackedDaScriptFactory fac(allocator, session, {batch, 2}, c26Ledger, invOut, dstOut, oomTrk, oomProg,
                                       oomAllocs);
            return session.PrepareFromClosure(graph, {&rootMod, 1}, fac.Factory(), &diag);
        };

        // 1) Six bad field tables rejected -> V1 stays active and executes cleanly.
        uint32_t badTables = 0u;
        uint64_t badInvokes = 0u;
        CHECK(tryCandidate("res://c26_v1.das", kSrcV1, &dbV1, kContractGuid,
                           "res://c26_zero.das", kSrcBadZeroId, &dbV1, kContractGuid, &badInvokes)
                  .Code() == ErrorCode::InvalidArgument &&
              diag.phase == ReloadPhase::Prepare);
        ++badTables;
        CHECK(tryCandidate("res://c26_v1.das", kSrcV1, &dbV1, kContractGuid,
                           "res://c26_dup.das", kSrcBadDupId, &dbV1, kContractGuid, &badInvokes)
                  .Code() == ErrorCode::AlreadyExists &&
              diag.phase == ReloadPhase::Prepare && diag.fieldId == kFieldScore);
        ++badTables;
        CHECK(tryCandidate("res://c26_v1.das", kSrcV1, &dbV1, kContractGuid,
                           "res://c26_tomb.das", kSrcBadTombReuse, &dbV1, kContractGuid, &badInvokes)
                  .Code() == ErrorCode::IncompatibleContent &&
              diag.fieldId == kTombstoneId);
        ++badTables;
        CHECK(tryCandidate("res://c26_v1.das", kSrcV1, &dbV1, kContractGuid,
                           "res://c26_miss.das", kSrcBadMissingField, &dbV1, kContractGuid, &badInvokes)
                  .Code() == ErrorCode::IncompatibleContent &&
              diag.phase == ReloadPhase::Prepare && diag.fieldId == kFieldShield);
        ++badTables;
        CHECK(tryCandidate("res://c26_v1.das", kSrcV1, &dbV1, kContractGuid,
                           "res://c26_exact.das", kSrcBadExact, &dbBadExact, kContractGuid, &badInvokes)
                  .Code() == ErrorCode::IncompatibleContent &&
              diag.phase == ReloadPhase::Migration && diag.fieldId == kFieldScore);
        ++badTables;
        CHECK(tryCandidate("res://c26_v1.das", kSrcV1, &dbV1, kContractGuid,
                           "res://c26_ovf.das", kSrcBadOverflow, nullptr, kContractGuid, &badInvokes)
                  .Code() == ErrorCode::OutOfCapacity &&
              diag.phase == ReloadPhase::Prepare);
        ++badTables;

        CHECK(badInvokes == 0u && session.PreparedProgramCount() == 0u && c26Ledger.live == 2u &&
              session.ProgramVersion(kPlayer) == 1u && session.ProgramVersion(kPeer) == 1u &&
              session.ActiveCallbackCount() == 2u && session.IsCallbackActive(cbPV1) &&
              session.IsCallbackActive(cbQV1));
        auto contAfterBad = session.Call(hP, kDaScriptClick, 1, &diag);
        auto dispAfterBad = session.DispatchCallback(kEventPlayer, 1, &diag);
        CHECK(contAfterBad && contAfterBad.Value() == 30 && dispAfterBad && dispAfterBad.Value() == 1u &&
              HasInt(session, hP, kFieldScore, 40) && v1Invokes == 4u);

        // 2) Three schema version / identity mismatches rejected -> V1 executes cleanly.
        uint32_t verMismatches = 0u;
        DaScriptEvolutionSummary evol{};
        CHECK(tryCandidate("res://c26_v1.das", kSrcV1, &dbV1, kContractGuid,
                           "res://c26_ver_down.das", kSrcV1, &dbDowngradeSchema, kContractGuid, &badInvokes)
                  .Code() == ErrorCode::VersionMismatch &&
              diag.phase == ReloadPhase::Prepare);
        CHECK(QueryLastReloadEvolutionSummary(session, evol) &&
              evol.firstBreakingKind == SchemaChangeKind::SchemaVersionDowngraded);
        ++verMismatches;

        CHECK(tryCandidate("res://c26_v1.das", kSrcV1, &dbV1, kContractGuid,
                           "res://c26_sem_down.das", kSrcV1, &dbDowngradeSemVer, kContractGuid, &badInvokes)
                  .Code() == ErrorCode::VersionMismatch &&
              diag.phase == ReloadPhase::Prepare);
        CHECK(QueryLastReloadEvolutionSummary(session, evol) &&
              evol.firstBreakingKind == SchemaChangeKind::SemanticVersionDowngraded);
        ++verMismatches;

        CHECK(tryCandidate("res://c26_v1.das", kSrcV1, &dbV1, kContractGuid,
                           "res://c26_guid.das", kSrcV1, &dbWrongGuid, kContractGuid + 1u, &badInvokes)
                  .Code() == ErrorCode::IncompatibleContent &&
              diag.phase == ReloadPhase::Migration);
        ++verMismatches;

        CHECK(badInvokes == 0u && session.PreparedProgramCount() == 0u && c26Ledger.live == 2u &&
              session.ProgramVersion(kPlayer) == 1u && session.ProgramVersion(kPeer) == 1u);
        auto dispAfterVer = session.DispatchCallback(kEventPeer, 1, &diag);
        CHECK(dispAfterVer && dispAfterVer.Value() == 1u && HasInt(session, hQ, kFieldScore, 20) && v1Invokes == 5u);

        // 3) Four interrupted reloads rejected -> V1 executes cleanly with zero leaks.
        uint32_t interrupted = 0u;
        // 3a: OOM interruption mid-migration after both daScript candidates compiled & 1st instance migrated.
        auto oomMigRes = tryCandidate("res://c26_v2_oom_p.das", kSrcV2, &dbV2, kContractGuid,
                                      "res://c26_v2_oom_q.das", kSrcV2, &dbV2, kContractGuid,
                                      &badInvokes, nullptr, &tracker, kPeer, 2u);
        tracker.Disarm();
        CHECK(oomMigRes.Code() == ErrorCode::OutOfMemory && diag.phase == ReloadPhase::Migration &&
              tracker.InjectedFailures() >= 1u && session.PreparedProgramCount() == 0u && c26Ledger.live == 2u);
        ++interrupted;

        // 3b: OOM interruption during callback-table staging after ALL instance states migrated.
        auto oomCbRes = tryCandidate("res://c26_v2_cb_p.das", kSrcV2, &dbV2, kContractGuid,
                                     "res://c26_v2_cb_q.das", kSrcV2, &dbV2, kContractGuid,
                                     &badInvokes, nullptr, &tracker, kPeer, 2u);
        tracker.Disarm();
        CHECK(oomCbRes.Code() == ErrorCode::OutOfMemory && diag.phase == ReloadPhase::Callback &&
              tracker.InjectedFailures() >= 1u && session.PreparedProgramCount() == 0u && c26Ledger.live == 2u);
        ++interrupted;

        // 3c: Interrupted after valid prepare via CancelPrepared.
        CHECK(tryCandidate("res://c26_v2_c_p.das", kSrcV2, &dbV2, kContractGuid,
                           "res://c26_v2_c_q.das", kSrcV2, &dbV2, kContractGuid, &badInvokes));
        CHECK(session.PreparedProgramCount() == 2u && c26Ledger.live == 4u);
        session.CancelPrepared();
        CHECK(session.PreparedProgramCount() == 0u && c26Ledger.live == 2u && session.CanceledBatchCount() == 1u);
        ++interrupted;

        // 3d: Interrupted commit during in-flight CallLease + mid-tick, then canceled.
        CallLease lease;
        CHECK(session.BeginCall(hP, lease, &diag));
        CHECK(tryCandidate("res://c26_v2_d_p.das", kSrcV2, &dbV2, kContractGuid,
                           "res://c26_v2_d_q.das", kSrcV2, &dbV2, kContractGuid, &badInvokes));
        CHECK(session.CommitPrepared(1u, &diag).Code() == ErrorCode::InvalidState && diag.phase == ReloadPhase::Drain);
        lease.End();
        CHECK(session.BeginTick(&diag));
        CHECK(session.CommitPrepared(1u, &diag).Code() == ErrorCode::InvalidState && diag.phase == ReloadPhase::Drain);
        CHECK(session.EndTick(&diag));
        session.CancelPrepared();
        CHECK(session.PreparedProgramCount() == 0u && c26Ledger.live == 2u && session.CurrentTick() == 1u);
        ++interrupted;

        CHECK(badInvokes == 0u && session.ProgramVersion(kPlayer) == 1u && session.ProgramVersion(kPeer) == 1u &&
              session.ActiveCallbackCount() == 2u && session.IsCallbackActive(cbPV1) &&
              session.IsCallbackActive(cbQV1));
        auto contAfterInt = session.Call(hP, kDaScriptClick, 1, &diag);
        auto dispAfterInt = session.DispatchCallback(kEventPlayer, 1, &diag);
        CHECK(contAfterInt && contAfterInt.Value() == 50 && dispAfterInt && dispAfterInt.Value() == 1u &&
              HasInt(session, hP, kFieldScore, 60) && v1Invokes == 7u && v1Destroyed == 0u);

        // 4) Retry with valid same-generation V2 -> publish-once, ONLY new instance active, 0 duplicate subs.
        uint64_t v2Invokes = 0u;
        uint64_t v2Destroyed = 0u;
        CHECK(tryCandidate("res://c26_v2_ok_p.das", kSrcV2, &dbV2, kContractGuid,
                           "res://c26_v2_ok_q.das", kSrcV2, &dbV2, kContractGuid, &v2Invokes, &v2Destroyed));
        CHECK(session.PreparedProgramCount() == 2u && c26Ledger.live == 4u);
        CHECK(session.CommitPrepared(2u, &diag));
        // Publish-once: second CommitPrepared must fail with NotFound and change nothing.
        CHECK(session.CommitPrepared(3u, &diag).Code() == ErrorCode::NotFound);
        CHECK(session.CurrentTick() == 2u && session.PreparedProgramCount() == 0u);
        CHECK(session.ProgramVersion(kPlayer) == 2u && session.ProgramVersion(kPeer) == 2u);
        CHECK(c26Ledger.live == 2u && v1Destroyed == 2u && v2Destroyed == 0u);
        CHECK(session.LastMigrationStats().preservedFields == 4u &&
              session.LastMigrationStats().addedFields == 2u &&
              session.LastMigrationStats().droppedFields == 0u);
        CHECK(HasInt(session, hP, kFieldScore, 60) && HasInt(session, hP, kFieldBonus, 5) &&
              HasBool(session, hP, kFieldShield, true));
        CHECK(HasInt(session, hQ, kFieldScore, 20) && HasInt(session, hQ, kFieldBonus, 5) &&
              HasBool(session, hQ, kFieldShield, true));

        // Zero duplicate subscriptions: old callbacks revoked, exact 2 active, duplicate connect rejected.
        const uint64_t cbPV2 = session.ActiveCallbackId(kEventPlayer, hP, kDaScriptClick.method);
        const uint64_t cbQV2 = session.ActiveCallbackId(kEventPeer, hQ, kDaScriptClick.method);
        CHECK(cbPV2 != 0u && cbPV2 != cbPV1 && !session.IsCallbackActive(cbPV1) && session.IsCallbackActive(cbPV2));
        CHECK(cbQV2 != 0u && cbQV2 != cbQV1 && !session.IsCallbackActive(cbQV1) && session.IsCallbackActive(cbQV2));
        CHECK(session.ActiveCallbackCount() == 2u && session.RevokedCallbackCount() == 2u);
        CHECK(session.ConnectCallback(kEventPlayer, hP, kDaScriptClick, &diag).Code() == ErrorCode::AlreadyExists);
        CHECK(session.ActiveCallbackCount() == 2u);

        // ONLY new V2 instance executes (v1Invokes stays frozen at 7, v2Invokes increments to 2).
        const uint64_t v1BeforeV2Run = v1Invokes;
        auto dV2P = session.DispatchCallback(kEventPlayer, 1, &diag);
        auto dV2Q = session.DispatchCallback(kEventPeer, 1, &diag);
        CHECK(dV2P && dV2P.Value() == 1u && HasInt(session, hP, kFieldScore, 85) &&
              HasInt(session, hP, kFieldBonus, 6));
        CHECK(dV2Q && dV2Q.Value() == 1u && HasInt(session, hQ, kFieldScore, 45) &&
              HasInt(session, hQ, kFieldBonus, 6));
        CHECK(v1Invokes == v1BeforeV2Run && v2Invokes == 2u && badInvokes == 0u);

        CHECK(badTables == 6u && verMismatches == 3u && interrupted == 4u);
    }
    CHECK(c26Ledger.live == 0u && c26Ledger.created == c26Ledger.destroyed && c26Ledger.created > 0u);
    CHECK(tracker.ActiveCount() == 0u && tracker.ActiveBytes() == 0u &&
          tracker.InvalidDeallocationCount() == 0u && tracker.CrossContextDeallocationCount() == 0u);
    printf("PASS CORE26_CONTRACT bad_tables=6 ver_mismatch=3 interrupted=4 retry_publish_once=1 only_new_active=1 "
           "dup_subs=0 leaks=0\n");

    // Phase 0c (Round 6/7 Hardening): runtime-lease epoch lifecycle, bounded-context cap,
    // corrupt dependency graphs, diamond DAG topological order, full OOM staging sweep,
    // PreparedBatchGuard rollback, dev-inspect error ring wrap, and diagnostic invariants.
    uint64_t lastRealEpoch = 0u;
    CHECK(RunRound67Hardening(tracker, fV1, fV2, lastRealEpoch));

    // Reset ledger counters for the 50-cycle torture measurement.
    ledger = ContextLedger{};

    // Phase 1: 50 consecutive real daScript 0.6.6 hot-reload torture cycles.
    const uint64_t tStartNs = NowNanoseconds();
    uint64_t tortureEpoch = 0u;
    {
        ReloadSession session(allocator);
        DependencyGraph graph(allocator);
        const ModuleId rootMod = 1u;
        CHECK(graph.AddModule(rootMod, kPlayer, "res://player.das", {}, {}, {}, &diag));
        CHECK(graph.AddModule(2u, kPeer, "res://peer.das", {&rootMod, 1}, {}, {}, &diag));
        CHECK(graph.Validate(&diag));

        fV1.StampCycle(0);
        const DaScriptSource initial[] = {fV1.For(kPlayer, kPlayerGuid), fV1.For(kPeer, kPeerGuid)};
        TrackedDaScriptFactory initFactory(allocator, session, {initial, 2}, ledger);
        CHECK(initFactory.Register(kPlayer, diag));
        CHECK(initFactory.Register(kPeer, diag));
        CHECK(ledger.live == 2u && session.ActiveProgramCount() == 2u);
        tortureEpoch = nova::dascript::DasRuntimeLifecycle::CurrentEpoch();
        CHECK(tortureEpoch > lastRealEpoch && nova::dascript::DasRuntimeLifecycle::ActiveLeaseCount() == 2u);

        auto rActorA = session.CreateInstance(kPlayer, &diag);
        auto rActorB = session.CreateInstance(kPlayer, &diag);
        auto rPeerA = session.CreateInstance(kPeer, &diag);
        auto rPeerB = session.CreateInstance(kPeer, &diag);
        CHECK(rActorA && rActorB && rPeerA && rPeerB);
        const InstanceHandle actorA = rActorA.Value();
        const InstanceHandle actorB = rActorB.Value();
        const InstanceHandle peerA = rPeerA.Value();
        const InstanceHandle peerB = rPeerB.Value();

        // Seed distinct initial state across instances before cycle 1.
        auto initClickA = session.Call(actorA, kDaScriptClick, 1, &diag);
        auto initClickP = session.Call(peerA, kDaScriptClick, 2, &diag);
        CHECK(initClickA && initClickA.Value() == 10 && HasInt(session, actorA, kFieldScore, 10) &&
              HasBool(session, actorA, kFieldShield, true));
        CHECK(initClickP && initClickP.Value() == 20 && HasInt(session, peerA, kFieldScore, 20) &&
              HasBool(session, peerA, kFieldShield, false));
        CHECK(HasInt(session, actorB, kFieldScore, 0) && HasBool(session, actorB, kFieldShield, true));
        CHECK(HasInt(session, peerB, kFieldScore, 0) && HasBool(session, peerB, kFieldShield, true));

        auto subPlayer = session.ConnectCallback(kEventPlayer, actorA, kDaScriptClick, &diag);
        auto subPeer = session.ConnectCallback(kEventPeer, peerA, kDaScriptClick, &diag);
        CHECK(subPlayer && subPeer);
        uint64_t playerCbId = subPlayer.Value();
        uint64_t peerCbId = subPeer.Value();
        CHECK(session.ActiveCallbackCount() == 2u);

        auto prepareBatch = [&](const ScriptFixture& playerFix, const ScriptFixture& peerFix) noexcept {
            const DaScriptSource batch[] = {playerFix.For(kPlayer, kPlayerGuid), peerFix.For(kPeer, kPeerGuid)};
            TrackedDaScriptFactory factory(allocator, session, {batch, 2}, ledger);
            return session.PrepareFromClosure(graph, {&rootMod, 1}, factory.Factory(), &diag);
        };

        int64_t scoreA = 10;
        int64_t scoreB = 0;
        int64_t scorePA = 20;
        int64_t scorePB = 0;
        bool shieldA = true;
        bool shieldB = true;
        bool shieldPA = false;
        bool shieldPB = true;
        uint64_t expectedVer = 1u;
        uint64_t expectedTick = 0u;

        uint32_t commits = 0;
        uint32_t syntaxRollbacks = 0;
        uint32_t typeRollbacks = 0;
        uint32_t sigRollbacks = 0;
        uint32_t policyRollbacks = 0;
        uint32_t cancelRollbacks = 0;
        uint32_t panicRollbacks = 0;
        uint32_t drainRejects = 0;
        uint32_t tickRejects = 0;

        uint64_t steadyBytesBaseline = 0;
        uint64_t steadyAllocsBaseline = 0;
        bool allWLeW1 = true;
        bool allSteadyEq = true;

        Sha256 traceHash;

        for (uint32_t cycle = 1u; cycle <= kTotalCycles; ++cycle) {
            tracker.ResetCyclePeak();
            ledger.ResetCyclePeak();

            fV1.StampCycle(cycle);
            fV2.StampCycle(cycle);
            fV3.StampCycle(cycle);
            fSyntax.StampCycle(cycle);
            fType.StampCycle(cycle);
            fSig.StampCycle(cycle);
            fPolicy.StampCycle(cycle);

            // Step A: Syntax error rollback on V1 (alternate broken program between kPlayer and kPeer).
            const StateSchema* v1SchemaBefore = session.ActiveSchema(kPlayer);
            const bool syntaxOnPlayer = (cycle % 2u) == 1u;
            const auto syntaxRes = syntaxOnPlayer ? prepareBatch(fSyntax, fV2) : prepareBatch(fV2, fSyntax);
            CHECK(syntaxRes.Code() == ErrorCode::CompileFailed);
            CHECK(diag.phase == ReloadPhase::Prepare &&
                  diag.program == (syntaxOnPlayer ? kPlayer : kPeer) &&
                  strstr(diag.detail, "syntax_err.das:") != nullptr &&
                  strstr(diag.detail, "syntax_err.das:0 ") == nullptr);
            CHECK(session.ProgramVersion(kPlayer) == expectedVer && session.ProgramVersion(kPeer) == expectedVer);
            CHECK(session.ActiveSchema(kPlayer) == v1SchemaBefore && session.PreparedProgramCount() == 0u);
            CHECK(session.IsCallbackActive(playerCbId) && session.IsCallbackActive(peerCbId));
            CHECK(ledger.live == 2u);
            CHECK(HasInt(session, actorA, kFieldScore, scoreA) && HasBool(session, actorA, kFieldShield, shieldA));
            ++syntaxRollbacks;

            // Step B: V1 -> V2 migration with CallLease drain, blocked writes, tick-boundary gate, callback revoke.
            CallLease lease;
            CHECK(session.BeginCall(actorA, lease, &diag));
            CHECK(prepareBatch(fV2, fV2));
            CHECK(session.PreparedProgramCount() == 2u && ledger.live == 4u);

            CHECK(session.CommitPrepared(expectedTick + 1u, &diag).Code() == ErrorCode::InvalidState);
            CHECK(diag.phase == ReloadPhase::Drain && session.InFlightCalls() == 1u);
            ++drainRejects;

            lease.End();
            CHECK(session.InFlightCalls() == 0u);

            // Writes must be rejected while candidate migration snapshot is pending.
            CHECK(session.Call(actorA, kDaScriptClick, 1, &diag).Code() == ErrorCode::InvalidState);
            CHECK(session.DispatchCallback(kEventPlayer, 1, &diag).Code() == ErrorCode::InvalidState);

            // Reject commit mid-tick and on wrong tick number, then commit cleanly at tick boundary.
            CHECK(session.BeginTick(&diag));
            CHECK(session.CommitPrepared(expectedTick + 1u, &diag).Code() == ErrorCode::InvalidState &&
                  diag.phase == ReloadPhase::Drain);
            ++tickRejects;
            CHECK(session.EndTick(&diag));
            ++expectedTick;
            CHECK(session.CommitPrepared(expectedTick, &diag).Code() == ErrorCode::InvalidState &&
                  diag.phase == ReloadPhase::Commit);
            ++tickRejects;

            CHECK(session.CommitPrepared(expectedTick + 1u, &diag));
            ++expectedTick;
            ++expectedVer;
            ++commits;
            CHECK(session.ProgramVersion(kPlayer) == expectedVer && session.ProgramVersion(kPeer) == expectedVer);
            CHECK(session.CurrentTick() == expectedTick && session.PreparedProgramCount() == 0u);
            CHECK(ledger.live == 2u);
            CHECK(session.LastMigrationStats().preservedFields == 8u &&
                  session.LastMigrationStats().addedFields == 4u &&
                  session.LastMigrationStats().droppedFields == 0u);
            CHECK(HasInt(session, actorA, kFieldScore, scoreA) && HasInt(session, actorA, kFieldBonus, 5) &&
                  HasBool(session, actorA, kFieldShield, shieldA));
            CHECK(HasInt(session, actorB, kFieldScore, scoreB) && HasInt(session, actorB, kFieldBonus, 5) &&
                  HasBool(session, actorB, kFieldShield, shieldB));
            CHECK(HasInt(session, peerA, kFieldScore, scorePA) && HasInt(session, peerA, kFieldBonus, 5) &&
                  HasBool(session, peerA, kFieldShield, shieldPA));
            CHECK(HasInt(session, peerB, kFieldScore, scorePB) && HasInt(session, peerB, kFieldBonus, 5) &&
                  HasBool(session, peerB, kFieldShield, shieldPB));

            const uint64_t nextPlayerCbV2 = session.ActiveCallbackId(kEventPlayer, actorA, kDaScriptClick.method);
            const uint64_t nextPeerCbV2 = session.ActiveCallbackId(kEventPeer, peerA, kDaScriptClick.method);
            CHECK(nextPlayerCbV2 != 0u && nextPlayerCbV2 != playerCbId && !session.IsCallbackActive(playerCbId));
            CHECK(nextPeerCbV2 != 0u && nextPeerCbV2 != peerCbId && !session.IsCallbackActive(peerCbId));
            playerCbId = nextPlayerCbV2;
            peerCbId = nextPeerCbV2;

            auto dispPlayerV2 = session.DispatchCallback(kEventPlayer, 1, &diag);
            scoreA += 25; // +20*1 + bonus(5)
            CHECK(dispPlayerV2 && dispPlayerV2.Value() == 1u && HasInt(session, actorA, kFieldScore, scoreA) &&
                  HasInt(session, actorA, kFieldBonus, 6));
            auto dispPeerV2 = session.DispatchCallback(kEventPeer, 1, &diag);
            scorePA += 25;
            CHECK(dispPeerV2 && dispPeerV2.Value() == 1u && HasInt(session, peerA, kFieldScore, scorePA) &&
                  HasInt(session, peerA, kFieldBonus, 6));

            // Step C: Runtime panic rollback on V2 + context restart recovery.
            CHECK(session.Call(actorA, kDaScriptClick, -1, &diag).Code() == ErrorCode::InvalidState);
            CHECK(diag.phase == ReloadPhase::Call && strstr(diag.detail, "v2 rollback panic") != nullptr &&
                  diag.line > 0u);
            CHECK(HasInt(session, actorA, kFieldScore, scoreA) && HasInt(session, actorA, kFieldBonus, 6) &&
                  HasBool(session, actorA, kFieldShield, shieldA));
            ++panicRollbacks;

            auto recV2 = session.Call(actorA, kDaScriptClick, 1, &diag);
            scoreA += 26; // +20*1 + bonus(6)
            CHECK(recV2 && recV2.Value() == static_cast<int32_t>(scoreA) &&
                  HasInt(session, actorA, kFieldScore, scoreA) && HasInt(session, actorA, kFieldBonus, 7));

            // Step D: Incompatible field type migration rollback (Int64 -> Bool on 2nd program kPeer after kPlayer staged).
            const StateSchema* v2SchemaLive = session.ActiveSchema(kPlayer);
            CHECK(prepareBatch(fV3, fType).Code() == ErrorCode::IncompatibleContent);
            CHECK(diag.phase == ReloadPhase::Migration && diag.program == kPeer && diag.fieldId == kFieldScore &&
                  strstr(diag.detail, "from=Int64 to=Bool") != nullptr);
            CHECK(session.PreparedProgramCount() == 0u && ledger.live == 2u);
            CHECK(session.ActiveSchema(kPlayer) == v2SchemaLive && session.ProgramVersion(kPlayer) == expectedVer &&
                  session.ProgramVersion(kPeer) == expectedVer);
            CHECK(HasInt(session, actorA, kFieldScore, scoreA) && HasInt(session, actorA, kFieldBonus, 7));
            ++typeRollbacks;

            // Step E: Wrong signature rollback, policy violation rollback, and CancelPrepared torture.
            // Run ALL three on cycle 1 and cycle 50 so W1 and W50 exercise the identical worst-case path.
            if (cycle == 1u || cycle == kTotalCycles || (cycle % 2u) == 0u) {
                CHECK(prepareBatch(fV3, fSig).Code() == ErrorCode::IncompatibleContent);
                CHECK(diag.phase == ReloadPhase::Binding && diag.program == kPeer);
                CHECK(session.PreparedProgramCount() == 0u && ledger.live == 2u &&
                      session.ProgramVersion(kPlayer) == expectedVer);
                ++sigRollbacks;
            }
            if (cycle == 1u || cycle == kTotalCycles || (cycle % 2u) == 1u) {
                CHECK(prepareBatch(fPolicy, fV3).Code() == ErrorCode::CompileFailed);
                CHECK(diag.phase == ReloadPhase::Prepare && diag.program == kPlayer);
                CHECK(session.PreparedProgramCount() == 0u && ledger.live == 2u &&
                      session.ProgramVersion(kPlayer) == expectedVer);
                ++policyRollbacks;
            }
            if (cycle == 1u || cycle == kTotalCycles || (cycle % 5u) == 0u) {
                const uint64_t cancelsBefore = session.CanceledBatchCount();
                CHECK(prepareBatch(fV3, fV3));
                CHECK(session.PreparedProgramCount() == 2u && ledger.live == 4u);
                session.CancelPrepared();
                CHECK(session.PreparedProgramCount() == 0u && ledger.live == 2u &&
                      session.CanceledBatchCount() == cancelsBefore + 1u);
                auto afterCancel = session.Call(actorB, kDaScriptClick, 1, &diag);
                scoreB += 25; // +20*1 + bonus(5)
                CHECK(afterCancel && afterCancel.Value() == static_cast<int32_t>(scoreB) &&
                      HasInt(session, actorB, kFieldScore, scoreB) && HasInt(session, actorB, kFieldBonus, 6));
                ++cancelRollbacks;
            }

            // Step F: V2 -> V3 schema migration (preserve score, add combo+turbo, drop bonus+shield) + V3 panic rollback.
            CHECK(prepareBatch(fV3, fV3));
            CHECK(session.PreparedProgramCount() == 2u && ledger.live == 4u);
            CHECK(session.CommitPrepared(expectedTick + 1u, &diag));
            ++expectedTick;
            ++expectedVer;
            ++commits;
            CHECK(session.ProgramVersion(kPlayer) == expectedVer && session.ProgramVersion(kPeer) == expectedVer);
            CHECK(ledger.live == 2u);
            CHECK(session.LastMigrationStats().preservedFields == 4u &&
                  session.LastMigrationStats().addedFields == 8u &&
                  session.LastMigrationStats().droppedFields == 8u);
            CHECK(DroppedIdsContain(session.LastMigrationStats(), kFieldBonus) &&
                  DroppedIdsContain(session.LastMigrationStats(), kFieldShield));
            CHECK(HasInt(session, actorA, kFieldScore, scoreA) && HasInt(session, actorA, kFieldCombo, 3) &&
                  HasBool(session, actorA, kFieldTurbo, false) && !HasField(session, actorA, kFieldBonus) &&
                  !HasField(session, actorA, kFieldShield));
            CHECK(HasInt(session, peerB, kFieldScore, scorePB) && HasInt(session, peerB, kFieldCombo, 3) &&
                  HasBool(session, peerB, kFieldTurbo, false));

            const uint64_t nextPlayerCbV3 = session.ActiveCallbackId(kEventPlayer, actorA, kDaScriptClick.method);
            const uint64_t nextPeerCbV3 = session.ActiveCallbackId(kEventPeer, peerA, kDaScriptClick.method);
            CHECK(nextPlayerCbV3 != 0u && nextPlayerCbV3 != playerCbId && !session.IsCallbackActive(playerCbId));
            CHECK(nextPeerCbV3 != 0u && nextPeerCbV3 != peerCbId && !session.IsCallbackActive(peerCbId));
            playerCbId = nextPlayerCbV3;
            peerCbId = nextPeerCbV3;

            auto dispPlayerV3 = session.DispatchCallback(kEventPlayer, 1, &diag);
            scoreA += 33; // +30*1 + combo(3)
            CHECK(dispPlayerV3 && dispPlayerV3.Value() == 1u && HasInt(session, actorA, kFieldScore, scoreA) &&
                  HasInt(session, actorA, kFieldCombo, 5) && HasBool(session, actorA, kFieldTurbo, true));
            auto dispPeerV3 = session.DispatchCallback(kEventPeer, 1, &diag);
            scorePA += 33;
            CHECK(dispPeerV3 && dispPeerV3.Value() == 1u && HasInt(session, peerA, kFieldScore, scorePA) &&
                  HasInt(session, peerA, kFieldCombo, 5) && HasBool(session, peerA, kFieldTurbo, true));

            // V3 panic rollback on peerB + recovery.
            CHECK(session.Call(peerB, kDaScriptClick, -1, &diag).Code() == ErrorCode::InvalidState);
            CHECK(diag.phase == ReloadPhase::Call && strstr(diag.detail, "v3 rollback panic") != nullptr &&
                  diag.line > 0u);
            CHECK(HasInt(session, peerB, kFieldScore, scorePB) && HasInt(session, peerB, kFieldCombo, 3) &&
                  HasBool(session, peerB, kFieldTurbo, false));
            ++panicRollbacks;

            auto recV3 = session.Call(peerB, kDaScriptClick, 1, &diag);
            scorePB += 33;
            CHECK(recV3 && recV3.Value() == static_cast<int32_t>(scorePB) &&
                  HasInt(session, peerB, kFieldScore, scorePB) && HasInt(session, peerB, kFieldCombo, 5) &&
                  HasBool(session, peerB, kFieldTurbo, true));

            // Step G: V3 -> V1 cycle-closing migration + V1 panic rollback + recovery.
            CHECK(prepareBatch(fV1, fV1));
            CHECK(session.PreparedProgramCount() == 2u && ledger.live == 4u);
            CHECK(session.CommitPrepared(expectedTick + 1u, &diag));
            ++expectedTick;
            ++expectedVer;
            ++commits;
            CHECK(session.ProgramVersion(kPlayer) == expectedVer && session.ProgramVersion(kPeer) == expectedVer);
            CHECK(ledger.live == 2u);
            CHECK(session.LastMigrationStats().preservedFields == 4u &&
                  session.LastMigrationStats().addedFields == 4u &&
                  session.LastMigrationStats().droppedFields == 8u);
            CHECK(DroppedIdsContain(session.LastMigrationStats(), kFieldCombo) &&
                  DroppedIdsContain(session.LastMigrationStats(), kFieldTurbo));
            shieldA = true;
            shieldB = true;
            shieldPA = true;
            shieldPB = true;
            CHECK(HasInt(session, actorA, kFieldScore, scoreA) && HasBool(session, actorA, kFieldShield, shieldA) &&
                  !HasField(session, actorA, kFieldCombo) && !HasField(session, actorA, kFieldTurbo));
            CHECK(HasInt(session, actorB, kFieldScore, scoreB) && HasBool(session, actorB, kFieldShield, shieldB));
            CHECK(HasInt(session, peerA, kFieldScore, scorePA) && HasBool(session, peerA, kFieldShield, shieldPA));
            CHECK(HasInt(session, peerB, kFieldScore, scorePB) && HasBool(session, peerB, kFieldShield, shieldPB));

            const uint64_t nextPlayerCbV1 = session.ActiveCallbackId(kEventPlayer, actorA, kDaScriptClick.method);
            const uint64_t nextPeerCbV1 = session.ActiveCallbackId(kEventPeer, peerA, kDaScriptClick.method);
            CHECK(nextPlayerCbV1 != 0u && nextPlayerCbV1 != playerCbId && !session.IsCallbackActive(playerCbId));
            CHECK(nextPeerCbV1 != 0u && nextPeerCbV1 != peerCbId && !session.IsCallbackActive(peerCbId));
            playerCbId = nextPlayerCbV1;
            peerCbId = nextPeerCbV1;

            // V1 panic rollback on actorB + recovery (delta=2 toggles shieldB to false).
            CHECK(session.Call(actorB, kDaScriptClick, -1, &diag).Code() == ErrorCode::InvalidState);
            CHECK(diag.phase == ReloadPhase::Call && strstr(diag.detail, "v1 rollback panic") != nullptr &&
                  diag.line > 0u);
            CHECK(HasInt(session, actorB, kFieldScore, scoreB) && HasBool(session, actorB, kFieldShield, shieldB));
            ++panicRollbacks;

            auto recV1 = session.Call(actorB, kDaScriptClick, 2, &diag);
            scoreB += 20;
            shieldB = false;
            CHECK(recV1 && recV1.Value() == static_cast<int32_t>(scoreB) &&
                  HasInt(session, actorB, kFieldScore, scoreB) && HasBool(session, actorB, kFieldShield, shieldB));

            // Step H: Cycle watermark W_c, steady allocation parity, MemoryAccounting parity, and deterministic hash.
            const uint64_t cyclePeakBytes = tracker.CyclePeakActiveBytes();
            const uint64_t endBytes = tracker.ActiveBytes();
            const uint64_t endAllocs = tracker.ActiveCount();
            const uint64_t wasmLinear = QueryWasmLinearBytes();
            const MemoryDomainStats domainStats = tracker.DomainStats();
            CHECK(domainStats.activeBytes == endBytes);
            CHECK(tracker.GlobalStats().peakActiveBytes == tracker.GlobalPeakActiveBytes());
            CHECK(ledger.live == 2u && ledger.cyclePeakLive == 4u);
            CHECK(nova::dascript::DasRuntimeLifecycle::ActiveLeaseCount() == 2u &&
                  nova::dascript::DasRuntimeLifecycle::CurrentEpoch() == tortureEpoch);

            if (cycle == 1u) {
                report.w1Bytes = cyclePeakBytes;
                report.wMaxBytes = cyclePeakBytes;
                report.wasmLinearW1 = wasmLinear;
                report.wasmLinearMax = wasmLinear;
                steadyBytesBaseline = endBytes;
                steadyAllocsBaseline = endAllocs;
            } else {
                if (cyclePeakBytes > report.wMaxBytes) {
                    report.wMaxBytes = cyclePeakBytes;
                }
                if (wasmLinear > report.wasmLinearMax) {
                    report.wasmLinearMax = wasmLinear;
                }
                if (cyclePeakBytes > report.w1Bytes) {
                    allWLeW1 = false;
                }
                if (endBytes != steadyBytesBaseline || endAllocs != steadyAllocsBaseline) {
                    allSteadyEq = false;
                }
            }
            if (cycle == kTotalCycles) {
                report.w50Bytes = cyclePeakBytes;
                report.steadyBytes = endBytes;
                report.wasmLinearW50 = wasmLinear;
            }
            CHECK(cyclePeakBytes <= report.w1Bytes);
            CHECK(endBytes == steadyBytesBaseline && endAllocs == steadyAllocsBaseline);

            traceHash.UpdateU64(cycle);
            traceHash.UpdateU64(expectedVer);
            traceHash.UpdateU64(expectedTick);
            traceHash.UpdateU64(session.RevokedCallbackCount());
            traceHash.UpdateU64(session.CanceledBatchCount());
            traceHash.UpdateU64(session.FailedCommitCount());
            traceHash.UpdateU64(ledger.live);
            traceHash.UpdateU64(ledger.created);
            traceHash.UpdateU64(ledger.destroyed);
            HashInstanceState(traceHash, session, actorA);
            HashInstanceState(traceHash, session, actorB);
            HashInstanceState(traceHash, session, peerA);
            HashInstanceState(traceHash, session, peerB);

            if (cycle == 1u || cycle == 10u || cycle == 25u || cycle == 50u) {
                printf("PASS CYCLE_CHECKPOINT c=%u ver=%llu tick=%llu scores=%lld,%lld,%lld,%lld ctx_live=%llu "
                       "ctx_peak=%llu w_le_w1=%d steady_eq=%d\n",
                       static_cast<unsigned>(cycle), static_cast<unsigned long long>(expectedVer),
                       static_cast<unsigned long long>(expectedTick), static_cast<long long>(scoreA),
                       static_cast<long long>(scoreB), static_cast<long long>(scorePA),
                       static_cast<long long>(scorePB), static_cast<unsigned long long>(ledger.live),
                       static_cast<unsigned long long>(ledger.cyclePeakLive),
                       (cyclePeakBytes <= report.w1Bytes) ? 1 : 0,
                       (endBytes == steadyBytesBaseline && endAllocs == steadyAllocsBaseline) ? 1 : 0);
            }
        }

        CHECK(commits == 150u && syntaxRollbacks == 50u && typeRollbacks == 50u && panicRollbacks == 150u &&
              drainRejects == 50u && tickRejects == 100u);
        CHECK(expectedVer == 151u && expectedTick == 200u);
        CHECK(session.RevokedCallbackCount() == 300u && session.ActiveCallbackCount() == 2u);
        CHECK(allWLeW1 && allSteadyEq && report.w50Bytes <= report.w1Bytes && report.wMaxBytes <= report.w1Bytes);

        printf("PASS TORTURE_50 cycles=%u commits=%u syntax_rb=%u type_rb=%u sig_rb=%u policy_rb=%u cancel_rb=%u "
               "panic_rb=%u drain_rej=%u tick_rej=%u\n",
               static_cast<unsigned>(kTotalCycles), static_cast<unsigned>(commits),
               static_cast<unsigned>(syntaxRollbacks), static_cast<unsigned>(typeRollbacks),
               static_cast<unsigned>(sigRollbacks), static_cast<unsigned>(policyRollbacks),
               static_cast<unsigned>(cancelRollbacks), static_cast<unsigned>(panicRollbacks),
               static_cast<unsigned>(drainRejects), static_cast<unsigned>(tickRejects));

        char hex[65]{};
        traceHash.FinalizeHex(hex);
        printf("PASS DIGEST sha256=%s\n", hex);
    }
    report.elapsedNs = NowNanoseconds() - tStartNs;

    // Phase 2: Teardown verification — 0 leaked contexts & 0 Foundation leaks.
    report.globalPeakBytes = tracker.GlobalPeakActiveBytes();
    report.contextsCreated = ledger.created;
    report.contextsDestroyed = ledger.destroyed;
    report.contextsLeaked = ledger.live;

    CHECK(ledger.live == 0u && ledger.created == ledger.destroyed && ledger.created > 0u);
    CHECK(ledger.peakLive == 4u);
    CHECK(tracker.DomainStats().activeBytes == 0u);
    CHECK(!nova::dascript::DasRuntimeLifecycle::IsInitialized() &&
          nova::dascript::DasRuntimeLifecycle::ActiveLeaseCount() == 0u &&
          nova::dascript::DasRuntimeLifecycle::CurrentEpoch() == 0u &&
          !nova::dascript::DasRuntimeLifecycle::IsEpochActive(tortureEpoch));

    printf("PASS BOUNDED_PEAK w50_le_w1=%d max_le_w1=%d steady_eq=1 peak_live_ctx=%llu created_ctx=%llu "
           "destroyed_ctx=%llu end_live_ctx=%llu leaked_ctx=%llu\n",
           (report.w50Bytes <= report.w1Bytes) ? 1 : 0, (report.wMaxBytes <= report.w1Bytes) ? 1 : 0,
           static_cast<unsigned long long>(ledger.peakLive), static_cast<unsigned long long>(ledger.created),
           static_cast<unsigned long long>(ledger.destroyed), static_cast<unsigned long long>(ledger.live),
           static_cast<unsigned long long>(report.contextsLeaked));
    return true;
}

} // namespace

int main() {
    TrackingAllocator tracker;
    ContextLedger ledger;
    TortureReport report;

    const bool passed = RunTorture(tracker, ledger, report);
    const bool clean = tracker.ActiveCount() == 0u && tracker.ActiveBytes() == 0u &&
                       tracker.InvalidDeallocationCount() == 0u && tracker.CrossContextDeallocationCount() == 0u &&
                       report.contextsLeaked == 0u;

    printf("SUMMARY checks=%llu active=%llu bytes=%llu leaked_ctx=%llu clean=%d\n",
           static_cast<unsigned long long>(g_checks), static_cast<unsigned long long>(tracker.ActiveCount()),
           static_cast<unsigned long long>(tracker.ActiveBytes()),
           static_cast<unsigned long long>(report.contextsLeaked), clean ? 1 : 0);

    const double elapsedMs = static_cast<double>(report.elapsedNs) / 1000000.0;
#if !defined(__wasm__)
#error "ADR-0021: test_stress_hot_reload requires Emscripten wasm32"
#endif
    const char* targetName = "wasm32";
    printf("METRIC target=%s w1_bytes=%llu w50_bytes=%llu wmax_bytes=%llu steady_bytes=%llu global_peak_bytes=%llu "
           "wasm_linear_w1=%llu wasm_linear_w50=%llu wasm_linear_max=%llu elapsed_ms=%.3f\n",
           targetName, static_cast<unsigned long long>(report.w1Bytes),
           static_cast<unsigned long long>(report.w50Bytes), static_cast<unsigned long long>(report.wMaxBytes),
           static_cast<unsigned long long>(report.steadyBytes), static_cast<unsigned long long>(report.globalPeakBytes),
           static_cast<unsigned long long>(report.wasmLinearW1), static_cast<unsigned long long>(report.wasmLinearW50),
           static_cast<unsigned long long>(report.wasmLinearMax), elapsedMs);

    return (passed && clean) ? 0 : 1;
}
