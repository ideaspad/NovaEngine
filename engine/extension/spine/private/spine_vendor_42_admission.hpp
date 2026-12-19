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

#include "../spine_config.hpp"

namespace nova::spine::detail {

inline constexpr char kAdmittedSpineVendorCommit[] = "0cc0803ea7003a51a1939b87262c8bedb4986494";
inline constexpr char kAdmittedSpineLicenseSha256[] =
    "4f3df0da5f25a2375b88dec49bc1c6ba47c01f2dab338881499b6c6b0344b00d";

} // namespace nova::spine::detail
