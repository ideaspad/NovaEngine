#pragma once

#include "../script/host_state.hpp"

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <type_traits>

namespace nova::restore_probe {

using nova::script_probe::ExpectedHostStateLayout;
using nova::script_probe::FieldLayout;
using nova::script_probe::HostBindings;
using nova::script_probe::HostState;
using nova::script_probe::HostStateLayout;
using nova::script_probe::ScoreEventFn;
using nova::script_probe::ValidateHostStateLayout;

constexpr int32_t kOk = nova::script_probe::kOk;
constexpr int32_t kNotReady = nova::script_probe::kNotReady;
constexpr int32_t kBadTick = nova::script_probe::kBadTick;
constexpr int32_t kLimit = nova::script_probe::kLimit;
constexpr int32_t kUnknownField = nova::script_probe::kUnknownField;
constexpr int32_t kBadLayout = nova::script_probe::kBadLayout;
constexpr int32_t kScriptPanic = nova::script_probe::kScriptPanic;
constexpr int32_t kMissingBinding = nova::script_probe::kMissingBinding;

constexpr int32_t kBadEnvelopeMagic = -60;
constexpr int32_t kBadEnvelopeVersion = -61;
constexpr int32_t kBadSerializerVersion = -62;
constexpr int32_t kTargetMismatch = -63;
constexpr int32_t kLayoutDigestMismatch = -64;
constexpr int32_t kBindingDigestMismatch = -65;
constexpr int32_t kCorruptPayload = -66;
constexpr int32_t kDeserializeFailed = -67;
constexpr int32_t kSimulateFailed = -68;
constexpr int32_t kMissingFunction = -69;
constexpr int32_t kSerializeFailed = -70;

constexpr uint8_t kEnvelopeMagic[8] = {'N', 'V', 'P', 'R', 'O', 'G', '0', '1'};
constexpr uint32_t kEnvelopeVersion = 1u;
constexpr uint32_t kEnvelopeHeaderSize = 64u;
constexpr uint32_t kMaxEnvelopePayloadBytes = 64u * 1024u * 1024u;
constexpr uint32_t kMaxEnvelopeTotalBytes = kEnvelopeHeaderSize + kMaxEnvelopePayloadBytes;

constexpr uint32_t kEnvelopeFlagFusionMask = 0x3u;
constexpr uint32_t kEnvelopeMaxFusionLevel = 2u;
constexpr uint32_t kEnvelopeFlagAllowCrossTargetTest = 1u << 8;
constexpr uint32_t kEnvelopeKnownFlagsMask = kEnvelopeFlagFusionMask | kEnvelopeFlagAllowCrossTargetTest;

static_assert(kMaxEnvelopeTotalBytes > kMaxEnvelopePayloadBytes);
static_assert(kMaxEnvelopePayloadBytes <= (UINT32_MAX - kEnvelopeHeaderSize));

struct alignas(8) EnvelopeHeader {
    uint8_t magic[8]{};
    uint32_t envelopeVersion = 0u;
    uint32_t dasSerializerVersion = 0u;
    uint32_t targetPointerSize = 0u;
    uint32_t flags = 0u;
    uint64_t layoutDigest = 0u;
    uint64_t bindingDigest = 0u;
    uint64_t payloadFnv64 = 0u;
    uint32_t payloadSize = 0u;
    uint32_t headerReserved0 = 0u;
    uint64_t headerReserved1 = 0u;
};

static_assert(sizeof(EnvelopeHeader) == kEnvelopeHeaderSize);
static_assert(alignof(EnvelopeHeader) == 8u);
static_assert(std::is_standard_layout_v<EnvelopeHeader>);
static_assert(std::is_trivially_copyable_v<EnvelopeHeader>);
static_assert(offsetof(EnvelopeHeader, magic) == 0u);
static_assert(offsetof(EnvelopeHeader, envelopeVersion) == 8u);
static_assert(offsetof(EnvelopeHeader, dasSerializerVersion) == 12u);
static_assert(offsetof(EnvelopeHeader, targetPointerSize) == 16u);
static_assert(offsetof(EnvelopeHeader, flags) == 20u);
static_assert(offsetof(EnvelopeHeader, layoutDigest) == 24u);
static_assert(offsetof(EnvelopeHeader, bindingDigest) == 32u);
static_assert(offsetof(EnvelopeHeader, payloadFnv64) == 40u);
static_assert(offsetof(EnvelopeHeader, payloadSize) == 48u);
static_assert(offsetof(EnvelopeHeader, headerReserved0) == 52u);
static_assert(offsetof(EnvelopeHeader, headerReserved1) == 56u);

static_assert(std::is_standard_layout_v<HostState>);
static_assert(std::is_trivially_copyable_v<HostState>);

[[nodiscard]] constexpr bool CheckEnvelopeRange(size_t totalLength, size_t offset, size_t count) noexcept {
    if (offset > totalLength) {
        return false;
    }
    return count <= (totalLength - offset);
}

[[nodiscard]] constexpr bool IsValidAllocSize(uint32_t sizeBytes) noexcept {
    return sizeBytes != 0u && sizeBytes <= kMaxEnvelopeTotalBytes;
}

[[nodiscard]] constexpr bool IsValidTargetPointerSize(uint32_t pointerSize) noexcept {
    return pointerSize == 4u || pointerSize == 8u;
}

[[nodiscard]] constexpr bool IsValidEnvelopeFlags(uint32_t flags) noexcept {
    if ((flags & ~kEnvelopeKnownFlagsMask) != 0u) {
        return false;
    }
    return (flags & kEnvelopeFlagFusionMask) <= kEnvelopeMaxFusionLevel;
}

constexpr uint64_t kFnv1a64OffsetBasis = 14695981039346656037ULL;
constexpr uint64_t kFnv1a64Prime = 1099511628211ULL;
constexpr uint32_t kCrc32ReflectedPoly = 0xEDB88320u;

[[nodiscard]] constexpr uint64_t Fnv1a64UpdateByte(uint64_t state, uint8_t byte) noexcept {
    return (state ^ static_cast<uint64_t>(byte)) * kFnv1a64Prime;
}

[[nodiscard]] constexpr uint64_t Fnv1a64UpdateU32(uint64_t state, uint32_t value) noexcept {
    state = Fnv1a64UpdateByte(state, static_cast<uint8_t>(value & 0xFFu));
    state = Fnv1a64UpdateByte(state, static_cast<uint8_t>((value >> 8u) & 0xFFu));
    state = Fnv1a64UpdateByte(state, static_cast<uint8_t>((value >> 16u) & 0xFFu));
    state = Fnv1a64UpdateByte(state, static_cast<uint8_t>((value >> 24u) & 0xFFu));
    return state;
}

[[nodiscard]] constexpr uint64_t Fnv1a64UpdateU64(uint64_t state, uint64_t value) noexcept {
    state = Fnv1a64UpdateU32(state, static_cast<uint32_t>(value & 0xFFFFFFFFULL));
    state = Fnv1a64UpdateU32(state, static_cast<uint32_t>((value >> 32u) & 0xFFFFFFFFULL));
    return state;
}

[[nodiscard]] constexpr uint64_t Fnv1a64UpdateCString(uint64_t state, const char* text) noexcept {
    if (!text) {
        return Fnv1a64UpdateByte(state, 0u);
    }
    for (size_t i = 0; text[i] != '\0'; ++i) {
        state = Fnv1a64UpdateByte(state, static_cast<uint8_t>(text[i]));
    }
    return Fnv1a64UpdateByte(state, 0u);
}

[[nodiscard]] constexpr uint64_t Fnv1a64Bytes(const uint8_t* data, size_t size) noexcept {
    uint64_t h = kFnv1a64OffsetBasis;
    if (!data || size == 0u) {
        return h;
    }
    for (size_t i = 0; i < size; ++i) {
        h = Fnv1a64UpdateByte(h, data[i]);
    }
    return h;
}

[[nodiscard]] constexpr uint32_t Crc32UpdateByte(uint32_t state, uint8_t byte) noexcept {
    uint32_t crc = state ^ static_cast<uint32_t>(byte);
    for (uint32_t bit = 0u; bit < 8u; ++bit) {
        const uint32_t mask = static_cast<uint32_t>(0u - (crc & 1u));
        crc = (crc >> 1u) ^ (kCrc32ReflectedPoly & mask);
    }
    return crc;
}

[[nodiscard]] constexpr uint32_t Crc32Bytes(const uint8_t* data, size_t size) noexcept {
    uint32_t crc = 0xFFFFFFFFu;
    if (!data || size == 0u) {
        return 0u;
    }
    for (size_t i = 0; i < size; ++i) {
        crc = Crc32UpdateByte(crc, data[i]);
    }
    return ~crc;
}

[[nodiscard]] constexpr uint64_t ComputeHostStateLayoutDigest(const HostStateLayout& layout) noexcept {
    uint64_t h = kFnv1a64OffsetBasis;
    h = Fnv1a64UpdateCString(h, "nova.host_state_layout.v1");
    h = Fnv1a64UpdateU32(h, layout.structSize);
    h = Fnv1a64UpdateU32(h, layout.structAlign);
    h = Fnv1a64UpdateU32(h, layout.fieldCount);
    for (uint32_t i = 0; i < layout.fieldCount && i < nova::script_probe::kHostStateFieldCount; ++i) {
        h = Fnv1a64UpdateCString(h, layout.fields[i].name);
        h = Fnv1a64UpdateU32(h, layout.fields[i].offset);
        h = Fnv1a64UpdateU32(h, layout.fields[i].size);
        h = Fnv1a64UpdateU32(h, layout.fields[i].align);
    }
    return h;
}

[[nodiscard]] constexpr uint64_t ComputeCanonicalBindingDigest() noexcept {
    uint64_t h = kFnv1a64OffsetBasis;
    h = Fnv1a64UpdateCString(h, "nova.host_bindings.v1");
    h = Fnv1a64UpdateCString(h, "module:nova_host");
    h = Fnv1a64UpdateU64(h, ComputeHostStateLayoutDigest(ExpectedHostStateLayout()));
    h = Fnv1a64UpdateCString(h, "fn:nova_host_validate_entity(u64,u64)->bool:accessExternal");
    h = Fnv1a64UpdateCString(h, "fn:nova_host_emit_score_event(u64,u64,i32,i32,i32)->void:modifyExternal");
    h = Fnv1a64UpdateCString(h, "entry:step_host_a(HostState&,i32,i32)->i32");
    h = Fnv1a64UpdateCString(h, "entry:trigger_panic(HostState&)->i32");
    return h;
}

constexpr void WriteLe32(uint8_t* dst, uint32_t value) noexcept {
    dst[0] = static_cast<uint8_t>(value & 0xFFu);
    dst[1] = static_cast<uint8_t>((value >> 8u) & 0xFFu);
    dst[2] = static_cast<uint8_t>((value >> 16u) & 0xFFu);
    dst[3] = static_cast<uint8_t>((value >> 24u) & 0xFFu);
}

constexpr void WriteLe64(uint8_t* dst, uint64_t value) noexcept {
    WriteLe32(dst, static_cast<uint32_t>(value & 0xFFFFFFFFULL));
    WriteLe32(dst + 4, static_cast<uint32_t>((value >> 32u) & 0xFFFFFFFFULL));
}

[[nodiscard]] constexpr uint32_t ReadLe32(const uint8_t* src) noexcept {
    return static_cast<uint32_t>(src[0]) | (static_cast<uint32_t>(src[1]) << 8u) |
           (static_cast<uint32_t>(src[2]) << 16u) | (static_cast<uint32_t>(src[3]) << 24u);
}

[[nodiscard]] constexpr uint64_t ReadLe64(const uint8_t* src) noexcept {
    return static_cast<uint64_t>(ReadLe32(src)) | (static_cast<uint64_t>(ReadLe32(src + 4)) << 32u);
}

[[nodiscard]] constexpr bool ReadLe32Checked(const uint8_t* bytes,
                                             size_t totalLength,
                                             size_t offset,
                                             uint32_t& outValue) noexcept {
    if (!bytes || !CheckEnvelopeRange(totalLength, offset, 4u)) {
        outValue = 0u;
        return false;
    }
    outValue = ReadLe32(bytes + offset);
    return true;
}

[[nodiscard]] constexpr bool ReadLe64Checked(const uint8_t* bytes,
                                             size_t totalLength,
                                             size_t offset,
                                             uint64_t& outValue) noexcept {
    if (!bytes || !CheckEnvelopeRange(totalLength, offset, 8u)) {
        outValue = 0u;
        return false;
    }
    outValue = ReadLe64(bytes + offset);
    return true;
}

[[nodiscard]] inline bool EncodeEnvelopeHeaderChecked(const EnvelopeHeader& header,
                                                      uint8_t* out,
                                                      size_t outCapacity) noexcept {
    if (!out || outCapacity < kEnvelopeHeaderSize) {
        return false;
    }
    memcpy(out, header.magic, 8u);
    WriteLe32(out + 8u, header.envelopeVersion);
    WriteLe32(out + 12u, header.dasSerializerVersion);
    WriteLe32(out + 16u, header.targetPointerSize);
    WriteLe32(out + 20u, header.flags);
    WriteLe64(out + 24u, header.layoutDigest);
    WriteLe64(out + 32u, header.bindingDigest);
    WriteLe64(out + 40u, header.payloadFnv64);
    WriteLe32(out + 48u, header.payloadSize);
    WriteLe32(out + 52u, header.headerReserved0);
    WriteLe64(out + 56u, header.headerReserved1);
    return true;
}

inline void EncodeEnvelopeHeader(const EnvelopeHeader& header, uint8_t out[kEnvelopeHeaderSize]) noexcept {
    (void)EncodeEnvelopeHeaderChecked(header, out, kEnvelopeHeaderSize);
}

[[nodiscard]] inline int32_t DecodeAndValidateEnvelope(const uint8_t* bytes,
                                                       size_t totalLength,
                                                       uint32_t expectedDasSerializerVersion,
                                                       uint32_t expectedPointerSize,
                                                       uint64_t expectedLayoutDigest,
                                                       uint64_t expectedBindingDigest,
                                                       bool allowCrossTarget,
                                                       EnvelopeHeader& outHeader) noexcept {
    outHeader = EnvelopeHeader{};

    if (!bytes || totalLength < kEnvelopeHeaderSize || totalLength > static_cast<size_t>(kMaxEnvelopeTotalBytes)) {
        return kCorruptPayload;
    }
    if (expectedDasSerializerVersion == 0u) {
        return kBadSerializerVersion;
    }
    if (!IsValidTargetPointerSize(expectedPointerSize)) {
        return kTargetMismatch;
    }
    if (expectedLayoutDigest == 0u) {
        return kLayoutDigestMismatch;
    }
    if (expectedBindingDigest == 0u) {
        return kBindingDigestMismatch;
    }

    EnvelopeHeader parsed{};
    memcpy(parsed.magic, bytes, 8u);
    if (memcmp(parsed.magic, kEnvelopeMagic, 8u) != 0) {
        return kBadEnvelopeMagic;
    }
    parsed.envelopeVersion = ReadLe32(bytes + 8u);
    parsed.dasSerializerVersion = ReadLe32(bytes + 12u);
    parsed.targetPointerSize = ReadLe32(bytes + 16u);
    parsed.flags = ReadLe32(bytes + 20u);
    parsed.layoutDigest = ReadLe64(bytes + 24u);
    parsed.bindingDigest = ReadLe64(bytes + 32u);
    parsed.payloadFnv64 = ReadLe64(bytes + 40u);
    parsed.payloadSize = ReadLe32(bytes + 48u);
    parsed.headerReserved0 = ReadLe32(bytes + 52u);
    parsed.headerReserved1 = ReadLe64(bytes + 56u);

    if (parsed.envelopeVersion != kEnvelopeVersion) {
        return kBadEnvelopeVersion;
    }
    if (parsed.dasSerializerVersion == 0u || parsed.dasSerializerVersion != expectedDasSerializerVersion) {
        return kBadSerializerVersion;
    }
    if (!IsValidTargetPointerSize(parsed.targetPointerSize)) {
        return kTargetMismatch;
    }
    if (!allowCrossTarget && parsed.targetPointerSize != expectedPointerSize) {
        return kTargetMismatch;
    }
    if (!IsValidEnvelopeFlags(parsed.flags)) {
        return kCorruptPayload;
    }
    if (parsed.headerReserved0 != 0u) {
        return kCorruptPayload;
    }
    if (parsed.layoutDigest != expectedLayoutDigest) {
        return kLayoutDigestMismatch;
    }
    if (parsed.bindingDigest != expectedBindingDigest) {
        return kBindingDigestMismatch;
    }
    if (parsed.payloadSize == 0u || parsed.payloadSize > kMaxEnvelopePayloadBytes) {
        return kCorruptPayload;
    }
    const size_t availablePayload = totalLength - kEnvelopeHeaderSize;
    if (availablePayload != static_cast<size_t>(parsed.payloadSize)) {
        return kCorruptPayload;
    }
    if (!CheckEnvelopeRange(totalLength, kEnvelopeHeaderSize, static_cast<size_t>(parsed.payloadSize))) {
        return kCorruptPayload;
    }
    const uint64_t actualFnv = Fnv1a64Bytes(bytes + kEnvelopeHeaderSize, static_cast<size_t>(parsed.payloadSize));
    if (actualFnv != parsed.payloadFnv64) {
        return kCorruptPayload;
    }

    outHeader = parsed;
    return kOk;
}

static_assert(ComputeHostStateLayoutDigest(ExpectedHostStateLayout()) != 0ULL);
static_assert(ComputeCanonicalBindingDigest() != 0ULL);

} // namespace nova::restore_probe
