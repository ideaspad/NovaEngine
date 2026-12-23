#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hash/hash.hpp"
#include "memory/allocator.hpp"
#include "packaging.hpp"
#include "sequence/array.hpp"
#include "test_vectors.hpp"

namespace {

using namespace nova;
using namespace nova::pkg;
using namespace nova::harden_export;

struct HarnessState {
    uint64_t checks = 0;
    uint64_t failures = 0;
    uint64_t fingerprint = UINT64_C(0x9e3779b97f4a7c15);
    char canonicalShaHex[65]{};
};

HarnessState g_state{};

void FoldValue(uint64_t tag, uint64_t value) noexcept {
    g_state.fingerprint = Mix64(g_state.fingerprint ^ Mix64(tag + UINT64_C(0x2545f4914f6cdd1d)) ^ value);
}

void Check(bool cond, const char* label, uint64_t detail = 0) noexcept {
    ++g_state.checks;
    FoldValue(g_state.checks, (cond ? UINT64_C(1) : UINT64_C(0)) | (detail << 1u));
    if (!cond) {
        ++g_state.failures;
        fprintf(stderr, "FAIL [%" PRIu64 "]: %s (detail=%" PRIu64 ")\n", g_state.checks, label, detail);
    }
}

[[nodiscard]] Digest32 MakeDigest(const uint8_t src[32]) noexcept {
    Digest32 d{};
    memcpy(d.bytes, src, 32);
    return d;
}

[[nodiscard]] PublicKey32 MakePubKey(const uint8_t src[32]) noexcept {
    PublicKey32 k{};
    memcpy(k.bytes, src, 32);
    return k;
}

[[nodiscard]] Signature64 MakeSig(const uint8_t src[64]) noexcept {
    Signature64 s{};
    memcpy(s.bytes, src, 64);
    return s;
}

[[nodiscard]] Span<const uint8_t> TextSpan(const char* text) noexcept {
    return Span<const uint8_t>(reinterpret_cast<const uint8_t*>(text), strlen(text));
}

inline constexpr char kPayload0Text[] = "{\"level\":2,\"hp\":100}";
inline constexpr char kPayload1Text[] = "NOVA_LOCALE_DATA_V2_BIN";
inline constexpr char kScriptPayloadText[] = "def hot() { return 42 }";

// Post-ADR-0020 Web-first Ed25519 manifest signatures (platform=Web(6), channel="web-prod").
inline constexpr uint8_t kWebSigMultiItemDataKey1[64] = {
    0xd4u, 0x3fu, 0xbdu, 0x26u, 0x2cu, 0x1au, 0x73u, 0x29u, 0x9fu, 0x8du, 0x3bu, 0xb2u, 0x4fu, 0x3du, 0xadu, 0x75u,
    0x96u, 0xe3u, 0xdau, 0x45u, 0x61u, 0x1bu, 0x4au, 0x8bu, 0xd9u, 0x85u, 0xeau, 0x91u, 0x75u, 0xecu, 0x4fu, 0x02u,
    0x87u, 0x5du, 0x77u, 0x2du, 0x13u, 0x95u, 0x6eu, 0x02u, 0xecu, 0xa1u, 0x5bu, 0x71u, 0x1eu, 0xb3u, 0xc8u, 0x9eu,
    0x89u, 0xccu, 0xdcu, 0xbeu, 0x80u, 0xdcu, 0x0du, 0xe4u, 0xd3u, 0xfcu, 0x29u, 0xd3u, 0x72u, 0x3au, 0xfau, 0x0fu,
};
inline constexpr uint8_t kWebSigMultiItemDataKey2[64] = {
    0x71u, 0xddu, 0xd9u, 0x30u, 0xd5u, 0x89u, 0x85u, 0xc7u, 0x2fu, 0x7fu, 0xddu, 0x89u, 0x86u, 0x7fu, 0xc8u, 0x24u,
    0x02u, 0x70u, 0x20u, 0x85u, 0xe5u, 0x7au, 0xc2u, 0xb3u, 0x22u, 0x4bu, 0x48u, 0x88u, 0xc6u, 0xd6u, 0x8cu, 0x4cu,
    0xc5u, 0xa8u, 0x12u, 0x14u, 0x5bu, 0x5eu, 0x6du, 0xd9u, 0xf4u, 0xfcu, 0xefu, 0xeeu, 0x53u, 0x88u, 0x7au, 0x53u,
    0xefu, 0x6du, 0x2du, 0x2au, 0xbeu, 0xccu, 0xb5u, 0xa2u, 0x22u, 0x32u, 0xbbu, 0x99u, 0x1cu, 0xfdu, 0xb6u, 0x0du,
};
inline constexpr uint8_t kWebSigFloorLowerAttempt[64] = {
    0x8bu, 0x6du, 0x61u, 0x85u, 0x98u, 0x7fu, 0x38u, 0xb6u, 0xc8u, 0x04u, 0x9bu, 0x98u, 0xd2u, 0xeau, 0x36u, 0xa7u,
    0xfbu, 0x95u, 0x32u, 0x39u, 0x55u, 0x91u, 0xdau, 0xd7u, 0xcbu, 0x39u, 0x83u, 0xdeu, 0x39u, 0x6eu, 0xccu, 0x07u,
    0x10u, 0x3cu, 0x72u, 0xf6u, 0x07u, 0x49u, 0x6au, 0xedu, 0x86u, 0x19u, 0xd7u, 0xefu, 0x74u, 0x7cu, 0xc8u, 0x5du,
    0x96u, 0x0cu, 0xafu, 0xa5u, 0xf9u, 0x88u, 0x47u, 0xe3u, 0x4bu, 0x85u, 0xe2u, 0x5eu, 0xaeu, 0xe5u, 0x72u, 0x05u,
};
inline constexpr uint8_t kWebSigFloorRaise[64] = {
    0xe3u, 0xb7u, 0xa0u, 0x26u, 0x96u, 0x3au, 0x1bu, 0x97u, 0x60u, 0x92u, 0xc7u, 0x73u, 0x32u, 0xf4u, 0x81u, 0x3fu,
    0xd8u, 0x8fu, 0xd6u, 0x7cu, 0x05u, 0x1cu, 0xebu, 0xe9u, 0xc7u, 0xf4u, 0x27u, 0x1du, 0x83u, 0x93u, 0xe1u, 0x02u,
    0x79u, 0xcau, 0x42u, 0x1eu, 0x48u, 0x69u, 0xb4u, 0x82u, 0x48u, 0x24u, 0x4au, 0x36u, 0x94u, 0xd5u, 0x0fu, 0xbcu,
    0x10u, 0x3bu, 0x27u, 0x0du, 0x6du, 0x47u, 0xb2u, 0xd9u, 0x58u, 0x8eu, 0x55u, 0xcdu, 0x63u, 0x40u, 0x9eu, 0x09u,
};
inline constexpr uint8_t kWebSigSecVersion4[64] = {
    0xf0u, 0xd9u, 0x51u, 0x78u, 0xdeu, 0x09u, 0xd3u, 0x7bu, 0x8eu, 0x56u, 0xd2u, 0x21u, 0xb0u, 0x8au, 0xf6u, 0x91u,
    0x4du, 0x66u, 0xf7u, 0x40u, 0x90u, 0xf6u, 0x6eu, 0xbdu, 0xaau, 0x2bu, 0xa9u, 0xa6u, 0xa3u, 0xe7u, 0xc0u, 0xedu,
    0xbau, 0xd2u, 0xf9u, 0x5au, 0x02u, 0xe9u, 0xa7u, 0x60u, 0x6du, 0x6du, 0xcau, 0x8fu, 0x60u, 0x81u, 0x42u, 0x5cu,
    0xffu, 0xd6u, 0xa2u, 0xe4u, 0x4au, 0x76u, 0x31u, 0xabu, 0x7cu, 0x05u, 0xb4u, 0x2cu, 0x04u, 0x60u, 0x4du, 0x0cu,
};
inline constexpr uint8_t kWebSigPairedB[64] = {
    0x90u, 0x08u, 0x22u, 0xdfu, 0xa7u, 0x7cu, 0x0cu, 0x5eu, 0x67u, 0x05u, 0x09u, 0xadu, 0xdbu, 0x33u, 0x8bu, 0xb6u,
    0xeau, 0x6fu, 0x1au, 0x66u, 0x6eu, 0x54u, 0x07u, 0x0fu, 0xbau, 0x0au, 0xa0u, 0x30u, 0x73u, 0xedu, 0x60u, 0xa7u,
    0x06u, 0xdau, 0x93u, 0xfbu, 0x6fu, 0x46u, 0xa9u, 0x20u, 0xd0u, 0x25u, 0x41u, 0xc8u, 0xf9u, 0xefu, 0x3eu, 0x9au,
    0x6fu, 0xc2u, 0xfdu, 0x75u, 0x27u, 0xe5u, 0xadu, 0xf1u, 0x93u, 0x00u, 0xd0u, 0x50u, 0xe5u, 0x16u, 0x59u, 0x0bu,
};
inline constexpr uint8_t kWebSigPairedCDowngrade[64] = {
    0x95u, 0x54u, 0xe6u, 0x82u, 0x4fu, 0xa2u, 0xa1u, 0x8bu, 0xa2u, 0x0cu, 0x8du, 0xfcu, 0x8eu, 0x04u, 0xb6u, 0x9du,
    0x95u, 0x84u, 0x46u, 0x22u, 0xd3u, 0x3eu, 0x8du, 0xbdu, 0xb2u, 0xa4u, 0x47u, 0xe5u, 0x45u, 0xdfu, 0x62u, 0xbdu,
    0xe1u, 0x76u, 0xdfu, 0xc1u, 0x21u, 0xa5u, 0x44u, 0x5au, 0x87u, 0x6au, 0x44u, 0x19u, 0x5au, 0x04u, 0x7fu, 0xafu,
    0xdcu, 0xefu, 0x64u, 0x4au, 0x11u, 0x54u, 0x2bu, 0x7bu, 0x11u, 0x8fu, 0x86u, 0xa6u, 0xb3u, 0x9du, 0x84u, 0x07u,
};
inline constexpr uint8_t kWebSigWrongGameId[64] = {
    0x60u, 0x6au, 0xb0u, 0x90u, 0xfeu, 0xa9u, 0xf0u, 0xd2u, 0xeau, 0x8cu, 0xebu, 0xb4u, 0xc3u, 0x43u, 0x4au, 0xdau,
    0x70u, 0x05u, 0xa6u, 0x8au, 0x76u, 0x40u, 0x42u, 0x41u, 0x7du, 0x11u, 0x9eu, 0x8au, 0xa7u, 0x3au, 0xc5u, 0x65u,
    0x63u, 0xb8u, 0x25u, 0x41u, 0x81u, 0x59u, 0xabu, 0x21u, 0xe2u, 0x8au, 0xe4u, 0x72u, 0xddu, 0x22u, 0x81u, 0x29u,
    0x53u, 0x16u, 0x0fu, 0x24u, 0xd2u, 0xffu, 0xa0u, 0xe8u, 0xb5u, 0x57u, 0xbcu, 0x3bu, 0xfau, 0x47u, 0xb3u, 0x01u,
};
inline constexpr uint8_t kWebSigWrongChannel[64] = {
    0x9eu, 0x1au, 0xa0u, 0xcau, 0xd3u, 0x34u, 0xcau, 0xd1u, 0xfau, 0x03u, 0x24u, 0x35u, 0xaeu, 0x81u, 0x24u, 0xd4u,
    0x9bu, 0x1fu, 0xaau, 0xd8u, 0x9cu, 0xccu, 0x4du, 0x25u, 0x15u, 0xffu, 0x54u, 0xd0u, 0x35u, 0x7eu, 0x5cu, 0x5du,
    0x84u, 0x65u, 0x28u, 0xd0u, 0x03u, 0xb4u, 0xb7u, 0x1fu, 0xb7u, 0x27u, 0xf6u, 0x45u, 0xb1u, 0xd1u, 0x4au, 0x7au,
    0xa1u, 0xaeu, 0x99u, 0xe6u, 0xd8u, 0x6du, 0x73u, 0x40u, 0xd8u, 0x61u, 0x33u, 0x24u, 0x98u, 0x98u, 0xb2u, 0x0bu,
};
inline constexpr uint8_t kWebSigWrongPlatform[64] = {
    0xb8u, 0x91u, 0x38u, 0x39u, 0xaeu, 0xa9u, 0xafu, 0x2eu, 0x58u, 0x2eu, 0x0fu, 0xb7u, 0x24u, 0xa5u, 0x85u, 0xb0u,
    0x3fu, 0x8eu, 0x23u, 0x3bu, 0x6cu, 0xdeu, 0xffu, 0x7du, 0x3au, 0x4au, 0x80u, 0x6du, 0x3cu, 0xa6u, 0x10u, 0x7cu,
    0x57u, 0x58u, 0x55u, 0x70u, 0xa6u, 0xe0u, 0xe5u, 0x23u, 0xa4u, 0xe4u, 0x0cu, 0xc1u, 0x16u, 0x10u, 0xf2u, 0xe2u,
    0x00u, 0xb5u, 0x79u, 0x20u, 0xe6u, 0xc0u, 0x42u, 0xc4u, 0xc4u, 0xcfu, 0xa9u, 0x2bu, 0xfeu, 0xe0u, 0xdcu, 0x06u,
};
inline constexpr uint8_t kWebSigWrongAbi[64] = {
    0x4cu, 0x56u, 0xe7u, 0xcdu, 0x80u, 0xfbu, 0xe4u, 0x36u, 0x1fu, 0x74u, 0xfbu, 0xaeu, 0xbdu, 0xa9u, 0x94u, 0xd5u,
    0xcbu, 0x5eu, 0x8eu, 0x7cu, 0x29u, 0x75u, 0x3du, 0x1du, 0xe7u, 0x66u, 0xcbu, 0xa8u, 0x3fu, 0xadu, 0x0fu, 0xbdu,
    0xdeu, 0x1eu, 0xc3u, 0xf2u, 0xc5u, 0x44u, 0x9bu, 0x5au, 0x5cu, 0x03u, 0xefu, 0xdcu, 0x6fu, 0x10u, 0x8fu, 0x87u,
    0xb9u, 0x04u, 0x81u, 0x2au, 0x16u, 0x2au, 0x1au, 0xc9u, 0x01u, 0xddu, 0xf9u, 0x06u, 0x21u, 0xd2u, 0x9cu, 0x04u,
};
inline constexpr uint8_t kWebSigWrongEngineAbi[64] = {
    0x7au, 0x64u, 0xd9u, 0xfau, 0x64u, 0xfcu, 0x52u, 0x67u, 0xeau, 0x8eu, 0xa8u, 0xe9u, 0x2eu, 0x2eu, 0x50u, 0xe5u,
    0xe0u, 0xd3u, 0xc8u, 0x02u, 0x10u, 0x96u, 0x58u, 0x33u, 0xbbu, 0x27u, 0xc8u, 0x76u, 0x3eu, 0x99u, 0xc5u, 0x15u,
    0xe0u, 0x2cu, 0xa7u, 0xa2u, 0xbdu, 0xb0u, 0x5au, 0xfbu, 0x60u, 0x98u, 0xa4u, 0x95u, 0x1eu, 0x5fu, 0x42u, 0x1du,
    0x9bu, 0x06u, 0xd2u, 0x7au, 0xb3u, 0x38u, 0xd4u, 0xdbu, 0x28u, 0xefu, 0x83u, 0x1fu, 0x5fu, 0xecu, 0xe6u, 0x0bu,
};
inline constexpr uint8_t kWebSigWrongSchemaHash[64] = {
    0x70u, 0x41u, 0x05u, 0x07u, 0x24u, 0x98u, 0x5eu, 0x75u, 0x77u, 0xd4u, 0xb4u, 0x28u, 0x90u, 0x0fu, 0x92u, 0x48u,
    0xc9u, 0xd1u, 0xe0u, 0x7bu, 0xc8u, 0xd2u, 0x92u, 0x22u, 0x7eu, 0xb7u, 0x79u, 0xc6u, 0x2bu, 0x48u, 0xedu, 0xbeu,
    0x40u, 0x8fu, 0x7eu, 0xa1u, 0xc2u, 0x2eu, 0x81u, 0x80u, 0x90u, 0x28u, 0x30u, 0xf0u, 0xe8u, 0x2au, 0x60u, 0x29u,
    0xfcu, 0x4au, 0x6fu, 0xdfu, 0x33u, 0x94u, 0xf1u, 0x0bu, 0x80u, 0x49u, 0x7eu, 0x7cu, 0xc1u, 0xa3u, 0x9fu, 0x0bu,
};
inline constexpr uint8_t kWebSigWrongFeatureHash[64] = {
    0x67u, 0xeeu, 0x49u, 0xd7u, 0xfeu, 0x91u, 0x10u, 0x49u, 0xdeu, 0x36u, 0x4cu, 0x8bu, 0x35u, 0x91u, 0xb4u, 0x67u,
    0x95u, 0xebu, 0xb4u, 0xc0u, 0xe3u, 0xabu, 0x6eu, 0x33u, 0xadu, 0x08u, 0x5eu, 0xc9u, 0x28u, 0xe0u, 0x06u, 0x9cu,
    0x5cu, 0x43u, 0x9fu, 0xa0u, 0xc8u, 0xa1u, 0xefu, 0x3cu, 0x1bu, 0x67u, 0x0fu, 0x92u, 0x65u, 0x3bu, 0xcdu, 0x08u,
    0x19u, 0x5fu, 0x1eu, 0x19u, 0x23u, 0x01u, 0x7au, 0xa6u, 0x9bu, 0xb4u, 0x78u, 0x54u, 0xfau, 0xafu, 0x59u, 0x01u,
};
inline constexpr uint8_t kWebSigHighMinRuntime[64] = {
    0x69u, 0x66u, 0x89u, 0xa6u, 0xf2u, 0x5du, 0x75u, 0xccu, 0xaau, 0xa3u, 0xc3u, 0xebu, 0x18u, 0x1eu, 0x88u, 0x87u,
    0x5du, 0x69u, 0x57u, 0x83u, 0x7eu, 0x4du, 0xcbu, 0xfdu, 0xb2u, 0xe4u, 0xa2u, 0x21u, 0x38u, 0x0au, 0x9fu, 0x5bu,
    0x89u, 0x8bu, 0x1cu, 0x1au, 0x02u, 0x55u, 0xb7u, 0x26u, 0x14u, 0xe8u, 0x46u, 0x6au, 0xa7u, 0xb5u, 0xadu, 0x3cu,
    0x89u, 0xccu, 0x35u, 0xf4u, 0xb2u, 0x8fu, 0xefu, 0x7bu, 0x59u, 0x28u, 0x8fu, 0x06u, 0x37u, 0x4bu, 0x8fu, 0x00u,
};
inline constexpr uint8_t kWebSigExecutableSource[64] = {
    0x7eu, 0x55u, 0x4au, 0x6fu, 0xfbu, 0xc3u, 0x9cu, 0x4au, 0x7cu, 0xc5u, 0xd9u, 0x56u, 0x3cu, 0x38u, 0xa9u, 0xb2u,
    0xf9u, 0xd1u, 0xdfu, 0xd6u, 0xa7u, 0xd8u, 0x98u, 0x0bu, 0x33u, 0xa5u, 0x7cu, 0x7du, 0x59u, 0xc5u, 0x5bu, 0x29u,
    0x95u, 0x16u, 0x59u, 0x58u, 0x20u, 0x8du, 0xfdu, 0xbfu, 0xe9u, 0xe5u, 0x70u, 0x0au, 0x4du, 0x80u, 0x11u, 0xe5u,
    0xf7u, 0xa5u, 0x04u, 0xa5u, 0xc0u, 0xcfu, 0x9cu, 0x96u, 0xd1u, 0x8cu, 0xe9u, 0xc6u, 0x56u, 0x41u, 0xe1u, 0x07u,
};
inline constexpr uint8_t kWebSigDataWrongRepBit[64] = {
    0xb0u, 0x22u, 0x60u, 0x0au, 0x63u, 0x87u, 0x9cu, 0xceu, 0xa4u, 0x5cu, 0xe1u, 0x7cu, 0xd0u, 0xf0u, 0xaau, 0x5au,
    0x9fu, 0x08u, 0xc5u, 0xccu, 0x1cu, 0xf1u, 0x53u, 0xd9u, 0xe6u, 0x06u, 0x49u, 0xc2u, 0x40u, 0x5au, 0x30u, 0x01u,
    0x42u, 0x96u, 0x27u, 0xbdu, 0xd7u, 0xd5u, 0x26u, 0xceu, 0x02u, 0xa0u, 0x0bu, 0x7fu, 0x63u, 0x4bu, 0x35u, 0x01u,
    0xcau, 0x61u, 0xa0u, 0x8bu, 0xaeu, 0xcbu, 0x53u, 0x9au, 0xd0u, 0xa8u, 0x8au, 0x41u, 0x07u, 0xd9u, 0x47u, 0x0au,
};
inline constexpr uint8_t kWebSigMixedHiddenLogicItem[64] = {
    0x7du, 0x9fu, 0x72u, 0x79u, 0x66u, 0xe6u, 0x08u, 0x7cu, 0xf4u, 0xacu, 0xebu, 0x59u, 0x75u, 0x4fu, 0x6cu, 0x25u,
    0x84u, 0xb4u, 0xedu, 0x8fu, 0x0cu, 0xbcu, 0xe3u, 0xb2u, 0x6eu, 0x31u, 0x9eu, 0xa2u, 0x4cu, 0x7fu, 0xbbu, 0x41u,
    0xe2u, 0xd3u, 0x0cu, 0x9du, 0x94u, 0x68u, 0x5du, 0x5au, 0x5cu, 0xa4u, 0x53u, 0x99u, 0x19u, 0x01u, 0x1bu, 0xe3u,
    0x46u, 0xb3u, 0x43u, 0x70u, 0x8eu, 0x76u, 0x06u, 0x99u, 0x82u, 0xebu, 0x22u, 0xc8u, 0x34u, 0xa3u, 0x26u, 0x0cu,
};
inline constexpr uint8_t kWebSigSpoofedExtOnItem1[64] = {
    0x13u, 0x97u, 0x0bu, 0x18u, 0x21u, 0x90u, 0x82u, 0x45u, 0x1eu, 0xeau, 0x00u, 0x80u, 0x62u, 0x29u, 0x09u, 0xccu,
    0x1au, 0xb8u, 0x55u, 0x44u, 0xf4u, 0x5cu, 0x58u, 0x6fu, 0x2fu, 0x2cu, 0x5eu, 0xdcu, 0xfau, 0xafu, 0x8cu, 0xb6u,
    0x5du, 0xeau, 0xddu, 0xffu, 0xf2u, 0x44u, 0xa6u, 0x54u, 0xe1u, 0xceu, 0x88u, 0xc9u, 0xbeu, 0xf9u, 0x12u, 0x20u,
    0xc1u, 0xf1u, 0x52u, 0xe4u, 0x6eu, 0x95u, 0x16u, 0xf6u, 0xa6u, 0x62u, 0x94u, 0x8eu, 0x01u, 0xf0u, 0x98u, 0x0eu,
};
inline constexpr uint8_t kWebSigSpoofedPeMagic[64] = {
    0xd8u, 0xc3u, 0xedu, 0x42u, 0xaau, 0xb5u, 0xd6u, 0xafu, 0x89u, 0xf7u, 0x20u, 0xe5u, 0xebu, 0xc8u, 0x08u, 0xbeu,
    0xc5u, 0x9cu, 0x6bu, 0xb0u, 0x7au, 0x6bu, 0x78u, 0xecu, 0x12u, 0x05u, 0x0bu, 0x45u, 0x53u, 0xf0u, 0x1fu, 0x05u,
    0x72u, 0xb8u, 0xa6u, 0x39u, 0x2au, 0xfau, 0xb3u, 0x74u, 0xdeu, 0x77u, 0x61u, 0xe5u, 0x03u, 0xa6u, 0x40u, 0x9du,
    0x1fu, 0x51u, 0x19u, 0x05u, 0x9au, 0x4bu, 0x10u, 0xe4u, 0xfau, 0x8eu, 0x6bu, 0xb6u, 0xc8u, 0x99u, 0xb6u, 0x0au,
};
inline constexpr uint8_t kWebSigSpoofedWasmMagic[64] = {
    0x50u, 0x8du, 0xf1u, 0x0fu, 0x5du, 0x78u, 0x11u, 0x69u, 0x91u, 0x24u, 0xdcu, 0xe1u, 0x74u, 0x00u, 0xf5u, 0x93u,
    0xebu, 0x16u, 0x16u, 0xc5u, 0x5cu, 0x1du, 0xadu, 0x2au, 0xc7u, 0x26u, 0x5bu, 0x67u, 0xadu, 0x86u, 0xe9u, 0x9au,
    0x10u, 0x2bu, 0x16u, 0xe8u, 0xe0u, 0xc5u, 0x7au, 0x1au, 0x33u, 0x17u, 0xc1u, 0x1eu, 0xc9u, 0x24u, 0xe5u, 0x0fu,
    0xc9u, 0x31u, 0xadu, 0xe4u, 0xb7u, 0x1bu, 0x2du, 0x0bu, 0xdau, 0xdfu, 0xaeu, 0x34u, 0x19u, 0xf7u, 0xa7u, 0x07u,
};
inline constexpr uint8_t kWebSigSpoofedMachOMagic[64] = {
    0xdcu, 0x34u, 0xbdu, 0xc0u, 0x3fu, 0x5du, 0xebu, 0xd7u, 0xa8u, 0x34u, 0xbeu, 0x6eu, 0x36u, 0xb4u, 0x13u, 0xdau,
    0x66u, 0xf7u, 0x96u, 0xacu, 0xebu, 0x6cu, 0x4fu, 0xa9u, 0x5bu, 0xacu, 0xf6u, 0x05u, 0xfeu, 0xd7u, 0x46u, 0x23u,
    0x06u, 0x6bu, 0x40u, 0xd4u, 0xdeu, 0xefu, 0x49u, 0xaau, 0xfeu, 0x81u, 0x08u, 0xabu, 0x52u, 0x84u, 0x25u, 0x73u,
    0x3eu, 0xa6u, 0x16u, 0xc1u, 0xfau, 0x31u, 0xfau, 0x7eu, 0x71u, 0x31u, 0xa1u, 0xc0u, 0x36u, 0xbdu, 0x49u, 0x06u,
};
inline constexpr uint8_t kWebSigSpoofedShebangMagic[64] = {
    0x20u, 0x13u, 0x88u, 0x73u, 0x73u, 0x2bu, 0xa9u, 0xdcu, 0x01u, 0xa4u, 0x26u, 0x41u, 0xbau, 0xc1u, 0xbdu, 0xd4u,
    0x1bu, 0x2bu, 0x97u, 0x95u, 0x8au, 0x92u, 0x27u, 0x96u, 0x24u, 0x71u, 0x6bu, 0x0au, 0xf0u, 0x38u, 0x82u, 0x69u,
    0x6fu, 0x4bu, 0x41u, 0x0fu, 0xbbu, 0x21u, 0x11u, 0x05u, 0x3au, 0x95u, 0x2du, 0x26u, 0x41u, 0x2au, 0xacu, 0xa9u,
    0x05u, 0x37u, 0xa5u, 0x10u, 0x49u, 0x0du, 0xf7u, 0x68u, 0x2du, 0x7eu, 0x9bu, 0xe1u, 0xb3u, 0x30u, 0x95u, 0x0cu,
};
inline constexpr uint8_t kWebSigSpoofedNvbcMagic[64] = {
    0x3du, 0x52u, 0xd2u, 0xc9u, 0xd8u, 0xe5u, 0x8du, 0x70u, 0xcau, 0x7cu, 0xddu, 0x60u, 0x31u, 0xceu, 0x2eu, 0x2eu,
    0x32u, 0x2du, 0x13u, 0x77u, 0x2fu, 0x97u, 0xadu, 0x88u, 0xafu, 0x27u, 0xe9u, 0x7au, 0x3cu, 0x4au, 0xecu, 0xa2u,
    0x17u, 0xa7u, 0x69u, 0xc9u, 0x1fu, 0x53u, 0xceu, 0x80u, 0x94u, 0x76u, 0xa0u, 0x9cu, 0xdeu, 0x33u, 0xd0u, 0x7eu,
    0x3cu, 0x65u, 0x91u, 0x68u, 0x34u, 0x30u, 0x9cu, 0x6fu, 0x53u, 0x54u, 0xceu, 0x49u, 0x9au, 0x5bu, 0x10u, 0x0du,
};
inline constexpr uint8_t kWebSigSpoofedJsEvalMagic[64] = {
    0xaeu, 0xffu, 0xd5u, 0xcdu, 0x95u, 0x84u, 0x76u, 0x3cu, 0x7eu, 0x85u, 0xedu, 0x03u, 0x7cu, 0xb4u, 0x95u, 0xc4u,
    0x48u, 0x41u, 0xdeu, 0x6eu, 0xa4u, 0x39u, 0xeau, 0x90u, 0x01u, 0x73u, 0xcdu, 0x65u, 0x1cu, 0x7fu, 0xc0u, 0x3fu,
    0xd5u, 0xcau, 0x7cu, 0xdcu, 0xd5u, 0x52u, 0xa7u, 0x2cu, 0xc2u, 0x5cu, 0x43u, 0xd3u, 0xe9u, 0x03u, 0x16u, 0xe1u,
    0x8au, 0xd8u, 0x33u, 0x7cu, 0xacu, 0x5cu, 0xc1u, 0x9fu, 0xc6u, 0xb9u, 0xecu, 0x76u, 0xa6u, 0x44u, 0x92u, 0x0au,
};

[[nodiscard]] ShellCapabilities MakeBaselineCaps(FeatureProfileId profile,
                                                 PlatformTarget platform,
                                                 bool allowRemoteLogic,
                                                 uint32_t minSecVer = 5u) noexcept {
    ShellCapabilities c{};
    c.gameId = "com.novaengine.packaging";
    c.channel = "web-prod";
    c.platform = platform;
    c.abi = "wasm32";
    c.engineAbiVersion = 1u;
    c.runtimeVersion = 2u;
    c.featureProfile = profile;
    c.allowedRepresentationsMask = DefaultAllowedRepresentations(profile, platform);
    c.allowRemoteLogicUpdate = allowRemoteLogic;
    c.minSecurityVersion = minSecVer;
    c.schemaHash = UINT64_C(0x1122334455667788);
    c.featureHash = UINT64_C(0x8877665544332211);
    return c;
}

[[nodiscard]] UpdateManifest MakeTwoItemBaselineManifest(uint32_t keyId, const uint8_t sig[64]) noexcept {
    const Span<const uint8_t> p0 = TextSpan(kPayload0Text);
    const Span<const uint8_t> p1 = TextSpan(kPayload1Text);

    UpdateManifest m{};
    m.gameId = "com.novaengine.packaging";
    m.channel = "web-prod";
    m.platform = PlatformTarget::Web;
    m.abi = "wasm32";
    m.engineAbiVersion = 1u;
    m.minRuntimeVersion = 2u;
    m.schemaHash = UINT64_C(0x1122334455667788);
    m.featureHash = UINT64_C(0x8877665544332211);
    m.contentVersion = 2u;
    m.securityVersion = 5u;
    m.minSecurityVersionFloor = 5u;
    m.updateKind = UpdateKind::DataContent;
    m.requiredRepresentationBit = kRepDataOnly;
    m.shellDigest = MakeDigest(kShellDigest);
    m.logicContentDigest = MakeDigest(kLogicDigestB);
    m.derivedDigest = MakeDigest(kDerivedDigest);
    m.keyId = keyId;
    m.signature = MakeSig(sig);
    m.itemCount = 2u;

    m.items[0].path = "data/levels.json";
    m.items[0].declaredKind = UpdateKind::DataContent;
    m.items[0].representationBit = kRepDataOnly;
    m.items[0].sizeBytes = p0.Size();
    m.items[0].sha256 = ComputeSha256(p0);

    m.items[1].path = "data/strings.bin";
    m.items[1].declaredKind = UpdateKind::DataContent;
    m.items[1].representationBit = kRepDataOnly;
    m.items[1].sizeBytes = p1.Size();
    m.items[1].sha256 = ComputeSha256(p1);
    return m;
}

[[nodiscard]] UpdateManifest MakeSingleItemDataManifest(StringView path,
                                                        Span<const uint8_t> payload,
                                                        const uint8_t sig[64]) noexcept {
    UpdateManifest m = MakeTwoItemBaselineManifest(1u, sig);
    m.itemCount = 1u;
    m.items[0].path = path;
    m.items[0].declaredKind = UpdateKind::DataContent;
    m.items[0].representationBit = kRepDataOnly;
    m.items[0].sizeBytes = payload.Size();
    m.items[0].sha256 = ComputeSha256(payload);
    m.items[1] = UpdatePayloadItem{};
    return m;
}

// ============================================================================
// Group 1: Ed25519, SHA-256, Hex Parsing & ReleaseKeyRing Negatives
// ============================================================================
void TestGroup1Ed25519AndCryptoNegatives(AllocatorContext allocCtx) noexcept {
    const PublicKey32 pub1 = MakePubKey(kPub1);
    const PublicKey32 pub2 = MakePubKey(kPub2);
    const PublicKey32 pub3 = MakePubKey(kPub3);

    // 1.1 RFC 8032 Vectors 1, 2, 3 and 200-byte multi-block message positive baselines
    Signature64 sig1{};
    Check(ParseHexBytes(
              "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
              "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b",
              sig1.bytes,
              64u),
          "ParseHexBytes lowercase RFC8032 vec1");
    Check(Ed25519Verify(pub1, Span<const uint8_t>(), sig1), "Ed25519 RFC8032 vec1 valid");

    const uint8_t msg2[1] = {0x72u};
    const Signature64 sig2 = MakeSig(kSigRfcVec2);
    Check(Ed25519Verify(pub2, Span<const uint8_t>(msg2, 1u), sig2), "Ed25519 RFC8032 vec2 valid");

    const uint8_t msg3[2] = {0xafu, 0x82u};
    const Signature64 sig3 = MakeSig(kSigRfcVec3);
    Check(Ed25519Verify(pub3, Span<const uint8_t>(msg3, 2u), sig3), "Ed25519 RFC8032 vec3 valid");

    Array<uint8_t> msg200(allocCtx);
    Check(msg200.Reserve(201u), "Reserve Foundation Array for 200-byte message");
    for (size_t i = 0; i < 200u; ++i) {
        (void)msg200.TryPushBack(static_cast<uint8_t>((i * 37u + 13u) & 0xffu));
    }
    const Signature64 sig200 = MakeSig(kSigMsg200);
    Check(Ed25519Verify(pub1, Span<const uint8_t>(msg200.Data(), msg200.Size()), sig200),
          "Ed25519 200-byte multi-block valid");

    // 1.2 Single-byte tamper sweep across ALL 64 signature bytes
    for (size_t i = 0; i < kEd25519SignatureSize; ++i) {
        Signature64 bad = sig200;
        bad.bytes[i] ^= static_cast<uint8_t>(1u << (i & 7u));
        Check(!Ed25519Verify(pub1, Span<const uint8_t>(msg200.Data(), msg200.Size()), bad),
              "Ed25519 sig single-byte tamper rejected", i);
    }

    // 1.3 Single-byte tamper sweep across ALL 32 public key bytes
    for (size_t i = 0; i < kEd25519PublicKeySize; ++i) {
        PublicKey32 badPub = pub1;
        badPub.bytes[i] ^= 0x01u;
        Check(!Ed25519Verify(badPub, Span<const uint8_t>(msg200.Data(), msg200.Size()), sig200),
              "Ed25519 pubkey single-byte tamper rejected", i);
    }

    // 1.4 Message tamper negatives (bit flip at start/mid/end, truncate, extend, empty)
    const size_t flipOffsets[3] = {0u, 99u, 199u};
    for (size_t k = 0; k < 3u; ++k) {
        Array<uint8_t> mutated(allocCtx);
        Check(mutated.Reserve(msg200.Size()), "Reserve mutated message buffer");
        for (size_t i = 0; i < msg200.Size(); ++i) {
            (void)mutated.TryPushBack(msg200.Data()[i]);
        }
        mutated.Data()[flipOffsets[k]] ^= 0x40u;
        Check(!Ed25519Verify(pub1, Span<const uint8_t>(mutated.Data(), mutated.Size()), sig200),
              "Ed25519 tampered message byte rejected", flipOffsets[k]);
    }
    Check(!Ed25519Verify(pub1, Span<const uint8_t>(msg200.Data(), 199u), sig200),
          "Ed25519 truncated message rejected");
    (void)msg200.TryPushBack(0x00u);
    Check(!Ed25519Verify(pub1, Span<const uint8_t>(msg200.Data(), 201u), sig200),
          "Ed25519 extended message rejected");
    Check(!Ed25519Verify(pub1, Span<const uint8_t>(), sig200),
          "Ed25519 empty message against non-empty sig rejected");
    msg200.PopBack();

    // 1.5 Truncated signature negatives (zero-padded truncations & ParseHexBytes length/char rejects)
    const size_t truncLens[8] = {0u, 1u, 16u, 31u, 32u, 33u, 48u, 63u};
    for (size_t i = 0; i < 8u; ++i) {
        Signature64 truncated{};
        if (truncLens[i] > 0u) {
            memcpy(truncated.bytes, sig200.bytes, truncLens[i]);
        }
        Check(!Ed25519Verify(pub1, Span<const uint8_t>(msg200.Data(), msg200.Size()), truncated),
              "Ed25519 zero-padded truncated sig rejected", truncLens[i]);
    }

    const char* fullHexUpper =
        "E5564300C360AC729086E2CC806E828A84877F1EB8E5D974D873E06522490155"
        "5FB8821590A33BACC61E39701CF9B46BD25BF5F0595BBE24655141438E7A100B";
    Signature64 parsedUpper{};
    Check(ParseHexBytes(fullHexUpper, parsedUpper.bytes, 64u) &&
              ConstantTimeEquals(parsedUpper.bytes, sig1.bytes, 64u),
          "ParseHexBytes uppercase valid");

    const size_t badHexLens[9] = {0u, 1u, 2u, 62u, 63u, 64u, 126u, 127u, 129u};
    char oversizedHex[131]{};
    memcpy(oversizedHex, fullHexUpper, 128u);
    oversizedHex[128] = 'A';
    oversizedHex[129] = 'B';
    oversizedHex[130] = '\0';
    for (size_t i = 0; i < 9u; ++i) {
        uint8_t sink[64]{};
        Check(!ParseHexBytes(StringView(oversizedHex, badHexLens[i]), sink, 64u),
              "ParseHexBytes truncated/oversized hex rejected", badHexLens[i]);
    }
    {
        uint8_t sink[64]{};
        Check(!ParseHexBytes(StringView(oversizedHex, 130u), sink, 64u), "ParseHexBytes 130-char hex rejected");
        Check(!ParseHexBytes(fullHexUpper, nullptr, 64u), "ParseHexBytes nullptr output rejected");
        char badCharHex[129]{};
        memcpy(badCharHex, fullHexUpper, 129u);
        const char badChars[5] = {'g', 'G', '/', ':', ' '};
        for (size_t c = 0; c < 5u; ++c) {
            badCharHex[17] = badChars[c];
            Check(!ParseHexBytes(StringView(badCharHex, 128u), sink, 64u),
                  "ParseHexBytes non-hex char rejected", static_cast<uint64_t>(badChars[c]));
        }
    }

    // 1.6 Non-canonical scalar S >= L malleability negatives
    Check(!Ed25519Verify(pub2, Span<const uint8_t>(msg2, 1u), MakeSig(kSigRfcVec2Malleable)),
          "Ed25519 malleable S+L rejected");
    {
        static constexpr uint8_t kOrderL[32] = {
            0xedu, 0xd3u, 0xf5u, 0x5cu, 0x1au, 0x63u, 0x12u, 0x58u, 0xd6u, 0x9cu, 0xf7u, 0xa2u, 0xdeu, 0xf9u, 0xdeu, 0x14u,
            0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x10u,
        };
        Signature64 sEqL = sig2;
        memcpy(sEqL.bytes + 32u, kOrderL, 32u);
        Check(!Ed25519Verify(pub2, Span<const uint8_t>(msg2, 1u), sEqL), "Ed25519 S==L rejected");

        Signature64 sGtL = sEqL;
        sGtL.bytes[32] = 0xeeu;
        Check(!Ed25519Verify(pub2, Span<const uint8_t>(msg2, 1u), sGtL), "Ed25519 S==L+1 rejected");

        Signature64 sAllFf = sig2;
        memset(sAllFf.bytes + 32u, 0xff, 32u);
        Check(!Ed25519Verify(pub2, Span<const uint8_t>(msg2, 1u), sAllFf), "Ed25519 S==0xff..ff rejected");
    }

    // 1.7 Wrong key & off-curve public key negatives
    Check(!Ed25519Verify(pub2, Span<const uint8_t>(), sig1), "Ed25519 vec1 with wrong pub2 rejected");
    Check(!Ed25519Verify(pub3, Span<const uint8_t>(), sig1), "Ed25519 vec1 with wrong pub3 rejected");
    Check(!Ed25519Verify(pub1, Span<const uint8_t>(msg2, 1u), sig2), "Ed25519 vec2 with wrong pub1 rejected");
    Check(!Ed25519Verify(pub1, Span<const uint8_t>(msg3, 2u), sig3), "Ed25519 vec3 with wrong pub1 rejected");
    {
        // Construct guaranteed off-curve y (y = 2 -> y^2 - 1 = 3, test invalid point rejection)
        PublicKey32 offCurve{};
        offCurve.bytes[0] = 0x02u;
        Check(!Ed25519Verify(offCurve, Span<const uint8_t>(), sig1), "Ed25519 off-curve pubkey rejected");
    }

    // 1.8 SHA-256 block-padding boundary & streaming equivalence (0, 55, 56, 63, 64, 65, 128 bytes)
    {
        const Digest32 emptySha = ComputeSha256(Span<const uint8_t>());
        char emptyHex[65]{};
        FormatDigestHex(emptySha, emptyHex);
        Check(strcmp(emptyHex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0,
              "SHA-256 empty matches FIPS 180-4");

        const size_t lengths[7] = {0u, 55u, 56u, 63u, 64u, 65u, 128u};
        const size_t chunks[3] = {1u, 7u, 63u};
        for (size_t li = 0; li < 7u; ++li) {
            const size_t len = lengths[li];
            Array<uint8_t> buf(allocCtx);
            Check(buf.Reserve(len + 1u), "Reserve SHA-256 boundary buffer");
            for (size_t j = 0; j < len; ++j) {
                (void)buf.TryPushBack(static_cast<uint8_t>((j * 17u + li * 31u + 5u) & 0xffu));
            }
            const Digest32 oneShot = ComputeSha256(Span<const uint8_t>(buf.Data(), buf.Size()));
            for (size_t ci = 0; ci < 3u; ++ci) {
                Sha256Hasher streaming;
                size_t off = 0u;
                while (off < len) {
                    const size_t take = (len - off) < chunks[ci] ? (len - off) : chunks[ci];
                    streaming.Update(buf.Data() + off, take);
                    off += take;
                }
                const Digest32 streamed = streaming.Finalize();
                Check(oneShot.Equals(streamed), "SHA-256 streaming matches one-shot", len * 100u + chunks[ci]);
            }
        }
    }

    // 1.9 ConstantTimeEquals boundaries
    {
        const uint8_t a[4] = {1u, 2u, 3u, 4u};
        const uint8_t b[4] = {1u, 2u, 3u, 5u};
        Check(ConstantTimeEquals(nullptr, nullptr, 0u), "ConstantTimeEquals zero-len nullptrs true");
        Check(!ConstantTimeEquals(nullptr, a, 4u), "ConstantTimeEquals lhs nullptr false");
        Check(!ConstantTimeEquals(a, nullptr, 4u), "ConstantTimeEquals rhs nullptr false");
        Check(!ConstantTimeEquals(a, b, 4u), "ConstantTimeEquals last-byte diff false");
    }

    // 1.10 ReleaseKeyRing capacity & lifecycle boundaries
    {
        ReleaseKeyRing ring;
        ring.Reset();
        const PublicKey32 zeroPub{};
        Check(ring.RegisterKey(0u, pub1) == ErrorCode::InvalidArgument, "KeyRing rejects keyId==0");
        Check(ring.RegisterKey(1u, zeroPub) == ErrorCode::InvalidArgument, "KeyRing rejects zero pubkey");
        Check(ring.RegisterKey(1u, pub1) == ErrorCode::Ok, "KeyRing registers key 1");
        Check(ring.RegisterKey(1u, pub2) == ErrorCode::DuplicateKey, "KeyRing rejects duplicate keyId");

        for (uint32_t id = 2u; id <= static_cast<uint32_t>(kMaxKeyRingKeys); ++id) {
            PublicKey32 pk = pub2;
            pk.bytes[0] ^= static_cast<uint8_t>(id);
            Check(ring.RegisterKey(id, pk) == ErrorCode::Ok, "KeyRing fills slot", id);
        }
        Check(ring.KeyCount() == kMaxKeyRingKeys, "KeyRing at exact capacity");
        Check(ring.RegisterKey(99u, pub3) == ErrorCode::OutOfCapacity, "KeyRing rejects 17th key");
        Check(ring.RevokeKey(999u) == ErrorCode::NotFound, "KeyRing RevokeKey unknown returns NotFound");
        Check(ring.VerifyDetached(999u, Span<const uint8_t>(), sig1) == KeyVerifyStatus::UnknownKey,
              "KeyRing VerifyDetached unknown returns UnknownKey");
        Check(ring.RevokeKey(1u) == ErrorCode::Ok, "KeyRing RevokeKey 1 succeeds");
        Check(ring.IsKeyRevoked(1u), "KeyRing IsKeyRevoked 1 true");
        Check(ring.VerifyDetached(1u, Span<const uint8_t>(), sig1) == KeyVerifyStatus::KeyRevoked,
              "KeyRing VerifyDetached revoked key returns KeyRevoked");

        const Digest32 zeroDigest{};
        Check(ring.RevokeContentDigest(zeroDigest) == ErrorCode::InvalidArgument,
              "KeyRing rejects revoking zero digest");
        const Digest32 firstDigest = MakeDigest(kLogicDigestA);
        Check(ring.RevokeContentDigest(firstDigest) == ErrorCode::Ok, "KeyRing revokes digest 1");
        Check(ring.RevokeContentDigest(firstDigest) == ErrorCode::Ok && ring.RevokedContentCount() == 1u,
              "KeyRing duplicate digest revocation is idempotent");
        for (size_t i = 1u; i < kMaxRevokedDigests; ++i) {
            Digest32 d = firstDigest;
            d.bytes[0] ^= static_cast<uint8_t>(i);
            Check(ring.RevokeContentDigest(d) == ErrorCode::Ok, "KeyRing fills revoked digest slot", i);
        }
        Digest32 overflowDigest = firstDigest;
        overflowDigest.bytes[1] ^= 0xffu;
        Check(ring.RevokeContentDigest(overflowDigest) == ErrorCode::OutOfCapacity,
              "KeyRing rejects 33rd revoked digest");
    }
}

// ============================================================================
// Group 2: Manifest Tampered-Byte Sweep & Canonicalization Boundaries
// ============================================================================
void TestGroup2ManifestTamperNegatives(AllocatorContext allocCtx) noexcept {
    ReleaseKeyRing ring;
    ring.Reset();
    Check(ring.RegisterKey(1u, MakePubKey(kPub1)) == ErrorCode::Ok, "G2 register key 1");
    Check(ring.RegisterKey(2u, MakePubKey(kPub2)) == ErrorCode::Ok, "G2 register key 2");

    const ShellCapabilities caps = MakeBaselineCaps(FeatureProfileId::Release2DWebStatic, PlatformTarget::Web, false, 5u);
    const UpdateManifest baseline = MakeTwoItemBaselineManifest(1u, kWebSigMultiItemDataKey1);
    const UpdatePayloadData payloads[2] = {{TextSpan(kPayload0Text)}, {TextSpan(kPayload1Text)}};

    // 2.1 Positive baseline acceptance
    const UpdateVerificationReport okRep = VerifyContentUpdate(caps, ring, baseline, Span<const UpdatePayloadData>(payloads, 2u));
    Check(okRep.accepted && okRep.reason == VerifyRejectionReason::None && okRep.effectiveMinSecurityVersion == 5u,
          "G2 baseline 2-item manifest accepted");

    // 2.2 CanonicalizeManifestForSigning capacity boundaries + SHA-256 export for Python parity check
    {
        uint8_t scratch[1024]{};
        size_t exactLen = 0u;
        Check(CanonicalizeManifestForSigning(baseline, scratch, sizeof(scratch), exactLen) && exactLen > 0u,
              "CanonicalizeManifestForSigning succeeds");
        const Digest32 canonSha = ComputeSha256(Span<const uint8_t>(scratch, exactLen));
        FormatDigestHex(canonSha, g_state.canonicalShaHex);
        FoldValue(UINT64_C(0xCA01), Fnv1a64(scratch, exactLen));

        size_t dummyLen = 0u;
        Check(!CanonicalizeManifestForSigning(baseline, nullptr, sizeof(scratch), dummyLen),
              "Canonicalize rejects nullptr buffer");
        Check(!CanonicalizeManifestForSigning(baseline, scratch, 0u, dummyLen),
              "Canonicalize rejects zero capacity");
        Check(!CanonicalizeManifestForSigning(baseline, scratch, exactLen - 1u, dummyLen),
              "Canonicalize rejects exactLen - 1 capacity");

        Array<uint8_t> exactBuf(allocCtx);
        Check(exactBuf.Reserve(exactLen), "Reserve exact-fit canonical buffer");
        for (size_t i = 0; i < exactLen; ++i) {
            (void)exactBuf.TryPushBack(0u);
        }
        size_t written = 0u;
        Check(CanonicalizeManifestForSigning(baseline, exactBuf.Data(), exactBuf.Size(), written) &&
                  written == exactLen && ConstantTimeEquals(exactBuf.Data(), scratch, exactLen),
              "Canonicalize succeeds at exact capacity");

        UpdateManifest tooMany = baseline;
        tooMany.itemCount = kMaxManifestItems + 1u;
        Check(!CanonicalizeManifestForSigning(tooMany, scratch, sizeof(scratch), dummyLen),
              "Canonicalize rejects itemCount > kMaxManifestItems");
    }

    // 2.3 Post-signing single-field tamper sweep across EVERY signable manifest field (23 fields)
    auto expectTamperInvalidSig = [&](const UpdateManifest& mutated, const char* label) noexcept {
        const UpdateVerificationReport r = VerifyContentUpdate(caps, ring, mutated, Span<const UpdatePayloadData>(payloads, 2u));
        Check(!r.accepted && r.reason == VerifyRejectionReason::InvalidSignature, label, static_cast<uint64_t>(r.reason));
    };

    {
        UpdateManifest m = baseline; m.gameId = "com.novaengine.packaginG";
        expectTamperInvalidSig(m, "Tamper gameId -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.channel = "web-proD";
        expectTamperInvalidSig(m, "Tamper channel -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.platform = PlatformTarget::Android;
        expectTamperInvalidSig(m, "Tamper platform -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.abi = "wasm64";
        expectTamperInvalidSig(m, "Tamper abi -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.engineAbiVersion = 2u;
        expectTamperInvalidSig(m, "Tamper engineAbiVersion -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.minRuntimeVersion = 1u;
        expectTamperInvalidSig(m, "Tamper minRuntimeVersion -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.schemaHash ^= 1u;
        expectTamperInvalidSig(m, "Tamper schemaHash -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.featureHash ^= 1u;
        expectTamperInvalidSig(m, "Tamper featureHash -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.contentVersion = 3u;
        expectTamperInvalidSig(m, "Tamper contentVersion -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.securityVersion = 6u;
        expectTamperInvalidSig(m, "Tamper securityVersion -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.minSecurityVersionFloor = 6u;
        expectTamperInvalidSig(m, "Tamper minSecurityVersionFloor -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.updateKind = UpdateKind::ExecutableLogic;
        expectTamperInvalidSig(m, "Tamper updateKind -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.requiredRepresentationBit = kRepSourceScript;
        expectTamperInvalidSig(m, "Tamper requiredRepresentationBit -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.shellDigest.bytes[0] ^= 0x01u;
        expectTamperInvalidSig(m, "Tamper shellDigest[0] -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.logicContentDigest.bytes[31] ^= 0x80u;
        expectTamperInvalidSig(m, "Tamper logicContentDigest[31] -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.derivedDigest.bytes[15] ^= 0x10u;
        expectTamperInvalidSig(m, "Tamper derivedDigest[15] -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.items[0].path = "data/levelS.json";
        expectTamperInvalidSig(m, "Tamper items[0].path -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.items[0].declaredKind = UpdateKind::ExecutableLogic;
        expectTamperInvalidSig(m, "Tamper items[0].declaredKind -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.items[0].representationBit = kRepSourceScript;
        expectTamperInvalidSig(m, "Tamper items[0].representationBit -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.items[0].sizeBytes += 1u;
        expectTamperInvalidSig(m, "Tamper items[0].sizeBytes -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.items[0].sha256.bytes[0] ^= 0x01u;
        expectTamperInvalidSig(m, "Tamper items[0].sha256[0] -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.items[1].path = "data/stringS.bin";
        expectTamperInvalidSig(m, "Tamper items[1].path -> InvalidSignature");
    }
    {
        UpdateManifest m = baseline; m.items[1].sha256.bytes[31] ^= 0x01u;
        expectTamperInvalidSig(m, "Tamper items[1].sha256[31] -> InvalidSignature");
    }

    // 2.4 Signature byte tamper sweep across all 64 offsets of manifest.signature
    for (size_t i = 0; i < kEd25519SignatureSize; ++i) {
        UpdateManifest m = baseline;
        m.signature.bytes[i] ^= 0x80u;
        const UpdateVerificationReport r = VerifyContentUpdate(caps, ring, m, Span<const UpdatePayloadData>(payloads, 2u));
        Check(!r.accepted && r.reason == VerifyRejectionReason::InvalidSignature,
              "Manifest signature byte tamper -> InvalidSignature", i);
    }

    // 2.5 Payload tamper, size mismatch, count mismatch & empty/overflow item lists
    {
        Array<uint8_t> tampered0(allocCtx);
        const Span<const uint8_t> p0 = TextSpan(kPayload0Text);
        Check(tampered0.Reserve(p0.Size() + 1u), "Reserve tampered payload 0");
        for (size_t i = 0; i < p0.Size(); ++i) {
            (void)tampered0.TryPushBack(p0[i]);
        }
        tampered0.Data()[p0.Size() - 1u] ^= 0x01u;
        const UpdatePayloadData badP0[2] = {{Span<const uint8_t>(tampered0.Data(), tampered0.Size())}, {TextSpan(kPayload1Text)}};
        const UpdateVerificationReport r0 = VerifyContentUpdate(caps, ring, baseline, Span<const UpdatePayloadData>(badP0, 2u));
        Check(!r0.accepted && r0.reason == VerifyRejectionReason::PayloadChecksumMismatch && r0.failingItemIndex == 0u,
              "Tampered item 0 payload checksum rejected at index 0");

        // Truncated item 0 payload (same prefix, 1 byte shorter)
        const UpdatePayloadData truncP0[2] = {{Span<const uint8_t>(p0.Data(), p0.Size() - 1u)}, {TextSpan(kPayload1Text)}};
        const UpdateVerificationReport rt0 = VerifyContentUpdate(caps, ring, baseline, Span<const UpdatePayloadData>(truncP0, 2u));
        Check(!rt0.accepted && rt0.reason == VerifyRejectionReason::PayloadSizeMismatch && rt0.failingItemIndex == 0u,
              "Truncated item 0 payload size rejected at index 0");

        // Tampered item 1 payload checksum
        Array<uint8_t> tampered1(allocCtx);
        const Span<const uint8_t> p1 = TextSpan(kPayload1Text);
        Check(tampered1.Reserve(p1.Size() + 1u), "Reserve tampered payload 1");
        for (size_t i = 0; i < p1.Size(); ++i) {
            (void)tampered1.TryPushBack(p1[i]);
        }
        tampered1.Data()[0] ^= 0x04u;
        const UpdatePayloadData badP1[2] = {{p0}, {Span<const uint8_t>(tampered1.Data(), tampered1.Size())}};
        const UpdateVerificationReport r1 = VerifyContentUpdate(caps, ring, baseline, Span<const UpdatePayloadData>(badP1, 2u));
        Check(!r1.accepted && r1.reason == VerifyRejectionReason::PayloadChecksumMismatch && r1.failingItemIndex == 1u,
              "Tampered item 1 payload checksum rejected at index 1");

        // Extended item 1 payload
        tampered1.Data()[0] ^= 0x04u;
        (void)tampered1.TryPushBack('!');
        const UpdatePayloadData extP1[2] = {{p0}, {Span<const uint8_t>(tampered1.Data(), tampered1.Size())}};
        const UpdateVerificationReport re1 = VerifyContentUpdate(caps, ring, baseline, Span<const UpdatePayloadData>(extP1, 2u));
        Check(!re1.accepted && re1.reason == VerifyRejectionReason::PayloadSizeMismatch && re1.failingItemIndex == 1u,
              "Extended item 1 payload size rejected at index 1");
    }

    // Payload count mismatch (1 instead of 2; 3 instead of 2) and empty/overflow itemCount
    {
        const UpdateVerificationReport rLess = VerifyContentUpdate(caps, ring, baseline, Span<const UpdatePayloadData>(payloads, 1u));
        Check(!rLess.accepted && rLess.reason == VerifyRejectionReason::PayloadCountMismatch,
              "Fewer payload buffers than itemCount rejected");

        const UpdatePayloadData threePayloads[3] = {payloads[0], payloads[1], payloads[0]};
        const UpdateVerificationReport rMore = VerifyContentUpdate(caps, ring, baseline, Span<const UpdatePayloadData>(threePayloads, 3u));
        Check(!rMore.accepted && rMore.reason == VerifyRejectionReason::PayloadCountMismatch,
              "More payload buffers than itemCount rejected");

        UpdateManifest emptyM = baseline;
        emptyM.itemCount = 0u;
        const UpdateVerificationReport rEmpty = VerifyContentUpdate(caps, ring, emptyM, Span<const UpdatePayloadData>());
        Check(!rEmpty.accepted && rEmpty.reason == VerifyRejectionReason::EmptyPayloadList,
              "Zero itemCount rejected as EmptyPayloadList");

        UpdateManifest overM = baseline;
        overM.itemCount = kMaxManifestItems + 1u;
        const UpdateVerificationReport rOver = VerifyContentUpdate(caps, ring, overM, Span<const UpdatePayloadData>(payloads, 2u));
        Check(!rOver.accepted && rOver.reason == VerifyRejectionReason::EmptyPayloadList,
              "Overflow itemCount rejected as EmptyPayloadList");
    }
}

// ============================================================================
// Group 3: Wrong Key, Key Rotation & Content Revocation Negatives
// ============================================================================
void TestGroup3WrongKeyAndRevocationNegatives() noexcept {
    ReleaseKeyRing ring;
    ring.Reset();
    Check(ring.RegisterKey(1u, MakePubKey(kPub1)) == ErrorCode::Ok, "G3 register key 1");
    Check(ring.RegisterKey(2u, MakePubKey(kPub2)) == ErrorCode::Ok, "G3 register key 2");

    const ShellCapabilities caps = MakeBaselineCaps(FeatureProfileId::Release2DWebStatic, PlatformTarget::Web, false, 5u);
    const UpdateManifest mKey1 = MakeTwoItemBaselineManifest(1u, kWebSigMultiItemDataKey1);
    const UpdatePayloadData payloads[2] = {{TextSpan(kPayload0Text)}, {TextSpan(kPayload1Text)}};

    // 3.1 Wrong registered keyId (signed with Key 1, claims keyId = 2) -> InvalidSignature
    {
        UpdateManifest wrongKey = mKey1;
        wrongKey.keyId = 2u;
        const UpdateVerificationReport r = VerifyContentUpdate(caps, ring, wrongKey, Span<const UpdatePayloadData>(payloads, 2u));
        Check(!r.accepted && r.reason == VerifyRejectionReason::InvalidSignature,
              "Signed with key 1 claiming key 2 rejected as InvalidSignature");
    }

    // 3.2 Unknown keyId (999 and 0) -> UnknownKey
    {
        UpdateManifest unknownKey = mKey1;
        unknownKey.keyId = 999u;
        const UpdateVerificationReport r = VerifyContentUpdate(caps, ring, unknownKey, Span<const UpdatePayloadData>(payloads, 2u));
        Check(!r.accepted && r.reason == VerifyRejectionReason::UnknownKey,
              "Unknown keyId 999 rejected as UnknownKey");

        UpdateManifest zeroKey = mKey1;
        zeroKey.keyId = 0u;
        const UpdateVerificationReport r0 = VerifyContentUpdate(caps, ring, zeroKey, Span<const UpdatePayloadData>(payloads, 2u));
        Check(!r0.accepted && r0.reason == VerifyRejectionReason::UnknownKey,
              "Zero keyId rejected as UnknownKey");
    }

    // 3.3 Key rotation: revoke key 1 -> key 1 manifest rejected, key 2 re-signed manifest accepted
    {
        ReleaseKeyRing rotRing = ring;
        Check(rotRing.RevokeKey(1u) == ErrorCode::Ok, "Revoke key 1 for rotation");
        const UpdateVerificationReport rOld = VerifyContentUpdate(caps, rotRing, mKey1, Span<const UpdatePayloadData>(payloads, 2u));
        Check(!rOld.accepted && rOld.reason == VerifyRejectionReason::KeyRevoked,
              "Revoked key 1 manifest rejected as KeyRevoked");

        const UpdateManifest mKey2 = MakeTwoItemBaselineManifest(2u, kWebSigMultiItemDataKey2);
        const UpdateVerificationReport rNew = VerifyContentUpdate(caps, rotRing, mKey2, Span<const UpdatePayloadData>(payloads, 2u));
        Check(rNew.accepted && rNew.reason == VerifyRejectionReason::None,
              "Rotated key 2 manifest accepted after key 1 revocation");
    }

    // 3.4 Content revocation by logicContentDigest and by derivedDigest
    {
        ReleaseKeyRing revLogicRing = ring;
        Check(revLogicRing.RevokeContentDigest(MakeDigest(kLogicDigestB)) == ErrorCode::Ok, "Revoke logicContentDigest");
        const UpdateVerificationReport rLogic = VerifyContentUpdate(caps, revLogicRing, mKey1, Span<const UpdatePayloadData>(payloads, 2u));
        Check(!rLogic.accepted && rLogic.reason == VerifyRejectionReason::RevokedContent,
              "Revoked logicContentDigest rejected");

        ReleaseKeyRing revDerivedRing = ring;
        Check(revDerivedRing.RevokeContentDigest(MakeDigest(kDerivedDigest)) == ErrorCode::Ok, "Revoke derivedDigest");
        const UpdateVerificationReport rDerived = VerifyContentUpdate(caps, revDerivedRing, mKey1, Span<const UpdatePayloadData>(payloads, 2u));
        Check(!rDerived.accepted && rDerived.reason == VerifyRejectionReason::RevokedContent,
              "Revoked derivedDigest rejected");
    }
}

// ============================================================================
// Group 4: Anti-Downgrade, Monotonic Floor & Target/ABI Compatibility Negatives
// ============================================================================
void TestGroup4DowngradeAndCompatibilityNegatives() noexcept {
    ReleaseKeyRing ring;
    ring.Reset();
    Check(ring.RegisterKey(1u, MakePubKey(kPub1)) == ErrorCode::Ok, "G4 register key 1");

    const UpdatePayloadData payloads[2] = {{TextSpan(kPayload0Text)}, {TextSpan(kPayload1Text)}};

    // 4.1 SecurityVersion boundary: secVer=4 accepted at floor=4, rejected at floor=5
    {
        UpdateManifest mSec4 = MakeTwoItemBaselineManifest(1u, kWebSigSecVersion4);
        mSec4.securityVersion = 4u;
        mSec4.minSecurityVersionFloor = 4u;

        const ShellCapabilities capsFloor4 = MakeBaselineCaps(FeatureProfileId::Release2DWebStatic, PlatformTarget::Web, false, 4u);
        const UpdateVerificationReport rEq = VerifyContentUpdate(capsFloor4, ring, mSec4, Span<const UpdatePayloadData>(payloads, 2u));
        Check(rEq.accepted && rEq.effectiveMinSecurityVersion == 4u, "SecurityVersion == floor accepted");

        const ShellCapabilities capsFloor5 = MakeBaselineCaps(FeatureProfileId::Release2DWebStatic, PlatformTarget::Web, false, 5u);
        const UpdateVerificationReport rDown = VerifyContentUpdate(capsFloor5, ring, mSec4, Span<const UpdatePayloadData>(payloads, 2u));
        Check(!rDown.accepted && rDown.reason == VerifyRejectionReason::SecurityVersionDowngrade,
              "SecurityVersion == floor - 1 rejected as SecurityVersionDowngrade");
    }

    // 4.2 Candidate manifest CANNOT lower existing MinSecurityVersion floor, CAN raise it
    {
        const ShellCapabilities capsFloor5 = MakeBaselineCaps(FeatureProfileId::Release2DWebStatic, PlatformTarget::Web, false, 5u);

        UpdateManifest mLowerFloor = MakeTwoItemBaselineManifest(1u, kWebSigFloorLowerAttempt);
        mLowerFloor.securityVersion = 5u;
        mLowerFloor.minSecurityVersionFloor = 2u;
        const UpdateVerificationReport rLow = VerifyContentUpdate(capsFloor5, ring, mLowerFloor, Span<const UpdatePayloadData>(payloads, 2u));
        Check(rLow.accepted && rLow.effectiveMinSecurityVersion == 5u,
              "Manifest minSecurityVersionFloor=2 cannot lower active floor=5");

        UpdateManifest mRaiseFloor = MakeTwoItemBaselineManifest(1u, kWebSigFloorRaise);
        mRaiseFloor.securityVersion = 6u;
        mRaiseFloor.minSecurityVersionFloor = 7u;
        const UpdateVerificationReport rRaise = VerifyContentUpdate(capsFloor5, ring, mRaiseFloor, Span<const UpdatePayloadData>(payloads, 2u));
        Check(rRaise.accepted && rRaise.effectiveMinSecurityVersion == 7u,
              "Manifest minSecurityVersionFloor=7 raises effective floor to 7");
    }

    // 4.3 PairedUpdateCoordinator monotonic TrustedMinSecurityVersion anti-downgrade & voucher corruption
    {
        FaultInjectablePairedStore store;
        store.Reset(64u * 1024u * 1024u);

        PairedRecord pairA{};
        pairA.contentDigest = MakeDigest(kLogicDigestA);
        pairA.contentVersion = 1u;
        pairA.savePartitionId = 1u;
        pairA.saveRevision = 41u;
        pairA.migrationBaselineRev = 41u;
        pairA.securityVersion = 1u;
        pairA.minSecurityVersion = 1u;
        pairA.minReadableContentVersion = 1u;
        pairA.commitGen = 1u;
        pairA.valid = true;

        SavePartitionState save41{};
        save41.partitionId = 1u;
        save41.saveRevision = 41u;
        save41.writtenByContentVersion = 1u;
        save41.minReadableContentVersion = 1u;
        save41.payloadChecksum = UINT64_C(0x41414141);
        save41.valid = true;
        Check(store.SeedActivePair(pairA, save41) == ErrorCode::Ok, "Seed paired store with A(sec=1)");

        PairedUpdateCoordinator coord(store, ring);
        const ShellCapabilities lowCallerCaps = MakeBaselineCaps(FeatureProfileId::Release2DWebStatic, PlatformTarget::Web, false, 1u);

        // Commit B (contentVersion=2, securityVersion=3, floor=3) -> raises TrustedMinSecurityVersion to 3
        UpdateManifest mB = MakeTwoItemBaselineManifest(1u, kWebSigPairedB);
        mB.contentVersion = 2u;
        mB.securityVersion = 3u;
        mB.minSecurityVersionFloor = 3u;
        mB.logicContentDigest = MakeDigest(kLogicDigestB);

        CandidateUpdateParams paramsB{};
        paramsB.manifest = mB;
        paramsB.payloads = Span<const UpdatePayloadData>(payloads, 2u);
        paramsB.targetSavePartitionId = 2u;
        paramsB.migratedMinReadableContentVersion = 1u; // Save still readable by A
        const UpdateTransactionReport repB = coord.ExecuteUpdate(lowCallerCaps, paramsB);
        Check(repB.committed && repB.activePair.securityVersion == 3u && store.TrustedMinSecurityVersion() == 3u,
              "Commit B raises TrustedMinSecurityVersion to 3");

        // Exercise a policy change on the actually committed B, including residue
        // from the next update. Neither a rejected boot nor a retry can select A.
        for (uint32_t mode = 0u; mode < 2u; ++mode) {
            FaultInjectablePairedStore durable = store;
            ReleaseKeyRing currentPolicy = ring;
            PairedUpdateCoordinator boot(durable, currentPolicy);
            Check(boot.RecoverOnBoot().recoveryOutcome == RecoveryOutcome::CleanActive,
                  "G4 committed B accepted exactly at the trusted floor");
            Check(durable.WriteFormalSave(2u, 43u, 2u, 2u, UINT64_C(0x43434343)) == ErrorCode::Ok,
                  "G4 preserve active revision before recovery");
            if (mode == 0u) {
                Check(currentPolicy.RevokeContentDigest(mB.logicContentDigest) == ErrorCode::Ok,
                      "G4 retire committed B");
            } else {
                durable.SetTrustedMinSecurityVersion(4u);
            }
            durable.SetStagedBytes(128u);
            durable.SimulatePowerLoss();
            for (uint32_t attempt = 0u; attempt < 2u; ++attempt) {
                const auto result = boot.RecoverOnBoot();
                const auto* saved = durable.FindPartition(2u);
                Check(!result.committed && result.finalStage == UpdateStage::RepairRequired &&
                          result.recoveryOutcome == RecoveryOutcome::RepairRequiredRevokedFallback &&
                          result.preservedSaveRevision == 43u && durable.StagedBytes() == 128u &&
                          durable.ActiveIndexSlot() == 1u && saved && saved->saveRevision == 43u &&
                          saved->payloadChecksum == UINT64_C(0x43434343),
                      "G4 rejected committed B remains in repair without discarding revision 43");
            }
            const TrialMarker before = durable.GetTrialMarker();
            const auto refused = boot.RecordBootFailureAndRecover();
            Check(refused.finalStage == UpdateStage::RepairRequired && !refused.activePair.valid &&
                      durable.GetTrialMarker().active == before.active &&
                      durable.GetTrialMarker().consecutiveFailures == before.consecutiveFailures &&
                      durable.GetTrialMarker().healthConfirmed == before.healthConfirmed,
                  "G4 ineligible content cannot consume a trial attempt");
        }

        // Attempt C (contentVersion=3 > 2, securityVersion=2 < 3) with caller passing stale minSecurityVersion=1!
        UpdateManifest mC = MakeTwoItemBaselineManifest(1u, kWebSigPairedCDowngrade);
        mC.contentVersion = 3u;
        mC.securityVersion = 2u;
        mC.minSecurityVersionFloor = 2u;
        mC.logicContentDigest = MakeDigest(kLogicDigestC);

        CandidateUpdateParams paramsC{};
        paramsC.manifest = mC;
        paramsC.payloads = Span<const UpdatePayloadData>(payloads, 2u);
        paramsC.targetSavePartitionId = 3u;
        const UpdateTransactionReport repC = coord.ExecuteUpdate(lowCallerCaps, paramsC);
        Check(!repC.committed && repC.verifyReason == VerifyRejectionReason::SecurityVersionDowngrade &&
                  repC.activePair.contentVersion == 2u,
              "PairedUpdateCoordinator blocks secVer downgrade via monotonic TrustedMinSecurityVersion");

        // Repeated boot failures on B: even though save is readable by A, A.securityVersion(1) < TrustedMinSecurityVersion(3)!
        // MUST refuse rollback to downgraded A and enter RepairRequired!
        (void)coord.RecordBootFailureAndRecover();
        const UpdateTransactionReport repCrash = coord.RecordBootFailureAndRecover();
        Check(!repCrash.committed && repCrash.finalStage == UpdateStage::RepairRequired &&
                  repCrash.recoveryOutcome == RecoveryOutcome::RepairRequiredRevokedFallback &&
                  repCrash.activePair.contentVersion == 2u,
              "Boot crash refuses rollback to A below TrustedMinSecurityVersion");

        // Unseeded store (no valid voucher) -> RecoverOnBoot enters RepairRequired
        FaultInjectablePairedStore emptyStore;
        emptyStore.Reset();
        PairedUpdateCoordinator emptyCoord(emptyStore, ring);
        const UpdateTransactionReport repEmpty = emptyCoord.RecoverOnBoot();
        Check(!repEmpty.committed && repEmpty.finalStage == UpdateStage::RepairRequired,
              "Corrupted/empty dual-slot vouchers enter RepairRequired");
    }

    // 4.4 All 8 target/ABI/schema/feature/runtime compatibility negatives (all validly signed!) + retired platforms
    const ShellCapabilities caps = MakeBaselineCaps(FeatureProfileId::Release2DWebStatic, PlatformTarget::Web, false, 5u);
    {
        UpdateManifest m = MakeTwoItemBaselineManifest(1u, kWebSigWrongGameId);
        m.gameId = "com.evil.spoof";
        Check(VerifyContentUpdate(caps, ring, m, Span<const UpdatePayloadData>(payloads, 2u)).reason ==
                  VerifyRejectionReason::GameIdMismatch,
              "Signed wrong gameId -> GameIdMismatch");
    }
    {
        UpdateManifest m = MakeTwoItemBaselineManifest(1u, kWebSigWrongChannel);
        m.channel = "web-staging";
        Check(VerifyContentUpdate(caps, ring, m, Span<const UpdatePayloadData>(payloads, 2u)).reason ==
                  VerifyRejectionReason::ChannelMismatch,
              "Signed wrong channel -> ChannelMismatch");
    }
    {
        UpdateManifest m = MakeTwoItemBaselineManifest(1u, kWebSigWrongPlatform);
        m.platform = PlatformTarget::Android;
        Check(VerifyContentUpdate(caps, ring, m, Span<const UpdatePayloadData>(payloads, 2u)).reason ==
                  VerifyRejectionReason::PlatformMismatch,
              "Signed wrong platform -> PlatformMismatch");
    }
    {
        UpdateManifest m = MakeTwoItemBaselineManifest(1u, kWebSigWrongAbi);
        m.abi = "arm64-v8a";
        Check(VerifyContentUpdate(caps, ring, m, Span<const UpdatePayloadData>(payloads, 2u)).reason ==
                  VerifyRejectionReason::AbiMismatch,
              "Signed wrong ABI -> AbiMismatch");
    }
    {
        UpdateManifest m = MakeTwoItemBaselineManifest(1u, kWebSigWrongEngineAbi);
        m.engineAbiVersion = 2u;
        Check(VerifyContentUpdate(caps, ring, m, Span<const UpdatePayloadData>(payloads, 2u)).reason ==
                  VerifyRejectionReason::EngineAbiMismatch,
              "Signed wrong engineAbiVersion -> EngineAbiMismatch");
    }
    {
        UpdateManifest m = MakeTwoItemBaselineManifest(1u, kWebSigWrongSchemaHash);
        m.schemaHash = UINT64_C(0x1122334455667789);
        Check(VerifyContentUpdate(caps, ring, m, Span<const UpdatePayloadData>(payloads, 2u)).reason ==
                  VerifyRejectionReason::SchemaHashMismatch,
              "Signed wrong schemaHash -> SchemaHashMismatch");
    }
    {
        UpdateManifest m = MakeTwoItemBaselineManifest(1u, kWebSigWrongFeatureHash);
        m.featureHash = UINT64_C(0x8877665544332210);
        Check(VerifyContentUpdate(caps, ring, m, Span<const UpdatePayloadData>(payloads, 2u)).reason ==
                  VerifyRejectionReason::FeatureHashMismatch,
              "Signed wrong featureHash -> FeatureHashMismatch");
    }
    {
        UpdateManifest m = MakeTwoItemBaselineManifest(1u, kWebSigHighMinRuntime);
        m.minRuntimeVersion = 99u;
        Check(VerifyContentUpdate(caps, ring, m, Span<const UpdatePayloadData>(payloads, 2u)).reason ==
                  VerifyRejectionReason::MinRuntimeUnsatisfied,
              "Signed high minRuntimeVersion -> MinRuntimeUnsatisfied");
    }
    {
        const PlatformTarget retired[3] = {
            PlatformTarget::Windows, PlatformTarget::MinigameWx, PlatformTarget::MinigameTt,
        };
        for (size_t i = 0; i < 3u; ++i) {
            UpdateManifest m = MakeTwoItemBaselineManifest(1u, kWebSigMultiItemDataKey1);
            m.platform = retired[i];
            Check(VerifyContentUpdate(caps, ring, m, Span<const UpdatePayloadData>(payloads, 2u)).reason ==
                      VerifyRejectionReason::UnsupportedPlatform,
                  "Retired ADR-0020 manifest platform -> UnsupportedPlatform", i);
        }
    }
}

// ============================================================================
// Group 5: Stripped Closure, Spoofed Executable & Release Gate Negatives
// ============================================================================
void TestGroup5StrippedClosureAndGateNegatives() noexcept {
    ReleaseKeyRing ring;
    ring.Reset();
    Check(ring.RegisterKey(1u, MakePubKey(kPub1)) == ErrorCode::Ok, "G5 register key 1");

    // 5.1 DefaultAllowedRepresentations stripped-closure matrix across profiles x platforms
    const FeatureProfileId allProfiles[6] = {
        FeatureProfileId::DevDesktop,
        FeatureProfileId::Release2DWebStatic,
        FeatureProfileId::Release2DWebSource,
        FeatureProfileId::Experiment2DSerialized,
        FeatureProfileId::Release2DMobile,
        FeatureProfileId::OfflineHeadless,
    };
    const uint32_t kDynamicReps = kRepSourceScript | kRepSerializedProgram | kRepWasmModule | kRepNativeDynamicLib;
    for (size_t i = 0; i < 6u; ++i) {
        // iOS strictly strips ALL dynamic representations across EVERY profile
        const uint32_t iosMask = DefaultAllowedRepresentations(allProfiles[i], PlatformTarget::IOS);
        Check(iosMask == (kRepDataOnly | kRepStaticAotOnly) && (iosMask & kDynamicReps) == 0u,
              "iOS strips dynamic representations across all profiles", i);
        // Retired/unsupported targets return 0 allowed representations across EVERY profile
        Check(DefaultAllowedRepresentations(allProfiles[i], PlatformTarget::Windows) == 0u,
              "Retired Windows player target returns 0 reps", i);
        Check(DefaultAllowedRepresentations(allProfiles[i], PlatformTarget::MinigameWx) == 0u,
              "Retired MinigameWx target returns 0 reps", i);
        Check(DefaultAllowedRepresentations(allProfiles[i], PlatformTarget::MinigameTt) == 0u,
              "Retired MinigameTt target returns 0 reps", i);
        Check(DefaultAllowedRepresentations(allProfiles[i], PlatformTarget::OHOS) == 0u,
              "Removed OHOS target returns 0 reps", i);
    }
    const PlatformTarget staticPlatforms[4] = {
        PlatformTarget::Web, PlatformTarget::MacOS, PlatformTarget::Android, PlatformTarget::Headless,
    };
    for (size_t i = 0; i < 4u; ++i) {
        Check((DefaultAllowedRepresentations(FeatureProfileId::Release2DWebStatic, staticPlatforms[i]) & kDynamicReps) == 0u,
              "Release2DWebStatic strips all dynamic reps", i);
        Check((DefaultAllowedRepresentations(FeatureProfileId::Release2DMobile, staticPlatforms[i]) & kDynamicReps) == 0u,
              "Release2DMobile strips all dynamic reps", i);
        Check((DefaultAllowedRepresentations(FeatureProfileId::OfflineHeadless, staticPlatforms[i]) & kDynamicReps) == 0u,
              "OfflineHeadless strips all dynamic reps", i);
    }

    // 5.2 ExecutableLogic SourceScript vs Static/iOS policy intersection
    {
        const Span<const uint8_t> sp = TextSpan(kScriptPayloadText);
        UpdateManifest mExec = MakeTwoItemBaselineManifest(1u, kWebSigExecutableSource);
        mExec.updateKind = UpdateKind::ExecutableLogic;
        mExec.requiredRepresentationBit = kRepSourceScript;
        mExec.itemCount = 1u;
        mExec.items[0].path = "scripts/hot.das";
        mExec.items[0].declaredKind = UpdateKind::ExecutableLogic;
        mExec.items[0].representationBit = kRepSourceScript;
        mExec.items[0].sizeBytes = sp.Size();
        mExec.items[0].sha256 = ComputeSha256(sp);
        const UpdatePayloadData execPayloads[1] = {{sp}};

        const ShellCapabilities webSourceCaps = MakeBaselineCaps(FeatureProfileId::Release2DWebSource, PlatformTarget::Web, true, 5u);
        Check(VerifyContentUpdate(webSourceCaps, ring, mExec, Span<const UpdatePayloadData>(execPayloads, 1u)).accepted,
              "SourceScript accepted on Web Release2DWebSource");

        // Even if someone forces allowedRepresentationsMask |= kRepSourceScript on Static profile, policy intersection rejects!
        ShellCapabilities forgedStaticCaps = MakeBaselineCaps(FeatureProfileId::Release2DWebStatic, PlatformTarget::Web, true, 5u);
        forgedStaticCaps.allowedRepresentationsMask |= kRepSourceScript;
        Check(VerifyContentUpdate(forgedStaticCaps, ring, mExec, Span<const UpdatePayloadData>(execPayloads, 1u)).reason ==
                  VerifyRejectionReason::UnsupportedRepresentation,
              "Forged allowedRepresentationsMask cannot bypass Release2DWebStatic stripped closure");

        // DataContent claiming requiredRepresentationBit = kRepSourceScript rejected
        const UpdatePayloadData dataPayloads[2] = {{TextSpan(kPayload0Text)}, {TextSpan(kPayload1Text)}};
        UpdateManifest mBadRep = MakeTwoItemBaselineManifest(1u, kWebSigDataWrongRepBit);
        mBadRep.requiredRepresentationBit = kRepSourceScript;
        Check(VerifyContentUpdate(webSourceCaps, ring, mBadRep, Span<const UpdatePayloadData>(dataPayloads, 2u)).reason ==
                  VerifyRejectionReason::UnsupportedRepresentation,
              "DataContent with non-DataOnly representation bit rejected");

        // Mixed manifest: DataContent header hiding ExecutableLogic item at index 1
        UpdateManifest mMixed = MakeTwoItemBaselineManifest(1u, kWebSigMixedHiddenLogicItem);
        mMixed.items[1].path = "scripts/hidden.das";
        mMixed.items[1].declaredKind = UpdateKind::ExecutableLogic;
        mMixed.items[1].representationBit = kRepSourceScript;
        mMixed.items[1].sizeBytes = sp.Size();
        mMixed.items[1].sha256 = ComputeSha256(sp);
        const UpdatePayloadData mixedPayloads[2] = {{TextSpan(kPayload0Text)}, {sp}};
        const UpdateVerificationReport rMix = VerifyContentUpdate(webSourceCaps, ring, mMixed, Span<const UpdatePayloadData>(mixedPayloads, 2u));
        Check(!rMix.accepted && rMix.reason == VerifyRejectionReason::RemoteLogicDisallowed && rMix.failingItemIndex == 1u,
              "Hidden ExecutableLogic item inside DataContent manifest rejected at index 1");
    }

    // 5.3 Spoofed executable extension & all 6 signed spoofed-magic payloads
    const ShellCapabilities staticCaps = MakeBaselineCaps(FeatureProfileId::Release2DWebStatic, PlatformTarget::Web, false, 5u);
    {
        UpdateManifest mExt = MakeTwoItemBaselineManifest(1u, kWebSigSpoofedExtOnItem1);
        mExt.items[1].path = "data/innocent.wasm";
        const UpdatePayloadData p[2] = {{TextSpan(kPayload0Text)}, {TextSpan(kPayload1Text)}};
        const UpdateVerificationReport r = VerifyContentUpdate(staticCaps, ring, mExt, Span<const UpdatePayloadData>(p, 2u));
        Check(!r.accepted && r.reason == VerifyRejectionReason::SpoofedExecutableExtension && r.failingItemIndex == 1u,
              "Spoofed .wasm extension in DataContent rejected at index 1");
    }

    const uint8_t peBytes[] = {'M', 'Z', 0x90u, 0x00u, 0x03u, 0x00u, 0x00u, 0x00u, 's', 'p', 'o', 'o', 'f'};
    const uint8_t wasmBytes[] = {0x00u, 'a', 's', 'm', 0x01u, 0x00u, 0x00u, 0x00u, 's', 'p', 'o', 'o', 'f'};
    const uint8_t machOBytes[] = {0xcfu, 0xfau, 0xedu, 0xfeu, 's', 'p', 'o', 'o', 'f'};
    const uint8_t shebangBytes[] = {'#', '!', '/', 'b', 'i', 'n', '/', 's', 'h', '\n', 'e', 'c', 'h', 'o', ' ', 'h', 'i'};
    const uint8_t nvbcBytes[] = {'N', 'V', 'B', 'C', 0x01u, 0x00u, 0x00u, 0x00u, 'c', 'o', 'd', 'e'};
    const char* jsEvalStr = "{\"k\":1};eval(payload)";

    struct MagicCase {
        const char* path;
        Span<const uint8_t> bytes;
        const uint8_t* sig;
        ExecutableMagicKind expected;
        const char* label;
    };
    const MagicCase magicCases[6] = {
        {"data/img.png", Span<const uint8_t>(peBytes, sizeof(peBytes)), kWebSigSpoofedPeMagic, ExecutableMagicKind::PeExecutable, "Signed PE magic in .png rejected"},
        {"data/table.bin", Span<const uint8_t>(wasmBytes, sizeof(wasmBytes)), kWebSigSpoofedWasmMagic, ExecutableMagicKind::WasmModule, "Signed WASM magic in .bin rejected"},
        {"data/mesh.dat", Span<const uint8_t>(machOBytes, sizeof(machOBytes)), kWebSigSpoofedMachOMagic, ExecutableMagicKind::MachOBinary, "Signed Mach-O magic in .dat rejected"},
        {"data/notes.txt", Span<const uint8_t>(shebangBytes, sizeof(shebangBytes)), kWebSigSpoofedShebangMagic, ExecutableMagicKind::ScriptShebang, "Signed shebang in .txt rejected"},
        {"data/blob.pak", Span<const uint8_t>(nvbcBytes, sizeof(nvbcBytes)), kWebSigSpoofedNvbcMagic, ExecutableMagicKind::NovaBytecode, "Signed NVBC magic in .pak rejected"},
        {"data/cfg.json", TextSpan(jsEvalStr), kWebSigSpoofedJsEvalMagic, ExecutableMagicKind::DaScriptSource, "Signed JS eval( in .json rejected"},
    };
    for (size_t i = 0; i < 6u; ++i) {
        const UpdateManifest m = MakeSingleItemDataManifest(magicCases[i].path, magicCases[i].bytes, magicCases[i].sig);
        const UpdatePayloadData p[1] = {{magicCases[i].bytes}};
        const UpdateVerificationReport r = VerifyContentUpdate(staticCaps, ring, m, Span<const UpdatePayloadData>(p, 1u));
        Check(!r.accepted && r.reason == VerifyRejectionReason::SpoofedExecutableExtension &&
                  r.detectedMagic == magicCases[i].expected && r.failingItemIndex == 0u,
              magicCases[i].label, static_cast<uint64_t>(r.detectedMagic));
    }

    // 5.4 Direct DetectExecutableMagic edge sweep
    {
        const uint8_t machBe32[4] = {0xfeu, 0xedu, 0xfau, 0xceu};
        const uint8_t machLe32[4] = {0xceu, 0xfau, 0xedu, 0xfeu};
        const uint8_t machFat[4] = {0xcau, 0xfeu, 0xbau, 0xbeu};
        const uint8_t dasb[4] = {'D', 'A', 'S', 'B'};
        Check(DetectExecutableMagic(Span<const uint8_t>()) == ExecutableMagicKind::None, "Empty span -> None");
        Check(DetectExecutableMagic(TextSpan("{\"clean\":123}")) == ExecutableMagicKind::None, "Clean JSON -> None");
        Check(DetectExecutableMagic(Span<const uint8_t>(machBe32, 4u)) == ExecutableMagicKind::MachOBinary, "Mach-O BE32 detected");
        Check(DetectExecutableMagic(Span<const uint8_t>(machLe32, 4u)) == ExecutableMagicKind::MachOBinary, "Mach-O LE32 detected");
        Check(DetectExecutableMagic(Span<const uint8_t>(machFat, 4u)) == ExecutableMagicKind::MachOBinary, "Mach-O FAT detected");
        Check(DetectExecutableMagic(Span<const uint8_t>(dasb, 4u)) == ExecutableMagicKind::NovaBytecode, "DASB magic detected");
        Check(DetectExecutableMagic(TextSpan("[export] fn")) == ExecutableMagicKind::DaScriptSource, "[export] token detected");
        Check(DetectExecutableMagic(TextSpan("var f = function(x){return x;}")) == ExecutableMagicKind::DaScriptSource, "function( token detected");
    }

    // 5.5 Exhaustive 256-combination Release Checklist Gate truth table
    {
        const uint32_t hardMask = kBlockTechnicalFailed | kBlockMissingLicense | kBlockMockSdkPresent | kBlockDevToolLeaked;
        for (uint32_t mask = 0u; mask < 256u; ++mask) {
            TargetReleaseRecord rec{};
            rec.target = PlatformTarget::Web;
            rec.profile = FeatureProfileId::Release2DWebStatic;
            rec.targetName = "web";
            rec.technicalStatus = (mask & kBlockTechnicalFailed) ? TechnicalEvidenceStatus::Failed : TechnicalEvidenceStatus::Verified;
            rec.physicalDeviceStatus = (mask & kBlockMissingDeviceEvidence) ? TechnicalEvidenceStatus::BlockedMissingEnv : TechnicalEvidenceStatus::Verified;
            rec.licensesComplete = (mask & kBlockMissingLicense) == 0u;
            rec.signingComplete = (mask & kBlockMissingSigning) == 0u;
            rec.channelReviewStatus = (mask & kBlockChannelNotApproved) ? ChannelReviewStatus::PendingManualReview : ChannelReviewStatus::Approved;
            rec.hasMockSdk = (mask & kBlockMockSdkPresent) != 0u;
            rec.devToolsStripped = (mask & kBlockDevToolLeaked) == 0u;
            rec.reproducibleBuildVerified = (mask & kBlockReproducibilityUnverified) == 0u;

            const ReleaseGateResult res = EvaluateReleaseGate(rec);
            const ReleaseVerdict expectedVerdict =
                (mask == 0u) ? ReleaseVerdict::Approved
                             : (((mask & hardMask) != 0u) ? ReleaseVerdict::Blocked : ReleaseVerdict::Uncertified);
            Check(res.blockFlags == mask && res.verdict == expectedVerdict && res.canMarkApproved == (mask == 0u),
                  "ReleaseGate truth table exact", mask);
        }
    }
}

} // namespace

int main() {
    HeapAllocator allocator;
    const AllocatorContext allocCtx = MakeAllocatorContext(allocator);

    TestGroup1Ed25519AndCryptoNegatives(allocCtx);
    TestGroup2ManifestTamperNegatives(allocCtx);
    TestGroup3WrongKeyAndRevocationNegatives();
    TestGroup4DowngradeAndCompatibilityNegatives();
    TestGroup5StrippedClosureAndGateNegatives();

    const uint64_t leaks = allocator.ActiveCount() + allocator.ActiveBytes();
    const uint64_t totalAllocs = allocator.TotalAllocationCount();
    const uint64_t totalFrees = allocator.TotalDeallocationCount();
    Check(totalAllocs > 0u && totalAllocs == totalFrees && leaks == 0u,
          "Foundation HeapAllocator exercised with zero leaks", totalAllocs);

    printf("NOVA_HARDEN_EXPORT tag=%s groups=5 checks=%" PRIu64 " failures=%" PRIu64
           " allocs=%" PRIu64 "/%" PRIu64 " leaks=%" PRIu64 " canonical_sha256=%s fingerprint=%016" PRIx64 "\n",
           PackagingVersionTag(),
           g_state.checks,
           g_state.failures,
           totalAllocs,
           totalFrees,
           leaks,
           g_state.canonicalShaHex,
           g_state.fingerprint);
    return (g_state.failures == 0u && leaks == 0u) ? 0 : 1;
}
