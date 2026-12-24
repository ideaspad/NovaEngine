#include <dascript_language.hpp>
#include <mock_language.hpp>
#include <snapshot/snapshot.hpp>

#include <stdio.h>
#include <string.h>

// Existing E02 private adapter owns the VM, clock, alternating samples and checked return sums.
bool MeasureE02(int32_t, const char*, int32_t (*)(int32_t, int32_t, bool) noexcept, bool (*)(int32_t) noexcept) noexcept;

namespace {
using namespace nova;
using namespace nova::script;

uint64_t g_checks = 0;

#define CHECK(...)                                                                                                    \
    do {                                                                                                              \
        if (!(__VA_ARGS__)) {                                                                                         \
            fprintf(stderr, "FUZZ-04 line %d failed: %s\n", __LINE__, #__VA_ARGS__);                                  \
            return false;                                                                                             \
        }                                                                                                             \
        ++g_checks;                                                                                                   \
    } while (false)

struct Row {
    int32_t value = 0;
    uint32_t dirty = 0;
};
struct Chunk {
    Chunk(WorldKey key, AllocatorContext allocator) : registry(kMaxEntities, key), pool(registry, allocator) {}
    EntityRegistry registry;
    ComponentPool<Row> pool;
    Optional<ComponentPool<Row>::Query> borrow;
};

struct Workload {
    static constexpr uint32_t kMaxRows = 50000;
    Unique<Chunk> chunks[(kMaxRows + kMaxEntities - 1) / kMaxEntities];
    uint32_t size = 0;
    uint32_t visits[2]{};
    uint32_t borrows = 0;
    uint32_t next = 0;
    bool invalid = false;

    bool Fill(uint32_t n, AllocatorContext allocator) {
        CHECK(n && n <= kMaxRows);
        size = n;
        for (uint32_t i = 0; i < n; ++i) {
            const unsigned part = i / kMaxEntities;
            auto& chunk = chunks[part];
            if (!chunk) {
                chunk = MakeUnique<Chunk>(allocator, PackWorld(1, 1 + part), allocator);
                CHECK(chunk && chunk->pool.Reserve());
            }
            auto h = chunk->registry.Create();
            CHECK(h && chunk->pool.Add(h.Value(), {static_cast<int32_t>(i), 0}));
        }
        return true;
    }
};
// Borrowed only during synchronous execution of the benchmark process.
Workload* g_workload = nullptr;

int32_t Advance(int32_t index, int32_t delta, bool batch) noexcept {
    Workload& work = *g_workload;
    const uint32_t i = static_cast<uint32_t>(index);
    if (i >= work.size || i != work.next || delta != 3) {
        work.invalid = true;
        return -1;
    }
    work.next = i + 1 == work.size ? 0 : i + 1;
    ++work.visits[batch ? 1 : 0];
    Chunk& chunk = *work.chunks[i / kMaxEntities];
    const unsigned at = i % kMaxEntities;
    Row* row = nullptr;
    if (batch) {
        if (at == 0) {
            chunk.borrow.Emplace(chunk.pool);
            ++work.borrows;
        }
        if (chunk.borrow) {
            row = chunk.borrow.Value().Data().TryAccess(at);
        }
    } else {
        row = chunk.pool.Get(chunk.registry.At(at));
    }
    if (!row) {
        work.invalid = true;
        return -1;
    }
    ++row->dirty;
    row->value += delta;
    const int32_t result = row->value;
    if (batch && at + 1 == chunk.pool.Size()) {
        chunk.borrow.Reset();
    }
    return result;
}

bool VerifyRows(int32_t steps) noexcept {
    const Workload& work = *g_workload;
    CHECK(!work.invalid && !work.next);
    uint64_t sum = 0;
    uint64_t dirty = 0;
    for (uint32_t i = 0; i < work.size; ++i) {
        const Chunk& chunk = *work.chunks[i / kMaxEntities];
        CHECK(!chunk.borrow && !chunk.pool.Borrowed());
        const Row* row = chunk.pool.Get(chunk.registry.At(i % kMaxEntities));
        CHECK(row && row->value == static_cast<int32_t>(i) + steps * 3 && row->dirty == static_cast<uint32_t>(steps));
        sum += static_cast<uint32_t>(row->value);
        dirty += row->dirty;
    }
    const uint64_t n = work.size;
    CHECK(sum == n * (n - 1) / 2 + 3 * n * steps && dirty == n * steps);
    if (steps == 160) {
        printf("SUM value=%llu dirty=%llu\n", static_cast<unsigned long long>(sum),
               static_cast<unsigned long long>(dirty));
    }
    return true;
}

bool Benchmark(uint32_t size, AllocatorContext allocator) {
    Workload work;
    CHECK(work.Fill(size, allocator));
    g_workload = &work;
    const bool ok = MeasureE02(static_cast<int32_t>(size), "pool", Advance, VerifyRows);
    g_workload = nullptr;
    const unsigned chunks = (size + kMaxEntities - 1) / kMaxEntities;
    CHECK(ok && work.visits[0] == size * 80 && work.visits[1] == size * 80 && work.borrows == chunks * 80);
    printf("POOL rows=%u chunks=%u single=%u batch=%u borrows=%u\n", size, chunks, work.visits[0], work.visits[1],
           work.borrows);
    return true;
}

constexpr unsigned kTicks = 24;
constexpr uint32_t kSignal = 15;
constexpr char kScript[] = R"(options gen2
require nova_host
[export]
def hit(var host : HostState; delta : int) : int {
    let updated = read_field(host, 7) + owner_score(host) + delta
    write_field(host, 7, updated)
    write_field(host, 17, read_field(host, 17) + 1)
    if (delta < 0) {
        panic("cross replay rollback")
    }
    return updated
}
)";
constexpr char kCandidate[] = R"(options gen2
require nova_host
[export]
def hit(var host : HostState; delta : int) : int {
    let updated = read_field(host, 7) + delta + 1000
    write_field(host, 7, updated)
    return updated
}
)";
constexpr char kBrokenSyntax[] = R"(options gen2
require nova_host
[export]
def hit(var host : HostState; delta : int) : int {
    return (1 +
}
)";
constexpr char kMissingExport[] = R"(options gen2
require nova_host
[export]
def not_hit(var host : HostState; delta : int) : int {
    return delta
}
)";
constexpr char kSchemaV2[] = R"(options gen2
require nova_host
[export]
def hit(var host : HostState; delta : int) : int {
    let bonus = read_field(host, 99)
    let updated = read_field(host, 7) + delta + bonus
    write_field(host, 7, updated)
    return updated
}
)";

unsigned g_bindings = 0;
Result<void> RejectSecond(const ScriptProgram& program, EntityRef, const ScriptStateBlock&) noexcept {
    if (program.version != 2) {
        return Fail(ErrorCode::VersionMismatch, "candidate version");
    }
    if (++g_bindings == 2) {
        return Fail(ErrorCode::InvalidState, "reject final binding");
    }
    return {};
}

// A bounded canonical envelope. Scalars are unsigned little-endian, never native object bytes.
// Local handle bits, allocator addresses and the session-specific WorldKeys are deliberately absent.
struct Image {
    uint8_t bytes[4096]{};
    unsigned size = 0;
    bool ok = true;

    void Add(uint64_t value, unsigned width = 4) {
        for (unsigned i = 0; i < width; ++i) {
            if (size == sizeof(bytes)) {
                ok = false;
                return;
            }
            bytes[size++] = static_cast<uint8_t>(value);
            value >>= 8;
        }
    }
    void Id(EntityUUID id) {
        Add(id.high, 8);
        Add(id.low, 8);
    }
    bool Core(const SceneWorld& world, const Timeline& timeline, AllocatorContext allocator) {
        auto state = scene::Canonical(world, timeline, allocator);
        CHECK(state);
        const auto slice = state.Value().AsSpan();
        Add(slice.Size());
        CHECK(ok && slice.Size() <= sizeof(bytes) - size);
        memcpy(bytes + size, slice.Data(), slice.Size());
        size += static_cast<unsigned>(slice.Size());
        return true;
    }
    bool Script(const IScriptInstance& instance, EntityUUID owner) {
        const auto& program = instance.Program();
        ScriptSnapshot image;
        CHECK(Capture(instance.State(), image));
        ScriptStateBlock restored = program.defaults;
        ScriptSnapshot second;
        CHECK(Restore(image, restored) && Capture(restored, second) && second == image);
        CHECK(image.count == program.defaults.count && owner.Valid());
        Id(owner);
        Add(program.guid, 8);
        Add(program.language);
        Add(program.version, 8);
        Add(image.typeGuid, 8);
        Add(image.count);
        for (unsigned j = 0; j < image.count; ++j) {
            Add(image.entries[j].id);
            Add(static_cast<uint32_t>(image.entries[j].value));
        }
        return ok;
    }
    bool Same(const Image& other) const {
        return ok && other.ok && size == other.size && !memcmp(bytes, other.bytes, size);
    }
    uint64_t Print(unsigned tick) const {
        constexpr char digits[] = "0123456789abcdef";
        char encoded[2 * sizeof(bytes) + 1]{};
        for (unsigned i = 0; i < size; ++i) {
            encoded[2 * i] = digits[bytes[i] >> 4];
            encoded[2 * i + 1] = digits[bytes[i] & 15];
        }
        const uint64_t hash = Fnv1a64(bytes, size);
        printf("TICK %u %016llx %s\n", tick, static_cast<unsigned long long>(hash), encoded);
        return hash;
    }
};

struct Replay {
    AllocatorContext allocator;
    SceneWorld& scene;
    SceneWorld& mirror;
    Timeline sceneTime;
    Timeline mirrorTime;
    ScriptGroup das;
    ScriptGroup mock;
    ComponentPool<Row> pool;
    EntityRef actor{};
    EntityRef peer{};
    EntityRef partner{};
    EntityHandle temporary{};
    Slot left{};
    Slot right{};
    Slot other{};
    ScriptAsset asset{41, 1, "res://cross.das", kScript, {501, 2, {{17, 0, Observe}, {7, 0, Save}}}};
    ScriptDiagnostic diagnostic{};

    Replay(AllocatorContext alloc, WorldManager& worlds, ScriptServer& server, SceneWorld& a, SceneWorld& b)
        : allocator(alloc), scene(a), mirror(b), sceneTime(alloc), mirrorTime(alloc), das(server, worlds, a.Key()),
          mock(server, worlds, b.Key()), pool(a.Entities(), alloc) {}

    bool Start() {
        ReplayHeader header{};
        header.seed = 0xf042026;
        InputLog log(header);
        for (unsigned tick = kTicks; tick; --tick) {
            CHECK(log.Record({tick, 2, tick, static_cast<int32_t>((tick * 7) % 11 + 1)}));
        }
        auto wire = scene::RecordReplay(log, allocator);
        CHECK(wire);
        auto input = scene::LoadReplay(wire.Value().AsSpan(), header);
        CHECK(input && sceneTime.Configure(header, input.Value(), true));
        CHECK(mirrorTime.Configure(header, input.Value(), true));
        auto a = scene.Spawn({81, 1}, {2});
        auto p = scene.Spawn({81, 2}, {5, {81, 1}});
        auto b = mirror.Spawn({82, 1}, {9});
        CHECK(a && p && b && a.Value() == b.Value());
        actor = {scene.Key(), a.Value()};
        peer = {scene.Key(), p.Value()};
        partner = {mirror.Key(), b.Value()};
        CHECK(pool.Reserve() && pool.Add(actor.local, {}) && pool.Add(peer.local, {}));
        CHECK(scene.SetParent(peer.local, actor.local));
        CHECK(das.Load(asset, diagnostic));
        CHECK(mock.Load({42, 2, "res://score.mock", {}, {502, 1, {{7, 0, Save}}}}, diagnostic));
        CHECK(das.Attach(partner).Code() == ErrorCode::InvalidHandle);
        auto one = das.Attach(actor);
        auto two = das.Attach(peer);
        auto three = mock.Attach(partner);
        CHECK(one && two && three);
        left = one.Value();
        right = two.Value();
        other = three.Value();
        CHECK(das.Connect(actor, kSignal, right, {}));
        return true;
    }

    bool Snapshot(Image& image) {
        image.Add(4);
        CHECK(image.Core(scene, sceneTime, allocator) && image.Core(mirror, mirrorTime, allocator));
        CHECK(das.Resolve(left) && das.Resolve(right) && mock.Resolve(other));
        CHECK(image.Script(*das.Resolve(left), scene.Id(actor.local)));
        CHECK(image.Script(*das.Resolve(right), scene.Id(peer.local)));
        CHECK(image.Script(*mock.Resolve(other), mirror.Id(partner.local)));
        CHECK(das.ConnectionCount() == 1 && mock.ConnectionCount() == 0);
        image.Add(das.ConnectionCount());
        image.Id(scene.Id(actor.local));
        image.Add(kSignal);
        image.Id(scene.Id(peer.local));
        image.Add(das.Resolve(right)->Program().entry.method);
        image.Add(pool.Size());
        // Serialize by snapshot UUID order, independently of dense swap removal.
        auto view = scene.ReadSnapshot();
        CHECK(view && view.Value().Rows().Size() == pool.Size());
        auto rows = view.Value().Rows();
        for (size_t i = 0; i < rows.Size(); ++i) {
            const auto* row = pool.Get(scene.Resolve(rows[i].id));
            CHECK(row);
            image.Id(rows[i].id);
            image.Add(static_cast<uint32_t>(row->value));
            image.Add(row->dirty);
        }
        return image.ok;
    }

    bool Inject(unsigned tick, bool emitOutput) {
        Image before;
        Image after;
        CHECK(Snapshot(before));
        auto* first = das.Resolve(left);
        auto* second = das.Resolve(right);
        const ScriptProgram* old = &first->Program();
        CHECK(old == &second->Program() && old->version == 1);
        if (tick == 4) {
            auto panic = first->Call(-1, diagnostic);
            CHECK(panic.Code() == ErrorCode::InvalidState && diagnostic.error.position == 9);
            CHECK(!strcmp(diagnostic.file, "res://cross.das") && strstr(diagnostic.detail, "cross replay rollback"));
        } else {
            ScriptAsset update = asset;
            update.source = kCandidate;
            g_bindings = 0;
            auto rejected = das.Load(update, diagnostic, Migration::LogicOnly, RejectSecond);
            CHECK(rejected.Code() == ErrorCode::InvalidState && rejected.GetError().message == "reject final binding");
            CHECK(g_bindings == 2);
        }
        CHECK(first == das.Resolve(left) && second == das.Resolve(right));
        CHECK(&first->Program() == old && &second->Program() == old && das.ConnectionCount() == 1);
        CHECK(Snapshot(after) && before.Same(after));
        if (emitOutput) {
            if (tick == 4) {
                printf("RECOVER panic tick=%u file=%s line=%u unchanged=1\n", tick, diagnostic.file,
                       diagnostic.error.position);
            } else {
                printf("RECOVER reload tick=%u bindings=%u signals=%u unchanged=1\n", tick, g_bindings,
                       das.ConnectionCount());
            }
        }
        return true;
    }

    bool InjectExtraFaults(unsigned tick, uint64_t& extraFaultCount) {
        Image before;
        Image after;
        CHECK(Snapshot(before));
        auto* first = das.Resolve(left);
        auto* second = das.Resolve(right);
        const ScriptProgram* old = &first->Program();
        CHECK(old == &second->Program());
        if (tick == 2) {
            // Syntax error reload must fail closed and preserve active program and state.
            ScriptAsset broken = asset;
            broken.source = kBrokenSyntax;
            CHECK(!das.Load(broken, diagnostic));
            CHECK(!diagnostic.error.IsOk());
            ++extraFaultCount;
        } else if (tick == 6) {
            // Missing required `hit` export must fail closed.
            ScriptAsset missing = asset;
            missing.source = kMissingExport;
            CHECK(!das.Load(missing, diagnostic));
            ++extraFaultCount;
        } else if (tick == 12) {
            // Schema typeGuid mismatch and LogicOnly field-count mismatch must both be rejected.
            ScriptAsset badSchema = asset;
            badSchema.defaults.typeGuid = 99999u;
            CHECK(das.Load(badSchema, diagnostic).Code() == ErrorCode::VersionMismatch);
            ScriptAsset extraField = asset;
            extraField.defaults = {501, 3, {{17, 0, Observe}, {7, 0, Save}, {99, 5, Save}}};
            CHECK(das.Load(extraField, diagnostic, Migration::LogicOnly).Code() == ErrorCode::VersionMismatch);
            ++extraFaultCount;
        } else if (tick == 16) {
            // Wrong signal payload kind (Opaque vs Int32) and invalid slot operations must fail closed.
            auto badEmit = das.Emit(actor, kSignal, Kind::Opaque, 1, diagnostic);
            CHECK(!badEmit);
            Slot bogus{999u, 1u};
            CHECK(das.Resolve(bogus) == nullptr && !das.Detach(bogus));
            CHECK(!das.Connect(actor, kSignal, bogus, {}));
            // MockLanguage does not support migration -> reload rejected cleanly.
            ScriptAsset mockReload{42, 2, "res://score.mock", {}, {502, 1, {{7, 0, Save}}}};
            CHECK(mock.Load(mockReload, diagnostic).Code() == ErrorCode::VersionMismatch);
            ++extraFaultCount;
        } else if (tick == 20) {
            // Panic during signal delivery or direct call must never alter state.
            auto panicEmit = das.Emit(actor, kSignal, Kind::Int32, -5, diagnostic);
            CHECK(!panicEmit && panicEmit.Code() == ErrorCode::InvalidState);
            ++extraFaultCount;
        } else {
            return true;
        }
        CHECK(first == das.Resolve(left) && second == das.Resolve(right));
        CHECK(&first->Program() == old && &second->Program() == old && das.ConnectionCount() == 1);
        CHECK(Snapshot(after) && before.Same(after));
        return true;
    }

bool Step(WorldManager& worlds, unsigned tick, bool recovery, bool emitOutput, bool extraFaults,
          uint64_t& extraFaultCount) {
        if (recovery && (tick == 4 || tick == 9)) {
            CHECK(Inject(tick, emitOutput));
        }
        if (extraFaults) {
            CHECK(InjectExtraFaults(tick, extraFaultCount));
        }
        const auto inputs = sceneTime.Log().Commands();
        CHECK(inputs.Size() == kTicks && inputs[tick - 1].targetTick == tick);
        const int32_t delta = inputs[tick - 1].amount;
        auto* a = pool.Get(actor.local);
        auto* b = pool.Get(peer.local);
        CHECK(a && b);
        const int32_t expected = a->value + scene.Data(actor.local)->score + delta;
        const auto result = das.Resolve(left)->Call(delta, diagnostic);
        CHECK(result && result.Value() == expected && diagnostic.error.IsOk());
        const int32_t signalValue = result.Value() % 7 + 1;
        const auto delivered = das.Emit(actor, kSignal, Kind::Int32, signalValue, diagnostic);
        CHECK(delivered && delivered.Value() == 1 && diagnostic.error.IsOk());
        const auto& receiver = das.Resolve(right)->State();
        const int32_t response = b->value + signalValue + scene.Data(peer.local)->score;
        CHECK(receiver.fields[1].id == 7 && receiver.fields[1].value == response);
        CHECK(receiver.fields[0].value == static_cast<int32_t>(tick));
        CHECK(das.Resolve(left)->State().fields[0].value == static_cast<int32_t>(tick));
        const int32_t increment = response % 13 + delta;
        const int32_t prior = mock.Resolve(other)->State().fields[0].value;
        const auto score = mock.Resolve(other)->Call(increment, diagnostic);
        CHECK(score && score.Value() == prior + increment);
        a->value = result.Value();
        b->value = response;
        ++a->dirty;
        ++b->dirty;
        // Feed the second world's script result back into next tick's host read.
        auto ticket = worlds.Request(actor, das.Resolve(left)->Program().version);
        CHECK(ticket);
        ticket.Value().score = score.Value() % 5;
        CHECK(worlds.Complete(ticket.Value()));
        CHECK(scene.SetLocal(actor.local, {1, 0, static_cast<float>(result.Value()), 0, 1, static_cast<float>(delta)}));
        CHECK(scene.SetLocal(peer.local, {1, 0, 0, 0, 1, static_cast<float>(response)}));
        CHECK(mirror.SetLocal(partner.local, {1, 0, static_cast<float>(score.Value()), 0, 1, 0}));
        if (tick % 4 == 1) {
            auto spawn = scene.Spawn({81, 100 + tick}, {delta});
            CHECK(spawn && (!temporary.IsValid() || (spawn.Value().Index() == temporary.Index() &&
                                                     spawn.Value().Generation() != temporary.Generation())));
            temporary = spawn.Value();
            CHECK(pool.Add(temporary, {}));
        }
        CHECK(pool.Get(temporary));
        pool.Get(temporary)->value += delta;
        ++pool.Get(temporary)->dirty;
        if (tick % 4 == 0) {
            CHECK(pool.Remove(temporary) && scene.Destroy({scene.Key(), temporary}));
        } else {
            CHECK(scene.DeferParent({scene.Key(), temporary}, tick % 2 ? peer : actor));
        }
        CHECK(sceneTime.StepFixedTicks(scene, 1) && mirrorTime.StepFixedTicks(mirror, 1));
        CHECK(sceneTime.State().tick == tick && sceneTime.State().consumed == tick &&
              sceneTime.State().delivered == tick - 1 && sceneTime.Facts().Size() == 1 &&
              sceneTime.Facts()[0].amount == delta && !sceneTime.FailedTick());
        CHECK(mirrorTime.State().tick == tick && mirrorTime.State().total == sceneTime.State().total);
        if (tick % 4 == 0) {
            CHECK(!scene.Entities().IsAlive(temporary) && !pool.Get(temporary));
        } else {
            const auto* node = scene.Tree().Get(temporary);
            CHECK(node && !node->dirty && node->parent == (tick % 2 ? peer.local : actor.local));
        }
        return true;
    }
};

bool RunSingleReplay(AllocatorContext allocator, bool recovery, uint64_t sessionId, uint64_t worldGenStart,
                     bool emitOutput, bool extraFaults, Array<Image>& outTicks, uint64_t& outFinalHash,
                     uint64_t& extraFaultCount) {
    outTicks.Clear();
    CHECK(outTicks.Reserve(kTicks));
    DaScriptLanguage language(allocator);
    MockLanguage mock;
    ScriptServer server;
    CHECK(mock.Initialize() && server.Register(language) && server.Register(mock));
    CHECK(server.Register(language).Code() == ErrorCode::AlreadyExists);
    WorldManager worlds(allocator, sessionId, worldGenStart);
    const auto primary = worlds.Create();
    const auto retired = worlds.Create();
    CHECK(primary && retired && worlds.Stop(retired.Value()));
    const auto secondary = worlds.Create();
    CHECK(secondary && secondary.Value() != retired.Value() && !worlds.Find(retired.Value()));
    CHECK((primary.Value() >> 16) > UINT32_MAX && (secondary.Value() >> 16) > UINT32_MAX);
    CHECK(!worlds.Find(static_cast<uint32_t>(primary.Value())));
    outFinalHash = 0;
    {
        Replay replay(allocator, worlds, server, *worlds.Find(primary.Value()), *worlds.Find(secondary.Value()));
        CHECK(replay.Start() && mock.Outstanding() == 1 && language.ActiveContextCount() == 1u);
        // Active contexts must block both server unregister and language Shutdown fail-closed.
        CHECK(server.Unregister(language.Id()).Code() == ErrorCode::InvalidState);
        CHECK(language.Shutdown().Code() == ErrorCode::InvalidState);
        for (unsigned tick = 1; tick <= kTicks; ++tick) {
            CHECK(replay.Step(worlds, tick, recovery, emitOutput, extraFaults, extraFaultCount));
            Image image;
            CHECK(replay.Snapshot(image));
            if (emitOutput) {
                outFinalHash = image.Print(tick);
            } else {
                outFinalHash = Fnv1a64(image.bytes, image.size);
            }
            CHECK(outTicks.TryPushBack(image));
        }
    }
    CHECK(language.ActiveContextCount() == 0u && language.Shutdown().IsOk());
    CHECK(!mock.Outstanding() && server.Unregister(mock.Id()) && server.Unregister(language.Id()));
    CHECK(worlds.Stop(primary.Value()) && worlds.Stop(secondary.Value()));
    return true;
}

bool RunScriptCoreInvariants(AllocatorContext allocator) {
    // 1. ScriptStateBlock::Validate & ScriptSnapshot negative / rollback checks.
    {
        ScriptStateBlock invalidZeroGuid{0, 1, {{7, 0, Save}}};
        CHECK(invalidZeroGuid.Validate().Code() == ErrorCode::InvalidArgument);
        ScriptStateBlock dupField{501, 2, {{7, 0, Save}, {7, 1, Save}}};
        CHECK(dupField.Validate().Code() == ErrorCode::InvalidArgument);
        ScriptStateBlock opaqueField{501, 1, {{7, 0, Save, Kind::Opaque}}};
        ScriptSnapshot snap{};
        CHECK(Capture(opaqueField, snap).Code() == ErrorCode::IncompatibleContent);

        ScriptStateBlock good{501, 2, {{17, 11, Observe}, {7, 22, Save}}};
        CHECK(Capture(good, snap));
        // Wrong typeGuid rejected without mutating target block.
        ScriptSnapshot badGuid = snap;
        badGuid.typeGuid = 999u;
        ScriptStateBlock target{501, 2, {{17, 1, Observe}, {7, 2, Save}}};
        CHECK(Restore(badGuid, target).Code() == ErrorCode::IncompatibleContent);
        CHECK(target.fields[0].value == 1 && target.fields[1].value == 2);
        // Unsorted snapshot IDs rejected without mutating target block.
        ScriptSnapshot unsorted = snap;
        auto tmp = unsorted.entries[0];
        unsorted.entries[0] = unsorted.entries[1];
        unsorted.entries[1] = tmp;
        CHECK(Restore(unsorted, target).Code() == ErrorCode::IncompatibleContent);
        CHECK(target.fields[0].value == 1 && target.fields[1].value == 2);
    }

    // 2. Replay wire malformed rejection (version mismatch & truncated payload).
    {
        ReplayHeader hdr{};
        hdr.seed = 0xf042026;
        InputLog log(hdr);
        CHECK(log.Record({1u, 2u, 1u, 5}) && log.Record({2u, 2u, 2u, 8}));
        auto wire = scene::RecordReplay(log, allocator);
        CHECK(wire);
        ReplayHeader wrongSeed = hdr;
        wrongSeed.seed ^= 1u;
        CHECK(scene::LoadReplay(wire.Value().AsSpan(), wrongSeed).Code() == ErrorCode::VersionMismatch);
        CHECK(scene::LoadReplay(wire.Value().AsSpan().First(wire.Value().Size() - 3u), hdr).Code() ==
              ErrorCode::InvalidEncoding);
    }

    // 3. Migration::AddDefaults schema evolution, detach/reuse generation bump, signal pruning,
    //    and JSON snapshot Encode/Restore roundtrip + malformed JSON rollback with 0 leaks.
    {
        DaScriptLanguage language(allocator);
        ScriptServer server;
        CHECK(server.Register(language));
        WorldManager worlds(allocator, 20261224, (UINT64_C(7) << 32) + 3);
        auto wk = worlds.Create();
        CHECK(wk);
        SceneWorld* world = worlds.Find(wk.Value());
        auto e1 = world->Spawn({91, 1}, {10});
        auto e2 = world->Spawn({91, 2}, {20});
        CHECK(e1 && e2);
        EntityRef ref1{wk.Value(), e1.Value()};
        EntityRef ref2{wk.Value(), e2.Value()};
        {
            ScriptGroup grp(server, worlds, wk.Value());
            ScriptDiagnostic diag{};
            ScriptAsset v1{901, 1, "res://evolve.das", kScript, {601, 2, {{17, 0, Observe}, {7, 0, Save}}}};
            CHECK(grp.Load(v1, diag));
            auto s1 = grp.Attach(ref1);
            auto s2 = grp.Attach(ref2);
            CHECK(s1 && s2 && grp.Connect(ref1, kSignal, s2.Value(), {}));
            auto call1 = grp.Resolve(s1.Value())->Call(4, diag);
            CHECK(call1 && call1.Value() == 14);

            // Detach s2 -> connection pruned, stale slot rejected, re-attach bumps generation.
            CHECK(grp.Detach(s2.Value()) && grp.Resolve(s2.Value()) == nullptr && grp.ConnectionCount() == 0u);
            auto s2Re = grp.Attach(ref2);
            CHECK(s2Re && s2Re.Value().index == s2.Value().index && s2Re.Value().generation != s2.Value().generation);

            // Valid Migration::AddDefaults adds field 99 with default=5 while preserving field 7 == 14!
            ScriptAsset v2{901, 1, "res://evolve.das", kSchemaV2,
                           {601, 3, {{17, 0, Observe}, {7, 0, Save}, {99, 5, Save}}}};
            CHECK(grp.Load(v2, diag, Migration::AddDefaults));
            CHECK(grp.Resolve(s1.Value())->Program().version == 2u);
            CHECK(grp.Resolve(s1.Value())->State().fields[1].value == 14);
            CHECK(grp.Resolve(s1.Value())->State().fields[2].value == 5);
            auto call2 = grp.Resolve(s1.Value())->Call(3, diag);
            CHECK(call2 && call2.Value() == 22);
        }
        // JSON snapshot Encode -> malformed rollback -> valid Restore -> Canonical equality.
        auto before = scene::Canonical(*world, allocator);
        auto json = scene::Encode(*world, allocator);
        CHECK(before && json);
        CHECK(worlds.Restore(wk.Value(), "{\"schema\":99,\"entities\":[]}").Code() == ErrorCode::VersionMismatch);
        auto afterFail = scene::Canonical(*world, allocator);
        CHECK(afterFail);
        auto failDiff = scene::Compare(before.Value().AsSpan(), afterFail.Value().AsSpan());
        CHECK(failDiff && !failDiff.Value().HasValue());
        auto nextWk = worlds.Restore(wk.Value(), json.Value().View());
        CHECK(nextWk && nextWk.Value() != wk.Value() && !worlds.Find(wk.Value()));
        auto afterOk = scene::Canonical(*worlds.Find(nextWk.Value()), allocator);
        CHECK(afterOk);
        auto okDiff = scene::Compare(before.Value().AsSpan(), afterOk.Value().AsSpan());
        CHECK(okDiff && !okDiff.Value().HasValue());
        CHECK(worlds.Stop(nextWk.Value()) && language.Shutdown() && server.Unregister(language.Id()));
    }
    return true;
}

bool RunReplay(AllocatorContext allocator, bool recovery) {
    Array<Image> run1(allocator);
    Array<Image> run2(allocator);
    Array<Image> run3(allocator);
    uint64_t hash1 = 0;
    uint64_t hash2 = 0;
    uint64_t hash3 = 0;
    uint64_t extraFaults = 0;

    // Pass 1: primary replay emitting exact verify_fuzz04.py TICK / RECOVER contract lines.
    CHECK(RunSingleReplay(allocator, recovery, 20261215, (UINT64_C(1) << 32) + 7, true, false, run1, hash1,
                          extraFaults));
    // Pass 2: independent cross-run replay with distinct session & WorldKey generation proving determinism.
    CHECK(RunSingleReplay(allocator, recovery, 99887766, (UINT64_C(3) << 32) + 99, false, false, run2, hash2,
                          extraFaults));
    // Pass 3: independent replay with expanded fault-injection (syntax, missing export, schema, signal, panic).
    CHECK(RunSingleReplay(allocator, true, 77665544, (UINT64_C(5) << 32) + 123, false, true, run3, hash3, extraFaults));

    CHECK(run1.Size() == kTicks && run2.Size() == kTicks && run3.Size() == kTicks);
    CHECK(hash1 == hash2 && hash1 == hash3);
    for (unsigned i = 0; i < kTicks; ++i) {
        CHECK(run1.Data()[i].Same(run2.Data()[i]) && run1.Data()[i].Same(run3.Data()[i]));
    }
    CHECK(extraFaults == 5u);
    CHECK(RunScriptCoreInvariants(allocator));

    printf("FUZZ04_CHECKS mode=%s runs=3 cross_run_ticks=%u extra_faults=%llu checks=%llu\n",
           recovery ? "recovery" : "baseline", kTicks, static_cast<unsigned long long>(extraFaults),
           static_cast<unsigned long long>(g_checks));
    printf("FINAL ticks=%u fnv=%016llx\n", kTicks, static_cast<unsigned long long>(hash1));
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        return 2;
    }
    nova::HeapAllocator heap;
    bool ok = false;
    if (!strcmp(argv[1], "baseline") || !strcmp(argv[1], "recovery")) {
        ok = RunReplay(heap.Context(), !strcmp(argv[1], "recovery"));
    } else {
        const unsigned sizes[] = {1000, 10000, 20000, 50000};
        for (unsigned size : sizes) {
            char key[12]{};
            snprintf(key, sizeof(key), "%u", size);
            if (!strcmp(argv[1], key)) {
                ok = Benchmark(size, heap.Context());
                break;
            }
        }
    }
    printf("ALLOC count=%llu bytes=%llu invalid=%llu cross=%llu\n",
           static_cast<unsigned long long>(heap.ActiveCount()), static_cast<unsigned long long>(heap.ActiveBytes()),
           static_cast<unsigned long long>(heap.InvalidDeallocationCount()),
           static_cast<unsigned long long>(heap.CrossContextDeallocationCount()));
    return ok && !heap.ActiveCount() && !heap.ActiveBytes() && !heap.InvalidDeallocationCount() &&
                   !heap.CrossContextDeallocationCount() ? 0 : 1;
}
