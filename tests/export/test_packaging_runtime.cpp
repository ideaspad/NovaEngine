#include <stdio.h>
#include <string.h>

#include "memory/allocator.hpp"
#include "packaging.hpp"

namespace {

using namespace nova;
using namespace nova::pkg;
using namespace nova::ext;

int g_checks = 0;
int g_failures = 0;

void Check(bool cond, const char* label) noexcept {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        fprintf(stderr, "FAIL: %s\n", label);
    }
}

inline constexpr uint8_t kPub1[32] = {
    0xd7u, 0x5au, 0x98u, 0x01u, 0x82u, 0xb1u, 0x0au, 0xb7u, 0xd5u, 0x4bu, 0xfeu, 0xd3u, 0xc9u, 0x64u, 0x07u, 0x3au,
    0x0eu, 0xe1u, 0x72u, 0xf3u, 0xdau, 0xa6u, 0x23u, 0x25u, 0xafu, 0x02u, 0x1au, 0x68u, 0xf7u, 0x07u, 0x51u, 0x1au,
};
inline constexpr uint8_t kPub2[32] = {
    0x3du, 0x40u, 0x17u, 0xc3u, 0xe8u, 0x43u, 0x89u, 0x5au, 0x92u, 0xb7u, 0x0au, 0xa7u, 0x4du, 0x1bu, 0x7eu, 0xbcu,
    0x9cu, 0x98u, 0x2cu, 0xcfu, 0x2eu, 0xc4u, 0x96u, 0x8cu, 0xc0u, 0xcdu, 0x55u, 0xf1u, 0x2au, 0xf4u, 0x66u, 0x0cu,
};
inline constexpr uint8_t kShellDigest[32] = {
    0x9fu, 0x01u, 0xecu, 0xa5u, 0x06u, 0x62u, 0x01u, 0xe8u, 0xf4u, 0xa6u, 0x3eu, 0x34u, 0xd4u, 0xacu, 0x59u, 0x6cu,
    0xe8u, 0x27u, 0x12u, 0xeeu, 0x13u, 0x27u, 0x0cu, 0xc7u, 0x2fu, 0x53u, 0x2au, 0x08u, 0x7eu, 0x89u, 0x6bu, 0xaau,
};
inline constexpr uint8_t kLogicDigestA[32] = {
    0x1eu, 0x1cu, 0xd4u, 0x9eu, 0x1bu, 0xc2u, 0x9fu, 0xc2u, 0xb1u, 0x12u, 0xedu, 0x60u, 0x1bu, 0x8au, 0x7cu, 0xc0u,
    0x70u, 0x12u, 0xc5u, 0xf5u, 0xf4u, 0x4bu, 0xc4u, 0xcau, 0x2eu, 0x9eu, 0x94u, 0x23u, 0xe0u, 0x34u, 0x09u, 0x99u,
};
inline constexpr uint8_t kLogicDigestB[32] = {
    0x83u, 0xe6u, 0x98u, 0x65u, 0x24u, 0x96u, 0xbdu, 0x1cu, 0x9du, 0x03u, 0x4eu, 0x7du, 0x1cu, 0x9eu, 0x67u, 0x30u,
    0xf7u, 0x20u, 0x05u, 0xdau, 0xefu, 0x3eu, 0xacu, 0x7cu, 0xdeu, 0xbcu, 0xc3u, 0x3du, 0x92u, 0xc0u, 0x37u, 0xbfu,
};
inline constexpr uint8_t kDerivedDigest[32] = {
    0x15u, 0xadu, 0xe4u, 0xd1u, 0xe9u, 0x56u, 0xf5u, 0x94u, 0x27u, 0x90u, 0x3cu, 0x92u, 0xeau, 0x43u, 0xa5u, 0xacu,
    0x2cu, 0x9fu, 0x2fu, 0xd8u, 0x69u, 0xdbu, 0xd4u, 0x8du, 0x2bu, 0x25u, 0xfbu, 0xb5u, 0x07u, 0x0cu, 0x25u, 0x10u,
};
inline constexpr uint8_t kSigValidData[64] = {
    0x8cu, 0x51u, 0x9au, 0xdeu, 0x34u, 0xb1u, 0xe3u, 0x97u, 0x05u, 0xe6u, 0x64u, 0x8cu, 0xc4u, 0x86u, 0xb1u, 0xfcu,
    0x79u, 0xecu, 0x16u, 0xbdu, 0xc2u, 0xb3u, 0x5du, 0x76u, 0xeau, 0xe4u, 0xdfu, 0x7du, 0xb2u, 0x75u, 0x36u, 0x42u,
    0xbcu, 0x6au, 0x96u, 0xafu, 0xacu, 0xa6u, 0x7bu, 0xd1u, 0x75u, 0x74u, 0xa9u, 0x0au, 0x45u, 0xe0u, 0x5bu, 0xdcu,
    0xc3u, 0xa2u, 0x14u, 0xe6u, 0x57u, 0xdfu, 0xc9u, 0xceu, 0x7au, 0xc5u, 0xc4u, 0x81u, 0x4bu, 0x4au, 0x7fu, 0x07u,
};
inline constexpr uint8_t kSigValidLogicSource[64] = {
    0x7fu, 0xe8u, 0xefu, 0x17u, 0x4du, 0x94u, 0x14u, 0x35u, 0x5cu, 0xa5u, 0x11u, 0x8du, 0x53u, 0xf3u, 0x79u, 0xb1u,
    0x16u, 0xcdu, 0x74u, 0xdeu, 0xfcu, 0x70u, 0x84u, 0xb1u, 0x1eu, 0x7bu, 0xfdu, 0xf8u, 0xdbu, 0xe1u, 0x0du, 0x18u,
    0x72u, 0x9bu, 0x04u, 0xdbu, 0xf1u, 0xc2u, 0x21u, 0xdbu, 0xffu, 0x82u, 0x75u, 0x97u, 0x80u, 0xa9u, 0xd6u, 0x7bu,
    0xffu, 0xe5u, 0x45u, 0x5bu, 0x14u, 0x0au, 0xb3u, 0x65u, 0x85u, 0x4bu, 0xa2u, 0x66u, 0xa5u, 0x1cu, 0x2eu, 0x05u,
};
inline constexpr uint8_t kSigSpoofedElf[64] = {
    0x03u, 0xd7u, 0x85u, 0xd3u, 0x3cu, 0x40u, 0x1cu, 0x1fu, 0x3fu, 0x20u, 0x7du, 0xfeu, 0x5bu, 0xe6u, 0x76u, 0x13u,
    0x35u, 0x09u, 0x04u, 0xa9u, 0xe4u, 0x6cu, 0x7eu, 0xfcu, 0x96u, 0x5bu, 0x7fu, 0x3du, 0x66u, 0x74u, 0x7cu, 0xafu,
    0x42u, 0xacu, 0x20u, 0xb3u, 0x2bu, 0x3cu, 0x36u, 0x48u, 0xa0u, 0xd4u, 0xe0u, 0x65u, 0x75u, 0x4eu, 0x5cu, 0x05u,
    0x44u, 0xb7u, 0x95u, 0x67u, 0xfau, 0x6cu, 0x4cu, 0x51u, 0x3cu, 0x67u, 0x36u, 0x36u, 0xdbu, 0x7eu, 0x95u, 0x08u,
};
inline constexpr uint8_t kSigSpoofedScript[64] = {
    0x10u, 0xbbu, 0x49u, 0x24u, 0x1bu, 0x01u, 0x36u, 0xebu, 0x52u, 0xd6u, 0x5eu, 0xb7u, 0x07u, 0xc9u, 0x76u, 0xfdu,
    0x39u, 0x6bu, 0xffu, 0xf6u, 0x09u, 0xe4u, 0x82u, 0xf7u, 0x83u, 0x6fu, 0x0au, 0x9bu, 0x52u, 0x44u, 0x68u, 0xa2u,
    0x5au, 0x9du, 0x6au, 0x07u, 0x58u, 0x22u, 0xdeu, 0x95u, 0x5eu, 0x73u, 0x22u, 0x08u, 0x82u, 0xe4u, 0x1cu, 0x4fu,
    0x2du, 0x65u, 0xa4u, 0xeeu, 0xb2u, 0xa9u, 0xccu, 0x02u, 0x2cu, 0xe6u, 0x5fu, 0xa8u, 0xc3u, 0xc0u, 0x37u, 0x0du,
};
inline constexpr uint8_t kSigDowngrade[64] = {
    0x63u, 0x3au, 0xd6u, 0x57u, 0xf8u, 0x6fu, 0xc9u, 0x9eu, 0x8du, 0xe4u, 0x89u, 0x35u, 0x4fu, 0xe4u, 0x84u, 0x62u,
    0xf8u, 0xfbu, 0x76u, 0xfeu, 0xa8u, 0xaeu, 0x9fu, 0xe5u, 0xe6u, 0x45u, 0x9bu, 0x76u, 0xd8u, 0x54u, 0xfcu, 0xb0u,
    0x42u, 0x6eu, 0x40u, 0xf1u, 0x1fu, 0x72u, 0xdeu, 0x89u, 0xfau, 0x90u, 0x13u, 0x9eu, 0xffu, 0x3fu, 0x5fu, 0x83u,
    0x0au, 0x60u, 0xdau, 0x6au, 0xe7u, 0x89u, 0x43u, 0x3eu, 0x7bu, 0xc4u, 0xb4u, 0x4fu, 0xf6u, 0x71u, 0x43u, 0x02u,
};
inline constexpr uint8_t kSigWrongChannel[64] = {
    0x89u, 0x37u, 0xa6u, 0xf6u, 0x1cu, 0xbbu, 0x37u, 0x7eu, 0x99u, 0x6bu, 0x27u, 0xceu, 0x0eu, 0x6du, 0x4cu, 0x15u,
    0xe4u, 0x83u, 0x12u, 0xc4u, 0xe5u, 0x3du, 0x30u, 0x1eu, 0xc0u, 0xc4u, 0xf3u, 0x2fu, 0x0bu, 0xd7u, 0x80u, 0x34u,
    0xc8u, 0x94u, 0x1eu, 0xf7u, 0xadu, 0x5bu, 0xfcu, 0x4cu, 0x41u, 0x94u, 0x73u, 0xf7u, 0x03u, 0x09u, 0x2du, 0x2bu,
    0x2eu, 0xc7u, 0x9fu, 0xb7u, 0x3fu, 0x76u, 0x11u, 0xeau, 0xafu, 0x3au, 0xf6u, 0xedu, 0x8au, 0xd0u, 0xb7u, 0x0fu,
};
inline constexpr uint8_t kSigWrongAbi[64] = {
    0xd2u, 0xf7u, 0xbeu, 0xe4u, 0xc0u, 0x46u, 0x38u, 0x42u, 0xabu, 0xd9u, 0xe4u, 0x9bu, 0x19u, 0xfbu, 0x01u, 0xc1u,
    0xc5u, 0x46u, 0x77u, 0xe2u, 0x3fu, 0x55u, 0x51u, 0xe5u, 0x6cu, 0x83u, 0xf4u, 0x58u, 0x1bu, 0xb2u, 0x22u, 0xc9u,
    0x48u, 0xdfu, 0x9du, 0x8bu, 0xd5u, 0x0cu, 0x44u, 0xc2u, 0x5cu, 0x6bu, 0x6au, 0x6cu, 0x46u, 0xbdu, 0xc3u, 0x75u,
    0x7eu, 0xdcu, 0x41u, 0xc0u, 0xc4u, 0x63u, 0x74u, 0x9au, 0xcau, 0x28u, 0x9fu, 0xe7u, 0x2eu, 0x52u, 0x09u, 0x03u,
};
inline constexpr uint8_t kSigRel02ContentB[64] = {
    0x01u, 0x68u, 0x45u, 0xe9u, 0x84u, 0xfau, 0x6fu, 0x7cu, 0xb8u, 0x01u, 0x1cu, 0x93u, 0x45u, 0x1fu, 0x1au, 0x11u,
    0x61u, 0x38u, 0x32u, 0x97u, 0x1eu, 0xdeu, 0xe6u, 0x36u, 0xffu, 0x27u, 0x69u, 0x1eu, 0x76u, 0xd2u, 0x5au, 0xfeu,
    0x77u, 0x77u, 0xa8u, 0xf3u, 0xfcu, 0x0fu, 0xadu, 0x12u, 0x93u, 0x13u, 0xbfu, 0xb4u, 0x9cu, 0xc1u, 0xadu, 0x16u,
    0xa8u, 0x49u, 0xdbu, 0xdau, 0xfbu, 0x19u, 0xd1u, 0x0au, 0xcbu, 0xc2u, 0x00u, 0xe6u, 0x5eu, 0xa6u, 0x36u, 0x02u,
};

Digest32 MakeDigest(const uint8_t src[32]) noexcept {
    Digest32 d{};
    memcpy(d.bytes, src, 32);
    return d;
}

PublicKey32 MakePubKey(const uint8_t src[32]) noexcept {
    PublicKey32 k{};
    memcpy(k.bytes, src, 32);
    return k;
}

Signature64 MakeSig(const uint8_t src[64]) noexcept {
    Signature64 s{};
    memcpy(s.bytes, src, 64);
    return s;
}

ShellCapabilities MakeDefaultCaps(FeatureProfileId profile, bool allowRemoteLogic) noexcept {
    ShellCapabilities c{};
    c.gameId = "com.novaengine.packaging";
    c.channel = "web-prod";
    c.platform = PlatformTarget::Web;
    c.abi = "wasm32";
    c.engineAbiVersion = 1;
    c.runtimeVersion = 2;
    c.featureProfile = profile;
    c.allowedRepresentationsMask = DefaultAllowedRepresentations(profile, PlatformTarget::Web);
    c.allowRemoteLogicUpdate = allowRemoteLogic;
    c.minSecurityVersion = 1;
    c.schemaHash = UINT64_C(0x1122334455667788);
    c.featureHash = UINT64_C(0x8877665544332211);
    return c;
}

UpdateManifest MakeSingleItemManifest(StringView channel,
                                      StringView abi,
                                      uint32_t securityVersion,
                                      uint32_t minSecFloor,
                                      UpdateKind kind,
                                      uint32_t repBit,
                                      StringView itemPath,
                                      Span<const uint8_t> payload,
                                      uint32_t keyId,
                                      const uint8_t sigBytes[64]) noexcept {
    UpdateManifest m{};
    m.gameId = "com.novaengine.packaging";
    m.channel = channel;
    m.platform = PlatformTarget::Web;
    m.abi = abi;
    m.engineAbiVersion = 1;
    m.minRuntimeVersion = 1;
    m.schemaHash = UINT64_C(0x1122334455667788);
    m.featureHash = UINT64_C(0x8877665544332211);
    m.contentVersion = 2;
    m.securityVersion = securityVersion;
    m.minSecurityVersionFloor = minSecFloor;
    m.updateKind = kind;
    m.requiredRepresentationBit = repBit;
    m.shellDigest = MakeDigest(kShellDigest);
    m.logicContentDigest = MakeDigest(kLogicDigestB);
    m.derivedDigest = MakeDigest(kDerivedDigest);
    m.keyId = keyId;
    m.signature = MakeSig(sigBytes);
    m.itemCount = 1;
    m.items[0].path = itemPath;
    m.items[0].declaredKind = kind;
    m.items[0].representationBit = repBit;
    m.items[0].sizeBytes = payload.Size();
    m.items[0].sha256 = ComputeSha256(payload);
    return m;
}

void TestGroup1CryptoVectors() noexcept {
    // SHA-256("abc") standard FIPS 180-4 vector
    const uint8_t abc[3] = {'a', 'b', 'c'};
    const Digest32 sha = ComputeSha256(Span<const uint8_t>(abc, 3));
    char hex[65]{};
    FormatDigestHex(sha, hex);
    Check(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0,
          "SHA-256('abc') matches FIPS 180-4");

    // RFC 8032 Section 7.1 Test Vector 1 (empty message)
    Signature64 vec1Sig{};
    const bool parsed = ParseHexBytes(
        "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
        "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b",
        vec1Sig.bytes,
        64);
    Check(parsed, "ParseHexBytes RFC8032 sig");
    const PublicKey32 pub1 = MakePubKey(kPub1);
    Check(Ed25519Verify(pub1, Span<const uint8_t>(), vec1Sig), "Ed25519 RFC 8032 vector #1 valid");

    Signature64 tampered = vec1Sig;
    tampered.bytes[10] ^= 0x80u;
    Check(!Ed25519Verify(pub1, Span<const uint8_t>(), tampered), "Ed25519 tampered signature rejected");
}

void TestGroup2Rel01ComplianceAndPolicy() noexcept {
    ReleaseKeyRing ring;
    ring.Reset();
    Check(ring.RegisterKey(1u, MakePubKey(kPub1)) == ErrorCode::Ok, "Register key 1");
    Check(ring.RegisterKey(2u, MakePubKey(kPub2)) == ErrorCode::Ok, "Register rotated key 2");

    // 1. Valid DataContent update passes on Web static release profile
    const char* dataText = "{\"level\":2,\"hp\":100}";
    const Span<const uint8_t> dataSpan(reinterpret_cast<const uint8_t*>(dataText), strlen(dataText));
    const UpdateManifest validData = MakeSingleItemManifest(
        "web-prod", "wasm32", 2, 2, UpdateKind::DataContent, kRepDataOnly, "data/levels.json", dataSpan, 1u, kSigValidData);
    const UpdatePayloadData dataPayloads[1] = {{dataSpan}};
    const ShellCapabilities staticCaps = MakeDefaultCaps(FeatureProfileId::Release2DWebStatic, false);
    const UpdateVerificationReport r1 = VerifyContentUpdate(staticCaps, ring, validData, Span<const UpdatePayloadData>(dataPayloads, 1));
    Check(r1.accepted && r1.reason == VerifyRejectionReason::None && r1.effectiveMinSecurityVersion == 2u,
          "REL-01 valid DataContent accepted on static profile");

    // 1b. Retired/unsupported distribution targets (MinigameWx, MinigameTt, Windows player packages, OHOS) explicitly rejected
    const PlatformTarget retiredTargets[4] = {
        PlatformTarget::MinigameWx, PlatformTarget::MinigameTt, PlatformTarget::Windows, PlatformTarget::OHOS,
    };
    for (size_t i = 0; i < 4u; ++i) {
        Check(!IsSupportedDistributionPlatform(retiredTargets[i]),
              "ADR-0020 retired target reports unsupported");
        Check(DefaultAllowedRepresentations(FeatureProfileId::Release2DWebStatic, retiredTargets[i]) == 0u,
              "ADR-0020 retired target returns 0 allowed representations");
        ShellCapabilities retiredCaps = staticCaps;
        retiredCaps.platform = retiredTargets[i];
        Check(VerifyContentUpdate(retiredCaps, ring, validData, Span<const UpdatePayloadData>(dataPayloads, 1)).reason ==
                  VerifyRejectionReason::UnsupportedPlatform,
              "ADR-0020 retired capability platform rejected with UnsupportedPlatform");
        UpdateManifest retiredManifest = validData;
        retiredManifest.platform = retiredTargets[i];
        Check(VerifyContentUpdate(staticCaps, ring, retiredManifest, Span<const UpdatePayloadData>(dataPayloads, 1)).reason ==
                  VerifyRejectionReason::UnsupportedPlatform,
              "ADR-0020 retired manifest platform rejected with UnsupportedPlatform");
    }

    // 2. ExecutableLogic (SourceScript) rejected on static profile (even when signed by valid rotated key 2!)
    const char* scriptText = "def boss_hp() { return 500 }";
    const Span<const uint8_t> scriptSpan(reinterpret_cast<const uint8_t*>(scriptText), strlen(scriptText));
    const UpdateManifest validLogic = MakeSingleItemManifest(
        "web-prod", "wasm32", 2, 2, UpdateKind::ExecutableLogic, kRepSourceScript, "scripts/boss.das", scriptSpan, 2u, kSigValidLogicSource);
    const UpdatePayloadData logicPayloads[1] = {{scriptSpan}};
    const UpdateVerificationReport r2a = VerifyContentUpdate(staticCaps, ring, validLogic, Span<const UpdatePayloadData>(logicPayloads, 1));
    Check(!r2a.accepted && r2a.reason == VerifyRejectionReason::RemoteLogicDisallowed,
          "REL-01 ExecutableLogic rejected when allowRemoteLogicUpdate=false");

    // Even if allowRemoteLogicUpdate=true on static profile, SourceScript representation is unsupported!
    ShellCapabilities staticRemoteAttempt = staticCaps;
    staticRemoteAttempt.allowRemoteLogicUpdate = true;
    const UpdateVerificationReport r2b = VerifyContentUpdate(staticRemoteAttempt, ring, validLogic, Span<const UpdatePayloadData>(logicPayloads, 1));
    Check(!r2b.accepted && r2b.reason == VerifyRejectionReason::UnsupportedRepresentation,
          "REL-01 SourceScript rejected on Release2DWebStatic profile");

    // Source-hosted profile with allowRemoteLogicUpdate=true accepts rotated Key 2 SourceScript update!
    const ShellCapabilities sourceCaps = MakeDefaultCaps(FeatureProfileId::Release2DWebSource, true);
    const UpdateVerificationReport r2c = VerifyContentUpdate(sourceCaps, ring, validLogic, Span<const UpdatePayloadData>(logicPayloads, 1));
    Check(r2c.accepted, "REL-01 SourceScript accepted on Release2DWebSource with rotated Key 2");

    // 3. Spoofed extension hiding ELF magic inside .json rejected
    const uint8_t elfBytes[15] = {0x7fu, 'E', 'L', 'F', 2, 1, 1, 0, 's', 'p', 'o', 'o', 'f', 'e', 'd'};
    const Span<const uint8_t> elfSpan(elfBytes, sizeof(elfBytes));
    const UpdateManifest spoofElf = MakeSingleItemManifest(
        "web-prod", "wasm32", 2, 2, UpdateKind::DataContent, kRepDataOnly, "data/map.json", elfSpan, 1u, kSigSpoofedElf);
    const UpdatePayloadData elfPayloads[1] = {{elfSpan}};
    const UpdateVerificationReport r3 = VerifyContentUpdate(staticCaps, ring, spoofElf, Span<const UpdatePayloadData>(elfPayloads, 1));
    Check(!r3.accepted && r3.reason == VerifyRejectionReason::SpoofedExecutableExtension &&
              r3.detectedMagic == ExecutableMagicKind::ElfBinary,
          "REL-01 spoofed .json hiding ELF magic rejected");

    // 4. Spoofed extension hiding daScript source inside .dat rejected
    const char* spoofScriptStr = "options rtti\ndef hack() { return 1 }";
    const Span<const uint8_t> spoofScriptSpan(reinterpret_cast<const uint8_t*>(spoofScriptStr), strlen(spoofScriptStr));
    const UpdateManifest spoofScript = MakeSingleItemManifest(
        "web-prod", "wasm32", 2, 2, UpdateKind::DataContent, kRepDataOnly, "data/config.dat", spoofScriptSpan, 1u, kSigSpoofedScript);
    const UpdatePayloadData spoofScriptPayloads[1] = {{spoofScriptSpan}};
    const UpdateVerificationReport r4 =
        VerifyContentUpdate(staticCaps, ring, spoofScript, Span<const UpdatePayloadData>(spoofScriptPayloads, 1));
    Check(!r4.accepted && r4.reason == VerifyRejectionReason::SpoofedExecutableExtension &&
              r4.detectedMagic == ExecutableMagicKind::DaScriptSource,
          "REL-01 spoofed .dat hiding daScript source rejected");

    // 5. Downgrade below MinSecurityVersion rejected
    ShellCapabilities highFloorCaps = staticCaps;
    highFloorCaps.minSecurityVersion = 3;
    const UpdateManifest downgrade = MakeSingleItemManifest(
        "web-prod", "wasm32", 1, 1, UpdateKind::DataContent, kRepDataOnly, "data/levels.json", dataSpan, 1u, kSigDowngrade);
    const UpdateVerificationReport r5 = VerifyContentUpdate(highFloorCaps, ring, downgrade, Span<const UpdatePayloadData>(dataPayloads, 1));
    Check(!r5.accepted && r5.reason == VerifyRejectionReason::SecurityVersionDowngrade,
          "REL-01 downgrade below MinSecurityVersion rejected");

    // 6. Channel mismatch & ABI mismatch rejected
    const UpdateManifest wrongCh = MakeSingleItemManifest(
        "web-staging", "wasm32", 2, 2, UpdateKind::DataContent, kRepDataOnly, "data/levels.json", dataSpan, 1u, kSigWrongChannel);
    Check(VerifyContentUpdate(staticCaps, ring, wrongCh, Span<const UpdatePayloadData>(dataPayloads, 1)).reason ==
              VerifyRejectionReason::ChannelMismatch,
          "REL-01 channel mismatch rejected");

    const UpdateManifest wrongAbi = MakeSingleItemManifest(
        "web-prod", "arm64-v8a", 2, 2, UpdateKind::DataContent, kRepDataOnly, "data/levels.json", dataSpan, 1u, kSigWrongAbi);
    Check(VerifyContentUpdate(staticCaps, ring, wrongAbi, Span<const UpdatePayloadData>(dataPayloads, 1)).reason ==
              VerifyRejectionReason::AbiMismatch,
          "REL-01 ABI mismatch rejected");

    // 7. Tampered payload checksum, tampered payload size, invalid signature & revoked key rejected
    const char* badChecksumText = "{\"level\":9,\"hp\":999}";
    const UpdatePayloadData badChecksumPayloads[1] = {
        {Span<const uint8_t>(reinterpret_cast<const uint8_t*>(badChecksumText), strlen(badChecksumText))}};
    Check(VerifyContentUpdate(staticCaps, ring, validData, Span<const UpdatePayloadData>(badChecksumPayloads, 1)).reason ==
              VerifyRejectionReason::PayloadChecksumMismatch,
          "REL-01 tampered payload checksum rejected");

    const char* badLenText = "{\"level\":9,\"hp\":99999}";
    const UpdatePayloadData badLenPayloads[1] = {
        {Span<const uint8_t>(reinterpret_cast<const uint8_t*>(badLenText), strlen(badLenText))}};
    Check(VerifyContentUpdate(staticCaps, ring, validData, Span<const UpdatePayloadData>(badLenPayloads, 1)).reason ==
              VerifyRejectionReason::PayloadSizeMismatch,
          "REL-01 tampered payload length rejected");

    UpdateManifest badSig = validData;
    badSig.signature.bytes[0] ^= 0xffu;
    Check(VerifyContentUpdate(staticCaps, ring, badSig, Span<const UpdatePayloadData>(dataPayloads, 1)).reason ==
              VerifyRejectionReason::InvalidSignature,
          "REL-01 invalid signature rejected");

    Check(ring.RevokeKey(2u) == ErrorCode::Ok, "Revoke key 2");
    Check(VerifyContentUpdate(sourceCaps, ring, validLogic, Span<const UpdatePayloadData>(logicPayloads, 1)).reason ==
              VerifyRejectionReason::KeyRevoked,
          "REL-01 revoked key rejected");
}

void SeedContentAWithSave41(FaultInjectablePairedStore& store) noexcept {
    store.Reset(64u * 1024u * 1024u);
    PairedRecord pairA{};
    pairA.contentDigest = MakeDigest(kLogicDigestA);
    pairA.contentVersion = 1;
    pairA.savePartitionId = 1;
    pairA.saveRevision = 41;
    pairA.migrationBaselineRev = 41;
    pairA.securityVersion = 1;
    pairA.minSecurityVersion = 1;
    pairA.minReadableContentVersion = 1;
    pairA.commitGen = 1;
    pairA.valid = true;

    SavePartitionState save41{};
    save41.partitionId = 1;
    save41.saveRevision = 41;
    save41.writtenByContentVersion = 1;
    save41.minReadableContentVersion = 1;
    save41.payloadChecksum = UINT64_C(0x41414141);
    save41.valid = true;
    Check(store.SeedActivePair(pairA, save41) == ErrorCode::Ok, "Seed Content A + Save 41");
}

void TestGroup3Rel02PairedCommitAndRecovery() noexcept {
    ReleaseKeyRing ring;
    ring.Reset();
    (void)ring.RegisterKey(1u, MakePubKey(kPub1));
    const ShellCapabilities caps = MakeDefaultCaps(FeatureProfileId::Release2DWebStatic, false);

    const char* contentBText = "{\"content\":\"B\",\"v\":2}";
    const Span<const uint8_t> contentBSpan(reinterpret_cast<const uint8_t*>(contentBText), strlen(contentBText));
    const UpdateManifest manifestB = MakeSingleItemManifest(
        "web-prod", "wasm32", 2, 2, UpdateKind::DataContent, kRepDataOnly, "data/content_b.json", contentBSpan, 1u, kSigRel02ContentB);
    const UpdatePayloadData payloadsB[1] = {{contentBSpan}};

    // A changed device policy applies before any boot branch can select content.
    // Preserve the recovery state until the first admissible replacement commits.
    for (uint32_t mode = 0u; mode < 2u; ++mode) {
        for (uint32_t phase = 0u; phase < 4u; ++phase) {
            FaultInjectablePairedStore store;
            SeedContentAWithSave41(store);
            ReleaseKeyRing policy = ring;
            PairedUpdateCoordinator coord(store, policy);
            if (phase != 0u) {
                store.SetStagedBytes(64u);
            }
            TrialMarker marker{};
            if (phase >= 2u) {
                marker.active = true;
                marker.candidateDigest = phase == 2u ? MakeDigest(kLogicDigestB) : MakeDigest(kLogicDigestA);
                marker.candidateVersion = phase == 2u ? 2u : 1u;
                store.SetTrialMarker(marker);
            }
            if (mode == 0u) {
                Check(policy.RevokeContentDigest(MakeDigest(kLogicDigestA)) == ErrorCode::Ok,
                      "REL-02 retire active A");
            } else {
                store.SetTrustedMinSecurityVersion(2u);
            }
            const auto refused = coord.RecoverOnBoot();
            const auto reason = mode == 0u ? VerifyRejectionReason::RevokedContent
                                            : VerifyRejectionReason::SecurityVersionDowngrade;
            Check(!refused.committed && !refused.activePair.valid && refused.finalStage == UpdateStage::RepairRequired &&
                      refused.updateError == ErrorCode::IncompatibleContent && refused.verifyReason == reason &&
                      refused.recoveryOutcome == RecoveryOutcome::RepairRequiredRevokedFallback &&
                      refused.preservedSaveRevision == 41u,
                  "REL-02 boot requires repair for an ineligible latest pair");
            PairedRecord latest{}, previous{};
            Check(store.ReadBestValidVoucher(latest, previous) && latest.commitGen == 1u && !previous.valid &&
                      latest.contentVersion == 1u && store.ActiveIndexSlot() == 0u &&
                      store.StagedBytes() == (phase == 0u ? 0u : 64u) &&
                      store.GetTrialMarker().active == marker.active &&
                      store.GetTrialMarker().candidateDigest.Equals(marker.candidateDigest),
                  "REL-02 rejected boot retains paired state and trial evidence");
            CandidateUpdateParams repair{};
            repair.manifest = manifestB;
            repair.payloads = Span<const UpdatePayloadData>(payloadsB, 1u);
            const auto accepted = coord.ExecuteUpdate(caps, repair);
            Check(accepted.committed && accepted.activePair.contentVersion == 2u &&
                      accepted.activePair.commitGen == 2u && accepted.preservedSaveRevision == 41u &&
                      store.TrustedMinSecurityVersion() == 2u && store.StagedBytes() == 0u &&
                      !store.GetTrialMarker().active && coord.RecoverOnBoot().recoveryOutcome == RecoveryOutcome::CleanActive,
                  "REL-02 first approved update after refusal commits at the effective floor");
        }
    }

    // A is content version 1, but its security version meets B's effective floor.
    // A legal rollback must still work immediately after recovering a lagging index.
    {
        FaultInjectablePairedStore store;
        SeedContentAWithSave41(store);
        PairedRecord prior{}, unused{};
        const SavePartitionState* save = store.FindPartition(1u);
        Check(store.ReadBestValidVoucher(prior, unused) && save, "REL-02 read approved A");
        prior.securityVersion = 2u;
        Check(save && store.SeedActivePair(prior, *save) == ErrorCode::Ok, "REL-02 A at floor");
        PairedUpdateCoordinator coord(store, ring);
        CandidateUpdateParams params{};
        params.manifest = manifestB;
        params.payloads = Span<const UpdatePayloadData>(payloadsB, 1u);
        params.migratedMinReadableContentVersion = 1u;
        params.injectFault = FaultPoint::AfterCommitVoucherBeforeIndex;
        const auto committed = coord.ExecuteUpdate(caps, params);
        Check(committed.committed && store.ActiveIndexSlot() == 1u && !store.GetTrialMarker().active &&
                  store.TrustedMinSecurityVersion() == 2u, "REL-02 recovered B owns the active slot");
        const auto first = coord.RecordBootFailureAndRecover();
        Check(first.activePair.contentVersion == 2u && store.GetTrialMarker().consecutiveFailures == 1u,
              "REL-02 recovered B counts first failure");
        const auto second = coord.RecordBootFailureAndRecover();
        Check(second.recoveryOutcome == RecoveryOutcome::RolledBackAfterTrialFailure &&
                  second.activePair.contentVersion == 1u && second.activePair.securityVersion == 2u &&
                  second.activePair.commitGen == 3u && store.TrustedMinSecurityVersion() == 2u &&
                  store.ActiveIndexSlot() == 0u && !store.GetTrialMarker().active,
              "REL-02 compatible A at effective security floor remains eligible for rollback");
        Check(FaultInjectablePairedStore::IsRecordChecksumValid(second.activePair) &&
                  second.activePair.recordChecksum == coord.RecoverOnBoot().activePair.recordChecksum,
              "REL-02 legal rollback reports the durable A voucher");
        PairedRecord latest{}, previous{};
        Check(store.WriteFormalSave(1u, 42u, 1u, 1u, UINT64_C(0x42424242)) == ErrorCode::Ok &&
                  store.ReadBestValidVoucher(latest, previous) && latest.saveRevision == 42u &&
                  previous.contentVersion == 2u && previous.commitGen == 2u &&
                  coord.RecoverOnBoot().activePair.saveRevision == 42u,
              "REL-02 first write after rollback keeps B and updates selected A");
    }

    // Successful reports must refer to the same stamped generation as the store.
    {
        FaultInjectablePairedStore store;
        SeedContentAWithSave41(store);
        PairedUpdateCoordinator coord(store, ring);
        CandidateUpdateParams params{};
        params.manifest = manifestB;
        params.payloads = Span<const UpdatePayloadData>(payloadsB, 1u);
        const auto committed = coord.ExecuteUpdate(caps, params);
        Check(committed.committed && FaultInjectablePairedStore::IsRecordChecksumValid(committed.activePair) &&
                  committed.activePair.recordChecksum == coord.RecoverOnBoot().activePair.recordChecksum,
              "REL-02 successful update reports the durable B voucher");
    }

    // Re-run the same signed content into a different partition. Digest and
    // content version alone do not distinguish these two transactions.
    for (uint32_t phase = 0u; phase < 3u; ++phase) {
        FaultInjectablePairedStore store;
        SeedContentAWithSave41(store);
        PairedUpdateCoordinator coord(store, ring);
        CandidateUpdateParams params{};
        params.manifest = manifestB;
        params.payloads = Span<const UpdatePayloadData>(payloadsB, 1u);
        Check(coord.ExecuteUpdate(caps, params).committed, "REL-02 initial B committed");
        params.targetSavePartitionId = 3u;
        params.injectFault = phase == 1u ? FaultPoint::BeforeCommitVoucher :
                             phase == 2u ? FaultPoint::AfterCommitVoucherBeforeIndex : FaultPoint::None;
        const auto result = coord.ExecuteUpdate(caps, params);
        PairedRecord latest{}, prior{};
        Check(store.ReadBestValidVoucher(latest, prior) && result.committed == (phase != 1u) &&
                  result.activePair.commitGen == (phase == 1u ? 2u : 3u) &&
                  latest.savePartitionId == (phase == 1u ? 2u : 3u) && prior.commitGen + 1u == latest.commitGen &&
                  result.recoveryOutcome == (phase == 0u ? RecoveryOutcome::CleanActive :
                                             phase == 1u ? RecoveryOutcome::RecoveredPreviousPair :
                                                           RecoveryOutcome::RecoveredCommittedPair),
              "REL-02 identical content in distinct partitions follows the voucher commit point");
    }

    // Unknown, already written, and not yet written generations on a cold boot
    // or an immediate failure notification must have distinct outcomes.
    for (uint32_t directFailure = 0u; directFailure < 2u; ++directFailure) {
        for (uint64_t expected = 0u; expected < 3u; ++expected) {
            FaultInjectablePairedStore store;
            SeedContentAWithSave41(store);
            PairedUpdateCoordinator coord(store, ring);
            TrialMarker marker{};
            marker.active = true;
            marker.candidateDigest = MakeDigest(kLogicDigestA);
            marker.candidateVersion = 1u;
            marker.expectedCommitGen = expected;
            store.SetTrialMarker(marker);
            store.SetStagedBytes(64u);
            store.SimulatePowerLoss();
            const auto outcome = directFailure ? coord.RecordBootFailureAndRecover() : coord.RecoverOnBoot();
            const bool committed = !directFailure && expected == 1u;
            Check(outcome.committed == committed && outcome.activePair.commitGen == 1u &&
                      outcome.recoveryOutcome == (committed ? RecoveryOutcome::RecoveredCommittedPair :
                                                              RecoveryOutcome::RecoveredPreviousPair) &&
                      store.StagedBytes() == 0u &&
                      store.GetTrialMarker().consecutiveFailures == (directFailure && expected == 1u ? 1u : 0u),
                  "REL-02 only a known matching generation can complete an interrupted commit");
        }
    }

    {
        FaultInjectablePairedStore store;
        SeedContentAWithSave41(store);
        PairedRecord pair{}, previous{};
        const auto* save = store.FindPartition(1u);
        Check(store.ReadBestValidVoucher(pair, previous) && save, "REL-02 read terminal generation");
        pair.commitGen = UINT64_MAX;
        Check(save && store.SeedActivePair(pair, *save) == ErrorCode::Ok, "REL-02 terminal generation");
        PairedUpdateCoordinator coord(store, ring);
        CandidateUpdateParams params{};
        params.manifest = manifestB;
        params.payloads = Span<const UpdatePayloadData>(payloadsB, 1u);
        const auto exhausted = coord.ExecuteUpdate(caps, params);
        Check(!exhausted.committed && exhausted.updateError == ErrorCode::OutOfCapacity &&
                  !store.GetTrialMarker().active && !store.StagedBytes() && !store.FindPartition(2u) &&
                  coord.RecoverOnBoot().activePair.commitGen == UINT64_MAX,
              "REL-02 terminal generation rejects before staging or assigning zero");
    }

    // Scenario 1: Power loss BEFORE commit voucher -> recovers complete consistent Content A + Save 41!
    {
        FaultInjectablePairedStore store;
        SeedContentAWithSave41(store);
        PairedUpdateCoordinator coord(store, ring);
        CandidateUpdateParams params{};
        params.manifest = manifestB;
        params.payloads = Span<const UpdatePayloadData>(payloadsB, 1);
        params.injectFault = FaultPoint::BeforeCommitVoucher;
        TrialSandboxGuard sandbox;
        const UpdateTransactionReport r = coord.ExecuteUpdate(caps, params, &sandbox);
        Check(!r.committed && r.recoveryOutcome == RecoveryOutcome::RecoveredPreviousPair,
              "REL-02 power loss before commit voucher recovers Content A");
        Check(r.activePair.contentVersion == 1 && r.activePair.savePartitionId == 1 && r.preservedSaveRevision == 41,
              "REL-02 Content A + Save 41 completely intact");
        Check(sandbox.BlockedAttempts() == 4u, "REL-02 trial sandbox blocked payment/reward/cloud/formal-save writes");
    }

    // Scenario 2: Power loss AFTER commit voucher (before index update) -> recovers complete consistent Content B + migrated Save 41!
    {
        FaultInjectablePairedStore store;
        SeedContentAWithSave41(store);
        PairedUpdateCoordinator coord(store, ring);
        CandidateUpdateParams params{};
        params.manifest = manifestB;
        params.payloads = Span<const UpdatePayloadData>(payloadsB, 1);
        params.injectFault = FaultPoint::AfterCommitVoucherBeforeIndex;
        const UpdateTransactionReport r = coord.ExecuteUpdate(caps, params);
        Check(r.committed && r.recoveryOutcome == RecoveryOutcome::RecoveredCommittedPair,
              "REL-02 power loss after commit voucher recovers Content B");
        Check(r.activePair.contentVersion == 2 && r.activePair.savePartitionId == 2 &&
                  r.activePair.migrationBaselineRev == 41 && r.preservedSaveRevision == 41,
              "REL-02 Content B + migrated Save 41 intact");
        PairedRecord latest{}, previous{};
        Check(store.WriteFormalSave(2u, 42u, 2u, 2u, UINT64_C(0x42424242)) == ErrorCode::Ok &&
                  store.ReadBestValidVoucher(latest, previous) && latest.saveRevision == 42u &&
                  previous.contentVersion == 1u && previous.saveRevision == 41u,
              "REL-02 recovered B owns the very first formal write");
    }

    // Scenario 3: Concurrent formal save change during prepare triggers re-migration under write lock!
    {
        FaultInjectablePairedStore store;
        SeedContentAWithSave41(store);
        PairedUpdateCoordinator coord(store, ring);
        CandidateUpdateParams params{};
        params.manifest = manifestB;
        params.payloads = Span<const UpdatePayloadData>(payloadsB, 1);
        params.simulatedConcurrentFormalSaveRev = 42;
        const UpdateTransactionReport r = coord.ExecuteUpdate(caps, params);
        Check(r.committed && r.remigratedOnConcurrentSave && r.activePair.migrationBaselineRev == 42 &&
                  r.preservedSaveRevision == 42,
              "REL-02 concurrent formal save 42 triggers re-migration before commit");
    }

    // Scenario 4: B commits -> writes new Save 43 (unreadable by A, minReadableContentVersion=2) -> B crashes repeatedly!
    // MUST preserve Save 43 and enter RepairRequired (NEVER blindly downgrade content back to A and lose 43!).
    {
        FaultInjectablePairedStore store;
        SeedContentAWithSave41(store);
        PairedUpdateCoordinator coord(store, ring);
        CandidateUpdateParams params{};
        params.manifest = manifestB;
        params.payloads = Span<const UpdatePayloadData>(payloadsB, 1);
        const UpdateTransactionReport committed = coord.ExecuteUpdate(caps, params);
        Check(committed.committed && committed.activePair.contentVersion == 2, "REL-02 commit B succeeded");

        Check(store.WriteFormalSave(2u, 43u, 2u, 2u, UINT64_C(0x43434343)) == ErrorCode::Ok,
              "REL-02 write new Save 43 on B partition");
        const UpdateTransactionReport fail1 = coord.RecordBootFailureAndRecover();
        Check(fail1.finalStage != UpdateStage::RepairRequired, "REL-02 single boot failure below threshold");
        const UpdateTransactionReport fail2 = coord.RecordBootFailureAndRecover();
        Check(fail2.finalStage == UpdateStage::RepairRequired &&
                  fail2.recoveryOutcome == RecoveryOutcome::RepairRequiredPreservedNewSave &&
                  fail2.activePair.contentVersion == 2 && fail2.preservedSaveRevision == 43,
              "REL-02 repeated B crash preserves Save 43 and enters RepairRequired without downgrading to A");
        const SavePartitionState* partB = store.FindPartition(2u);
        Check(partB != nullptr && partB->saveRevision == 43 && partB->payloadChecksum == UINT64_C(0x43434343),
              "REL-02 Save 43 payload intact in partition 2");

        // Resume the existing repair state at the last two representable counts.
        TrialMarker nearLimit = store.GetTrialMarker();
        Check(nearLimit.active && !nearLimit.healthConfirmed && nearLimit.consecutiveFailures == 2u,
              "REL-02 repair retains the failed boot marker");
        nearLimit.consecutiveFailures = UINT32_MAX - 1u;
        store.SetTrialMarker(nearLimit);
        for (unsigned retry = 0u; retry < 3u; ++retry) {
            const auto stillRepair = coord.RecordBootFailureAndRecover();
            Check(!stillRepair.committed && stillRepair.finalStage == UpdateStage::RepairRequired &&
                      stillRepair.recoveryOutcome == RecoveryOutcome::RepairRequiredPreservedNewSave &&
                      stillRepair.preservedSaveRevision == 43u && store.GetTrialMarker().active &&
                      store.GetTrialMarker().consecutiveFailures == UINT32_MAX,
                  "REL-02 repeated repair saturates without reporting a fresh commit");
        }
        Check(coord.RecoverOnBoot().finalStage == UpdateStage::RepairRequired,
              "REL-02 cold boot preserves the saturated repair state");
    }

    // Scenario 5: Revoked A prevents rollback even when save is still readable by A!
    {
        FaultInjectablePairedStore store;
        SeedContentAWithSave41(store);
        ReleaseKeyRing ringWithRevokedA = ring;
        PairedUpdateCoordinator coord(store, ringWithRevokedA);
        CandidateUpdateParams params{};
        params.manifest = manifestB;
        params.payloads = Span<const UpdatePayloadData>(payloadsB, 1);
        params.migratedMinReadableContentVersion = 1; // Save would be readable by A
        const UpdateTransactionReport committed = coord.ExecuteUpdate(caps, params);
        Check(committed.committed, "REL-02 commit B before revoking A");
        Check(ringWithRevokedA.RevokeContentDigest(MakeDigest(kLogicDigestA)) == ErrorCode::Ok, "Revoke Content A");
        (void)coord.RecordBootFailureAndRecover();
        const UpdateTransactionReport fail2 = coord.RecordBootFailureAndRecover();
        Check(fail2.finalStage == UpdateStage::RepairRequired &&
                  fail2.recoveryOutcome == RecoveryOutcome::RepairRequiredRevokedFallback &&
                  fail2.activePair.contentVersion == 2,
              "REL-02 refuses rollback to revoked Content A, enters RepairRequired");
    }

    // Scenario 6: Health-check timeout, quota exhausted, and bad signature record update failure + keep A healthy
    {
        FaultInjectablePairedStore store;
        SeedContentAWithSave41(store);
        PairedUpdateCoordinator coord(store, ring);

        CandidateUpdateParams timeoutParams{};
        timeoutParams.manifest = manifestB;
        timeoutParams.payloads = Span<const UpdatePayloadData>(payloadsB, 1);
        timeoutParams.injectFault = FaultPoint::HealthCheckTimeout;
        const UpdateTransactionReport rt = coord.ExecuteUpdate(caps, timeoutParams);
        Check(!rt.committed && rt.updateError == ErrorCode::Canceled &&
                  rt.recoveryOutcome == RecoveryOutcome::RolledBackAfterTrialFailure &&
                  rt.activePair.contentVersion == 1,
              "REL-02 health-check timeout aborts trial and keeps A healthy");

        CandidateUpdateParams quotaParams = timeoutParams;
        quotaParams.injectFault = FaultPoint::QuotaExhausted;
        const UpdateTransactionReport rq = coord.ExecuteUpdate(caps, quotaParams);
        Check(!rq.committed && rq.updateError == ErrorCode::QuotaExceeded &&
                  rq.recoveryOutcome == RecoveryOutcome::RecoveredPreviousPair &&
                  rq.activePair.contentVersion == 1,
              "REL-02 quota exhaustion rejects update and preserves A");

        CandidateUpdateParams badSigParams = timeoutParams;
        badSigParams.injectFault = FaultPoint::None;
        badSigParams.manifest.signature.bytes[5] ^= 0x55u;
        const UpdateTransactionReport rs = coord.ExecuteUpdate(caps, badSigParams);
        Check(!rs.committed && rs.verifyReason == VerifyRejectionReason::InvalidSignature &&
                  rs.activePair.contentVersion == 1,
              "REL-02 bad signature rejects update and preserves A");
    }
}

void TestGroup4Rel03PlatformExtensionIsolation() noexcept {
    MockPlatformSdkExtension mockExt;

    // 1. Release host (allowMock=false) MUST reject MockPlatformSdkExtension
    PlatformExtensionHost releaseHost;
    releaseHost.Initialize(kTargetMaskDesktop, false);
    Check(releaseHost.RegisterExtension(&mockExt) == ErrorCode::IncompatibleContent,
          "REL-03 release host rejects MockPlatformSdkExtension");
    Check(!releaseHost.HasMockExtension(), "REL-03 release host reports hasMockExtension=false");
    const Result<ExtensionRequest> missingCap = releaseHost.BeginRequest(kCapIap);
    Check(missingCap.IsErr() && missingCap.Code() == ErrorCode::UnsupportedPlatform,
          "REL-03 uninstalled capability returns UnsupportedPlatform");

    // 2. Dev/test host (allowMock=true) registers Mock extension and keeps isMock visibly reported
    PlatformExtensionHost devHost;
    devHost.Initialize(kTargetMaskDesktop, true);
    Check(devHost.RegisterExtension(&mockExt) == ErrorCode::Ok, "REL-03 dev host registers mock");
    Check(devHost.HasMockExtension(), "REL-03 Mock flag stays visible on host");
    devHost.BroadcastLifecycle(LifecycleEvent::Boot);
    devHost.BroadcastLifecycle(LifecycleEvent::Foreground);
    Check(mockExt.LifecycleCount() == 2u, "REL-03 lifecycle forwarded to extension");

    // 3. Valid callback applies once; duplicate requestId and duplicate transactionId MUST NOT apply twice!
    const Result<ExtensionRequest> req1 = devHost.BeginRequest(kCapIap);
    Check(req1.IsOk(), "REL-03 begin IAP request 1");
    ExtensionCallbackEnvelope cb1{};
    cb1.requestId = req1.Value().requestId;
    cb1.sessionGeneration = req1.Value().sessionGeneration;
    cb1.transactionId = 9001u;
    cb1.status = ErrorCode::Ok;
    Check(devHost.DeliverCallback(cb1) == CallbackDispatchStatus::Applied, "REL-03 first callback applied");
    Check(devHost.DeliverCallback(cb1) == CallbackDispatchStatus::DuplicateRequestIgnored,
          "REL-03 duplicate requestId ignored");

    const Result<ExtensionRequest> req2 = devHost.BeginRequest(kCapIap);
    Check(req2.IsOk(), "REL-03 begin IAP request 2");
    ExtensionCallbackEnvelope cb2{};
    cb2.requestId = req2.Value().requestId;
    cb2.sessionGeneration = req2.Value().sessionGeneration;
    cb2.transactionId = 9001u; // Replay of already applied IAP receipt!
    Check(devHost.DeliverCallback(cb2) == CallbackDispatchStatus::DuplicateTransactionIgnored,
          "REL-03 duplicate transactionId ignored");

    // 4. Stale session callback rejected after AdvanceSession()
    const Result<ExtensionRequest> req3 = devHost.BeginRequest(kCapLogin);
    Check(req3.IsOk(), "REL-03 begin login request 3");
    const uint64_t newGen = devHost.AdvanceSession();
    Check(newGen == 2u, "REL-03 session generation advanced");
    ExtensionCallbackEnvelope staleCb{};
    staleCb.requestId = req3.Value().requestId;
    staleCb.sessionGeneration = 1u;
    staleCb.transactionId = 9002u;
    Check(devHost.DeliverCallback(staleCb) == CallbackDispatchStatus::RejectedStaleSession,
          "REL-03 stale session callback rejected");

    // 5. Canceled & timed-out requests reject late callbacks
    const Result<ExtensionRequest> req4 = devHost.BeginRequest(kCapRewardedAd);
    Check(req4.IsOk() && devHost.CancelRequest(req4.Value().requestId) == ErrorCode::Ok, "REL-03 cancel request 4");
    ExtensionCallbackEnvelope lateCancelCb{};
    lateCancelCb.requestId = req4.Value().requestId;
    lateCancelCb.sessionGeneration = newGen;
    Check(devHost.DeliverCallback(lateCancelCb) == CallbackDispatchStatus::RejectedCanceled,
          "REL-03 canceled request rejects late callback");

    const Result<ExtensionRequest> req5 = devHost.BeginRequest(kCapShare);
    Check(req5.IsErr(), "REL-03 unregistered Share capability rejected");

    const ExtensionHostReport report = devHost.BuildReport();
    Check(report.hasMockExtension && report.appliedCallbacks == 1u && report.staleCallbacksRejected == 1u &&
              report.duplicateRequestsIgnored == 1u && report.duplicateTransactionsIgnored == 1u &&
              report.canceledOrTimedOutRejected == 1u,
          "REL-03 host report counters and visible isMock exact");
    devHost.ShutdownAll();
    Check(!mockExt.IsInitialized(), "REL-03 shutdown clean");
}

void TestGroup5Rel04ReleaseChecklistGate() noexcept {
    TargetReleaseRecord full{};
    full.target = PlatformTarget::Web;
    full.profile = FeatureProfileId::Release2DWebStatic;
    full.targetName = "web";
    full.technicalStatus = TechnicalEvidenceStatus::Verified;
    full.physicalDeviceStatus = TechnicalEvidenceStatus::Verified;
    full.channelReviewStatus = ChannelReviewStatus::Approved;
    full.licensesComplete = true;
    full.signingComplete = true;
    full.hasMockSdk = false;
    full.devToolsStripped = true;
    full.reproducibleBuildVerified = true;
    const ReleaseGateResult okRes = EvaluateReleaseGate(full);
    Check(okRes.canMarkApproved && okRes.verdict == ReleaseVerdict::Approved && okRes.blockFlags == kBlockNone,
          "REL-04 fully verified + licensed + signed + channel approved -> approved");

    // Missing license -> MUST NEVER be approved (Blocked)
    TargetReleaseRecord noLic = full;
    noLic.licensesComplete = false;
    const ReleaseGateResult noLicRes = EvaluateReleaseGate(noLic);
    Check(!noLicRes.canMarkApproved && noLicRes.verdict == ReleaseVerdict::Blocked &&
              (noLicRes.blockFlags & kBlockMissingLicense) != 0,
          "REL-04 missing license blocked");

    // Missing channel review -> MUST NEVER be approved (Uncertified)
    TargetReleaseRecord noReview = full;
    noReview.channelReviewStatus = ChannelReviewStatus::PendingManualReview;
    const ReleaseGateResult noRevRes = EvaluateReleaseGate(noReview);
    Check(!noRevRes.canMarkApproved && noRevRes.verdict == ReleaseVerdict::Uncertified &&
              (noRevRes.blockFlags & kBlockChannelNotApproved) != 0,
          "REL-04 pending channel review uncertified");

    // Missing physical device (e.g., iOS / Android) -> Uncertified
    TargetReleaseRecord noDev = full;
    noDev.target = PlatformTarget::IOS;
    noDev.physicalDeviceStatus = TechnicalEvidenceStatus::BlockedMissingEnv;
    noDev.signingComplete = false;
    noDev.channelReviewStatus = ChannelReviewStatus::Uncertified;
    const ReleaseGateResult noDevRes = EvaluateReleaseGate(noDev);
    Check(!noDevRes.canMarkApproved && noDevRes.verdict == ReleaseVerdict::Uncertified,
          "REL-04 missing physical device & signing -> uncertified");

    // Mock SDK present -> Blocked
    TargetReleaseRecord withMock = full;
    withMock.hasMockSdk = true;
    const ReleaseGateResult mockRes = EvaluateReleaseGate(withMock);
    Check(!mockRes.canMarkApproved && mockRes.verdict == ReleaseVerdict::Blocked &&
              (mockRes.blockFlags & kBlockMockSdkPresent) != 0,
          "REL-04 present Mock SDK blocked");
}

void TestGroup6SdkCompatibilityAndConsumerManifest() noexcept {
    // 1. Strict zero-STL SemVer parsing & comparison
    SemVer parsed{};
    Check(ParseSemVer("0.1.0", parsed) && parsed.major == 0u && parsed.minor == 1u && parsed.patch == 0u,
          "C25 ParseSemVer 0.1.0");
    Check(ParseSemVer("1.12.34", parsed) && parsed.major == 1u && parsed.minor == 12u && parsed.patch == 34u,
          "C25 ParseSemVer 1.12.34");
    Check(!ParseSemVer("0.0.0", parsed), "C25 reject 0.0.0 SemVer");
    Check(!ParseSemVer("01.2.3", parsed), "C25 reject leading zero SemVer");
    Check(!ParseSemVer("1.2", parsed), "C25 reject short SemVer");
    Check(!ParseSemVer("1.2.3.4", parsed), "C25 reject 4-part SemVer");
    Check(!ParseSemVer("1.2.3-rc1", parsed), "C25 reject non-numeric suffix");
    Check(!ParseSemVer("4294967296.0.0", parsed), "C25 reject uint32 overflow");
    Check(CompareSemVer(SemVer{1, 2, 0}, SemVer{1, 2, 3}) < 0, "C25 CompareSemVer patch ordering");
    Check(CompareSemVer(SemVer{1, 3, 0}, SemVer{1, 2, 9}) > 0, "C25 CompareSemVer minor ordering");
    Check(CompareSemVer(SemVer{2, 0, 0}, SemVer{2, 0, 0}) == 0, "C25 CompareSemVer equal");

    // 2. Release channel parsing & names
    Check(ParseSdkReleaseChannel("stable") == SdkReleaseChannel::Stable, "C25 parse stable channel");
    Check(ParseSdkReleaseChannel("lts") == SdkReleaseChannel::Lts, "C25 parse lts channel");
    Check(ParseSdkReleaseChannel("rc") == SdkReleaseChannel::Candidate, "C25 parse rc alias");
    Check(ParseSdkReleaseChannel("preview") == SdkReleaseChannel::Preview, "C25 parse preview channel");
    Check(ParseSdkReleaseChannel("deprecated") == SdkReleaseChannel::Deprecated, "C25 parse deprecated channel");
    Check(ParseSdkReleaseChannel("nightly-unknown") == SdkReleaseChannel::Unknown, "C25 unknown channel");
    Check(strcmp(CompatibilityClassificationName(CompatibilityClassification::Compatible), "Compatible") == 0 &&
              strcmp(CompatibilityClassificationName(CompatibilityClassification::MigrationRequired), "MigrationRequired") == 0 &&
              strcmp(CompatibilityClassificationName(CompatibilityClassification::BreakingUpgrade), "BreakingUpgrade") == 0 &&
              strcmp(CompatibilityClassificationName(CompatibilityClassification::UnsupportedChannel), "UnsupportedChannel") == 0,
          "C25 compatibility classification names exact");

    // 3. SDK compatibility negotiation across all 4 classifications
    SdkCompatibilityPolicy policy{};
    policy.sdkVersion = SemVer{1, 2, 5};
    policy.minSupportedEngineVersion = SemVer{1, 1, 0};
    policy.abiEpoch = 2;
    policy.minSupportedAbiEpoch = 2;
    policy.schemaVersion = 3;
    policy.minSupportedSchemaVersion = 2;
    policy.minSupportedRuntimeVersion = 4;
    policy.channel = SdkReleaseChannel::Stable;
    policy.allowedChannelMask = kSdkChannelStable | kSdkChannelLts;
    policy.requireMigrationOnMinorJump = true;

    // 3a. Compatible: same major/minor, older patch, matching ABI/schema, allowed channel
    ConsumerSdkRequest compatReq{};
    compatReq.targetSdkVersion = SemVer{1, 2, 1};
    compatReq.engineVersion = SemVer{1, 2, 0};
    compatReq.abiEpoch = 2;
    compatReq.schemaVersion = 3;
    compatReq.runtimeVersion = 4;
    compatReq.channel = SdkReleaseChannel::Stable;
    const SdkCompatibilityResult rCompat = NegotiateSdkCompatibility(policy, compatReq);
    Check(rCompat.classification == CompatibilityClassification::Compatible && rCompat.canLoadWithoutMigration &&
              !rCompat.requiresMigration && rCompat.flags == kCompatFlagNone,
          "C25 same major/minor patch-compatible request -> Compatible");

    // 3b. MigrationRequired: minor version jump within same major
    ConsumerSdkRequest minorReq = compatReq;
    minorReq.targetSdkVersion = SemVer{1, 1, 0};
    const SdkCompatibilityResult rMinor = NegotiateSdkCompatibility(policy, minorReq);
    Check(rMinor.classification == CompatibilityClassification::MigrationRequired && !rMinor.canLoadWithoutMigration &&
              rMinor.requiresMigration && (rMinor.flags & kCompatFlagMinorMigrationNeeded) != 0u,
          "C25 older minor SDK target -> MigrationRequired");

    // 3c. MigrationRequired: older still-supported schema version
    ConsumerSdkRequest oldSchemaReq = compatReq;
    oldSchemaReq.schemaVersion = 2;
    const SdkCompatibilityResult rSchemaMig = NegotiateSdkCompatibility(policy, oldSchemaReq);
    Check(rSchemaMig.classification == CompatibilityClassification::MigrationRequired &&
              (rSchemaMig.flags & kCompatFlagSchemaMigrationNeeded) != 0u,
          "C25 older supported schema version -> MigrationRequired");

    // 3d. BreakingUpgrade: major mismatch, consumer newer than SDK, ABI epoch mismatch, runtime/engine too old, schema out of range
    ConsumerSdkRequest majorReq = compatReq;
    majorReq.targetSdkVersion = SemVer{2, 0, 0};
    const SdkCompatibilityResult rMajor = NegotiateSdkCompatibility(policy, majorReq);
    Check(rMajor.classification == CompatibilityClassification::BreakingUpgrade &&
              (rMajor.flags & kCompatFlagMajorMismatch) != 0u,
          "C25 major mismatch -> BreakingUpgrade");

    ConsumerSdkRequest newerReq = compatReq;
    newerReq.targetSdkVersion = SemVer{1, 3, 0};
    const SdkCompatibilityResult rNewer = NegotiateSdkCompatibility(policy, newerReq);
    Check(rNewer.classification == CompatibilityClassification::BreakingUpgrade &&
              (rNewer.flags & kCompatFlagConsumerNewerThanSdk) != 0u,
          "C25 consumer newer than SDK -> BreakingUpgrade");

    ConsumerSdkRequest badAbiReq = compatReq;
    badAbiReq.abiEpoch = 1;
    const SdkCompatibilityResult rBadAbi = NegotiateSdkCompatibility(policy, badAbiReq);
    Check(rBadAbi.classification == CompatibilityClassification::BreakingUpgrade &&
              (rBadAbi.flags & kCompatFlagAbiEpochMismatch) != 0u,
          "C25 ABI epoch mismatch -> BreakingUpgrade");

    ConsumerSdkRequest oldEngineReq = compatReq;
    oldEngineReq.engineVersion = SemVer{1, 0, 9};
    oldEngineReq.runtimeVersion = 2;
    const SdkCompatibilityResult rOldEngine = NegotiateSdkCompatibility(policy, oldEngineReq);
    Check(rOldEngine.classification == CompatibilityClassification::BreakingUpgrade &&
              (rOldEngine.flags & kCompatFlagEngineTooOld) != 0u &&
              (rOldEngine.flags & kCompatFlagRuntimeTooOld) != 0u,
          "C25 engine & runtime below minimum -> BreakingUpgrade");

    ConsumerSdkRequest badSchemaReq = compatReq;
    badSchemaReq.schemaVersion = 1;
    const SdkCompatibilityResult rBadSchema = NegotiateSdkCompatibility(policy, badSchemaReq);
    Check(rBadSchema.classification == CompatibilityClassification::BreakingUpgrade &&
              (rBadSchema.flags & kCompatFlagSchemaEpochMismatch) != 0u,
          "C25 schema below minSupported -> BreakingUpgrade");

    // 3e. UnsupportedChannel: preview disallowed by policy & deprecated channel
    ConsumerSdkRequest previewReq = compatReq;
    previewReq.channel = SdkReleaseChannel::Preview;
    const SdkCompatibilityResult rPreview = NegotiateSdkCompatibility(policy, previewReq);
    Check(rPreview.classification == CompatibilityClassification::UnsupportedChannel &&
              (rPreview.flags & kCompatFlagUnsupportedChannel) != 0u,
          "C25 preview channel disallowed -> UnsupportedChannel");

    ConsumerSdkRequest depReq = compatReq;
    depReq.channel = SdkReleaseChannel::Deprecated;
    const SdkCompatibilityResult rDep = NegotiateSdkCompatibility(policy, depReq);
    Check(rDep.classification == CompatibilityClassification::UnsupportedChannel &&
              (rDep.flags & kCompatFlagChannelDeprecated) != 0u,
          "C25 deprecated channel -> UnsupportedChannel");

    // 4. PlatformTarget::OHOS = 5 placeholder remains untouched and explicitly unsupported
    static_assert(static_cast<uint8_t>(PlatformTarget::OHOS) == 5u, "OHOS wire ID must remain 5");
    Check(PlatformTargetToSdkBit(PlatformTarget::OHOS) == kSdkPlatformNone &&
              PlatformTargetToSdkBit(PlatformTarget::MinigameWx) == kSdkPlatformNone &&
              PlatformTargetToSdkBit(PlatformTarget::MinigameTt) == kSdkPlatformNone &&
              PlatformTargetToSdkBit(PlatformTarget::Web) == kSdkPlatformWeb &&
              PlatformTargetToSdkBit(PlatformTarget::Windows) == kSdkPlatformWindows &&
              PlatformTargetToSdkBit(PlatformTarget::Android) == kSdkPlatformAndroid &&
              PlatformTargetToSdkBit(PlatformTarget::IOS) == kSdkPlatformIOS,
          "C25 retired OHOS/minigame map to 0 while formal four platforms map cleanly");

    // 5. External consumer package manifest verification
    ConsumerManifestRequirements reqs{};
    reqs.installedSdkVersion = SemVer{0, 1, 0};
    reqs.sdkAbiEpoch = 1;
    reqs.minSupportedSchemaVersion = 1;
    reqs.maxSupportedSchemaVersion = 1;
    reqs.allowedChannelMask = kSdkChannelDefaultAllowed;
    reqs.requiredPlatformMask = kSdkPlatformWeb | kSdkPlatformWindows;
    reqs.supportedPlatformMask = kSdkPlatformFormalFourMask | kSdkPlatformHeadless;

    ExternalConsumerManifest validManifest{};
    validManifest.packageId = "com.partner.starfall";
    validManifest.consumerVersion = "1.0.0";
    validManifest.supportedSdkRange = SemVerRange{SemVer{0, 1, 0}, SemVer{0, 2, 0}, true};
    validManifest.abiEpoch = 1;
    validManifest.schemaVersion = 1;
    validManifest.channel = SdkReleaseChannel::Stable;
    validManifest.declaredPlatformMask = kSdkPlatformFormalFourMask;
    validManifest.primaryTarget = PlatformTarget::Web;
    validManifest.contentDigest = MakeDigest(kLogicDigestA);
    validManifest.publicHeadersDigest = MakeDigest(kShellDigest);
    validManifest.templatesDigest = MakeDigest(kDerivedDigest);
    validManifest.requireHeaderAndTemplateDigests = true;

    const ConsumerManifestVerificationResult vOk = VerifyExternalConsumerManifest(validManifest, reqs);
    Check(vOk.valid && vOk.primaryError == ConsumerManifestError::None && vOk.errorFlags == kConsumerErrNone,
          "C25 valid external consumer manifest accepted");

    // 5a. Out-of-range SDK version rejected
    ExternalConsumerManifest outOfRange = validManifest;
    outOfRange.supportedSdkRange = SemVerRange{SemVer{0, 2, 0}, SemVer{0, 3, 0}, true};
    const ConsumerManifestVerificationResult vRange = VerifyExternalConsumerManifest(outOfRange, reqs);
    Check(!vRange.valid && vRange.primaryError == ConsumerManifestError::SdkVersionOutOfRange,
          "C25 external consumer manifest SDK range mismatch rejected");

    // 5b. Retired PlatformTarget::OHOS rejected
    ExternalConsumerManifest ohosManifest = validManifest;
    ohosManifest.primaryTarget = PlatformTarget::OHOS;
    const ConsumerManifestVerificationResult vOhos = VerifyExternalConsumerManifest(ohosManifest, reqs);
    Check(!vOhos.valid && vOhos.primaryError == ConsumerManifestError::UnsupportedPlatformRequested,
          "C25 external consumer manifest targeting retired OHOS rejected");

    // 5c. Missing required platform target (missing Windows) rejected with exact missing mask
    ExternalConsumerManifest missingWin = validManifest;
    missingWin.declaredPlatformMask = kSdkPlatformWeb;
    const ConsumerManifestVerificationResult vMissingWin = VerifyExternalConsumerManifest(missingWin, reqs);
    Check(!vMissingWin.valid && vMissingWin.primaryError == ConsumerManifestError::MissingRequiredPlatforms &&
              vMissingWin.missingPlatformMask == kSdkPlatformWindows,
          "C25 external consumer manifest missing required platform reports missingPlatformMask");

    // 5d. Missing content digest and missing header/template digests rejected
    ExternalConsumerManifest noDigest = validManifest;
    noDigest.contentDigest = Digest32{};
    const ConsumerManifestVerificationResult vNoDigest = VerifyExternalConsumerManifest(noDigest, reqs);
    Check(!vNoDigest.valid && vNoDigest.primaryError == ConsumerManifestError::MissingContentDigest,
          "C25 external consumer manifest missing contentDigest rejected");

    ExternalConsumerManifest noHdrDigest = validManifest;
    noHdrDigest.publicHeadersDigest = Digest32{};
    noHdrDigest.templatesDigest = Digest32{};
    const ConsumerManifestVerificationResult vNoHdr = VerifyExternalConsumerManifest(noHdrDigest, reqs);
    Check(!vNoHdr.valid && (vNoHdr.errorFlags & kConsumerErrMissingHeaderDigest) != 0u &&
              (vNoHdr.errorFlags & kConsumerErrMissingTemplateDigest) != 0u,
          "C25 external consumer manifest missing header/template digests rejected");

    // 5e. Traversal packageId & ABI mismatch rejected
    ExternalConsumerManifest badId = validManifest;
    badId.packageId = "../escape";
    badId.abiEpoch = 99;
    const ConsumerManifestVerificationResult vBadId = VerifyExternalConsumerManifest(badId, reqs);
    Check(!vBadId.valid && vBadId.primaryError == ConsumerManifestError::InvalidPackageId &&
              (vBadId.errorFlags & kConsumerErrAbiEpochMismatch) != 0u,
          "C25 external consumer manifest invalid packageId & ABI mismatch rejected");
}

} // namespace

int main() {
    HeapAllocator allocator;
    TestGroup1CryptoVectors();
    TestGroup2Rel01ComplianceAndPolicy();
    TestGroup3Rel02PairedCommitAndRecovery();
    TestGroup4Rel03PlatformExtensionIsolation();
    TestGroup5Rel04ReleaseChecklistGate();
    TestGroup6SdkCompatibilityAndConsumerManifest();

    const size_t leaks = allocator.ActiveCount() + allocator.ActiveBytes();
    printf("NOVA_PACKAGING_TESTS tag=%s groups=6 checks=%d failures=%d leaks=%zu\n",
           PackagingVersionTag(), g_checks, g_failures, leaks);
    return (g_failures == 0 && leaks == 0) ? 0 : 1;
}
