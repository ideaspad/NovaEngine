#include "device/rhi_types.hpp"

#include <string.h>

#include "memory/capacity.hpp"

namespace nova::rhi {

const char* FeatureName(Feature feature) noexcept {
    switch (feature) {
        case Feature::None: return "None";
        case Feature::Compute: return "Compute";
        case Feature::StorageBuffer: return "StorageBuffer";
        case Feature::StorageTexture: return "StorageTexture";
        case Feature::PushConstants: return "PushConstants";
        case Feature::BaseVertexFirstInst: return "BaseVertexFirstInst";
        case Feature::TimestampQuery: return "TimestampQuery";
        case Feature::OcclusionQuery: return "OcclusionQuery";
        case Feature::PipelineStatistics: return "PipelineStatistics";
        case Feature::TextureCompressionBC: return "TextureCompressionBC";
        case Feature::TextureCompressionETC2: return "TextureCompressionETC2";
        case Feature::TextureCompressionASTC: return "TextureCompressionASTC";
        case Feature::ShaderFloat16: return "ShaderFloat16";
        case Feature::Bindless: return "Bindless";
        case Feature::MultiDrawIndirect: return "MultiDrawIndirect";
        case Feature::IndirectDrawCount: return "IndirectDrawCount";
        case Feature::AsyncCompute: return "AsyncCompute";
        case Feature::DedicatedTransferQueue: return "DedicatedTransferQueue";
        case Feature::ResourceAliasing: return "ResourceAliasing";
        case Feature::Subgroup: return "Subgroup";
        case Feature::MeshShader: return "MeshShader";
        case Feature::RayTracing: return "RayTracing";
        case Feature::RayQuery: return "RayQuery";
        case Feature::VariableRateShading: return "VariableRateShading";
    }
    return "Unknown";
}

u32 AppendFeatureNames(Feature set, const char** outNames, u32 capacity) noexcept {
    if (outNames == nullptr) {
        return 0;
    }
    u32 count = 0;
    const u64 bits = static_cast<u64>(set);
    for (u32 bit = 0; bit < 23; ++bit) {
        const u64 mask = UINT64_C(1) << bit;
        if ((bits & mask) != 0 && count < capacity) {
            outNames[count++] = FeatureName(static_cast<Feature>(mask));
        }
    }
    return count;
}

AnalyticDualStreamCheckResult CheckAnalyticDualStreamCapabilities(const GraphicsCapabilityReport& report,
                                                                  const AnalyticDualStreamRequirement& req) noexcept {
    AnalyticDualStreamCheckResult result{};
    u32 missing = 0;
    if (report.textureStages.maxVertexTextureUnits < req.minVertexTextureUnits) {
        missing |= kMissingVertexTextureUnits;
    }
    if (report.textureStages.maxFragmentTextureUnits < req.minFragmentTextureUnits) {
        missing |= kMissingFragmentTextureUnits;
    }
    if (report.textureStages.maxCombinedTextureUnits < req.minCombinedTextureUnits) {
        missing |= kMissingCombinedTextureUnits;
    }
    if (report.vertexInput.maxVertexBuffers < req.minVertexBuffers) {
        missing |= kMissingVertexBuffers;
    }
    if (report.vertexInput.maxVertexAttributes < req.minVertexAttributes) {
        missing |= kMissingVertexAttributes;
    }
    if (report.vertexInput.maxVertexBufferStride < req.minVertexBufferStride) {
        missing |= kMissingVertexBufferStride;
    }
    if (!report.vertexInput.supportsVertexBufferOffset ||
        report.vertexInput.maxVertexBufferOffset < req.minVertexBufferOffset) {
        missing |= kMissingVertexBufferOffset;
    }
    if (req.requireIntegerVertexAttributes && !report.vertexInput.supportsIntegerAttributes) {
        missing |= kMissingIntegerVertexAttributes;
    }
    if (req.requireInstancedStepRate && !report.vertexInput.supportsInstancedStepRate) {
        missing |= kMissingInstancedStepRate;
    }
    if (req.requireR32FloatSampleable && !report.formats.r32Float) {
        missing |= kMissingR32FloatSampleable;
    }
    if (req.requireRgba8Sampleable && !report.formats.rgba8Unorm) {
        missing |= kMissingRgba8Sampleable;
    }
    result.missingMask = missing;
    result.supported = (missing == 0u);
    return result;
}

bool IsRectCoveredByUnion2D(Span<const Rect2U> regions, Rect2U target) noexcept {
    if (target.x0 >= target.x1 || target.y0 >= target.y1 || regions.Size() == 0u || regions.Data() == nullptr) {
        return false;
    }
    // Fast path: a single region completely covers target.
    for (size_t i = 0; i < regions.Size(); ++i) {
        const Rect2U& r = regions[i];
        if (r.x0 <= target.x0 && r.y0 <= target.y0 && r.x1 >= target.x1 && r.y1 >= target.y1) {
            return true;
        }
    }

    // Collect clipped Y boundaries (up to 128 unique Y coords on stack).
    constexpr size_t kMaxCoords = 128u;
    u32 ys[kMaxCoords]{};
    size_t yCount = 0;
    auto pushY = [&](u32 y) noexcept -> bool {
        for (size_t k = 0; k < yCount; ++k) {
            if (ys[k] == y) {
                return true;
            }
        }
        if (yCount >= kMaxCoords) {
            return false;
        }
        size_t pos = yCount++;
        while (pos > 0u && ys[pos - 1u] > y) {
            ys[pos] = ys[pos - 1u];
            --pos;
        }
        ys[pos] = y;
        return true;
    };

    if (!pushY(target.y0) || !pushY(target.y1)) {
        return false;
    }
    for (size_t i = 0; i < regions.Size(); ++i) {
        const Rect2U& r = regions[i];
        if (r.x0 >= r.x1 || r.y0 >= r.y1 || r.x1 <= target.x0 || r.x0 >= target.x1 || r.y1 <= target.y0 ||
            r.y0 >= target.y1) {
            continue;
        }
        if (!pushY(r.y0 < target.y0 ? target.y0 : r.y0) || !pushY(r.y1 > target.y1 ? target.y1 : r.y1)) {
            return false;
        }
    }

    for (size_t s = 0; s + 1u < yCount; ++s) {
        const u32 yA = ys[s];
        const u32 yB = ys[s + 1u];
        u32 coveredX = target.x0;
        bool advanced = true;
        while (coveredX < target.x1 && advanced) {
            advanced = false;
            for (size_t i = 0; i < regions.Size(); ++i) {
                const Rect2U& r = regions[i];
                if (r.y0 <= yA && r.y1 >= yB && r.x0 <= coveredX && r.x1 > coveredX) {
                    coveredX = r.x1 > target.x1 ? target.x1 : r.x1;
                    advanced = true;
                }
            }
        }
        if (coveredX < target.x1) {
            return false;
        }
    }
    return true;
}

Error MakeRhiShippingError(ErrorCode code, u32 position) noexcept {
    return Error{code, StringView(), StringView(), position};
}

namespace detail {

void RawPodVec::Reset(size_t elemSize, size_t alignment) noexcept {
    if (m_data != nullptr) {
        size_t bytes = 0;
        if (m_allocator.IsValid() && CheckByteSize(m_capacity, elemSize, bytes)) {
            (void)m_allocator.DeallocateRaw(m_data, bytes, alignment);
        }
    }
    m_data = nullptr;
    m_size = 0;
    m_capacity = 0;
}

bool RawPodVec::Reserve(size_t newCapacity, size_t elemSize, size_t alignment) noexcept {
    if (newCapacity <= m_capacity) {
        return true;
    }
    if (elemSize == 0u || newCapacity > UINT32_MAX || !m_allocator.IsValid()) {
        return false;
    }
    size_t newBytes = 0;
    if (!CheckByteSize(newCapacity, elemSize, newBytes)) {
        return false;
    }
    void* raw = m_allocator.AllocateRaw(newBytes, alignment);
    if (raw == nullptr) {
        return false;
    }
    if (m_size != 0u && m_data != nullptr) {
        memcpy(raw, m_data, m_size * elemSize);
    }
    if (m_data != nullptr) {
        size_t oldBytes = 0;
        if (CheckByteSize(m_capacity, elemSize, oldBytes)) {
            (void)m_allocator.DeallocateRaw(m_data, oldBytes, alignment);
        }
    }
    m_data = raw;
    m_capacity = newCapacity;
    return true;
}

bool RawPodVec::TryPushBack(const void* elem, size_t elemSize) noexcept {
    if (elemSize == 0u || m_size >= m_capacity || m_data == nullptr || elem == nullptr) {
        return false;
    }
    memcpy(static_cast<u8*>(m_data) + m_size * elemSize, elem, elemSize);
    ++m_size;
    return true;
}

bool RawPodVec::AssignCopy(const void* source, size_t count, size_t elemSize, size_t alignment) noexcept {
    if (count == 0u) {
        m_size = 0;
        return true;
    }
    if (source == nullptr || elemSize == 0u) {
        return false;
    }
    if (count > m_capacity) {
        if (count > UINT32_MAX || !m_allocator.IsValid()) {
            return false;
        }
        size_t targetCap = count;
        if (m_capacity > 0u) {
            targetCap = m_capacity;
            while (targetCap < count) {
                if (targetCap > (static_cast<size_t>(UINT32_MAX) / 2u)) {
                    targetCap = count;
                    break;
                }
                targetCap *= 2u;
            }
        }
        size_t allocBytes = 0;
        void* raw = nullptr;
        if (CheckByteSize(targetCap, elemSize, allocBytes)) {
            raw = m_allocator.AllocateRaw(allocBytes, alignment);
        }
        if (raw == nullptr && targetCap != count) {
            targetCap = count;
            if (CheckByteSize(targetCap, elemSize, allocBytes)) {
                raw = m_allocator.AllocateRaw(allocBytes, alignment);
            }
        }
        if (raw == nullptr) {
            return false;
        }
        size_t copyBytes = 0;
        if (!CheckByteSize(count, elemSize, copyBytes)) {
            (void)m_allocator.DeallocateRaw(raw, allocBytes, alignment);
            return false;
        }
        memcpy(raw, source, copyBytes);
        if (m_data != nullptr) {
            size_t oldBytes = 0;
            if (CheckByteSize(m_capacity, elemSize, oldBytes)) {
                (void)m_allocator.DeallocateRaw(m_data, oldBytes, alignment);
            }
        }
        m_data = raw;
        m_capacity = targetCap;
        m_size = count;
        return true;
    }
    size_t copyBytes = 0;
    if (!CheckByteSize(count, elemSize, copyBytes)) {
        return false;
    }
    memmove(m_data, source, copyBytes);
    m_size = count;
    return true;
}

void RawPodVec::MoveFrom(RawPodVec& other, size_t elemSize, size_t alignment) noexcept {
    if (this == &other) {
        return;
    }
    Reset(elemSize, alignment);
    m_allocator = other.m_allocator;
    m_data = other.m_data;
    m_size = other.m_size;
    m_capacity = other.m_capacity;
    other.m_data = nullptr;
    other.m_size = 0;
    other.m_capacity = 0;
}

} // namespace detail

} // namespace nova::rhi
