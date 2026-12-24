#pragma once

// Two independent deterministic gameplay rulesets loaded from bundles:
// A = Axis quota (net horizontal progress within a movement budget)
// B = ZoneCapture/GemRush (capture zones to target score, timer expiry loss)
// C++20, zero STL.

#include <foundation.hpp>

#include "input.hpp"
#include "tick/timeline.hpp"
#include "world/world.hpp"

namespace nova::bundle_test {

enum class RulesetKind : uint8_t { AxisQuota = 0, ZoneCapture = 1 };
enum class Outcome : uint8_t { Playing = 0, Won, Lost };
enum class EndReason : uint8_t { None = 0, QuotaReached, MoveLimit, TargetReached, TimerExpired };

inline constexpr size_t kRenderPacketBytes = 32u;
inline constexpr uint32_t kMaxZones = 8u;

static_assert(sizeof(RulesetKind) == 1u && sizeof(Outcome) == 1u && sizeof(EndReason) == 1u,
              "game_sim ABI enums must remain 1 byte");

struct Vec2i {
    int32_t x = 0;
    int32_t y = 0;
};
static_assert(sizeof(Vec2i) == 8u, "Vec2i must be tightly packed 8-byte layout");

struct GameRules {
    RulesetKind kind = RulesetKind::AxisQuota;
    uint32_t seed = 42;
    uint32_t stream = 54;
    int32_t width = 160;
    int32_t height = 96;
    int32_t speed = 8;
    Vec2i player{20, 48};
    FixedArray<Vec2i, kMaxZones> zones{};
    uint32_t zoneCount = 0;
    uint32_t moveLimit = 0;
    uint32_t timeLimitTicks = 40;
    uint32_t targetScore = 30;
    uint32_t targetZones = 3;
    uint32_t zoneScore = 10;
};

struct GameState {
    uint64_t tick = 0;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t score = 0;
    uint32_t zonesMask = 0;
    uint32_t zonesCaptured = 0;
    uint32_t moves = 0;
    Outcome outcome = Outcome::Playing;
    EndReason reason = EndReason::None;
};

[[nodiscard]] const char* OutcomeName(Outcome outcome) noexcept;
[[nodiscard]] const char* EndReasonName(EndReason reason) noexcept;

// Parses the NSC1 rules asset payload; ruleset must be "axis_quota" or "zone_capture".
[[nodiscard]] Result<void> ParseGameRules(AllocatorContext allocator, StringView ruleset, StringView payload,
                                          GameRules& out) noexcept;
// Explicit 32-byte deterministic render packet for both backends.
void EncodeRenderPacket(const GameRules& rules, const GameState& state, uint8_t (&out)[kRenderPacketBytes]) noexcept;

class GameSession {
public:
    GameSession(AllocatorContext allocator, const GameRules& rules, WorldKey worldKey) noexcept;
    ~GameSession();
    GameSession(const GameSession&) = delete;
    GameSession& operator=(const GameSession&) = delete;
    GameSession(GameSession&&) = delete;
    GameSession& operator=(GameSession&&) = delete;

    [[nodiscard]] Result<void> Initialize() noexcept;
    [[nodiscard]] Result<void> Key(uint32_t code, bool down) noexcept;
    [[nodiscard]] Result<void> Step(uint32_t ticks) noexcept;

    [[nodiscard]] const GameState& State() const noexcept { return m_state; }
    [[nodiscard]] const GameRules& Rules() const noexcept { return m_rules; }
    [[nodiscard]] const SceneWorld* World() const noexcept { return m_world.Get(); }
    [[nodiscard]] uint64_t Fingerprint() const noexcept;
    [[nodiscard]] bool HasPlayer() const noexcept { return m_player.raw != 0; }

private:
    static void OnStage(void* context, SceneStage stage) noexcept;
    void ResetPartialInit() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept;
    void FixedUpdate() noexcept;
    void UpdatePlayerTransform() noexcept;

    AllocatorContext m_allocator;
    GameRules m_rules{};
    GameState m_state{};
    WorldKey m_worldKey = 0;
    Unique<SceneWorld> m_world;
    Unique<Timeline> m_timeline;
    EntityHandle m_player{};
    input::InputRouter m_router;
    input::DeviceId m_keys{};
    uint64_t m_hostUs = 0;
    Error m_failure{};
    bool m_running = false;
};

// Shared scripted tick application used by the cross-target scenario:
// each char in script is a movement direction for one fixed tick ('R','L','U','D')
// or '.' for a wait tick; spaces are ignored.
[[nodiscard]] Result<void> RunScript(GameSession& session, StringView script) noexcept;

} // namespace nova::bundle_test
