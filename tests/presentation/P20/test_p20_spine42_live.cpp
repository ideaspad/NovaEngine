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
int g_totalChecks = 0;
int g_subtestsPassed = 0;

void CheckCond(bool cond, const char* unit, const char* expr, int line) noexcept {
    ++g_totalChecks;
    if (!cond) {
        printf("FAIL [%s] line %d: %s\n", unit, line, expr);
        ++g_failures;
    }
}

#define CHECK(unit, expr) CheckCond((expr), (unit), #expr, __LINE__)

// Unowned defect probe guard (disabled by default):
// CORE-37 requires exceeding per-step event buffer capacity (64) to report overflow / BufferTooSmall
// instead of silently truncating. In unowned engine/extension/spine/private/spine_vendor_42_bridge.cpp:378,
// NovaAnimListener::callback checks `*activeSinkCount < activeSink.Size()` (64) and silently drops
// subsequent events without recording overflow. Enable this macro to reproduce the unowned CORE-37 defect.
#ifndef NOVA_P20_ENABLE_CORE37_LIVE_OVERFLOW_REPRO
#define NOVA_P20_ENABLE_CORE37_LIVE_OVERFLOW_REPRO 0
#endif

// Unowned defect probe guard #2 (disabled by default):
// In unowned engine/extension/spine/private/spine_vendor_42_bridge.cpp:441, SPN1 JSON bytes are
// passed directly to official spine::SkeletonJson::readSkeletonData() without pre-validating JSON
// syntax / required "bones" array. Upstream spine-cpp 4.2 SkeletonJson.cpp:173-174 executes
// `bones = Json::getItem(root, "bones"); skeletonData->_bones.setSize(bones->_size, 0);`, causing
// an immediate null-pointer dereference (0xC0000005) on malformed JSON or JSON missing "bones".
#ifndef NOVA_P20_ENABLE_MALFORMED_JSON_CRASH_REPRO
#define NOVA_P20_ENABLE_MALFORMED_JSON_CRASH_REPRO 0
#endif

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
        ++g_subtestsPassed;
        printf("SUBTEST P20-SPINE42-CORE status=PASS iso_alpha=%.4f world_evals=%u ui_evals=%u leaks=0\n", isoPx.a,
               liveAdapter.GetEvalCalls(kWorldKey, 1001u), liveAdapter.GetEvalCalls(kWorldKey, 1002u));
    }
}

// ============================================================================
// Rich Spine 4.2.43 fixture for live Pose, Skin Composition, Events & SPN1 tests
// ============================================================================

inline constexpr char kRichSpine42Atlas[] =
    "\npage0.png\n"
    "size: 256, 256\n"
    "format: RGBA8888\n"
    "filter: Linear, Linear\n"
    "repeat: none\n"
    "pma: true\n"
    "red_patch\n"
    "  bounds: 0, 0, 64, 64\n"
    "blue_patch\n"
    "  bounds: 64, 0, 64, 64\n"
    "gold_patch\n"
    "  bounds: 128, 0, 32, 32\n";

inline constexpr char kRichSpine42Json[] =
    "{"
    "\"skeleton\":{\"hash\":\"nova_p20_rich42\",\"spine\":\"4.2.43\",\"x\":-32,\"y\":-32,\"width\":64,\"height\":64},"
    "\"bones\":["
      "{\"name\":\"root\"},"
      "{\"name\":\"hand\",\"parent\":\"root\",\"x\":20,\"y\":10}"
    "],"
    "\"slots\":["
      "{\"name\":\"body\",\"bone\":\"root\",\"color\":\"ff0000ff\",\"attachment\":\"body_att\"},"
      "{\"name\":\"wing\",\"bone\":\"root\",\"color\":\"0000ffff\",\"attachment\":\"armor_att\"},"
      "{\"name\":\"hand\",\"bone\":\"hand\",\"color\":\"ffff00ff\",\"attachment\":\"hand_att\"}"
    "],"
    "\"skins\":["
      "{\"name\":\"default\",\"attachments\":{"
        "\"body\":{\"body_att\":{\"type\":\"region\",\"path\":\"red_patch\",\"width\":64,\"height\":64}}"
      "}},"
      "{\"name\":\"base\",\"attachments\":{"
        "\"body\":{\"body_att\":{\"type\":\"region\",\"path\":\"red_patch\",\"width\":64,\"height\":64}}"
      "}},"
      "{\"name\":\"armor.red\",\"attachments\":{"
        "\"wing\":{\"armor_att\":{\"type\":\"region\",\"path\":\"blue_patch\",\"width\":64,\"height\":64}}"
      "}},"
      "{\"name\":\"weapon.iron\",\"attachments\":{"
        "\"hand\":{\"hand_att\":{\"type\":\"region\",\"path\":\"gold_patch\",\"width\":32,\"height\":32}}"
      "}}"
    "],"
    "\"events\":{"
      "\"footstep\":{\"int\":1,\"float\":0.5,\"string\":\"default_step\"},"
      "\"hit\":{\"int\":10,\"float\":1.0,\"string\":\"impact\"}"
    "},"
    "\"animations\":{"
      "\"idle\":{"
        "\"bones\":{"
          "\"root\":{\"translate\":[{\"time\":0,\"x\":0,\"y\":0},{\"time\":1.0,\"x\":100,\"y\":0}]},"
          "\"hand\":{\"rotate\":[{\"time\":0,\"value\":0},{\"time\":1.0,\"value\":90}]}"
        "}"
      "},"
      "\"attack\":{"
        "\"bones\":{"
          "\"root\":{\"translate\":[{\"time\":0,\"x\":0,\"y\":0},{\"time\":0.8,\"x\":20,\"y\":0}]}"
        "},"
        "\"events\":["
          "{\"time\":0.2,\"name\":\"footstep\",\"int\":7,\"float\":1.5,\"string\":\"left\"},"
          "{\"time\":0.5,\"name\":\"hit\",\"int\":42,\"float\":0.25,\"string\":\"crit\"}"
        "]"
      "}"
    "}"
    "}";

[[nodiscard]] bool BuildCustomSpine42Spn1(Span<const uint8_t> skelBytes, Span<const uint8_t> atlasBytes,
                                          uint64_t pageGuid, uint16_t exportMajor, uint16_t exportMinor,
                                          uint32_t requiredCaps, bool prependNbl1, Array<uint8_t>& outBlob,
                                          uint32_t maxEventsPerLoop = 64u) noexcept {
    nova::spine::Spn1PageEntry page0{};
    page0.textureGuid = pageGuid;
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
    spec.exportMajor = exportMajor;
    spec.exportMinor = exportMinor;
    spec.exportPatch = 43u;
    spec.requiredCapabilities = requiredCaps;
    spec.skeletonBytes = skelBytes;
    spec.atlasBytes = atlasBytes;
    spec.pages = Span<const nova::spine::Spn1PageEntry>(&page0, 1u);
    spec.capacity.boneCount = 4u;
    spec.capacity.slotCount = 8u;
    spec.capacity.maxAttachmentVertices = 64u;
    spec.capacity.maxAttachmentIndices = 192u;
    spec.capacity.maxClipContourVertices = 8u;
    spec.capacity.maxPoseVertices = 512u;
    spec.capacity.maxPoseIndices = 1024u;
    spec.capacity.maxEventsPerLoop = maxEventsPerLoop;
    spec.prependNbl1Envelope = prependNbl1;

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

void TestLiveSpine42PoseAnimationAndDeterminism() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "P20-SPINE42-POSE";

    HeapAllocator heap{};
    AllocatorContext alloc = MakeAllocatorContext(heap);

    nova::spine::SpinePrivateBridge p03Bridge;
    nova::spine::SpineBridgeConfig p03Cfg{};
    p03Cfg.maxWorkingDomains = 2u;
    CHECK(kUnit, p03Bridge.Initialize(alloc, p03Cfg).IsOk());
    P03SpinePrivateAdapter p03Adapter(&p03Bridge, false);

    SpineBridge2D bridge;
    CHECK(kUnit, bridge.Initialize(alloc, &p03Adapter).IsOk());
    CHECK(kUnit, bridge.QueryCapabilities().runtimeMode == SpineRuntimeMode::OfficialSpineCpp42);

    Array<uint8_t> spn1Blob(alloc);
    CHECK(kUnit, BuildCustomSpine42Spn1(
                     Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRichSpine42Json), sizeof(kRichSpine42Json) - 1u),
                     Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRichSpine42Atlas), sizeof(kRichSpine42Atlas) - 1u),
                     kPageTexGuid, 4u, 2u, 0u, true, spn1Blob));

    const nova::spine::Spn1DeclaredDependency dep{kPageTexGuid, 2u};
    const rhi::TextureHandle pageTex = rhi::MakeHandle<rhi::TextureTag>(1u, 201u, 1u);
    SpineAssetLoadRequest loadReq{};
    loadReq.assetGuid = kAssetGuid + 10u;
    loadReq.assetVersion = 1u;
    loadReq.spn1Bytes = spn1Blob.AsSpan();
    loadReq.hasNbl1Envelope = true;
    loadReq.declaredDependencies = Span<const nova::spine::Spn1DeclaredDependency>(&dep, 1u);
    loadReq.pageTextures = Span<const rhi::TextureHandle>(&pageTex, 1u);
    loadReq.unitsToPixels = 1.0f;
    loadReq.flipYToDown = true;
    CHECK(kUnit, bridge.LoadAsset(loadReq).IsOk());

    // Create two identical live Spine 4.2 instances to verify bit-exact pose determinism.
    SpineInstanceCreateDesc descA{};
    descA.worldKey = kWorldKey;
    descA.assetGuid = loadReq.assetGuid;
    descA.creationOrder = 1u;
    descA.clockDomain = SpineClockDomain::WorldPresentation;
    const Result<SpineInstanceHandle> instARes = bridge.CreateInstance(descA);
    CHECK(kUnit, instARes.IsOk());
    const SpineInstanceHandle instA = instARes.Value();

    SpineInstanceCreateDesc descB = descA;
    descB.creationOrder = 2u;
    const Result<SpineInstanceHandle> instBRes = bridge.CreateInstance(descB);
    CHECK(kUnit, instBRes.IsOk());
    const SpineInstanceHandle instB = instBRes.Value();

    // Mix rule table validation: fail-closed on NaN / negative, accept valid rules.
    CHECK(kUnit, bridge.SetDefaultMixDuration(instA, -0.1f).IsErr());
    CHECK(kUnit, bridge.SetDefaultMixDuration(instA, static_cast<float>(NAN)).IsErr());
    CHECK(kUnit, bridge.SetDefaultMixDuration(instA, 0.12f).IsOk());
    CHECK(kUnit, bridge.SetMixDuration(instA, StringView("attack"), StringView("idle"), 0.25f).IsOk());
    const Result<float> qMix = bridge.QueryMixDuration(instA, StringView("attack"), StringView("idle"));
    CHECK(kUnit, qMix.IsOk() && ApproxEq(qMix.Value(), 0.25f, 1e-4f));

    // Play named "idle" animation on both instances (translates root X: 0 -> 100 over 1.0s).
    CHECK(kUnit, bridge.SetAnimationByName(instA, 0u, StringView("idle"), true).IsOk());
    CHECK(kUnit, bridge.SetAnimationByName(instB, 0u, StringView("idle"), true).IsOk());
    CHECK(kUnit, bridge.SetAnimationByName(instA, 0u, StringView("missing_anim"), true).Code() == ErrorCode::NotFound);

    // Advance to t = 0.5s -> root bone moves to X ~= 50, hand bone moves to X ~= 70!
    CHECK(kUnit, bridge.AdvanceInstance(instA, 1u, 0.5f).IsOk());
    CHECK(kUnit, bridge.AdvanceInstance(instB, 1u, 0.5f).IsOk());

    SpineBoneSocketTransform rootSockA{};
    SpineBoneSocketTransform handSockA{};
    SpineBoneSocketTransform rootSockB{};
    CHECK(kUnit, bridge.QueryBoneSocketTransform(instA, StringView("root"), rootSockA).IsOk());
    CHECK(kUnit, bridge.QueryBoneSocketTransform(instA, StringView("hand"), handSockA).IsOk());
    CHECK(kUnit, bridge.QueryBoneSocketTransform(instB, StringView("root"), rootSockB).IsOk());
    CHECK(kUnit, bridge.QueryBoneSocketTransform(instA, StringView("no_such_bone"), rootSockB).Code() ==
                     ErrorCode::NotFound);

    CHECK(kUnit, rootSockA.active && ApproxEq(rootSockA.x, 50.0f, 0.5f) && ApproxEq(rootSockA.y, 0.0f, 0.5f));
    CHECK(kUnit, handSockA.active && ApproxEq(handSockA.x, 70.0f, 0.5f));
    CHECK(kUnit, rootSockA.x == rootSockB.x && rootSockA.y == rootSockB.y &&
                     rootSockA.rotationRad == rootSockB.rotationRad);

    // Compare published snapshots bit-for-bit across instA and instB.
    const SpineFrameSnapshot* snapA = bridge.TryGetPublishedSnapshot(instA);
    const SpineFrameSnapshot* snapB = bridge.TryGetPublishedSnapshot(instB);
    CHECK(kUnit, snapA != nullptr && snapB != nullptr && snapA->valid && snapB->valid);
    if (snapA != nullptr && snapB != nullptr) {
        CHECK(kUnit, snapA->vertices.Size() == snapB->vertices.Size() && snapA->vertices.Size() >= 4u);
        for (size_t v = 0u; v < snapA->vertices.Size() && v < snapB->vertices.Size(); ++v) {
            CHECK(kUnit, snapA->vertices[v].x == snapB->vertices[v].x &&
                             snapA->vertices[v].y == snapB->vertices[v].y &&
                             snapA->vertices[v].colorRGBA == snapB->vertices[v].colorRGBA);
        }
    }

    // Zero-step redraw (same advanceSeq) MUST NOT re-evaluate or mutate bone socket transform!
    const uint64_t evalsBeforeRedraw = bridge.QueryDiagnostics().totalPoseEvaluations;
    CHECK(kUnit, bridge.AdvanceInstance(instA, 1u, 0.5f).IsOk());
    CHECK(kUnit, bridge.QueryDiagnostics().totalPoseEvaluations == evalsBeforeRedraw);
    SpineBoneSocketTransform rootAfterRedraw{};
    CHECK(kUnit, bridge.QueryBoneSocketTransform(instA, StringView("root"), rootAfterRedraw).IsOk());
    CHECK(kUnit, rootAfterRedraw.x == rootSockA.x && rootAfterRedraw.y == rootSockA.y);

    // Multi-viewport pure read-only extraction (2 cameras) must NOT trigger pose re-evaluation.
    SpineViewportDrawList dl1(alloc);
    SpineViewportDrawList dl2(alloc);
    SpineViewportExtractParams vp1{};
    vp1.viewportId = 1u;
    vp1.hostToTarget = Transform2D::Translation(Vec2(10.0f, 20.0f));
    SpineViewportExtractParams vp2{};
    vp2.viewportId = 2u;
    vp2.hostToTarget = Transform2D::Translation(Vec2(-30.0f, 5.0f));
    CHECK(kUnit, bridge.ExtractForViewport(instA, vp1, dl1).IsOk());
    CHECK(kUnit, bridge.ExtractForViewport(instA, vp2, dl2).IsOk());
    CHECK(kUnit, bridge.QueryDiagnostics().totalPoseEvaluations == evalsBeforeRedraw);
    CHECK(kUnit, dl1.vertices.Size() == dl2.vertices.Size() && dl1.vertices.Size() >= 4u);
    CHECK(kUnit, ApproxEq(dl1.vertices[0u].x - dl2.vertices[0u].x, 40.0f, 0.1f));

    dl1.Clear();
    dl2.Clear();
    CHECK(kUnit, bridge.DestroyInstance(instA).IsOk());
    CHECK(kUnit, bridge.DestroyInstance(instB).IsOk());
    CHECK(kUnit, bridge.UnloadAsset(loadReq.assetGuid).IsOk());
    bridge.Shutdown();
    p03Bridge.Shutdown();
    spn1Blob.Reset();
    dl1 = SpineViewportDrawList{};
    dl2 = SpineViewportDrawList{};

    CHECK(kUnit, heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u);
    if (g_failures == failBefore) {
        ++g_subtestsPassed;
        printf("SUBTEST %s status=PASS root_x=%.2f hand_x=%.2f leaks=0\n", kUnit, rootSockA.x, handSockA.x);
    }
}

void TestLiveSpine42SkinCompositionAndOverrides() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "P20-SPINE42-SKIN";

    HeapAllocator heap{};
    AllocatorContext alloc = MakeAllocatorContext(heap);

    nova::spine::SpinePrivateBridge p03Bridge;
    CHECK(kUnit, p03Bridge.Initialize(alloc, nova::spine::SpineBridgeConfig{}).IsOk());
    P03SpinePrivateAdapter p03Adapter(&p03Bridge, false);
    SpineBridge2D bridge;
    CHECK(kUnit, bridge.Initialize(alloc, &p03Adapter).IsOk());

    Array<uint8_t> spn1Blob(alloc);
    CHECK(kUnit, BuildCustomSpine42Spn1(
                     Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRichSpine42Json), sizeof(kRichSpine42Json) - 1u),
                     Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRichSpine42Atlas), sizeof(kRichSpine42Atlas) - 1u),
                     kPageTexGuid, 4u, 2u, 0u, true, spn1Blob));

    const nova::spine::Spn1DeclaredDependency dep{kPageTexGuid, 2u};
    const rhi::TextureHandle pageTex = rhi::MakeHandle<rhi::TextureTag>(1u, 202u, 1u);
    SpineAssetLoadRequest loadReq{};
    loadReq.assetGuid = kAssetGuid + 20u;
    loadReq.assetVersion = 1u;
    loadReq.spn1Bytes = spn1Blob.AsSpan();
    loadReq.hasNbl1Envelope = true;
    loadReq.declaredDependencies = Span<const nova::spine::Spn1DeclaredDependency>(&dep, 1u);
    loadReq.pageTextures = Span<const rhi::TextureHandle>(&pageTex, 1u);
    CHECK(kUnit, bridge.LoadAsset(loadReq).IsOk());

    SpineInstanceCreateDesc instDesc{};
    instDesc.worldKey = kWorldKey;
    instDesc.assetGuid = loadReq.assetGuid;
    instDesc.creationOrder = 1u;
    const Result<SpineInstanceHandle> instRes = bridge.CreateInstance(instDesc);
    CHECK(kUnit, instRes.IsOk());
    const SpineInstanceHandle inst = instRes.Value();

    // Default skin only has "body" attachment -> 4 vertices (1 quad).
    CHECK(kUnit, bridge.AdvanceInstance(inst, 1u, 0.0f).IsOk());
    const SpineFrameSnapshot* snapDefault = bridge.TryGetPublishedSnapshot(inst);
    CHECK(kUnit, snapDefault != nullptr && snapDefault->vertices.Size() == 4u);

    // Apply composite skin ["base", "armor.red"] -> adds "wing" (blue_patch) -> 8 vertices (2 quads)!
    SpineCompositeSkinSpec comp2{};
    CHECK(kUnit, comp2.AddLayer(StringView("base")).IsOk());
    CHECK(kUnit, comp2.AddLayer(StringView("armor.red")).IsOk());
    CHECK(kUnit, bridge.ApplyCompositeSkin(inst, comp2).IsOk());
    const Result<uint32_t> skinVer1 = bridge.QuerySkinVersion(inst);
    CHECK(kUnit, skinVer1.IsOk() && skinVer1.Value() == 1u);
    CHECK(kUnit, bridge.AdvanceInstance(inst, 2u, 0.016f).IsOk());
    const SpineFrameSnapshot* snap2 = bridge.TryGetPublishedSnapshot(inst);
    CHECK(kUnit, snap2 != nullptr && snap2->vertices.Size() == 8u);

    // Apply composite skin ["base", "armor.red", "weapon.iron"] -> adds "hand" (gold_patch) -> 12 vertices (3 quads)!
    SpineCompositeSkinSpec comp3 = comp2;
    CHECK(kUnit, comp3.AddLayer(StringView("weapon.iron")).IsOk());
    CHECK(kUnit, bridge.ApplyCompositeSkin(inst, comp3).IsOk());
    CHECK(kUnit, bridge.QuerySkinVersion(inst).Value() == 2u);
    CHECK(kUnit, bridge.AdvanceInstance(inst, 3u, 0.016f).IsOk());
    const SpineFrameSnapshot* snap3 = bridge.TryGetPublishedSnapshot(inst);
    CHECK(kUnit, snap3 != nullptr && snap3->vertices.Size() == 12u);

    // Transactional rollback on invalid composite skin: missing layer fails with NotFound & preserves active skin!
    SpineCompositeSkinSpec badSpec{};
    CHECK(kUnit, badSpec.AddLayer(StringView("base")).IsOk());
    CHECK(kUnit, badSpec.AddLayer(StringView("nonexistent_skin")).IsOk());
    CHECK(kUnit, bridge.ApplyCompositeSkin(inst, badSpec).Code() == ErrorCode::NotFound);
    CHECK(kUnit, bridge.QuerySkinVersion(inst).Value() == 2u);
    const Result<SpineCompositeSkinSpec> activeSkin = bridge.QueryActiveCompositeSkin(inst);
    CHECK(kUnit, activeSkin.IsOk() && activeSkin.Value().LayerCount() == 3u);
    CHECK(kUnit, bridge.AdvanceInstance(inst, 4u, 0.016f).IsOk());
    CHECK(kUnit, bridge.TryGetPublishedSnapshot(inst)->vertices.Size() == 12u);

    // Explicit attachment clear on "hand" (slotKey 30) removes its 4 vertices -> 8 vertices;
    // ClearSlotAttachmentOverride restores setup pose -> 12 vertices!
    CHECK(kUnit, bridge.SetSlotAttachmentOverride(inst, 30u, kExplicitClearAttachmentKey, true).IsOk());
    CHECK(kUnit, bridge.AdvanceInstance(inst, 5u, 0.016f).IsOk());
    CHECK(kUnit, bridge.TryGetPublishedSnapshot(inst)->vertices.Size() == 8u);

    CHECK(kUnit, bridge.ClearSlotAttachmentOverride(inst, 30u).IsOk());
    CHECK(kUnit, bridge.AdvanceInstance(inst, 6u, 0.016f).IsOk());
    CHECK(kUnit, bridge.TryGetPublishedSnapshot(inst)->vertices.Size() == 12u);

    // Slot visibility toggle on "wing" (slotKey 50) hides its 4 vertices -> 8 vertices; restoring -> 12!
    CHECK(kUnit, bridge.SetSlotVisible(inst, 50u, false).IsOk());
    CHECK(kUnit, bridge.AdvanceInstance(inst, 7u, 0.016f).IsOk());
    CHECK(kUnit, bridge.TryGetPublishedSnapshot(inst)->vertices.Size() == 8u);
    CHECK(kUnit, bridge.SetSlotVisible(inst, 50u, true).IsOk());
    CHECK(kUnit, bridge.AdvanceInstance(inst, 8u, 0.016f).IsOk());
    CHECK(kUnit, bridge.TryGetPublishedSnapshot(inst)->vertices.Size() == 12u);

    CHECK(kUnit, bridge.DestroyInstance(inst).IsOk());
    CHECK(kUnit, bridge.UnloadAsset(loadReq.assetGuid).IsOk());
    bridge.Shutdown();
    p03Bridge.Shutdown();
    spn1Blob.Reset();

    CHECK(kUnit, heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u);
    if (g_failures == failBefore) {
        ++g_subtestsPassed;
        printf("SUBTEST %s status=PASS skin_verts=4->8->12 rollback=ok leaks=0\n", kUnit);
    }
}

struct EventCaptureState {
    uint32_t totalCallbacks = 0u;
    uint32_t userEvents = 0u;
    uint32_t completeEvents = 0u;
    uint32_t lastSourceOrder = 0u;
    bool monotonicOrder = true;
    bool sawFootstep = false;
    bool sawHit = false;
};

void CaptureSpineEvent(const SpineEventRecord& ev, void* userData) noexcept {
    auto* st = static_cast<EventCaptureState*>(userData);
    ++st->totalCallbacks;
    if (ev.sourceOrder <= st->lastSourceOrder && st->totalCallbacks > 1u) {
        st->monotonicOrder = false;
    }
    st->lastSourceOrder = ev.sourceOrder;
    if (ev.kind == SpineEventKind::Complete) {
        ++st->completeEvents;
    } else if (ev.kind == SpineEventKind::UserEvent) {
        ++st->userEvents;
        if (ev.eventName.Equals(StringView("footstep")) && ev.intValue == 7 && ApproxEq(ev.floatValue, 1.5f, 1e-3f) &&
            ev.stringValue.Equals(StringView("left"))) {
            st->sawFootstep = true;
        }
        if (ev.eventName.Equals(StringView("hit")) && ev.intValue == 42 && ApproxEq(ev.floatValue, 0.25f, 1e-3f) &&
            ev.stringValue.Equals(StringView("crit"))) {
            st->sawHit = true;
        }
    }
}

void TestLiveSpine42EventsAndCore37Contract() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "P20-SPINE42-EVENTS";

    // 1. CORE-37 capacity contract checks (compile-time & runtime helpers).
    {
        const nova::spine::SpineEventCapacityCheck exactCap =
            nova::spine::EvaluateSpineEventCapacity(64u, nova::spine::kSpineDefaultMaxEventsPerStep);
        CHECK(kUnit, !exactCap.overflowed && exactCap.acceptedCount == 64u && exactCap.overflowCount == 0u);

        const nova::spine::SpineEventCapacityCheck overCap =
            nova::spine::EvaluateSpineEventCapacity(68u, nova::spine::kSpineDefaultMaxEventsPerStep);
        CHECK(kUnit, overCap.overflowed && overCap.acceptedCount == 64u && overCap.overflowCount == 4u);

        nova::spine::Spn1CapacityTable spnCap{};
        spnCap.maxEventsPerLoop = 70u;
        const nova::spine::SpineEventCapacityCheck spnCheck =
            nova::spine::EvaluateSpn1EventCapacity(spnCap, nova::spine::kSpineDefaultMaxEventsPerStep);
        CHECK(kUnit, spnCheck.overflowed && spnCheck.overflowCount == 6u);
    }

    HeapAllocator heap{};
    AllocatorContext alloc = MakeAllocatorContext(heap);

    nova::spine::SpinePrivateBridge p03Bridge;
    CHECK(kUnit, p03Bridge.Initialize(alloc, nova::spine::SpineBridgeConfig{}).IsOk());
    P03SpinePrivateAdapter p03Adapter(&p03Bridge, false);
    SpineBridge2D bridge;
    CHECK(kUnit, bridge.Initialize(alloc, &p03Adapter).IsOk());

    Array<uint8_t> spn1Blob(alloc);
    CHECK(kUnit, BuildCustomSpine42Spn1(
                     Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRichSpine42Json), sizeof(kRichSpine42Json) - 1u),
                     Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRichSpine42Atlas), sizeof(kRichSpine42Atlas) - 1u),
                     kPageTexGuid, 4u, 2u, 0u, true, spn1Blob));

    const nova::spine::Spn1DeclaredDependency dep{kPageTexGuid, 2u};
    const rhi::TextureHandle pageTex = rhi::MakeHandle<rhi::TextureTag>(1u, 203u, 1u);
    SpineAssetLoadRequest loadReq{};
    loadReq.assetGuid = kAssetGuid + 30u;
    loadReq.assetVersion = 1u;
    loadReq.spn1Bytes = spn1Blob.AsSpan();
    loadReq.hasNbl1Envelope = true;
    loadReq.declaredDependencies = Span<const nova::spine::Spn1DeclaredDependency>(&dep, 1u);
    loadReq.pageTextures = Span<const rhi::TextureHandle>(&pageTex, 1u);
    CHECK(kUnit, bridge.LoadAsset(loadReq).IsOk());

    SpineInstanceCreateDesc instDesc{};
    instDesc.worldKey = kWorldKey;
    instDesc.assetGuid = loadReq.assetGuid;
    instDesc.creationOrder = 1u;
    const Result<SpineInstanceHandle> instRes = bridge.CreateInstance(instDesc);
    CHECK(kUnit, instRes.IsOk());
    const SpineInstanceHandle inst = instRes.Value();

    // Play looping "attack" (0.8s duration, footstep @ 0.2s, hit @ 0.5s).
    CHECK(kUnit, bridge.SetAnimationByName(inst, 0u, StringView("attack"), true).IsOk());
    CHECK(kUnit, bridge.AdvanceInstance(inst, 1u, 0.6f).IsOk());

    // Drain named per-step animation event queue and verify exact payload fields!
    FixedArray<SpineAnimationEvent, 16> drained{};
    const uint32_t drainedCount = bridge.DrainAnimationEvents(inst, Span<SpineAnimationEvent>(drained.Data(), 16u));
    CHECK(kUnit, drainedCount == 2u);
    if (drainedCount >= 2u) {
        CHECK(kUnit, drained[0u].name.Equals(StringView("footstep")) && drained[0u].intValue == 7 &&
                         ApproxEq(drained[0u].floatValue, 1.5f, 1e-3f) &&
                         drained[0u].stringValue.Equals(StringView("left")));
        CHECK(kUnit, drained[1u].name.Equals(StringView("hit")) && drained[1u].intValue == 42 &&
                         ApproxEq(drained[1u].floatValue, 0.25f, 1e-3f) &&
                         drained[1u].stringValue.Equals(StringView("crit")));
    }

    EventCaptureState cap{};
    const Result<uint32_t> disp1 = bridge.DispatchPendingEvents(inst, &CaptureSpineEvent, &cap);
    CHECK(kUnit, disp1.IsOk() && disp1.Value() >= 2u);
    CHECK(kUnit, cap.sawFootstep && cap.sawHit && cap.userEvents == 2u && cap.monotonicOrder);

    // Zero-step redraw (same advanceSeq) MUST NOT re-emit or duplicate events!
    CHECK(kUnit, bridge.AdvanceInstance(inst, 1u, 0.6f).IsOk());
    CHECK(kUnit, bridge.DrainAnimationEvents(inst, Span<SpineAnimationEvent>(drained.Data(), 16u)) == 0u);
    const Result<uint32_t> dispRedraw = bridge.DispatchPendingEvents(inst, &CaptureSpineEvent, &cap);
    CHECK(kUnit, dispRedraw.IsOk() && dispRedraw.Value() == 0u);

    // Multi-loop substepping (dt = 2.0s across 0.8s loop): fires >= 2 Complete events + repeated user events!
    EventCaptureState multiCap{};
    CHECK(kUnit, bridge.AdvanceInstance(inst, 2u, 2.0f).IsOk());
    const Result<uint32_t> dispMulti = bridge.DispatchPendingEvents(inst, &CaptureSpineEvent, &multiCap);
    CHECK(kUnit, dispMulti.IsOk() && multiCap.completeEvents >= 2u && multiCap.userEvents >= 4u &&
                     multiCap.monotonicOrder);

#if NOVA_P20_ENABLE_CORE37_LIVE_OVERFLOW_REPRO
    // Unowned CORE-37 defect repro: >64 user events in a single step should report BufferTooSmall/overflow,
    // not silently truncate at kMaxStagedEventsPerStep=64 in spine_vendor_42_bridge.cpp:378.
    {
        EventCaptureState ovCap{};
        CHECK(kUnit, bridge.AdvanceInstance(inst, 3u, 30.0f).Code() == ErrorCode::BufferTooSmall);
        (void)ovCap;
    }
#endif

    CHECK(kUnit, bridge.DestroyInstance(inst).IsOk());
    CHECK(kUnit, bridge.UnloadAsset(loadReq.assetGuid).IsOk());
    bridge.Shutdown();
    p03Bridge.Shutdown();
    spn1Blob.Reset();

    CHECK(kUnit, heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u);
    if (g_failures == failBefore) {
        ++g_subtestsPassed;
        printf("SUBTEST %s status=PASS user_events=%u multi_completes=%u leaks=0\n", kUnit, cap.userEvents,
               multiCap.completeEvents);
    }
}

void TestLiveSpine42Spn1ValidationAndRejections() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "P20-SPINE42-SPN1";

    HeapAllocator heap{};
    AllocatorContext alloc = MakeAllocatorContext(heap);

    nova::spine::SpinePrivateBridge p03Bridge;
    CHECK(kUnit, p03Bridge.Initialize(alloc, nova::spine::SpineBridgeConfig{}).IsOk());
    P03SpinePrivateAdapter p03Adapter(&p03Bridge, false);
    SpineBridge2D bridge;
    CHECK(kUnit, bridge.Initialize(alloc, &p03Adapter).IsOk());

    Array<uint8_t> validBlob(alloc);
    CHECK(kUnit, BuildCustomSpine42Spn1(
                     Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRichSpine42Json), sizeof(kRichSpine42Json) - 1u),
                     Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRichSpine42Atlas), sizeof(kRichSpine42Atlas) - 1u),
                     kPageTexGuid, 4u, 2u, 0u, true, validBlob));

    const nova::spine::Spn1DeclaredDependency validDep{kPageTexGuid, 2u};
    const rhi::TextureHandle pageTex = rhi::MakeHandle<rhi::TextureTag>(1u, 204u, 1u);

    auto makeReq = [&](uint64_t guid, Span<const uint8_t> bytes,
                       Span<const nova::spine::Spn1DeclaredDependency> deps) noexcept {
        SpineAssetLoadRequest r{};
        r.assetGuid = guid;
        r.assetVersion = 1u;
        r.spn1Bytes = bytes;
        r.hasNbl1Envelope = true;
        r.declaredDependencies = deps;
        r.pageTextures = Span<const rhi::TextureHandle>(&pageTex, 1u);
        return r;
    };

    // 1. Bad NBL1 envelope magic -> InvalidEncoding.
    {
        Array<uint8_t> badNbl(alloc);
        CHECK(kUnit, badNbl.Reserve(validBlob.Size()));
        for (size_t i = 0u; i < validBlob.Size(); ++i) {
            (void)badNbl.TryPushBack(validBlob[i]);
        }
        badNbl[0u] = 'X';
        CHECK(kUnit, bridge.LoadAsset(makeReq(1001u, badNbl.AsSpan(),
                                              Span<const nova::spine::Spn1DeclaredDependency>(&validDep, 1u)))
                         .Code() == ErrorCode::InvalidEncoding);
    }

    // 2. Truncated SPN1 header (< 64B after NBL1) -> InvalidEncoding.
    {
        const uint8_t trunc[20] = {'N', 'B', 'L', '1', 'S', 'P', 'N', '1', 1, 0, 1, 0, 16, 0, 0, 0, 0, 0, 0, 0};
        CHECK(kUnit, bridge.LoadAsset(makeReq(1002u, Span<const uint8_t>(trunc, sizeof(trunc)),
                                              Span<const nova::spine::Spn1DeclaredDependency>(&validDep, 1u)))
                         .Code() == ErrorCode::InvalidEncoding);
    }

    // 3. SPN1 header export version mismatch (4.1 != locked 4.2) -> VersionMismatch.
    {
        Array<uint8_t> v41Blob(alloc);
        CHECK(kUnit, BuildCustomSpine42Spn1(
                         Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRichSpine42Json),
                                             sizeof(kRichSpine42Json) - 1u),
                         Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRichSpine42Atlas),
                                             sizeof(kRichSpine42Atlas) - 1u),
                         kPageTexGuid, 4u, 1u, 0u, true, v41Blob));
        CHECK(kUnit, bridge.LoadAsset(makeReq(1003u, v41Blob.AsSpan(),
                                              Span<const nova::spine::Spn1DeclaredDependency>(&validDep, 1u)))
                         .Code() == ErrorCode::VersionMismatch);
    }

    // 4. Valid 4.2 SPN1 header wrapping a 4.1 JSON skeleton -> rejected by official spine-cpp 4.2 version gate!
    {
        static constexpr char kWrongJson41[] =
            "{\"skeleton\":{\"hash\":\"old\",\"spine\":\"4.1.24\"},\"bones\":[{\"name\":\"root\"}],"
            "\"slots\":[],\"skins\":[],\"animations\":{}}";
        Array<uint8_t> spoofVerBlob(alloc);
        CHECK(kUnit, BuildCustomSpine42Spn1(
                         Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kWrongJson41), sizeof(kWrongJson41) - 1u),
                         Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRichSpine42Atlas),
                                             sizeof(kRichSpine42Atlas) - 1u),
                         kPageTexGuid, 4u, 2u, 0u, true, spoofVerBlob));
        const Result<void> spoofRes = bridge.LoadAsset(
            makeReq(1004u, spoofVerBlob.AsSpan(), Span<const nova::spine::Spn1DeclaredDependency>(&validDep, 1u)));
        CHECK(kUnit, spoofRes.IsErr() && (spoofRes.Code() == ErrorCode::VersionMismatch ||
                                          spoofRes.Code() == ErrorCode::InvalidEncoding));
    }

    // 5. Unknown requiredCapabilities bit -> IncompatibleContent.
    {
        Array<uint8_t> badCapBlob(alloc);
        CHECK(kUnit, BuildCustomSpine42Spn1(
                         Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRichSpine42Json),
                                             sizeof(kRichSpine42Json) - 1u),
                         Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRichSpine42Atlas),
                                             sizeof(kRichSpine42Atlas) - 1u),
                         kPageTexGuid, 4u, 2u, (1u << 10u), true, badCapBlob));
        CHECK(kUnit, bridge.LoadAsset(makeReq(1005u, badCapBlob.AsSpan(),
                                              Span<const nova::spine::Spn1DeclaredDependency>(&validDep, 1u)))
                         .Code() == ErrorCode::IncompatibleContent);
    }

    // 6. Non-zero reserved byte in SPN1 header (byte 4 + 7 = 11) -> InvalidEncoding.
    {
        Array<uint8_t> badRes(alloc);
        CHECK(kUnit, badRes.Reserve(validBlob.Size()));
        for (size_t i = 0u; i < validBlob.Size(); ++i) {
            (void)badRes.TryPushBack(validBlob[i]);
        }
        badRes[4u + 7u] = 0x5Au;
        CHECK(kUnit, bridge.LoadAsset(makeReq(1006u, badRes.AsSpan(),
                                              Span<const nova::spine::Spn1DeclaredDependency>(&validDep, 1u)))
                         .Code() == ErrorCode::InvalidEncoding);
    }

    // 7. Texture dependency mismatches: missing, extra unused, non-texture kind, duplicate GUID.
    {
        CHECK(kUnit, bridge.LoadAsset(makeReq(1007u, validBlob.AsSpan(), Span<const nova::spine::Spn1DeclaredDependency>{}))
                         .Code() == ErrorCode::MissingDependency);

        const nova::spine::Spn1DeclaredDependency extraDeps[2] = {{kPageTexGuid, 2u}, {kPageTexGuid + 99u, 2u}};
        CHECK(kUnit, bridge.LoadAsset(makeReq(1008u, validBlob.AsSpan(),
                                              Span<const nova::spine::Spn1DeclaredDependency>(extraDeps, 2u)))
                         .Code() == ErrorCode::IncompatibleContent);

        const nova::spine::Spn1DeclaredDependency nonTexDep{kPageTexGuid, 8u};
        CHECK(kUnit, bridge.LoadAsset(makeReq(1009u, validBlob.AsSpan(),
                                              Span<const nova::spine::Spn1DeclaredDependency>(&nonTexDep, 1u)))
                         .Code() == ErrorCode::IncompatibleContent);

        const nova::spine::Spn1DeclaredDependency dupDeps[2] = {{kPageTexGuid, 2u}, {kPageTexGuid, 2u}};
        CHECK(kUnit, bridge.LoadAsset(makeReq(1010u, validBlob.AsSpan(),
                                              Span<const nova::spine::Spn1DeclaredDependency>(dupDeps, 2u)))
                         .Code() == ErrorCode::DuplicateKey);
    }

    // 8. Semantically invalid Spine 4.2 JSON (slot referencing missing bone) & atlas page mismatch
    // rejected cleanly by official spine-cpp SkeletonJson / Atlas with 0 leaks.
    // (Malformed/missing-bones JSON null-deref in unowned spine_vendor_42_bridge.cpp guarded below.)
    {
        static constexpr char kInvalidSlotBoneJson[] =
            "{\"skeleton\":{\"hash\":\"bad_slot\",\"spine\":\"4.2.43\"},"
            "\"bones\":[{\"name\":\"root\"}],"
            "\"slots\":[{\"name\":\"bad_slot\",\"bone\":\"missing_bone\"}],\"skins\":[],\"animations\":{}}";
        Array<uint8_t> badJsonBlob(alloc);
        CHECK(kUnit, BuildCustomSpine42Spn1(
                         Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kInvalidSlotBoneJson),
                                             sizeof(kInvalidSlotBoneJson) - 1u),
                         Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRichSpine42Atlas),
                                             sizeof(kRichSpine42Atlas) - 1u),
                         kPageTexGuid, 4u, 2u, 0u, true, badJsonBlob));
        CHECK(kUnit, bridge.LoadAsset(makeReq(1011u, badJsonBlob.AsSpan(),
                                              Span<const nova::spine::Spn1DeclaredDependency>(&validDep, 1u)))
                         .Code() == ErrorCode::InvalidEncoding);

        // Atlas with 0 valid pages vs SPN1 declaring 1 page -> rejected cleanly with InvalidEncoding!
        static constexpr char kEmptyAtlas[] = "\n";
        Array<uint8_t> badAtlasBlob(alloc);
        CHECK(kUnit, BuildCustomSpine42Spn1(
                         Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRichSpine42Json),
                                             sizeof(kRichSpine42Json) - 1u),
                         Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kEmptyAtlas), sizeof(kEmptyAtlas) - 1u),
                         kPageTexGuid, 4u, 2u, 0u, true, badAtlasBlob));
        CHECK(kUnit, bridge.LoadAsset(makeReq(1014u, badAtlasBlob.AsSpan(),
                                              Span<const nova::spine::Spn1DeclaredDependency>(&validDep, 1u)))
                         .Code() == ErrorCode::InvalidEncoding);
    }

#if NOVA_P20_ENABLE_MALFORMED_JSON_CRASH_REPRO
    {
        static constexpr char kMalformedJson[] = "{not valid json!!!";
        Array<uint8_t> malformedBlob(alloc);
        CHECK(kUnit, BuildCustomSpine42Spn1(
                         Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kMalformedJson),
                                             sizeof(kMalformedJson) - 1u),
                         Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRichSpine42Atlas),
                                             sizeof(kRichSpine42Atlas) - 1u),
                         kPageTexGuid, 4u, 2u, 0u, true, malformedBlob));
        CHECK(kUnit, bridge.LoadAsset(makeReq(1013u, malformedBlob.AsSpan(),
                                              Span<const nova::spine::Spn1DeclaredDependency>(&validDep, 1u)))
                         .Code() == ErrorCode::InvalidEncoding);
    }
#endif

    // 9. Capacity table bounds validation (boneCount==0, maxPoseVertices>65535, attachment>pose).
    {
        nova::spine::Spn1CapacityTable c0{};
        c0.boneCount = 0u;
        CHECK(kUnit, nova::spine::ValidateSpn1CapacityTable(c0).Code() == ErrorCode::OutOfCapacity);

        nova::spine::Spn1CapacityTable cOver{};
        cOver.boneCount = 2u;
        cOver.maxPoseVertices = 70000u;
        CHECK(kUnit, nova::spine::ValidateSpn1CapacityTable(cOver).Code() == ErrorCode::OutOfCapacity);

        nova::spine::Spn1CapacityTable cMismatch{};
        cMismatch.boneCount = 2u;
        cMismatch.maxAttachmentVertices = 128u;
        cMismatch.maxPoseVertices = 64u;
        CHECK(kUnit, nova::spine::ValidateSpn1CapacityTable(cMismatch).Code() == ErrorCode::InvalidArgument);
    }

    // 10. UnloadAsset refused while live instance references it; succeeds after DestroyInstance.
    {
        CHECK(kUnit, bridge.LoadAsset(makeReq(1012u, validBlob.AsSpan(),
                                              Span<const nova::spine::Spn1DeclaredDependency>(&validDep, 1u)))
                         .IsOk());
        SpineInstanceCreateDesc d{};
        d.worldKey = kWorldKey;
        d.assetGuid = 1012u;
        d.creationOrder = 1u;
        const Result<SpineInstanceHandle> hRes = bridge.CreateInstance(d);
        CHECK(kUnit, hRes.IsOk());
        CHECK(kUnit, bridge.UnloadAsset(1012u).Code() == ErrorCode::InvalidState);
        CHECK(kUnit, bridge.DestroyInstance(hRes.Value()).IsOk());
        CHECK(kUnit, bridge.UnloadAsset(1012u).IsOk());
    }

    bridge.Shutdown();
    p03Bridge.Shutdown();
    validBlob.Reset();

    CHECK(kUnit, heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u);
    if (g_failures == failBefore) {
        ++g_subtestsPassed;
        printf("SUBTEST %s status=PASS rejections=10 leaks=0\n", kUnit);
    }
}

void TestLiveSpine42HotReloadAndMultiCycleZeroLeak() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "P20-SPINE42-RELOAD-CYCLES";

    HeapAllocator heap{};
    AllocatorContext alloc = MakeAllocatorContext(heap);

    nova::spine::SpinePrivateBridge p03Bridge;
    CHECK(kUnit, p03Bridge.Initialize(alloc, nova::spine::SpineBridgeConfig{}).IsOk());
    P03SpinePrivateAdapter p03Adapter(&p03Bridge, false);
    SpineBridge2D bridge;
    CHECK(kUnit, bridge.Initialize(alloc, &p03Adapter).IsOk());

    Array<uint8_t> v1Blob(alloc);
    CHECK(kUnit, BuildLiveSpine42Spn1(alloc, v1Blob));
    Array<uint8_t> v2Blob(alloc);
    CHECK(kUnit, BuildCustomSpine42Spn1(
                     Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRichSpine42Json), sizeof(kRichSpine42Json) - 1u),
                     Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRichSpine42Atlas), sizeof(kRichSpine42Atlas) - 1u),
                     kPageTexGuid, 4u, 2u, 0u, true, v2Blob));

    const nova::spine::Spn1DeclaredDependency dep{kPageTexGuid, 2u};
    const rhi::TextureHandle pageTex1 = rhi::MakeHandle<rhi::TextureTag>(1u, 301u, 1u);
    const rhi::TextureHandle pageTex2 = rhi::MakeHandle<rhi::TextureTag>(1u, 302u, 1u);

    SpineAssetLoadRequest req1{};
    req1.assetGuid = kAssetGuid + 40u;
    req1.assetVersion = 1u;
    req1.spn1Bytes = v1Blob.AsSpan();
    req1.hasNbl1Envelope = true;
    req1.declaredDependencies = Span<const nova::spine::Spn1DeclaredDependency>(&dep, 1u);
    req1.pageTextures = Span<const rhi::TextureHandle>(&pageTex1, 1u);
    CHECK(kUnit, bridge.LoadAsset(req1).IsOk());
    CHECK(kUnit, bridge.QueryAssetVersion(req1.assetGuid) == 1u);

    SpineInstanceCreateDesc desc1{};
    desc1.worldKey = kWorldKey;
    desc1.assetGuid = req1.assetGuid;
    desc1.creationOrder = 1u;
    const Result<SpineInstanceHandle> instV1Res = bridge.CreateInstance(desc1);
    CHECK(kUnit, instV1Res.IsOk());
    const SpineInstanceHandle instV1 = instV1Res.Value();
    CHECK(kUnit, bridge.AdvanceInstance(instV1, 1u, 0.016f).IsOk());

    // Hot-reload to v2 while instV1 is still live (retires v1 private asset handle safely!).
    SpineAssetLoadRequest req2 = req1;
    req2.assetVersion = 2u;
    req2.spn1Bytes = v2Blob.AsSpan();
    req2.pageTextures = Span<const rhi::TextureHandle>(&pageTex2, 1u);
    CHECK(kUnit, bridge.ReloadAsset(req2).IsOk());
    CHECK(kUnit, bridge.QueryAssetVersion(req1.assetGuid) == 2u);

    // Failed reload (same version or bad bytes) must preserve v2 and keep live instances intact!
    CHECK(kUnit, bridge.ReloadAsset(req2).Code() == ErrorCode::InvalidArgument);
    CHECK(kUnit, bridge.QueryAssetVersion(req1.assetGuid) == 2u);

    // instV1 continues evaluating safely on its frozen v1 handle while instV2 uses v2!
    SpineInstanceCreateDesc desc2 = desc1;
    desc2.creationOrder = 2u;
    const Result<SpineInstanceHandle> instV2Res = bridge.CreateInstance(desc2);
    CHECK(kUnit, instV2Res.IsOk());
    const SpineInstanceHandle instV2 = instV2Res.Value();
    CHECK(kUnit, bridge.AdvanceInstance(instV1, 2u, 0.016f).IsOk());
    CHECK(kUnit, bridge.AdvanceInstance(instV2, 2u, 0.016f).IsOk());
    CHECK(kUnit, bridge.TryGetPublishedSnapshot(instV1)->assetVersion == 1u);
    CHECK(kUnit, bridge.TryGetPublishedSnapshot(instV2)->assetVersion == 2u);

    // 20 mount -> advance -> render -> close -> fence-reclaim cycles on UiPresentationBridge + live Spine 4.2.
    static UiPresentationBridge cycleBridge;
    cycleBridge.Initialize(5200u, 1u);
    LiveP16SpineSlotAdapter adapter(&bridge);
    CHECK(kUnit, adapter.BindActor(kWorldKey, 2001u, instV1));
    cycleBridge.RegisterSpineAdapter(&adapter);

    for (uint32_t c = 0u; c < 20u; ++c) {
        SlotBindingDesc slot{};
        slot.viewKey.Assign(StringView("cycle_spine_slot"));
        slot.sourceWorldKey = kWorldKey;
        slot.sourceInstanceId = 2001u;
        slot.sourceKind = SlotSourceKind::SpineActor;
        slot.renderMode = SlotRenderMode::Isolate;
        slot.ownership = SlotOwnership::Borrow;
        slot.clockDomain = PresentationClockDomain::WorldScaled;
        slot.sourceExtent = Vec2(64.0f, 64.0f);
        slot.fitMode = SlotFitMode::Contain;
        slot.tweenOpacity = 0.5f;
        slot.required = true;

        const Result<DocumentTableIdentity> docRes =
            cycleBridge.MountDocumentBindingTable(kWorldKey, 1u, 1u, 1u, c + 1u, Span<const SlotBindingDesc>(&slot, 1u));
        CHECK(kUnit, docRes.IsOk());
        cycleBridge.AdvanceClocks(1.0 / 60.0, false);
        CHECK(kUnit, cycleBridge.PrepareFrame(c + 1u).IsOk());

        SlotRenderGeometryInput g{};
        g.slotIndex = 0u;
        g.contentOriginPhysical = Vec2(0.0f, 0.0f);
        g.contentSizePhysical = Vec2(64.0f, 64.0f);
        g.dpr = 1.0f;
        g.rmlEffectiveOpacity = 1.0f;
        g.visible = true;
        CHECK(kUnit, cycleBridge.RenderSlotInPlace(docRes.Value(), g).IsOk());
        const uint64_t fence = static_cast<uint64_t>(c + 1u) * 10u;
        CHECK(kUnit, cycleBridge.FinalizeAndPublishFrame(fence).IsOk());
        CHECK(kUnit, cycleBridge.CloseDocument(docRes.Value(), fence).IsOk());
        cycleBridge.CollectCompletedGpuFences(fence);
        CHECK(kUnit, cycleBridge.Leases().TotalAll() == 0u);
    }

    CHECK(kUnit, bridge.IsInstanceAlive(instV1));
    CHECK(kUnit, bridge.DestroyInstance(instV1).IsOk());
    CHECK(kUnit, bridge.DestroyInstance(instV2).IsOk());
    CHECK(kUnit, bridge.UnloadAsset(req1.assetGuid).IsOk());
    CHECK(kUnit, bridge.QueryDiagnostics().activeAssetLeaseCount == 0u);
    bridge.Shutdown();
    p03Bridge.Shutdown();
    v1Blob.Reset();
    v2Blob.Reset();

    CHECK(kUnit, heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u);
    if (g_failures == failBefore) {
        ++g_subtestsPassed;
        printf("SUBTEST %s status=PASS reload=1->2 cycles=20 leases=0 leaks=0\n", kUnit);
    }
}

} // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    const int failBeforeAll = g_failures;
    TestP20LiveOfficialSpine42Integration();
    TestLiveSpine42PoseAnimationAndDeterminism();
    TestLiveSpine42SkinCompositionAndOverrides();
    TestLiveSpine42EventsAndCore37Contract();
    TestLiveSpine42Spn1ValidationAndRejections();
    TestLiveSpine42HotReloadAndMultiCycleZeroLeak();

    if (g_failures == failBeforeAll && g_subtestsPassed == 6) {
        ++g_passedUnits;
        printf("PASS P20-SPINE42-LIVE mode=OfficialSpineCpp42 lock=spine-cpp-4.2@0cc0803ea700 subtests=%d/6 checks=%d leaks=0\n",
               g_subtestsPassed, g_totalChecks);
    }
    printf("NOVA_P20_SPINE42_LIVE_TESTS passed_units=%d/1 failures=%d\n", g_passedUnits, g_failures);
    return (g_failures == 0 && g_passedUnits == 1) ? 0 : 1;
}
