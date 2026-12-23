#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mock_c99_lang.h"
#include "nova_extension_reload.h"

namespace nova_c21_tests {

struct PluginMockTracker {
    const char* id = nullptr;
    uint32_t entryCalls = 0u;
    uint32_t releaseCalls = 0u;
    uint32_t observedAbiMinor = 0u;
    uint32_t observedHostFeatures = 0u;
    bool failEntry = false;
    uint32_t* loadLog = nullptr;
    uint32_t* loadLogCount = nullptr;
    uint32_t* unloadLog = nullptr;
    uint32_t* unloadLogCount = nullptr;
    uint32_t tag = 0u;
};

static NovaLanguageTableV1 MakeSimpleTable(const char* name, uint32_t abiMinor, void* userData,
                                           NovaLanguageCreateFn createFn, NovaLanguageDestroyFn destroyFn,
                                           NovaLanguageSnapshotFn snapshotFn, NovaLanguageRestoreFn restoreFn) {
    NovaLanguageTableV1 t;
    memset(&t, 0, sizeof(t));
    t.struct_size = static_cast<uint32_t>(sizeof(NovaLanguageTableV1));
    t.abi_major = NOVA_EXT_ABI_MAJOR;
    t.abi_minor = abiMinor;
    t.capabilities = NOVA_LANG_CAP_HOT_RELOAD | NOVA_LANG_CAP_STATE_MIGRATION;
    t.language_name = name;
    t.language_name_len = static_cast<uint32_t>(strlen(name));
    t.extension = "ext";
    t.extension_len = 3u;
    t.user_data = userData;
    t.create = createFn;
    t.destroy = destroyFn;
    t.call = [](void*, void*, const char*, uint32_t, const NovaValue*, uint32_t, NovaValue*) -> int32_t {
        return NOVA_EXT_OK;
    };
    t.get = [](void*, void*, const char*, uint32_t, NovaValue*) -> int32_t { return NOVA_EXT_OK; };
    t.set = [](void*, void*, const char*, uint32_t, const NovaValue*) -> int32_t { return NOVA_EXT_OK; };
    t.snapshot = snapshotFn;
    t.restore = restoreFn;
    return t;
}

static void* DummyCreate(void*) {
    static int kDummyObj = 1;
    return &kDummyObj;
}
static void DummyDestroy(void*, void*) {}
static int32_t DummySnapshot(void*, void*, uint8_t* out, uint32_t cap, uint32_t* written) {
    if (written != nullptr) {
        *written = 1u;
    }
    if (out == nullptr || cap < 1u) {
        return NOVA_EXT_ERR_BUFFER_TOO_SMALL;
    }
    out[0] = 0x5Au;
    return NOVA_EXT_OK;
}
static int32_t DummyRestore(void*, void*, const uint8_t*, uint32_t) { return NOVA_EXT_OK; }

static PluginMockTracker g_negPlugin{};

static int32_t NegotiatedMinorPluginEntry(const NovaExtensionInitInfo* info) {
    g_negPlugin.entryCalls += 1u;
    g_negPlugin.observedAbiMinor = info->abi_minor;
    g_negPlugin.observedHostFeatures = info->host_features;
    NovaLanguageRegisterFn regFn =
            reinterpret_cast<NovaLanguageRegisterFn>(info->get_proc_address("nova_language_register_v1"));
    if (regFn == nullptr) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    NovaLanguageTableV1 tbl = MakeSimpleTable("minor-negotiated", info->abi_minor, &g_negPlugin, DummyCreate,
                                              DummyDestroy, DummySnapshot, DummyRestore);
    return regFn(info->library_token, &tbl);
}

/* 5 distinct static plugin slots for multi-plugin dependency graph tests. */
static PluginMockTracker g_graphTrackers[5]{};

template <uint32_t kSlot>
int32_t GraphPluginEntry(const NovaExtensionInitInfo* info) {
    PluginMockTracker& tr = g_graphTrackers[kSlot];
    tr.entryCalls += 1u;
    tr.observedAbiMinor = info->abi_minor;
    tr.observedHostFeatures = info->host_features;
    if (tr.loadLog != nullptr && tr.loadLogCount != nullptr) {
        tr.loadLog[*tr.loadLogCount] = tr.tag;
        *tr.loadLogCount += 1u;
    }
    if (tr.failEntry) {
        NovaReportErrorFn rep =
                reinterpret_cast<NovaReportErrorFn>(info->get_proc_address("nova_report_error_v1"));
        if (rep != nullptr) {
            (void)rep(info->library_token, "injected graph entry failure", 28u, NOVA_EXT_ERR_INVALID_STATE);
        }
        return NOVA_EXT_ERR_INVALID_STATE;
    }
    NovaLanguageRegisterFn regFn =
            reinterpret_cast<NovaLanguageRegisterFn>(info->get_proc_address("nova_language_register_v1"));
    if (regFn == nullptr) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    NovaLanguageTableV1 tbl = MakeSimpleTable(tr.id, info->abi_minor, &tr, DummyCreate, DummyDestroy,
                                              DummySnapshot, DummyRestore);
    return regFn(info->library_token, &tbl);
}

static int32_t GraphPluginRelease(void* lib) {
    PluginMockTracker* tr = static_cast<PluginMockTracker*>(lib);
    if (tr == nullptr) {
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }
    tr->releaseCalls += 1u;
    if (tr->unloadLog != nullptr && tr->unloadLogCount != nullptr) {
        tr->unloadLog[*tr->unloadLogCount] = tr->tag;
        *tr->unloadLogCount += 1u;
    }
    return NOVA_EXT_OK;
}

/* Isolated v2 failing-import plugin to verify atomic rollback & zero leaks. */
struct FailingV2Audit {
    NovaExtensionToken* token = nullptr;
    NovaExtensionHost* host = nullptr;
    uint32_t created = 0u;
    uint32_t destroyedOrder = 0u;
    uint32_t restoreAttempts = 0u;
    uint32_t failOnRestoreIndex = 1u; /* 0-indexed restore call that fails */
    uint32_t releases = 0u;
    bool cleanOnRelease = false;
    uint32_t observedHostFeatures = 0u;
};

static FailingV2Audit g_failV2{};

static void* FailV2Create(void* userData) {
    FailingV2Audit* audit = static_cast<FailingV2Audit*>(userData);
    void* mem = nullptr;
    if (nova_alloc_v1(audit->token, 19u, sizeof(uint32_t), 4u, &mem) != NOVA_EXT_OK) {
        return nullptr;
    }
    *static_cast<uint32_t*>(mem) = ++audit->created;
    return mem;
}

static void FailV2Destroy(void* instance, void* userData) {
    FailingV2Audit* audit = static_cast<FailingV2Audit*>(userData);
    if (instance == nullptr || audit == nullptr) {
        return;
    }
    audit->destroyedOrder = audit->destroyedOrder * 10u + *static_cast<uint32_t*>(instance);
    (void)nova_free_v1(audit->token, 19u, instance);
}

static int32_t FailV2Restore(void*, void* userData, const uint8_t*, uint32_t) {
    FailingV2Audit* audit = static_cast<FailingV2Audit*>(userData);
    const uint32_t attempt = audit->restoreAttempts++;
    if (attempt == audit->failOnRestoreIndex) {
        (void)nova_report_error_v1(audit->token, "v2 schema mismatch on instance", 30u,
                                   NOVA_EXT_ERR_INVALID_ENCODING);
        return NOVA_EXT_ERR_INVALID_ENCODING;
    }
    return NOVA_EXT_OK;
}

static int32_t FailV2Entry(const NovaExtensionInitInfo* info) {
    g_failV2.token = static_cast<NovaExtensionToken*>(info->library_token);
    g_failV2.host = g_failV2.token->host;
    g_failV2.observedHostFeatures = info->host_features;
    NovaLanguageRegisterFn regFn =
            reinterpret_cast<NovaLanguageRegisterFn>(info->get_proc_address("nova_language_register_v1"));
    if (regFn == nullptr) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    /* Allocate a module-scoped buffer to verify rollback frees orphan v2 allocations too. */
    void* moduleScratch = nullptr;
    if (nova_alloc_v1(g_failV2.token, 19u, 64u, 8u, &moduleScratch) != NOVA_EXT_OK) {
        return NOVA_EXT_ERR_OUT_OF_MEMORY;
    }
    NovaLanguageTableV1 tbl = MakeSimpleTable(NOVA_MOCK_LANGUAGE_NAME, info->abi_minor, &g_failV2,
                                              FailV2Create, FailV2Destroy, DummySnapshot, FailV2Restore);
    return regFn(info->library_token, &tbl);
}

static int32_t FailV2Release(void* lib) {
    FailingV2Audit* audit = static_cast<FailingV2Audit*>(lib);
    audit->releases += 1u;
    audit->cleanOnRelease = audit->host != nullptr && audit->host->active_token == nullptr &&
                            audit->host->registered_count == 0u &&
                            audit->host->active_alloc_count == 0u &&
                            audit->host->active_alloc_bytes == 0u;
    audit->host = nullptr;
    audit->token = nullptr;
    return NOVA_EXT_OK;
}

struct MockHandleAudit {
    uint32_t releases = 0u;
};

static int32_t MockHandleRelease(void* lib) {
    MockHandleAudit* audit = static_cast<MockHandleAudit*>(lib);
    if (audit != nullptr) {
        audit->releases += 1u;
    }
    return NOVA_EXT_OK;
}

struct ExportFailHookState {
    uint32_t failInstanceIndex = 1u;
    uint32_t calls = 0u;
};

static int32_t FailingExportHook(const NovaLanguageTableV1* v1Table, void* v1Instance, const char*, uint32_t,
                                 uint8_t* outBytes, uint32_t outCap, uint32_t* outWritten, void* userData) {
    ExportFailHookState* st = static_cast<ExportFailHookState*>(userData);
    /* Size query on the target instance fails immediately. */
    if (outBytes == nullptr) {
        if (st->calls == st->failInstanceIndex) {
            return NOVA_EXT_ERR_INVALID_STATE;
        }
        st->calls += 1u;
    }
    return v1Table->snapshot(v1Instance, v1Table->user_data, outBytes, outCap, outWritten);
}

struct CustomImportTransformState {
    uint32_t importCalls = 0u;
    int64_t extraBonus = 50;
};

static int32_t CustomImportHook(const NovaLanguageTableV1* v2Table, void* v2Instance, const char*, uint32_t,
                                const uint8_t* bytes, uint32_t byteCount, void* userData) {
    CustomImportTransformState* st = static_cast<CustomImportTransformState*>(userData);
    int32_t rc = v2Table->restore(v2Instance, v2Table->user_data, bytes, byteCount);
    if (rc != NOVA_EXT_OK) {
        return rc;
    }
    st->importCalls += 1u;
    NovaValue bonusVal;
    memset(&bonusVal, 0, sizeof(bonusVal));
    bonusVal.kind = NOVA_VALUE_KIND_INT64;
    bonusVal.int_value = 100 + st->extraBonus;
    return v2Table->set(v2Instance, v2Table->user_data, "bonus", 5u, &bonusVal);
}

static NovaPluginContract MakeContract(uint32_t minMaj, uint32_t minMin, uint32_t maxMaj, uint32_t maxMin,
                                       uint32_t reqCaps, uint32_t optFeats) {
    NovaPluginContract c;
    memset(&c, 0, sizeof(c));
    c.struct_size = static_cast<uint32_t>(sizeof(NovaPluginContract));
    c.min_host_abi.major = minMaj;
    c.min_host_abi.minor = minMin;
    c.max_host_abi.major = maxMaj;
    c.max_host_abi.minor = maxMin;
    c.required_capabilities = reqCaps;
    c.optional_features = optFeats;
    return c;
}

static NovaExtensionHostProfile MakeHostProfile(uint32_t maj, uint32_t min, uint32_t caps, uint32_t optFeats) {
    NovaExtensionHostProfile p;
    memset(&p, 0, sizeof(p));
    p.struct_size = static_cast<uint32_t>(sizeof(NovaExtensionHostProfile));
    p.host_abi.major = maj;
    p.host_abi.minor = min;
    p.host_capabilities = caps;
    p.optional_features = optFeats;
    return p;
}

template <typename TestCtx>
void RunAbiRangeAndCapabilityNegotiation(TestCtx& context) {
    NovaExtensionHostProfile defaultProfile{};
    NovaExtensionHost_FillDefaultProfile(&defaultProfile);
    NOVA_EXT_CHECK(context, defaultProfile.struct_size == sizeof(NovaExtensionHostProfile));
    NOVA_EXT_CHECK(context, defaultProfile.host_abi.major == NOVA_EXT_ABI_MAJOR &&
                                    defaultProfile.host_abi.minor == NOVA_EXT_ABI_MINOR);
    NOVA_EXT_CHECK(context, (defaultProfile.host_capabilities & NOVA_HOST_CAP_TRANSACTIONAL_UPGRADE) != 0u);

    /* 1. Compatible minor upgrades succeed and intersect optional features. */
    const NovaExtensionHostProfile host12 = MakeHostProfile(
            1u, 2u, NOVA_HOST_CAP_DEFAULT_MASK | NOVA_HOST_CAP_TELEMETRY,
            NOVA_EXT_OPT_FEAT_ZERO_COPY_SNAPSHOT | NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS |
                    NOVA_EXT_OPT_FEAT_STRICT_SANDBOX);
    const NovaPluginContract compatPlugin = MakeContract(
            1u, 0u, 1u, 3u, NOVA_HOST_CAP_LANGUAGE_REGISTRY | NOVA_HOST_CAP_STATE_MIGRATION,
            NOVA_EXT_OPT_FEAT_STRICT_SANDBOX | NOVA_EXT_OPT_FEAT_INCREMENTAL_IMPORT);
    NovaNegotiationResult res{};
    NOVA_EXT_CHECK(context, NovaExtension_NegotiateContract(&host12, &compatPlugin, &res) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, res.status == NOVA_EXT_OK && res.negotiated_abi.major == 1u &&
                                    res.negotiated_abi.minor == 2u);
    NOVA_EXT_CHECK(context, res.missing_capabilities == 0u);
    NOVA_EXT_CHECK(context, res.negotiated_optional_features == NOVA_EXT_OPT_FEAT_STRICT_SANDBOX);

    /* Exact boundary matches [1.2, 1.2] and [1.0, 1.2] succeed. */
    const NovaPluginContract exactPlugin = MakeContract(1u, 2u, 1u, 2u, NOVA_HOST_CAP_DEFAULT_MASK, 0u);
    NOVA_EXT_CHECK(context, NovaExtension_NegotiateContract(&host12, &exactPlugin, &res) == NOVA_EXT_OK);

    /* 2. Incompatible major version deterministically rejected. */
    const NovaPluginContract major2Plugin = MakeContract(2u, 0u, 2u, 1u, NOVA_HOST_CAP_LANGUAGE_REGISTRY, 0u);
    NOVA_EXT_CHECK(context, NovaExtension_NegotiateContract(&host12, &major2Plugin, &res) ==
                                    NOVA_EXT_ERR_ABI_MAJOR_MISMATCH);
    NOVA_EXT_CHECK(context, res.status == NOVA_EXT_ERR_ABI_MAJOR_MISMATCH &&
                                    strstr(res.diagnostic, "ABI major mismatch") != nullptr);

    const NovaExtensionHostProfile host20 = MakeHostProfile(2u, 0u, NOVA_HOST_CAP_DEFAULT_MASK, 0u);
    NOVA_EXT_CHECK(context, NovaExtension_NegotiateContract(&host20, &compatPlugin, &res) ==
                                    NOVA_EXT_ERR_ABI_MAJOR_MISMATCH);

    /* 3. Out-of-range minor version deterministically rejected. */
    const NovaPluginContract needs13Plugin = MakeContract(1u, 3u, 1u, 5u, NOVA_HOST_CAP_LANGUAGE_REGISTRY, 0u);
    NOVA_EXT_CHECK(context, NovaExtension_NegotiateContract(&host12, &needs13Plugin, &res) ==
                                    NOVA_EXT_ERR_ABI_RANGE_UNSUPPORTED);
    NOVA_EXT_CHECK(context, strstr(res.diagnostic, "outside supported plugin range") != nullptr);

    const NovaPluginContract max11Plugin = MakeContract(1u, 0u, 1u, 1u, NOVA_HOST_CAP_LANGUAGE_REGISTRY, 0u);
    NOVA_EXT_CHECK(context, NovaExtension_NegotiateContract(&host12, &max11Plugin, &res) ==
                                    NOVA_EXT_ERR_ABI_RANGE_UNSUPPORTED);

    /* 4. Reversed range & short structs rejected. */
    const NovaPluginContract reversed = MakeContract(1u, 4u, 1u, 2u, 0u, 0u);
    NOVA_EXT_CHECK(context, NovaExtension_NegotiateContract(&host12, &reversed, &res) ==
                                    NOVA_EXT_ERR_INVALID_ARGUMENT);
    NovaPluginContract shortContract = compatPlugin;
    shortContract.struct_size = static_cast<uint32_t>(NOVA_PLUGIN_CONTRACT_REQUIRED_SIZE - 4u);
    NOVA_EXT_CHECK(context, NovaExtension_NegotiateContract(&host12, &shortContract, &res) ==
                                    NOVA_EXT_ERR_SHORT_STRUCT);
    NovaExtensionHostProfile shortProfile = host12;
    shortProfile.struct_size = static_cast<uint32_t>(NOVA_EXT_HOST_PROFILE_REQUIRED_SIZE - 4u);
    NOVA_EXT_CHECK(context, NovaExtension_NegotiateContract(&shortProfile, &compatPlugin, &res) ==
                                    NOVA_EXT_ERR_SHORT_STRUCT);

    /* 5. Missing required capability bitmask deterministically rejected with exact missing mask. */
    const NovaPluginContract needsFence = MakeContract(
            1u, 0u, 1u, 3u, NOVA_HOST_CAP_LANGUAGE_REGISTRY | NOVA_HOST_CAP_ASYNC_FENCE | NOVA_HOST_CAP_TELEMETRY,
            0u);
    const NovaExtensionHostProfile hostNoFence = MakeHostProfile(1u, 2u, NOVA_HOST_CAP_DEFAULT_MASK, 0u);
    NOVA_EXT_CHECK(context, NovaExtension_NegotiateContract(&hostNoFence, &needsFence, &res) ==
                                    NOVA_EXT_ERR_CAPABILITY_MISSING);
    NOVA_EXT_CHECK(context, res.missing_capabilities == (NOVA_HOST_CAP_ASYNC_FENCE | NOVA_HOST_CAP_TELEMETRY));
    NOVA_EXT_CHECK(context, strstr(res.diagnostic, "missing required host capabilities") != nullptr);

    /* 6. Live InvokeEntryNegotiated: compatible minor 1.2 registers table with abi_minor=2 & negotiated features. */
    NovaExtensionHost* host = static_cast<NovaExtensionHost*>(calloc(1u, sizeof(NovaExtensionHost)));
    NOVA_EXT_CHECK(context, host != nullptr);
    if (host == nullptr) {
        return;
    }
    NovaExtensionHost_Init(host);
    NovaExtensionToken token{};
    NOVA_EXT_CHECK(context, NovaExtensionHost_IssueToken(host, &token) == &token);
    NovaExtensionInitInfo info{};
    NovaExtensionHost_FillInitInfo(host, &token, &info);

    /* Missing capability rejects BEFORE calling entry. */
    g_negPlugin = {};
    NOVA_EXT_CHECK(context, NovaExtensionHost_InvokeEntryNegotiated(host, &info, &hostNoFence, &needsFence,
                                                                    &NegotiatedMinorPluginEntry, &res) ==
                                    NOVA_EXT_ERR_CAPABILITY_MISSING);
    NOVA_EXT_CHECK(context, g_negPlugin.entryCalls == 0u && host->registered_count == 0u);
    NOVA_EXT_CHECK(context, strstr(NovaExtensionHost_Diagnostic(host), "missing required host capabilities") != nullptr);

    /* Compatible minor 1.2 succeeds and passes negotiated abi_minor=2 & host_features. */
    g_negPlugin = {};
    NOVA_EXT_CHECK(context, NovaExtensionHost_InvokeEntryNegotiated(host, &info, &host12, &compatPlugin,
                                                                    &NegotiatedMinorPluginEntry, &res) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, g_negPlugin.entryCalls == 1u && g_negPlugin.observedAbiMinor == 2u &&
                                    g_negPlugin.observedHostFeatures == NOVA_EXT_OPT_FEAT_STRICT_SANDBOX);
    const NovaLanguageTableV1* tbl = NovaExtensionHost_FindLanguage(host, "minor-negotiated", 16u);
    NOVA_EXT_CHECK(context, tbl != nullptr && tbl->abi_minor == 2u);
    NOVA_EXT_CHECK(context, NovaExtensionHost_UnregisterLanguage(host, "minor-negotiated", 16u) == NOVA_EXT_OK);
    NovaExtensionHost_RevokeToken(host, &token);
    free(host);
}

static NovaPluginDescriptor MakeGraphDesc(const char* id, uint32_t verMaj, uint32_t verMin,
                                          const NovaPluginDependency* deps, uint32_t depCount,
                                          NovaExtensionEntryFn entry, void* lib,
                                          const NovaExtensionIdentity& identity,
                                          const NovaPluginContract& contract) {
    NovaPluginDescriptor d;
    memset(&d, 0, sizeof(d));
    d.struct_size = static_cast<uint32_t>(sizeof(NovaPluginDescriptor));
    d.plugin_id = id;
    d.plugin_id_len = static_cast<uint32_t>(strlen(id));
    d.plugin_version.major = verMaj;
    d.plugin_version.minor = verMin;
    d.contract = contract;
    d.image.entry = entry;
    d.image.identity = identity;
    d.image.library = lib;
    d.image.release = &GraphPluginRelease;
    d.dependencies = deps;
    d.dependency_count = depCount;
    return d;
}

template <typename TestCtx>
void RunDependencyGraphAndManagerLifecycle(TestCtx& context) {
    const NovaExtensionIdentity id12{1u, 2u, 1u, "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"};
    const NovaExtensionHostProfile host12 = MakeHostProfile(
            1u, 2u, NOVA_HOST_CAP_DEFAULT_MASK, NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS);
    const NovaPluginContract okContract = MakeContract(
            1u, 0u, 1u, 2u, NOVA_HOST_CAP_LANGUAGE_REGISTRY | NOVA_HOST_CAP_HOT_RELOAD,
            NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS);

    /* 1. Diamond + fan-in DAG in scrambled input order:
     * 0: app -> {physics, audio}
     * 1: ui -> {core, audio}
     * 2: physics -> {core}
     * 3: core -> {}
     * 4: audio -> {core} (duplicate dep edge tested too!)
     */
    const NovaPluginDependency appDeps[] = {{"physics", 7u, {1u, 0u}}, {"audio", 5u, {1u, 0u}}};
    const NovaPluginDependency uiDeps[] = {{"core", 4u, {1u, 0u}}, {"audio", 5u, {1u, 0u}}};
    const NovaPluginDependency physDeps[] = {{"core", 4u, {1u, 0u}}};
    const NovaPluginDependency audioDeps[] = {{"core", 4u, {1u, 0u}}, {"core", 4u, {1u, 0u}}};

    uint32_t loadLog[8] = {};
    uint32_t loadLogCount = 0u;
    uint32_t unloadLog[8] = {};
    uint32_t unloadLogCount = 0u;

    const char* kIds[5] = {"app", "ui", "physics", "core", "audio"};
    for (uint32_t i = 0u; i < 5u; ++i) {
        g_graphTrackers[i] = {};
        g_graphTrackers[i].id = kIds[i];
        g_graphTrackers[i].tag = i;
        g_graphTrackers[i].loadLog = loadLog;
        g_graphTrackers[i].loadLogCount = &loadLogCount;
        g_graphTrackers[i].unloadLog = unloadLog;
        g_graphTrackers[i].unloadLogCount = &unloadLogCount;
    }

    NovaPluginDescriptor dag[5] = {
            MakeGraphDesc("app", 1u, 0u, appDeps, 2u, &GraphPluginEntry<0>, &g_graphTrackers[0], id12, okContract),
            MakeGraphDesc("ui", 1u, 0u, uiDeps, 2u, &GraphPluginEntry<1>, &g_graphTrackers[1], id12, okContract),
            MakeGraphDesc("physics", 1u, 0u, physDeps, 1u, &GraphPluginEntry<2>, &g_graphTrackers[2], id12, okContract),
            MakeGraphDesc("core", 1u, 1u, nullptr, 0u, &GraphPluginEntry<3>, &g_graphTrackers[3], id12, okContract),
            MakeGraphDesc("audio", 1u, 0u, audioDeps, 2u, &GraphPluginEntry<4>, &g_graphTrackers[4], id12, okContract),
    };

    uint32_t loadOrder[5] = {};
    uint32_t unloadOrder[5] = {};
    char diag[NOVA_EXT_DIAGNOSTIC_CAPACITY] = {};
    NOVA_EXT_CHECK(context, NovaPluginGraph_ResolveLoadOrder(dag, 5u, loadOrder, diag, sizeof(diag)) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, NovaPluginGraph_ResolveUnloadOrder(dag, 5u, unloadOrder, diag, sizeof(diag)) ==
                                    NOVA_EXT_OK);
    /* Deterministic order: core(3) -> physics(2) -> audio(4) -> app(0) -> ui(1). */
    NOVA_EXT_CHECK(context, loadOrder[0] == 3u && loadOrder[1] == 2u && loadOrder[2] == 4u &&
                                    loadOrder[3] == 0u && loadOrder[4] == 1u);
    for (uint32_t i = 0u; i < 5u; ++i) {
        NOVA_EXT_CHECK(context, unloadOrder[i] == loadOrder[4u - i]);
    }

    /* 2. Missing dependency rejected with diagnostic. */
    const NovaPluginDependency missingDep[] = {{"ghost-plugin", 12u, {0u, 0u}}};
    NovaPluginDescriptor missingGraph[2] = {
            MakeGraphDesc("core", 1u, 0u, nullptr, 0u, &GraphPluginEntry<3>, &g_graphTrackers[3], id12, okContract),
            MakeGraphDesc("broken", 1u, 0u, missingDep, 1u, &GraphPluginEntry<0>, &g_graphTrackers[0], id12, okContract),
    };
    NOVA_EXT_CHECK(context, NovaPluginGraph_ResolveLoadOrder(missingGraph, 2u, loadOrder, diag, sizeof(diag)) ==
                                    NOVA_EXT_ERR_DEPENDENCY_MISSING);
    NOVA_EXT_CHECK(context, strstr(diag, "ghost-plugin") != nullptr);

    /* 3. Dependency minimum version mismatch rejected. */
    const NovaPluginDependency highMinVerDep[] = {{"core", 4u, {1u, 5u}}};
    NovaPluginDescriptor verMismatchGraph[2] = {
            MakeGraphDesc("core", 1u, 1u, nullptr, 0u, &GraphPluginEntry<3>, &g_graphTrackers[3], id12, okContract),
            MakeGraphDesc("app", 1u, 0u, highMinVerDep, 1u, &GraphPluginEntry<0>, &g_graphTrackers[0], id12, okContract),
    };
    NOVA_EXT_CHECK(context, NovaPluginGraph_ResolveLoadOrder(verMismatchGraph, 2u, loadOrder, diag, sizeof(diag)) ==
                                    NOVA_EXT_ERR_ABI_RANGE_UNSUPPORTED);

    /* 4. Self-dependency cycle rejected. */
    const NovaPluginDependency selfDep[] = {{"loop", 4u, {0u, 0u}}};
    NovaPluginDescriptor selfGraph[1] = {
            MakeGraphDesc("loop", 1u, 0u, selfDep, 1u, &GraphPluginEntry<0>, &g_graphTrackers[0], id12, okContract),
    };
    NOVA_EXT_CHECK(context, NovaPluginGraph_ResolveLoadOrder(selfGraph, 1u, loadOrder, diag, sizeof(diag)) ==
                                    NOVA_EXT_ERR_DEPENDENCY_CYCLE);

    /* 5. Multi-node cycle (a -> b -> c -> a) plus acyclic root rejected. */
    const NovaPluginDependency depB[] = {{"b", 1u, {0u, 0u}}};
    const NovaPluginDependency depC[] = {{"c", 1u, {0u, 0u}}};
    const NovaPluginDependency depA[] = {{"a", 1u, {0u, 0u}}};
    NovaPluginDescriptor cycleGraph[4] = {
            MakeGraphDesc("root", 1u, 0u, nullptr, 0u, &GraphPluginEntry<0>, &g_graphTrackers[0], id12, okContract),
            MakeGraphDesc("a", 1u, 0u, depB, 1u, &GraphPluginEntry<1>, &g_graphTrackers[1], id12, okContract),
            MakeGraphDesc("b", 1u, 0u, depC, 1u, &GraphPluginEntry<2>, &g_graphTrackers[2], id12, okContract),
            MakeGraphDesc("c", 1u, 0u, depA, 1u, &GraphPluginEntry<3>, &g_graphTrackers[3], id12, okContract),
    };
    NOVA_EXT_CHECK(context, NovaPluginGraph_ResolveLoadOrder(cycleGraph, 4u, loadOrder, diag, sizeof(diag)) ==
                                    NOVA_EXT_ERR_DEPENDENCY_CYCLE);
    NOVA_EXT_CHECK(context, strstr(diag, "dependency cycle") != nullptr);

    /* 6. Live NovaPluginManager topological load, dependency-in-use guard, and reverse-topological unload. */
    NovaPluginManager* manager = static_cast<NovaPluginManager*>(calloc(1u, sizeof(NovaPluginManager)));
    NOVA_EXT_CHECK(context, manager != nullptr);
    if (manager == nullptr) {
        return;
    }
    NOVA_EXT_CHECK(context, NovaPluginManager_Init(manager, &host12, &id12) == NOVA_EXT_OK);

    uint32_t actualLoadOrder[5] = {};
    uint32_t loadedCount = 0u;
    NOVA_EXT_CHECK(context, NovaPluginManager_LoadAll(manager, dag, 5u, actualLoadOrder, &loadedCount) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, loadedCount == 5u && loadLogCount == 5u);
    /* Actual C entry invocation order MUST match topological order: core(3), physics(2), audio(4), app(0), ui(1). */
    NOVA_EXT_CHECK(context, loadLog[0] == 3u && loadLog[1] == 2u && loadLog[2] == 4u &&
                                    loadLog[3] == 0u && loadLog[4] == 1u);
    NOVA_EXT_CHECK(context, NovaPluginManager_FindSlot(manager, "core", 4u) != nullptr);
    NOVA_EXT_CHECK(context, NovaPluginManager_FindSlot(manager, "missing", 7u) == nullptr);

    /* Unloading a dependency while dependents are still active is rejected with DEPENDENCY_IN_USE. */
    NOVA_EXT_CHECK(context, NovaPluginManager_UnloadOne(manager, "core", 4u) == NOVA_EXT_ERR_DEPENDENCY_IN_USE);
    NOVA_EXT_CHECK(context, strstr(NovaPluginManager_Diagnostic(manager), "still required") != nullptr);
    NOVA_EXT_CHECK(context, NovaPluginManager_UnloadOne(manager, "audio", 5u) == NOVA_EXT_ERR_DEPENDENCY_IN_USE);

    /* Leaf plugin ("ui") can be unloaded individually, then UnloadAll unloads the rest reverse-topologically! */
    NOVA_EXT_CHECK(context, NovaPluginManager_UnloadOne(manager, "ui", 2u) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, unloadLogCount == 1u && unloadLog[0] == 1u);

    uint32_t actualUnloadOrder[5] = {};
    uint32_t unloadedCount = 0u;
    NOVA_EXT_CHECK(context, NovaPluginManager_UnloadAll(manager, actualUnloadOrder, &unloadedCount) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, unloadedCount == 4u && unloadLogCount == 5u);
    /* Total release order: ui(1), app(0), audio(4), physics(2), core(3) == exact reverse of load order! */
    NOVA_EXT_CHECK(context, unloadLog[0] == 1u && unloadLog[1] == 0u && unloadLog[2] == 4u &&
                                    unloadLog[3] == 2u && unloadLog[4] == 3u);
    for (uint32_t i = 0u; i < 5u; ++i) {
        NOVA_EXT_CHECK(context, g_graphTrackers[i].releaseCalls == 1u);
    }

    /* 7. Atomic rollback when a mid-graph plugin fails entry during LoadAll: earlier plugins unload reverse-topologically! */
    loadLogCount = 0u;
    unloadLogCount = 0u;
    for (uint32_t i = 0u; i < 3u; ++i) {
        g_graphTrackers[i] = {};
        g_graphTrackers[i].id = kIds[i];
        g_graphTrackers[i].tag = i;
        g_graphTrackers[i].loadLog = loadLog;
        g_graphTrackers[i].loadLogCount = &loadLogCount;
        g_graphTrackers[i].unloadLog = unloadLog;
        g_graphTrackers[i].unloadLogCount = &unloadLogCount;
    }
    g_graphTrackers[0].failEntry = true; /* app(0) depends on physics(2) -> core(1 in this mini-graph) */
    const NovaPluginDependency p1Dep[] = {{"p0", 2u, {1u, 0u}}};
    const NovaPluginDependency p2Dep[] = {{"p1", 2u, {1u, 0u}}};
    g_graphTrackers[1].id = "p0";
    g_graphTrackers[2].id = "p1";
    g_graphTrackers[0].id = "p2";
    NovaPluginDescriptor rollbackGraph[3] = {
            MakeGraphDesc("p2", 1u, 0u, p2Dep, 1u, &GraphPluginEntry<0>, &g_graphTrackers[0], id12, okContract),
            MakeGraphDesc("p0", 1u, 0u, nullptr, 0u, &GraphPluginEntry<1>, &g_graphTrackers[1], id12, okContract),
            MakeGraphDesc("p1", 1u, 0u, p1Dep, 1u, &GraphPluginEntry<2>, &g_graphTrackers[2], id12, okContract),
    };
    NOVA_EXT_CHECK(context, NovaPluginManager_LoadAll(manager, rollbackGraph, 3u, actualLoadOrder, &loadedCount) ==
                                    NOVA_EXT_ERR_INVALID_STATE);
    NOVA_EXT_CHECK(context, loadedCount == 0u && manager->loaded_count == 0u && manager->plugin_count == 0u);
    /* Loaded p0(1), then p1(2), then p2(0) failed -> released p2(0), then rolled back p1(2), then p0(1)! */
    NOVA_EXT_CHECK(context, loadLogCount == 3u && loadLog[0] == 1u && loadLog[1] == 2u && loadLog[2] == 0u);
    NOVA_EXT_CHECK(context, unloadLogCount == 3u && unloadLog[0] == 0u && unloadLog[1] == 2u && unloadLog[2] == 1u);

    free(manager);
}

static NovaValue MakeIntVal(int64_t v) {
    NovaValue r;
    memset(&r, 0, sizeof(r));
    r.kind = NOVA_VALUE_KIND_INT64;
    r.int_value = v;
    return r;
}

static NovaValue MakeStrVal(const char* s) {
    NovaValue r;
    memset(&r, 0, sizeof(r));
    r.kind = NOVA_VALUE_KIND_STRING;
    r.string_data = s;
    r.string_length = static_cast<uint32_t>(strlen(s));
    return r;
}

template <typename TestCtx>
void RunTransactionalLiveUpgradeSuccessAndRollback(TestCtx& context) {
    const NovaExtensionIdentity id10{1u, 0u, 1u, "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"};
    const NovaExtensionIdentity id12{1u, 2u, 1u, "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"};
    const NovaExtensionHostProfile host12 = MakeHostProfile(
            1u, 2u, NOVA_HOST_CAP_DEFAULT_MASK,
            NOVA_EXT_OPT_FEAT_ZERO_COPY_SNAPSHOT | NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS);
    const NovaPluginContract v2Contract = MakeContract(
            1u, 0u, 1u, 3u,
            NOVA_HOST_CAP_LANGUAGE_REGISTRY | NOVA_HOST_CAP_STATE_MIGRATION | NOVA_HOST_CAP_TRANSACTIONAL_UPGRADE,
            NOVA_EXT_OPT_FEAT_ZERO_COPY_SNAPSHOT | NOVA_EXT_OPT_FEAT_INCREMENTAL_IMPORT);

    /* Load live v1 C99 mock plugin with 2 instances into slot. */
    NovaExtensionSlot slot{};
    MockHandleAudit v1Handle{};
    NovaExtensionImage v1Img{&nova_mock_extension_entry, id10, &v1Handle, &MockHandleRelease};
    NovaExtensionState initStates[2] = {
            {NOVA_MOCK_LANGUAGE_NAME, 8u, nullptr, 0u},
            {NOVA_MOCK_LANGUAGE_NAME, 8u, nullptr, 0u},
    };
    NOVA_EXT_CHECK(context, NovaExtension_Prepare(&slot, &id12, &v1Img, initStates, 2u, 10u) == NOVA_EXT_OK);
    NOVA_EXT_CHECK(context, NovaExtension_Stop(&slot) == NOVA_EXT_OK && NovaExtension_Publish(&slot, 10u) == NOVA_EXT_OK);
    const NovaExtensionGeneration* v1Gen = slot.active;
    NOVA_EXT_CHECK(context, v1Gen != nullptr && slot.revision == 1u);

    /* Populate distinct live state on both v1 instances. */
    {
        NovaExtensionLease l0{};
        NovaExtensionLease l1{};
        NOVA_EXT_CHECK(context, NovaExtension_Acquire(&slot, 0u, &l0) == NOVA_EXT_OK);
        NOVA_EXT_CHECK(context, NovaExtension_Acquire(&slot, 1u, &l1) == NOVA_EXT_OK);
        NovaValue out{};
        NovaValue delta42 = MakeIntVal(42);
        NovaValue nameHero = MakeStrVal("hero");
        NovaValue delta99 = MakeIntVal(99);
        NovaValue nameBoss = MakeStrVal("boss");
        NOVA_EXT_CHECK(context, l0.table->call(l0.instance, l0.table->user_data, "add_score", 9u, &delta42, 1u, &out) ==
                                        NOVA_EXT_OK);
        NOVA_EXT_CHECK(context, l0.table->set(l0.instance, l0.table->user_data, "name", 4u, &nameHero) == NOVA_EXT_OK);
        NOVA_EXT_CHECK(context, l1.table->call(l1.instance, l1.table->user_data, "add_score", 9u, &delta99, 1u, &out) ==
                                        NOVA_EXT_OK);
        NOVA_EXT_CHECK(context, l1.table->set(l1.instance, l1.table->user_data, "name", 4u, &nameBoss) == NOVA_EXT_OK);

        /* Failure Case A: Active lease on v1 blocks PrepareUpgrade without consuming candidate handle! */
        MockHandleAudit blockedV2Handle{};
        NovaExtensionImage blockedV2Img{&nova_mock_v2_extension_entry, id12, &blockedV2Handle, &MockHandleRelease};
        NovaUpgradeRequest blockedReq{};
        blockedReq.struct_size = static_cast<uint32_t>(sizeof(NovaUpgradeRequest));
        blockedReq.host_profile = &host12;
        blockedReq.host_identity = &id12;
        blockedReq.candidate_contract = &v2Contract;
        blockedReq.candidate_image = &blockedV2Img;
        blockedReq.baseline = 11u;
        NovaUpgradeResult blockedRes{};
        NOVA_EXT_CHECK(context, NovaExtension_ExecuteUpgrade(&slot, &blockedReq, &blockedRes) ==
                                        NOVA_EXT_ERR_INVALID_STATE);
        NOVA_EXT_CHECK(context, blockedRes.rolled_back == 1u && blockedV2Img.library == &blockedV2Handle &&
                                        blockedV2Handle.releases == 0u && !slot.stopped && slot.active == v1Gen);

        NOVA_EXT_CHECK(context, NovaExtension_Return(&l1) == NOVA_EXT_OK);
        NOVA_EXT_CHECK(context, NovaExtension_Return(&l0) == NOVA_EXT_OK);
    }

    /* Failure Case B: Incompatible v2 contract (missing capability) rejected before touching v1. */
    {
        const NovaPluginContract missingCapContract = MakeContract(
                1u, 0u, 1u, 2u, NOVA_HOST_CAP_LANGUAGE_REGISTRY | NOVA_HOST_CAP_ASYNC_FENCE, 0u);
        MockHandleAudit capV2Handle{};
        NovaExtensionImage capV2Img{&nova_mock_v2_extension_entry, id12, &capV2Handle, &MockHandleRelease};
        NovaUpgradeRequest capReq{};
        capReq.struct_size = static_cast<uint32_t>(sizeof(NovaUpgradeRequest));
        capReq.host_profile = &host12;
        capReq.host_identity = &id12;
        capReq.candidate_contract = &missingCapContract;
        capReq.candidate_image = &capV2Img;
        capReq.baseline = 12u;
        NovaUpgradeResult capRes{};
        NOVA_EXT_CHECK(context, NovaExtension_ExecuteUpgrade(&slot, &capReq, &capRes) ==
                                        NOVA_EXT_ERR_CAPABILITY_MISSING);
        NOVA_EXT_CHECK(context, capRes.rolled_back == 1u &&
                                        capRes.negotiation.missing_capabilities == NOVA_HOST_CAP_ASYNC_FENCE &&
                                        capV2Img.library == &capV2Handle && slot.active == v1Gen && !slot.stopped);
    }

    /* Failure Case C: State export failure on instance 1 rolls back cleanly, freeing snapshot 0 and resuming v1. */
    {
        ExportFailHookState exportState{1u, 0u};
        MockHandleAudit expV2Handle{};
        NovaExtensionImage expV2Img{&nova_mock_v2_extension_entry, id12, &expV2Handle, &MockHandleRelease};
        NovaUpgradeRequest expReq{};
        expReq.struct_size = static_cast<uint32_t>(sizeof(NovaUpgradeRequest));
        expReq.host_profile = &host12;
        expReq.host_identity = &id12;
        expReq.candidate_contract = &v2Contract;
        expReq.candidate_image = &expV2Img;
        expReq.baseline = 13u;
        expReq.export_state = &FailingExportHook;
        expReq.migration_user_data = &exportState;
        NovaUpgradeResult expRes{};
        NOVA_EXT_CHECK(context, NovaExtension_ExecuteUpgrade(&slot, &expReq, &expRes) ==
                                        NOVA_EXT_ERR_UPGRADE_EXPORT_FAILED);
        NOVA_EXT_CHECK(context, expRes.rolled_back == 1u && expRes.cause_status == NOVA_EXT_ERR_INVALID_STATE &&
                                        expV2Img.library == &expV2Handle && slot.active == v1Gen && !slot.stopped);
    }

    /* Failure Case D: Candidate v2 fails import_state on instance 1 (after instance 0 succeeded) ->
     * atomic rollback destroys both v2 instances in reverse order, frees orphan v2 allocs, releases v2 handle,
     * and leaves v1 100% live and uncorrupted! */
    {
        g_failV2 = {};
        g_failV2.failOnRestoreIndex = 1u;
        NovaExtensionImage failV2Img{&FailV2Entry, id12, &g_failV2, &FailV2Release};
        NovaUpgradeRequest failReq{};
        failReq.struct_size = static_cast<uint32_t>(sizeof(NovaUpgradeRequest));
        failReq.host_profile = &host12;
        failReq.host_identity = &id12;
        failReq.candidate_contract = &v2Contract;
        failReq.candidate_image = &failV2Img;
        failReq.baseline = 14u;
        NovaUpgradeResult failRes{};
        NOVA_EXT_CHECK(context, NovaExtension_ExecuteUpgrade(&slot, &failReq, &failRes) ==
                                        NOVA_EXT_ERR_UPGRADE_IMPORT_FAILED);
        NOVA_EXT_CHECK(context, failRes.rolled_back == 1u && failRes.final_phase == NOVA_UPGRADE_PHASE_ROLLED_BACK);
        NOVA_EXT_CHECK(context, failRes.cause_status == NOVA_EXT_ERR_INVALID_ENCODING);
        NOVA_EXT_CHECK(context, failRes.exported_count == 2u && failRes.imported_count == 1u);
        NOVA_EXT_CHECK(context, g_failV2.observedHostFeatures == NOVA_EXT_OPT_FEAT_ZERO_COPY_SNAPSHOT);
        /* v2 destroyed instance 2 then instance 1 (21), released handle cleanly, zero leaks! */
        NOVA_EXT_CHECK(context, g_failV2.created == 2u && g_failV2.destroyedOrder == 21u &&
                                        g_failV2.releases == 1u && g_failV2.cleanOnRelease);
        /* Slot MUST still be exact original v1 generation, unstopped, revision unchanged! */
        NOVA_EXT_CHECK(context, slot.active == v1Gen && slot.candidate == nullptr && slot.retired == nullptr &&
                                        !slot.stopped && slot.revision == 1u && v1Handle.releases == 0u);

        /* Prove v1 vtables & both instances still hold intact state and operate normally! */
        NovaExtensionLease l0{};
        NovaExtensionLease l1{};
        NovaValue val{};
        NOVA_EXT_CHECK(context, NovaExtension_Acquire(&slot, 0u, &l0) == NOVA_EXT_OK);
        NOVA_EXT_CHECK(context, NovaExtension_Acquire(&slot, 1u, &l1) == NOVA_EXT_OK);
        NOVA_EXT_CHECK(context, l0.table->get(l0.instance, l0.table->user_data, "score", 5u, &val) == NOVA_EXT_OK &&
                                        val.int_value == 42);
        NOVA_EXT_CHECK(context, l0.table->get(l0.instance, l0.table->user_data, "name", 4u, &val) == NOVA_EXT_OK &&
                                        val.string_length == 4u && memcmp(val.string_data, "hero", 4u) == 0);
        /* v1 does NOT have v2-only "version" property (proves vtable is still v1, never half-upgraded!). */
        NOVA_EXT_CHECK(context, l0.table->get(l0.instance, l0.table->user_data, "version", 7u, &val) ==
                                        NOVA_EXT_ERR_NOT_FOUND);
        NOVA_EXT_CHECK(context, l1.table->get(l1.instance, l1.table->user_data, "score", 5u, &val) == NOVA_EXT_OK &&
                                        val.int_value == 99);
        NOVA_EXT_CHECK(context, NovaExtension_Return(&l1) == NOVA_EXT_OK);
        NOVA_EXT_CHECK(context, NovaExtension_Return(&l0) == NOVA_EXT_OK);
    }

    /* Failure Case E: Explicit step-by-step RollbackUpgrade after StageUpgradeCandidate discards v2 and keeps v1. */
    {
        MockHandleAudit abortV2Handle{};
        NovaExtensionImage abortV2Img{&nova_mock_v2_extension_entry, id12, &abortV2Handle, &MockHandleRelease};
        NovaUpgradeRequest abortReq{};
        abortReq.struct_size = static_cast<uint32_t>(sizeof(NovaUpgradeRequest));
        abortReq.host_profile = &host12;
        abortReq.host_identity = &id12;
        abortReq.candidate_contract = &v2Contract;
        abortReq.candidate_image = &abortV2Img;
        abortReq.baseline = 15u;
        NovaUpgradeTransaction tx{};
        NOVA_EXT_CHECK(context, NovaExtension_PrepareUpgrade(&tx, &slot, &abortReq) == NOVA_EXT_OK &&
                                        tx.phase == NOVA_UPGRADE_PHASE_PREPARED);
        NOVA_EXT_CHECK(context, NovaExtension_ExportUpgradeState(&tx) == NOVA_EXT_OK &&
                                        tx.phase == NOVA_UPGRADE_PHASE_EXPORTED && tx.exported_count == 2u);
        NOVA_EXT_CHECK(context, NovaExtension_StageUpgradeCandidate(&tx) == NOVA_EXT_OK &&
                                        tx.phase == NOVA_UPGRADE_PHASE_STAGED && tx.imported_count == 2u);
        NOVA_EXT_CHECK(context, NovaExtension_RollbackUpgrade(&tx) == NOVA_EXT_OK &&
                                        tx.phase == NOVA_UPGRADE_PHASE_ROLLED_BACK);
        NOVA_EXT_CHECK(context, abortV2Handle.releases == 1u && slot.active == v1Gen &&
                                        slot.candidate == nullptr && !slot.stopped && slot.revision == 1u);
    }

    /* Success Case: Full live v1 -> v2 transactional upgrade with state migration & custom import hook! */
    {
        MockHandleAudit v2Handle{};
        CustomImportTransformState customImport{0u, 50};
        NovaExtensionImage v2Img{&nova_mock_v2_extension_entry, id12, &v2Handle, &MockHandleRelease};
        NovaUpgradeRequest okReq{};
        okReq.struct_size = static_cast<uint32_t>(sizeof(NovaUpgradeRequest));
        okReq.host_profile = &host12;
        okReq.host_identity = &id12;
        okReq.candidate_contract = &v2Contract;
        okReq.candidate_image = &v2Img;
        okReq.baseline = 16u;
        okReq.import_state = &CustomImportHook;
        okReq.migration_user_data = &customImport;

        NovaUpgradeResult okRes{};
        NOVA_EXT_CHECK(context, NovaExtension_ExecuteUpgrade(&slot, &okReq, &okRes) == NOVA_EXT_OK);
        NOVA_EXT_CHECK(context, okRes.status == NOVA_EXT_OK && okRes.final_phase == NOVA_UPGRADE_PHASE_COMMITTED);
        NOVA_EXT_CHECK(context, okRes.rolled_back == 0u && okRes.exported_count == 2u && okRes.imported_count == 2u);
        NOVA_EXT_CHECK(context, okRes.cleanup_status == NOVA_EXT_OK && customImport.importCalls == 2u);
        NOVA_EXT_CHECK(context, okRes.negotiation.negotiated_abi.minor == 2u &&
                                        okRes.negotiation.negotiated_optional_features ==
                                                NOVA_EXT_OPT_FEAT_ZERO_COPY_SNAPSHOT);
        /* v1 retired & released cleanly; slot now runs v2 at revision 2! */
        NOVA_EXT_CHECK(context, v1Handle.releases == 1u && v2Handle.releases == 0u);
        NOVA_EXT_CHECK(context, slot.active != nullptr && slot.active != v1Gen && slot.retired == nullptr &&
                                        slot.candidate == nullptr && !slot.stopped && slot.revision == 2u);

        /* Verify both migrated v2 instances preserved v1 state AND acquired v2 behavior! */
        NovaExtensionLease l0{};
        NovaExtensionLease l1{};
        NovaValue val{};
        NOVA_EXT_CHECK(context, NovaExtension_Acquire(&slot, 0u, &l0) == NOVA_EXT_OK);
        NOVA_EXT_CHECK(context, NovaExtension_Acquire(&slot, 1u, &l1) == NOVA_EXT_OK);
        NOVA_EXT_CHECK(context, l0.table->abi_minor == 2u);
        NOVA_EXT_CHECK(context, l0.table->get(l0.instance, l0.table->user_data, "version", 7u, &val) == NOVA_EXT_OK &&
                                        val.int_value == 2);
        NOVA_EXT_CHECK(context, l0.table->get(l0.instance, l0.table->user_data, "migrated", 8u, &val) == NOVA_EXT_OK &&
                                        val.int_value == 1);
        NOVA_EXT_CHECK(context, l0.table->get(l0.instance, l0.table->user_data, "score", 5u, &val) == NOVA_EXT_OK &&
                                        val.int_value == 42);
        NOVA_EXT_CHECK(context, l0.table->get(l0.instance, l0.table->user_data, "counter", 7u, &val) == NOVA_EXT_OK &&
                                        val.int_value == 1);
        NOVA_EXT_CHECK(context, l0.table->get(l0.instance, l0.table->user_data, "bonus", 5u, &val) == NOVA_EXT_OK &&
                                        val.int_value == 150);
        NOVA_EXT_CHECK(context, l0.table->get(l0.instance, l0.table->user_data, "name", 4u, &val) == NOVA_EXT_OK &&
                                        val.string_length == 4u && memcmp(val.string_data, "hero", 4u) == 0);
        NOVA_EXT_CHECK(context, l0.table->call(l0.instance, l0.table->user_data, "total_score", 11u, nullptr, 0u,
                                               &val) == NOVA_EXT_OK &&
                                        val.int_value == 192);

        NOVA_EXT_CHECK(context, l1.table->get(l1.instance, l1.table->user_data, "score", 5u, &val) == NOVA_EXT_OK &&
                                        val.int_value == 99);
        NOVA_EXT_CHECK(context, l1.table->get(l1.instance, l1.table->user_data, "name", 4u, &val) == NOVA_EXT_OK &&
                                        val.string_length == 4u && memcmp(val.string_data, "boss", 4u) == 0);
        NOVA_EXT_CHECK(context, l1.table->call(l1.instance, l1.table->user_data, "total_score", 11u, nullptr, 0u,
                                               &val) == NOVA_EXT_OK &&
                                        val.int_value == 249);

        NovaValue delta8 = MakeIntVal(8);
        NOVA_EXT_CHECK(context, l0.table->call(l0.instance, l0.table->user_data, "add_score", 9u, &delta8, 1u, &val) ==
                                        NOVA_EXT_OK &&
                                        val.int_value == 50);

        NOVA_EXT_CHECK(context, NovaExtension_Return(&l1) == NOVA_EXT_OK);
        NOVA_EXT_CHECK(context, NovaExtension_Return(&l0) == NOVA_EXT_OK);

        /* Cleanly unload v2 and verify zero handle leaks. */
        NOVA_EXT_CHECK(context, NovaExtension_Unload(&slot) == NOVA_EXT_OK);
        NOVA_EXT_CHECK(context, v2Handle.releases == 1u && slot.active == nullptr && slot.retired == nullptr);
    }
}

} // namespace nova_c21_tests
