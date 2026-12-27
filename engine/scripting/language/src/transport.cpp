#include "detail.hpp"

#include <stdint.h>
#include <string.h>

namespace nova::language::detail {
namespace {

constexpr uint32_t kRecordBytes = 2 * sizeof(uint32_t);

// Callers keep all storage accessible and stable until return. Check the
// declared extents here without forming a pointer past an invalid range.
bool ValidRange(const void* data, uintptr_t bytes, uintptr_t alignment) noexcept {
    const uintptr_t address = reinterpret_cast<uintptr_t>(data);
    return address && address % alignment == 0 && bytes <= UINTPTR_MAX - address;
}

bool Overlap(const void* first, uintptr_t firstBytes, const void* second, uintptr_t secondBytes) noexcept {
    if (!first || !second || !firstBytes || !secondBytes) {
        return false;
    }
    const uintptr_t a = reinterpret_cast<uintptr_t>(first);
    const uintptr_t b = reinterpret_cast<uintptr_t>(second);
    return a <= b ? b - a < firstBytes : a - b < secondBytes;
}

template <typename Descriptor>
bool Writable(const Descriptor& data, const NovaLangScope* scope, uintptr_t alignment) noexcept {
    return ValidRange(data.output, data.capacityBytes, alignment) &&
           !Overlap(data.output, data.capacityBytes, data.input, data.readableBytes) &&
           !Overlap(data.output, data.capacityBytes, &data, sizeof(data)) &&
           !Overlap(data.output, data.capacityBytes, scope, sizeof(*scope));
}

NovaLangResult TransferBatch(const NovaLangBatch& batch, const NovaLangScope* scope, const HostHooks& hooks) noexcept {
    if (!batch.count) {
        return {NOVA_LANG_OK, 0, 0};
    }
    const uint64_t readBytes = static_cast<uint64_t>(batch.count - 1) * batch.stride + kRecordBytes;
    const uint64_t writeBytes = static_cast<uint64_t>(batch.count) * kRecordBytes;
    if (readBytes > UINT32_MAX || writeBytes > UINT32_MAX) {
        return {NOVA_LANG_OVERFLOW, 0, 0};
    }
    if (batch.stride < kRecordBytes || batch.stride % 4 || readBytes > batch.readableBytes ||
        !ValidRange(batch.input, batch.readableBytes, 4)) {
        return {NOVA_LANG_INVALID, 0, 0};
    }
    if (!hooks.isLive) {
        return {NOVA_LANG_UNSUPPORTED, 0, 0};
    }

    // No record becomes visible until the entire input has passed validation.
    // Copy the host-endian pair without aliasing a foreign array as uint32_t*.
    const unsigned char* input = static_cast<const unsigned char*>(batch.input);
    for (uint32_t i = 0; i < batch.count; ++i) {
        uint32_t record[2]{};
        memcpy(record, input + i * batch.stride, kRecordBytes);
        if (!hooks.isLive(hooks.context, record[0], record[1])) {
            return {NOVA_LANG_STALE, 0, 0};
        }
    }
    const uint32_t required = static_cast<uint32_t>(writeBytes);
    if (required > batch.capacityBytes) {
        return {NOVA_LANG_CAPACITY, required, 0};
    }
    if (!Writable(batch, scope, 4)) {
        return {NOVA_LANG_INVALID, 0, 0};
    }
    unsigned char* output = static_cast<unsigned char*>(batch.output);
    if (batch.stride == kRecordBytes) {
        memcpy(output, input, required);
    } else {
        for (uint32_t i = 0; i < batch.count; ++i) {
            memcpy(output + i * kRecordBytes, input + i * batch.stride, kRecordBytes);
        }
    }
    return {NOVA_LANG_OK, required, batch.count};
}

bool ValidUtf8(const uint8_t* input, uint32_t length) noexcept {
    uint32_t i = 0;
    while (i < length) {
        const uint8_t lead = input[i++];
        if (lead < 0x80) {
            continue;
        }
        if (lead < 0xc2 || lead > 0xf4) {
            return false;
        }
        const uint32_t tails = lead < 0xe0 ? 1u : (lead < 0xf0 ? 2u : 3u);
        if (tails > length - i) {
            return false;
        }
        // Restrict the first continuation to exclude overlong forms,
        // surrogate code points and values above U+10FFFF.
        const uint8_t second = input[i];
        if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) ||
            (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90)) {
            return false;
        }
        for (uint32_t j = 0; j < tails; ++j) {
            if ((input[i++] & 0xc0) != 0x80) {
                return false;
            }
        }
    }
    return true;
}

NovaLangTextResult TransferText(const NovaLangText& text, const NovaLangScope* scope, const HostHooks&) noexcept {
    if (text.reserved || text.lengthBytes > text.readableBytes) {
        return {NOVA_LANG_INVALID, 0, 0};
    }
    if (!text.lengthBytes) {
        return {NOVA_LANG_OK, 0, 0};
    }
    if (!ValidRange(text.input, text.readableBytes, 1)) {
        return {NOVA_LANG_INVALID, 0, 0};
    }
    if (!ValidUtf8(text.input, text.lengthBytes)) {
        return {NOVA_LANG_INVALID_UTF8, 0, 0};
    }
    if (text.capacityBytes < text.lengthBytes) {
        return {NOVA_LANG_CAPACITY, text.lengthBytes, 0};
    }
    if (!Writable(text, scope, 1)) {
        return {NOVA_LANG_INVALID, 0, 0};
    }
    memcpy(text.output, text.input, text.lengthBytes);
    return {NOVA_LANG_OK, text.lengthBytes, text.lengthBytes};
}

template <typename Descriptor, typename Result>
uint32_t Transfer(const NovaLangScope* scope, const Descriptor* data, Result* result,
                  Result (*apply)(const Descriptor&, const NovaLangScope*, const HostHooks&) noexcept) noexcept {
    // A malformed result has no independent storage for an error report.
    if (!ValidRange(result, sizeof(Result), alignof(Result)) ||
        Overlap(result, sizeof(Result), data, sizeof(Descriptor)) ||
        Overlap(result, sizeof(Result), scope, sizeof(NovaLangScope))) {
        return NOVA_LANG_INVALID;
    }
    // Only the version and size prefix is readable until it agrees.
    if (!ValidRange(data, sizeof(Descriptor), alignof(Descriptor)) ||
        data->version != NOVA_LANG_VERSION || data->bytes != sizeof(Descriptor)) {
        *result = {NOVA_LANG_INCOMPATIBLE, 0, 0};
        return result->status;
    }
    if (Overlap(result, sizeof(Result), data->input, data->readableBytes) ||
        Overlap(result, sizeof(Result), data->output, data->capacityBytes)) {
        return NOVA_LANG_INVALID;
    }
    HostHooks hooks{};
    const uint32_t status = ResolveTransport(scope, data->id, data->generation, hooks);
    *result = status == NOVA_LANG_OK ? apply(*data, scope, hooks) : Result{status, 0, 0};
    return result->status;
}

} // namespace

uint32_t NOVA_LANG_CALL Batch(const NovaLangScope* scope, const NovaLangBatch* batch, NovaLangResult* result) noexcept {
    return Transfer(scope, batch, result, TransferBatch);
}

uint32_t NOVA_LANG_CALL CopyUtf8(const NovaLangScope* scope, const NovaLangText* text,
                                NovaLangTextResult* result) noexcept {
    return Transfer(scope, text, result, TransferText);
}

} // namespace nova::language::detail
