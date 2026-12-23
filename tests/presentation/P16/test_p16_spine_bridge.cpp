#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "clock_domains.hpp"
#include "graphics2d.hpp"
#include "spine_2d.hpp"
#include "spine_reference_fixture.hpp"

namespace {

using namespace nova;
using namespace nova::spine_2d;

// Canonical P03 contract reference keys (matching engine/extension/spine/private/spine_private_bridge.cpp).
inline constexpr uint64_t kHeroAssetGuid = UINT64_C(0x0000000000000011);
inline constexpr uint64_t kPage1TexGuid = UINT64_C(0x0000000000000021);
inline constexpr uint64_t kPage2TexGuid = UINT64_C(0x0000000000000022);
inline constexpr uint32_t kBoneRootKey = 1u;
inline constexpr uint32_t kBoneHandKey = 2u;
inline constexpr uint32_t kSlotClipKey = 10u;
inline constexpr uint32_t kSlotBodyKey = 20u;
inline constexpr uint32_t kSlotHandKey = 30u;
inline constexpr uint32_t kSlotEndKey = 40u;
inline constexpr uint32_t kSlotWingKey = 50u;
inline constexpr uint32_t kAnimAttack = 1u;   // 0.80s
inline constexpr uint32_t kAnimIdle = 2u;     // 1.00s
inline constexpr uint32_t kAnimRun = 3u;      // 0.50s
inline constexpr uint32_t kAnimSequence = 4u; // 0.40s

int g_failures = 0;

void CheckCond(bool cond, const char* expr, int line) noexcept {
    if (!cond) {
        std::fprintf(stderr, "  [FAIL] line %d: %s\n", line, expr);
        ++g_failures;
    }
}

bool Approx(float a, float b, float eps = 1e-4f) noexcept { return AbsFloat(a - b) <= eps; }

#define CHECK(expr) CheckCond((expr), #expr, __LINE__)

// Builds the exact 328-byte NBL1+SPN1 structural vector from spine.md §2.3 & tests/presentation/contracts/fixtures/spine_gate_v1.json.
bool BuildStructuralPlaceholderSpn1Vector(Array<uint8_t>& outBlob,
                                          uint32_t requiredCaps = nova::spine::kSpn1CapTwoColorTint |
                                                                  nova::spine::kSpn1CapSequence |
                                                                  nova::spine::kSpn1CapClipping,
                                          bool prependNbl1 = true,
                                          bool includeSecondPage = true) noexcept {
    FixedArray<uint8_t, 100> skelBytes{};
    FixedArray<uint8_t, 80> atlasBytes{};
    for (uint32_t i = 0u; i < 100u; ++i) {
        skelBytes[i] = static_cast<uint8_t>('S');
    }
    for (uint32_t i = 0u; i < 80u; ++i) {
        atlasBytes[i] = static_cast<uint8_t>('A');
    }

    FixedArray<nova::spine::Spn1PageEntry, 2> pages{};
    pages[0].textureGuid = kPage1TexGuid;
    pages[0].width = 512u;
    pages[0].height = 512u;
    pages[0].srcEncoding = nova::spine::Spn1ColorEncoding::Straight;
    pages[0].uploadEncoding = nova::spine::Spn1ColorEncoding::Premultiplied;
    pages[0].filter = nova::spine::Spn1FilterMode::Linear;
    pages[0].wrapU = nova::spine::Spn1WrapMode::Clamp;
    pages[0].wrapV = nova::spine::Spn1WrapMode::Clamp;

    pages[1] = pages[0];
    pages[1].textureGuid = kPage2TexGuid;

    nova::spine::Spn1BuildSpec spec{};
    spec.format = nova::spine::Spn1Format::Json;
    spec.scale = 1.0f;
    spec.exportMajor = 4u;
    spec.exportMinor = 2u;
    spec.exportPatch = 43u;
    spec.requiredCapabilities = requiredCaps;
    spec.skeletonBytes = Span<const uint8_t>(skelBytes.Data(), skelBytes.Size());
    spec.atlasBytes = Span<const uint8_t>(atlasBytes.Data(), atlasBytes.Size());
    spec.pages = Span<const nova::spine::Spn1PageEntry>(pages.Data(), includeSecondPage ? 2u : 1u);
    spec.capacity.boneCount = 32u;
    spec.capacity.slotCount = 16u;
    spec.capacity.maxAttachmentVertices = 64u;
    spec.capacity.maxAttachmentIndices = 192u;
    spec.capacity.maxClipContourVertices = 8u;
    spec.capacity.maxPoseVertices = 512u;
    spec.capacity.maxPoseIndices = 1024u;
    spec.capacity.maxEventsPerLoop = 8u;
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

#if NOVA_SPINE_VENDOR_RUNTIME
// Real 1-page Spine 4.2.43 JSON + Atlas payload for live 1-page -> 2-page hot-reload regression (T11).
inline constexpr char kOnePageSpine42AtlasText[] =
    "\npage0.png\n"
    "size: 256, 256\n"
    "format: RGBA8888\n"
    "filter: Linear, Linear\n"
    "repeat: none\n"
    "pma: true\n"
    "body_att\n"
    "  bounds: 0, 0, 128, 256\n"
    "hand_att\n"
    "  bounds: 128, 0, 64, 64\n"
    "wing_att\n"
    "  bounds: 192, 0, 64, 64\n"
    "blade_gold\n"
    "  bounds: 128, 64, 64, 64\n";

inline constexpr char kOnePageSpine42HeroJson[] =
    "{"
    "\"skeleton\":{\"hash\":\"nova_p16_hero42_1p\",\"spine\":\"4.2.43\",\"x\":-10,\"y\":-10,\"width\":20,\"height\":20},"
    "\"bones\":["
      "{\"name\":\"root\"},"
      "{\"name\":\"hand\",\"parent\":\"root\",\"x\":20,\"y\":10,\"rotation\":90}"
    "],"
    "\"slots\":["
      "{\"name\":\"clip\",\"bone\":\"root\",\"attachment\":\"clip_poly\"},"
      "{\"name\":\"body\",\"bone\":\"root\",\"color\":\"ffcc99ff\",\"dark\":\"331a00\",\"attachment\":\"body_att\"},"
      "{\"name\":\"hand\",\"bone\":\"hand\",\"color\":\"ffcc99ff\",\"dark\":\"331a00\",\"attachment\":\"hand_att\"},"
      "{\"name\":\"end\",\"bone\":\"root\"},"
      "{\"name\":\"wing\",\"bone\":\"root\",\"color\":\"ffcc99ff\",\"dark\":\"331a00\",\"attachment\":\"wing_att\"}"
    "],"
    "\"skins\":["
      "{\"name\":\"default\",\"attachments\":{"
        "\"clip\":{\"clip_poly\":{\"type\":\"clipping\",\"end\":\"end\",\"vertexCount\":4,\"vertices\":[-100,-100,100,-100,100,100,-100,100]}},"
        "\"body\":{\"body_att\":{\"type\":\"region\",\"path\":\"body_att\",\"width\":20,\"height\":20}},"
        "\"hand\":{\"hand_att\":{\"type\":\"region\",\"path\":\"hand_att\",\"width\":20,\"height\":20},\"blade_gold\":{\"type\":\"region\",\"path\":\"blade_gold\",\"width\":20,\"height\":20}},"
        "\"wing\":{\"wing_att\":{\"type\":\"region\",\"path\":\"wing_att\",\"width\":20,\"height\":20}}"
      "}},"
      "{\"name\":\"base\",\"attachments\":{}}"
    "],"
    "\"animations\":{"
      "\"idle\":{\"bones\":{\"root\":{\"translate\":[{\"time\":0},{\"time\":1.0}]}}}"
    "}"
    "}";

bool BuildOnePageSpine42Spn1(Array<uint8_t>& outBlob, uint32_t requiredCaps, bool prependNbl1) noexcept {
    nova::spine::Spn1PageEntry page0{};
    page0.textureGuid = kPage1TexGuid;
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
    spec.requiredCapabilities = requiredCaps;
    spec.skeletonBytes = Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kOnePageSpine42HeroJson),
                                             sizeof(kOnePageSpine42HeroJson) - 1u);
    spec.atlasBytes = Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kOnePageSpine42AtlasText),
                                          sizeof(kOnePageSpine42AtlasText) - 1u);
    spec.pages = Span<const nova::spine::Spn1PageEntry>(&page0, 1u);
    spec.capacity.boneCount = 2u;
    spec.capacity.slotCount = 5u;
    spec.capacity.maxAttachmentVertices = 64u;
    spec.capacity.maxAttachmentIndices = 192u;
    spec.capacity.maxClipContourVertices = 8u;
    spec.capacity.maxPoseVertices = 512u;
    spec.capacity.maxPoseIndices = 1024u;
    spec.capacity.maxEventsPerLoop = 16u;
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
#endif

// Builds an SPN1 fixture appropriate for the active P03 backend:
// - OfficialVendor42 (NOVA_SPINE_VENDOR_RUNTIME==1): real Spine 4.2.43 JSON + Atlas payload.
// - ContractMock (NOVA_SPINE_VENDOR_RUNTIME==0): exact 328-byte NBL1+SPN1 structural vector.
bool BuildSpn1Fixture(Array<uint8_t>& outBlob,
                     uint32_t requiredCaps = nova::spine::kSpn1CapTwoColorTint | nova::spine::kSpn1CapSequence |
                                             nova::spine::kSpn1CapClipping,
                     bool prependNbl1 = true,
                     bool includeSecondPage = true) noexcept {
#if NOVA_SPINE_VENDOR_RUNTIME
    if (!includeSecondPage) {
        return BuildOnePageSpine42Spn1(outBlob, requiredCaps, prependNbl1);
    }
    FixedArray<uint8_t, 4096> scratch{};
    const Result<size_t> encRes =
        nova::spine::BuildCanonicalSpine42Spn1(scratch.AsSpan(), requiredCaps, prependNbl1, true);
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
#else
    return BuildStructuralPlaceholderSpn1Vector(outBlob, requiredCaps, prependNbl1, includeSecondPage);
#endif
}

rhi::TextureHandle MakeTexHandle(uint32_t idx, uint32_t gen = 1u) noexcept {
    return rhi::MakeHandle<rhi::TextureTag>(1u, idx, gen);
}

rhi::RenderPipelineHandle MakePipeHandle(uint32_t idx, uint32_t gen = 1u) noexcept {
    return rhi::MakeHandle<rhi::RenderPipelineTag>(1u, idx, gen);
}

rhi::SamplerHandle MakeSamplerHandle(uint32_t idx, uint32_t gen = 1u) noexcept {
    return rhi::MakeHandle<rhi::SamplerTag>(1u, idx, gen);
}

// ============================================================================
// T01 & T02: Runtime Mode Audit, SPN1 328B Vector, Capability Gate & Hot-Reload
// ============================================================================
void TestT01T02_RuntimeModeAndHotReload(AllocatorContext alloc) noexcept {
    std::printf("[T01/T02] Runtime mode distinction, SPN1 328B vector, Screen cap & hot-reload missing page 2...\n");

    nova::spine::SpinePrivateBridge p03Bridge;
    nova::spine::SpineBridgeConfig p03Cfg{};
    p03Cfg.maxWorkingDomains = 2u;
    CHECK(p03Bridge.Initialize(alloc, p03Cfg).IsOk());

    P03SpinePrivateAdapter adapter(&p03Bridge, /*supportsScreenBlend=*/false);
    SpineBridge2D bridge;
    CHECK(bridge.Initialize(alloc, &adapter).IsOk());

    const SpineBridgeCapabilities caps = bridge.QueryCapabilities();
    const nova::spine::SpineAdmissionInfo admission = p03Bridge.AdmissionInfo();
    std::printf("  [RUNTIME_MODE] %s (officialVendorAdmitted=%s, lock=%.*s)\n",
                SpineRuntimeModeName(caps.runtimeMode),
                admission.officialVendorAdmitted ? "true" : "false",
                static_cast<int>(admission.vendorLockId.Size()), admission.vendorLockId.Data());

    // Clearly distinguish mock/private-bridge vs live official vendor runtime.
#if NOVA_SPINE_VENDOR_RUNTIME
    CHECK(caps.runtimeMode == SpineRuntimeMode::OfficialSpineCpp42);
    CHECK(admission.officialVendorAdmitted);
    CHECK(admission.vendorLockId == StringView("spine-cpp-4.2@0cc0803ea700"));
#else
    CHECK(caps.runtimeMode == SpineRuntimeMode::MockPrivateBridge);
    CHECK(!admission.officialVendorAdmitted);
#endif
    CHECK(caps.verifiedWorkingCopyIsolation);
    CHECK(!caps.supportsScreenBlend);

    // 0. Exact 328B P00 NBL1+SPN1 structural vector validates cleanly at container level;
    //    when official spine-cpp 4.2 is active, its real parser MUST reject 'S'*100 placeholders!
    Array<uint8_t> placeholderBlob(alloc);
    CHECK(BuildStructuralPlaceholderSpn1Vector(placeholderBlob,
                                               nova::spine::kSpn1CapTwoColorTint | nova::spine::kSpn1CapSequence |
                                                   nova::spine::kSpn1CapClipping,
                                               /*prependNbl1=*/true, /*includeSecondPage=*/true));
    CHECK(placeholderBlob.Size() == 328u);
    CHECK(nova::spine::ValidateSpn1BlobEnvelope(placeholderBlob.AsSpan()).IsOk());

    // 1. Valid 2-page skeleton loads cleanly (real Spine 4.2.43 JSON+Atlas in vendor mode, 328B vector in mock mode).
    Array<uint8_t> spn1Blob(alloc);
    CHECK(BuildSpn1Fixture(spn1Blob,
                           nova::spine::kSpn1CapTwoColorTint | nova::spine::kSpn1CapSequence |
                               nova::spine::kSpn1CapClipping,
                           /*prependNbl1=*/true, /*includeSecondPage=*/true));
#if !NOVA_SPINE_VENDOR_RUNTIME
    CHECK(spn1Blob.Size() == 328u);
#endif

    FixedArray<nova::spine::Spn1DeclaredDependency, 2> deps{};
    deps[0] = nova::spine::Spn1DeclaredDependency{kPage1TexGuid, 2u};
    deps[1] = nova::spine::Spn1DeclaredDependency{kPage2TexGuid, 2u};
    FixedArray<rhi::TextureHandle, 2> pageTexV1{};
    pageTexV1[0] = MakeTexHandle(101u, 1u);
    pageTexV1[1] = MakeTexHandle(102u, 1u);

    SpineAssetLoadRequest loadReq{};
    loadReq.assetGuid = kHeroAssetGuid;
    loadReq.assetVersion = 1u;
    loadReq.spn1Bytes = spn1Blob.AsSpan();
    loadReq.hasNbl1Envelope = true;
    loadReq.declaredDependencies = deps.AsSpan();
    loadReq.pageTextures = pageTexV1.AsSpan();
    loadReq.unitsToPixels = 2.0f;
    loadReq.flipYToDown = true;

#if NOVA_SPINE_VENDOR_RUNTIME
    {
        SpineAssetLoadRequest placeholderReq = loadReq;
        placeholderReq.assetGuid = kHeroAssetGuid + 99u;
        placeholderReq.spn1Bytes = placeholderBlob.AsSpan();
        const Result<void> rejRes = bridge.LoadAsset(placeholderReq);
        CHECK(rejRes.IsErr() && rejRes.Code() == ErrorCode::InvalidEncoding);
    }
#endif

    CHECK(bridge.LoadAsset(loadReq).IsOk());
    CHECK(bridge.QueryAssetVersion(kHeroAssetGuid) == 1u);
    CHECK(bridge.QueryAssetPageTexture(kHeroAssetGuid, 0u) == pageTexV1[0]);
    CHECK(bridge.QueryAssetPageTexture(kHeroAssetGuid, 1u) == pageTexV1[1]);

    // 2. Asset requiring Screen blend rejected when backend lacks Screen capability.
    Array<uint8_t> screenBlob(alloc);
    CHECK(BuildSpn1Fixture(screenBlob, nova::spine::kSpn1CapBlendScreen, true, true));
    SpineAssetLoadRequest screenReq = loadReq;
    screenReq.assetGuid = kHeroAssetGuid + 1u;
    screenReq.spn1Bytes = screenBlob.AsSpan();
    const Result<void> screenRes = bridge.LoadAsset(screenReq);
    CHECK(screenRes.IsErr() && screenRes.Code() == ErrorCode::UnsupportedPlatform);

    // 3. Corrupt SPN1 pageTable length 48 -> 47 rejected cleanly (spine.md §2.3).
    Array<uint8_t> corruptBlob(alloc);
    CHECK(corruptBlob.Reserve(spn1Blob.Size()));
    for (size_t i = 0u; i < spn1Blob.Size(); ++i) {
        (void)corruptBlob.TryPushBack(spn1Blob[i]);
    }
    // Offset 4 (NBL1) + 52 (pageTable size field) = 56 -> change 48 to 47.
    corruptBlob[56] = 47u;
    SpineAssetLoadRequest corruptReq = loadReq;
    corruptReq.assetGuid = kHeroAssetGuid + 2u;
    corruptReq.spn1Bytes = corruptBlob.AsSpan();
    const Result<void> corruptRes = bridge.LoadAsset(corruptReq);
    CHECK(corruptRes.IsErr() && corruptRes.Code() == ErrorCode::InvalidEncoding);

    // 4. Create live instance, advance, then inject reload with missing page 2!
    SpineInstanceCreateDesc createDesc{};
    createDesc.worldKey = PackWorld(1u, 1u);
    createDesc.assetGuid = kHeroAssetGuid;
    createDesc.creationOrder = 10u;
    const Result<SpineInstanceHandle> heroRes = bridge.CreateInstance(createDesc);
    CHECK(heroRes.IsOk());
    const SpineInstanceHandle hero = heroRes.Value();
    CHECK(bridge.SetAnimation(hero, 0u, kAnimAttack, false).IsOk());
    CHECK(bridge.AdvanceInstance(hero, 1u, 0.10f).IsOk());

    // Reload candidate v2 has a new Page 1 handle (201) but missing Page 2 (invalid handle / missing dep).
    FixedArray<rhi::TextureHandle, 2> badPagesV2{};
    badPagesV2[0] = MakeTexHandle(201u, 1u);
    badPagesV2[1] = rhi::TextureHandle{}; // Missing page 2!
    SpineAssetLoadRequest badReload = loadReq;
    badReload.assetVersion = 2u;
    badReload.pageTextures = badPagesV2.AsSpan();
    const Result<void> reloadRes = bridge.ReloadAsset(badReload);
    CHECK(reloadRes.IsErr() && reloadRes.Code() == ErrorCode::MissingDependency);

    // Verify existing asset v1 AND Page 1 handle were NOT replaced by candidate page 1!
    CHECK(bridge.QueryAssetVersion(kHeroAssetGuid) == 1u);
    CHECK(bridge.QueryAssetPageTexture(kHeroAssetGuid, 0u) == pageTexV1[0]);
    CHECK(bridge.QueryAssetPageTexture(kHeroAssetGuid, 1u) == pageTexV1[1]);
    // Hero continues playing smoothly on old asset!
    CHECK(bridge.AdvanceInstance(hero, 2u, 0.10f).IsOk());

    CHECK(bridge.DestroyInstance(hero).IsOk());
    CHECK(bridge.UnloadAsset(kHeroAssetGuid).IsOk());
    CHECK(bridge.QueryDiagnostics().activeAssetLeaseCount == 0u);
    CHECK(bridge.QueryDiagnostics().activePageLeaseCount == 0u);
    bridge.Shutdown();
    p03Bridge.Shutdown();
}

// ============================================================================
// T03: Animation Tracks, Mixing, Auto-Delay, Events, Re-entrancy & Capacity
// ============================================================================
struct CallbackCapture {
    SpineBridge2D* bridge = nullptr;
    SpineInstanceHandle hero{};
    FixedArray<SpineEventKind, 32> kinds{};
    FixedArray<uint64_t, 32> playIds{};
    FixedArray<uint32_t, 32> loopIndices{};
    uint32_t count = 0u;
    bool triggerReplayOnFirst = false;
    bool replayTriggered = false;
    bool recursiveAdvanceRejected = false;
};

void OnSpineEvent(const SpineEventRecord& ev, void* userData) noexcept {
    CallbackCapture* cap = static_cast<CallbackCapture*>(userData);
    if (cap->count < cap->kinds.Size()) {
        cap->kinds[cap->count] = ev.kind;
        cap->playIds[cap->count] = ev.playbackId;
        cap->loopIndices[cap->count] = ev.loopIndex;
        ++cap->count;
    }
    if (cap->triggerReplayOnFirst && !cap->replayTriggered) {
        cap->replayTriggered = true;
        // Recursive AdvanceInstance inside callback MUST fail with InvalidState.
        const Result<void> recRes = cap->bridge->AdvanceInstance(cap->hero, 999u, 0.01f);
        cap->recursiveAdvanceRejected = recRes.IsErr() && recRes.Code() == ErrorCode::InvalidState;
        // Replaying same animation inside callback queues for NEXT turn (never mutates current frame!).
        (void)cap->bridge->SetAnimation(cap->hero, 0u, kAnimAttack, false, 0.0f);
    }
}

void TestT03_TracksEventsAndReentrancy(AllocatorContext alloc) noexcept {
    std::printf("[T03] Animation tracks, mix Interrupt->Start, auto-delay, loop events, re-entrancy & capacity...\n");

    nova::spine::SpinePrivateBridge p03Bridge;
    CHECK(p03Bridge.Initialize(alloc, nova::spine::SpineBridgeConfig{}).IsOk());
    P03SpinePrivateAdapter adapter(&p03Bridge);
    SpineBridge2D bridge;
    CHECK(bridge.Initialize(alloc, &adapter).IsOk());

    Array<uint8_t> spn1Blob(alloc);
    CHECK(BuildSpn1Fixture(spn1Blob));
    FixedArray<nova::spine::Spn1DeclaredDependency, 2> deps{
        nova::spine::Spn1DeclaredDependency{kPage1TexGuid, 2u},
        nova::spine::Spn1DeclaredDependency{kPage2TexGuid, 2u},
    };
    FixedArray<rhi::TextureHandle, 2> pages{MakeTexHandle(10u), MakeTexHandle(11u)};

    SpineAssetLoadRequest loadReq{};
    loadReq.assetGuid = kHeroAssetGuid;
    loadReq.assetVersion = 1u;
    loadReq.spn1Bytes = spn1Blob.AsSpan();
    loadReq.hasNbl1Envelope = true;
    loadReq.declaredDependencies = deps.AsSpan();
    loadReq.pageTextures = pages.AsSpan();
    CHECK(bridge.LoadAsset(loadReq).IsOk());

    SpineInstanceCreateDesc desc{};
    desc.worldKey = PackWorld(1u, 1u);
    desc.assetGuid = kHeroAssetGuid;
    desc.creationOrder = 1u;
    const SpineInstanceHandle hero = bridge.CreateInstance(desc).Value();

    // 1. Negative / NaN timeScale rejected (spine.md §3.1).
    CHECK(bridge.SetTimeScale(hero, -1.0f).Code() == ErrorCode::InvalidArgument);
    CHECK(bridge.SetTimeScale(hero, std::numeric_limits<float>::quiet_NaN()).Code() == ErrorCode::InvalidArgument);

    // 2. Apply attack (A), then switch to idle (B) with 0.15s mix -> Interrupt(A) before Start(B), then End(A)+Dispose(A).
    const uint64_t playA = bridge.SetAnimation(hero, 0u, kAnimAttack, false).Value();
    CHECK(bridge.AdvanceInstance(hero, 1u, 0.20f).IsOk());
    CallbackCapture cap{};
    cap.bridge = &bridge;
    cap.hero = hero;
    CHECK(bridge.DispatchPendingEvents(hero, &OnSpineEvent, &cap).Value() == 1u);
    CHECK(cap.kinds[0] == SpineEventKind::Start && cap.playIds[0] == playA);

    cap.count = 0u;
    const uint64_t playB = bridge.SetAnimation(hero, 0u, kAnimIdle, true, 0.15f).Value();
    CHECK(playB != playA);
    CHECK(bridge.AdvanceInstance(hero, 2u, 0.16f).IsOk());
#if NOVA_SPINE_VENDOR_RUNTIME
    // Official spine-cpp 4.2 AnimationState::updateMixingFrom emits End+Dispose on the frame after mixTime >= mixDuration.
    CHECK(bridge.AdvanceInstance(hero, 3u, 0.01f).IsOk());
    const uint32_t dispatched2 = bridge.DispatchPendingEvents(hero, &OnSpineEvent, &cap).Value();
    CHECK(dispatched2 == 4u);
    CHECK(cap.kinds[0] == SpineEventKind::Interrupt && cap.playIds[0] == playA);
    CHECK(cap.kinds[1] == SpineEventKind::Start && cap.playIds[1] == playB);
    CHECK(cap.kinds[2] == SpineEventKind::End && cap.playIds[2] == playA);
    CHECK(cap.kinds[3] == SpineEventKind::Dispose && cap.playIds[3] == playA);

    // 3. Auto-delay carry-over (spine.md §3.1: 0.80s attack + 0.15s mix -> autoDelay 0.65s).
    // Official spine-cpp 4.2 checks previous applied _trackLast >= _delay across two apply() calls.
    CHECK(bridge.FullReset(hero).IsOk());
    const uint64_t playAtk2 = bridge.SetAnimation(hero, 0u, kAnimAttack, false).Value();
    const uint64_t playIdle2 = bridge.AddAnimation(hero, 0u, kAnimIdle, true, 0.0f, 0.15f).Value();
    CHECK(playIdle2 != playAtk2);
    CHECK(bridge.AdvanceInstance(hero, 4u, 0.66f).IsOk());
    CHECK(bridge.AdvanceInstance(hero, 5u, 0.02f).IsOk());
    cap.count = 0u;
    (void)bridge.DispatchPendingEvents(hero, &OnSpineEvent, &cap);
    bool sawIdleStart = false;
    for (uint32_t i = 0u; i < cap.count; ++i) {
        if (cap.kinds[i] == SpineEventKind::Start && cap.playIds[i] == playIdle2) {
            sawIdleStart = true;
        }
    }
    CHECK(sawIdleStart);

    // 4. Multi-loop crossing emits distinct loopIndex=0 and loopIndex=1 events (never deduplicated) +
    //    Event buffer capacity short by 1 fails without advancing published snapshot!
    CHECK(bridge.FullReset(hero).IsOk());
    CHECK(bridge.SetAnimation(hero, 0u, kAnimRun, true).IsOk()); // 0.50s loop
    CHECK(bridge.AdvanceInstance(hero, 6u, 0.05f).IsOk());
    cap.count = 0u;
    (void)bridge.DispatchPendingEvents(hero, &OnSpineEvent, &cap);
    const uint64_t poseVerBeforeFail = bridge.TryGetPublishedSnapshot(hero)->poseVersion;

    // Advancing 1.05s crosses 2 loops -> 4 events (UserEvent+Complete x2). Supplying cap=3 (short by 1) MUST fail!
    const Result<void> shortBufRes = bridge.AdvanceInstance(hero, 7u, 1.05f, /*eventCapacityOverride=*/3u);
    CHECK(shortBufRes.IsErr() && shortBufRes.Code() == ErrorCode::BufferTooSmall);
    CHECK(bridge.TryGetPublishedSnapshot(hero)->poseVersion == poseVerBeforeFail);

    // Next fresh advance with full buffer crossing 2 loops emits distinct loopIndex 0 and 1.
    CHECK(bridge.FullReset(hero).IsOk());
    CHECK(bridge.SetAnimation(hero, 0u, kAnimRun, true).IsOk());
    CHECK(bridge.AdvanceInstance(hero, 8u, 1.05f).IsOk());
    cap.count = 0u;
    cap.triggerReplayOnFirst = true;
    cap.replayTriggered = false;
    (void)bridge.DispatchPendingEvents(hero, &OnSpineEvent, &cap);
    CHECK(cap.recursiveAdvanceRejected);
    bool sawLoop0 = false;
    bool sawLoop1 = false;
    for (uint32_t i = 0u; i < cap.count; ++i) {
        if (cap.kinds[i] == SpineEventKind::UserEvent && cap.loopIndices[i] == 0u) sawLoop0 = true;
        if (cap.kinds[i] == SpineEventKind::UserEvent && cap.loopIndices[i] == 1u) sawLoop1 = true;
    }
    CHECK(sawLoop0 && sawLoop1);

    // Callback's deferred SetAnimation takes effect ONLY on the NEXT AdvanceInstance!
    CHECK(bridge.PendingEvents(hero).IsEmpty());
    CHECK(bridge.AdvanceInstance(hero, 9u, 0.05f).IsOk());
#else
    const uint32_t dispatched2 = bridge.DispatchPendingEvents(hero, &OnSpineEvent, &cap).Value();
    CHECK(dispatched2 == 4u);
    CHECK(cap.kinds[0] == SpineEventKind::Interrupt && cap.playIds[0] == playA);
    CHECK(cap.kinds[1] == SpineEventKind::Start && cap.playIds[1] == playB);
    CHECK(cap.kinds[2] == SpineEventKind::End && cap.playIds[2] == playA);
    CHECK(cap.kinds[3] == SpineEventKind::Dispose && cap.playIds[3] == playA);

    // 3. Auto-delay carry-over (spine.md §3.1: 0.80s attack + 0.15s mix -> autoDelay 0.65s; 0.66s triggers Start(idle)).
    CHECK(bridge.FullReset(hero).IsOk());
    const uint64_t playAtk2 = bridge.SetAnimation(hero, 0u, kAnimAttack, false).Value();
    const uint64_t playIdle2 = bridge.AddAnimation(hero, 0u, kAnimIdle, true, 0.0f, 0.15f).Value();
    CHECK(playIdle2 != playAtk2);
    CHECK(bridge.AdvanceInstance(hero, 3u, 0.66f).IsOk());
    cap.count = 0u;
    (void)bridge.DispatchPendingEvents(hero, &OnSpineEvent, &cap);
    bool sawIdleStart = false;
    for (uint32_t i = 0u; i < cap.count; ++i) {
        if (cap.kinds[i] == SpineEventKind::Start && cap.playIds[i] == playIdle2) {
            sawIdleStart = true;
        }
    }
    CHECK(sawIdleStart);

    // 4. Multi-loop crossing emits distinct loopIndex=0 and loopIndex=1 events (never deduplicated) +
    //    Event buffer capacity short by 1 fails without advancing published snapshot!
    CHECK(bridge.FullReset(hero).IsOk());
    CHECK(bridge.SetAnimation(hero, 0u, kAnimRun, true).IsOk()); // 0.50s loop
    CHECK(bridge.AdvanceInstance(hero, 4u, 0.05f).IsOk());
    cap.count = 0u;
    (void)bridge.DispatchPendingEvents(hero, &OnSpineEvent, &cap);
    const uint64_t poseVerBeforeFail = bridge.TryGetPublishedSnapshot(hero)->poseVersion;

    // Advancing 1.05s crosses 2 loops -> 4 events (UserEvent+Complete x2). Supplying cap=3 (short by 1) MUST fail!
    const Result<void> shortBufRes = bridge.AdvanceInstance(hero, 5u, 1.05f, /*eventCapacityOverride=*/3u);
    CHECK(shortBufRes.IsErr() && shortBufRes.Code() == ErrorCode::BufferTooSmall);
    CHECK(bridge.TryGetPublishedSnapshot(hero)->poseVersion == poseVerBeforeFail);

    // Next fresh advance with full buffer crossing 2 loops emits distinct loopIndex 0 and 1.
    CHECK(bridge.FullReset(hero).IsOk());
    CHECK(bridge.SetAnimation(hero, 0u, kAnimRun, true).IsOk());
    CHECK(bridge.AdvanceInstance(hero, 6u, 1.05f).IsOk());
    cap.count = 0u;
    cap.triggerReplayOnFirst = true;
    cap.replayTriggered = false;
    (void)bridge.DispatchPendingEvents(hero, &OnSpineEvent, &cap);
    CHECK(cap.recursiveAdvanceRejected);
    bool sawLoop0 = false;
    bool sawLoop1 = false;
    for (uint32_t i = 0u; i < cap.count; ++i) {
        if (cap.kinds[i] == SpineEventKind::UserEvent && cap.loopIndices[i] == 0u) sawLoop0 = true;
        if (cap.kinds[i] == SpineEventKind::UserEvent && cap.loopIndices[i] == 1u) sawLoop1 = true;
    }
    CHECK(sawLoop0 && sawLoop1);

    // Callback's deferred SetAnimation takes effect ONLY on the NEXT AdvanceInstance!
    CHECK(bridge.PendingEvents(hero).IsEmpty());
    CHECK(bridge.AdvanceInstance(hero, 7u, 0.05f).IsOk());
#endif
    cap.count = 0u;
    cap.triggerReplayOnFirst = false;
    const uint32_t nextTurnEvents = bridge.DispatchPendingEvents(hero, &OnSpineEvent, &cap).Value();
    CHECK(nextTurnEvents >= 1u);
    bool sawDeferredStart = false;
    for (uint32_t i = 0u; i < cap.count; ++i) {
        if (cap.kinds[i] == SpineEventKind::Start) sawDeferredStart = true;
    }
    CHECK(sawDeferredStart);

    CHECK(bridge.DestroyInstance(hero).IsOk());
    bridge.Shutdown();
    p03Bridge.Shutdown();
}

// ============================================================================
// T04: Skinning / Outfit Swap, Atomic Missing-Key Preservation & Clear vs Restore
// ============================================================================
void TestT04_SkinningAndOutfitSwap(AllocatorContext alloc) noexcept {
    std::printf("[T04] Skinning/outfit swap, atomic missing-key rollback, explicit clear vs clear override...\n");

    nova::spine::SpinePrivateBridge p03Bridge;
    CHECK(p03Bridge.Initialize(alloc, nova::spine::SpineBridgeConfig{}).IsOk());
    P03SpinePrivateAdapter adapter(&p03Bridge);
    SpineBridge2D bridge;
    CHECK(bridge.Initialize(alloc, &adapter).IsOk());

    Array<uint8_t> spn1Blob(alloc);
    CHECK(BuildSpn1Fixture(spn1Blob));
    FixedArray<nova::spine::Spn1DeclaredDependency, 2> deps{
        nova::spine::Spn1DeclaredDependency{kPage1TexGuid, 2u},
        nova::spine::Spn1DeclaredDependency{kPage2TexGuid, 2u},
    };
    FixedArray<rhi::TextureHandle, 2> pages{MakeTexHandle(10u), MakeTexHandle(11u)};
    SpineAssetLoadRequest loadReq{};
    loadReq.assetGuid = kHeroAssetGuid;
    loadReq.assetVersion = 1u;
    loadReq.spn1Bytes = spn1Blob.AsSpan();
    loadReq.hasNbl1Envelope = true;
    loadReq.declaredDependencies = deps.AsSpan();
    loadReq.pageTextures = pages.AsSpan();
    CHECK(bridge.LoadAsset(loadReq).IsOk());

    SpineInstanceCreateDesc desc{};
    desc.worldKey = PackWorld(1u, 1u);
    desc.assetGuid = kHeroAssetGuid;
    const SpineInstanceHandle hero = bridge.CreateInstance(desc).Value();

    // Valid outfit: skins [1, 2, 3] + override hand(30) to attachment 777.
    FixedArray<uint32_t, 3> validSkins{1u, 2u, 3u};
    FixedArray<SpineSlotOverrideRequest, 1> validOv{SpineSlotOverrideRequest{kSlotHandKey, 777u, false, false}};
    CHECK(bridge.ApplyOutfit(hero, validSkins.AsSpan(), validOv.AsSpan()).IsOk());
    const uint32_t skinVerAfterValid = bridge.QuerySkinVersion(hero).Value();
    CHECK(skinVerAfterValid == 1u);

    // Invalid outfit: missing skin key 99 -> atomic reject, old outfit & skinVersion preserved!
    FixedArray<uint32_t, 2> missingSkins{1u, 99u};
    const Result<void> missingRes = bridge.ApplyOutfit(hero, missingSkins.AsSpan(), validOv.AsSpan());
    CHECK(missingRes.IsErr() && missingRes.Code() == ErrorCode::NotFound);
    CHECK(bridge.QuerySkinVersion(hero).Value() == skinVerAfterValid);

    // Baseline pose has 3 visible mesh segments: body(20), hand(30), wing(50) + live two-color dark tint 0x331a00!
    CHECK(bridge.AdvanceInstance(hero, 1u, 0.05f).IsOk());
    const SpineFrameSnapshot* snapOutfit = bridge.TryGetPublishedSnapshot(hero);
    CHECK(snapOutfit != nullptr && snapOutfit->segments.Size() == 3u);
    CHECK(snapOutfit->hasTwoColor && snapOutfit->darkColors.Size() == snapOutfit->vertices.Size());
#if NOVA_SPINE_VENDOR_RUNTIME
    CHECK(render::UnpackColorR(snapOutfit->darkColors[0].darkRGBA) == 0x33u);
    CHECK(render::UnpackColorG(snapOutfit->darkColors[0].darkRGBA) == 0x1Au);
    CHECK(render::UnpackColorB(snapOutfit->darkColors[0].darkRGBA) == 0x00u);
    CHECK(render::UnpackColorA(snapOutfit->darkColors[0].darkRGBA) == 0x00u);
#endif

    // Explicit clear on hand(30) removes hand segment while preserving body(20) & wing(50)!
    CHECK(bridge.SetSlotAttachmentOverride(hero, kSlotHandKey, kExplicitClearAttachmentKey, true).IsOk());
    CHECK(bridge.AdvanceInstance(hero, 2u, 0.05f).IsOk());
    CHECK(bridge.TryGetPublishedSnapshot(hero)->segments.Size() == 2u);

    // Clear override restores skin/default hand(30) segment on next advance!
    CHECK(bridge.ClearSlotAttachmentOverride(hero, kSlotHandKey).IsOk());
    CHECK(bridge.AdvanceInstance(hero, 3u, 0.05f).IsOk());
    CHECK(bridge.TryGetPublishedSnapshot(hero)->segments.Size() == 3u);

    CHECK(bridge.DestroyInstance(hero).IsOk());
    bridge.Shutdown();
    p03Bridge.Shutdown();
}

// ============================================================================
// T05: Bone Attachment Matrices, Horizontal Mirroring & Singular Detach
// ============================================================================
void TestT05_BoneAttachmentMath(AllocatorContext alloc) noexcept {
    std::printf("[T05] Bone attachment matrices H*C*B*L (140,52) <-> mirror (60,52), selective inherit & detach...\n");

    nova::spine::SpinePrivateBridge p03Bridge;
    CHECK(p03Bridge.Initialize(alloc, nova::spine::SpineBridgeConfig{}).IsOk());
    P03SpinePrivateAdapter adapter(&p03Bridge);
    SpineBridge2D bridge;
    CHECK(bridge.Initialize(alloc, &adapter).IsOk());

    Array<uint8_t> spn1Blob(alloc);
    CHECK(BuildSpn1Fixture(spn1Blob));
    FixedArray<nova::spine::Spn1DeclaredDependency, 2> deps{
        nova::spine::Spn1DeclaredDependency{kPage1TexGuid, 2u},
        nova::spine::Spn1DeclaredDependency{kPage2TexGuid, 2u},
    };
    FixedArray<rhi::TextureHandle, 2> pages{MakeTexHandle(10u), MakeTexHandle(11u)};
    SpineAssetLoadRequest loadReq{};
    loadReq.assetGuid = kHeroAssetGuid;
    loadReq.assetVersion = 1u;
    loadReq.spn1Bytes = spn1Blob.AsSpan();
    loadReq.hasNbl1Envelope = true;
    loadReq.declaredDependencies = deps.AsSpan();
    loadReq.pageTextures = pages.AsSpan();
    loadReq.unitsToPixels = 2.0f; // Exact spine.md §4 C: 2 px/unit, Y-down
    loadReq.flipYToDown = true;
    CHECK(bridge.LoadAsset(loadReq).IsOk());

    SpineInstanceCreateDesc desc{};
    desc.worldKey = PackWorld(1u, 1u);
    desc.assetGuid = kHeroAssetGuid;
    desc.hostGeneration = 1u;
    const SpineInstanceHandle hero = bridge.CreateInstance(desc).Value();
    CHECK(bridge.AdvanceInstance(hero, 1u, 0.05f).IsOk());

    // Sword tip offset L = (4, 0) in hand bone space.
    SpineAttachmentBinding swordTip{};
    swordTip.bindingId = 100u;
    swordTip.boneKey = kBoneHandKey;
    swordTip.localOffset = Transform2D::Translation(Vec2(4.0f, 0.0f));
    swordTip.inheritMask = kSpineInheritAll;
    swordTip.hostLostPolicy = SpineHostLostPolicy::FreezeLastConfirmed;
    swordTip.hostGeneration = 1u;
    SpineAttachmentBinding rejected = swordTip;
    rejected.hostGeneration = 2u;
    CHECK(bridge.BindBoneAttachment(hero, rejected).Code() == ErrorCode::StaleLease);
    rejected = swordTip;
    rejected.hostLostPolicy = static_cast<SpineHostLostPolicy>(2u);
    CHECK(bridge.BindBoneAttachment(hero, rejected).Code() == ErrorCode::InvalidArgument);
    rejected = swordTip;
    rejected.inheritMask = 0x80u;
    CHECK(bridge.BindBoneAttachment(hero, rejected).Code() == ErrorCode::InvalidArgument);
    rejected = swordTip;
    for (uint32_t i = 0u; i < kMaxBoneAttachments; ++i) {
        rejected.bindingId = swordTip.bindingId + i;
        rejected.boneKey = 1000u + i;
        CHECK(bridge.BindBoneAttachment(hero, rejected).Code() == ErrorCode::NotFound);
    }
    CHECK(bridge.BindBoneAttachment(hero, swordTip).IsOk());
    CHECK(bridge.BindBoneAttachment(hero, swordTip).Code() == ErrorCode::DuplicateKey);

    // Unflipped host H at (100, 80) -> EXACT (140, 52) (spine.md §4 table).
    const Transform2D hostNormal = Transform2D::Translation(Vec2(100.0f, 80.0f));
    const Result<Transform2D> worldNormalRes = bridge.EvaluateBoneAttachment(hero, 100u, hostNormal, 1u);
    CHECK(worldNormalRes.IsOk());
    const Vec2 ptNormal = worldNormalRes.Value().Apply(Vec2(0.0f, 0.0f));
    CHECK(Approx(ptNormal.x, 140.0f) && Approx(ptNormal.y, 52.0f));

    // Horizontally mirrored host H_mirror at (100, 80), sx = -1 -> EXACT (60, 52).
    const Transform2D hostMirror = Transform2D(-1.0f, 0.0f, 100.0f, 0.0f, 1.0f, 80.0f);
    const Result<Transform2D> worldMirrorRes = bridge.EvaluateBoneAttachment(hero, 100u, hostMirror, 1u);
    CHECK(worldMirrorRes.IsOk());
    const Vec2 ptMirror = worldMirrorRes.Value().Apply(Vec2(0.0f, 0.0f));
    CHECK(Approx(ptMirror.x, 60.0f) && Approx(ptMirror.y, 52.0f));

    // Host generation mismatch under FreezeLastConfirmed returns frozen last confirmed matrix (60, 52).
    const Result<Transform2D> frozenRes = bridge.EvaluateBoneAttachment(hero, 100u, hostNormal, 2u);
    CHECK(frozenRes.IsOk());
    CHECK(Approx(frozenRes.Value().Apply(Vec2(0.0f, 0.0f)).x, 60.0f));

    // Selective inheritance rejects stripping shear from a sheared matrix.
    const Transform2D shearedBone(1.0f, 0.5f, 10.0f, 0.0f, 1.0f, 5.0f);
    const Result<Transform2D> shearStripRes =
        FilterBoneTransform(shearedBone, kSpineInheritTranslation | kSpineInheritRotation | kSpineInheritScale);
    CHECK(shearStripRes.IsErr() && shearStripRes.Code() == ErrorCode::InvalidArgument);

    // Detach preserving world position into singular new parent -> ErrorCode::SingularMatrix, binding stays intact!
    const Transform2D singularParent(0.0f, 0.0f, 10.0f, 0.0f, 1.0f, 20.0f);
    Transform2D detachedLocal{};
    const Result<void> badDetach =
        bridge.DetachBoneAttachment(hero, 100u, true, hostNormal, singularParent, detachedLocal);
    CHECK(badDetach.IsErr() && badDetach.Code() == ErrorCode::SingularMatrix);
    // Binding is still alive and evaluates cleanly!
    CHECK(bridge.EvaluateBoneAttachment(hero, 100u, hostNormal, 1u).IsOk());

    // Detach into valid new parent succeeds and satisfies newParent * detachedLocal == oldWorld!
    const Transform2D validNewParent = Transform2D::Translation(Vec2(50.0f, 20.0f));
    CHECK(bridge.DetachBoneAttachment(hero, 100u, true, hostNormal, validNewParent, detachedLocal).IsOk());
    const Vec2 recomposed = validNewParent.Compose(detachedLocal).Apply(Vec2(0.0f, 0.0f));
    CHECK(Approx(recomposed.x, 140.0f) && Approx(recomposed.y, 52.0f));

    // Rejected commands leave all slots available, including the original ID.
    SpineAttachmentBinding extra = swordTip;
    for (uint32_t i = 0u; i < kMaxBoneAttachments; ++i) {
        extra.bindingId = swordTip.bindingId + i;
        CHECK(bridge.BindBoneAttachment(hero, extra).IsOk());
    }
    ++extra.bindingId;
    CHECK(bridge.BindBoneAttachment(hero, extra).Code() == ErrorCode::OutOfCapacity);
    CHECK(bridge.DetachBoneAttachment(hero, 101u, false, hostNormal, validNewParent, detachedLocal).IsOk());
    extra.hostLostPolicy = SpineHostLostPolicy::StopEmitting;
    CHECK(bridge.BindBoneAttachment(hero, extra).IsOk());
    CHECK(bridge.EvaluateBoneAttachment(hero, 100u, hostMirror, 1u).IsOk());
    CHECK(bridge.EvaluateBoneAttachment(hero, extra.bindingId, hostNormal, 1u).IsOk());

    // A delayed old-host call must not overwrite the last confirmed mirror transform.
    CHECK(bridge.UpdateHostGeneration(hero, 2u).IsOk());
    for (uint32_t generation = 1u; generation <= 2u; ++generation) {
        const auto frozen = bridge.EvaluateBoneAttachment(hero, 100u, hostNormal, generation);
        CHECK(frozen.IsOk());
        const Vec2 tip = frozen.Value().Apply(Vec2(0.0f, 0.0f));
        CHECK(Approx(tip.x, 60.0f) && Approx(tip.y, 52.0f));
        CHECK(bridge.EvaluateBoneAttachment(hero, extra.bindingId, hostNormal, generation).Code() ==
              ErrorCode::StaleLease);
    }
    CHECK(bridge.EvaluateBoneAttachment(hero, 102u, hostNormal, 1u).Code() == ErrorCode::StaleLease);
    CHECK(bridge.DetachBoneAttachment(hero, extra.bindingId, false, hostNormal, validNewParent, detachedLocal).IsOk());
    CHECK(bridge.BindBoneAttachment(hero, extra).Code() == ErrorCode::StaleLease);
    extra.hostGeneration = 2u;
    CHECK(bridge.BindBoneAttachment(hero, extra).IsOk());
    CHECK(bridge.EvaluateBoneAttachment(hero, extra.bindingId, hostNormal, 2u).IsOk());

    CHECK(bridge.DestroyInstance(hero).IsOk());
    bridge.Shutdown();
    p03Bridge.Shutdown();
}

// ============================================================================
// T06: Dynamic DrawOrder Interleaving, Hidden Slot Policy & Clipping Isolation
// ============================================================================
void TestT06_InterleavingAndClipping(AllocatorContext alloc) noexcept {
    std::printf("[T06] Dynamic slot interleaving (weapon before hand), hidden slot policy & clip overflow isolation...\n");

    nova::spine::SpinePrivateBridge p03Bridge;
    CHECK(p03Bridge.Initialize(alloc, nova::spine::SpineBridgeConfig{}).IsOk());
    P03SpinePrivateAdapter adapter(&p03Bridge);
    SpineBridge2D bridge;
    CHECK(bridge.Initialize(alloc, &adapter).IsOk());

    Array<uint8_t> spn1Blob(alloc);
    CHECK(BuildSpn1Fixture(spn1Blob));
    FixedArray<nova::spine::Spn1DeclaredDependency, 2> deps{
        nova::spine::Spn1DeclaredDependency{kPage1TexGuid, 2u},
        nova::spine::Spn1DeclaredDependency{kPage2TexGuid, 2u},
    };
    FixedArray<rhi::TextureHandle, 2> pages{MakeTexHandle(10u), MakeTexHandle(11u)};
    SpineAssetLoadRequest loadReq{};
    loadReq.assetGuid = kHeroAssetGuid;
    loadReq.assetVersion = 1u;
    loadReq.spn1Bytes = spn1Blob.AsSpan();
    loadReq.hasNbl1Envelope = true;
    loadReq.declaredDependencies = deps.AsSpan();
    loadReq.pageTextures = pages.AsSpan();
    CHECK(bridge.LoadAsset(loadReq).IsOk());

    SpineInstanceCreateDesc descA{};
    descA.worldKey = PackWorld(1u, 1u);
    descA.assetGuid = kHeroAssetGuid;
    descA.creationOrder = 10u;
    const SpineInstanceHandle heroA = bridge.CreateInstance(descA).Value();

    SpineInstanceCreateDesc descB = descA;
    descB.creationOrder = 20u;
    const SpineInstanceHandle heroB = bridge.CreateInstance(descB).Value();

    // Reject external binding attempting to inherit internal skeleton clip (spine.md §5.2).
    SpineSlotInterleaveBinding illegalWeapon{};
    illegalWeapon.bindingId = 500u;
    illegalWeapon.slotKey = kSlotHandKey;
    illegalWeapon.side = SpineSlotSide::BeforeSlot;
    illegalWeapon.inheritSkeletonClip = true;
    CHECK(bridge.BindSlotInterleave(heroA, illegalWeapon).Code() == ErrorCode::InvalidArgument);

    // Bind weapon before hand(30) with followSlotVisibility = false.
    SpineSlotInterleaveBinding weapon{};
    weapon.bindingId = 501u;
    weapon.slotKey = kSlotHandKey;
    weapon.side = SpineSlotSide::BeforeSlot;
    weapon.sourceOrder = SpineStableSourceKey{10u, 1u, 0u};
    weapon.externalPayloadTag = 0x57454150u;
    weapon.followSlotVisibility = false;
    weapon.inheritSkeletonClip = false;
    CHECK(bridge.BindSlotInterleave(heroA, weapon).IsOk());

    // Frame 1: clip(10) -> body(20) -> hand(30) -> end(40) -> wing(50)
    // Expected: body(clipped) -> [INSERT: weapon] -> hand(clipped) -> wing(unclipped)
    CHECK(bridge.AdvanceInstance(heroA, 1u, 0.05f).IsOk());
    const SpineFrameSnapshot* snap1 = bridge.TryGetPublishedSnapshot(heroA);
    CHECK(snap1 != nullptr && snap1->orderedEntries.Size() == 4u);
    CHECK(snap1->orderedEntries[0].kind == SpineOrderedEntryKind::MeshSegment &&
          snap1->orderedEntries[0].slotKey == kSlotBodyKey &&
          snap1->segments[snap1->orderedEntries[0].segmentIndex].clipped);
    CHECK(snap1->orderedEntries[1].kind == SpineOrderedEntryKind::InterleaveMarker &&
          snap1->orderedEntries[1].interleaveBindingId == 501u);
    CHECK(snap1->orderedEntries[2].kind == SpineOrderedEntryKind::MeshSegment &&
          snap1->orderedEntries[2].slotKey == kSlotHandKey &&
          snap1->segments[snap1->orderedEntries[2].segmentIndex].clipped);
    CHECK(snap1->orderedEntries[3].kind == SpineOrderedEntryKind::MeshSegment &&
          snap1->orderedEntries[3].slotKey == kSlotWingKey &&
          !snap1->segments[snap1->orderedEntries[3].segmentIndex].clipped);

    // Frame 2: dynamic drawOrder moves hand(30) before body(20) -> [INSERT: weapon] -> hand(clip) -> body(clip) -> wing(unclip)
    FixedArray<uint32_t, 5> swappedOrder{kSlotClipKey, kSlotHandKey, kSlotBodyKey, kSlotEndKey, kSlotWingKey};
    CHECK(bridge.SetSlotDrawOrder(heroA, swappedOrder.AsSpan()).IsOk());
    CHECK(bridge.AdvanceInstance(heroA, 2u, 0.05f).IsOk());
    const SpineFrameSnapshot* snap2 = bridge.TryGetPublishedSnapshot(heroA);
    CHECK(snap2 != nullptr && snap2->orderedEntries.Size() == 4u);
    CHECK(snap2->orderedEntries[0].kind == SpineOrderedEntryKind::InterleaveMarker);
    CHECK(snap2->orderedEntries[1].kind == SpineOrderedEntryKind::MeshSegment &&
          snap2->orderedEntries[1].slotKey == kSlotHandKey);
    CHECK(snap2->orderedEntries[2].kind == SpineOrderedEntryKind::MeshSegment &&
          snap2->orderedEntries[2].slotKey == kSlotBodyKey);
    CHECK(snap2->orderedEntries[3].kind == SpineOrderedEntryKind::MeshSegment &&
          snap2->orderedEntries[3].slotKey == kSlotWingKey);

    // Frame 3: hiding hand(30) still keeps weapon when followSlotVisibility == false!
    CHECK(bridge.SetSlotVisible(heroA, kSlotHandKey, false).IsOk());
    CHECK(bridge.AdvanceInstance(heroA, 3u, 0.05f).IsOk());
    const SpineFrameSnapshot* snap3 = bridge.TryGetPublishedSnapshot(heroA);
    CHECK(snap3 != nullptr && snap3->orderedEntries.Size() == 3u);
    CHECK(snap3->orderedEntries[0].kind == SpineOrderedEntryKind::InterleaveMarker);

    // Frame 4: rebinding weapon with followSlotVisibility == true hides weapon when hand(30) is hidden!
    CHECK(bridge.UnbindSlotInterleave(heroA, 501u).IsOk());
    weapon.followSlotVisibility = true;
    CHECK(bridge.BindSlotInterleave(heroA, weapon).IsOk());
    CHECK(bridge.AdvanceInstance(heroA, 4u, 0.05f).IsOk());
    const SpineFrameSnapshot* snap4 = bridge.TryGetPublishedSnapshot(heroA);
    CHECK(snap4 != nullptr && snap4->orderedEntries.Size() == 2u);
    CHECK(snap4->orderedEntries[0].kind == SpineOrderedEntryKind::MeshSegment);

    // Clip polygon validation & upper bound arithmetic (spine.md §5.3).
    uint32_t maxV = 0u;
    uint32_t maxI = 0u;
    CHECK(EstimateClipUpperBounds(2u, 4u, /*isSingleConvex=*/true, maxV, maxI).IsOk());
    CHECK(maxV == 14u && maxI == 30u);

    FixedArray<Vec2, 4> bowtie{Vec2(0.0f, 0.0f), Vec2(10.0f, 10.0f), Vec2(10.0f, 0.0f), Vec2(0.0f, 10.0f)};
    CHECK(ValidateSimpleClipPolygon(bowtie.AsSpan()).Code() == ErrorCode::InvalidArgument);

    // Over-limit clipping on heroA MUST reject cleanly AND NOT leak clipping to heroB!
    CHECK(bridge.SetClipState(heroA, true, 8u, kSlotEndKey, /*forceOverflowForTest=*/true).IsOk());
    const Result<void> overflowRes = bridge.AdvanceInstance(heroA, 5u, 0.05f);
    CHECK(overflowRes.IsErr() && overflowRes.Code() == ErrorCode::OutOfCapacity);

    // heroB has clip disabled; after heroA failed clipping, heroB MUST evaluate cleanly with 0 clipped segments!
    CHECK(bridge.SetClipState(heroB, false, 4u, 0u, false).IsOk());
    CHECK(bridge.AdvanceInstance(heroB, 5u, 0.05f).IsOk());
    const SpineFrameSnapshot* snapB = bridge.TryGetPublishedSnapshot(heroB);
    CHECK(snapB != nullptr && snapB->segments.Size() == 3u);
    for (size_t i = 0u; i < snapB->segments.Size(); ++i) {
        CHECK(!snapB->segments[i].clipped);
    }

    CHECK(bridge.DestroyInstance(heroA).IsOk());
    CHECK(bridge.DestroyInstance(heroB).IsOk());
    bridge.Shutdown();
    p03Bridge.Shutdown();
}

// ============================================================================
// T07: Two-Color Tint & 4 Blend Modes Exact Pixel Verification (spine.md §6.4)
// ============================================================================
void TestT07_TwoColorTintAndBlends() noexcept {
    std::printf("[T07] Two-color tint & 4 blend modes exact pixel verification (spine.md §6.4)...\n");

    const SpineColor4f texPremul{0.30f, 0.15f, 0.05f, 0.50f};
    const SpineColor4f light{1.00f, 0.80f, 0.60f, 1.00f};
    const SpineColor4f dark{0.20f, 0.10f, 0.00f, 0.00f};
    const SpineColor4f bg{0.20f, 0.40f, 0.60f, 0.40f};

    const SpinePremulFragment frag =
        EvaluateTwoColorTint(texPremul, SpineAlphaEncoding::Premultiplied, light, dark, 0.50f);
    CHECK(Approx(frag.pr, 0.17f) && Approx(frag.pg, 0.0775f) && Approx(frag.pb, 0.015f) && Approx(frag.alpha, 0.25f));

    const SpineColor4f normalOut = CompositeSpineBlend(SpineBlendMode::Normal, frag, bg);
    CHECK(Approx(normalOut.r, 0.32f) && Approx(normalOut.g, 0.3775f) && Approx(normalOut.b, 0.465f) &&
          Approx(normalOut.a, 0.55f));

    const SpineColor4f addOut = CompositeSpineBlend(SpineBlendMode::Additive, frag, bg);
    CHECK(Approx(addOut.r, 0.37f) && Approx(addOut.g, 0.4775f) && Approx(addOut.b, 0.615f) &&
          Approx(addOut.a, 0.40f));

    const SpineColor4f mulOut = CompositeSpineBlend(SpineBlendMode::Multiply, frag, bg);
    CHECK(Approx(mulOut.r, 0.184f) && Approx(mulOut.g, 0.331f) && Approx(mulOut.b, 0.459f) &&
          Approx(mulOut.a, 0.55f));

    const SpineColor4f scrOut = CompositeSpineBlend(SpineBlendMode::Screen, frag, bg);
    CHECK(Approx(scrOut.r, 0.336f) && Approx(scrOut.g, 0.4465f) && Approx(scrOut.b, 0.606f) &&
          Approx(scrOut.a, 0.55f));

    // When O == 0, ALL 4 blend modes MUST preserve background unchanged (zero residual glow!).
    const SpinePremulFragment zeroFrag =
        EvaluateTwoColorTint(texPremul, SpineAlphaEncoding::Premultiplied, light, dark, 0.0f);
    for (uint8_t m = 0u; m < 4u; ++m) {
        const SpineColor4f out = CompositeSpineBlend(static_cast<SpineBlendMode>(m), zeroFrag, bg);
        CHECK(Approx(out.r, bg.r) && Approx(out.g, bg.g) && Approx(out.b, bg.b) && Approx(out.a, bg.a));
    }

    // Dark-tint Unorm8x4 alpha byte strictly 0.
    const SpineDarkColor2D packedDark = PackDarkColorRGBA8(0.20f, 0.10f, 0.00f);
    CHECK(render::UnpackColorA(packedDark.darkRGBA) == 0u);
    CHECK(render::UnpackColorR(packedDark.darkRGBA) == 51u);
}

// ============================================================================
// T08: Single Pose Per Frame Across Dual Cameras + UI Mirror + P05 Time + P11
// ============================================================================
void TestT08_SinglePoseMultiCameraAndP05Time(AllocatorContext alloc) noexcept {
    std::printf("[T08] Single pose per frame shared across cameras/mirror, P05 World/UI pause & P11 Graphics2D...\n");

    nova::spine::SpinePrivateBridge p03Bridge;
    CHECK(p03Bridge.Initialize(alloc, nova::spine::SpineBridgeConfig{}).IsOk());
    P03SpinePrivateAdapter adapter(&p03Bridge);
    SpineBridge2D bridge;
    CHECK(bridge.Initialize(alloc, &adapter).IsOk());

    Array<uint8_t> spn1Blob(alloc);
    CHECK(BuildSpn1Fixture(spn1Blob));
    FixedArray<nova::spine::Spn1DeclaredDependency, 2> deps{
        nova::spine::Spn1DeclaredDependency{kPage1TexGuid, 2u},
        nova::spine::Spn1DeclaredDependency{kPage2TexGuid, 2u},
    };
    FixedArray<rhi::TextureHandle, 2> pages{MakeTexHandle(10u), MakeTexHandle(11u)};
    SpineAssetLoadRequest loadReq{};
    loadReq.assetGuid = kHeroAssetGuid;
    loadReq.assetVersion = 1u;
    loadReq.spn1Bytes = spn1Blob.AsSpan();
    loadReq.hasNbl1Envelope = true;
    loadReq.declaredDependencies = deps.AsSpan();
    loadReq.pageTextures = pages.AsSpan();
    CHECK(bridge.LoadAsset(loadReq).IsOk());

    // Hero A (WorldPresentation) + Hero B (UiUnscaled) share the same skeleton asset.
    SpineInstanceCreateDesc descWorld{};
    descWorld.worldKey = PackWorld(1u, 1u);
    descWorld.assetGuid = kHeroAssetGuid;
    descWorld.creationOrder = 10u;
    descWorld.clockDomain = SpineClockDomain::WorldPresentation;
    const SpineInstanceHandle heroWorld = bridge.CreateInstance(descWorld).Value();

    SpineInstanceCreateDesc descUi = descWorld;
    descUi.creationOrder = 20u;
    descUi.clockDomain = SpineClockDomain::UiUnscaled;
    const SpineInstanceHandle heroUi = bridge.CreateInstance(descUi).Value();

    CHECK(bridge.SetAnimation(heroWorld, 0u, kAnimSequence, true).IsOk());
    CHECK(bridge.SetAnimation(heroUi, 0u, kAnimSequence, true).IsOk());

    // Drive with real P05 WorldClockController!
    nova::presentation::time::WorldClockController clock;
    nova::presentation::time::WorldClockConfig clockCfg{};
    clockCfg.worldKey = descWorld.worldKey;
    CHECK(clock.Initialize(clockCfg).IsOk());

    // Frame 1: 0.05s running -> both advance once (1 eval each).
    CHECK(clock.BeginRealtimeFrame(0.05).IsOk());
    const auto obs1 = clock.FinishFixedBatchAndEnterUpdate(true);
    CHECK(bridge.AdvanceInstanceFromTimeObservation(heroWorld, obs1).IsOk());
    CHECK(bridge.AdvanceInstanceFromTimeObservation(heroUi, obs1).IsOk());
    CHECK(bridge.QueryDiagnostics().totalPoseEvaluations == 2u);

    // Calling AdvanceInstance again for the SAME advanceSeq does NOT re-evaluate!
    CHECK(bridge.AdvanceInstanceFromTimeObservation(heroWorld, obs1).IsOk());
    CHECK(bridge.QueryDiagnostics().totalPoseEvaluations == 2u);

    // Extract HeroWorld into 3 viewports (Main Camera, Secondary Camera, Mirrored UI Preview).
    SpineViewportDrawList dlCam1(alloc);
    SpineViewportDrawList dlCam2(alloc);
    SpineViewportDrawList dlMirror(alloc);

    SpineViewportExtractParams pCam1{};
    pCam1.viewportId = 1u;
    pCam1.hostToTarget = Transform2D::Translation(Vec2(100.0f, 80.0f));
    pCam1.parentOpacity = 1.0f;
    CHECK(bridge.ExtractForViewport(heroWorld, pCam1, dlCam1).IsOk());

    SpineViewportExtractParams pCam2 = pCam1;
    pCam2.viewportId = 2u;
    pCam2.hostToTarget = Transform2D::Translation(Vec2(300.0f, 80.0f));
    CHECK(bridge.ExtractForViewport(heroWorld, pCam2, dlCam2).IsOk());

    SpineViewportExtractParams pMirror = pCam1;
    pMirror.viewportId = 3u;
    pMirror.canvasId = 2u;
    pMirror.hostToTarget = Transform2D(-1.0f, 0.0f, 200.0f, 0.0f, 1.0f, 120.0f); // Reflected!
    pMirror.parentOpacity = 0.5f;
    pMirror.flipWindingOnReflection = true;
    pMirror.doubleSidedPipeline = false;
    CHECK(bridge.ExtractForViewport(heroWorld, pMirror, dlMirror).IsOk());

    // All 3 viewports share the EXACT same poseVersion & advanceSeq with ZERO additional pose evals!
    CHECK(dlCam1.sourcePoseVersion == dlCam2.sourcePoseVersion);
    CHECK(dlCam1.sourcePoseVersion == dlMirror.sourcePoseVersion);
    CHECK(bridge.QueryDiagnostics().totalPoseEvaluations == 2u);
    CHECK(bridge.QueryDiagnostics().totalViewportExtractions == 3u);
    CHECK(!dlCam1.windingFlipped && dlMirror.windingFlipped);
    // Parent opacity modulated mirror alpha without mutating shared snapshot!
    CHECK(render::UnpackColorA(dlMirror.vertices[0].colorRGBA) < render::UnpackColorA(dlCam1.vertices[0].colorRGBA));
    CHECK(render::UnpackColorA(bridge.TryGetPublishedSnapshot(heroWorld)->vertices[0].colorRGBA) ==
          render::UnpackColorA(dlCam1.vertices[0].colorRGBA));

    // Double-sided pipeline + reflected host MUST NOT also flip indices (spine.md §5.1).
    pMirror.doubleSidedPipeline = true;
    CHECK(bridge.ExtractForViewport(heroWorld, pMirror, dlMirror).IsOk());
    CHECK(!dlMirror.windingFlipped);

    // Frame 2: World manually paused -> HeroWorld receives dt=0 (stays on Page 0), HeroUi advances 0.20s (switches to Page 1)!
    clock.SetManualPaused(true);
    CHECK(clock.BeginRealtimeFrame(0.20).IsOk());
    const auto obsPaused = clock.FinishFixedBatchAndEnterUpdate(true);
    CHECK(obsPaused.worldPaused);
    CHECK(obsPaused.visualDeltaUnits == 0);
    CHECK(obsPaused.uiUnscaledDeltaUnits > 0);
    CHECK(bridge.AdvanceInstanceFromTimeObservation(heroWorld, obsPaused).IsOk());
    CHECK(bridge.AdvanceInstanceFromTimeObservation(heroUi, obsPaused).IsOk());
    CHECK(bridge.TryGetPublishedSnapshot(heroWorld)->segments[0].pageIndex == 0u);
    CHECK(bridge.TryGetPublishedSnapshot(heroUi)->segments[0].pageIndex == 1u);

    // Redraw-only observation causes ZERO additional pose evaluations.
    const uint64_t evalsBeforeRedraw = bridge.QueryDiagnostics().totalPoseEvaluations;
    const auto obsRedraw = clock.BeginRedrawOnly();
    CHECK(bridge.AdvanceInstanceFromTimeObservation(heroWorld, obsRedraw).IsOk());
    CHECK(bridge.AdvanceInstanceFromTimeObservation(heroUi, obsRedraw).IsOk());
    CHECK(bridge.QueryDiagnostics().totalPoseEvaluations == evalsBeforeRedraw);

    // Submit dlCam1 to real P11 Graphics2D: test BOTH P11 ReserveMultiSegment frame-limit rollback
    // AND caller budget rejection -> ZERO half-character submitted!
    render::Graphics2D g2d;
    CHECK(g2d.Initialize(alloc).IsOk());
    g2d.BeginFrame();
    const rhi::RenderPipelineHandle singlePipe = MakePipeHandle(1u);
    const rhi::RenderPipelineHandle twoColorPipe = MakePipeHandle(2u);
    const rhi::SamplerHandle sampler = MakeSamplerHandle(1u);

    render::Graphics2DFrameLimits tightLimits{};
    tightLimits.maxMeshes = 2u; // Hero has 3 chunks -> P11 ReserveMultiSegment MUST reject atomically!
    g2d.SetFrameLimits(tightLimits);
    const Result<uint32_t> tightSub =
        bridge.SubmitViewportDrawListToGraphics2D(dlCam1, g2d, singlePipe, twoColorPipe, sampler, 16u);
    CHECK(tightSub.IsErr() && tightSub.Code() == ErrorCode::OutOfCapacity);
    CHECK(g2d.Items().Size() == 0u);

    g2d.SetFrameLimits(render::Graphics2DFrameLimits{});
    const Result<uint32_t> badSub =
        bridge.SubmitViewportDrawListToGraphics2D(dlCam1, g2d, singlePipe, twoColorPipe, sampler, /*budget=*/2u);
    CHECK(badSub.IsErr() && badSub.Code() == ErrorCode::OutOfCapacity);
    CHECK(g2d.Items().Size() == 0u);

    const Result<uint32_t> okSub =
        bridge.SubmitViewportDrawListToGraphics2D(dlCam1, g2d, singlePipe, twoColorPipe, sampler, 16u);
    CHECK(okSub.IsOk() && okSub.Value() == 3u);
    CHECK(g2d.Items().Size() == 3u);

    CHECK(bridge.DestroyInstance(heroWorld).IsOk());
    CHECK(bridge.DestroyInstance(heroUi).IsOk());
    bridge.Shutdown();
    p03Bridge.Shutdown();
}

// ============================================================================
// T09: Working-Copy Isolation (Spine 4.2 Sequence), Stale Async & Slot Reuse
// ============================================================================
void TestT09_SequenceWorkingCopyIsolationAndSlotReuse(AllocatorContext alloc) noexcept {
    std::printf("[T09] V15 Working-copy isolation (Spine 4.2 Sequence), unverified-parallel reject & slot reuse...\n");

    nova::spine::SpinePrivateBridge p03Bridge;
    nova::spine::SpineBridgeConfig p03Cfg{};
    p03Cfg.maxWorkingDomains = 2u;
    p03Cfg.isolationPolicy = nova::spine::SpineSequenceIsolationPolicy::IsolatedWorkingCopies;
    CHECK(p03Bridge.Initialize(alloc, p03Cfg).IsOk());

    P03SpinePrivateAdapter adapter(&p03Bridge);
    SpineBridge2D bridge;
    CHECK(bridge.Initialize(alloc, &adapter).IsOk());

    Array<uint8_t> spn1Blob(alloc);
    CHECK(BuildSpn1Fixture(spn1Blob));
    FixedArray<nova::spine::Spn1DeclaredDependency, 2> deps{
        nova::spine::Spn1DeclaredDependency{kPage1TexGuid, 2u},
        nova::spine::Spn1DeclaredDependency{kPage2TexGuid, 2u},
    };
    FixedArray<rhi::TextureHandle, 2> pages{MakeTexHandle(10u), MakeTexHandle(11u)};
    SpineAssetLoadRequest loadReq{};
    loadReq.assetGuid = kHeroAssetGuid;
    loadReq.assetVersion = 1u;
    loadReq.spn1Bytes = spn1Blob.AsSpan();
    loadReq.hasNbl1Envelope = true;
    loadReq.declaredDependencies = deps.AsSpan();
    loadReq.pageTextures = pages.AsSpan();
    CHECK(bridge.LoadAsset(loadReq).IsOk());

    // 1. Serial reference: A at 0.05s (Page 0, UV u=[0,0.5]), B at 0.25s (Page 1, UV u=[0.5,1.0]).
    SpineInstanceCreateDesc desc{};
    desc.worldKey = PackWorld(1u, 1u);
    desc.assetGuid = kHeroAssetGuid;
    desc.creationOrder = 1u;
    const SpineInstanceHandle serialA = bridge.CreateInstance(desc).Value();
    desc.creationOrder = 2u;
    const SpineInstanceHandle serialB = bridge.CreateInstance(desc).Value();
    CHECK(bridge.SetAnimation(serialA, 0u, kAnimSequence, true).IsOk());
    CHECK(bridge.SetAnimation(serialB, 0u, kAnimSequence, true).IsOk());
    CHECK(bridge.AdvanceInstance(serialA, 1u, 0.05f).IsOk());
    CHECK(bridge.AdvanceInstance(serialB, 1u, 0.25f).IsOk());

    const SpineFrameSnapshot* refA = bridge.TryGetPublishedSnapshot(serialA);
    const SpineFrameSnapshot* refB = bridge.TryGetPublishedSnapshot(serialB);
    auto checkSegURange = [](const SpineFrameSnapshot* snap, uint32_t expectedPage, float expMinU, float expMaxU) {
        CHECK(snap != nullptr && !snap->segments.IsEmpty());
        const auto& seg = snap->segments[0];
        CHECK(seg.pageIndex == expectedPage && seg.vertexCount > 0u);
        float minU = 10.0f;
        float maxU = -10.0f;
        for (uint32_t k = 0u; k < seg.vertexCount; ++k) {
            const float u = snap->vertices[seg.firstVertex + k].u;
            if (u < minU) minU = u;
            if (u > maxU) maxU = u;
        }
        CHECK(Approx(minU, expMinU) && Approx(maxU, expMaxU));
    };
    checkSegURange(refA, 0u, 0.0f, 0.5f);
    checkSegURange(refB, 1u, 0.5f, 1.0f);

    // 2. Concurrent interleaved evaluation:
    //    Begin(parA, Page 0) -> Begin(parB, Page 1) -> Finish(parB) -> Finish(parA)!
    desc.creationOrder = 3u;
    const SpineInstanceHandle parA = bridge.CreateInstance(desc).Value();
    desc.creationOrder = 4u;
    const SpineInstanceHandle parB = bridge.CreateInstance(desc).Value();
    desc.creationOrder = 5u;
    const SpineInstanceHandle parC = bridge.CreateInstance(desc).Value();
    CHECK(bridge.SetAnimation(parA, 0u, kAnimSequence, true).IsOk());
    CHECK(bridge.SetAnimation(parB, 0u, kAnimSequence, true).IsOk());
    CHECK(bridge.SetAnimation(parC, 0u, kAnimSequence, true).IsOk());

    const Result<SpineAsyncEvalJob> jobARes = bridge.PrepareAsyncEvalJob(parA, 1u, 0.05f);
    const Result<SpineAsyncEvalJob> jobBRes = bridge.PrepareAsyncEvalJob(parB, 1u, 0.25f);
    CHECK(jobARes.IsOk() && jobBRes.IsOk());
    const SpineAsyncEvalJob jobA = jobARes.Value();
    const SpineAsyncEvalJob jobB = jobBRes.Value();

    // Distinct working-copy attachment addresses MUST be proven!
    CHECK(jobA.workingAttachmentAddressTag != 0u && jobB.workingAttachmentAddressTag != 0u);
    CHECK(jobA.workingAttachmentAddressTag != jobB.workingAttachmentAddressTag);

    // 3rd concurrent job when only 2 working domains exist MUST fail with OutOfCapacity (never share copy!).
    const Result<SpineAsyncEvalJob> jobCRes = bridge.PrepareAsyncEvalJob(parC, 1u, 0.05f);
    CHECK(jobCRes.IsErr() && jobCRes.Code() == ErrorCode::OutOfCapacity);
    CHECK(bridge.QueryDiagnostics().workingDomainWaitCount == 1u);

    // Interleave completion order: execute & commit B BEFORE A!
    SpineAsyncEvalResult resB(alloc);
    SpineAsyncEvalResult resA(alloc);
    CHECK(bridge.ExecuteAsyncEvalJob(jobB, resB).IsOk());
    CHECK(bridge.ExecuteAsyncEvalJob(jobA, resA).IsOk());
    CHECK(bridge.CommitAsyncEvalResult(std::move(resB)).Value() == true);
    CHECK(bridge.CommitAsyncEvalResult(std::move(resA)).Value() == true);

    const SpineFrameSnapshot* gotA = bridge.TryGetPublishedSnapshot(parA);
    const SpineFrameSnapshot* gotB = bridge.TryGetPublishedSnapshot(parB);
    CHECK(gotA->segments.Size() == refA->segments.Size());
    CHECK(gotA->segments[0].pageIndex == refA->segments[0].pageIndex);
    CHECK(gotA->vertices.Size() == refA->vertices.Size());
    for (size_t i = 0u; i < gotA->vertices.Size(); ++i) {
        CHECK(Approx(gotA->vertices[i].x, refA->vertices[i].x));
        CHECK(Approx(gotA->vertices[i].y, refA->vertices[i].y));
        CHECK(Approx(gotA->vertices[i].u, refA->vertices[i].u));
        CHECK(Approx(gotA->vertices[i].v, refA->vertices[i].v));
    }
    CHECK(gotB->segments[0].pageIndex == refB->segments[0].pageIndex);
    for (size_t i = 0u; i < gotB->vertices.Size(); ++i) {
        CHECK(Approx(gotB->vertices[i].u, refB->vertices[i].u));
        CHECK(Approx(gotB->vertices[i].v, refB->vertices[i].v));
    }
    CHECK(p03Bridge.WorkingDomainStats().detectedAliasingViolations == 0u);
    CHECK(p03Bridge.WorkingDomainStats().activeDomainLeases == 0u);

    // 3. Destroy + slot reuse + late async eval result -> dropped without touching new occupant!
    const Result<SpineAsyncEvalJob> lateJobRes = bridge.PrepareAsyncEvalJob(parA, 2u, 0.10f);
    CHECK(lateJobRes.IsOk());
    SpineAsyncEvalResult lateResult(alloc);
    CHECK(bridge.ExecuteAsyncEvalJob(lateJobRes.Value(), lateResult).IsOk());

    const uint32_t oldSlotIdx = parA.slotIndex;
    const uint32_t oldGen = parA.generation;
    CHECK(bridge.DestroyInstance(parA).IsOk());

    // Immediately create a new instance reusing the exact same slot index with generation + 1!
    const SpineInstanceHandle reused = bridge.CreateInstance(desc).Value();
    CHECK(reused.slotIndex == oldSlotIdx);
    CHECK(reused.generation != oldGen);
    CHECK(!bridge.IsInstanceAlive(parA));

    // Deliver late async result for destroyed parA -> MUST drop cleanly and leave reused untouched!
    const Result<bool> commitLate = bridge.CommitAsyncEvalResult(std::move(lateResult));
    CHECK(commitLate.IsOk() && commitLate.Value() == false);
    CHECK(bridge.QueryDiagnostics().staleAsyncResultsDropped == 1u);
    CHECK(bridge.TryGetPublishedSnapshot(reused) == nullptr);

    // Clean up all instances & asset -> leases return strictly to 0!
    CHECK(bridge.DestroyInstance(serialA).IsOk());
    CHECK(bridge.DestroyInstance(serialB).IsOk());
    CHECK(bridge.DestroyInstance(parB).IsOk());
    CHECK(bridge.DestroyInstance(parC).IsOk());
    CHECK(bridge.DestroyInstance(reused).IsOk());
    CHECK(bridge.UnloadAsset(kHeroAssetGuid).IsOk());
    CHECK(bridge.QueryDiagnostics().activeAssetLeaseCount == 0u);
    CHECK(bridge.QueryDiagnostics().activePageLeaseCount == 0u);
    bridge.Shutdown();

    // 4. Unverified working-copy isolation FORBIDS parallel evaluation!
    P03SpinePrivateAdapter unverifiedAdapter(&p03Bridge, false, /*forceDisableParallelIsolationForTest=*/true);
    SpineBridge2D unverifiedBridge;
    CHECK(unverifiedBridge.Initialize(alloc, &unverifiedAdapter).IsOk());
    CHECK(!unverifiedBridge.QueryCapabilities().verifiedWorkingCopyIsolation);
    CHECK(unverifiedBridge.LoadAsset(loadReq).IsOk());
    const SpineInstanceHandle instU = unverifiedBridge.CreateInstance(desc).Value();
    const Result<SpineAsyncEvalJob> deniedPar = unverifiedBridge.PrepareAsyncEvalJob(instU, 1u, 0.05f);
    CHECK(deniedPar.IsErr() && deniedPar.Code() == ErrorCode::UnsupportedPlatform);
    CHECK(unverifiedBridge.DestroyInstance(instU).IsOk());
    unverifiedBridge.Shutdown();
    p03Bridge.Shutdown();
}

// ============================================================================
// T10: V06 Dual-Hero Crossing, Tie-Break, Out-Of-Order & sortAtRoot Promotion
// ============================================================================
enum HeroPartTag : uint64_t {
    kAC = 1,
    kAT = 2,
    kAW = 3,
    kAH = 4,
    kG = 5,
    kBC = 6,
    kBT = 7,
    kBW = 8,
    kBH = 9,
};

void BuildV06Scene(Array<SpineSortNodeDesc>& nodes, float ay, float by, bool promoteBC, bool includeGrass,
                   bool reverseSubmissionOrder) noexcept {
    nodes.Clear();
    // Node IDs: 100=HeroA group, 101=AC cloak subgroup, 102=ABody subgroup,
    //           200=HeroB group, 201=BC cloak subgroup, 202=BBody subgroup,
    //           300=Grass G leaf, 110..113=A leaves, 210..213=B leaves.
    auto add = [&](SpineSortNodeDesc n) { (void)nodes.TryPushBack(n); };

    // Hero A (creation 10, layer 2, order 0, anchor Y = ay)
    add(SpineSortNodeDesc{100u, 0u, SpineSortNodeKind::Group, SpineSortMode::NormalPainterOrder, Vec2(0, 1),
                          Vec2(0, ay), 0.0f, 2, 0, SpineStableSourceKey{10u, 0u, 0u}, true, false, true, 0u});
    add(SpineSortNodeDesc{101u, 100u, SpineSortNodeKind::Group, SpineSortMode::NormalPainterOrder, Vec2(0, 1),
                          Vec2(0, ay), 0.0f, 2, -1, SpineStableSourceKey{10u, 1u, 0u}, true, false, true, 0u});
    add(SpineSortNodeDesc{110u, 101u, SpineSortNodeKind::Leaf, SpineSortNodeKind::Leaf == SpineSortNodeKind::Group ? SpineSortMode::NormalPainterOrder : SpineSortMode::NormalPainterOrder,
                          Vec2(0, 1), Vec2(0, ay), 0.0f, 2, 0, SpineStableSourceKey{10u, 1u, 1u}, true, false, true, kAC});
    add(SpineSortNodeDesc{102u, 100u, SpineSortNodeKind::Group, SpineSortMode::NormalPainterOrder, Vec2(0, 1),
                          Vec2(0, ay), 0.0f, 2, 0, SpineStableSourceKey{10u, 2u, 0u}, true, false, true, 0u});
    add(SpineSortNodeDesc{111u, 102u, SpineSortNodeKind::Leaf, SpineSortMode::NormalPainterOrder, Vec2(0, 1),
                          Vec2(0, ay), 0.0f, 2, 0, SpineStableSourceKey{10u, 2u, 1u}, true, false, true, kAT});
    add(SpineSortNodeDesc{112u, 102u, SpineSortNodeKind::Leaf, SpineSortMode::NormalPainterOrder, Vec2(0, 1),
                          Vec2(0, ay), 0.0f, 2, 0, SpineStableSourceKey{10u, 2u, 2u}, true, false, true, kAW});
    add(SpineSortNodeDesc{113u, 102u, SpineSortNodeKind::Leaf, SpineSortMode::NormalPainterOrder, Vec2(0, 1),
                          Vec2(0, ay), 0.0f, 2, 0, SpineStableSourceKey{10u, 2u, 3u}, true, false, true, kAH});

    // Hero B (creation 20, layer 2, order 0, anchor Y = by)
    add(SpineSortNodeDesc{200u, 0u, SpineSortNodeKind::Group, SpineSortMode::NormalPainterOrder, Vec2(0, 1),
                          Vec2(0, by), 0.0f, 2, 0, SpineStableSourceKey{20u, 0u, 0u}, true, false, true, 0u});
    add(SpineSortNodeDesc{201u, 200u, SpineSortNodeKind::Group, SpineSortMode::NormalPainterOrder, Vec2(0, 1),
                          Vec2(0, by), 0.0f, 2, -1, SpineStableSourceKey{20u, 1u, 0u}, true, promoteBC, true, 0u});
    add(SpineSortNodeDesc{210u, 201u, SpineSortNodeKind::Leaf, SpineSortMode::NormalPainterOrder, Vec2(0, 1),
                          Vec2(0, by), 0.0f, 2, 0, SpineStableSourceKey{20u, 1u, 1u}, true, false, true, kBC});
    add(SpineSortNodeDesc{202u, 200u, SpineSortNodeKind::Group, SpineSortMode::NormalPainterOrder, Vec2(0, 1),
                          Vec2(0, by), 0.0f, 2, 0, SpineStableSourceKey{20u, 2u, 0u}, true, false, true, 0u});
    add(SpineSortNodeDesc{211u, 202u, SpineSortNodeKind::Leaf, SpineSortMode::NormalPainterOrder, Vec2(0, 1),
                          Vec2(0, by), 0.0f, 2, 0, SpineStableSourceKey{20u, 2u, 1u}, true, false, true, kBT});
    add(SpineSortNodeDesc{212u, 202u, SpineSortNodeKind::Leaf, SpineSortMode::NormalPainterOrder, Vec2(0, 1),
                          Vec2(0, by), 0.0f, 2, 0, SpineStableSourceKey{20u, 2u, 2u}, true, false, true, kBW});
    add(SpineSortNodeDesc{213u, 202u, SpineSortNodeKind::Leaf, SpineSortMode::NormalPainterOrder, Vec2(0, 1),
                          Vec2(0, by), 0.0f, 2, 0, SpineStableSourceKey{20u, 2u, 3u}, true, false, true, kBH});

    // Grass G (creation 30, layer 2, order 0, Y = 110)
    if (includeGrass) {
        add(SpineSortNodeDesc{300u, 0u, SpineSortNodeKind::Leaf, SpineSortMode::NormalPainterOrder, Vec2(0, 1),
                              Vec2(0, 110.0f), 0.0f, 2, 0, SpineStableSourceKey{30u, 0u, 0u}, true, false, true, kG});
    }

    if (reverseSubmissionOrder) {
        for (size_t i = 0u; i < nodes.Size() / 2u; ++i) {
            const SpineSortNodeDesc tmp = nodes[i];
            nodes[i] = nodes[nodes.Size() - 1u - i];
            nodes[nodes.Size() - 1u - i] = tmp;
        }
    }
}

void CheckSequence(Span<const SpineResolvedDrawOrderItem> got, Span<const uint64_t> expected) noexcept {
    CHECK(got.Size() == expected.Size());
    for (size_t i = 0u; i < got.Size() && i < expected.Size(); ++i) {
        CHECK(got[i].payloadTag == expected[i]);
        CHECK(got[i].sequenceNumber == static_cast<uint32_t>(i + 1u));
    }
}

void TestT10_V06DualHeroSorting(AllocatorContext alloc) noexcept {
    std::printf("[T10] V06 dual-hero crossing, tie-break, out-of-order returns & sortAtRoot (order-mask.md §3)...\n");

    SpineSortingDomain domain(alloc);
    CHECK(domain.Reserve(32u).IsOk());
    Array<SpineSortNodeDesc> nodes(alloc);
    CHECK(nodes.Reserve(32u));
    Array<SpineResolvedDrawOrderItem> out(alloc);
    CHECK(out.Reserve(32u));

    // Row 1: A.y = 100, B.y = 120 -> AC AT AW AH · G · BC BT BW BH (AW=3, AH=4)
    BuildV06Scene(nodes, 100.0f, 120.0f, false, true, false);
    CHECK(domain.Resolve(SpineSortMode::AxialProjection, Vec2(0.0f, 1.0f), nodes.AsSpan(), out).IsOk());
    const uint64_t exp1[9] = {kAC, kAT, kAW, kAH, kG, kBC, kBT, kBW, kBH};
    CheckSequence(out.AsSpan(), Span<const uint64_t>(exp1, 9u));

    // Out-of-order (reversed worker return order) yields BIT-IDENTICAL draw order!
    BuildV06Scene(nodes, 100.0f, 120.0f, false, true, true);
    CHECK(domain.Resolve(SpineSortMode::AxialProjection, Vec2(0.0f, 1.0f), nodes.AsSpan(), out).IsOk());
    CheckSequence(out.AsSpan(), Span<const uint64_t>(exp1, 9u));

    // Culling G shifts BC rank from 6 to 5 while keeping BC's sourceOrder identical!
    const SpineStableSourceKey bcSourceWithG = out[5].sortKey.sourceOrder;
    BuildV06Scene(nodes, 100.0f, 120.0f, false, false, false);
    CHECK(domain.Resolve(SpineSortMode::AxialProjection, Vec2(0.0f, 1.0f), nodes.AsSpan(), out).IsOk());
    const uint64_t expNoG[8] = {kAC, kAT, kAW, kAH, kBC, kBT, kBW, kBH};
    CheckSequence(out.AsSpan(), Span<const uint64_t>(expNoG, 8u));
    CHECK(out[4].sortKey.sourceOrder == bcSourceWithG);

    // Row 2: A.y = 120, B.y = 100 -> BC BT BW BH · G · AC AT AW AH
    BuildV06Scene(nodes, 120.0f, 100.0f, false, true, false);
    CHECK(domain.Resolve(SpineSortMode::AxialProjection, Vec2(0.0f, 1.0f), nodes.AsSpan(), out).IsOk());
    const uint64_t exp2[9] = {kBC, kBT, kBW, kBH, kG, kAC, kAT, kAW, kAH};
    CheckSequence(out.AsSpan(), Span<const uint64_t>(exp2, 9u));

    // Row 3: A.y = 110, B.y = 110 (tie-break by creationOrder 10, 20, 30) -> AC AT AW AH · BC BT BW BH · G
    BuildV06Scene(nodes, 110.0f, 110.0f, false, true, true);
    CHECK(domain.Resolve(SpineSortMode::AxialProjection, Vec2(0.0f, 1.0f), nodes.AsSpan(), out).IsOk());
    const uint64_t exp3[9] = {kAC, kAT, kAW, kAH, kBC, kBT, kBW, kBH, kG};
    CheckSequence(out.AsSpan(), Span<const uint64_t>(exp3, 9u));

    // Row 4: BC promoted sortAtRoot (order -1) -> BC · AC AT AW AH · BT BW BH · G
    BuildV06Scene(nodes, 110.0f, 110.0f, true, true, true);
    CHECK(domain.Resolve(SpineSortMode::AxialProjection, Vec2(0.0f, 1.0f), nodes.AsSpan(), out).IsOk());
    const uint64_t exp4[9] = {kBC, kAC, kAT, kAW, kAH, kBT, kBW, kBH, kG};
    CheckSequence(out.AsSpan(), Span<const uint64_t>(exp4, 9u));

    // Premultiplied overlap pixel check (order-mask.md §3):
    // Red (0.5, 0, 0, 0.5) & Blue (0, 0, 0.5, 0.5) over transparent black:
    // Row 1 (AT first, BT on top): (0.25, 0, 0.5, 0.75)
    // Row 2 (BT first, AT on top): (0.5, 0, 0.25, 0.75)
    const SpinePremulFragment red{0.5f, 0.0f, 0.0f, 0.5f};
    const SpinePremulFragment blue{0.0f, 0.0f, 0.5f, 0.5f};
    const SpineColor4f clearBg{0.0f, 0.0f, 0.0f, 0.0f};
    const SpineColor4f row1Px =
        CompositeSpineBlend(SpineBlendMode::Normal, blue, CompositeSpineBlend(SpineBlendMode::Normal, red, clearBg));
    CHECK(Approx(row1Px.r, 0.25f) && Approx(row1Px.g, 0.0f) && Approx(row1Px.b, 0.5f) && Approx(row1Px.a, 0.75f));
    const SpineColor4f row2Px =
        CompositeSpineBlend(SpineBlendMode::Normal, red, CompositeSpineBlend(SpineBlendMode::Normal, blue, clearBg));
    CHECK(Approx(row2Px.r, 0.5f) && Approx(row2Px.g, 0.0f) && Approx(row2Px.b, 0.25f) && Approx(row2Px.a, 0.75f));

    // Cycle in sorting group parent chain MUST be rejected with CyclicDependency.
    nodes.Clear();
    (void)nodes.TryPushBack(SpineSortNodeDesc{1u, 2u, SpineSortNodeKind::Group, SpineSortMode::NormalPainterOrder,
                                              Vec2(0, 1), Vec2{}, 0.0f, 0, 0, SpineStableSourceKey{1u, 0u, 0u}, true,
                                              false, true, 0u});
    (void)nodes.TryPushBack(SpineSortNodeDesc{2u, 1u, SpineSortNodeKind::Group, SpineSortMode::NormalPainterOrder,
                                              Vec2(0, 1), Vec2{}, 0.0f, 0, 0, SpineStableSourceKey{2u, 0u, 0u}, true,
                                              false, true, 0u});
    CHECK(domain.Resolve(SpineSortMode::NormalPainterOrder, Vec2(0, 1), nodes.AsSpan(), out).Code() ==
          ErrorCode::CyclicDependency);
}

// ============================================================================
// T11: Verifier Audit Regressions (#120)
//   1. ReloadAsset unitsToPixels guard + 1-page->2-page lease accounting & retired handle release
//   2. SpineBlendMode::Screen -> render::BlendMode2D::Screen mapping
//   3. ApplyOutfit clearing omitted prior slot overrides in P03
//   4. CommitAsyncEvalResult validation parity & SubmitViewportDrawListToGraphics2D index rebase guard
// ============================================================================
void TestT11_VerifierAuditRegressions(AllocatorContext alloc) noexcept {
    std::printf("[T11] Verifier audit regressions (#120: reload leases/retired handles, Screen blend, outfit clear, async/rebase bounds)...\n");

    // 1. ReloadAsset: non-positive/NaN unitsToPixels rejected; 1-page -> 2-page live reload -> zero lease underflow & zero leaked P03 asset handles!
    {
        nova::spine::SpinePrivateBridge p03Bridge;
        nova::spine::SpineBridgeConfig p03Cfg{};
        p03Cfg.maxAssets = 2u; // Tight P03 pool proves retired oldPrivateHandle is genuinely released!
        p03Cfg.maxWorkingDomains = 2u;
        CHECK(p03Bridge.Initialize(alloc, p03Cfg).IsOk());

        P03SpinePrivateAdapter adapter(&p03Bridge, /*supportsScreenBlend=*/false);
        SpineBridge2D bridge;
        CHECK(bridge.Initialize(alloc, &adapter).IsOk());

        Array<uint8_t> spn1OnePage(alloc);
        CHECK(BuildSpn1Fixture(spn1OnePage, nova::spine::kSpn1CapSequence, true, /*includeSecondPage=*/false));
        Array<uint8_t> spn1TwoPage(alloc);
        CHECK(BuildSpn1Fixture(spn1TwoPage, nova::spine::kSpn1CapSequence, true, /*includeSecondPage=*/true));

        FixedArray<nova::spine::Spn1DeclaredDependency, 1> dep1{
            nova::spine::Spn1DeclaredDependency{kPage1TexGuid, 2u},
        };
        FixedArray<nova::spine::Spn1DeclaredDependency, 2> dep2{
            nova::spine::Spn1DeclaredDependency{kPage1TexGuid, 2u},
            nova::spine::Spn1DeclaredDependency{kPage2TexGuid, 2u},
        };
        FixedArray<rhi::TextureHandle, 1> page1{MakeTexHandle(10u)};
        FixedArray<rhi::TextureHandle, 2> pages2{MakeTexHandle(20u), MakeTexHandle(21u)};

        SpineAssetLoadRequest load1{};
        load1.assetGuid = kHeroAssetGuid;
        load1.assetVersion = 1u;
        load1.spn1Bytes = spn1OnePage.AsSpan();
        load1.hasNbl1Envelope = true;
        load1.declaredDependencies = dep1.AsSpan();
        load1.pageTextures = page1.AsSpan();
        load1.unitsToPixels = 1.0f;
        CHECK(bridge.LoadAsset(load1).IsOk());
        CHECK(bridge.QueryDiagnostics().activePageLeaseCount == 1u);

        SpineInstanceCreateDesc desc{};
        desc.worldKey = PackWorld(1u, 1u);
        desc.assetGuid = kHeroAssetGuid;
        const SpineInstanceHandle inst1 = bridge.CreateInstance(desc).Value();
        CHECK(bridge.QueryDiagnostics().activePageLeaseCount == 2u);

        // Reject invalid unitsToPixels in ReloadAsset!
        SpineAssetLoadRequest badScaleReload{};
        badScaleReload.assetGuid = kHeroAssetGuid;
        badScaleReload.assetVersion = 2u;
        badScaleReload.spn1Bytes = spn1TwoPage.AsSpan();
        badScaleReload.hasNbl1Envelope = true;
        badScaleReload.declaredDependencies = dep2.AsSpan();
        badScaleReload.pageTextures = pages2.AsSpan();
        badScaleReload.unitsToPixels = 0.0f;
        CHECK(bridge.ReloadAsset(badScaleReload).Code() == ErrorCode::InvalidArgument);
        badScaleReload.unitsToPixels = std::numeric_limits<float>::quiet_NaN();
        CHECK(bridge.ReloadAsset(badScaleReload).Code() == ErrorCode::InvalidArgument);

        // Valid live reload from 1-page v1 -> 2-page v2 while inst1 is alive!
        SpineAssetLoadRequest reload2 = badScaleReload;
        reload2.unitsToPixels = 2.0f;
        CHECK(bridge.ReloadAsset(reload2).IsOk());
        CHECK(bridge.QueryDiagnostics().activePageLeaseCount == 3u);

        // Live users retain the old scale and pages. A new instance sees the reloaded data.
        const SpineInstanceHandle inst2 = bridge.CreateInstance(desc).Value();
        CHECK(bridge.QueryAssetVersion(kHeroAssetGuid) == 2u);
        CHECK(bridge.QueryAssetPageTexture(kHeroAssetGuid, 0u) == pages2[0]);
        CHECK(bridge.QueryDiagnostics().activePageLeaseCount == 5u);
        SpineAttachmentBinding hand{};
        hand.bindingId = 71u;
        hand.boneKey = kBoneHandKey;
        auto checkHand = [&](SpineInstanceHandle actor, float scale) {
            const auto position = bridge.EvaluateInitialAttachment(actor, hand.bindingId, Transform2D::Identity(), 1u);
            CHECK(position.IsOk());
            if (position.IsOk()) {
                const Vec2 point = position.Value().Apply(Vec2(0.0f, 0.0f));
                CHECK(Approx(point.x, 20.0f * scale) && Approx(point.y, -10.0f * scale));
            }
        };
        auto checkView = [&](SpineInstanceHandle actor, uint32_t version, rhi::TextureHandle expected) {
            const auto* pose = bridge.TryGetPublishedSnapshot(actor);
            CHECK(pose && pose->assetGuid == kHeroAssetGuid && pose->assetVersion == version);
            CHECK(pose && !pose->segments.IsEmpty() && pose->segments[0].pageTextureHandle == expected);
            SpineViewportDrawList view(alloc);
            CHECK(bridge.ExtractForViewport(actor, SpineViewportExtractParams{}, view).IsOk());
            CHECK(view.sourceAssetVersion == version && !view.meshChunks.IsEmpty());
            CHECK(!view.meshChunks.IsEmpty() && view.meshChunks[0].textureHandle == expected);
        };
        CHECK(bridge.BindBoneAttachment(inst1, hand).IsOk());
        CHECK(bridge.BindBoneAttachment(inst2, hand).IsOk());
        checkHand(inst1, 1.0f);
        checkHand(inst2, 2.0f);
        CHECK(bridge.TryGetPublishedSnapshot(inst1) == nullptr);
        CHECK(bridge.AdvanceInstance(inst1, 1u, 0.05f).IsOk());
        CHECK(bridge.AdvanceInstance(inst2, 1u, 0.05f).IsOk());
        checkHand(inst1, 1.0f);
        checkHand(inst2, 2.0f);
        checkView(inst1, 1u, page1[0]);
        checkView(inst2, 2u, pages2[0]);

        auto commitOld = [&](uint64_t seq, bool changeGuid) {
            const auto job = bridge.PrepareAsyncEvalJob(inst1, seq, 0.05f);
            CHECK(job.IsOk());
            if (job.IsErr()) {
                return;
            }
            CHECK(job.Value().assetVersion == 1u && Approx(job.Value().coordinateMapping.unitsToPixels, 1.0f));
            SpineAsyncEvalResult result(alloc);
            CHECK(bridge.ExecuteAsyncEvalJob(job.Value(), result).IsOk());
            if (changeGuid) {
                ++result.assetGuid;
            }
            const auto committed = bridge.CommitAsyncEvalResult(std::move(result));
            CHECK(committed.IsOk() && committed.Value() == !changeGuid);
        };
        commitOld(2u, true);
        CHECK(bridge.TryGetPublishedSnapshot(inst1) && bridge.TryGetPublishedSnapshot(inst1)->advanceSeq == 1u);
        commitOld(3u, false);
        CHECK(bridge.TryGetPublishedSnapshot(inst1) && bridge.TryGetPublishedSnapshot(inst1)->advanceSeq == 3u);
        checkView(inst1, 1u, page1[0]);
        checkView(inst2, 2u, pages2[0]);
        CHECK(bridge.QueryDiagnostics().workingDomainActiveCount == 0u);
        CHECK(bridge.DestroyInstance(inst2).IsOk());
        CHECK(bridge.QueryDiagnostics().activePageLeaseCount == 3u);

        // Destroy inst1 (bound to 1-page v1) -> leases drop 3 -> 2 AND retired v1 private asset is released in P03!
        CHECK(bridge.DestroyInstance(inst1).IsOk());
        CHECK(bridge.QueryDiagnostics().activePageLeaseCount == 2u);

        // Reload again to v3 (proves P03 maxAssets=2 slot was freed when inst1 was destroyed; would fail OutOfCapacity if leaked!).
        SpineAssetLoadRequest reload3 = reload2;
        reload3.assetVersion = 3u;
        CHECK(bridge.ReloadAsset(reload3).IsOk());
        CHECK(bridge.QueryDiagnostics().activePageLeaseCount == 2u);

        // Unload asset -> leases return strictly to 0 (zero underflow)!
        CHECK(bridge.UnloadAsset(kHeroAssetGuid).IsOk());
        CHECK(bridge.QueryDiagnostics().activePageLeaseCount == 0u);
        CHECK(bridge.QueryDiagnostics().activeAssetLeaseCount == 0u);

        // 2 & 4b. Screen blend mapping + chunk index underflow/OOB preflight in SubmitViewportDrawListToGraphics2D!
        render::Graphics2D g2d;
        CHECK(g2d.Initialize(alloc).IsOk());
        g2d.BeginFrame();
        const rhi::RenderPipelineHandle singlePipe = MakePipeHandle(1u);
        const rhi::RenderPipelineHandle twoColorPipe = MakePipeHandle(2u);
        const rhi::SamplerHandle sampler = MakeSamplerHandle(1u);

        SpineViewportDrawList dlScreen(alloc);
        CHECK(dlScreen.vertices.Reserve(8u) && dlScreen.indices.Reserve(6u) && dlScreen.meshChunks.Reserve(1u));
        for (uint32_t i = 0u; i < 8u; ++i) {
            (void)dlScreen.vertices.TryPushBack(render::Vertex2D{static_cast<float>(i), 0.0f, 0xFFFFFFFFu, 0.0f, 0.0f});
        }
        // Valid rebased chunk [firstVertex=4, vertexCount=4], indices [4,5,6] with SpineBlendMode::Screen.
        (void)dlScreen.indices.TryPushBack(4u);
        (void)dlScreen.indices.TryPushBack(5u);
        (void)dlScreen.indices.TryPushBack(6u);
        SpineViewportMeshChunk screenChunk{};
        screenChunk.firstVertex = 4u;
        screenChunk.vertexCount = 4u;
        screenChunk.firstIndex = 0u;
        screenChunk.indexCount = 3u;
        screenChunk.textureHandle = MakeTexHandle(10u);
        screenChunk.blendMode = SpineBlendMode::Screen;
        screenChunk.twoColor = false;
        (void)dlScreen.meshChunks.TryPushBack(screenChunk);

        const Result<uint32_t> screenSub =
            bridge.SubmitViewportDrawListToGraphics2D(dlScreen, g2d, singlePipe, twoColorPipe, sampler, 16u);
        CHECK(screenSub.IsOk() && screenSub.Value() == 1u);
        CHECK(g2d.Items().Size() == 1u);
        CHECK(g2d.Items()[0].batchKey.blendMode == static_cast<uint8_t>(render::BlendMode2D::Screen));

        // Corrupt chunk index < firstVertex (underflow) -> atomic Overflow rejection with zero new items!
        g2d.BeginFrame();
        dlScreen.indices[1] = 2u; // < firstVertex(4)
        const Result<uint32_t> underflowSub =
            bridge.SubmitViewportDrawListToGraphics2D(dlScreen, g2d, singlePipe, twoColorPipe, sampler, 16u);
        CHECK(underflowSub.IsErr() && underflowSub.Code() == ErrorCode::Overflow);
        CHECK(g2d.Items().Size() == 0u);

        // Corrupt chunk index >= firstVertex + vertexCount (OOB) -> atomic Overflow rejection!
        dlScreen.indices[1] = 8u; // >= 4 + 4
        const Result<uint32_t> oobSub =
            bridge.SubmitViewportDrawListToGraphics2D(dlScreen, g2d, singlePipe, twoColorPipe, sampler, 16u);
        CHECK(oobSub.IsErr() && oobSub.Code() == ErrorCode::Overflow);
        CHECK(g2d.Items().Size() == 0u);

        // 3. ApplyOutfit omitting prior override slotKey MUST clear stale override in P03!
        CHECK(bridge.LoadAsset(load1).IsOk());
        const SpineInstanceHandle heroO = bridge.CreateInstance(desc).Value();
        FixedArray<uint32_t, 1> skins1{1u};
        FixedArray<SpineSlotOverrideRequest, 1> clearHand{
            SpineSlotOverrideRequest{kSlotHandKey, kExplicitClearAttachmentKey, true, false},
        };
        CHECK(bridge.ApplyOutfit(heroO, skins1.AsSpan(), clearHand.AsSpan()).IsOk());
        CHECK(bridge.AdvanceInstance(heroO, 1u, 0.05f).IsOk());
        CHECK(bridge.TryGetPublishedSnapshot(heroO)->segments.Size() == 2u); // Hand cleared

        // Apply new outfit with EMPTY overrides (omitting kSlotHandKey) -> hand restored to 3 segments!
        CHECK(bridge.ApplyOutfit(heroO, skins1.AsSpan(), Span<const SpineSlotOverrideRequest>{}).IsOk());
        CHECK(bridge.AdvanceInstance(heroO, 2u, 0.05f).IsOk());
        CHECK(bridge.TryGetPublishedSnapshot(heroO)->segments.Size() == 3u);

        // 4a. CommitAsyncEvalResult validation parity (NaN vertex, darkColor mismatch, OOB index, unsupported Screen)!
        auto runBadAsyncCommit = [&](auto mutator, ErrorCode expectedCode) {
            const Result<SpineAsyncEvalJob> jRes = bridge.PrepareAsyncEvalJob(heroO, 10u, 0.01f);
            CHECK(jRes.IsOk());
            SpineAsyncEvalResult res(alloc);
            CHECK(bridge.ExecuteAsyncEvalJob(jRes.Value(), res).IsOk());
            mutator(res);
            const Result<bool> cRes = bridge.CommitAsyncEvalResult(std::move(res));
            CHECK(cRes.IsErr() && cRes.Code() == expectedCode);
        };
        runBadAsyncCommit([](SpineAsyncEvalResult& r) { r.vertices[0].x = std::numeric_limits<float>::quiet_NaN(); },
                          ErrorCode::InvalidArgument);
        runBadAsyncCommit([](SpineAsyncEvalResult& r) { r.hasTwoColor = true; r.darkColors.Clear(); },
                          ErrorCode::InternalError);
        runBadAsyncCommit([](SpineAsyncEvalResult& r) { r.indices[0] = 9999u; }, ErrorCode::Overflow);
        runBadAsyncCommit([](SpineAsyncEvalResult& r) { r.segments[0].blendMode = SpineBlendMode::Screen; },
                          ErrorCode::UnsupportedPlatform);

        CHECK(bridge.DestroyInstance(heroO).IsOk());
        CHECK(bridge.UnloadAsset(kHeroAssetGuid).IsOk());
        CHECK(bridge.QueryDiagnostics().activeAssetLeaseCount == 0u);
        CHECK(bridge.QueryDiagnostics().activePageLeaseCount == 0u);
        bridge.Shutdown();
        p03Bridge.Shutdown();
    }
}

} // namespace

int main() {
    HeapAllocator alloc;
    TestT01T02_RuntimeModeAndHotReload(alloc.Context());
    TestT03_TracksEventsAndReentrancy(alloc.Context());
    TestT04_SkinningAndOutfitSwap(alloc.Context());
    TestT05_BoneAttachmentMath(alloc.Context());
    TestT06_InterleavingAndClipping(alloc.Context());
    TestT07_TwoColorTintAndBlends();
    TestT08_SinglePoseMultiCameraAndP05Time(alloc.Context());
    TestT09_SequenceWorkingCopyIsolationAndSlotReuse(alloc.Context());
    TestT10_V06DualHeroSorting(alloc.Context());
    TestT11_VerifierAuditRegressions(alloc.Context());

    CHECK(alloc.ActiveCount() == 0u);
    CHECK(alloc.ActiveBytes() == 0u);
    CHECK(alloc.InvalidDeallocationCount() == 0u);
    CHECK(alloc.CrossContextDeallocationCount() == 0u);

    if (g_failures != 0) {
        std::fprintf(stderr, "\n[P16 SUITE FAILED] failures=%d\n", g_failures);
        return 1;
    }
#if NOVA_SPINE_VENDOR_RUNTIME
    std::printf(
        "\n[P16 SUITE PASS] All 11 test groups (V15 LIVE OfficialSpineCpp42 spine-cpp 4.2 + V06 + verifier regressions) passed with 0 leaks.\n");
#else
    std::printf(
        "\n[P16 SUITE PASS] All 11 test groups (V15 private-bridge/ContractMock + V06 + verifier regressions) passed with 0 leaks.\n"
        "[NOTE] Built without -DNOVA_SPINE_VENDOR_DIR (ContractMock mode); pass -DNOVA_SPINE_VENDOR_DIR=<path> for OfficialSpineCpp42.\n");
#endif
    return 0;
}
