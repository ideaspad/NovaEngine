#include "capture.hpp"

#include "hidden_window.hpp"

#include <nova/graphics_trace.hpp>

#include <stdio.h>
#include <string.h>
#include <wchar.h>

#if !NOVA_LIBRARY_DEVELOPMENT || !NOVA_LIBRARY_MANAGED
#error Observation is restricted to the private managed development build.
#endif

namespace rfobs {
namespace {
namespace g = nova::graphics;
namespace w = nova::world;
using nova::Status;

struct Row {
    uint64_t order = 0;
    uint32_t item = 0;
    w::DrawStyle style{};
    w::Matrix matrix{};
    float opacity = 0;
    w::TextureKey texture{};
    uint64_t lease = 0;
};

struct Capture {
    g::Pixels pixels{};
    g::Receipt receipt{};
    uint64_t viewport = 0;
    Row rows[nova::project::kMaxSprites]{};
    uint32_t calls = 0;
    bool accepted = false;
};
thread_local Capture* current = nullptr;

// Borrow the accepted packet only inside the synchronous callback. Do not reenter the engine.
void Observe(void* context, const w::DrawFrame& frame, const g::Output& output, const g::Receipt& receipt) noexcept {
    auto& capture = *static_cast<Capture*>(context);
    ++capture.calls;
    const auto& mount = receipt.mount;
    if (frame.frame != receipt.frame || frame.submission != receipt.submission || !frame.submission || !frame.views ||
        frame.viewCount != 1 || !frame.records || !frame.recordCount ||
        frame.recordCount > nova::project::kMaxSprites || frame.recordCount != receipt.records ||
        frame.version.runtime != mount.version.runtime || frame.version.mount != mount.version.mount ||
        frame.version.device != mount.version.device || memcmp(frame.buildId, mount.buildId.bytes, 32) ||
        memcmp(frame.version.revision, mount.version.revision.bytes, 32) ||
        output.readback.rgba != capture.pixels.rgba || output.readback.bytes != capture.pixels.bytes ||
        output.areaCount || output.areas || !output.batches || output.batchCount != frame.recordCount) {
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
        capture.rows[i] = {item.stableOrder, item.item,        item.style,        item.transform,
                           item.opacity,     item.texture.key, item.texture.lease};
    }
    capture.receipt = receipt;
    capture.viewport = view.viewport;
    capture.accepted = true;
}

bool Save(const wchar_t* directory, const Capture& capture) noexcept {
    wchar_t path[32768]{};
    if (swprintf_s(path, L"%ls\\%llu.rgba", directory, capture.receipt.frame.frameId) < 0) {
        return false;
    }
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD bytes = 0;
    const BOOL written =
        WriteFile(file, capture.pixels.rgba, static_cast<DWORD>(capture.pixels.bytes), &bytes, nullptr);
    return CloseHandle(file) && written && bytes == capture.pixels.bytes;
}

void Hex(const nova::resources::Digest& digest, char (&out)[65]) noexcept {
    constexpr char kHex[] = "0123456789abcdef";
    for (uint32_t i = 0; i < 32; ++i) {
        out[i * 2] = kHex[digest.bytes[i] >> 4];
        out[i * 2 + 1] = kHex[digest.bytes[i] & 15];
    }
}

void Header(const char* kind, const char* session, const g::Receipt& rc, uint64_t viewport, uint32_t version) noexcept {
    char build[65]{};
    char revision[65]{};
    Hex(rc.mount.buildId, build);
    Hex(rc.mount.version.revision, revision);
    printf("%s {\"session\":\"%s\",\"id\":%u,\"runtimeGeneration\":%u,\"frame\":%llu,"
           "\"submission\":%llu,\"target\":%llu,\"targetGeneration\":%llu,\"viewport\":%llu,"
           "\"width\":%u,\"height\":%u,\"mount\":%llu,\"device\":%llu,\"epoch\":%llu,\"value\":%llu,"
           "\"build\":\"%s\",\"revision\":\"%s\",\"version\":%u",
           kind, session, rc.frame.runtime.id, rc.frame.runtime.generation, rc.frame.frameId, rc.submission, rc.target,
           rc.targetGeneration, viewport, rc.width, rc.height, rc.mount.version.mount, rc.token.device, rc.token.epoch,
           rc.token.value, build, revision, version);
}

void Report(const char* session, const Capture& capture, const nova::app::Frame& frame, const Event& event) noexcept {
    Header("RF_DRAW", session, capture.receipt, capture.viewport, frame.outfit);
    printf(",\"rows\":[");
    for (uint32_t i = 0; i < capture.receipt.records; ++i) {
        const Row& row = capture.rows[i];
        const w::Matrix& m = row.matrix;
        printf("%s{\"order\":%llu,\"item\":%u,\"tag\":%llu,\"rgba\":%u,\"opacity\":%.9g,"
               "\"matrix\":[%.9g,%.9g,%.9g,%.9g,%.9g,%.9g],\"guid\":%llu,\"localId\":%llu,\"lease\":%llu}",
               i ? "," : "", row.order, row.item, row.style.tag, row.style.rgba, row.opacity, m.m00, m.m01, m.m02,
               m.m10, m.m11, m.m12, row.texture.guid, row.texture.localId, row.lease);
    }
    printf("]}\n");
    Header("RF_PRESENT", session, frame.receipt, capture.viewport, frame.outfit);
    printf(",\"presented\":true,\"readback\":true,\"records\":%u,\"present\":%llu,\"edges\":%u,\"input\":",
           frame.receipt.records, frame.gpu.presented, frame.edges);
    if (event.serial) {
        constexpr const char* kKinds[] = {"press", "release", "capture", "uncapture"};
        printf("{\"serial\":%llu,\"message\":%u,\"code\":%u,\"generation\":%llu,\"x\":%d,\"y\":%d,"
               "\"kind\":\"%s\",\"result\":\"game\"}",
               event.serial, event.message, event.edge.code, event.edge.generation, event.edge.x, event.edge.y,
               kKinds[static_cast<uint32_t>(event.edge.kind)]);
    } else {
        printf("null");
    }
    printf("}\n");
}

bool Complete(const nova::app::Application& app, const nova::app::Frame& frame, const Capture& capture,
              const Event& event) noexcept {
    const auto& rc = frame.receipt;
    const auto& saved = capture.receipt;
    if (capture.calls != 1 || !capture.accepted || !frame.report.entered || !frame.report.closed ||
        !frame.report.submitted || frame.report.token != rc.frame || rc.frame.runtime != app.runtime ||
        !rc.frame.frameId || rc.frame != saved.frame || rc.submission != saved.submission || rc.token != saved.token ||
        rc.mount.version != saved.mount.version || rc.mount.buildId != saved.mount.buildId ||
        rc.target != app.surface.target || rc.targetGeneration != app.surface.generation || rc.target != saved.target ||
        rc.targetGeneration != saved.targetGeneration || rc.width != app.surface.width ||
        rc.height != app.surface.height || rc.width != saved.width || rc.height != saved.height ||
        rc.records != saved.records || rc.token.runtime != app.runtime || !rc.token.device || !rc.token.epoch ||
        !rc.token.value || rc.token.device != frame.gpu.device || rc.redrawn || rc.present != Status::Ok ||
        rc.readback != Status::Ok || !frame.gpu.presented || saved.present != rc.present ||
        saved.readback != rc.readback || frame.edges != (event.serial ? 1u : 0u)) {
        return false;
    }
    nova::InputReceipt input{};
    if (event.serial && (nova::TakeInputReceipt(app.runtime, input) != Status::Ok || input.serial != event.serial ||
                         input.frame != rc.frame || input.result != nova::InputResult::Game)) {
        return false;
    }
    return nova::TakeInputReceipt(app.runtime, input) == Status::Pending;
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
    static uint8_t pixels[960 * 540 * 4]{};
    if (current || app.surface.width > 960 || app.surface.height > 540) {
        return Status::Invalid;
    }
    Capture capture{};
    capture.pixels = {pixels, uint64_t{app.surface.width} * app.surface.height * 4};
    memset(pixels, 0xa5, static_cast<size_t>(capture.pixels.bytes));
    nova::app::Frame frame{};
    current = &capture;
    const Status result = nova::app::Tick(app, now, capture.pixels, frame);
    current = nullptr;
    if (result == Status::Pending && !frame.report.token.frameId && !capture.calls) {
        return result;
    }
    if (result != Status::Ok || !Complete(app, frame, capture, event) || !Save(directory, capture)) {
        fprintf(stderr, "tick status=%u frame=%llu observed=%u accepted=%u presented=%u readback=%u error=%lu\n",
                static_cast<unsigned>(result), frame.report.token.frameId, capture.calls, capture.accepted ? 1u : 0u,
                static_cast<unsigned>(frame.receipt.present), static_cast<unsigned>(frame.receipt.readback),
                GetLastError());
        return Status::Failed;
    }
    Report(session, capture, frame, event);
    version = frame.outfit;
    return fflush(stdout) == 0 && !ferror(stdout) ? Status::Ok : Status::Failed;
}
} // namespace rfobs
