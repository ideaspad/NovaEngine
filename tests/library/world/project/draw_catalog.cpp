#include "draw_catalog.hpp"
#include "test_catalog.hpp"

#include <new>
#include <string.h>

namespace world_test {
namespace {

using nova::Status;
using nova::world::Binding;
using nova::world::TextureKey;
using nova::world::TextureView;
using nova::world::Version;

constexpr TextureKey kBlade{0xc300000000000012ull, 7, 1, 0};
constexpr TextureKey kSecond{0xc300000000000013ull, 7, 1, 0};

// SHA-256 of the two complete NRG1 payloads in key order, including both headers.
// A has red then blue, B has green then blue. Each is a solid 2x2 RGBA8 image.
constexpr uint8_t kRevisions[][32] = {
    {0xde, 0x26, 0x5a, 0x2d, 0x1b, 0x02, 0x8e, 0xd7, 0x93, 0x69, 0x25, 0x73, 0xf7, 0x43, 0x3e, 0x73,
     0x40, 0xa1, 0x9b, 0x4a, 0x50, 0x09, 0xce, 0xd6, 0x1e, 0xef, 0xdc, 0xcc, 0xa6, 0x2c, 0x32, 0xf4},
    {0x74, 0x6e, 0x74, 0xb6, 0x25, 0x37, 0xf1, 0xed, 0xde, 0x90, 0x20, 0x7a, 0xc8, 0x03, 0x43, 0x43,
     0xce, 0x91, 0x77, 0x68, 0xf1, 0x1a, 0x3d, 0x38, 0x97, 0x08, 0xe8, 0x4c, 0x02, 0x8f, 0x42, 0x06}};
static_assert(sizeof(kRevisions[0]) == sizeof(Version::revision));

struct Images {
    uint8_t original[16]{};
    uint8_t alternate[16]{};
    uint8_t second[16]{};
};

// Reuse the lifetime fixture's exact V05 file and Runtime validation. Copy the
// borrowed pixels before returning the source lease and closing its catalog.
Status Load(Images& images, nova::RuntimeToken runtime, const char* path) noexcept {
    Catalog catalog{};
    Status status = OpenCatalog(catalog, runtime, path);
    if (status != Status::Ok) {
        return status;
    }
    const auto& source = catalog.resources;
    Version version{};
    Binding input{};
    TextureView view{};
    status = source.current(source.context, version);
    if (status == Status::Ok) {
        status = source.acquire(source.context, kBlade, version, input);
    }
    if (status == Status::Ok) {
        status = source.read(source.context, input, view);
        if (status == Status::Ok) {
            if (!view.rgba || view.bytes != sizeof(images.original) || view.width != 2 || view.height != 2 ||
                view.stride != 8) {
                status = Status::Invalid;
            } else {
                memcpy(images.original, view.rgba, sizeof(images.original));
            }
        }
        source.release(source.context, input);
    }
    const Status closed = CloseCatalog(catalog);
    if (status != Status::Ok || closed != Status::Ok) {
        return status != Status::Ok ? status : closed;
    }
    for (uint32_t i = 0; i < sizeof(images.original); i += 4) {
        images.alternate[i + 1] = images.original[i];
        images.second[i + 2] = images.original[i];
        images.alternate[i + 3] = images.second[i + 3] = images.original[i + 3];
    }
    return Status::Ok;
}

struct Slot {
    Binding binding{};
    uint32_t next = 0;
};

struct State {
    Images images{};
    Version current{};
    bool alternate = false;
    DrawVersion scheduled{};
    uint32_t remaining = 0;
    DrawCatalogStats stats{};
    Slot* slots = nullptr;
    uint32_t capacity = 0;
    uint32_t freeHead = 0;

    [[nodiscard]] Status Validate(DrawVersion next) const noexcept {
        if (!next.mount) {
            return Status::Invalid;
        }
        if (next.mount < current.mount ||
            (next.mount == current.mount && (next.device < current.device || (alternate && !next.alternate)))) {
            return Status::Stale;
        }
        return Status::Ok;
    }

    void Select(DrawVersion next) noexcept {
        remaining = 0;
        alternate = next.alternate;
        current.mount = next.mount;
        current.device = next.device;
        memcpy(current.revision, kRevisions[alternate ? 1 : 0], sizeof(current.revision));
    }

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

    [[nodiscard]] Status Issue(const TextureKey& key, const Version& version, Binding& out) noexcept {
        if (out.lease) {
            return Status::Conflict;
        }
        // An owner thread may reopen the same Runtime at initial mount 1. The
        // serial distinguishes old copies even on a reused slot after reopen.
        static thread_local uint32_t serial = 0;
        if (serial == UINT32_MAX || (!freeHead && !Grow())) {
            return Status::Capacity;
        }
        const uint32_t index = freeHead;
        Slot& slot = slots[index - 1];
        freeHead = slot.next;
        slot.binding = {key, version, (uint64_t{++serial} << 32) | index};
        out = slot.binding;
        ++stats.acquired;
        ++stats.live;
        return Status::Ok;
    }

    [[nodiscard]] bool Owns(const Binding& input) const noexcept {
        const uint32_t index = static_cast<uint32_t>(input.lease & UINT32_MAX);
        if (!index || index > capacity) {
            return false;
        }
        const Binding& held = slots[index - 1].binding;
        return held.lease == input.lease && held.key == input.key && held.version == input.version;
    }
};

Status Current(void* context, Version& out) noexcept {
    out = static_cast<const State*>(context)->current;
    return Status::Ok;
}

Status Acquire(void* context, const TextureKey& key, const Version& expected, Binding& out) noexcept {
    State& state = *static_cast<State*>(context);
    if (expected != state.current) {
        return Status::Stale;
    }
    return key == kBlade || key == kSecond ? state.Issue(key, expected, out) : Status::Unavailable;
}

Status Retain(void* context, const Binding& input, Binding& out) noexcept {
    State& state = *static_cast<State*>(context);
    if (!state.Owns(input)) {
        return Status::Stale;
    }
    const Status status = state.Issue(input.key, input.version, out);
    if (status == Status::Ok) {
        ++state.stats.retained;
    }
    return status;
}

Status Read(void* context, const Binding& input, TextureView& out) noexcept {
    State& state = *static_cast<State*>(context);
    if (!state.Owns(input)) {
        return Status::Stale;
    }
    if (state.stats.reads == UINT64_MAX) {
        return Status::Capacity;
    }
    const Images& images = state.images;
    const uint8_t* pixels = images.second;
    if (input.key == kBlade) {
        const bool original = memcmp(input.version.revision, kRevisions[0], sizeof(input.version.revision)) == 0;
        pixels = original ? images.original : images.alternate;
    }
    out = {pixels, sizeof(images.original), 2, 2, 8, 0, 0, 1, 1};
    ++state.stats.reads;
    return Status::Ok;
}

Status Check(void* context, const Binding& input, const Version& expected) noexcept {
    State& state = *static_cast<State*>(context);
    if (expected != state.current || input.version != expected || !state.Owns(input)) {
        return Status::Stale;
    }
    if (state.stats.checks == UINT64_MAX) {
        return Status::Capacity;
    }
    ++state.stats.checks;
    if (state.remaining && --state.remaining == 0) {
        state.Select(state.scheduled);
    }
    return Status::Ok;
}

void Release(void* context, Binding& input) noexcept {
    State& state = *static_cast<State*>(context);
    if (!state.Owns(input)) {
        return;
    }
    const uint32_t index = static_cast<uint32_t>(input.lease & UINT32_MAX);
    Slot& slot = state.slots[index - 1];
    slot.binding = {};
    slot.next = state.freeHead;
    state.freeHead = index;
    ++state.stats.released;
    --state.stats.live;
    input = {};
}

} // namespace

Status OpenDrawCatalog(DrawCatalog& catalog, nova::RuntimeToken runtime, const char* nrg1) noexcept {
    if (catalog.state) {
        return Status::Conflict;
    }
    Images images{};
    const Status status = Load(images, runtime, nrg1);
    if (status != Status::Ok) {
        return status;
    }
    State* const state = new (std::nothrow) State;
    if (!state) {
        return Status::Capacity;
    }
    state->images = images;
    state->current.runtime = runtime;
    state->Select({});
    catalog.state = state;
    catalog.resources = {state, Current, Acquire, Retain, Read, Check, Release};
    return Status::Ok;
}

Status InspectDrawCatalog(const DrawCatalog& catalog, DrawCatalogStats& out) noexcept {
    if (!catalog.state) {
        return Status::Stale;
    }
    out = static_cast<const State*>(catalog.state)->stats;
    return Status::Ok;
}

Status SelectDrawVersion(DrawCatalog& catalog, DrawVersion next) noexcept {
    State* const state = static_cast<State*>(catalog.state);
    if (!state) {
        return Status::Stale;
    }
    const Status status = state->Validate(next);
    if (status == Status::Ok) {
        state->Select(next);
    }
    return status;
}

Status ChangeOnCheck(DrawCatalog& catalog, uint32_t nth, DrawVersion next) noexcept {
    State* const state = static_cast<State*>(catalog.state);
    if (!state) {
        return Status::Stale;
    }
    if (!nth) {
        return Status::Invalid;
    }
    if (state->remaining) {
        return Status::Conflict;
    }
    const Status status = state->Validate(next);
    if (status == Status::Ok) {
        state->scheduled = next;
        state->remaining = nth;
    }
    return status;
}

Status CloseDrawCatalog(DrawCatalog& catalog) noexcept {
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
