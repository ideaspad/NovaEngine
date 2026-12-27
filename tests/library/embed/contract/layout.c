#include "v04.h"

#include <stddef.h>
#include <stdio.h>

/* C99 has no _Alignof. The leading byte makes the field's alignment visible. */
struct AlignedBatch {
    char prefix;
    V04Batch value;
};

struct AlignedResult {
    char prefix;
    V04Result value;
};

/* Compare the actual C layout against the consuming C++ translation unit. */
int NOVA_CALL CheckV04Layout(const size_t* expected, size_t count) {
    const uint16_t one = 1;
    const int little = *(const unsigned char*)&one == 1;
    const size_t layout[] = {
        sizeof(void*), sizeof(V04Batch), offsetof(struct AlignedBatch, value),
        offsetof(V04Batch, version), offsetof(V04Batch, bytes),
        offsetof(V04Batch, id), offsetof(V04Batch, generation),
        offsetof(V04Batch, count), offsetof(V04Batch, stride),
        offsetof(V04Batch, readableBytes), offsetof(V04Batch, capacityBytes),
        offsetof(V04Batch, input), offsetof(V04Batch, output),
        sizeof(V04Result), offsetof(struct AlignedResult, value),
        offsetof(V04Result, status), offsetof(V04Result, requiredBytes), offsetof(V04Result, writtenCount)
    };
    const char* names[] = {
        "pointer", "batch.size", "batch.align", "version", "bytes", "id", "generation", "count", "stride",
        "readableBytes", "capacityBytes", "input", "output", "result.size", "result.align",
        "status", "requiredBytes", "writtenCount"
    };
    size_t i;
#ifdef _WIN32
    const char* convention = "__cdecl";
#else
    const char* convention = "C-default";
#endif
    printf("V04 version=%d endian=%s calling=%s pointerBits=%zu\n", V04_VERSION, little ? "LE" : "BE",
           convention, sizeof(void*) * 8);
    if (count != sizeof(layout) / sizeof(layout[0]) || count != sizeof(names) / sizeof(names[0])) {
        return 0;
    }
    for (i = 0; i < count; ++i) {
        printf("%s=%zu%c", names[i], layout[i], i + 1 == count ? '\n' : ' ');
        if (expected[i] != layout[i]) {
            fprintf(stderr, "C++ expected %s=%zu\n", names[i], expected[i]);
            return 0;
        }
    }
    return 1;
}

/* Call the implementation from C as well as consuming its data from C++. */
void NOVA_CALL InvokeV04FromC(const V04Batch* batch, V04Result* result) {
    V04RoundTrip(batch, result);
}
