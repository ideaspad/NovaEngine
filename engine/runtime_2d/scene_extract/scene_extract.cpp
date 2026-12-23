#include "scene_extract.hpp"

#include <utility>

namespace nova::render {
namespace {

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
[[nodiscard]] inline Error MakeExtractError(ErrorCode code, const char*, uint32_t position = 0u) noexcept {
    return Error{code, StringView{}, StringView{}, position};
}
#else
[[nodiscard]] Error MakeExtractError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("Runtime2D.SceneExtract"), StringView(message), position};
}
#endif

[[nodiscard]] uint64_t HashEntityUUID(EntityUUID uuid) noexcept {
    const uint64_t words[2] = {uuid.high, uuid.low};
    return Hash64(words, sizeof(words), UINT64_C(0x454E5432));
}

} // namespace

bool SceneExtractor2D::ReadSprite(const SceneWorld& world, EntityHandle entity, ExtractedSprite2D& output) noexcept {
    if (!world.Entities().IsAlive(entity) || world.Entities().Pending(entity)) {
        return false;
    }
    const auto* meta = world.GetMeta(entity);
    if (meta != nullptr && !meta->active) {
        return false;
    }
    const auto* sprite = world.GetSprite2D(entity);
    if (sprite != nullptr && !sprite->visible) {
        return false;
    }
    output.kind = meta != nullptr ? meta->kind : 0u;
    output.hasSprite = sprite != nullptr;
    output.sprite = sprite != nullptr ? *sprite : Sprite2DComponent{};
    return true;
}

Result<void> SceneExtractor2D::ExtractFromScene(FrozenScene2DSnapshot& output,
                                                  const SceneWorld& world, Span<const SceneSpriteBinding> bindings,
                                                  AllocatorContext allocator, ClockSource clock) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeExtractError(ErrorCode::InvalidArgument, "invalid allocator for extract", 1));
    }
    const uint64_t startNs = clock.IsAvailable() ? clock.NowNs() : 0u;
    Array<FrozenSpriteRecord> records(allocator);
    if (!bindings.IsEmpty() && !records.Reserve(bindings.Size())) {
        return Result<void>::Failure(MakeExtractError(ErrorCode::OutOfMemory, "frozen snapshot reserve failed", 2));
    }

    for (size_t i = 0; i < bindings.Size(); ++i) {
        const SceneSpriteBinding& binding = bindings[i];
        if (!binding.visual.visible) {
            continue;
        }
        if (!world.Entities().IsAlive(binding.entity) || world.Entities().Pending(binding.entity)) {
            continue;
        }
        const HierarchyComponent* node = world.Tree().Get(binding.entity);
        if (node == nullptr) {
            continue;
        }
        const EntityUUID uuid = world.Id(binding.entity);
        if (!uuid.Valid()) {
            continue;
        }
        FrozenSpriteRecord rec;
        rec.entityId = {uuid.high, uuid.low};
        rec.entityStableId = HashEntityUUID(uuid);
        rec.stableOrder = binding.stableOrder != 0u ? binding.stableOrder : binding.entity.raw;
        rec.worldTransform = node->worldMatrix;
        rec.visual = binding.visual;

        const Vec2 origin(-binding.visual.pivot.x * binding.visual.size.x,
                          -binding.visual.pivot.y * binding.visual.size.y);
        const Rect2 localRect(origin, binding.visual.size);
        rec.worldBounds = ComputeTransformedRectBounds2D(rec.worldTransform, localRect);

        if (!records.TryPushBack(rec)) {
            return Result<void>::Failure(
                MakeExtractError(ErrorCode::OutOfCapacity, "frozen snapshot push failed", 3));
        }
    }

    output.m_records = std::move(records);
    output.m_sourceWorldKey = world.Key();
    output.m_lastExtractCopyBytes = static_cast<uint64_t>(output.m_records.Size()) * sizeof(FrozenSpriteRecord);
    if (clock.IsAvailable()) {
        const uint64_t endNs = clock.NowNs();
        output.m_lastExtractTimeNs = OptionalMetric<uint64_t>::Available(endNs >= startNs ? endNs - startNs : 0u);
    } else {
        output.m_lastExtractTimeNs = OptionalMetric<uint64_t>::Unavailable();
    }
    return Result<void>::Success();
}

Result<void> SceneExtractor2D::ProjectEntityAnchor(const SceneWorld& world, EntityHandle target, Vec2 worldOffset,
                                                 bool entityVisible, const camera::Camera2DSystem& cameraSystem,
                                                 const camera::SnapshotToken& token, camera::CameraSample sample,
                                                 WorldAnchorProjection2D& out) noexcept {
    out = WorldAnchorProjection2D{};
    if (!IsFiniteFloat2D(worldOffset.x) || !IsFiniteFloat2D(worldOffset.y)) {
        return Result<void>::Failure(MakeExtractError(ErrorCode::InvalidArgument, "anchor offset is non-finite", 1));
    }
    if (!entityVisible || !target.IsValid() || !world.Entities().IsAlive(target) || world.Entities().Pending(target)) {
        out.visible = false;
        out.insideViewport = false;
        return Result<void>::Success();
    }
    const HierarchyComponent* node = world.Tree().Get(target);
    if (node == nullptr) {
        out.visible = false;
        out.insideViewport = false;
        return Result<void>::Success();
    }
    const Vec2 worldAnchor = node->worldMatrix.Apply(worldOffset);
    const Result<camera::ProjectedPoint2D> projected = cameraSystem.WorldToScreen2D(token, worldAnchor, sample);
    if (projected.IsErr()) {
        return Result<void>::Failure(projected.GetError());
    }
    const EntityUUID id = world.Id(target);
    out.targetEntity = {id.high, id.low};
    out.worldAnchor = worldAnchor;
    out.screenAnchor = projected.Value().screenLogicalPos;
    out.designAnchor = projected.Value().designCanvasPos;
    out.insideViewport = projected.Value().insideViewport;
    out.visible = projected.Value().insideViewport;
    return Result<void>::Success();
}

} // namespace nova::render
