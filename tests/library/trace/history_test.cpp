#include <nova/trace_session.hpp>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
using nova::Status;
namespace t = nova::trace;
namespace g = nova::graphics;
namespace w = nova::world;
namespace r = nova::resources;

constexpr nova::RuntimeToken kRuntime{1, 2};

void Check(bool ok, const char* step) noexcept {
    if (!ok) {
        fprintf(stderr, "trace history failed at %s\n", step);
        exit(1);
    }
}

// A single direct draw. All borrowed arrays and pixels belong to this fixture.
struct Sample {
    g::Receipt receipt{};
    g::Output output{};
    w::DrawFrame frame{};
    w::DrawPartition partition{};
    w::DrawRun run{0, 1, 1};
    w::DrawRecord record{};
    g::BatchItem batch{};
    g::Rect area{0, 0, 2, 1};
    uint8_t source[8]{};
    uint8_t pixels[8]{};

    Sample(uint64_t id, uint64_t submission, uint64_t serial, uint8_t shade,
           nova::RuntimeToken runtime = kRuntime) noexcept {
        receipt.frame = {runtime, id};
        receipt.submission = submission;
        receipt.target = 7;
        receipt.targetGeneration = 2;
        receipt.token = {runtime, 4, 5, serial};
        receipt.width = 2;
        receipt.height = 1;
        receipt.records = 1;
        receipt.readback = receipt.present = Status::Ok;
        auto& mount = receipt.mount;
        mount.version.runtime = runtime;
        mount.version.mount = 1;
        mount.version.revision.bytes[0] = 11;
        mount.buildId.bytes[0] = 12;
        mount.delivery.bytes[0] = 13;
        mount.sourceMap.bytes[0] = 14;
        mount.compatibility.bytes[0] = 15;
        mount.profile = r::Profile::Development;
        mount.target = r::Target::Windows;
        mount.abi = 1;
        mount.entries = mount.startup = 1;
        frame.frame = receipt.frame;
        frame.submission = submission;
        frame.version.runtime = runtime;
        frame.version.mount = mount.version.mount;
        memcpy(frame.version.revision, mount.version.revision.bytes, sizeof(frame.version.revision));
        memcpy(frame.buildId, mount.buildId.bytes, sizeof(frame.buildId));
        partition.viewport = 9;
        partition.target = receipt.target;
        partition.targetGeneration = receipt.targetGeneration;
        partition.count = partition.runCount = 1;
        frame.views = &partition;
        frame.records = &record;
        frame.runs = &run;
        frame.viewCount = frame.recordCount = frame.runCount = 1;
        record.texture = {{0xc300000000000012ULL, 7, 1, 0}, frame.version, 1};
        record.style.tag = serial;
        record.stableOrder = 1;
        record.transform.m00 = 2;
        source[0] = pixels[0] = shade;
        source[3] = pixels[3] = source[7] = pixels[7] = 255;
        record.image = {source, sizeof(source), 2, 1, 8, 0, 0, 2, 1};
        batch.batch = {runtime, 1};
        output = {&area, 1, &batch, 1, {pixels, sizeof(pixels)}};
    }

    t::Key Identity() const noexcept {
        const auto& m = receipt.mount;
        return {receipt.frame, m.buildId,          m.version.revision, m.version.mount,          m.delivery,
                m.sourceMap,   receipt.submission, receipt.target,     receipt.targetGeneration, receipt.token};
    }

    t::Key Save(t::History& history, t::Capture capture = t::Capture::Pixels) const noexcept {
        t::Frame stored{};
        Check(t::Save(history, {capture}, frame, output, receipt, stored) == Status::Ok, "save");
        Check(stored.key == Identity() && stored.records == 1 && stored.width == 2 && stored.height == 1 &&
                  stored.platform == receipt.mount.target && stored.present == receipt.present,
              "receipt identity");
        return stored.key;
    }

    void Reject(t::History& history, Status reason, t::Capture capture = t::Capture::Pixels) const noexcept {
        t::Frame out{};
        out.records = 77;
        Check(t::Save(history, {capture}, frame, output, receipt, out) == reason && out.records == 77, "rejected save");
    }

    Sample(const Sample&) = delete;
    Sample& operator=(const Sample&) = delete;
};

void Missing(const t::History& history, const t::Key& key) noexcept {
    t::View view{};
    view.bytes = 99;
    Check(t::Find(history, key, view) == Status::Stale && view.bytes == 99, "stale key");
}

void Expect(const t::History& history, const t::Key& key, uint8_t shade) noexcept {
    t::View view{};
    Check(t::Find(history, key, view) == Status::Ok && view.frame.key == key && view.frame.records == 1, "find");
    Check(view.frame.readback == t::Readback::Ready && view.bytes == 8 && view.pixels && view.pixels[0] == shade &&
              view.pixels[7] == 255,
          "frozen pixels");
    Check(view.rows && view.rows[0].note.tag == key.token.value &&
              view.rows[0].note.batch.runtime == key.frame.runtime && view.rows[0].clip.width == 2 &&
              view.rows[0].texture.guid == 0xc300000000000012ULL,
          "frozen draw");
}

void CheckIdentity(const t::History& history, const t::Key& original) noexcept {
    // Change just one field. Include the tail of each digest.
    auto wrong = original;
    ++wrong.frame.runtime.id;
    Missing(history, wrong);
    wrong = original;
    ++wrong.frame.runtime.generation;
    Missing(history, wrong);
    wrong = original;
    ++wrong.frame.frameId;
    Missing(history, wrong);
    wrong = original;
    ++wrong.buildId.bytes[31];
    Missing(history, wrong);
    wrong = original;
    ++wrong.revision.bytes[31];
    Missing(history, wrong);
    wrong = original;
    ++wrong.mount;
    Missing(history, wrong);
    wrong = original;
    ++wrong.delivery.bytes[31];
    Missing(history, wrong);
    wrong = original;
    ++wrong.sourceMap.bytes[31];
    Missing(history, wrong);
    wrong = original;
    ++wrong.submission;
    Missing(history, wrong);
    wrong = original;
    ++wrong.target;
    Missing(history, wrong);
    wrong = original;
    ++wrong.targetGeneration;
    Missing(history, wrong);
    wrong = original;
    ++wrong.token.runtime.id;
    Missing(history, wrong);
    wrong = original;
    ++wrong.token.runtime.generation;
    Missing(history, wrong);
    wrong = original;
    ++wrong.token.device;
    Missing(history, wrong);
    wrong = original;
    ++wrong.token.epoch;
    Missing(history, wrong);
    wrong = original;
    ++wrong.token.value;
    Missing(history, wrong);
}

void Ring() noexcept {
    t::History* history = nullptr;
    Check(t::Open(kRuntime, {2, 1, 8}, history) == Status::Ok && history, "two slots");
    Sample first(1, 1, 1, 10);
    const auto a = first.Save(*history);
    first.pixels[0] = 99;
    first.record.style.tag = 88;
    first.area.width = 1;
    const auto b = Sample(1, 2, 2, 20).Save(*history);
    CheckIdentity(*history, a);
    Expect(*history, b, 20);
    Expect(*history, a, 10);

    Sample(1, 2, 3, 30).Reject(*history, Status::Conflict);
    Sample(2, 1, 3, 30).Reject(*history, Status::Unavailable, t::Capture::Off);
    Sample over(2, 1, 3, 30);
    w::DrawRecord rows[] = {over.record, over.record};
    rows[1].item = 1;
    rows[1].stableOrder = 2;
    g::BatchItem batches[] = {over.batch, over.batch};
    batches[1].item = 1;
    over.frame.records = rows;
    over.output.batches = batches;
    over.frame.recordCount = over.receipt.records = over.partition.count = over.run.count = over.output.batchCount = 2;
    over.Reject(*history, Status::Capacity);
    Expect(*history, b, 20);
    Expect(*history, a, 10);

    // Reusing submission 1 in a newer frame is allowed. Looking up a did not refresh it.
    Sample next(2, 1, 3, 30);
    next.receipt.mount.sourceMap = {};
    next.frame.version.mount = next.record.texture.version.mount = next.receipt.mount.version.mount = 2;
    const auto c = next.Save(*history);
    Missing(*history, a);
    Sample(1, 1, 4, 40).Reject(*history, Status::Stale);
    Expect(*history, b, 20);
    Expect(*history, c, 30);
    auto invented = c;
    invented.sourceMap = b.sourceMap;
    Missing(*history, invented);
    t::Close(history);
    Check(!history, "closed");

    // The next write targets a live slot. An error in the second row must not replace its first row.
    Check(t::Open(kRuntime, {1, 2, 8}, history) == Status::Ok && history, "single slot");
    const auto prior = Sample(1, 1, 1, 10).Save(*history);
    ++rows[1].texture.version.mount;
    over.Reject(*history, Status::Stale);
    Expect(*history, prior, 10);
    rows[1].texture.version = over.frame.version;
    t::Frame saved{};
    Check(t::Save(*history, {t::Capture::Pixels}, over.frame, over.output, over.receipt, saved) == Status::Ok &&
              saved.key == over.Identity() && saved.records == 2,
          "retry corrected second row");
    Missing(*history, prior);
    t::View restored{};
    Check(t::Find(*history, saved.key, restored) == Status::Ok && restored.rows && restored.rows[1].note.item == 1 &&
              restored.pixels && restored.pixels[0] == 30,
          "corrected rows and pixels");
    t::Close(history);
}

void Limits() noexcept {
    t::History* history = nullptr;
    Check(t::Open({}, {}, history) == Status::Invalid && !history, "invalid owner");
    Check(t::Open(kRuntime, {0, 1, 8}, history) == Status::Invalid && !history, "empty history");
    Check(t::Open(kRuntime, {1, 0, 8}, history) == Status::Invalid && !history, "empty rows");
    Check(t::Open(kRuntime, {1, 1, 0}, history) == Status::Invalid && !history, "empty pixel budget");
    Check(t::Open(kRuntime, {65, 1, 8}, history) == Status::Capacity && !history, "too many slots");
    Check(t::Open(kRuntime, {64, UINT32_MAX, 8}, history) == Status::Capacity && !history, "row budget");
    Check(t::Open(kRuntime, {2, 1, UINT64_MAX}, history) == Status::Capacity && !history, "pixel arithmetic");
    Check(t::Open(kRuntime, {1, 1, 7}, history) == Status::Ok && history, "small budget");
    Sample tiny(1, 1, 1, 9);
    tiny.Reject(*history, Status::Capacity);
    tiny.receipt.mount.target = r::Target::None;
    tiny.Reject(*history, Status::Invalid);
    tiny.receipt.mount.target = r::Target::Ios;
    tiny.receipt.mount.profile = r::Profile::Shipping;
    tiny.Reject(*history, Status::Invalid);
    tiny.receipt.mount.profile = r::Profile::Development;
    tiny.receipt.readback = Status::Unavailable;
    tiny.output.readback = {};
    const auto records = tiny.Save(*history, t::Capture::Records);
    t::View view{};
    Check(t::Find(*history, records, view) == Status::Ok && view.rows && !view.pixels && !view.bytes &&
              view.frame.readback == t::Readback::NotRequested,
          "records without pixels");
    t::Close(history);
    Check(t::Open(kRuntime, {64, 1, 8}, history) == Status::Ok && history, "max slots");
    t::Key keys[64]{};
    for (uint32_t i = 0; i < 130; ++i) {
        const uint32_t slot = i % 64;
        const auto evicted = keys[slot];
        keys[slot] = Sample(i + 1, 1, i + 1, static_cast<uint8_t>(i)).Save(*history);
        if (i >= 64) {
            Missing(*history, evicted);
        }
    }
    for (uint32_t i = 66; i < 130; ++i) {
        Expect(*history, keys[i % 64], static_cast<uint8_t>(i));
    }
    t::Close(history);
}

void Attachments() noexcept {
    constexpr nova::RuntimeToken other{2, 2};
    constexpr nova::RuntimeToken rebuilt{1, 3};
    t::History* left = nullptr;
    t::History* right = nullptr;
    Check(t::Open(kRuntime, {1, 1, 8}, left) == Status::Ok && left, "left");
    Check(t::Open(other, {1, 1, 8}, right) == Status::Ok && right, "right");
    const auto a = Sample(1, 1, 1, 10).Save(*left, t::Capture::Delay);
    const auto b = Sample(1, 1, 1, 20, other).Save(*right);
    Missing(*left, b);
    Missing(*right, a);
    Sample(2, 1, 2, 30, rebuilt).Reject(*left, Status::Stale);
    auto* first = left;
    Check(t::Open(rebuilt, {}, left) == Status::Conflict && left == first, "occupied attachment");
    t::View view{};
    Check(t::Find(*left, a, view) == Status::Ok && view.frame.readback == t::Readback::Pending && !view.pixels &&
              !view.bytes,
          "pending retained");
    t::Close(left);
    Check(!left, "detach with pending read");
    t::Close(left);
    Expect(*right, b, 20);
    Check(t::Open(kRuntime, {1, 1, 8}, left) == Status::Ok && left, "reattach");
    Missing(*left, a);
    const uint8_t late[8] = {10};
    Check(t::Complete(*left, a, t::Readback::Ready, late, sizeof(late)) == Status::Stale, "detached completion");
    Expect(*left, Sample(2, 1, 2, 30).Save(*left), 30);
    t::Close(left);

    Check(t::Open(rebuilt, {1, 1, 8}, left) == Status::Ok && left, "runtime id reused");
    const auto c = Sample(1, 1, 1, 40, rebuilt).Save(*left);
    Missing(*left, a);
    Check(t::Complete(*left, a, t::Readback::Ready, late, sizeof(late)) == Status::Stale, "prior generation");
    Expect(*left, c, 40);
    Expect(*right, b, 20);
    t::Close(left);
    t::Close(right);
    Check(!left && !right, "both closed");
}

// Exercise the public wire protocol with known pixels. No physical GPU or presentation is implied.
struct ImageHost {
    static constexpr uint32_t kWidth = 129;
    static constexpr uint32_t kHeight = 128;
    nova::RuntimeToken runtime{};
    t::Channel* channel = nullptr;
    r::Target target;
    // The tests run serially. Keep both large buffers off the Web stack.
    inline static uint8_t pixels[kWidth * kHeight * 4]{};
    inline static char response[t::kReplyBytes + 1]{};

    static Status Inspect(void* context, t::Snapshot& snapshot) noexcept {
        auto& host = *static_cast<ImageHost*>(context);
        snapshot.state = t::State::Paused;
        snapshot.current = Sample(1, 1, 1, 1, host.runtime).receipt.mount;
        snapshot.current.target = host.target;
        return Status::Ok;
    }

    static Status Execute(void* context, const t::Request& request, t::History* history, t::Reply& reply) noexcept {
        if (request.op == t::Op::Detach) {
            return Status::Ok;
        }
        if (request.op != t::Op::Step || !history) {
            return Status::Unsupported;
        }
        auto& host = *static_cast<ImageHost*>(context);
        Sample sample(1, 1, 1, 1, host.runtime);
        sample.receipt.mount.target = host.target;
        sample.receipt.width = kWidth;
        sample.receipt.height = kHeight;
        for (uint32_t i = 0; i < sizeof(host.pixels); ++i) {
            host.pixels[i] = static_cast<uint8_t>(i + i / 16384);
        }
        sample.output.readback = {host.pixels, sizeof(host.pixels)};
        const auto status = t::Save(*history, {request.capture}, sample.frame, sample.output, sample.receipt,
                                    reply.frames[0]);
        memset(host.pixels, 0, sizeof(host.pixels));
        reply.frameCount = status == Status::Ok ? 1u : 0u;
        return status;
    }

    explicit ImageHost(r::Target platform) noexcept : target(platform) {
        const nova::RuntimeConfig config{};
        Check(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, runtime) == Status::Ok &&
                  nova::Start(runtime) == Status::Ok,
              "image runtime");
        const t::Host host{1, runtime, true, {1, 1, sizeof(pixels)}, this, Inspect, Execute};
        Check(t::Start(host, channel) == Status::Ok, "image host");
    }

    ImageHost(const ImageHost&) = delete;
    ImageHost& operator=(const ImageHost&) = delete;

    ~ImageHost() noexcept {
        Check(t::Shutdown(channel) == Status::Ok && nova::RequestStop(runtime) == Status::Ok &&
                  nova::Pump(runtime) == Status::Ok && nova::Release(runtime) == Status::Ok,
              "image shutdown");
    }

    void Send(const char* line) noexcept {
        uint32_t used = 0;
        Check(t::Exchange(*channel, line, static_cast<uint32_t>(strlen(line)), response, sizeof(response), used) ==
                      Status::Ok &&
                  used <= t::kReplyBytes && strlen(response) == used,
              "image exchange");
    }
};

void ImageRanges(r::Target platform) noexcept {
    ImageHost host(platform);
    host.Send("HELLO 2 0000000000000001 control");
    const char* session = strstr(host.response, "\"session\":\"");
    const char* name = platform == r::Target::Ios ? "\"platform\":\"ios\"" : "\"platform\":\"android\"";
    Check(session && strstr(host.response, name), "mobile session");
    const auto id = strtoull(session + strlen("\"session\":\""), nullptr, 10);
    uint32_t seq = 0;
    auto send = [&](const char* op) {
        char line[t::kCommandBytes]{};
        snprintf(line, sizeof(line), "Q %llu %u 0000000000000001 %u %u 0c%062u 0b%062u 1 %s", id, ++seq,
                 host.runtime.id, host.runtime.generation, 0u, 0u, op);
        host.Send(line);
    };
    send("step plain pixels");
    Check(strstr(host.response, "\"readback\":\"ready\""), "mobile history");
    auto image = [&](const char* suffix, const char* expected) {
        char op[256]{};
        snprintf(op, sizeof(op), "image 1 1 7 2 4 5 1 0d%062u 0e%062u%s", 0u, 0u, suffix);
        send(op);
        Check(strstr(host.response, expected) != nullptr, expected);
    };
    image("", "\"reason\":\"response_capacity\"");
    image(" 0 0", "\"reason\":\"syntax\"");
    image(" 0 4097", "\"reason\":\"syntax\"");
    image(" 4294967295 2", "\"reason\":\"image_range\"");
    image(" 16511 2", "\"reason\":\"image_range\"");
    image(" 4096 4096", "\"rgba\":\"01020304");
    Check(strstr(host.response, "\"count\":4096") && strstr(host.response, "\"first\":4096"), "image range echo");
    image(" 16511 1", "\"rgba\":\"00010203\"");
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && !strcmp(argv[1], "--image-session")) {
        ImageHost host(r::Target::Android);
        char line[t::kCommandBytes + 2]{};
        while (fgets(line, sizeof(line), stdin)) {
            line[strcspn(line, "\r\n")] = '\0';
            host.Send(line);
            puts(host.response);
            fflush(stdout);
        }
        return 0;
    }
    Ring();
    Limits();
    Attachments();
    ImageRanges(r::Target::Android);
    ImageRanges(r::Target::Ios);
    puts("trace history ok: identity, bounded retention, recovery, independent attachments, mobile image parts");
    return 0;
}
