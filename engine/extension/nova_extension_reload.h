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
typedef struct NovaExtensionIdentity {
    uint32_t major;
    uint32_t minor;
    uint32_t schema_version;
    char sha256[65];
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

#ifdef __cplusplus
}
#endif
#endif
