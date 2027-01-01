#pragma once

#include "texture_port.hpp"
#include <nova/graphics.hpp>

#include "hash/flat_hash_map.hpp"
#include "memory/ownership.hpp"
#include "rhi.hpp"
#include "sequence/array.hpp"

namespace nova::graphics::detail {
namespace rr = resources;
namespace rd = resources::detail;
#if defined(NOVA_GRAPHICS_METAL) || defined(NOVA_GRAPHICS_DIRECT)
// Created on the first capture or scaled draw. The view and its binding live
// until resize or backend teardown, never across a device generation.
struct CopyTarget {
    rhi::TextureHandle texture{};
    rhi::TextureViewHandle view{};
    rhi::BindGroupHandle group{};
    rhi::RenderPipelineHandle copy{};
};
#endif
struct Backend {
    void* host = nullptr;
    rhi::IDevice* gpu = nullptr;
    rhi::SwapchainHandle chain{};
    // Only after submission has been disabled permanently. Does not certify
    // any particular draw, readback or present on the abandoned queue.
    bool (*pollShutdown)(Backend&) noexcept = nullptr;
    uint32_t adapterVendor = 0;
    uint32_t adapterDevice = 0;
#if defined(NOVA_GRAPHICS_METAL) || defined(NOVA_GRAPHICS_DIRECT)
    CopyTarget capture{};
#endif
#if defined(NOVA_GRAPHICS_DIRECT)
    uint32_t clientDivisor = 1;
    bool fixedIntegerClient = false;
#endif
};
struct Pipeline {
    rhi::BindGroupLayoutHandle layout{};
    rhi::SamplerHandle sampler{};
    rhi::PipelineLayoutHandle root{};
    rhi::ShaderModuleHandle vertex{};
    rhi::ShaderModuleHandle fragment{};
    rhi::RenderPipelineHandle raster{};
};
struct Vertex {
    float x = 0;
    float y = 0;
    float u = 0;
    float v = 0;
    float rgba[4]{};
    float bounds[4]{}; // Inclusive texel limits for mirrored and rotated slices.
};
constexpr uint32_t kVertices = 6;
struct QuadVertices {
    Vertex data[kVertices]{};
};
static_assert(sizeof(QuadVertices) == sizeof(Vertex) * kVertices);
struct Quad {
    Rect clip{};
    rr::Key key{};
    rr::Digest block{};
    world::ComponentRef component{};
    uint64_t field = 0;
    rr::Batch batch{};
    uint32_t texture = UINT32_MAX;
    uint32_t run = 0; // Frame-relative, unique even for partitions sharing one scissor.
};
struct Packet {
    explicit Packet(AllocatorContext alloc) noexcept : quads(alloc), vertices(alloc), leases(alloc) {}
    FrameToken frame{};
    rr::MountInfo mount{};
    uint64_t submission = 0;
    Array<Quad> quads;
    Array<QuadVertices> vertices;
    Array<rr::Lease> leases;
};
struct FirstUse {
    rr::Key key{};
    world::ComponentRef component{};
    uint64_t field = 0;
    rr::Batch batch{};
    FrameToken frame{};
};
enum class Pool : uint8_t { Free, Current, Preparing, Retired };
struct Image {
    Pool pool = Pool::Free;
    rr::Version version{};
    rr::Change change{};
    uint64_t guid = 0;
    rr::Digest block{};
    rr::Priority priority = rr::Priority::Normal;
    uint64_t bytes = 0;
    uint64_t used = 0;
    rhi::TextureHandle texture{};
    rhi::TextureViewHandle view{};
    rhi::BindGroupHandle group{};
    rhi::BufferHandle staging{};
    rhi::SubmissionToken upload{};
    rhi::SubmissionToken last{};
    bool quarantined = false;
};
struct Transient {
    rhi::BufferHandle buffer{};
    uint64_t bytes = 0;
    rhi::SubmissionToken token{};
    bool quarantined = false;
};
struct UploadBudget {
    uint64_t bytes = 0;
    uint32_t tasks = 0;
};
} // namespace nova::graphics::detail

namespace nova::graphics {
struct Display {
    explicit Display(resources::Store& store, Config& config) noexcept
        : assets(store), owner(config), surface(config.surface), limits(config.limits), images(heap.Context()),
          currentSlots(heap.Context()), transient(heap.Context()), prior(heap.Context()), uses(heap.Context()),
          additions(heap.Context()) {}
    resources::Store& assets;
    Config& owner;
    Surface surface;
    Limits limits;
    detail::UploadBudget uploadLimit{limits.staging, limits.images};
    detail::UploadBudget uploadSpent{};
    RuntimeToken runtime{};
    HeapAllocator heap{};
    detail::Backend backend{};
    detail::Pipeline pipeline{};
    Array<detail::Image> images;
    FlatHashMap<uint64_t, uint32_t> currentSlots;
    Array<detail::Transient> transient;
    detail::Packet prior;
    Array<detail::FirstUse> uses;
    Array<detail::FirstUse> additions;
    Stats stats{};
    resources::Change preparing{};
    resources::Change invalidated{};
    resources::MountInfo warming{};
    uint64_t lastToken = 0;
    uint64_t preparingDevice = 0;
    uint32_t prepareIndex = 0;
    uint32_t warmIndex = 0;
    bool prepared = false;
    uint64_t clock = 0;
    uint64_t latestSubmission = 0;
    FrameToken latestFrame{};
    bool busy = false;
#if defined(NOVA_GRAPHICS_TESTS)
    uint32_t rejectUpload = 0;
#endif
    bool rebuilding = false;
};
namespace detail {
// Selected platform only. CloseBackend must end all access by the old device.
Status OpenBackend(Backend&, AllocatorContext, const Surface&) noexcept;
void CloseBackend(Backend&) noexcept;
Status ResizeTarget(Backend&, const Surface&) noexcept;
Status AcquireTarget(Backend&, rhi::SwapchainImage&) noexcept;
Status PresentTarget(Backend&, const rhi::SwapchainImage&, rhi::SubmissionToken) noexcept;
#if defined(NOVA_GRAPHICS_METAL) || defined(NOVA_GRAPHICS_DIRECT)
Status PrepareCopyTarget(Display&) noexcept;
#endif
#if defined(NOVA_GRAPHICS_METAL)
Status ReleaseMetalCapture(Backend&) noexcept;
Status ReadPixels(Backend&, const rhi::SwapchainImage&, Pixels, rhi::SubmissionToken) noexcept;
#else
Status ReadPixels(Backend&, const rhi::SwapchainImage&, Pixels) noexcept;
#endif
bool ConfirmLost(Backend&) noexcept;
#if defined(NOVA_GRAPHICS_TESTS) && defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
Status RemoveLocalDevice(Backend&) noexcept;
#endif
Status CreatePipeline(Display&) noexcept;
void DestroyPipeline(Display&) noexcept;
Status BuildPacket(Display&, const world::DrawFrame&, const Output&, Packet&) noexcept;
void ReleasePacket(Display&, Packet&) noexcept;
Status Vertices(const Surface&, const Rect&, const world::DrawRecord&, QuadVertices&) noexcept;
Status PrepareUses(Display&, const Packet&, Array<uint32_t>&) noexcept;
void CommitUses(Display&, Array<uint32_t>&) noexcept;
rr::Result Upload(Display&, Image&, const rd::TextureImage&) noexcept;
void PollImages(Display&) noexcept;
void Recount(Display&) noexcept;
void AbandonImages(Display&) noexcept;
void RetireAll(Display&) noexcept;
rr::Result FindImage(Display&, const rr::Version&, const rr::Key&, uint32_t&) noexcept;
rr::Result PrepareImages(Display&, rr::Change, const rr::MountInfo&) noexcept;
bool ImagesReady(Display&, rr::Change) noexcept;
void PublishImages(Display&, rr::Change, const rr::Version&) noexcept;
void DiscardImages(Display&, rr::Change) noexcept;
rr::Result WarmImages(Display&, const rr::MountInfo&) noexcept;
Status Render(Display&, Packet&, Pixels, Receipt&) noexcept;
void CheckLoss(Display&) noexcept;
} // namespace detail
} // namespace nova::graphics
