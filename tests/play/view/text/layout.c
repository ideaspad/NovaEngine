#include <nova/glyphs.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

_Static_assert(sizeof(NovaGlyphUtf8) == 16 && sizeof(NovaGlyphRequest) == 64, "v1 request layout");
_Static_assert(sizeof(NovaGlyphMetrics) == 16, "v1 result layout");
_Static_assert(sizeof(NovaGlyphLayout) == 12 && sizeof(NovaGlyphLine) == 16, "paragraph layout");

enum { WIDTH = 96, HEIGHT = 100, AREA = WIDTH * HEIGHT };

int main(void) {
    const char text[] = "完成任务领取奖励";
    const char family[] = "Microsoft YaHei UI";
    const NovaGlyphRequest request = {
        {text, sizeof(text) - 1}, {family, sizeof(family) - 1}, {"zh-CN", 5}, 24.0f, 400, WIDTH, HEIGHT};
    NovaGlyphRequest requests[2] = {request, request};
    NovaGlyphLayout layouts[2] = {{96, 1, 2}, {95.5f, 1, 3}};
    NovaGlyphMetrics metrics[2];
    NovaGlyphLine lines[5];
    uint8_t alpha[2 * AREA];
    if (NovaGlyphRasterizeLayout(NOVA_GLYPH_ABI, NULL, NULL, 0, NULL, 0, NULL, 0, NULL, 0) != NOVA_GLYPH_OK ||
        NovaGlyphRasterizeLayout(0, NULL, NULL, 0, NULL, 0, NULL, 0, NULL, 0) != NOVA_GLYPH_VERSION ||
        NovaGlyphRasterizeLayout(NOVA_GLYPH_ABI, requests, layouts, 2, alpha, sizeof(alpha), metrics, 2, lines, 5) !=
            NOVA_GLYPH_OK) {
        return 1;
    }
    const unsigned lengths[5] = {4, 4, 3, 3, 2};
    for (unsigned i = 0; i < 5; ++i) {
        if (lines[i].length != lengths[i] || lines[i].newlineLength || lines[i].height <= lines[i].baseline ||
            lines[i].baseline <= 0) {
            return 2;
        }
    }
    unsigned covered[2] = {0};
    for (unsigned i = 0; i < sizeof(alpha); ++i) {
        if (alpha[i]) {
            ++covered[i / AREA];
        }
    }
    if (!covered[0] || !covered[1] || metrics[0].height != lines[0].height + lines[1].height ||
        metrics[0].width != 96 || metrics[1].width != 72 || metrics[1].baseline != lines[2].baseline) {
        return 3;
    }

    // Reject even late failures without publishing the first paragraph.
    uint8_t saved[sizeof(alpha)];
    NovaGlyphMetrics original[2];
    NovaGlyphLine previous[5];
    memset(alpha, 0x5a, sizeof(alpha));
    memset(metrics, 0x6b, sizeof(metrics));
    memset(lines, 0x7c, sizeof(lines));
    memcpy(saved, alpha, sizeof(alpha));
    memcpy(original, metrics, sizeof(metrics));
    memcpy(previous, lines, sizeof(lines));
    unsigned rejected = 0;
    for (unsigned test = 0; test < 14; ++test) {
        uint32_t expected = NOVA_GLYPH_INVALID;
        uint32_t bytes = sizeof(alpha);
        uint32_t count = 5;
        uint32_t boxes = 2;
        requests[1] = request;
        layouts[1] = (NovaGlyphLayout){95.5f, 1, 3};
        switch (test) {
            case 0:
                layouts[1].lineCount = 2;
                break;
            case 1:
                layouts[1].wrap = 0;
                break;
            case 2:
                layouts[1].wrap = 2;
                break;
            case 3:
                layouts[1].maxWidth = NAN;
                break;
            case 4:
                layouts[1].maxWidth = 0;
                break;
            case 5:
                layouts[1].lineCount = 0;
                break;
            case 6:
                --count;
                expected = NOVA_GLYPH_CAPACITY;
                break;
            case 7:
                --bytes;
                expected = NOVA_GLYPH_CAPACITY;
                break;
            case 8:
                --boxes;
                expected = NOVA_GLYPH_CAPACITY;
                break;
            case 9:
                requests[1].family = (NovaGlyphUtf8){"__nova_missing__", 16};
                expected = NOVA_GLYPH_MISSING;
                break;
            case 10:
                requests[1].text = (NovaGlyphUtf8){"\xc0\x80", 2};
                break;
            case 11:
                layouts[1].lineCount = UINT32_MAX;
                break;
        }
        uint32_t status = NovaGlyphRasterizeLayout(NOVA_GLYPH_ABI, requests, test == 12 ? NULL : layouts, 2, alpha,
                                                   bytes, metrics, boxes, test == 13 ? NULL : lines, count);
        if (status != expected || memcmp(saved, alpha, sizeof(alpha)) || memcmp(original, metrics, sizeof(metrics)) ||
            memcmp(previous, lines, sizeof(lines))) {
            fprintf(stderr, "case=%u result=%u expected=%u\n", test, status, expected);
            return 4;
        }
        ++rejected;
    }
    printf("{\"two\":%u,\"three\":%u,\"rejected\":%u}\n", covered[0], covered[1], rejected);
    return 0;
}
