#ifndef NOVA_TEST_V04_H
#define NOVA_TEST_V04_H

#include <stdint.h>

#if defined(_WIN32)
#define NOVA_CALL __cdecl
#else
#define NOVA_CALL
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum {
    V04_VERSION = 1,
    V04_OK = 0,
    V04_INCOMPATIBLE = 1,
    V04_INVALID = 2,
    V04_STALE = 3,
    V04_WRONG_THREAD = 4,
    V04_OVERFLOW = 5,
    V04_CAPACITY = 6,
    V04_NOT_READY = 7
};

/* Sample only. All sizes are in bytes. The prefix must be readable, and the caller
   owns both ranges until return. Neither range may be changed concurrently.
   Output must not overlap the input records or the batch descriptor. */
typedef struct V04Batch {
    uint32_t version;
    uint32_t bytes;
    uint32_t id;
    uint32_t generation;
    uint32_t count;
    uint32_t stride;
    uint32_t readableBytes;
    uint32_t capacityBytes;
    const void* input;
    void* output;
} V04Batch;

typedef struct V04Result {
    uint32_t status;
    uint32_t requiredBytes;
    uint32_t writtenCount;
} V04Result;

/* Result storage is required and separate from the batch and both ranges.
   On failure only V04_CAPACITY supplies a nonzero requiredBytes. */
void NOVA_CALL V04RoundTrip(const V04Batch* batch, V04Result* result);

#ifdef __cplusplus
}
#endif
#endif
