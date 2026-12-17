#pragma once

// Included in the test_localization.cpp harness after its assertion helpers.
void TestC13Graph() {
    HeapAllocator heap;
    HeapAllocator output;
    const AllocatorContext allocator = heap.Context();
    {
        auto graph = MakeUnique<LocaleFallbackGraph>(allocator, allocator);
        NOVA_CHECK(graph);
        NOVA_OK(graph->AddLocale("zh-Hant-HK"));
        NOVA_OK(graph->AddLocale("zh-Hant"));
        NOVA_OK(graph->AddLocale("zh-Hans"));
        NOVA_OK(graph->AddLocale("en-US"));
        NOVA_OK(graph->AddFallback("zh-Hant-HK", "zh-Hant"));
        NOVA_OK(graph->AddFallback("zh-Hant", "en-US"));
        const uint64_t allocations = heap.TotalAllocationCount();
        NOVA_OK(graph->Build());
        NOVA_CHECK(heap.TotalAllocationCount() == allocations);
        Array<String> chain(output.Context());
        NOVA_OK(graph->ResolveChain("zh-hant-hk", chain));
        NOVA_CHECK(chain.Size() == 3);
        NOVA_TEXT(chain.Data()[0].View(), "zh-Hant-HK");
        NOVA_TEXT(chain.Data()[1].View(), "zh-Hant");
        NOVA_TEXT(chain.Data()[2].View(), "en-US");
        NOVA_CHECK(chain.Data()[1].GetAllocator().instanceId == output.InstanceId());
        NOVA_OK(graph->ResolveChain(chain.Data()[1].View(), chain));
        NOVA_CHECK(chain.Size() == 2);
        NOVA_TEXT(chain.Data()[0].View(), "zh-Hant");
        NOVA_OK(graph->ResolveChain("zh-Hans", chain));
        NOVA_CHECK(chain.Size() == 1);
        NOVA_TEXT(chain.Data()[0].View(), "zh-Hans");
    }
    {
        auto graph = MakeUnique<LocaleFallbackGraph>(allocator, allocator);
        NOVA_CHECK(graph);
        NOVA_OK(graph->AddLocale("fr-CA"));
        NOVA_OK(graph->AddLocale("fr"));
        NOVA_OK(graph->AddLocale("en"));
        NOVA_OK(graph->AddFallback("fr-CA", "fr"));
        NOVA_OK(graph->AddFallback("fr", "en"));
        NOVA_OK(graph->AddFallback("en", "fr"));
        const auto cycle = graph->Build();
        NOVA_CHECK(cycle.Code() == ErrorCode::CyclicDependency && !graph->IsBuilt());
        NOVA_TEXT(cycle.GetError().sourceTag, "LocaleFallbackGraph");
        NOVA_TEXT(graph->TagAt(cycle.GetError().position), "fr");
    }
    {
        auto graph = MakeUnique<LocaleFallbackGraph>(allocator, allocator);
        NOVA_CHECK(graph);
        for (uint32_t i = 0; i < LocaleFallbackGraph::kMaxNodes; ++i) {
            const char tag[] = {static_cast<char>('a' + i / 26), static_cast<char>('a' + i % 26), 0};
            NOVA_OK(graph->AddLocale(tag));
        }
        const auto overflow = graph->AddLocale("zz");
        NOVA_CHECK(overflow.Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(overflow.GetError().position == LocaleFallbackGraph::kMaxNodes);
        NOVA_CHECK(graph->TagAt(overflow.GetError().position).IsEmpty());
        for (uint32_t i = 1; i <= LocaleFallbackGraph::kMaxDepth; ++i) {
            NOVA_OK(graph->AddFallback(graph->TagAt(i - 1), graph->TagAt(i)));
        }
        NOVA_OK(graph->Build());
        Array<String> chain(allocator);
        NOVA_OK(graph->ResolveChain("aa", chain));
        NOVA_CHECK(chain.Size() == LocaleFallbackGraph::kMaxDepth + 1);
    }
    {
        // The direct shortcut visits the shared suffix first. The longer
        // route to the same suffix still has nine edges and must be rejected.
        auto graph = MakeUnique<LocaleFallbackGraph>(allocator, allocator);
        NOVA_CHECK(graph);
        const char* tags[] = {"en", "fr", "de", "es", "it", "ja", "ko", "ru", "ar", "he"};
        for (const char* tag : tags) {
            NOVA_OK(graph->AddLocale(tag));
        }
        NOVA_OK(graph->AddFallback("en", "ar"));
        for (uint32_t i = 1; i < 10; ++i) {
            NOVA_OK(graph->AddFallback(tags[i - 1], tags[i]));
        }
        const auto deep = graph->Build();
        NOVA_CHECK(deep.Code() == ErrorCode::Overflow && !graph->IsBuilt());
        NOVA_TEXT(graph->TagAt(deep.GetError().position), "en");
    }
    {
        // Depth two, but ten distinct tags. The graph is legal and the
        // nine-slot UI snapshot must reject this candidate without truncation.
        auto graph = MakeUnique<LocaleFallbackGraph>(allocator, allocator);
        auto server = MakeUnique<LocalizationServer>(allocator, allocator);
        NOVA_CHECK(graph && server);
        const char* tags[] = {"en", "fr", "de", "es", "it", "ja", "ko", "ru", "ar", "he"};
        for (const char* tag : tags) {
            NOVA_OK(graph->AddLocale(tag));
            NOVA_OK(server->AddLocaleNode(tag));
        }
        for (uint32_t i = 2; i < 10; ++i) {
            NOVA_OK(graph->AddFallback("fr", tags[i]));
            NOVA_OK(server->AddFallbackEdge("fr", tags[i]));
        }
        const auto full = graph->AddFallback("fr", "en");
        NOVA_CHECK(full.Code() == ErrorCode::OutOfCapacity);
        NOVA_TEXT(graph->TagAt(full.GetError().position), "fr");
        NOVA_OK(graph->AddFallback("de", "en"));
        NOVA_OK(server->AddFallbackEdge("de", "en"));
        NOVA_OK(graph->Build());
        NOVA_OK(server->BuildFallbackGraph());
        Array<String> chain(allocator);
        NOVA_OK(graph->ResolveChain("fr", chain));
        NOVA_CHECK(chain.Size() == 10);
        NOVA_TEXT(chain.Data()[1].View(), "de");
        NOVA_TEXT(chain.Data()[2].View(), "en");
        NOVA_TEXT(chain.Data()[3].View(), "es");
        NOVA_OK(server->LoadStringTable("en", "key,text\nlabel,Start\n", StringTableFormat::Csv));
        NOVA_OK(server->SetActiveLocale("en"));
        const uint64_t old = server->Generation();
        NOVA_CHECK(server->SetActiveLocale("fr").Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(server->Generation() == old);
        NOVA_TEXT(server->ActiveLocale().Tag(), "en");
        NOVA_TEXT(server->Get("label"), "Start");
        NOVA_OK(server->SetActiveLocale("de"));
        NOVA_CHECK(server->Generation() == old + 1);
        NOVA_TEXT(server->Get("label"), "Start");
    }
    NOVA_CHECK(heap.ActiveCount() == 0 && output.ActiveCount() == 0);
    Pass("C13-graph");
}
