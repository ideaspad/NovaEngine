#include "case.hpp"

#include "app.hpp"
#include <stdio.h>
#include <string.h>

namespace surface_case {
namespace {
using namespace sample_app;
using U64 = unsigned long long;
constexpr uint32_t kCapacity = 96 * 64 * 4;
constexpr g::Rect kAreas[]{{0, 0, 64, 32}, {64, 48, 32, 16}, {0, 0, 64, 32}};
constexpr uint32_t kSteps = 3;

// Single process, single host, one runtime. Keep each readback in its own
// caller-owned buffer until all original keys have been queried.
App app;
t::History* history = nullptr;
t::Frame saved[kSteps]{};
uint8_t pixels[kSteps][kCapacity]{};
uint8_t redraw[kCapacity]{};
uint32_t stage = 0;
nova::FrameToken first{};
g::Receipt replay{};
uint32_t awaiting = 0;

bool Expect(Status actual, Status expected, const char* what) noexcept {
    if (actual != expected) {
        fprintf(stderr, "stage=%u %s got=%u expected=%u\n", stage, what, unsigned(actual), unsigned(expected));
        return false;
    }
    return true;
}

struct Observed {
    t::Plan plan{};
    bool accepted = false;
};

void Accepted(void* context, const w::DrawFrame& draw, const g::Output& output, const g::Receipt& receipt) noexcept {
    auto& observed = *static_cast<Observed*>(context);
    const auto resize = g::Resize(*app.config.display, app.config.surface);
    observed.accepted =
        Expect(resize, Status::Reentrant, "accepted resize") &&
        Expect(t::Save(*history, observed.plan, draw, output, receipt, saved[stage]), Status::Ok, "save");
}

Status Game(void*, const nova::FrameView& view) noexcept {
    ++app.games;
    const auto selected = r::FrameMount(*app.resources.store, view.token, app.current);
    if (selected.status != Status::Ok) {
        return selected.status;
    }
    if (!Expect(g::Resize(*app.config.display, app.config.surface), Status::Conflict, "game resize") ||
        !app.scenes.Capture(*app.worlds.store)) {
        return Status::Failed;
    }
    return Status::Ok;
}

Status Submit(void*, nova::FrameToken frame) noexcept {
    auto& display = *app.config.display;
    auto& worlds = *app.worlds.store;
    w::DrawSpan spans[2]{};
    t::Note notes[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        auto& scene = spans[i].scene;
        scene = {app.scenes.snapshots[i], app.scenes.sprites[i], 1};
        notes[i] = {0, i, 0, t::Kind::Scene, t::Source::Image, scene.style.tag, scene.component, scene.textureField};
    }
    const auto& surface = app.config.surface;
    w::DrawView view{1, surface.target, surface.generation, 0, spans, 2};
    const auto& version = app.current.version;
    w::DrawRequest request{frame, {}, {version.runtime, {}, version.mount, version.device}, app.receipt.submission + 1,
                           &view, 1};
    memcpy(request.version.revision, version.revision.bytes, sizeof(request.version.revision));
    memcpy(request.buildId, app.current.buildId.bytes, sizeof(request.buildId));
    const uint32_t bytes = surface.width * surface.height * 4;
    g::Output output{&kAreas[stage], 1, nullptr, 0, {pixels[stage], bytes}};
    g::Receipt untouched = app.receipt;
    if (stage) {
        --view.targetGeneration;
        if (!Expect(g::Draw(display, worlds, frame, request, output, untouched), Status::Stale, "old target")) {
            return Status::Failed;
        }
        ++view.targetGeneration;
        ++request.submission;
    }
    --output.readback.bytes;
    if (!Expect(g::Draw(display, worlds, frame, request, output, untouched), Status::Capacity, "short buffer") ||
        untouched.token != app.receipt.token || untouched.submission != app.receipt.submission) {
        return Status::Failed;
    }
    ++output.readback.bytes;
    ++request.submission;
    Observed observed{{stage ? t::Capture::Pixels : t::Capture::Delay, notes, 2}};
    const auto submitted = g::DrawObserved(display, worlds, frame, request, output, app.receipt, {&observed, Accepted});
    if (!Expect(submitted, Status::Ok, "draw") || !observed.accepted) {
        return Status::Failed;
    }
    return Status::Ok;
}

bool SameSubmission(const g::Receipt& receipt, const t::Key& key) noexcept {
    const auto& mount = receipt.mount;
    return receipt.frame == key.frame && receipt.submission == key.submission && receipt.target == key.target &&
           receipt.targetGeneration == key.targetGeneration && receipt.records == 2 &&
           receipt.token.runtime == app.runtime && key.frame.runtime == app.runtime &&
           mount.version == app.current.version && mount.version.runtime == app.runtime &&
           mount.version.mount == key.mount && mount.version.revision == key.revision && mount.buildId == key.buildId &&
           mount.sourceMap == key.sourceMap && mount.delivery == key.delivery && mount.buildId == app.current.buildId &&
           mount.sourceMap == app.current.sourceMap && mount.delivery == app.current.delivery;
}

bool FirstUses() noexcept {
    auto& display = *app.config.display;
    nova::FrameToken image{};
    if (!Expect(g::First(display, kBlade, image), Status::Ok, "first texture") || image != first) {
        return false;
    }
    for (const auto& sprite : app.scenes.sprites) {
        nova::FrameToken component{};
        if (!Expect(g::First(display, sprite, 1, kBlade, component), Status::Ok, "first component") ||
            component != first) {
            return false;
        }
    }
    return true;
}

bool DrawFrame() noexcept {
    nova::FrameToken frame{};
    app.previousNs += 16666667;
    if (!Expect(nova::BeginFrame(app.runtime, {app.previousNs, true}, frame), Status::Ok, "begin")) {
        return false;
    }
    const auto dispatched = nova::DispatchFrame(app.runtime, frame, {&app, Game, Submit});
    const auto ended = nova::EndFrame(app.runtime, frame, app.report);
    const bool released = app.scenes.Release(*app.worlds.store);
    const auto& result = saved[stage];
    const auto& surface = app.config.surface;
    return Expect(dispatched, Status::Ok, "dispatch") && Expect(ended, Status::Ok, "end") && released &&
           app.report.closed && app.report.submitted && result.key.frame == frame && result.records == 2 &&
           SameSubmission(app.receipt, result.key) && result.key.token == app.receipt.token &&
           result.platform == app.current.target && !app.receipt.redrawn && result.width == surface.width &&
           result.height == surface.height && result.key.target == surface.target &&
           result.key.targetGeneration == surface.generation && result.present == Status::Ok &&
           result.readback == (stage ? t::Readback::Ready : t::Readback::Pending);
}

bool Reconfigure() noexcept {
    const auto prior = app.config.surface;
    auto next = prior;
    ++next.generation;
    next.width = stage == 1 ? 96 : 64;
    next.height = stage == 1 ? 64 : 32;
    auto& display = *app.config.display;
    g::Stats before{};
    g::Stats after{};
    auto invalid = next;
    invalid.width = 0;
    auto other = next;
    ++other.target;
    auto mismatch = next;
    ++mismatch.width;
    g::Receipt untouched = replay;
    if (!Expect(g::Inspect(display, before), Status::Ok, "before") ||
        !Expect(g::Resize(display, invalid), Status::Invalid, "empty") ||
        !Expect(g::Resize(display, prior), Status::Stale, "generation") ||
        !Expect(g::Resize(display, other), Status::Stale, "replacement") ||
        !SetClient(prior, next.width, next.height) ||
        !Expect(g::Recover(display, next), Status::Conflict, "recovery without loss") ||
        !Expect(g::Redraw(display, {}, untouched), Status::Unavailable, "host changed") ||
        !Expect(g::Resize(display, mismatch), Status::Unavailable, "wrong extent") ||
        app.config.surface.generation != prior.generation || app.config.surface.width != prior.width ||
        app.config.surface.height != prior.height || !Expect(g::Resize(display, next), Status::Ok, "resize") ||
        !Expect(g::Resize(display, next), Status::Stale, "repeat resize") ||
        !Expect(g::Redraw(display, {}, untouched), Status::Unavailable, "expired packet") ||
        !Expect(g::Inspect(display, after), Status::Ok, "after")) {
        return false;
    }
    const auto& bound = app.config.surface;
    return untouched.token == replay.token && bound.generation == next.generation && bound.target == next.target &&
           bound.width == next.width && bound.height == next.height && before.device == after.device &&
           before.submitted == after.submitted && before.presented == after.presented &&
           before.uploads == after.uploads && after.state == g::State::Ready;
}

bool FinishOriginal() noexcept {
    const auto& key = saved[0].key;
    auto wrong = key;
    wrong.targetGeneration = saved[1].key.targetGeneration;
    const auto ready = t::Readback::Ready;
    return Expect(t::Complete(*history, wrong, ready, pixels[0], kBytes), Status::Stale, "foreign generation") &&
           Expect(t::Complete(*history, key, ready, pixels[1], kCapacity), Status::Invalid, "foreign size") &&
           Expect(t::Complete(*history, key, ready, pixels[0], kBytes), Status::Ok, "late original") &&
           Expect(t::Complete(*history, key, ready, pixels[0], kBytes), Status::Conflict, "duplicate completion");
}

bool CheckView(uint32_t index, t::View& view) noexcept {
    const auto& original = saved[index];
    const auto& area = kAreas[index];
    if (!Expect(t::Find(*history, original.key, view), Status::Ok, "find") || view.frame.key != original.key ||
        view.frame.width != original.width || view.frame.height != original.height || view.frame.records != 2 ||
        view.frame.readback != t::Readback::Ready || !view.rows || !view.pixels ||
        view.bytes != original.width * original.height * 4 ||
        memcmp(view.pixels, pixels[index], static_cast<size_t>(view.bytes))) {
        return false;
    }
    for (uint32_t i = 0; i < 2; ++i) {
        const auto& row = view.rows[i];
        const auto& m = row.transform;
        const uint64_t prefab = 0xc300000000000021ull + i;
        if (row.index != i || row.note.component != app.scenes.sprites[i] || row.note.kind != t::Kind::Scene ||
            row.note.source != t::Source::Image || row.note.field != 1 || row.texture != kBlade || row.root != prefab ||
            row.asset != prefab || row.node != 1 || row.siteCount || row.localId != 11 || row.clip.x != area.x ||
            row.clip.y != area.y || row.clip.width != area.width || row.clip.height != area.height || m.m00 != 16 ||
            m.m01 != 0 || m.m02 != 16.0f * static_cast<float>(i) || m.m10 != 0 || m.m11 != 16 || m.m12 != 0) {
            return false;
        }
    }
    // Probe the entire original surface, including both sides of the seam.
    // Only this opaque fixture permits equating geometric hits with red pixels.
    for (uint32_t y = 0; y < original.height; ++y) {
        for (uint32_t x = 0; x < original.width; ++x) {
            const bool hit = x >= area.x && x < area.x + 32 && y >= area.y && y < area.y + 16;
            const auto* pixel = view.pixels + (y * original.width + x) * 4;
            t::Page page{};
            if (t::Query(view, {{x, y, 1, 1}}, page) != Status::Ok || page.truncated || page.count != (hit ? 1u : 0u) ||
                (hit && page.indices[0] != (x - area.x) / 16) || pixel[0] != (hit ? 255 : 0) || pixel[1] || pixel[2] ||
                pixel[3] != 255) {
                return false;
            }
        }
    }
    return true;
}

bool Render() noexcept {
    auto& display = *app.config.display;
    if (!stage) {
        first = app.receipt.frame;
    }
    if ((stage && !Reconfigure()) || !FirstUses() || !DrawFrame() || !FirstUses() ||
        (stage == 1 && !FinishOriginal())) {
        return false;
    }
    const auto& original = saved[stage];
    const auto& key = original.key;
    const uint32_t bytes = original.width * original.height * 4;
    if (!Expect(g::Redraw(display, {redraw, bytes}, replay), Status::Ok, "redraw")) {
        return false;
    }
    return FirstUses() && SameSubmission(replay, key) && replay.redrawn && replay.present == Status::Ok &&
           replay.readback == Status::Ok && replay.targetGeneration == key.targetGeneration &&
           replay.frame == key.frame && replay.width == original.width && replay.height == original.height &&
           replay.token.device == key.token.device && replay.token.epoch == key.token.epoch &&
           replay.token.value > key.token.value && !memcmp(redraw, pixels[stage], bytes);
}

void Hex(const uint8_t* data, uint32_t bytes, char* out) noexcept {
    constexpr char digits[] = "0123456789abcdef";
    for (uint32_t n = 0; n < bytes; ++n) {
        out[n * 2] = digits[data[n] >> 4];
        out[n * 2 + 1] = digits[data[n] & 15];
    }
    out[bytes * 2] = '\0';
}

bool Report() noexcept {
    static char rgba[kCapacity * 2 + 1];
    for (uint32_t i = 0; i < kSteps; ++i) {
        t::View view{};
        bool done = false;
        if (!CheckView(i, view) || g::Completed(*app.config.display, view.frame.key.token, done) != Status::Ok ||
            !done) {
            fprintf(stderr, "invalid original %u\n", i);
            return false;
        }
        const auto& key = view.frame.key;
        const auto& clip = view.rows[0].clip;
        char build[65];
        char revision[65];
        char map[65];
        char delivery[65];
        Hex(key.buildId.bytes, 32, build);
        Hex(key.revision.bytes, 32, revision);
        Hex(key.sourceMap.bytes, 32, map);
        Hex(key.delivery.bytes, 32, delivery);
        Hex(view.pixels, static_cast<uint32_t>(view.bytes), rgba);
        if (printf(
                "{\"run\":\"%016llx\",\"stage\":%u,\"width\":%u,\"height\":%u,"
                "\"runtime\":[%u,%u],\"buildId\":\"%s\",\"revision\":\"%s\",\"sourceMap\":\"%s\",\"delivery\":\"%s\","
                "\"target\":%llu,\"generation\":%llu,\"device\":%llu,\"epoch\":%llu,\"token\":%llu,"
                "\"mount\":%llu,\"first\":%llu,\"frame\":%llu,\"submission\":%llu,"
                "\"clip\":[%u,%u,%u,%u],\"guid\":\"%016llx\",\"slice\":%llu,"
                "\"roots\":[\"%016llx\",\"%016llx\"],\"rgba\":\"%s\"}\n",
                U64(app.run), i, view.frame.width, view.frame.height, key.frame.runtime.id,
                key.frame.runtime.generation, build, revision, map, delivery, U64(key.target),
                U64(key.targetGeneration), U64(key.token.device), U64(key.token.epoch), U64(key.token.value),
                U64(key.mount), U64(first.frameId), U64(key.frame.frameId), U64(key.submission), clip.x, clip.y,
                clip.width, clip.height, U64(view.rows[0].texture.guid), U64(view.rows[0].texture.localId),
                U64(view.rows[0].root), U64(view.rows[1].root), rgba) < 0 ||
            fflush(stdout)) {
            return false;
        }
    }
    return true;
}
} // namespace

bool Start(const nova::graphics::Surface& surface, int argc, char** argv) noexcept {
    return app.Start(surface, argc, argv);
}

bool Tick() noexcept {
    if (!app.Tick()) {
        nova::trace::Close(history);
        return false;
    }
    if (!app.Accepting()) {
        return true;
    }
    app.state = t::State::Paused;
    bool ok = true;
    if (!history) {
        ok = Expect(t::Open(app.runtime, {kSteps, 2, kCapacity}, history), Status::Ok, "history");
    }
    if (ok && !awaiting) {
        ok = Render();
        if (ok) {
            awaiting = 1;
            return true;
        }
    } else if (ok) {
        bool done = false;
        ok = Expect(g::Completed(*app.config.display, replay.token, done), Status::Ok, "completion");
        if (ok && !done && ++awaiting <= 240) {
            return true;
        }
        ok = ok && done;
        if (ok && ++stage < kSteps) {
            awaiting = 0;
            return true;
        }
        ok = ok && Report();
    }
    if (!ok) {
        fprintf(stderr, "surface failed stage=%u awaiting=%u games=%llu\n", stage, awaiting, U64(app.games));
    }
    t::Close(history);
    app.Finish(!ok);
    return true;
}

int Exit() noexcept {
    return stage == kSteps ? app.Exit() : 1;
}
} // namespace surface_case
