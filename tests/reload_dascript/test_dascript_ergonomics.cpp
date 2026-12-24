// C20/C21 daScript diagnostics, state-preserving hot-reload, rollback, and dev watch/inspect regression tests.
// Pure Foundation consumer: zero daScript headers, zero STL, zero exceptions (ADR-0012).

#include "dascript_diagnostics.hpp"
#include "dascript_reload.hpp"
#include "dascript_runtime_lease.hpp"
#include "nano_contract_bridge.hpp"
#include "script_host_2d.hpp"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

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

static_assert(NOVA_DASCRIPT_DEV_INSPECT == 1, "Dev ergonomics test must build with NOVA_DASCRIPT_DEV_INSPECT=1");

bool FindField(const ScriptFieldKV* fields, uint32_t count, uint64_t id, int64_t& outVal) noexcept {
    for (uint32_t i = 0u; i < count; ++i) {
        if (fields[i].fieldId == id) {
            outVal = fields[i].value;
            return true;
        }
    }
    return false;
}

const DevBoundFieldInfo* FindDevField(const DevScriptInspectSnapshot& snap, uint64_t id) noexcept {
    for (uint32_t i = 0u; i < snap.boundFieldCount; ++i) {
        if (snap.boundFields[i].stableFieldId == id) {
            return &snap.boundFields[i];
        }
    }
    return nullptr;
}

struct FakeClock {
    uint64_t nowNs = 1000000u;
    uint64_t stepNs = 50000u;
};

uint64_t SampleFakeClock(void* userData) noexcept {
    auto* clk = static_cast<FakeClock*>(userData);
    const uint64_t t = clk->nowNs;
    clk->nowNs += clk->stepNs;
    return t;
}

struct WatchRecorder {
    DevWatchEvent events[32]{};
    uint32_t count = 0u;
};

void RecordWatchEvent(void* userData, const DevWatchEvent& ev) noexcept {
    auto* rec = static_cast<WatchRecorder*>(userData);
    if (rec->count < 32u) {
        rec->events[rec->count++] = ev;
    }
}

bool TestHost2DStructuredDiagnostics(AllocatorContext alloc) noexcept {
    static constexpr const char* kGoodV1 =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    if (primary_pressed(ctx)) {\n"
        "        panic(\"boom_line_6\")\n"
        "    }\n"
        "    add_score(ctx, 10)\n"
        "}\n";

    static constexpr const char* kSyntaxBad =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    let x = 1 +\n"
        "}\n";

    static constexpr const char* kCompileTypeBad =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    let bad : int = \"not_an_int\"\n"
        "    add_score(ctx, bad)\n"
        "}\n";

    static constexpr const char* kPolicyBad =
        "options gen2\n"
        "options no_unsafe = false\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {}\n";

    static constexpr const char* kBindingBad =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(x : int) {}\n";

    DasScriptHost2D host;
    StructuredScriptDiagnostic sd{};
    CHECK(!QueryHostDiagnostic(host, sd));

    CHECK(host.Initialize(alloc).IsOk());
    CHECK(host.LoadSource(StringView("diag_v1.das"), StringView(kGoodV1)).IsOk());
    CHECK(host.ProgramGeneration() == 1u);
    CHECK(QueryHostDiagnostic(host, sd) && sd.IsOk() && sd.lastKnownGoodGeneration == 1u);
    CHECK(strcmp(sd.sourceFile, "res://diag_v1.das") == 0);

    // 1. Syntax error points to exact sourceFile, line 5, column > 0, Syntax category, and lkg_gen=1.
    CHECK(host.TryReload(StringView("diag_syntax.das"), StringView(kSyntaxBad)).IsErr());
    CHECK(QueryHostDiagnostic(host, sd));
    CHECK(!sd.IsOk() && sd.category == DiagnosticCategory::Syntax);
    CHECK(strcmp(sd.sourceFile, "res://diag_syntax.das") == 0);
    CHECK(sd.line == 5u && sd.column > 0u);
    CHECK(sd.lastKnownGoodGeneration == 1u && sd.attemptedGeneration == 2u);
    CHECK(sd.message[0] != '\0');
    char formatted[512]{};
    const size_t flen = FormatStructuredDiagnostic(sd, formatted, sizeof(formatted));
    CHECK(flen > 0u && strstr(formatted, "res://diag_syntax.das:5:") != nullptr);
    CHECK(strstr(formatted, "[Syntax]") != nullptr && strstr(formatted, "(lkg_gen=1)") != nullptr);

    // 2. Semantic compile error points to line 5 with Compile category and lkg_gen=1.
    CHECK(host.TryReload(StringView("diag_compile.das"), StringView(kCompileTypeBad)).IsErr());
    CHECK(QueryHostDiagnostic(host, sd));
    CHECK(!sd.IsOk() && sd.category == DiagnosticCategory::Compile);
    CHECK(strcmp(sd.sourceFile, "res://diag_compile.das") == 0);
    CHECK(sd.line == 5u && sd.column > 0u);
    CHECK(sd.lastKnownGoodGeneration == 1u && sd.attemptedGeneration == 2u);

    // 3. Policy override error classifies as Policy with lkg_gen=1.
    CHECK(host.TryReload(StringView("diag_policy.das"), StringView(kPolicyBad)).Code() == ErrorCode::CompileFailed);
    CHECK(QueryHostDiagnostic(host, sd));
    CHECK(sd.category == DiagnosticCategory::Policy && sd.lastKnownGoodGeneration == 1u);
    CHECK(strcmp(sd.sourceFile, "res://diag_policy.das") == 0);

    // 4. Entry binding signature error classifies as Binding with lkg_gen=1.
    CHECK(host.TryReload(StringView("diag_bind.das"), StringView(kBindingBad)).Code() == ErrorCode::IncompatibleContent);
    CHECK(QueryHostDiagnostic(host, sd));
    CHECK(sd.category == DiagnosticCategory::Binding && sd.lastKnownGoodGeneration == 1u);

    // 5. Runtime panic points to exact line 6, column > 0, RuntimeException, and keeps V1 live.
    ScriptTickInput in{};
    ScriptTickOutput out{};
    in.simTick = 1u;
    in.primaryPressed = true;
    CHECK(host.Step(in, out).Code() == ErrorCode::InvalidState);
    CHECK(strstr(host.LastDiagnostic().Data(), "res://diag_v1.das:6:") != nullptr);
    CHECK(strstr(host.LastDiagnostic().Data(), "boom_line_6") != nullptr);
    CHECK(QueryHostDiagnostic(host, sd));
    CHECK(sd.category == DiagnosticCategory::RuntimeException);
    CHECK(strcmp(sd.sourceFile, "res://diag_v1.das") == 0);
    CHECK(sd.line == 6u && sd.column > 0u);
    CHECK(sd.lastKnownGoodGeneration == 1u && sd.attemptedGeneration == 1u);
    CHECK(strstr(sd.message, "boom_line_6") != nullptr);

    // Next normal step recovers cleanly.
    in.simTick = 2u;
    in.primaryPressed = false;
    CHECK(host.Step(in, out).IsOk() && out.scoreDelta == 10);
    CHECK(QueryHostDiagnostic(host, sd) && sd.IsOk() && sd.lastKnownGoodGeneration == 1u);

    host.Shutdown();
    printf("PASS ERG-DIAG syntax_line=5 compile_line=5 policy=1 binding=1 runtime_panic_line=6 lkg_gen=1\n");
    return true;
}

bool TestHost2DStatePreservingAndRollback(AllocatorContext alloc) noexcept {
    static constexpr const char* kV1 =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    let s = get_field(ctx, 7l, 0l) + 10l\n"
        "    set_field(ctx, 7l, s)\n"
        "    add_score(ctx, 10)\n"
        "}\n";

    static constexpr const char* kV2 =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    let total = get_field(ctx, 7l, 0l) + get_field(ctx, 8l, 0l) + get_field(ctx, 10l, 0l) + get_field(ctx, 11l, 0l)\n"
        "    set_field(ctx, 7l, total)\n"
        "    add_score(ctx, int(total))\n"
        "}\n";

    static constexpr const char* kV3 =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    let total = get_field(ctx, 7l, 0l) + get_field(ctx, 10l, 0l)\n"
        "    set_field(ctx, 7l, total)\n"
        "    add_score(ctx, int(total))\n"
        "}\n";

    DasScriptHost2D host;
    CHECK(host.Initialize(alloc).IsOk());

    const uint32_t kRwSaveObs = ScriptFieldReadable | ScriptFieldWritable | ScriptFieldSave | ScriptFieldObserve;
    ScriptFieldSchemaDesc schemaV1{};
    schemaV1.typeGuid = 0xC201u;
    schemaV1.fieldCount = 2u;
    schemaV1.fields[0] = ScriptFieldDesc{7u, 0x101u, 10, kRwSaveObs};
    schemaV1.fields[1] = ScriptFieldDesc{8u, 0x101u, 5, kRwSaveObs};
    schemaV1.tombstoneCount = 1u;
    schemaV1.tombstoneFieldIds[0] = 99u;
    CHECK(host.BindFieldSchema(schemaV1).IsOk());
    CHECK(host.LoadSource(StringView("state_v1.das"), StringView(kV1)).IsOk());

    ScriptTickInput in{};
    ScriptTickOutput out{};
    in.simTick = 1u;
    CHECK(host.Step(in, out).IsOk()); // field 7: 10 + 10 = 20
    in.simTick = 2u;
    CHECK(host.Step(in, out).IsOk()); // field 7: 20 + 10 = 30; field 8 untouched (implicit 5)

    // Schema V2: keeps 7, keeps 8 (even with new schema default 999, pre-reload value 5 MUST be preserved!),
    // adds new writable field 10 (default 42) and read-only field 11 (default 7).
    ScriptFieldSchemaDesc schemaV2 = schemaV1;
    schemaV2.fields[1].defaultValue = 999;
    schemaV2.fieldCount = 4u;
    schemaV2.fields[2] = ScriptFieldDesc{10u, 0x101u, 42, kRwSaveObs};
    schemaV2.fields[3] = ScriptFieldDesc{11u, 0x101u, 7, ScriptFieldReadable | ScriptFieldObserve};
    CHECK(host.PrepareReloadWithSchema(StringView("state_v2.das"), StringView(kV2), schemaV2).IsOk());
    CHECK(host.CommitPreparedReload().IsOk());
    CHECK(host.CurrentVersion() == 2u && host.ProgramGeneration() == 2u);

    ScriptFieldKV exported[kMaxScriptFields]{};
    uint32_t count = 0u;
    int64_t val = 0;
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 3u);
    CHECK(FindField(exported, count, 7u, val) && val == 30);
    CHECK(FindField(exported, count, 8u, val) && val == 5);
    CHECK(FindField(exported, count, 10u, val) && val == 42);

    in.simTick = 3u;
    CHECK(host.Step(in, out).IsOk() && out.scoreDelta == 84); // 30 + 5 + 42 + 7 = 84
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(FindField(exported, count, 7u, val) && val == 84);

    // Reject ALL incompatible schema evolutions and verify zero corruption of V2!
    StructuredScriptDiagnostic sd{};

    // (a) Type change on field 7
    ScriptFieldSchemaDesc badType = schemaV2;
    badType.fields[0].exactTypeGuid = 0x102u;
    CHECK(host.PrepareReloadWithSchema(StringView("bad_type.das"), StringView(kV2), badType).Code() ==
          ErrorCode::IncompatibleContent);
    CHECK(QueryHostDiagnostic(host, sd) && sd.category == DiagnosticCategory::Migration && sd.fieldId == 7u &&
          sd.lastKnownGoodGeneration == 2u);

    // (b) Permission downgrades: drop Readable, Writable, Save, Observe
    const uint32_t dropFlags[4] = {ScriptFieldReadable, ScriptFieldWritable, ScriptFieldSave, ScriptFieldObserve};
    for (uint32_t i = 0u; i < 4u; ++i) {
        ScriptFieldSchemaDesc badPerm = schemaV2;
        badPerm.fields[0].flags &= ~dropFlags[i];
        CHECK(host.PrepareReloadWithSchema(StringView("bad_perm.das"), StringView(kV2), badPerm).Code() ==
              ErrorCode::IncompatibleContent);
        CHECK(QueryHostDiagnostic(host, sd) && sd.category == DiagnosticCategory::Migration && sd.fieldId == 7u &&
              sd.lastKnownGoodGeneration == 2u);
    }

    // (c) Remove published field 8 WITHOUT adding tombstone -> rejected!
    ScriptFieldSchemaDesc badDropField = schemaV2;
    badDropField.fields[1] = schemaV2.fields[2];
    badDropField.fields[2] = schemaV2.fields[3];
    badDropField.fieldCount = 3u;
    CHECK(host.PrepareReloadWithSchema(StringView("bad_drop.das"), StringView(kV3), badDropField).Code() ==
          ErrorCode::IncompatibleContent);
    CHECK(QueryHostDiagnostic(host, sd) && sd.category == DiagnosticCategory::Migration && sd.fieldId == 8u &&
          sd.lastKnownGoodGeneration == 2u);

    // Verify V2 is completely intact and runs cleanly after all 6 rejections!
    CHECK(!host.HasPreparedReload() && host.CurrentVersion() == 2u && host.ProgramGeneration() == 2u);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 3u && FindField(exported, count, 7u, val) && val == 84 &&
          FindField(exported, count, 8u, val) && val == 5 &&
          FindField(exported, count, 10u, val) && val == 42);
    in.simTick = 4u;
    CHECK(host.Step(in, out).IsOk() && out.scoreDelta == 138); // 84 + 5 + 42 + 7 = 138

    // (d) Proper tombstoned retirement of field 8 -> succeeds cleanly, drops field 8, preserves 7 & 10!
    ScriptFieldSchemaDesc schemaV3 = badDropField;
    schemaV3.tombstoneFieldIds[schemaV3.tombstoneCount++] = 8u;
    CHECK(host.PrepareReloadWithSchema(StringView("state_v3.das"), StringView(kV3), schemaV3).IsOk());
    CHECK(host.CommitPreparedReload().IsOk() && host.CurrentVersion() == 3u && host.ProgramGeneration() == 3u);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 2u && FindField(exported, count, 7u, val) && val == 138 &&
          FindField(exported, count, 10u, val) && val == 42);
    in.simTick = 5u;
    CHECK(host.Step(in, out).IsOk() && out.scoreDelta == 180); // 138 + 42

    host.Shutdown();
    printf("PASS ERG-MIGRATE preserved=30,5 added_default=42,7 perms_rejected=4 untombstoned_drop_rejected=1 v3=180\n");
    return true;
}

bool TestHost2DDevWatchAndInspect(AllocatorContext alloc) noexcept {
    static constexpr const char* kWatchV1 =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    if (secondary_pressed(ctx)) { panic(\"watch_boom\") }\n"
        "    set_field(ctx, 7l, get_field(ctx, 7l, 0l) + 1l)\n"
        "}\n";

    static constexpr const char* kWatchV2 =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    set_field(ctx, 7l, get_field(ctx, 7l, 0l) + get_field(ctx, 10l, 0l))\n"
        "}\n";

    DasScriptHost2D host;
    CHECK(host.Initialize(alloc).IsOk());

    FakeClock clock{1000000u, 25000u};
    WatchRecorder watch{};
    CHECK(SetHostDevClock(host, SampleFakeClock, &clock));
    CHECK(RegisterHostDevWatch(host, RecordWatchEvent, &watch));

    const uint32_t kRw = ScriptFieldReadable | ScriptFieldWritable | ScriptFieldSave | ScriptFieldObserve;
    ScriptFieldSchemaDesc s1{};
    s1.typeGuid = 0xD001u;
    s1.fieldCount = 1u;
    s1.fields[0] = ScriptFieldDesc{7u, 0x101u, 10, kRw};
    CHECK(host.BindFieldSchema(s1).IsOk());
    CHECK(host.LoadSource(StringView("watch_v1.das"), StringView(kWatchV1)).IsOk());

    ScriptTickInput in{};
    ScriptTickOutput out{};
    in.simTick = 1u;
    CHECK(host.Step(in, out).IsOk()); // field 7 = 11
    in.simTick = 2u;
    in.secondaryPressed = true;
    CHECK(host.Step(in, out).Code() == ErrorCode::InvalidState); // runtime error #1
    in.secondaryPressed = false;

    // Prepare + Cancel
    ScriptFieldSchemaDesc s2 = s1;
    s2.fieldCount = 2u;
    s2.fields[1] = ScriptFieldDesc{10u, 0x101u, 50, kRw};
    CHECK(host.PrepareReloadWithSchema(StringView("watch_v2.das"), StringView(kWatchV2), s2).IsOk());
    host.CancelPreparedReload();

    // Failed reload (syntax error #2)
    CHECK(host.TryReload(StringView("watch_bad.das"), StringView("options gen2\ndef broken(")).IsErr());

    // Valid reload + Commit + Step on V2
    CHECK(host.PrepareReloadWithSchema(StringView("watch_v2.das"), StringView(kWatchV2), s2).IsOk());
    CHECK(host.CommitPreparedReload().IsOk());
    in.simTick = 3u;
    CHECK(host.Step(in, out).IsOk()); // field 7 = 11 + 50 = 61

    DevScriptInspectSnapshot snap{};
    CHECK(InspectHostDevSnapshot(host, snap));
    CHECK(snap.currentVersion == 2u && snap.activeGeneration == 2u && snap.boundTypeGuid == 0xD001u);
    CHECK(strcmp(snap.activeSourceFile, "res://watch_v2.das") == 0);
    CHECK(snap.lastReloadDurationNs == 50000u && snap.lastReloadGeneration == 2u);
    CHECK(snap.reloadSuccessCount == 1u && snap.reloadFailureCount == 1u);
    CHECK(snap.lastPreservedFieldCount == 1u && snap.lastAddedFieldCount == 1u && snap.lastDroppedFieldCount == 0u);
    CHECK(snap.stepCount == 3u && snap.lastStepDurationNs == 25000u && snap.maxStepDurationNs == 25000u &&
          snap.totalStepDurationNs == 75000u);
    CHECK(snap.errorHistoryCount == 2u && snap.totalErrorCount == 2u);
    CHECK(snap.boundFieldCount == 2u);

    const DevBoundFieldInfo* f7 = FindDevField(snap, 7u);
    const DevBoundFieldInfo* f10 = FindDevField(snap, 10u);
    CHECK(f7 != nullptr && f7->hasLiveValue && f7->intValue == 61 && f7->defaultIntValue == 10 && !f7->readOnly);
    CHECK(f10 != nullptr && f10->hasLiveValue && f10->intValue == 50 && f10->defaultIntValue == 50 && !f10->readOnly);

    StructuredScriptDiagnostic hist[kMaxDevErrorHistory]{};
    uint32_t histCount = 0u;
    CHECK(QueryHostDevErrorHistory(host, Span<StructuredScriptDiagnostic>(hist, kMaxDevErrorHistory), histCount));
    CHECK(histCount == 2u);
    CHECK(hist[0].category == DiagnosticCategory::RuntimeException && hist[0].line == 5u);
    CHECK(hist[1].category == DiagnosticCategory::Syntax && hist[1].lastKnownGoodGeneration == 1u);

    ResetHostDevErrorHistory(host);
    CHECK(QueryHostDevErrorHistory(host, Span<StructuredScriptDiagnostic>(hist, kMaxDevErrorHistory), histCount));
    CHECK(histCount == 0u);

    // Verify full watch event sequence.
    CHECK(watch.count == 9u);
    CHECK(watch.events[0].kind == DevWatchEventKind::Load);
    CHECK(watch.events[1].kind == DevWatchEventKind::StepCompleted);
    CHECK(watch.events[2].kind == DevWatchEventKind::RuntimeError);
    CHECK(watch.events[3].kind == DevWatchEventKind::ReloadPrepared);
    CHECK(watch.events[4].kind == DevWatchEventKind::ReloadCanceled);
    CHECK(watch.events[5].kind == DevWatchEventKind::ReloadRejected);
    CHECK(watch.events[6].kind == DevWatchEventKind::ReloadPrepared);
    CHECK(watch.events[7].kind == DevWatchEventKind::ReloadCommitted &&
          watch.events[7].preservedFields == 1u && watch.events[7].addedFields == 1u);
    CHECK(watch.events[8].kind == DevWatchEventKind::StepCompleted);

    UnregisterHostDevWatch(host);
    host.Shutdown();
    printf("PASS ERG-DEV-HOST fields=2 reload_ns=%llu steps=3 history=2 watch_events=%u\n",
           static_cast<unsigned long long>(snap.lastReloadDurationNs), watch.count);
    return true;
}

bool TestReloadSessionPermissionsAndDevInspect(AllocatorContext alloc) noexcept {
    static constexpr const char* kSessionV1 =
        "options gen2\n"
        "require nova_reload\n"
        "[export]\n"
        "def describe(var layout : ReloadLayout) {\n"
        "    let rw = RELOAD_FLAG_READABLE | RELOAD_FLAG_WRITABLE | RELOAD_FLAG_SAVE | RELOAD_FLAG_OBSERVE\n"
        "    let ro = RELOAD_FLAG_READABLE | RELOAD_FLAG_OBSERVE\n"
        "    define_int_with_flags(layout, 7ul, 257ul, 10l, rw)\n"
        "    define_float_with_flags(layout, 8ul, 258ul, 1.5lf, rw)\n"
        "    define_int_with_flags(layout, 9ul, 257ul, 100l, ro)\n"
        "}\n"
        "[export]\n"
        "def click(var draft : ReloadState; delta : int) : int {\n"
        "    if (delta == -1) {\n"
        "        write_int(draft, 9ul, 999l)\n"
        "        return 0\n"
        "    }\n"
        "    if (delta == -2) {\n"
        "        panic(\"reload_panic_line_18\")\n"
        "    }\n"
        "    let s = read_int(draft, 7ul) + int64(delta) * 5l\n"
        "    write_int(draft, 7ul, s)\n"
        "    write_float(draft, 8ul, read_float(draft, 8ul) + 0.5lf)\n"
        "    return int(s) + int(read_int(draft, 9ul))\n"
        "}\n";

    static constexpr const char* kSessionBadPerm =
        "options gen2\n"
        "require nova_reload\n"
        "[export]\n"
        "def describe(var layout : ReloadLayout) {\n"
        "    let ro = RELOAD_FLAG_READABLE | RELOAD_FLAG_SAVE | RELOAD_FLAG_OBSERVE\n"
        "    let rw = RELOAD_FLAG_READABLE | RELOAD_FLAG_WRITABLE | RELOAD_FLAG_SAVE | RELOAD_FLAG_OBSERVE\n"
        "    define_int_with_flags(layout, 7ul, 257ul, 10l, ro)\n"
        "    define_float_with_flags(layout, 8ul, 258ul, 1.5lf, rw)\n"
        "    define_int_with_flags(layout, 9ul, 257ul, 100l, RELOAD_FLAG_READABLE | RELOAD_FLAG_OBSERVE)\n"
        "}\n"
        "[export]\n"
        "def click(var draft : ReloadState; delta : int) : int { return delta }\n";

    static constexpr const char* kSessionSyntaxBad =
        "options gen2\n"
        "require nova_reload\n"
        "[export]\n"
        "def describe(var layout : ReloadLayout) {\n"
        "    let broken =\n"
        "}\n";

    static constexpr const char* kSessionV2 =
        "options gen2\n"
        "require nova_reload\n"
        "[export]\n"
        "def describe(var layout : ReloadLayout) {\n"
        "    let rw = RELOAD_FLAG_READABLE | RELOAD_FLAG_WRITABLE | RELOAD_FLAG_SAVE | RELOAD_FLAG_OBSERVE\n"
        "    let ro = RELOAD_FLAG_READABLE | RELOAD_FLAG_OBSERVE\n"
        "    define_int_with_flags(layout, 7ul, 257ul, 10l, rw)\n"
        "    define_float_with_flags(layout, 8ul, 258ul, 1.5lf, rw)\n"
        "    define_int_with_flags(layout, 9ul, 257ul, 100l, ro)\n"
        "    define_bool_with_flags(layout, 10ul, 259ul, true, rw)\n"
        "    define_float_with_flags(layout, 11ul, 258ul, 2.25lf, rw)\n"
        "}\n"
        "[export]\n"
        "def click(var draft : ReloadState; delta : int) : int {\n"
        "    let bonus = read_bool(draft, 10ul) ? int64(read_float(draft, 11ul) * 4.0lf) : 0l\n"
        "    let s = read_int(draft, 7ul) + bonus + int64(delta)\n"
        "    write_int(draft, 7ul, s)\n"
        "    return int(s)\n"
        "}\n";

    constexpr ProgramId kProg = 77u;
    constexpr TypeGUID kGuid = 0x7700u;

    ReloadSession session(alloc);
    FakeClock clock{2000000u, 10000u};
    WatchRecorder watch{};
    CHECK(SetReloadDevClock(session, SampleFakeClock, &clock));
    CHECK(RegisterReloadDevWatch(session, RecordWatchEvent, &watch));

    ReloadDiagnostic diag{};
    const DaScriptSource srcV1[] = {{kProg, kGuid, "res://sess_v1.das", kSessionV1, nullptr}};
    DaScriptReloadFactory fV1(alloc, session, {srcV1, 1});
    CHECK(fV1.Register(kProg, diag).IsOk());

    auto instRes = session.CreateInstance(kProg, &diag);
    CHECK(instRes.IsOk());
    const InstanceHandle inst = instRes.Value();

    // 1. Normal call mutates Int64 field 7 (10 -> 20) and Float64 field 8 (1.5 -> 2.0), reads RO field 9 (100).
    auto r1 = session.Call(inst, kDaScriptClick, 2, &diag);
    CHECK(r1.IsOk() && r1.Value() == 120);

    // 2. Runtime write to read-only field 9 is rejected cleanly with RuntimeContract and zero state mutation.
    CHECK(session.Call(inst, kDaScriptClick, -1, &diag).Code() == ErrorCode::IncompatibleContent);
    StructuredScriptDiagnostic sd{};
    CHECK(QueryReloadSessionDiagnostic(session, sd));
    CHECK(sd.category == DiagnosticCategory::RuntimeContract && sd.fieldId == 9u &&
          sd.lastKnownGoodGeneration == 1u);

    // 3. Runtime panic captures exact file, line 18, column > 0, RuntimeException, lkg_gen=1.
    CHECK(session.Call(inst, kDaScriptClick, -2, &diag).Code() == ErrorCode::InvalidState);
    CHECK(QueryReloadSessionDiagnostic(session, sd));
    CHECK(sd.category == DiagnosticCategory::RuntimeException && sd.line == 18u && sd.column > 0u &&
          strcmp(sd.sourceFile, "res://sess_v1.das") == 0 && sd.lastKnownGoodGeneration == 1u);
    CHECK(strstr(sd.message, "reload_panic_line_18") != nullptr);

    // 4. Syntax error reload captures exact file, line 5, column > 0, Syntax, lkg_gen=1, attempted=2.
    const DaScriptSource srcSyn[] = {{kProg, kGuid, "res://sess_syn.das", kSessionSyntaxBad, nullptr}};
    DaScriptReloadFactory fSyn(alloc, session, {srcSyn, 1});
    CHECK(session.PreparePrograms({&kProg, 1}, fSyn.Factory(), &diag).Code() == ErrorCode::CompileFailed);
    CHECK(fSyn.LastDiagnostic().category == DiagnosticCategory::Syntax &&
          fSyn.LastDiagnostic().line == 5u && fSyn.LastDiagnostic().column > 0u &&
          fSyn.LastDiagnostic().lastKnownGoodGeneration == 1u &&
          fSyn.LastDiagnostic().attemptedGeneration == 2u);
    CHECK(QueryReloadSessionDiagnostic(session, sd) && sd.category == DiagnosticCategory::Syntax &&
          strcmp(sd.sourceFile, "res://sess_syn.das") == 0);

    // 5. Permission downgrade (Writable dropped on field 7) is rejected at Migration and V1 stays intact!
    const DaScriptSource srcBadPerm[] = {{kProg, kGuid, "res://sess_badperm.das", kSessionBadPerm, nullptr}};
    DaScriptReloadFactory fBadPerm(alloc, session, {srcBadPerm, 1});
    CHECK(session.PreparePrograms({&kProg, 1}, fBadPerm.Factory(), &diag).Code() == ErrorCode::IncompatibleContent);
    CHECK(diag.phase == ReloadPhase::Migration && diag.fieldId == 7u && session.ProgramVersion(kProg) == 1u);

    // 6. Compatible state-preserving V2 reload adds Bool (10=true) and Float64 (11=2.25), preserves 7=20, 8=2.0, 9=100!
    const DaScriptSource srcV2[] = {{kProg, kGuid, "res://sess_v2.das", kSessionV2, nullptr}};
    DaScriptReloadFactory fV2(alloc, session, {srcV2, 1});
    CHECK(session.PreparePrograms({&kProg, 1}, fV2.Factory(), &diag).IsOk());
    CHECK(session.CommitPrepared(1u, &diag).IsOk());
    CHECK(session.ProgramVersion(kProg) == 2u);

    auto r2 = session.Call(inst, kDaScriptClick, 1, &diag);
    CHECK(r2.IsOk() && r2.Value() == 30); // 20 + int(2.25 * 4.0) + 1 = 30

    DevScriptInspectSnapshot snap{};
    CHECK(InspectReloadInstanceDevSnapshot(session, inst, kProg, snap));
    CHECK(snap.programId == kProg && snap.currentVersion == 2u && snap.activeGeneration == 2u);
    CHECK(strcmp(snap.activeSourceFile, "res://sess_v2.das") == 0);
    CHECK(snap.lastReloadDurationNs == 10000u && snap.lastReloadGeneration == 2u);
    CHECK(snap.reloadSuccessCount == 1u && snap.reloadFailureCount == 1u);
    CHECK(snap.lastPreservedFieldCount == 3u && snap.lastAddedFieldCount == 2u && snap.lastDroppedFieldCount == 0u);
    CHECK(snap.stepCount == 4u && snap.lastStepDurationNs == 10000u && snap.totalStepDurationNs == 40000u);
    CHECK(snap.boundFieldCount == 5u);

    const DevBoundFieldInfo* bf7 = FindDevField(snap, 7u);
    const DevBoundFieldInfo* bf8 = FindDevField(snap, 8u);
    const DevBoundFieldInfo* bf9 = FindDevField(snap, 9u);
    const DevBoundFieldInfo* bf10 = FindDevField(snap, 10u);
    const DevBoundFieldInfo* bf11 = FindDevField(snap, 11u);
    CHECK(bf7 != nullptr && bf7->hasLiveValue && bf7->intValue == 30 && !bf7->readOnly);
    CHECK(bf8 != nullptr && bf8->hasLiveValue && bf8->valueKind == DevFieldValueKind::Float64 &&
          bf8->floatValue > 1.99 && bf8->floatValue < 2.01);
    CHECK(bf9 != nullptr && bf9->hasLiveValue && bf9->intValue == 100 && bf9->readOnly);
    CHECK(bf10 != nullptr && bf10->hasLiveValue && bf10->valueKind == DevFieldValueKind::Bool && bf10->intValue == 1);
    CHECK(bf11 != nullptr && bf11->hasLiveValue && bf11->valueKind == DevFieldValueKind::Float64 &&
          bf11->floatValue > 2.24 && bf11->floatValue < 2.26);

    StructuredScriptDiagnostic hist[kMaxDevErrorHistory]{};
    uint32_t histCount = 0u;
    CHECK(QueryReloadDevErrorHistory(session, Span<StructuredScriptDiagnostic>(hist, kMaxDevErrorHistory), histCount));
    CHECK(histCount == 3u);
    CHECK(hist[0].category == DiagnosticCategory::RuntimeContract && hist[0].fieldId == 9u);
    CHECK(hist[1].category == DiagnosticCategory::RuntimeException && hist[1].line == 18u);
    CHECK(hist[2].category == DiagnosticCategory::Syntax && hist[2].line == 5u);

    ResetReloadDevErrorHistory(session);
    CHECK(QueryReloadDevErrorHistory(session, Span<StructuredScriptDiagnostic>(hist, kMaxDevErrorHistory), histCount));
    CHECK(histCount == 0u);
    UnregisterReloadDevWatch(session);

    printf("PASS ERG-DEV-SESSION ro_write_rejected=1 perm_downgrade_rejected=1 fields=5 v2_val=30 watch=%u\n",
           watch.count);
    return true;
}

bool TestReloadSessionC19SchemaEvolutionAndAliasMigration(AllocatorContext alloc) noexcept {
    static constexpr const char* kEvolV1 =
        "options gen2\n"
        "require nova_reload\n"
        "[export]\n"
        "def describe(var layout : ReloadLayout) {\n"
        "    let rw = RELOAD_FLAG_READABLE | RELOAD_FLAG_WRITABLE | RELOAD_FLAG_SAVE | RELOAD_FLAG_OBSERVE\n"
        "    define_int_named(layout, 7ul, 257ul, \"hp\", 100l, rw)\n"
        "    define_float_named(layout, 8ul, 258ul, \"speed\", 1.5lf, rw)\n"
        "}\n"
        "[export]\n"
        "def click(var draft : ReloadState; delta : int) : int {\n"
        "    let h = read_int_by_name(draft, \"hp\") - int64(delta)\n"
        "    write_int_by_name(draft, \"hp\", h)\n"
        "    write_float_by_name(draft, \"speed\", read_float_by_name(draft, \"speed\") + 0.75lf)\n"
        "    return int(h)\n"
        "}\n";

    static constexpr const char* kEvolV2Alias =
        "options gen2\n"
        "require nova_reload\n"
        "[export]\n"
        "def describe(var layout : ReloadLayout) {\n"
        "    let rw = RELOAD_FLAG_READABLE | RELOAD_FLAG_WRITABLE | RELOAD_FLAG_SAVE | RELOAD_FLAG_OBSERVE\n"
        "    define_int_named(layout, 7ul, 257ul, \"health\", 100l, rw)\n"
        "    define_field_alias(layout, 7ul, \"hp\")\n"
        "    define_float_named(layout, 8ul, 258ul, \"speed\", 1.5lf, rw)\n"
        "    define_int_named(layout, 9ul, 257ul, \"shield\", 25l, rw)\n"
        "}\n"
        "[export]\n"
        "def click(var draft : ReloadState; delta : int) : int {\n"
        "    let h = read_int_by_name(draft, \"health\")\n"
        "    let aliasH = read_int_by_name(draft, \"hp\")\n"
        "    if (h != aliasH) { panic(\"alias mismatch\") }\n"
        "    let nextH = h + int64(delta)\n"
        "    write_int_by_name(draft, \"health\", nextH)\n"
        "    return int(nextH + read_int_by_name(draft, \"shield\"))\n"
        "}\n";

    static constexpr const char* kEvolRenameNoAlias =
        "options gen2\n"
        "require nova_reload\n"
        "[export]\n"
        "def describe(var layout : ReloadLayout) {\n"
        "    let rw = RELOAD_FLAG_READABLE | RELOAD_FLAG_WRITABLE | RELOAD_FLAG_SAVE | RELOAD_FLAG_OBSERVE\n"
        "    define_int_named(layout, 7ul, 257ul, \"vitality\", 100l, rw)\n"
        "    define_float_named(layout, 8ul, 258ul, \"speed\", 1.5lf, rw)\n"
        "    define_int_named(layout, 9ul, 257ul, \"shield\", 25l, rw)\n"
        "}\n"
        "[export]\n"
        "def click(var draft : ReloadState; delta : int) : int { return delta }\n";

    static constexpr const char* kEvolCollideName =
        "options gen2\n"
        "require nova_reload\n"
        "[export]\n"
        "def describe(var layout : ReloadLayout) {\n"
        "    let rw = RELOAD_FLAG_READABLE | RELOAD_FLAG_WRITABLE | RELOAD_FLAG_SAVE | RELOAD_FLAG_OBSERVE\n"
        "    define_int_named(layout, 7ul, 257ul, \"health\", 100l, rw)\n"
        "    define_field_alias(layout, 7ul, \"hp\")\n"
        "    define_float_named(layout, 8ul, 258ul, \"speed\", 1.5lf, rw)\n"
        "    define_int_named(layout, 9ul, 257ul, \"shield\", 25l, rw)\n"
        "    define_field_alias(layout, 9ul, \"health\")\n"
        "}\n"
        "[export]\n"
        "def click(var draft : ReloadState; delta : int) : int { return delta }\n";

    static constexpr const char* kEvolCollideAlias =
        "options gen2\n"
        "require nova_reload\n"
        "[export]\n"
        "def describe(var layout : ReloadLayout) {\n"
        "    let rw = RELOAD_FLAG_READABLE | RELOAD_FLAG_WRITABLE | RELOAD_FLAG_SAVE | RELOAD_FLAG_OBSERVE\n"
        "    define_int_named(layout, 7ul, 257ul, \"health\", 100l, rw)\n"
        "    define_field_alias(layout, 7ul, \"hp\")\n"
        "    define_float_named(layout, 8ul, 258ul, \"speed\", 1.5lf, rw)\n"
        "    define_int_named(layout, 9ul, 257ul, \"shield\", 25l, rw)\n"
        "    define_field_alias(layout, 9ul, \"hp\")\n"
        "}\n"
        "[export]\n"
        "def click(var draft : ReloadState; delta : int) : int { return delta }\n";

    static constexpr const char* kEvolSelfAlias =
        "options gen2\n"
        "require nova_reload\n"
        "[export]\n"
        "def describe(var layout : ReloadLayout) {\n"
        "    let rw = RELOAD_FLAG_READABLE | RELOAD_FLAG_WRITABLE | RELOAD_FLAG_SAVE | RELOAD_FLAG_OBSERVE\n"
        "    define_int_named(layout, 7ul, 257ul, \"health\", 100l, rw)\n"
        "    define_field_alias(layout, 7ul, \"health\")\n"
        "    define_float_named(layout, 8ul, 258ul, \"speed\", 1.5lf, rw)\n"
        "    define_int_named(layout, 9ul, 257ul, \"shield\", 25l, rw)\n"
        "}\n"
        "[export]\n"
        "def click(var draft : ReloadState; delta : int) : int { return delta }\n";

    static constexpr const char* kEvolNarrowFloatToInt =
        "options gen2\n"
        "require nova_reload\n"
        "[export]\n"
        "def describe(var layout : ReloadLayout) {\n"
        "    let rw = RELOAD_FLAG_READABLE | RELOAD_FLAG_WRITABLE | RELOAD_FLAG_SAVE | RELOAD_FLAG_OBSERVE\n"
        "    define_int_named(layout, 7ul, 257ul, \"health\", 100l, rw)\n"
        "    define_field_alias(layout, 7ul, \"hp\")\n"
        "    define_int_named(layout, 8ul, 257ul, \"speed\", 2l, rw)\n"
        "    define_int_named(layout, 9ul, 257ul, \"shield\", 25l, rw)\n"
        "}\n"
        "[export]\n"
        "def click(var draft : ReloadState; delta : int) : int { return delta }\n";

    static constexpr const char* kEvolNarrowIntToBool =
        "options gen2\n"
        "require nova_reload\n"
        "[export]\n"
        "def describe(var layout : ReloadLayout) {\n"
        "    let rw = RELOAD_FLAG_READABLE | RELOAD_FLAG_WRITABLE | RELOAD_FLAG_SAVE | RELOAD_FLAG_OBSERVE\n"
        "    define_bool_named(layout, 7ul, 259ul, \"health\", true, rw)\n"
        "    define_field_alias(layout, 7ul, \"hp\")\n"
        "    define_float_named(layout, 8ul, 258ul, \"speed\", 1.5lf, rw)\n"
        "    define_int_named(layout, 9ul, 257ul, \"shield\", 25l, rw)\n"
        "}\n"
        "[export]\n"
        "def click(var draft : ReloadState; delta : int) : int { return delta }\n";

    static constexpr const char* kEvolPermDowngrade =
        "options gen2\n"
        "require nova_reload\n"
        "[export]\n"
        "def describe(var layout : ReloadLayout) {\n"
        "    let rw = RELOAD_FLAG_READABLE | RELOAD_FLAG_WRITABLE | RELOAD_FLAG_SAVE | RELOAD_FLAG_OBSERVE\n"
        "    let ro = RELOAD_FLAG_READABLE | RELOAD_FLAG_SAVE | RELOAD_FLAG_OBSERVE\n"
        "    define_int_named(layout, 7ul, 257ul, \"health\", 100l, ro)\n"
        "    define_field_alias(layout, 7ul, \"hp\")\n"
        "    define_float_named(layout, 8ul, 258ul, \"speed\", 1.5lf, rw)\n"
        "    define_int_named(layout, 9ul, 257ul, \"shield\", 25l, rw)\n"
        "}\n"
        "[export]\n"
        "def click(var draft : ReloadState; delta : int) : int { return delta }\n";

    constexpr ProgramId kProg = 91u;
    constexpr TypeGUID kGuid = 0xC191u;

    ReloadSession session(alloc);
    ReloadDiagnostic diag{};
    const DaScriptSource srcV1[] = {
        {kProg, kGuid, "res://c19_v1.das", kEvolV1, nullptr, CompatibilityPolicy::StrictAliasRequired}};
    DaScriptReloadFactory fV1(alloc, session, {srcV1, 1});
    CHECK(fV1.Register(kProg, diag).IsOk());

    auto instRes = session.CreateInstance(kProg, &diag);
    CHECK(instRes.IsOk());
    const InstanceHandle inst = instRes.Value();

    // Mutate V1 live entity: hp 100 -> 73, speed 1.5 -> 2.25.
    auto r1 = session.Call(inst, kDaScriptClick, 27, &diag);
    CHECK(r1.IsOk() && r1.Value() == 73);

    // Prepare + Commit V2: rename hp -> health (with alias "hp") + add shield (default 25).
    const DaScriptSource srcV2[] = {
        {kProg, kGuid, "res://c19_v2.das", kEvolV2Alias, nullptr, CompatibilityPolicy::StrictAliasRequired}};
    DaScriptReloadFactory fV2(alloc, session, {srcV2, 1});
    CHECK(session.PreparePrograms({&kProg, 1}, fV2.Factory(), &diag).IsOk());

    DaScriptEvolutionSummary summary{};
    CHECK(fV2.LastEvolutionSummary().hasDiff && fV2.LastEvolutionSummary().isCompatible);
    CHECK(fV2.LastEvolutionSummary().renamedWithAliasCount == 1u && fV2.LastEvolutionSummary().addedFieldCount == 1u);
    CHECK(QueryLastReloadEvolutionSummary(session, summary));
    CHECK(summary.isCompatible && summary.breakingCount == 0u &&
          summary.renamedWithAliasCount == 1u && summary.addedFieldCount == 1u);

    CHECK(session.CommitPrepared(1u, &diag).IsOk());
    CHECK(session.ProgramVersion(kProg) == 2u);

    // Live entity value 73 preserved under "health" AND resolvable via alias "hp"; shield hydrated to 25!
    uint64_t resolvedId = 0u;
    bool viaAlias = false;
    CHECK(ResolveActiveFieldByNameOrAlias(session, kProg, StringView("health"), resolvedId, &viaAlias));
    CHECK(resolvedId == 7u && !viaAlias);
    CHECK(ResolveActiveFieldByNameOrAlias(session, kProg, StringView("hp"), resolvedId, &viaAlias));
    CHECK(resolvedId == 7u && viaAlias);
    CHECK(ResolveActiveFieldByNameOrAlias(session, kProg, StringView("shield"), resolvedId, &viaAlias));
    CHECK(resolvedId == 9u && !viaAlias);

    const StateInstance* liveState = session.InstanceState(inst);
    CHECK(liveState != nullptr);
    int64_t liveHealth = 0;
    int64_t liveShield = 0;
    double liveSpeed = 0.0;
    CHECK(liveState->Find(7u) && liveState->Find(7u)->TryGetInt64(liveHealth) && liveHealth == 73);
    CHECK(liveState->Find(9u) && liveState->Find(9u)->TryGetInt64(liveShield) && liveShield == 25);
    CHECK(liveState->Find(8u) && liveState->Find(8u)->TryGetFloat64(liveSpeed) && liveSpeed > 2.24 && liveSpeed < 2.26);

    // Invoke V2: verifies "health" == "hp" (73), increments to 75, returns 75 + 25 = 100.
    auto r2 = session.Call(inst, kDaScriptClick, 2, &diag);
    CHECK(r2.IsOk() && r2.Value() == 100);

    // Exercise C19 CompareActiveProgramSchema, FormatActiveProgramSchemaDiffJson,
    // ExportInstanceToPropertyBag & MigratePropertyBagForProgram against a V3 ClassDB!
    ClassDB dbV3(alloc);
    {
        TypeInfo ti;
        ti.typeGuid = kGuid;
        ti.schemaVersion = 3u;
        ti.semanticVersion = SchemaSemVer{1u, 2u, 0u};
        ti.compatibilityPolicy = CompatibilityPolicy::StrictAliasRequired;
        char tbuf[64]{};
        snprintf(tbuf, sizeof(tbuf), "ScriptType_%llu", static_cast<unsigned long long>(kGuid));
        auto tn = dbV3.InternName(StringView(tbuf));
        CHECK(tn.IsOk());
        ti.name = tn.Value();
        ti.properties = Array<PropertyInfo>(alloc);
        ti.methods = Array<MethodInfo>(alloc);
        ti.signals = Array<SignalInfo>(alloc);
        ti.tombstoneFieldIds = Array<uint64_t>(alloc);

        const PropertyFlags kRw =
            PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save | PropertyFlags::Observe;

        PropertyInfo pHealth;
        pHealth.stableFieldId = 7u;
        pHealth.name = dbV3.InternName(StringView("vitality")).Value();
        pHealth.variantType = VariantType::Int64;
        pHealth.exactTypeGuid = 257u;
        pHealth.flags = kRw;
        pHealth.defaultValue = Variant::FromInt64(100);
        CHECK(pHealth.evolution.TryAddAlias(dbV3.InternName(StringView("health")).Value()));
        CHECK(pHealth.evolution.TryAddAlias(dbV3.InternName(StringView("hp")).Value()));

        PropertyInfo pSpeed;
        pSpeed.stableFieldId = 8u;
        pSpeed.name = dbV3.InternName(StringView("speed")).Value();
        pSpeed.variantType = VariantType::Float64;
        pSpeed.exactTypeGuid = 258u;
        pSpeed.flags = kRw;
        pSpeed.defaultValue = Variant::FromFloat64(1.5);

        PropertyInfo pShield;
        pShield.stableFieldId = 9u;
        pShield.name = dbV3.InternName(StringView("shield")).Value();
        pShield.variantType = VariantType::Int64;
        pShield.exactTypeGuid = 257u;
        pShield.flags = kRw;
        pShield.defaultValue = Variant::FromInt64(25);

        PropertyInfo pArmor;
        pArmor.stableFieldId = 10u;
        pArmor.name = dbV3.InternName(StringView("armor")).Value();
        pArmor.variantType = VariantType::Int64;
        pArmor.exactTypeGuid = 257u;
        pArmor.flags = kRw;
        pArmor.defaultValue = Variant::FromInt64(12);

        CHECK(ti.properties.Reserve(4) && ti.properties.TryPushBack(pHealth) && ti.properties.TryPushBack(pSpeed) &&
              ti.properties.TryPushBack(pShield) && ti.properties.TryPushBack(pArmor));
        CHECK(dbV3.RegisterType(ti).IsOk() && dbV3.Freeze().IsOk());

        auto diffJson = FormatActiveProgramSchemaDiffJson(session, kProg, dbV3,
                                                          CompatibilityPolicy::StrictAliasRequired, alloc);
        CHECK(diffJson.IsOk());
        CHECK(strstr(diffJson.Value().TryCStr(), "\"compatible\": true") != nullptr);
        CHECK(strstr(diffJson.Value().TryCStr(), "\"PropertyRenamedWithAlias\"") != nullptr);
        CHECK(strstr(diffJson.Value().TryCStr(), "\"PropertyAdded\"") != nullptr);

        // Migrate exported live PropertyBag from V2 -> V3.
        PropertyBag liveBag(alloc);
        CHECK(ExportInstanceToPropertyBag(session, inst, kProg, liveBag).IsOk());
        CHECK(liveBag.Count() == 3u);
        MigrationReport migRep{};
        CHECK(MigratePropertyBagForProgram(session, kProg, dbV3, liveBag, migRep,
                                           CompatibilityPolicy::StrictAliasRequired)
                  .IsOk());
        CHECK(!migRep.rolledBack && migRep.fieldsRenamed == 1u && migRep.fieldsHydrated == 1u);
        int64_t v3Vitality = 0;
        int64_t v3Armor = 0;
        CHECK(liveBag.FindById(7u) && liveBag.FindById(7u)->name == StringView("vitality") &&
              liveBag.FindById(7u)->value.TryGetInt64(v3Vitality) && v3Vitality == 75);
        CHECK(liveBag.FindById(10u) && liveBag.FindById(10u)->name == StringView("armor") &&
              liveBag.FindById(10u)->value.TryGetInt64(v3Armor) && v3Armor == 12);

        // Also migrate a legacy name-keyed bag containing only legacy alias "hp"=64!
        PropertyBag nameBag(alloc);
        nameBag.typeGuid = kGuid;
        nameBag.schemaVersion = 2u;
        nameBag.semanticVersion = SchemaSemVer{1u, 1u, 0u};
        CHECK(nameBag.SetByName(StringView("hp"), Variant::FromInt64(64)).IsOk());
        MigrationReport aliasRep{};
        CHECK(MigratePropertyBagForProgram(session, kProg, dbV3, nameBag, aliasRep,
                                           CompatibilityPolicy::StrictAliasRequired)
                  .IsOk());
        CHECK(!aliasRep.rolledBack && aliasRep.fieldsRenamed == 1u && aliasRep.fieldsHydrated == 3u);
        int64_t migratedHp = 0;
        CHECK(nameBag.FindById(7u) && nameBag.FindById(7u)->value.TryGetInt64(migratedHp) && migratedHp == 64);
    }

    auto verifyV2Intact = [&]() noexcept -> bool {
        if (session.ProgramVersion(kProg) != 2u || session.PreparedProgramCount() != 0u) {
            return false;
        }
        const StateInstance* st = session.InstanceState(inst);
        int64_t hv = 0;
        int64_t sv = 0;
        double sp = 0.0;
        return st != nullptr && st->Find(7u) && st->Find(7u)->TryGetInt64(hv) && hv == 75 &&
               st->Find(9u) && st->Find(9u)->TryGetInt64(sv) && sv == 25 &&
               st->Find(8u) && st->Find(8u)->TryGetFloat64(sp) && sp > 2.24 && sp < 2.26;
    };

    StructuredScriptDiagnostic sd{};

    // 1. Reject rename without alias under StrictAliasRequired.
    {
        const DaScriptSource bad[] = {
            {kProg, kGuid, "res://c19_noalias.das", kEvolRenameNoAlias, nullptr,
             CompatibilityPolicy::StrictAliasRequired}};
        DaScriptReloadFactory f(alloc, session, {bad, 1});
        CHECK(session.PreparePrograms({&kProg, 1}, f.Factory(), &diag).Code() == ErrorCode::IncompatibleContent);
        CHECK(QueryReloadSessionDiagnostic(session, sd) && sd.category == DiagnosticCategory::Migration &&
              sd.fieldId == 7u && sd.lastKnownGoodGeneration == 2u && sd.attemptedGeneration == 3u);
        CHECK(f.LastEvolutionSummary().firstBreakingKind == SchemaChangeKind::PropertyRenamedWithoutAlias);
        CHECK(verifyV2Intact());
    }

    // 2. Reject alias colliding with another field's canonical name.
    {
        const DaScriptSource bad[] = {
            {kProg, kGuid, "res://c19_col_name.das", kEvolCollideName, nullptr,
             CompatibilityPolicy::StrictAliasRequired}};
        DaScriptReloadFactory f(alloc, session, {bad, 1});
        CHECK(session.PreparePrograms({&kProg, 1}, f.Factory(), &diag).Code() == ErrorCode::AlreadyExists);
        CHECK(QueryReloadSessionDiagnostic(session, sd) && sd.category == DiagnosticCategory::Schema &&
              sd.fieldId == 9u && sd.lastKnownGoodGeneration == 2u && sd.attemptedGeneration == 3u);
        CHECK(verifyV2Intact());
    }

    // 3. Reject alias colliding with another field's alias.
    {
        const DaScriptSource bad[] = {
            {kProg, kGuid, "res://c19_col_alias.das", kEvolCollideAlias, nullptr,
             CompatibilityPolicy::StrictAliasRequired}};
        DaScriptReloadFactory f(alloc, session, {bad, 1});
        CHECK(session.PreparePrograms({&kProg, 1}, f.Factory(), &diag).Code() == ErrorCode::AlreadyExists);
        CHECK(QueryReloadSessionDiagnostic(session, sd) && sd.category == DiagnosticCategory::Schema &&
              sd.fieldId == 9u && sd.lastKnownGoodGeneration == 2u && sd.attemptedGeneration == 3u);
        CHECK(verifyV2Intact());
    }

    // 4. Reject self-alias matching field's own canonical name.
    {
        const DaScriptSource bad[] = {
            {kProg, kGuid, "res://c19_self_alias.das", kEvolSelfAlias, nullptr,
             CompatibilityPolicy::StrictAliasRequired}};
        DaScriptReloadFactory f(alloc, session, {bad, 1});
        CHECK(session.PreparePrograms({&kProg, 1}, f.Factory(), &diag).Code() == ErrorCode::InvalidArgument);
        CHECK(QueryReloadSessionDiagnostic(session, sd) && sd.category == DiagnosticCategory::Schema &&
              sd.fieldId == 7u && sd.lastKnownGoodGeneration == 2u && sd.attemptedGeneration == 3u);
        CHECK(verifyV2Intact());
    }

    // 5. Reject Float64 -> Int64 type narrowing.
    {
        const DaScriptSource bad[] = {
            {kProg, kGuid, "res://c19_narrow_f2i.das", kEvolNarrowFloatToInt, nullptr,
             CompatibilityPolicy::StrictAliasRequired}};
        DaScriptReloadFactory f(alloc, session, {bad, 1});
        CHECK(session.PreparePrograms({&kProg, 1}, f.Factory(), &diag).Code() == ErrorCode::IncompatibleContent);
        CHECK(QueryReloadSessionDiagnostic(session, sd) && sd.category == DiagnosticCategory::Migration &&
              sd.fieldId == 8u && sd.lastKnownGoodGeneration == 2u && sd.attemptedGeneration == 3u);
        CHECK(f.LastEvolutionSummary().narrowedTypeCount == 1u &&
              f.LastEvolutionSummary().firstBreakingKind == SchemaChangeKind::PropertyTypeNarrowed);
        CHECK(verifyV2Intact());
    }

    // 6. Reject Int64 -> Bool type narrowing.
    {
        const DaScriptSource bad[] = {
            {kProg, kGuid, "res://c19_narrow_i2b.das", kEvolNarrowIntToBool, nullptr,
             CompatibilityPolicy::StrictAliasRequired}};
        DaScriptReloadFactory f(alloc, session, {bad, 1});
        CHECK(session.PreparePrograms({&kProg, 1}, f.Factory(), &diag).Code() == ErrorCode::IncompatibleContent);
        CHECK(QueryReloadSessionDiagnostic(session, sd) && sd.category == DiagnosticCategory::Migration &&
              sd.fieldId == 7u && sd.lastKnownGoodGeneration == 2u && sd.attemptedGeneration == 3u);
        CHECK(f.LastEvolutionSummary().narrowedTypeCount == 1u &&
              f.LastEvolutionSummary().firstBreakingKind == SchemaChangeKind::PropertyTypeNarrowed);
        CHECK(verifyV2Intact());
    }

    // 7. Reject permission downgrade (Writable dropped).
    {
        const DaScriptSource bad[] = {
            {kProg, kGuid, "res://c19_perm_down.das", kEvolPermDowngrade, nullptr,
             CompatibilityPolicy::StrictAliasRequired}};
        DaScriptReloadFactory f(alloc, session, {bad, 1});
        CHECK(session.PreparePrograms({&kProg, 1}, f.Factory(), &diag).Code() == ErrorCode::IncompatibleContent);
        CHECK(QueryReloadSessionDiagnostic(session, sd) && sd.category == DiagnosticCategory::Migration &&
              sd.fieldId == 7u && sd.lastKnownGoodGeneration == 2u && sd.attemptedGeneration == 3u);
        CHECK(f.LastEvolutionSummary().permissionDowngradeCount == 1u &&
              f.LastEvolutionSummary().firstBreakingKind == SchemaChangeKind::PropertyPermissionDowngraded);
        CHECK(verifyV2Intact());
    }

    printf("PASS C19-RELOAD-EVOL alias_rename=73->health shield_default=25 bag_migrated=1 "
           "collisions_rejected=3 narrow_rejected=2 perm_rejected=1 strict_alias_rejected=1\n");
    return true;
}

bool TestHost2DAliasMigrationAndRollback(AllocatorContext alloc) noexcept {
    static constexpr const char* kHostAliasV1 =
        "// @nova.policy strict_alias\n"
        "// @nova.field id=7 name=hp\n"
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    let cur = get_field(ctx, 7l, 0l) - 15l\n"
        "    set_field(ctx, 7l, cur)\n"
        "    add_score(ctx, int(cur))\n"
        "}\n";

    static constexpr const char* kHostAliasV2 =
        "// @nova.policy strict_alias\n"
        "// @nova.field id=7 name=health aliases=hp\n"
        "// @nova.field id=10 name=shield\n"
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    let total = get_field(ctx, 7l, 0l) + get_field(ctx, 10l, 0l)\n"
        "    add_score(ctx, int(total))\n"
        "}\n";

    static constexpr const char* kHostAliasNoAlias =
        "// @nova.policy strict_alias\n"
        "// @nova.field id=7 name=vitality\n"
        "// @nova.field id=10 name=shield\n"
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) { add_score(ctx, 1) }\n";

    static constexpr const char* kHostAliasColName =
        "// @nova.policy strict_alias\n"
        "// @nova.field id=7 name=health aliases=hp\n"
        "// @nova.field id=10 name=shield aliases=health\n"
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) { add_score(ctx, 1) }\n";

    static constexpr const char* kHostAliasColAlias =
        "// @nova.policy strict_alias\n"
        "// @nova.field id=7 name=health aliases=hp\n"
        "// @nova.field id=10 name=shield aliases=hp\n"
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) { add_score(ctx, 1) }\n";

    static constexpr const char* kHostAliasColActive =
        "// @nova.policy strict_alias\n"
        "// @nova.field id=7 name=health aliases=hp\n"
        "// @nova.field id=10 name=shield\n"
        "// @nova.field id=12 name=vitality aliases=hp\n"
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) { add_score(ctx, 1) }\n";

    static constexpr const char* kHostAliasV3CrossId =
        "// @nova.policy strict_alias\n"
        "// @nova.field id=10 name=shield\n"
        "// @nova.field id=12 name=vitality aliases=health,hp\n"
        "// @nova.field id=13 name=armor\n"
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    let total = get_field(ctx, 12l, 0l) + get_field(ctx, 10l, 0l) + get_field(ctx, 13l, 0l)\n"
        "    add_score(ctx, int(total))\n"
        "}\n";

    DasScriptHost2D host;
    CHECK(host.Initialize(alloc).IsOk());

    const uint32_t kRw = ScriptFieldReadable | ScriptFieldWritable | ScriptFieldSave | ScriptFieldObserve;
    ScriptFieldSchemaDesc s1{};
    s1.typeGuid = 0xC192u;
    s1.fieldCount = 1u;
    s1.fields[0] = ScriptFieldDesc{7u, 0x101u, 100, kRw};
    CHECK(host.BindFieldSchema(s1).IsOk());
    CHECK(host.LoadSource(StringView("host_alias_v1.das"), StringView(kHostAliasV1)).IsOk());

    ScriptTickInput in{};
    ScriptTickOutput out{};
    in.simTick = 1u;
    CHECK(host.Step(in, out).IsOk() && out.scoreDelta == 85); // hp: 100 -> 85

    // V2: same-ID rename hp -> health (aliases=hp) + additive default shield=30.
    ScriptFieldSchemaDesc s2 = s1;
    s2.fieldCount = 2u;
    s2.fields[1] = ScriptFieldDesc{10u, 0x101u, 30, kRw};
    CHECK(host.PrepareReloadWithSchema(StringView("host_alias_v2.das"), StringView(kHostAliasV2), s2).IsOk());
    CHECK(host.CommitPreparedReload().IsOk() && host.ProgramGeneration() == 2u);

    in.simTick = 2u;
    CHECK(host.Step(in, out).IsOk() && out.scoreDelta == 115); // 85 + 30

    ScriptFieldKV exported[kMaxScriptFields]{};
    uint32_t count = 0u;
    int64_t val = 0;
    StructuredScriptDiagnostic sd{};

    // Reject (1) rename without alias under strict_alias.
    CHECK(host.PrepareReloadWithSchema(StringView("host_noalias.das"), StringView(kHostAliasNoAlias), s2).Code() ==
          ErrorCode::IncompatibleContent);
    CHECK(QueryHostDiagnostic(host, sd) && sd.category == DiagnosticCategory::Migration && sd.fieldId == 7u &&
          sd.lastKnownGoodGeneration == 2u);

    // Reject (2) alias colliding with another field's canonical name.
    CHECK(host.PrepareReloadWithSchema(StringView("host_colname.das"), StringView(kHostAliasColName), s2).Code() ==
          ErrorCode::AlreadyExists);
    CHECK(QueryHostDiagnostic(host, sd) && sd.category == DiagnosticCategory::Schema && sd.fieldId == 10u &&
          sd.lastKnownGoodGeneration == 2u);

    // Reject (3) alias colliding with another field's alias.
    CHECK(host.PrepareReloadWithSchema(StringView("host_colalias.das"), StringView(kHostAliasColAlias), s2).Code() ==
          ErrorCode::AlreadyExists);
    CHECK(QueryHostDiagnostic(host, sd) && sd.category == DiagnosticCategory::Schema && sd.fieldId == 10u &&
          sd.lastKnownGoodGeneration == 2u);

    // Reject (4) duplicate alias collision across active field 7 and new field 12.
    ScriptFieldSchemaDesc sColActive = s2;
    sColActive.fieldCount = 3u;
    sColActive.fields[2] = ScriptFieldDesc{12u, 0x101u, 100, kRw};
    CHECK(host.PrepareReloadWithSchema(StringView("host_colact.das"), StringView(kHostAliasColActive), sColActive)
              .Code() == ErrorCode::AlreadyExists);
    CHECK(QueryHostDiagnostic(host, sd) && sd.category == DiagnosticCategory::Schema && sd.fieldId == 12u &&
          sd.lastKnownGoodGeneration == 2u);

    // Prepare V3 schema: tombstone 7, migrate live hp/health -> id=12 (vitality), keep 10 (shield), add 13 (armor=15).
    ScriptFieldSchemaDesc s3{};
    s3.typeGuid = 0xC192u;
    s3.fieldCount = 3u;
    s3.fields[0] = ScriptFieldDesc{10u, 0x101u, 30, kRw};
    s3.fields[1] = ScriptFieldDesc{12u, 0x101u, 100, kRw};
    s3.fields[2] = ScriptFieldDesc{13u, 0x101u, 15, kRw};
    s3.tombstoneCount = 1u;
    s3.tombstoneFieldIds[0] = 7u;

    // Reject (5) cross-ID alias migration with type mismatch (exactTypeGuid 0x101 -> 0x102).
    ScriptFieldSchemaDesc s3BadType = s3;
    s3BadType.fields[1].exactTypeGuid = 0x102u;
    CHECK(host.PrepareReloadWithSchema(StringView("host_v3_badtype.das"), StringView(kHostAliasV3CrossId), s3BadType)
              .Code() == ErrorCode::IncompatibleContent);
    CHECK(QueryHostDiagnostic(host, sd) && sd.category == DiagnosticCategory::Migration && sd.fieldId == 12u &&
          sd.lastKnownGoodGeneration == 2u);

    // Reject (6) cross-ID alias migration with permission downgrade (Save dropped).
    ScriptFieldSchemaDesc s3BadPerm = s3;
    s3BadPerm.fields[1].flags = ScriptFieldReadable | ScriptFieldWritable | ScriptFieldObserve;
    CHECK(host.PrepareReloadWithSchema(StringView("host_v3_badperm.das"), StringView(kHostAliasV3CrossId), s3BadPerm)
              .Code() == ErrorCode::IncompatibleContent);
    CHECK(QueryHostDiagnostic(host, sd) && sd.category == DiagnosticCategory::Migration && sd.fieldId == 12u &&
          sd.lastKnownGoodGeneration == 2u);

    // Confirm V2 is 100% intact after all 6 rejections!
    CHECK(!host.HasPreparedReload() && host.ProgramGeneration() == 2u);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk() && count == 2u);
    CHECK(FindField(exported, count, 7u, val) && val == 85 && FindField(exported, count, 10u, val) && val == 30);

    // Now valid V3 cross-ID alias migration succeeds: live 85 migrates 7 -> 12, shield=30 kept, armor=15 hydrated!
    CHECK(host.PrepareReloadWithSchema(StringView("host_alias_v3.das"), StringView(kHostAliasV3CrossId), s3).IsOk());
    CHECK(host.CommitPreparedReload().IsOk() && host.ProgramGeneration() == 3u);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk() && count == 3u);
    CHECK(FindField(exported, count, 10u, val) && val == 30);
    CHECK(FindField(exported, count, 12u, val) && val == 85);
    CHECK(FindField(exported, count, 13u, val) && val == 15);
    CHECK(!FindField(exported, count, 7u, val));

    in.simTick = 3u;
    CHECK(host.Step(in, out).IsOk() && out.scoreDelta == 130); // 85 + 30 + 15

    host.Shutdown();
    printf("PASS C19-HOST-ALIAS same_id_rename=85 cross_id_migrated=85 hydrated=30,15 "
           "collisions_rejected=3 bad_evol_rejected=3 v3_total=130\n");
    return true;
}

struct MockLeaseCounters {
    uint32_t initCore = 0u;
    uint32_t regModA = 0u;
    uint32_t regModB = 0u;
    uint32_t finalize = 0u;
    uint32_t shutdown = 0u;
};

MockLeaseCounters g_mockLease{};

void MockInitCore() { ++g_mockLease.initCore; }
void MockRegModA() { ++g_mockLease.regModA; }
void MockRegModB() { ++g_mockLease.regModB; }
void MockFinalize() { ++g_mockLease.finalize; }
void MockShutdown() { ++g_mockLease.shutdown; }

bool TestRuntimeLeaseEpochAndShutdownReinit(AllocatorContext alloc) noexcept {
    // All prior tests have shut down their hosts/sessions, so runtime lifecycle must be idle.
    CHECK(DasRuntimeLease::ActiveLeaseCount() == 0u);
    CHECK(!DasRuntimeLease::IsManagedActive());
    CHECK(DasRuntimeLease::CurrentEpoch() == 0u);
    CHECK(!DasRuntimeLifecycle::IsEpochActive(0u));
    CHECK(!DasRuntimeLifecycle::ReleaseEpoch(0u));
    CHECK(!DasRuntimeLifecycle::ReleaseEpoch(1u));

    // 1. Direct DasRuntimeLease monotonic epoch, module dedup, move semantics, and stale-epoch guards.
    g_mockLease = MockLeaseCounters{};
    uint64_t epoch1 = 0u;
    uint64_t epoch2 = 0u;
    uint64_t epoch3 = 0u;
    {
        DasRuntimeLease lease1(&MockInitCore, &MockRegModA, &MockFinalize, &MockShutdown);
        CHECK(lease1.IsActive());
        epoch1 = lease1.Epoch();
        CHECK(epoch1 > 0u);
        CHECK(DasRuntimeLease::CurrentEpoch() == epoch1);
        CHECK(DasRuntimeLifecycle::IsEpochActive(epoch1));
        CHECK(DasRuntimeLease::ActiveLeaseCount() == 1u);
        CHECK(g_mockLease.initCore == 1u && g_mockLease.regModA == 1u && g_mockLease.finalize == 1u &&
              g_mockLease.shutdown == 0u);

        // Idempotent re-acquire on active lease must not bump refcount.
        lease1.Acquire(&MockInitCore, &MockRegModA, &MockFinalize, &MockShutdown);
        CHECK(DasRuntimeLease::ActiveLeaseCount() == 1u && lease1.Epoch() == epoch1);

        // Second lease with duplicate module callback deduplicates registration in the same epoch.
        DasRuntimeLease lease2(&MockInitCore, &MockRegModA, &MockFinalize, &MockShutdown);
        CHECK(lease2.IsActive() && lease2.Epoch() == epoch1);
        CHECK(DasRuntimeLease::ActiveLeaseCount() == 2u);
        CHECK(g_mockLease.initCore == 1u && g_mockLease.regModA == 1u);

        // Third lease with distinct module callback registers it once in the same epoch.
        DasRuntimeLease lease3(&MockInitCore, &MockRegModB, &MockFinalize, &MockShutdown);
        CHECK(lease3.IsActive() && lease3.Epoch() == epoch1);
        CHECK(DasRuntimeLease::ActiveLeaseCount() == 3u && g_mockLease.regModB == 1u);

        // Move-construct transfers ownership without changing refcount; moved-from Release is a no-op.
        DasRuntimeLease lease4(static_cast<DasRuntimeLease&&>(lease3));
        CHECK(!lease3.IsActive() && lease3.Epoch() == 0u);
        CHECK(lease4.IsActive() && lease4.Epoch() == epoch1);
        CHECK(DasRuntimeLease::ActiveLeaseCount() == 3u);
        lease3.Release();
        CHECK(DasRuntimeLease::ActiveLeaseCount() == 3u);

        // Move-assign releases prior target lease (3 -> 2) and adopts source lease.
        lease4 = static_cast<DasRuntimeLease&&>(lease2);
        CHECK(!lease2.IsActive() && lease2.Epoch() == 0u);
        CHECK(lease4.IsActive() && lease4.Epoch() == epoch1);
        CHECK(DasRuntimeLease::ActiveLeaseCount() == 2u && g_mockLease.shutdown == 0u);

        // Wrong-epoch release must fail closed without touching active refcount.
        CHECK(!DasRuntimeLifecycle::ReleaseEpoch(epoch1 + 99u));
        CHECK(DasRuntimeLease::ActiveLeaseCount() == 2u && DasRuntimeLease::CurrentEpoch() == epoch1);

        lease4.Release();
        CHECK(DasRuntimeLease::ActiveLeaseCount() == 1u && g_mockLease.shutdown == 0u);
        lease1.Release();
        CHECK(DasRuntimeLease::ActiveLeaseCount() == 0u && g_mockLease.shutdown == 1u);
        CHECK(!DasRuntimeLease::IsManagedActive() && DasRuntimeLease::CurrentEpoch() == 0u);
        CHECK(!DasRuntimeLifecycle::IsEpochActive(epoch1));
    }

    // Re-acquiring after 1 -> 0 shutdown advances epoch strictly monotonically and rejects stale epoch1 release.
    {
        DasRuntimeLease leaseA(&MockInitCore, &MockRegModA, &MockFinalize, &MockShutdown);
        epoch2 = leaseA.Epoch();
        CHECK(epoch2 > epoch1 && leaseA.IsActive());
        CHECK(g_mockLease.initCore == 2u && g_mockLease.regModA == 2u && g_mockLease.finalize == 2u);
        CHECK(!DasRuntimeLifecycle::ReleaseEpoch(epoch1));
        CHECK(DasRuntimeLease::ActiveLeaseCount() == 1u && DasRuntimeLease::CurrentEpoch() == epoch2);

        // Simulate external shutdown invalidating leaseA's epoch; IsActive detects staleness and Acquire recovers.
        CHECK(DasRuntimeLifecycle::ReleaseEpoch(epoch2));
        CHECK(g_mockLease.shutdown == 2u && DasRuntimeLease::ActiveLeaseCount() == 0u);
        CHECK(!leaseA.IsActive());
        leaseA.Acquire(&MockInitCore, &MockRegModA, &MockFinalize, &MockShutdown);
        epoch3 = leaseA.Epoch();
        CHECK(epoch3 > epoch2 && leaseA.IsActive() && DasRuntimeLease::ActiveLeaseCount() == 1u);
        leaseA.Release();
        CHECK(DasRuntimeLease::ActiveLeaseCount() == 0u && g_mockLease.shutdown == 3u);
    }

    // 2. Real DasScriptHost2D + ReloadSession multi-bridge coexistence, clean Shutdown/reinit, and bounded host pool.
    static constexpr const char* kHostStep =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    let next = get_field(ctx, 7l, 0l) + 3l\n"
        "    set_field(ctx, 7l, next)\n"
        "    add_score(ctx, int(next))\n"
        "}\n";

    static constexpr const char* kSessStep =
        "options gen2\n"
        "require nova_reload\n"
        "[export]\n"
        "def describe(var layout : ReloadLayout) {\n"
        "    define_int(layout, 7ul, 4l)\n"
        "}\n"
        "[export]\n"
        "def click(var draft : ReloadState; delta : int) : int {\n"
        "    let v = read_int(draft, 7ul) + int64(delta)\n"
        "    write_int(draft, 7ul, v)\n"
        "    return int(v)\n"
        "}\n";

    // Invalid allocator must fail closed without acquiring or leaking a runtime lease.
    {
        DasScriptHost2D badHost;
        CHECK(badHost.Initialize(AllocatorContext{}).Code() == ErrorCode::InvalidArgument);
        CHECK(!badHost.IsInitialized());
        CHECK(DasRuntimeLease::ActiveLeaseCount() == 0u && DasRuntimeLease::CurrentEpoch() == 0u);
    }

    uint64_t realEpochA = 0u;
    uint64_t realEpochB = 0u;
    {
        DasScriptHost2D host1;
        DasScriptHost2D host2;
        CHECK(host1.Initialize(alloc).IsOk());
        realEpochA = DasRuntimeLease::CurrentEpoch();
        CHECK(realEpochA > epoch3 && DasRuntimeLease::ActiveLeaseCount() == 1u);
        CHECK(host1.LoadSource(StringView("coexist_h1.das"), StringView(kHostStep)).IsOk());

        CHECK(host2.Initialize(alloc).IsOk());
        CHECK(DasRuntimeLease::CurrentEpoch() == realEpochA && DasRuntimeLease::ActiveLeaseCount() == 2u);
        CHECK(host2.LoadSource(StringView("coexist_h2.das"), StringView(kHostStep)).IsOk());

        {
            ReloadSession session(alloc);
            ReloadDiagnostic diag{};
            const DaScriptSource src[] = {{31u, 0x3100u, "res://coexist_s.das", kSessStep, nullptr}};
            DaScriptReloadFactory fac(alloc, session, {src, 1});
            CHECK(fac.Register(31u, diag).IsOk());
            CHECK(DasRuntimeLease::CurrentEpoch() == realEpochA && DasRuntimeLease::ActiveLeaseCount() >= 3u);
            auto inst = session.CreateInstance(31u, &diag);
            CHECK(inst.IsOk());
            auto callRes = session.Call(inst.Value(), kDaScriptClick, 5, &diag);
            CHECK(callRes.IsOk() && callRes.Value() == 9);
        }

        // Session destroyed; both hosts remain active on realEpochA.
        CHECK(DasRuntimeLease::CurrentEpoch() == realEpochA && DasRuntimeLease::ActiveLeaseCount() == 2u);
        host1.Shutdown();
        // Idempotent second Shutdown must keep state clean and never underflow lease refcount.
        host1.Shutdown();
        CHECK(!host1.IsInitialized() && host1.CurrentVersion() == 0u && host1.ProgramGeneration() == 0u);
        StructuredScriptDiagnostic sd{};
        CHECK(!QueryHostDiagnostic(host1, sd));
        CHECK(DasRuntimeLease::CurrentEpoch() == realEpochA && DasRuntimeLease::ActiveLeaseCount() == 1u);

        ScriptTickInput in{};
        ScriptTickOutput out{};
        in.simTick = 1u;
        CHECK(host2.Step(in, out).IsOk() && out.scoreDelta == 3);
        host2.Shutdown();
        CHECK(DasRuntimeLease::ActiveLeaseCount() == 0u && !DasRuntimeLease::IsManagedActive());
        CHECK(DasRuntimeLease::CurrentEpoch() == 0u && !DasRuntimeLifecycle::IsEpochActive(realEpochA));
        CHECK(!DasRuntimeLifecycle::ReleaseEpoch(realEpochA));

        // Clean re-Initialize after full Shutdown advances real lease epoch monotonically.
        CHECK(host1.Initialize(alloc).IsOk());
        realEpochB = DasRuntimeLease::CurrentEpoch();
        CHECK(realEpochB > realEpochA && DasRuntimeLease::ActiveLeaseCount() == 1u);
        CHECK(host1.LoadSource(StringView("reinit_h1.das"), StringView(kHostStep)).IsOk());
        CHECK(host1.CurrentVersion() == 1u && host1.ProgramGeneration() == 1u && host1.BindingFailureCount() == 0u);
        CHECK(host1.Step(in, out).IsOk() && out.scoreDelta == 3);
        host1.Shutdown();
    }

    // 3. Bounded multi-host pool: 8 simultaneous hosts, interleaved Shutdown, slot reuse, zero leaks.
    {
        constexpr uint32_t kPoolSize = 8u;
        DasScriptHost2D pool[kPoolSize];
        const uint64_t beforePoolEpoch = realEpochB;
        uint64_t poolEpoch = 0u;
        for (uint32_t i = 0u; i < kPoolSize; ++i) {
            CHECK(pool[i].Initialize(alloc).IsOk());
            if (i == 0u) {
                poolEpoch = DasRuntimeLease::CurrentEpoch();
                CHECK(poolEpoch > beforePoolEpoch);
            } else {
                CHECK(DasRuntimeLease::CurrentEpoch() == poolEpoch);
            }
            CHECK(DasRuntimeLease::ActiveLeaseCount() == i + 1u);
            char name[32]{};
            snprintf(name, sizeof(name), "pool_%u.das", i);
            CHECK(pool[i].LoadSource(StringView(name), StringView(kHostStep)).IsOk());
            ScriptTickInput in{};
            ScriptTickOutput out{};
            in.simTick = static_cast<uint64_t>(i + 1u);
            CHECK(pool[i].Step(in, out).IsOk() && out.scoreDelta == 3);
            StructuredScriptDiagnostic sd{};
            CHECK(QueryHostDiagnostic(pool[i], sd) && sd.IsOk() && sd.lastKnownGoodGeneration == 1u);
        }
        // Shut down even slots, verify odd slots remain live, then re-initialize even slot 0 cleanly.
        for (uint32_t i = 0u; i < kPoolSize; i += 2u) {
            pool[i].Shutdown();
        }
        CHECK(DasRuntimeLease::ActiveLeaseCount() == kPoolSize / 2u && DasRuntimeLease::CurrentEpoch() == poolEpoch);
        CHECK(pool[0].Initialize(alloc).IsOk());
        CHECK(pool[0].LoadSource(StringView("pool_reused.das"), StringView(kHostStep)).IsOk());
        ScriptTickInput in{};
        ScriptTickOutput out{};
        in.simTick = 9u;
        CHECK(pool[0].Step(in, out).IsOk() && out.scoreDelta == 3);
        CHECK(pool[1].Step(in, out).IsOk() && out.scoreDelta == 6);
        pool[0].Shutdown();
        for (uint32_t i = 1u; i < kPoolSize; i += 2u) {
            pool[i].Shutdown();
        }
    }
    CHECK(DasRuntimeLease::ActiveLeaseCount() == 0u && !DasRuntimeLease::IsManagedActive() &&
          DasRuntimeLease::CurrentEpoch() == 0u);
    printf("PASS ERG-LEASE-POOL monotonic_epochs=1 stale_rejected=1 coexist=3 host_pool=8 reinit_clean=1\n");
    return true;
}

bool TestInvalidAndOversizedSourceRejection(AllocatorContext alloc) noexcept {
    static constexpr const char* kValidHost =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    let s = get_field(ctx, 7l, 0l) + 4l\n"
        "    set_field(ctx, 7l, s)\n"
        "    add_score(ctx, int(s))\n"
        "}\n";

    static constexpr const char* kValidReload =
        "options gen2\n"
        "require nova_reload\n"
        "[export]\n"
        "def describe(var layout : ReloadLayout) {\n"
        "    define_int(layout, 7ul, 10l)\n"
        "}\n"
        "[export]\n"
        "def click(var draft : ReloadState; delta : int) : int {\n"
        "    let v = read_int(draft, 7ul) + int64(delta)\n"
        "    write_int(draft, 7ul, v)\n"
        "    return int(v)\n"
        "}\n";

    constexpr size_t kOversizeBytes = 1024u * 1024u + 1u;
    Array<char> hugeSource(alloc);
    CHECK(hugeSource.Reserve(kOversizeBytes));
    for (size_t i = 0u; i < kOversizeBytes; ++i) {
        if (!hugeSource.TryPushBack(' ')) {
            return false;
        }
    }
    CHECK(hugeSource.Size() == kOversizeBytes);
    const StringView hugeView(hugeSource.Data(), hugeSource.Size());

    // 1. DasScriptHost2D invalid/oversized moduleName & dasSource rejection + ticket/digest guards.
    {
        DasScriptHost2D host;
        CHECK(host.Initialize(alloc).IsOk());
        CHECK(host.LoadSource(StringView("guard_v1.das"), StringView(kValidHost)).IsOk());

        ScriptTickInput in{};
        ScriptTickOutput out{};
        in.simTick = 1u;
        CHECK(host.Step(in, out).IsOk() && out.scoreDelta == 4);

        char name119[120]{};
        for (size_t i = 0u; i < 115u; ++i) {
            name119[i] = 'm';
        }
        memcpy(name119 + 115u, ".das", 4u);
        name119[119] = '\0';
        CHECK(host.PrepareReload(StringView(name119, 119u), StringView(kValidHost)).IsOk());
        host.CancelPreparedReload();

        char name120[121]{};
        for (size_t i = 0u; i < 116u; ++i) {
            name120[i] = 'm';
        }
        memcpy(name120 + 116u, ".das", 4u);
        name120[120] = '\0';

        StructuredScriptDiagnostic sd{};
        const StringView badNames[] = {
            StringView(),
            StringView(""),
            StringView(name120, 120u),
            StringView("bad\0name.das", 12u),
        };
        for (size_t i = 0u; i < sizeof(badNames) / sizeof(badNames[0]); ++i) {
            CHECK(host.TryReload(badNames[i], StringView(kValidHost)).Code() == ErrorCode::InvalidArgument);
            CHECK(QueryHostDiagnostic(host, sd) && sd.category == DiagnosticCategory::InputValidation &&
                  sd.lastKnownGoodGeneration == 1u);
        }

        const StringView badSources[] = {
            StringView(),
            StringView(""),
            StringView("options gen2\0\n", 14u),
            hugeView,
        };
        for (size_t i = 0u; i < sizeof(badSources) / sizeof(badSources[0]); ++i) {
            CHECK(host.TryReload(StringView("bad_src.das"), badSources[i]).Code() == ErrorCode::InvalidArgument);
            CHECK(QueryHostDiagnostic(host, sd) && sd.category == DiagnosticCategory::InputValidation &&
                  sd.lastKnownGoodGeneration == 1u);
        }

        // Ticket program generation & presentation protocol digest checks.
        CHECK(host.IsProgramGenerationCurrent(1u) && !host.IsProgramGenerationCurrent(0u) &&
              !host.IsProgramGenerationCurrent(2u));
        CHECK(host.ValidateTicketProgramGeneration(0u).Code() == ErrorCode::InvalidHandle);
        CHECK(host.ValidateTicketProgramGeneration(2u).Code() == ErrorCode::VersionMismatch);
        CHECK(host.ValidateTicketProgramGeneration(1u).IsOk());
        CHECK(!host.PresentationProtocolDigest().IsEmpty());
        CHECK(host.VerifyPresentationProtocolDigest(StringView()).Code() == ErrorCode::IncompatibleContent);
        CHECK(host.VerifyPresentationProtocolDigest(StringView("deadbeef")).Code() == ErrorCode::IncompatibleContent);
        CHECK(host.VerifyPresentationProtocolDigest(host.PresentationProtocolDigest()).IsOk());

        // Active V1 state and execution remain intact after all rejections.
        CHECK(host.ProgramGeneration() == 1u && host.CurrentVersion() == 1u);
        in.simTick = 2u;
        CHECK(host.Step(in, out).IsOk() && out.scoreDelta == 8);
        host.Shutdown();
    }

    // 2. ReloadSession / DaScriptReloadFactory invalid/oversized source & path rejection.
    {
        constexpr ProgramId kProg = 88u;
        constexpr TypeGUID kGuid = 0x8800u;
        ReloadSession session(alloc);
        ReloadDiagnostic diag{};
        const DaScriptSource srcV1[] = {{kProg, kGuid, "res://guard_r1.das", kValidReload, nullptr}};
        DaScriptReloadFactory fV1(alloc, session, {srcV1, 1});
        CHECK(fV1.Register(kProg, diag).IsOk());
        auto instRes = session.CreateInstance(kProg, &diag);
        CHECK(instRes.IsOk());
        auto c1 = session.Call(instRes.Value(), kDaScriptClick, 5, &diag);
        CHECK(c1.IsOk() && c1.Value() == 15);

        // Exact 127-byte path succeeds on Prepare + Cancel; 128-byte path is rejected.
        char path127[128]{};
        memcpy(path127, "res://", 6u);
        for (size_t i = 6u; i < 123u; ++i) {
            path127[i] = 'r';
        }
        memcpy(path127 + 123u, ".das", 4u);
        path127[127] = '\0';
        {
            const DaScriptSource okPath[] = {{kProg, kGuid, StringView(path127, 127u), kValidReload, nullptr}};
            DaScriptReloadFactory fOk(alloc, session, {okPath, 1});
            CHECK(session.PreparePrograms({&kProg, 1}, fOk.Factory(), &diag).IsOk());
            session.CancelPrepared();
        }

        char path128[129]{};
        memcpy(path128, "res://", 6u);
        for (size_t i = 6u; i < 124u; ++i) {
            path128[i] = 'r';
        }
        memcpy(path128 + 124u, ".das", 4u);
        path128[128] = '\0';

        const DaScriptSource badCandidates[] = {
            {kProg, kInvalidTypeGuid, "res://bad_guid.das", kValidReload, nullptr},
            {kProg, kGuid, "no_prefix.das", kValidReload, nullptr},
            {kProg, kGuid, "res://bad_ext.txt", kValidReload, nullptr},
            {kProg, kGuid, StringView(path128, 128u), kValidReload, nullptr},
            {kProg, kGuid, StringView("res://a\0b.das", 13u), kValidReload, nullptr},
            {kProg, kGuid, "res://empty_src.das", StringView(), nullptr},
            {kProg, kGuid, "res://nul_src.das", StringView("options gen2\0\n", 14u), nullptr},
            {kProg, kGuid, "res://huge_src.das", hugeView, nullptr},
        };
        StructuredScriptDiagnostic sd{};
        for (size_t i = 0u; i < sizeof(badCandidates) / sizeof(badCandidates[0]); ++i) {
            DaScriptReloadFactory fBad(alloc, session, {&badCandidates[i], 1});
            CHECK(session.PreparePrograms({&kProg, 1}, fBad.Factory(), &diag).Code() == ErrorCode::InvalidArgument);
            CHECK(fBad.LastDiagnostic().category == DiagnosticCategory::InputValidation &&
                  fBad.LastDiagnostic().lastKnownGoodGeneration == 1u);
            CHECK(QueryReloadSessionDiagnostic(session, sd) && sd.category == DiagnosticCategory::InputValidation &&
                  sd.lastKnownGoodGeneration == 1u);
        }

        // Duplicate candidate for same ProgramId -> AlreadyExists.
        {
            const DaScriptSource dupPair[] = {
                {kProg, kGuid, "res://dup1.das", kValidReload, nullptr},
                {kProg, kGuid, "res://dup2.das", kValidReload, nullptr},
            };
            DaScriptReloadFactory fDup(alloc, session, {dupPair, 2});
            CHECK(session.PreparePrograms({&kProg, 1}, fDup.Factory(), &diag).Code() == ErrorCode::AlreadyExists);
            CHECK(fDup.LastDiagnostic().category == DiagnosticCategory::InputValidation);
        }

        // Missing candidate for requested ProgramId -> MissingDependency.
        {
            const DaScriptSource other[] = {{kProg + 1u, kGuid, "res://other.das", kValidReload, nullptr}};
            DaScriptReloadFactory fMiss(alloc, session, {other, 1});
            CHECK(session.PreparePrograms({&kProg, 1}, fMiss.Factory(), &diag).Code() == ErrorCode::MissingDependency);
            CHECK(fMiss.LastDiagnostic().category == DiagnosticCategory::InputValidation);
        }

        // Active V1 remains untouched and executes cleanly.
        CHECK(session.ProgramVersion(kProg) == 1u && session.PreparedProgramCount() == 0u);
        auto c2 = session.Call(instRes.Value(), kDaScriptClick, 7, &diag);
        CHECK(c2.IsOk() && c2.Value() == 22);
    }

    CHECK(DasRuntimeLease::ActiveLeaseCount() == 0u);
    printf("PASS ERG-INPUT-GUARDS host_bad=8 reload_bad=10 oversize_1mib=2 tickets_digest=1\n");
    return true;
}

bool TestDiagnosticSanitizationAndDevHistoryRing(AllocatorContext alloc) noexcept {
    // 1. StructuredScriptDiagnostic location sanitization, category names, and UTF-8 bounded formatting.
    CHECK(nova::dascript::detail::SanitizeLine(0u) == 0u);
    CHECK(nova::dascript::detail::SanitizeLine(1u) == 1u);
    CHECK(nova::dascript::detail::SanitizeLine(kMaxValidDiagnosticLine) == kMaxValidDiagnosticLine);
    CHECK(nova::dascript::detail::SanitizeLine(kMaxValidDiagnosticLine + 1u) == 0u);
    CHECK(nova::dascript::detail::SanitizeLine(UINT32_MAX) == 0u);
    CHECK(nova::dascript::detail::SanitizeColumn(0u, 5u) == 0u);
    CHECK(nova::dascript::detail::SanitizeColumn(5u, 0u) == 0u);
    CHECK(nova::dascript::detail::SanitizeColumn(5u, kMaxValidDiagnosticColumn) == kMaxValidDiagnosticColumn);
    CHECK(nova::dascript::detail::SanitizeColumn(5u, UINT32_MAX) == 0u);

    for (uint8_t c = 0u; c <= static_cast<uint8_t>(DiagnosticCategory::Internal); ++c) {
        const char* name = DiagnosticCategoryName(static_cast<DiagnosticCategory>(c));
        CHECK(name != nullptr && name[0] != '\0' && strcmp(name, "Unknown") != 0);
    }
    CHECK(strcmp(DiagnosticCategoryName(static_cast<DiagnosticCategory>(99u)), "Unknown") == 0);

    StructuredScriptDiagnostic raw{};
    raw.code = ErrorCode::CompileFailed;
    raw.category = DiagnosticCategory::Syntax;
    raw.line = UINT32_MAX;
    raw.column = 42u;
    raw.fieldId = 7u;
    raw.lastKnownGoodGeneration = 3u;
    nova::dascript::detail::CopyUtf8Bounded(raw.sourceFile, sizeof(raw.sourceFile), "res://bad\nfile.das");
    nova::dascript::detail::CopyUtf8Bounded(raw.message, sizeof(raw.message), "line1\r\nline2");
    CHECK(!raw.HasLocation());
    char buf[256]{};
    const size_t n = FormatStructuredDiagnostic(raw, buf, sizeof(buf));
    CHECK(n > 0u && strstr(buf, "4294967295") == nullptr);
    CHECK(strchr(buf, '\n') == nullptr && strchr(buf, '\r') == nullptr);
    CHECK(strstr(buf, "field=7") != nullptr && strstr(buf, "lkg_gen=3") != nullptr);
    CHECK(FormatStructuredDiagnostic(raw, nullptr, 64u) == 0u);
    CHECK(FormatStructuredDiagnostic(raw, buf, 0u) == 0u);
    char one[1]{'x'};
    CHECK(FormatStructuredDiagnostic(raw, one, sizeof(one)) == 0u && one[0] == '\0');
    char tiny[8]{};
    const size_t tn = FormatStructuredDiagnostic(raw, tiny, sizeof(tiny));
    CHECK(tn < sizeof(tiny) && tiny[tn] == '\0');

    // UTF-8 multi-byte boundary truncation: 3-byte CJK char "\xE4\xB8\xAD" must not split mid-sequence.
    char utf8Dst[5]{}; // cap=5 -> max 4 content bytes; "ab" (2) + 3-byte char (3) = 5 -> must truncate to "ab" (2)
    nova::dascript::detail::CopyUtf8Bounded(utf8Dst, sizeof(utf8Dst), "ab\xE4\xB8\xAD");
    CHECK(strcmp(utf8Dst, "ab") == 0);

    // 2. Dev error history ring buffer wraparound (> kMaxDevErrorHistory = 16) and undersized/null query rejection.
    static constexpr const char* kPanicScript =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    panic(\"ring_err\")\n"
        "}\n";

    DasScriptHost2D host;
    CHECK(host.Initialize(alloc).IsOk());
    CHECK(host.LoadSource(StringView("ring.das"), StringView(kPanicScript)).IsOk());
    ScriptTickInput in{};
    ScriptTickOutput out{};
    for (uint32_t i = 0u; i < kMaxDevErrorHistory + 4u; ++i) {
        in.simTick = static_cast<uint64_t>(i + 1u);
        CHECK(host.Step(in, out).Code() == ErrorCode::InvalidState);
    }

    DevScriptInspectSnapshot snap{};
    CHECK(InspectHostDevSnapshot(host, snap));
    CHECK(snap.errorHistoryCount == kMaxDevErrorHistory && snap.totalErrorCount == kMaxDevErrorHistory + 4u);

    StructuredScriptDiagnostic smallHist[4]{};
    uint32_t outCount = 99u;
    CHECK(!QueryHostDevErrorHistory(host, Span<StructuredScriptDiagnostic>(smallHist, 4u), outCount));
    CHECK(outCount == 0u);
    CHECK(!QueryHostDevErrorHistory(host, Span<StructuredScriptDiagnostic>(nullptr, kMaxDevErrorHistory), outCount));
    CHECK(outCount == 0u);

    StructuredScriptDiagnostic fullHist[kMaxDevErrorHistory]{};
    CHECK(QueryHostDevErrorHistory(host, Span<StructuredScriptDiagnostic>(fullHist, kMaxDevErrorHistory), outCount));
    CHECK(outCount == kMaxDevErrorHistory);
    CHECK(fullHist[0].category == DiagnosticCategory::RuntimeException && fullHist[0].line == 5u);
    CHECK(fullHist[kMaxDevErrorHistory - 1u].category == DiagnosticCategory::RuntimeException &&
          fullHist[kMaxDevErrorHistory - 1u].line == 5u);

    ResetHostDevErrorHistory(host);
    CHECK(QueryHostDevErrorHistory(host, Span<StructuredScriptDiagnostic>(fullHist, kMaxDevErrorHistory), outCount));
    CHECK(outCount == 0u);
    host.Shutdown();

    printf("PASS ERG-DIAG-RING sanitize=1 utf8_trunc=1 ring_wrap=20->16\n");
    return true;
}

bool TestNanoContractHeaderGuards() noexcept {
    using namespace nova::c20_nano;

    size_t payloadBytes = 999u;
    CHECK(TryCheckedFieldPayloadBytes(0u, payloadBytes) && payloadBytes == 0u);
    CHECK(TryCheckedFieldPayloadBytes(16u, payloadBytes) && payloadBytes == 256u);
    CHECK(!TryCheckedFieldPayloadBytes(17u, payloadBytes) && payloadBytes == 0u);
    CHECK(!TryCheckedFieldPayloadBytes(UINT32_MAX, payloadBytes) && payloadBytes == 0u);

    ScriptFieldKV buf16[kNanoMaxScriptFields]{};
    ScriptFieldKV buf15[15]{};
    CHECK(HasExportBufferCapacity(Span<ScriptFieldKV>(buf16, 16u), 16u));
    CHECK(!HasExportBufferCapacity(Span<ScriptFieldKV>(buf15, 15u), 16u));
    CHECK(!HasExportBufferCapacity(Span<ScriptFieldKV>(buf16, 16u), 17u));
    CHECK(!HasExportBufferCapacity(nullptr, 16u, 1u));
    CHECK(HasExportBufferCapacity(nullptr, 0u, 0u));
    CHECK(!HasExportBufferCapacity(Span<ScriptFieldKV>(nullptr, 16u), 1u));
    CHECK(HasExportBufferCapacity(Span<ScriptFieldKV>(nullptr, 0u), 0u));

    const ScriptFieldKV uniqueFields[3] = {{1u, 10}, {2u, 20}, {3u, 30}};
    const ScriptFieldKV dupFields[3] = {{1u, 10}, {2u, 20}, {1u, 30}};
    const ScriptFieldKV seventeenFields[17]{};
    CHECK(ValidateImportFieldSpan(Span<const ScriptFieldKV>(uniqueFields, 3u)) == ErrorCode::Ok);
    CHECK(ValidateImportFieldSpan(Span<const ScriptFieldKV>(nullptr, 0u)) == ErrorCode::Ok);
    CHECK(ValidateImportFieldBuffer(nullptr, 0u) == ErrorCode::Ok);
    CHECK(ValidateImportFieldBuffer(nullptr, 1u) == ErrorCode::InvalidArgument);
    CHECK(ValidateImportFieldBuffer(nullptr, 17u) == ErrorCode::OutOfCapacity);
    CHECK(ValidateImportFieldSpan(Span<const ScriptFieldKV>(dupFields, 3u)) == ErrorCode::AlreadyExists);
    CHECK(ValidateImportFieldSpan(Span<const ScriptFieldKV>(seventeenFields, 17u)) == ErrorCode::OutOfCapacity);

    const float nanVal = NAN;
    const float infVal = INFINITY;
    CHECK(SanitizeNanoSpeedMultiplier(nanVal) == kNanoDefaultSpeedMultiplier);
    CHECK(SanitizeNanoSpeedMultiplier(infVal) == kNanoDefaultSpeedMultiplier);
    CHECK(SanitizeNanoSpeedMultiplier(-infVal) == kNanoDefaultSpeedMultiplier);
    CHECK(SanitizeNanoSpeedMultiplier(0.0f) == kNanoDefaultSpeedMultiplier);
    CHECK(SanitizeNanoSpeedMultiplier(2.5f) == 2.5f);
    CHECK(SanitizeNanoSpeedMultiplier(10.0f) == 10.0f);
    CHECK(SanitizeNanoSpeedMultiplier(10.1f) == kNanoDefaultSpeedMultiplier);

    uint32_t nextVer = 99u;
    CHECK(!TryCheckedNextVersion(0u, nextVer) && nextVer == 0u);
    CHECK(TryCheckedNextVersion(1u, nextVer) && nextVer == 2u);
    CHECK(!TryCheckedNextVersion(UINT32_MAX, nextVer) && nextVer == 0u);

    uint32_t nextFail = 0u;
    CHECK(TryCheckedNextFailureCount(0u, nextFail) && nextFail == 1u);
    CHECK(!TryCheckedNextFailureCount(UINT32_MAX, nextFail) && nextFail == UINT32_MAX);

    const NanoVersionToken t0{0u};
    const NanoVersionToken t1{1u};
    CHECK(!t0.IsValid() && !t0.MatchesActive(1u));
    CHECK(t1.IsValid() && t1.MatchesActive(1u) && !t1.MatchesActive(0u) && !t1.MatchesActive(2u));

    printf("PASS ERG-NANO-HDR bounds=1 overflow=1 dup_null=1 speed_nan=1 stale_token=1\n");
    return true;
}

} // namespace

int main() {
    HeapAllocator heap;
    const bool ok = TestHost2DStructuredDiagnostics(heap.Context()) &&
                    TestHost2DStatePreservingAndRollback(heap.Context()) &&
                    TestHost2DDevWatchAndInspect(heap.Context()) &&
                    TestReloadSessionPermissionsAndDevInspect(heap.Context()) &&
                    TestReloadSessionC19SchemaEvolutionAndAliasMigration(heap.Context()) &&
                    TestHost2DAliasMigrationAndRollback(heap.Context()) &&
                    TestRuntimeLeaseEpochAndShutdownReinit(heap.Context()) &&
                    TestInvalidAndOversizedSourceRejection(heap.Context()) &&
                    TestDiagnosticSanitizationAndDevHistoryRing(heap.Context()) &&
                    TestNanoContractHeaderGuards();
    const bool clean = heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u &&
                       heap.InvalidDeallocationCount() == 0u && heap.CrossContextDeallocationCount() == 0u;
    printf("ergonomics_checks=%u active=%llu bytes=%llu clean=%d\n", g_checks,
           static_cast<unsigned long long>(heap.ActiveCount()),
           static_cast<unsigned long long>(heap.ActiveBytes()), clean ? 1 : 0);
    return (ok && clean) ? 0 : 1;
}
