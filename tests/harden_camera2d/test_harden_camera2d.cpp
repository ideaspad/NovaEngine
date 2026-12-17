#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>

#include "accounting/memory_accounting.hpp"
#include "camera2d.hpp"
#include "hash/hash.hpp"
#include "math/pcg32.hpp"
#include "memory/allocator.hpp"
#include "memory/ownership.hpp"
#include "sequence/array.hpp"

namespace {

using namespace nova;
using namespace nova::camera;

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;

[[nodiscard]] inline float MinF(float a, float b) noexcept { return a < b ? a : b; }
[[nodiscard]] inline float MaxF(float a, float b) noexcept { return a > b ? a : b; }
[[nodiscard]] inline bool ApproxF(float a, float b, float eps = 1e-4f) noexcept { return AbsFloat(a - b) <= eps; }

// Checks M * M^-1 == I for a 2D affine Mat3 with tight tolerances on the
// linear 2x2 block (1e-4) and homogeneous row (1e-6), and a float32-conditioned
// residual tolerance on the translation column.
[[nodiscard]] bool IsApproxIdentityAffine(const Mat3& id, const Mat3& src) noexcept {
    for (int r = 0; r < 2; ++r) {
        for (int c = 0; c < 2; ++c) {
            const float expected = (r == c) ? 1.0f : 0.0f;
            if (AbsFloat(id.m[r][c] - expected) > 1e-4f) {
                return false;
            }
        }
    }
    if (AbsFloat(id.m[2][0]) > 1e-6f || AbsFloat(id.m[2][1]) > 1e-6f || AbsFloat(id.m[2][2] - 1.0f) > 1e-6f) {
        return false;
    }
    for (int r = 0; r < 2; ++r) {
        const float tol = MaxF(1e-3f, 2e-5f * (AbsFloat(src.m[r][2]) + 1.0f));
        if (AbsFloat(id.m[r][2]) > tol) {
            return false;
        }
    }
    return true;
}

// Deterministic 64-bit FNV-1a hasher with explicit quantization for floats
// so cross-target (Emscripten wasm32 vs Android Native) libm 1-ULP transcendental
// differences cannot cause spurious fingerprint drift while real regressions
// (> 0.5 / scale) immediately flip the digest.
struct Digest64 {
    uint64_t state = kFnvOffsetBasis64;

    void MixBytes(const void* data, size_t len) noexcept {
        const uint8_t* p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < len; ++i) {
            state ^= static_cast<uint64_t>(p[i]);
            state *= kFnvPrime64;
        }
    }

    void MixU64(uint64_t v) noexcept {
        uint8_t buf[8];
        for (int i = 0; i < 8; ++i) {
            buf[i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
        }
        MixBytes(buf, 8);
    }

    void MixI64(int64_t v) noexcept { MixU64(static_cast<uint64_t>(v)); }
    void MixU32(uint32_t v) noexcept { MixU64(static_cast<uint64_t>(v)); }
    void MixI32(int32_t v) noexcept { MixI64(static_cast<int64_t>(v)); }
    void MixBool(bool v) noexcept { MixU64(v ? 1u : 0u); }

    void MixQuantized(float v, double scale = 1000.0) noexcept {
        if (!std::isfinite(v)) {
            MixU64(UINT64_C(0xDEAD0000DEAD0000));
            return;
        }
        const double scaled = static_cast<double>(v) * scale;
        const int64_t q = static_cast<int64_t>(std::floor(scaled + 0.5));
        MixI64(q);
    }

    void MixVec2(Vec2 v, double scale = 1000.0) noexcept {
        MixQuantized(v.x, scale);
        MixQuantized(v.y, scale);
    }

    void MixRect2(const Rect2& r, double scale = 1000.0) noexcept {
        MixVec2(r.position, scale);
        MixVec2(r.size, scale);
    }

    void MixPixelRect(const PixelRect& r) noexcept {
        MixI32(r.x);
        MixI32(r.y);
        MixU32(r.width);
        MixU32(r.height);
    }

    void MixSafeInsets(const SafeAreaInsets& s, double scale = 1000.0) noexcept {
        MixQuantized(s.top, scale);
        MixQuantized(s.bottom, scale);
        MixQuantized(s.left, scale);
        MixQuantized(s.right, scale);
    }
};

// Tracked allocator bridging Foundation HeapAllocator + MemoryAccounting
// so every harness allocation is audited for 0 leaks and 0 accounting drift.
class TrackedAllocator final : public IAllocator {
public:
    TrackedAllocator(MemoryAccounting& accounting, MemoryDomainId domain) noexcept
        : m_accounting(accounting), m_domain(domain) {}

    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        void* ptr = m_heap.Allocate(sizeBytes, alignment);
        if (ptr != nullptr) {
            (void)m_accounting.OnAllocate(m_domain, static_cast<uint64_t>(sizeBytes),
                                          static_cast<uint64_t>(sizeBytes));
        } else {
            (void)m_accounting.OnAllocateFailed(m_domain, static_cast<uint64_t>(sizeBytes), alignment);
        }
        return ptr;
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        const bool ok = m_heap.Deallocate(ptr, sizeBytes, alignment);
        if (ok) {
            (void)m_accounting.OnFree(m_domain, static_cast<uint64_t>(sizeBytes), static_cast<uint64_t>(sizeBytes),
                                      false);
        }
        return ok;
    }

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_heap.InstanceId(); }
    [[nodiscard]] const HeapAllocator& Heap() const noexcept { return m_heap; }

private:
    HeapAllocator m_heap{};
    MemoryAccounting& m_accounting;
    MemoryDomainId m_domain = kInvalidMemoryDomain;
};

struct SuiteStats {
    const char* name = "";
    uint64_t checks = 0;
    uint64_t failures = 0;
    Digest64 digest{};
};

struct RunnerContext {
    uint64_t totalChecks = 0;
    uint64_t totalFailures = 0;
    SuiteStats* current = nullptr;

    void Check(bool cond, const char* expr, int line) noexcept {
        ++totalChecks;
        if (current != nullptr) {
            ++current->checks;
        }
        if (!cond) {
            ++totalFailures;
            if (current != nullptr) {
                ++current->failures;
            }
            std::printf("FAIL [%s] line %d: %s\n", current != nullptr ? current->name : "?", line, expr);
        }
    }
};

#define CHECK(ctx, ...) (ctx).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)

struct AspectProfile {
    const char* label;
    uint32_t logicalW;
    uint32_t logicalH;
    float rawDpr;
    SafeAreaInsets safeArea;
    float designW;
    float designH;
};

constexpr AspectProfile kAspectProfiles[6] = {
    // 4:3 tablet landscape & portrait
    {"4:3_ipad_land", 1024u, 768u, 2.0f, SafeAreaInsets{24.0f, 20.0f, 0.0f, 0.0f}, 1280.0f, 720.0f},
    {"4:3_ipad_port", 768u, 1024u, 2.0f, SafeAreaInsets{24.0f, 20.0f, 0.0f, 0.0f}, 720.0f, 1280.0f},
    // 16:9 standard desktop/mobile
    {"16:9_fhd_land", 1920u, 1080u, 1.5f, SafeAreaInsets{0.0f, 0.0f, 0.0f, 0.0f}, 1280.0f, 720.0f},
    // 21:9 ultrawide desktop with side bezel/safe margin
    {"21:9_uw_land", 2520u, 1080u, 2.0f, SafeAreaInsets{0.0f, 24.0f, 64.0f, 64.0f}, 1280.0f, 720.0f},
    // 9:19.5 notch portrait (iPhone 14/15/16 class)
    {"9:19.5_notch_port", 390u, 844u, 3.0f, SafeAreaInsets{59.0f, 34.0f, 0.0f, 0.0f}, 720.0f, 1280.0f},
    // 9:19.5 notch rotated to 19.5:9 landscape
    {"19.5:9_notch_land", 844u, 390u, 3.0f, SafeAreaInsets{0.0f, 21.0f, 59.0f, 59.0f}, 1280.0f, 720.0f},
};

constexpr ScaleMode kAllScaleModes[5] = {
    ScaleMode::FitWidth, ScaleMode::FitHeight, ScaleMode::Expand, ScaleMode::Letterbox, ScaleMode::Cover,
};

constexpr SafeAreaPolicy kAllSafePolicies[3] = {
    SafeAreaPolicy::WorldFullBleed_UIInset, SafeAreaPolicy::InsetAll, SafeAreaPolicy::Ignore,
};

// ============================================================================
// Suite 1: Safe-Area, Aspect Ratio Matrix (4:3 / 16:9 / 21:9 / 9:19.5 notch),
// Anti-Double-Deduction, Occlusions, DPR Cap, RenderScale, Split-Screen Seams
// ============================================================================
void RunSuiteSafeArea(RunnerContext& ctx, SuiteStats& stats, AllocatorContext alloc) {
    ctx.current = &stats;

    Array<ScreenLayout> recordedLayouts(alloc);
    CHECK(ctx, recordedLayouts.Reserve(96u));

    // 1. Exhaustive 6 profiles x 5 ScaleModes x 3 SafeAreaPolicies = 90 configurations.
    for (size_t p = 0; p < 6; ++p) {
        const AspectProfile& prof = kAspectProfiles[p];
        for (size_t m = 0; m < 5; ++m) {
            for (size_t sp = 0; sp < 3; ++sp) {
                ScreenAdapterConfig cfg{};
                cfg.designWidth = prof.designW;
                cfg.designHeight = prof.designH;
                cfg.scaleMode = kAllScaleModes[m];
                cfg.safePolicy = kAllSafePolicies[sp];
                cfg.maxDpr = 2.0f;
                cfg.renderScale = 1.0f;

                SurfaceMetrics sm{};
                sm.logicalWidth = prof.logicalW;
                sm.logicalHeight = prof.logicalH;
                sm.rawDpr = prof.rawDpr;
                sm.safeArea = prof.safeArea;

                ScreenAdapter adapter;
                CHECK(ctx, adapter.Configure(cfg).IsOk());
                CHECK(ctx, adapter.CommitMetrics(sm).IsOk());

                const ScreenLayout& l = adapter.Layout();
                CHECK(ctx, l.active && !l.minimized);
                CHECK(ctx, l.scaleFactor > 0.0f);
                CHECK(ctx, ApproxF(l.effectiveDpr, MinF(prof.rawDpr, cfg.maxDpr), 1e-6f));
                CHECK(ctx, l.framebufferSize.width >= 1u && l.framebufferSize.height >= 1u);
                CHECK(ctx, l.framebufferRect.width >= 1u && l.framebufferRect.height >= 1u);
                CHECK(ctx, l.internalRenderTargetSize.width == l.framebufferRect.width);
                CHECK(ctx, l.internalRenderTargetSize.height == l.framebufferRect.height);

                // Anti-double-deduction invariant:
                // InsetAll and Ignore MUST ALWAYS produce zero extra uiDesignPadding.
                if (cfg.safePolicy != SafeAreaPolicy::WorldFullBleed_UIInset) {
                    CHECK(ctx, l.uiDesignPadding.ApproxEquals(SafeAreaInsets{0.0f, 0.0f, 0.0f, 0.0f}, 1e-6f));
                } else {
                    // WorldFullBleed_UIInset: padding is non-negative and strictly derived
                    // from intersection of effectiveRect and safeAreaLogical (never double-deducted).
                    CHECK(ctx, l.uiDesignPadding.top >= 0.0f && l.uiDesignPadding.bottom >= 0.0f &&
                                   l.uiDesignPadding.left >= 0.0f && l.uiDesignPadding.right >= 0.0f);
                    const float expectedPadTop =
                        MaxF(0.0f, l.uiSafeLogicalRect.position.y - l.effectiveRect.position.y) / l.scaleFactor;
                    const float expectedPadBot =
                        MaxF(0.0f, l.effectiveRect.End().y - l.uiSafeLogicalRect.End().y) / l.scaleFactor;
                    const float expectedPadLeft =
                        MaxF(0.0f, l.uiSafeLogicalRect.position.x - l.effectiveRect.position.x) / l.scaleFactor;
                    const float expectedPadRight =
                        MaxF(0.0f, l.effectiveRect.End().x - l.uiSafeLogicalRect.End().x) / l.scaleFactor;
                    CHECK(ctx, ApproxF(l.uiDesignPadding.top, expectedPadTop, 1e-4f));
                    CHECK(ctx, ApproxF(l.uiDesignPadding.bottom, expectedPadBot, 1e-4f));
                    CHECK(ctx, ApproxF(l.uiDesignPadding.left, expectedPadLeft, 1e-4f));
                    CHECK(ctx, ApproxF(l.uiDesignPadding.right, expectedPadRight, 1e-4f));
                }

                // ScaleMode geometric invariants.
                if (cfg.scaleMode == ScaleMode::Expand) {
                    CHECK(ctx, l.logicalCanvasSize.x >= prof.designW - 1e-3f);
                    CHECK(ctx, l.logicalCanvasSize.y >= prof.designH - 1e-3f);
                    CHECK(ctx, l.effectiveRect.ApproxEquals(l.worldHostRect, 1e-4f));
                } else if (cfg.scaleMode == ScaleMode::Letterbox) {
                    CHECK(ctx, l.logicalCanvasSize.ApproxEquals(Vec2(prof.designW, prof.designH), 1e-4f));
                    CHECK(ctx, l.effectiveRect.position.x >= l.worldHostRect.position.x - 1e-4f);
                    CHECK(ctx, l.effectiveRect.position.y >= l.worldHostRect.position.y - 1e-4f);
                    CHECK(ctx, l.effectiveRect.End().x <= l.worldHostRect.End().x + 1e-4f);
                    CHECK(ctx, l.effectiveRect.End().y <= l.worldHostRect.End().y + 1e-4f);
                } else if (cfg.scaleMode == ScaleMode::Cover) {
                    CHECK(ctx, l.logicalCanvasSize.ApproxEquals(Vec2(prof.designW, prof.designH), 1e-4f));
                    CHECK(ctx, l.effectiveRect.ApproxEquals(l.worldHostRect, 1e-4f));
                    CHECK(ctx, l.viewportOffset.x <= l.worldHostRect.position.x + 1e-4f);
                    CHECK(ctx, l.viewportOffset.y <= l.worldHostRect.position.y + 1e-4f);
                } else if (cfg.scaleMode == ScaleMode::FitWidth) {
                    CHECK(ctx, ApproxF(l.logicalCanvasSize.x, prof.designW, 1e-3f));
                } else if (cfg.scaleMode == ScaleMode::FitHeight) {
                    CHECK(ctx, ApproxF(l.logicalCanvasSize.y, prof.designH, 1e-3f));
                }

                // uiSafeLogicalRect must stay inside effectiveRect.
                CHECK(ctx, l.uiSafeLogicalRect.position.x >= l.effectiveRect.position.x - 1e-4f);
                CHECK(ctx, l.uiSafeLogicalRect.position.y >= l.effectiveRect.position.y - 1e-4f);
                CHECK(ctx, l.uiSafeLogicalRect.End().x <= l.effectiveRect.End().x + 1e-4f);
                CHECK(ctx, l.uiSafeLogicalRect.End().y <= l.effectiveRect.End().y + 1e-4f);

                // Host <-> Design exact center & 4 corners roundtrip inside effectiveRect.
                const Vec2 center = l.effectiveRect.Center();
                const HostToDesignResult hd = l.HostToDesign(center);
                CHECK(ctx, hd.IsInside());
                const Result<Vec2> dh = l.DesignToHost(hd.designPos);
                CHECK(ctx, dh.IsOk() && dh.Value().ApproxEquals(center, 1e-3f));

                // Hash key layout fields into deterministic digest.
                stats.digest.MixQuantized(l.scaleFactor, 10000.0);
                stats.digest.MixVec2(l.viewportOffset, 1000.0);
                stats.digest.MixVec2(l.logicalCanvasSize, 1000.0);
                stats.digest.MixRect2(l.effectiveRect, 1000.0);
                stats.digest.MixSafeInsets(l.uiDesignPadding, 1000.0);
                stats.digest.MixPixelRect(l.framebufferRect);
                stats.digest.MixU32(l.framebufferSize.width);
                stats.digest.MixU32(l.framebufferSize.height);

                CHECK(ctx, recordedLayouts.TryPushBack(l));
            }
        }
    }
    CHECK(ctx, recordedLayouts.Size() == 90u);

    // 2. 9:19.5 Notch exact anti-double-deduction in Letterbox (390x844, design 720x1280).
    // s = 390/720 = 0.5416667, contentH = 693.3333, blackBar = (844 - 693.3333)/2 = 75.3333.
    {
        ScreenAdapterConfig cfg{};
        cfg.designWidth = 720.0f;
        cfg.designHeight = 1280.0f;
        cfg.scaleMode = ScaleMode::Letterbox;
        cfg.safePolicy = SafeAreaPolicy::WorldFullBleed_UIInset;
        cfg.maxDpr = 2.0f;

        ScreenAdapter adapter;
        CHECK(ctx, adapter.Configure(cfg).IsOk());

        // Case A: standard iPhone notch (top=59, bottom=34) BOTH absorbed completely by 75.333px black bars!
        SurfaceMetrics notchAbsorbed{};
        notchAbsorbed.logicalWidth = 390u;
        notchAbsorbed.logicalHeight = 844u;
        notchAbsorbed.physicalWidth = 1170u;
        notchAbsorbed.physicalHeight = 2532u;
        notchAbsorbed.rawDpr = 3.0f;
        notchAbsorbed.safeArea = SafeAreaInsets{59.0f, 34.0f, 0.0f, 0.0f};
        CHECK(ctx, adapter.CommitMetrics(notchAbsorbed).IsOk());
        const ScreenLayout& la = adapter.Layout();
        CHECK(ctx, la.uiDesignPadding.ApproxEquals(SafeAreaInsets{0.0f, 0.0f, 0.0f, 0.0f}, 1e-4f));
        // Capped DPR 3 -> 2: physical 1170x2532 * (2/3) = 780x1688 (no double-DPR!).
        CHECK(ctx, la.framebufferSize == Extent2U{780u, 1688u});
        // Clicks inside top/bottom letterbox black bars rejected!
        CHECK(ctx, la.HostToDesign(Vec2(195.0f, 30.0f)).status == HostToDesignStatus::OutsideViewport);
        CHECK(ctx, la.HostToDesign(Vec2(195.0f, 820.0f)).status == HostToDesignStatus::OutsideViewport);
        CHECK(ctx, la.HostToDesign(Vec2(195.0f, 422.0f)).IsInside());

        // Case B: deep top/bottom notch (top=95, bottom=85 > 75.3333) -> only excess deducted!
        SurfaceMetrics notchOverflow = notchAbsorbed;
        notchOverflow.safeArea = SafeAreaInsets{95.0f, 85.0f, 0.0f, 0.0f};
        CHECK(ctx, adapter.CommitMetrics(notchOverflow).IsOk());
        const ScreenLayout& lb = adapter.Layout();
        const float s = 390.0f / 720.0f;
        const float bar = (844.0f - 1280.0f * s) * 0.5f;
        CHECK(ctx, ApproxF(lb.uiDesignPadding.top, (95.0f - bar) / s, 1e-3f));
        CHECK(ctx, ApproxF(lb.uiDesignPadding.bottom, (85.0f - bar) / s, 1e-3f));
        CHECK(ctx, ApproxF(lb.uiDesignPadding.left, 0.0f, 1e-5f));
        CHECK(ctx, ApproxF(lb.uiDesignPadding.right, 0.0f, 1e-5f));
        stats.digest.MixSafeInsets(lb.uiDesignPadding, 1000.0);
    }

    // 3. 21:9 Ultrawide horizontal pillarbox anti-double-deduction (2520x1080, design 1280x720).
    // s = 1080/720 = 1.5, contentW = 1920, pillarBar = (2520 - 1920)/2 = 300.
    {
        ScreenAdapterConfig cfg{};
        cfg.designWidth = 1280.0f;
        cfg.designHeight = 720.0f;
        cfg.scaleMode = ScaleMode::Letterbox;
        cfg.safePolicy = SafeAreaPolicy::WorldFullBleed_UIInset;
        cfg.maxDpr = 2.0f;

        ScreenAdapter adapter;
        CHECK(ctx, adapter.Configure(cfg).IsOk());

        SurfaceMetrics uw1{};
        uw1.logicalWidth = 2520u;
        uw1.logicalHeight = 1080u;
        uw1.rawDpr = 1.0f;
        uw1.safeArea = SafeAreaInsets{0.0f, 0.0f, 120.0f, 120.0f}; // < 300 pillarbox -> 0 padding!
        CHECK(ctx, adapter.CommitMetrics(uw1).IsOk());
        CHECK(ctx, ApproxF(adapter.Layout().scaleFactor, 1.5f, 1e-6f));
        CHECK(ctx, ApproxF(adapter.Layout().viewportOffset.x, 300.0f, 1e-4f));
        CHECK(ctx, adapter.Layout().uiDesignPadding.ApproxEquals(SafeAreaInsets{0.0f, 0.0f, 0.0f, 0.0f}, 1e-5f));
        // Left & right pillarbox clicks rejected, just-inside accepted.
        CHECK(ctx, adapter.HostToDesign(Vec2(150.0f, 540.0f)).status == HostToDesignStatus::OutsideViewport);
        CHECK(ctx, adapter.HostToDesign(Vec2(2400.0f, 540.0f)).status == HostToDesignStatus::OutsideViewport);
        CHECK(ctx, adapter.HostToDesign(Vec2(300.5f, 540.0f)).IsInside());
        CHECK(ctx, adapter.HostToDesign(Vec2(2219.5f, 540.0f)).IsInside());

        // Now left inset 360 (> 300 bar), right inset 390 (> 300 bar) -> excess = (60/1.5=40, 90/1.5=60).
        SurfaceMetrics uw2 = uw1;
        uw2.safeArea = SafeAreaInsets{0.0f, 0.0f, 360.0f, 390.0f};
        CHECK(ctx, adapter.CommitMetrics(uw2).IsOk());
        CHECK(ctx, ApproxF(adapter.Layout().uiDesignPadding.left, 40.0f, 1e-4f));
        CHECK(ctx, ApproxF(adapter.Layout().uiDesignPadding.right, 60.0f, 1e-4f));
        stats.digest.MixSafeInsets(adapter.Layout().uiDesignPadding, 1000.0);
    }

    // 4. Temporary Occlusion Isolation (IME, HostControl capsule, Hinge) + 4-side trimming + capacity 8/9.
    {
        ScreenAdapterConfig cfg{};
        cfg.designWidth = 720.0f;
        cfg.designHeight = 1280.0f;
        cfg.scaleMode = ScaleMode::Expand;
        cfg.safePolicy = SafeAreaPolicy::WorldFullBleed_UIInset;

        ScreenAdapter adapter;
        CHECK(ctx, adapter.Configure(cfg).IsOk());

        SurfaceMetrics base{};
        base.revision = 1u;
        base.logicalWidth = 390u;
        base.logicalHeight = 844u;
        base.rawDpr = 3.0f;
        base.safeArea = SafeAreaInsets{59.0f, 34.0f, 0.0f, 0.0f};
        CHECK(ctx, adapter.CommitMetrics(base).IsOk());
        const ScreenLayout baseLayout = adapter.Layout();
        CHECK(ctx, baseLayout.uiUnoccludedLogicalRect.ApproxEquals(baseLayout.uiSafeLogicalRect, 1e-5f));

        // Add capsule (top) + IME (bottom) + left edge widget + right edge widget.
        SurfaceMetrics occ = base;
        occ.revision = 2u;
        CHECK(ctx, occ.TryAddOcclusion(OcclusionKind::HostControl, Rect2(Vec2(296.0f, 59.0f), Vec2(87.0f, 32.0f))));
        CHECK(ctx, occ.TryAddOcclusion(OcclusionKind::IME, Rect2(Vec2(0.0f, 520.0f), Vec2(390.0f, 324.0f))));
        CHECK(ctx, adapter.CommitMetrics(occ).IsOk());
        const ScreenLayout occLayout = adapter.Layout();

        // Permanent safe area & uiDesignPadding MUST be 100% invariant under temporary occlusions!
        CHECK(ctx, occLayout.safeAreaLogical.ApproxEquals(baseLayout.safeAreaLogical, 1e-5f));
        CHECK(ctx, occLayout.uiSafeLogicalRect.ApproxEquals(baseLayout.uiSafeLogicalRect, 1e-5f));
        CHECK(ctx, occLayout.uiSafeDesignRect.ApproxEquals(baseLayout.uiSafeDesignRect, 1e-5f));
        CHECK(ctx, occLayout.uiDesignPadding.ApproxEquals(baseLayout.uiDesignPadding, 1e-5f));
        CHECK(ctx, occLayout.HasOcclusion(OcclusionKind::HostControl));
        CHECK(ctx, occLayout.HasOcclusion(OcclusionKind::IME));
        CHECK(ctx, !occLayout.HasOcclusion(OcclusionKind::Hinge));
        CHECK(ctx, occLayout.uiUnoccludedLogicalRect.Area() < baseLayout.uiSafeLogicalRect.Area());
        CHECK(ctx, occLayout.uiUnoccludedLogicalRect.End().y <= 520.0f + 1e-4f);
        stats.digest.MixRect2(occLayout.uiUnoccludedLogicalRect, 1000.0);

        // Dismiss temporary occlusions -> uiUnoccludedLogicalRect restores identically.
        SurfaceMetrics dismissed = base;
        dismissed.revision = 3u;
        CHECK(ctx, adapter.CommitMetrics(dismissed).IsOk());
        CHECK(ctx, adapter.Layout().uiUnoccludedLogicalRect.ApproxEquals(baseLayout.uiSafeLogicalRect, 1e-5f));

        // Fill up to kMaxOcclusions (8) succeeds; 9th rejected by TryAddOcclusion.
        SurfaceMetrics maxOcc = base;
        maxOcc.revision = 4u;
        for (size_t i = 0; i < SurfaceMetrics::kMaxOcclusions; ++i) {
            CHECK(ctx, maxOcc.TryAddOcclusion(OcclusionKind::Hinge,
                                              Rect2(Vec2(static_cast<float>(i * 2), 60.0f), Vec2(2.0f, 10.0f))));
        }
        CHECK(ctx, !maxOcc.TryAddOcclusion(OcclusionKind::Hinge, Rect2(Vec2(0.0f, 0.0f), Vec2(2.0f, 2.0f))));
        CHECK(ctx, maxOcc.occlusionCount == SurfaceMetrics::kMaxOcclusions);
        CHECK(ctx, adapter.CommitMetrics(maxOcc).IsOk());
        CHECK(ctx, adapter.Layout().ActiveOcclusions().Size() == SurfaceMetrics::kMaxOcclusions);
    }

    // 5. DPR invariance (1.0, 1.25, 1.5, 2.0, 2.5, 3.0, 4.0) & renderScale isolation (0.25..2.0).
    {
        ScreenAdapterConfig cfg{};
        cfg.designWidth = 1280.0f;
        cfg.designHeight = 720.0f;
        cfg.scaleMode = ScaleMode::Expand;
        cfg.safePolicy = SafeAreaPolicy::WorldFullBleed_UIInset;
        cfg.maxDpr = 2.0f;
        cfg.renderScale = 1.0f;

        ScreenAdapter adapter;
        CHECK(ctx, adapter.Configure(cfg).IsOk());

        const float dprs[7] = {1.0f, 1.25f, 1.5f, 2.0f, 2.5f, 3.0f, 4.0f};
        Vec2 refHit{};
        for (int i = 0; i < 7; ++i) {
            SurfaceMetrics sm{};
            sm.logicalWidth = 1024u;
            sm.logicalHeight = 768u;
            sm.rawDpr = dprs[i];
            sm.safeArea = SafeAreaInsets{20.0f, 16.0f, 10.0f, 10.0f};
            CHECK(ctx, adapter.CommitMetrics(sm).IsOk());
            const ScreenLayout& l = adapter.Layout();
            const HostToDesignResult hit = l.HostToDesign(Vec2(333.0f, 511.0f));
            CHECK(ctx, hit.IsInside());
            if (i == 0) {
                refHit = hit.designPos;
            } else {
                CHECK(ctx, hit.designPos.ApproxEquals(refHit, 1e-6f));
            }
            const float expectedEff = MinF(dprs[i], 2.0f);
            CHECK(ctx, ApproxF(l.effectiveDpr, expectedEff, 1e-6f));
            const uint32_t expectedFbW = static_cast<uint32_t>(std::floor(1024.0f * expectedEff + 0.5f));
            const uint32_t expectedFbH = static_cast<uint32_t>(std::floor(768.0f * expectedEff + 0.5f));
            CHECK(ctx, l.framebufferSize == Extent2U{expectedFbW, expectedFbH});
            stats.digest.MixU32(l.framebufferSize.width);
            stats.digest.MixU32(l.framebufferSize.height);
        }

        const ScreenLayout refLayout = adapter.Layout();
        const float scales[6] = {0.25f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f};
        for (int i = 0; i < 6; ++i) {
            ScreenAdapterConfig sc = cfg;
            sc.renderScale = scales[i];
            CHECK(ctx, adapter.UpdateConfig(sc).IsOk());
            const ScreenLayout& sl = adapter.Layout();
            CHECK(ctx, ApproxF(sl.scaleFactor, refLayout.scaleFactor, 1e-6f));
            CHECK(ctx, sl.effectiveRect.ApproxEquals(refLayout.effectiveRect, 1e-6f));
            CHECK(ctx, sl.uiDesignPadding.ApproxEquals(refLayout.uiDesignPadding, 1e-6f));
            CHECK(ctx, sl.framebufferRect == refLayout.framebufferRect);
            CHECK(ctx, sl.HostToDesign(Vec2(333.0f, 511.0f)).designPos.ApproxEquals(refHit, 1e-6f));
            const uint32_t expectedRtW = static_cast<uint32_t>(
                std::floor(static_cast<float>(refLayout.framebufferRect.width) * scales[i] + 0.5f));
            const uint32_t expectedRtH = static_cast<uint32_t>(
                std::floor(static_cast<float>(refLayout.framebufferRect.height) * scales[i] + 0.5f));
            CHECK(ctx, sl.internalRenderTargetSize == Extent2U{expectedRtW, expectedRtH});
            stats.digest.MixU32(sl.internalRenderTargetSize.width);
            stats.digest.MixU32(sl.internalRenderTargetSize.height);
        }
    }

    // 6. Seam-free split-screen rounding (odd pixels, 2-way, 3-way, 4-quadrant, fractional DPR) + ComputeClipPixelRect.
    {
        const uint32_t oddWidths[3] = {801u, 1365u, 393u};
        const uint32_t oddHeights[3] = {601u, 767u, 852u};
        const float dprs[3] = {1.25f, 1.5f, 1.75f};

        for (int c = 0; c < 3; ++c) {
            SurfaceMetrics sm{};
            sm.logicalWidth = oddWidths[c];
            sm.logicalHeight = oddHeights[c];
            sm.rawDpr = dprs[c];

            ScreenAdapterConfig cfg{};
            cfg.designWidth = 400.0f;
            cfg.designHeight = 300.0f;
            cfg.scaleMode = ScaleMode::Expand;
            cfg.maxDpr = 2.0f;

            // 3-way uneven horizontal split: [0, 1/3], [1/3, 2/3], [2/3, 1].
            const float x0 = 0.0f;
            const float x1 = 1.0f / 3.0f;
            const float x2 = 2.0f / 3.0f;
            const NormalizedViewport panes[3] = {
                {x0, 0.0f, x1 - x0, 1.0f},
                {x1, 0.0f, x2 - x1, 1.0f},
                {x2, 0.0f, 1.0f - x2, 1.0f},
            };
            ScreenLayout layouts[3]{};
            for (int k = 0; k < 3; ++k) {
                ScreenAdapter a;
                CHECK(ctx, a.Configure(cfg, panes[k]).IsOk());
                CHECK(ctx, a.CommitMetrics(sm).IsOk());
                layouts[k] = a.Layout();
            }
            // Zero logical gap/overlap between adjacent panes.
            CHECK(ctx, ApproxF(layouts[0].normalizedViewportLogical.End().x,
                               layouts[1].normalizedViewportLogical.position.x, 1e-6f));
            CHECK(ctx, ApproxF(layouts[1].normalizedViewportLogical.End().x,
                               layouts[2].normalizedViewportLogical.position.x, 1e-6f));
            const float sumLogW = layouts[0].normalizedViewportLogical.size.x +
                                  layouts[1].normalizedViewportLogical.size.x +
                                  layouts[2].normalizedViewportLogical.size.x;
            CHECK(ctx, ApproxF(sumLogW, static_cast<float>(oddWidths[c]), 1e-5f));

            // Zero framebuffer pixel gap/overlap between adjacent panes.
            CHECK(ctx, layouts[0].framebufferRect.x + static_cast<int32_t>(layouts[0].framebufferRect.width) ==
                           layouts[1].framebufferRect.x);
            CHECK(ctx, layouts[1].framebufferRect.x + static_cast<int32_t>(layouts[1].framebufferRect.width) ==
                           layouts[2].framebufferRect.x);
            const uint32_t sumFbW =
                layouts[0].framebufferRect.width + layouts[1].framebufferRect.width + layouts[2].framebufferRect.width;
            CHECK(ctx, sumFbW == layouts[0].framebufferSize.width);
            stats.digest.MixPixelRect(layouts[0].framebufferRect);
            stats.digest.MixPixelRect(layouts[1].framebufferRect);
            stats.digest.MixPixelRect(layouts[2].framebufferRect);

            // 4-way quadrant split seam check.
            const NormalizedViewport quads[4] = {
                {0.0f, 0.0f, 0.5f, 0.5f},
                {0.5f, 0.0f, 0.5f, 0.5f},
                {0.0f, 0.5f, 0.5f, 0.5f},
                {0.5f, 0.5f, 0.5f, 0.5f},
            };
            ScreenLayout qL[4]{};
            for (int q = 0; q < 4; ++q) {
                ScreenAdapter a;
                CHECK(ctx, a.Configure(cfg, quads[q]).IsOk());
                CHECK(ctx, a.CommitMetrics(sm).IsOk());
                qL[q] = a.Layout();
            }
            CHECK(ctx, qL[0].framebufferRect.x + static_cast<int32_t>(qL[0].framebufferRect.width) ==
                           qL[1].framebufferRect.x);
            CHECK(ctx, qL[0].framebufferRect.y + static_cast<int32_t>(qL[0].framebufferRect.height) ==
                           qL[2].framebufferRect.y);
            CHECK(ctx, qL[0].framebufferRect.height + qL[2].framebufferRect.height == qL[0].framebufferSize.height);
            CHECK(ctx, qL[2].framebufferRect.width + qL[3].framebufferRect.width == qL[0].framebufferSize.width);
        }

        // ComputeClipPixelRect: floor min, ceil max, intersect with framebufferRect.
        ScreenAdapter clipAdapter;
        ScreenAdapterConfig clipCfg{};
        clipCfg.designWidth = 400.0f;
        clipCfg.designHeight = 400.0f;
        clipCfg.scaleMode = ScaleMode::Letterbox;
        CHECK(ctx, clipAdapter.Configure(clipCfg).IsOk());
        SurfaceMetrics clipSm{};
        clipSm.logicalWidth = 800u;
        clipSm.logicalHeight = 400u;
        clipSm.rawDpr = 1.5f;
        CHECK(ctx, clipAdapter.CommitMetrics(clipSm).IsOk());
        const ScreenLayout& cl = clipAdapter.Layout();
        // Effective rect is [200, 600] x [0, 400] -> framebuffer [300, 900] x [0, 600].
        // Clip overlapping left pillarbox [100.3, 250.2] x [10.1, 20.9] clamps minX to 300.
        const PixelRect clipA = cl.ComputeClipPixelRect(Rect2(Vec2(100.3f, 10.1f), Vec2(149.9f, 10.8f)));
        CHECK(ctx, clipA.x == cl.framebufferRect.x);
        CHECK(ctx, clipA.y == static_cast<int32_t>(std::floor(10.1f * 1.5f)));
        CHECK(ctx, clipA.x + static_cast<int32_t>(clipA.width) == static_cast<int32_t>(std::ceil(250.2f * 1.5f)));
        CHECK(ctx, clipA.y + static_cast<int32_t>(clipA.height) == static_cast<int32_t>(std::ceil(20.9f * 1.5f)));
        // Clip completely inside left pillarbox -> zero area.
        const PixelRect clipOut = cl.ComputeClipPixelRect(Rect2(Vec2(10.0f, 10.0f), Vec2(50.0f, 50.0f)));
        CHECK(ctx, clipOut.width == 0u || clipOut.height == 0u);
        stats.digest.MixPixelRect(clipA);
        stats.digest.MixPixelRect(clipOut);
    }

    // 7. Portrait <-> Landscape 90-degree rotation + minimize (0x0) + restore revision chain.
    {
        ScreenAdapter adapter;
        ScreenAdapterConfig cfg{};
        cfg.designWidth = 720.0f;
        cfg.designHeight = 1280.0f;
        cfg.scaleMode = ScaleMode::Expand;
        cfg.safePolicy = SafeAreaPolicy::WorldFullBleed_UIInset;
        CHECK(ctx, adapter.Configure(cfg).IsOk());

        SurfaceMetrics seq[4]{};
        seq[0].logicalWidth = 390u;
        seq[0].logicalHeight = 844u;
        seq[0].rawDpr = 3.0f;
        seq[0].safeArea = SafeAreaInsets{59.0f, 34.0f, 0.0f, 0.0f};
        seq[1].logicalWidth = 844u;
        seq[1].logicalHeight = 390u;
        seq[1].rawDpr = 3.0f;
        seq[1].safeArea = SafeAreaInsets{0.0f, 21.0f, 59.0f, 59.0f};
        seq[2].logicalWidth = 0u;
        seq[2].logicalHeight = 0u;
        seq[2].rawDpr = 3.0f;
        seq[3] = seq[0];

        uint64_t prevRev = 0;
        for (int i = 0; i < 4; ++i) {
            CHECK(ctx, adapter.CommitMetrics(seq[i]).IsOk());
            CHECK(ctx, adapter.MetricsRevision() > prevRev);
            prevRev = adapter.MetricsRevision();
            if (i == 2) {
                CHECK(ctx, adapter.Layout().minimized && !adapter.Layout().active);
                CHECK(ctx, adapter.Layout().ComputeClipPixelRect(Rect2(Vec2(0.0f, 0.0f), Vec2(10.0f, 10.0f))) ==
                               PixelRect{0, 0, 0, 0});
            } else {
                CHECK(ctx, adapter.Layout().active && !adapter.Layout().minimized);
            }
            stats.digest.MixU64(prevRev);
            stats.digest.MixBool(adapter.Layout().active);
        }
    }

    recordedLayouts.Reset();
}

// ============================================================================
// Suite 2: Screen <-> World Roundtrip, Geometric Invariants, PixelSnap,
// Rotated Bounds Clamping, Shortest-Arc Interp, Multi-Viewport & Stale Guards
// ============================================================================
void RunSuiteRoundtrip(RunnerContext& ctx, SuiteStats& stats, AllocatorContext alloc) {
    ctx.current = &stats;

    Pcg32 rng;
    rng.Seed(UINT64_C(0x20261215CA2D0009), UINT64_C(0x524F554E44545249));

    float maxS2W2SErr = 0.0f;
    float maxW2S2WErr = 0.0f;
    float maxIsoDistErr = 0.0f;

    // 1. Property-based randomized Screen<->World roundtrip across all 6 aspect profiles,
    // all 5 ScaleModes, varied positions, rotations, and zooms.
    constexpr uint32_t kFuzzTrials = 300u;
    for (uint32_t t = 0; t < kFuzzTrials; ++t) {
        const AspectProfile& prof = kAspectProfiles[t % 6u];
        const ScaleMode mode = kAllScaleModes[(t / 6u) % 5u];
        const SafeAreaPolicy policy = kAllSafePolicies[(t / 30u) % 3u];

        ScreenAdapterConfig cfg{};
        cfg.designWidth = prof.designW;
        cfg.designHeight = prof.designH;
        cfg.scaleMode = mode;
        cfg.safePolicy = policy;
        cfg.maxDpr = 2.0f;

        SurfaceMetrics sm{};
        sm.logicalWidth = prof.logicalW;
        sm.logicalHeight = prof.logicalH;
        sm.rawDpr = prof.rawDpr;
        sm.safeArea = prof.safeArea;

        // Also exercise split-screen normalized viewports on every 5th trial.
        NormalizedViewport vp{};
        if (t % 5u == 4u) {
            vp = NormalizedViewport{0.25f, 0.1f, 0.6f, 0.8f};
        }

        const Result<ScreenLayout> layoutRes = ComputeScreenLayout(sm, cfg, vp, 0u);
        CHECK(ctx, layoutRes.IsOk());
        if (layoutRes.IsErr()) {
            continue;
        }
        const ScreenLayout& layout = layoutRes.Value();

        Camera2DState cam{};
        cam.position = Vec2((rng.NextFloat01() * 2.0f - 1.0f) * 5000.0f, (rng.NextFloat01() * 2.0f - 1.0f) * 5000.0f);
        // Mix exact canonical angles and arbitrary angles.
        if (t % 7u == 0u) {
            cam.rotation = static_cast<float>((t / 7u) % 8u) * (kPi * 0.25f) - kPi;
        } else {
            cam.rotation = (rng.NextFloat01() * 2.0f - 1.0f) * (2.0f * kTwoPi);
        }
        // Wide zoom range [0.1, 16.0] via pure IEEE-754 arithmetic (zero libm pow divergence).
        const float zu = rng.NextFloat01();
        cam.zoom = 0.1f + 15.9f * zu * zu;

        const Result<ViewProj2D> vpRes = BuildViewProj2D(layout, cam, false);
        CHECK(ctx, vpRes.IsOk() && vpRes.Value().valid);
        if (vpRes.IsErr()) {
            continue;
        }
        const ViewProj2D& v = vpRes.Value();

        // Matrix inverse identity: worldToScreen * screenToWorld ≈ I, worldToCanvas * canvasToWorld ≈ I.
        const Mat3 idScreen = v.worldToScreen.Multiply(v.screenToWorld);
        const Mat3 idCanvas = v.worldToCanvas.Multiply(v.canvasToWorld);
        CHECK(ctx, IsApproxIdentityAffine(idScreen, v.worldToScreen));
        CHECK(ctx, IsApproxIdentityAffine(idCanvas, v.worldToCanvas));

        // Camera center maps to effectiveRect.Center() AND NDC (0, 0) in ALL 5 ScaleModes!
        const Result<ProjectedPoint2D> camCenterProj = TransformWorldToScreen(v, layout, cam.position);
        CHECK(ctx, camCenterProj.IsOk() && camCenterProj.Value().insideViewport);
        CHECK(ctx, camCenterProj.Value().screenLogicalPos.ApproxEquals(layout.effectiveRect.Center(), 2e-2f));
        const Vec2 ndcCenter = v.worldToNdc.ApplyPoint(cam.position);
        CHECK(ctx, ndcCenter.ApproxEquals(Vec2(0.0f, 0.0f), 1e-4f));

        // 4 corners + center + 2 random interior points roundtrip.
        const Rect2 er = layout.effectiveRect;
        const Vec2 pts[7] = {
            er.position,
            Vec2(er.End().x, er.position.y),
            Vec2(er.position.x, er.End().y),
            er.End(),
            er.Center(),
            Vec2(er.position.x + rng.NextFloat01() * er.size.x, er.position.y + rng.NextFloat01() * er.size.y),
            Vec2(er.position.x + rng.NextFloat01() * er.size.x, er.position.y + rng.NextFloat01() * er.size.y),
        };

        Vec2 worldPts[7]{};
        const float screenTol = 0.05f;
        const float worldTol = MaxF(0.05f, 0.05f / (layout.scaleFactor * cam.zoom));

        for (int k = 0; k < 7; ++k) {
            const Result<Vec2> wRes = TransformScreenToWorld(v, layout, pts[k], 1e-4f);
            CHECK(ctx, wRes.IsOk());
            worldPts[k] = wRes.Value();

            const Result<ProjectedPoint2D> sBack = TransformWorldToScreen(v, layout, worldPts[k], 0.1f);
            CHECK(ctx, sBack.IsOk() && sBack.Value().insideViewport);
            const float errS = (sBack.Value().screenLogicalPos - pts[k]).Length();
            if (errS > maxS2W2SErr) {
                maxS2W2SErr = errS;
            }
            CHECK(ctx, errS <= screenTol);

            const Result<Vec2> wBack = TransformScreenToWorld(v, layout, sBack.Value().screenLogicalPos, 0.1f);
            CHECK(ctx, wBack.IsOk());
            const float errW = (wBack.Value() - worldPts[k]).Length();
            if (errW > maxW2S2WErr) {
                maxW2S2WErr = errW;
            }
            CHECK(ctx, errW <= worldTol);
        }

        // Isotropic scaling invariant: world distance * (scaleFactor * zoom) == screen distance!
        const float screenDist = (pts[6] - pts[5]).Length();
        const float worldDist = (worldPts[6] - worldPts[5]).Length();
        const float isoErr = AbsFloat(worldDist * (layout.scaleFactor * cam.zoom) - screenDist);
        if (isoErr > maxIsoDistErr) {
            maxIsoDistErr = isoErr;
        }
        CHECK(ctx, isoErr <= 0.05f);
        stats.digest.MixBool(v.valid);
    }
    CHECK(ctx, maxS2W2SErr < 0.05f);

    // Canonical well-conditioned cross-target roundtrip checkpoints across all 6 aspect profiles.
    for (size_t p = 0; p < 6u; ++p) {
        const AspectProfile& prof = kAspectProfiles[p];
        ScreenAdapterConfig cfg{};
        cfg.designWidth = prof.designW;
        cfg.designHeight = prof.designH;
        cfg.scaleMode = kAllScaleModes[p % 5u];
        cfg.safePolicy = SafeAreaPolicy::WorldFullBleed_UIInset;
        cfg.maxDpr = 2.0f;
        SurfaceMetrics sm{};
        sm.logicalWidth = prof.logicalW;
        sm.logicalHeight = prof.logicalH;
        sm.rawDpr = prof.rawDpr;
        sm.safeArea = prof.safeArea;
        const ScreenLayout l = ComputeScreenLayout(sm, cfg, NormalizedViewport{}, 0u).Value();

        Camera2DState cam{};
        cam.position = Vec2(120.0f - static_cast<float>(p) * 35.0f, -80.0f + static_cast<float>(p) * 25.0f);
        cam.rotation = static_cast<float>(p) * 0.37f;
        cam.zoom = 0.75f + static_cast<float>(p) * 0.4f;
        const ViewProj2D vp = BuildViewProj2D(l, cam, false).Value();

        const Vec2 probeScreen = l.effectiveRect.position + l.effectiveRect.size * 0.37f;
        const Vec2 probeWorld = TransformScreenToWorld(vp, l, probeScreen).Value();
        const ProjectedPoint2D back = TransformWorldToScreen(vp, l, probeWorld).Value();
        CHECK(ctx, back.insideViewport && (back.screenLogicalPos - probeScreen).Length() <= 1e-3f);
        stats.digest.MixVec2(probeWorld, 100.0);
        stats.digest.MixVec2(back.screenLogicalPos, 100.0);
    }

    // 2. Letterbox black-bar rejection & edgeTolerance boundary check.
    {
        ScreenAdapterConfig cfg{};
        cfg.designWidth = 720.0f;
        cfg.designHeight = 1280.0f;
        cfg.scaleMode = ScaleMode::Letterbox;
        SurfaceMetrics sm{};
        sm.logicalWidth = 390u;
        sm.logicalHeight = 844u;
        sm.rawDpr = 3.0f;

        const ScreenLayout l = ComputeScreenLayout(sm, cfg, NormalizedViewport{}, 0u).Value();
        const ViewProj2D vp = BuildViewProj2D(l, Camera2DState{}, false).Value();

        const float topY = l.effectiveRect.position.y;
        // Outside by 0.05 px with default tolerance (1e-4) -> rejected.
        CHECK(ctx, TransformScreenToWorld(vp, l, Vec2(195.0f, topY - 0.05f)).Code() == ErrorCode::InvalidArgument);
        // Outside by 0.05 px with tolerance 0.1 -> accepted.
        CHECK(ctx, TransformScreenToWorld(vp, l, Vec2(195.0f, topY - 0.05f), 0.1f).IsOk());
        // World point far above top edge projects outside viewport -> insideViewport == false.
        const Result<ProjectedPoint2D> offscreen = TransformWorldToScreen(vp, l, Vec2(0.0f, -2000.0f));
        CHECK(ctx, offscreen.IsOk() && !offscreen.Value().insideViewport);
        stats.digest.MixBool(offscreen.Value().insideViewport);
    }

    // 3. PixelSnap isolation (both axis-aligned and rotated) & visual roundtrip.
    {
        Unique<Camera2DSystem> sys = MakeUnique<Camera2DSystem>(alloc);
        CHECK(ctx, static_cast<bool>(sys));

        ScreenAdapterConfig cfg{};
        cfg.designWidth = 320.0f;
        cfg.designHeight = 180.0f;
        cfg.scaleMode = ScaleMode::Expand;
        cfg.maxDpr = 2.0f;
        CHECK(ctx, sys->RegisterViewport(1u, cfg).IsOk());

        SurfaceMetrics sm{};
        sm.logicalWidth = 640u;
        sm.logicalHeight = 360u;
        sm.rawDpr = 1.5f;
        CHECK(ctx, sys->CommitSurfaceMetrics(1u, sm).IsOk());

        const float angles[4] = {0.0f, 0.35f, kPi * 0.25f, kPi * 0.5f};
        const float zooms[3] = {0.5f, 1.0f, 2.0f};
        for (int a = 0; a < 4; ++a) {
            for (int z = 0; z < 3; ++z) {
                Camera2DState st{};
                st.position = Vec2(17.37f, -42.83f);
                st.rotation = angles[a];
                st.zoom = zooms[z];
                st.pixelSnap = true;
                CHECK(ctx, sys->SwitchCamera(1u, st).IsOk());

                const Camera2DSnapshot snap = sys->GetSnapshot(1u).Value();
                // Authoritative fixed state NEVER mutated by pixelSnap!
                CHECK(ctx, snap.fixedState.position.ApproxEquals(st.position, 1e-6f));

                const Vec2 center = snap.layout.effectiveRect.Center();
                const Vec2 fixedWorld = sys->ScreenToWorld2D(snap.Token(), center, CameraSample::FixedTick).Value();
                const Vec2 visualWorld =
                    sys->ScreenToWorld2D(snap.Token(), center, CameraSample::InterpolatedVisual).Value();
                CHECK(ctx, fixedWorld.ApproxEquals(st.position, 1e-4f));

                // Snap displacement in world units bounded by sqrt(2)/2 / (scaleFactor * effectiveDpr * zoom).
                const float ppw = snap.layout.scaleFactor * snap.layout.effectiveDpr * st.zoom;
                const float maxSnapWorld = (0.70710678f / ppw) + 1e-4f;
                const float snapDelta = (visualWorld - fixedWorld).Length();
                CHECK(ctx, snapDelta <= maxSnapWorld);

                // Visual projection itself still roundtrips accurately!
                const ProjectedPoint2D visBack =
                    sys->WorldToScreen2D(snap.Token(), visualWorld, CameraSample::InterpolatedVisual).Value();
                CHECK(ctx, visBack.insideViewport && visBack.screenLogicalPos.ApproxEquals(center, 1e-3f));
                stats.digest.MixVec2(visualWorld, 1000.0);
            }
        }
    }

    // 4. Bounds clamping under rotation (visible rotated corners stay inside worldBounds) & small-map auto-center.
    {
        const Rect2 bigBounds(Vec2(-500.0f, -400.0f), Vec2(2000.0f, 1600.0f));
        const Vec2 canvasSize(320.0f, 180.0f);
        const float angles[4] = {0.0f, 0.5f, kPi * 0.25f, kPi * 0.5f};

        for (int a = 0; a < 4; ++a) {
            const Vec2 extremeTargets[4] = {
                Vec2(-5000.0f, -5000.0f),
                Vec2(5000.0f, -5000.0f),
                Vec2(-5000.0f, 5000.0f),
                Vec2(5000.0f, 5000.0f),
            };
            for (int e = 0; e < 4; ++e) {
                const Vec2 clamped = ClampCameraPositionToBounds(extremeTargets[e], angles[a], 1.5f, canvasSize, bigBounds);
                const float hw = (canvasSize.x * 0.5f) / 1.5f;
                const float hh = (canvasSize.y * 0.5f) / 1.5f;
                const float c = std::cos(angles[a]);
                const float s = std::sin(angles[a]);
                const Vec2 localCorners[4] = {Vec2(-hw, -hh), Vec2(hw, -hh), Vec2(-hw, hh), Vec2(hw, hh)};
                for (int k = 0; k < 4; ++k) {
                    const Vec2 worldCorner(clamped.x + localCorners[k].x * c - localCorners[k].y * s,
                                           clamped.y + localCorners[k].x * s + localCorners[k].y * c);
                    CHECK(ctx, worldCorner.x >= bigBounds.position.x - 1e-3f &&
                                   worldCorner.x <= bigBounds.End().x + 1e-3f);
                    CHECK(ctx, worldCorner.y >= bigBounds.position.y - 1e-3f &&
                                   worldCorner.y <= bigBounds.End().y + 1e-3f);
                }
                stats.digest.MixVec2(clamped, 100.0);
            }
        }

        // Dynamic zoom-out past map size smoothly auto-centers without oscillation.
        const Rect2 medMap(Vec2(100.0f, 200.0f), Vec2(400.0f, 300.0f)); // center (300, 350)
        const Vec2 zoomedOut = ClampCameraPositionToBounds(Vec2(999.0f, -999.0f), 0.3f, 0.2f, canvasSize, medMap);
        CHECK(ctx, zoomedOut.ApproxEquals(Vec2(300.0f, 350.0f), 1e-5f));
        stats.digest.MixVec2(zoomedOut, 1000.0);
    }

    // 5. Shortest-arc angle interpolation across +/-pi & multi-viewport capacity/isolation/stale guards.
    {
        Unique<Camera2DSystem> sys = MakeUnique<Camera2DSystem>(alloc);
        CHECK(ctx, static_cast<bool>(sys));

        ScreenAdapterConfig cfg{};
        cfg.designWidth = 400.0f;
        cfg.designHeight = 400.0f;
        cfg.scaleMode = ScaleMode::Expand;

        // Fill all kMaxViewports (8), 9th fails with OutOfCapacity.
        for (uint16_t id = 1u; id <= Camera2DSystem::kMaxViewports; ++id) {
            CHECK(ctx, sys->RegisterViewport(id, cfg).IsOk());
        }
        CHECK(ctx, sys->ActiveViewportCount() == Camera2DSystem::kMaxViewports);
        CHECK(ctx, sys->RegisterViewport(99u, cfg).Code() == ErrorCode::OutOfCapacity);

        // Unregister middle slot (id=4) and reuse it for id=40.
        CHECK(ctx, sys->UnregisterViewport(4u).IsOk());
        CHECK(ctx, !sys->HasViewport(4u));
        CHECK(ctx, sys->UnregisterViewport(4u).Code() == ErrorCode::NotFound);
        CHECK(ctx, sys->RegisterViewport(40u, cfg).IsOk());
        CHECK(ctx, sys->HasViewport(40u));
        CHECK(ctx, sys->ActiveViewportCount() == Camera2DSystem::kMaxViewports);

        SurfaceMetrics sm{};
        sm.logicalWidth = 400u;
        sm.logicalHeight = 400u;
        sm.rawDpr = 1.0f;
        CHECK(ctx, sys->CommitSurfaceMetrics(1u, sm).IsOk());
        CHECK(ctx, sys->CommitSurfaceMetrics(40u, sm).IsOk());

        // Shortest-arc wrap across +/-pi: prev = +3.0 rad, curr = -3.0 rad (diff = +0.283185 rad, NOT -6.0 rad!).
        Camera2DState s0{};
        s0.position = Vec2(0.0f, 0.0f);
        s0.rotation = 3.0f;
        s0.zoom = 1.0f;
        CHECK(ctx, sys->SwitchCamera(1u, s0).IsOk());

        Camera2DState s1 = s0;
        s1.position = Vec2(100.0f, 0.0f);
        s1.rotation = -3.0f;
        s1.zoom = 2.0f;
        CHECK(ctx, sys->StepFixedTick(1u, s1).IsOk());
        CHECK(ctx, sys->StepVisualFrame(1u, 0.5f, 0.0f).IsOk());

        const Camera2DSnapshot mid = sys->GetSnapshot(1u).Value();
        CHECK(ctx, mid.visualState.position.ApproxEquals(Vec2(50.0f, 0.0f), 1e-4f));
        CHECK(ctx, ApproxF(mid.visualState.zoom, 1.5f, 1e-4f));
        // Shortest arc midpoint between +3.0 and -3.0 is pi (3.14159...), distance from 0 is ~pi, NOT 0!
        const float expectedMidRot = 3.0f + (kTwoPi - 6.0f) * 0.5f; // +pi
        CHECK(ctx, ApproxF(mid.visualState.rotation, expectedMidRot, 1e-4f));
        stats.digest.MixQuantized(mid.visualState.rotation, 10000.0);

        // Alpha = 0.0 -> matches s0; Alpha = 1.0 -> matches s1.
        CHECK(ctx, sys->StepVisualFrame(1u, 0.0f, 0.0f).IsOk());
        CHECK(ctx, sys->GetSnapshot(1u).Value().visualState.position.ApproxEquals(s0.position, 1e-5f));
        CHECK(ctx, sys->StepVisualFrame(1u, 1.0f, 0.0f).IsOk());
        CHECK(ctx, sys->GetSnapshot(1u).Value().visualState.position.ApproxEquals(s1.position, 1e-5f));

        // Stale token guards: viewport 40 token untouched while viewport 1 evolved; old vp1 token rejected.
        const SnapshotToken oldVp1 = mid.Token();
        const SnapshotToken curVp1 = sys->GetSnapshotToken(1u).Value();
        CHECK(ctx, curVp1.cameraGeneration > oldVp1.cameraGeneration);
        CHECK(ctx, sys->ScreenToWorld2D(oldVp1, Vec2(200.0f, 200.0f), CameraSample::FixedTick).Code() ==
                       ErrorCode::StaleLease);
        // Bump metricsRevision on vp1 -> VersionMismatch takes precedence over StaleLease.
        SurfaceMetrics sm2 = sm;
        sm2.logicalWidth = 500u;
        CHECK(ctx, sys->CommitSurfaceMetrics(1u, sm2).IsOk());
        CHECK(ctx, sys->ScreenToWorld2D(curVp1, Vec2(200.0f, 200.0f), CameraSample::FixedTick).Code() ==
                       ErrorCode::VersionMismatch);
        CHECK(ctx, sys->WorldToScreen2D(curVp1, Vec2(0.0f, 0.0f), CameraSample::FixedTick).Code() ==
                       ErrorCode::VersionMismatch);
        stats.digest.MixU64(sys->GetSnapshotToken(1u).Value().metricsRevision);
        stats.digest.MixU64(sys->GetSnapshotToken(1u).Value().cameraGeneration);
    }

    (void)maxW2S2WErr;
    (void)maxIsoDistErr;
}

// ============================================================================
// Suite 3: Pause Damping (dt==0), Framerate Independence, Soft Deadzone,
// Lookahead Clamp, Teleport Reset, Trauma-Squared Shake & Reduced Motion
// ============================================================================
void RunSuitePauseDamping(RunnerContext& ctx, SuiteStats& stats, AllocatorContext alloc) {
    ctx.current = &stats;

    // 1. Pause damping invariance: dt == 0 with active offset, velocity, lookahead, and deadzone.
    // Interleaved pause bursts [step, 50x pause, step, 50x pause...] MUST match continuous run bit-for-bit!
    {
        Follow2DConfig cfg{};
        cfg.dampingTauSeconds = 0.22f;
        cfg.deadzoneHalfSize = Vec2(12.0f, 8.0f);
        cfg.deadzoneSoftness = 16.0f;
        cfg.lookaheadTime = 0.35f;
        cfg.maxLookaheadDistance = 90.0f;
        cfg.lookaheadTauSeconds = 0.12f;

        Camera2DController pausedCtrl;
        Camera2DController contCtrl;
        CHECK(ctx, pausedCtrl.SetFollowConfig(cfg).IsOk());
        CHECK(ctx, contCtrl.SetFollowConfig(cfg).IsOk());
        CHECK(ctx, pausedCtrl.Teleport(Vec2(10.0f, -20.0f)).IsOk());
        CHECK(ctx, contCtrl.Teleport(Vec2(10.0f, -20.0f)).IsOk());

        Array<Vec2> pausedTrail(alloc);
        CHECK(ctx, pausedTrail.Reserve(64u));

        const float dt = 1.0f / 60.0f;
        for (int step = 0; step < 60; ++step) {
            const float t = static_cast<float>(step) * dt;
            const Vec2 target(10.0f + 220.0f * t, -20.0f + 140.0f * std::sin(t * 3.0f));
            const Vec2 vel(220.0f, 420.0f * std::cos(t * 3.0f));
            CHECK(ctx, pausedCtrl.SetTarget(target, vel).IsOk());
            CHECK(ctx, contCtrl.SetTarget(target, vel).IsOk());

            const Vec2 beforePausePos = pausedCtrl.FollowPosition();
            const Vec2 beforePauseLook = pausedCtrl.LookaheadOffset();
            // Inject 25 paused frames (dt == 0) before every real step.
            for (int p = 0; p < 25; ++p) {
                const Result<Vec2> pr = pausedCtrl.StepFollow(0.0f);
                CHECK(ctx, pr.IsOk());
                CHECK(ctx, pr.Value().x == beforePausePos.x && pr.Value().y == beforePausePos.y);
                CHECK(ctx, pausedCtrl.LookaheadOffset().x == beforePauseLook.x &&
                               pausedCtrl.LookaheadOffset().y == beforePauseLook.y);
            }

            const Vec2 pPos = pausedCtrl.StepFollow(dt).Value();
            const Vec2 cPos = contCtrl.StepFollow(dt).Value();
            CHECK(ctx, pPos.x == cPos.x && pPos.y == cPos.y);
            CHECK(ctx, pausedCtrl.LookaheadOffset().x == contCtrl.LookaheadOffset().x &&
                           pausedCtrl.LookaheadOffset().y == contCtrl.LookaheadOffset().y);
            CHECK(ctx, pausedTrail.TryPushBack(pPos));
        }

        // Verify exact freeze during a long 1000-frame pause at end of flight.
        const Vec2 frozenPos = pausedCtrl.FollowPosition();
        const Vec2 frozenLook = pausedCtrl.LookaheadOffset();
        for (int p = 0; p < 1000; ++p) {
            const Vec2 pr = pausedCtrl.StepFollow(0.0f).Value();
            CHECK(ctx, pr.x == frozenPos.x && pr.y == frozenPos.y);
        }
        CHECK(ctx, pausedCtrl.LookaheadOffset().x == frozenLook.x && pausedCtrl.LookaheadOffset().y == frozenLook.y);
        // Resume single frame matches continuous controller bit-for-bit.
        const Vec2 resumeP = pausedCtrl.StepFollow(dt).Value();
        const Vec2 resumeC = contCtrl.StepFollow(dt).Value();
        CHECK(ctx, resumeP.x == resumeC.x && resumeP.y == resumeC.y);
        stats.digest.MixVec2(resumeP, 1000.0);
        stats.digest.MixVec2(pausedCtrl.LookaheadOffset(), 1000.0);

        pausedTrail.Reset();
    }

    // 2. Pause with tau <= 0 (immediate-snap config): dt == 0 MUST STILL FREEZE (never snap while paused!).
    {
        Camera2DController snapPause;
        Follow2DConfig sc{};
        sc.dampingTauSeconds = 0.0f;
        sc.lookaheadTauSeconds = 0.0f;
        sc.lookaheadTime = 0.5f;
        CHECK(ctx, snapPause.SetFollowConfig(sc).IsOk());
        CHECK(ctx, snapPause.Teleport(Vec2(0.0f, 0.0f)).IsOk());
        CHECK(ctx, snapPause.SetTarget(Vec2(500.0f, -300.0f), Vec2(100.0f, 50.0f)).IsOk());

        for (int i = 0; i < 10; ++i) {
            const Vec2 p = snapPause.StepFollow(0.0f).Value();
            CHECK(ctx, p.ApproxEquals(Vec2(0.0f, 0.0f), 1e-6f));
            CHECK(ctx, snapPause.LookaheadOffset().ApproxEquals(Vec2(0.0f, 0.0f), 1e-6f));
        }
        // Negative tau behaves same as tau == 0 on active step, but still freezes on dt == 0.
        sc.dampingTauSeconds = -0.5f;
        CHECK(ctx, snapPause.SetFollowConfig(sc).IsOk());
        CHECK(ctx, snapPause.StepFollow(0.0f).Value().ApproxEquals(Vec2(0.0f, 0.0f), 1e-6f));
        // Now unpause with tiny dt > 0 -> snaps immediately to target + lookahead = (550, -275).
        const Vec2 snapped = snapPause.StepFollow(1e-4f).Value();
        CHECK(ctx, snapped.ApproxEquals(Vec2(550.0f, -275.0f), 1e-3f));
        stats.digest.MixVec2(snapped, 1000.0);
    }

    // 3. Initial-step history initialization on fresh controller vs Teleport.
    {
        Camera2DController fresh;
        Follow2DConfig fc{};
        fc.dampingTauSeconds = 0.5f;
        CHECK(ctx, fresh.SetFollowConfig(fc).IsOk());
        CHECK(ctx, !fresh.HasFollowHistory());
        CHECK(ctx, fresh.SetTarget(Vec2(123.0f, -456.0f)).IsOk());
        // First StepFollow initializes follow history to target without flying from origin.
        const Vec2 initPos = fresh.StepFollow(0.0f).Value();
        CHECK(ctx, fresh.HasFollowHistory());
        CHECK(ctx, initPos.ApproxEquals(Vec2(123.0f, -456.0f), 1e-6f));
        // Move target while paused -> subsequent dt == 0 stays frozen at initPos.
        CHECK(ctx, fresh.SetTarget(Vec2(999.0f, 999.0f)).IsOk());
        CHECK(ctx, fresh.StepFollow(0.0f).Value().ApproxEquals(Vec2(123.0f, -456.0f), 1e-6f));
    }

    // 4. Framerate independence across 1, 10, 30, 60, 120, 240 steps AND irregular variable dt steps.
    {
        const float tau = 0.30f;
        const float totalT = 0.90f;
        const Vec2 startPos(-40.0f, 80.0f);
        const Vec2 targetPos(360.0f, -220.0f);
        const Vec2 analytical = startPos + (targetPos - startPos) * (1.0f - std::exp(-totalT / tau));

        const int counts[6] = {1, 10, 30, 60, 120, 240};
        for (int c = 0; c < 6; ++c) {
            Camera2DController ctrl;
            Follow2DConfig fc{};
            fc.dampingTauSeconds = tau;
            CHECK(ctx, ctrl.SetFollowConfig(fc).IsOk());
            CHECK(ctx, ctrl.Teleport(startPos).IsOk());
            CHECK(ctx, ctrl.SetTarget(targetPos).IsOk());
            const float stepDt = totalT / static_cast<float>(counts[c]);
            for (int i = 0; i < counts[c]; ++i) {
                CHECK(ctx, ctrl.StepFollow(stepDt).IsOk());
            }
            CHECK(ctx, ctrl.FollowPosition().ApproxEquals(analytical, 2e-3f));
        }

        // Irregular variable dt sequence summing to exact 0.90s.
        const float irregular[8] = {0.005f, 0.145f, 0.0f, 0.20f, 0.05f, 0.0f, 0.33f, 0.17f};
        Camera2DController irrCtrl;
        Follow2DConfig fc{};
        fc.dampingTauSeconds = tau;
        CHECK(ctx, irrCtrl.SetFollowConfig(fc).IsOk());
        CHECK(ctx, irrCtrl.Teleport(startPos).IsOk());
        CHECK(ctx, irrCtrl.SetTarget(targetPos).IsOk());
        for (int i = 0; i < 8; ++i) {
            CHECK(ctx, irrCtrl.StepFollow(irregular[i]).IsOk());
        }
        CHECK(ctx, irrCtrl.FollowPosition().ApproxEquals(analytical, 2e-3f));
        stats.digest.MixVec2(irrCtrl.FollowPosition(), 1000.0);

        // Extreme dt (1000.0s) converges cleanly to target with zero NaN/overshoot; tiny dt (1e-6s) stays finite.
        Camera2DController extCtrl;
        CHECK(ctx, extCtrl.SetFollowConfig(fc).IsOk());
        CHECK(ctx, extCtrl.Teleport(startPos).IsOk());
        CHECK(ctx, extCtrl.SetTarget(targetPos).IsOk());
        const Vec2 tinyStep = extCtrl.StepFollow(1e-6f).Value();
        CHECK(ctx, std::isfinite(tinyStep.x) && std::isfinite(tinyStep.y));
        const Vec2 hugeStep = extCtrl.StepFollow(1000.0f).Value();
        CHECK(ctx, hugeStep.ApproxEquals(targetPos, 1e-4f));
    }

    // 5. Lookahead diagonal Euclidean clamp & exponential convergence.
    {
        Camera2DController ctrl;
        Follow2DConfig fc{};
        fc.dampingTauSeconds = 0.0f;
        fc.lookaheadTime = 1.0f;
        fc.maxLookaheadDistance = 50.0f;
        fc.lookaheadTauSeconds = 0.25f;
        CHECK(ctx, ctrl.SetFollowConfig(fc).IsOk());
        CHECK(ctx, ctrl.Teleport(Vec2(0.0f, 0.0f)).IsOk());
        // Velocity (300, 400) has length 500 -> clamped desired lookahead = (30, 40) (exact length 50).
        CHECK(ctx, ctrl.SetTarget(Vec2(0.0f, 0.0f), Vec2(300.0f, 400.0f)).IsOk());

        const float totalT = 0.5f;
        const Vec2 expectedLook = Vec2(30.0f, 40.0f) * (1.0f - std::exp(-totalT / 0.25f));
        for (int i = 0; i < 50; ++i) {
            CHECK(ctx, ctrl.StepFollow(0.01f).IsOk());
        }
        CHECK(ctx, ctrl.LookaheadOffset().ApproxEquals(expectedLook, 1e-2f));
        CHECK(ctx, ctrl.LookaheadOffset().Length() <= 50.0f + 1e-4f);
        stats.digest.MixVec2(ctrl.LookaheadOffset(), 1000.0);

        // Teleport clears velocity & lookahead so next step does not drift!
        CHECK(ctx, ctrl.Teleport(Vec2(-1000.0f, 2000.0f)).IsOk());
        CHECK(ctx, ctrl.LookaheadOffset().ApproxEquals(Vec2(0.0f, 0.0f), 1e-6f));
        CHECK(ctx, ctrl.TargetVelocity().ApproxEquals(Vec2(0.0f, 0.0f), 1e-6f));
        CHECK(ctx, ctrl.StepFollow(0.016f).Value().ApproxEquals(Vec2(-1000.0f, 2000.0f), 1e-6f));
    }

    // 6. Soft deadzone properties: zero inside, strict monotonicity in ramp, symmetry, zero overshoot.
    {
        Follow2DConfig fc{};
        fc.dampingTauSeconds = 0.0f; // alpha = 1 so step directly reveals deadzone excess
        fc.deadzoneHalfSize = Vec2(20.0f, 20.0f);
        fc.deadzoneSoftness = 10.0f;

        float prevExcess = -1.0f;
        for (int i = 0; i <= 40; ++i) {
            const float d = static_cast<float>(i); // 0..40
            Camera2DController posC;
            Camera2DController negC;
            CHECK(ctx, posC.SetFollowConfig(fc).IsOk());
            CHECK(ctx, negC.SetFollowConfig(fc).IsOk());
            CHECK(ctx, posC.Teleport(Vec2(0.0f, 0.0f)).IsOk());
            CHECK(ctx, negC.Teleport(Vec2(0.0f, 0.0f)).IsOk());
            CHECK(ctx, posC.SetTarget(Vec2(d, 0.0f)).IsOk());
            CHECK(ctx, negC.SetTarget(Vec2(-d, 0.0f)).IsOk());

            const float exPos = posC.StepFollow(0.016f).Value().x;
            const float exNeg = negC.StepFollow(0.016f).Value().x;
            // Odd symmetry.
            CHECK(ctx, ApproxF(exNeg, -exPos, 1e-6f));
            if (d <= 20.0f) {
                CHECK(ctx, ApproxF(exPos, 0.0f, 1e-6f));
            } else {
                const float over = d - 20.0f;
                CHECK(ctx, exPos > prevExcess);
                CHECK(ctx, exPos <= over + 1e-6f); // Never overshoots actual excess!
                if (over >= 10.0f) {
                    CHECK(ctx, ApproxF(exPos, over, 1e-5f));
                }
            }
            prevExcess = exPos;
            stats.digest.MixQuantized(exPos, 1000.0);
        }
    }

    // 7. Trauma-squared shake: pause invariance, amplitude bounds, saturation, decay-to-zero,
    // zero-decay persistence, dynamic reducedMotion toggle, and FixedTick isolation.
    {
        Unique<Camera2DSystem> sys = MakeUnique<Camera2DSystem>(alloc);
        Unique<Camera2DSystem> refSys = MakeUnique<Camera2DSystem>(alloc);
        CHECK(ctx, static_cast<bool>(sys) && static_cast<bool>(refSys));

        ScreenAdapterConfig acfg{};
        acfg.designWidth = 720.0f;
        acfg.designHeight = 1280.0f;
        acfg.scaleMode = ScaleMode::Expand;
        SurfaceMetrics sm{};
        sm.logicalWidth = 390u;
        sm.logicalHeight = 844u;
        sm.rawDpr = 3.0f;

        Follow2DConfig fcfg{};
        fcfg.dampingTauSeconds = 0.2f;
        Shake2DConfig scfg{};
        scfg.maxOffsetX = 24.0f;
        scfg.maxOffsetY = 18.0f;
        scfg.maxRotationRadians = 0.06f;
        scfg.traumaDecayPerSecond = 0.8f;
        scfg.frequencyHz = 20.0f;
        scfg.reducedMotion = false;

        CHECK(ctx, sys->RegisterViewport(1u, acfg).IsOk());
        CHECK(ctx, refSys->RegisterViewport(1u, acfg).IsOk());
        CHECK(ctx, sys->CommitSurfaceMetrics(1u, sm).IsOk());
        CHECK(ctx, refSys->CommitSurfaceMetrics(1u, sm).IsOk());
        CHECK(ctx, sys->ConfigureController(1u, fcfg, scfg).IsOk());
        CHECK(ctx, refSys->ConfigureController(1u, fcfg, scfg).IsOk());
        CHECK(ctx, sys->TeleportCamera(1u, Vec2(0.0f, 0.0f)).IsOk());
        CHECK(ctx, refSys->TeleportCamera(1u, Vec2(0.0f, 0.0f)).IsOk());
        CHECK(ctx, sys->SetFollowTarget(1u, Vec2(200.0f, -100.0f)).IsOk());
        CHECK(ctx, refSys->SetFollowTarget(1u, Vec2(200.0f, -100.0f)).IsOk());

        // Trauma saturates at 1.0 (0.6 + 0.9 -> 1.0).
        CHECK(ctx, sys->AddShakeImpulse(1u, 0.6f, 777u).IsOk());
        CHECK(ctx, sys->AddShakeImpulse(1u, 0.9f, 0u).IsOk());
        CHECK(ctx, sys->StepVisualFrame(1u, 1.0f, 0.0f).IsOk());
        CHECK(ctx, ApproxF(sys->GetSnapshot(1u).Value().shake.trauma, 1.0f, 1e-6f));

        // Pause shake & controller for 50 frames at dt == 0: zero decay, zero drift.
        const Shake2DSample prePauseShake = sys->GetSnapshot(1u).Value().shake;
        for (int p = 0; p < 50; ++p) {
            CHECK(ctx, sys->StepControllerFixedTick(1u, 0.0f).IsOk());
            CHECK(ctx, sys->StepVisualFrame(1u, 1.0f, 0.0f).IsOk());
            const Camera2DSnapshot ps = sys->GetSnapshot(1u).Value();
            CHECK(ctx, ps.fixedState.position.ApproxEquals(Vec2(0.0f, 0.0f), 1e-6f));
            CHECK(ctx, ApproxF(ps.shake.trauma, prePauseShake.trauma, 1e-6f));
            CHECK(ctx, ps.shake.offset.ApproxEquals(prePauseShake.offset, 1e-6f));
            CHECK(ctx, ApproxF(ps.shake.rotationRadians, prePauseShake.rotationRadians, 1e-6f));
        }

        // Step 150 frames (2.5s > 1/0.8=1.25s): check amplitude envelope, FixedTick isolation, decay to exact 0.
        const float dt = 1.0f / 60.0f;
        for (int step = 0; step < 150; ++step) {
            CHECK(ctx, sys->StepControllerFixedTick(1u, dt).IsOk());
            CHECK(ctx, sys->StepVisualFrame(1u, 1.0f, dt).IsOk());
            CHECK(ctx, refSys->StepControllerFixedTick(1u, dt).IsOk());
            CHECK(ctx, refSys->StepVisualFrame(1u, 1.0f, dt).IsOk());

            const Camera2DSnapshot s = sys->GetSnapshot(1u).Value();
            const Camera2DSnapshot r = refSys->GetSnapshot(1u).Value();

            // Authoritative FixedTick state & picking strictly isolated from shake!
            CHECK(ctx, s.fixedState.position.ApproxEquals(r.fixedState.position, 1e-6f));
            CHECK(ctx, ApproxF(s.fixedState.rotation, r.fixedState.rotation, 1e-6f));

            const float inten = s.shake.trauma * s.shake.trauma;
            CHECK(ctx, s.shake.trauma >= 0.0f && s.shake.trauma <= 1.0f);
            CHECK(ctx, ApproxF(s.shake.intensity, inten, 1e-5f));
            CHECK(ctx, AbsFloat(s.shake.offset.x) <= scfg.maxOffsetX * inten + 1e-4f);
            CHECK(ctx, AbsFloat(s.shake.offset.y) <= scfg.maxOffsetY * inten + 1e-4f);
            CHECK(ctx, AbsFloat(s.shake.rotationRadians) <= scfg.maxRotationRadians * inten + 1e-5f);

            if (step == 15 || step == 45 || step == 149) {
                stats.digest.MixVec2(s.shake.offset, 1000.0);
                stats.digest.MixQuantized(s.shake.rotationRadians, 10000.0);
                stats.digest.MixQuantized(s.shake.trauma, 10000.0);
            }
        }
        // After 2.5s, trauma must be exact 0.0 and shake outputs exact 0.
        const Shake2DSample decayed = sys->GetSnapshot(1u).Value().shake;
        CHECK(ctx, decayed.trauma == 0.0f && decayed.intensity == 0.0f);
        CHECK(ctx, decayed.offset.x == 0.0f && decayed.offset.y == 0.0f && decayed.rotationRadians == 0.0f);

        // Zero decay persistence & dynamic reducedMotion toggle on/off.
        Camera2DController zCtrl;
        Shake2DConfig zCfg = scfg;
        zCfg.traumaDecayPerSecond = 0.0f;
        CHECK(ctx, zCtrl.SetShakeConfig(zCfg).IsOk());
        CHECK(ctx, zCtrl.AddShakeImpulse(0.8f, 99u).IsOk());
        const Shake2DSample sBefore = zCtrl.StepVisualShake(0.1f).Value();
        CHECK(ctx, ApproxF(sBefore.trauma, 0.8f, 1e-6f));
        CHECK(ctx, ApproxF(sBefore.intensity, 0.64f, 1e-5f));
        zCtrl.SetReducedMotion(true);
        const Shake2DSample sReduced = zCtrl.CurrentShake();
        CHECK(ctx, ApproxF(sReduced.trauma, 0.8f, 1e-6f));
        CHECK(ctx, sReduced.intensity == 0.0f && sReduced.offset.x == 0.0f && sReduced.offset.y == 0.0f &&
                       sReduced.rotationRadians == 0.0f);
        zCtrl.SetReducedMotion(false);
        const Shake2DSample sRestored = zCtrl.CurrentShake();
        CHECK(ctx, ApproxF(sRestored.intensity, 0.64f, 1e-5f));
        CHECK(ctx, sRestored.offset.ApproxEquals(sBefore.offset, 1e-6f));

        // ResetShake(0) normalizes seed cleanly and clears trauma.
        zCtrl.ResetShake(0u);
        CHECK(ctx, zCtrl.Trauma() == 0.0f && zCtrl.CurrentShake().intensity == 0.0f);
        stats.digest.MixVec2(sRestored.offset, 1000.0);
    }
}

// ============================================================================
// Suite 4: Malformed & Adversarial Inputs + Atomic Rollback Verification
// ============================================================================
void RunSuiteAdversarial(RunnerContext& ctx, SuiteStats& stats, AllocatorContext alloc) {
    ctx.current = &stats;

    const float kNan = std::numeric_limits<float>::quiet_NaN();
    const float kInf = std::numeric_limits<float>::infinity();
    const float kNegInf = -kInf;
    const float kHuge = 1e35f;

    // 1. ScreenAdapter malformed config, viewport, and metrics + atomic rollback check.
    {
        ScreenAdapter adapter;
        ScreenAdapterConfig goodCfg{};
        goodCfg.designWidth = 720.0f;
        goodCfg.designHeight = 1280.0f;
        goodCfg.scaleMode = ScaleMode::Letterbox;
        goodCfg.safePolicy = SafeAreaPolicy::WorldFullBleed_UIInset;
        goodCfg.maxDpr = 2.0f;
        goodCfg.renderScale = 1.0f;

        CHECK(ctx, adapter.Configure(goodCfg).IsOk());
        SurfaceMetrics goodSm{};
        goodSm.revision = 5u;
        goodSm.logicalWidth = 390u;
        goodSm.logicalHeight = 844u;
        goodSm.rawDpr = 3.0f;
        goodSm.safeArea = SafeAreaInsets{59.0f, 34.0f, 0.0f, 0.0f};
        CHECK(ctx, adapter.CommitMetrics(goodSm).IsOk());

        const ScreenLayout baselineLayout = adapter.Layout();
        const uint64_t baselineRev = adapter.MetricsRevision();

        // Malformed ScreenAdapterConfig variants.
        ScreenAdapterConfig badCfgs[10] = {
            goodCfg, goodCfg, goodCfg, goodCfg, goodCfg, goodCfg, goodCfg, goodCfg, goodCfg, goodCfg,
        };
        badCfgs[0].designWidth = 0.0f;
        badCfgs[1].designWidth = -720.0f;
        badCfgs[2].designWidth = kNan;
        badCfgs[3].designHeight = kInf;
        badCfgs[4].maxDpr = 0.0f;
        badCfgs[5].maxDpr = -2.0f;
        badCfgs[6].maxDpr = kNan;
        badCfgs[7].renderScale = 0.0f;
        badCfgs[8].renderScale = -0.5f;
        badCfgs[9].renderScale = kInf;
        for (int i = 0; i < 10; ++i) {
            const Result<void> r = adapter.UpdateConfig(badCfgs[i]);
            CHECK(ctx, r.Code() == ErrorCode::InvalidArgument);
            stats.digest.MixU32(static_cast<uint32_t>(r.Code()));
        }

        // Malformed NormalizedViewport variants (including sub-pixel collapsed viewport).
        const NormalizedViewport badVps[8] = {
            {-0.1f, 0.0f, 0.5f, 1.0f},
            {0.0f, -0.1f, 1.0f, 0.5f},
            {0.0f, 0.0f, 0.0f, 1.0f},
            {0.0f, 0.0f, 1.0f, -0.5f},
            {0.6f, 0.0f, 0.5f, 1.0f},
            {0.0f, 0.5f, 1.0f, 0.6f},
            {kNan, 0.0f, 0.5f, 0.5f},
            {0.0f, 0.0f, 1e-5f, 1.0f}, // Collapses to 0 logical pixels on 390px surface!
        };
        for (int i = 0; i < 8; ++i) {
            const Result<void> r = adapter.SetNormalizedViewport(badVps[i]);
            CHECK(ctx, r.Code() == ErrorCode::InvalidArgument);
            stats.digest.MixU32(static_cast<uint32_t>(r.Code()));
        }

        // Malformed SurfaceMetrics variants.
        SurfaceMetrics badDpr = goodSm;
        badDpr.revision = 6u;
        badDpr.rawDpr = 0.0f;
        CHECK(ctx, adapter.CommitMetrics(badDpr).Code() == ErrorCode::InvalidArgument);
        badDpr.rawDpr = kNan;
        CHECK(ctx, adapter.CommitMetrics(badDpr).Code() == ErrorCode::InvalidArgument);
        badDpr.rawDpr = kInf;
        CHECK(ctx, adapter.CommitMetrics(badDpr).Code() == ErrorCode::InvalidArgument);

        SurfaceMetrics badSafe = goodSm;
        badSafe.revision = 6u;
        badSafe.safeArea = SafeAreaInsets{kNan, 0.0f, 0.0f, 0.0f};
        CHECK(ctx, adapter.CommitMetrics(badSafe).Code() == ErrorCode::InvalidArgument);
        badSafe.safeArea = SafeAreaInsets{0.0f, -1.0f, 0.0f, 0.0f};
        CHECK(ctx, adapter.CommitMetrics(badSafe).Code() == ErrorCode::InvalidArgument);
        badSafe.safeArea = SafeAreaInsets{422.0f, 422.0f, 0.0f, 0.0f}; // top+bottom == 844 -> zero height
        CHECK(ctx, adapter.CommitMetrics(badSafe).Code() == ErrorCode::InvalidArgument);
        badSafe.safeArea = SafeAreaInsets{0.0f, 0.0f, 200.0f, 200.0f}; // left+right > 390 -> negative width
        CHECK(ctx, adapter.CommitMetrics(badSafe).Code() == ErrorCode::InvalidArgument);

        // Safe area valid at surface level, but leaves zero area inside sub-viewport!
        ScreenAdapter subAdapter;
        CHECK(ctx, subAdapter.Configure(goodCfg, NormalizedViewport{0.0f, 0.0f, 0.5f, 1.0f}).IsOk());
        SurfaceMetrics subBadSafe = goodSm;
        subBadSafe.revision = 1u;
        subBadSafe.safeArea = SafeAreaInsets{0.0f, 0.0f, 200.0f, 0.0f}; // >= left half width (195)
        CHECK(ctx, subAdapter.CommitMetrics(subBadSafe).Code() == ErrorCode::InvalidArgument);

        // Safe area leaves zero HUD area inside Letterbox effectiveRect (bar=75.33, eff=[75.33, 768.67], top=770).
        SurfaceMetrics badLetterboxSafe = goodSm;
        badLetterboxSafe.revision = 6u;
        badLetterboxSafe.safeArea = SafeAreaInsets{770.0f, 0.0f, 0.0f, 0.0f};
        CHECK(ctx, adapter.CommitMetrics(badLetterboxSafe).Code() == ErrorCode::InvalidArgument);

        // Occlusion overflow count & malformed occlusion rect.
        SurfaceMetrics badOcc = goodSm;
        badOcc.revision = 6u;
        badOcc.occlusionCount = static_cast<uint32_t>(SurfaceMetrics::kMaxOcclusions + 1u);
        CHECK(ctx, adapter.CommitMetrics(badOcc).Code() == ErrorCode::InvalidArgument);

        SurfaceMetrics badOccRect = goodSm;
        badOccRect.revision = 6u;
        CHECK(ctx, !badOccRect.TryAddOcclusion(OcclusionKind::IME, Rect2(Vec2(0.0f, 0.0f), Vec2(-5.0f, 10.0f))));
        CHECK(ctx, !badOccRect.TryAddOcclusion(OcclusionKind::IME, Rect2(Vec2(kNan, 0.0f), Vec2(10.0f, 10.0f))));
        // Bypass TryAddOcclusion directly to test ComputeScreenLayout's own defense-in-depth validation!
        badOccRect.occlusions[0] = OcclusionRect{OcclusionKind::IME, Rect2(Vec2(0.0f, 0.0f), Vec2(-1.0f, 10.0f))};
        badOccRect.occlusionCount = 1u;
        CHECK(ctx, adapter.CommitMetrics(badOccRect).Code() == ErrorCode::InvalidArgument);

        // Stale & equal explicit revision rejected with VersionMismatch.
        SurfaceMetrics staleRev = goodSm;
        staleRev.revision = 5u;
        CHECK(ctx, adapter.CommitMetrics(staleRev).Code() == ErrorCode::VersionMismatch);
        staleRev.revision = 3u;
        CHECK(ctx, adapter.CommitMetrics(staleRev).Code() == ErrorCode::VersionMismatch);

        // Invalid HostToDesign / DesignToHost / HostToFramebuffer inputs.
        CHECK(ctx, adapter.HostToDesign(Vec2(kNan, 100.0f)).status == HostToDesignStatus::InvalidInput);
        CHECK(ctx, adapter.HostToDesign(Vec2(100.0f, kInf)).status == HostToDesignStatus::InvalidInput);
        CHECK(ctx, adapter.HostToDesign(Vec2(100.0f, 100.0f), -0.1f).status == HostToDesignStatus::InvalidInput);
        CHECK(ctx, adapter.DesignToHost(Vec2(kNegInf, 0.0f)).Code() == ErrorCode::InvalidArgument);
        CHECK(ctx, adapter.Layout().HostToFramebuffer(Vec2(kNan, 0.0f)).Code() == ErrorCode::InvalidArgument);

        // Atomic rollback assertion: committed state MUST be completely untouched!
        CHECK(ctx, adapter.MetricsRevision() == baselineRev);
        CHECK(ctx, adapter.Layout().effectiveRect.ApproxEquals(baselineLayout.effectiveRect, 1e-6f));
        CHECK(ctx, adapter.Layout().uiSafeLogicalRect.ApproxEquals(baselineLayout.uiSafeLogicalRect, 1e-6f));
        CHECK(ctx, adapter.Layout().framebufferSize == baselineLayout.framebufferSize);
        stats.digest.MixU64(adapter.MetricsRevision());
    }

    // 2. Camera2DController malformed configs & inputs + state preservation.
    {
        Camera2DController ctrl;
        CHECK(ctx, ctrl.Teleport(Vec2(50.0f, -50.0f)).IsOk());
        CHECK(ctx, ctrl.AddShakeImpulse(0.5f, 123u).IsOk());

        Follow2DConfig badF{};
        badF.dampingTauSeconds = kNan;
        CHECK(ctx, ctrl.SetFollowConfig(badF).Code() == ErrorCode::InvalidArgument);
        badF = Follow2DConfig{};
        badF.deadzoneHalfSize = Vec2(-1.0f, 0.0f);
        CHECK(ctx, ctrl.SetFollowConfig(badF).Code() == ErrorCode::InvalidArgument);
        badF = Follow2DConfig{};
        badF.deadzoneSoftness = -0.1f;
        CHECK(ctx, ctrl.SetFollowConfig(badF).Code() == ErrorCode::InvalidArgument);
        badF = Follow2DConfig{};
        badF.lookaheadTime = -0.2f;
        CHECK(ctx, ctrl.SetFollowConfig(badF).Code() == ErrorCode::InvalidArgument);
        badF = Follow2DConfig{};
        badF.maxLookaheadDistance = -10.0f;
        CHECK(ctx, ctrl.SetFollowConfig(badF).Code() == ErrorCode::InvalidArgument);

        Shake2DConfig badS{};
        badS.maxOffsetX = -1.0f;
        CHECK(ctx, ctrl.SetShakeConfig(badS).Code() == ErrorCode::InvalidArgument);
        badS = Shake2DConfig{};
        badS.maxRotationRadians = kInf;
        CHECK(ctx, ctrl.SetShakeConfig(badS).Code() == ErrorCode::InvalidArgument);
        badS = Shake2DConfig{};
        badS.traumaDecayPerSecond = -1.0f;
        CHECK(ctx, ctrl.SetShakeConfig(badS).Code() == ErrorCode::InvalidArgument);
        badS = Shake2DConfig{};
        badS.frequencyHz = 0.0f;
        CHECK(ctx, ctrl.SetShakeConfig(badS).Code() == ErrorCode::InvalidArgument);

        CHECK(ctx, ctrl.SetTarget(Vec2(kNan, 0.0f)).Code() == ErrorCode::InvalidArgument);
        CHECK(ctx, ctrl.SetTarget(Vec2(0.0f, 0.0f), Vec2(0.0f, kInf)).Code() == ErrorCode::InvalidArgument);
        CHECK(ctx, ctrl.Teleport(Vec2(kNegInf, 0.0f)).Code() == ErrorCode::InvalidArgument);
        CHECK(ctx, ctrl.StepFollow(-0.001f).Code() == ErrorCode::InvalidArgument);
        CHECK(ctx, ctrl.StepFollow(kNan).Code() == ErrorCode::InvalidArgument);
        CHECK(ctx, ctrl.StepFollow(kInf).Code() == ErrorCode::InvalidArgument);
        CHECK(ctx, ctrl.AddShakeImpulse(-0.1f).Code() == ErrorCode::InvalidArgument);
        CHECK(ctx, ctrl.AddShakeImpulse(kNan).Code() == ErrorCode::InvalidArgument);
        CHECK(ctx, ctrl.StepVisualShake(-0.01f).Code() == ErrorCode::InvalidArgument);
        CHECK(ctx, ctrl.StepVisualShake(kInf).Code() == ErrorCode::InvalidArgument);

        // State untouched after all invalid calls.
        CHECK(ctx, ctrl.FollowPosition().ApproxEquals(Vec2(50.0f, -50.0f), 1e-6f));
        CHECK(ctx, ApproxF(ctrl.Trauma(), 0.5f, 1e-6f));
        stats.digest.MixVec2(ctrl.FollowPosition(), 1000.0);
    }

    // 3. Camera2DSystem & ViewProj2D singular/overflow/uninitialized/out-of-range guards.
    {
        Unique<Camera2DSystem> sys = MakeUnique<Camera2DSystem>(alloc);
        CHECK(ctx, static_cast<bool>(sys));

        ScreenAdapterConfig cfg{};
        cfg.designWidth = 720.0f;
        cfg.designHeight = 1280.0f;
        cfg.scaleMode = ScaleMode::Expand;
        CHECK(ctx, sys->RegisterViewport(7u, cfg).IsOk());

        // Before CommitSurfaceMetrics: GetSnapshot & StepVisualFrame fail with InvalidState.
        CHECK(ctx, sys->GetSnapshot(7u).Code() == ErrorCode::InvalidState);
        CHECK(ctx, sys->StepVisualFrame(7u, 0.5f, 0.016f).Code() == ErrorCode::InvalidState);
        CHECK(ctx, sys->TryPeekPublishedSnapshot(7u) == nullptr);

        SurfaceMetrics sm{};
        sm.logicalWidth = 720u;
        sm.logicalHeight = 1280u;
        sm.rawDpr = 1.0f;
        CHECK(ctx, sys->CommitSurfaceMetrics(7u, sm).IsOk());

        const Camera2DSnapshot goodSnap = sys->GetSnapshot(7u).Value();

        // Invalid camera states rejected cleanly.
        Camera2DState badCam{};
        badCam.zoom = 0.0f;
        CHECK(ctx, sys->SetCameraState(7u, badCam).Code() == ErrorCode::InvalidArgument);
        badCam = Camera2DState{};
        badCam.zoom = -1.0f;
        CHECK(ctx, sys->SwitchCamera(7u, badCam).Code() == ErrorCode::InvalidArgument);
        badCam = Camera2DState{};
        badCam.nearZ = 10.0f;
        badCam.farZ = 5.0f;
        CHECK(ctx, sys->StepFixedTick(7u, badCam).Code() == ErrorCode::InvalidArgument);
        badCam = Camera2DState{};
        badCam.clampToBounds = true;
        badCam.worldBounds = Rect2(Vec2(0.0f, 0.0f), Vec2(-10.0f, 100.0f));
        CHECK(ctx, sys->SetCameraState(7u, badCam).Code() == ErrorCode::InvalidArgument);

        // Near-singular tiny zoom (1e-8 -> det = 1e-16 < kMinDeterminant) rejected with SingularMatrix,
        // and published front snapshot remains intact!
        Camera2DState singularCam{};
        singularCam.zoom = 1e-8f;
        CHECK(ctx, BuildViewProj2D(goodSnap.layout, singularCam, false).Code() == ErrorCode::SingularMatrix);
        CHECK(ctx, sys->SetCameraState(7u, singularCam).Code() == ErrorCode::SingularMatrix);
        CHECK(ctx, sys->GetSnapshot(7u).Value().Token() == goodSnap.Token());

        // Overflow zoom (1e35 -> non-finite matrix) rejected with SingularMatrix.
        Camera2DState overflowCam{};
        overflowCam.zoom = kHuge;
        overflowCam.position = Vec2(kHuge, kHuge);
        CHECK(ctx, BuildViewProj2D(goodSnap.layout, overflowCam, false).Code() == ErrorCode::SingularMatrix);

        // Invalid alpha values in StepVisualFrame rejected without advancing snapshot.
        CHECK(ctx, sys->StepVisualFrame(7u, -0.01f, 0.0f).Code() == ErrorCode::InvalidArgument);
        CHECK(ctx, sys->StepVisualFrame(7u, 1.01f, 0.0f).Code() == ErrorCode::InvalidArgument);
        CHECK(ctx, sys->StepVisualFrame(7u, kNan, 0.0f).Code() == ErrorCode::InvalidArgument);
        CHECK(ctx, sys->StepVisualFrame(7u, kInf, 0.0f).Code() == ErrorCode::InvalidArgument);
        CHECK(ctx, sys->GetSnapshot(7u).Value().Token() == goodSnap.Token());

        // Unknown viewport ID returns NotFound across all system APIs.
        CHECK(ctx, sys->GetSnapshot(999u).Code() == ErrorCode::NotFound);
        CHECK(ctx, sys->CommitSurfaceMetrics(999u, sm).Code() == ErrorCode::NotFound);
        CHECK(ctx, sys->StepVisualFrame(999u, 0.5f, 0.016f).Code() == ErrorCode::NotFound);
        CHECK(ctx, sys->ScreenToWorld2D(999u, Vec2(100.0f, 100.0f), CameraSample::FixedTick, 1u, 1u).Code() ==
                       ErrorCode::NotFound);

        // Near-zero determinant (1e-13 <= kMinDeterminant) ViewProj2D rejected with SingularMatrix.
        ViewProj2D nearSing{};
        nearSing.valid = true;
        nearSing.worldToScreen = Mat3::Identity();
        nearSing.worldToScreen.m[0][0] = 1e-7f;
        nearSing.worldToScreen.m[1][1] = 1e-6f; // det = 1e-13
        nearSing.screenToWorld = Mat3::Identity();
        CHECK(ctx, TransformScreenToWorld(nearSing, goodSnap.layout, Vec2(360.0f, 640.0f)).Code() ==
                       ErrorCode::SingularMatrix);
        CHECK(ctx, TransformWorldToScreen(nearSing, goodSnap.layout, Vec2(0.0f, 0.0f)).Code() ==
                       ErrorCode::SingularMatrix);
        stats.digest.MixU64(goodSnap.Token().cameraGeneration);
    }
}

} // namespace

int main() {
    MemoryAccounting accounting;
    const MemoryDomainId domainId = accounting.CreateDomain("HardenCamera2D");
    TrackedAllocator tracked(accounting, domainId);
    const AllocatorContext allocCtx = tracked.Context();

    RunnerContext ctx{};
    SuiteStats suiteSafeArea{"SAFEAREA", 0, 0, Digest64{}};
    SuiteStats suiteRoundtrip{"ROUNDTRIP", 0, 0, Digest64{}};
    SuiteStats suitePause{"PAUSE_DAMPING", 0, 0, Digest64{}};
    SuiteStats suiteAdversarial{"ADVERSARIAL", 0, 0, Digest64{}};

    RunSuiteSafeArea(ctx, suiteSafeArea, allocCtx);
    RunSuiteRoundtrip(ctx, suiteRoundtrip, allocCtx);
    RunSuitePauseDamping(ctx, suitePause, allocCtx);
    RunSuiteAdversarial(ctx, suiteAdversarial, allocCtx);

    {
        ctx.current = &suiteAdversarial;
        Unique<Camera2DSystem> sys = MakeUnique<Camera2DSystem>(allocCtx);
        CameraViewCache2D views(*sys);
        ScreenAdapterConfig cfg{};
        cfg.scaleMode = ScaleMode::Letterbox;
        SurfaceMetrics m{};
        m.logicalWidth = 400;
        m.logicalHeight = 800;
        m.rawDpr = 3;
        m.physicalWidth = 800;
        m.physicalHeight = 1600;
        m.safeArea.top = 30;
        CHECK(ctx, sys->RegisterViewport(1, cfg).IsOk());
        CHECK(ctx, sys->CommitSurfaceMetrics(1, m).IsOk());
        const auto old = sys->GetSnapshot(1).Value();
        CHECK(ctx, old.layout.uiDesignPadding.top == 0);
        CHECK(ctx, old.layout.framebufferSize.width == 800 && old.layout.framebufferSize.height == 1600);
        const auto visual = CameraSample::InterpolatedVisual;
        CHECK(ctx, views.Resolve(old.Token(), visual).IsOk());
        m.safeArea.top = 60;
        CHECK(ctx, sys->CommitSurfaceMetrics(1, m).IsOk());
        const auto current = sys->GetSnapshot(1).Value();
        CHECK(ctx, current.metricsRevision == old.metricsRevision + 1);
        CHECK(ctx, ApproxF(current.layout.uiDesignPadding.top, 28.0f));
        CHECK(ctx, views.Resolve(old.Token(), visual).Code() == ErrorCode::VersionMismatch);
        CHECK(ctx, sys->ScreenToWorld2D(old.Token(), Vec2(200, 400), visual).Code() == ErrorCode::VersionMismatch);
        CHECK(ctx, sys->ScreenToWorld2D(current.Token(), Vec2(200, 400), visual).IsOk());

        Camera2DState state{};
        state.rotation = kPi * 0.25f;
        CHECK(ctx, sys->SwitchCamera(1, state).IsOk());
        CHECK(ctx, sys->AddShakeImpulse(1, 1.f, 42).IsOk());
        CHECK(ctx, sys->StepVisualFrame(1, 1, 0.01f).IsOk());
        const auto shaken = sys->GetSnapshot(1).Value();
        CHECK(ctx, shaken.fixedState.rotation == state.rotation);
        const auto baseView = views.Resolve(shaken.Token(), CameraSample::FixedTick);
        const auto shakenView = views.Resolve(shaken.Token(), visual);
        CHECK(ctx, baseView.IsOk() && shakenView.IsOk());
        CHECK(ctx, !baseView.Value().worldCorners[0].ApproxEquals(shakenView.Value().worldCorners[0], 1e-5f));
        CHECK(ctx, views.Resolve(current.Token(), visual).Code() == ErrorCode::StaleLease);

        const uint64_t allocations = tracked.Heap().TotalAllocationCount();
        float maxPixels = 0;
        for (int i = 0; i < 512; ++i) {
            state.position = Vec2(i * 0.25f, -i * 0.125f);
            CHECK(ctx, sys->StepFixedTick(1, state).IsOk());
            CHECK(ctx, sys->StepVisualFrame(1, 0.5f, 1.f / 60).IsOk());
            const auto token = sys->GetSnapshotToken(1).Value();
            for (int j = 0; j < 2; ++j) {
                const auto sample = j == 0 ? CameraSample::FixedTick : visual;
                const auto view = views.Resolve(token, sample);
                const auto again = views.Resolve(token, sample);
                CHECK(ctx, view.IsOk() && again.IsOk() && again.Value().token == token && again.Value().sample == sample);
                const auto& v = view.Value();
                CHECK(ctx, v.worldCorners[0].ApproxEquals(again.Value().worldCorners[0], 0));
                CHECK(ctx, v.worldBounds.size.x > 1400 && v.worldBounds.size.y > 1400);
                const Vec2 p(125.f, 567.f);
                const auto w = sys->ScreenToWorld2D(token, p, sample);
                CHECK(ctx, w.IsOk() && w.Value().ApproxEquals(v.projection.screenToWorld.ApplyPoint(p), 0));
                const auto back = sys->WorldToScreen2D(token, w.Value(), sample);
                CHECK(ctx, back.IsOk() && back.Value().insideViewport);
                const float pixels = (back.Value().screenLogicalPos - p).Length() * 2.f;
                maxPixels = MaxF(maxPixels, pixels);
                CHECK(ctx, pixels <= 0.5f);
            }
        }
        const uint64_t delta = tracked.Heap().TotalAllocationCount() - allocations;
        CHECK(ctx, delta == 0);
        std::printf("C11 frames=512 samples=1024 foundation_allocs=%llu max_fb_px=%.8f\n",
                    static_cast<unsigned long long>(delta), static_cast<double>(maxPixels));
        const auto retired = sys->GetSnapshotToken(1).Value();
        CHECK(ctx, sys->UnregisterViewport(1).IsOk());
        CHECK(ctx, views.Resolve(retired, visual).Code() == ErrorCode::NotFound);
        CHECK(ctx, sys->RegisterViewport(1, cfg).IsOk());
        m.revision = retired.metricsRevision;
        CHECK(ctx, sys->CommitSurfaceMetrics(1, m).IsOk());
        CHECK(ctx, views.Resolve(retired, visual).Code() == ErrorCode::StaleLease);
        CHECK(ctx, views.Resolve(sys->GetSnapshotToken(1).Value(), visual).IsOk());
    }

    // Final Foundation memory leak & accounting balance verification.
    const HeapAllocator& heap = tracked.Heap();
    const MemoryGlobalStats globalStats = accounting.Global();
    const MemoryDomainStats domainStats = accounting.Stats(domainId);

    SuiteStats suiteMemory{"MEMORY", 0, 0, Digest64{}};
    ctx.current = &suiteMemory;
    CHECK(ctx, domainId != kInvalidMemoryDomain);
    CHECK(ctx, heap.TotalAllocationCount() > 0u);
    CHECK(ctx, heap.TotalAllocationCount() == heap.TotalDeallocationCount());
    CHECK(ctx, heap.ActiveCount() == 0u);
    CHECK(ctx, heap.ActiveBytes() == 0u);
    CHECK(ctx, heap.InvalidDeallocationCount() == 0u);
    CHECK(ctx, heap.CrossContextDeallocationCount() == 0u);
    CHECK(ctx, heap.FailureCount() == 0u);
    CHECK(ctx, globalStats.activeBytes == 0u && globalStats.reservedBytes == 0u && globalStats.pendingFreeBytes == 0u);
    CHECK(ctx, domainStats.allocationCount == domainStats.releaseCount && domainStats.allocationCount > 0u);

    Digest64 overall{};
    overall.MixU64(suiteSafeArea.digest.state);
    overall.MixU64(suiteRoundtrip.digest.state);
    overall.MixU64(suitePause.digest.state);
    overall.MixU64(suiteAdversarial.digest.state);
    overall.MixU64(ctx.totalChecks);
    overall.MixU64(ctx.totalFailures);

    const bool allocBalanced =
        (heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u &&
         heap.TotalAllocationCount() == heap.TotalDeallocationCount() && heap.TotalAllocationCount() > 0u &&
         heap.InvalidDeallocationCount() == 0u && heap.CrossContextDeallocationCount() == 0u &&
         globalStats.activeBytes == 0u && globalStats.reservedBytes == 0u);

    std::printf("SUITE_SAFEAREA checks=%llu failures=%llu hash=%016llx\n",
                static_cast<unsigned long long>(suiteSafeArea.checks),
                static_cast<unsigned long long>(suiteSafeArea.failures),
                static_cast<unsigned long long>(suiteSafeArea.digest.state));
    std::printf("SUITE_ROUNDTRIP checks=%llu failures=%llu hash=%016llx\n",
                static_cast<unsigned long long>(suiteRoundtrip.checks),
                static_cast<unsigned long long>(suiteRoundtrip.failures),
                static_cast<unsigned long long>(suiteRoundtrip.digest.state));
    std::printf("SUITE_PAUSE_DAMPING checks=%llu failures=%llu hash=%016llx\n",
                static_cast<unsigned long long>(suitePause.checks),
                static_cast<unsigned long long>(suitePause.failures),
                static_cast<unsigned long long>(suitePause.digest.state));
    std::printf("SUITE_ADVERSARIAL checks=%llu failures=%llu hash=%016llx\n",
                static_cast<unsigned long long>(suiteAdversarial.checks),
                static_cast<unsigned long long>(suiteAdversarial.failures),
                static_cast<unsigned long long>(suiteAdversarial.digest.state));
    std::printf("ALLOC_DETAIL total_allocs=%llu total_frees=%llu active_count=%llu active_bytes=%llu "
                "peak_bytes=%llu invalid_deallocs=%llu cross_deallocs=%llu\n",
                static_cast<unsigned long long>(heap.TotalAllocationCount()),
                static_cast<unsigned long long>(heap.TotalDeallocationCount()),
                static_cast<unsigned long long>(heap.ActiveCount()),
                static_cast<unsigned long long>(heap.ActiveBytes()),
                static_cast<unsigned long long>(globalStats.peakActiveBytes),
                static_cast<unsigned long long>(heap.InvalidDeallocationCount()),
                static_cast<unsigned long long>(heap.CrossContextDeallocationCount()));
    std::printf("NOVA_HARDEN_CAMERA2D_PASS checks=%llu failures=%llu leaks=%llu alloc_balanced=%d "
                "overall_hash=%016llx\n",
                static_cast<unsigned long long>(ctx.totalChecks), static_cast<unsigned long long>(ctx.totalFailures),
                static_cast<unsigned long long>(heap.ActiveCount()), allocBalanced ? 1 : 0,
                static_cast<unsigned long long>(overall.state));

    return (ctx.totalFailures == 0u && allocBalanced) ? 0 : 1;
}
