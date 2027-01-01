#include "flight_queue.hpp"
#include "io.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>

#include <stdio.h>
#include <stdlib.h>

namespace {
namespace res = nova::resources;
namespace draw = nova::direct;
using nova::Status;
using flight::Counts;
using flight::Row;
using flight::Ticket;
using flight::kFrames;
using flight::kRows;
using flight::kSlots;

// The probe exits on invariant violations. Never free live readers to make
// a failing case appear clean. Successful runs must prove balanced teardown.
void Check(bool ok, int line) noexcept {
    if (!ok) {
        fprintf(stderr, "failed at main.cpp:%d\n", line);
        fflush(nullptr);
        ExitProcess(1);
    }
}
#define CHECK(...) Check((__VA_ARGS__), __LINE__)

struct Entry {
    Ticket ticket{};
    draw::Receipt receipt{};
};
struct Host {
    sample::Files files{};
    nova::RuntimeToken runtime{};
    res::ServiceConfig resources{};
    bool owns = false;
    draw::Config display{};
    res::Batch textures[kSlots]{};
    res::Batch expired[kSlots]{};
    uint64_t first = 0;
    uint64_t scene = 1;
    flight::Queue queue{};
    Entry held[kFrames]{};
    const Row* reader = nullptr;
    uint32_t readerCount = 0;
    uint8_t readerHash[32]{};
};
Host host{};
uint8_t pixels[960 * 540 * 4]{};

Status Lifecycle(void* context, nova::RuntimeToken runtime, nova::Stage stage) noexcept {
    Host& app = *static_cast<Host*>(context);
    if (stage != nova::Stage::Start && !app.owns) {
        return Status::Ok;
    }
    return res::ResourceService(&app.resources, runtime, stage, app.owns);
}

res::Stats Inspect() noexcept {
    res::Stats stats{};
    CHECK(res::Inspect(*host.resources.store, stats).status == Status::Ok);
    CHECK(stats.readers >= host.queue.Current().leases);
    return stats;
}

void Bind() noexcept {
    for (uint32_t i = 0; i < kSlots; ++i) {
        const res::Key key{host.first + i, 0, 0, res::Kind::Texture};
        CHECK(res::Track(*host.resources.store, {key}, host.textures[i]).status == Status::Ok);
    }
}

void Unbind() noexcept {
    for (res::Batch& batch : host.textures) {
        CHECK(res::Untrack(*host.resources.store, batch).status == Status::Ok);
    }
}

void ChangeScene(uint32_t tick) noexcept {
    const Counts saved = host.queue.Current();
    const uint32_t before = Inspect().readers;
    memcpy(host.expired, host.textures, sizeof(host.textures));
    Unbind();
    const uint32_t between = Inspect().readers;
    ++host.scene;
    Bind();
    for (const res::Batch& expired : host.expired) {
        res::Lease lease{};
        CHECK(res::AcquireBatch(*host.resources.store, expired, lease).status == Status::Stale && !lease.serial);
    }
    const uint32_t after = Inspect().readers;
    CHECK(saved == host.queue.Current() && before == after && before == between + kSlots);
    printf("scene %u %llu %u %u %u %u\n", tick, host.scene, before, between, after, saved.leases);
}

void Open(const char* const* args, bool gpu, uint32_t width, uint32_t height) noexcept {
    res::MountInput input{};
    CHECK(sample::Parse(args, host.files, input));
    const nova::RuntimeConfig config{&host, Lifecycle};
    CHECK(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, host.runtime) == Status::Ok);
    CHECK(nova::Start(host.runtime) == Status::Ok && host.resources.store);
    res::Store& store = *host.resources.store;
    res::MountInfo info{};
    CHECK(res::Mount(store, input, info).status == Status::Ok);
    CHECK(res::EnableChanges(store).status == Status::Ok);
    if (gpu) {
        HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"Nova Direct", WS_POPUP,
                                      0, 0, static_cast<int>(width), static_cast<int>(height),
                                      nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        CHECK(window && !IsWindowVisible(window));
        host.display = {window, width, height};
        CHECK(draw::Open(store, host.display) == Status::Ok && host.display.display);
    }
    Bind();
    LARGE_INTEGER frequency{};
    CHECK(QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0);
    printf("open %u %u %u %u %u %zu %zu %lld\n", gpu ? 1u : 0u, width, height, host.runtime.id,
           host.runtime.generation, sizeof(host.queue), kRows * sizeof(draw::Sprite), frequency.QuadPart);
}

void Close() noexcept {
    CHECK(host.queue.Current() == Counts{} && !host.reader);
    Unbind();
    const Counts peak = host.queue.Peak();
    const res::Stats stats = Inspect();
    printf("drain %u %u %u %u %llu %llu %llu %llu\n", peak.frames, peak.bytes, peak.leases,
           stats.readers, stats.active, stats.retired, stats.peak, stats.tables);
    CHECK(nova::RequestStop(host.runtime) == Status::Ok);
    const ULONGLONG start = GetTickCount64();
    for (;;) {
        const Status pump = nova::Pump(host.runtime);
        CHECK(pump == Status::Ok || pump == Status::Pending);
        const Status released = nova::Release(host.runtime);
        if (released == Status::Ok) {
            break;
        }
        CHECK(released == Status::Pending && GetTickCount64() - start < 30000);
        Sleep(1);
    }
    CHECK(!host.resources.store && !host.owns && !host.display.display && !host.files.refs.load());
    CHECK(host.files.retains.load() && host.files.retains.load() == host.files.releases.load());
    if (host.display.window) {
        CHECK(DestroyWindow(static_cast<HWND>(host.display.window)));
    }
    printf("closed %u %u %u\n", host.files.refs.load(), host.files.retains.load(), host.files.releases.load());
}

void Hash(const void* data, uint32_t bytes, uint8_t (&digest)[32]) noexcept {
    auto* ptr = const_cast<uint8_t*>(static_cast<const uint8_t*>(data));
    CHECK(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, ptr, bytes, digest, sizeof(digest)) == 0);
}

void Hold(const Entry& entry, const Row* original, uint32_t count) noexcept {
    CHECK(host.queue.Borrow(entry.ticket, host.reader, host.readerCount) == Status::Ok);
    CHECK(host.readerCount == count && host.reader != original);
    CHECK(!memcmp(host.reader, original, count * sizeof(Row)));
    CHECK(host.queue.Borrow(entry.ticket, host.reader, host.readerCount) == Status::Conflict);
    Hash(original, count * sizeof(Row), host.readerHash);
    printf("borrow %llu %u\n", entry.ticket.serial, host.readerCount);
}

void Return(uint32_t tick, const Entry& entry) noexcept {
    CHECK(host.queue.Retire(*host.resources.store, entry.ticket) == Status::Pending);
    uint8_t digest[32]{};
    Hash(host.reader, host.readerCount * sizeof(Row), digest);
    CHECK(!memcmp(digest, host.readerHash, sizeof(digest)));
    CHECK(host.queue.Return(entry.ticket) == Status::Ok);
    host.reader = nullptr;
    host.readerCount = 0;
    const Status second = host.queue.Borrow(entry.ticket, host.reader, host.readerCount);
    const Status duplicate = host.queue.Return(entry.ticket);
    CHECK(second == Status::Conflict && duplicate == Status::Stale && !host.reader && !host.readerCount);
    printf("returned %u %llu %u %u\n", tick, entry.ticket.serial,
           static_cast<uint32_t>(second), static_cast<uint32_t>(duplicate));
}

void Retire(uint32_t tick, const Entry& entry) noexcept {
    const Counts before = host.queue.Current();
    const uint32_t readers = Inspect().readers;
    CHECK(host.queue.Retire(*host.resources.store, entry.ticket) == Status::Ok);
    CHECK(host.queue.Retire(*host.resources.store, entry.ticket) == Status::Stale);
    const Counts after = host.queue.Current();
    const uint32_t left = Inspect().readers;
    CHECK(readers - left == before.leases - after.leases && before.frames == after.frames + 1);
    printf("retire %u %llu %u %u %u %u %u\n", tick, entry.ticket.serial, readers, left,
           after.frames, after.bytes, after.leases);
}

Status Stage(uint32_t tick, Row* rows, uint32_t count, bool pressure, Entry& entry) noexcept {
    res::Batch bindings[kSlots]{};
    memcpy(bindings, host.textures, sizeof(bindings));
    const bool last = pressure && tick == 12;
    uint32_t badSlot = kSlots;
    if (last) {
        bool used[kSlots]{};
        for (uint32_t i = 0; i + 1 < count; ++i) {
            CHECK(rows[i].words[8] < kSlots);
            used[rows[i].words[8]] = true;
        }
        badSlot = 0;
        while (badSlot < kSlots && used[badSlot]) {
            ++badSlot;
        }
        CHECK(count > 1 && badSlot < kSlots);
        rows[count - 1].words[8] = badSlot;
        bindings[badSlot] = host.expired[badSlot];
    }
    const Counts before = host.queue.Current();
    const uint32_t readers = Inspect().readers;
    const Status result = host.queue.Stage(*host.resources.store, rows, count, count * sizeof(Row),
                                           bindings, host.scene, entry.ticket);
    const Counts after = host.queue.Current();
    const uint32_t current = Inspect().readers;
    printf("stage %u %u %llu %u %u %llu %u %u %u %u %u %u\n", tick, count, host.scene,
           static_cast<uint32_t>(result), entry.ticket.index, entry.ticket.serial, readers, current,
           after.frames, after.bytes, after.leases, badSlot);
    const bool full = pressure && tick == 11;
    CHECK(result == (full ? Status::Capacity : last ? Status::Stale : Status::Ok));
    if (result != Status::Ok) {
        CHECK(after == before && readers == current && entry.ticket == Ticket{});
    } else {
        CHECK(after.leases > before.leases && current - readers == after.leases - before.leases);
        if (pressure && tick == 2) {
            Hold(entry, rows, count);
        }
    }
    // Poison the caller's entire buffer before DispatchFrame. Draw must use the retained copy.
    memset(rows, 0xff, sizeof(Row) * kRows);
    return result;
}

void CpuLimits() noexcept {
    CHECK(host.queue.Current() == Counts{});
    res::Store& store = *host.resources.store;
    Row rows[kRows]{};
    for (uint32_t i = 0; i < kRows; ++i) {
        rows[i].words[8] = i % kSlots;
    }
    Ticket ticket{};
    auto stage = [&](uint32_t length, uint64_t bytes) noexcept {
        return host.queue.Stage(store, rows, length, bytes, host.textures, host.scene, ticket);
    };
    const uint32_t before = Inspect().readers;
    CHECK(stage(kRows, sizeof(rows) - 1) == Status::Invalid);
    CHECK(stage(0, 0) == Status::Invalid && stage(kRows + 1, UINT64_MAX) == Status::Invalid);
    rows[kRows - 1].words[8] = kSlots;
    CHECK(stage(kRows, sizeof(rows)) == Status::Invalid);
    rows[kRows - 1].words[8] = kSlots - 1;
    rows[kRows - 1].words[5] = 0x7fc00000u;
    CHECK(stage(kRows, sizeof(rows)) == Status::Invalid);
    rows[kRows - 1].words[5] = 0;
    CHECK(before == Inspect().readers && !ticket.serial);
    for (Entry& entry : host.held) {
        const Ticket old = entry.ticket;
        CHECK(stage(kRows, sizeof(rows)) == Status::Ok);
        CHECK(host.queue.Retire(store, old) == Status::Stale);
        entry.ticket = ticket;
        ticket = {};
    }
    CHECK(stage(kRows, sizeof(rows)) == Status::Capacity && !ticket.serial);
    CHECK(host.queue.Current() == Counts{kFrames, flight::kPayload, kFrames * kSlots});
    CHECK(Inspect().readers == before + kFrames * kSlots);
    for (const Entry& entry : host.held) {
        CHECK(host.queue.Retire(store, entry.ticket) == Status::Ok);
    }
    CHECK(before == Inspect().readers && host.queue.Current() == Counts{});
    printf("limits %u %u %u\n", kFrames, flight::kPayload, kFrames * kSlots);
}

struct Frame {
    Entry& entry;
    Status staged;
    bool afterSubmit;
    draw::Pixels output{};
};

Status Ready(void*, const nova::FrameView&) noexcept {
    return Status::Ok;
}

Status Submit(void* context, nova::FrameToken token) noexcept {
    Frame& frame = *static_cast<Frame*>(context);
    if (frame.staged != Status::Ok) {
        return frame.staged;
    }
    Entry& entry = frame.entry;
    const Status result = host.queue.Submit(*host.display.display, token, entry.ticket, frame.output, entry.receipt);
    if (result == Status::Ok && frame.afterSubmit) {
        // A host-side callback error AFTER a successful Draw. The application
        // must use the receipt even when EndFrame reports this error.
        draw::Receipt duplicate{};
        const Status retry = host.queue.Submit(*host.display.display, token, entry.ticket, {}, duplicate);
        CHECK(retry == Status::Conflict && !duplicate.completion);
        printf("post %llu %llu %u\n", token.frameId, entry.receipt.completion, static_cast<uint32_t>(retry));
        return Status::Failed;
    }
    return result;
}

void CheckTokens(const draw::Receipt& rc) noexcept {
    auto rejects = [](const char* name, const draw::Receipt& other, Status expected) noexcept {
        bool value = true;
        const Status first = draw::Completed(*host.display.display, other, value);
        CHECK(first == expected && value);
        value = false;
        const Status second = draw::Completed(*host.display.display, other, value);
        CHECK(second == expected && !value);
        printf("invalid %s %u %u\n", name, static_cast<uint32_t>(first), static_cast<uint32_t>(second));
    };
    rejects("empty", {}, Status::Invalid);
    draw::Receipt other = rc;
    ++other.frame.runtime.generation;
    rejects("mismatch", other, Status::Stale);
    other.version.runtime = other.frame.runtime;
    rejects("runtime", other, Status::Stale);
    other = rc;
    ++other.device;
    rejects("device", other, Status::Stale);
    other = rc;
    ++other.epoch;
    rejects("epoch", other, Status::Stale);
    other = rc;
    other.completion = UINT64_MAX;
    rejects("future", other, Status::Stale);
}

void Draw(uint32_t tick, uint32_t count, bool pressure, Status staged, Entry& entry) noexcept {
    const uint32_t size = host.display.width * host.display.height * 4;
    const bool capture = !pressure || tick > 12;
    Frame frame{entry, staged, pressure && tick == 13};
    if (capture) {
        frame.output = {pixels, size};
    }
    nova::FrameToken token{};
    CHECK(nova::BeginFrame(host.runtime, {tick * 16666667ull}, token) == Status::Ok);
    nova::FrameReport report{};
    const Status dispatch = nova::DispatchFrame(host.runtime, token, {&frame, Ready, Submit});
    const Status end = nova::EndFrame(host.runtime, token, report);
    const draw::Receipt& rc = entry.receipt;
    printf("frame %u %llu %u %u %llu %llu %llu %u %u %u %u %u %u %llu %u %u\n",
           tick, token.frameId, static_cast<uint32_t>(end), report.submitted ? 1u : 0u, rc.device,
           rc.epoch, rc.completion, rc.adapterVendor, rc.adapterDevice, rc.records, rc.drawCalls,
           static_cast<uint32_t>(rc.readback), static_cast<uint32_t>(rc.present), rc.version.mount,
           rc.frame.runtime.id, rc.frame.runtime.generation);
    CHECK(dispatch == Status::Ok && token.frameId == tick && report.token == token && report.entered && report.closed);
    CHECK(end == (frame.afterSubmit ? Status::Failed : staged) && report.submitted == (end == Status::Ok));
    if (staged != Status::Ok) {
        CHECK(!rc.completion && !rc.records && !rc.drawCalls);
        return;
    }
    CHECK(rc.frame == token && rc.device && rc.epoch && rc.completion && rc.records == count && rc.drawCalls);
    CHECK(rc.adapterVendor && rc.adapterDevice && rc.present == Status::Ok);
    CHECK(rc.readback == (capture ? Status::Ok : Status::Unavailable));
    if (tick == 1) {
        CheckTokens(rc);
    }
    uint64_t scene = 0;
    CHECK(host.queue.Notify(entry.ticket, scene) == Status::Pending && !scene);
    CHECK(host.queue.Retire(*host.resources.store, entry.ticket) == Status::Pending);
    if (capture) {
        uint8_t digest[32]{};
        Hash(pixels, size, digest);
        printf("rgba %u ", tick);
        for (uint8_t octet : digest) {
            printf("%02x", static_cast<uint32_t>(octet));
        }
        printf("\n");
    }
}

void Observe(uint32_t tick, uint32_t source, const Entry& entry, bool publish) noexcept {
    LARGE_INTEGER start{}, now{};
    CHECK(QueryPerformanceCounter(&start));
    bool complete = false;
    uint32_t polls = 0;
    do {
        if (polls) {
            // The public query never blocks. Drive the device's pending fence poll.
            Sleep(1);
            CHECK(nova::Pump(host.runtime) == Status::Ok);
        }
        CHECK(host.queue.Observe(*host.display.display, entry.ticket, complete) == Status::Ok);
        CHECK(QueryPerformanceCounter(&now));
        printf("probe %u %u %llu %llu %u %u %lld\n", tick, source, entry.ticket.serial,
               entry.receipt.completion, complete ? 1u : 0u, polls, now.QuadPart - start.QuadPart);
        CHECK(++polls <= 5000);
    } while (publish && !complete);
    CHECK(host.queue.Retire(*host.resources.store, entry.ticket) == Status::Pending);
    if (!publish) {
        return;
    }
    uint64_t scene = 0;
    CHECK(complete && host.queue.Notify(entry.ticket, scene) == Status::Ok);
    CHECK(scene == (source < 5 ? 1u : 2u));
    CHECK(host.queue.Notify(entry.ticket, scene) == Status::Stale);
    printf("notify %u %u %llu %llu %llu\n", tick, source, entry.ticket.serial, scene, host.scene);
}

void Run(FILE* data, bool gpu, bool pressure) noexcept {
    const uint32_t end = !gpu ? 12u : pressure ? 20u : 240u;
    for (uint32_t tick = 1; tick <= end; ++tick) {
        CHECK(nova::Pump(host.runtime) == Status::Ok);
        if (tick == 5) {
            ChangeScene(tick);
        }
        uint32_t count = 0;
        Row rows[kRows]{};
        CHECK(fread(&count, sizeof(count), 1, data) == 1 && count && count <= kRows);
        CHECK(fread(rows, sizeof(Row), count, data) == count);
        Entry instant{};
        Entry& entry = pressure && tick <= kFrames ? host.held[tick - 1] : instant;
        const Status staged = Stage(tick, rows, count, pressure, entry);
        if (gpu) {
            Draw(tick, count, pressure, staged, entry);
            if (&entry == &instant && staged == Status::Ok) {
                Observe(tick, tick, instant, true);
                Retire(tick, instant);
            }
        }
        if (pressure) {
            for (uint32_t source = 1; source <= tick && source <= kFrames; ++source) {
                if (source + kFrames < tick) {
                    continue;
                }
                const bool due = source + kFrames == tick;
                const Entry& old = host.held[source - 1];
                if (gpu) {
                    Observe(tick, source, old, due);
                }
                if (due || (!gpu && tick == end)) {
                    if (source == 2) {
                        Return(tick, old);
                    }
                    Retire(tick, old);
                }
            }
        }
        const Counts q = host.queue.Current();
        const res::Stats stats = Inspect();
        printf("live %u %u %u %u %u %llu %llu %llu %llu\n", tick, q.frames, q.bytes, q.leases,
               stats.readers, stats.active, stats.retired, stats.peak, stats.tables);
    }
    if (!pressure) {
        CHECK(fgetc(data) == EOF && !ferror(data));
    }
    if (!gpu) {
        CpuLimits();
    }
}
} // namespace

int main(int argc, char** argv) {
    CHECK(argc == 12);
    const bool cpu = !strcmp(argv[1], "cpu");
    const bool capture = !strcmp(argv[1], "capture");
    CHECK(cpu || capture || !strcmp(argv[1], "pressure"));
    const uint32_t width = strtoul(argv[2], nullptr, 10);
    const uint32_t height = strtoul(argv[3], nullptr, 10);
    CHECK(width && height && uint64_t{width} * height <= sizeof(pixels) / 4);
    host.first = strtoull(argv[4], nullptr, 16);
    CHECK(host.first && host.first <= UINT64_MAX - (kSlots - 1));
    FILE* data = nullptr;
    CHECK(!fopen_s(&data, argv[11], "rb") && data);
    Open(argv + 5, !cpu, width, height);
    Run(data, !cpu, !capture);
    CHECK(!fclose(data));
    Close();
    return 0;
}
