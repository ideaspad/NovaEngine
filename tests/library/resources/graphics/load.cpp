// TEST-010-10. One startup texture and 64 demand textures, then the same walk on a new mount.
#include "suite.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

namespace check {
namespace {
constexpr uint32_t kSamples = 64;
constexpr uint64_t kFirstGuid = 0xd800000000000001ULL;
constexpr uint64_t kBlock = 80;
constexpr uint64_t kImage = 2 * 2 * 4;
constexpr uint64_t kStart = kBlock + 104;
constexpr uint64_t kStartPack = kStart + 80;
constexpr uint64_t kDemandPack = 80 + kSamples * kBlock + 104;

enum Stage : uint32_t { Start, Growing, Revisiting, Switching };
enum Value : uint32_t { Input, Index, Delivered, Settled, Cancelled, Failed, Origin, FirstSample };

r::Key Sample(uint64_t number) noexcept {
    return {kFirstGuid + number - 1, 7, 1, r::Kind::Texture};
}

bool Ok(r::Result result) noexcept {
    if (result.status == Status::Ok && result.fault == r::Fault::None) {
        return true;
    }
    fprintf(stderr, "load status=%u fault=%u file=%u guid=%016llx shortage=%llu\n",
            static_cast<unsigned>(result.status), static_cast<unsigned>(result.fault),
            static_cast<unsigned>(result.file), static_cast<unsigned long long>(result.guid),
            static_cast<unsigned long long>(result.shortage));
    return false;
}

bool Alive(void* context, uint64_t owner, uint64_t generation) noexcept {
    auto& s = *static_cast<Suite*>(context);
    for (const auto& sprite : s.scenes.sprites) {
        const auto world = sprite.entity.world;
        if (owner == uint64_t(world.slot) + 1 && generation == world.generation && world.runtime == s.runtime) {
            w::WorldInfo info{};
            return w::QueryWorld(s.Worlds(), world, info).status == Status::Ok;
        }
    }
    return false;
}

Status Deliver(void* context, nova::RequestToken token, const r::Notice& notice) noexcept {
    auto& s = *static_cast<Suite*>(context);
    const auto world = s.scenes.sprites[0].entity.world;
    if (token != s.requests[0] || notice.owner != uint64_t(world.slot) + 1 || notice.generation != world.generation ||
        notice.key != Sample(s.values[Index]) || notice.version != s.current.version || !Ok(notice.result)) {
        ++s.values[Failed];
        return Status::Failed;
    }
    ++s.values[Delivered];
    return Status::Ok;
}

void Settle(void* context, nova::RequestToken token, Status status) noexcept {
    auto& s = *static_cast<Suite*>(context);
    if (token == s.requests[0] && status == Status::Ok && s.values[Delivered] == s.values[Settled] + 1) {
        ++s.values[Settled];
    } else if (token == s.requests[1] && status == Status::Cancelled) {
        ++s.values[Cancelled];
    } else {
        ++s.values[Failed];
    }
}

bool Subscribe(Suite& s, uint32_t view, r::Key key) noexcept {
    const auto world = s.scenes.sprites[view].entity.world;
    const r::Listener listener{&s, uint64_t(world.slot) + 1, world.generation, Alive, Deliver, Settle};
    auto& request = s.requests[view];
    request = {};
    return Ok(r::Request(s.Assets(), key, listener, request));
}

// Issue only one physical read even when two Worlds subscribe. The owner runs a
// claimed ticket before returning, including when the cancellation check fails.
bool ReadSample(Suite& s, r::Key key, bool shared) noexcept {
    auto& store = s.Assets();
    auto& files = s.files[s.values[Input]];
    r::Description description{};
    r::Stats before{}, queued{}, after{};
    NOVA_CHECK(Ok(r::Describe(store, key, description)) && !description.resident &&
               description.pack == r::File::OnDemand && description.bytes == kBlock);
    NOVA_CHECK(Ok(r::Inspect(store, before)) && !before.work && !before.receipts);
    const auto demand = files.Count(r::File::OnDemand);
    const auto cancels = files.cancels.load();
    NOVA_CHECK(Subscribe(s, 0, key));
    if (shared) {
        NOVA_CHECK(Subscribe(s, 1, key) && s.requests[0] != s.requests[1]);
    }
    NOVA_CHECK(Ok(r::Inspect(store, queued)) && queued.work == 1 && queued.receipts == (shared ? 2u : 1u));
    NOVA_CHECK(queued.reserved == kBlock && queued.scratch == kBlock);
    r::Ticket ticket{};
    NOVA_CHECK(Ok(r::TakeWork(store, ticket)));
    const bool cancelled = !shared || Ok(r::Cancel(store, s.requests[1]));
    const auto ran = r::RunWork(store, ticket);
    NOVA_CHECK(Ok(ran) && cancelled);
    uint32_t processed = 0;
    NOVA_CHECK(Ok(r::PumpReads(store, 1, processed)) && processed == 1);
    NOVA_CHECK(Ok(r::Inspect(store, after)) && !after.work && !after.reserved && !after.scratch && after.receipts == 1);
    NOVA_CHECK(after.readsStarted == before.readsStarted + 1 && after.readsFinished == before.readsFinished + 1 &&
               after.active == before.active + kBlock && after.cancels == before.cancels + (shared ? 1u : 0u));
    // First use verifies the full pack and supplies the same 80-byte block.
    // Later reads of this immutable source fetch only the requested block.
    const auto bytes = files.Count(r::File::OnDemand).bytes - demand.bytes;
    NOVA_CHECK(bytes == (demand.bytes ? kBlock : kDemandPack) && after.readBytes == before.readBytes + bytes);
    NOVA_CHECK(files.cancels.load() == cancels && !s.values[Failed] && s.values[Cancelled] == 1);
    NOVA_CHECK(Ok(r::Describe(store, key, description)) && description.resident);
    return true;
}

// Host elapsed time from case entry through Suite::Frame. This includes
// synchronous framebuffer readback, present, receipt and pixel logging,
// EndFrame, refresh, and any request, owner-side I/O or World edit in this step.
// Excludes the outer pump, inter-tick waits and these metric prints.
// Startup mount and candidate preparation happen outside the timed steps.
bool Now(double& micros) noexcept {
#if defined(_WIN32)
    LARGE_INTEGER frequency{}, counter{};
    NOVA_CHECK(QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0 && QueryPerformanceCounter(&counter));
    micros = static_cast<double>(counter.QuadPart) * 1000000.0 / static_cast<double>(frequency.QuadPart);
#elif defined(__EMSCRIPTEN__)
    micros = emscripten_get_now() * 1000.0;
#else
#error This suite requires the Windows or Web graphics host.
#endif
    return true;
}

unsigned long long Number(uint64_t value) noexcept {
    return static_cast<unsigned long long>(value);
}

void Percentiles(Suite& s, const char* phase, uint32_t count) noexcept {
    // One completed sweep, nearest rank. No interpolation across I/O modes.
    auto& samples = s.loadMicros;
    for (uint32_t i = 1; i < count; ++i) {
        const auto value = samples[i];
        uint32_t j = i;
        while (j && samples[j - 1] > value) {
            samples[j] = samples[j - 1];
            --j;
        }
        samples[j] = value;
    }
    printf("loadPercentiles input=%llu phase=%s count=%u p50Us=%llu p95Us=%llu p99Us=%llu\n", Number(s.values[Input]),
           phase, count, Number(samples[(count * 50 - 1) / 100]), Number(samples[(count * 95 - 1) / 100]),
           Number(samples[(count * 99 - 1) / 100]));
}

uint64_t Total(const sample::Files& files) noexcept {
    return files.Count(r::File::Delivery).bytes + files.Count(r::File::Catalog).bytes +
           files.Count(r::File::Startup).bytes + files.Count(r::File::OnDemand).bytes;
}

bool Record(Suite& s, const char* phase, double begin, uint32_t sample = kSamples) noexcept {
    double end = 0;
    NOVA_CHECK(Now(end) && end >= begin);
    const auto elapsed = static_cast<uint64_t>(end - begin);
    if (sample < kSamples) {
        s.loadMicros[sample] = elapsed;
    }
    const auto& files = s.files[s.values[Input]];
    const auto startup = files.Count(r::File::Startup);
    const auto demand = files.Count(r::File::OnDemand);
    r::Stats cpu{};
    NOVA_CHECK(Ok(r::Inspect(s.Assets(), cpu)));
    const auto readBytes = Total(s.files[0]) + Total(s.files[1]);
    const auto& gpu = s.stats;
    printf("loadSample phase=%s input=%llu index=%llu frame=%llu startupBytes=%llu demandBytes=%llu "
           "readBytes=%llu uploads=%llu uploaded=%llu peakTextures=%llu peakStaging=%llu peakPayload=%llu "
           "elapsedUs=%llu\n",
           phase, Number(s.values[Input]), Number(s.values[Index]), Number(s.frame.frameId), Number(startup.bytes),
           Number(demand.bytes), Number(readBytes), Number(gpu.uploads), Number(gpu.uploaded), Number(gpu.peakTextures),
           Number(gpu.peakStaging), Number(cpu.peak), Number(elapsed));
    NOVA_CHECK(startup.bytes == kStartPack && cpu.readBytes == readBytes && !cpu.receipts && !cpu.work);
    NOVA_CHECK(gpu.state == g::State::Ready && gpu.uploaded == gpu.uploads * kImage && !gpu.shortage);
    const auto& receipt = s.receipt;
    NOVA_CHECK(receipt.frame == s.frame && receipt.mount.version == s.current.version &&
               receipt.mount.delivery == s.inputs[s.values[Input]].delivery && receipt.submission == s.submissions);
    NOVA_CHECK(receipt.records == 2 && !receipt.redrawn && receipt.token.value && receipt.token.device == gpu.device &&
               receipt.readback == Status::Ok && receipt.present == Status::Ok);
    NOVA_CHECK(s.Colors(kRed, s.values[Input] ? kGreen : kRed));
    return true;
}

bool First(Suite& s, uint32_t slot, r::Key key, uint64_t id) noexcept {
    nova::FrameToken seen{};
    NOVA_CHECK(g::First(s.Screen(), key, seen) == Status::Ok && seen == nova::FrameToken{s.runtime, id});
    seen = {};
    NOVA_CHECK(g::First(s.Screen(), s.scenes.sprites[slot], 1, key, seen) == Status::Ok &&
               seen == nova::FrameToken{s.runtime, id});
    return true;
}

bool Startup(Suite& s, double begin) noexcept {
    NOVA_CHECK(s.count == 2 && s.current.startup == 2 && s.current.onDemand == 65 && s.current.entries == 67);
    NOVA_CHECK(s.scenes.sprites[0].entity.world != s.scenes.sprites[1].entity.world);
    nova::FrameToken unseen{};
    NOVA_CHECK(g::First(s.Screen(), kBlade, unseen) == Status::Unavailable);
    NOVA_CHECK(s.Frame() && Record(s, "startup", begin));
    const auto demand = s.files[0].Count(r::File::OnDemand);
    NOVA_CHECK(!demand.sizes && !demand.reads && !demand.bytes && !Total(s.files[1]));
    r::Stats cpu{};
    NOVA_CHECK(Ok(r::Inspect(s.Assets(), cpu)) && cpu.active == kStart && !cpu.readsStarted);
    NOVA_CHECK(s.stats.uploads == 1 && s.stats.active == kImage && s.stats.images == 1);
    NOVA_CHECK(First(s, 0, kBlade, s.frame.frameId) && First(s, 1, kBlade, s.frame.frameId));
    s.values[Origin] = s.frame.frameId;
    s.values[FirstSample] = s.frame.frameId + 1;
    s.values[Index] = 1;
    s.stage = Growing;
    return true;
}

bool Grow(Suite& s, double begin) noexcept {
    const auto i = s.values[Index];
    const auto input = s.values[Input];
    const auto key = Sample(i);
    const auto uploads = s.stats.uploads;
    const auto delivered = s.values[Delivered];
    nova::FrameToken unseen{};
    NOVA_CHECK(g::First(s.Screen(), key, unseen) == Status::Unavailable);
    NOVA_CHECK(ReadSample(s, key, !input && i == 1));
    NOVA_CHECK(s.scenes.Update(s, 0, {key.guid, 7, 1}));
    NOVA_CHECK(s.values[Delivered] == delivered && s.values[Settled] == delivered);
    NOVA_CHECK(s.Frame() && Record(s, "cold", begin, static_cast<uint32_t>(i - 1 - input)));
    NOVA_CHECK(!s.values[Failed] && s.values[Delivered] == delivered + 1 && s.values[Settled] == delivered + 1);
    NOVA_CHECK(s.stats.uploads == uploads + 1 && s.stats.active == (i + 1) * kImage);
    NOVA_CHECK(First(s, 0, key, s.frame.frameId) && First(s, 1, kBlade, s.values[Origin]));
    NOVA_CHECK(g::First(s.Screen(), s.scenes.sprites[1], 1, key, unseen) == Status::Unavailable);
    if (i == kSamples) {
        Percentiles(s, "cold", kSamples - static_cast<uint32_t>(input));
        s.stage = Revisiting;
    } else {
        ++s.values[Index];
    }
    return true;
}

bool Finish(Suite& s) noexcept {
    r::Stats cpu{};
    NOVA_CHECK(Ok(r::Inspect(s.Assets(), cpu)) && cpu.readsStarted == 127 && cpu.readsFinished == 127 &&
               cpu.cancels == 1 && !cpu.late && !cpu.evicted && cpu.active == kStart + kSamples * kBlock);
    NOVA_CHECK(!s.values[Failed] && s.values[Delivered] == 127 && s.values[Settled] == 127 && s.values[Cancelled] == 1);
    NOVA_CHECK(s.games == 257 && s.submissions == s.games && s.stats.uploads == 130 && s.stats.uploaded == 2080);
    NOVA_CHECK(s.stats.peakTextures >= (kSamples + 3) * kImage && s.stats.peakStaging >= kImage);
    for (uint32_t input = 0; input < 2; ++input) {
        const auto demand = s.files[input].Count(r::File::OnDemand);
        NOVA_CHECK(demand.bytes == kDemandPack + (kSamples - 1) * kBlock && !s.files[input].cancels.load());
        printf("loadSource input=%u startupReads=%llu demandReads=%llu demandBytes=%llu readBytes=%llu\n", input,
               Number(s.files[input].Count(r::File::Startup).reads), Number(demand.reads), Number(demand.bytes),
               Number(Total(s.files[input])));
    }
    printf("loadTotal frames=%llu samples=%llu textures=%llu uploads=%llu uploaded=%llu reads=%llu "
           "delivered=%llu cancelled=%llu peakTextures=%llu peakStaging=%llu peakPayload=%llu\n",
           Number(s.games), Number(s.submissions), Number(s.stats.active / kImage), Number(s.stats.uploads),
           Number(s.stats.uploaded), Number(cpu.readsFinished), Number(s.values[Delivered]), Number(cpu.cancels),
           Number(s.stats.peakTextures), Number(s.stats.peakStaging), Number(cpu.peak));
    return s.Done();
}

bool Revisit(Suite& s, double begin) noexcept {
    const auto i = s.values[Index];
    const auto input = s.values[Input];
    const auto key = Sample(i);
    const auto read = Total(s.files[input]);
    const auto uploads = s.stats.uploads;
    if (i != kSamples) {
        NOVA_CHECK(s.scenes.Update(s, 0, {key.guid, 7, 1}));
    }
    NOVA_CHECK(s.Frame() && Record(s, "reuse", begin, static_cast<uint32_t>(kSamples - i)));
    NOVA_CHECK(Total(s.files[input]) == read && s.stats.uploads == uploads &&
               s.stats.active == (kSamples + 1) * kImage);
    NOVA_CHECK(First(s, 0, key, s.values[FirstSample] + i - 1) && First(s, 1, kBlade, s.values[Origin]));
    if (i > 1) {
        --s.values[Index];
        return true;
    }
    Percentiles(s, "reuse", kSamples);
    if (input) {
        return Finish(s);
    }
    NOVA_CHECK(s.stats.uploads == kSamples + 1 && !Total(s.files[1]));
    s.saved = s.receipt;
    s.stage = Switching;
    return s.Queue(1);
}

bool Publish(Suite& s, double begin) noexcept {
    NOVA_CHECK(s.current.version == s.saved.mount.version && s.revision.ticket == s.ticket);
    if (s.revision.phase != r::Phase::Ready) {
        NOVA_CHECK(s.revision.result.status == Status::Pending);
        return true;
    }
    // Both live World bindings transfer. The retained sample and the blade
    // are uploaded for B before publication, even though the sample did not change.
    NOVA_CHECK(s.revision.payload == kStart + kBlock && s.revision.bindings == 2 && !s.revision.placeholders);
    NOVA_CHECK(s.stats.uploads == kSamples + 3 && s.stats.candidate == 2 * kImage);
    s.values[Input] = 1;
    NOVA_CHECK(s.Frame() && Record(s, "publish", begin));
    NOVA_CHECK(s.revision.phase == r::Phase::Published && s.revision.effective == s.frame &&
               s.current.version.mount == s.saved.mount.version.mount + 1 && s.current.version == s.revision.after);
    NOVA_CHECK(s.stats.uploads == kSamples + 3 && s.stats.active == 2 * kImage);
    NOVA_CHECK(s.files[1].Count(r::File::OnDemand).bytes == kDemandPack);
    NOVA_CHECK(First(s, 0, Sample(1), s.frame.frameId) && First(s, 1, kBlade, s.frame.frameId));
    s.values[Origin] = s.frame.frameId;
    s.values[FirstSample] = s.frame.frameId;
    s.values[Index] = 2;
    s.stage = Growing;
    return true;
}
} // namespace

bool Load(Suite& s) noexcept {
    double begin = 0;
    NOVA_CHECK(Now(begin));
    switch (s.stage) {
        case Start:
            return Startup(s, begin);
        case Growing:
            return Grow(s, begin);
        case Revisiting:
            return Revisit(s, begin);
        case Switching:
            return Publish(s, begin);
        default:
            return false;
    }
}
} // namespace check
