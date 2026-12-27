#include "test_catalog.hpp"

#include <new>
#include <stdio.h>
#include <string.h>

namespace world_test {
namespace {

using nova::Status;
using nova::world::Binding;
using nova::world::TextureKey;
using nova::world::TextureView;
using nova::world::Version;

// This fixture has one immutable CPU asset. The runner bakes the V05 PNG and
// verifies this revision. Comparing every byte here also detects a changed file
// between preparation and OpenCatalog. Only the bytes read from disk are served.
constexpr TextureKey kBladeKey{0xc300000000000012ull, 7, 1, 0};
constexpr uint8_t kBlade[] = {'N', 'R', 'G', '1', 2,   0, 2, 0,   255, 0, 0, 255,
                              255, 0,   0,   255, 255, 0, 0, 255, 255, 0, 0, 255};
constexpr uint8_t kRevision[] = {0x66, 0x0a, 0xec, 0xae, 0x89, 0x10, 0x2f, 0xca, 0xba, 0xcc, 0x91,
                                 0xa9, 0x20, 0x90, 0xe9, 0x24, 0x7d, 0xf8, 0xf9, 0xb7, 0xfd, 0x9b,
                                 0xbf, 0xec, 0x35, 0x79, 0x9d, 0x65, 0x29, 0x2e, 0x87, 0x16};
static_assert(sizeof(kRevision) == sizeof(Version::revision));

// A lease is a generation and a one-based slot. A released slot never accepts
// the previous generation, even if the texture and all version fields match.
struct Slot {
    uint32_t generation = 0;
    uint32_t next = 0;
    bool live = false;
};

struct State {
    Version version{};
    CatalogStats stats{};
    uint8_t rgba[16]{};
    Slot* slots = nullptr;
    uint32_t capacity = 0;
    uint32_t freeHead = 0;

    [[nodiscard]] bool Grow() noexcept {
        constexpr uint32_t kMax = UINT32_MAX / sizeof(Slot);
        if (capacity == kMax) {
            return false;
        }
        const uint32_t count = capacity == 0 ? 8 : (capacity > kMax / 2 ? kMax : capacity * 2);
        Slot* const fresh = new (std::nothrow) Slot[count];
        if (!fresh) {
            return false;
        }
        for (uint32_t i = 0; i < capacity; ++i) {
            fresh[i] = slots[i];
        }
        for (uint32_t i = count; i > capacity; --i) {
            fresh[i - 1].next = freeHead;
            freeHead = i;
        }
        delete[] slots;
        slots = fresh;
        capacity = count;
        return true;
    }

    [[nodiscard]] Status Issue(const TextureKey& key, Binding& out) noexcept {
        if (out.lease) {
            return Status::Conflict;
        }
        if (stats.acquired == UINT64_MAX || (!freeHead && !Grow())) {
            return Status::Capacity;
        }
        const uint32_t index = freeHead;
        Slot& slot = slots[index - 1];
        freeHead = slot.next;
        slot.live = true;
        ++slot.generation;
        ++stats.acquired;
        ++stats.live;
        out = {key, version, (uint64_t{slot.generation} << 32) | index};
        return Status::Ok;
    }

    [[nodiscard]] bool Owns(const Binding& input) const noexcept {
        const uint32_t index = static_cast<uint32_t>(input.lease & UINT32_MAX);
        return index && index <= capacity && slots[index - 1].live &&
               slots[index - 1].generation == (input.lease >> 32) && input.key == kBladeKey && input.version == version;
    }
};

Status Current(void* context, Version& out) noexcept {
    out = static_cast<const State*>(context)->version;
    return Status::Ok;
}

Status Acquire(void* context, const TextureKey& key, const Version& expected, Binding& out) noexcept {
    State& state = *static_cast<State*>(context);
    if (state.version != expected) {
        return Status::Stale;
    }
    return key == kBladeKey ? state.Issue(key, out) : Status::Unavailable;
}

Status Retain(void* context, const Binding& input, Binding& out) noexcept {
    State& state = *static_cast<State*>(context);
    return state.Owns(input) ? state.Issue(input.key, out) : Status::Stale;
}

Status Read(void* context, const Binding& input, TextureView& out) noexcept {
    State& state = *static_cast<State*>(context);
    if (!state.Owns(input)) {
        return Status::Stale;
    }
    if (state.stats.reads == UINT64_MAX) {
        return Status::Capacity;
    }
    ++state.stats.reads;
    out = {state.rgba, sizeof(state.rgba), 2, 2, 8, 0, 0, 1, 1};
    return Status::Ok;
}

Status Check(void* context, const Binding& input, const Version& expected) noexcept {
    const State& state = *static_cast<const State*>(context);
    return state.Owns(input) && state.version == expected ? Status::Ok : Status::Stale;
}

void Release(void* context, Binding& input) noexcept {
    State& state = *static_cast<State*>(context);
    if (!state.Owns(input)) {
        return;
    }
    const uint32_t index = static_cast<uint32_t>(input.lease & UINT32_MAX);
    Slot& slot = state.slots[index - 1];
    slot.live = false;
    if (slot.generation != UINT32_MAX) {
        slot.next = state.freeHead;
        state.freeHead = index;
    }
    ++state.stats.released;
    --state.stats.live;
    input = {};
}

} // namespace

Status OpenCatalog(Catalog& catalog, nova::RuntimeToken runtime, const char* nrg1Path) noexcept {
    if (catalog.state) {
        return Status::Conflict;
    }
    if (!nrg1Path || !*nrg1Path) {
        return Status::Invalid;
    }
    nova::RuntimeInfo info{};
    const Status status = nova::QueryRuntime(runtime, info);
    if (status != Status::Ok) {
        return status;
    }
    if (info.stopRequested || info.state == nova::RuntimeState::Stopping || info.state == nova::RuntimeState::Stopped) {
        return Status::Stale;
    }
#if defined(_MSC_VER)
    FILE* file = nullptr;
    if (fopen_s(&file, nrg1Path, "rb") != 0) {
        return Status::Unavailable;
    }
#else
    FILE* const file = fopen(nrg1Path, "rb");
    if (!file) {
        return Status::Unavailable;
    }
#endif
    uint8_t bytes[sizeof(kBlade) + 1]{};
    const size_t count = fread(bytes, 1, sizeof(bytes), file);
    const bool failed = ferror(file) != 0;
    if (fclose(file) != 0 || failed) {
        return Status::Failed;
    }
    if (count != sizeof(kBlade) || memcmp(bytes, kBlade, sizeof(kBlade)) != 0) {
        return Status::Invalid;
    }

    // Runtime ownership cannot move between threads. Reopening on the same
    // Runtime must invalidate old leases even when content has not changed.
    static thread_local uint64_t mount = 0;
    if (mount == UINT64_MAX) {
        return Status::Capacity;
    }
    State* const state = new (std::nothrow) State;
    if (!state) {
        return Status::Capacity;
    }
    state->version.runtime = runtime;
    state->version.mount = ++mount;
    memcpy(state->version.revision, kRevision, sizeof(kRevision));
    memcpy(state->rgba, bytes + 8, sizeof(state->rgba));
    catalog.state = state;
    catalog.resources = {state, Current, Acquire, Retain, Read, Check, Release};
    return Status::Ok;
}

Status InspectCatalog(const Catalog& catalog, CatalogStats& out) noexcept {
    if (!catalog.state) {
        return Status::Stale;
    }
    out = static_cast<const State*>(catalog.state)->stats;
    return Status::Ok;
}

Status CloseCatalog(Catalog& catalog) noexcept {
    State* const state = static_cast<State*>(catalog.state);
    if (!state) {
        return Status::Stale;
    }
    if (state->stats.live) {
        return Status::Conflict;
    }
    delete[] state->slots;
    delete state;
    catalog = {};
    return Status::Ok;
}

} // namespace world_test
