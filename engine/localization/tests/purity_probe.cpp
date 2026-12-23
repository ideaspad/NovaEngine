#include "localization.hpp"

#include <stdio.h>

int main() {
    nova::HeapAllocator heap;
    {
        const nova::AllocatorContext allocator = heap.Context();
        auto locale = nova::i18n::ParseLocaleId(allocator, "zh-Hans-CN");
        if (!locale) {
            return 1;
        }
        auto table = nova::i18n::StringTable::ParseCsv(
            allocator, "key,text,args,note\nhello,\"Hi {name}\",name:string,\n");
        if (!table) {
            return 2;
        }
        auto message = nova::i18n::CompiledMessage::Compile(
            allocator, "{count, plural, one {# item} other {# items}}");
        if (!message) {
            return 3;
        }
        auto english = nova::i18n::ParseLocaleId(allocator, "en-US");
        if (!english) {
            return 4;
        }
        nova::i18n::LocArg args[1] = {nova::i18n::LocArg::FromInt("count", 2)};
        auto text = message.Value().Format(english.Value(), nova::Span<const nova::i18n::LocArg>(args, 1), allocator);
        if (!text || text.Value().View() != nova::StringView("2 items")) {
            return 5;
        }
        const nova::i18n::ComplexTextCapabilities capabilities = nova::i18n::ProbeComplexTextCapabilities(nullptr);
        if (capabilities.shaping != nova::i18n::CapabilityStatus::Unavailable) {
            return 6;
        }
        auto pseudo = nova::i18n::PseudoLocalize(allocator, "Hello");
        if (!pseudo) {
            return 7;
        }
        nova::i18n::LocalizationServer server(allocator);
        if (!server.AddLocaleNode("en-US") || !server.BuildFallbackGraph()) {
            return 8;
        }
        if (!server.LoadStringTable("en-US", "key,text,args,note\nhello,Hi,,\n",
                                    nova::i18n::StringTableFormat::Csv)) {
            return 9;
        }
        if (!server.SetActiveLocale("en-US")) {
            return 10;
        }
        auto formatted = server.Format("hello", nova::Span<const nova::i18n::LocArg>());
        if (!formatted || formatted.Value().View() != nova::StringView("Hi")) {
            return 11;
        }
        auto layout = nova::i18n::LayoutParagraph(allocator, "Hi \xE4\xB8\xAD\xE6\x96\x87");
        if (!layout || layout.Value().certified || layout.Value().ClusterCount() != 5) {
            return 13;
        }
    }
    if (heap.ActiveCount() != 0 || heap.ActiveBytes() != 0) {
        return 12;
    }
    puts("NOVA_LOCALIZATION_PURITY ok");
    return 0;
}
