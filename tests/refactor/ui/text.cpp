#include <nova/ui_win32_text.hpp>

#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {
using namespace nova::ui::layout;

constexpr MeasureText kMeasure = MeasureDirectWrite;

template <size_t N> constexpr Utf8 Bytes(const char (&value)[N]) {
    return {value, static_cast<uint32_t>(N - 1)};
}

bool Same(const TextMetrics& left, const TextMetrics& right) {
    return left.width == right.width && left.height == right.height && left.baseline == right.baseline &&
           left.lines == right.lines && left.fallbacks == right.fallbacks;
}

bool Rejected(TextRequest request, Status expected, TextMetrics previous) {
    TextMetrics output = previous;
    return kMeasure(nullptr, request, output) == expected && Same(output, previous);
}

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            fprintf(stderr, "ui_text line %d failed (%s)\n", __LINE__, #condition);                                    \
            return 1;                                                                                                  \
        }                                                                                                              \
    } while (false)

int Run() {
    constexpr TextRequest kBase{Bytes("领取奖励"), Bytes("Segoe UI"), Bytes("zh-CN"), 20, 640, 400, false};
    TextMetrics chinese{};
    CHECK(kMeasure(nullptr, kBase, chinese) == Status::Ok);
    CHECK(chinese.lines == 1 && chinese.fallbacks > 0 && chinese.width > 0 && chinese.height > 0);
    CHECK(chinese.baseline > 0 && chinese.baseline <= chinese.height);

    TextRequest request = kBase;
    request.family = Bytes("Microsoft YaHei");
    TextMetrics direct{};
    CHECK(kMeasure(nullptr, request, direct) == Status::Ok);
    CHECK(direct.lines == 1 && direct.fallbacks == 0 && direct.width > 0 && direct.height > 0);
    request.family = Bytes("微软雅黑");
    TextMetrics localized{};
    CHECK(kMeasure(nullptr, request, localized) == Status::Ok);
    CHECK(Same(localized, direct));

    request = kBase;
    request.text = Bytes("A中B文C");
    TextMetrics mixed{};
    CHECK(kMeasure(nullptr, request, mixed) == Status::Ok);
    CHECK(mixed.lines == 1 && mixed.fallbacks == 2);

    request = kBase;
    request.language = Bytes("en-US");
    request.text = Bytes("Claim");
    TextMetrics latin{};
    CHECK(kMeasure(nullptr, request, latin) == Status::Ok);
    CHECK(latin.fallbacks == 0 && latin.width > 0 && latin.lines == 1);
    request.text = Bytes("Claim ");
    TextMetrics spaced{};
    CHECK(kMeasure(nullptr, request, spaced) == Status::Ok);
    CHECK(spaced.width > latin.width && spaced.lines == 1);

    request = kBase;
    request.maxWidth = chinese.width * 0.55f;
    TextMetrics narrow{};
    CHECK(kMeasure(nullptr, request, narrow) == Status::Ok);
    CHECK(Same(narrow, chinese));
    request.wrap = true;
    TextMetrics wrapped{};
    CHECK(kMeasure(nullptr, request, wrapped) == Status::Ok);
    CHECK(wrapped.lines >= 2 && wrapped.height > chinese.height && wrapped.width <= request.maxWidth);
    CHECK(wrapped.fallbacks >= wrapped.lines);

    request = kBase;
    request.fontSize *= 2;
    TextMetrics scaled{};
    CHECK(kMeasure(nullptr, request, scaled) == Status::Ok);
    CHECK(scaled.width >= 1.8f * chinese.width && scaled.height >= 1.8f * chinese.height && scaled.fallbacks > 0);

    request = kBase;
    // The line break can contribute the primary face's ascent, even when
    // every visible glyph on the first line came from another family.
    request.text = Bytes("领取奖励\n");
    TextMetrics firstLine{};
    CHECK(kMeasure(nullptr, request, firstLine) == Status::Ok);
    CHECK(firstLine.lines == 2 && firstLine.width == chinese.width);
    request.text = Bytes("领取奖励\n领取奖励\n领取奖励\n领取奖励\n领取奖励\n领取奖励\n领取奖励\n领取奖励\n领取奖励");
    TextMetrics rows{};
    CHECK(kMeasure(nullptr, request, rows) == Status::Ok);
    CHECK(rows.lines == 9 && rows.width == chinese.width && rows.baseline == firstLine.baseline);

    char full[kMaxTextBytes + 1];
    memset(full, 'A', sizeof(full));
    request.text = {full, kMaxTextBytes};
    TextMetrics limit{};
    CHECK(kMeasure(nullptr, request, limit) == Status::Ok);
    CHECK(limit.lines == 1 && limit.width > latin.width);
    ++request.text.size;
    CHECK(Rejected(request, Status::Capacity, chinese));

    request = kBase;
    request.family = {full, kMaxNameBytes + 1};
    CHECK(Rejected(request, Status::Capacity, chinese));
    request.family = Bytes("No Such Nova Test Font");
    CHECK(Rejected(request, Status::MissingResource, chinese));
    request = kBase;
    request.text = Bytes("\xcd\xb8"); // U+0378 has no system glyph on this fixture.
    CHECK(Rejected(request, Status::MissingResource, chinese));
    request.text = Bytes("\xf0\x9f\x92");
    CHECK(Rejected(request, Status::InvalidArgument, chinese));
    request.text = Bytes("OK\0ignored");
    CHECK(Rejected(request, Status::InvalidArgument, chinese));
    request.text = {nullptr, 2};
    CHECK(Rejected(request, Status::InvalidArgument, chinese));
    request = kBase;
    request.language = {};
    CHECK(Rejected(request, Status::InvalidArgument, chinese));
    request.language = {full, kMaxNameBytes + 1};
    CHECK(Rejected(request, Status::Capacity, chinese));
    request = kBase;
    request.weight = 1000;
    CHECK(Rejected(request, Status::InvalidArgument, chinese));
    request = kBase;
    request.fontSize = NAN;
    CHECK(Rejected(request, Status::InvalidArgument, chinese));
    request = kBase;
    request.maxWidth = INFINITY;
    CHECK(Rejected(request, Status::InvalidArgument, chinese));
    request.maxWidth = 0;
    CHECK(Rejected(request, Status::InvalidArgument, chinese));
    TextMetrics recovery{};
    CHECK(kMeasure(nullptr, kBase, recovery) == Status::Ok);
    CHECK(Same(chinese, recovery));

    printf("{\"family\":\"Segoe UI\",\"language\":\"zh-CN\",\"fontSize\":20,"
           "\"width\":%.9g,\"height\":%.9g,\"baseline\":%.9g,\"fallbacks\":%u,"
           "\"directFamily\":\"Microsoft YaHei\",\"directFallbacks\":%u,\"latinFallbacks\":%u,"
           "\"mixedFallbacks\":%u,\"newlineBaseline\":%.9g,"
           "\"wrapLines\":%u,\"wrapWidth\":%.9g,\"wrapHeight\":%.9g,"
           "\"scaledWidth\":%.9g,\"scaledHeight\":%.9g,\"maxTextBytes\":%u,\"recovered\":true}\n",
           chinese.width, chinese.height, chinese.baseline, chinese.fallbacks, direct.fallbacks, latin.fallbacks,
           mixed.fallbacks, firstLine.baseline, wrapped.lines, wrapped.width, wrapped.height, scaled.width,
           scaled.height, kMaxTextBytes);
    return 0;
}
} // namespace

int main() {
    return Run();
}
