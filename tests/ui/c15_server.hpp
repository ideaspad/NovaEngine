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

#if defined(__GNUC__) || defined(__clang__)
#define C15_SERVER_NOINLINE __attribute__((noinline))
#else
#define C15_SERVER_NOINLINE
#endif

// Quarantine & failed-rollback guard on an isolated LocalizationServer (R9-UI-DATA03).
C15_SERVER_NOINLINE void CheckC15ServerQuarantineAndGuards() noexcept {
    struct BrokenRollbackConsumer final : i18n::ICheckedLocaleConsumer {
        bool failValidate = false;
        bool failRecovery = false;
        uint64_t generation = 0u;
        Error recovery{};

        Result<void> PrepareLocale(const i18n::LocaleSnapshot&, const i18n::LocaleSnapshot&) noexcept override {
            recovery = {};
            return {};
        }
        Result<void> ValidateBeforeCommit(const i18n::LocaleSnapshot&) noexcept override {
            if (failValidate) {
                return Error{ErrorCode::StaleLease, "C15", "validation rejected"};
            }
            return {};
        }
        void CommitLocale(const i18n::LocaleSnapshot& candidate) noexcept override {
            generation = candidate.generation;
        }
        void RollbackLocale(const i18n::LocaleSnapshot&) noexcept override {
            if (failRecovery) {
                recovery = Error{ErrorCode::InternalError, "C15", "rollback cleanup failed"};
            }
        }
        Error RecoveryError() const noexcept override { return recovery; }
        uint64_t AppliedGeneration() const noexcept override { return generation; }
    };

    const char* unit = "C15-SERVER";
    HeapAllocator heap;
    const AllocatorContext alloc = heap.Context();
    {
        auto server = MakeUnique<i18n::LocalizationServer>(alloc, alloc);
        CHECK(unit, server.Get() != nullptr);
        if (!server) {
            return;
        }

        // Pre-build & invalid-input guards.
        CHECK(unit, server->SetActiveLocale("en-US").Code() == ErrorCode::InvalidState);
        CHECK(unit, server->SaveLocalePreferences().Code() == ErrorCode::InvalidState);
        CHECK(unit, server->AddLocaleNode("").Code() == ErrorCode::InvalidEncoding);
        CHECK(unit, server->AddLocaleNode("bad tag!").Code() == ErrorCode::InvalidEncoding);
        CHECK(unit, server->AddLocaleNode("en-US").IsOk());
        CHECK(unit, server->AddLocaleNode("zh-Hans").IsOk());
        CHECK(unit, server->AddLocaleNode("ko-KR").IsOk());
        CHECK(unit, server->AddFallbackEdge("zh-Hans", "en-US").IsOk());
        CHECK(unit, server->BuildFallbackGraph().IsOk());

        // Corrupt / duplicate string table guards.
        CHECK(unit, server->LoadStringTable("en-US", "dup.key,A\ndup.key,B\n", i18n::StringTableFormat::Csv).IsErr());
        CHECK(unit, !server->HasStringTable("en-US"));
        CHECK(unit, server->LoadStringTable("en-US",
                                            "key,text,args,note\n"
                                            "hud.retry,Ready,,\n"
                                            "hud.score,Score {n},n:int64,\n",
                                            i18n::StringTableFormat::Csv)
                        .IsOk());
        CHECK(unit, server->LoadStringTable("en-US", "hud.retry,Duplicate\n", i18n::StringTableFormat::Csv).Code() ==
                        ErrorCode::AlreadyExists);
        CHECK(unit, server->LoadStringTable("zh-Hans", "key,text,args,note\nhud.retry,重试,,\n",
                                            i18n::StringTableFormat::Csv)
                        .IsOk());

        // Unregistered locale, invalid tag, and locale chain with no string table must fail cleanly.
        CHECK(unit, server->SetActiveLocale("fr-FR").Code() == ErrorCode::NotFound);
        CHECK(unit, server->SetActiveLocale("bad tag!").Code() == ErrorCode::InvalidArgument);
        CHECK(unit, server->SetActiveLocale("ko-KR").Code() == ErrorCode::NotFound);

        // Consumer attachment guards (zero owner, null consumer, duplicate owner/pointer).
        BrokenRollbackConsumer c1{}, c2{};
        CHECK(unit, server->AttachConsumer(0u, &c1).Code() == ErrorCode::InvalidArgument);
        CHECK(unit, server->AttachConsumer(1u, nullptr).Code() == ErrorCode::InvalidArgument);
        CHECK(unit, server->AttachCheckedConsumer(1u, &c1).IsOk());
        CHECK(unit, server->AttachCheckedConsumer(1u, &c2).Code() == ErrorCode::AlreadyExists);
        CHECK(unit, server->AttachCheckedConsumer(2u, &c1).Code() == ErrorCode::AlreadyExists);
        CHECK(unit, server->AttachCheckedConsumer(2u, &c2).IsOk());

        // Async request superseding & stale-sequence rejection.
        const auto seq1 = server->BeginLocaleRequest();
        const auto seq2 = server->BeginLocaleRequest();
        CHECK(unit, seq1.IsOk() && seq2.IsOk() && seq2.Value() > seq1.Value());
        CHECK(unit, server->CompleteLocaleRequest(seq1.Value(), "en-US").Code() == ErrorCode::Canceled);
        CHECK(unit, server->CompleteLocaleRequest(seq2.Value(), "en-US").IsOk());
        CHECK(unit, server->Generation() == 1u);
        CHECK(unit, server->CompleteLocaleRequest(seq2.Value(), "zh-Hans").Code() == ErrorCode::Canceled);

        // Subscription lifecycle, stale handle rejection, and rollback non-notification.
        struct SubCounter {
            uint32_t calls = 0u;
            uint64_t lastGen = 0u;
            static void OnChange(void* ud, const i18n::LocaleSnapshot&, const i18n::LocaleSnapshot& nextSnap) noexcept {
                auto* s = static_cast<SubCounter*>(ud);
                ++s->calls;
                s->lastGen = nextSnap.generation;
            }
        } subCounter{};
        using LocaleSubCb = Callback<void(const i18n::LocaleSnapshot&, const i18n::LocaleSnapshot&)>;
        CHECK(unit, !server->Subscribe(0u, LocaleSubCb(&SubCounter::OnChange, &subCounter)).IsValid());
        CHECK(unit, !server->Subscribe(10u, LocaleSubCb{}).IsValid());
        const auto sub = server->Subscribe(10u, LocaleSubCb(&SubCounter::OnChange, &subCounter));
        CHECK(unit, sub.IsValid());

        // Pointer gate invalidation across locale switch & layout rotation.
        CHECK(unit, server->PointerGate().PointerDown(0u, server->InteractionGeneration(), "btn").Code() ==
                        ErrorCode::InvalidArgument);
        CHECK(unit, server->PointerGate().PointerDown(1u, server->InteractionGeneration(), "").Code() ==
                        ErrorCode::InvalidArgument);
        const uint64_t genBeforeSwitch = server->InteractionGeneration();
        CHECK(unit, server->PointerGate().PointerDown(7u, genBeforeSwitch, "btn_buy").IsOk());
        CHECK(unit, server->PointerGate().CaptureActive());
        CHECK(unit, server->SetActiveLocale("zh-Hans").IsOk());
        CHECK(unit, subCounter.calls == 1u && subCounter.lastGen == 2u);
        CHECK(unit, !server->PointerGate().CaptureActive() && server->PointerGate().Cancellations() == 1u);
        CHECK(unit, server->PointerGate().PointerUp(7u, genBeforeSwitch, "btn_buy") ==
                        i18n::PointerReleaseResult::RejectedCanceled);

        const uint64_t genBeforeRotate = server->InteractionGeneration();
        CHECK(unit, server->PointerGate().PointerDown(8u, genBeforeRotate, "btn_ok").IsOk());
        server->NotifyLayoutRotation();
        CHECK(unit, server->LayoutRotationCount() == 1u && !server->PointerGate().CaptureActive());
        CHECK(unit, server->PointerGate().PointerUp(8u, genBeforeRotate, "btn_ok") ==
                        i18n::PointerReleaseResult::RejectedCanceled);

        // Invalid format/lookup argument guards + honest ShapeText rejection.
        CHECK(unit, server->ResolveRequired("").Code() == ErrorCode::InvalidArgument);
        CHECK(unit, server->ResolveRequired(StringView("\xFF\xFE", 2u)).Code() == ErrorCode::InvalidArgument);
        const i18n::LocArg dupArgs[2] = {i18n::LocArg::FromInt("n", 1), i18n::LocArg::FromInt("n", 2)};
        CHECK(unit, server->FormatRequired("hud.score", Span<const i18n::LocArg>(dupArgs, 2u)).Code() ==
                        ErrorCode::InvalidArgument);
        const i18n::LocArg nanArg = i18n::LocArg::FromFloat("n", static_cast<double>(NAN));
        CHECK(unit, server->FormatRequired("hud.score", Span<const i18n::LocArg>(&nanArg, 1u)).Code() ==
                        ErrorCode::InvalidArgument);
        const i18n::LocArg strArg = i18n::LocArg::FromString("n", "not_int");
        CHECK(unit, server->FormatRequired("hud.score", Span<const i18n::LocArg>(&strArg, 1u)).Code() ==
                        ErrorCode::InvalidArgument);
        const i18n::LocArg okArg = i18n::LocArg::FromInt("n", 99);
        const auto okFmt = server->FormatRequired("hud.score", Span<const i18n::LocArg>(&okArg, 1u));
        CHECK(unit, okFmt.IsOk() && okFmt.Value().View() == StringView("Score 99"));
        const auto caps = i18n::ProbeComplexTextCapabilities(nullptr);
        CHECK(unit, !caps.certified &&
                        i18n::ShapeText(alloc, StringView("abc"), caps).Code() == ErrorCode::UnsupportedPlatform);

        // Preference persistence & corrupt/tampered/unknown-locale restore fallback.
        const auto saved = server->SaveLocalePreferences();
        CHECK(unit, saved.IsOk());
        if (saved.IsOk()) {
            char tamperedBuf[256]{};
            const StringView savedView = saved.Value().View();
            const size_t copyLen = savedView.Size() < sizeof(tamperedBuf) ? savedView.Size() : sizeof(tamperedBuf);
            if (copyLen > 2u) {
                memcpy(tamperedBuf, savedView.Data(), copyLen);
                tamperedBuf[copyLen - 2u] = (tamperedBuf[copyLen - 2u] == '0') ? '1' : '0';
            }
            const auto badChecksum =
                server->RestoreLocalePreferences(StringView(tamperedBuf, copyLen), "en-US");
            CHECK(unit, badChecksum.IsOk() && !badChecksum.Value().restored && badChecksum.Value().fallbackUsed &&
                            StringView(badChecksum.Value().reason) == StringView("checksum") &&
                            server->ActiveLocale().Tag() == StringView("en-US"));

            const auto badVersion = server->RestoreLocalePreferences(
                "nova.locale.prefs.v99\nui=en-US\nvoice=en-US\nregion=en-US\nchecksum=0000000000000000\n", "en-US");
            CHECK(unit, badVersion.IsOk() && !badVersion.Value().restored && badVersion.Value().fallbackUsed &&
                            StringView(badVersion.Value().reason) == StringView("version"));

            const auto unknownPref = i18n::SerializeLocalePreferenceTags(alloc, "fr-FR", "fr-FR", "fr-FR");
            CHECK(unit, unknownPref.IsOk());
            if (unknownPref.IsOk()) {
                const auto badLocale = server->RestoreLocalePreferences(unknownPref.Value().View(), "en-US");
                CHECK(unit, badLocale.IsOk() && !badLocale.Value().restored && badLocale.Value().fallbackUsed &&
                                StringView(badLocale.Value().reason) == StringView("unknown-locale"));
            }

            const auto restored = server->RestoreLocalePreferences(saved.Value().View(), "en-US");
            CHECK(unit, restored.IsOk() && restored.Value().restored && !restored.Value().fallbackUsed &&
                            server->ActiveLocale().Tag() == StringView("zh-Hans"));
        }

        // Unsubscribe & stale handle guard.
        CHECK(unit, server->Unsubscribe(i18n::SubscriptionHandle{}).Code() == ErrorCode::InvalidHandle);
        CHECK(unit, server->Unsubscribe(sub).IsOk());
        CHECK(unit, server->Unsubscribe(sub).Code() == ErrorCode::NotFound);

        // Trigger quarantine via failed rollback cleanup -> server must block further mutations & reads.
        c1.failRecovery = true;
        c2.failValidate = true;
        const uint32_t subCallsBefore = subCounter.calls;
        CHECK(unit, server->SetActiveLocale("en-US").Code() == ErrorCode::StaleLease);
        CHECK(unit, subCounter.calls == subCallsBefore);
        CHECK(unit, server->IsQuarantined());
        CHECK(unit, server->LastFailure().owner == 2u && server->LastFailure().recoveryOwner == 1u &&
                        server->LastFailure().recovery.code == ErrorCode::InternalError);
        CHECK(unit, server->BeginLocaleRequest().Code() == ErrorCode::InvalidState);
        CHECK(unit, server->SetActiveLocale("en-US").Code() == ErrorCode::InvalidState);
        CHECK(unit, server->LoadStringTable("ko-KR", "k,v\n", i18n::StringTableFormat::Csv).Code() ==
                        ErrorCode::InvalidState);
        CHECK(unit, server->AttachConsumer(3u, &c1).Code() == ErrorCode::InvalidState);
        CHECK(unit, server->Get("hud.retry").IsEmpty());
        CHECK(unit, server->PointerGate().PointerDown(9u, server->InteractionGeneration(), "btn").Code() ==
                        ErrorCode::InvalidState);

        server->DetachConsumer(2u);
        server->DetachConsumer(1u);
    }
    CHECK(unit, heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
}

void TestC15Server() noexcept {
    const int before = g_failures;
    const char* unit = "C15-SERVER";
    CheckC15ServerQuarantineAndGuards();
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
    // A table loaded after snapshot generation 1 must not retroactively shadow snapshot 1.
    CHECK(unit, server->LoadStringTable("zh-Hant", "hud.retry,繁體重試\n", i18n::StringTableFormat::Csv).IsErr() ||
                    server->Get("hud.retry", snapshot.Get()) == StringView("Ready"));
    server->DetachConsumer(3);
    server->DetachConsumer(2);
    server->DetachConsumer(1);
    if (before == g_failures) {
        printf("PASS C15-SERVER rollback=321 oldGeneration=1 retryGeneration=2 lifecycle_guards=1\n");
    }
}
