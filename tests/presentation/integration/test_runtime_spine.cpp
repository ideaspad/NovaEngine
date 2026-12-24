#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

#include "../../../engine/foundation/memory/ownership.hpp"
#include "../../../engine/runtime_2d/presentation/spine/runtime_spine.hpp"
#include "backends/null/null_device.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "runtime_app.hpp"
#include "runtime_spine_fixture.hpp"
#include "script_world_api.hpp"
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
#include "../../../engine/runtime_2d/presentation/spine/runtime_spine_host.hpp"
#include "ui_presentation_bridge.hpp"
#endif

namespace {
using namespace nova;
using namespace nova::runtime2d::internal;

#define VERIFY(cond)                                                                                                   \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                                                    \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)

// The test uses the real 4.2 runtime, NPAC parser, PresentationScene and
// Graphics2D command stream. Only texture registration and device IDs are faked.
struct Pages {
    FixedArray<uint64_t, 8u> ids{};
    uint32_t count = 0u;
    uint32_t generation = 1u;
    uint32_t failAfter = 8u;
    bool lost = false;
    bool conversionOk = true;

    static Result<void> Upload(void* context, uint64_t id, uint32_t w, uint32_t h, asset::Bytes pixels) noexcept {
        auto& p = *static_cast<Pages*>(context);
        if (p.count >= p.failAfter)
            return Error{ErrorCode::DeviceLost, {}, {}, 0u};
        const bool dark = (p.count & 1u) != 0u;
        p.conversionOk &= w == 256u && h == 256u && pixels.Size() == 256u * 256u * 4u &&
                          pixels[0] == (dark ? 0u : 128u) && pixels[1] == 64u && pixels[3] == 128u;
        p.ids[p.count++] = id;
        return {};
    }

    static rhi::TextureHandle Resolve(const void* context, uint64_t id) noexcept {
        const auto& p = *static_cast<const Pages*>(context);
        if (!p.lost && id) {
            for (uint32_t i = 0; i < p.count; ++i) {
                if (p.ids[i] == id)
                    return rhi::MakeHandle<rhi::TextureTag>(1u, i + 1u, p.generation);
            }
        }
        return {};
    }

    static void Release(void* context, uint64_t id) noexcept {
        auto& p = *static_cast<Pages*>(context);
        for (uint32_t i = 0; i < p.count; ++i) {
            if (p.ids[i] == id) {
                p.ids[i] = p.ids[--p.count];
                return;
            }
        }
        p.conversionOk = false;
    }
};

bool CheckEventText(AllocatorContext alloc) noexcept {
    spine::SpineTrackEvent raw{};
    VERIFY(!raw.eventNameTruncated && !raw.stringValueTruncated && !raw.eventNameLen && !raw.stringLen);
    char limit[66]{};
    for (size_t i = 0; i < 62u; ++i) limit[i] = 'x';
    limit[62] = 'a';
    const StringView exact(limit, 63u);
    raw.AssignText(exact, exact);
    VERIFY(!raw.eventNameTruncated && !raw.stringValueTruncated && raw.eventNameLen == 63u &&
           raw.stringLen == 63u && !raw.eventNameBytes[63] && !raw.stringBytes[63]);
    memcpy(limit + 62u, "音", 3u);
    const StringView tooLong(limit, 65u);
    raw.AssignText(tooLong, "stone_fx");
    VERIFY(raw.eventNameTruncated && !raw.eventNameLen && !raw.eventNameBytes[0] &&
           !raw.stringValueTruncated && raw.stringLen == 8u);
    raw.AssignText("footstep", tooLong);
    VERIFY(!raw.eventNameTruncated && raw.eventNameLen == 8u && raw.stringValueTruncated &&
           raw.stringLen == 62u && !raw.stringBytes[62]);
    raw.AssignText({}, {});
    VERIFY(!raw.eventNameTruncated && !raw.stringValueTruncated && !raw.eventNameLen && !raw.stringLen);
#if NOVA_SPINE_VENDOR_RUNTIME
    // The original fixture has identical name and string. Change only the payload.
    uint8_t data[4096]{};
    auto built = spine::BuildCanonicalSpine42Spn1({data, sizeof(data)});
    VERIFY(built.IsOk());
    constexpr char key[] = "\"string\":\"footstep\"";
    unsigned matches = 0u;
    for (size_t i = 0; i + sizeof(key) - 1u <= built.Value(); ++i) {
        if (memcmp(data + i, key, sizeof(key) - 1u) == 0) {
            memcpy(data + i + sizeof("\"string\":\"") - 1u, "stone_fx", 8u);
            ++matches;
        }
    }
    VERIFY(matches == 1u);
    spine::SpinePrivateBridge vendor;
    VERIFY(vendor.Initialize(alloc).IsOk());
    spine_2d::P03SpinePrivateAdapter adapter(&vendor);
    spine_2d::SpineBridge2D bridge;
    VERIFY(bridge.Initialize(alloc, &adapter).IsOk());
    const spine::Spn1DeclaredDependency deps[] = {{0x21u, 1u}, {0x22u, 1u}};
    const rhi::TextureHandle pages[] = {rhi::MakeHandle<rhi::TextureTag>(1u, 1u, 1u),
                                        rhi::MakeHandle<rhi::TextureTag>(1u, 2u, 1u)};
    spine_2d::SpineAssetLoadRequest load{};
    load.assetGuid = 0x23u;
    load.spn1Bytes = {data, built.Value()};
    load.declaredDependencies = {deps, 2u};
    load.pageTextures = {pages, 2u};
    VERIFY(bridge.LoadAsset(load).IsOk());
    spine_2d::SpineInstanceCreateDesc desc{};
    desc.worldKey = 1u;
    desc.assetGuid = load.assetGuid;
    desc.creationOrder = 1u;
    auto instance = bridge.CreateInstance(desc);
    VERIFY(instance.IsOk());
    const auto id = instance.Value();
    VERIFY(bridge.SetAnimation(id, 0u, 4u, true, 0.0f).IsOk());
    VERIFY(bridge.AdvanceInstance(id, 1u, 0.11f).IsOk());
    VERIFY(bridge.AdvanceInstance(id, 2u, 0.11f).IsOk());
    auto events = bridge.PendingEvents(id);
    VERIFY(events.Size() == 2u && events[0].kind == spine_2d::SpineEventKind::Start);
    const auto& event = events[1];
    VERIFY(event.kind == spine_2d::SpineEventKind::UserEvent && event.eventName.Equals("footstep") &&
           event.stringValue.Equals("stone_fx") && !event.eventNameTruncated && !event.stringValueTruncated);
    VERIFY(bridge.DestroyInstance(id).IsOk());
    bridge.Shutdown();
    vendor.Shutdown();
#else
    (void)alloc;
#endif
    return true;
}


#if NOVA_SPINE_VENDOR_RUNTIME
// The fallback hand is small and uses page 0. The second skin adds its own
// weapon slot, and replaces the hand by a wider attachment on page 1.

// "clip" has the canonical key 10. A non-canonical tenth slot also maps to 10.
// Other slot keys on the same skeleton remain valid.
bool CheckAmbiguousSlots(AllocatorContext alloc, spine_2d::SpineBridge2D& bridge, spine::Spn1BuildSpec spec,
                         spine_2d::SpineAssetLoadRequest load) noexcept {
    using namespace nova::spine_2d;
    static constexpr char json[] = R"json({
        "skeleton":{"spine":"4.2.43"},
        "bones":[{"name":"root"},{"name":"spacer","parent":"root","x":7},{"name":"hand","parent":"root","x":92}],
        "slots":[{"name":"clip","bone":"root"},{"name":"blade","bone":"root"},
                 {"name":"hand","bone":"root","attachment":"hand_att"},
                 {"name":"four","bone":"root"},{"name":"five","bone":"root"},
                 {"name":"six","bone":"root"},{"name":"seven","bone":"root"},
                 {"name":"eight","bone":"root"},{"name":"nine","bone":"root"},
                 {"name":"ten","bone":"root"}],
        "skins":[{"name":"default","attachments":{
            "hand":{"hand_att":{"path":"hand_att","width":8,"height":8}}}}],
        "animations":{"idle":{}}
    })json";
    spec.skeletonBytes = {reinterpret_cast<const uint8_t*>(json), sizeof(json) - 1u};
    spec.capacity = {3u, 10u, 64u, 192u, 8u, 512u, 1024u, 16u};
    spec.requiredCapabilities = 0u;
    Array<uint8_t> data(alloc);
    VERIFY(data.Reserve(4096u));
    for (uint32_t i = 0; i < 4096u; ++i)
        VERIFY(data.TryPushBack(0u));
    const auto built = spine::EncodeSpn1Payload(spec, data.AsSpan());
    VERIFY(built.IsOk());
    load.assetGuid = 0x24u;
    load.spn1Bytes = {data.Data(), built.Value()};
    VERIFY(bridge.LoadAsset(load).IsOk());
    SpineInstanceCreateDesc desc{};
    desc.worldKey = 1u;
    desc.assetGuid = load.assetGuid;
    desc.creationOrder = 3u;
    const auto actor = bridge.CreateInstance(desc);
    VERIFY(actor.IsOk());
    const auto handle = actor.Value();
    // The second bone's fallback key and the named hand both map to 2.
    SpineAttachmentBinding socket{};
    socket.bindingId = 31u;
    socket.boneKey = 2u;
    VERIFY(bridge.BindBoneAttachment(handle, socket).Code() == ErrorCode::NotFound);
    socket.boneKey = 1u;
    VERIFY(bridge.BindBoneAttachment(handle, socket).IsOk());
    VERIFY(bridge.HasSlotKey(handle, 2u) && bridge.HasSlotKey(handle, 30u));
    VERIFY(!bridge.HasSlotKey(handle, 1u) && !bridge.HasSlotKey(handle, 999u));
    SpineSlotInterleaveBinding marker{};
    marker.bindingId = 1u;
    marker.slotKey = 10u;
    marker.side = SpineSlotSide::BeforeSlot;
    const auto ambiguous = bridge.BindSlotInterleave(handle, marker);
    SpineViewportDrawList view(alloc);
    SpineViewportExtractParams params{};
    if (ambiguous.IsOk()) {
        VERIFY(bridge.AdvanceInstance(handle, 1u, 0.01f).IsOk());
        VERIFY(bridge.ExtractForViewport(handle, params, view).IsOk());
        uint32_t matched = 0u;
        for (const auto& entry : view.orderedCommands.AsSpan()) {
            if (entry.kind == SpineOrderedEntryKind::InterleaveMarker && entry.slotKey == 10u)
                ++matched;
        }
        std::fprintf(stderr, "ambiguous slot 10 admitted, one binding produced %u markers\n", matched);
    }
    VERIFY(!bridge.HasSlotKey(handle, 10u));
    VERIFY(ambiguous.Code() == ErrorCode::NotFound && !bridge.HasSlotInterleave(handle, 10u));
    marker.slotKey = 30u;
    marker.side = SpineSlotSide::AfterSlot;
    VERIFY(bridge.BindSlotInterleave(handle, marker).IsOk());
    marker.side = SpineSlotSide::BeforeSlot;
    marker.bindingId = 2u;
    marker.sourceOrder = SpineStableSourceKey{8u, 3u, 0u};
    VERIFY(bridge.BindSlotInterleave(handle, marker).IsOk());
    marker.bindingId = 3u;
    marker.followSlotVisibility = true;
    marker.sourceOrder = SpineStableSourceKey{8u, 2u, 0u};
    VERIFY(bridge.BindSlotInterleave(handle, marker).IsOk());
    VERIFY(bridge.AdvanceInstance(handle, 1u, 0.01f).IsOk());
    VERIFY(bridge.ExtractForViewport(handle, params, view).IsOk());
    const auto& ordered = view.orderedCommands;
    VERIFY(bridge.EvaluateBoneAttachment(handle, 31u, Transform2D::Identity(), 1u).IsOk());
    VERIFY(ordered.Size() == 4u && ordered[0].interleaveBindingId == 3u && ordered[1].interleaveBindingId == 2u);
    VERIFY(ordered[2].kind == SpineOrderedEntryKind::MeshSegment && ordered[2].slotKey == 30u);
    VERIFY(ordered[3].interleaveBindingId == 1u);
    VERIFY(bridge.SetSlotVisible(handle, 30u, false).IsOk());
    VERIFY(bridge.AdvanceInstance(handle, 2u, 0.01f).IsOk());
    VERIFY(bridge.ExtractForViewport(handle, params, view).IsOk());
    VERIFY(ordered.Size() == 2u && ordered[0].interleaveBindingId == 2u && ordered[1].interleaveBindingId == 1u);
    VERIFY(ordered[0].visible && ordered[1].visible);
    VERIFY(bridge.DestroyInstance(handle).IsOk());
    VERIFY(!bridge.HasSlotInterleave(handle, 30u) && !bridge.HasSlotKey(handle, 30u));
    std::puts("PASS ambiguous key rejected, order 3/2/mesh/1, hidden order 2/1");
    return true;
}

// The external marker has no geometry; the weapon mesh belongs to the skeleton.
bool CheckOutfitAndViews(AllocatorContext alloc) noexcept {
    using namespace nova::spine_2d;
    static constexpr char json[] = R"json({
        "skeleton":{"spine":"4.2.43"},
        "bones":[{"name":"root"},{"name":"hand","parent":"root","x":16,"y":4}],
        "slots":[{"name":"body","bone":"root","attachment":"body_seq"},
                 {"name":"blade","bone":"hand","attachment":"blade_gold"},
                 {"name":"hand","bone":"hand","attachment":"hand_att"}],
        "skins":[
            {"name":"default","attachments":{
                "body":{"body_seq":{"path":"body_seq","width":20,"height":20,
                         "sequence":{"count":2,"start":0,"digits":1}}},
                "hand":{"hand_att":{"path":"hand_att","width":8,"height":8}}}},
            {"name":"base","attachments":{}},
            {"name":"armor.red","attachments":{
                "blade":{"blade_gold":{"path":"blade_gold","width":32,"height":4}},
                "hand":{"hand_att":{"path":"body_seq1","width":16,"height":12}}}}
        ],
        "events":{"step":{"int":1}},
        "animations":{"sequence_cycle":{
            "bones":{"root":{"translate":[{"time":0},{"time":0.4}]}},
            "attachments":{"default":{"body":{"body_seq":{
                "sequence":[{"time":0,"mode":"loop","index":0,"delay":0.2}]}}}},
            "drawOrder":[{"time":0.2,"offsets":[{"slot":"body","offset":2}]}],
            "events":[{"time":0.2,"name":"step"}]
        }}
    })json";
    spine::Spn1PageEntry pages[2]{};
    for (uint32_t i = 0; i < 2u; ++i) {
        pages[i].textureGuid = 0x21u + i;
        pages[i].width = pages[i].height = 256u;
        pages[i].srcEncoding = spine::Spn1ColorEncoding::Straight;
        pages[i].uploadEncoding = spine::Spn1ColorEncoding::Premultiplied;
        pages[i].filter = spine::Spn1FilterMode::Linear;
        pages[i].wrapU = pages[i].wrapV = spine::Spn1WrapMode::Clamp;
    }
    spine::Spn1BuildSpec spec{};
    spec.format = spine::Spn1Format::Json;
    spec.exportMajor = 4u;
    spec.exportMinor = 2u;
    spec.exportPatch = 43u;
    spec.scale = 1.0f;
    spec.requiredCapabilities = spine::kSpn1CapSequence;
    spec.skeletonBytes = {reinterpret_cast<const uint8_t*>(json), sizeof(json) - 1u};
    spec.atlasBytes = {reinterpret_cast<const uint8_t*>(spine::kCanonicalSpine42AtlasText),
                       sizeof(spine::kCanonicalSpine42AtlasText) - 1u};
    spec.pages = {pages, 2u};
    spec.capacity = {2u, 3u, 64u, 192u, 8u, 512u, 1024u, 16u};
    Array<uint8_t> data(alloc);
    VERIFY(data.Reserve(4096u));
    for (uint32_t i = 0; i < 4096u; ++i)
        VERIFY(data.TryPushBack(0u));
    const auto built = spine::EncodeSpn1Payload(spec, data.AsSpan());
    VERIFY(built.IsOk());
    spine::SpinePrivateBridge vendor;
    VERIFY(vendor.Initialize(alloc).IsOk());
    P03SpinePrivateAdapter adapter(&vendor);
    SpineBridge2D bridge;
    VERIFY(bridge.Initialize(alloc, &adapter).IsOk());
    const spine::Spn1DeclaredDependency deps[] = {{0x21u, 1u}, {0x22u, 1u}};
    const rhi::TextureHandle textures[] = {rhi::MakeHandle<rhi::TextureTag>(1u, 1u, 1u),
                                           rhi::MakeHandle<rhi::TextureTag>(1u, 2u, 1u)};
    SpineAssetLoadRequest load{};
    load.assetGuid = 0x23u;
    load.spn1Bytes = {data.Data(), built.Value()};
    load.declaredDependencies = {deps, 2u};
    load.pageTextures = {textures, 2u};
    VERIFY(bridge.LoadAsset(load).IsOk());
    SpineInstanceCreateDesc desc{};
    desc.worldKey = 1u;
    desc.assetGuid = load.assetGuid;
    desc.creationOrder = 1u;
    const auto first = bridge.CreateInstance(desc);
    desc.creationOrder = 2u;
    const auto second = bridge.CreateInstance(desc);
    VERIFY(first.IsOk() && second.IsOk());
    const auto hero = first.Value();
    const auto peer = second.Value();
    VERIFY(bridge.SetAnimation(hero, 0u, 4u, true, 0.0f).IsOk());
    VERIFY(bridge.SetAnimation(peer, 0u, 4u, true, 0.0f).IsOk());
    SpineSlotInterleaveBinding marker{};
    marker.bindingId = 99u;
    marker.slotKey = 30u;
    marker.side = SpineSlotSide::BeforeSlot;
    marker.externalPayloadTag = 0x1234u;
    VERIFY(bridge.BindSlotInterleave(hero, marker).IsOk());
    const uint32_t base = 1u, armor = 2u, missing = 99u;
    VERIFY(bridge.ApplyOutfit(hero, {&base, 1u}, {}).IsOk());
    VERIFY(bridge.AdvanceInstance(hero, 1u, 0.05f).IsOk());
    SpineViewportDrawList front(alloc), mirror(alloc);
    SpineViewportExtractParams mainView{};
    mainView.viewportId = 1u;
    mainView.hostToTarget = Transform2D::Translation(Vec2(100.0f, 80.0f));
    auto secondView = mainView;
    secondView.viewportId = 2u;
    secondView.hostToTarget = Transform2D(-1.0f, 0.0f, 300.0f, 0.0f, 1.0f, 80.0f);
    const auto checkMesh = [&](uint32_t order, uint32_t key, uint64_t texture, float width) noexcept -> bool {
        VERIFY(order < front.orderedCommands.Size());
        const auto& c = front.orderedCommands[order];
        VERIFY(c.visible && c.kind == SpineOrderedEntryKind::MeshSegment && c.slotKey == key);
        VERIFY(c.meshChunkIndex < front.meshChunks.Size());
        const auto& chunk = front.meshChunks[c.meshChunkIndex];
        VERIFY(chunk.pageTextureGuid == texture && chunk.vertexCount == 4u && chunk.indexCount == 6u);
        VERIFY(chunk.firstVertex + chunk.vertexCount <= front.vertices.Size());
        float minX = front.vertices[chunk.firstVertex].x, maxX = minX;
        for (uint32_t i = 1u; i < chunk.vertexCount; ++i) {
            const float x = front.vertices[chunk.firstVertex + i].x;
            if (x < minX) minX = x;
            if (x > maxX) maxX = x;
        }
        VERIFY(fabsf(maxX - minX - width) < 0.001f);
        return true;
    };
    VERIFY(bridge.ExtractForViewport(hero, mainView, front).IsOk());
    VERIFY(front.meshChunks.Size() == 2u && checkMesh(2u, 30u, 0x21u, 8.0f));
    VERIFY(bridge.ApplyOutfit(hero, {&armor, 1u}, {}).IsOk());
    VERIFY(bridge.ApplyOutfit(hero, {&missing, 1u}, {}).IsErr());
    VERIFY(bridge.AdvanceInstance(hero, 2u, 0.05f).IsOk());
    VERIFY(bridge.ExtractForViewport(hero, mainView, front).IsOk());
    VERIFY(front.meshChunks.Size() == 3u && front.orderedCommands.Size() == 4u);
    VERIFY(checkMesh(0u, 20u, 0x21u, 20.0f));
    VERIFY(checkMesh(1u, 2u, 0x21u, 32.0f));
    VERIFY(checkMesh(3u, 30u, 0x22u, 16.0f));
    VERIFY(bridge.AdvanceInstance(peer, 1u, 0.05f).IsOk());
    VERIFY(bridge.AdvanceInstance(hero, 3u, 0.15f).IsOk());
    const auto poses = bridge.QueryDiagnostics().totalPoseEvaluations;
    VERIFY(bridge.ExtractForViewport(hero, mainView, front).IsOk());
    VERIFY(bridge.ExtractForViewport(hero, secondView, mirror).IsOk());
    VERIFY(front.viewportId == 1u && mirror.viewportId == 2u);
    VERIFY(front.sourceAdvanceSeq == 3u && mirror.sourceAdvanceSeq == front.sourceAdvanceSeq);
    VERIFY(front.sourcePoseVersion == mirror.sourcePoseVersion && !front.windingFlipped && mirror.windingFlipped);
    VERIFY(front.orderedCommands.Size() == 4u && mirror.orderedCommands.Size() == 4u);
    VERIFY(front.meshChunks.Size() == 3u && mirror.meshChunks.Size() == 3u);
    for (size_t i = 0; i < front.orderedCommands.Size(); ++i) {
        const auto& a = front.orderedCommands[i];
        const auto& b = mirror.orderedCommands[i];
        VERIFY(a.slotKey == b.slotKey && a.kind == b.kind && a.visible == b.visible);
        if (a.kind == SpineOrderedEntryKind::MeshSegment) {
            VERIFY(a.meshChunkIndex == b.meshChunkIndex && a.meshChunkIndex < front.meshChunks.Size());
            VERIFY(front.meshChunks[a.meshChunkIndex].pageTextureGuid == mirror.meshChunks[b.meshChunkIndex].pageTextureGuid);
        } else {
            VERIFY(a.externalPayloadTag == b.externalPayloadTag && a.interleaveBindingId == b.interleaveBindingId);
        }
    }
    VERIFY(checkMesh(0u, 2u, 0x21u, 32.0f));
    VERIFY(checkMesh(2u, 30u, 0x22u, 16.0f));
    VERIFY(checkMesh(3u, 20u, 0x22u, 20.0f));
    const auto& split = front.orderedCommands[1];
    VERIFY(split.kind == SpineOrderedEntryKind::InterleaveMarker && split.externalPayloadTag == 0x1234u &&
           split.slotKey == 30u && split.side == SpineSlotSide::BeforeSlot && split.interleaveBindingId == 99u);
    VERIFY(front.vertices.Size() == mirror.vertices.Size() && front.indices.Size() == mirror.indices.Size());
    for (size_t i = 0u; i < front.vertices.Size(); ++i) {
        const auto& a = front.vertices[i];
        const auto& b = mirror.vertices[i];
        VERIFY(fabsf(a.x + b.x - 400.0f) < 0.001f && fabsf(a.y - b.y) < 0.001f);
        VERIFY(a.u == b.u && a.v == b.v && a.colorRGBA == b.colorRGBA);
    }
    VERIFY(front.indices.Size() == 18u);
    for (size_t i = 0u; i < front.indices.Size(); i += 3u) {
        VERIFY(front.indices[i] == mirror.indices[i] && front.indices[i + 1u] == mirror.indices[i + 2u] &&
               front.indices[i + 2u] == mirror.indices[i + 1u]);
    }
    VERIFY(bridge.QueryDiagnostics().totalPoseEvaluations == poses);
    const auto events = bridge.PendingEvents(hero);
    VERIFY(events.Size() == 2u && events[1].eventName.Equals("step"));
    VERIFY(bridge.ExtractForViewport(peer, mainView, front).IsOk());
    VERIFY(front.meshChunks.Size() == 2u && checkMesh(0u, 20u, 0x21u, 20.0f) && checkMesh(1u, 30u, 0x21u, 8.0f));
    VERIFY(bridge.ApplyOutfit(hero, {&base, 1u}, {}).IsOk());
    VERIFY(bridge.AdvanceInstance(hero, 4u, 0.01f).IsOk());
    VERIFY(bridge.ExtractForViewport(hero, mainView, front).IsOk());
    VERIFY(front.meshChunks.Size() == 2u && checkMesh(1u, 30u, 0x21u, 8.0f));
    // Reset repeatedly while wearing the second skin. The next sample must
    // restore the default attachment and remove the skin-only weapon.
    for (uint64_t i = 0u; i < 16u; ++i) {
        const uint64_t seq = 5u + i * 2u;
        VERIFY(bridge.ApplyOutfit(hero, {&armor, 1u}, {}).IsOk());
        VERIFY(bridge.AdvanceInstance(hero, seq, 0.01f).IsOk());
        VERIFY(bridge.ExtractForViewport(hero, mainView, front).IsOk());
        VERIFY(front.meshChunks.Size() == 3u);
        VERIFY(bridge.FullReset(hero).IsOk());
        VERIFY(bridge.PendingEvents(hero).IsEmpty());
        VERIFY(bridge.SetAnimation(hero, 0u, 4u, true, 0.0f).IsOk());
        VERIFY(bridge.AdvanceInstance(hero, seq + 1u, 0.01f).IsOk());
        VERIFY(bridge.ExtractForViewport(hero, mainView, front).IsOk());
        VERIFY(front.meshChunks.Size() == 2u && checkMesh(0u, 20u, 0x21u, 20.0f));
        VERIFY(checkMesh(2u, 30u, 0x21u, 8.0f));
        const auto restarted = bridge.PendingEvents(hero);
        VERIFY(restarted.Size() == 1u && restarted[0].kind == SpineEventKind::Start);
    }
    std::puts("PASS official Spine equipped FullReset and replay x16");
    // Two old actors, a new asset, then a reload reusing the original numeric version.
    const rhi::TextureHandle replacement[] = {rhi::MakeHandle<rhi::TextureTag>(1u, 3u, 1u),
                                              rhi::MakeHandle<rhi::TextureTag>(1u, 4u, 1u)};
    auto reload = load;
    reload.assetVersion = 2u;
    reload.unitsToPixels = 2.0f;
    reload.pageTextures = {replacement, 2u};
    VERIFY(bridge.ReloadAsset(reload).IsOk());
    desc.creationOrder = 3u;
    const auto newer = bridge.CreateInstance(desc);
    VERIFY(newer.IsOk());
    VERIFY(bridge.SetAnimation(newer.Value(), 0u, 4u, true, 0.0f).IsOk());
    const auto checkRevision = [&](SpineInstanceHandle actor, uint64_t seq, uint32_t version, float scale,
                                   rhi::TextureHandle page) noexcept -> bool {
        VERIFY(bridge.AdvanceInstance(actor, seq, 0.01f).IsOk());
        VERIFY(bridge.ExtractForViewport(actor, mainView, front).IsOk());
        VERIFY(front.sourceAssetVersion == version && front.meshChunks.Size() == 2u);
        VERIFY(front.meshChunks[0].textureHandle == page && front.meshChunks[1].textureHandle == page);
        VERIFY(checkMesh(0u, 20u, 0x21u, 20.0f * scale));
        SpineAttachmentBinding socket{};
        socket.bindingId = static_cast<uint32_t>(seq);
        socket.boneKey = 2u;
        VERIFY(bridge.BindBoneAttachment(actor, socket).IsOk());
        const auto hand = bridge.EvaluateBoneAttachment(actor, socket.bindingId, Transform2D::Identity(), 1u);
        VERIFY(hand.IsOk());
        const auto point = hand.Value().Apply(Vec2(0.0f, 0.0f));
        VERIFY(fabsf(point.x - 16.0f * scale) < 0.001f && fabsf(point.y + 4.0f * scale) < 0.001f);
        return true;
    };
    VERIFY(checkRevision(hero, 37u, 1u, 1.0f, textures[0]));
    VERIFY(checkRevision(newer.Value(), 1u, 2u, 2.0f, replacement[0]));
    const rhi::TextureHandle reused[] = {rhi::MakeHandle<rhi::TextureTag>(1u, 5u, 1u),
                                         rhi::MakeHandle<rhi::TextureTag>(1u, 6u, 1u)};
    reload.assetVersion = 1u;
    reload.unitsToPixels = 3.0f;
    reload.pageTextures = {reused, 2u};
    VERIFY(bridge.ReloadAsset(reload).IsOk());
    desc.creationOrder = 4u;
    const auto latest = bridge.CreateInstance(desc);
    VERIFY(latest.IsOk());
    VERIFY(bridge.SetAnimation(latest.Value(), 0u, 4u, true, 0.0f).IsOk());
    VERIFY(checkRevision(latest.Value(), 1u, 1u, 3.0f, reused[0]));
    VERIFY(checkRevision(hero, 38u, 1u, 1.0f, textures[0]));
    VERIFY(bridge.DestroyInstance(latest.Value()).IsOk());
    VERIFY(bridge.DestroyInstance(hero).IsOk());
    VERIFY(bridge.DestroyInstance(peer).IsOk());
    VERIFY(checkRevision(newer.Value(), 2u, 2u, 2.0f, replacement[0]));
    VERIFY(bridge.DestroyInstance(newer.Value()).IsOk());
    VERIFY(bridge.UnloadAsset(load.assetGuid).IsOk());
    VERIFY(bridge.QueryDiagnostics().activePageLeaseCount == 0u);
    std::puts("PASS official Spine live reload 1/2/1, three scales and page generations");
    VERIFY(CheckAmbiguousSlots(alloc, bridge, spec, load));
    bridge.Shutdown();
    vendor.Shutdown();
    std::puts("PASS official Spine outfit 8/16/8, blade 32, animated draw order, external marker, two views");
    return true;
}
#endif

struct SlotWeapon {
    EntityRef owner{};
    rhi::TextureHandle texture = rhi::MakeHandle<rhi::TextureTag>(1u, 55u, 2u);
    uint32_t calls = 0u;
    uint32_t part = 0u;
    uint16_t viewport = 0u;
    uint16_t canvas = 0u;
    float opacity = 0.0f;
    float xScale = 0.0f;
    bool reject = false;
    bool miscount = false;

    static Result<uint32_t> Emit(void* context, EntityRef host, uint32_t key, render::Graphics2D& graphics,
                                 const spine_2d::SpineViewportExtractParams& vp, uint32_t first) noexcept {
        auto& weapon = *static_cast<SlotWeapon*>(context);
        if (host != weapon.owner || key != 30u)
            return Error{ErrorCode::NotFound, {}, {}, 0u};
        ++weapon.calls;
        weapon.part = first;
        weapon.viewport = vp.viewportId;
        weapon.canvas = vp.canvasId;
        weapon.opacity = vp.parentOpacity;
        weapon.xScale = vp.hostToTarget.m00;
        render::DrawSubmitOptions opt{};
        opt.pipeline = rhi::MakeHandle<rhi::RenderPipelineTag>(1u, 3u, 1u);
        opt.sampler = rhi::MakeHandle<rhi::SamplerTag>(1u, 1u, 1u);
        opt.sortingLayer = vp.sortingLayer;
        opt.zIndex = vp.orderInLayer;
        opt.groupOrder = opt.sortingGroupId = vp.sortingGroupId;
        opt.partOrder = first;
        const Rect2 uv{Vec2(), Vec2(1.0f, 1.0f)};
        const Rect2 dst{vp.hostToTarget.Apply(Vec2(20.0f, -10.0f)), Vec2(4.0f, 8.0f)};
        auto sent = graphics.DrawImage(weapon.texture, uv, dst, 0.0f, 0.0f, 0xffffffffu, opt);
        if (sent.IsErr())
            return sent.GetError();
        if (weapon.reject)
            return Error{ErrorCode::OutOfCapacity, {}, {}, 0u};
        return weapon.miscount ? 0u : 1u;
    }
};

bool Run(AllocatorContext alloc) noexcept {
    VERIFY(CheckEventText(alloc));
#if NOVA_SPINE_VENDOR_RUNTIME
    VERIFY(CheckOutfitAndViews(alloc));
#endif
    Array<uint8_t> npac(alloc);
    Array<uint8_t> payload(alloc);
    VERIFY(runtime_spine_fixture::Build(alloc, npac, payload));
    auto catalog = asset::PresentationCatalog::Parse(alloc, npac.AsSpan(), true, payload.Size());
    VERIFY(catalog.IsOk());
    asset::PresentationCatalogMount mount(alloc, 1u, PackWorld(1u, 1u));
    const asset::PresentationCatalog::RootRequest heroRoot{0x23u, 0u};
    const Span<const asset::PresentationCatalog::RootRequest> roots(&heroRoot, 1u);
    VERIFY(mount.PrepareCandidate(npac.AsSpan(), payload.AsSpan(), roots).Code() == ErrorCode::UnsupportedPlatform);
    asset::CatalogValidationHooks hooks{};
    hooks.spineValidator.validate = [](void*, uint16_t version, asset::Bytes body, asset::CatalogDiagnostic*) {
        return RuntimeSpine::Validate(nullptr, version, body);
    };
    VERIFY(mount.PrepareCandidate(npac.AsSpan(), payload.AsSpan(), roots, hooks).IsOk());
    VERIFY(mount.CommitCandidate().IsOk());
    Pages pages{};
    const SpinePageStore store{&pages, &Pages::Upload, &Pages::Resolve, &Pages::Release};
    {
        RuntimeSpine candidate(alloc);
        pages.failAfter = 2u;
        const auto attempted = candidate.Mount(catalog.Value(), payload.AsSpan(), store, 1u, 1u);
#if NOVA_SPINE_VENDOR_RUNTIME
        VERIFY(RuntimeSpine::OfficialAvailable());
        VERIFY(attempted.Code() == ErrorCode::DeviceLost && pages.count == 2u);
#else
        VERIFY(!RuntimeSpine::OfficialAvailable());
        VERIFY(attempted.Code() == ErrorCode::UnsupportedPlatform && pages.count == 0u);
        return true;
#endif
    }
    VERIFY(pages.count == 0u);
    pages.failAfter = 8u;
    {
        RuntimeSpine live(alloc);
        const auto mounted = live.Mount(catalog.Value(), payload.AsSpan(), store, 1u, 1u);
        if (mounted.IsErr())
            std::fprintf(stderr, "mount code %u\n", static_cast<unsigned>(mounted.Code()));
        VERIFY(mounted.IsOk());
        VERIFY(pages.count == 4u && pages.conversionOk);
        {
            RuntimeSpine rejected(alloc);
            pages.failAfter = 6u;
            VERIFY(rejected.Mount(catalog.Value(), payload.AsSpan(), store, 1u, 2u).Code() == ErrorCode::DeviceLost);
        }
        VERIFY(pages.count == 4u);
        pages.failAfter = 8u;
        scene::ComponentRegistry registry(alloc);
        auto sceneOwner = MakeUnique<scene::PresentationScene>(alloc, PackWorld(1u, 1u), 8u, registry, alloc);
        VERIFY(sceneOwner);
        auto& world = *sceneOwner;
        VERIFY(world.Initialize().IsOk());
        const EntityUUID uuid{1u, 2u};
        const auto hero = world.SpawnEntity(uuid, Transform2D::Identity());
        VERIFY(hero.IsOk());
        SpineActionRequest cmd{};
        cmd.entity = hero.Value();
        cmd.uuid = uuid;
        cmd.assetGuid = 0x23u;
        cmd.key = UINT64_C(0x100000001);
        VERIFY(live.Execute(world, cmd).Code() == ErrorCode::InvalidArgument);
        cmd.key = 99u;
        VERIFY(live.Execute(world, cmd).IsErr());
        VERIFY(!live.HasActor(hero.Value()));
        cmd.action = SpineAction::Socket;
        cmd.key = 999u;
        VERIFY(live.Execute(world, cmd).Code() == ErrorCode::NotFound);
        VERIFY(!live.HasActor(hero.Value()));
        cmd.action = SpineAction::Play;
        cmd.key = 4u;
        cmd.loop = true;
        VERIFY(live.Execute(world, cmd).IsOk());
        VERIFY(live.HasActor(hero.Value()) && live.Snapshot(hero.Value()) == nullptr);
        VERIFY(live.AwaitingFirstPose(world, hero.Value()));
        VERIFY(!live.HasActor({PackWorld(1u, 2u), hero.Value().local}));
        cmd.action = SpineAction::Skin;
        cmd.key = 1u;
        VERIFY(live.Execute(world, cmd).IsOk());
        cmd.key = 99u;
        VERIFY(live.Execute(world, cmd).IsErr());
        cmd.action = SpineAction::Socket;
        const uint64_t beforeMissing = live.PoseEvaluations();
        for (uint32_t i = 0; i < spine_2d::kMaxBoneAttachments; ++i) {
            cmd.key = 1000u + i;
            VERIFY(live.Execute(world, cmd).Code() == ErrorCode::NotFound);
        }
        VERIFY(live.PoseEvaluations() == beforeMissing && live.AwaitingFirstPose(world, hero.Value()));
        cmd.key = 2u;
        VERIFY(live.Execute(world, cmd).IsOk());
        VERIFY(live.Execute(world, cmd).Code() == ErrorCode::DuplicateKey);
        cmd.action = SpineAction::Split;
        cmd.key = 999u;
        VERIFY(live.Execute(world, cmd).Code() == ErrorCode::NotFound);
        VERIFY(!live.HasSplit(world, hero.Value(), cmd.key));
        cmd.key = 30u;
        cmd.splitOrder = -1;
        VERIFY(!live.HasSplit(world, hero.Value(), cmd.key));
        VERIFY(live.Execute(world, cmd).IsOk());
        VERIFY(live.HasSplit(world, hero.Value(), cmd.key));
        VERIFY(!live.HasSplit(world, hero.Value(), UINT64_C(0x10000001e)));
        VERIFY(live.Execute(world, cmd).Code() == ErrorCode::DuplicateKey);
        VERIFY(live.AwaitingFirstPose(world, hero.Value()));
        const uint64_t beforeCommand = live.PoseEvaluations();
        VERIFY(live.SocketAtCommand(world, hero.Value(), 0u).Code() == ErrorCode::InvalidArgument);
        VERIFY(live.SocketAtCommand(world, hero.Value(), UINT64_C(0x100000002)).Code() == ErrorCode::InvalidArgument);
        VERIFY(live.SocketAtCommand(world, hero.Value(), 1u).Code() == ErrorCode::NotFound);
        VERIFY(live.PoseEvaluations() == beforeCommand);
        const auto initialHand = live.SocketAtCommand(world, hero.Value(), 2u);
        VERIFY(initialHand.IsOk());
        const auto handPoint = initialHand.Value().Apply(Vec2(0.0f, 0.0f));
        VERIFY(fabsf(handPoint.x - 20.0f) < 0.01f && fabsf(handPoint.y + 10.0f) < 0.01f);
        VERIFY(live.SocketAtCommand(world, hero.Value(), 2u).IsOk());
        VERIFY(live.PoseEvaluations() == beforeCommand + 1u);
        VERIFY(live.Socket(world, hero.Value(), 2u).Code() == ErrorCode::InvalidState);
        VERIFY(!live.Snapshot(hero.Value()) && live.AwaitingFirstPose(world, hero.Value()));
        VERIFY(live.Advance(world, 1u, 0.1f).IsOk());
        VERIFY(live.PoseEvaluations() == beforeCommand + 2u);
        VERIFY(live.SocketAtCommand(world, hero.Value(), 2u).IsOk());
        VERIFY(live.PoseEvaluations() == beforeCommand + 2u);
        VERIFY(!live.AwaitingFirstPose(world, hero.Value()));
        VERIFY(live.Socket(world, hero.Value(), 2u).IsOk());
        VERIFY(live.Socket(world, hero.Value(), 99u).IsErr());
        auto* pose = live.Snapshot(hero.Value());
        VERIFY(pose && pose->skinVersion == 1u && !pose->vertices.IsEmpty());
        const uint64_t poseVersion = pose->poseVersion;
        const auto other = world.SpawnEntity({1u, 3u}, Transform2D::Identity());
        VERIFY(other.IsOk());
        cmd.action = SpineAction::Play;
        cmd.key = 2u;
        cmd.entity = other.Value();
        VERIFY(live.Execute(world, cmd).Code() == ErrorCode::StaleLease);
        cmd.uuid = {1u, 3u};
        VERIFY(live.Execute(world, cmd).IsOk());
        VERIFY(live.Advance(world, 1u, 0.1f).IsOk());
        VERIFY(live.Snapshot(hero.Value())->poseVersion == poseVersion);
        VERIFY(live.Snapshot(other.Value())->instance != live.Snapshot(hero.Value())->instance);

        render::Graphics2D graphics;
        VERIFY(graphics.Initialize(alloc).IsOk());
        graphics.BeginFrame();
        SpineDrawState state{};
        state.premultiplied = rhi::MakeHandle<rhi::RenderPipelineTag>(1u, 1u, 1u);
        state.multiply = rhi::MakeHandle<rhi::RenderPipelineTag>(1u, 2u, 1u);
        state.linear = rhi::MakeHandle<rhi::SamplerTag>(1u, 1u, 1u);
        state.nearest = rhi::MakeHandle<rhi::SamplerTag>(1u, 2u, 1u);
        render::Graphics2DFrameLimits small{};
        small.maxMeshes = 1u;
        graphics.SetFrameLimits(small);
        VERIFY(live.DrawWorld(world, graphics, state, 1u).IsErr());
        VERIFY(graphics.Items().IsEmpty());
        graphics.SetFrameLimits({});
        pages.lost = true;
        VERIFY(live.DrawWorld(world, graphics, state, 1u).IsErr());
        VERIFY(graphics.Items().IsEmpty());
        pages.lost = false;
        ++pages.generation;
        VERIFY(live.DrawWorld(world, graphics, state, 2u).IsOk());
        const auto draws = graphics.Items().Size();
        VERIFY(draws > 2u);
        spine_2d::SpineViewportExtractParams mirror{};
        mirror.hostToTarget.m00 = -1.0f;
        mirror.parentOpacity = 0.5f;
        VERIFY(live.Draw(hero.Value(), graphics, state, mirror).IsOk());
        VERIFY(graphics.Items().Size() > draws && live.Snapshot(hero.Value())->poseVersion == poseVersion);
        const size_t mirrored = graphics.Items().Size() - draws;
        VERIFY(!live.HasSplit(world, other.Value(), 30u));
        const auto evals = live.PoseEvaluations();
        SlotWeapon weapon{};
        weapon.owner = hero.Value();
        live.SetInterleave(&weapon, &SlotWeapon::Emit);
        const size_t base = graphics.Items().Size();
        weapon.reject = true;
        VERIFY(live.DrawWorld(world, graphics, state, 2u).Code() == ErrorCode::OutOfCapacity);
        VERIFY(graphics.Items().Size() == base);
        weapon.reject = false;
        weapon.miscount = true;
        VERIFY(live.Draw(hero.Value(), graphics, state, mirror).Code() == ErrorCode::InvalidState);
        VERIFY(graphics.Items().Size() == base);
        weapon.miscount = false;
        VERIFY(live.DrawWorld(world, graphics, state, 2u, 7u).IsOk());
        VERIFY(weapon.calls == 3u && weapon.viewport == 7u && weapon.canvas == 1u && weapon.opacity == 1.0f);
        VERIFY(graphics.Items().Size() == base + draws + 1u);
        VERIFY(weapon.part > 0u && weapon.part < mirrored);
        const auto group = hero.Value().local.Index() + 1u;
        for (size_t i = 0u; i <= mirrored; ++i) {
            const auto& item = graphics.Items()[base + i];
            VERIFY(item.partOrder == i && item.groupOrder == group);
            VERIFY((item.sourceTexture == weapon.texture) == (i == weapon.part));
        }
        const auto reflected = live.Draw(hero.Value(), graphics, state, mirror);
        VERIFY(reflected.IsOk() && reflected.Value() == mirrored + 1u);
        VERIFY(weapon.calls == 4u && weapon.opacity == 0.5f && weapon.xScale == -1.0f);
        VERIFY(live.PoseEvaluations() == evals);
        std::printf("slot weapon part=%u hero=%zu world=%zu\n", weapon.part, mirrored + 1u, draws + 1u);
        live.SetInterleave(nullptr, nullptr);
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        RuntimeSpinePreview preview;
        preview.Attach(&live, &state, [](const void* ptr, uint32_t& epoch) noexcept {
            epoch = 2u;
            return *static_cast<const SpineDrawState*>(ptr);
        }, sceneOwner);
        VERIFY(!preview.AwaitingFirstPose(hero.Value().world, hero.Value().local.raw));
        static ui_presentation::UiPresentationBridge ui;
        ui.Initialize(1u, 2u);
        ui.RegisterSpineAdapter(&preview);
        ui_presentation::SlotBindingDesc slot{};
        slot.viewKey.Assign(StringView("hero"));
        slot.sourceWorldKey = hero.Value().world;
        slot.sourceInstanceId = hero.Value().local.raw;
        slot.sourceKind = ui_presentation::SlotSourceKind::SpineActor;
        slot.renderMode = ui_presentation::SlotRenderMode::Direct;
        slot.ownership = ui_presentation::SlotOwnership::Borrow;
        slot.clockDomain = ui_presentation::PresentationClockDomain::WorldScaled;
        slot.sourceExtent = Vec2(128.0f, 128.0f);
        slot.required = true;
        auto doc = ui.MountDocumentBindingTable(slot.sourceWorldKey, 1u, 1u, 1u, 1u, {&slot, 1u});
        VERIFY(doc.IsOk());
        ui.AdvanceClocks(0.1, false);
        VERIFY(ui.PrepareFrame(1u).IsOk());
        ui_presentation::SlotRenderGeometryInput geom{};
        geom.contentSizePhysical = slot.sourceExtent;
        geom.dpr = geom.rmlEffectiveOpacity = 1.0f;
        geom.visible = true;
        const auto before = graphics.Items().Size();
        VERIFY(ui.RenderSlotInPlace(doc.Value(), geom, &graphics).IsOk());
        VERIFY(graphics.Items().Size() == before + mirrored);
        VERIFY(ui.FinalizeAndPublishFrame(1u).IsOk());
        VERIFY(live.Advance(world, 2u, 0.0f).IsOk());
        ui.AdvanceClocks(0.1, true);
        VERIFY(ui.PrepareFrame(2u).IsOk());
        live.SetInterleave(&weapon, &SlotWeapon::Emit);
        VERIFY(ui.RenderSlotInPlace(doc.Value(), geom, &graphics).IsOk());
        VERIFY(weapon.calls == 5u && weapon.canvas == 2u);
        VERIFY(graphics.Items().Size() == before + 2u * mirrored + 1u);
        VERIFY(graphics.Items()[before + mirrored + weapon.part].sourceTexture == weapon.texture);
        live.SetInterleave(nullptr, nullptr);
        VERIFY(ui.FinalizeAndPublishFrame(2u).IsOk());
        VERIFY(ui.CloseDocument(doc.Value(), 2u).IsOk());
        VERIFY(live.Snapshot(hero.Value())->poseVersion == poseVersion);
        ui.Reset();
        std::printf("UI Direct first frame and paused mirror: %zu mesh draws\n", graphics.Items().Size() - before);
#endif
        const auto destroy = scene::SceneCommand::MakeDestroy(alloc, hero.Value());
        VERIFY(world.CommitBatch({&destroy, 1u}, nullptr).IsOk());
        VERIFY(!live.HasLiveActor(world, hero.Value()));
        VERIFY(!live.HasSplit(world, hero.Value(), 30u));
        VERIFY(live.SocketAtCommand(world, hero.Value(), 2u).Code() == ErrorCode::StaleLease);
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        VERIFY(!preview.HasActor(hero.Value().world, hero.Value().local.raw));
        VERIFY(!preview.AwaitingFirstPose(hero.Value().world, hero.Value().local.raw));
#endif
        VERIFY(live.Advance(world, 3u, 0.1f).IsOk());
        VERIFY(live.Snapshot(hero.Value()) == nullptr);
        VERIFY(live.Socket(world, hero.Value(), 2u).IsErr());
        VERIFY(live.Snapshot(other.Value()) != nullptr);
        live.ClearActors();
        VERIFY(!live.HasActor(other.Value()));
        VERIFY(live.Snapshot(other.Value()) == nullptr && pages.count == 4u);
        sceneOwner = MakeUnique<scene::PresentationScene>(alloc, PackWorld(1u, 2u), 8u, registry, alloc);
        VERIFY(sceneOwner);
        auto& replacement = *sceneOwner;
        VERIFY(replacement.Initialize().IsOk());
        const auto newHero = replacement.SpawnEntity(cmd.uuid, Transform2D::Identity());
        VERIFY(newHero.IsOk());
        VERIFY(live.Execute(replacement, cmd).Code() == ErrorCode::StaleLease);
        cmd.entity = newHero.Value();
        VERIFY(live.Execute(replacement, cmd).IsOk());
        VERIFY(!live.HasSplit(replacement, cmd.entity, 30u));
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        VERIFY(preview.AwaitingFirstPose(cmd.entity.world, cmd.entity.local.raw));
        VERIFY(!preview.AwaitingFirstPose(hero.Value().world, cmd.entity.local.raw));
#endif
        VERIFY(live.Advance(replacement, 1u, 0.1f).IsOk());
        VERIFY(!live.AwaitingFirstPose(replacement, cmd.entity));
        VERIFY(live.Snapshot(cmd.entity) != nullptr && live.Snapshot(other.Value()) == nullptr);
        cmd.uuid = {1u, 4u};
        const auto pending = replacement.SpawnEntity(cmd.uuid, Transform2D::Identity());
        VERIFY(pending.IsOk());
        cmd.entity = pending.Value();
        VERIFY(live.Execute(replacement, cmd).IsOk() && live.AwaitingFirstPose(replacement, cmd.entity));
        const auto remove = scene::SceneCommand::MakeDestroy(alloc, cmd.entity);
        VERIFY(replacement.CommitBatch({&remove, 1u}, nullptr).IsOk());
        VERIFY(!live.AwaitingFirstPose(replacement, cmd.entity));
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        VERIFY(!preview.AwaitingFirstPose(cmd.entity.world, cmd.entity.local.raw));
#endif
        cmd.uuid = {1u, 5u};
        const auto errorActor = replacement.SpawnEntity(cmd.uuid, Transform2D::Identity());
        VERIFY(errorActor.IsOk());
        cmd.entity = errorActor.Value();
        VERIFY(live.Execute(replacement, cmd).IsOk() && live.AwaitingFirstPose(replacement, cmd.entity));
        cmd.action = SpineAction::Socket;
        cmd.key = 2u;
        VERIFY(live.Execute(replacement, cmd).IsOk());
        VERIFY(live.Advance(replacement, 0u, 0.0f).IsErr());
        VERIFY(live.SocketAtCommand(replacement, cmd.entity, 2u).Code() == ErrorCode::InvalidState);
        VERIFY(!live.AwaitingFirstPose(replacement, cmd.entity) && !live.Snapshot(cmd.entity));

        // Wave 11 RuntimeSpine ergonomics smoke on live NPAC-mounted hero (mix rules, composite skin, events, bone socket).
        const auto w11Entity = replacement.SpawnEntity({1u, 6u}, Transform2D::Translation(Vec2(100.0f, 50.0f)));
        VERIFY(w11Entity.IsOk());
        SpineActionRequest w11Cmd{};
        w11Cmd.action = SpineAction::Play;
        w11Cmd.entity = w11Entity.Value();
        w11Cmd.uuid = {1u, 6u};
        w11Cmd.assetGuid = 0x23u;
        w11Cmd.key = 2u; // idle
        w11Cmd.loop = true;
        VERIFY(live.Execute(replacement, w11Cmd).IsOk());
        VERIFY(live.SetDefaultMixDuration(replacement, w11Entity.Value(), 0.12f).IsOk());
        VERIFY(live.SetMixDuration(replacement, w11Entity.Value(), StringView("idle"), StringView("run"), 0.22f).IsOk());
        VERIFY(live.SetMixDuration(replacement, w11Entity.Value(), StringView("idle"), StringView("run"), -0.1f).Code() ==
               ErrorCode::InvalidArgument);
        const auto qMix = live.QueryMixDuration(replacement, w11Entity.Value(), StringView("idle"), StringView("run"));
        VERIFY(qMix.IsOk() && fabsf(qMix.Value() - 0.22f) < 1e-5f);
        VERIFY(live.PlayAnimationByName(replacement, w11Entity.Value(), 0u, StringView("idle"), true).IsOk());
        VERIFY(live.PlayAnimationByName(replacement, w11Entity.Value(), 0u, StringView("run"), true).IsOk());
        const auto appliedMix = live.QueryLastAppliedMixDuration(replacement, w11Entity.Value(), 0u);
        VERIFY(appliedMix.IsOk() && fabsf(appliedMix.Value() - 0.22f) < 1e-5f);

        spine_2d::SpineCompositeSkinSpec validSkin{};
        VERIFY(validSkin.AddLayer(StringView("base")).IsOk());
        VERIFY(validSkin.AddLayer(StringView("armor.red")).IsOk());
        VERIFY(live.ApplyCompositeSkin(replacement, w11Entity.Value(), validSkin).IsOk());
        spine_2d::SpineCompositeSkinSpec badSkin{};
        VERIFY(badSkin.AddLayer(StringView("base")).IsOk());
        VERIFY(badSkin.AddLayer(StringView("missing_layer")).IsOk());
        VERIFY(live.ApplyCompositeSkin(replacement, w11Entity.Value(), badSkin).Code() == ErrorCode::NotFound);
        const auto activeSkin = live.QueryActiveCompositeSkin(replacement, w11Entity.Value());
        VERIFY(activeSkin.IsOk() && activeSkin.Value().LayerCount() == 2u &&
               activeSkin.Value().Layer(0u) == StringView("base") &&
               activeSkin.Value().Layer(1u) == StringView("armor.red"));

        // Advance past run's 0.25s footstep event, inspect queue, then verify zero-step redraw invariance.
        VERIFY(live.Advance(replacement, 2u, 0.30f).IsOk());
        const auto* rtEvents = live.AnimationEvents(replacement, w11Entity.Value());
        VERIFY(rtEvents != nullptr && rtEvents->Count() == 1u &&
               (*rtEvents)[0u].name.Equals(StringView("footstep")) &&
               fabsf((*rtEvents)[0u].timeSec - 0.25f) < 1e-4f);
        const uint64_t evalsBeforeRedraw = live.PoseEvaluations();
        VERIFY(live.Advance(replacement, 3u, 0.0f).IsOk());
        VERIFY(live.PoseEvaluations() == evalsBeforeRedraw);
        VERIFY(live.AnimationEvents(replacement, w11Entity.Value())->IsEmpty());

        spine_2d::SpineBoneSocketTransform handSocket{};
        VERIFY(live.QueryBoneSocketTransform(replacement, w11Entity.Value(), StringView("hand"), handSocket).IsOk());
        VERIFY(handSocket.active && fabsf(handSocket.x - 120.0f) < 0.05f && fabsf(handSocket.y - 40.0f) < 0.05f);
        VERIFY(fabsf(handSocket.rotationRad + 1.5707963f) < 0.01f);
        VERIFY(fabsf(handSocket.scaleX - 1.0f) < 0.01f && fabsf(handSocket.scaleY - 1.0f) < 0.01f);
        VERIFY(live.QueryBoneSocketTransform(replacement, w11Entity.Value(), StringView("no_such_bone"), handSocket)
                   .Code() == ErrorCode::NotFound);

        VERIFY(pages.count == 4u);
        std::printf("NPAC official Spine: pages=%u worldDraws=%zu mirroredDraws=%zu\n", pages.count, draws, mirrored);
    }
    VERIFY(pages.count == 0u && pages.conversionOk);
    return true;
}

bool CheckWave11ErgonomicsUnitAndBridge(AllocatorContext alloc) noexcept {
    using namespace nova::spine_2d;

    // 1. Standalone SpineMixRuleTable: deterministic queries, fail-closed NaN/Inf/negative, bounded zero-alloc capacity.
    {
        SpineMixRuleTable table{};
        VERIFY(table.DefaultMixDuration() == 0.0f && table.RuleCount() == 0u);
        VERIFY(table.SetDefaultMixDuration(0.15f).IsOk());
        VERIFY(fabsf(table.DefaultMixDuration() - 0.15f) < 1e-6f);
        VERIFY(fabsf(table.QueryMixDuration(StringView("idle"), StringView("jump")) - 0.15f) < 1e-6f);

        VERIFY(table.SetMixDuration(StringView("idle"), StringView("run"), 0.25f).IsOk());
        VERIFY(table.SetMixDuration(StringView("run"), StringView("attack"), 0.08f).IsOk());
        VERIFY(table.SetMixDuration(StringView("attack"), StringView("idle"), 0.20f).IsOk());
        VERIFY(table.RuleCount() == 3u);
        VERIFY(table.HasExplicitRule(StringView("idle"), StringView("run")));
        VERIFY(!table.HasExplicitRule(StringView("run"), StringView("idle")));
        VERIFY(fabsf(table.QueryMixDuration(StringView("idle"), StringView("run")) - 0.25f) < 1e-6f);
        VERIFY(fabsf(table.QueryMixDuration(StringView("run"), StringView("attack")) - 0.08f) < 1e-6f);
        VERIFY(fabsf(table.QueryMixDuration(StringView("attack"), StringView("idle")) - 0.20f) < 1e-6f);
        VERIFY(fabsf(table.QueryMixDuration(StringView("run"), StringView("idle")) - 0.15f) < 1e-6f);

        // Overwrite existing rule in-place without growing count; normalize -0.0f to +0.0f.
        VERIFY(table.SetMixDuration(StringView("idle"), StringView("run"), -0.0f).IsOk());
        VERIFY(table.RuleCount() == 3u);
        const float zeroMix = table.QueryMixDuration(StringView("idle"), StringView("run"));
        VERIFY(zeroMix == 0.0f && !std::signbit(zeroMix));
        VERIFY(table.SetMixDuration(StringView("idle"), StringView("run"), 0.18f).IsOk());

        // Fail-closed checks: NaN, +Inf, -Inf, negative, empty name, oversized name leave prior state intact.
        const float nanVal = std::numeric_limits<float>::quiet_NaN();
        const float posInf = std::numeric_limits<float>::infinity();
        const float negInf = -std::numeric_limits<float>::infinity();
        VERIFY(table.SetDefaultMixDuration(nanVal).Code() == ErrorCode::InvalidArgument);
        VERIFY(table.SetDefaultMixDuration(posInf).Code() == ErrorCode::InvalidArgument);
        VERIFY(table.SetDefaultMixDuration(negInf).Code() == ErrorCode::InvalidArgument);
        VERIFY(table.SetDefaultMixDuration(-0.001f).Code() == ErrorCode::InvalidArgument);
        VERIFY(fabsf(table.DefaultMixDuration() - 0.15f) < 1e-6f);

        VERIFY(table.SetMixDuration(StringView("idle"), StringView("run"), nanVal).Code() == ErrorCode::InvalidArgument);
        VERIFY(table.SetMixDuration(StringView("idle"), StringView("run"), posInf).Code() == ErrorCode::InvalidArgument);
        VERIFY(table.SetMixDuration(StringView("idle"), StringView("run"), negInf).Code() == ErrorCode::InvalidArgument);
        VERIFY(table.SetMixDuration(StringView("idle"), StringView("run"), -0.05f).Code() == ErrorCode::InvalidArgument);
        VERIFY(table.SetMixDuration(StringView(""), StringView("run"), 0.1f).Code() == ErrorCode::InvalidArgument);
        VERIFY(table.SetMixDuration(StringView("idle"), StringView(""), 0.1f).Code() == ErrorCode::InvalidArgument);
        char tooLong[kMaxEventTextBytes + 2u]{};
        for (uint32_t i = 0u; i < kMaxEventTextBytes; ++i) tooLong[i] = 'a';
        VERIFY(table.SetMixDuration(StringView(tooLong, kMaxEventTextBytes), StringView("run"), 0.1f).Code() ==
               ErrorCode::InvalidArgument);
        VERIFY(fabsf(table.QueryMixDuration(StringView("idle"), StringView("run")) - 0.18f) < 1e-6f);

        VERIFY(table.RemoveMixDuration(StringView("attack"), StringView("idle")));
        VERIFY(!table.HasExplicitRule(StringView("attack"), StringView("idle")));
        VERIFY(fabsf(table.QueryMixDuration(StringView("attack"), StringView("idle")) - 0.15f) < 1e-6f);

        // Bounded capacity check.
        table.ClearRules();
        for (uint32_t i = 0u; i < kMaxMixRules; ++i) {
            char name[16]{};
            const int n = std::snprintf(name, sizeof(name), "anim_%u", i);
            VERIFY(n > 0);
            VERIFY(table.SetMixDuration(StringView(name, static_cast<size_t>(n)), StringView("target"), 0.1f).IsOk());
        }
        VERIFY(table.RuleCount() == kMaxMixRules);
        VERIFY(table.SetMixDuration(StringView("overflow"), StringView("target"), 0.1f).Code() ==
               ErrorCode::OutOfCapacity);
        VERIFY(table.RuleCount() == kMaxMixRules);
    }

    // 2. Standalone SpineCompositeSkinSpec & SpineAnimationEventQueue bounds checks.
    {
        SpineCompositeSkinSpec spec{};
        VERIFY(spec.AddLayer(StringView("")).Code() == ErrorCode::InvalidArgument);
        char tooLong[kMaxEventTextBytes + 2u]{};
        for (uint32_t i = 0u; i < kMaxEventTextBytes; ++i) tooLong[i] = 's';
        VERIFY(spec.AddLayer(StringView(tooLong, kMaxEventTextBytes)).Code() == ErrorCode::InvalidArgument);
        for (uint32_t i = 0u; i < kMaxCompositeSkinLayers; ++i) {
            char layer[16]{};
            const int n = std::snprintf(layer, sizeof(layer), "layer_%u", i);
            VERIFY(n > 0);
            VERIFY(spec.AddLayer(StringView(layer, static_cast<size_t>(n))).IsOk());
        }
        VERIFY(spec.LayerCount() == kMaxCompositeSkinLayers);
        VERIFY(spec.AddLayer(StringView("extra")).Code() == ErrorCode::OutOfCapacity);

        SpineAnimationEventQueue q{};
        VERIFY(q.IsEmpty() && q.Count() == 0u && q.DroppedCount() == 0u);
        for (uint32_t i = 0u; i < kMaxAnimationEventsPerStep; ++i) {
            SpineAnimationEvent ev{};
            ev.name.Assign(StringView("tick"));
            ev.intValue = static_cast<int32_t>(i);
            VERIFY(q.Push(ev).IsOk());
        }
        SpineAnimationEvent overflowEv{};
        overflowEv.name.Assign(StringView("dropped"));
        VERIFY(q.Push(overflowEv).Code() == ErrorCode::OutOfCapacity);
        VERIFY(q.Count() == kMaxAnimationEventsPerStep && q.DroppedCount() == 1u);
        FixedArray<SpineAnimationEvent, 4u> batch{};
        VERIFY(q.Drain(batch.AsSpan()) == 4u);
        VERIFY(batch[0u].intValue == 0 && batch[3u].intValue == 3);
        VERIFY(q.Count() == kMaxAnimationEventsPerStep - 4u && q[0u].intValue == 4);
    }

#if NOVA_SPINE_VENDOR_RUNTIME
    // 3. Full official Spine 4.2 bridge test covering:
    //    - Mix table crossfade transitions (idle -> run -> attack)
    //    - Composite equipment skins (base_body + armor_gold + weapon_blade) & missing-layer atomic rollback
    //    - Deterministic multi-event queue (footstep, hit_frame, vfx_trigger) + zero-step redraw invariance
    //    - Bone socket world-space transform query (x, y, rotationRad, scaleX, scaleY) on live animated bones
    static constexpr char kRichAtlas[] =
        "\npage0.png\n"
        "size: 256, 256\n"
        "format: RGBA8888\n"
        "filter: Linear, Linear\n"
        "repeat: none\n"
        "pma: true\n"
        "body_tex\n"
        "  bounds: 0, 0, 64, 64\n"
        "blade_tex\n"
        "  bounds: 64, 0, 64, 64\n"
        "\npage1.png\n"
        "size: 256, 256\n"
        "format: RGBA8888\n"
        "filter: Linear, Linear\n"
        "repeat: none\n"
        "pma: true\n"
        "armor_tex\n"
        "  bounds: 0, 0, 64, 64\n";

    static constexpr char kRichJson[] = R"json({
        "skeleton":{"spine":"4.2.43"},
        "bones":[
            {"name":"root"},
            {"name":"hand","parent":"root","x":20,"y":10,"rotation":90},
            {"name":"weapon_socket","parent":"hand","x":10,"y":0,"scaleX":2,"scaleY":0.5}
        ],
        "slots":[
            {"name":"body","bone":"root","attachment":"body_att"},
            {"name":"armor","bone":"root","attachment":"armor_att"},
            {"name":"weapon","bone":"weapon_socket","attachment":"weapon_att"}
        ],
        "skins":[
            {"name":"default","attachments":{}},
            {"name":"base","attachments":{}},
            {"name":"armor.red","attachments":{}},
            {"name":"weapon.iron","attachments":{}},
            {"name":"base_body","attachments":{
                "body":{"body_att":{"path":"body_tex","width":20,"height":20}}}},
            {"name":"armor_gold","attachments":{
                "armor":{"armor_att":{"path":"armor_tex","width":24,"height":24}}}},
            {"name":"weapon_blade","attachments":{
                "weapon":{"weapon_att":{"path":"blade_tex","width":32,"height":8}}}}
        ],
        "events":{
            "footstep":{"int":1,"float":0.4,"string":"stone_left"},
            "hit_frame":{"int":42,"float":1.25,"string":"slash_heavy"},
            "vfx_trigger":{"int":7,"float":0.75,"string":"spark_burst"}
        },
        "animations":{
            "idle":{
                "bones":{"root":{"translate":[{"time":0,"x":0,"y":0},{"time":1.0,"x":0,"y":0}]}}
            },
            "run":{
                "bones":{"root":{"translate":[{"time":0,"x":40,"y":0},{"time":0.5,"x":40,"y":0}]}},
                "events":[
                    {"time":0.10,"name":"footstep","int":1,"float":0.4,"string":"stone_left"},
                    {"time":0.20,"name":"hit_frame","int":42,"float":1.25,"string":"slash_heavy"},
                    {"time":0.30,"name":"vfx_trigger","int":7,"float":0.75,"string":"spark_burst"}
                ]
            },
            "attack":{
                "bones":{
                    "root":{"translate":[{"time":0,"x":0,"y":0},{"time":0.8,"x":0,"y":0}]},
                    "hand":{"rotate":[{"time":0,"value":0},{"time":0.4,"value":-45}]}
                },
                "events":[
                    {"time":0.15,"name":"hit_frame","int":99,"float":2.5,"string":"crit_strike"}
                ]
            }
        }
    })json";

    spine::Spn1PageEntry pages[2]{};
    for (uint32_t i = 0u; i < 2u; ++i) {
        pages[i].textureGuid = 0x41u + i;
        pages[i].width = pages[i].height = 256u;
        pages[i].srcEncoding = spine::Spn1ColorEncoding::Straight;
        pages[i].uploadEncoding = spine::Spn1ColorEncoding::Premultiplied;
        pages[i].filter = spine::Spn1FilterMode::Linear;
        pages[i].wrapU = pages[i].wrapV = spine::Spn1WrapMode::Clamp;
    }
    spine::Spn1BuildSpec spec{};
    spec.format = spine::Spn1Format::Json;
    spec.exportMajor = 4u;
    spec.exportMinor = 2u;
    spec.exportPatch = 43u;
    spec.scale = 1.0f;
    spec.requiredCapabilities = 0u;
    spec.skeletonBytes = {reinterpret_cast<const uint8_t*>(kRichJson), sizeof(kRichJson) - 1u};
    spec.atlasBytes = {reinterpret_cast<const uint8_t*>(kRichAtlas), sizeof(kRichAtlas) - 1u};
    spec.pages = {pages, 2u};
    spec.capacity = {3u, 3u, 64u, 192u, 8u, 512u, 1024u, 16u};

    Array<uint8_t> spn1(alloc);
    VERIFY(spn1.Reserve(4096u));
    for (uint32_t i = 0u; i < 4096u; ++i) VERIFY(spn1.TryPushBack(0u));
    const auto built = spine::EncodeSpn1Payload(spec, spn1.AsSpan());
    VERIFY(built.IsOk());

    spine::SpinePrivateBridge vendor;
    VERIFY(vendor.Initialize(alloc).IsOk());
    P03SpinePrivateAdapter adapter(&vendor);
    SpineBridge2D bridge;
    VERIFY(bridge.Initialize(alloc, &adapter).IsOk());

    const spine::Spn1DeclaredDependency deps[] = {{0x41u, 1u}, {0x42u, 1u}};
    const rhi::TextureHandle textures[] = {rhi::MakeHandle<rhi::TextureTag>(1u, 1u, 1u),
                                           rhi::MakeHandle<rhi::TextureTag>(1u, 2u, 1u)};
    SpineAssetLoadRequest load{};
    load.assetGuid = 0x43u;
    load.spn1Bytes = {spn1.Data(), built.Value()};
    load.declaredDependencies = {deps, 2u};
    load.pageTextures = {textures, 2u};
    VERIFY(bridge.LoadAsset(load).IsOk());

    SpineInstanceCreateDesc desc{};
    desc.worldKey = 1u;
    desc.assetGuid = load.assetGuid;
    desc.creationOrder = 1u;
    const auto instRes = bridge.CreateInstance(desc);
    VERIFY(instRes.IsOk());
    const SpineInstanceHandle hero = instRes.Value();

    // Bone socket query before any published pose fails closed with InvalidState.
    SpineBoneSocketTransform socket{};
    VERIFY(bridge.QueryBoneSocketTransform(hero, StringView("hand"), socket).Code() == ErrorCode::InvalidState);

    // --- A. Composite Equipment Skins & Missing-Layer Atomic Rollback ---
    SpineCompositeSkinSpec emptySpec{};
    VERIFY(bridge.ApplyCompositeSkin(hero, emptySpec).Code() == ErrorCode::InvalidArgument);

    SpineCompositeSkinSpec baseOnly{};
    VERIFY(baseOnly.AddLayer(StringView("base_body")).IsOk());
    VERIFY(bridge.ApplyCompositeSkin(hero, baseOnly).IsOk());
    VERIFY(bridge.QuerySkinVersion(hero).Value() == 1u);

    SpineViewportDrawList view(alloc);
    SpineViewportExtractParams vp{};
    VERIFY(bridge.SetAnimationByName(hero, 0u, StringView("idle"), true).IsOk());
    VERIFY(bridge.AdvanceInstance(hero, 1u, 0.05f).IsOk());
    VERIFY(bridge.ExtractForViewport(hero, vp, view).IsOk());
    VERIFY(view.meshChunks.Size() == 1u && view.meshChunks[0u].pageTextureGuid == 0x41u);

    // Combine base_body + armor_gold + weapon_blade: all 3 slots appear across page 0 and page 1.
    SpineCompositeSkinSpec fullEquip{};
    VERIFY(fullEquip.AddLayer(StringView("base_body")).IsOk());
    VERIFY(fullEquip.AddLayer(StringView("armor_gold")).IsOk());
    VERIFY(fullEquip.AddLayer(StringView("weapon_blade")).IsOk());
    VERIFY(bridge.ApplyCompositeSkin(hero, fullEquip).IsOk());
    VERIFY(bridge.QuerySkinVersion(hero).Value() == 2u);
    VERIFY(bridge.AdvanceInstance(hero, 2u, 0.05f).IsOk());
    VERIFY(bridge.ExtractForViewport(hero, vp, view).IsOk());
    VERIFY(view.meshChunks.Size() == 3u);
    VERIFY(view.meshChunks[0u].pageTextureGuid == 0x41u);
    VERIFY(view.meshChunks[1u].pageTextureGuid == 0x42u);
    VERIFY(view.meshChunks[2u].pageTextureGuid == 0x41u);

    // Missing layer in composite spec must fail pre-validation and keep fullEquip intact (atomic rollback!).
    SpineCompositeSkinSpec brokenEquip{};
    VERIFY(brokenEquip.AddLayer(StringView("base_body")).IsOk());
    VERIFY(brokenEquip.AddLayer(StringView("armor_gold")).IsOk());
    VERIFY(brokenEquip.AddLayer(StringView("mythril_wings_missing")).IsOk());
    VERIFY(bridge.ApplyCompositeSkin(hero, brokenEquip).Code() == ErrorCode::NotFound);
    VERIFY(bridge.QuerySkinVersion(hero).Value() == 2u);
    const auto activeAfterFail = bridge.QueryActiveCompositeSkin(hero);
    VERIFY(activeAfterFail.IsOk() && activeAfterFail.Value().LayerCount() == 3u &&
           activeAfterFail.Value().Layer(0u) == StringView("base_body") &&
           activeAfterFail.Value().Layer(1u) == StringView("armor_gold") &&
           activeAfterFail.Value().Layer(2u) == StringView("weapon_blade"));
    VERIFY(bridge.AdvanceInstance(hero, 3u, 0.05f).IsOk());
    VERIFY(bridge.ExtractForViewport(hero, vp, view).IsOk());
    VERIFY(view.meshChunks.Size() == 3u);
    VERIFY(view.meshChunks[0u].pageTextureGuid == 0x41u && view.meshChunks[1u].pageTextureGuid == 0x42u &&
           view.meshChunks[2u].pageTextureGuid == 0x41u);

    // --- B. Mix Table Transitions (idle -> run -> attack) with smooth deterministic crossfade ---
    SpineMixRuleTable mixTable{};
    VERIFY(mixTable.SetDefaultMixDuration(0.12f).IsOk());
    VERIFY(mixTable.SetMixDuration(StringView("idle"), StringView("run"), 0.25f).IsOk());
    VERIFY(mixTable.SetMixDuration(StringView("run"), StringView("attack"), 0.08f).IsOk());
    VERIFY(mixTable.SetMixDuration(StringView("attack"), StringView("idle"), 0.20f).IsOk());
    VERIFY(bridge.SetMixRuleTable(hero, mixTable).IsOk());

    VERIFY(bridge.SetAnimationByName(hero, 0u, StringView("nonexistent_anim"), true).Code() == ErrorCode::NotFound);
    VERIFY(bridge.SetAnimationByName(hero, 0u, StringView("run"), true).IsOk());
    VERIFY(fabsf(bridge.QueryLastAppliedMixDuration(hero, 0u).Value() - 0.25f) < 1e-6f);

    // Step 0.125s (halfway through 0.25s idle->run crossfade): root X should be blended smoothly (~20, strictly in (5, 35))!
    VERIFY(bridge.AdvanceInstance(hero, 4u, 0.125f).IsOk());
    SpineBoneSocketTransform rootMidMix{};
    VERIFY(bridge.QueryBoneSocketTransform(hero, StringView("root"), rootMidMix).IsOk());
    VERIFY(rootMidMix.x > 15.0f && rootMidMix.x < 25.0f && fabsf(rootMidMix.y) < 0.01f);

    // Step another 0.225s (total run time = 0.35s, past mix completion and all 3 run events: 0.10, 0.20, 0.30).
    // Note: footstep at 0.10 fired during step 4 (0 -> 0.125s), hit_frame (0.20) & vfx_trigger (0.30) fire during step 5!
    const auto* qStep4 = bridge.AnimationEventQueue(hero);
    VERIFY(qStep4 != nullptr && qStep4->Count() == 1u);
    VERIFY((*qStep4)[0u].name.Equals(StringView("footstep")) && (*qStep4)[0u].intValue == 1 &&
           fabsf((*qStep4)[0u].floatValue - 0.4f) < 1e-5f &&
           (*qStep4)[0u].stringValue.Equals(StringView("stone_left")) && (*qStep4)[0u].trackIndex == 0u &&
           fabsf((*qStep4)[0u].timeSec - 0.10f) < 1e-4f);

    VERIFY(bridge.AdvanceInstance(hero, 5u, 0.225f).IsOk());
    // After mix finishes (t=0.35s > 0.25s), root X reaches full run target (40.0).
    SpineBoneSocketTransform rootFullRun{};
    VERIFY(bridge.QueryBoneSocketTransform(hero, StringView("root"), rootFullRun).IsOk());
    VERIFY(fabsf(rootFullRun.x - 40.0f) < 0.05f);

    // --- C. Deterministic Animation Event Queue + Zero-Step Redraw Invariance ---
    const auto* qStep5 = bridge.AnimationEventQueue(hero);
    VERIFY(qStep5 != nullptr && qStep5->Count() == 2u);
    VERIFY((*qStep5)[0u].name.Equals(StringView("hit_frame")) && (*qStep5)[0u].intValue == 42 &&
           fabsf((*qStep5)[0u].floatValue - 1.25f) < 1e-5f &&
           (*qStep5)[0u].stringValue.Equals(StringView("slash_heavy")) && (*qStep5)[0u].trackIndex == 0u &&
           fabsf((*qStep5)[0u].timeSec - 0.20f) < 1e-4f);
    VERIFY((*qStep5)[1u].name.Equals(StringView("vfx_trigger")) && (*qStep5)[1u].intValue == 7 &&
           fabsf((*qStep5)[1u].floatValue - 0.75f) < 1e-5f &&
           (*qStep5)[1u].stringValue.Equals(StringView("spark_burst")) && (*qStep5)[1u].trackIndex == 0u &&
           fabsf((*qStep5)[1u].timeSec - 0.30f) < 1e-4f);
    VERIFY((*qStep5)[0u].sourceOrder < (*qStep5)[1u].sourceOrder);

    // Pure viewport redraw & duplicate-seq Advance must NOT duplicate events or re-evaluate pose.
    const uint64_t evalsAtStep5 = bridge.QueryDiagnostics().totalPoseEvaluations;
    VERIFY(bridge.ExtractForViewport(hero, vp, view).IsOk());
    VERIFY(bridge.ExtractForViewport(hero, vp, view).IsOk());
    VERIFY(bridge.AdvanceInstance(hero, 5u, 0.0f).IsOk());
    VERIFY(bridge.QueryDiagnostics().totalPoseEvaluations == evalsAtStep5);
    VERIFY(bridge.AnimationEventQueue(hero)->Count() == 2u);

    // Drain events, then verify zero-step redraw-only observation AND new-seq zero-dt advance emit 0 events.
    FixedArray<SpineAnimationEvent, 8u> drained{};
    VERIFY(bridge.DrainAnimationEvents(hero, drained.AsSpan()) == 2u);
    VERIFY(drained[0u].name.Equals(StringView("hit_frame")) && drained[1u].name.Equals(StringView("vfx_trigger")));
    VERIFY(bridge.AnimationEventQueue(hero)->IsEmpty());

    nova::presentation::time::WorldTimeObservation redrawObs{};
    redrawObs.presentationUpdateSeq = 6u;
    redrawObs.isRedrawOnly = true;
    VERIFY(bridge.AdvanceInstanceFromTimeObservation(hero, redrawObs).IsOk());
    VERIFY(bridge.QueryDiagnostics().totalPoseEvaluations == evalsAtStep5);
    VERIFY(bridge.AnimationEventQueue(hero)->IsEmpty());

    VERIFY(bridge.AdvanceInstance(hero, 6u, 0.0f).IsOk());
    VERIFY(bridge.AnimationEventQueue(hero)->IsEmpty());

    // Verify all 3 events in a single step in deterministic order + undrained redraw-only clears queue.
    VERIFY(bridge.SetAnimationByName(hero, 0u, StringView("attack"), false).IsOk());
    VERIFY(fabsf(bridge.QueryLastAppliedMixDuration(hero, 0u).Value() - 0.08f) < 1e-6f);
    VERIFY(bridge.SetAnimationByName(hero, 0u, StringView("run"), true, 0.0f).IsOk());
    VERIFY(bridge.AdvanceInstance(hero, 7u, 0.35f).IsOk());
    const auto* qAll3 = bridge.AnimationEventQueue(hero);
    VERIFY(qAll3 != nullptr && qAll3->Count() == 3u);
    VERIFY((*qAll3)[0u].name.Equals(StringView("footstep")) && (*qAll3)[1u].name.Equals(StringView("hit_frame")) &&
           (*qAll3)[2u].name.Equals(StringView("vfx_trigger")));
    VERIFY((*qAll3)[0u].sourceOrder < (*qAll3)[1u].sourceOrder && (*qAll3)[1u].sourceOrder < (*qAll3)[2u].sourceOrder);
    // Undrained queue followed by redraw-only observation must clear (no stale replay on redraw).
    redrawObs.presentationUpdateSeq = 8u;
    VERIFY(bridge.AdvanceInstanceFromTimeObservation(hero, redrawObs).IsOk());
    VERIFY(bridge.AnimationEventQueue(hero)->IsEmpty());

    // --- D. Bone Socket World-Space Transform Queries (x, y, rotationRad, scaleX, scaleY) ---
    VERIFY(bridge.SetAnimationByName(hero, 0u, StringView("attack"), false, 0.0f).IsOk());
    VERIFY(bridge.AdvanceInstance(hero, 9u, 0.40f).IsOk());
    // At attack t=0.40s: root=(0,0), hand=(20,10) with setup rot 90deg + anim -45deg = +45deg in Spine Y-up.
    // In Nova Y-down: hand position = (20, -10), rotationRad = -pi/4 (-45deg), scale = (1, 1).
    // weapon_socket is child of hand at local (+10, 0) with scale (2.0, 0.5):
    //   Spine pos = (20 + 10*cos(45deg), 10 + 10*sin(45deg)) = (27.07107, 17.07107)
    //   Nova pos  = (27.07107, -17.07107), rotationRad = -pi/4, scaleX = 2.0, scaleY = 0.5!
    SpineBoneSocketTransform handSock{};
    VERIFY(bridge.QueryBoneSocketTransform(hero, StringView("hand"), handSock).IsOk());
    VERIFY(handSock.active && fabsf(handSock.x - 20.0f) < 0.05f && fabsf(handSock.y + 10.0f) < 0.05f);
    VERIFY(fabsf(handSock.rotationRad + 0.78539816f) < 0.01f);
    VERIFY(fabsf(handSock.scaleX - 1.0f) < 0.01f && fabsf(handSock.scaleY - 1.0f) < 0.01f);

    SpineBoneSocketTransform weaponSock{};
    VERIFY(bridge.QueryBoneSocketTransform(hero, StringView("weapon_socket"), weaponSock).IsOk());
    VERIFY(weaponSock.active);
    VERIFY(fabsf(weaponSock.x - 27.07107f) < 0.05f && fabsf(weaponSock.y + 17.07107f) < 0.05f);
    VERIFY(fabsf(weaponSock.rotationRad + 0.78539816f) < 0.01f);
    VERIFY(fabsf(weaponSock.scaleX - 2.0f) < 0.01f && fabsf(weaponSock.scaleY - 0.5f) < 0.01f);

    // With scaled & translated host world transform H = Translation(100, 50) * Scale(2, 2):
    const Transform2D hostTransform = Transform2D(2.0f, 0.0f, 100.0f, 0.0f, 2.0f, 50.0f);
    SpineBoneSocketTransform worldWeaponSock{};
    VERIFY(bridge.QueryBoneSocketTransform(hero, StringView("weapon_socket"), worldWeaponSock, hostTransform).IsOk());
    VERIFY(fabsf(worldWeaponSock.x - (100.0f + 2.0f * 27.07107f)) < 0.05f);
    VERIFY(fabsf(worldWeaponSock.y - (50.0f - 2.0f * 17.07107f)) < 0.05f);
    VERIFY(fabsf(worldWeaponSock.rotationRad + 0.78539816f) < 0.01f);
    VERIFY(fabsf(worldWeaponSock.scaleX - 4.0f) < 0.01f && fabsf(worldWeaponSock.scaleY - 1.0f) < 0.01f);

    // Reflected host transform H = Scale(-1, 1) flips handedness cleanly (scaleY < 0).
    const Transform2D reflectedHost = Transform2D(-1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f);
    SpineBoneSocketTransform mirroredSock{};
    VERIFY(bridge.QueryBoneSocketTransform(hero, StringView("hand"), mirroredSock, reflectedHost).IsOk());
    VERIFY(fabsf(mirroredSock.x + 20.0f) < 0.05f && fabsf(mirroredSock.y + 10.0f) < 0.05f);
    VERIFY(fabsf(mirroredSock.scaleX - 1.0f) < 0.01f && fabsf(mirroredSock.scaleY + 1.0f) < 0.01f);

    // Fail-closed bone socket queries.
    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    VERIFY(bridge.QueryBoneSocketTransform(hero, StringView("missing_bone"), handSock).Code() == ErrorCode::NotFound);
    VERIFY(bridge.QueryBoneSocketTransform(hero, StringView(""), handSock).Code() == ErrorCode::InvalidArgument);
    VERIFY(bridge.QueryBoneSocketTransform(hero, StringView("hand"), handSock,
                                           Transform2D(nanVal, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f))
               .Code() == ErrorCode::InvalidArgument);
    VERIFY(bridge.QueryBoneSocketTransform(SpineInstanceHandle{}, StringView("hand"), handSock).Code() ==
           ErrorCode::InvalidHandle);

    VERIFY(bridge.DestroyInstance(hero).IsOk());
    VERIFY(bridge.UnloadAsset(load.assetGuid).IsOk());
    bridge.Shutdown();
    vendor.Shutdown();
    std::puts("PASS Wave 11 Spine ergonomics: mix table, composite skins + rollback, event queue + redraw invariance, bone socket");
#else
    (void)alloc;
#endif
    return true;
}
#if NOVA_SPINE_VENDOR_RUNTIME && defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
bool CheckMovingPreview(AllocatorContext alloc) noexcept {
    Array<uint8_t> npac(alloc), payload(alloc);
    VERIFY(runtime_spine_fixture::Build(alloc, npac, payload, true));
    auto catalog = asset::PresentationCatalog::Parse(alloc, npac.AsSpan(), true, payload.Size());
    VERIFY(catalog.IsOk());
    Pages pages{};
    const SpinePageStore store{&pages, &Pages::Upload, &Pages::Resolve, &Pages::Release};
    RuntimeSpine live(alloc);
    VERIFY(live.Mount(catalog.Value(), payload.AsSpan(), store, 1u, 1u).IsOk());
    scene::ComponentRegistry registry(alloc);
    auto owner = MakeUnique<scene::PresentationScene>(alloc, PackWorld(1u, 1u), 8u, registry, alloc);
    VERIFY(owner && owner->Initialize().IsOk());
    auto& scene = *owner;
    const auto hero = scene.SpawnEntity({1u, 2u}, Transform2D::Identity());
    const auto second = scene.SpawnEntity({1u, 3u}, Transform2D::Identity());
    VERIFY(hero && second);
    SpineActionRequest cmd{};
    cmd.entity = hero.Value();
    cmd.uuid = {1u, 2u};
    cmd.assetGuid = 0x23u;
    cmd.key = 4u;
    cmd.loop = true;
    VERIFY(live.Execute(scene, cmd).IsOk());
    cmd.entity = second.Value();
    cmd.uuid = {1u, 3u};
    cmd.key = 2u;
    VERIFY(live.Execute(scene, cmd).IsOk());
    render::Graphics2D graphics;
    VERIFY(graphics.Initialize(alloc).IsOk());
    SpineDrawState state{};
    state.premultiplied = rhi::MakeHandle<rhi::RenderPipelineTag>(1u, 1u, 1u);
    state.multiply = rhi::MakeHandle<rhi::RenderPipelineTag>(1u, 2u, 1u);
    state.linear = rhi::MakeHandle<rhi::SamplerTag>(1u, 1u, 1u);
    state.nearest = rhi::MakeHandle<rhi::SamplerTag>(1u, 2u, 1u);
    RuntimeSpinePreview preview;
    preview.Attach(&live, &state, [](const void* ptr, uint32_t& epoch) noexcept {
        epoch = 1u;
        return *static_cast<const SpineDrawState*>(ptr);
    }, owner);
    static ui_presentation::UiPresentationBridge bridge;
    bridge.Initialize(1u, 1u);
    bridge.RegisterSpineAdapter(&preview);
    ui_presentation::SlotBindingDesc slot{};
    slot.viewKey.Assign(StringView("hero"));
    slot.sourceWorldKey = hero.Value().world;
    slot.sourceInstanceId = hero.Value().local.raw;
    slot.sourceKind = ui_presentation::SlotSourceKind::SpineActor;
    slot.renderMode = ui_presentation::SlotRenderMode::Direct;
    slot.ownership = ui_presentation::SlotOwnership::Borrow;
    slot.clockDomain = ui_presentation::PresentationClockDomain::WorldScaled;
    slot.sourceExtent = Vec2(128.f, 128.f);
    auto doc = bridge.MountDocumentBindingTable(slot.sourceWorldKey, 1u, 1u, 1u, 1u, {&slot, 1u});
    VERIFY(doc.IsOk());
    ui_presentation::SlotRenderGeometryInput geom{};
    geom.contentSizePhysical = slot.sourceExtent;
    const auto draw = [&](uint64_t seq) noexcept -> bool {
        const auto evals = live.PoseEvaluations();
        graphics.BeginFrame();
        bridge.AdvanceClocks(0.05, false);
        VERIFY(bridge.PrepareFrame(seq).IsOk());
        VERIFY(bridge.RenderSlotInPlace(doc.Value(), geom, &graphics).IsOk());
        VERIFY(bridge.FinalizeAndPublishFrame(seq).IsOk());
        VERIFY(!graphics.HasActiveClip() && live.PoseEvaluations() == evals);
        return true;
    };
    // The fixed step may bind before the first visual update publishes a pose.
    VERIFY(draw(1u) && graphics.Items().IsEmpty());
    VERIFY(live.Advance(scene, 1u, 0.1f).IsOk());
    VERIFY(draw(2u) && !graphics.MeshVertices().IsEmpty());
    const auto* first = live.Snapshot(hero.Value());
    VERIFY(first && !first->vertices.IsEmpty());
    const auto base = first->localBounds.position;
    VERIFY(fabsf(graphics.MeshVertices()[0].x - (first->vertices[0].x - base.x)) < 0.01f);
    VERIFY(bridge.CloseDocument(doc.Value(), 2u).IsOk());
    VERIFY(live.Advance(scene, 2u, 0.05f).IsOk());
    const auto* moved = live.Snapshot(hero.Value());
    VERIFY(moved && !moved->vertices.IsEmpty());
    VERIFY(fabsf(moved->localBounds.position.x - base.x - 2.5f) < 0.01f);
    doc = bridge.MountDocumentBindingTable(slot.sourceWorldKey, 1u, 1u, 2u, 1u, {&slot, 1u});
    VERIFY(doc.IsOk());
    geom.contentOriginPhysical = Vec2(24.f, 142.f);
    geom.contentSizePhysical = Vec2(256.f, 256.f);
    geom.ancestorClipCount = 2u;
    geom.ancestorClips[0] = {10, 145, 145, 215};
    geom.ancestorClips[1] = {25, 140, 157, 245};
    geom.rmlEffectiveOpacity = 0.f;
    VERIFY(draw(3u) && graphics.Items().IsEmpty());
    geom.rmlEffectiveOpacity = 0.5f;
    VERIFY(draw(4u) && !graphics.MeshVertices().IsEmpty() && !graphics.Items().IsEmpty());
    const auto& ref = moved->vertices[0];
    const auto& point = graphics.MeshVertices()[0];
    const float x = 24.f + (ref.x - base.x) * 2.f;
    const float y = 142.f + (ref.y - base.y) * 2.f;
    std::printf("P20 moving root local=%.2f screen=(%.2f,%.2f) expected=(%.2f,%.2f)\n",
                moved->localBounds.position.x - base.x, point.x, point.y, x, y);
    VERIFY(fabsf(point.x - x) < 0.01f && fabsf(point.y - y) < 0.01f);
    VERIFY((point.colorRGBA >> 24u) == ((ref.colorRGBA >> 24u) + 1u) / 2u);
    for (const auto& item : graphics.Items()) {
        const auto* clip = graphics.TryGetClipState(item.batchKey.clipStateId);
        VERIFY(clip && !clip->empty && clip->rect.x == 25 && clip->rect.y == 145);
        VERIFY(clip->rect.width == 120u && clip->rect.height == 70u);
    }
    slot.sourceInstanceId = second.Value().local.raw;
    doc = bridge.RebindDocumentSlot(doc.Value(), 0u, slot);
    VERIFY(doc.IsOk() && draw(5u) && !graphics.MeshVertices().IsEmpty());
    const auto* idle = live.Snapshot(second.Value());
    VERIFY(idle && !idle->vertices.IsEmpty() && fabsf(idle->localBounds.position.x - base.x) > 0.01f);
    const float idleX = 24.f + (idle->vertices[0].x - idle->localBounds.position.x) * 2.f;
    VERIFY(fabsf(graphics.MeshVertices()[0].x - idleX) < 0.01f);
    VERIFY(bridge.CloseDocument(doc.Value(), 5u).IsOk());
    bridge.Reset();
    return true;
}
#endif

#if NOVA_SPINE_VENDOR_RUNTIME
// Helper: builds a valid Spine 4.2.43 JSON skeleton firing exactly `eventCount` "tick" events in one step.
bool BuildManyEventsSpn1(AllocatorContext alloc, uint32_t eventCount, Array<uint8_t>& outSpn1) noexcept {
    static constexpr char kOnePageAtlas[] =
        "\npage0.png\n"
        "size: 256, 256\n"
        "format: RGBA8888\n"
        "filter: Linear, Linear\n"
        "repeat: none\n"
        "pma: true\n"
        "body_tex\n"
        "  bounds: 0, 0, 64, 64\n";

    Array<char> json(alloc);
    auto appendStr = [&](const char* s) noexcept -> bool {
        const size_t n = std::strlen(s);
        if (json.Size() + n > json.Capacity() && !json.Reserve((json.Size() + n) * 2u + 256u)) {
            return false;
        }
        for (size_t i = 0u; i < n; ++i) {
            if (!json.TryPushBack(s[i])) return false;
        }
        return true;
    };

    if (!appendStr("{\"skeleton\":{\"spine\":\"4.2.43\"},"
                   "\"bones\":[{\"name\":\"root\"}],"
                   "\"slots\":[{\"name\":\"body\",\"bone\":\"root\",\"attachment\":\"body_att\"}],"
                   "\"skins\":[{\"name\":\"default\",\"attachments\":{"
                   "\"body\":{\"body_att\":{\"path\":\"body_tex\",\"width\":16,\"height\":16}}}}],"
                   "\"events\":{\"tick\":{\"int\":0,\"string\":\"t\"}},"
                   "\"animations\":{\"run\":{"
                   "\"bones\":{\"root\":{\"translate\":[{\"time\":0},{\"time\":0.50}]}},"
                   "\"events\":[")) {
        return false;
    }
    char entry[96]{};
    for (uint32_t i = 0u; i < eventCount; ++i) {
        const float t = 0.001f * static_cast<float>(i + 1u);
        const int n = std::snprintf(entry, sizeof(entry), "%s{\"time\":%.4f,\"name\":\"tick\",\"int\":%u}",
                                    i == 0u ? "" : ",", static_cast<double>(t), i);
        if (n <= 0 || !appendStr(entry)) return false;
    }
    if (!appendStr("]}}}")) return false;

    spine::Spn1PageEntry page{};
    page.textureGuid = 0x51u;
    page.width = page.height = 256u;
    page.srcEncoding = spine::Spn1ColorEncoding::Straight;
    page.uploadEncoding = spine::Spn1ColorEncoding::Premultiplied;
    page.filter = spine::Spn1FilterMode::Linear;
    page.wrapU = page.wrapV = spine::Spn1WrapMode::Clamp;

    spine::Spn1BuildSpec spec{};
    spec.format = spine::Spn1Format::Json;
    spec.exportMajor = 4u;
    spec.exportMinor = 2u;
    spec.exportPatch = 43u;
    spec.scale = 1.0f;
    spec.requiredCapabilities = 0u;
    spec.skeletonBytes = {reinterpret_cast<const uint8_t*>(json.Data()), json.Size()};
    spec.atlasBytes = {reinterpret_cast<const uint8_t*>(kOnePageAtlas), sizeof(kOnePageAtlas) - 1u};
    spec.pages = {&page, 1u};
    spec.capacity = {1u, 1u, 64u, 192u, 8u, 512u, 1024u, eventCount > 16u ? eventCount : 16u};

    const auto encSize = spine::ComputeSpn1EncodedSize(spec);
    if (encSize.IsErr()) return false;
    outSpn1.Clear();
    if (!outSpn1.Reserve(encSize.Value())) return false;
    for (size_t i = 0u; i < encSize.Value(); ++i) {
        if (!outSpn1.TryPushBack(0u)) return false;
    }
    const auto built = spine::EncodeSpn1Payload(spec, outSpn1.AsSpan());
    return built.IsOk() && built.Value() == encSize.Value();
}

// CORE-37 D1/D2/D3 + Round 10 JSON nullptr crash & >64/>256 event overflow regression suite.
bool CheckCore37SemanticsAndVendor42Hardening(AllocatorContext alloc) noexcept {
    using namespace nova::spine_2d;

    static constexpr char kRichAtlas[] =
        "\npage0.png\n"
        "size: 256, 256\n"
        "format: RGBA8888\n"
        "filter: Linear, Linear\n"
        "repeat: none\n"
        "pma: true\n"
        "body_tex\n"
        "  bounds: 0, 0, 64, 64\n"
        "blade_tex\n"
        "  bounds: 64, 0, 64, 64\n"
        "\npage1.png\n"
        "size: 256, 256\n"
        "format: RGBA8888\n"
        "filter: Linear, Linear\n"
        "repeat: none\n"
        "pma: true\n"
        "armor_tex\n"
        "  bounds: 0, 0, 64, 64\n";

    static constexpr char kRichJson[] = R"json({
        "skeleton":{"spine":"4.2.43"},
        "bones":[
            {"name":"root"},
            {"name":"hand","parent":"root","x":20,"y":10,"rotation":90}
        ],
        "slots":[
            {"name":"body","bone":"root","attachment":"body_att"},
            {"name":"armor","bone":"root","attachment":"armor_att"},
            {"name":"weapon","bone":"hand","attachment":"weapon_att"}
        ],
        "skins":[
            {"name":"default","attachments":{}},
            {"name":"base","attachments":{}},
            {"name":"armor.red","attachments":{}},
            {"name":"weapon.iron","attachments":{}},
            {"name":"base_body","attachments":{
                "body":{"body_att":{"path":"body_tex","width":20,"height":20}}}},
            {"name":"armor_gold","attachments":{
                "armor":{"armor_att":{"path":"armor_tex","width":24,"height":24}}}},
            {"name":"weapon_blade","attachments":{
                "weapon":{"weapon_att":{"path":"blade_tex","width":32,"height":8}}}}
        ],
        "events":{
            "footstep":{"int":0,"float":0.0,"string":""}
        },
        "animations":{
            "attack":{"bones":{"root":{"translate":[{"time":0,"x":0,"y":0},{"time":0.4,"x":0,"y":0}]}}},
            "idle":{"bones":{"root":{"translate":[{"time":0,"x":0,"y":0},{"time":1.0,"x":0,"y":0}]}}},
            "run":{
                "bones":{"root":{"translate":[{"time":0,"x":40,"y":0},{"time":0.5,"x":40,"y":0}]}},
                "events":[
                    {"time":0.10,"name":"footstep","int":1,"string":"step_a"}
                ]
            },
            "sequence_cycle":{
                "bones":{"root":{"translate":[{"time":0,"x":0,"y":0},{"time":0.4,"x":0,"y":0}]}}
            },
            "double_step":{
                "bones":{"root":{"translate":[{"time":0,"x":0,"y":0},{"time":0.3,"x":0,"y":0}]}},
                "events":[
                    {"time":0.05,"name":"footstep","int":101,"string":"left_boot"},
                    {"time":0.15,"name":"footstep","int":102,"string":"right_boot"}
                ]
            },
            "track1_step":{
                "bones":{"hand":{"translate":[{"time":0,"x":0,"y":0},{"time":0.3,"x":0,"y":0}]}},
                "events":[
                    {"time":0.10,"name":"footstep","int":201,"string":"track1_boot"}
                ]
            }
        }
    })json";

    // --- 1. Round 10 JSON nullptr crash hardening (valid atlas + malformed/incomplete JSON) ---
    {
        spine::SpinePrivateBridge vendor;
        VERIFY(vendor.Initialize(alloc).IsOk());
        static constexpr char kOnePageAtlas[] =
            "\npage0.png\n"
            "size: 256, 256\n"
            "format: RGBA8888\n"
            "filter: Linear, Linear\n"
            "repeat: none\n"
            "pma: true\n"
            "body_tex\n"
            "  bounds: 0, 0, 64, 64\n";
        spine::Spn1PageEntry p{};
        p.textureGuid = 0x61u;
        p.width = p.height = 256u;
        p.srcEncoding = spine::Spn1ColorEncoding::Straight;
        p.uploadEncoding = spine::Spn1ColorEncoding::Premultiplied;
        p.filter = spine::Spn1FilterMode::Linear;
        p.wrapU = p.wrapV = spine::Spn1WrapMode::Clamp;
        const spine::Spn1DeclaredDependency dep = {0x61u, 1u};

        struct BadJsonCase {
            const char* json;
            size_t len;
            ErrorCode expected;
        };
        static constexpr char kNullByteJson[] = "{\"skeleton\":{\"spine\":\"4.2.43\"},\0\"bones\":[{\"name\":\"root\"}]}";
        static constexpr char kBadSyntax[] = "{not valid json";
        static constexpr char kEmptyObj[] = "{}";
        static constexpr char kMissingBones[] = "{\"skeleton\":{\"spine\":\"4.2.43\"}}";
        static constexpr char kMissingBoneName[] = "{\"skeleton\":{\"spine\":\"4.2.43\"},\"bones\":[{}]}";
        static constexpr char kWrongVersion[] = "{\"skeleton\":{\"spine\":\"4.1.24\"},\"bones\":[{\"name\":\"root\"}]}";
        static constexpr char kBadBlend[] =
            "{\"skeleton\":{\"spine\":\"4.2.43\"},\"bones\":[{\"name\":\"root\"}],"
            "\"slots\":[{\"name\":\"s\",\"bone\":\"root\",\"blend\":123}]}";
        const BadJsonCase cases[] = {
            {kBadSyntax, sizeof(kBadSyntax) - 1u, ErrorCode::InvalidEncoding},
            {kEmptyObj, sizeof(kEmptyObj) - 1u, ErrorCode::InvalidEncoding},
            {kMissingBones, sizeof(kMissingBones) - 1u, ErrorCode::InvalidEncoding},
            {kMissingBoneName, sizeof(kMissingBoneName) - 1u, ErrorCode::InvalidEncoding},
            {kWrongVersion, sizeof(kWrongVersion) - 1u, ErrorCode::VersionMismatch},
            {kNullByteJson, sizeof(kNullByteJson) - 1u, ErrorCode::InvalidEncoding},
            {kBadBlend, sizeof(kBadBlend) - 1u, ErrorCode::InvalidEncoding},
        };
        for (size_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            spine::Spn1BuildSpec s{};
            s.format = spine::Spn1Format::Json;
            s.exportMajor = 4u;
            s.exportMinor = 2u;
            s.exportPatch = 43u;
            s.scale = 1.0f;
            s.skeletonBytes = {reinterpret_cast<const uint8_t*>(cases[i].json), cases[i].len};
            s.atlasBytes = {reinterpret_cast<const uint8_t*>(kOnePageAtlas), sizeof(kOnePageAtlas) - 1u};
            s.pages = {&p, 1u};
            s.capacity = {1u, 1u, 64u, 192u, 8u, 512u, 1024u, 16u};
            Array<uint8_t> buf(alloc);
            const auto sz = spine::ComputeSpn1EncodedSize(s);
            VERIFY(sz.IsOk() && buf.Reserve(sz.Value()));
            for (size_t k = 0u; k < sz.Value(); ++k) VERIFY(buf.TryPushBack(0u));
            const auto enc = spine::EncodeSpn1Payload(s, buf.AsSpan());
            VERIFY(enc.IsOk());
            const auto res = vendor.LoadAssetFromSpn1(0x70u + i, 1u, buf.AsSpan(), {&dep, 1u});
            VERIFY(res.IsErr() && res.Code() == cases[i].expected);
        }
        vendor.Shutdown();
    }

    // --- 2. CORE-37 P1 (D1/D2), P2 (multi-view once), P3 (same name distinct sourceOrder) ---
    {
        spine::Spn1PageEntry pages[2]{};
        for (uint32_t i = 0u; i < 2u; ++i) {
            pages[i].textureGuid = 0x51u + i;
            pages[i].width = pages[i].height = 256u;
            pages[i].srcEncoding = spine::Spn1ColorEncoding::Straight;
            pages[i].uploadEncoding = spine::Spn1ColorEncoding::Premultiplied;
            pages[i].filter = spine::Spn1FilterMode::Linear;
            pages[i].wrapU = pages[i].wrapV = spine::Spn1WrapMode::Clamp;
        }
        spine::Spn1BuildSpec spec{};
        spec.format = spine::Spn1Format::Json;
        spec.exportMajor = 4u;
        spec.exportMinor = 2u;
        spec.exportPatch = 43u;
        spec.scale = 1.0f;
        spec.skeletonBytes = {reinterpret_cast<const uint8_t*>(kRichJson), sizeof(kRichJson) - 1u};
        spec.atlasBytes = {reinterpret_cast<const uint8_t*>(kRichAtlas), sizeof(kRichAtlas) - 1u};
        spec.pages = {pages, 2u};
        spec.capacity = {2u, 3u, 64u, 192u, 8u, 512u, 1024u, 16u};
        Array<uint8_t> spn1(alloc);
        const auto sz = spine::ComputeSpn1EncodedSize(spec);
        VERIFY(sz.IsOk() && spn1.Reserve(sz.Value()));
        for (size_t k = 0u; k < sz.Value(); ++k) VERIFY(spn1.TryPushBack(0u));
        VERIFY(spine::EncodeSpn1Payload(spec, spn1.AsSpan()).IsOk());

        spine::SpinePrivateBridge vendor;
        spine::SpineBridgeConfig vCfg{};
        vCfg.maxWorkingDomains = 2u;
        vCfg.isolationPolicy = spine::SpineSequenceIsolationPolicy::IsolatedWorkingCopies;
        VERIFY(vendor.Initialize(alloc, vCfg).IsOk());
        P03SpinePrivateAdapter adapter(&vendor);
        SpineBridge2D bridge;
        VERIFY(bridge.Initialize(alloc, &adapter).IsOk());

        const spine::Spn1DeclaredDependency deps[] = {{0x51u, 1u}, {0x52u, 1u}};
        const rhi::TextureHandle textures[] = {rhi::MakeHandle<rhi::TextureTag>(1u, 1u, 1u),
                                               rhi::MakeHandle<rhi::TextureTag>(1u, 2u, 1u)};
        SpineAssetLoadRequest load{};
        load.assetGuid = 0x53u;
        load.spn1Bytes = spn1.AsSpan();
        load.declaredDependencies = {deps, 2u};
        load.pageTextures = {textures, 2u};
        VERIFY(bridge.LoadAsset(load).IsOk());

        SpineInstanceCreateDesc desc{};
        desc.worldKey = 1u;
        desc.assetGuid = load.assetGuid;
        desc.creationOrder = 1u;
        const auto heroRes = bridge.CreateInstance(desc);
        VERIFY(heroRes.IsOk());
        const SpineInstanceHandle hero = heroRes.Value();

        // Setup initial 1-layer skin + idle animation + mix rule idle -> run (0.25s).
        SpineCompositeSkinSpec baseOnly{};
        VERIFY(baseOnly.AddLayer(StringView("base_body")).IsOk());
        VERIFY(bridge.ApplyCompositeSkin(hero, baseOnly).IsOk());
        VERIFY(bridge.SetMixDuration(hero, StringView("idle"), StringView("run"), 0.25f).IsOk());
        VERIFY(bridge.SetAnimationByName(hero, 0u, StringView("idle"), true).IsOk());
        VERIFY(bridge.AdvanceInstance(hero, 1u, 0.05f).IsOk());
        VERIFY(bridge.TryGetPublishedSnapshot(hero)->skinVersion == 1u);
        VERIFY(bridge.TryGetPublishedSnapshot(hero)->segments.Size() == 1u);

        // P1b (D1): Prepare & execute async job BEFORE mix + 3-layer composite skin swap;
        // verify sync Advance succeeds, then late stale async commit is DROPPED without overwriting!
        const auto jobOld = bridge.PrepareAsyncEvalJob(hero, 2u, 0.05f);
        VERIFY(jobOld.IsOk());
        SpineAsyncEvalResult resOld(alloc);
        VERIFY(bridge.ExecuteAsyncEvalJob(jobOld.Value(), resOld).IsOk());
        VERIFY(vendor.WorkingDomainStats().activeDomainLeases == 0u);

        VERIFY(bridge.SetAnimationByName(hero, 0u, StringView("run"), true).IsOk());
        VERIFY(fabsf(bridge.QueryLastAppliedMixDuration(hero, 0u).Value() - 0.25f) < 1e-5f);
        SpineCompositeSkinSpec fullEquip{};
        VERIFY(fullEquip.AddLayer(StringView("base_body")).IsOk());
        VERIFY(fullEquip.AddLayer(StringView("armor_gold")).IsOk());
        VERIFY(fullEquip.AddLayer(StringView("weapon_blade")).IsOk());
        VERIFY(bridge.ApplyCompositeSkin(hero, fullEquip).IsOk());
        VERIFY(bridge.QuerySkinVersion(hero).Value() == 2u);

        // Sync advance MUST succeed immediately (not deadlocked with InvalidState) and publish 3-layer mixed pose!
        VERIFY(bridge.AdvanceInstance(hero, 2u, 0.125f).IsOk());
        const auto* snapNew = bridge.TryGetPublishedSnapshot(hero);
        VERIFY(snapNew != nullptr && snapNew->skinVersion == 2u && snapNew->segments.Size() == 3u &&
               snapNew->advanceSeq == 2u);
        const uint64_t poseNew = snapNew->poseVersion;
        SpineBoneSocketTransform rootMid{};
        VERIFY(bridge.QueryBoneSocketTransform(hero, StringView("root"), rootMid).IsOk());
        VERIFY(rootMid.x > 15.0f && rootMid.x < 25.0f);

        // Deliver late resOld -> MUST drop cleanly (Ok(false)), bump staleAsyncResultsDropped, keep snapNew!
        const uint32_t droppedBefore = bridge.QueryDiagnostics().staleAsyncResultsDropped;
        const auto lateCommit = bridge.CommitAsyncEvalResult(std::move(resOld));
        VERIFY(lateCommit.IsOk() && lateCommit.Value() == false);
        VERIFY(bridge.QueryDiagnostics().staleAsyncResultsDropped == droppedBefore + 1u);
        VERIFY(bridge.QueryDiagnostics().workingDomainActiveCount == 0u);
        const auto* snapAfterLate = bridge.TryGetPublishedSnapshot(hero);
        VERIFY(snapAfterLate != nullptr && snapAfterLate->poseVersion == poseNew &&
               snapAfterLate->skinVersion == 2u && snapAfterLate->segments.Size() == 3u);

        // P1b-2 (D1 without intervening sync Advance): Prepare + Execute, swap skin, commit old -> still dropped!
        const auto jobOld2 = bridge.PrepareAsyncEvalJob(hero, 3u, 0.05f);
        VERIFY(jobOld2.IsOk());
        SpineAsyncEvalResult resOld2(alloc);
        VERIFY(bridge.ExecuteAsyncEvalJob(jobOld2.Value(), resOld2).IsOk());
        VERIFY(bridge.ApplyCompositeSkin(hero, baseOnly).IsOk());
        const auto lateCommit2 = bridge.CommitAsyncEvalResult(std::move(resOld2));
        VERIFY(lateCommit2.IsOk() && lateCommit2.Value() == false);
        VERIFY(bridge.QueryDiagnostics().staleAsyncResultsDropped == droppedBefore + 2u);
        VERIFY(bridge.TryGetPublishedSnapshot(hero)->poseVersion == poseNew);

        // P1c (D2): Advance to advanceSeq=10, then reject non-monotonic lower advanceSeq=5 in sync & async!
        VERIFY(bridge.AdvanceInstance(hero, 10u, 0.05f).IsOk());
        const uint64_t poseAt10 = bridge.TryGetPublishedSnapshot(hero)->poseVersion;
        VERIFY(bridge.AdvanceInstance(hero, 5u, 0.05f).Code() == ErrorCode::StaleLease);
        VERIFY(bridge.PrepareAsyncEvalJob(hero, 5u, 0.05f).Code() == ErrorCode::StaleLease);
        VERIFY(vendor.WorkingDomainStats().activeDomainLeases == 0u);
        // Also verify CommitAsyncEvalResult rejects a downgraded advanceSeq directly.
        const auto jobAt11 = bridge.PrepareAsyncEvalJob(hero, 11u, 0.05f);
        VERIFY(jobAt11.IsOk());
        SpineAsyncEvalResult resDowngraded(alloc);
        VERIFY(bridge.ExecuteAsyncEvalJob(jobAt11.Value(), resDowngraded).IsOk());
        resDowngraded.advanceSeq = 5u;
        const auto commitDowngraded = bridge.CommitAsyncEvalResult(std::move(resDowngraded));
        VERIFY(commitDowngraded.IsOk() && commitDowngraded.Value() == false);
        VERIFY(bridge.TryGetPublishedSnapshot(hero)->advanceSeq == 10u &&
               bridge.TryGetPublishedSnapshot(hero)->poseVersion == poseAt10);

        // P2: Multi-view same event delivers ONCE across 3 viewports.
        VERIFY(bridge.FullReset(hero).IsOk());
        VERIFY(bridge.SetAnimationByName(hero, 0u, StringView("run"), true, 0.0f).IsOk());
        VERIFY(bridge.AdvanceInstance(hero, 20u, 0.15f).IsOk());
        const uint64_t evalsAt20 = bridge.QueryDiagnostics().totalPoseEvaluations;
        SpineViewportDrawList v1(alloc), v2(alloc), v3(alloc);
        SpineViewportExtractParams vp{};
        vp.viewportId = 1u;
        VERIFY(bridge.ExtractForViewport(hero, vp, v1).IsOk());
        vp.viewportId = 2u;
        VERIFY(bridge.ExtractForViewport(hero, vp, v2).IsOk());
        vp.viewportId = 3u;
        vp.hostToTarget = Transform2D(-1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f);
        VERIFY(bridge.ExtractForViewport(hero, vp, v3).IsOk());
        VERIFY(bridge.QueryDiagnostics().totalPoseEvaluations == evalsAt20 && v3.windingFlipped);
        FixedArray<SpineAnimationEvent, 8u> drained{};
        VERIFY(bridge.DrainAnimationEvents(hero, drained.AsSpan()) == 1u);
        VERIFY(bridge.DrainAnimationEvents(hero, drained.AsSpan()) == 0u);

        // P3: Same event name "footstep" with distinct sourceOrder / loopIndex / trackIndex delivers separately.
        VERIFY(bridge.FullReset(hero).IsOk());
        VERIFY(bridge.SetAnimationByName(hero, 0u, StringView("double_step"), true, 0.0f).IsOk());
        VERIFY(bridge.AdvanceInstance(hero, 21u, 0.20f).IsOk());
        const auto* qSameStep = bridge.AnimationEventQueue(hero);
        VERIFY(qSameStep != nullptr && qSameStep->Count() == 2u);
        VERIFY((*qSameStep)[0u].name.Equals(StringView("footstep")) && (*qSameStep)[0u].intValue == 101 &&
               (*qSameStep)[1u].name.Equals(StringView("footstep")) && (*qSameStep)[1u].intValue == 102 &&
               (*qSameStep)[0u].sourceOrder < (*qSameStep)[1u].sourceOrder);

        // Multi-loop crossing (2 loops -> 4 footsteps with distinct loopIndex & sourceOrder).
        VERIFY(bridge.FullReset(hero).IsOk());
        VERIFY(bridge.SetAnimationByName(hero, 0u, StringView("double_step"), true, 0.0f).IsOk());
        VERIFY(bridge.AdvanceInstance(hero, 22u, 0.65f).IsOk());
        const auto* qMultiLoop = bridge.AnimationEventQueue(hero);
        VERIFY(qMultiLoop != nullptr && qMultiLoop->Count() == 4u);
        VERIFY((*qMultiLoop)[0u].loopIndex == 0u && (*qMultiLoop)[1u].loopIndex == 0u &&
               (*qMultiLoop)[2u].loopIndex == 1u && (*qMultiLoop)[3u].loopIndex == 1u);
        VERIFY((*qMultiLoop)[0u].sourceOrder < (*qMultiLoop)[1u].sourceOrder &&
               (*qMultiLoop)[1u].sourceOrder < (*qMultiLoop)[2u].sourceOrder &&
               (*qMultiLoop)[2u].sourceOrder < (*qMultiLoop)[3u].sourceOrder);

        // Dual-track concurrent footsteps (track 0 + track 1 -> 3 events, strict order).
        VERIFY(bridge.FullReset(hero).IsOk());
        VERIFY(bridge.SetAnimationByName(hero, 0u, StringView("double_step"), false, 0.0f).IsOk());
        VERIFY(bridge.SetAnimationByName(hero, 1u, StringView("track1_step"), false, 0.0f).IsOk());
        VERIFY(bridge.AdvanceInstance(hero, 23u, 0.20f).IsOk());
        const auto* qDualTrack = bridge.AnimationEventQueue(hero);
        VERIFY(qDualTrack != nullptr && qDualTrack->Count() == 3u);
        uint32_t t0Count = 0u, t1Count = 0u;
        for (uint32_t i = 0u; i < qDualTrack->Count(); ++i) {
            VERIFY((*qDualTrack)[i].name.Equals(StringView("footstep")));
            if ((*qDualTrack)[i].trackIndex == 0u) ++t0Count;
            if ((*qDualTrack)[i].trackIndex == 1u) ++t1Count;
            if (i > 0u) VERIFY((*qDualTrack)[i - 1u].sourceOrder < (*qDualTrack)[i].sourceOrder);
        }
        VERIFY(t0Count == 2u && t1Count == 1u);

        VERIFY(bridge.DestroyInstance(hero).IsOk());
        VERIFY(bridge.UnloadAsset(load.assetGuid).IsOk());
        bridge.Shutdown();
        vendor.Shutdown();
    }

    // --- 3. CORE-37 P4 (D3 + Round 10 >64 and >256 event overflow tracking & recovery) ---
    {
        Array<uint8_t> spn64(alloc), spn66(alloc), spn260(alloc);
        VERIFY(BuildManyEventsSpn1(alloc, 64u, spn64));
        VERIFY(BuildManyEventsSpn1(alloc, 66u, spn66));
        VERIFY(BuildManyEventsSpn1(alloc, 260u, spn260));

        const spine::Spn1DeclaredDependency dep = {0x51u, 1u};
        const rhi::TextureHandle tex = rhi::MakeHandle<rhi::TextureTag>(1u, 1u, 1u);

        // 3a. Exact 64 events & 66 events under maxEventBufferPerEval=128 (0 silent drops; queue tracks dropped==2).
        {
            spine::SpinePrivateBridge vendor;
            VERIFY(vendor.Initialize(alloc).IsOk());
            P03SpinePrivateAdapter adapter(&vendor);
            SpineBridge2D bridge;
            SpineBridge2DConfig cfg{};
            cfg.maxEventBufferPerEval = 128u;
            VERIFY(bridge.Initialize(alloc, &adapter, cfg).IsOk());

            SpineAssetLoadRequest req{};
            req.assetGuid = 0x81u;
            req.spn1Bytes = spn64.AsSpan();
            req.declaredDependencies = {&dep, 1u};
            req.pageTextures = {&tex, 1u};
            VERIFY(bridge.LoadAsset(req).IsOk());
            req.assetGuid = 0x82u;
            req.spn1Bytes = spn66.AsSpan();
            VERIFY(bridge.LoadAsset(req).IsOk());

            SpineInstanceCreateDesc desc{};
            desc.worldKey = 1u;
            desc.assetGuid = 0x81u;
            const auto h64 = bridge.CreateInstance(desc).Value();
            VERIFY(bridge.SetAnimation(h64, 0u, 3u, false, 0.0f).IsOk());
            // Clear Start event from SetAnimation so pending counts only step events.
            VERIFY(bridge.DispatchPendingEvents(h64, nullptr, nullptr).IsOk());
            VERIFY(bridge.AdvanceInstance(h64, 1u, 0.08f, 64u).IsOk());
            VERIFY(bridge.AnimationEventQueue(h64)->Count() == 64u &&
                   bridge.AnimationEventQueue(h64)->DroppedCount() == 0u);
            VERIFY(bridge.PendingEvents(h64).Size() == 64u);

            // Short by 1 (63) fails cleanly with BufferTooSmall, preserves pose & releases domain, FullReset recovers.
            const uint64_t poseBeforeShort = bridge.TryGetPublishedSnapshot(h64)->poseVersion;
            VERIFY(bridge.FullReset(h64).IsOk());
            VERIFY(bridge.SetAnimation(h64, 0u, 3u, false, 0.0f).IsOk());
            VERIFY(bridge.DispatchPendingEvents(h64, nullptr, nullptr).IsOk());
            const auto shortRes = bridge.AdvanceInstance(h64, 2u, 0.08f, 63u);
            VERIFY(shortRes.IsErr() && shortRes.Code() == ErrorCode::BufferTooSmall && shortRes.GetError().position == 64u);
            VERIFY(bridge.TryGetPublishedSnapshot(h64)->poseVersion == poseBeforeShort);
            VERIFY(vendor.WorkingDomainStats().activeDomainLeases == 0u);
            VERIFY(bridge.FullReset(h64).IsOk());
            VERIFY(bridge.SetAnimation(h64, 0u, 3u, false, 0.0f).IsOk());
            VERIFY(bridge.DispatchPendingEvents(h64, nullptr, nullptr).IsOk());
            VERIFY(bridge.AdvanceInstance(h64, 3u, 0.08f, 64u).IsOk());
            VERIFY(bridge.AnimationEventQueue(h64)->Count() == 64u &&
                   bridge.AnimationEventQueue(h64)->DroppedCount() == 0u);

            // 66 events with maxEventBufferPerEval=128: pending gets ALL 66 (last int=65), queue gets 64 + DroppedCount()==2!
            desc.assetGuid = 0x82u;
            const auto h66 = bridge.CreateInstance(desc).Value();
            VERIFY(bridge.SetAnimation(h66, 0u, 3u, false, 0.0f).IsOk());
            VERIFY(bridge.DispatchPendingEvents(h66, nullptr, nullptr).IsOk());
            VERIFY(bridge.AdvanceInstance(h66, 1u, 0.08f).IsOk());
            const auto pending66 = bridge.PendingEvents(h66);
            VERIFY(pending66.Size() == 66u && pending66[65u].intValue == 65);
            const auto* q66 = bridge.AnimationEventQueue(h66);
            VERIFY(q66 != nullptr && q66->Count() == 64u && q66->DroppedCount() == 2u);

            // 66 events with cap=64: fails closed with BufferTooSmall(position=66), ZERO silent drop!
            VERIFY(bridge.FullReset(h66).IsOk());
            VERIFY(bridge.SetAnimation(h66, 0u, 3u, false, 0.0f).IsOk());
            VERIFY(bridge.DispatchPendingEvents(h66, nullptr, nullptr).IsOk());
            const auto over64 = bridge.AdvanceInstance(h66, 2u, 0.08f, 64u);
            VERIFY(over64.IsErr() && over64.Code() == ErrorCode::BufferTooSmall && over64.GetError().position == 66u);
            VERIFY(vendor.WorkingDomainStats().activeDomainLeases == 0u);

            VERIFY(bridge.DestroyInstance(h64).IsOk());
            VERIFY(bridge.DestroyInstance(h66).IsOk());
            VERIFY(bridge.UnloadAsset(0x81u).IsOk());
            VERIFY(bridge.UnloadAsset(0x82u).IsOk());
            bridge.Shutdown();
            vendor.Shutdown();
        }

        // 3b. >256 events (260) exceeding vendor staging capacity: MUST fail with BufferTooSmall(position=260), ZERO silent drop!
        {
            spine::SpinePrivateBridge vendor;
            spine::SpineBridgeConfig vCfg{};
            vCfg.spn1Limits.maxEventsPerLoop = 512u;
            VERIFY(vendor.Initialize(alloc, vCfg).IsOk());
            P03SpinePrivateAdapter adapter(&vendor);
            SpineBridge2D bridge;
            SpineBridge2DConfig cfg{};
            cfg.maxEventBufferPerEval = 512u;
            cfg.spn1Limits.maxEventsPerLoop = 512u;
            VERIFY(bridge.Initialize(alloc, &adapter, cfg).IsOk());

            SpineAssetLoadRequest req{};
            req.assetGuid = 0x83u;
            req.spn1Bytes = spn260.AsSpan();
            req.declaredDependencies = {&dep, 1u};
            req.pageTextures = {&tex, 1u};
            VERIFY(bridge.LoadAsset(req).IsOk());

            SpineInstanceCreateDesc desc{};
            desc.worldKey = 1u;
            desc.assetGuid = 0x83u;
            const auto h260 = bridge.CreateInstance(desc).Value();
            VERIFY(bridge.SetAnimation(h260, 0u, 3u, false, 0.0f).IsOk());
            VERIFY(bridge.DispatchPendingEvents(h260, nullptr, nullptr).IsOk());
            const auto over256 = bridge.AdvanceInstance(h260, 1u, 0.30f);
            VERIFY(over256.IsErr() && over256.Code() == ErrorCode::BufferTooSmall &&
                   over256.GetError().position == 260u);
            VERIFY(vendor.WorkingDomainStats().activeDomainLeases == 0u);

            VERIFY(bridge.DestroyInstance(h260).IsOk());
            VERIFY(bridge.UnloadAsset(0x83u).IsOk());
            bridge.Shutdown();
            vendor.Shutdown();
        }
    }

    std::puts("PASS CORE-37 D1/D2/D3 + Round 10 JSON nullptr & >64/>256 event overflow tracking");
    return true;
}

// CORE-08 formal Runtime2DApp Spine entrypoints & preflight key rejection test.
bool CheckCore08RuntimeSpineFormalEntrypoints(AllocatorContext alloc) noexcept {
    using namespace nova::runtime2d;
    using namespace nova::runtime2d::presentation;
    namespace pc = nova::presentation::contract;

    struct FormalHost final : IScriptHost2D {
        enum class Mode : uint8_t { Idle, BadOobSkin, BadMisplacedSkin, SpawnAndComposite };
        Mode mode = Mode::Idle;
        EntityUUID heroUuid{0xC08u, 1u};
        FixedArray<pc::CommandReceipt, 8u> receipts{};
        uint32_t receiptCount = 0u;

        Result<void> LoadSource(StringView, StringView) noexcept override { return {}; }
        Result<void> TryReload(StringView, StringView) noexcept override { return {}; }
        Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return {}; }
        Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& n) const noexcept override {
            n = 0u;
            return {};
        }
        Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return {}; }
        Result<void> Reset() noexcept override { return {}; }
        uint32_t CurrentVersion() const noexcept override { return 1u; }
        uint32_t BindingFailureCount() const noexcept override { return 0u; }
        uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x434F524530385350); }
        bool SupportsWorldContext() const noexcept override { return true; }
        Result<void> ResetWorld(IScriptWorldContext&) noexcept override { return {}; }
        Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
            receiptCount = 0u;
            while (world.ActivePresentationReceiptCount() > 0u && receiptCount < 8u) {
                IScriptWorldContext::PresentationReceiptSummary sum{};
                if (!world.ReadActivePresentationReceiptAt(0u, sum)) break;
                const auto q = world.QueryPresentationReceipt(sum.requestId);
                if (q.IsErr()) break;
                receipts[receiptCount++] = q.Value();
                (void)world.AcknowledgePresentationReceipt(sum.requestId);
            }
            if (mode == Mode::Idle) return Result<void>::Success();

            ScriptPresentationCmd spawn{};
            spawn.opcode = ScriptUnifiedOpCode::PresPrefabInstantiate;
            spawn.assetGuid = 0x23u;
            spawn.uuidHigh = heroUuid.high;
            spawn.uuidLow = heroUuid.low;
            spawn.f0 = 100.0f;
            spawn.f1 = 50.0f;
            spawn.f2 = 1.0f;
            spawn.f3 = 1.0f;
            const auto ref = world.StagePresentationCommand(spawn);
            if (ref.IsErr()) return ref.GetError();

            if (mode == Mode::BadOobSkin) {
                ScriptPresentationCmd skin{};
                skin.opcode = ScriptUnifiedOpCode::PresSpineSetSkin;
                skin.targetLocalRef = ref.Value();
                skin.keyB = UINT64_C(0x100000001); // > UINT32_MAX, must fail preflight!
                const auto r = world.StagePresentationCommand(skin);
                return r.IsOk() ? Result<void>::Success() : Result<void>::Failure(r.GetError());
            }
            if (mode == Mode::BadMisplacedSkin) {
                ScriptPresentationCmd skin{};
                skin.opcode = ScriptUnifiedOpCode::PresSpineSetSkin;
                skin.targetLocalRef = ref.Value();
                skin.keyA = 1u;
                skin.keyB = 0u; // misplaced keyA when flags==0, must fail preflight!
                const auto r = world.StagePresentationCommand(skin);
                return r.IsOk() ? Result<void>::Success() : Result<void>::Failure(r.GetError());
            }
            if (mode == Mode::SpawnAndComposite) {
                ScriptPresentationCmd play{};
                play.opcode = ScriptUnifiedOpCode::PresSpinePlayTrack;
                play.targetLocalRef = ref.Value();
                play.keyB = 2u; // idle
                play.flags = 1u; // loop
                auto r = world.StagePresentationCommand(play);
                if (r.IsErr()) return r.GetError();

                // 2-layer composite skin packed into keyB (base=1 | armor.red=2 << 32) with flags=2!
                ScriptPresentationCmd skin{};
                skin.opcode = ScriptUnifiedOpCode::PresSpineSetSkin;
                skin.targetLocalRef = ref.Value();
                skin.flags = 2u;
                skin.keyB = UINT64_C(1) | (UINT64_C(2) << 32u);
                r = world.StagePresentationCommand(skin);
                if (r.IsErr()) return r.GetError();

                // Bad last layer (base=1 | missing=999 << 32) -> rejected atomically, keeping 2-layer skin!
                ScriptPresentationCmd badSkin{};
                badSkin.opcode = ScriptUnifiedOpCode::PresSpineSetSkin;
                badSkin.targetLocalRef = ref.Value();
                badSkin.flags = 2u;
                badSkin.keyB = UINT64_C(1) | (UINT64_C(999) << 32u);
                r = world.StagePresentationCommand(badSkin);
                if (r.IsErr()) return r.GetError();
            }
            mode = Mode::Idle;
            return Result<void>::Success();
        }
    };

    rhi::DeviceDesc devDesc{};
    devDesc.backend = rhi::BackendType::Null;
    devDesc.uploadRingBytes = 4u * 1024u * 1024u;
    auto devRes = rhi::NullDevice::Create(alloc, devDesc);
    VERIFY(devRes.IsOk());
    rhi::IDevice* device = devRes.Value().Get();

    FormalHost host{};
    Runtime2DApp app{};
    ProjectConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = device;
    cfg.scriptHost = &host;
    cfg.gameId = StringView("core08_formal");
    cfg.initialSceneName = StringView("stage_01");
    cfg.initialLocale = StringView("en-US");
    cfg.width = 640u;
    cfg.height = 384u;
    cfg.enableUi = false;
    cfg.headless = false;
    cfg.workerThreadCount = 0u;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;

    Array<uint8_t> npac(alloc), payload(alloc);
    VERIFY(runtime_spine_fixture::Build(alloc, npac, payload));
    PresentationAutoMountRequest mountReq{};
    mountReq.catalogBytes = npac.AsSpan();
    mountReq.payloadBytes = payload.AsSpan();
    mountReq.enableSpine = true;
    mountReq.requireOfficialSpineVendor = true;
    mountReq.autoDiscoverProjectMaterials = false;
    const auto mountFn = [](void* context, Runtime2DApp& target) noexcept {
        return target.AutoMountPresentationPackage(*static_cast<const PresentationAutoMountRequest*>(context));
    };
    VERIFY(app.InitializeWithPackage(cfg, mountFn, &mountReq).IsOk());

    // 1. Out-of-range skinKey (>UINT32_MAX) and misplaced keyA MUST fail preflight & roll back fixed step!
    host.mode = FormalHost::Mode::BadOobSkin;
    VERIFY(app.StepFixedTicks(1u).IsErr());
    VERIFY(app.CommittedStepCount() == 0u && QueryRuntimePresentationTelemetry(app).activeReceipts == 0u);

    host.mode = FormalHost::Mode::BadMisplacedSkin;
    VERIFY(app.StepFixedTicks(1u).IsErr());
    VERIFY(app.CommittedStepCount() == 0u && QueryRuntimePresentationTelemetry(app).activeReceipts == 0u);

    // 2. Formal 2-layer composite skin + bad last layer rollback via PresSpineSetSkin!
    host.mode = FormalHost::Mode::SpawnAndComposite;
    VERIFY(app.StepFixedTicks(1u).IsOk());
    VERIFY(app.CommittedStepCount() == 1u);
    host.mode = FormalHost::Mode::Idle;
    VERIFY(app.StepFixedTicks(1u).IsOk());
    VERIFY(host.receiptCount == 4u);
    VERIFY(host.receipts[0u].status == pc::ReceiptStatus::Published);
    VERIFY(host.receipts[1u].status == pc::ReceiptStatus::Published);
    VERIFY(host.receipts[2u].status == pc::ReceiptStatus::Published);
    VERIFY(host.receipts[3u].status == pc::ReceiptStatus::Failed &&
           host.receipts[3u].errorCode == pc::ContractError::NotFound);

    // 3. Formal Runtime2DApp Spine entrypoints (mix rules, composite skin query, bone socket, events, diagnostics).
    const auto activeSkin = QueryRuntimeSpineActiveCompositeSkin(app, host.heroUuid);
    VERIFY(activeSkin.IsOk() && activeSkin.Value().LayerCount() == 2u &&
           activeSkin.Value().Layer(0u) == StringView("base") &&
           activeSkin.Value().Layer(1u) == StringView("armor.red"));

    VERIFY(SetRuntimeSpineDefaultMixDuration(app, host.heroUuid, 0.10f).IsOk());
    VERIFY(SetRuntimeSpineMixDuration(app, host.heroUuid, StringView("idle"), StringView("run"), 0.20f).IsOk());
    VERIFY(PlayRuntimeSpineAnimationByName(app, host.heroUuid, 0u, StringView("run"), true).IsOk());
    const auto appliedMix = QueryRuntimeSpineLastAppliedMixDuration(app, host.heroUuid, 0u);
    VERIFY(appliedMix.IsOk() && fabsf(appliedMix.Value() - 0.20f) < 1e-5f);

    // Advance normal frames until run crosses its 0.25s footstep event (18 frames * 1/60s = 0.30s).
    uint32_t totalFootsteps = 0u;
    FixedArray<spine_2d::SpineAnimationEvent, 8u> drainedEv{};
    for (uint32_t f = 0u; f < 18u; ++f) {
        VERIFY(device->WaitIdle().IsOk());
        VERIFY(app.AdvanceFrame(1.0 / 60.0).IsOk());
        const auto n = DrainRuntimeSpineAnimationEvents(app, host.heroUuid, drainedEv.AsSpan());
        VERIFY(n.IsOk());
        for (uint32_t k = 0u; k < n.Value(); ++k) {
            if (drainedEv[k].name.Equals(StringView("footstep"))) ++totalFootsteps;
        }
    }
    VERIFY(totalFootsteps == 1u);

    // Zero-step redraw (RenderFrame) emits 0 events and 0 extra pose evaluations.
    const auto diagBeforeRedraw = QueryRuntimeSpineDiagnostics(app);
    VERIFY(diagBeforeRedraw.IsOk() && diagBeforeRedraw.Value().totalPoseEvaluations > 0u);
    VERIFY(device->WaitIdle().IsOk());
    VERIFY(app.RenderFrame().IsOk());
    const auto diagAfterRedraw = QueryRuntimeSpineDiagnostics(app);
    VERIFY(diagAfterRedraw.IsOk() &&
           diagAfterRedraw.Value().totalPoseEvaluations == diagBeforeRedraw.Value().totalPoseEvaluations);
    const auto redrawEv = DrainRuntimeSpineAnimationEvents(app, host.heroUuid, drainedEv.AsSpan());
    VERIFY(redrawEv.IsOk() && redrawEv.Value() == 0u);

    // Formal bone socket query through Runtime2DApp reflects live world transform (100, 50) + hand offset (20, -10).
    spine_2d::SpineBoneSocketTransform handSock{};
    VERIFY(QueryRuntimeSpineBoneSocketTransform(app, host.heroUuid, StringView("hand"), handSock).IsOk());
    VERIFY(handSock.active && fabsf(handSock.x - 120.0f) < 0.05f && fabsf(handSock.y - 40.0f) < 0.05f);

    // Unknown UUID fails cleanly with NotFound.
    VERIFY(QueryRuntimeSpineBoneSocketTransform(app, EntityUUID{99u, 99u}, StringView("hand"), handSock).Code() ==
           ErrorCode::NotFound);

    app.Shutdown();
    VERIFY(!app.HasRetainedMemory());

    // 4. RuntimeSpine::SetStepEventObserver & SpineAction::MixRule unit verification on NPAC-mounted RuntimeSpine.
    {
        auto catalog = asset::PresentationCatalog::Parse(alloc, npac.AsSpan(), true, payload.Size());
        VERIFY(catalog.IsOk());
        Pages pages{};
        const SpinePageStore store{&pages, &Pages::Upload, &Pages::Resolve, &Pages::Release};
        RuntimeSpine rs(alloc);
        VERIFY(rs.Mount(catalog.Value(), payload.AsSpan(), store, 1u, 1u).IsOk());
        scene::ComponentRegistry registry(alloc);
        scene::PresentationScene presScene(PackWorld(1u, 1u), 8u, registry, alloc);
        VERIFY(presScene.Initialize().IsOk());
        const auto ent = presScene.SpawnEntity({2u, 1u}, Transform2D::Translation(Vec2(10.0f, 20.0f)));
        VERIFY(ent.IsOk());

        SpineActionRequest req{};
        req.action = SpineAction::Play;
        req.entity = ent.Value();
        req.uuid = {2u, 1u};
        req.assetGuid = 0x23u;
        req.key = 2u; // idle
        req.loop = true;
        VERIFY(rs.Execute(presScene, req).IsOk());

        // Set mix rule idle(2) -> run(3) = 0.24s via formal SpineAction::MixRule, then play run with useMixRuleTable!
        req.action = SpineAction::MixRule;
        req.key = 2u;
        req.secondaryKey = 3u;
        req.mixSeconds = 0.24f;
        VERIFY(rs.Execute(presScene, req).IsOk());
        req.action = SpineAction::Play;
        req.key = 3u;
        req.secondaryKey = 0u;
        req.useMixRuleTable = true;
        VERIFY(rs.Execute(presScene, req).IsOk());
        VERIFY(fabsf(rs.QueryLastAppliedMixDuration(presScene, ent.Value(), 0u).Value() - 0.24f) < 1e-5f);

        struct ObsState {
            uint32_t calls = 0u;
            uint32_t events = 0u;
        } obs{};
        rs.SetStepEventObserver(&obs, [](void* ctx, const scene::PresentationScene&, EntityRef, uint64_t,
                                         Span<const spine_2d::SpineAnimationEvent> evs) noexcept {
            auto& s = *static_cast<ObsState*>(ctx);
            ++s.calls;
            s.events += static_cast<uint32_t>(evs.Size());
        });
        VERIFY(rs.Advance(presScene, 1u, 0.30f).IsOk());
        VERIFY(obs.calls == 1u && obs.events == 1u);
        // Zero-step redraw must NEVER invoke observer!
        VERIFY(rs.Advance(presScene, 2u, 0.0f).IsOk());
        VERIFY(obs.calls == 1u && obs.events == 1u);

        spine_2d::SpineBoneSocketTransform keySock{};
        VERIFY(rs.QueryBoneSocketTransformByKey(presScene, ent.Value(), 2u, keySock).IsOk());
        VERIFY(keySock.active && fabsf(keySock.x - 30.0f) < 0.05f && fabsf(keySock.y - 10.0f) < 0.05f);
        VERIFY(rs.ActorAssetGuid(presScene, ent.Value()) == 0x23u);
    }

    std::puts("PASS CORE-08 formal Runtime2DApp Spine entrypoints, preflight rejection & composite skin");
    return true;
}
#endif
} // namespace

int main() {
    nova::HeapAllocator heap;
    if (!CheckWave11ErgonomicsUnitAndBridge(heap.Context())) return 1;
#if NOVA_SPINE_VENDOR_RUNTIME
    if (!CheckCore37SemanticsAndVendor42Hardening(heap.Context())) return 1;
    if (!CheckCore08RuntimeSpineFormalEntrypoints(heap.Context())) return 1;
#endif
#if NOVA_SPINE_VENDOR_RUNTIME && defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
    if (!CheckMovingPreview(heap.Context())) return 1;
#endif
    if (!Run(heap.Context()) || heap.ActiveCount() || heap.ActiveBytes() || heap.InvalidDeallocationCount())
        return 1;
    std::puts("PASS runtime Spine consumer, no live allocations");
    return 0;
}
