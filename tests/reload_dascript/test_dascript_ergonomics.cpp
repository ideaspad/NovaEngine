// C20/C21 daScript diagnostics, state-preserving hot-reload, rollback, and dev watch/inspect regression tests.
// Pure Foundation consumer: zero daScript headers, zero STL, zero exceptions (ADR-0012).

#include "dascript_diagnostics.hpp"
#include "dascript_reload.hpp"
#include "script_host_2d.hpp"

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

} // namespace

int main() {
    HeapAllocator heap;
    const bool ok = TestHost2DStructuredDiagnostics(heap.Context()) &&
                    TestHost2DStatePreservingAndRollback(heap.Context()) &&
                    TestHost2DDevWatchAndInspect(heap.Context()) &&
                    TestReloadSessionPermissionsAndDevInspect(heap.Context());
    const bool clean = heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u &&
                       heap.InvalidDeallocationCount() == 0u && heap.CrossContextDeallocationCount() == 0u;
    printf("ergonomics_checks=%u active=%llu bytes=%llu clean=%d\n", g_checks,
           static_cast<unsigned long long>(heap.ActiveCount()),
           static_cast<unsigned long long>(heap.ActiveBytes()), clean ? 1 : 0);
    return (ok && clean) ? 0 : 1;
}
