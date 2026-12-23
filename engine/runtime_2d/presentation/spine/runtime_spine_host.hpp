#pragma once

#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE

#include "../../renderer_2d.hpp"
#include "runtime_spine.hpp"
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
#include "../../../foundation/memory/ownership.hpp"
#include "ui_presentation_types.hpp"
#endif

namespace nova::runtime2d::internal {

[[nodiscard]] inline SpinePageStore MakeSpinePageStore(Renderer2D& renderer) noexcept {
    return {&renderer,
            [](void* ptr, uint64_t id, uint32_t w, uint32_t h, Span<const uint8_t> pixels) noexcept {
                return static_cast<Renderer2D*>(ptr)->RegisterProjectTextureRGBA8(id, w, h, pixels, true);
            },
            [](const void* ptr, uint64_t id) noexcept {
                return static_cast<const Renderer2D*>(ptr)->ResolveProjectTexture(id);
            },
            [](void* ptr, uint64_t id) noexcept { (void)static_cast<Renderer2D*>(ptr)->UnregisterProjectTexture(id); }};
}

[[nodiscard]] inline SpineDrawState MakeSpineDrawState(const Renderer2D& renderer) noexcept {
    return {renderer.MeshPremulPipeline(), renderer.MeshMultiplyPipeline(), renderer.LinearSampler(),
            renderer.NearestSampler()};
}

#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
// World actors are borrowed by the UI. Neither opening a mirror nor closing one
// can advance, reset, or destroy the animation. Use entity generation + world.
class RuntimeSpinePreview final : public ui_presentation::ISpineSlotSourceAdapter {
public:
    void Attach(RuntimeSpine* source, Renderer2D* renderer, const Unique<scene::PresentationScene>& sceneOwner) noexcept {
        Attach(source, renderer, [](const void* ctx, uint32_t& generation) noexcept {
            const auto& active = *static_cast<const Renderer2D*>(ctx);
            generation = active.DeviceGeneration();
            return MakeSpineDrawState(active);
        }, sceneOwner);
    }

    using ResolveDrawState = SpineDrawState (*)(const void*, uint32_t&) noexcept;
    void Attach(RuntimeSpine* source, const void* renderer, ResolveDrawState resolve,
                const Unique<scene::PresentationScene>& sceneOwner) noexcept {
        m_source = source;
        m_renderer = renderer;
        m_resolve = resolve;
        m_sceneOwner = &sceneOwner;
    }

    [[nodiscard]] bool HasActor(uint64_t world, uint64_t id) const noexcept override {
        return m_source && m_sceneOwner && *m_sceneOwner &&
               m_source->HasLiveActor(**m_sceneOwner, {world, EntityHandle{id}});
    }

    [[nodiscard]] bool AwaitingFirstPose(uint64_t world, uint64_t id) const noexcept override {
        return m_source && m_renderer && m_resolve && m_sceneOwner && *m_sceneOwner &&
               m_source->AwaitingFirstPose(**m_sceneOwner, {world, EntityHandle{id}});
    }

    [[nodiscard]] Result<uint32_t> EvaluatePoseOnce(const ui_presentation::SpinePoseRequest& req) noexcept override {
        const auto* snap = LiveSnapshot(req.worldKey, req.sourceInstanceId);
        if (!snap || snap->poseVersion > UINT32_MAX)
            return Stale();
        return static_cast<uint32_t>(snap->poseVersion);
    }

    [[nodiscard]] Result<uint32_t>
    ExtractDrawSpans(uint64_t world, uint64_t id, uint32_t version,
                     Span<ui_presentation::SpineSlotDrawSpan> spans) const noexcept override {
        const auto* snap = LiveSnapshot(world, id);
        if (!snap || (version && snap->poseVersion != version))
            return Stale();
        if (spans.IsEmpty())
            return Error{ErrorCode::OutOfCapacity, StringView("Spine.Preview"), {}, 0u};
        // Exactly one paint record for the character. SubmitDirect consumes
        // the complete ordered mesh, including all slot splits and UVs.
        spans[0] = {};
        spans[0].skeletonInstanceId = id;
        spans[0].poseSequence = version;
        return 1u;
    }

    [[nodiscard]] Result<void> SubmitDirect(uint64_t world, uint64_t id, uint32_t version,
                                            const Transform2D& sourceToPhysical, float opacity,
                                            render::Graphics2D& graphics) noexcept override {
        const EntityRef entity{world, EntityHandle{id}};
        const auto* snap = LiveSnapshot(world, id);
        if (!snap || (version && snap->poseVersion != version) || !m_renderer || !m_resolve)
            return Stale();
        Transform2D local = Transform2D::Identity();
        // Recentring on the current pose would cancel root translation and
        // move the whole character whenever clipping or an attachment changes.
        if (const auto* origin = m_source->PreviewOrigin(**m_sceneOwner, entity)) {
            local.m02 = -origin->x;
            local.m12 = -origin->y;
        } else if (!snap->vertices.IsEmpty()) {
            return Stale();
        }
        spine_2d::SpineViewportExtractParams params{};
        params.hostToTarget = sourceToPhysical.Compose(local);
        params.parentOpacity = opacity;
        const auto state = m_resolve(m_renderer, params.targetGeneration);
        params.canvasId = 2u;
        auto drawn = m_source->Draw(entity, graphics, state, params);
        if (drawn.IsErr())
            return drawn.GetError();
        return Result<void>::Success();
    }

    void ReleaseSubscription(uint64_t, uint64_t, ui_presentation::SlotOwnership) noexcept override {}

private:
    [[nodiscard]] const spine_2d::SpineFrameSnapshot* LiveSnapshot(uint64_t world, uint64_t id) const noexcept {
        if (!m_source || !m_sceneOwner || !*m_sceneOwner) return nullptr;
        return m_source->LiveSnapshot(**m_sceneOwner, {world, EntityHandle{id}});
    }
    [[nodiscard]] static Error Stale() noexcept {
        return Error{ErrorCode::StaleLease, StringView("Spine.Preview"), StringView("stale pose"), 0u};
    }
    RuntimeSpine* m_source = nullptr;
    // The bundle replaces the scene at world commit. Never retain the retired scene.
    const Unique<scene::PresentationScene>* m_sceneOwner = nullptr;
    const void* m_renderer = nullptr;
    ResolveDrawState m_resolve = nullptr;
};
#endif

} // namespace nova::runtime2d::internal

#endif
