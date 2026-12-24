#pragma once

#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE

#include "presentation/presentation_scene.hpp"
#include "presentation_catalog.hpp"
#include "spine_2d.hpp"

namespace nova::runtime2d::internal {

// A catalog owns a disjoint set of renderer registrations. Failed candidates
// unregister only their pages. Resolve handles again on each device generation.
struct SpinePageStore {
    void* context = nullptr;
    Result<void> (*upload)(void*, uint64_t, uint32_t, uint32_t, Span<const uint8_t>) noexcept = nullptr;
    rhi::TextureHandle (*resolve)(const void*, uint64_t) noexcept = nullptr;
    void (*release)(void*, uint64_t) noexcept = nullptr;
};

struct SpineDrawState {
    rhi::RenderPipelineHandle premultiplied{};
    rhi::RenderPipelineHandle multiply{};
    rhi::SamplerHandle linear{};
    rhi::SamplerHandle nearest{};
};

enum class SpineAction : uint8_t { Play, Skin, Socket, Split, MixRule };

struct SpineActionRequest {
    SpineAction action{};
    EntityRef entity{};
    EntityUUID uuid{};
    uint64_t assetGuid = 0u;
    uint64_t key = 0u;
    uint32_t secondaryKey = 0u;
    uint32_t track = 0u;
    int32_t splitOrder = 0;
    float mixSeconds = 0.0f;
    bool loop = false;
    bool useMixRuleTable = false;
    FixedArray<uint32_t, spine_2d::kMaxSkinsInCombination> skinKeys{};
    uint32_t skinKeyCount = 0u;
};

class RuntimeSpine final {
public:
    explicit RuntimeSpine(AllocatorContext allocator) noexcept;
    ~RuntimeSpine() noexcept;
    RuntimeSpine(const RuntimeSpine&) = delete;
    RuntimeSpine& operator=(const RuntimeSpine&) = delete;

    [[nodiscard]] static bool OfficialAvailable() noexcept;
    [[nodiscard]] static Result<void> Validate(void*, uint16_t version, Span<const uint8_t> body) noexcept;
    [[nodiscard]] Result<void> Mount(const asset::PresentationCatalog& catalog, asset::Bytes payload,
                                     SpinePageStore store, uint64_t session, uint64_t epoch) noexcept;
    [[nodiscard]] Result<uint32_t> Execute(const scene::PresentationScene& scene,
                                           const SpineActionRequest& req) noexcept;
    [[nodiscard]] Result<void> Advance(const scene::PresentationScene& scene, uint64_t sequence,
                                       float visualDeltaSeconds) noexcept;
    [[nodiscard]] Result<Transform2D> Socket(const scene::PresentationScene& scene, EntityRef entity,
                                             uint32_t binding) noexcept;
    // Sample the command-time bone without consuming a visual tick or publishing to UI.
    [[nodiscard]] Result<Transform2D> SocketAtCommand(const scene::PresentationScene& scene, EntityRef entity,
                                                      uint64_t socketKey) noexcept;

    // --- Wave 11 Spine 2D ergonomics (mix rules, composite skins, event queue, bone socket world query) ---
    [[nodiscard]] Result<void> SetMixRuleTable(const scene::PresentationScene& scene, EntityRef entity,
                                               const spine_2d::SpineMixRuleTable& table) noexcept;
    [[nodiscard]] Result<void> SetMixDuration(const scene::PresentationScene& scene, EntityRef entity,
                                              StringView fromAnim, StringView toAnim, float durationSec) noexcept;
    [[nodiscard]] Result<void> SetMixDurationByKey(const scene::PresentationScene& scene, EntityRef entity,
                                                   uint32_t fromAnimKey, uint32_t toAnimKey,
                                                   float durationSec) noexcept;
    [[nodiscard]] Result<void> SetDefaultMixDuration(const scene::PresentationScene& scene, EntityRef entity,
                                                     float durationSec) noexcept;
    [[nodiscard]] Result<float> QueryMixDuration(const scene::PresentationScene& scene, EntityRef entity,
                                                 StringView fromAnim, StringView toAnim) const noexcept;
    [[nodiscard]] Result<float> QueryLastAppliedMixDuration(const scene::PresentationScene& scene, EntityRef entity,
                                                            uint32_t trackIndex = 0u) const noexcept;
    [[nodiscard]] Result<uint64_t> PlayAnimationByName(const scene::PresentationScene& scene, EntityRef entity,
                                                       uint32_t trackIndex, StringView animName, bool loop,
                                                       float mixDurationOverride = -1.0f) noexcept;
    [[nodiscard]] Result<void> ApplyCompositeSkin(const scene::PresentationScene& scene, EntityRef entity,
                                                  const spine_2d::SpineCompositeSkinSpec& spec) noexcept;
    [[nodiscard]] Result<void> ApplyCompositeSkinByKeys(const scene::PresentationScene& scene, EntityRef entity,
                                                        Span<const uint32_t> skinKeys) noexcept;
    [[nodiscard]] Result<spine_2d::SpineCompositeSkinSpec> QueryActiveCompositeSkin(
        const scene::PresentationScene& scene, EntityRef entity) const noexcept;
    [[nodiscard]] const spine_2d::SpineAnimationEventQueue* AnimationEvents(const scene::PresentationScene& scene,
                                                                            EntityRef entity) const noexcept;
    [[nodiscard]] uint32_t DrainAnimationEvents(const scene::PresentationScene& scene, EntityRef entity,
                                                Span<spine_2d::SpineAnimationEvent> outEvents) noexcept;
    [[nodiscard]] Result<void> QueryBoneSocketTransform(const scene::PresentationScene& scene, EntityRef entity,
                                                        StringView boneName,
                                                        spine_2d::SpineBoneSocketTransform& outSocket) const noexcept;
    [[nodiscard]] Result<void> QueryBoneSocketTransformByKey(
        const scene::PresentationScene& scene, EntityRef entity, uint32_t boneKey,
        spine_2d::SpineBoneSocketTransform& outSocket) const noexcept;
    [[nodiscard]] uint64_t ActorAssetGuid(const scene::PresentationScene& scene, EntityRef entity) const noexcept {
        const auto* actor = FindLive(scene, entity);
        return actor ? actor->assetGuid : 0u;
    }
    [[nodiscard]] spine_2d::SpineDiagnostics Diagnostics() const noexcept { return m_bridge.QueryDiagnostics(); }
    using StepEventObserver = void (*)(void* context, const scene::PresentationScene& scene, EntityRef entity,
                                       uint64_t sequence, Span<const spine_2d::SpineAnimationEvent> events) noexcept;
    void SetStepEventObserver(void* context, StepEventObserver observer) noexcept {
        m_stepEventContext = context;
        m_stepEventObserver = observer;
    }
    // A window can bind the actor in the same command batch as Play, before
    // the first visual Update publishes a pose. Drawing still needs Snapshot.
    [[nodiscard]] bool HasActor(EntityRef entity) const noexcept { return Find(entity) != nullptr; }
    [[nodiscard]] bool HasActors() const noexcept { return !m_actors.IsEmpty(); }
    [[nodiscard]] bool HasLiveActor(const scene::PresentationScene& scene, EntityRef entity) const noexcept {
        return FindLive(scene, entity) != nullptr;
    }
    [[nodiscard]] bool AwaitingFirstPose(const scene::PresentationScene& scene, EntityRef entity) const noexcept {
        const auto* actor = FindLive(scene, entity);
        return actor && !actor->sampleAttempted;
    }
    [[nodiscard]] const spine_2d::SpineFrameSnapshot* LiveSnapshot(const scene::PresentationScene& scene,
                                                                  EntityRef entity) const noexcept {
        const auto* actor = FindLive(scene, entity);
        return actor ? m_bridge.TryGetPublishedSnapshot(actor->handle) : nullptr;
    }
    // The UI supplies the source extent. Anchor the borrowed character at
    // its first non-empty pose, independent of window lifetime and viewport.
    [[nodiscard]] const Vec2* PreviewOrigin(const scene::PresentationScene& scene, EntityRef entity) const noexcept {
        const auto* actor = FindLive(scene, entity);
        return actor && actor->hasPreviewOrigin ? &actor->previewOrigin : nullptr;
    }
    [[nodiscard]] const spine_2d::SpineFrameSnapshot* Snapshot(EntityRef entity) const noexcept;
    // Private uploads share the renderer's device recovery list with project textures.
    [[nodiscard]] bool OwnsPageTexture(uint64_t id) const noexcept;
    // Drop live actors without unregistering the catalog's pages or asset plans.
    void ClearActors() noexcept {
        for (const auto& actor : m_actors.AsSpan()) {
            (void)m_bridge.DestroyInstance(actor.handle);
        }
        m_actors.Clear();
    }
    [[nodiscard]] uint64_t PoseEvaluations() const noexcept {
        return m_bridge.QueryDiagnostics().totalPoseEvaluations;
    }
    using InterleaveDraw = Result<uint32_t> (*)(void*, EntityRef, uint32_t, render::Graphics2D&,
                                                const spine_2d::SpineViewportExtractParams&, uint32_t) noexcept;
    void SetInterleave(void* context, InterleaveDraw draw) noexcept {
        m_interleaveContext = context;
        m_interleaveDraw = draw;
    }
    [[nodiscard]] bool HasSplit(const scene::PresentationScene& scene, EntityRef entity,
                                 uint64_t slotKey) const noexcept {
        const auto* actor = FindLive(scene, entity);
        return actor && slotKey != 0u && slotKey <= UINT32_MAX &&
               m_bridge.HasSlotInterleave(actor->handle, static_cast<uint32_t>(slotKey));
    }
    [[nodiscard]] Result<void> DrawWorld(const scene::PresentationScene& scene, render::Graphics2D& graphics,
                                         const SpineDrawState& state, uint32_t deviceGeneration,
                                         uint16_t viewportId = 1u) noexcept;
    [[nodiscard]] Result<uint32_t> Draw(EntityRef entity, render::Graphics2D& graphics, const SpineDrawState& state,
                                        const spine_2d::SpineViewportExtractParams& params) noexcept;

private:
    struct Actor {
        EntityRef entity{};
        EntityUUID uuid{};
        uint64_t assetGuid = 0u;
        spine_2d::SpineInstanceHandle handle{};
        // A failed first sample must never become a silent pending preview.
        bool sampleAttempted = false;
        bool hasPreviewOrigin = false;
        Vec2 previewOrigin{};
    };
    struct Page {
        uint64_t guid = 0u;
        uint64_t textureId = 0u;
        uint64_t darkTextureId = 0u;
        uint32_t recordIndex = 0u;
        spine::Spn1FilterMode filter{};
        spine::Spn1ColorEncoding encoding{};
    };

    [[nodiscard]] Result<void> LoadAsset(const asset::PresentationCatalog& catalog, asset::Bytes payload,
                                         uint32_t index, uint64_t epoch) noexcept;
    [[nodiscard]] Result<rhi::TextureHandle> LoadPage(const asset::PresentationCatalog& catalog, asset::Bytes payload,
                                                      uint32_t recordIndex, const spine::Spn1PageEntry& entry,
                                                      uint64_t epoch, bool twoColor) noexcept;
    [[nodiscard]] const Actor* Find(EntityRef entity) const noexcept;
    [[nodiscard]] const Actor* FindLive(const scene::PresentationScene& scene, EntityRef entity) const noexcept {
        const auto* node = scene.GetNode(entity);
        const auto* actor = node ? Find(entity) : nullptr;
        return actor && actor->uuid == node->uuid ? actor : nullptr;
    }
    [[nodiscard]] const Page* FindPage(uint64_t guid) const noexcept;

    AllocatorContext m_allocator;
    SpinePageStore m_store{};
    Array<Page> m_pages;
    Array<Actor> m_actors;
    spine::SpinePrivateBridge m_runtime;
    spine_2d::P03SpinePrivateAdapter m_adapter;
    spine_2d::SpineBridge2D m_bridge;
    spine_2d::SpineViewportDrawList m_draw;
    uint64_t m_creationOrder = 0u;
    bool m_mounted = false;
    void* m_interleaveContext = nullptr;
    InterleaveDraw m_interleaveDraw = nullptr;
    void* m_stepEventContext = nullptr;
    StepEventObserver m_stepEventObserver = nullptr;
};

} // namespace nova::runtime2d::internal

namespace nova::runtime2d {
class Runtime2DApp;

namespace presentation {

// Formal Runtime2DApp-level Spine runtime entrypoints (CORE-08 / C22-03).
// All calls validate Runtime2DApp ownership, active world, and live Spine actor identity.
[[nodiscard]] Result<void> SetRuntimeSpineMixRuleTable(
    Runtime2DApp& app, EntityUUID actorUuid, const spine_2d::SpineMixRuleTable& table) noexcept;
[[nodiscard]] Result<void> SetRuntimeSpineMixDuration(
    Runtime2DApp& app, EntityUUID actorUuid, StringView fromAnim, StringView toAnim, float durationSec) noexcept;
[[nodiscard]] Result<void> SetRuntimeSpineDefaultMixDuration(
    Runtime2DApp& app, EntityUUID actorUuid, float durationSec) noexcept;
[[nodiscard]] Result<float> QueryRuntimeSpineLastAppliedMixDuration(
    const Runtime2DApp& app, EntityUUID actorUuid, uint32_t trackIndex = 0u) noexcept;
[[nodiscard]] Result<uint64_t> PlayRuntimeSpineAnimationByName(
    Runtime2DApp& app, EntityUUID actorUuid, uint32_t trackIndex, StringView animName, bool loop,
    float mixDurationOverride = -1.0f) noexcept;
[[nodiscard]] Result<void> ApplyRuntimeSpineCompositeSkin(
    Runtime2DApp& app, EntityUUID actorUuid, const spine_2d::SpineCompositeSkinSpec& spec) noexcept;
[[nodiscard]] Result<spine_2d::SpineCompositeSkinSpec> QueryRuntimeSpineActiveCompositeSkin(
    const Runtime2DApp& app, EntityUUID actorUuid) noexcept;
[[nodiscard]] Result<void> QueryRuntimeSpineBoneSocketTransform(
    const Runtime2DApp& app, EntityUUID actorUuid, StringView boneName,
    spine_2d::SpineBoneSocketTransform& outSocket) noexcept;
[[nodiscard]] Result<uint32_t> DrainRuntimeSpineAnimationEvents(
    Runtime2DApp& app, EntityUUID actorUuid, Span<spine_2d::SpineAnimationEvent> outEvents) noexcept;
[[nodiscard]] Result<spine_2d::SpineDiagnostics> QueryRuntimeSpineDiagnostics(
    const Runtime2DApp& app) noexcept;

} // namespace presentation
} // namespace nova::runtime2d

#endif
