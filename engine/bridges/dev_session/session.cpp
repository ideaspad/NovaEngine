#if defined(_WIN32)
#define _CRT_RAND_S
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#endif

#include "session.hpp"

#include <nova/halo_dev.hpp>

#if !NOVA_SESSION_DEVELOPMENT
#error The local development channel must not be linked into a shipping host
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nova::dev_session {
namespace {

constexpr unsigned kLineBytes = 1024;
constexpr unsigned kMaxWords = 15;
constexpr uint64_t kLastRequest = 9007199254740991ULL;
constexpr char kBuild[] = NOVA_SESSION_BUILD;
constexpr char kPublic[] = NOVA_SESSION_DIGEST;
constexpr char kDevelopment[] = NOVA_SESSION_DEV_DIGEST;
constexpr char kExample[] = NOVA_SESSION_EXAMPLE_DIGEST;
constexpr char kHex[] = "0123456789abcdef";
static_assert(sizeof(kBuild) == 65 && sizeof(kPublic) == 65 && sizeof(kDevelopment) == 65 && sizeof(kExample) == 65);
static_assert(halo::kTypeGuid == NOVA_SESSION_GUID && halo::kContract.version == NOVA_SESSION_VERSION &&
              halo::kContract.signature == NOVA_SESSION_SIGNATURE);
static_assert(sizeof(float) == 4);

constexpr bool DescriptionsMatch() noexcept {
    for (unsigned i = 0; i < 32; ++i) {
        const uint8_t byte = halo::kContract.digest[i];
        if (kPublic[2 * i] != kHex[byte >> 4] || kPublic[2 * i + 1] != kHex[byte & 15]) {
            return false;
        }
    }
    for (unsigned i = 0; i < sizeof(kDevelopment); ++i) {
        if (kDevelopment[i] != halo::kDevelopmentDigest[i]) {
            return false;
        }
    }
    return true;
}
static_assert(DescriptionsMatch(), "Rebuild the SDK headers and descriptions together");

bool LocalPipes() noexcept {
#if defined(_WIN32)
    return GetFileType(GetStdHandle(STD_INPUT_HANDLE)) == FILE_TYPE_PIPE &&
           GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_PIPE &&
           _setmode(_fileno(stdin), _O_BINARY) >= 0 && _setmode(_fileno(stdout), _O_BINARY) >= 0;
#else
    struct stat in{};
    struct stat out{};
    return fstat(STDIN_FILENO, &in) == 0 && fstat(STDOUT_FILENO, &out) == 0 &&
           S_ISFIFO(in.st_mode) && S_ISFIFO(out.st_mode);
#endif
}

bool NewId(char (&id)[33]) noexcept {
    unsigned words[4]{};
#if defined(_WIN32)
    for (unsigned& word : words) {
        if (rand_s(&word) != 0) {
            return false;
        }
    }
#else
    FILE* source = fopen("/dev/urandom", "rb");
    if (!source) {
        return false;
    }
    const size_t count = fread(words, sizeof(words), 1, source);
    if (fclose(source) != 0 || count != 1) {
        return false;
    }
#endif
    return snprintf(id, sizeof(id), "%08x%08x%08x%08x", words[0], words[1], words[2], words[3]) == 32;
}

struct Command {
    char text[kLineBytes + 2]{};
    const char* words[kMaxWords]{};
    unsigned count = 0;
};

enum class Line { End, Invalid, Complete };

// Keep the C++ boundary to a bounded ASCII grammar. Always drain an oversized
// record before accepting another. Never execute a partial command at EOF.
Line ReadLine(Command& command) noexcept {
    unsigned length = 0;
    bool rejected = false;
    for (;;) {
        const int value = getchar();
        if (value == EOF) {
            return length || rejected ? Line::Invalid : Line::End;
        }
        if (value == '\n') {
            break;
        }
        if (length > kLineBytes || (value != '\r' && (value < 32 || value > 126))) {
            rejected = true;
        } else {
            command.text[length++] = static_cast<char>(value);
        }
    }
    if (length && command.text[length - 1] == '\r') {
        --length;
    }
    if (!length || length > kLineBytes || rejected) {
        return Line::Invalid;
    }
    command.text[length] = 0;
    for (unsigned i = 0; i < length; ++i) {
        if (command.text[i] == '\r') {
            return Line::Invalid;
        }
        if (command.text[i] == ' ') {
            command.text[i] = 0;
        } else if (i == 0 || !command.text[i - 1]) {
            if (command.count == kMaxWords) {
                return Line::Invalid;
            }
            command.words[command.count++] = command.text + i;
        }
    }
    return command.count ? Line::Complete : Line::Invalid;
}

bool Decimal(const char* word, uint64_t limit, uint64_t& out) noexcept {
    if (!*word || (word[0] == '0' && word[1])) {
        return false;
    }
    uint64_t value = 0;
    for (; *word; ++word) {
        if (*word < '0' || *word > '9') {
            return false;
        }
        const unsigned digit = static_cast<unsigned>(*word - '0');
        if (value > (limit - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
    }
    out = value;
    return true;
}

bool Hex(const char* word, size_t digits, uint64_t& out) noexcept {
    if (strlen(word) != digits) {
        return false;
    }
    out = 0;
    for (; *word; ++word) {
        const char* found = strchr(kHex, *word);
        if (!found) {
            return false;
        }
        out = (out << 4) | static_cast<unsigned>(found - kHex);
    }
    return true;
}

const char* Boolean(bool value) noexcept {
    return value ? "true" : "false";
}

struct Client {
    char id[33]{};
    Target* target = nullptr;
    RuntimeToken runtime{};
    uint64_t last = 0;
    bool controller = false;
    const char* label = "";
};

struct Channel {
    Target& a;
    Target& b;
    bool allowWrite;
    Client clients[8]{};
};

struct Outcome {
    const char* result = "ok";
    const char* reason = "none";
};

struct Reply {
    const char* op = "invalid";
    const char* stage = "parse";
    uint64_t request = 0;
    uint64_t field = 0;
    Client client{};
    bool describe = false;
    bool ready = false;
    bool inFrame = false;
    bool stopped = false;
    bool hasControl = false;
    bool returnValue = false;
    bool stagedDirty = false;
    halo::Inspection snapshot{};
    ControlReply control{};
};

void PrintPermissions(const char* name, unsigned mask) noexcept {
    printf(",\"%s\":[", name);
    bool comma = false;
    for (unsigned id = 1; id <= 3; ++id) {
        if (mask & (1u << id)) {
            printf("%s\"%u\"", comma ? "," : "", id);
            comma = true;
        }
    }
    putchar(']');
}

void PrintDescription(const Reply& reply) noexcept {
    const Client& client = reply.client;
    const Target& target = *client.target;
    printf(",\"target\":\"%s\",\"role\":\"%s\",\"protocol\":1,\"version\":%u,"
           "\"signature\":\"%016llx\",\"digest\":\"%s\",\"developmentDigest\":\"%s\","
           "\"exampleDigest\":\"%s\",\"typeGuid\":\"%016llx\","
           "\"declared\":true,\"registered\":%s,\"ready\":%s",
           client.label, client.controller ? "controller" : "observer", halo::kContract.version,
           halo::kContract.signature, kPublic, kDevelopment, kExample, halo::kTypeGuid,
           Boolean(target.registered), Boolean(reply.ready));
    PrintPermissions("inspect", reply.ready ? NOVA_SESSION_INSPECT_MASK : 0);
    PrintPermissions("write", reply.ready && client.controller ? NOVA_SESSION_WRITE_MASK : 0);
    const bool control = reply.ready && client.controller && target.control && target.application;
    printf(",\"control\":%s", control ? "[\"pause\",\"inject\",\"step\",\"resume\",\"pump\"]" : "[]");
    if (reply.ready) {
        printf(",\"object\":{\"owner\":\"%llu\",\"slot\":%u,\"generation\":%u}",
               target.object.owner, target.object.slot, target.object.generation);
    } else {
        printf(",\"object\":null");
    }
}

void OptionalId(uint64_t value) noexcept {
    if (value) {
        printf("%llu", value);
    } else {
        printf("null");
    }
}

const char* DeliveryName(InputResult result) noexcept {
    switch (result) {
        case InputResult::Cancelled: return "cancelled";
        case InputResult::Ui: return "ui";
        case InputResult::Game: return "game";
        case InputResult::Ignored: return "ignored";
    }
    return "unknown";
}

void PrintControl(const ControlReply& state) noexcept {
    printf(",\"dev\":\"%s\",\"event\":\"%s\",\"focus\":%llu,\"focused\":%s,\"suspended\":%s,"
           "\"pressed\":\"%016llx\",\"captured\":\"%016llx\",\"serial\":",
           state.dev, state.event, state.input.generation, Boolean(state.input.focused),
           Boolean(state.input.suspended), state.input.pressed, state.input.captured);
    OptionalId(state.serial);
    printf(",\"pending\":%llu,\"pendingRequest\":", state.pending);
    OptionalId(state.pendingRequest);
    printf(",\"cancelledRequest\":");
    OptionalId(state.cancelledRequest);
    printf(",\"entered\":%s,\"ended\":%s,\"error\":",
           state.frameAttempted ? Boolean(state.frame.entered) : "null",
           state.frameAttempted ? Boolean(state.frame.closed) : "null");
    if (state.error) {
        printf("\"%s\"", state.error);
    } else {
        printf("null");
    }
    printf(",\"simulation\":%llu,\"cleanups\":%llu,\"completions\":%llu,\"settlements\":%llu,"
           "\"deliveries\":[", state.simulation, state.cleanups, state.completions, state.settlements);
    for (uint64_t i = 0; i < state.deliveryCount; ++i) {
        const Delivery& delivery = state.deliveries[i];
        printf("%s{\"request\":%llu,\"seq\":%llu,\"serial\":%llu,\"FrameId\":",
               i ? "," : "", delivery.request, delivery.seq, delivery.receipt.serial);
        OptionalId(delivery.receipt.frame.frameId);
        printf(",\"result\":\"%s\"}", DeliveryName(delivery.receipt.result));
    }
    putchar(']');
}

void PrintValue(const Reply& reply) noexcept {
    const halo::Inspection& sample = reply.snapshot;
    printf(",\"state\":\"value\",\"dirty\":%s,\"submittedCount\":%u,\"value\":",
           Boolean(sample.dirty), sample.submittedCount);
    if (reply.field == 1) {
        const halo::Texture& texture = sample.value.texture;
        printf("{\"guid\":\"%llu\",\"localId\":", texture.guid);
        if (texture.hasLocalId) {
            printf("\"%llu\",\"localIdState\":\"value\"}", texture.localId);
        } else {
            printf("null,\"localIdState\":\"missing\"}");
        }
    } else if (reply.field == 2) {
        printf("%.9g", static_cast<double>(sample.value.opacity));
    } else {
        printf("%u", sample.submittedCount);
    }
    if (strcmp(reply.op, "write") == 0) {
        printf(",\"stagedDirty\":%s", Boolean(reply.stagedDirty));
    }
}

// Only fixed names, validated numeric values and host-issued identities enter
// the response. No input text, pointers, raw objects or borrowed views escape.
bool Send(const Reply& reply, Outcome status) noexcept {
    const Client& client = reply.client;
    printf("{\"op\":\"%s\",\"session\":\"%s\",\"request\":%llu,\"RuntimeId\":%u,\"generation\":%u,"
           "\"BuildId\":\"%s\",\"ContentRevision\":null,\"MountGeneration\":null,"
           "\"result\":\"%s\",\"reason\":\"%s\",\"stage\":\"%s\",\"field\":\"%llu\",\"FrameId\":",
           reply.op, client.id, reply.request, client.runtime.id, client.runtime.generation, kBuild,
           status.result, status.reason, reply.stage, reply.field);
    // A failed Begin has no frame. Do not attribute that attempt to the last
    // closed frame, which remains valid for subsequent read-only queries.
    const FrameReport* frame = reply.hasControl && reply.control.frameAttempted ? &reply.control.frame :
                               client.target ? &client.target->lastFrame : nullptr;
    if (frame && frame->closed && frame->token.runtime == client.runtime) {
        printf("%llu,\"submitted\":%s", frame->token.frameId, Boolean(frame->submitted));
    } else {
        printf("null,\"submitted\":null");
    }
    printf(",\"presented\":null,\"presentationState\":\"no_graphics_target\"");
    if (reply.describe) {
        PrintDescription(reply);
    }
    if (reply.hasControl) {
        PrintControl(reply.control);
    }
    if (reply.returnValue) {
        PrintValue(reply);
    }
    printf("}\n");
    return fflush(stdout) == 0 && !ferror(stdout);
}

Outcome CheckTarget(Reply& reply) noexcept {
    const Target& target = *reply.client.target;
    RuntimeInfo info{};
    if (target.runtime != reply.client.runtime) {
        return {"stale", "runtime"};
    }
    const Status status = QueryRuntime(target.runtime, info);
    if (status != Status::Ok) {
        return status == Status::Stale ? Outcome{"stale", "runtime"} : Outcome{"failed", "runtime_query"};
    }
    reply.stopped = info.stopRequested || info.state == RuntimeState::Stopped || info.state == RuntimeState::Stopping;
    if (reply.stopped) {
        return {"stale", "stopped"};
    }
    reply.inFrame = info.state == RuntimeState::InFrame;
    const bool stable = info.state == RuntimeState::Ready ||
                        (reply.inFrame && target.lastFrame.closed && target.lastFrame.token.runtime == target.runtime);
    reply.ready = target.registered && stable && target.api && target.context &&
                  target.object.owner && target.object.slot && target.object.generation;
    return {};
}

Outcome Hello(Channel& channel, const Command& command, Reply& reply) noexcept {
    reply.op = "hello";
    reply.stage = "hello";
    const char* const* words = command.words;
    if (command.count != 9) {
        return {"invalid", "syntax"};
    }
    if (strcmp(words[1], "1") != 0) {
        return {"incompatible", "protocol"};
    }
    const bool a = strcmp(words[2], "A") == 0;
    if (!a && strcmp(words[2], "B") != 0) {
        return {"invalid", "target"};
    }
    const bool control = strcmp(words[3], "controller") == 0;
    if (!control && strcmp(words[3], "observer") != 0) {
        return {"invalid", "role"};
    }
    if (control && !channel.allowWrite) {
        return {"denied", "write_disabled"};
    }
    if (strcmp(words[4], kBuild) != 0) {
        return {"incompatible", "build"};
    }
    uint64_t version = 0;
    uint64_t signature = 0;
    if (!Decimal(words[5], UINT32_MAX, version) || version != halo::kContract.version) {
        return {"incompatible", "version"};
    }
    if (!Hex(words[6], 16, signature) || signature != halo::kContract.signature) {
        return {"incompatible", "signature"};
    }
    if (strcmp(words[7], kPublic) != 0) {
        return {"incompatible", "digest"};
    }
    if (strcmp(words[8], kDevelopment) != 0) {
        return {"incompatible", "development_digest"};
    }

    Client* next = nullptr;
    for (Client& current : channel.clients) {
        if (current.target && control && current.controller) {
            return {"conflict", "controller"};
        }
        if (!current.target && !next) {
            next = &current;
        }
    }
    if (!next) {
        return {"capacity", "sessions"};
    }
    Target& target = a ? channel.a : channel.b;
    if (target.registered) {
        const halo::Api* bound = nullptr;
        if (halo::Bind(halo::kContract, bound).status != halo::Status::Ok || !bound || bound != target.api) {
            return {"incompatible", "provider"};
        }
    }
    Client& client = reply.client;
    client.target = &target;
    client.runtime = target.runtime;
    client.controller = control;
    client.label = a ? "A" : "B";
    const Outcome checked = CheckTarget(reply);
    if (strcmp(checked.result, "ok") != 0) {
        // A stopped application may still have a terminal frame for its
        // existing clients. A rejected new session has no such binding.
        client = {};
        return checked;
    }
    if (!NewId(client.id)) {
        client = {};
        return {"failed", "session_id"};
    }
    *next = client;
    reply.describe = true;
    return {};
}

Outcome FieldResult(halo::Result result, bool nonfinite = false) noexcept {
    switch (result.status) {
        case halo::Status::Stale:
            return {"stale", "object"};
        case halo::Status::Denied:
            return {"denied", "field_read_only"};
        case halo::Status::Invalid:
            return {"invalid", nonfinite ? "nonfinite" : "out_of_range"};
        case halo::Status::Conflict:
            return {"conflict", "provider"};
        case halo::Status::Unavailable:
            return {"unavailable", "not_ready"};
        default:
            return {"failed", "provider"};
    }
}

Outcome Access(Reply& reply, halo::Token token, bool write, uint32_t bits) noexcept {
    const Target& target = *reply.client.target;
    if (write && !reply.client.controller) {
        return {"denied", "read_only"};
    }
    if (reply.field == 4) {
        return {"invalid", "retired_field"};
    }
    if (!reply.field || reply.field > 3) {
        return {"invalid", "undeclared_field"};
    }
    const unsigned mask = 1u << static_cast<unsigned>(reply.field);
    if (!(NOVA_SESSION_INSPECT_MASK & mask)) {
        return {"denied", "no_inspect"};
    }
    if (write && (!(NOVA_SESSION_WRITE_MASK & mask) || reply.field != 2)) {
        return {"denied", "field_read_only"};
    }
    if (token.owner != target.object.owner || token.slot != target.object.slot ||
        token.generation != target.object.generation) {
        return {"stale", "object"};
    }

    halo::Context& context = *target.context;
    halo::Inspection& view = reply.snapshot;
    const halo::Result before = halo::Inspect(context, token, view);
    if (before.status != halo::Status::Ok) {
        return FieldResult(before);
    }
    if (write) {
        // A live application may already have a staged update. Do not publish
        // or overwrite someone else's pending change along with this one.
        if (view.dirty) {
            return {"conflict", "dirty"};
        }
        float value = 0;
        memcpy(&value, &bits, sizeof(value));
        const halo::Result staged = halo::Write(context, token, reply.field, value, reply.client.controller);
        if (staged.status != halo::Status::Ok) {
            return FieldResult(staged, (bits & 0x7f800000U) == 0x7f800000U);
        }
        reply.stage = "inspect_pending";
        const halo::Result pending = halo::Inspect(context, token, view);
        if (pending.status != halo::Status::Ok) {
            return FieldResult(pending);
        }
        reply.stagedDirty = view.dirty;
        reply.stage = "commit";
        const halo::Result committed = target.api->commit(context, token);
        if (committed.status != halo::Status::Ok) {
            return FieldResult(committed);
        }
        reply.stage = "readback";
        const halo::Result inspected = halo::Inspect(context, token, view);
        if (inspected.status != halo::Status::Ok) {
            return FieldResult(inspected);
        }
        halo::Definition actual{};
        const halo::Result read = target.api->read(context, token, actual);
        if (read.status != halo::Status::Ok) {
            return FieldResult(read);
        }
        if (view.dirty || actual.opacity != value || view.value.opacity != actual.opacity) {
            return {"failed", "readback_mismatch"};
        }
    }
    reply.returnValue = true;
    return {};
}

struct Operation {
    const char* name;
    unsigned words;
    ControlOp control = ControlOp::Query;
};

constexpr Operation kOperations[] = {
    {"status", 9}, {"describe", 10}, {"read", 14}, {"write", 15}, {"disconnect", 9},
    {"pause", 9, ControlOp::Pause}, {"inject", 13, ControlOp::Inject}, {"step", 9, ControlOp::Step},
    {"resume", 9, ControlOp::Resume}, {"pump", 9, ControlOp::Pump},
};

bool ParseInjection(const char* const* args, ControlRequest& request) noexcept {
    uint64_t code = 0;
    if (!Decimal(args[0], kLastRequest, request.seq) || !request.seq ||
        !Decimal(args[1], kLastRequest, request.edge.generation) || !request.edge.generation ||
        !Decimal(args[3], 63, code)) {
        return false;
    }
    if (strcmp(args[2], "press") == 0) {
        request.edge.kind = InputKind::Press;
    } else if (strcmp(args[2], "release") == 0) {
        request.edge.kind = InputKind::Release;
    } else if (strcmp(args[2], "capture") == 0) {
        request.edge.kind = InputKind::Capture;
    } else if (strcmp(args[2], "uncapture") == 0) {
        request.edge.kind = InputKind::Uncapture;
    } else {
        return false;
    }
    request.edge.code = static_cast<uint32_t>(code);
    request.edge.injected = true;
    return true;
}

Outcome Control(Reply& reply, ControlRequest request) noexcept {
    Target& target = *reply.client.target;
    if (request.op != ControlOp::Query && !reply.client.controller) {
        return {"denied", "read_only"};
    }
    if (reply.inFrame && request.op != ControlOp::Query && request.op != ControlOp::Pause &&
        request.op != ControlOp::Pump && request.op != ControlOp::Detach) {
        return {"conflict", "in_frame"};
    }
    if (!target.control || !target.application || (!reply.ready && !reply.stopped)) {
        return target.registered ? Outcome{"unavailable", "not_ready"} : Outcome{"unsupported", "not_registered"};
    }
    ControlReply& state = reply.control;
    if (target.control(target.application, request, state) != Status::Ok) {
        return {"failed", "host"};
    }
    // Keep the session identity available for terminal status, but retire
    // every object borrowed from the application before its cleanup.
    if (strcmp(state.dev, "stopped") == 0) {
        target.context = nullptr;
        target.object = {};
        target.registered = false;
        reply.ready = false;
    }
    if (state.deliveryCount > kInputCapacity || state.pending > kInputCapacity ||
        (state.frame.closed && (state.frame.token.runtime != target.runtime || !state.frame.token.frameId))) {
        return {"failed", "host_report"};
    }
    for (uint64_t i = 0; i < state.deliveryCount; ++i) {
        const InputReceipt& receipt = state.deliveries[i].receipt;
        if (!receipt.serial || (receipt.frame.frameId && receipt.frame.runtime != target.runtime)) {
            return {"failed", "host_report"};
        }
    }
    if (state.frame.closed) {
        target.lastFrame = state.frame;
    }
    reply.hasControl = true;
    return {state.result, state.reason};
}

Outcome Detach(Client& client, Reply& reply) noexcept {
    Outcome result{};
    if (client.controller && client.target->control) {
        const Outcome checked = CheckTarget(reply);
        if (reply.ready && strcmp(checked.result, "ok") == 0) {
            result = Control(reply, {ControlOp::Detach, reply.request});
        }
    }
    client = {};
    return result;
}

Outcome Query(Channel& channel, const Command& command, Reply& reply) noexcept {
    const char* const* words = command.words;
    uint64_t runtime = 0;
    uint64_t generation = 0;
    if (command.count < 9 || !Decimal(words[2], kLastRequest, reply.request) || !reply.request ||
        !Decimal(words[3], UINT32_MAX, runtime) || !Decimal(words[4], UINT32_MAX, generation)) {
        return {"invalid", "syntax"};
    }
    const Operation* operation = nullptr;
    for (const Operation& item : kOperations) {
        if (strcmp(words[8], item.name) == 0) {
            reply.op = item.name;
            operation = &item;
            break;
        }
    }
    reply.stage = "validate";
    Client* client = nullptr;
    for (Client& candidate : channel.clients) {
        if (candidate.target && strcmp(words[1], candidate.id) == 0) {
            client = &candidate;
            break;
        }
    }
    if (!client) {
        return {"stale", "session"};
    }
    reply.client = *client;
    if (reply.request <= client->last) {
        return {"stale", "expired"};
    }
    client->last = reply.request;
    if (client->runtime.id != runtime || client->runtime.generation != generation) {
        return {"stale", "runtime"};
    }
    if (strcmp(words[5], kBuild) != 0) {
        return {"stale", "build"};
    }
    if (strcmp(words[6], "-") != 0 || strcmp(words[7], "-") != 0) {
        return {"stale", "catalog"};
    }
    if (!operation) {
        return {"invalid", "operation"};
    }
    if (command.count != operation->words) {
        return {"invalid", "syntax"};
    }
    reply.stage = reply.op;
    if (strcmp(reply.op, "disconnect") == 0) {
        return Detach(*client, reply);
    }
    const Outcome checked = CheckTarget(reply);
    if (strcmp(reply.op, "status") == 0) {
        if (reply.stopped || strcmp(checked.result, "ok") == 0) {
            reply.describe = true;
            if (client->target->control && (reply.ready || reply.stopped)) {
                return Control(reply, {ControlOp::Query, reply.request});
            }
            return {};
        }
    }
    if (strcmp(checked.result, "ok") != 0) {
        if (!reply.stopped) {
            *client = {};
        }
        return checked;
    }
    if (operation->control != ControlOp::Query) {
        ControlRequest request{operation->control, reply.request};
        if (request.op == ControlOp::Inject && !ParseInjection(words + 9, request)) {
            return {"invalid", "syntax"};
        }
        return Control(reply, request);
    }
    const bool write = strcmp(reply.op, "write") == 0;
    const bool describe = strcmp(reply.op, "describe") == 0;
    if (write && reply.inFrame) {
        return {"conflict", "in_frame"};
    }
    uint64_t guid = 0;
    if (!Hex(words[9], 16, guid)) {
        return {"invalid", "type"};
    }
    if (guid != halo::kTypeGuid) {
        return {"unsupported", "undeclared_type"};
    }
    reply.describe = describe;
    if (!client->target->registered) {
        return {"unsupported", "not_registered"};
    }
    if (!reply.ready) {
        return {"unavailable", "not_ready"};
    }
    if (describe) {
        return {};
    }
    uint64_t owner = 0;
    uint64_t slot = 0;
    uint64_t objectGeneration = 0;
    uint64_t bits = 0;
    if (!Decimal(words[10], UINT64_MAX, owner) || !Decimal(words[11], UINT32_MAX, slot) ||
        !Decimal(words[12], UINT32_MAX, objectGeneration) || !Decimal(words[13], UINT64_MAX, reply.field) ||
        (write && !Hex(words[14], 8, bits))) {
        return {"invalid", "syntax"};
    }
    const halo::Token token{owner, static_cast<uint32_t>(slot), static_cast<uint32_t>(objectGeneration)};
    return Access(reply, token, write, static_cast<uint32_t>(bits));
}

} // namespace

int RunLocal(Target& a, Target& b, bool allowWrite) noexcept {
    if (!LocalPipes() || a.runtime == b.runtime) {
        return 2;
    }
    Channel channel{a, b, allowWrite};
    int result = 0;
    for (;;) {
        Command command{};
        const Line line = ReadLine(command);
        if (line == Line::End) {
            result = ferror(stdin) ? 3 : 0;
            break;
        }
        Reply reply{};
        Outcome status{"invalid", "syntax"};
        if (line == Line::Complete) {
            if (strcmp(command.words[0], "HELLO") == 0) {
                status = Hello(channel, command, reply);
            } else if (strcmp(command.words[0], "Q") == 0) {
                status = Query(channel, command, reply);
            }
        }
        if (!Send(reply, status)) {
            result = 4;
            break;
        }
    }
    // A dropped pipe has no recipient for the final cancellation receipt.
    // Still run the same host cleanup as an explicit controller disconnect.
    for (Client& client : channel.clients) {
        if (client.target && client.controller) {
            Reply reply{};
            reply.client = client;
            const Outcome ended = Detach(client, reply);
            if (!result && strcmp(ended.result, "ok") != 0) {
                result = 5;
            }
        }
    }
    return result;
}

} // namespace nova::dev_session
