#pragma once

#include "../script/host_state.hpp"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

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

constexpr uint32_t kEnvelopeFlagFusionMask = 0x3u;
constexpr uint32_t kEnvelopeFlagAllowCrossTargetTest = 1u << 8;

struct EnvelopeHeader {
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

constexpr uint64_t kFnv1a64OffsetBasis = 14695981039346656037ULL;
constexpr uint64_t kFnv1a64Prime = 1099511628211ULL;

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

[[nodiscard]] inline uint64_t Fnv1a64Bytes(const uint8_t* data, size_t size) noexcept {
    uint64_t h = kFnv1a64OffsetBasis;
    if (!data) {
        return h;
    }
    for (size_t i = 0; i < size; ++i) {
        h = Fnv1a64UpdateByte(h, data[i]);
    }
    return h;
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

inline void WriteLe32(uint8_t* dst, uint32_t value) noexcept {
    dst[0] = static_cast<uint8_t>(value & 0xFFu);
    dst[1] = static_cast<uint8_t>((value >> 8u) & 0xFFu);
    dst[2] = static_cast<uint8_t>((value >> 16u) & 0xFFu);
    dst[3] = static_cast<uint8_t>((value >> 24u) & 0xFFu);
}

inline void WriteLe64(uint8_t* dst, uint64_t value) noexcept {
    WriteLe32(dst, static_cast<uint32_t>(value & 0xFFFFFFFFULL));
    WriteLe32(dst + 4, static_cast<uint32_t>((value >> 32u) & 0xFFFFFFFFULL));
}

[[nodiscard]] inline uint32_t ReadLe32(const uint8_t* src) noexcept {
    return static_cast<uint32_t>(src[0]) | (static_cast<uint32_t>(src[1]) << 8u) |
           (static_cast<uint32_t>(src[2]) << 16u) | (static_cast<uint32_t>(src[3]) << 24u);
}

[[nodiscard]] inline uint64_t ReadLe64(const uint8_t* src) noexcept {
    return static_cast<uint64_t>(ReadLe32(src)) | (static_cast<uint64_t>(ReadLe32(src + 4)) << 32u);
}

inline void EncodeEnvelopeHeader(const EnvelopeHeader& header, uint8_t out[kEnvelopeHeaderSize]) noexcept {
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
}

[[nodiscard]] inline int32_t DecodeAndValidateEnvelope(const uint8_t* bytes,
                                                       size_t totalLength,
                                                       uint32_t expectedDasSerializerVersion,
                                                       uint32_t expectedPointerSize,
                                                       uint64_t expectedLayoutDigest,
                                                       uint64_t expectedBindingDigest,
                                                       bool allowCrossTarget,
                                                       EnvelopeHeader& outHeader) noexcept {
    if (!bytes || totalLength < kEnvelopeHeaderSize) {
        return kCorruptPayload;
    }
    memcpy(outHeader.magic, bytes, 8u);
    if (memcmp(outHeader.magic, kEnvelopeMagic, 8u) != 0) {
        return kBadEnvelopeMagic;
    }
    outHeader.envelopeVersion = ReadLe32(bytes + 8u);
    outHeader.dasSerializerVersion = ReadLe32(bytes + 12u);
    outHeader.targetPointerSize = ReadLe32(bytes + 16u);
    outHeader.flags = ReadLe32(bytes + 20u);
    outHeader.layoutDigest = ReadLe64(bytes + 24u);
    outHeader.bindingDigest = ReadLe64(bytes + 32u);
    outHeader.payloadFnv64 = ReadLe64(bytes + 40u);
    outHeader.payloadSize = ReadLe32(bytes + 48u);
    outHeader.headerReserved0 = ReadLe32(bytes + 52u);
    outHeader.headerReserved1 = ReadLe64(bytes + 56u);

    if (outHeader.envelopeVersion != kEnvelopeVersion) {
        return kBadEnvelopeVersion;
    }
    if (outHeader.dasSerializerVersion != expectedDasSerializerVersion) {
        return kBadSerializerVersion;
    }
    if (!allowCrossTarget && outHeader.targetPointerSize != expectedPointerSize) {
        return kTargetMismatch;
    }
    if (outHeader.targetPointerSize != 4u && outHeader.targetPointerSize != 8u) {
        return kTargetMismatch;
    }
    if (outHeader.layoutDigest != expectedLayoutDigest) {
        return kLayoutDigestMismatch;
    }
    if (outHeader.bindingDigest != expectedBindingDigest) {
        return kBindingDigestMismatch;
    }
    if (outHeader.payloadSize == 0u || outHeader.payloadSize > kMaxEnvelopePayloadBytes) {
        return kCorruptPayload;
    }
    if (totalLength - kEnvelopeHeaderSize != static_cast<size_t>(outHeader.payloadSize)) {
        return kCorruptPayload;
    }
    const uint64_t actualFnv = Fnv1a64Bytes(bytes + kEnvelopeHeaderSize, outHeader.payloadSize);
    if (actualFnv != outHeader.payloadFnv64) {
        return kCorruptPayload;
    }
    return kOk;
}

static_assert(ComputeHostStateLayoutDigest(ExpectedHostStateLayout()) != 0ULL);
static_assert(ComputeCanonicalBindingDigest() != 0ULL);

} // namespace nova::restore_probe
