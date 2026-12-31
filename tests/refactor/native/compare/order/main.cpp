// Private diagnostic. Reuse the complete managed adapter up to its final
// submission. No observation code or per-source readers enter the timed build.
#include "consumer.cpp"

#if defined(NOVA_COMPARE_DIRECT)
#include "direct_internal.hpp"
#else
#include "graphics_internal.hpp"
#include <nova/graphics_trace.hpp>
#endif
#include <utility>

namespace {
namespace world = nova::world;
namespace graph = nova::graphics;

struct Source {
    uint32_t tag = 0;
    r::Batch batch{};
    world::ComponentRef component{};
    uint64_t local = 0;
};

struct Record {
    uint64_t order = 0;
    uint64_t tag = 0;
    uint64_t local = 0;
    uint32_t span = 0;
    uint32_t item = 0;
    r::Batch batch{};
    world::ComponentRef component{};
};

struct Trace {
    Source sources[kLimit]{};
    Record records[kLimit]{};
    uint32_t count = 0;
    uint32_t calls = 0;
    bool inject = false;
    bool rejected = false;
};
Trace* active = nullptr;

bool SceneSource(Mode mode, uint32_t slot) noexcept {
    return mode == Mode::Native || (mode == Mode::Mixed && slot % 3 != 1);
}

uint32_t Swapped(Mode mode) noexcept {
    return mode == Mode::Mixed ? 1u : 0u;
}

bool Prepare(Host& h, Trace& trace) noexcept {
    uint32_t local = 0;
    trace.count = h.count;
    for (uint32_t i = 0; i < h.count; ++i) {
        Source& source = trace.sources[i];
        if (SceneSource(h.mode, i)) {
            source.local = ++local;
        } else if (!NOVA_CHECK(r::Track(h.Assets(), {h.assets.key}, source.batch).status == Status::Ok)) {
            return false;
        }
    }
    return true;
}

const Source* Find(const Trace& trace, const graph::detail::Quad& quad) noexcept {
    // A source is found only by the accepted renderer identity. Neither the
    // packet index nor the expected tag participates in this lookup.
    for (uint32_t i = 0; i < trace.count; ++i) {
        const Source& source = trace.sources[i];
        if (quad.batch.serial ? source.batch == quad.batch : source.local && source.component == quad.component) {
            return &source;
        }
    }
    return nullptr;
}

bool Verify(Host& h, const graph::Display& display) noexcept {
    const Trace& trace = *active;
    const graph::detail::Packet& packet = display.prior;
    if (!NOVA_CHECK(trace.calls == 1 && packet.frame == h.frame && packet.quads.Size() == h.count &&
                    packet.vertices.Size() == h.count && packet.leases.Size() == 1)) {
        return false;
    }
    uint32_t first = UINT32_MAX;
    uint32_t errors = 0;
    const bool oneSpan = h.mode == Mode::Direct || h.mode == Mode::Mirror;
    for (uint32_t i = 0; i < h.count; ++i) {
        const Record& row = trace.records[i];
        const graph::detail::Quad& quad = packet.quads[i];
        const Source* source = Find(trace, quad);
        const bool scene = SceneSource(h.mode, i);
        const uint32_t expected = 257 + i; // C# update 1, one-based game object ID.
        if (!NOVA_CHECK(source && row.batch == quad.batch && row.component == quad.component &&
                        scene == (source->local != 0) && source->local == row.local && scene == (quad.field != 0) &&
                        scene != (quad.batch.serial != 0) && row.order == i + 1 && row.span == (oneSpan ? 0u : i) &&
                        row.item == (oneSpan ? i : 0u) && row.tag == (h.mode == Mode::Direct ? 0u : source->tag) &&
                        !quad.run && quad.key == h.assets.key)) {
            return false;
        }
        printf("row frame=%llu index=%u expected=%u received=%u order=%llu span=%u item=%u local=%llu batch=%llu\n",
               h.frame.frameId, i, expected, source->tag, row.order, row.span, row.item, row.local, row.batch.serial);
        if (source->tag != expected) {
            if (!errors) {
                first = i;
            }
            ++errors;
        }
    }
    // Report the actual mismatch independently of whether the driver injected it.
    active->rejected = errors != 0;
    printf("check frame=%llu verdict=%s errors=%u first=%u\n", h.frame.frameId, errors ? "reject" : "accept", errors,
           first);
    return !errors || (errors == 2 && first == Swapped(h.mode));
}

#if defined(NOVA_COMPARE_DIRECT)
Status TraceDraw(Host& h, nova::direct::Pixels pixels, nova::direct::Receipt& receipt) noexcept {
    Trace& trace = *active;
    for (uint32_t i = 0; i < h.count; ++i) {
        Source& source = trace.sources[i];
        source.tag = h.output.sprites[i].tag;
        h.sprites[i].batch = source.batch;
    }
    if (trace.inject) {
        std::swap(h.sprites[0], h.sprites[3]);
    }
    // Source coordinates come from the same private expansion as Direct::Draw.
    // The actual accepted batch identities are checked again on the live packet.
    const r::Version& selected = h.mount.version;
    world::Version version{selected.runtime, {}, selected.mount, selected.device};
    memcpy(version.revision, selected.revision.bytes, sizeof(version.revision));
    nova::HeapAllocator heap;
    nova::direct::Batch expanded(heap.Context());
    if (!NOVA_CHECK(expanded.Expand(h.Assets(), version, h.sprites, h.count) == Status::Ok &&
                    expanded.records.Size() == h.count && expanded.items.Size() == h.count &&
                    expanded.runs.Size() == 1 && expanded.runs[0].count == h.count)) {
        return Status::Failed;
    }
    for (uint32_t i = 0; i < h.count; ++i) {
        const world::DrawRecord& source = expanded.records[i];
        const graph::BatchItem& item = expanded.items[i];
        if (!NOVA_CHECK(!item.view && item.span == source.span && item.item == source.item)) {
            return Status::Failed;
        }
        trace.records[i] = {source.stableOrder, source.style.tag, source.localId,  source.span,
                            source.item,        item.batch,       source.component};
    }
    ++trace.calls;
    nova::direct::Display& display = *h.config.display;
    const Status status = nova::direct::Draw(display, h.frame, h.sprites, h.count, pixels, receipt);
    return status == Status::Ok && Verify(h, *display.display) ? Status::Ok : Status::Failed;
}
#else
void Observe(void* context, const w::DrawFrame& frame, const g::Output& output, const g::Receipt& receipt) noexcept {
    auto& trace = *static_cast<Trace*>(context);
    if (!NOVA_CHECK(frame.recordCount == trace.count && frame.records && frame.frame == receipt.frame &&
                    frame.viewCount == 1 && frame.runCount == 1 && frame.runs && frame.runs[0].count == trace.count)) {
        return;
    }
    for (uint32_t i = 0; i < frame.recordCount; ++i) {
        const w::DrawRecord& row = frame.records[i];
        r::Batch batch{};
        for (uint32_t j = 0; j < output.batchCount; ++j) {
            const g::BatchItem& item = output.batches[j];
            if (!item.view && item.span == row.span && item.item == row.item) {
                batch = item.batch;
                break;
            }
        }
        trace.records[i] = {row.stableOrder, row.style.tag, row.localId, row.span, row.item, batch, row.component};
    }
    ++trace.calls;
}

Status TraceDraw(Host& h, const w::DrawRequest& request, const g::Output& output, g::Receipt& receipt) noexcept {
    Trace& trace = *active;
    uint32_t batch = 0;
    for (uint32_t i = 0; i < h.count; ++i) {
        Source& source = trace.sources[i];
        source.tag = h.output.sprites[i].tag;
        if (source.local) {
            source.component = h.spans[i].scene.component;
        } else {
            if (!NOVA_CHECK(batch < output.batchCount)) {
                return Status::Failed;
            }
            h.batches[batch++].batch = source.batch;
        }
    }
    if (trace.inject) {
        if (h.mode == Mode::Native) {
            std::swap(h.spans[0].scene, h.spans[3].scene);
        } else {
            // Interleaved B records 1 and 4 are slots 0 and 1 of the direct
            // array. Leave span, item and draw count legal, move only sources.
            const uint32_t second = h.mode == Mode::Mixed ? 1u : 3u;
            std::swap(h.direct[0], h.direct[second]);
            std::swap(h.batches[0].batch, h.batches[second].batch);
        }
    }
    const Status status =
        g::DrawObserved(*h.config.display, h.Worlds(), h.frame, request, output, receipt, {&trace, Observe});
    return status == Status::Ok && Verify(h, *h.config.display) ? Status::Ok : Status::Failed;
}
#endif

bool Measure(Host& h, FILE* images) noexcept {
    Trace trace{};
    active = &trace;
    bool ok = Prepare(h, trace);
    const uint32_t frames = h.count == 3 ? 1u : 3u;
    for (uint32_t step = 0; ok && step < frames; ++step) {
        trace.inject = step == 1;
        trace.calls = 0;
        trace.rejected = false;
        ok = Frame(h, step == 0 ? Step::Capture : Step::Recover, images) &&
             NOVA_CHECK(h.game.state == 1 && trace.rejected == trace.inject);
    }
    active = nullptr;
    for (Source& source : trace.sources) {
        if (source.batch.serial) {
            ok = NOVA_CHECK(r::Untrack(h.Assets(), source.batch).status == Status::Ok) && ok;
        }
    }
    return ok;
}

void Report(const Host& h, LONGLONG) noexcept {
    printf("order mode=%s count=%u adapter=%04x:%04x captures=%llu games=%llu cleanup=ok\n", h.name, h.count, h.vendor,
           h.adapter, h.accepted, h.game.frames);
}
} // namespace
