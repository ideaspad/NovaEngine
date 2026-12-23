#include "localization_server.hpp"
#include <stdio.h>
#include <string.h>

using namespace nova;
using namespace nova::i18n;

namespace {
#define CHECK(expr) do { if (!(expr)) { printf("FAILED line %d %s\n", __LINE__, #expr); return false; } } while(false)

// Requested bytes in the localization domain, excluding input buffers,
// allocator headers, native font caches and runtime copies of CSV sources.
class Meter final : public IAllocator {
public:
    void* Allocate(size_t bytes, size_t alignment) noexcept override {
        void* result = heap.Allocate(bytes, alignment);
        if (heap.ActiveBytes() > peak) peak = heap.ActiveBytes();
        return result;
    }
    bool Deallocate(void* data, size_t bytes, size_t alignment) noexcept override {
        return heap.Deallocate(data, bytes, alignment);
    }
    uint64_t InstanceId() const noexcept override { return heap.InstanceId(); }
    bool Clean() const noexcept {
        return !heap.InvalidDeallocationCount() && !heap.ActiveCount() && !heap.CrossContextDeallocationCount();
    }
    HeapAllocator heap;
    uint64_t peak = 0;
};

bool Saturate(Meter& meter) {
    HeapAllocator source;
    String csv(source.Context());
    CHECK(csv.Reserve(8u * 1024 * 1024));
    char key[StringTable::kMaxKeyBytes + 1];
    char text[StringTable::kMaxTextBytes];
    char note[StringTable::kMaxNoteBytes];
    memset(text, 'T', sizeof(text));
    memset(note, 'N', sizeof(note));
    for (uint32_t i = 0; i < StringTable::kMaxEntries; ++i) {
        snprintf(key, sizeof(key), "%096u", i);
        CHECK(csv.TryAppend(key) && csv.TryAppend(",") && csv.TryAppend({text, sizeof(text)}));
        for (uint32_t k = 0; k < ArgSchema::kMaxArgs; ++k) {
            char arg[64];
            snprintf(arg, sizeof(arg), "%cA%047u:number", k ? ';' : ',', k);
            CHECK(csv.TryAppend(arg));
        }
        CHECK(csv.TryAppend(",") && csv.TryAppend({note, sizeof(note)}) && csv.TryAppend("\n"));
    }
    auto table = StringTable::Parse(MakeAllocatorContext(meter), csv.View(), StringTableFormat::Csv);
    CHECK(table);
    const auto* last = table.Value().Find(key);
    CHECK(last && last->schema.count == ArgSchema::kMaxArgs && last->note.Size() == sizeof(note) &&
          last->text.Size() == sizeof(text) && last->key.Size() == sizeof(key) - 1u);
    printf("Max CSV rows=%u bytes=%zu resident=%llu parsePeak=%llu\n",
           StringTable::kMaxEntries, csv.Size(), static_cast<unsigned long long>(meter.heap.ActiveBytes()),
           static_cast<unsigned long long>(meter.peak));
    CHECK(csv.TryAppend("overflow,T,,N\n"));
    auto over = StringTable::Parse(MakeAllocatorContext(meter), csv.View(), StringTableFormat::Csv);
    CHECK(over.Code() == ErrorCode::OutOfCapacity && table.Value().Find(key) == last);
    printf("Overflow rejected, retained original, two-table peak=%llu\n",
           static_cast<unsigned long long>(meter.peak));
    return true;
}

// Optional seven-language game export. Source paths are supplied at invocation.
bool Project(Meter& meter, const char* directory) {
    const char* tags[] = {"zh-Hans", "en-US", "de-DE", "fr-FR", "ja-JP", "ko-KR", "zh-Hant"};
    LocalizationServer loc(MakeAllocatorContext(meter));
    size_t sourceBytes = 0;
    for (const char* tag : tags) {
        char path[2048];
        int n = snprintf(path, sizeof(path), "%s/%s.csv", directory, tag);
        CHECK(n > 0 && static_cast<size_t>(n) < sizeof(path));
        FILE* file = nullptr;
        CHECK(fopen_s(&file, path, "rb") == 0 && file);
        char buffer[65536];
        const size_t bytes = fread(buffer, 1, sizeof(buffer), file);
        const bool full = feof(file) && !ferror(file);
        fclose(file);
        CHECK(bytes && full);
        sourceBytes += bytes;
        CHECK(loc.AddLocaleNode(tag));
        CHECK(loc.LoadStringTable(tag, {buffer, bytes}, StringTableFormat::Csv));
    }
    CHECK(loc.BuildProjectFallbackGraph());
    const auto tables = meter.heap.ActiveBytes();
    for (const char* tag : tags) {
        const auto previous = loc.Snapshot();
        CHECK(loc.SetActiveLocale(tag) && loc.ActiveLocale().Tag() == StringView(tag));
        const auto title = loc.Get("hud.title");
        CHECK(!title.IsEmpty() && !loc.Get("hud.btn.action").IsEmpty());
        if (previous) CHECK(previous->generation + 1 == loc.Generation() && !loc.Get("hud.title", previous.Get()).IsEmpty());
        printf("tag=%s titleBytes=%zu generation=%llu\n", tag, title.Size(),
               static_cast<unsigned long long>(loc.Generation()));
    }
    CHECK(!loc.SetActiveLocale("xx") && loc.Generation() == 7);
    CHECK(loc.SetActiveLocale("zh-Hans") && loc.Generation() == 8);
    printf("Project CSV bytes=%zu tables=%llu after=%llu peak=%llu\n", sourceBytes,
           static_cast<unsigned long long>(tables), static_cast<unsigned long long>(meter.heap.ActiveBytes()),
           static_cast<unsigned long long>(meter.peak));
    return true;
}
}

int main(int argc, char** argv) {
    Meter meter;
    if (argc > 2 || !(argc == 2 ? Project(meter, argv[1]) : Saturate(meter)) || !meter.Clean()) return 1;
    printf("NOVA_TABLES_PASS live=0\n");
    return 0;
}
