#include "debug_draw.hpp"

#if NOVA_DIAG_ENABLE_DEBUG_DRAW

#include <limits>
#include <math.h>
#include <string.h>

#include "memory/capacity.hpp"

namespace nova::diag {
namespace {

inline void SaturatingIncU64(uint64_t& counter) noexcept {
    if (counter < UINT64_MAX) {
        ++counter;
    }
}

[[nodiscard]] inline bool CheckedAddU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (a > UINT64_MAX - b) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] inline bool IsFiniteCenterAndExtent(Vec2 center, float extent) noexcept {
    return center.IsFinite() && IsFiniteFloat(extent) && extent >= 0.0f && IsFiniteFloat(center.x + extent) &&
           IsFiniteFloat(center.x - extent) && IsFiniteFloat(center.y + extent) && IsFiniteFloat(center.y - extent);
}

[[nodiscard]] inline bool IsFiniteNonNegativeRect(Rect2 rect) noexcept {
    const Vec2 end = rect.End();
    return rect.position.IsFinite() && rect.size.IsFinite() && rect.size.x >= 0.0f && rect.size.y >= 0.0f &&
           rect.IsFinite() && end.IsFinite();
}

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
    if (items == nullptr) {
        count = 0u;
        return;
    }
    const float dt = (IsFiniteFloat(deltaSec) && deltaSec > 0.0f) ? deltaSec : 0.0f;
    uint32_t writeIdx = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (IsFiniteFloat(items[i].remainingSec) && items[i].remainingSec > 0.0f) {
            const float next = items[i].remainingSec - dt;
            if (IsFiniteFloat(next) && next > 0.0f) {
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
    return (IsFiniteFloat(durationSec) && durationSec > 0.0f) ? durationSec : 0.0f;
}

template <typename T>
void CompactWorld(T* items, uint32_t& count, uint64_t worldKey) noexcept {
    if (items == nullptr) {
        count = 0u;
        return;
    }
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

    uint64_t totalBytes = 0u;
    if (!CheckedAddU64(static_cast<uint64_t>(bLines2D), static_cast<uint64_t>(bRects2D), totalBytes) ||
        !CheckedAddU64(totalBytes, static_cast<uint64_t>(bCircles2D), totalBytes) ||
        !CheckedAddU64(totalBytes, static_cast<uint64_t>(bMarkers2D), totalBytes)) {
        m_allocator = allocator;
        m_budget = budget;
        Shutdown();
        return ErrorCode::Overflow;
    }

    m_allocator = allocator;
    m_memoryRegistry = memoryRegistry;
    m_budget = budget;
    m_allocatedBytes = totalBytes;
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
    m_budget = DebugDrawBudget{};
    m_lines2DCount = 0;
    m_rects2DCount = 0;
    m_circles2DCount = 0;
    m_markers2DCount = 0;
    m_frameDroppedPrimitives = 0;
    m_frameBudgetExceeded = false;
    m_allocatedBytes = 0;
    m_allocator = AllocatorContext{};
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
    SaturatingIncU64(m_frameDroppedPrimitives);
    SaturatingIncU64(m_totalDroppedPrimitives);
    if (!m_frameBudgetExceeded) {
        m_frameBudgetExceeded = true;
        SaturatingIncU64(m_totalBudgetExceededEvents);
    }
}

bool DebugDrawCollector::PushLine2D(const DebugLine2D& line) noexcept {
    if (!m_initialized || !m_enabled) {
        return false;
    }
    if (!IsValidDebugDrawSpace(line.space) || !line.a.IsFinite() || !line.b.IsFinite()) {
        return false;
    }
    if (m_lines2DCount >= m_budget.maxLines2D) {
        RecordDrop();
        return false;
    }
    DebugLine2D sanitized = line;
    sanitized.remainingSec = SanitizeDurationSec(line.remainingSec);
    m_lines2D[m_lines2DCount++] = sanitized;
    return true;
}

bool DebugDrawCollector::PushRect2D(const DebugRect2D& rect) noexcept {
    if (!m_initialized || !m_enabled) {
        return false;
    }
    if (!IsValidDebugDrawSpace(rect.space) || !IsFiniteNonNegativeRect(rect.rect)) {
        return false;
    }
    if (m_rects2DCount >= m_budget.maxRects2D) {
        RecordDrop();
        return false;
    }
    DebugRect2D sanitized = rect;
    sanitized.remainingSec = SanitizeDurationSec(rect.remainingSec);
    m_rects2D[m_rects2DCount++] = sanitized;
    return true;
}

bool DebugDrawCollector::PushCircle2D(const DebugCircle2D& circle) noexcept {
    if (!m_initialized || !m_enabled) {
        return false;
    }
    if (!IsValidDebugDrawSpace(circle.space) || !IsFiniteCenterAndExtent(circle.center, circle.radius)) {
        return false;
    }
    if (m_circles2DCount >= m_budget.maxCircles2D) {
        RecordDrop();
        return false;
    }
    DebugCircle2D sanitized = circle;
    sanitized.segments = sanitized.segments < 3u ? 3u : sanitized.segments;
    sanitized.remainingSec = SanitizeDurationSec(circle.remainingSec);
    m_circles2D[m_circles2DCount++] = sanitized;
    return true;
}

bool DebugDrawCollector::PushMarker2D(const DebugMarker2D& marker) noexcept {
    if (!m_initialized || !m_enabled) {
        return false;
    }
    if (!IsValidDebugDrawSpace(marker.space) || !IsFiniteCenterAndExtent(marker.center, marker.halfExtent)) {
        return false;
    }
    if (m_markers2DCount >= m_budget.maxMarkers2D) {
        RecordDrop();
        return false;
    }
    DebugMarker2D sanitized = marker;
    sanitized.remainingSec = SanitizeDurationSec(marker.remainingSec);
    m_markers2D[m_markers2DCount++] = sanitized;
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
    if (m_collector == nullptr || !IsValidDebugDrawSpace(space) || !a.IsFinite() || !b.IsFinite()) {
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
    if (m_collector == nullptr || !IsValidDebugDrawSpace(space) || !IsFiniteNonNegativeRect(rect)) {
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
    if (m_collector == nullptr || !IsValidDebugDrawSpace(space) || !IsFiniteCenterAndExtent(center, radius)) {
        return false;
    }
    DebugCircle2D item{};
    item.center = center;
    item.radius = radius;
    item.segments = segments < 3u ? 3u : segments;
    item.color = color;
    item.space = space;
    item.layer = layer;
    item.worldKey = worldKey;
    item.remainingSec = SanitizeDurationSec(durationSec);
    return m_collector->PushCircle2D(item);
}

bool DebugDraw2D::WireframeMarker(Vec2 center, float halfExtent, ColorRGBA8 color, DebugDrawSpace space,
                                  uint64_t worldKey, uint32_t layer, float durationSec) noexcept {
    if (m_collector == nullptr || !IsValidDebugDrawSpace(space) || !IsFiniteCenterAndExtent(center, halfExtent)) {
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
    if (m_collector == nullptr || !m_collector->IsInitialized() || !m_collector->IsEnabled() ||
        !IsValidDebugDrawSpace(space) || points.Data() == nullptr || points.Size() < 2u) {
        return false;
    }
    for (size_t i = 0u; i < points.Size(); ++i) {
        if (!points[i].IsFinite()) {
            return false;
        }
    }
    bool allOk = true;
    for (size_t i = 0u; i + 1u < points.Size(); ++i) {
        if (!Line(points[i], points[i + 1u], color, space, worldKey, layer, durationSec)) {
            allOk = false;
        }
    }
    if (closed && points.Size() >= 3u) {
        if (!Line(points[points.Size() - 1u], points[0], color, space, worldKey, layer, durationSec)) {
            allOk = false;
        }
    }
    return allOk;
}

bool DebugDraw2D::Grid(Rect2 bounds, float cellSize, ColorRGBA8 color, DebugDrawSpace space, uint64_t worldKey,
                       uint32_t layer, float durationSec) noexcept {
    if (m_collector == nullptr || !m_collector->IsInitialized() || !m_collector->IsEnabled() ||
        !IsValidDebugDrawSpace(space) || bounds.IsEmpty() || !IsFiniteNonNegativeRect(bounds) ||
        !IsFiniteFloat(cellSize) || !(cellSize > 0.0f)) {
        return false;
    }
    const Vec2 end = bounds.End();
    if (!end.IsFinite()) {
        return false;
    }
    const double startX = static_cast<double>(bounds.position.x);
    const double startY = static_cast<double>(bounds.position.y);
    const double endX = static_cast<double>(end.x);
    const double endY = static_cast<double>(end.y);
    const double step = static_cast<double>(cellSize);
    const double eps = 1e-4;
    const double maxFloat = static_cast<double>(std::numeric_limits<float>::max());
    if (!isfinite(step) || !(step > 0.0) || !(startX + step > startX) || !(startY + step > startY)) {
        return false;
    }

    bool allOk = true;
    const uint32_t maxSteps = 4096u;

    double prevXD = startX;
    for (uint32_t steps = 0u; steps < maxSteps; ++steps) {
        const double xD = startX + static_cast<double>(steps) * step;
        if (!isfinite(xD) || !(xD <= endX + eps)) {
            break;
        }
        if (steps > 0u && !(xD > prevXD)) {
            allOk = false;
            break;
        }
        prevXD = xD;
        if (xD < -maxFloat || xD > maxFloat) {
            allOk = false;
            break;
        }
        const float x = static_cast<float>(xD);
        if (!IsFiniteFloat(x)) {
            allOk = false;
            break;
        }
        if (!Line(Vec2(x, bounds.position.y), Vec2(x, end.y), color, space, worldKey, layer, durationSec)) {
            allOk = false;
        }
    }

    double prevYD = startY;
    for (uint32_t steps = 0u; steps < maxSteps; ++steps) {
        const double yD = startY + static_cast<double>(steps) * step;
        if (!isfinite(yD) || !(yD <= endY + eps)) {
            break;
        }
        if (steps > 0u && !(yD > prevYD)) {
            allOk = false;
            break;
        }
        prevYD = yD;
        if (yD < -maxFloat || yD > maxFloat) {
            allOk = false;
            break;
        }
        const float y = static_cast<float>(yD);
        if (!IsFiniteFloat(y)) {
            allOk = false;
            break;
        }
        if (!Line(Vec2(bounds.position.x, y), Vec2(end.x, y), color, space, worldKey, layer, durationSec)) {
            allOk = false;
        }
    }
    return allOk;
}

} // namespace nova::diag

#endif // NOVA_DIAG_ENABLE_DEBUG_DRAW
