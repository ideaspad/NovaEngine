#include "project/io.hpp"

#include <nova/services.hpp>

#include <stdio.h>
#include <string.h>

namespace {
using namespace nova;
using namespace nova::resources;

#define NOVA_REQUIRE(expr)                                                                                             \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            fprintf(stderr, "catalog.cpp(%d): %s\n", __LINE__, #expr);                                                 \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)

bool Expect(Result result, Status status = Status::Ok, Fault fault = Fault::None) {
    if (result.status == status && result.fault == fault) {
        return true;
    }
    fprintf(stderr, "status/fault=%u/%u expected=%u/%u file=%u guid=%016llx offset=%llu\n",
            static_cast<unsigned>(result.status), static_cast<unsigned>(result.fault), static_cast<unsigned>(status),
            static_cast<unsigned>(fault), static_cast<unsigned>(result.file),
            static_cast<unsigned long long>(result.guid), static_cast<unsigned long long>(result.offset));
    return false;
}

constexpr Key kBlade{0xc300000000000012ull, 0, 0, Kind::Texture};
constexpr Key kMain{0xc300000000000021ull, 0, 0, Kind::Prefab};
constexpr Key kPreview{0xc300000000000022ull, 0, 0, Kind::Prefab};
constexpr Key kAlt{0xc300000000000011ull, 0, 0, Kind::Texture};
constexpr Key kSpare{0xc300000000000090ull, 0, 0, Kind::Texture};
constexpr Key kJoin{0xc300000000000002ull, 0, 0, Kind::Prefab};
constexpr Key kTop{0xc300000000000001ull, 0, 0, Kind::Prefab};
constexpr uint64_t kSampleCount = 0xf100000000001005ull;
constexpr uint64_t kHalo = 0xa001002003004005ull;

enum class Project { Base, Zero, Rich, Halo, Empty, OnlyDemand, Five };

struct Fixture {
    const char* name;
    Project project;
    uint32_t startup;
    uint32_t demand;
    uint32_t payload;
};

// Expected NBL1 payloads exclude the 80-byte NPK1 header, even for empty groups.
constexpr Fixture kFixtures[] = {{"v05", Project::Base, 2, 1, 184},   {"v05zero", Project::Zero, 2, 1, 184},
                                 {"rich", Project::Rich, 5, 2, 1592}, {"halo", Project::Halo, 2, 1, 264},
                                 {"empty", Project::Empty, 0, 0, 0},  {"onlyDemand", Project::OnlyDemand, 0, 3, 0},
                                 {"five", Project::Five, 6, 0, 600}};

struct Schema {
    uint32_t counts = 0;
    uint32_t empty = 0;
    uint32_t halos = 0;
    bool rejectEmpty = false;

    static bool Validate(void* context, uint64_t type, const FieldSpec* fields, uint32_t count) noexcept {
        Schema& schema = *static_cast<Schema*>(context);
        if (!sample::Supports(nullptr, type, fields, count)) {
            return false;
        }
        if (type == kHalo) {
            ++schema.halos;
            return count == 2 && fields && fields[0].id == 1 && fields[0].kind == Kind::Texture && fields[1].id == 2 &&
                   fields[1].kind == Kind::Float32 && fields[1].bits == 0x3e800000u;
        }
        if (type != kSampleCount) {
            return false;
        }
        if (!count) {
            ++schema.empty;
            return !schema.rejectEmpty;
        }
        // Values are exact data, including the first integer beyond float32's contiguous range.
        constexpr uint32_t expected[] = {0, 16777217, UINT32_MAX};
        if (count != 1 || !fields || fields[0].id != 5 || fields[0].kind != Kind::UInt32 || schema.counts >= 3 ||
            fields[0].bits != expected[schema.counts]) {
            return false;
        }
        ++schema.counts;
        return true;
    }
};

struct Host {
    modules::ServiceSet services;
    RuntimeToken token{};
    Schema schema{};
    ServiceConfig config{};

    bool Open(bool withSchema = true) {
        config.context = &schema;
        config.supports = withSchema ? Schema::Validate : nullptr;
        const modules::Service service{1, nullptr, 0, &config, ResourceService};
        modules::ServicePath path{};
        NOVA_REQUIRE(services.Create(&service, 1, path, token) == Status::Ok);
        NOVA_REQUIRE(Start(token) == Status::Ok && config.store && services.Query(token, 1) == Status::Ok);
        return true;
    }

    bool Close(const sample::Files& files) {
        NOVA_REQUIRE(RequestStop(token) == Status::Ok && Pump(token) == Status::Ok && !config.store);
        NOVA_REQUIRE(Release(token) == Status::Ok && !files.refs && files.retains.load() == files.releases.load());
        return true;
    }
};

bool Rejected(Host& host, const sample::Files& files, const MountInput& input, Status status, Fault fault, File file) {
    Store& store = *host.config.store;
    MountInfo info{};
    const Result result = Mount(store, input, info);
    NOVA_REQUIRE(Expect(result, status, fault) && result.file == file);
    NOVA_REQUIRE(Current(store, info).status != Status::Ok);
    NOVA_REQUIRE(!files.refs && files.retains.load() == files.releases.load());
    Stats stats{};
    NOVA_REQUIRE(Expect(Inspect(store, stats)) && !stats.active && !stats.reserved && !stats.scratch && !stats.readers);
    return true;
}

bool CheckPins(Host& host, sample::Files& files, const MountInput& valid) {
    MountInput bad = valid;
    bad.delivery.bytes[31] ^= 1;
    NOVA_REQUIRE(Rejected(host, files, bad, Status::Invalid, Fault::Digest, File::Delivery));
    bad = valid;
    bad.target = valid.target == Target::Windows ? Target::Web : Target::Windows;
    NOVA_REQUIRE(Rejected(host, files, bad, Status::Incompatible, Fault::Version, File::Delivery));
    bad = valid;
    bad.profile = valid.profile == Profile::Development ? Profile::Shipping : Profile::Development;
    NOVA_REQUIRE(Rejected(host, files, bad, Status::Incompatible, Fault::Version, File::Delivery));
    bad = valid;
    ++bad.abi;
    NOVA_REQUIRE(Rejected(host, files, bad, Status::Incompatible, Fault::Version, File::Delivery));
    bad = valid;
    bad.compatibility.bytes[31] ^= 1;
    NOVA_REQUIRE(Rejected(host, files, bad, Status::Incompatible, Fault::Version, File::Delivery));
    NOVA_REQUIRE(!files.Count(File::Catalog).reads && !files.Count(File::Startup).reads);
    constexpr File required[] = {File::Delivery, File::Catalog, File::Startup};
    for (File file : required) {
        files.missing = file;
        NOVA_REQUIRE(Rejected(host, files, valid, Status::Unavailable, Fault::Missing, file));
    }
    files.missing = File::None;
    files.shortRead = File::Startup;
    NOVA_REQUIRE(Rejected(host, files, valid, Status::Invalid, Fault::Truncated, File::Startup));
    files.shortRead = File::None;
    files.corrupt = File::Catalog;
    NOVA_REQUIRE(Rejected(host, files, valid, Status::Invalid, Fault::Digest, File::Catalog));
    files.corrupt = File::None;
    puts("Rejected five bad pins, three missing files, short startup and corrupt catalog before publication");
    return true;
}

bool CheckEntry(Store& store, const Version& version, const char* name, const Key& expected, File pack, uint32_t offset,
                uint32_t bytes, Key first = {}, Key second = {}) {
    Key key{};
    NOVA_REQUIRE(Expect(ResolveKey(store, name, static_cast<uint32_t>(strlen(name)), expected.type, key)));
    NOVA_REQUIRE(key == expected);
    Description desc{};
    NOVA_REQUIRE(Expect(Describe(store, expected, desc)));
    NOVA_REQUIRE(desc.key == key && desc.pack == pack && desc.offset == offset && desc.bytes == bytes);
    NOVA_REQUIRE(desc.block != Digest{} && desc.resident == (pack == File::Startup));
    const uint32_t count = second.guid ? 2u : first.guid ? 1u : 0u;
    NOVA_REQUIRE(desc.dependencies == count);
    Key dependency{};
    for (uint32_t i = 0; i < count; ++i) {
        NOVA_REQUIRE(Expect(Dependency(store, key, i, dependency)) && dependency == (i ? second : first));
    }
    NOVA_REQUIRE(Expect(Dependency(store, key, count, dependency), Status::Invalid, Fault::Argument));
    NOVA_REQUIRE(Expect(Dependency(store, key, UINT32_MAX, dependency), Status::Invalid, Fault::Argument));
    Lease lease{};
    if (!desc.resident) {
        NOVA_REQUIRE(Expect(Acquire(store, key, version, lease), Status::Unavailable, Fault::NotResident));
        NOVA_REQUIRE(lease == Lease{});
        return true;
    }
    NOVA_REQUIRE(Expect(Acquire(store, key, version, lease)));
    View view{};
    NOVA_REQUIRE(Expect(Read(store, lease, view)));
    const bool valid = view.data && view.bytes == bytes && memcmp(view.data, "NBL1", 4) == 0;
    NOVA_REQUIRE(Expect(Release(store, lease)) && lease == Lease{} && valid);
    return true;
}

bool CheckGraph(Store& store, const Version& version, Project project) {
    if (project == Project::Empty) {
        Key missing{};
        return Expect(ResolveKey(store, "game:gear/blade", 15, Kind::Texture, missing), Status::Invalid, Fault::Key);
    }
    if (project == Project::Rich) {
        // Twelve texture fields on main collapse to a single direct block edge.
        NOVA_REQUIRE(CheckEntry(store, version, "game:gear/alt", kAlt, File::Startup, 80, 80));
        NOVA_REQUIRE(CheckEntry(store, version, "game:gear/sword", kBlade, File::Startup, 160, 176));
        NOVA_REQUIRE(CheckEntry(store, version, "game:gear/blade", kBlade, File::Startup, 160, 176));
        NOVA_REQUIRE(CheckEntry(store, version, "game:gear/blade-old", kBlade, File::Startup, 160, 176));
        NOVA_REQUIRE(CheckEntry(store, version, "game:unit/main", kMain, File::Startup, 336, 1000, kBlade));
        NOVA_REQUIRE(CheckEntry(store, version, "game:unit/preview", kPreview, File::Startup, 1336, 168, kAlt, kBlade));
        NOVA_REQUIRE(CheckEntry(store, version, "game:unit/join", kJoin, File::Startup, 1504, 168, kMain, kPreview));
        NOVA_REQUIRE(CheckEntry(store, version, "game:gear/spare", kSpare, File::OnDemand, 80, 80));
        NOVA_REQUIRE(CheckEntry(store, version, "game:unit/top", kTop, File::OnDemand, 160, 168, kJoin, kMain));
        return true;
    }
    const bool demand = project == Project::OnlyDemand;
    const File pack = demand ? File::OnDemand : File::Startup;
    NOVA_REQUIRE(CheckEntry(store, version, "game:gear/blade", kBlade, pack, 80, 80));
    if (project == Project::Five) {
        Key prior = kBlade;
        char name[] = "game:unit/level-1";
        for (uint32_t i = 0; i < 5; ++i) {
            const Key next{0xc300000000000031ull + i, 0, 0, Kind::Prefab};
            name[sizeof(name) - 2] = static_cast<char>('1' + i);
            NOVA_REQUIRE(CheckEntry(store, version, name, next, File::Startup, 160 + 104 * i, 104, prior));
            prior = next;
        }
        return true;
    }
    const uint32_t mainBytes = project == Project::Halo ? 184 : 104;
    NOVA_REQUIRE(CheckEntry(store, version, "game:unit/main", kMain, pack, 160, mainBytes, kBlade));
    NOVA_REQUIRE(
        CheckEntry(store, version, "game:unit/preview", kPreview, File::OnDemand, demand ? 264 : 80, 104, kBlade));
    return true;
}

bool CheckNames(Store& store) {
    Key found{};
    // This is a bounded byte range. Its immediate successor is neither part of the key nor a NUL.
    constexpr char text[] = "game:gear/blade!ignored";
    constexpr uint32_t size = sizeof("game:gear/blade") - 1;
    NOVA_REQUIRE(Expect(ResolveKey(store, text, size - 1, Kind::Texture, found), Status::Invalid, Fault::Key));
    NOVA_REQUIRE(Expect(ResolveKey(store, text, size + 1, Kind::Texture, found), Status::Invalid, Fault::Key));
    NOVA_REQUIRE(
        Expect(ResolveKey(store, "game:gear/blade", size + 1, Kind::Texture, found), Status::Invalid, Fault::Key));
    NOVA_REQUIRE(Expect(ResolveKey(store, "game:gear/Blade", size, Kind::Texture, found), Status::Invalid, Fault::Key));
    NOVA_REQUIRE(Expect(ResolveKey(store, text, size, Kind::Prefab, found), Status::Invalid, Fault::Type));
    NOVA_REQUIRE(Expect(ResolveKey(store, text, size, Kind::Texture, found)) && found == kBlade);

    Description desc{};
    Key bad = kBlade;
    bad.variant = 1;
    NOVA_REQUIRE(Expect(Describe(store, bad, desc), Status::Invalid, Fault::Variant));
    bad = kBlade;
    bad.type = Kind::Prefab;
    NOVA_REQUIRE(Expect(Describe(store, bad, desc), Status::Invalid, Fault::Type));
    bad = kBlade;
    bad.localId = 7;
    NOVA_REQUIRE(Expect(Describe(store, bad, desc), Status::Invalid, Fault::LocalId));
    bad.hasLocalId = 2;
    NOVA_REQUIRE(Expect(Describe(store, bad, desc), Status::Invalid, Fault::LocalId));
    bad = kMain;
    bad.hasLocalId = 1;
    NOVA_REQUIRE(Expect(Describe(store, bad, desc), Status::Invalid, Fault::LocalId));
    NOVA_REQUIRE(Expect(Describe(store, kBlade, desc)) && desc.key == kBlade);
    return true;
}

struct Slice {
    uint64_t id;
    uint32_t x;
    uint32_t y;
};

bool CheckSlice(Store& store, const Version& version, const View& image, Slice slice) {
    const Key key{kBlade.guid, slice.id, 1, Kind::Texture};
    Description desc{};
    NOVA_REQUIRE(Expect(Describe(store, key, desc)) && desc.key == key && desc.resident);
    Lease lease{};
    NOVA_REQUIRE(Expect(Acquire(store, key, version, lease)) && lease.key == key);
    View view{};
    NOVA_REQUIRE(Expect(Read(store, lease, view)));
    const bool same = view.data == image.data && view.pixels == image.pixels && view.bytes == image.bytes;
    NOVA_REQUIRE(Expect(Release(store, lease)));
    NOVA_REQUIRE(same && view.width == 2 && view.height == 2 && view.x == slice.x && view.y == slice.y &&
                 view.sliceWidth == 1 && view.sliceHeight == 1);
    return true;
}

bool CheckSlices(Store& store, const Version& version, Project project) {
    Key missing = kBlade;
    missing.hasLocalId = 1;
    missing.localId = project == Project::Rich ? 9007199254740994ull : (project == Project::Zero ? 7 : 0);
    Description desc{};
    NOVA_REQUIRE(Expect(Describe(store, missing, desc), Status::Invalid, Fault::LocalId));
    Lease whole{};
    NOVA_REQUIRE(Expect(Acquire(store, kBlade, version, whole)));
    View image{};
    NOVA_REQUIRE(Expect(Read(store, whole, image)) && image.pixels && image.width == 2 && image.height == 2 &&
                 image.sliceWidth == 2 && image.sliceHeight == 2);
    NOVA_REQUIRE(image.pixels[0] == 255 && !image.pixels[1] && !image.pixels[2] && image.pixels[3] == 255);
    if (project == Project::Rich) {
        constexpr Slice slices[] = {
            {0, 1, 1}, {7, 0, 0}, {9007199254740992ull, 1, 0}, {9007199254740993ull, 0, 1}, {UINT64_MAX, 1, 1}};
        for (const Slice& slice : slices) {
            NOVA_REQUIRE(CheckSlice(store, version, image, slice));
        }
    } else {
        NOVA_REQUIRE(CheckSlice(store, version, image, {project == Project::Zero ? 0u : 7u, 0, 0}));
    }
    NOVA_REQUIRE(Expect(Release(store, whole)));
    return true;
}

bool CheckMount(Host& host, const MountInput& input, const Fixture& fixture) {
    Store& store = *host.config.store;
    MountInfo info{};
    NOVA_REQUIRE(Expect(Mount(store, input, info)));
    NOVA_REQUIRE(info.target == input.target && info.profile == input.profile && info.abi == input.abi &&
                 info.delivery == input.delivery && info.compatibility == input.compatibility);
    NOVA_REQUIRE(info.buildId != Digest{} && (info.sourceMap != Digest{}) == (info.profile == Profile::Development));
    const Version& version = info.version;
    NOVA_REQUIRE(version.runtime == host.token && version.mount && version.revision != Digest{} && !version.device);
    NOVA_REQUIRE(info.startup == fixture.startup && info.onDemand == fixture.demand &&
                 info.entries == info.startup + info.onDemand);
    MountInfo current{};
    NOVA_REQUIRE(Expect(Mount(store, input, current), Status::Conflict, Fault::Version));
    NOVA_REQUIRE(Expect(Current(store, current)) && current.version == version && current.delivery == info.delivery &&
                 current.buildId == info.buildId && current.compatibility == info.compatibility &&
                 current.sourceMap == info.sourceMap && current.entries == info.entries &&
                 current.startup == info.startup && current.onDemand == info.onDemand &&
                 current.target == info.target && current.profile == info.profile && current.abi == info.abi);
    NOVA_REQUIRE(CheckGraph(store, version, fixture.project));
    if (fixture.project == Project::Base || fixture.project == Project::Zero || fixture.project == Project::Rich) {
        NOVA_REQUIRE(CheckNames(store) && CheckSlices(store, version, fixture.project));
    }
    Stats stats{};
    NOVA_REQUIRE(Expect(Inspect(store, stats)) && stats.active == fixture.payload && !stats.reserved &&
                 !stats.scratch && !stats.retired && !stats.readers && !stats.work && !stats.receipts);
    return true;
}

bool RunFixture(const Fixture& fixture, const char* const* args) {
    sample::Files files{};
    MountInput input{};
    NOVA_REQUIRE(sample::Parse(args, files, input));
    if (fixture.project == Project::Halo) {
        Host absent{};
        NOVA_REQUIRE(absent.Open(false));
        NOVA_REQUIRE(Rejected(absent, files, input, Status::Incompatible, Fault::Type, File::Catalog));
        NOVA_REQUIRE(absent.Close(files));
    }
    Host host{};
    NOVA_REQUIRE(host.Open());
    if (fixture.project == Project::Base) {
        NOVA_REQUIRE(CheckPins(host, files, input));
    } else if (fixture.project == Project::Rich) {
        host.schema.rejectEmpty = true;
        NOVA_REQUIRE(Rejected(host, files, input, Status::Invalid, Fault::Type, File::Catalog));
        NOVA_REQUIRE(host.schema.counts == 3 && host.schema.empty == 1);
        host.schema = {};
    } else if (fixture.project == Project::Empty) {
        files.missing = File::Startup;
        NOVA_REQUIRE(Rejected(host, files, input, Status::Unavailable, Fault::Missing, File::Startup));
    }
    files.missing = File::OnDemand;
    const uint64_t before = files.Count(File::Startup).bytes;
    NOVA_REQUIRE(CheckMount(host, input, fixture));
    NOVA_REQUIRE(files.refs == 1 && files.retains.load() == files.releases.load() + 1);
    NOVA_REQUIRE(host.schema.counts == (fixture.project == Project::Rich ? 3u : 0u));
    NOVA_REQUIRE(host.schema.empty == (fixture.project == Project::Rich ? 1u : 0u));
    NOVA_REQUIRE(host.schema.halos == (fixture.project == Project::Halo ? 1u : 0u));
    NOVA_REQUIRE(host.Close(files));
    const sample::Counts demand = files.Count(File::OnDemand);
    NOVA_REQUIRE(!demand.sizes && !demand.reads && !demand.bytes);
    NOVA_REQUIRE(files.Count(File::Startup).bytes - before == 80 + fixture.payload);
    printf("%s startup=%u demand=%u payload=%u demandReads=0 counts=%u empty=%u halo=%u\n", fixture.name,
           fixture.startup, fixture.demand, fixture.payload, host.schema.counts, host.schema.empty, host.schema.halos);
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 43) {
        fprintf(stderr, "catalog expects seven groups of six arguments\n");
        return 2;
    }
    const char* const* args = argv + 1;
    for (const Fixture& fixture : kFixtures) {
        if (!RunFixture(fixture, args)) {
            fprintf(stderr, "catalog failed at %s\n", fixture.name);
            return 1;
        }
        args += 6;
    }
    puts("catalog=ok");
    return 0;
}
