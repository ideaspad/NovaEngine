// M4 Localization Bidi/Plural & Hot-Locale-Switch Stress Test Suite.
// Strictly zero-STL C++20; runs identically on Native x64 and Emscripten wasm32 (Release/ASan/UBSan).
//
// Coverage:
//   CASE-01: CLDR cardinal/ordinal plurals, parameter interpolation edges, markup escape,
//            capacity/nesting limits, and malformed format placeholder defense.
//   CASE-02: CJK + RTL/Bidi isolates + combining diacritics fallback chain & grapheme cluster
//            font fallback integrity + complex-text capability honesty.
//   CASE-03: Missing-key diagnostic (Dev) mode vs Release (Shipping) fallback mode distinction,
//            deduplicated telemetry counters, and corrupted preference safe fallback.
//   CASE-04: 100-round continuous multi-locale hot switching during active subscriptions &
//            consumers with rollback injection, pointer-capture invalidation, re-entrancy guard,
//            StringTable hot-reload stress, zero dangling StringViews, and deterministic SHA-256.

#include "loc_bidi_support.hpp"

#include <limits.h>
#include <math.h>

namespace {

using namespace nova;
using namespace nova::i18n;
using namespace nova::loc_bidi;

struct SuiteState {
    uint32_t casesPassed = 0;
    uint32_t totalChecks = 0;
    uint32_t failures = 0;
    uint32_t failedCases = 0;
    DigestRecorder globalDigest;
};

SuiteState g_suite{};
uint32_t g_caseChecks = 0;
uint32_t g_caseFailures = 0;

void CheckCond(bool ok, const char* expr, int line) noexcept {
    ++g_caseChecks;
    ++g_suite.totalChecks;
    if (!ok) {
        ++g_caseFailures;
        ++g_suite.failures;
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}

#define LOC_CHECK(expr) CheckCond(static_cast<bool>(expr), #expr, __LINE__)

void CheckTextEq(StringView actual, StringView expected, int line) noexcept {
    ++g_caseChecks;
    ++g_suite.totalChecks;
    if (actual != expected) {
        ++g_caseFailures;
        ++g_suite.failures;
        fprintf(stderr, "FAIL line %d: text mismatch\n  actual  ='%.*s' (%zu B)\n  expected='%.*s' (%zu B)\n",
                line, static_cast<int>(actual.Size()), actual.Data() ? actual.Data() : "", actual.Size(),
                static_cast<int>(expected.Size()), expected.Data() ? expected.Data() : "", expected.Size());
    }
}

#define LOC_TEXT(actual, expected) CheckTextEq((actual), (expected), __LINE__)

void CheckOk(Result<void> res, const char* expr, int line) noexcept {
    ++g_caseChecks;
    ++g_suite.totalChecks;
    if (!res) {
        ++g_caseFailures;
        ++g_suite.failures;
        const Error err = res.GetError();
        fprintf(stderr, "FAIL line %d: %s -> err=%u (%.*s: %.*s pos=%u)\n", line, expr,
                static_cast<unsigned>(err.code), static_cast<int>(err.sourceTag.Size()),
                err.sourceTag.Data() ? err.sourceTag.Data() : "", static_cast<int>(err.message.Size()),
                err.message.Data() ? err.message.Data() : "", err.position);
    }
}

#define LOC_OK(expr) CheckOk((expr), #expr, __LINE__)

template <class T>
bool CheckErrCode(const Result<T>& res, ErrorCode expectedCode, const char* expr, int line) noexcept {
    ++g_caseChecks;
    ++g_suite.totalChecks;
    if (res.IsOk()) {
        ++g_caseFailures;
        ++g_suite.failures;
        fprintf(stderr, "FAIL line %d: %s unexpectedly succeeded (expected err=%u)\n", line, expr,
                static_cast<unsigned>(expectedCode));
        return false;
    }
    if (res.Code() != expectedCode) {
        ++g_caseFailures;
        ++g_suite.failures;
        const Error err = res.GetError();
        fprintf(stderr, "FAIL line %d: %s err=%u (%.*s) != expected %u\n", line, expr,
                static_cast<unsigned>(err.code), static_cast<int>(err.message.Size()),
                err.message.Data() ? err.message.Data() : "", static_cast<unsigned>(expectedCode));
        return false;
    }
    return true;
}

#define LOC_ERR(expr, code) CheckErrCode((expr), (code), #expr, __LINE__)

template <class T>
T MustValue(Result<T> res, const char* expr, int line) noexcept {
    ++g_caseChecks;
    ++g_suite.totalChecks;
    if (!res) {
        ++g_caseFailures;
        ++g_suite.failures;
        const Error err = res.GetError();
        fprintf(stderr, "FATAL line %d: %s -> err=%u (%.*s: %.*s pos=%u)\n", line, expr,
                static_cast<unsigned>(err.code), static_cast<int>(err.sourceTag.Size()),
                err.sourceTag.Data() ? err.sourceTag.Data() : "", static_cast<int>(err.message.Size()),
                err.message.Data() ? err.message.Data() : "", err.position);
        exit(1);
    }
    return std::move(res.Value());
}

#define LOC_GET(expr) MustValue((expr), #expr, __LINE__)

// Runs a test case inside a dedicated HeapAllocator scope to guarantee 0 leaks per case.
using CaseFn = void (*)(AllocatorContext allocator, DigestRecorder& digest);

void RunCase(const char* caseId, const char* caseName, CaseFn fn) noexcept {
    g_caseChecks = 0;
    g_caseFailures = 0;
    DigestRecorder caseDigest;
    HeapAllocator heap;
    {
        fn(heap.Context(), caseDigest);
    }
    const size_t activeBlocks = heap.ActiveCount();
    const size_t activeBytes = heap.ActiveBytes();
    LOC_CHECK(activeBlocks == 0 && activeBytes == 0);
    if (activeBlocks != 0 || activeBytes != 0) {
        fprintf(stderr, "LEAK in %s (%s): blocks=%zu bytes=%zu\n", caseId, caseName, activeBlocks, activeBytes);
    }

    char shaHex[65]{};
    uint64_t fnv = 0;
    uint64_t records = 0;
    caseDigest.Finalize(shaHex, fnv, records);

    g_suite.globalDigest.RecordText(StringView(caseId), StringView(shaHex, 64));
    g_suite.globalDigest.RecordU64(StringView("fnv"), fnv);
    g_suite.globalDigest.RecordU64(StringView("records"), records);

    if (g_caseFailures == 0) {
        ++g_suite.casesPassed;
        printf("%s %s PASS checks=%u records=%llu fnv=%016llx sha256=%s leaks=0\n",
               caseId, caseName, g_caseChecks, static_cast<unsigned long long>(records),
               static_cast<unsigned long long>(fnv), shaHex);
    } else {
        ++g_suite.failedCases;
        printf("%s %s FAIL checks=%u failures=%u leaks_blocks=%zu leaks_bytes=%zu\n",
               caseId, caseName, g_caseChecks, g_caseFailures, activeBlocks, activeBytes);
    }
}

// ===========================================================================
// CASE-01: Plurals, parameter interpolation edges & malformed placeholder defense
// ===========================================================================
void Case01PluralsInterpolationMalformed(AllocatorContext allocator, DigestRecorder& digest) {
    // 1. Exhaustive CLDR cardinal & ordinal boundary tables across en, zh, ja, ko, ru, ar.
    struct PluralSample {
        const char* lang;
        int64_t count;
        bool ordinal;
        PluralCategory expected;
    };
    const PluralSample samples[] = {
        // English cardinal
        {"en", 0, false, PluralCategory::Other},
        {"en", 1, false, PluralCategory::One},
        {"en", 2, false, PluralCategory::Other},
        {"en", -1, false, PluralCategory::One},
        {"en", -2, false, PluralCategory::Other},
        {"en", 11, false, PluralCategory::Other},
        {"en", 21, false, PluralCategory::Other},
        {"en", INT64_MAX, false, PluralCategory::Other},
        {"en", INT64_MIN + 1, false, PluralCategory::Other},
        {"en", INT64_MIN, false, PluralCategory::Other},
        // English ordinal (1st, 2nd, 3rd, 4th, 11th..13th, 21st..23rd, 111th..113th, negatives)
        {"en", 0, true, PluralCategory::Other},
        {"en", 1, true, PluralCategory::One},
        {"en", 2, true, PluralCategory::Two},
        {"en", 3, true, PluralCategory::Few},
        {"en", 4, true, PluralCategory::Other},
        {"en", 11, true, PluralCategory::Other},
        {"en", 12, true, PluralCategory::Other},
        {"en", 13, true, PluralCategory::Other},
        {"en", 21, true, PluralCategory::One},
        {"en", 22, true, PluralCategory::Two},
        {"en", 23, true, PluralCategory::Few},
        {"en", 24, true, PluralCategory::Other},
        {"en", 101, true, PluralCategory::One},
        {"en", 102, true, PluralCategory::Two},
        {"en", 103, true, PluralCategory::Few},
        {"en", 111, true, PluralCategory::Other},
        {"en", 112, true, PluralCategory::Other},
        {"en", 113, true, PluralCategory::Other},
        {"en", -1, true, PluralCategory::One},
        {"en", -2, true, PluralCategory::Two},
        {"en", -3, true, PluralCategory::Few},
        {"en", -11, true, PluralCategory::Other},
        {"en", -21, true, PluralCategory::One},
        // CJK (zh/ja/ko -> always Other)
        {"zh", 0, false, PluralCategory::Other},
        {"zh", 1, false, PluralCategory::Other},
        {"zh", 2, false, PluralCategory::Other},
        {"zh", 1, true, PluralCategory::Other},
        {"ja", 0, false, PluralCategory::Other},
        {"ja", 1, false, PluralCategory::Other},
        {"ja", 2, false, PluralCategory::Other},
        {"ja", 1, true, PluralCategory::Other},
        {"ko", 0, false, PluralCategory::Other},
        {"ko", 1, false, PluralCategory::Other},
        {"ko", 2, false, PluralCategory::Other},
        {"ko", 1, true, PluralCategory::Other},
        // German cardinal & ordinal
        {"de", 0, false, PluralCategory::Other},
        {"de", 1, false, PluralCategory::One},
        {"de", 2, false, PluralCategory::Other},
        {"de", -1, false, PluralCategory::One},
        {"de", 1, true, PluralCategory::Other},
        // French cardinal (0..1 -> One, 1M -> Many) & ordinal (1 -> One)
        {"fr", 0, false, PluralCategory::One},
        {"fr", 1, false, PluralCategory::One},
        {"fr", 2, false, PluralCategory::Other},
        {"fr", 1000000, false, PluralCategory::Many},
        {"fr", 1, true, PluralCategory::One},
        {"fr", 2, true, PluralCategory::Other},
        // Spanish cardinal (1 -> One, 1M -> Many) & ordinal
        {"es", 0, false, PluralCategory::Other},
        {"es", 1, false, PluralCategory::One},
        {"es", 2, false, PluralCategory::Other},
        {"es", 1000000, false, PluralCategory::Many},
        {"es", 1, true, PluralCategory::Other},
        // Portuguese cardinal (0..1 -> One, 1M -> Many) & ordinal
        {"pt", 0, false, PluralCategory::One},
        {"pt", 1, false, PluralCategory::One},
        {"pt", 2, false, PluralCategory::Other},
        {"pt", 1000000, false, PluralCategory::Many},
        {"pt", 1, true, PluralCategory::Other},
        // Russian cardinal (4-class: one / few / many / other)
        {"ru", 0, false, PluralCategory::Many},
        {"ru", 1, false, PluralCategory::One},
        {"ru", 2, false, PluralCategory::Few},
        {"ru", 3, false, PluralCategory::Few},
        {"ru", 4, false, PluralCategory::Few},
        {"ru", 5, false, PluralCategory::Many},
        {"ru", 10, false, PluralCategory::Many},
        {"ru", 11, false, PluralCategory::Many},
        {"ru", 12, false, PluralCategory::Many},
        {"ru", 13, false, PluralCategory::Many},
        {"ru", 14, false, PluralCategory::Many},
        {"ru", 20, false, PluralCategory::Many},
        {"ru", 21, false, PluralCategory::One},
        {"ru", 22, false, PluralCategory::Few},
        {"ru", 24, false, PluralCategory::Few},
        {"ru", 25, false, PluralCategory::Many},
        {"ru", 100, false, PluralCategory::Many},
        {"ru", 101, false, PluralCategory::One},
        {"ru", 102, false, PluralCategory::Few},
        {"ru", 111, false, PluralCategory::Many},
        {"ru", 112, false, PluralCategory::Many},
        {"ru", 121, false, PluralCategory::One},
        {"ru", -1, false, PluralCategory::One},
        {"ru", -2, false, PluralCategory::Few},
        {"ru", -5, false, PluralCategory::Many},
        {"ru", -11, false, PluralCategory::Many},
        {"ru", -21, false, PluralCategory::One},
        {"ru", INT64_MIN, false, PluralCategory::Many},
        {"ru", 1, true, PluralCategory::Other},
        // Arabic cardinal (full 6-class: zero / one / two / few / many / other)
        {"ar", 0, false, PluralCategory::Zero},
        {"ar", 1, false, PluralCategory::One},
        {"ar", 2, false, PluralCategory::Two},
        {"ar", 3, false, PluralCategory::Few},
        {"ar", 4, false, PluralCategory::Few},
        {"ar", 10, false, PluralCategory::Few},
        {"ar", 11, false, PluralCategory::Many},
        {"ar", 12, false, PluralCategory::Many},
        {"ar", 20, false, PluralCategory::Many},
        {"ar", 99, false, PluralCategory::Many},
        {"ar", 100, false, PluralCategory::Other},
        {"ar", 101, false, PluralCategory::Other},
        {"ar", 102, false, PluralCategory::Other},
        {"ar", 103, false, PluralCategory::Few},
        {"ar", 110, false, PluralCategory::Few},
        {"ar", 111, false, PluralCategory::Many},
        {"ar", 199, false, PluralCategory::Many},
        {"ar", 200, false, PluralCategory::Other},
        {"ar", 203, false, PluralCategory::Few},
        {"ar", 211, false, PluralCategory::Many},
        {"ar", 1000, false, PluralCategory::Other},
        {"ar", -1, false, PluralCategory::One},
        {"ar", -2, false, PluralCategory::Two},
        {"ar", -3, false, PluralCategory::Few},
        {"ar", -11, false, PluralCategory::Many},
        {"ar", -100, false, PluralCategory::Other},
        {"ar", INT64_MIN, false, PluralCategory::Few},
        {"ar", 1, true, PluralCategory::Other},
    };
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
        const PluralSample& s = samples[i];
        const PluralCategory actual = SelectPluralCategory(StringView(s.lang), s.count, s.ordinal);
        LOC_CHECK(actual == s.expected);
        digest.RecordU64(StringView("plural_cat"), static_cast<uint64_t>(actual));
    }

    // 2. Full Arabic 6-class & Russian 4-class compiled messages with # substitution.
    auto arMsg = LOC_GET(CompiledMessage::Compile(
        allocator,
        StringView("{count, plural, zero {no items (0)} one {one item (#)} two {two items (#)} "
                   "few {few items (#)} many {many items (#)} other {other items (#)}}")));
    const int64_t arCounts[] = {0, 1, 2, 3, 10, 11, 99, 100, 103, 111, 200};
    const char* arExpected[] = {
        "no items (0)", "one item (1)", "two items (2)", "few items (3)", "few items (10)",
        "many items (11)", "many items (99)", "other items (100)", "few items (103)",
        "many items (111)", "other items (200)",
    };
    for (size_t i = 0; i < sizeof(arCounts) / sizeof(arCounts[0]); ++i) {
        const LocArg args[1] = {LocArg::FromInt("count", arCounts[i])};
        auto out = LOC_GET(arMsg.FormatLanguage("ar", Span<const LocArg>(args, 1), allocator));
        LOC_TEXT(out.View(), StringView(arExpected[i]));
        digest.RecordText(StringView("ar_plural"), out.View());
    }

    // 3. Reordered named parameters, repeated reference, escaped braces, and nested plural+select+ordinal.
    auto nestedMsg = LOC_GET(CompiledMessage::Compile(
        allocator,
        StringView("{{ {role, select, admin {ADM:{actor}} other {USR:{actor}}} -> "
                   "{rank, selectordinal, one {#st} two {#nd} few {#rd} other {#th}} "
                   "({count, plural, one {# pt for {actor}} other {# pts for {actor}}}) }}")));
    {
        const LocArg args[4] = {
            LocArg::FromInt("count", 1),
            LocArg::FromString("actor", "Kira"),
            LocArg::FromString("role", "admin"),
            LocArg::FromInt("rank", 23),
        };
        auto out = LOC_GET(nestedMsg.FormatLanguage("en", Span<const LocArg>(args, 4), allocator));
        LOC_TEXT(out.View(), "{ ADM:Kira -> 23rd (1 pt for Kira) }");
        digest.RecordText(StringView("nested_1"), out.View());
    }
    {
        // Unused extra argument tolerated; select falls back to `other` on unknown selector value.
        const LocArg args[5] = {
            LocArg::FromInt("count", 12),
            LocArg::FromString("actor", "Ren"),
            LocArg::FromString("role", "guest"),
            LocArg::FromInt("rank", 12),
            LocArg::FromString("unused_extra", "ignored"),
        };
        auto out = LOC_GET(nestedMsg.FormatLanguage("en", Span<const LocArg>(args, 5), allocator));
        LOC_TEXT(out.View(), "{ USR:Ren -> 12th (12 pts for Ren) }");
        digest.RecordText(StringView("nested_2"), out.View());
    }

    // 4. Numeric formatting edge cases: INT64_MIN, INT64_MAX, -0.0, decimals, NaN/Inf, >9e15 guard.
    auto numMsg = LOC_GET(CompiledMessage::Compile(allocator, StringView("n={v, number} raw={v}")));
    {
        const LocArg aMin[1] = {LocArg::FromInt("v", INT64_MIN)};
        auto outMin = LOC_GET(numMsg.FormatLanguage("en", Span<const LocArg>(aMin, 1), allocator));
        LOC_TEXT(outMin.View(), "n=-9223372036854775808 raw=-9223372036854775808");
        digest.RecordText(StringView("num_min"), outMin.View());

        const LocArg aMax[1] = {LocArg::FromInt("v", INT64_MAX)};
        auto outMax = LOC_GET(numMsg.FormatLanguage("en", Span<const LocArg>(aMax, 1), allocator));
        LOC_TEXT(outMax.View(), "n=9223372036854775807 raw=9223372036854775807");
        digest.RecordText(StringView("num_max"), outMax.View());

        const LocArg aNegZero[1] = {LocArg::FromFloat("v", -0.0)};
        auto outNegZero = LOC_GET(numMsg.FormatLanguage("en", Span<const LocArg>(aNegZero, 1), allocator));
        LOC_TEXT(outNegZero.View(), "n=0 raw=0");
        digest.RecordText(StringView("num_neg0"), outNegZero.View());

        const LocArg aDec[1] = {LocArg::FromFloat("v", -12.35)};
        auto outDec = LOC_GET(numMsg.FormatLanguage("en", Span<const LocArg>(aDec, 1), allocator));
        LOC_TEXT(outDec.View(), "n=-12.35 raw=-12.35");
        digest.RecordText(StringView("num_dec"), outDec.View());

        const LocArg aRound[1] = {LocArg::FromFloat("v", 1.999)};
        auto outRound = LOC_GET(numMsg.FormatLanguage("en", Span<const LocArg>(aRound, 1), allocator));
        LOC_TEXT(outRound.View(), "n=2 raw=2");
        digest.RecordText(StringView("num_round"), outRound.View());

        const double nanVal = static_cast<double>(NAN);
        const double infVal = static_cast<double>(INFINITY);
        const LocArg aNan[1] = {LocArg::FromFloat("v", nanVal)};
        auto outNan = LOC_GET(numMsg.FormatLanguage("en", Span<const LocArg>(aNan, 1), allocator));
        LOC_TEXT(outNan.View(), "n=NaN raw=NaN");
        digest.RecordText(StringView("num_nan"), outNan.View());

        const LocArg aInf[1] = {LocArg::FromFloat("v", infVal)};
        auto outInf = LOC_GET(numMsg.FormatLanguage("en", Span<const LocArg>(aInf, 1), allocator));
        LOC_TEXT(outInf.View(), "n=NaN raw=NaN");
        digest.RecordText(StringView("num_inf"), outInf.View());

        const LocArg aHuge[1] = {LocArg::FromFloat("v", 1.0e16)};
        auto resHuge = numMsg.FormatLanguage("en", Span<const LocArg>(aHuge, 1), allocator);
        LOC_ERR(resHuge, ErrorCode::OutOfMemory);
    }

    // Float passed to plural selector: decimal CLDR rules (1.0 -> one, 1.5 -> other in en/de/es/ru/ar, one in fr/pt).
    auto floatPlural = LOC_GET(CompiledMessage::Compile(
        allocator, StringView("{x, plural, one {single=#} other {multi=#}}")));
    {
        const LocArg f1[1] = {LocArg::FromFloat("x", 1.0)};
        LOC_TEXT(LOC_GET(floatPlural.FormatLanguage("en", Span<const LocArg>(f1, 1), allocator)).View(), "single=1");
        const LocArg f15[1] = {LocArg::FromFloat("x", 1.5)};
        LOC_TEXT(LOC_GET(floatPlural.FormatLanguage("en", Span<const LocArg>(f15, 1), allocator)).View(), "multi=1.5");
        LOC_TEXT(LOC_GET(floatPlural.FormatLanguage("de", Span<const LocArg>(f15, 1), allocator)).View(), "multi=1.5");
        LOC_TEXT(LOC_GET(floatPlural.FormatLanguage("es", Span<const LocArg>(f15, 1), allocator)).View(), "multi=1.5");
        LOC_TEXT(LOC_GET(floatPlural.FormatLanguage("fr", Span<const LocArg>(f15, 1), allocator)).View(), "single=1.5");
        LOC_TEXT(LOC_GET(floatPlural.FormatLanguage("pt", Span<const LocArg>(f15, 1), allocator)).View(), "single=1.5");
        const LocArg f2[1] = {LocArg::FromFloat("x", 2.5)};
        LOC_TEXT(LOC_GET(floatPlural.FormatLanguage("en", Span<const LocArg>(f2, 1), allocator)).View(), "multi=2.5");
        LOC_TEXT(LOC_GET(floatPlural.FormatLanguage("fr", Span<const LocArg>(f2, 1), allocator)).View(), "multi=2.5");
        const LocArg fNan[1] = {LocArg::FromFloat("x", static_cast<double>(NAN))};
        LOC_TEXT(LOC_GET(floatPlural.FormatLanguage("en", Span<const LocArg>(fNan, 1), allocator)).View(), "multi=NaN");
    }

    // Exact match =N rules (integer, negative, decimal) take precedence over CLDR categories.
    auto exactMsg = LOC_GET(CompiledMessage::Compile(
        allocator,
        StringView("{n, plural, =0 {zero-exact} =1 {one-exact} =-1 {neg-exact} =1.5 {half-exact} one {cat-one:#} other {cat-other:#}}")));
    {
        const LocArg a0[1] = {LocArg::FromInt("n", 0)};
        const LocArg a1[1] = {LocArg::FromInt("n", 1)};
        const LocArg a1f[1] = {LocArg::FromFloat("n", 1.0)};
        const LocArg an1[1] = {LocArg::FromInt("n", -1)};
        const LocArg a15[1] = {LocArg::FromFloat("n", 1.5)};
        const LocArg a05[1] = {LocArg::FromFloat("n", 0.5)};
        const LocArg a3[1] = {LocArg::FromInt("n", 3)};
        LOC_TEXT(LOC_GET(exactMsg.FormatLanguage("en", Span<const LocArg>(a0, 1), allocator)).View(), "zero-exact");
        LOC_TEXT(LOC_GET(exactMsg.FormatLanguage("fr", Span<const LocArg>(a0, 1), allocator)).View(), "zero-exact");
        LOC_TEXT(LOC_GET(exactMsg.FormatLanguage("ar", Span<const LocArg>(a0, 1), allocator)).View(), "zero-exact");
        LOC_TEXT(LOC_GET(exactMsg.FormatLanguage("en", Span<const LocArg>(a1, 1), allocator)).View(), "one-exact");
        LOC_TEXT(LOC_GET(exactMsg.FormatLanguage("en", Span<const LocArg>(a1f, 1), allocator)).View(), "one-exact");
        LOC_TEXT(LOC_GET(exactMsg.FormatLanguage("en", Span<const LocArg>(an1, 1), allocator)).View(), "neg-exact");
        LOC_TEXT(LOC_GET(exactMsg.FormatLanguage("en", Span<const LocArg>(a15, 1), allocator)).View(), "half-exact");
        LOC_TEXT(LOC_GET(exactMsg.FormatLanguage("fr", Span<const LocArg>(a05, 1), allocator)).View(), "cat-one:0.5");
        LOC_TEXT(LOC_GET(exactMsg.FormatLanguage("en", Span<const LocArg>(a3, 1), allocator)).View(), "cat-other:3");
        digest.RecordText(StringView("exact_0"), "zero-exact");
        digest.RecordText(StringView("exact_15"), "half-exact");
    }

    // 5. RML/HTML markup injection defense inside direct args, select, and plural branches.
    auto xssMsg = LOC_GET(CompiledMessage::Compile(
        allocator,
        StringView("{kind, select, chat {{user}: {body}} other {[{user}] {body}}} "
                   "({n, plural, one {# msg from {user}} other {# msgs from {user}}})")));
    {
        const LocArg args[4] = {
            LocArg::FromString("kind", "chat"),
            LocArg::FromString("user", "<img src=\"x\" onerror='eval(1)'>&"),
            LocArg::FromString("body", "<script>alert(\"rml\")</script>"),
            LocArg::FromInt("n", 1),
        };
        auto escaped = LOC_GET(xssMsg.FormatLanguage("en", Span<const LocArg>(args, 4), allocator));
        LOC_CHECK(!ContainsSubstr(escaped.View(), "<script>"));
        LOC_CHECK(!ContainsSubstr(escaped.View(), "<img"));
        LOC_CHECK(ContainsSubstr(escaped.View(), "&lt;script&gt;alert(&quot;rml&quot;)&lt;/script&gt;"));
        LOC_CHECK(ContainsSubstr(escaped.View(), "&lt;img src=&quot;x&quot; onerror=&#39;eval(1)&#39;&gt;&amp;"));
        digest.RecordText(StringView("markup_escape"), escaped.View());
    }

    // 6. Nesting depth boundary (4 succeeds, 5 rejected) & capacity boundaries.
    const char* depth4 =
        "{a, select, other {{b, select, other {{c, select, other {{d, select, other {ok}}}}}}}}";
    const char* depth5 =
        "{a, select, other {{b, select, other {{c, select, other {{d, select, other {{e, select, other {no}}}}}}}}}}";
    {
        auto ok4 = LOC_GET(CompiledMessage::Compile(allocator, StringView(depth4)));
        const LocArg args4[4] = {
            LocArg::FromString("a", "x"),
            LocArg::FromString("b", "x"),
            LocArg::FromString("c", "x"),
            LocArg::FromString("d", "x"),
        };
        LOC_TEXT(LOC_GET(ok4.FormatLanguage("en", Span<const LocArg>(args4, 4), allocator)).View(), "ok");
        LOC_ERR(CompiledMessage::Compile(allocator, StringView(depth5)), ErrorCode::OutOfCapacity);
    }

    // Pattern exceeding kMaxOwnedBytes (4096).
    {
        String hugePattern(allocator);
        for (uint32_t i = 0; i <= CompiledMessage::kMaxOwnedBytes; ++i) {
            LOC_CHECK(hugePattern.TryAppend(StringView("a")));
        }
        LOC_ERR(CompiledMessage::Compile(allocator, hugePattern.View()), ErrorCode::SizeOverflow);
    }

    // Node count > kMaxNodes (32): 33 alternating placeholders & literals.
    {
        String manyNodes(allocator);
        for (uint32_t i = 0; i < 20; ++i) {
            LOC_CHECK(manyNodes.TryAppend(StringView("x{a}")));
        }
        LOC_ERR(CompiledMessage::Compile(allocator, manyNodes.View()), ErrorCode::OutOfCapacity);
    }

    // Branch count > 8 per single select node.
    {
        const char* tooManyBranches =
            "{k, select, b1 {1} b2 {2} b3 {3} b4 {4} b5 {5} b6 {6} b7 {7} b8 {8} other {9}}";
        LOC_ERR(CompiledMessage::Compile(allocator, StringView(tooManyBranches)), ErrorCode::OutOfCapacity);
    }

    // ArgSchema limits (8 allowed, 9th rejected, duplicate rejected, bad identifier rejected).
    {
        ArgSchema schema{};
        const char* names[8] = {"a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7"};
        for (int i = 0; i < 8; ++i) {
            LOC_OK(schema.Add(allocator, StringView(names[i]), ArgumentType::String));
        }
        LOC_ERR(schema.Add(allocator, StringView("a0"), ArgumentType::String), ErrorCode::DuplicateKey);
        LOC_ERR(schema.Add(allocator, StringView("a8"), ArgumentType::String), ErrorCode::OutOfCapacity);
        LOC_ERR(schema.Add(allocator, StringView("1bad"), ArgumentType::String), ErrorCode::InvalidArgument);
    }

    // 7. Malformed format placeholder defense matrix.
    struct BadPattern {
        const char* pattern;
        ErrorCode expected;
        uint32_t expectedPos;
    };
    const BadPattern badPatterns[] = {
        {"{}", ErrorCode::InvalidEncoding, 0},
        {"{   }", ErrorCode::InvalidEncoding, 0},
        {"hello {name", ErrorCode::InvalidEncoding, 6},
        {"hello } world", ErrorCode::InvalidEncoding, 6},
        {"}", ErrorCode::InvalidEncoding, 0},
        {"{123}", ErrorCode::InvalidEncoding, 0},
        {"{!bad}", ErrorCode::InvalidEncoding, 0},
        {"{name extra}", ErrorCode::InvalidEncoding, 0},
        {"{n, number, extra}", ErrorCode::InvalidEncoding, 0},
        {"{n, number", ErrorCode::InvalidEncoding, 0},
        {"{x, currency}", ErrorCode::InvalidEncoding, 0},
        {"{x, eval, a {b} other {c}}", ErrorCode::InvalidEncoding, 0},
        {"{n, plural}", ErrorCode::InvalidEncoding, 0},
        {"{n, plural, one {#}}", ErrorCode::InvalidArgument, 0},
        {"{n, selectordinal, one {#st}}", ErrorCode::InvalidArgument, 0},
        {"{g, select, m {he} f {she}}", ErrorCode::InvalidArgument, 0},
        {"{n, plural, single {#} other {#}}", ErrorCode::InvalidArgument, 0},
        {"{n, plural, =abc {none} other {#}}", ErrorCode::InvalidEncoding, 0},
        {"{n, plural, = {none} other {#}}", ErrorCode::InvalidEncoding, 0},
        {"{n, plural, =1. {none} other {#}}", ErrorCode::InvalidEncoding, 0},
        {"{n, plural, =0 {a} =0.0 {b} other {c}}", ErrorCode::InvalidArgument, 0},
        {"{n, plural, one {a} one {b} other {c}}", ErrorCode::InvalidArgument, 0},
        {"{g, select, m {a} m {b} other {c}}", ErrorCode::InvalidArgument, 0},
        {"{n, plural, other }", ErrorCode::InvalidEncoding, 0},
        {"{n, plural, other {unclosed}", ErrorCode::InvalidEncoding, 0},
        {"{n, plural, other {ok}", ErrorCode::InvalidEncoding, 0},
        {"prefix {n, plural, one {#} other {#", ErrorCode::InvalidEncoding, 7},
    };
    for (size_t i = 0; i < sizeof(badPatterns) / sizeof(badPatterns[0]); ++i) {
        auto res = CompiledMessage::Compile(allocator, StringView(badPatterns[i].pattern));
        if (LOC_ERR(res, badPatterns[i].expected)) {
            LOC_CHECK(res.GetError().position == badPatterns[i].expectedPos);
            digest.RecordU64(StringView("bad_pat_pos"), res.GetError().position);
        }
    }

    // 8. Schema compile-time mismatches & runtime selector/missing-arg mismatches.
    {
        ArgSchema schema{};
        LOC_OK(schema.Add(allocator, "player", ArgumentType::String));
        LOC_OK(schema.Add(allocator, "count", ArgumentType::Number));

        LOC_ERR(CompiledMessage::Compile(allocator, StringView("{ghost}"), &schema), ErrorCode::InvalidArgument);
        LOC_ERR(CompiledMessage::Compile(allocator, StringView("{player, number}"), &schema),
                ErrorCode::InvalidArgument);
        LOC_ERR(CompiledMessage::Compile(allocator, StringView("{player, plural, other {#}}"), &schema),
                ErrorCode::InvalidArgument);
        LOC_ERR(CompiledMessage::Compile(allocator, StringView("{player, selectordinal, other {#}}"), &schema),
                ErrorCode::InvalidArgument);
        LOC_ERR(CompiledMessage::Compile(allocator, StringView("{count, select, other {x}}"), &schema),
                ErrorCode::InvalidArgument);

        auto good = LOC_GET(CompiledMessage::Compile(
            allocator, StringView("Hi {player}: {count, plural, one {#} other {#}}"), &schema));
        // Missing `count` at byte offset 13
        const LocArg onlyPlayer[1] = {LocArg::FromString("player", "A")};
        auto missCount = good.FormatLanguage("en", Span<const LocArg>(onlyPlayer, 1), allocator);
        if (LOC_ERR(missCount, ErrorCode::InvalidArgument)) {
            LOC_CHECK(missCount.GetError().position == 13);
        }
        // Wrong runtime type for plural selector (string instead of number)
        const LocArg badType[2] = {
            LocArg::FromString("player", "A"),
            LocArg::FromString("count", "not_a_number"),
        };
        LOC_ERR(good.FormatLanguage("en", Span<const LocArg>(badType, 2), allocator), ErrorCode::InvalidArgument);

        auto numOnly = LOC_GET(CompiledMessage::Compile(allocator, StringView("{count, number}"), &schema));
        const LocArg strForNum[1] = {LocArg::FromString("count", "42")};
        LOC_ERR(numOnly.FormatLanguage("en", Span<const LocArg>(strForNum, 1), allocator), ErrorCode::InvalidArgument);

        auto selOnly = LOC_GET(CompiledMessage::Compile(allocator, StringView("{player, select, a {A} other {B}}"), &schema));
        const LocArg intForSel[1] = {LocArg::FromInt("player", 7)};
        LOC_ERR(selOnly.FormatLanguage("en", Span<const LocArg>(intForSel, 1), allocator), ErrorCode::InvalidArgument);
    }

    // 9. Invalid UTF-8 & embedded NUL defense in CompiledMessage & StringTable.
    {
        const char overlong[] = {'a', '\xC0', '\xAF', 'b'};
        const char surrogate[] = {'a', '\xED', '\xA0', '\x80', 'b'};
        const char outOfRange[] = {'a', '\xF4', '\x90', '\x80', '\x80'};
        const char truncated[] = {'a', '\xE4', '\xB8'};
        const char embeddedNul[] = {'a', '\0', 'b'};

        LOC_ERR(CompiledMessage::Compile(allocator, StringView(overlong, sizeof(overlong))),
                ErrorCode::InvalidEncoding);
        LOC_ERR(CompiledMessage::Compile(allocator, StringView(surrogate, sizeof(surrogate))),
                ErrorCode::InvalidEncoding);
        LOC_ERR(CompiledMessage::Compile(allocator, StringView(outOfRange, sizeof(outOfRange))),
                ErrorCode::InvalidEncoding);
        LOC_ERR(CompiledMessage::Compile(allocator, StringView(truncated, sizeof(truncated))),
                ErrorCode::InvalidEncoding);
        LOC_ERR(CompiledMessage::Compile(allocator, StringView(embeddedNul, sizeof(embeddedNul))),
                ErrorCode::InvalidEncoding);

        LOC_ERR(StringTable::ParseCsv(allocator, StringView(overlong, sizeof(overlong))),
                ErrorCode::InvalidEncoding);
        LOC_ERR(StringTable::ParseJson(allocator, StringView(truncated, sizeof(truncated))),
                ErrorCode::InvalidEncoding);
    }
}

// ===========================================================================
// CASE-02: CJK + RTL/Bidi + Combining Diacritics & Fallback Chain Verification
// ===========================================================================
class MockComplexHost final : public IComplexTextHost {
public:
    MockComplexHost(bool shaping, bool bidi, const char* shapingName, const char* bidiName) noexcept
        : m_shaping(shaping), m_bidi(bidi), m_shapingName(shapingName), m_bidiName(bidiName) {}
    bool HasShaping() const noexcept override { return m_shaping; }
    bool HasBidi() const noexcept override { return m_bidi; }
    StringView ShapingBackend() const noexcept override { return StringView(m_shapingName); }
    StringView BidiBackend() const noexcept override { return StringView(m_bidiName); }

private:
    bool m_shaping;
    bool m_bidi;
    const char* m_shapingName;
    const char* m_bidiName;
};

void Case02CjkRtlBidiCombiningFallback(AllocatorContext allocator, DigestRecorder& digest) {
    // 1. BCP-47 parsing & RTL flags for CJK, RTL, and diacritic-heavy locales.
    struct LocaleExpect {
        const char* input;
        const char* canonical;
        const char* script;
        const char* region;
        bool rtl;
    };
    const LocaleExpect locales[] = {
        {"zh-hans-cn", "zh-Hans-CN", "Hans", "CN", false},
        {"ZH-HANT-HK", "zh-Hant-HK", "Hant", "HK", false},
        {"ja-jp", "ja-JP", "", "JP", false},
        {"KO-kr", "ko-KR", "", "KR", false},
        {"ar-sa", "ar-SA", "", "SA", true},
        {"ar-eg", "ar-EG", "", "EG", true},
        {"ar-arab-sa", "ar-Arab-SA", "Arab", "SA", true},
        {"he-il", "he-IL", "", "IL", true},
        {"fa-ir", "fa-IR", "", "IR", true},
        {"ur-pk", "ur-PK", "", "PK", true},
        {"ug-cn", "ug-CN", "", "CN", true},
        {"vi-vn", "vi-VN", "", "VN", false},
        {"fr-ca", "fr-CA", "", "CA", false},
        {"es-419", "es-419", "", "419", false},
    };
    for (size_t i = 0; i < sizeof(locales) / sizeof(locales[0]); ++i) {
        auto parsed = LOC_GET(ParseLocaleId(allocator, StringView(locales[i].input)));
        LOC_TEXT(parsed.Tag(), StringView(locales[i].canonical));
        LOC_TEXT(parsed.script.View(), StringView(locales[i].script));
        LOC_TEXT(parsed.region.View(), StringView(locales[i].region));
        LOC_CHECK(parsed.isRtl == locales[i].rtl);
        digest.RecordText(StringView("bcp47"), parsed.Tag());
        digest.RecordU64(StringView("is_rtl"), parsed.isRtl ? 1u : 0u);
    }

    // Reject invalid BCP-47 tags.
    const char* badTags[] = {"", "z", "zh_Hans", "zh-CN-Hans", "ar--SA", "zh-Hans-CN-extra", "en-12", "en-ABCD-EFG"};
    for (size_t i = 0; i < sizeof(badTags) / sizeof(badTags[0]); ++i) {
        LOC_ERR(ParseLocaleId(allocator, StringView(badTags[i])), ErrorCode::InvalidEncoding);
    }

    // 2. Fallback graph safety: cycle detection & max depth > 8 rejection & diamond DAG dedup.
    {
        LocaleFallbackGraph cycleGraph(allocator);
        LOC_OK(cycleGraph.AddLocale("ar-EG"));
        LOC_OK(cycleGraph.AddLocale("ar-SA"));
        LOC_OK(cycleGraph.AddLocale("ar"));
        LOC_OK(cycleGraph.AddFallback("ar-EG", "ar-SA"));
        LOC_OK(cycleGraph.AddFallback("ar-SA", "ar"));
        LOC_OK(cycleGraph.AddFallback("ar", "ar-EG"));
        LOC_ERR(cycleGraph.Build(), ErrorCode::CyclicDependency);

        LocaleFallbackGraph deepGraph(allocator);
        const char* chainNodes[10] = {"aa", "bb", "cc", "dd", "ee", "ff", "gg", "hh", "ii", "jj"};
        for (int i = 0; i < 10; ++i) {
            LOC_OK(deepGraph.AddLocale(chainNodes[i]));
        }
        for (int i = 0; i < 9; ++i) {
            LOC_OK(deepGraph.AddFallback(chainNodes[i], chainNodes[i + 1]));
        }
        LOC_ERR(deepGraph.Build(), ErrorCode::Overflow);

        // Diamond DAG: zh-Hant-HK -> zh-Hant-TW -> zh-Hant -> en-US AND zh-Hant-HK -> zh-Hant
        LocaleFallbackGraph diamond(allocator);
        LOC_OK(diamond.AddLocale("zh-Hant-HK"));
        LOC_OK(diamond.AddLocale("zh-Hant-TW"));
        LOC_OK(diamond.AddLocale("zh-Hant"));
        LOC_OK(diamond.AddLocale("en-US"));
        LOC_OK(diamond.AddFallback("zh-Hant-HK", "zh-Hant-TW"));
        LOC_OK(diamond.AddFallback("zh-Hant-HK", "zh-Hant"));
        LOC_OK(diamond.AddFallback("zh-Hant-TW", "zh-Hant"));
        LOC_OK(diamond.AddFallback("zh-Hant", "en-US"));
        LOC_OK(diamond.Build());
        Array<String> resolved(allocator);
        LOC_OK(diamond.ResolveChain("zh-Hant-HK", resolved));
        LOC_CHECK(resolved.Size() == 4);
        LOC_TEXT(resolved.Data()[0].View(), "zh-Hant-HK");
        LOC_TEXT(resolved.Data()[1].View(), "zh-Hant-TW");
        LOC_TEXT(resolved.Data()[2].View(), "zh-Hant");
        LOC_TEXT(resolved.Data()[3].View(), "en-US");
    }

    // 3. Multi-script LocalizationServer verifying CJK isolation (Hant never blindly hits Hans),
    //    RTL fallback chains, mixed BiDi isolates, and combining diacritics round-trip.
    auto serverPtr = MakeUnique<LocalizationServer>(allocator, allocator);
    LOC_CHECK(static_cast<bool>(serverPtr));
    LocalizationServer& server = *serverPtr;

    const char* nodes[] = {
        "en-US", "zh-Hans-CN", "zh-Hans", "zh-Hant-HK", "zh-Hant",
        "ja-JP", "ja", "ko-KR", "ko", "ar-EG", "ar-SA", "ar", "he-IL", "he", "vi-VN",
    };
    for (size_t i = 0; i < sizeof(nodes) / sizeof(nodes[0]); ++i) {
        LOC_OK(server.AddLocaleNode(nodes[i]));
    }
    // Explicit script-safe fallback edges (zh-Hant-HK -> zh-Hant -> en-US; NEVER blindly to zh-Hans)
    LOC_OK(server.AddFallbackEdge("zh-Hans-CN", "zh-Hans"));
    LOC_OK(server.AddFallbackEdge("zh-Hans", "en-US"));
    LOC_OK(server.AddFallbackEdge("zh-Hant-HK", "zh-Hant"));
    LOC_OK(server.AddFallbackEdge("zh-Hant", "en-US"));
    LOC_OK(server.AddFallbackEdge("ja-JP", "ja"));
    LOC_OK(server.AddFallbackEdge("ja", "en-US"));
    LOC_OK(server.AddFallbackEdge("ko-KR", "ko"));
    LOC_OK(server.AddFallbackEdge("ko", "en-US"));
    LOC_OK(server.AddFallbackEdge("ar-EG", "ar-SA"));
    LOC_OK(server.AddFallbackEdge("ar-SA", "ar"));
    LOC_OK(server.AddFallbackEdge("ar", "en-US"));
    LOC_OK(server.AddFallbackEdge("he-IL", "he"));
    LOC_OK(server.AddFallbackEdge("he", "en-US"));
    LOC_OK(server.AddFallbackEdge("vi-VN", "en-US"));
    LOC_OK(server.BuildFallbackGraph());

    // String tables loaded via both CSV (with UTF-8 BOM) and structured JSON (with \uXXXX escapes).
    const char* kEnCsv =
        "\xEF\xBB\xBFkey,text,args,note\n"
        "ui.title,Nova Engine,,root\n"
        "fallback.en_only,\"EN Base: {count, plural, one {# item} other {# items}}\",count:number,\n"
        "diacritic.nfd,\"Cafe\xCC\x81 na\xCC\x88ive Z\xCC\x81\xCC\xA7\xCC\x88\",,combining\n";

    // zh-Hans has hans.only (must NOT be visible from zh-Hant-HK!)
    const char* kZhHansCsv =
        "key,text,args,note\n"
        "ui.title,新星引擎（简体）,,\n"
        "hans.only,仅简体可见,,\n"
        "cjk.extb,\"汉字扩展\xF0\xA0\x80\x80与玩家 {player}\",player:string,\n";

    // zh-Hant has Traditional Chinese
    const char* kZhHantCsv =
        "key,text,args,note\n"
        "ui.title,新星引擎（繁體）,,\n"
        "hant.only,僅繁體可見,,\n";

    // ja has Hiragana + Katakana + Kana combining voiced sound mark (か + U+3099) + Kanji
    const char* kJaJson =
        "{\n"
        "  \"entries\": [\n"
        "    {\"key\": \"ui.title\", \"text\": \"\\u30CE\\u30F4\\u30A1\\u30A8\\u30F3\\u30B8\\u30F3\"},\n"
        "    {\"key\": \"ja.kana_comb\", \"text\": \"\\u304B\\u3099\\u3093\\u3070\\u308C {player} \\uD83D\\uDE80\", "
        "     \"args\": {\"player\": \"string\"}}\n"
        "  ]\n"
        "}\n";

    // ko has Hangul syllables + CJK punctuation
    const char* kKoCsv =
        "key,text,args,note\n"
        "ui.title,노바 엔진（한국어）,,\n"
        "ko.score,\"{player}님 점수: {score, number}점\",player:string;score:number,\n";

    // ar (root Arabic) has 6-class plural + Tashkeel combining vowels + BiDi isolates (LRI/PDI)
    // "مَرْحَبًا \u2066{player}\u2069: {count, plural, ...}"
    const char* kArCsv =
        "key,text,args,note\n"
        "ui.title,محرك نوفا,,\n"
        "ar.score,\"النقاط \u2066{score, number}\u2069 {badge}\",score:number;badge:string,\n"
        "ar.bidi_plural,\"\xD9\x85\xD9\x8E\xD8\xB1\xD9\x92\xD8\xAD\xD9\x8E\xD8\xA8\xD9\x8B\xD8\xA7 "
        "\xE2\x81\xA6{player}\xE2\x81\xA9: "
        "{count, plural, zero {لا عملات} one {عملة واحدة} two {عملتان} few {# عملات} many {# عملة} other {# عملة}}\","
        "player:string;count:number,rtl+tashkeel+isolate\n";

    // ar-SA overrides title only, inherits ar.bidi_plural from ar, and fallback.en_only from en-US!
    const char* kArSaCsv =
        "key,text,args,note\n"
        "ui.title,محرك نوفا (السعودية),,\n";

    // he has Hebrew + BiDi isolate + Niqqud combining mark
    const char* kHeJson =
        "{\n"
        "  \"entries\": [\n"
        "    {\"key\": \"ui.title\", \"text\": \"\\u05E9\\u05B8\\u05C1\\u05DC\\u05D5\\u05B9\\u05DD \\u2066Nova_1\\u2069\"}\n"
        "  ]\n"
        "}\n";

    // vi-VN has stacked Vietnamese NFD combining diacritics (a + U+0302 + U+0323 = ậ) + Emoji ZWJ
    const char* kViCsv =
        "key,text,args,note\n"
        "ui.title,\"Ca\xCC\x82\xCC\xA3p nha\xCC\x82\xCC\xA3t \xE2\x9D\xA4\xEF\xB8\x8F \xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x92\xBB\",,\n";

    LOC_OK(server.LoadStringTable("en-US", kEnCsv, StringTableFormat::Csv));
    LOC_OK(server.LoadStringTable("zh-Hans", kZhHansCsv, StringTableFormat::Csv));
    LOC_OK(server.LoadStringTable("zh-Hant", kZhHantCsv, StringTableFormat::Csv));
    LOC_OK(server.LoadStringTable("ja", kJaJson, StringTableFormat::Json));
    LOC_OK(server.LoadStringTable("ko", kKoCsv, StringTableFormat::Csv));
    LOC_OK(server.LoadStringTable("ar", kArCsv, StringTableFormat::Csv));
    LOC_OK(server.LoadStringTable("ar-SA", kArSaCsv, StringTableFormat::Csv));
    LOC_OK(server.LoadStringTable("he", kHeJson, StringTableFormat::Json));
    LOC_OK(server.LoadStringTable("vi-VN", kViCsv, StringTableFormat::Csv));

    // Verify zh-Hant-HK falls back to zh-Hant -> en-US, and NEVER crosses scripts to zh-Hans!
    LOC_OK(server.SetActiveLocale("zh-Hant-HK"));
    LOC_CHECK(!server.ActiveLocale().isRtl);
    LOC_TEXT(LOC_GET(server.Format("ui.title", {})).View(), "新星引擎（繁體）");
    LOC_TEXT(LOC_GET(server.Format("hant.only", {})).View(), "僅繁體可見");
    // hans.only MUST be missing (no blind cross-script fallback!)
    LOC_CHECK(server.Get("hans.only").IsEmpty());
    LOC_TEXT(LOC_GET(server.Format("hans.only", {})).View(), "[MISSING:hans.only]");
    // fallback.en_only uses en-US plural rules (1 -> item, 2 -> items)
    {
        const LocArg one[1] = {LocArg::FromInt("count", 1)};
        const LocArg two[1] = {LocArg::FromInt("count", 2)};
        LOC_TEXT(LOC_GET(server.Format("fallback.en_only", Span<const LocArg>(one, 1))).View(), "EN Base: 1 item");
        LOC_TEXT(LOC_GET(server.Format("fallback.en_only", Span<const LocArg>(two, 1))).View(), "EN Base: 2 items");
    }

    // Verify zh-Hans-CN hits zh-Hans + 4-byte CJK Ext-B UTF-8 intact.
    LOC_OK(server.SetActiveLocale("zh-Hans-CN"));
    {
        const LocArg p[1] = {LocArg::FromString("player", "小星")};
        auto extb = LOC_GET(server.Format("cjk.extb", Span<const LocArg>(p, 1)));
        LOC_CHECK(ValidateUtf8(extb.Data(), extb.Size()).IsValid());
        LOC_TEXT(extb.View(), StringView("汉字扩展\xF0\xA0\x80\x80与玩家 小星"));
        digest.RecordText(StringView("zh_extb"), extb.View());
    }

    // Verify ja-JP falls back to ja, preserves Kana + U+3099 combining mark + 🚀 (JSON surrogate pair).
    LOC_OK(server.SetActiveLocale("ja-JP"));
    {
        auto title = LOC_GET(server.Format("ui.title", {}));
        LOC_TEXT(title.View(), "ノヴァエンジン");
        const LocArg p[1] = {LocArg::FromString("player", "アキラ")};
        auto kana = LOC_GET(server.Format("ja.kana_comb", Span<const LocArg>(p, 1)));
        LOC_CHECK(ValidateUtf8(kana.Data(), kana.Size()).IsValid());
        LOC_TEXT(kana.View(), StringView("\xE3\x81\x8B\xE3\x82\x99\xE3\x82\x93\xE3\x81\xB0\xE3\x82\x8C アキラ \xF0\x9F\x9A\x80"));
        digest.RecordText(StringView("ja_kana"), kana.View());
    }

    // Verify ko-KR falls back to ko, preserves Hangul + number arg.
    LOC_OK(server.SetActiveLocale("ko-KR"));
    {
        const LocArg args[2] = {LocArg::FromString("player", "민수"), LocArg::FromInt("score", 9850)};
        auto koOut = LOC_GET(server.Format("ko.score", Span<const LocArg>(args, 2)));
        LOC_CHECK(ValidateUtf8(koOut.Data(), koOut.Size()).IsValid());
        LOC_TEXT(koOut.View(), "민수님 점수: 9850점");
        digest.RecordText(StringView("ko_score"), koOut.View());
    }

    // Verify ar-EG -> ar-SA -> ar -> en-US chain:
    // - ui.title from ar-SA
    // - ar.bidi_plural from ar using Arabic 6-class plural + Tashkeel + LRI/PDI isolate
    // - fallback.en_only from en-US using English 2-class plural (source fallback language!)
    LOC_OK(server.SetActiveLocale("ar-EG"));
    LOC_CHECK(server.ActiveLocale().isRtl);
    LOC_TEXT(LOC_GET(server.Format("ui.title", {})).View(), "محرك نوفا (السعودية)");
    {
        const int64_t counts[] = {0, 1, 2, 5, 15, 100};
        const char* endings[] = {"لا عملات", "عملة واحدة", "عملتان", "5 عملات", "15 عملة", "100 عملة"};
        for (size_t i = 0; i < sizeof(counts) / sizeof(counts[0]); ++i) {
            const LocArg args[2] = {
                LocArg::FromString("player", "Nova_42"),
                LocArg::FromInt("count", counts[i]),
            };
            auto arOut = LOC_GET(server.Format("ar.bidi_plural", Span<const LocArg>(args, 2)));
            LOC_CHECK(ValidateUtf8(arOut.Data(), arOut.Size()).IsValid());
            LOC_CHECK(arOut.View().EndsWith(StringView(endings[i])));
            // Verify LRI (U+2066) and PDI (U+2069) isolate markers are preserved intact around Latin/digits
            LOC_CHECK(ContainsSubstr(arOut.View(), StringView("\xE2\x81\xA6Nova_42\xE2\x81\xA9")));
            // Verify Tashkeel combining vowels preserved intact
            LOC_CHECK(ContainsSubstr(arOut.View(), StringView("\xD9\x85\xD9\x8E\xD8\xB1\xD9\x92")));
            digest.RecordText(StringView("ar_eg_bidi"), arOut.View());
        }
        // Fallback to en-US preserves en plural grammar (count=2 -> "2 items", not Arabic dual)
        const LocArg two[1] = {LocArg::FromInt("count", 2)};
        LOC_TEXT(LOC_GET(server.Format("fallback.en_only", Span<const LocArg>(two, 1))).View(), "EN Base: 2 items");
    }

    // Numeric isolation is authored in the translation. Compare the entire logical
    // string after substitution on both the cold and the cached path.
    {
        const StringView badge("\U0001F469\U0001F3FD\u200D\U0001F4BB");
        const LocArg args[] = {LocArg::FromString("badge", badge), LocArg::FromInt("score", 2026)};
        for (int pass = 0; pass < 2; ++pass) {
            auto score = LOC_GET(server.Format("ar.score", Span<const LocArg>(args, 2)));
            LOC_TEXT(score.View(), "النقاط \u20662026\u2069 \U0001F469\U0001F3FD\u200D\U0001F4BB");
            Array<GraphemeCluster> clusters(allocator);
            LOC_CHECK(SegmentGraphemeClusters(score.View(), clusters));
            LOC_CHECK(clusters.Size() > 0);
            if (clusters.Size() > 0) {
                const GraphemeCluster& last = clusters.Data()[clusters.Size() - 1];
                LOC_CHECK(last.hasZwj && last.codePointCount == 4);
                LOC_CHECK(last.selectedFont == FallbackFont::SymbolEmoji);
                LOC_CHECK(last.byteLength == badge.Size() && last.byteOffset + last.byteLength == score.Size());
            }
            digest.RecordText("ar_isolated_score", score.View());
        }
    }

    // Verify he-IL -> he preserves Hebrew Niqqud + BiDi isolate.
    LOC_OK(server.SetActiveLocale("he-IL"));
    LOC_CHECK(server.ActiveLocale().isRtl);
    auto heTitle = LOC_GET(server.Format("ui.title", {}));
    LOC_CHECK(ValidateUtf8(heTitle.Data(), heTitle.Size()).IsValid());
    LOC_CHECK(ContainsSubstr(heTitle.View(), StringView("\xE2\x81\xA6Nova_1\xE2\x81\xA9")));
    digest.RecordText(StringView("he_title"), heTitle.View());

    // 4. Grapheme Cluster & Ordered Font Fallback Chain Integrity (no torn combining marks!).
    //    Test mixed CJK + Arabic Tashkeel + Hebrew Niqqud + Vietnamese multi-combining +
    //    Kana combining + Emoji VS16 + ZWJ + PUA MissingGlyph in a single stress string.
    {
        LOC_OK(server.SetActiveLocale("vi-VN"));
        auto viTitle = LOC_GET(server.Format("ui.title", {}));
        auto nfdEn = LOC_GET(server.Format("diacritic.nfd", {}));
        LOC_CHECK(ValidateUtf8(viTitle.Data(), viTitle.Size()).IsValid());
        LOC_CHECK(ValidateUtf8(nfdEn.Data(), nfdEn.Size()).IsValid());

        // Construct combined multi-script string and segment into atomic grapheme clusters.
        String multi(allocator);
        LOC_CHECK(multi.TryAppend(StringView("A")));                                        // GameMain
        LOC_CHECK(multi.TryAppend(StringView("e\xCC\x81")));                                // LatinFallback (1 base + 1 comb)
        LOC_CHECK(multi.TryAppend(StringView("a\xCC\x82\xCC\xA3")));                        // LatinFallback (1 base + 2 comb)
        LOC_CHECK(multi.TryAppend(StringView("Z\xCC\x81\xCC\xA7\xCC\x88")));                // LatinFallback (1 base + 3 comb)
        LOC_CHECK(multi.TryAppend(StringView("\xE4\xB8\xAD")));                             // CjkFallback (中)
        LOC_CHECK(multi.TryAppend(StringView("\xF0\xA0\x80\x80")));                         // CjkFallback (Ext-B 4B)
        LOC_CHECK(multi.TryAppend(StringView("\xE3\x81\x8B\xE3\x82\x99")));                 // CjkFallback (か + U+3099)
        LOC_CHECK(multi.TryAppend(StringView("\xD9\x85\xD9\x8E")));                         // ArabFallback (م + Fatha)
        LOC_CHECK(multi.TryAppend(StringView("\xD7\xA9\xD6\xB8\xD7\x81")));                 // HebrewFallback (ש + Qamats + Shin dot)
        LOC_CHECK(multi.TryAppend(StringView("\xE2\x9D\xA4\xEF\xB8\x8F")));                 // SymbolEmoji (❤️ = heart + VS16)
        LOC_CHECK(multi.TryAppend(StringView("\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x92\xBB"))); // SymbolEmoji (👨‍💻 ZWJ)
        LOC_CHECK(multi.TryAppend(StringView("\xEE\x80\x81")));                             // MissingGlyph (PUA U+E001)

        Array<GraphemeCluster> clusters(allocator);
        LOC_CHECK(SegmentGraphemeClusters(multi.View(), clusters));
        LOC_CHECK(clusters.Size() == 12);
        if (clusters.Size() == 12) {
            const FallbackFont expectedFonts[12] = {
                FallbackFont::GameMain,
                FallbackFont::LatinFallback,
                FallbackFont::LatinFallback,
                FallbackFont::LatinFallback,
                FallbackFont::CjkFallback,
                FallbackFont::CjkFallback,
                FallbackFont::CjkFallback,
                FallbackFont::ArabFallback,
                FallbackFont::HebrewFallback,
                FallbackFont::SymbolEmoji,
                FallbackFont::SymbolEmoji,
                FallbackFont::MissingGlyph,
            };
            const uint32_t expectedComb[12] = {0, 1, 2, 3, 0, 0, 1, 1, 2, 1, 0, 0};
            size_t totalCoveredBytes = 0;
            for (size_t i = 0; i < 12; ++i) {
                const GraphemeCluster& cl = clusters.Data()[i];
                LOC_CHECK(cl.selectedFont == expectedFonts[i]);
                LOC_CHECK(cl.combiningMarkCount == expectedComb[i]);
                // Base + combining marks stay in a single contiguous byte slice (zero torn bytes)
                LOC_CHECK(cl.byteOffset == totalCoveredBytes);
                LOC_CHECK(ValidateUtf8(multi.Data() + cl.byteOffset, cl.byteLength).IsValid());
                totalCoveredBytes += cl.byteLength;
                digest.RecordU64(StringView("cluster_font"), static_cast<uint64_t>(cl.selectedFont));
                digest.RecordU64(StringView("cluster_comb"), cl.combiningMarkCount);
            }
            LOC_CHECK(totalCoveredBytes == multi.Size());
            LOC_CHECK(clusters.Data()[10].hasZwj && clusters.Data()[10].codePointCount == 3);
        }

        // Also run grapheme segmentation on vi-VN and ar-EG strings from server
        Array<GraphemeCluster> viClusters(allocator);
        LOC_CHECK(SegmentGraphemeClusters(viTitle.View(), viClusters));
        LOC_CHECK(viClusters.Size() > 0);
        uint32_t viCombiningTotal = 0;
        for (size_t i = 0; i < viClusters.Size(); ++i) {
            viCombiningTotal += viClusters.Data()[i].combiningMarkCount;
        }
        LOC_CHECK(viCombiningTotal == 5); // 2 marks on a + 2 marks on a + 1 VS16 on heart
    }

    // 5. PseudoLocalize on CJK + combining + placeholder + pseudoRtl marker (U+200F).
    {
        PseudoLocaleConfig cfg{};
        PseudoLocalizationReport exact{};
        auto expanded = LOC_GET(PseudoLocalize(allocator, "01234567890123456789", cfg, &exact));
        LOC_CHECK(exact.expansionPercent == 35 && exact.sourceCodePoints == 20 && exact.innerCodePoints == 27);
        LOC_TEXT(expanded.View(), "[!! 01234567890123456789~~~~~~~ !!]");
        cfg.pseudoRtl = true;
        PseudoLocalizationReport report{};
        // Verify lowercase 'v' -> ṽ (3-byte UTF-8 \xE1\xB9\xBD) + CJK + combining + placeholder + RLM.
        const StringView src("Save level {count} \xE5\xBE\x97\xE5\x88\x86 e\xCC\x81");
        auto pseudo = LOC_GET(PseudoLocalize(allocator, src, cfg, &report));
        LOC_CHECK(ValidateUtf8(pseudo.Data(), pseudo.Size()).IsValid());
        LOC_CHECK(report.pseudoRtl && report.brackets);
        LOC_CHECK(ContainsSubstr(pseudo.View(), StringView("\xE1\xB9\xBD"))); // ṽ intact 3-byte UTF-8
        LOC_CHECK(ContainsSubstr(pseudo.View(), StringView("{count}")));
        LOC_CHECK(ContainsSubstr(pseudo.View(), StringView("\xE5\xBE\x97\xE5\x88\x86")));
        LOC_CHECK(ContainsSubstr(pseudo.View(), StringView("\xCC\x81")));
        LOC_CHECK(ContainsSubstr(pseudo.View(), StringView("\xE2\x80\x8F"))); // U+200F RLM
        digest.RecordText(StringView("pseudo_rtl"), pseudo.View());
    }

    // 6. ComplexTextCapabilities & ShapeText honesty: never pretend to support RTL by reversing strings.
    {
        const ComplexTextCapabilities noneCaps = ProbeComplexTextCapabilities(nullptr);
        LOC_CHECK(noneCaps.shaping == CapabilityStatus::Unavailable);
        LOC_CHECK(noneCaps.bidi == CapabilityStatus::Unavailable);
        LOC_CHECK(noneCaps.rtlMirroring == CapabilityStatus::Unsupported);
        LOC_CHECK(!noneCaps.certified);
        LOC_ERR(ShapeText(allocator, StringView("مرحبا"), noneCaps), ErrorCode::UnsupportedPlatform);

        MockComplexHost shapingOnly(true, false, "HarfBuzz", "");
        const ComplexTextCapabilities halfCaps1 = ProbeComplexTextCapabilities(&shapingOnly);
        LOC_CHECK(halfCaps1.shaping == CapabilityStatus::Supported);
        LOC_CHECK(halfCaps1.bidi == CapabilityStatus::Unavailable);
        LOC_CHECK(halfCaps1.rtlMirroring == CapabilityStatus::Unsupported);
        LOC_CHECK(!halfCaps1.certified);
        LOC_ERR(ShapeText(allocator, StringView("مرحبا"), halfCaps1), ErrorCode::UnsupportedPlatform);

        MockComplexHost bidiOnly(false, true, "", "SheenBidi");
        const ComplexTextCapabilities halfCaps2 = ProbeComplexTextCapabilities(&bidiOnly);
        LOC_CHECK(halfCaps2.shaping == CapabilityStatus::Unavailable);
        LOC_CHECK(halfCaps2.bidi == CapabilityStatus::Supported);
        LOC_CHECK(halfCaps2.rtlMirroring == CapabilityStatus::Unsupported);
        LOC_CHECK(!halfCaps2.certified);
        LOC_ERR(ShapeText(allocator, StringView("مرحبا"), halfCaps2), ErrorCode::UnsupportedPlatform);

        MockComplexHost fullHost(true, true, "HarfBuzz", "SheenBidi");
        const ComplexTextCapabilities fullCaps = ProbeComplexTextCapabilities(&fullHost);
        LOC_CHECK(fullCaps.shaping == CapabilityStatus::Supported);
        LOC_CHECK(fullCaps.bidi == CapabilityStatus::Supported);
        LOC_TEXT(StringView(fullCaps.shapingBackend), StringView("HarfBuzz"));
        LOC_TEXT(StringView(fullCaps.bidiBackend), StringView("SheenBidi"));
        LOC_CHECK(fullCaps.rtlMirroring == CapabilityStatus::Unsupported);
        LOC_CHECK(!fullCaps.certified);
        const StringView mixed("مرحبا \xE2\x81\xA6Nova\xE2\x81\xA9");
        const auto refused = ShapeText(allocator, mixed, fullCaps);
        LOC_CHECK(refused.IsErr());
        LOC_CHECK(refused.Code() == ErrorCode::UnsupportedPlatform);
        digest.RecordU64("metadata_only_shape_error", static_cast<uint64_t>(refused.Code()));

        // A caller can copy and edit the public capability report. It cannot supply a shaper.
        ComplexTextCapabilities forged = fullCaps;
        forged.certified = true;
        forged.rtlMirroring = CapabilityStatus::Supported;
        LOC_ERR(ShapeText(allocator, mixed, forged), ErrorCode::UnsupportedPlatform);
        LOC_ERR(ShapeText(allocator, StringView("हिन्दी"), forged), ErrorCode::UnsupportedPlatform);
        LOC_ERR(ShapeText(AllocatorContext{}, mixed, forged), ErrorCode::InvalidState);
        printf("COMPLEX_TEXT shaping_and_bidi=Uncertified coverage=logical_utf8_and_fixture_clusters\n");
    }
}

// ===========================================================================
// CASE-03: Missing-Key Diagnostic Mode (Dev) vs Release Fallback Mode (Shipping)
// ===========================================================================
void Case03MissingKeyDevVsShipping(AllocatorContext allocator, DigestRecorder& digest) {
    auto serverPtr = MakeUnique<LocalizationServer>(allocator, allocator);
    LOC_CHECK(static_cast<bool>(serverPtr));
    LocalizationServer& server = *serverPtr;

    LOC_OK(server.AddLocaleNode("en-US"));
    LOC_OK(server.AddLocaleNode("ar-SA"));
    LOC_OK(server.AddLocaleNode("ja-JP"));
    LOC_OK(server.AddFallbackEdge("ar-SA", "en-US"));
    LOC_OK(server.AddFallbackEdge("ja-JP", "en-US"));
    LOC_OK(server.BuildFallbackGraph());

    const char* kEnCsv =
        "key,text,args,note\n"
        "common.ok,OK,,\n"
        "fallback.only,Fallback Safe Text,,\n";
    const char* kArCsv =
        "key,text,args,note\n"
        "common.ok,موافق,,\n";
    const char* kJaCsv =
        "key,text,args,note\n"
        "common.ok,決定,,\n";

    LOC_OK(server.LoadStringTable("en-US", kEnCsv, StringTableFormat::Csv));
    LOC_OK(server.LoadStringTable("ar-SA", kArCsv, StringTableFormat::Csv));
    LOC_OK(server.LoadStringTable("ja-JP", kJaCsv, StringTableFormat::Csv));

    // Before any active snapshot, Format returns InvalidState and Get returns empty view.
    LOC_ERR(server.Format("common.ok", {}), ErrorCode::InvalidState);
    LOC_CHECK(server.Get("common.ok").IsEmpty());

    LOC_OK(server.SetActiveLocale("ar-SA"));
    const uint64_t genStart = server.Generation();
    LOC_CHECK(genStart == 1);

    // 1. Default mode is Development (Diagnostic) mode.
    LOC_CHECK(server.InDevelopmentMode());
    LOC_CHECK(server.MissingKeyCount() == 0 && server.DistinctMissingKeyCount() == 0);

    // Fallback-resolved key is NOT a missing key in either mode.
    LOC_TEXT(LOC_GET(server.Format("fallback.only", {})).View(), "Fallback Safe Text");
    LOC_CHECK(server.MissingKeyCount() == 0 && server.DistinctMissingKeyCount() == 0);

    // Missing key in Dev mode exposes key name "[MISSING:<key>]" and increments counters.
    auto devMiss1 = LOC_GET(server.Format("secret.internal.billing_token", {}));
    LOC_TEXT(devMiss1.View(), "[MISSING:secret.internal.billing_token]");
    LOC_CHECK(server.Get("secret.internal.billing_token").IsEmpty());
    LOC_CHECK(server.MissingKeyCount() == 1 && server.DistinctMissingKeyCount() == 1);
    digest.RecordText(StringView("dev_miss_1"), devMiss1.View());

    // Repeated lookup of the same missing key deduplicates DistinctMissingKeyCount.
    auto devMiss1Repeat = LOC_GET(server.Format("secret.internal.billing_token", {}));
    LOC_TEXT(devMiss1Repeat.View(), "[MISSING:secret.internal.billing_token]");
    LOC_CHECK(server.MissingKeyCount() == 2 && server.DistinctMissingKeyCount() == 1);

    // Second distinct missing key increments both total and distinct.
    auto devMiss2 = LOC_GET(server.Format("hud.boss_phase_99", {}));
    LOC_TEXT(devMiss2.View(), "[MISSING:hud.boss_phase_99]");
    LOC_CHECK(server.MissingKeyCount() == 3 && server.DistinctMissingKeyCount() == 2);
    digest.RecordText(StringView("dev_miss_2"), devMiss2.View());

    // 2. Switch to Release / Shipping mode (SetDevelopmentMode(false)):
    //    MUST NOT change Generation(), MUST NOT expose internal key name, MUST still record telemetry.
    server.SetDevelopmentMode(false);
    LOC_CHECK(!server.InDevelopmentMode());
    LOC_CHECK(server.Generation() == genStart);

    // Existing & fallback keys still resolve normally in Shipping mode.
    LOC_TEXT(LOC_GET(server.Format("common.ok", {})).View(), "موافق");
    LOC_TEXT(LOC_GET(server.Format("fallback.only", {})).View(), "Fallback Safe Text");
    LOC_CHECK(server.MissingKeyCount() == 3 && server.DistinctMissingKeyCount() == 2);

    // Missing keys in Shipping mode return strictly "[MISSING]" with zero key leakage.
    const char* sensitiveKeys[] = {
        "secret.internal.billing_token",
        "admin.debug.gm_panel_v2",
        "anti_cheat.internal_rule_42",
        "<b>inject_attempt</b>",
    };
    for (size_t i = 0; i < sizeof(sensitiveKeys) / sizeof(sensitiveKeys[0]); ++i) {
        auto shipMiss = LOC_GET(server.Format(StringView(sensitiveKeys[i]), {}));
        LOC_TEXT(shipMiss.View(), "[MISSING]");
        LOC_CHECK(!ContainsSubstr(shipMiss.View(), StringView(sensitiveKeys[i])));
        LOC_CHECK(!ContainsSubstr(shipMiss.View(), StringView("secret")));
        LOC_CHECK(!ContainsSubstr(shipMiss.View(), StringView("admin")));
        LOC_CHECK(!ContainsSubstr(shipMiss.View(), StringView("<b>")));
        LOC_CHECK(server.Get(StringView(sensitiveKeys[i])).IsEmpty());
        digest.RecordText(StringView("ship_miss"), shipMiss.View());
    }
    // 3 previous + 4 new misses = 7 total; 2 previous + 3 new distinct = 5 distinct
    LOC_CHECK(server.MissingKeyCount() == 7);
    LOC_CHECK(server.DistinctMissingKeyCount() == 5);

    // Explicit snapshot lookup on a pinned ja-JP snapshot while active is ar-SA.
    LOC_OK(server.SetActiveLocale("ja-JP"));
    Shared<const LocaleSnapshot> jaSnap = server.Snapshot();
    LOC_OK(server.SetActiveLocale("ar-SA"));
    auto explicitShipMiss = LOC_GET(server.Format("ja.missing.only", {}, jaSnap.Get()));
    LOC_TEXT(explicitShipMiss.View(), "[MISSING]");
    LOC_CHECK(server.MissingKeyCount() == 8 && server.DistinctMissingKeyCount() == 6);

    // 3. Toggle back to Dev mode and saturate >32 distinct missing keys (internal cap = 32 slots).
    server.SetDevelopmentMode(true);
    LOC_CHECK(server.InDevelopmentMode());
    auto devToggleBack = LOC_GET(server.Format("ja.missing.only", {}, jaSnap.Get()));
    LOC_TEXT(devToggleBack.View(), "[MISSING:ja.missing.only]");
    LOC_CHECK(server.MissingKeyCount() == 9 && server.DistinctMissingKeyCount() == 6);

    for (uint32_t i = 0; i < 40; ++i) {
        char keyBuf[48]{};
        const int n = snprintf(keyBuf, sizeof(keyBuf), "overflow.missing.key.%02u", i);
        LOC_CHECK(n > 0);
        const StringView keyView(keyBuf, static_cast<size_t>(n));
        auto res = LOC_GET(server.Format(keyView, {}));
        LOC_CHECK(ContainsSubstr(res.View(), keyView));
        if (i == 0 || i == 39) {
            digest.RecordText(StringView("dev_sat_miss"), res.View());
        }
    }
    // Total count kept climbing (9 + 40 = 49), distinct capped safely at 32 (zero OOB!).
    LOC_CHECK(server.MissingKeyCount() == 49);
    LOC_CHECK(server.DistinctMissingKeyCount() == 32);
    digest.RecordU64(StringView("missing_total"), server.MissingKeyCount());
    digest.RecordU64(StringView("missing_distinct"), server.DistinctMissingKeyCount());

    // 4. Release startup preference restore fallback under corruption / wrong version / unknown locale.
    server.SetDevelopmentMode(false);
    LOC_OK(server.SetActiveLocales("ja-JP", "en-US", "ar-SA"));
    auto saved = LOC_GET(server.SaveLocalePreferences());
    digest.RecordText(StringView("saved_prefs"), saved.View());

    // Tamper checksum byte -> safe fallback to en-US without crash.
    {
        String tampered(allocator);
        LOC_CHECK(tampered.TryAssign(saved.View()));
        char buf[512]{};
        LOC_CHECK(tampered.Size() < sizeof(buf));
        memcpy(buf, tampered.Data(), tampered.Size());
        buf[24] = (buf[24] == 'x') ? 'y' : 'x';
        auto rep = LOC_GET(server.RestoreLocalePreferences(StringView(buf, tampered.Size()), "en-US"));
        LOC_CHECK(!rep.restored && rep.fallbackUsed);
        LOC_TEXT(StringView(rep.reason), "checksum");
        LOC_TEXT(server.ActiveLocale().Tag(), "en-US");
        LOC_TEXT(LOC_GET(server.Format("common.ok", {})).View(), "OK");
        digest.RecordText(StringView("restore_checksum"), StringView(rep.reason));
    }
    // Wrong version -> safe fallback
    {
        String wrongVer(allocator);
        LOC_CHECK(wrongVer.TryAppend(StringView("nova.locale.prefs.v9")));
        LOC_CHECK(wrongVer.TryAppend(saved.View().Substr(20, saved.View().Size() - 20)));
        auto rep = LOC_GET(server.RestoreLocalePreferences(wrongVer.View(), "en-US"));
        LOC_CHECK(!rep.restored && rep.fallbackUsed);
        LOC_TEXT(StringView(rep.reason), "version");
        LOC_TEXT(server.ActiveLocale().Tag(), "en-US");
    }
    // Unknown locale with valid checksum -> safe fallback
    {
        auto unknown = LOC_GET(SerializeLocalePreferenceTags(allocator, "zz-ZZ", "zz-ZZ", "zz-ZZ"));
        auto rep = LOC_GET(server.RestoreLocalePreferences(unknown.View(), "en-US"));
        LOC_CHECK(!rep.restored && rep.fallbackUsed);
        LOC_TEXT(StringView(rep.reason), "unknown-locale");
        LOC_TEXT(server.ActiveLocale().Tag(), "en-US");
    }
    // Valid saved payload restores all 3 dimensions cleanly.
    {
        auto rep = LOC_GET(server.RestoreLocalePreferences(saved.View(), "en-US"));
        LOC_CHECK(rep.restored && !rep.fallbackUsed);
        LOC_TEXT(StringView(rep.reason), "none");
        LOC_TEXT(server.Snapshot()->uiLocale.Tag(), "ja-JP");
        LOC_TEXT(server.Snapshot()->voiceLocale.Tag(), "en-US");
        LOC_TEXT(server.Snapshot()->regionLocale.Tag(), "ar-SA");
        LOC_TEXT(LOC_GET(server.Format("common.ok", {})).View(), "決定");
    }
}

// ===========================================================================
// CASE-04: 100-Round Hot-Switch Stress During Active Subscriptions & Consumers
// ===========================================================================
struct OwnedBinding {
    const char* key = nullptr;
    String rendered;
    uint64_t generation = 0;

    OwnedBinding() noexcept = default;
    explicit OwnedBinding(AllocatorContext alloc) noexcept : rendered(alloc) {}
};

// Simulates a real UI/HUD consumer that participates in Prepare/Commit/Rollback
// and strictly deep-copies formatted/looked-up strings into owned storage (zero retained StringView).
class StressUiConsumer final : public ILocaleConsumer {
public:
    StressUiConsumer(AllocatorContext alloc, LocalizationServer* server, const char* name, bool canFail) noexcept
        : m_allocator(alloc), m_server(server), m_name(name), m_canFail(canFail),
          m_stagedTitle(alloc), m_stagedPlural(alloc), m_committedTitle(alloc), m_committedPlural(alloc) {}

    void ArmNextPrepareFailure(bool fail) noexcept { m_failNextPrepare = fail; }

    Result<void> PrepareLocale(const LocaleSnapshot& candidate, const LocaleSnapshot& current) override {
        ++m_prepareCount;
        if (m_canFail && m_failNextPrepare) {
            m_failNextPrepare = false;
            return Error{ErrorCode::InvalidState, StringView("StressUiConsumer"),
                         StringView("injected layout prepare failure"), static_cast<uint32_t>(candidate.generation)};
        }
        // Verify both candidate and current snapshots are live and well-formed.
        if (!candidate.uiLocale.IsValid() || !current.uiLocale.IsValid()) {
            return Error{ErrorCode::InvalidState, StringView("StressUiConsumer"), StringView("invalid snapshot"), 0};
        }
        // Immediately copy out of Get() StringView into owned staging String (never keep StringView).
        const StringView rawTitle = m_server->Get("ui.title", &candidate);
        if (rawTitle.IsEmpty() || !ValidateUtf8(rawTitle.Data(), rawTitle.Size()).IsValid()) {
            return Error{ErrorCode::InvalidEncoding, StringView("StressUiConsumer"), StringView("bad title"), 0};
        }
        if (!m_stagedTitle.TryAssign(rawTitle)) {
            return Error{ErrorCode::OutOfMemory, StringView("StressUiConsumer"), StringView("stage title"), 0};
        }
        const LocArg args[2] = {
            LocArg::FromString("player", "Nova_99"),
            LocArg::FromInt("count", static_cast<int64_t>((candidate.generation % 13u))),
        };
        auto formatted = m_server->Format("hud.coins", Span<const LocArg>(args, 2), &candidate);
        if (!formatted) {
            return formatted.GetError();
        }
        if (!ValidateUtf8(formatted.Value().Data(), formatted.Value().Size()).IsValid()) {
            return Error{ErrorCode::InvalidEncoding, StringView("StressUiConsumer"), StringView("bad plural"), 0};
        }
        m_stagedPlural = std::move(formatted.Value());
        m_stagedGeneration = candidate.generation;
        m_stagedRtl = candidate.uiLocale.isRtl;
        return Result<void>::Success();
    }

    void CommitLocale(const LocaleSnapshot& candidate) noexcept override {
        ++m_commitCount;
        std::swap(m_committedTitle, m_stagedTitle);
        std::swap(m_committedPlural, m_stagedPlural);
        m_appliedGeneration = candidate.generation;
        m_committedRtl = candidate.uiLocale.isRtl;
    }

    void RollbackLocale(const LocaleSnapshot& previous) noexcept override {
        ++m_rollbackCount;
        m_stagedTitle.Clear();
        m_stagedPlural.Clear();
        m_stagedGeneration = previous.generation;
        m_stagedRtl = previous.uiLocale.isRtl;
    }

    uint64_t AppliedGeneration() const noexcept override { return m_appliedGeneration; }
    StringView CommittedTitle() const noexcept { return m_committedTitle.View(); }
    StringView CommittedPlural() const noexcept { return m_committedPlural.View(); }
    bool CommittedRtl() const noexcept { return m_committedRtl; }
    uint32_t PrepareCount() const noexcept { return m_prepareCount; }
    uint32_t CommitCount() const noexcept { return m_commitCount; }
    uint32_t RollbackCount() const noexcept { return m_rollbackCount; }
    const char* Name() const noexcept { return m_name; }

private:
    AllocatorContext m_allocator;
    LocalizationServer* m_server = nullptr;
    const char* m_name = nullptr;
    bool m_canFail = false;
    bool m_failNextPrepare = false;
    String m_stagedTitle;
    String m_stagedPlural;
    String m_committedTitle;
    String m_committedPlural;
    uint64_t m_stagedGeneration = 0;
    uint64_t m_appliedGeneration = 0;
    bool m_stagedRtl = false;
    bool m_committedRtl = false;
    uint32_t m_prepareCount = 0;
    uint32_t m_commitCount = 0;
    uint32_t m_rollbackCount = 0;
};

struct SubscriberState {
    AllocatorContext allocator;
    LocalizationServer* server = nullptr;
    DigestRecorder* digest = nullptr;
    String lastUiTag;
    String lastOldUiTag;
    String lastGreeting;
    String lastFallback;
    uint64_t lastGeneration = 0;
    uint32_t invocations = 0;
    uint32_t reentrantRejects = 0;
    uint32_t destroyHooks = 0;
    bool attemptReentrant = false;
    bool valid = true;

    explicit SubscriberState(AllocatorContext alloc) noexcept
        : allocator(alloc), lastUiTag(alloc), lastOldUiTag(alloc), lastGreeting(alloc), lastFallback(alloc) {}
};

void OnLocaleChangedCallback(void* context, const LocaleSnapshot& oldSnap, const LocaleSnapshot& newSnap) {
    SubscriberState* st = static_cast<SubscriberState*>(context);
    if (st == nullptr || st->server == nullptr) {
        return;
    }
    ++st->invocations;

    // Verify snapshot monotonicity & valid UTF-8 tags during live callback.
    if (oldSnap.generation != newSnap.generation && newSnap.generation != oldSnap.generation + 1) {
        st->valid = false;
    }
    if (!st->lastOldUiTag.TryAssign(oldSnap.uiLocale.Tag()) ||
        !st->lastUiTag.TryAssign(newSnap.uiLocale.Tag())) {
        st->valid = false;
    }
    // Deep-copy from Get() & Format() using both active and explicit newSnap — NEVER retain StringView.
    const StringView raw = st->server->Get("ui.title", &newSnap);
    if (raw.IsEmpty() || !ValidateUtf8(raw.Data(), raw.Size()).IsValid()) {
        st->valid = false;
    }
    const LocArg args[2] = {
        LocArg::FromString("player", "<Hero&1>"),
        LocArg::FromInt("count", static_cast<int64_t>(newSnap.generation % 25u)),
    };
    auto greet = st->server->Format("hud.greet", Span<const LocArg>(args, 2), &newSnap);
    if (!greet || !ValidateUtf8(greet.Value().Data(), greet.Value().Size()).IsValid()) {
        st->valid = false;
    } else {
        st->lastGreeting = std::move(greet.Value());
    }
    auto fb = st->server->Format("shared.fallback", Span<const LocArg>(args, 2), &newSnap);
    if (!fb || !ValidateUtf8(fb.Value().Data(), fb.Value().Size()).IsValid()) {
        st->valid = false;
    } else {
        st->lastFallback = std::move(fb.Value());
    }
    st->lastGeneration = newSnap.generation;

    // Probe re-entrancy guard: calling SetActiveLocale from inside Subscribe callback MUST fail safely.
    if (st->attemptReentrant) {
        auto reentrant = st->server->SetActiveLocale("en-US");
        if (reentrant.IsErr() && reentrant.Code() == ErrorCode::InvalidState) {
            ++st->reentrantRejects;
        } else {
            st->valid = false;
        }
    }

    if (st->digest != nullptr) {
        st->digest->RecordU64(StringView("sub_gen"), newSnap.generation);
        st->digest->RecordText(StringView("sub_ui"), st->lastUiTag.View());
        st->digest->RecordText(StringView("sub_greet"), st->lastGreeting.View());
    }
}

void OnSubscriberDestroyed(void* context) noexcept {
    SubscriberState* st = static_cast<SubscriberState*>(context);
    if (st != nullptr) {
        ++st->destroyHooks;
    }
}

void Case04HotSwitch100RoundsStress(AllocatorContext allocator, DigestRecorder& digest) {
    auto serverPtr = MakeUnique<LocalizationServer>(allocator, allocator);
    LOC_CHECK(static_cast<bool>(serverPtr));
    LocalizationServer& server = *serverPtr;

    // 8 diverse locales spanning LTR Latin, CJK (Simplified, Traditional, Japanese, Korean),
    // RTL (Arabic, Hebrew), and 4-class plural Cyrillic (Russian).
    const char* kCycleLocales[8] = {
        "en-US", "zh-Hans-CN", "zh-Hant-HK", "ja-JP", "ko-KR", "ar-SA", "he-IL", "ru-RU",
    };
    const bool kCycleRtl[8] = {false, false, false, false, false, true, true, false};

    for (size_t i = 0; i < 8; ++i) {
        LOC_OK(server.AddLocaleNode(kCycleLocales[i]));
    }
    for (size_t i = 1; i < 8; ++i) {
        LOC_OK(server.AddFallbackEdge(kCycleLocales[i], "en-US"));
    }
    LOC_OK(server.BuildFallbackGraph());

    const char* kEnCsv =
        "key,text,args,note\n"
        "ui.title,Nova HUD,,\n"
        "hud.greet,\"Hello, {player}!\",player:string,\n"
        "hud.coins,\"{player}: {count, plural, one {# coin} other {# coins}}\",player:string;count:number,\n"
        "shared.fallback,\"Global #{count, number} (Cafe\xCC\x81)\",count:number,\n";
    const char* kZhHansCsv =
        "key,text,args,note\n"
        "ui.title,新星界面（简）,,\n"
        "hud.greet,\"你好，{player}！\",player:string,\n"
        "hud.coins,\"{player}：{count, plural, other {# 枚金币}}\",player:string;count:number,\n";
    const char* kZhHantCsv =
        "key,text,args,note\n"
        "ui.title,新星介面（繁）,,\n"
        "hud.greet,\"哈囉，{player}！\",player:string,\n"
        "hud.coins,\"{player}：{count, plural, other {# 枚金幣}}\",player:string;count:number,\n";
    const char* kJaJson =
        "{\"entries\":["
        "{\"key\":\"ui.title\",\"text\":\"ノヴァUI\"},"
        "{\"key\":\"hud.greet\",\"text\":\"\\u304B\\u3099\\u3093\\u3070\\u308C {player}\",\"args\":{\"player\":\"string\"}},"
        "{\"key\":\"hud.coins\",\"text\":\"{player}: {count, plural, other {# \\u30B3\\u30A4\\u30F3}}\","
        " \"args\":{\"player\":\"string\",\"count\":\"number\"}}"
        "]}";
    const char* kKoCsv =
        "key,text,args,note\n"
        "ui.title,노바 HUD,,\n"
        "hud.greet,\"안녕하세요 {player}님!\",player:string,\n"
        "hud.coins,\"{player}: {count, plural, other {# 코인}}\",player:string;count:number,\n";
    const char* kArCsv =
        "key,text,args,note\n"
        "ui.title,واجهة نوفا,,\n"
        "hud.greet,\"\xD9\x85\xD9\x8E\xD8\xB1\xD9\x92\xD8\xAD\xD9\x8E\xD8\xA8\xD9\x8B\xD8\xA7 \xE2\x81\xA6{player}\xE2\x81\xA9\","
        "player:string,\n"
        "hud.coins,\"\xE2\x81\xA6{player}\xE2\x81\xA9: {count, plural, zero {صفر عملة} one {عملة} two {عملتان} few {# عملات} many {# عملة} other {# عملة}}\","
        "player:string;count:number,\n";
    const char* kHeCsv =
        "key,text,args,note\n"
        "ui.title,ממשק נובה,,\n"
        "hud.greet,\"שלום \xE2\x81\xA6{player}\xE2\x81\xA9!\",player:string,\n"
        "hud.coins,\"\xE2\x81\xA6{player}\xE2\x81\xA9: {count, plural, other {# מטבעות}}\",player:string;count:number,\n";
    const char* kRuCsv =
        "key,text,args,note\n"
        "ui.title,Интерфейс Нова,,\n"
        "hud.greet,\"Привет, {player}!\",player:string,\n"
        "hud.coins,\"{player}: {count, plural, one {# монета} few {# монеты} many {# монет} other {# монеты}}\","
        "player:string;count:number,\n";

    LOC_OK(server.LoadStringTable("en-US", kEnCsv, StringTableFormat::Csv));
    LOC_OK(server.LoadStringTable("zh-Hans-CN", kZhHansCsv, StringTableFormat::Csv));
    LOC_OK(server.LoadStringTable("zh-Hant-HK", kZhHantCsv, StringTableFormat::Csv));
    LOC_OK(server.LoadStringTable("ja-JP", kJaJson, StringTableFormat::Json));
    LOC_OK(server.LoadStringTable("ko-KR", kKoCsv, StringTableFormat::Csv));
    LOC_OK(server.LoadStringTable("ar-SA", kArCsv, StringTableFormat::Csv));
    LOC_OK(server.LoadStringTable("he-IL", kHeCsv, StringTableFormat::Csv));
    LOC_OK(server.LoadStringTable("ru-RU", kRuCsv, StringTableFormat::Csv));

    // Attach 3 active consumers (consumerC supports injected rollback failures).
    StressUiConsumer consumerA(allocator, &server, "HUD", false);
    StressUiConsumer consumerB(allocator, &server, "Dialogue", false);
    StressUiConsumer consumerC(allocator, &server, "FaultInjector", true);
    LOC_OK(server.AttachConsumer(1001u, &consumerA));
    LOC_OK(server.AttachConsumer(1002u, &consumerB));
    LOC_OK(server.AttachConsumer(1003u, &consumerC));

    // Attach 3 persistent subscribers (sub1 also tests re-entrancy guard!) + 1 churning subscriber.
    SubscriberState sub1(allocator);
    sub1.server = &server;
    sub1.digest = &digest;
    sub1.attemptReentrant = true;

    SubscriberState sub2(allocator);
    sub2.server = &server;
    sub2.digest = nullptr;

    SubscriberState sub3(allocator);
    sub3.server = &server;
    sub3.digest = nullptr;

    SubscriberState churnSub(allocator);
    churnSub.server = &server;
    churnSub.digest = nullptr;

    const SubscriptionHandle h1 = server.Subscribe(
        2001u, Callback<void(const LocaleSnapshot&, const LocaleSnapshot&)>(&OnLocaleChangedCallback, &sub1, &OnSubscriberDestroyed));
    const SubscriptionHandle h2 = server.Subscribe(
        2002u, Callback<void(const LocaleSnapshot&, const LocaleSnapshot&)>(&OnLocaleChangedCallback, &sub2, &OnSubscriberDestroyed));
    const SubscriptionHandle h3 = server.Subscribe(
        2003u, Callback<void(const LocaleSnapshot&, const LocaleSnapshot&)>(&OnLocaleChangedCallback, &sub3, &OnSubscriberDestroyed));
    LOC_CHECK(h1.IsValid() && h2.IsValid() && h3.IsValid());

    SubscriptionHandle hChurn{};

    // Owned UI binding registry: stores ONLY owned Strings + generation, never raw StringViews.
    const char* kBindingKeys[4] = {"ui.title", "hud.greet", "hud.coins", "shared.fallback"};
    OwnedBinding bindings[4] = {
        OwnedBinding(allocator),
        OwnedBinding(allocator),
        OwnedBinding(allocator),
        OwnedBinding(allocator),
    };
    for (int b = 0; b < 4; ++b) {
        bindings[b].key = kBindingKeys[b];
    }

    // Initial activation (generation 1 -> en-US).
    LOC_OK(server.SetActiveLocale("en-US"));
    LOC_CHECK(server.Generation() == 1);
    Shared<const LocaleSnapshot> pinnedInitial = server.Snapshot();
    Shared<const LocaleSnapshot> rollingPinned = server.Snapshot();

    // 100 consecutive hot-switch rounds across all 8 locales with active subscriptions,
    // pointer capture invalidation, periodic rollback injection, dynamic subscribe churn,
    // and strict post-switch verification (old unpinned snapshots are freed -> ASan checks 0 UAF).
    constexpr uint32_t kHotSwitchRounds = 100;
    uint32_t expectedSuccessSwitches = 1; // initial en-US
    uint32_t expectedRollbacks = 0;
    uint32_t expectedPointerCancels = 0;
    uint32_t churnSubscribedRounds = 0;

    for (uint32_t round = 1; round <= kHotSwitchRounds; ++round) {
        // Deterministic pseudo-random-like stride across 8 locales so we hit every pair & RTL<->LTR transitions.
        const uint32_t idx = (round * 3u + (round / 8u)) % 8u;
        const uint32_t voiceIdx = (round * 5u + 1u) % 8u;
        const uint32_t regionIdx = (round * 7u + 2u) % 8u;
        const char* uiTag = kCycleLocales[idx];
        const char* voiceTag = kCycleLocales[voiceIdx];
        const char* regionTag = kCycleLocales[regionIdx];

        // Dynamic subscribe/unsubscribe churn every 5 rounds; verify stale handle rejection!
        if (round % 5u == 1u) {
            hChurn = server.Subscribe(
                3000u + round,
                Callback<void(const LocaleSnapshot&, const LocaleSnapshot&)>(
                    &OnLocaleChangedCallback, &churnSub, &OnSubscriberDestroyed));
            LOC_CHECK(hChurn.IsValid());
        }

        // Every 17th round: inject a PrepareLocale failure in consumerC BEFORE the successful switch
        // and verify atomic rollback (old snapshot, pointer capture, generation, and bindings untouched!).
        if (round % 17u == 0u) {
            const uint64_t genBeforeFail = server.Generation();
            const uint64_t igBeforeFail = server.InteractionGeneration();
            String tagBeforeFail(allocator);
            LOC_CHECK(tagBeforeFail.TryAssign(server.ActiveLocale().Tag()));
            const uint32_t sub1BeforeFail = sub1.invocations;

            LOC_OK(server.PointerGate().PointerDown(77u, igBeforeFail, "btn.confirm"));
            consumerC.ArmNextPrepareFailure(true);
            auto failRes = server.SetActiveLocales(uiTag, voiceTag, regionTag);
            LOC_ERR(failRes, ErrorCode::InvalidState);
            ++expectedRollbacks;

            // Server state and consumerA/B rolled back cleanly; subscribers NOT invoked; pointer NOT canceled.
            LOC_CHECK(server.Generation() == genBeforeFail);
            LOC_TEXT(server.ActiveLocale().Tag(), tagBeforeFail.View());
            LOC_CHECK(server.RollbackCount() == expectedRollbacks);
            LOC_CHECK(consumerA.RollbackCount() == expectedRollbacks);
            LOC_CHECK(consumerB.RollbackCount() == expectedRollbacks);
            LOC_CHECK(consumerA.AppliedGeneration() == genBeforeFail);
            LOC_CHECK(consumerB.AppliedGeneration() == genBeforeFail);
            LOC_CHECK(sub1.invocations == sub1BeforeFail);
            LOC_CHECK(server.PointerGate().CaptureActive());
            // Pointer release still clicks because failed switch rolled back!
            LOC_CHECK(server.PointerGate().PointerUp(77u, igBeforeFail, "btn.confirm") == PointerReleaseResult::Clicked);
            LOC_TEXT(server.PointerGate().LastClickedButton(), "btn.confirm");
        }

        // Capture a pointer press before successful hot-switch -> MUST be canceled by commit!
        const uint64_t igBefore = server.InteractionGeneration();
        const uint32_t ptrId = 100u + round;
        LOC_OK(server.PointerGate().PointerDown(ptrId, igBefore, "btn.play"));

        // Perform the live hot-switch across all 3 dimensions (UI/Voice/Region).
        LOC_OK(server.SetActiveLocales(uiTag, voiceTag, regionTag));
        ++expectedSuccessSwitches;
        ++expectedPointerCancels;
        if (hChurn.IsValid()) {
            ++churnSubscribedRounds;
        }

        // Verify pointer capture was canceled and stale release is strictly rejected.
        LOC_CHECK(!server.PointerGate().CaptureActive());
        LOC_CHECK(server.PointerGate().Cancellations() == expectedPointerCancels);
        LOC_CHECK(server.PointerGate().PointerUp(ptrId, igBefore, "btn.quit") == PointerReleaseResult::RejectedCanceled);

        // Unpin rollingPinned every 10 rounds (old snapshot freed under ASan) and repin current.
        if (round % 10u == 0u) {
            rollingPinned = server.Snapshot();
        }

        // Verify post-switch state: old unpinned snapshot from previous round is now destroyed;
        // every consumer, subscriber, and binding MUST hold valid, non-dangling owned data!
        const Shared<const LocaleSnapshot> snap = server.Snapshot();
        LOC_CHECK(static_cast<bool>(snap));
        LOC_CHECK(snap->generation == expectedSuccessSwitches);
        LOC_TEXT(snap->uiLocale.Tag(), StringView(uiTag));
        LOC_TEXT(snap->voiceLocale.Tag(), StringView(voiceTag));
        LOC_TEXT(snap->regionLocale.Tag(), StringView(regionTag));
        LOC_CHECK(snap->uiLocale.isRtl == kCycleRtl[idx]);

        LOC_CHECK(consumerA.AppliedGeneration() == snap->generation);
        LOC_CHECK(consumerB.AppliedGeneration() == snap->generation);
        LOC_CHECK(consumerC.AppliedGeneration() == snap->generation);
        LOC_CHECK(consumerA.CommittedRtl() == kCycleRtl[idx]);
        LOC_TEXT(consumerA.CommittedTitle(), consumerB.CommittedTitle());
        LOC_TEXT(consumerA.CommittedPlural(), consumerC.CommittedPlural());

        LOC_CHECK(sub1.valid && sub2.valid && sub3.valid && churnSub.valid);
        LOC_CHECK(sub1.invocations == expectedSuccessSwitches);
        LOC_CHECK(sub2.invocations == expectedSuccessSwitches);
        LOC_CHECK(sub3.invocations == expectedSuccessSwitches);
        LOC_CHECK(sub1.reentrantRejects == expectedSuccessSwitches);
        LOC_CHECK(sub1.lastGeneration == snap->generation);
        LOC_TEXT(sub1.lastUiTag.View(), StringView(uiTag));
        // Markup escaping holds in subscriber greeting on every round, and trailing punctuation after
        // `{player}` is preserved intact (regression guard for message_format.cpp literalStart fix)!
        LOC_CHECK(ContainsSubstr(sub1.lastGreeting.View(), StringView("&lt;Hero&amp;1&gt;")));
        LOC_CHECK(!ContainsSubstr(sub1.lastGreeting.View(), StringView("<Hero")));
        if (StringView(uiTag) == StringView("en-US")) {
            LOC_TEXT(sub1.lastGreeting.View(), "Hello, &lt;Hero&amp;1&gt;!");
        }

        // Refresh owned UI bindings from active snapshot and verify zero dangling views & UTF-8 validity.
        const LocArg bindArgs[2] = {
            LocArg::FromString("player", "Unit_7"),
            LocArg::FromInt("count", static_cast<int64_t>(round % 105u)),
        };
        for (int b = 0; b < 4; ++b) {
            auto formatted = LOC_GET(server.Format(StringView(bindings[b].key), Span<const LocArg>(bindArgs, 2)));
            LOC_CHECK(ValidateUtf8(formatted.Data(), formatted.Size()).IsValid());
            bindings[b].rendered = std::move(formatted);
            bindings[b].generation = snap->generation;
            digest.RecordText(StringView(bindings[b].key), bindings[b].rendered.View());
        }
        // Also verify initial pinned snapshot (generation 1, en-US) is STILL safely readable after N switches!
        LOC_TEXT(LOC_GET(server.Format("ui.title", {}, pinnedInitial.Get())).View(), "Nova HUD");

        digest.RecordU64(StringView("round"), round);
        digest.RecordU64(StringView("gen"), snap->generation);
        digest.RecordU64(StringView("rtl"), snap->uiLocale.isRtl ? 1u : 0u);
        digest.RecordText(StringView("c_title"), consumerA.CommittedTitle());
        digest.RecordText(StringView("c_plural"), consumerA.CommittedPlural());

        // Unsubscribe churn handle on round % 5 == 0 and verify double-unsubscribe is rejected.
        if (round % 5u == 0u && hChurn.IsValid()) {
            const SubscriptionHandle stale = hChurn;
            LOC_OK(server.Unsubscribe(hChurn));
            LOC_ERR(server.Unsubscribe(stale), ErrorCode::NotFound);
            hChurn = SubscriptionHandle{};
        }
    }

    LOC_CHECK(server.SwitchCount() == 101u); // 1 initial + 100 hot switches
    LOC_CHECK(server.RollbackCount() == expectedRollbacks);
    LOC_CHECK(expectedRollbacks == 5u); // rounds 17, 34, 51, 68, 85
    LOC_CHECK(churnSub.invocations == churnSubscribedRounds);
    LOC_CHECK(churnSub.destroyHooks == 20u); // 100 / 5 unsubscribes

    // Cleanly unsubscribe persistent handles and detach consumers; verify destroy hooks fire.
    LOC_OK(server.Unsubscribe(h1));
    LOC_OK(server.Unsubscribe(h2));
    LOC_OK(server.Unsubscribe(h3));
    LOC_CHECK(sub1.destroyHooks == 1u && sub2.destroyHooks == 1u && sub3.destroyHooks == 1u);
    server.DetachConsumer(1001u);
    server.DetachConsumer(1002u);
    server.DetachConsumer(1003u);

    // 100-round standalone StringTable transactional hot-reload stress (frees old Storage every round under ASan)
    // proving owned copies survive table replacement with 0 UAF and 0 leaks.
    StringTable hotTable(allocator);
    LOC_OK(hotTable.LoadCsv("key,text,args,note\nk.live,init,,\n"));
    String lastSafeCopy(allocator);
    LOC_CHECK(lastSafeCopy.TryAssign(hotTable.Find("k.live")->text.View()));
    for (uint32_t r = 1; r <= 100u; ++r) {
        char payload[256]{};
        if (r % 10u == 0u) {
            // Every 10th round inject duplicate-key reload failure: old table & generation MUST survive!
            const uint64_t prevGen = hotTable.Generation();
            const int n = snprintf(payload, sizeof(payload),
                                   "key,text,args,note\nk.live,dup_v%u,,\nk.live,dup2,,\n", r);
            LOC_CHECK(n > 0);
            LOC_ERR(hotTable.LoadCsv(StringView(payload, static_cast<size_t>(n))), ErrorCode::DuplicateKey);
            LOC_CHECK(hotTable.Generation() == prevGen);
            LOC_TEXT(hotTable.Find("k.live")->text.View(), lastSafeCopy.View());
        } else {
            const int n = snprintf(payload, sizeof(payload),
                                   "key,text,args,note\nk.live,\"Round %u \xE6\x96\xB0\xE6\x98\x9F \xD9\x86\xD9\x88\xD9\x81\xD8\xA7 e\xCC\x81\",,\n",
                                   r);
            LOC_CHECK(n > 0);
            LOC_OK(hotTable.LoadCsv(StringView(payload, static_cast<size_t>(n))));
            const StringTableEntry* e = hotTable.Find("k.live");
            LOC_CHECK(e != nullptr);
            LOC_CHECK(ValidateUtf8(e->text.Data(), e->text.Size()).IsValid());
            LOC_CHECK(lastSafeCopy.TryAssign(e->text.View()));
            digest.RecordText(StringView("table_reload"), lastSafeCopy.View());
        }
    }
    LOC_CHECK(hotTable.Generation() == 91u); // 1 initial + 90 successful reloads
    digest.RecordU64(StringView("table_gen"), hotTable.Generation());

    // Verify lifted StringTable capacity (> 128 entries: 200 entries loaded, queried, and formatted with 0 leaks).
    {
        String largeCsv(allocator);
        LOC_CHECK(largeCsv.TryAppend("key,text,args,note\n"));
        for (uint32_t i = 0; i < 200u; ++i) {
            char row[64]{};
            const int n = snprintf(row, sizeof(row), "item.%u,Entry #%u,,\n", i, i);
            LOC_CHECK(n > 0 && static_cast<size_t>(n) < sizeof(row));
            LOC_CHECK(largeCsv.TryAppend(StringView(row, static_cast<size_t>(n))));
        }
        auto largeTable = LOC_GET(StringTable::ParseCsv(allocator, largeCsv.View()));
        LOC_CHECK(largeTable.Size() == 200u);
        LOC_TEXT(largeTable.Find("item.0")->text.View(), "Entry #0");
        LOC_TEXT(largeTable.Find("item.128")->text.View(), "Entry #128");
        LOC_TEXT(largeTable.Find("item.199")->text.View(), "Entry #199");
        digest.RecordU64(StringView("large_table_size"), largeTable.Size());
    }
}

// ===========================================================================
// CASE-05: C13 Complex-Text Layout Contract (UTF-8/16, Graphemes, BiDi,
//          Multi-line Wrapping, Caret/Selection Geometry & OOM Hardening)
// ===========================================================================
struct LocBidiFailingAllocator final : IAllocator {
    HeapAllocator heap;
    uint32_t remainingAllowed = 0;

    uint64_t InstanceId() const noexcept override { return heap.InstanceId(); }
    void* Allocate(size_t bytes, size_t alignment) noexcept override {
        if (remainingAllowed == 0) {
            return nullptr;
        }
        --remainingAllowed;
        return heap.Allocate(bytes, alignment);
    }
    bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
        return heap.Deallocate(ptr, bytes, alignment);
    }
};

void Case05ComplexTextLayoutContract(AllocatorContext allocator, DigestRecorder& digest) {
    // 1. UTF-8 <-> UTF-16 offset round-trips across ASCII, combining marks, CJK, and surrogate pairs.
    {
        // "e\u0301" (3B, 2u16) + "中" (3B, 1u16) + "🚀" (4B, 2u16) + "👨‍👩‍👧‍👦" (25B, 11u16)
        const StringView s(
            "e\xCC\x81\xE4\xB8\xAD\xF0\x9F\x9A\x80"
            "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7\xE2\x80\x8D\xF0\x9F\x91\xA6");
        LOC_CHECK(s.Size() == 35);
        const uint32_t u16Len = LOC_GET(MeasureUtf16Length(s));
        LOC_CHECK(u16Len == 16);
        digest.RecordU64(StringView("u16_len"), u16Len);

        const uint32_t bOffsets[] = {0, 1, 3, 6, 10, 35};
        const uint32_t uOffsets[] = {0, 1, 2, 3, 5, 16};
        for (size_t i = 0; i < 6; ++i) {
            LOC_CHECK(LOC_GET(Utf8ByteOffsetToUtf16Offset(s, bOffsets[i])) == uOffsets[i]);
            LOC_CHECK(LOC_GET(Utf16OffsetToUtf8ByteOffset(s, uOffsets[i])) == bOffsets[i]);
        }
        // Reject mid-surrogate and mid-UTF-8 offsets.
        LOC_ERR(Utf16OffsetToUtf8ByteOffset(s, 4), ErrorCode::InvalidArgument);  // middle of 🚀
        LOC_ERR(Utf16OffsetToUtf8ByteOffset(s, 6), ErrorCode::InvalidArgument);  // middle of 👨
        LOC_ERR(Utf8ByteOffsetToUtf16Offset(s, 7), ErrorCode::InvalidArgument);  // inside 🚀
        LOC_ERR(Utf8ByteOffsetToUtf16Offset(s, 36), ErrorCode::InvalidArgument); // past end

        // Segment into 4 grapheme clusters (combining mark + CJK + emoji + 7-cp ZWJ family).
        Array<GraphemeClusterSpan> clusters(allocator);
        LOC_OK(nova::i18n::SegmentGraphemeClusters(s, clusters));
        LOC_CHECK(clusters.Size() == 4);
        if (clusters.Size() == 4) {
            LOC_CHECK(clusters[0].HasFlag(ClusterFlags::HasCombiningMarks) && clusters[0].combiningMarkCount == 1);
            LOC_CHECK(clusters[1].script == ScriptRunKind::Cjk && !clusters[1].IsColorEmoji());
            LOC_CHECK(clusters[2].IsColorEmoji() && clusters[2].HasFlag(ClusterFlags::SurrogatePair));
            LOC_CHECK(clusters[3].IsColorEmoji() && clusters[3].HasFlag(ClusterFlags::HasZwj) &&
                      clusters[3].codePointCount == 7 && clusters[3].utf16Length == 11);
            digest.RecordU64(StringView("zwj_u16_len"), clusters[3].utf16Length);
        }
    }

    // 2. Regional indicators, VS15/VS16, CRLF, and line-break scanner.
    {
        const StringView flagsAndCrLf(
            "\xF0\x9F\x87\xBA\xF0\x9F\x87\xB8\xF0\x9F\x87\xAF\xF0\x9F\x87\xB5"
            "\xE2\x9D\xA4\xEF\xB8\x8F\xE2\x9D\xA4\xEF\xB8\x8E\r\nHi");
        Array<GraphemeClusterSpan> clusters(allocator);
        LOC_OK(nova::i18n::SegmentGraphemeClusters(flagsAndCrLf, clusters));
        // 🇺🇸, 🇯🇵, ❤️, ❤︎, \r\n, H, i -> 7 clusters
        LOC_CHECK(clusters.Size() == 7);
        if (clusters.Size() == 7) {
            LOC_CHECK(clusters[0].HasFlag(ClusterFlags::RegionalIndicator) && clusters[0].IsColorEmoji());
            LOC_CHECK(clusters[1].HasFlag(ClusterFlags::RegionalIndicator) && clusters[1].IsColorEmoji());
            LOC_CHECK(clusters[2].IsColorEmoji() && clusters[2].HasFlag(ClusterFlags::HasVariationSelector));
            LOC_CHECK(!clusters[3].IsColorEmoji() && clusters[3].HasFlag(ClusterFlags::HasVariationSelector));
            LOC_CHECK(clusters[4].IsLineBreak() && clusters[4].byteLength == 2);
            digest.RecordU64(StringView("flag_crlf_clusters"), clusters.Size());
        }
    }

    // 3. Mixed LTR/RTL BiDi runs with BiDi isolates (LRI/PDI), logical<->visual bijection,
    //    caret navigation, hit-testing, multi-line wrapping & selection rects.
    {
        const StringView bidiParagraph(
            "\xD8\xA7\xD9\x84\xD9\x86\xD9\x82\xD8\xA7\xD8\xB7 " // النقاط
            "\xE2\x81\xA6Nova 2026\xE2\x81\xA9 "                // LRI Nova 2026 PDI
            "\xD8\xB4\xD9\x84\xD9\x88\xD9\x85\n"                // شلوم + \n
            "Hi \xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D \xE4\xB8\xAD\xE6\x96\x87 \xF0\x9F\x91\xA9\xF0\x9F\x8F\xBD\xE2\x80\x8D\xF0\x9F\x92\xBB");
        ParagraphLayoutOptions opts{};
        opts.baseDirection = TextDirection::Auto;
        opts.maxWidth = 140.0f;
        opts.lineHeight = 22.0f;
        opts.defaultClusterAdvance = 10.0f;
        opts.wideClusterAdvance = 16.0f;
        opts.spaceAdvance = 6.0f;

        auto layout = LOC_GET(LayoutParagraph(allocator, bidiParagraph, opts));
        LOC_CHECK(!layout.certified);
        LOC_CHECK(layout.resolvedDirection == TextDirection::Rtl);
        LOC_CHECK(layout.LineCount() >= 2);
        LOC_CHECK(layout.VisualRunCount() >= 4);

        // Verify strict 1-to-1 logical <-> visual bijection across every cluster.
        const uint32_t n = layout.ClusterCount();
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t vis = layout.LogicalToVisualCluster(i);
            LOC_CHECK(vis < n);
            LOC_CHECK(layout.VisualToLogicalCluster(vis) == i);
        }
        digest.RecordU64(StringView("bidi_clusters"), n);
        digest.RecordU64(StringView("bidi_lines"), layout.LineCount());
        digest.RecordU64(StringView("bidi_runs"), layout.VisualRunCount());

        // Verify color emoji flag propagates onto the VisualRun containing 👩🏽‍💻.
        bool sawEmojiRun = false;
        bool sawRtlRun = false;
        bool sawLtrRun = false;
        for (size_t r = 0; r < layout.visualRuns.Size(); ++r) {
            const VisualRun& run = layout.visualRuns[r];
            if (run.hasColorEmoji) sawEmojiRun = true;
            if (run.IsRtl()) sawRtlRun = true;
            else sawLtrRun = true;
            LOC_CHECK(run.logicalClusterCount > 0);
            LOC_CHECK(run.byteOffset + run.byteLength <= bidiParagraph.Size());
        }
        LOC_CHECK(sawEmojiRun && sawRtlRun && sawLtrRun);

        // Selection clamping inside multi-byte UTF-8 and inside ZWJ emoji snaps safely.
        const uint32_t emojiStart = layout.clusters[n - 1u].byteOffset;
        const SelectionRange midEmoji{1, emojiStart + 5u}; // byte 1 is inside 2-byte Arabic letter, +5 inside ZWJ emoji
        const SelectionRange clamped = layout.ClampSelection(midEmoji);
        LOC_CHECK(clamped.anchorByteOffset == 0);
        LOC_CHECK(clamped.focusByteOffset == emojiStart);

        // ComputeSelectionRects spans lines and mixed BiDi runs cleanly.
        Array<SelectionRect> rects(allocator);
        LOC_OK(layout.ComputeSelectionRects(SelectionRange{0, static_cast<uint32_t>(bidiParagraph.Size())}, rects));
        LOC_CHECK(rects.Size() >= 2);
        digest.RecordU64(StringView("sel_rect_count"), rects.Size());

        // Caret logical sweep forward & backward across entire paragraph.
        CaretPosition c = layout.ResolveCaret(0);
        for (uint32_t i = 0; i < n; ++i) {
            const CaretPosition next = layout.MoveCaretLogical(c, +1);
            LOC_CHECK(next.clusterIndex == c.clusterIndex + 1u);
            LOC_CHECK(next.byteOffset > c.byteOffset);
            c = next;
        }
        LOC_CHECK(c.byteOffset == bidiParagraph.Size());
        for (uint32_t i = 0; i < n; ++i) {
            const CaretPosition prev = layout.MoveCaretLogical(c, -1);
            LOC_CHECK(prev.clusterIndex + 1u == c.clusterIndex);
            c = prev;
        }
        LOC_CHECK(c.byteOffset == 0);

        // Hit-test every cluster center and verify it resolves to that cluster's start or end.
        for (uint32_t i = 0; i < n; ++i) {
            const GraphemeClusterSpan& cl = layout.clusters[i];
            if (cl.advance <= 0.0f || cl.IsLineBreak()) {
                continue;
            }
            const ParagraphLine& ln = layout.lines[cl.lineIndex];
            const float cx = cl.VisualMinX() + 0.25f * cl.advance;
            const float cy = ln.y + 0.5f * ln.height;
            const CaretPosition hit = layout.HitTestPoint(cx, cy);
            LOC_CHECK(hit.lineIndex == cl.lineIndex);
            LOC_CHECK(hit.byteOffset == cl.byteOffset || hit.byteOffset == cl.ByteEnd());
        }
    }

    // 4. Exhaustive OOM allocator-failure sweep under ASan/UBSan: 0 leaks, clean OutOfMemory.
    {
        const StringView oomInput(
            "\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 Hi \xE4\xB8\xAD\xE6\x96\x87 "
            "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x92\xBB\r\nEnd");
        ParagraphLayoutOptions opts{};
        opts.maxWidth = 60.0f;
        bool reachedSuccess = false;
        uint32_t oomCount = 0;
        for (uint32_t budget = 0; budget < 64u; ++budget) {
            LocBidiFailingAllocator failAlloc;
            failAlloc.remainingAllowed = budget;
            {
                const AllocatorContext ctx = MakeAllocatorContext(failAlloc);
                auto layoutRes = LayoutParagraph(ctx, oomInput, opts);
                if (layoutRes.IsErr()) {
                    LOC_CHECK(layoutRes.Code() == ErrorCode::OutOfMemory);
                    ++oomCount;
                } else {
                    Array<SelectionRect> rects(ctx);
                    auto selRes = layoutRes.Value().ComputeSelectionRects(
                        SelectionRange{0, static_cast<uint32_t>(oomInput.Size())}, rects);
                    if (selRes.IsErr()) {
                        LOC_CHECK(selRes.Code() == ErrorCode::OutOfMemory);
                        ++oomCount;
                    } else {
                        reachedSuccess = true;
                    }
                }
            }
            LOC_CHECK(failAlloc.heap.ActiveCount() == 0 && failAlloc.heap.ActiveBytes() == 0);
            if (reachedSuccess) {
                break;
            }
        }
        LOC_CHECK(reachedSuccess && oomCount >= 3);
        digest.RecordU64(StringView("oom_sweep_passed"), reachedSuccess ? 1u : 0u);
    }

    // 5. CORE-42 (UAX #29 GB9c/GB11/RI+ZWJ, UAX #14 NBSP/NNBSP/WJ) & CORE-43 (Arabic-Indic digits,
    //    NBSP/NNBSP CS W4, multi-line B isolation, RTL hard-break hit-test, zero-width isolate caret).
    {
        Array<GraphemeClusterSpan> clusters(allocator);
        // G-02a: RI + ZWJ + Emoji must split into 2 clusters.
        LOC_OK(nova::i18n::SegmentGraphemeClusters(
            StringView("\xF0\x9F\x87\xBA\xE2\x80\x8D\xF0\x9F\x98\x80"), clusters));
        LOC_CHECK(clusters.Size() == 2);
        digest.RecordU64(StringView("core42_ri_zwj_clusters"), clusters.Size());

        // G-02b: Devanagari GB9c conjuncts क्ष and क्त्र stay 1 cluster; कत splits into 2.
        LOC_OK(nova::i18n::SegmentGraphemeClusters(StringView("\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7"), clusters));
        LOC_CHECK(clusters.Size() == 1 && clusters[0].codePointCount == 3);
        LOC_OK(nova::i18n::SegmentGraphemeClusters(
            StringView("\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xA4\xE0\xA5\x8D\xE0\xA4\xB0"), clusters));
        LOC_CHECK(clusters.Size() == 1 && clusters[0].codePointCount == 5);
        LOC_OK(nova::i18n::SegmentGraphemeClusters(StringView("\xE0\xA4\x95\xE0\xA4\xA4"), clusters));
        LOC_CHECK(clusters.Size() == 2);
        digest.RecordU64(StringView("core42_gb9c_ok"), 1u);

        // G-03: NBSP (U+00A0), NNBSP (U+202F), and Word Joiner (U+2060) emit 0 line breaks.
        Array<LineBreakOpportunity> ops(allocator);
        LOC_OK(ScanLineBreakOpportunities(StringView("100\xC2\xA0km"), ops));
        LOC_CHECK(ops.IsEmpty());
        LOC_OK(ScanLineBreakOpportunities(StringView("100\xE2\x80\xAF%"), ops));
        LOC_CHECK(ops.IsEmpty());
        LOC_OK(ScanLineBreakOpportunities(StringView("\xE4\xBD\xA0\xE2\x81\xA0\xE5\xA5\xBD"), ops));
        LOC_CHECK(ops.IsEmpty());
        digest.RecordU64(StringView("core42_nbsp_breaks"), ops.Size());

        // CORE-43: Arabic-Indic digits LTR inside RTL paragraph, NBSP CS W4 grouping, multi-line BiDi & caret.
        ParagraphLayoutOptions opts{};
        opts.baseDirection = TextDirection::Auto;
        opts.lineHeight = 20.0f;
        opts.defaultClusterAdvance = 10.0f;
        opts.spaceAdvance = 6.0f;

        LOC_CHECK(ResolveParagraphDirection(StringView("\xD9\xA1\xD9\xA2 ABC \xD7\x90\xD7\x91\xD7\x92"),
                                            TextDirection::Auto) == TextDirection::Ltr);

        auto arIndic = LOC_GET(LayoutParagraph(
            allocator, StringView("\xD8\xB3\xD8\xB9\xD8\xB1 \xD9\xA1\xD9\xA2\xD9\xA3 ABC"), opts));
        LOC_CHECK(!arIndic.certified && arIndic.resolvedDirection == TextDirection::Rtl && arIndic.ClusterCount() == 11);
        LOC_CHECK(!arIndic.clusters[4].IsRtl() && arIndic.clusters[4].bidiLevel == 2);
        LOC_CHECK(arIndic.clusters[4].VisualMinX() < arIndic.clusters[5].VisualMinX() &&
                  arIndic.clusters[5].VisualMinX() < arIndic.clusters[6].VisualMinX());
        LOC_CHECK(arIndic.clusters[10].VisualMaxX() < arIndic.clusters[4].VisualMinX());
        LOC_CHECK(arIndic.clusters[6].VisualMaxX() < arIndic.clusters[2].VisualMinX());

        auto arNbsp = LOC_GET(LayoutParagraph(allocator, StringView("\xD8\xB3\xD8\xB9\xD8\xB1 1\xC2\xA0" "000"), opts));
        LOC_CHECK(!arNbsp.clusters[4].IsRtl() && !arNbsp.clusters[5].IsRtl() && !arNbsp.clusters[6].IsRtl());
        LOC_CHECK(arNbsp.clusters[4].VisualMinX() < arNbsp.clusters[5].VisualMinX() &&
                  arNbsp.clusters[5].VisualMinX() < arNbsp.clusters[6].VisualMinX());

        // Multi-line RTL hard break hit-test stays on line 0; zero-width isolate caret never stalls.
        auto rtlLines = LOC_GET(LayoutParagraph(
            allocator, StringView("\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7\nNova"), opts));
        const CaretPosition hitLeft = rtlLines.HitTestPoint(-5.0f, 10.0f);
        LOC_CHECK(hitLeft.lineIndex == 0 && hitLeft.x <= 0.01f && hitLeft.byteOffset == 10u);

        const StringView isoLine(
            "\xD8\xB3\xD8\xB9\xD8\xB1 \xE2\x81\xA6Nova 2026\xE2\x81\xA9 \xD8\xB4\xD9\x84\xD9\x88\xD9\x85");
        auto isoLay = LOC_GET(LayoutParagraph(allocator, isoLine, opts));
        CaretPosition c = isoLay.HitTestPoint(-10.0f, 10.0f);
        uint32_t visSteps = 0;
        while (c.x < isoLay.totalWidth - 0.01f && visSteps < 40u) {
            const CaretPosition nxt = isoLay.MoveCaretVisual(c, +1);
            LOC_CHECK(nxt.x > c.x);
            c = nxt;
            ++visSteps;
        }
        LOC_CHECK(visSteps == 18u && c.x >= isoLay.totalWidth - 0.01f);
        Array<SelectionRect> isoRects(allocator);
        LOC_OK(isoLay.ComputeSelectionRects(SelectionRange{0, static_cast<uint32_t>(isoLine.Size())}, isoRects));
        for (size_t i = 0; i < isoRects.Size(); ++i) {
            LOC_CHECK(isoRects[i].width > 0.0f);
        }
        digest.RecordU64(StringView("core43_iso_vis_steps"), visSteps);
        digest.RecordU64(StringView("core43_iso_rects"), isoRects.Size());
    }
}

} // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);

    RunCase("CASE-01", "plurals_interpolation_malformed", &Case01PluralsInterpolationMalformed);
    RunCase("CASE-02", "cjk_rtl_bidi_combining_fallback", &Case02CjkRtlBidiCombiningFallback);
    RunCase("CASE-03", "missing_key_dev_vs_shipping", &Case03MissingKeyDevVsShipping);
    RunCase("CASE-04", "hot_switch_100_rounds_stress", &Case04HotSwitch100RoundsStress);
    RunCase("CASE-05", "c13_complex_text_layout_contract", &Case05ComplexTextLayoutContract);

    char globalSha[65]{};
    uint64_t globalFnv = 0;
    uint64_t globalRecords = 0;
    g_suite.globalDigest.Finalize(globalSha, globalFnv, globalRecords);

    printf("NOVA_LOC_BIDI_DIGEST records=%llu fnv=%016llx sha256=%s\n",
           static_cast<unsigned long long>(globalRecords),
           static_cast<unsigned long long>(globalFnv),
           globalSha);
    printf("NOVA_LOC_BIDI_TESTS summary cases=%u checks=%u failures=%u failed_cases=%u\n",
           g_suite.casesPassed + g_suite.failedCases,
           g_suite.totalChecks,
           g_suite.failures,
           g_suite.failedCases);
    if (g_suite.failures == 0 && g_suite.failedCases == 0) {
        printf("NOVA_LOC_BIDI_TESTS PASS\n");
        return 0;
    }
    printf("NOVA_LOC_BIDI_TESTS FAIL\n");
    return 1;
}
