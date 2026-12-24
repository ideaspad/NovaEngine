/* Pure ISO C99 verification of nova_extension_api.h & nova_extension_reload.h:
 * exercises cross-version negotiation (minor/major upgrade, downgrade rejection,
 * truncated/oversized handshake structs, unknown capability/feature bits),
 * mock_c99_lang hardening (null/span/alignment/OOM/double-init/double-shutdown),
 * dependency graph ordering, and transactional v1 -> v2 upgrade + unload/reload
 * cycles directly from C99 without C++ or STL. */
#include "mock_c99_lang.h"
#include "nova_extension_reload.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures = 0;

#define C99_CHECK(expr)                                                \
    do {                                                               \
        if (!(expr)) {                                                 \
            printf("C99_FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
            g_failures += 1;                                           \
        }                                                              \
    } while (0)

static int32_t c99_release_counter(void* lib) {
    uint32_t* count = (uint32_t*)lib;
    if (count != NULL) {
        *count += 1u;
    }
    return NOVA_EXT_OK;
}

/* Custom allocator probe to verify mock_create rejects unaligned pointers without leaking. */
static uint8_t g_unaligned_backing[256];
static uint32_t g_unaligned_alloc_calls = 0u;
static uint32_t g_unaligned_free_calls = 0u;

static int32_t unaligned_probe_alloc(void* token, uint32_t domain, uint32_t size, uint32_t align,
                                     void** out_ptr) {
    (void)token;
    (void)domain;
    (void)size;
    (void)align;
    g_unaligned_alloc_calls += 1u;
    if (out_ptr != NULL) {
        *out_ptr = (void*)(g_unaligned_backing + 1u);
    }
    return NOVA_EXT_OK;
}

static int32_t unaligned_probe_free(void* token, uint32_t domain, void* ptr) {
    (void)token;
    (void)domain;
    if (ptr == (void*)(g_unaligned_backing + 1u)) {
        g_unaligned_free_calls += 1u;
    }
    return NOVA_EXT_OK;
}

static NovaProcFn unaligned_probe_get_proc(const char* proc_name) {
    if (proc_name != NULL && strcmp(proc_name, "nova_alloc_v1") == 0) {
        return (NovaProcFn)unaligned_probe_alloc;
    }
    if (proc_name != NULL && strcmp(proc_name, "nova_free_v1") == 0) {
        return (NovaProcFn)unaligned_probe_free;
    }
    return nova_extension_host_get_proc(proc_name);
}

static void test_negotiation_matrix(void) {
    NovaExtensionHostProfile profile;
    NovaPluginContract contract;
    NovaNegotiationResult neg;

    NovaExtensionHost_FillDefaultProfile(&profile);
    profile.host_abi.minor = 1u;
    memset(&contract, 0, sizeof(contract));
    contract.struct_size = (uint32_t)sizeof(contract);
    contract.min_host_abi.major = 1u;
    contract.min_host_abi.minor = 0u;
    contract.max_host_abi.major = 1u;
    contract.max_host_abi.minor = 2u;
    contract.required_capabilities = NOVA_HOST_CAP_LANGUAGE_REGISTRY | NOVA_HOST_CAP_TRANSACTIONAL_UPGRADE;
    contract.optional_features = NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS;

    /* Compatible minor upgrade & optional feature intersection. */
    C99_CHECK(NovaExtension_NegotiateContract(&profile, &contract, &neg) == NOVA_EXT_OK);
    C99_CHECK(neg.negotiated_abi.major == 1u && neg.negotiated_abi.minor == 1u);
    C99_CHECK(neg.negotiated_optional_features == NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS);

    profile.host_abi.minor = 2u;
    C99_CHECK(NovaExtension_NegotiateContract(&profile, &contract, &neg) == NOVA_EXT_OK);
    C99_CHECK(neg.negotiated_abi.major == 1u && neg.negotiated_abi.minor == 2u);

    /* Major mismatch (both plugin major 2 and host major 2) rejected. */
    {
        NovaPluginContract major2 = contract;
        NovaExtensionHostProfile host2 = profile;
        major2.min_host_abi.major = 2u;
        major2.max_host_abi.major = 2u;
        C99_CHECK(NovaExtension_NegotiateContract(&profile, &major2, &neg) == NOVA_EXT_ERR_ABI_MAJOR_MISMATCH);
        host2.host_abi.major = 2u;
        C99_CHECK(NovaExtension_NegotiateContract(&host2, &contract, &neg) == NOVA_EXT_ERR_ABI_MAJOR_MISMATCH);
    }

    /* Minor downgrade / out-of-range rejected. */
    {
        NovaPluginContract older_max = contract;
        NovaPluginContract newer_min = contract;
        older_max.max_host_abi.minor = 1u;
        C99_CHECK(NovaExtension_NegotiateContract(&profile, &older_max, &neg) ==
                  NOVA_EXT_ERR_ABI_RANGE_UNSUPPORTED);
        newer_min.min_host_abi.minor = 3u;
        newer_min.max_host_abi.minor = 4u;
        C99_CHECK(NovaExtension_NegotiateContract(&profile, &newer_min, &neg) ==
                  NOVA_EXT_ERR_ABI_RANGE_UNSUPPORTED);
    }

    /* Unknown required capability bit rejected with exact missing mask; unknown optional bit masked out. */
    {
        NovaPluginContract unk_cap = contract;
        NovaPluginContract unk_opt = contract;
        unk_cap.required_capabilities |= (1u << 31);
        C99_CHECK(NovaExtension_NegotiateContract(&profile, &unk_cap, &neg) == NOVA_EXT_ERR_CAPABILITY_MISSING);
        C99_CHECK(neg.missing_capabilities == (1u << 31));

        unk_opt.optional_features = NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS | (1u << 30);
        C99_CHECK(NovaExtension_NegotiateContract(&profile, &unk_opt, &neg) == NOVA_EXT_OK);
        C99_CHECK(neg.negotiated_optional_features == NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS);
    }

    /* Truncated & oversized handshake structs. */
    {
        NovaExtensionHostProfile short_prof = profile;
        NovaPluginContract short_contract = contract;
        struct {
            NovaExtensionHostProfile base;
            uint8_t tail[16];
        } over_prof;
        struct {
            NovaPluginContract base;
            uint8_t tail[16];
        } over_contract;

        short_prof.struct_size = (uint32_t)(NOVA_EXT_HOST_PROFILE_REQUIRED_SIZE - 4u);
        C99_CHECK(NovaExtension_NegotiateContract(&short_prof, &contract, &neg) == NOVA_EXT_ERR_SHORT_STRUCT);
        short_contract.struct_size = (uint32_t)(NOVA_PLUGIN_CONTRACT_REQUIRED_SIZE - 4u);
        C99_CHECK(NovaExtension_NegotiateContract(&profile, &short_contract, &neg) == NOVA_EXT_ERR_SHORT_STRUCT);

        memset(&over_prof, 0xA5, sizeof(over_prof));
        memset(&over_contract, 0x5A, sizeof(over_contract));
        over_prof.base = profile;
        over_prof.base.struct_size = (uint32_t)sizeof(over_prof);
        over_contract.base = contract;
        over_contract.base.struct_size = (uint32_t)sizeof(over_contract);
        C99_CHECK(NovaExtension_NegotiateContract(&over_prof.base, &over_contract.base, &neg) == NOVA_EXT_OK);
        C99_CHECK(neg.negotiated_abi.major == 1u && neg.negotiated_abi.minor == 2u);
    }
}

static void test_mock_bridge_hardening(void) {
    NovaExtensionHost* host = (NovaExtensionHost*)calloc(1u, sizeof(NovaExtensionHost));
    NovaExtensionToken token;
    NovaExtensionInitInfo info;
    const NovaLanguageTableV1* table;

    C99_CHECK(host != NULL);
    if (host == NULL) {
        return;
    }
    NovaExtensionHost_Init(host);
    C99_CHECK(NovaExtensionHost_IssueToken(host, &token) == &token);
    NovaExtensionHost_FillInitInfo(host, &token, &info);

    /* Null, short struct (exact 4-byte max_align_t heap buffer), invalid major, null proc/token rejection. */
    C99_CHECK(nova_mock_extension_entry(NULL) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    C99_CHECK(nova_mock_v2_extension_entry(NULL) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    {
        void* tiny_buf = malloc(sizeof(uint32_t));
        C99_CHECK(tiny_buf != NULL);
        if (tiny_buf != NULL) {
            uint32_t tiny_size = (uint32_t)sizeof(uint32_t);
            memcpy(tiny_buf, &tiny_size, sizeof(tiny_size));
            C99_CHECK(nova_mock_extension_entry((const NovaExtensionInitInfo*)tiny_buf) ==
                      NOVA_EXT_ERR_SHORT_STRUCT);
            C99_CHECK(nova_mock_v2_extension_entry((const NovaExtensionInitInfo*)tiny_buf) ==
                      NOVA_EXT_ERR_SHORT_STRUCT);
            free(tiny_buf);
        }
    }
    {
        NovaExtensionInitInfo bad = info;
        bad.abi_major = 2u;
        C99_CHECK(nova_mock_extension_entry(&bad) == NOVA_EXT_ERR_ABI_MISMATCH);
        C99_CHECK(nova_mock_v2_extension_entry(&bad) == NOVA_EXT_ERR_ABI_MISMATCH);
        bad = info;
        bad.get_proc_address = NULL;
        C99_CHECK(nova_mock_extension_entry(&bad) == NOVA_EXT_ERR_INVALID_ARGUMENT);
        bad = info;
        bad.library_token = NULL;
        C99_CHECK(nova_mock_extension_entry(&bad) == NOVA_EXT_ERR_INVALID_ARGUMENT);
    }

    /* Exact short prefix init_info (ASan-safe heap exact size) succeeds. */
    {
        void* short_buf = malloc(NOVA_EXT_INIT_INFO_REQUIRED_SIZE);
        uint32_t req_size = (uint32_t)NOVA_EXT_INIT_INFO_REQUIRED_SIZE;
        C99_CHECK(short_buf != NULL);
        if (short_buf != NULL) {
            memcpy(short_buf, &info, NOVA_EXT_INIT_INFO_REQUIRED_SIZE);
            memcpy(short_buf, &req_size, sizeof(req_size));
            C99_CHECK(NovaExtensionHost_InvokeEntry(host, (NovaExtensionInitInfo*)short_buf,
                                                    nova_mock_extension_entry) == NOVA_EXT_OK);
            free(short_buf);
        }
    }

    /* Double-init returns ALREADY_EXISTS without clobbering active mock runtime. */
    C99_CHECK(NovaExtensionHost_InvokeEntry(host, &info, nova_mock_extension_entry) ==
              NOVA_EXT_ERR_ALREADY_EXISTS);
    table = NovaExtensionHost_FindLanguage(host, NOVA_MOCK_LANGUAGE_NAME, 8u);
    C99_CHECK(table != NULL);
    if (table != NULL) {
        void* inst = table->create(table->user_data);
        C99_CHECK(inst != NULL);
        if (inst != NULL) {
            NovaValue out;
            uint32_t written = 0u;
            void* filler[NOVA_EXT_MAX_ALLOCATIONS];
            uint32_t filled = 0u;
            uint32_t i;

            /* Invalid span & misaligned pointer guards. */
            C99_CHECK(table->call(inst, table->user_data, "", 0u, NULL, 0u, &out) ==
                      NOVA_EXT_ERR_INVALID_ARGUMENT);
            C99_CHECK(table->call(inst, table->user_data, "add_score", 9u, NULL, 1u, &out) ==
                      NOVA_EXT_ERR_INVALID_ARGUMENT);
            C99_CHECK(table->snapshot(inst, table->user_data, NULL, 8u, &written) ==
                      NOVA_EXT_ERR_INVALID_ARGUMENT);
            C99_CHECK(table->get((void*)(g_unaligned_backing + 1u), table->user_data, "score", 5u, &out) ==
                      NOVA_EXT_ERR_INVALID_ARGUMENT);

            /* Capacity-exact 64/64 OOM rollback: create() returns NULL without leaking or corrupting. */
            memset(filler, 0, sizeof(filler));
            while (NovaExtensionHost_ActiveAllocCount(host) < NOVA_EXT_MAX_ALLOCATIONS) {
                void* blk = NULL;
                C99_CHECK(nova_alloc_v1(&token, 5u, 16u, 8u, &blk) == NOVA_EXT_OK && blk != NULL);
                filler[filled++] = blk;
            }
            C99_CHECK(table->create(table->user_data) == NULL);
            for (i = 0u; i < filled; ++i) {
                C99_CHECK(nova_free_v1(&token, 5u, filler[i]) == NOVA_EXT_OK);
            }
            table->destroy(inst, table->user_data);
        }
        /* Double-shutdown is safe and idempotent; subsequent create fails closed. */
        nova_mock_extension_shutdown();
        nova_mock_extension_shutdown();
        C99_CHECK(table->create(table->user_data) == NULL);
        C99_CHECK(NovaExtensionHost_UnregisterLanguage(host, NOVA_MOCK_LANGUAGE_NAME, 8u) == NOVA_EXT_OK);
    }

    /* Misaligned allocator return pointer is freed back and rejected cleanly by mock_create. */
    {
        NovaExtensionInitInfo unaligned_info = info;
        unaligned_info.get_proc_address = unaligned_probe_get_proc;
        g_unaligned_alloc_calls = 0u;
        g_unaligned_free_calls = 0u;
        C99_CHECK(NovaExtensionHost_InvokeEntry(host, &unaligned_info, nova_mock_extension_entry) == NOVA_EXT_OK);
        table = NovaExtensionHost_FindLanguage(host, NOVA_MOCK_LANGUAGE_NAME, 8u);
        C99_CHECK(table != NULL);
        if (table != NULL) {
            C99_CHECK(table->create(table->user_data) == NULL);
            C99_CHECK(g_unaligned_alloc_calls == 1u && g_unaligned_free_calls == 1u);
        }
        nova_mock_extension_shutdown();
        C99_CHECK(NovaExtensionHost_UnregisterLanguage(host, NOVA_MOCK_LANGUAGE_NAME, 8u) == NOVA_EXT_OK);
    }

    C99_CHECK(NovaExtensionHost_ActiveAllocCount(host) == 0u &&
              NovaExtensionHost_ActiveAllocBytes(host) == 0u);
    NovaExtensionHost_RevokeToken(host, &token);
    free(host);
}

int main(void) {
    NovaExtensionHostProfile profile;
    NovaPluginContract contract;
    NovaPluginDescriptor descs[2];
    NovaPluginDependency dep;
    uint32_t order[2];
    char diag[NOVA_EXT_DIAGNOSTIC_CAPACITY];
    NovaExtensionIdentity id10 = {1u, 0u, 1u,
                                  "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"};
    NovaExtensionIdentity id11 = {1u, 1u, 1u,
                                  "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"};
    NovaExtensionIdentity id12 = {1u, 2u, 1u,
                                  "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"};
    NovaExtensionSlot slot;
    uint32_t v1_releases = 0u;
    uint32_t v2_releases = 0u;
    NovaExtensionImage v1_img;
    NovaExtensionImage v2_img;
    NovaExtensionState init_state;
    struct {
        NovaUpgradeRequest base;
        uint8_t tail[16];
    } req_box;
    NovaUpgradeResult res;
    NovaExtensionLease lease;
    NovaValue val;
    NovaValue delta;
    uint32_t cycle;

    test_negotiation_matrix();
    test_mock_bridge_hardening();

    NovaExtensionHost_FillDefaultProfile(&profile);
    profile.host_abi.minor = 1u;
    memset(&contract, 0, sizeof(contract));
    contract.struct_size = (uint32_t)sizeof(contract);
    contract.min_host_abi.major = 1u;
    contract.min_host_abi.minor = 0u;
    contract.max_host_abi.major = 1u;
    contract.max_host_abi.minor = 2u;
    contract.required_capabilities = NOVA_HOST_CAP_LANGUAGE_REGISTRY | NOVA_HOST_CAP_TRANSACTIONAL_UPGRADE;
    contract.optional_features = NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS;

    /* Dependency graph ordering + downgrade/cycle/short-descriptor rejection. */
    memset(descs, 0, sizeof(descs));
    dep.plugin_id = "base";
    dep.plugin_id_len = 4u;
    dep.min_version.major = 1u;
    dep.min_version.minor = 0u;

    descs[0].struct_size = (uint32_t)sizeof(descs[0]);
    descs[0].plugin_id = "top";
    descs[0].plugin_id_len = 3u;
    descs[0].plugin_version.major = 1u;
    descs[0].plugin_version.minor = 0u;
    descs[0].dependencies = &dep;
    descs[0].dependency_count = 1u;

    descs[1].struct_size = (uint32_t)sizeof(descs[1]);
    descs[1].plugin_id = "base";
    descs[1].plugin_id_len = 4u;
    descs[1].plugin_version.major = 1u;
    descs[1].plugin_version.minor = 0u;

    C99_CHECK(NovaPluginGraph_ResolveLoadOrder(descs, 2u, order, diag, sizeof(diag)) == NOVA_EXT_OK);
    C99_CHECK(order[0] == 1u && order[1] == 0u);
    C99_CHECK(NovaPluginGraph_ResolveUnloadOrder(descs, 2u, order, diag, sizeof(diag)) == NOVA_EXT_OK);
    C99_CHECK(order[0] == 0u && order[1] == 1u);

    dep.min_version.minor = 2u;
    C99_CHECK(NovaPluginGraph_ResolveLoadOrder(descs, 2u, order, diag, sizeof(diag)) ==
              NOVA_EXT_ERR_ABI_RANGE_UNSUPPORTED);
    dep.min_version.minor = 0u;
    descs[0].struct_size = (uint32_t)(NOVA_PLUGIN_DESCRIPTOR_REQUIRED_SIZE - 4u);
    C99_CHECK(NovaPluginGraph_ResolveLoadOrder(descs, 2u, order, diag, sizeof(diag)) ==
              NOVA_EXT_ERR_SHORT_STRUCT);

    /* Two full clean load -> upgrade -> verify -> unload/reload cycles. */
    memset(&slot, 0, sizeof(slot));
    for (cycle = 0u; cycle < 2u; ++cycle) {
        uint64_t base = (uint64_t)(cycle * 10u + 1u);
        uint32_t expected_v1_rel = cycle + 1u;
        uint32_t expected_v2_rel = cycle + 1u;

        memset(&v1_img, 0, sizeof(v1_img));
        v1_img.entry = nova_mock_extension_entry;
        v1_img.identity = id10;
        v1_img.library = &v1_releases;
        v1_img.release = c99_release_counter;
        init_state.language = NOVA_MOCK_LANGUAGE_NAME;
        init_state.language_length = 8u;
        init_state.bytes = NULL;
        init_state.size = 0u;

        C99_CHECK(NovaExtension_Prepare(&slot, &id11, &v1_img, &init_state, 1u, base) == NOVA_EXT_OK);
        C99_CHECK(NovaExtension_Stop(&slot) == NOVA_EXT_OK);
        C99_CHECK(NovaExtension_Publish(&slot, base) == NOVA_EXT_OK);

        memset(&lease, 0, sizeof(lease));
        C99_CHECK(NovaExtension_Acquire(&slot, 0u, &lease) == NOVA_EXT_OK);
        memset(&delta, 0, sizeof(delta));
        delta.kind = NOVA_VALUE_KIND_INT64;
        delta.int_value = 77 + (int64_t)cycle * 10;
        memset(&val, 0, sizeof(val));
        C99_CHECK(lease.table->call(lease.instance, lease.table->user_data, "add_score", 9u, &delta, 1u, &val) ==
                  NOVA_EXT_OK);
        C99_CHECK(NovaExtension_Return(&lease) == NOVA_EXT_OK);

        /* Negative upgrade checks on first cycle: truncated request & ahead identity minor (1.2 on 1.1 host). */
        if (cycle == 0u) {
            NovaExtensionImage neg_img;
            NovaUpgradeRequest neg_req;
            memset(&neg_img, 0, sizeof(neg_img));
            neg_img.entry = nova_mock_v2_extension_entry;
            neg_img.identity = id12;
            neg_img.library = &v2_releases;
            neg_img.release = c99_release_counter;

            memset(&neg_req, 0, sizeof(neg_req));
            neg_req.struct_size = (uint32_t)(NOVA_UPGRADE_REQUEST_REQUIRED_SIZE - 4u);
            neg_req.host_profile = &profile;
            neg_req.host_identity = &id11;
            neg_req.candidate_contract = &contract;
            neg_req.candidate_image = &neg_img;
            neg_req.baseline = base + 1u;
            C99_CHECK(NovaExtension_ExecuteUpgrade(&slot, &neg_req, &res) == NOVA_EXT_ERR_SHORT_STRUCT);
            C99_CHECK(res.rolled_back == 1u && v2_releases == 0u);

            neg_req.struct_size = (uint32_t)sizeof(neg_req);
            C99_CHECK(NovaExtension_ExecuteUpgrade(&slot, &neg_req, &res) == NOVA_EXT_ERR_ABI_MISMATCH);
            C99_CHECK(res.rolled_back == 1u && v2_releases == 0u);
        }

        /* Live v1 -> v2 upgrade using oversized forward-compatible NovaUpgradeRequest. */
        memset(&v2_img, 0, sizeof(v2_img));
        v2_img.entry = nova_mock_v2_extension_entry;
        v2_img.identity = id11;
        v2_img.library = &v2_releases;
        v2_img.release = c99_release_counter;
        memset(&req_box, 0xCC, sizeof(req_box));
        memset(&req_box.base, 0, sizeof(req_box.base));
        req_box.base.struct_size = (uint32_t)sizeof(req_box);
        req_box.base.host_profile = &profile;
        req_box.base.host_identity = &id11;
        req_box.base.candidate_contract = &contract;
        req_box.base.candidate_image = &v2_img;
        req_box.base.baseline = base + 2u;

        C99_CHECK(NovaExtension_ExecuteUpgrade(&slot, &req_box.base, &res) == NOVA_EXT_OK);
        C99_CHECK(res.final_phase == NOVA_UPGRADE_PHASE_COMMITTED && v1_releases == expected_v1_rel);

        memset(&lease, 0, sizeof(lease));
        C99_CHECK(NovaExtension_Acquire(&slot, 0u, &lease) == NOVA_EXT_OK);
        C99_CHECK(lease.table->get(lease.instance, lease.table->user_data, "score", 5u, &val) == NOVA_EXT_OK &&
                  val.int_value == 77 + (int64_t)cycle * 10);
        C99_CHECK(lease.table->get(lease.instance, lease.table->user_data, "version", 7u, &val) == NOVA_EXT_OK &&
                  val.int_value == 2);
        C99_CHECK(lease.table->get(lease.instance, lease.table->user_data, "abi_minor", 9u, &val) ==
                      NOVA_EXT_OK &&
                  val.int_value == 1);
        C99_CHECK(lease.table->get(lease.instance, lease.table->user_data, "host_features", 13u, &val) ==
                      NOVA_EXT_OK &&
                  val.int_value == (int64_t)NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS);
        C99_CHECK(lease.table->call(lease.instance, lease.table->user_data, "total_score", 11u, NULL, 0u,
                                    &val) == NOVA_EXT_OK &&
                  val.int_value == 177 + (int64_t)cycle * 10);
        {
            uint8_t snap[128];
            uint32_t written = 0u;
            C99_CHECK(lease.table->snapshot(lease.instance, lease.table->user_data, snap, sizeof(snap),
                                            &written) == NOVA_EXT_OK);
            C99_CHECK(written > 0u);
            snap[32] = 9u; /* corrupt migrated flag (> 1) rejected */
            C99_CHECK(lease.table->restore(lease.instance, lease.table->user_data, snap, written) ==
                      NOVA_EXT_ERR_INVALID_STATE);
            snap[32] = 1u;
            C99_CHECK(lease.table->restore(lease.instance, lease.table->user_data, snap, written) == NOVA_EXT_OK);
        }
        C99_CHECK(NovaExtension_Return(&lease) == NOVA_EXT_OK);
        C99_CHECK(NovaExtension_Unload(&slot) == NOVA_EXT_OK && v2_releases == expected_v2_rel);
        C99_CHECK(NovaExtension_Unload(&slot) == NOVA_EXT_OK && v2_releases == expected_v2_rel);
    }

    nova_mock_extension_shutdown();
    nova_mock_v2_extension_shutdown();

    if (g_failures == 0) {
        printf("NOVA_C99_ABI_SMOKE PASS\n");
        return 0;
    }
    printf("NOVA_C99_ABI_SMOKE FAIL (%d)\n", g_failures);
    return 1;
}
