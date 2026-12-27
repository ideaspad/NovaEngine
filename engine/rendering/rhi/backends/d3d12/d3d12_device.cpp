#include "d3d12_device.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>

#include <atomic>
#include <stdio.h>

#include "sync/resource_state.hpp"

namespace nova::rhi {
namespace {
constexpr u32 kFrames = 8;
constexpr u32 kMaxComputePasses = 32;
// UINT64_MAX means removal. Reserve the preceding value for PollShutdown,
// even if the last ordinary queue signal failed.
constexpr u64 kLastWorkSerial = UINT64_MAX - 2;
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
    u64 logicalBytes = 0;
    u8 slotState = 0; // 0 = empty, 1 = occupied, 2 = tombstone
    DXGI_FORMAT dynamicClearFormat = DXGI_FORMAT_UNKNOWN;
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
    ID3D12GraphicsCommandList4* passList = nullptr;
    Descriptors views{}, samplers{};
    ID3D12Resource* staging = nullptr;
    u8* mapped = nullptr;
    u64 capacity = 0;
    u64 cursor = 0;
    u64 fence = 0;
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    SubmissionToken timedToken{};
#endif

    void ClearTarget(const Native& target, D3D12_CPU_DESCRIPTOR_HANDLE handle, const float* rgba) const {
        if (!passList || target.dynamicClearFormat == DXGI_FORMAT_UNKNOWN) {
            list->ClearRenderTargetView(handle, rgba, 0, nullptr);
            return;
        }
        // The same offscreen texture can be cleared to different colors on
        // successive submissions. Supply the color at pass entry instead of
        // baking one into the resource. Preserve it for the following draw.
        D3D12_RENDER_PASS_RENDER_TARGET_DESC attachment{};
        attachment.cpuDescriptor = handle;
        attachment.BeginningAccess.Type = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR;
        auto& clear = attachment.BeginningAccess.Clear.ClearValue;
        clear.Format = target.dynamicClearFormat;
        memcpy(clear.Color, rgba, sizeof(clear.Color));
        attachment.EndingAccess.Type = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_PRESERVE;
        passList->BeginRenderPass(1, &attachment, nullptr, D3D12_RENDER_PASS_FLAG_NONE);
        passList->EndRenderPass();
    }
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
u32 ReadU32LE(const u8* ptr) noexcept {
    u32 v = 0;
    memcpy(&v, ptr, sizeof(v));
    return v;
}
bool ValidateDxilContainer(Span<const u8> data, ShaderStage expectedStage, const char*& outReason) noexcept {
    if (!data.Data() || data.Size() < 36u) {
        outReason = "DXIL payload too small";
        return false;
    }
    if (memcmp(data.Data(), "DXBC", 4u) != 0) {
        outReason = "missing DXBC container magic";
        return false;
    }
    const u64 totalSize = data.Size();
    const u32 containerSize = ReadU32LE(data.Data() + 24u);
    const u32 partCount = ReadU32LE(data.Data() + 28u);
    if (containerSize != totalSize || partCount == 0u || partCount > 64u) {
        outReason = "invalid DXBC container size or part count";
        return false;
    }
    const u64 tableEnd = 32ull + static_cast<u64>(partCount) * 4ull;
    if (tableEnd > totalSize) {
        outReason = "truncated DXBC part table";
        return false;
    }
    u32 expectedPtype = UINT32_MAX;
    if (expectedStage == ShaderStage::Fragment)
        expectedPtype = 0u;
    else if (expectedStage == ShaderStage::Vertex)
        expectedPtype = 1u;
    else if (expectedStage == ShaderStage::Compute)
        expectedPtype = 5u;
    else {
        outReason = "unsupported shader stage for DXIL";
        return false;
    }
    bool foundDxil = false;
    for (u32 i = 0u; i < partCount; ++i) {
        const u32 partOffset = ReadU32LE(data.Data() + 32u + static_cast<size_t>(i) * 4u);
        if (partOffset < tableEnd || partOffset > totalSize || totalSize - partOffset < 8ull) {
            outReason = "corrupt DXBC part offset";
            return false;
        }
        const u32 partSize = ReadU32LE(data.Data() + partOffset + 4u);
        if (partSize > totalSize - (static_cast<u64>(partOffset) + 8ull)) {
            outReason = "corrupt DXBC part length";
            return false;
        }
        if (memcmp(data.Data() + partOffset, "DXIL", 4u) == 0) {
            if (partSize < 24u) {
                outReason = "truncated DXIL program header";
                return false;
            }
            const u8* hdr = data.Data() + partOffset + 8u;
            const u32 programVersion = ReadU32LE(hdr + 0u);
            const u32 sizeInU32 = ReadU32LE(hdr + 4u);
            const u32 dxilMagic = ReadU32LE(hdr + 8u);
            const u32 bitcodeOffset = ReadU32LE(hdr + 16u);
            const u32 bitcodeSize = ReadU32LE(hdr + 20u);
            if (dxilMagic != 0x4C495844u || static_cast<u64>(sizeInU32) * 4ull > partSize) {
                outReason = "invalid DXIL program magic or length";
                return false;
            }
            if (bitcodeOffset > partSize - 8u || bitcodeSize < 4u ||
                bitcodeSize > (partSize - 8u) - bitcodeOffset) {
                outReason = "invalid DXIL bitcode range";
                return false;
            }
            const u8* bc = hdr + 8u + bitcodeOffset;
            if (bc[0] != 'B' || bc[1] != 'C' || bc[2] != 0xC0u || bc[3] != 0xDEu) {
                outReason = "invalid DXIL LLVM bitcode magic";
                return false;
            }
            const u32 major = (programVersion >> 4u) & 0xFu;
            const u32 ptype = (programVersion >> 16u) & 0xFFFFu;
            if (major < 6u) {
                outReason = "DXIL requires Shader Model 6.0+";
                return false;
            }
            if (ptype != expectedPtype) {
                outReason = "DXIL shader stage mismatch";
                return false;
            }
            foundDxil = true;
        }
    }
    if (!foundDxil) {
        outReason = "missing DXIL bytecode chunk";
        return false;
    }
    outReason = "";
    return true;
}
// Direct (pre-library) owners can destroy a device immediately after a failed
// queue signal. Never keep their allocator, window wrapper, log, or C++ device.
// Reserve the transfer storage before accepting work. The Win32 process heap
// outlives every client allocator. No heap allocation is needed during loss.
struct RetiredQueue {
    RetiredQueue* next = nullptr;
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    ID3D12Fence* fence = nullptr;
    HANDLE event = nullptr;
    u64 serial = 0;
    u64 marker = 0;
    u32 count = 0;
    // Frames, native slots, backing heaps, failed compute, and the remaining
    // attachments (readback, chain, signature, two descriptors and timestamps).
    IUnknown* objects[kFrames * 6 + kSlots * 3 + kHeaps + kMaxComputePasses * 2 + 7];

    template <class T> void Take(T*& value) noexcept {
        if (value) {
            objects[count++] = value;
            value = nullptr;
        }
    }

    bool Finished() noexcept {
        if (FAILED(device->GetDeviceRemovedReason())) {
            return true;
        }
        if (!marker) {
            if (serial < UINT64_MAX - 1 && queue->Signal(fence, serial + 1) == S_OK) {
                marker = ++serial;
            }
            return false;
        }
        const u64 value = fence->GetCompletedValue();
        return value != UINT64_MAX && value >= marker;
    }

    static RetiredQueue* Reserve() noexcept {
        void* memory = HeapAlloc(GetProcessHeap(), 0, sizeof(RetiredQueue));
        return memory ? new (memory) RetiredQueue : nullptr;
    }

    static void Release(RetiredQueue* record) noexcept {
        if (!record) {
            return;
        }
        for (u32 i = 0; i < record->count; ++i) {
            Drop(record->objects[i]);
        }
        Drop(record->queue);
        Drop(record->fence);
        if (record->event) {
            CloseHandle(record->event);
        }
        Drop(record->device);
        record->~RetiredQueue();
        HeapFree(GetProcessHeap(), 0, record);
    }
};

// No callback can outlive the module. A new device opening or closing takes
// one whole list, works without a lock, then returns any unfinished queues.
// An unresponsive queue stays isolated. It is never reused as a device.
std::atomic<RetiredQueue*> retiredQueues{nullptr};

void KeepQueue(RetiredQueue* record) noexcept {
    record->next = retiredQueues.load(std::memory_order_relaxed);
    while (!retiredQueues.compare_exchange_weak(record->next, record, std::memory_order_release,
                                                std::memory_order_relaxed)) {
    }
}

void CollectQueues() noexcept {
    RetiredQueue* record = retiredQueues.exchange(nullptr, std::memory_order_acquire);
    while (record) {
        RetiredQueue* next = record->next;
        if (record->Finished()) {
            RetiredQueue::Release(record);
        } else {
            KeepQueue(record);
        }
        record = next;
    }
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
u32 D3D12Surface::Dpi() const noexcept {
    const HWND hwnd = static_cast<HWND>(m_window);
    if (!IsWindow(hwnd))
        return 96u;
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        const auto fn = reinterpret_cast<GetDpiForWindowFn>(GetProcAddress(user32, "GetDpiForWindow"));
        if (fn) {
            const UINT dpi = fn(hwnd);
            if (dpi > 0u)
                return static_cast<u32>(dpi);
        }
    }
    return 96u;
}

struct D3D12Device::Impl {
    D3D12Device& owner;
    D3D12Surface& surface;
    D3D12Diagnostics& log;
    IDXGIFactory6* factory = nullptr;
    ID3D12Device* dev = nullptr;
    u32 cacheVendorId = 0;
    u32 cacheDeviceId = 0;
    char cacheDriverVersion[24]{}; // four decimal uint16 fields and three separators
    ID3D12CommandQueue* queue = nullptr;
    ID3D12Fence* fence = nullptr;
    RetiredQueue* reserve = nullptr;
    bool closing = false;
    ID3D12Resource* heldReadback = nullptr;
    ID3D12PipelineState* heldPipelines[kMaxComputePasses]{};
    ID3D12RootSignature* heldRoots[kMaxComputePasses]{};
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    ID3D12QueryHeap* timestampHeap = nullptr;
    ID3D12Resource* timestampReadback = nullptr;
    u64 timestampFrequency = 0;
    bool timestampAttempted = false;
#endif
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
    HRESULT lastFatalHr = S_OK;
#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
    HRESULT injectPresentHr = S_OK;
#endif
    HeapBlock blocks[kHeaps]{};
    Frame frames[kFrames]{};
    struct Signal {
        u64 serial;
        u64 token;
    };
    Signal signals[kFrames]{};
    Native objects[kSlots]{};
    // Full raw handles keep deferred generations separate from newly reused slots.
    // Tombstones prevent duplicate insertion while preserving O(1) average lookup.
    Native* Find(ResourceKind kind, u64 raw, bool create = false) {
        if (!raw)
            return nullptr;
        const u32 pos = static_cast<u32>((raw ^ (raw >> 24) ^ (u64(kind) * 2654435761u)) % kSlots);
        Native* firstFree = nullptr;
        for (u32 i = 0; i < kSlots; ++i) {
            auto& n = objects[(pos + i) % kSlots];
            if (n.slotState == 1u) {
                if (n.raw == raw && n.kind == kind)
                    return &n;
                continue;
            }
            if (!firstFree)
                firstFree = &n;
            if (n.slotState == 0u)
                break;
        }
        if (create && firstFree) {
            *firstFree = {};
            firstFree->slotState = 1u;
            firstFree->kind = kind;
            firstFree->raw = raw;
            return firstFree;
        }
        return nullptr;
    }
    Native* View(TextureViewHandle h) {
        ErrorCode code{};
        auto* view = owner.m_textureViews.Find(h, code);
        return view ? Find(ResourceKind::Texture, view->texture.value) : nullptr;
    }
    void KeepUnfinished(u64 marker) noexcept;
    void Release(Native& n);
    Result<void> Init(bool validation);
    Result<void> Status(HRESULT hr, const char* origin);
    void ReadDredDiagnostics() noexcept;
    void Audit();
    void AuditLiveObjects() noexcept;
    Result<void> Wait(u64 value);
    Result<void> Allocate(Native& n, D3D12_RESOURCE_DESC desc, D3D12_HEAP_FLAGS flags,
                          const TextureDesc* texture = nullptr);
    Result<void> Begin(Frame& frame, u64 bytes);
    Result<void> CheckStream(const CommandBuffer& commands);
    Result<void> Send(Frame& frame, u64 token);
    Result<void> SendReadback(Frame& frame, ID3D12Resource*& destination);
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
