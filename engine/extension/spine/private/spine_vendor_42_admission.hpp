#pragma once

// PRIVATE INTERNAL HEADER — MUST NEVER BE INCLUDED BY PUBLIC OR ENGINE HEADERS.
//
// Official Esoteric Software spine-cpp 4.2 vendor admission seam
// (docs/architecture/presentation/spine.md §1, §5.3, §7.1; docs/third-party.md §2).
//
// Admitted upstream lock (2026-12-18):
//   - Upstream: https://github.com/EsotericSoftware/spine-runtimes (branch 4.2, subdir spine-cpp/spine-cpp)
//   - Commit:   0cc0803ea7003a51a1939b87262c8bedb4986494
//   - LICENSE:  SHA-256 4f3df0da5f25a2375b88dec49bc1c6ba47c01f2dab338881499b6c6b0344b00d
//   - Notice:   THIRD_PARTY_NOTICES.md §7
//
// Isolation invariants enforced by CMake + private adapter:
// 1. <spine/spine.h> is included ONLY inside engine/extension/spine/private/spine_vendor_42_bridge.cpp.
// 2. Public headers under engine/extension/spine/*.hpp remain 100% vendor-free and STL-free (ADR-0012).
// 3. When NOVA_ENABLE_SPINE == 0, neither nova_spine_vendor_42 nor nova_spine_bridge is compiled or linked.
// 4. For parallel evaluation (IsolatedWorkingCopies), each working domain owns an independently parsed
//    spine::Atlas + spine::SkeletonData copy so spine::Sequence::apply() never mutates shared attachments
//    across concurrent instances A and B.
// 5. PreflightSpineClipBounds() validates 16-bit index safety before spine::SkeletonClipping::clipTriangles(),
//    and clipEnd() runs unconditionally on both normal and error exit paths.

// Vendor headers MUST NEVER leak into or precede this admission seam.
#if defined(SPINE_SPINE_H) || defined(SPINE_SKELETON_H)
#error "spine-cpp vendor headers must be included strictly after spine_vendor_42_admission.hpp inside private/spine_vendor_42_bridge.cpp"
#endif

#include "../spine_config.hpp"

namespace nova::spine::detail {

inline constexpr uint16_t kAdmittedSpineMajor = kSpineLockedExportMajor;
inline constexpr uint16_t kAdmittedSpineMinor = kSpineLockedExportMinor;
inline constexpr uint16_t kAdmittedSpineReferencePatch = kSpineReferenceExportPatch;

inline constexpr char kAdmittedSpineVendorCommit[] = "0cc0803ea7003a51a1939b87262c8bedb4986494";
inline constexpr char kAdmittedSpineCppSha256[] =
    "d106449054bcc5763fa4281e024f53fa0d6274535f6ede52c5480626ad7341ba";
inline constexpr char kAdmittedSpineLicenseSha256[] =
    "4f3df0da5f25a2375b88dec49bc1c6ba47c01f2dab338881499b6c6b0344b00d";

static_assert(kAdmittedSpineMajor == 4u && kAdmittedSpineMinor == 2u, "Admitted Spine runtime must remain locked to 4.2");
static_assert(sizeof(kAdmittedSpineVendorCommit) - 1u == 40u, "Admitted Spine commit must be a 40-char SHA-1 hex digest");
static_assert(sizeof(kAdmittedSpineCppSha256) - 1u == 64u, "Admitted spine-cpp digest must be a 64-char SHA-256 hex digest");
static_assert(sizeof(kAdmittedSpineLicenseSha256) - 1u == 64u,
              "Admitted Spine LICENSE digest must be a 64-char SHA-256 hex digest");

[[nodiscard]] constexpr bool EqualAsciiBytes(StringView a, StringView b) noexcept {
    if (a.Size() != b.Size()) {
        return false;
    }
    for (size_t i = 0u; i < a.Size(); ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] constexpr bool IsAdmittedSpineVersion(uint16_t major, uint16_t minor) noexcept {
    return IsSpineExportVersionCompatible(major, minor, kAdmittedSpineMajor, kAdmittedSpineMinor);
}

// Strict version-string gate for Spine export/runtime strings ("4.2" or "4.2.<digits>" only).
// Rejects major/minor drift ("4.1.24", "4.3.0", "4.20"), pre-release suffixes, and malformed strings.
[[nodiscard]] constexpr bool IsAdmittedSpineVersionString(StringView versionText) noexcept {
    if (versionText.Data() == nullptr || versionText.Size() < 3u) {
        return false;
    }
    if (versionText[0] != '4' || versionText[1] != '.' || versionText[2] != '2') {
        return false;
    }
    if (versionText.Size() == 3u) {
        return true;
    }
    if (versionText[3] != '.' || versionText.Size() == 4u) {
        return false;
    }
    uint32_t patch = 0u;
    for (size_t i = 4u; i < versionText.Size(); ++i) {
        const char ch = versionText[i];
        if (ch < '0' || ch > '9') {
            return false;
        }
        const uint32_t digit = static_cast<uint32_t>(ch - '0');
        if (patch > (UINT16_MAX - digit) / 10u) {
            return false;
        }
        patch = patch * 10u + digit;
    }
    return true;
}

// Verifies pinned upstream commit and SHA-256 lock digests without exposing any vendor types.
[[nodiscard]] constexpr bool IsAdmittedSpineVendorLock(StringView commitHex, StringView licenseSha256Hex,
                                                       StringView sourceSha256Hex = StringView{}) noexcept {
    const StringView expectedCommit =
        StringView::FromBytes(kAdmittedSpineVendorCommit, sizeof(kAdmittedSpineVendorCommit) - 1u);
    const StringView expectedLicense =
        StringView::FromBytes(kAdmittedSpineLicenseSha256, sizeof(kAdmittedSpineLicenseSha256) - 1u);
    if (!EqualAsciiBytes(commitHex, expectedCommit) || !EqualAsciiBytes(licenseSha256Hex, expectedLicense)) {
        return false;
    }
    if (!sourceSha256Hex.IsEmpty()) {
        const StringView expectedSource =
            StringView::FromBytes(kAdmittedSpineCppSha256, sizeof(kAdmittedSpineCppSha256) - 1u);
        if (!EqualAsciiBytes(sourceSha256Hex, expectedSource)) {
            return false;
        }
    }
    return true;
}

static_assert(IsAdmittedSpineVersion(4u, 2u), "Spine 4.2 must be admitted");
static_assert(!IsAdmittedSpineVersion(4u, 1u) && !IsAdmittedSpineVersion(4u, 3u), "Non-4.2 Spine versions must be rejected");
static_assert(IsAdmittedSpineVersionString(StringView::FromBytes("4.2", 3)), "4.2 string must be admitted");
static_assert(IsAdmittedSpineVersionString(StringView::FromBytes("4.2.43", 6)), "4.2.43 string must be admitted");
static_assert(!IsAdmittedSpineVersionString(StringView::FromBytes("4.20", 4)), "4.20 must be rejected");
static_assert(!IsAdmittedSpineVersionString(StringView::FromBytes("4.2.", 4)), "4.2. trailing dot must be rejected");
static_assert(!IsAdmittedSpineVersionString(StringView::FromBytes("4.2.43-beta", 11)), "Pre-release suffix must be rejected");
static_assert(!IsAdmittedSpineVersionString(StringView::FromBytes("4.3.0", 5)), "4.3.0 must be rejected");
static_assert(IsAdmittedSpineVendorLock(
                  StringView::FromBytes(kAdmittedSpineVendorCommit, sizeof(kAdmittedSpineVendorCommit) - 1u),
                  StringView::FromBytes(kAdmittedSpineLicenseSha256, sizeof(kAdmittedSpineLicenseSha256) - 1u),
                  StringView::FromBytes(kAdmittedSpineCppSha256, sizeof(kAdmittedSpineCppSha256) - 1u)),
              "Pinned vendor lock metadata must self-validate");

} // namespace nova::spine::detail
