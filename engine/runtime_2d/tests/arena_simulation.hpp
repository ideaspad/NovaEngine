#pragma once

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "math/pcg32.hpp"
#include "renderer_2d/draw_types.hpp"
#include "runtime_app.hpp"
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
#include "runtime2d_ui_assets.inc"
#include "legacy_hud_locale.hpp"
#endif

namespace nova::runtime2d::test {

namespace detail {

inline constexpr float kArenaHeroMinX = 32.0f;
inline constexpr float kArenaHeroMaxX = 608.0f;
inline constexpr float kArenaHeroMinY = 112.0f;
inline constexpr float kArenaHeroMaxY = 356.0f;
inline constexpr float kArenaSentinelMinX = 64.0f;
inline constexpr float kArenaSentinelMaxX = 576.0f;
inline constexpr float kArenaPickupRadius = 28.0f;
inline constexpr float kArenaMaxSpeedMultiplier = 1000.0f;
inline constexpr uint32_t kArenaMaxLevelSpeedTier = 1000u;

[[nodiscard]] constexpr int32_t SaturatingAddI32(int32_t lhs, int32_t rhs) noexcept {
    const int64_t sum = static_cast<int64_t>(lhs) + static_cast<int64_t>(rhs);
    if (sum > static_cast<int64_t>(INT32_MAX)) {
        return INT32_MAX;
    }
    if (sum < static_cast<int64_t>(INT32_MIN)) {
        return INT32_MIN;
    }
    return static_cast<int32_t>(sum);
}

[[nodiscard]] constexpr uint32_t SaturatingIncU32(uint32_t value) noexcept {
    return value < UINT32_MAX ? (value + 1u) : UINT32_MAX;
}

[[nodiscard]] inline float CanonicalizeZeroF32(float value) noexcept {
    return value == 0.0f ? 0.0f : value;
}

[[nodiscard]] inline float ClampArenaCoord(float value, float minVal, float maxVal) noexcept {
    if (value < minVal) {
        return minVal;
    }
    if (value > maxVal) {
        return maxVal;
    }
    return CanonicalizeZeroF32(value);
}

[[nodiscard]] inline bool IsFiniteActorKinematics(const ActorState2D& actor) noexcept {
    return isfinite(actor.x) != 0 && isfinite(actor.y) != 0 && isfinite(actor.vx) != 0 && isfinite(actor.vy) != 0;
}

} // namespace detail

// The old six-actor input, replay and pixel oracle lives exclusively in test callers.
// Every mutable field belongs to the supplied snapshot, including the random stream.
inline void ApplyCompatScriptLevelAdvance(WorldSnapshotData& state, const ScriptTickOutput* scriptOut) noexcept {
    if (scriptOut != nullptr && scriptOut->requestLevelAdvance) {
        state.levelId = detail::SaturatingIncU32(state.levelId);
        memset(state.sceneName, 0, sizeof(state.sceneName));
        (void)snprintf(state.sceneName, sizeof(state.sceneName), "stage_%02u", state.levelId);
        state.sceneName[sizeof(state.sceneName) - 1u] = '\0';
    }
}

class ArenaSimulation final : public IGameSimulation {
public:
    Result<void> OnReset(WorldSnapshotData& state, uint32_t levelId, StringView sceneName) noexcept override {
        state.levelId = levelId == 0u ? 1u : levelId;
        const StringView name = sceneName.IsEmpty() ? StringView("stage_01") : sceneName;
        const size_t len = name.Size() < sizeof(state.sceneName) ? name.Size() : sizeof(state.sceneName) - 1u;
        memset(state.sceneName, 0, sizeof(state.sceneName));
        if (len > 0u && name.Data() != nullptr) {
            memcpy(state.sceneName, name.Data(), len);
        }
        state.sceneName[len] = '\0';
        state.simTick = 0u;
        state.score = 0;
        state.levelProgress = 0;
        state.actionCount = 0u;
        state.jumpCount = 0u;
        state.cameraX = 320.0f;
        state.cameraY = 192.0f;
        state.cameraZoom = 1.0f;
        state.cameraRotation = 0.0f;
        state.actorCount = 6u;

        for (uint32_t i = 6u; i < kMaxActors; ++i) {
            state.actors[i] = ActorState2D{};
        }

        Pcg32 rng;
        rng.Seed(state.rngState != 0u ? state.rngState : (UINT64_C(0xA5A50000) ^ state.levelId),
                 state.rngInc != 0u ? state.rngInc : 1u);

        // Actor 0: Player hero (uint64_t offset prevents uint32_t wraparound on large levelId; clamped to arena).
        ActorState2D& hero = state.actors[0];
        hero = ActorState2D{};
        hero.active = true;
        hero.uuidHigh = 1u;
        hero.uuidLow = 100u;
        hero.kind = 1u;
        const uint64_t heroOffset = static_cast<uint64_t>(state.levelId - 1u) * 24u;
        const float rawHeroX = 180.0f + static_cast<float>(heroOffset > 428u ? 428u : heroOffset);
        hero.x = detail::ClampArenaCoord(rawHeroX, detail::kArenaHeroMinX, detail::kArenaHeroMaxX);
        hero.y = 220.0f;
        hero.width = 28.0f;
        hero.height = 28.0f;
        hero.hp = 100;
        hero.colorRgba = render::PackRGBA8(255u, 255u, 255u, 255u);
        hero.atlasTile = 0u;

        // Actors 1..3: Collectible crystals
        const float crystalCoords[3][2] = {{260.0f, 220.0f}, {380.0f, 180.0f}, {490.0f, 260.0f}};
        for (uint32_t i = 0u; i < 3u; ++i) {
            ActorState2D& c = state.actors[1u + i];
            c = ActorState2D{};
            c.active = true;
            c.uuidHigh = 1u;
            c.uuidLow = 200u + i;
            c.kind = 2u;
            c.x = crystalCoords[i][0] + static_cast<float>(rng.NextU32() % 9u) - 4.0f;
            c.y = crystalCoords[i][1];
            c.width = 22.0f;
            c.height = 22.0f;
            c.hp = 1;
            c.colorRgba = render::PackRGBA8(255u, 255u, 255u, 255u);
            c.atlasTile = 1u;
        }

        // Actor 4: Patrolling sentinel (level speed tier capped to prevent extreme velocity overflow).
        ActorState2D& sent = state.actors[4];
        sent = ActorState2D{};
        sent.active = true;
        sent.uuidHigh = 1u;
        sent.uuidLow = 300u;
        sent.kind = 3u;
        sent.x = 420.0f;
        sent.y = 148.0f;
        const uint32_t speedTier =
            state.levelId <= detail::kArenaMaxLevelSpeedTier ? state.levelId : detail::kArenaMaxLevelSpeedTier;
        sent.vx = 60.0f + static_cast<float>(speedTier) * 12.0f;
        sent.width = 26.0f;
        sent.height = 26.0f;
        sent.hp = 50;
        sent.colorRgba = render::PackRGBA8(255u, 255u, 255u);
        sent.atlasTile = 2u;

        // Actor 5: Far offscreen landmark (guarantees Camera2D frustum culling is exercised every frame)
        ActorState2D& farMark = state.actors[5];
        farMark = ActorState2D{};
        farMark.active = true;
        farMark.uuidHigh = 1u;
        farMark.uuidLow = 400u;
        farMark.kind = 4u;
        farMark.x = 2400.0f;
        farMark.y = 1800.0f;
        farMark.width = 32.0f;
        farMark.height = 32.0f;
        farMark.colorRgba = render::PackRGBA8(180u, 120u, 240u, 255u);
        farMark.atlasTile = 3u;

        state.rngState = rng.State();
        state.rngInc = rng.Increment();
        return Result<void>::Success();
    }

    Result<void> OnFixedTick(WorldSnapshotData& state, const SimulationInput& input,
                             const ScriptTickOutput* scriptOut) noexcept override {
        // Fail-closed pre-validation BEFORE mutating state: bounds, timestep, input, and active kinematics.
        if (state.actorCount > kMaxActors) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Runtime2D.Test.Arena"),
                                               StringView("actorCount exceeds kMaxActors"), state.actorCount});
        }
        if (isfinite(input.fixedDt) == 0 || input.fixedDt < 0.0f) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Runtime2D.Test.Arena"),
                                               StringView("fixedDt must be finite and non-negative"), 1u});
        }
        if (isfinite(input.move.x) == 0 || isfinite(input.move.y) == 0) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Runtime2D.Test.Arena"),
                                               StringView("move input must be finite"), 2u});
        }
        if (scriptOut != nullptr && isfinite(scriptOut->speedMultiplier) == 0) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Runtime2D.Test.Arena"),
                                               StringView("script speedMultiplier must be finite"), 3u});
        }
        if (state.actorCount == 0u || !state.actors[0].active) {
            ApplyCompatScriptLevelAdvance(state, scriptOut);
            return Result<void>::Success();
        }
        for (uint32_t i = 0u; i < state.actorCount; ++i) {
            if (state.actors[i].active && !detail::IsFiniteActorKinematics(state.actors[i])) {
                return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Runtime2D.Test.Arena"),
                                                   StringView("active actor has non-finite kinematics"), i});
            }
        }

        Pcg32 rng;
        rng.Restore(Pcg32State{state.rngState, state.rngInc});

        float speedMult = (scriptOut != nullptr && scriptOut->speedMultiplier > 0.0f) ? scriptOut->speedMultiplier
                                                                                      : 1.0f;
        if (speedMult > detail::kArenaMaxSpeedMultiplier) {
            speedMult = detail::kArenaMaxSpeedMultiplier;
        }
        ActorState2D& hero = state.actors[0];
        const float moveSpeed = 160.0f * speedMult;
        const float rawVx = input.move.x * moveSpeed;
        const float rawVy = input.move.y * moveSpeed;
        hero.vx = isfinite(rawVx) != 0 ? detail::CanonicalizeZeroF32(rawVx)
                                       : (rawVx < 0.0f ? -1e6f : 1e6f);
        hero.vy = isfinite(rawVy) != 0 ? detail::CanonicalizeZeroF32(rawVy)
                                       : (rawVy < 0.0f ? -1e6f : 1e6f);

        if (input.jumpJustPressed || input.jumpBuffered) {
            state.jumpCount = detail::SaturatingIncU32(state.jumpCount);
            hero.custom[0] = 12; // jump impulse ticks
        }
        if (hero.custom[0] > 0) {
            hero.vy = detail::CanonicalizeZeroF32(hero.vy - 90.0f);
            --hero.custom[0];
        }

        hero.x = detail::ClampArenaCoord(hero.x + hero.vx * input.fixedDt, detail::kArenaHeroMinX,
                                         detail::kArenaHeroMaxX);
        hero.y = detail::ClampArenaCoord(hero.y + hero.vy * input.fixedDt, detail::kArenaHeroMinY,
                                         detail::kArenaHeroMaxY);

        if (input.primaryJustPressed || input.uiActionTriggered) {
            state.actionCount = detail::SaturatingIncU32(state.actionCount);
            state.score = detail::SaturatingAddI32(state.score, 10);
            state.levelProgress = detail::SaturatingAddI32(state.levelProgress, 5);
        }
        if (scriptOut != nullptr) {
            state.score = detail::SaturatingAddI32(state.score, scriptOut->scoreDelta);
            state.levelProgress = detail::SaturatingAddI32(state.levelProgress, scriptOut->progressDelta);
        }

        // Patrol sentinel & check collectibles deterministically
        for (uint32_t i = 1u; i < state.actorCount; ++i) {
            ActorState2D& a = state.actors[i];
            if (!a.active) {
                continue;
            }
            if (a.kind == 2u) {
                const float dx = a.x - hero.x;
                const float dy = a.y - hero.y;
                if (fabsf(dx) <= detail::kArenaPickupRadius && fabsf(dy) <= detail::kArenaPickupRadius &&
                    (dx * dx + dy * dy <= detail::kArenaPickupRadius * detail::kArenaPickupRadius)) {
                    state.score = detail::SaturatingAddI32(state.score, 25);
                    state.levelProgress = detail::SaturatingAddI32(state.levelProgress, 20);
                    // Deterministic respawn inside arena
                    a.x = 80.0f + static_cast<float>(rng.NextU32() % 480u);
                    a.y = 128.0f + static_cast<float>(rng.NextU32() % 200u);
                }
            } else if (a.kind == 3u) {
                const float nextX = a.x + a.vx * input.fixedDt;
                if (nextX < detail::kArenaSentinelMinX) {
                    a.x = detail::kArenaSentinelMinX;
                    a.vx = detail::CanonicalizeZeroF32(fabsf(a.vx));
                } else if (nextX > detail::kArenaSentinelMaxX) {
                    a.x = detail::kArenaSentinelMaxX;
                    a.vx = detail::CanonicalizeZeroF32(-fabsf(a.vx));
                } else {
                    a.x = detail::CanonicalizeZeroF32(nextX);
                }
            }
        }

        state.rngState = rng.State();
        state.rngInc = rng.Increment();
        ApplyCompatScriptLevelAdvance(state, scriptOut);
        return Result<void>::Success();
    }
};

inline constexpr const char* kDefaultEnUsCsv =
    "key,text,args,note\n"
    "hud.title,Nova2D Runtime,,HUD\n"
    "hud.level,\"Stage {level}\",level:number,HUD\n"
    "hud.score,\"Score: {score}\",score:number,HUD\n"
    "hud.status.running,Running,,HUD\n"
    "hud.status.paused,Paused,,HUD\n"
    "hud.status.focus_lost,Focus Lost,,HUD\n"
    "hud.btn.action,Action,,HUD\n"
    "hud.btn.locale,中文,,HUD\n"
    "hud.btn.restart,Reset,,HUD\n"
    "hud.fallback_tag,EN_FALLBACK_OK,,HUD\n";

inline constexpr const char* kDefaultZhHansCsv =
    "key,text,args,note\n"
    "hud.title,星枢二维运行时,,HUD\n"
    "hud.level,\"关卡 {level}\",level:number,HUD\n"
    "hud.score,\"得分: {score}\",score:number,HUD\n"
    "hud.status.running,运行中,,HUD\n"
    "hud.status.paused,已暂停,,HUD\n"
    "hud.status.focus_lost,已失焦,,HUD\n"
    "hud.btn.action,触发,,HUD\n"
    "hud.btn.locale,EN,,HUD\n"
    "hud.btn.restart,重置,,HUD\n";

inline constexpr const char* kDefaultZhHantCsv =
    "key,text,args,note\n"
    "hud.title,星樞二維運行時,,HUD\n"
    "hud.level,\"關卡 {level}\",level:number,HUD\n"
    "hud.score,\"得分: {score}\",score:number,HUD\n"
    "hud.status.running,運行中,,HUD\n"
    "hud.status.paused,已暫停,,HUD\n"
    "hud.status.focus_lost,已失焦,,HUD\n"
    "hud.btn.action,觸發,,HUD\n"
    "hud.btn.locale,EN,,HUD\n"
    "hud.btn.restart,重置,,HUD\n";

inline void UseArenaHud(ProjectConfig& cfg) noexcept {
    cfg.enableLegacyHudFixture = true;
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
    cfg.rmlOverrideUtf8 = StringView(reinterpret_cast<const char*>(defaultHudRmlBytes), sizeof(defaultHudRmlBytes));
    cfg.rcssOverrideUtf8 = StringView(reinterpret_cast<const char*>(defaultHudRcssBytes), sizeof(defaultHudRcssBytes));
    ConfigureHud(cfg);
#endif
    cfg.zhHansCsvOverride = StringView(kDefaultZhHansCsv);
    cfg.zhHantCsvOverride = StringView(kDefaultZhHantCsv);
    cfg.enUsCsvOverride = StringView(kDefaultEnUsCsv);
}

inline void UseArena(ProjectConfig& cfg) noexcept {
    UseArenaHud(cfg);
    // Stateless and shared by both the initial WebGL session and its restored session.
    static ArenaSimulation simulation;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.simulationMode = SimulationMode::CustomSimulation;
    cfg.simulationModeExplicit = true;
    cfg.simulation = &simulation;
}

} // namespace nova::runtime2d::test
