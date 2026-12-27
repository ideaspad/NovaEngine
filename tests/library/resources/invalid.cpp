#include "project/io.hpp"

#include <nova/services.hpp>

#include <stdio.h>
#include <string.h>

namespace nova::resources {
namespace {
constexpr uint64_t kService = 1;
constexpr uint64_t kBlade = 0xc300000000000012ULL;
constexpr uint64_t kMain = 0xc300000000000021ULL;

struct Diagnostic {
    const char* name;
    Fault fault;
    Status status = Status::Invalid;
};
constexpr Diagnostic kDiagnostics[] = {
    {"Version", Fault::Version, Status::Incompatible},
    {"Missing", Fault::Missing, Status::Unavailable},
    {"Truncated", Fault::Truncated},
    {"Trailing", Fault::Trailing},
    {"Digest", Fault::Digest},
    {"Json", Fault::Json},
    {"Catalog", Fault::Catalog},
    {"Graph", Fault::Graph},
    {"Pack", Fault::Pack},
    {"Block", Fault::Block},
    {"Type", Fault::Type},
    {"Key", Fault::Key},
    {"LocalId", Fault::LocalId},
};

bool Consume(const char*& cursor, const char* token) noexcept {
    const size_t length = strlen(token);
    if (strncmp(cursor, token, length) != 0 || cursor[length] != '-') {
        return false;
    }
    cursor += length + 1;
    return true;
}

// The case label is external to the delivery. Never read the expected result
// from a file whose contents are under test.
bool Matches(const char* directory, const Result& result) noexcept {
    const char* cursor = directory;
    for (const char* p = directory; *p; ++p) {
        if (*p == '/' || *p == '\\') {
            cursor = p + 1;
        }
    }
    bool matched = false;
    for (const Diagnostic& d : kDiagnostics) {
        if (Consume(cursor, d.name)) {
            matched = result.status == d.status && result.fault == d.fault;
            break;
        }
    }
    if (!matched) {
        return false;
    }
    File file = File::None;
    if (Consume(cursor, "Delivery")) {
        file = File::Delivery;
    } else if (Consume(cursor, "Catalog")) {
        file = File::Catalog;
    } else if (Consume(cursor, "Startup")) {
        file = File::Startup;
    }
    if (file == File::None || file != result.file) {
        return false;
    }
    if (Consume(cursor, "x")) {
        return *cursor != 0;
    }
    if (*cursor < '0' || *cursor > '9') {
        return false;
    }
    uint64_t offset = 0;
    while (*cursor >= '0' && *cursor <= '9') {
        offset = offset * 10 + static_cast<uint64_t>(*cursor - '0');
        if (offset > UINT32_MAX) {
            return false;
        }
        ++cursor;
    }
    if (*cursor != '-' || !cursor[1] || offset != result.offset) {
        return false;
    }
    // Both V05 and Halo put an 80-byte texture after the 80-byte header.
    if (result.fault == Fault::Block || result.fault == Fault::Digest) {
        return result.guid == (offset < 160 ? kBlade : kMain);
    }
    return true;
}

bool Unused(const sample::Files& files) noexcept {
    return files.refs.load() == 0 && files.retains.load() == files.releases.load();
}

bool Untouched(const sample::Files& files) noexcept {
    const sample::Counts count = files.Count(File::OnDemand);
    return count.sizes == 0 && count.reads == 0;
}

bool VerifyRecovery(Store& store, const MountInput& input, RuntimeToken runtime) noexcept {
    MountInfo mounted{};
    const Result restored = Mount(store, input, mounted);
    if (restored.status != Status::Ok || mounted.version.runtime != runtime || mounted.delivery != input.delivery ||
        mounted.compatibility != input.compatibility || mounted.target != input.target ||
        mounted.profile != input.profile || mounted.abi != input.abi || !mounted.startup) {
        fprintf(stderr, "recovery status=%u fault=%u file=%u offset=%llu\n", static_cast<unsigned>(restored.status),
                static_cast<unsigned>(restored.fault), static_cast<unsigned>(restored.file),
                static_cast<unsigned long long>(restored.offset));
        return false;
    }
    MountInfo current{};
    if (Current(store, current).status != Status::Ok || current.version != mounted.version) {
        return false;
    }
    const Key key{kBlade, 0, 0, Kind::Texture, 0};
    Lease lease{};
    if (Acquire(store, key, mounted.version, lease).status != Status::Ok) {
        return false;
    }
    View view{};
    const bool readable = Read(store, lease, view).status == Status::Ok && view.pixels && view.width == 2 &&
                          view.height == 2 && view.bytes >= 4 && view.data && memcmp(view.data, "NBL1", 4) == 0;
    return Release(store, lease).status == Status::Ok && readable;
}

bool TestPair(const char* const* args) noexcept {
    sample::Files badFiles{};
    sample::Files goodFiles{};
    MountInput bad{};
    MountInput good{};
    if (!sample::Parse(args, badFiles, bad) || !sample::Parse(args + 6, goodFiles, good)) {
        fprintf(stderr, "bad arguments for %s\n", args[0]);
        return false;
    }
    modules::ServiceSet services;
    ServiceConfig config{};
    config.supports = sample::Supports;
    const modules::Service service{kService, nullptr, 0, &config, ResourceService};
    modules::ServicePath path{};
    RuntimeToken runtime{};
    if (services.Create(&service, 1, path, runtime) != Status::Ok) {
        return false;
    }
    bool ok = Start(runtime) == Status::Ok && services.Query(runtime, kService) == Status::Ok && config.store;
    if (ok) {
        Store& store = *config.store;
        MountInfo output{};
        const Result rejected = Mount(store, bad, output);
        MountInfo current{};
        Stats stats{};
        const bool empty = Current(store, current).status != Status::Ok && Inspect(store, stats).status == Status::Ok &&
                           !stats.active && !stats.retired && !stats.reserved && !stats.scratch && !stats.fixed &&
                           !stats.readers && !stats.work && !stats.receipts && Unused(badFiles) && Untouched(badFiles);
        const bool diagnostic = Matches(args[0], rejected);
        if (!empty || !diagnostic) {
            fprintf(stderr, "%s empty=%d status=%u fault=%u file=%u guid=%llx offset=%llu\n", args[0], empty,
                    static_cast<unsigned>(rejected.status), static_cast<unsigned>(rejected.fault),
                    static_cast<unsigned>(rejected.file), static_cast<unsigned long long>(rejected.guid),
                    static_cast<unsigned long long>(rejected.offset));
        }
        // Reuse this very Store. Resetting the service here would hide partial mounts.
        const bool recovered = empty && VerifyRecovery(store, good, runtime) && Untouched(goodFiles);
        ok = diagnostic && recovered;
    }
    const Status stop = RequestStop(runtime);
    const Status pumped = Pump(runtime);
    RuntimeInfo info{};
    const Status queried = QueryRuntime(runtime, info);
    const Status released = nova::Release(runtime);
    return ok && stop == Status::Ok && pumped == Status::Ok && queried == Status::Ok &&
           info.state == RuntimeState::Stopped && info.firstError == Status::Ok && info.cleanupError == Status::Ok &&
           released == Status::Ok && !config.store && Unused(badFiles) && Unused(goodFiles);
}
} // namespace
} // namespace nova::resources

int main(int argc, char** argv) {
    if (argc < 13 || (argc - 1) % 12 != 0) {
        fprintf(stderr, "Expected pairs of six delivery arguments\n");
        return 2;
    }
    int failures = 0;
    for (int i = 1; i < argc; i += 12) {
        if (!nova::resources::TestPair(argv + i)) {
            fprintf(stderr, "invalid failed: %s\n", argv[i]);
            ++failures;
        }
    }
    if (failures) {
        return 1;
    }
    printf("cases=%d invalid=ok\n", (argc - 1) / 12);
    return 0;
}
