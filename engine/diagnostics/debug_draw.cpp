#include "debug_draw.hpp"

#if NOVA_DIAG_ENABLE_DEBUG_DRAW

#include <math.h>
#include <string.h>

#include "memory/capacity.hpp"

namespace nova::diag {
namespace {

template <typename T>
bool AllocateBuffer(const AllocatorContext& allocator, uint32_t count, T*& outPtr, size_t& outBytes) noexcept {
    outPtr = nullptr;
    outBytes = 0;
    if (count == 0) {
        return true;
    }
    size_t bytes = 0;
    if (!CheckByteSize(static_cast<size_t>(count), sizeof(T), bytes)) {
        return false;
    }
    void* raw = allocator.AllocateRaw(bytes, alignof(T));
    if (raw == nullptr) {
        return false;
    }
    memset(raw, 0, bytes);
    outPtr = static_cast<T*>(raw);
    outBytes = bytes;
    return true;
}

template <typename T>
void ReleaseBuffer(const AllocatorContext& allocator, T*& ptr, uint32_t count) noexcept {
    if (ptr == nullptr || count == 0) {
        ptr = nullptr;
        return;
    }
    size_t bytes = 0;
    if (allocator.IsValid() && CheckByteSize(static_cast<size_t>(count), sizeof(T), bytes)) {
        allocator.DeallocateRaw(ptr, bytes, alignof(T));
    }
    ptr = nullptr;
}

template <typename T>
void CompactExpired(T* items, uint32_t& count, float deltaSec) noexcept {
    const float dt = (isfinite(deltaSec) && deltaSec > 0.0f) ? deltaSec : 0.0f;
    uint32_t writeIdx = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (isfinite(items[i].remainingSec) && items[i].remainingSec > 0.0f) {
            const float next = items[i].remainingSec - dt;
            if (isfinite(next) && next > 0.0f) {
                items[i].remainingSec = next;
                if (writeIdx != i) {
                    items[writeIdx] = items[i];
                }
                ++writeIdx;
            }
        }
    }
    count = writeIdx;
}

float SanitizeDurationSec(float durationSec) noexcept {
    return (isfinite(durationSec) && durationSec > 0.0f) ? durationSec : 0.0f;
}

template <typename T>
void CompactWorld(T* items, uint32_t& count, uint64_t worldKey) noexcept {
    uint32_t writeIdx = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (items[i].worldKey != worldKey) {
            if (writeIdx != i) {
                items[writeIdx] = items[i];
            }
            ++writeIdx;
        }
    }
    count = writeIdx;
}

} // namespace

ErrorCode DebugDrawCollector::Initialize(AllocatorContext allocator, const DebugDrawBudget& budget,
                                         MemoryTagRegistry* memoryRegistry) noexcept {
    if (m_initialized) {
        Shutdown();
    }
    if (!allocator.IsValid()) {
        return ErrorCode::InvalidArgument;
    }

    size_t bLines2D = 0;
    size_t bRects2D = 0;
    size_t bCircles2D = 0;
    size_t bMarkers2D = 0;

    if (!AllocateBuffer(allocator, budget.maxLines2D, m_lines2D, bLines2D) ||
        !AllocateBuffer(allocator, budget.maxRects2D, m_rects2D, bRects2D) ||
        !AllocateBuffer(allocator, budget.maxCircles2D, m_circles2D, bCircles2D) ||
        !AllocateBuffer(allocator, budget.maxMarkers2D, m_markers2D, bMarkers2D)) {
        m_allocator = allocator;
        m_budget = budget;
        Shutdown();
        return ErrorCode::OutOfMemory;
    }

    m_allocator = allocator;
    m_memoryRegistry = memoryRegistry;
    m_budget = budget;
    m_allocatedBytes = static_cast<uint64_t>(bLines2D) + bRects2D + bCircles2D + bMarkers2D;
    if (m_memoryRegistry != nullptr && m_allocatedBytes > 0) {
        const ErrorCode ec = m_memoryRegistry->RecordAlloc(MemoryTag::Diagnostics, m_allocatedBytes);
        if (ec != ErrorCode::Ok) {
            m_memoryRegistry = nullptr;
            Shutdown();
            return ec;
        }
    }
    m_initialized = true;
    m_enabled = true;
    m_inFrame = false;
    m_frameId = 0;
    ClearAll();
    m_totalDroppedPrimitives = 0;
    m_totalBudgetExceededEvents = 0;
    return ErrorCode::Ok;
}

void DebugDrawCollector::Shutdown() noexcept {
    if (m_memoryRegistry != nullptr && m_allocatedBytes > 0) {
        (void)m_memoryRegistry->RecordFree(MemoryTag::Diagnostics, m_allocatedBytes);
    }
    ReleaseBuffer(m_allocator, m_lines2D, m_budget.maxLines2D);
    ReleaseBuffer(m_allocator, m_rects2D, m_budget.maxRects2D);
    ReleaseBuffer(m_allocator, m_circles2D, m_budget.maxCircles2D);
    ReleaseBuffer(m_allocator, m_markers2D, m_budget.maxMarkers2D);
    m_lines2DCount = 0;
    m_rects2DCount = 0;
    m_circles2DCount = 0;
    m_markers2DCount = 0;
    m_frameDroppedPrimitives = 0;
    m_frameBudgetExceeded = false;
    m_allocatedBytes = 0;
    m_memoryRegistry = nullptr;
    m_initialized = false;
    m_inFrame = false;
}

void DebugDrawCollector::BeginFrame(uint64_t frameId, float deltaSec) noexcept {
    if (!m_initialized) {
        return;
    }
    m_frameId = frameId;
    m_inFrame = true;
    m_frameDroppedPrimitives = 0;
    m_frameBudgetExceeded = false;

    CompactExpired(m_lines2D, m_lines2DCount, deltaSec);
    CompactExpired(m_rects2D, m_rects2DCount, deltaSec);
    CompactExpired(m_circles2D, m_circles2DCount, deltaSec);
    CompactExpired(m_markers2D, m_markers2DCount, deltaSec);
}

void DebugDrawCollector::EndFrame() noexcept {
    if (!m_initialized) {
        return;
    }
    m_inFrame = false;
}

void DebugDrawCollector::ClearWorld(uint64_t worldKey) noexcept {
    if (!m_initialized) {
        return;
    }
    CompactWorld(m_lines2D, m_lines2DCount, worldKey);
    CompactWorld(m_rects2D, m_rects2DCount, worldKey);
    CompactWorld(m_circles2D, m_circles2DCount, worldKey);
    CompactWorld(m_markers2D, m_markers2DCount, worldKey);
}

void DebugDrawCollector::ClearAll() noexcept {
    m_lines2DCount = 0;
    m_rects2DCount = 0;
    m_circles2DCount = 0;
    m_markers2DCount = 0;
    m_frameDroppedPrimitives = 0;
    m_frameBudgetExceeded = false;
}

DebugDraw2D DebugDrawCollector::Draw2D() noexcept { return DebugDraw2D(this); }

void DebugDrawCollector::RecordDrop() noexcept {
    ++m_frameDroppedPrimitives;
    ++m_totalDroppedPrimitives;
    if (!m_frameBudgetExceeded) {
        m_frameBudgetExceeded = true;
        ++m_totalBudgetExceededEvents;
    }
}

bool DebugDrawCollector::PushLine2D(const DebugLine2D& line) noexcept {
    if (!m_initialized || !m_enabled) {
        return false;
    }
    if (m_lines2DCount >= m_budget.maxLines2D) {
        RecordDrop();
        return false;
    }
    m_lines2D[m_lines2DCount++] = line;
    return true;
}

bool DebugDrawCollector::PushRect2D(const DebugRect2D& rect) noexcept {
    if (!m_initialized || !m_enabled) {
        return false;
    }
    if (m_rects2DCount >= m_budget.maxRects2D) {
        RecordDrop();
        return false;
    }
    m_rects2D[m_rects2DCount++] = rect;
    return true;
}

bool DebugDrawCollector::PushCircle2D(const DebugCircle2D& circle) noexcept {
    if (!m_initialized || !m_enabled) {
        return false;
    }
    if (m_circles2DCount >= m_budget.maxCircles2D) {
        RecordDrop();
        return false;
    }
    m_circles2D[m_circles2DCount++] = circle;
    return true;
}

bool DebugDrawCollector::PushMarker2D(const DebugMarker2D& marker) noexcept {
    if (!m_initialized || !m_enabled) {
        return false;
    }
    if (m_markers2DCount >= m_budget.maxMarkers2D) {
        RecordDrop();
        return false;
    }
    m_markers2D[m_markers2DCount++] = marker;
    return true;
}

DebugDrawFrameStats DebugDrawCollector::Stats() const noexcept {
    DebugDrawFrameStats s{};
    s.frameId = m_frameId;
    s.lines2DCount = m_lines2DCount;
    s.rects2DCount = m_rects2DCount;
    s.circles2DCount = m_circles2DCount;
    s.markers2DCount = m_markers2DCount;
    s.frameDroppedPrimitives = m_frameDroppedPrimitives;
    s.totalDroppedPrimitives = m_totalDroppedPrimitives;
    s.totalBudgetExceededEvents = m_totalBudgetExceededEvents;
    s.budgetExceeded = m_frameBudgetExceeded;
    s.allocatedBudgetBytes = m_allocatedBytes;
    return s;
}

bool DebugDraw2D::Line(Vec2 a, Vec2 b, ColorRGBA8 color, DebugDrawSpace space, uint64_t worldKey, uint32_t layer,
                       float durationSec) noexcept {
    if (m_collector == nullptr) {
        return false;
    }
    DebugLine2D item{};
    item.a = a;
    item.b = b;
    item.color = color;
    item.space = space;
    item.layer = layer;
    item.worldKey = worldKey;
    item.remainingSec = SanitizeDurationSec(durationSec);
    return m_collector->PushLine2D(item);
}

bool DebugDraw2D::Rect(Rect2 rect, ColorRGBA8 color, bool filled, DebugDrawSpace space, uint64_t worldKey,
                       uint32_t layer, float durationSec) noexcept {
    if (m_collector == nullptr) {
        return false;
    }
    DebugRect2D item{};
    item.rect = rect;
    item.color = color;
    item.space = space;
    item.layer = layer;
    item.worldKey = worldKey;
    item.filled = filled;
    item.remainingSec = SanitizeDurationSec(durationSec);
    return m_collector->PushRect2D(item);
}

bool DebugDraw2D::Circle(Vec2 center, float radius, ColorRGBA8 color, uint32_t segments, DebugDrawSpace space,
                         uint64_t worldKey, uint32_t layer, float durationSec) noexcept {
    if (m_collector == nullptr || !isfinite(radius) || radius < 0.0f) {
        return false;
    }
    DebugCircle2D item{};
    item.center = center;
    item.radius = radius;
    item.segments = segments < 3 ? 3 : segments;
    item.color = color;
    item.space = space;
    item.layer = layer;
    item.worldKey = worldKey;
    item.remainingSec = SanitizeDurationSec(durationSec);
    return m_collector->PushCircle2D(item);
}

bool DebugDraw2D::WireframeMarker(Vec2 center, float halfExtent, ColorRGBA8 color, DebugDrawSpace space,
                                  uint64_t worldKey, uint32_t layer, float durationSec) noexcept {
    if (m_collector == nullptr || !isfinite(halfExtent) || halfExtent < 0.0f) {
        return false;
    }
    DebugMarker2D item{};
    item.center = center;
    item.halfExtent = halfExtent;
    item.color = color;
    item.space = space;
    item.layer = layer;
    item.worldKey = worldKey;
    item.remainingSec = SanitizeDurationSec(durationSec);
    return m_collector->PushMarker2D(item);
}

bool DebugDraw2D::Polyline(Span<const Vec2> points, ColorRGBA8 color, bool closed, DebugDrawSpace space,
                           uint64_t worldKey, uint32_t layer, float durationSec) noexcept {
    if (m_collector == nullptr || points.Data() == nullptr || points.Size() < 2) {
        return false;
    }
    bool allOk = true;
    for (size_t i = 0; i + 1 < points.Size(); ++i) {
        if (!Line(points[i], points[i + 1], color, space, worldKey, layer, durationSec)) {
            allOk = false;
        }
    }
    if (closed && points.Size() >= 3) {
        if (!Line(points[points.Size() - 1], points[0], color, space, worldKey, layer, durationSec)) {
            allOk = false;
        }
    }
    return allOk;
}

bool DebugDraw2D::Grid(Rect2 bounds, float cellSize, ColorRGBA8 color, DebugDrawSpace space, uint64_t worldKey,
                       uint32_t layer, float durationSec) noexcept {
    if (m_collector == nullptr || bounds.IsEmpty() || !isfinite(cellSize) || !(cellSize > 0.0f) ||
        !isfinite(bounds.position.x) || !isfinite(bounds.position.y) || !isfinite(bounds.size.x) ||
        !isfinite(bounds.size.y)) {
        return false;
    }
    bool allOk = true;
    const Vec2 end = bounds.End();
    const uint32_t maxSteps = 4096;
    uint32_t steps = 0;
    for (float x = bounds.position.x; x <= end.x + 1e-4f && steps < maxSteps; x += cellSize, ++steps) {
        if (!Line(Vec2(x, bounds.position.y), Vec2(x, end.y), color, space, worldKey, layer, durationSec)) {
            allOk = false;
        }
    }
    steps = 0;
    for (float y = bounds.position.y; y <= end.y + 1e-4f && steps < maxSteps; y += cellSize, ++steps) {
        if (!Line(Vec2(bounds.position.x, y), Vec2(end.x, y), color, space, worldKey, layer, durationSec)) {
            allOk = false;
        }
    }
    return allOk;
}

} // namespace nova::diag

#endif // NOVA_DIAG_ENABLE_DEBUG_DRAW
