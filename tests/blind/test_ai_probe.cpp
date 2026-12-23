#include "ai_probe.hpp"
#if PROBE_REAL_VM
#include "dascript_language.hpp"
#endif
#include <stdio.h>
#include <string.h>

using namespace nova;
using namespace nova::probe;
#define CHECK(...)                                                                                                     \
    do {                                                                                                               \
        if (!(__VA_ARGS__)) {                                                                                          \
            fprintf(stderr, "failure at line %d: %s\n", __LINE__, #__VA_ARGS__);                                       \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)

namespace {
constexpr char kPath[] = "res://patch/game.das";
constexpr char kGood[] = R"(options gen2
require nova_host
[export]
def hit(var host : HostState; delta : int) : int {
    let score = read_field(host, 7) + delta * 4
    write_field(host, 7, score)
    return score
}
)";
struct Surface final : Presentation, Readback {
    uint64_t epoch = 5, frame = 0, ticket = 0, tick = 0;
    bool destroyed = false, ready = false;
    Element elements[2]{};
    char label[32]{};
    uint8_t rgba[16][32][4]{};
    Layout Query(ViewState state) override {
        snprintf(label, sizeof label, "%d", state.bindScore ? state.score : 0);
        elements[0] = {"score", "span", label, 1, 1, 20, 4, true, false};
        elements[1] = {"hit", "button", "Hit", state.left, 8, 8, 6, true, true};
        return {32, 16, 3, state.revision + unsigned(destroyed), {elements, destroyed ? 0u : 2u}};
    }
    uint64_t Epoch() const override {
        return epoch;
    }
    Result<void> Submit(uint64_t id, ViewState state, unsigned width) override {
        if (width < 32 || ticket) {
            return Error{ErrorCode::OutOfCapacity};
        }
        auto layout = Query(state);
        for (auto& row : rgba) {
            for (auto& px : row) {
                px[0] = 8;
                px[1] = 12;
                px[2] = 20;
                px[3] = 255;
            }
        }
        for (size_t i = 0; i < layout.elements.Size(); ++i) {
            auto& e = layout.elements[i];
            int w = e.clickable ? e.w : (state.bindScore ? state.score : 0);
            for (int y = e.y; y < e.y + e.h && y < 16; ++y) {
                for (int x = e.x; x < e.x + w && x < 32; ++x) {
                    auto& px = rgba[y][x];
                    px[0] = e.clickable ? 20 : 240;
                    px[1] = e.clickable ? 160 : 180;
                    px[2] = e.clickable ? 220 : 40;
                }
            }
        }
        ticket = id;
        tick = state.tick;
        ++frame;
        ready = false;
        return {};
    }
    Result<Pixels> Poll(uint64_t id) override {
        if (id != ticket) {
            return Error{ErrorCode::InvalidHandle};
        }
        if (!ready) {
            ready = true;
            return Error{ErrorCode::InvalidState};
        }
        ticket = 0;
        return Pixels{frame, tick, epoch, 32, 16, {&rgba[0][0][0], sizeof rgba}};
    }
    void Cancel(uint64_t id) override {
        if (ticket == id) {
            ticket = 0;
        }
    }
};
// Protocol test double only. These bytes are never used as hardware evidence.
struct MockGpu final : GpuCaptureSource {
    uint64_t epoch = 5, frame = 40;
    bool repeatPresented = false;
    GpuCaptureRequest pending{};
    uint8_t pixel[4]{0, 0, 0, 255};
    CaptureSource Source() const noexcept override {
        return CaptureSource::GpuWebGL2;
    }
    bool SupportsReadback() const noexcept override {
        return true;
    }
    uint64_t DeviceEpoch() const noexcept override {
        return epoch;
    }
    uint64_t LastSubmittedFrameId() const noexcept override {
        return frame;
    }
    Result<void> SubmitGpuCapture(const GpuCaptureRequest& req) override {
        if (pending.taskId) {
            return Error{ErrorCode::InvalidState};
        }
        pending = req;
        if (!repeatPresented) {
            ++frame;
        }
        return {};
    }
    Result<Pixels> PollGpuCapture(uint64_t taskId) override {
        if (taskId != pending.taskId) {
            return Error{ErrorCode::InvalidHandle};
        }
        const auto req = pending;
        pending = {};
        return Pixels{frame, req.simTick, req.expectedDeviceEpoch, 1, 1, {pixel, sizeof pixel}, Source(), true,
                      req.sessionId, req.worldEpoch, req.inputSeq, req.domVersion};
    }
    void CancelGpuCapture(uint64_t taskId) noexcept override {
        if (taskId == pending.taskId) {
            pending = {};
        }
    }
};
struct Harness {
    Surface surface;
    LocalProbe probe;
    uint64_t seq = 0;
    Request Next() {
        return {91, probe.Info().worldEpoch, ++seq};
    }
    bool Snapshot(const char* fragment) {
        auto snapshot = probe.InspectSceneJson(Next());
        return snapshot && strstr(snapshot.Value().TryCStr(), fragment);
    }
};
bool Suite(AllocatorContext allocator, script::IScriptLanguage* language) {
    Harness h;
    auto& p = h.probe;
    Config cfg{91, 77};
    cfg.language = language;
    cfg.local = false;
    CHECK(!p.Open(allocator, cfg, 100));
    cfg.local = true;
    cfg.profile = BuildProfile::Shipping;
    CHECK(!p.Open(allocator, cfg, 100));
    cfg.profile = BuildProfile::Development;
    cfg.protocolVersion = 3;
    CHECK(!p.Open(allocator, cfg, 100));
    cfg.protocolVersion = 1;
    {
        LocalProbe blocked;
        auto limited = cfg;
        limited.permissions = Inspect;
        CHECK(blocked.Open(allocator, limited, 1));
        Injection hit{1, Action::Hit};
        CHECK(!blocked.InjectInput({91, 1, 1}, {&hit, 1}) && !blocked.StepHeadless({91, 1, 2}, 1).ok);
    }
    auto open = p.Open(allocator, cfg, 100);
    CHECK(open && open.Value().protocolVersion == 1 && open.Value().bundleDigest == 77 && p.Info().sessionId == 91 &&
          p.Info().worldKey && p.Info().currentTick == 0);
    auto player = p.Player();
    auto stale = h.Next();
    CHECK(p.ResetWithSeed(h.Next(), 100) && p.Info().worldEpoch == 2 && player.world != p.Player().world);
    CHECK(!p.StepHeadless(stale, 1).ok && !p.Destroy(h.Next(), player) && !p.StepHeadless({92, 2, 500}, 1).ok);
    puts("PASS PROBE-01");
    auto original = p.InspectSceneJson(h.Next());
    CHECK(original);
    FileUpdate broken[] = {
        {kPath, "options gen2\nrequire nova_host\n[export]\ndef hit(var host : HostState; delta : float) : int {}"},
        {"res://patch/hud.rml", "<rml>"},
        {"res://patch/game.json", "{\n \"delta\":true}"}};
    auto fail = p.CompileCheck(h.Next(), {broken, 3});
    CHECK(!fail.ok && fail.count == 3 && fail.diagnostics[0].line == 4 && fail.diagnostics[0].column == 39);
    CHECK(fail.diagnostics[2].line == 2 && fail.diagnostics[2].column == 10);
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(StringView(fail.diagnostics[i].file) == broken[i].virtualPath &&
              fail.diagnostics[i].code == ErrorCode::CompileFailed && fail.diagnostics[i].message[0]);
    }
    FileUpdate forbidden{kPath, "options gen2\nrequire nova_host\nunsafe {}"};
    CHECK(!p.CompileCheck(h.Next(), {&forbidden, 1}).ok);
    FileUpdate good{kPath, kGood};
    CHECK(p.CompileCheck(h.Next(), {&good, 1}).ok);
    auto after = p.InspectSceneJson(h.Next());
    CHECK(after && after.Value().View() == original.Value().View());
    puts("PASS PROBE-02");
    auto step = p.StepHeadless(h.Next(), 3, Optional<double>{1.0 / 60});
    CHECK(step.ok && step.startTick == 0 && step.endTick == 3 && step.stateHash && !step.scriptExceptions &&
          !step.assertionFailures && !step.nanDetections && !step.capacityOverflows);
    for (unsigned n = 0; n < 2; ++n) {
        auto rejected = p.StepHeadless(h.Next(), n ? kMaxTicksPerRequest + 1 : 0);
        CHECK(!rejected.ok && rejected.endTick == 3 && rejected.stateHash == step.stateHash &&
              rejected.error.code == ErrorCode::InvalidArgument);
    }
    auto dt = p.StepHeadless(h.Next(), 3, Optional<double>{0.02});
    CHECK(!dt.ok && dt.endTick == 3 && dt.error.code == ErrorCode::VersionMismatch);
    CHECK(p.ResetWithSeed(h.Next(), 100) && p.StepHeadless(h.Next(), 3).stateHash == step.stateHash);
    puts("PASS PROBE-03");
    CHECK(h.Snapshot("\"uiDom\":null") && h.Snapshot("\"cpuFrameMs\":null") && h.Snapshot("\"drawCalls\":null"));
    CHECK(p.Destroy(h.Next(), p.Player()) && h.Snapshot("\"entities\":[]") && !p.Destroy(h.Next(), p.Player()));
    Injection expired{5, Action::Hit};
    CHECK(p.InjectInput(h.Next(), {&expired, 1}));
    auto stopped = p.StepHeadless(h.Next(), 3);
    CHECK(!stopped.ok && stopped.startTick == 3 && stopped.endTick == 4 && stopped.scriptExceptions == 1 &&
          stopped.error.code == ErrorCode::InvalidHandle && !p.InspectSceneJson(h.Next()));
    CHECK(p.ResetWithSeed(h.Next(), 100) && p.Destroy(h.Next(), p.Player()));
    CHECK(p.StepHeadless(h.Next(), 4).stateHash == stopped.stateHash);
    Harness u;
    auto& q = u.probe;
    cfg.dom = &u.surface;
    cfg.pixels = &u.surface;
    CHECK(q.Open(allocator, cfg, 100) && u.Snapshot("\"clickable\":true"));
    u.surface.destroyed = true;
    CHECK(u.Snapshot("\"elements\":[]"));
    u.surface.destroyed = false;
    {
        struct GenericWorld final : WorldStateSource {
            ObservedField fields[3] = {
                ObservedField::Int("hp", 75),
                ObservedField::Bool("active", true),
                ObservedField::Text("mode", "guard"),
            };
            ObservedEntity entity{};
            uint64_t tick = 12;
            uint64_t hash = 0x123456789abcdef0ull;
            uint64_t seqNum = 9;
            uint64_t key = 0x0000000000020005ull;
            GenericWorld() {
                entity.handle = 0x000000010000002aull;
                entity.name = "Tower";
                entity.tag = "structure";
                entity.posX = 40.0;
                entity.posY = 24.0;
                entity.hasAabb = true;
                entity.aabbMinX = 32.0;
                entity.aabbMinY = 16.0;
                entity.aabbMaxX = 48.0;
                entity.aabbMaxY = 32.0;
                entity.observed = {fields, 3};
            }
            WorldSnapshotView QueryWorld() override {
                WorldSnapshotView view{};
                view.tick = tick;
                view.worldKey = key;
                view.stateHash = hash;
                view.revision = 4;
                view.inputAccepted = 3;
                view.inputConsumed = 3;
                view.inputLastSequence = seqNum;
                view.lastHitElementId = "btn_upgrade";
                view.stats.aliveEntities = 1;
                view.stats.drawCalls = Optional<uint32_t>{4u};
                view.stats.cpuFrameMs = Optional<double>{1.25};
                view.entities = {&entity, 1};
                return view;
            }
        };
        GenericWorld customWorld;
        MockGpu gpu;
        LocalProbe genericProbe;
        Config gcfg{95, 88};
        gcfg.gpuCapture = &gpu;
        gcfg.worldSource = &customWorld;
        struct Timing {
            uint64_t samples[4] = {0, 0, 0, 0};
            unsigned index = 0;
        } timing;
        gcfg.clockUser = &timing;
        gcfg.clockNs = [](void* raw) noexcept -> uint64_t {
            auto& clock = *static_cast<Timing*>(raw);
            return clock.samples[clock.index++ % 4u];
        };
        CHECK(genericProbe.Open(allocator, gcfg, 7));
        auto snap = genericProbe.InspectSceneJson({95, 1, 1});
        CHECK(snap && strstr(snap.Value().TryCStr(), "\"name\":\"Tower\"") &&
              strstr(snap.Value().TryCStr(), "\"tag\":\"structure\"") &&
              strstr(snap.Value().TryCStr(), "\"hp\":75") &&
              strstr(snap.Value().TryCStr(), "\"active\":true") &&
              strstr(snap.Value().TryCStr(), "\"mode\":\"guard\"") &&
              strstr(snap.Value().TryCStr(), "\"drawCalls\":4") &&
              strstr(snap.Value().TryCStr(), "\"lastHit\":\"btn_upgrade\"") &&
              !strstr(snap.Value().TryCStr(), "\"Player\"") &&
              !strstr(snap.Value().TryCStr(), "\"score\""));
        Request capReq{95, 1, 2};
        CHECK(genericProbe.CaptureFrameGpu(capReq));
        auto capFrame = genericProbe.CompleteGpuFrame(capReq);
        CHECK(capFrame && capFrame.Value().tick == customWorld.tick &&
              capFrame.Value().inputSeq == customWorld.seqNum &&
              capFrame.Value().stateHash == customWorld.hash);
        CHECK(!capFrame.Value().metrics.timingsAvailable);
        gpu.repeatPresented = true;
        const Request zero{95, 1, 3};
        CHECK(genericProbe.CapturePresentedFrameGpu(zero, 32, 0).Code() == ErrorCode::InvalidState);
        const Request mismatch{95, 1, 4};
        CHECK(genericProbe.CapturePresentedFrameGpu(mismatch, 32, 42).Code() == ErrorCode::VersionMismatch);
        CHECK(!gpu.pending.taskId);
        timing = {{100, 120, 140, 160}, 0};
        const Request again{95, 1, 5};
        CHECK(genericProbe.CapturePresentedFrameGpu(again, 32, 41));
        CHECK(genericProbe.CompleteGpuFrame(capReq).Code() == ErrorCode::InvalidHandle);
        CHECK(!genericProbe.CaptureFrameGpu({95, 1, 6}));
        const auto same = genericProbe.CompleteGpuFrame(again);
        CHECK(same && same.Value().frameId == capFrame.Value().frameId &&
              same.Value().taskId != capFrame.Value().taskId && same.Value().metrics.timingsAvailable &&
              same.Value().metrics.submitDurationNs == 20 && same.Value().metrics.waitDurationNs == 20 &&
              same.Value().metrics.encodeDurationNs == 20);
        CHECK(genericProbe.CaptureFrameGpu({95, 1, 7}).Code() == ErrorCode::InvalidState);
        CHECK(!gpu.pending.taskId);
        timing = {{130, 120, 140, 160}, 0};
        const Request reversed{95, 1, 8};
        CHECK(genericProbe.CapturePresentedFrameGpu(reversed, 32, 41));
        const auto untimed = genericProbe.CompleteGpuFrame(reversed);
        CHECK(untimed && !untimed.Value().metrics.timingsAvailable);
        ++customWorld.key;
        CHECK(genericProbe.CapturePresentedFrameGpu({95, 1, 9}, 32, 41).Code() == ErrorCode::CrossContext);
        --customWorld.key;
        ++customWorld.hash;
        CHECK(genericProbe.CapturePresentedFrameGpu({95, 1, 10}, 32, 41).Code() == ErrorCode::VersionMismatch);
        --customWorld.hash;
        ++customWorld.seqNum;
        CHECK(genericProbe.CapturePresentedFrameGpu({95, 1, 11}, 32, 41).Code() == ErrorCode::VersionMismatch);
        --customWorld.seqNum;
        ++customWorld.tick;
        CHECK(genericProbe.CapturePresentedFrameGpu({95, 1, 12}, 32, 41).Code() == ErrorCode::VersionMismatch);
        --customWorld.tick;
        CHECK(!gpu.pending.taskId);
        const Request valid{95, 1, 13};
        CHECK(genericProbe.CapturePresentedFrameGpu(valid, 32, 41));
        CHECK(genericProbe.CompleteGpuFrame({96, 1, 13}).Code() == ErrorCode::InvalidHandle);
        CHECK(genericProbe.CompleteGpuFrame(valid));
        CHECK(genericProbe.ResetWithSeed({95, 1, 14}, 7));
        CHECK(genericProbe.CapturePresentedFrameGpu({95, 2, 15}, 32, 41).Code() == ErrorCode::CrossContext);
        ++gpu.frame;
        const Request retiredCapture{95, 2, 16};
        CHECK(genericProbe.CapturePresentedFrameGpu(retiredCapture, 32, 42));
        CHECK(genericProbe.Close() && !gpu.pending.taskId);
        CHECK(genericProbe.CompleteGpuFrame(retiredCapture).Code() == ErrorCode::InvalidHandle);
        CHECK(genericProbe.Open(allocator, gcfg, 7));
        const Request fresh{95, genericProbe.Info().worldEpoch, retiredCapture.requestId};
        CHECK(fresh.worldEpoch > retiredCapture.worldEpoch);
        CHECK(genericProbe.CapturePresentedFrameGpu(fresh, 32, 42));
        CHECK(genericProbe.CompleteGpuFrame(retiredCapture).Code() == ErrorCode::InvalidHandle);
        CHECK(genericProbe.CompleteGpuFrame(fresh));
        CHECK(genericProbe.CapturePresentedFrameGpu({95, fresh.worldEpoch, UINT64_MAX}, 32, 42));
        CHECK(genericProbe.CompleteGpuFrame({95, fresh.worldEpoch, UINT64_MAX}));
        CHECK(genericProbe.CapturePresentedFrameGpu({95, fresh.worldEpoch, 0}, 32, 42).Code() ==
              ErrorCode::DuplicateKey);
        CHECK(genericProbe.CapturePresentedFrameGpu({95, fresh.worldEpoch, 1}, 32, 42).Code() ==
              ErrorCode::DuplicateKey);

    }
    puts("PASS PROBE-04");
    CHECK(p.ResetWithSeed(h.Next(), 100));
    Injection pair[] = {{1, Action::Hit}, {0, Action::Hit}};
    CHECK(!p.InjectInput(h.Next(), {pair, 2}));
    pair[1] = {1, Action::Click, 4, 9};
    CHECK(!p.InjectInput(h.Next(), {pair, 2}));
    CHECK(p.StepHeadless(h.Next(), 1).ok && h.Snapshot("\"score\":0"));
    pair[0].targetTick = 3;
    auto id = h.Next();
    CHECK(p.InjectInput(id, {pair, 1}) && !p.InjectInput(id, {pair, 1}) && p.StepHeadless(h.Next(), 1).ok &&
          h.Snapshot("\"score\":0"));
    CHECK(p.StepHeadless(h.Next(), 1).ok && h.Snapshot("\"score\":1") && h.Snapshot("\"consumed\":\"1\""));
    pair[0].targetTick = 4;
    CHECK(p.InjectInput(h.Next(), {pair, 1}) && p.ResetWithSeed(h.Next(), 100) && p.StepHeadless(h.Next(), 4).ok &&
          h.Snapshot("\"score\":0"));
    CHECK(q.InjectInput(u.Next(), {pair + 1, 1}) && q.StepHeadless(u.Next(), 1).ok &&
          u.Snapshot("\"lastHit\":\"hit\"") && u.Snapshot("\"score\":1"));
    puts("PASS PROBE-05");
    CHECK(p.CaptureFramePng(h.Next()).GetError().code == ErrorCode::UnsupportedPlatform);
    auto ticket = u.Next();
    CHECK(q.CaptureFramePng(ticket) && !q.CompleteFrame(ticket));
    CHECK(q.StepHeadless(u.Next(), 1).ok);
    auto image = q.CompleteFrame(ticket);
    CHECK(image && image.Value().frameId == 1 && image.Value().tick == 1 && image.Value().deviceEpoch == 5 &&
          image.Value().png.Size() > 2048 && !q.CompleteFrame(ticket));
    ticket = u.Next();
    CHECK(q.CaptureFramePng(ticket));
    ++u.surface.epoch;
    CHECK(q.CompleteFrame(ticket).GetError().code == ErrorCode::DeviceLost && !u.surface.ticket);
    ticket = u.Next();
    CHECK(q.CaptureFramePng(ticket) && q.ResetWithSeed(u.Next(), 42) && !u.surface.ticket && !q.CompleteFrame(ticket));
    {
        MockGpu gpu;
        Harness replay;
        Config config{91, 77};
        config.dom = &replay.surface;
        config.gpuCapture = &gpu;
        auto& probe = replay.probe;
        CHECK(probe.Open(allocator, config, 42));
        auto first = replay.Next();
        CHECK(probe.CaptureFrameGpu(first) && probe.CompleteGpuFrame(first));
        gpu.frame = 40;
        CHECK(probe.CaptureFrameGpu(replay.Next()).Code() == ErrorCode::InvalidState && !gpu.pending.taskId);
        auto lost = replay.Next();
        CHECK(probe.CaptureFrameGpu(lost));
        ++gpu.epoch;
        gpu.frame = 0;
        CHECK(probe.CompleteGpuFrame(lost).Code() == ErrorCode::DeviceLost && !gpu.pending.taskId);
        auto recovered = replay.Next();
        CHECK(probe.CaptureFrameGpu(recovered) && !probe.CompleteGpuFrame(lost));
        Injection hit{1, Action::Hit};
        CHECK(probe.InjectInput(replay.Next(), {&hit, 1}) && probe.StepHeadless(replay.Next(), 1).ok);
        auto before = probe.CompleteGpuFrame(recovered);
        CHECK(before && before.Value().deviceEpoch == 6 && before.Value().frameId == 1 && before.Value().tick == 0 &&
              before.Value().inputSeq == 0 && before.Value().domVersion == 1);
        auto next = replay.Next();
        CHECK(probe.CaptureFrameGpu(next));
        auto current = probe.CompleteGpuFrame(next);
        CHECK(current && current.Value().frameId == 2 && current.Value().tick == 1 && current.Value().inputSeq > 0 &&
              current.Value().domVersion == 2 && replay.Snapshot("\"score\":1"));
    }
    puts("PASS PROBE-06");
    const char* denied[] = {
        "../game.das", "res://patch/../game.das", "res://patch/a.dll",          "user://save/game.json",
        "C:/game.das", "res://patch/game.exe",    "res://patch/nested/game.das"};
    for (auto path : denied) {
        FileUpdate bad{path, kGood};
        CHECK(!p.HotReload(h.Next(), 77, {&bad, 1}));
    }
    char huge[kMaxBytes + 2]{};
    FileUpdate large{kPath, {huge, sizeof huge}};
    FileUpdate five[5]{};
    CHECK(!p.HotReload(h.Next(), 77, {&large, 1}) && !p.HotReload(h.Next(), 77, {five, 5}) &&
          !p.HotReload(h.Next(), 76, {&good, 1}));
    auto pending = h.Next();
    CHECK(p.HotReload(pending, 77, {&good, 1}) && p.ResetWithSeed(h.Next(), 100) && !p.CommitBoundary(pending) &&
          p.Info().bundleDigest == 77);
    pending = h.Next();
    auto accepted = p.HotReload(pending, 77, {&good, 1});
    CHECK(accepted && !accepted.Value().committed && !p.CommitBoundary({90, pending.worldEpoch, pending.requestId}));
    pair[0].targetTick = 1;
    CHECK(p.InjectInput(h.Next(), {pair, 1}) && p.StepHeadless(h.Next(), 1).ok && h.Snapshot("\"score\":1"));
    auto committed = p.CommitBoundary(pending);
    CHECK(committed && committed.Value().committed && committed.Value().preservedFields == 1 &&
          !p.CommitBoundary(pending) && p.Info().currentTick == 1 && p.Info().bundleDigest != 77 &&
          h.Snapshot("\"score\":1"));
    CHECK(!p.HotReload(h.Next(), p.Info().bundleDigest, {broken, 3}));
    pair[0].targetTick = 2;
    CHECK(p.InjectInput(h.Next(), {pair, 1}) && p.StepHeadless(h.Next(), 1).ok && h.Snapshot("\"score\":5"));
    FileUpdate tune{"res://patch/game.json", R"({"delta":2})"};
    pending = h.Next();
    CHECK(p.HotReload(pending, p.Info().bundleDigest, {&tune, 1}) && p.CommitBoundary(pending));
    pair[0].targetTick = 3;
    CHECK(p.InjectInput(h.Next(), {pair, 1}) && p.StepHeadless(h.Next(), 1).ok && h.Snapshot("\"score\":13"));
    puts("PASS PROBE-07");
    return true;
}

bool Round(AllocatorContext a, script::IScriptLanguage* language, char** args) {
    Harness h;
    auto& p = h.probe;
    Config cfg{91, 77};
    cfg.language = language;
    cfg.dom = &h.surface;
    cfg.pixels = &h.surface;
    CHECK(p.Open(a, cfg, 123));
    FileUpdate files[] = {
        {kPath, args[1]}, {"res://patch/hud.rml", args[2]}, {"res://patch/hud.rcss", args[3]}, {kPath, args[4]}};
    for (unsigned i = 0; i < 2; ++i) {
        Span<const FileUpdate> updates = i ? Span<const FileUpdate>(files + 3, 1) : Span<const FileUpdate>(files, 3);
        auto check = p.CompileCheck(h.Next(), updates);
        if (!check.ok) {
            auto& d = check.diagnostics[0];
            printf("ERROR {\"file\":\"%s\",\"line\":%u,\"column\":%u,\"code\":%u,\"message\":\"%s\"}\n", d.file, d.line,
                   d.column, unsigned(d.code), d.message);
            return true;
        }
        auto req = h.Next();
        auto stage = p.HotReload(req, p.Info().bundleDigest, updates);
        CHECK(stage && p.CommitBoundary(req) && p.Info().currentTick == i);
        Injection event{i + 1, i ? Action::Click : Action::Hit, 4, 9};
        CHECK(p.InjectInput(h.Next(), {&event, 1}));
        auto step = p.StepHeadless(h.Next(), 1);
        CHECK(step.ok);
        auto json = p.InspectSceneJson(h.Next());
        CHECK(json);
        printf("SNAP %s\n", json.Value().TryCStr());
        auto capture = h.Next();
        CHECK(p.CaptureFramePng(capture) && !p.CompleteFrame(capture));
        auto result = p.CompleteFrame(capture);
        CHECK(result);
        auto& f = result.Value();
        printf("PNG %u %u %u %u ", unsigned(f.taskId), unsigned(f.frameId), unsigned(f.tick), unsigned(f.deviceEpoch));
        for (size_t j = 0; j < f.png.Size(); ++j) {
            printf("%02x", unsigned(f.png.Data()[j]));
        }
        puts("");
    }
    return true;
}
} // namespace
int main(int argc, char** argv) {
    HeapAllocator heap;
    {
        script::IScriptLanguage* language = nullptr;
#if PROBE_REAL_VM
        script::DaScriptLanguage vm(heap.Context());
        language = &vm;
#endif
        if (argc == 1) {
            if (!Suite(heap.Context(), language)) {
                return 1;
            }
        } else if (argc != 5 || !Round(heap.Context(), language, argv)) {
            return 2;
        }
    }
    if (heap.ActiveCount() || heap.ActiveBytes()) {
        return 3;
    }
    puts("ACTIVE count=0 bytes=0");
    return 0;
}
