#include <nova/trace.hpp>

#include <float.h>

namespace nova::trace {
namespace {
bool Fits(const graphics::Rect& rect, const Frame& frame) noexcept {
    return rect.width && rect.height && rect.x < frame.width && rect.y < frame.height &&
           rect.width <= frame.width - rect.x && rect.height <= frame.height - rect.y;
}

bool Finite(float value) noexcept {
    return value >= -FLT_MAX && value <= FLT_MAX;
}

bool Valid(const world::Matrix& m) noexcept {
    return Finite(m.m00) && Finite(m.m01) && Finite(m.m02) && Finite(m.m10) && Finite(m.m11) && Finite(m.m12);
}

struct Box {
    uint32_t left;
    uint32_t top;
    uint32_t right;
    uint32_t bottom;
};

// Keep rounding errors in increasing magnitude (TwoSum). A single rounded sum can lose the
// entire query width when a large mirrored edge cancels a translation, e.g. x = 2^60 * (1-u).
template <uint32_t N> bool Positive(double (&terms)[N]) noexcept {
    uint32_t count = 0;
    for (double value : terms) {
        uint32_t kept = 0;
        for (uint32_t i = 0; i < count; ++i) {
            const double other = terms[i];
            const double sum = value + other;
            const double rounded = sum - value;
            const double error = (value - (sum - rounded)) + (other - rounded);
            if (error != 0) {
                terms[kept++] = error;
            }
            value = sum;
        }
        if (value != 0) {
            terms[kept++] = value;
        }
        count = kept;
    }
    return count && terms[count - 1] > 0;
}

// Test max(dot(box, axis)) > min(dot(quad, axis)). Only the signs of the projected edges
// select the minimizing corner. Splitting the integer coordinates keeps every product exact in double.
bool PastEdge(const Box& box, const world::Matrix& m, double x, double y) noexcept {
    const uint32_t px = x < 0 ? box.left : box.right;
    const uint32_t py = y < 0 ? box.top : box.bottom;
    const bool u = x * m.m00 + y * m.m10 < 0;
    const bool v = x * m.m01 + y * m.m11 < 0;
    double terms[]{
        x * (px & 0xffffu), x * (px & 0xffff0000u), y * (py & 0xffffu), y * (py & 0xffff0000u), -x * m.m02,
        -y * m.m12,         u ? -x * m.m00 : 0,     u ? -y * m.m10 : 0, v ? -x * m.m01 : 0,     v ? -y * m.m11 : 0};
    return Positive(terms);
}

bool Overlap(const Box& box, const world::Matrix& m, double x, double y) noexcept {
    return PastEdge(box, m, x, y) && PastEdge(box, m, -x, -y);
}

bool Intersects(const graphics::Rect& area, const Record& row) noexcept {
    // Clip first, in original target coordinates. The frozen transform uses the scissor's local origin.
    const graphics::Rect& clip = row.clip;
    const uint32_t left = area.x > clip.x ? area.x : clip.x;
    const uint32_t top = area.y > clip.y ? area.y : clip.y;
    const uint32_t right = area.x + area.width < clip.x + clip.width ? area.x + area.width : clip.x + clip.width;
    const uint32_t bottom = area.y + area.height < clip.y + clip.height ? area.y + area.height : clip.y + clip.height;
    if (left >= right || top >= bottom) {
        return false;
    }

    const world::Matrix& m = row.transform;
    const double determinant = static_cast<double>(m.m00) * m.m11 - static_cast<double>(m.m01) * m.m10;
    const Box box{left - clip.x, top - clip.y, right - clip.x, bottom - clip.y};
    // Strict overlap on all four separating axes excludes edge-only contact.
    return determinant != 0 && Overlap(box, m, 1, 0) && Overlap(box, m, 0, 1) && Overlap(box, m, m.m11, -m.m01) &&
           Overlap(box, m, -m.m10, m.m00);
}
} // namespace

Status Query(const View& view, const Region& region, Page& page) noexcept {
    page = {};
    const Frame& frame = view.frame;
    if (!Fits(region.area, frame) || region.first > frame.records || !region.limit || region.limit > kMaxPage ||
        (frame.records && !view.rows)) {
        return Status::Invalid;
    }

    Page result{};
    result.next = region.first;
    while (result.next < frame.records && result.count < region.limit) {
        const uint32_t index = result.next++;
        const Record& row = view.rows[index];
        if (!Fits(row.clip, frame) || !Valid(row.transform)) {
            return Status::Invalid;
        }
        // Preserve submission order and every overlapping layer, including transparent or occluded draws.
        if (Intersects(region.area, row)) {
            result.indices[result.count++] = index;
        }
    }
    result.truncated = result.next < frame.records;
    page = result;
    return Status::Ok;
}
} // namespace nova::trace
