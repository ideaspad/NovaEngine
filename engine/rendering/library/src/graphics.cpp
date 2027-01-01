#include "graphics_internal.hpp"
#if defined(NOVA_GRAPHICS_DIRECT)
#include "direct_internal.hpp"
#endif
#if defined(NOVA_GRAPHICS_TRACE)
#include <nova/graphics_trace.hpp>
#endif
#if defined(NOVA_GRAPHICS_TESTS)
#include <nova/graphics_test.hpp>
#endif
#include <new>
#include <string.h>

namespace nova::graphics {
namespace detail {
void CheckLoss(Display& d) noexcept {
    if (!d.backend.gpu) {
        return;
    }
    if (ConfirmLost(d.backend)) {
        d.stats.state = State::Lost;
        d.stats.lastError = Status::Unavailable;
        if (d.preparing.serial) {
            d.invalidated = d.preparing;
        }
    } else if (d.backend.gpu->IsLost()) {
        d.stats.state = State::Quarantined;
        d.stats.lastError = Status::Failed;
    }
}

namespace {
struct Guard {
    explicit Guard(Display& value) noexcept : display(value) {
        display.busy = true;
    }
    ~Guard() noexcept {
        display.busy = false;
    }
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;
    Display& display;
};

Status Access(Display& d, RuntimeInfo& info, bool draining = false) noexcept {
    auto s = QueryRuntime(d.runtime, info);
    if (s != Status::Ok) {
        return s;
    }
    if (d.busy) {
        return Status::Reentrant;
    }
    if (d.owner.display != &d || (!draining && info.stopRequested)) {
        return Status::Stale;
    }
    return Status::Ok;
}
bool Valid(const Surface& t) noexcept {
    return t.target && t.generation && t.width && t.height && uint64_t{t.width} * t.height <= SIZE_MAX / 4;
}
bool Unusable(const Display& d) noexcept {
    return d.stats.state == State::Lost || d.stats.state == State::Quarantined;
}

// Device generations never alias after a failed rebuild. CPU mount ids do
// not change on loss. The old prior's independent leases survive this reset.
void ReleaseBackend(Display& d) noexcept {
    if (d.backend.gpu) {
        CheckLoss(d);
        if (!Unusable(d)) {
            DestroyPipeline(d);
        }
        CloseBackend(d.backend);
    }
    d.pipeline = {};
    AbandonImages(d);
    d.currentSlots.Clear();
    d.preparing = {};
    d.prepared = false;
    d.preparingDevice = 0;
    d.prepareIndex = 0;
    d.warmIndex = 0;
    d.rebuilding = false;
    d.lastToken = 0;
}

Status Create(Display& d, const Surface& target, const rr::MountInfo& info) noexcept {
    if (d.stats.device == UINT64_MAX) {
        return Status::Capacity;
    }
#if defined(NOVA_GRAPHICS_DIRECT)
    // The frontend outlives the backend, including device recreation.
    d.backend.fixedIntegerClient = static_cast<const direct::Display&>(d.owner).fixedIntegerClient;
#endif
    Status s = OpenBackend(d.backend, d.heap.Context(), target);
    if (s != Status::Ok) {
        return s;
    }
    ++d.stats.device;
    d.stats.state = State::Ready;
    s = CreatePipeline(d);
    if (s != Status::Ok) {
        ReleaseBackend(d);
        d.stats.state = State::Lost;
        return s;
    }
    // Commit the proposed surface only once the replacement is usable.
    // A failed attempt at another extent must leave the last accepted CPU
    // packet and its leases available for a retry at the original extent.
    if (target.width != d.surface.width || target.height != d.surface.height || target.target != d.surface.target) {
        ReleasePacket(d, d.prior);
    }
    d.surface = target;
    d.stats.adapterVendor = d.backend.adapterVendor;
    d.stats.adapterDevice = d.backend.adapterDevice;
    d.warming = info;
    d.rebuilding = true;
    d.stats.lastError = Status::Ok;
    return Status::Ok;
}

void Poll(void* context) noexcept {
    auto& d = *static_cast<Display*>(context);
    Guard guard(d);
    // Once per Pump or BeginFrame. PollImages may also run during eviction
    // and cannot refund work already issued in this interval.
    d.uploadSpent = {};
    CheckLoss(d);
    if (d.stats.state != State::Ready) {
        return;
    }
    PollImages(d);
    if (d.rebuilding && d.stats.state == State::Ready) {
        const auto result = WarmImages(d, d.warming);
        d.rebuilding = result.status == Status::Pending;
        if (result.status != Status::Ok && !d.rebuilding) {
            d.stats.lastError = result.status;
        }
    }
}

rr::Result Prepare(void* context, rr::Change change, const rr::MountInfo& candidate) noexcept {
    auto& d = *static_cast<Display*>(context);
    Guard guard(d);
    CheckLoss(d);
    if (d.stats.state != State::Ready || d.invalidated == change) {
        return {Status::Unavailable, rr::Fault::Version};
    }
    if (d.rebuilding) {
        return {Status::Pending};
    }
    const auto result = PrepareImages(d, change, candidate);
    CheckLoss(d);
    if (Unusable(d)) {
        return {Status::Unavailable, rr::Fault::Version};
    }
    if (result.status != Status::Ok && result.status != Status::Pending) {
        d.stats.lastError = result.status;
    }
    return result;
}

bool Ready(void* context, rr::Change change) noexcept {
    auto& d = *static_cast<Display*>(context);
    CheckLoss(d);
    return d.invalidated != change && ImagesReady(d, change);
}
void Publish(void* context, rr::Change change, const rr::Version& version) noexcept {
    auto& d = *static_cast<Display*>(context);
    PublishImages(d, change, version);
    ReleasePacket(d, d.prior);
    d.uses.Clear();
    d.additions.Clear();
    d.rebuilding = false;
}
void Discard(void* context, rr::Change change) noexcept {
    auto& d = *static_cast<Display*>(context);
    DiscardImages(d, change);
    // A residency replan may discard and then prepare the same ticket.
    // A lost device invalidates that serial even across such a replan.
}

Status Stop(void* context, Stage stage) noexcept {
    auto& d = *static_cast<Display*>(context);
    CheckLoss(d);
    if (stage == Stage::Cancel) {
        ReleasePacket(d, d.prior);
        RetireAll(d);
        if (!Unusable(d)) {
            d.stats.state = State::Stopping;
        }
        return Status::Ok;
    }
    if (stage == Stage::Drain) {
        if (!d.backend.gpu) {
            return Status::Ok;
        }
        if (!Unusable(d)) {
            PollImages(d);
        }
        if (Unusable(d)) {
            // A failed submit can leave work running with no ordinary ticket.
            // Never reuse its slots. Only a confirmed loss or an independent
            // end-of-queue marker allows the entire generation to go away.
            if (d.stats.state == State::Quarantined &&
                (!d.backend.pollShutdown || !d.backend.pollShutdown(d.backend))) {
                return Status::Pending;
            }
            ReleaseBackend(d);
            return Status::Ok;
        }
        if (d.stats.images || d.stats.pending) {
            return Status::Pending;
        }
        const auto remaining = d.backend.gpu->TextureRetirements();
        if (remaining.pendingTextures || remaining.pendingViews) {
            return Status::Pending;
        }
        // Even a healthy backend can fail its last queue signal. Keep the
        // host and surface alive until the terminal marker completes.
        return d.backend.pollShutdown && d.backend.pollShutdown(d.backend) ? Status::Ok : Status::Pending;
    }
    if (stage != Stage::Cleanup) {
        return Status::Invalid;
    }
    ReleaseBackend(d);
    auto& owner = d.owner;
    owner.display = nullptr;
    delete &d;
#if defined(NOVA_GRAPHICS_DIRECT)
    // Only OpenDirect can have attached this port in the standalone producer.
    auto& frontend = static_cast<direct::Display&>(owner);
    frontend.owner.display = nullptr;
    delete &frontend;
#endif
    return Status::Ok;
}

Status Send(Display& d, Packet& packet, Pixels pixels, bool redraw, Receipt& out) noexcept {
    if (!pixels.rgba && pixels.bytes) {
        return Status::Invalid;
    }
    if (pixels.rgba && pixels.bytes / 4 < uint64_t{d.surface.width} * d.surface.height) {
        return Status::Capacity;
    }
    // Bind only after the CPU packet holds its own readers. Newly allocated
    // slots cannot become eviction victims while the packet is being encoded.
    for (Quad& quad : packet.quads) {
        const auto found = FindImage(d, packet.mount.version, quad.key, quad.texture);
        if (found.status != Status::Ok) {
            return found.status;
        }
        if (d.images[quad.texture].block != quad.block) {
            return Status::Incompatible;
        }
    }
    CheckLoss(d);
    if (Unusable(d)) {
        return Status::Unavailable;
    }
    Receipt receipt{};
    receipt.frame = packet.frame;
    receipt.mount = packet.mount;
    receipt.submission = packet.submission;
    receipt.target = d.surface.target;
    receipt.targetGeneration = d.surface.generation;
    receipt.width = d.surface.width;
    receipt.height = d.surface.height;
    receipt.records = static_cast<uint32_t>(packet.quads.Size());
    receipt.redrawn = redraw;
    const Status status = Render(d, packet, pixels, receipt);
    if (status == Status::Ok) {
        d.lastToken = receipt.token.value;
        out = receipt;
    }
    CheckLoss(d);
    Recount(d);
    return status;
}

struct Submission {
    Display& display;
    const Output& output;
    Receipt& receipt;
    Status accepted = Status::Invalid;
#if defined(NOVA_GRAPHICS_TRACE)
    Observer observer{};
#endif

    static Status Receive(void* context, const world::DrawFrame& frame) noexcept {
        auto& self = *static_cast<Submission*>(context);
        auto& d = self.display;
        RuntimeInfo info{};
        if (QueryRuntime(d.runtime, info) != Status::Ok || info.stopRequested) {
            return Status::Cancelled;
        }
        Packet packet(d.heap.Context());
        Array<uint32_t> evictions(d.heap.Context());
        Status result = BuildPacket(d, frame, self.output, packet);
        if (result == Status::Ok) {
            result = PrepareUses(d, packet, evictions);
        }
        if (result == Status::Ok) {
            result = Send(d, packet, self.output.readback, false, self.receipt);
        }
        if (result == Status::Ok) {
            CommitUses(d, evictions);
            ReleasePacket(d, d.prior);
            d.prior = std::move(packet);
            d.latestFrame = frame.frame;
            d.latestSubmission = frame.submission;
#if defined(NOVA_GRAPHICS_TRACE)
            if (self.observer.accepted) {
                self.observer.accepted(self.observer.context, frame, self.output, self.receipt);
            }
#endif
        } else {
            ReleasePacket(d, packet);
        }
        self.accepted = result;
        // World's sink is synchronous. A temporary staging shortage consumes
        // nothing and is reported to the caller as a retryable draw.
        return result == Status::Pending ? Status::Unavailable : result;
    }
};
} // namespace
} // namespace detail

#if defined(NOVA_GRAPHICS_DIRECT)
Status detail::OpenDirect(resources::Store& store, direct::Display& config) noexcept
#else
Status Open(resources::Store& store, Config& config) noexcept
#endif
{
    resources::MountInfo current{};
    const auto result = resources::Current(store, current);
    if (result.status != Status::Ok) {
        return result.status;
    }
    if (config.display) {
        return Status::Conflict;
    }
    const auto& limits = config.limits;
    if (!detail::Valid(config.surface) || !limits.images || !limits.records || !limits.identities) {
        return Status::Invalid;
    }
    RuntimeInfo runtime{};
    if (QueryRuntime(current.version.runtime, runtime) != Status::Ok || runtime.state != RuntimeState::Ready ||
        runtime.stopRequested) {
        return Status::Conflict;
    }
#if NOVA_SHIPPING
    if (current.profile != resources::Profile::Shipping) {
        return Status::Incompatible;
    }
#endif
#if defined(NOVA_BACKEND_WEBGL2)
    if (current.target != resources::Target::Web) {
        return Status::Incompatible;
    }
#elif defined(NOVA_BACKEND_GLES3) || defined(NOVA_BACKEND_VULKAN)
    if (current.target != resources::Target::Android) {
        return Status::Incompatible;
    }
#elif defined(__APPLE__) && defined(NOVA_GRAPHICS_METAL)
    if (current.target != resources::Target::Ios) {
        return Status::Incompatible;
    }
#else
    if (current.target != resources::Target::Windows) {
        return Status::Incompatible;
    }
#endif
    Display* d = new (std::nothrow) Display(store, config);
    if (!d) {
        return Status::Capacity;
    }
    d->runtime = current.version.runtime;
    Status status = detail::Create(*d, config.surface, current);
    if (status == Status::Ok) {
        const resources::detail::TexturePort port{
            d, detail::Poll, detail::Prepare, detail::Ready, detail::Publish, detail::Discard, detail::Stop};
        status = resources::detail::AttachTexturesV1(store, port).status;
    }
    if (status != Status::Ok) {
        detail::ReleaseBackend(*d);
        delete d;
        return status;
    }
    config.display = d;
    return Status::Ok;
}

Status SetUploadBudget(Display& d, uint64_t bytes, uint32_t tasks) noexcept {
    RuntimeInfo info{};
    const Status checked = detail::Access(d, info);
    if (checked != Status::Ok) {
        return checked;
    }
    if (info.state != RuntimeState::Ready) {
        return Status::Conflict;
    }
    if (!bytes || bytes > d.limits.staging || !tasks || tasks > d.limits.images) {
        return Status::Invalid;
    }
    d.uploadLimit = {bytes, tasks};
    return Status::Ok;
}

Status PrepareTarget(Display& d) noexcept {
    RuntimeInfo info{};
    const Status checked = detail::Access(d, info);
    if (checked != Status::Ok) {
        return checked;
    }
    if (info.state != RuntimeState::Ready) {
        return Status::Conflict;
    }
    detail::Guard guard(d);
    detail::CheckLoss(d);
    if (d.stats.state != State::Ready) {
        return Status::Unavailable;
    }
    if (d.rebuilding) {
        return Status::Pending;
    }
#if defined(NOVA_BACKEND_VULKAN) || defined(NOVA_ANDROID_BACKEND_VULKAN)
    rhi::SwapchainImage image{};
    const Status acquired = detail::AcquireTarget(d.backend, image);
    detail::CheckLoss(d);
    return d.stats.state == State::Ready ? acquired : Status::Unavailable;
#else
    return Status::Ok;
#endif
}

Status Inspect(Display& d, Stats& out) noexcept {
    RuntimeInfo info{};
    const Status checked = detail::Access(d, info, true);
    if (checked != Status::Ok) {
        return checked;
    }
    detail::Guard guard(d);
    detail::CheckLoss(d);
    detail::Recount(d);
    out = d.stats;
    return Status::Ok;
}

// The installed direct target submits an already expanded frame. The ordinary
// target resolves scene spans through World. Both paths share the same device,
// resource and submission checks and the same synchronous packet consumer.
template <typename Request, typename Dispatch>
static Status SubmitChecked(detail::Submission& submission, FrameToken frame, const Request& request,
                            Dispatch dispatch) noexcept {
    Display& d = submission.display;
    RuntimeInfo info{};
    const Status checked = detail::Access(d, info);
    if (checked != Status::Ok) {
        return checked;
    }
    if (!request.submission) {
        return Status::Invalid;
    }
    if (info.state != RuntimeState::InFrame || frame.runtime != d.runtime || frame != request.frame) {
        return Status::Stale;
    }
    if (d.latestFrame == frame && request.submission <= d.latestSubmission) {
        return Status::Conflict;
    }

    resources::MountInfo mount{};
    const auto selected = resources::FrameMount(d.assets, frame, mount);
    if (selected.status != Status::Ok) {
        return selected.status;
    }
    if (memcmp(mount.buildId.bytes, request.buildId, sizeof(request.buildId))) {
        return Status::Incompatible;
    }
    detail::Guard guard(d);
    detail::CheckLoss(d);
    if (d.stats.state != State::Ready) {
        return Status::Unavailable;
    }
    if (d.rebuilding) {
        return Status::Pending;
    }
    const Status result = dispatch();
    return submission.accepted == Status::Pending ? Status::Pending : result;
}

#if defined(NOVA_GRAPHICS_DIRECT)
Status detail::SubmitDirect(Display& d, const world::DrawFrame& request, const Output& output, Receipt& out) noexcept {
    Submission submission{d, output, out};
    return SubmitChecked(submission, request.frame, request,
                         [&submission, &request]() noexcept { return Submission::Receive(&submission, request); });
}
#else
static Status Submit(detail::Submission& submission, world::Store& worlds, FrameToken frame,
                     const world::DrawRequest& request) noexcept {
    return SubmitChecked(submission, frame, request, [&submission, &worlds, frame, &request]() noexcept {
        return world::SubmitDraws(worlds, frame, request, &submission, detail::Submission::Receive).outcome.status;
    });
}

Status Draw(Display& d, world::Store& worlds, FrameToken frame, const world::DrawRequest& request, const Output& output,
            Receipt& out) noexcept {
    detail::Submission submission{d, output, out};
    return Submit(submission, worlds, frame, request);
}

#if defined(NOVA_GRAPHICS_TRACE)
Status DrawObserved(Display& d, world::Store& worlds, FrameToken frame, const world::DrawRequest& request,
                    const Output& output, Receipt& out, Observer observer) noexcept {
    if (!observer.accepted) {
        return Status::Invalid;
    }
    detail::Submission submission{d, output, out};
    submission.observer = observer;
    return Submit(submission, worlds, frame, request);
}
#endif
#endif

Status Completed(Display& d, Token token, bool& out) noexcept {
    RuntimeInfo info{};
    const auto checked = detail::Access(d, info, true);
    if (checked != Status::Ok) {
        return checked;
    }
    if (!token.value || !token.device || !token.epoch) {
        return Status::Invalid;
    }
    detail::Guard guard(d);
    detail::CheckLoss(d);
    if (token.runtime != d.runtime || token.device != d.stats.device || !d.backend.gpu || detail::Unusable(d) ||
        token.epoch != d.backend.gpu->GetEpoch() || token.value > d.lastToken) {
        return Status::Stale;
    }
    out = d.backend.gpu->IsComplete({token.value, static_cast<uint32_t>(token.epoch)});
    return Status::Ok;
}

Status Resize(Display& d, const Surface& surface) noexcept {
    RuntimeInfo info{};
    const auto checked = detail::Access(d, info);
    if (checked != Status::Ok) {
        return checked;
    }
    if (info.state != RuntimeState::Ready) {
        return Status::Conflict;
    }
    if (!detail::Valid(surface)) {
        return Status::Invalid;
    }
    if (surface.target != d.surface.target || surface.generation <= d.surface.generation ||
        surface.window != d.surface.window || ((surface.canvas == nullptr) != (d.surface.canvas == nullptr)) ||
        (surface.canvas && strcmp(surface.canvas, d.surface.canvas))) {
        return Status::Stale;
    }
    detail::Guard guard(d);
    detail::CheckLoss(d);
    if (d.stats.state != State::Ready) {
        return Status::Unavailable;
    }
    // Releasing the old packet can return leases. In particular, do not
    // re-enter the resource store through a source or maintenance callback.
    resources::MountInfo current{};
    const auto active = resources::Current(d.assets, current);
    if (active.status != Status::Ok) {
        return active.status;
    }
    const Status result = detail::ResizeTarget(d.backend, surface);
    detail::CheckLoss(d);
    if (result != Status::Ok || d.stats.state != State::Ready) {
        return result != Status::Ok ? result : Status::Unavailable;
    }
    // Its vertices are already normalized and its clips are in old pixels.
    // Completed history lives independently of the redraw packet.
    detail::ReleasePacket(d, d.prior);
    d.surface = surface;
    d.owner.surface = surface;
    return Status::Ok;
}

Status Recover(Display& d, const Surface& surface) noexcept {
    RuntimeInfo info{};
    const auto checked = detail::Access(d, info);
    if (checked != Status::Ok) {
        return checked;
    }
    if (info.state != RuntimeState::Ready) {
        return Status::Conflict;
    }
    if (!detail::Valid(surface)) {
        return Status::Invalid;
    }
    detail::Guard guard(d);
    detail::CheckLoss(d);
#if defined(NOVA_BACKEND_GLES3) || defined(NOVA_BACKEND_VULKAN) || (defined(__APPLE__) && defined(NOVA_GRAPHICS_METAL))
    // Android windows and iOS Metal layers can be replaced without losing
    // the GPU. Only the suspended owner may retire this backend generation.
    const bool replaced = surface.window && surface.window != d.surface.window;
    if (replaced && (surface.canvas || surface.target != d.surface.target ||
                     surface.generation <= d.surface.generation)) {
        return Status::Stale;
    }
    if (d.stats.state != State::Lost) {
        if (!replaced || (d.stats.state != State::Ready && d.stats.state != State::Stopping)) {
            return Status::Conflict;
        }
        InputState input{};
        const Status queried = QueryInput(d.runtime, input);
        if (queried != Status::Ok || !input.suspended || input.focused) {
            return queried == Status::Ok ? Status::Conflict : queried;
        }
        if (d.stats.device == UINT64_MAX) {
            return Status::Capacity;
        }
    }
#else
    if (d.stats.state != State::Lost) {
        return Status::Conflict;
    }
#endif
    resources::MountInfo current{};
    const auto active = resources::Current(d.assets, current);
    if (active.status != Status::Ok) {
        return active.status;
    }
#if defined(NOVA_BACKEND_GLES3) || defined(NOVA_BACKEND_VULKAN) || (defined(__APPLE__) && defined(NOVA_GRAPHICS_METAL))
    if (d.stats.state != State::Lost) {
        if (d.stats.state == State::Ready) {
            if (d.preparing.serial) {
                d.invalidated = d.preparing;
            }
            // Cancel and drain only GPU work. Cleanup would destroy the
            // display registered with the still-live resource service.
            const Status cancelled = detail::Stop(&d, Stage::Cancel);
            if (cancelled != Status::Ok) {
                return cancelled;
            }
        }
        // Full resource shutdown waits for Track readers that the live
        // game must retain. Submission is disabled, so wait for the old
        // queue's terminal marker, then abandon handles with the backend.
        if (!d.backend.pollShutdown || !d.backend.pollShutdown(d.backend)) {
            return Status::Pending;
        }
    }
#endif
    detail::ReleaseBackend(d);
    const Status status = detail::Create(d, surface, current);
    if (status != Status::Ok) {
        d.stats.state = State::Lost;
        d.stats.lastError = status;
    } else {
        d.owner.surface = surface;
    }
    return status;
}

Status Redraw(Display& d, Pixels pixels, Receipt& out) noexcept {
    RuntimeInfo info{};
    const auto checked = detail::Access(d, info);
    if (checked != Status::Ok) {
        return checked;
    }
    if (info.state != RuntimeState::Ready) {
        return Status::Conflict;
    }
    detail::Guard guard(d);
    detail::CheckLoss(d);
    if (d.stats.state != State::Ready || !d.prior.frame.frameId) {
        return Status::Unavailable;
    }
    if (d.rebuilding) {
        return Status::Pending;
    }
    resources::MountInfo current{};
    const auto active = resources::Current(d.assets, current);
    if (active.status != Status::Ok) {
        return active.status;
    }
    if (current.version != d.prior.mount.version) {
        return Status::Stale;
    }
    return detail::Send(d, d.prior, pixels, true, out);
}

#if defined(NOVA_GRAPHICS_TESTS)
namespace test {
Status RejectUpload(Display& d, uint32_t ordinal) noexcept {
    RuntimeInfo info{};
    const auto checked = detail::Access(d, info);
    if (checked != Status::Ok) {
        return checked;
    }
    d.rejectUpload = ordinal;
    return Status::Ok;
}
Status QuarantineForStop(Display& d) noexcept {
    RuntimeInfo info{};
    const auto checked = detail::Access(d, info);
    if (checked != Status::Ok) {
        return checked;
    }
    if (info.state != RuntimeState::Ready || d.stats.state != State::Ready || !d.lastToken || !d.backend.pollShutdown ||
        d.preparing.serial) {
        return Status::Conflict;
    }
    d.stats.state = State::Quarantined;
    d.stats.lastError = Status::Failed;
    return Status::Ok;
}
Status RemoveLocal(Display& d) noexcept {
    RuntimeInfo info{};
    const auto checked = detail::Access(d, info);
    if (checked != Status::Ok) {
        return checked;
    }
#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
    detail::Guard guard(d);
    if (info.state != RuntimeState::Ready || d.stats.state != State::Ready) {
        return Status::Conflict;
    }
    const Status status = detail::RemoveLocalDevice(d.backend);
    detail::CheckLoss(d);
    return status;
#else
    return Status::Unsupported;
#endif
}
} // namespace test
#endif
} // namespace nova::graphics
