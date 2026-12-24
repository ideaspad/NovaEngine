#include "localization.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
using namespace nova;
using namespace nova::i18n;

unsigned checks = 0;
unsigned groups = 0;

[[noreturn]] void Fail(int line) {
    fprintf(stderr, "check failed at line %d\n", line);
    exit(1);
}
void Check(bool ok, int line) {
    ++checks;
    if (!ok) {
        Fail(line);
    }
}
#define NOVA_CHECK(x) Check(bool(x), __LINE__)

template <class T> T Must(Result<T> result, int line) {
    if (!result) {
        const Error e = result.GetError();
        fprintf(stderr, "line %d error %u %.*s: %.*s pos=%u\n", line, unsigned(e.code), int(e.sourceTag.Size()),
                e.sourceTag.Data() ? e.sourceTag.Data() : "", int(e.message.Size()),
                e.message.Data() ? e.message.Data() : "", e.position);
        exit(1);
    }
    ++checks;
    return std::move(result.Value());
}
#define NOVA_GET(x) Must((x), __LINE__)

void MustOk(Result<void> result, int line) {
    if (!result) {
        const Error e = result.GetError();
        fprintf(stderr, "line %d error %u %.*s: %.*s pos=%u\n", line, unsigned(e.code), int(e.sourceTag.Size()),
                e.sourceTag.Data() ? e.sourceTag.Data() : "", int(e.message.Size()),
                e.message.Data() ? e.message.Data() : "", e.position);
        exit(1);
    }
    ++checks;
}
#define NOVA_OK(x) MustOk((x), __LINE__)

void CheckText(StringView actual, StringView expected, int line) {
    ++checks;
    if (actual != expected) {
        fprintf(stderr, "line %d text mismatch: got '%.*s' expected '%.*s'\n", line, int(actual.Size()),
                actual.Data() ? actual.Data() : "", int(expected.Size()),
                expected.Data() ? expected.Data() : "");
        exit(1);
    }
}
#define NOVA_TEXT(actual, expected) CheckText((actual), (expected), __LINE__)

void CopyText(char* destination, size_t capacity, StringView source) {
    if (!destination || capacity == 0) {
        return;
    }
    const size_t length = source.Size() < capacity - 1 ? source.Size() : capacity - 1;
    if (length != 0 && source.Data() != nullptr) {
        memcpy(destination, source.Data(), length);
    }
    destination[length] = '\0';
}

void Pass(const char* id) {
    ++groups;
    printf("%s ok\n", id);
}

bool ContainsText(StringView text, StringView needle) {
    if (needle.Size() == 0) {
        return true;
    }
    if (text.Size() < needle.Size() || text.Data() == nullptr || needle.Data() == nullptr) {
        return false;
    }
    for (size_t i = 0; i + needle.Size() <= text.Size(); ++i) {
        if (memcmp(text.Data() + i, needle.Data(), needle.Size()) == 0) {
            return true;
        }
    }
    return false;
}

uint32_t CodePointCount(StringView text) {
    uint32_t count = 0;
    size_t pos = 0;
    while (pos < text.Size()) {
        const unsigned char c = static_cast<unsigned char>(text.Data()[pos]);
        size_t length = 1;
        if ((c & 0xE0u) == 0xC0u) length = 2;
        else if ((c & 0xF0u) == 0xE0u) length = 3;
        else if ((c & 0xF8u) == 0xF0u) length = 4;
        pos += length;
        ++count;
    }
    return count;
}

LocaleId Locale(AllocatorContext allocator, const char* tag) {
    return NOVA_GET(ParseLocaleId(allocator, tag));
}

const char* kEnglishCsv =
    "key,text,args,note\n"
    "ui.title,Score,,\n"
    "shared,EN shared,,\n"
    "only.en,EN only,,\n"
    "coins,\"{count, plural, one {# coin} other {# coins}}\",count:number,\n";
const char* kZhHansCsv =
    "key,text,args,note\n"
    "ui.title,得分,,\n"
    "shared,简 shared,,\n"
    "zh.only,仅简体,,\n";
const char* kZhHantCsv =
    "key,text,args,note\n"
    "ui.title,得分繁,,\n"
    "hant.only,仅繁体,,\n";
const char* kArabicCsv =
    "key,text,args,note\n"
    "ui.title,نتيجة,,\n"
    "ar.only,عربي,,\n";

void SetupServer(LocalizationServer& server) {
    NOVA_OK(server.AddLocaleNode("en-US"));
    NOVA_OK(server.AddLocaleNode("zh-Hant-HK"));
    NOVA_OK(server.AddLocaleNode("zh-Hant"));
    NOVA_OK(server.AddLocaleNode("zh-Hans"));
    NOVA_OK(server.AddLocaleNode("ar-SA"));
    NOVA_OK(server.AddFallbackEdge("zh-Hant-HK", "zh-Hant"));
    NOVA_OK(server.AddFallbackEdge("zh-Hant", "zh-Hans"));
    NOVA_OK(server.AddFallbackEdge("zh-Hans", "en-US"));
    NOVA_OK(server.BuildFallbackGraph());
    NOVA_OK(server.LoadStringTable("en-US", kEnglishCsv, StringTableFormat::Csv));
    NOVA_OK(server.LoadStringTable("zh-Hans", kZhHansCsv, StringTableFormat::Csv));
    NOVA_OK(server.LoadStringTable("zh-Hant", kZhHantCsv, StringTableFormat::Csv));
    NOVA_OK(server.LoadStringTable("ar-SA", kArabicCsv, StringTableFormat::Csv));
}

Unique<LocalizationServer> MakeServer(AllocatorContext allocator) {
    Unique<LocalizationServer> server = MakeUnique<LocalizationServer>(allocator, allocator);
    if (!server) {
        Fail(__LINE__);
    }
    SetupServer(*server);
    return server;
}

// ===========================================================================
// LANG-01
// ===========================================================================
void TestLang01(AllocatorContext allocator) {
    // CSV with BOM, quoted comma/newline, arg schema and translator note.
    const char* bomCsv =
        "\xEF\xBB\xBFkey,text,args,note\n"
        "greet,\"Hello, {player}!\",player:string,\"note, with comma\"\n"
        "multiline,\"line one\nline two\",,\n"
        "coins,\"{count, plural, one {# coin} other {# coins}}\",count:number,coin note\n";
    auto parsed = NOVA_GET(StringTable::Parse(allocator, bomCsv, StringTableFormat::Csv));
    NOVA_CHECK(parsed.Size() == 3 && parsed.Generation() == 1);
    const StringTableEntry* greet = parsed.Find("greet");
    NOVA_CHECK(greet != nullptr);
    NOVA_TEXT(greet->text.View(), "Hello, {player}!");
    NOVA_TEXT(greet->note.View(), "note, with comma");
    NOVA_CHECK(greet->sourceLine == 2 && greet->schema.count == 1);
    NOVA_TEXT(greet->schema.args[0].name.View(), "player");
    NOVA_CHECK(greet->schema.args[0].type == ArgumentType::String);
    const StringTableEntry* multiline = parsed.Find("multiline");
    NOVA_CHECK(multiline != nullptr);
    NOVA_TEXT(multiline->text.View(), "line one\nline two");
    NOVA_CHECK(multiline->sourceLine == 3);
    const StringTableEntry* coins = parsed.Find("coins");
    NOVA_CHECK(coins != nullptr && coins->sourceLine == 5 && coins->schema.count == 1);
    NOVA_TEXT(coins->schema.args[0].name.View(), "count");
    NOVA_CHECK(coins->schema.args[0].type == ArgumentType::Number);

    // Duplicate CSV key localizes the exact physical source line (after a quoted multiline record).
    const char* duplicateCsv =
        "key,text,args,note\n"
        "a,one,,\n"
        "b,\"two\nlines\",,\n"
        "a,dup,,\n";
    auto duplicate = StringTable::ParseCsv(allocator, duplicateCsv);
    NOVA_CHECK(duplicate.IsErr() && duplicate.Code() == ErrorCode::DuplicateKey);
    NOVA_CHECK(duplicate.GetError().position == 5);
    NOVA_CHECK(duplicate.GetError().sourceTag == StringView("StringTable.CSV"));
    NOVA_CHECK(duplicate.GetError().message == StringView("duplicate key"));

    // Transactional reload: failed duplicate never mutates committed table or generation.
    auto committed = NOVA_GET(StringTable::ParseCsv(allocator, "key,text,args,note\na,one,,\nb,two,,\n"));
    const uint64_t generation = committed.Generation();
    auto rejected = committed.LoadCsv(duplicateCsv);
    NOVA_CHECK(rejected.IsErr() && rejected.Code() == ErrorCode::DuplicateKey && rejected.GetError().position == 5);
    NOVA_CHECK(committed.Generation() == generation && committed.Size() == 2);
    NOVA_TEXT(committed.Find("a")->text.View(), "one");
    NOVA_OK(committed.LoadCsv("key,text,args,note\na,uno,,\nc,tres,,\n"));
    NOVA_CHECK(committed.Generation() == generation + 1 && committed.Size() == 2);
    NOVA_TEXT(committed.Find("a")->text.View(), "uno");
    NOVA_CHECK(committed.Find("b") == nullptr);

    // Malformed CSV diagnostics.
    NOVA_CHECK(StringTable::ParseCsv(allocator, "key,text\nx,\"unterminated\n").IsErr());
    NOVA_CHECK(StringTable::ParseCsv(allocator, "key,text\nonlykey\n").IsErr());
    NOVA_CHECK(StringTable::ParseCsv(allocator, "key,text,args,note\nx,hi,n:bogus,\n").IsErr());
    NOVA_CHECK(StringTable::ParseCsv(allocator, "bad key,hi,,\n").IsErr());

    // Structured JSON string table (entries array with object and array arg schemas).
    const char* json =
        "{\n"
        "  \"table\": \"messages.ui\",\n"
        "  \"entries\": [\n"
        "    {\n"
        "      \"key\": \"greet\",\n"
        "      \"text\": \"Hello, {player}!\",\n"
        "      \"args\": {\"player\": \"string\"},\n"
        "      \"note\": \"json note\"\n"
        "    },\n"
        "    {\n"
        "      \"key\": \"coins\",\n"
        "      \"text\": \"{count, plural, one {# coin} other {# coins}}\",\n"
        "      \"args\": [{\"name\": \"count\", \"type\": \"number\"}]\n"
        "    },\n"
        "    {\"key\": \"escape\", \"text\": \"quote \\\" and \\u4e2d\\u6587 and \\uD83D\\uDE00\"}\n"
        "  ]\n"
        "}\n";
    auto jsonTable = NOVA_GET(StringTable::ParseJson(allocator, json));
    NOVA_CHECK(jsonTable.Size() == 3);
    NOVA_TEXT(jsonTable.Find("greet")->text.View(), "Hello, {player}!");
    NOVA_TEXT(jsonTable.Find("greet")->note.View(), "json note");
    NOVA_CHECK(jsonTable.Find("greet")->schema.count == 1 &&
               jsonTable.Find("greet")->schema.args[0].type == ArgumentType::String);
    NOVA_CHECK(jsonTable.Find("coins")->schema.count == 1 &&
               jsonTable.Find("coins")->schema.args[0].type == ArgumentType::Number);
    NOVA_CHECK(jsonTable.Find("escape") != nullptr);
    const char expectedEscape[] = "quote \" and \xE4\xB8\xAD\xE6\x96\x87 and \xF0\x9F\x98\x80";
    NOVA_TEXT(jsonTable.Find("escape")->text.View(), StringView(expectedEscape));

    // Direct map form with object and shorthand string values.
    const char* directJson =
        "{\"direct.key\": {\"text\": \"Direct, {x}\", \"args\": {\"x\": \"string\"}}, \"shorthand\": \"Plain\"}";
    auto direct = NOVA_GET(StringTable::ParseJson(allocator, directJson));
    NOVA_CHECK(direct.Size() == 2);
    NOVA_TEXT(direct.Find("direct.key")->text.View(), "Direct, {x}");
    NOVA_TEXT(direct.Find("shorthand")->text.View(), "Plain");

    // Duplicate JSON key localizes the exact key source line.
    const char* jsonDuplicate =
        "{\n"
        "  \"entries\": [\n"
        "    {\"key\": \"a\", \"text\": \"one\"},\n"
        "    {\n"
        "      \"key\": \"a\",\n"
        "      \"text\": \"two\"\n"
        "    }\n"
        "  ]\n"
        "}\n";
    auto jsonDup = StringTable::ParseJson(allocator, jsonDuplicate);
    NOVA_CHECK(jsonDup.IsErr() && jsonDup.Code() == ErrorCode::DuplicateKey);
    NOVA_CHECK(jsonDup.GetError().position == 5);
    NOVA_CHECK(jsonDup.GetError().sourceTag == StringView("StringTable.Json"));
    NOVA_CHECK(StringTable::ParseJson(allocator, "{\"entries\":[{\"key\":\"a\"}]}").IsErr());
    NOVA_CHECK(StringTable::ParseJson(allocator, "{\"a\":{\"text\":\"x\"},\"a\":{\"text\":\"y\"}}").IsErr());
    NOVA_CHECK(StringTable::ParseJson(allocator, "{\"entries\":[{\"key\":\"a\",\"text\":\"x\",}]}}").IsErr());
    NOVA_CHECK(StringTable::ParseJson(allocator, "{\"a\":{\"text\":\"x\",\"args\":{\"n\":\"bogus\"}}}").IsErr());
    Pass("LANG-01");
}

// ===========================================================================
// LANG-02
// ===========================================================================
Result<String> FormatWith(AllocatorContext allocator, const char* localeTag, const char* pattern,
                          Span<const LocArg> args) {
    LocaleId locale = NOVA_GET(ParseLocaleId(allocator, localeTag));
    auto message = NOVA_GET(CompiledMessage::Compile(allocator, StringView(pattern)));
    return message.Format(locale, args, allocator);
}

void TestLang02(AllocatorContext allocator) {
    // CLDR plural category rules.
    NOVA_CHECK(SelectPluralCategory("en", 0, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategory("en", 1, false) == PluralCategory::One);
    NOVA_CHECK(SelectPluralCategory("en", 2, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategory("en", 1, true) == PluralCategory::One);
    NOVA_CHECK(SelectPluralCategory("en", 2, true) == PluralCategory::Two);
    NOVA_CHECK(SelectPluralCategory("en", 3, true) == PluralCategory::Few);
    NOVA_CHECK(SelectPluralCategory("en", 4, true) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategory("en", 11, true) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategory("en", 21, true) == PluralCategory::One);
    NOVA_CHECK(SelectPluralCategory("en", 22, true) == PluralCategory::Two);
    NOVA_CHECK(SelectPluralCategory("en", 23, true) == PluralCategory::Few);
    NOVA_CHECK(SelectPluralCategory("zh", 1, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategory("zh", 2, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategory("zh", 0, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategory("ru", 1, false) == PluralCategory::One);
    NOVA_CHECK(SelectPluralCategory("ru", 2, false) == PluralCategory::Few);
    NOVA_CHECK(SelectPluralCategory("ru", 4, false) == PluralCategory::Few);
    NOVA_CHECK(SelectPluralCategory("ru", 5, false) == PluralCategory::Many);
    NOVA_CHECK(SelectPluralCategory("ru", 11, false) == PluralCategory::Many);
    NOVA_CHECK(SelectPluralCategory("ru", 12, false) == PluralCategory::Many);
    NOVA_CHECK(SelectPluralCategory("ru", 21, false) == PluralCategory::One);
    NOVA_CHECK(SelectPluralCategory("ru", 22, false) == PluralCategory::Few);
    NOVA_CHECK(SelectPluralCategory("ru", 0, false) == PluralCategory::Many);
    NOVA_CHECK(SelectPluralCategory("ar", 0, false) == PluralCategory::Zero);
    NOVA_CHECK(SelectPluralCategory("ar", 1, false) == PluralCategory::One);
    NOVA_CHECK(SelectPluralCategory("ar", 2, false) == PluralCategory::Two);
    NOVA_CHECK(SelectPluralCategory("ar", 3, false) == PluralCategory::Few);
    NOVA_CHECK(SelectPluralCategory("ar", 10, false) == PluralCategory::Few);
    NOVA_CHECK(SelectPluralCategory("ar", 11, false) == PluralCategory::Many);
    NOVA_CHECK(SelectPluralCategory("ar", 99, false) == PluralCategory::Many);
    NOVA_CHECK(SelectPluralCategory("ar", 100, false) == PluralCategory::Other);
    // de / fr / es / ja / ko / pt CLDR plural rules (cardinal, ordinal & decimals).
    NOVA_CHECK(SelectPluralCategory("de", 0, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategory("de", 1, false) == PluralCategory::One);
    NOVA_CHECK(SelectPluralCategory("de", 2, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategory("de", 1, true) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategoryDecimal("de", 1.0, false) == PluralCategory::One);
    NOVA_CHECK(SelectPluralCategoryDecimal("de", 1.5, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategory("fr", 0, false) == PluralCategory::One);
    NOVA_CHECK(SelectPluralCategory("fr", 1, false) == PluralCategory::One);
    NOVA_CHECK(SelectPluralCategory("fr", 2, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategory("fr", 1000000, false) == PluralCategory::Many);
    NOVA_CHECK(SelectPluralCategory("fr", 1, true) == PluralCategory::One);
    NOVA_CHECK(SelectPluralCategory("fr", 2, true) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategoryDecimal("fr", 0.5, false) == PluralCategory::One);
    NOVA_CHECK(SelectPluralCategoryDecimal("fr", 1.5, false) == PluralCategory::One);
    NOVA_CHECK(SelectPluralCategoryDecimal("fr", 2.5, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategory("es", 0, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategory("es", 1, false) == PluralCategory::One);
    NOVA_CHECK(SelectPluralCategory("es", 2, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategory("es", 1000000, false) == PluralCategory::Many);
    NOVA_CHECK(SelectPluralCategoryDecimal("es", 1.5, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategory("pt", 0, false) == PluralCategory::One);
    NOVA_CHECK(SelectPluralCategory("pt", 1, false) == PluralCategory::One);
    NOVA_CHECK(SelectPluralCategory("pt", 2, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategory("pt", 1000000, false) == PluralCategory::Many);
    NOVA_CHECK(SelectPluralCategoryDecimal("pt", 0.5, false) == PluralCategory::One);
    NOVA_CHECK(SelectPluralCategoryDecimal("pt", 1.5, false) == PluralCategory::One);
    NOVA_CHECK(SelectPluralCategoryDecimal("pt", 2.5, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategory("ja", 0, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategory("ja", 1, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategory("ko", 1, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategoryDecimal("en", 1.0, false) == PluralCategory::One);
    NOVA_CHECK(SelectPluralCategoryDecimal("en", 1.5, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategoryDecimal("ru", 1.5, false) == PluralCategory::Other);
    NOVA_CHECK(SelectPluralCategoryDecimal("ar", 1.5, false) == PluralCategory::Other);

    // en plural / ordinal.
    const char* enCoins = "{count, plural, one {# coin} other {# coins}}";
    const LocArg one = LocArg::FromInt("count", 1);
    const LocArg two = LocArg::FromInt("count", 2);
    const LocArg zero = LocArg::FromInt("count", 0);
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", enCoins, Span<const LocArg>(&one, 1))).View(), "1 coin");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", enCoins, Span<const LocArg>(&two, 1))).View(), "2 coins");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", enCoins, Span<const LocArg>(&zero, 1))).View(), "0 coins");
    const char* enOrdinal = "{n, selectordinal, one {#st} two {#nd} few {#rd} other {#th}}";
    const int64_t ordinals[] = {1, 2, 3, 4, 11, 21, 22, 23};
    const char* ordinalExpected[] = {"1st", "2nd", "3rd", "4th", "11th", "21st", "22nd", "23rd"};
    for (size_t i = 0; i < 8; ++i) {
        const LocArg arg = LocArg::FromInt("n", ordinals[i]);
        NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", enOrdinal, Span<const LocArg>(&arg, 1))).View(),
                  ordinalExpected[i]);
    }

    // zh / ru / ar plural categories.
    const LocArg five = LocArg::FromInt("count", 5);
    const LocArg twentyOne = LocArg::FromInt("count", 21);
    const LocArg eleven = LocArg::FromInt("count", 11);
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "zh-Hans-CN", "{count, plural, other {# 枚金币}}",
                                  Span<const LocArg>(&five, 1)))
                  .View(),
              "5 枚金币");
    const char* ruPattern =
        "{count, plural, one {# монета} few {# монеты} many {# монет} other {# монеты}}";
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "ru-RU", ruPattern, Span<const LocArg>(&one, 1))).View(),
              "1 монета");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "ru-RU", ruPattern, Span<const LocArg>(&two, 1))).View(),
              "2 монеты");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "ru-RU", ruPattern, Span<const LocArg>(&five, 1))).View(),
              "5 монет");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "ru-RU", ruPattern, Span<const LocArg>(&twentyOne, 1))).View(),
              "21 монета");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "ru-RU", ruPattern, Span<const LocArg>(&eleven, 1))).View(),
              "11 монет");
    const char* arPattern =
        "{count, plural, zero {Z#} one {O#} two {T#} few {F#} many {M#} other {X#}}";
    const int64_t arCounts[] = {0, 1, 2, 3, 11, 100};
    const char* arExpected[] = {"Z0", "O1", "T2", "F3", "M11", "X100"};
    for (size_t i = 0; i < 6; ++i) {
        const LocArg arg = LocArg::FromInt("count", arCounts[i]);
        NOVA_TEXT(NOVA_GET(FormatWith(allocator, "ar-SA", arPattern, Span<const LocArg>(&arg, 1))).View(),
                  arExpected[i]);
    }
    NOVA_CHECK(SelectPluralCategory("ar", 0, false) == PluralCategory::Zero);

    // =N exact match rules & decimal plural selection.
    const char* exactPattern = "{count, plural, =0 {none} =1 {single} =1.5 {one and a half} one {# one} other {# many}}";
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", exactPattern, Span<const LocArg>(&zero, 1))).View(), "none");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", exactPattern, Span<const LocArg>(&one, 1))).View(), "single");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "fr-FR", exactPattern, Span<const LocArg>(&zero, 1))).View(), "none");
    const LocArg half = LocArg::FromFloat("count", 0.5);
    const LocArg onePointFive = LocArg::FromFloat("count", 1.5);
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "fr-FR", exactPattern, Span<const LocArg>(&half, 1))).View(), "0.5 one");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", exactPattern, Span<const LocArg>(&half, 1))).View(), "0.5 many");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", exactPattern, Span<const LocArg>(&onePointFive, 1))).View(),
              "one and a half");
    // Nearby selectors remain distinct. The order of branches must not
    // change the result for numbers within the old epsilon of each other.
    const char* closePattern =
        "{count, plural, =0.3 {a} =0.30000000000000004 {b} =1 {c} =1.0000000001 {d} other {miss}}";
    const double closeValues[] = {0.3, 0.30000000000000004, 1.0, 1.0000000001, 1.0000000002};
    const char* closeExpected[] = {"a", "b", "c", "d", "miss"};
    for (size_t i = 0; i < 5; ++i) {
        const LocArg arg = LocArg::FromFloat("count", closeValues[i]);
        NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", closePattern, Span<const LocArg>(&arg, 1))).View(),
                  closeExpected[i]);
    }
    const char* bigPattern = "{count, plural, =9007199254740993 {odd} other {miss}}";
    const LocArg bigInt = LocArg::FromInt("count", 9007199254740993ll);
    const LocArg bigFloat = LocArg::FromFloat("count", 9007199254740992.0);
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", bigPattern, Span<const LocArg>(&bigInt, 1))).View(), "odd");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", bigPattern, Span<const LocArg>(&bigFloat, 1))).View(), "miss");
    NOVA_CHECK(!CompiledMessage::Compile(allocator, "{count, plural, =1.01 {a} =1.010 {b} other {miss}}"));
    NOVA_CHECK(!CompiledMessage::Compile(allocator, "{count, plural, =1.00000000000000001 {a} other {miss}}"));
    const char* enDecimal = "{count, plural, one {# unit} other {# units}}";
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", enDecimal, Span<const LocArg>(&onePointFive, 1))).View(),
              "1.5 units");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "de-DE", enDecimal, Span<const LocArg>(&onePointFive, 1))).View(),
              "1.5 units");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "fr-FR", enDecimal, Span<const LocArg>(&onePointFive, 1))).View(),
              "1.5 unit");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "pt-BR", enDecimal, Span<const LocArg>(&onePointFive, 1))).View(),
              "1.5 unit");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "es-ES", enDecimal, Span<const LocArg>(&onePointFive, 1))).View(),
              "1.5 units");
    const char* frOrdinal = "{n, selectordinal, one {#er} other {#e}}";
    const LocArg nOne = LocArg::FromInt("n", 1);
    const LocArg nTwo = LocArg::FromInt("n", 2);
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "fr-FR", frOrdinal, Span<const LocArg>(&nOne, 1))).View(), "1er");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "fr-FR", frOrdinal, Span<const LocArg>(&nTwo, 1))).View(), "2e");

    // select + nested plural + # propagation.
    const char* selectPattern = "{gender, select, male {He} female {She} other {They}}";
    const LocArg male = LocArg::FromString("gender", "male");
    const LocArg female = LocArg::FromString("gender", "female");
    const LocArg unknown = LocArg::FromString("gender", "robot");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", selectPattern, Span<const LocArg>(&male, 1))).View(), "He");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", selectPattern, Span<const LocArg>(&female, 1))).View(),
              "She");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", selectPattern, Span<const LocArg>(&unknown, 1))).View(),
              "They");
    const char* nested =
        "{count, plural, one {{gender, select, male {his # coin} other {their # coin}}} other {# coins}}";
    const LocArg nestedArgs[2] = {one, male};
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", nested, Span<const LocArg>(nestedArgs, 2))).View(),
              "his 1 coin");
    const LocArg nestedArgs2[2] = {one, female};
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", nested, Span<const LocArg>(nestedArgs2, 2))).View(),
              "their 1 coin");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", nested, Span<const LocArg>(&two, 1))).View(), "2 coins");

    // Escaped {{ / }} and argument markup escaping.
    const LocArg name = LocArg::FromString("name", "A");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", "Use {{braces}} and {name}", Span<const LocArg>(&name, 1)))
                  .View(),
              "Use {braces} and A");
    const LocArg html = LocArg::FromString("player", "<b>&\"'");
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", "{player}", Span<const LocArg>(&html, 1))).View(),
              "&lt;b&gt;&amp;&quot;&#39;");
    // Number formatting and optional whitespace around a simple placeholder.
    const LocArg number = LocArg::FromInt("count", 42);
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", "{count, number}", Span<const LocArg>(&number, 1))).View(),
              "42");
    const LocArg decimal = LocArg::FromFloat("count", 12.25);
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", "{ count }", Span<const LocArg>(&decimal, 1))).View(),
              "12.25");
    const LocArg wholeFloat = LocArg::FromFloat("count", 12.0);
    NOVA_TEXT(NOVA_GET(FormatWith(allocator, "en-US", "{count, number}", Span<const LocArg>(&wholeFloat, 1))).View(),
              "12");
}

// Keep large compiler results out of the nested formatting stack on wasm32
// (including sanitizer redzones on the default 64 KiB stack).
void TestLang02ArgumentErrors(AllocatorContext allocator) {
    // Missing required argument: exact diagnostic source/position.
    LocaleId en = Locale(allocator, "en-US");
    auto missingMessage = NOVA_GET(CompiledMessage::Compile(allocator, "Hi {player}"));
    auto missingResult = missingMessage.Format(en, Span<const LocArg>(nullptr, 0), allocator);
    NOVA_CHECK(missingResult.IsErr() && missingResult.Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(missingResult.GetError().sourceTag == StringView("MessageFormat"));
    NOVA_CHECK(missingResult.GetError().message == StringView("missing required argument"));
    NOVA_CHECK(missingResult.GetError().position == 3);
    auto missingPluralSelector =
        NOVA_GET(CompiledMessage::Compile(allocator, "{count, plural, other {#}}"));
    auto missingSelectorResult = missingPluralSelector.Format(en, Span<const LocArg>(nullptr, 0), allocator);
    NOVA_CHECK(missingSelectorResult.IsErr() && missingSelectorResult.GetError().position == 0);
    // Runtime type mismatch.
    const LocArg textArg = LocArg::FromString("count", "five");
    auto wrongType = missingPluralSelector.Format(en, Span<const LocArg>(&textArg, 1), allocator);
    NOVA_CHECK(wrongType.IsErr() && wrongType.GetError().message == StringView("plural selector requires number"));
    auto selectMessage = NOVA_GET(CompiledMessage::Compile(allocator, "{gender, select, other {x}}"));
    const LocArg intGender = LocArg::FromInt("gender", 2);
    auto selectWrong = selectMessage.Format(en, Span<const LocArg>(&intGender, 1), allocator);
    NOVA_CHECK(selectWrong.IsErr() && selectWrong.GetError().message == StringView("select selector requires string"));
}

void TestLang02PatternErrors(AllocatorContext allocator) {
    // Malformed placeholders: exact code/message/position.
    struct BadCase {
        const char* pattern;
        ErrorCode code;
        const char* message;
        uint32_t position;
    };
    const BadCase bad[] = {
        {"bad {player", ErrorCode::InvalidEncoding, "unclosed placeholder", 4},
        {"bad {}", ErrorCode::InvalidEncoding, "malformed placeholder", 4},
        {"bad {a, bogus}", ErrorCode::InvalidEncoding, "unknown placeholder type", 4},
        {"bad {a, plural, one {x}}", ErrorCode::InvalidArgument, "missing other branch", 4},
        {"bad {a, plural, other {x}, other {y}}", ErrorCode::InvalidArgument, "duplicate branch key", 4},
        {"bad {a, plural, weird {x}, other {y}}", ErrorCode::InvalidArgument, "unknown plural category", 4},
        {"bad {a, plural, =0 {x}, =0.0 {y}, other {z}}", ErrorCode::InvalidArgument, "duplicate branch key", 4},
        {"bad {a, plural, =abc {x}, other {y}}", ErrorCode::InvalidEncoding, "malformed placeholder", 4},
        {"bad {a, plural, =0 {x}}", ErrorCode::InvalidArgument, "missing other branch", 4},
        {"bad }", ErrorCode::InvalidEncoding, "malformed placeholder", 4},
    };
    for (const BadCase& item : bad) {
        auto compiled = CompiledMessage::Compile(allocator, StringView(item.pattern));
        NOVA_CHECK(compiled.IsErr());
        if (compiled.IsErr()) {
            const Error& error = compiled.GetError();
            NOVA_CHECK(error.code == item.code);
            NOVA_CHECK(error.sourceTag == StringView("MessageFormat"));
            NOVA_CHECK(error.message == StringView(item.message));
            NOVA_CHECK(error.position == item.position);
        }
    }
    ArgSchema schema;
    NOVA_OK(schema.Add(allocator, "count", ArgumentType::Number));
    auto undeclared = CompiledMessage::Compile(allocator, "{other}", &schema);
    NOVA_CHECK(undeclared.IsErr() && undeclared.Code() == ErrorCode::InvalidArgument &&
               undeclared.GetError().message == StringView("undeclared argument") &&
               undeclared.GetError().position == 0);
    ArgSchema playerString;
    NOVA_OK(playerString.Add(allocator, "player", ArgumentType::String));
    auto pluralType = CompiledMessage::Compile(allocator, "{player, plural, other {x}}", &playerString);
    NOVA_CHECK(pluralType.IsErr() && pluralType.GetError().message == StringView("plural selector requires number"));
    Pass("LANG-02");
}

// ===========================================================================
// LANG-03
// ===========================================================================
void TestLang03(AllocatorContext allocator) {
    LocaleId zh = Locale(allocator, "zh-hans-cn");
    NOVA_TEXT(zh.Tag(), "zh-Hans-CN");
    NOVA_TEXT(zh.language.View(), "zh");
    NOVA_TEXT(zh.script.View(), "Hans");
    NOVA_TEXT(zh.region.View(), "CN");
    NOVA_CHECK(!zh.isRtl);
    LocaleId hant = Locale(allocator, "zh-hant-hk");
    NOVA_TEXT(hant.Tag(), "zh-Hant-HK");
    LocaleId en = Locale(allocator, "en-US");
    NOVA_TEXT(en.Tag(), "en-US");
    LocaleId ar = Locale(allocator, "ar-sa");
    NOVA_TEXT(ar.Tag(), "ar-SA");
    NOVA_CHECK(ar.isRtl);
    LocaleId he = Locale(allocator, "he");
    NOVA_CHECK(he.isRtl && he.script.IsEmpty() && he.region.IsEmpty());
    LocaleId es419 = Locale(allocator, "es-419");
    NOVA_TEXT(es419.Tag(), "es-419");
    NOVA_TEXT(es419.region.View(), "419");
    LocaleId zhOnly = Locale(allocator, "ZH");
    NOVA_TEXT(zhOnly.Tag(), "zh");
    LocaleId zhHant = Locale(allocator, "ZH-HANT");
    NOVA_TEXT(zhHant.Tag(), "zh-Hant");

    const char* invalidTags[] = {"", "e", "en-USA", "en-US-Latn", "en--US", "-en", "en-", "en_US", "123",
                                 "en-US-extra", "en-a-b", "en-12", "en-US!"};
    for (const char* tag : invalidTags) {
        auto parsed = ParseLocaleId(allocator, StringView(tag));
        NOVA_CHECK(parsed.IsErr());
        if (parsed.IsErr()) {
            NOVA_CHECK(parsed.GetError().sourceTag == StringView("LocaleId"));
            NOVA_CHECK(parsed.GetError().code == ErrorCode::InvalidEncoding ||
                       parsed.GetError().code == ErrorCode::OutOfMemory);
        }
    }

    // Deterministic fallback graph chain.
    auto graphOwner = MakeUnique<LocaleFallbackGraph>(allocator, allocator);
    NOVA_CHECK(graphOwner);
    auto& graph = *graphOwner;
    NOVA_OK(graph.AddLocale("zh-Hant-HK"));
    NOVA_OK(graph.AddLocale("zh-Hant"));
    NOVA_OK(graph.AddLocale("zh-Hans"));
    NOVA_OK(graph.AddLocale("en-US"));
    NOVA_CHECK(graph.AddLocale("zh-hant-hk").Code() == ErrorCode::AlreadyExists);
    NOVA_OK(graph.AddFallback("zh-Hant-HK", "zh-Hant"));
    NOVA_OK(graph.AddFallback("zh-Hant", "zh-Hans"));
    NOVA_OK(graph.AddFallback("zh-Hans", "en-US"));
    NOVA_CHECK(graph.AddFallback("zh-Hans", "en-US").Code() == ErrorCode::AlreadyExists);
    NOVA_CHECK(graph.AddFallback("zh-Hans", "ja-JP").Code() == ErrorCode::NotFound);
    Array<String> chain(allocator);
    NOVA_CHECK(graph.ResolveChain("zh-Hant-HK", chain).Code() == ErrorCode::InvalidState);
    NOVA_OK(graph.Build());
    NOVA_OK(graph.ResolveChain("zh-Hant-HK", chain));
    NOVA_CHECK(chain.Size() == 4);
    NOVA_TEXT(chain.Data()[0].View(), "zh-Hant-HK");
    NOVA_TEXT(chain.Data()[1].View(), "zh-Hant");
    NOVA_TEXT(chain.Data()[2].View(), "zh-Hans");
    NOVA_TEXT(chain.Data()[3].View(), "en-US");
    NOVA_OK(graph.ResolveChain("zh-Hans", chain));
    NOVA_CHECK(chain.Size() == 2);
    NOVA_TEXT(chain.Data()[0].View(), "zh-Hans");
    NOVA_TEXT(chain.Data()[1].View(), "en-US");
    NOVA_CHECK(graph.ResolveChain("xx-YY", chain).Code() == ErrorCode::NotFound);
    NOVA_CHECK(graph.AddLocale("fr-FR").Code() == ErrorCode::InvalidState);

    // Deterministic order and deduplication with multiple edges.
    auto multiOwner = MakeUnique<LocaleFallbackGraph>(allocator, allocator);
    NOVA_CHECK(multiOwner);
    auto& multi = *multiOwner;
    NOVA_OK(multi.AddLocale("fr-CA"));
    NOVA_OK(multi.AddLocale("fr-FR"));
    NOVA_OK(multi.AddLocale("fr"));
    NOVA_OK(multi.AddLocale("en-US"));
    NOVA_OK(multi.AddFallback("fr-CA", "fr-FR"));
    NOVA_OK(multi.AddFallback("fr-CA", "fr"));
    NOVA_OK(multi.AddFallback("fr-FR", "fr"));
    NOVA_OK(multi.AddFallback("fr", "en-US"));
    NOVA_OK(multi.Build());
    NOVA_OK(multi.ResolveChain("fr-CA", chain));
    NOVA_CHECK(chain.Size() == 4);
    NOVA_TEXT(chain.Data()[0].View(), "fr-CA");
    NOVA_TEXT(chain.Data()[1].View(), "fr-FR");
    NOVA_TEXT(chain.Data()[2].View(), "fr");
    NOVA_TEXT(chain.Data()[3].View(), "en-US");

    // Cycles and depth limit.
    auto cycleOwner = MakeUnique<LocaleFallbackGraph>(allocator, allocator);
    NOVA_CHECK(cycleOwner);
    auto& cycle = *cycleOwner;
    NOVA_OK(cycle.AddLocale("en-US"));
    NOVA_OK(cycle.AddLocale("fr-FR"));
    NOVA_OK(cycle.AddLocale("de-DE"));
    NOVA_OK(cycle.AddFallback("en-US", "fr-FR"));
    NOVA_OK(cycle.AddFallback("fr-FR", "de-DE"));
    NOVA_OK(cycle.AddFallback("de-DE", "en-US"));
    auto cyclic = cycle.Build();
    NOVA_CHECK(cyclic.IsErr() && cyclic.Code() == ErrorCode::CyclicDependency);
    NOVA_CHECK(cyclic.GetError().sourceTag == StringView("LocaleFallbackGraph"));
    auto selfLoopOwner = MakeUnique<LocaleFallbackGraph>(allocator, allocator);
    NOVA_CHECK(selfLoopOwner);
    auto& selfLoop = *selfLoopOwner;
    NOVA_OK(selfLoop.AddLocale("en-US"));
    NOVA_OK(selfLoop.AddFallback("en-US", "en-US"));
    NOVA_CHECK(selfLoop.Build().Code() == ErrorCode::CyclicDependency);
    auto deepOwner = MakeUnique<LocaleFallbackGraph>(allocator, allocator);
    NOVA_CHECK(deepOwner);
    auto& deep = *deepOwner;
    const char* deepTags[] = {"aa", "ab", "ac", "ad", "ae", "af", "ag", "ah", "ai", "aj", "ak"};
    for (const char* tag : deepTags) {
        NOVA_OK(deep.AddLocale(tag));
    }
    for (size_t i = 0; i + 1 < sizeof(deepTags) / sizeof(deepTags[0]); ++i) {
        NOVA_OK(deep.AddFallback(deepTags[i], deepTags[i + 1]));
    }
    auto deepResult = deep.Build();
    NOVA_CHECK(deepResult.IsErr() && deepResult.Code() == ErrorCode::Overflow);

    // Per-key fallback on the server, including plural rules from fallback locale.
    auto serverPtr = MakeServer(allocator);
    LocalizationServer& server = *serverPtr;
    NOVA_OK(server.SetActiveLocale("zh-Hant-HK"));
    NOVA_CHECK(server.Snapshot()->uiFallbackCount == 4);
    NOVA_TEXT(server.Format("ui.title", {}).Value().View(), "得分繁");
    NOVA_TEXT(server.Format("hant.only", {}).Value().View(), "仅繁体");
    NOVA_TEXT(server.Format("zh.only", {}).Value().View(), "仅简体");
    NOVA_TEXT(server.Format("shared", {}).Value().View(), "简 shared");
    NOVA_TEXT(server.Format("only.en", {}).Value().View(), "EN only");
    const LocArg enOne = LocArg::FromInt("count", 1);
    const LocArg enTwo = LocArg::FromInt("count", 2);
    NOVA_TEXT(server.Format("coins", Span<const LocArg>(&enOne, 1)).Value().View(), "1 coin");
    NOVA_TEXT(server.Format("coins", Span<const LocArg>(&enTwo, 1)).Value().View(), "2 coins");
    NOVA_TEXT(server.Get("zh.only", server.Snapshot().Get()), "仅简体");
    const uint64_t missingBefore = server.MissingKeyCount();
    NOVA_TEXT(server.Format("no.such.key", {}).Value().View(), "[MISSING:no.such.key]");
    NOVA_TEXT(server.Format("no.such.key", {}).Value().View(), "[MISSING:no.such.key]");
    NOVA_CHECK(server.MissingKeyCount() == missingBefore + 2 && server.DistinctMissingKeyCount() == 1);
    server.SetDevelopmentMode(false);
    NOVA_TEXT(server.Format("no.such.key", {}).Value().View(), "[MISSING]");
    // Register in reverse order. A missing traditional translation first uses
    // simplified Chinese, and only then the project's English fallback.
    auto project = MakeUnique<LocalizationServer>(allocator, allocator);
    NOVA_CHECK(project);
    NOVA_OK(project->AddLocaleNode("zh-Hant"));
    NOVA_OK(project->AddLocaleNode("en-US"));
    NOVA_OK(project->AddLocaleNode("zh-Hans"));
    NOVA_OK(project->LoadStringTable("en-US", "label,EN\nonly,only EN\n", StringTableFormat::Csv));
    NOVA_OK(project->LoadStringTable("zh-Hans", "label,简体\n", StringTableFormat::Csv));
    NOVA_OK(project->LoadStringTable("zh-Hant", "other,繁體\n", StringTableFormat::Csv));
    NOVA_OK(project->BuildProjectFallbackGraph());
    NOVA_OK(project->SetActiveLocale("zh-Hant"));
    NOVA_TEXT(project->Get("label"), "简体");
    NOVA_TEXT(project->Get("only"), "only EN");
    NOVA_CHECK(project->SetActiveLocale("fr-FR").IsErr());
    NOVA_TEXT(project->Get("label"), "简体");
    NOVA_OK(project->SetActiveLocale("en-US"));
    NOVA_TEXT(project->Get("label"), "EN");
    auto noEnglish = MakeUnique<LocalizationServer>(allocator, allocator);
    NOVA_CHECK(noEnglish);
    NOVA_OK(noEnglish->AddLocaleNode("ja-JP"));
    NOVA_OK(noEnglish->AddLocaleNode("zh-Hans"));
    NOVA_OK(noEnglish->LoadStringTable("zh-Hans", "label,CN\n", StringTableFormat::Csv));
    NOVA_OK(noEnglish->LoadStringTable("ja-JP", "only,JP\n", StringTableFormat::Csv));
    NOVA_OK(noEnglish->BuildProjectFallbackGraph());
    NOVA_OK(noEnglish->SetActiveLocale("zh-Hans"));
    NOVA_CHECK(noEnglish->Snapshot()->uiFallbackCount == 1);
    NOVA_CHECK(noEnglish->Get("only").IsEmpty());
    Pass("LANG-03");
}

// ===========================================================================
// LOC-01
// ===========================================================================
struct RecordingConsumer final : ILocaleConsumer {
    LocalizationServer* server = nullptr;
    const char* key = "ui.title";
    bool failPrepare = false;
    uint64_t appliedGeneration = 0;
    uint64_t layoutGeneration = 0;
    uint32_t prepareCalls = 0;
    uint32_t commitCalls = 0;
    uint32_t rollbackCalls = 0;
    char pendingText[128]{};
    char liveText[128]{};

    Result<void> PrepareLocale(const LocaleSnapshot& candidate, const LocaleSnapshot& current) override {
        (void)current;
        ++prepareCalls;
        if (failPrepare) {
            return Error{ErrorCode::InvalidState, StringView("Consumer"), StringView("binding failed"), 0};
        }
        if (server == nullptr) {
            return Error{ErrorCode::InvalidState, StringView("Consumer"), StringView("no server"), 0};
        }
        auto text = server->Format(StringView(key), Span<const LocArg>(), &candidate);
        if (!text) {
            return text.GetError();
        }
        CopyText(pendingText, sizeof(pendingText), text.Value().View());
        return Result<void>::Success();
    }
    void CommitLocale(const LocaleSnapshot& candidate) noexcept override {
        ++commitCalls;
        CopyText(liveText, sizeof(liveText), StringView(pendingText));
        appliedGeneration = candidate.generation;
        layoutGeneration = candidate.generation;
    }
    void RollbackLocale(const LocaleSnapshot& previous) noexcept override {
        ++rollbackCalls;
        appliedGeneration = previous.generation;
    }
    uint64_t AppliedGeneration() const noexcept override { return appliedGeneration; }
};

struct ChangeCapture {
    uint32_t calls = 0;
    uint64_t oldGeneration = 0;
    uint64_t newGeneration = 0;
};
void OnLocaleChanged(void* context, const LocaleSnapshot& oldSnapshot, const LocaleSnapshot& newSnapshot) {
    auto* capture = static_cast<ChangeCapture*>(context);
    ++capture->calls;
    capture->oldGeneration = oldSnapshot.generation;
    capture->newGeneration = newSnapshot.generation;
}

void TestLoc01(AllocatorContext allocator) {
    auto serverPtr = MakeServer(allocator);
    LocalizationServer& server = *serverPtr;
    RecordingConsumer first;
    first.server = &server;
    RecordingConsumer second;
    second.server = &server;
    second.key = "shared";
    NOVA_OK(server.AttachConsumer(101, &first));
    NOVA_OK(server.AttachConsumer(102, &second));
    NOVA_CHECK(server.AttachConsumer(101, &first).Code() == ErrorCode::AlreadyExists);
    ChangeCapture capture{};
    SubscriptionHandle handle = server.Subscribe(201, Callback<void(const LocaleSnapshot&, const LocaleSnapshot&)>(
                                                          &OnLocaleChanged, &capture));
    NOVA_CHECK(handle.IsValid());

    NOVA_OK(server.SetActiveLocale("en-US"));
    NOVA_CHECK(server.Generation() == 1 && first.appliedGeneration == 1 && second.appliedGeneration == 1);
    NOVA_TEXT(StringView(first.liveText), "Score");
    NOVA_TEXT(StringView(second.liveText), "EN shared");
    NOVA_CHECK(first.layoutGeneration == 1 && second.layoutGeneration == 1);
    NOVA_CHECK(capture.calls == 1 && capture.oldGeneration == 1 && capture.newGeneration == 1);

    NOVA_OK(server.SetActiveLocale("zh-Hans"));
    NOVA_CHECK(server.Generation() == 2);
    NOVA_CHECK(first.appliedGeneration == 2 && second.appliedGeneration == 2);
    NOVA_CHECK(first.layoutGeneration == 2 && second.layoutGeneration == 2);
    NOVA_TEXT(StringView(first.liveText), "得分");
    NOVA_TEXT(StringView(second.liveText), "简 shared");
    NOVA_CHECK(capture.calls == 2 && capture.oldGeneration == 1 && capture.newGeneration == 2);
    NOVA_CHECK(server.Snapshot()->uiLocale.Tag() == StringView("zh-Hans"));

    // Binding failure: prepare succeeds on first, fails on second -> first rolled back,
    // snapshot and visible UI state remain the previous generation.
    second.failPrepare = true;
    const uint32_t rollbackBefore = first.rollbackCalls;
    auto failed = server.SetActiveLocale("ar-SA");
    NOVA_CHECK(failed.IsErr() && failed.Code() == ErrorCode::InvalidState);
    NOVA_CHECK(failed.GetError().message == StringView("binding failed"));
    NOVA_CHECK(server.Generation() == 2 && server.ActiveLocale().Tag() == StringView("zh-Hans"));
    NOVA_CHECK(first.rollbackCalls == rollbackBefore + 1 && second.rollbackCalls == 0);
    NOVA_TEXT(StringView(first.liveText), "得分");
    NOVA_TEXT(StringView(second.liveText), "简 shared");
    NOVA_CHECK(first.appliedGeneration == 2 && second.appliedGeneration == 2);
    NOVA_CHECK(capture.calls == 2 && server.RollbackCount() == 1 && server.SwitchCount() == 2);

    // Fix binding and retry: text and layout commit at the same new generation.
    second.failPrepare = false;
    NOVA_OK(server.SetActiveLocale("ar-SA"));
    NOVA_CHECK(server.Generation() == 3);
    NOVA_CHECK(first.layoutGeneration == 3 && first.appliedGeneration == 3);
    NOVA_CHECK(second.layoutGeneration == 3 && second.appliedGeneration == 3);
    NOVA_TEXT(StringView(first.liveText), "نتيجة");
    NOVA_CHECK(capture.calls == 3 && capture.oldGeneration == 2 && capture.newGeneration == 3);

    // Three independent locales in one snapshot (ui / voice / region).
    NOVA_OK(server.SetActiveLocales("zh-Hans", "en-US", "ar-SA"));
    const Shared<const LocaleSnapshot> snapshot = server.Snapshot();
    NOVA_CHECK(snapshot->generation == 4);
    NOVA_CHECK(snapshot->uiLocale.Tag() == StringView("zh-Hans"));
    NOVA_CHECK(snapshot->voiceLocale.Tag() == StringView("en-US"));
    NOVA_CHECK(snapshot->regionLocale.Tag() == StringView("ar-SA"));
    NOVA_CHECK(first.appliedGeneration == 4 && second.appliedGeneration == 4);

    // Unsubscribe stops notifications; stale handle rejected.
    NOVA_OK(server.Unsubscribe(handle));
    NOVA_CHECK(server.Unsubscribe(handle).IsErr());
    NOVA_OK(server.SetActiveLocale("en-US"));
    NOVA_CHECK(capture.calls == 4 && server.Generation() == 5);
    NOVA_CHECK(server.Snapshot()->voiceLocale.Tag() == StringView("en-US"));
    NOVA_CHECK(server.Snapshot()->regionLocale.Tag() == StringView("ar-SA"));
    NOVA_OK(server.SetActiveLocale("zh-Hans"));
    NOVA_CHECK(capture.calls == 4);
    server.DetachConsumer(101);
    server.DetachConsumer(102);
    Pass("LOC-01");
}

// ===========================================================================
// LOC-02
// ===========================================================================
void TestLoc02(AllocatorContext allocator) {
    auto serverPtr = MakeServer(allocator);
    LocalizationServer& server = *serverPtr;
    RecordingConsumer consumer;
    consumer.server = &server;
    NOVA_OK(server.AttachConsumer(301, &consumer));
    NOVA_OK(server.SetActiveLocale("en-US"));
    LocalePointerGate& gate = server.PointerGate();
    const uint64_t generationOne = server.InteractionGeneration();
    NOVA_CHECK(generationOne > 0);
    NOVA_CHECK(gate.PointerDown(1, generationOne, "button.play").IsOk());
    NOVA_CHECK(gate.CaptureActive() && gate.ActivePointerId() == 1);

    // Locale switch cancels the captured press; releasing old coordinates on a new
    // button must never produce a click.
    NOVA_OK(server.SetActiveLocale("zh-Hans"));
    const uint64_t generationTwo = server.InteractionGeneration();
    NOVA_CHECK(generationTwo > generationOne);
    NOVA_CHECK(!gate.CaptureActive() && gate.Cancellations() == 1);
    const PointerReleaseResult staleRelease = gate.PointerUp(1, generationTwo, "button.quit");
    NOVA_CHECK(staleRelease == PointerReleaseResult::RejectedCanceled);
    const PointerReleaseResult staleReleaseOldGen = gate.PointerUp(1, generationOne, "button.quit");
    NOVA_CHECK(staleReleaseOldGen == PointerReleaseResult::RejectedCanceled);
    NOVA_CHECK(gate.AcceptedClicks() == 0 && gate.CanceledReleaseRejects() == 2);
    // Unrelated stale generation without active press is rejected too.
    NOVA_CHECK(gate.PointerUp(99, generationOne, "button.quit") == PointerReleaseResult::RejectedStaleGeneration);

    // Fresh click on the new layout succeeds cleanly.
    NOVA_CHECK(gate.PointerDown(2, generationTwo, "button.quit").IsOk());
    NOVA_CHECK(gate.PointerUp(2, generationTwo, "button.quit") == PointerReleaseResult::Clicked);
    NOVA_CHECK(gate.AcceptedClicks() == 1);
    NOVA_TEXT(gate.LastClickedButton(), "button.quit");

    // Layout rotation without locale change also cancels captured presses.
    NOVA_CHECK(gate.PointerDown(3, server.InteractionGeneration(), "button.settings").IsOk());
    const uint64_t revisionBefore = server.LayoutRevision();
    server.NotifyLayoutRotation();
    NOVA_CHECK(server.LayoutRevision() == revisionBefore + 1);
    NOVA_CHECK(server.LayoutRotationCount() == 1);
    NOVA_CHECK(!gate.CaptureActive() && gate.Cancellations() == 2);
    const uint64_t generationThree = server.InteractionGeneration();
    NOVA_CHECK(gate.PointerUp(3, generationThree, "button.settings") == PointerReleaseResult::RejectedCanceled);
    NOVA_CHECK(gate.AcceptedClicks() == 1);
    NOVA_CHECK(gate.PointerDown(4, generationThree, "button.settings").IsOk());
    NOVA_CHECK(gate.PointerUp(4, generationThree, "button.settings") == PointerReleaseResult::Clicked);
    NOVA_CHECK(gate.AcceptedClicks() == 2 && gate.LastClickedButton() == StringView("button.settings"));

    // Failed locale switch rolls back and does not invalidate the active press.
    consumer.failPrepare = true;
    NOVA_CHECK(gate.PointerDown(5, server.InteractionGeneration(), "button.play").IsOk());
    auto failed = server.SetActiveLocale("ar-SA");
    NOVA_CHECK(failed.IsErr() && gate.CaptureActive() && gate.Cancellations() == 2);
    consumer.failPrepare = false;
    NOVA_CHECK(gate.PointerUp(5, server.InteractionGeneration(), "button.play") == PointerReleaseResult::Clicked);
    NOVA_CHECK(gate.AcceptedClicks() == 3);
    server.DetachConsumer(301);
    Pass("LOC-02");
}

// ===========================================================================
// LOC-03
// ===========================================================================
struct FakeComplexHost final : IComplexTextHost {
    bool shaping = false;
    bool bidi = false;
    StringView shapingName = StringView("none");
    StringView bidiName = StringView("none");
    bool HasShaping() const noexcept override { return shaping; }
    bool HasBidi() const noexcept override { return bidi; }
    StringView ShapingBackend() const noexcept override { return shapingName; }
    StringView BidiBackend() const noexcept override { return bidiName; }
};

void TestLoc03(AllocatorContext allocator) {
    // Pseudo-localization: bracket markers, accents, 35% expansion, placeholder preservation.
    PseudoLocalizationReport report{};
    PseudoLocaleConfig config{};
    auto pseudo = NOVA_GET(PseudoLocalize(allocator, "Hello player", config, &report));
    NOVA_CHECK(pseudo.View().StartsWith(StringView("[!! ")));
    NOVA_CHECK(pseudo.View().EndsWith(StringView(" !!]")));
    NOVA_CHECK(report.sourceCodePoints == 12 && report.innerCodePoints == 16);
    NOVA_CHECK(report.brackets && !report.pseudoRtl && report.expansionPercent == 35);
    NOVA_CHECK(report.innerCodePoints * 100u >= report.sourceCodePoints * 130u);
    NOVA_CHECK(report.innerCodePoints * 100u <= report.sourceCodePoints * 150u);
    NOVA_CHECK(report.outputCodePoints == report.innerCodePoints + 8u);
    bool hasNonAscii = false;
    for (size_t i = 0; i < pseudo.Size(); ++i) {
        if (static_cast<unsigned char>(pseudo.Data()[i]) >= 0x80) {
            hasNonAscii = true;
            break;
        }
    }
    NOVA_CHECK(hasNonAscii);
    bool hasPad = false;
    for (size_t i = 0; i < pseudo.Size(); ++i) {
        if (pseudo.Data()[i] == '~') {
            hasPad = true;
            break;
        }
    }
    NOVA_CHECK(hasPad);
    PseudoLocalizationReport exactReport{};
    auto exact = NOVA_GET(PseudoLocalize(allocator, "abcdefghijklmnopqrst", config, &exactReport));
    NOVA_CHECK(exactReport.sourceCodePoints == 20 && exactReport.innerCodePoints == 27);
    NOVA_CHECK((exactReport.innerCodePoints - exactReport.sourceCodePoints) * 100u ==
               exactReport.sourceCodePoints * 35u);
    auto placeholder = NOVA_GET(PseudoLocalize(allocator, "Score: {score, number}!!", config));
    // Placeholder segment is preserved verbatim.
    bool placeholderIntact = false;
    for (size_t i = 0; i + 16 <= placeholder.Size(); ++i) {
        if (memcmp(placeholder.Data() + i, "{score, number}", 15) == 0) {
            placeholderIntact = true;
            break;
        }
    }
    NOVA_CHECK(placeholderIntact);
    PseudoLocaleConfig noBrackets{};
    noBrackets.brackets = false;
    PseudoLocalizationReport noBracketReport{};
    auto bare = NOVA_GET(PseudoLocalize(allocator, "Hello player", noBrackets, &noBracketReport));
    NOVA_CHECK(!bare.View().StartsWith(StringView("[!! ")) && !bare.View().EndsWith(StringView(" !!]")));
    PseudoLocaleConfig rtlConfig{};
    rtlConfig.pseudoRtl = true;
    PseudoLocalizationReport rtlReport{};
    auto rtlPseudo = NOVA_GET(PseudoLocalize(allocator, "Hello", rtlConfig, &rtlReport));
    NOVA_CHECK(rtlReport.pseudoRtl && rtlReport.outputCodePoints == rtlReport.innerCodePoints + 9u);
    bool hasRlm = false;
    for (size_t i = 0; i + 3 <= rtlPseudo.Size(); ++i) {
        if (static_cast<unsigned char>(rtlPseudo.Data()[i]) == 0xE2 &&
            static_cast<unsigned char>(rtlPseudo.Data()[i + 1]) == 0x80 &&
            static_cast<unsigned char>(rtlPseudo.Data()[i + 2]) == 0x8F) {
            hasRlm = true;
            break;
        }
    }
    NOVA_CHECK(hasRlm);
    PseudoLocaleConfig badConfig{};
    badConfig.expansionPercent = 101;
    NOVA_CHECK(PseudoLocalize(allocator, "Hello", badConfig).IsErr());
    String hugePseudo(allocator);
    NOVA_CHECK(hugePseudo.Reserve(65537u));
    for (size_t i = 0; i < 65537u; ++i) {
        NOVA_CHECK(hugePseudo.TryAppend(StringView("a", 1)));
    }
    auto hugePseudoRes = PseudoLocalize(allocator, hugePseudo.View(), config);
    NOVA_CHECK(hugePseudoRes.IsErr() && hugePseudoRes.Code() == ErrorCode::SizeOverflow);

    // JSON/CSV security bounds: embedded NUL, \u0000 escape, duplicate entry fields.
    {
        const char rawNulCsv[] = "k.a,hello\0world\n";
        auto rawNulRes = StringTable::ParseCsv(allocator, StringView(rawNulCsv, sizeof(rawNulCsv) - 1));
        NOVA_CHECK(rawNulRes.IsErr() && rawNulRes.Code() == ErrorCode::InvalidEncoding);
        auto escNulRes = StringTable::ParseJson(allocator, "{\"k.a\":\"hello\\u0000world\"}");
        NOVA_CHECK(escNulRes.IsErr() && escNulRes.Code() == ErrorCode::InvalidEncoding);
        auto dupTextRes = StringTable::ParseJson(
            allocator, "{\"entries\":[{\"key\":\"k.a\",\"text\":\"one\",\"text\":\"two\"}]}");
        NOVA_CHECK(dupTextRes.IsErr() && dupTextRes.Code() == ErrorCode::DuplicateKey);
        auto dupNoteRes = StringTable::ParseJson(
            allocator, "{\"entries\":[{\"key\":\"k.a\",\"text\":\"one\",\"note\":\"n1\",\"note\":\"n2\"}]}");
        NOVA_CHECK(dupNoteRes.IsErr() && dupNoteRes.Code() == ErrorCode::DuplicateKey);
        auto dupArgsRes = StringTable::ParseJson(
            allocator, "{\"entries\":[{\"key\":\"k.a\",\"text\":\"one\",\"args\":{},\"args\":{}}]}");
        NOVA_CHECK(dupArgsRes.IsErr() && dupArgsRes.Code() == ErrorCode::DuplicateKey);
    }

    // Overflow/clipping detection flags overflowing bounds (and never bypasses NaN).
    const LayoutBound bounds[] = {{0.0f, 0.0f, 100.0f, 30.0f}, {0.0f, 40.0f, 200.0f, 40.0f}, {0.0f, 90.0f, 50.0f, 20.0f}};
    const TextMeasurement measured[] = {{80.0f, 20.0f}, {260.0f, 45.0f}, {50.0f, 20.0f}};
    OverflowReport overflow = DetectTextOverflow(Span<const LayoutBound>(bounds, 3), Span<const TextMeasurement>(measured, 3));
    NOVA_CHECK(overflow.checked == 3 && overflow.overflowCount == 1);
    NOVA_CHECK(overflow.issues[0].index == 1);
    NOVA_CHECK(overflow.issues[0].overflowX == 60.0f && overflow.issues[0].overflowY == 5.0f);
    NOVA_CHECK(overflow.maxOverflowX == 60.0f && overflow.maxOverflowY == 5.0f);
    const uint32_t nanBits = 0x7FC00000u;
    float nanVal = 0.0f;
    memcpy(&nanVal, &nanBits, sizeof(nanVal));
    const LayoutBound nanBound{0.0f, 0.0f, 100.0f, 30.0f};
    const TextMeasurement nanMeasured{nanVal, 10.0f};
    OverflowReport nanOverflow =
        DetectTextOverflow(Span<const LayoutBound>(&nanBound, 1), Span<const TextMeasurement>(&nanMeasured, 1));
    NOVA_CHECK(nanOverflow.checked == 1 && nanOverflow.overflowCount == 1);

    // Pseudo-localized text expands past a fixed button bound while source fits.
    const char* buttonText = "abcdefghijklmnopqrst";
    auto pseudoButton = NOVA_GET(PseudoLocalize(allocator, buttonText, config));
    const float sourceWidth = 20.0f * 10.0f;
    const float pseudoWidth = static_cast<float>(CodePointCount(pseudoButton.View())) * 10.0f;
    const LayoutBound buttonBound{0.0f, 0.0f, 220.0f, 30.0f};
    const TextMeasurement buttonSource{sourceWidth, 20.0f};
    const TextMeasurement buttonPseudo{pseudoWidth, 20.0f};
    OverflowReport sourceOverflow =
        DetectTextOverflow(Span<const LayoutBound>(&buttonBound, 1), Span<const TextMeasurement>(&buttonSource, 1));
    OverflowReport pseudoOverflow =
        DetectTextOverflow(Span<const LayoutBound>(&buttonBound, 1), Span<const TextMeasurement>(&buttonPseudo, 1));
    NOVA_CHECK(sourceOverflow.overflowCount == 0);
    NOVA_CHECK(pseudoOverflow.overflowCount == 1 && pseudoOverflow.issues[0].index == 0);
    NOVA_CHECK(pseudoOverflow.issues[0].overflowX > 0.0f);

    // Complex text capability reporting never claims unsupported shaping/BiDi.
    const ComplexTextCapabilities defaultCaps = ProbeComplexTextCapabilities(nullptr);
    NOVA_CHECK(defaultCaps.shaping == CapabilityStatus::Unavailable);
    NOVA_CHECK(defaultCaps.bidi == CapabilityStatus::Unavailable);
    NOVA_CHECK(defaultCaps.rtlMirroring == CapabilityStatus::Unsupported);
    NOVA_CHECK(!defaultCaps.certified);
    NOVA_CHECK(ShapeText(allocator, "مرحبا", defaultCaps).Code() == ErrorCode::UnsupportedPlatform);
    FakeComplexHost unavailableHost{};
    const ComplexTextCapabilities unavailableCaps = ProbeComplexTextCapabilities(&unavailableHost);
    NOVA_CHECK(unavailableCaps.shaping == CapabilityStatus::Unavailable &&
               unavailableCaps.bidi == CapabilityStatus::Unavailable && !unavailableCaps.certified);
    FakeComplexHost partialHost{};
    partialHost.shaping = true;
    partialHost.shapingName = StringView("HarfBuzz");
    const ComplexTextCapabilities partialCaps = ProbeComplexTextCapabilities(&partialHost);
    NOVA_CHECK(partialCaps.shaping == CapabilityStatus::Supported);
    NOVA_CHECK(partialCaps.bidi == CapabilityStatus::Unavailable);
    NOVA_CHECK(partialCaps.rtlMirroring == CapabilityStatus::Unsupported);
    NOVA_CHECK(!partialCaps.certified);
    NOVA_CHECK(ShapeText(allocator, "مرحبا", partialCaps).Code() == ErrorCode::UnsupportedPlatform);
    Pass("LOC-03");
}

// ===========================================================================
// LOC-04
// ===========================================================================
void TestLoc04(AllocatorContext allocator) {
    auto originalPtr = MakeServer(allocator);
    LocalizationServer& original = *originalPtr;
    NOVA_OK(original.SetActiveLocales("zh-Hans", "en-US", "zh-Hans"));
    auto saved = NOVA_GET(original.SaveLocalePreferences());
    NOVA_CHECK(saved.View().StartsWith(StringView("nova.locale.prefs.v1\n")));
    NOVA_CHECK(ContainsText(saved.View(), StringView("ui=zh-Hans\n")));
    // Find "checksum=" and its 16 hex digits.
    size_t checksumPos = saved.View().Size();
    for (size_t i = 0; i + 9 <= saved.View().Size(); ++i) {
        if (memcmp(saved.View().Data() + i, "checksum=", 9) == 0) {
            checksumPos = i;
            break;
        }
    }
    NOVA_CHECK(checksumPos + 9 + 16 + 1 == saved.View().Size());

    // Valid persisted preference restores on restart.
    auto restartedPtr = MakeServer(allocator);
    LocalizationServer& restarted = *restartedPtr;
    auto restored = NOVA_GET(restarted.RestoreLocalePreferences(saved.View(), "en-US"));
    NOVA_CHECK(restored.restored && !restored.fallbackUsed && StringView(restored.reason) == StringView("none"));
    NOVA_CHECK(restored.generation == 1 && restarted.ActiveLocale().Tag() == StringView("zh-Hans"));
    NOVA_CHECK(restarted.Snapshot()->voiceLocale.Tag() == StringView("en-US"));
    NOVA_CHECK(restarted.Snapshot()->regionLocale.Tag() == StringView("zh-Hans"));
    NOVA_TEXT(restarted.Format("ui.title", {}).Value().View(), "得分");

    // Corrupted payload/checksum falls back cleanly to a valid available locale.
    char corruptedBuffer[512]{};
    NOVA_CHECK(saved.View().Size() < sizeof(corruptedBuffer));
    memcpy(corruptedBuffer, saved.View().Data(), saved.View().Size());
    corruptedBuffer[24] = 'x'; // flip one payload byte inside the UI locale tag
    const StringView corruptedView(corruptedBuffer, saved.View().Size());
    auto fallbackOnePtr = MakeServer(allocator);
    LocalizationServer& fallbackOne = *fallbackOnePtr;
    auto corruptedResult = NOVA_GET(fallbackOne.RestoreLocalePreferences(corruptedView, "en-US"));
    NOVA_CHECK(!corruptedResult.restored && corruptedResult.fallbackUsed);
    NOVA_CHECK(StringView(corruptedResult.reason) == StringView("checksum"));
    NOVA_CHECK(fallbackOne.ActiveLocale().Tag() == StringView("en-US"));
    NOVA_TEXT(fallbackOne.Format("ui.title", {}).Value().View(), "Score");

    // Truncated / malformed / wrong version fall back cleanly.
    const char* malformed[] = {"", "garbage", "nova.locale.prefs.v1\nui=zh-Hans\n"};
    for (const char* text : malformed) {
        auto serverPtr = MakeServer(allocator);
        LocalizationServer& server = *serverPtr;
        auto report = NOVA_GET(server.RestoreLocalePreferences(StringView(text), "en-US"));
        NOVA_CHECK(!report.restored && report.fallbackUsed && StringView(report.reason) == StringView("malformed"));
        NOVA_CHECK(server.ActiveLocale().Tag() == StringView("en-US"));
        NOVA_TEXT(server.Format("ui.title", {}).Value().View(), "Score");
    }
    String wrongVersion(allocator);
    NOVA_CHECK(wrongVersion.TryAppend(StringView("nova.locale.prefs.v2")) &&
               wrongVersion.TryAppend(saved.View().Substr(21, saved.View().Size() - 21)));
    auto versionServerPtr = MakeServer(allocator);
    LocalizationServer& versionServer = *versionServerPtr;
    auto versionReport = NOVA_GET(versionServer.RestoreLocalePreferences(wrongVersion.View(), "en-US"));
    NOVA_CHECK(!versionReport.restored && versionReport.fallbackUsed &&
               StringView(versionReport.reason) == StringView("version"));
    NOVA_CHECK(versionServer.ActiveLocale().Tag() == StringView("en-US"));

    // Unknown locale with a valid checksum also falls back to an available locale.
    auto unknownPrefs = NOVA_GET(SerializeLocalePreferenceTags(allocator, "xx-YY", "xx-YY", "xx-YY"));
    auto unknownServerPtr = MakeServer(allocator);
    LocalizationServer& unknownServer = *unknownServerPtr;
    auto unknownReport = NOVA_GET(unknownServer.RestoreLocalePreferences(unknownPrefs.View(), "en-US"));
    NOVA_CHECK(!unknownReport.restored && unknownReport.fallbackUsed &&
               StringView(unknownReport.reason) == StringView("unknown-locale"));
    NOVA_CHECK(unknownServer.ActiveLocale().Tag() == StringView("en-US"));
    NOVA_TEXT(unknownServer.Format("ui.title", {}).Value().View(), "Score");
    NOVA_CHECK(SerializeLocalePreferenceTags(allocator, "not a tag", "en-US", "en-US").IsErr());
    Pass("LOC-04");
}

#include "graph_cases.hpp"
#include "index_cases.hpp"
#include "transaction_cases.hpp"
#include "cost_cases.hpp"
#include "complex_text_cases.hpp"

void TestCore42ComplexTextRegressions(AllocatorContext allocator) {
    // 1. UAX #29 G-02a: Regional Indicator + ZWJ + Emoji must NOT merge (2 clusters, not 1);
    //    double ZWJ and isolated skin-tone modifier + ZWJ also break cleanly.
    {
        Array<GraphemeClusterSpan> clusters(allocator);
        // 🇺 + ZWJ + 😀 (11 B) -> 2 clusters: [🇺\u200D] (7 B) and [😀] (4 B)
        const StringView riZwj("\xF0\x9F\x87\xBA\xE2\x80\x8D\xF0\x9F\x98\x80");
        NOVA_OK(SegmentGraphemeClusters(riZwj, clusters));
        NOVA_CHECK(clusters.Size() == 2);
        NOVA_CHECK(clusters[0].byteOffset == 0 && clusters[0].byteLength == 7);
        NOVA_CHECK(clusters[1].byteOffset == 7 && clusters[1].byteLength == 4);

        // Double ZWJ: 😀 + ZWJ + ZWJ + 😀 -> 2 clusters (GB11 forbids ZWJ between ExtPict and ZWJ)
        const StringView dblZwj("\xF0\x9F\x98\x80\xE2\x80\x8D\xE2\x80\x8D\xF0\x9F\x98\x80");
        NOVA_OK(SegmentGraphemeClusters(dblZwj, clusters));
        NOVA_CHECK(clusters.Size() == 2);
        NOVA_CHECK(clusters[0].byteLength == 10 && clusters[1].byteLength == 4);

        // Isolated skin-tone modifier + ZWJ + 😀 -> 2 clusters (modifier is Extend, not ExtPict)
        const StringView modZwj("\xF0\x9F\x8F\xBD\xE2\x80\x8D\xF0\x9F\x98\x80");
        NOVA_OK(SegmentGraphemeClusters(modZwj, clusters));
        NOVA_CHECK(clusters.Size() == 2);

        // Valid complex emoji clusters remain strictly atomic (1 cluster each)
        const char* singleClusters[] = {
            "\xF0\x9F\x91\xA9\xF0\x9F\x8F\xBD\xE2\x80\x8D\xE2\x9A\x95\xEF\xB8\x8F", // 👩🏽‍⚕️
            "\xE2\x9D\xA4\xEF\xB8\x8F\xE2\x80\x8D\xF0\x9F\x94\xA5",                 // ❤️‍🔥
            "1\xEF\xB8\x8F\xE2\x83\xA3",                                             // 1️⃣
            "\xF0\x9F\x8F\xB4\xF3\xA0\x81\xA7\xF3\xA0\x81\xA2\xF3\xA0\x81\xA5\xF3\xA0\x81\xAE\xF3\xA0\x81\xA7\xF3\xA0\x81\xBF", // 🏴󠁧󠁢󠁥󠁮󠁧󠁿
            "\xE1\x84\x80\xE1\x85\xA1\xE1\x86\xA8",                                 // Hangul Jamo L+V+T
        };
        for (const char* s : singleClusters) {
            NOVA_OK(SegmentGraphemeClusters(StringView(s), clusters));
            NOVA_CHECK(clusters.Size() == 1);
        }
        // Three regional indicators: 🇺🇸🇯 -> 2 clusters [🇺🇸][🇯]
        NOVA_OK(SegmentGraphemeClusters(StringView("\xF0\x9F\x87\xBA\xF0\x9F\x87\xB8\xF0\x9F\x87\xAF"), clusters));
        NOVA_CHECK(clusters.Size() == 2 && clusters[0].codePointCount == 2 && clusters[1].codePointCount == 1);
    }

    // 2. UAX #29 G-02b: GB9c Indic Conjunct Break (Devanagari & Bengali conjuncts).
    {
        Array<GraphemeClusterSpan> clusters(allocator);
        // क्ष = U+0915 U+094D U+0937 -> 1 cluster (9 B, 3 code points, 3 UTF-16 units)
        const StringView kssa("\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7");
        NOVA_OK(SegmentGraphemeClusters(kssa, clusters));
        NOVA_CHECK(clusters.Size() == 1);
        NOVA_CHECK(clusters[0].byteLength == 9 && clusters[0].codePointCount == 3 && clusters[0].utf16Length == 3);
        NOVA_CHECK(clusters[0].script == ScriptRunKind::Devanagari && !clusters[0].IsColorEmoji());

        // Chained conjunct क्त्र = क + ् + त + ् + र -> 1 cluster (15 B, 5 code points)
        const StringView ktra("\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xA4\xE0\xA5\x8D\xE0\xA4\xB0");
        NOVA_OK(SegmentGraphemeClusters(ktra, clusters));
        NOVA_CHECK(clusters.Size() == 1 && clusters[0].codePointCount == 5);

        // Nukta + Virama क़्श = क + U+093C + ् + श -> 1 cluster
        const StringView nuktaConj("\xE0\xA4\x95\xE0\xA4\xBC\xE0\xA5\x8D\xE0\xA4\xB6");
        NOVA_OK(SegmentGraphemeClusters(nuktaConj, clusters));
        NOVA_CHECK(clusters.Size() == 1 && clusters[0].codePointCount == 4);

        // Conjunct with ZWJ: क + ् + ZWJ + ष -> 1 cluster, NOT ColorEmoji
        const StringView zwjConj("\xE0\xA4\x95\xE0\xA5\x8D\xE2\x80\x8D\xE0\xA4\xB7");
        NOVA_OK(SegmentGraphemeClusters(zwjConj, clusters));
        NOVA_CHECK(clusters.Size() == 1 && !clusters[0].IsColorEmoji() && clusters[0].HasFlag(ClusterFlags::HasZwj));

        // Conjunct + dependent vowel क्षा -> 1 cluster
        const StringView kssaa("\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7\xE0\xA4\xBE");
        NOVA_OK(SegmentGraphemeClusters(kssaa, clusters));
        NOVA_CHECK(clusters.Size() == 1 && clusters[0].codePointCount == 4);

        // Non-conjunct कत (no Virama) -> 2 clusters
        const StringView nonConj("\xE0\xA4\x95\xE0\xA4\xA4");
        NOVA_OK(SegmentGraphemeClusters(nonConj, clusters));
        NOVA_CHECK(clusters.Size() == 2);

        // Bengali conjunct ক্ষ = U+0995 U+09CD U+09B7 -> 1 cluster
        const StringView bnConj("\xE0\xA6\x95\xE0\xA7\x8D\xE0\xA6\xB7");
        NOVA_OK(SegmentGraphemeClusters(bnConj, clusters));
        NOVA_CHECK(clusters.Size() == 1 && clusters[0].codePointCount == 3);
    }

    // 3. UAX #14 G-03: Non-breaking glue (NBSP U+00A0, NNBSP U+202F, Figure Space U+2007,
    //    Non-Breaking Hyphen U+2011) and Word Joiner (U+2060) must NEVER emit break opportunities.
    {
        Array<LineBreakOpportunity> ops(allocator);
        NOVA_OK(ScanLineBreakOpportunities(StringView("100\xC2\xA0km"), ops));
        NOVA_CHECK(ops.IsEmpty());
        NOVA_OK(ScanLineBreakOpportunities(StringView("100\xE2\x80\xAF%"), ops));
        NOVA_CHECK(ops.IsEmpty());
        NOVA_OK(ScanLineBreakOpportunities(StringView("100\xE2\x80\x87km"), ops));
        NOVA_CHECK(ops.IsEmpty());
        NOVA_OK(ScanLineBreakOpportunities(StringView("non\xE2\x80\x91" "breaking"), ops));
        NOVA_CHECK(ops.IsEmpty());
        NOVA_OK(ScanLineBreakOpportunities(StringView("\xE4\xBD\xA0\xE2\x81\xA0\xE5\xA5\xBD"), ops)); // 你\u2060好
        NOVA_CHECK(ops.IsEmpty());
        NOVA_OK(ScanLineBreakOpportunities(StringView("\xE4\xBD\xA0\xC2\xA0\xE5\xA5\xBD"), ops)); // 你\u00A0好
        NOVA_CHECK(ops.IsEmpty());

        // Break IS allowed at regular space before glued token, keeping "100\u00A0km" intact on line 1.
        const StringView glued("Hello 100\xC2\xA0km");
        NOVA_OK(ScanLineBreakOpportunities(glued, ops));
        NOVA_CHECK(ops.Size() == 1 && ops[0].kind == LineBreakKind::WordSpace && ops[0].byteOffset == 6);

        ParagraphLayoutOptions opts{};
        opts.baseDirection = TextDirection::Ltr;
        opts.maxWidth = 95.0f; // "Hello " = 56px, "100\u00A0km" = 56px -> wraps cleanly at byte 6
        opts.defaultClusterAdvance = 10.0f;
        opts.spaceAdvance = 6.0f;
        auto wrapped = NOVA_GET(LayoutParagraph(allocator, glued, opts));
        NOVA_CHECK(!wrapped.certified);
        NOVA_CHECK(wrapped.LineCount() == 2);
        NOVA_CHECK(wrapped.lines[0].byteOffset == 0 && wrapped.lines[0].byteLength == 6);
        NOVA_CHECK(wrapped.lines[1].byteOffset == 6 && wrapped.lines[1].byteLength == glued.Size() - 6u);
    }

    // 4. Narrow-width wrapping sweep never splits any grapheme cluster or produces invalid UTF-8.
    {
        const StringView complexLine(
            "e\xCC\x81 \xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7 "
            "\xF0\x9F\x91\xA9\xF0\x9F\x8F\xBD\xE2\x80\x8D\xE2\x9A\x95\xEF\xB8\x8F "
            "100\xC2\xA0km \xE4\xBD\xA0\xE5\xA5\xBD");
        for (uint32_t w = 1u; w <= 160u; w += 5u) {
            ParagraphLayoutOptions opts{};
            opts.maxWidth = static_cast<float>(w);
            auto lay = NOVA_GET(LayoutParagraph(allocator, complexLine, opts));
            NOVA_CHECK(!lay.certified);
            for (size_t li = 0; li < lay.lines.Size(); ++li) {
                const ParagraphLine& ln = lay.lines[li];
                NOVA_CHECK(lay.ClampToClusterBoundary(ln.byteOffset, false) == ln.byteOffset);
                NOVA_CHECK(lay.ClampToClusterBoundary(ln.byteOffset + ln.byteLength, false) ==
                           ln.byteOffset + ln.byteLength);
                NOVA_CHECK(ValidateUtf8(complexLine.Data() + ln.byteOffset, ln.byteLength).IsValid());
            }
        }
    }

    // 5. Invalid UTF-8 fail-closed & immediate recovery across complex_text APIs.
    {
        const char bad1[] = {'e', '\xCC'};                                      // truncated combining mark
        const char bad2[] = {'\xF0', '\x9F', '\x91', '\xA8', '\xE2', '\x80'};   // truncated ZWJ
        const char bad3[] = {'A', '\xC0', '\xAF', 'B'};                         // overlong slash
        const char bad4[] = {'A', '\xF4', '\x90', '\x80', '\x80'};              // > U+10FFFF
        const char bad5[] = {'\x80', 'A'};                                      // lone continuation
        const char bad6[] = {'A', '\xFE'};                                      // 0xFE byte
        const StringView bads[] = {
            StringView(bad1, sizeof(bad1)), StringView(bad2, sizeof(bad2)), StringView(bad3, sizeof(bad3)),
            StringView(bad4, sizeof(bad4)), StringView(bad5, sizeof(bad5)), StringView(bad6, sizeof(bad6)),
        };
        const uint32_t expectedOffsets[] = {1u, 4u, 1u, 1u, 0u, 1u};
        Array<GraphemeClusterSpan> clusters(allocator);
        Array<LineBreakOpportunity> ops(allocator);
        for (size_t i = 0; i < 6; ++i) {
            auto sRes = SegmentGraphemeClusters(bads[i], clusters);
            NOVA_CHECK(sRes.IsErr() && sRes.Code() == ErrorCode::InvalidEncoding &&
                       sRes.GetError().position == expectedOffsets[i] && clusters.IsEmpty());
            auto bRes = ScanLineBreakOpportunities(bads[i], ops);
            NOVA_CHECK(bRes.IsErr() && bRes.Code() == ErrorCode::InvalidEncoding && ops.IsEmpty());
            auto lRes = LayoutParagraph(allocator, bads[i]);
            NOVA_CHECK(lRes.IsErr() && lRes.Code() == ErrorCode::InvalidEncoding &&
                       lRes.GetError().position == expectedOffsets[i]);
        }
        // Immediate recovery on valid input after repeated malformed inputs
        auto okLay = NOVA_GET(LayoutParagraph(allocator, StringView("e\xCC\x81 \xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7")));
        NOVA_CHECK(okLay.ClusterCount() == 3 && !okLay.certified);
    }

    Pass("CORE-42-regression");
}

void TestCore43BidiAndCaretRegressions(AllocatorContext allocator) {
    ParagraphLayoutOptions opts{};
    opts.baseDirection = TextDirection::Auto;
    opts.lineHeight = 20.0f;
    opts.defaultClusterAdvance = 10.0f;
    opts.spaceAdvance = 6.0f;

    // 1. Arabic-Indic digits & standalone combining marks must NOT force RTL base direction.
    NOVA_CHECK(ResolveParagraphDirection(StringView("\xD9\xA1\xD9\xA2 ABC \xD7\x90\xD7\x91\xD7\x92"),
                                         TextDirection::Auto) == TextDirection::Ltr);
    NOVA_CHECK(ResolveParagraphDirection(StringView("\xD9\x8E ABC"), TextDirection::Auto) == TextDirection::Ltr);

    // 2. RTL paragraph "سعر 123 ABC" and "سعر ١٢٣ ABC":
    //    UAX #9 W2/N1 places ABC (left) -> digits (middle, LTR) -> سعر (right, RTL); digits NEVER reversed.
    {
        const StringView arLatin("\xD8\xB3\xD8\xB9\xD8\xB1 123 ABC");
        auto lay = NOVA_GET(LayoutParagraph(allocator, arLatin, opts));
        NOVA_CHECK(!lay.certified && lay.resolvedDirection == TextDirection::Rtl);
        // Logical clusters: 0..2 سعر, 3 ' ', 4..6 123, 7 ' ', 8..10 ABC
        NOVA_CHECK(lay.ClusterCount() == 11);
        NOVA_CHECK(lay.clusters[0].IsRtl() && lay.clusters[0].bidiLevel == 1);
        NOVA_CHECK(!lay.clusters[4].IsRtl() && lay.clusters[4].bidiLevel == 2); // '1'
        NOVA_CHECK(!lay.clusters[8].IsRtl() && lay.clusters[8].bidiLevel == 2); // 'A'
        // Digits 1 < 2 < 3 and Latin A < B < C remain strictly LTR, with ABC left of 123 left of سعر.
        NOVA_CHECK(lay.clusters[8].VisualMinX() < lay.clusters[9].VisualMinX() &&
                   lay.clusters[9].VisualMinX() < lay.clusters[10].VisualMinX());
        NOVA_CHECK(lay.clusters[4].VisualMinX() < lay.clusters[5].VisualMinX() &&
                   lay.clusters[5].VisualMinX() < lay.clusters[6].VisualMinX());
        NOVA_CHECK(lay.clusters[10].VisualMaxX() < lay.clusters[4].VisualMinX());
        NOVA_CHECK(lay.clusters[6].VisualMaxX() < lay.clusters[2].VisualMinX());
    }
    {
        const StringView arIndic("\xD8\xB3\xD8\xB9\xD8\xB1 \xD9\xA1\xD9\xA2\xD9\xA3 ABC");
        auto lay = NOVA_GET(LayoutParagraph(allocator, arIndic, opts));
        NOVA_CHECK(!lay.certified && lay.resolvedDirection == TextDirection::Rtl);
        NOVA_CHECK(lay.ClusterCount() == 11);
        // Arabic-Indic ١(4), ٢(5), ٣(6) are even level 2 (LTR, NEVER reversed!).
        NOVA_CHECK(!lay.clusters[4].IsRtl() && lay.clusters[4].bidiLevel == 2);
        NOVA_CHECK(lay.clusters[4].VisualMinX() < lay.clusters[5].VisualMinX() &&
                   lay.clusters[5].VisualMinX() < lay.clusters[6].VisualMinX());
        NOVA_CHECK(lay.clusters[10].VisualMaxX() < lay.clusters[4].VisualMinX());
        NOVA_CHECK(lay.clusters[6].VisualMaxX() < lay.clusters[2].VisualMinX());
    }

    // 3. NBSP / NNBSP as UAX #9 CS keeps grouped numbers contiguous LTR inside RTL paragraphs.
    {
        const StringView arNbspNum("\xD8\xB3\xD8\xB9\xD8\xB1 1\xC2\xA0" "000");
        auto lay = NOVA_GET(LayoutParagraph(allocator, arNbspNum, opts));
        NOVA_CHECK(lay.resolvedDirection == TextDirection::Rtl && lay.ClusterCount() == 9);
        // Clusters: 0..2 سعر, 3 ' ', 4 '1', 5 NBSP(CS->AN), 6..8 '000' -> 1 < NBSP < 0 < 0 < 0!
        NOVA_CHECK(!lay.clusters[4].IsRtl() && !lay.clusters[5].IsRtl() && !lay.clusters[6].IsRtl());
        NOVA_CHECK(lay.clusters[4].VisualMinX() < lay.clusters[5].VisualMinX() &&
                   lay.clusters[5].VisualMinX() < lay.clusters[6].VisualMinX());

        const StringView arNnbspNum("\xD8\xB3\xD8\xB9\xD8\xB1 1\xE2\x80\xAF" "000");
        auto lay2 = NOVA_GET(LayoutParagraph(allocator, arNnbspNum, opts));
        NOVA_CHECK(!lay2.clusters[4].IsRtl() && !lay2.clusters[5].IsRtl() && !lay2.clusters[6].IsRtl());
        NOVA_CHECK(lay2.clusters[4].VisualMinX() < lay2.clusters[5].VisualMinX() &&
                   lay2.clusters[5].VisualMinX() < lay2.clusters[6].VisualMinX());
    }

    // 4. Multi-line BidiClass::B isolation: leading space on line 1 in LTR paragraph must NOT turn RTL!
    {
        ParagraphLayoutOptions ltrOpts = opts;
        ltrOpts.baseDirection = TextDirection::Ltr;
        const StringView multiLtr("Hi\n \xD8\xB3\xD8\xB9\xD8\xB1");
        auto lay = NOVA_GET(LayoutParagraph(allocator, multiLtr, ltrOpts));
        NOVA_CHECK(lay.LineCount() == 2);
        // Cluster 3 is leading ' ' on line 1; must stay LTR (level 0) to the LEFT of Arabic سعر!
        NOVA_CHECK(!lay.clusters[3].IsRtl() && lay.clusters[3].bidiLevel == 0);
        NOVA_CHECK(lay.clusters[3].VisualMaxX() <= lay.clusters[6].VisualMinX());
    }

    // 5. RTL hard-break line HitTestPoint & MoveCaretVisual never jump to line 1 on left-edge hit.
    {
        const StringView rtlTwoLines("\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7\nNova");
        auto lay = NOVA_GET(LayoutParagraph(allocator, rtlTwoLines, opts));
        NOVA_CHECK(lay.resolvedDirection == TextDirection::Rtl && lay.LineCount() == 2);
        const CaretPosition leftHit = lay.HitTestPoint(-5.0f, 10.0f);
        NOVA_CHECK(leftHit.lineIndex == 0 && leftHit.x <= 0.01f && leftHit.byteOffset == 10u);
        const CaretPosition rightHit = lay.HitTestPoint(200.0f, 10.0f);
        NOVA_CHECK(rightHit.lineIndex == 0 && rightHit.x >= 49.99f && rightHit.byteOffset == 0u);

        // Sweep visual caret across line 0 (5 visible clusters -> 5 steps to x=50, 6th step enters line 1).
        CaretPosition cur = leftHit;
        for (uint32_t s = 0; s < 5u; ++s) {
            const CaretPosition nxt = lay.MoveCaretVisual(cur, +1);
            NOVA_CHECK(nxt.lineIndex == 0 && nxt.x > cur.x);
            cur = nxt;
        }
        NOVA_CHECK(cur.x >= 49.99f);
        const CaretPosition line1Start = lay.MoveCaretVisual(cur, +1);
        NOVA_CHECK(line1Start.lineIndex == 1 && line1Start.x <= 0.01f);
        const CaretPosition backToLine0 = lay.MoveCaretVisual(line1Start, -1);
        NOVA_CHECK(backToLine0.lineIndex == 0 && backToLine0.x >= 49.99f);
    }

    // 6. Zero-width BiDi isolate controls (LRI/PDI): MoveCaretVisual sweeps monotonically without stalling
    //    and ComputeSelectionRects emits zero 0-width ghost rects.
    {
        const StringView isoStr(
            "\xD8\xB3\xD8\xB9\xD8\xB1 \xE2\x81\xA6Nova 2026\xE2\x81\xA9 \xD8\xB4\xD9\x84\xD9\x88\xD9\x85");
        auto lay = NOVA_GET(LayoutParagraph(allocator, isoStr, opts));
        NOVA_CHECK(lay.resolvedDirection == TextDirection::Rtl && lay.LineCount() == 1);
        CaretPosition cur = lay.HitTestPoint(-10.0f, 10.0f);
        NOVA_CHECK(cur.x <= 0.01f);
        uint32_t steps = 0;
        while (cur.x < lay.totalWidth - 0.01f && steps < 64u) {
            const CaretPosition nxt = lay.MoveCaretVisual(cur, +1);
            NOVA_CHECK(nxt.x > cur.x);
            cur = nxt;
            ++steps;
        }
        NOVA_CHECK(steps == 18u && cur.x >= lay.totalWidth - 0.01f); // 18 visible clusters (excluding LRI & PDI)
        while (cur.x > 0.01f && steps > 0u) {
            const CaretPosition prv = lay.MoveCaretVisual(cur, -1);
            NOVA_CHECK(prv.x < cur.x);
            cur = prv;
            --steps;
        }
        NOVA_CHECK(steps == 0u && cur.x <= 0.01f);

        Array<SelectionRect> rects(allocator);
        NOVA_OK(lay.ComputeSelectionRects(SelectionRange{0, static_cast<uint32_t>(isoStr.Size())}, rects));
        NOVA_CHECK(rects.Size() >= 2);
        float rectSum = 0.0f;
        for (size_t i = 0; i < rects.Size(); ++i) {
            NOVA_CHECK(rects[i].width > 0.0f);
            rectSum += rects[i].width;
        }
        NOVA_CHECK(rectSum >= lay.totalWidth - 0.01f && rectSum <= lay.totalWidth + 0.01f);
    }

    // 7. Wrapped RTL trailing space L1 sync keeps trailing space RTL at visual left edge of line 0.
    {
        ParagraphLayoutOptions wrapOpts = opts;
        wrapOpts.maxWidth = 110.0f; // "مرحبا Nova " = 50 + 6 + 40 + 6 = 102px; "world" wraps to line 1
        const StringView rtlWrap("\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 Nova world");
        auto lay = NOVA_GET(LayoutParagraph(allocator, rtlWrap, wrapOpts));
        NOVA_CHECK(lay.resolvedDirection == TextDirection::Rtl && lay.LineCount() == 2);
        // Trailing space of line 0 is logical cluster 10 (' ').
        NOVA_CHECK(lay.clusters[10].lineIndex == 0 && lay.clusters[10].IsRtl() && lay.clusters[10].bidiLevel == 1);
        NOVA_CHECK(lay.clusters[10].VisualMinX() <= 0.01f);
        const CaretPosition hit = lay.HitTestPoint(-5.0f, 10.0f);
        NOVA_CHECK(hit.lineIndex == 0 && hit.x <= 0.01f && hit.byteOffset == lay.clusters[10].ByteEnd());
    }

    // 8. Honesty invariant: uncertified layout & ShapeText always refuse spoofing.
    {
        const ComplexTextCapabilities caps = ProbeComplexTextCapabilities(nullptr);
        NOVA_CHECK(!caps.certified && caps.rtlMirroring == CapabilityStatus::Unsupported);
        NOVA_CHECK(ShapeText(allocator, StringView("\xD8\xB3\xD8\xB9\xD8\xB1 123 ABC"), caps).Code() ==
                   ErrorCode::UnsupportedPlatform);
    }

    Pass("CORE-43-regression");
}
} // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    HeapAllocator heap;
    {
        const AllocatorContext allocator = heap.Context();
        // Keep each fixture in its own frame. With ASan, inlining the
        // compiler and graph fixtures into main exceeds the wasm32 stack.
        using Test = void (*)(AllocatorContext);
        const Test cases[] = {
            TestLang01, TestLang02, TestLang02ArgumentErrors, TestLang02PatternErrors, TestLang03,
            TestLoc01, TestLoc02, TestLoc03, TestLoc04,
            [](AllocatorContext) { TestC13Graph(); }, TestC13Index, TestTransactions,
            [](AllocatorContext) { TestLocaleCosts(); }, TestC13ComplexText,
            TestCore42ComplexTextRegressions, TestCore43BidiAndCaretRegressions,
        };
        for (Test test : cases) {
            test(allocator);
        }
    }
    if (heap.ActiveCount() != 0 || heap.ActiveBytes() != 0) {
        fprintf(stderr, "heap leak: blocks=%llu bytes=%llu\n", static_cast<unsigned long long>(heap.ActiveCount()),
                static_cast<unsigned long long>(heap.ActiveBytes()));
        return 2;
    }
    printf("NOVA_LOCALIZATION_TESTS groups=%u checks=%u failures=0\n", groups, checks);
    return 0;
}
