#include "preview_surface.hpp"

#include "graphics_internal.hpp"

#include <new>
#include <objbase.h>
#include <string.h>
#include <wincodec.h>

namespace rfload {
namespace {
namespace g = nova::graphics;
namespace gd = nova::graphics::detail;
namespace res = nova::resources;
using nova::Status;

constexpr uint32_t kNone = UINT32_MAX;
constexpr ULONGLONG kTimeoutMs = 30000;
constexpr res::Key kBlade{0xc300000000000012ull, 7, 1, res::Kind::Texture};

// WIC reads an owned copy of the PNG, never a path or a mutable editor file.
template <typename T> struct Com {
    T* value = nullptr;
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com() {
        if (value) {
            value->Release();
        }
    }
};

struct Texture {
    explicit Texture(nova::AllocatorContext allocator) noexcept : png(allocator), rgba(allocator) {}
    nova::Array<uint8_t> png;
    nova::Array<uint8_t> rgba;
    uint32_t width = 0;
    uint32_t height = 0;
    g::Rect slice{};

    bool Same(const uint8_t* data, uint32_t size, const g::Rect& rect) const noexcept {
        return rect.x == slice.x && rect.y == slice.y && rect.width == slice.width && rect.height == slice.height &&
               size == png.Size() && !memcmp(data, png.Data(), size);
    }
};

struct Preview {
    Preview(const g::Surface& surface, res::Store& store) noexcept
        : config{surface}, display(store, config),
          textures{Texture(display.heap.Context()), Texture(display.heap.Context())} {
        config.display = &display;
    }

    // An empty Store supplies the normal Display lifetime. No catalog version or
    // mount is manufactured. The two slots own active and replacement bytes.
    g::Config config;
    g::Display display;
    Texture textures[2];
    uint32_t active = kNone;
    uint32_t pending = kNone;
    uint64_t generation = 0;
    bool uninitialize = false;
    bool closing = false;
};

thread_local Preview* live = nullptr;
thread_local uint64_t lastDevice = 0;

bool Decode(Texture& texture, const uint8_t* png, uint32_t size, const g::Rect& slice, uint64_t limit) noexcept {
    if (!texture.png.Reserve(size)) {
        return false;
    }
    for (uint32_t i = 0; i < size; ++i) {
        if (!texture.png.TryPushBack(png[i])) {
            return false;
        }
    }
    Com<IWICImagingFactory> factory;
    Com<IWICStream> stream;
    Com<IWICBitmapDecoder> decoder;
    Com<IWICBitmapFrameDecode> frame;
    Com<IWICFormatConverter> converter;
    UINT frames = 0;
    UINT width = 0;
    UINT height = 0;
    if (FAILED(
            CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory.value))) ||
        FAILED(factory.value->CreateStream(&stream.value)) ||
        FAILED(stream.value->InitializeFromMemory(texture.png.Data(), size)) ||
        FAILED(CoCreateInstance(CLSID_WICPngDecoder, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&decoder.value))) ||
        FAILED(decoder.value->Initialize(stream.value, WICDecodeMetadataCacheOnDemand)) ||
        FAILED(decoder.value->GetFrameCount(&frames)) || frames != 1 ||
        FAILED(decoder.value->GetFrame(0, &frame.value)) || FAILED(frame.value->GetSize(&width, &height)) || !width ||
        !height || width > UINT32_MAX / 4 || slice.x >= width || slice.y >= height || slice.width > width - slice.x ||
        slice.height > height - slice.y) {
        return false;
    }
    const uint64_t bytes = uint64_t{width} * 4 * height;
    if (bytes > limit || bytes > UINT32_MAX || !texture.rgba.Reserve(static_cast<size_t>(bytes)) ||
        FAILED(factory.value->CreateFormatConverter(&converter.value)) ||
        FAILED(converter.value->Initialize(frame.value, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr,
                                           0.0, WICBitmapPaletteTypeCustom))) {
        return false;
    }
    for (uint64_t i = 0; i < bytes; ++i) {
        if (!texture.rgba.TryEmplaceBack()) {
            return false;
        }
    }
    if (FAILED(converter.value->CopyPixels(nullptr, width * 4, static_cast<UINT>(bytes), texture.rgba.Data()))) {
        return false;
    }
    texture.width = width;
    texture.height = height;
    texture.slice = slice;
    return true;
}

void Collect(Preview& owner) noexcept {
    g::Display& display = owner.display;
    gd::PollImages(display);
    for (uint32_t i = 0; i < 2; ++i) {
        if (display.images[i].pool == gd::Pool::Free && owner.textures[i].png.Size()) {
            owner.textures[i] = Texture(display.heap.Context());
        }
    }
}

void Retire(Preview& owner, uint32_t index) noexcept {
    if (index != kNone && index != owner.active) {
        owner.display.images[index].pool = gd::Pool::Retired;
        Collect(owner);
    }
}

bool Upload(Preview& owner, uint32_t index, bool failUpload) noexcept {
    g::Display& display = owner.display;
    const Texture& texture = owner.textures[index];
    gd::Image& image = display.images[index];
    image.pool = gd::Pool::Preparing;
    image.guid = kBlade.guid;
    image.bytes = texture.rgba.Size();
    res::detail::TextureImage source{};
    source.key = {kBlade.guid, 0, 0, res::Kind::Texture};
    source.view.width = texture.width;
    source.view.height = texture.height;
    source.view.pixels = texture.rgba.Data();
    // Exercise the actual upload byte-range check before queue submission.
    source.view.bytes = static_cast<uint32_t>(image.bytes) - (failUpload ? 1u : 0u);
    if (gd::Upload(display, image, source).status != Status::Ok) {
        if (!image.quarantined) {
            image = {};
            owner.textures[index] = Texture(display.heap.Context());
        }
        return false;
    }
    const ULONGLONG start = GetTickCount64();
    do {
        Collect(owner);
        if (display.stats.state != g::State::Ready) {
            break;
        }
        if (!image.staging.IsValid()) {
            return true;
        }
        Sleep(1);
    } while (GetTickCount64() - start < kTimeoutMs);
    Retire(owner, index);
    return false;
}

bool MakePacket(const Preview& owner, uint32_t index, const nova::project::FrameOutput& output,
                gd::Packet& packet) noexcept {
    if (output.guid != kBlade.guid || output.localId != kBlade.localId || output.outfit != 0 || !output.count ||
        output.count > nova::project::kMaxSprites || !packet.quads.Reserve(output.count) ||
        !packet.vertices.Reserve(output.count)) {
        return false;
    }
    const g::Surface& surface = owner.display.surface;
    const g::Rect area{0, 0, surface.width, surface.height};
    const Texture& texture = owner.textures[index];
    const g::Rect& slice = texture.slice;
    for (uint32_t i = 0; i < output.count; ++i) {
        const nova::project::Sprite& sprite = output.sprites[i];
        if (sprite.texture != 0 || !packet.quads.TryEmplaceBack() || !packet.vertices.TryEmplaceBack()) {
            return false;
        }
        gd::Quad& quad = packet.quads[i];
        quad.texture = index;
        quad.key = kBlade;
        quad.clip = area;
        nova::world::DrawRecord row{};
        row.transform = {sprite.m00, sprite.m01, sprite.x, sprite.m10, sprite.m11, sprite.y};
        row.style = {sprite.tag, sprite.rgba};
        row.image = {texture.rgba.Data(),
                     texture.rgba.Size(),
                     texture.width,
                     texture.height,
                     texture.width * 4,
                     slice.x,
                     slice.y,
                     slice.width,
                     slice.height};
        if (gd::Vertices(surface, area, row, packet.vertices[i]) != Status::Ok) {
            return false;
        }
    }
    return true;
}

void Describe(const Preview& owner, Receipt& out) noexcept {
    const g::Display& d = owner.display;
    out.device = d.stats.device;
    out.target = d.surface.target;
    out.targetGeneration = d.surface.generation;
    out.vendor = d.backend.adapterVendor;
    out.adapter = d.backend.adapterDevice;
    out.submission = d.stats.submitted;
    out.present = d.stats.presented;
    out.textureGeneration = owner.generation;
}
} // namespace

bool Open(HWND window, uint32_t width, uint32_t height, nova::RuntimeToken runtime, res::Store& store) noexcept {
    nova::RuntimeInfo info{};
    if (live || lastDevice == UINT64_MAX || !width || !height || uint64_t{width} * height > UINT32_MAX / 4 ||
        GetWindowThreadProcessId(window, nullptr) != GetCurrentThreadId() ||
        nova::QueryRuntime(runtime, info) != Status::Ok || info.state != nova::RuntimeState::Ready ||
        info.stopRequested) {
        return false;
    }
    Preview* owner = new (std::nothrow) Preview({window, nullptr, width, height, 1, lastDevice + 1}, store);
    if (!owner) {
        return false;
    }
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    owner->uninitialize = SUCCEEDED(initialized);
    g::Display& d = owner->display;
    d.runtime = runtime;
    if ((!owner->uninitialize && initialized != RPC_E_CHANGED_MODE) || !d.images.Reserve(2) ||
        !d.images.TryEmplaceBack() || !d.images.TryEmplaceBack() ||
        gd::OpenBackend(d.backend, d.heap.Context(), d.surface) != Status::Ok || gd::CreatePipeline(d) != Status::Ok) {
        if (d.backend.gpu) {
            gd::CloseBackend(d.backend);
        }
        if (owner->uninitialize) {
            CoUninitialize();
        }
        delete owner;
        return false;
    }
    d.stats.device = ++lastDevice;
    d.stats.state = g::State::Ready;
    live = owner;
    return true;
}

bool Stage(const uint8_t* png, uint32_t size, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
           bool failUpload) noexcept {
    nova::RuntimeInfo info{};
    if (!live || live->closing || live->pending != kNone || !png || !size || !width || !height ||
        nova::QueryRuntime(live->display.runtime, info) != Status::Ok || info.state != nova::RuntimeState::Ready ||
        info.stopRequested) {
        return false;
    }
    Preview& owner = *live;
    g::Display& d = owner.display;
    Collect(owner);
    if (d.stats.state != g::State::Ready || size > d.limits.staging) {
        return false;
    }
    const g::Rect rect{x, y, width, height};
    if (!failUpload && owner.active != kNone && owner.textures[owner.active].Same(png, size, rect)) {
        owner.pending = owner.active;
        return true;
    }
    const uint32_t index = owner.active == 0 ? 1 : 0;
    if (d.images[index].pool != gd::Pool::Free || d.stats.active >= d.limits.textures ||
        owner.generation == UINT64_MAX) {
        return false;
    }
    const uint64_t spare = d.limits.textures - d.stats.active;
    if (!Decode(owner.textures[index], png, size, rect, spare < d.limits.staging ? spare : d.limits.staging)) {
        owner.textures[index] = Texture(d.heap.Context());
        return false;
    }
    if (!Upload(owner, index, failUpload)) {
        return false;
    }
    owner.pending = index;
    return true;
}

void Discard() noexcept {
    if (live && !live->closing) {
        const uint32_t index = live->pending;
        live->pending = kNone;
        Retire(*live, index);
    }
}

bool Present(nova::FrameToken frame, const nova::project::FrameOutput& output, bool useCandidate, bool failPresent,
             uint8_t* rgba, uint32_t bytes, Receipt& receipt) noexcept {
    receipt = {};
    if (!live || live->closing) {
        return false;
    }
    Preview& owner = *live;
    g::Display& d = owner.display;
    Describe(owner, receipt);
    if (nova::ValidateFrame(d.runtime, frame) != Status::Ok || frame == d.latestFrame) {
        return false;
    }
    Collect(owner);
    const uint32_t index = useCandidate ? owner.pending : owner.active;
    gd::Packet packet(d.heap.Context());
    // Refuse the controlled failure before acquiring a swapchain image. Nothing
    // is submitted and the previous presentation remains on the same target.
    if (index == kNone || d.stats.state != g::State::Ready || d.stats.submitted == UINT64_MAX || !rgba ||
        bytes < uint64_t{d.surface.width} * d.surface.height * 4 || !MakePacket(owner, index, output, packet) ||
        failPresent) {
        if (useCandidate) {
            Discard();
        }
        return false;
    }
    packet.frame = frame;
    packet.submission = d.stats.submitted + 1;
    d.images[index].pool = gd::Pool::Current;
    g::Receipt result{};
    const Status rendered = gd::Render(d, packet, {rgba, bytes}, result);
    receipt.submitted =
        rendered == Status::Ok && result.token.runtime == frame.runtime && result.token.device == d.stats.device;
    receipt.readback = result.readback == Status::Ok;
    receipt.presented = result.present == Status::Ok;
    if (receipt.submitted) {
        receipt.epoch = result.token.epoch;
        receipt.value = result.token.value;
        d.latestFrame = frame;
    }
    const bool accepted = receipt.submitted && receipt.readback && receipt.presented;
    if (useCandidate) {
        if (accepted) {
            const uint32_t previous = owner.active;
            owner.active = index;
            owner.pending = kNone;
            if (previous != index) {
                ++owner.generation;
                Retire(owner, previous);
            }
        } else {
            Discard();
        }
    }
    Describe(owner, receipt);
    return accepted;
}

bool Close() noexcept {
    if (!live) {
        return true;
    }
    Preview& owner = *live;
    owner.closing = true;
    g::Display& d = owner.display;
    gd::RetireAll(d);
    const ULONGLONG start = GetTickCount64();
    do {
        gd::PollImages(d);
        const bool lost = d.stats.state == g::State::Lost;
        const bool quarantined = d.stats.state == g::State::Quarantined;
        bool drained = quarantined;
        if (!lost && !quarantined && !d.stats.images && !d.stats.pending) {
            const auto remaining = d.backend.gpu->TextureRetirements();
            drained = !remaining.pendingTextures && !remaining.pendingViews;
        }
        // A failed queue submission can leave unticketed work. Only the SDK
        // shutdown marker or confirmed loss permits releasing that generation.
        if (lost || (drained && d.backend.pollShutdown && d.backend.pollShutdown(d.backend))) {
            if (!lost && !quarantined) {
                gd::DestroyPipeline(d);
            }
            gd::CloseBackend(d.backend);
            gd::AbandonImages(d);
            const bool uninitialize = owner.uninitialize;
            live = nullptr;
            delete &owner;
            if (uninitialize) {
                CoUninitialize();
            }
            return true;
        }
        Sleep(1);
    } while (GetTickCount64() - start < kTimeoutMs);
    return false;
}
} // namespace rfload
