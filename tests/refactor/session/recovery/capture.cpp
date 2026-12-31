#include "capture.hpp"

#include "hidden_window.hpp"

#include <nova/graphics_trace.hpp>

#include <stdio.h>
#include <string.h>
#include <wchar.h>

#if !NOVA_LIBRARY_DEVELOPMENT || !NOVA_LIBRARY_MANAGED
#error Recovery is restricted to the private managed development build.
#endif

namespace rfobs {
namespace {
namespace g = nova::graphics;
namespace w = nova::world;
using nova::Status;

// One private window and one runtime, both confined to the owner thread.
struct Submission {
    g::Receipt receipt{};
    uint64_t viewport = 0;
    uint64_t tags[nova::project::kMaxSprites]{};
    uint64_t games = 0;
    uint32_t calls = 0;
    uint32_t version = 0;
    bool accepted = false;
};
thread_local Submission* current = nullptr;
Submission pending{};
uint8_t pixels[960 * 540 * 4]{};

// Borrow the accepted packet only inside the synchronous callback. Do not reenter the engine.
void Observe(void* context, const w::DrawFrame& frame, const g::Output& output, const g::Receipt& receipt) noexcept {
    auto& capture = *static_cast<Submission*>(context);
    ++capture.calls;
    const auto& mount = receipt.mount;
    if (frame.frame != receipt.frame || frame.submission != receipt.submission || !frame.submission || !frame.views ||
        frame.viewCount != 1 || !frame.records || !frame.recordCount ||
        frame.recordCount > nova::project::kMaxSprites || frame.recordCount != receipt.records ||
        frame.version.runtime != mount.version.runtime || frame.version.mount != mount.version.mount ||
        frame.version.device != mount.version.device || memcmp(frame.buildId, mount.buildId.bytes, 32) ||
        memcmp(frame.version.revision, mount.version.revision.bytes, 32) || output.areaCount || output.areas ||
        !output.batches || output.batchCount != frame.recordCount) {
        return;
    }
    const auto& view = frame.views[0];
    if (!view.viewport || view.target != receipt.target || view.targetGeneration != receipt.targetGeneration ||
        view.pass || view.first || view.count != frame.recordCount) {
        return;
    }
    for (uint32_t i = 0; i < frame.recordCount; ++i) {
        const w::DrawRecord& item = frame.records[i];
        const g::BatchItem& batch = output.batches[i];
        if (item.span || item.item != i || item.stableOrder != i + 1 || item.group.mode != w::DrawOrder::Painter ||
            item.texture.version != frame.version || !item.texture.key.guid || !item.texture.lease ||
            item.texture.key.variant || item.texture.key.hasLocalId || item.texture.key.localId || batch.view ||
            batch.span || batch.item != i || !batch.batch.serial) {
            return;
        }
        capture.tags[i] = item.style.tag;
    }
    capture.receipt = receipt;
    capture.viewport = view.viewport;
    capture.accepted = true;
}

bool Save(const wchar_t* directory, uint64_t frame) noexcept {
    wchar_t path[32768]{};
    if (swprintf_s(path, L"%ls\\%llu.rgba", directory, frame) < 0) {
        return false;
    }
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD bytes = 0;
    const BOOL written = WriteFile(file, pixels, static_cast<DWORD>(sizeof(pixels)), &bytes, nullptr);
    return CloseHandle(file) && written && bytes == sizeof(pixels);
}

void Hex(const nova::resources::Digest& digest, char (&out)[65]) noexcept {
    constexpr char kHex[] = "0123456789abcdef";
    for (uint32_t i = 0; i < 32; ++i) {
        out[i * 2] = kHex[digest.bytes[i] >> 4];
        out[i * 2 + 1] = kHex[digest.bytes[i] & 15];
    }
}

bool Report(const Submission& source, const g::Receipt& rc, const g::Stats& stats, const char* session,
            const wchar_t* directory, bool shortBuffer) noexcept {
    if (rc.present != Status::Ok || !stats.presented || stats.device != rc.token.device || !rc.token.value ||
        !rc.token.epoch || rc.width != 960 || rc.height != 540 ||
        rc.readback != (shortBuffer ? Status::Unavailable : Status::Ok) ||
        (!shortBuffer && !Save(directory, rc.frame.frameId))) {
        return false;
    }
    char build[65]{};
    char revision[65]{};
    Hex(rc.mount.buildId, build);
    Hex(rc.mount.version.revision, revision);
    printf("RF_FRAME {\"session\":\"%s\",\"id\":%u,\"runtimeGeneration\":%u,\"frame\":%llu,"
           "\"submission\":%llu,\"target\":%llu,\"targetGeneration\":%llu,\"viewport\":%llu,"
           "\"width\":%u,\"height\":%u,\"mount\":%llu,\"device\":%llu,\"epoch\":%llu,\"value\":%llu,"
           "\"build\":\"%s\",\"revision\":\"%s\",\"version\":%u",
           session, rc.frame.runtime.id, rc.frame.runtime.generation, rc.frame.frameId, rc.submission, rc.target,
           rc.targetGeneration, source.viewport, rc.width, rc.height, rc.mount.version.mount, rc.token.device,
           rc.token.epoch, rc.token.value, build, revision, source.version);
    printf(",\"applicationBuild\":\"%s\",\"languageBuild\":\"%s\",\"vendor\":%u,\"adapter\":%u,"
           "\"present\":%llu,\"redrawn\":%s,\"gameFrames\":%llu,\"records\":%u,\"tags\":[",
           NOVA_LIBRARY_BUILD_ID, NOVA_LANG_BUILD_ID, stats.adapterVendor, stats.adapterDevice, stats.presented,
           rc.redrawn ? "true" : "false", source.games, rc.records);
    for (uint32_t i = 0; i < rc.records; ++i) {
        printf("%s%llu", i ? "," : "", source.tags[i]);
    }
    if (shortBuffer) {
        printf("],\"readback\":\"failed\",\"reason\":\"capacity\",\"file\":null,"
               "\"requestedBytes\":%zu,\"requiredBytes\":%zu}\n",
               sizeof(pixels) - 1, sizeof(pixels));
    } else {
        printf("],\"readback\":\"available\",\"reason\":null,\"file\":\"%llu.rgba\","
               "\"requestedBytes\":%zu,\"requiredBytes\":%zu}\n",
               rc.frame.frameId, sizeof(pixels), sizeof(pixels));
    }
    return fflush(stdout) == 0 && !ferror(stdout);
}

bool SameSubmission(const g::Receipt& a, const g::Receipt& b) noexcept {
    return a.frame == b.frame && a.submission == b.submission && a.mount.version == b.mount.version &&
           a.mount.buildId == b.mount.buildId && a.mount.delivery == b.mount.delivery && a.target == b.target &&
           a.targetGeneration == b.targetGeneration && a.width == b.width && a.height == b.height &&
           a.records == b.records && a.drawCalls == b.drawCalls && a.token.runtime == b.token.runtime &&
           a.token.device == b.token.device && a.token.epoch == b.token.epoch;
}

bool Inputs(const nova::app::Frame& frame, const Event& event) noexcept {
    const uint32_t count = !event.serial ? 0u : event.edge.hasPosition ? 1u : 2u;
    if (frame.edges != count) {
        return false;
    }
    nova::InputReceipt input{};
    for (uint32_t i = 0; i < count; ++i) {
        if (nova::TakeInputReceipt(frame.receipt.frame.runtime, input) != Status::Ok ||
            input.serial != event.serial + i || input.frame != frame.receipt.frame ||
            input.result != nova::InputResult::Game) {
            return false;
        }
    }
    return nova::TakeInputReceipt(frame.receipt.frame.runtime, input) == Status::Pending;
}
} // namespace

nova::Status Draw(g::Display& display, w::Store& worlds, nova::FrameToken token, const w::DrawRequest& request,
                  const g::Output& output, g::Receipt& receipt) noexcept {
    if (!current) {
        return Status::Conflict;
    }
    return g::DrawObserved(display, worlds, token, request, output, receipt, {current, Observe});
}

nova::Status Tick(nova::app::Application& app, uint64_t now, const Event& event, const char* session,
                  const wchar_t* directory, uint32_t& version) noexcept {
    if (current || app.surface.width != 960 || app.surface.height != 540) {
        return Status::Invalid;
    }
    const bool defer = event.serial && event.edge.kind == nova::InputKind::Press && event.edge.code == 0;
    Submission source{};
    nova::app::Frame frame{};
    current = &source;
    const Status result = nova::app::Tick(app, now, defer ? g::Pixels{} : g::Pixels{pixels, sizeof(pixels)}, frame);
    current = nullptr;
    if (result == Status::Pending && !frame.report.token.frameId && !source.calls) {
        return result;
    }
    pending = {};
    const auto& rc = frame.receipt;
    if (result != Status::Ok || source.calls != 1 || !source.accepted || !frame.report.entered ||
        !frame.report.closed || !frame.report.submitted || frame.report.token != rc.frame ||
        !SameSubmission(rc, source.receipt) || rc.token != source.receipt.token || rc.redrawn ||
        rc.frame.runtime != app.runtime || rc.token.runtime != app.runtime || rc.target != app.surface.target ||
        rc.targetGeneration != app.surface.generation || !Inputs(frame, event)) {
        return Status::Failed;
    }
    source.version = frame.outfit;
    source.games = frame.game.frames;
    if (defer) {
        // Fail the capture request after the business frame was accepted. A short buffer must not submit
        // another command list, change the latest accepted frame or publish a file.
        g::Receipt rejected{};
        const Status attempt = g::Redraw(*app.display, {pixels, sizeof(pixels) - 1}, rejected);
        g::Stats after{};
        if (attempt != Status::Capacity || rejected.token.value || g::Inspect(*app.display, after) != Status::Ok ||
            after.submitted != frame.gpu.submitted || after.presented != frame.gpu.presented) {
            return Status::Failed;
        }
        pending = source;
    }
    version = frame.outfit;
    return Report(source, rc, frame.gpu, session, directory, defer) ? Status::Ok : Status::Failed;
}

// A second copy has its own GPU fence but must describe the exact same accepted frame and content.
// Never call app::Tick or any game callback here. New game frames expire the previous request.
nova::Status Recapture(nova::app::Application& app, const char* session, const wchar_t* directory) noexcept {
    if (!pending.accepted || current) {
        return Status::Unavailable;
    }
    const auto& old = pending.receipt;
    g::Stats before{};
    if (old.frame.runtime != app.runtime || old.target != app.surface.target ||
        old.targetGeneration != app.surface.generation || g::Inspect(*app.display, before) != Status::Ok ||
        before.device != old.token.device) {
        return Status::Stale;
    }
    g::Receipt next{};
    g::Stats after{};
    const Status status = g::Redraw(*app.display, {pixels, sizeof(pixels)}, next);
    if (status != Status::Ok || !next.redrawn || !SameSubmission(old, next) || next.token.value <= old.token.value ||
        g::Inspect(*app.display, after) != Status::Ok || after.submitted != before.submitted + 1 ||
        after.presented != before.presented + 1 || !Report(pending, next, after, session, directory, false)) {
        return Status::Failed;
    }
    pending = {};
    return Status::Ok;
}
} // namespace rfobs
