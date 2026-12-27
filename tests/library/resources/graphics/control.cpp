#include "suite.hpp"

namespace check {
namespace {
// All callbacks borrow the Suite, including synchronous cancellation and stop.
// Slots 0/1 belong to main/preview on A, slots 2/3 to main/preview on B.
enum Counter : uint32_t { Deadline, GamesBefore, Cancelled, Delivered, Settled, Invalid, MayDeliver };
constexpr uint32_t kTimeoutPumps = 2;

uint32_t Count(uint64_t mask) noexcept {
    uint32_t count = 0;
    while (mask) {
        mask &= mask - 1;
        ++count;
    }
    return count;
}

uint64_t Owner(w::ComponentRef sprite) noexcept {
    return static_cast<uint64_t>(sprite.entity.world.slot) + 1;
}

uint64_t Generation(w::ComponentRef sprite) noexcept {
    return (static_cast<uint64_t>(sprite.entity.world.generation) << 32) | sprite.generation;
}

bool Bound(Suite& s, w::ComponentRef sprite) noexcept {
    w::ComponentView view{};
    NOVA_CHECK(w::ReadComponent(s.Worlds(), sprite, view).status == Status::Ok);
    NOVA_CHECK(view.ref == sprite && view.bindingCount == 1 && view.bindings[0].field == 1);
    constexpr w::TextureKey expected{kBlade.guid, kBlade.localId, kBlade.hasLocalId, kBlade.variant};
    const auto& binding = view.bindings[0].binding;
    const auto& bridge = s.worlds.resources;
    w::Version version{};
    NOVA_CHECK(bridge.current && bridge.check && bridge.current(bridge.context, version) == Status::Ok);
    NOVA_CHECK(binding.key == expected && binding.lease && binding.version == version);
    NOVA_CHECK(bridge.check(bridge.context, binding, version) == Status::Ok);
    return true;
}

template <uint32_t Slot> Status Deliver(void* context, nova::RequestToken token, const r::Notice& notice) noexcept {
    auto& s = *static_cast<Suite*>(context);
    constexpr uint64_t bit = 1ull << Slot;
    const auto sprite = s.scenes.sprites[Slot % 2];
    if (token != s.requests[Slot] || s.values[MayDeliver] != bit || (s.values[Delivered] & bit) ||
        notice.result.status != Status::Ok || notice.key != kBlade || notice.version != s.current.version ||
        notice.owner != Owner(sprite) || notice.generation != Generation(sprite) || !Bound(s, sprite)) {
        ++s.values[Invalid];
        return Status::Failed;
    }
    s.values[Delivered] |= bit;
    return Status::Ok;
}

template <uint32_t Slot> void Settle(void* context, nova::RequestToken token, Status status) noexcept {
    auto& s = *static_cast<Suite*>(context);
    constexpr uint64_t bit = 1ull << Slot;
    const bool cancelled = (s.values[Cancelled] & bit) != 0;
    if (token != s.requests[Slot] || (s.values[Settled] & bit) ||
        status != (cancelled ? Status::Cancelled : Status::Ok) || cancelled == ((s.values[Delivered] & bit) != 0)) {
        ++s.values[Invalid];
    }
    s.values[Settled] |= bit;
}

template <uint32_t Slot> bool Subscribe(Suite& s) noexcept {
    const auto sprite = s.scenes.sprites[Slot % 2];
    NOVA_CHECK(Bound(s, sprite));
    const r::Listener sink{&s, Owner(sprite), Generation(sprite), nullptr, Deliver<Slot>, Settle<Slot>};
    auto& token = s.requests[Slot];
    NOVA_CHECK(r::Request(s.Assets(), kBlade, sink, token).status == Status::Ok);
    NOVA_CHECK(token.runtime == s.runtime && token.serial);
    if constexpr (Slot > 0) {
        NOVA_CHECK(token.serial > s.requests[Slot - 1].serial);
    }
    return true;
}

template <uint32_t Base> bool StartPair(Suite& s) noexcept {
    NOVA_CHECK(s.scenes.sprites[0].entity.world != s.scenes.sprites[1].entity.world);
    NOVA_CHECK(Subscribe<Base>(s) && Subscribe<Base + 1>(s));
    // These two live Worlds already hold the startup slice. No physical read
    // is needed, but the two posted notices must remain independently owned.
    r::Stats stats{};
    NOVA_CHECK(r::Inspect(s.Assets(), stats).status == Status::Ok && stats.receipts == 2 && !stats.work);
    s.values[Deadline] = s.ticks + kTimeoutPumps;
    s.values[GamesBefore] = s.games;
    return true;
}

bool ExpireOne(Suite& s, uint32_t expired, uint32_t survivor) noexcept {
    NOVA_CHECK(s.ticks == s.values[Deadline] && s.games == s.values[GamesBefore] && !s.values[Invalid]);
    const uint64_t bit = 1ull << expired;
    s.values[Cancelled] |= bit;
    NOVA_CHECK(r::Cancel(s.Assets(), s.requests[expired]).status == Status::Ok);
    NOVA_CHECK(r::Cancel(s.Assets(), s.requests[expired]).status == Status::Stale);
    NOVA_CHECK((s.values[Settled] & bit) && !(s.values[Settled] & (1ull << survivor)) && !s.values[Invalid]);
    r::Stats stats{};
    NOVA_CHECK(r::Inspect(s.Assets(), stats).status == Status::Ok && stats.receipts == 1 && !stats.work);
    s.values[MayDeliver] = 1ull << survivor;
    return true;
}

bool Dispatched(Suite& s, uint32_t survivor) noexcept {
    s.values[MayDeliver] = 0;
    const uint64_t bit = 1ull << survivor;
    NOVA_CHECK((s.values[Settled] & bit) && (s.values[Delivered] & bit) && !s.values[Invalid]);
    NOVA_CHECK(r::Cancel(s.Assets(), s.requests[survivor]).status == Status::Stale);
    r::Stats stats{};
    NOVA_CHECK(r::Inspect(s.Assets(), stats).status == Status::Ok && !stats.receipts && !stats.work);
    return true;
}

bool Draw(Suite& s, uint32_t count, uint32_t color) noexcept {
    NOVA_CHECK(s.Frame(count) && s.Colors(color, count == 2 ? color : kBlack));
    const g::Receipt& out = s.receipt;
    NOVA_CHECK(out.frame == s.frame && out.mount.version == s.current.version && out.records == count);
    NOVA_CHECK(out.token.runtime == s.runtime && out.token.value && out.readback == Status::Ok &&
               out.present == Status::Ok && !out.redrawn);
    for (const auto& sprite : s.scenes.sprites) {
        NOVA_CHECK(Bound(s, sprite));
    }
    return true;
}

bool CancelCandidate(Suite& s) noexcept {
    NOVA_CHECK(r::CancelChange(s.Assets(), s.ticket).status == Status::Ok);
    NOVA_CHECK(r::CancelChange(s.Assets(), s.ticket).status == Status::Stale);
    r::Revision cancelled{};
    NOVA_CHECK(r::InspectChange(s.Assets(), s.ticket, cancelled).status == Status::Ok);
    NOVA_CHECK(cancelled.phase == r::Phase::Cancelled && cancelled.result.status == Status::Cancelled &&
               cancelled.result.fault == r::Fault::Cancelled && !cancelled.effective.frameId);
    NOVA_CHECK(!s.files[1].refs && s.files[1].releases == s.files[1].retains);
    return true;
}

enum Stage : uint32_t { Begin, OnA, CancelReady, Retry, OnB };
} // namespace

bool Control(Suite& s) noexcept {
    switch (s.stage) {
        case Begin:
            NOVA_CHECK(StartPair<0>(s));
            s.stage = OnA;
            return true;
        case OnA:
        case OnB: {
            // A deterministic host deadline, measured in pumps with no frame.
            // Cancellation wins at the boundary. Once delivered it must be stale.
            if (s.ticks < s.values[Deadline]) {
                nova::FrameToken unavailable{};
                NOVA_CHECK(nova::BeginFrame(s.runtime, {0, false}, unavailable) == Status::Unavailable);
                NOVA_CHECK(!unavailable.frameId && s.games == s.values[GamesBefore]);
                return true;
            }
            if (s.stage == OnA) {
                NOVA_CHECK(ExpireOne(s, 0, 1));
                NOVA_CHECK(Draw(s, 2, kRed) && Dispatched(s, 1));
                nova::FrameToken first{};
                NOVA_CHECK(g::First(s.Screen(), s.scenes.sprites[1], 1, kBlade, first) == Status::Ok &&
                           first == s.frame);
                s.saved = s.receipt;
                NOVA_CHECK(s.Queue(1));
                s.stage = CancelReady;
                return true;
            }
            NOVA_CHECK(ExpireOne(s, 3, 2));
            NOVA_CHECK(Draw(s, 1, kGreen) && Dispatched(s, 2));
            NOVA_CHECK(s.values[Cancelled] == 0b1001 && s.values[Delivered] == 0b0110 && s.values[Settled] == 0b1111);
            NOVA_CHECK(s.games == 4 && s.submissions == 4 && !s.files[0].cancels && !s.files[1].cancels);
            printf("control cancelled=%u delivered=%u settled=%u timeoutPumps=%u retry=%llu games=%llu\n",
                   Count(s.values[Cancelled]), Count(s.values[Delivered]), Count(s.values[Settled]), kTimeoutPumps,
                   static_cast<unsigned long long>(s.ticket.serial), static_cast<unsigned long long>(s.games));
            return s.Done();
        }
        case CancelReady:
        case Retry: {
            NOVA_CHECK(s.revision.phase != r::Phase::Rejected && s.revision.phase != r::Phase::Cancelled);
            NOVA_CHECK(s.current.version == s.saved.mount.version && s.revision.before == s.current.version);
            if (s.revision.phase != r::Phase::Ready) {
                return true;
            }
            NOVA_CHECK(s.stats.candidate && !s.revision.effective.frameId);
            if (s.stage == CancelReady) {
                const r::Change old = s.ticket;
                NOVA_CHECK(CancelCandidate(s) && s.Refresh() && !s.stats.candidate);
                NOVA_CHECK(Draw(s, 2, kRed) && s.current.version == s.saved.mount.version);
                NOVA_CHECK(s.Queue(1) && s.ticket.serial > old.serial && s.ticket.base == old.base);
                NOVA_CHECK(r::CancelChange(s.Assets(), old).status == Status::Stale);
                s.stage = Retry;
                return true;
            }
            NOVA_CHECK(Draw(s, 2, kGreen) && s.Refresh());
            NOVA_CHECK(s.revision.phase == r::Phase::Published && s.revision.ticket == s.ticket &&
                       s.revision.effective == s.frame && s.revision.after == s.current.version &&
                       s.revision.bindings == 2 && !s.revision.placeholders);
            NOVA_CHECK(s.current.delivery == s.inputs[1].delivery && s.current.version.mount == s.ticket.base + 1);
            NOVA_CHECK(r::CancelChange(s.Assets(), s.ticket).status == Status::Stale);
            NOVA_CHECK(StartPair<2>(s));
            s.stage = OnB;
            return true;
        }
        default:
            NOVA_CHECK(false);
            return false;
    }
}
} // namespace check
