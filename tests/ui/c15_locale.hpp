#pragma once

// Include inside the test fixture's anonymous namespace. Exercise the actual
// checked interface in the same order as LocalizationServer::PublishSnapshot.
using LocaleTestConsumer = UiLocaleConsumer<i18n::ICheckedLocaleConsumer, i18n::LocaleSnapshot>;

class LocaleHud final : public LocaleTestConsumer {
public:
    using LocaleTestConsumer::LocaleTestConsumer;
    enum class Fault { None, Length, LastWrite, Layout, Missing, Full, Upload, Closed, Surface };
    Fault fault = Fault::None;
    uint32_t writes = 0;
#if defined(NOVA_UI_VERIFY_LOCALE)
    i18n::LocalizationServer* translations = nullptr;
#endif
    UiLocaleView staged{};

    Result<void> BuildLocale(UiSystem& ui, const i18n::LocaleSnapshot& snapshot, UiLocaleView& out) noexcept override {
        writes = 0;
        const StringView model("hud");
        StringView label(snapshot.generation == 1u ? "Ready" : (fault == Fault::Upload ? "上传" : "重试"));
#if defined(NOVA_UI_VERIFY_LOCALE)
        if (translations) label = translations->Get("hud.retry", &snapshot);
#endif
        const char* names[] = {"one", "two", "three", "four", "five", "six", "seven"};
        char tooLong[128];
        memset(tooLong, 'x', sizeof(tooLong));
        const StringView last = fault == Fault::Length ? StringView(tooLong, sizeof(tooLong)) : label;
        if (last.Size() >= 128u) return Error{ErrorCode::BufferTooSmall, model, StringView("seven"), 7u};
        const auto created = ui.CreateContext(StringView(snapshot.generation == 1u ? "hud_a" : "hud_b"), 640, 480);
        if (!created) return created.GetError();
        out.context = created.Value();
        auto result = ui.CreateDataModel(out.context, model);
        if (!result) return result;
        for (uint32_t i = 0; i < 7u; ++i) {
            const StringView field(names[i]);
            result = (i == 6u && fault == Fault::LastWrite)
                ? ui.RegisterFieldInt32(out.context, model, field, 42)
                : ui.RegisterFieldText(out.context, model, field, StringView("initial"));
            if (!result) return result;
        }
        result = ui.BindActionCallback(out.context, model, StringView("retry_game"), 107u);
        if (!result) return result;
        const auto doc = ui.LoadDocumentFromMemory(out.context, StringView(
            "<rml><head><link type=\"text/rcss\" href=\"simple.rcss\"/></head><body data-model=\"hud\">"
            "<div class=\"panel\"><div id=\"a\">{{one}}</div><div id=\"b\">{{two}}</div>"
            "<div id=\"c\">{{three}}</div><div id=\"d\">{{four}}</div>"
            "<div id=\"e\">{{five}}</div><div id=\"f\">{{six}}</div>"
            "<button id=\"go\" data-event-click=\"retry_game()\">{{seven}}</button></div></body></rml>"),
            StringView("locale.rml"));
        if (!doc) return doc.GetError();
        out.document = doc.Value();
        const auto element = ui.FindElementById(out.context, out.document, StringView("go"));
        if (!element) return element.GetError();
        out.anchor = element.Value();
        staged = out;
        for (uint32_t i = 0; i < 7u; ++i) {
            if (fault == Fault::LastWrite && i == 6u) {
                // Materialize the first six in the real candidate DOM before
                // sending a valid, short string to the seventh, numeric slot.
                result = ui.UpdateContext(out.context);
                if (!result) return result;
                for (const char* id : {"a", "b", "c", "d", "e", "f"}) {
                    const auto node = ui.FindElementById(out.context, out.document, id);
                    UiFixedText<256> actual{};
                    CHECK("C15-LOCALE", node && ui.GetElementText(node.Value(), actual) && actual.Equals(label));
                }
                CHECK("C15-LOCALE", ui.GetContextStats(out.context).dirtyNotifications == 6u);
            }
            result = ui.SetFieldText(out.context, model, StringView(names[i]), i == 6u ? last : label);
            if (!result) return result;
            ++writes;
        }
        if (fault == Fault::Full) return RequireText(StringView("甲乙丙丁戊己庚辛壬癸"), 90);
        if (fault == Fault::Layout) {
            result = ui.SetElementVisible(out.anchor, false);
            if (!result) return result;
        }
        return RequireText(label, 20);
    }

    Result<void> ValidateOwner(const i18n::LocaleSnapshot&, const UiLocaleView&) noexcept override {
        if (fault == Fault::Surface) return Error{ErrorCode::SurfaceLost, StringView("hud"), StringView("resized")};
        return Result<void>::Success();
    }
};

void TestC15Locale() noexcept {
    const int failures = g_failures;
    const char* unit = "C15-LOCALE";
    TestRhiFixture fx;
    CHECK(unit, fx.Init());
    UiSystem ui;
    UiSystemConfig config{};
    config.allocator = fx.allocator;
    config.device = fx.device.Get();
    config.graphics2D = &fx.g2d;
    config.atlasConfig.pageWidth = 128u;
    config.atlasConfig.pageHeight = 128u;
    config.atlasConfig.maxPages = 1u;
    CHECK(unit, ui.Initialize(config).IsOk());
    CHECK(unit, ui.SetMemoryFile(StringView("simple.rcss"), StringView(kSimpleRcss)).IsOk());
    LocaleHud hud(ui);
    i18n::ICheckedLocaleConsumer& checked = hud;
    i18n::LocaleSnapshot current(fx.allocator), next(fx.allocator);
    current.generation = 1u;
    next.generation = 2u;
    // The server passes candidate as oldRef for its first publication.
    const auto initial = checked.PrepareLocale(current, current);
    CHECK(unit, initial.IsOk() && checked.ValidateBeforeCommit(current).IsOk());
    if (!initial) return;
    checked.CommitLocale(current);
    const auto old = hud.AcquireView();
    const auto originalRect = ui.GetElementRect(old.anchor);
    CHECK(unit, originalRect.IsOk());
    if (!originalRect) return;
    const auto layout = ui.GetContextStats(old.context).layoutVersion;
    const auto generation = ui.GetAtlas()->PageGeneration(0u);
    CHECK(unit, ui.GetAtlas()->GetPageInfo(0u).pendingReaders > 0u);
    CHECK(unit, ui.FocusElement(old.anchor).IsOk());
    CHECK(unit, ui.ImeSetComposition(old.context, StringView("测试")).IsOk());
    fx.device->CompleteAllSubmissions();

    using Fault = LocaleHud::Fault;
    const Fault faults[] = {Fault::Length, Fault::LastWrite, Fault::Missing, Fault::Layout, Fault::Upload,
                            Fault::Full, Fault::Closed, Fault::Surface};
    unsigned step = 0;
    for (const auto fault : faults) {
        ++step;
        ui.BeginFrame();
        hud.fault = fault;
        ui.GetDesktopRasterizer()->SetCodepointBlocked(0x91CDu, fault == Fault::Missing);
        if (fault == Fault::Upload) fx.device->SimulateNextSubmitFailure(ErrorCode::IOError);
        const auto fullBefore = ui.GetAtlas()->Stats().atlasFullCount;
        const auto prepared = checked.PrepareLocale(next, current);
        if (fault == Fault::Closed || fault == Fault::Surface) {
            CHECK(unit, prepared.IsOk());
            if (fault == Fault::Closed) CHECK(unit, ui.CloseDocument(hud.staged.context, hud.staged.document).IsOk());
            CHECK(unit, checked.ValidateBeforeCommit(next).IsErr());
            checked.RollbackLocale(current);
        } else {
            CHECK(unit, prepared.IsErr());
            if (fault == Fault::Length) CHECK(unit, hud.writes == 0 && prepared.Code() == ErrorCode::BufferTooSmall);
            if (fault == Fault::LastWrite) CHECK(unit, hud.writes == 6 && prepared.Code() == ErrorCode::InvalidArgument);
            if (fault == Fault::Layout) CHECK(unit, hud.writes == 7 && prepared.Code() == ErrorCode::InvalidState);
            if (fault == Fault::Missing) CHECK(unit, prepared.Code() == ErrorCode::IncompatibleContent);
            if (fault == Fault::Upload) CHECK(unit, prepared.Code() == ErrorCode::IOError);
            if (fault == Fault::Full) CHECK(unit, ui.GetAtlas()->Stats().atlasFullCount > fullBefore);
            if (prepared) checked.RollbackLocale(current);
        }
        CHECK(unit, checked.AppliedGeneration() == 1u && checked.RecoveryError().IsOk());
        CHECK(unit, ui.GetAtlas()->PageGeneration(0u) == generation);
        CHECK(unit, ui.GetContextStats(old.context).layoutVersion == layout);
        const auto ime = ui.GetImeState(old.context);
        CHECK(unit, ime.focusedElementId.Equals(StringView("go")) && ime.preeditText.Equals(StringView("测试")));
        for (const char* id : {"a", "b", "c", "d", "e", "f", "go"}) {
            const auto node = ui.FindElementById(old.context, old.document, StringView(id));
            UiFixedText<256> text{};
            CHECK(unit, node && ui.GetElementText(node.Value(), text) && text.Equals(StringView("Ready")));
        }
        const auto rect = ui.GetElementRect(old.anchor);
        const auto r = originalRect.Value();
        CHECK(unit, rect && rect.Value().x == r.x && rect.Value().y == r.y &&
                    rect.Value().width == r.width && rect.Value().height == r.height);
        CHECK(unit, ui.BeginStep(old.context, step).IsOk());
        CHECK(unit, ui.ProcessPointerClick(old.context, r.CenterX(), r.CenterY(), step).IsOk());
        UiActionEvent actions[2]{};
        CHECK(unit, ui.DrainActionEvents(old.context, Span<UiActionEvent>(actions, 2)) == 1u && actions[0].actionId == 107u);
        CHECK(unit, ui.FocusElement(old.anchor).IsOk());
        CHECK(unit, ui.ImeSetComposition(old.context, StringView("测试")).IsOk());
        fx.device->CompleteAllSubmissions();
    }

    hud.fault = Fault::None;
    const auto prepared = checked.PrepareLocale(next, current);
    CHECK(unit, prepared.IsOk() && checked.ValidateBeforeCommit(next).IsOk());
    if (!prepared) return;
    CHECK(unit, !ui.IsInputEnabled(hud.staged.context));
    CHECK(unit, ui.ProcessPointerClick(hud.staged.context, 1, 1, 93).IsErr());
    checked.CommitLocale(next);
    CHECK(unit, !ui.IsInputEnabled(old.context) && ui.IsInputEnabled(hud.staged.context));
    CHECK(unit, ui.ProcessPointerClick(old.context, 1, 1, 94).IsErr());
    CHECK(unit, checked.AppliedGeneration() == 2u);
    const auto live = hud.AcquireView();
    UiFixedText<256> text{};
    CHECK(unit, ui.GetElementText(live.anchor, text) && text.Equals(StringView("重试")));
    const auto newRect = ui.GetElementRect(live.anchor);
    CHECK(unit, newRect && ui.ProcessPointerClick(live.context, newRect.Value().CenterX(), newRect.Value().CenterY(), 99u));
    CHECK(unit, ui.PendingActionEvents(live.context).Size() == 1u);
    CHECK(unit, hud.ReleaseView(live.document));
    CHECK(unit, !hud.CollectRetired(*fx.device) && ui.IsContextAlive(old.context));
    // NullDevice gives us a controllable submission timeline for the old reader.
    rhi::CommandEncoder encoder;
    CHECK(unit, encoder.Initialize(*fx.device, fx.allocator).IsOk());
    auto commands = encoder.Finish();
    CHECK(unit, commands.IsOk());
    if (!commands) return;
    const auto token = fx.device->Submit(commands.Value());
    CHECK(unit, token && hud.ReleaseView(old.document, token.Value()));
    CHECK(unit, !hud.CollectRetired(*fx.device) && ui.IsContextAlive(old.context));
    fx.device->CompleteAllSubmissions();
    CHECK(unit, hud.CollectRetired(*fx.device) && !ui.IsContextAlive(old.context));
    CHECK(unit, ui.GetElementRect(old.anchor).IsErr());
    if (g_failures == failures) {
        printf("PASS C15-LOCALE preflight=0 lastWrite=6 candidateDOM=6 layout=1 missing=1 full=1 upload=1 closed=1 surface=1 "
               "oldDOM=7 focus=1 hit=1 firstClicks=8 retry=1 retired=1\n");
    }
}
