#include "snapshot.hpp"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace nova {
namespace {
constexpr uint32_t kJsonBytesPerSlot = 1024;
struct Parsed {
    SnapshotRow row;
    uint32_t idOffset = 0;
    uint32_t parentOffset = 0;
    uint32_t targetOffset = 0;
};
struct Document {
    explicit Document(AllocatorContext alloc) : entries(alloc), uuidBuckets(alloc) {}
    Array<Parsed> entries;
    Array<uint32_t> uuidBuckets;
    unsigned count = 0;
};
constexpr uint32_t kEmptyDocBucket = UINT32_MAX;
uint32_t ComputeDocBucketCount(uint32_t capacity) noexcept {
    uint32_t buckets = 8u;
    const uint32_t target = capacity <= (UINT32_MAX / 2u) ? (capacity * 2u) : UINT32_MAX;
    while (buckets < target && buckets < (1u << 30)) {
        buckets <<= 1u;
    }
    return buckets;
}
bool ValidateJsonUtf8NoNul(StringView json, uint32_t& errorPos) noexcept {
    const auto* data = reinterpret_cast<const uint8_t*>(json.Data());
    const size_t size = json.Size();
    if (size != 0u && data == nullptr) {
        errorPos = 0u;
        return false;
    }
    size_t offset = 0u;
    while (offset < size) {
        if (data[offset] == 0u) {
            errorPos = offset > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(offset);
            return false;
        }
        const Utf8Decoded decoded = DecodeUtf8(data, size, offset);
        if (decoded.error != Utf8Error::Ok) {
            errorPos = offset > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(offset);
            return false;
        }
        offset += decoded.byteLength;
    }
    return true;
}
// Non-recursive schema-1 parser (fixed max structural nesting depth 4: root -> entities -> entity -> local).
class Reader {
public:
    explicit Reader(StringView source) : m_source(source) {}
    Result<void> Parse(Document& doc) {
        if (m_source.Size() > UINT32_MAX) {
            return Bad();
        }
        if (!Eat("{") || !Eat("\"schema\"") || !Eat(":")) {
            return Bad();
        }
        Eat("");
        const uint32_t schemaOffset = m_pos;
        int32_t schema = 0;
        if (!Integer(schema)) {
            return Bad();
        }
        if (schema != scene::kSnapshotSchemaVersion) {
            return scene::Fail(ErrorCode::VersionMismatch, "schema", schemaOffset);
        }
        if (!Eat(",") || !Eat("\"entities\"") || !Eat(":") || !Eat("[")) {
            return Bad();
        }
        if (!Eat("]")) {
            do {
                Eat("");
                if (Peek() != '{') {
                    return Bad();
                }
                if (doc.count == doc.entries.Size()) {
                    return scene::Fail(ErrorCode::OutOfCapacity, "entities", m_pos);
                }
                Parsed& item = doc.entries.Data()[doc.count];
                SnapshotRow& row = item.row;
                if (!Eat("{") || !Eat("\"uuid\"") || !Eat(":") || !Uuid(row.id, item.idOffset, false)) {
                    return Bad();
                }
                const uint32_t mask = static_cast<uint32_t>(doc.uuidBuckets.Size() - 1u);
                uint32_t bucket = static_cast<uint32_t>(HashKey(row.id)) & mask;
                while (doc.uuidBuckets.Data()[bucket] != kEmptyDocBucket) {
                    const uint32_t existing = doc.uuidBuckets.Data()[bucket];
                    if (doc.entries.Data()[existing].row.id == row.id) {
                        return scene::Fail(ErrorCode::DuplicateKey, "uuid", item.idOffset);
                    }
                    bucket = (bucket + 1u) & mask;
                }
                doc.uuidBuckets.Data()[bucket] = doc.count;
                if (!Eat(",") || !Eat("\"parent\"") || !Eat(":") || !Uuid(row.parent, item.parentOffset, true) ||
                    !Eat(",") || !Eat("\"target\"") || !Eat(":") || !Uuid(row.data.target, item.targetOffset, true) ||
                    !Eat(",") || !Eat("\"score\"") || !Eat(":") || !Integer(row.data.score) || !Eat(",") ||
                    !Eat("\"local\"") || !Eat(":") || !Eat("[")) {
                    return Bad();
                }
                float parts[6]{};
                for (unsigned i = 0; i < 6; ++i) {
                    if ((i && !Eat(",")) || !Number(parts[i])) {
                        return Bad();
                    }
                }
                row.local = {parts[0], parts[1], parts[2], parts[3], parts[4], parts[5]};
                if (!Eat("]") || !Eat("}")) {
                    return Bad();
                }
                ++doc.count;
            } while (Eat(","));
            if (!Eat("]")) {
                return Bad();
            }
        }
        if (!Eat("}") || !Eat("")) {
            return Bad();
        }
        if (m_pos != m_source.Size()) {
            return Bad();
        }
        return {};
    }

private:
    Error Bad() const {
        return scene::Fail(ErrorCode::InvalidEncoding, "scene JSON", m_pos);
    }
    char Peek() const {
        return m_pos < m_source.Size() ? m_source[m_pos] : 0;
    }
    bool Eat(StringView token) {
        while (Peek() == ' ' || Peek() == '\n' || Peek() == '\r' || Peek() == '\t') {
            ++m_pos;
        }
        if (m_source.Substr(m_pos, token.Size()) != token) {
            return false;
        }
        m_pos += static_cast<uint32_t>(token.Size());
        return true;
    }
    bool Uuid(EntityUUID& out, uint32_t& offset, bool nullable) {
        out = {};
        if (nullable && Eat("null")) {
            return true;
        }
        if (!Eat("\"")) {
            return false;
        }
        offset = m_pos - 1;
        unsigned digits = 0;
        for (unsigned i = 0; i < 36; ++i) {
            const char c = Peek();
            if (i == 8 || i == 13 || i == 18 || i == 23) {
                if (c != '-') {
                    return false;
                }
            } else {
                unsigned value = 0;
                if (c >= '0' && c <= '9') {
                    value = c - '0';
                } else if (c >= 'a' && c <= 'f') {
                    value = c - 'a' + 10;
                } else if (c >= 'A' && c <= 'F') {
                    value = c - 'A' + 10;
                } else {
                    return false;
                }
                uint64_t& part = digits++ < 16 ? out.high : out.low;
                part = part * 16 + value;
            }
            ++m_pos;
        }
        if (!out.Valid() || Peek() != '"') {
            return false;
        }
        ++m_pos;
        return true;
    }
    bool Digit() const {
        return Peek() >= '0' && Peek() <= '9';
    }
    bool Whole() {
        if (Peek() == '-') {
            ++m_pos;
        }
        if (!Digit()) {
            return false;
        }
        if (Peek() == '0') {
            ++m_pos;
            return !Digit();
        }
        while (Digit()) {
            ++m_pos;
        }
        return true;
    }
    bool Integer(int32_t& out) {
        Eat("");
        const unsigned start = m_pos;
        if (!Whole() || m_pos - start > 11) {
            return false;
        }
        int64_t value = 0;
        const bool negative = m_source[start] == '-';
        for (unsigned i = start + negative; i < m_pos; ++i) {
            value = value * 10 + m_source[i] - '0';
        }
        if (negative) {
            value = -value;
        }
        if (value < INT32_MIN || value > INT32_MAX) {
            return false;
        }
        out = static_cast<int32_t>(value);
        return true;
    }
    bool Number(float& out) {
        Eat("");
        const unsigned start = m_pos;
        if (!Whole()) {
            return false;
        }
        if (Peek() == '.') {
            ++m_pos;
            if (!Digit()) {
                return false;
            }
            while (Digit()) {
                ++m_pos;
            }
        }
        if (Peek() == 'e' || Peek() == 'E') {
            ++m_pos;
            if (Peek() == '+' || Peek() == '-') {
                ++m_pos;
            }
            if (!Digit()) {
                return false;
            }
            while (Digit()) {
                ++m_pos;
            }
        }
        char text[64]{};
        if (m_pos - start >= sizeof(text)) {
            return false;
        }
        memcpy(text, m_source.Data() + start, m_pos - start);
        char* end = nullptr;
        out = strtof(text, &end);
        if (end != text + (m_pos - start) || !isfinite(out)) {
            return false;
        }
        if (out == 0.0f) {
            out = 0.0f;
        }
        return true;
    }
    StringView m_source;
    uint32_t m_pos = 0;
};
bool WriteId(String& json, EntityUUID id) {
    if (!id.Valid()) {
        return json.TryAppend("null");
    }
    constexpr char kHex[] = "0123456789abcdef";
    char encoded[39]{};
    encoded[0] = '"';
    encoded[37] = '"';
    unsigned digit = 0;
    for (unsigned i = 0; i < 36; ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            encoded[i + 1] = '-';
            continue;
        }
        const uint64_t part = digit < 16 ? id.high : id.low;
        encoded[i + 1] = kHex[(part >> (4 * (15 - digit % 16))) & 15];
        ++digit;
    }
    return json.TryAppend(encoded);
}
double Normal(float x) {
    return x == 0 ? 0.0 : x;
}
} // namespace
Result<String> scene::Encode(const SceneWorld& world, AllocatorContext allocator) {
    Result<SnapshotReader> reader = world.ReadSnapshot();
    if (!reader) {
        return reader.GetError();
    }
    const Span<const SnapshotRow> rows = reader.Value().Rows();
    String json(allocator);
    const Error oom = scene::Fail(ErrorCode::OutOfMemory, "json");
    if (!json.TryAppend("{\"schema\":1,\"entities\":[")) {
        return oom;
    }
    static_assert(sizeof(int) >= sizeof(int32_t));
    for (unsigned i = 0; i < rows.Size(); ++i) {
        const SnapshotRow& row = rows[i];
        const Transform2D& m = row.local;
        if (!row.id.Valid()) {
            return scene::Fail(ErrorCode::InvalidEncoding, "uuid", i);
        }
        if (!Hierarchy::Finite(m)) {
            return scene::Fail(ErrorCode::InvalidEncoding, "transform", i);
        }
        if (row.parent.Valid() && !world.Resolve(row.parent).IsValid()) {
            return scene::Fail(ErrorCode::MissingDependency, "parent", i);
        }
        if (row.data.target.Valid() && !world.Resolve(row.data.target).IsValid()) {
            return scene::Fail(ErrorCode::MissingDependency, "target", i);
        }
        char text[256]{};
        const int size = snprintf(text, sizeof(text), ",\"score\":%d,\"local\":[%.9g,%.9g,%.9g,%.9g,%.9g,%.9g]}",
                                  static_cast<int>(row.data.score), Normal(m.m00), Normal(m.m01), Normal(m.m02),
                                  Normal(m.m10), Normal(m.m11), Normal(m.m12));
        if (size < 0 || static_cast<size_t>(size) >= sizeof(text)) {
            return scene::Fail(ErrorCode::Overflow, "transform");
        }
        if ((i && !json.TryAppend(",")) || !json.TryAppend("{\"uuid\":") || !WriteId(json, row.id) ||
            !json.TryAppend(",\"parent\":") || !WriteId(json, row.parent) || !json.TryAppend(",\"target\":") ||
            !WriteId(json, row.data.target) || !json.TryAppend(text)) {
            return oom;
        }
    }
    if (!json.TryAppend("]}")) {
        return oom;
    }
    return json;
}
Result<WorldKey> WorldManager::Restore(WorldKey current, StringView json) {
    Slot* slot = Match(current);
    if (!slot) {
        return scene::Fail(ErrorCode::InvalidHandle, "world");
    }
    if (!slot->instance->CanRetire()) {
        return scene::Fail(ErrorCode::InvalidState, "restore barrier");
    }
    const uint32_t capacity = slot->instance->Entities().Capacity();
    if (!capacity || capacity > kWorldEntityCapacityLimit) {
        return scene::Fail(ErrorCode::InvalidState, "world capacity");
    }
    const uint32_t jsonSlots = capacity > kMaxEntities ? capacity : kMaxEntities;
    size_t maxJsonBytes = 0;
    if (!CheckByteSize(jsonSlots, kJsonBytesPerSlot, maxJsonBytes) || maxJsonBytes > UINT32_MAX) {
        return scene::Fail(ErrorCode::Overflow, "json");
    }
    if (json.Size() > maxJsonBytes) {
        return scene::Fail(ErrorCode::OutOfCapacity, "json");
    }
    if (json.IsEmpty()) {
        return scene::Fail(ErrorCode::InvalidEncoding, "scene JSON", 0u);
    }
    uint32_t utf8ErrorPos = 0u;
    if (!ValidateJsonUtf8NoNul(json, utf8ErrorPos)) {
        return scene::Fail(ErrorCode::InvalidEncoding, "scene JSON", utf8ErrorPos);
    }
    const WorldKey next = PackWorld(static_cast<uint16_t>(current & 0xffff), slot->generation + 1);
    if (!next) {
        return scene::Fail(ErrorCode::Overflow, "world generation");
    }
    Unique<Document> doc = MakeUnique<Document>(m_allocator, m_allocator);
    if (!doc || !scene::PrepareColumn(doc->entries, capacity) ||
        !scene::PrepareColumn(doc->uuidBuckets, ComputeDocBucketCount(capacity), kEmptyDocBucket)) {
        return scene::Fail(ErrorCode::OutOfMemory, "document");
    }
    Result<void> parsed = Reader(json).Parse(*doc);
    if (!parsed) {
        return parsed.GetError();
    }
    Unique<SceneWorld> candidate = MakeUnique<SceneWorld>(m_allocator, next, m_allocator, capacity);
    if (!candidate) {
        return scene::Fail(ErrorCode::OutOfMemory, "candidate");
    }
    Result<void> init = candidate->Initialize();
    if (!init) {
        return init.GetError();
    }
    for (unsigned i = 0; i < doc->count; ++i) {
        const SnapshotRow& row = doc->entries.Data()[i].row;
        Result<EntityHandle> created = candidate->Spawn(row.id, row.data, row.local);
        if (!created) {
            return created.GetError();
        }
    }
    for (unsigned i = 0; i < doc->count; ++i) {
        const Parsed& item = doc->entries.Data()[i];
        const SnapshotRow& row = item.row;
        const EntityHandle parent = candidate->Resolve(row.parent);
        if (row.parent.Valid() && !parent.IsValid()) {
            return scene::Fail(ErrorCode::MissingDependency, "parent", item.parentOffset);
        }
        if (row.data.target.Valid() && !candidate->Resolve(row.data.target).IsValid()) {
            return scene::Fail(ErrorCode::MissingDependency, "target", item.targetOffset);
        }
        Result<void> status = candidate->SetParent(candidate->Resolve(row.id), parent);
        if (!status) {
            return scene::Fail(status.Code(), "parent", item.parentOffset);
        }
    }
    Result<unsigned> refreshed = candidate->Refresh();
    if (!refreshed) {
        return refreshed.GetError();
    }
    Unique<SceneWorld> old = std::move(slot->instance);
    ++slot->generation;
    slot->pending = {};
    slot->ClearWorldTickets();
    slot->instance = std::move(candidate);
    return next;
}
} // namespace nova
