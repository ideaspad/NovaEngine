#ifndef NOVA_TEST_V04_VECTORS_H
#define NOVA_TEST_V04_VECTORS_H

#include "v04.h"

/* Shared native/managed fixtures. Use target-endian words in memory. The input
   contains up to five words, including the interior padding in V04h. Pass the
   values, never the in-process pointer to the name, across a language boundary.
   Begin with a live token and the exact header. Apply one mutation before use.
   Every failed case must leave all output bytes at 0xa5. */
enum {
    V04_NORMAL, V04_NULL_BOTH, V04_NULL_INPUT, V04_NULL_OUTPUT,
    V04_UNALIGNED_INPUT, V04_UNALIGNED_OUTPUT, V04_BAD_VERSION,
    V04_SHORT_HEADER, V04_STALE_TOKEN
};

typedef struct V04Vector {
    const char* name;
    uint32_t count;
    uint32_t stride;
    uint32_t readable;
    uint32_t capacity;
    uint32_t mutation;
    uint32_t input[5];
    V04Result expected;
} V04Vector;

/* For all successes, compare the first writtenCount * 8 bytes against these
   tightly packed records and verify the untouched suffix of the output. */
static const uint32_t kV04Output[] = {7, 2, 9, 4};
static const V04Vector kV04Vectors[] = {
    {"V04a", 2, 8, 16, 16, V04_NORMAL, {7, 2, 9, 4}, {V04_OK, 16, 2}},
    {"V04b", 1, 8, 16, 16, V04_NORMAL, {7, 2, 9, 4}, {V04_OK, 8, 1}},
    {"V04c", 0, 1, 0, 0, V04_NULL_BOTH, {0}, {V04_OK, 0, 0}},
    {"V04d", 536870912, 8, 16, 16, V04_NORMAL, {7, 2, 9, 4}, {V04_OVERFLOW, 0, 0}},
    {"V04e", 2, 8, 15, 16, V04_NORMAL, {7, 2, 9, 4}, {V04_INVALID, 0, 0}},
    {"V04f", 2, 8, 16, 8, V04_NORMAL, {7, 2, 9, 3}, {V04_STALE, 0, 0}},
    {"V04f-repair", 2, 8, 16, 8, V04_NORMAL, {7, 2, 9, 4}, {V04_CAPACITY, 16, 0}},
    {"V04g", 2, 8, 16, 0, V04_NULL_OUTPUT, {7, 2, 9, 4}, {V04_CAPACITY, 16, 0}},
    {"V04h", 2, 12, 20, 16, V04_NORMAL, {7, 2, 0xccccccccu, 9, 4}, {V04_OK, 16, 2}},
    {"version", 2, 8, 16, 16, V04_BAD_VERSION, {7, 2, 9, 4}, {V04_INCOMPATIBLE, 0, 0}},
    {"bytes", 2, 8, 16, 16, V04_SHORT_HEADER, {7, 2, 9, 4}, {V04_INCOMPATIBLE, 0, 0}},
    {"stale", 2, 8, 16, 16, V04_STALE_TOKEN, {7, 2, 9, 4}, {V04_STALE, 0, 0}},
    {"empty-stale", 0, 0, 0, 0, V04_STALE_TOKEN, {0}, {V04_STALE, 0, 0}},
    {"empty-version", 0, 0, 0, 0, V04_BAD_VERSION, {0}, {V04_INCOMPATIBLE, 0, 0}},
    {"stride-short", 2, 4, 16, 16, V04_NORMAL, {7, 2, 9, 4}, {V04_INVALID, 0, 0}},
    {"stride-odd", 2, 9, 17, 16, V04_NORMAL, {7, 2, 9, 4}, {V04_INVALID, 0, 0}},
    {"stride-overflow", 2, 0xfffffffcu, 16, 16, V04_NORMAL, {7, 2, 9, 4}, {V04_OVERFLOW, 0, 0}},
    {"input-null", 2, 8, 16, 16, V04_NULL_INPUT, {7, 2, 9, 4}, {V04_INVALID, 0, 0}},
    {"output-null", 2, 8, 16, 16, V04_NULL_OUTPUT, {7, 2, 9, 4}, {V04_INVALID, 0, 0}},
    {"input-alignment", 2, 8, 16, 16, V04_UNALIGNED_INPUT, {7, 2, 9, 4}, {V04_INVALID, 0, 0}},
    {"output-alignment", 2, 8, 16, 16, V04_UNALIGNED_OUTPUT, {7, 2, 9, 4}, {V04_INVALID, 0, 0}},
    {"capacity-minus-one", 2, 8, 16, 15, V04_NORMAL, {7, 2, 9, 4}, {V04_CAPACITY, 16, 0}},
};

#endif
