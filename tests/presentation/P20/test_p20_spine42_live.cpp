// NovaEngine P20 + P16 Live Official Esoteric spine-cpp 4.2 Integration Test.
// Proves P20's optional ISpineSlotSourceAdapter hook wired end-to-end to REAL P16 SpineBridge2D
// and REAL official Esoteric spine-cpp 4.2 (SpineRuntimeMode::OfficialSpineCpp42).
// Strictly zero STL containers (ADR-0012).

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "renderer2d.hpp"
#include "spine_2d.hpp"
#include "ui_presentation_bridge.hpp"

namespace {

using namespace nova;
using namespace nova::spine_2d;
using namespace nova::ui_presentation;

int g_failures = 0;
int g_passedUnits = 0;

void CheckCond(bool cond, const char* unit, const char* expr, int line) noexcept {
    if (!cond) {
        printf("FAIL [%s] line %d: %s\n", unit, line, expr);
        ++g_failures;
    }
}

#define CHECK(unit, expr) CheckCond((expr), (unit), #expr, __LINE__)

[[nodiscard]] bool ApproxEq(float a, float b, float eps = 0.01f) noexcept {
    return fabsf(a - b) <= eps;
}

inline constexpr uint64_t kAssetGuid = UINT64_C(0x0000000000000042);
inline constexpr uint64_t kPageTexGuid = UINT64_C(0x0000000000000043);
inline constexpr uint64_t kWorldKey = UINT64_C(0x0000000000000100);

// Real Spine 4.2.43 JSON + Atlas with TWO overlapping semi-transparent attachments:
// - slot "layer_red": color "ff000080" (straight red, alpha 128/255 ~= 0.50196)
// - slot "layer_blue": color "0000ff80" (straight blue, alpha 128/255 ~= 0.50196)
// Rendered via real official Esoteric spine-cpp 4.2 into two distinct segments (or vertices)
// so P20 Isolate mode at group opacity 0.5 produces exact ~0.375 alpha (NOT ~0.4375)!
inline constexpr char kLiveSpine42Atlas[] =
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

inline constexpr char kLiveSpine42Json[] =
    "{"
    "\"skeleton\":{\"hash\":\"nova_p20_live42\",\"spine\":\"4.2.43\",\"x\":-32,\"y\":-32,\"width\":64,\"height\":64},"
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

[[nodiscard]] bool BuildLiveSpine42Spn1(AllocatorContext /*alloc*/, Array<uint8_t>& outBlob) noexcept {
    nova::spine::Spn1PageEntry page0{};
    page0.textureGuid = kPageTexGuid;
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
        Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kLiveSpine42Json), sizeof(kLiveSpine42Json) - 1u);
    spec.atlasBytes =
        Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kLiveSpine42Atlas), sizeof(kLiveSpine42Atlas) - 1u);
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

    const Result<size_t> sizeRes = nova::spine::ComputeSpn1EncodedSize(spec);
    if (sizeRes.IsErr()) {
        return false;
    }
    const size_t total = sizeRes.Value();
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

[[nodiscard]] ColorPremulF UnpackRgba8ToPremul(uint32_t rgba8) noexcept {
    // Vertex2D::colorRGBA stores packed little-endian RGBA8 (premultiplied when PMA atlas/bridge).
    const float r = static_cast<float>(rgba8 & 0xFFu) / 255.0f;
    const float g = static_cast<float>((rgba8 >> 8u) & 0xFFu) / 255.0f;
    const float b = static_cast<float>((rgba8 >> 16u) & 0xFFu) / 255.0f;
    const float a = static_cast<float>((rgba8 >> 24u) & 0xFFu) / 255.0f;
    // Spine vertex light color on straight RGBA8: premultiply if r/g/b > a (handles straight slot color cleanly).
    if (r > a + 1e-3f || g > a + 1e-3f || b > a + 1e-3f) {
        return ColorPremulF{r * a, g * a, b * a, a};
    }
    return ColorPremulF{r, g, b, a};
}

// Concrete production-style adapter connecting P16 SpineBridge2D -> P20 ISpineSlotSourceAdapter.
class LiveP16SpineSlotAdapter final : public ISpineSlotSourceAdapter {
public:
    static constexpr uint32_t kMaxActors = 8u;

    struct ActorEntry {
        bool used = false;
        uint64_t worldKey = 0u;
        uint64_t sourceInstanceId = 0u;
        SpineInstanceHandle spineHandle{};
        uint32_t evalCalls = 0u;
        uint32_t releaseCalls = 0u;
    };

    explicit LiveP16SpineSlotAdapter(SpineBridge2D* bridge) noexcept : m_bridge(bridge) {}

    bool BindActor(uint64_t worldKey, uint64_t sourceInstanceId, SpineInstanceHandle handle) noexcept {
        for (uint32_t i = 0u; i < kMaxActors; ++i) {
            if (!m_actors[i].used) {
                m_actors[i] = ActorEntry{};
                m_actors[i].used = true;
                m_actors[i].worldKey = worldKey;
                m_actors[i].sourceInstanceId = sourceInstanceId;
                m_actors[i].spineHandle = handle;
                return true;
            }
        }
        return false;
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
            return Result<uint32_t>::Failure(Error{ErrorCode::NotFound, StringView("p20_live_spine"),
                                                   StringView("actor not found"), 0u});
        }
        const Result<void> advRes =
            m_bridge->AdvanceInstance(e->spineHandle, request.sampleSeq, static_cast<float>(request.deltaTimeSeconds));
        if (advRes.IsErr()) {
            return Result<uint32_t>::Failure(advRes.GetError());
        }
        ++e->evalCalls;
        const SpineFrameSnapshot* snap = m_bridge->TryGetPublishedSnapshot(e->spineHandle);
        const uint32_t poseSeq = snap != nullptr ? static_cast<uint32_t>(snap->poseVersion) : 0u;
        return Result<uint32_t>::Success(poseSeq);
    }

    Result<uint32_t> ExtractDrawSpans(uint64_t worldKey, uint64_t sourceInstanceId, uint32_t poseSequence,
                                      Span<SpineSlotDrawSpan> outSpans) const noexcept override {
        const ActorEntry* e = FindConst(worldKey, sourceInstanceId);
        if (e == nullptr || m_bridge == nullptr) {
            return Result<uint32_t>::Failure(Error{ErrorCode::NotFound, StringView("p20_live_spine"),
                                                   StringView("actor not found"), 0u});
        }
        const SpineFrameSnapshot* snap = m_bridge->TryGetPublishedSnapshot(e->spineHandle);
        if (snap == nullptr || !snap->valid) {
            return Result<uint32_t>::Failure(Error{ErrorCode::InvalidState, StringView("p20_live_spine"),
                                                   StringView("no published spine snapshot"), 0u});
        }
        // Emit one SpineSlotDrawSpan per distinct color quad in live Spine 4.2 snapshot vertices (4 verts per region).
        uint32_t written = 0u;
        for (size_t s = 0u; s < snap->segments.Size(); ++s) {
            const SpineMeshSegment& seg = snap->segments.Data()[s];
            // A segment may batch multiple 4-vertex region attachments sharing a texture; emit each attachment quad
            // preserving draw order and its live Spine 4.2 vertex color!
            const uint32_t quadCount = seg.vertexCount >= 4u ? (seg.vertexCount / 4u) : (seg.vertexCount > 0u ? 1u : 0u);
            for (uint32_t q = 0u; q < quadCount; ++q) {
                if (written >= outSpans.Size()) {
                    return Result<uint32_t>::Failure(Error{ErrorCode::OutOfCapacity, StringView("p20_live_spine"),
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
                sp.blendMode = (seg.blendMode == SpineBlendMode::Additive) ? render::BlendMode2D::Additive
                                                                           : render::BlendMode2D::PremultipliedAlpha;
                sp.atlasPageTexture = seg.pageTextureHandle;
                outSpans.Data()[written++] = sp;
            }
        }
        return Result<uint32_t>::Success(written);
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
    FixedArray<ActorEntry, kMaxActors> m_actors{};
};

void TestP20LiveOfficialSpine42Integration() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "P20-SPINE42-LIVE";

    HeapAllocator heap{};
    AllocatorContext alloc = MakeAllocatorContext(heap);

    nova::spine::SpinePrivateBridge p03Bridge;
    nova::spine::SpineBridgeConfig p03Cfg{};
    p03Cfg.maxWorkingDomains = 2u;
    CHECK(kUnit, p03Bridge.Initialize(alloc, p03Cfg).IsOk());

    // STRICT HONESTY CHECK: MUST be running against official Esoteric spine-cpp 4.2!
    const nova::spine::SpineAdmissionInfo admission = p03Bridge.AdmissionInfo();
    CHECK(kUnit, admission.officialVendorAdmitted);
    CHECK(kUnit, admission.vendorLockId == StringView("spine-cpp-4.2@0cc0803ea700"));

    P03SpinePrivateAdapter p03Adapter(&p03Bridge, false);
    SpineBridge2D spineBridge;
    CHECK(kUnit, spineBridge.Initialize(alloc, &p03Adapter).IsOk());
    CHECK(kUnit, spineBridge.QueryCapabilities().runtimeMode == SpineRuntimeMode::OfficialSpineCpp42);

    // Load real Spine 4.2.43 JSON+Atlas asset into P16 SpineBridge2D.
    Array<uint8_t> spn1Blob(alloc);
    CHECK(kUnit, BuildLiveSpine42Spn1(alloc, spn1Blob));

    const nova::spine::Spn1DeclaredDependency dep{kPageTexGuid, 2u};
    const rhi::TextureHandle pageTex = rhi::MakeHandle<rhi::TextureTag>(1u, 101u, 1u);
    SpineAssetLoadRequest loadReq{};
    loadReq.assetGuid = kAssetGuid;
    loadReq.assetVersion = 1u;
    loadReq.spn1Bytes = spn1Blob.AsSpan();
    loadReq.hasNbl1Envelope = true;
    loadReq.declaredDependencies = Span<const nova::spine::Spn1DeclaredDependency>(&dep, 1u);
    loadReq.pageTextures = Span<const rhi::TextureHandle>(&pageTex, 1u);
    loadReq.unitsToPixels = 1.0f;
    loadReq.flipYToDown = true;
    CHECK(kUnit, spineBridge.LoadAsset(loadReq).IsOk());

    // Create 2 real Spine 4.2 instances:
    // - worldHero (WorldPresentation, Borrowed by UI portrait mirror)
    // - uiHero (UiUnscaled, Owned by UI window slot)
    SpineInstanceCreateDesc worldDesc{};
    worldDesc.worldKey = kWorldKey;
    worldDesc.assetGuid = kAssetGuid;
    worldDesc.creationOrder = 1u;
    worldDesc.clockDomain = SpineClockDomain::WorldPresentation;
    Result<SpineInstanceHandle> worldInstRes = spineBridge.CreateInstance(worldDesc);
    CHECK(kUnit, worldInstRes.IsOk());
    const SpineInstanceHandle worldInst = worldInstRes.Value();

    SpineInstanceCreateDesc uiDesc = worldDesc;
    uiDesc.creationOrder = 2u;
    uiDesc.clockDomain = SpineClockDomain::UiUnscaled;
    Result<SpineInstanceHandle> uiInstRes = spineBridge.CreateInstance(uiDesc);
    CHECK(kUnit, uiInstRes.IsOk());
    const SpineInstanceHandle uiInst = uiInstRes.Value();

    // Wire P16 -> P20 ISpineSlotSourceAdapter!
    LiveP16SpineSlotAdapter liveAdapter(&spineBridge);
    CHECK(kUnit, liveAdapter.BindActor(kWorldKey, 1001u, worldInst));
    CHECK(kUnit, liveAdapter.BindActor(kWorldKey, 1002u, uiInst));

    static UiPresentationBridge uiBridge;
    uiBridge.Initialize(4200u, 1u);
    uiBridge.RegisterSpineAdapter(&liveAdapter);

    SlotBindingDesc slots[2]{};
    slots[0].viewKey.Assign(StringView("world_spine_mirror"));
    slots[0].sourceWorldKey = kWorldKey;
    slots[0].sourceInstanceId = 1001u;
    slots[0].sourceKind = SlotSourceKind::SpineActor;
    slots[0].renderMode = SlotRenderMode::Isolate;
    slots[0].ownership = SlotOwnership::Borrow;
    slots[0].clockDomain = PresentationClockDomain::WorldScaled;
    slots[0].sourceExtent = Vec2(64.0f, 64.0f);
    slots[0].fitMode = SlotFitMode::Contain;
    slots[0].inputMode = SlotInputMode::Box;
    slots[0].elementPointerEventsAuto = true;
    slots[0].tweenOpacity = 0.5f; // Group opacity 0.5 over two alpha~0.5 overlapping Spine 4.2 slots -> ~0.375!
    slots[0].required = true;

    slots[1].viewKey.Assign(StringView("ui_spine_actor"));
    slots[1].sourceWorldKey = kWorldKey;
    slots[1].sourceInstanceId = 1002u;
    slots[1].sourceKind = SlotSourceKind::SpineActor;
    slots[1].renderMode = SlotRenderMode::Direct;
    slots[1].ownership = SlotOwnership::Own;
    slots[1].clockDomain = PresentationClockDomain::UIUnscaled;
    slots[1].sourceExtent = Vec2(64.0f, 64.0f);
    slots[1].fitMode = SlotFitMode::Cover;
    slots[1].inputMode = SlotInputMode::None;
    slots[1].elementPointerEventsAuto = false;
    slots[1].tweenOpacity = 1.0f;
    slots[1].required = true;

    Result<DocumentTableIdentity> docRes =
        uiBridge.MountDocumentBindingTable(kWorldKey, 1u, 1u, 1u, 1u, Span<const SlotBindingDesc>(slots, 2u));
    CHECK(kUnit, docRes.IsOk());
    const DocumentTableIdentity docId = docRes.Value();

    // Frame 1 (unpaused): Main viewport + Preview camera + UI mirror -> worldHero evaluated strictly ONCE!
    uiBridge.AdvanceClocks(1.0 / 60.0, false);
    uiBridge.AdvanceWorldSourceForViewport(kWorldKey, 1001u); // Main viewport
    uiBridge.AdvanceWorldSourceForViewport(kWorldKey, 1001u); // Preview camera
    CHECK(kUnit, uiBridge.PrepareFrame(1u).IsOk());           // UI mirror + UI owned actor
    CHECK(kUnit, liveAdapter.GetEvalCalls(kWorldKey, 1001u) == 1u);
    CHECK(kUnit, liveAdapter.GetEvalCalls(kWorldKey, 1002u) == 1u);

    // Render live Spine 4.2 Isolate slot at group opacity 0.5 -> exact ~0.375 alpha (NOT ~0.4375)!
    SlotRenderGeometryInput g0{};
    g0.slotIndex = 0u;
    g0.contentOriginPhysical = Vec2(0.0f, 0.0f);
    g0.contentSizePhysical = Vec2(64.0f, 64.0f);
    g0.dpr = 1.0f;
    g0.rmlEffectiveOpacity = 1.0f;
    g0.visible = true;
    CHECK(kUnit, uiBridge.RenderSlotInPlace(docId, g0).IsOk());
    CHECK(kUnit, uiBridge.FinalizeAndPublishFrame(10u).IsOk());

    const ColorPremulF isoPx = uiBridge.LastCompositedSurface().SamplePixel(8u, 8u);
    // 128/255 = 0.50196 => group over = 0.75195 => * 0.5 = 0.37598 (strictly ~0.375, far from naive ~0.439!)
    CHECK(kUnit, ApproxEq(isoPx.r, 0.125f, 0.01f) && ApproxEq(isoPx.b, 0.251f, 0.01f) && ApproxEq(isoPx.a, 0.376f, 0.01f));
    CHECK(kUnit, fabsf(isoPx.a - 0.4375f) > 0.05f);

    // Frame 2 (WORLD PAUSED): worldHero MUST stay frozen (evalCalls==1), uiHero MUST advance (evalCalls==2)!
    uiBridge.AdvanceClocks(1.0 / 60.0, true);
    CHECK(kUnit, uiBridge.PrepareFrame(2u).IsOk());
    CHECK(kUnit, liveAdapter.GetEvalCalls(kWorldKey, 1001u) == 1u);
    CHECK(kUnit, liveAdapter.GetEvalCalls(kWorldKey, 1002u) == 2u);
    CHECK(kUnit, uiBridge.FinalizeAndPublishFrame(11u).IsOk());

    // Frame 3 (zero opacity): suppresses live Spine 4.2 draws cleanly (0 draws, zero glow)!
    CHECK(kUnit, uiBridge.SetSlotTweenOpacity(docId, 0u, 0.0f).IsOk());
    CHECK(kUnit, uiBridge.PrepareFrame(3u).IsOk());
    CHECK(kUnit, uiBridge.RenderSlotInPlace(docId, g0).IsOk());
    CHECK(kUnit, uiBridge.FinalizeAndPublishFrame(12u).IsOk());
    CHECK(kUnit, uiBridge.LastFrameDraws().Size() == 0u);

    // Close window -> Borrowed worldHero MUST remain alive in SpineBridge2D; Owned uiHero MUST be destroyed!
    Result<AsyncSlotTicket> oldTicket = uiBridge.SubmitAsyncTicket(docId, 0u, 1u);
    CHECK(kUnit, oldTicket.IsOk());
    CHECK(kUnit, uiBridge.CloseDocument(docId, 12u).IsOk());
    CHECK(kUnit, liveAdapter.IsSpineInstanceAlive(kWorldKey, 1001u));
    CHECK(kUnit, !liveAdapter.IsSpineInstanceAlive(kWorldKey, 1002u));
    CHECK(kUnit, uiBridge.DeliverAsyncTicketCallback(oldTicket.Value(), 0xBADu).Code() == ErrorCode::StaleLease);

    uiBridge.CollectCompletedGpuFences(12u);
    CHECK(kUnit, uiBridge.Leases().TotalAll() == 0u);

    // Cleanup SpineBridge2D cleanly and verify zero native heap leaks!
    CHECK(kUnit, spineBridge.DestroyInstance(worldInst).IsOk());
    CHECK(kUnit, spineBridge.UnloadAsset(kAssetGuid).IsOk());
    spineBridge.Shutdown();
    p03Bridge.Shutdown();
    spn1Blob.Reset();

    CHECK(kUnit, heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u);

    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS %s mode=OfficialSpineCpp42 lock=%.*s iso_alpha=%.4f world_evals=%u ui_evals=%u leaks=0\n",
               kUnit, static_cast<int>(admission.vendorLockId.Size()), admission.vendorLockId.Data(), isoPx.a,
               liveAdapter.GetEvalCalls(kWorldKey, 1001u), liveAdapter.GetEvalCalls(kWorldKey, 1002u));
    }
}

} // namespace

int main() {
    TestP20LiveOfficialSpine42Integration();
    printf("NOVA_P20_SPINE42_LIVE_TESTS passed_units=%d/1 failures=%d\n", g_passedUnits, g_failures);
    return (g_failures == 0 && g_passedUnits == 1) ? 0 : 1;
}
