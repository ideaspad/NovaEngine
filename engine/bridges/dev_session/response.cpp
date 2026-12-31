#include "trace_internal.hpp"

#include <math.h>
#include <stdio.h>
#include <string.h>

namespace nova::trace::detail {
namespace {
constexpr char kHex[] = "0123456789abcdef";

// One pass counts, the next writes to the caller's buffer. In particular, the
// count pass skips pixel data and never allocates a second copy of the image.
struct Json {
    char* data;
    uint32_t limit;
    uint32_t size = 0;
    Status status = Status::Ok;
    bool comma = false;

    char* Reserve(uint64_t count) noexcept {
        if (status != Status::Ok) {
            return nullptr;
        }
        if (count > limit - size) {
            status = Status::Capacity;
            return nullptr;
        }
        char* begin = data ? data + size : nullptr;
        size += static_cast<uint32_t>(count);
        return begin;
    }

    void Emit(const char* bytes, size_t count) noexcept {
        if (char* out = Reserve(count)) {
            memcpy(out, bytes, count);
        }
    }

    void Put(char c) noexcept {
        if (char* out = Reserve(1)) {
            *out = c;
        }
    }

    // A null name denotes an array member or the root. Closing a container
    // always completes a value, so the parent requires a comma thereafter.
    void Prefix(const char* name) noexcept {
        if (comma) {
            Put(',');
        }
        if (name) {
            Put('"');
            Emit(name, strlen(name));
            Emit("\":", 2);
        }
        comma = true;
    }

    void Begin(const char* name = nullptr, char open = '{') noexcept {
        Prefix(name);
        Put(open);
        comma = false;
    }

    void End(char close = '}') noexcept {
        Put(close);
        comma = true;
    }

    void Null(const char* name) noexcept {
        Prefix(name);
        Emit("null", 4);
    }

    void Bool(const char* name, bool value) noexcept {
        Prefix(name);
        Emit(value ? "true" : "false", value ? 4 : 5);
    }

    // Only protocol names are strings here. No request text is echoed.
    void Word(const char* name, const char* value) noexcept {
        if (!value || !*value) {
            status = Status::Invalid;
            return;
        }
        Prefix(name);
        Put('"');
        while (status == Status::Ok && *value) {
            const char c = *value++;
            if (c != '_' && (c < 'a' || c > 'z')) {
                status = Status::Invalid;
                return;
            }
            Put(c);
        }
        Put('"');
    }

    template <class T, size_t N> void Choice(const char* name, T value, const char* const (&options)[N]) noexcept {
        const uint32_t index = static_cast<uint32_t>(value);
        Word(name, index < N ? options[index] : nullptr);
    }

    void Decimal(uint64_t value) noexcept {
        char digits[20];
        size_t i = sizeof(digits);
        do {
            digits[--i] = static_cast<char>('0' + value % 10);
            value /= 10;
        } while (value);
        Emit(digits + i, sizeof(digits) - i);
    }

    void Id(const char* name, uint64_t value) noexcept {
        Prefix(name);
        Put('"');
        Decimal(value);
        Put('"');
    }

    void Number(const char* name, int64_t value) noexcept {
        Prefix(name);
        if (value < 0) {
            Put('-');
        }
        const uint64_t bits = static_cast<uint64_t>(value);
        Decimal(value < 0 ? 0 - bits : bits);
    }

    void Float(const char* name, float value) noexcept {
        char digits[32];
        const int count = snprintf(digits, sizeof(digits), "%.9g", static_cast<double>(value));
        if (!isfinite(value) || count <= 0 || static_cast<size_t>(count) >= sizeof(digits)) {
            status = Status::Invalid;
            return;
        }
        // The host may have selected a decimal comma. Only emit JSON numerals.
        for (int i = 0; i < count; ++i) {
            if (digits[i] == ',') {
                digits[i] = '.';
            }
            if (!strchr("0123456789.e+-", digits[i])) {
                status = Status::Invalid;
                return;
            }
        }
        Prefix(name);
        Emit(digits, static_cast<size_t>(count));
    }

    void Guid(const char* name, uint64_t value) noexcept {
        Prefix(name);
        Put('"');
        if (char* out = Reserve(16)) {
            for (uint32_t i = 16; i; --i) {
                out[i - 1] = kHex[value & 15];
                value >>= 4;
            }
        }
        Put('"');
    }

    void Hex(const char* name, const uint8_t* bytes, uint64_t count) noexcept {
        Prefix(name);
        Put('"');
        if (count > kReplyBytes / 2) {
            status = Status::Capacity;
            return;
        }
        if (char* out = Reserve(count * 2)) {
            for (uint32_t i = 0; i < count; ++i) {
                *out++ = kHex[bytes[i] >> 4];
                *out++ = kHex[bytes[i] & 15];
            }
        }
        Put('"');
    }
};

void Version(Json& j, const resources::Digest& build, const resources::Digest& revision, uint64_t mount,
             const resources::Digest& delivery, const resources::Digest& map, resources::Target platform) noexcept {
    constexpr const char* kPlatforms[] = {nullptr, "windows", "web", "android", "ios"};
    j.Hex("buildId", build.bytes, sizeof(build.bytes));
    j.Hex("contentRevision", revision.bytes, sizeof(revision.bytes));
    j.Id("mount", mount);
    j.Hex("delivery", delivery.bytes, sizeof(delivery.bytes));
    j.Hex("sourceMap", map.bytes, sizeof(map.bytes));
    j.Choice("platform", platform, kPlatforms);
}

void Submission(Json& j, const Frame& frame) noexcept {
    constexpr const char* kReadbacks[] = {"not_requested", "ready", "pending", "failed", "lost", "timeout"};
    const Key& k = frame.key;
    j.Begin();
    Version(j, k.buildId, k.revision, k.mount, k.delivery, k.sourceMap, frame.platform);
    j.Id("frame", k.frame.frameId);
    j.Id("submission", k.submission);
    j.Id("target", k.target);
    j.Id("targetGeneration", k.targetGeneration);
    j.Id("device", k.token.device);
    j.Id("epoch", k.token.epoch);
    j.Id("value", k.token.value);
    j.Number("width", frame.width);
    j.Number("height", frame.height);
    j.Number("records", frame.records);
    j.Bool("presented", frame.present == Status::Ok);
    j.Choice("readback", frame.readback, kReadbacks);
    j.End();
}

void Input(Json& j, const Delivery& input) noexcept {
    constexpr const char* kKinds[] = {"press", "release"};
    constexpr const char* kResults[] = {"cancelled", "ui", "game", "ignored"};
    j.Begin();
    j.Id("session", input.session);
    j.Id("seq", input.seq);
    j.Id("serial", input.receipt.serial);
    j.Id("frame", input.receipt.frame.frameId);
    if (input.session) {
        j.Id("focus", input.edge.generation);
        j.Choice("kind", input.edge.kind, kKinds);
        j.Number("code", input.edge.code);
    } else {
        j.Null("focus");
        j.Null("kind");
        j.Null("code");
    }
    if (input.queued) {
        j.Word("result", "queued");
    } else {
        j.Choice("result", input.receipt.result, kResults);
    }
    j.End();
}

void Change(Json& j, const resources::Revision& revision) noexcept {
    constexpr const char* kPhases[] = {"none",      "directory", "startup",   "on_demand", "ready",
                                       "published", "rejected",  "cancelled", "uploading"};
    j.Begin("change");
    j.Choice("phase", revision.phase, kPhases);
    j.Id("base", revision.ticket.base);
    j.Id("serial", revision.ticket.serial);
    j.Id("before", revision.before.mount);
    j.Id("after", revision.after.mount);
    j.Id("effective", revision.effective.frameId);
    j.Number("status", static_cast<uint32_t>(revision.result.status));
    j.Number("fault", static_cast<uint32_t>(revision.result.fault));
    j.Id("payload", revision.payload);
    j.Number("bindings", revision.bindings);
    j.Number("placeholders", revision.placeholders);
    j.End();
}

void Origin(Json& j, const Record& row) noexcept {
    if (row.root || row.asset || row.node || row.siteCount) {
        j.Begin("origin");
        j.Guid("root", row.root);
        j.Guid("asset", row.asset);
        j.Id("node", row.node);
        j.Begin("sites", '[');
        for (uint32_t i = 0; i < row.siteCount; ++i) {
            j.Id(nullptr, row.sites[i]);
        }
        j.End(']');
        j.End();
    } else {
        j.Null("origin");
    }
    const world::ComponentRef& c = row.note.component;
    if (c.type) {
        j.Begin("component");
        j.Guid("type", c.type);
        j.Id("store", c.entity.world.store);
        j.Number("world", c.entity.world.slot);
        j.Number("worldGeneration", c.entity.world.generation);
        j.Number("entity", c.entity.slot);
        j.Number("entityGeneration", c.entity.generation);
        j.Number("slot", c.slot);
        j.Number("generation", c.generation);
        j.End();
    } else {
        j.Null("component");
    }
}

void Draw(Json& j, const Record& row) noexcept {
    constexpr const char* kKinds[] = {"scene", "direct", "ui"};
    constexpr const char* kSources[] = {"unknown", "image", "component", "attached"};
    constexpr const char* kModes[] = {"painter", "transparent_depth"};
    const Note& n = row.note;
    j.Begin();
    j.Number("index", row.index);
    j.Choice("kind", n.kind, kKinds);
    j.Choice("source", n.source, kSources);
    j.Number("view", n.view);
    j.Number("span", n.span);
    j.Number("item", n.item);
    j.Number("pass", row.pass);
    j.Id("viewport", row.viewport);
    j.Id("order", row.order);
    j.Id("field", n.field);
    j.Id("opacityField", n.opacityField);
    j.Id("localId", row.localId);
    j.Id("tag", n.tag);
    if (n.batch.serial) {
        j.Id("batch", n.batch.serial);
    } else {
        j.Null("batch");
    }
    j.Begin("texture");
    j.Guid("guid", row.texture.guid);
    if (row.texture.hasLocalId) {
        j.Id("localId", row.texture.localId);
    } else {
        j.Null("localId");
    }
    j.Number("variant", row.texture.variant);
    j.End();
    Origin(j, row);
    j.Begin("clip");
    j.Number("x", row.clip.x);
    j.Number("y", row.clip.y);
    j.Number("width", row.clip.width);
    j.Number("height", row.clip.height);
    j.End();
    const world::Matrix& m = row.transform;
    const float matrix[] = {m.m00, m.m01, m.m02, m.m10, m.m11, m.m12};
    j.Begin("transform", '[');
    for (float element : matrix) {
        j.Float(nullptr, element);
    }
    j.End(']');
    j.Begin("group");
    j.Id("canvas", row.group.canvas);
    j.Number("canvasOrder", row.group.canvasOrder);
    j.Id("canvasCreation", row.group.canvasCreation);
    j.Number("sortingLayer", row.group.sortingLayer);
    j.Number("zIndex", row.group.zIndex);
    j.Number("groupOrder", row.group.groupOrder);
    j.Choice("mode", row.group.mode, kModes);
    j.End();
    j.Number("rgba", row.rgba);
    j.Float("opacity", row.opacity);
    j.Float("depth", row.depth);
    j.End();
}

void Response(Json& j, const Reply& reply, const Properties* properties, const ImagePart& part) noexcept {
    constexpr const char* kStates[] = {"running", "paused", "stopping", "stopped"};
    const Snapshot& s = reply.snapshot;
    const resources::MountInfo& current = s.current;
    j.Begin();
    j.Number("protocol", kProtocol);
    j.Word("result", reply.result);
    j.Word("reason", reply.reason);
    j.Guid("run", reply.run);
    j.Id("session", reply.session);
    j.Id("seq", reply.seq);
    j.Number("id", reply.runtime.id);
    j.Number("generation", reply.runtime.generation);
    j.Word("role", reply.control ? "control" : "read");
    if (current.version.mount) {
        j.Begin("current");
        Version(j, current.buildId, current.version.revision, current.version.mount, current.delivery,
                current.sourceMap, current.target);
        j.End();
    } else {
        j.Null("current");
    }
    j.Choice("state", s.state, kStates);
    j.Id("games", s.games);
    j.Id("lastFrame", s.last.frameId);
    j.Id("focus", s.input.generation);
    j.Bool("focused", s.input.focused);
    j.Bool("suspended", s.input.suspended);
    j.Id("pressed", s.input.pressed);
    j.Id("captured", s.input.captured);
    j.Begin("input", '[');
    for (uint32_t i = 0; i < reply.inputCount; ++i) {
        Input(j, reply.input[i]);
    }
    j.End(']');
    j.Begin("report");
    j.Id("frame", reply.report.token.frameId);
    j.Bool("entered", reply.report.entered);
    j.Bool("closed", reply.report.closed);
    j.Bool("submitted", reply.report.submitted);
    j.Number("firstError", static_cast<uint32_t>(reply.report.firstError));
    j.End();
    if (reply.elapsedNs) {
        j.Id("elapsedNs", reply.elapsedNs);
    } else {
        j.Null("elapsedNs");
    }
    Change(j, s.change);
    j.Begin("frames", '[');
    for (uint32_t i = 0; i < reply.frameCount; ++i) {
        Submission(j, reply.frames[i]);
    }
    j.End(']');
    j.Begin("records", '[');
    for (uint32_t i = 0; i < reply.page.count; ++i) {
        Draw(j, reply.view.rows[reply.page.indices[i]]);
    }
    j.End(']');
    j.Number("next", reply.page.next);
    j.Bool("truncated", reply.page.truncated);
    if (reply.image && part.count) {
        j.Number("first", part.first);
        j.Number("count", part.count);
        j.Hex("rgba", reply.view.pixels + uint64_t{part.first} * 4, part.count * 4);
    } else if (reply.image) {
        j.Hex("rgba", reply.view.pixels, reply.view.bytes);
    } else {
        j.Null("rgba");
    }
    if (properties && properties->count) {
        j.Begin("project");
        for (uint32_t i = 0; i < properties->count; ++i) {
            const Property& row = properties->rows[i];
            j.Id(row.name, row.value);
        }
        j.End();
    }
    j.End();
}

bool ValidName(const char* name) noexcept {
    if (!name) {
        return false;
    }
    // Prefix writes keys verbatim. Require a terminator within 32 bytes.
    for (uint32_t i = 0; i < 32; ++i) {
        const char c = name[i];
        if (!c) {
            return i != 0;
        }
        const bool letter = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        const bool suffix = c == '_' || (c >= '0' && c <= '9');
        if (!letter && (!i || !suffix)) {
            return false;
        }
    }
    return false;
}

bool ValidProperties(const Properties& properties) noexcept {
    if (properties.count > kMaxProperties) {
        return false;
    }
    for (uint32_t i = 0; i < properties.count; ++i) {
        const char* name = properties.rows[i].name;
        if (!ValidName(name)) {
            return false;
        }
        for (uint32_t j = 0; j < i; ++j) {
            if (strcmp(name, properties.rows[j].name) == 0) {
                return false;
            }
        }
    }
    return true;
}

Status Check(const Reply& reply, const ImagePart& part) noexcept {
    const View& view = reply.view;
    if (reply.inputCount > kInputCapacity || reply.frameCount > 2 || reply.page.count > kMaxPage) {
        return Status::Invalid;
    }
    if (reply.image || reply.page.count) {
        const Frame& frame = reply.frames[0];
        if (reply.frameCount != 1 || frame.key != view.frame.key || frame.platform != view.frame.platform ||
            frame.width != view.frame.width || frame.height != view.frame.height ||
            frame.records != view.frame.records || frame.present != view.frame.present ||
            frame.readback != view.frame.readback) {
            return Status::Invalid;
        }
    }
    for (uint32_t i = 0; i < reply.page.count; ++i) {
        const uint32_t index = reply.page.indices[i];
        if (!view.rows || index >= view.frame.records || view.rows[index].siteCount > kMaxSites) {
            return Status::Invalid;
        }
    }
    if (reply.image) {
        if (!part.count && view.bytes > kReplyBytes / 2) {
            return Status::Capacity;
        }
        const uint64_t pixels = uint64_t{view.frame.width} * view.frame.height;
        if (reply.page.count || view.frame.readback != Readback::Ready || !view.pixels || !pixels || view.bytes % 4 ||
            pixels != view.bytes / 4 || part.count > kImagePartPixels || uint64_t{part.first} + part.count > pixels) {
            return Status::Invalid;
        }
    }
    return Status::Ok;
}
} // namespace

Status Format(const Reply& reply, char* out, uint32_t capacity, uint32_t& used, const Properties* properties,
              ImagePart* part) noexcept {
    used = 0;
    if (!out) {
        return Status::Invalid;
    }
    if (!capacity) {
        return Status::Capacity;
    }
    const ImagePart range = part ? *part : ImagePart{};
    const Status valid = Check(reply, range);
    if (valid != Status::Ok) {
        return valid;
    }
    if (properties && !ValidProperties(*properties)) {
        return Status::Invalid;
    }
    // Caller keeps the reply, history and property names stable throughout both passes.
    Json measure{nullptr, capacity > kReplyBytes ? kReplyBytes : capacity - 1};
    Response(measure, reply, properties, range);
    if (measure.status != Status::Ok) {
        return measure.status;
    }
    Json write{out, measure.size};
    Response(write, reply, properties, range);
    if (write.status != Status::Ok || write.size != measure.size) {
        out[0] = '\0';
        return Status::Failed;
    }
    out[write.size] = '\0';
    used = write.size;
    return Status::Ok;
}
} // namespace nova::trace::detail
