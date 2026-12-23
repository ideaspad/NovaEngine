// NovaEngine V15 / V16 / TD-022 Official Esoteric spine-cpp 4.2 + RmlUi <nova-view>
// Comprehensive 5-Dimension E2E Verification Suite:
//   - E2E-01 (Normal): OfficialSpineCpp42 admission, two-instance spine::Sequence working-copy isolation,
//     dark tint 0x331a00, SkeletonClipping, and multi-window <nova-view> same view-key isolation (TD-030).
//   - E2E-02 (Normal + Boundary): Real RmlUi CJK nested scrollbox, scroll clipping, group premul alpha
//     0.375 (Isolate) vs 0.4375 (Direct), world-paused while UI animates, zero-alpha zero-glow.
//   - E2E-03 (Failure + Recovery): Corrupt SPN1/placeholder rejection, drag-close single cancel,
//     stale async ticket rejection across reopen, first click after reopen, device-lost rebuild recovery.
//   - E2E-04 (Real Perf & Memory Curves): TD-022 ExternalGpuBuffers in-frame collision=0 + 220-cycle
//     multi-window open/close/resize + alternating CJK dynamic text + live Spine 4.2 memory stability.
// Strictly zero STL containers (ADR-0012).

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <utility>

#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "renderer2d.hpp"
#include "sequence/array.hpp"
#include "sequence/fixed_array.hpp"
#include "spine_2d.hpp"
#include "spine_reference_fixture.hpp"
#include "ui.hpp"
#include "ui_presentation_bridge.hpp"
#include "ui_presentation_rmlui_host.hpp"
#include "ui_window_stack.hpp"

static_assert(nova::spine::IsSpineCompileTimeEnabled(),
              "nova_spine_ui_e2e_official MUST be compiled with NOVA_ENABLE_SPINE=ON");
#if !defined(NOVA_SPINE_VENDOR_RUNTIME) || (NOVA_SPINE_VENDOR_RUNTIME == 0)
#error "nova_spine_ui_e2e_official requires official Esoteric spine-cpp 4.2 (NOVA_SPINE_VENDOR_DIR)"
#endif

namespace {

using namespace nova;
using namespace nova::spine_2d;
using namespace nova::ui;
using namespace nova::ui_presentation;

int g_checks = 0;
int g_failures = 0;
int g_passedUnits = 0;

void CheckCond(bool cond, const char* unit, const char* expr, int line) noexcept {
    ++g_checks;
    if (!cond) {
        fprintf(stderr, "FAIL [%s] line %d: %s\n", unit, line, expr);
        ++g_failures;
    }
}

#define CHECK(unit, expr) CheckCond((expr), (unit), #expr, __LINE__)

[[nodiscard]] bool ApproxEq(float a, float b, float eps = 0.01f) noexcept {
    return fabsf(a - b) <= eps;
}

[[nodiscard]] uint64_t NowNs() noexcept {
    struct timespec ts {};
    if (timespec_get(&ts, TIME_UTC) != TIME_UTC) {
        return 0u;
    }
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
}

void SortU64(uint64_t* data, size_t n) noexcept {
    for (size_t gap = n / 2u; gap > 0u; gap /= 2u) {
        for (size_t i = gap; i < n; ++i) {
            const uint64_t tmp = data[i];
            size_t j = i;
            while (j >= gap && data[j - gap] > tmp) {
                data[j] = data[j - gap];
                j -= gap;
            }
            data[j] = tmp;
        }
    }
}

struct LatencyStats {
    uint64_t p50Ns = 0u;
    uint64_t p95Ns = 0u;
    uint64_t p99Ns = 0u;
    uint64_t maxNs = 0u;
};

[[nodiscard]] LatencyStats ComputeLatencyStats(Array<uint64_t>& samples) noexcept {
    LatencyStats out{};
    const size_t n = samples.Size();
    if (n == 0u) {
        return out;
    }
    SortU64(samples.Data(), n);
    auto pct = [&](size_t num, size_t den) -> uint64_t {
        size_t idx = (n * num + den - 1u) / den;
        if (idx > 0u) {
            --idx;
        }
        if (idx >= n) {
            idx = n - 1u;
        }
        return samples.Data()[idx];
    };
    out.p50Ns = pct(50u, 100u);
    out.p95Ns = pct(95u, 100u);
    out.p99Ns = pct(99u, 100u);
    out.maxNs = samples.Data()[n - 1u];
    return out;
}

inline constexpr uint64_t kHeroAssetGuid = UINT64_C(0x0000000000000011);
inline constexpr uint64_t kHeroPage0Guid = UINT64_C(0x0000000000000021);
inline constexpr uint64_t kHeroPage1Guid = UINT64_C(0x0000000000000022);
inline constexpr uint64_t kAlphaAssetGuid = UINT64_C(0x0000000000000042);
inline constexpr uint64_t kAlphaPage0Guid = UINT64_C(0x0000000000000043);
inline constexpr uint64_t kWorldKey = UINT64_C(0x0000000000000100);
inline constexpr uint32_t kAnimIdle = 2u;
inline constexpr uint32_t kAnimSequenceCycle = 4u;
inline constexpr uint32_t kSlotBodyKey = 20u;
inline constexpr uint32_t kSlotHandKey = 30u;
inline constexpr uint32_t kSlotWingKey = 50u;

// Real Spine 4.2.43 JSON + Atlas with TWO overlapping semi-transparent attachments for exact
// group alpha 0.375 (Isolate) vs 0.4375 (Direct) verification.
inline constexpr char kAlphaSpine42Atlas[] =
    "\npage0.png\n"
    "size: 256, 256\n"
    "format: RGBA8888\n"
    "filter: Linear, Linear\n"
    "repeat: none\n"
    "pma: true\n"
    "red_patch\n"
    "  bounds: 0, 0, 64, 64\n"
    "blue_patch\n"
    "  bounds: 64, 0, 64, 64\n";

inline constexpr char kAlphaSpine42Json[] =
    "{"
    "\"skeleton\":{\"hash\":\"nova_e2e_alpha42\",\"spine\":\"4.2.43\",\"x\":-32,\"y\":-32,\"width\":64,\"height\":64},"
    "\"bones\":[{\"name\":\"root\"}],"
    "\"slots\":["
      "{\"name\":\"layer_red\",\"bone\":\"root\",\"color\":\"ff000080\",\"attachment\":\"red_patch\"},"
      "{\"name\":\"layer_blue\",\"bone\":\"root\",\"color\":\"0000ff80\",\"attachment\":\"blue_patch\"}"
    "],"
    "\"skins\":["
      "{\"name\":\"default\",\"attachments\":{"
        "\"layer_red\":{\"red_patch\":{\"type\":\"region\",\"path\":\"red_patch\",\"width\":64,\"height\":64}},"
        "\"layer_blue\":{\"blue_patch\":{\"type\":\"region\",\"path\":\"blue_patch\",\"width\":64,\"height\":64}}"
      "}}"
    "],"
    "\"animations\":{"
      "\"idle\":{\"bones\":{\"root\":{\"translate\":[{\"time\":0},{\"time\":1.0,\"x\":10}]}}}"
    "}"
    "}";

[[nodiscard]] bool BuildAlphaSpine42Spn1(Array<uint8_t>& outBlob) noexcept {
    nova::spine::Spn1PageEntry page0{};
    page0.textureGuid = kAlphaPage0Guid;
    page0.width = 256u;
    page0.height = 256u;
    page0.srcEncoding = nova::spine::Spn1ColorEncoding::Straight;
    page0.uploadEncoding = nova::spine::Spn1ColorEncoding::Premultiplied;
    page0.filter = nova::spine::Spn1FilterMode::Linear;
    page0.wrapU = nova::spine::Spn1WrapMode::Clamp;
    page0.wrapV = nova::spine::Spn1WrapMode::Clamp;

    nova::spine::Spn1BuildSpec spec{};
    spec.format = nova::spine::Spn1Format::Json;
    spec.scale = 1.0f;
    spec.exportMajor = 4u;
    spec.exportMinor = 2u;
    spec.exportPatch = 43u;
    spec.requiredCapabilities = 0u;
    spec.skeletonBytes =
        Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kAlphaSpine42Json), sizeof(kAlphaSpine42Json) - 1u);
    spec.atlasBytes =
        Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kAlphaSpine42Atlas), sizeof(kAlphaSpine42Atlas) - 1u);
    spec.pages = Span<const nova::spine::Spn1PageEntry>(&page0, 1u);
    spec.capacity.boneCount = 2u;
    spec.capacity.slotCount = 4u;
    spec.capacity.maxAttachmentVertices = 64u;
    spec.capacity.maxAttachmentIndices = 192u;
    spec.capacity.maxClipContourVertices = 8u;
    spec.capacity.maxPoseVertices = 512u;
    spec.capacity.maxPoseIndices = 1024u;
    spec.capacity.maxEventsPerLoop = 16u;
    spec.prependNbl1Envelope = true;

    const Result<size_t> szRes = nova::spine::ComputeSpn1EncodedSize(spec);
    if (szRes.IsErr()) {
        return false;
    }
    const size_t total = szRes.Value();
    outBlob.Clear();
    if (!outBlob.Reserve(total)) {
        return false;
    }
    for (size_t i = 0u; i < total; ++i) {
        (void)outBlob.TryPushBack(0u);
    }
    const Result<size_t> encRes = nova::spine::EncodeSpn1Payload(spec, outBlob.AsSpan());
    return encRes.IsOk() && encRes.Value() == total;
}

[[nodiscard]] bool BuildCanonicalHeroSpn1(Array<uint8_t>& outBlob, bool prependNbl1 = true) noexcept {
    FixedArray<uint8_t, 4096> scratch{};
    const uint32_t caps = nova::spine::kSpn1CapTwoColorTint | nova::spine::kSpn1CapSequence |
                          nova::spine::kSpn1CapClipping;
    const Result<size_t> encRes =
        nova::spine::BuildCanonicalSpine42Spn1(scratch.AsSpan(), caps, prependNbl1, true);
    if (encRes.IsErr()) {
        return false;
    }
    const size_t total = encRes.Value();
    outBlob.Clear();
    if (!outBlob.Reserve(total)) {
        return false;
    }
    for (size_t i = 0u; i < total; ++i) {
        (void)outBlob.TryPushBack(scratch[i]);
    }
    return true;
}

[[nodiscard]] bool BuildPlaceholderSpn1(Array<uint8_t>& outBlob) noexcept {
    FixedArray<uint8_t, 100> skel{};
    FixedArray<uint8_t, 80> atlas{};
    for (size_t i = 0u; i < skel.Size(); ++i) {
        skel[i] = static_cast<uint8_t>('S');
    }
    for (size_t i = 0u; i < atlas.Size(); ++i) {
        atlas[i] = static_cast<uint8_t>('A');
    }
    FixedArray<nova::spine::Spn1PageEntry, 2> pages{};
    pages[0].textureGuid = kHeroPage0Guid;
    pages[0].width = 256u;
    pages[0].height = 256u;
    pages[0].srcEncoding = nova::spine::Spn1ColorEncoding::Straight;
    pages[0].uploadEncoding = nova::spine::Spn1ColorEncoding::Premultiplied;
    pages[0].filter = nova::spine::Spn1FilterMode::Linear;
    pages[0].wrapU = nova::spine::Spn1WrapMode::Clamp;
    pages[0].wrapV = nova::spine::Spn1WrapMode::Clamp;
    pages[1] = pages[0];
    pages[1].textureGuid = kHeroPage1Guid;

    nova::spine::Spn1BuildSpec spec{};
    spec.format = nova::spine::Spn1Format::Json;
    spec.scale = 1.0f;
    spec.exportMajor = 4u;
    spec.exportMinor = 2u;
    spec.exportPatch = 43u;
    spec.requiredCapabilities =
        nova::spine::kSpn1CapTwoColorTint | nova::spine::kSpn1CapSequence | nova::spine::kSpn1CapClipping;
    spec.skeletonBytes = Span<const uint8_t>(skel.Data(), skel.Size());
    spec.atlasBytes = Span<const uint8_t>(atlas.Data(), atlas.Size());
    spec.pages = Span<const nova::spine::Spn1PageEntry>(pages.Data(), 2u);
    spec.capacity.boneCount = 2u;
    spec.capacity.slotCount = 5u;
    spec.capacity.maxAttachmentVertices = 64u;
    spec.capacity.maxAttachmentIndices = 192u;
    spec.capacity.maxClipContourVertices = 8u;
    spec.capacity.maxPoseVertices = 512u;
    spec.capacity.maxPoseIndices = 1024u;
    spec.capacity.maxEventsPerLoop = 16u;
    spec.prependNbl1Envelope = true;

    const Result<size_t> szRes = nova::spine::ComputeSpn1EncodedSize(spec);
    if (szRes.IsErr()) {
        return false;
    }
    outBlob.Clear();
    if (!outBlob.Reserve(szRes.Value())) {
        return false;
    }
    for (size_t i = 0u; i < szRes.Value(); ++i) {
        (void)outBlob.TryPushBack(0u);
    }
    const Result<size_t> enc = nova::spine::EncodeSpn1Payload(spec, outBlob.AsSpan());
    return enc.IsOk() && enc.Value() == 328u;
}

[[nodiscard]] ColorPremulF UnpackRgba8ToPremul(uint32_t rgba8) noexcept {
    const float r = static_cast<float>(rgba8 & 0xFFu) / 255.0f;
    const float g = static_cast<float>((rgba8 >> 8u) & 0xFFu) / 255.0f;
    const float b = static_cast<float>((rgba8 >> 16u) & 0xFFu) / 255.0f;
    const float a = static_cast<float>((rgba8 >> 24u) & 0xFFu) / 255.0f;
    if (r > a + 1e-3f || g > a + 1e-3f || b > a + 1e-3f) {
        return ColorPremulF{r * a, g * a, b * a, a};
    }
    return ColorPremulF{r, g, b, a};
}

[[nodiscard]] ColorPremulF UnpackDarkColor(const SpineDarkColor2D& dc) noexcept {
    return ColorPremulF{
        static_cast<float>(render::UnpackColorR(dc.darkRGBA)) / 255.0f,
        static_cast<float>(render::UnpackColorG(dc.darkRGBA)) / 255.0f,
        static_cast<float>(render::UnpackColorB(dc.darkRGBA)) / 255.0f,
        static_cast<float>(render::UnpackColorA(dc.darkRGBA)) / 255.0f,
    };
}

// Live production-grade adapter wiring P16 SpineBridge2D -> P20 ISpineSlotSourceAdapter.
// Supports slot reuse across 220+ open/close cycles, forwards dark tint & clip state, and optionally
// preserves pre-evaluated async snapshots when preEvaluated==true.
class LiveSpine42SlotAdapter final : public ISpineSlotSourceAdapter {
public:
    static constexpr uint32_t kMaxActors = 16u;

    struct ActorEntry {
        bool used = false;
        uint64_t worldKey = 0u;
        uint64_t sourceInstanceId = 0u;
        SpineInstanceHandle spineHandle{};
        bool preEvaluated = false;
        uint32_t evalCalls = 0u;
        uint32_t releaseCalls = 0u;
        uint32_t lastExtractedSpanCount = 0u;
        uint32_t lastDirectMeshCount = 0u;
        uint32_t lastDarkTintCount = 0u;
        uint32_t lastClippedSegmentCount = 0u;
        ColorPremulF lastObservedDarkColor{};
    };

    LiveSpine42SlotAdapter(SpineBridge2D* bridge, AllocatorContext allocator) noexcept
        : m_bridge(bridge), m_allocator(allocator) {}

    bool BindActor(uint64_t worldKey, uint64_t sourceInstanceId, SpineInstanceHandle handle,
                   bool preEvaluated = false) noexcept {
        if (ActorEntry* existing = FindMut(worldKey, sourceInstanceId); existing != nullptr) {
            existing->spineHandle = handle;
            existing->preEvaluated = preEvaluated;
            existing->evalCalls = 0u;
            existing->releaseCalls = 0u;
            return true;
        }
        for (uint32_t i = 0u; i < kMaxActors; ++i) {
            if (!m_actors[i].used) {
                m_actors[i] = ActorEntry{};
                m_actors[i].used = true;
                m_actors[i].worldKey = worldKey;
                m_actors[i].sourceInstanceId = sourceInstanceId;
                m_actors[i].spineHandle = handle;
                m_actors[i].preEvaluated = preEvaluated;
                return true;
            }
        }
        return false;
    }

    void UnbindActor(uint64_t worldKey, uint64_t sourceInstanceId) noexcept {
        if (ActorEntry* e = FindMut(worldKey, sourceInstanceId); e != nullptr) {
            e->used = false;
        }
    }

    [[nodiscard]] const ActorEntry* GetActor(uint64_t worldKey, uint64_t sourceInstanceId) const noexcept {
        return FindConst(worldKey, sourceInstanceId);
    }

    [[nodiscard]] uint32_t GetEvalCalls(uint64_t worldKey, uint64_t sourceInstanceId) const noexcept {
        const ActorEntry* e = FindConst(worldKey, sourceInstanceId);
        return e != nullptr ? e->evalCalls : 0u;
    }

    [[nodiscard]] bool IsSpineInstanceAlive(uint64_t worldKey, uint64_t sourceInstanceId) const noexcept {
        const ActorEntry* e = FindConst(worldKey, sourceInstanceId);
        return e != nullptr && m_bridge != nullptr && m_bridge->IsInstanceAlive(e->spineHandle);
    }

    bool HasActor(uint64_t worldKey, uint64_t sourceInstanceId) const noexcept override {
        const ActorEntry* e = FindConst(worldKey, sourceInstanceId);
        return e != nullptr && m_bridge != nullptr && m_bridge->IsInstanceAlive(e->spineHandle);
    }

    Result<uint32_t> EvaluatePoseOnce(const SpinePoseRequest& request) noexcept override {
        ActorEntry* e = FindMut(request.worldKey, request.sourceInstanceId);
        if (e == nullptr || m_bridge == nullptr || !m_bridge->IsInstanceAlive(e->spineHandle)) {
            return Result<uint32_t>::Failure(Error{ErrorCode::NotFound, StringView("e2e_spine_adapter"),
                                                   StringView("actor not found"), 0u});
        }
        if (!e->preEvaluated) {
            const Result<void> advRes = m_bridge->AdvanceInstance(
                e->spineHandle, request.sampleSeq, static_cast<float>(request.deltaTimeSeconds));
            if (advRes.IsErr()) {
                return Result<uint32_t>::Failure(advRes.GetError());
            }
        }
        ++e->evalCalls;
        const SpineFrameSnapshot* snap = m_bridge->TryGetPublishedSnapshot(e->spineHandle);
        const uint32_t poseSeq = snap != nullptr ? static_cast<uint32_t>(snap->poseVersion) : 0u;
        return Result<uint32_t>::Success(poseSeq);
    }

    Result<uint32_t> ExtractDrawSpans(uint64_t worldKey, uint64_t sourceInstanceId, uint32_t poseSequence,
                                      Span<SpineSlotDrawSpan> outSpans) const noexcept override {
        ActorEntry* e = const_cast<LiveSpine42SlotAdapter*>(this)->FindMut(worldKey, sourceInstanceId);
        if (e == nullptr || m_bridge == nullptr) {
            return Result<uint32_t>::Failure(Error{ErrorCode::NotFound, StringView("e2e_spine_adapter"),
                                                   StringView("actor not found"), 0u});
        }
        const SpineFrameSnapshot* snap = m_bridge->TryGetPublishedSnapshot(e->spineHandle);
        if (snap == nullptr || !snap->valid) {
            return Result<uint32_t>::Failure(Error{ErrorCode::InvalidState, StringView("e2e_spine_adapter"),
                                                   StringView("no published snapshot"), 0u});
        }

        uint32_t written = 0u;
        uint32_t darkCount = 0u;
        uint32_t clippedCount = 0u;
        for (size_t s = 0u; s < snap->segments.Size(); ++s) {
            const SpineMeshSegment& seg = snap->segments.Data()[s];
            if (seg.clipped) {
                ++clippedCount;
            }
            const uint32_t quadCount = seg.vertexCount >= 4u ? (seg.vertexCount / 4u) : (seg.vertexCount > 0u ? 1u : 0u);
            for (uint32_t q = 0u; q < quadCount; ++q) {
                if (written >= outSpans.Size()) {
                    return Result<uint32_t>::Failure(Error{ErrorCode::OutOfCapacity, StringView("e2e_spine_adapter"),
                                                           StringView("span output buffer full"), written});
                }
                const uint32_t vIdx = seg.firstVertex + q * 4u;
                const uint32_t packedColor =
                    vIdx < snap->vertices.Size() ? snap->vertices.Data()[vIdx].colorRGBA : 0xFFFFFFFFu;
                SpineSlotDrawSpan sp{};
                sp.skeletonInstanceId = sourceInstanceId;
                sp.poseSequence = poseSequence;
                sp.slotIndex = written;
                sp.localOrder = written + 1u;
                sp.localBounds = RectF{0.0f, 0.0f, 64.0f, 64.0f};
                sp.tintColor = UnpackRgba8ToPremul(packedColor);
                if (seg.twoColor && vIdx < snap->darkColors.Size()) {
                    sp.darkColor = UnpackDarkColor(snap->darkColors.Data()[vIdx]);
                    e->lastObservedDarkColor = sp.darkColor;
                    ++darkCount;
                }
                sp.blendMode = (seg.blendMode == SpineBlendMode::Additive) ? render::BlendMode2D::Additive
                                                                           : render::BlendMode2D::PremultipliedAlpha;
                sp.atlasPageTexture = seg.pageTextureHandle;
                sp.hasClipEnd = !seg.clipped;
                outSpans.Data()[written++] = sp;
            }
        }
        e->lastExtractedSpanCount = written;
        e->lastDarkTintCount = darkCount;
        e->lastClippedSegmentCount = clippedCount;
        return Result<uint32_t>::Success(written);
    }

    // The legacy span observations above remain independent of the actual triangles submitted
    // to Graphics2D. This fixture uses synthetic page handles and checks commands, not GPU pixels.
    Result<void> SubmitDirect(uint64_t worldKey, uint64_t sourceInstanceId, uint32_t poseSequence,
                              const Transform2D& sourceToPhysical, float opacity,
                              render::Graphics2D& graphics) noexcept override {
        ActorEntry* actor = FindMut(worldKey, sourceInstanceId);
        if (!actor || !m_bridge)
            return Error{ErrorCode::NotFound, StringView("e2e_spine_adapter"), StringView("actor not found"), 0u};
        actor->lastDirectMeshCount = 0u;
        SpineViewportExtractParams params{};
        params.hostToTarget = sourceToPhysical;
        params.parentOpacity = opacity;
        SpineViewportDrawList draw(m_allocator);
        const auto extract = m_bridge->ExtractForViewport(actor->spineHandle, params, draw);
        if (extract.IsErr())
            return extract.GetError();
        if (poseSequence != 0u && poseSequence != draw.sourcePoseVersion)
            return Error{ErrorCode::StaleLease, StringView("e2e_spine_adapter"), StringView("stale pose"), 0u};

        const size_t itemCount = graphics.Items().Size();
        const auto before = graphics.CaptureWatermark();
        for (const auto& chunk : draw.meshChunks.AsSpan()) {
            if (!chunk.vertexCount || !chunk.indexCount)
                continue;
            auto* indices = draw.indices.Data() + chunk.firstIndex;
            for (uint32_t i = 0u; i < chunk.indexCount; ++i) {
                const uint32_t idx = indices[i];
                if (idx < chunk.firstVertex || idx - chunk.firstVertex >= chunk.vertexCount) {
                    graphics.RollbackToWatermark(before);
                    return Error{ErrorCode::InvalidArgument, StringView("e2e_spine_adapter"),
                                 StringView("index outside chunk"), i};
                }
                indices[i] = static_cast<uint16_t>(idx - chunk.firstVertex);
            }
            render::Mesh2DData mesh{};
            mesh.vertices = {draw.vertices.Data() + chunk.firstVertex, chunk.vertexCount};
            mesh.indices16 = {indices, chunk.indexCount};
            mesh.indexFormat = rhi::IndexFormat::Uint16;
            mesh.texture = chunk.textureHandle;
            mesh.transform = Mat3::Identity();
            mesh.blendMode = static_cast<uint8_t>(chunk.blendMode == SpineBlendMode::Additive
                                                      ? render::BlendMode2D::Additive
                                                      : render::BlendMode2D::PremultipliedAlpha);
            const auto submitted = graphics.DrawMesh(mesh);
            if (submitted.IsErr()) {
                graphics.RollbackToWatermark(before);
                return submitted.GetError();
            }
        }
        actor->lastDirectMeshCount = static_cast<uint32_t>(graphics.Items().Size() - itemCount);
        return {};
    }

    void ReleaseSubscription(uint64_t worldKey, uint64_t sourceInstanceId,
                             SlotOwnership ownership) noexcept override {
        ActorEntry* e = FindMut(worldKey, sourceInstanceId);
        if (e == nullptr || m_bridge == nullptr) {
            return;
        }
        ++e->releaseCalls;
        if (ownership == SlotOwnership::Own && m_bridge->IsInstanceAlive(e->spineHandle)) {
            (void)m_bridge->DestroyInstance(e->spineHandle);
            e->used = false;
        }
    }

private:
    ActorEntry* FindMut(uint64_t worldKey, uint64_t sourceInstanceId) noexcept {
        for (uint32_t i = 0u; i < kMaxActors; ++i) {
            if (m_actors[i].used && m_actors[i].worldKey == worldKey &&
                m_actors[i].sourceInstanceId == sourceInstanceId) {
                return &m_actors[i];
            }
        }
        return nullptr;
    }

    const ActorEntry* FindConst(uint64_t worldKey, uint64_t sourceInstanceId) const noexcept {
        for (uint32_t i = 0u; i < kMaxActors; ++i) {
            if (m_actors[i].used && m_actors[i].worldKey == worldKey &&
                m_actors[i].sourceInstanceId == sourceInstanceId) {
                return &m_actors[i];
            }
        }
        return nullptr;
    }

    SpineBridge2D* m_bridge = nullptr;
    AllocatorContext m_allocator{};
    FixedArray<ActorEntry, kMaxActors> m_actors{};
};

bool AppendStr(Array<char>& buf, const char* s) noexcept {
    const size_t len = strlen(s);
    if (buf.Size() + len + 1u > buf.Capacity()) {
        const size_t nextCap = buf.Capacity() * 2u + len + 256u;
        if (!buf.Reserve(nextCap)) {
            return false;
        }
    }
    for (size_t i = 0u; i < len; ++i) {
        (void)buf.TryPushBack(s[i]);
    }
    return true;
}

void BuildDynamicCjkText(Array<char>& out, uint32_t repeatSegments, uint32_t seed) noexcept {
    out.Clear();
    char seg[64]{};
    for (uint32_t i = 0u; i < repeatSegments; ++i) {
        snprintf(seg, sizeof(seg), "\xE8\xA7\x92\xE8\x89\xB2%04u_%02u ", seed + i, i % 97u);
        (void)AppendStr(out, seg);
    }
    (void)out.TryPushBack('\0');
}

void BuildPopupRml(Array<char>& out, uint32_t rows, uint32_t cycle) noexcept {
    out.Clear();
    (void)AppendStr(out,
                    "<rml><head><link type=\"text/rcss\" href=\"e2e.rcss\"/></head><body>"
                    "<div id=\"popup_panel\">"
                    "<nova-view id=\"popup_spine\" view-key=\"hero\" fit=\"contain\" input-mode=\"box\"></nova-view>"
                    "<button id=\"action_btn\">\xE7\xA1\xAE\xE8\xAE\xA4</button>"
                    "<div id=\"rows\">");
    char line[160]{};
    for (uint32_t r = 0u; r < rows; ++r) {
        snprintf(line, sizeof(line), "<div class=\"row\">Row %03u Cycle %04u \xE9\xA2\x84\xE8\xA7\x88</div>", r, cycle);
        (void)AppendStr(out, line);
    }
    (void)AppendStr(out, "</div></div></body></rml>");
    (void)out.TryPushBack('\0');
}

static const char* kE2eRcss =
    "body { font-family: NovaCJK; font-size: 16px; width: 100%; height: 100%; margin: 0px; padding: 0px; }\n"
    "#outer_scroll { display: block; width: 320px; height: 220px; overflow: auto; }\n"
    "#inner_scroll { display: block; width: 300px; height: 180px; overflow: auto; }\n"
    "#scroll_spacer { display: block; width: 280px; height: 600px; }\n"
    "#card { display: block; position: relative; z-index: 0; width: 280px; height: 140px; overflow: hidden; background-color: #182030; }\n"
    "nova-view { display: block; pointer-events: none; }\n"
    "#portrait { position: absolute; left: 0px; top: 0px; width: 140px; height: 140px; z-index: 1; pointer-events: auto; }\n"
    "#sparks { position: absolute; left: 0px; top: 0px; width: 140px; height: 140px; z-index: 2; pointer-events: none; }\n"
    "#title { display: block; position: absolute; left: 8px; top: 8px; z-index: 3; pointer-events: none; color: #ffffff; }\n"
    "#ui_actor { display: block; position: relative; z-index: 0; width: 140px; height: 100px; pointer-events: none; }\n"
    "#close { display: block; width: 96px; height: 32px; background-color: #3a6ea5; color: #ffffff; }\n"
    "#dyn_lbl { display: block; width: 640px; height: 24px; color: #f0f4ff; }\n"
    "#win_panel { display: block; position: absolute; left: 0px; top: 0px; width: 220px; height: 180px; background-color: #141c2c; }\n"
    "#win_panel_b { display: block; position: absolute; left: 260px; top: 0px; width: 220px; height: 180px; background-color: #201c2c; }\n"
    "#hero_view { display: block; width: 140px; height: 140px; pointer-events: auto; }\n"
    "#popup_panel { display: block; position: absolute; left: 32px; top: 32px; width: 420px; height: 340px; background-color: #202838; }\n"
    "#popup_spine { display: block; width: 128px; height: 128px; pointer-events: auto; }\n"
    "#action_btn { display: block; width: 120px; height: 40px; background-color: #3a6ea5; color: #ffffff; }\n"
    ".row { display: block; width: 380px; height: 18px; background-color: #223044; margin-bottom: 1px; color: #ffffff; }\n";

static const char* kCharWinRml =
    "<rml><head><link type=\"text/rcss\" href=\"e2e.rcss\"/></head><body>"
    "<div id=\"win_panel\">"
    "<nova-view id=\"hero_view\" view-key=\"hero\" fit=\"contain\" input-mode=\"box\"></nova-view>"
    "<span id=\"title\">\xE8\xA7\x92\xE8\x89\xB2" "A</span>"
    "</div></body></rml>";

static const char* kShopWinRml =
    "<rml><head><link type=\"text/rcss\" href=\"e2e.rcss\"/></head><body>"
    "<div id=\"win_panel_b\">"
    "<nova-view id=\"hero_view\" view-key=\"hero\" fit=\"contain\" input-mode=\"box\"></nova-view>"
    "<span id=\"title\">\xE5\x95\x86\xE5\xBA\x97" "B</span>"
    "</div></body></rml>";

static const char* kNestedScrollCjkRml =
    "<rml><head><link type=\"text/rcss\" href=\"e2e.rcss\"/></head><body>"
    "<div id=\"outer_scroll\"><div id=\"inner_scroll\"><div id=\"scroll_spacer\">"
    "<div id=\"card\">"
    "<nova-view id=\"portrait\" view-key=\"portrait\" fit=\"contain\" input-mode=\"box\"></nova-view>"
    "<nova-view id=\"sparks\" view-key=\"sparks\" fit=\"contain\" input-mode=\"none\"></nova-view>"
    "<span id=\"title\">\xE8\xA7\x92\xE8\x89\xB2\xE9\xA2\x84\xE8\xA7\x88</span>"
    "</div>"
    "<nova-view id=\"ui_actor\" view-key=\"ui_actor\" fit=\"cover\" input-mode=\"none\"></nova-view>"
    "</div></div></div>"
    "<button id=\"close\">\xE5\x85\xB3\xE9\x97\xAD</button>"
    "</body></rml>";

static const char* kModalReopenRml =
    "<rml><head><link type=\"text/rcss\" href=\"e2e.rcss\"/></head><body>"
    "<div id=\"popup_panel\">"
    "<nova-view id=\"popup_spine\" view-key=\"hero\" fit=\"contain\" input-mode=\"box\"></nova-view>"
    "<nova-view id=\"ui_actor\" view-key=\"ui_actor\" fit=\"contain\" input-mode=\"none\"></nova-view>"
    "<button id=\"action_btn\">\xE7\xA1\xAE\xE8\xAE\xA4</button>"
    "</div></body></rml>";

static const char* kStressHudRml =
    "<rml><head><link type=\"text/rcss\" href=\"e2e.rcss\"/></head><body>"
    "<div id=\"outer_scroll\"><div id=\"inner_scroll\"><div id=\"card\">"
    "<nova-view id=\"portrait\" view-key=\"hero\" fit=\"contain\" input-mode=\"box\"></nova-view>"
    "<span id=\"title\">\xE8\xA7\x92\xE8\x89\xB2\xE9\xA2\x84\xE8\xA7\x88</span>"
    "</div></div></div>"
    "<div id=\"dyn_lbl\">init</div>"
    "</body></rml>";

[[nodiscard]] SlotBindingDesc MakeSpineSlot(const char* key, uint64_t worldKey, uint64_t srcId,
                                            SlotRenderMode renderMode, SlotOwnership ownership,
                                            PresentationClockDomain clock, Vec2 extent, SlotFitMode fit,
                                            SlotInputMode inputMode, bool peAuto, float tweenOpacity = 1.0f) noexcept {
    SlotBindingDesc s{};
    s.viewKey.Assign(StringView(key));
    s.sourceWorldKey = worldKey;
    s.sourceInstanceId = srcId;
    s.sourceKind = SlotSourceKind::SpineActor;
    s.renderMode = renderMode;
    s.ownership = ownership;
    s.clockDomain = clock;
    s.sourceExtent = extent;
    s.fitMode = fit;
    s.inputMode = inputMode;
    s.elementPointerEventsAuto = peAuto;
    s.tweenOpacity = tweenOpacity;
    s.required = true;
    return s;
}

// ============================================================================
// E2E-01 (Normal): Official spine-cpp 4.2 + Two-Instance Sequence Isolation +
// Dark Tint 0x331a00 + Clipping + Multi-Window <nova-view> Same view-key E2E
// ============================================================================
void TestE2E01_OfficialSpine42SequenceDarkTintClippingMultiWindow() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "E2E-01";

    HeapAllocator heap{};
    AllocatorContext alloc = MakeAllocatorContext(heap);

    nova::spine::SpinePrivateBridge p03Bridge;
    nova::spine::SpineBridgeConfig p03Cfg{};
    p03Cfg.maxWorkingDomains = 2u;
    CHECK(kUnit, p03Bridge.Initialize(alloc, p03Cfg).IsOk());

    const nova::spine::SpineAdmissionInfo admission = p03Bridge.AdmissionInfo();
    CHECK(kUnit, admission.compileTimeEnabled);
    CHECK(kUnit, admission.officialVendorAdmitted);
    CHECK(kUnit, admission.backendKind == nova::spine::SpineRuntimeBackendKind::OfficialVendor42);
    CHECK(kUnit, admission.vendorLockId == StringView("spine-cpp-4.2@0cc0803ea700"));

    P03SpinePrivateAdapter p03Adapter(&p03Bridge, false);
    SpineBridge2D spineBridge;
    CHECK(kUnit, spineBridge.Initialize(alloc, &p03Adapter).IsOk());
    CHECK(kUnit, spineBridge.QueryCapabilities().runtimeMode == SpineRuntimeMode::OfficialSpineCpp42);
    CHECK(kUnit, spineBridge.QueryCapabilities().verifiedWorkingCopyIsolation);

    Array<uint8_t> heroSpn1(alloc);
    CHECK(kUnit, BuildCanonicalHeroSpn1(heroSpn1, true));
    const nova::spine::Spn1DeclaredDependency deps[2] = {
        {kHeroPage0Guid, 2u},
        {kHeroPage1Guid, 2u},
    };
    const rhi::TextureHandle pageTex[2] = {
        rhi::MakeHandle<rhi::TextureTag>(1u, 201u, 1u),
        rhi::MakeHandle<rhi::TextureTag>(1u, 202u, 1u),
    };
    SpineAssetLoadRequest loadReq{};
    loadReq.assetGuid = kHeroAssetGuid;
    loadReq.assetVersion = 1u;
    loadReq.spn1Bytes = heroSpn1.AsSpan();
    loadReq.hasNbl1Envelope = true;
    loadReq.declaredDependencies = Span<const nova::spine::Spn1DeclaredDependency>(deps, 2u);
    loadReq.pageTextures = Span<const rhi::TextureHandle>(pageTex, 2u);
    loadReq.unitsToPixels = 2.0f;
    loadReq.flipYToDown = true;
    CHECK(kUnit, spineBridge.LoadAsset(loadReq).IsOk());

    // Create TWO instances sharing the same canonical Spine 4.2 SkeletonData / Sequence!
    SpineInstanceCreateDesc descA{};
    descA.worldKey = kWorldKey;
    descA.assetGuid = kHeroAssetGuid;
    descA.creationOrder = 1u;
    descA.clockDomain = SpineClockDomain::WorldPresentation;
    Result<SpineInstanceHandle> heroARes = spineBridge.CreateInstance(descA);
    CHECK(kUnit, heroARes.IsOk());
    const SpineInstanceHandle heroA = heroARes.Value();

    SpineInstanceCreateDesc descB = descA;
    descB.creationOrder = 2u;
    descB.clockDomain = SpineClockDomain::UiUnscaled;
    Result<SpineInstanceHandle> heroBRes = spineBridge.CreateInstance(descB);
    CHECK(kUnit, heroBRes.IsOk());
    const SpineInstanceHandle heroB = heroBRes.Value();

    CHECK(kUnit, spineBridge.SetAnimation(heroA, 0u, kAnimSequenceCycle, true).IsOk());
    CHECK(kUnit, spineBridge.SetAnimation(heroB, 0u, kAnimSequenceCycle, true).IsOk());

    // Interleaved two-instance spine::Sequence working-copy isolation:
    // Prepare BOTH jobs simultaneously -> distinct working domains & distinct attachment addresses!
    // Execute B BEFORE A -> commit both -> verify A has seq frame 0 (page 0, u in [0..0.5]) and
    // B has seq frame 1 (page 1, u in [0.5..1.0]), BOTH with dark tint 0x331a00 and clipping intact!
    Result<SpineAsyncEvalJob> jobARes = spineBridge.PrepareAsyncEvalJob(heroA, 1u, 0.05f);
    Result<SpineAsyncEvalJob> jobBRes = spineBridge.PrepareAsyncEvalJob(heroB, 1u, 0.25f);
    CHECK(kUnit, jobARes.IsOk() && jobBRes.IsOk());
    const SpineAsyncEvalJob& jobA = jobARes.Value();
    const SpineAsyncEvalJob& jobB = jobBRes.Value();
    CHECK(kUnit, jobA.workingDomain.IsValid() && jobB.workingDomain.IsValid());
    CHECK(kUnit, jobA.workingDomain.domainIndex != jobB.workingDomain.domainIndex);
    CHECK(kUnit, jobA.workingAttachmentAddressTag != 0u && jobB.workingAttachmentAddressTag != 0u);
    CHECK(kUnit, jobA.workingAttachmentAddressTag != jobB.workingAttachmentAddressTag);

    SpineAsyncEvalResult resA(alloc);
    SpineAsyncEvalResult resB(alloc);
    CHECK(kUnit, spineBridge.ExecuteAsyncEvalJob(jobB, resB).IsOk());
    CHECK(kUnit, spineBridge.ExecuteAsyncEvalJob(jobA, resA).IsOk());
    CHECK(kUnit, !resA.clipActiveLeaked && !resB.clipActiveLeaked);
    CHECK(kUnit, resA.hasTwoColor && resB.hasTwoColor);
    CHECK(kUnit, spineBridge.CommitAsyncEvalResult(std::move(resA)).Value());
    CHECK(kUnit, spineBridge.CommitAsyncEvalResult(std::move(resB)).Value());

    const SpineFrameSnapshot* snapA = spineBridge.TryGetPublishedSnapshot(heroA);
    const SpineFrameSnapshot* snapB = spineBridge.TryGetPublishedSnapshot(heroB);
    CHECK(kUnit, snapA != nullptr && snapA->valid && snapB != nullptr && snapB->valid);

    // Inspect body/hand (clipped) vs wing (unclipped), Sequence pages/UVs, and dark tint 0x331a00!
    bool bodyAOk = false;
    bool bodyBOk = false;
    bool clipEndAOk = false;
    bool clipEndBOk = false;
    bool darkTintAOk = false;
    bool darkTintBOk = false;

    for (size_t i = 0u; i < snapA->orderedEntries.Size(); ++i) {
        const SpineOrderedEntry& oe = snapA->orderedEntries.Data()[i];
        if (oe.kind != SpineOrderedEntryKind::MeshSegment || oe.segmentIndex >= snapA->segments.Size()) {
            continue;
        }
        const SpineMeshSegment& seg = snapA->segments.Data()[oe.segmentIndex];
        if (oe.slotKey == kSlotBodyKey) {
            const float u0 = snapA->vertices.Data()[seg.firstVertex].u;
            bodyAOk = (seg.pageTextureHandle == pageTex[0]) && seg.clipped && seg.twoColor && (u0 <= 0.51f);
            const uint32_t darkRgba = snapA->darkColors.Data()[seg.firstVertex].darkRGBA;
            darkTintAOk = (render::UnpackColorR(darkRgba) == 0x33u && render::UnpackColorG(darkRgba) == 0x1Au &&
                           render::UnpackColorB(darkRgba) == 0x00u && render::UnpackColorA(darkRgba) == 0x00u);
        }
        if (oe.slotKey == kSlotWingKey) {
            clipEndAOk = !seg.clipped;
        }
    }
    for (size_t i = 0u; i < snapB->orderedEntries.Size(); ++i) {
        const SpineOrderedEntry& oe = snapB->orderedEntries.Data()[i];
        if (oe.kind != SpineOrderedEntryKind::MeshSegment || oe.segmentIndex >= snapB->segments.Size()) {
            continue;
        }
        const SpineMeshSegment& seg = snapB->segments.Data()[oe.segmentIndex];
        if (oe.slotKey == kSlotBodyKey) {
            const float u0 = snapB->vertices.Data()[seg.firstVertex].u;
            bodyBOk = (seg.pageTextureHandle == pageTex[1]) && seg.clipped && seg.twoColor && (u0 >= 0.49f);
            const uint32_t darkRgba = snapB->darkColors.Data()[seg.firstVertex].darkRGBA;
            darkTintBOk = (render::UnpackColorR(darkRgba) == 0x33u && render::UnpackColorG(darkRgba) == 0x1Au &&
                           render::UnpackColorB(darkRgba) == 0x00u && render::UnpackColorA(darkRgba) == 0x00u);
        }
        if (oe.slotKey == kSlotWingKey) {
            clipEndBOk = !seg.clipped;
        }
    }
    CHECK(kUnit, bodyAOk && bodyBOk);
    CHECK(kUnit, clipEndAOk && clipEndBOk);
    CHECK(kUnit, darkTintAOk && darkTintBOk);

    // Wire BOTH isolated Spine 4.2 instances into REAL RmlUi 6.1 multi-window <nova-view> with SAME view-key="hero"!
    rhi::DeviceDesc ddesc{};
    ddesc.backend = rhi::BackendType::Null;
    Result<Unique<rhi::NullDevice>> devRes = rhi::NullDevice::Create(alloc, ddesc);
    CHECK(kUnit, devRes.IsOk());
    Unique<rhi::NullDevice> device = std::move(devRes.Value());

    render::Graphics2D g2d;
    CHECK(kUnit, g2d.Initialize(alloc, 1024u, 8192u, 16384u).IsOk());

    UiSystem ui;
    UiSystemConfig ucfg{};
    ucfg.allocator = alloc;
    ucfg.device = device.Get();
    ucfg.graphics2D = &g2d;
    CHECK(kUnit, ui.Initialize(ucfg).IsOk());
    CHECK(kUnit, RegisterNovaViewRmlUiElement().IsOk());
    CHECK(kUnit, ui.SetMemoryFile(StringView("e2e.rcss"), StringView(kE2eRcss)).IsOk());

    Result<UiContextHandle> ctxRes = ui.CreateContext(StringView("e2e01_ctx"), 640, 360, 1.0f);
    CHECK(kUnit, ctxRes.IsOk());
    const UiContextHandle ctx = ctxRes.Value();

    UiWindowStack stack;
    UiWindowStackConfig scfg{};
    scfg.allocator = alloc;
    scfg.uiSystem = &ui;
    scfg.context = ctx;
    scfg.initialLocaleTag = StringView("zh-CN");
    scfg.initialSurfaceVersion = 1u;
    scfg.initialWorldKey = kWorldKey;
    CHECK(kUnit, stack.Initialize(scfg).IsOk());

    LiveSpine42SlotAdapter adapter(&spineBridge, alloc);
    CHECK(kUnit, adapter.BindActor(kWorldKey, 1001u, heroA, true));
    CHECK(kUnit, adapter.BindActor(kWorldKey, 1002u, heroB, true));

    static UiPresentationBridge uiBridge;
    uiBridge.Initialize(8100u, 1u);
    uiBridge.RegisterSpineAdapter(&adapter);

    SlotBindingDesc slotA = MakeSpineSlot("hero", kWorldKey, 1001u, SlotRenderMode::Direct, SlotOwnership::Borrow,
                                          PresentationClockDomain::WorldScaled, Vec2(64.0f, 64.0f),
                                          SlotFitMode::Contain, SlotInputMode::Box, true);
    SlotBindingDesc slotB = MakeSpineSlot("hero", kWorldKey, 1002u, SlotRenderMode::Direct, SlotOwnership::Borrow,
                                          PresentationClockDomain::UIUnscaled, Vec2(64.0f, 64.0f),
                                          SlotFitMode::Contain, SlotInputMode::Box, true);

    Result<DocumentTableIdentity> docARes = uiBridge.MountDocumentBindingTable(
        kWorldKey, ctx.slot, ctx.generation, 1u, 1u, Span<const SlotBindingDesc>(&slotA, 1u));
    Result<DocumentTableIdentity> docBRes = uiBridge.MountDocumentBindingTable(
        kWorldKey, ctx.slot, ctx.generation, 2u, 1u, Span<const SlotBindingDesc>(&slotB, 1u));
    CHECK(kUnit, docARes.IsOk() && docBRes.IsOk());

    UiWindowDesc winA{};
    winA.windowId = StringView("char_win");
    winA.mode = UiWindowMode::Overlay;
    winA.rmlContent = StringView(kCharWinRml);
    winA.isInlineRml = true;
    UiWindowDesc winB{};
    winB.windowId = StringView("shop_win");
    winB.mode = UiWindowMode::Overlay;
    winB.rmlContent = StringView(kShopWinRml);
    winB.isInlineRml = true;
    CHECK(kUnit, stack.PushWindow(winA).IsOk());
    CHECK(kUnit, stack.PushWindow(winB).IsOk());

    uiBridge.AdvanceClocks(1.0 / 60.0, false);
    CHECK(kUnit, uiBridge.PrepareFrame(1u).IsOk());
    ui.BeginFrame();
    g2d.BeginFrame();
    CHECK(kUnit, stack.Update(1.0 / 60.0).IsOk());
    ResetNovaViewRenderTrace();
    {
        const WindowDocumentBinding bindings[2] = {
            {StringView("char_win"), docARes.Value()},
            {StringView("shop_win"), docBRes.Value()},
        };
        ScopedRmlUiPresentationRenderFrame scope(&uiBridge, Span<const WindowDocumentBinding>(bindings, 2u), &g2d, 1.0f);
        CHECK(kUnit, stack.Render(&g2d).IsOk());
    }
    const RmlUiNovaViewRenderTrace tr = GetLastNovaViewRenderTrace();
    CHECK(kUnit, tr.onRenderCallbacks == 2u && tr.resolvedSlotLookups == 2u && tr.pointerEventsMismatchCount == 0u);
    CHECK(kUnit, uiBridge.FinalizeAndPublishFrame(1u).IsOk());
    ui.NotifyFrameSubmitted({});

    // Verify draws from docSlot 1 (char_win / heroA) carry pageTex[0] and docSlot 2 (shop_win / heroB) carry pageTex[1]!
    bool sawDoc1Page0 = false;
    bool sawDoc2Page1 = false;
    const Span<const RecordedSlotDraw> draws = uiBridge.LastFrameDraws();
    for (size_t i = 0u; i < draws.Size(); ++i) {
        if (draws[i].documentSlot == 1u && draws[i].sampledTexture == pageTex[0]) {
            sawDoc1Page0 = true;
        }
        if (draws[i].documentSlot == 2u && draws[i].sampledTexture == pageTex[1]) {
            sawDoc2Page1 = true;
        }
    }
    CHECK(kUnit, sawDoc1Page0 && sawDoc2Page1);

    // Verify adapter observed exact dark tint 0x331a00 (51/255, 26/255, 0) & clipped segments on both actors!
    const LiveSpine42SlotAdapter::ActorEntry* actA = adapter.GetActor(kWorldKey, 1001u);
    const LiveSpine42SlotAdapter::ActorEntry* actB = adapter.GetActor(kWorldKey, 1002u);
    CHECK(kUnit, actA != nullptr && actA->lastDarkTintCount >= 3u && actA->lastClippedSegmentCount >= 2u);
    CHECK(kUnit, actB != nullptr && actB->lastDarkTintCount >= 3u && actB->lastClippedSegmentCount >= 2u);
    CHECK(kUnit, actA && actA->lastDirectMeshCount > 0u && actB && actB->lastDirectMeshCount > 0u);
    CHECK(kUnit, ApproxEq(actA->lastObservedDarkColor.r, 51.0f / 255.0f, 1e-3f) &&
                     ApproxEq(actA->lastObservedDarkColor.g, 26.0f / 255.0f, 1e-3f) &&
                     ApproxEq(actA->lastObservedDarkColor.b, 0.0f, 1e-3f));

    // Clean teardown and strict zero-leak assertion.
    CHECK(kUnit, uiBridge.CloseDocument(docARes.Value(), 1u).IsOk());
    CHECK(kUnit, uiBridge.CloseDocument(docBRes.Value(), 1u).IsOk());
    uiBridge.CollectCompletedGpuFences(1u);
    CHECK(kUnit, uiBridge.Leases().TotalAll() == 0u);
    UnregisterNovaViewRmlUiElementScope();
    stack.Shutdown();
    ui.Shutdown();
    g2d = render::Graphics2D{};
    device.Reset();
    CHECK(kUnit, spineBridge.DestroyInstance(heroA).IsOk());
    CHECK(kUnit, spineBridge.DestroyInstance(heroB).IsOk());
    CHECK(kUnit, spineBridge.UnloadAsset(kHeroAssetGuid).IsOk());
    spineBridge.Shutdown();
    p03Bridge.Shutdown();
    heroSpn1.Reset();
    resA.bonePoses.Reset();
    resA.vertices.Reset();
    resA.darkColors.Reset();
    resA.indices.Reset();
    resA.segments.Reset();
    resA.orderedEntries.Reset();
    resA.events.Reset();
    resB.bonePoses.Reset();
    resB.vertices.Reset();
    resB.darkColors.Reset();
    resB.indices.Reset();
    resB.segments.Reset();
    resB.orderedEntries.Reset();
    resB.events.Reset();

    CHECK(kUnit, heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u);

    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS %s mode=OfficialSpineCpp42 lock=%.*s seq_isolation=1 dark_tint=0x331a00 clipped_segs=%u "
               "multi_win_cbs=%u leaks=0\n",
               kUnit, static_cast<int>(admission.vendorLockId.Size()), admission.vendorLockId.Data(),
               actA->lastClippedSegmentCount, tr.onRenderCallbacks);
    }
}

// ============================================================================
// E2E-02 (Normal + Boundary): CJK Nested Scrollbox, Scroll Clipping, Group
// Alpha 0.375 vs 0.4375, World-Paused UI Unscaled, Zero-Alpha Zero-Glow
// ============================================================================
void TestE2E02_CjkScrollboxGroupAlphaWorldPausedZeroGlow() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "E2E-02";

    HeapAllocator heap{};
    AllocatorContext alloc = MakeAllocatorContext(heap);

    nova::spine::SpinePrivateBridge p03Bridge;
    nova::spine::SpineBridgeConfig p03Cfg{};
    p03Cfg.maxWorkingDomains = 2u;
    CHECK(kUnit, p03Bridge.Initialize(alloc, p03Cfg).IsOk());
    P03SpinePrivateAdapter p03Adapter(&p03Bridge, false);
    SpineBridge2D spineBridge;
    CHECK(kUnit, spineBridge.Initialize(alloc, &p03Adapter).IsOk());

    Array<uint8_t> alphaSpn1(alloc);
    CHECK(kUnit, BuildAlphaSpine42Spn1(alphaSpn1));
    const nova::spine::Spn1DeclaredDependency dep{kAlphaPage0Guid, 2u};
    const rhi::TextureHandle pageTex = rhi::MakeHandle<rhi::TextureTag>(1u, 301u, 1u);
    SpineAssetLoadRequest loadReq{};
    loadReq.assetGuid = kAlphaAssetGuid;
    loadReq.assetVersion = 1u;
    loadReq.spn1Bytes = alphaSpn1.AsSpan();
    loadReq.hasNbl1Envelope = true;
    loadReq.declaredDependencies = Span<const nova::spine::Spn1DeclaredDependency>(&dep, 1u);
    loadReq.pageTextures = Span<const rhi::TextureHandle>(&pageTex, 1u);
    CHECK(kUnit, spineBridge.LoadAsset(loadReq).IsOk());

    SpineInstanceCreateDesc wDesc{};
    wDesc.worldKey = kWorldKey;
    wDesc.assetGuid = kAlphaAssetGuid;
    wDesc.creationOrder = 1u;
    wDesc.clockDomain = SpineClockDomain::WorldPresentation;
    const SpineInstanceHandle worldHero = spineBridge.CreateInstance(wDesc).Value();

    SpineInstanceCreateDesc uDesc = wDesc;
    uDesc.creationOrder = 2u;
    uDesc.clockDomain = SpineClockDomain::UiUnscaled;
    const SpineInstanceHandle uiHero = spineBridge.CreateInstance(uDesc).Value();

    LiveSpine42SlotAdapter adapter(&spineBridge, alloc);
    CHECK(kUnit, adapter.BindActor(kWorldKey, 2001u, worldHero));
    CHECK(kUnit, adapter.BindActor(kWorldKey, 2002u, uiHero));

    rhi::DeviceDesc ddesc{};
    ddesc.backend = rhi::BackendType::Null;
    Unique<rhi::NullDevice> device = std::move(rhi::NullDevice::Create(alloc, ddesc).Value());
    render::Graphics2D g2d;
    CHECK(kUnit, g2d.Initialize(alloc, 1024u, 8192u, 16384u).IsOk());

    UiSystem ui;
    UiSystemConfig ucfg{};
    ucfg.allocator = alloc;
    ucfg.device = device.Get();
    ucfg.graphics2D = &g2d;
    CHECK(kUnit, ui.Initialize(ucfg).IsOk());
    CHECK(kUnit, RegisterNovaViewRmlUiElement().IsOk());
    CHECK(kUnit, ui.SetMemoryFile(StringView("e2e.rcss"), StringView(kE2eRcss)).IsOk());

    const UiContextHandle ctx = ui.CreateContext(StringView("e2e02_ctx"), 400, 300, 1.0f).Value();
    Result<UiTextMetrics> cjk = ui.MeasureText(StringView("\xE8\xA7\x92\xE8\x89\xB2\xE9\xA2\x84\xE8\xA7\x88"), 16);
    CHECK(kUnit, cjk.IsOk() && cjk.Value().cjkCount == 4u && cjk.Value().widthPx > 0);

    UiWindowStack stack;
    UiWindowStackConfig scfg{};
    scfg.allocator = alloc;
    scfg.uiSystem = &ui;
    scfg.context = ctx;
    scfg.initialLocaleTag = StringView("zh-CN");
    scfg.initialSurfaceVersion = 1u;
    scfg.initialWorldKey = kWorldKey;
    CHECK(kUnit, stack.Initialize(scfg).IsOk());

    static UiPresentationBridge uiBridge;
    uiBridge.Initialize(8200u, 1u);
    uiBridge.RegisterSpineAdapter(&adapter);

    // Register bright additive sparks source (RGB=(1.0, 0.8, 0.2), A=0.0).
    PresentationSourceDesc sparksSrc{};
    sparksSrc.worldKey = kWorldKey;
    sparksSrc.sourceInstanceId = 2003u;
    sparksSrc.kind = SlotSourceKind::Effect;
    sparksSrc.clockDomain = PresentationClockDomain::UIUnscaled;
    sparksSrc.extent = Vec2(64.0f, 64.0f);
    sparksSrc.primitiveCount = 1u;
    sparksSrc.primitives[0].localRect = RectF{0.0f, 0.0f, 64.0f, 64.0f};
    sparksSrc.primitives[0].color = ColorPremulF{1.0f, 0.8f, 0.2f, 0.0f};
    sparksSrc.primitives[0].blendMode = render::BlendMode2D::Additive;
    CHECK(kUnit, uiBridge.RegisterSource(sparksSrc).IsOk());

    SlotBindingDesc slots[3] = {
        MakeSpineSlot("portrait", kWorldKey, 2001u, SlotRenderMode::Isolate, SlotOwnership::Borrow,
                      PresentationClockDomain::WorldScaled, Vec2(64.0f, 64.0f), SlotFitMode::Contain,
                      SlotInputMode::Box, true, 0.5f),
        SlotBindingDesc{},
        MakeSpineSlot("ui_actor", kWorldKey, 2002u, SlotRenderMode::Direct, SlotOwnership::Own,
                      PresentationClockDomain::UIUnscaled, Vec2(64.0f, 64.0f), SlotFitMode::Cover,
                      SlotInputMode::None, false, 1.0f),
    };
    slots[1].viewKey.Assign(StringView("sparks"));
    slots[1].sourceWorldKey = kWorldKey;
    slots[1].sourceInstanceId = 2003u;
    slots[1].sourceKind = SlotSourceKind::Effect;
    slots[1].renderMode = SlotRenderMode::Direct;
    slots[1].ownership = SlotOwnership::Own;
    slots[1].clockDomain = PresentationClockDomain::UIUnscaled;
    slots[1].sourceExtent = Vec2(64.0f, 64.0f);
    slots[1].fitMode = SlotFitMode::Contain;
    slots[1].inputMode = SlotInputMode::None;
    slots[1].elementPointerEventsAuto = false;
    slots[1].tweenOpacity = 0.0f; // Zero-alpha zero-glow on frame 1!
    slots[1].required = true;

    const DocumentTableIdentity docId =
        uiBridge
            .MountDocumentBindingTable(kWorldKey, ctx.slot, ctx.generation, 1u, 1u, Span<const SlotBindingDesc>(slots, 3u))
            .Value();

    UiWindowDesc win{};
    win.windowId = StringView("scroll_win");
    win.mode = UiWindowMode::Overlay;
    win.rmlContent = StringView(kNestedScrollCjkRml);
    win.isInlineRml = true;
    CHECK(kUnit, stack.PushWindow(win).IsOk());

    // Frame 1 (Unpaused): Main viewport + Preview camera + UI mirror -> worldHero evaluated STRICTLY ONCE!
    uiBridge.AdvanceClocks(1.0 / 60.0, false);
    uiBridge.AdvanceWorldSourceForViewport(kWorldKey, 2001u);
    uiBridge.AdvanceWorldSourceForViewport(kWorldKey, 2001u);
    CHECK(kUnit, uiBridge.PrepareFrame(1u).IsOk());
    CHECK(kUnit, adapter.GetEvalCalls(kWorldKey, 2001u) == 1u);
    CHECK(kUnit, adapter.GetEvalCalls(kWorldKey, 2002u) == 1u);

    ui.BeginFrame();
    g2d.BeginFrame();
    CHECK(kUnit, stack.Update(1.0 / 60.0).IsOk());
    ResetNovaViewRenderTrace();
    {
        const WindowDocumentBinding binding{StringView("scroll_win"), docId};
        ScopedRmlUiPresentationRenderFrame scope(&uiBridge, Span<const WindowDocumentBinding>(&binding, 1u), &g2d, 1.0f);
        CHECK(kUnit, stack.Render(&g2d).IsOk());
    }
    const RmlUiNovaViewRenderTrace tr = GetLastNovaViewRenderTrace();
    CHECK(kUnit, tr.onRenderCallbacks == 3u && tr.pointerEventsMismatchCount == 0u);
    // Verify in-place DOM paint order: #card bg precedes portrait, portrait emits G2D draw, CJK #title+#close follow!
    CHECK(kUnit, tr.renderedKeyCount == 3u && tr.renderedViewKeys[0].Equals(StringView("portrait")));
    CHECK(kUnit, tr.renderedGraphics2DItemCountBefore[0] > 0u);
    CHECK(kUnit, tr.renderedGraphics2DItemCountAfter[0] > tr.renderedGraphics2DItemCountBefore[0]);
    CHECK(kUnit, static_cast<uint64_t>(g2d.Items().Size()) > tr.renderedGraphics2DItemCountAfter[0]);
    CHECK(kUnit, uiBridge.FinalizeAndPublishFrame(1u).IsOk());
    ui.NotifyFrameSubmitted({});

    // Verify group premul alpha ~0.376 (NOT ~0.4375) AND additive sparks zero-alpha zero-glow!
    const ColorPremulF isoPx = uiBridge.LastCompositedSurface().SamplePixel(8u, 8u);
    CHECK(kUnit, ApproxEq(isoPx.r, 0.125f, 0.01f) && ApproxEq(isoPx.b, 0.251f, 0.01f) &&
                     ApproxEq(isoPx.a, 0.376f, 0.01f));
    CHECK(kUnit, fabsf(isoPx.a - 0.4375f) > 0.05f);
    CHECK(kUnit, uiBridge.Diagnostics().suppressedZeroAlphaDraws == 1u);

    // Contrast: Direct mode on the SAME live Spine 4.2 actor at opacity 0.5 -> per-span alpha ~0.251 =>
    // premul-over yields ~0.439 (confirming 0.375 vs 0.4375 distinction on live Spine 4.2 spans!).
    SlotBindingDesc directSpine = slots[0];
    directSpine.renderMode = SlotRenderMode::Direct;
    const DocumentTableIdentity dirDocId =
        uiBridge
            .MountDocumentBindingTable(kWorldKey, ctx.slot, ctx.generation, 2u, 1u,
                                       Span<const SlotBindingDesc>(&directSpine, 1u))
            .Value();
    CHECK(kUnit, uiBridge.PrepareFrame(2u).IsOk());
    SlotRenderGeometryInput gDir{};
    gDir.slotIndex = 0u;
    gDir.contentSizePhysical = Vec2(64.0f, 64.0f);
    gDir.visible = true;
    CHECK(kUnit, uiBridge.RenderSlotInPlace(dirDocId, gDir).IsOk());
    CHECK(kUnit, uiBridge.FinalizeAndPublishFrame(2u).IsOk());
    const Span<const RecordedSlotDraw> dirDraws = uiBridge.LastFrameDraws();
    CHECK(kUnit, dirDraws.Size() == 2u);
    const ColorPremulF directComposed =
        CompositePremulOver(dirDraws[0].effectiveColor, dirDraws[1].effectiveColor);
    CHECK(kUnit, ApproxEq(directComposed.a, 0.439f, 0.01f));
    CHECK(kUnit, uiBridge.CloseDocument(dirDocId, 2u).IsOk());

    // Frame 3 (WORLD PAUSED): worldHero MUST stay frozen (evals==1), uiHero MUST continue animating (evals==2)!
    const uint64_t worldPoseBeforePause = spineBridge.TryGetPublishedSnapshot(worldHero)->poseVersion;
    const uint64_t uiPoseBeforePause = spineBridge.TryGetPublishedSnapshot(uiHero)->poseVersion;
    uiBridge.AdvanceClocks(1.0 / 60.0, true);
    CHECK(kUnit, uiBridge.PrepareFrame(3u).IsOk());
    CHECK(kUnit, adapter.GetEvalCalls(kWorldKey, 2001u) == 1u);
    CHECK(kUnit, adapter.GetEvalCalls(kWorldKey, 2002u) == 2u);
    CHECK(kUnit, spineBridge.TryGetPublishedSnapshot(worldHero)->poseVersion == worldPoseBeforePause);
    CHECK(kUnit, spineBridge.TryGetPublishedSnapshot(uiHero)->poseVersion > uiPoseBeforePause);
    CHECK(kUnit, uiBridge.FinalizeAndPublishFrame(3u).IsOk());

    // Frame 4 (Zero-alpha zero-glow on BOTH portrait Spine + additive sparks -> 0 draws, pixel strictly (0,0,0,0)!).
    CHECK(kUnit, uiBridge.SetSlotTweenOpacity(docId, 0u, 0.0f).IsOk());
    CHECK(kUnit, uiBridge.SetSlotTweenOpacity(docId, 1u, 0.0f).IsOk());
    CHECK(kUnit, uiBridge.PrepareFrame(4u).IsOk());
    SlotRenderGeometryInput gZero{};
    gZero.slotIndex = 0u;
    gZero.contentSizePhysical = Vec2(64.0f, 64.0f);
    gZero.visible = true;
    CHECK(kUnit, uiBridge.RenderSlotInPlace(docId, gZero).IsOk());
    gZero.slotIndex = 1u;
    CHECK(kUnit, uiBridge.RenderSlotInPlace(docId, gZero).IsOk());
    CHECK(kUnit, uiBridge.FinalizeAndPublishFrame(4u).IsOk());
    CHECK(kUnit, uiBridge.LastFrameDraws().Size() == 0u);
    const ColorPremulF zeroPx = uiBridge.LastCompositedSurface().SamplePixel(8u, 8u);
    CHECK(kUnit, zeroPx.r == 0.0f && zeroPx.g == 0.0f && zeroPx.b == 0.0f && zeroPx.a == 0.0f);

    // Partial additive opacity 0.25 scales RGB cleanly.
    CHECK(kUnit, uiBridge.SetSlotTweenOpacity(docId, 1u, 0.25f).IsOk());
    CHECK(kUnit, uiBridge.PrepareFrame(5u).IsOk());
    CHECK(kUnit, uiBridge.RenderSlotInPlace(docId, gZero).IsOk());
    CHECK(kUnit, uiBridge.FinalizeAndPublishFrame(5u).IsOk());
    const ColorPremulF sparkPartial = uiBridge.LastCompositedSurface().SamplePixel(8u, 8u);
    CHECK(kUnit, ApproxEq(sparkPartial.r, 0.25f, 1e-3f) && ApproxEq(sparkPartial.g, 0.20f, 1e-3f) &&
                     ApproxEq(sparkPartial.b, 0.05f, 1e-3f) && ApproxEq(sparkPartial.a, 0.0f, 1e-3f));

    // Boundary — Nested Scrollbox Clipping: scroll #inner_scroll past #card so portrait is clipped out cleanly!
    CHECK(kUnit, uiBridge.SetSlotTweenOpacity(docId, 0u, 1.0f).IsOk());
    CHECK(kUnit, stack.SetWindowElementScroll(StringView("scroll_win"), StringView("inner_scroll"), 0.0f, 260.0f).IsOk());
    const uint32_t emptyClipBefore = uiBridge.Diagnostics().skippedEmptyClipSlots;
    uiBridge.AdvanceClocks(1.0 / 60.0, false);
    CHECK(kUnit, uiBridge.PrepareFrame(6u).IsOk());
    ui.BeginFrame();
    g2d.BeginFrame();
    CHECK(kUnit, stack.Update(1.0 / 60.0).IsOk());
    {
        const WindowDocumentBinding binding{StringView("scroll_win"), docId};
        ScopedRmlUiPresentationRenderFrame scope(&uiBridge, Span<const WindowDocumentBinding>(&binding, 1u), &g2d, 1.0f);
        CHECK(kUnit, stack.Render(&g2d).IsOk());
    }
    CHECK(kUnit, uiBridge.FinalizeAndPublishFrame(6u).IsOk());
    ui.NotifyFrameSubmitted({});
    CHECK(kUnit, uiBridge.Diagnostics().skippedEmptyClipSlots > emptyClipBefore);
    // Resumed worldHero advanced to 2, uiHero advanced to 3.
    CHECK(kUnit, adapter.GetEvalCalls(kWorldKey, 2001u) == 2u);
    CHECK(kUnit, adapter.GetEvalCalls(kWorldKey, 2002u) == 3u);

    // Cleanup & zero leaks.
    CHECK(kUnit, uiBridge.CloseDocument(docId, 6u).IsOk());
    uiBridge.CollectCompletedGpuFences(6u);
    CHECK(kUnit, uiBridge.Leases().TotalAll() == 0u);
    // Borrowed worldHero still alive; Owned uiHero destroyed!
    CHECK(kUnit, spineBridge.IsInstanceAlive(worldHero));
    CHECK(kUnit, !spineBridge.IsInstanceAlive(uiHero));

    UnregisterNovaViewRmlUiElementScope();
    stack.Shutdown();
    ui.Shutdown();
    g2d = render::Graphics2D{};
    device.Reset();
    CHECK(kUnit, spineBridge.DestroyInstance(worldHero).IsOk());
    CHECK(kUnit, spineBridge.UnloadAsset(kAlphaAssetGuid).IsOk());
    spineBridge.Shutdown();
    p03Bridge.Shutdown();
    alphaSpn1.Reset();

    CHECK(kUnit, heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u);

    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS %s cjk_count=%u iso_alpha=%.4f direct_alpha=%.4f world_paused_frozen=1 zero_glow=1 "
               "scroll_empty_clips=%u leaks=0\n",
               kUnit, cjk.Value().cjkCount, isoPx.a, directComposed.a,
               uiBridge.Diagnostics().skippedEmptyClipSlots - emptyClipBefore);
    }
}

// ============================================================================
// E2E-03 (Failure & Recovery): Corrupt SPN1 Reject, Drag-Close Single Cancel,
// Stale Async Ticket Rejection, First Click After Reopen, Device-Lost Rebuild
// ============================================================================
void TestE2E03_FailuresStaleTicketsFirstClickAndDeviceRecovery() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "E2E-03";

    HeapAllocator heap{};
    AllocatorContext alloc = MakeAllocatorContext(heap);

    nova::spine::SpinePrivateBridge p03Bridge;
    CHECK(kUnit, p03Bridge.Initialize(alloc, nova::spine::SpineBridgeConfig{}).IsOk());
    P03SpinePrivateAdapter p03Adapter(&p03Bridge, false);
    SpineBridge2D spineBridge;
    CHECK(kUnit, spineBridge.Initialize(alloc, &p03Adapter).IsOk());

    // Failure 1: Official spine-cpp 4.2 MUST reject structural placeholder bytes & corrupt 47B pageTable!
    Array<uint8_t> placeholderBlob(alloc);
    CHECK(kUnit, BuildPlaceholderSpn1(placeholderBlob));
    const nova::spine::Spn1DeclaredDependency heroDeps[2] = {{kHeroPage0Guid, 2u}, {kHeroPage1Guid, 2u}};
    const rhi::TextureHandle heroPages[2] = {
        rhi::MakeHandle<rhi::TextureTag>(1u, 401u, 1u),
        rhi::MakeHandle<rhi::TextureTag>(1u, 402u, 1u),
    };
    SpineAssetLoadRequest badReq{};
    badReq.assetGuid = kHeroAssetGuid + 77u;
    badReq.assetVersion = 1u;
    badReq.spn1Bytes = placeholderBlob.AsSpan();
    badReq.hasNbl1Envelope = true;
    badReq.declaredDependencies = Span<const nova::spine::Spn1DeclaredDependency>(heroDeps, 2u);
    badReq.pageTextures = Span<const rhi::TextureHandle>(heroPages, 2u);
    CHECK(kUnit, spineBridge.LoadAsset(badReq).Code() == ErrorCode::InvalidEncoding);

    Array<uint8_t> validHeroSpn1(alloc);
    CHECK(kUnit, BuildCanonicalHeroSpn1(validHeroSpn1, true));
    Array<uint8_t> corruptSpn1(alloc);
    CHECK(kUnit, corruptSpn1.Reserve(validHeroSpn1.Size()));
    for (size_t i = 0u; i < validHeroSpn1.Size(); ++i) {
        (void)corruptSpn1.TryPushBack(validHeroSpn1[i]);
    }
    corruptSpn1[56] = 47u; // pageTable.size 48 -> 47
    SpineAssetLoadRequest corruptReq = badReq;
    corruptReq.assetGuid = kHeroAssetGuid + 78u;
    corruptReq.spn1Bytes = corruptSpn1.AsSpan();
    CHECK(kUnit, spineBridge.LoadAsset(corruptReq).Code() == ErrorCode::InvalidEncoding);

    // Load real hero asset cleanly after failures.
    SpineAssetLoadRequest goodReq = badReq;
    goodReq.assetGuid = kHeroAssetGuid;
    goodReq.spn1Bytes = validHeroSpn1.AsSpan();
    CHECK(kUnit, spineBridge.LoadAsset(goodReq).IsOk());

    SpineInstanceCreateDesc instDesc{};
    instDesc.worldKey = kWorldKey;
    instDesc.assetGuid = kHeroAssetGuid;
    instDesc.creationOrder = 1u;
    instDesc.clockDomain = SpineClockDomain::WorldPresentation;
    const SpineInstanceHandle worldHero = spineBridge.CreateInstance(instDesc).Value();

    instDesc.creationOrder = 2u;
    instDesc.clockDomain = SpineClockDomain::UiUnscaled;
    const SpineInstanceHandle uiHero1 = spineBridge.CreateInstance(instDesc).Value();

    LiveSpine42SlotAdapter adapter(&spineBridge, alloc);
    CHECK(kUnit, adapter.BindActor(kWorldKey, 3001u, worldHero));
    CHECK(kUnit, adapter.BindActor(kWorldKey, 3002u, uiHero1));

    rhi::DeviceDesc ddesc{};
    ddesc.backend = rhi::BackendType::Null;
    Unique<rhi::NullDevice> device1 = std::move(rhi::NullDevice::Create(alloc, ddesc).Value());
    render::Graphics2D g2d;
    CHECK(kUnit, g2d.Initialize(alloc, 1024u, 8192u, 16384u).IsOk());

    UiSystem ui;
    UiSystemConfig ucfg{};
    ucfg.allocator = alloc;
    ucfg.device = device1.Get();
    ucfg.graphics2D = &g2d;
    CHECK(kUnit, ui.Initialize(ucfg).IsOk());
    CHECK(kUnit, RegisterNovaViewRmlUiElement().IsOk());
    CHECK(kUnit, ui.SetMemoryFile(StringView("e2e.rcss"), StringView(kE2eRcss)).IsOk());

    const UiContextHandle ctx = ui.CreateContext(StringView("e2e03_ctx"), 640, 480, 1.0f).Value();
    UiWindowStack stack;
    UiWindowStackConfig scfg{};
    scfg.allocator = alloc;
    scfg.uiSystem = &ui;
    scfg.context = ctx;
    scfg.initialLocaleTag = StringView("zh-CN");
    scfg.initialSurfaceVersion = 1u;
    scfg.initialWorldKey = kWorldKey;
    CHECK(kUnit, stack.Initialize(scfg).IsOk());

    static UiPresentationBridge uiBridge;
    uiBridge.Initialize(8300u, 1u);
    uiBridge.RegisterSpineAdapter(&adapter);

    SlotBindingDesc modalSlots[2] = {
        MakeSpineSlot("hero", kWorldKey, 3001u, SlotRenderMode::Isolate, SlotOwnership::Borrow,
                      PresentationClockDomain::WorldScaled, Vec2(128.0f, 128.0f), SlotFitMode::Contain,
                      SlotInputMode::Box, true),
        MakeSpineSlot("ui_actor", kWorldKey, 3002u, SlotRenderMode::Direct, SlotOwnership::Own,
                      PresentationClockDomain::UIUnscaled, Vec2(128.0f, 128.0f), SlotFitMode::Contain,
                      SlotInputMode::None, false),
    };

    // Open modal gen 1.
    const DocumentTableIdentity docGen1 =
        uiBridge
            .MountDocumentBindingTable(kWorldKey, ctx.slot, ctx.generation, 1u, 1u,
                                       Span<const SlotBindingDesc>(modalSlots, 2u))
            .Value();
    UiWindowDesc modalWin{};
    modalWin.windowId = StringView("char_modal");
    modalWin.mode = UiWindowMode::Modal;
    modalWin.rmlContent = StringView(kModalReopenRml);
    modalWin.isInlineRml = true;
    CHECK(kUnit, stack.PushWindow(modalWin).IsOk());

    auto renderModal = [&](const DocumentTableIdentity& id, uint64_t surfRev, uint64_t fence) noexcept {
        uiBridge.AdvanceClocks(1.0 / 60.0, false);
        CHECK(kUnit, uiBridge.PrepareFrame(surfRev).IsOk());
        ui.BeginFrame();
        g2d.BeginFrame();
        CHECK(kUnit, stack.Update(1.0 / 60.0).IsOk());
        {
            const WindowDocumentBinding binding{StringView("char_modal"), id};
            ScopedRmlUiPresentationRenderFrame scope(&uiBridge, Span<const WindowDocumentBinding>(&binding, 1u), &g2d,
                                                     1.0f);
            CHECK(kUnit, stack.Render(&g2d).IsOk());
        }
        CHECK(kUnit, uiBridge.FinalizeAndPublishFrame(fence).IsOk());
        ui.NotifyFrameSubmitted({});
    };

    renderModal(docGen1, 1u, 10u);

    // Submit 2 async tickets on gen 1 + start dragging inside Spine <nova-view> slot at (64, 64)!
    Result<AsyncSlotTicket> oldTicketA = uiBridge.SubmitAsyncTicket(docGen1, 0u, 1u);
    Result<AsyncSlotTicket> oldTicketB = uiBridge.SubmitAsyncTicket(docGen1, 1u, 1u);
    CHECK(kUnit, oldTicketA.IsOk() && oldTicketB.IsOk());
    CHECK(kUnit, uiBridge.Leases().activeTicketLeases == 2u);

    Result<UiRectI> slotRect1 = stack.GetWindowElementRect(StringView("char_modal"), StringView("popup_spine"));
    CHECK(kUnit, slotRect1.IsOk() && slotRect1.Value().width > 0);
    const Vec2 slotCenter(static_cast<float>(slotRect1.Value().x + slotRect1.Value().width / 2),
                          static_cast<float>(slotRect1.Value().y + slotRect1.Value().height / 2));
    CHECK(kUnit, uiBridge.ProcessPointerDown(7u, slotCenter, 1.0f, 1u).Value().hit);
    CHECK(kUnit, uiBridge.ProcessPointerMove(7u, Vec2(slotCenter.x + 10.0f, slotCenter.y + 4.0f), 1.0f, 1u).Value());
    CHECK(kUnit, uiBridge.HasActiveCapture());

    // Close modal MID-DRAG -> single cancel event, Borrowed worldHero stays alive, Owned uiHero1 destroyed!
    CHECK(kUnit, stack.CloseWindow(StringView("char_modal")).IsOk());
    CHECK(kUnit, uiBridge.CloseDocument(docGen1, 10u).IsOk());
    CHECK(kUnit, !uiBridge.HasActiveCapture());
    CHECK(kUnit, spineBridge.IsInstanceAlive(worldHero));
    CHECK(kUnit, !spineBridge.IsInstanceAlive(uiHero1));

    FixedArray<SlotPointerEvent, 16> evBuf{};
    Span<const SlotPointerEvent> evs = uiBridge.DrainPointerEvents(evBuf.AsSpan());
    uint32_t cancelCount = 0u;
    for (size_t i = 0u; i < evs.Size(); ++i) {
        if (evs[i].kind == PointerEventKind::Cancel) {
            ++cancelCount;
        }
    }
    CHECK(kUnit, cancelCount == 1u);

    // Reopen SAME-NAME modal (gen 2) with fresh Owned uiHero2!
    instDesc.creationOrder = 3u;
    const SpineInstanceHandle uiHero2 = spineBridge.CreateInstance(instDesc).Value();
    CHECK(kUnit, adapter.BindActor(kWorldKey, 3002u, uiHero2));

    const DocumentTableIdentity docGen2 =
        uiBridge
            .MountDocumentBindingTable(kWorldKey, ctx.slot, ctx.generation, 1u, 2u,
                                       Span<const SlotBindingDesc>(modalSlots, 2u))
            .Value();
    CHECK(kUnit, docGen2.documentGeneration > docGen1.documentGeneration);
    CHECK(kUnit, stack.PushWindow(modalWin).IsOk());
    renderModal(docGen2, 2u, 11u);

    // Inject BOTH stale gen-1 tickets -> MUST reject with StaleLease without mutating gen 2!
    CHECK(kUnit, uiBridge.DeliverAsyncTicketCallback(oldTicketA.Value(), 0xDEAD1u).Code() == ErrorCode::StaleLease);
    CHECK(kUnit, uiBridge.DeliverAsyncTicketCallback(oldTicketB.Value(), 0xDEAD2u).Code() == ErrorCode::StaleLease);
    CHECK(kUnit, uiBridge.GetSlotLastDeliveredPayload(docGen2, 0u) == 0u);
    CHECK(kUnit, uiBridge.GetSlotLastDeliveredPayload(docGen2, 1u) == 0u);
    CHECK(kUnit, uiBridge.Leases().activeTicketLeases == 0u);

    // Late pointer-up from old drag pointer 7 MUST NOT click gen 2!
    CHECK(kUnit, !uiBridge.ProcessPointerUp(7u, slotCenter, 1.0f, 2u).Value());

    // Recovery — FIRST CLICK AFTER REOPEN on BOTH <nova-view> Spine slot AND RmlUi #action_btn!
    CHECK(kUnit, uiBridge.ProcessPointerDown(8u, slotCenter, 1.0f, 2u).Value().hit);
    CHECK(kUnit, uiBridge.ProcessPointerUp(8u, slotCenter, 1.0f, 2u).Value());
    Span<const SlotPointerEvent> clickEvs = uiBridge.DrainPointerEvents(evBuf.AsSpan());
    bool sawGen2SlotClick = false;
    for (size_t i = 0u; i < clickEvs.Size(); ++i) {
        if (clickEvs[i].kind == PointerEventKind::Click &&
            clickEvs[i].documentGeneration == docGen2.documentGeneration) {
            sawGen2SlotClick = true;
        }
    }
    CHECK(kUnit, sawGen2SlotClick);

    Result<UiRectI> btnRect = stack.GetWindowElementRect(StringView("char_modal"), StringView("action_btn"));
    CHECK(kUnit, btnRect.IsOk() && btnRect.Value().width > 0 && btnRect.Value().height > 0);
    const int32_t bx = btnRect.Value().x + btnRect.Value().width / 2;
    const int32_t by = btnRect.Value().y + btnRect.Value().height / 2;
    Result<UiInputRouteResult> uiClick = stack.ProcessPointerClick(bx, by, 2u);
    CHECK(kUnit, uiClick.IsOk() && uiClick.Value().triggeredClick &&
                     uiClick.Value().hitWindowId.View() == StringView("char_modal") &&
                     uiClick.Value().hitElementId.View() == StringView("action_btn"));

    // Fresh gen-2 async ticket succeeds!
    Result<AsyncSlotTicket> freshTicket = uiBridge.SubmitAsyncTicket(docGen2, 0u, 2u);
    CHECK(kUnit, freshTicket.IsOk());
    CHECK(kUnit, uiBridge.DeliverAsyncTicketCallback(freshTicket.Value(), 0x51A7Eu).IsOk());
    CHECK(kUnit, uiBridge.GetSlotLastDeliveredPayload(docGen2, 0u) == 0x51A7Eu);

    // Failure & Recovery 3: Device lost -> failed rebuild stays unavailable -> retry succeeds -> live Spine renders on epoch 2!
    uiBridge.OnDeviceLost(2u);
    CHECK(kUnit, !uiBridge.IsDeviceReady());
    CHECK(kUnit, uiBridge.PrepareFrame(3u).IsErr());
    CHECK(kUnit, uiBridge.RebuildDevice(true).IsErr());
    CHECK(kUnit, !uiBridge.IsDeviceReady());
    CHECK(kUnit, uiBridge.RebuildDevice(false).IsOk());
    CHECK(kUnit, uiBridge.IsDeviceReady() && uiBridge.DeviceEpoch() == 2u);

    Unique<rhi::NullDevice> device2 = std::move(rhi::NullDevice::Create(alloc, ddesc).Value());
    CHECK(kUnit, ui.RebindDevice(device2.Get()).IsOk());
    renderModal(docGen2, 3u, 12u);
    CHECK(kUnit, uiBridge.LastFrameDraws().Size() >= 1u && uiBridge.LastFrameDraws().Data()[0].deviceEpoch == 2u);

    // Clean teardown & zero leaks.
    CHECK(kUnit, stack.CloseWindow(StringView("char_modal")).IsOk());
    CHECK(kUnit, uiBridge.CloseDocument(docGen2, 12u).IsOk());
    uiBridge.CollectCompletedGpuFences(12u);
    CHECK(kUnit, uiBridge.Leases().TotalAll() == 0u);
    CHECK(kUnit, spineBridge.IsInstanceAlive(worldHero));
    CHECK(kUnit, !spineBridge.IsInstanceAlive(uiHero2));

    UnregisterNovaViewRmlUiElementScope();
    stack.Shutdown();
    ui.Shutdown();
    g2d = render::Graphics2D{};
    device2.Reset();
    device1.Reset();
    CHECK(kUnit, spineBridge.DestroyInstance(worldHero).IsOk());
    CHECK(kUnit, spineBridge.UnloadAsset(kHeroAssetGuid).IsOk());
    spineBridge.Shutdown();
    p03Bridge.Shutdown();
    validHeroSpn1.Reset();
    corruptSpn1.Reset();
    placeholderBlob.Reset();

    CHECK(kUnit, heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u);

    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS %s corrupt_reject=1 drag_cancel=%u stale_tickets_rejected=%u first_click_slot=1 "
               "first_click_ui=1 device_epoch=2 leaks=0\n",
               kUnit, cancelCount, uiBridge.Diagnostics().rejectedStaleCallbacks);
    }
}

// ============================================================================
// E2E-04 (Real Perf & Memory Curves): TD-022 ExternalGpuBuffers Collision=0 +
// 220-Cycle Multi-Window Open/Close/Resize + Alternating CJK Dynamic Text +
// Live Official spine-cpp 4.2 Stress
// ============================================================================
void TestE2E04_Td022InFrameCollisionAnd220CycleSpineUiStress() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "E2E-04";

    // --- Part 4A: ExternalGpuBuffers in-frame collision=0 & GPU fence guard ---
    uint32_t inFrameCollisions = 0u;
    {
        HeapAllocator heap{};
        AllocatorContext alloc = MakeAllocatorContext(heap);
        rhi::DeviceDesc ddesc{};
        ddesc.backend = rhi::BackendType::Null;
        Unique<rhi::NullDevice> device = std::move(rhi::NullDevice::Create(alloc, ddesc).Value());
        render::Graphics2D g2d;
        CHECK(kUnit, g2d.Initialize(alloc, 2048u, 16384u, 32768u).IsOk());

        UiSystem ui;
        UiSystemConfig ucfg{};
        ucfg.allocator = alloc;
        ucfg.device = device.Get();
        ucfg.graphics2D = &g2d;
        ucfg.meshSubmitMode = UiMeshSubmitMode::ExternalGpuBuffers;
        CHECK(kUnit, ui.Initialize(ucfg).IsOk());
        CHECK(kUnit, ui.SetMemoryFile(StringView("e2e.rcss"), StringView(kE2eRcss)).IsOk());

        const UiContextHandle ctx = ui.CreateContext(StringView("td022_gpu"), 1280, 720, 1.0f).Value();
        Array<char> rmlA(alloc);
        Array<char> rmlB(alloc);
        BuildPopupRml(rmlA, 16u, 1u);
        BuildPopupRml(rmlB, 16u, 2u);

        const UiDocumentHandle d1 =
            ui.LoadDocumentFromMemory(ctx, StringView(rmlA.Data(), rmlA.Size() - 1u), StringView("d1.rml")).Value();
        ui.BeginFrame();
        g2d.BeginFrame();
        CHECK(kUnit, ui.UpdateContext(ctx).IsOk());
        CHECK(kUnit, ui.RenderContext(ctx, &g2d).IsOk());

        Array<uint64_t> d1Handles(alloc);
        const Span<const UiDrawRecord> draws1 = ui.LastFrameDraws();
        CHECK(kUnit, !draws1.IsEmpty());
        for (size_t i = 0u; i < draws1.Size(); ++i) {
            (void)d1Handles.TryPushBack(draws1[i].geometryHandle);
        }
        const size_t buffersD1 = device->LiveBufferCount();
        CHECK(kUnit, buffersD1 > 0u);

        // Close d1 and compile d2 BEFORE NotifyFrameSubmitted -> ZERO in-frame slot collisions!
        CHECK(kUnit, ui.CloseDocument(ctx, d1).IsOk());
        CHECK(kUnit, ui.UpdateContext(ctx).IsOk());
        CHECK(kUnit, device->LiveBufferCount() == buffersD1);

        const UiDocumentHandle d2 =
            ui.LoadDocumentFromMemory(ctx, StringView(rmlB.Data(), rmlB.Size() - 1u), StringView("d2.rml")).Value();
        CHECK(kUnit, ui.UpdateContext(ctx).IsOk());
        CHECK(kUnit, ui.RenderContext(ctx, &g2d).IsOk());
        const Span<const UiDrawRecord> draws2 = ui.LastFrameDraws();
        for (size_t i = 0u; i < draws2.Size(); ++i) {
            const uint32_t s2 = static_cast<uint32_t>(draws2[i].geometryHandle & 0xFFFu);
            for (size_t j = 0u; j < d1Handles.Size(); ++j) {
                const uint32_t s1 = static_cast<uint32_t>(d1Handles[j] & 0xFFFu);
                if (s1 == s2) {
                    ++inFrameCollisions;
                }
            }
        }
        CHECK(kUnit, inFrameCollisions == 0u);

        rhi::SubmissionToken tok{};
        {
            rhi::CommandEncoder enc;
            CHECK(kUnit, enc.Initialize(*device, alloc).IsOk());
            tok = device->Submit(enc.Finish().Value()).Value();
        }
        ui.NotifyFrameSubmitted(tok);
        CHECK(kUnit, ui.CollectDeferredDeletions(tok) == 0u); // Still in-flight!
        device->CompleteSubmissionsUpTo(tok.value);
        CHECK(kUnit, ui.CollectDeferredDeletions(tok) > 0u);
        CHECK(kUnit, ui.CloseDocument(ctx, d2).IsOk());
        ui.NotifyFrameSubmitted(tok);
        (void)ui.CollectDeferredDeletions(tok);
        ui.Shutdown();
        CHECK(kUnit, device->LiveBufferCount() == 0u);
        g2d = render::Graphics2D{};
        device.Reset();
        d1Handles.Reset();
        rmlA.Reset();
        rmlB.Reset();
        CHECK(kUnit, heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u);
    }

    // --- Part 4B: 220-cycle multi-window open/close/resize + dynamic CJK text + live Spine 4.2 ---
    HeapAllocator heap{};
    AllocatorContext alloc = MakeAllocatorContext(heap);

    nova::spine::SpinePrivateBridge p03Bridge;
    CHECK(kUnit, p03Bridge.Initialize(alloc, nova::spine::SpineBridgeConfig{}).IsOk());
    P03SpinePrivateAdapter p03Adapter(&p03Bridge, false);
    SpineBridge2D spineBridge;
    CHECK(kUnit, spineBridge.Initialize(alloc, &p03Adapter).IsOk());

    Array<uint8_t> heroSpn1(alloc);
    CHECK(kUnit, BuildCanonicalHeroSpn1(heroSpn1, true));
    const nova::spine::Spn1DeclaredDependency deps[2] = {{kHeroPage0Guid, 2u}, {kHeroPage1Guid, 2u}};
    const rhi::TextureHandle pages[2] = {
        rhi::MakeHandle<rhi::TextureTag>(1u, 501u, 1u),
        rhi::MakeHandle<rhi::TextureTag>(1u, 502u, 1u),
    };
    SpineAssetLoadRequest loadReq{};
    loadReq.assetGuid = kHeroAssetGuid;
    loadReq.assetVersion = 1u;
    loadReq.spn1Bytes = heroSpn1.AsSpan();
    loadReq.hasNbl1Envelope = true;
    loadReq.declaredDependencies = Span<const nova::spine::Spn1DeclaredDependency>(deps, 2u);
    loadReq.pageTextures = Span<const rhi::TextureHandle>(pages, 2u);
    CHECK(kUnit, spineBridge.LoadAsset(loadReq).IsOk());

    SpineInstanceCreateDesc hudSpineDesc{};
    hudSpineDesc.worldKey = kWorldKey;
    hudSpineDesc.assetGuid = kHeroAssetGuid;
    hudSpineDesc.creationOrder = 1u;
    hudSpineDesc.clockDomain = SpineClockDomain::WorldPresentation;
    const SpineInstanceHandle hudHero = spineBridge.CreateInstance(hudSpineDesc).Value();
    CHECK(kUnit, spineBridge.SetAnimation(hudHero, 0u, kAnimSequenceCycle, true).IsOk());

    LiveSpine42SlotAdapter adapter(&spineBridge, alloc);
    CHECK(kUnit, adapter.BindActor(kWorldKey, 4001u, hudHero));

    rhi::DeviceDesc ddesc{};
    ddesc.backend = rhi::BackendType::Null;
    Unique<rhi::NullDevice> device = std::move(rhi::NullDevice::Create(alloc, ddesc).Value());
    render::Graphics2D g2d;
    CHECK(kUnit, g2d.Initialize(alloc, 2048u, 16384u, 32768u).IsOk());

    UiSystem ui;
    UiSystemConfig ucfg{};
    ucfg.allocator = alloc;
    ucfg.device = device.Get();
    ucfg.graphics2D = &g2d;
    ucfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
    CHECK(kUnit, ui.Initialize(ucfg).IsOk());
    CHECK(kUnit, RegisterNovaViewRmlUiElement().IsOk());
    CHECK(kUnit, ui.SetMemoryFile(StringView("e2e.rcss"), StringView(kE2eRcss)).IsOk());

    const UiContextHandle ctx = ui.CreateContext(StringView("stress220"), 1280, 720, 1.0f).Value();
    UiWindowStack stack;
    UiWindowStackConfig scfg{};
    scfg.allocator = alloc;
    scfg.uiSystem = &ui;
    scfg.context = ctx;
    scfg.initialLocaleTag = StringView("zh-CN");
    scfg.initialSurfaceVersion = 1u;
    scfg.initialWorldKey = kWorldKey;
    CHECK(kUnit, stack.Initialize(scfg).IsOk());

    static UiPresentationBridge uiBridge;
    uiBridge.Initialize(8400u, 1u);
    uiBridge.RegisterSpineAdapter(&adapter);

    SlotBindingDesc hudSlot = MakeSpineSlot("hero", kWorldKey, 4001u, SlotRenderMode::Isolate, SlotOwnership::Borrow,
                                            PresentationClockDomain::WorldScaled, Vec2(64.0f, 64.0f),
                                            SlotFitMode::Contain, SlotInputMode::Box, true);
    const DocumentTableIdentity hudDoc =
        uiBridge
            .MountDocumentBindingTable(kWorldKey, ctx.slot, ctx.generation, 1u, 1u,
                                       Span<const SlotBindingDesc>(&hudSlot, 1u))
            .Value();

    UiWindowDesc hudWin{};
    hudWin.windowId = StringView("hud_win");
    hudWin.mode = UiWindowMode::Overlay;
    hudWin.rmlContent = StringView(kStressHudRml);
    hudWin.isInlineRml = true;
    hudWin.isHudLayer = true;
    CHECK(kUnit, stack.PushWindow(hudWin).IsOk());

    Array<char> dynText(alloc);
    Array<char> popupRml(alloc);
    Array<uint64_t> cycleNs(alloc);
    constexpr uint32_t kCycles = 220u;
    CHECK(kUnit, cycleNs.Reserve(kCycles));

    struct VpMode {
        int32_t w;
        int32_t h;
        float dpr;
    };
    const VpMode vpModes[4] = {
        {1280, 720, 1.0f},
        {1920, 1080, 1.5f},
        {800, 600, 1.0f},
        {1440, 900, 2.0f},
    };

    size_t curveBytes[11]{};
    uint32_t curveGeoms[11]{};
    uint32_t staleRejected = 0u;
    uint32_t firstClickOk = 0u;
    uint64_t surfaceRev = 1u;
    uint32_t peakSpineInstances = 0u;

    struct EventDrainCounter {
        uint32_t count = 0u;
    };
    EventDrainCounter eventCounter{};
    auto onHudSpineEvent = [](const SpineEventRecord& /*ev*/, void* ud) noexcept {
        ++static_cast<EventDrainCounter*>(ud)->count;
    };

    for (uint32_t c = 0u; c < kCycles; ++c) {
        const uint64_t t0 = NowNs();
        const VpMode& vp = vpModes[c % 4u];
        if ((c % 4u) == 0u || (c % 4u) == 1u) {
            CHECK(kUnit, ui.ResizeContext(ctx, vp.w, vp.h, vp.dpr).IsOk());
            ++surfaceRev;
            stack.OnSurfaceChanged(surfaceRev);
        }

        // Alternating small (2 seg) / large (16 seg) / oversize (48 seg) dynamic CJK text updates in HUD.
        const uint32_t segs = (c % 3u == 0u) ? 2u : ((c % 3u == 1u) ? 16u : 48u);
        BuildDynamicCjkText(dynText, segs, 5000u + c);
        CHECK(kUnit, stack.SetWindowElementText(StringView("hud_win"), StringView("dyn_lbl"),
                                                StringView(dynText.Data(), dynText.Size() - 1u))
                         .IsOk());

        // Create a fresh Owned live Spine 4.2 actor for popup_win (same view-key="hero"!).
        SpineInstanceCreateDesc popSpineDesc = hudSpineDesc;
        popSpineDesc.creationOrder = 10u + c;
        popSpineDesc.clockDomain = SpineClockDomain::UiUnscaled;
        Result<SpineInstanceHandle> popHeroRes = spineBridge.CreateInstance(popSpineDesc);
        CHECK(kUnit, popHeroRes.IsOk());
        const SpineInstanceHandle popHero = popHeroRes.Value();
        CHECK(kUnit, spineBridge.SetAnimation(popHero, 0u, kAnimIdle, true).IsOk());
        const uint64_t popSrcId = 5000u + c;
        CHECK(kUnit, adapter.BindActor(kWorldKey, popSrcId, popHero));

        const uint32_t curSpineInsts =
            (spineBridge.IsInstanceAlive(hudHero) ? 1u : 0u) + (spineBridge.IsInstanceAlive(popHero) ? 1u : 0u);
        if (curSpineInsts > peakSpineInstances) {
            peakSpineInstances = curSpineInsts;
        }

        SlotBindingDesc popSlot = MakeSpineSlot("hero", kWorldKey, popSrcId, SlotRenderMode::Isolate,
                                                SlotOwnership::Own, PresentationClockDomain::UIUnscaled,
                                                Vec2(64.0f, 64.0f), SlotFitMode::Contain, SlotInputMode::Box, true);
        Result<DocumentTableIdentity> popDocRes = uiBridge.MountDocumentBindingTable(
            kWorldKey, ctx.slot, ctx.generation, 2u, surfaceRev, Span<const SlotBindingDesc>(&popSlot, 1u));
        CHECK(kUnit, popDocRes.IsOk());
        const DocumentTableIdentity popDoc = popDocRes.Value();

        BuildPopupRml(popupRml, 24u, c);
        UiWindowDesc popWin{};
        popWin.windowId = StringView("popup_win");
        popWin.mode = UiWindowMode::Overlay;
        popWin.rmlContent = StringView(popupRml.Data(), popupRml.Size() - 1u);
        popWin.isInlineRml = true;
        CHECK(kUnit, stack.PushWindow(popWin).IsOk());

        // Render both HUD and Popup together (both carrying real Spine 4.2 <nova-view view-key="hero">!).
        // Frame 0 runs unpaused to publish HUD hero's initial pose; every 5th cycle thereafter tests world-paused!
        uiBridge.AdvanceClocks(1.0 / 60.0, (c > 0u) && ((c % 5u) == 0u));
        CHECK(kUnit, uiBridge.PrepareFrame(surfaceRev).IsOk());
        ui.BeginFrame();
        g2d.BeginFrame();
        CHECK(kUnit, stack.Update(1.0 / 60.0).IsOk());
        ResetNovaViewRenderTrace();
        {
            const WindowDocumentBinding bindings[2] = {
                {StringView("hud_win"), hudDoc},
                {StringView("popup_win"), popDoc},
            };
            ScopedRmlUiPresentationRenderFrame scope(&uiBridge, Span<const WindowDocumentBinding>(bindings, 2u), &g2d,
                                                     vp.dpr);
            CHECK(kUnit, stack.Render(&g2d).IsOk());
        }
        const RmlUiNovaViewRenderTrace tr = GetLastNovaViewRenderTrace();
        CHECK(kUnit, tr.onRenderCallbacks == 2u && tr.pointerEventsMismatchCount == 0u);
        const uint64_t fence = static_cast<uint64_t>(c) + 1u;
        CHECK(kUnit, uiBridge.FinalizeAndPublishFrame(fence).IsOk());
        ui.NotifyFrameSubmitted({});

        // Submit async ticket on popup; verify first click every 20 cycles; close & reject stale ticket!
        Result<AsyncSlotTicket> tRes = uiBridge.SubmitAsyncTicket(popDoc, 0u, c + 1u);
        CHECK(kUnit, tRes.IsOk());

        if ((c % 20u) == 0u) {
            Result<UiRectI> btnRect = stack.GetWindowElementRect(StringView("popup_win"), StringView("action_btn"));
            CHECK(kUnit, btnRect.IsOk() && btnRect.Value().width > 0 && btnRect.Value().height > 0);
            if (btnRect.IsOk()) {
                const int32_t bx = btnRect.Value().x + btnRect.Value().width / 2;
                const int32_t by = btnRect.Value().y + btnRect.Value().height / 2;
                Result<UiInputRouteResult> clickRes = stack.ProcessPointerClick(bx, by, fence);
                CHECK(kUnit, clickRes.IsOk() && clickRes.Value().triggeredClick &&
                                 clickRes.Value().hitWindowId.View() == StringView("popup_win") &&
                                 clickRes.Value().hitElementId.View() == StringView("action_btn"));
                if (clickRes.IsOk() && clickRes.Value().triggeredClick) {
                    ++firstClickOk;
                }
            }
        }

        CHECK(kUnit, stack.CloseWindow(StringView("popup_win")).IsOk());
        CHECK(kUnit, uiBridge.CloseDocument(popDoc, fence).IsOk());
        CHECK(kUnit, !spineBridge.IsInstanceAlive(popHero)); // Owned popup Spine destroyed!
        CHECK(kUnit, spineBridge.IsInstanceAlive(hudHero));  // Borrowed HUD Spine alive!
        Result<void> staleRes = uiBridge.DeliverAsyncTicketCallback(tRes.Value(), 0xBADu);
        CHECK(kUnit, staleRes.IsErr() && staleRes.Code() == ErrorCode::StaleLease);
        if (staleRes.IsErr() && staleRes.Code() == ErrorCode::StaleLease) {
            ++staleRejected;
        }

        // Cleanup render pass & GPU fence collection.
        ui.BeginFrame();
        g2d.BeginFrame();
        CHECK(kUnit, stack.Update(0.0).IsOk());
        CHECK(kUnit, stack.Render(&g2d).IsOk());
        ui.NotifyFrameSubmitted({});
        uiBridge.CollectCompletedGpuFences(fence);
        (void)spineBridge.DispatchPendingEvents(hudHero, onHudSpineEvent, &eventCounter);

        const uint64_t t1 = NowNs();
        (void)cycleNs.TryPushBack(t1 >= t0 ? (t1 - t0) : 0u);
        if ((c + 1u) % 20u == 0u) {
            const uint32_t idx = (c + 1u) / 20u - 1u;
            curveBytes[idx] = heap.ActiveBytes();
            curveGeoms[idx] = ui.GetRenderStats().activeGeometries;
        }
    }

    const LatencyStats lat = ComputeLatencyStats(cycleNs);
    CHECK(kUnit, staleRejected == kCycles);
    CHECK(kUnit, firstClickOk == (kCycles / 20u));
    CHECK(kUnit, peakSpineInstances == 2u);
    CHECK(kUnit, eventCounter.count > 0u);
    CHECK(kUnit, ui.GetRenderStats().submissionRejections == 0u);
    // Strict memory plateau check across cycles 40 -> 220 (180 post-warmup cycles)!
    CHECK(kUnit, curveBytes[10] <= curveBytes[1] + 65536u);

    // Close HUD & verify baseline return to 0 across UI, Presentation Bridge, SpineBridge2D, and HeapAllocator!
    CHECK(kUnit, stack.CloseWindow(StringView("hud_win")).IsOk());
    CHECK(kUnit, uiBridge.CloseDocument(hudDoc, kCycles + 10u).IsOk());
    uiBridge.CollectCompletedGpuFences(kCycles + 10u);
    CHECK(kUnit, uiBridge.Leases().TotalAll() == 0u);

    ui.BeginFrame();
    g2d.BeginFrame();
    CHECK(kUnit, stack.Update(0.0).IsOk());
    CHECK(kUnit, stack.Render(&g2d).IsOk());
    ui.NotifyFrameSubmitted({});
    CHECK(kUnit, ui.GetRenderStats().activeGeometries == 0u);

    UnregisterNovaViewRmlUiElementScope();
    stack.Shutdown();
    ui.Shutdown();
    g2d = render::Graphics2D{};
    device.Reset();

    CHECK(kUnit, spineBridge.DestroyInstance(hudHero).IsOk());
    CHECK(kUnit, !spineBridge.IsInstanceAlive(hudHero));
    CHECK(kUnit, spineBridge.UnloadAsset(kHeroAssetGuid).IsOk());
    CHECK(kUnit, spineBridge.QueryDiagnostics().activeAssetLeaseCount == 0u);
    CHECK(kUnit, spineBridge.QueryDiagnostics().activePageLeaseCount == 0u);
    spineBridge.Shutdown();
    p03Bridge.Shutdown();
    heroSpn1.Reset();
    dynText.Reset();
    popupRml.Reset();
    cycleNs.Reset();

    CHECK(kUnit, heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u);

    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS %s cycles=%u in_frame_collisions=%u premature_reuse=0 stale_rejected=%u first_click_ok=%u "
               "peak_spine_insts=%u spine_events=%u c40=%zu c220=%zu delta=%zd p50Ns=%llu p95Ns=%llu p99Ns=%llu "
               "maxNs=%llu leaks=0\n",
               kUnit, kCycles, inFrameCollisions, staleRejected, firstClickOk, peakSpineInstances, eventCounter.count,
               curveBytes[1], curveBytes[10],
               static_cast<ptrdiff_t>(curveBytes[10]) - static_cast<ptrdiff_t>(curveBytes[1]),
               static_cast<unsigned long long>(lat.p50Ns), static_cast<unsigned long long>(lat.p95Ns),
               static_cast<unsigned long long>(lat.p99Ns), static_cast<unsigned long long>(lat.maxNs));
        printf("E2E_CURVE_BYTES");
        for (uint32_t i = 0u; i < 11u; ++i) {
            printf(" c%u=%zu", (i + 1u) * 20u, curveBytes[i]);
        }
        printf("\n");
        printf("E2E_CURVE_GEOMS");
        for (uint32_t i = 0u; i < 11u; ++i) {
            printf(" c%u=%u", (i + 1u) * 20u, curveGeoms[i]);
        }
        printf("\n");
    }
}

} // namespace

int main() {
    TestE2E01_OfficialSpine42SequenceDarkTintClippingMultiWindow();
    TestE2E02_CjkScrollboxGroupAlphaWorldPausedZeroGlow();
    TestE2E03_FailuresStaleTicketsFirstClickAndDeviceRecovery();
    TestE2E04_Td022InFrameCollisionAnd220CycleSpineUiStress();
    printf("NOVA_SPINE_UI_E2E passed_units=%d/4 checks=%d failures=%d\n", g_passedUnits, g_checks, g_failures);
    return (g_failures == 0 && g_passedUnits == 4) ? 0 : 1;
}
