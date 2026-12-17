#pragma once

// Zero-STL 64-byte NVPROG01 envelope codec & binding/layout digest for Tier B.

#include "world_contract.hpp"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace nova::budget2d {

inline constexpr uint8_t kNvprogMagic[8] = {'N', 'V', 'P', 'R', 'O', 'G', '0', '1'};
inline constexpr uint32_t kNvprogEnvelopeVersion = 1u;
inline constexpr uint32_t kNvprogHeaderSize = 64u;
inline constexpr uint32_t kNvprogMaxPayloadBytes = 8u * 1024u * 1024u;

struct NvprogEnvelopeHeader {
    uint8_t magic[8]{};
    uint32_t envelopeVersion = 0u;
    uint32_t dasSerializerVersion = 0u;
    uint32_t targetPointerSize = 0u;
    uint32_t flags = 0u;
    uint64_t layoutDigest = 0u;
    uint64_t bindingDigest = 0u;
    uint64_t payloadFnv64 = 0u;
    uint32_t payloadSize = 0u;
    uint32_t reserved0 = 0u;
    uint64_t moduleSemanticHash = 0u;
};

static_assert(sizeof(NvprogEnvelopeHeader) == kNvprogHeaderSize);

[[nodiscard]] constexpr uint64_t FnvMixByte(uint64_t state, uint8_t b) noexcept {
    return (state ^ static_cast<uint64_t>(b)) * UINT64_C(1099511628211);
}

[[nodiscard]] constexpr uint64_t FnvMixStr(uint64_t state, const char* s) noexcept {
    if (s == nullptr) {
        return FnvMixByte(state, 0u);
    }
    for (size_t i = 0u; s[i] != '\0'; ++i) {
        state = FnvMixByte(state, static_cast<uint8_t>(s[i]));
    }
    return FnvMixByte(state, 0u);
}

[[nodiscard]] inline uint64_t Fnv64Bytes(const uint8_t* data, size_t len) noexcept {
    uint64_t h = UINT64_C(14695981039346656037);
    if (data == nullptr) {
        return h;
    }
    for (size_t i = 0u; i < len; ++i) {
        h = FnvMixByte(h, data[i]);
    }
    return h;
}

[[nodiscard]] constexpr uint64_t ComputeWorldLayoutDigest() noexcept {
    uint64_t h = UINT64_C(14695981039346656037);
    h = FnvMixStr(h, "nova.budget2d.world_state.v1");
    h = FnvMixU32(h, static_cast<uint32_t>(sizeof(WorldState)));
    h = FnvMixU32(h, static_cast<uint32_t>(alignof(WorldState)));
    h = FnvMixU32(h, static_cast<uint32_t>(sizeof(WorldEntity)));
    h = FnvMixU32(h, static_cast<uint32_t>(offsetof(WorldState, worldKey)));
    h = FnvMixU32(h, static_cast<uint32_t>(offsetof(WorldState, rngState)));
    h = FnvMixU32(h, static_cast<uint32_t>(offsetof(WorldState, stateChecksum)));
    h = FnvMixU32(h, static_cast<uint32_t>(offsetof(WorldState, levelId)));
    h = FnvMixU32(h, static_cast<uint32_t>(offsetof(WorldState, tick)));
    h = FnvMixU32(h, static_cast<uint32_t>(offsetof(WorldState, score)));
    h = FnvMixU32(h, static_cast<uint32_t>(offsetof(WorldState, scoreDelta)));
    h = FnvMixU32(h, static_cast<uint32_t>(offsetof(WorldState, playerX)));
    h = FnvMixU32(h, static_cast<uint32_t>(offsetof(WorldState, playerY)));
    h = FnvMixU32(h, static_cast<uint32_t>(offsetof(WorldState, entities)));
    return h;
}

[[nodiscard]] constexpr uint64_t ComputeBudgetBindingDigest() noexcept {
    uint64_t h = UINT64_C(14695981039346656037);
    h = FnvMixStr(h, "nova.budget2d.bindings.v1");
    h = FnvMixStr(h, "module:nova_budget_host");
    h = FnvMixU64(h, ComputeWorldLayoutDigest());
    h = FnvMixStr(h, "fn:nova_write_entity(WorldState&,i32,i32,i32,i32,i32,i32,i32,i32,i32)->void");
    h = FnvMixStr(h, "fn:nova_read_entity_field(WorldState&,i32,i32)->i32");
    h = FnvMixStr(h, "fn:nova_compute_world_checksum(WorldState&)->u64");
    h = FnvMixStr(h, "fn:nova_emit_score_event(u64,u32,i32,i32,i32)->void");
    h = FnvMixStr(h, "entry:init_world(WorldState&,u64,u64,u32)->i32");
    h = FnvMixStr(h, "entry:step_world(WorldState&,i32,i32,i32,i32)->i32");
    h = FnvMixStr(h, "entry:trigger_panic(WorldState&)->i32");
    return h;
}

inline void WriteLe32(uint8_t* dst, uint32_t v) noexcept {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
}

inline void WriteLe64(uint8_t* dst, uint64_t v) noexcept {
    WriteLe32(dst, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
    WriteLe32(dst + 4u, static_cast<uint32_t>((v >> 32u) & 0xFFFFFFFFULL));
}

[[nodiscard]] inline uint32_t ReadLe32(const uint8_t* src) noexcept {
    return static_cast<uint32_t>(src[0]) | (static_cast<uint32_t>(src[1]) << 8u) |
           (static_cast<uint32_t>(src[2]) << 16u) | (static_cast<uint32_t>(src[3]) << 24u);
}

[[nodiscard]] inline uint64_t ReadLe64(const uint8_t* src) noexcept {
    return static_cast<uint64_t>(ReadLe32(src)) | (static_cast<uint64_t>(ReadLe32(src + 4u)) << 32u);
}

inline void EncodeNvprogHeader(const NvprogEnvelopeHeader& hdr, uint8_t out[kNvprogHeaderSize]) noexcept {
    memcpy(out, hdr.magic, 8u);
    WriteLe32(out + 8u, hdr.envelopeVersion);
    WriteLe32(out + 12u, hdr.dasSerializerVersion);
    WriteLe32(out + 16u, hdr.targetPointerSize);
    WriteLe32(out + 20u, hdr.flags);
    WriteLe64(out + 24u, hdr.layoutDigest);
    WriteLe64(out + 32u, hdr.bindingDigest);
    WriteLe64(out + 40u, hdr.payloadFnv64);
    WriteLe32(out + 48u, hdr.payloadSize);
    WriteLe32(out + 52u, hdr.reserved0);
    WriteLe64(out + 56u, hdr.moduleSemanticHash);
}

[[nodiscard]] inline int32_t DecodeAndValidateNvprog(const uint8_t* bytes,
                                                     size_t totalLength,
                                                     uint32_t expectedSerializerVer,
                                                     uint32_t expectedPtrSize,
                                                     NvprogEnvelopeHeader& outHdr) noexcept {
    if (bytes == nullptr || totalLength < kNvprogHeaderSize) {
        return kScriptCorruptPayload;
    }
    memcpy(outHdr.magic, bytes, 8u);
    if (memcmp(outHdr.magic, kNvprogMagic, 8u) != 0) {
        return kScriptBadMagic;
    }
    outHdr.envelopeVersion = ReadLe32(bytes + 8u);
    outHdr.dasSerializerVersion = ReadLe32(bytes + 12u);
    outHdr.targetPointerSize = ReadLe32(bytes + 16u);
    outHdr.flags = ReadLe32(bytes + 20u);
    outHdr.layoutDigest = ReadLe64(bytes + 24u);
    outHdr.bindingDigest = ReadLe64(bytes + 32u);
    outHdr.payloadFnv64 = ReadLe64(bytes + 40u);
    outHdr.payloadSize = ReadLe32(bytes + 48u);
    outHdr.reserved0 = ReadLe32(bytes + 52u);
    outHdr.moduleSemanticHash = ReadLe64(bytes + 56u);

    if (outHdr.envelopeVersion != kNvprogEnvelopeVersion) {
        return kScriptBadVersion;
    }
    if (outHdr.dasSerializerVersion != expectedSerializerVer) {
        return kScriptBadSerializerVer;
    }
    if (outHdr.targetPointerSize != expectedPtrSize) {
        return kScriptTargetMismatch;
    }
    if (outHdr.layoutDigest != ComputeWorldLayoutDigest()) {
        return kScriptLayoutMismatch;
    }
    if (outHdr.bindingDigest != ComputeBudgetBindingDigest()) {
        return kScriptBindingMismatch;
    }
    if (outHdr.payloadSize == 0u || outHdr.payloadSize > kNvprogMaxPayloadBytes) {
        return kScriptCorruptPayload;
    }
    if (totalLength - kNvprogHeaderSize != static_cast<size_t>(outHdr.payloadSize)) {
        return kScriptCorruptPayload;
    }
    if (Fnv64Bytes(bytes + kNvprogHeaderSize, outHdr.payloadSize) != outHdr.payloadFnv64) {
        return kScriptCorruptPayload;
    }
    return kScriptOk;
}

} // namespace nova::budget2d
