#include "../app.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
namespace t = nova::trace;
using nova::Status;
constexpr uint64_t kRun = 0xfedcba9876543210;
constexpr uint64_t kMount = 9007199254740993;
constexpr char kControl[] = "HELLO 2 fedcba9876543210 control";
constexpr char kRead[] = "HELLO 2 fedcba9876543210 read";
constexpr char kBuild[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
constexpr char kRevision[] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
constexpr char kWrite[] = "project apply 7 end";
static_assert(t::kMaxProperties == 96 && t::kCommandBytes == 2048);
char response[t::kReplyBytes + 1]{};
char nested[t::kReplyBytes + 1]{};
uint32_t exchanges = 0;

void Check(bool ok, int line, const char* test) {
    if (!ok) {
        fprintf(stderr, "channel.cpp:%d response=%u %s\n%.1000s\n", line, exchanges, test, response);
        exit(1);
    }
}
#define CHECK(expr) Check((expr), __LINE__, #expr)

unsigned long long Number(uint64_t value) {
    return static_cast<unsigned long long>(value);
}

struct Expected {
    const char* result = "ok";
    const char* reason = "none";
};
constexpr Expected kDuplicate{"expired", "sequence"};
constexpr Expected kSyntax{"invalid", "syntax"};
constexpr Expected kEvidence{"unavailable", "project_evidence"};

void Field(const char* name, const char* value) {
    char pair[128]{};
    const int n = snprintf(pair, sizeof(pair), "\"%s\":\"%s\"", name, value);
    CHECK(n > 0 && static_cast<size_t>(n) < sizeof(pair));
    Check(strstr(response, pair) != nullptr, __LINE__, pair);
}

uint64_t Decimal(const char* prefix) {
    const char* start = strstr(response, prefix);
    CHECK(start);
    start += strlen(prefix);
    char* end = nullptr;
    const uint64_t value = strtoull(start, &end, 10);
    CHECK(end > start && *end == '"');
    return value;
}

struct Fixture {
    nova::RuntimeToken runtime{};
    t::Channel* channel = nullptr;
    t::Snapshot snapshot{};
    t::Project project{this, Command, Observe};
    t::Properties properties{{{"accepted", 0}}, 1};
    Status observeStatus = Status::Ok;
    Status commandStatus = Status::Ok;
    uint32_t commands = 0;
    uint32_t observations = 0;
    uint32_t accepted = 0;
    bool reenter = false;
    uint32_t probes = 0;
    uint64_t owner = 0;
    uint64_t seq = 0;
    uint64_t observedSession = 0;
    uint64_t observedSeq = 0;
    char line[t::kCommandBytes + 2]{};
    const char* expectedText = nullptr;
    uint32_t expectedSize = 0;

    Fixture() {
        const nova::RuntimeConfig config{};
        CHECK(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, runtime) == Status::Ok);
        CHECK(nova::Start(runtime) == Status::Ok && nova::SetFocus(runtime, true) == Status::Ok);
        auto& current = snapshot.current;
        current.version.runtime = runtime;
        current.version.mount = kMount;
        current.target = nova::resources::Target::Windows;
        current.profile = nova::resources::Profile::Development;
        memset(current.buildId.bytes, 0xaa, sizeof(current.buildId.bytes));
        memset(current.version.revision.bytes, 0xbb, sizeof(current.version.revision.bytes));
        CHECK(t::Start({kRun, runtime, true, {}, this, Inspect, Execute}, channel) == Status::Ok && channel);
    }

    ~Fixture() {
        CHECK(t::Shutdown(channel) == Status::Ok && !channel);
        CHECK(nova::RequestStop(runtime) == Status::Ok && nova::Pump(runtime) == Status::Ok);
        CHECK(nova::Release(runtime) == Status::Ok);
    }

    static Status Inspect(void* context, t::Snapshot& out) noexcept {
        const auto& app = *static_cast<Fixture*>(context);
        out = app.snapshot;
        return nova::QueryInput(app.runtime, out.input);
    }

    static Status Execute(void* context, const t::Request& request, t::History*, t::Reply&) noexcept {
        auto& app = *static_cast<Fixture*>(context);
        CHECK(request.op != t::Op::Project);
        switch (request.op) {
            case t::Op::Pause:
                app.snapshot.state = t::State::Paused;
                return Status::Ok;
            case t::Op::Suspend:
                return nova::SetSuspended(app.runtime, request.value);
            case t::Op::Focus:
                return nova::SetFocus(app.runtime, request.value);
            case t::Op::Detach:
                return Status::Ok;
            default:
                return Status::Unsupported;
        }
    }

    // Probe the busy guard from both callbacks, including the original protocol entry point.
    void Reenter() {
        if (reenter) {
            reenter = false;
            ++probes;
            t::Channel* const original = channel;
            uint32_t used = 7;
            nested[0] = '?';
            CHECK(t::ExchangeProject(*channel, project, kRead, sizeof(kRead) - 1, nested, sizeof(nested), used) ==
                  Status::Reentrant);
            CHECK(!used && nested[0] == '?');
            used = 7;
            CHECK(t::Exchange(*channel, kRead, sizeof(kRead) - 1, nested, sizeof(nested), used) == Status::Reentrant);
            CHECK(!used && nested[0] == '?');
            CHECK(t::Shutdown(channel) == Status::Reentrant && channel == original);
            reenter = true;
        }
    }

    static Status Command(void* context, const t::Request& request, const char* text, uint32_t size) noexcept {
        auto& app = *static_cast<Fixture*>(context);
        ++app.commands;
        CHECK(request.op == t::Op::Project && request.run == kRun && request.session == app.owner);
        CHECK(request.seq == app.seq && request.key.frame.runtime == app.runtime && request.key.mount == kMount);
        CHECK(request.key.revision == app.snapshot.current.version.revision &&
              request.key.buildId == app.snapshot.current.buildId);
        CHECK(text && text == app.expectedText && size == app.expectedSize && !memcmp(text + size, " end", 4));
        app.Reenter();
        if (size == 4 && !memcmp(text, "blur", 4)) {
            CHECK(nova::SetFocus(app.runtime, false) == Status::Ok);
        }
        if (app.commandStatus == Status::Ok) {
            ++app.accepted;
        }
        return app.commandStatus;
    }

    static Status Observe(void* context, const t::Reply& reply, t::Properties& out) noexcept {
        auto& app = *static_cast<Fixture*>(context);
        CHECK(reply.run == kRun && reply.runtime == app.runtime && reply.session && !out.count);
        ++app.observations;
        app.observedSession = reply.session;
        app.observedSeq = reply.seq;
        app.Reenter();
        out = app.properties;
        if (out.count && out.rows[0].name && !strcmp(out.rows[0].name, "accepted")) {
            out.rows[0].value = app.accepted;
        }
        return app.observeStatus;
    }

    uint32_t Format(uint64_t session, uint64_t number, const char* operation) {
        const int n =
            snprintf(line, sizeof(line), "Q %llu %llu %016llx %u %u %s %s %llu %s", Number(session), Number(number),
                     Number(kRun), runtime.id, runtime.generation, kBuild, kRevision, Number(kMount), operation);
        CHECK(n > 0 && static_cast<size_t>(n) < sizeof(line));
        return static_cast<uint32_t>(n);
    }

    // A nonzero body length authorizes exactly one callback. Malformed and repeated
    // requests use the live session, so a mistaken dispatch fails immediately.
    uint64_t Exchange(const char* data, uint32_t size, Expected want, uint32_t body = 0, bool legacy = false) {
        const uint32_t before = commands;
        const uint32_t observed = observations;
        expectedText = body ? data + size - 4 - body : nullptr;
        expectedSize = body;
        uint32_t used = UINT32_MAX;
        ++exchanges;
        const Status status = legacy
                                  ? t::Exchange(*channel, data, size, response, sizeof(response), used)
                                  : t::ExchangeProject(*channel, project, data, size, response, sizeof(response), used);
        expectedText = nullptr;
        CHECK(status == Status::Ok && used > 1 && used <= t::kReplyBytes);
        CHECK(response[used] == '\0' && strlen(response) == used && !strpbrk(response, "\r\n"));
        CHECK(response[0] == '{' && response[used - 1] == '}');
        Field("result", want.result);
        Field("reason", want.reason);
        const uint64_t session = Decimal("\"session\":\"");
        CHECK(commands == before + (body ? 1u : 0u));
        const bool observe = session && !legacy;
        CHECK(observations == observed + (observe ? 1u : 0u));
        if (observe) {
            CHECK(observedSession == session && observedSeq == Decimal("\"seq\":\""));
        }
        const bool published = observe && properties.count && strcmp(want.reason, "project_evidence");
        CHECK((strstr(response, "\"project\":") != nullptr) == published);
        if (published && !strcmp(properties.rows[0].name, "accepted")) {
            CHECK(Decimal("\"accepted\":\"") == accepted);
        }
        return session;
    }

    void Send(const char* op, Expected want = {}, uint32_t body = 0) {
        const uint32_t size = Format(owner, ++seq, op);
        CHECK(Exchange(line, size, want, body) == owner && Decimal("\"seq\":\"") == seq);
    }

    void Replay() {
        CHECK(Exchange(line, Format(owner, seq, kWrite), kDuplicate) == owner);
        CHECK(Decimal("\"seq\":\"") == seq);
    }

    void Apply(Expected want = {}) {
        Send(kWrite, want, sizeof("apply 7") - 1);
    }
};

void Permissions(Fixture& app) {
    app.owner = app.Exchange(kControl, sizeof(kControl) - 1, {});
    CHECK(app.owner);
    CHECK(!app.Exchange(kControl, sizeof(kControl) - 1, {"conflict", "controller"}));
    const uint64_t reader = app.Exchange(kRead, sizeof(kRead) - 1, {});
    CHECK(reader && reader != app.owner);
    app.Send(kWrite, {"conflict", "not_paused"});
    app.Replay();
    app.Send("pause");
    CHECK(app.Exchange(app.line, app.Format(reader, 1, kWrite), {"denied", "read_only"}) == reader);
    CHECK(app.Exchange(app.line, app.Format(reader, 1, "query"), kDuplicate) == reader);
    CHECK(app.Exchange(app.line, app.Format(reader, 2, "query"), {}) == reader);
    app.Send("suspend 1");
    app.Send(kWrite, {"unavailable", "suspended"});
    app.Replay();
    app.Send("suspend 0");
    app.Send("focus 1");
    Field("focus", "2");

    uint32_t n = app.Format(app.owner, app.seq + 1, kWrite);
    char* run = strstr(app.line, "fedcba9876543210");
    CHECK(run);
    *run = '1';
    CHECK(!app.Exchange(app.line, n, {"expired", "run"}));
    CHECK(!app.Exchange(app.line, app.Format(UINT64_MAX, app.seq + 1, kWrite), {"expired", "session"}));
    app.Apply();
    app.Replay();

    n = app.Format(app.owner, ++app.seq, kWrite);
    char* buildId = strstr(app.line, kBuild);
    CHECK(buildId);
    *buildId = 'e';
    CHECK(app.Exchange(app.line, n, {"incompatible", "build"}) == app.owner);
    app.Replay();
    n = app.Format(app.owner, ++app.seq, kWrite);
    char* revision = strstr(app.line, kRevision);
    CHECK(revision);
    *revision = 'e';
    CHECK(app.Exchange(app.line, n, {"expired", "catalog"}) == app.owner);
    app.Replay();
    app.Apply();
}

void Entry(Fixture& app) {
    const uint32_t n = app.Format(app.owner, app.seq + 1, kWrite);
    const uint32_t before = app.observations;
    uint32_t used = 0;
    response[0] = '?';
    const t::Project incomplete[]{{&app, nullptr, Fixture::Observe}, {&app, Fixture::Command, nullptr}};
    for (const auto& missing : incomplete) {
        used = 7;
        CHECK(t::ExchangeProject(*app.channel, missing, app.line, n, response, sizeof(response), used) ==
              Status::Invalid);
        CHECK(!used && response[0] == '?');
    }
    used = 7;
    CHECK(t::ExchangeProject(*app.channel, app.project, app.line, n, response, t::kReplyBytes, used) ==
          Status::Capacity);
    CHECK(!used && response[0] == '?' && before == app.observations);
    CHECK(!app.Exchange(app.line, n, kSyntax, 0, true));
    app.reenter = true;
    app.Apply();
    app.reenter = false;
    CHECK(app.probes == 2);
    app.Replay();
    CHECK(app.Exchange(app.line, app.Format(app.owner, ++app.seq, "query"), {}, 0, true) == app.owner);
    app.Apply();
}

void Grammar(Fixture& app) {
    const char* invalid[] = {"project",         "project end",          "project end ok end", "project x end end",
                             "project x",       "project x end ",       "project x  end",     "project x  y end",
                             "project x\t end", "project x\n end",      "project x\r end",    "project x\xc3\xa9 end",
                             "project X end",   "project a-b end",      "project a_b end",    "project a/b end",
                             "project x. end",  "project \"name\" end", "project x end x"};
    for (const char* op : invalid) {
        CHECK(!app.Exchange(app.line, app.Format(app.owner, app.seq + 1, op), kSyntax));
        app.Apply();
    }
    const uint32_t n = app.Format(app.owner, app.seq + 1, "project xy end");
    app.line[n - 5] = '\0';
    CHECK(!app.Exchange(app.line, n, kSyntax));
    app.Send("project append a1 end", {}, 9);

    // Ten fixed words precede the body. The final "end" occupies the hundredth slot.
    char words[200] = "project ";
    for (uint32_t i = 0; i < 90; ++i) {
        memcpy(words + 8 + 2 * i, "x ", 2);
    }
    memcpy(words + 188, "end", 4);
    CHECK(!app.Exchange(app.line, app.Format(app.owner, app.seq + 1, words), kSyntax));
    memcpy(words + 186, "end", 4);
    app.Send(words, {}, 177);

    const uint32_t start = app.Format(app.owner, ++app.seq, "project ");
    memset(app.line + start, 'z', t::kCommandBytes - start);
    memcpy(app.line + t::kCommandBytes - 3, " end", 4);
    CHECK(!app.Exchange(app.line, t::kCommandBytes + 1, kSyntax));
    memcpy(app.line + t::kCommandBytes - 4, " end!", 5);
    CHECK(app.Exchange(app.line, t::kCommandBytes, {}, t::kCommandBytes - start - 4) == app.owner);
    CHECK(app.line[t::kCommandBytes] == '!');
    app.Replay();
}

void Rejection(Fixture& app) {
    const uint32_t accepted = app.accepted;
    app.commandStatus = Status::Invalid;
    app.Apply({"invalid", "project"});
    app.Replay();
    app.commandStatus = Status::Conflict;
    app.Apply({"conflict", "project"});
    app.Replay();
    app.commandStatus = Status::Capacity;
    app.Apply({"unavailable", "project"});
    app.Replay();
    CHECK(app.accepted == accepted);
    app.commandStatus = Status::Ok;
    app.Apply();
    CHECK(app.accepted == accepted + 1);
}

void Evidence(Fixture& app) {
    const t::Properties good = app.properties;
    app.properties = {};
    app.Send("query");
    app.properties = {{{"x", 0}, {"X", UINT64_MAX}, {"a12345678901234567890123456789_", kMount}}, 3};
    app.Send("query");
    CHECK(strstr(response, "\"project\":{\"x\":\"0\",\"X\":\"18446744073709551615\","
                           "\"a12345678901234567890123456789_\":\"9007199254740993\"}"));

    char names[t::kMaxProperties][12]{};
    app.properties.count = t::kMaxProperties;
    for (uint32_t i = 0; i < app.properties.count; ++i) {
        snprintf(names[i], sizeof(names[i]), "P_%u", i);
        app.properties.rows[i] = {names[i], i};
    }
    app.Send("query");
    for (uint32_t i = 0; i < app.properties.count; ++i) {
        char value[12]{};
        snprintf(value, sizeof(value), "%u", i);
        Field(names[i], value);
    }

    // Observation runs after the application. Never retry the mutation on failure.
    const uint32_t before = app.accepted;
    app.observeStatus = Status::Unavailable;
    app.Apply(kEvidence);
    app.observeStatus = Status::Ok;
    app.properties = good;
    app.Replay();
    CHECK(app.accepted == before + 1);
    app.Apply();
    const char* bad[] = {nullptr, "",    "x",  "2bad",      "_",
                         "a.b",   "x\n", "\"", "a\xc3\xa9", "a1234567890123456789012345678901"};
    for (const char* name : bad) {
        app.properties = {{{"x", 1}, {name, 2}}, 2};
        app.Apply(kEvidence);
        app.properties = good;
        app.Replay();
        app.Send("query");
    }
    const uint32_t excess[] = {t::kMaxProperties + 1, UINT32_MAX};
    for (uint32_t count : excess) {
        for (uint32_t i = 0; i < t::kMaxProperties; ++i) {
            app.properties.rows[i] = {names[i], i};
        }
        app.properties.count = count;
        app.Apply(kEvidence);
        app.properties = good;
        app.Replay();
        app.Apply();
    }
}

void Collect(Fixture& app) {
    app.Send("inject 2 press 63");
    Field("result", "queued");
    app.Send("project blur end", {}, 4);
    Field("result", "cancelled");
    CHECK(strstr(response, "\"focused\":false"));
    app.Replay();
    CHECK(strstr(response, "\"input\":[]"));
    // A rejected operation can still have generated real Runtime input receipts.
    app.Send("focus 1");
    app.Send("inject 3 press 63");
    app.commandStatus = Status::Conflict;
    app.Send("project blur end", {"conflict", "project"}, 4);
    Field("result", "cancelled");
    CHECK(strstr(response, "\"focused\":false"));
    app.commandStatus = Status::Ok;
    app.Replay();
    CHECK(strstr(response, "\"input\":[]"));
    app.Apply();
}

} // namespace

int main() {
    Fixture app;
    Permissions(app);
    Entry(app);
    Grammar(app);
    Rejection(app);
    Evidence(app);
    Collect(app);
    printf("exchanges=%u commands=%u accepted=%u observations=%u channel=ok\n", exchanges, app.commands, app.accepted,
           app.observations);
    return 0;
}
