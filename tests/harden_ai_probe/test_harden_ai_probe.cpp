#include "ai_probe.hpp"
#include <diagnostics.hpp>

#include <limits.h>
#include <math.h>
#include <new>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <utility>

using namespace nova;
using namespace nova::probe;

namespace {

uint64_t g_checks = 0;
uint64_t g_failures = 0;

void CheckImpl(bool cond, int line, const char* expr) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}

#define CHECK(expr) CheckImpl(static_cast<bool>(expr), __LINE__, #expr)

struct Digest64 {
    uint64_t value = UINT64_C(14695981039346656037);

    void U8(uint8_t byte) {
        value = (value ^ byte) * UINT64_C(1099511628211);
    }
    void U64(uint64_t v) {
        for (unsigned i = 0; i < 8; ++i) {
            U8(static_cast<uint8_t>(v & 0xFFu));
            v >>= 8;
        }
    }
    void I64(int64_t v) { U64(static_cast<uint64_t>(v)); }
    void Bytes(const void* data, size_t size) {
        const auto* p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; ++i) {
            U8(p[i]);
        }
        U64(static_cast<uint64_t>(size));
    }
    void Str(StringView sv) { Bytes(sv.Data(), sv.Size()); }
};

class FaultInjectingAllocator final : public IAllocator {
public:
    FaultInjectingAllocator() = default;
    ~FaultInjectingAllocator() override = default;

    uint64_t InstanceId() const noexcept override { return m_heap.InstanceId(); }
    AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    void ArmFailAt(uint64_t nthAlloc) noexcept {
        m_failAt = nthAlloc;
        m_allocsSinceArm = 0;
    }
    void Disarm() noexcept {
        m_failAt = 0;
        m_allocsSinceArm = 0;
    }

    void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        if (m_failAt > 0) {
            ++m_allocsSinceArm;
            if (m_allocsSinceArm == m_failAt) {
                ++m_injectedFailures;
                return nullptr;
            }
        }
        return m_heap.Allocate(sizeBytes, alignment);
    }

    bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        return m_heap.Deallocate(ptr, sizeBytes, alignment);
    }

    uint64_t ActiveCount() const noexcept { return m_heap.ActiveCount(); }
    uint64_t ActiveBytes() const noexcept { return m_heap.ActiveBytes(); }
    uint64_t CrossContext() const noexcept { return m_heap.CrossContextDeallocationCount(); }
    uint64_t InvalidDealloc() const noexcept { return m_heap.InvalidDeallocationCount(); }
    uint64_t InjectedFailures() const noexcept { return m_injectedFailures; }
    uint64_t AllocsSinceArm() const noexcept { return m_allocsSinceArm; }

private:
    HeapAllocator m_heap;
    uint64_t m_failAt = 0;
    uint64_t m_allocsSinceArm = 0;
    uint64_t m_injectedFailures = 0;
};

constexpr char kGameDas[] = "res://patch/game.das";
constexpr char kHudRml[] = "res://patch/hud.rml";
constexpr char kHudRcss[] = "res://patch/hud.rcss";
constexpr char kGameJson[] = "res://patch/game.json";

constexpr char kScriptFactor4[] = R"(options gen2
require nova_host
[export]
def hit(var host : HostState; delta : int) : int {
    let score = read_field(host, 7) + delta * 4
    write_field(host, 7, score)
    return score
}
)";

constexpr char kScriptFactor0[] = R"(options gen2
require nova_host
[export]
def hit(var host : HostState; delta : int) : int {
    let score = read_field(host, 7) + delta * 0
    write_field(host, 7, score)
    return score
}
)";

constexpr char kScriptFactor999[] = R"(options gen2
require nova_host
[export]
def hit(var host : HostState; delta : int) : int {
    let score = read_field(host, 7) + delta * 999
    write_field(host, 7, score)
    return score
}
)";

constexpr char kValidRmlBind[] =
    R"(<rml><body><span id="score">{{score}}</span><button id="hit">Hit</button></body></rml>)";
constexpr char kValidRmlStatic[] =
    R"(<rml><body><span id="score">0</span><button id="hit">Hit</button></body></rml>)";

struct Harness {
    LocalProbe probe;
    uint64_t sessionId = 91;
    uint64_t seq = 0;

    Request Next() { return {sessionId, probe.Info().worldEpoch, ++seq}; }
    Request NextWithEpoch(uint64_t epoch) { return {sessionId, epoch, ++seq}; }
    Request NextWithSession(uint64_t sid) { return {sid, probe.Info().worldEpoch, ++seq}; }
};

struct BasicSurface final : Presentation, Readback {
    uint64_t epoch = 5;
    uint64_t frame = 0;
    uint64_t activeTicket = 0;
    uint64_t captureTick = 0;
    unsigned submitCount = 0;
    unsigned pollCount = 0;
    unsigned cancelCount = 0;
    unsigned pendingBeforeReady = 1;
    unsigned currentPending = 0;

    bool hitVisible = true;
    bool hitClickable = true;
    bool failSubmit = false;
    ErrorCode submitFailCode = ErrorCode::OutOfCapacity;
    bool failPoll = false;
    ErrorCode pollFailCode = ErrorCode::IOError;

    // Corruption controls for Pixels returned by Poll()
    bool zeroFrameId = false;
    bool wrongEpochInPixels = false;
    bool mutateEpochDuringPoll = false;
    bool wrongTickInPixels = false;
    bool oversizedWidthInPixels = false;
    bool corruptPixelsZeroW = false;
    bool corruptPixelsZeroH = false;
    bool corruptPixelsOver4096 = false;
    bool corruptPixelsShortRgba = false;

    Element elements[3]{};
    unsigned elementCount = 2;
    char label[32]{};
    uint8_t rgba[16 * 32 * 4]{};

    Layout Query(ViewState state) override {
        snprintf(label, sizeof label, "%d", state.bindScore ? state.score : 0);
        elements[0] = {"score", "span", label, 1, 1, 20, 4, true, false};
        elements[1] = {"hit", "button", "Hit", state.left, 8, 8, 6, hitVisible, hitClickable};
        elements[2] = {"deco", "div", "X", 2, 8, 8, 6, true, true};
        return {32, 16, 3, state.revision, {elements, elementCount}};
    }

    uint64_t Epoch() const override { return epoch; }

    Result<void> Submit(uint64_t id, ViewState state, unsigned maxWidth) override {
        ++submitCount;
        if (failSubmit) {
            return Error{submitFailCode, "MockGpu", "submit failed"};
        }
        if (maxWidth < 1 || activeTicket != 0) {
            return Error{ErrorCode::OutOfCapacity, "MockGpu", "busy or narrow"};
        }
        for (size_t i = 0; i < sizeof(rgba); i += 4) {
            rgba[i + 0] = static_cast<uint8_t>((state.score * 17 + i) & 0xFFu);
            rgba[i + 1] = static_cast<uint8_t>((state.tick * 31 + 13) & 0xFFu);
            rgba[i + 2] = 0x5Au;
            rgba[i + 3] = 0xFFu;
        }
        activeTicket = id;
        captureTick = state.tick;
        ++frame;
        currentPending = 0;
        return {};
    }

    Result<Pixels> Poll(uint64_t id) override {
        ++pollCount;
        if (id != activeTicket) {
            return Error{ErrorCode::InvalidHandle, "MockGpu", "bad ticket"};
        }
        if (failPoll) {
            activeTicket = 0;
            return Error{pollFailCode, "MockGpu", "poll error"};
        }
        if (currentPending < pendingBeforeReady) {
            ++currentPending;
            return Error{ErrorCode::InvalidState, "MockGpu", "pending"};
        }
        activeTicket = 0;
        if (mutateEpochDuringPoll) {
            ++epoch;
        }
        Pixels p{};
        p.frameId = zeroFrameId ? 0 : frame;
        p.tick = wrongTickInPixels ? (captureTick + 99) : captureTick;
        p.deviceEpoch = wrongEpochInPixels ? (epoch + 7) : (mutateEpochDuringPoll ? (epoch - 1) : epoch);
        p.width = 32;
        p.height = 16;
        p.rgba = {rgba, sizeof(rgba)};
        if (oversizedWidthInPixels) {
            p.width = 4096;
        } else if (corruptPixelsZeroW) {
            p.width = 0;
        } else if (corruptPixelsZeroH) {
            p.height = 0;
        } else if (corruptPixelsOver4096) {
            p.width = 1;
            p.height = 4097;
        } else if (corruptPixelsShortRgba) {
            p.rgba = {rgba, sizeof(rgba) - 4};
        }
        return p;
    }

    void Cancel(uint64_t id) override {
        ++cancelCount;
        if (activeTicket == id) {
            activeTicket = 0;
        }
    }
};

// Multi-block PNG (> 65535 raw scanline bytes) provider: 256 x 65 RGBA8 = 66,625 raw bytes.
struct MultiBlockSurface final : Readback {
    static constexpr unsigned kW = 256;
    static constexpr unsigned kH = 65;
    uint64_t epoch = 11;
    uint64_t frame = 0;
    uint64_t ticket = 0;
    uint64_t captureTick = 0;
    Array<uint8_t> rgba;

    explicit MultiBlockSurface(AllocatorContext alloc) : rgba(alloc) {}

    bool Init() {
        const size_t total = static_cast<size_t>(kW) * kH * 4;
        if (!rgba.Reserve(total)) {
            return false;
        }
        for (unsigned y = 0; y < kH; ++y) {
            for (unsigned x = 0; x < kW; ++x) {
                const uint8_t r = static_cast<uint8_t>((x * 3u + y * 5u + 17u) & 0xFFu);
                const uint8_t g = static_cast<uint8_t>((x * 7u + y * 11u + 29u) & 0xFFu);
                const uint8_t b = static_cast<uint8_t>((x ^ y) & 0xFFu);
                if (!rgba.TryPushBack(r) || !rgba.TryPushBack(g) || !rgba.TryPushBack(b) || !rgba.TryPushBack(255u)) {
                    return false;
                }
            }
        }
        return true;
    }

    uint64_t Epoch() const override { return epoch; }
    Result<void> Submit(uint64_t id, ViewState state, unsigned maxWidth) override {
        if (maxWidth < kW || ticket != 0) {
            return Error{ErrorCode::InvalidArgument};
        }
        ticket = id;
        captureTick = state.tick;
        ++frame;
        return {};
    }
    Result<Pixels> Poll(uint64_t id) override {
        if (id != ticket) {
            return Error{ErrorCode::InvalidHandle};
        }
        ticket = 0;
        return Pixels{frame, captureTick, epoch, kW, kH, {rgba.Data(), rgba.Size()}};
    }
    void Cancel(uint64_t id) override {
        if (ticket == id) {
            ticket = 0;
        }
    }
};

// Custom IScriptLanguage for controlled fault injection, diagnostic propagation, and reentrancy tests.
struct FaultScriptLanguage final : script::IScriptLanguage {
    enum class Mode : uint8_t {
        Normal,
        FailPrepareWithDiag,
        FailSecondPrepare,
        InvokeNaN,
        InvokeOverflow,
        InvokeOutOfCapacity,
        InvokeOutOfMemory,
        InvokeScriptException,
        InvokeAssertionFailure,
        ReenterOnPrepare,
        ReenterOnInvoke,
    };

    Mode mode = Mode::Normal;
    unsigned prepareCalls = 0;
    unsigned invokeCalls = 0;
    LocalProbe* probeToReenter = nullptr;
    unsigned reenterRejections = 0;
    unsigned reenterAttempts = 0;

    struct Ctx final : script::ScriptContext {
        FaultScriptLanguage* lang;
        int factor;
        Ctx(const script::ScriptAsset& a, uint64_t ver, WorldKey key, FaultScriptLanguage* owner, int f)
            : ScriptContext(a, ver, key), lang(owner), factor(f) {}

        Result<int32_t> Invoke(script::HostState host, script::ScriptStateBlock& state, int32_t delta,
                               script::ScriptDiagnostic&) noexcept override {
            ++lang->invokeCalls;
            if (lang->mode == Mode::ReenterOnInvoke && lang->probeToReenter != nullptr) {
                auto& p = *lang->probeToReenter;
                const uint64_t ep = p.Info().worldEpoch;
                ++lang->reenterAttempts;
                if (!p.StepHeadless({91, ep, 90001}, 1).ok) {
                    ++lang->reenterRejections;
                }
                ++lang->reenterAttempts;
                if (!p.InspectSceneJson({91, ep, 90002})) {
                    ++lang->reenterRejections;
                }
                ++lang->reenterAttempts;
                if (!p.ResetWithSeed({91, ep, 90003}, 999)) {
                    ++lang->reenterRejections;
                }
            }
            if (lang->mode == Mode::InvokeNaN) {
                return Error{ErrorCode::InvalidEncoding, "Scene", "NaN transform"};
            }
            if (lang->mode == Mode::InvokeOverflow) {
                return script::Fail(ErrorCode::Overflow, "score overflow");
            }
            if (lang->mode == Mode::InvokeOutOfCapacity) {
                return Error{ErrorCode::OutOfCapacity, "Pool", "pool full"};
            }
            if (lang->mode == Mode::InvokeOutOfMemory) {
                return Error{ErrorCode::OutOfMemory, "Heap", "script oom"};
            }
            if (lang->mode == Mode::InvokeScriptException) {
                return script::Fail(ErrorCode::InvalidState, "division by zero");
            }
            if (lang->mode == Mode::InvokeAssertionFailure) {
                return Error{ErrorCode::InternalError, "Kernel", "invariant violated"};
            }
            const int idx = state.Index(7);
            if (idx < 0 || host.owner.world != world || !host.Resolve()) {
                return script::Fail(ErrorCode::InvalidHandle, "missing owner");
            }
            state.fields[idx].value += delta * factor;
            return state.fields[idx].value;
        }
    };

    uint32_t Id() const noexcept override { return 7; }
    StringView Name() const noexcept override { return "fault-lang"; }
    bool SupportsMigration() const noexcept override { return true; }

    Result<script::ScriptContext*> Prepare(const script::ScriptAsset& asset, uint64_t version, WorldKey key,
                                           script::ScriptDiagnostic& diag) noexcept override {
        ++prepareCalls;
        if (mode == Mode::ReenterOnPrepare && probeToReenter != nullptr) {
            auto& p = *probeToReenter;
            const uint64_t ep = p.Info().worldEpoch;
            FileUpdate u{kGameDas, kScriptFactor4};
            ++reenterAttempts;
            if (!p.CompileCheck({91, ep, 80001}, {&u, 1}).ok) {
                ++reenterRejections;
            }
            ++reenterAttempts;
            if (!p.StepHeadless({91, ep, 80002}, 1).ok) {
                ++reenterRejections;
            }
            ++reenterAttempts;
            if (!p.HotReload({91, ep, 80003}, p.Info().bundleDigest, {&u, 1})) {
                ++reenterRejections;
            }
        }
        if (mode == Mode::FailPrepareWithDiag) {
            diag.error = script::Fail(ErrorCode::CompileFailed, "synthetic compile error", 4);
            diag.column = 17;
            snprintf(diag.detail, sizeof(diag.detail), "custom diagnostic detail");
            return diag.error;
        }
        if (mode == Mode::FailSecondPrepare && prepareCalls >= 2) {
            diag.error = script::Fail(ErrorCode::CompileFailed, "commit-time vm failure", 3);
            diag.column = 5;
            snprintf(diag.detail, sizeof(diag.detail), "commit-time prepare failed");
            return diag.error;
        }
        // Extract factor from "* N" if present, else default 1.
        int factor = 1;
        const char* star = strstr(asset.source.Data(), "delta * ");
        if (star != nullptr) {
            factor = 0;
            const char* p = star + 8;
            while (*p >= '0' && *p <= '9') {
                factor = factor * 10 + (*p - '0');
                ++p;
            }
        }
        script::ScriptContext* ctx = new (std::nothrow) Ctx(asset, version, key, this, factor);
        if (!ctx) {
            return script::Fail(ErrorCode::OutOfMemory, "fault ctx");
        }
        return ctx;
    }
};

// Hostile Presentation + Readback that attempts to re-enter LocalProbe from EVERY callback.
struct HostileReenterSurface final : Presentation, Readback {
    LocalProbe* probe = nullptr;
    uint64_t sessionId = 91;
    uint64_t epoch = 9;
    uint64_t ticket = 0;
    uint64_t captureTick = 0;
    uint64_t frame = 0;
    bool armed = false;
    unsigned attempts = 0;
    unsigned rejections = 0;
    Element elements[2]{};
    uint8_t rgba[8 * 8 * 4]{};

    void AttemptReentrancy(uint64_t baseReq) {
        if (!armed || probe == nullptr) {
            return;
        }
        const uint64_t ep = probe->Info().worldEpoch;
        Config cfg{sessionId, 77};
        ++attempts;
        if (!probe->Open({}, cfg, 1)) {
            ++rejections;
        }
        ++attempts;
        if (!probe->StepHeadless({sessionId, ep, baseReq + 1}, 1).ok) {
            ++rejections;
        }
        ++attempts;
        if (!probe->InspectSceneJson({sessionId, ep, baseReq + 2})) {
            ++rejections;
        }
        Injection inj{1, Action::Hit};
        ++attempts;
        if (!probe->InjectInput({sessionId, ep, baseReq + 3}, {&inj, 1})) {
            ++rejections;
        }
        ++attempts;
        if (!probe->CaptureFramePng({sessionId, ep, baseReq + 4}, 64)) {
            ++rejections;
        }
        ++attempts;
        if (!probe->CompleteFrame({sessionId, ep, baseReq + 4})) {
            ++rejections;
        }
        FileUpdate upd{kGameDas, kScriptFactor4};
        ++attempts;
        if (!probe->CompileCheck({sessionId, ep, baseReq + 5}, {&upd, 1}).ok) {
            ++rejections;
        }
        ++attempts;
        if (!probe->HotReload({sessionId, ep, baseReq + 6}, probe->Info().bundleDigest, {&upd, 1})) {
            ++rejections;
        }
        ++attempts;
        if (!probe->CommitBoundary({sessionId, ep, baseReq + 6})) {
            ++rejections;
        }
        ++attempts;
        if (!probe->ResetWithSeed({sessionId, ep, baseReq + 7}, 42)) {
            ++rejections;
        }
        ++attempts;
        if (!probe->Destroy({sessionId, ep, baseReq + 8}, probe->Player())) {
            ++rejections;
        }
    }

    Layout Query(ViewState state) override {
        AttemptReentrancy(50000);
        elements[0] = {"score", "span", "0", 0, 0, 8, 4, true, false};
        elements[1] = {"hit", "button", "Hit", state.left, 4, 4, 4, true, true};
        return {8, 8, 1, state.revision, {elements, 2}};
    }

    uint64_t Epoch() const override { return epoch; }

    Result<void> Submit(uint64_t id, ViewState state, unsigned) override {
        AttemptReentrancy(60000);
        ticket = id;
        captureTick = state.tick;
        ++frame;
        return {};
    }

    Result<Pixels> Poll(uint64_t id) override {
        AttemptReentrancy(70000);
        if (id != ticket) {
            return Error{ErrorCode::InvalidHandle};
        }
        ticket = 0;
        return Pixels{frame, captureTick, epoch, 8, 8, {rgba, sizeof(rgba)}};
    }

    void Cancel(uint64_t id) override {
        AttemptReentrancy(75000);
        if (ticket == id) {
            ticket = 0;
        }
    }
};

// Surface emitting tricky characters & overflow rectangles for JSON escaping and overflow checks.
struct EscapingOverflowSurface final : Presentation {
    Element elements[7]{};
    // Test strings with quotes, backslashes, control chars \x01, \n, \r, \t, \x1f, UTF-8
    char trickyId[32]{};
    char trickyText[48]{};

    EscapingOverflowSurface() {
        snprintf(trickyId, sizeof(trickyId), "id\"\\_\x01\t");
        snprintf(trickyText, sizeof(trickyText), "line1\nline2\r\"quote\"\\slash\x1f");
    }

    Layout Query(ViewState state) override {
        // Viewport: 100 x 50
        // 0: exact full viewport fit -> NOT overflow
        elements[0] = {"fit_exact", "div", "ok", 0, 0, 100, 50, true, false};
        // 1: negative x -> overflow
        elements[1] = {"neg_x", "span", trickyText, -1, 0, 10, 10, true, false};
        // 2: negative y -> overflow
        elements[2] = {"neg_y", "span", "y", 0, -1, 10, 10, true, false};
        // 3: right edge x + w = 101 > 100 -> overflow
        elements[3] = {"right_1", "button", "r", 91, 0, 10, 10, true, true};
        // 4: bottom edge y + h = 51 > 50 -> overflow
        elements[4] = {"bottom_1", "button", "b", 0, 41, 10, 10, true, true};
        // 5: INT32_MAX - 1 + 10 (would wrap negative in 32-bit signed!) -> MUST overflow
        elements[5] = {trickyId, "span", "huge", INT32_MAX - 1, 0, 10, 10, true, false};
        // 6: clickable hit inside viewport
        elements[6] = {"hit", "button", "Hit", 10, 10, 20, 10, true, true};
        return {100, 50, 7, state.revision, {elements, 7}};
    }
};

// ============================================================================
// Group 1: Session, Capability, Request Envelope & Unopened Isolation
// ============================================================================
uint64_t TestSessionIsolation(AllocatorContext alloc) {
    Digest64 d;
    {
        // Unopened LocalProbe: every operation must reject cleanly.
        LocalProbe unopened;
        auto info = unopened.Info();
        CHECK(info.protocolVersion == 0 && info.buildProfile == BuildProfile::Shipping && info.capabilities == 0);
        CHECK(unopened.Player().world == 0 && unopened.Player().local.raw == 0);
        FileUpdate upd{kGameDas, kScriptFactor4};
        Injection hit{1, Action::Hit};
        CHECK(!unopened.CompileCheck({1, 1, 1}, {&upd, 1}).ok);
        CHECK(unopened.StepHeadless({1, 1, 2}, 1).error.code == ErrorCode::InvalidState);
        CHECK(unopened.InspectSceneJson({1, 1, 3}).Code() == ErrorCode::InvalidState);
        CHECK(unopened.InjectInput({1, 1, 4}, {&hit, 1}).Code() == ErrorCode::InvalidState);
        CHECK(unopened.CaptureFramePng({1, 1, 5}, 64).Code() == ErrorCode::InvalidState);
        CHECK(unopened.CompleteFrame({1, 1, 5}).Code() == ErrorCode::InvalidHandle);
        CHECK(unopened.HotReload({1, 1, 6}, 77, {&upd, 1}).Code() == ErrorCode::InvalidState);
        CHECK(unopened.CommitBoundary({1, 1, 6}).Code() == ErrorCode::InvalidHandle);
        CHECK(unopened.ResetWithSeed({1, 1, 7}, 42).Code() == ErrorCode::InvalidState);
        CHECK(unopened.Destroy({1, 1, 8}, {}).Code() == ErrorCode::InvalidState);
        d.U64(info.capabilities);
    }

    {
        // Negotiate & Open boundary matrix.
        LocalProbe p;
        CHECK(Negotiate({91, 77, BuildProfile::Shipping, 1, kAll, true}).Code() == ErrorCode::UnsupportedPlatform);
        CHECK(Negotiate({91, 77, BuildProfile::Development, 1, kAll, false}).Code() == ErrorCode::UnsupportedPlatform);
        CHECK(Negotiate({91, 77, BuildProfile::Development, 0, kAll, true}).Code() == ErrorCode::VersionMismatch);
        CHECK(Negotiate({91, 77, BuildProfile::Development, 2, kAll, true}).Code() == ErrorCode::VersionMismatch);
        CHECK(Negotiate({91, 77, BuildProfile::Development, UINT32_MAX, kAll, true}).Code() == ErrorCode::VersionMismatch);
        CHECK(Negotiate({0, 77, BuildProfile::Development, 1, kAll, true}).Code() == ErrorCode::InvalidArgument);
        CHECK(Negotiate({91, 0, BuildProfile::Development, 1, kAll, true}).Code() == ErrorCode::InvalidArgument);
        CHECK(Negotiate({0, 0, BuildProfile::Development, 1, kAll, true}).Code() == ErrorCode::InvalidArgument);
        CHECK(Negotiate({91, 77, BuildProfile::Development, 1, kAll, true}).IsOk());

        // High bits in permissions must be masked to kAll; null dom/pixels strip Dom/Capture bits.
        Config cfg{91, 77, BuildProfile::Development, 1, 0xFFFF0000u | kAll, true};
        auto opened = p.Open(alloc, cfg, 100);
        CHECK(opened.IsOk());
        CHECK(opened.Value().capabilities == (kAll & ~(Dom | Capture)));
        // Double Open must fail with AlreadyExists.
        CHECK(p.Open(alloc, cfg, 100).Code() == ErrorCode::AlreadyExists);
        d.U64(opened.Value().capabilities);
    }

    {
        // Fine-grained capability bitmask isolation.
        BasicSurface surf;
        // permissions = 0: everything fails with UnsupportedPlatform.
        LocalProbe zeroCap;
        Config cfg0{55, 66, BuildProfile::Development, 1, 0, true, &surf, &surf, nullptr};
        auto s0 = zeroCap.Open(alloc, cfg0, 7);
        CHECK(s0.IsOk() && s0.Value().capabilities == 0);
        FileUpdate upd{kGameDas, kScriptFactor4};
        Injection hit{1, Action::Hit};
        auto cc0 = zeroCap.CompileCheck({55, 1, 1}, {&upd, 1});
        CHECK(!cc0.ok && cc0.diagnostics[0].code == ErrorCode::UnsupportedPlatform);
        CHECK(zeroCap.StepHeadless({55, 1, 2}, 1).error.code == ErrorCode::UnsupportedPlatform);
        CHECK(zeroCap.InspectSceneJson({55, 1, 3}).Code() == ErrorCode::UnsupportedPlatform);
        CHECK(zeroCap.InjectInput({55, 1, 4}, {&hit, 1}).Code() == ErrorCode::UnsupportedPlatform);
        CHECK(zeroCap.CaptureFramePng({55, 1, 5}, 64).Code() == ErrorCode::UnsupportedPlatform);
        CHECK(zeroCap.HotReload({55, 1, 6}, 66, {&upd, 1}).Code() == ErrorCode::UnsupportedPlatform);
        CHECK(zeroCap.ResetWithSeed({55, 1, 7}, 8).Code() == ErrorCode::UnsupportedPlatform);
        CHECK(zeroCap.Destroy({55, 1, 8}, zeroCap.Player()).Code() == ErrorCode::UnsupportedPlatform);
        CHECK(surf.submitCount == 0);

        // Non-null dom & pixels, but Dom & Capture stripped from permissions!
        LocalProbe stripped;
        Config cfgStrip{56, 67, BuildProfile::Development, 1, kAll & ~(Dom | Capture), true, &surf, &surf, nullptr};
        auto ss = stripped.Open(alloc, cfgStrip, 7);
        CHECK(ss.IsOk() && !(ss.Value().capabilities & Dom) && !(ss.Value().capabilities & Capture));
        auto snap = stripped.InspectSceneJson({56, 1, 1});
        CHECK(snap.IsOk() && strstr(snap.Value().TryCStr(), "\"uiDom\":null") != nullptr);
        Injection click{1, Action::Click, 4, 9};
        CHECK(stripped.InjectInput({56, 1, 2}, {&click, 1}).Code() == ErrorCode::UnsupportedPlatform);
        CHECK(stripped.CaptureFramePng({56, 1, 3}, 64).Code() == ErrorCode::UnsupportedPlatform);
        CHECK(surf.submitCount == 0);
        d.U64(ss.Value().capabilities);
    }

    {
        // Request ID monotonicity across resets & stale envelope isolation.
        Harness h;
        CHECK(h.probe.Open(alloc, {91, 77}, 123).IsOk());
        // requestId == 0 rejected.
        CHECK(h.probe.StepHeadless({91, 1, 0}, 1).error.code == ErrorCode::DuplicateKey);
        // Valid request id = 10.
        h.seq = 9;
        auto r10 = h.probe.StepHeadless(h.Next(), 1);
        CHECK(r10.ok && r10.endTick == 1);
        // Duplicate (10) and regressing (9) rejected.
        CHECK(h.probe.StepHeadless({91, 1, 10}, 1).error.code == ErrorCode::DuplicateKey);
        CHECK(h.probe.StepHeadless({91, 1, 9}, 1).error.code == ErrorCode::DuplicateKey);
        // Wrong sessionId / stale epoch with high requestId (500) must NOT advance m_last!
        CHECK(h.probe.StepHeadless({92, 1, 500}, 1).error.code == ErrorCode::InvalidHandle);
        CHECK(h.probe.StepHeadless({91, 99, 500}, 1).error.code == ErrorCode::InvalidHandle);
        // requestId = 11 must still succeed because stale session/epoch did not mutate m_last!
        auto r11 = h.probe.StepHeadless({91, 1, 11}, 1);
        CHECK(r11.ok && r11.endTick == 2);
        // ResetWithSeed with requestId = 20 -> bumps worldEpoch to 2.
        CHECK(h.probe.ResetWithSeed({91, 1, 20}, 123).IsOk());
        CHECK(h.probe.Info().worldEpoch == 2);
        // Reusing requestId <= 20 on new epoch MUST fail with DuplicateKey!
        CHECK(h.probe.StepHeadless({91, 2, 20}, 1).error.code == ErrorCode::DuplicateKey);
        CHECK(h.probe.StepHeadless({91, 2, 15}, 1).error.code == ErrorCode::DuplicateKey);
        // Old epoch with fresh requestId 21 MUST fail with InvalidHandle (and NOT consume 21).
        CHECK(h.probe.StepHeadless({91, 1, 21}, 1).error.code == ErrorCode::InvalidHandle);
        // Now (epoch=2, req=21) succeeds!
        auto r21 = h.probe.StepHeadless({91, 2, 21}, 1);
        CHECK(r21.ok && r21.endTick == 1);
        d.U64(r21.stateHash);
    }
    return d.value;
}

// ============================================================================
// Group 2: Reentrancy Guard (m_busy) Isolation Across Every Provider Hook
// ============================================================================
uint64_t TestReentrancyIsolation(AllocatorContext alloc) {
    Digest64 d;
    {
        HostileReenterSurface surf;
        Harness h;
        surf.probe = &h.probe;
        Config cfg{91, 77, BuildProfile::Development, 1, kAll, true, &surf, &surf, nullptr};
        CHECK(h.probe.Open(alloc, cfg, 42).IsOk());

        // Arm reentrancy during InspectSceneJson -> Presentation::Query
        surf.armed = true;
        auto snap = h.probe.InspectSceneJson(h.Next());
        CHECK(snap.IsOk());
        CHECK(surf.attempts == 11 && surf.rejections == 11);

        // Arm reentrancy during CaptureFramePng -> Presentation::Query + Readback::Submit and CompleteFrame -> Readback::Poll
        const auto capReq = h.Next();
        CHECK(h.probe.CaptureFramePng(capReq, 64).IsOk());
        CHECK(surf.attempts == 33 && surf.rejections == 33);
        auto frame = h.probe.CompleteFrame(capReq);
        CHECK(frame.IsOk());
        CHECK(surf.attempts == 44 && surf.rejections == 44);

        // Arm reentrancy during StepHeadless click -> HitTest -> Presentation::Query
        Injection click{1, Action::Click, 3, 5};
        CHECK(h.probe.InjectInput(h.Next(), {&click, 1}).IsOk());
        auto step = h.probe.StepHeadless(h.Next(), 1);
        CHECK(step.ok && step.endTick == 1);
        CHECK(surf.attempts >= 44 && surf.rejections == surf.attempts);

        // Arm reentrancy during ResetWithSeed -> ~State() -> Readback::Cancel + Start() -> Query
        const auto cap2 = h.Next();
        CHECK(h.probe.CaptureFramePng(cap2, 64).IsOk());
        const unsigned beforeReset = surf.attempts;
        CHECK(h.probe.ResetWithSeed(h.Next(), 43).IsOk());
        CHECK(surf.attempts >= beforeReset + 22 && surf.rejections == surf.attempts);

        // Disarm and verify m_busy was cleanly released and m_last was NOT poisoned by high reentrant IDs (50000..75000)!
        surf.armed = false;
        auto post = h.probe.StepHeadless(h.Next(), 1);
        CHECK(post.ok && post.endTick == 1);
        d.U64(surf.rejections);
        d.U64(post.stateHash);
    }

    {
        // Script language reentrancy during Prepare (CompileCheck/HotReload/CommitBoundary) and Invoke (StepHeadless).
        FaultScriptLanguage lang;
        Harness h;
        lang.probeToReenter = &h.probe;
        Config cfg{91, 77, BuildProfile::Development, 1, kAll, true, nullptr, nullptr, &lang};
        CHECK(h.probe.Open(alloc, cfg, 7).IsOk());

        lang.mode = FaultScriptLanguage::Mode::ReenterOnPrepare;
        FileUpdate upd{kGameDas, kScriptFactor4};
        CHECK(h.probe.CompileCheck(h.Next(), {&upd, 1}).ok);
        CHECK(lang.reenterAttempts == 3 && lang.reenterRejections == 3);

        const auto reloadReq = h.Next();
        CHECK(h.probe.HotReload(reloadReq, h.probe.Info().bundleDigest, {&upd, 1}).IsOk());
        CHECK(lang.reenterAttempts == 6 && lang.reenterRejections == 6);
        CHECK(h.probe.CommitBoundary(reloadReq).IsOk());
        CHECK(lang.reenterAttempts == 9 && lang.reenterRejections == 9);

        lang.mode = FaultScriptLanguage::Mode::ReenterOnInvoke;
        Injection hit{1, Action::Hit};
        CHECK(h.probe.InjectInput(h.Next(), {&hit, 1}).IsOk());
        auto step = h.probe.StepHeadless(h.Next(), 1);
        CHECK(step.ok && step.endTick == 1);
        CHECK(lang.reenterAttempts == 12 && lang.reenterRejections == 12);

        // Verify normal subsequent call still works with normal seq (not poisoned by 80000/90000).
        lang.mode = FaultScriptLanguage::Mode::Normal;
        auto snap = h.probe.InspectSceneJson(h.Next());
        CHECK(snap.IsOk() && strstr(snap.Value().TryCStr(), "\"score\":4") != nullptr);
        d.U64(lang.reenterRejections);
        d.U64(step.stateHash);
    }
    return d.value;
}

// ============================================================================
// Group 3: CompileCheck Isolation, Closed Grammar Fuzz & Path Traversal Matrix
// ============================================================================
uint64_t TestCompileCheckFuzz(AllocatorContext alloc) {
    Digest64 d;
    Harness h;
    CHECK(h.probe.Open(alloc, {91, 77}, 303).IsOk());
    auto baselineSnap = h.probe.InspectSceneJson(h.Next());
    CHECK(baselineSnap.IsOk());

    // 1. Batch count boundaries: 0 files, 5 files, exact 4 valid files.
    auto emptyBatch = h.probe.CompileCheck(h.Next(), {});
    CHECK(!emptyBatch.ok && emptyBatch.count == 1 && emptyBatch.diagnostics[0].code == ErrorCode::QuotaExceeded &&
          StringView(emptyBatch.diagnostics[0].file) == "<batch>");

    FileUpdate fiveFiles[5] = {
        {kGameDas, kScriptFactor4}, {kHudRml, kValidRmlBind}, {kHudRcss, "#hit { left: 2px; }"},
        {kGameJson, R"({"delta":1})"}, {kGameDas, kScriptFactor4}};
    auto tooMany = h.probe.CompileCheck(h.Next(), {fiveFiles, 5});
    CHECK(!tooMany.ok && tooMany.count == 1 && tooMany.diagnostics[0].code == ErrorCode::QuotaExceeded);

    auto exact4 = h.probe.CompileCheck(h.Next(), {fiveFiles, 4});
    CHECK(exact4.ok && exact4.count == 0);

    // 2. Duplicate virtualPath in same batch.
    FileUpdate dupBatch[2] = {{kGameDas, kScriptFactor4}, {kGameDas, kScriptFactor0}};
    auto dupRes = h.probe.CompileCheck(h.Next(), {dupBatch, 2});
    CHECK(!dupRes.ok && dupRes.count == 1 && dupRes.diagnostics[0].code == ErrorCode::DuplicateKey);

    // 3. Content size boundaries: 0 bytes, exact 4096 bytes, 4097 bytes, embedded NUL.
    FileUpdate emptySrc{kGameDas, ""};
    auto rEmpty = h.probe.CompileCheck(h.Next(), {&emptySrc, 1});
    CHECK(!rEmpty.ok && rEmpty.diagnostics[0].code == ErrorCode::QuotaExceeded);

    char exactMax[kMaxBytes]{};
    const size_t baseLen = strlen(kScriptFactor4);
    memcpy(exactMax, kScriptFactor4, baseLen);
    memset(exactMax + baseLen, ' ', kMaxBytes - baseLen);
    FileUpdate exact4096{kGameDas, {exactMax, kMaxBytes}};
    CHECK(h.probe.CompileCheck(h.Next(), {&exact4096, 1}).ok);

    char overMax[kMaxBytes + 1]{};
    memcpy(overMax, exactMax, kMaxBytes);
    overMax[kMaxBytes] = ' ';
    FileUpdate over4097{kGameDas, {overMax, kMaxBytes + 1}};
    auto rOver = h.probe.CompileCheck(h.Next(), {&over4097, 1});
    CHECK(!rOver.ok && rOver.diagnostics[0].code == ErrorCode::QuotaExceeded);

    // Embedded NUL in every allowed extension.
    char nulDas[sizeof(kScriptFactor4)]{};
    memcpy(nulDas, kScriptFactor4, baseLen);
    nulDas[baseLen - 1] = '\0';
    FileUpdate nulBatch[4] = {
        {kGameDas, {nulDas, baseLen}},
        {kHudRml, {"<rml>\0</rml>", 12}},
        {kHudRcss, {"#hit { left: 1px;\0}", 19}},
        {kGameJson, {"{\"delta\":1\0}", 12}},
    };
    auto rNul = h.probe.CompileCheck(h.Next(), {nulBatch, 4});
    CHECK(!rNul.ok && rNul.count == 4);
    for (unsigned i = 0; i < 4; ++i) {
        CHECK(rNul.diagnostics[i].code == ErrorCode::InvalidEncoding);
        d.U64(static_cast<uint64_t>(rNul.diagnostics[i].code));
    }

    // 4. Path traversal & allowlist escape matrix (including >128 byte overlong path).
    char overlongPath[200];
    memcpy(overlongPath, "res://patch/", 12);
    memset(overlongPath + 12, 'a', 180);
    memcpy(overlongPath + 192, ".das", 5);
    const char* deniedPaths[] = {
        "",
        "../game.das",
        "res://patch/../game.das",
        "res://patch/./game.das",
        "res://patch//game.das",
        "res://patch/game.das/",
        "res://patch/GAME.DAS",
        "res://patch/nested/game.das",
        "res://patch/plugin.dll",
        "res://patch/run.exe",
        "res://patch/notes.txt",
        "user://save/slot0.json",
        "file:///etc/passwd",
        "C:/Windows/win.ini",
        "\\\\server\\share\\game.das",
        overlongPath,
    };
    for (const char* badPath : deniedPaths) {
        FileUpdate bad{badPath, kScriptFactor4};
        auto rep = h.probe.CompileCheck(h.Next(), {&bad, 1});
        CHECK(!rep.ok && rep.count == 1 && rep.diagnostics[0].code == ErrorCode::InvalidArgument);
        CHECK(rep.diagnostics[0].file[sizeof(rep.diagnostics[0].file) - 1] == '\0');
        d.U64(rep.diagnostics[0].line);
    }

    // 5. Closed grammar boundary matrix for .das, .rml, .rcss, .json.
    // Valid script boundaries: multiplier 0 and 999.
    FileUpdate das0{kGameDas, kScriptFactor0};
    FileUpdate das999{kGameDas, kScriptFactor999};
    CHECK(h.probe.CompileCheck(h.Next(), {&das0, 1}).ok);
    CHECK(h.probe.CompileCheck(h.Next(), {&das999, 1}).ok);

    const char* badScripts[] = {
        // factor 1000 (>999)
        "options gen2\nrequire nova_host\n[export]\ndef hit(var host : HostState; delta : int) : int {\n"
        "let score = read_field(host, 7) + delta * 1000\nwrite_field(host, 7, score)\nreturn score\n}\n",
        // leading zero factor 01
        "options gen2\nrequire nova_host\n[export]\ndef hit(var host : HostState; delta : int) : int {\n"
        "let score = read_field(host, 7) + delta * 01\nwrite_field(host, 7, score)\nreturn score\n}\n",
        // leading double zero 00
        "options gen2\nrequire nova_host\n[export]\ndef hit(var host : HostState; delta : int) : int {\n"
        "let score = read_field(host, 7) + delta * 00\nwrite_field(host, 7, score)\nreturn score\n}\n",
        // negative factor -1
        "options gen2\nrequire nova_host\n[export]\ndef hit(var host : HostState; delta : int) : int {\n"
        "let score = read_field(host, 7) + delta * -1\nwrite_field(host, 7, score)\nreturn score\n}\n",
        // missing newline after options gen2
        "options gen2 require nova_host\n[export]\ndef hit(var host : HostState; delta : int) : int {\n"
        "let score = read_field(host, 7) + delta * 2\nwrite_field(host, 7, score)\nreturn score\n}\n",
        // missing newline after require nova_host
        "options gen2\nrequire nova_host [export]\ndef hit(var host : HostState; delta : int) : int {\n"
        "let score = read_field(host, 7) + delta * 2\nwrite_field(host, 7, score)\nreturn score\n}\n",
        // missing newline after factor
        "options gen2\nrequire nova_host\n[export]\ndef hit(var host : HostState; delta : int) : int {\n"
        "let score = read_field(host, 7) + delta * 2 write_field(host, 7, score)\nreturn score\n}\n",
        // missing newline after write_field(...)
        "options gen2\nrequire nova_host\n[export]\ndef hit(var host : HostState; delta : int) : int {\n"
        "let score = read_field(host, 7) + delta * 2\nwrite_field(host, 7, score) return score\n}\n",
        // token gluing (optionsgen2)
        "optionsgen2\nrequire nova_host\n[export]\ndef hit(var host : HostState; delta : int) : int {\n"
        "let score = read_field(host, 7) + delta * 2\nwrite_field(host, 7, score)\nreturn score\n}\n",
        // trailing garbage after closing brace
        "options gen2\nrequire nova_host\n[export]\ndef hit(var host : HostState; delta : int) : int {\n"
        "let score = read_field(host, 7) + delta * 2\nwrite_field(host, 7, score)\nreturn score\n}\nextra\n",
        // forbidden unsafe / fio / global / macro
        "options gen2\nrequire fio\nunsafe {}\n",
        "options gen2\nrequire nova_host\nvar g = 1\n",
        "options gen2\nrequire nova_host\n[macro]\ndef boom() {}\n",
    };
    for (const char* src : badScripts) {
        FileUpdate u{kGameDas, src};
        auto rep = h.probe.CompileCheck(h.Next(), {&u, 1});
        CHECK(!rep.ok && rep.count == 1 && rep.diagnostics[0].code == ErrorCode::CompileFailed);
        CHECK(rep.diagnostics[0].line >= 1 && rep.diagnostics[0].column >= 1 && rep.diagnostics[0].message[0] != '\0');
        d.U64((static_cast<uint64_t>(rep.diagnostics[0].line) << 16) | rep.diagnostics[0].column);
    }

    // RML, RCSS, JSON valid & invalid boundaries.
    FileUpdate rmlStatic{kHudRml, kValidRmlStatic};
    FileUpdate rcss0{kHudRcss, "#hit { left: 0px; }"};
    FileUpdate rcss999{kHudRcss, "#hit { left: 999px; }"};
    FileUpdate json0{kGameJson, R"({"delta":0})"};
    FileUpdate json100{kGameJson, R"({"delta":100})"};
    CHECK(h.probe.CompileCheck(h.Next(), {&rmlStatic, 1}).ok);
    CHECK(h.probe.CompileCheck(h.Next(), {&rcss0, 1}).ok);
    CHECK(h.probe.CompileCheck(h.Next(), {&rcss999, 1}).ok);
    CHECK(h.probe.CompileCheck(h.Next(), {&json0, 1}).ok);
    CHECK(h.probe.CompileCheck(h.Next(), {&json100, 1}).ok);

    const FileUpdate badUiAndJson[] = {
        {kHudRml, R"(<rml><body><span id="score">{{score}}</span><script>alert(1)</script><button id="hit">Hit</button></body></rml>)"},
        {kHudRml, R"(<rml><body><span id="score">1</span><button id="hit">Hit</button></body></rml>)"},
        {kHudRcss, "#hit { left: 1000px; }"},
        {kHudRcss, "#hit { left: -1px; }"},
        {kHudRcss, "#hit { left: 01px; }"},
        {kHudRcss, "#hit { left: 2px; top: 0px; }"},
        {kGameJson, R"({"delta":101})"},
        {kGameJson, R"({"delta":-1})"},
        {kGameJson, R"({"delta":01})"},
        {kGameJson, R"({"delta":1,"extra":2})"},
    };
    for (const auto& u : badUiAndJson) {
        auto rep = h.probe.CompileCheck(h.Next(), {&u, 1});
        CHECK(!rep.ok && rep.count == 1 && rep.diagnostics[0].code == ErrorCode::CompileFailed);
        d.U64(rep.diagnostics[0].column);
    }

    // 6. Custom IScriptLanguage diagnostic propagation in CompileCheck.
    {
        FaultScriptLanguage lang;
        Harness lh;
        Config lcfg{91, 77, BuildProfile::Development, 1, kAll, true, nullptr, nullptr, &lang};
        CHECK(lh.probe.Open(alloc, lcfg, 7).IsOk());
        lang.mode = FaultScriptLanguage::Mode::FailPrepareWithDiag;
        FileUpdate u{kGameDas, kScriptFactor4};
        auto rep = lh.probe.CompileCheck(lh.Next(), {&u, 1});
        CHECK(!rep.ok && rep.count == 1 && rep.diagnostics[0].line == 4 && rep.diagnostics[0].column == 17 &&
              StringView(rep.diagnostics[0].message) == "custom diagnostic detail");
        d.Str(rep.diagnostics[0].message);
    }

    // 7. Strict side-effect isolation: scene JSON & bundleDigest MUST be byte-identical to baseline!
    auto afterSnap = h.probe.InspectSceneJson(h.Next());
    CHECK(afterSnap.IsOk() && afterSnap.Value().View() == baselineSnap.Value().View());
    CHECK(h.probe.Info().bundleDigest == 77 && h.probe.Info().currentTick == 0);
    d.Str(afterSnap.Value().View());
    return d.value;
}

// ============================================================================
// Group 4: Determinism, Tick Bounds & Fixed-Dt Guard
// ============================================================================
uint64_t TestDeterminismStepping(AllocatorContext alloc) {
    Digest64 d;
    Harness h;
    CHECK(h.probe.Open(alloc, {91, 77}, 42).IsOk());

    // Tick bounds: 0 rejected, 601 rejected, 600 accepted.
    const auto r0 = h.probe.StepHeadless(h.Next(), 0);
    CHECK(!r0.ok && r0.error.code == ErrorCode::InvalidArgument && r0.endTick == 0);
    const auto r601 = h.probe.StepHeadless(h.Next(), kMaxTicksPerRequest + 1);
    CHECK(!r601.ok && r601.error.code == ErrorCode::InvalidArgument && r601.endTick == 0 &&
          r601.stateHash == r0.stateHash);

    // Fixed-dt guard: NaN, +Inf, -Inf, 0, negative, off-by-1e-9, 1/30, 1/120 all rejected.
    const double badDts[] = {0.0, -1.0 / 60.0, 1.0 / 30.0, 1.0 / 120.0, (1.0 / 60.0) + 1e-9,
                             static_cast<double>(NAN), static_cast<double>(INFINITY), -static_cast<double>(INFINITY)};
    for (double badDt : badDts) {
        auto r = h.probe.StepHeadless(h.Next(), 1, Optional<double>{badDt});
        CHECK(!r.ok && r.error.code == ErrorCode::VersionMismatch && r.endTick == 0);
    }

    // Max single request = 600 ticks succeeds with exact fixed dt.
    const auto r600 = h.probe.StepHeadless(h.Next(), kMaxTicksPerRequest, Optional<double>{1.0 / 60.0});
    CHECK(r600.ok && r600.startTick == 0 && r600.endTick == 600 && r600.stateHash != 0);
    d.U64(r600.stateHash);

    // Chunk-invariance determinism: 60x1 vs 6x10 vs 1x60 with identical inputs must match bit-for-bit!
    auto runChunked = [&](unsigned chunkSize) -> uint64_t {
        CHECK(h.probe.ResetWithSeed(h.Next(), UINT64_C(0x123456789ABCDEF0)).IsOk());
        Injection events[] = {{1, Action::Hit}, {7, Action::Hit}, {7, Action::Hit}, {25, Action::Hit},
                              {59, Action::Hit}, {60, Action::Hit}};
        CHECK(h.probe.InjectInput(h.Next(), {events, 6}).IsOk());
        uint64_t finalHash = 0;
        for (unsigned ticked = 0; ticked < 60; ticked += chunkSize) {
            auto sr = h.probe.StepHeadless(h.Next(), chunkSize);
            CHECK(sr.ok && sr.startTick == ticked && sr.endTick == ticked + chunkSize);
            finalHash = sr.stateHash;
        }
        return finalHash;
    };
    const uint64_t h1 = runChunked(1);
    const uint64_t h10 = runChunked(10);
    const uint64_t h60 = runChunked(60);
    CHECK(h1 == h10 && h10 == h60 && h1 != 0);
    d.U64(h1);

    // Multi-seed determinism & divergence across 6 edge seeds.
    const uint64_t seeds[] = {0, 1, 42, UINT64_C(0x123456789ABCDEF0), UINT64_C(0xDEADBEEFCAFEBABE), UINT64_MAX};
    uint64_t hashes[6]{};
    for (unsigned i = 0; i < 6; ++i) {
        CHECK(h.probe.ResetWithSeed(h.Next(), seeds[i]).IsOk());
        auto s1 = h.probe.StepHeadless(h.Next(), 15);
        CHECK(s1.ok);
        hashes[i] = s1.stateHash;
        // Repeat same seed -> must match exactly.
        CHECK(h.probe.ResetWithSeed(h.Next(), seeds[i]).IsOk());
        auto s2 = h.probe.StepHeadless(h.Next(), 15);
        CHECK(s2.ok && s2.stateHash == hashes[i]);
        d.U64(hashes[i]);
    }
    for (unsigned i = 0; i < 6; ++i) {
        for (unsigned j = i + 1; j < 6; ++j) {
            CHECK(hashes[i] != hashes[j]);
        }
    }

    // Sensitivity of stateHash to score/consumed input at same seed & tick.
    CHECK(h.probe.ResetWithSeed(h.Next(), 42).IsOk());
    const uint64_t noHitHash = h.probe.StepHeadless(h.Next(), 5).stateHash;
    CHECK(h.probe.ResetWithSeed(h.Next(), 42).IsOk());
    Injection oneHit{3, Action::Hit};
    CHECK(h.probe.InjectInput(h.Next(), {&oneHit, 1}).IsOk());
    const uint64_t withHitHash = h.probe.StepHeadless(h.Next(), 5).stateHash;
    CHECK(noHitHash != withHitHash);
    d.U64(noHitHash);
    d.U64(withHitHash);
    return d.value;
}

// ============================================================================
// Group 5: Input Isolation, Queue Capacity (64), Atomicity & DOM Hit-Testing
// ============================================================================
uint64_t TestInputIsolation(AllocatorContext alloc) {
    Digest64 d;
    {
        Harness h;
        CHECK(h.probe.Open(alloc, {91, 77}, 100).IsOk());

        // Empty batch rejected.
        CHECK(h.probe.InjectInput(h.Next(), {}).Code() == ErrorCode::InvalidArgument);

        // 65-event batch atomically rejected without mutating accepted count.
        Injection tooBig[65]{};
        for (unsigned i = 0; i < 65; ++i) {
            tooBig[i] = {i + 1, Action::Hit};
        }
        CHECK(h.probe.InjectInput(h.Next(), {tooBig, 65}).Code() == ErrorCode::OutOfCapacity);
        auto snap0 = h.probe.InspectSceneJson(h.Next());
        CHECK(snap0.IsOk() && strstr(snap0.Value().TryCStr(), "\"accepted\":\"0\"") != nullptr);

        // All-or-nothing atomicity: valid event #0 + invalid event #1 (tick 0, past tick, invalid enum, Click without DOM).
        CHECK(h.probe.StepHeadless(h.Next(), 2).ok);
        Injection badBatches[4][2] = {
            {{3, Action::Hit}, {0, Action::Hit}},
            {{3, Action::Hit}, {2, Action::Hit}},
            {{3, Action::Hit}, {3, static_cast<Action>(99)}},
            {{3, Action::Hit}, {3, Action::Click, 4, 9}},
        };
        const ErrorCode expectedCodes[4] = {
            ErrorCode::InvalidArgument, ErrorCode::InvalidArgument, ErrorCode::InvalidArgument,
            ErrorCode::UnsupportedPlatform};
        for (unsigned i = 0; i < 4; ++i) {
            CHECK(h.probe.InjectInput(h.Next(), {badBatches[i], 2}).Code() == expectedCodes[i]);
        }
        CHECK(h.probe.StepHeadless(h.Next(), 2).ok);
        auto snapClean = h.probe.InspectSceneJson(h.Next());
        CHECK(snapClean.IsOk() && strstr(snapClean.Value().TryCStr(), "\"accepted\":\"0\"") != nullptr &&
              strstr(snapClean.Value().TryCStr(), "\"score\":0") != nullptr);

        // Exact 64-event fill (30 + 34), then 65th rejected while preserving all 64!
        CHECK(h.probe.ResetWithSeed(h.Next(), 100).IsOk());
        Injection batch30[30]{};
        Injection batch34[34]{};
        for (unsigned i = 0; i < 30; ++i) {
            batch30[i] = {i + 1, Action::Hit};
        }
        for (unsigned i = 0; i < 34; ++i) {
            batch34[i] = {31 + i, Action::Hit};
        }
        CHECK(h.probe.InjectInput(h.Next(), {batch30, 30}).IsOk());
        CHECK(h.probe.InjectInput(h.Next(), {batch34, 34}).IsOk());
        Injection extra{65, Action::Hit};
        CHECK(h.probe.InjectInput(h.Next(), {&extra, 1}).Code() == ErrorCode::OutOfCapacity);

        // Step 64 ticks -> all 64 consumed, queue now empty -> can enqueue 40 more (>100 total lifetime events!).
        auto s64 = h.probe.StepHeadless(h.Next(), 64);
        CHECK(s64.ok && s64.endTick == 64);
        Injection batch40[40]{};
        for (unsigned i = 0; i < 40; ++i) {
            // Unsorted order + duplicate ticks!
            batch40[i] = {65 + ((39 - i) % 10), Action::Hit};
        }
        CHECK(h.probe.InjectInput(h.Next(), {batch40, 40}).IsOk());
        auto s104 = h.probe.StepHeadless(h.Next(), 10);
        CHECK(s104.ok && s104.endTick == 74);
        auto snap104 = h.probe.InspectSceneJson(h.Next());
        CHECK(snap104.IsOk() && strstr(snap104.Value().TryCStr(), "\"score\":104") != nullptr &&
              strstr(snap104.Value().TryCStr(), "\"consumed\":\"104\"") != nullptr);
        d.U64(s104.stateHash);

        // Reset cancels queued inputs completely.
        Injection queuedAfterReset[5] = {{75, Action::Hit}, {76, Action::Hit}, {77, Action::Hit},
                                         {78, Action::Hit}, {79, Action::Hit}};
        CHECK(h.probe.InjectInput(h.Next(), {queuedAfterReset, 5}).IsOk());
        CHECK(h.probe.ResetWithSeed(h.Next(), 100).IsOk());
        CHECK(h.probe.StepHeadless(h.Next(), 80).ok);
        auto snapReset = h.probe.InspectSceneJson(h.Next());
        CHECK(snapReset.IsOk() && strstr(snapReset.Value().TryCStr(), "\"accepted\":\"0\"") != nullptr &&
              strstr(snapReset.Value().TryCStr(), "\"consumed\":\"0\"") != nullptr &&
              strstr(snapReset.Value().TryCStr(), "\"score\":0") != nullptr);
    }

    {
        // DOM Hit-Test exact boundary matrix: hit button at rect (x=2, y=8, w=8, h=6) -> x in [2,10), y in [8,14).
        BasicSurface surf;
        Harness h;
        Config cfg{91, 77, BuildProfile::Development, 1, kAll, true, &surf, nullptr, nullptr};
        CHECK(h.probe.Open(alloc, cfg, 5).IsOk());

        // Exact top-left (2, 8) -> HIT (score 1)
        Injection tl{1, Action::Click, 2, 8};
        CHECK(h.probe.InjectInput(h.Next(), {&tl, 1}).IsOk() && h.probe.StepHeadless(h.Next(), 1).ok);
        // Exact bottom-right inclusive (9, 13) -> HIT (score 2)
        Injection br{2, Action::Click, 9, 13};
        CHECK(h.probe.InjectInput(h.Next(), {&br, 1}).IsOk() && h.probe.StepHeadless(h.Next(), 1).ok);
        // Exclusive right edge (10, 8) -> MISS (score still 2)
        Injection exR{3, Action::Click, 10, 8};
        CHECK(h.probe.InjectInput(h.Next(), {&exR, 1}).IsOk() && h.probe.StepHeadless(h.Next(), 1).ok);
        // Exclusive bottom edge (2, 14) -> MISS (score still 2)
        Injection exB{4, Action::Click, 2, 14};
        CHECK(h.probe.InjectInput(h.Next(), {&exB, 1}).IsOk() && h.probe.StepHeadless(h.Next(), 1).ok);
        // Invisible button -> MISS (score still 2)
        surf.hitVisible = false;
        Injection inv{5, Action::Click, 4, 9};
        CHECK(h.probe.InjectInput(h.Next(), {&inv, 1}).IsOk() && h.probe.StepHeadless(h.Next(), 1).ok);
        surf.hitVisible = true;
        // Non-clickable button -> MISS (score still 2)
        surf.hitClickable = false;
        Injection noc{6, Action::Click, 4, 9};
        CHECK(h.probe.InjectInput(h.Next(), {&noc, 1}).IsOk() && h.probe.StepHeadless(h.Next(), 1).ok);
        surf.hitClickable = true;

        auto snap = h.probe.InspectSceneJson(h.Next());
        CHECK(snap.IsOk() && strstr(snap.Value().TryCStr(), "\"score\":2") != nullptr &&
              strstr(snap.Value().TryCStr(), "\"consumed\":\"6\"") != nullptr &&
              strstr(snap.Value().TryCStr(), "\"lastHit\":\"hit\"") != nullptr);
        d.Str(snap.Value().View());
    }
    return d.value;
}

// ============================================================================
// Group 6: InspectSceneJson Null Honesty, Escaping & Overflow Boundaries
// ============================================================================
uint64_t TestInspectJsonDom(AllocatorContext alloc, bool emitSamples) {
    Digest64 d;
    {
        // Null honesty on headless probe + destroyed player.
        Harness h;
        CHECK(h.probe.Open(alloc, {91, 77}, 9).IsOk());
        auto s1 = h.probe.InspectSceneJson(h.Next());
        CHECK(s1.IsOk());
        const char* txt = s1.Value().TryCStr();
        CHECK(strstr(txt, "\"uiDom\":null") != nullptr);
        CHECK(strstr(txt, "\"drawCalls\":null") != nullptr);
        CHECK(strstr(txt, "\"batchBreaks\":null") != nullptr);
        CHECK(strstr(txt, "\"cpuFrameMs\":null") != nullptr);
        CHECK(strstr(txt, "\"scriptHeapBytes\":null") != nullptr);
        CHECK(strstr(txt, "\"deferredOverflowCount\":null") != nullptr);
        CHECK(strstr(txt, "\"droppedBacklogSeconds\":null") != nullptr);
        CHECK(strstr(txt, "\"aliveEntities\":1") != nullptr);

        // Destroy player -> aliveEntities:0, entities:[], double destroy fails.
        const EntityRef player = h.probe.Player();
        CHECK(h.probe.Destroy(h.Next(), player).IsOk());
        CHECK(h.probe.Destroy(h.Next(), player).Code() == ErrorCode::InvalidHandle);
        auto s2 = h.probe.InspectSceneJson(h.Next());
        CHECK(s2.IsOk() && strstr(s2.Value().TryCStr(), "\"aliveEntities\":0") != nullptr &&
              strstr(s2.Value().TryCStr(), "\"entities\":[]") != nullptr);
        d.Str(s1.Value().View());
        d.Str(s2.Value().View());
    }

    {
        // Escaping + overflow detection (including INT32_MAX - 1 + 10 int64 wrap-safety!).
        EscapingOverflowSurface surf;
        Harness h;
        Config cfg{91, 77, BuildProfile::Development, 1, kAll, true, &surf, nullptr, nullptr};
        CHECK(h.probe.Open(alloc, cfg, 11).IsOk());
        auto snap = h.probe.InspectSceneJson(h.Next());
        CHECK(snap.IsOk());
        const char* json = snap.Value().TryCStr();
        // Verify exact overflowElements list: neg_x, neg_y, right_1, bottom_1, trickyId (NOT fit_exact, NOT hit!).
        CHECK(strstr(json, "\"fit_exact\"") != nullptr);
        CHECK(strstr(json, "\"overflowElements\":[\"neg_x\",\"neg_y\",\"right_1\",\"bottom_1\","
                           "\"id\\u0022\\u005c_\\u0001\\u0009\"]") != nullptr);
        CHECK(strstr(json, "line1\\u000aline2\\u000d\\u0022quote\\u0022\\u005cslash\\u001f") != nullptr);
        d.Str(snap.Value().View());
        if (emitSamples) {
            printf("SAMPLE_JSON %s\n", json);
        }
    }
    return d.value;
}

// ============================================================================
// Group 7: CaptureFramePng Timeout (120-Poll Cap), DeviceLost, Corrupt Pixels & Multi-Block PNG
// ============================================================================
uint64_t TestCaptureTimeoutRecovery(AllocatorContext alloc, bool emitSamples) {
    Digest64 d;
    {
        // Pure CPU headless must strictly return UnsupportedPlatform.
        Harness headless;
        CHECK(headless.probe.Open(alloc, {91, 77}, 1).IsOk());
        CHECK(headless.probe.CaptureFramePng(headless.Next(), 720).Code() == ErrorCode::UnsupportedPlatform);
    }

    {
        BasicSurface surf;
        Harness h;
        Config cfg{91, 77, BuildProfile::Development, 1, kAll, true, &surf, &surf, nullptr};
        CHECK(h.probe.Open(alloc, cfg, 20).IsOk());

        // Width boundaries: 0 and 4097 rejected without calling Submit; 1 and 4096 pass width gate.
        CHECK(h.probe.CaptureFramePng(h.Next(), 0).Code() == ErrorCode::InvalidArgument);
        CHECK(h.probe.CaptureFramePng(h.Next(), 4097).Code() == ErrorCode::InvalidArgument);
        CHECK(surf.submitCount == 0);

        // Submit failure recovery: capture does not remain stuck.
        surf.failSubmit = true;
        CHECK(h.probe.CaptureFramePng(h.Next(), 720).Code() == ErrorCode::OutOfCapacity);
        surf.failSubmit = false;

        // Overlapping capture returns InvalidState without clobbering active ticket; invalid CompleteFrame tickets fail safely.
        const auto t1 = h.Next();
        CHECK(h.probe.CaptureFramePng(t1, 4096).IsOk());
        CHECK(h.probe.CaptureFramePng(h.Next(), 720).Code() == ErrorCode::InvalidState);
        CHECK(h.probe.CompleteFrame({91, t1.worldEpoch, 0}).Code() == ErrorCode::InvalidHandle);
        CHECK(h.probe.CompleteFrame({92, t1.worldEpoch, t1.requestId}).Code() == ErrorCode::InvalidHandle);
        CHECK(h.probe.CompleteFrame({91, t1.worldEpoch + 1, t1.requestId}).Code() == ErrorCode::InvalidHandle);
        CHECK(h.probe.CompleteFrame({91, t1.worldEpoch, t1.requestId + 99}).Code() == ErrorCode::InvalidHandle);

        // Exact 120-poll boundary: 119 pending polls + ready on poll #120 succeeds!
        surf.pendingBeforeReady = 119;
        for (unsigned i = 0; i < 119; ++i) {
            CHECK(h.probe.CompleteFrame(t1).Code() == ErrorCode::InvalidState);
        }
        auto f120 = h.probe.CompleteFrame(t1);
        CHECK(f120.IsOk() && f120.Value().frameId == 1 && f120.Value().tick == 0 && f120.Value().deviceEpoch == 5);
        CHECK(surf.cancelCount == 0);
        // Double CompleteFrame after completion rejected.
        CHECK(h.probe.CompleteFrame(t1).Code() == ErrorCode::InvalidHandle);
        d.Bytes(f120.Value().png.Data(), f120.Value().png.Size());

        // Poll timeout exhaustion (>120 polls): 120 pending polls return InvalidState, poll #121 cancels & returns Canceled!
        surf.pendingBeforeReady = 200;
        const auto tTimeout = h.Next();
        CHECK(h.probe.CaptureFramePng(tTimeout, 720).IsOk());
        for (unsigned i = 0; i < 120; ++i) {
            CHECK(h.probe.CompleteFrame(tTimeout).Code() == ErrorCode::InvalidState);
        }
        CHECK(surf.cancelCount == 0 && surf.activeTicket == tTimeout.requestId);
        const auto expired = h.probe.CompleteFrame(tTimeout);
        CHECK(expired.Code() == ErrorCode::Canceled && surf.cancelCount == 1 && surf.activeTicket == 0);

        // Recovery after timeout: next capture succeeds cleanly!
        surf.pendingBeforeReady = 0;
        const auto tRec1 = h.Next();
        CHECK(h.probe.CaptureFramePng(tRec1, 720).IsOk());
        auto fRec1 = h.probe.CompleteFrame(tRec1);
        CHECK(fRec1.IsOk() && fRec1.Value().taskId == tRec1.requestId);
        CHECK(h.probe.Info().currentTick == 0); // Capture/Complete NEVER advances timeline!

        // DeviceLost recovery: Epoch bumps while capture pending -> Cancel + DeviceLost -> next capture succeeds at new epoch.
        const auto tLost = h.Next();
        CHECK(h.probe.CaptureFramePng(tLost, 720).IsOk());
        ++surf.epoch;
        CHECK(h.probe.CompleteFrame(tLost).Code() == ErrorCode::DeviceLost && surf.activeTicket == 0);
        const auto tRec2 = h.Next();
        CHECK(h.probe.CaptureFramePng(tRec2, 720).IsOk());
        auto fRec2 = h.probe.CompleteFrame(tRec2);
        CHECK(fRec2.IsOk() && fRec2.Value().deviceEpoch == 6);

        // Poll error propagation & recovery.
        surf.failPoll = true;
        surf.pollFailCode = ErrorCode::IOError;
        const auto tErr = h.Next();
        CHECK(h.probe.CaptureFramePng(tErr, 720).IsOk());
        CHECK(h.probe.CompleteFrame(tErr).Code() == ErrorCode::IOError);
        surf.failPoll = false;

        // Identity mismatch & corrupt Pixels checks (each clears capture and recovers cleanly).
        auto checkBadPoll = [&](bool& flag, ErrorCode expected) {
            flag = true;
            const auto tk = h.Next();
            CHECK(h.probe.CaptureFramePng(tk, 720).IsOk());
            auto res = h.probe.CompleteFrame(tk);
            CHECK(res.Code() == expected);
            flag = false;
            d.U64(static_cast<uint64_t>(res.Code()));
        };
        checkBadPoll(surf.zeroFrameId, ErrorCode::VersionMismatch);
        checkBadPoll(surf.wrongEpochInPixels, ErrorCode::VersionMismatch);
        checkBadPoll(surf.mutateEpochDuringPoll, ErrorCode::VersionMismatch);
        checkBadPoll(surf.wrongTickInPixels, ErrorCode::VersionMismatch);
        checkBadPoll(surf.oversizedWidthInPixels, ErrorCode::VersionMismatch);
        checkBadPoll(surf.corruptPixelsZeroW, ErrorCode::InvalidArgument);
        checkBadPoll(surf.corruptPixelsZeroH, ErrorCode::InvalidArgument);
        checkBadPoll(surf.corruptPixelsOver4096, ErrorCode::InvalidArgument);
        checkBadPoll(surf.corruptPixelsShortRgba, ErrorCode::InvalidArgument);

        // Clean recovery after all 9 corrupted readbacks!
        const auto tRec3 = h.Next();
        CHECK(h.probe.CaptureFramePng(tRec3, 720).IsOk());
        auto fRec3 = h.probe.CompleteFrame(tRec3);
        CHECK(fRec3.IsOk() && fRec3.Value().deviceEpoch == surf.epoch);

        // Destructor auto-Cancel on pending capture when LocalProbe goes out of scope.
        const unsigned cancelsBeforeDrop = surf.cancelCount;
        const auto tDrop = h.Next();
        CHECK(h.probe.CaptureFramePng(tDrop, 720).IsOk());
        CHECK(surf.activeTicket == tDrop.requestId);
        // Also verify ResetWithSeed cancels pending capture before drop.
        CHECK(h.probe.ResetWithSeed(h.Next(), 99).IsOk());
        CHECK(surf.cancelCount == cancelsBeforeDrop + 1 && surf.activeTicket == 0);
        // Leave one pending at scope exit to verify ~LocalProbe() -> ~State() -> Cancel().
        const auto tExit = h.Next();
        CHECK(h.probe.CaptureFramePng(tExit, 720).IsOk());
        CHECK(surf.activeTicket == tExit.requestId);
    }

    {
        // Verify destructor cancel explicitly with outer surface.
        BasicSurface outerSurf;
        {
            LocalProbe tempProbe;
            Config cfg{88, 77, BuildProfile::Development, 1, kAll, true, &outerSurf, &outerSurf, nullptr};
            CHECK(tempProbe.Open(alloc, cfg, 1).IsOk());
            CHECK(tempProbe.CaptureFramePng({88, 1, 1}, 64).IsOk());
            CHECK(outerSurf.activeTicket == 1 && outerSurf.cancelCount == 0);
        }
        CHECK(outerSurf.activeTicket == 0 && outerSurf.cancelCount == 1);
    }

    {
        // Multi-block zlib PNG (> 65535 raw scanline bytes): 256 x 65 RGBA8 = 66,625 raw bytes.
        MultiBlockSurface bigSurf(alloc);
        CHECK(bigSurf.Init());
        Harness h;
        Config cfg{91, 77, BuildProfile::Development, 1, kAll, true, nullptr, &bigSurf, nullptr};
        CHECK(h.probe.Open(alloc, cfg, 77).IsOk());
        const auto tk = h.Next();
        CHECK(h.probe.CaptureFramePng(tk, 256).IsOk());
        auto frame = h.probe.CompleteFrame(tk);
        CHECK(frame.IsOk());
        // 57 bytes header/footer + 6 bytes zlib header/adler + 66625 raw + 10 bytes (2 stored block headers) = 66698.
        CHECK(frame.Value().png.Size() == 66698);
        d.Bytes(frame.Value().png.Data(), frame.Value().png.Size());
        if (emitSamples) {
            printf("SAMPLE_PNG %u %u ", MultiBlockSurface::kW, MultiBlockSurface::kH);
            const auto& bytes = frame.Value().png;
            for (size_t i = 0; i < bytes.Size(); ++i) {
                printf("%02x", unsigned(bytes.Data()[i]));
            }
            puts("");
        }
    }
    return d.value;
}

// ============================================================================
// Group 8: HotReload Two-Phase Commit, Rollback & Error Recovery
// ============================================================================
uint64_t TestHotReloadRecovery(AllocatorContext alloc) {
    Digest64 d;
    {
        BasicSurface surf;
        Harness h;
        Config cfg{91, 77, BuildProfile::Development, 1, kAll, true, &surf, nullptr, nullptr};
        CHECK(h.probe.Open(alloc, cfg, 50).IsOk());

        // Paused tick-0 commit does not advance currentTick.
        FileUpdate u4{kGameDas, kScriptFactor4};
        const auto r0 = h.Next();
        auto stage0 = h.probe.HotReload(r0, 77, {&u4, 1});
        CHECK(stage0.IsOk() && !stage0.Value().committed && stage0.Value().taskId == r0.requestId);
        // Overlapping HotReload while one is pending -> InvalidState, first staged patch remains intact!
        CHECK(h.probe.HotReload(h.Next(), 77, {&u4, 1}).Code() == ErrorCode::InvalidState);
        // Invalid CommitBoundary tickets must NOT clear pending patch!
        CHECK(h.probe.CommitBoundary({91, 1, 0}).Code() == ErrorCode::InvalidHandle);
        CHECK(h.probe.CommitBoundary({92, 1, r0.requestId}).Code() == ErrorCode::InvalidHandle);
        CHECK(h.probe.CommitBoundary({91, 2, r0.requestId}).Code() == ErrorCode::InvalidHandle);
        CHECK(h.probe.CommitBoundary({91, 1, r0.requestId + 1}).Code() == ErrorCode::InvalidHandle);
        // Now commit valid ticket r0!
        auto comm0 = h.probe.CommitBoundary(r0);
        CHECK(comm0.IsOk() && comm0.Value().committed && comm0.Value().migratedInstances == 1 &&
              comm0.Value().preservedFields == 1 && h.probe.Info().currentTick == 0);
        const uint64_t digestAfter4 = h.probe.Info().bundleDigest;
        CHECK(digestAfter4 != 77);
        // Double CommitBoundary rejected.
        CHECK(h.probe.CommitBoundary(r0).Code() == ErrorCode::InvalidHandle);

        // Hit at tick 1 -> score = 4.
        Injection hit1{1, Action::Hit};
        CHECK(h.probe.InjectInput(h.Next(), {&hit1, 1}).IsOk() && h.probe.StepHeadless(h.Next(), 1).ok);

        // Wrong baseline rejected.
        CHECK(h.probe.HotReload(h.Next(), 77, {&u4, 1}).Code() == ErrorCode::VersionMismatch);

        // Non-script 3-file patch (hud.rml + hud.rcss + game.json) -> migrated=0, preserved=0, updates digest & layout!
        FileUpdate nonScript[3] = {
            {kHudRml, kValidRmlStatic},
            {kHudRcss, "#hit { left: 10px; }"},
            {kGameJson, R"({"delta":3})"},
        };
        const auto rNs = h.Next();
        CHECK(h.probe.HotReload(rNs, digestAfter4, {nonScript, 3}).IsOk());
        auto commNs = h.probe.CommitBoundary(rNs);
        CHECK(commNs.IsOk() && commNs.Value().committed && commNs.Value().migratedInstances == 0 &&
              commNs.Value().preservedFields == 0 && h.probe.Info().currentTick == 1);
        // Next hit uses delta=3 * factor=4 = +12 -> score = 16; HUD has static "0" label & left=10!
        Injection hit2{2, Action::Hit};
        CHECK(h.probe.InjectInput(h.Next(), {&hit2, 1}).IsOk() && h.probe.StepHeadless(h.Next(), 1).ok);
        auto snap2 = h.probe.InspectSceneJson(h.Next());
        CHECK(snap2.IsOk() && strstr(snap2.Value().TryCStr(), "\"score\":16") != nullptr &&
              strstr(snap2.Value().TryCStr(), "\"text\":\"0\"") != nullptr &&
              strstr(snap2.Value().TryCStr(), "[10,8,8,6]") != nullptr);
        d.Str(snap2.Value().View());

        // Atomic 4-file patch restores bindScore, left=2, delta=2, factor=0 -> score preserved at 16!
        FileUpdate all4[4] = {
            {kGameDas, kScriptFactor0},
            {kHudRml, kValidRmlBind},
            {kHudRcss, "#hit { left: 2px; }"},
            {kGameJson, R"({"delta":2})"},
        };
        const auto rAll4 = h.Next();
        CHECK(h.probe.HotReload(rAll4, h.probe.Info().bundleDigest, {all4, 4}).IsOk());
        CHECK(h.probe.CommitBoundary(rAll4).IsOk());
        Injection hit3{3, Action::Hit};
        CHECK(h.probe.InjectInput(h.Next(), {&hit3, 1}).IsOk() && h.probe.StepHeadless(h.Next(), 1).ok);
        auto snap3 = h.probe.InspectSceneJson(h.Next());
        CHECK(snap3.IsOk() && strstr(snap3.Value().TryCStr(), "\"score\":16") != nullptr &&
              strstr(snap3.Value().TryCStr(), "\"text\":\"16\"") != nullptr &&
              strstr(snap3.Value().TryCStr(), "[2,8,8,6]") != nullptr);

        // Destroy player between HotReload and CommitBoundary -> CommitBoundary fails with InvalidHandle & clears pending!
        const auto rDead = h.Next();
        CHECK(h.probe.HotReload(rDead, h.probe.Info().bundleDigest, {&u4, 1}).IsOk());
        CHECK(h.probe.Destroy(h.Next(), h.probe.Player()).IsOk());
        CHECK(h.probe.CommitBoundary(rDead).Code() == ErrorCode::InvalidHandle);
        // Reset restores initial bundleDigest (77) and default rule (* 1).
        CHECK(h.probe.ResetWithSeed(h.Next(), 50).IsOk());
        CHECK(h.probe.Info().bundleDigest == 77);
        Injection hitReset{1, Action::Hit};
        CHECK(h.probe.InjectInput(h.Next(), {&hitReset, 1}).IsOk() && h.probe.StepHeadless(h.Next(), 1).ok);
        auto snapR = h.probe.InspectSceneJson(h.Next());
        CHECK(snapR.IsOk() && strstr(snapR.Value().TryCStr(), "\"score\":1") != nullptr);
        d.Str(snapR.Value().View());
    }

    {
        // Commit-time ScriptGroup::Load failure rollback & recovery!
        // Succeeds in Validate (prepareCalls==1), fails in CommitBoundary (prepareCalls==2).
        FaultScriptLanguage lang;
        Harness h;
        Config cfg{91, 77, BuildProfile::Development, 1, kAll, true, nullptr, nullptr, &lang};
        CHECK(h.probe.Open(alloc, cfg, 7).IsOk());
        Injection hit1{1, Action::Hit};
        CHECK(h.probe.InjectInput(h.Next(), {&hit1, 1}).IsOk() && h.probe.StepHeadless(h.Next(), 1).ok);

        lang.prepareCalls = 0;
        lang.mode = FaultScriptLanguage::Mode::FailSecondPrepare;
        FileUpdate u4{kGameDas, kScriptFactor4};
        const auto rFail = h.Next();
        CHECK(h.probe.HotReload(rFail, 77, {&u4, 1}).IsOk());
        CHECK(h.probe.CommitBoundary(rFail).Code() == ErrorCode::CompileFailed);
        // Old bundleDigest, old rule (* 1), and old score (1) remain intact & playable!
        CHECK(h.probe.Info().bundleDigest == 77);
        Injection hit2{2, Action::Hit};
        CHECK(h.probe.InjectInput(h.Next(), {&hit2, 1}).IsOk() && h.probe.StepHeadless(h.Next(), 1).ok);
        auto snapOld = h.probe.InspectSceneJson(h.Next());
        CHECK(snapOld.IsOk() && strstr(snapOld.Value().TryCStr(), "\"score\":2") != nullptr);

        // Pending patch was cleared on CommitBoundary failure, so a new HotReload + CommitBoundary recovers cleanly!
        lang.mode = FaultScriptLanguage::Mode::Normal;
        const auto rOk = h.Next();
        CHECK(h.probe.HotReload(rOk, 77, {&u4, 1}).IsOk());
        CHECK(h.probe.CommitBoundary(rOk).IsOk());
        Injection hit3{3, Action::Hit};
        CHECK(h.probe.InjectInput(h.Next(), {&hit3, 1}).IsOk() && h.probe.StepHeadless(h.Next(), 1).ok);
        auto snapNew = h.probe.InspectSceneJson(h.Next());
        CHECK(snapNew.IsOk() && strstr(snapNew.Value().TryCStr(), "\"score\":6") != nullptr);
        d.Str(snapNew.Value().View());
    }
    return d.value;
}

// ============================================================================
// Group 9: StepReport Error Classification (All 4 Buckets) & Failed-Timeline Recovery
// ============================================================================
uint64_t TestErrorClassificationAndRecovery(AllocatorContext alloc) {
    Digest64 d;
    {
        // Real built-in RuleLanguage INT32_MAX overflow via factor=999, delta=100 (99,900 per hit).
        // 335 ticks * 64 hits = 21,440 hits = 2,141,856,000 <= INT32_MAX.
        // Tick 336 with 57 hits pushes 2,147,550,300 > INT32_MAX -> ErrorCode::Overflow, capacityOverflows == 1!
        Harness h;
        CHECK(h.probe.Open(alloc, {91, 77}, 12).IsOk());
        FileUpdate maxPatch[2] = {{kGameDas, kScriptFactor999}, {kGameJson, R"({"delta":100})"}};
        const auto rMax = h.Next();
        CHECK(h.probe.HotReload(rMax, 77, {maxPatch, 2}).IsOk() && h.probe.CommitBoundary(rMax).IsOk());

        Injection burst[64]{};
        for (unsigned t = 1; t <= 335; ++t) {
            for (unsigned i = 0; i < 64; ++i) {
                burst[i] = {t, Action::Hit};
            }
            CHECK(h.probe.InjectInput(h.Next(), {burst, 64}).IsOk());
            auto sr = h.probe.StepHeadless(h.Next(), 1);
            CHECK(sr.ok && sr.endTick == t);
        }
        auto preSnap = h.probe.InspectSceneJson(h.Next());
        CHECK(preSnap.IsOk() && strstr(preSnap.Value().TryCStr(), "\"score\":2141856000") != nullptr);

        for (unsigned i = 0; i < 57; ++i) {
            burst[i] = {336, Action::Hit};
        }
        CHECK(h.probe.InjectInput(h.Next(), {burst, 57}).IsOk());
        auto ov = h.probe.StepHeadless(h.Next(), 5);
        CHECK(!ov.ok && ov.startTick == 335 && ov.endTick == 335 && ov.capacityOverflows == 1 &&
              ov.nanDetections == 0 && ov.scriptExceptions == 0 && ov.assertionFailures == 0 &&
              ov.error.code == ErrorCode::Overflow);
        d.U64(ov.stateHash);
    }

    {
        // All 4 StepReport error counter buckets + partial-step hash preservation + failed-timeline lockout + recovery.
        struct Case {
            FaultScriptLanguage::Mode mode;
            ErrorCode expectedCode;
            unsigned nan, script, cap, assertFail;
        };
        const Case cases[] = {
            {FaultScriptLanguage::Mode::InvokeNaN, ErrorCode::InvalidEncoding, 1, 0, 0, 0},
            {FaultScriptLanguage::Mode::InvokeOverflow, ErrorCode::Overflow, 0, 0, 1, 0},
            {FaultScriptLanguage::Mode::InvokeOutOfCapacity, ErrorCode::OutOfCapacity, 0, 0, 1, 0},
            {FaultScriptLanguage::Mode::InvokeOutOfMemory, ErrorCode::OutOfMemory, 0, 0, 1, 0},
            {FaultScriptLanguage::Mode::InvokeScriptException, ErrorCode::InvalidState, 0, 1, 0, 0},
            {FaultScriptLanguage::Mode::InvokeAssertionFailure, ErrorCode::InternalError, 0, 0, 0, 1},
        };
        BasicSurface surf;
        FaultScriptLanguage lang;
        Harness h;
        Config cfg{91, 77, BuildProfile::Development, 1, kAll, true, &surf, &surf, &lang};
        CHECK(h.probe.Open(alloc, cfg, 777).IsOk());

        // Compute clean reference hash at tick 2.
        auto ref2 = h.probe.StepHeadless(h.Next(), 2);
        CHECK(ref2.ok && ref2.endTick == 2);

        for (const auto& c : cases) {
            lang.mode = FaultScriptLanguage::Mode::Normal;
            CHECK(h.probe.ResetWithSeed(h.Next(), 777).IsOk());
            // Stage a valid patch BEFORE timeline fails to verify CommitBoundary also locks out on FailedTick!
            FileUpdate u4{kGameDas, kScriptFactor4};
            const auto stagedReq = h.Next();
            CHECK(h.probe.HotReload(stagedReq, 77, {&u4, 1}).IsOk());

            // Schedule failing input on tick 3, then step 10 ticks -> ticks 1 & 2 finish, tick 3 fails!
            Injection failAt3{3, Action::Hit};
            CHECK(h.probe.InjectInput(h.Next(), {&failAt3, 1}).IsOk());
            lang.mode = c.mode;
            auto rep = h.probe.StepHeadless(h.Next(), 10);
            CHECK(!rep.ok && rep.startTick == 0 && rep.endTick == 2 && rep.stateHash == ref2.stateHash &&
                  rep.error.code == c.expectedCode && rep.nanDetections == c.nan &&
                  rep.scriptExceptions == c.script && rep.capacityOverflows == c.cap &&
                  rep.assertionFailures == c.assertFail);

            // Failed-timeline lockout: Step, Inspect, Inject, Capture, HotReload, CommitBoundary ALL rejected!
            CHECK(h.probe.StepHeadless(h.Next(), 1).error.code == ErrorCode::InvalidState);
            CHECK(h.probe.InspectSceneJson(h.Next()).Code() == ErrorCode::InvalidState);
            Injection late{4, Action::Hit};
            CHECK(h.probe.InjectInput(h.Next(), {&late, 1}).Code() == ErrorCode::InvalidState);
            CHECK(h.probe.CaptureFramePng(h.Next(), 64).Code() == ErrorCode::InvalidState);
            CHECK(h.probe.HotReload(h.Next(), 77, {&u4, 1}).Code() == ErrorCode::InvalidState);
            CHECK(h.probe.CommitBoundary(stagedReq).Code() == ErrorCode::InvalidState);

            // Note: LocalProbe::Destroy checks Capability::Reset, which bypasses the FailedTick guard;
            // verify double-destroy still rejects with InvalidHandle and timeline remains locked until ResetWithSeed.
            const EntityRef deadPlayer = h.probe.Player();
            CHECK(h.probe.Destroy(h.Next(), deadPlayer).IsOk());
            CHECK(h.probe.Destroy(h.Next(), deadPlayer).Code() == ErrorCode::InvalidHandle);
            CHECK(h.probe.StepHeadless(h.Next(), 1).error.code == ErrorCode::InvalidState);

            // CompileCheck is STILL permitted on a failed timeline!
            lang.mode = FaultScriptLanguage::Mode::Normal;
            CHECK(h.probe.CompileCheck(h.Next(), {&u4, 1}).ok);

            // ResetWithSeed recovers the session completely!
            CHECK(h.probe.ResetWithSeed(h.Next(), 777).IsOk());
            auto recovered = h.probe.StepHeadless(h.Next(), 2);
            CHECK(recovered.ok && recovered.stateHash == ref2.stateHash);
            d.U64(rep.stateHash ^ static_cast<uint64_t>(c.expectedCode));
        }
    }
    return d.value;
}

// ============================================================================
// Group 10: Systematic OOM Fault Injection & Zero-Leak Verification
// ============================================================================
uint64_t TestOomFaultInjection() {
    Digest64 d;
    FaultInjectingAllocator faultAlloc;

    // 1. OOM sweep across LocalProbe::Open (every single allocation point 1..N).
    unsigned openOomHits = 0;
    for (uint64_t failAt = 1; failAt <= 64; ++failAt) {
        {
            LocalProbe p;
            BasicSurface surf;
            Config cfg{91, 77, BuildProfile::Development, 1, kAll, true, &surf, &surf, nullptr};
            faultAlloc.ArmFailAt(failAt);
            auto res = p.Open(faultAlloc.Context(), cfg, 42);
            faultAlloc.Disarm();
            if (res.IsOk()) {
                // Reached past total allocation count of Open; stop sweep.
                break;
            }
            ++openOomHits;
            // Open may surface OutOfMemory or InvalidState (when sub-init fails due to OOM).
            CHECK(res.Code() == ErrorCode::OutOfMemory || res.Code() == ErrorCode::InvalidState);
        }
        CHECK(faultAlloc.ActiveCount() == 0 && faultAlloc.ActiveBytes() == 0);
    }
    CHECK(openOomHits >= 3);
    d.U64(openOomHits);

    // 2. OOM sweep across InspectSceneJson, CompleteFrame (PNG), and ResetWithSeed on a live session.
    unsigned opOomHits = 0;
    {
        BasicSurface surf;
        Harness h;
        Config cfg{91, 77, BuildProfile::Development, 1, kAll, true, &surf, &surf, nullptr};
        CHECK(h.probe.Open(faultAlloc.Context(), cfg, 42).IsOk());

        // InspectSceneJson OOM sweep.
        for (uint64_t failAt = 1; failAt <= 16; ++failAt) {
            faultAlloc.ArmFailAt(failAt);
            auto snap = h.probe.InspectSceneJson(h.Next());
            faultAlloc.Disarm();
            if (snap.IsOk()) {
                break;
            }
            ++opOomHits;
            CHECK(snap.Code() == ErrorCode::OutOfMemory);
        }
        // Verify probe is still healthy after InspectSceneJson OOM!
        CHECK(h.probe.InspectSceneJson(h.Next()).IsOk());

        // PNG encoder OOM sweep inside CompleteFrame.
        surf.pendingBeforeReady = 0;
        for (uint64_t failAt = 1; failAt <= 8; ++failAt) {
            const auto tk = h.Next();
            CHECK(h.probe.CaptureFramePng(tk, 64).IsOk());
            faultAlloc.ArmFailAt(failAt);
            auto fr = h.probe.CompleteFrame(tk);
            faultAlloc.Disarm();
            if (fr.IsOk()) {
                break;
            }
            ++opOomHits;
            CHECK(fr.Code() == ErrorCode::OutOfMemory);
        }
        // Verify capture recovers cleanly after PNG OOM!
        const auto tkOk = h.Next();
        CHECK(h.probe.CaptureFramePng(tkOk, 64).IsOk() && h.probe.CompleteFrame(tkOk).IsOk());

        // ResetWithSeed OOM sweep: on OOM, old m_state MUST remain intact & playable!
        for (uint64_t failAt = 1; failAt <= 16; ++failAt) {
            const uint64_t prevEpoch = h.probe.Info().worldEpoch;
            faultAlloc.ArmFailAt(failAt);
            auto rr = h.probe.ResetWithSeed(h.Next(), 99);
            faultAlloc.Disarm();
            if (rr.IsOk()) {
                break;
            }
            ++opOomHits;
            CHECK(h.probe.Info().worldEpoch == prevEpoch);
            CHECK(h.probe.InspectSceneJson(h.Next()).IsOk());
        }
    }
    CHECK(opOomHits >= 4);
    CHECK(faultAlloc.ActiveCount() == 0 && faultAlloc.ActiveBytes() == 0 &&
          faultAlloc.CrossContext() == 0 && faultAlloc.InvalidDealloc() == 0);
    d.U64(opOomHits);
    d.U64(faultAlloc.InjectedFailures());
    return d.value;
}

// ============================================================================
// Group 11: C23-01 Read-Only Diagnostics Consumption, 64-bit SessionId & BuildId
// ============================================================================
uint64_t TestC23DiagnosticsReadOnly(AllocatorContext alloc, bool emitSamples) {
    Digest64 d;
    const uint64_t kLargeSessionId = UINT64_C(0xF123456789ABCDEF); // 17375808098319191535 > 2^53

    // 1. buildId validation matrix (empty, 64B overflow, embedded NUL, CR/LF rejected; 63B accepted).
    {
        LocalProbe p;
        Config badEmpty{kLargeSessionId, 77};
        badEmpty.buildId = StringView("");
        CHECK(Negotiate(badEmpty).Code() == ErrorCode::InvalidArgument);
        CHECK(p.Open(alloc, badEmpty, 1).Code() == ErrorCode::InvalidArgument);

        char len64[65]{};
        memset(len64, 'a', 64);
        Config bad64{kLargeSessionId, 77};
        bad64.buildId = StringView(len64, 64);
        CHECK(Negotiate(bad64).Code() == ErrorCode::InvalidArgument);
        CHECK(p.Open(alloc, bad64, 1).Code() == ErrorCode::InvalidArgument);

        const char nulBytes[5] = {'a', 'b', '\0', 'c', 'd'};
        Config badNul{kLargeSessionId, 77};
        badNul.buildId = StringView::FromBytes(nulBytes, 5);
        CHECK(Negotiate(badNul).Code() == ErrorCode::InvalidArgument);
        CHECK(p.Open(alloc, badNul, 1).Code() == ErrorCode::InvalidArgument);

        Config badLf{kLargeSessionId, 77};
        badLf.buildId = StringView("build-1\n2");
        CHECK(Negotiate(badLf).Code() == ErrorCode::InvalidArgument);
        CHECK(p.Open(alloc, badLf, 1).Code() == ErrorCode::InvalidArgument);

        Config badCr{kLargeSessionId, 77};
        badCr.buildId = StringView("build-1\r2");
        CHECK(Negotiate(badCr).Code() == ErrorCode::InvalidArgument);
        CHECK(p.Open(alloc, badCr, 1).Code() == ErrorCode::InvalidArgument);

        char len63[64]{};
        memset(len63, 'b', 63);
        Config good63{kLargeSessionId, 77};
        good63.buildId = StringView(len63, 63);
        auto opened = p.Open(alloc, good63, 1);
        CHECK(opened.IsOk());
        CHECK(StringView(opened.Value().buildId) == StringView(len63, 63));
        CHECK(p.Close().IsOk());
    }

    // 2. Full C23-01 read-only diagnostic consumption: StructuredLogger, FailureCaptureBuffer,
    //    CrashMarkerRecord (valid + corrupted), DiagnosticsServer (Available + Unavailable -> null/reason).
    {
        auto logger = MakeUnique<diag::StructuredLogger>(alloc);
        auto failure = MakeUnique<diag::FailureCaptureBuffer>(alloc);
        auto server = MakeUnique<diag::DiagnosticsServer>(alloc);
        CHECK(logger && failure && server);

        const diag::LogField fields[2] = {
            {"token", "Bearer secret_token_12345", true},
            {"stage", "FixedUpdate", false},
        };
        CHECK(logger->Log(diag::LogLevel::Warn, "Runtime2D", ErrorCode::InvalidState, "diag.warn.frame",
                          "render stall Bearer secret_token_12345", {fields, 2}, 1500u, 42u, 7u, 0x00010001u));
        const uint64_t emittedBefore = logger->TotalEmitted();
        const size_t countBefore = logger->RecordCount();

        diag::FailureCaptureInput fin{};
        fin.errorCode = ErrorCode::DeviceLost;
        fin.signalOrExceptionCode = 11;
        fin.frameId = 42u;
        fin.simTick = 7u;
        fin.worldKey = 0x00010001u;
        fin.buildId = "build-c24-2026";
        fin.rawMessage = "gpu lost token=topsecret_xyz";
        CHECK(failure->CaptureSignalSafe(fin));

        diag::CrashMarkerRecord marker{};
        CHECK(diag::CrashMarkerStateMachine::TryBeginSession(marker, kLargeSessionId, "build-c24-2026") ==
              ErrorCode::Ok);
        diag::CrashMarkerStateMachine::MarkConfirmedCrash(marker, ErrorCode::DeviceLost, 7u);
        diag::PlatformExitEvidence exitEv{};
        exitEv.hasWasmTrap = true;

        CHECK(server->RegisterMetric({1, diag::MetricKind::Gauge, diag::MetricUnit::Milliseconds, "cpu_frame_ms"}) ==
              ErrorCode::Ok);
        CHECK(server->Gauge(1, 12.5) == ErrorCode::Ok);
        CHECK(server->RegisterMetric({2, diag::MetricKind::Counter, diag::MetricUnit::Count, "unsampled_draws"}) ==
              ErrorCode::Ok);
        CHECK(server->RegisterMetric({3, diag::MetricKind::Gauge, diag::MetricUnit::Milliseconds, "gpu_pass_ms"}) ==
              ErrorCode::Ok);
        CHECK(server->MarkUnavailable(3, diag::UnavailableReason::UnsupportedBackend) == ErrorCode::Ok);
        CHECK(server->RegisterMetric({4, diag::MetricKind::Gauge, diag::MetricUnit::Milliseconds, "gpu_disjoint_ms"}) ==
              ErrorCode::Ok);
        CHECK(server->MarkUnavailable(4, diag::UnavailableReason::GpuDisjoint) == ErrorCode::Ok);

        LocalProbe probe;
        Config cfg{kLargeSessionId, 77};
        cfg.buildId = "build-c24-2026";
        cfg.diagnostics.logger = logger.Get();
        cfg.diagnostics.failureCapture = failure.Get();
        cfg.diagnostics.crashMarker = &marker;
        cfg.diagnostics.exitEvidence = &exitEv;
        cfg.diagnostics.metricsServer = server.Get();
        CHECK(probe.Open(alloc, cfg, 17).IsOk());

        auto snap = probe.InspectSceneJson({kLargeSessionId, 1, 1});
        CHECK(snap.IsOk());
        const char* js = snap.Value().TryCStr();
        // 64-bit sessionId stringified losslessly (> 2^53)
        CHECK(strstr(js, "\"sessionId\":\"17375808098319191535\"") != nullptr);
        CHECK(strstr(js, "\"buildId\":\"build-c24-2026\"") != nullptr);
        CHECK(strstr(js, "\"capture\":{\"source\":\"none\",\"gpuReadback\":false,\"inFlight\":false}") != nullptr);
        // Logger read-only, redacted (no secret leak), preserves frame/tick/world independently
        CHECK(strstr(js, "secret_token_12345") == nullptr);
        CHECK(strstr(js, "topsecret_xyz") == nullptr);
        CHECK(strstr(js, "\"frameId\":\"42\"") != nullptr);
        CHECK(strstr(js, "\"simTick\":\"7\"") != nullptr);
        CHECK(strstr(js, "\"worldKey\":\"0x0000000000010001\"") != nullptr);
        // FailureCapture read-only
        CHECK(strstr(js, "\"hasFailure\":true") != nullptr);
        // CrashMarker valid & classified
        CHECK(strstr(js, "\"integrity\":\"Valid\",\"valid\":true") != nullptr);
        CHECK(strstr(js, "\"outcome\":\"ConfirmedCrash\"") != nullptr);
        // Metrics: Available carries number; Unavailable MUST carry null + explicit reason, NEVER 0!
        CHECK(strstr(js, "\"name\":\"cpu_frame_ms\",\"state\":\"Available\",\"value\":12.5,\"unavailableReason\":null") !=
              nullptr);
        CHECK(strstr(js, "\"name\":\"unsampled_draws\",\"state\":\"Unavailable\",\"value\":null,"
                         "\"unavailableReason\":\"NoSamples\"") != nullptr);
        CHECK(strstr(js, "\"name\":\"gpu_pass_ms\",\"state\":\"Unavailable\",\"value\":null,"
                         "\"unavailableReason\":\"UnsupportedBackend\"") != nullptr);
        CHECK(strstr(js, "\"name\":\"gpu_disjoint_ms\",\"state\":\"Unavailable\",\"value\":null,"
                         "\"unavailableReason\":\"GpuDisjoint\"") != nullptr);
        if (emitSamples) {
            printf("SAMPLE_DIAG_JSON %s\n", js);
        }
        d.Str(snap.Value().View());

        // Corrupt CrashMarker checksum -> InspectSceneJson reports valid=false and nulls untrusted fields!
        marker.checksum ^= UINT64_C(0x55AA);
        auto snapBadMarker = probe.InspectSceneJson({kLargeSessionId, 1, 2});
        CHECK(snapBadMarker.IsOk());
        const char* jsBad = snapBadMarker.Value().TryCStr();
        CHECK(strstr(jsBad, "\"integrity\":\"ChecksumMismatch\",\"valid\":false,\"sessionId\":null,"
                            "\"buildId\":null") != nullptr);
        d.Str(snapBadMarker.Value().View());

        // Read-only invariant: observation NEVER mutated diagnostics or advanced simulation tick!
        CHECK(logger->TotalEmitted() == emittedBefore);
        CHECK(logger->RecordCount() == countBefore);
        CHECK(failure->SubsequentAttemptCount() == 0);
        CHECK(probe.Info().currentTick == 0);
    }
    return d.value;
}

// ============================================================================
// Group 12: Shared Single-Slot Readback, Frozen Submit DOM/StateHash,
//           Per-Epoch Frame Monotonicity, Close() Cancellation & Cost Metrics
// ============================================================================
struct DeterministicClock {
    uint64_t nowNs = 1000000u;
    uint64_t stepNs = 250000u;
    static uint64_t Read(void* user) noexcept {
        auto* self = static_cast<DeterministicClock*>(user);
        const uint64_t cur = self->nowNs;
        self->nowNs += self->stepNs;
        return cur;
    }
};

struct MockGpuSource final : GpuCaptureSource {
    uint64_t epoch = 5;
    uint64_t frame = 40;
    uint64_t activeTaskId = 0;
    GpuCaptureRequest pending{};
    unsigned pendingPollsBeforeReady = 0;
    unsigned pollCalls = 0;
    unsigned submitCalls = 0;
    unsigned cancelCalls = 0;
    bool supportsReadback = true;
    CaptureSource sourceKind = CaptureSource::GpuWebGL2;
    uint64_t reportedStagingBytes = 0;
    uint8_t rgba[8 * 8 * 4]{};

    MockGpuSource() {
        for (size_t i = 0; i < sizeof(rgba); i += 4) {
            rgba[i + 0] = 30;
            rgba[i + 1] = 120;
            rgba[i + 2] = 210;
            rgba[i + 3] = 255;
        }
    }

    CaptureSource Source() const noexcept override { return sourceKind; }
    bool SupportsReadback() const noexcept override { return supportsReadback; }
    uint64_t DeviceEpoch() const noexcept override { return epoch; }
    uint64_t LastSubmittedFrameId() const noexcept override { return frame; }

    Result<void> SubmitGpuCapture(const GpuCaptureRequest& req) override {
        ++submitCalls;
        if (activeTaskId != 0) {
            return Error{ErrorCode::InvalidState, "MockGpu", "busy"};
        }
        activeTaskId = req.taskId;
        pending = req;
        pollCalls = 0;
        ++frame;
        return {};
    }

    Result<Pixels> PollGpuCapture(uint64_t taskId) override {
        if (taskId != activeTaskId) {
            return Error{ErrorCode::InvalidHandle, "MockGpu", "bad ticket"};
        }
        if (pollCalls < pendingPollsBeforeReady) {
            ++pollCalls;
            return Error{ErrorCode::InvalidState, "MockGpu", "pending"};
        }
        const auto req = pending;
        activeTaskId = 0;
        pending = {};
        Pixels p{};
        p.frameId = frame;
        p.tick = req.simTick;
        p.deviceEpoch = req.expectedDeviceEpoch;
        p.width = 8;
        p.height = 8;
        p.rgba = {rgba, sizeof(rgba)};
        p.source = sourceKind;
        p.gpuReadback = true;
        p.sessionId = req.sessionId;
        p.worldEpoch = req.worldEpoch;
        p.inputSeq = req.inputSeq;
        p.domVersion = req.domVersion;
        p.stagingBytes = reportedStagingBytes;
        return p;
    }

    void CancelGpuCapture(uint64_t taskId) noexcept override {
        ++cancelCalls;
        if (activeTaskId == taskId) {
            activeTaskId = 0;
            pending = {};
        }
    }
};

uint64_t TestSingleSlotFrozenDomAndCost(AllocatorContext alloc) {
    Digest64 d;
    DeterministicClock clk{};

    // 1. Shared single-slot arbitration (software vs GPU), captureSource separation,
    //    frozen submit-time DOM/stateHash across in-flight Step + HotReload,
    //    same-epoch duplicate frame 41 rejection (including across ResetWithSeed),
    //    device-loss new-epoch frame 1 acceptance, 121-poll GPU timeout, Close() cancel & late ticket isolation.
    {
        BasicSurface swSurf;
        MockGpuSource gpuSrc;
        gpuSrc.reportedStagingBytes = 512u; // explicit device staging bytes

        Harness h;
        Config cfg{91, 77, BuildProfile::Development, 1, kAll, true, &swSurf, &swSurf, nullptr, &gpuSrc, "build-slot-v1",
                   {}, &DeterministicClock::Read, &clk};
        CHECK(h.probe.Open(alloc, cfg, 42).IsOk());

        // InspectSceneJson reports gpu_webgl2 + gpuReadback=true + inFlight=false.
        auto snapGpu = h.probe.InspectSceneJson(h.Next());
        CHECK(snapGpu.IsOk() &&
              strstr(snapGpu.Value().TryCStr(),
                     "\"capture\":{\"source\":\"gpu_webgl2\",\"gpuReadback\":true,\"inFlight\":false}") != nullptr);

        // 1a. Software capture occupies single slot -> GPU capture rejected without clobbering software ticket!
        swSurf.pendingBeforeReady = 1;
        const auto swTk = h.Next();
        CHECK(h.probe.CaptureFramePng(swTk, 720).IsOk());
        CHECK(h.probe.Stats().inFlightCaptures == 1u);
        CHECK(h.probe.CaptureFrameGpu(h.Next(), 720).Code() == ErrorCode::InvalidState);
        CHECK(gpuSrc.submitCalls == 0);
        // Wrong CompleteGpuFrame on software ticket rejected and preserves software ticket!
        CHECK(h.probe.CompleteGpuFrame(swTk).Code() == ErrorCode::UnsupportedPlatform);
        CHECK(h.probe.CompleteFrame(swTk).Code() == ErrorCode::InvalidState); // pending poll #1
        auto swFrame = h.probe.CompleteFrame(swTk);
        CHECK(swFrame.IsOk() && swFrame.Value().source == CaptureSource::SoftwareOffscreen &&
              !swFrame.Value().gpuReadback && swFrame.Value().metrics.timingsAvailable &&
              swFrame.Value().metrics.sourcePixelBytes == 32u * 16u * 4u &&
              swFrame.Value().metrics.pngOutputBytes == swFrame.Value().png.Size() &&
              swFrame.Value().metrics.peakObservationBytes ==
                  swFrame.Value().metrics.sourcePixelBytes + swFrame.Value().metrics.pngOutputBytes);
        CHECK(h.probe.Stats().inFlightCaptures == 0u);

        // 1b. Software same-epoch duplicate frame rejection (e.g. frame 41 repeated in epoch 5) & new-epoch frame 1!
        swSurf.pendingBeforeReady = 0;
        swSurf.frame = 40; // next Submit increments to 41
        const auto sw41 = h.Next();
        CHECK(h.probe.CaptureFramePng(sw41, 720).IsOk());
        auto frSw41 = h.probe.CompleteFrame(sw41);
        CHECK(frSw41.IsOk() && frSw41.Value().frameId == 41u);
        swSurf.frame = 40; // attempt duplicate frame 41 in SAME epoch 5!
        const auto swDup = h.Next();
        CHECK(h.probe.CaptureFramePng(swDup, 720).IsOk());
        CHECK(h.probe.CompleteFrame(swDup).Code() == ErrorCode::VersionMismatch);
        // After DeviceLost (epoch 5 -> 6), frame 1 is accepted!
        ++swSurf.epoch;
        swSurf.frame = 0; // next Submit increments to 1
        const auto swNew1 = h.Next();
        CHECK(h.probe.CaptureFramePng(swNew1, 720).IsOk());
        auto frSwNew1 = h.probe.CompleteFrame(swNew1);
        CHECK(frSwNew1.IsOk() && frSwNew1.Value().deviceEpoch == 6u && frSwNew1.Value().frameId == 1u);

        // 1c. GPU capture occupies single slot -> software capture rejected, AND submit-time DOM/stateHash frozen
        //     while simulation steps & HUD hot-reloads during pending readback!
        Injection hit1{1, Action::Hit};
        CHECK(h.probe.InjectInput(h.Next(), {&hit1, 1}).IsOk());
        auto step1 = h.probe.StepHeadless(h.Next(), 1);
        CHECK(step1.ok && step1.endTick == 1);
        const uint64_t hashAtTick1 = step1.stateHash;

        gpuSrc.pendingPollsBeforeReady = 2;
        gpuSrc.frame = 40; // next submit becomes frame 41
        const auto gpuTk1 = h.Next();
        CHECK(h.probe.CaptureFrameGpu(gpuTk1, 720).IsOk());
        CHECK(h.probe.Stats().inFlightCaptures == 1u);
        // Software capture rejected while GPU slot is busy!
        CHECK(h.probe.CaptureFramePng(h.Next(), 720).Code() == ErrorCode::InvalidState);
        // First pending poll yields control without advancing tick.
        CHECK(h.probe.CompleteGpuFrame(gpuTk1).Code() == ErrorCode::InvalidState);
        CHECK(h.probe.Info().currentTick == 1u);

        // Advance simulation AND hot-reload HUD layout + rule WHILE gpuTk1 is still pending!
        FileUpdate hotPatch[2] = {{kGameDas, kScriptFactor4}, {kHudRcss, "#hit { left: 14px; }"}};
        const auto hrReq = h.Next();
        CHECK(h.probe.HotReload(hrReq, h.probe.Info().bundleDigest, {hotPatch, 2}).IsOk());
        CHECK(h.probe.CommitBoundary(hrReq).IsOk());
        Injection hit2{2, Action::Hit};
        CHECK(h.probe.InjectInput(h.Next(), {&hit2, 1}).IsOk());
        auto step2 = h.probe.StepHeadless(h.Next(), 1);
        CHECK(step2.ok && step2.endTick == 2 && step2.stateHash != hashAtTick1);

        // Second pending poll yields, third completes -> MUST return tick=1, hashAtTick1, score="1", hit.x=2!
        CHECK(h.probe.CompleteGpuFrame(gpuTk1).Code() == ErrorCode::InvalidState);
        auto gpuFrame1 = h.probe.CompleteGpuFrame(gpuTk1);
        CHECK(gpuFrame1.IsOk());
        const auto& f1 = gpuFrame1.Value();
        CHECK(f1.frameId == 41u && f1.tick == 1u && f1.stateHash == hashAtTick1);
        CHECK(StringView(f1.buildId) == "build-slot-v1");
        CHECK(f1.frozenDom.valid && f1.frozenDom.elements.Size() == 2u);
        CHECK(StringView(f1.frozenDom.elements.Data()[0].id) == "score");
        CHECK(StringView(f1.frozenDom.elements.Data()[0].text) == "1");
        CHECK(StringView(f1.frozenDom.elements.Data()[1].id) == "hit");
        CHECK(f1.frozenDom.elements.Data()[1].x == 2); // NOT 14 from tick 2!
        // Verify observation overhead accounting: 4WH + PNG + staging + timings!
        const uint64_t expectedSrcBytes = 8u * 8u * 4u;
        CHECK(f1.metrics.sourceWidth == 8u && f1.metrics.sourceHeight == 8u);
        CHECK(f1.metrics.sourcePixelBytes == expectedSrcBytes);
        CHECK(f1.metrics.pngOutputBytes == f1.png.Size());
        CHECK(f1.metrics.deviceStagingBytes == 512u);
        CHECK(f1.metrics.peakObservationBytes == expectedSrcBytes + f1.png.Size() + 512u);
        CHECK(f1.metrics.pollCount == 3u);
        CHECK(f1.metrics.timingsAvailable && f1.metrics.submitDurationNs > 0 && f1.metrics.waitDurationNs > 0 &&
              f1.metrics.encodeDurationNs > 0);
        d.U64(f1.stateHash);
        d.U64(f1.metrics.peakObservationBytes);

        // Next capture confirms new tick=2, new stateHash, new score="5", new hit.x=14!
        gpuSrc.pendingPollsBeforeReady = 0;
        const auto gpuTk2 = h.Next();
        CHECK(h.probe.CaptureFrameGpu(gpuTk2, 720).IsOk());
        auto gpuFrame2 = h.probe.CompleteGpuFrame(gpuTk2);
        CHECK(gpuFrame2.IsOk());
        CHECK(gpuFrame2.Value().frameId == 42u && gpuFrame2.Value().tick == 2u &&
              gpuFrame2.Value().stateHash == step2.stateHash &&
              StringView(gpuFrame2.Value().frozenDom.elements.Data()[0].text) == "5" &&
              gpuFrame2.Value().frozenDom.elements.Data()[1].x == 14);

        // 1d. GPU same-epoch duplicate frame 41 rejected BOTH before AND after ResetWithSeed!
        gpuSrc.frame = 40; // tries to submit frame 41 on SAME epoch 5
        CHECK(h.probe.CaptureFrameGpu(h.Next(), 720).Code() == ErrorCode::InvalidState);
        CHECK(gpuSrc.activeTaskId == 0u);
        CHECK(h.probe.ResetWithSeed(h.Next(), 42).IsOk()); // worldEpoch -> 2, SAME deviceEpoch 5
        gpuSrc.frame = 40; // still tries frame 41 on epoch 5 after reset!
        CHECK(h.probe.CaptureFrameGpu(h.Next(), 720).Code() == ErrorCode::InvalidState);
        CHECK(gpuSrc.activeTaskId == 0u);

        // After DeviceLost (epoch 5 -> 6), frame 1 is accepted!
        ++gpuSrc.epoch;
        gpuSrc.frame = 0;
        const auto gpuNew1 = h.Next();
        CHECK(h.probe.CaptureFrameGpu(gpuNew1, 720).IsOk());
        auto frGpuNew1 = h.probe.CompleteGpuFrame(gpuNew1);
        CHECK(frGpuNew1.IsOk() && frGpuNew1.Value().deviceEpoch == 6u && frGpuNew1.Value().frameId == 1u);

        // 1e. GPU 120-poll timeout -> 121st poll cancels on GPU provider & recovers cleanly!
        gpuSrc.pendingPollsBeforeReady = 200;
        const unsigned cancelsBeforeTimeout = gpuSrc.cancelCalls;
        const auto gpuTout = h.Next();
        CHECK(h.probe.CaptureFrameGpu(gpuTout, 720).IsOk());
        for (unsigned i = 0; i < 120; ++i) {
            CHECK(h.probe.CompleteGpuFrame(gpuTout).Code() == ErrorCode::InvalidState);
        }
        CHECK(gpuSrc.cancelCalls == cancelsBeforeTimeout && gpuSrc.activeTaskId == gpuTout.requestId);
        CHECK(h.probe.CompleteGpuFrame(gpuTout).Code() == ErrorCode::Canceled);
        CHECK(gpuSrc.cancelCalls == cancelsBeforeTimeout + 1 && gpuSrc.activeTaskId == 0u &&
              h.probe.Stats().inFlightCaptures == 0u);
        // Recovery capture after GPU timeout succeeds!
        gpuSrc.pendingPollsBeforeReady = 0;
        const auto gpuRec = h.Next();
        CHECK(h.probe.CaptureFrameGpu(gpuRec, 720).IsOk() && h.probe.CompleteGpuFrame(gpuRec).IsOk());

        // 1f. Explicit Close() cancels in-flight GPU capture & late ticket NEVER affects reopened session!
        gpuSrc.pendingPollsBeforeReady = 5;
        const unsigned cancelsBeforeClose = gpuSrc.cancelCalls;
        const auto staleCloseTk = h.Next();
        CHECK(h.probe.CaptureFrameGpu(staleCloseTk, 720).IsOk());
        CHECK(h.probe.Close().IsOk());
        CHECK(gpuSrc.cancelCalls == cancelsBeforeClose + 1 && gpuSrc.activeTaskId == 0u);
        CHECK(h.probe.Stats().inFlightCaptures == 0u);
        CHECK(h.probe.CompleteGpuFrame(staleCloseTk).Code() == ErrorCode::InvalidHandle);

        // Reopen with new sessionId=92 -> start new GPU capture -> staleCloseTk MUST NOT disturb it!
        gpuSrc.pendingPollsBeforeReady = 0;
        Config cfgNew = cfg;
        cfgNew.sessionId = 92;
        CHECK(h.probe.Open(alloc, cfgNew, 42).IsOk());
        const auto reopened = h.probe.Info();
        CHECK(reopened.sessionId == 92u && reopened.worldEpoch > staleCloseTk.worldEpoch);
        // Opening a new session does not reset worldEpoch. Reject the old epoch
        // without consuming the first request ID or touching the capture provider.
        const Request staleEpoch{92, 1, 1};
        const unsigned submitsBefore = gpuSrc.submitCalls;
        CHECK(h.probe.CaptureFrameGpu(staleEpoch, 720).Code() == ErrorCode::InvalidHandle);
        CHECK(gpuSrc.submitCalls == submitsBefore && h.probe.Stats().inFlightCaptures == 0u);
        const Request newTk{92, reopened.worldEpoch, 1};
        CHECK(h.probe.CaptureFrameGpu(newTk, 720).IsOk());
        CHECK(h.probe.CompleteGpuFrame(staleCloseTk).Code() == ErrorCode::InvalidHandle);
        CHECK(h.probe.CompleteGpuFrame(staleEpoch).Code() == ErrorCode::InvalidHandle);
        CHECK(h.probe.Stats().inFlightCaptures == 1u);
        auto newFr = h.probe.CompleteGpuFrame(newTk);
        CHECK(newFr.IsOk() && newFr.Value().sessionId == 92u && newFr.Value().worldEpoch == reopened.worldEpoch);
        d.U64(h.probe.Stats().completedCaptures);
    }

    // 2. Explicit CaptureFrameGpu without real GPU capability -> UnsupportedPlatform, ZERO software fallback!
    {
        BasicSurface swOnly;
        Harness h;
        Config cfg{91, 77, BuildProfile::Development, 1, kAll, true, &swOnly, &swOnly, nullptr, nullptr};
        CHECK(h.probe.Open(alloc, cfg, 5).IsOk());
        CHECK(h.probe.CaptureFrameGpu(h.Next(), 720).Code() == ErrorCode::UnsupportedPlatform);
        CHECK(swOnly.submitCount == 0);
        auto snap = h.probe.InspectSceneJson(h.Next());
        CHECK(snap.IsOk() &&
              strstr(snap.Value().TryCStr(),
                     "\"capture\":{\"source\":\"software_offscreen\",\"gpuReadback\":false,\"inFlight\":false}") !=
                  nullptr);
        // Without clockNs, timingsAvailable MUST be false (never faked).
        swOnly.pendingBeforeReady = 0;
        const auto tk = h.Next();
        CHECK(h.probe.CaptureFramePng(tk, 720).IsOk());
        auto fr = h.probe.CompleteFrame(tk);
        CHECK(fr.IsOk() && !fr.Value().metrics.timingsAvailable && !h.probe.Stats().lastCompleted.timingsAvailable);
    }

    // 3. OOM during CaptureFrameGpu (frozen DOM alloc) & CompleteGpuFrame (PNG alloc) -> zero leak & clean recovery!
    {
        FaultInjectingAllocator faultAlloc;
        BasicSurface domSurf;
        MockGpuSource gpuSrc;
        Harness h;
        Config cfg{91, 77, BuildProfile::Development, 1, kAll, true, &domSurf, nullptr, nullptr, &gpuSrc};
        CHECK(h.probe.Open(faultAlloc.Context(), cfg, 42).IsOk());

        // OOM on frozen DOM copy during SubmitGpuLocked -> fails BEFORE SubmitGpuCapture, slot stays free!
        faultAlloc.ArmFailAt(1);
        CHECK(h.probe.CaptureFrameGpu(h.Next(), 720).Code() == ErrorCode::OutOfMemory);
        faultAlloc.Disarm();
        CHECK(gpuSrc.submitCalls == 0 && h.probe.Stats().inFlightCaptures == 0u);

        // OOM during PNG encode inside CompleteGpuFrame -> fails cleanly, frees frozen DOM, slot stays free!
        const auto tkOom = h.Next();
        CHECK(h.probe.CaptureFrameGpu(tkOom, 720).IsOk());
        faultAlloc.ArmFailAt(1);
        CHECK(h.probe.CompleteGpuFrame(tkOom).Code() == ErrorCode::OutOfMemory);
        faultAlloc.Disarm();
        CHECK(h.probe.Stats().inFlightCaptures == 0u);

        // Immediate retry after both OOMs succeeds cleanly, and dropping the archived Frame returns allocation balance to 0!
        {
            const auto tkOk = h.Next();
            CHECK(h.probe.CaptureFrameGpu(tkOk, 720).IsOk());
            auto frOk = h.probe.CompleteGpuFrame(tkOk);
            CHECK(frOk.IsOk() && frOk.Value().frozenDom.valid && frOk.Value().frozenDom.elements.Size() == 2u);
        }
        CHECK(h.probe.Close().IsOk());
        CHECK(faultAlloc.ActiveCount() == 0 && faultAlloc.ActiveBytes() == 0);
        d.U64(faultAlloc.InjectedFailures());
    }
    return d.value;
}

// ============================================================================
// Group 13: Generic Runtime/World State Inspection (Zero Hardcoded Demo Fields)
// ============================================================================
struct GenericRuntimeWorldSource final : WorldStateSource {
    uint64_t tick = 240u;
    uint64_t worldKey = UINT64_C(0x0000000000040007);
    uint64_t stateHash = UINT64_C(0x9F4A21C8B703D102);
    uint64_t revision = 9u;
    uint64_t inputAccepted = 18u;
    uint64_t inputConsumed = 17u;
    uint64_t inputLastSequence = 55u;
    const char* lastHitId = "btn_start";
    bool includeOptionalStats = true;
    LocalProbe* reenterProbe = nullptr;
    unsigned reenterAttempts = 0u;
    unsigned reenterRejections = 0u;

    ObservedField heroFields[6]{};
    ObservedField bossFields[2]{};
    ObservedEntity entities[3]{};

    WorldSnapshotView QueryWorld() override {
        if (reenterProbe != nullptr) {
            const uint64_t ep = reenterProbe->Info().worldEpoch;
            ++reenterAttempts;
            if (!reenterProbe->InspectSceneJson({95, ep, 91001})) {
                ++reenterRejections;
            }
            ++reenterAttempts;
            if (!reenterProbe->CaptureFrameGpu({95, ep, 91002}, 64)) {
                ++reenterRejections;
            }
        }

        heroFields[0] = ObservedField::Int("hp", 85);
        heroFields[1] = ObservedField::Int("big_id", INT64_C(5000000000));
        heroFields[2] = ObservedField::Number("speed", 4.25);
        heroFields[3] = ObservedField::Bool("alive", true);
        heroFields[4] = ObservedField::Text("weapon", "laser\"v2");
        heroFields[5] = ObservedField::Number("nan_metric", static_cast<double>(NAN));

        bossFields[0] = ObservedField::Int("phase", 2);
        bossFields[1] = ObservedField::Null("target");

        entities[0] = {UINT64_C(0x0100000100000011), "Hero", "ally", 360.5, 1100.25, true,
                       344.0, 1084.0, 376.0, 1116.0, {heroFields, 6u}};
        entities[1] = {UINT64_C(0x0100000100000022), "Boss_Alpha", "enemy", 120.0, 48.0, false,
                       0.0, 0.0, 0.0, 0.0, {bossFields, 2u}};
        entities[2] = {UINT64_C(0x0100000100000033), {}, {}, -12.5, 0.0, false,
                       0.0, 0.0, 0.0, 0.0, {}};

        WorldSnapshotView view{};
        view.tick = tick;
        view.worldKey = worldKey;
        view.stateHash = stateHash;
        view.revision = revision;
        view.inputAccepted = inputAccepted;
        view.inputConsumed = inputConsumed;
        view.inputLastSequence = inputLastSequence;
        view.lastHitElementId = lastHitId ? StringView(lastHitId) : StringView{};
        view.stats.aliveEntities = 3u;
        if (includeOptionalStats) {
            view.stats.drawCalls = Optional<uint32_t>(7u);
            view.stats.batchBreaks = Optional<uint32_t>(2u);
            view.stats.cpuFrameMs = Optional<double>(1.84);
            view.stats.scriptHeapBytes = Optional<uint64_t>(65536u);
            view.stats.deferredOverflowCount = Optional<uint32_t>(0u);
            view.stats.droppedBacklogSeconds = Optional<double>(0.0);
        }
        view.entities = {entities, 3u};
        return view;
    }
};

struct CustomButtonSurface final : Presentation {
    Element elements[2]{};
    Layout Query(ViewState state) override {
        elements[0] = {"title", "span", "Arena", 0, 0, 32, 6, true, false};
        elements[1] = {"btn_fire", "button", "Fire", 4, 8, 12, 6, true, true};
        return {32, 16, 1, state.revision, {elements, 2u}};
    }
};

uint64_t TestGenericWorldInspection(AllocatorContext alloc) {
    Digest64 d;

    // 1. Generic external WorldStateSource inspection: multiple entities, typed observed fields,
    //    real stats vs honest nulls, dynamic lastHit, zero hardcoded demo "Player"/"score"/"hit".
    {
        GenericRuntimeWorldSource worldSrc;
        CustomButtonSurface domSurf;
        MockGpuSource gpuSrc;
        DeterministicClock clk{};

        LocalProbe probe;
        Config cfg{95, 88, BuildProfile::Development, 1, kAll, true, &domSurf, nullptr, nullptr, &gpuSrc,
                   "build-generic-v1", {}, &DeterministicClock::Read, &clk, &worldSrc};
        auto opened = probe.Open(alloc, cfg, 777);
        CHECK(opened.IsOk());
        CHECK(opened.Value().worldKey == worldSrc.worldKey);
        CHECK(opened.Value().currentTick == 240u);
        CHECK(probe.Player().world == 0 && probe.Player().local.raw == 0);

        auto snap = probe.InspectSceneJson({95, 1, 1});
        CHECK(snap.IsOk());
        const char* js = snap.Value().TryCStr();
        // Zero hardcoded demo fields!
        CHECK(strstr(js, "\"Player\"") == nullptr);
        CHECK(strstr(js, "\"score\"") == nullptr);
        CHECK(strstr(js, "\"lastHit\":\"hit\"") == nullptr);
        // Generic runtime state fields present & exact!
        CHECK(strstr(js, "\"worldKey\":\"0x0000000000040007\"") != nullptr);
        CHECK(strstr(js, "\"tick\":\"240\"") != nullptr);
        CHECK(strstr(js, "\"stateHash\":\"0x9f4a21c8b703d102\"") != nullptr);
        CHECK(strstr(js, "\"lastHit\":\"btn_start\"") != nullptr);
        CHECK(strstr(js, "\"aliveEntities\":3") != nullptr);
        CHECK(strstr(js, "\"drawCalls\":7") != nullptr);
        CHECK(strstr(js, "\"batchBreaks\":2") != nullptr);
        CHECK(strstr(js, "\"cpuFrameMs\":1.84") != nullptr);
        CHECK(strstr(js, "\"scriptHeapBytes\":\"65536\"") != nullptr);
        CHECK(strstr(js, "\"deferredOverflowCount\":0") != nullptr);
        CHECK(strstr(js, "\"droppedBacklogSeconds\":0") != nullptr);
        CHECK(strstr(js, "\"name\":\"Hero\",\"tag\":\"ally\",\"position2d\":[360.5,1100.25]") != nullptr);
        CHECK(strstr(js, "\"aabb2d\":[344,1084,376,1116]") != nullptr);
        CHECK(strstr(js, "\"hp\":85,\"big_id\":5000000000,\"speed\":4.25,\"alive\":true,"
                         "\"weapon\":\"laser\\u0022v2\",\"nan_metric\":null") != nullptr);
        CHECK(strstr(js, "\"name\":\"Boss_Alpha\",\"tag\":\"enemy\",\"position2d\":[120,48],\"aabb2d\":null,"
                         "\"observed\":{\"phase\":2,\"target\":null}") != nullptr);
        CHECK(strstr(js, "\"name\":null,\"tag\":null,\"position2d\":[-12.5,0],\"aabb2d\":null,\"observed\":{}") !=
              nullptr);
        d.Str(snap.Value().View());

        // Partial stats honesty: unset Optional stats emit null.
        worldSrc.includeOptionalStats = false;
        worldSrc.lastHitId = nullptr;
        auto snapNull = probe.InspectSceneJson({95, 1, 2});
        CHECK(snapNull.IsOk());
        const char* jsNull = snapNull.Value().TryCStr();
        CHECK(strstr(jsNull, "\"lastHit\":null") != nullptr);
        CHECK(strstr(jsNull, "\"drawCalls\":null,\"batchBreaks\":null,\"cpuFrameMs\":null,"
                             "\"scriptHeapBytes\":null,\"deferredOverflowCount\":null,"
                             "\"droppedBacklogSeconds\":null") != nullptr);
        d.Str(snapNull.Value().View());

        // External world source is read-only for mutation primitives.
        CHECK(probe.StepHeadless({95, 1, 3}, 1).error.code == ErrorCode::UnsupportedPlatform);
        Injection inj{241, Action::Hit};
        CHECK(probe.InjectInput({95, 1, 4}, {&inj, 1}).Code() == ErrorCode::UnsupportedPlatform);
        FileUpdate upd{kGameDas, kScriptFactor4};
        CHECK(probe.HotReload({95, 1, 5}, 88, {&upd, 1}).Code() == ErrorCode::UnsupportedPlatform);
        CHECK(probe.Destroy({95, 1, 6}, {}).Code() == ErrorCode::UnsupportedPlatform);

        // GPU capture freezes submit-time external world state across in-flight mutation!
        worldSrc.includeOptionalStats = true;
        gpuSrc.pendingPollsBeforeReady = 1u;
        const Request capReq{95, 1, 7};
        CHECK(probe.CaptureFrameGpu(capReq, 720).IsOk());
        CHECK(probe.CompleteGpuFrame(capReq).Code() == ErrorCode::InvalidState);

        // Mutate external world while readback is pending.
        worldSrc.tick = 245u;
        worldSrc.stateHash = UINT64_C(0x1111222233334444);
        worldSrc.inputLastSequence = 99u;
        worldSrc.revision = 15u;

        auto fr = probe.CompleteGpuFrame(capReq);
        CHECK(fr.IsOk());
        CHECK(fr.Value().tick == 240u && fr.Value().worldKey == worldSrc.worldKey &&
              fr.Value().stateHash == UINT64_C(0x9F4A21C8B703D102) && fr.Value().inputSeq == 55u &&
              fr.Value().frozenDom.valid && fr.Value().frozenDom.elements.Size() == 2u &&
              StringView(fr.Value().frozenDom.elements.Data()[1].id) == "btn_fire");
        d.U64(fr.Value().stateHash);

        // Reentrancy guard during WorldStateSource::QueryWorld().
        worldSrc.reenterProbe = &probe;
        auto snapRe = probe.InspectSceneJson({95, 1, 8});
        worldSrc.reenterProbe = nullptr;
        CHECK(snapRe.IsOk() && worldSrc.reenterAttempts == 2u && worldSrc.reenterRejections == 2u);

        // ResetWithSeed cancels in-flight capture and bumps worldEpoch cleanly.
        gpuSrc.pendingPollsBeforeReady = 5u;
        const unsigned cancelsBefore = gpuSrc.cancelCalls;
        CHECK(probe.CaptureFrameGpu({95, 1, 9}, 720).IsOk());
        CHECK(probe.ResetWithSeed({95, 1, 10}, 999).IsOk());
        CHECK(probe.Info().worldEpoch == 2u && gpuSrc.cancelCalls == cancelsBefore + 1u);
        CHECK(probe.Close().IsOk());
    }

    // 2. Standalone DOM hit-testing dynamically records ANY clickable element's id (no hardcoded "hit").
    {
        CustomButtonSurface btnSurf;
        Harness h;
        Config cfg{91, 77, BuildProfile::Development, 1, kAll, true, &btnSurf, nullptr, nullptr};
        CHECK(h.probe.Open(alloc, cfg, 19).IsOk());
        Injection clickFire{1, Action::Click, 8, 10};
        CHECK(h.probe.InjectInput(h.Next(), {&clickFire, 1}).IsOk());
        CHECK(h.probe.StepHeadless(h.Next(), 1).ok);
        auto snap = h.probe.InspectSceneJson(h.Next());
        CHECK(snap.IsOk() && strstr(snap.Value().TryCStr(), "\"lastHit\":\"btn_fire\"") != nullptr);
        d.Str(snap.Value().View());
    }

    // 3. OOM during InspectSceneJson with external WorldStateSource leaves 0 leaks.
    {
        FaultInjectingAllocator faultAlloc;
        GenericRuntimeWorldSource worldSrc;
        LocalProbe probe;
        Config cfg{96, 88, BuildProfile::Development, 1, kAll, true, nullptr, nullptr, nullptr, nullptr,
                   "build-oom-gen", {}, nullptr, nullptr, &worldSrc};
        CHECK(probe.Open(faultAlloc.Context(), cfg, 1).IsOk());
        uint64_t reqSeq = 1;
        unsigned ooms = 0;
        for (uint64_t failAt = 1; failAt <= 8; ++failAt) {
            faultAlloc.ArmFailAt(failAt);
            auto r = probe.InspectSceneJson({96, 1, reqSeq++});
            faultAlloc.Disarm();
            if (r.IsOk()) {
                break;
            }
            ++ooms;
            CHECK(r.Code() == ErrorCode::OutOfMemory);
        }
        CHECK(ooms >= 1u);
        CHECK(probe.InspectSceneJson({96, 1, reqSeq++}).IsOk());
        CHECK(probe.Close().IsOk());
        CHECK(faultAlloc.ActiveCount() == 0 && faultAlloc.ActiveBytes() == 0);
        d.U64(ooms);
    }

    return d.value;
}

} // namespace

int main(int argc, char** argv) {
    const bool emitSamples = (argc == 2 && strcmp(argv[1], "--samples") == 0);
    if (argc > 2 || (argc == 2 && !emitSamples)) {
        fprintf(stderr, "usage: harden_ai_probe_runner [--samples]\n");
        return 2;
    }

    HeapAllocator heap;
    Digest64 overall;
    struct GroupEntry {
        const char* name;
        uint64_t hash;
    };
    GroupEntry groups[13]{};
    unsigned count = 0;

    auto runGroup = [&](const char* name, uint64_t hash) {
        const uint64_t activeCount = heap.ActiveCount();
        const uint64_t activeBytes = heap.ActiveBytes();
        CHECK(activeCount == 0 && activeBytes == 0);
        groups[count++] = {name, hash};
        overall.Str(name);
        overall.U64(hash);
        if (!emitSamples) {
            printf("GROUP %s hash=%016llx active_count=%llu active_bytes=%llu\n",
                   name,
                   static_cast<unsigned long long>(hash),
                   static_cast<unsigned long long>(activeCount),
                   static_cast<unsigned long long>(activeBytes));
        }
    };

    runGroup("session_isolation", TestSessionIsolation(heap.Context()));
    runGroup("reentrancy_isolation", TestReentrancyIsolation(heap.Context()));
    runGroup("compile_check_fuzz", TestCompileCheckFuzz(heap.Context()));
    runGroup("determinism_stepping", TestDeterminismStepping(heap.Context()));
    runGroup("input_isolation", TestInputIsolation(heap.Context()));
    runGroup("inspect_json_dom", TestInspectJsonDom(heap.Context(), emitSamples));
    runGroup("capture_timeout_recovery", TestCaptureTimeoutRecovery(heap.Context(), emitSamples));
    runGroup("hotreload_recovery", TestHotReloadRecovery(heap.Context()));
    runGroup("error_classification_and_recovery", TestErrorClassificationAndRecovery(heap.Context()));
    runGroup("oom_fault_injection", TestOomFaultInjection());
    runGroup("c23_diagnostics_readonly", TestC23DiagnosticsReadOnly(heap.Context(), emitSamples));
    runGroup("single_slot_frozen_dom_and_cost", TestSingleSlotFrozenDomAndCost(heap.Context()));
    runGroup("generic_world_inspection", TestGenericWorldInspection(heap.Context()));

    const uint64_t leaks = heap.ActiveCount() + heap.ActiveBytes() +
                           heap.CrossContextDeallocationCount() + heap.InvalidDeallocationCount();
    if (!emitSamples) {
        printf("SUMMARY groups=%u checks=%llu failures=%llu leaks=%llu overall_hash=%016llx\n",
               count,
               static_cast<unsigned long long>(g_checks),
               static_cast<unsigned long long>(g_failures),
               static_cast<unsigned long long>(leaks),
               static_cast<unsigned long long>(overall.value));
        printf("ACTIVE count=%llu bytes=%llu\n",
               static_cast<unsigned long long>(heap.ActiveCount()),
               static_cast<unsigned long long>(heap.ActiveBytes()));
    }
    return (g_failures == 0 && leaks == 0) ? 0 : 1;
}
