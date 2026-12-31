#include <nova/trace_session.hpp>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
namespace t = nova::trace;
using nova::Status;

// Fixed host metadata. Deliberately use integer values outside the precise range of a JS number.
constexpr uint64_t kRun = 0xfedcba9876543210;
constexpr uint64_t kMount = 9007199254740993;
constexpr char kBuild[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
constexpr char kRevision[] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
constexpr char kControl[] = "HELLO 2 fedcba9876543210 control";
constexpr char kRead[] = "HELLO 2 fedcba9876543210 read";
static_assert(t::kProtocol == 2 && t::kCommandBytes == 2048 && t::kReplyBytes == 65536);

char response[t::kReplyBytes + 1]{};
uint32_t exchanges = 0;

void Check(bool ok, int line, const char* expression) {
    if (!ok) {
        fprintf(stderr, "protocol_test.cpp:%d exchange=%u %s\n%.1200s\n", line, exchanges, expression, response);
        exit(1);
    }
}
#define CHECK(expr) Check((expr), __LINE__, #expr)

unsigned long long U64(uint64_t n) {
    return static_cast<unsigned long long>(n);
}

struct Expected {
    const char* result = "ok";
    const char* reason = "none";
};
constexpr Expected kSyntax{"invalid", "syntax"};
constexpr Expected kDuplicate{"expired", "sequence"};
constexpr Expected kOld{"expired", "session"};
constexpr Expected kBusy{"conflict", "controller"};
constexpr Expected kDenied{"denied", "read_only"};

// Check individual fields without relying on the order of the JSON members.
void Field(const char* name, const char* expected) {
    char pair[128]{};
    const int count = snprintf(pair, sizeof(pair), "\"%s\":\"%s\"", name, expected);
    CHECK(count > 0 && static_cast<size_t>(count) < sizeof(pair));
    if (!strstr(response, pair)) {
        Check(false, __LINE__, pair);
    }
}

void Decimal(const char* name, uint64_t n) {
    char text[24]{};
    snprintf(text, sizeof(text), "%llu", U64(n));
    Field(name, text);
}

struct Application {
    nova::RuntimeToken runtime{};
    t::Snapshot snapshot{};
    uint32_t calls = 0;
    uint32_t detached = 0;
    uint32_t delivered = 0;
    bool available = true;

    static Status Inspect(void* context, t::Snapshot& out) noexcept {
        const auto& app = *static_cast<Application*>(context);
        out = app.snapshot;
        return nova::QueryInput(app.runtime, out.input);
    }

    static void Input(void* context, const nova::InputEdge& edge) noexcept {
        auto& app = *static_cast<Application*>(context);
        CHECK(edge.injected && edge.kind == nova::InputKind::Press && edge.code == 63);
        ++app.delivered;
    }

    static Status Game(void* context, const nova::FrameView& frame) noexcept {
        auto& app = *static_cast<Application*>(context);
        ++app.snapshot.games;
        app.snapshot.last = frame.token;
        return nova::RouteInput(frame.token, {context, nullptr, Input});
    }

    static Status Execute(void* context, const t::Request& request, t::History* history, t::Reply& reply) noexcept {
        auto& app = *static_cast<Application*>(context);
        ++app.calls;
        CHECK(history && request.session != 0);
        switch (request.op) {
            case t::Op::Pause:
                app.snapshot.state = t::State::Paused;
                return Status::Ok;
            case t::Op::Resume:
                app.snapshot.state = t::State::Running;
                return Status::Ok;
            case t::Op::Step:
                CHECK(request.mode == t::Mode::Plain && request.capture == t::Capture::Off);
                return nova::RunHeadlessFrame(app.runtime, {request.seq, app.available}, {context, Game, nullptr},
                                              reply.report);
            case t::Op::Focus:
                return nova::SetFocus(app.runtime, request.value);
            case t::Op::Suspend:
                return nova::SetSuspended(app.runtime, request.value);
            case t::Op::Pump:
                return nova::Pump(app.runtime);
            case t::Op::Stop:
                app.snapshot.state = t::State::Stopping;
                return nova::RequestStop(app.runtime);
            case t::Op::Detach:
                ++app.detached;
                return Status::Ok;
            default:
                return Status::Unsupported;
        }
    }
};

struct Identity {
    uint64_t run = kRun;
    nova::RuntimeToken runtime{};
    const char* build = kBuild;
    const char* revision = kRevision;
    uint64_t mount = kMount;
};

struct Fixture {
    Application app{};
    t::Channel* channel = nullptr;
    Identity current{};
    char line[t::kCommandBytes + 2]{};

    explicit Fixture(bool control = true) {
        const nova::RuntimeConfig config{};
        CHECK(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, app.runtime) == Status::Ok);
        CHECK(nova::Start(app.runtime) == Status::Ok && nova::SetFocus(app.runtime, true) == Status::Ok);
        current.runtime = app.runtime;
        auto& mount = app.snapshot.current;
        mount.version.runtime = app.runtime;
        mount.version.mount = kMount;
        mount.target = nova::resources::Target::Windows;
        mount.profile = nova::resources::Profile::Development;
        memset(mount.buildId.bytes, 0xaa, sizeof(mount.buildId.bytes));
        memset(mount.version.revision.bytes, 0xbb, sizeof(mount.version.revision.bytes));
        memset(mount.delivery.bytes, 0xcc, sizeof(mount.delivery.bytes));
        memset(mount.sourceMap.bytes, 0xdd, sizeof(mount.sourceMap.bytes));
        Connect(control);
    }

    void Connect(bool control = true) {
        const t::Host host{kRun, app.runtime, control, {}, &app, Application::Inspect, Application::Execute};
        CHECK(t::Start(host, channel) == Status::Ok && channel);
    }

    ~Fixture() {
        if (channel) {
            CHECK(t::Shutdown(channel) == Status::Ok && !channel);
        }
        CHECK(nova::RequestStop(app.runtime) == Status::Ok && nova::Pump(app.runtime) == Status::Ok);
        CHECK(nova::Release(app.runtime) == Status::Ok);
    }

    void Bytes(const char* data, uint32_t size, Expected want) {
        ++exchanges;
        uint32_t used = UINT32_MAX;
        memset(response, '?', sizeof(response));
        CHECK(t::Exchange(*channel, data, size, response, sizeof(response), used) == Status::Ok);
        CHECK(used >= 2 && used <= t::kReplyBytes && response[used] == '\0' && strlen(response) == used);
        CHECK(response[0] == '{' && response[used - 1] == '}' && !strpbrk(response, "\r\n"));
        Field("result", want.result);
        Field("reason", want.reason);
        Field("run", "fedcba9876543210");
        CHECK(strstr(response, "\"protocol\":2,") || strstr(response, "\"protocol\":2}"));
    }

    void Raw(const char* text, Expected want) {
        Bytes(text, static_cast<uint32_t>(strlen(text)), want);
    }

    uint64_t Hello(bool control) {
        Raw(control ? kControl : kRead, {});
        Field("role", control ? "control" : "read");
        Field("buildId", kBuild);
        Field("contentRevision", kRevision);
        Decimal("mount", kMount);
        Decimal("seq", 0);
        constexpr char prefix[] = "\"session\":\"";
        const char* at = strstr(response, prefix);
        CHECK(at);
        const uint64_t session = strtoull(at + sizeof(prefix) - 1, nullptr, 10);
        CHECK(session);
        Decimal("session", session);
        return session;
    }

    uint32_t Format(uint64_t session, uint64_t seq, const char* op, const Identity& id) {
        const int n =
            snprintf(line, sizeof(line), "Q %llu %llu %016llx %u %u %s %s %llu %s", U64(session), U64(seq), U64(id.run),
                     id.runtime.id, id.runtime.generation, id.build, id.revision, U64(id.mount), op);
        CHECK(n > 0 && static_cast<uint32_t>(n) <= t::kCommandBytes);
        return static_cast<uint32_t>(n);
    }

    void Send(uint64_t session, uint64_t seq, const char* op, Expected want = {}) {
        const uint32_t n = Format(session, seq, op, current);
        Bytes(line, n, want);
        Decimal("session", session);
        Decimal("seq", seq);
    }
};

void Unbound(uint64_t seq) {
    Decimal("session", 0);
    Decimal("seq", seq);
    Field("role", "read");
    CHECK(strstr(response, "\"current\":null"));
}

void Roles() {
    Fixture readonly(false);
    readonly.Raw(kControl, {"denied", "control_disabled"});
    Unbound(0);
    const uint64_t view = readonly.Hello(false);
    readonly.Send(view, 1, "pause", kDenied);
    readonly.Send(view, 1, "query", kDuplicate);
    readonly.Send(view, 2, "query");
    // Readers can ask about history. With no controller only the history itself is absent.
    char history[256]{};
    snprintf(history, sizeof(history), "image 1 1 1 1 1 1 1 %s %s", kBuild, kRevision);
    readonly.Send(view, 3, history, {"unavailable", "history"});
    snprintf(history, sizeof(history), "region 1 1 1 1 1 1 1 %s %s 0 0 1 1 0 16", kBuild, kRevision);
    readonly.Send(view, 4, history, {"unavailable", "history"});
    readonly.Send(view, 5, "query");
    CHECK(!readonly.app.calls);

    Fixture f;
    f.Raw("HELLO 1 fedcba9876543210 control", {"incompatible", "protocol"});
    f.Raw("HELLO 2 fedcba9876543211 control", {"expired", "run"});
    Unbound(0);
    const uint64_t controller = f.Hello(true);
    f.Raw(kControl, kBusy);
    uint64_t readers[7]{};
    for (uint64_t& reader : readers) {
        reader = f.Hello(false);
    }
    f.Raw(kRead, {"unavailable", "sessions"});
    char move[160]{};
    snprintf(move, sizeof(move), "move %s %s", kBuild, kRevision);
    const char* writes[]{"pause",     "resume", "stop", "inject 1 press 63", "step plain off", "focus 0",
                         "suspend 1", "pump",   move};
    uint64_t seq = 0;
    for (const char* op : writes) {
        f.Send(readers[0], ++seq, op, kDenied);
        f.Send(readers[0], seq, "query", kDuplicate);
    }
    f.Send(readers[0], ++seq, "query");
    CHECK(!f.app.calls && !f.app.snapshot.games);
    f.Send(controller, 1, "pause");
    f.Send(controller, 2, "inject 1 press 63");
    f.Send(readers[1], 1, "detach");
    CHECK(!f.app.detached && strstr(response, "\"input\":[]"));
    f.Raw(kControl, kBusy);
    CHECK(f.Hello(false) > readers[6]);
    f.Send(controller, 3, "detach");
    Field("result", "cancelled");
    CHECK(f.app.detached == 1);
    const uint64_t next = f.Hello(true);
    CHECK(next > controller);
    f.Bytes(f.line, f.Format(controller, 4, "resume", f.current), kOld);
    Unbound(4);
    f.Send(next, 1, "pause");
    f.Send(next, 2, "step plain off");
    CHECK(!f.app.delivered);
    f.Send(readers[0], ++seq, "query");
    Decimal("games", 1);
    Field("state", "paused");
    CHECK(t::Shutdown(f.channel) == Status::Ok && !f.channel && f.app.detached == 2);
}

void Channels() {
    Fixture f;
    const uint64_t owner = f.Hello(true);
    f.Send(owner, 1, "pause");
    f.Send(owner, 2, "step plain off");
    t::Channel* first = f.channel;
    f.channel = nullptr;
    f.Connect();
    f.Raw(kControl, kBusy);
    const uint64_t reader = f.Hello(false);
    CHECK(reader != owner);
    f.Send(reader, 1, "query");
    f.Bytes(f.line, f.Format(owner, 2, "step plain off", f.current), kOld);
    CHECK(f.app.snapshot.games == 1);
    CHECK(t::Shutdown(first) == Status::Ok && !first);
    const uint64_t next = f.Hello(true);
    CHECK(next > reader);
    f.Bytes(f.line, f.Format(owner, 2, "step plain off", f.current), kOld);
    f.Send(next, 2, "step plain off");
    f.Send(next, 2, "step plain off", kDuplicate);
    CHECK(f.app.snapshot.games == 2);
    CHECK(t::Shutdown(f.channel) == Status::Ok && !f.channel);
    f.Connect();
    CHECK(f.Hello(true) > next);
    f.Bytes(f.line, f.Format(next, 3, "step plain off", f.current), kOld);
    CHECK(f.app.snapshot.games == 2);
}

void StaleShutdown() {
    Fixture f;
    const auto old = f.app.runtime;
    f.Hello(true);
    CHECK(nova::RequestStop(old) == Status::Ok && nova::Pump(old) == Status::Ok);
    CHECK(nova::Release(old) == Status::Ok);
    const nova::RuntimeConfig config{};
    f.app.runtime = {};
    CHECK(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, f.app.runtime) == Status::Ok);
    CHECK(f.app.runtime.id == old.id && f.app.runtime.generation != old.generation);
    CHECK(nova::Start(f.app.runtime) == Status::Ok);
    f.current.runtime = f.app.runtime;
    f.app.snapshot.current.version.runtime = f.app.runtime;
    t::Channel* stale = f.channel;
    f.channel = nullptr;
    f.Connect();
    const uint64_t owner = f.Hello(true);
    CHECK(t::Shutdown(stale) == Status::Stale && !stale && !f.app.detached);
    f.Raw(kControl, kBusy);
    f.Send(owner, 1, "pause");
}

struct Mixed {
    uint32_t calls = 0;

    static void Input(void* context, const nova::InputEdge& edge) noexcept {
        auto& mixed = *static_cast<Mixed*>(context);
        switch (++mixed.calls) {
            case 1:
                CHECK(!edge.injected && edge.kind == nova::InputKind::Press && edge.code == 4);
                break;
            case 2:
                CHECK(edge.injected && edge.kind == nova::InputKind::Press && edge.code == 63);
                break;
            case 3:
                CHECK(!edge.injected && edge.kind == nova::InputKind::Capture && edge.code == 3);
                break;
            case 4:
                CHECK(!edge.injected && edge.kind == nova::InputKind::Press && edge.code == 7);
                break;
            case 5:
                CHECK(edge.injected && edge.kind == nova::InputKind::Press && edge.code == 2);
                break;
            default:
                CHECK(false);
        }
    }

    static Status Game(void* context, const nova::FrameView& frame) noexcept {
        return nova::RouteInput(frame.token, {context, nullptr, Input});
    }
};

void DisconnectInput(bool eof) {
    Fixture f;
    const uint64_t owner = f.Hello(true);
    const auto runtime = f.app.runtime;
    uint64_t key = 0, capture = 0, pending = 0, hostInjected = 0;
    CHECK(nova::QueueInput(runtime, {1, nova::InputKind::Press, 4}, key) == Status::Ok);
    f.Send(owner, 1, "inject 1 press 63");
    CHECK(nova::QueueInput(runtime, {1, nova::InputKind::Capture, 3}, capture) == Status::Ok);
    Mixed mixed{};
    nova::FrameReport report{};
    CHECK(nova::RunHeadlessFrame(runtime, {1}, {&mixed, Mixed::Game}, report) == Status::Ok);
    CHECK(mixed.calls == 3);
    // Unread host receipts, a delivered auxiliary key, pending host keys and
    // auxiliary events sharing the same key codes must survive independently.
    f.Send(owner, 2, "inject 1 release 4");
    CHECK(nova::QueueInput(runtime, {1, nova::InputKind::Press, 7}, pending) == Status::Ok);
    f.Send(owner, 3, "inject 1 press 7");
    CHECK(nova::QueueInput(runtime, {1, nova::InputKind::Press, 2, true}, hostInjected) == Status::Ok);
    f.Send(owner, 4, "inject 1 press 6");
    if (eof) {
        CHECK(t::Shutdown(f.channel) == Status::Ok && !f.channel);
    } else {
        f.Send(owner, 5, "detach");
        Field("result", "game");
        Field("result", "cancelled");
    }
    nova::InputState state{};
    CHECK(nova::QueryInput(runtime, state) == Status::Ok);
    CHECK(state.focused && !state.suspended && state.generation == 1 && state.captured == 8);
    CHECK(state.pressed == ((1u << 4) | (1u << 7) | (1u << 2)));
    CHECK(nova::RunHeadlessFrame(runtime, {2}, {&mixed, Mixed::Game}, report) == Status::Ok);
    CHECK(mixed.calls == 5);
    nova::InputReceipt receipt{};
    const uint64_t ids[] = {key, capture, pending, hostInjected};
    for (uint64_t id : ids) {
        CHECK(nova::TakeInputReceipt(runtime, receipt) == Status::Ok);
        CHECK(receipt.result == nova::InputResult::Game && receipt.serial == id);
        CHECK(receipt.frame.runtime == runtime && receipt.frame.frameId == (id <= capture ? 1u : 2u));
    }
    CHECK(nova::TakeInputReceipt(runtime, receipt) == Status::Pending);
}

void Identities() {
    Fixture f;
    const uint64_t id = f.Hello(true);
    Identity other = f.current;
    --other.run;
    f.Bytes(f.line, f.Format(id, 1, "pause", other), {"expired", "run"});
    Unbound(1);
    f.Bytes(f.line, f.Format(id + 1, 1, "pause", f.current), kOld);
    Unbound(1);
    CHECK(!f.app.calls);
    f.Send(id, 1, "pause");
    // A bound request consumes its sequence even when its expected version is stale.
    Identity wrong[]{f.current, f.current, f.current, f.current, f.current};
    ++wrong[0].runtime.id;
    ++wrong[1].runtime.generation;
    wrong[2].build = kRevision;
    wrong[3].revision = kBuild;
    --wrong[4].mount;
    constexpr Expected failures[]{{"expired", "runtime"},
                                  {"expired", "runtime"},
                                  {"incompatible", "build"},
                                  {"expired", "catalog"},
                                  {"expired", "catalog"}};
    uint64_t seq = 1;
    for (uint32_t i = 0; i < 5; ++i) {
        f.Bytes(f.line, f.Format(id, ++seq, "step plain off", wrong[i]), failures[i]);
        Decimal("session", id);
        Decimal("seq", seq);
        f.Send(id, seq, "step plain off", kDuplicate);
        f.Send(id, ++seq, "query");
        Field("state", "paused");
        Decimal("games", 0);
    }
    CHECK(f.app.calls == 1);
    f.Send(id, kMount, "step plain off");
    f.Send(id, kMount - 1, "step plain off", kDuplicate);
    f.Send(id, kMount, "resume", kDuplicate);
    f.Send(id, UINT64_MAX, "query");
    f.Send(id, UINT64_MAX, "step plain off", kDuplicate);
    CHECK(f.app.snapshot.games == 1 && f.app.calls == 2);
}

void Framing() {
    Fixture f;
    f.Raw("", kSyntax);
    const char* badHello[]{"HELLO 02 fedcba9876543210 read",
                           "HELLO 2 fedcba9876543210 owner",
                           "HELLO 2 0000000000000000 read",
                           "HELLO 2 FEDCBA9876543210 read",
                           "HELLO 2 1234 read",
                           "HELLO 2 fedcba9876543210 read\n",
                           "HELLO 2 fedcba9876543210 read extra"};
    for (const char* text : badHello) {
        f.Raw(text, kSyntax);
    }
    const uint64_t id = f.Hello(true);
    uint64_t seq = 1;
    const uint32_t n = f.Format(id, seq, "pause", f.current);
    uint32_t used = UINT32_MAX;
    CHECK(t::Exchange(*f.channel, nullptr, n, response, sizeof(response), used) == Status::Invalid && used == 0);
    CHECK(t::Exchange(*f.channel, f.line, n, nullptr, sizeof(response), used) == Status::Invalid && used == 0);
    used = UINT32_MAX;
    CHECK(t::Exchange(*f.channel, f.line, n, response, t::kReplyBytes, used) == Status::Capacity);
    CHECK(used == 0 && !f.app.calls);
    const uint8_t separators[]{0, '\r', '\n', '\t', 0x80, 0xff};
    for (uint8_t value : separators) {
        f.line[1] = static_cast<char>(value);
        f.Bytes(f.line, n, kSyntax);
    }
    f.line[1] = ' ';
    memset(f.line + n, 'X', sizeof(f.line) - n);
    f.Bytes(f.line, t::kCommandBytes, kSyntax);
    f.Bytes(f.line, t::kCommandBytes + 1, kSyntax);
    CHECK(!f.app.calls);
    // No NUL terminator is required in the input span. Only its first n bytes are a command.
    f.Bytes(f.line, n, {});
    CHECK(f.app.calls == 1);
    const char* malformed[]{"",
                            "unknown",
                            "query ",
                            "step  plain off",
                            "step plain",
                            "step plain bad",
                            "step bad off",
                            "move 00 11",
                            "inject 0 press 0",
                            "inject 1 press 64",
                            "inject 1 press 01",
                            "inject 1 press 1.0",
                            "inject 1 press -1",
                            "focus 2",
                            "suspend 0 extra",
                            "image 1",
                            "region 1"};
    for (const char* op : malformed) {
        f.Bytes(f.line, f.Format(id, ++seq, op, f.current), kSyntax);
        f.Send(id, seq, "query");
    }
    const char* numbers[]{"0", "01", "+1", "-1", "1.0", "1e1", "18446744073709551616"};
    for (const char* value : numbers) {
        const int length =
            snprintf(f.line, sizeof(f.line), "Q %llu %s fedcba9876543210 %u %u %s %s %llu resume", U64(id), value,
                     f.app.runtime.id, f.app.runtime.generation, kBuild, kRevision, U64(kMount));
        CHECK(length > 0 && static_cast<uint32_t>(length) < sizeof(f.line));
        f.Bytes(f.line, static_cast<uint32_t>(length), kSyntax);
    }
    CHECK(f.app.calls == 1);
    f.Send(id, ++seq, "step plain off");
    Decimal("lastFrame", 1);
}

void Steps() {
    Fixture f;
    const uint64_t id = f.Hello(true);
    f.Send(id, 1, "step plain off", {"conflict", "not_paused"});
    f.Send(id, 2, "pause");
    f.Send(id, 3, "inject 1 press 63");
    Field("result", "queued");
    f.Send(id, 4, "focus 0");
    Field("result", "cancelled");
    f.Send(id, 5, "focus 1");
    Decimal("focus", 2);
    f.Send(id, 6, "inject 1 press 63", {"expired", "input"});
    f.Send(id, 7, "inject 2 press 63");
    f.Send(id, 7, "inject 2 press 63", kDuplicate);
    f.app.available = false;
    f.Send(id, 8, "step plain off", {"unavailable", "execute"});
    f.app.available = true;
    f.Send(id, 8, "step plain off", kDuplicate);
    CHECK(!f.app.snapshot.games && !f.app.delivered);
    f.Send(id, 9, "step plain off");
    Field("result", "game");
    Decimal("lastFrame", 1);
    CHECK(strstr(response, "\"entered\":true") && strstr(response, "\"closed\":true") &&
          strstr(response, "\"submitted\":false"));
    f.Send(id, 9, "step plain off", kDuplicate);
    f.Send(id, 9, "resume", kDuplicate);
    f.Send(id, 10, "query");
    Field("state", "paused");
    CHECK(f.app.snapshot.games == 1 && f.app.delivered == 1);
    f.Send(id, 11, "suspend 1");
    f.Send(id, 12, "step plain off", {"unavailable", "suspended"});
    f.Send(id, 13, "suspend 0");
    f.Send(id, 14, "step plain off");
    Decimal("lastFrame", 2);
    CHECK(f.app.snapshot.games == 2 && f.app.delivered == 1);
    f.Send(id, 15, "resume");
    Field("state", "running");
}

void Stop() {
    Fixture f;
    const uint64_t id = f.Hello(true);
    f.Send(id, 1, "pause");
    f.Send(id, 2, "inject 1 press 63");
    f.Send(id, 3, "stop");
    Field("state", "stopping");
    Field("result", "cancelled");
    CHECK(strstr(response, "\"focused\":false"));
    f.Send(id, 4, "step plain off", {"unavailable", "stopped"});
    f.Raw(kRead, {"unavailable", "stopped"});
    f.Send(id, 5, "detach");
    CHECK(f.app.detached == 1 && !f.app.snapshot.games && !f.app.delivered);
}
} // namespace

int main() {
    Roles();
    Channels();
    StaleShutdown();
    DisconnectInput(false);
    DisconnectInput(true);
    Identities();
    Framing();
    Steps();
    Stop();
    puts("protocol=ok");
    return 0;
}
