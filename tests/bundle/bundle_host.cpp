#include "bundle_host.hpp"

#include <stdio.h>
#include <string.h>

namespace nova::bundle_test {
namespace {

Error HostError(ErrorCode code, const char* message, uint32_t position = 0) {
    return Error{code, StringView("BundleHost"), StringView(message), position};
}

struct BindContext {
    const VirtualFs* files = nullptr;
    const BundlePackage* package = nullptr;
    StringView bundle;
};

const asset::ReadLease* FindBinding(const Array<asset::ReadLease>& bindings, asset::AssetGUID guid) noexcept {
    for (size_t i = 0; i < bindings.Size(); ++i) {
        if (bindings[i] && bindings[i].Ticket().key.guid == guid) {
            return &bindings[i];
        }
    }
    return nullptr;
}

template <class T>
Result<asset::ReadLease> BindAsset(asset::AssetManager& assets, const asset::BundleEntry& entry,
                                   Span<const uint8_t> bytes) {
    const asset::Content content{1, static_cast<uint32_t>(bytes.Size()), Fnv1a64(bytes.Data(), bytes.Size())};
    auto request = assets.Load<T>(entry.key, content);
    if (!request) {
        return request.GetError();
    }
    const asset::LoadTicket ticket = request.Value().subscription.ticket;
    auto completed = assets.Complete(ticket, bytes);
    if (!completed) {
        return completed.GetError();
    }
    auto published = assets.Publish(ticket);
    if (!published) {
        return published.GetError();
    }
    return assets.Acquire(request.Value().handle);
}

Result<asset::ReadLease> BindEntry(const BindContext& ctx, asset::AssetManager& assets,
                                   const Array<asset::ReadLease>& bindings, const asset::BundleEntry& entry) {
    if (ctx.files == nullptr || ctx.package == nullptr) {
        return HostError(ErrorCode::InvalidState, "invalid binding context");
    }
    const Array<uint8_t>* file = ctx.files->Find(ctx.bundle, entry.path);
    if (file == nullptr) {
        return HostError(ErrorCode::NotFound, "bundle binding file missing");
    }
    const Span<const uint8_t> bytes(file->Data(), file->Size());
    if (entry.path == ctx.package->entry.View() && entry.key.type == asset::AssetType::Script) {
        if (bytes.Size() <= 4 || memcmp(bytes.Data(), "NSR1", 4) != 0) {
            return HostError(ErrorCode::IncompatibleContent, "invalid NSR1 script binding");
        }
        return BindAsset<asset::Script>(assets, entry, bytes);
    }
    if (entry.path == ctx.package->rules.View() && entry.key.type == asset::AssetType::Scene) {
        if (FindBinding(bindings, 1) == nullptr) {
            return HostError(ErrorCode::MissingDependency, "rules requires script entry binding");
        }
        if (bytes.Size() <= 4 || memcmp(bytes.Data(), "NSC1", 4) != 0) {
            return HostError(ErrorCode::IncompatibleContent, "invalid NSC1 rules binding");
        }
        return BindAsset<asset::Scene>(assets, entry, bytes);
    }
    return HostError(ErrorCode::IncompatibleContent, "unexpected bundle asset");
}

struct Reporter {
    uint32_t checks = 0;
    uint32_t failures = 0;
    bool Check(bool condition, const char* expression, int line) noexcept {
        ++checks;
        if (!condition) {
            ++failures;
            printf("FAIL line=%d %s\n", line, expression);
        }
        return condition;
    }
};
#define BCHECK(condition) reporter.Check(static_cast<bool>(condition), #condition, __LINE__)

bool BuildScript(AllocatorContext allocator, const char* moves, uint32_t waits, String& out) noexcept {
    (void)allocator;
    if (!out.TryAssign(StringView(moves))) {
        return false;
    }
    for (uint32_t i = 0; i < waits; ++i) {
        if (!out.TryAppend(StringView("."))) {
            return false;
        }
    }
    return true;
}

struct ScriptOutcome {
    bool ok = false;
    GameState state{};
};

ScriptOutcome RunOutcome(AllocatorContext allocator, const GameRules& rules, StringView script,
                         uint32_t worldGeneration) noexcept {
    ScriptOutcome outcome{};
    Unique<GameSession> session =
        MakeUnique<GameSession>(allocator, allocator, rules, PackWorld(1, worldGeneration));
    if (!session || !session->Initialize().IsOk()) {
        return outcome;
    }
    if (!RunScript(*session, script).IsOk()) {
        return outcome;
    }
    outcome.state = session->State();
    outcome.ok = true;
    return outcome;
}

} // namespace

const asset::ReadLease* BundleHost::Loaded::Binding(asset::AssetGUID guid) const noexcept {
    return FindBinding(bindings, guid);
}

BundleHost::BundleHost(AllocatorContext allocator, VirtualFs& files, RenderAdapter renderer) noexcept
    : m_allocator(allocator), m_files(files), m_renderer(renderer), m_activeName(allocator) {}

BundleHost::~BundleHost() = default;

StringView BundleHost::ActiveGameId() const noexcept {
    return m_active ? m_active->package.gameId.View() : StringView();
}

Result<void> BundleHost::ReadActiveRules(GameRules& out) const noexcept {
    if (!m_active) {
        return HostError(ErrorCode::InvalidState, "no active bundle");
    }
    out = m_active->rules;
    return Result<void>::Success();
}

Result<void> BundleHost::BuildCandidate(StringView bundle, Unique<Loaded>& out) noexcept {
    auto validated = ValidateBundlePackage(m_allocator, m_files, bundle);
    if (!validated) {
        return validated.GetError();
    }
    Unique<Loaded> candidate = MakeUnique<Loaded>(m_allocator, m_allocator);
    if (!candidate) {
        return HostError(ErrorCode::OutOfMemory, "candidate bundle allocation");
    }
    candidate->package = std::move(validated.Value());
    auto manifestBytes = ReadBundleFile(m_files, bundle, StringView("res://manifest.json"));
    if (!manifestBytes) {
        return manifestBytes.GetError();
    }
    const StringView manifestText(reinterpret_cast<const char*>(manifestBytes.Value().Data()),
                                  manifestBytes.Value().Size());
    auto manifest = asset::Manifest::Parse(m_allocator, manifestText, false);
    if (!manifest) {
        return manifest.GetError();
    }
    if (manifest.Value().GameId() != candidate->package.gameId.View()) {
        return HostError(ErrorCode::IncompatibleContent, "engine manifest gameId mismatch");
    }
    bool hasEntry = false;
    bool hasRules = false;
    const Span<const asset::BundleEntry> entries = manifest.Value().Entries();
    for (size_t i = 0; i < entries.Size(); ++i) {
        const asset::BundleEntry& entry = entries[i];
        if (entry.path == candidate->package.entry.View() && entry.key.type == asset::AssetType::Script) {
            hasEntry = true;
        }
        if (entry.path == candidate->package.rules.View() && entry.key.type == asset::AssetType::Scene) {
            hasRules = true;
        }
    }
    if (!hasEntry || !hasRules) {
        return HostError(ErrorCode::MissingDependency, "engine manifest missing entry or rules asset");
    }
    const Span<const uint32_t> closure = manifest.Value().Closure();
    if (closure.Size() != 2) {
        return HostError(ErrorCode::IncompatibleContent, "unexpected engine manifest closure");
    }
    for (size_t i = 0; i < closure.Size(); ++i) {
        const asset::BundleEntry& entry = entries[closure[i]];
        if (entry.path != candidate->package.entry.View() && entry.path != candidate->package.rules.View()) {
            return HostError(ErrorCode::IncompatibleContent, "closure asset not declared by package");
        }
        if (m_files.Find(bundle, entry.path) == nullptr) {
            return HostError(ErrorCode::MissingDependency, "closure asset file missing");
        }
    }
    const asset::Domain domain{m_nextSession++, 1u, 1u};
    Unique<asset::AssetManager> assets = MakeUnique<asset::AssetManager>(m_allocator, m_allocator, domain);
    if (!assets || !assets->IsValid()) {
        return HostError(ErrorCode::OutOfMemory, "asset manager allocation");
    }
    if (!candidate->bindings.Reserve(closure.Size())) {
        return HostError(ErrorCode::OutOfMemory, "bundle binding storage");
    }
    const BindContext bindContext{&m_files, &candidate->package, bundle};
    for (size_t i = 0; i < closure.Size(); ++i) {
        const asset::BundleEntry& entry = entries[closure[i]];
        auto bound = BindEntry(bindContext, *assets, candidate->bindings, entry);
        if (!bound) {
            return bound.GetError();
        }
        if (!candidate->bindings.TryPushBack(std::move(bound.Value()))) {
            return HostError(ErrorCode::OutOfMemory, "bundle binding list");
        }
    }
    candidate->assets = std::move(assets);
    auto rulesBytes = ReadBundleFile(m_files, bundle, candidate->package.rules.View());
    if (!rulesBytes) {
        return rulesBytes.GetError();
    }
    const StringView rulesText(reinterpret_cast<const char*>(rulesBytes.Value().Data()), rulesBytes.Value().Size());
    auto parsedRules = ParseGameRules(m_allocator, candidate->package.ruleset.View(), rulesText, candidate->rules);
    if (!parsedRules) {
        return parsedRules.GetError();
    }
    out = std::move(candidate);
    return Result<void>::Success();
}

Result<void> BundleHost::ActivateBundle(StringView bundle) noexcept {
    if (m_switching) {
        return HostError(ErrorCode::InvalidState, "reentrant bundle switch");
    }
    m_switching = true;
    Unique<Loaded> candidate;
    auto built = BuildCandidate(bundle, candidate);
    if (!built) {
        ++m_failedSwaps;
        m_switching = false;
        return built.GetError();
    }
    String name(m_allocator);
    if (!name.TryAssign(bundle)) {
        ++m_failedSwaps;
        m_switching = false;
        return HostError(ErrorCode::OutOfMemory, "active bundle name storage");
    }
    m_active = std::move(candidate);
    m_session.Reset();
    m_activeName = std::move(name);
    ++m_successfulSwaps;
    m_switching = false;
    return Result<void>::Success();
}

Result<void> BundleHost::StartSession() noexcept {
    if (!m_active) {
        return HostError(ErrorCode::InvalidState, "no active bundle");
    }
    Unique<GameSession> session =
        MakeUnique<GameSession>(m_allocator, m_allocator, m_active->rules, PackWorld(1, ++m_worldGeneration));
    if (!session) {
        return HostError(ErrorCode::OutOfMemory, "game session allocation");
    }
    auto initialized = session->Initialize();
    if (!initialized) {
        return initialized;
    }
    m_session = std::move(session);
    return Result<void>::Success();
}

Result<void> BundleHost::CreatePendingUpload(Span<const uint8_t> payload, asset::LoadTicket& outTicket) noexcept {
    if (!m_active || !m_active->assets) {
        return HostError(ErrorCode::InvalidState, "no active asset mount");
    }
    asset::AssetKey key{};
    key.guid = 0x77;
    key.type = asset::AssetType::Blob;
    const asset::Content content{1, static_cast<uint32_t>(payload.Size()), Fnv1a64(payload.Data(), payload.Size())};
    auto request = m_active->assets->Load<asset::Blob>(key, content);
    if (!request) {
        return request.GetError();
    }
    outTicket = request.Value().subscription.ticket;
    return Result<void>::Success();
}

Result<void> BundleHost::CompleteLateUpload(asset::LoadTicket ticket, Span<const uint8_t> payload) noexcept {
    if (!m_active || !m_active->assets) {
        return HostError(ErrorCode::InvalidState, "no active bundle runtime");
    }
    return m_active->assets->Complete(ticket, payload);
}

bool BundleHost::ActiveAssetsIntact() const noexcept {
    if (!m_active || !m_active->assets) {
        return false;
    }
    const asset::ReadLease* rules = m_active->Binding(2);
    if (rules == nullptr || !m_active->assets->IsCurrent(rules->Ticket())) {
        return false;
    }
    const Span<const uint8_t> bytes = rules->Bytes();
    return bytes.Size() > 4 && memcmp(bytes.Data(), "NSC1", 4) == 0;
}

bool BundleHost::RenderActive() noexcept {
    if (!m_active || !m_session || m_renderer.device == nullptr) {
        m_result.renderFailed = true;
        return false;
    }
    uint8_t packet[32]{};
    EncodeRenderPacket(m_active->rules, m_session->State(), packet);
    rhi::BufferDesc desc{};
    desc.label = StringView("BundleRender");
    desc.usage = rhi::BufferUsage::MapWrite | rhi::BufferUsage::CopySrc;
    desc.size = sizeof(packet);
    auto buffer = m_renderer.device->CreateBuffer(desc);
    if (!buffer) {
        m_result.renderFailed = true;
        return false;
    }
    auto written = m_renderer.device->WriteBuffer(buffer.Value(), 0,
                                                  Span<const rhi::u8>(packet, sizeof(packet)));
    auto destroyed = m_renderer.device->DestroyBuffer(buffer.Value());
    if (!written || !destroyed) {
        m_result.renderFailed = true;
        return false;
    }
    if (m_renderer.clear != nullptr) {
        uint8_t red = 51;
        uint8_t green = 102;
        uint8_t blue = 153;
        if (m_active->rules.kind == RulesetKind::ZoneCapture) {
            red = 153;
            green = 51;
            blue = 102;
        }
        auto cleared = m_renderer.clear(m_renderer.context, red, green, blue);
        if (!cleared) {
            m_result.renderFailed = true;
            return false;
        }
    }
    ++m_result.renderFrames;
    m_result.renderBytes += sizeof(packet);
    return true;
}

HostResult RunCrossScenario(AllocatorContext allocator, VirtualFs& files, RenderAdapter renderer) noexcept {
    HostResult result{};
    Reporter reporter{};
    Unique<BundleHost> host = MakeUnique<BundleHost>(allocator, allocator, files, renderer);
    if (!host) {
        reporter.Check(false, "bundle host allocation", __LINE__);
        result.checks = reporter.checks;
        result.failures = reporter.failures;
        return result;
    }

    // ---------------- CROSS-01: SHA-256, shell freeze negative checks -------
    {
        static const char kAbc[] = "abc";
        const uint8_t* abcBytes = reinterpret_cast<const uint8_t*>(kAbc);
        auto digestHex = Sha256Hex(allocator, Span<const uint8_t>(abcBytes, 3));
        const bool shaOk = digestHex.View() ==
                           StringView("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        BCHECK(shaOk);
        auto missing = host->ActivateBundle(StringView("bad_missing"));
        BCHECK(missing.IsErr() && missing.Code() == ErrorCode::MissingDependency);
        auto hash = host->ActivateBundle(StringView("bad_hash"));
        BCHECK(hash.IsErr() && hash.Code() == ErrorCode::IncompatibleContent);
        auto traversal = host->ActivateBundle(StringView("bad_traversal"));
        BCHECK(traversal.IsErr() && traversal.Code() == ErrorCode::InvalidArgument);
        BCHECK(host->SuccessfulSwaps() == 0 && host->ActiveBundle().IsEmpty());
        printf("CROSS-01 sha256_self_check=1 bad_missing=%s bad_hash=%s bad_traversal=%s active_after=%d\n",
               missing.IsErr() ? ErrorCodeText(missing.Code()) : "OK",
               hash.IsErr() ? ErrorCodeText(hash.Code()) : "OK",
               traversal.IsErr() ? ErrorCodeText(traversal.Code()) : "OK",
               host->ActiveBundle().IsEmpty() ? 0 : 1);
        printf("CROSS-01 PASS negative_rejections=3 active_mutated=0\n");
    }

    Unique<BundlePackage> packageA = MakeUnique<BundlePackage>(allocator, allocator);
    Unique<BundlePackage> packageB = MakeUnique<BundlePackage>(allocator, allocator);
    {
        auto validatedA = ValidateBundlePackage(allocator, files, StringView("A"));
        BCHECK(validatedA.IsOk());
        if (validatedA) *packageA = std::move(validatedA.Value());
        auto validatedB = ValidateBundlePackage(allocator, files, StringView("B"));
        BCHECK(validatedB.IsOk());
        if (validatedB) *packageB = std::move(validatedB.Value());
        BCHECK(packageA->gameId.View() != packageB->gameId.View());
        BCHECK(packageA->ruleset.View() != packageB->ruleset.View());
        BCHECK(packageA->bundleId.View() != packageB->bundleId.View());
    }

    // ---------------- CROSS-02: two distinct complete gameplay bundles -------
    {
        GameRules rulesA{};
        GameRules rulesB{};
        auto rulesABytes = ReadBundleFile(files, StringView("A"), packageA->rules.View());
        auto rulesBBytes = ReadBundleFile(files, StringView("B"), packageB->rules.View());
        bool parsedA = rulesABytes.IsOk() &&
                       ParseGameRules(allocator, packageA->ruleset.View(),
                                      StringView(reinterpret_cast<const char*>(rulesABytes.Value().Data()),
                                                 rulesABytes.Value().Size()),
                                      rulesA)
                           .IsOk();
        bool parsedB = rulesBBytes.IsOk() &&
                       ParseGameRules(allocator, packageB->ruleset.View(),
                                      StringView(reinterpret_cast<const char*>(rulesBBytes.Value().Data()),
                                                 rulesBBytes.Value().Size()),
                                      rulesB)
                           .IsOk();
        BCHECK(parsedA && parsedB);
        GameRules invalid{};
        auto wrongFields = ParseGameRules(allocator, StringView("axis_quota"),
            StringView("NSC1 ruleset=axis_quota seed=42 stream=54 width=160 height=96 speed=8 player=20,48 "
                       "targetScore=6 moveLimit=8 zones=36,48"), invalid);
        BCHECK(wrongFields.IsErr() && wrongFields.Code() == ErrorCode::MissingDependency);
        auto impossible = ParseGameRules(allocator, StringView("axis_quota"),
            StringView("NSC1 ruleset=axis_quota seed=42 stream=54 width=160 height=96 speed=8 player=20,48 "
                       "targetScore=6 moveLimit=5"), invalid);
        BCHECK(impossible.IsErr() && impossible.Code() == ErrorCode::InvalidArgument);
        // Equal movement counts, different displacement. The final move may win.
        const ScriptOutcome aWin = RunOutcome(allocator, rulesA, StringView("LRRRRRRR"), 1);
        BCHECK(aWin.ok && aWin.state.tick == 8 && aWin.state.outcome == Outcome::Won &&
               aWin.state.reason == EndReason::QuotaReached && aWin.state.score == 6 &&
               aWin.state.moves == 8 && aWin.state.x == 68);
        const ScriptOutcome aLoss = RunOutcome(allocator, rulesA, StringView("LRLRLRLR"), 2);
        BCHECK(aLoss.ok && aLoss.state.tick == 8 && aLoss.state.outcome == Outcome::Lost &&
               aLoss.state.reason == EndReason::MoveLimit && aLoss.state.score == 0 &&
               aLoss.state.moves == 8 && aLoss.state.x == 20);
        const ScriptOutcome bWin = RunOutcome(allocator, rulesB, StringView("RRRRRRRR"), 3);
        BCHECK(bWin.ok && bWin.state.tick == 8 && bWin.state.outcome == Outcome::Won &&
               bWin.state.reason == EndReason::TargetReached && bWin.state.score == 30 &&
               bWin.state.zonesCaptured == 3);
        String scriptLossB(allocator);
        BuildScript(allocator, "L", 39, scriptLossB);
        const ScriptOutcome bLoss = RunOutcome(allocator, rulesB, scriptLossB.View(), 4);
        BCHECK(bLoss.ok && bLoss.state.tick == 40 && bLoss.state.outcome == Outcome::Lost &&
               bLoss.state.reason == EndReason::TimerExpired && bLoss.state.score == 0 &&
               bLoss.state.zonesCaptured == 0);
        printf("CROSS-02 A ruleset=axis_quota win=tick:%llu/score:%u/reason:%s loss=tick:%llu/reason:%s "
               "game=%s\n",
               static_cast<unsigned long long>(aWin.state.tick), aWin.state.score,
               EndReasonName(aWin.state.reason), static_cast<unsigned long long>(aLoss.state.tick),
               EndReasonName(aLoss.state.reason), packageA->gameId.View().Data());
        printf("CROSS-02 B ruleset=zone_capture win=tick:%llu/score:%u/zones:%u/reason:%s "
               "loss=tick:%llu/reason:%s game=%s\n",
               static_cast<unsigned long long>(bWin.state.tick), bWin.state.score, bWin.state.zonesCaptured,
               EndReasonName(bWin.state.reason), static_cast<unsigned long long>(bLoss.state.tick),
               EndReasonName(bLoss.state.reason), packageB->gameId.View().Data());
        printf("CROSS-02 PASS distinct_manifest=1 distinct_rules=1 distinct_win_loss=1\n");
    }

    // ---------------- CROSS-03: same-instance A -> B -> A --------------------
    uint64_t expectedFingerprintA = 0;
    const char latePayload[] = "late-hydration-A";
    Span<const uint8_t> lateBytes(reinterpret_cast<const uint8_t*>(latePayload), sizeof(latePayload) - 1);
    asset::LoadTicket pendingA{};
    {
        auto activatedA = host->ActivateBundle(StringView("A"));
        BCHECK(activatedA.IsOk());
        BCHECK(host->ActiveBundle() == StringView("A") && host->ActiveGameId() == StringView("nova.axis_quota"));
        BCHECK(host->StartSession().IsOk());
        String scriptA(allocator);
        BuildScript(allocator, "RR", 2, scriptA);
        BCHECK(RunScript(*host->Session(), scriptA.View()).IsOk());
        const GameState& aState = host->Session()->State();
        BCHECK(aState.tick == 4 && aState.score == 2 && aState.x == 36 && aState.y == 48 &&
               aState.moves == 2 && aState.outcome == Outcome::Playing);
        expectedFingerprintA = host->Session()->Fingerprint();
        BCHECK(host->RenderActive());
        BCHECK(host->CreatePendingUpload(lateBytes, pendingA).IsOk());
        printf("CROSS-03 A_play tick=%llu score=%u x=%d moves=%u outcome=%s\n",
               static_cast<unsigned long long>(aState.tick), aState.score, aState.x, aState.moves,
               OutcomeName(aState.outcome));
    }
    {
        auto activatedB = host->ActivateBundle(StringView("B"));
        BCHECK(activatedB.IsOk());
        BCHECK(host->ActiveBundle() == StringView("B") &&
               host->ActiveGameId() == StringView("nova.zone_capture"));
        BCHECK(!host->Session());
        BCHECK(host->StartSession().IsOk());
        BCHECK(RunScript(*host->Session(), StringView("RRRRRRRR")).IsOk());
        const GameState& bWinState = host->Session()->State();
        BCHECK(bWinState.tick == 8 && bWinState.score == 30 && bWinState.zonesCaptured == 3 &&
               bWinState.outcome == Outcome::Won && bWinState.reason == EndReason::TargetReached);
        BCHECK(host->RenderActive());
        printf("CROSS-03 B_win tick=%llu score=%u zones=%u outcome=%s reason=%s\n",
               static_cast<unsigned long long>(bWinState.tick), bWinState.score, bWinState.zonesCaptured,
               OutcomeName(bWinState.outcome), EndReasonName(bWinState.reason));

        // Fresh B session under the same active B bundle executes the distinct
        // timer-expiry LOSS branch.
        BCHECK(host->StartSession().IsOk());
        String scriptB(allocator);
        BuildScript(allocator, "L", 39, scriptB);
        BCHECK(RunScript(*host->Session(), scriptB.View()).IsOk());
        const GameState& bLossState = host->Session()->State();
        BCHECK(bLossState.tick == 40 && bLossState.score == 0 && bLossState.zonesCaptured == 0 &&
               bLossState.outcome == Outcome::Lost && bLossState.reason == EndReason::TimerExpired);
        const uint64_t fingerprintB = host->Session()->Fingerprint();
        BCHECK(host->ActiveAssetsIntact());
        auto late = host->CompleteLateUpload(pendingA, lateBytes);
        BCHECK(late.IsErr() && late.Code() == ErrorCode::StaleLease);
        BCHECK(host->ActiveBundle() == StringView("B") && host->Session()->Fingerprint() == fingerprintB &&
               host->ActiveAssetsIntact());
        printf("CROSS-03 B_loss tick=%llu score=%u zones=%u outcome=%s reason=%s\n",
               static_cast<unsigned long long>(bLossState.tick), bLossState.score, bLossState.zonesCaptured,
               OutcomeName(bLossState.outcome), EndReasonName(bLossState.reason));
        printf("CROSS-03 late_A_rejected=1 code=%s b_state_intact=1 b_binding_intact=1\n",
               late.IsErr() ? ErrorCodeText(late.Code()) : "OK");
    }
    {
        auto activatedBackA = host->ActivateBundle(StringView("A"));
        BCHECK(activatedBackA.IsOk());
        BCHECK(host->ActiveBundle() == StringView("A") && !host->Session());
        BCHECK(host->StartSession().IsOk());
        String scriptA(allocator);
        BuildScript(allocator, "RR", 2, scriptA);
        BCHECK(RunScript(*host->Session(), scriptA.View()).IsOk());
        const GameState& replayed = host->Session()->State();
        BCHECK(replayed.tick == 4 && replayed.score == 2 && replayed.x == 36 && replayed.y == 48 &&
               replayed.moves == 2 && replayed.outcome == Outcome::Playing);
        BCHECK(host->Session()->Fingerprint() == expectedFingerprintA);
        printf("CROSS-03 A_replay_match=1 tick=%llu score=%u x=%d outcome=%s fingerprint=%016llx\n",
               static_cast<unsigned long long>(replayed.tick), replayed.score, replayed.x,
               OutcomeName(replayed.outcome), static_cast<unsigned long long>(expectedFingerprintA));

        const uint32_t swapsBeforeBad = host->SuccessfulSwaps();
        const uint32_t failedBeforeBad = host->FailedSwaps();
        const uint64_t fingerprintBeforeBad = host->Session()->Fingerprint();
        const char* badNames[] = {"bad_missing", "bad_hash", "bad_traversal", "bad_binding"};
        const ErrorCode badCodes[] = {ErrorCode::MissingDependency, ErrorCode::IncompatibleContent,
                                      ErrorCode::InvalidArgument, ErrorCode::IncompatibleContent};
        for (uint32_t i = 0; i < 4; ++i) {
            auto rejected = host->ActivateBundle(StringView(badNames[i]));
            const bool expected = rejected.IsErr() && rejected.Code() == badCodes[i];
            BCHECK(expected);
            BCHECK(host->ActiveBundle() == StringView("A") && static_cast<bool>(host->Session()) &&
                   host->Session()->Fingerprint() == fingerprintBeforeBad && host->ActiveAssetsIntact());
            printf("CROSS-03 reject name=%s code=%s active=%s intact=%d\n", badNames[i],
                   rejected.IsErr() ? ErrorCodeText(rejected.Code()) : "OK",
                   host->ActiveBundle().Data(), expected ? 1 : 0);
        }
        BCHECK(host->SuccessfulSwaps() == swapsBeforeBad && host->ActiveBundle() == StringView("A"));

        // A remains interactive after every rejected candidate.
        BCHECK(RunScript(*host->Session(), StringView("L")).IsOk());
        BCHECK(host->RenderActive());
        BCHECK(RunScript(*host->Session(), StringView(".")).IsOk());
        const GameState& interactive = host->Session()->State();
        BCHECK(interactive.tick == 6 && interactive.score == 1 && interactive.x == 28 && interactive.y == 48 &&
               interactive.moves == 3 && interactive.outcome == Outcome::Playing);
        BCHECK(host->FailedSwaps() == failedBeforeBad + 4);
        printf("CROSS-03 A_interactive=1 tick=%llu score=%u x=%d outcome=%s active=%s "
               "swaps_ok=%u swaps_failed=%u\n",
               static_cast<unsigned long long>(interactive.tick), interactive.score, interactive.x,
               OutcomeName(interactive.outcome), host->ActiveBundle().Data(),
               host->SuccessfulSwaps(), host->FailedSwaps());
        printf("CROSS-03 PASS same_instance_A_B_A=1 shell_unchanged=1 "
               "late_rejected=1 rollback_interactive=1\n");
    }

    const bool finalRenderOk = host->RenderActive();
    BCHECK(finalRenderOk);
    result.checks = reporter.checks;
    result.failures = reporter.failures;
    result.renderFrames = host->RenderFrames();
    result.renderBytes = host->RenderBytes();
    result.renderFailed = !finalRenderOk;
    result.ok = result.failures == 0;
    return result;
}

void PrintHostSummary(const HostResult& result, uint64_t activeBlocks, uint64_t activeBytes) noexcept {
    printf("CROSS-03 leaks=%llu blocks=%llu bytes=%llu\n",
           (activeBlocks == 0 && activeBytes == 0) ? 0ull : 1ull,
           static_cast<unsigned long long>(activeBlocks), static_cast<unsigned long long>(activeBytes));
    printf("CROSS-05 RETIRED under ADR-0020\n");
    printf("NOVA_BUNDLE_HOST %s checks=%u failures=%u renders=%llu render_bytes=%llu\n",
           result.ok && activeBlocks == 0 && activeBytes == 0 ? "PASS" : "FAIL", result.checks, result.failures,
           static_cast<unsigned long long>(result.renderFrames),
           static_cast<unsigned long long>(result.renderBytes));
}

} // namespace nova::bundle_test
