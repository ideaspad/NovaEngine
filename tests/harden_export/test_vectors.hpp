#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "packaging.hpp"

namespace nova::harden_export {

// RFC 8032 Section 7.1 public keys (Vectors 1, 2, 3) and signature test vectors
// generated with tools/project_builder/nova_builder/crypto.py.

inline constexpr uint8_t kPub1[32] = {
    0xd7u, 0x5au, 0x98u, 0x01u, 0x82u, 0xb1u, 0x0au, 0xb7u, 0xd5u, 0x4bu, 0xfeu, 0xd3u, 0xc9u, 0x64u, 0x07u, 0x3au,
    0x0eu, 0xe1u, 0x72u, 0xf3u, 0xdau, 0xa6u, 0x23u, 0x25u, 0xafu, 0x02u, 0x1au, 0x68u, 0xf7u, 0x07u, 0x51u, 0x1au,
};

inline constexpr uint8_t kPub2[32] = {
    0x3du, 0x40u, 0x17u, 0xc3u, 0xe8u, 0x43u, 0x89u, 0x5au, 0x92u, 0xb7u, 0x0au, 0xa7u, 0x4du, 0x1bu, 0x7eu, 0xbcu,
    0x9cu, 0x98u, 0x2cu, 0xcfu, 0x2eu, 0xc4u, 0x96u, 0x8cu, 0xc0u, 0xcdu, 0x55u, 0xf1u, 0x2au, 0xf4u, 0x66u, 0x0cu,
};

inline constexpr uint8_t kPub3[32] = {
    0xfcu, 0x51u, 0xcdu, 0x8eu, 0x62u, 0x18u, 0xa1u, 0xa3u, 0x8du, 0xa4u, 0x7eu, 0xd0u, 0x02u, 0x30u, 0xf0u, 0x58u,
    0x08u, 0x16u, 0xedu, 0x13u, 0xbau, 0x33u, 0x03u, 0xacu, 0x5du, 0xebu, 0x91u, 0x15u, 0x48u, 0x90u, 0x80u, 0x25u,
};

inline constexpr uint8_t kShellDigest[32] = {
    0x5du, 0x81u, 0xf0u, 0x57u, 0x0cu, 0x46u, 0xd1u, 0xebu, 0x0cu, 0x6cu, 0xb3u, 0xf0u, 0x55u, 0xe9u, 0xebu, 0xb1u,
    0x6bu, 0x2eu, 0x2fu, 0x4fu, 0xe5u, 0x4bu, 0xabu, 0xddu, 0xedu, 0x16u, 0xd2u, 0xadu, 0x42u, 0xb0u, 0x37u, 0xa6u,
};

inline constexpr uint8_t kLogicDigestA[32] = {
    0xcau, 0x89u, 0x1cu, 0xa2u, 0x53u, 0x5bu, 0xc5u, 0xcbu, 0x3du, 0x79u, 0xcbu, 0xc6u, 0x0au, 0xf0u, 0xf5u, 0x0du,
    0xc9u, 0x98u, 0x65u, 0x46u, 0x5au, 0x95u, 0x14u, 0x56u, 0x93u, 0xd2u, 0xe9u, 0x34u, 0xd6u, 0x8fu, 0x14u, 0x80u,
};

inline constexpr uint8_t kLogicDigestB[32] = {
    0x9bu, 0xedu, 0xc6u, 0x48u, 0xc7u, 0xf5u, 0x71u, 0xbdu, 0x58u, 0x4au, 0xa3u, 0x79u, 0x1bu, 0x04u, 0xa5u, 0xe8u,
    0x9cu, 0x85u, 0x73u, 0xc1u, 0x67u, 0xfeu, 0x61u, 0x62u, 0x0au, 0x4eu, 0xadu, 0x88u, 0xfcu, 0x2au, 0x0eu, 0xa0u,
};

inline constexpr uint8_t kLogicDigestC[32] = {
    0x61u, 0x21u, 0x71u, 0x75u, 0xe6u, 0x8eu, 0x0cu, 0xe2u, 0x21u, 0x9bu, 0x5fu, 0x35u, 0xb0u, 0x75u, 0xe1u, 0xfbu,
    0xb1u, 0xbau, 0xdbu, 0x55u, 0xabu, 0xd4u, 0x69u, 0xdeu, 0x3du, 0xeeu, 0xd9u, 0x16u, 0x86u, 0xcau, 0x51u, 0xb8u,
};

inline constexpr uint8_t kDerivedDigest[32] = {
    0x51u, 0x46u, 0xf8u, 0x13u, 0x00u, 0x1bu, 0x95u, 0x7bu, 0x27u, 0xa9u, 0x30u, 0x75u, 0xebu, 0x82u, 0xbdu, 0x3eu,
    0x2au, 0x2eu, 0x99u, 0xd1u, 0x32u, 0x46u, 0x14u, 0x00u, 0x3au, 0xb1u, 0x3fu, 0x38u, 0xf1u, 0x1eu, 0x5cu, 0x32u,
};

inline constexpr uint8_t kSigRfcVec2[64] = {
    0x92u, 0xa0u, 0x09u, 0xa9u, 0xf0u, 0xd4u, 0xcau, 0xb8u, 0x72u, 0x0eu, 0x82u, 0x0bu, 0x5fu, 0x64u, 0x25u, 0x40u,
    0xa2u, 0xb2u, 0x7bu, 0x54u, 0x16u, 0x50u, 0x3fu, 0x8fu, 0xb3u, 0x76u, 0x22u, 0x23u, 0xebu, 0xdbu, 0x69u, 0xdau,
    0x08u, 0x5au, 0xc1u, 0xe4u, 0x3eu, 0x15u, 0x99u, 0x6eu, 0x45u, 0x8fu, 0x36u, 0x13u, 0xd0u, 0xf1u, 0x1du, 0x8cu,
    0x38u, 0x7bu, 0x2eu, 0xaeu, 0xb4u, 0x30u, 0x2au, 0xeeu, 0xb0u, 0x0du, 0x29u, 0x16u, 0x12u, 0xbbu, 0x0cu, 0x00u,
};

// Non-canonical S + L variant of RFC 8032 Vector 2 (malleability negative).
inline constexpr uint8_t kSigRfcVec2Malleable[64] = {
    0x92u, 0xa0u, 0x09u, 0xa9u, 0xf0u, 0xd4u, 0xcau, 0xb8u, 0x72u, 0x0eu, 0x82u, 0x0bu, 0x5fu, 0x64u, 0x25u, 0x40u,
    0xa2u, 0xb2u, 0x7bu, 0x54u, 0x16u, 0x50u, 0x3fu, 0x8fu, 0xb3u, 0x76u, 0x22u, 0x23u, 0xebu, 0xdbu, 0x69u, 0xdau,
    0xf5u, 0x2du, 0xb7u, 0x41u, 0x59u, 0x78u, 0xabu, 0xc6u, 0x1bu, 0x2cu, 0x2eu, 0xb6u, 0xaeu, 0xebu, 0xfcu, 0xa0u,
    0x38u, 0x7bu, 0x2eu, 0xaeu, 0xb4u, 0x30u, 0x2au, 0xeeu, 0xb0u, 0x0du, 0x29u, 0x16u, 0x12u, 0xbbu, 0x0cu, 0x10u,
};

inline constexpr uint8_t kSigRfcVec3[64] = {
    0x62u, 0x91u, 0xd6u, 0x57u, 0xdeu, 0xecu, 0x24u, 0x02u, 0x48u, 0x27u, 0xe6u, 0x9cu, 0x3au, 0xbeu, 0x01u, 0xa3u,
    0x0cu, 0xe5u, 0x48u, 0xa2u, 0x84u, 0x74u, 0x3au, 0x44u, 0x5eu, 0x36u, 0x80u, 0xd7u, 0xdbu, 0x5au, 0xc3u, 0xacu,
    0x18u, 0xffu, 0x9bu, 0x53u, 0x8du, 0x16u, 0xf2u, 0x90u, 0xaeu, 0x67u, 0xf7u, 0x60u, 0x98u, 0x4du, 0xc6u, 0x59u,
    0x4au, 0x7cu, 0x15u, 0xe9u, 0x71u, 0x6eu, 0xd2u, 0x8du, 0xc0u, 0x27u, 0xbeu, 0xceu, 0xeau, 0x1eu, 0xc4u, 0x0au,
};

inline constexpr uint8_t kSigMsg200[64] = {
    0x87u, 0x6eu, 0x28u, 0x2fu, 0xe0u, 0x5bu, 0xf1u, 0xf6u, 0x82u, 0xf0u, 0xf7u, 0xa2u, 0xdcu, 0x22u, 0x68u, 0xc3u,
    0x15u, 0x16u, 0x89u, 0xe8u, 0x2bu, 0x56u, 0xbfu, 0xf8u, 0x3du, 0xd2u, 0x5cu, 0x16u, 0x85u, 0x02u, 0x3au, 0x19u,
    0x66u, 0x7eu, 0x96u, 0x0fu, 0x88u, 0x0eu, 0x1eu, 0x36u, 0x7au, 0xb5u, 0xccu, 0x75u, 0xd1u, 0x4bu, 0x57u, 0x95u,
    0x1au, 0xf0u, 0xf4u, 0x40u, 0x89u, 0x5eu, 0x4fu, 0xa8u, 0xa1u, 0x89u, 0x67u, 0x96u, 0x86u, 0xebu, 0x76u, 0x0fu,
};

// ============================================================================
// Round 11 Hardened Cryptographic & Corrupt Manifest Test Vectors
// ============================================================================

// All 8 Edwards25519 small-order torsion points (cofactor 8 subgroup: orders 1, 2, 4, 4, 8, 8, 8, 8).
// Each MUST be rejected by Ed25519Verify / Ed25519VerifyFed (IsSmallOrderPoint guard).
inline constexpr uint8_t kEd25519TorsionPoints[8][32] = {
    // Order 1: identity (0, 1)
    {0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
     0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u},
    // Order 2: (0, p - 1)
    {0xecu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu,
     0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0x7fu},
    // Order 4: (+sqrt(-1), 0)
    {0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
     0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u},
    // Order 4: (-sqrt(-1), 0)
    {0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
     0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x80u},
    // Order 8 (4 points)
    {0xc7u, 0x17u, 0x6au, 0x70u, 0x3du, 0x4du, 0xd8u, 0x4fu, 0xbau, 0x3cu, 0x0bu, 0x76u, 0x0du, 0x10u, 0x67u, 0x0fu,
     0x2au, 0x20u, 0x53u, 0xfau, 0x2cu, 0x39u, 0xccu, 0xc6u, 0x4eu, 0xc7u, 0xfdu, 0x77u, 0x92u, 0xacu, 0x03u, 0x7au},
    {0xc7u, 0x17u, 0x6au, 0x70u, 0x3du, 0x4du, 0xd8u, 0x4fu, 0xbau, 0x3cu, 0x0bu, 0x76u, 0x0du, 0x10u, 0x67u, 0x0fu,
     0x2au, 0x20u, 0x53u, 0xfau, 0x2cu, 0x39u, 0xccu, 0xc6u, 0x4eu, 0xc7u, 0xfdu, 0x77u, 0x92u, 0xacu, 0x03u, 0xfau},
    {0x26u, 0xe8u, 0x95u, 0x8fu, 0xc2u, 0xb2u, 0x27u, 0xb0u, 0x45u, 0xc3u, 0xf4u, 0x89u, 0xf2u, 0xefu, 0x98u, 0xf0u,
     0xd5u, 0xdfu, 0xacu, 0x05u, 0xd3u, 0xc6u, 0x33u, 0x39u, 0xb1u, 0x38u, 0x02u, 0x88u, 0x6du, 0x53u, 0xfcu, 0x05u},
    {0x26u, 0xe8u, 0x95u, 0x8fu, 0xc2u, 0xb2u, 0x27u, 0xb0u, 0x45u, 0xc3u, 0xf4u, 0x89u, 0xf2u, 0xefu, 0x98u, 0xf0u,
     0xd5u, 0xdfu, 0xacu, 0x05u, 0xd3u, 0xc6u, 0x33u, 0x39u, 0xb1u, 0x38u, 0x02u, 0x88u, 0x6du, 0x53u, 0xfcu, 0x85u},
};

// Non-canonical Ed25519 point encodings (y >= p and x == 0 with sign bit == 1).
inline constexpr uint8_t kEd25519NonCanonicalPoints[5][32] = {
    // y == p = 2^255 - 19
    {0xedu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu,
     0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0x7fu},
    // y == p + 1
    {0xeeu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu,
     0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0x7fu},
    // y == 2^255 - 1 (all 0xff with sign=0)
    {0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu,
     0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0x7fu},
    // x == 0, y == 1 with forbidden sign bit 1
    {0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
     0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x80u},
    // x == 0, y == p - 1 with forbidden sign bit 1
    {0xecu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu,
     0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu},
};

// Classic small-order forgery signature: R = identity (0, 1), S = 0.
// Without small-order rejection, [0]B == R + [k]A holds trivially for torsion A.
inline constexpr uint8_t kSigTorsionForgery[64] = {
    0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
};

struct Sha256TestVector {
    const char* name;
    const char* input;
    size_t length;
    const char* expectedHex;
};

// FIPS 180-4 & SHA-256 block-padding boundary vectors (0, 3, 55, 56, 64, 112 bytes).
inline constexpr Sha256TestVector kSha256FipsVectors[6] = {
    {"empty_0B", "", 0u, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
    {"fips_abc_3B", "abc", 3u, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
    {"pad_max_single_55B", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", 55u,
     "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318"},
    {"fips_two_block_56B", "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56u,
     "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
    {"exact_block_64B", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", 64u,
     "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"},
    {"fips_multi_112B",
     "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
     "ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu",
     112u, "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1"},
};

struct CorruptMagicVector {
    const char* name;
    uint8_t bytes[16];
    size_t length;
    nova::pkg::ExecutableMagicKind expected;
};

// Hostile / spoofed executable payload magic vectors (ELF, PE, WASM, Mach-O 32/64/FAT, shebang, NVBC, DASB, script).
inline constexpr CorruptMagicVector kCorruptMagicVectors[12] = {
    {"elf_binary", {0x7fu, 'E', 'L', 'F', 0x02u, 0x01u, 0x01u, 0x00u}, 8u, nova::pkg::ExecutableMagicKind::ElfBinary},
    {"pe_mz_header", {'M', 'Z', 0x90u, 0x00u, 0x03u, 0x00u}, 6u, nova::pkg::ExecutableMagicKind::PeExecutable},
    {"wasm_module", {0x00u, 'a', 's', 'm', 0x01u, 0x00u, 0x00u, 0x00u}, 8u, nova::pkg::ExecutableMagicKind::WasmModule},
    {"macho_be32", {0xfeu, 0xedu, 0xfau, 0xceu, 0x00u, 0x00u}, 6u, nova::pkg::ExecutableMagicKind::MachOBinary},
    {"macho_le32", {0xceu, 0xfau, 0xedu, 0xfeu, 0x00u, 0x00u}, 6u, nova::pkg::ExecutableMagicKind::MachOBinary},
    {"macho_be64", {0xfeu, 0xedu, 0xfau, 0xcfu, 0x00u, 0x00u}, 6u, nova::pkg::ExecutableMagicKind::MachOBinary},
    {"macho_le64", {0xcfu, 0xfau, 0xedu, 0xfeu, 0x00u, 0x00u}, 6u, nova::pkg::ExecutableMagicKind::MachOBinary},
    {"macho_fat", {0xcau, 0xfeu, 0xbau, 0xbeu, 0x00u, 0x00u}, 6u, nova::pkg::ExecutableMagicKind::MachOBinary},
    {"shebang_sh", {'#', '!', '/', 'b', 'i', 'n', '/', 's', 'h', '\n'}, 10u, nova::pkg::ExecutableMagicKind::ScriptShebang},
    {"nvbc_bytecode", {'N', 'V', 'B', 'C', 0x01u, 0x00u, 0x00u, 0x00u}, 8u, nova::pkg::ExecutableMagicKind::NovaBytecode},
    {"dasb_bytecode", {'D', 'A', 'S', 'B', 0x01u, 0x00u, 0x00u, 0x00u}, 8u, nova::pkg::ExecutableMagicKind::NovaBytecode},
    {"js_eval_spoof", {'{', '}', ';', 'e', 'v', 'a', 'l', '(', 'x', ')'}, 10u, nova::pkg::ExecutableMagicKind::DaScriptSource},
};

static_assert(sizeof(kEd25519TorsionPoints) == 8u * 32u, "Exactly 8 Edwards25519 torsion points");
static_assert(sizeof(kEd25519NonCanonicalPoints) == 5u * 32u, "Exactly 5 non-canonical point vectors");
static_assert(sizeof(kSigTorsionForgery) == 64u, "Torsion forgery signature must be 64 bytes");

namespace detail {

inline void FailVectorCheck(const char* label) noexcept {
    fprintf(stderr, "FAIL [test_vectors]: %s\n", label);
    exit(1);
}

inline void RequireVector(bool cond, const char* label) noexcept {
    if (!cond) {
        FailVectorCheck(label);
    }
}

struct ChunkedFeedCtx {
    const uint8_t* data = nullptr;
    size_t size = 0u;
    size_t chunk = 1u;
    bool failMidway = false;
};

inline bool ChunkedFeedFn(void* userCtx, nova::pkg::ByteSinkFn sink, void* sinkCtx) noexcept {
    const auto* ctx = static_cast<const ChunkedFeedCtx*>(userCtx);
    if (ctx == nullptr || sink == nullptr) {
        return false;
    }
    if (ctx->failMidway) {
        return false;
    }
    size_t off = 0u;
    while (off < ctx->size) {
        const size_t take = (ctx->size - off) < ctx->chunk ? (ctx->size - off) : ctx->chunk;
        if (!sink(sinkCtx, ctx->data + off, take)) {
            return false;
        }
        off += take;
    }
    return true;
}

// Executes zero-alloc runtime self-checks on all Round 11 Ed25519 torsion, FIPS 180-4 SHA-256,
// and corrupt manifest/magic vectors under every harden_export build profile (WASM Release/UBSan/ASan).
// Silent on pass (preserving NOVA_HARDEN_EXPORT stdout contract); aborts with stderr diagnostic on failure.
inline uint32_t RunHardenedVectorSelfChecks() noexcept {
    using namespace nova::pkg;
    uint32_t executed = 0u;

    const uint8_t msg2[1] = {0x72u};
    const uint8_t msg3[2] = {0xafu, 0x82u};
    Signature64 forgerySig{};
    memcpy(forgerySig.bytes, kSigTorsionForgery, 64u);
    Signature64 vec2Sig{};
    memcpy(vec2Sig.bytes, kSigRfcVec2, 64u);
    Signature64 vec3Sig{};
    memcpy(vec3Sig.bytes, kSigRfcVec3, 64u);
    PublicKey32 pub1{};
    memcpy(pub1.bytes, kPub1, 32u);
    PublicKey32 pub2{};
    memcpy(pub2.bytes, kPub2, 32u);
    PublicKey32 pub3{};
    memcpy(pub3.bytes, kPub3, 32u);

    // 1. All 8 Edwards25519 torsion public keys MUST be rejected against both torsion forgery (R=id, S=0)
    //    and valid signatures via both Ed25519Verify and Ed25519VerifyFed.
    for (size_t i = 0u; i < 8u; ++i) {
        PublicKey32 torsionPk{};
        memcpy(torsionPk.bytes, kEd25519TorsionPoints[i], 32u);
        RequireVector(!Ed25519Verify(torsionPk, Span<const uint8_t>(msg2, 1u), forgerySig),
                      "Ed25519 torsion pubkey rejected for (R=id, S=0) forgery");
        ++executed;
        RequireVector(!Ed25519Verify(torsionPk, Span<const uint8_t>(), forgerySig),
                      "Ed25519 torsion pubkey rejected on empty msg forgery");
        ++executed;
        RequireVector(!Ed25519Verify(torsionPk, Span<const uint8_t>(msg2, 1u), vec2Sig),
                      "Ed25519 torsion pubkey rejected against vec2 sig");
        ++executed;
        ChunkedFeedCtx fctx{msg2, 1u, 1u, false};
        RequireVector(!Ed25519VerifyFed(torsionPk, forgerySig, &ChunkedFeedFn, &fctx),
                      "Ed25519VerifyFed rejects torsion pubkey forgery");
        ++executed;
    }

    // 2. All 5 non-canonical encodings (y >= p and x == 0 with sign == 1) rejected as pubkey AND as R.
    for (size_t i = 0u; i < 5u; ++i) {
        PublicKey32 badPk{};
        memcpy(badPk.bytes, kEd25519NonCanonicalPoints[i], 32u);
        RequireVector(!Ed25519Verify(badPk, Span<const uint8_t>(msg2, 1u), vec2Sig),
                      "Ed25519 non-canonical pubkey rejected");
        ++executed;
        Signature64 badRSig = vec2Sig;
        memcpy(badRSig.bytes, kEd25519NonCanonicalPoints[i], 32u);
        RequireVector(!Ed25519Verify(pub2, Span<const uint8_t>(msg2, 1u), badRSig),
                      "Ed25519 non-canonical R in signature rejected");
        ++executed;
    }

    // 3. Ed25519VerifyFed null/failing feeder rejection + positive streaming parity on RFC vec2 & vec3.
    {
        RequireVector(!Ed25519VerifyFed(pub2, vec2Sig, nullptr, nullptr), "Ed25519VerifyFed rejects null feeder");
        ++executed;
        ChunkedFeedCtx failCtx{msg2, 1u, 1u, true};
        RequireVector(!Ed25519VerifyFed(pub2, vec2Sig, &ChunkedFeedFn, &failCtx),
                      "Ed25519VerifyFed rejects failing feeder callback");
        ++executed;
        ChunkedFeedCtx okCtx2{msg2, 1u, 1u, false};
        RequireVector(Ed25519VerifyFed(pub2, vec2Sig, &ChunkedFeedFn, &okCtx2),
                      "Ed25519VerifyFed accepts streamed RFC vec2");
        ++executed;
        ChunkedFeedCtx okCtx3{msg3, 2u, 1u, false};
        RequireVector(Ed25519VerifyFed(pub3, vec3Sig, &ChunkedFeedFn, &okCtx3),
                      "Ed25519VerifyFed accepts byte-by-byte streamed RFC vec3");
        ++executed;
    }

    // 4. All 6 FIPS 180-4 SHA-256 vectors: one-shot + chunked (1B & 13B) + Reset() reuse + nullptr no-op.
    {
        Sha256Hasher reusable;
        for (size_t i = 0u; i < 6u; ++i) {
            const Sha256TestVector& tv = kSha256FipsVectors[i];
            const auto* bytes = reinterpret_cast<const uint8_t*>(tv.input);
            const Digest32 oneShot = ComputeSha256(Span<const uint8_t>(bytes, tv.length));
            char hexBuf[65]{};
            FormatDigestHex(oneShot, hexBuf);
            RequireVector(strcmp(hexBuf, tv.expectedHex) == 0, "SHA-256 FIPS one-shot exact");
            ++executed;

            reusable.Reset();
            reusable.Update(nullptr, 0u);
            for (size_t off = 0u; off < tv.length; ++off) {
                reusable.Update(bytes + off, 1u);
            }
            const Digest32 by1 = reusable.Finalize();
            RequireVector(by1.Equals(oneShot), "SHA-256 1-byte streaming matches one-shot");
            ++executed;

            size_t off = 0u;
            while (off < tv.length) {
                const size_t take = (tv.length - off) < 13u ? (tv.length - off) : 13u;
                reusable.Update(bytes + off, take);
                off += take;
            }
            const Digest32 by13 = reusable.Finalize();
            RequireVector(by13.Equals(oneShot), "SHA-256 13-byte streaming after auto-Reset matches one-shot");
            ++executed;
        }
    }

    // 5. Corrupt manifest & torsion keyring vectors.
    {
        ReleaseKeyRing ring;
        ring.Reset();
        // Register torsion key (non-zero, e.g., order-1 identity) and prove VerifyDetached STILL rejects forgery!
        PublicKey32 torsionId{};
        memcpy(torsionId.bytes, kEd25519TorsionPoints[0], 32u);
        RequireVector(ring.RegisterKey(10u, torsionId) == ErrorCode::Ok, "KeyRing stores non-zero key for audit");
        RequireVector(ring.VerifyDetached(10u, Span<const uint8_t>(msg2, 1u), forgerySig) ==
                          KeyVerifyStatus::InvalidSignature,
                      "ReleaseKeyRing rejects torsion forgery via VerifyDetached");
        ++executed;
        RequireVector(ring.RegisterKey(1u, pub1) == ErrorCode::Ok, "KeyRing registers pub1");

        ShellCapabilities caps{};
        caps.gameId = "com.novaengine.packaging";
        caps.channel = "web-prod";
        caps.platform = PlatformTarget::Web;
        caps.abi = "wasm32";
        caps.engineAbiVersion = 1u;
        caps.runtimeVersion = 2u;
        caps.featureProfile = FeatureProfileId::Release2DWebStatic;
        caps.allowedRepresentationsMask = DefaultAllowedRepresentations(caps.featureProfile, caps.platform);
        caps.minSecurityVersion = 5u;

        // Corrupt manifests: zero items, overflow items, undersized canonicalization buffer, retired platforms.
        UpdateManifest corrupt{};
        corrupt.gameId = caps.gameId;
        corrupt.channel = caps.channel;
        corrupt.platform = PlatformTarget::Web;
        corrupt.abi = caps.abi;
        corrupt.keyId = 1u;
        corrupt.itemCount = 0u;
        const UpdateVerificationReport rZero = VerifyContentUpdate(caps, ring, corrupt, Span<const UpdatePayloadData>());
        RequireVector(!rZero.accepted && rZero.reason == VerifyRejectionReason::EmptyPayloadList,
                      "Corrupt manifest itemCount==0 rejected");
        ++executed;

        corrupt.itemCount = kMaxManifestItems + 1u;
        size_t written = 99u;
        uint8_t canonBuf[64]{};
        RequireVector(!CanonicalizeManifestForSigning(corrupt, canonBuf, sizeof(canonBuf), written),
                      "Corrupt manifest itemCount>kMaxManifestItems fails canonicalization");
        ++executed;

        corrupt.itemCount = 1u;
        corrupt.items[0].path = "data/corrupt.json";
        corrupt.items[0].sizeBytes = 2u;
        RequireVector(!CanonicalizeManifestForSigning(corrupt, canonBuf, 8u, written),
                      "CanonicalizeManifestForSigning rejects undersized 8-byte buffer");
        ++executed;

        const PlatformTarget badPlatforms[5] = {
            PlatformTarget::Windows, PlatformTarget::OHOS, PlatformTarget::MinigameWx,
            PlatformTarget::MinigameTt, static_cast<PlatformTarget>(2u),
        };
        const uint8_t dummyPayload[2] = {'{', '}'};
        const UpdatePayloadData pdata[1] = {{Span<const uint8_t>(dummyPayload, 2u)}};
        for (size_t i = 0u; i < 5u; ++i) {
            UpdateManifest mp = corrupt;
            mp.platform = badPlatforms[i];
            const UpdateVerificationReport rp = VerifyContentUpdate(caps, ring, mp, Span<const UpdatePayloadData>(pdata, 1u));
            RequireVector(!rp.accepted && rp.reason == VerifyRejectionReason::UnsupportedPlatform,
                          "Corrupt/retired/unknown manifest platform rejected with UnsupportedPlatform");
            ++executed;
        }
    }

    // 6. All 12 corrupt/spoofed executable magic vectors.
    for (size_t i = 0u; i < 12u; ++i) {
        const CorruptMagicVector& mv = kCorruptMagicVectors[i];
        RequireVector(DetectExecutableMagic(Span<const uint8_t>(mv.bytes, mv.length)) == mv.expected,
                      "DetectExecutableMagic classifies spoofed executable magic vector accurately");
        ++executed;
    }

    return executed;
}

inline const uint32_t kHardenedVectorSelfCheckCount = RunHardenedVectorSelfChecks();

} // namespace detail

} // namespace nova::harden_export
