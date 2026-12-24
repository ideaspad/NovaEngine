#include "runtime_spine.hpp"

#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE

namespace nova::runtime2d::internal {
namespace {
[[nodiscard]] Error Failure(ErrorCode code, const char* reason) noexcept {
    return Error{code, StringView("Runtime2D.Spine"), StringView(reason), 0u};
}

[[nodiscard]] uint8_t Premultiply(uint32_t channel, uint32_t alpha) noexcept {
    return static_cast<uint8_t>((channel * alpha + 127u) / 255u);
}

[[nodiscard]] uint32_t Tint(uint32_t rgba, uint32_t alpha, bool additive) noexcept {
    return static_cast<uint32_t>(Premultiply(rgba & 255u, alpha)) |
           (static_cast<uint32_t>(Premultiply((rgba >> 8u) & 255u, alpha)) << 8u) |
           (static_cast<uint32_t>(Premultiply((rgba >> 16u) & 255u, alpha)) << 16u) | (additive ? 0u : (alpha << 24u));
}
} // namespace

RuntimeSpine::RuntimeSpine(AllocatorContext allocator) noexcept
    : m_allocator(allocator), m_pages(allocator), m_actors(allocator), m_adapter(&m_runtime), m_draw(allocator) {}

RuntimeSpine::~RuntimeSpine() noexcept {
    m_bridge.Shutdown();
    m_runtime.Shutdown();
    for (const Page& page : m_pages.AsSpan()) {
        if (page.darkTextureId != 0u)
            m_store.release(m_store.context, page.darkTextureId);
        m_store.release(m_store.context, page.textureId);
    }
}

bool RuntimeSpine::OwnsPageTexture(uint64_t id) const noexcept {
    if (id == 0u)
        return false;
    for (const Page& page : m_pages.AsSpan()) {
        if (page.textureId == id || page.darkTextureId == id)
            return true;
    }
    return false;
}

bool RuntimeSpine::OfficialAvailable() noexcept {
    const spine::SpinePrivateBridge probe{};
    const auto info = probe.AdmissionInfo();
    return info.compileTimeEnabled && info.officialVendorAdmitted &&
           info.backendKind == spine::SpineRuntimeBackendKind::OfficialVendor42;
}

Result<void> RuntimeSpine::Validate(void*, uint16_t version, Span<const uint8_t> body) noexcept {
    const auto parsed = spine::ValidateSpn1Payload(body, {}, version);
    if (parsed.IsErr())
        return parsed.GetError();
    return Result<void>::Success();
}

Result<void> RuntimeSpine::Mount(const asset::PresentationCatalog& catalog, asset::Bytes payload, SpinePageStore store,
                                 uint64_t session, uint64_t epoch) noexcept {
    if (m_runtime.IsInitialized() || session == 0u || epoch == 0u || !store.upload || !store.resolve ||
        !store.release) {
        return Failure(ErrorCode::InvalidState, "invalid or reused catalog candidate");
    }
    m_store = store;
    auto init = m_runtime.Initialize(m_allocator);
    if (init.IsErr())
        return init;
    if (!m_runtime.AdmissionInfo().officialVendorAdmitted) {
        return Failure(ErrorCode::UnsupportedPlatform, "official Spine runtime required");
    }
    spine_2d::SpineBridge2DConfig cfg{};
    cfg.session = session;
    auto ready = m_bridge.Initialize(m_allocator, &m_adapter, cfg);
    if (ready.IsErr())
        return ready;
    const auto records = catalog.Records();
    for (uint32_t i = 0u; i < records.Size(); ++i) {
        if (records[i].kind != asset::CatalogKind::Spine)
            continue;
        auto loaded = LoadAsset(catalog, payload, i, epoch);
        if (loaded.IsErr())
            return loaded;
    }
    m_mounted = true;
    return Result<void>::Success();
}

const RuntimeSpine::Page* RuntimeSpine::FindPage(uint64_t guid) const noexcept {
    for (const Page& page : m_pages.AsSpan()) {
        if (page.guid == guid)
            return &page;
    }
    return nullptr;
}

Result<rhi::TextureHandle> RuntimeSpine::LoadPage(const asset::PresentationCatalog& catalog, asset::Bytes payload,
                                                  uint32_t recordIndex, const spine::Spn1PageEntry& entry,
                                                  uint64_t epoch, bool twoColor) noexcept {
    if (entry.wrapU != spine::Spn1WrapMode::Clamp || entry.wrapV != spine::Spn1WrapMode::Clamp ||
        entry.uploadEncoding != spine::Spn1ColorEncoding::Premultiplied) {
        return Failure(ErrorCode::UnsupportedPlatform, "Spine requires clamp and premultiplied upload");
    }
    const auto wire = catalog.SlicePayload(recordIndex, payload);
    if (wire.IsErr())
        return wire.GetError();
    asset::Bytes pixels{};
    uint32_t width = 0u, height = 0u;
    const auto kind = catalog.Records()[recordIndex].kind;
    if (kind == asset::CatalogKind::TextureNrg1) {
        const auto nrg = asset::Nrg1TextureView::Parse(wire.Value());
        if (nrg.IsErr())
            return nrg.GetError();
        pixels = nrg.Value().Pixels();
        width = nrg.Value().Width();
        height = nrg.Value().Height();
    } else if (kind == asset::CatalogKind::AtlasNat2) {
        const auto atlas = asset::Nat2AtlasView::Parse(wire.Value());
        if (atlas.IsErr())
            return atlas.GetError();
        if (atlas.Value().PageCount() != 1u ||
            atlas.Value().Premultiplied() != (entry.srcEncoding == spine::Spn1ColorEncoding::Premultiplied)) {
            return Failure(ErrorCode::IncompatibleContent, "ambiguous NAT2 page or encoding mismatch");
        }
        const auto page = atlas.Value().Page(0u);
        if (page.IsErr())
            return page.GetError();
        pixels = page.Value().pixels;
        width = page.Value().width;
        height = page.Value().height;
    } else {
        return Failure(ErrorCode::IncompatibleContent, "Spine page is not a texture");
    }
    if (entry.width != width || entry.height != height) {
        return Failure(ErrorCode::IncompatibleContent, "SPN1 page dimensions disagree with texture");
    }

    const Page* cached = FindPage(entry.textureGuid);
    if (cached && (cached->recordIndex != recordIndex || cached->encoding != entry.srcEncoding ||
                   cached->filter != entry.filter)) {
        return Failure(ErrorCode::IncompatibleContent, "conflicting Spine texture metadata");
    }
    if (cached && (!twoColor || cached->darkTextureId != 0u)) {
        return m_store.resolve(m_store.context, cached->textureId);
    }

    Array<uint8_t> rgba(m_allocator);
    if (!rgba.Reserve(pixels.Size()))
        return Failure(ErrorCode::OutOfMemory, "page conversion allocation failed");
    for (size_t i = 0; i < pixels.Size(); i += 4u) {
        const uint8_t alpha = pixels[i + 3u];
        for (size_t c = 0; c < 3u; ++c) {
            const uint8_t rgb = entry.srcEncoding == spine::Spn1ColorEncoding::Straight
                                    ? Premultiply(pixels[i + c], alpha)
                                    : pixels[i + c];
            if (rgb > alpha)
                return Failure(ErrorCode::IncompatibleContent, "invalid premultiplied page");
            (void)rgba.TryPushBack(rgb);
        }
        (void)rgba.TryPushBack(alpha);
    }

    // Never overwrite a live project texture or a page from the previous catalog.
    const auto upload = [&](uint64_t id) noexcept -> Result<void> {
        if (!id || m_store.resolve(m_store.context, id).IsValid() || catalog.FindRecord(id) != nullptr)
            return Failure(ErrorCode::DuplicateKey, "Spine page registration collision");
        return m_store.upload(m_store.context, id, width, height, rgba.AsSpan());
    };
    const uint64_t textureId = Mix64(entry.textureGuid ^ Mix64(epoch));
    if (!cached) {
        if (!m_pages.Reserve(m_pages.Size() + 1u))
            return Failure(ErrorCode::OutOfMemory, "page table full");
        const auto added = upload(textureId);
        if (added.IsErr())
            return added.GetError();
        (void)m_pages.TryPushBack(Page{entry.textureGuid, textureId, 0u, recordIndex, entry.filter, entry.srcEncoding});
    }
    if (twoColor) {
        // PMA two-color tint: C*light + (A-C)*dark. The second pass uses
        // ONE / ONE_MINUS_SRC_ALPHA with zero source alpha, preserving coverage.
        for (size_t i = 0u; i < rgba.Size(); i += 4u) {
            const uint8_t a = rgba[i + 3u];
            for (size_t c = 0; c < 3u; ++c)
                rgba[i + c] = static_cast<uint8_t>(a - rgba[i + c]);
        }
        const uint64_t darkId = Mix64(textureId);
        const auto added = upload(darkId);
        if (added.IsErr())
            return added.GetError();
        for (auto& page : m_pages.AsSpan()) {
            if (page.guid == entry.textureGuid)
                page.darkTextureId = darkId;
        }
    }
    const auto texture = m_store.resolve(m_store.context, textureId);
    if (!texture.IsValid())
        return Failure(ErrorCode::MissingDependency, "uploaded page unavailable");
    return texture;
}

Result<void> RuntimeSpine::LoadAsset(const asset::PresentationCatalog& catalog, asset::Bytes payload, uint32_t index,
                                     uint64_t epoch) noexcept {
    const auto& rec = catalog.Records()[index];
    const auto wire = catalog.SlicePayload(index, payload);
    if (wire.IsErr())
        return wire.GetError();
    const auto body = asset::UnwrapNbl1Envelope(wire.Value());
    if (body.IsErr())
        return body.GetError();
    const auto parsed = spine::ValidateSpn1Payload(body.Value(), {}, rec.bodyVersion, rec.guid);
    if (parsed.IsErr())
        return parsed.GetError();
    const auto& view = parsed.Value();
    const auto edges = catalog.Edges(index);
    FixedArray<spine::Spn1DeclaredDependency, spine_2d::kMaxPagesPerSkeleton> deps{};
    FixedArray<rhi::TextureHandle, spine_2d::kMaxPagesPerSkeleton> handles{};
    if (edges.Size() > deps.Size() || view.pageCount > handles.Size() ||
        static_cast<uint64_t>(rec.contentVersion) > UINT32_MAX) {
        return Failure(ErrorCode::OutOfCapacity, "SPN1 page count or version exceeded");
    }
    for (size_t i = 0u; i < edges.Size(); ++i) {
        const auto& page = catalog.Records()[edges[i]];
        deps[i] = {page.guid, static_cast<uint16_t>(page.kind)};
    }
    const Span<const spine::Spn1DeclaredDependency> declared(deps.Data(), edges.Size());
    const auto checked = spine::ValidateSpn1TextureDependencies(view, declared, rec.guid);
    if (checked.IsErr())
        return checked;
    for (uint32_t p = 0u; p < view.pageCount; ++p) {
        spine::Spn1PageEntry entry{};
        if (!spine::ReadSpn1PageEntry(view, p, entry))
            return Failure(ErrorCode::IncompatibleContent, "bad page");
        for (size_t i = 0; i < edges.Size(); ++i) {
            if (deps[i].guid != entry.textureGuid)
                continue;
            auto h = LoadPage(catalog, payload, edges[i], entry, epoch,
                              (view.header.requiredCapabilities & spine::kSpn1CapTwoColorTint) != 0u);
            if (h.IsErr())
                return h.GetError();
            handles[p] = h.Value();
            break;
        }
    }
    spine_2d::SpineAssetLoadRequest load{};
    load.assetGuid = rec.guid;
    load.assetVersion = static_cast<uint32_t>(rec.contentVersion);
    load.spn1Bytes = body.Value();
    load.declaredDependencies = declared;
    load.pageTextures = Span<const rhi::TextureHandle>(handles.Data(), view.pageCount);
    return m_bridge.LoadAsset(load);
}

const RuntimeSpine::Actor* RuntimeSpine::Find(EntityRef entity) const noexcept {
    for (const auto& actor : m_actors.AsSpan()) {
        if (actor.entity == entity)
            return &actor;
    }
    return nullptr;
}

const spine_2d::SpineFrameSnapshot* RuntimeSpine::Snapshot(EntityRef entity) const noexcept {
    const Actor* actor = Find(entity);
    return actor ? m_bridge.TryGetPublishedSnapshot(actor->handle) : nullptr;
}

Result<uint32_t> RuntimeSpine::Execute(const scene::PresentationScene& scene, const SpineActionRequest& req) noexcept {
    const auto* node = scene.GetNode(req.entity);
    if (!node || node->uuid != req.uuid)
        return Failure(ErrorCode::StaleLease, "stale Spine actor");
    if (!m_mounted || !m_bridge.HasAsset(req.assetGuid)) {
        return Failure(ErrorCode::MissingDependency, "no mounted SPN1 for actor");
    }
    const bool multiLayerSkin = (req.action == SpineAction::Skin && req.skinKeyCount > 0u);
    const bool mixRuleAction = (req.action == SpineAction::MixRule);
    uint32_t key = 0u;
    if (multiLayerSkin) {
        if (req.skinKeyCount > spine_2d::kMaxSkinsInCombination) {
            return Failure(ErrorCode::OutOfCapacity, "too many Spine skin layers");
        }
        for (uint32_t i = 0u; i < req.skinKeyCount; ++i) {
            if (req.skinKeys[i] == 0u) {
                return Failure(ErrorCode::InvalidArgument, "invalid Spine skin layer key");
            }
        }
        key = req.skinKeys[0u];
    } else if (mixRuleAction) {
        if (req.key > UINT32_MAX) {
            return Failure(ErrorCode::InvalidArgument, "invalid Spine mix rule key");
        }
        key = static_cast<uint32_t>(req.key);
    } else {
        if (req.key == 0u || req.key > UINT32_MAX) {
            return Failure(ErrorCode::InvalidArgument, "invalid Spine key");
        }
        key = static_cast<uint32_t>(req.key);
    }
    const Actor* actor = Find(req.entity);
    const bool create = actor == nullptr;
    if (create) {
        if (!m_actors.Reserve(m_actors.Size() + 1u))
            return Failure(ErrorCode::OutOfMemory, "actor allocation failed");
        spine_2d::SpineInstanceCreateDesc desc{};
        desc.worldKey = req.entity.world;
        desc.hostEntity = req.entity.local;
        desc.hostGeneration = req.entity.local.Generation();
        desc.hostUuid = req.uuid;
        desc.assetGuid = req.assetGuid;
        desc.creationOrder = m_creationOrder + 1u;
        const auto made = m_bridge.CreateInstance(desc);
        if (made.IsErr())
            return made.GetError();
        (void)m_actors.TryPushBack(Actor{req.entity, req.uuid, req.assetGuid, made.Value()});
        actor = &m_actors[m_actors.Size() - 1u];
    } else if (actor->uuid != req.uuid || actor->assetGuid != req.assetGuid) {
        return Failure(ErrorCode::StaleLease, "Spine actor identity changed");
    }
    const auto handle = actor->handle;
    const auto apply = [&]() noexcept -> Result<void> {
        switch (req.action) {
            case SpineAction::Play: {
                const float mixOverride = req.useMixRuleTable ? -1.0f : req.mixSeconds;
                const auto played = m_bridge.SetAnimation(handle, req.track, key, req.loop, mixOverride);
                if (played.IsErr())
                    return played.GetError();
                return Result<void>::Success();
            }
            case SpineAction::Skin:
                if (multiLayerSkin) {
                    return m_bridge.ApplyOutfit(handle, Span<const uint32_t>(req.skinKeys.Data(), req.skinKeyCount),
                                                {});
                }
                return m_bridge.ApplyOutfit(handle, Span<const uint32_t>(&key, 1u), {});
            case SpineAction::Socket: {
                spine_2d::SpineAttachmentBinding bind{};
                bind.boneKey = bind.bindingId = key;
                bind.hostGeneration = req.entity.local.Generation();
                return m_bridge.BindBoneAttachment(handle, bind);
            }
            case SpineAction::Split: {
                spine_2d::SpineSlotInterleaveBinding split{};
                split.bindingId = split.slotKey = key;
                split.side =
                    req.splitOrder < 0 ? spine_2d::SpineSlotSide::BeforeSlot : spine_2d::SpineSlotSide::AfterSlot;
                split.sourceOrder.creationOrder = node->insertionSeq;
                split.sourceOrder.partOrder = static_cast<uint32_t>(req.splitOrder) ^ UINT32_C(0x80000000);
                split.externalPayloadTag = req.entity.local.raw;
                return m_bridge.BindSlotInterleave(handle, split);
            }
            case SpineAction::MixRule:
                return m_bridge.SetMixDurationByKey(handle, key, req.secondaryKey, req.mixSeconds);
        }
        return Failure(ErrorCode::InvalidArgument, "unknown Spine action");
    };
    const auto applied = apply();
    if (applied.IsErr()) {
        if (create) {
            (void)m_bridge.DestroyInstance(handle);
            m_actors.PopBack();
        }
        return applied.GetError();
    }
    if (create)
        ++m_creationOrder;
    return mixRuleAction ? 1u : key;
}

Result<Transform2D> RuntimeSpine::Socket(const scene::PresentationScene& scene, EntityRef entity,
                                         uint32_t binding) noexcept {
    const auto* node = scene.GetNode(entity);
    const auto* actor = Find(entity);
    if (!node || !actor || actor->uuid != node->uuid)
        return Failure(ErrorCode::StaleLease, "stale socket");
    return m_bridge.EvaluateBoneAttachment(actor->handle, binding, node->worldMatrix, entity.local.Generation());
}

Result<Transform2D> RuntimeSpine::SocketAtCommand(const scene::PresentationScene& scene, EntityRef entity,
                                                  uint64_t socketKey) noexcept {
    if (socketKey == 0u || socketKey > UINT32_MAX)
        return Failure(ErrorCode::InvalidArgument, "invalid Spine socket key");
    const auto* actor = FindLive(scene, entity);
    if (!actor)
        return Failure(ErrorCode::StaleLease, "stale Spine socket host");
    const auto* node = scene.GetNode(entity);
    const auto key = static_cast<uint32_t>(socketKey);
    if (actor->sampleAttempted)
        return m_bridge.EvaluateBoneAttachment(actor->handle, key, node->worldMatrix, entity.local.Generation());
    return m_bridge.EvaluateInitialAttachment(actor->handle, key, node->worldMatrix, entity.local.Generation());
}

Result<void> RuntimeSpine::SetMixRuleTable(const scene::PresentationScene& scene, EntityRef entity,
                                           const spine_2d::SpineMixRuleTable& table) noexcept {
    const auto* actor = FindLive(scene, entity);
    if (!actor)
        return Failure(ErrorCode::StaleLease, "stale Spine mix rule host");
    return m_bridge.SetMixRuleTable(actor->handle, table);
}

Result<void> RuntimeSpine::SetMixDuration(const scene::PresentationScene& scene, EntityRef entity, StringView fromAnim,
                                          StringView toAnim, float durationSec) noexcept {
    const auto* actor = FindLive(scene, entity);
    if (!actor)
        return Failure(ErrorCode::StaleLease, "stale Spine mix rule host");
    return m_bridge.SetMixDuration(actor->handle, fromAnim, toAnim, durationSec);
}

Result<void> RuntimeSpine::SetMixDurationByKey(const scene::PresentationScene& scene, EntityRef entity,
                                               uint32_t fromAnimKey, uint32_t toAnimKey, float durationSec) noexcept {
    const auto* actor = FindLive(scene, entity);
    if (!actor)
        return Failure(ErrorCode::StaleLease, "stale Spine mix rule host");
    return m_bridge.SetMixDurationByKey(actor->handle, fromAnimKey, toAnimKey, durationSec);
}

Result<void> RuntimeSpine::SetDefaultMixDuration(const scene::PresentationScene& scene, EntityRef entity,
                                                 float durationSec) noexcept {
    const auto* actor = FindLive(scene, entity);
    if (!actor)
        return Failure(ErrorCode::StaleLease, "stale Spine mix rule host");
    return m_bridge.SetDefaultMixDuration(actor->handle, durationSec);
}

Result<float> RuntimeSpine::QueryMixDuration(const scene::PresentationScene& scene, EntityRef entity,
                                             StringView fromAnim, StringView toAnim) const noexcept {
    const auto* actor = FindLive(scene, entity);
    if (!actor)
        return Failure(ErrorCode::StaleLease, "stale Spine mix rule host");
    return m_bridge.QueryMixDuration(actor->handle, fromAnim, toAnim);
}

Result<float> RuntimeSpine::QueryLastAppliedMixDuration(const scene::PresentationScene& scene, EntityRef entity,
                                                        uint32_t trackIndex) const noexcept {
    const auto* actor = FindLive(scene, entity);
    if (!actor)
        return Failure(ErrorCode::StaleLease, "stale Spine mix rule host");
    return m_bridge.QueryLastAppliedMixDuration(actor->handle, trackIndex);
}

Result<uint64_t> RuntimeSpine::PlayAnimationByName(const scene::PresentationScene& scene, EntityRef entity,
                                                   uint32_t trackIndex, StringView animName, bool loop,
                                                   float mixDurationOverride) noexcept {
    const auto* actor = FindLive(scene, entity);
    if (!actor)
        return Failure(ErrorCode::StaleLease, "stale Spine play host");
    return m_bridge.SetAnimationByName(actor->handle, trackIndex, animName, loop, mixDurationOverride);
}

Result<void> RuntimeSpine::ApplyCompositeSkin(const scene::PresentationScene& scene, EntityRef entity,
                                              const spine_2d::SpineCompositeSkinSpec& spec) noexcept {
    const auto* actor = FindLive(scene, entity);
    if (!actor)
        return Failure(ErrorCode::StaleLease, "stale Spine skin host");
    return m_bridge.ApplyCompositeSkin(actor->handle, spec);
}

Result<void> RuntimeSpine::ApplyCompositeSkinByKeys(const scene::PresentationScene& scene, EntityRef entity,
                                                    Span<const uint32_t> skinKeys) noexcept {
    const auto* actor = FindLive(scene, entity);
    if (!actor)
        return Failure(ErrorCode::StaleLease, "stale Spine skin host");
    if (skinKeys.IsEmpty())
        return Failure(ErrorCode::InvalidArgument, "composite skin keys must not be empty");
    for (size_t i = 0u; i < skinKeys.Size(); ++i) {
        if (skinKeys[i] == 0u)
            return Failure(ErrorCode::InvalidArgument, "composite skin layer key must be non-zero");
    }
    return m_bridge.ApplyOutfit(actor->handle, skinKeys, {});
}

Result<spine_2d::SpineCompositeSkinSpec> RuntimeSpine::QueryActiveCompositeSkin(const scene::PresentationScene& scene,
                                                                                EntityRef entity) const noexcept {
    const auto* actor = FindLive(scene, entity);
    if (!actor)
        return Failure(ErrorCode::StaleLease, "stale Spine skin host");
    return m_bridge.QueryActiveCompositeSkin(actor->handle);
}

const spine_2d::SpineAnimationEventQueue* RuntimeSpine::AnimationEvents(const scene::PresentationScene& scene,
                                                                        EntityRef entity) const noexcept {
    const auto* actor = FindLive(scene, entity);
    return actor ? m_bridge.AnimationEventQueue(actor->handle) : nullptr;
}

uint32_t RuntimeSpine::DrainAnimationEvents(const scene::PresentationScene& scene, EntityRef entity,
                                            Span<spine_2d::SpineAnimationEvent> outEvents) noexcept {
    const auto* actor = FindLive(scene, entity);
    return actor ? m_bridge.DrainAnimationEvents(actor->handle, outEvents) : 0u;
}

Result<void> RuntimeSpine::QueryBoneSocketTransform(const scene::PresentationScene& scene, EntityRef entity,
                                                    StringView boneName,
                                                    spine_2d::SpineBoneSocketTransform& outSocket) const noexcept {
    const auto* actor = FindLive(scene, entity);
    if (!actor)
        return Failure(ErrorCode::StaleLease, "stale Spine bone socket host");
    const auto* node = scene.GetNode(entity);
    return m_bridge.QueryBoneSocketTransform(actor->handle, boneName, outSocket, node->worldMatrix);
}

Result<void> RuntimeSpine::QueryBoneSocketTransformByKey(const scene::PresentationScene& scene, EntityRef entity,
                                                         uint32_t boneKey,
                                                         spine_2d::SpineBoneSocketTransform& outSocket) const noexcept {
    const auto* actor = FindLive(scene, entity);
    if (!actor)
        return Failure(ErrorCode::StaleLease, "stale Spine bone socket host");
    const auto* node = scene.GetNode(entity);
    return m_bridge.QueryBoneSocketTransformByKey(actor->handle, boneKey, outSocket, node->worldMatrix);
}

Result<void> RuntimeSpine::Advance(const scene::PresentationScene& scene, uint64_t sequence,
                                   float visualDeltaSeconds) noexcept {
    Error first{};
    size_t kept = 0;
    for (auto& actor : m_actors.AsSpan()) {
        const auto* node = scene.GetNode(actor.entity);
        if (!node || node->uuid != actor.uuid) {
            (void)m_bridge.DestroyInstance(actor.handle);
            continue;
        }
        if (node->activeInHierarchy && (visualDeltaSeconds > 0.0f || !m_bridge.TryGetPublishedSnapshot(actor.handle))) {
            actor.sampleAttempted = true;
            const auto step = m_bridge.AdvanceInstance(actor.handle, sequence, visualDeltaSeconds);
            if (step.IsErr() && first.IsOk())
                first = step.GetError();
            if (step.IsOk()) {
                if (!actor.hasPreviewOrigin) {
                    const auto* pose = m_bridge.TryGetPublishedSnapshot(actor.handle);
                    if (pose && !pose->vertices.IsEmpty()) {
                        actor.previewOrigin = pose->localBounds.position;
                        actor.hasPreviewOrigin = true;
                    }
                }
                (void)m_bridge.DispatchPendingEvents(actor.handle, nullptr, nullptr);
                if (visualDeltaSeconds > 0.0f && m_stepEventObserver != nullptr) {
                    const auto* q = m_bridge.AnimationEventQueue(actor.handle);
                    if (q != nullptr && !q->IsEmpty()) {
                        m_stepEventObserver(m_stepEventContext, scene, actor.entity, sequence, q->Events());
                    }
                }
            }
        } else {
            // Zero-step redraw tick or inactive node: clear per-step animation events (zero-step redraw invariance).
            m_bridge.ClearAnimationEvents(actor.handle);
        }
        m_actors[kept++] = actor;
    }
    while (m_actors.Size() > kept)
        m_actors.PopBack();
    return first;
}

Result<void> RuntimeSpine::DrawWorld(const scene::PresentationScene& scene, render::Graphics2D& graphics,
                                     const SpineDrawState& state, uint32_t deviceGeneration,
                                     uint16_t viewportId) noexcept {
    const auto mark = graphics.CaptureWatermark();
    for (const auto& actor : m_actors.AsSpan()) {
        const auto* node = scene.GetNode(actor.entity);
        if (!node || node->uuid != actor.uuid || !node->effectiveVisible || !node->activeInHierarchy)
            continue;
        // Fixed-only ticks may spawn actors and redraw before the first visual Update.
        // Extraction cannot evaluate a pose or advance the animation clock.
        if (!m_bridge.TryGetPublishedSnapshot(actor.handle))
            continue;
        spine_2d::SpineViewportExtractParams vp{};
        vp.targetGeneration = deviceGeneration;
        vp.viewportId = viewportId;
        vp.hostToTarget = node->worldMatrix;
        vp.parentOpacity = node->inheritedTint.a;
        vp.baseSourceOrder.creationOrder = node->insertionSeq;
        vp.sortingGroupId = actor.entity.local.Index() + 1u;
        const auto drawn = Draw(actor.entity, graphics, state, vp);
        if (drawn.IsErr()) {
            graphics.RollbackToWatermark(mark);
            return drawn.GetError();
        }
    }
    return Result<void>::Success();
}

Result<uint32_t> RuntimeSpine::Draw(EntityRef entity, render::Graphics2D& graphics, const SpineDrawState& state,
                                    const spine_2d::SpineViewportExtractParams& params) noexcept {
    const auto* actor = Find(entity);
    if (!actor)
        return Failure(ErrorCode::StaleLease, "stale Spine draw");
    auto extract = params;
    extract.parentOpacity = 1.0f;
    if (!(params.parentOpacity >= 0.0f && params.parentOpacity <= 1.0f)) {
        return Failure(ErrorCode::InvalidArgument, "invalid actor opacity");
    }
    auto result = m_bridge.ExtractForViewport(actor->handle, extract, m_draw);
    if (result.IsErr())
        return result.GetError();
    const auto mark = graphics.CaptureWatermark();
    uint32_t count = 0u;
    const auto submit = [&]() noexcept -> Result<void> {
        for (const auto& cmd : m_draw.orderedCommands.AsSpan()) {
            if (cmd.kind == spine_2d::SpineOrderedEntryKind::InterleaveMarker) {
                // Splitting a slot alone adds no draws. Only explicitly bound targets contribute.
                if (cmd.visible && m_interleaveDraw) {
                    const auto before = graphics.Items().Size();
                    auto added = m_interleaveDraw(m_interleaveContext, entity, cmd.slotKey, graphics, params, count);
                    if (added.IsErr())
                        return added.GetError();
                    const auto after = graphics.Items().Size();
                    if (after < before || after - before != added.Value() || added.Value() > UINT32_MAX - count)
                        return Failure(ErrorCode::InvalidState, "invalid Spine interleave draw count");
                    count += added.Value();
                }
                continue;
            }
            if (cmd.meshChunkIndex >= m_draw.meshChunks.Size())
                return Failure(ErrorCode::IncompatibleContent, "invalid Spine mesh command index");
            const auto& chunk = m_draw.meshChunks[cmd.meshChunkIndex];
            if (!chunk.vertexCount || !chunk.indexCount)
                continue;
            const Page* page = FindPage(chunk.pageTextureGuid);
            if (!page)
                return Failure(ErrorCode::MissingDependency, "unmounted Spine page");
            const bool additive = chunk.blendMode == spine_2d::SpineBlendMode::Additive;
            const bool multiply = chunk.blendMode == spine_2d::SpineBlendMode::Multiply;
            if (chunk.blendMode == spine_2d::SpineBlendMode::Screen) {
                return Failure(ErrorCode::UnsupportedPlatform, "no screen pipeline");
            }
            auto* vertices = m_draw.vertices.Data() + chunk.firstVertex;
            auto* indices = m_draw.indices.Data() + chunk.firstIndex;
            bool hasDark = false;
            for (uint32_t v = 0u; v < chunk.vertexCount; ++v) {
                const uint32_t light = vertices[v].colorRGBA;
                const auto alpha =
                    static_cast<uint32_t>(static_cast<float>(light >> 24u) * params.parentOpacity + 0.5f);
                vertices[v].colorRGBA = Tint(light, alpha, additive);
                if (chunk.twoColor) {
                    auto& dark = m_draw.darkColors[chunk.firstVertex + v].darkRGBA;
                    dark = Tint(dark, alpha, true);
                    hasDark |= dark != 0u;
                }
            }
            for (uint32_t i = 0u; i < chunk.indexCount; ++i) {
                const auto idx = static_cast<uint32_t>(indices[i]);
                if (idx < chunk.firstVertex || idx - chunk.firstVertex >= chunk.vertexCount)
                    return Failure(ErrorCode::IncompatibleContent, "Spine chunk index outside segment");
                indices[i] = static_cast<uint16_t>(idx - chunk.firstVertex);
            }
            render::Mesh2DData mesh{};
            mesh.vertices = Span<const render::Vertex2D>(vertices, chunk.vertexCount);
            mesh.indices16 = Span<const uint16_t>(indices, chunk.indexCount);
            mesh.indexFormat = rhi::IndexFormat::Uint16;
            mesh.sampler = page->filter == spine::Spn1FilterMode::Linear ? state.linear : state.nearest;
            mesh.transform = Mat3::Identity();
            for (uint32_t pass = 0u; pass < (hasDark ? 2u : 1u); ++pass) {
                if (pass == 1u) {
                    for (uint32_t v = 0u; v < chunk.vertexCount; ++v)
                        vertices[v].colorRGBA = m_draw.darkColors[chunk.firstVertex + v].darkRGBA;
                }
                const uint64_t textureId = pass == 0u ? page->textureId : page->darkTextureId;
                mesh.texture = m_store.resolve(m_store.context, textureId);
                mesh.pipeline = multiply && pass == 0u ? state.multiply : state.premultiplied;
                mesh.blendMode = static_cast<uint8_t>(multiply && pass == 0u ? render::BlendMode2D::Multiply
                                                                             : render::BlendMode2D::PremultipliedAlpha);
                if (!mesh.texture.IsValid() || !mesh.pipeline.IsValid() || !mesh.sampler.IsValid())
                    return Failure(ErrorCode::MissingDependency, "Spine GPU resource unavailable");
                render::DrawSubmitOptions opts{};
                opts.pipeline = mesh.pipeline;
                opts.sampler = mesh.sampler;
                opts.blendMode = mesh.blendMode;
                opts.sortingLayer = params.sortingLayer;
                opts.zIndex = params.orderInLayer;
                opts.sortingGroupId = opts.groupOrder = params.sortingGroupId;
                opts.partOrder = count;
                const auto emitted = graphics.DrawMeshWithOptions(mesh, opts);
                if (emitted.IsErr())
                    return emitted.GetError();
                ++count;
            }
        }
        return Result<void>::Success();
    };
    const auto submitted = submit();
    if (submitted.IsErr()) {
        graphics.RollbackToWatermark(mark);
        return submitted.GetError();
    }
    return count;
}

} // namespace nova::runtime2d::internal

#endif
