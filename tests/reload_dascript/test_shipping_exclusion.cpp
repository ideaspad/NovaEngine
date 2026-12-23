// Shipping-profile verification for daScript bridges (compiled with -DNOVA_SHIPPING=1).
// Verifies:
// 1. NOVA_DASCRIPT_DEV_INSPECT is strictly 0 under NOVA_SHIPPING=1.
// 2. Core structured diagnostics and state-preserving transactional hot-reload still function.
// 3. Zero dev watch/inspection symbols are referenced or emitted (audited via llvm-nm + linker map).

#include "dascript_diagnostics.hpp"
#include "dascript_reload.hpp"
#include "script_host_2d.hpp"

#include <stdio.h>
#include <string.h>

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
    static constexpr const char* kHostV1 =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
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

    DasScriptHost2D host;
    CHECK(host.Initialize(alloc).IsOk());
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

    // Syntax error still yields structured diagnostic in Shipping with lkg_gen=1.
    CHECK(host.TryReload(StringView("ship_bad.das"), StringView("options gen2\ndef bad(\n")).IsErr());
    StructuredScriptDiagnostic sd{};
    CHECK(QueryHostDiagnostic(host, sd));
    CHECK(sd.category == DiagnosticCategory::Syntax && sd.line == 2u && sd.lastKnownGoodGeneration == 1u);

    // Compatible reload preserves field 7 (15) and adds default field 10 (20).
    ScriptFieldSchemaDesc s2 = s1;
    s2.fieldCount = 2u;
    s2.fields[1] = ScriptFieldDesc{10u, 0x101u, 20, kRw};
    CHECK(host.PrepareReloadWithSchema(StringView("ship_v2.das"), StringView(kHostV2), s2).IsOk());
    CHECK(host.CommitPreparedReload().IsOk() && host.ProgramGeneration() == 2u);
    in.simTick = 2u;
    CHECK(host.Step(in, out).IsOk());
    ScriptFieldKV exported[kMaxScriptFields]{};
    uint32_t count = 0u;
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk() && count == 2u);
    CHECK(exported[0].fieldId == 7u && exported[0].value == 35);
    host.Shutdown();

    // ReloadSession Shipping check including C19 alias rename hot-reload & additive hydration.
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
        "    define_int_named(layout, 7ul, 257ul, \"health\", 4l, rw)\n"
        "    define_field_alias(layout, 7ul, \"hp\")\n"
        "    define_int_named(layout, 8ul, 257ul, \"shield\", 15l, rw)\n"
        "}\n"
        "[export]\n"
        "def click(var draft : ReloadState; delta : int) : int {\n"
        "    let v = read_int_by_name(draft, \"health\") + read_int_by_name(draft, \"shield\") + int64(delta)\n"
        "    write_int_by_name(draft, \"health\", v)\n"
        "    return int(v)\n"
        "}\n";

    ReloadSession session(alloc);
    ReloadDiagnostic rdiag{};
    const DaScriptSource src[] = {
        {11u, 1011u, "res://ship_sess.das", kSessV1, nullptr, CompatibilityPolicy::StrictAliasRequired}};
    DaScriptReloadFactory fac(alloc, session, {src, 1});
    CHECK(fac.Register(11u, rdiag).IsOk());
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
    CHECK(session.CommitPrepared(1u, &rdiag).IsOk());
    auto resV2 = session.Call(inst.Value(), kDaScriptClick, 2, &rdiag);
    CHECK(resV2.IsOk() && resV2.Value() == 27); // preserved 10 + hydrated shield 15 + delta 2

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
