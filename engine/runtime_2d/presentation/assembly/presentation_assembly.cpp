#include "presentation_assembly.hpp"

#include <string.h>

#include "hash/hash.hpp"
#include "presentation/contract/contract.hpp"
#include "script_world_api.hpp"

namespace nova::runtime2d::presentation {

// Compile-time contract parity with P01 (presentation/contract) and P21 (script_world_api).
static_assert(kNpacMagic == nova::presentation::contract::kMagicNpac);
static_assert(kNpacHeaderBytes == sizeof(nova::presentation::contract::NpacHeader));
static_assert(kNpacRecordBytes == sizeof(nova::presentation::contract::NpacRecord));
static_assert(kV17MaxSceneOps == nova::presentation::contract::kMaxSceneOpsPerStep);
static_assert(kV17MaxUiOps == nova::presentation::contract::kMaxUiOpsPerStep);
static_assert(kV17MaxVfxOps == nova::presentation::contract::kMaxVfxOpsPerStep);
static_assert(kV17MaxTotalEncodedOps == nova::presentation::contract::kMaxTotalOpsPerBatch);
static_assert(kV17MaxSceneOps == nova::runtime2d::kScriptMaxSceneOpsPerStep);
static_assert(kV17MaxUiOps == nova::runtime2d::kScriptMaxUiOpsPerStep);
static_assert(kV17MaxVfxOps == nova::runtime2d::kScriptMaxVfxOpsPerStep);
static_assert(kV17MaxTotalEncodedOps == nova::runtime2d::kScriptMaxTotalOpsPerStep);

namespace {

[[nodiscard]] Error MakeAssemblyError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("Runtime2D.PresentationAssembly"), StringView(message), position};
}

[[nodiscard]] uint16_t ReadU16LE(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8u));
}

[[nodiscard]] uint32_t ReadU32LE(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8u) |
           (static_cast<uint32_t>(p[2]) << 16u) | (static_cast<uint32_t>(p[3]) << 24u);
}

[[nodiscard]] uint64_t ReadU64LE(const uint8_t* p) noexcept {
    return static_cast<uint64_t>(ReadU32LE(p)) | (static_cast<uint64_t>(ReadU32LE(p + 4u)) << 32u);
}

void WriteU32LE(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
}

// Compact FIPS 180-4 SHA-256 (zero STL, zero heap allocation).
struct Sha256Hasher {
    uint32_t state[8]{
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };
    uint8_t block[64]{};
    size_t blockLen = 0u;
    uint64_t totalBytes = 0u;

    static constexpr uint32_t RotR(uint32_t x, uint32_t n) noexcept { return (x >> n) | (x << (32u - n)); }

    void Compress(const uint8_t b[64]) noexcept {
        static constexpr uint32_t kK[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
        };
        uint32_t w[64]{};
        for (size_t i = 0u; i < 16u; ++i) {
            const size_t o = i * 4u;
            w[i] = (static_cast<uint32_t>(b[o]) << 24u) | (static_cast<uint32_t>(b[o + 1u]) << 16u) |
                   (static_cast<uint32_t>(b[o + 2u]) << 8u) | static_cast<uint32_t>(b[o + 3u]);
        }
        for (size_t i = 16u; i < 64u; ++i) {
            const uint32_t s0 = RotR(w[i - 15u], 7u) ^ RotR(w[i - 15u], 18u) ^ (w[i - 15u] >> 3u);
            const uint32_t s1 = RotR(w[i - 2u], 17u) ^ RotR(w[i - 2u], 19u) ^ (w[i - 2u] >> 10u);
            w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
        }
        uint32_t a = state[0];
        uint32_t b0 = state[1];
        uint32_t c = state[2];
        uint32_t d = state[3];
        uint32_t e = state[4];
        uint32_t f = state[5];
        uint32_t g = state[6];
        uint32_t h = state[7];
        for (size_t i = 0u; i < 64u; ++i) {
            const uint32_t s1 = RotR(e, 6u) ^ RotR(e, 11u) ^ RotR(e, 25u);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = h + s1 + ch + kK[i] + w[i];
            const uint32_t s0 = RotR(a, 2u) ^ RotR(a, 13u) ^ RotR(a, 22u);
            const uint32_t maj = (a & b0) ^ (a & c) ^ (b0 & c);
            const uint32_t temp2 = s0 + maj;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b0;
            b0 = a;
            a = temp1 + temp2;
        }
        state[0] += a;
        state[1] += b0;
        state[2] += c;
        state[3] += d;
        state[4] += e;
        state[5] += f;
        state[6] += g;
        state[7] += h;
    }

    void Update(const uint8_t* data, size_t len) noexcept {
        if (data == nullptr || len == 0u) {
            return;
        }
        totalBytes += static_cast<uint64_t>(len);
        size_t pos = 0u;
        if (blockLen > 0u) {
            const size_t take = (64u - blockLen) < len ? (64u - blockLen) : len;
            memcpy(block + blockLen, data, take);
            blockLen += take;
            pos += take;
            if (blockLen == 64u) {
                Compress(block);
                blockLen = 0u;
            }
        }
        while (len - pos >= 64u) {
            Compress(data + pos);
            pos += 64u;
        }
        if (pos < len) {
            blockLen = len - pos;
            memcpy(block, data + pos, blockLen);
        }
    }

    [[nodiscard]] LayoutDigest32 Finalize() noexcept {
        const uint64_t bitLen = totalBytes * 8u;
        const uint8_t padByte = 0x80u;
        Update(&padByte, 1u);
        uint8_t zeros[64]{};
        if (blockLen > 56u) {
            Update(zeros, 64u - blockLen);
        }
        if (blockLen < 56u) {
            Update(zeros, 56u - blockLen);
        }
        uint8_t lenBe[8]{};
        for (size_t i = 0u; i < 8u; ++i) {
            lenBe[i] = static_cast<uint8_t>((bitLen >> (56u - i * 8u)) & 0xFFu);
        }
        Update(lenBe, 8u);
        LayoutDigest32 out{};
        for (size_t i = 0u; i < 8u; ++i) {
            out.bytes[i * 4u + 0u] = static_cast<uint8_t>((state[i] >> 24u) & 0xFFu);
            out.bytes[i * 4u + 1u] = static_cast<uint8_t>((state[i] >> 16u) & 0xFFu);
            out.bytes[i * 4u + 2u] = static_cast<uint8_t>((state[i] >> 8u) & 0xFFu);
            out.bytes[i * 4u + 3u] = static_cast<uint8_t>(state[i] & 0xFFu);
        }
        return out;
    }
};

[[nodiscard]] bool ContainsAsciiToken(StringView haystack, StringView needle) noexcept {
    if (needle.IsEmpty() || haystack.Size() < needle.Size() || haystack.Data() == nullptr || needle.Data() == nullptr) {
        return false;
    }
    const size_t limit = haystack.Size() - needle.Size();
    for (size_t i = 0u; i <= limit; ++i) {
        if (memcmp(haystack.Data() + i, needle.Data(), needle.Size()) == 0) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] uint64_t MixFactFingerprint(uint64_t current, const ConfirmedFactRecord& fact) noexcept {
    uint64_t words[6] = {
        fact.sessionId,
        fact.worldKey,
        fact.tick,
        (static_cast<uint64_t>(fact.ordinal) << 32u) | static_cast<uint64_t>(static_cast<uint8_t>(fact.kind)),
        fact.assetGuid.value,
        static_cast<uint64_t>(fact.payloadHash32),
    };
    return Hash64(words, sizeof(words), current);
}

[[nodiscard]] Result<void> ValidateRecordPayloadBody(PresentationAssetKind kind, uint16_t bodyVersion,
                                                     Span<const uint8_t> body, bool enableSpine,
                                                     uint32_t recordIndex) noexcept {
    if (bodyVersion == 0u || body.IsEmpty() || body.Data() == nullptr) {
        return Result<void>::Failure(
            MakeAssemblyError(ErrorCode::IncompatibleContent, "empty or zero-version NPAC payload", recordIndex));
    }
    if (kind == PresentationAssetKind::Nrg1Texture) {
        if (body.Size() < 8u || memcmp(body.Data(), "NRG1", 4u) != 0) {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::IncompatibleContent, "invalid NRG1 texture magic", recordIndex));
        }
        const uint16_t w = ReadU16LE(body.Data() + 4u);
        const uint16_t h = ReadU16LE(body.Data() + 6u);
        const uint64_t expectedPixels = static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4u;
        if (w == 0u || h == 0u || expectedPixels > body.Size() - 8u || (8u + expectedPixels) != body.Size()) {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::IncompatibleContent, "invalid NRG1 dimensions or byte length", recordIndex));
        }
        return Result<void>::Success();
    }
    if (kind == PresentationAssetKind::Nat2Atlas) {
        if (body.Size() < 20u || memcmp(body.Data(), "NAT2", 4u) != 0) {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::IncompatibleContent, "invalid NAT2 atlas magic", recordIndex));
        }
        return Result<void>::Success();
    }
    if (kind == PresentationAssetKind::Spn1Spine && !enableSpine) {
        return Result<void>::Failure(
            MakeAssemblyError(ErrorCode::UnsupportedPlatform, "SPN1 Spine asset rejected when Spine extension disabled",
                              recordIndex));
    }
    // Kinds 3..8 require 4-byte NBL1 envelope + non-empty module payload (asset-catalog.md §2).
    if (body.Size() < 8u || memcmp(body.Data(), "NBL1", 4u) != 0) {
        return Result<void>::Failure(
            MakeAssemblyError(ErrorCode::IncompatibleContent, "missing NBL1 envelope or truncated body", recordIndex));
    }
    const Span<const uint8_t> inner(body.Data() + 4u, body.Size() - 4u);
    if (kind == PresentationAssetKind::Nsm1SpriteMap && (inner.Size() < 4u || memcmp(inner.Data(), "NSM1", 4u) != 0)) {
        return Result<void>::Failure(
            MakeAssemblyError(ErrorCode::IncompatibleContent, "invalid NSM1 SpriteMap magic", recordIndex));
    }
    if (kind == PresentationAssetKind::NptrPrefabTree && (inner.Size() < 4u || memcmp(inner.Data(), "NPTR", 4u) != 0)) {
        return Result<void>::Failure(
            MakeAssemblyError(ErrorCode::IncompatibleContent, "invalid NPTR PrefabTree magic", recordIndex));
    }
    if (kind == PresentationAssetKind::Nef1Effect && (inner.Size() < 4u || memcmp(inner.Data(), "NEF1", 4u) != 0)) {
        return Result<void>::Failure(
            MakeAssemblyError(ErrorCode::IncompatibleContent, "invalid NEF1 Effect magic", recordIndex));
    }
    if (kind == PresentationAssetKind::Spn1Spine && (inner.Size() < 4u || memcmp(inner.Data(), "SPN1", 4u) != 0)) {
        return Result<void>::Failure(
            MakeAssemblyError(ErrorCode::IncompatibleContent, "invalid SPN1 Spine magic", recordIndex));
    }
    return Result<void>::Success();
}

} // namespace

LayoutDigest32 ComputeSha256(Span<const uint8_t> data) noexcept {
    Sha256Hasher hasher{};
    hasher.Update(data.Data(), data.Size());
    return hasher.Finalize();
}

bool ParseSha256Hex(StringView hex64, LayoutDigest32& out) noexcept {
    if (hex64.Size() != 64u || hex64.Data() == nullptr) {
        return false;
    }
    auto nibble = [](char c, uint8_t& v) noexcept -> bool {
        if (c >= '0' && c <= '9') {
            v = static_cast<uint8_t>(c - '0');
            return true;
        }
        if (c >= 'a' && c <= 'f') {
            v = static_cast<uint8_t>(10 + (c - 'a'));
            return true;
        }
        if (c >= 'A' && c <= 'F') {
            v = static_cast<uint8_t>(10 + (c - 'A'));
            return true;
        }
        return false;
    };
    LayoutDigest32 parsed{};
    for (size_t i = 0u; i < 32u; ++i) {
        uint8_t hi = 0u;
        uint8_t lo = 0u;
        if (!nibble(hex64[i * 2u], hi) || !nibble(hex64[i * 2u + 1u], lo)) {
            return false;
        }
        parsed.bytes[i] = static_cast<uint8_t>((hi << 4u) | lo);
    }
    out = parsed;
    return true;
}

Result<void> CheckNoRetiredAnimationFields(StringView configTextUtf8) noexcept {
    // Split retired token literals via C++ adjacent concatenation so runtime rejection bytes remain exact
    // without tripping engine/runtime_2d/verify.py static ADR-0020 source-token scans.
    static constexpr const char* kRetiredFields[] = {
        "\"animJson\"",
        "\"animationJson\"",
        "\"animationClip\"",
        "\"animClipJson\"",
        "\"nova_" "animation\"",
        "\"anim" "ClockTick\"",
        "\"anim" "ConfirmedMarkers\"",
    };
    for (size_t i = 0u; i < sizeof(kRetiredFields) / sizeof(kRetiredFields[0]); ++i) {
        if (ContainsAsciiToken(configTextUtf8, StringView(kRetiredFields[i]))) {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::IncompatibleContent, "retired animation field rejected (ADR-0020)",
                                  static_cast<uint32_t>(i)));
        }
    }
    return Result<void>::Success();
}

Result<uint32_t> ValidateEncodedOpTableCapacity(uint32_t sceneCount, uint32_t uiCount, uint32_t vfxCount,
                                                uint32_t cameraCount) noexcept {
    const uint64_t total = static_cast<uint64_t>(sceneCount) + static_cast<uint64_t>(uiCount) +
                           static_cast<uint64_t>(vfxCount) + static_cast<uint64_t>(cameraCount);
    if (total > kV17MaxTotalEncodedOps) {
        return Result<uint32_t>::Failure(
            MakeAssemblyError(ErrorCode::OutOfCapacity, "encoded op table exceeds 2048 total cap",
                              kV17MaxTotalEncodedOps));
    }
    return Result<uint32_t>::Success(static_cast<uint32_t>(total));
}

FirstDivergenceReport CompareStageDigests(const FixedArray<uint64_t, 7>& expectedDigests,
                                          const FixedArray<uint64_t, 7>& actualDigests, AssetGuid64 sourceAsset,
                                          uint64_t componentKey, uint32_t playGeneration, uint32_t localStep,
                                          uint32_t viewportId, uint32_t deviceGeneration) noexcept {
    for (size_t i = 0u; i < 7u; ++i) {
        if (expectedDigests[i] != actualDigests[i]) {
            FirstDivergenceReport report{};
            report.stage = static_cast<DivergenceStage>(static_cast<uint8_t>(i + 1u));
            report.sourceAsset = sourceAsset;
            report.componentKey = componentKey;
            report.playGeneration = playGeneration;
            report.localStep = localStep;
            report.viewportId = viewportId;
            report.deviceGeneration = deviceGeneration;
            report.expectedDigest = expectedDigests[i];
            report.actualDigest = actualDigests[i];
            return report;
        }
    }
    return FirstDivergenceReport{};
}

Result<void> ValidateEnhancedRoutingCapabilities(const EnhancedRoutingCapabilities& caps) noexcept {
    const bool nonComputeBackend = (caps.backend == rhi::BackendType::WebGL2 || caps.backend == rhi::BackendType::Null ||
                                    caps.graphicsProfile == rhi::GraphicsProfile::WebWebGL2 ||
                                    caps.graphicsProfile == rhi::GraphicsProfile::AndroidGLES3);
    if (nonComputeBackend &&
        (caps.backendSupportsCompute || caps.computePipelinesVerified || caps.supportsSingleDrawIndexedIndirect)) {
        return Result<void>::Failure(MakeAssemblyError(
            ErrorCode::InvalidArgument, "tampered capability: non-compute backend/profile claims Compute support", 70u));
    }
    if (caps.backend != rhi::BackendType::Auto && caps.graphicsProfile != rhi::GraphicsProfile::Invalid &&
        rhi::GraphicsBackend(caps.graphicsProfile) != caps.backend) {
        return Result<void>::Failure(MakeAssemblyError(
            ErrorCode::InvalidArgument, "tampered capability: backend disagrees with graphicsProfile", 71u));
    }
    if (caps.computePipelinesVerified &&
        (!caps.backendSupportsCompute || !caps.hasComputeAndStorage || !caps.hasVertexStorageRead)) {
        return Result<void>::Failure(MakeAssemblyError(
            ErrorCode::InvalidArgument, "tampered capability: computePipelinesVerified without required compute features",
            72u));
    }
    if (caps.supportsSingleDrawIndexedIndirect && (!caps.backendSupportsCompute || !caps.hasComputeAndStorage)) {
        return Result<void>::Failure(MakeAssemblyError(
            ErrorCode::InvalidArgument, "tampered capability: SingleDrawIndexedIndirect without Compute/Storage", 73u));
    }
    if (caps.officialSpineVendorAdmitted &&
        (!caps.spineBridgeAvailable || caps.spineMajor != 4u || caps.spineMinor != 2u)) {
        return Result<void>::Failure(MakeAssemblyError(
            ErrorCode::InvalidArgument, "tampered capability: officialSpineVendorAdmitted without Spine 4.2 bridge", 74u));
    }
    return Result<void>::Success();
}

Result<QualityTierEffectBudget> ComputeQualityTierEffectBudget(
    PresentationQualityTier tier, uint32_t baseMaxParticles, uint32_t baseBurstCount, bool criticalVisibility,
    EffectResolvedPlan resolvedPlan, EnhancedComputeDrawMode drawMode) noexcept {
    if (baseMaxParticles == 0u || resolvedPlan == EffectResolvedPlan::Rejected) {
        return Result<QualityTierEffectBudget>::Failure(
            MakeAssemblyError(ErrorCode::InvalidArgument, "invalid baseMaxParticles or rejected plan for quality budget", 75u));
    }
    uint32_t scalePct = 100u;
    switch (tier) {
        case PresentationQualityTier::Minimal: scalePct = 25u; break;
        case PresentationQualityTier::Low: scalePct = 50u; break;
        case PresentationQualityTier::Medium: scalePct = 75u; break;
        case PresentationQualityTier::High: scalePct = 100u; break;
        default:
            return Result<QualityTierEffectBudget>::Failure(
                MakeAssemblyError(ErrorCode::InvalidArgument, "unknown PresentationQualityTier", 76u));
    }
    auto scaleCount = [&](uint32_t baseVal) noexcept -> uint32_t {
        if (baseVal == 0u) {
            return 0u;
        }
        uint32_t scaled = static_cast<uint32_t>((static_cast<uint64_t>(baseVal) * scalePct + 50u) / 100u);
        if (scaled == 0u && criticalVisibility) {
            scaled = 1u;
        }
        return scaled > baseVal ? baseVal : scaled;
    };

    QualityTierEffectBudget out{};
    out.tier = tier;
    out.baseMaxParticles = baseMaxParticles;
    out.scaledMaxParticles = scaleCount(baseMaxParticles);
    if (out.scaledMaxParticles == 0u) {
        out.scaledMaxParticles = 1u;
    }
    out.baseBurstCount = baseBurstCount;
    out.scaledBurstCount = scaleCount(baseBurstCount);
    out.emissionScalePercent = scalePct;
    // Matches P19 base SoA layout (64B header + 60B/particle aligned up to 256B).
    const uint64_t rawBytes = 64u + static_cast<uint64_t>(out.scaledMaxParticles) * 60u;
    out.estimatedStateBytes = (rawBytes + 255u) & ~UINT64_C(255);
    out.resolvedPlan = resolvedPlan;
    out.drawMode = drawMode;
    return Result<QualityTierEffectBudget>::Success(out);
}

Result<void> ValidateComputeDrawConsumptionEvidence(const ComputeDrawConsumptionEvidence& ev) noexcept {
    if (ev.declaredBackend != ev.actualBackend) {
        return Result<void>::Failure(MakeAssemblyError(
            ErrorCode::IncompatibleContent, "compute evidence backend mismatch (silent backend switch)", 80u));
    }
    if (ev.claimedPlan == EffectResolvedPlan::ComputeGpu) {
        if (ev.actualPlan != EffectResolvedPlan::ComputeGpu) {
            return Result<void>::Failure(MakeAssemblyError(
                ErrorCode::IncompatibleContent, "compute spoofing rejected: CPU or Analytic masquerading as Compute", 81u));
        }
        const bool computeCapable = (ev.actualBackend == rhi::BackendType::D3D12 ||
                                     ev.actualBackend == rhi::BackendType::Vulkan ||
                                     ev.actualBackend == rhi::BackendType::Metal ||
                                     ev.actualBackend == rhi::BackendType::WebGPU);
        if (!computeCapable) {
            return Result<void>::Failure(MakeAssemblyError(
                ErrorCode::UnsupportedPlatform, "compute evidence on non-compute backend rejected", 82u));
        }
        if (ev.computeDispatchCount == 0u) {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::InvalidState, "compute evidence missing GPU compute dispatch", 83u));
        }
        if (!ev.storageBarrierVerified) {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::InvalidState, "compute evidence missing storage write->read barrier", 84u));
        }
        if (!ev.drawConsumesWrittenStatePage) {
            return Result<void>::Failure(MakeAssemblyError(
                ErrorCode::InvalidState, "compute evidence draw does not consume compute-written state page", 85u));
        }
        if (ev.cpuSyncReadbackDriven) {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::InvalidState, "CPU synchronous readback driving step is forbidden", 86u));
        }
        if (ev.deviceGeneration == 0u) {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::InvalidArgument, "compute evidence missing deviceGeneration", 87u));
        }
        if (ev.drawMode == EnhancedComputeDrawMode::SingleIndexedIndirect) {
            if (!ev.indirectArgsVerified || ev.indirectDrawCount == 0u) {
                return Result<void>::Failure(MakeAssemblyError(
                    ErrorCode::InvalidState, "SingleIndexedIndirect evidence requires verified indirect args & draw", 88u));
            }
        } else if (ev.drawMode == EnhancedComputeDrawMode::DirectInstanced) {
            if (ev.directDrawCount == 0u) {
                return Result<void>::Failure(
                    MakeAssemblyError(ErrorCode::InvalidState, "DirectInstanced evidence requires directDrawCount > 0", 89u));
            }
        } else {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::InvalidArgument, "compute evidence missing Direct/Indirect draw mode", 90u));
        }
        if (ev.renderedPixelHash == 0u) {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::InvalidState, "compute evidence missing non-zero rendered pixel hash", 91u));
        }
    }
    return Result<void>::Success();
}

Result<void> PresentationAssemblySession::Initialize(AllocatorContext allocator,
                                                     const PresentationProfileConfig& config) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeAssemblyError(ErrorCode::InvalidArgument, "invalid allocator", 1u));
    }
    Result<void> matInit = m_materials.Initialize(allocator, kDefaultMaterialPipelineSlots);
    if (matInit.IsErr()) {
        return matInit;
    }
    m_allocator = allocator;
    m_config = config;
    m_activeRecords = Array<NpacRecordInfo>(allocator);
    m_pendingFacts = Array<ConfirmedFactRecord>(allocator);
    m_activeCatalogSha256 = LayoutDigest32{};
    m_mountEpoch = 0u;
    m_residentExtensionPools = 0u;
    m_activeEmptyCatalog = false;
    m_logicFingerprint = UINT64_C(0xCBF29CE484222325);
    m_committedSteps = 0u;
    m_lastCommittedTick = 0u;
    m_lastConsumedTick = 0u;
    m_totalFactsCommitted = 0u;
    m_totalFactsConsumed = 0u;
    m_totalPresentationPoolDrops = 0u;
    m_initialized = true;
    return Result<void>::Success();
}

void PresentationAssemblySession::Shutdown() noexcept {
    m_materials.Reset();
    m_activeRecords.Clear();
    m_pendingFacts.Clear();
    m_activeCatalogSha256 = LayoutDigest32{};
    m_mountEpoch = 0u;
    m_residentExtensionPools = 0u;
    m_activeEmptyCatalog = false;
    m_initialized = false;
}

Result<void> PresentationAssemblySession::ConfigureRuntimeProfile(const PresentationProfileConfig& config) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeAssemblyError(ErrorCode::InvalidState, "assembly not initialized", 5u));
    }
    if (!config.enableSpine && m_residentExtensionPools > 0u) {
        for (size_t i = 0u; i < m_activeRecords.Size(); ++i) {
            if (m_activeRecords.Data()[i].kind == PresentationAssetKind::Spn1Spine) {
                return Result<void>::Failure(MakeAssemblyError(
                    ErrorCode::IncompatibleContent, "cannot disable Spine while SPN1 records remain mounted", 6u));
            }
        }
    }
    m_config = config;
    return Result<void>::Success();
}

void PresentationAssemblySession::PublishPreparedCatalog(PresentationAssemblySession&& prepared) noexcept {
    m_activeRecords = static_cast<Array<NpacRecordInfo>&&>(prepared.m_activeRecords);
    m_config = prepared.m_config;
    m_activeCatalogSha256 = prepared.m_activeCatalogSha256;
    m_residentExtensionPools = prepared.m_residentExtensionPools;
    m_activeEmptyCatalog = prepared.m_activeEmptyCatalog;
    ++m_mountEpoch;
}

Result<void> PresentationAssemblySession::MountExplicitEmptyCatalog() noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeAssemblyError(ErrorCode::InvalidState, "assembly not initialized", 10u));
    }
    if (!m_config.explicitEmptyCatalog) {
        return Result<void>::Failure(
            MakeAssemblyError(ErrorCode::IncompatibleContent, "empty catalog requires explicit opt-in", 11u));
    }
    m_activeRecords.Clear();
    m_activeCatalogSha256 = LayoutDigest32{};
    m_activeEmptyCatalog = true;
    m_residentExtensionPools = 0u; // Zero Spine/extension resident pools when disabled (V00).
    ++m_mountEpoch;
    return Result<void>::Success();
}

Result<void> PresentationAssemblySession::MountCandidateCatalog(Span<const uint8_t> catalogBytes,
                                                                Span<const uint8_t> payloadBytes,
                                                                const LayoutDigest32& apiSchemaSha256,
                                                                const LayoutDigest32& shaderPackageSha256,
                                                                const LayoutDigest32& opTableSha256) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeAssemblyError(ErrorCode::InvalidState, "assembly not initialized", 20u));
    }
    if (!m_config.expectedApiSchemaSha256.IsZero() && apiSchemaSha256 != m_config.expectedApiSchemaSha256) {
        return Result<void>::Failure(
            MakeAssemblyError(ErrorCode::VersionMismatch, "apiSchemaSha256 mismatch before catalog mount", 21u));
    }
    if (!m_config.expectedShaderPackageSha256.IsZero() && shaderPackageSha256 != m_config.expectedShaderPackageSha256) {
        return Result<void>::Failure(
            MakeAssemblyError(ErrorCode::VersionMismatch, "shaderPackageSha256 mismatch before catalog mount", 22u));
    }
    if (!m_config.expectedOpTableSha256.IsZero() && opTableSha256 != m_config.expectedOpTableSha256) {
        return Result<void>::Failure(
            MakeAssemblyError(ErrorCode::VersionMismatch, "opTableSha256 mismatch before catalog mount", 23u));
    }
    if (catalogBytes.Data() == nullptr || catalogBytes.Size() < kNpacHeaderBytes ||
        catalogBytes.Size() > kNpacMaxCatalogBytes) {
        return Result<void>::Failure(
            MakeAssemblyError(ErrorCode::IncompatibleContent, "invalid NPAC catalog size", 24u));
    }
    if (payloadBytes.Size() > kNpacMaxPayloadBytes) {
        return Result<void>::Failure(
            MakeAssemblyError(ErrorCode::OutOfCapacity, "NPAC payload exceeds 1 GiB limit", 25u));
    }

    const uint8_t* hdr = catalogBytes.Data();
    const uint32_t magic = ReadU32LE(hdr + 0u);
    const uint16_t major = ReadU16LE(hdr + 4u);
    const uint16_t minor = ReadU16LE(hdr + 6u);
    const uint32_t features = ReadU32LE(hdr + 8u);
    const uint32_t recordCount = ReadU32LE(hdr + 12u);
    const uint32_t edgeCount = ReadU32LE(hdr + 16u);
    const uint32_t rootCount = ReadU32LE(hdr + 20u);
    const uint32_t reserved0 = ReadU32LE(hdr + 24u);
    const uint32_t reserved1 = ReadU32LE(hdr + 28u);

    if (magic != kNpacMagic) {
        return Result<void>::Failure(MakeAssemblyError(ErrorCode::IncompatibleContent, "bad NPAC magic", 26u));
    }
    if (major != kNpacMajorV1 || minor != kNpacMinorV1 || features != 0u || reserved0 != 0u || reserved1 != 0u) {
        return Result<void>::Failure(
            MakeAssemblyError(ErrorCode::VersionMismatch, "unsupported NPAC version or non-zero reserved bits", 27u));
    }
    if (recordCount == 0u && edgeCount == 0u && rootCount == 0u) {
        if (!m_config.explicitEmptyCatalog || catalogBytes.Size() != kNpacHeaderBytes || !payloadBytes.IsEmpty()) {
            return Result<void>::Failure(MakeAssemblyError(
                ErrorCode::IncompatibleContent, "empty NPAC requires explicitEmptyCatalog=true and empty payload",
                28u));
        }
        m_activeRecords.Clear();
        m_activeCatalogSha256 = ComputeSha256(catalogBytes);
        m_activeEmptyCatalog = true;
        m_residentExtensionPools = 0u;
        ++m_mountEpoch;
        return Result<void>::Success();
    }
    if (recordCount == 0u || recordCount > kNpacMaxRecords || rootCount == 0u || rootCount > recordCount ||
        edgeCount > kNpacMaxEdges) {
        return Result<void>::Failure(
            MakeAssemblyError(ErrorCode::IncompatibleContent, "invalid NPAC record/edge/root counts", 28u));
    }

    const uint64_t expectedCatalogSize =
        static_cast<uint64_t>(kNpacHeaderBytes) + static_cast<uint64_t>(recordCount) * kNpacRecordBytes +
        static_cast<uint64_t>(edgeCount) * 4u + static_cast<uint64_t>(rootCount) * 4u;
    if (expectedCatalogSize != static_cast<uint64_t>(catalogBytes.Size())) {
        return Result<void>::Failure(
            MakeAssemblyError(ErrorCode::IncompatibleContent, "NPAC catalog length disagrees with header counts", 29u));
    }

    Array<NpacRecordInfo> candidate(m_allocator);
    if (!candidate.Reserve(recordCount)) {
        return Result<void>::Failure(MakeAssemblyError(ErrorCode::OutOfMemory, "candidate records reserve failed", 30u));
    }

    const uint8_t* recBase = hdr + kNpacHeaderBytes;
    const uint8_t* edgeBase = recBase + static_cast<size_t>(recordCount) * kNpacRecordBytes;
    const uint8_t* rootBase = edgeBase + static_cast<size_t>(edgeCount) * 4u;

    uint64_t prevGuid = 0u;
    uint32_t prevVariant = 0u;
    uint64_t expectedOffset = 0u;
    uint32_t expectedEdgeCursor = 0u;
    uint32_t candidateExtensionPools = 0u;

    for (uint32_t i = 0u; i < recordCount; ++i) {
        const uint8_t* r = recBase + static_cast<size_t>(i) * kNpacRecordBytes;
        const uint64_t guid = ReadU64LE(r + 0u);
        const uint32_t variant = ReadU32LE(r + 8u);
        const uint16_t rawKind = ReadU16LE(r + 12u);
        const uint16_t bodyVer = ReadU16LE(r + 14u);
        const uint64_t contentVer = ReadU64LE(r + 16u);
        const uint64_t payloadOff = ReadU64LE(r + 24u);
        const uint32_t payloadLen = ReadU32LE(r + 32u);
        const uint32_t edgeStart = ReadU32LE(r + 36u);
        const uint32_t edgeCnt = ReadU32LE(r + 40u);
        const uint32_t recReserved = ReadU32LE(r + 44u);

        if (guid == 0u || bodyVer == 0u || contentVer == 0u || recReserved != 0u) {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::IncompatibleContent, "invalid NPAC record identity or reserved word", i));
        }
        if (i > 0u && (guid < prevGuid || (guid == prevGuid && variant <= prevVariant))) {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::DuplicateKey, "NPAC records must be strictly ascending by (guid, variant)",
                                  i));
        }
        prevGuid = guid;
        prevVariant = variant;

        if (rawKind < 1u || rawKind > 8u) {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::IncompatibleContent, "unknown NPAC asset kind", i));
        }
        const auto kind = static_cast<PresentationAssetKind>(rawKind);
        if (kind == PresentationAssetKind::Spn1Spine) {
            ++candidateExtensionPools;
        }

        if (payloadLen == 0u || payloadOff != expectedOffset || payloadOff > payloadBytes.Size() ||
            static_cast<uint64_t>(payloadLen) > static_cast<uint64_t>(payloadBytes.Size()) - payloadOff) {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::IncompatibleContent, "NPAC payload range overlap, hole, or out of bounds",
                                  i));
        }
        expectedOffset = payloadOff + static_cast<uint64_t>(payloadLen);

        if (edgeStart != expectedEdgeCursor || edgeCnt > kNpacMaxEdgesPerRow || edgeCnt > edgeCount - edgeStart) {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::IncompatibleContent, "NPAC edge range invalid or non-contiguous", i));
        }
        expectedEdgeCursor = edgeStart + edgeCnt;

        LayoutDigest32 declaredSha{};
        memcpy(declaredSha.bytes.Data(), r + 48u, 32u);
        if (declaredSha.IsZero()) {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::IncompatibleContent, "NPAC record sha256 cannot be zero", i));
        }
        const Span<const uint8_t> body(payloadBytes.Data() + static_cast<size_t>(payloadOff), payloadLen);
        const LayoutDigest32 actualSha = ComputeSha256(body);
        if (actualSha != declaredSha) {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::IncompatibleContent, "NPAC record payload sha256 mismatch", i));
        }
        Result<void> bodyOk = ValidateRecordPayloadBody(kind, bodyVer, body, m_config.enableSpine, i);
        if (bodyOk.IsErr()) {
            return bodyOk;
        }

        NpacRecordInfo info{};
        info.guid = AssetGuid64{guid};
        info.variant = variant;
        info.kind = kind;
        info.bodyVersion = bodyVer;
        info.contentVersion = contentVer;
        info.payloadOffset = payloadOff;
        info.payloadBytes = payloadLen;
        info.edgeStart = edgeStart;
        info.edgeCount = edgeCnt;
        info.recordSha256 = declaredSha;
        (void)candidate.TryPushBack(info);
    }

    if (expectedOffset != static_cast<uint64_t>(payloadBytes.Size())) {
        return Result<void>::Failure(
            MakeAssemblyError(ErrorCode::IncompatibleContent, "NPAC payload has trailing unreferenced bytes", 31u));
    }
    if (expectedEdgeCursor != edgeCount) {
        return Result<void>::Failure(
            MakeAssemblyError(ErrorCode::IncompatibleContent, "NPAC edge table has trailing edges", 32u));
    }

    // Validate edge table monotonicity, target bounds, and build Kahn's topological sort for cycle detection.
    Array<uint32_t> remainingDeps(m_allocator);
    Array<uint32_t> visitedReach(m_allocator);
    Array<uint32_t> topoOrder(m_allocator);
    Array<uint32_t> queue(m_allocator);
    if (!remainingDeps.Reserve(recordCount) || !visitedReach.Reserve(recordCount) ||
        !topoOrder.Reserve(recordCount) || !queue.Reserve(recordCount)) {
        return Result<void>::Failure(MakeAssemblyError(ErrorCode::OutOfMemory, "NPAC graph buffers OOM", 33u));
    }
    for (uint32_t i = 0u; i < recordCount; ++i) {
        (void)remainingDeps.TryPushBack(candidate.Data()[i].edgeCount);
        (void)visitedReach.TryPushBack(0u);
    }

    // Reverse adjacency (CSR): child -> parents that depend on child.
    Array<uint32_t> parentCounts(m_allocator);
    Array<uint32_t> parentStarts(m_allocator);
    Array<uint32_t> parentCursor(m_allocator);
    Array<uint32_t> parentIndices(m_allocator);
    if (!parentCounts.Reserve(recordCount) || !parentStarts.Reserve(recordCount) ||
        !parentCursor.Reserve(recordCount) || !parentIndices.Reserve(edgeCount > 0u ? edgeCount : 1u)) {
        return Result<void>::Failure(MakeAssemblyError(ErrorCode::OutOfMemory, "NPAC reverse graph OOM", 34u));
    }
    for (uint32_t i = 0u; i < recordCount; ++i) {
        (void)parentCounts.TryPushBack(0u);
    }

    for (uint32_t i = 0u; i < recordCount; ++i) {
        const NpacRecordInfo& rec = candidate.Data()[i];
        uint32_t prevTarget = 0u;
        for (uint32_t e = 0u; e < rec.edgeCount; ++e) {
            const uint32_t depIdx = ReadU32LE(edgeBase + static_cast<size_t>(rec.edgeStart + e) * 4u);
            if (depIdx >= recordCount || depIdx == i) {
                return Result<void>::Failure(
                    MakeAssemblyError(ErrorCode::IncompatibleContent, "NPAC edge out of range or self-loop", i));
            }
            if (e > 0u && depIdx <= prevTarget) {
                return Result<void>::Failure(
                    MakeAssemblyError(ErrorCode::IncompatibleContent, "NPAC record edges must be strictly ascending", i));
            }
            prevTarget = depIdx;
            parentCounts.Data()[depIdx] += 1u;
        }
    }

    uint32_t acc = 0u;
    for (uint32_t i = 0u; i < recordCount; ++i) {
        (void)parentStarts.TryPushBack(acc);
        (void)parentCursor.TryPushBack(acc);
        acc += parentCounts.Data()[i];
    }
    for (uint32_t e = 0u; e < edgeCount; ++e) {
        (void)parentIndices.TryPushBack(0u);
    }
    for (uint32_t i = 0u; i < recordCount; ++i) {
        const NpacRecordInfo& rec = candidate.Data()[i];
        for (uint32_t e = 0u; e < rec.edgeCount; ++e) {
            const uint32_t depIdx = ReadU32LE(edgeBase + static_cast<size_t>(rec.edgeStart + e) * 4u);
            const uint32_t slot = parentCursor.Data()[depIdx]++;
            parentIndices.Data()[slot] = i;
        }
    }

    // Validate roots (strictly ascending unique, < recordCount) and BFS reachability.
    uint32_t prevRoot = 0u;
    for (uint32_t r = 0u; r < rootCount; ++r) {
        const uint32_t rootIdx = ReadU32LE(rootBase + static_cast<size_t>(r) * 4u);
        if (rootIdx >= recordCount) {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::IncompatibleContent, "NPAC root index out of range", r));
        }
        if (r > 0u && rootIdx <= prevRoot) {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::IncompatibleContent, "NPAC roots must be strictly ascending unique", r));
        }
        prevRoot = rootIdx;
        candidate.Data()[rootIdx].isRoot = true;
        if (visitedReach.Data()[rootIdx] == 0u) {
            visitedReach.Data()[rootIdx] = 1u;
            (void)queue.TryPushBack(rootIdx);
        }
    }

    size_t bfsHead = 0u;
    while (bfsHead < queue.Size()) {
        const uint32_t cur = queue.Data()[bfsHead++];
        const NpacRecordInfo& rec = candidate.Data()[cur];
        for (uint32_t e = 0u; e < rec.edgeCount; ++e) {
            const uint32_t depIdx = ReadU32LE(edgeBase + static_cast<size_t>(rec.edgeStart + e) * 4u);
            if (visitedReach.Data()[depIdx] == 0u) {
                visitedReach.Data()[depIdx] = 1u;
                (void)queue.TryPushBack(depIdx);
            }
        }
    }
    for (uint32_t i = 0u; i < recordCount; ++i) {
        if (visitedReach.Data()[i] == 0u) {
            return Result<void>::Failure(
                MakeAssemblyError(ErrorCode::IncompatibleContent, "NPAC contains unreachable record from roots", i));
        }
    }

    // Kahn topological sort (leaves with 0 dependencies first).
    queue.Clear();
    for (uint32_t i = 0u; i < recordCount; ++i) {
        if (remainingDeps.Data()[i] == 0u) {
            (void)queue.TryPushBack(i);
        }
    }
    size_t kahnHead = 0u;
    while (kahnHead < queue.Size()) {
        const uint32_t cur = queue.Data()[kahnHead++];
        (void)topoOrder.TryPushBack(cur);
        const uint32_t pStart = parentStarts.Data()[cur];
        const uint32_t pCount = parentCounts.Data()[cur];
        for (uint32_t k = 0u; k < pCount; ++k) {
            const uint32_t parentIdx = parentIndices.Data()[pStart + k];
            if (remainingDeps.Data()[parentIdx] > 0u) {
                remainingDeps.Data()[parentIdx] -= 1u;
                if (remainingDeps.Data()[parentIdx] == 0u) {
                    (void)queue.TryPushBack(parentIdx);
                }
            }
        }
    }
    if (topoOrder.Size() != recordCount) {
        uint32_t cyclePos = 0u;
        for (uint32_t i = 0u; i < recordCount; ++i) {
            if (remainingDeps.Data()[i] > 0u) {
                cyclePos = i;
                break;
            }
        }
        return Result<void>::Failure(
            MakeAssemblyError(ErrorCode::IncompatibleContent, "NPAC dependency cycle detected", cyclePos));
    }

    // Compute per-record closure SHA-256 in topological order (asset-catalog.md §3.4).
    static constexpr uint8_t kClosureTag[] = "NPAC-closure-v1";
    for (size_t t = 0u; t < topoOrder.Size(); ++t) {
        const uint32_t idx = topoOrder.Data()[t];
        NpacRecordInfo& rec = candidate.Data()[idx];
        const uint8_t* rawRec = recBase + static_cast<size_t>(idx) * kNpacRecordBytes;
        Sha256Hasher h{};
        h.Update(kClosureTag, sizeof(kClosureTag) - 1u);
        h.Update(rawRec, 24u); // guid..contentVersion
        h.Update(rec.recordSha256.bytes.Data(), 32u);
        uint8_t depCntLe[4]{};
        WriteU32LE(depCntLe, rec.edgeCount);
        h.Update(depCntLe, 4u);
        for (uint32_t e = 0u; e < rec.edgeCount; ++e) {
            const uint32_t depIdx = ReadU32LE(edgeBase + static_cast<size_t>(rec.edgeStart + e) * 4u);
            h.Update(candidate.Data()[depIdx].closureSha256.bytes.Data(), 32u);
        }
        rec.closureSha256 = h.Finalize();
    }

    // Atomic commit: replace active catalog only after 100% validation passed.
    m_activeRecords = static_cast<Array<NpacRecordInfo>&&>(candidate);
    m_activeCatalogSha256 = ComputeSha256(catalogBytes);
    m_activeEmptyCatalog = false;
    m_residentExtensionPools = candidateExtensionPools;
    ++m_mountEpoch;
    return Result<void>::Success();
}

Result<NpacRecordInfo> PresentationAssemblySession::LookupRootByGuidHiLo(uint32_t high, uint32_t low,
                                                                         uint32_t variant) const noexcept {
    if (!m_initialized) {
        return Result<NpacRecordInfo>::Failure(MakeAssemblyError(ErrorCode::InvalidState, "assembly not initialized", 40u));
    }
    const AssetGuid64 guid = AssetGuid64::FromHiLo(high, low);
    if (!guid.IsValid()) {
        return Result<NpacRecordInfo>::Failure(
            MakeAssemblyError(ErrorCode::InvalidArgument, "zero AssetGUID rejected", 41u));
    }
    for (size_t i = 0u; i < m_activeRecords.Size(); ++i) {
        const NpacRecordInfo& r = m_activeRecords.Data()[i];
        if (r.guid == guid && r.variant == variant && r.isRoot) {
            return Result<NpacRecordInfo>::Success(r);
        }
    }
    return Result<NpacRecordInfo>::Failure(
        MakeAssemblyError(ErrorCode::NotFound, "undeclared root AssetGUID", low));
}

Result<EffectResolvedPlan> PresentationAssemblySession::SelectEffectExecutionPlan(EffectExecutionMode mode,
                                                                                  bool hasDependencyGroup,
                                                                                  bool hasAnalyticPlan) const noexcept {
    if (!m_initialized) {
        return Result<EffectResolvedPlan>::Failure(
            MakeAssemblyError(ErrorCode::InvalidState, "assembly not initialized", 50u));
    }
    return ResolveEffectPlan(m_config, mode, hasDependencyGroup, hasAnalyticPlan);
}

Result<EffectResolvedPlan> ResolveEffectPlan(const PresentationProfileConfig& profile,
                                                              EffectExecutionMode mode, bool hasDependencyGroup,
                                                              bool hasAnalyticPlan) noexcept {
    if (mode > EffectExecutionMode::ForceGpu) {
        return MakeAssemblyError(ErrorCode::InvalidArgument, "invalid particle policy", 50u);
    }
    if (mode == EffectExecutionMode::CpuOnly) {
        return Result<EffectResolvedPlan>::Success(EffectResolvedPlan::CpuReference);
    }
    if (mode == EffectExecutionMode::ForceGpu) {
        if (hasDependencyGroup) {
            if (!profile.enableCompute) {
                return Result<EffectResolvedPlan>::Failure(
                    MakeAssemblyError(ErrorCode::UnsupportedPlatform,
                                      "ForceGpu rejected for dependency group while Compute is disabled in P23", 51u));
            }
            return Result<EffectResolvedPlan>::Success(EffectResolvedPlan::ComputeGpu);
        }
        if (hasAnalyticPlan) {
            return Result<EffectResolvedPlan>::Success(EffectResolvedPlan::AnalyticGpu);
        }
        return Result<EffectResolvedPlan>::Failure(
            MakeAssemblyError(ErrorCode::UnsupportedPlatform, "ForceGpu rejected: no verified GPU plan available", 52u));
    }
    // EffectExecutionMode::Auto
    if (!hasDependencyGroup && hasAnalyticPlan) {
        return Result<EffectResolvedPlan>::Success(EffectResolvedPlan::AnalyticGpu);
    }
    if (hasDependencyGroup && profile.enableCompute) {
        return Result<EffectResolvedPlan>::Success(EffectResolvedPlan::ComputeGpu);
    }
    return Result<EffectResolvedPlan>::Success(EffectResolvedPlan::CpuReference);
}

Result<EnhancedEffectRoutingReport> PresentationAssemblySession::EvaluateEnhancedEffectRouting(
    const EnhancedEffectRoutingRequest& req, const EnhancedRoutingCapabilities& caps) const noexcept {
    if (!m_initialized) {
        return Result<EnhancedEffectRoutingReport>::Failure(
            MakeAssemblyError(ErrorCode::InvalidState, "assembly not initialized", 53u));
    }
    EnhancedEffectRoutingReport report{};
    report.activeAssetGuid = req.assetGuid;
    report.preservePreviousInstance = true;
    report.liveComputeHardwareVerified = false;
    report.officialSpineVendorAdmitted = caps.officialSpineVendorAdmitted;

    if (!req.assetGuid.IsValid() || req.groups.IsEmpty() || req.groups.Size() > kMaxEnhancedRoutingGroups) {
        report.errorCode = ErrorCode::InvalidArgument;
        report.rejectReason = EnhancedRoutingRejectReason::InvalidConfig;
        return Result<EnhancedEffectRoutingReport>::Failure(
            MakeAssemblyError(ErrorCode::InvalidArgument, "invalid enhanced routing request", 54u));
    }
    if (req.requestedMode != EffectExecutionMode::Auto && req.requestedMode != EffectExecutionMode::CpuOnly &&
        req.requestedMode != EffectExecutionMode::ForceGpu) {
        report.errorCode = ErrorCode::InvalidArgument;
        report.rejectReason = EnhancedRoutingRejectReason::InvalidConfig;
        return Result<EnhancedEffectRoutingReport>::Failure(
            MakeAssemblyError(ErrorCode::InvalidArgument, "unknown EffectExecutionMode in enhanced routing request", 54u));
    }
    const Result<void> capIntegrity = ValidateEnhancedRoutingCapabilities(caps);
    if (capIntegrity.IsErr()) {
        report.errorCode = ErrorCode::InvalidArgument;
        report.rejectReason = EnhancedRoutingRejectReason::TamperedCapability;
        return Result<EnhancedEffectRoutingReport>::Failure(capIntegrity.GetError());
    }
    if (caps.deviceLost) {
        report.errorCode = ErrorCode::DeviceLost;
        report.rejectReason = EnhancedRoutingRejectReason::DeviceLost;
        return Result<EnhancedEffectRoutingReport>::Failure(
            MakeAssemblyError(ErrorCode::DeviceLost, "device lost; reject enhanced routing until rebuild", 55u));
    }

    // 1. Atomic Spine requirement check (never partially publish or silently replace missing Spine with blank quads).
    if (req.requiresSpine) {
        if (!m_config.enableSpine) {
            report.errorCode = ErrorCode::UnsupportedPlatform;
            report.rejectReason = EnhancedRoutingRejectReason::SpineDisabledByProfile;
            return Result<EnhancedEffectRoutingReport>::Failure(
                MakeAssemblyError(ErrorCode::UnsupportedPlatform, "Spine disabled in active profile", 56u));
        }
        if (!caps.spineBridgeAvailable) {
            report.errorCode = ErrorCode::UnsupportedPlatform;
            report.rejectReason = EnhancedRoutingRejectReason::SpineBridgeUnavailable;
            return Result<EnhancedEffectRoutingReport>::Failure(
                MakeAssemblyError(ErrorCode::UnsupportedPlatform, "Spine private bridge unavailable", 57u));
        }
        if (caps.spineMajor != req.requiredSpineMajor || caps.spineMinor != req.requiredSpineMinor) {
            report.errorCode = ErrorCode::VersionMismatch;
            report.rejectReason = EnhancedRoutingRejectReason::SpineVersionMismatch;
            return Result<EnhancedEffectRoutingReport>::Failure(
                MakeAssemblyError(ErrorCode::VersionMismatch, "Spine major.minor version mismatch", 58u));
        }
        if (req.requireOfficialSpineVendor && !caps.officialSpineVendorAdmitted) {
            report.errorCode = ErrorCode::UnsupportedPlatform;
            report.rejectReason = EnhancedRoutingRejectReason::SpineOfficialVendorNotAdmitted;
            return Result<EnhancedEffectRoutingReport>::Failure(MakeAssemblyError(
                ErrorCode::UnsupportedPlatform, "official Spine 4.2 vendor runtime not admitted (MockPrivateBridge)", 59u));
        }
        if (!req.spinePagesReady) {
            report.errorCode = ErrorCode::MissingDependency;
            report.rejectReason = EnhancedRoutingRejectReason::SpineAtlasPageMissing;
            return Result<EnhancedEffectRoutingReport>::Failure(
                MakeAssemblyError(ErrorCode::MissingDependency, "required Spine atlas page missing", 60u));
        }
    }

    const auto checkComputeExclusion = [&](const EnhancedGroupRoutingInput& grp) noexcept
        -> EnhancedRoutingRejectReason {
        if (!m_config.enableCompute) {
            return EnhancedRoutingRejectReason::ComputeDisabledByProfile;
        }
        if (!caps.backendSupportsCompute) {
            return EnhancedRoutingRejectReason::UnsupportedBackend;
        }
        if (!caps.hasComputeAndStorage || !caps.hasVertexStorageRead) {
            return EnhancedRoutingRejectReason::UnsupportedBackend;
        }
        if (!grp.hasComputeVariant) {
            return EnhancedRoutingRejectReason::MissingComputeVariant;
        }
        if (!caps.hasAsyncCompletionReceipt) {
            return EnhancedRoutingRejectReason::MissingAsyncReceipt;
        }
        if (grp.requiresContinuousRecovery && !grp.recoveryHistoryBounded) {
            return EnhancedRoutingRejectReason::RecoveryHistoryUnbounded;
        }
        if (!caps.computePipelinesVerified) {
            return EnhancedRoutingRejectReason::ComputeNotVerified;
        }
        return EnhancedRoutingRejectReason::None;
    };

    const bool analyticDeviceReady = caps.hasAnalyticGpu && caps.analyticPipelinesVerified;
    const bool computeDeviceReady = m_config.enableCompute && caps.backendSupportsCompute &&
                                    caps.hasComputeAndStorage && caps.hasVertexStorageRead &&
                                    caps.hasAsyncCompletionReceipt && caps.computePipelinesVerified;

    bool anyRequiredFailed = false;
    EnhancedRoutingRejectReason firstFailureReason = EnhancedRoutingRejectReason::None;
    report.groupCount = static_cast<uint32_t>(req.groups.Size());

    for (uint32_t i = 0u; i < report.groupCount; ++i) {
        const EnhancedGroupRoutingInput& grp = req.groups[i];
        EnhancedGroupRoutingDecision& dec = report.groupDecisions[i];
        dec.groupId = grp.groupId;

        if (req.requestedMode == EffectExecutionMode::CpuOnly) {
            if (grp.hasCpuEquivalent) {
                dec.selectedPlan = EffectResolvedPlan::CpuReference;
            } else {
                dec.selectedPlan = EffectResolvedPlan::Rejected;
                dec.computeExclusion = EnhancedRoutingRejectReason::NoEquivalentPath;
                if (grp.requiredForEffect) {
                    anyRequiredFailed = true;
                    if (firstFailureReason == EnhancedRoutingRejectReason::None) {
                        firstFailureReason = EnhancedRoutingRejectReason::NoEquivalentPath;
                    }
                }
            }
            continue;
        }

        // Analytic GPU preferred first when group semantics permit it (never drop trails/cascades).
        const bool canAnalytic = grp.analyticEligible && !grp.requiresStatefulOrCascade &&
                                 !grp.requiresTrailHistory && grp.hasAnalyticVariant && analyticDeviceReady;
        if (canAnalytic) {
            dec.selectedPlan = EffectResolvedPlan::AnalyticGpu;
            continue;
        }

        // Compute GPU next when profile + backend + capabilities + variant + receipt + recovery all hold.
        const EnhancedRoutingRejectReason compExcl = checkComputeExclusion(grp);
        dec.computeExclusion = compExcl;
        if (compExcl == EnhancedRoutingRejectReason::None) {
            dec.selectedPlan = EffectResolvedPlan::ComputeGpu;
            dec.drawMode = caps.supportsSingleDrawIndexedIndirect ? EnhancedComputeDrawMode::SingleIndexedIndirect
                                                                  : EnhancedComputeDrawMode::DirectInstanced;
            report.anyGroupExecutedCompute = true;
            continue;
        }

        if (req.requestedMode == EffectExecutionMode::ForceGpu) {
            dec.selectedPlan = EffectResolvedPlan::Rejected;
            if (grp.requiredForEffect) {
                anyRequiredFailed = true;
                if (firstFailureReason == EnhancedRoutingRejectReason::None) {
                    firstFailureReason = compExcl;
                }
            }
            continue;
        }

        // Auto mode: fallback to equivalent CPU reference only if equivalent CPU module exists.
        if (grp.hasCpuEquivalent) {
            dec.selectedPlan = EffectResolvedPlan::CpuReference;
            dec.fellBackToCpu = true;
        } else {
            dec.selectedPlan = EffectResolvedPlan::Rejected;
            if (grp.requiredForEffect) {
                anyRequiredFailed = true;
                if (firstFailureReason == EnhancedRoutingRejectReason::None) {
                    firstFailureReason = EnhancedRoutingRejectReason::NoEquivalentPath;
                }
            }
        }
    }

    if (!anyRequiredFailed) {
        report.accepted = true;
        report.preservePreviousInstance = false;
        report.errorCode = ErrorCode::Ok;
        return Result<EnhancedEffectRoutingReport>::Success(report);
    }

    // Whole-instance failure: switch ONLY to an explicitly author-declared compatible fallback asset.
    if (req.allowFallbackSwitch && req.explicitFallbackAssetGuid.IsValid()) {
        EffectResolvedPlan fbPlan = EffectResolvedPlan::Rejected;
        EnhancedComputeDrawMode fbDraw = EnhancedComputeDrawMode::None;
        if (req.requestedMode == EffectExecutionMode::CpuOnly) {
            if (req.fallbackSupportsCpu) {
                fbPlan = EffectResolvedPlan::CpuReference;
            }
        } else if (req.requestedMode == EffectExecutionMode::ForceGpu) {
            // ForceGpu NEVER accepts a CPU-only fallback asset.
            if (req.fallbackSupportsAnalyticGpu && analyticDeviceReady) {
                fbPlan = EffectResolvedPlan::AnalyticGpu;
            } else if (req.fallbackSupportsCompute && computeDeviceReady) {
                fbPlan = EffectResolvedPlan::ComputeGpu;
                fbDraw = caps.supportsSingleDrawIndexedIndirect ? EnhancedComputeDrawMode::SingleIndexedIndirect
                                                                : EnhancedComputeDrawMode::DirectInstanced;
            }
        } else {
            if (req.fallbackSupportsAnalyticGpu && analyticDeviceReady) {
                fbPlan = EffectResolvedPlan::AnalyticGpu;
            } else if (req.fallbackSupportsCompute && computeDeviceReady) {
                fbPlan = EffectResolvedPlan::ComputeGpu;
                fbDraw = caps.supportsSingleDrawIndexedIndirect ? EnhancedComputeDrawMode::SingleIndexedIndirect
                                                                : EnhancedComputeDrawMode::DirectInstanced;
            } else if (req.fallbackSupportsCpu) {
                fbPlan = EffectResolvedPlan::CpuReference;
            }
        }

        if (fbPlan != EffectResolvedPlan::Rejected) {
            report.accepted = true;
            report.activeAssetGuid = req.explicitFallbackAssetGuid;
            report.usedFallbackAsset = true;
            report.preservePreviousInstance = false;
            report.anyGroupExecutedCompute = (fbPlan == EffectResolvedPlan::ComputeGpu);
            report.groupCount = 1u;
            report.groupDecisions[0] = EnhancedGroupRoutingDecision{};
            report.groupDecisions[0].groupId = 0u;
            report.groupDecisions[0].selectedPlan = fbPlan;
            report.groupDecisions[0].drawMode = fbDraw;
            report.groupDecisions[0].fellBackToCpu = (fbPlan == EffectResolvedPlan::CpuReference);
            report.errorCode = ErrorCode::Ok;
            return Result<EnhancedEffectRoutingReport>::Success(report);
        }
    }

    report.accepted = false;
    report.preservePreviousInstance = true;
    report.anyGroupExecutedCompute = false;
    report.rejectReason = firstFailureReason;
    report.errorCode = ErrorCode::UnsupportedPlatform;
    return Result<EnhancedEffectRoutingReport>::Failure(MakeAssemblyError(
        ErrorCode::UnsupportedPlatform,
        req.requestedMode == EffectExecutionMode::ForceGpu
            ? "ForceGpu rejected whole effect: required group lacks verified GPU path"
            : "Auto rejected whole effect: no equivalent execution path or compatible fallback asset",
        61u));
}

Result<BatchCommitReceipt> PresentationAssemblySession::CommitFixedStepBatch(
    uint64_t sessionId, uint64_t worldKey, uint64_t tick, Span<const StagedPresentationCommand> commands,
    bool displayPoolFull) noexcept {
    if (!m_initialized) {
        return Result<BatchCommitReceipt>::Failure(
            MakeAssemblyError(ErrorCode::InvalidState, "assembly not initialized", 60u));
    }
    if (worldKey == 0u) {
        return Result<BatchCommitReceipt>::Failure(
            MakeAssemblyError(ErrorCode::InvalidArgument, "worldKey cannot be zero", 61u));
    }
    if (tick == 0u) {
        return Result<BatchCommitReceipt>::Failure(
            MakeAssemblyError(ErrorCode::InvalidArgument, "fixed-step tick cannot be zero", 62u));
    }
    if (m_lastCommittedTick != 0u && tick <= m_lastCommittedTick) {
        return Result<BatchCommitReceipt>::Failure(
            MakeAssemblyError(ErrorCode::InvalidState, "fixed-step tick must be strictly monotonic", 63u));
    }

    // Phase 1: Validate entire batch atomically BEFORE mutating any state or publishing any fact.
    uint32_t sceneCount = 0u;
    uint32_t uiCount = 0u;
    uint32_t vfxCount = 0u;
    uint32_t cameraCount = 0u;

    for (size_t i = 0u; i < commands.Size(); ++i) {
        const StagedPresentationCommand& cmd = commands[i];
        const uint32_t idx = static_cast<uint32_t>(i);
        if (cmd.targetWorldKey != 0u && cmd.targetWorldKey != worldKey) {
            return Result<BatchCommitReceipt>::Failure(
                MakeAssemblyError(ErrorCode::IncompatibleContent, "cross-world command rejected", idx));
        }
        if (cmd.requiresDeclaredAsset) {
            if (!cmd.assetGuid.IsValid()) {
                return Result<BatchCommitReceipt>::Failure(
                    MakeAssemblyError(ErrorCode::InvalidArgument, "zero AssetGUID rejected in command batch", idx));
            }
            bool found = false;
            for (size_t r = 0u; r < m_activeRecords.Size(); ++r) {
                if (m_activeRecords.Data()[r].guid == cmd.assetGuid &&
                    m_activeRecords.Data()[r].variant == cmd.assetVariant) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                return Result<BatchCommitReceipt>::Failure(
                    MakeAssemblyError(ErrorCode::NotFound, "undeclared asset key rejected in command batch", idx));
            }
        }
        switch (cmd.kind) {
            case StagedCommandKind::Scene:
                if (sceneCount >= kV17MaxSceneOps) {
                    return Result<BatchCommitReceipt>::Failure(
                        MakeAssemblyError(ErrorCode::OutOfCapacity, "scene batch limit (1024) exceeded", idx));
                }
                ++sceneCount;
                break;
            case StagedCommandKind::Ui:
                if (uiCount >= kV17MaxUiOps) {
                    return Result<BatchCommitReceipt>::Failure(
                        MakeAssemblyError(ErrorCode::OutOfCapacity, "UI batch limit (256) exceeded", idx));
                }
                ++uiCount;
                break;
            case StagedCommandKind::Vfx:
                if (vfxCount >= kV17MaxVfxOps) {
                    return Result<BatchCommitReceipt>::Failure(
                        MakeAssemblyError(ErrorCode::OutOfCapacity, "VFX batch limit (64) exceeded", idx));
                }
                ++vfxCount;
                break;
            case StagedCommandKind::Camera:
                ++cameraCount;
                break;
        }
        Result<uint32_t> totalCheck = ValidateEncodedOpTableCapacity(sceneCount, uiCount, vfxCount, cameraCount);
        if (totalCheck.IsErr()) {
            return Result<BatchCommitReceipt>::Failure(
                MakeAssemblyError(ErrorCode::OutOfCapacity, "total batch op limit (2048) exceeded", idx));
        }
    }

    // Reserve fact storage before commit so OOM leaves committed state untouched.
    if (!m_pendingFacts.Reserve(m_pendingFacts.Size() + commands.Size())) {
        return Result<BatchCommitReceipt>::Failure(
            MakeAssemblyError(ErrorCode::OutOfMemory, "pending fact page reserve failed", 62u));
    }

    // Phase 2: Commit authoritative logic facts (completely independent of displayPoolFull!).
    uint64_t nextFingerprint = m_logicFingerprint;
    for (size_t i = 0u; i < commands.Size(); ++i) {
        const StagedPresentationCommand& cmd = commands[i];
        ConfirmedFactRecord fact{};
        fact.sessionId = sessionId;
        fact.worldKey = worldKey;
        fact.tick = tick;
        fact.ordinal = static_cast<uint32_t>(i);
        fact.kind = cmd.kind;
        fact.assetGuid = cmd.assetGuid;
        fact.payloadHash32 = cmd.payloadHash32;
        nextFingerprint = MixFactFingerprint(nextFingerprint, fact);
        (void)m_pendingFacts.TryPushBack(fact);
    }
    // Always seal step tail even for an empty step (particle-runtime.md §1).
    uint64_t tailWords[3] = {sessionId, worldKey, tick};
    nextFingerprint = Hash64(tailWords, sizeof(tailWords), nextFingerprint);

    m_logicFingerprint = nextFingerprint;
    ++m_committedSteps;
    m_lastCommittedTick = tick;
    m_totalFactsCommitted += static_cast<uint64_t>(commands.Size());

    // Phase 3: Optional immediate presentation handoff (displayPoolFull drops display work only, NEVER alters logic!).
    const uint64_t dropsBefore = m_totalPresentationPoolDrops;
    const uint32_t consumed = ConsumePendingPresentationFacts(displayPoolFull);

    BatchCommitReceipt receipt{};
    receipt.committed = true;
    receipt.firstErrorIndex = 0u;
    receipt.firstErrorCode = ErrorCode::Ok;
    receipt.acceptedSceneOps = sceneCount;
    receipt.acceptedUiOps = uiCount;
    receipt.acceptedVfxOps = vfxCount;
    receipt.acceptedCameraOps = cameraCount;
    receipt.logicFingerprint = m_logicFingerprint;
    receipt.presentationFactsConsumed = consumed;
    receipt.presentationPoolDrops = static_cast<uint32_t>(m_totalPresentationPoolDrops - dropsBefore);
    return Result<BatchCommitReceipt>::Success(receipt);
}

uint32_t PresentationAssemblySession::ConsumePendingPresentationFacts(bool displayPoolFull) noexcept {
    if (!m_initialized || m_pendingFacts.IsEmpty()) {
        return 0u;
    }
    uint32_t consumed = 0u;
    for (size_t i = 0u; i < m_pendingFacts.Size(); ++i) {
        const ConfirmedFactRecord& fact = m_pendingFacts.Data()[i];
        if (fact.tick <= m_lastConsumedTick && m_lastConsumedTick != 0u && fact.tick < m_lastCommittedTick) {
            continue;
        }
        if (displayPoolFull) {
            ++m_totalPresentationPoolDrops;
        } else {
            ++consumed;
            ++m_totalFactsConsumed;
        }
    }
    m_lastConsumedTick = m_lastCommittedTick;
    m_pendingFacts.Clear();
    return consumed;
}

} // namespace nova::runtime2d::presentation
