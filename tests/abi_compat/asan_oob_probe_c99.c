/* Standalone C99 sanitizer self-check probe.
 * -DNOVA_PROBE_OLD_BUG: reproduces the exact pre-fix nova_extension.c:153
 *   whole-struct assignment over-read when a v1.2 host copies a heap-exact
 *   v1.0 NovaLanguageTableV1 (must crash under Emscripten ASan!).
 * -DNOVA_PROBE_FIXED_COPY: executes the bounded prefix copy fix (must pass
 *   cleanly under ASan and UBSan with zeroed tail bytes).
 * -DNOVA_PROBE_UBSAN: triggers signed integer overflow to prove UBSan is live. */

#include "abi_v1_versions.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if (defined(NOVA_PROBE_OLD_BUG) + defined(NOVA_PROBE_FIXED_COPY) + defined(NOVA_PROBE_UBSAN)) != 1
#error "Define exactly one of NOVA_PROBE_OLD_BUG, NOVA_PROBE_FIXED_COPY, or NOVA_PROBE_UBSAN"
#endif

/* Compile-time size/alignment preconditions proving the v1.0->v1.2 OOB probe is meaningful. */
NOVA_ABI_V1_STATIC_ASSERT(NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE == sizeof(NovaLanguageTableV1),
                          probe_v10_required_eq_sizeof);
NOVA_ABI_V1_STATIC_ASSERT(sizeof(NovaLanguageTableV1) < sizeof(NovaLanguageTableV1_2),
                          probe_v10_strictly_shorter_than_v12);
NOVA_ABI_V1_STATIC_ASSERT(offsetof(NovaLanguageTableV1_2, hot_reload_protocol) >= sizeof(NovaLanguageTableV1),
                          probe_v11_tail_past_v10);
NOVA_ABI_V1_STATIC_ASSERT(offsetof(NovaLanguageTableV1_2, memory_budget_bytes) >= sizeof(NovaLanguageTableV1_1),
                          probe_v12_tail_past_v11);

#if !defined(NOVA_PROBE_FIXED_COPY)
static volatile uint64_t g_sink = 0u;
#endif

int main(void) {
#if defined(NOVA_PROBE_UBSAN)
    volatile int32_t x = INT32_MAX;
    int32_t y = x + 1;
    g_sink = (uint64_t)(uint32_t)y;
    printf("UBSAN_NOT_CAUGHT %llu\n", (unsigned long long)g_sink);
    return 0;
#elif defined(NOVA_PROBE_OLD_BUG)
    NovaLanguageTableV1* v10_short = (NovaLanguageTableV1*)malloc(sizeof(NovaLanguageTableV1));
    NovaLanguageTableV1_2 dst;
    if (v10_short == NULL) {
        return 2;
    }
    if (((uintptr_t)v10_short % (uintptr_t)NOVA_ABI_V1_ALIGNOF(NovaLanguageTableV1_2, LanguageTableV1_2)) != 0u) {
        free(v10_short);
        printf("ASAN_OLD_BUG_UNALIGNED_MALLOC\n");
        return 4;
    }
    memset(v10_short, 0, sizeof(*v10_short));
    v10_short->struct_size = (uint32_t)sizeof(NovaLanguageTableV1);
    v10_short->abi_major = NOVA_EXT_ABI_MAJOR;
    v10_short->abi_minor = NOVA_EXT_ABI_MINOR_V1_0;
    /* Pre-fix whole-struct read past heap-exact v1.0 allocation: */
    dst = *(const NovaLanguageTableV1_2*)(const void*)v10_short;
    g_sink = dst.memory_budget_bytes + dst.hot_reload_protocol;
    free(v10_short);
    printf("ASAN_OLD_BUG_NOT_CAUGHT %llu\n", (unsigned long long)g_sink);
    return 0;
#elif defined(NOVA_PROBE_FIXED_COPY)
    NovaLanguageTableV1* v10_short = (NovaLanguageTableV1*)malloc(sizeof(NovaLanguageTableV1));
    NovaLanguageTableV1_2 dst;
    const uint32_t expected_caps = NOVA_LANG_CAP_COMPILE_SOURCE | NOVA_LANG_CAP_HOT_RELOAD;
    uint32_t declared_size;
    size_t copy_size;
    size_t tail_idx;
    const unsigned char* dst_bytes;
    if (v10_short == NULL) {
        return 2;
    }
    memset(v10_short, 0, sizeof(*v10_short));
    v10_short->struct_size = (uint32_t)sizeof(NovaLanguageTableV1);
    v10_short->abi_major = NOVA_EXT_ABI_MAJOR;
    v10_short->abi_minor = NOVA_EXT_ABI_MINOR_V1_0;
    v10_short->capabilities = expected_caps;

    declared_size = NovaExt_ReadStructSize(v10_short);
    if (NovaExt_IsStructSizeValid(declared_size, NOVA_LANGUAGE_TABLE_V1_REQUIRED_SIZE) == 0u) {
        free(v10_short);
        printf("FIXED_COPY_SHORT_STRUCT\n");
        return 4;
    }
    memset(&dst, 0xA5, sizeof(dst));
    copy_size = NovaExt_ClampedPrefixSize(declared_size, sizeof(dst));
    memset(&dst, 0, sizeof(dst));
    memcpy(&dst, v10_short, copy_size);
    dst.struct_size = (uint32_t)copy_size;

    free(v10_short);
    if (dst.struct_size != sizeof(NovaLanguageTableV1) || dst.abi_major != NOVA_EXT_ABI_MAJOR ||
        dst.abi_minor != NOVA_EXT_ABI_MINOR_V1_0 || dst.capabilities != expected_caps ||
        dst.hot_reload_protocol != 0u || dst.reserved_v11 != 0u || dst.on_hot_reload != NULL ||
        dst.memory_budget_bytes != 0u || dst.memory_stats != NULL) {
        printf("FIXED_COPY_TAIL_NONZERO\n");
        return 3;
    }
    dst_bytes = (const unsigned char*)(const void*)&dst;
    for (tail_idx = sizeof(NovaLanguageTableV1); tail_idx < sizeof(dst); ++tail_idx) {
        if (dst_bytes[tail_idx] != 0u) {
            printf("FIXED_COPY_TAIL_BYTE_NONZERO offset=%u\n", (unsigned)tail_idx);
            return 3;
        }
    }
    printf("FIXED_COPY_PASS struct_size=%u\n", (unsigned)dst.struct_size);
    return 0;
#endif
}
