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
    uint64_t Read(unsigned width = 8) {
        uint64_t value = 0;
        for (unsigned i = 0; i < width; ++i) {
            value |= uint64_t{bytes[pos++]} << (i * 8);
        }
        return value;
    }
    uint32_t U32() {
        return static_cast<uint32_t>(Read(4));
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
    out.ok = out.bytes.Reserve(11 * (13 + rows.Size() * 13 + events.Size() * 6 + commands.Size() * 6));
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
    if (expected.IsEmpty() || actual.IsEmpty() || expected.Size() % 11 || actual.Size() % 11 ||
        expected[0] != static_cast<uint8_t>(Field::Tick) || actual[0] != expected[0]) {
        return Fail(ErrorCode::InvalidEncoding, "canonical record");
    }
    Reader left{expected}, right{actual};
    uint64_t tick = 0;
    while (left.pos < expected.Size() && right.pos < actual.Size()) {
        const auto field = static_cast<Field>(left.Read(1));
        const auto index = static_cast<uint32_t>(left.Read(2));
        const auto other = static_cast<Field>(right.Read(1));
        const auto otherIndex = right.Read(2);
        const uint64_t a = left.Read(), b = right.Read();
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
    if (!CheckByteSize(commands.Size(), 24u, payloadBytes) || !CheckAddSize(72u, payloadBytes, totalBytes)) {
        return Fail(ErrorCode::Overflow, "replay length");
    }
    out.ok = out.bytes.Reserve(totalBytes);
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
    if (bytes.Size() < 72) {
        return Fail(ErrorCode::InvalidEncoding, "replay header");
    }
    Reader in{bytes};
    const ReplayHeader h{in.U32(),  in.U32(),  in.U32(),  in.U32(),  in.U32(),  in.U32(),
                         in.Read(), in.Read(), in.Read(), in.Read(), in.Read(), in.U32()};
    if (h != expected || h.format != 1 || h.algorithm != Pcg32::kAlgorithmVersion || h.scriptMode || h.floatMode ||
        !h.hz || h.hz > 1000000) {
        return Fail(ErrorCode::VersionMismatch, "replay header");
    }
    const uint32_t count = in.U32();
    const uint32_t limit = allocator.IsValid() ? InputLog::kMaxCommands : InputLog::kInlineCapacity;
    size_t payloadBytes = 0;
    size_t totalBytes = 0;
    if (count > limit || !CheckByteSize(count, 24u, payloadBytes) || !CheckAddSize(72u, payloadBytes, totalBytes) ||
        bytes.Size() != totalBytes) {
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
        const ExternalCommand cmd{in.Read(), in.U32(), in.Read(), static_cast<int32_t>(in.U32())};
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
