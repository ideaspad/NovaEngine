#pragma once

struct TransactionTrace {
    unsigned rollbackOrder = 0;
    unsigned validations = 0;
    unsigned commits = 0;
    unsigned notifications = 0;
};

struct CheckedBinding final : ICheckedLocaleConsumer {
    LocalizationServer& server;
    TransactionTrace& trace;
    unsigned id;
    const char* required = "ui.title";
    bool failPrepare = false;
    bool failValidation = false;
    bool failRecovery = false;
    bool rotate = false;
    bool staged = false;
    uint64_t live = 0;
    uint64_t stagedPage = 0;
    uint64_t livePage = 0;
    char visible[64]{};
    char candidateText[64]{};

    CheckedBinding(LocalizationServer& owner, TransactionTrace& log, unsigned number)
        : server(owner), trace(log), id(number) {}

    Result<void> PrepareLocale(const LocaleSnapshot& candidate, const LocaleSnapshot&) override {
        NOVA_CHECK(!staged);
        auto translated = server.FormatRequired(required, {}, &candidate);
        if (!translated) return translated.GetError();
        CopyText(candidateText, sizeof(candidateText), translated.Value().View());
        stagedPage = 100 + candidate.generation;
        staged = true;
        if (failPrepare) {
            staged = false;
            stagedPage = 0;
            return Error{ErrorCode::InvalidState, "HUD", "last field", 7};
        }
        return {};
    }
    Result<void> ValidateBeforeCommit(const LocaleSnapshot& candidate) noexcept override {
        ++trace.validations;
        NOVA_CHECK(staged && stagedPage == 100 + candidate.generation);
        NOVA_CHECK(server.SetActiveLocale("ar-SA").Code() == ErrorCode::InvalidState);
        NOVA_CHECK(server.AttachConsumer(99, this).Code() == ErrorCode::InvalidState);
        server.DetachConsumer(1);
        NOVA_CHECK(server.PointerGate().PointerDown(8, server.InteractionGeneration(), "button").IsErr());
        if (rotate) server.NotifyLayoutRotation();
        if (failValidation) return Error{ErrorCode::StaleLease, "window", "atlas page", 9};
        return {};
    }
    void CommitLocale(const LocaleSnapshot& candidate) noexcept override {
        NOVA_CHECK(trace.validations == 3);
        ++trace.commits;
        live = candidate.generation;
        livePage = stagedPage;
        CopyText(visible, sizeof(visible), candidateText);
        staged = false;
    }
    void RollbackLocale(const LocaleSnapshot&) noexcept override {
        trace.rollbackOrder = trace.rollbackOrder * 10 + id;
        staged = false;
        stagedPage = 0;
    }
    Error RecoveryError() const noexcept override {
        return failRecovery ? Error{ErrorCode::IOError, "window", "restore failed", id} : Error{};
    }
    uint64_t AppliedGeneration() const noexcept override { return live; }
};

void TestTransactions(AllocatorContext allocator) {
    auto owner = MakeServer(allocator);
    auto& server = *owner;
    TransactionTrace trace{};
    CheckedBinding first(server, trace, 1), second(server, trace, 2), last(server, trace, 3);
    NOVA_OK(server.AttachCheckedConsumer(3, &last));
    NOVA_OK(server.AttachCheckedConsumer(1, &first));
    NOVA_OK(server.AttachCheckedConsumer(2, &second));
    server.DetachConsumer(3);
    NOVA_OK(server.AttachCheckedConsumer(3, &last));
    auto notify = [](void* ctx, const LocaleSnapshot&, const LocaleSnapshot&) {
        auto& log = *static_cast<TransactionTrace*>(ctx);
        NOVA_CHECK(log.commits == 3);
        ++log.notifications;
    };
    NOVA_CHECK(server.Subscribe(5, Callback<void(const LocaleSnapshot&, const LocaleSnapshot&)>(
                                          notify, &trace)).IsValid());
    NOVA_OK(server.SetActiveLocale("en-US"));
    NOVA_CHECK(trace.notifications == 1);
    for (unsigned mode = 0; mode < 4; ++mode) {
        trace = {};
        const auto old = server.Snapshot();
        const auto revision = server.LayoutRevision();
        const auto interaction = server.InteractionGeneration();
        NOVA_OK(server.PointerGate().PointerDown(7, interaction, "button"));
        last.failPrepare = mode == 0;
        last.failValidation = mode == 1;
        last.required = mode == 2 ? "absent" : "ui.title";
        last.rotate = mode == 3;
        auto failed = server.SetActiveLocale("zh-Hans");
        const ErrorCode codes[] = {ErrorCode::InvalidState, ErrorCode::StaleLease, ErrorCode::NotFound,
                                   ErrorCode::Canceled};
        NOVA_CHECK(failed.Code() == codes[mode]);
        NOVA_CHECK(trace.rollbackOrder == ((mode == 0 || mode == 2) ? 21u : 321u));
        NOVA_CHECK(!server.IsQuarantined() && server.Snapshot().Get() == old.Get());
        const uint64_t rotation = mode == 3 ? 1 : 0;
        NOVA_CHECK(server.LayoutRevision() == revision + rotation);
        NOVA_CHECK(server.InteractionGeneration() == interaction + rotation);
        NOVA_CHECK(!trace.commits && !trace.notifications);
        if (mode == 2) {
            NOVA_TEXT(server.LastFailure().key, "absent");
            NOVA_TEXT(server.LastFailure().locale, "zh-Hans");
        }
        for (auto* item : {&first, &second, &last}) {
            NOVA_CHECK(!item->staged && item->live == old->generation && item->livePage == old->generation + 100);
            NOVA_TEXT(item->visible, "Score");
        }
        NOVA_TEXT(server.Get("ui.title"), "Score");
        if (rotation) {
            NOVA_CHECK(server.PointerGate().PointerUp(7, interaction, "button") == PointerReleaseResult::RejectedCanceled);
            NOVA_OK(server.PointerGate().PointerDown(9, interaction + 1, "button"));
        }
        const unsigned pointer = rotation ? 9 : 7;
        NOVA_CHECK(server.PointerGate().PointerUp(pointer, interaction + rotation, "button") == PointerReleaseResult::Clicked);
        NOVA_CHECK(server.PointerGate().PointerUp(pointer, interaction + rotation, "button") == PointerReleaseResult::NoActivePress);
        last.failPrepare = last.failValidation = last.rotate = false;
        last.required = "ui.title";
        trace = {};
        NOVA_OK(server.SetActiveLocale("zh-Hans"));
        NOVA_CHECK(trace.notifications == 1 && server.Generation() == old->generation + 1);
        NOVA_TEXT(last.visible, "得分");
        NOVA_TEXT(server.Get("ui.title", old.Get()), "Score");
        trace = {};
        NOVA_OK(server.SetActiveLocale("en-US"));
    }
    trace = {};
    const auto b = NOVA_GET(server.BeginLocaleRequest());
    const auto a = NOVA_GET(server.BeginLocaleRequest());
    NOVA_CHECK(b < a);
    NOVA_OK(server.CompleteLocaleRequest(a, "en-US"));
    const auto current = server.Snapshot();
    NOVA_CHECK(server.CompleteLocaleRequest(b, "zh-Hans").Code() == ErrorCode::Canceled);
    NOVA_CHECK(server.CompleteLocaleRequest(a, "ar-SA").Code() == ErrorCode::Canceled);
    NOVA_CHECK(current.Get() == server.Snapshot().Get() && trace.notifications == 1);
    NOVA_TEXT(server.Get("ui.title"), "Score");

    // A late table doesn't retroactively change a retained fallback snapshot.
    trace = {};
    NOVA_OK(server.SetActiveLocale("zh-Hant-HK"));
    auto pinned = server.Snapshot();
    static_assert(std::is_same_v<decltype(pinned.Get()), const LocaleSnapshot*>);
    static_assert(!std::is_assignable_v<decltype((pinned->uiFallbackCount)), uint32_t>);
    NOVA_CHECK(server.LoadStringTable("zh-Hant-HK", "kept,A\nkept,B\n", StringTableFormat::Csv).Code()
               == ErrorCode::DuplicateKey);
    NOVA_TEXT(server.LastFailure().key, "kept");
    NOVA_CHECK(server.LastFailure().line == 2);
    NOVA_OK(server.LoadStringTable("zh-Hant-HK", "ui.title,HK\n", StringTableFormat::Csv));
    NOVA_TEXT(server.Get("ui.title"), "得分繁");
    trace = {};
    NOVA_OK(server.SetActiveLocale("zh-Hant-HK"));
    NOVA_TEXT(server.Get("ui.title"), "HK");
    NOVA_TEXT(server.Get("ui.title", pinned.Get()), "得分繁");
    LocaleSnapshot malformed(allocator);
    malformed.uiFallbackCount = LocaleFallbackGraph::kMaxDepth + 2;
    NOVA_CHECK(server.FormatRequired("ui.title", {}, &malformed).Code() == ErrorCode::OutOfCapacity);
    NOVA_TEXT(server.LastFailure().key, "ui.title");
    NOVA_TEXT(server.Get("ui.title"), "HK");

    trace = {};
    last.failValidation = true;
    second.failRecovery = true;
    auto trusted = server.Snapshot();
    NOVA_CHECK(server.SetActiveLocale("ar-SA").Code() == ErrorCode::StaleLease);
    NOVA_CHECK(trace.rollbackOrder == 321 && !trace.commits && !trace.notifications);
    NOVA_CHECK(server.IsQuarantined() && server.Snapshot().Get() == trusted.Get());
    NOVA_CHECK(server.SetActiveLocale("en-US").Code() == ErrorCode::InvalidState);
    NOVA_CHECK(server.FormatRequired("ui.title", {}).Code() == ErrorCode::InvalidState);
    NOVA_CHECK(server.Get("ui.title").IsEmpty());
    NOVA_CHECK(server.PointerGate().PointerDown(7, server.InteractionGeneration(), "button").IsErr());
    auto fault = server.LastFailure();
    NOVA_CHECK(fault.primary.code == ErrorCode::StaleLease && fault.owner == 3);
    NOVA_CHECK(fault.recovery.code == ErrorCode::IOError && fault.recoveryOwner == 2);
    NOVA_TEXT(fault.primary.message, "atlas page");
    NOVA_TEXT(fault.recovery.message, "restore failed");

    // A fresh service is required after quarantine. Also cover the failure of
    // Prepare's own cleanup, before its participant enters the prepared prefix.
    auto rebuilt = MakeServer(allocator);
    NOVA_OK(rebuilt->SetActiveLocale("en-US"));
    NOVA_TEXT(rebuilt->Get("ui.title"), "Score");
    CheckedBinding partial(*rebuilt, trace, 4);
    partial.failPrepare = partial.failRecovery = true;
    NOVA_OK(rebuilt->AttachCheckedConsumer(4, &partial));
    trace = {};
    NOVA_CHECK(rebuilt->SetActiveLocale("ar-SA").Code() == ErrorCode::InvalidState);
    NOVA_CHECK(rebuilt->IsQuarantined() && !trace.rollbackOrder && !trace.commits);
    NOVA_CHECK(rebuilt->LastFailure().owner == 4 && rebuilt->LastFailure().recoveryOwner == 4);
    NOVA_TEXT(rebuilt->LastFailure().primary.message, "last field");
    NOVA_TEXT(rebuilt->LastFailure().recovery.message, "restore failed");
    Pass("C13-transactions");
}
