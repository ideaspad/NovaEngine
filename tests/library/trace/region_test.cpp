// TEST-010-12, V07. A CPU-only consumer of the frozen trace view.
#include <math.h>
#include <nova/trace.hpp>
#include <stdio.h>

namespace {
namespace t = nova::trace;
using nova::Status;
using nova::graphics::Rect;
using nova::world::Matrix;

#define CHECK(...)                                                                                                     \
    do {                                                                                                               \
        if (!(__VA_ARGS__)) {                                                                                          \
            fprintf(stderr, "region failed at line %d: %s\n", __LINE__, #__VA_ARGS__);                                 \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)

// The matrix maps the unit quad into the original partition, before the
// partition origin is added. Tags 201 and 202 are in submission order even
// though the direct items have the opposite declaration order.
struct Geometry {
    uint32_t tag;
    uint32_t view;
    uint32_t item;
    uint32_t slice;
    Matrix matrix;
};

constexpr Rect kClips[]{{0, 0, 32, 16}, {3, 2, 10, 8}, {0, 16, 64, 16}};
constexpr Geometry kRows[]{
    {100, 0, 0, 7, {12, 0, 1, 0, 12, 1}},     {101, 0, 0, 0, {12, 0, 17, 0, 12, 1}},
    {201, 1, 1, 0, {12, 0, -1, 0, 9, 0}},     {202, 1, 0, 7, {5, 0, 3, 0, 8, 0}},
    {301, 2, 0, 7, {-8, 0, 8.5f, 0, 8, 2}},   {302, 2, 1, 0, {0, -8, 20, 12, 0, 2}},
    {303, 2, 2, 7, {8, 0, 23, 0, -8, 10.5f}}, {304, 2, 3, 7, {8, -4, 40, 4, 8, 1}},
    {305, 2, 4, 7, {0, 0, 55, 0, 9, 0}},      {306, 2, 5, 0, {9, 0, 53, 0, 9, 1}},
};
constexpr uint32_t kCount = sizeof(kRows) / sizeof(kRows[0]);
constexpr uint32_t Bit(uint32_t i) noexcept {
    return uint32_t{1} << i;
}
constexpr uint32_t kOverlap = Bit(0) | Bit(2) | Bit(3);

t::View MakeView(const t::Record* rows, uint32_t count, uint32_t scale, uint64_t sequence) noexcept {
    t::View result{};
    auto& frame = result.frame;
    frame.key.frame = {{7, 2}, sequence};
    frame.key.submission = sequence;
    frame.key.target = 17;
    frame.key.targetGeneration = 3;
    frame.key.mount = 1;
    frame.key.token = {frame.key.frame.runtime, 1, 2, sequence};
    frame.width = 64 * scale;
    frame.height = 32 * scale;
    frame.records = count;
    result.rows = rows;
    return result;
}

void Populate(t::Record* rows) noexcept {
    for (uint32_t i = 0; i < kCount; ++i) {
        const auto& src = kRows[i];
        auto& row = rows[i];
        row.index = i;
        row.clip = kClips[src.view];
        row.transform = src.matrix;
        row.viewport = 41 + src.view;
        row.pass = src.view;
        row.note.view = src.view;
        row.note.span = src.view ? 0 : i;
        row.note.item = src.item;
        row.order = 1 + (src.view ? src.item : i);
        row.note.tag = src.tag;
        row.note.kind = src.view ? t::Kind::Direct : t::Kind::Scene;
        row.note.source = src.view ? t::Source::Unknown : t::Source::Image;
        row.texture = {0xc300000000000012ULL, src.slice, 1, nova::resources::Kind::Texture};
        row.rgba = src.tag == 306 ? 0 : UINT32_MAX;
        row.opacity = 1;
    }
}

bool Expect(const t::View& view, Rect area, uint32_t mask) noexcept {
    t::Page page{};
    const auto status = t::Query(view, {area}, page);
    uint32_t actual = 0;
    CHECK(page.count <= t::kMaxPage);
    for (uint32_t n = 0; n < page.count; ++n) {
        const auto index = page.indices[n];
        CHECK(index < view.frame.records && index < 32);
        CHECK(!n || page.indices[n - 1] < index);
        actual |= Bit(index);
    }
    if (status != Status::Ok || page.truncated || page.next != view.frame.records || actual != mask) {
        fprintf(stderr, "region frame=%llu area=%u,%u,%u,%u status=%u got=%x expected=%x count=%u next=%u\n",
                static_cast<unsigned long long>(view.frame.key.frame.frameId), area.x, area.y, area.width, area.height,
                static_cast<unsigned>(status), actual, mask, page.count, page.next);
        return false;
    }
    return true;
}

// Independent unit-cell spans. The oblique quad has vertices (40,17),
// (48,21), (44,29) and (36,25). Each row covers [left,right) in cell indices.
// Intersecting a positive fraction of a cell suffices, even without its centre.
bool Covered(uint32_t index, uint32_t x, uint32_t y) noexcept {
    if (index == 7) {
        constexpr uint32_t left[]{39, 39, 38, 38, 37, 37, 36, 36, 36, 38, 40, 42};
        constexpr uint32_t right[]{42, 44, 46, 48, 48, 48, 47, 47, 46, 46, 45, 45};
        return y >= 17 && y < 29 && x >= left[y - 17] && x < right[y - 17];
    }
    constexpr Rect boxes[]{{1, 1, 12, 12},
                           {17, 1, 12, 12},
                           {3, 2, 10, 8},
                           {6, 2, 5, 8},
                           {0, 18, 9, 8},
                           {12, 18, 8, 12},
                           {23, 18, 8, 9},
                           {},
                           {},
                           {53, 17, 9, 9}};
    const Rect& box = boxes[index];
    return x >= box.x && y >= box.y && x < box.x + box.width && y < box.y + box.height;
}

bool Footprints(const t::View& original) noexcept {
    uint32_t hits = 0;
    for (uint32_t y = 0; y < 32; ++y) {
        for (uint32_t x = 0; x < 64; ++x) {
            uint32_t mask = 0;
            for (uint32_t i = 0; i < kCount; ++i) {
                if (Covered(i, x, y)) {
                    mask |= Bit(i);
                    ++hits;
                }
            }
            CHECK(Expect(original, {x, y, 1, 1}, mask));
        }
    }
    CHECK(hits == 825);
    CHECK(Expect(original, {0, 0, 64, 32}, (Bit(kCount) - 1) ^ Bit(8)));
    // Clip before reporting. Partial cells at both edges of the mirrored
    // images intersect. Merely touching a vertex or a side does not.
    CHECK(Expect(original, {2, 2, 1, 1}, Bit(0)));
    CHECK(Expect(original, {13, 3, 1, 1}, 0));
    CHECK(Expect(original, {36, 17, 3, 2}, 0));
    CHECK(Expect(original, {39, 17, 1, 1}, Bit(7)));
    CHECK(Expect(original, {0, 19, 9, 1}, Bit(4)));
    CHECK(Expect(original, {24, 18, 1, 9}, Bit(6)));
    CHECK(Expect(original, {11, 29, 2, 1}, Bit(5)));
    // A zero-area transform is excluded. A transparent quad is still a candidate.
    CHECK(Expect(original, {54, 16, 2, 9}, Bit(9)));
    printf("region cells=2048 candidates=%u\n", hits);
    return true;
}

bool Boundaries(const t::View& original) noexcept {
    // Exactly one float step past x=8 covers a positive sliver of column 8.
    // A centre sample or an epsilon-based edge test can miss it.
    constexpr float step = 1.0f / 1048576.0f;
    auto row = original.rows[0];
    row.transform = {-1, 0, 8, 0, 1, 3};
    const auto view = MakeView(&row, 1, 1, 8);
    CHECK(Expect(view, {7, 3, 1, 1}, Bit(0)));
    CHECK(Expect(view, {8, 3, 1, 1}, 0));
    row.transform.m02 += step;
    CHECK(Expect(view, {8, 3, 1, 1}, Bit(0)));
    CHECK(Expect(view, {8, 4, 1, 1}, 0));
    // Nonzero but collinear basis vectors also yield zero area.
    row.transform = {4, 2, 4, 2, 1, 1};
    CHECK(Expect(view, {4, 1, 6, 3}, 0));

    // The translated endpoint is exactly zero. Subtracting the offset from
    // both sides of a one-pixel query first can round them to the same value.
    constexpr float large = 0x1p60f;
    row.clip = {0, 0, 64, 32};
    row.transform = {-large, 0, large, 0, 1, 0};
    CHECK(Expect(view, {0, 0, 1, 1}, Bit(0)));
    CHECK(Expect(view, {63, 0, 1, 1}, Bit(0)));
    CHECK(Expect(view, {0, 1, 1, 1}, 0));
    row.transform = {large, 0, -large, 0, 1, 0};
    CHECK(Expect(view, {0, 0, 1, 1}, 0));
    row.transform = {1, 0, 0, 0, -large, large};
    CHECK(Expect(view, {0, 0, 1, 1}, Bit(0)));
    CHECK(Expect(view, {0, 31, 1, 1}, Bit(0)));
    row.transform = {1, 0, 0, 0, large, -large};
    CHECK(Expect(view, {0, 0, 1, 1}, 0));
    // For u,v in the unit square, 0 < v < 1-u < 1/(2*large)
    // describes a positive-area region inside the first pixel.
    row.transform = {-large, 1, large, 1, 1, 0};
    CHECK(Expect(view, {0, 0, 1, 1}, Bit(0)));
    row.transform = {-large, 1, large, -1, 1, 2};
    CHECK(Expect(view, {0, 0, 1, 1}, 0));
    return true;
}

bool Frozen(const t::View& original) noexcept {
    t::Record moved[kCount]{};
    t::Record doubled[kCount]{};
    Populate(moved);
    Populate(doubled);
    for (uint32_t i = 0; i < kCount; ++i) {
        if (moved[i].note.view < 2) {
            moved[i].clip.x += 32;
        }
        auto& row = doubled[i];
        auto& area = row.clip;
        area = {2 * area.x, 2 * area.y, 2 * area.width, 2 * area.height};
        auto& m = row.transform;
        m = {2 * m.m00, 2 * m.m01, 2 * m.m02, 2 * m.m10, 2 * m.m11, 2 * m.m12};
    }
    // A new viewport and a larger target must not change the original view.
    // Query takes coordinates in the specified readback, never window units.
    const auto shifted = MakeView(moved, kCount, 1, 3);
    auto scaled = MakeView(doubled, kCount, 2, 4);
    ++scaled.frame.key.targetGeneration;
    CHECK(Expect(original, {8, 3, 1, 1}, kOverlap));
    CHECK(Expect(shifted, {8, 3, 1, 1}, 0));
    CHECK(Expect(shifted, {40, 3, 1, 1}, kOverlap));
    CHECK(Expect(original, {40, 3, 1, 1}, 0));
    CHECK(Expect(scaled, {8, 3, 1, 1}, Bit(0)));
    CHECK(Expect(scaled, {16, 6, 2, 2}, kOverlap));
    CHECK(Expect(scaled, {78, 34, 2, 2}, Bit(7)));
    CHECK(Expect(scaled, {72, 34, 6, 4}, 0));
    CHECK(Expect(original, {8, 3, 1, 1}, kOverlap));
    CHECK(Expect(original, {39, 17, 1, 1}, Bit(7)));
    return true;
}

bool Unchanged(const t::View& view) noexcept {
    for (uint32_t i = 0; i < kCount; ++i) {
        const auto& row = view.rows[i];
        const auto& src = kRows[i];
        const auto& clip = kClips[src.view];
        const auto& a = row.transform;
        const auto& b = src.matrix;
        CHECK(row.index == i && row.note.tag == src.tag && row.note.view == src.view && row.note.item == src.item);
        CHECK(row.viewport == 41 + src.view && row.pass == src.view);
        CHECK(row.texture.hasLocalId && row.texture.localId == src.slice);
        CHECK(row.clip.x == clip.x && row.clip.y == clip.y && row.clip.width == clip.width &&
              row.clip.height == clip.height);
        CHECK(a.m00 == b.m00 && a.m01 == b.m01 && a.m02 == b.m02);
        CHECK(a.m10 == b.m10 && a.m11 == b.m11 && a.m12 == b.m12);
    }
    return true;
}

bool Paging(const t::View& original) noexcept {
    constexpr Rect point{8, 3, 1, 1};
    t::Page page{};
    // Row 1 misses. Offsets refer to submitted rows, not matching rows.
    CHECK(t::Query(original, {point, 1, 1}, page) == Status::Ok);
    CHECK(page.count == 1 && page.indices[0] == 2 && page.next == 3 && page.truncated);
    CHECK(t::Query(original, {point, page.next, 2}, page) == Status::Ok);
    CHECK(page.count == 1 && page.indices[0] == 3 && page.next == kCount && !page.truncated);
    CHECK(t::Query(original, {point, page.next, 2}, page) == Status::Ok);
    CHECK(!page.count && page.next == kCount && !page.truncated);

    // Truncation means rows remain to scan. The suffix can have no hits.
    CHECK(t::Query(original, {point, 0, 3}, page) == Status::Ok);
    CHECK(page.count == 3 && page.indices[0] == 0 && page.indices[1] == 2 && page.indices[2] == 3);
    CHECK(page.next == 4 && page.truncated);
    CHECK(t::Query(original, {point, page.next, 3}, page) == Status::Ok);
    CHECK(!page.count && page.next == kCount && !page.truncated);

    // An exactly full first page must not lose the last overlapping UI item.
    constexpr uint32_t size = t::kMaxPage + 2;
    t::Record rows[size]{};
    for (uint32_t i = 0; i < size; ++i) {
        auto& row = rows[i];
        row = original.rows[0];
        row.index = i;
        row.note.span = i;
        row.note.tag = 1000 + i;
        row.order = i + 1;
        row.note.kind = i == size - 1 ? t::Kind::Ui : t::Kind::Direct;
        row.note.source = t::Source::Unknown;
    }
    rows[1].transform.m02 = 17;
    const auto view = MakeView(rows, size, 1, 5);
    CHECK(t::Query(view, {point}, page) == Status::Ok);
    CHECK(page.count == t::kMaxPage && page.next == size - 1 && page.truncated);
    for (uint32_t i = 0; i < t::kMaxPage; ++i) {
        CHECK(page.indices[i] == (i ? i + 1 : 0));
    }
    CHECK(t::Query(view, {point, page.next, 1}, page) == Status::Ok);
    CHECK(page.count == 1 && page.indices[0] == size - 1 && page.next == size && !page.truncated);
    CHECK(view.rows[page.indices[0]].note.kind == t::Kind::Ui);

    const auto empty = MakeView(nullptr, 0, 1, 6);
    CHECK(t::Query(empty, {point}, page) == Status::Ok);
    CHECK(!page.count && !page.next && !page.truncated);
    return true;
}

bool RejectAndRetry(const t::View& bad, t::Region region, const t::View& good) noexcept {
    t::Page page{};
    page.count = 1;
    page.next = UINT32_MAX;
    page.truncated = true;
    page.indices[0] = UINT32_MAX;
    CHECK(t::Query(bad, region, page) == Status::Invalid);
    CHECK(!page.count && !page.next && !page.truncated && !page.indices[0]);
    CHECK(t::Query(good, {{8, 3, 1, 1}}, page) == Status::Ok);
    CHECK(!page.truncated && page.count == 3 && page.indices[0] == 0 && page.indices[1] == 2 && page.indices[2] == 3);
    return true;
}

bool InvalidInputs(const t::View& view) noexcept {
    constexpr Rect point{8, 3, 1, 1};
    constexpr t::Region bad[]{{{1, 1, 0, 1}},
                              {{1, 1, 1, 0}},
                              {{63, 1, 2, 1}},
                              {{0, 31, 1, 2}},
                              {{UINT32_MAX, 0, 2, 1}},
                              {{1, 0, UINT32_MAX, 1}},
                              {{0, UINT32_MAX, 1, 2}},
                              {{0, 1, 1, UINT32_MAX}},
                              {point, kCount + 1, 1},
                              {point, 0, 0},
                              {point, 0, t::kMaxPage + 1}};
    for (const auto& region : bad) {
        CHECK(RejectAndRetry(view, region, view));
    }
    auto missing = view;
    missing.rows = nullptr;
    CHECK(RejectAndRetry(missing, {point}, view));
    t::Record row = view.rows[0];
    const auto invalid = MakeView(&row, 1, 1, 7);
    row.clip.x = UINT32_MAX;
    CHECK(RejectAndRetry(invalid, {point}, view));
    row.clip = view.rows[0].clip;
    row.transform.m02 = NAN;
    CHECK(RejectAndRetry(invalid, {point}, view));
    row.transform.m02 = INFINITY;
    CHECK(RejectAndRetry(invalid, {point}, view));
    // A malformed record after an earlier match must discard the partial page.
    t::Record late[]{view.rows[0], view.rows[1], view.rows[2]};
    late[2].transform.m10 = NAN;
    CHECK(RejectAndRetry(MakeView(late, 3, 1, 9), {point}, view));
    return true;
}
} // namespace

int main() {
    t::Record rows[kCount]{};
    Populate(rows);
    const auto view = MakeView(rows, kCount, 1, 2);
    if (!Footprints(view) || !Boundaries(view) || !Frozen(view) || !Paging(view) || !InvalidInputs(view) ||
        !Unchanged(view)) {
        return 1;
    }
    puts("region=ok");
    return 0;
}
