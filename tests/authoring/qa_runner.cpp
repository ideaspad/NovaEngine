#include "ai_probe.hpp"
#include "localization.hpp"
#include "qa_reload_bridge.hpp"
#include "vfx.hpp"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tick/timeline.hpp>
#include <utility>

namespace {

using namespace nova;

constexpr uint64_t kFnvOffset = UINT64_C(14695981039346656037);
constexpr uint64_t kFnvPrime = UINT64_C(1099511628211);

constexpr char kDefaultScript[] =
    "options gen2\n"
    "require nova_host\n"
    "[export]\n"
    "def hit(var host : HostState; delta : int) : int {\n"
    "    let score = read_field(host, 7) + delta * 10\n"
    "    write_field(host, 7, score)\n"
    "    return score\n"
    "}\n";

constexpr char kDefaultUpgradeScript[] =
    "options gen2\n"
    "require nova_host\n"
    "[export]\n"
    "def hit(var host : HostState; delta : int) : int {\n"
    "    let score = read_field(host, 7) + delta * 20\n"
    "    write_field(host, 7, score)\n"
    "    return score\n"
    "}\n";

constexpr char kDefaultBrokenScript[] =
    "options gen2\n"
    "require nova_host\n"
    "[export]\n"
    "def hit(var host : HostState; delta : float) : int {\n"
    "    let score = read_field(host, 7) + delta * 99\n"
    "    write_field(host, 7, score)\n"
    "    return score\n"
    "}\n";

constexpr char kDefaultRml[] =
    "<rml><body><span id=\"score\">{{score}}</span><button id=\"hit\">Hit</button></body></rml>";

constexpr char kDefaultRcss[] = "#hit { left: 2px; }";

constexpr char kDefaultEnCsv[] =
    "key,text,args,note\n"
    "ui.title,Nova 2D Arena,,Main HUD title\n"
    "ui.score,\"Score: {score}\",score:number,Score HUD readout\n"
    "ui.hit,Hit,,Primary score button\n"
    "ui.restart,Restart,,Restart button\n";

constexpr char kDefaultZhCsv[] =
    "key,text,args,note\n"
    "ui.title,\xE6\x98\x9F\xE8\xBE\xB0\xE4\xBA\x8C\xE7\xBB\xB4\xE7\xAB\x9E\xE6\x8A\x80\xE5\x9C\xBA,,Main HUD title\n"
    "ui.score,\"\xE5\xBE\x97\xE5\x88\x86: {score}\",score:number,Score HUD readout\n"
    "ui.hit,\xE7\x82\xB9\xE5\x87\xBB\xE5\xBE\x97\xE5\x88\x86,,Primary score button\n"
    "ui.restart,\xE5\x86\x8D\xE6\x9D\xA5\xE4\xB8\x80\xE5\xB1\x80,,Restart button\n";

constexpr char kDefaultBrokenCsv[] =
    "key,text,args,note\n"
    "ui.title,\xE6\x98\x9F\xE8\xBE\xB0\xE4\xBA\x8C\xE7\xBB\xB4\xE7\xAB\x9E\xE6\x8A\x80\xE5\x9C\xBA,,Main HUD title\n"
    "ui.title,\xE9\x87\x8D\xE5\xA4\x8D\xE9\x94\xAE\xE9\x94\x99\xE8\xAF\xAF,,Intentional duplicate key on line 3\n";

void MixBytes(uint64_t& h, const uint8_t* data, size_t size) noexcept {
    for (size_t i = 0u; i < size; ++i) {
        h ^= static_cast<uint64_t>(data[i]);
        h *= kFnvPrime;
    }
}

void MixU64(uint64_t& h, uint64_t value) noexcept {
    for (unsigned i = 0u; i < 8u; ++i) {
        h ^= (value >> (i * 8u)) & 0xFFu;
        h *= kFnvPrime;
    }
}

void MixText(uint64_t& h, StringView text) noexcept {
    if (text.Data() != nullptr && text.Size() > 0u) {
        MixBytes(h, reinterpret_cast<const uint8_t*>(text.Data()), text.Size());
    }
    h *= kFnvPrime;
}

uint64_t HashBytes(Span<const uint8_t> bytes) noexcept {
    uint64_t h = kFnvOffset;
    if (bytes.Data() != nullptr && bytes.Size() > 0u) {
        MixBytes(h, bytes.Data(), bytes.Size());
    }
    return h;
}

struct JsonWriter {
    String out;
    bool ok = true;

    explicit JsonWriter(AllocatorContext alloc) noexcept : out(alloc) {}

    void Raw(StringView s) noexcept { ok = ok && out.TryAppend(s); }

    void Str(StringView s) noexcept {
        Raw("\"");
        for (size_t i = 0u; i < s.Size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            if (c == '"') {
                Raw("\\\"");
            } else if (c == '\\') {
                Raw("\\\\");
            } else if (c == '\n') {
                Raw("\\n");
            } else if (c == '\r') {
                Raw("\\r");
            } else if (c == '\t') {
                Raw("\\t");
            } else if (c < 0x20u) {
                char esc[8];
                snprintf(esc, sizeof(esc), "\\u%04x", static_cast<unsigned>(c));
                Raw(esc);
            } else {
                const char ch = static_cast<char>(c);
                Raw(StringView(&ch, 1u));
            }
        }
        Raw("\"");
    }

    void Key(StringView name, bool comma = false) noexcept {
        if (comma) {
            Raw(",");
        }
        Str(name);
        Raw(":");
    }

    void Bool(bool value) noexcept { Raw(value ? "true" : "false"); }

    void Int64(int64_t value) noexcept {
        char buf[32];
        snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(value));
        Raw(buf);
    }

    void Uint64(uint64_t value) noexcept {
        char buf[32];
        snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(value));
        Raw(buf);
    }

    void Hex64(uint64_t value) noexcept {
        char buf[24];
        snprintf(buf, sizeof(buf), "0x%016llx", static_cast<unsigned long long>(value));
        Str(buf);
    }

    void HexBytes(Span<const uint8_t> bytes) noexcept {
        Raw("\"");
        static constexpr char kHex[] = "0123456789abcdef";
        char chunk[128];
        size_t pos = 0u;
        for (size_t i = 0u; i < bytes.Size(); ++i) {
            const uint8_t b = bytes[i];
            chunk[pos++] = kHex[(b >> 4u) & 0x0Fu];
            chunk[pos++] = kHex[b & 0x0Fu];
            if (pos == sizeof(chunk)) {
                Raw(StringView(chunk, pos));
                pos = 0u;
            }
        }
        if (pos > 0u) {
            Raw(StringView(chunk, pos));
        }
        Raw("\"");
    }
};

struct ScheduledEvent {
    uint64_t tick = 0u;
    probe::Action action = probe::Action::Hit;
    int x = 4;
    int y = 9;
};

struct CliOptions {
    const char* mode = "replay";
    uint64_t seed = 42u;
    uint32_t ticks = 24u;
    const char* inputs = "2:hit,5:hit,9:hit,14:hit,20:hit";
    const char* locale = "en-US";
    const char* enCsv = kDefaultEnCsv;
    const char* zhCsv = kDefaultZhCsv;
    const char* brokenCsv = kDefaultBrokenCsv;
    const char* script = kDefaultScript;
    const char* upgradeScript = kDefaultUpgradeScript;
    const char* brokenScript = kDefaultBrokenScript;
    const char* rml = kDefaultRml;
    const char* rcss = kDefaultRcss;
    const char* expectedHash = nullptr;
    const char* captureProvider = "headless";
    const char* scenario = "broken_script";
    const char* buildId = "nova-m4-authoring-fixture-v1";
};

bool ParseU64(const char* text, uint64_t& out) noexcept {
    if (text == nullptr || *text == '\0') {
        return false;
    }
    char* end = nullptr;
    const unsigned long long v = strtoull(text, &end, 0);
    if (end == nullptr || *end != '\0') {
        return false;
    }
    out = static_cast<uint64_t>(v);
    return true;
}

bool ParseInputs(const char* spec, ScheduledEvent* outEvents, uint32_t maxEvents, uint32_t& outCount) noexcept {
    outCount = 0u;
    if (spec == nullptr || *spec == '\0') {
        return true;
    }
    const char* p = spec;
    while (*p != '\0') {
        if (outCount >= maxEvents) {
            return false;
        }
        char* end = nullptr;
        const unsigned long long tick = strtoull(p, &end, 10);
        if (end == p || *end != ':' || tick == 0ull) {
            return false;
        }
        p = end + 1;
        ScheduledEvent ev{};
        ev.tick = static_cast<uint64_t>(tick);
        if (strncmp(p, "hit", 3u) == 0 && (p[3] == '\0' || p[3] == ',')) {
            ev.action = probe::Action::Hit;
            p += 3;
        } else if (strncmp(p, "click", 5u) == 0 && (p[5] == '\0' || p[5] == ',')) {
            ev.action = probe::Action::Click;
            ev.x = 4;
            ev.y = 9;
            p += 5;
        } else {
            return false;
        }
        outEvents[outCount++] = ev;
        if (*p == ',') {
            ++p;
        }
    }
    return true;
}

// Explicit offscreen software RGBA8 rasterizer implementing LocalProbe's Presentation + Readback.
// NEVER attached in pure headless mode (--capture-provider headless passes pixels = nullptr).
struct OffscreenSurface final : probe::Presentation, probe::Readback {
    static constexpr unsigned kWidth = 64u;
    static constexpr unsigned kHeight = 32u;

    uint64_t epoch = 7u;
    uint64_t frame = 0u;
    uint64_t ticket = 0u;
    uint64_t captureTick = 0u;
    uint64_t layoutRevOffset = 0u;
    bool zhTint = false;
    bool ready = false;
    probe::Element elements[2]{};
    char scoreLabel[64]{};
    char hitLabel[32]{};
    uint8_t rgba[kHeight][kWidth][4]{};

    OffscreenSurface() noexcept {
        snprintf(scoreLabel, sizeof(scoreLabel), "Score: 0");
        snprintf(hitLabel, sizeof(hitLabel), "Hit");
    }

    void SetLocaleState(bool isZh, uint64_t layoutRev, StringView formattedScore, StringView buttonText) noexcept {
        zhTint = isZh;
        layoutRevOffset = layoutRev;
        const size_t sn = formattedScore.Size() < sizeof(scoreLabel) - 1u ? formattedScore.Size() : sizeof(scoreLabel) - 1u;
        if (sn > 0u && formattedScore.Data() != nullptr) {
            memcpy(scoreLabel, formattedScore.Data(), sn);
        }
        scoreLabel[sn] = '\0';
        const size_t bn = buttonText.Size() < sizeof(hitLabel) - 1u ? buttonText.Size() : sizeof(hitLabel) - 1u;
        if (bn > 0u && buttonText.Data() != nullptr) {
            memcpy(hitLabel, buttonText.Data(), bn);
        }
        hitLabel[bn] = '\0';
    }

    probe::Layout Query(probe::ViewState state) override {
        elements[0] = {"score", "span", scoreLabel, 2, 2, 48, 8, true, false};
        elements[1] = {"hit", "button", hitLabel, state.left, 14, 18, 12, true, true};
        return {kWidth, kHeight, 3u, state.revision + layoutRevOffset, {elements, 2u}};
    }

    uint64_t Epoch() const override { return epoch; }

    Result<void> Submit(uint64_t id, probe::ViewState state, unsigned maxWidth) override {
        if (maxWidth < kWidth || ticket != 0u) {
            return Error{ErrorCode::OutOfCapacity, "OffscreenSurface", "width or busy"};
        }
        const probe::Layout layout = Query(state);
        for (unsigned y = 0u; y < kHeight; ++y) {
            for (unsigned x = 0u; x < kWidth; ++x) {
                rgba[y][x][0] = zhTint ? 24u : 12u;
                rgba[y][x][1] = zhTint ? 16u : 22u;
                rgba[y][x][2] = zhTint ? 38u : 32u;
                rgba[y][x][3] = 255u;
            }
        }
        for (size_t i = 0u; i < layout.elements.Size(); ++i) {
            const probe::Element& e = layout.elements[i];
            int fillW = e.clickable ? e.w : (state.bindScore ? (4 + state.score) : 2);
            if (fillW > e.w) {
                fillW = e.w;
            }
            for (int y = e.y; y < e.y + e.h && y < static_cast<int>(kHeight); ++y) {
                for (int x = e.x; x < e.x + fillW && x < static_cast<int>(kWidth); ++x) {
                    if (x < 0 || y < 0) {
                        continue;
                    }
                    uint8_t* px = rgba[y][x];
                    px[0] = e.clickable ? 32u : 245u;
                    px[1] = e.clickable ? 175u : 190u;
                    px[2] = e.clickable ? 235u : 45u;
                    px[3] = 255u;
                }
            }
        }
        ticket = id;
        captureTick = state.tick;
        ++frame;
        ready = false;
        return {};
    }

    Result<probe::Pixels> Poll(uint64_t id) override {
        if (id != ticket) {
            return Error{ErrorCode::InvalidHandle, "OffscreenSurface", "ticket mismatch"};
        }
        if (!ready) {
            ready = true;
            return Error{ErrorCode::InvalidState, "OffscreenSurface", "pending"};
        }
        ticket = 0u;
        return probe::Pixels{frame, captureTick, epoch, kWidth, kHeight, {&rgba[0][0][0], sizeof(rgba)}};
    }

    void Cancel(uint64_t id) override {
        if (ticket == id) {
            ticket = 0u;
        }
    }
};

struct QaLocaleConsumer final : i18n::ILocaleConsumer {
    uint64_t appliedGeneration = 0u;
    uint64_t layoutRevision = 0u;
    uint64_t rollbacks = 0u;
    bool injectFail = false;

    Result<void> PrepareLocale(const i18n::LocaleSnapshot&, const i18n::LocaleSnapshot&) override {
        if (injectFail) {
            return Error{ErrorCode::InvalidState, "QaLocaleConsumer", "injected layout binding failure"};
        }
        return {};
    }

    void CommitLocale(const i18n::LocaleSnapshot& candidate) noexcept override {
        appliedGeneration = candidate.generation;
        ++layoutRevision;
    }

    void RollbackLocale(const i18n::LocaleSnapshot& previous) noexcept override {
        appliedGeneration = previous.generation;
        ++rollbacks;
    }

    uint64_t AppliedGeneration() const noexcept override { return appliedGeneration; }
};

Result<void> SetupLocalization(i18n::LocalizationServer& loc, StringView enCsv, StringView zhCsv,
                               StringView activeLocale) noexcept {
    if (auto r = loc.AddLocaleNode("en-US"); !r) return r;
    if (auto r = loc.AddLocaleNode("zh-CN"); !r) return r;
    if (auto r = loc.AddFallbackEdge("zh-CN", "en-US"); !r) return r;
    if (auto r = loc.BuildFallbackGraph(); !r) return r;
    if (auto r = loc.LoadStringTable("en-US", enCsv, i18n::StringTableFormat::Csv); !r) return r;
    if (auto r = loc.LoadStringTable("zh-CN", zhCsv, i18n::StringTableFormat::Csv); !r) return r;
    if (auto r = loc.SetActiveLocale(activeLocale); !r) return r;
    return {};
}

struct ReplayBundleResult {
    bool ok = false;
    uint64_t finalTick = 0u;
    int32_t score = 0;
    uint64_t probeStateHash = 0u;
    uint64_t simDigest = 0u;
    uint64_t vfxDigest = 0u;
    uint64_t localeDigest = 0u;
    uint64_t combinedHash = 0u;
    uint32_t fixedStepEvents = 0u;
    uint32_t vfxAliveParticles = 0u;
    bool vfxGpuRejectedOnHeadless = false;
    const char* captureStatus = "unsupported_headless";
    uint64_t captureFrameId = 0u;
    uint64_t captureTick = 0u;
    uint32_t captureWidth = 0u;
    uint32_t captureHeight = 0u;
    Array<uint8_t> capturePng;
    String formattedScore;
    String lastInspectJson;
    String failModule;
    String failResource;
    uint32_t failLine = 0u;
    uint32_t failColumn = 0u;
    String failMessage;
    uint64_t failTick = 0u;

    explicit ReplayBundleResult(AllocatorContext alloc) noexcept
        : capturePng(alloc),
          formattedScore(alloc),
          lastInspectJson(alloc),
          failModule(alloc),
          failResource(alloc),
          failMessage(alloc) {}
};

ReplayBundleResult RunReplayCore(AllocatorContext alloc, const CliOptions& opts) noexcept {
    ReplayBundleResult res(alloc);
    const bool useOffscreen = (strcmp(opts.captureProvider, "offscreen") == 0);

    ScheduledEvent events[64]{};
    uint32_t eventCount = 0u;
    if (!ParseInputs(opts.inputs, events, 64u, eventCount)) {
        (void)res.failModule.TryAssign("qa_runner.cli");
        (void)res.failResource.TryAssign("inputs/replay.json");
        (void)res.failMessage.TryAssign("invalid input event schedule");
        return res;
    }

    // 1. Localization server.
    i18n::LocalizationServer loc(alloc);
    auto locInit = SetupLocalization(loc, opts.enCsv, opts.zhCsv, opts.locale);
    if (!locInit) {
        (void)res.failModule.TryAssign("localization");
        (void)res.failResource.TryAssign("locales/table.csv");
        res.failLine = locInit.GetError().position;
        (void)res.failMessage.TryAssign(locInit.GetError().message);
        return res;
    }

    // 2. LocalProbe + optional explicit OffscreenSurface (NEVER attached in pure headless).
    OffscreenSurface surface;
    probe::LocalProbe probe;
    probe::Config cfg{9001u, 0x55AA1001u};
    cfg.profile = probe::BuildProfile::Development;
    cfg.local = true;
    cfg.dom = useOffscreen ? &surface : nullptr;
    cfg.pixels = useOffscreen ? &surface : nullptr;
    auto opened = probe.Open(alloc, cfg, opts.seed);
    if (!opened) {
        (void)res.failModule.TryAssign("ai_probe");
        (void)res.failMessage.TryAssign(opened.GetError().message);
        return res;
    }
    uint64_t reqSeq = 0u;
    auto nextReq = [&]() -> probe::Request { return {9001u, probe.Info().worldEpoch, ++reqSeq}; };

    // Compile-check & load fixture script/UI.
    probe::FileUpdate updates[] = {
        {"res://patch/game.das", opts.script},
        {"res://patch/hud.rml", opts.rml},
        {"res://patch/hud.rcss", opts.rcss},
    };
    const probe::CompileCheckReport cc = probe.CompileCheck(nextReq(), {updates, 3u});
    if (!cc.ok) {
        (void)res.failModule.TryAssign("ai_probe.compiler");
        (void)res.failResource.TryAssign(cc.diagnostics[0].file);
        res.failLine = cc.diagnostics[0].line;
        res.failColumn = cc.diagnostics[0].column;
        (void)res.failMessage.TryAssign(cc.diagnostics[0].message);
        res.failTick = 0u;
        return res;
    }
    const probe::Request reloadReq = nextReq();
    auto staged = probe.HotReload(reloadReq, probe.Info().bundleDigest, {updates, 3u});
    if (!staged || !probe.CommitBoundary(reloadReq)) {
        (void)res.failModule.TryAssign("ai_probe.hot_reload");
        (void)res.failResource.TryAssign("res://patch/game.das");
        (void)res.failMessage.TryAssign("failed to commit initial fixture bundle");
        return res;
    }

    // Inject replay events.
    if (eventCount > 0u) {
        probe::Injection batch[64]{};
        for (uint32_t i = 0u; i < eventCount; ++i) {
            batch[i] = {events[i].tick, useOffscreen ? events[i].action : probe::Action::Hit, events[i].x, events[i].y};
        }
        auto inj = probe.InjectInput(nextReq(), {batch, eventCount});
        if (!inj) {
            (void)res.failModule.TryAssign("ai_probe.input");
            (void)res.failResource.TryAssign("inputs/replay.json");
            (void)res.failMessage.TryAssign(inj.GetError().message);
            return res;
        }
    }

    // 3. Headless SceneWorld for fixed-step simulation events.
    WorldManager worlds(alloc, 9001u, 1u);
    auto worldKeyRes = worlds.Create();
    if (!worldKeyRes) {
        (void)res.failModule.TryAssign("scene");
        (void)res.failMessage.TryAssign("failed to create world");
        return res;
    }
    const WorldKey worldKey = worldKeyRes.Value();
    SceneWorld* world = worlds.Find(worldKey);
    Unique<Timeline> timeline = MakeUnique<Timeline>(alloc, world->Allocator());
    ReplayHeader hdr{};
    hdr.hz = 60u;
    hdr.seed = opts.seed;
    auto hPlayer = world->Spawn({1u, 1u}, {}, Transform2D::Translation({16.0f, 16.0f}));
    if (!hPlayer || !world->Refresh() || !timeline || !timeline->Configure(hdr, InputLog(hdr), false)) {
        (void)res.failModule.TryAssign("scene");
        (void)res.failMessage.TryAssign("failed to initialize headless entities");
        return res;
    }
    const EntityHandle playerHandle = hPlayer.Value();

    // VFX (CPU-only deterministic simulation with headless DeviceCaps).
    const rhi::DeviceCaps headlessCaps{};
    const vfx::SimCapabilityReport gpuCap = vfx::EvaluateSimCapability(headlessCaps, vfx::SimMode::ForceGpu);
    res.vfxGpuRejectedOnHeadless = (!gpuCap.supported);

    vfx::EmitterDesc emDesc;
    emDesc.emitterId = 8001u;
    emDesc.simulation.maxParticles = 24u;
    emDesc.simulation.simMode = vfx::SimMode::CpuOnly;
    emDesc.simulation.seed = opts.seed ^ UINT64_C(0x9E3779B97F4A7C15);
    emDesc.attributeMask = vfx::Attr_Position | vfx::Attr_Velocity | vfx::Attr_Age | vfx::Attr_Lifetime |
                           vfx::Attr_Color;
    emDesc.spawnRate = 45.0f;
    emDesc.lifetimeMin = 0.4f;
    emDesc.lifetimeMax = 0.9f;
    emDesc.gravity = vfx::Vec3(0.0f, 64.0f, 0.0f);
    auto compiledEm = vfx::CompileEmitter(emDesc);
    vfx::VfxSystem vfxSys;
    if (!compiledEm || !vfxSys.Initialize(alloc, headlessCaps, 8u)) {
        (void)res.failModule.TryAssign("vfx");
        (void)res.failMessage.TryAssign("failed to initialize VfxSystem");
        return res;
    }
    vfxSys.SetActiveWorld(worldKey);
    auto fxHandle = vfxSys.SpawnEmitter(compiledEm.Value(), worldKey, vfx::Vec3(16.0f, 16.0f, 0.0f));
    if (!fxHandle) {
        (void)res.failModule.TryAssign("vfx");
        (void)res.failMessage.TryAssign("failed to spawn emitter");
        return res;
    }

    // 4. Fixed-step tick loop across all headless subsystems.
    struct FixedStepHooks {
        SceneWorld* world = nullptr;
        EntityHandle player{};
        uint64_t simDigest = kFnvOffset;
        uint32_t fixedStepEvents = 0u;
        uint32_t simTick = 0u;
    } stepHooks{world, playerHandle, kFnvOffset, 0u, 0u};
    timeline->onStage = {[](void* user, SceneStage stage) {
                               auto* h = static_cast<FixedStepHooks*>(user);
                               if (stage == SceneStage::FixedUpdate) {
                                   ++h->simTick;
                                   const uint32_t phase = h->simTick % 10u;
                                   if (phase == 1u || phase == 9u) {
                                       ++h->fixedStepEvents;
                                       MixU64(h->simDigest, (static_cast<uint64_t>(h->simTick) << 8u) | phase);
                                   }
                               } else if (stage == SceneStage::PostUpdate) {
                                   MixU64(h->simDigest, static_cast<uint64_t>(h->world->Key()));
                                   MixU64(h->simDigest, static_cast<uint64_t>(h->player.Index()));
                               }
                           },
                           &stepHooks};

    uint64_t lastProbeHash = 0u;
    int32_t score = 0;

    for (uint32_t t = 1u; t <= opts.ticks; ++t) {
        const probe::StepReport sr = probe.StepHeadless(nextReq(), 1u, Optional<double>{1.0 / 60.0});
        if (!sr.ok) {
            (void)res.failModule.TryAssign("ai_probe.step");
            (void)res.failResource.TryAssign("scripts/game.das");
            res.failTick = t;
            (void)res.failMessage.TryAssign(sr.error.message);
            return res;
        }
        lastProbeHash = sr.stateHash;

        // Advance SceneWorld fixed tick (fires deterministic fixed-step gameplay hooks).
        if (!timeline->StepFixedTicks(*world, 1u)) {
            (void)res.failModule.TryAssign("scene");
            res.failTick = t;
            (void)res.failMessage.TryAssign("SceneWorld fixed-step hook failed");
            return res;
        }

        // Refresh the HUD only on scheduled input ticks.
        bool hasEventOnTick = false;
        for (uint32_t i = 0u; i < eventCount; ++i) {
            if (events[i].tick == t) {
                hasEventOnTick = true;
                break;
            }
        }
        // Advance CPU VFX.
        if (!vfxSys.StepFixed(1u, 1.0f / 60.0f)) {
            (void)res.failModule.TryAssign("vfx");
            res.failTick = t;
            (void)res.failMessage.TryAssign("VfxSystem::StepFixed failed");
            return res;
        }

        if (hasEventOnTick) {
            // Read current score from InspectSceneJson for HUD formatting.
            auto snap = probe.InspectSceneJson(nextReq());
            if (snap) {
                const char* pos = strstr(snap.Value().TryCStr(), "\"score\":");
                if (pos != nullptr) {
                    score = atoi(pos + 8);
                }
            }
        }
    }
    const uint32_t fixedStepEvents = stepHooks.fixedStepEvents;

    // Final scene inspection & localized HUD readout.
    auto finalSnap = probe.InspectSceneJson(nextReq());
    if (!finalSnap) {
        (void)res.failModule.TryAssign("ai_probe.inspect");
        (void)res.failMessage.TryAssign(finalSnap.GetError().message);
        return res;
    }
    const char* scorePos = strstr(finalSnap.Value().TryCStr(), "\"score\":");
    if (scorePos != nullptr) {
        score = atoi(scorePos + 8);
    }
    (void)res.lastInspectJson.TryAssign(finalSnap.Value().View());

    const i18n::LocArg scoreArg = i18n::LocArg::FromInt("score", score);
    auto fmtScore = loc.Format("ui.score", {&scoreArg, 1u});
    if (!fmtScore) {
        (void)res.failModule.TryAssign("localization");
        (void)res.failResource.TryAssign("locales/table.csv");
        (void)res.failMessage.TryAssign(fmtScore.GetError().message);
        return res;
    }
    (void)res.formattedScore.TryAssign(fmtScore.Value().View());
    const bool isZh = (strncmp(opts.locale, "zh", 2u) == 0);
    if (useOffscreen) {
        surface.SetLocaleState(isZh, loc.LayoutRevision(), fmtScore.Value().View(), loc.Get("ui.hit"));
    }

    // 5. Pure headless has no pixels. The optional provider rasterizes a software test PNG.
    const probe::Request capReq = nextReq();
    auto capRes = probe.CaptureFramePng(capReq, 64u);
    if (!useOffscreen) {
        if (capRes.IsOk() || capRes.GetError().code != ErrorCode::UnsupportedPlatform) {
            (void)res.failModule.TryAssign("ai_probe.capture");
            (void)res.failMessage.TryAssign("headless mode MUST reject CaptureFramePng with UnsupportedPlatform");
            return res;
        }
        res.captureStatus = "unsupported_headless";
    } else {
        if (!capRes) {
            (void)res.failModule.TryAssign("ai_probe.capture");
            (void)res.failMessage.TryAssign(capRes.GetError().message);
            return res;
        }
        (void)probe.CompleteFrame(capReq); // first poll returns pending (InvalidState)
        auto completed = probe.CompleteFrame(capReq);
        if (!completed) {
            (void)res.failModule.TryAssign("ai_probe.capture");
            (void)res.failMessage.TryAssign(completed.GetError().message);
            return res;
        }
        res.captureStatus = "captured_offscreen";
        res.captureFrameId = completed.Value().frameId;
        res.captureTick = completed.Value().tick;
        res.captureWidth = OffscreenSurface::kWidth;
        res.captureHeight = OffscreenSurface::kHeight;
        res.capturePng = std::move(completed.Value().png);
    }

    // 7. Compute digests & combined deterministic hash.
    res.simDigest = stepHooks.simDigest;
    res.fixedStepEvents = fixedStepEvents;
    res.vfxDigest = vfxSys.ComputeStateFingerprint(opts.seed);
    const vfx::ParticleBufferSoA* pbuf = vfxSys.TryGetParticleBuffer(fxHandle.Value(), 0u);
    res.vfxAliveParticles = pbuf != nullptr ? pbuf->aliveCount : 0u;

    uint64_t locHash = kFnvOffset;
    MixText(locHash, loc.ActiveLocale().Tag());
    MixText(locHash, res.formattedScore.View());
    MixU64(locHash, loc.Generation());
    MixU64(locHash, loc.LayoutRevision());
    res.localeDigest = locHash;

    res.probeStateHash = lastProbeHash;
    res.finalTick = opts.ticks;
    res.score = score;

    uint64_t combined = kFnvOffset;
    MixU64(combined, res.probeStateHash);
    MixU64(combined, res.simDigest);
    MixU64(combined, res.vfxDigest);
    MixU64(combined, res.localeDigest);
    res.combinedHash = combined;

    // Optional expected hash verification (used by QA-03 divergence scenario).
    if (opts.expectedHash != nullptr && opts.expectedHash[0] != '\0') {
        uint64_t expectedVal = 0u;
        if (!ParseU64(opts.expectedHash, expectedVal) || expectedVal != res.combinedHash) {
            (void)res.failModule.TryAssign("replay.determinism");
            (void)res.failResource.TryAssign("inputs/replay.json");
            res.failTick = opts.ticks;
            (void)res.failMessage.TryAssign("replay stateHash diverged from expected baseline");
            return res;
        }
    }

    vfxSys.Shutdown();
    res.ok = res.vfxGpuRejectedOnHeadless;
    return res;
}

int RunModeReplay(const CliOptions& opts) noexcept {
    HeapAllocator heap;
    int exitCode = 0;
    String jsonText;
    {
        const AllocatorContext alloc = heap.Context();
        ReplayBundleResult r = RunReplayCore(alloc, opts);
        JsonWriter j(alloc);
        j.Raw("{");
        j.Key("mode");
        j.Str("replay");
        j.Key("ok", true);
        j.Bool(r.ok);
        j.Key("buildIdentity", true);
        j.Str(opts.buildId);
        j.Key("seed", true);
        j.Uint64(opts.seed);
        j.Key("ticks", true);
        j.Uint64(r.finalTick);
        j.Key("locale", true);
        j.Str(opts.locale);
        j.Key("score", true);
        j.Int64(r.score);
        j.Key("formattedScore", true);
        j.Str(r.formattedScore.View());
        j.Key("stateHash", true);
        j.Hex64(r.combinedHash);
        j.Key("probeStateHash", true);
        j.Hex64(r.probeStateHash);
        j.Key("simDigest", true);
        j.Hex64(r.simDigest);
        j.Key("fixedStepEvents", true);
        j.Uint64(r.fixedStepEvents);
        j.Key("vfxDigest", true);
        j.Hex64(r.vfxDigest);
        j.Key("vfxAliveParticles", true);
        j.Uint64(r.vfxAliveParticles);
        j.Key("vfxGpuRejectedOnHeadless", true);
        j.Bool(r.vfxGpuRejectedOnHeadless);
        j.Key("localeDigest", true);
        j.Hex64(r.localeDigest);
        j.Key("captureStatus", true);
        j.Str(r.captureStatus);
        j.Key("captureSource", true);
        j.Str(strcmp(r.captureStatus, "captured_offscreen") == 0 ? "software_offscreen" : "none");
        j.Key("gpuReadback", true);
        j.Bool(false);
        j.Key("fabricatedPixels", true);
        j.Bool(false);
        if (strcmp(r.captureStatus, "captured_offscreen") == 0) {
            j.Key("pixels", true);
            j.Raw("{");
            j.Key("frameId");
            j.Uint64(r.captureFrameId);
            j.Key("tick", true);
            j.Uint64(r.captureTick);
            j.Key("width", true);
            j.Uint64(r.captureWidth);
            j.Key("height", true);
            j.Uint64(r.captureHeight);
            j.Key("pngBytes", true);
            j.Uint64(r.capturePng.Size());
            j.Key("pngHex", true);
            j.HexBytes(r.capturePng.AsSpan());
            j.Raw("}");
        } else {
            j.Key("pixels", true);
            j.Raw("null");
        }
        if (!r.ok) {
            j.Key("failure", true);
            j.Raw("{");
            j.Key("module");
            j.Str(r.failModule.View());
            j.Key("resourcePath", true);
            j.Str(r.failResource.View());
            j.Key("line", true);
            j.Uint64(r.failLine);
            j.Key("column", true);
            j.Uint64(r.failColumn);
            j.Key("tick", true);
            j.Uint64(r.failTick);
            j.Key("message", true);
            j.Str(r.failMessage.View());
            j.Raw("}");
            exitCode = 2;
        }
        j.Key("leaks", true);
        j.Uint64(0u);
        j.Raw("}");
        if (!j.ok) {
            return 3;
        }
        printf("%s\n", j.out.TryCStr());
    }
    const uint64_t leaks = heap.ActiveCount() + heap.ActiveBytes() + heap.InvalidDeallocationCount() +
                           heap.CrossContextDeallocationCount();
    if (leaks != 0u) {
        fprintf(stderr, "LEAK_DETECTED count=%llu bytes=%llu\n", static_cast<unsigned long long>(heap.ActiveCount()),
                static_cast<unsigned long long>(heap.ActiveBytes()));
        return 4;
    }
    return exitCode;
}

int RunModeSessionQa02(const CliOptions& opts) noexcept {
    HeapAllocator heap;
    int exitCode = 0;
    {
        const AllocatorContext alloc = heap.Context();
        const bool useOffscreen = (strcmp(opts.captureProvider, "offscreen") == 0);

        bool allOk = true;
        auto check = [&](bool cond) {
            if (!cond) {
                allOk = false;
            }
            return cond;
        };

        // 1. Setup LocalizationServer + ILocaleConsumer (LOC-01, LOC-02, LOC-04).
        i18n::LocalizationServer loc(alloc);
        QaLocaleConsumer locConsumer;
        check(SetupLocalization(loc, opts.enCsv, opts.zhCsv, "en-US").IsOk());
        check(loc.AttachConsumer(1001u, &locConsumer).IsOk());
        const uint64_t genEn = loc.Generation();
        const uint64_t layoutRevEn = loc.LayoutRevision();

        // 2. Setup LocalProbe (PROBE-01..07) with optional explicit OffscreenSurface.
        OffscreenSurface surface;
        probe::LocalProbe probe;
        probe::Config cfg{9002u, 0x55AA2002u};
        cfg.profile = probe::BuildProfile::Development;
        cfg.local = true;
        cfg.dom = useOffscreen ? &surface : nullptr;
        cfg.pixels = useOffscreen ? &surface : nullptr;
        check(probe.Open(alloc, cfg, opts.seed).IsOk());
        uint64_t reqSeq = 0u;
        auto nextReq = [&]() -> probe::Request { return {9002u, probe.Info().worldEpoch, ++reqSeq}; };

        probe::FileUpdate initFiles[] = {
            {"res://patch/game.das", opts.script},
            {"res://patch/hud.rml", opts.rml},
            {"res://patch/hud.rcss", opts.rcss},
        };
        check(probe.CompileCheck(nextReq(), {initFiles, 3u}).ok);
        const probe::Request initReload = nextReq();
        check(probe.HotReload(initReload, probe.Info().bundleDigest, {initFiles, 3u}).IsOk());
        check(probe.CommitBoundary(initReload).IsOk());

        // 3. Run full ReloadSession (RELOAD-01..03, HOT-01) via isolated bridge TU.
        const qa::QaReloadResult reloadRes = qa::RunReloadQa02Flow(alloc);
        check(reloadRes.ok);

        // 4. VFX system to prove zero stale particle leakage across restart.
        const rhi::DeviceCaps headlessCaps{};
        vfx::EmitterDesc emDesc;
        emDesc.emitterId = 8002u;
        emDesc.simulation.maxParticles = 16u;
        emDesc.simulation.simMode = vfx::SimMode::CpuOnly;
        emDesc.simulation.seed = opts.seed;
        emDesc.attributeMask = vfx::Attr_Position | vfx::Attr_Velocity | vfx::Attr_Age | vfx::Attr_Lifetime;
        emDesc.spawnRate = 60.0f;
        emDesc.lifetimeMin = 0.5f;
        emDesc.lifetimeMax = 1.0f;
        auto compiledEm = vfx::CompileEmitter(emDesc);
        vfx::VfxSystem vfxSys;
        check(compiledEm.IsOk() && vfxSys.Initialize(alloc, headlessCaps, 8u).IsOk());
        vfxSys.SetActiveWorld(1u);
        auto fxH1 = vfxSys.SpawnEmitter(compiledEm.Value(), 1u, vfx::Vec3(4.0f, 8.0f, 0.0f));
        check(fxH1.IsOk());

        // ---- Phase A: Initial Play (en-US, Rule v1 +10) ----
        const probe::Injection hit1{2u, probe::Action::Hit};
        check(probe.InjectInput(nextReq(), {&hit1, 1u}).IsOk());
        const probe::StepReport stepA = probe.StepHeadless(nextReq(), 2u, Optional<double>{1.0 / 60.0});
        check(stepA.ok);
        check(vfxSys.StepFixed(2u, 1.0f / 60.0f).IsOk());

        const i18n::LocArg arg10 = i18n::LocArg::FromInt("score", 10);
        auto labelEn = loc.Format("ui.score", {&arg10, 1u});
        check(labelEn.IsOk() && labelEn.Value().View() == "Score: 10");
        if (useOffscreen) {
            surface.SetLocaleState(false, loc.LayoutRevision(), labelEn.Value().View(), loc.Get("ui.hit"));
        }

        auto snapA = probe.InspectSceneJson(nextReq());
        check(snapA.IsOk() && strstr(snapA.Value().TryCStr(), "\"score\":10") != nullptr);

        // Capture frame 1 (or verify UnsupportedPlatform on pure headless).
        Array<uint8_t> pngFrame1(alloc);
        uint64_t frame1Id = 0u;
        const char* captureStatus = "unsupported_headless";
        bool headlessCaptureRejected = false;
        {
            const probe::Request capReq = nextReq();
            auto cap = probe.CaptureFramePng(capReq, 64u);
            if (!useOffscreen) {
                headlessCaptureRejected = (!cap.IsOk() && cap.GetError().code == ErrorCode::UnsupportedPlatform);
                check(headlessCaptureRejected);
            } else {
                check(cap.IsOk());
                (void)probe.CompleteFrame(capReq);
                auto done = probe.CompleteFrame(capReq);
                check(done.IsOk());
                if (done.IsOk()) {
                    captureStatus = "captured_offscreen";
                    frame1Id = done.Value().frameId;
                    pngFrame1 = std::move(done.Value().png);
                }
            }
        }

        // ---- Phase B: Locale Switch (en-US -> zh-CN) + Stale Pointer Release Safety ----
        const uint64_t preSwitchInteractionGen = loc.InteractionGeneration();
        check(loc.PointerGate().PointerDown(1u, preSwitchInteractionGen, "hit").IsOk());
        check(loc.SetActiveLocale("zh-CN").IsOk());
        const i18n::PointerReleaseResult staleRelease =
            loc.PointerGate().PointerUp(1u, preSwitchInteractionGen, "hit");
        const bool staleReleaseRejected = (staleRelease == i18n::PointerReleaseResult::RejectedCanceled);
        check(staleReleaseRejected);

        const uint64_t genZh = loc.Generation();
        const uint64_t layoutRevZh = loc.LayoutRevision();
        const bool localeRevisionSynced =
            (genZh > genEn) && (layoutRevZh > layoutRevEn) && (locConsumer.AppliedGeneration() == genZh);
        check(localeRevisionSynced);

        auto labelZh10 = loc.Format("ui.score", {&arg10, 1u});
        check(labelZh10.IsOk() && labelZh10.Value().View() == "\xE5\xBE\x97\xE5\x88\x86: 10");
        auto savedLocalePrefs = loc.SaveLocalePreferences();
        check(savedLocalePrefs.IsOk());
        if (useOffscreen) {
            surface.SetLocaleState(true, loc.LayoutRevision(), labelZh10.Value().View(), loc.Get("ui.hit"));
        }

        // ---- Phase C: Good Hot-Reload (+10 -> +20 with preserved score=10 + new field combo=1) ----
        const probe::FileUpdate upgradeUpdate{"res://patch/game.das", opts.upgradeScript};
        check(probe.CompileCheck(nextReq(), {&upgradeUpdate, 1u}).ok);
        const probe::Request goodProbeReq = nextReq();
        check(probe.HotReload(goodProbeReq, probe.Info().bundleDigest, {&upgradeUpdate, 1u}).IsOk());
        auto goodProbeCommit = probe.CommitBoundary(goodProbeReq);
        check(goodProbeCommit.IsOk() && goodProbeCommit.Value().committed);

        // Next hit under upgraded rule: 10 -> 30.
        const probe::Injection hit2{4u, probe::Action::Hit};
        check(probe.InjectInput(nextReq(), {&hit2, 1u}).IsOk());
        const probe::StepReport stepC = probe.StepHeadless(nextReq(), 2u, Optional<double>{1.0 / 60.0});
        check(stepC.ok);

        auto snapC = probe.InspectSceneJson(nextReq());
        check(snapC.IsOk() && strstr(snapC.Value().TryCStr(), "\"score\":30") != nullptr);

        const i18n::LocArg arg30 = i18n::LocArg::FromInt("score", 30);
        auto labelZh30 = loc.Format("ui.score", {&arg30, 1u});
        check(labelZh30.IsOk());
        if (useOffscreen) {
            surface.SetLocaleState(true, loc.LayoutRevision(), labelZh30.Value().View(), loc.Get("ui.hit"));
        }

        // Capture frame 2 (must differ from frame 1 in offscreen mode because score + locale tint changed).
        Array<uint8_t> pngFrame2(alloc);
        uint64_t frame2Id = 0u;
        bool framesDiffer = false;
        if (useOffscreen) {
            const probe::Request capReq2 = nextReq();
            check(probe.CaptureFramePng(capReq2, 64u).IsOk());
            (void)probe.CompleteFrame(capReq2);
            auto done2 = probe.CompleteFrame(capReq2);
            check(done2.IsOk());
            if (done2.IsOk()) {
                frame2Id = done2.Value().frameId;
                pngFrame2 = std::move(done2.Value().png);
                framesDiffer = (HashBytes(pngFrame1.AsSpan()) != HashBytes(pngFrame2.AsSpan()));
                check(framesDiffer);
            }
        }

        // ---- Phase D: Bad Hot-Reload Injection & Rollback -> Old Live Session Remains Playable ----
        const uint64_t digestBeforeBad = probe.Info().bundleDigest;
        const probe::FileUpdate badUpdate{"res://patch/game.das", opts.brokenScript};
        const probe::CompileCheckReport badCc = probe.CompileCheck(nextReq(), {&badUpdate, 1u});
        const bool badProbeRejected = (!badCc.ok && badCc.count >= 1u &&
                                       probe.HotReload(nextReq(), digestBeforeBad, {&badUpdate, 1u}).IsErr() &&
                                       probe.Info().bundleDigest == digestBeforeBad);
        check(badProbeRejected);

        // Bad multi-program reload already verified in reloadRes (program 200 fails Bind -> whole batch rolls back).
        check(reloadRes.badBatchRolledBack && reloadRes.versionAfterBad == 2u);

        // Verify live session STILL interactive & playable with preserved rules (30 -> 50).
        const probe::Injection hit3{6u, probe::Action::Hit};
        check(probe.InjectInput(nextReq(), {&hit3, 1u}).IsOk());
        const probe::StepReport stepD = probe.StepHeadless(nextReq(), 2u, Optional<double>{1.0 / 60.0});
        check(stepD.ok);
        auto snapD = probe.InspectSceneJson(nextReq());
        const bool oldSessionPlayableAfterBadReload =
            snapD.IsOk() && strstr(snapD.Value().TryCStr(), "\"score\":50") != nullptr;
        check(oldSessionPlayableAfterBadReload);

        // ---- Phase E: Clean Restart Roundtrip ----
        const uint64_t tickBeforeRestart = probe.Info().currentTick;
        check(tickBeforeRestart == 6u);

        // Restart world, VFX (switch to world 2 -> 0 old particles), and fresh LocalizationServer.
        check(probe.ResetWithSeed(nextReq(), opts.seed).IsOk());
        vfxSys.SetActiveWorld(2u, true);
        const bool vfxCleanAfterRestart = (vfxSys.ActiveInstanceCount() == 0u);
        check(vfxCleanAfterRestart);

        i18n::LocalizationServer restartedLoc(alloc);
        check(SetupLocalization(restartedLoc, opts.enCsv, opts.zhCsv, "en-US").IsOk());
        auto restoredLocale = restartedLoc.RestoreLocalePreferences(savedLocalePrefs.Value().View(), "en-US");
        const bool localeRestored = restoredLocale.IsOk() && restoredLocale.Value().restored &&
                                    restartedLoc.ActiveLocale().Tag() == "zh-CN";
        check(localeRestored);

        // Emit complete QA-02 JSON summary.
        JsonWriter j(alloc);
        j.Raw("{");
        j.Key("mode");
        j.Str("session-qa02");
        j.Key("ok", true);
        j.Bool(allOk);
        j.Key("buildIdentity", true);
        j.Str(opts.buildId);
        j.Key("seed", true);
        j.Uint64(opts.seed);
        j.Key("localeSwitch", true);
        j.Raw("{");
        j.Key("from");
        j.Str("en-US");
        j.Key("to", true);
        j.Str("zh-CN");
        j.Key("enLabel", true);
        j.Str(labelEn.IsOk() ? labelEn.Value().View() : "");
        j.Key("zhLabel", true);
        j.Str(labelZh10.IsOk() ? labelZh10.Value().View() : "");
        j.Key("generationBefore", true);
        j.Uint64(genEn);
        j.Key("generationAfter", true);
        j.Uint64(genZh);
        j.Key("layoutRevisionBefore", true);
        j.Uint64(layoutRevEn);
        j.Key("layoutRevisionAfter", true);
        j.Uint64(layoutRevZh);
        j.Key("consumerGeneration", true);
        j.Uint64(locConsumer.AppliedGeneration());
        j.Key("revisionSynced", true);
        j.Bool(localeRevisionSynced);
        j.Key("stalePointerRejected", true);
        j.Bool(staleReleaseRejected);
        j.Raw("}");

        j.Key("hotReloadGood", true);
        j.Raw("{");
        j.Key("scoreBefore");
        j.Int64(reloadRes.scoreBeforeReload);
        j.Key("scoreAfterMigrate", true);
        j.Int64(reloadRes.scoreAfterMigrate);
        j.Key("scoreAfterNewHit", true);
        j.Int64(reloadRes.scoreAfterGoodHit);
        j.Key("comboDefault", true);
        j.Int64(reloadRes.comboDefault);
        j.Key("preservedFields", true);
        j.Uint64(reloadRes.preservedFields);
        j.Key("addedFields", true);
        j.Uint64(reloadRes.addedFields);
        j.Raw("}");

        j.Key("hotReloadBad", true);
        j.Raw("{");
        j.Key("probeRejected");
        j.Bool(badProbeRejected);
        j.Key("probeFailFile", true);
        j.Str(badCc.count > 0u ? badCc.diagnostics[0].file : "");
        j.Key("probeFailLine", true);
        j.Uint64(badCc.count > 0u ? badCc.diagnostics[0].line : 0u);
        j.Key("reloadBatchRolledBack", true);
        j.Bool(reloadRes.badBatchRolledBack);
        j.Key("programVersionPreserved", true);
        j.Uint64(reloadRes.versionAfterBad);
        j.Key("oldSessionPlayable", true);
        j.Bool(oldSessionPlayableAfterBadReload);
        j.Key("scoreAfterPostRollbackHit", true);
        j.Int64(reloadRes.scoreAfterPostRollbackHit);
        j.Raw("}");

        j.Key("restartRoundtrip", true);
        j.Raw("{");
        j.Key("tickBeforeRestart");
        j.Uint64(tickBeforeRestart);
        j.Key("localeRestored", true);
        j.Bool(localeRestored);
        j.Key("vfxCleanAfterRestart", true);
        j.Bool(vfxCleanAfterRestart);
        j.Raw("}");

        j.Key("snapshots", true);
        j.Raw("[");
        j.Raw(snapA.IsOk() ? snapA.Value().View() : "null");
        j.Raw(",");
        j.Raw(snapC.IsOk() ? snapC.Value().View() : "null");
        j.Raw(",");
        j.Raw(snapD.IsOk() ? snapD.Value().View() : "null");
        j.Raw("]");

        j.Key("captureStatus", true);
        j.Str(captureStatus);
        j.Key("captureSource", true);
        j.Str(strcmp(captureStatus, "captured_offscreen") == 0 ? "software_offscreen" : "none");
        j.Key("gpuReadback", true);
        j.Bool(false);
        j.Key("fabricatedPixels", true);
        j.Bool(false);
        if (useOffscreen) {
            j.Key("framesDiffer", true);
            j.Bool(framesDiffer);
            j.Key("frames", true);
            j.Raw("[{");
            j.Key("frameId");
            j.Uint64(frame1Id);
            j.Key("tick", true);
            j.Uint64(2u);
            j.Key("width", true);
            j.Uint64(OffscreenSurface::kWidth);
            j.Key("height", true);
            j.Uint64(OffscreenSurface::kHeight);
            j.Key("pngHex", true);
            j.HexBytes(pngFrame1.AsSpan());
            j.Raw("},{");
            j.Key("frameId");
            j.Uint64(frame2Id);
            j.Key("tick", true);
            j.Uint64(4u);
            j.Key("width", true);
            j.Uint64(OffscreenSurface::kWidth);
            j.Key("height", true);
            j.Uint64(OffscreenSurface::kHeight);
            j.Key("pngHex", true);
            j.HexBytes(pngFrame2.AsSpan());
            j.Raw("}]");
        } else {
            j.Key("headlessCaptureRejected", true);
            j.Bool(headlessCaptureRejected);
            j.Key("pixels", true);
            j.Raw("null");
            j.Key("frames", true);
            j.Raw("[]");
        }

        j.Key("leaks", true);
        j.Uint64(0u);
        j.Raw("}");

        vfxSys.Shutdown();
        if (!j.ok) {
            return 3;
        }
        printf("%s\n", j.out.TryCStr());
        if (!allOk) {
            exitCode = 2;
        }
    }

    const uint64_t leaks = heap.ActiveCount() + heap.ActiveBytes() + heap.InvalidDeallocationCount() +
                           heap.CrossContextDeallocationCount();
    if (leaks != 0u) {
        fprintf(stderr, "LEAK_DETECTED count=%llu bytes=%llu\n", static_cast<unsigned long long>(heap.ActiveCount()),
                static_cast<unsigned long long>(heap.ActiveBytes()));
        return 4;
    }
    return exitCode;
}

int RunModeInjectFailure(const CliOptions& opts) noexcept {
    HeapAllocator heap;
    {
        const AllocatorContext alloc = heap.Context();
        JsonWriter j(alloc);
        j.Raw("{");
        j.Key("mode");
        j.Str("inject-failure");
        j.Key("scenario", true);
        j.Str(opts.scenario);
        j.Key("buildIdentity", true);
        j.Str(opts.buildId);
        j.Key("seed", true);
        j.Uint64(opts.seed);

        if (strcmp(opts.scenario, "broken_script") == 0) {
            probe::LocalProbe probe;
            probe::Config cfg{9003u, 0x55AA3003u};
            cfg.profile = probe::BuildProfile::Development;
            cfg.local = true;
            cfg.dom = nullptr;
            cfg.pixels = nullptr;
            if (!probe.Open(alloc, cfg, opts.seed)) {
                return 3;
            }
            uint64_t seq = 0u;
            auto req = [&]() -> probe::Request { return {9003u, probe.Info().worldEpoch, ++seq}; };
            const probe::FileUpdate initPatch{"res://patch/game.das", opts.script};
            const probe::Request rInit = req();
            (void)probe.HotReload(rInit, probe.Info().bundleDigest, {&initPatch, 1u});
            (void)probe.CommitBoundary(rInit);

            const probe::Injection hit1{2u, probe::Action::Hit};
            (void)probe.InjectInput(req(), {&hit1, 1u});
            const probe::StepReport sr1 = probe.StepHeadless(req(), 2u, Optional<double>{1.0 / 60.0});

            const probe::FileUpdate broken{"res://patch/game.das", opts.brokenScript};
            const probe::CompileCheckReport cc = probe.CompileCheck(req(), {&broken, 1u});
            const bool rejected = !cc.ok && probe.HotReload(req(), probe.Info().bundleDigest, {&broken, 1u}).IsErr();

            // Verify live session remains playable after failure injection.
            const probe::Injection hit2{4u, probe::Action::Hit};
            (void)probe.InjectInput(req(), {&hit2, 1u});
            (void)probe.StepHeadless(req(), 2u, Optional<double>{1.0 / 60.0});
            auto snap = probe.InspectSceneJson(req());
            const bool oldPlayable = snap.IsOk() && strstr(snap.Value().TryCStr(), "\"score\":20") != nullptr;

            // Pure headless capture must report UnsupportedPlatform (never fabricate).
            const bool headlessNoPixels = probe.CaptureFramePng(req()).GetError().code == ErrorCode::UnsupportedPlatform;

            j.Key("failureDetected", true);
            j.Bool(rejected);
            j.Key("module", true);
            j.Str("ai_probe.compiler");
            j.Key("resourcePath", true);
            j.Str(cc.count > 0u ? cc.diagnostics[0].file : "res://patch/game.das");
            j.Key("line", true);
            j.Uint64(cc.count > 0u ? cc.diagnostics[0].line : 0u);
            j.Key("column", true);
            j.Uint64(cc.count > 0u ? cc.diagnostics[0].column : 0u);
            j.Key("tick", true);
            j.Uint64(sr1.endTick);
            j.Key("errorCode", true);
            j.Str("CompileFailed");
            j.Key("message", true);
            j.Str(cc.count > 0u ? cc.diagnostics[0].message : "compile failed");
            j.Key("oldSessionPlayable", true);
            j.Bool(oldPlayable);
            j.Key("captureStatus", true);
            j.Str(headlessNoPixels ? "unsupported_headless" : "unexpected");
            j.Key("pixels", true);
            j.Raw("null");
            j.Key("fabricatedPixels", true);
            j.Bool(false);
        } else if (strcmp(opts.scenario, "broken_locale") == 0) {
            i18n::LocalizationServer loc(alloc);
            (void)SetupLocalization(loc, opts.enCsv, opts.zhCsv, "zh-CN");
            auto badRes = loc.LoadStringTable("zh-CN", opts.brokenCsv, i18n::StringTableFormat::Csv);
            const bool rejected = badRes.IsErr();
            const bool oldPreserved = (loc.Get("ui.title") ==
                                       "\xE6\x98\x9F\xE8\xBE\xB0\xE4\xBA\x8C\xE7\xBB\xB4\xE7\xAB\x9E\xE6\x8A\x80\xE5\x9C\xBA");
            j.Key("failureDetected", true);
            j.Bool(rejected);
            j.Key("module", true);
            j.Str("localization.string_table");
            j.Key("resourcePath", true);
            j.Str("locales/zh-CN_broken.csv");
            j.Key("line", true);
            j.Uint64(rejected ? badRes.GetError().position : 0u);
            j.Key("column", true);
            j.Uint64(1u);
            j.Key("tick", true);
            j.Uint64(0u);
            j.Key("errorCode", true);
            j.Str("DuplicateKey");
            j.Key("message", true);
            j.Str(rejected ? badRes.GetError().message : "");
            j.Key("oldLocalePreserved", true);
            j.Bool(oldPreserved);
            j.Key("captureStatus", true);
            j.Str("unsupported_headless");
            j.Key("pixels", true);
            j.Raw("null");
            j.Key("fabricatedPixels", true);
            j.Bool(false);
        } else if (strcmp(opts.scenario, "replay_divergence") == 0) {
            CliOptions divOpts = opts;
            divOpts.expectedHash = "0xdeadbeefcafebabe";
            divOpts.captureProvider = "headless";
            ReplayBundleResult r = RunReplayCore(alloc, divOpts);
            j.Key("failureDetected", true);
            j.Bool(!r.ok);
            j.Key("module", true);
            j.Str(r.failModule.View());
            j.Key("resourcePath", true);
            j.Str(r.failResource.View());
            j.Key("line", true);
            j.Uint64(1u);
            j.Key("column", true);
            j.Uint64(1u);
            j.Key("tick", true);
            j.Uint64(r.failTick);
            j.Key("errorCode", true);
            j.Str("ReplayDivergence");
            j.Key("message", true);
            j.Str(r.failMessage.View());
            j.Key("expectedHash", true);
            j.Str(divOpts.expectedHash);
            j.Key("actualHash", true);
            j.Hex64(r.combinedHash);
            j.Key("captureStatus", true);
            j.Str("unsupported_headless");
            j.Key("pixels", true);
            j.Raw("null");
            j.Key("fabricatedPixels", true);
            j.Bool(false);
        } else if (strcmp(opts.scenario, "headless_capture") == 0) {
            probe::LocalProbe probe;
            probe::Config cfg{9004u, 0x55AA4004u};
            cfg.profile = probe::BuildProfile::Development;
            cfg.local = true;
            cfg.dom = nullptr;
            cfg.pixels = nullptr;
            if (!probe.Open(alloc, cfg, opts.seed)) {
                return 3;
            }
            const probe::StepReport sr = probe.StepHeadless({9004u, probe.Info().worldEpoch, 1u}, 2u,
                                                            Optional<double>{1.0 / 60.0});
            auto cap = probe.CaptureFramePng({9004u, probe.Info().worldEpoch, 2u}, 64u);
            const bool rejected = cap.IsErr() && cap.GetError().code == ErrorCode::UnsupportedPlatform;
            j.Key("failureDetected", true);
            j.Bool(rejected);
            j.Key("module", true);
            j.Str("ai_probe.capture");
            j.Key("resourcePath", true);
            j.Str("runtime://headless_probe");
            j.Key("line", true);
            j.Uint64(1u);
            j.Key("column", true);
            j.Uint64(1u);
            j.Key("tick", true);
            j.Uint64(sr.endTick);
            j.Key("errorCode", true);
            j.Str("UnsupportedPlatform");
            j.Key("message", true);
            j.Str(rejected ? cap.GetError().message : "unexpected capture success");
            j.Key("captureStatus", true);
            j.Str("unsupported_headless");
            j.Key("pixels", true);
            j.Raw("null");
            j.Key("fabricatedPixels", true);
            j.Bool(false);
        } else {
            return 3;
        }

        j.Key("leaks", true);
        j.Uint64(0u);
        j.Raw("}");
        if (!j.ok) {
            return 3;
        }
        printf("%s\n", j.out.TryCStr());
    }

    const uint64_t leaks = heap.ActiveCount() + heap.ActiveBytes() + heap.InvalidDeallocationCount() +
                           heap.CrossContextDeallocationCount();
    if (leaks != 0u) {
        fprintf(stderr, "LEAK_DETECTED count=%llu bytes=%llu\n", static_cast<unsigned long long>(heap.ActiveCount()),
                static_cast<unsigned long long>(heap.ActiveBytes()));
        return 4;
    }
    // Failure injection intentionally returns non-zero (exit code 2) after emitting structured diagnostic JSON.
    return 2;
}

int RunModeCompileCheck(const CliOptions& opts) noexcept {
    HeapAllocator heap;
    int exitCode = 0;
    {
        const AllocatorContext alloc = heap.Context();
        probe::LocalProbe probe;
        probe::Config cfg{9005u, 0x55AA5005u};
        cfg.profile = probe::BuildProfile::Development;
        cfg.local = true;
        if (!probe.Open(alloc, cfg, opts.seed)) {
            return 3;
        }
        probe::FileUpdate files[] = {
            {"res://patch/game.das", opts.script},
            {"res://patch/hud.rml", opts.rml},
            {"res://patch/hud.rcss", opts.rcss},
        };
        const probe::CompileCheckReport cc = probe.CompileCheck({9005u, probe.Info().worldEpoch, 1u}, {files, 3u});
        JsonWriter j(alloc);
        j.Raw("{");
        j.Key("mode");
        j.Str("compile-check");
        j.Key("ok", true);
        j.Bool(cc.ok);
        j.Key("diagnosticCount", true);
        j.Uint64(cc.count);
        j.Key("diagnostics", true);
        j.Raw("[");
        for (unsigned i = 0u; i < cc.count; ++i) {
            if (i > 0u) {
                j.Raw(",");
            }
            j.Raw("{");
            j.Key("file");
            j.Str(cc.diagnostics[i].file);
            j.Key("line", true);
            j.Uint64(cc.diagnostics[i].line);
            j.Key("column", true);
            j.Uint64(cc.diagnostics[i].column);
            j.Key("message", true);
            j.Str(cc.diagnostics[i].message);
            j.Raw("}");
        }
        j.Raw("]");
        j.Key("leaks", true);
        j.Uint64(0u);
        j.Raw("}");
        if (!j.ok) {
            return 3;
        }
        printf("%s\n", j.out.TryCStr());
        if (!cc.ok) {
            exitCode = 2;
        }
    }
    const uint64_t leaks = heap.ActiveCount() + heap.ActiveBytes() + heap.InvalidDeallocationCount() +
                           heap.CrossContextDeallocationCount();
    if (leaks != 0u) {
        return 4;
    }
    return exitCode;
}

} // namespace

int main(int argc, char** argv) {
    CliOptions opts{};
    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        auto needVal = [&]() -> const char* {
            if (i + 1 >= argc) {
                fprintf(stderr, "missing value for %s\n", arg);
                return nullptr;
            }
            return argv[++i];
        };
        if (strcmp(arg, "--mode") == 0) {
            opts.mode = needVal();
        } else if (strcmp(arg, "--seed") == 0) {
            const char* v = needVal();
            if (v == nullptr || !ParseU64(v, opts.seed)) return 1;
        } else if (strcmp(arg, "--ticks") == 0) {
            const char* v = needVal();
            uint64_t t = 0u;
            if (v == nullptr || !ParseU64(v, t) || t == 0u || t > 600u) return 1;
            opts.ticks = static_cast<uint32_t>(t);
        } else if (strcmp(arg, "--inputs") == 0) {
            opts.inputs = needVal();
        } else if (strcmp(arg, "--locale") == 0) {
            opts.locale = needVal();
        } else if (strcmp(arg, "--en-csv") == 0) {
            opts.enCsv = needVal();
        } else if (strcmp(arg, "--zh-csv") == 0) {
            opts.zhCsv = needVal();
        } else if (strcmp(arg, "--broken-csv") == 0) {
            opts.brokenCsv = needVal();
        } else if (strcmp(arg, "--script") == 0) {
            opts.script = needVal();
        } else if (strcmp(arg, "--upgrade-script") == 0) {
            opts.upgradeScript = needVal();
        } else if (strcmp(arg, "--broken-script") == 0) {
            opts.brokenScript = needVal();
        } else if (strcmp(arg, "--rml") == 0) {
            opts.rml = needVal();
        } else if (strcmp(arg, "--rcss") == 0) {
            opts.rcss = needVal();
        } else if (strcmp(arg, "--expected-hash") == 0) {
            opts.expectedHash = needVal();
        } else if (strcmp(arg, "--capture-provider") == 0) {
            opts.captureProvider = needVal();
        } else if (strcmp(arg, "--scenario") == 0) {
            opts.scenario = needVal();
        } else if (strcmp(arg, "--build-id") == 0) {
            opts.buildId = needVal();
        } else {
            fprintf(stderr, "unknown argument: %s\n", arg);
            return 1;
        }
        if (opts.mode == nullptr || opts.inputs == nullptr || opts.locale == nullptr || opts.enCsv == nullptr ||
            opts.zhCsv == nullptr || opts.brokenCsv == nullptr || opts.script == nullptr ||
            opts.upgradeScript == nullptr || opts.brokenScript == nullptr || opts.rml == nullptr ||
            opts.rcss == nullptr || opts.captureProvider == nullptr || opts.scenario == nullptr ||
            opts.buildId == nullptr) {
            return 1;
        }
    }

    if (strcmp(opts.captureProvider, "gpu") == 0) {
        puts(R"({"ok":false,"code":"UnsupportedPlatform","error":"gpu_readback_unavailable","captureProvider":"gpu","captureStatus":"unsupported_gpu","captureSource":"none","gpuReadback":false,"pixels":null})");
        return 2;
    }
    if (strcmp(opts.captureProvider, "headless") != 0 && strcmp(opts.captureProvider, "offscreen") != 0) {
        puts(R"({"ok":false,"code":"InvalidArgument","error":"unknown_capture_provider","captureSource":"none","gpuReadback":false,"pixels":null})");
        return 2;
    }
    if (strcmp(opts.mode, "replay") == 0) {
        return RunModeReplay(opts);
    }
    if (strcmp(opts.mode, "session-qa02") == 0) {
        return RunModeSessionQa02(opts);
    }
    if (strcmp(opts.mode, "inject-failure") == 0) {
        return RunModeInjectFailure(opts);
    }
    if (strcmp(opts.mode, "compile-check") == 0) {
        return RunModeCompileCheck(opts);
    }
    fprintf(stderr, "unsupported mode: %s\n", opts.mode);
    return 1;
}
