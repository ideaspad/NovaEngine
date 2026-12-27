#include "halo_impl.hpp"

#include <atomic>
#include <new>

namespace nova::halo::impl {
namespace {

// This counter reserves identities only. Context state is never published
// through it. Zero latches exhaustion instead of admitting an ABA after wrap.
uint64_t ReserveOwner() noexcept {
    static constinit std::atomic<uint64_t> next{1};
    uint64_t owner = next.load(std::memory_order_relaxed);
    while (owner != 0 && !next.compare_exchange_weak(owner, owner + 1, std::memory_order_relaxed)) {
    }
    return owner;
}

} // namespace

Result Open(Context*& out) noexcept {
    if (out) {
        return {Status::Conflict};
    }
    const uint64_t owner = ReserveOwner();
    if (!owner) {
        return {Status::Capacity};
    }
    out = new (std::nothrow) Context{};
    if (!out) {
        return {Status::Failed};
    }
    out->owner = owner;
    return {};
}

Result Close(Context*& context) noexcept {
    if (!context) {
        return {Status::Stale};
    }
    for (const Slot& slot : context->slots) {
        if (slot.active) {
            return {Status::Conflict};
        }
    }
    delete context;
    context = nullptr;
    return {};
}

Result Create(Context& context, const Definition& source, Token& out) noexcept {
    if (out.owner || out.slot || out.generation) {
        return {Status::Conflict};
    }
    if (const Result result = Validate(source); result.status != Status::Ok) {
        return result;
    }
    for (uint32_t i = 0; i < Context::kCapacity; ++i) {
        Slot& slot = context.slots[i];
        if (!slot.active && slot.generation) {
            slot.value = source;
            slot.pendingOpacity = source.opacity;
            slot.active = true;
            out = {context.owner, i + 1, slot.generation};
            return {};
        }
    }
    return {Status::Capacity};
}

Result SetOpacity(Context& context, Token token, float opacity) noexcept {
    Slot* slot = context.Find(token);
    if (!slot) {
        return {Status::Stale};
    }
    if (const Result result = ValidateOpacity(opacity); result.status != Status::Ok) {
        return result;
    }
    slot->pendingOpacity = opacity;
    slot->dirty = slot->value.opacity != opacity;
    return {};
}

Result Commit(Context& context, Token token) noexcept {
    Slot* slot = context.Find(token);
    if (!slot) {
        return {Status::Stale};
    }
    if (slot->dirty) {
        slot->value.opacity = slot->pendingOpacity;
        slot->dirty = false;
#if NOVA_HALO_BUILD_DEVELOPMENT
        if (slot->submittedCount != UINT32_MAX) {
            ++slot->submittedCount;
        }
#endif
    }
    return {};
}

Result Read(Context& context, Token token, Definition& out) noexcept {
    const Slot* slot = context.Find(token);
    if (!slot) {
        return {Status::Stale};
    }
    out = slot->value;
    return {};
}

Result Destroy(Context& context, Token token) noexcept {
    Slot* slot = context.Find(token);
    if (!slot) {
        return {Status::Stale};
    }
    const uint32_t next = slot->generation + 1;
    *slot = {};
    slot->generation = next;
    return {};
}

} // namespace nova::halo::impl
