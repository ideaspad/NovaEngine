#pragma once

// Measure requested payload bytes at the Foundation boundary, excluding allocator
// metadata. Each phase starts with the server's previous live set still resident.
struct LocaleMeter final : IAllocator {
    HeapAllocator heap;
    uint64_t allocated = 0;
    uint64_t peak = 0;
    uint64_t baseline = 0;
    LocaleCosts before{};

    uint64_t InstanceId() const noexcept override { return heap.InstanceId(); }
    void* Allocate(size_t bytes, size_t alignment) noexcept override {
        void* ptr = heap.Allocate(bytes, alignment);
        if (ptr) {
            allocated += bytes;
            if (heap.ActiveBytes() > peak) {
                peak = heap.ActiveBytes();
            }
        }
        return ptr;
    }
    bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
        return heap.Deallocate(ptr, bytes, alignment);
    }
    void Begin(const LocalizationServer& server) noexcept {
        baseline = heap.ActiveBytes();
        peak = baseline;
        allocated = 0;
        before = server.Costs();
    }
    void Report(const LocalizationServer& server, const char* phase) const noexcept {
        const LocaleCosts after = server.Costs();
        printf("C13 COST %s tables=%llu compile=%llu compiled_hits=%llu result_hits=%llu "
               "compiled_evictions=%llu result_evictions=%llu bytes=%llu before=%llu peak=%llu resident=%llu\n",
               phase, static_cast<unsigned long long>(after.tableLookups - before.tableLookups),
               static_cast<unsigned long long>(after.compilations - before.compilations),
               static_cast<unsigned long long>(after.compiledHits - before.compiledHits),
               static_cast<unsigned long long>(after.resultHits - before.resultHits),
               static_cast<unsigned long long>(after.compiledEvictions - before.compiledEvictions),
               static_cast<unsigned long long>(after.resultEvictions - before.resultEvictions),
               static_cast<unsigned long long>(allocated), static_cast<unsigned long long>(baseline),
               static_cast<unsigned long long>(peak), static_cast<unsigned long long>(heap.ActiveBytes()));
    }
};

void ExerciseLocaleCosts(LocaleMeter& meter) {
    const AllocatorContext allocator = MakeAllocatorContext(meter);
    RecordingConsumer first;
    RecordingConsumer last;
    auto owner = MakeUnique<LocalizationServer>(allocator, allocator);
    NOVA_CHECK(owner);
    LocalizationServer& server = *owner;
    NOVA_OK(server.AddLocaleNode("en-US"));
    NOVA_OK(server.AddLocaleNode("zh-Hant"));
    NOVA_OK(server.AddFallbackEdge("zh-Hant", "en-US"));
    NOVA_OK(server.BuildFallbackGraph());
    {
        String csv(allocator);
        NOVA_CHECK(csv.TryAppend("key,text,args\npair,n={count} {who},count:number;who:string\n"
                                 "empty,not empty,\nui.title,Start,\n"));
        for (unsigned i = 0; i < 40; ++i) {
            char row[32]{};
            const int length = snprintf(row, sizeof(row), "k%u,text%u,\n", i, i);
            NOVA_CHECK(length > 0 && static_cast<size_t>(length) < sizeof(row));
            NOVA_CHECK(csv.TryAppend(row));
        }
        NOVA_OK(server.LoadStringTable("en-US", csv.View(), StringTableFormat::Csv));
    }
    NOVA_OK(server.LoadStringTable("zh-Hant", "key,text\nempty,\nui.title,開始\n", StringTableFormat::Csv));
    NOVA_OK(server.SetActiveLocale("zh-Hant"));
    const LocArg args[] = {LocArg::FromInt("count", 7), LocArg::FromString("who", "A&B")};
    const Span<const LocArg> values(args, 2);
    const StringView expected("n=7 A&amp;B");
    meter.Begin(server);
    NOVA_TEXT(NOVA_GET(server.Format("pair", values)).View(), expected);
    meter.Report(server, "cold");
    NOVA_CHECK(server.Costs().tableLookups == meter.before.tableLookups + 2);
    NOVA_CHECK(server.Costs().compilations == meter.before.compilations + 1);

    meter.Begin(server);
    for (uint32_t i = 0; i < 1000; ++i) {
        NOVA_TEXT(NOVA_GET(server.Format("pair", values)).View(), expected);
    }
    meter.Report(server, "hot1000");
    NOVA_CHECK(server.Costs().compilations == meter.before.compilations);
    NOVA_CHECK(server.Costs().resultHits == meter.before.resultHits + 1000);
    NOVA_CHECK(meter.heap.ActiveBytes() == meter.baseline);

    const LocArg reversed[] = {args[1], args[0]};
    NOVA_TEXT(NOVA_GET(server.FormatRequired("pair", {reversed, 2})).View(), expected);
    NOVA_CHECK(server.Costs().resultHits == meter.before.resultHits + 1001);
    const LocArg floating[] = {LocArg::FromFloat("count", 7.0), args[1]};
    NOVA_TEXT(NOVA_GET(server.Format("pair", {floating, 2})).View(), expected);
    NOVA_CHECK(server.Costs().resultHits == meter.before.resultHits + 1001);
    NOVA_CHECK(server.Costs().compiledHits > meter.before.compiledHits);
    NOVA_CHECK(server.Costs().compilations == meter.before.compilations);
    char name[] = "Bob";
    const LocArg mutableArgs[] = {args[0], LocArg::FromString("who", name)};
    NOVA_TEXT(NOVA_GET(server.Format("pair", {mutableArgs, 2})).View(), "n=7 Bob");
    name[0] = 'R';
    NOVA_TEXT(NOVA_GET(server.Format("pair", {mutableArgs, 2})).View(), "n=7 Rob");
    const LocArg duplicate[] = {args[0], args[1], args[0]};
    NOVA_CHECK(server.Format("pair", {duplicate, 3}).IsErr());
    NOVA_CHECK(server.Format("pair", {args, 1}).IsErr());
    const LocArg wrong[] = {LocArg::FromString("count", "7"), args[1]};
    NOVA_CHECK(server.FormatRequired("pair", {wrong, 2}).IsErr());
    const LocaleFailure failure = server.LastFailure();
    NOVA_TEXT(failure.key, "pair");
    NOVA_TEXT(failure.locale, "en-US");
    NOVA_CHECK(failure.line == 2);
    NOVA_TEXT(NOVA_GET(server.FormatRequired("pair", values)).View(), expected);

    const LocaleMatch empty = NOVA_GET(server.ResolveRequired("empty"));
    NOVA_CHECK(empty.entry && empty.entry->text.IsEmpty() && empty.tableVersion != 0);
    NOVA_TEXT(empty.locale, "zh-Hant");
    NOVA_TEXT(NOVA_GET(server.FormatRequired("empty", {})).View(), "");
    NOVA_CHECK(server.ResolveRequired("absent").Code() == ErrorCode::NotFound);
    NOVA_CHECK(server.FormatRequired("absent", {}).Code() == ErrorCode::NotFound);
    NOVA_TEXT(server.LastFailure().key, "absent");
    NOVA_TEXT(NOVA_GET(server.Format("absent", {})).View(), "[MISSING:absent]");

    // A new snapshot resolves the identical key from the same English table.
    // Its compiled message survives, while the formatted result must miss.
    meter.Begin(server);
    NOVA_OK(server.SetActiveLocales("zh-Hant", "zh-Hant", "en-US"));
    NOVA_TEXT(NOVA_GET(server.Format("pair", values)).View(), expected);
    NOVA_CHECK(server.Costs().compilations == meter.before.compilations);
    NOVA_CHECK(server.Costs().resultHits == meter.before.resultHits);
    meter.Report(server, "region_and_format");

    first.server = &server;
    last.server = &server;
    NOVA_OK(server.AttachConsumer(1, &first));
    NOVA_OK(server.AttachConsumer(2, &last));
    meter.Begin(server);
    NOVA_OK(server.SetActiveLocale("en-US"));
    meter.Report(server, "switch");
    const uint64_t old = server.Generation();
    last.failPrepare = true;
    meter.Begin(server);
    NOVA_CHECK(server.SetActiveLocale("zh-Hant").IsErr());
    NOVA_CHECK(first.rollbackCalls == 1 && server.Generation() == old);
    meter.Report(server, "rollback");
    NOVA_TEXT(first.liveText, "Start");
    NOVA_TEXT(NOVA_GET(server.FormatRequired("ui.title", {})).View(), "Start");
    last.failPrepare = false;
    meter.Begin(server);
    NOVA_OK(server.SetActiveLocale("zh-Hant"));
    meter.Report(server, "retry");
    NOVA_TEXT(first.liveText, "開始");
    NOVA_TEXT(last.liveText, "開始");
    NOVA_CHECK(server.Generation() == old + 1);

    meter.Begin(server);
    NOVA_TEXT(NOVA_GET(server.Format("pair", values)).View(), expected);
    for (unsigned i = 0; i < 40; ++i) {
        char key[16]{};
        char text[16]{};
        snprintf(key, sizeof(key), "k%u", i);
        snprintf(text, sizeof(text), "text%u", i);
        NOVA_TEXT(NOVA_GET(server.Format(key, {})).View(), text);
    }
    NOVA_CHECK(server.Costs().compiledEvictions > meter.before.compiledEvictions);
    NOVA_CHECK(server.Costs().resultEvictions > meter.before.resultEvictions);
    const uint64_t cold = server.Costs().compilations;
    NOVA_TEXT(NOVA_GET(server.Format("pair", values)).View(), expected);
    NOVA_CHECK(server.Costs().compilations == cold + 1);
    NOVA_TEXT(NOVA_GET(server.Format("pair", values)).View(), expected);
    NOVA_CHECK(server.Costs().compilations == cold + 1);
    meter.Report(server, "evict_and_reread");
}

void TestLocaleCosts() {
    LocaleMeter meter;
    ExerciseLocaleCosts(meter);
    NOVA_CHECK(meter.heap.ActiveBytes() == 0 && meter.heap.ActiveCount() == 0);
    NOVA_CHECK(meter.heap.InvalidDeallocationCount() == 0 && meter.heap.FailureCount() == 0);
    Pass("C13-cost");
}
