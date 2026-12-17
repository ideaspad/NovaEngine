#pragma once

#include <stddef.h>
#include <stdint.h>

namespace nova::aot_test {

inline constexpr uint32_t kFrameWidth = 256u;
inline constexpr uint32_t kFrameHeight = 256u;
inline constexpr uint32_t kFrameBytes = kFrameWidth * kFrameHeight * 4u;
inline constexpr uint32_t kMaxEnemies = 6u;
inline constexpr uint32_t kMaxCoins = 5u;
inline constexpr uint32_t kMaxShots = 4u;
inline constexpr uint32_t kMaxParticles = 8u;
inline constexpr uint32_t kMaxSprites = 64u;

inline constexpr uint64_t kDefaultSeed = UINT64_C(0x20261215E02A0701);
inline constexpr uint64_t kDefaultWorldKey = UINT64_C(0x000000070000002A);
inline constexpr uint64_t kDefaultPlayerEntity = UINT64_C(0x0000000100000001);

inline constexpr int32_t kOk = 0;
inline constexpr int32_t kNotReady = -1;
inline constexpr int32_t kBadTick = -2;
inline constexpr int32_t kLayoutMismatch = -10;
inline constexpr int32_t kCompileFailed = -11;
inline constexpr int32_t kPolicyRejected = -12;
inline constexpr int32_t kScriptPanic = -20;
inline constexpr int32_t kMissingBinding = -40;
inline constexpr int32_t kUnsupported = -50;

enum class ScriptMode : uint8_t {
    Interpreter = 0,
    StandaloneAot = 1,
};

struct EnemyState {
    int32_t x = 0;
    int32_t y = 0;
    int32_t vx = 0;
    int32_t vy = 0;
    int32_t hp = 0;
    int32_t alive = 0;
    int32_t kind = 0;
    int32_t respawnTimer = 0;
};
static_assert(sizeof(EnemyState) == 32u);

struct CoinState {
    int32_t x = 0;
    int32_t y = 0;
    int32_t active = 0;
    int32_t value = 0;
};
static_assert(sizeof(CoinState) == 16u);

struct ShotState {
    int32_t x = 0;
    int32_t y = 0;
    int32_t vx = 0;
    int32_t vy = 0;
    int32_t active = 0;
    int32_t ttl = 0;
};
static_assert(sizeof(ShotState) == 24u);

struct ParticleState {
    int32_t x = 0;
    int32_t y = 0;
    int32_t vx = 0;
    int32_t vy = 0;
    int32_t ttl = 0;
    uint32_t colorRGBA = 0u;
};
static_assert(sizeof(ParticleState) == 24u);

struct alignas(8) GameState {
    uint64_t worldKey = 0u;
    uint64_t playerEntity = 0u;
    uint64_t rngState = 0u;
    uint64_t stateChecksum = 0u;
    int32_t tick = 0;
    int32_t score = 0;
    int32_t hp = 0;
    int32_t stamina = 0;
    int32_t dashCooldown = 0;
    int32_t shotCooldown = 0;
    int32_t combo = 0;
    int32_t coinsCollected = 0;
    int32_t enemiesHit = 0;
    int32_t status = 0;
    int32_t playerX = 0;
    int32_t playerY = 0;
    int32_t playerVx = 0;
    int32_t playerVy = 0;
    int32_t playerFacing = 0;
    int32_t flashTimer = 0;
    EnemyState enemies[kMaxEnemies]{};
    CoinState coins[kMaxCoins]{};
    ShotState shots[kMaxShots]{};
    ParticleState particles[kMaxParticles]{};
};
static_assert(sizeof(GameState) == 656u);
static_assert(alignof(GameState) == 8u);
static_assert(offsetof(GameState, worldKey) == 0u);
static_assert(offsetof(GameState, playerEntity) == 8u);
static_assert(offsetof(GameState, rngState) == 16u);
static_assert(offsetof(GameState, stateChecksum) == 24u);
static_assert(offsetof(GameState, tick) == 32u);
static_assert(offsetof(GameState, enemies) == 96u);
static_assert(offsetof(GameState, coins) == 288u);
static_assert(offsetof(GameState, shots) == 368u);
static_assert(offsetof(GameState, particles) == 464u);

struct RenderSpriteCmd {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    float zDepth = 0.0f;
    float cornerRadius = 0.0f;
    uint32_t colorRGBA = 0u;
    int32_t sortingLayer = 0;
    int32_t zIndex = 0;
    int32_t blendMode = 0;
    uint32_t entityId = 0u;
    uint32_t reserved = 0u;
};
static_assert(sizeof(RenderSpriteCmd) == 48u);

struct alignas(8) RenderBatch {
    uint64_t batchChecksum = 0u;
    int32_t count = 0;
    uint32_t clearColorRGBA = 0u;
    RenderSpriteCmd items[kMaxSprites]{};
};
static_assert(sizeof(RenderBatch) == 3088u);
static_assert(alignof(RenderBatch) == 8u);
static_assert(offsetof(RenderBatch, batchChecksum) == 0u);
static_assert(offsetof(RenderBatch, count) == 8u);
static_assert(offsetof(RenderBatch, clearColorRGBA) == 12u);
static_assert(offsetof(RenderBatch, items) == 16u);

struct InputSample {
    int32_t moveX = 0;
    int32_t moveY = 0;
    int32_t action = 0;
};

struct BridgeInfo {
    ScriptMode mode = ScriptMode::Interpreter;
    const char* modeName = "";
    uint32_t gameStateSize = 0u;
    uint32_t renderBatchSize = 0u;
    uint32_t pointerSize = 0u;
    bool runtimeCompilerPresent = false;
};

// Public C++ bridge interface implemented separately by:
//   - bridge_interp.cpp (daScript 0.6.6 full interpreter, libnova_das_full)
//   - bridge_aot.cpp    (daScript 0.6.6 Standalone AOT + libnova_das_nano)
// Public header carries ZERO daScript or STL includes (ADR-0012).
[[nodiscard]] BridgeInfo QueryScriptBridgeInfo() noexcept;
[[nodiscard]] int32_t InitializeScriptBridge(const char* scriptSource, uint32_t scriptLength) noexcept;
[[nodiscard]] int32_t ResetGameplay(GameState& state, uint64_t seed, uint64_t worldKey, uint64_t playerEntity) noexcept;
[[nodiscard]] int32_t StepGameplay(GameState& state, int32_t tick, const InputSample& input, RenderBatch& batch) noexcept;
[[nodiscard]] int32_t TriggerScriptPanic(GameState& state) noexcept;
[[nodiscard]] int32_t VerifyPolicyGuard() noexcept;
void ShutdownScriptBridge() noexcept;

} // namespace nova::aot_test
