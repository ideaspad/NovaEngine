#include "device/device_base.hpp"

#include <atomic>
#include <string.h>
#include <utility>

#include "binding/binding.hpp"
#include "binding/pipeline.hpp"
#include "commands/command_encoder.hpp"
#include "hash/hash.hpp"
#include "resources/format.hpp"

namespace nova::rhi {

namespace {

std::atomic<u32> g_deviceEpochCounter{0};
[[maybe_unused]] constexpr size_t kDirectWriteAlignment = 4;

[[nodiscard]] u32 NextDeviceEpoch() noexcept {
    u32 current = g_deviceEpochCounter.load(std::memory_order_relaxed);
    for (;;) {
        if (current >= kHandleEpochMask) {
            // Device epoch space exhausted: refuse wrap-around so stale handles
            // from retired device epochs can never alias a newly created device.
            return 0u;
        }
        const u32 next = current + 1u;
        if (g_deviceEpochCounter.compare_exchange_weak(current, next, std::memory_order_relaxed)) {
            return next;
        }
    }
}

[[nodiscard]] bool AppendText(String& out, StringView text) noexcept {
    return out.TryAppend(text);
}

[[nodiscard]] bool AppendNumber(String& out, u64 value) noexcept {
    char buffer[24];
    size_t count = 0;
    if (value == 0) {
        buffer[count++] = '0';
    } else {
        char reversed[24];
        size_t digits = 0;
        while (value != 0) {
            reversed[digits++] = static_cast<char>('0' + (value % 10u));
            value /= 10u;
        }
        while (digits > 0) {
            buffer[count++] = reversed[--digits];
        }
    }
    return out.TryAppend(StringView(buffer, count));
}

[[nodiscard]] Feature CompressionFeatureForFormat(Format format) noexcept {
    switch (format) {
        case Format::BC1RGBAUnorm:
        case Format::BC2RGBAUnorm:
        case Format::BC3RGBAUnorm:
        case Format::BC4RUnorm:
        case Format::BC5RGUnorm:
        case Format::BC6HRGBUfloat:
        case Format::BC7RGBAUnorm:
            return Feature::TextureCompressionBC;
        case Format::ETC2RGB8Unorm:
        case Format::ETC2RGBA8Unorm:
            return Feature::TextureCompressionETC2;
        case Format::ASTC4x4Unorm:
            return Feature::TextureCompressionASTC;
        default:
            return Feature::None;
    }
}

[[nodiscard]] bool ResolveDeviceAspects(Format format, TextureAspect requested, TextureAspect* out,
                                        u32& outCount) noexcept {
    const FormatInfo info = GetFormatInfo(format);
    if (!info.known) {
        return false;
    }
    if (requested == TextureAspect::Color) {
        if (info.depth || info.stencil) {
            return false;
        }
        out[0] = TextureAspect::Color;
        outCount = 1u;
        return true;
    }
    if (requested == TextureAspect::Depth) {
        if (!info.depth) {
            return false;
        }
        out[0] = TextureAspect::Depth;
        outCount = 1u;
        return true;
    }
    if (requested == TextureAspect::Stencil) {
        if (!info.stencil) {
            return false;
        }
        out[0] = TextureAspect::Stencil;
        outCount = 1u;
        return true;
    }
    if (requested == TextureAspect::All) {
        if (info.depth && info.stencil) {
            out[0] = TextureAspect::Depth;
            out[1] = TextureAspect::Stencil;
            outCount = 2u;
            return true;
        }
        if (info.depth) {
            out[0] = TextureAspect::Depth;
            outCount = 1u;
            return true;
        }
        if (info.stencil) {
            out[0] = TextureAspect::Stencil;
            outCount = 1u;
            return true;
        }
        out[0] = TextureAspect::Color;
        outCount = 1u;
        return true;
    }
    return false;
}

[[nodiscard]] bool SafeAddSizeLocal(size_t a, size_t b, size_t& out) noexcept {
    if (a > static_cast<size_t>(-1) - b) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] bool SafeMulSizeLocal(size_t a, size_t b, size_t& out) noexcept {
    if (a != 0u && b > static_cast<size_t>(-1) / a) {
        return false;
    }
    out = a * b;
    return true;
}

void MergeBufferValidRange(detail::PodVec<BufferValidRange>& ranges, AllocatorContext allocator, u64 offset, u64 size) noexcept {
    if (size == 0u) {
        return;
    }
    if (!ranges.GetAllocator().IsValid()) {
        ranges = detail::PodVec<BufferValidRange>(allocator);
    }
    if (!ranges.Reserve(ranges.Size() + 1u)) {
        return;
    }
    const u64 end = offset + size;
    BufferValidRange incoming{offset, size};
    size_t pos = 0;
    while (pos < ranges.Size() && ranges.TryGet(pos)->offset < offset) {
        ++pos;
    }
    if (!ranges.TryPushBack(incoming)) {
        return;
    }
    for (size_t i = ranges.Size() - 1u; i > pos; --i) {
        *ranges.TryGet(i) = *ranges.TryGet(i - 1u);
    }
    *ranges.TryGet(pos) = incoming;
    while (pos + 1u < ranges.Size()) {
        BufferValidRange* cur = ranges.TryGet(pos);
        BufferValidRange* next = ranges.TryGet(pos + 1u);
        const u64 curEnd = cur->offset + cur->size;
        if (next->offset > curEnd) {
            break;
        }
        const u64 nextEnd = next->offset + next->size;
        if (nextEnd > curEnd) {
            cur->size = nextEnd - cur->offset;
        }
        for (size_t i = pos + 1u; i + 1u < ranges.Size(); ++i) {
            *ranges.TryGet(i) = *ranges.TryGet(i + 1u);
        }
        ranges.PopBack();
    }
    while (pos > 0u) {
        BufferValidRange* prev = ranges.TryGet(pos - 1u);
        BufferValidRange* cur = ranges.TryGet(pos);
        const u64 prevEnd = prev->offset + prev->size;
        if (cur->offset > prevEnd) {
            break;
        }
        const u64 curEnd = cur->offset + cur->size;
        if (curEnd > prevEnd) {
            prev->size = curEnd - prev->offset;
        }
        for (size_t i = pos; i + 1u < ranges.Size(); ++i) {
            *ranges.TryGet(i) = *ranges.TryGet(i + 1u);
        }
        ranges.PopBack();
        --pos;
    }
    (void)end;
}

[[nodiscard]] bool IsBufferRangeCovered(const detail::PodVec<BufferValidRange>& ranges, u64 offset, u64 size) noexcept {
    if (size == 0u) {
        return false;
    }
    const u64 end = offset + size;
    u64 cursor = offset;
    for (size_t i = 0; i < ranges.Size(); ++i) {
        const BufferValidRange* r = ranges.TryGet(i);
        const u64 rEnd = r->offset + r->size;
        if (rEnd <= cursor) {
            continue;
        }
        if (r->offset > cursor) {
            return false;
        }
        if (rEnd >= end) {
            return true;
        }
        cursor = rEnd;
    }
    return cursor >= end;
}

void SubtractBufferValidRange(detail::PodVec<BufferValidRange>& ranges, AllocatorContext allocator, u64 offset,
                              u64 size) noexcept {
    if (size == 0u || ranges.Size() == 0u) {
        return;
    }
    const u64 cutEnd = offset + size;
    size_t i = 0u;
    while (i < ranges.Size()) {
        BufferValidRange* cur = ranges.TryGet(i);
        const u64 curStart = cur->offset;
        const u64 curEnd = curStart + cur->size;
        if (curEnd <= offset) {
            ++i;
            continue;
        }
        if (curStart >= cutEnd) {
            break;
        }
        if (curStart >= offset && curEnd <= cutEnd) {
            for (size_t k = i; k + 1u < ranges.Size(); ++k) {
                *ranges.TryGet(k) = *ranges.TryGet(k + 1u);
            }
            ranges.PopBack();
            continue;
        }
        if (curStart < offset && curEnd > cutEnd) {
            const BufferValidRange right{cutEnd, curEnd - cutEnd};
            cur->size = offset - curStart;
            if (!ranges.GetAllocator().IsValid()) {
                ranges = detail::PodVec<BufferValidRange>(allocator);
                return;
            }
            if (ranges.Reserve(ranges.Size() + 1u) && ranges.TryPushBack(right)) {
                const size_t insertPos = i + 1u;
                for (size_t k = ranges.Size() - 1u; k > insertPos; --k) {
                    *ranges.TryGet(k) = *ranges.TryGet(k - 1u);
                }
                *ranges.TryGet(insertPos) = right;
            }
            break;
        }
        if (curStart < offset) {
            cur->size = offset - curStart;
            ++i;
        } else {
            cur->offset = cutEnd;
            cur->size = curEnd - cutEnd;
            ++i;
        }
    }
}

} // namespace

namespace detail {

namespace {

[[nodiscard]] size_t HashBackendBucket(u64 backendId, size_t mask) noexcept {
    u64 x = backendId;
    x ^= x >> 33u;
    x *= UINT64_C(0xff51afd7ed558ccd);
    x ^= x >> 33u;
    x *= UINT64_C(0xc4ceb9fe1a85ec53);
    x ^= x >> 33u;
    return static_cast<size_t>(x) & mask;
}

[[nodiscard]] bool SafeMulBytes(size_t count, size_t stride, size_t& outBytes) noexcept {
    if (stride == 0u || count > static_cast<size_t>(-1) / stride) {
        return false;
    }
    outBytes = count * stride;
    return true;
}

inline constexpr size_t kInvalidBackendBucket = static_cast<size_t>(-1);

} // namespace

// ---- RawResourceTable ------------------------------------------------------

RawResourceTable::~RawResourceTable() noexcept { ReleaseStorage(); }

RawResourceTable::RawResourceTable(RawResourceTable&& other) noexcept
    : m_allocator(other.m_allocator),
      m_ops(other.m_ops),
      m_data(other.m_data),
      m_size(other.m_size),
      m_capacity(other.m_capacity),
      m_liveCount(other.m_liveCount),
      m_quarantinedCount(other.m_quarantinedCount),
      m_maxCapacity(other.m_maxCapacity),
      m_epoch(other.m_epoch),
      m_freeHead(other.m_freeHead),
      m_freeTail(other.m_freeTail) {
    other.m_data = nullptr;
    other.m_size = 0;
    other.m_capacity = 0;
    other.m_liveCount = 0;
    other.m_quarantinedCount = 0;
    other.m_epoch = 0;
    other.m_freeHead = kInvalidIndex32;
    other.m_freeTail = kInvalidIndex32;
}

RawResourceTable& RawResourceTable::operator=(RawResourceTable&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    ReleaseStorage();
    m_allocator = other.m_allocator;
    m_ops = other.m_ops;
    m_data = other.m_data;
    m_size = other.m_size;
    m_capacity = other.m_capacity;
    m_liveCount = other.m_liveCount;
    m_quarantinedCount = other.m_quarantinedCount;
    m_maxCapacity = other.m_maxCapacity;
    m_epoch = other.m_epoch;
    m_freeHead = other.m_freeHead;
    m_freeTail = other.m_freeTail;
    other.m_data = nullptr;
    other.m_size = 0;
    other.m_capacity = 0;
    other.m_liveCount = 0;
    other.m_quarantinedCount = 0;
    other.m_epoch = 0;
    other.m_freeHead = kInvalidIndex32;
    other.m_freeTail = kInvalidIndex32;
    return *this;
}

void RawResourceTable::ReleaseStorage() noexcept {
    if (m_data != nullptr && m_ops != nullptr) {
        u8* base = static_cast<u8*>(m_data);
        for (size_t i = m_size; i > 0u; --i) {
            m_ops->destroySlot(base + (i - 1u) * m_ops->slotSize);
        }
        (void)m_allocator.DeallocateRaw(m_data, m_capacity * m_ops->slotSize, m_ops->slotAlign);
    }
    m_data = nullptr;
    m_size = 0;
    m_capacity = 0;
}

bool RawResourceTable::Reserve(size_t newCapacity) noexcept {
    if (newCapacity <= m_capacity) {
        return true;
    }
    if (m_ops == nullptr || !m_allocator.IsValid()) {
        return false;
    }
    size_t bytes = 0;
    if (!SafeMulBytes(newCapacity, m_ops->slotSize, bytes)) {
        return false;
    }
    void* fresh = m_allocator.AllocateRaw(bytes, m_ops->slotAlign);
    if (fresh == nullptr) {
        return false;
    }
    if (m_data != nullptr) {
        u8* dst = static_cast<u8*>(fresh);
        u8* src = static_cast<u8*>(m_data);
        for (size_t i = 0; i < m_size; ++i) {
            m_ops->relocateSlot(dst + i * m_ops->slotSize, src + i * m_ops->slotSize);
        }
        (void)m_allocator.DeallocateRaw(m_data, m_capacity * m_ops->slotSize, m_ops->slotAlign);
    }
    m_data = fresh;
    m_capacity = newCapacity;
    return true;
}

Result<void> RawResourceTable::Initialize(AllocatorContext allocator, size_t initialCapacity, u32 epoch,
                                          size_t maxCapacity, size_t defaultMaxCapacity,
                                          const ResourceTableOps* ops) noexcept {
    constexpr size_t kHardLimit = static_cast<size_t>(kHandleIndexMask) + 1u;
    if (!allocator.IsValid() || ops == nullptr || initialCapacity == 0u || epoch == 0u || epoch > kHandleEpochMask ||
        initialCapacity > kHardLimit) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.ResourceTable", "invalid table init parameters", 1));
    }
    size_t effectiveMax = maxCapacity;
    if (effectiveMax == 0u) {
        effectiveMax = initialCapacity > defaultMaxCapacity ? initialCapacity : defaultMaxCapacity;
    }
    if (effectiveMax < initialCapacity || effectiveMax > kHardLimit) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.ResourceTable",
                                                         "invalid table max capacity budget", 2));
    }
    size_t bytes = 0;
    if (!SafeMulBytes(initialCapacity, ops->slotSize, bytes)) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.ResourceTable", "table allocation failed", 3));
    }
    void* fresh = allocator.AllocateRaw(bytes, ops->slotAlign);
    if (fresh == nullptr) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.ResourceTable", "table allocation failed", 3));
    }
    ReleaseStorage();
    m_allocator = allocator;
    m_ops = ops;
    m_data = fresh;
    m_size = 0;
    m_capacity = initialCapacity;
    m_epoch = epoch;
    m_liveCount = 0;
    m_quarantinedCount = 0;
    m_maxCapacity = effectiveMax;
    m_freeHead = kInvalidIndex32;
    m_freeTail = kInvalidIndex32;
    return Result<void>::Success();
}

Result<u64> RawResourceTable::Add(void* record, u64 backendObjectId) noexcept {
    if (m_epoch == 0u || m_ops == nullptr) {
        return Result<u64>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "RHI.ResourceTable", "table not initialized", 1));
    }
    u8* base = static_cast<u8*>(m_data);
    while (m_freeHead != kInvalidIndex32) {
        const u32 index = m_freeHead;
        if (base == nullptr || index >= m_size) {
            m_freeHead = kInvalidIndex32;
            m_freeTail = kInvalidIndex32;
            break;
        }
        void* rawSlot = base + static_cast<size_t>(index) * m_ops->slotSize;
        auto* hdr = static_cast<ResourceSlotHeader*>(rawSlot);
        m_freeHead = hdr->nextFree;
        if (m_freeHead == kInvalidIndex32) {
            m_freeTail = kInvalidIndex32;
        }
        hdr->nextFree = kInvalidIndex32;
        if (hdr->alive || hdr->quarantined) {
            continue;
        }
        if (hdr->generation >= kHandleGenerationMask) {
            hdr->quarantined = true;
            ++m_quarantinedCount;
            continue;
        }
        hdr->generation = hdr->generation == 0u ? 1u : hdr->generation + 1u;
        hdr->alive = true;
        hdr->backendId = backendObjectId;
        m_ops->assignOrResetRecord(rawSlot, record);
        ++m_liveCount;
        const u64 h = (static_cast<u64>(m_epoch & kHandleEpochMask) << kHandleEpochShift) |
                      (static_cast<u64>(hdr->generation & kHandleGenerationMask) << kHandleGenerationShift) |
                      static_cast<u64>(index & kHandleIndexMask);
        return Result<u64>::Success(h);
    }

    if (m_size >= m_maxCapacity) {
        return Result<u64>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.ResourceTable",
                                                        "resource table capacity budget exceeded", 2));
    }
    if (m_size >= m_capacity) {
        size_t nextCap = m_capacity == 0u ? 1u : m_capacity;
        nextCap = nextCap <= m_maxCapacity / 2u ? nextCap * 2u : m_maxCapacity;
        if (nextCap <= m_size) {
            nextCap = m_size + 1u;
        }
        if (nextCap > m_maxCapacity) {
            nextCap = m_maxCapacity;
        }
        if (!Reserve(nextCap)) {
            return Result<u64>::Failure(
                    NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.ResourceTable", "table growth allocation failed", 3));
        }
    }
    const size_t index = m_size;
    void* rawSlot = static_cast<u8*>(m_data) + index * m_ops->slotSize;
    m_ops->constructNewSlot(rawSlot, record);
    auto* hdr = static_cast<ResourceSlotHeader*>(rawSlot);
    hdr->alive = true;
    hdr->quarantined = false;
    hdr->generation = 1u;
    hdr->nextFree = kInvalidIndex32;
    hdr->backendId = backendObjectId;
    ++m_size;
    ++m_liveCount;
    const u64 h = (static_cast<u64>(m_epoch & kHandleEpochMask) << kHandleEpochShift) |
                  (static_cast<u64>(1u & kHandleGenerationMask) << kHandleGenerationShift) |
                  static_cast<u64>(static_cast<u32>(index) & kHandleIndexMask);
    return Result<u64>::Success(h);
}

const ResourceSlotHeader* RawResourceTable::ResolveConst(u64 handleRaw, ErrorCode& outError) const noexcept {
    const auto* slot = ResolveDependency(handleRaw, outError);
    if (slot && slot->retiring) {
        outError = ErrorCode::InvalidState;
        return nullptr;
    }
    return slot;
}

const ResourceSlotHeader* RawResourceTable::ResolveDependency(u64 handleRaw, ErrorCode& outError) const noexcept {
    if (handleRaw == 0u) {
        outError = ErrorCode::InvalidHandle;
        return nullptr;
    }
    const u32 epoch = static_cast<u32>((handleRaw >> kHandleEpochShift) & kHandleEpochMask);
    if (m_epoch == 0u || epoch != m_epoch) {
        outError = ErrorCode::CrossContext;
        return nullptr;
    }
    const u32 index = static_cast<u32>(handleRaw & kHandleIndexMask);
    if (index >= m_size || m_data == nullptr || m_ops == nullptr) {
        outError = ErrorCode::InvalidHandle;
        return nullptr;
    }
    const auto* slot = reinterpret_cast<const ResourceSlotHeader*>(static_cast<const u8*>(m_data) +
                                                                   static_cast<size_t>(index) * m_ops->slotSize);
    const u32 gen = static_cast<u32>((handleRaw >> kHandleGenerationShift) & kHandleGenerationMask);
    if (!slot->alive || slot->generation != gen) {
        outError = ErrorCode::InvalidHandle;
        return nullptr;
    }
    outError = ErrorCode::Ok;
    return slot;
}

bool RawResourceTable::Remove(u64 handleRaw, ErrorCode& outError, u64& outBackendId) noexcept {
    auto* slot = const_cast<ResourceSlotHeader*>(ResolveConst(handleRaw, outError));
    if (slot == nullptr) {
        return false;
    }
    const u32 index = static_cast<u32>(handleRaw & kHandleIndexMask);
    outBackendId = slot->backendId;
    slot->alive = false;
    slot->backendId = 0;
    m_ops->assignOrResetRecord(slot, nullptr);
    --m_liveCount;
    if (slot->generation >= kHandleGenerationMask) {
        slot->quarantined = true;
        slot->nextFree = kInvalidIndex32;
        ++m_quarantinedCount;
        return true;
    }
    slot->nextFree = kInvalidIndex32;
    if (m_freeTail == kInvalidIndex32 || m_freeTail >= m_size) {
        m_freeHead = index;
        m_freeTail = index;
    } else {
        auto* tail = reinterpret_cast<ResourceSlotHeader*>(static_cast<u8*>(m_data) +
                                                           static_cast<size_t>(m_freeTail) * m_ops->slotSize);
        tail->nextFree = index;
        m_freeTail = index;
    }
    return true;
}

bool RawResourceTable::GetBackendId(u64 handleRaw, u64& outBackendId, ErrorCode& outError) const noexcept {
    const ResourceSlotHeader* slot = ResolveConst(handleRaw, outError);
    if (slot == nullptr) {
        return false;
    }
    outBackendId = slot->backendId;
    return true;
}

// ---- RawBackendObjectTable -------------------------------------------------

RawBackendObjectTable::~RawBackendObjectTable() noexcept { ReleaseStorage(); }

RawBackendObjectTable::RawBackendObjectTable(RawBackendObjectTable&& other) noexcept
    : m_allocator(other.m_allocator),
      m_layout(other.m_layout),
      m_liveData(other.m_liveData),
      m_liveSize(other.m_liveSize),
      m_liveCapacity(other.m_liveCapacity),
      m_retiredData(other.m_retiredData),
      m_retiredBucketCount(other.m_retiredBucketCount),
      m_epoch(other.m_epoch),
      m_maxSlotCapacity(other.m_maxSlotCapacity),
      m_retiredMaxCapacity(other.m_retiredMaxCapacity),
      m_liveCount(other.m_liveCount),
      m_retiredCount(other.m_retiredCount) {
    other.m_liveData = nullptr;
    other.m_liveSize = 0;
    other.m_liveCapacity = 0;
    other.m_retiredData = nullptr;
    other.m_retiredBucketCount = 0;
    other.m_epoch = 0;
    other.m_liveCount = 0;
    other.m_retiredCount = 0;
}

RawBackendObjectTable& RawBackendObjectTable::operator=(RawBackendObjectTable&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    ReleaseStorage();
    m_allocator = other.m_allocator;
    m_layout = other.m_layout;
    m_liveData = other.m_liveData;
    m_liveSize = other.m_liveSize;
    m_liveCapacity = other.m_liveCapacity;
    m_retiredData = other.m_retiredData;
    m_retiredBucketCount = other.m_retiredBucketCount;
    m_epoch = other.m_epoch;
    m_maxSlotCapacity = other.m_maxSlotCapacity;
    m_retiredMaxCapacity = other.m_retiredMaxCapacity;
    m_liveCount = other.m_liveCount;
    m_retiredCount = other.m_retiredCount;
    other.m_liveData = nullptr;
    other.m_liveSize = 0;
    other.m_liveCapacity = 0;
    other.m_retiredData = nullptr;
    other.m_retiredBucketCount = 0;
    other.m_epoch = 0;
    other.m_liveCount = 0;
    other.m_retiredCount = 0;
    return *this;
}

void RawBackendObjectTable::ReleaseStorage() noexcept {
    if (m_liveData != nullptr) {
        (void)m_allocator.DeallocateRaw(m_liveData, m_liveCapacity * m_layout.liveStride, m_layout.liveAlign);
    }
    if (m_retiredData != nullptr) {
        (void)m_allocator.DeallocateRaw(m_retiredData, m_retiredBucketCount * m_layout.retiredStride,
                                        m_layout.retiredAlign);
    }
    m_liveData = nullptr;
    m_liveSize = 0;
    m_liveCapacity = 0;
    m_retiredData = nullptr;
    m_retiredBucketCount = 0;
}

Result<void> RawBackendObjectTable::Initialize(AllocatorContext allocator, size_t initialSlotCapacity, u32 epoch,
                                               size_t maxSlotCapacity, size_t defaultMaxSlotCapacity,
                                               size_t retiredCapacity, const BackendTableLayout& layout) noexcept {
    constexpr size_t kHardLimit = static_cast<size_t>(kHandleIndexMask) + 1u;
    if (!allocator.IsValid() || initialSlotCapacity == 0u || epoch == 0u || epoch > kHandleEpochMask ||
        initialSlotCapacity > kHardLimit || retiredCapacity == 0u) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BackendIndex",
                                                         "invalid backend index init parameters", 1));
    }
    size_t effectiveMax = maxSlotCapacity;
    if (effectiveMax == 0u) {
        effectiveMax = initialSlotCapacity > defaultMaxSlotCapacity ? initialSlotCapacity : defaultMaxSlotCapacity;
    }
    if (effectiveMax < initialSlotCapacity || effectiveMax > kHardLimit) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BackendIndex",
                                                         "invalid backend index slot budget", 2));
    }
    if (retiredCapacity > (static_cast<size_t>(1u) << 23u)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BackendIndex",
                                                         "retired bucket budget overflow", 3));
    }
    size_t bucketCount = 16u;
    while (bucketCount < retiredCapacity * 2u) {
        bucketCount *= 2u;
    }

    size_t liveBytes = 0;
    size_t retiredBytes = 0;
    if (!SafeMulBytes(initialSlotCapacity, layout.liveStride, liveBytes)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.BackendIndex",
                                                         "live slot table allocation failed", 4));
    }
    void* liveBuf = allocator.AllocateRaw(liveBytes, layout.liveAlign);
    if (liveBuf == nullptr) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.BackendIndex",
                                                         "live slot table allocation failed", 4));
    }
    if (!SafeMulBytes(bucketCount, layout.retiredStride, retiredBytes)) {
        (void)allocator.DeallocateRaw(liveBuf, liveBytes, layout.liveAlign);
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.BackendIndex",
                                                         "retired bucket table allocation failed", 5));
    }
    void* retiredBuf = allocator.AllocateRaw(retiredBytes, layout.retiredAlign);
    if (retiredBuf == nullptr) {
        (void)allocator.DeallocateRaw(liveBuf, liveBytes, layout.liveAlign);
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.BackendIndex",
                                                         "retired bucket table allocation failed", 5));
    }
    memset(retiredBuf, 0, retiredBytes);

    ReleaseStorage();
    m_allocator = allocator;
    m_layout = layout;
    m_liveData = liveBuf;
    m_liveSize = 0;
    m_liveCapacity = initialSlotCapacity;
    m_retiredData = retiredBuf;
    m_retiredBucketCount = bucketCount;
    m_epoch = epoch;
    m_maxSlotCapacity = effectiveMax;
    m_retiredMaxCapacity = retiredCapacity;
    m_liveCount = 0;
    m_retiredCount = 0;
    return Result<void>::Success();
}

void RawBackendObjectTable::Clear() noexcept {
    if (m_liveData != nullptr && m_liveSize > 0u) {
        memset(m_liveData, 0, m_liveSize * m_layout.liveStride);
    }
    if (m_retiredData != nullptr && m_retiredBucketCount > 0u) {
        memset(m_retiredData, 0, m_retiredBucketCount * m_layout.retiredStride);
    }
    m_liveCount = 0;
    m_retiredCount = 0;
}

void RawBackendObjectTable::ResetForNewEpoch(u32 newEpoch) noexcept {
    Clear();
    m_epoch = (newEpoch != 0u && newEpoch <= kHandleEpochMask) ? newEpoch : 0u;
}

Result<void> RawBackendObjectTable::Insert(u64 handleRaw, u64 backendId, const void* objSrc) noexcept {
    if (m_epoch == 0u) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "RHI.BackendIndex", "backend index not initialized", 1));
    }
    if (handleRaw == 0u || backendId == 0u) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidHandle, "RHI.BackendIndex", "invalid handle or backendId", 2));
    }
    const u32 hEpoch = static_cast<u32>((handleRaw >> kHandleEpochShift) & kHandleEpochMask);
    if (hEpoch != m_epoch) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::CrossContext, "RHI.BackendIndex",
                                                         "handle belongs to a different device epoch", 3));
    }
    const size_t index = static_cast<size_t>(handleRaw & kHandleIndexMask);
    if (index >= m_maxSlotCapacity) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.BackendIndex",
                                                         "backend index slot budget exceeded", 4));
    }
    if (index >= m_liveSize) {
        const size_t needed = index + 1u;
        if (needed > m_liveCapacity) {
            size_t nextCap = m_liveCapacity == 0u ? 1u : m_liveCapacity;
            while (nextCap < needed && nextCap < m_maxSlotCapacity) {
                nextCap = nextCap <= m_maxSlotCapacity / 2u ? nextCap * 2u : m_maxSlotCapacity;
            }
            if (nextCap < needed) {
                nextCap = needed;
            }
            size_t bytes = 0;
            if (!SafeMulBytes(nextCap, m_layout.liveStride, bytes)) {
                return Result<void>::Failure(
                        NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.BackendIndex", "backend index growth failed", 5));
            }
            void* fresh = m_allocator.AllocateRaw(bytes, m_layout.liveAlign);
            if (fresh == nullptr) {
                return Result<void>::Failure(
                        NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.BackendIndex", "backend index growth failed", 5));
            }
            if (m_liveData != nullptr) {
                if (m_liveSize > 0u) {
                    memcpy(fresh, m_liveData, m_liveSize * m_layout.liveStride);
                }
                (void)m_allocator.DeallocateRaw(m_liveData, m_liveCapacity * m_layout.liveStride, m_layout.liveAlign);
            }
            m_liveData = fresh;
            m_liveCapacity = nextCap;
        }
        memset(static_cast<u8*>(m_liveData) + m_liveSize * m_layout.liveStride, 0,
               (needed - m_liveSize) * m_layout.liveStride);
        m_liveSize = needed;
    }
    u8* slotBytes = static_cast<u8*>(m_liveData) + index * m_layout.liveStride;
    auto* hdr = reinterpret_cast<BackendLiveSlotHeader*>(slotBytes);
    if (hdr->occupied) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::AlreadyExists, "RHI.BackendIndex", "live backend slot is still occupied", 7));
    }
    hdr->occupied = true;
    hdr->generation = static_cast<u32>((handleRaw >> kHandleGenerationShift) & kHandleGenerationMask);
    hdr->handleRaw = handleRaw;
    hdr->backendId = backendId;
    memcpy(slotBytes + m_layout.liveObjOffset, objSrc, m_layout.objSize);
    ++m_liveCount;
    return Result<void>::Success();
}

u8* RawBackendObjectTable::ResolveLiveBytes(u64 handleRaw) const noexcept {
    if (m_epoch == 0u || handleRaw == 0u || m_liveData == nullptr) {
        return nullptr;
    }
    const u32 hEpoch = static_cast<u32>((handleRaw >> kHandleEpochShift) & kHandleEpochMask);
    if (hEpoch != m_epoch) {
        return nullptr;
    }
    const size_t index = static_cast<size_t>(handleRaw & kHandleIndexMask);
    if (index >= m_liveSize) {
        return nullptr;
    }
    const u32 hGen = static_cast<u32>((handleRaw >> kHandleGenerationShift) & kHandleGenerationMask);
    u8* bytes = static_cast<u8*>(m_liveData) + index * m_layout.liveStride;
    const auto* slot = reinterpret_cast<const BackendLiveSlotHeader*>(bytes);
    if (!slot->occupied || slot->generation != hGen || slot->handleRaw != handleRaw) {
        return nullptr;
    }
    return bytes;
}

void* RawBackendObjectTable::Find(u64 handleRaw) const noexcept {
    u8* bytes = ResolveLiveBytes(handleRaw);
    return bytes != nullptr ? bytes + m_layout.liveObjOffset : nullptr;
}

size_t RawBackendObjectTable::FindRetiredBucket(u64 backendId) const noexcept {
    if (backendId == 0u || m_retiredData == nullptr || m_retiredBucketCount == 0u) {
        return kInvalidBackendBucket;
    }
    const size_t mask = m_retiredBucketCount - 1u;
    size_t pos = HashBackendBucket(backendId, mask);
    for (size_t probed = 0; probed < m_retiredBucketCount; ++probed) {
        const auto* bucket = reinterpret_cast<const BackendRetiredBucketHeader*>(
                static_cast<const u8*>(m_retiredData) + pos * m_layout.retiredStride);
        if (!bucket->occupied) {
            return kInvalidBackendBucket;
        }
        if (bucket->backendId == backendId) {
            return pos;
        }
        pos = (pos + 1u) & mask;
    }
    return kInvalidBackendBucket;
}

Result<void> RawBackendObjectTable::DetachToRetired(u64 handleRaw, u64 expectedBackendId) noexcept {
    if (m_epoch == 0u || m_retiredBucketCount == 0u) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "RHI.BackendIndex", "backend index not initialized", 1));
    }
    u8* bytes = ResolveLiveBytes(handleRaw);
    const auto* slot = reinterpret_cast<const BackendLiveSlotHeader*>(bytes);
    if (slot == nullptr || expectedBackendId == 0u || slot->backendId != expectedBackendId) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidHandle, "RHI.BackendIndex",
                                                         "live backend object mismatch on retire", 2));
    }
    if (m_retiredCount >= m_retiredMaxCapacity) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.BackendIndex",
                                                         "retired backend object capacity exceeded", 3));
    }
    const size_t mask = m_retiredBucketCount - 1u;
    size_t pos = HashBackendBucket(expectedBackendId, mask);
    for (size_t probed = 0; probed < m_retiredBucketCount; ++probed) {
        u8* bucketBytes = static_cast<u8*>(m_retiredData) + pos * m_layout.retiredStride;
        auto* bucket = reinterpret_cast<BackendRetiredBucketHeader*>(bucketBytes);
        if (!bucket->occupied) {
            bucket->occupied = true;
            bucket->handleRaw = slot->handleRaw;
            bucket->backendId = expectedBackendId;
            memcpy(bucketBytes + m_layout.retiredObjOffset, bytes + m_layout.liveObjOffset, m_layout.objSize);
            ++m_retiredCount;
            memset(bytes, 0, m_layout.liveStride);
            --m_liveCount;
            return Result<void>::Success();
        }
        if (bucket->backendId == expectedBackendId) {
            return Result<void>::Failure(
                    NOVA_RHI_MAKE_ERROR(ErrorCode::AlreadyExists, "RHI.BackendIndex", "duplicate retired backendId", 4));
        }
        pos = (pos + 1u) & mask;
    }
    return Result<void>::Failure(
            NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.BackendIndex", "retired hash table saturated", 5));
}

void* RawBackendObjectTable::FindRetired(u64 backendId) const noexcept {
    const size_t pos = FindRetiredBucket(backendId);
    if (pos == kInvalidBackendBucket) {
        return nullptr;
    }
    return static_cast<u8*>(m_retiredData) + pos * m_layout.retiredStride + m_layout.retiredObjOffset;
}

bool RawBackendObjectTable::TakeRetired(u64 backendId, void* outObj, u64* outHandleRaw) noexcept {
    const size_t pos = FindRetiredBucket(backendId);
    if (pos == kInvalidBackendBucket) {
        return false;
    }
    u8* bytes = static_cast<u8*>(m_retiredData);
    u8* targetBytes = bytes + pos * m_layout.retiredStride;
    auto* target = reinterpret_cast<BackendRetiredBucketHeader*>(targetBytes);
    memcpy(outObj, targetBytes + m_layout.retiredObjOffset, m_layout.objSize);
    if (outHandleRaw != nullptr) {
        *outHandleRaw = target->handleRaw;
    }
    const size_t mask = m_retiredBucketCount - 1u;
    size_t hole = pos;
    size_t cur = (pos + 1u) & mask;
    for (;;) {
        u8* curBytes = bytes + cur * m_layout.retiredStride;
        auto* curBucket = reinterpret_cast<BackendRetiredBucketHeader*>(curBytes);
        if (!curBucket->occupied) {
            break;
        }
        const size_t ideal = HashBackendBucket(curBucket->backendId, mask);
        const size_t distCur = (cur - ideal) & mask;
        const size_t distHole = (hole - ideal) & mask;
        if (distHole < distCur) {
            memcpy(bytes + hole * m_layout.retiredStride, curBytes, m_layout.retiredStride);
            hole = cur;
        }
        cur = (cur + 1u) & mask;
    }
    memset(bytes + hole * m_layout.retiredStride, 0, m_layout.retiredStride);
    --m_retiredCount;
    return true;
}

bool RawBackendObjectTable::TakeImmediate(u64 handleRaw, u64 expectedBackendId, void* outObj) noexcept {
    u8* bytes = ResolveLiveBytes(handleRaw);
    const auto* slot = reinterpret_cast<const BackendLiveSlotHeader*>(bytes);
    if (slot == nullptr || expectedBackendId == 0u || slot->backendId != expectedBackendId) {
        return false;
    }
    memcpy(outObj, bytes + m_layout.liveObjOffset, m_layout.objSize);
    memset(bytes, 0, m_layout.liveStride);
    --m_liveCount;
    return true;
}

bool RawBackendObjectTable::Take(u64 handleRaw, u64 backendId, void* outObj) noexcept {
    if (TakeRetired(backendId, outObj, nullptr)) {
        return true;
    }
    return TakeImmediate(handleRaw, backendId, outObj);
}

} // namespace detail

GraphicsCapabilityReport QueryGraphicsCapabilities(const IDevice& device) noexcept {
    const DeviceCaps caps = device.GetCaps();
    GraphicsCapabilityReport report{};
    report.backend = caps.backend;
    report.tier = caps.tier;
    report.isLiveHardwareReport = caps.limits.isLiveHardwareReport;
    report.textureStages.maxVertexTextureUnits = EffectiveVertexTextureUnits(caps.limits);
    report.textureStages.maxFragmentTextureUnits = EffectiveFragmentTextureUnits(caps.limits);
    report.textureStages.maxCombinedTextureUnits = EffectiveCombinedTextureUnits(caps.limits);
    report.textureStages.hasPerStageLimits = caps.limits.hasPerStageTextureUnitLimits;
    report.vertexInput.maxVertexBuffers = caps.limits.maxVertexBuffers;
    report.vertexInput.maxVertexAttributes = caps.limits.maxVertexAttributes;
    report.vertexInput.maxVertexBufferStride =
            caps.limits.maxVertexBufferStride == 0u ? 4096u : caps.limits.maxVertexBufferStride;
    report.vertexInput.maxVertexBufferOffset = caps.limits.maxVertexBufferOffset;
    report.vertexInput.supportsIntegerAttributes = caps.limits.supportsIntegerVertexAttributes;
    report.vertexInput.supportsInstancedStepRate = caps.limits.supportsInstancedStepRate;
    report.vertexInput.supportsVertexBufferOffset = caps.limits.supportsVertexBufferOffset;

    const FormatCapabilities rgba8 = device.GetFormatCapabilities(Format::RGBA8Unorm);
    const FormatCapabilities rgba8Srgb = device.GetFormatCapabilities(Format::RGBA8Srgb);
    const FormatCapabilities r8 = device.GetFormatCapabilities(Format::R8Unorm);
    const FormatCapabilities r32f = device.GetFormatCapabilities(Format::R32Float);
    const FormatCapabilities rgba16f = device.GetFormatCapabilities(Format::RGBA16Float);
    const FormatCapabilities d24s8 = device.GetFormatCapabilities(Format::D24UnormS8Uint);
    const FormatCapabilities d32f = device.GetFormatCapabilities(Format::D32Float);
    report.formats.rgba8Unorm = rgba8.status == CapabilityStatus::Supported && rgba8.sampled;
    report.formats.rgba8UnormSrgb = rgba8Srgb.status == CapabilityStatus::Supported && rgba8Srgb.sampled;
    report.formats.r8Unorm = r8.status == CapabilityStatus::Supported && r8.sampled;
    report.formats.r32Float = r32f.status == CapabilityStatus::Supported && r32f.sampled;
    report.formats.r32FloatLinearFilter = r32f.status == CapabilityStatus::Supported && r32f.linearFilter;
    report.formats.rgba16Float = rgba16f.status == CapabilityStatus::Supported && rgba16f.sampled;
    report.formats.d24UnormS8Uint = d24s8.status == CapabilityStatus::Supported && d24s8.sampled;
    report.formats.d32Float = d32f.status == CapabilityStatus::Supported && d32f.sampled;

    report.readback.rowAlignment = caps.limits.readbackRowAlignment == 0u ? 1u : caps.limits.readbackRowAlignment;
    report.readback.offsetAlignment =
            caps.limits.readbackOffsetAlignment == 0u ? 1u : caps.limits.readbackOffsetAlignment;
    report.readback.supportsAsyncReadback = caps.limits.supportsAsyncReadback;
    report.supportsDrawIndexedIndirect = caps.limits.supportsDrawIndexedIndirect;
    return report;
}

RequirementReport CheckDeviceRequirements(const DeviceCaps& caps, const DeviceRequirements& requirements) noexcept {
    RequirementReport report;
    RequirementMismatch& mismatch = report.mismatch;
    mismatch.requestedBackend = requirements.backend;
    mismatch.actualBackend = caps.backend;
    mismatch.backendMismatch =
            requirements.backend != BackendType::Auto && requirements.backend != caps.backend;
    const u64 actualFeatures = static_cast<u64>(caps.features);
    mismatch.missingFeatures =
            static_cast<Feature>(static_cast<u64>(requirements.requiredFeatures) & ~actualFeatures);
    mismatch.missingOptionalFeatures =
            static_cast<Feature>(static_cast<u64>(requirements.optionalFeatures) & ~actualFeatures);
    if (requirements.checkLimits) {
        const Limits& requested = requirements.requiredLimits;
        const Limits& actual = caps.limits;
        auto checkLimit = [&](const char* field, u64 requestedValue, u64 actualValue) {
            if (requestedValue > actualValue && mismatch.failedLimitCount < mismatch.failedLimitFields.Size()) {
                const u32 index = mismatch.failedLimitCount++;
                mismatch.failedLimitFields[index] = field;
                mismatch.failedLimitRequested[index] = requestedValue;
                mismatch.failedLimitActual[index] = actualValue;
            }
        };
        checkLimit("maxTextureDimension2D", requested.maxTextureDimension2D, actual.maxTextureDimension2D);
        checkLimit("maxTextureDimension3D", requested.maxTextureDimension3D, actual.maxTextureDimension3D);
        checkLimit("maxTextureArrayLayers", requested.maxTextureArrayLayers, actual.maxTextureArrayLayers);
        checkLimit("maxBindGroups", requested.maxBindGroups, actual.maxBindGroups);
        checkLimit("maxBindingsPerBindGroup", requested.maxBindingsPerBindGroup, actual.maxBindingsPerBindGroup);
        checkLimit("maxSampledTexturesPerShaderStage", requested.maxSampledTexturesPerShaderStage,
                   actual.maxSampledTexturesPerShaderStage);
        checkLimit("maxColorAttachments", requested.maxColorAttachments, actual.maxColorAttachments);
        checkLimit("maxVertexBuffers", requested.maxVertexBuffers, actual.maxVertexBuffers);
        checkLimit("maxVertexAttributes", requested.maxVertexAttributes, actual.maxVertexAttributes);
        checkLimit("maxBufferSize", requested.maxBufferSize, actual.maxBufferSize);
        checkLimit("maxUniformBufferBindingSize", requested.maxUniformBufferBindingSize,
                   actual.maxUniformBufferBindingSize);
        checkLimit("maxStorageBufferBindingSize", requested.maxStorageBufferBindingSize,
                   actual.maxStorageBufferBindingSize);
        if (requested.hasPerStageTextureUnitLimits) {
            checkLimit("maxVertexTextureImageUnits", requested.maxVertexTextureImageUnits,
                       EffectiveVertexTextureUnits(actual));
            checkLimit("maxFragmentTextureImageUnits", requested.maxFragmentTextureImageUnits,
                       EffectiveFragmentTextureUnits(actual));
            checkLimit("maxCombinedTextureImageUnits", requested.maxCombinedTextureImageUnits,
                       EffectiveCombinedTextureUnits(actual));
        }
    }
    report.satisfied = !mismatch.backendMismatch && mismatch.missingFeatures == Feature::None &&
                       mismatch.failedLimitCount == 0;
    return report;
}

Result<void> FormatRequirementMismatch(const RequirementMismatch& mismatch, AllocatorContext allocator,
                                       String& outDiagnostic) noexcept {
    if (!outDiagnostic.GetAllocator().IsValid()) {
        outDiagnostic = String(allocator);
    }
    if (!outDiagnostic.GetAllocator().IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.Device"),
                                           StringView("diagnostic allocator is invalid"), 0});
    }
    if (!outDiagnostic.TryAssign(StringView())) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.Device"), StringView("diagnostic reset failed"), 0});
    }
    if (mismatch.backendMismatch) {
        if (!AppendText(outDiagnostic, StringView("backend requested ")) ||
            !AppendText(outDiagnostic, StringView(BackendTypeName(mismatch.requestedBackend))) ||
            !AppendText(outDiagnostic, StringView(" actual ")) ||
            !AppendText(outDiagnostic, StringView(BackendTypeName(mismatch.actualBackend))) ||
            !AppendText(outDiagnostic, StringView("; "))) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.Device"),
                                               StringView("diagnostic append failed"), 0});
        }
    }
    const char* featureNames[24] = {};
    const u32 requiredCount = AppendFeatureNames(mismatch.missingFeatures, featureNames, 24);
    for (u32 i = 0; i < requiredCount; ++i) {
        if (!AppendText(outDiagnostic, StringView("missing required feature: ")) ||
            !AppendText(outDiagnostic, StringView(featureNames[i])) ||
            !AppendText(outDiagnostic, StringView("; "))) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.Device"),
                                               StringView("diagnostic append failed"), 1});
        }
    }
    const u32 optionalCount = AppendFeatureNames(mismatch.missingOptionalFeatures, featureNames, 24);
    for (u32 i = 0; i < optionalCount; ++i) {
        if (!AppendText(outDiagnostic, StringView("missing optional feature: ")) ||
            !AppendText(outDiagnostic, StringView(featureNames[i])) ||
            !AppendText(outDiagnostic, StringView("; "))) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.Device"),
                                               StringView("diagnostic append failed"), 2});
        }
    }
    for (u32 i = 0; i < mismatch.failedLimitCount; ++i) {
        if (!AppendText(outDiagnostic, StringView("limit ")) ||
            !AppendText(outDiagnostic, StringView(mismatch.failedLimitFields[i])) ||
            !AppendText(outDiagnostic, StringView(" requested ")) ||
            !AppendNumber(outDiagnostic, mismatch.failedLimitRequested[i]) ||
            !AppendText(outDiagnostic, StringView(" actual ")) ||
            !AppendNumber(outDiagnostic, mismatch.failedLimitActual[i]) ||
            !AppendText(outDiagnostic, StringView("; "))) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.Device"),
                                               StringView("diagnostic append failed"), 3});
        }
    }
    return Result<void>::Success();
}

DeviceBase::DeviceBase(AllocatorContext allocator, const DeviceCaps& caps, const DeviceDesc& desc) noexcept
    : m_allocator(allocator), m_caps(caps), m_epoch(NextDeviceEpoch()) {
    bool ok = allocator.IsValid() && m_epoch != 0u;
    const size_t ringBytes = desc.uploadRingBytes == 0 ? kDefaultUploadRingBytes : desc.uploadRingBytes;
    if (ok) {
        ok = m_uploadRing.Initialize(allocator, ringBytes, m_epoch).IsOk();
    }
    if (ok) {
        ok = m_deferred.Initialize(allocator, 256).IsOk();
    }
    if (ok) {
        ok = InitializeResourceTables();
    }
    m_initialized = ok;
    m_lost = false;
    m_lostReason = ErrorCode::Ok;
    m_lastSubmittedValue = 0;
    m_completedValue = 0;
    m_lastSubmittedToken = SubmissionToken{};
    m_nextBackendId = 0;
    m_nextPreflightReservationId = 0;
    m_activePreflightReservationId = 0;
}

DeviceBase::~DeviceBase() = default;

#if defined(__GNUC__) || defined(__clang__)
#define NOVA_RHI_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_RHI_NOINLINE __declspec(noinline)
#else
#define NOVA_RHI_NOINLINE
#endif

NOVA_RHI_NOINLINE Error DeviceBase::MakeShippingError(ErrorCode code, u32 position) noexcept {
    return Error{code, StringView(), StringView(), position};
}

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
Error DeviceBase::MakeError(ErrorCode code, const char* message, u32 position) noexcept {
    return Error{code, StringView("RHI.Device"), StringView(message), position};
}
#endif

Result<void> DeviceBase::EnsureOperational() const noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "device is not initialized"));
    }
    if (m_lost) {
        return Result<void>::Failure(
                MakeError(m_lostReason == ErrorCode::Ok ? ErrorCode::DeviceLost : m_lostReason, "device is lost"));
    }
    return Result<void>::Success();
}

Result<void> DeviceBase::EnsureInitialized() const noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "device is not initialized"));
    }
    return Result<void>::Success();
}

void DeviceBase::MarkDeviceLost(ErrorCode reason) noexcept {
    AbandonTextureRetirements();
    m_retiringKinds = 0;
    m_lost = true;
    m_lostReason = reason == ErrorCode::Ok ? ErrorCode::DeviceLost : reason;
    OnDeviceLostMarked(m_lostReason);
    if (m_initialized && m_deferred.PendingCount() > 0u) {
        (void)ForceDrainDeferredDeletions();
    }
}

void DeviceBase::EnqueueAllDeferredForTeardown() noexcept {
    if (m_initialized) {
        (void)ForceDrainDeferredDeletions();
    }
}

size_t DeviceBase::ForceDrainDeferredDeletions() noexcept {
    if (!m_initialized) {
        return 0u;
    }
    const size_t drained = m_deferred.ForceDrain(&DeviceBase::DeferredDestroyThunk, this);
    const u64 queuePeak = m_deferred.PeakDepth();
    if (queuePeak > m_peakDeferredQueueDepth) {
        m_peakDeferredQueueDepth = queuePeak;
    }
    return drained;
}

size_t DeviceBase::ForceDrainOldestDeferredDeletions(size_t maxCount) noexcept {
    if (!m_initialized) {
        return 0u;
    }
    const size_t drained = m_deferred.ForceDrainOldest(maxCount, &DeviceBase::DeferredDestroyThunk, this);
    const u64 queuePeak = m_deferred.PeakDepth();
    if (queuePeak > m_peakDeferredQueueDepth) {
        m_peakDeferredQueueDepth = queuePeak;
    }
    return drained;
}

void DeviceBase::TrackExternalResourceCreated(RhiResourceCategory category, u64 byteSize) noexcept {
    RecordLedgerCategoryCreate(category, byteSize);
}

void DeviceBase::TrackExternalResourceDestroyed(RhiResourceCategory category, u64 byteSize) noexcept {
    RecordLedgerCategoryImmediateDestroy(category, byteSize);
}

RhiResourceLedgerSnapshot DeviceBase::QueryResourceLedger() const noexcept {
    RhiResourceLedgerSnapshot snapshot{};
    snapshot.deviceEpoch = m_epoch;
    const u64 queuePeak = m_deferred.PeakDepth();
    snapshot.peakDeferredQueueDepth = queuePeak > m_peakDeferredQueueDepth ? queuePeak : m_peakDeferredQueueDepth;
    snapshot.forcedDrainCount = m_accumulatedForcedDrains + m_deferred.ForcedDrainCount();
    for (size_t i = 0; i < kRhiResourceCategoryCount; ++i) {
        const auto category = static_cast<RhiResourceCategory>(i);
        RhiResourceCategoryStats& dst = snapshot.categories[i];
        const LedgerCategoryState& src = m_ledger[i];
        dst.liveCount = src.liveCount;
        dst.liveBytes = src.liveBytes;
        dst.peakCount = src.peakCount;
        dst.peakBytes = src.peakBytes;
        dst.totalCreated = src.totalCreated;
        dst.totalDestroyed = src.totalDestroyed;
        dst.pendingDeferredCount = m_deferred.PendingCountForCategory(category);
        dst.pendingDeferredBytes = m_deferred.PendingBytesForCategory(category);
        snapshot.totalLiveCount += dst.liveCount;
        snapshot.totalLiveBytes += dst.liveBytes;
        snapshot.totalPendingDeferredCount += dst.pendingDeferredCount;
        snapshot.totalPendingDeferredBytes += dst.pendingDeferredBytes;
    }
    return snapshot;
}

size_t DeviceBase::FormatLeakSummary(char* outBuf, size_t cap) const noexcept {
    return FormatResourceLeakSummary(QueryResourceLedger(), outBuf, cap);
}

u64 DeviceBase::LookupResourceByteSize(ResourceKind kind, u64 handleRaw) const noexcept {
    ErrorCode code = ErrorCode::Ok;
    switch (kind) {
        case ResourceKind::Buffer: {
            const BufferRecord* rec = m_buffers.FindDependency(BufferHandle(handleRaw), code);
            return rec != nullptr ? rec->desc.size : 0u;
        }
        case ResourceKind::Texture: {
            const TextureRecord* rec = m_textures.FindDependency(TextureHandle(handleRaw), code);
            return rec != nullptr ? rec->byteSize : 0u;
        }
        case ResourceKind::ShaderModule: {
            const ShaderRecord* rec = m_shaders.FindDependency(ShaderModuleHandle(handleRaw), code);
            return rec != nullptr ? static_cast<u64>(rec->desc.source.Size()) : 0u;
        }
        default:
            return 0u;
    }
}

void DeviceBase::RecordLedgerCategoryCreate(RhiResourceCategory category, u64 byteSize) noexcept {
    const size_t idx = static_cast<size_t>(category);
    if (idx >= kRhiResourceCategoryCount) {
        return;
    }
    LedgerCategoryState& state = m_ledger[idx];
    ++state.liveCount;
    state.liveBytes += byteSize;
    ++state.totalCreated;
    if (state.liveCount > state.peakCount) {
        state.peakCount = state.liveCount;
    }
    if (state.liveBytes > state.peakBytes) {
        state.peakBytes = state.liveBytes;
    }
}

void DeviceBase::RecordLedgerCategoryImmediateDestroy(RhiResourceCategory category, u64 byteSize) noexcept {
    const size_t idx = static_cast<size_t>(category);
    if (idx >= kRhiResourceCategoryCount) {
        return;
    }
    LedgerCategoryState& state = m_ledger[idx];
    if (state.liveCount > 0u) {
        --state.liveCount;
    }
    if (state.liveBytes >= byteSize) {
        state.liveBytes -= byteSize;
    } else {
        state.liveBytes = 0u;
    }
    ++state.totalDestroyed;
}

void DeviceBase::RecordLedgerCreate(ResourceKind kind, u64 byteSize) noexcept {
    RhiResourceCategory category = RhiResourceCategory::Buffer;
    if (TryResourceKindToCategory(kind, category)) {
        RecordLedgerCategoryCreate(category, byteSize);
    }
}

void DeviceBase::RecordLedgerRetire(ResourceKind kind, u64 byteSize) noexcept {
    RhiResourceCategory category = RhiResourceCategory::Buffer;
    if (!TryResourceKindToCategory(kind, category)) {
        return;
    }
    LedgerCategoryState& state = m_ledger[static_cast<size_t>(category)];
    if (state.liveCount > 0u) {
        --state.liveCount;
    }
    if (state.liveBytes >= byteSize) {
        state.liveBytes -= byteSize;
    } else {
        state.liveBytes = 0u;
    }
}

void DeviceBase::RecordLedgerImmediateDestroy(ResourceKind kind, u64 byteSize) noexcept {
    RhiResourceCategory category = RhiResourceCategory::Buffer;
    if (TryResourceKindToCategory(kind, category)) {
        RecordLedgerCategoryImmediateDestroy(category, byteSize);
    }
}

void DeviceBase::RecordLedgerDeferredComplete(ResourceKind kind) noexcept {
    RhiResourceCategory category = RhiResourceCategory::Buffer;
    if (!TryResourceKindToCategory(kind, category)) {
        return;
    }
    ++m_ledger[static_cast<size_t>(category)].totalDestroyed;
}

u32 DeviceBase::AllocateNextDeviceEpoch() noexcept { return NextDeviceEpoch(); }

bool DeviceBase::IsResourceContentsInvalidated(ResourceKind kind, u64 handleRaw) const noexcept {
    if (!m_initialized) {
        return false;
    }
    ErrorCode code = ErrorCode::Ok;
    if (kind == ResourceKind::Buffer) {
        const BufferRecord* record = m_buffers.FindDependency(BufferHandle(handleRaw), code);
        return record != nullptr && record->contentsInvalidated;
    }
    if (kind == ResourceKind::Texture) {
        const TextureRecord* record = m_textures.Find(TextureHandle(handleRaw), code);
        return record != nullptr && record->contentsInvalidated;
    }
    return false;
}

bool DeviceBase::IsCommandBufferPartiallyExecuted(u64 commandBufferId) const noexcept {
    if (commandBufferId == 0) {
        return false;
    }
    for (size_t i = 0; i < m_partiallyExecutedCommandIds.Size(); ++i) {
        if (m_partiallyExecutedCommandIds[i] == commandBufferId) {
            return true;
        }
    }
    return false;
}

void DeviceBase::ClearResourceContentsInvalidated(ResourceKind kind, u64 handleRaw) noexcept {
    ErrorCode code = ErrorCode::Ok;
    if (kind == ResourceKind::Buffer) {
        BufferRecord* record = m_buffers.Find(BufferHandle(handleRaw), code);
        if (record != nullptr) {
            record->contentsInvalidated = false;
        }
    } else if (kind == ResourceKind::Texture) {
        TextureRecord* record = m_textures.Find(TextureHandle(handleRaw), code);
        if (record != nullptr) {
            record->contentsInvalidated = false;
        }
    }
}

void DeviceBase::ResetPartialExecutionTracking() noexcept {
    for (size_t i = 0; i < m_partiallyExecutedCommandIds.Size(); ++i) {
        m_partiallyExecutedCommandIds[i] = 0u;
    }
    m_partiallyExecutedCursor = 0u;
}

Result<u32> DeviceBase::GetSamplerRefCount(SamplerHandle handle) const noexcept {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<u32>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    const SamplerRecord* record = m_samplers.Find(handle, code);
    if (record == nullptr) {
        return Result<u32>::Failure(MakeError(code, "sampler handle is stale or invalid"));
    }
    return Result<u32>::Success(record->refCount);
}

bool DeviceBase::GetResourceBackendId(ResourceKind kind, u64 handleRaw, u64& outBackendId,
                                      ErrorCode& outError) const noexcept {
    outBackendId = 0;
    if (!m_initialized) {
        outError = ErrorCode::InvalidState;
        return false;
    }
    switch (kind) {
        case ResourceKind::Buffer: return m_buffers.GetBackendId(BufferHandle(handleRaw), outBackendId, outError);
        case ResourceKind::Texture: return m_textures.GetBackendId(TextureHandle(handleRaw), outBackendId, outError);
        case ResourceKind::TextureView:
            return m_textureViews.GetBackendId(TextureViewHandle(handleRaw), outBackendId, outError);
        case ResourceKind::Sampler: return m_samplers.GetBackendId(SamplerHandle(handleRaw), outBackendId, outError);
        case ResourceKind::ShaderModule:
            return m_shaders.GetBackendId(ShaderModuleHandle(handleRaw), outBackendId, outError);
        case ResourceKind::BindGroupLayout:
            return m_bindGroupLayouts.GetBackendId(BindGroupLayoutHandle(handleRaw), outBackendId, outError);
        case ResourceKind::BindGroup:
            return m_bindGroups.GetBackendId(BindGroupHandle(handleRaw), outBackendId, outError);
        case ResourceKind::PipelineLayout:
            return m_pipelineLayouts.GetBackendId(PipelineLayoutHandle(handleRaw), outBackendId, outError);
        case ResourceKind::RenderPipeline:
            return m_pipelines.GetBackendId(RenderPipelineHandle(handleRaw), outBackendId, outError);
        case ResourceKind::Fence: return m_fences.GetBackendId(FenceHandle(handleRaw), outBackendId, outError);
        case ResourceKind::Swapchain:
#if NOVA_RHI_ENABLE_SWAPCHAIN
            return m_swapchains.GetBackendId(SwapchainHandle(handleRaw), outBackendId, outError);
#else
            outError = ErrorCode::UnsupportedPlatform;
            return false;
#endif
    }
    outError = ErrorCode::InvalidArgument;
    return false;
}

bool DeviceBase::InitializeResourceTables() noexcept {
    bool ok = m_buffers.Initialize(m_allocator, kInitialBufferCapacity, m_epoch, kDefaultResourceTableBudget).IsOk();
    if (ok) {
        ok = m_textures.Initialize(m_allocator, kInitialTextureCapacity, m_epoch, kDefaultResourceTableBudget).IsOk();
    }
    if (ok) {
        ok = m_textureViews.Initialize(m_allocator, kInitialTextureViewCapacity, m_epoch, kDefaultResourceTableBudget)
                     .IsOk();
    }
    if (ok) {
        ok = m_samplers.Initialize(m_allocator, kInitialSamplerCapacity, m_epoch, 1024u).IsOk();
    }
    if (ok) {
        ok = m_shaders.Initialize(m_allocator, kInitialShaderCapacity, m_epoch, 1024u).IsOk();
    }
    if (ok) {
        ok = m_bindGroupLayouts.Initialize(m_allocator, kInitialBindGroupLayoutCapacity, m_epoch, 512u).IsOk();
    }
    if (ok) {
        ok = m_bindGroups.Initialize(m_allocator, kInitialBindGroupCapacity, m_epoch, kDefaultResourceTableBudget).IsOk();
    }
    if (ok) {
        ok = m_pipelineLayouts.Initialize(m_allocator, kInitialPipelineLayoutCapacity, m_epoch, 512u).IsOk();
    }
    if (ok) {
        ok = m_pipelines.Initialize(m_allocator, kInitialPipelineCapacity, m_epoch, 1024u).IsOk();
    }
    if (ok) {
        ok = m_fences.Initialize(m_allocator, kInitialFenceCapacity, m_epoch, 1024u).IsOk();
    }
#if NOVA_RHI_ENABLE_SWAPCHAIN
    if (ok) {
        ok = m_swapchains.Initialize(m_allocator, kInitialSwapchainCapacity, m_epoch, 128u).IsOk();
    }
#endif
    return ok;
}

bool DeviceBase::ResetResourceTablesForNewEpoch(u32 newEpoch) noexcept {
    if (!m_allocator.IsValid() || newEpoch == 0u || newEpoch > kHandleEpochMask) {
        return false;
    }
    m_epoch = newEpoch;
    AbandonTextureRetirements();
    m_retiringKinds = 0;
    m_uploadRing.ResetForNewEpoch(newEpoch);
    ResetPartialExecutionTracking();
    const u64 queuePeak = m_deferred.PeakDepth();
    if (queuePeak > m_peakDeferredQueueDepth) {
        m_peakDeferredQueueDepth = queuePeak;
    }
    m_accumulatedForcedDrains += m_deferred.ForcedDrainCount();
    if (m_deferred.PendingCount() > 0u) {
        ++m_accumulatedForcedDrains;
    }
    for (size_t i = 0; i < kRhiResourceCategoryCount; ++i) {
        const u64 pending = m_deferred.PendingCountForCategory(static_cast<RhiResourceCategory>(i));
        m_ledger[i].totalDestroyed += m_ledger[i].liveCount + pending;
        m_ledger[i].liveCount = 0u;
        m_ledger[i].liveBytes = 0u;
    }
    m_deferred.Reset();
    m_lastSubmittedValue = 0;
    m_completedValue = 0;
    m_lastSubmittedToken = SubmissionToken{};
    m_activePreflightReservationId = 0;
    // Invalidate all old tables before any fallible allocation for the new epoch.
    detail::RawResourceTable* const tables[] = {
        &m_buffers.m_raw,
        &m_textures.m_raw,
        &m_textureViews.m_raw,
        &m_samplers.m_raw,
        &m_shaders.m_raw,
        &m_bindGroupLayouts.m_raw,
        &m_bindGroups.m_raw,
        &m_pipelineLayouts.m_raw,
        &m_pipelines.m_raw,
        &m_fences.m_raw,
#if NOVA_RHI_ENABLE_SWAPCHAIN
        &m_swapchains.m_raw,
#endif
    };
    for (auto* table : tables) {
        *table = detail::RawResourceTable{};
    }
    return InitializeResourceTables() && m_deferred.Initialize(m_allocator, 256).IsOk();
}

Result<void> DeviceBase::ValidateDirectBufferWrite(BufferHandle buffer, u64 offset, u64 sizeBytes) noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    ErrorCode code = ErrorCode::Ok;
    BufferRecord* record = m_buffers.Find(buffer, code);
    if (record == nullptr) {
        return Result<void>::Failure(MakeError(code, "buffer handle is stale or invalid"));
    }
    if (!HasUsage(record->desc.usage, BufferUsage::CopyDst) &&
        !HasUsage(record->desc.usage, BufferUsage::MapWrite)) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidArgument, "buffer usage does not allow host writes"));
    }
    if (offset > record->desc.size || sizeBytes > record->desc.size - offset) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidArgument, "write range exceeds buffer size"));
    }
    if (sizeBytes != 0) {
        if (!record->writtenRanges.GetAllocator().IsValid()) {
            record->writtenRanges = detail::PodVec<BufferValidRange>(m_allocator);
        }
        if (!record->writtenRanges.Reserve(record->writtenRanges.Size() + 1u)) {
            return Result<void>::Failure(MakeError(ErrorCode::OutOfMemory, "buffer range reservation failed"));
        }
    }
    return Result<void>::Success();
}

void DeviceBase::CommitDirectBufferWrite(BufferHandle buffer, u64 offset, u64 sizeBytes) noexcept {
    if (sizeBytes == 0u) {
        return;
    }
    ErrorCode code = ErrorCode::Ok;
    BufferRecord* record = m_buffers.Find(buffer, code);
    if (record == nullptr) {
        return;
    }
    if (offset == 0 && sizeBytes == record->desc.size) {
        record->contentsInvalidated = false;
    }
    RecordCommittedBufferWrite(buffer, offset, sizeBytes);
    OnBufferWrite(buffer.value, offset, sizeBytes);
}

Result<void> DeviceBase::ValidateAndTrackDirectBufferWrite(BufferHandle buffer, u64 offset, u64 sizeBytes) noexcept {
    const Result<void> valid = ValidateDirectBufferWrite(buffer, offset, sizeBytes);
    if (valid.IsOk()) {
        CommitDirectBufferWrite(buffer, offset, sizeBytes);
    }
    return valid;
}

// A transfer keeps the slot available for inspection, returning old views and
// collecting completed work. Later submissions must not extend its lifetime.
const DeviceBase::TextureRecord* DeviceBase::FindTextureForSubmission(TextureHandle texture,
                                                                      ErrorCode& outCode) const noexcept {
    const auto* record = m_textures.Find(texture, outCode);
    if (record && record->retiring) {
        outCode = ErrorCode::InvalidState;
        return nullptr;
    }
    return record;
}

bool DeviceBase::ValidateTextureViewLive(TextureViewHandle view, ErrorCode& outCode) const noexcept {
    const TextureViewRecord* record = m_textureViews.Find(view, outCode);
    if (record == nullptr) {
        return false;
    }
    return FindTextureForSubmission(record->texture, outCode) != nullptr;
}

bool DeviceBase::ValidateBindGroupLive(BindGroupHandle group, ErrorCode& outCode) const noexcept {
    const BindGroupRecord* record = m_bindGroups.Find(group, outCode);
    if (record == nullptr) {
        return false;
    }
    if (!m_bindGroupLayouts.FindDependency(record->layout, outCode)) {
        return false;
    }
    for (size_t i = 0; i < record->entries.Size(); ++i) {
        const NormalizedBindGroupEntry* entry = record->entries.TryGet(i);
        if (entry == nullptr) {
            outCode = ErrorCode::InvalidState;
            return false;
        }
        if (entry->resource.kind == BindGroupResource::Kind::Buffer) {
            if (!m_buffers.FindDependency(BufferHandle(entry->resource.handle), outCode)) {
                return false;
            }
        } else if (entry->resource.kind == BindGroupResource::Kind::TextureView) {
            if (!ValidateTextureViewLive(TextureViewHandle(entry->resource.handle), outCode)) {
                return false;
            }
        } else if (entry->resource.kind == BindGroupResource::Kind::Sampler) {
            if (!m_samplers.IsAlive(SamplerHandle(entry->resource.handle), outCode)) {
                return false;
            }
        } else {
            outCode = ErrorCode::InvalidArgument;
            return false;
        }
    }
    outCode = ErrorCode::Ok;
    return true;
}

bool DeviceBase::ValidatePipelineLayoutLive(PipelineLayoutHandle layout, ErrorCode& outCode) const noexcept {
    const PipelineLayoutRecord* record = m_pipelineLayouts.FindDependency(layout, outCode);
    if (record == nullptr) {
        return false;
    }
    for (size_t i = 0; i < record->layouts.Size(); ++i) {
        if (!m_bindGroupLayouts.FindDependency(*record->layouts.TryGet(i), outCode)) {
            return false;
        }
    }
    outCode = ErrorCode::Ok;
    return true;
}

bool DeviceBase::ValidateRenderPipelineLive(RenderPipelineHandle pipeline, ErrorCode& outCode) const noexcept {
    const RenderPipelineRecord* record = m_pipelines.Find(pipeline, outCode);
    if (record == nullptr) {
        return false;
    }
    if (!ValidatePipelineLayoutLive(record->info.layout, outCode)) {
        return false;
    }
    if (!m_shaders.FindDependency(record->info.vertexShader, outCode)) {
        return false;
    }
    if (!m_shaders.FindDependency(record->info.fragmentShader, outCode)) {
        return false;
    }
    outCode = ErrorCode::Ok;
    return true;
}

void DeviceBase::DeferredDestroyThunk(void* context, const DeletionRecord& record) noexcept {
    if (context != nullptr) {
        auto* self = static_cast<DeviceBase*>(context);
        self->RecordLedgerDeferredComplete(record.kind);
        self->OnBackendDestroy(record.kind, record.handleRaw, record.backendObjectId);
    }
}

void DeviceBase::OnBackendCreate(ResourceKind, u64, u64) noexcept {}
void DeviceBase::OnBackendRetire(ResourceKind, u64, u64, SubmissionToken) noexcept {}
void DeviceBase::OnBackendDestroy(ResourceKind, u64, u64) noexcept {}
Result<void> DeviceBase::OnBackendPreflightFrame(const FramePreflightRequest&) const noexcept {
    return Result<void>::Success();
}
void DeviceBase::OnSubmissionPublished(SubmissionToken, const CommandBuffer&) noexcept {}
void DeviceBase::OnBufferWrite(u64, u64, u64) noexcept {}
void DeviceBase::OnSwapchainPresented(u64, u32, SubmissionToken) noexcept {}
void DeviceBase::OnDeviceLostMarked(ErrorCode) noexcept {}
void DeviceBase::OnDeviceError(ErrorCode, const char*) noexcept {}

BackendType DeviceBase::GetBackendType() const noexcept { return m_caps.backend; }
DeviceTier DeviceBase::GetTier() const noexcept { return m_caps.tier; }
Feature DeviceBase::GetFeatures() const noexcept { return m_caps.features; }
const Limits& DeviceBase::GetLimits() const noexcept { return m_caps.limits; }
DeviceCaps DeviceBase::GetCaps() const noexcept { return m_caps; }
FormatCapabilities DeviceBase::GetFormatCapabilities(Format format) const noexcept {
    return nova::rhi::GetFormatCapabilities(format, m_caps.tier);
}
u32 DeviceBase::GetEpoch() const noexcept { return m_epoch; }
bool DeviceBase::IsLost() const noexcept { return m_lost; }
ErrorCode DeviceBase::LostReason() const noexcept { return m_lostReason; }

Result<u64> DeviceBase::PublishRawResource(detail::RawResourceTable& table, void* record, ResourceKind kind) noexcept {
    const u64 backendId = ++m_nextBackendId;
    Result<u64> added = table.Add(record, backendId);
    if (added.IsOk()) {
        RecordLedgerCreate(kind, LookupResourceByteSize(kind, added.Value()));
        OnBackendCreate(kind, added.Value(), backendId);
    }
    return added;
}

template <typename Tag, typename Record>
Result<Handle<Tag>> DeviceBase::PublishResource(ResourceTable<Tag, Record>& table, Record&& record,
                                                ResourceKind kind) noexcept {
    const Result<u64> added = PublishRawResource(table.m_raw, &record, kind);
    if (added.IsErr()) {
        return Result<Handle<Tag>>::Failure(added.GetError());
    }
    return Result<Handle<Tag>>::Success(Handle<Tag>(added.Value()));
}

Result<BufferHandle> DeviceBase::CreateBuffer(const BufferDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<BufferHandle>::Failure(operational.GetError());
    }
    NormalizedBufferDesc normalized;
    const Result<void> normalize = NormalizeBufferDesc(desc, m_caps.limits, normalized);
    if (normalize.IsErr()) {
        return Result<BufferHandle>::Failure(
                MakeError(normalize.Code(), "buffer descriptor is invalid or exceeds limits", normalize.GetError().position));
    }
    if (HasUsage(normalized.usage, BufferUsage::Storage) &&
        !HasFeature(m_caps.features, Feature::StorageBuffer)) {
        return Result<BufferHandle>::Failure(
                MakeError(ErrorCode::UnsupportedPlatform, "StorageBuffer feature is unavailable"));
    }
    if (HasUsage(normalized.usage, BufferUsage::AccelerationStructure)) {
        return Result<BufferHandle>::Failure(
                MakeError(ErrorCode::UnsupportedPlatform, "acceleration structure buffers are unavailable"));
    }
    BufferRecord record;
    record.desc = normalized;
    record.writtenRanges = detail::PodVec<BufferValidRange>(m_allocator);
    return PublishResource(m_buffers, std::move(record), ResourceKind::Buffer);
}

Result<TextureHandle> DeviceBase::CreateTexture(const TextureDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<TextureHandle>::Failure(operational.GetError());
    }
    NormalizedTextureDesc normalized;
    const Result<void> normalize = NormalizeTextureDesc(desc, m_caps.limits, normalized);
    if (normalize.IsErr()) {
        return Result<TextureHandle>::Failure(
                MakeError(normalize.Code(), "texture descriptor is invalid or unsupported", normalize.GetError().position));
    }
    const Feature compressionFeature = CompressionFeatureForFormat(normalized.format);
    if (compressionFeature != Feature::None && !HasFeature(m_caps.features, compressionFeature)) {
        return Result<TextureHandle>::Failure(
                MakeError(ErrorCode::UnsupportedPlatform, "compressed texture format feature is unavailable"));
    }
    if (HasUsage(normalized.usage, TextureUsage::Storage) &&
        !HasFeature(m_caps.features, Feature::StorageTexture)) {
        return Result<TextureHandle>::Failure(
                MakeError(ErrorCode::UnsupportedPlatform, "StorageTexture feature is unavailable"));
    }
    u64 byteSize = 0;
    const Result<void> sizeResult = ComputeTextureByteSize(normalized, byteSize);
    if (sizeResult.IsErr()) {
        return Result<TextureHandle>::Failure(
                MakeError(sizeResult.Code(), "texture byte size overflow", sizeResult.GetError().position));
    }
    TextureRecord record;
    record.desc = normalized;
    record.byteSize = byteSize;
    record.writtenRegions = detail::PodVec<TextureWrittenRegion>(m_allocator);
    return PublishResource(m_textures, std::move(record), ResourceKind::Texture);
}

Result<TextureViewHandle> DeviceBase::CreateTextureView(TextureHandle texture, const TextureViewDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<TextureViewHandle>::Failure(operational.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    TextureRecord* textureRecord = m_textures.Find(texture, code);
    if (textureRecord == nullptr) {
        return Result<TextureViewHandle>::Failure(
                MakeError(code, "texture handle is stale, cross-device, or invalid"));
    }
    NormalizedTextureViewDesc normalized;
    if (textureRecord->retiring) {
        return Result<TextureViewHandle>::Failure(MakeError(ErrorCode::InvalidState, "texture is retiring"));
    }
    const Result<void> normalize = NormalizeTextureViewDesc(textureRecord->desc, desc, normalized);
    if (normalize.IsErr()) {
        return Result<TextureViewHandle>::Failure(
                MakeError(normalize.Code(), "texture view range or aspect is invalid", normalize.GetError().position));
    }
    TextureViewRecord record;
    record.texture = texture;
    record.desc = normalized;
    return PublishResource(m_textureViews, std::move(record), ResourceKind::TextureView);
}

Result<SamplerHandle> DeviceBase::CreateSampler(const SamplerDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<SamplerHandle>::Failure(operational.GetError());
    }
    NormalizedSamplerDesc normalized;
    const Result<void> normalize = NormalizeSamplerDesc(desc, normalized);
    if (normalize.IsErr()) {
        return Result<SamplerHandle>::Failure(
                MakeError(normalize.Code(), "sampler descriptor is invalid or unsupported", normalize.GetError().position));
    }
    const u64 hash = HashSamplerDesc(normalized);
    const Span<ResourceTable<SamplerTag, SamplerRecord>::Slot> slots = m_samplers.Slots();
    for (size_t i = 0; i < slots.Size(); ++i) {
        if (slots[i].alive && slots[i].record.hash == hash &&
            SamplerDescEqual(slots[i].record.desc, normalized)) {
            if (slots[i].record.refCount == UINT32_MAX) {
                return Result<SamplerHandle>::Failure(
                        MakeError(ErrorCode::OutOfCapacity, "sampler reference count exhausted"));
            }
            ++slots[i].record.refCount;
            return Result<SamplerHandle>::Success(
                    MakeHandle<SamplerTag>(m_epoch, static_cast<u32>(i), slots[i].generation));
        }
    }
    SamplerRecord record;
    record.desc = normalized;
    record.hash = hash;
    record.refCount = 1u;
    return PublishResource(m_samplers, std::move(record), ResourceKind::Sampler);
}

Result<ShaderModuleHandle> DeviceBase::CreateShaderModule(const ShaderModuleDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<ShaderModuleHandle>::Failure(operational.GetError());
    }
    if (desc.stage == ShaderStage::Compute && !HasFeature(m_caps.features, Feature::Compute)) {
        return Result<ShaderModuleHandle>::Failure(
                MakeError(ErrorCode::UnsupportedPlatform, "Compute feature is unavailable"));
    }
    NormalizedShaderModuleDesc normalized;
    const Result<void> normalize = NormalizeShaderModuleDesc(desc, m_allocator, normalized);
    if (normalize.IsErr()) {
        return Result<ShaderModuleHandle>::Failure(
                MakeError(normalize.Code(), "shader module descriptor is invalid", normalize.GetError().position));
    }
    ShaderRecord record;
    record.desc = std::move(normalized);
    return PublishResource(m_shaders, std::move(record), ResourceKind::ShaderModule);
}

Result<BindGroupLayoutHandle> DeviceBase::CreateBindGroupLayout(const BindGroupLayoutDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<BindGroupLayoutHandle>::Failure(operational.GetError());
    }
    NormalizedBindGroupLayoutDesc normalized;
    normalized.entries = Array<BindingLayoutEntry>(m_allocator);
    const Result<void> layoutResult =
            ValidateAndNormalizeBindGroupLayout(desc, m_caps.limits, normalized, nullptr);
    if (layoutResult.IsErr()) {
        return Result<BindGroupLayoutHandle>::Failure(
                MakeError(layoutResult.Code(), "bind group layout validation failed", layoutResult.GetError().position));
    }
    u32 textureUnit = 0;
    u32 stageTextureUse[3] = {0, 0, 0};
    u32 stageSamplerUse[3] = {0, 0, 0};
    for (size_t i = 0; i < normalized.entries.Size(); ++i) {
        const BindingLayoutEntry& entry = *normalized.entries.TryGet(i);
        if (entry.type == BindingType::SampledTexture || entry.type == BindingType::StorageTexture ||
            entry.type == BindingType::Sampler) {
            const u32 units = entry.count;
            u32* stageUse = entry.type == BindingType::Sampler ? stageSamplerUse : stageTextureUse;
            if (entry.count > 65535u || textureUnit > 65535u - units) {
                return Result<BindGroupLayoutHandle>::Failure(
                        MakeError(ErrorCode::OutOfCapacity, "texture unit overflow", static_cast<u32>(i + 1)));
            }
            for (u32 stage = 0; stage < 3u; ++stage) {
                if (HasStage(entry.visibility, static_cast<ShaderStage>(1u << stage))) {
                    if (units > m_caps.limits.maxSampledTexturesPerShaderStage - stageUse[stage]) {
                        return Result<BindGroupLayoutHandle>::Failure(MakeError(
                                ErrorCode::OutOfCapacity, "per-stage texture unit limit exceeded", static_cast<u32>(i + 1)));
                    }
                    stageUse[stage] += units;
                }
            }
            textureUnit += units;
        }
    }
    BindGroupLayoutRecord record;
    record.desc = std::move(normalized);
    return PublishResource(m_bindGroupLayouts, std::move(record), ResourceKind::BindGroupLayout);
}

Result<BindGroupHandle> DeviceBase::CreateBindGroup(const BindGroupDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<BindGroupHandle>::Failure(operational.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    BindGroupLayoutRecord* layoutRecord = m_bindGroupLayouts.Find(desc.layout, code);
    if (layoutRecord == nullptr) {
        return Result<BindGroupHandle>::Failure(
                MakeError(code, "bind group layout handle is stale, cross-device, or invalid"));
    }
    Array<NormalizedBindGroupEntry> entries(m_allocator);
    const Result<void> normalize =
            NormalizeBindGroupDesc(desc, layoutRecord->desc, m_caps.limits, entries, nullptr);
    if (normalize.IsErr()) {
        return Result<BindGroupHandle>::Failure(
                MakeError(normalize.Code(), "bind group entry validation failed", normalize.GetError().position));
    }
    for (size_t i = 0; i < entries.Size(); ++i) {
        NormalizedBindGroupEntry* entry = entries.TryGet(i);
        BindingType bindingType = BindingType::UniformBuffer;
        for (size_t j = 0; j < layoutRecord->desc.entries.Size(); ++j) {
            const BindingLayoutEntry* layoutEntry = layoutRecord->desc.entries.TryGet(j);
            if (layoutEntry->binding == entry->binding) {
                bindingType = layoutEntry->type;
                break;
            }
        }
        if (entry->resource.kind == BindGroupResource::Kind::Buffer) {
            BufferRecord* buffer = m_buffers.Find(BufferHandle(entry->resource.handle), code);
            if (buffer == nullptr) {
                return Result<BindGroupHandle>::Failure(
                        MakeError(code, "bind group references a stale or invalid buffer",
                                  static_cast<u32>(i + 1)));
            }
            // Bound even a group that binds this buffer at every entry.
            if (entries.Size() > 0x7fffffffu - buffer->bindingReferences) {
                return Result<BindGroupHandle>::Failure(
                        MakeError(ErrorCode::OutOfCapacity, "buffer binding reference count exhausted"));
            }
            if (entry->resource.offset > buffer->desc.size) {
                return Result<BindGroupHandle>::Failure(
                        MakeError(ErrorCode::InvalidArgument, "bind group buffer offset exceeds buffer size",
                                  static_cast<u32>(i + 1)));
            }
            const u64 size = entry->resource.size == UINT64_MAX
                                     ? buffer->desc.size - entry->resource.offset
                                     : entry->resource.size;
            if (size > buffer->desc.size - entry->resource.offset) {
                return Result<BindGroupHandle>::Failure(
                        MakeError(ErrorCode::InvalidArgument, "bind group buffer range exceeds buffer size",
                                  static_cast<u32>(i + 1)));
            }
            if (bindingType == BindingType::UniformBuffer) {
                if (!HasUsage(buffer->desc.usage, BufferUsage::Uniform)) {
                    return Result<BindGroupHandle>::Failure(
                            MakeError(ErrorCode::InvalidArgument, "buffer binding type mismatch: buffer lacks Uniform usage",
                                      static_cast<u32>(i + 1)));
                }
                if (m_caps.limits.minUniformBufferOffsetAlignment == 0 ||
                    (entry->resource.offset % m_caps.limits.minUniformBufferOffsetAlignment) != 0) {
                    return Result<BindGroupHandle>::Failure(
                            MakeError(ErrorCode::InvalidAlignment, "uniform buffer binding offset misaligned",
                                      static_cast<u32>(i + 1)));
                }
                if (size > m_caps.limits.maxUniformBufferBindingSize) {
                    return Result<BindGroupHandle>::Failure(
                            MakeError(ErrorCode::OutOfCapacity, "uniform binding size exceeds device limit",
                                      static_cast<u32>(i + 1)));
                }
            } else {
                if (!HasUsage(buffer->desc.usage, BufferUsage::Storage)) {
                    return Result<BindGroupHandle>::Failure(
                            MakeError(ErrorCode::InvalidArgument, "buffer binding type mismatch: buffer lacks Storage usage",
                                      static_cast<u32>(i + 1)));
                }
                if (size > m_caps.limits.maxStorageBufferBindingSize) {
                    return Result<BindGroupHandle>::Failure(
                            MakeError(ErrorCode::OutOfCapacity, "storage binding size exceeds device limit",
                                      static_cast<u32>(i + 1)));
                }
            }
            entry->resource.size = size;
        } else if (entry->resource.kind == BindGroupResource::Kind::TextureView) {
            TextureViewRecord* view = m_textureViews.Find(TextureViewHandle(entry->resource.handle), code);
            if (view == nullptr) {
                return Result<BindGroupHandle>::Failure(
                        MakeError(code, "bind group references a stale or invalid texture view",
                                  static_cast<u32>(i + 1)));
            }
            TextureRecord* texture = m_textures.Find(view->texture, code);
            if (texture == nullptr) {
                return Result<BindGroupHandle>::Failure(
                        MakeError(code, "bind group texture view references an invalid texture",
                                  static_cast<u32>(i + 1)));
            }
            if (texture->retiring) {
                return Result<BindGroupHandle>::Failure(MakeError(ErrorCode::InvalidState, "texture is retiring"));
            }
            const FormatCapabilities caps = GetFormatCapabilities(texture->desc.format);
            if (bindingType == BindingType::SampledTexture) {
                if (!caps.sampled || caps.status != CapabilityStatus::Supported ||
                    !HasUsage(texture->desc.usage, TextureUsage::Sampled)) {
                    return Result<BindGroupHandle>::Failure(
                            MakeError(ErrorCode::UnsupportedPlatform,
                                      "sampled texture binding type mismatch or unsupported format",
                                      static_cast<u32>(i + 1)));
                }
            } else {
                if (!caps.storage || caps.status != CapabilityStatus::Supported ||
                    !HasUsage(texture->desc.usage, TextureUsage::Storage)) {
                    return Result<BindGroupHandle>::Failure(
                            MakeError(ErrorCode::UnsupportedPlatform,
                                      "storage texture binding type mismatch or unsupported format",
                                      static_cast<u32>(i + 1)));
                }
            }
        } else {
            SamplerRecord* sampler = m_samplers.Find(SamplerHandle(entry->resource.handle), code);
            if (sampler == nullptr) {
                return Result<BindGroupHandle>::Failure(
                        MakeError(code, "bind group references a stale or invalid sampler",
                                  static_cast<u32>(i + 1)));
            }
        }
    }
    BindGroupRecord record;
    record.layout = desc.layout;
    record.entries = std::move(entries);
    record.group = layoutRecord->desc.group;
    const u64 backendId = ++m_nextBackendId;
    Result<BindGroupHandle> added = m_bindGroups.Add(std::move(record), backendId);
    if (added.IsErr()) {
        return added;
    }
    UpdateBufferReferences(added.Value(), true);
    RecordLedgerCreate(ResourceKind::BindGroup, 0u);
    OnBackendCreate(ResourceKind::BindGroup, added.Value().value, backendId);
    return added;
}

Result<PipelineLayoutHandle> DeviceBase::CreatePipelineLayout(const PipelineLayoutDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<PipelineLayoutHandle>::Failure(operational.GetError());
    }
    if (desc.layouts.Size() > m_caps.limits.maxBindGroups) {
        return Result<PipelineLayoutHandle>::Failure(
                MakeError(ErrorCode::OutOfCapacity, "pipeline layout has more groups than maxBindGroups"));
    }
    Array<BindGroupLayoutHandle> layouts(m_allocator);
    if (!layouts.Reserve(desc.layouts.Size())) {
        return Result<PipelineLayoutHandle>::Failure(
                MakeError(ErrorCode::OutOfMemory, "pipeline layout allocation failed"));
    }
    const size_t layoutCount = desc.layouts.Size();
    u64 hash = Hash64(&layoutCount, sizeof(layoutCount), 0x504C4159u);
    for (size_t i = 0; i < desc.layouts.Size(); ++i) {
        ErrorCode code = ErrorCode::Ok;
        BindGroupLayoutRecord* layoutRecord = m_bindGroupLayouts.Find(desc.layouts[i], code);
        if (layoutRecord == nullptr) {
            return Result<PipelineLayoutHandle>::Failure(
                    MakeError(code, "pipeline layout references a stale or invalid bind group layout",
                              static_cast<u32>(i + 1)));
        }
        if (layoutRecord->desc.group != static_cast<u32>(i)) {
            return Result<PipelineLayoutHandle>::Failure(
                    MakeError(ErrorCode::InvalidArgument,
                              "bind group layout group index does not match pipeline layout slot",
                              static_cast<u32>(i + 1)));
        }
        if (!layouts.TryPushBack(desc.layouts[i])) {
            return Result<PipelineLayoutHandle>::Failure(
                    MakeError(ErrorCode::OutOfMemory, "pipeline layout push failed"));
        }
        const u64 handleValue = desc.layouts[i].value;
        hash = Hash64(&handleValue, sizeof(handleValue), hash);
    }
    PipelineLayoutRecord record;
    record.layouts = std::move(layouts);
    record.hash = hash;
    return PublishResource(m_pipelineLayouts, std::move(record), ResourceKind::PipelineLayout);
}

NOVA_RHI_NOINLINE Result<void> DeviceBase::ValidateAndCopyPipelineProgram(
        const RenderPipelineDesc& desc, const PipelineLayoutRecord& layoutRecord,
        OwnedPipelineProgramDesc& outOwned) const noexcept {
    const Result<void> programResult =
            ValidatePipelineProgramDesc(*desc.programDesc, desc, m_caps.limits, m_caps.backend, nullptr);
    if (programResult.IsErr()) {
        return Result<void>::Failure(MakeError(programResult.Code(),
                                               "render pipeline programDesc validation failed",
                                               programResult.GetError().position));
    }
    auto findLayoutBinding = [&](u32 group, u32 binding, BindingType& outType,
                                 ShaderStage& outVisibility) noexcept -> bool {
        if (group >= layoutRecord.layouts.Size()) {
            return false;
        }
        ErrorCode bglCode = ErrorCode::Ok;
        const BindGroupLayoutRecord* bglRec = m_bindGroupLayouts.Find(*layoutRecord.layouts.TryGet(group), bglCode);
        if (bglRec == nullptr) {
            return false;
        }
        for (size_t e = 0; e < bglRec->desc.entries.Size(); ++e) {
            const BindingLayoutEntry* entry = bglRec->desc.entries.TryGet(e);
            if (entry != nullptr && entry->binding == binding) {
                outType = entry->type;
                outVisibility = entry->visibility;
                return true;
            }
        }
        return false;
    };
    for (size_t i = 0; i < desc.programDesc->uniformBlocks.Size(); ++i) {
        const PipelineUniformBlockMapping& block = desc.programDesc->uniformBlocks[i];
        BindingType type = BindingType::UniformBuffer;
        ShaderStage entryVis = ShaderStage::None;
        if (!findLayoutBinding(block.group, block.binding, type, entryVis) || type != BindingType::UniformBuffer ||
            (static_cast<u32>(entryVis) & static_cast<u32>(block.visibility)) !=
                    static_cast<u32>(block.visibility)) {
            return Result<void>::Failure(
                    MakeError(ErrorCode::InvalidArgument,
                              "programDesc uniform block does not match PipelineLayout UniformBuffer entry or visibility",
                              static_cast<u32>(i + 1)));
        }
    }
    for (size_t i = 0; i < desc.programDesc->combinedSamplers.Size(); ++i) {
        const PipelineCombinedSamplerMapping& pair = desc.programDesc->combinedSamplers[i];
        BindingType imgType = BindingType::UniformBuffer;
        BindingType sampType = BindingType::UniformBuffer;
        ShaderStage imgVis = ShaderStage::None;
        ShaderStage sampVis = ShaderStage::None;
        if (!findLayoutBinding(pair.imageGroup, pair.imageBinding, imgType, imgVis) ||
            imgType != BindingType::SampledTexture ||
            !findLayoutBinding(pair.samplerGroup, pair.samplerBinding, sampType, sampVis) ||
            sampType != BindingType::Sampler ||
            (static_cast<u32>(imgVis) & static_cast<u32>(pair.visibility)) != static_cast<u32>(pair.visibility) ||
            (static_cast<u32>(sampVis) & static_cast<u32>(pair.visibility)) != static_cast<u32>(pair.visibility)) {
            return Result<void>::Failure(
                    MakeError(ErrorCode::InvalidArgument,
                              "programDesc combined sampler does not match PipelineLayout SampledTexture/Sampler entries or visibility",
                              static_cast<u32>(i + 1)));
        }
    }
    return CopyPipelineProgramDesc(*desc.programDesc, m_allocator, outOwned);
}

Result<RenderPipelineHandle> DeviceBase::CreateRenderPipeline(const RenderPipelineDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<RenderPipelineHandle>::Failure(operational.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    PipelineLayoutRecord* layoutRecord = m_pipelineLayouts.Find(desc.layout, code);
    if (layoutRecord == nullptr) {
        return Result<RenderPipelineHandle>::Failure(
                MakeError(code, "render pipeline layout handle is stale or invalid"));
    }
    // A program-less pipeline still creates a transitive reference to every
    // group layout. An older pipeline may continue using its original graph.
    for (const auto group : layoutRecord->layouts) {
        if (!m_bindGroupLayouts.IsAlive(group, code)) {
            return Result<RenderPipelineHandle>::Failure(MakeError(code, "retired pipeline group layout"));
        }
    }
    ShaderRecord* vertexShader = m_shaders.Find(desc.vertexShader, code);
    if (vertexShader == nullptr) {
        return Result<RenderPipelineHandle>::Failure(MakeError(code, "vertex shader handle is stale or invalid"));
    }
    ShaderRecord* fragmentShader = m_shaders.Find(desc.fragmentShader, code);
    if (fragmentShader == nullptr) {
        return Result<RenderPipelineHandle>::Failure(MakeError(code, "fragment shader handle is stale or invalid"));
    }
    if (vertexShader->desc.stage != ShaderStage::Vertex) {
        return Result<RenderPipelineHandle>::Failure(
                MakeError(ErrorCode::InvalidArgument, "vertex shader module is not a Vertex stage module"));
    }
    if (fragmentShader->desc.stage != ShaderStage::Fragment) {
        return Result<RenderPipelineHandle>::Failure(
                MakeError(ErrorCode::InvalidArgument, "fragment shader module is not a Fragment stage module"));
    }
    CompiledVertexLayout compiled;
    const Result<void> vertexResult =
            CompileVertexLayout(desc.vertexLayout, m_caps.limits, m_allocator, compiled, nullptr);
    if (vertexResult.IsErr()) {
        return Result<RenderPipelineHandle>::Failure(
                MakeError(vertexResult.Code(), "vertex layout compilation failed", vertexResult.GetError().position));
    }
    RenderPipelineDesc stateDesc = desc;
    stateDesc.programDesc = nullptr;
    const Result<void> stateResult = ValidateRenderPipelineState(stateDesc, m_caps.limits, nullptr, m_caps.tier);
    if (stateResult.IsErr()) {
        return Result<RenderPipelineHandle>::Failure(
                MakeError(stateResult.Code(), "render pipeline state validation failed", stateResult.GetError().position));
    }
    OwnedPipelineProgramDesc ownedProgramDesc;
    if (desc.programDesc != nullptr) {
        const Result<void> progOk = ValidateAndCopyPipelineProgram(desc, *layoutRecord, ownedProgramDesc);
        if (progOk.IsErr()) {
            return Result<RenderPipelineHandle>::Failure(progOk.GetError());
        }
    }
    RenderPipelineInfo info;
    info.layout = desc.layout;
    info.vertexShader = desc.vertexShader;
    info.fragmentShader = desc.fragmentShader;
    info.vertexBuffers = std::move(compiled.buffers);
    info.vertexAttributes = std::move(compiled.attributes);
    info.vertexLayoutHash = compiled.hash;
    info.colorTargetCount = static_cast<u32>(desc.colorTargets.Size());
    for (u32 i = 0; i < info.colorTargetCount && i < info.colorFormats.Size(); ++i) {
        info.colorFormats[i] = desc.colorTargets[i].format;
        info.colorTargets[i] = desc.colorTargets[i];
    }
    info.depthFormat = desc.depthStencil.format;
    info.sampleCount = desc.sampleCount;
    info.primitive = desc.primitive;
    info.depthStencil = desc.depthStencil;
    if (desc.programDesc != nullptr) {
        info.hasProgramDesc = true;
        info.programDesc = std::move(ownedProgramDesc);
    }
    info.key = ComputePipelineKey(desc, compiled.hash);
    RenderPipelineRecord record;
    record.info = std::move(info);
    return PublishResource(m_pipelines, std::move(record), ResourceKind::RenderPipeline);
}

Result<FenceHandle> DeviceBase::CreateFence(u64 initialValue) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<FenceHandle>::Failure(operational.GetError());
    }
    FenceRecord record;
    record.value = initialValue;
    return PublishResource(m_fences, std::move(record), ResourceKind::Fence);
}

#if NOVA_RHI_ENABLE_SWAPCHAIN
// A new swapchain generation is not visible to the caller until every
// provisional image, its view and the swapchain slot are ready. None of these
// handles can be in a command stream yet. Drop views before their images.
void DeviceBase::DiscardSwapchainImages(Span<const TextureHandle> textures,
                                       Span<const TextureViewHandle> views) noexcept {
    for (const auto view : views) DiscardUnpublished(view);
    for (const auto texture : textures) DiscardUnpublished(texture);
}

Result<void> DeviceBase::CreateSwapchainImages(Extent2D extent, Format format, u32 imageCount,
                                              Array<TextureHandle>& outTextures,
                                              Array<TextureViewHandle>& outViews) noexcept {
    outTextures = Array<TextureHandle>(m_allocator);
    outViews = Array<TextureViewHandle>(m_allocator);
    if (!outTextures.Reserve(imageCount) || !outViews.Reserve(imageCount)) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfMemory, "swapchain image table allocation failed"));
    }
    auto rollback = [&](const Error& error) noexcept {
        DiscardSwapchainImages(outTextures.AsSpan(), outViews.AsSpan());
        outViews.Clear();
        outTextures.Clear();
        return Result<void>::Failure(error);
    };
    for (u32 i = 0; i < imageCount; ++i) {
        TextureDesc textureDesc;
        textureDesc.label = StringView("SwapchainImage");
        textureDesc.dimension = TextureDimension::Dim2D;
        textureDesc.format = format;
        textureDesc.extent.width = extent.width;
        textureDesc.extent.height = extent.height;
        textureDesc.extent.depth = 1;
        textureDesc.mipLevels = 1;
        textureDesc.arrayLayers = 1;
        textureDesc.sampleCount = 1;
        textureDesc.usage = TextureUsage::ColorAttachment | TextureUsage::Sampled | TextureUsage::CopySrc |
                            TextureUsage::CopyDst | TextureUsage::Present;
        const Result<TextureHandle> texture = CreateTexture(textureDesc);
        if (texture.IsErr()) return rollback(texture.GetError());
        if (!outTextures.TryPushBack(texture.Value())) {
            DiscardUnpublished(texture.Value());
            return rollback(MakeError(ErrorCode::OutOfMemory, "swapchain texture push failed"));
        }
        TextureViewDesc viewDesc;
        viewDesc.label = StringView("SwapchainImageView");
        const Result<TextureViewHandle> view = CreateTextureView(texture.Value(), viewDesc);
        if (view.IsErr()) return rollback(view.GetError());
        if (!outViews.TryPushBack(view.Value())) {
            DiscardUnpublished(view.Value());
            return rollback(MakeError(ErrorCode::OutOfMemory, "swapchain view push failed"));
        }
    }
    return Result<void>::Success();
}

Result<SwapchainHandle> DeviceBase::CreateSwapchain(const SwapchainDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<SwapchainHandle>::Failure(operational.GetError());
    }
    if (desc.surface == nullptr || desc.imageCount == 0 || desc.imageCount > 8) {
        return Result<SwapchainHandle>::Failure(
                MakeError(ErrorCode::InvalidArgument, "swapchain requires surface and imageCount 1..8"));
    }
    const SurfaceState surfaceState = desc.surface->State();
    if (surfaceState == SurfaceState::Lost) {
        return Result<SwapchainHandle>::Failure(MakeError(ErrorCode::SurfaceLost, "surface is lost"));
    }
    if (surfaceState == SurfaceState::Minimized || surfaceState == SurfaceState::OutOfDate) {
        return Result<SwapchainHandle>::Failure(
                MakeError(ErrorCode::InvalidState, "surface is minimized or out of date"));
    }
    Extent2D extent{desc.width, desc.height};
    if (extent.width == 0 || extent.height == 0) {
        extent = desc.surface->Extent();
    }
    if (extent.width == 0 || extent.height == 0) {
        return Result<SwapchainHandle>::Failure(MakeError(ErrorCode::InvalidState, "zero-size swapchain extent"));
    }
    if (!IsKnownFormat(desc.format) || !IsColorFormat(desc.format) ||
        !nova::rhi::GetFormatCapabilities(desc.format, m_caps.tier).renderAttachment) {
        return Result<SwapchainHandle>::Failure(
                MakeError(ErrorCode::InvalidArgument, "swapchain format cannot be presented"));
    }
    Array<TextureHandle> textures;
    Array<TextureViewHandle> views;
    const Result<void> images = CreateSwapchainImages(extent, desc.format, desc.imageCount, textures, views);
    if (images.IsErr()) {
        return Result<SwapchainHandle>::Failure(images.GetError());
    }
    SwapchainRecord record;
    record.surface = desc.surface;
    record.extent = extent;
    record.format = desc.format;
    record.textures = std::move(textures);
    record.views = std::move(views);
    record.nextImage = 0;
    record.acquired = false;
    record.acquiredIndex = 0;
    const u64 backendId = ++m_nextBackendId;
    Result<SwapchainHandle> added = m_swapchains.Add(std::move(record), backendId);
    if (added.IsErr()) {
        DiscardSwapchainImages(record.textures.AsSpan(), record.views.AsSpan());
        return added;
    }
    RecordLedgerCreate(ResourceKind::Swapchain, 0u);
    OnBackendCreate(ResourceKind::Swapchain, added.Value().value, backendId);
    return added;
}
#else
Result<SwapchainHandle> DeviceBase::CreateSwapchain(const SwapchainDesc&) {
    return Result<SwapchainHandle>::Failure(MakeShippingError(ErrorCode::UnsupportedPlatform));
}
#endif

void DeviceBase::DiscardUnpublishedCommon(detail::RawResourceTable& table, u64 handleRaw, ResourceKind kind) noexcept {
    const u64 byteSize = LookupResourceByteSize(kind, handleRaw);
    ErrorCode code = ErrorCode::Ok;
    u64 backendId = 0u;
    if (table.Remove(handleRaw, code, backendId)) {
        RecordLedgerImmediateDestroy(kind, byteSize);
        OnBackendDestroy(kind, handleRaw, backendId);
    } else {
        OnDeviceError(code, "discard unpublished resource");
    }
}

Result<void> DeviceBase::BeginDestroyCommon(ResourceKind kind, u64 handleRaw, bool found, u64 backendId,
                                            ErrorCode lookupCode,
                                            bool (*removeFn)(void* table, u64 handleRaw, ErrorCode& outCode) noexcept,
                                            void* tablePtr) noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (!found) {
        OnDeviceError(lookupCode, ResourceKindName(kind));
        return Result<void>::Failure(
                MakeError(lookupCode, "destroy target handle is stale, cross-device, or invalid"));
    }
    const u64 byteSize = LookupResourceByteSize(kind, handleRaw);
    const bool inFlight = m_lastSubmittedToken.IsValid() && m_completedValue < m_lastSubmittedToken.value;
    if (inFlight) {
        const Result<void> enqueued =
                m_deferred.Enqueue(backendId, kind, handleRaw, backendId, m_lastSubmittedToken, byteSize);
        if (enqueued.IsErr()) {
            return Result<void>::Failure(
                    MakeError(enqueued.Code(), "deferred deletion queue full or invalid"));
        }
        const u64 queuePeak = m_deferred.PeakDepth();
        if (queuePeak > m_peakDeferredQueueDepth) {
            m_peakDeferredQueueDepth = queuePeak;
        }
    }
    // The validated slot is still live and any necessary queue reservation
    // has committed. Remove immediately below only resets this same slot.
    if (kind == ResourceKind::BindGroup) UpdateBufferReferences(BindGroupHandle(handleRaw), false);
    ErrorCode removeCode = ErrorCode::Ok;
    if (!removeFn(tablePtr, handleRaw, removeCode)) {
        OnDeviceError(removeCode, ResourceKindName(kind));
        return Result<void>::Failure(MakeError(removeCode, "destroy target handle became invalid"));
    }
    if (inFlight) {
        RecordLedgerRetire(kind, byteSize);
        OnBackendRetire(kind, handleRaw, backendId, m_lastSubmittedToken);
    } else {
        RecordLedgerImmediateDestroy(kind, byteSize);
        OnBackendDestroy(kind, handleRaw, backendId);
    }
    return Result<void>::Success();
}

template <typename Tag, typename Record>
Result<void> DeviceBase::BeginDestroy(ResourceTable<Tag, Record>& table, Handle<Tag> handle,
                                      ResourceKind kind) noexcept {
    ErrorCode code = ErrorCode::Ok;
    u64 backendId = 0;
    const bool found = table.GetBackendId(handle, backendId, code);
    auto removeThunk = [](void* ptr, u64 raw, ErrorCode& outCode) noexcept -> bool {
        u64 removedId = 0;
        return static_cast<ResourceTable<Tag, Record>*>(ptr)->Remove(Handle<Tag>(raw), outCode, removedId);
    };
    return BeginDestroyCommon(kind, handle.value, found, backendId, code, removeThunk, &table);
}

void DeviceBase::UpdateBufferReferences(BindGroupHandle group, bool acquire) noexcept {
    ErrorCode code = ErrorCode::Ok;
    const auto* record = m_bindGroups.Find(group, code);
    if (!record) return; // A failed backend publish may already have lost its epoch.
    for (size_t i = 0; i < record->entries.Size(); ++i) {
        const auto& resource = record->entries.TryGet(i)->resource;
        if (resource.kind != BindGroupResource::Kind::Buffer) continue;
        // Entries were validated before publication. Their live references
        // exclude slot reuse, including while a transferred buffer waits.
        auto& countOwner = m_buffers.Slots()[resource.handle & kHandleIndexMask].record;
        if (acquire) ++countOwner.bindingReferences;
        else --countOwner.bindingReferences;
    }
}

bool DeviceBase::TextureViewReferencedByBindGroup(u64 handleRaw) const noexcept {
    return ReferencedByBindGroup(BindGroupResource::Kind::TextureView, handleRaw);
}

bool DeviceBase::SamplerReferencedByBindGroup(u64 handleRaw) const noexcept {
    return ReferencedByBindGroup(BindGroupResource::Kind::Sampler, handleRaw);
}

bool DeviceBase::ReferencedByBindGroup(BindGroupResource::Kind kind, u64 handleRaw) const noexcept {
    const auto slots = m_bindGroups.Slots();
    for (size_t i = 0; i < slots.Size(); ++i) {
        if (!slots[i].alive) {
            continue;
        }
        const Array<NormalizedBindGroupEntry>& entries = slots[i].record.entries;
        for (size_t j = 0; j < entries.Size(); ++j) {
            const NormalizedBindGroupEntry* entry = entries.TryGet(j);
            if (entry->resource.kind == kind && entry->resource.handle == handleRaw) {
                return true;
            }
        }
    }
    return false;
}

bool DeviceBase::LayoutReferenced(u64 layoutHandleRaw) const noexcept {
    const auto groups = m_bindGroups.Slots();
    for (size_t i = 0; i < groups.Size(); ++i) {
        if (groups[i].alive && groups[i].record.layout.value == layoutHandleRaw) {
            return true;
        }
    }
    const auto layouts = m_pipelineLayouts.Slots();
    for (size_t i = 0; i < layouts.Size(); ++i) {
        if (!layouts[i].alive) {
            continue;
        }
        const Array<BindGroupLayoutHandle>& list = layouts[i].record.layouts;
        for (size_t j = 0; j < list.Size(); ++j) {
            if (list.Data()[j].value == layoutHandleRaw) {
                return true;
            }
        }
    }
    return false;
}

bool DeviceBase::TextureReferencedByView(TextureHandle texture) const noexcept {
    const auto slots = m_textureViews.Slots();
    for (size_t i = 0; i < slots.Size(); ++i) {
        if (slots[i].alive && slots[i].record.texture == texture) {
            return true;
        }
    }
    return false;
}

bool DeviceBase::ShaderReferencedByPipeline(ShaderModuleHandle shader) const noexcept {
    const auto slots = m_pipelines.Slots();
    for (size_t i = 0; i < slots.Size(); ++i) {
        if (!slots[i].alive) {
            continue;
        }
        const RenderPipelineInfo& info = slots[i].record.info;
        if (info.vertexShader == shader || info.fragmentShader == shader) {
            return true;
        }
    }
    return false;
}

bool DeviceBase::PipelineLayoutReferencedByPipeline(PipelineLayoutHandle layout) const noexcept {
    const auto slots = m_pipelines.Slots();
    for (size_t i = 0; i < slots.Size(); ++i) {
        if (slots[i].alive && slots[i].record.info.layout == layout) {
            return true;
        }
    }
    return false;
}

detail::ResourceSlotHeader* DeviceBase::RetirementSlot(ResourceKind kind, u32 index) noexcept {
    const auto at = [index](auto& table) -> detail::ResourceSlotHeader* {
        return index < table.Size() ? &table.Slots()[index] : nullptr;
    };
    switch (kind) {
        case ResourceKind::Buffer: return at(m_buffers);
        case ResourceKind::RenderPipeline: return at(m_pipelines);
        case ResourceKind::PipelineLayout: return at(m_pipelineLayouts);
        case ResourceKind::BindGroupLayout: return at(m_bindGroupLayouts);
        case ResourceKind::ShaderModule: return at(m_shaders);
        default: return nullptr;
    }
}

Result<void> DeviceBase::RetireOwnedResource(ResourceKind kind, u64 raw) {
    const auto ready = EnsureOperational();
    if (!ready) return ready;
    ErrorCode code = ErrorCode::Ok;
    u64 backendId = 0;
    if (!GetResourceBackendId(kind, raw, backendId, code)) {
        return Result<void>::Failure(MakeError(code, "invalid owned retirement"));
    }
    // Reuse the exact reference checks, queue and backend detachment order of
    // Destroy*. Only a live resource blocked on a reference or queue may wait.
    const auto released = DestroyResource(kind, raw);
    if (released || (released.Code() != ErrorCode::OutOfCapacity &&
                     released.Code() != ErrorCode::InvalidState)) return released;
    auto* slot = RetirementSlot(kind, static_cast<u32>(raw & kHandleIndexMask));
    if (!slot || !slot->alive || slot->backendId != backendId || slot->retiring) return released;
    slot->retiring = true;
    m_retiringKinds |= 1u << static_cast<u32>(kind);
    return Result<void>::Success();
}

void DeviceBase::RetryOwnedRetirements() noexcept {
    // No auxiliary storage and no scan in the ordinary frame. Each affected
    // table is bounded by its original slot budget. Visit dependants first.
    constexpr ResourceKind order[]{ResourceKind::Buffer, ResourceKind::RenderPipeline,
                                    ResourceKind::PipelineLayout, ResourceKind::BindGroupLayout,
                                    ResourceKind::ShaderModule};
    for (const auto kind : order) {
        const u32 bit = 1u << static_cast<u32>(kind);
        if (!(m_retiringKinds & bit)) continue;
        m_retiringKinds &= ~bit;
        for (u32 index = 0u;; ++index) {
            auto* slot = RetirementSlot(kind, index);
            if (!slot) break;
            if (!slot->retiring) continue;
            const u64 raw = (static_cast<u64>(m_epoch) << kHandleEpochShift) |
                            (static_cast<u64>(slot->generation) << kHandleGenerationShift) | index;
            slot->retiring = false;
            const auto released = DestroyResource(kind, raw);
            if (released) continue;
            slot->retiring = true;
            m_retiringKinds |= bit;
            if (released.Code() == ErrorCode::OutOfCapacity) return;
        }
    }
}

Result<void> DeviceBase::DestroyBuffer(BufferHandle handle) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    ErrorCode code = ErrorCode::Ok;
    const auto* buffer = m_buffers.Find(handle, code);
    if (buffer && buffer->bindingReferences != 0u) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "buffer is still referenced by a live bind group"));
    }
    return BeginDestroy(m_buffers, handle, ResourceKind::Buffer);
}

Result<void> DeviceBase::RetireTexture(TextureHandle texture, TextureViewHandle ownedView) {
    return BeginTextureRetirement(texture, ownedView, false);
}

Result<void> DeviceBase::RetireOffscreenTexture(TextureHandle texture, TextureViewHandle ownedView) {
    return BeginTextureRetirement(texture, ownedView, true);
}

Result<void> DeviceBase::BeginTextureRetirement(TextureHandle texture, TextureViewHandle ownedView, bool offscreen) {
    auto operational = EnsureOperational();
    if (operational.IsErr()) return operational;
    ErrorCode code = ErrorCode::Ok;
    auto* record = m_textures.Find(texture, code);
    if (!record) return Result<void>::Failure(MakeError(code, "invalid texture retirement"));
    const TextureUsage usage = record->desc.usage;
    // A swapchain owns its image set. Even a sampled image cannot be retired
    // individually if it participates in presentation.
    if (!HasUsage(usage, TextureUsage::Sampled) || HasUsage(usage, TextureUsage::Present) ||
        HasUsage(usage, TextureUsage::ColorAttachment) != offscreen) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "unexpected texture retirement role"));
    }
    if (record->retiring) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "texture already transferred"));
    }
    if (ownedView.IsValid()) {
        const auto* view = m_textureViews.Find(ownedView, code);
        if (!view) return Result<void>::Failure(MakeError(code, "invalid owned texture view"));
        if (view->texture != texture) {
            return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "texture view belongs to another texture"));
        }
        ++m_textureRetirements.pendingViews;
    }
    ++m_textureRetirements.pendingTextures;
    record->retiring = true;
    record->ownedView = ownedView;
    // The live texture slot owns the retry link. Even a full deferred queue
    // cannot lose the transfer, and the resource table bounds pending memory.
    if (!TryReclaimTexture(texture, *record)) {
        record->nextRetiring = m_retiringHead;
        m_retiringHead = texture;
    }
    return Result<void>::Success();
}

bool DeviceBase::TryReclaimTexture(TextureHandle handle, TextureRecord& record) noexcept {
    if (record.ownedView.IsValid()) {
        if (TextureViewReferencedByBindGroup(record.ownedView.value)) return false;
        const auto result = BeginDestroy(m_textureViews, record.ownedView, ResourceKind::TextureView);
        if (result.IsErr()) {
            if (result.Code() == ErrorCode::OutOfCapacity) ++m_textureRetirements.queueFullRetries;
            return false;
        }
        record.ownedView = {};
        --m_textureRetirements.pendingViews;
        ++m_textureRetirements.reclaimedViews;
    }
    if (TextureReferencedByView(handle)) return false;
    const auto result = BeginDestroy(m_textures, handle, ResourceKind::Texture);
    if (result.IsErr()) {
        if (result.Code() == ErrorCode::OutOfCapacity) ++m_textureRetirements.queueFullRetries;
        return false;
    }
    --m_textureRetirements.pendingTextures;
    ++m_textureRetirements.reclaimedTextures;
    return true;
}

void DeviceBase::RetryTextureRetirements() noexcept {
    TextureHandle* link = &m_retiringHead;
    while (link->IsValid()) {
        ErrorCode code = ErrorCode::Ok;
        auto* record = m_textures.Find(*link, code);
        if (!record) return;
        const TextureHandle next = record->nextRetiring;
        if (TryReclaimTexture(*link, *record)) *link = next;
        else link = &record->nextRetiring;
    }
}

void DeviceBase::AbandonTextureRetirements() noexcept {
    m_retiringHead = {};
    m_textureRetirements.abandonedTextures += m_textureRetirements.pendingTextures;
    m_textureRetirements.abandonedViews += m_textureRetirements.pendingViews;
    m_textureRetirements.pendingTextures = 0;
    m_textureRetirements.pendingViews = 0;
}

Result<void> DeviceBase::DestroyTexture(TextureHandle handle) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    ErrorCode code = ErrorCode::Ok;
    const auto* texture = m_textures.Find(handle, code);
    if (texture && texture->retiring) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "texture already transferred"));
    }
    if (TextureReferencedByView(handle)) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "texture is still referenced by a live texture view"));
    }
    return BeginDestroy(m_textures, handle, ResourceKind::Texture);
}

Result<void> DeviceBase::DestroyTextureView(TextureViewHandle handle) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (m_textureRetirements.pendingViews != 0u) {
        ErrorCode code = ErrorCode::Ok;
        const auto* view = m_textureViews.Find(handle, code);
        const auto* texture = view ? m_textures.Find(view->texture, code) : nullptr;
        if (texture && texture->ownedView == handle) {
            return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "view already transferred"));
        }
    }
    if (TextureViewReferencedByBindGroup(handle.value)) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "texture view is still referenced by a live bind group"));
    }
    return BeginDestroy(m_textureViews, handle, ResourceKind::TextureView);
}

Result<void> DeviceBase::DestroySampler(SamplerHandle handle) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    ErrorCode code = ErrorCode::Ok;
    SamplerRecord* record = m_samplers.Find(handle, code);
    if (record == nullptr) {
        OnDeviceError(code, ResourceKindName(ResourceKind::Sampler));
        return Result<void>::Failure(
                MakeError(code, "destroy target handle is stale, cross-device, or invalid"));
    }
    if (record->refCount > 1u) {
        --record->refCount;
        return Result<void>::Success();
    }
    if (SamplerReferencedByBindGroup(handle.value)) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "sampler is still referenced by a live bind group"));
    }
    return BeginDestroy(m_samplers, handle, ResourceKind::Sampler);
}

Result<void> DeviceBase::DestroyShaderModule(ShaderModuleHandle handle) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (ShaderReferencedByPipeline(handle)) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "shader module is still referenced by a live render pipeline"));
    }
    return BeginDestroy(m_shaders, handle, ResourceKind::ShaderModule);
}

Result<void> DeviceBase::DestroyBindGroupLayout(BindGroupLayoutHandle handle) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (LayoutReferenced(handle.value)) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "bind group layout is still referenced by a bind group or pipeline layout"));
    }
    return BeginDestroy(m_bindGroupLayouts, handle, ResourceKind::BindGroupLayout);
}

Result<void> DeviceBase::DestroyBindGroup(BindGroupHandle handle) {
    return BeginDestroy(m_bindGroups, handle, ResourceKind::BindGroup);
}

Result<void> DeviceBase::DestroyPipelineLayout(PipelineLayoutHandle handle) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (PipelineLayoutReferencedByPipeline(handle)) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "pipeline layout is still referenced by a live render pipeline"));
    }
    return BeginDestroy(m_pipelineLayouts, handle, ResourceKind::PipelineLayout);
}

Result<void> DeviceBase::DestroyRenderPipeline(RenderPipelineHandle handle) {
    return BeginDestroy(m_pipelines, handle, ResourceKind::RenderPipeline);
}

Result<void> DeviceBase::DestroyFence(FenceHandle handle) {
    return BeginDestroy(m_fences, handle, ResourceKind::Fence);
}

#if NOVA_RHI_ENABLE_SWAPCHAIN
Result<void> DeviceBase::PreflightSwapchainRetirement(const SwapchainRecord& record, bool destroyChain) const noexcept {
    // Check the complete group before removing its first view. A failed resize
    // must leave every original handle available for presentation and retry.
    if (record.views.Size() != record.textures.Size()) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "incomplete swapchain image set"));
    }
    const auto slots = m_textureViews.Slots();
    for (size_t i = 0; i < record.views.Size(); ++i) {
        const TextureHandle texture = record.textures.Data()[i];
        const TextureViewHandle view = record.views.Data()[i];
        ErrorCode code = ErrorCode::Ok;
        const auto* image = m_textures.Find(texture, code);
        if (!image) return Result<void>::Failure(MakeError(code, "invalid swapchain texture"));
        const auto* owned = m_textureViews.Find(view, code);
        if (!owned) return Result<void>::Failure(MakeError(code, "invalid swapchain view"));
        if (owned->texture != texture || image->retiring || TextureViewReferencedByBindGroup(view.value)) {
            return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "swapchain image still referenced"));
        }
        for (size_t j = 0; j < slots.Size(); ++j) {
            if (slots[j].alive && slots[j].record.texture == texture && &slots[j].record != owned) {
                return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "external swapchain texture view"));
            }
        }
    }
    // Match BeginDestroyCommon. Completed records can be compacted by Enqueue.
    if (m_lastSubmittedToken.IsValid() && m_completedValue < m_lastSubmittedToken.value) {
        const size_t needed = record.views.Size() + record.textures.Size() + (destroyChain ? 1u : 0u);
        if (needed > m_deferred.Capacity() - m_deferred.PendingCount()) {
            return Result<void>::Failure(MakeError(ErrorCode::OutOfCapacity, "swapchain deletion queue full"));
        }
    }
    return Result<void>::Success();
}


Result<void> DeviceBase::DestroySwapchain(SwapchainHandle handle) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    ErrorCode code = ErrorCode::Ok;
    SwapchainRecord* record = m_swapchains.Find(handle, code);
    if (record == nullptr) {
        return Result<void>::Failure(
                MakeError(code, "swapchain handle is stale, cross-device, or invalid"));
    }
    if (record->acquired) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "swapchain still has an acquired image"));
    }
    const auto ready = PreflightSwapchainRetirement(*record, true);
    if (ready.IsErr()) return ready;
    for (size_t i = 0; i < record->views.Size(); ++i) {
        const Result<void> destroyed = DestroyTextureView(*record->views.TryGet(i));
        if (destroyed.IsErr()) {
            return destroyed;
        }
    }
    for (size_t i = 0; i < record->textures.Size(); ++i) {
        const Result<void> destroyed = DestroyTexture(*record->textures.TryGet(i));
        if (destroyed.IsErr()) {
            return destroyed;
        }
    }
    return BeginDestroy(m_swapchains, handle, ResourceKind::Swapchain);
}
#else
Result<void> DeviceBase::DestroySwapchain(SwapchainHandle) {
    return Result<void>::Failure(MakeShippingError(ErrorCode::UnsupportedPlatform));
}
#endif

Result<void> DeviceBase::DestroyResource(ResourceKind kind, u64 handleRaw) {
    switch (kind) {
        case ResourceKind::Buffer: return DestroyBuffer(BufferHandle(handleRaw));
        case ResourceKind::Texture: return DestroyTexture(TextureHandle(handleRaw));
        case ResourceKind::TextureView: return DestroyTextureView(TextureViewHandle(handleRaw));
        case ResourceKind::Sampler: return DestroySampler(SamplerHandle(handleRaw));
        case ResourceKind::ShaderModule: return DestroyShaderModule(ShaderModuleHandle(handleRaw));
        case ResourceKind::BindGroupLayout: return DestroyBindGroupLayout(BindGroupLayoutHandle(handleRaw));
        case ResourceKind::BindGroup: return DestroyBindGroup(BindGroupHandle(handleRaw));
        case ResourceKind::PipelineLayout: return DestroyPipelineLayout(PipelineLayoutHandle(handleRaw));
        case ResourceKind::RenderPipeline: return DestroyRenderPipeline(RenderPipelineHandle(handleRaw));
        case ResourceKind::Fence: return DestroyFence(FenceHandle(handleRaw));
        case ResourceKind::Swapchain: return DestroySwapchain(SwapchainHandle(handleRaw));
    }
    return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "unknown resource kind"));
}

Result<NormalizedBufferDesc> DeviceBase::GetBufferDesc(BufferHandle handle) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<NormalizedBufferDesc>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    const BufferRecord* record = m_buffers.FindDependency(handle, code);
    if (record == nullptr) {
        return Result<NormalizedBufferDesc>::Failure(MakeError(code, "buffer handle is stale or invalid"));
    }
    return Result<NormalizedBufferDesc>::Success(record->desc);
}

Result<NormalizedTextureDesc> DeviceBase::GetTextureDesc(TextureHandle handle) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<NormalizedTextureDesc>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    const TextureRecord* record = m_textures.Find(handle, code);
    if (record == nullptr) {
        return Result<NormalizedTextureDesc>::Failure(MakeError(code, "texture handle is stale or invalid"));
    }
    return Result<NormalizedTextureDesc>::Success(record->desc);
}

Result<TextureHandle> DeviceBase::GetTextureViewTexture(TextureViewHandle view) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<TextureHandle>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    const TextureViewRecord* record = m_textureViews.Find(view, code);
    if (record == nullptr) {
        return Result<TextureHandle>::Failure(MakeError(code, "texture view handle is stale or invalid"));
    }
    if (!m_textures.IsAlive(record->texture, code)) {
        return Result<TextureHandle>::Failure(MakeError(code, "texture view underlying texture is stale or invalid"));
    }
    return Result<TextureHandle>::Success(record->texture);
}

Result<NormalizedTextureViewDesc> DeviceBase::GetTextureViewDesc(TextureViewHandle view) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<NormalizedTextureViewDesc>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    const TextureViewRecord* record = m_textureViews.Find(view, code);
    if (record == nullptr) {
        return Result<NormalizedTextureViewDesc>::Failure(MakeError(code, "texture view handle is stale or invalid"));
    }
    if (!m_textures.IsAlive(record->texture, code)) {
        return Result<NormalizedTextureViewDesc>::Failure(
                MakeError(code, "texture view underlying texture is stale or invalid"));
    }
    return Result<NormalizedTextureViewDesc>::Success(record->desc);
}

Result<ShaderStage> DeviceBase::GetShaderStage(ShaderModuleHandle shader) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<ShaderStage>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    const ShaderRecord* record = m_shaders.Find(shader, code);
    if (record == nullptr) {
        return Result<ShaderStage>::Failure(MakeError(code, "shader module handle is stale or invalid"));
    }
    return Result<ShaderStage>::Success(record->desc.stage);
}

Result<const RenderPipelineInfo*> DeviceBase::GetRenderPipelineInfo(RenderPipelineHandle pipeline) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<const RenderPipelineInfo*>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    if (!ValidateRenderPipelineLive(pipeline, code)) {
        return Result<const RenderPipelineInfo*>::Failure(
                MakeError(code, "render pipeline handle or dependency is stale or invalid"));
    }
    const RenderPipelineRecord* record = m_pipelines.Find(pipeline, code);
    return Result<const RenderPipelineInfo*>::Success(&record->info);
}

Result<BindGroupLayoutHandle> DeviceBase::GetBindGroupLayoutHandle(BindGroupHandle group) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<BindGroupLayoutHandle>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    if (!ValidateBindGroupLive(group, code)) {
        return Result<BindGroupLayoutHandle>::Failure(
                MakeError(code, "bind group handle or dependency is stale or invalid"));
    }
    const BindGroupRecord* record = m_bindGroups.Find(group, code);
    return Result<BindGroupLayoutHandle>::Success(record->layout);
}

Result<u32> DeviceBase::GetBindGroupGroup(BindGroupHandle group) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<u32>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    if (!ValidateBindGroupLive(group, code)) {
        return Result<u32>::Failure(MakeError(code, "bind group handle or dependency is stale or invalid"));
    }
    const BindGroupRecord* record = m_bindGroups.Find(group, code);
    return Result<u32>::Success(record->group);
}

Result<const Array<NormalizedBindGroupEntry>*> DeviceBase::GetBindGroupEntries(BindGroupHandle group) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<const Array<NormalizedBindGroupEntry>*>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    if (!ValidateBindGroupLive(group, code)) {
        return Result<const Array<NormalizedBindGroupEntry>*>::Failure(
                MakeError(code, "bind group handle or dependency is stale or invalid"));
    }
    const BindGroupRecord* record = m_bindGroups.Find(group, code);
    return Result<const Array<NormalizedBindGroupEntry>*>::Success(&record->entries);
}

Result<u32> DeviceBase::GetPipelineLayoutGroupCount(PipelineLayoutHandle layout) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<u32>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    const PipelineLayoutRecord* record = m_pipelineLayouts.FindDependency(layout, code);
    if (record == nullptr) {
        return Result<u32>::Failure(MakeError(code, "pipeline layout handle is stale or invalid"));
    }
    return Result<u32>::Success(static_cast<u32>(record->layouts.Size()));
}

Result<BindGroupLayoutHandle> DeviceBase::GetPipelineLayoutGroup(PipelineLayoutHandle layout, u32 groupIndex) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<BindGroupLayoutHandle>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    const PipelineLayoutRecord* record = m_pipelineLayouts.FindDependency(layout, code);
    if (record == nullptr) {
        return Result<BindGroupLayoutHandle>::Failure(MakeError(code, "pipeline layout handle is stale or invalid"));
    }
    if (groupIndex >= record->layouts.Size()) {
        return Result<BindGroupLayoutHandle>::Failure(
                MakeError(ErrorCode::InvalidArgument, "pipeline layout group index out of range"));
    }
    return Result<BindGroupLayoutHandle>::Success(*record->layouts.TryGet(groupIndex));
}

Result<u64> DeviceBase::GetFenceValue(FenceHandle fence) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<u64>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    const FenceRecord* record = m_fences.Find(fence, code);
    if (record == nullptr) {
        return Result<u64>::Failure(MakeError(code, "fence handle is stale or invalid"));
    }
    return Result<u64>::Success(record->value);
}

Result<void> DeviceBase::WriteBuffer(BufferHandle buffer, u64 offset, Span<const u8> data) {
#if defined(__EMSCRIPTEN__) && defined(NOVA_SHIPPING) && NOVA_SHIPPING
    // WebGL2Device overrides WriteBuffer directly; Null/ShippingProbe devices reuse
    // ValidateAndTrackDirectBufferWrite without pulling in CPU UploadRing::Allocate.
    if (m_caps.backend != BackendType::Null) {
        return Result<void>::Failure(MakeError(ErrorCode::UnsupportedPlatform, "WriteBuffer requires backend override"));
    }
    if (data.Size() != 0 && data.Data() == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "non-empty WriteBuffer span has null data"));
    }
    return ValidateAndTrackDirectBufferWrite(buffer, offset, data.Size());
#else
    const Result<void> valid = ValidateDirectBufferWrite(buffer, offset, data.Size());
    if (valid.IsErr() || data.Size() == 0) {
        return valid;
    }
    if (data.Data() == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "non-empty WriteBuffer span has null data"));
    }
    SubmissionToken retireAfter;
    if (m_lastSubmittedValue == UINT64_MAX) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfCapacity, "submission counter exhausted"));
    }
    retireAfter.value = m_lastSubmittedValue + 1u;
    retireAfter.epoch = m_epoch;
    UploadAllocation allocation;
    const Result<void> allocate = m_uploadRing.Allocate(data.Size(), kDirectWriteAlignment, retireAfter, allocation);
    if (allocate.IsErr()) {
        return Result<void>::Failure(
                MakeError(allocate.Code(), "upload ring allocation failed for WriteBuffer"));
    }
    memcpy(allocation.mapped, data.Data(), data.Size());
    CommitDirectBufferWrite(buffer, offset, data.Size());
    return Result<void>::Success();
#endif
}

// Private to a preflight call. An early return drops all candidate restores.
// Healthy resources need no entries. Only recovery from partial execution allocates.
struct DeviceBase::RecoveryState {
    struct Entry {
        ResourceKind kind;
        u32 firstSegment;
        u64 handle;
    };
    detail::PodVec<Entry> restored;
    u32 segment = 0;

    explicit RecoveryState(AllocatorContext allocator) noexcept : restored(allocator) {}

    [[nodiscard]] bool Contains(ResourceKind kind, u64 raw) const noexcept {
        for (const Entry& entry : restored.AsSpan()) {
            if (entry.kind == kind && entry.handle == raw && entry.firstSegment <= segment) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool Restore(const DeviceBase& device, ResourceKind kind, u64 raw, u32 firstSegment) noexcept {
        if (!device.IsResourceContentsInvalidated(kind, raw)) {
            return true;
        }
        for (Entry& entry : restored.AsSpan()) {
            if (entry.kind == kind && entry.handle == raw) {
                if (firstSegment < entry.firstSegment) {
                    entry.firstSegment = firstSegment;
                }
                return true;
            }
        }
        return restored.Reserve(restored.Size() + 1u) && restored.TryPushBack(Entry{kind, firstSegment, raw});
    }
};

Result<void> DeviceBase::PrepareSubmission(const CommandBuffer& commandBuffer,
                                           SubmissionToken& outCandidateToken, FramePreflightError* outError,
                                           RecoveryState* frameRecovery) const noexcept {
    outCandidateToken = SubmissionToken{};
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (!commandBuffer.IsSealed()) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "command buffer is not sealed"));
    }
    if (commandBuffer.FormatVersion() != kCommandStreamFormatVersion) {
        return Result<void>::Failure(
                MakeError(ErrorCode::UnsupportedPlatform, "unsupported command stream format version"));
    }
    if (commandBuffer.DeviceEpoch() != m_epoch) {
        return Result<void>::Failure(
                MakeError(ErrorCode::CrossContext, "command buffer belongs to a different device epoch"));
    }
    if (IsCommandBufferPartiallyExecuted(commandBuffer.Id())) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "partially executed command buffer cannot be resubmitted"));
    }
    if (m_lastSubmittedValue == UINT64_MAX) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfCapacity, "submission counter exhausted"));
    }

    // Walk commands first so a stale handle or invalid range is reported
    // at the offending opcode, not at a deduplicated reference-table index.
    const Span<const Barrier> barriers = commandBuffer.Barriers();
    struct StreamCheckContext {
        const DeviceBase* self = nullptr;
        Span<const Barrier> barriers;
        ResourceKind errorKind = ResourceKind::Buffer;
        u64 errorHandle = 0;
        RecoveryState* recovery = nullptr;
        bool restoreFailed = false;
        void MarkRestored(ResourceKind kind, u64 raw) noexcept {
            restoreFailed |= !recovery->Restore(*self, kind, raw, recovery->segment);
        }
        [[nodiscard]] bool IsBufferInvalidated(BufferHandle handle) const noexcept {
            ErrorCode code = ErrorCode::Ok;
            const BufferRecord* rec = self->m_buffers.FindDependency(handle, code);
            return rec != nullptr && rec->contentsInvalidated && !recovery->Contains(ResourceKind::Buffer, handle.value);
        }
        [[nodiscard]] bool IsTextureInvalidated(TextureHandle handle) const noexcept {
            ErrorCode code = ErrorCode::Ok;
            const TextureRecord* rec = self->m_textures.Find(handle, code);
            return rec != nullptr && rec->contentsInvalidated && !recovery->Contains(ResourceKind::Texture, handle.value);
        }
    };

    RecoveryState localRecovery(m_allocator);
    StreamCheckContext checkCtx;
    checkCtx.recovery = frameRecovery != nullptr ? frameRecovery : &localRecovery;
    checkCtx.self = this;
    checkCtx.barriers = barriers;

    auto perRecordCheck = [](void* userData, const CommandRecordView& rec, const CommandOpSpec&) noexcept -> Result<void> {
        StreamCheckContext& ctx = *static_cast<StreamCheckContext*>(userData);
        const DeviceBase& dev = *ctx.self;
        const u32 pos = rec.commandIndex + 1u;
        ErrorCode code = ErrorCode::Ok;
        switch (rec.op) {
            case CommandOp::BeginRenderPass: {
                const CommandBeginRenderPassPayload* payload = rec.TryAs<CommandBeginRenderPassPayload>();
                if (payload == nullptr || payload->colorCount > kMaxRenderPassColorAttachments ||
                    payload->hasDepth > 1u || (payload->colorCount == 0 && payload->hasDepth == 0)) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "malformed BeginRenderPass payload", pos));
                }
                for (u32 i = 0; i < payload->colorCount; ++i) {
                    const RenderPassColorAttachment& att = payload->colorAttachments[i];
                    if (!dev.ValidateTextureViewLive(att.view, code)) {
                        return Result<void>::Failure(MakeError(code, "color attachment view is stale or invalid", pos));
                    }
                    const TextureViewRecord* viewRec = dev.m_textureViews.Find(att.view, code);
                    if (att.loadOp == LoadOp::Load && ctx.IsTextureInvalidated(viewRec->texture)) {
                        return Result<void>::Failure(
                                MakeError(ErrorCode::InvalidState,
                                          "cannot load color attachment invalidated by partial submission failure", pos));
                    }
                    if (att.loadOp == LoadOp::Clear && att.storeOp == StoreOp::Store) {
                        ctx.MarkRestored(ResourceKind::Texture, viewRec->texture.value);
                    }
                    if (att.resolveTarget.IsValid()) {
                        if (!dev.ValidateTextureViewLive(att.resolveTarget, code)) {
                            return Result<void>::Failure(MakeError(code, "resolve target view is stale or invalid", pos));
                        }
                        const TextureViewRecord* resRec = dev.m_textureViews.Find(att.resolveTarget, code);
                        ctx.MarkRestored(ResourceKind::Texture, resRec->texture.value);
                    }
                }
                if (payload->hasDepth != 0) {
                    const RenderPassDepthStencilAttachment& depth = payload->depthAttachment;
                    if (!dev.ValidateTextureViewLive(depth.view, code)) {
                        return Result<void>::Failure(MakeError(code, "depth attachment view is stale or invalid", pos));
                    }
                    const TextureViewRecord* depthViewRec = dev.m_textureViews.Find(depth.view, code);
                    if ((depth.depthLoadOp == LoadOp::Load || depth.stencilLoadOp == LoadOp::Load) &&
                        ctx.IsTextureInvalidated(depthViewRec->texture)) {
                        return Result<void>::Failure(
                                MakeError(ErrorCode::InvalidState,
                                          "cannot load depth attachment invalidated by partial submission failure", pos));
                    }
                    if (depth.depthLoadOp == LoadOp::Clear && depth.depthStoreOp == StoreOp::Store) {
                        ctx.MarkRestored(ResourceKind::Texture, depthViewRec->texture.value);
                    }
                }
                return Result<void>::Success();
            }
            case CommandOp::EndRenderPass:
            case CommandOp::SetViewport:
            case CommandOp::SetScissor:
            case CommandOp::Draw:
            case CommandOp::DrawIndexed:
                return Result<void>::Success();
            case CommandOp::SetPipeline: {
                const CommandSetPipelinePayload* payload = rec.TryAs<CommandSetPipelinePayload>();
                if (payload == nullptr || !dev.ValidateRenderPipelineLive(payload->pipeline, code)) {
                    return Result<void>::Failure(
                            MakeError(payload == nullptr ? ErrorCode::InvalidState : code,
                                      "render pipeline or dependency is stale or invalid", pos));
                }
                return Result<void>::Success();
            }
            case CommandOp::SetBindGroup: {
                const CommandSetBindGroupPayload* payload = rec.TryAs<CommandSetBindGroupPayload>();
                if (payload == nullptr || !dev.ValidateBindGroupLive(payload->bindGroup, code)) {
                    return Result<void>::Failure(
                            MakeError(payload == nullptr ? ErrorCode::InvalidState : code,
                                      "bind group or dependency is stale or invalid", pos));
                }
                const BindGroupRecord* bgRec = dev.m_bindGroups.Find(payload->bindGroup, code);
                for (size_t e = 0; e < bgRec->entries.Size(); ++e) {
                    const NormalizedBindGroupEntry* entry = bgRec->entries.TryGet(e);
                    if (entry->resource.kind == BindGroupResource::Kind::Buffer) {
                        if (ctx.IsBufferInvalidated(BufferHandle(entry->resource.handle))) {
                            return Result<void>::Failure(
                                    MakeError(ErrorCode::InvalidState,
                                              "cannot bind buffer invalidated by partial submission failure", pos));
                        }
                    } else if (entry->resource.kind == BindGroupResource::Kind::TextureView) {
                        const TextureViewRecord* viewRec =
                                dev.m_textureViews.Find(TextureViewHandle(entry->resource.handle), code);
                        if (viewRec != nullptr && ctx.IsTextureInvalidated(viewRec->texture)) {
                            return Result<void>::Failure(
                                    MakeError(ErrorCode::InvalidState,
                                              "cannot sample texture invalidated by partial submission failure", pos));
                        }
                    }
                }
                return Result<void>::Success();
            }
            case CommandOp::SetVertexBuffer:
            case CommandOp::SetIndexBuffer: {
                BufferHandle buf{};
                if (rec.op == CommandOp::SetVertexBuffer) {
                    const CommandSetVertexBufferPayload* payload = rec.TryAs<CommandSetVertexBufferPayload>();
                    if (payload == nullptr) {
                        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "invalid SetVertexBuffer", pos));
                    }
                    buf = payload->buffer;
                } else {
                    const CommandSetIndexBufferPayload* payload = rec.TryAs<CommandSetIndexBufferPayload>();
                    if (payload == nullptr) {
                        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "invalid SetIndexBuffer", pos));
                    }
                    buf = payload->buffer;
                }
                if (!dev.m_buffers.IsAlive(buf, code)) {
                    return Result<void>::Failure(MakeError(code, "vertex or index buffer is stale or invalid", pos));
                }
                if (ctx.IsBufferInvalidated(buf)) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidState,
                                      "cannot read buffer invalidated by partial submission failure", pos));
                }
                return Result<void>::Success();
            }
            case CommandOp::CopyBufferToBuffer: {
                const CommandCopyBufferToBufferPayload* payload = rec.TryAs<CommandCopyBufferToBufferPayload>();
                if (payload == nullptr) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "invalid CopyBufferToBuffer in stream", pos));
                }
                const BufferRecord* srcRec = dev.m_buffers.Find(payload->source, code);
                if (srcRec == nullptr) {
                    ctx.errorKind = ResourceKind::Buffer;
                    ctx.errorHandle = payload->source.value;
                    return Result<void>::Failure(MakeError(code, "copy source buffer is stale or invalid", pos));
                }
                const BufferRecord* dstRec = dev.m_buffers.Find(payload->destination, code);
                if (dstRec == nullptr) {
                    ctx.errorKind = ResourceKind::Buffer;
                    ctx.errorHandle = payload->destination.value;
                    return Result<void>::Failure(MakeError(code, "copy destination buffer is stale or invalid", pos));
                }
                if (!HasUsage(srcRec->desc.usage, BufferUsage::CopySrc) ||
                    !HasUsage(dstRec->desc.usage, BufferUsage::CopyDst)) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidArgument, "copy buffer lacks CopySrc or CopyDst usage", pos));
                }
                if (payload->size == 0 || payload->sourceOffset > srcRec->desc.size ||
                    payload->size > srcRec->desc.size - payload->sourceOffset ||
                    payload->destinationOffset > dstRec->desc.size ||
                    payload->size > dstRec->desc.size - payload->destinationOffset) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidArgument, "CopyBufferToBuffer range out of bounds", pos));
                }
                if (payload->source == payload->destination) {
                    const u64 srcEnd = payload->sourceOffset + payload->size;
                    const u64 dstEnd = payload->destinationOffset + payload->size;
                    if (payload->sourceOffset < dstEnd && payload->destinationOffset < srcEnd) {
                        return Result<void>::Failure(
                                MakeError(ErrorCode::InvalidArgument, "CopyBufferToBuffer self-copy ranges overlap", pos));
                    }
                }
                if (ctx.IsBufferInvalidated(payload->source)) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidState,
                                      "cannot copy from buffer invalidated by partial submission failure", pos));
                }
                if (payload->destinationOffset == 0 && payload->size == dstRec->desc.size &&
                    (ctx.recovery->Contains(ResourceKind::Buffer, payload->source.value) ||
                     IsBufferRangeCovered(srcRec->writtenRanges, payload->sourceOffset, payload->size))) {
                    ctx.MarkRestored(ResourceKind::Buffer, payload->destination.value);
                }
                return Result<void>::Success();
            }
            case CommandOp::CopyBufferToTexture: {
                const CommandCopyBufferToTexturePayload* payload = rec.TryAs<CommandCopyBufferToTexturePayload>();
                if (payload == nullptr) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "invalid CopyBufferToTexture in stream", pos));
                }
                const BufferRecord* srcBuf = dev.m_buffers.Find(payload->buffer, code);
                if (srcBuf == nullptr) {
                    return Result<void>::Failure(MakeError(code, "copy source buffer is stale or invalid", pos));
                }
                const TextureRecord* dstTex = dev.FindTextureForSubmission(payload->texture, code);
                if (dstTex == nullptr) {
                    return Result<void>::Failure(MakeError(code, "copy destination texture is stale or invalid", pos));
                }
                if (!HasUsage(srcBuf->desc.usage, BufferUsage::CopySrc) ||
                    !HasUsage(dstTex->desc.usage, TextureUsage::CopyDst)) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidArgument, "CopyBufferToTexture lacks CopySrc or CopyDst usage", pos));
                }
                BufferTextureCopyLayout copyLayout{};
                const Result<void> layoutRes = ValidateBufferTextureCopyLayout(
                        dstTex->desc, payload->mipLevel, payload->arrayLayer, payload->origin, payload->extent,
                        payload->bytesPerRow, payload->rowsPerImage, false, false, copyLayout);
                if (layoutRes.IsErr()) {
                    return Result<void>::Failure(
                            MakeError(layoutRes.Code(), "CopyBufferToTexture layout is invalid", pos));
                }
                if (payload->bufferOffset > srcBuf->desc.size ||
                    copyLayout.requiredBytes > srcBuf->desc.size - payload->bufferOffset) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidArgument, "CopyBufferToTexture source buffer range out of bounds", pos));
                }
                if (ctx.IsBufferInvalidated(payload->buffer)) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidState,
                                      "cannot upload from buffer invalidated by partial submission failure", pos));
                }
                if (dstTex->desc.mipLevels == 1u && dstTex->desc.arrayLayers == 1u && payload->origin.x == 0 &&
                    payload->origin.y == 0 && payload->origin.z == 0 &&
                    payload->extent.width == dstTex->desc.extent.width &&
                    payload->extent.height == dstTex->desc.extent.height &&
                    payload->extent.depth == dstTex->desc.extent.depth &&
                    (ctx.recovery->Contains(ResourceKind::Buffer, payload->buffer.value) ||
                     copyLayout.requiredBytes == 0u ||
                     IsBufferRangeCovered(srcBuf->writtenRanges, payload->bufferOffset, copyLayout.requiredBytes))) {
                    ctx.MarkRestored(ResourceKind::Texture, payload->texture.value);
                }
                return Result<void>::Success();
            }
            case CommandOp::Barriers: {
                const CommandBarriersPayload* payload = rec.TryAs<CommandBarriersPayload>();
                if (payload == nullptr || payload->count == 0 || payload->first > ctx.barriers.Size() ||
                    payload->count > ctx.barriers.Size() - payload->first) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "invalid in-stream Barriers range", pos));
                }
                for (u32 i = 0; i < payload->count; ++i) {
                    const Barrier& barrier = ctx.barriers[payload->first + i];
                    ctx.errorKind = barrier.kind;
                    ctx.errorHandle = barrier.handle;
                    if (barrier.kind == ResourceKind::Buffer) {
                        const BufferRecord* buf = dev.m_buffers.Find(BufferHandle(barrier.handle), code);
                        if (buf == nullptr) {
                            return Result<void>::Failure(MakeError(code, "stale buffer barrier", pos));
                        }
                        if (barrier.bufferOffset >= buf->desc.size ||
                            barrier.bufferSize > buf->desc.size - barrier.bufferOffset ||
                            (barrier.bufferSize == 0 && barrier.bufferOffset != 0)) {
                            return Result<void>::Failure(
                                    MakeError(ErrorCode::InvalidArgument, "buffer barrier range exceeds buffer", pos));
                        }
                    } else if (barrier.kind == ResourceKind::Texture) {
                        const TextureRecord* tex = dev.FindTextureForSubmission(TextureHandle(barrier.handle), code);
                        if (tex == nullptr) {
                            return Result<void>::Failure(MakeError(code, "stale texture barrier", pos));
                        }
                        if (barrier.mipLevelCount == 0 || barrier.layerCount == 0 ||
                            barrier.baseMipLevel >= tex->desc.mipLevels ||
                            barrier.mipLevelCount > tex->desc.mipLevels - barrier.baseMipLevel ||
                            barrier.baseArrayLayer >= tex->desc.arrayLayers ||
                            barrier.layerCount > tex->desc.arrayLayers - barrier.baseArrayLayer ||
                            !TextureFormatSupportsAspect(tex->desc.format, barrier.aspect)) {
                            return Result<void>::Failure(
                                    MakeError(ErrorCode::InvalidArgument, "invalid texture barrier subresource", pos));
                        }
                    } else {
                        return Result<void>::Failure(
                                MakeError(ErrorCode::InvalidArgument, "unsupported barrier resource", pos));
                    }
                    ctx.errorHandle = 0;
                }
                return Result<void>::Success();
            }
        }
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "unknown command opcode in stream", pos));
    };

    const CommandStreamValidationResult streamCheck = ValidateCommandStream(
            commandBuffer.Bytes(), commandBuffer.CommandCount(), barriers.Size(), perRecordCheck, &checkCtx);
    if (checkCtx.restoreFailed) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfMemory, "cannot record candidate recovery"));
    }
    if (!streamCheck.ok) {
        if (outError != nullptr) {
            outError->commandByteOffset = static_cast<u32>(streamCheck.byteOffset);
            outError->resourceKind = checkCtx.errorKind;
            outError->resourceHandle = checkCtx.errorHandle;
        }
        return Result<void>::Failure(
                MakeError(streamCheck.code, streamCheck.message, streamCheck.commandPosition));
    }

    // Also validate indirect handles recorded outside command payloads.
    const Span<const CommandReference> references = commandBuffer.ReferencedHandles();
    for (size_t i = 0; i < references.Size(); ++i) {
        ErrorCode code = ErrorCode::Ok;
        bool alive = false;
        switch (references[i].kind) {
            case ResourceKind::Buffer: alive = m_buffers.IsAlive(BufferHandle(references[i].handle), code); break;
            case ResourceKind::Texture:
                alive = FindTextureForSubmission(TextureHandle(references[i].handle), code) != nullptr;
                break;
            case ResourceKind::TextureView:
                alive = ValidateTextureViewLive(TextureViewHandle(references[i].handle), code);
                break;
            case ResourceKind::Sampler: alive = m_samplers.IsAlive(SamplerHandle(references[i].handle), code); break;
            case ResourceKind::ShaderModule:
                alive = m_shaders.IsAlive(ShaderModuleHandle(references[i].handle), code);
                break;
            case ResourceKind::BindGroupLayout:
                alive = m_bindGroupLayouts.IsAlive(BindGroupLayoutHandle(references[i].handle), code);
                break;
            case ResourceKind::BindGroup:
                alive = ValidateBindGroupLive(BindGroupHandle(references[i].handle), code);
                break;
            case ResourceKind::PipelineLayout:
                alive = ValidatePipelineLayoutLive(PipelineLayoutHandle(references[i].handle), code);
                break;
            case ResourceKind::RenderPipeline:
                alive = ValidateRenderPipelineLive(RenderPipelineHandle(references[i].handle), code);
                break;
            case ResourceKind::Fence: alive = m_fences.IsAlive(FenceHandle(references[i].handle), code); break;
            case ResourceKind::Swapchain:
#if NOVA_RHI_ENABLE_SWAPCHAIN
                alive = m_swapchains.IsAlive(SwapchainHandle(references[i].handle), code);
#else
                code = ErrorCode::UnsupportedPlatform;
                alive = false;
#endif
                break;
        }
        if (!alive) {
            return Result<void>::Failure(
                    MakeError(code, "command buffer references a stale, cross-device, or invalid handle",
                              static_cast<u32>(i + 1)));
        }
    }

    if (frameRecovery == nullptr) {
        const Result<void> reserved = const_cast<DeviceBase*>(this)->ReserveSubmissionTracking(commandBuffer);
        if (reserved.IsErr()) {
            return reserved;
        }
    }

    outCandidateToken.value = m_lastSubmittedValue + 1u;
    outCandidateToken.epoch = m_epoch;
    return Result<void>::Success();
}

Result<void> DeviceBase::ReserveSubmissionTracking(const CommandBuffer& commandBuffer) noexcept {
    struct TrackEntry {
        ResourceKind kind = ResourceKind::Buffer;
        u64 handleRaw = 0u;
        size_t requiredCapacity = 0u;
        bool modifiedInStream = false;
        bool reservedFromEmpty = false;
    };

    constexpr size_t kInlineTrackCapacity = 64u;
    TrackEntry inlineEntries[kInlineTrackCapacity]{};
    size_t inlineCount = 0u;
    detail::PodVec<TrackEntry> extraEntries(m_allocator);

    auto findEntry = [&](ResourceKind kind, u64 handleRaw) noexcept -> TrackEntry* {
        for (size_t i = 0u; i < inlineCount; ++i) {
            if (inlineEntries[i].kind == kind && inlineEntries[i].handleRaw == handleRaw) {
                return &inlineEntries[i];
            }
        }
        for (size_t i = 0u; i < extraEntries.Size(); ++i) {
            TrackEntry* entry = extraEntries.TryGet(i);
            if (entry->kind == kind && entry->handleRaw == handleRaw) {
                return entry;
            }
        }
        return nullptr;
    };

    auto findOrInsert = [&](ResourceKind kind, u64 handleRaw, size_t initialSize) noexcept -> TrackEntry* {
        if (TrackEntry* existing = findEntry(kind, handleRaw)) {
            return existing;
        }
        TrackEntry fresh{};
        fresh.kind = kind;
        fresh.handleRaw = handleRaw;
        fresh.requiredCapacity = initialSize;
        if (inlineCount < kInlineTrackCapacity) {
            inlineEntries[inlineCount] = fresh;
            return &inlineEntries[inlineCount++];
        }
        if (!extraEntries.Reserve(extraEntries.Size() + 1u) || !extraEntries.TryPushBack(fresh)) {
            return nullptr;
        }
        return extraEntries.TryGet(extraEntries.Size() - 1u);
    };

    auto isTextureRegionCovered = [](const detail::PodVec<TextureWrittenRegion>& regions, u32 mipLevel, u32 arrayLayer,
                                     TextureAspect aspect, u32 x0, u32 y0, u32 x1, u32 y1) noexcept -> bool {
        for (size_t i = 0u; i < regions.Size(); ++i) {
            const TextureWrittenRegion* r = regions.TryGet(i);
            if (r->mipLevel == mipLevel && r->arrayLayer == arrayLayer && r->aspect == aspect && r->x0 <= x0 &&
                r->y0 <= y0 && r->x1 >= x1 && r->y1 >= y1) {
                return true;
            }
        }
        return false;
    };

    auto accountViewWrite = [&](TextureViewHandle view, TextureAspect aspect) noexcept -> Result<void> {
        if (!view.IsValid()) {
            return Result<void>::Success();
        }
        ErrorCode code = ErrorCode::Ok;
        const TextureViewRecord* viewRec = m_textureViews.Find(view, code);
        if (viewRec == nullptr) {
            return Result<void>::Success();
        }
        const TextureRecord* texRec = m_textures.Find(viewRec->texture, code);
        if (texRec == nullptr) {
            return Result<void>::Success();
        }
        TextureAspect aspects[2] = {TextureAspect::Color, TextureAspect::Color};
        u32 aspectCount = 0u;
        if (!ResolveDeviceAspects(texRec->desc.format, aspect, aspects, aspectCount) || aspectCount == 0u) {
            return Result<void>::Success();
        }
        TrackEntry* existing = findEntry(ResourceKind::Texture, viewRec->texture.value);
        const bool alreadyModified = (existing != nullptr && existing->modifiedInStream);
        size_t neededAdd = 0u;
        for (u32 m = 0u; m < viewRec->desc.range.mipLevelCount; ++m) {
            Extent3D mipExt{};
            const u32 mip = viewRec->desc.range.baseMipLevel + m;
            if (ComputeMipExtent(texRec->desc, mip, mipExt).IsErr() || mipExt.width == 0u || mipExt.height == 0u) {
                continue;
            }
            for (u32 l = 0u; l < viewRec->desc.range.layerCount; ++l) {
                const u32 layer = viewRec->desc.range.baseArrayLayer + l;
                for (u32 a = 0u; a < aspectCount; ++a) {
                    if (!alreadyModified &&
                        isTextureRegionCovered(texRec->writtenRegions, mip, layer, aspects[a], 0u, 0u, mipExt.width,
                                               mipExt.height)) {
                        continue;
                    }
                    if (!SafeAddSizeLocal(neededAdd, 1u, neededAdd)) {
                        return Result<void>::Failure(
                                MakeError(ErrorCode::OutOfMemory, "texture view tracking reservation overflow"));
                    }
                }
            }
        }
        if (neededAdd == 0u) {
            return Result<void>::Success();
        }
        TrackEntry* dstEntry =
                existing != nullptr ? existing
                                    : findOrInsert(ResourceKind::Texture, viewRec->texture.value,
                                                   texRec->writtenRegions.Size());
        if (dstEntry == nullptr) {
            return Result<void>::Failure(
                    MakeError(ErrorCode::OutOfMemory, "submission tracking table allocation failed"));
        }
        size_t nextCap = 0u;
        if (!SafeAddSizeLocal(dstEntry->requiredCapacity, neededAdd, nextCap) || nextCap > UINT32_MAX) {
            return Result<void>::Failure(
                    MakeError(ErrorCode::OutOfMemory, "texture view tracking reservation overflow"));
        }
        dstEntry->requiredCapacity = nextCap;
        dstEntry->modifiedInStream = true;
        return Result<void>::Success();
    };

    // Pass 1: compute upper-bound written-range / written-region capacity for every target.
    CommandStreamReader reader = commandBuffer.Reader();
    CommandRecordView rec{};
    while (reader.Next(rec)) {
        ErrorCode code = ErrorCode::Ok;
        if (rec.op == CommandOp::BeginRenderPass) {
            const CommandBeginRenderPassPayload* payload = rec.TryAs<CommandBeginRenderPassPayload>();
            if (payload == nullptr) {
                continue;
            }
            for (u32 i = 0u; i < payload->colorCount; ++i) {
                const RenderPassColorAttachment& att = payload->colorAttachments[i];
                if (att.loadOp == LoadOp::Clear && att.storeOp == StoreOp::Store) {
                    const Result<void> r = accountViewWrite(att.view, TextureAspect::Color);
                    if (r.IsErr()) {
                        return r;
                    }
                }
                if (att.resolveTarget.IsValid()) {
                    const Result<void> r = accountViewWrite(att.resolveTarget, TextureAspect::Color);
                    if (r.IsErr()) {
                        return r;
                    }
                }
            }
            if (payload->hasDepth != 0u) {
                const bool clearDepth = payload->depthAttachment.depthLoadOp == LoadOp::Clear &&
                                        payload->depthAttachment.depthStoreOp == StoreOp::Store;
                const bool clearStencil = payload->depthAttachment.stencilLoadOp == LoadOp::Clear &&
                                          payload->depthAttachment.stencilStoreOp == StoreOp::Store;
                if (clearDepth) {
                    const Result<void> r = accountViewWrite(payload->depthAttachment.view, TextureAspect::Depth);
                    if (r.IsErr()) {
                        return r;
                    }
                }
                if (clearStencil) {
                    const Result<void> r = accountViewWrite(payload->depthAttachment.view, TextureAspect::Stencil);
                    if (r.IsErr()) {
                        return r;
                    }
                }
            }
        } else if (rec.op == CommandOp::CopyBufferToBuffer) {
            const CommandCopyBufferToBufferPayload* payload = rec.TryAs<CommandCopyBufferToBufferPayload>();
            if (payload == nullptr || payload->size == 0u) {
                continue;
            }
            const BufferRecord* srcRec = m_buffers.Find(payload->source, code);
            const BufferRecord* dstRec = m_buffers.Find(payload->destination, code);
            if (srcRec == nullptr || dstRec == nullptr) {
                continue;
            }
            const TrackEntry* srcEntry = findEntry(ResourceKind::Buffer, payload->source.value);
            size_t srcContribution = 0u;
            if (srcEntry != nullptr && srcEntry->modifiedInStream) {
                srcContribution = srcEntry->requiredCapacity;
            } else if (!srcRec->contentsInvalidated && srcRec->writtenRanges.Size() > 0u) {
                const u64 srcStart = payload->sourceOffset;
                const u64 srcEnd = srcStart + payload->size;
                for (size_t ri = 0u; ri < srcRec->writtenRanges.Size(); ++ri) {
                    const BufferValidRange* r = srcRec->writtenRanges.TryGet(ri);
                    const u64 rStart = r->offset;
                    const u64 rEnd = rStart + r->size;
                    if (rEnd > srcStart && rStart < srcEnd) {
                        ++srcContribution;
                    }
                }
            }
            TrackEntry* existingDst = findEntry(ResourceKind::Buffer, payload->destination.value);
            size_t splitExtra = 0u;
            if (existingDst != nullptr && existingDst->modifiedInStream) {
                splitExtra = existingDst->requiredCapacity > 0u ? 1u : 0u;
            } else {
                const u64 dstStart = payload->destinationOffset;
                const u64 dstEnd = dstStart + payload->size;
                for (size_t ri = 0u; ri < dstRec->writtenRanges.Size(); ++ri) {
                    const BufferValidRange* r = dstRec->writtenRanges.TryGet(ri);
                    if (r->offset < dstStart && r->offset + r->size > dstEnd) {
                        splitExtra = 1u;
                        break;
                    }
                }
            }
            const bool fullOverwrite = (payload->destinationOffset == 0u && payload->size == dstRec->desc.size);
            if (srcContribution == 0u && splitExtra == 0u && existingDst == nullptr && !fullOverwrite) {
                // Destination still marked modifiedInStream if later copies read from it.
                TrackEntry* dstEntry =
                        findOrInsert(ResourceKind::Buffer, payload->destination.value, dstRec->writtenRanges.Size());
                if (dstEntry == nullptr) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::OutOfMemory, "submission tracking table allocation failed"));
                }
                dstEntry->modifiedInStream = true;
                continue;
            }
            TrackEntry* dstEntry =
                    existingDst != nullptr
                            ? existingDst
                            : findOrInsert(ResourceKind::Buffer, payload->destination.value,
                                           dstRec->writtenRanges.Size());
            if (dstEntry == nullptr) {
                return Result<void>::Failure(
                        MakeError(ErrorCode::OutOfMemory, "submission tracking table allocation failed"));
            }
            size_t nextCap = 0u;
            if (fullOverwrite) {
                nextCap = srcContribution > dstEntry->requiredCapacity ? srcContribution : dstEntry->requiredCapacity;
            } else {
                size_t delta = 0u;
                if (!SafeAddSizeLocal(splitExtra, srcContribution, delta) ||
                    !SafeAddSizeLocal(dstEntry->requiredCapacity, delta, nextCap)) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::OutOfMemory, "buffer tracking reservation overflow"));
                }
            }
            if (nextCap > UINT32_MAX) {
                return Result<void>::Failure(
                        MakeError(ErrorCode::OutOfMemory, "buffer tracking reservation overflow"));
            }
            dstEntry->requiredCapacity = nextCap;
            dstEntry->modifiedInStream = true;
        } else if (rec.op == CommandOp::CopyBufferToTexture) {
            const CommandCopyBufferToTexturePayload* payload = rec.TryAs<CommandCopyBufferToTexturePayload>();
            if (payload == nullptr || payload->extent.width == 0u || payload->extent.height == 0u ||
                payload->extent.depth == 0u) {
                continue;
            }
            const BufferRecord* srcBuf = m_buffers.Find(payload->buffer, code);
            const TextureRecord* dstTex = m_textures.Find(payload->texture, code);
            if (srcBuf == nullptr || dstTex == nullptr || payload->mipLevel >= dstTex->desc.mipLevels ||
                payload->arrayLayer >= dstTex->desc.arrayLayers) {
                continue;
            }
            Extent3D mipExtent{};
            if (ComputeMipExtent(dstTex->desc, payload->mipLevel, mipExtent).IsErr() ||
                payload->origin.x >= mipExtent.width || payload->origin.y >= mipExtent.height) {
                continue;
            }
            const u32 x0 = payload->origin.x;
            const u32 y0 = payload->origin.y;
            const u32 maxW = mipExtent.width - payload->origin.x;
            const u32 maxH = mipExtent.height - payload->origin.y;
            const u32 x1 = x0 + (payload->extent.width > maxW ? maxW : payload->extent.width);
            const u32 y1 = y0 + (payload->extent.height > maxH ? maxH : payload->extent.height);
            if (x1 <= x0 || y1 <= y0) {
                continue;
            }
            TextureAspect aspects[2] = {TextureAspect::Color, TextureAspect::Color};
            u32 aspectCount = 0u;
            if (!ResolveDeviceAspects(dstTex->desc.format, TextureAspect::All, aspects, aspectCount) ||
                aspectCount == 0u) {
                continue;
            }
            const TrackEntry* srcEntry = findEntry(ResourceKind::Buffer, payload->buffer.value);
            const bool srcModified = (srcEntry != nullptr && srcEntry->modifiedInStream);
            TrackEntry* existingDst = findEntry(ResourceKind::Texture, payload->texture.value);
            const bool dstModified = (existingDst != nullptr && existingDst->modifiedInStream);

            if (!srcModified) {
                BufferTextureCopyLayout copyLayout{};
                const Result<void> layoutRes = ValidateBufferTextureCopyLayout(
                        dstTex->desc, payload->mipLevel, payload->arrayLayer, payload->origin, payload->extent,
                        payload->bytesPerRow, payload->rowsPerImage, false, false, copyLayout);
                const bool srcValid =
                        !srcBuf->contentsInvalidated && layoutRes.IsOk() &&
                        (copyLayout.requiredBytes == 0u ||
                         IsBufferRangeCovered(srcBuf->writtenRanges, payload->bufferOffset, copyLayout.requiredBytes));
                if (srcValid) {
                    size_t neededAdd = 0u;
                    for (u32 a = 0u; a < aspectCount; ++a) {
                        if (!dstModified &&
                            isTextureRegionCovered(dstTex->writtenRegions, payload->mipLevel, payload->arrayLayer,
                                                   aspects[a], x0, y0, x1, y1)) {
                            continue;
                        }
                        ++neededAdd;
                    }
                    if (neededAdd == 0u) {
                        continue;
                    }
                    TrackEntry* dstEntry =
                            existingDst != nullptr
                                    ? existingDst
                                    : findOrInsert(ResourceKind::Texture, payload->texture.value,
                                                   dstTex->writtenRegions.Size());
                    if (dstEntry == nullptr) {
                        return Result<void>::Failure(
                                MakeError(ErrorCode::OutOfMemory, "submission tracking table allocation failed"));
                    }
                    size_t nextCap = 0u;
                    if (!SafeAddSizeLocal(dstEntry->requiredCapacity, neededAdd, nextCap) || nextCap > UINT32_MAX) {
                        return Result<void>::Failure(
                                MakeError(ErrorCode::OutOfMemory, "texture tracking reservation overflow"));
                    }
                    dstEntry->requiredCapacity = nextCap;
                    dstEntry->modifiedInStream = true;
                } else {
                    const size_t baseCount =
                            existingDst != nullptr ? existingDst->requiredCapacity : dstTex->writtenRegions.Size();
                    if (baseCount == 0u) {
                        continue;
                    }
                    TrackEntry* dstEntry =
                            existingDst != nullptr
                                    ? existingDst
                                    : findOrInsert(ResourceKind::Texture, payload->texture.value,
                                                   dstTex->writtenRegions.Size());
                    if (dstEntry == nullptr) {
                        return Result<void>::Failure(
                                MakeError(ErrorCode::OutOfMemory, "submission tracking table allocation failed"));
                    }
                    size_t nextCap = 0u;
                    if (!SafeMulSizeLocal(dstEntry->requiredCapacity, 4u, nextCap) || nextCap > UINT32_MAX) {
                        return Result<void>::Failure(
                                MakeError(ErrorCode::OutOfMemory, "texture erase tracking reservation overflow"));
                    }
                    dstEntry->requiredCapacity = nextCap;
                    dstEntry->modifiedInStream = true;
                }
            } else {
                TrackEntry* dstEntry =
                        existingDst != nullptr
                                ? existingDst
                                : findOrInsert(ResourceKind::Texture, payload->texture.value,
                                               dstTex->writtenRegions.Size());
                if (dstEntry == nullptr) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::OutOfMemory, "submission tracking table allocation failed"));
                }
                size_t writeCap = 0u;
                size_t eraseCap = 0u;
                if (!SafeAddSizeLocal(dstEntry->requiredCapacity, static_cast<size_t>(aspectCount), writeCap) ||
                    !SafeMulSizeLocal(dstEntry->requiredCapacity, 4u, eraseCap)) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::OutOfMemory, "texture tracking reservation overflow"));
                }
                const size_t nextCap = writeCap > eraseCap ? writeCap : eraseCap;
                if (nextCap > UINT32_MAX) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::OutOfMemory, "texture tracking reservation overflow"));
                }
                dstEntry->requiredCapacity = nextCap;
                dstEntry->modifiedInStream = true;
            }
        }
    }

    // Pass 2: reserve target tracking vectors; roll back any empty reservations on OOM.
    const size_t totalEntries = inlineCount + extraEntries.Size();
    auto entryAt = [&](size_t idx) noexcept -> TrackEntry& {
        return idx < inlineCount ? inlineEntries[idx] : *extraEntries.TryGet(idx - inlineCount);
    };
    auto rollbackEmptyReservations = [&](size_t count) noexcept {
        for (size_t i = 0u; i < count; ++i) {
            const TrackEntry& entry = entryAt(i);
            if (!entry.reservedFromEmpty) {
                continue;
            }
            ErrorCode code = ErrorCode::Ok;
            if (entry.kind == ResourceKind::Buffer) {
                BufferRecord* bufRec = m_buffers.Find(BufferHandle(entry.handleRaw), code);
                if (bufRec != nullptr && bufRec->writtenRanges.Size() == 0u) {
                    bufRec->writtenRanges.Reset();
                }
            } else if (entry.kind == ResourceKind::Texture) {
                TextureRecord* texRec = m_textures.Find(TextureHandle(entry.handleRaw), code);
                if (texRec != nullptr && texRec->writtenRegions.Size() == 0u) {
                    texRec->writtenRegions.Reset();
                }
            }
        }
    };

    for (size_t i = 0u; i < totalEntries; ++i) {
        TrackEntry& entry = entryAt(i);
        if (entry.requiredCapacity == 0u) {
            continue;
        }
        ErrorCode code = ErrorCode::Ok;
        if (entry.kind == ResourceKind::Buffer) {
            BufferRecord* bufRec = m_buffers.Find(BufferHandle(entry.handleRaw), code);
            if (bufRec == nullptr) {
                continue;
            }
            if (!bufRec->writtenRanges.GetAllocator().IsValid()) {
                bufRec->writtenRanges = detail::PodVec<BufferValidRange>(m_allocator);
            }
            if (entry.requiredCapacity > bufRec->writtenRanges.Capacity()) {
                const bool wasEmpty = (bufRec->writtenRanges.Capacity() == 0u && bufRec->writtenRanges.Size() == 0u);
                if (!bufRec->writtenRanges.Reserve(entry.requiredCapacity)) {
                    rollbackEmptyReservations(i);
                    return Result<void>::Failure(
                            MakeError(ErrorCode::OutOfMemory, "failed to reserve buffer written-range tracking"));
                }
                entry.reservedFromEmpty = wasEmpty;
            }
        } else if (entry.kind == ResourceKind::Texture) {
            TextureRecord* texRec = m_textures.Find(TextureHandle(entry.handleRaw), code);
            if (texRec == nullptr) {
                continue;
            }
            if (!texRec->writtenRegions.GetAllocator().IsValid()) {
                texRec->writtenRegions = detail::PodVec<TextureWrittenRegion>(m_allocator);
            }
            if (entry.requiredCapacity > texRec->writtenRegions.Capacity()) {
                const bool wasEmpty = (texRec->writtenRegions.Capacity() == 0u && texRec->writtenRegions.Size() == 0u);
                if (!texRec->writtenRegions.Reserve(entry.requiredCapacity)) {
                    rollbackEmptyReservations(i);
                    return Result<void>::Failure(
                            MakeError(ErrorCode::OutOfMemory, "failed to reserve texture written-region tracking"));
                }
                entry.reservedFromEmpty = wasEmpty;
            }
        }
    }
    return Result<void>::Success();
}

Result<FramePreflightResult> DeviceBase::PreflightFrameThunk(void* context,
                                                             const FramePreflightRequest& request) noexcept {
    if (context == nullptr) {
        return Result<FramePreflightResult>::Failure(MakeError(ErrorCode::InvalidState, "null preflight context"));
    }
    return static_cast<DeviceBase*>(context)->PreflightFrame(request);
}

void DeviceBase::ReleasePreflightThunk(void* context, u64 reservationId) noexcept {
    if (context != nullptr) {
        static_cast<DeviceBase*>(context)->ReleasePreflightReservation(reservationId);
    }
}

DevicePreflightHandle DeviceBase::GetPreflightHandle() noexcept {
    DevicePreflightHandle handle;
    handle.context = this;
    handle.epoch = m_epoch;
    handle.preflight = &DeviceBase::PreflightFrameThunk;
    handle.releaseReservation = &DeviceBase::ReleasePreflightThunk;
    return handle;
}

void DeviceBase::RecordCommittedBufferWrite(BufferHandle buffer, u64 offset, u64 sizeBytes) noexcept {
    if (sizeBytes == 0u) {
        return;
    }
    ErrorCode code = ErrorCode::Ok;
    BufferRecord* record = m_buffers.Find(buffer, code);
    if (record == nullptr || offset > record->desc.size || sizeBytes > record->desc.size - offset) {
        return;
    }
    MergeBufferValidRange(record->writtenRanges, m_allocator, offset, sizeBytes);
}

void DeviceBase::RecordCommittedTextureWrite(TextureHandle texture, u32 mipLevel, u32 arrayLayer,
                                             TextureAspect aspect, Origin3D origin, Extent3D extent) noexcept {
    if (extent.width == 0u || extent.height == 0u || extent.depth == 0u) {
        return;
    }
    ErrorCode code = ErrorCode::Ok;
    TextureRecord* record = m_textures.Find(texture, code);
    if (record == nullptr || mipLevel >= record->desc.mipLevels || arrayLayer >= record->desc.arrayLayers) {
        return;
    }
    Extent3D mipExtent{};
    if (ComputeMipExtent(record->desc, mipLevel, mipExtent).IsErr()) {
        return;
    }
    if (origin.x >= mipExtent.width || origin.y >= mipExtent.height) {
        return;
    }
    const u32 x0 = origin.x;
    const u32 y0 = origin.y;
    const u32 maxW = mipExtent.width - origin.x;
    const u32 maxH = mipExtent.height - origin.y;
    const u32 x1 = x0 + (extent.width > maxW ? maxW : extent.width);
    const u32 y1 = y0 + (extent.height > maxH ? maxH : extent.height);
    if (x1 <= x0 || y1 <= y0) {
        return;
    }
    TextureAspect aspects[2] = {TextureAspect::Color, TextureAspect::Color};
    u32 aspectCount = 0;
    if (!ResolveDeviceAspects(record->desc.format, aspect, aspects, aspectCount)) {
        return;
    }
    if (!record->writtenRegions.GetAllocator().IsValid()) {
        record->writtenRegions = detail::PodVec<TextureWrittenRegion>(m_allocator);
    }
    for (u32 a = 0; a < aspectCount; ++a) {
        bool alreadyCovered = false;
        size_t i = 0;
        while (i < record->writtenRegions.Size()) {
            const TextureWrittenRegion* r = record->writtenRegions.TryGet(i);
            if (r->mipLevel == mipLevel && r->arrayLayer == arrayLayer && r->aspect == aspects[a]) {
                if (r->x0 <= x0 && r->y0 <= y0 && r->x1 >= x1 && r->y1 >= y1) {
                    alreadyCovered = true;
                    break;
                }
                if (x0 <= r->x0 && y0 <= r->y0 && x1 >= r->x1 && y1 >= r->y1) {
                    if (i + 1u < record->writtenRegions.Size()) {
                        *record->writtenRegions.TryGet(i) =
                                *record->writtenRegions.TryGet(record->writtenRegions.Size() - 1u);
                    }
                    record->writtenRegions.PopBack();
                    continue;
                }
            }
            ++i;
        }
        if (!alreadyCovered && record->writtenRegions.Reserve(record->writtenRegions.Size() + 1u)) {
            (void)record->writtenRegions.TryPushBack(
                    TextureWrittenRegion{mipLevel, arrayLayer, aspects[a], x0, y0, x1, y1});
        }
    }
}

void DeviceBase::EraseCommittedTextureRegion(TextureHandle texture, u32 mipLevel, u32 arrayLayer, TextureAspect aspect,
                                             Origin3D origin, Extent3D extent) noexcept {
    if (extent.width == 0u || extent.height == 0u || extent.depth == 0u) {
        return;
    }
    ErrorCode code = ErrorCode::Ok;
    TextureRecord* record = m_textures.Find(texture, code);
    if (record == nullptr || record->writtenRegions.Size() == 0u || mipLevel >= record->desc.mipLevels ||
        arrayLayer >= record->desc.arrayLayers) {
        return;
    }
    Extent3D mipExtent{};
    if (ComputeMipExtent(record->desc, mipLevel, mipExtent).IsErr()) {
        return;
    }
    if (origin.x >= mipExtent.width || origin.y >= mipExtent.height) {
        return;
    }
    const u32 cutX0 = origin.x;
    const u32 cutY0 = origin.y;
    const u32 maxW = mipExtent.width - origin.x;
    const u32 maxH = mipExtent.height - origin.y;
    const u32 cutX1 = cutX0 + (extent.width > maxW ? maxW : extent.width);
    const u32 cutY1 = cutY0 + (extent.height > maxH ? maxH : extent.height);
    if (cutX1 <= cutX0 || cutY1 <= cutY0) {
        return;
    }
    TextureAspect aspects[2] = {TextureAspect::Color, TextureAspect::Color};
    u32 aspectCount = 0;
    if (!ResolveDeviceAspects(record->desc.format, aspect, aspects, aspectCount)) {
        return;
    }
    for (u32 a = 0; a < aspectCount; ++a) {
        size_t i = 0u;
        const size_t initialCount = record->writtenRegions.Size();
        size_t remaining = initialCount;
        while (i < remaining) {
            const TextureWrittenRegion cur = *record->writtenRegions.TryGet(i);
            if (cur.mipLevel != mipLevel || cur.arrayLayer != arrayLayer || cur.aspect != aspects[a] ||
                cur.x1 <= cutX0 || cur.x0 >= cutX1 || cur.y1 <= cutY0 || cur.y0 >= cutY1) {
                ++i;
                continue;
            }
            const u32 ix0 = cur.x0 > cutX0 ? cur.x0 : cutX0;
            const u32 iy0 = cur.y0 > cutY0 ? cur.y0 : cutY0;
            const u32 ix1 = cur.x1 < cutX1 ? cur.x1 : cutX1;
            const u32 iy1 = cur.y1 < cutY1 ? cur.y1 : cutY1;
            // Remove cur by swapping with the last active entry in [0, remaining) or end.
            const size_t lastIdx = record->writtenRegions.Size() - 1u;
            if (i != lastIdx) {
                *record->writtenRegions.TryGet(i) = *record->writtenRegions.TryGet(lastIdx);
            }
            record->writtenRegions.PopBack();
            if (lastIdx < remaining) {
                --remaining;
            }
            // Emit up to 4 non-overlapping remainder pieces outside [ix0, ix1) x [iy0, iy1).
            TextureWrittenRegion pieces[4]{};
            u32 pieceCount = 0u;
            if (cur.y0 < iy0) {
                pieces[pieceCount++] = TextureWrittenRegion{mipLevel, arrayLayer, aspects[a], cur.x0, cur.y0, cur.x1, iy0};
            }
            if (iy1 < cur.y1) {
                pieces[pieceCount++] = TextureWrittenRegion{mipLevel, arrayLayer, aspects[a], cur.x0, iy1, cur.x1, cur.y1};
            }
            if (cur.x0 < ix0) {
                pieces[pieceCount++] = TextureWrittenRegion{mipLevel, arrayLayer, aspects[a], cur.x0, iy0, ix0, iy1};
            }
            if (ix1 < cur.x1) {
                pieces[pieceCount++] = TextureWrittenRegion{mipLevel, arrayLayer, aspects[a], ix1, iy0, cur.x1, iy1};
            }
            if (pieceCount > 0u && record->writtenRegions.Reserve(record->writtenRegions.Size() + pieceCount)) {
                for (u32 p = 0u; p < pieceCount; ++p) {
                    (void)record->writtenRegions.TryPushBack(pieces[p]);
                }
            }
        }
    }
}

bool DeviceBase::IsBufferRangeWritten(BufferHandle buffer, u64 offset, u64 size) const noexcept {
    if (!m_initialized || m_lost) {
        return false;
    }
    ErrorCode code = ErrorCode::Ok;
    const BufferRecord* record = m_buffers.Find(buffer, code);
    if (record == nullptr || record->contentsInvalidated) {
        return false;
    }
    if (size == 0u) {
        if (offset != 0u) {
            return false;
        }
        size = record->desc.size;
    }
    if (offset > record->desc.size || size > record->desc.size - offset) {
        return false;
    }
    return IsBufferRangeCovered(record->writtenRanges, offset, size);
}

Result<void> DeviceBase::GetBufferWrittenRanges(BufferHandle buffer, Array<BufferValidRange>& outRanges) const {
    outRanges.Clear();
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return initialized;
    }
    ErrorCode code = ErrorCode::Ok;
    const BufferRecord* record = m_buffers.Find(buffer, code);
    if (record == nullptr) {
        return Result<void>::Failure(MakeError(code, "buffer handle is stale or invalid"));
    }
    if (record->contentsInvalidated || record->writtenRanges.Size() == 0u) {
        return Result<void>::Success();
    }
    if (!outRanges.Reserve(record->writtenRanges.Size())) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfMemory, "written ranges output allocation failed"));
    }
    for (size_t i = 0; i < record->writtenRanges.Size(); ++i) {
        if (!outRanges.TryPushBack(*record->writtenRanges.TryGet(i))) {
            return Result<void>::Failure(MakeError(ErrorCode::OutOfMemory, "written ranges output push failed"));
        }
    }
    return Result<void>::Success();
}

bool DeviceBase::IsTextureRegionWritten(TextureHandle texture, u32 mipLevel, u32 arrayLayer, TextureAspect aspect,
                                        Origin3D origin, Extent3D extent) const noexcept {
    if (!m_initialized || m_lost || extent.width == 0u || extent.height == 0u || extent.depth == 0u) {
        return false;
    }
    ErrorCode code = ErrorCode::Ok;
    const TextureRecord* record = m_textures.Find(texture, code);
    if (record == nullptr || record->contentsInvalidated || mipLevel >= record->desc.mipLevels ||
        arrayLayer >= record->desc.arrayLayers) {
        return false;
    }
    Extent3D mipExtent{};
    if (ComputeMipExtent(record->desc, mipLevel, mipExtent).IsErr()) {
        return false;
    }
    if (origin.x > mipExtent.width || extent.width > mipExtent.width - origin.x || origin.y > mipExtent.height ||
        extent.height > mipExtent.height - origin.y || origin.z > mipExtent.depth ||
        extent.depth > mipExtent.depth - origin.z) {
        return false;
    }
    TextureAspect aspects[2] = {TextureAspect::Color, TextureAspect::Color};
    u32 aspectCount = 0;
    if (!ResolveDeviceAspects(record->desc.format, aspect, aspects, aspectCount)) {
        return false;
    }
    const Rect2U target{origin.x, origin.y, origin.x + extent.width, origin.y + extent.height};
    constexpr size_t kMaxLocalRects = 256u;
    Rect2U rects[kMaxLocalRects]{};
    for (u32 a = 0; a < aspectCount; ++a) {
        size_t count = 0;
        for (size_t i = 0; i < record->writtenRegions.Size(); ++i) {
            const TextureWrittenRegion* r = record->writtenRegions.TryGet(i);
            if (r->mipLevel == mipLevel && r->arrayLayer == arrayLayer && r->aspect == aspects[a]) {
                if (count < kMaxLocalRects) {
                    rects[count++] = Rect2U{r->x0, r->y0, r->x1, r->y1};
                }
            }
        }
        if (!IsRectCoveredByUnion2D(Span<const Rect2U>(rects, count), target)) {
            return false;
        }
    }
    return true;
}

bool DeviceBase::IsTextureSubresourceWritten(TextureHandle texture, u32 mipLevel, u32 arrayLayer,
                                             TextureAspect aspect) const noexcept {
    if (!m_initialized || m_lost) {
        return false;
    }
    ErrorCode code = ErrorCode::Ok;
    const TextureRecord* record = m_textures.Find(texture, code);
    if (record == nullptr || record->contentsInvalidated || mipLevel >= record->desc.mipLevels ||
        arrayLayer >= record->desc.arrayLayers) {
        return false;
    }
    Extent3D mipExtent{};
    if (ComputeMipExtent(record->desc, mipLevel, mipExtent).IsErr()) {
        return false;
    }
    return IsTextureRegionWritten(texture, mipLevel, arrayLayer, aspect, Origin3D{0, 0, 0},
                                  Extent3D{mipExtent.width, mipExtent.height, 1});
}

void DeviceBase::ReleasePreflightReservation(u64 reservationId) noexcept {
    if (reservationId != 0 && m_activePreflightReservationId == reservationId) {
        m_activePreflightReservationId = 0;
    }
}

Result<FramePreflightResult> DeviceBase::PreflightFrame(const FramePreflightRequest& request) noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<FramePreflightResult>::Failure(operational.GetError());
    }
    if (request.expectedEpoch == 0 || request.expectedEpoch != m_epoch) {
        return Result<FramePreflightResult>::Failure(
                MakeError(ErrorCode::CrossContext, "preflight expectedEpoch mismatches device epoch"));
    }
    if (m_activePreflightReservationId != 0) {
        return Result<FramePreflightResult>::Failure(
                MakeError(ErrorCode::InvalidState, "another frame preflight reservation is already active"));
    }
    if (request.segments.Size() != 0 && request.segments.Data() == nullptr) {
        return Result<FramePreflightResult>::Failure(
                MakeError(ErrorCode::InvalidArgument, "non-empty segments span has null data"));
    }
    if (request.uploads.Size() != 0 && request.uploads.Data() == nullptr) {
        return Result<FramePreflightResult>::Failure(
                MakeError(ErrorCode::InvalidArgument, "non-empty uploads span has null data"));
    }

    if (request.segments.Size() > static_cast<size_t>(UINT32_MAX)) {
        return Result<FramePreflightResult>::Failure(
                MakeError(ErrorCode::OutOfCapacity, "preflight segment count exceeds u32 limit"));
    }

    FramePreflightResult result;
    result.epoch = m_epoch;
    result.segmentCount = static_cast<u32>(request.segments.Size());

    auto makePreflightFailure = [&](ErrorCode code, u32 segIdx, u32 passId, u32 cmdByteOff, u32 uploadIdx,
                                    ResourceKind kind, u64 handle, const char* msg) noexcept {
        result.ok = false;
        result.reservationId = 0;
        result.reservedUploadBytes = 0;
        result.firstError.code = code;
        result.firstError.frameId = request.frameId;
        result.firstError.segmentIndex = segIdx;
        result.firstError.logicalPassId = passId;
        result.firstError.commandByteOffset = cmdByteOff;
        result.firstError.uploadIndex = uploadIdx;
        result.firstError.resourceKind = kind;
        result.firstError.resourceHandle = handle;
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
        (void)msg;
        result.firstError.message = StringView();
#else
        result.firstError.message = StringView(msg != nullptr ? msg : "");
#endif
        return Result<FramePreflightResult>::Success(result);
    };
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
#define NOVA_PF_FAIL(code, seg, pass, off, up, kind, h, msg) \
    makePreflightFailure((code), (seg), (pass), (off), (up), (kind), (h), nullptr)
#else
#define NOVA_PF_FAIL(code, seg, pass, off, up, kind, h, msg) \
    makePreflightFailure((code), (seg), (pass), (off), (up), (kind), (h), (msg))
#endif

    // 1. Validate every planned upload before any device write.
    RecoveryState recovery(m_allocator);
    u64 totalUploadBytes = 0;
    for (size_t i = 0; i < request.uploads.Size(); ++i) {
        const PlannedUploadDesc& up = request.uploads[i];
        if (request.segments.Size() > 0 && up.segmentIndex >= request.segments.Size()) {
            return NOVA_PF_FAIL(ErrorCode::InvalidArgument, up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                up.uploadIndex, up.kind, up.handleRaw, "planned upload segmentIndex out of range");
        }
        ErrorCode code = ErrorCode::Ok;
        if (up.kind == ResourceKind::Buffer) {
            const BufferRecord* buf = m_buffers.Find(BufferHandle(up.handleRaw), code);
            if (buf == nullptr) {
                return NOVA_PF_FAIL(code, up.segmentIndex, kInvalidIndex32, kInvalidIndex32, up.uploadIndex,
                                    ResourceKind::Buffer, up.handleRaw, "planned upload buffer is stale or invalid");
            }
            if (!HasUsage(buf->desc.usage, BufferUsage::CopyDst) &&
                !HasUsage(buf->desc.usage, BufferUsage::MapWrite)) {
                return NOVA_PF_FAIL(ErrorCode::InvalidArgument, up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                    up.uploadIndex, ResourceKind::Buffer, up.handleRaw,
                                    "planned upload buffer lacks CopyDst/MapWrite usage");
            }
            if (up.byteOffset > buf->desc.size || up.byteSize > buf->desc.size - up.byteOffset) {
                return NOVA_PF_FAIL(ErrorCode::InvalidArgument, up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                    up.uploadIndex, ResourceKind::Buffer, up.handleRaw,
                                    "planned upload byte range exceeds buffer size");
            }
            if (up.commandByteOffset == kInvalidIndex32 && up.byteSize > 0) {
                // A planned full host upload restores only at its own segment.
                if (buf->contentsInvalidated && up.byteOffset == 0u && up.byteSize == buf->desc.size &&
                    !recovery.Restore(*this, up.kind, up.handleRaw, up.segmentIndex)) {
                    return NOVA_PF_FAIL(ErrorCode::OutOfMemory, up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                        up.uploadIndex, up.kind, up.handleRaw, "cannot record planned recovery");
                }
                if (up.byteSize > UINT64_MAX - totalUploadBytes) {
                    return NOVA_PF_FAIL(ErrorCode::OutOfCapacity, up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                        up.uploadIndex, ResourceKind::Buffer, up.handleRaw,
                                        "planned upload total bytes overflow");
                }
                totalUploadBytes += up.byteSize;
            }
        } else if (up.kind == ResourceKind::Texture) {
            const TextureRecord* tex = FindTextureForSubmission(TextureHandle(up.handleRaw), code);
            if (tex == nullptr) {
                return NOVA_PF_FAIL(code, up.segmentIndex, kInvalidIndex32, kInvalidIndex32, up.uploadIndex,
                                    ResourceKind::Texture, up.handleRaw, "planned upload texture is stale or invalid");
            }
            if (!HasUsage(tex->desc.usage, TextureUsage::CopyDst)) {
                return NOVA_PF_FAIL(ErrorCode::InvalidArgument, up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                    up.uploadIndex, ResourceKind::Texture, up.handleRaw,
                                    "planned upload texture lacks CopyDst usage");
            }
            BufferTextureCopyLayout copyLayout{};
            const Result<void> layoutRes = ValidateBufferTextureCopyLayout(
                    tex->desc, up.mipLevel, up.arrayLayer, up.origin, up.extent, up.bytesPerRow, up.rowsPerImage,
                    false, false, copyLayout);
            if (layoutRes.IsErr()) {
                return NOVA_PF_FAIL(layoutRes.Code(), up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                    up.uploadIndex, ResourceKind::Texture, up.handleRaw,
                                    "planned texture upload layout invalid");
            }
        } else {
            return NOVA_PF_FAIL(ErrorCode::InvalidArgument, up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                up.uploadIndex, up.kind, up.handleRaw, "unsupported planned upload resource kind");
        }
    }
#if !(defined(__EMSCRIPTEN__) && defined(NOVA_SHIPPING) && NOVA_SHIPPING)
    if (m_caps.backend != BackendType::WebGL2 && totalUploadBytes != 0) {
        // Free bytes alone cannot prove that each aligned write can fit
        // contiguously. Account for wrap, in-flight gaps and earlier uploads.
        const UploadRing::Trial trial(m_uploadRing);
        for (const PlannedUploadDesc& up : request.uploads) {
            if (up.kind != ResourceKind::Buffer || up.commandByteOffset != kInvalidIndex32 || up.byteSize == 0) {
                continue;
            }
            UploadAllocation scratch{};
            if (up.byteSize > m_uploadRing.FreeBytes() ||
                m_uploadRing.Allocate(static_cast<size_t>(up.byteSize), kDirectWriteAlignment, {}, scratch).IsErr()) {
                return NOVA_PF_FAIL(ErrorCode::OutOfCapacity, up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                    up.uploadIndex, up.kind, up.handleRaw, "planned write cannot fit in UploadRing");
            }
        }
    }
#else
    (void)totalUploadBytes;
#endif

    // 2. Pre-validate every segment in order before any native command or write.
    if (static_cast<u64>(request.segments.Size()) > UINT64_MAX - m_lastSubmittedValue) {
        return NOVA_PF_FAIL(ErrorCode::OutOfCapacity, 0u, kInvalidIndex32, kInvalidIndex32, kInvalidIndex32,
                            ResourceKind::Buffer, 0u, "submission counter would overflow for frame segments");
    }
    for (size_t s = 0; s < request.segments.Size(); ++s) {
        const PlannedSegmentDesc& seg = request.segments[s];
        if (seg.commandBuffer == nullptr) {
            return NOVA_PF_FAIL(ErrorCode::InvalidArgument, static_cast<u32>(s), seg.logicalPassId, 0u,
                                kInvalidIndex32, ResourceKind::Buffer, 0u, "planned segment commandBuffer is null");
        }
        recovery.segment = static_cast<u32>(s);
        SubmissionToken candidate{};
        FramePreflightError error{};
        const Result<void> prep = PrepareSubmission(*seg.commandBuffer, candidate, &error, &recovery);
        if (prep.IsErr()) {
            return NOVA_PF_FAIL(prep.Code(), static_cast<u32>(s), seg.logicalPassId, error.commandByteOffset,
                                kInvalidIndex32, error.resourceKind, error.resourceHandle, prep.GetError().message.Data());
        }
    }

    const Result<void> backendCheck = OnBackendPreflightFrame(request);
    if (backendCheck.IsErr()) {
        return NOVA_PF_FAIL(backendCheck.Code(), kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, kInvalidIndex32,
                            ResourceKind::Buffer, 0u, backendCheck.GetError().message.Data());
    }
#undef NOVA_PF_FAIL

    const u64 reservationId = ++m_nextPreflightReservationId;
    m_activePreflightReservationId = reservationId;
    result.ok = true;
    result.reservationId = reservationId;
    result.reservedUploadBytes = totalUploadBytes;
    return Result<FramePreflightResult>::Success(result);
}

void DeviceBase::MarkViewCommittedWritten(TextureViewHandle view, TextureAspect aspect,
                                          bool clearInvalidated) noexcept {
    if (!view.IsValid()) {
        return;
    }
    ErrorCode code = ErrorCode::Ok;
    const TextureViewRecord* viewRec = m_textureViews.Find(view, code);
    if (viewRec == nullptr) {
        return;
    }
    if (clearInvalidated) {
        ClearResourceContentsInvalidated(ResourceKind::Texture, viewRec->texture.value);
    }
    const TextureRecord* texRec = m_textures.Find(viewRec->texture, code);
    if (texRec == nullptr) {
        return;
    }
    for (u32 m = 0; m < viewRec->desc.range.mipLevelCount; ++m) {
        Extent3D mipExt{};
        const u32 mip = viewRec->desc.range.baseMipLevel + m;
        if (ComputeMipExtent(texRec->desc, mip, mipExt).IsOk()) {
            for (u32 l = 0; l < viewRec->desc.range.layerCount; ++l) {
                RecordCommittedTextureWrite(viewRec->texture, mip, viewRec->desc.range.baseArrayLayer + l, aspect,
                                            Origin3D{0, 0, 0}, Extent3D{mipExt.width, mipExt.height, 1});
            }
        }
    }
}

void DeviceBase::InvalidateTextureViewTarget(TextureViewHandle view) noexcept {
    if (!view.IsValid()) {
        return;
    }
    ErrorCode code = ErrorCode::Ok;
    const TextureViewRecord* viewRec = m_textureViews.Find(view, code);
    if (viewRec != nullptr) {
        TextureRecord* tex = m_textures.Find(viewRec->texture, code);
        if (tex != nullptr) {
            tex->contentsInvalidated = true;
            tex->writtenRegions.Clear();
        }
    }
}

SubmissionToken DeviceBase::PublishSubmission(const CommandBuffer& commandBuffer,
                                              SubmissionToken candidateToken) noexcept {
    // Clear invalidation flags on targets fully re-initialized by this committed submission.
    CommandStreamReader reader = commandBuffer.Reader();
    CommandRecordView rec{};
    while (reader.Next(rec)) {
        ErrorCode code = ErrorCode::Ok;
        if (rec.op == CommandOp::BeginRenderPass) {
            const CommandBeginRenderPassPayload* payload = rec.TryAs<CommandBeginRenderPassPayload>();
            if (payload != nullptr) {
                for (u32 i = 0; i < payload->colorCount; ++i) {
                    const RenderPassColorAttachment& att = payload->colorAttachments[i];
                    if (att.loadOp == LoadOp::Clear && att.storeOp == StoreOp::Store) {
                        MarkViewCommittedWritten(att.view, TextureAspect::Color, true);
                    }
                    if (att.resolveTarget.IsValid()) {
                        MarkViewCommittedWritten(att.resolveTarget, TextureAspect::Color, true);
                    }
                }
                if (payload->hasDepth != 0) {
                    const bool clearDepth = payload->depthAttachment.depthLoadOp == LoadOp::Clear &&
                                            payload->depthAttachment.depthStoreOp == StoreOp::Store;
                    const bool clearStencil = payload->depthAttachment.stencilLoadOp == LoadOp::Clear &&
                                              payload->depthAttachment.stencilStoreOp == StoreOp::Store;
                    if (clearDepth) {
                        MarkViewCommittedWritten(payload->depthAttachment.view, TextureAspect::Depth, true);
                    }
                    if (clearStencil) {
                        MarkViewCommittedWritten(payload->depthAttachment.view, TextureAspect::Stencil, false);
                    }
                }
            }
        } else if (rec.op == CommandOp::CopyBufferToBuffer) {
            const CommandCopyBufferToBufferPayload* payload = rec.TryAs<CommandCopyBufferToBufferPayload>();
            if (payload != nullptr) {
                const BufferRecord* srcRec = m_buffers.Find(payload->source, code);
                BufferRecord* dstRec = m_buffers.Find(payload->destination, code);
                if (srcRec != nullptr && dstRec != nullptr && payload->size > 0u) {
                    const u64 srcStart = payload->sourceOffset;
                    const u64 srcEnd = srcStart + payload->size;
                    const bool srcValidAny = !srcRec->contentsInvalidated && srcRec->writtenRanges.Size() > 0u;
                    const bool srcFullyValid =
                            !srcRec->contentsInvalidated &&
                            IsBufferRangeCovered(srcRec->writtenRanges, srcStart, payload->size);
                    // Copying unwritten bytes over destination invalidates previously valid bytes in that span.
                    // Because self-copies are validated non-overlapping in PrepareSubmission, subtracting the
                    // destination span and merging disjoint destination intervals preserves [srcStart, srcEnd).
                    SubtractBufferValidRange(dstRec->writtenRanges, m_allocator, payload->destinationOffset,
                                             payload->size);
                    if (srcValidAny) {
                        u64 scanCursor = srcStart;
                        while (scanCursor < srcEnd) {
                            bool found = false;
                            u64 isectStart = 0u;
                            u64 isectEnd = 0u;
                            for (size_t ri = 0u; ri < srcRec->writtenRanges.Size(); ++ri) {
                                const BufferValidRange* r = srcRec->writtenRanges.TryGet(ri);
                                const u64 rStart = r->offset;
                                const u64 rEnd = rStart + r->size;
                                if (rEnd <= scanCursor) {
                                    continue;
                                }
                                if (rStart >= srcEnd) {
                                    break;
                                }
                                isectStart = rStart > scanCursor ? rStart : scanCursor;
                                isectEnd = rEnd < srcEnd ? rEnd : srcEnd;
                                found = true;
                                break;
                            }
                            if (!found || isectEnd <= isectStart) {
                                break;
                            }
                            const u64 dstOff = payload->destinationOffset + (isectStart - srcStart);
                            const u64 dstLen = isectEnd - isectStart;
                            scanCursor = isectEnd;
                            RecordCommittedBufferWrite(payload->destination, dstOff, dstLen);
                        }
                    }
                    if (srcFullyValid && payload->destinationOffset == 0 && payload->size == dstRec->desc.size) {
                        dstRec->contentsInvalidated = false;
                    }
                }
            }
        } else if (rec.op == CommandOp::CopyBufferToTexture) {
            const CommandCopyBufferToTexturePayload* payload = rec.TryAs<CommandCopyBufferToTexturePayload>();
            if (payload != nullptr) {
                const BufferRecord* srcBuf = m_buffers.Find(payload->buffer, code);
                TextureRecord* dstTex = m_textures.Find(payload->texture, code);
                if (dstTex != nullptr) {
                    BufferTextureCopyLayout copyLayout{};
                    const Result<void> layoutRes = ValidateBufferTextureCopyLayout(
                            dstTex->desc, payload->mipLevel, payload->arrayLayer, payload->origin, payload->extent,
                            payload->bytesPerRow, payload->rowsPerImage, false, false, copyLayout);
                    const bool srcValid =
                            srcBuf != nullptr && !srcBuf->contentsInvalidated && layoutRes.IsOk() &&
                            (copyLayout.requiredBytes == 0u ||
                             IsBufferRangeCovered(srcBuf->writtenRanges, payload->bufferOffset,
                                                  copyLayout.requiredBytes));
                    if (srcValid) {
                        if (dstTex->desc.mipLevels == 1u && dstTex->desc.arrayLayers == 1u && payload->origin.x == 0 &&
                            payload->origin.y == 0 && payload->origin.z == 0 &&
                            payload->extent.width == dstTex->desc.extent.width &&
                            payload->extent.height == dstTex->desc.extent.height &&
                            payload->extent.depth == dstTex->desc.extent.depth) {
                            dstTex->contentsInvalidated = false;
                        }
                        RecordCommittedTextureWrite(payload->texture, payload->mipLevel, payload->arrayLayer,
                                                    TextureAspect::All, payload->origin, payload->extent);
                    } else {
                        // Do not launder uninitialized buffer bytes into valid texture subresource state.
                        EraseCommittedTextureRegion(payload->texture, payload->mipLevel, payload->arrayLayer,
                                                    TextureAspect::All, payload->origin, payload->extent);
                    }
                }
            }
        }
    }
    m_lastSubmittedValue = candidateToken.value;
    m_lastSubmittedToken = candidateToken;
    OnSubmissionPublished(candidateToken, commandBuffer);
    return candidateToken;
}

void DeviceBase::MarkPartialExecutionFailure(const CommandBuffer& commandBuffer, u32 executedCommandCount) noexcept {
    if (commandBuffer.Id() != 0 && !IsCommandBufferPartiallyExecuted(commandBuffer.Id())) {
        m_partiallyExecutedCommandIds[m_partiallyExecutedCursor % m_partiallyExecutedCommandIds.Size()] =
                commandBuffer.Id();
        ++m_partiallyExecutedCursor;
    }
    CommandStreamReader reader = commandBuffer.Reader();
    CommandRecordView rec{};
    u32 count = 0;
    while (count < executedCommandCount && reader.Next(rec)) {
        ErrorCode code = ErrorCode::Ok;
        if (rec.op == CommandOp::BeginRenderPass) {
            const CommandBeginRenderPassPayload* payload = rec.TryAs<CommandBeginRenderPassPayload>();
            if (payload != nullptr) {
                for (u32 i = 0; i < payload->colorCount; ++i) {
                    InvalidateTextureViewTarget(payload->colorAttachments[i].view);
                    InvalidateTextureViewTarget(payload->colorAttachments[i].resolveTarget);
                }
                if (payload->hasDepth != 0 && !payload->depthAttachment.depthReadOnly) {
                    InvalidateTextureViewTarget(payload->depthAttachment.view);
                }
            }
        } else if (rec.op == CommandOp::CopyBufferToBuffer) {
            const CommandCopyBufferToBufferPayload* payload = rec.TryAs<CommandCopyBufferToBufferPayload>();
            if (payload != nullptr) {
                BufferRecord* dst = m_buffers.Find(payload->destination, code);
                if (dst != nullptr) {
                    dst->contentsInvalidated = true;
                    dst->writtenRanges.Clear();
                }
            }
        } else if (rec.op == CommandOp::CopyBufferToTexture) {
            const CommandCopyBufferToTexturePayload* payload = rec.TryAs<CommandCopyBufferToTexturePayload>();
            if (payload != nullptr) {
                TextureRecord* dst = m_textures.Find(payload->texture, code);
                if (dst != nullptr) {
                    dst->contentsInvalidated = true;
                    dst->writtenRegions.Clear();
                }
            }
        }
        ++count;
    }
}

Result<SubmissionToken> DeviceBase::Submit(const CommandBuffer& commandBuffer) {
    SubmissionToken candidate{};
    const Result<void> prepared = PrepareSubmission(commandBuffer, candidate);
    if (prepared.IsErr()) {
        return Result<SubmissionToken>::Failure(prepared.GetError());
    }
    return Result<SubmissionToken>::Success(PublishSubmission(commandBuffer, candidate));
}

bool DeviceBase::IsComplete(SubmissionToken token) const noexcept {
    if (!token.IsValid() || token.epoch != m_epoch || m_lost) {
        return false;
    }
    if (token.value > m_lastSubmittedValue) {
        return false;
    }
    return token.value <= m_completedValue;
}

Result<void> DeviceBase::WaitIdle() {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    m_completedValue = m_lastSubmittedValue;
    CollectGarbage();
    return Result<void>::Success();
}

void DeviceBase::Poll() noexcept {
    if (m_initialized && !m_lost) {
        CollectGarbage();
    }
}

void DeviceBase::CollectGarbage() noexcept {
    if (!m_initialized) {
        return;
    }
    SubmissionToken completed;
    completed.value = m_completedValue;
    completed.epoch = m_epoch;
    (void)m_deferred.CollectCompleted(completed, &DeviceBase::DeferredDestroyThunk, this);
    if (m_retiringHead.IsValid()) RetryTextureRetirements();
    if (m_retiringKinds) RetryOwnedRetirements();
    (void)m_uploadRing.CollectCompleted(completed);
}

#if NOVA_RHI_ENABLE_SWAPCHAIN
Result<SwapchainImage> DeviceBase::AcquireNextImage(SwapchainHandle swapchain) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<SwapchainImage>::Failure(operational.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    SwapchainRecord* record = m_swapchains.Find(swapchain, code);
    if (record == nullptr) {
        return Result<SwapchainImage>::Failure(
                MakeError(code, "swapchain handle is stale, cross-device, or invalid"));
    }
    if (record->surface == nullptr) {
        return Result<SwapchainImage>::Failure(MakeError(ErrorCode::InvalidState, "swapchain has no surface"));
    }
    const SurfaceState state = record->surface->State();
    if (state == SurfaceState::Lost) {
        return Result<SwapchainImage>::Failure(MakeError(ErrorCode::SurfaceLost, "surface is lost"));
    }
    if (state == SurfaceState::Minimized) {
        return Result<SwapchainImage>::Failure(MakeError(ErrorCode::InvalidState, "surface is minimized"));
    }
    if (state == SurfaceState::OutOfDate) {
        return Result<SwapchainImage>::Failure(
                MakeError(ErrorCode::InvalidState, "surface is out of date; reconfigure swapchain"));
    }
    const Extent2D surfaceExtent = record->surface->Extent();
    if (surfaceExtent.width != record->extent.width || surfaceExtent.height != record->extent.height) {
        return Result<SwapchainImage>::Failure(
                MakeError(ErrorCode::InvalidState, "surface extent differs from swapchain; reconfigure swapchain"));
    }
    if (record->acquired) {
        return Result<SwapchainImage>::Failure(
                MakeError(ErrorCode::InvalidState, "swapchain already has an acquired image"));
    }
    if (record->views.Size() == 0 || record->textures.Size() != record->views.Size()) {
        return Result<SwapchainImage>::Failure(MakeError(ErrorCode::InvalidState, "swapchain image table is invalid"));
    }
    const u32 index = record->nextImage % static_cast<u32>(record->views.Size());
    record->acquired = true;
    record->acquiredIndex = index;
    SwapchainImage image;
    image.texture = *record->textures.TryGet(index);
    image.view = *record->views.TryGet(index);
    image.imageIndex = index;
    image.epoch = m_epoch;
    image.valid = true;
    return Result<SwapchainImage>::Success(image);
}

Result<void> DeviceBase::Present(SwapchainHandle swapchain, const SwapchainImage& image, SubmissionToken token) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    ErrorCode code = ErrorCode::Ok;
    SwapchainRecord* record = m_swapchains.Find(swapchain, code);
    if (record == nullptr) {
        return Result<void>::Failure(MakeError(code, "swapchain handle is stale, cross-device, or invalid"));
    }
    if (record->surface != nullptr && record->surface->State() == SurfaceState::Lost) {
        return Result<void>::Failure(MakeError(ErrorCode::SurfaceLost, "surface is lost"));
    }
    if (!image.valid || image.epoch != m_epoch || image.imageIndex >= record->views.Size() ||
        *record->views.TryGet(image.imageIndex) != image.view ||
        *record->textures.TryGet(image.imageIndex) != image.texture) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidHandle, "swapchain image is stale or invalid"));
    }
    if (!record->acquired || record->acquiredIndex != image.imageIndex) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "swapchain image was not acquired"));
    }
    if (!token.IsValid() || token.epoch != m_epoch || token.value > m_lastSubmittedValue) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidArgument, "present token is invalid or was not submitted"));
    }
    record->acquired = false;
    record->nextImage = (image.imageIndex + 1u) % static_cast<u32>(record->views.Size());
    OnSwapchainPresented(swapchain.value, image.imageIndex, token);
    return Result<void>::Success();
}

Result<void> DeviceBase::ReconfigureSwapchain(SwapchainHandle swapchain, u32 width, u32 height) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    ErrorCode code = ErrorCode::Ok;
    SwapchainRecord* record = m_swapchains.Find(swapchain, code);
    if (record == nullptr) {
        return Result<void>::Failure(MakeError(code, "swapchain handle is stale, cross-device, or invalid"));
    }
    if (record->surface != nullptr && record->surface->State() == SurfaceState::Lost) {
        return Result<void>::Failure(MakeError(ErrorCode::SurfaceLost, "surface is lost"));
    }
    if (width == 0 || height == 0) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "reconfigure extent must be nonzero"));
    }
    if (record->acquired) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "swapchain has an acquired image; present it before reconfigure"));
    }
    const auto ready = PreflightSwapchainRetirement(*record, false);
    if (ready.IsErr()) return ready;
    const Extent2D newExtent{width, height};
    const u32 imageCount = static_cast<u32>(record->textures.Size());
    Array<TextureHandle> newTextures;
    Array<TextureViewHandle> newViews;
    const Result<void> images =
            CreateSwapchainImages(newExtent, record->format, imageCount, newTextures, newViews);
    if (images.IsErr()) {
        return images;
    }
    for (size_t i = 0; i < record->views.Size(); ++i) {
        const Result<void> destroyed = DestroyTextureView(*record->views.TryGet(i));
        if (destroyed.IsErr()) {
            DiscardSwapchainImages(newTextures.AsSpan(), newViews.AsSpan());
            return destroyed;
        }
    }
    for (size_t i = 0; i < record->textures.Size(); ++i) {
        const Result<void> destroyed = DestroyTexture(*record->textures.TryGet(i));
        if (destroyed.IsErr()) {
            DiscardSwapchainImages(newTextures.AsSpan(), newViews.AsSpan());
            return destroyed;
        }
    }
    record->textures = std::move(newTextures);
    record->views = std::move(newViews);
    record->extent = newExtent;
    record->nextImage = 0;
    record->acquired = false;
    record->acquiredIndex = 0;
    return Result<void>::Success();
}
#else
Result<SwapchainImage> DeviceBase::AcquireNextImage(SwapchainHandle) {
    return Result<SwapchainImage>::Failure(MakeShippingError(ErrorCode::UnsupportedPlatform));
}

Result<void> DeviceBase::Present(SwapchainHandle, const SwapchainImage&, SubmissionToken) {
    return Result<void>::Failure(MakeShippingError(ErrorCode::UnsupportedPlatform));
}

Result<void> DeviceBase::ReconfigureSwapchain(SwapchainHandle, u32, u32) {
    return Result<void>::Failure(MakeShippingError(ErrorCode::UnsupportedPlatform));
}
#endif

} // namespace nova::rhi
