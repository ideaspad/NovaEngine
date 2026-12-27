#include "halo_adapter.hpp"

#include <nova/halo.hpp>

#include <new>

namespace world_test {
namespace {

namespace halo = nova::halo;
using nova::Status;
using nova::world::Field;
using nova::world::FieldKind;
using nova::world::TextureKey;

static_assert(kHaloType == halo::kTypeGuid);

Status Translate(halo::Status status) noexcept {
    switch (status) {
    case halo::Status::Ok: return Status::Ok;
    case halo::Status::Pending: return Status::Pending;
    case halo::Status::Unsupported: return Status::Unsupported;
    case halo::Status::Unavailable: return Status::Unavailable;
    case halo::Status::Denied:
    case halo::Status::Invalid: return Status::Invalid;
    case halo::Status::Stale: return Status::Stale;
    case halo::Status::Capacity: return Status::Capacity;
    case halo::Status::Conflict: return Status::Conflict;
    case halo::Status::Cancelled: return Status::Cancelled;
    case halo::Status::Failed: return Status::Failed;
    case halo::Status::Incompatible: return Status::Incompatible;
    }
    return Status::Failed;
}

// A page stays at a stable address until its last token is returned. Only pages
// with possible free slots are linked. The SDK decides when a page is full.
struct Page {
    halo::Context* context = nullptr;
    uint64_t live = 0;
    Page* next = nullptr;
    Page** link = nullptr;
};

struct State;
struct Provider {
    State* state = nullptr;
    bool halo = false;
};

struct State {
    const halo::Api* api = nullptr;
    Page* available = nullptr;
    Provider halo{this, true};
    Provider anchor{this, false};
    ProjectStats stats{};
};

struct Instance {
    Provider* provider = nullptr;
    Page* page = nullptr;
    halo::Token token{};
    Field fields[2]{};
};

void Link(State& state, Page& page) noexcept {
    page.next = state.available;
    page.link = &state.available;
    if (page.next) {
        page.next->link = &page.next;
    }
    state.available = &page;
}

void Unlink(Page& page) noexcept {
    *page.link = page.next;
    if (page.next) {
        page.next->link = page.link;
    }
    page.next = nullptr;
    page.link = nullptr;
}

Status CloseEmptyPage(State& state, Page& page) noexcept {
    const Status result = Translate(state.api->close(page.context).status);
    if (result == Status::Ok) {
        Unlink(page);
        --state.stats.contexts;
        delete &page;
    }
    return result;
}

halo::Result CreateHalo(State& state, const halo::Definition& value, Instance& instance) noexcept {
    for (;;) {
        if (!state.available) {
            if (state.stats.contexts == UINT32_MAX) {
                return {halo::Status::Capacity};
            }
            Page* page = new (std::nothrow) Page{};
            if (!page) {
                return {halo::Status::Failed};
            }
            const halo::Result opened = state.api->open(page->context);
            if (opened.status != halo::Status::Ok) {
                delete page;
                return opened;
            }
            Link(state, *page);
            ++state.stats.contexts;
        }
        Page& page = *state.available;
        const halo::Result result = state.api->create(*page.context, value, instance.token);
        if (result.status == halo::Status::Ok) {
            ++page.live;
            instance.page = &page;
        } else if (!page.live) {
            // A rejected first create must not retain an otherwise unused page.
            CloseEmptyPage(state, page);
        } else if (result.status == halo::Status::Capacity) {
            Unlink(page);
            continue;
        }
        return result;
    }
}

void DropHalo(State& state, Instance& instance) noexcept {
    Page& page = *instance.page;
    if (!page.link) {
        Link(state, page);
    }
    // The token is private to this instance. A failed close remains linked for CloseProject.
    if (state.api->destroy(*page.context, instance.token).status == halo::Status::Ok && !--page.live) {
        CloseEmptyPage(state, page);
    }
}

Status PrepareHalo(State& state, const Instance* previous, const Field* fields, uint32_t count,
                   Instance& instance, uint64_t& failedField) noexcept {
    const Field* texture = nullptr;
    const Field* opacity = nullptr;
    for (uint32_t i = 0; i < count; ++i) {
        const Field& input = fields[i];
        if (input.id == 1 && input.kind == FieldKind::Texture && !texture && !previous) {
            texture = &input;
        } else if (input.id == 2 && input.kind == FieldKind::Float32 && !opacity) {
            opacity = &input;
        } else {
            failedField = input.id;
            return Status::Invalid;
        }
    }
    if (!previous && !texture) {
        failedField = 1;
        return Status::Invalid;
    }
    // Updates use a new SDK token. A later failure in the batch cannot leave
    // a pending value on the published token. The resource variant belongs to World.
    const TextureKey& key = previous ? previous->fields[0].texture : texture->texture;
    halo::Definition value{};
    value.texture = {key.guid, key.localId, key.hasLocalId};
    if (previous) {
        value.opacity = previous->fields[1].scalar;
    } else if (opacity) {
        value.opacity = opacity->scalar;
    }
    halo::Result result = CreateHalo(state, value, instance);
    if (result.status == halo::Status::Ok && previous && opacity) {
        result = state.api->setOpacity(*instance.page->context, instance.token, opacity->scalar);
        if (result.status == halo::Status::Ok) {
            result = state.api->commit(*instance.page->context, instance.token);
        }
    }
    if (result.status == halo::Status::Ok) {
        result = state.api->read(*instance.page->context, instance.token, value);
    }
    if (result.status != halo::Status::Ok) {
        failedField = result.field;
        return Translate(result.status);
    }
    instance.fields[0].id = 1;
    instance.fields[0].kind = FieldKind::Texture;
    instance.fields[0].texture = {value.texture.guid, value.texture.localId, value.texture.hasLocalId, key.variant};
    instance.fields[1].id = 2;
    instance.fields[1].kind = FieldKind::Float32;
    instance.fields[1].scalar = value.opacity;
    return Status::Ok;
}

Status PrepareAnchor(const Field* fields, uint32_t count, Instance& instance, uint64_t& failedField) noexcept {
    // World resolves the full identity and checks cross-world ownership before calling us.
    if (!count || fields[0].id != 1 || fields[0].kind != FieldKind::Entity ||
        fields[0].target.draft.kind != nova::world::Kind::None || !fields[0].target.ref.generation) {
        failedField = count ? fields[0].id : 1;
        return Status::Invalid;
    }
    if (count != 1) {
        failedField = fields[1].id;
        return Status::Invalid;
    }
    instance.fields[0].id = 1;
    instance.fields[0].kind = FieldKind::Entity;
    instance.fields[0].target.ref = fields[0].target.ref;
    return Status::Ok;
}

Status Prepare(void* context, const void* old, const Field* fields, uint32_t count, void*& fresh,
               uint64_t& failedField) noexcept {
    failedField = 0;
    if (!context || fresh || (count && !fields)) {
        return Status::Invalid;
    }
    Provider& provider = *static_cast<Provider*>(context);
    State& state = *provider.state;
    const Instance* previous = static_cast<const Instance*>(old);
    if (previous && previous->provider != &provider) {
        return Status::Stale;
    }
    if (state.stats.prepared == UINT64_MAX) {
        return Status::Capacity;
    }
    Instance* instance = new (std::nothrow) Instance{};
    if (!instance) {
        return Status::Failed;
    }
    instance->provider = &provider;
    const Status status = provider.halo ? PrepareHalo(state, previous, fields, count, *instance, failedField)
                                        : PrepareAnchor(fields, count, *instance, failedField);
    if (status != Status::Ok) {
        if (instance->page) {
            DropHalo(state, *instance);
        }
        delete instance;
        return status;
    }
    ++state.stats.prepared;
    ++state.stats.live;
    fresh = instance;
    return Status::Ok;
}

Status Read(void* context, const void* object, const Field*& fields, uint32_t& count) noexcept {
    const Instance* instance = static_cast<const Instance*>(object);
    if (!instance || instance->provider != context) {
        return Status::Stale;
    }
    fields = instance->fields;
    count = instance->provider->halo ? 2u : 1u;
    return Status::Ok;
}

void Retire(void* context, void* object) noexcept {
    Instance* instance = static_cast<Instance*>(object);
    if (!instance || instance->provider != context) {
        return;
    }
    State& state = *instance->provider->state;
    if (instance->page) {
        DropHalo(state, *instance);
    }
    delete instance;
    ++state.stats.retired;
    --state.stats.live;
}

} // namespace

nova::Status OpenProject(Project& project) noexcept {
    if (project.state) {
        return Status::Conflict;
    }
    const halo::Api* api = nullptr;
    const Status status = Translate(halo::Bind(halo::kContract, api).status);
    if (status != Status::Ok) {
        return status;
    }
    State* state = new (std::nothrow) State{};
    if (!state) {
        return Status::Failed;
    }
    state->api = api;
    project.state = state;
    project.types[0] = {kHaloType, true, &state->halo, Prepare, Read, Retire};
    project.types[1] = {kAnchorType, false, &state->anchor, Prepare, Read, Retire};
    return Status::Ok;
}

nova::Status InspectProject(const Project& project, ProjectStats& stats) noexcept {
    if (!project.state) {
        return Status::Stale;
    }
    stats = static_cast<const State*>(project.state)->stats;
    return Status::Ok;
}

nova::Status CloseProject(Project& project) noexcept {
    State* state = static_cast<State*>(project.state);
    if (!state) {
        return Status::Stale;
    }
    if (state->stats.live) {
        return Status::Conflict;
    }
    while (state->available) {
        const Status status = CloseEmptyPage(*state, *state->available);
        if (status != Status::Ok) {
            return status;
        }
    }
    delete state;
    project = {};
    return Status::Ok;
}

} // namespace world_test
