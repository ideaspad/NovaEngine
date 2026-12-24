#include "snapshot.hpp"
#include <string.h>
namespace nova::scene {
namespace {
// All wire values are little endian. No native padding, object addresses or size_t.
struct Writer {
    explicit Writer(AllocatorContext allocator) : bytes(allocator) {}
    Bytes bytes;
    bool ok = true;
    void Write(uint64_t value, unsigned width = 8) {
        for (unsigned i = 0; i < width && ok; ++i) {
            ok = bytes.TryPushBack(static_cast<uint8_t>(value));
            value >>= 8;
        }
    }
    void Value(Field field, uint64_t value, unsigned index = 0) {
        Write(static_cast<uint8_t>(field), 1);
        Write(index, 2);
        Write(value);
    }
    // An even index denotes the high half, an odd one the low half.
    void Id(Field field, EntityUUID id, unsigned index) {
        Value(field, id.high, index * 2);
        Value(field, id.low, index * 2 + 1);
    }
    Result<Bytes> Finish() {
        if (!ok) {
            return Fail(ErrorCode::OutOfMemory, "wire bytes");
        }
        return std::move(bytes);
    }
};
struct Reader {
    Span<const uint8_t> bytes;
    size_t pos = 0;
    size_t Remaining() const noexcept {
        return pos <= bytes.Size() ? (bytes.Size() - pos) : 0u;
    }
    bool Read(uint64_t& out, unsigned width = 8) noexcept {
        if (!width || width > 8u || width > Remaining()) {
            return false;
        }
        uint64_t value = 0;
        for (unsigned i = 0; i < width; ++i) {
            value |= uint64_t{bytes[pos++]} << (i * 8u);
        }
        out = value;
        return true;
    }
    bool U32(uint32_t& out) noexcept {
        uint64_t value = 0;
        if (!Read(value, 4u)) {
            return false;
        }
        out = static_cast<uint32_t>(value);
        return true;
    }
    bool U64(uint64_t& out) noexcept {
        return Read(out, 8u);
    }
};
uint32_t Bits(float x) {
    static_assert(sizeof(float) == 4);
    uint32_t bits = 0;
    if (x != 0) {
        memcpy(&bits, &x, 4);
    }
    return bits;
}
bool IsCanonicalFloatValue(uint64_t value) noexcept {
    if (value > UINT32_MAX) {
        return false;
    }
    const uint32_t bits = static_cast<uint32_t>(value);
    // Reject NaN/Inf (exponent 0xFF) and non-canonical -0.0f.
    if ((bits & 0x7F800000u) == 0x7F800000u || bits == 0x80000000u) {
        return false;
    }
    return true;
}
uint64_t ReadU64At(Span<const uint8_t> bytes, size_t offset) noexcept {
    uint64_t value = 0;
    for (unsigned i = 0; i < 8u; ++i) {
        value |= uint64_t{bytes[offset + i]} << (i * 8u);
    }
    return value;
}
constexpr size_t kCanonicalEntityStride = 13u * kCanonicalRecordBytes;
EntityUUID CanonicalEntityIdAt(Span<const uint8_t> bytes, size_t tableStart, uint32_t idx) noexcept {
    const size_t base = tableStart + static_cast<size_t>(idx) * kCanonicalEntityStride;
    return EntityUUID{ReadU64At(bytes, base + 3u), ReadU64At(bytes, base + 14u)};
}
EntityUUID CanonicalEntityParentAt(Span<const uint8_t> bytes, size_t tableStart, uint32_t idx) noexcept {
    const size_t base = tableStart + static_cast<size_t>(idx) * kCanonicalEntityStride;
    return EntityUUID{ReadU64At(bytes, base + 25u), ReadU64At(bytes, base + 36u)};
}
uint32_t FindCanonicalEntity(Span<const uint8_t> bytes, size_t tableStart, uint32_t count, EntityUUID target) noexcept {
    uint32_t lo = 0;
    uint32_t hi = count;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        const EntityUUID id = CanonicalEntityIdAt(bytes, tableStart, mid);
        if (id == target) {
            return mid;
        }
        if (id.Before(target)) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return UINT32_MAX;
}
bool ValidateCanonicalParents(Span<const uint8_t> bytes, size_t tableStart, uint32_t count) noexcept {
    constexpr uint32_t kStateWords = (kWorldEntityCapacityLimit + 31u) / 32u;
    uint64_t states[kStateWords];
    const uint32_t usedWords = (count + 31u) / 32u;
    memset(states, 0, static_cast<size_t>(usedWords) * sizeof(uint64_t));
    auto getState = [&](uint32_t idx) noexcept -> uint32_t {
        return static_cast<uint32_t>((states[idx >> 5u] >> ((idx & 31u) * 2u)) & 3u);
    };
    auto setState = [&](uint32_t idx, uint32_t val) noexcept {
        const uint32_t shift = (idx & 31u) * 2u;
        states[idx >> 5u] = (states[idx >> 5u] & ~(UINT64_C(3) << shift)) | (uint64_t{val} << shift);
    };
    for (uint32_t i = 0; i < count; ++i) {
        if (getState(i) == 2u) {
            continue;
        }
        uint32_t cur = i;
        while (cur != UINT32_MAX && getState(cur) == 0u) {
            setState(cur, 1u);
            const EntityUUID parent = CanonicalEntityParentAt(bytes, tableStart, cur);
            if (!parent.Valid()) {
                cur = UINT32_MAX;
                break;
            }
            cur = FindCanonicalEntity(bytes, tableStart, count, parent);
            if (cur == UINT32_MAX) {
                return false;
            }
        }
        if (cur != UINT32_MAX && getState(cur) == 1u) {
            return false;
        }
        uint32_t mark = i;
        while (mark != cur) {
            setState(mark, 2u);
            const EntityUUID parent = CanonicalEntityParentAt(bytes, tableStart, mark);
            if (!parent.Valid()) {
                break;
            }
            mark = FindCanonicalEntity(bytes, tableStart, count, parent);
        }
    }
    return true;
}
bool ValidateCanonical(Span<const uint8_t> bytes) noexcept {
    constexpr size_t kMinCanonicalBytes = 13u * kCanonicalRecordBytes;
    if (bytes.Size() < kMinCanonicalBytes || (bytes.Size() % kCanonicalRecordBytes) != 0u) {
        return false;
    }
    Reader in{bytes};
    auto expectRecord = [&](Field field, uint16_t index, uint64_t& value) noexcept -> bool {
        uint64_t rawField = 0;
        uint64_t rawIndex = 0;
        if (!in.Read(rawField, 1u) || !in.Read(rawIndex, 2u) || !in.Read(value, 8u)) {
            return false;
        }
        return rawField == static_cast<uint64_t>(field) && rawIndex == static_cast<uint64_t>(index);
    };
    auto expectU32 = [&](Field field, uint16_t index, uint64_t& value) noexcept -> bool {
        return expectRecord(field, index, value) && value <= UINT32_MAX;
    };
    auto expectFloat = [&](Field field, uint16_t index) noexcept -> bool {
        uint64_t value = 0;
        return expectRecord(field, index, value) && IsCanonicalFloatValue(value);
    };
    auto expectUuid = [&](Field field, uint32_t entityIndex, EntityUUID& out) noexcept -> bool {
        const uint16_t hiIdx = static_cast<uint16_t>(entityIndex * 2u);
        const uint16_t loIdx = static_cast<uint16_t>(entityIndex * 2u + 1u);
        return expectRecord(field, hiIdx, out.high) && expectRecord(field, loIdx, out.low);
    };

    uint64_t v = 0;
    if (!expectRecord(Field::Tick, 0u, v) || !expectU32(Field::Total, 0u, v) || !expectU32(Field::Random, 0u, v) ||
        !expectU32(Field::Consumed, 0u, v) || !expectU32(Field::Delivered, 0u, v) ||
        !expectU32(Field::Position, 0u, v) || !expectU32(Field::Remainder, 0u, v) ||
        !expectU32(Field::Velocity, 0u, v) || !expectRecord(Field::RngState, 0u, v) ||
        !expectRecord(Field::RngIncrement, 0u, v)) {
        return false;
    }

    uint64_t entityCount64 = 0;
    if (!expectRecord(Field::Entities, 0u, entityCount64) || entityCount64 > kWorldEntityCapacityLimit) {
        return false;
    }
    const uint32_t entityCount = static_cast<uint32_t>(entityCount64);
    size_t entityBytes = 0;
    if (!CheckByteSize(entityCount, kCanonicalEntityStride, entityBytes) ||
        in.Remaining() < 2u * kCanonicalRecordBytes || entityBytes > in.Remaining() - 2u * kCanonicalRecordBytes) {
        return false;
    }
    const size_t entityTableStart = in.pos;
    EntityUUID prevId{};
    bool hasAnyParent = false;
    for (uint32_t i = 0; i < entityCount; ++i) {
        EntityUUID id{};
        EntityUUID parent{};
        EntityUUID target{};
        if (!expectUuid(Field::Id, i, id) || !id.Valid() || (i > 0u && !prevId.Before(id))) {
            return false;
        }
        prevId = id;
        if (!expectUuid(Field::Parent, i, parent)) {
            return false;
        }
        if (parent.Valid()) {
            if (parent == id) {
                return false;
            }
            hasAnyParent = true;
        }
        if (!expectUuid(Field::Target, i, target) || !expectU32(Field::Score, static_cast<uint16_t>(i), v) ||
            !expectFloat(Field::M00, static_cast<uint16_t>(i)) || !expectFloat(Field::M01, static_cast<uint16_t>(i)) ||
            !expectFloat(Field::M02, static_cast<uint16_t>(i)) || !expectFloat(Field::M10, static_cast<uint16_t>(i)) ||
            !expectFloat(Field::M11, static_cast<uint16_t>(i)) || !expectFloat(Field::M12, static_cast<uint16_t>(i))) {
            return false;
        }
    }
    if (hasAnyParent && !ValidateCanonicalParents(bytes, entityTableStart, entityCount)) {
        return false;
    }

    uint64_t eventCount64 = 0;
    if (!expectRecord(Field::Events, 0u, eventCount64) || eventCount64 > static_cast<uint64_t>(UINT16_MAX) + 1u) {
        return false;
    }
    const uint32_t eventCount = static_cast<uint32_t>(eventCount64);
    size_t eventBytes = 0;
    if (!CheckByteSize(eventCount, 6u * kCanonicalRecordBytes, eventBytes) ||
        in.Remaining() < kCanonicalRecordBytes || eventBytes > in.Remaining() - kCanonicalRecordBytes) {
        return false;
    }
    for (uint32_t i = 0; i < eventCount; ++i) {
        const uint16_t idx = static_cast<uint16_t>(i);
        if (!expectRecord(Field::EventTick, idx, v) || !expectU32(Field::Phase, idx, v) ||
            !expectU32(Field::Producer, idx, v) || !expectRecord(Field::Source, idx, v) ||
            !expectU32(Field::Ordinal, idx, v) || !expectU32(Field::Amount, idx, v)) {
            return false;
        }
    }

    uint64_t cmdCount64 = 0;
    if (!expectRecord(Field::Commands, 0u, cmdCount64) || cmdCount64 > kWorldEntityCapacityLimit) {
        return false;
    }
    const uint32_t cmdCount = static_cast<uint32_t>(cmdCount64);
    size_t cmdBytes = 0;
    if (!CheckByteSize(cmdCount, 6u * kCanonicalRecordBytes, cmdBytes) || cmdBytes != in.Remaining()) {
        return false;
    }
    for (uint32_t i = 0; i < cmdCount; ++i) {
        const uint16_t idx = static_cast<uint16_t>(i);
        EntityUUID subject{};
        EntityUUID dest{};
        if (!expectRecord(Field::Kind, idx, v) || v > static_cast<uint64_t>(EditKind::Reparent) ||
            !expectUuid(Field::Subject, i, subject) || !expectUuid(Field::Destination, i, dest) ||
            !expectRecord(Field::Sequence, idx, v)) {
            return false;
        }
    }
    return in.Remaining() == 0u;
}
} // namespace
Result<Bytes> CanonicalImpl(const SceneWorld& world, const Timeline* timeline, AllocatorContext allocator) {
    auto snapshot = world.ReadSnapshot();
    if (!snapshot) {
        return snapshot.GetError();
    }
    Writer out(allocator);
    const TickState defaultState{};
    const TickState& s = timeline ? timeline->State() : defaultState;
    const Pcg32State rng = timeline ? timeline->Random() : Pcg32{42, 54}.Snapshot();
    const auto rows = snapshot.Value().Rows();
    const Span<const SceneEvent> events = timeline ? timeline->Facts() : Span<const SceneEvent>{};
    const auto commands = world.Pending();
    if (rows.Size() > kWorldEntityCapacityLimit) {
        return Fail(ErrorCode::OutOfCapacity, "canonical entities");
    }
    if (events.Size() > static_cast<size_t>(UINT16_MAX) + 1u) {
        return Fail(ErrorCode::OutOfCapacity, "canonical events");
    }
    if (commands.Size() > kWorldEntityCapacityLimit) {
        return Fail(ErrorCode::OutOfCapacity, "canonical commands");
    }
    for (unsigned i = 0; i < rows.Size(); ++i) {
        const SnapshotRow& row = rows[i];
        if (!row.id.Valid()) {
            return Fail(ErrorCode::InvalidEncoding, "entity id", i);
        }
        if (!Hierarchy::Finite(row.local)) {
            return Fail(ErrorCode::InvalidEncoding, "transform", i);
        }
    }
    size_t rowRecords = 0;
    size_t eventRecords = 0;
    size_t cmdRecords = 0;
    size_t totalRecords = 0;
    size_t totalBytes = 0;
    if (!CheckByteSize(rows.Size(), 13u, rowRecords) || !CheckByteSize(events.Size(), 6u, eventRecords) ||
        !CheckByteSize(commands.Size(), 6u, cmdRecords) || !CheckAddSize(13u, rowRecords, totalRecords) ||
        !CheckAddSize(totalRecords, eventRecords, totalRecords) ||
        !CheckAddSize(totalRecords, cmdRecords, totalRecords) ||
        !CheckByteSize(totalRecords, kCanonicalRecordBytes, totalBytes)) {
        return Fail(ErrorCode::Overflow, "canonical length");
    }
    out.ok = out.bytes.Reserve(totalBytes);
    if (!out.ok) {
        return Fail(ErrorCode::OutOfMemory, "wire bytes");
    }
    out.Value(Field::Tick, s.tick);
    out.Value(Field::Total, static_cast<uint32_t>(s.total));
    out.Value(Field::Random, s.random);
    out.Value(Field::Consumed, s.consumed);
    out.Value(Field::Delivered, s.delivered);
    out.Value(Field::Position, static_cast<uint32_t>(s.position));
    out.Value(Field::Remainder, static_cast<uint32_t>(s.remainder));
    out.Value(Field::Velocity, static_cast<uint32_t>(s.velocity));
    out.Value(Field::RngState, rng.state);
    out.Value(Field::RngIncrement, rng.inc);
    out.Value(Field::Entities, rows.Size());
    for (unsigned i = 0; i < rows.Size(); ++i) {
        const SnapshotRow& row = rows[i];
        out.Id(Field::Id, row.id, i);
        out.Id(Field::Parent, row.parent, i);
        out.Id(Field::Target, row.data.target, i);
        out.Value(Field::Score, static_cast<uint32_t>(row.data.score), i);
        const auto& m = row.local;
        out.Value(Field::M00, Bits(m.m00), i);
        out.Value(Field::M01, Bits(m.m01), i);
        out.Value(Field::M02, Bits(m.m02), i);
        out.Value(Field::M10, Bits(m.m10), i);
        out.Value(Field::M11, Bits(m.m11), i);
        out.Value(Field::M12, Bits(m.m12), i);
    }
    out.Value(Field::Events, events.Size());
    for (unsigned i = 0; i < events.Size(); ++i) {
        const auto& k = events[i].key;
        out.Value(Field::EventTick, k.tick, i);
        out.Value(Field::Phase, k.phase, i);
        out.Value(Field::Producer, k.producerOrder, i);
        out.Value(Field::Source, k.sourceKey, i);
        out.Value(Field::Ordinal, k.ordinal, i);
        out.Value(Field::Amount, static_cast<uint32_t>(events[i].amount), i);
    }
    out.Value(Field::Commands, commands.Size());
    for (unsigned i = 0; i < commands.Size(); ++i) {
        const auto& cmd = commands[i];
        out.Value(Field::Kind, static_cast<uint8_t>(cmd.kind), i);
        out.Id(Field::Subject, world.Id(cmd.subject), i);
        out.Id(Field::Destination, world.Id(cmd.parent), i);
        out.Value(Field::Sequence, cmd.sequence, i);
    }
    return out.Finish();
}
Result<Bytes> Canonical(const SceneWorld& world, const Timeline& timeline, AllocatorContext allocator) {
    return CanonicalImpl(world, &timeline, allocator);
}
Result<Bytes> Canonical(const SceneWorld& world, AllocatorContext allocator) {
    return CanonicalImpl(world, nullptr, allocator);
}
Result<Optional<Difference>> Compare(Span<const uint8_t> expected, Span<const uint8_t> actual) {
    if (!ValidateCanonical(expected) || !ValidateCanonical(actual)) {
        return Fail(ErrorCode::InvalidEncoding, "canonical record");
    }
    Reader left{expected}, right{actual};
    uint64_t tick = 0;
    while (left.Remaining() >= kCanonicalRecordBytes && right.Remaining() >= kCanonicalRecordBytes) {
        uint64_t fieldRaw = 0;
        uint64_t indexRaw = 0;
        uint64_t a = 0;
        uint64_t otherRaw = 0;
        uint64_t otherIndex = 0;
        uint64_t b = 0;
        if (!left.Read(fieldRaw, 1u) || !left.Read(indexRaw, 2u) || !left.Read(a, 8u) ||
            !right.Read(otherRaw, 1u) || !right.Read(otherIndex, 2u) || !right.Read(b, 8u)) {
            return Fail(ErrorCode::InvalidEncoding, "canonical record");
        }
        const auto field = static_cast<Field>(fieldRaw);
        const auto index = static_cast<uint32_t>(indexRaw);
        const auto other = static_cast<Field>(otherRaw);
        if (field == Field::Tick) {
            tick = a;
        }
        if (field != other || index != otherIndex || a != b) {
            return Optional<Difference>(Difference{tick, field, index, a, b});
        }
    }
    if (expected.Size() != actual.Size()) {
        return Fail(ErrorCode::InvalidEncoding, "canonical length");
    }
    return Optional<Difference>{};
}
Result<Bytes> RecordReplay(const InputLog& log, AllocatorContext allocator) {
    if (log.HasCopyError()) {
        return Fail(ErrorCode::OutOfMemory, "replay log");
    }
    Writer out(allocator);
    const auto& h = log.Header();
    const auto commands = log.Commands();
    if (commands.Size() > InputLog::kMaxCommands) {
        return Fail(ErrorCode::OutOfCapacity, "replay length");
    }
    size_t payloadBytes = 0;
    size_t totalBytes = 0;
    if (!CheckByteSize(commands.Size(), kReplayCommandBytes, payloadBytes) ||
        !CheckAddSize(kReplayHeaderBytes, payloadBytes, totalBytes)) {
        return Fail(ErrorCode::Overflow, "replay length");
    }
    out.ok = out.bytes.Reserve(totalBytes);
    if (!out.ok) {
        return Fail(ErrorCode::OutOfMemory, "wire bytes");
    }
    out.Write(h.format, 4);
    out.Write(h.build, 4);
    out.Write(h.scriptMode, 4);
    out.Write(h.inputMap, 4);
    out.Write(h.algorithm, 4);
    out.Write(h.hz, 4);
    out.Write(h.seed);
    out.Write(h.stream);
    out.Write(h.api);
    out.Write(h.bundle);
    out.Write(h.sceneHash);
    out.Write(h.floatMode, 4);
    out.Write(commands.Size(), 4);
    for (size_t i = 0; i < commands.Size(); ++i) {
        const auto& c = commands[i];
        out.Write(c.targetTick);
        out.Write(c.sourceOrder, 4);
        out.Write(c.sequence);
        out.Write(static_cast<uint32_t>(c.amount), 4);
    }
    return out.Finish();
}
namespace {
Result<InputLog> LoadReplayImpl(Span<const uint8_t> bytes, const ReplayHeader& expected, AllocatorContext allocator) {
    if (bytes.Size() < kReplayHeaderBytes) {
        return Fail(ErrorCode::InvalidEncoding, "replay header");
    }
    Reader in{bytes};
    ReplayHeader h{};
    uint32_t count = 0;
    if (!in.U32(h.format) || !in.U32(h.build) || !in.U32(h.scriptMode) || !in.U32(h.inputMap) ||
        !in.U32(h.algorithm) || !in.U32(h.hz) || !in.U64(h.seed) || !in.U64(h.stream) || !in.U64(h.api) ||
        !in.U64(h.bundle) || !in.U64(h.sceneHash) || !in.U32(h.floatMode) || !in.U32(count)) {
        return Fail(ErrorCode::InvalidEncoding, "replay header");
    }
    if (h != expected || h.format != 1 || h.algorithm != Pcg32::kAlgorithmVersion || h.scriptMode || h.floatMode ||
        !h.hz || h.hz > 1000000) {
        return Fail(ErrorCode::VersionMismatch, "replay header");
    }
    const uint32_t limit = allocator.IsValid() ? InputLog::kMaxCommands : InputLog::kInlineCapacity;
    size_t payloadBytes = 0;
    size_t totalBytes = 0;
    if (count > limit || !CheckByteSize(count, kReplayCommandBytes, payloadBytes) ||
        !CheckAddSize(kReplayHeaderBytes, payloadBytes, totalBytes) || bytes.Size() != totalBytes) {
        return Fail(ErrorCode::InvalidEncoding, "replay length");
    }
    InputLog log(h, allocator);
    if (count > InputLog::kInlineCapacity) {
        Result<void> reserved = log.Reserve(count);
        if (!reserved) {
            return reserved.GetError();
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t targetTick = 0;
        uint32_t sourceOrder = 0;
        uint64_t sequence = 0;
        uint32_t amountBits = 0;
        if (!in.U64(targetTick) || !in.U32(sourceOrder) || !in.U64(sequence) || !in.U32(amountBits)) {
            return Fail(ErrorCode::InvalidEncoding, "replay command", i);
        }
        const ExternalCommand cmd{targetTick, sourceOrder, sequence, static_cast<int32_t>(amountBits)};
        auto added = log.Record(cmd);
        if (!added) {
            return added.GetError();
        }
        if (log.Commands()[i] != cmd) {
            return Fail(ErrorCode::InvalidEncoding, "input order", i);
        }
    }
    return log;
}
} // namespace
Result<InputLog> LoadReplay(Span<const uint8_t> bytes, const ReplayHeader& expected) {
    return LoadReplayImpl(bytes, expected, AllocatorContext{});
}
Result<InputLog> LoadReplay(Span<const uint8_t> bytes, const ReplayHeader& expected, AllocatorContext allocator) {
    return LoadReplayImpl(bytes, expected, allocator);
}
} // namespace nova::scene
