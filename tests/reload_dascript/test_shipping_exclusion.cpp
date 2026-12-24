// Shipping-profile verification for daScript bridges (compiled with -DNOVA_SHIPPING=1).
// Verifies:
// 1. NOVA_DASCRIPT_DEV_INSPECT is strictly 0 under NOVA_SHIPPING=1.
// 2. Core structured diagnostics, monotonic lease epochs, input/oversize guards,
//    and state-preserving transactional hot-reload still function cleanly.
// 3. Zero dev watch/inspection symbols are referenced or emitted (audited via llvm-nm + linker map).

#include "dascript_diagnostics.hpp"
#include "dascript_reload.hpp"
#include "dascript_runtime_lease.hpp"
#include "nano_contract_bridge.hpp"
#include "script_host_2d.hpp"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
#error "test_shipping_exclusion.cpp must be compiled with -DNOVA_SHIPPING=1"
#endif

static_assert(NOVA_DASCRIPT_DEV_INSPECT == 0, "Dev watch/inspect hooks MUST be compiled out under NOVA_SHIPPING=1");

namespace {

using namespace nova;
using namespace nova::dascript;
using namespace nova::reload;
using namespace nova::runtime2d;

uint32_t g_checks = 0u;

#define CHECK(...)                                                                \
    do {                                                                          \
        ++g_checks;                                                               \
        if (!(__VA_ARGS__)) {                                                     \
            fprintf(stderr, "FAIL line=%d %s\n", __LINE__, #__VA_ARGS__);         \
            return false;                                                         \
        }                                                                         \
    } while (false)

bool RunShippingChecks(AllocatorContext alloc) noexcept {
    CHECK(DasRuntimeLease::ActiveLeaseCount() == 0u && !DasRuntimeLease::IsManagedActive() &&
          DasRuntimeLease::CurrentEpoch() == 0u);

    static constexpr const char* kHostV1 =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    if (primary_pressed(ctx)) { panic(\"ship_panic_line_5\") }\n"
        "    set_field(ctx, 7l, get_field(ctx, 7l, 0l) + 5l)\n"
        "    add_score(ctx, 5)\n"
        "}\n";

    static constexpr const char* kHostV2 =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    set_field(ctx, 7l, get_field(ctx, 7l, 0l) + get_field(ctx, 10l, 0l))\n"
        "    add_score(ctx, 10)\n"
        "}\n";

    static constexpr const char* kHostPolicyBad =
        "options gen2\n"
        "options no_unsafe = false\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {}\n";

    static constexpr const char* kHostBindBad =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(x : int) {}\n";

    // Build oversized source (> 1 MiB) once for Shipping input-validation checks.
    constexpr size_t kOversizeBytes = 1024u * 1024u + 1u;
    Array<char> hugeSource(alloc);
    CHECK(hugeSource.Reserve(kOversizeBytes));
    for (size_t i = 0u; i < kOversizeBytes; ++i) {
        if (!hugeSource.TryPushBack(' ')) {
            return false;
        }
    }
    const StringView hugeView(hugeSource.Data(), hugeSource.Size());

    // Uninitialized host & invalid allocator fail closed in Shipping with zero lease leaks.
    DasScriptHost2D host;
    StructuredScriptDiagnostic sd{};
    ScriptFieldKV scratch[kMaxScriptFields]{};
    uint32_t scratchCount = 99u;
    CHECK(!QueryHostDiagnostic(host, sd));
    CHECK(host.ExportState(Span<ScriptFieldKV>(scratch, kMaxScriptFields), scratchCount).Code() ==
          ErrorCode::InvalidState);
    CHECK(scratchCount == 0u);
    CHECK(host.Reset().Code() == ErrorCode::InvalidState);
    CHECK(host.Initialize(AllocatorContext{}).Code() == ErrorCode::InvalidArgument);
    CHECK(DasRuntimeLease::ActiveLeaseCount() == 0u);

    CHECK(host.Initialize(alloc).IsOk());
    const uint64_t hostEpoch1 = DasRuntimeLease::CurrentEpoch();
    CHECK(hostEpoch1 > 0u && DasRuntimeLease::ActiveLeaseCount() == 1u);

    const uint32_t kRw = ScriptFieldReadable | ScriptFieldWritable | ScriptFieldSave | ScriptFieldObserve;
    ScriptFieldSchemaDesc s1{};
    s1.typeGuid = 0x5110u;
    s1.fieldCount = 1u;
    s1.fields[0] = ScriptFieldDesc{7u, 0x101u, 10, kRw};
    CHECK(host.BindFieldSchema(s1).IsOk());
    CHECK(host.LoadSource(StringView("ship_v1.das"), StringView(kHostV1)).IsOk());

    ScriptTickInput in{};
    ScriptTickOutput out{};
    in.simTick = 1u;
    CHECK(host.Step(in, out).IsOk() && out.scoreDelta == 5);

    // Syntax, policy, binding, and input/oversize errors yield structured diagnostics in Shipping with lkg_gen=1.
    CHECK(host.TryReload(StringView("ship_bad.das"), StringView("options gen2\ndef bad(\n")).IsErr());
    CHECK(QueryHostDiagnostic(host, sd));
    CHECK(sd.category == DiagnosticCategory::Syntax && sd.line == 2u && sd.lastKnownGoodGeneration == 1u);
    char formatted[256]{};
    const size_t flen = FormatStructuredDiagnostic(sd, formatted, sizeof(formatted));
    CHECK(flen > 0u && strstr(formatted, "[Syntax]") != nullptr && strstr(formatted, "(lkg_gen=1)") != nullptr);

    CHECK(host.TryReload(StringView("ship_pol.das"), StringView(kHostPolicyBad)).Code() == ErrorCode::CompileFailed);
    CHECK(QueryHostDiagnostic(host, sd) && sd.category == DiagnosticCategory::Policy &&
          sd.lastKnownGoodGeneration == 1u);

    CHECK(host.TryReload(StringView("ship_bind.das"), StringView(kHostBindBad)).Code() ==
          ErrorCode::IncompatibleContent);
    CHECK(QueryHostDiagnostic(host, sd) && sd.category == DiagnosticCategory::Binding &&
          sd.lastKnownGoodGeneration == 1u);

    CHECK(host.TryReload(StringView(""), StringView(kHostV1)).Code() == ErrorCode::InvalidArgument);
    CHECK(QueryHostDiagnostic(host, sd) && sd.category == DiagnosticCategory::InputValidation &&
          sd.lastKnownGoodGeneration == 1u);
    CHECK(host.TryReload(StringView("ship_huge.das"), hugeView).Code() == ErrorCode::InvalidArgument);
    CHECK(QueryHostDiagnostic(host, sd) && sd.category == DiagnosticCategory::InputValidation &&
          sd.lastKnownGoodGeneration == 1u);

    // Runtime panic in Shipping preserves state and recovers cleanly on next step.
    in.primaryPressed = true;
    CHECK(host.Step(in, out).Code() == ErrorCode::InvalidState);
    CHECK(QueryHostDiagnostic(host, sd) && sd.category == DiagnosticCategory::RuntimeException && sd.line == 5u &&
          sd.lastKnownGoodGeneration == 1u && strstr(sd.message, "ship_panic_line_5") != nullptr);
    in.primaryPressed = false;

    // Incompatible schema evolutions (type mismatch, permission downgrade, untombstoned drop) rejected in Shipping.
    ScriptFieldSchemaDesc badType = s1;
    badType.fields[0].exactTypeGuid = 0x102u;
    CHECK(host.PrepareReloadWithSchema(StringView("ship_badtype.das"), StringView(kHostV2), badType).Code() ==
          ErrorCode::IncompatibleContent);
    ScriptFieldSchemaDesc badPerm = s1;
    badPerm.fields[0].flags &= ~ScriptFieldWritable;
    CHECK(host.PrepareReloadWithSchema(StringView("ship_badperm.das"), StringView(kHostV2), badPerm).Code() ==
          ErrorCode::IncompatibleContent);
    ScriptFieldSchemaDesc badDrop = s1;
    badDrop.fieldCount = 0u;
    CHECK(host.PrepareReloadWithSchema(StringView("ship_baddrop.das"), StringView(kHostV2), badDrop).Code() ==
          ErrorCode::IncompatibleContent);
    CHECK(!host.HasPreparedReload() && host.ProgramGeneration() == 1u);

    // Prepare -> Cancel -> Re-prepare -> Commit compatible reload preserving field 7 (15) and adding field 10 (20).
    ScriptFieldSchemaDesc s2 = s1;
    s2.fieldCount = 2u;
    s2.fields[1] = ScriptFieldDesc{10u, 0x101u, 20, kRw};
    CHECK(host.PrepareReloadWithSchema(StringView("ship_v2.das"), StringView(kHostV2), s2).IsOk());
    CHECK(host.HasPreparedReload() && host.PreparedVersion() == 2u);
    host.CancelPreparedReload();
    CHECK(!host.HasPreparedReload() && host.ProgramGeneration() == 1u);

    CHECK(host.PrepareReloadWithSchema(StringView("ship_v2.das"), StringView(kHostV2), s2).IsOk());
    CHECK(host.CommitPreparedReload().IsOk() && host.ProgramGeneration() == 2u);
    CHECK(host.IsProgramGenerationCurrent(2u) && !host.IsProgramGenerationCurrent(1u));
    CHECK(host.ValidateTicketProgramGeneration(0u).Code() == ErrorCode::InvalidHandle);
    CHECK(host.ValidateTicketProgramGeneration(1u).Code() == ErrorCode::VersionMismatch);
    CHECK(host.ValidateTicketProgramGeneration(2u).IsOk());
    CHECK(host.VerifyPresentationProtocolDigest(StringView("wrong")).Code() == ErrorCode::IncompatibleContent);
    CHECK(host.VerifyPresentationProtocolDigest(host.PresentationProtocolDigest()).IsOk());

    in.simTick = 2u;
    CHECK(host.Step(in, out).IsOk());
    ScriptFieldKV exported[kMaxScriptFields]{};
    uint32_t count = 0u;
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk() && count == 2u);
    CHECK(exported[0].fieldId == 7u && exported[0].value == 35);
    host.Shutdown();
    CHECK(DasRuntimeLease::ActiveLeaseCount() == 0u && DasRuntimeLease::CurrentEpoch() == 0u);
    CHECK(!DasRuntimeLifecycle::ReleaseEpoch(hostEpoch1));

    // Re-initialize after full Shutdown advances lease epoch monotonically in Shipping.
    CHECK(host.Initialize(alloc).IsOk());
    const uint64_t hostEpoch2 = DasRuntimeLease::CurrentEpoch();
    CHECK(hostEpoch2 > hostEpoch1 && DasRuntimeLease::ActiveLeaseCount() == 1u);
    host.Shutdown();
    CHECK(DasRuntimeLease::ActiveLeaseCount() == 0u);

    // ReloadSession Shipping check including C19 alias rename hot-reload, additive hydration, and rejection guards.
    static constexpr const char* kSessV1 =
        "options gen2\n"
        "require nova_reload\n"
        "[export]\n"
        "def describe(var layout : ReloadLayout) {\n"
        "    let rw = RELOAD_FLAG_READABLE | RELOAD_FLAG_WRITABLE | RELOAD_FLAG_SAVE | RELOAD_FLAG_OBSERVE\n"
        "    define_int_named(layout, 7ul, 257ul, \"hp\", 4l, rw)\n"
        "}\n"
        "[export]\n"
        "def click(var draft : ReloadState; delta : int) : int {\n"
        "    let v = read_int_by_name(draft, \"hp\") + int64(delta)\n"
        "    write_int_by_name(draft, \"hp\", v)\n"
        "    return int(v)\n"
        "}\n";

    static constexpr const char* kSessV2 =
        "options gen2\n"
        "require nova_reload\n"
        "[export]\n"
        "def describe(var layout : ReloadLayout) {\n"
        "    let rw = RELOAD_FLAG_READABLE | RELOAD_FLAG_WRITABLE | RELOAD_FLAG_SAVE | RELOAD_FLAG_OBSERVE\n"
        "    let ro = RELOAD_FLAG_READABLE | RELOAD_FLAG_OBSERVE\n"
        "    define_int_named(layout, 7ul, 257ul, \"health\", 4l, rw)\n"
        "    define_field_alias(layout, 7ul, \"hp\")\n"
        "    define_int_named(layout, 8ul, 257ul, \"shield\", 15l, ro)\n"
        "}\n"
        "[export]\n"
        "def click(var draft : ReloadState; delta : int) : int {\n"
        "    if (delta == -1) { write_int_by_name(draft, \"shield\", 99l); return 0 }\n"
        "    if (delta == -2) { panic(\"ship_sess_panic\") }\n"
        "    let v = read_int_by_name(draft, \"health\") + read_int_by_name(draft, \"shield\") + int64(delta)\n"
        "    write_int_by_name(draft, \"health\", v)\n"
        "    return int(v)\n"
        "}\n";

    static constexpr const char* kSessRenameNoAlias =
        "options gen2\n"
        "require nova_reload\n"
        "[export]\n"
        "def describe(var layout : ReloadLayout) {\n"
        "    let rw = RELOAD_FLAG_READABLE | RELOAD_FLAG_WRITABLE | RELOAD_FLAG_SAVE | RELOAD_FLAG_OBSERVE\n"
        "    let ro = RELOAD_FLAG_READABLE | RELOAD_FLAG_OBSERVE\n"
        "    define_int_named(layout, 7ul, 257ul, \"vitality\", 4l, rw)\n"
        "    define_int_named(layout, 8ul, 257ul, \"shield\", 15l, ro)\n"
        "}\n"
        "[export]\n"
        "def click(var draft : ReloadState; delta : int) : int { return delta }\n";

    {
        ReloadSession session(alloc);
        ReloadDiagnostic rdiag{};
        const DaScriptSource src[] = {
            {11u, 1011u, "res://ship_sess.das", kSessV1, nullptr, CompatibilityPolicy::StrictAliasRequired}};
        DaScriptReloadFactory fac(alloc, session, {src, 1});
        CHECK(fac.Register(11u, rdiag).IsOk());
        CHECK(DasRuntimeLease::CurrentEpoch() > hostEpoch2);
        auto inst = session.CreateInstance(11u, &rdiag);
        CHECK(inst.IsOk());
        auto res = session.Call(inst.Value(), kDaScriptClick, 6, &rdiag);
        CHECK(res.IsOk() && res.Value() == 10);

        const ProgramId pid = 11u;
        const DaScriptSource srcV2[] = {
            {11u, 1011u, "res://ship_sess_v2.das", kSessV2, nullptr, CompatibilityPolicy::StrictAliasRequired}};
        DaScriptReloadFactory facV2(alloc, session, {srcV2, 1});
        CHECK(session.PreparePrograms({&pid, 1}, facV2.Factory(), &rdiag).IsOk());
        CHECK(facV2.LastEvolutionSummary().isCompatible && facV2.LastEvolutionSummary().renamedWithAliasCount == 1u);
        DaScriptEvolutionSummary evSummary{};
        CHECK(QueryLastReloadEvolutionSummary(session, evSummary) && evSummary.isCompatible &&
              evSummary.renamedWithAliasCount == 1u && evSummary.addedFieldCount == 1u);
        CHECK(session.CommitPrepared(1u, &rdiag).IsOk());

        // C19 name/alias resolution and PropertyBag export still work in Shipping.
        uint64_t fid = 0u;
        bool viaAlias = false;
        CHECK(ResolveActiveFieldByNameOrAlias(session, pid, StringView("health"), fid, &viaAlias) &&
              fid == 7u && !viaAlias);
        CHECK(ResolveActiveFieldByNameOrAlias(session, pid, StringView("hp"), fid, &viaAlias) &&
              fid == 7u && viaAlias);
        CHECK(ResolveActiveFieldByNameOrAlias(session, pid, StringView("shield"), fid, &viaAlias) &&
              fid == 8u && !viaAlias);
        CHECK(!ResolveActiveFieldByNameOrAlias(session, pid, StringView("nonexistent"), fid, &viaAlias));

        auto resV2 = session.Call(inst.Value(), kDaScriptClick, 2, &rdiag);
        CHECK(resV2.IsOk() && resV2.Value() == 27); // preserved 10 + hydrated shield 15 + delta 2

        PropertyBag bag(alloc);
        CHECK(ExportInstanceToPropertyBag(session, inst.Value(), pid, bag).IsOk() && bag.Count() == 2u);

        // Shipping rejects oversized source, unaliased rename, RO write, and runtime panic without corrupting V2.
        const DaScriptSource srcHuge[] = {{11u, 1011u, "res://ship_huge.das", hugeView, nullptr}};
        DaScriptReloadFactory facHuge(alloc, session, {srcHuge, 1});
        CHECK(session.PreparePrograms({&pid, 1}, facHuge.Factory(), &rdiag).Code() == ErrorCode::InvalidArgument);
        CHECK(QueryReloadSessionDiagnostic(session, sd) && sd.category == DiagnosticCategory::InputValidation &&
              sd.lastKnownGoodGeneration == 2u);

        const DaScriptSource srcNoAlias[] = {
            {11u, 1011u, "res://ship_noalias.das", kSessRenameNoAlias, nullptr,
             CompatibilityPolicy::StrictAliasRequired}};
        DaScriptReloadFactory facNoAlias(alloc, session, {srcNoAlias, 1});
        CHECK(session.PreparePrograms({&pid, 1}, facNoAlias.Factory(), &rdiag).Code() ==
              ErrorCode::IncompatibleContent);
        CHECK(QueryReloadSessionDiagnostic(session, sd) && sd.category == DiagnosticCategory::Migration &&
              sd.fieldId == 7u && sd.lastKnownGoodGeneration == 2u);

        CHECK(session.Call(inst.Value(), kDaScriptClick, -1, &rdiag).Code() == ErrorCode::IncompatibleContent);
        CHECK(QueryReloadSessionDiagnostic(session, sd) && sd.category == DiagnosticCategory::RuntimeContract &&
              sd.fieldId == 8u);
        CHECK(session.Call(inst.Value(), kDaScriptClick, -2, &rdiag).Code() == ErrorCode::InvalidState);
        CHECK(QueryReloadSessionDiagnostic(session, sd) && sd.category == DiagnosticCategory::RuntimeException &&
              strstr(sd.message, "ship_sess_panic") != nullptr);
    }

    // Shipping header-only checks for StructuredScriptDiagnostic sanitization and nano_contract_bridge.hpp guards.
    {
        StructuredScriptDiagnostic raw{};
        raw.code = ErrorCode::CompileFailed;
        raw.category = DiagnosticCategory::Syntax;
        raw.line = UINT32_MAX;
        raw.column = 12u;
        nova::dascript::detail::CopyUtf8Bounded(raw.sourceFile, sizeof(raw.sourceFile), "res://ship.das");
        nova::dascript::detail::CopyUtf8Bounded(raw.message, sizeof(raw.message), "a\nb");
        char outBuf[64]{};
        const size_t n = FormatStructuredDiagnostic(raw, outBuf, sizeof(outBuf));
        CHECK(n > 0u && strstr(outBuf, "4294967295") == nullptr && strchr(outBuf, '\n') == nullptr);
        CHECK(FormatStructuredDiagnostic(raw, nullptr, 16u) == 0u);

        using namespace nova::c20_nano;
        size_t bytes = 0u;
        CHECK(TryCheckedFieldPayloadBytes(16u, bytes) && bytes == 256u);
        CHECK(!TryCheckedFieldPayloadBytes(17u, bytes) && bytes == 0u);
        CHECK(SanitizeNanoSpeedMultiplier(NAN) == kNanoDefaultSpeedMultiplier);
        CHECK(SanitizeNanoSpeedMultiplier(INFINITY) == kNanoDefaultSpeedMultiplier);
        CHECK(!NanoVersionToken{1u}.MatchesActive(0u) && NanoVersionToken{1u}.MatchesActive(1u));
    }

    CHECK(DasRuntimeLease::ActiveLeaseCount() == 0u && !DasRuntimeLease::IsManagedActive() &&
          DasRuntimeLease::CurrentEpoch() == 0u);

    printf("PASS SHIPPING-EXCLUSION dev_inspect=0 host_v2=35 sess_v1=10 sess_v2_alias=27\n");
    return true;
}

} // namespace

int main() {
    HeapAllocator heap;
    const bool ok = RunShippingChecks(heap.Context());
    const bool clean = heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u &&
                       heap.InvalidDeallocationCount() == 0u && heap.CrossContextDeallocationCount() == 0u;
    printf("shipping_checks=%u active=%llu bytes=%llu clean=%d\n", g_checks,
           static_cast<unsigned long long>(heap.ActiveCount()),
           static_cast<unsigned long long>(heap.ActiveBytes()), clean ? 1 : 0);
    return (ok && clean) ? 0 : 1;
}
