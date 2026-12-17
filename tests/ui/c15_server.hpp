#pragma once

// The two sentinels observe whether the HUD still owns its staged context.
// On rollback, the last must see it alive and the first must see it gone.
struct LocaleSentinel final : i18n::ICheckedLocaleConsumer {
    UiSystem& ui;
    LocaleHud& hud;
    unsigned& order;
    unsigned id;
    uint64_t generation = 0;
    bool reject = false;

    LocaleSentinel(UiSystem& system, LocaleHud& consumer, unsigned& trace, unsigned index) noexcept
        : ui(system), hud(consumer), order(trace), id(index) {}
    Result<void> PrepareLocale(const i18n::LocaleSnapshot&, const i18n::LocaleSnapshot&) noexcept override {
        return {};
    }
    Result<void> ValidateBeforeCommit(const i18n::LocaleSnapshot&) noexcept override {
        if (reject) return Error{ErrorCode::StaleLease, "C15", "window closed"};
        return {};
    }
    void CommitLocale(const i18n::LocaleSnapshot& candidate) noexcept override { generation = candidate.generation; }
    void RollbackLocale(const i18n::LocaleSnapshot&) noexcept override {
        CHECK("C15-SERVER", ui.IsContextAlive(hud.staged.context) == (id == 3u));
        order = order * 10u + id;
    }
    Error RecoveryError() const noexcept override { return {}; }
    uint64_t AppliedGeneration() const noexcept override { return generation; }
};

void TestC15Server() noexcept {
    const int before = g_failures;
    const char* unit = "C15-SERVER";
    TestRhiFixture fx;
    CHECK(unit, fx.Init());
    UiSystem ui;
    UiSystemConfig config{};
    config.allocator = fx.allocator;
    config.device = fx.device.Get();
    config.graphics2D = &fx.g2d;
    CHECK(unit, ui.Initialize(config).IsOk());
    CHECK(unit, ui.SetMemoryFile("simple.rcss", kSimpleRcss).IsOk());
    LocaleHud hud(ui);
    unsigned order = 0;
    LocaleSentinel first(ui, hud, order, 1u), last(ui, hud, order, 3u);
    auto server = MakeUnique<i18n::LocalizationServer>(fx.allocator, fx.allocator);
    CHECK(unit, server.Get() != nullptr);
    if (!server) return;
    hud.translations = server.Get();
    CHECK(unit, server->AddLocaleNode("en-US").IsOk());
    CHECK(unit, server->AddLocaleNode("zh-Hans").IsOk());
    CHECK(unit, server->AddFallbackEdge("zh-Hans", "en-US").IsOk());
    CHECK(unit, server->BuildFallbackGraph().IsOk());
    CHECK(unit, server->LoadStringTable("en-US", "hud.retry,Ready\n", i18n::StringTableFormat::Csv).IsOk());
    CHECK(unit, server->LoadStringTable("zh-Hans", "hud.retry,重试\n", i18n::StringTableFormat::Csv).IsOk());
    CHECK(unit, server->AttachCheckedConsumer(1, &first).IsOk());
    CHECK(unit, server->AttachCheckedConsumer(2, &hud).IsOk());
    CHECK(unit, server->AttachCheckedConsumer(3, &last).IsOk());
    CHECK(unit, server->SetActiveLocale("en-US").IsOk());
    const auto snapshot = server->Snapshot();
    const auto old = hud.AcquireView();
    CHECK(unit, old.document.IsValid() && hud.AppliedGeneration() == 1u);
    last.reject = true;
    CHECK(unit, server->SetActiveLocale("zh-Hans").Code() == ErrorCode::StaleLease);
    CHECK(unit, order == 31u && !server->IsQuarantined() && server->LastFailure().owner == 3u);
    CHECK(unit, server->Snapshot().Get() == snapshot.Get() && server->Generation() == 1u);
    CHECK(unit, hud.AppliedGeneration() == 1u && first.generation == 1u && last.generation == 1u);
    UiFixedText<256> text{};
    CHECK(unit, ui.GetElementText(old.anchor, text) && text.Equals(server->Get("hud.retry")));
    CHECK(unit, hud.ReleaseView(old.document));
    last.reject = false;
    CHECK(unit, server->SetActiveLocale("zh-Hans").IsOk());
    CHECK(unit, server->Generation() == 2u && hud.AppliedGeneration() == 2u &&
                first.generation == 2u && last.generation == 2u);
    const auto live = hud.AcquireView();
    CHECK(unit, ui.GetElementText(live.anchor, text) && text.Equals(server->Get("hud.retry")) &&
                text.Equals("重试") && server->Get("hud.retry", snapshot.Get()) == StringView("Ready"));
    CHECK(unit, hud.ReleaseView(live.document));
    fx.device->CompleteAllSubmissions();
    CHECK(unit, hud.CollectRetired(*fx.device) && !ui.IsContextAlive(old.context));
    server->DetachConsumer(3);
    server->DetachConsumer(2);
    server->DetachConsumer(1);
    if (before == g_failures) printf("PASS C15-SERVER rollback=321 oldGeneration=1 retryGeneration=2\n");
}
