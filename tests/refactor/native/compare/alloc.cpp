// Private CPU diagnostic only. Include the exact producer to access its local BatchUse
// without exporting a test hook or changing the timed SDK consumer.
#include "direct.cpp"

#include "assets.hpp"

#include <stdio.h>
#include <string.h>

namespace {
namespace draw = nova::direct;
namespace res = nova::resources;
using nova::Status;

constexpr uint32_t kRounds = 32;
constexpr uint32_t kMaximum = 128;

struct Host {
    res::ServiceConfig service{};
    bool owns = false;
};

Status Lifecycle(void* context, nova::RuntimeToken runtime, nova::Stage stage) noexcept {
    Host& host = *static_cast<Host*>(context);
    if (!host.owns && stage != nova::Stage::Start) {
        return Status::Ok;
    }
    return res::ResourceService(&host.service, runtime, stage, host.owns);
}

struct RejectThird {
    nova::AllocatorContext base;
    unsigned attempts = 0;

    static void* Allocate(void* context, size_t bytes, size_t alignment) noexcept {
        RejectThird& fault = *static_cast<RejectThird*>(context);
        return ++fault.attempts == 3 ? nullptr : fault.base.AllocateRaw(bytes, alignment);
    }

    static bool Free(void* context, void* data, size_t bytes, size_t alignment) noexcept {
        return static_cast<RejectThird*>(context)->base.DeallocateRaw(data, bytes, alignment);
    }
};

struct Counters {
    uint64_t allocations;
    uint64_t bytes;
    uint64_t frees;
    bool operator==(const Counters&) const noexcept = default;
};

Counters ReadHeap(const nova::HeapAllocator& heap) noexcept {
    return {heap.TotalAllocationCount(), heap.ActiveBytes(), heap.TotalDeallocationCount()};
}

bool Matches(const draw::Batch& batch, const draw::Sprite* sprites, const nova::world::Version& version,
             uint32_t written) noexcept {
    if (batch.records.Size() != written || batch.items.Size() != written || batch.runs.Size() != (written ? 1u : 0u)) {
        return false;
    }
    for (uint32_t i = 0; i < written; ++i) {
        const nova::world::DrawRecord& record = batch.records[i];
        if (record.item != i || record.stableOrder != i + 1 || record.transform.m02 != sprites[i].m02 ||
            record.texture.version != version || record.texture.lease != sprites[i].texture.serial ||
            !record.image.rgba || record.image.bytes != sizeof(fixture::kRgba) ||
            memcmp(record.image.rgba, fixture::kRgba, sizeof(fixture::kRgba)) || batch.items[i].item != i ||
            batch.items[i].batch != sprites[i].batch) {
            return false;
        }
    }
    return !written || (batch.runs[0].first == 0 && batch.runs[0].count == written && batch.runs[0].slotCount == 1);
}

bool Sample(nova::HeapAllocator& heap, res::Store& store, const nova::world::Version& version, draw::Sprite* sprites,
            uint32_t count, const char* mode, Status expected, uint32_t repeats = 1) noexcept {
    RejectThird fault{heap.Context()};
    const nova::AllocatorContext limited{&fault, RejectThird::Allocate, RejectThird::Free, fault.base.instanceId};
    const Counters before = ReadHeap(heap);
    Counters expanded{};
    size_t records = 0;
    size_t runs = 0;
    size_t items = 0;
    {
        draw::Batch batch(expected == Status::Capacity ? limited : heap.Context());
        for (uint32_t round = 0; round < repeats; ++round) {
            if (round) {
                // Only the reuse control keeps the three arrays alive between expansions.
                batch.records.Clear();
                batch.runs.Clear();
                batch.items.Clear();
            }
            sprites[0].m02 = -static_cast<float>(round + 1);
            const Status status = batch.Expand(store, version, sprites, count);
            const Counters current = ReadHeap(heap);
            const uint32_t written = expected == Status::Capacity ? 0 : expected == Status::Stale ? count - 1 : count;
            if (status != expected || !Matches(batch, sprites, version, written) ||
                (expected == Status::Capacity && fault.attempts != 3) || (round && current != expanded)) {
                fprintf(stderr, "%s count=%u round=%u status=%u\n", mode, count, round, static_cast<unsigned>(status));
                return false;
            }
            expanded = current;
        }
        records = batch.records.Capacity();
        runs = batch.runs.Capacity();
        items = batch.items.Capacity();
    }
    const Counters after = ReadHeap(heap);
    printf("%s %u %u %zu %zu %zu %llu %llu %llu %llu %llu %llu %llu %llu %llu\n", mode, count, repeats, records, runs,
           items, before.allocations, before.bytes, before.frees, expanded.allocations, expanded.bytes, expanded.frees,
           after.allocations, after.bytes, after.frees);
    return !heap.ActiveCount() && !heap.ActiveBytes() && !heap.FailureCount() && !heap.InvalidDeallocationCount() &&
           !heap.CrossContextDeallocationCount();
}

bool Measure(res::Store& store, const draw::Sprite& sprite) noexcept {
    nova::world::Version version{};
    version.runtime = sprite.texture.version.runtime;
    version.mount = sprite.texture.version.mount;
    version.device = sprite.texture.version.device;
    memcpy(version.revision, sprite.texture.version.revision.bytes, sizeof(version.revision));
    draw::Sprite sprites[kMaximum]{};
    for (uint32_t i = 0; i < kMaximum; ++i) {
        sprites[i] = sprite;
        sprites[i].m02 = static_cast<float>(i);
    }
    printf("layout %zu %zu %zu\n", sizeof(nova::world::DrawRecord), sizeof(nova::world::DrawRun),
           sizeof(nova::graphics::BatchItem));
    nova::HeapAllocator heap;
    constexpr uint32_t kCounts[] = {3, kMaximum};
    for (const uint32_t count : kCounts) {
        for (uint32_t i = 0; i < kRounds; ++i) {
            if (!Sample(heap, store, version, sprites, count, "fresh", Status::Ok)) {
                return false;
            }
        }
        if (!Sample(heap, store, version, sprites, count, "reuse", Status::Ok, kRounds) ||
            !Sample(heap, store, version, sprites, count, "capacity", Status::Capacity) ||
            !Sample(heap, store, version, sprites, count, "retry", Status::Ok)) {
            return false;
        }
        ++sprites[count - 1].texture.serial;
        if (!Sample(heap, store, version, sprites, count, "stale", Status::Stale)) {
            return false;
        }
        sprites[count - 1].texture = sprite.texture;
        if (!Sample(heap, store, version, sprites, count, "retry", Status::Ok)) {
            return false;
        }
    }
    return true;
}

struct ScratchCase {
    draw::Display& display;
    nova::FrameToken frame;
    nova::world::Version version{};
    draw::Sprite sprites[kMaximum + 1]{};

    bool Empty() const noexcept {
        const draw::Batch& batch = display.scratch;
        return !display.scratchBusy && !batch.records.Size() && !batch.runs.Size() && !batch.items.Size() &&
               batch.records.Capacity() == batch.runs.Capacity() && batch.records.Capacity() == batch.items.Capacity();
    }

    bool Rejected(uint32_t count, Status expected) noexcept {
        draw::Receipt receipt{};
        receipt.completion = 91;
        return draw::Draw(display, frame, sprites, count, {}, receipt) == expected && receipt.completion == 91 &&
               !receipt.records;
    }

    bool Step(const char* name, uint32_t count, uint32_t rounds = 1, bool rejectThird = false) noexcept {
        nova::HeapAllocator& heap = display.scratchHeap;
        const Counters before = ReadHeap(heap);
        RejectThird fault{heap.Context()};
        const nova::AllocatorContext limited{&fault, RejectThird::Allocate, RejectThird::Free, fault.base.instanceId};
        Counters expanded{};
        for (uint32_t i = 0; i < rounds; ++i) {
            if (!Empty()) {
                return false;
            }
            draw::BatchUse use(display, count, rejectThird ? limited : heap.Context());
            if (!use.batch || !display.scratchBusy) {
                return false;
            }
            sprites[0].m02 = static_cast<float>(i + 1);
            const Status status = use.batch->Expand(display.display->assets, version, sprites, count);
            expanded = ReadHeap(heap);
            if (rejectThird) {
                if (status != Status::Capacity || fault.attempts != 3 || !Matches(*use.batch, sprites, version, 0)) {
                    return false;
                }
                continue;
            }
            // Reenter the real Draw while it would otherwise borrow the outer arrays.
            if (status != Status::Ok || !Rejected(count, Status::Reentrant) || !display.scratchBusy ||
                !Matches(*use.batch, sprites, version, count)) {
                return false;
            }
            // Exercise only the CPU ownership transition. A real successful submit
            // is checked separately in the installed, uninstrumented consumer.
            use.Accept();
        }
        const Counters after = ReadHeap(heap);
        printf("%s %u %u %zu %llu %llu %llu %llu %llu %llu %llu %llu %llu\n", name, count, rounds,
               display.scratch.records.Capacity(), before.allocations, before.bytes, before.frees, expanded.allocations,
               expanded.bytes, expanded.frees, after.allocations, after.bytes, after.frees);
        return Empty();
    }

    bool RejectDraws() noexcept {
        const Counters before = ReadHeap(display.scratchHeap);
        // No backend is opened. Valid input grows a candidate, then SubmitDirect
        // rejects the offline device. The earlier three-record cache must survive.
        if (!Rejected(kMaximum, Status::Unavailable) || !Empty() || display.scratch.records.Capacity() != 3) {
            return false;
        }
        display.display->busy = true;
        const bool busy = Rejected(3, Status::Reentrant);
        display.display->busy = false;
        ++sprites[2].texture.serial;
        const bool stale = Rejected(3, Status::Stale);
        sprites[2].texture = sprites[0].texture;
        return busy && stale && Empty() &&
               ReadHeap(display.scratchHeap) == Counters{before.allocations + 3, before.bytes, before.frees + 3};
    }

    bool Exercise() noexcept {
        if (!Step("first", 3) || !Step("steady", 3, kRounds - 1) || !Step("capacity", kMaximum, 1, true) ||
            !RejectDraws() || !Step("retry", 3) || !Step("grow", kMaximum) || !Step("steady", kMaximum, kRounds - 1) ||
            !Step("transient", kMaximum + 1) || !Step("retry", kMaximum) || !Step("shrink", 3)) {
            return false;
        }
        nova::HeapAllocator& heap = display.scratchHeap;
        display.scratch = draw::Batch(heap.Context());
        return Empty() && !heap.ActiveCount() && !heap.ActiveBytes() &&
               heap.TotalAllocationCount() == heap.TotalDeallocationCount() && !heap.FailureCount() &&
               !heap.InvalidDeallocationCount() && !heap.CrossContextDeallocationCount();
    }
};

struct ScratchInput {
    res::Store& store;
    const draw::Sprite& sprite;
};

Status SubmitScratch(void* context, nova::FrameToken frame) noexcept {
    const ScratchInput& input = *static_cast<ScratchInput*>(context);
    // Keep a separate witness alive to observe actual frontend destruction.
    nova::HeapAllocator witness;
    {
        draw::Config config{};
        draw::Display display(config);
        nova::graphics::Display device(input.store, display);
        device.runtime = frame.runtime;
        display.display = &device;
        ScratchCase test{display, frame};
        const res::Version& source = input.sprite.texture.version;
        test.version.runtime = source.runtime;
        test.version.mount = source.mount;
        test.version.device = source.device;
        memcpy(test.version.revision, source.revision.bytes, sizeof(test.version.revision));
        for (draw::Sprite& sprite : test.sprites) {
            sprite = input.sprite;
        }
        if (!test.Exercise()) {
            return Status::Failed;
        }
        draw::BatchUse use(display, 3, witness.Context());
        if (!use.batch || use.batch->Expand(input.store, test.version, test.sprites, 3) != Status::Ok) {
            return Status::Failed;
        }
        use.Accept();
        if (witness.ActiveCount() != 3 || display.scratch.records.Capacity() != 3) {
            return Status::Failed;
        }
    }
    if (witness.ActiveBytes() || witness.ActiveCount() || witness.TotalDeallocationCount() != 3) {
        return Status::Failed;
    }
    puts("reentrant=refused stale=refused offline=refused destructor=ok");
    return Status::Ok;
}

bool MeasureScratch(res::Store& store, const draw::Sprite& sprite) noexcept {
    const nova::RuntimeToken runtime = sprite.texture.version.runtime;
    nova::FrameToken frame{};
    if (nova::Pump(runtime) != Status::Ok || nova::BeginFrame(runtime, {1}, frame) != Status::Ok) {
        return false;
    }
    ScratchInput input{store, sprite};
    const Status dispatched = nova::DispatchFrame(runtime, frame, {&input, nullptr, SubmitScratch});
    nova::FrameReport report{};
    const Status ended = nova::EndFrame(runtime, frame, report);
    return dispatched == Status::Ok && ended == Status::Ok && report.closed && report.submitted;
}

bool Run(char** args, bool scratch) noexcept {
    fixture::Assets assets;
    Host host{};
    const nova::RuntimeConfig config{&host, Lifecycle};
    nova::RuntimeToken runtime{};
    if (!assets.Open(args[1], args[2], args[3]) ||
        nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, runtime) != Status::Ok) {
        return false;
    }
    draw::Sprite sprite{};
    res::MountInfo mount{};
    res::Store*& store = host.service.store;
    bool ok =
        nova::Start(runtime) == Status::Ok && store && res::Mount(*store, assets.input, mount).status == Status::Ok &&
        mount.entries == 1 && res::EnableChanges(*store).status == Status::Ok &&
        res::Track(*store, {assets.key}, sprite.batch).status == Status::Ok &&
        res::AcquireBatch(*store, sprite.batch, sprite.texture).status == Status::Ok &&
        sprite.texture.version == mount.version && (scratch ? MeasureScratch(*store, sprite) : Measure(*store, sprite));
    if (sprite.texture.serial) {
        ok = res::Release(*store, sprite.texture).status == Status::Ok && ok;
    }
    if (sprite.batch.serial) {
        ok = res::Untrack(*store, sprite.batch).status == Status::Ok && ok;
    }
    // This service has no GPU, pending requests or asynchronous callbacks.
    return nova::RequestStop(runtime) == Status::Ok && nova::Pump(runtime) == Status::Ok &&
           nova::Release(runtime) == Status::Ok && !host.owns && !store && assets.Released() && ok;
}
} // namespace

int main(int argc, char** argv) {
    const bool scratch = argc == 5 && strcmp(argv[4], "--scratch") == 0;
    if ((argc != 4 && !scratch) || !Run(argv, scratch)) {
        fputs("Direct allocation diagnostic failed\n", stderr);
        return 1;
    }
    puts("cleanup=ok");
    return 0;
}
