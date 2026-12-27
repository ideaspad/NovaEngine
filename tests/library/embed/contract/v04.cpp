#include "v04.h"

#include <nova/runtime.hpp>

#include <stddef.h>
#include <string.h>

namespace {

constexpr uint32_t kRecordBytes = 8;
static_assert(offsetof(V04Batch, input) == 32 && offsetof(V04Batch, output) == 32 + sizeof(void*));
static_assert(sizeof(V04Batch) == 32 + sizeof(void*) * 2 && sizeof(V04Result) == 12);

bool ValidAddress(uintptr_t start, uint32_t bytes) noexcept {
    return start != 0 && start % 4 == 0 && bytes <= UINTPTR_MAX - start;
}

V04Result RoundTrip(const V04Batch batch, uintptr_t descriptor) noexcept {
    nova::RuntimeInfo info{};
    const nova::Status status = nova::QueryRuntime({batch.id, batch.generation}, info);
    if (status == nova::Status::WrongThread) {
        return {V04_WRONG_THREAD, 0, 0};
    }
    if (status != nova::Status::Ok) {
        return {V04_STALE, 0, 0};
    }
    if (info.state != nova::RuntimeState::Ready || info.stopRequested) {
        return {V04_NOT_READY, 0, 0};
    }
    if (!batch.count) {
        return {V04_OK, 0, 0};
    }

    const uint64_t readSize = static_cast<uint64_t>(batch.count - 1) * batch.stride + kRecordBytes;
    const uint64_t writeSize = static_cast<uint64_t>(batch.count) * kRecordBytes;
    if (readSize > UINT32_MAX || writeSize > UINT32_MAX) {
        return {V04_OVERFLOW, 0, 0};
    }
    const uint32_t readBytes = static_cast<uint32_t>(readSize);
    const uint32_t required = static_cast<uint32_t>(writeSize);
    const uintptr_t source = reinterpret_cast<uintptr_t>(batch.input);
    if (batch.stride < kRecordBytes || batch.stride % 4 != 0 || batch.readableBytes < readBytes ||
        !ValidAddress(source, readBytes)) {
        return {V04_INVALID, 0, 0};
    }
    const unsigned char* input = static_cast<const unsigned char*>(batch.input);
    // Read host-endian fields without aliasing foreign arrays. Validate even the
    // last generation before reporting output capacity or writing any record.
    for (uint32_t i = 0; i < batch.count; ++i) {
        uint32_t record[2]{};
        memcpy(record, input + i * batch.stride, kRecordBytes);
        if (!((record[0] == 7 && record[1] == 2) || (record[0] == 9 && record[1] == 4))) {
            return {V04_STALE, 0, 0};
        }
    }
    if (batch.capacityBytes < required) {
        return {V04_CAPACITY, required, 0};
    }
    const uintptr_t target = reinterpret_cast<uintptr_t>(batch.output);
    if (!ValidAddress(target, required) || (source < target + required && target < source + readBytes) ||
        (descriptor < target + required && target < descriptor + sizeof(V04Batch))) {
        return {V04_INVALID, 0, 0};
    }
    unsigned char* output = static_cast<unsigned char*>(batch.output);
    for (uint32_t i = 0; i < batch.count; ++i) {
        memcpy(output + i * kRecordBytes, input + i * batch.stride, kRecordBytes);
    }
    return {V04_OK, required, batch.count};
}

} // namespace

extern "C" void NOVA_CALL V04RoundTrip(const V04Batch* batch, V04Result* result) {
    if (!result) {
        return;
    }
    if (!batch || batch->version != V04_VERSION || batch->bytes != sizeof(V04Batch)) {
        *result = {V04_INCOMPATIBLE, 0, 0};
        return;
    }
    *result = RoundTrip(*batch, reinterpret_cast<uintptr_t>(batch));
}
