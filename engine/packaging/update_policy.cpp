#include "update_policy.hpp"

#include <string.h>

namespace nova::pkg {

namespace {

inline constexpr size_t kCanonicalScratchCapacity = 4096;
inline constexpr size_t kMaxPackageItemPathBytes = 512;
// Remote ExecutableLogic updates may only carry dynamic script/program representations
// explicitly permitted by the profile x platform policy (NEVER StaticAotOnly, DataOnly, or NativeDynamicLib).
inline constexpr uint32_t kRemoteLogicRepMask = kRepSourceScript | kRepSerializedProgram | kRepWasmModule;

class StreamWriter {
public:
    StreamWriter(ByteSinkFn sink, void* sinkCtx, size_t maxBytes) noexcept
        : m_sink(sink), m_sinkCtx(sinkCtx), m_maxBytes(maxBytes) {}

    [[nodiscard]] bool WriteU8(uint8_t value) noexcept {
        return WriteBytes(&value, 1u);
    }

    [[nodiscard]] bool WriteU32(uint32_t value) noexcept {
        const uint8_t buf[4] = {
            static_cast<uint8_t>(value & 0xffu),
            static_cast<uint8_t>((value >> 8u) & 0xffu),
            static_cast<uint8_t>((value >> 16u) & 0xffu),
            static_cast<uint8_t>((value >> 24u) & 0xffu),
        };
        return WriteBytes(buf, sizeof(buf));
    }

    [[nodiscard]] bool WriteU64(uint64_t value) noexcept {
        uint8_t buf[8]{};
        for (uint32_t i = 0; i < 8; ++i) {
            buf[i] = static_cast<uint8_t>((value >> (i * 8u)) & 0xffu);
        }
        return WriteBytes(buf, sizeof(buf));
    }

    [[nodiscard]] bool WriteBytes(const uint8_t* data, size_t size) noexcept {
        if (size > m_maxBytes - m_written) {
            m_overflowed = true;
            return false;
        }
        if (size > 0) {
            if (data == nullptr || !m_sink(m_sinkCtx, data, size)) {
                return false;
            }
            m_written += size;
        }
        return true;
    }

    [[nodiscard]] bool WriteString(StringView text) noexcept {
        if (text.Size() > UINT32_MAX) {
            m_overflowed = true;
            return false;
        }
        if (!WriteU32(static_cast<uint32_t>(text.Size()))) {
            return false;
        }
        return WriteBytes(reinterpret_cast<const uint8_t*>(text.Data()), text.Size());
    }

    [[nodiscard]] size_t Written() const noexcept { return m_written; }
    [[nodiscard]] bool Overflowed() const noexcept { return m_overflowed; }

private:
    ByteSinkFn m_sink = nullptr;
    void* m_sinkCtx = nullptr;
    size_t m_maxBytes = 0;
    size_t m_written = 0;
    bool m_overflowed = false;
};

struct BufferSinkCtx {
    uint8_t* buffer = nullptr;
    size_t capacity = 0;
    size_t offset = 0;
};

bool BufferSinkAdapter(void* ctx, const uint8_t* data, size_t size) noexcept {
    auto* state = static_cast<BufferSinkCtx*>(ctx);
    if (size > state->capacity - state->offset) {
        return false;
    }
    if (size > 0) {
        memcpy(state->buffer + state->offset, data, size);
        state->offset += size;
    }
    return true;
}

bool StreamCanonicalManifest(const UpdateManifest& manifest,
                             ByteSinkFn sink,
                             void* sinkCtx,
                             size_t maxBytes,
                             size_t& outWritten,
                             bool& outOverflowed) noexcept {
    outWritten = 0;
    outOverflowed = false;
    if (sink == nullptr || manifest.itemCount > kMaxManifestItems) {
        return false;
    }
    StreamWriter writer(sink, sinkCtx, maxBytes);
    static constexpr uint8_t kDomain[8] = {'N', 'O', 'V', 'A', 'U', 'P', 'D', '1'};
    const bool headerOk =
        writer.WriteBytes(kDomain, sizeof(kDomain)) &&
        writer.WriteString(manifest.gameId) &&
        writer.WriteString(manifest.channel) &&
        writer.WriteU8(static_cast<uint8_t>(manifest.platform)) &&
        writer.WriteString(manifest.abi) &&
        writer.WriteU32(manifest.engineAbiVersion) &&
        writer.WriteU32(manifest.minRuntimeVersion) &&
        writer.WriteU64(manifest.schemaHash) &&
        writer.WriteU64(manifest.featureHash) &&
        writer.WriteU32(manifest.contentVersion) &&
        writer.WriteU32(manifest.securityVersion) &&
        writer.WriteU32(manifest.minSecurityVersionFloor) &&
        writer.WriteU8(static_cast<uint8_t>(manifest.updateKind)) &&
        writer.WriteU32(manifest.requiredRepresentationBit) &&
        writer.WriteBytes(manifest.shellDigest.bytes, kSha256Size) &&
        writer.WriteBytes(manifest.logicContentDigest.bytes, kSha256Size) &&
        writer.WriteBytes(manifest.derivedDigest.bytes, kSha256Size) &&
        writer.WriteU32(static_cast<uint32_t>(manifest.itemCount));
    if (!headerOk) {
        outOverflowed = writer.Overflowed();
        return false;
    }
    for (size_t i = 0; i < manifest.itemCount; ++i) {
        const UpdatePayloadItem& item = manifest.items[i];
        if (!writer.WriteString(item.path) ||
            !writer.WriteU8(static_cast<uint8_t>(item.declaredKind)) ||
            !writer.WriteU32(item.representationBit) ||
            !writer.WriteU64(item.sizeBytes) ||
            !writer.WriteBytes(item.sha256.bytes, kSha256Size)) {
            outOverflowed = writer.Overflowed();
            return false;
        }
    }
    outWritten = writer.Written();
    return true;
}

struct ManifestFeedCtx {
    const UpdateManifest* manifest = nullptr;
    bool overflowed = false;
};

bool FeedCanonicalManifest(void* userCtx, ByteSinkFn sink, void* sinkCtx) noexcept {
    auto* ctx = static_cast<ManifestFeedCtx*>(userCtx);
    size_t written = 0;
    return StreamCanonicalManifest(*ctx->manifest, sink, sinkCtx, kCanonicalScratchCapacity, written, ctx->overflowed);
}

[[nodiscard]] bool IsSingleBit(uint32_t value) noexcept {
    return value != 0u && (value & (value - 1u)) == 0u;
}

[[nodiscard]] bool IsValidUpdateKind(UpdateKind kind) noexcept {
    return kind == UpdateKind::DataContent || kind == UpdateKind::ExecutableLogic;
}

[[nodiscard]] char AsciiLower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

[[nodiscard]] bool EndsWithAsciiIgnoreCase(StringView text, const char* suffix) noexcept {
    const size_t suffixLen = strlen(suffix);
    if (text.Size() < suffixLen || text.Data() == nullptr) {
        return false;
    }
    const size_t start = text.Size() - suffixLen;
    for (size_t i = 0; i < suffixLen; ++i) {
        if (AsciiLower(text[start + i]) != AsciiLower(suffix[i])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool EqualsAsciiIgnoreCase(StringView lhs, StringView rhs) noexcept {
    if (lhs.Size() != rhs.Size()) {
        return false;
    }
    if (lhs.IsEmpty()) {
        return true;
    }
    if (lhs.Data() == nullptr || rhs.Data() == nullptr) {
        return false;
    }
    for (size_t i = 0; i < lhs.Size(); ++i) {
        if (AsciiLower(lhs[i]) != AsciiLower(rhs[i])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool IsSafePackageItemPath(StringView path) noexcept {
    if (path.IsEmpty() || path.Data() == nullptr || path.Size() > kMaxPackageItemPathBytes) {
        return false;
    }
    if (path[0] == '/' || path[path.Size() - 1u] == '/') {
        return false;
    }
    size_t segStart = 0;
    for (size_t i = 0; i <= path.Size(); ++i) {
        const bool atEnd = (i == path.Size());
        const char ch = atEnd ? '/' : path[i];
        if (!atEnd) {
            const unsigned char uch = static_cast<unsigned char>(ch);
            if (uch < 0x20u || uch == 0x7fu || ch == '\\' || ch == ':') {
                return false;
            }
        }
        if (ch == '/') {
            const size_t segLen = i - segStart;
            if (segLen == 0u) {
                return false;
            }
            if ((segLen == 1u && path[segStart] == '.') ||
                (segLen == 2u && path[segStart] == '.' && path[segStart + 1u] == '.')) {
                return false;
            }
            // Reject trailing '.' or ' ' on any segment to close Windows extension-stripping spoofing.
            const char lastCh = path[i - 1u];
            if (lastCh == '.' || lastCh == ' ') {
                return false;
            }
            segStart = i + 1u;
        }
    }
    return true;
}

[[nodiscard]] bool HasPrefix(Span<const uint8_t> data, const uint8_t* prefix, size_t len) noexcept {
    if (len == 0) {
        return true;
    }
    if (data.Data() == nullptr || prefix == nullptr || data.Size() < len) {
        return false;
    }
    return memcmp(data.Data(), prefix, len) == 0;
}

[[nodiscard]] bool ContainsToken(Span<const uint8_t> data, const char* token) noexcept {
    if (token == nullptr || data.Data() == nullptr) {
        return false;
    }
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
    return EndsWithAsciiIgnoreCase(path, ".das") || EndsWithAsciiIgnoreCase(path, ".dasb") ||
           EndsWithAsciiIgnoreCase(path, ".wasm") || EndsWithAsciiIgnoreCase(path, ".so") ||
           EndsWithAsciiIgnoreCase(path, ".dll") || EndsWithAsciiIgnoreCase(path, ".dylib") ||
           EndsWithAsciiIgnoreCase(path, ".framework") || EndsWithAsciiIgnoreCase(path, ".exe") ||
           EndsWithAsciiIgnoreCase(path, ".js") || EndsWithAsciiIgnoreCase(path, ".mjs") ||
           EndsWithAsciiIgnoreCase(path, ".cjs") || EndsWithAsciiIgnoreCase(path, ".nvbc") ||
           EndsWithAsciiIgnoreCase(path, ".nvprog") || EndsWithAsciiIgnoreCase(path, ".bat") ||
           EndsWithAsciiIgnoreCase(path, ".cmd") || EndsWithAsciiIgnoreCase(path, ".ps1") ||
           EndsWithAsciiIgnoreCase(path, ".sh") || EndsWithAsciiIgnoreCase(path, ".dex");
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
    // Fail closed on unknown FeatureProfileId enum values.
    return 0u;
}

ExecutableMagicKind DetectExecutableMagic(Span<const uint8_t> payloadBytes) noexcept {
    if (payloadBytes.IsEmpty() || payloadBytes.Data() == nullptr) {
        return ExecutableMagicKind::None;
    }
    static constexpr uint8_t kPe[2] = {'M', 'Z'};
    static constexpr uint8_t kElf[4] = {0x7fu, 'E', 'L', 'F'};
    static constexpr uint8_t kWasm[4] = {0x00u, 'a', 's', 'm'};
    static constexpr uint8_t kMachOBe32[4] = {0xfeu, 0xedu, 0xfau, 0xceu};
    static constexpr uint8_t kMachOLe32[4] = {0xceu, 0xfau, 0xedu, 0xfeu};
    static constexpr uint8_t kMachOBe64[4] = {0xfeu, 0xedu, 0xfau, 0xcfu};
    static constexpr uint8_t kMachOLe64[4] = {0xcfu, 0xfau, 0xedu, 0xfeu};
    static constexpr uint8_t kMachOFatBe32[4] = {0xcau, 0xfeu, 0xbau, 0xbeu};
    static constexpr uint8_t kMachOFatLe32[4] = {0xbeu, 0xbau, 0xfeu, 0xcau};
    static constexpr uint8_t kMachOFatBe64[4] = {0xcau, 0xfeu, 0xbau, 0xbfu};
    static constexpr uint8_t kMachOFatLe64[4] = {0xbfu, 0xbau, 0xfeu, 0xcau};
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
        HasPrefix(payloadBytes, kMachOBe64, 4) || HasPrefix(payloadBytes, kMachOLe64, 4) ||
        HasPrefix(payloadBytes, kMachOFatBe32, 4) || HasPrefix(payloadBytes, kMachOFatLe32, 4) ||
        HasPrefix(payloadBytes, kMachOFatBe64, 4) || HasPrefix(payloadBytes, kMachOFatLe64, 4)) {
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
    outWritten = 0;
    if (outBuffer == nullptr || manifest.itemCount > kMaxManifestItems) {
        return false;
    }
    BufferSinkCtx sinkCtx{outBuffer, outCapacity, 0u};
    bool overflowed = false;
    return StreamCanonicalManifest(manifest, &BufferSinkAdapter, &sinkCtx, outCapacity, outWritten, overflowed);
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

    // 1. Verify asymmetric Ed25519 signature over canonical manifest payload (streaming, zero large stack buffer).
    ManifestFeedCtx feedCtx{&manifest, false};
    uint32_t keyMinSecurityVersion = 0u;
    const KeyVerifyStatus sigStatus = keyRing.VerifyDetachedFed(
        manifest.keyId, manifest.signature, &FeedCanonicalManifest, &feedCtx, &keyMinSecurityVersion);
    if (feedCtx.overflowed) {
        report.reason = VerifyRejectionReason::InvalidArgument;
        return report;
    }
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
    // Fail closed on empty or NUL-containing identity strings and zeroed engine ABI versions.
    if (capabilities.gameId.IsEmpty() || manifest.gameId.IsEmpty() ||
        capabilities.gameId.ContainsEmbeddedNul() || manifest.gameId.ContainsEmbeddedNul() ||
        !manifest.gameId.Equals(capabilities.gameId)) {
        report.reason = VerifyRejectionReason::GameIdMismatch;
        return report;
    }
    if (capabilities.channel.IsEmpty() || manifest.channel.IsEmpty() ||
        capabilities.channel.ContainsEmbeddedNul() || manifest.channel.ContainsEmbeddedNul() ||
        !manifest.channel.Equals(capabilities.channel)) {
        report.reason = VerifyRejectionReason::ChannelMismatch;
        return report;
    }
    if (manifest.platform != capabilities.platform) {
        report.reason = VerifyRejectionReason::PlatformMismatch;
        return report;
    }
    if (capabilities.abi.IsEmpty() || manifest.abi.IsEmpty() ||
        capabilities.abi.ContainsEmbeddedNul() || manifest.abi.ContainsEmbeddedNul() ||
        !manifest.abi.Equals(capabilities.abi)) {
        report.reason = VerifyRejectionReason::AbiMismatch;
        return report;
    }
    if (capabilities.engineAbiVersion == 0u || manifest.engineAbiVersion == 0u ||
        manifest.engineAbiVersion != capabilities.engineAbiVersion) {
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

    // 4. Anti-downgrade: candidate cannot be 0 or below active MinSecurityVersion or signing key's floor.
    const uint32_t capFloor = capabilities.minSecurityVersion > 1u ? capabilities.minSecurityVersion : 1u;
    const uint32_t requiredFloor = keyMinSecurityVersion > capFloor ? keyMinSecurityVersion : capFloor;
    report.effectiveMinSecurityVersion = requiredFloor;
    if (manifest.securityVersion == 0u || manifest.securityVersion < requiredFloor) {
        report.reason = VerifyRejectionReason::SecurityVersionDowngrade;
        return report;
    }
    report.effectiveMinSecurityVersion =
        manifest.minSecurityVersionFloor > requiredFloor ? manifest.minSecurityVersionFloor : requiredFloor;

    // 5. Enforce separation of DataContent vs ExecutableLogic and FeatureProfile x PlatformPolicy intersection.
    if (!IsValidUpdateKind(manifest.updateKind)) {
        report.reason = VerifyRejectionReason::InvalidArgument;
        return report;
    }
    const uint32_t policyMask =
        capabilities.allowedRepresentationsMask & DefaultAllowedRepresentations(capabilities.featureProfile, capabilities.platform);
    const uint32_t allowedRemoteLogicMask = policyMask & kRemoteLogicRepMask;

    if (manifest.updateKind == UpdateKind::ExecutableLogic) {
        if (!capabilities.allowRemoteLogicUpdate) {
            report.reason = VerifyRejectionReason::RemoteLogicDisallowed;
            return report;
        }
        if (!IsSingleBit(manifest.requiredRepresentationBit) ||
            (manifest.requiredRepresentationBit & ~allowedRemoteLogicMask) != 0u) {
            report.reason = VerifyRejectionReason::UnsupportedRepresentation;
            return report;
        }
    } else {
        if (manifest.requiredRepresentationBit != kRepDataOnly) {
            report.reason = VerifyRejectionReason::UnsupportedRepresentation;
            return report;
        }
    }

    // 6. Verify each payload item: safe unique path, representation, spoofed extension/magic, byte length, and SHA-256.
    for (size_t i = 0; i < manifest.itemCount; ++i) {
        const UpdatePayloadItem& item = manifest.items[i];
        const Span<const uint8_t> data = payloads[i].bytes;

        if (!IsValidUpdateKind(item.declaredKind) || !IsSafePackageItemPath(item.path)) {
            report.reason = VerifyRejectionReason::InvalidArgument;
            report.failingItemIndex = i;
            return report;
        }
        for (size_t j = 0; j < i; ++j) {
            if (EqualsAsciiIgnoreCase(item.path, manifest.items[j].path)) {
                report.reason = VerifyRejectionReason::InvalidArgument;
                report.failingItemIndex = i;
                return report;
            }
        }

        if (item.declaredKind == UpdateKind::ExecutableLogic) {
            if (manifest.updateKind != UpdateKind::ExecutableLogic || !capabilities.allowRemoteLogicUpdate) {
                report.reason = VerifyRejectionReason::RemoteLogicDisallowed;
                report.failingItemIndex = i;
                return report;
            }
            if (!IsSingleBit(item.representationBit) ||
                (item.representationBit & ~allowedRemoteLogicMask) != 0u ||
                item.representationBit != manifest.requiredRepresentationBit) {
                report.reason = VerifyRejectionReason::UnsupportedRepresentation;
                report.failingItemIndex = i;
                return report;
            }
        } else {
            if (item.representationBit != kRepDataOnly) {
                report.reason = VerifyRejectionReason::UnsupportedRepresentation;
                report.failingItemIndex = i;
                return report;
            }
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
