#include "update_policy.hpp"

#include <string.h>

namespace nova::pkg {

namespace {

inline constexpr size_t kCanonicalScratchCapacity = 4096;

class ByteWriter {
public:
    ByteWriter(uint8_t* buffer, size_t capacity) noexcept : m_buffer(buffer), m_capacity(capacity) {}

    [[nodiscard]] bool WriteU8(uint8_t value) noexcept {
        if (m_offset >= m_capacity) {
            return false;
        }
        m_buffer[m_offset++] = value;
        return true;
    }

    [[nodiscard]] bool WriteU32(uint32_t value) noexcept {
        if (m_capacity - m_offset < 4u) {
            return false;
        }
        m_buffer[m_offset++] = static_cast<uint8_t>(value & 0xffu);
        m_buffer[m_offset++] = static_cast<uint8_t>((value >> 8u) & 0xffu);
        m_buffer[m_offset++] = static_cast<uint8_t>((value >> 16u) & 0xffu);
        m_buffer[m_offset++] = static_cast<uint8_t>((value >> 24u) & 0xffu);
        return true;
    }

    [[nodiscard]] bool WriteU64(uint64_t value) noexcept {
        if (m_capacity - m_offset < 8u) {
            return false;
        }
        for (uint32_t i = 0; i < 8; ++i) {
            m_buffer[m_offset++] = static_cast<uint8_t>((value >> (i * 8u)) & 0xffu);
        }
        return true;
    }

    [[nodiscard]] bool WriteBytes(const uint8_t* data, size_t size) noexcept {
        if (size > m_capacity - m_offset) {
            return false;
        }
        if (size > 0) {
            memcpy(m_buffer + m_offset, data, size);
            m_offset += size;
        }
        return true;
    }

    [[nodiscard]] bool WriteString(StringView text) noexcept {
        if (!WriteU32(static_cast<uint32_t>(text.Size()))) {
            return false;
        }
        return WriteBytes(reinterpret_cast<const uint8_t*>(text.Data()), text.Size());
    }

    [[nodiscard]] size_t Written() const noexcept { return m_offset; }

private:
    uint8_t* m_buffer = nullptr;
    size_t m_capacity = 0;
    size_t m_offset = 0;
};

[[nodiscard]] bool HasPrefix(Span<const uint8_t> data, const uint8_t* prefix, size_t len) noexcept {
    if (data.Size() < len) {
        return false;
    }
    return memcmp(data.Data(), prefix, len) == 0;
}

[[nodiscard]] bool ContainsToken(Span<const uint8_t> data, const char* token) noexcept {
    const size_t tokenLen = strlen(token);
    if (tokenLen == 0 || data.Size() < tokenLen) {
        return false;
    }
    const size_t limit = data.Size() - tokenLen;
    for (size_t i = 0; i <= limit; ++i) {
        if (memcmp(data.Data() + i, token, tokenLen) == 0) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool IsExecutableExtension(StringView path) noexcept {
    return path.EndsWith(".das") || path.EndsWith(".wasm") || path.EndsWith(".so") || path.EndsWith(".dll") ||
           path.EndsWith(".dylib") || path.EndsWith(".exe") || path.EndsWith(".js") || path.EndsWith(".nvbc");
}

} // namespace

uint32_t DefaultAllowedRepresentations(FeatureProfileId profile, PlatformTarget platform) noexcept {
    if (!IsSupportedDistributionPlatform(platform)) {
        return 0u;
    }
    // Strictly enforce platform policies (e.g. iOS disallows JIT / unsigned dynamic libs).
    switch (profile) {
        case FeatureProfileId::DevDesktop:
            if (platform == PlatformTarget::IOS) {
                return kRepDataOnly | kRepStaticAotOnly;
            }
            return kRepDataOnly | kRepStaticAotOnly | kRepSourceScript | kRepSerializedProgram | kRepWasmModule;
        case FeatureProfileId::Release2DWebStatic:
            return kRepDataOnly | kRepStaticAotOnly;
        case FeatureProfileId::Release2DWebSource:
            if (platform == PlatformTarget::IOS) {
                return kRepDataOnly | kRepStaticAotOnly;
            }
            return kRepDataOnly | kRepStaticAotOnly | kRepSourceScript;
        case FeatureProfileId::Experiment2DSerialized:
            if (platform == PlatformTarget::IOS) {
                return kRepDataOnly | kRepStaticAotOnly;
            }
            return kRepDataOnly | kRepStaticAotOnly | kRepSerializedProgram;
        case FeatureProfileId::Release2DMobile:
            return kRepDataOnly | kRepStaticAotOnly;
        case FeatureProfileId::OfflineHeadless:
            return kRepDataOnly | kRepStaticAotOnly;
    }
    return kRepDataOnly;
}

ExecutableMagicKind DetectExecutableMagic(Span<const uint8_t> payloadBytes) noexcept {
    if (payloadBytes.IsEmpty()) {
        return ExecutableMagicKind::None;
    }
    static constexpr uint8_t kPe[2] = {'M', 'Z'};
    static constexpr uint8_t kElf[4] = {0x7fu, 'E', 'L', 'F'};
    static constexpr uint8_t kWasm[4] = {0x00u, 'a', 's', 'm'};
    static constexpr uint8_t kMachOBe32[4] = {0xfeu, 0xedu, 0xfau, 0xceu};
    static constexpr uint8_t kMachOLe32[4] = {0xceu, 0xfau, 0xedu, 0xfeu};
    static constexpr uint8_t kMachOLe64[4] = {0xcfu, 0xfau, 0xedu, 0xfeu};
    static constexpr uint8_t kMachOFat[4] = {0xcau, 0xfeu, 0xbau, 0xbeu};
    static constexpr uint8_t kShebang[2] = {'#', '!'};
    static constexpr uint8_t kNvbc[4] = {'N', 'V', 'B', 'C'};
    static constexpr uint8_t kDasb[4] = {'D', 'A', 'S', 'B'};

    if (HasPrefix(payloadBytes, kPe, sizeof(kPe))) {
        return ExecutableMagicKind::PeExecutable;
    }
    if (HasPrefix(payloadBytes, kElf, sizeof(kElf))) {
        return ExecutableMagicKind::ElfBinary;
    }
    if (HasPrefix(payloadBytes, kWasm, sizeof(kWasm))) {
        return ExecutableMagicKind::WasmModule;
    }
    if (HasPrefix(payloadBytes, kMachOBe32, 4) || HasPrefix(payloadBytes, kMachOLe32, 4) ||
        HasPrefix(payloadBytes, kMachOLe64, 4) || HasPrefix(payloadBytes, kMachOFat, 4)) {
        return ExecutableMagicKind::MachOBinary;
    }
    if (HasPrefix(payloadBytes, kShebang, sizeof(kShebang))) {
        return ExecutableMagicKind::ScriptShebang;
    }
    if (HasPrefix(payloadBytes, kNvbc, sizeof(kNvbc)) || HasPrefix(payloadBytes, kDasb, sizeof(kDasb))) {
        return ExecutableMagicKind::NovaBytecode;
    }
    // Detect disguised daScript or JS executable snippets hiding inside data extensions.
    if (ContainsToken(payloadBytes, "options ") || ContainsToken(payloadBytes, "[export]") ||
        (ContainsToken(payloadBytes, "def ") && ContainsToken(payloadBytes, "return ")) ||
        ContainsToken(payloadBytes, "function(") || ContainsToken(payloadBytes, "eval(")) {
        return ExecutableMagicKind::DaScriptSource;
    }
    return ExecutableMagicKind::None;
}

bool CanonicalizeManifestForSigning(const UpdateManifest& manifest,
                                    uint8_t* outBuffer,
                                    size_t outCapacity,
                                    size_t& outWritten) noexcept {
    if (outBuffer == nullptr || manifest.itemCount > kMaxManifestItems) {
        return false;
    }
    ByteWriter writer(outBuffer, outCapacity);
    static constexpr uint8_t kDomain[8] = {'N', 'O', 'V', 'A', 'U', 'P', 'D', '1'};
    if (!writer.WriteBytes(kDomain, sizeof(kDomain)) ||
        !writer.WriteString(manifest.gameId) ||
        !writer.WriteString(manifest.channel) ||
        !writer.WriteU8(static_cast<uint8_t>(manifest.platform)) ||
        !writer.WriteString(manifest.abi) ||
        !writer.WriteU32(manifest.engineAbiVersion) ||
        !writer.WriteU32(manifest.minRuntimeVersion) ||
        !writer.WriteU64(manifest.schemaHash) ||
        !writer.WriteU64(manifest.featureHash) ||
        !writer.WriteU32(manifest.contentVersion) ||
        !writer.WriteU32(manifest.securityVersion) ||
        !writer.WriteU32(manifest.minSecurityVersionFloor) ||
        !writer.WriteU8(static_cast<uint8_t>(manifest.updateKind)) ||
        !writer.WriteU32(manifest.requiredRepresentationBit) ||
        !writer.WriteBytes(manifest.shellDigest.bytes, kSha256Size) ||
        !writer.WriteBytes(manifest.logicContentDigest.bytes, kSha256Size) ||
        !writer.WriteBytes(manifest.derivedDigest.bytes, kSha256Size) ||
        !writer.WriteU32(static_cast<uint32_t>(manifest.itemCount))) {
        return false;
    }
    for (size_t i = 0; i < manifest.itemCount; ++i) {
        const UpdatePayloadItem& item = manifest.items[i];
        if (!writer.WriteString(item.path) ||
            !writer.WriteU8(static_cast<uint8_t>(item.declaredKind)) ||
            !writer.WriteU32(item.representationBit) ||
            !writer.WriteU64(item.sizeBytes) ||
            !writer.WriteBytes(item.sha256.bytes, kSha256Size)) {
            return false;
        }
    }
    outWritten = writer.Written();
    return true;
}

UpdateVerificationReport VerifyContentUpdate(const ShellCapabilities& capabilities,
                                             const ReleaseKeyRing& keyRing,
                                             const UpdateManifest& manifest,
                                             Span<const UpdatePayloadData> payloads) noexcept {
    UpdateVerificationReport report{};
    report.effectiveMinSecurityVersion = capabilities.minSecurityVersion;

    // 0. Reject retired / unsupported distribution platforms (ADR-0020: minigames & Windows player packages).
    if (!IsSupportedDistributionPlatform(capabilities.platform) ||
        !IsSupportedDistributionPlatform(manifest.platform)) {
        report.reason = VerifyRejectionReason::UnsupportedPlatform;
        return report;
    }

    if (manifest.itemCount == 0 || manifest.itemCount > kMaxManifestItems) {
        report.reason = VerifyRejectionReason::EmptyPayloadList;
        return report;
    }
    if (payloads.Size() != manifest.itemCount) {
        report.reason = VerifyRejectionReason::PayloadCountMismatch;
        return report;
    }

    // 1. Verify asymmetric Ed25519 signature over canonical manifest payload.
    uint8_t canonical[kCanonicalScratchCapacity]{};
    size_t canonicalLen = 0;
    if (!CanonicalizeManifestForSigning(manifest, canonical, sizeof(canonical), canonicalLen)) {
        report.reason = VerifyRejectionReason::InvalidArgument;
        return report;
    }
    const KeyVerifyStatus sigStatus =
        keyRing.VerifyDetached(manifest.keyId, Span<const uint8_t>(canonical, canonicalLen), manifest.signature);
    if (sigStatus == KeyVerifyStatus::UnknownKey) {
        report.reason = VerifyRejectionReason::UnknownKey;
        return report;
    }
    if (sigStatus == KeyVerifyStatus::KeyRevoked) {
        report.reason = VerifyRejectionReason::KeyRevoked;
        return report;
    }
    if (sigStatus != KeyVerifyStatus::Ok) {
        report.reason = VerifyRejectionReason::InvalidSignature;
        return report;
    }

    // 2. Check content revocation list.
    if (keyRing.IsContentRevoked(manifest.logicContentDigest) || keyRing.IsContentRevoked(manifest.derivedDigest)) {
        report.reason = VerifyRejectionReason::RevokedContent;
        return report;
    }

    // 3. Target, identity, ABI, schema, feature, and runtime compatibility checks.
    if (!manifest.gameId.Equals(capabilities.gameId)) {
        report.reason = VerifyRejectionReason::GameIdMismatch;
        return report;
    }
    if (!manifest.channel.Equals(capabilities.channel)) {
        report.reason = VerifyRejectionReason::ChannelMismatch;
        return report;
    }
    if (manifest.platform != capabilities.platform) {
        report.reason = VerifyRejectionReason::PlatformMismatch;
        return report;
    }
    if (!manifest.abi.Equals(capabilities.abi)) {
        report.reason = VerifyRejectionReason::AbiMismatch;
        return report;
    }
    if (manifest.engineAbiVersion != capabilities.engineAbiVersion) {
        report.reason = VerifyRejectionReason::EngineAbiMismatch;
        return report;
    }
    if (manifest.schemaHash != capabilities.schemaHash) {
        report.reason = VerifyRejectionReason::SchemaHashMismatch;
        return report;
    }
    if (manifest.featureHash != capabilities.featureHash) {
        report.reason = VerifyRejectionReason::FeatureHashMismatch;
        return report;
    }
    if (capabilities.runtimeVersion < manifest.minRuntimeVersion) {
        report.reason = VerifyRejectionReason::MinRuntimeUnsatisfied;
        return report;
    }

    // 4. Anti-downgrade: candidate cannot be below active MinSecurityVersion, nor lower the floor.
    if (manifest.securityVersion < capabilities.minSecurityVersion) {
        report.reason = VerifyRejectionReason::SecurityVersionDowngrade;
        return report;
    }
    report.effectiveMinSecurityVersion = manifest.minSecurityVersionFloor > capabilities.minSecurityVersion
                                             ? manifest.minSecurityVersionFloor
                                             : capabilities.minSecurityVersion;

    // 5. Enforce separation of DataContent vs ExecutableLogic and FeatureProfile x PlatformPolicy intersection.
    const uint32_t policyMask =
        capabilities.allowedRepresentationsMask & DefaultAllowedRepresentations(capabilities.featureProfile, capabilities.platform);

    if (manifest.updateKind == UpdateKind::ExecutableLogic) {
        if (!capabilities.allowRemoteLogicUpdate) {
            report.reason = VerifyRejectionReason::RemoteLogicDisallowed;
            return report;
        }
        if ((manifest.requiredRepresentationBit & policyMask) == 0 ||
            manifest.requiredRepresentationBit == kRepDataOnly) {
            report.reason = VerifyRejectionReason::UnsupportedRepresentation;
            return report;
        }
    } else {
        if (manifest.requiredRepresentationBit != kRepDataOnly) {
            report.reason = VerifyRejectionReason::UnsupportedRepresentation;
            return report;
        }
    }

    // 6. Verify each payload item: representation, spoofed extension/magic, byte length, and SHA-256 checksum.
    for (size_t i = 0; i < manifest.itemCount; ++i) {
        const UpdatePayloadItem& item = manifest.items[i];
        const Span<const uint8_t> data = payloads[i].bytes;

        if (item.declaredKind == UpdateKind::ExecutableLogic) {
            if (manifest.updateKind != UpdateKind::ExecutableLogic || !capabilities.allowRemoteLogicUpdate) {
                report.reason = VerifyRejectionReason::RemoteLogicDisallowed;
                report.failingItemIndex = i;
                return report;
            }
            if ((item.representationBit & policyMask) == 0 || item.representationBit == kRepDataOnly) {
                report.reason = VerifyRejectionReason::UnsupportedRepresentation;
                report.failingItemIndex = i;
                return report;
            }
        } else {
            // Data item must NEVER carry executable extensions or executable magic bytes.
            if (IsExecutableExtension(item.path)) {
                report.reason = VerifyRejectionReason::SpoofedExecutableExtension;
                report.failingItemIndex = i;
                return report;
            }
            const ExecutableMagicKind magic = DetectExecutableMagic(data);
            if (magic != ExecutableMagicKind::None) {
                report.reason = VerifyRejectionReason::SpoofedExecutableExtension;
                report.failingItemIndex = i;
                report.detectedMagic = magic;
                return report;
            }
        }

        if (data.Size() != item.sizeBytes) {
            report.reason = VerifyRejectionReason::PayloadSizeMismatch;
            report.failingItemIndex = i;
            return report;
        }
        const Digest32 actualHash = ComputeSha256(data);
        if (!actualHash.Equals(item.sha256)) {
            report.reason = VerifyRejectionReason::PayloadChecksumMismatch;
            report.failingItemIndex = i;
            return report;
        }
    }

    report.accepted = true;
    report.reason = VerifyRejectionReason::None;
    return report;
}

const char* VerifyRejectionReasonName(VerifyRejectionReason reason) noexcept {
    switch (reason) {
        case VerifyRejectionReason::None: return "None";
        case VerifyRejectionReason::InvalidArgument: return "InvalidArgument";
        case VerifyRejectionReason::UnknownKey: return "UnknownKey";
        case VerifyRejectionReason::KeyRevoked: return "KeyRevoked";
        case VerifyRejectionReason::InvalidSignature: return "InvalidSignature";
        case VerifyRejectionReason::RevokedContent: return "RevokedContent";
        case VerifyRejectionReason::GameIdMismatch: return "GameIdMismatch";
        case VerifyRejectionReason::ChannelMismatch: return "ChannelMismatch";
        case VerifyRejectionReason::PlatformMismatch: return "PlatformMismatch";
        case VerifyRejectionReason::AbiMismatch: return "AbiMismatch";
        case VerifyRejectionReason::EngineAbiMismatch: return "EngineAbiMismatch";
        case VerifyRejectionReason::SchemaHashMismatch: return "SchemaHashMismatch";
        case VerifyRejectionReason::FeatureHashMismatch: return "FeatureHashMismatch";
        case VerifyRejectionReason::MinRuntimeUnsatisfied: return "MinRuntimeUnsatisfied";
        case VerifyRejectionReason::SecurityVersionDowngrade: return "SecurityVersionDowngrade";
        case VerifyRejectionReason::RemoteLogicDisallowed: return "RemoteLogicDisallowed";
        case VerifyRejectionReason::UnsupportedRepresentation: return "UnsupportedRepresentation";
        case VerifyRejectionReason::SpoofedExecutableExtension: return "SpoofedExecutableExtension";
        case VerifyRejectionReason::EmptyPayloadList: return "EmptyPayloadList";
        case VerifyRejectionReason::PayloadCountMismatch: return "PayloadCountMismatch";
        case VerifyRejectionReason::PayloadSizeMismatch: return "PayloadSizeMismatch";
        case VerifyRejectionReason::PayloadChecksumMismatch: return "PayloadChecksumMismatch";
        case VerifyRejectionReason::UnsupportedPlatform: return "UnsupportedPlatform";
    }
    return "Unknown";
}

} // namespace nova::pkg
