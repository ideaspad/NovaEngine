#pragma once

#include <stddef.h>
#include <stdint.h>

#include "memory/allocator.hpp"
#include "nef1_format.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"

namespace nova::vfx {

// ============================================================================
// Host-Only NEF1 Source Scanner, Compiler & Readback Verifier (P12.b / P09)
// Links ONLY nova_vfx_plan and nova_foundation. NEVER linked into runtime!
// ============================================================================

struct Nef1ScannedDependency {
    uint64_t guid = 0u;
    uint16_t expectedKind = 0u; // Nef1CatalogKind::Material or Texture
    uint32_t emitterId = 0u;
    uint32_t emitterSourceIndex = 0u;
    uint32_t outputSourceIndex = 0u;
    uint32_t byteOffset = 0u;
    char fieldPath[128]{};

    [[nodiscard]] StringView FieldPathView() const noexcept { return StringView(fieldPath, strlen(fieldPath)); }
};

class Nef1ScanResult {
public:
    Nef1ScanResult() noexcept = default;
    ~Nef1ScanResult() = default;
    Nef1ScanResult(const Nef1ScanResult&) = delete;
    Nef1ScanResult& operator=(const Nef1ScanResult&) = delete;
    Nef1ScanResult(Nef1ScanResult&&) noexcept = default;
    Nef1ScanResult& operator=(Nef1ScanResult&&) noexcept = default;

    [[nodiscard]] bool IsValid() const noexcept { return m_valid; }
    [[nodiscard]] uint64_t AssetGuid() const noexcept { return m_assetGuid; }
    [[nodiscard]] uint64_t DefaultSeed() const noexcept { return m_defaultSeed; }
    [[nodiscard]] uint16_t StepHz() const noexcept { return m_stepHz; }
    [[nodiscard]] uint32_t EmitterCount() const noexcept { return m_emitterCount; }
    [[nodiscard]] const Sha256Digest& SourceSha256() const noexcept { return m_sourceSha256; }
    [[nodiscard]] Span<const Nef1ScannedDependency> DirectDependencies() const noexcept { return m_deps.AsSpan(); }

private:
    friend Result<Nef1ScanResult> ScanEffectSourceJson(StringView utf8Json, uint64_t expectedGuid,
                                                       AllocatorContext allocator, Nef1Diagnostic* outDiag) noexcept;

    bool m_valid = false;
    uint64_t m_assetGuid = 0u;
    uint64_t m_defaultSeed = 0u;
    uint16_t m_stepHz = 0u;
    uint32_t m_emitterCount = 0u;
    Sha256Digest m_sourceSha256{};
    Array<Nef1ScannedDependency> m_deps;
};

// Target-provided dependency registration entry (from P09 catalog resolution).
struct Nef1RegisteredDep {
    uint64_t guid = 0u;
    uint32_t variant = 0u;
    uint16_t catalogKind = 0u;
    Sha256Digest closureSha256{};
};

// Target-provided compiled shader/material variant for a specific (materialGuid, outputKind, pathBit).
// When variantDigest is zero AND useTestReflectionDigest is true, uses ASCII "fx/<outputRow>/<pathBit>" SHA-256
// (effect-cook.md §4 test vector mode). Formal P08/P09 builds pass real reflection digests.
struct Nef1TargetVariantSpec {
    uint64_t materialGuid = 0u;
    uint8_t outputKind = 0u; // Nef1OutputKind::Quad or Trail
    uint8_t pathBit = 0u;    // Single bit: Nef1Path_Cpu, Nef1Path_Analytic, or Nef1Path_Compute
    uint32_t layoutId = 0u;
    Sha256Digest variantDigest{};
    bool useTestReflectionDigest = false;
};

struct Nef1CompileRequest {
    uint64_t expectedGuid = 0u; // 0 = accept JSON assetGuid; non-zero = must match
    uint8_t qualityTier = 0u;   // 0=High, 1=Medium, 2=Low, 3=Minimal
    uint32_t variant = 0u;
    uint32_t maxLiveSlotsLimit = 0u; // 0 = use protocol limits
    uint32_t maxHistoryPointsLimit = 0u;
    uint32_t maxParentEventsLimit = kNef1MaxParentEventsPerStep;
    // Optional registered dependency list. When non-empty, every referenced material/texture GUID must exist here!
    Span<const Nef1RegisteredDep> registeredDeps{};
    // Target variant table. When empty and useDefaultTestReflection is true, uses effect-cook.md §4 base profile
    // (CPU Quad=layout 1, Analytic Quad=layout 2 for material 0101 or all Quad, CPU Trail=layout 3).
    Span<const Nef1TargetVariantSpec> targetVariants{};
    bool useDefaultTestReflection = false;
    bool verifyRoundTrip = true;
};

struct Nef1ExcludedCandidate {
    uint32_t groupRow = 0u;
    uint32_t minEmitterId = 0u;
    uint8_t pathBit = 0u;
    char reason[96]{};
};

class Nef1CompileResult {
public:
    Nef1CompileResult() noexcept = default;
    ~Nef1CompileResult() = default;
    Nef1CompileResult(const Nef1CompileResult&) = delete;
    Nef1CompileResult& operator=(const Nef1CompileResult&) = delete;
    Nef1CompileResult(Nef1CompileResult&&) noexcept = default;
    Nef1CompileResult& operator=(Nef1CompileResult&&) noexcept = default;

    [[nodiscard]] bool IsValid() const noexcept { return m_valid && !m_nbl1Blob.IsEmpty(); }
    [[nodiscard]] Span<const uint8_t> Nbl1Blob() const noexcept { return m_nbl1Blob.AsSpan(); }
    [[nodiscard]] Span<const uint8_t> Nef1Body() const noexcept {
        if (m_nbl1Blob.Size() <= kNbl1EnvelopeBytes) {
            return {};
        }
        return Span<const uint8_t>(m_nbl1Blob.Data() + kNbl1EnvelopeBytes, m_nbl1Blob.Size() - kNbl1EnvelopeBytes);
    }
    [[nodiscard]] const Sha256Digest& BodySha256() const noexcept { return m_bodySha256; }
    [[nodiscard]] const Sha256Digest& EnvelopeSha256() const noexcept { return m_envelopeSha256; }
    [[nodiscard]] uint64_t PlanDigest64() const noexcept { return m_planDigest64; }
    [[nodiscard]] Span<const Nef1DepRow> EmittedDeps() const noexcept { return m_emittedDeps.AsSpan(); }
    [[nodiscard]] Span<const Nef1ExcludedCandidate> ExcludedCandidates() const noexcept { return m_excluded.AsSpan(); }
    [[nodiscard]] const Nef1Plan& VerifiedPlan() const noexcept { return m_verifiedPlan; }

private:
    friend Result<Nef1CompileResult> CompileEffectSourceToNef1(StringView utf8Json, const Nef1CompileRequest& req,
                                                               AllocatorContext allocator,
                                                               Nef1Diagnostic* outDiag) noexcept;

    bool m_valid = false;
    Array<uint8_t> m_nbl1Blob;
    Sha256Digest m_bodySha256{};
    Sha256Digest m_envelopeSha256{};
    uint64_t m_planDigest64 = 0u;
    Array<Nef1DepRow> m_emittedDeps;
    Array<Nef1ExcludedCandidate> m_excluded;
    Nef1Plan m_verifiedPlan;
};

struct Nef1ReadbackRequest {
    uint64_t expectedGuid = 0u;
    uint32_t expectedVariant = 0u;
    bool checkVariant = false;
    uint8_t expectedQualityTier = 0u;
    bool checkQualityTier = false;
    const Sha256Digest* expectedEnvelopeSha256 = nullptr;
};

class Nef1PreflightReport {
public:
    Nef1PreflightReport() noexcept = default;
    ~Nef1PreflightReport() = default;
    Nef1PreflightReport(const Nef1PreflightReport&) = delete;
    Nef1PreflightReport& operator=(const Nef1PreflightReport&) = delete;
    Nef1PreflightReport(Nef1PreflightReport&&) noexcept = default;
    Nef1PreflightReport& operator=(Nef1PreflightReport&&) noexcept = default;

    [[nodiscard]] bool IsValid() const noexcept { return m_valid && m_budget.valid; }
    [[nodiscard]] const Nef1BudgetReport& Budget() const noexcept { return m_budget; }
    [[nodiscard]] const Sha256Digest& SourceSha256() const noexcept { return m_sourceSha256; }
    [[nodiscard]] const Sha256Digest& BodySha256() const noexcept { return m_bodySha256; }
    [[nodiscard]] const Sha256Digest& EnvelopeSha256() const noexcept { return m_envelopeSha256; }
    [[nodiscard]] uint32_t BlobBytes() const noexcept { return m_blobBytes; }
    [[nodiscard]] uint32_t BodyBytes() const noexcept { return m_bodyBytes; }
    [[nodiscard]] Span<const Nef1AuthoringWarning> Warnings() const noexcept { return m_warnings.AsSpan(); }
    [[nodiscard]] Span<const Nef1ExcludedCandidate> ExcludedCandidates() const noexcept { return m_excluded.AsSpan(); }

private:
    friend Result<Nef1PreflightReport> PreflightEffectSourceJson(StringView utf8Json, const Nef1CompileRequest& req,
                                                                 AllocatorContext allocator,
                                                                 Nef1Diagnostic* outDiag) noexcept;

    bool m_valid = false;
    Nef1BudgetReport m_budget{};
    Sha256Digest m_sourceSha256{};
    Sha256Digest m_bodySha256{};
    Sha256Digest m_envelopeSha256{};
    uint32_t m_blobBytes = 0u;
    uint32_t m_bodyBytes = 0u;
    Array<Nef1AuthoringWarning> m_warnings;
    Array<Nef1ExcludedCandidate> m_excluded;
};

// Stage 1 (Scan): validate raw UTF-8 source JSON and extract direct dependencies with exact source paths & offsets.
[[nodiscard]] Result<Nef1ScanResult> ScanEffectSourceJson(StringView utf8Json, uint64_t expectedGuid,
                                                          AllocatorContext allocator,
                                                          Nef1Diagnostic* outDiag = nullptr) noexcept;

// Stage 2 (Compile): compile validated source JSON into canonical NBL1+NEF1 v1 binary with round-trip digest proof.
[[nodiscard]] Result<Nef1CompileResult> CompileEffectSourceToNef1(StringView utf8Json, const Nef1CompileRequest& req,
                                                                  AllocatorContext allocator,
                                                                  Nef1Diagnostic* outDiag = nullptr) noexcept;

// Stage 3 (Readback): validate packaged NBL1+NEF1 binary against expected identity/digest/tier/variant.
[[nodiscard]] Result<Nef1Plan> ReadbackValidateNef1(Span<const uint8_t> nbl1Blob, const Nef1ReadbackRequest& req,
                                                    AllocatorContext allocator,
                                                    Nef1Diagnostic* outDiag = nullptr) noexcept;

// Artist & CI Preflight: compile, verify round-trip, estimate peak CPU/Analytic/Compute budgets,
// recommend per-tier execution paths, and emit actionable authoring warnings.
[[nodiscard]] Result<Nef1PreflightReport> PreflightEffectSourceJson(StringView utf8Json, const Nef1CompileRequest& req,
                                                                    AllocatorContext allocator,
                                                                    Nef1Diagnostic* outDiag = nullptr) noexcept;

// Serialize a Nef1PreflightReport to deterministic, canonical single-line JSON (zero-STL).
[[nodiscard]] Result<void> FormatPreflightReportJson(const Nef1PreflightReport& report, Array<char>& outJson) noexcept;

} // namespace nova::vfx
