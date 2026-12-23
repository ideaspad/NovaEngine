/* Pure ISO C99 verification of nova_extension_api.h & nova_extension_reload.h:
 * exercises cross-version negotiation, dependency graph ordering, and
 * transactional v1 -> v2 upgrade directly from C99 without C++ or STL. */
#include "mock_c99_lang.h"
#include "nova_extension_reload.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int g_failures = 0;

#define C99_CHECK(expr)                                                     \
    do {                                                                    \
        if (!(expr)) {                                                      \
            printf("C99_FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);      \
            g_failures += 1;                                                \
        }                                                                   \
    } while (0)

static int32_t c99_release_counter(void* lib) {
    uint32_t* count = (uint32_t*)lib;
    if (count != NULL) {
        *count += 1u;
    }
    return NOVA_EXT_OK;
}

int main(void) {
    NovaExtensionHostProfile profile;
    NovaPluginContract contract;
    NovaNegotiationResult neg;
    NovaPluginDescriptor descs[2];
    NovaPluginDependency dep;
    uint32_t order[2];
    char diag[NOVA_EXT_DIAGNOSTIC_CAPACITY];
    NovaExtensionIdentity id10 = {1u, 0u, 1u,
                                  "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"};
    NovaExtensionIdentity id11 = {1u, 1u, 1u,
                                  "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"};
    NovaExtensionSlot slot;
    uint32_t v1_releases = 0u;
    uint32_t v2_releases = 0u;
    NovaExtensionImage v1_img;
    NovaExtensionImage v2_img;
    NovaExtensionState init_state;
    NovaUpgradeRequest req;
    NovaUpgradeResult res;
    NovaExtensionLease lease;
    NovaValue val;
    NovaValue delta;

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

    C99_CHECK(NovaExtension_NegotiateContract(&profile, &contract, &neg) == NOVA_EXT_OK);
    C99_CHECK(neg.negotiated_abi.major == 1u && neg.negotiated_abi.minor == 1u);
    C99_CHECK(neg.negotiated_optional_features == NOVA_EXT_OPT_FEAT_DIAGNOSTIC_TAGS);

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

    memset(&slot, 0, sizeof(slot));
    memset(&v1_img, 0, sizeof(v1_img));
    v1_img.entry = nova_mock_extension_entry;
    v1_img.identity = id10;
    v1_img.library = &v1_releases;
    v1_img.release = c99_release_counter;
    init_state.language = NOVA_MOCK_LANGUAGE_NAME;
    init_state.language_length = 8u;
    init_state.bytes = NULL;
    init_state.size = 0u;

    C99_CHECK(NovaExtension_Prepare(&slot, &id11, &v1_img, &init_state, 1u, 1u) == NOVA_EXT_OK);
    C99_CHECK(NovaExtension_Stop(&slot) == NOVA_EXT_OK);
    C99_CHECK(NovaExtension_Publish(&slot, 1u) == NOVA_EXT_OK);

    memset(&lease, 0, sizeof(lease));
    C99_CHECK(NovaExtension_Acquire(&slot, 0u, &lease) == NOVA_EXT_OK);
    memset(&delta, 0, sizeof(delta));
    delta.kind = NOVA_VALUE_KIND_INT64;
    delta.int_value = 77;
    memset(&val, 0, sizeof(val));
    C99_CHECK(lease.table->call(lease.instance, lease.table->user_data, "add_score", 9u, &delta, 1u, &val) ==
              NOVA_EXT_OK);
    C99_CHECK(NovaExtension_Return(&lease) == NOVA_EXT_OK);

    memset(&v2_img, 0, sizeof(v2_img));
    v2_img.entry = nova_mock_v2_extension_entry;
    v2_img.identity = id11;
    v2_img.library = &v2_releases;
    v2_img.release = c99_release_counter;
    memset(&req, 0, sizeof(req));
    req.struct_size = (uint32_t)sizeof(req);
    req.host_profile = &profile;
    req.host_identity = &id11;
    req.candidate_contract = &contract;
    req.candidate_image = &v2_img;
    req.baseline = 2u;

    C99_CHECK(NovaExtension_ExecuteUpgrade(&slot, &req, &res) == NOVA_EXT_OK);
    C99_CHECK(res.final_phase == NOVA_UPGRADE_PHASE_COMMITTED && v1_releases == 1u);

    memset(&lease, 0, sizeof(lease));
    C99_CHECK(NovaExtension_Acquire(&slot, 0u, &lease) == NOVA_EXT_OK);
    C99_CHECK(lease.table->get(lease.instance, lease.table->user_data, "score", 5u, &val) == NOVA_EXT_OK &&
              val.int_value == 77);
    C99_CHECK(lease.table->get(lease.instance, lease.table->user_data, "version", 7u, &val) == NOVA_EXT_OK &&
              val.int_value == 2);
    C99_CHECK(lease.table->call(lease.instance, lease.table->user_data, "total_score", 11u, NULL, 0u, &val) ==
              NOVA_EXT_OK &&
              val.int_value == 177);
    C99_CHECK(NovaExtension_Return(&lease) == NOVA_EXT_OK);
    C99_CHECK(NovaExtension_Unload(&slot) == NOVA_EXT_OK && v2_releases == 1u);

    if (g_failures == 0) {
        printf("NOVA_C99_ABI_SMOKE PASS\n");
        return 0;
    }
    printf("NOVA_C99_ABI_SMOKE FAIL (%d)\n", g_failures);
    return 1;
}
