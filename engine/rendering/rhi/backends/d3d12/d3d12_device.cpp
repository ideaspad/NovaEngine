#include "d3d12_device.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
#include <stdio.h>
#endif

#include "sync/resource_state.hpp"

namespace nova::rhi {
namespace {
constexpr u32 kFrames = 8;
constexpr u32 kSlots = 8192;
constexpr u32 kHeaps = 128;
constexpr u64 kGranule = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
constexpr u32 kRootSlots = 64;
constexpr u32 kSamplers = 2048;
constexpr u32 kResources = 16384;

template <class T = void> Result<T> Fail(const char* text, ErrorCode code = ErrorCode::InvalidState, u32 hr = 0) {
    return Result<T>::Failure({code, StringView("RHI.D3D12"), StringView(text), hr});
}
Result<void> Ok() {
    return Result<void>::Success();
}
template <class T> void Drop(T*& object) {
    if (object) {
        object->Release();
        object = nullptr;
    }
}
DXGI_FORMAT NativeFormat(Format format) {
    switch (format) {
        case Format::RGBA8Unorm:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
        case Format::RGBA8Srgb:
            return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        case Format::BGRA8Unorm:
            return DXGI_FORMAT_B8G8R8A8_UNORM;
        case Format::BGRA8Srgb:
            return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        case Format::R8Unorm:
            return DXGI_FORMAT_R8_UNORM;
        case Format::RG8Unorm:
            return DXGI_FORMAT_R8G8_UNORM;
        case Format::R16Float:
            return DXGI_FORMAT_R16_FLOAT;
        case Format::RG16Float:
            return DXGI_FORMAT_R16G16_FLOAT;
        case Format::RGBA16Float:
            return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case Format::R32Float:
            return DXGI_FORMAT_R32_FLOAT;
        case Format::R32Uint:
            return DXGI_FORMAT_R32_UINT;
        case Format::D16Unorm:
            return DXGI_FORMAT_D16_UNORM;
        case Format::D24UnormS8Uint:
            return DXGI_FORMAT_D24_UNORM_S8_UINT;
        case Format::D32Float:
            return DXGI_FORMAT_D32_FLOAT;
        default:
            return DXGI_FORMAT_UNKNOWN;
    }
}
struct Descriptors {
    ID3D12DescriptorHeap* heap = nullptr;
    u32 stride = 0;
    u32 next = 0;
    HRESULT Init(ID3D12Device* dev, D3D12_DESCRIPTOR_HEAP_TYPE type, u32 count, bool visible) {
        const D3D12_DESCRIPTOR_HEAP_DESC d{
            type, count, visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        stride = dev->GetDescriptorHandleIncrementSize(type);
        return dev->CreateDescriptorHeap(&d, IID_PPV_ARGS(&heap));
    }
    D3D12_CPU_DESCRIPTOR_HANDLE Cpu(u32 i) const {
        return {heap->GetCPUDescriptorHandleForHeapStart().ptr + i * stride};
    }
    D3D12_GPU_DESCRIPTOR_HANDLE Gpu(u32 i) const {
        return {heap->GetGPUDescriptorHandleForHeapStart().ptr + i * stride};
    }
};
struct HeapBlock {
    ID3D12Heap* heap = nullptr;
    D3D12_HEAP_FLAGS flags{};
    u64 mask = 0;
};
struct Native {
    u64 raw = 0;
    ResourceKind kind{};
    ID3D12Resource* resource = nullptr;
    ID3D12PipelineState* pso = nullptr;
    ID3D12RootSignature* root = nullptr;
    HeapBlock* block = nullptr;
    u64 mask = 0;
    u64 modified = 0;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES candidate = D3D12_RESOURCE_STATE_COMMON;
    u8* shadow = nullptr;
    u64 bytes = 0;
    bool backbuffer = false;
    bool gpuWritten = false;
    bool candidateWrite = false;
    bool pendingUpload = false;
    bool copied = false;
    u32 groupBase[4]{};
};
struct Frame {
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    Descriptors views{}, samplers{};
    ID3D12Resource* staging = nullptr;
    u8* mapped = nullptr;
    u64 capacity = 0;
    u64 cursor = 0;
    u64 fence = 0;
};
D3D12_RESOURCE_DESC BufferResource(u64 size) {
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return desc;
}
constexpr u64 Align(u64 value, u64 alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}
} // namespace

Extent2D D3D12Surface::Extent() const noexcept {
    RECT area{};
    if (!GetClientRect(static_cast<HWND>(m_window), &area) || area.right <= 0 || area.bottom <= 0)
        return {0, 0};
    return {static_cast<u32>(area.right), static_cast<u32>(area.bottom)};
}
SurfaceState D3D12Surface::State() const noexcept {
    if (!IsWindow(static_cast<HWND>(m_window)))
        return SurfaceState::Lost;
    const auto extent = Extent();
    return IsIconic(static_cast<HWND>(m_window)) || !extent.width || !extent.height ? SurfaceState::Minimized
                                                                                    : SurfaceState::Active;
}

struct D3D12Device::Impl {
    D3D12Device& owner;
    D3D12Surface& surface;
    D3D12Diagnostics& log;
    IDXGIFactory6* factory = nullptr;
    ID3D12Device* dev = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    ID3D12Fence* fence = nullptr;
    HANDLE event = nullptr;
    IDXGISwapChain4* chain = nullptr;
    ID3D12InfoQueue* info = nullptr;
    ID3D12CommandSignature* drawIndexedSignature = nullptr;
    Descriptors rtv{}, dsv{};
    SwapchainHandle swap{};
    SwapchainImage acquired{};
    u64 presentValue = 0;
    u64 serial = 0;
    u32 importing = 0;
    bool changing = false;
    bool obsolete = false;
    bool vsync = true;
    HeapBlock blocks[kHeaps]{};
    Frame frames[kFrames]{};
    struct Signal {
        u64 serial;
        u64 token;
    };
    Signal signals[kFrames]{};
    Native objects[kSlots]{};
    // Full raw handles keep deferred generations separate from newly reused slots.
    Native* Find(ResourceKind kind, u64 raw, bool create = false) {
        if (!raw)
            return nullptr;
        u32 pos = static_cast<u32>((raw ^ (raw >> 24) ^ (u64(kind) * 2654435761u)) % kSlots);
        for (u32 i = 0; i < kSlots; ++i) {
            auto& n = objects[(pos + i) % kSlots];
            if (n.raw == raw && n.kind == kind)
                return &n;
            if (!n.raw && create) {
                n.kind = kind;
                n.raw = raw;
                return &n;
            }
        }
        return nullptr;
    }
    Native* View(TextureViewHandle h) {
        ErrorCode code{};
        auto* view = owner.m_textureViews.Find(h, code);
        return view ? Find(ResourceKind::Texture, view->texture.value) : nullptr;
    }
    void Release(Native& n);
    Result<void> Init(bool validation);
    Result<void> Status(HRESULT hr, const char* origin);
    void Audit();
    Result<void> Wait(u64 value);
    Result<void> Allocate(Native& n, D3D12_RESOURCE_DESC desc, D3D12_HEAP_FLAGS flags);
    Result<void> Begin(Frame& frame, u64 bytes);
    Result<void> CheckStream(const CommandBuffer& commands);
    Result<void> Send(Frame& frame, u64 token);
    Result<void> Record(Frame& frame, const CommandBuffer& commands, bool& output);
    Result<void> Bind(Frame& frame, Native& root, const CommandSetBindGroupPayload& payload);
    Result<void> BuildLayout(Native& n, const PipelineLayoutDesc& layout);
    Result<void> BuildPipeline(Native& n, const RenderPipelineInfo& pipeline);
    void Transition(Frame& frame, Native& n, D3D12_RESOURCE_STATES next);
};

#include "d3d12_commands.inc"
#include "d3d12_compute.inc"
#include "d3d12_core.inc"
#include "d3d12_pipeline.inc"
#include "d3d12_surface.inc"

} // namespace nova::rhi
