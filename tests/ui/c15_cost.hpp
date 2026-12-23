#pragma once

// Included inside test_ui.cpp's anonymous namespace. Exercise the same CPU
// transform path as Runtime2D. NullDevice supplies a completion marker after
// the Graphics2D recording; timings here are CPU costs, not GPU presentation.
class C15Cost {
public:
    static constexpr uint32_t kCells = 500;
    static constexpr uint32_t kFrames = 20;

    [[nodiscard]] bool Run() noexcept {
        if (!Prepare()) {
            return false;
        }
        for (uint32_t i = 0; i < 3; ++i) {
            if (!Frame(Scenario::Warm, i)) {
                printf("C15 warmup failed at frame=%u\n", i);
                return false;
            }
        }
        if (!CheckCells(Scenario::Idle, 0)) {
            return false;
        }
        constexpr Scenario scenarios[] = {
            Scenario::Idle, Scenario::RoundTrip, Scenario::Single, Scenario::Locale, Scenario::Scroll,
        };
        for (Scenario scenario : scenarios) {
            for (uint32_t i = 0; i < kFrames; ++i) {
                if (!Frame(scenario, i)) {
                    printf("C15 frame failed scenario=%s frame=%u\n", ScenarioName(scenario), i);
                    return false;
                }
                // Outside timing/allocation windows. Verify every cell at
                // both transitions and at the end of each run.
                if ((i < 2 || i + 1 == kFrames) && !CheckCells(scenario, i)) {
                    return false;
                }
            }
        }
        return m_ui.GetAtlas()->Stats().pagesEvicted > 0 && CheckResidency() && m_fx.heap.FailureCount() == 0;
    }

private:
    enum class Scenario { Warm, Idle, RoundTrip, Single, Locale, Scroll };

    static const char* ScenarioName(Scenario scenario) noexcept {
        constexpr const char* names[] = {"warm", "idle", "aba", "single", "locale", "scroll"};
        return names[static_cast<size_t>(scenario)];
    }

    [[nodiscard]] static uint64_t NowNs() noexcept {
#if defined(_WIN32)
        LARGE_INTEGER ticks{}, frequency{};
        if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0 || !QueryPerformanceCounter(&ticks)) {
            CHECK("C15-COST", false);
            return 0u;
        }
        const uint64_t value = static_cast<uint64_t>(ticks.QuadPart);
        const uint64_t hz = static_cast<uint64_t>(frequency.QuadPart);
        return (value / hz) * 1000000000u + (value % hz) * 1000000000u / hz;
#else
        timespec ts{};
        CHECK("C15-COST", clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
        return static_cast<uint64_t>(ts.tv_sec) * 1000000000u + static_cast<uint64_t>(ts.tv_nsec);
#endif
    }

    [[nodiscard]] static UiFixedText<8> CellName(uint32_t index) noexcept {
        UiFixedText<8> name{};
        name.Assign(StringView("f000"));
        for (size_t n = 3; n > 0; --n) {
            name.data[n] = static_cast<char>('0' + index % 10);
            index /= 10;
        }
        return name;
    }

    [[nodiscard]] static UiFixedText<8> CellValue(Scenario scenario, uint32_t frame, uint32_t cell) noexcept {
        UiFixedText<8> value{};
        if (scenario == Scenario::Scroll) {
            // Virtualized grid. Advance one screen of 20 distinct CJK
            // characters per frame through two deliberately small pages.
            uint8_t bytes[4]{};
            const uint32_t size = EncodeUtf8(0x4E10u + frame * 20 + cell % 20, bytes);
            value.Assign(StringView(reinterpret_cast<const char*>(bytes), size));
        } else if (scenario == Scenario::Locale && frame % 2 == 0) {
            value.Assign(StringView("\xE5\xBC\x80\xE5\xA7\x8B"));
        } else if (scenario == Scenario::Single && cell == kCells - 1 && frame % 2 == 0) {
            value.Assign(StringView("OG"));
        } else {
            value.Assign(StringView("GO"));
        }
        return value;
    }

    // Track allocator high water during candidate construction and rendering.
    // Snapshot verification has its own temporary arrays and is excluded.
    struct Meter final : IAllocator {
        HeapAllocator* heap = nullptr;
        bool measuring = false;
        uint64_t peak = 0;

        uint64_t InstanceId() const noexcept override { return heap->InstanceId(); }
        void* Allocate(size_t bytes, size_t alignment) noexcept override {
            void* ptr = heap->Allocate(bytes, alignment);
            if (ptr && measuring && heap->ActiveBytes() > peak) {
                peak = heap->ActiveBytes();
            }
            return ptr;
        }
        bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
            return heap->Deallocate(ptr, bytes, alignment);
        }
    };

    [[nodiscard]] bool Prepare() noexcept {
        m_meter.heap = &m_fx.heap;
        m_fx.allocator = MakeAllocatorContext(m_meter);
        if (!m_fx.Init() || m_marker.Initialize(*m_fx.device, m_fx.allocator).IsErr()) {
            return false;
        }
        UiSystemConfig cfg{};
        cfg.allocator = m_fx.allocator;
        cfg.device = m_fx.device.Get();
        cfg.graphics2D = &m_fx.g2d;
        cfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
        cfg.atlasConfig = GlyphAtlasConfig{128, 128, 2, 1};
        if (m_ui.Initialize(cfg).IsErr()) {
            return false;
        }
        return BuildGrid(StringView("grid"));
    }

    [[nodiscard]] bool BuildGrid(StringView contextName) noexcept {
        const auto context = m_ui.CreateContext(contextName, 1024, 768);
        if (context.IsErr()) {
            return false;
        }
        m_ctx = context.Value();
        String rml(m_fx.allocator);
        if (m_ui.CreateDataModel(m_ctx, m_model).IsErr() ||
            !rml.TryAppend(StringView("<rml><head><style>"
                                      "body{font-family:NovaCJK;font-size:20px;width:100%;height:100%;}"
                                      "div{display:block;position:absolute;width:48px;height:28px;}"
                                      "</style></head><body data-model=\"grid\">"))) {
            return false;
        }
        for (uint32_t i = 0; i < kCells; ++i) {
            const auto name = CellName(i);
            char cell[128]{};
            const int size = snprintf(cell, sizeof(cell),
                                      "<div id=\"%s\" style=\"left:%upx;top:%upx;\">{{ %s }}</div>",
                                      name.CStr(), 50u * (i % 20u), 30u * (i / 20u), name.CStr());
            if (size <= 0 || static_cast<size_t>(size) >= sizeof(cell) ||
                !rml.TryAppend(StringView(cell, static_cast<size_t>(size))) ||
                m_ui.RegisterFieldText(m_ctx, m_model, name.View(), StringView("GO")).IsErr()) {
                return false;
            }
        }
        if (!rml.TryAppend(StringView("</body></rml>"))) {
            return false;
        }
        const auto doc = m_ui.LoadDocumentFromMemory(m_ctx, rml.View(), StringView("grid.rml"));
        if (doc.IsErr()) {
            return false;
        }
        m_doc = doc.Value();
        return true;
    }

    [[nodiscard]] bool CheckCells(Scenario scenario, uint32_t frame) noexcept {
        UiDomSnapshot dom{};
        if (m_ui.CaptureDomSnapshot(m_ctx, m_doc, m_fx.allocator, dom).IsErr()) {
            return false;
        }
        for (uint32_t i = 0; i < kCells; ++i) {
            const auto* node = dom.FindById(CellName(i).View());
            if (!node || !node->visible || node->overflowsViewport ||
                !node->text.Equals(CellValue(scenario, frame, i).View())) {
                printf("C15 cell mismatch frame=%u cell=%u\n", frame, i);
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool Write(Scenario scenario, uint32_t frame) noexcept {
        if (scenario == Scenario::Idle || scenario == Scenario::Warm) {
            return true;
        }
        if (scenario == Scenario::RoundTrip) {
            const auto name = CellName(kCells - 1);
            return m_ui.SetFieldText(m_ctx, m_model, name.View(), StringView("OG")).IsOk() &&
                   m_ui.SetFieldText(m_ctx, m_model, name.View(), StringView("GO")).IsOk();
        }
        for (uint32_t i = 0; i < kCells; ++i) {
            const uint32_t target = scenario == Scenario::Single ? kCells - 1 : i;
            if (m_ui.SetFieldText(m_ctx, m_model, CellName(target).View(),
                                  CellValue(scenario, frame, target).View()).IsErr()) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool Frame(Scenario scenario, uint32_t frame) noexcept {
        m_marker.Abort();
        if (m_marker.FinishInto(m_commands).IsErr()) {
            return false;
        }
        const auto before = m_ui.GetContextStats(m_ctx);
        const auto renderBefore = m_ui.GetRenderStats();
        const auto atlasBefore = m_ui.GetAtlas()->Stats();
        const uint64_t allocBefore = m_fx.heap.TotalAllocationCount();
        m_ui.BeginFrame();
        m_fx.g2d.BeginFrame();
        const uint64_t start = NowNs();
        if (!Write(scenario, frame)) {
            return false;
        }
        const uint64_t written = NowNs();
        if (m_ui.UpdateContext(m_ctx).IsErr()) {
            return false;
        }
        const uint64_t updated = NowNs();
        if (m_ui.RenderContext(m_ctx, &m_fx.g2d).IsErr() || m_ui.FlushAtlasUploads().IsErr()) {
            return false;
        }
        // Finish uploads first. In-flight pages now have to come from
        // submitting the recorded frame, including on cache hits.
        m_fx.device->CompleteAllSubmissions();
        CHECK("C15-COST", m_ui.GetAtlas()->InFlightPageCount() == 0);
        const auto token = m_fx.device->Submit(m_commands);
        if (token.IsErr()) {
            return false;
        }
        m_ui.NotifyFrameSubmitted(token.Value());
        const uint64_t submitted = NowNs();
        const auto after = m_ui.GetContextStats(m_ctx);
        const auto render = m_ui.GetRenderStats();
        const auto atlas = m_ui.GetAtlas()->Stats();
        const uint32_t pages = m_ui.GetAtlas()->InFlightPageCount();
        m_fx.device->CompleteAllSubmissions();
        (void)m_ui.CollectDeferredDeletions(token.Value());
        CHECK("C15-COST", pages > 0 && render.pageSamples > renderBefore.pageSamples);
        CHECK("C15-COST", m_fx.g2d.Items().Size() >= kCells);
        CHECK("C15-COST", atlas.placeholderFallbackCount == 0);
        if (scenario == Scenario::Warm) {
            return true;
        }
        const uint64_t dirty = after.dirtyNotifications - before.dirtyNotifications;
        const uint64_t updates = after.updatePassCount - before.updatePassCount;
        const uint64_t layouts = after.layoutCount - before.layoutCount;
        const uint32_t compiles = render.compiledGeometries - renderBefore.compiledGeometries;
        const uint64_t requests = render.geometryRequests - renderBefore.geometryRequests;
        const uint64_t hits = render.geometryCacheHits - renderBefore.geometryCacheHits;
        const uint64_t atlasBytes = atlas.dirtyUploadBytes - atlasBefore.dirtyUploadBytes;
        const uint64_t textureBytes = render.textureUploadBytes - renderBefore.textureUploadBytes;
        const uint64_t geometryBytes = render.geometryUploadBytes - renderBefore.geometryUploadBytes;
        const bool idle = scenario == Scenario::Idle || scenario == Scenario::RoundTrip;
        const uint32_t expectedDirty = idle ? 0u : (scenario == Scenario::Single ? 1u : kCells);
        CHECK("C15-COST", dirty == expectedDirty);
        CHECK("C15-COST", updates == (idle ? 0u : 1u));
        CHECK("C15-COST", layouts <= 1);
        CHECK("C15-COST", requests == hits + compiles);
        if (idle) {
            CHECK("C15-COST", layouts == 0 && requests == 0 && compiles == 0);
            CHECK("C15-COST", atlasBytes == 0 && textureBytes == 0 && geometryBytes == 0);
        } else if (scenario == Scenario::Single) {
            // First OG is cold. When toggling back, either retained shape
            // can already be in the cache. Reused meshes must be accounted for.
            CHECK("C15-COST", requests > 0 && hits > 0);
            CHECK("C15-COST", frame == 0 ? compiles == 1 : compiles <= 1);
        }
        printf("C15_COST scenario=%s frame=%u dirty=%llu updates=%llu layouts=%llu compiles=%u "
               "transformB=%llu copyB=%llu atlasB=%llu textureB=%llu geometryB=%llu allocs=%llu "
               "inFlight=%u evicted=%llu writesNs=%llu updateNs=%llu submitNs=%llu requests=%llu hits=%llu\n",
               ScenarioName(scenario), frame, U64(dirty), U64(updates), U64(layouts), compiles,
               U64(render.cpuTransformBytes - renderBefore.cpuTransformBytes), U64(m_fx.g2d.CpuCopyBytes()),
               U64(atlasBytes), U64(textureBytes), U64(geometryBytes), U64(m_fx.heap.TotalAllocationCount() - allocBefore),
               pages, U64(atlas.pagesEvicted - atlasBefore.pagesEvicted), U64(written - start), U64(updated - written),
               U64(submitted - updated), U64(requests), U64(hits));
        return true;
    }

    [[nodiscard]] bool CheckResidency() noexcept {
        // Old grid in English. Both contexts share the same UI, atlas and
        // Graphics2D. Their draws use successive frames so neither is overlaid.
        if (!Write(Scenario::Locale, 1) || !Frame(Scenario::Warm, 0) || !CheckCells(Scenario::Locale, 1)) {
            return false;
        }
        const auto oldContext = m_ctx;
        const auto oldDocument = m_doc;
        const uint64_t oldBytes = m_fx.heap.ActiveBytes();
        m_meter.peak = oldBytes;
        m_meter.measuring = true;
        if (!BuildGrid(StringView("grid_zh")) || !Write(Scenario::Locale, 0) || !Frame(Scenario::Warm, 0)) {
            return false;
        }
        const auto candidateContext = m_ctx;
        const auto candidateDocument = m_doc;
        m_ctx = oldContext;
        m_doc = oldDocument;
        if (!Frame(Scenario::Warm, 0)) {
            return false;
        }
        m_meter.measuring = false;
        const uint64_t bothBytes = m_fx.heap.ActiveBytes();
        if (!CheckCells(Scenario::Locale, 1)) {
            return false;
        }
        m_ctx = candidateContext;
        m_doc = candidateDocument;
        if (!CheckCells(Scenario::Locale, 0) || m_ui.DestroyContext(oldContext).IsErr() ||
            m_ui.IsContextAlive(oldContext) || !Frame(Scenario::Warm, 0) || !CheckCells(Scenario::Locale, 0)) {
            return false;
        }
        const uint64_t afterBytes = m_fx.heap.ActiveBytes();
        printf("C15_RESIDENCY oldCells=%u candidateCells=%u oldB=%llu bothB=%llu peakB=%llu afterB=%llu\n",
               kCells, kCells, U64(oldBytes), U64(bothBytes), U64(m_meter.peak), U64(afterBytes));
        return bothBytes > oldBytes && bothBytes <= m_meter.peak && afterBytes < bothBytes;
    }

    static unsigned long long U64(uint64_t value) noexcept { return static_cast<unsigned long long>(value); }

    Meter m_meter;
    TestRhiFixture m_fx;
    rhi::CommandEncoder m_marker;
    rhi::CommandBuffer m_commands;
    UiSystem m_ui;
    UiContextHandle m_ctx{};
    UiDocumentHandle m_doc{};
    const StringView m_model{"grid"};
};

inline void TestC15Cost() noexcept {
    const int failures = g_failures;
    C15Cost cost;
    CHECK("C15-COST", cost.Run());
    if (failures == g_failures) {
        printf("PASS C15-COST cells=%u frames_per_case=%u document_count=1\n", C15Cost::kCells, C15Cost::kFrames);
    }
}
