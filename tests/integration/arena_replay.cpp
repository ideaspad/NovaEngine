#include <stdio.h>

#include "tests/arena_simulation.hpp"

namespace {
using nova::StringView;
using namespace nova::runtime2d;

bool Replay(IGameSimulation& simulation, WorldSnapshotData& state) noexcept {
    SimulationInput input{};
    input.primaryJustPressed = true;
    input.jumpJustPressed = true;
    ScriptTickOutput output{};
    output.scoreDelta = 7;
    output.progressDelta = 3;
    output.requestLevelAdvance = true;
    if (simulation.OnFixedTick(state, input, &output).IsErr() || state.score != 17 || state.levelProgress != 8 ||
        state.jumpCount != 1u || state.actionCount != 1u || state.levelId != 2u ||
        StringView(state.sceneName) != StringView("stage_02")) {
        return false;
    }

    // Force one pickup so both replays must advance their own random stream.
    const uint64_t before = state.rngState;
    state.actors[1].x = state.actors[0].x;
    state.actors[1].y = state.actors[0].y;
    return simulation.OnFixedTick(state, SimulationInput{}, nullptr).IsOk() && state.score == 42 &&
           state.levelProgress == 28 && state.rngState != before && state.jumpCount == 1u &&
           state.actionCount == 1u && state.levelId == 2u;
}
} // namespace

int main() {
    ProjectConfig cfg{};
    test::UseArena(cfg);
    if (cfg.simulation == nullptr || !cfg.simulationModeExplicit ||
        cfg.simulationMode != SimulationMode::CustomSimulation ||
        cfg.driverPolicy != DriverSelectionPolicy::ExplicitRequired) {
        puts("FAIL arena driver selection");
        return 1;
    }
    WorldSnapshotData first{};
    if (cfg.simulation->OnReset(first, 1u, "first").IsErr() || first.actorCount != 6u ||
        first.actors[0].x != 180.0f || first.actors[5].x != 2400.0f ||
        StringView(first.sceneName) != StringView("first")) {
        puts("FAIL arena reset");
        return 2;
    }
    WorldSnapshotData second = first;
    if (!Replay(*cfg.simulation, first) || !Replay(*cfg.simulation, second)) {
        puts("FAIL arena input, script deltas, level advance or pickup");
        return 3;
    }
    if (first.rngState != second.rngState || first.rngInc != second.rngInc ||
        first.actors[0].y != second.actors[0].y || first.actors[1].x != second.actors[1].x ||
        first.actors[1].y != second.actors[1].y || first.actors[4].x != second.actors[4].x) {
        puts("FAIL arena replay diverged");
        return 4;
    }
    puts("PASS arena reset, replay, script deltas, level and caller-owned state");
    return 0;
}
