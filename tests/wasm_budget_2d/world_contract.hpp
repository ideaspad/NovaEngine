#pragma once

// Public zero-STL contract header for P0-5 Web 2D WASM budget verification.
// Strict ADR-0012 boundary: includes only C standard integer/memory headers;
// zero STL containers, zero daScript headers, zero RmlUi headers.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace nova::budget2d {

inline constexpr uint32_t kArenaWidth = 320u;
inline constexpr uint32_t kArenaHeight = 200u;
inline constexpr uint32_t kMaxWorldEntities = 8u;
inline constexpr uint32_t kDefaultLevelId = 101u;
inline constexpr uint64_t kDefaultWorldKey = UINT64_C(0x0000000700000065);
inline constexpr uint64_t kDefaultSeed = UINT64_C(0x20261215B2D00001);

inline constexpr uint32_t kEntityKindCoin = 1u;
inline constexpr uint32_t kEntityKindHazard = 2u;

inline constexpr uint32_t kRuleIdA = 1u;
inline constexpr uint32_t kRuleIdB = 2u;

inline constexpr int32_t kScriptOk = 0;
inline constexpr int32_t kScriptNotReady = -1;
inline constexpr int32_t kScriptBadArg = -2;
inline constexpr int32_t kScriptPanic = -20;
inline constexpr int32_t kScriptUnsupported = -50;
inline constexpr int32_t kScriptBadMagic = -60;
inline constexpr int32_t kScriptBadVersion = -61;
inline constexpr int32_t kScriptBadSerializerVer = -62;
inline constexpr int32_t kScriptTargetMismatch = -63;
inline constexpr int32_t kScriptLayoutMismatch = -64;
inline constexpr int32_t kScriptBindingMismatch = -65;
inline constexpr int32_t kScriptCorruptPayload = -66;
inline constexpr int32_t kScriptDeserializeFail = -67;
inline constexpr int32_t kScriptSimulateFail = -68;
inline constexpr int32_t kScriptMissingExport = -69;
inline constexpr int32_t kScriptSerializeFail = -70;

struct WorldEntity {
    int32_t x = 0;
    int32_t y = 0;
    int32_t vx = 0;
    int32_t vy = 0;
    int32_t kind = 0;
    int32_t active = 0;
    int32_t radius = 0;
    int32_t value = 0;
};

static_assert(sizeof(WorldEntity) == 32u);
static_assert(alignof(WorldEntity) == 4u);
static_assert(offsetof(WorldEntity, x) == 0u);
static_assert(offsetof(WorldEntity, y) == 4u);
static_assert(offsetof(WorldEntity, vx) == 8u);
static_assert(offsetof(WorldEntity, vy) == 12u);
static_assert(offsetof(WorldEntity, kind) == 16u);
static_assert(offsetof(WorldEntity, active) == 20u);
static_assert(offsetof(WorldEntity, radius) == 24u);
static_assert(offsetof(WorldEntity, value) == 28u);

struct WorldState {
    uint64_t worldKey = 0u;
    uint64_t rngState = 0u;
    uint64_t stateChecksum = 0u;
    uint32_t levelId = 0u;
    uint32_t tick = 0u;
    int32_t score = 0;
    int32_t scoreDelta = 10;
    int32_t playerX = 80;
    int32_t playerY = 100;
    int32_t playerVx = 0;
    int32_t playerVy = 0;
    uint32_t boostClicks = 0u;
    uint32_t actionCount = 0u;
    int32_t lastBoostTick = -1;
    uint32_t ruleId = kRuleIdA;
    uint32_t activeObjects = 0u;
    uint32_t coinsCollected = 0u;
    uint32_t gameOver = 0u;
    uint32_t eventCount = 0u;
    WorldEntity entities[kMaxWorldEntities]{};
};

static_assert(sizeof(WorldState) == 344u);
static_assert(alignof(WorldState) == 8u);
static_assert(offsetof(WorldState, worldKey) == 0u);
static_assert(offsetof(WorldState, rngState) == 8u);
static_assert(offsetof(WorldState, stateChecksum) == 16u);
static_assert(offsetof(WorldState, levelId) == 24u);
static_assert(offsetof(WorldState, tick) == 28u);
static_assert(offsetof(WorldState, score) == 32u);
static_assert(offsetof(WorldState, scoreDelta) == 36u);
static_assert(offsetof(WorldState, playerX) == 40u);
static_assert(offsetof(WorldState, playerY) == 44u);
static_assert(offsetof(WorldState, playerVx) == 48u);
static_assert(offsetof(WorldState, playerVy) == 52u);
static_assert(offsetof(WorldState, boostClicks) == 56u);
static_assert(offsetof(WorldState, actionCount) == 60u);
static_assert(offsetof(WorldState, lastBoostTick) == 64u);
static_assert(offsetof(WorldState, ruleId) == 68u);
static_assert(offsetof(WorldState, activeObjects) == 72u);
static_assert(offsetof(WorldState, coinsCollected) == 76u);
static_assert(offsetof(WorldState, gameOver) == 80u);
static_assert(offsetof(WorldState, eventCount) == 84u);
static_assert(offsetof(WorldState, entities) == 88u);

struct ScriptRuntimeInfo {
    const char* tierName = "";
    bool hasCompilerFrontend = false;
    bool supportsDynamicSwap = false;
    int32_t compilerEntryCount = 0;
    int32_t sourceReadCount = 0;
    uint32_t loadedRuleId = 0u;
    uint32_t swapCount = 0u;
    uint32_t hostEventsReceived = 0u;
};

[[nodiscard]] constexpr uint64_t FnvMixU64(uint64_t hash, uint64_t v) noexcept {
    return (hash ^ v) * UINT64_C(1099511628211);
}

[[nodiscard]] constexpr uint64_t FnvMixI32(uint64_t hash, int32_t v) noexcept {
    return FnvMixU64(hash, static_cast<uint64_t>(static_cast<uint32_t>(v)));
}

[[nodiscard]] constexpr uint64_t FnvMixU32(uint64_t hash, uint32_t v) noexcept {
    return FnvMixU64(hash, static_cast<uint64_t>(v));
}

[[nodiscard]] inline uint64_t ComputeWorldChecksum(const WorldState& st) noexcept {
    uint64_t h = UINT64_C(14695981039346656037);
    h = FnvMixU64(h, st.worldKey);
    h = FnvMixU64(h, st.rngState);
    h = FnvMixU32(h, st.levelId);
    h = FnvMixU32(h, st.tick);
    h = FnvMixI32(h, st.score);
    h = FnvMixI32(h, st.scoreDelta);
    h = FnvMixI32(h, st.playerX);
    h = FnvMixI32(h, st.playerY);
    h = FnvMixI32(h, st.playerVx);
    h = FnvMixI32(h, st.playerVy);
    h = FnvMixU32(h, st.boostClicks);
    h = FnvMixU32(h, st.actionCount);
    h = FnvMixI32(h, st.lastBoostTick);
    h = FnvMixU32(h, st.ruleId);
    h = FnvMixU32(h, st.activeObjects);
    h = FnvMixU32(h, st.coinsCollected);
    h = FnvMixU32(h, st.gameOver);
    h = FnvMixU32(h, st.eventCount);
    for (uint32_t i = 0u; i < kMaxWorldEntities; ++i) {
        const WorldEntity& e = st.entities[i];
        h = FnvMixI32(h, e.x);
        h = FnvMixI32(h, e.y);
        h = FnvMixI32(h, e.vx);
        h = FnvMixI32(h, e.vy);
        h = FnvMixI32(h, e.kind);
        h = FnvMixI32(h, e.active);
        h = FnvMixI32(h, e.radius);
        h = FnvMixI32(h, e.value);
    }
    return h;
}

// Isolated script backend functions (implemented either by bridge_nano_aot.cpp or bridge_nvprog_restore.cpp).
[[nodiscard]] int32_t InitScriptBackend() noexcept;
void ShutdownScriptBackend() noexcept;
[[nodiscard]] int32_t LoadScriptPackage(const uint8_t* bytes, uint32_t len) noexcept;
[[nodiscard]] int32_t ScriptInitWorld(WorldState& state, uint64_t seed, uint64_t worldKey, uint32_t levelId) noexcept;
[[nodiscard]] int32_t ScriptStepWorld(WorldState& state,
                                      int32_t moveDir,
                                      int32_t moveY,
                                      int32_t actionPressed,
                                      int32_t boostClicked) noexcept;
[[nodiscard]] int32_t ScriptTriggerPanic(WorldState& state) noexcept;
[[nodiscard]] ScriptRuntimeInfo QueryScriptRuntimeInfo() noexcept;

} // namespace nova::budget2d
