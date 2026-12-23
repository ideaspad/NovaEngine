#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <utility>

#include "backends/null/null_device.hpp"
#include "foundation.hpp"
#include "localization.hpp"
#include "reflection_stage.hpp"
#include "renderer2d.hpp"
#include "ui.hpp"
#include "unicode_corpus.hpp"
#include "../font_runs/synthetic_run_host.hpp"

namespace {

using namespace nova;
using namespace nova::i18n;
using namespace nova::ui;
using namespace nova::stress_unicode;

uint64_t g_checks = 0u;
uint64_t g_failures = 0u;
uint64_t g_totalAllocs = 0u;
uint64_t g_totalDeallocs = 0u;
uint64_t g_totalLeaks = 0u;
int g_passedSuites = 0;

void CheckCond(bool cond, const char* suite, const char* expr, int line) noexcept {
    ++g_checks;
    if (!cond) {
        printf("FAIL [%s] line %d: %s\n", suite, line, expr);
        ++g_failures;
    }
}

#define CHECK(suite, expr) CheckCond(static_cast<bool>(expr), (suite), #expr, __LINE__)

struct RhiFixture {
    AllocatorContext allocator{};
    Unique<rhi::NullDevice> device;
    render::Graphics2D g2d;

    [[nodiscard]] bool Init(AllocatorContext alloc) noexcept {
        allocator = alloc;
        rhi::DeviceDesc desc{};
        desc.backend = rhi::BackendType::Null;
        Result<Unique<rhi::NullDevice>> devRes = rhi::NullDevice::Create(allocator, desc);
        if (devRes.IsErr()) {
            return false;
        }
        device = std::move(devRes.Value());
        if (g2d.Initialize(allocator, 256u, 1024u, 2048u).IsErr()) {
            return false;
        }
        return true;
    }
};

void VerifyZeroLeaks(const char* suite, const HeapAllocator& heap) noexcept {
    const uint64_t activeCount = heap.ActiveCount();
    const uint64_t activeBytes = heap.ActiveBytes();
    const uint64_t crossCtx = heap.CrossContextDeallocationCount();
    const uint64_t invalidDealloc = heap.InvalidDeallocationCount();
    const uint64_t allocs = heap.TotalAllocationCount();
    const uint64_t deallocs = heap.TotalDeallocationCount();

    g_totalAllocs += allocs;
    g_totalDeallocs += deallocs;
    g_totalLeaks += activeCount;

    CHECK(suite, activeCount == 0u);
    CHECK(suite, activeBytes == 0u);
    CHECK(suite, crossCtx == 0u);
    CHECK(suite, invalidDealloc == 0u);
    CHECK(suite, allocs == deallocs);
}

[[nodiscard]] bool VerifyTofuSlotIntact(const DynamicGlyphAtlas& atlas) noexcept {
    const Span<const uint8_t> page0 = atlas.PagePixelsR8(0u);
    const GlyphAtlasStats& st = atlas.Stats();
    if (page0.Size() < static_cast<size_t>(st.pageWidth) * static_cast<size_t>(st.pageHeight)) {
        return false;
    }
    // Page 0 reserves [1..14]x[1..14] for the 14x14 border+diagonal placeholder Tofu glyph.
    for (uint32_t py = 0u; py < 14u; ++py) {
        for (uint32_t px = 0u; px < 14u; ++px) {
            const bool border = (px == 0u || py == 0u || px == 13u || py == 13u);
            const bool diag = (px == py || px == (13u - py));
            const uint8_t expected = (border || diag) ? 255u : 0u;
            const size_t idx = static_cast<size_t>(1u + py) * static_cast<size_t>(st.pageWidth) + (1u + px);
            if (page0[idx] != expected) {
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] uint64_t ConstantCollisionHash(void* /*ctx*/, const char* /*data*/, size_t /*size*/,
                                             uint64_t seed) noexcept {
    return seed ^ UINT64_C(0x5A5A5A5A5A5A5A5A);
}

// Deterministic host rasterizer callback for CanvasGlyphRasterizer that rasterizes
// CJK, ASCII, RTL (Arabic/Hebrew), Cyrillic, Vietnamese, and Emoji codepoints.
struct PolyglotCanvasHost {
    bool failNext = false;
    uint32_t blockedCodepoint = 0u;
    uint64_t calls = 0u;
    uint64_t failures = 0u;
};

bool PolyglotCanvasCallback(void* userData, const GlyphRasterizeRequest& req, Span<uint8_t> outR8Pixels,
                            RasterizedGlyphInfo& outInfo) noexcept {
    PolyglotCanvasHost* host = static_cast<PolyglotCanvasHost*>(userData);
    outInfo = RasterizedGlyphInfo{};
    if (host == nullptr) {
        outInfo.hostFailed = true;
        return false;
    }
    ++host->calls;
    if (host->failNext || (host->blockedCodepoint != 0u && req.codepoint == host->blockedCodepoint)) {
        host->failNext = false;
        ++host->failures;
        outInfo.found = false;
        outInfo.hostFailed = true;
        return false;
    }
    if (req.codepoint == 0xFFFDu || req.codepoint > 0x10FFFFu) {
        outInfo.found = false;
        outInfo.hostFailed = false;
        return false;
    }
    outInfo.found = true;
    outInfo.hostFailed = false;
    outInfo.actualFontId = 0xC0FFEE01u;
    outInfo.actualScale = req.scale > 0.25f ? req.scale : 1.0f;
    if (req.codepoint == ' ') {
        outInfo.isWhitespace = true;
        outInfo.advancePx = 8;
        return true;
    }
    const int32_t dim = (req.pixelSize < 12u) ? 10 : ((req.pixelSize > 28u) ? 24 : static_cast<int32_t>(req.pixelSize) - 2);
    const bool wide = IsCjkCodepoint(req.codepoint) || req.codepoint >= 0x10000u;
    outInfo.bitmapWidth = wide ? dim : (dim * 3) / 4;
    if (outInfo.bitmapWidth < 4) {
        outInfo.bitmapWidth = 4;
    }
    outInfo.bitmapHeight = dim;
    outInfo.advancePx = outInfo.bitmapWidth + 2;
    outInfo.bearingX = 1;
    outInfo.bearingY = dim - 2;

    const size_t needed = static_cast<size_t>(outInfo.bitmapWidth) * static_cast<size_t>(outInfo.bitmapHeight);
    if (outR8Pixels.Size() < needed) {
        outInfo.found = false;
        outInfo.hostFailed = true;
        return false;
    }
    for (int32_t y = 0; y < outInfo.bitmapHeight; ++y) {
        for (int32_t x = 0; x < outInfo.bitmapWidth; ++x) {
            const bool border = (x == 0 || y == 0 || x == outInfo.bitmapWidth - 1 || y == outInfo.bitmapHeight - 1);
            const uint32_t h = (req.codepoint * 2654435761u) ^ static_cast<uint32_t>(x * 29 + y * 13);
            outR8Pixels[static_cast<size_t>(y) * static_cast<size_t>(outInfo.bitmapWidth) + static_cast<size_t>(x)] =
                border ? 240u : static_cast<uint8_t>((h & 1u) != 0u ? 192u : 32u);
        }
    }
    return true;
}

// Helper to configure a complete multilingual LocalizationServer with real CSV & JSON tables.
[[nodiscard]] bool SetupMultilingualServer(LocalizationServer& server) noexcept {
    const char* locales[] = {"en-US", "zh-Hans-CN", "zh-Hant", "zh-Hant-HK", "ja-JP",
                             "ko-KR", "ar",         "ar-SA",   "he-IL",      "ru-RU"};
    for (size_t i = 0u; i < sizeof(locales) / sizeof(locales[0]); ++i) {
        if (server.AddLocaleNode(locales[i]).IsErr()) {
            return false;
        }
    }
    if (server.AddFallbackEdge("zh-Hans-CN", "en-US").IsErr() ||
        server.AddFallbackEdge("zh-Hant-HK", "zh-Hant").IsErr() ||
        server.AddFallbackEdge("zh-Hant", "en-US").IsErr() ||
        server.AddFallbackEdge("ja-JP", "en-US").IsErr() ||
        server.AddFallbackEdge("ko-KR", "en-US").IsErr() ||
        server.AddFallbackEdge("ar-SA", "ar").IsErr() ||
        server.AddFallbackEdge("ar", "en-US").IsErr() ||
        server.AddFallbackEdge("he-IL", "en-US").IsErr() ||
        server.AddFallbackEdge("ru-RU", "en-US").IsErr() ||
        server.BuildFallbackGraph().IsErr()) {
        return false;
    }

    // UTF-8 with BOM CSV for en-US (includes CLDR plural, named arg, and fallback-only key).
    const char enCsv[] =
        "\xEF\xBB\xBFkey,text,args,note\n"
        "hud.banner,\"{player}: {count, plural, one {# quest} other {# quests}}\",player:string;count:int64,en banner\n"
        "hud.shared,\"Global fallback {tag}\",tag:string,fallback key\n"
        "hud.only_en,\"English only {player}\",player:string,only en\n";
    if (server.LoadStringTable("en-US", StringView(enCsv, sizeof(enCsv) - 1u), StringTableFormat::Csv).IsErr()) {
        return false;
    }

    // JSON table for zh-Hans-CN with raw UTF-8 + \uXXXX + UTF-16 surrogate pair for Emoji 🚀 (\uD83D\uDE80).
    const char zhHansJson[] =
        "{\"entries\":["
        "{\"key\":\"hud.banner\",\"text\":\"\\u661F\\u8FB0 {player} \\uD83D\\uDE80 {count, plural, other {# \\u4EFB\\u52A1}}\",\"args\":{\"player\":\"string\",\"count\":\"int64\"}},"
        "{\"key\":\"hud.shared\",\"text\":\"\xE5\x85\xB1\xE4\xBA\xAB {tag}\",\"args\":{\"tag\":\"string\"}}"
        "]}";
    if (server.LoadStringTable("zh-Hans-CN", StringView(zhHansJson, sizeof(zhHansJson) - 1u), StringTableFormat::Json).IsErr()) {
        return false;
    }

    // CSV for zh-Hant and zh-Hant-HK (testing CJK Ext-B 4-byte UTF-8 and strict script fallback).
    const char zhHantCsv[] =
        "key,text,args,note\n"
        "hud.shared,\"\xE7\xB9\x81\xE9\xAB\x94\xE5\x85\xB1\xE7\x94\xA8 {tag}\",tag:string,hant shared\n";
    if (server.LoadStringTable("zh-Hant", StringView(zhHantCsv, sizeof(zhHantCsv) - 1u), StringTableFormat::Csv).IsErr()) {
        return false;
    }
    const char zhHkJson[] =
        "{\"entries\":["
        "{\"key\":\"hud.banner\",\"text\":\"\xE7\xB9\x81\xE9\xAB\x94\\uD840\\uDCB7 {player} {count, plural, other {# \xE9\x97\x9C}}\",\"args\":{\"player\":\"string\",\"count\":\"int64\"}}"
        "]}";
    if (server.LoadStringTable("zh-Hant-HK", StringView(zhHkJson, sizeof(zhHkJson) - 1u), StringTableFormat::Json).IsErr()) {
        return false;
    }

    // ja-JP with Hiragana combining dakuten (か\u3099) + Kanji.
    const char jaCsv[] =
        "key,text,args,note\n"
        "hud.banner,\"\xE3\x81\x8B\xE3\x82\x99 {player} {count, plural, other {# \xE5\x9B\x9E}}\",player:string;count:int64,ja\n";
    if (server.LoadStringTable("ja-JP", StringView(jaCsv, sizeof(jaCsv) - 1u), StringTableFormat::Csv).IsErr()) {
        return false;
    }

    // ko-KR with Hangul.
    const char koCsv[] =
        "key,text,args,note\n"
        "hud.banner,\"{player}\xEB\x8B\x98 {count, plural, other {# \xEC\xA0\x90}}\",player:string;count:int64,ko\n";
    if (server.LoadStringTable("ko-KR", StringView(koCsv, sizeof(koCsv) - 1u), StringTableFormat::Csv).IsErr()) {
        return false;
    }

    // ar (6 CLDR plural categories) and ar-SA (Arabic Tashkeel + BiDi LRI/PDI).
    const char arCsv[] =
        "key,text,args,note\n"
        "hud.shared,\"\xD8\xA7\xD9\x84\xD9\x86\xD9\x82\xD8\xA7\xD8\xB7 {tag}\",tag:string,ar shared\n";
    if (server.LoadStringTable("ar", StringView(arCsv, sizeof(arCsv) - 1u), StringTableFormat::Csv).IsErr()) {
        return false;
    }
    const char arSaCsv[] =
        "key,text,args,note\n"
        "hud.banner,\"\xD9\x85\xD9\x8E\xD8\xB1\xD9\x92\xD8\xAD\xD9\x8E\xD8\xA8\xD9\x8B\xD8\xA7 \xE2\x81\xA6{player}\xE2\x81\xA9 "
        "{count, plural, zero {\xD8\xB5\xD9\x81\xD8\xB1} one {\xD9\x88\xD8\xA7\xD8\xAD\xD8\xAF} two {\xD8\xA7\xD8\xAB\xD9\x86\xD8\xA7\xD9\x86} "
        "few {# \xD9\x82\xD9\x84\xD9\x8A\xD9\x84} many {# \xD9\x83\xD8\xAB\xD9\x8A\xD8\xB1} other {# \xD9\x86\xD9\x82\xD8\xB7\xD8\xA9}}\",player:string;count:int64,ar-SA\n";
    if (server.LoadStringTable("ar-SA", StringView(arSaCsv, sizeof(arSaCsv) - 1u), StringTableFormat::Csv).IsErr()) {
        return false;
    }

    // he-IL with Niqqud.
    const char heCsv[] =
        "key,text,args,note\n"
        "hud.banner,\"\xD7\xA9\xD6\xB8\xD7\x81\xD7\x9C\xD7\x95\xD6\xB9\xD7\x9D {player} {count, plural, one {#} other {#}}\",player:string;count:int64,he\n";
    if (server.LoadStringTable("he-IL", StringView(heCsv, sizeof(heCsv) - 1u), StringTableFormat::Csv).IsErr()) {
        return false;
    }

    // ru-RU with Cyrillic CLDR one/few/many plurals.
    const char ruCsv[] =
        "key,text,args,note\n"
        "hud.banner,\"\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82 {player}: {count, plural, one {# \xD0\xB1\xD0\xB0\xD0\xBB\xD0\xBB} "
        "few {# \xD0\xB1\xD0\xB0\xD0\xBB\xD0\xBB\xD0\xB0} many {# \xD0\xB1\xD0\xB0\xD0\xBB\xD0\xBB\xD0\xBE\xD0\xB2} other {#}}\",player:string;count:int64,ru\n";
    if (server.LoadStringTable("ru-RU", StringView(ruCsv, sizeof(ruCsv) - 1u), StringTableFormat::Csv).IsErr()) {
        return false;
    }

    return server.SetActiveLocales("en-US", "en-US", "en-US").IsOk();
}

// Shared minimal RML document with DataModel + direct DOM elements + IME input.
inline constexpr char kStressRmlDoc[] =
    "<rml><head><title>UnicodeStress</title><style>"
    "body { width: 800px; height: 600px; font-family: NovaSans; font-size: 20px; }"
    "#banner_model { display: block; width: 640px; height: 40px; }"
    "#banner_dom { display: block; width: 640px; height: 40px; }"
    "#btn_action { display: block; width: 160px; height: 44px; }"
    "#ime_box { display: block; width: 480px; height: 36px; }"
    ".dir-rtl { text-align: right; }"
    "</style></head>"
    "<body data-model=\"hud\">"
    "<div id=\"banner_model\">{{banner}}</div>"
    "<div id=\"banner_dom\">init</div>"
    "<button id=\"btn_action\" data-event-click=\"on_confirm()\">{{btn_label}}</button>"
    "<div id=\"ime_box\"></div>"
    "</body></rml>";

// ============================================================================
// Suite 1: Full 5-stage End-to-End Multi-Script Pipeline
// Foundation String -> Localization -> Reflection Variant
// -> DynamicGlyphAtlas -> UI (RmlUi)
// ============================================================================
uint64_t Suite1PipelineEndToEndMultiScript() noexcept {
    static constexpr const char* kSuite = "PIPELINE_END_TO_END_MULTISCRIPT";
    const uint64_t checksBefore = g_checks;
    const uint64_t failsBefore = g_failures;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap;
    {
        const AllocatorContext alloc = heap.Context();
        RhiFixture rhi{};
        CHECK(kSuite, rhi.Init(alloc));

        // Setup LocalizationServer
        LocalizationServer locServer(alloc);
        CHECK(kSuite, SetupMultilingualServer(locServer));

        // Setup Reflection pipeline host (real nova_reflection linked in reflection_stage.cpp)
        ReflectionPipelineHost* reflHost = CreateReflectionPipelineHost(alloc);
        CHECK(kSuite, reflHost != nullptr);

        // Setup Standalone DynamicGlyphAtlas + Polyglot Canvas Rasterizer (for full codepoint rasterization)
        DynamicGlyphAtlas standaloneAtlas;
        GlyphAtlasConfig standaloneCfg{};
        standaloneCfg.pageWidth = 512u;
        standaloneCfg.pageHeight = 512u;
        standaloneCfg.maxPages = 2u;
        standaloneCfg.paddingPx = 1u;
        CHECK(kSuite, standaloneAtlas.Initialize(alloc, standaloneCfg, rhi.device.Get()).IsOk());
        PolyglotCanvasHost canvasHost{};
        CanvasGlyphRasterizer polyglotRasterizer(GlyphRasterizerBackend::WebCanvasAdapter, 1.0f);
        polyglotRasterizer.SetHostCallback(&PolyglotCanvasCallback, &canvasHost);

        // Setup UiSystem (real RmlUi 6.1 + DynamicGlyphAtlas + NullDevice + Graphics2D)
        test::SyntheticRunHost runHost;
        UiSystem ui;
        UiSystemConfig uiCfg{};
        uiCfg.rasterizer = &runHost;
        uiCfg.allocator = alloc;
        uiCfg.device = rhi.device.Get();
        uiCfg.graphics2D = &rhi.g2d;
        uiCfg.atlasConfig.pageWidth = 512u;
        uiCfg.atlasConfig.pageHeight = 512u;
        uiCfg.atlasConfig.maxPages = 2u;
        uiCfg.atlasConfig.paddingPx = 1u;
        CHECK(kSuite, ui.Initialize(uiCfg).IsOk());

        Result<UiContextHandle> ctxRes = ui.CreateContext("unicode_e2e", 800, 600, 1.0f);
        CHECK(kSuite, ctxRes.IsOk());
        const UiContextHandle ctx = ctxRes.Value();
        CHECK(kSuite, ui.CreateDataModel(ctx, "hud").IsOk());
        CHECK(kSuite, ui.RegisterFieldText(ctx, "hud", "banner", "boot").IsOk());
        CHECK(kSuite, ui.RegisterFieldText(ctx, "hud", "btn_label", "OK").IsOk());
        CHECK(kSuite, ui.BindActionCallback(ctx, "hud", "on_confirm", 77u).IsOk());

        Result<UiDocumentHandle> docRes =
            ui.LoadDocumentFromMemory(ctx, StringView(kStressRmlDoc, sizeof(kStressRmlDoc) - 1u), "stress.rml");
        CHECK(kSuite, docRes.IsOk());
        const UiDocumentHandle doc = docRes.Value();
        CHECK(kSuite, ui.UpdateContext(ctx, 0.016).IsOk());

        Result<UiElementHandle> domBannerRes = ui.FindElementById(ctx, doc, "banner_dom");
        CHECK(kSuite, domBannerRes.IsOk());
        const UiElementHandle domBanner = domBannerRes.Value();

        // Forced-collision StringInternTable to verify byte-exact Unicode interning under collisions
        StringInternTable internTable(alloc, &ConstantCollisionHash, nullptr, StringInternTable::kDefaultSeed);

        for (size_t i = 0u; i < kScriptCorpusCount; ++i) {
            const ScriptSample& sample = kScriptCorpus[i];
            const StringView rawView(sample.utf8Bytes, sample.byteLength);

            // --- STAGE 1: Foundation String + UTF-8 round-trip + StringInternTable ---
            const Utf8Validation val = rawView.CheckUtf8();
            CHECK(kSuite, val.IsValid());
            CHECK(kSuite, val.codePointCount == sample.expectedCodePoints);

            Array<uint32_t> codepoints(alloc);
            CHECK(kSuite, VerifyUtf8RoundTripAndExtractCodepoints(alloc, rawView, codepoints));
            CHECK(kSuite, codepoints.Size() == sample.expectedCodePoints);

            String owned(alloc);
            CHECK(kSuite, owned.TryAssign(rawView));
            CHECK(kSuite, owned.View() == rawView);
            CHECK(kSuite, owned.TryCStr() != nullptr);

            StringName interned{};
            CHECK(kSuite, internTable.TryIntern(owned.View(), interned));
            CHECK(kSuite, interned.IsValid());
            CHECK(kSuite, interned.View() == rawView);

            // --- STAGE 2: LocalizationServer formatting with Unicode args & CLDR plural ---
            CHECK(kSuite, locServer.SetActiveLocale(sample.localeTag).IsOk());
            CHECK(kSuite, locServer.ActiveLocale().isRtl == sample.isRtl);

            const int64_t countArg = static_cast<int64_t>((i % 5u) + 1u);
            const LocArg locArgs[2] = {
                LocArg::FromString("player", owned.View()),
                LocArg::FromInt("count", countArg),
            };
            Result<String> fmtRes = locServer.Format("hud.banner", Span<const LocArg>(locArgs, 2u));
            CHECK(kSuite, fmtRes.IsOk());
            const StringView localizedView = fmtRes.Value().View();
            CHECK(kSuite, localizedView.CheckUtf8().IsValid());
            CHECK(kSuite, localizedView.Size() > owned.Size());

            Result<String> prefRes = locServer.SaveLocalePreferences();
            CHECK(kSuite, prefRes.IsOk());

            // --- STAGE 3: Reflection Variant COW + ClassDB::CallVariantByName ---
            String reflectedStr(alloc);
            uint64_t reflChecks = 0u;
            CHECK(kSuite, DispatchReflectionBanner(reflHost, localizedView, locServer.ActiveLocale().Tag(),
                                                   static_cast<int64_t>(i + 1u), reflectedStr, reflChecks)
                              .IsOk());
            g_checks += reflChecks;
            const StringView reflectedView = reflectedStr.View();
            CHECK(kSuite, reflectedView == localizedView);
            CHECK(kSuite, reflectedView.CheckUtf8().IsValid());

            // --- STAGE 4: DynamicGlyphAtlas codepoint resolution + dirty upload ---
            standaloneAtlas.BeginFrame(static_cast<uint64_t>(i + 1u));
            Array<uint32_t> localizedCps(alloc);
            CHECK(kSuite, VerifyUtf8RoundTripAndExtractCodepoints(alloc, reflectedView, localizedCps));
            for (size_t c = 0u; c < localizedCps.Size(); ++c) {
                GlyphKey gk{};
                gk.fontFamilyHash = 0x1001u;
                gk.codepoint = localizedCps.Data()[c];
                gk.pixelSize = 20u;
                gk.scaleMilli = 1000u;
                const AtlasGlyphEntry entry = standaloneAtlas.ResolveGlyph(gk, "NovaSans", polyglotRasterizer);
                CHECK(kSuite, !entry.isPlaceholder);
                CHECK(kSuite, gk.codepoint == 0x200Du ? entry.advancePx == 0 : entry.advancePx > 0);
                fp = FoldU64(fp, entry.key.codepoint);
                fp = FoldU64(fp, static_cast<uint64_t>(entry.advancePx));
            }
            rhi::SubmissionToken uploadTok{};
            Result<uint32_t> flushed = standaloneAtlas.FlushDirtyUploads(&uploadTok);
            CHECK(kSuite, flushed.IsOk());
            if (uploadTok.IsValid()) {
                standaloneAtlas.NotifyPageSubmitted(0u, uploadTok);
                rhi.device->CompleteAllSubmissions();
            }
            CHECK(kSuite, VerifyTofuSlotIntact(standaloneAtlas));

            // --- STAGE 5: UI System (RmlUi DataModel + DOM + MeasureText + Render + Snapshot) ---
            if (reflectedView.Size() < 128u) {
                CHECK(kSuite, ui.SetFieldText(ctx, "hud", "banner", reflectedView).IsOk());
            }
            CHECK(kSuite, ui.SetElementText(domBanner, reflectedView).IsOk());
            CHECK(kSuite, ui.SetElementClass(domBanner, "dir-rtl", sample.isRtl).IsOk());
            CHECK(kSuite, ui.UpdateContext(ctx, 0.016).IsOk());
            CHECK(kSuite, ui.RenderContext(ctx).IsOk());

            UiFixedText<256> readBackDom{};
            CHECK(kSuite, ui.GetElementText(domBanner, readBackDom).IsOk());
            CHECK(kSuite, readBackDom.View() == reflectedView);
            CHECK(kSuite, readBackDom.View().CheckUtf8().IsValid());

            UiDomSnapshot snap{};
            snap.nodes = Array<UiDomNodeSnapshot>(alloc);
            CHECK(kSuite, ui.CaptureDomSnapshot(ctx, doc, alloc, snap).IsOk());
            const UiDomNodeSnapshot* domNode = snap.FindById("banner_dom");
            CHECK(kSuite, domNode != nullptr && domNode->text.View() == reflectedView);
            if (reflectedView.Size() < 128u) {
                const UiDomNodeSnapshot* modelNode = snap.FindById("banner_model");
                CHECK(kSuite, modelNode != nullptr && modelNode->text.View() == reflectedView);
            }

            Result<UiTextMetrics> metricsRes = ui.MeasureText(reflectedView, 20, 1.0f);
            CHECK(kSuite, metricsRes.IsOk());
            CHECK(kSuite, metricsRes.Value().utf8Errors == 0u);
            CHECK(kSuite, metricsRes.Value().codepointCount == localizedCps.Size());
            CHECK(kSuite, metricsRes.Value().widthPx > 0);

            fp = FoldStr(fp, reflectedView);
            fp = FoldU64(fp, metricsRes.Value().widthPx);
            fp = FoldU64(fp, metricsRes.Value().cjkCount);
            fp = FoldU64(fp, metricsRes.Value().missingCount);
        }

        // Verify UiSystem atlas stats conservation
        const DynamicGlyphAtlas* uiAtlas = ui.GetAtlas();
        CHECK(kSuite, uiAtlas != nullptr);
        const GlyphAtlasStats& uiSt = uiAtlas->Stats();
        CHECK(kSuite, uiSt.placeholderFallbackCount ==
                          uiSt.missingCodepointCount + uiSt.hostRasterizeFailureCount + uiSt.atlasFullCount);
        CHECK(kSuite, VerifyTofuSlotIntact(*uiAtlas));
        fp = FoldU64(fp, uiSt.glyphsRasterized);
        fp = FoldU64(fp, uiSt.missingCodepointCount);
        fp = FoldU64(fp, GetReflectionHostDigest(reflHost));

        CHECK(kSuite, runHost.runs > 0u && ui.GetAtlas()->Stats().hostRasterizeFailureCount == 0u);
        CHECK(kSuite, ui.GetAtlas()->Stats().atlasFullCount == 0u);
        CHECK(kSuite, ui.CloseDocument(ctx, doc).IsOk());
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
        standaloneAtlas.Shutdown();
        DestroyReflectionPipelineHost(reflHost);
        // Graphics2D cleans up via RAII destructor.
    }
    VerifyZeroLeaks(kSuite, heap);

    const uint64_t suiteChecks = g_checks - checksBefore;
    const uint64_t suiteFails = g_failures - failsBefore;
    if (suiteFails == 0u) {
        ++g_passedSuites;
        printf("PASS %s checks=%llu leaks=0 fp=%016llx\n", kSuite, static_cast<unsigned long long>(suiteChecks),
               static_cast<unsigned long long>(fp));
    }
    return fp;
}

// ============================================================================
// Suite 2: LANG-01 transactional reload across UTF-16 surrogate boundaries
// ============================================================================
uint64_t Suite2UnicodeTableReload() noexcept {
    static constexpr const char* kSuite = "UNICODE_TABLE_RELOAD";
    const uint64_t checksBefore = g_checks;
    const uint64_t failsBefore = g_failures;
    uint64_t fp = kFnvOffset;
    HeapAllocator heap;
    {
        const AllocatorContext alloc = heap.Context();
        StringTable table(alloc);
        CHECK(kSuite, table.LoadJson(R"({"title":"\u4E2D\uD83D\uDE80"})").IsOk());
        const uint64_t generation = table.Generation();

        // A bad final entry must not publish the earlier replacement.
        static constexpr const char* kInvalidTables[] = {
            R"({"title":"new","tail":"\uD800"})",
            R"({"title":"new","tail":"\uDFFF"})",
            R"({"title":"new","tail":"\uDBFF\uE000"})",
            R"({"title":"new","tail":"\uD800\uD800"})",
            R"({"title":"new","tail":"\uD83D\uDE8"})",
            R"({"title":"new","tail":"\u0000"})",
            "{\"title\":\"new\",\"tail\":\"\xED\xA0\x80\"}",
            "{\"title\":\"new\",\"tail\":\"\xF4\x90\x80\x80\"}",
        };
        for (const char* input : kInvalidTables) {
            const Result<void> result = table.LoadJson(input);
            CHECK(kSuite, result.IsErr() && result.GetError().code == ErrorCode::InvalidEncoding);
            CHECK(kSuite, table.Generation() == generation);
            CHECK(kSuite, table.Size() == 1u && table.Find("tail") == nullptr);
            const StringTableEntry* title = table.Find("title");
            CHECK(kSuite, title && title->text.View() == "\xE4\xB8\xAD\xF0\x9F\x9A\x80");
        }

        CHECK(kSuite, table.LoadJson(R"({"title":"\uD7FF\uE000\uD800\uDC00\uDBFF\uDFFF"})").IsOk());
        CHECK(kSuite, table.Generation() == generation + 1u);
        const StringTableEntry* title = table.Find("title");
        CHECK(kSuite, title != nullptr);
        if (title) {
            Array<uint32_t> scalars(alloc);
            CHECK(kSuite, VerifyUtf8RoundTripAndExtractCodepoints(alloc, title->text.View(), scalars));
            CHECK(kSuite, scalars.Size() == 4u && scalars[0] == 0xD7FFu && scalars[1] == 0xE000u &&
                              scalars[2] == 0x10000u && scalars[3] == 0x10FFFFu);
            fp = FoldStr(fp, title->text.View());
        }
    }
    VerifyZeroLeaks(kSuite, heap);
    if (g_failures == failsBefore) {
        ++g_passedSuites;
        printf("PASS %s checks=%llu leaks=0 fp=%016llx\n", kSuite, static_cast<unsigned long long>(g_checks - checksBefore),
               static_cast<unsigned long long>(fp));
    }
    return fp;
}

// ============================================================================
// Suite 3: Reflection Variant COW, Embedded NUL, PtrCall/VariantCall Parity & OOM Stress
// ============================================================================
uint64_t Suite3ReflectionVariantCowUnicodeStress() noexcept {
    const ReflectionSuiteResult r = RunReflectionVariantCowUnicodeSuite();
    g_checks += r.checks;
    g_failures += r.failures;
    g_totalAllocs += r.allocs;
    g_totalDeallocs += r.deallocs;
    g_totalLeaks += r.leaks;
    if (r.passed) {
        ++g_passedSuites;
    }
    return r.fingerprint;
}

// ============================================================================
// Suite 4: DynamicGlyphAtlas Multi-Script Shelf Packing, In-Flight Guard & LRU Eviction
// ============================================================================
uint64_t Suite4GlyphAtlasMultiScriptEvictionStress() noexcept {
    static constexpr const char* kSuite = "GLYPH_ATLAS_MULTISCRIPT_EVICTION_STRESS";
    const uint64_t checksBefore = g_checks;
    const uint64_t failsBefore = g_failures;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap;
    {
        const AllocatorContext alloc = heap.Context();
        RhiFixture rhi{};
        CHECK(kSuite, rhi.Init(alloc));

        DynamicGlyphAtlas atlas;
        GlyphAtlasConfig cfg{};
        cfg.pageWidth = 128u;
        cfg.pageHeight = 128u;
        cfg.maxPages = 3u;
        cfg.paddingPx = 1u;
        CHECK(kSuite, atlas.Initialize(alloc, cfg, rhi.device.Get()).IsOk());

        DesktopGlyphRasterizer desktopRast;
        PolyglotCanvasHost host{};
        CanvasGlyphRasterizer canvasRast(GlyphRasterizerBackend::WebCanvasAdapter, 1.0f);
        canvasRast.SetHostCallback(&PolyglotCanvasCallback, &host);

        uint64_t frame = 1u;
        uint32_t evictionEvents = 0u;

        // Phase A: Flood 3x 128x128 pages with 640 CJK + RTL + Emoji across 4 pixel sizes using canvasRast
        const uint16_t sizes[4] = {18u, 22u, 26u, 28u};
        for (uint32_t batch = 0u; batch < 16u; ++batch) {
            atlas.BeginFrame(frame);
            for (uint32_t k = 0u; k < 40u; ++k) {
                uint32_t cp = 0u;
                const uint32_t idx = batch * 40u + k;
                if (idx % 4u == 0u) {
                    cp = 0x4E00u + (idx % 320u); // CJK Unified Ideographs
                } else if (idx % 4u == 1u) {
                    cp = 0x0620u + (idx % 42u); // Arabic
                } else if (idx % 4u == 2u) {
                    cp = 0x05D0u + (idx % 27u); // Hebrew
                } else {
                    cp = 0x1F600u + (idx % 64u); // Emoji SMP
                }
                GlyphKey gk{};
                gk.fontFamilyHash = 0x2002u;
                gk.codepoint = cp;
                gk.pixelSize = sizes[(batch + k) % 4u];
                gk.scaleMilli = (batch % 2u == 0u) ? 1000u : 1500u;

                bool evicted = false;
                const AtlasGlyphEntry e = atlas.ResolveGlyph(gk, "PolyglotSans", canvasRast, &evicted);
                if (evicted) {
                    ++evictionEvents;
                }
                CHECK(kSuite, e.advancePx > 0);
                // Verify glyph rectangle fits cleanly inside page bounds with 1px padding margin
                if (!e.isPlaceholder && !e.isWhitespace) {
                    CHECK(kSuite, e.atlasX >= 1u && e.atlasY >= 1u);
                    CHECK(kSuite, e.atlasX + static_cast<uint32_t>(e.bitmapWidth) + 1u <= cfg.pageWidth);
                    CHECK(kSuite, e.atlasY + static_cast<uint32_t>(e.bitmapHeight) + 1u <= cfg.pageHeight);
                }
                fp = FoldU64(fp, e.key.codepoint);
                fp = FoldU64(fp, e.pageIndex);
                fp = FoldU64(fp, e.pageGeneration);
            }

            rhi::SubmissionToken tok{};
            Result<uint32_t> flushed = atlas.FlushDirtyUploads(&tok);
            CHECK(kSuite, flushed.IsOk());
            const Span<const AtlasDirtyRect> rects = atlas.LastFlushedDirtyRects();
            for (size_t r = 0u; r < rects.Size(); ++r) {
                CHECK(kSuite, rects[r].width > 0u && rects[r].height > 0u);
                CHECK(kSuite, rects[r].x + rects[r].width <= cfg.pageWidth);
                CHECK(kSuite, rects[r].y + rects[r].height <= cfg.pageHeight);
                if (tok.IsValid()) {
                    atlas.NotifyPageSubmitted(rects[r].pageIndex, tok);
                }
            }
            // Complete GPU work on alternating frames to test in-flight protection + subsequent LRU eviction
            if ((batch % 2u) == 1u) {
                rhi.device->CompleteAllSubmissions();
            }
            CHECK(kSuite, VerifyTofuSlotIntact(atlas));
            ++frame;
        }
        rhi.device->CompleteAllSubmissions();

        // Confirm real multi-page eviction & pageGeneration bumps occurred
        CHECK(kSuite, evictionEvents > 0u);
        CHECK(kSuite, atlas.Stats().pagesEvicted > 0u);
        CHECK(kSuite, atlas.Stats().pageGenerationBumps == atlas.Stats().pagesEvicted);

        // Phase B: DesktopGlyphRasterizer CJK hits vs RTL/Emoji/Ext-B clean Tofu fallback + counter conservation
        atlas.BeginFrame(frame++);
        const uint32_t desktopProbeCps[] = {0x4E2Du, 0x6587u, 'A', 0x0645u, 0x05E9u, 0x1F600u, 0x20BB7u, 0xFFFDu};
        const bool desktopShouldHit[] = {true, true, true, false, false, false, false, false};
        for (size_t i = 0u; i < sizeof(desktopProbeCps) / sizeof(desktopProbeCps[0]); ++i) {
            GlyphKey gk{};
            gk.fontFamilyHash = 0x3003u;
            gk.codepoint = desktopProbeCps[i];
            gk.pixelSize = 20u;
            gk.scaleMilli = 1000u;
            const AtlasGlyphEntry e = atlas.ResolveGlyph(gk, "DesktopSans", desktopRast);
            CHECK(kSuite, e.isPlaceholder == !desktopShouldHit[i]);
        }
        const uint32_t removed = atlas.InvalidateCodepoint(0x4E2Du);
        CHECK(kSuite, removed >= 1u);

        // Phase C: Device epoch rebuild via RebindDevice
        rhi::DeviceDesc desc2{};
        desc2.backend = rhi::BackendType::Null;
        Result<Unique<rhi::NullDevice>> dev2Res = rhi::NullDevice::Create(alloc, desc2);
        CHECK(kSuite, dev2Res.IsOk());
        CHECK(kSuite, atlas.RebindDevice(dev2Res.Value().Get()).IsOk());
        CHECK(kSuite, VerifyTofuSlotIntact(atlas));

        rhi::SubmissionToken tok2{};
        CHECK(kSuite, atlas.FlushDirtyUploads(&tok2).IsOk());
        dev2Res.Value()->CompleteAllSubmissions();

        const GlyphAtlasStats& st = atlas.Stats();
        CHECK(kSuite, st.placeholderFallbackCount ==
                          st.missingCodepointCount + st.hostRasterizeFailureCount + st.atlasFullCount);
        fp = FoldU64(fp, st.glyphsRasterized);
        fp = FoldU64(fp, st.pagesEvicted);
        fp = FoldU64(fp, st.missingCodepointCount);
        fp = FoldU64(fp, st.dirtyUploadCount);
        fp = FoldBytes(fp, atlas.PagePixelsR8(0u).Data(), 1024u);

        atlas.Shutdown();
        // Graphics2D cleans up via RAII destructor.
    }
    VerifyZeroLeaks(kSuite, heap);

    const uint64_t suiteChecks = g_checks - checksBefore;
    const uint64_t suiteFails = g_failures - failsBefore;
    if (suiteFails == 0u) {
        ++g_passedSuites;
        printf("PASS %s checks=%llu leaks=0 fp=%016llx\n", kSuite, static_cast<unsigned long long>(suiteChecks),
               static_cast<unsigned long long>(fp));
    }
    return fp;
}

// ============================================================================
// Suite 5: UI (RmlUi) + LocalizationServer Hot-Switch (120 rounds), PseudoLoc & IME
// ============================================================================
class UiLocaleBridgeConsumer final : public ILocaleConsumer {
public:
    UiLocaleBridgeConsumer(AllocatorContext alloc, UiSystem* ui, UiContextHandle ctx, UiElementHandle domBanner,
                           LocalizationServer* server) noexcept
        : m_ui(ui), m_ctx(ctx), m_domBanner(domBanner), m_server(server), m_committedBanner(alloc) {}

    bool failNextPrepare = false;
    uint32_t prepareCount = 0u;
    uint32_t commitCount = 0u;
    uint32_t rollbackCount = 0u;

    Result<void> PrepareLocale(const LocaleSnapshot& candidate, const LocaleSnapshot& /*current*/) override {
        ++prepareCount;
        if (failNextPrepare) {
            failNextPrepare = false;
            return Result<void>::Failure(Error{ErrorCode::InvalidState, "UiLocaleBridge", "injected prepare failure", 1});
        }
        const LocArg args[2] = {
            LocArg::FromString("player", "\xE6\x98\x9F\xF0\x9F\x9A\x80"),
            LocArg::FromInt("count", static_cast<int64_t>(candidate.generation)),
        };
        Result<String> formatted = m_server->Format("hud.banner", Span<const LocArg>(args, 2u), &candidate);
        if (formatted.IsErr()) {
            return Result<void>::Failure(formatted.GetError());
        }
        if (!formatted.Value().CheckUtf8().IsValid()) {
            return Result<void>::Failure(Error{ErrorCode::InvalidEncoding, "UiLocaleBridge", "invalid utf8", 2});
        }
        if (!m_committedBanner.TryAssign(formatted.Value().View())) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, "UiLocaleBridge", "oom", 3});
        }
        return Result<void>::Success();
    }

    void CommitLocale(const LocaleSnapshot& candidate) noexcept override {
        ++commitCount;
        m_appliedGen = candidate.generation;
        if (m_committedBanner.Size() < 128u) {
            (void)m_ui->SetFieldText(m_ctx, "hud", "banner", m_committedBanner.View());
        }
        (void)m_ui->SetElementText(m_domBanner, m_committedBanner.View());
        (void)m_ui->SetElementClass(m_domBanner, "dir-rtl", candidate.uiLocale.isRtl);
        (void)m_ui->UpdateContext(m_ctx, 0.016);
    }

    void RollbackLocale(const LocaleSnapshot& previous) noexcept override {
        ++rollbackCount;
        m_appliedGen = previous.generation;
    }

    uint64_t AppliedGeneration() const noexcept override { return m_appliedGen; }
    StringView CommittedBanner() const noexcept { return m_committedBanner.View(); }

private:
    UiSystem* m_ui = nullptr;
    UiContextHandle m_ctx{};
    UiElementHandle m_domBanner{};
    LocalizationServer* m_server = nullptr;
    String m_committedBanner;
    uint64_t m_appliedGen = 0u;
};

uint64_t Suite5UiRmlUiLocaleSwitchImeStress() noexcept {
    static constexpr const char* kSuite = "UI_RMLUI_LOCALE_SWITCH_IME_STRESS";
    const uint64_t checksBefore = g_checks;
    const uint64_t failsBefore = g_failures;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap;
    {
        const AllocatorContext alloc = heap.Context();
        RhiFixture rhi{};
        CHECK(kSuite, rhi.Init(alloc));

        test::SyntheticRunHost runHost;
        UiSystem ui;
        UiSystemConfig uiCfg{};
        uiCfg.rasterizer = &runHost;
        uiCfg.allocator = alloc;
        uiCfg.device = rhi.device.Get();
        uiCfg.graphics2D = &rhi.g2d;
        uiCfg.atlasConfig.pageWidth = 512u;
        uiCfg.atlasConfig.pageHeight = 512u;
        uiCfg.atlasConfig.maxPages = 2u;
        CHECK(kSuite, ui.Initialize(uiCfg).IsOk());

        Result<UiContextHandle> ctxRes = ui.CreateContext("locale_hot", 800, 600, 1.0f);
        CHECK(kSuite, ctxRes.IsOk());
        const UiContextHandle ctx = ctxRes.Value();
        CHECK(kSuite, ui.CreateDataModel(ctx, "hud").IsOk());
        CHECK(kSuite, ui.RegisterFieldText(ctx, "hud", "banner", "init").IsOk());
        CHECK(kSuite, ui.RegisterFieldText(ctx, "hud", "btn_label", "Go").IsOk());
        CHECK(kSuite, ui.BindActionCallback(ctx, "hud", "on_confirm", 1u).IsOk());

        Result<UiDocumentHandle> docRes =
            ui.LoadDocumentFromMemory(ctx, StringView(kStressRmlDoc, sizeof(kStressRmlDoc) - 1u), "hot.rml");
        CHECK(kSuite, docRes.IsOk());
        const UiDocumentHandle doc = docRes.Value();
        CHECK(kSuite, ui.UpdateContext(ctx, 0.016).IsOk());

        Result<UiElementHandle> domBannerRes = ui.FindElementById(ctx, doc, "banner_dom");
        Result<UiElementHandle> imeBoxRes = ui.FindElementById(ctx, doc, "ime_box");
        CHECK(kSuite, domBannerRes.IsOk() && imeBoxRes.IsOk());

        LocalizationServer server(alloc);
        CHECK(kSuite, SetupMultilingualServer(server));

        UiLocaleBridgeConsumer consumer(alloc, &ui, ctx, domBannerRes.Value(), &server);
        CHECK(kSuite, server.AttachConsumer(1u, &consumer).IsOk());

        const char* ring[8] = {"en-US", "zh-Hans-CN", "zh-Hant-HK", "ja-JP", "ko-KR", "ar-SA", "he-IL", "ru-RU"};

        // 120-round hot locale switching with periodic preference persistence & pointer capture freeze
        for (uint32_t round = 0u; round < 120u; ++round) {
            const char* uiLoc = ring[round % 8u];
            const char* voiceLoc = ring[(round + 3u) % 8u];
            const char* regionLoc = ring[(round + 5u) % 8u];

            // Active pointer press before switch must be invalidated on successful switch
            const uint64_t genBefore = server.InteractionGeneration();
            CHECK(kSuite, server.PointerGate().PointerDown(1u, genBefore, "btn_action").IsOk());

            CHECK(kSuite, server.SetActiveLocales(uiLoc, voiceLoc, regionLoc).IsOk());
            CHECK(kSuite, consumer.AppliedGeneration() == server.Generation());
            CHECK(kSuite, server.PointerGate().PointerUp(1u, genBefore, "btn_action") ==
                              PointerReleaseResult::RejectedCanceled);

            UiFixedText<256> domText{};
            CHECK(kSuite, ui.GetElementText(domBannerRes.Value(), domText).IsOk());
            CHECK(kSuite, domText.View() == consumer.CommittedBanner());
            CHECK(kSuite, domText.View().CheckUtf8().IsValid());

            // Every 15 rounds: serialize locale preferences and restore into a fresh LocalizationServer!
            if ((round % 15u) == 0u) {
                Result<String> prefText = server.SaveLocalePreferences();
                CHECK(kSuite, prefText.IsOk());

                LocalizationServer freshServer(alloc);
                CHECK(kSuite, SetupMultilingualServer(freshServer));
                Result<LocaleRestoreReport> restore = freshServer.RestoreLocalePreferences(
                    prefText.Value().View(), "en-US");
                CHECK(kSuite, restore.IsOk() && restore.Value().restored && !restore.Value().fallbackUsed);
                CHECK(kSuite, freshServer.Snapshot()->uiLocale.Tag() == server.Snapshot()->uiLocale.Tag());
                CHECK(kSuite, freshServer.Snapshot()->voiceLocale.Tag() == server.Snapshot()->voiceLocale.Tag());
                CHECK(kSuite, freshServer.Snapshot()->regionLocale.Tag() == server.Snapshot()->regionLocale.Tag());
            }

            if ((round % 20u) == 0u) {
                CHECK(kSuite, ui.RenderContext(ctx).IsOk());
            }
            fp = FoldStr(fp, domText.View());
        }
        CHECK(kSuite, consumer.commitCount == 120u);

        // PseudoLocalize + MeasureText + DetectTextOverflow closed loop
        PseudoLocaleConfig pseudoCfg{};
        pseudoCfg.expansionPercent = 35u;
        pseudoCfg.brackets = true;
        pseudoCfg.pseudoRtl = true;
        PseudoLocalizationReport pseudoRep{};
        const StringView srcLabel("Save progress now");
        Result<String> pseudoRes = PseudoLocalize(alloc, srcLabel, pseudoCfg, &pseudoRep);
        CHECK(kSuite, pseudoRes.IsOk());
        CHECK(kSuite, pseudoRes.Value().CheckUtf8().IsValid());
        CHECK(kSuite, pseudoRep.pseudoRtl);
        Result<UiTextMetrics> srcMetrics = ui.MeasureText(srcLabel, 20, 1.0f);
        Result<UiTextMetrics> pseudoMetrics = ui.MeasureText(pseudoRes.Value().View(), 20, 1.0f);
        CHECK(kSuite, srcMetrics.IsOk() && pseudoMetrics.IsOk());
        CHECK(kSuite, !srcMetrics.Value().missingCount && !pseudoMetrics.Value().missingCount);
        CHECK(kSuite, !pseudoMetrics.Value().utf8Errors && pseudoMetrics.Value().codepointCount == pseudoRep.outputCodePoints);
        CHECK(kSuite, pseudoMetrics.Value().widthPx > srcMetrics.Value().widthPx);

        const LayoutBound btnBound[1] = {{0.0f, 0.0f, static_cast<float>(srcMetrics.Value().widthPx + 4), 40.0f}};
        const TextMeasurement origMeas[1] = {{static_cast<float>(srcMetrics.Value().widthPx), 24.0f}};
        const TextMeasurement pseudoMeas[1] = {{static_cast<float>(pseudoMetrics.Value().widthPx), 24.0f}};
        CHECK(kSuite, DetectTextOverflow(Span<const LayoutBound>(btnBound, 1u), Span<const TextMeasurement>(origMeas, 1u)).overflowCount == 0u);
        CHECK(kSuite, DetectTextOverflow(Span<const LayoutBound>(btnBound, 1u), Span<const TextMeasurement>(pseudoMeas, 1u)).overflowCount == 1u);

        // Complex text capability honesty check
        const ComplexTextCapabilities caps = ProbeComplexTextCapabilities(nullptr);
        CHECK(kSuite, caps.shaping == CapabilityStatus::Unavailable && caps.bidi == CapabilityStatus::Unavailable);
        CHECK(kSuite, !caps.certified);
        CHECK(kSuite, ShapeText(alloc, StringView(kSampleArBidi, sizeof(kSampleArBidi) - 1u), caps).IsErr());

        // Multi-script IME composition (CJK + RTL + Emoji) preedit -> cancel -> commit
        CHECK(kSuite, ui.FocusElement(imeBoxRes.Value()).IsOk());
        CHECK(kSuite, ui.ImeSetComposition(ctx, "\xE6\x8B\xBC\xE9\x9F\xB3").IsOk()); // 拼音
        UiImeState ime1 = ui.GetImeState(ctx);
        CHECK(kSuite, ime1.composing && ime1.preeditText.Equals("\xE6\x8B\xBC\xE9\x9F\xB3") && ime1.committedValue.IsEmpty());
        CHECK(kSuite, ui.ImeCancelComposition(ctx).IsOk());
        UiImeState ime2 = ui.GetImeState(ctx);
        CHECK(kSuite, !ime2.composing && ime2.preeditText.IsEmpty() && ime2.committedValue.IsEmpty());

        CHECK(kSuite, ui.ImeSetComposition(ctx, "\xE4\xB8\xAD").IsOk());
        CHECK(kSuite, ui.ImeCommitComposition(ctx, "\xE6\x98\x9F\xE8\xBE\xB0 ").IsOk()); // 星辰
        CHECK(kSuite, ui.ImeCommitComposition(ctx, "\xD9\x85\xD9\x8E\xD8\xB1\xD9\x92 ").IsOk()); // مَرْ
        CHECK(kSuite, ui.ImeCommitComposition(ctx, "\xF0\x9F\x9A\x80").IsOk()); // 🚀
        CHECK(kSuite, ui.UpdateContext(ctx, 0.016).IsOk());
        UiImeState ime3 = ui.GetImeState(ctx);
        CHECK(kSuite, !ime3.composing);
        const StringView expectedIme("\xE6\x98\x9F\xE8\xBE\xB0 \xD9\x85\xD9\x8E\xD8\xB1\xD9\x92 \xF0\x9F\x9A\x80");
        CHECK(kSuite, ime3.committedValue.View() == expectedIme);
        CHECK(kSuite, ime3.committedValue.View().CheckUtf8().IsValid());
        UiFixedText<256> imeDomText{};
        CHECK(kSuite, ui.GetElementText(imeBoxRes.Value(), imeDomText).IsOk());
        CHECK(kSuite, imeDomText.View() == expectedIme);

        // RML/HTML markup injection escaping in LocalizationServer::Format -> RmlUi DOM
        CHECK(kSuite, server.SetActiveLocale("en-US").IsOk());
        const LocArg injArgs[2] = {
            LocArg::FromString("player", "<b>\xE4\xB8\xAD&\"'</b>"),
            LocArg::FromInt("count", 1),
        };
        Result<String> escFmt = server.Format("hud.banner", Span<const LocArg>(injArgs, 2u));
        CHECK(kSuite, escFmt.IsOk());
        CHECK(kSuite, escFmt.Value().View() == "&lt;b&gt;\xE4\xB8\xAD&amp;&quot;&#39;&lt;/b&gt;: 1 quest");
        CHECK(kSuite, ui.SetElementText(domBannerRes.Value(), escFmt.Value().View()).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx, 0.016).IsOk());
        UiFixedText<256> plainAfterEsc{};
        CHECK(kSuite, ui.GetElementText(domBannerRes.Value(), plainAfterEsc).IsOk());
        // G11: SetElementText writes a text node. Neither entities nor raw tags are parsed as RML.
        CHECK(kSuite, plainAfterEsc.View() == escFmt.Value().View());
        CHECK(kSuite, ui.SetElementText(domBannerRes.Value(), "<b>\xE4\xB8\xAD&\"'</b>: 1 quest").IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx, 0.016).IsOk());
        CHECK(kSuite, ui.GetElementText(domBannerRes.Value(), plainAfterEsc).IsOk());
        CHECK(kSuite, plainAfterEsc.View() == "<b>\xE4\xB8\xAD&\"'</b>: 1 quest");

        fp = FoldStr(fp, pseudoRes.Value().View());
        fp = FoldStr(fp, imeDomText.View());
        fp = FoldStr(fp, plainAfterEsc.View());

        server.DetachConsumer(1u);
        CHECK(kSuite, ui.CloseDocument(ctx, doc).IsOk());
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        CHECK(kSuite, runHost.runs > 0u && ui.GetAtlas()->Stats().hostRasterizeFailureCount == 0u);
        CHECK(kSuite, ui.GetAtlas()->Stats().atlasFullCount == 0u);
        ui.Shutdown();
        // Graphics2D cleans up via RAII destructor.
    }
    VerifyZeroLeaks(kSuite, heap);

    const uint64_t suiteChecks = g_checks - checksBefore;
    const uint64_t suiteFails = g_failures - failsBefore;
    if (suiteFails == 0u) {
        ++g_passedSuites;
        printf("PASS %s checks=%llu leaks=0 fp=%016llx\n", kSuite, static_cast<unsigned long long>(suiteChecks),
               static_cast<unsigned long long>(fp));
    }
    return fp;
}

// ============================================================================
// Suite 6: Cross-Subsystem Corruption, Failure, Crash-Injection & Recovery Closed Loop
// ============================================================================
uint64_t Suite6CorruptionFailureRecoveryClosedLoop() noexcept {
    static constexpr const char* kSuite = "CORRUPTION_FAILURE_RECOVERY_CLOSED_LOOP";
    const uint64_t checksBefore = g_checks;
    const uint64_t failsBefore = g_failures;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap;
    {
        const AllocatorContext alloc = heap.Context();

        // 1. Foundation malformed UTF-8 exact error classification & offset verification
        for (size_t i = 0u; i < kMalformedUtf8CorpusCount; ++i) {
            const MalformedUtf8Sample& bad = kMalformedUtf8Corpus[i];
            const Utf8Validation v = ValidateUtf8(bad.bytes, bad.length);
            CHECK(kSuite, !v.IsValid());
            CHECK(kSuite, v.error == bad.expectedError);
            CHECK(kSuite, v.errorOffset == bad.expectedOffset);
            CHECK(kSuite, v.codePointCount == bad.expectedPrecedingCodePoints);
            fp = FoldU64(fp, static_cast<uint64_t>(v.error));
            fp = FoldU64(fp, static_cast<uint64_t>(v.errorOffset));
        }

        // 2. Localization error handling: duplicate CSV key preserves old table, tampered prefs fallback, prepare rollback
        LocalizationServer server(alloc);
        CHECK(kSuite, SetupMultilingualServer(server));
        const uint64_t genBeforeDup = server.Generation();
        const char dupCsv[] = "key,text,args,note\nhud.banner,\"ok\",,\nhud.banner,\"dup\",,\n";
        Result<void> dupRes = server.LoadStringTable("en-US", StringView(dupCsv, sizeof(dupCsv) - 1u), StringTableFormat::Csv);
        CHECK(kSuite, dupRes.IsErr() && dupRes.GetError().code == ErrorCode::DuplicateKey && dupRes.GetError().position == 3u);
        CHECK(kSuite, server.Generation() == genBeforeDup);

        // Tampered locale preferences -> clean fallback to en-US
        Result<String> goodPrefs = server.SaveLocalePreferences();
        CHECK(kSuite, goodPrefs.IsOk());
        String tampered(alloc);
        CHECK(kSuite, tampered.TryAssign(goodPrefs.Value().View()));
        // Append corrupt tail byte to break checksum
        CHECK(kSuite, tampered.TryAppend("X"));
        Result<LocaleRestoreReport> badRestore = server.RestoreLocalePreferences(tampered.View(), "en-US");
        CHECK(kSuite, badRestore.IsOk() && !badRestore.Value().restored && badRestore.Value().fallbackUsed);
        CHECK(kSuite, server.ActiveLocale().Tag() == "en-US");

        // 3. UI & GlyphAtlas malformed UTF-8 + transient host rasterizer failure + malformed RML recovery
        RhiFixture rhi{};
        CHECK(kSuite, rhi.Init(alloc));
        test::SyntheticRunHost runHost;
        UiSystem ui;
        UiSystemConfig uiCfg{};
        uiCfg.rasterizer = &runHost;
        uiCfg.allocator = alloc;
        uiCfg.device = rhi.device.Get();
        uiCfg.graphics2D = &rhi.g2d;
        uiCfg.atlasConfig.pageWidth = 256u;
        uiCfg.atlasConfig.pageHeight = 256u;
        uiCfg.atlasConfig.maxPages = 2u;
        CHECK(kSuite, ui.Initialize(uiCfg).IsOk());

        // Malformed UTF-8 mixed with valid CJK in UiSystem::MeasureText
        const char badMixed[] = "\xE4\xB8\xAD\xFF\xFE\xC2\xE6\x96\x87"; // 中 + invalid bytes + 文
        Result<UiTextMetrics> badM = ui.MeasureText(StringView(badMixed, sizeof(badMixed) - 1u), 20, 1.0f);
        CHECK(kSuite, badM.IsOk());
        CHECK(kSuite, badM.Value().utf8Errors == 3u && badM.Value().missingCount == 1u);
        CHECK(kSuite, badM.Value().cjkCount == 2u);
        // Reject the malformed fragment before the host. Its one placeholder
        // is independent of the transient scalar failure below.
        const auto rejected = ui.GetAtlas()->Stats().hostRasterizeFailureCount;
        CHECK(kSuite, runHost.runs == 0u && rejected == 1u && ui.GetAtlas()->Stats().missingCodepointCount == 0u);

        // Transient CanvasGlyphRasterizer host failure does NOT poison cache -> recovers on next call
        PolyglotCanvasHost failHost{};
        failHost.blockedCodepoint = 0x1F680u;
        CanvasGlyphRasterizer flakeyRast(GlyphRasterizerBackend::WebCanvasAdapter, 1.0f);
        flakeyRast.SetHostCallback(&PolyglotCanvasCallback, &failHost);
        DynamicGlyphAtlas* uiAtlas = ui.GetAtlas();
        uiAtlas->BeginFrame(1u);
        GlyphKey rocketKey{};
        rocketKey.fontFamilyHash = 0x4004u;
        rocketKey.codepoint = 0x1F680u;
        rocketKey.pixelSize = 20u;
        rocketKey.scaleMilli = 1000u;
        const AtlasGlyphEntry failedEntry = uiAtlas->ResolveGlyph(rocketKey, "Emoji", flakeyRast);
        CHECK(kSuite, failedEntry.isPlaceholder);
        CHECK(kSuite, uiAtlas->Stats().hostRasterizeFailureCount == rejected + 1u);
        failHost.blockedCodepoint = 0u; // host recovers!
        const AtlasGlyphEntry recoveredEntry = uiAtlas->ResolveGlyph(rocketKey, "Emoji", flakeyRast);
        CHECK(kSuite, !recoveredEntry.isPlaceholder);
        CHECK(kSuite, recoveredEntry.advancePx > 0);
        CHECK(kSuite, uiAtlas->Stats().hostRasterizeFailureCount == rejected + 1u);
        CHECK(kSuite, uiAtlas->Stats().placeholderFallbackCount ==
                          uiAtlas->Stats().missingCodepointCount + uiAtlas->Stats().hostRasterizeFailureCount +
                              uiAtlas->Stats().atlasFullCount);

        // Malformed RML rejected while preserving live Unicode DOM + stale handle rejection after doc close
        Result<UiContextHandle> ctxRes = ui.CreateContext("rec_ui", 800, 600, 1.0f);
        CHECK(kSuite, ctxRes.IsOk());
        const UiContextHandle ctx = ctxRes.Value();
        CHECK(kSuite, ui.CreateDataModel(ctx, "hud").IsOk());
        CHECK(kSuite, ui.RegisterFieldText(ctx, "hud", "banner", "live").IsOk());
        CHECK(kSuite, ui.RegisterFieldText(ctx, "hud", "btn_label", "OK").IsOk());
        CHECK(kSuite, ui.BindActionCallback(ctx, "hud", "on_confirm", 1u).IsOk());
        Result<UiDocumentHandle> docRes =
            ui.LoadDocumentFromMemory(ctx, StringView(kStressRmlDoc, sizeof(kStressRmlDoc) - 1u), "good.rml");
        CHECK(kSuite, docRes.IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx, 0.016).IsOk());
        Result<UiElementHandle> elRes = ui.FindElementById(ctx, docRes.Value(), "banner_dom");
        CHECK(kSuite, elRes.IsOk());
        // A scalar-only host must reject a new Arabic run without publishing
        // a frame. Retry the same document on a run-capable test host.
        ui.SetRasterizer(&runHost.scalar);
        CHECK(kSuite, ui.SetElementText(elRes.Value(), StringView(kSampleArBidi, sizeof(kSampleArBidi) - 1u)).IsOk());
        rhi.g2d.BeginFrame();
        CHECK(kSuite, ui.UpdateContext(ctx, 0.016).IsOk());
        CHECK(kSuite, ui.RenderContext(ctx).IsErr());
        CHECK(kSuite, !ui.IsInputEnabled(ctx) && rhi.g2d.Items().IsEmpty());
        const auto unsupported = uiAtlas->Stats().hostRasterizeFailureCount;
        CHECK(kSuite, unsupported > rejected + 1u);
        const auto attempts = runHost.runs;
        ui.SetRasterizer(&runHost);
        ui.BeginFrame();
        CHECK(kSuite, ui.UpdateContext(ctx, 0.016).IsOk());
        CHECK(kSuite, ui.RenderContext(ctx).IsOk());
        CHECK(kSuite, ui.IsInputEnabled(ctx) && !rhi.g2d.Items().IsEmpty());
        CHECK(kSuite, runHost.runs > attempts && uiAtlas->Stats().hostRasterizeFailureCount == unsupported);

        CHECK(kSuite, ui.SetElementText(elRes.Value(), StringView(kSampleKoHangul, sizeof(kSampleKoHangul) - 1u)).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx, 0.016).IsOk());

        // Feed malformed RML & malformed RCSS -> all must fail and preserve Korean DOM text
        CHECK(kSuite, ui.LoadDocumentFromMemory(
                          ctx, "<rml><head><style>body { color red; }</style></head><body></body></rml>", "bad1.rml")
                          .IsErr());
        CHECK(kSuite, ui.LoadDocumentFromMemory(
                          ctx, "<rml><head><style>body { width: 10px; }</head><body></body></rml>", "bad2.rml")
                          .IsErr());
        CHECK(kSuite, ui.LoadDocumentFromMemory(ctx, "", "empty.rml").IsErr());
        CHECK(kSuite, ui.ApplyThemeStylesheet(ctx, docRes.Value(), "body { width: ", true).IsErr());
        UiFixedText<256> preserved{};
        CHECK(kSuite, ui.GetElementText(elRes.Value(), preserved).IsOk());
        CHECK(kSuite, preserved.View() == StringView(kSampleKoHangul, sizeof(kSampleKoHangul) - 1u));

        // Close document -> stale element handle immediately rejected
        CHECK(kSuite, ui.CloseDocument(ctx, docRes.Value()).IsOk());
        CHECK(kSuite, ui.SetElementText(elRes.Value(), "late").IsErr());

        // Consumer prepare failure rollback preserves live pointer press
        UiLocaleBridgeConsumer failConsumer(alloc, &ui, ctx, elRes.Value(), &server);
        CHECK(kSuite, server.AttachConsumer(99u, &failConsumer).IsOk());
        const uint64_t gBeforeFail = server.InteractionGeneration();
        CHECK(kSuite, server.PointerGate().PointerDown(7u, gBeforeFail, "btn_ok").IsOk());
        failConsumer.failNextPrepare = true;
        CHECK(kSuite, server.SetActiveLocale("zh-Hans-CN").IsErr());
        CHECK(kSuite, server.ActiveLocale().Tag() == "en-US");
        CHECK(kSuite, server.PointerGate().CaptureActive());
        CHECK(kSuite, server.PointerGate().PointerUp(7u, gBeforeFail, "btn_ok") == PointerReleaseResult::Clicked);
        server.DetachConsumer(99u);

        fp = FoldU64(fp, badM.Value().utf8Errors);
        fp = FoldU64(fp, uiAtlas->Stats().hostRasterizeFailureCount);
        fp = FoldStr(fp, preserved.View());

        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
        // Graphics2D cleans up via RAII destructor.
    }
    VerifyZeroLeaks(kSuite, heap);

    const uint64_t suiteChecks = g_checks - checksBefore;
    const uint64_t suiteFails = g_failures - failsBefore;
    if (suiteFails == 0u) {
        ++g_passedSuites;
        printf("PASS %s checks=%llu leaks=0 fp=%016llx\n", kSuite, static_cast<unsigned long long>(suiteChecks),
               static_cast<unsigned long long>(fp));
    }
    return fp;
}

// ============================================================================
// Suite 7: 400-Round Seeded Deterministic Cross-Subsystem Endurance Stress
// ============================================================================
uint64_t Suite7EnduranceDeterministicSeededStress() noexcept {
    static constexpr const char* kSuite = "ENDURANCE_DETERMINISTIC_SEEDED_STRESS";
    const uint64_t checksBefore = g_checks;
    const uint64_t failsBefore = g_failures;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap;
    {
        const AllocatorContext alloc = heap.Context();
        Pcg32 rng(UINT64_C(0x20261215000018E9), UINT64_C(0x9E3779B97F4A7C15));

        RhiFixture rhi{};
        CHECK(kSuite, rhi.Init(alloc));

        LocalizationServer server(alloc);
        CHECK(kSuite, SetupMultilingualServer(server));

        ReflectionPipelineHost* reflHost = CreateReflectionPipelineHost(alloc);
        CHECK(kSuite, reflHost != nullptr);

        StringInternTable internTable(alloc);

        DynamicGlyphAtlas atlas;
        GlyphAtlasConfig atlasCfg{};
        atlasCfg.pageWidth = 256u;
        atlasCfg.pageHeight = 256u;
        atlasCfg.maxPages = 2u;
        atlasCfg.paddingPx = 1u;
        CHECK(kSuite, atlas.Initialize(alloc, atlasCfg, rhi.device.Get()).IsOk());
        PolyglotCanvasHost host{};
        CanvasGlyphRasterizer canvasRast(GlyphRasterizerBackend::WebCanvasAdapter, 1.0f);
        canvasRast.SetHostCallback(&PolyglotCanvasCallback, &host);

        test::SyntheticRunHost runHost;
        UiSystem ui;
        UiSystemConfig uiCfg{};
        uiCfg.rasterizer = &runHost;
        uiCfg.allocator = alloc;
        uiCfg.device = rhi.device.Get();
        uiCfg.graphics2D = &rhi.g2d;
        uiCfg.atlasConfig.pageWidth = 512u;
        uiCfg.atlasConfig.pageHeight = 512u;
        uiCfg.atlasConfig.maxPages = 2u;
        CHECK(kSuite, ui.Initialize(uiCfg).IsOk());

        Result<UiContextHandle> ctxRes = ui.CreateContext("endure_ctx", 800, 600, 1.0f);
        CHECK(kSuite, ctxRes.IsOk());
        const UiContextHandle ctx = ctxRes.Value();
        CHECK(kSuite, ui.CreateDataModel(ctx, "hud").IsOk());
        CHECK(kSuite, ui.RegisterFieldText(ctx, "hud", "banner", "boot").IsOk());
        CHECK(kSuite, ui.RegisterFieldText(ctx, "hud", "btn_label", "Run").IsOk());
        CHECK(kSuite, ui.BindActionCallback(ctx, "hud", "on_confirm", 1u).IsOk());

        Result<UiDocumentHandle> docRes =
            ui.LoadDocumentFromMemory(ctx, StringView(kStressRmlDoc, sizeof(kStressRmlDoc) - 1u), "endure.rml");
        CHECK(kSuite, docRes.IsOk());
        const UiDocumentHandle doc = docRes.Value();
        CHECK(kSuite, ui.UpdateContext(ctx, 0.016).IsOk());
        Result<UiElementHandle> domBannerRes = ui.FindElementById(ctx, doc, "banner_dom");
        CHECK(kSuite, domBannerRes.IsOk());
        const UiElementHandle domBanner = domBannerRes.Value();

        const char* locales[8] = {"en-US", "zh-Hans-CN", "zh-Hant-HK", "ja-JP", "ko-KR", "ar-SA", "he-IL", "ru-RU"};
        const char* tokens[8] = {
            "\xE6\x98\x9F\xE8\xBE\xB0",                   // 星辰 (CJK BMP)
            "\xF0\xA0\xAE\xB7\xF0\xA0\x80\x80",           // 𠮷𠀀 (CJK Ext-B)
            "\xE3\x81\x8B\xE3\x82\x99",                   // が (Kana combining)
            "\xEC\x9A\xA9\xEC\x82\xAC",                   // 용사 (Hangul)
            "\xD9\x85\xD9\x8E\xD8\xB1\xD9\x92",           // مَرْ (Arabic Tashkeel)
            "\xD7\xA9\xD6\xB8\xD7\x81\xD7\x9C",           // שָׁל (Hebrew Niqqud)
            "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x92\xBB", // 👨‍💻 (Emoji ZWJ)
            "a\xCC\x82\xCC\xA3\xF0\x9F\x9A\x80",          // ậ🚀 (NFD + Emoji)
        };

        for (uint32_t step = 0u; step < 400u; ++step) {
            uint32_t locIdx = 0u;
            uint32_t tokA = 0u;
            uint32_t tokB = 0u;
            CHECK(kSuite, rng.NextBound(8u, locIdx));
            CHECK(kSuite, rng.NextBound(8u, tokA));
            CHECK(kSuite, rng.NextBound(8u, tokB));

            // 1. Foundation String assembly + interning
            String player(alloc);
            char numBuf[16]{};
            snprintf(numBuf, sizeof(numBuf), "%u", step);
            CHECK(kSuite, player.TryAssign(tokens[tokA]) && player.TryAppend("-") && player.TryAppend(tokens[tokB]) &&
                              player.TryAppend(numBuf));
            CHECK(kSuite, player.CheckUtf8().IsValid());
            StringName playerSn{};
            CHECK(kSuite, internTable.TryIntern(player.View(), playerSn));
            CHECK(kSuite, playerSn.View() == player.View());

            // 2. Localization switch & format
            CHECK(kSuite, server.SetActiveLocale(locales[locIdx]).IsOk());
            const LocArg locArgs[2] = {
                LocArg::FromString("player", player.View()),
                LocArg::FromInt("count", static_cast<int64_t>(step % 25u)),
            };
            Result<String> fmtRes = server.Format("hud.banner", Span<const LocArg>(locArgs, 2u));
            CHECK(kSuite, fmtRes.IsOk());
            const StringView formatted = fmtRes.Value().View();
            CHECK(kSuite, formatted.CheckUtf8().IsValid());

            // 3. Reflection Variant + ClassDB dispatch
            String reflectedStr(alloc);
            uint64_t reflChecks = 0u;
            CHECK(kSuite, DispatchReflectionBanner(reflHost, formatted, locales[locIdx],
                                                   static_cast<int64_t>(step), reflectedStr, reflChecks)
                              .IsOk());
            g_checks += reflChecks;
            CHECK(kSuite, reflectedStr.View() == formatted);

            // 5. DynamicGlyphAtlas burst resolution + dirty upload
            atlas.BeginFrame(static_cast<uint64_t>(step + 1u));
            Array<uint32_t> cps(alloc);
            CHECK(kSuite, VerifyUtf8RoundTripAndExtractCodepoints(alloc, reflectedStr.View(), cps));
            const uint16_t pxSz = (step % 3u == 0u) ? 14u : ((step % 3u == 1u) ? 20u : 26u);
            for (size_t c = 0u; c < cps.Size(); ++c) {
                GlyphKey gk{};
                gk.fontFamilyHash = 0x7007u;
                gk.codepoint = cps.Data()[c];
                gk.pixelSize = pxSz;
                gk.scaleMilli = 1000u;
                const AtlasGlyphEntry e = atlas.ResolveGlyph(gk, "EndureSans", canvasRast);
                CHECK(kSuite, gk.codepoint == 0x200Du ? e.advancePx == 0 : e.advancePx > 0);
            }
            if ((step % 4u) == 3u) {
                rhi::SubmissionToken tok{};
                CHECK(kSuite, atlas.FlushDirtyUploads(&tok).IsOk());
                if (tok.IsValid()) {
                    atlas.NotifyPageSubmitted(0u, tok);
                }
                rhi.device->CompleteAllSubmissions();
            }

            // 6. UI System update, measure, DOM readback & periodic render
            if (formatted.Size() < 128u) {
                CHECK(kSuite, ui.SetFieldText(ctx, "hud", "banner", formatted).IsOk());
            }
            CHECK(kSuite, ui.SetElementText(domBanner, formatted).IsOk());
            if ((step % 5u) == 0u) {
                CHECK(kSuite, ui.UpdateContext(ctx, 0.016).IsOk());
                UiFixedText<256> readBack{};
                CHECK(kSuite, ui.GetElementText(domBanner, readBack).IsOk());
                CHECK(kSuite, readBack.View() == formatted);
                if ((step % 25u) == 0u) {
                    CHECK(kSuite, ui.RenderContext(ctx).IsOk());
                }
            }

            fp = FoldStr(fp, formatted);
            fp = FoldU64(fp, static_cast<uint64_t>(cps.Size()));
        }

        rhi.device->CompleteAllSubmissions();
        CHECK(kSuite, GetReflectionHostUpdateCount(reflHost) == 400);
        CHECK(kSuite, VerifyTofuSlotIntact(atlas));
        const GlyphAtlasStats& ast = atlas.Stats();
        CHECK(kSuite, ast.placeholderFallbackCount ==
                          ast.missingCodepointCount + ast.hostRasterizeFailureCount + ast.atlasFullCount);
        fp = FoldU64(fp, ast.pagesEvicted);
        fp = FoldU64(fp, GetReflectionHostDigest(reflHost));

        CHECK(kSuite, runHost.runs > 0u && ui.GetAtlas()->Stats().hostRasterizeFailureCount == 0u);
        CHECK(kSuite, ui.GetAtlas()->Stats().atlasFullCount == 0u);
        CHECK(kSuite, ui.CloseDocument(ctx, doc).IsOk());
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        ui.Shutdown();
        atlas.Shutdown();
        DestroyReflectionPipelineHost(reflHost);
        // Graphics2D cleans up via RAII destructor.
    }
    VerifyZeroLeaks(kSuite, heap);

    const uint64_t suiteChecks = g_checks - checksBefore;
    const uint64_t suiteFails = g_failures - failsBefore;
    if (suiteFails == 0u) {
        ++g_passedSuites;
        printf("PASS %s checks=%llu leaks=0 fp=%016llx\n", kSuite, static_cast<unsigned long long>(suiteChecks),
               static_cast<unsigned long long>(fp));
    }
    return fp;
}

} // namespace

int main() {
    static constexpr uint64_t (*kSuites[])() noexcept = {
        Suite1PipelineEndToEndMultiScript,
        Suite2UnicodeTableReload,
        Suite3ReflectionVariantCowUnicodeStress,
        Suite4GlyphAtlasMultiScriptEvictionStress,
        Suite5UiRmlUiLocaleSwitchImeStress,
        Suite6CorruptionFailureRecoveryClosedLoop,
        Suite7EnduranceDeterministicSeededStress,
    };
    constexpr int kSuiteCount = sizeof(kSuites) / sizeof(kSuites[0]);
    uint64_t overallFp = kFnvOffset;
    for (const auto suite : kSuites) {
        overallFp = FoldU64(overallFp, suite());
    }

    printf("STRESS_UNICODE_I18N suites=%d/%d checks=%llu failures=%llu allocs=%llu/%llu leaks=%llu overall_fp=%016llx\n",
           g_passedSuites, kSuiteCount, static_cast<unsigned long long>(g_checks), static_cast<unsigned long long>(g_failures),
           static_cast<unsigned long long>(g_totalAllocs), static_cast<unsigned long long>(g_totalDeallocs),
           static_cast<unsigned long long>(g_totalLeaks), static_cast<unsigned long long>(overallFp));
    return (g_failures == 0u && g_passedSuites == kSuiteCount && g_totalLeaks == 0u) ? 0 : 1;
}
