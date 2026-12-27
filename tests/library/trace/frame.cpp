#include "app.hpp"

#include <string.h>

namespace sample_app {
namespace {

bool RouteHud(void* context, const nova::InputEdge& edge) noexcept {
    return static_cast<App*>(context)->hud.Input(edge);
}

void RouteGame(void* context, const nova::InputEdge&) noexcept {
    ++static_cast<App*>(context)->consumed;
}

Status Game(void* context, const nova::FrameView& view) noexcept {
    auto& app = *static_cast<App*>(context);
    ++app.games;
    const Status mounted = r::FrameMount(*app.resources.store, view.token, app.current).status;
    if (mounted != Status::Ok) {
        return mounted;
    }
#if defined(NOVA_TRACE_UPDATES)
    if (app.update.enabled) {
        const Status updated = UpdateFrame(app);
        if (updated != Status::Ok) {
            return updated;
        }
    }
#endif
    const Status routed = nova::RouteInput(view.token, {&app, RouteHud, RouteGame});
    if (routed != Status::Ok) {
        return routed;
    }
#if defined(NOVA_GRAPHICS_TRACE)
    if (app.action && app.action->mode == t::Mode::Exit) {
        return nova::RequestStop(app.runtime);
    }
#endif
#if defined(NOVA_TRACE_UPDATES)
    if (app.update.enabled) {
        return app.scenes.CaptureUpdate(*app.worlds.store) ? Status::Ok : Status::Failed;
    }
#endif
    return app.scenes.Capture(*app.worlds.store) ? Status::Ok : Status::Failed;
}

#if defined(NOVA_GRAPHICS_TRACE)
struct Observation {
    App& app;
    t::Plan plan{};
    Status status = Status::Failed;
};

void Accepted(void* context, const w::DrawFrame& frame, const g::Output& output, const g::Receipt& receipt) noexcept {
    auto& observed = *static_cast<Observation*>(context);
    App& app = observed.app;
    t::Frame saved{};
    observed.status = t::Save(*app.history, observed.plan, frame, output, receipt, saved);
    if (observed.status != Status::Ok) {
        return;
    }
    app.reply->frames[app.reply->frameCount++] = saved;
    if (saved.readback == t::Readback::Pending && observed.plan.capture == t::Capture::Delay &&
        receipt.readback == Status::Ok) {
        // A second submission may overwrite the target and scratch pixels before
        // the controller completes this particular readback.
        Late& late = app.late[app.lateCount++];
        late.key = saved.key;
        memcpy(late.pixels, output.readback.rgba, kBytes);
        app.lateOwner = app.action->session;
    }
}

Status Observe(App& app, const w::DrawRequest& request, g::Output& output) noexcept {
    const auto capture = app.action->capture;
    if (!app.history || !app.reply || app.reply->frameCount >= 2 ||
        (capture == t::Capture::Delay && app.lateCount >= 2)) {
        return Status::Capacity;
    }
    const bool overlay = request.viewCount == 2;
    const uint32_t sceneCount = overlay ? 2u : request.views[0].spanCount;
    t::Note notes[4]{};
    for (uint32_t i = 0; i < sceneCount; ++i) {
        const w::SceneDraw& scene = request.views[0].spans[i].scene;
        notes[i] = {0, i, 0, t::Kind::Scene, t::Source::Image, scene.style.tag, scene.component, scene.textureField};
    }
    if (overlay) {
        for (uint32_t i = 0; i < 2; ++i) {
            const g::BatchItem& item = output.batches[i];
            const auto& draw = request.views[item.view].spans[item.span].direct[item.item];
            notes[i + 2] = {item.view,
                            item.span,
                            item.item,
                            i ? t::Kind::Ui : t::Kind::Direct,
                            t::Source::Unknown,
                            draw.style.tag,
                            {},
                            0,
                            0,
                            item.batch};
        }
    }
    if (capture == t::Capture::Pixels || capture == t::Capture::Delay) {
        output.readback = {app.pixels, kBytes};
    }
    Observation observed{app, {capture, notes, overlay ? 4u : sceneCount}};
    const Status drawn = g::DrawObserved(*app.config.display, *app.worlds.store, request.frame, request, output,
                                         app.receipt, {&observed, Accepted});
#if defined(NOVA_TRACE_UPDATES)
    // The display is still busy inside Accepted. A failed history copy does
    // not undo the submission or create a new frozen history entry.
    if (app.update.enabled && drawn == Status::Ok) {
        const auto* saved = observed.status == Status::Ok ? &app.reply->frames[app.reply->frameCount - 1] : nullptr;
        const Status used = RecordUse(app, app.receipt, saved);
        if (observed.status == Status::Ok) {
            return used;
        }
    }
#endif
    return drawn == Status::Ok ? observed.status : drawn;
}
#endif

Status Draw(App& app, nova::FrameToken frame, bool overlay) noexcept {
    if (app.receipt.submission == UINT64_MAX) {
        return Status::Capacity;
    }
    uint32_t sceneCount = 2;
#if defined(NOVA_TRACE_UPDATES)
    if (app.update.enabled) {
        sceneCount = app.update.visible;
        if (!sceneCount || sceneCount > 2 || (overlay && sceneCount != 2)) {
            return Status::Invalid;
        }
    }
#endif
    w::DrawSpan spans[4]{};
    for (uint32_t i = 0; i < sceneCount; ++i) {
        spans[i].scene = {app.scenes.snapshots[i], app.scenes.sprites[i], 1};
    }
    const auto& surface = app.config.surface;
    w::DrawView views[]{{1, surface.target, surface.generation, 0, spans, overlay ? 3u : sceneCount},
                        {2, surface.target, surface.generation, 0, spans + 3, 1}};
    uint32_t offset = 0;
#if defined(NOVA_GRAPHICS_TRACE)
    if (app.action && app.action->mode == t::Mode::Shift) {
        offset = kWidth / 2;
    }
    if (app.action && app.action->mode == t::Mode::Fail) {
        views[0].maxRecords = 1; // The second real scene record exceeds this view's budget.
    }
#endif
    const auto& version = app.current.version;
    w::DrawRequest request{frame,
                           {},
                           {version.runtime, {}, version.mount, version.device},
                           app.receipt.submission + 1,
                           views,
                           overlay ? 2u : 1u};
    memcpy(request.version.revision, version.revision.bytes, sizeof(request.version.revision));
    memcpy(request.buildId, app.current.buildId.bytes, sizeof(request.buildId));
    g::Rect areas[2]{{offset, 0, kWidth - offset, kHeight}};
    g::BatchItem batches[]{{0, 2, 0, app.batch}, {1, 0, 0, app.batch}};
    g::Output output{areas, request.viewCount, overlay ? batches : nullptr, overlay ? 2u : 0u};
    r::Lease lease{};
    w::DirectDraw draws[2]{};
    if (overlay) {
        const Status acquired = r::AcquireBatch(*app.resources.store, app.batch, lease).status;
        if (acquired != Status::Ok) {
            return acquired;
        }
        if (lease.version != version || lease.key != kBlade) {
            const Status released = r::Release(*app.resources.store, lease).status;
            return released == Status::Ok ? Status::Stale : released;
        }
        const auto& key = lease.key;
        w::Binding binding{{key.guid, key.localId, key.hasLocalId, key.variant}, request.version, lease.serial};
        app.hud.Build(binding, offset, draws[0], draws[1], areas[1]);
#if defined(NOVA_TRACE_UPDATES)
        if (app.update.enabled && app.scenes.nested) {
            // Cover the edited preview in P/Q. The batch still samples the main
            // texture, so a mistaken switch to the preview changes the blend.
            constexpr uint32_t kPreviewX = 16;
            draws[0].transform.m02 += static_cast<float>(kPreviewX);
            areas[1].x += kPreviewX;
        }
#endif
        for (uint32_t i = 0; i < 2; ++i) {
            spans[2 + i].direct = &draws[i];
            spans[2 + i].count = 1;
        }
    }
    Status result{};
#if defined(NOVA_GRAPHICS_TRACE)
    if (app.action && app.action->capture != t::Capture::Off) {
        result = Observe(app, request, output);
    } else
#endif
    {
        result = g::Draw(*app.config.display, *app.worlds.store, frame, request, output, app.receipt);
#if defined(NOVA_TRACE_UPDATES)
        if (app.update.enabled && result == Status::Ok) {
            result = RecordUse(app, app.receipt, nullptr);
        }
#endif
    }
    if (lease.serial) {
        const Status released = r::Release(*app.resources.store, lease).status;
        if (result == Status::Ok) {
            result = released;
        }
    }
    // Runtime's synchronous submit callback cannot yield. A temporary draw
    // shortage rejects this submission without scheduling another game tick.
    return result == Status::Pending ? Status::Unavailable : result;
}

Status Submit(void* context, nova::FrameToken frame) noexcept {
    auto& app = *static_cast<App*>(context);
#if defined(NOVA_GRAPHICS_TRACE)
    if (app.action && app.action->mode == t::Mode::Double) {
        const Status first = Draw(app, frame, false);
        if (first != Status::Ok) {
            return first;
        }
        return Draw(app, frame, true);
    }
    return Draw(app, frame, app.action && app.action->mode == t::Mode::Overlay);
#else
    return Draw(app, frame, false);
#endif
}
} // namespace

Status App::Play(uint64_t nowNs) noexcept {
    nova::FrameToken frame{};
    const Status openedFrame = nova::BeginFrame(runtime, {nowNs, true}, frame);
    if (openedFrame != Status::Ok) {
        return openedFrame;
    }
    nova::FrameWork work{this, Game, Submit};
#if defined(NOVA_TRACE_UPDATES)
    if (update.enabled && !update.visible) {
        work.submit = nullptr;
    }
#endif
    const Status dispatched = nova::DispatchFrame(runtime, frame, work);
    const Status ended = nova::EndFrame(runtime, frame, report);
    const bool released = scenes.Release(*worlds.store);
#if defined(NOVA_GRAPHICS_TRACE)
    if (reply) {
        reply->report = report;
    }
#endif
    if (dispatched != Status::Ok) {
        return dispatched;
    }
    return ended == Status::Ok && !released ? Status::Failed : ended;
}
} // namespace sample_app
