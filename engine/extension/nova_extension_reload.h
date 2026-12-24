#ifndef NOVA_EXTENSION_RELOAD_H
#define NOVA_EXTENSION_RELOAD_H

#include "nova_extension_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Host-only, additive. v1 plugin structs and resolver names remain frozen.
 * Serialize lifecycle and ABI calls on the owning thread. Acquire BEFORE
 * queueing work, return on the owner after completion. Never copy live slots,
 * leases, pins or hosts. Zero-initialize each before first use. */
#define NOVA_EXT_IDENTITY_SHA256_LENGTH 64u
#define NOVA_EXT_IDENTITY_SHA256_CAPACITY 65u

typedef struct NovaExtensionIdentity {
    uint32_t major;
    uint32_t minor;
    uint32_t schema_version;
    char sha256[NOVA_EXT_IDENTITY_SHA256_CAPACITY];
} NovaExtensionIdentity;

#define NOVA_EXTENSION_GENERATED_IDENTITY \
    { NOVA_GEN_API_MAJOR, NOVA_GEN_API_MINOR, NOVA_GEN_SCHEMA_VERSION, NOVA_GEN_API_SCHEMA_SHA256 }

typedef struct NovaExtensionImage {
    NovaExtensionEntryFn entry;
    NovaExtensionIdentity identity;
    /* Distinct entry point AND isolated runtime per live image. Static plugins
     * may omit release. On failure release must leave the handle retryable. */
    void* library;
    int32_t (*release)(void* library);
} NovaExtensionImage;

typedef struct NovaExtensionState {
    const char* language;
    uint32_t language_length;
    const uint8_t* bytes; /* NULL + zero for fresh construction */
    uint32_t size;
} NovaExtensionState;

typedef struct NovaExtensionGeneration NovaExtensionGeneration;
typedef struct NovaExtensionLease {
    NovaExtensionGeneration* generation;
    struct NovaExtensionLease* next;
    const NovaLanguageTableV1* table;
    void* instance;
    NovaExtensionToken* token;
} NovaExtensionLease;

typedef struct NovaExtensionPin {
    NovaExtensionToken* token;
    struct NovaExtensionPin* next;
} NovaExtensionPin;

typedef struct NovaExtensionSlot {
    NovaExtensionGeneration* active;
    NovaExtensionGeneration* candidate;
    NovaExtensionGeneration* retired;
    uint64_t revision;
    uint64_t baseline;
    uint32_t stopped;
    int32_t cleanup_status;
    char diagnostic[NOVA_EXT_DIAGNOSTIC_CAPACITY];
} NovaExtensionSlot;

/* Prepare borrows state bytes only for this call. On acceptance consumes
 * image->library (sets it to NULL), including failed entry/restore. Caller
 * retains unconsumed images. baseline must change with any old-state writes. */
int32_t NovaExtension_Prepare(NovaExtensionSlot* slot, const NovaExtensionIdentity* host,
                              NovaExtensionImage* image, const NovaExtensionState* states,
                              uint32_t count, uint64_t baseline);
int32_t NovaExtension_Acquire(NovaExtensionSlot* slot, uint32_t index, NovaExtensionLease* lease);
int32_t NovaExtension_Return(NovaExtensionLease* lease);
/* Stop closes admission. While leases remain, Drain returns INVALID_STATE.
 * At a step boundary publish only after Drain and external baseline checks.
 * A failed publish never exchanges pointers. Abort resumes the old image. */
int32_t NovaExtension_Stop(NovaExtensionSlot* slot);
int32_t NovaExtension_Drain(const NovaExtensionSlot* slot);
int32_t NovaExtension_Publish(NovaExtensionSlot* slot, uint64_t baseline);
int32_t NovaExtension_Abort(NovaExtensionSlot* slot);
/* Cleanup is separate from commit. Retry only Cleanup after cleanup failure.
 * Unload closes admission and retires the active image after drain. */
int32_t NovaExtension_Cleanup(NovaExtensionSlot* slot);
int32_t NovaExtension_Unload(NovaExtensionSlot* slot);
/* A pin retains only the token address, never dispatch rights. Use for raw
 * references that may outlive revocation. Keep caller-owned storage alive
 * until all pins have been returned. */
int32_t NovaExtension_Pin(NovaExtensionToken* token, NovaExtensionPin* pin);
int32_t NovaExtension_Unpin(NovaExtensionPin* pin);

/* ---- C21 Multi-plugin dependency ordering & lifecycle manager ---- */
#define NOVA_EXT_MAX_PLUGINS 16u
#define NOVA_EXT_MAX_PLUGIN_ID 47u
#define NOVA_EXT_MAX_DEPENDENCIES 8u

typedef struct NovaPluginDependency {
    const char* plugin_id;
    uint32_t plugin_id_len;
    NovaAbiVersion min_version; /* {0, 0} accepts any provider version */
} NovaPluginDependency;

typedef struct NovaPluginDescriptor {
    uint32_t struct_size;
    const char* plugin_id;
    uint32_t plugin_id_len;
    NovaAbiVersion plugin_version;
    NovaPluginContract contract;
    NovaExtensionImage image;
    const NovaPluginDependency* dependencies;
    uint32_t dependency_count;
    const NovaExtensionState* initial_states;
    uint32_t initial_state_count;
} NovaPluginDescriptor;

#define NOVA_PLUGIN_DESCRIPTOR_REQUIRED_SIZE \
    NOVA_EXT_FIELD_END_OFFSET(NovaPluginDescriptor, initial_state_count)

typedef struct NovaManagedPlugin {
    uint32_t in_use;
    uint32_t loaded;
    uint32_t plugin_id_len;
    char plugin_id[NOVA_EXT_MAX_PLUGIN_ID + 1u];
    NovaAbiVersion plugin_version;
    NovaAbiVersion negotiated_abi;
    uint32_t negotiated_optional_features;
    uint32_t dependency_count;
    uint32_t dependency_indices[NOVA_EXT_MAX_DEPENDENCIES];
    NovaExtensionSlot slot;
    uint64_t load_sequence;
} NovaManagedPlugin;

typedef struct NovaPluginManager {
    NovaExtensionHostProfile host_profile;
    NovaExtensionIdentity host_identity;
    uint32_t plugin_count;
    uint32_t loaded_count;
    uint64_t next_load_sequence;
    uint32_t load_order[NOVA_EXT_MAX_PLUGINS];
    NovaManagedPlugin plugins[NOVA_EXT_MAX_PLUGINS];
    char diagnostic[NOVA_EXT_DIAGNOSTIC_CAPACITY];
} NovaPluginManager;

/* Pure deterministic topological resolvers (load order and reverse unload order). */
int32_t NovaPluginGraph_ResolveLoadOrder(const NovaPluginDescriptor* descriptors, uint32_t count,
                                         uint32_t* out_order, char* out_diagnostic,
                                         uint32_t diagnostic_capacity);
int32_t NovaPluginGraph_ResolveUnloadOrder(const NovaPluginDescriptor* descriptors, uint32_t count,
                                           uint32_t* out_order, char* out_diagnostic,
                                           uint32_t diagnostic_capacity);

/* Managed multi-plugin load/unload with contract negotiation, topological load,
 * atomic rollback on load failure, and reverse-topological unload. */
int32_t NovaPluginManager_Init(NovaPluginManager* manager, const NovaExtensionHostProfile* host_profile,
                               const NovaExtensionIdentity* host_identity);
int32_t NovaPluginManager_LoadAll(NovaPluginManager* manager, NovaPluginDescriptor* descriptors,
                                  uint32_t count, uint32_t* out_load_order, uint32_t* out_loaded_count);
int32_t NovaPluginManager_UnloadAll(NovaPluginManager* manager, uint32_t* out_unload_order,
                                    uint32_t* out_unloaded_count);
int32_t NovaPluginManager_UnloadOne(NovaPluginManager* manager, const char* plugin_id,
                                    uint32_t plugin_id_len);
NovaExtensionSlot* NovaPluginManager_FindSlot(NovaPluginManager* manager, const char* plugin_id,
                                              uint32_t plugin_id_len);
const char* NovaPluginManager_Diagnostic(const NovaPluginManager* manager);

/* ---- C21 Transactional live plugin upgrade & state migration ---- */
#define NOVA_UPGRADE_PHASE_IDLE 0u
#define NOVA_UPGRADE_PHASE_PREPARED 1u
#define NOVA_UPGRADE_PHASE_EXPORTED 2u
#define NOVA_UPGRADE_PHASE_STAGED 3u
#define NOVA_UPGRADE_PHASE_COMMITTED 4u
#define NOVA_UPGRADE_PHASE_ROLLED_BACK 5u
#define NOVA_UPGRADE_PHASE_MAX NOVA_UPGRADE_PHASE_ROLLED_BACK

/* Optional export/import callbacks; NULL defaults to v1 snapshot and v2 restore. */
typedef int32_t (*NovaUpgradeExportStateFn)(const NovaLanguageTableV1* v1_table, void* v1_instance,
                                            const char* language_name, uint32_t language_len,
                                            uint8_t* out_bytes, uint32_t out_capacity,
                                            uint32_t* out_written, void* user_data);
typedef int32_t (*NovaUpgradeImportStateFn)(const NovaLanguageTableV1* v2_table, void* v2_instance,
                                            const char* language_name, uint32_t language_len,
                                            const uint8_t* bytes, uint32_t byte_count,
                                            void* user_data);

typedef struct NovaUpgradeRequest {
    uint32_t struct_size;
    const NovaExtensionHostProfile* host_profile;
    const NovaExtensionIdentity* host_identity;
    const NovaPluginContract* candidate_contract;
    NovaExtensionImage* candidate_image;
    uint64_t baseline;
    NovaUpgradeExportStateFn export_state;
    NovaUpgradeImportStateFn import_state;
    void* migration_user_data;
} NovaUpgradeRequest;

#define NOVA_UPGRADE_REQUEST_REQUIRED_SIZE \
    NOVA_EXT_FIELD_END_OFFSET(NovaUpgradeRequest, migration_user_data)

typedef struct NovaUpgradeSnapshotRecord NovaUpgradeSnapshotRecord;

typedef struct NovaUpgradeTransaction {
    NovaExtensionSlot* slot;
    NovaExtensionHostProfile host_profile;
    NovaExtensionIdentity host_identity;
    NovaPluginContract candidate_contract;
    NovaExtensionImage* candidate_image;
    NovaNegotiationResult negotiation;
    NovaUpgradeExportStateFn export_state;
    NovaUpgradeImportStateFn import_state;
    void* migration_user_data;
    uint64_t baseline;
    uint32_t phase;
    uint32_t exported_count;
    uint32_t imported_count;
    int32_t last_status;
    int32_t cause_status;
    int32_t cleanup_status;
    NovaUpgradeSnapshotRecord* snapshots;
    char diagnostic[NOVA_EXT_DIAGNOSTIC_CAPACITY];
} NovaUpgradeTransaction;

typedef struct NovaUpgradeResult {
    int32_t status;
    int32_t cause_status;
    int32_t cleanup_status;
    uint32_t final_phase;
    uint32_t exported_count;
    uint32_t imported_count;
    uint32_t rolled_back;
    NovaNegotiationResult negotiation;
    char diagnostic[NOVA_EXT_DIAGNOSTIC_CAPACITY];
} NovaUpgradeResult;

int32_t NovaExtension_PrepareUpgrade(NovaUpgradeTransaction* tx, NovaExtensionSlot* slot,
                                     const NovaUpgradeRequest* request);
int32_t NovaExtension_ExportUpgradeState(NovaUpgradeTransaction* tx);
int32_t NovaExtension_StageUpgradeCandidate(NovaUpgradeTransaction* tx);
int32_t NovaExtension_CommitUpgrade(NovaUpgradeTransaction* tx);
int32_t NovaExtension_RollbackUpgrade(NovaUpgradeTransaction* tx);
int32_t NovaExtension_ExecuteUpgrade(NovaExtensionSlot* slot, const NovaUpgradeRequest* request,
                                     NovaUpgradeResult* out_result);

/* ---- Strict C99 / C++20 inline identity, descriptor, and upgrade helpers ---- */
static inline uint32_t NovaExtensionIdentity_HasValidSha256(const NovaExtensionIdentity* identity) {
    uint32_t i;
    if (identity == NOVA_EXT_NULL || identity->sha256[NOVA_EXT_IDENTITY_SHA256_LENGTH] != '\0') {
        return 0u;
    }
    for (i = 0u; i < NOVA_EXT_IDENTITY_SHA256_LENGTH; ++i) {
        char ch = identity->sha256[i];
        int is_digit = (ch >= '0' && ch <= '9');
        int is_lower_hex = (ch >= 'a' && ch <= 'f');
        if (!is_digit && !is_lower_hex) {
            return 0u;
        }
    }
    return 1u;
}

static inline uint32_t NovaExtensionIdentity_IsCompatible(const NovaExtensionIdentity* host_identity,
                                                          const NovaExtensionIdentity* plugin_identity) {
    uint32_t i;
    if (host_identity == NOVA_EXT_NULL || plugin_identity == NOVA_EXT_NULL) {
        return 0u;
    }
    if (host_identity->major != plugin_identity->major ||
        host_identity->minor < plugin_identity->minor ||
        host_identity->schema_version != plugin_identity->schema_version) {
        return 0u;
    }
    if (NovaExtensionIdentity_HasValidSha256(host_identity) == 0u ||
        NovaExtensionIdentity_HasValidSha256(plugin_identity) == 0u) {
        return 0u;
    }
    for (i = 0u; i < NOVA_EXT_IDENTITY_SHA256_CAPACITY; ++i) {
        if (host_identity->sha256[i] != plugin_identity->sha256[i]) {
            return 0u;
        }
    }
    return 1u;
}

static inline uint32_t NovaPluginDescriptor_IsSizeValid(const NovaPluginDescriptor* descriptor) {
    return (descriptor != NOVA_EXT_NULL &&
            NovaExt_IsStructSizeValid(NovaExt_ReadStructSize(descriptor), NOVA_PLUGIN_DESCRIPTOR_REQUIRED_SIZE) != 0u)
               ? 1u
               : 0u;
}

static inline uint32_t NovaUpgradeRequest_IsSizeValid(const NovaUpgradeRequest* request) {
    return (request != NOVA_EXT_NULL &&
            NovaExt_IsStructSizeValid(NovaExt_ReadStructSize(request), NOVA_UPGRADE_REQUEST_REQUIRED_SIZE) != 0u)
               ? 1u
               : 0u;
}

static inline uint32_t NovaUpgrade_IsValidPhase(uint32_t phase) {
    return phase <= NOVA_UPGRADE_PHASE_MAX ? 1u : 0u;
}

#ifdef __cplusplus
}
#endif

#endif /* NOVA_EXTENSION_RELOAD_H */
