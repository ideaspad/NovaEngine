#pragma once

#include <math.h>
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

// The old six-actor input, replay and pixel oracle lives exclusively in test callers.
// Every mutable field belongs to the supplied snapshot, including the random stream.
inline void ApplyCompatScriptLevelAdvance(WorldSnapshotData& state, const ScriptTickOutput* scriptOut) noexcept {
    if (scriptOut != nullptr && scriptOut->requestLevelAdvance) {
        ++state.levelId;
        snprintf(state.sceneName, sizeof(state.sceneName), "stage_%02u", state.levelId);
    }
}

class ArenaSimulation final : public IGameSimulation {
public:
    Result<void> OnReset(WorldSnapshotData& state, uint32_t levelId, StringView sceneName) noexcept override {
        state.levelId = levelId == 0u ? 1u : levelId;
        const StringView name = sceneName.IsEmpty() ? StringView("stage_01") : sceneName;
        const size_t len = name.Size() < sizeof(state.sceneName) ? name.Size() : sizeof(state.sceneName) - 1u;
        memcpy(state.sceneName, name.Data(), len);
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

        Pcg32 rng;
        rng.Seed(state.rngState != 0u ? state.rngState : (UINT64_C(0xA5A50000) ^ state.levelId),
                 state.rngInc != 0u ? state.rngInc : 1u);

        // Actor 0: Player hero
        ActorState2D& hero = state.actors[0];
        hero = ActorState2D{};
        hero.active = true;
        hero.uuidHigh = 1u;
        hero.uuidLow = 100u;
        hero.kind = 1u;
        hero.x = 180.0f + static_cast<float>((state.levelId - 1u) * 24u);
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

        // Actor 4: Patrolling sentinel
        ActorState2D& sent = state.actors[4];
        sent = ActorState2D{};
        sent.active = true;
        sent.uuidHigh = 1u;
        sent.uuidLow = 300u;
        sent.kind = 3u;
        sent.x = 420.0f;
        sent.y = 148.0f;
        sent.vx = 60.0f + static_cast<float>(state.levelId) * 12.0f;
        sent.width = 26.0f;
        sent.height = 26.0f;
        sent.hp = 50;
        sent.colorRgba = render::PackRGBA8(255u, 255u, 255u, 255u);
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
        if (state.actorCount == 0u || !state.actors[0].active) {
            ApplyCompatScriptLevelAdvance(state, scriptOut);
            return Result<void>::Success();
        }
        Pcg32 rng;
        rng.Restore(Pcg32State{state.rngState, state.rngInc});

        const float speedMult = (scriptOut != nullptr && scriptOut->speedMultiplier > 0.0f)
                                    ? scriptOut->speedMultiplier
                                    : 1.0f;
        ActorState2D& hero = state.actors[0];
        const float moveSpeed = 160.0f * speedMult;
        hero.vx = input.move.x * moveSpeed;
        hero.vy = input.move.y * moveSpeed;

        if (input.jumpJustPressed || input.jumpBuffered) {
            ++state.jumpCount;
            hero.custom[0] = 12; // jump impulse ticks
        }
        if (hero.custom[0] > 0) {
            hero.vy -= 90.0f;
            --hero.custom[0];
        }

        hero.x += hero.vx * input.fixedDt;
        hero.y += hero.vy * input.fixedDt;
        if (hero.x < 32.0f) {
            hero.x = 32.0f;
        } else if (hero.x > 608.0f) {
            hero.x = 608.0f;
        }
        if (hero.y < 112.0f) {
            hero.y = 112.0f;
        } else if (hero.y > 356.0f) {
            hero.y = 356.0f;
        }

        if (input.primaryJustPressed || input.uiActionTriggered) {
            ++state.actionCount;
            state.score += 10;
            state.levelProgress += 5;
        }
        if (scriptOut != nullptr) {
            state.score += scriptOut->scoreDelta;
            state.levelProgress += scriptOut->progressDelta;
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
                if (dx * dx + dy * dy <= 28.0f * 28.0f) {
                    state.score += 25;
                    state.levelProgress += 20;
                    // Deterministic respawn inside arena
                    a.x = 80.0f + static_cast<float>(rng.NextU32() % 480u);
                    a.y = 128.0f + static_cast<float>(rng.NextU32() % 200u);
                }
            } else if (a.kind == 3u) {
                a.x += a.vx * input.fixedDt;
                if (a.x < 64.0f) {
                    a.x = 64.0f;
                    a.vx = fabsf(a.vx);
                } else if (a.x > 576.0f) {
                    a.x = 576.0f;
                    a.vx = -fabsf(a.vx);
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
