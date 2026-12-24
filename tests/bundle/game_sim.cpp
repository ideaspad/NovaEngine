#include "game_sim.hpp"

#include <string.h>

namespace nova::bundle_test {
namespace {

Error GameError(ErrorCode code, const char* message, uint32_t position = 0) {
    return Error{code, StringView("GameRules"), StringView(message), position};
}

uint32_t AbsDiffI32(int32_t a, int32_t b) noexcept {
    const int64_t diff = static_cast<int64_t>(a) - static_cast<int64_t>(b);
    return static_cast<uint32_t>(diff < 0 ? -diff : diff);
}
int32_t ClampI64ToI32(int64_t value, int32_t low, int32_t high) noexcept {
    if (value < static_cast<int64_t>(low)) {
        return low;
    }
    if (value > static_cast<int64_t>(high)) {
        return high;
    }
    return static_cast<int32_t>(value);
}
bool IsSpace(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}
void SkipSpace(StringView text, size_t& pos) noexcept {
    while (pos < text.Size() && IsSpace(text[pos])) {
        ++pos;
    }
}
bool ParseU32(StringView text, uint32_t& out) noexcept {
    if (text.Data() == nullptr || text.IsEmpty()) return false;
    if (text.Size() > 1u && text[0] == '0') return false;
    uint32_t value = 0;
    for (size_t i = 0; i < text.Size(); ++i) {
        if (text[i] < '0' || text[i] > '9') return false;
        const uint32_t digit = static_cast<uint32_t>(text[i] - '0');
        if (value > (0xFFFFFFFFu - digit) / 10u) return false;
        value = value * 10u + digit;
    }
    out = value;
    return true;
}
bool ParsePosRaw(StringView text, Vec2i& out) noexcept {
    if (text.Data() == nullptr || text.IsEmpty()) return false;
    size_t comma = text.Size();
    for (size_t i = 0; i < text.Size(); ++i) {
        if (text[i] == ',') {
            comma = i;
            break;
        }
    }
    if (comma == 0u || comma + 1u >= text.Size()) return false;
    uint32_t ux = 0;
    uint32_t uy = 0;
    if (!ParseU32(text.Substr(0, comma), ux) || !ParseU32(text.Substr(comma + 1, text.Size() - comma - 1), uy)) {
        return false;
    }
    if (ux > 0x7FFFFFFFu || uy > 0x7FFFFFFFu) return false;
    out = Vec2i{static_cast<int32_t>(ux), static_cast<int32_t>(uy)};
    return true;
}
bool ParsePosListRaw(StringView text, FixedArray<Vec2i, kMaxZones>& out, uint32_t& count) noexcept {
    if (text.Data() == nullptr || text.IsEmpty()) return false;
    count = 0;
    size_t start = 0;
    for (size_t i = 0; i <= text.Size(); ++i) {
        if (i == text.Size() || text[i] == ';') {
            if (count >= out.Size()) return false;
            const StringView item = text.Substr(start, i - start);
            if (!ParsePosRaw(item, out[count])) return false;
            ++count;
            start = i + 1;
        }
    }
    return count != 0;
}
Result<void> ValidateRules(const GameRules& rules) noexcept {
    if (rules.kind != RulesetKind::AxisQuota && rules.kind != RulesetKind::ZoneCapture) {
        return GameError(ErrorCode::UnsupportedPlatform, "unknown ruleset kind");
    }
    if (rules.width < 64 || rules.width > 4096 || rules.height < 64 || rules.height > 4096) {
        return GameError(ErrorCode::InvalidArgument, "arena dimensions out of bounds");
    }
    if (rules.speed < 1 || rules.speed > 128) {
        return GameError(ErrorCode::InvalidArgument, "speed out of bounds");
    }
    if (rules.player.x < 6 || rules.player.x > rules.width - 6 || rules.player.y < 6 ||
        rules.player.y > rules.height - 6) {
        return GameError(ErrorCode::InvalidArgument, "player outside arena bounds");
    }
    if (rules.targetScore == 0u || rules.targetScore > 100000u) {
        return GameError(ErrorCode::InvalidArgument, "targetScore out of bounds");
    }
    if (rules.kind == RulesetKind::AxisQuota) {
        if (rules.moveLimit == 0u || rules.moveLimit > 10000u) {
            return GameError(ErrorCode::InvalidArgument, "moveLimit out of bounds");
        }
        const auto maxSteps = static_cast<uint32_t>((rules.width - 6 - rules.player.x) / rules.speed);
        if (rules.targetScore > rules.moveLimit || rules.targetScore > maxSteps) {
            return GameError(ErrorCode::InvalidArgument, "unreachable axis quota");
        }
    } else {
        if (rules.zoneCount == 0u || rules.zoneCount > kMaxZones) {
            return GameError(ErrorCode::InvalidArgument, "zoneCount out of bounds");
        }
        for (uint32_t i = 0; i < rules.zoneCount; ++i) {
            const Vec2i z = rules.zones[i];
            if (z.x < 0 || z.y < 0 || z.x > rules.width || z.y > rules.height) {
                return GameError(ErrorCode::InvalidArgument, "zone outside arena bounds", i);
            }
        }
        if (rules.targetZones == 0u || rules.targetZones > rules.zoneCount) {
            return GameError(ErrorCode::InvalidArgument, "targetZones exceeds zone count");
        }
        if (rules.timeLimitTicks == 0u || rules.timeLimitTicks > 100000u) {
            return GameError(ErrorCode::InvalidArgument, "timeLimitTicks out of bounds");
        }
        if (rules.zoneScore == 0u || rules.zoneScore > 10000u) {
            return GameError(ErrorCode::InvalidArgument, "zoneScore out of bounds");
        }
        const uint64_t maxPossibleScore =
            static_cast<uint64_t>(rules.zoneCount) * static_cast<uint64_t>(rules.zoneScore);
        if (maxPossibleScore < static_cast<uint64_t>(rules.targetScore)) {
            return GameError(ErrorCode::InvalidArgument, "unreachable zone targetScore");
        }
    }
    return Result<void>::Success();
}

} // namespace

const char* OutcomeName(Outcome outcome) noexcept {
    switch (outcome) {
        case Outcome::Playing: return "PLAYING";
        case Outcome::Won: return "WON";
        case Outcome::Lost: return "LOST";
    }
    return "UNKNOWN";
}
const char* EndReasonName(EndReason reason) noexcept {
    switch (reason) {
        case EndReason::None: return "NONE";
        case EndReason::QuotaReached: return "QUOTAREACHED";
        case EndReason::MoveLimit: return "MOVELIMIT";
        case EndReason::TargetReached: return "TARGETREACHED";
        case EndReason::TimerExpired: return "TIMEREXPIRED";
    }
    return "UNKNOWN";
}

Result<void> ParseGameRules(AllocatorContext allocator, StringView ruleset, StringView payload,
                            GameRules& out) noexcept {
    (void)allocator;
    if (ruleset.Data() == nullptr || ruleset.IsEmpty() || ruleset.ContainsEmbeddedNul()) {
        return GameError(ErrorCode::InvalidArgument, "invalid ruleset name");
    }
    if (payload.Data() == nullptr || payload.Size() <= 4 || payload.Size() > 512 ||
        payload.ContainsEmbeddedNul() || memcmp(payload.Data(), "NSC1", 4) != 0 || !IsSpace(payload[4])) {
        return GameError(ErrorCode::IncompatibleContent, "invalid NSC1 rules payload");
    }
    GameRules parsed{};
    if (ruleset == StringView("axis_quota")) {
        parsed.kind = RulesetKind::AxisQuota;
    } else if (ruleset == StringView("zone_capture")) {
        parsed.kind = RulesetKind::ZoneCapture;
    } else {
        return GameError(ErrorCode::UnsupportedPlatform, "unknown ruleset");
    }
    uint32_t seen = 0;
    size_t pos = 4;
    auto markSeen = [&](uint32_t bit, size_t keyPos) -> Result<void> {
        if ((seen & bit) != 0u) {
            return GameError(ErrorCode::DuplicateKey, "duplicate rules key", static_cast<uint32_t>(keyPos));
        }
        seen |= bit;
        return Result<void>::Success();
    };
    while (true) {
        SkipSpace(payload, pos);
        if (pos >= payload.Size()) break;
        const size_t keyStart = pos;
        while (pos < payload.Size() && payload[pos] != '=' && !IsSpace(payload[pos])) {
            ++pos;
        }
        if (pos >= payload.Size() || payload[pos] != '=' || pos == keyStart) {
            return GameError(ErrorCode::InvalidEncoding, "expected key=value in rules", static_cast<uint32_t>(keyStart));
        }
        const StringView key = payload.Substr(keyStart, pos - keyStart);
        ++pos;
        const size_t valueStart = pos;
        while (pos < payload.Size() && !IsSpace(payload[pos])) {
            ++pos;
        }
        const StringView value = payload.Substr(valueStart, pos - valueStart);
        uint32_t number = 0;
        if (key == StringView("ruleset")) {
            auto dup = markSeen(1u << 0, keyStart);
            if (!dup) return dup;
            if (value != ruleset) {
                return GameError(ErrorCode::IncompatibleContent, "ruleset payload mismatch");
            }
        } else if (key == StringView("seed")) {
            auto dup = markSeen(1u << 1, keyStart);
            if (!dup) return dup;
            if (!ParseU32(value, parsed.seed)) return GameError(ErrorCode::InvalidArgument, "invalid seed");
        } else if (key == StringView("stream")) {
            auto dup = markSeen(1u << 2, keyStart);
            if (!dup) return dup;
            if (!ParseU32(value, parsed.stream)) return GameError(ErrorCode::InvalidArgument, "invalid stream");
        } else if (key == StringView("width")) {
            auto dup = markSeen(1u << 3, keyStart);
            if (!dup) return dup;
            if (!ParseU32(value, number) || number < 64 || number > 4096)
                return GameError(ErrorCode::InvalidArgument, "invalid width");
            parsed.width = static_cast<int32_t>(number);
        } else if (key == StringView("height")) {
            auto dup = markSeen(1u << 4, keyStart);
            if (!dup) return dup;
            if (!ParseU32(value, number) || number < 64 || number > 4096)
                return GameError(ErrorCode::InvalidArgument, "invalid height");
            parsed.height = static_cast<int32_t>(number);
        } else if (key == StringView("speed")) {
            auto dup = markSeen(1u << 5, keyStart);
            if (!dup) return dup;
            if (!ParseU32(value, number) || number < 1 || number > 128)
                return GameError(ErrorCode::InvalidArgument, "invalid speed");
            parsed.speed = static_cast<int32_t>(number);
        } else if (key == StringView("player")) {
            auto dup = markSeen(1u << 6, keyStart);
            if (!dup) return dup;
            if (!ParsePosRaw(value, parsed.player))
                return GameError(ErrorCode::InvalidArgument, "invalid player");
        } else if (key == StringView("moveLimit")) {
            auto dup = markSeen(1u << 7, keyStart);
            if (!dup) return dup;
            if (!ParseU32(value, number) || number == 0 || number > 10000)
                return GameError(ErrorCode::InvalidArgument, "invalid moveLimit");
            parsed.moveLimit = number;
        } else if (key == StringView("zones")) {
            auto dup = markSeen(1u << 8, keyStart);
            if (!dup) return dup;
            if (!ParsePosListRaw(value, parsed.zones, parsed.zoneCount))
                return GameError(ErrorCode::InvalidArgument, "invalid zones");
        } else if (key == StringView("targetScore")) {
            auto dup = markSeen(1u << 9, keyStart);
            if (!dup) return dup;
            if (!ParseU32(value, number) || number == 0 || number > 100000)
                return GameError(ErrorCode::InvalidArgument, "invalid targetScore");
            parsed.targetScore = number;
        } else if (key == StringView("targetZones")) {
            auto dup = markSeen(1u << 10, keyStart);
            if (!dup) return dup;
            if (!ParseU32(value, number) || number == 0 || number > kMaxZones)
                return GameError(ErrorCode::InvalidArgument, "invalid targetZones");
            parsed.targetZones = number;
        } else if (key == StringView("timeLimitTicks")) {
            auto dup = markSeen(1u << 11, keyStart);
            if (!dup) return dup;
            if (!ParseU32(value, number) || number == 0 || number > 100000)
                return GameError(ErrorCode::InvalidArgument, "invalid timeLimitTicks");
            parsed.timeLimitTicks = number;
        } else if (key == StringView("zoneScore")) {
            auto dup = markSeen(1u << 12, keyStart);
            if (!dup) return dup;
            if (!ParseU32(value, number) || number == 0 || number > 10000)
                return GameError(ErrorCode::InvalidArgument, "invalid zoneScore");
            parsed.zoneScore = number;
        } else {
            return GameError(ErrorCode::InvalidArgument, "unknown rules key", static_cast<uint32_t>(keyStart));
        }
    }
    // Both inputs use the same envelope. Mixing their rule fields is an error.
    constexpr uint32_t common = 0x7Fu | (1u << 9);
    constexpr uint32_t axis = common | (1u << 7);
    constexpr uint32_t capture = common | (1u << 8) | (1u << 10) | (1u << 11) | (1u << 12);
    if (seen != (parsed.kind == RulesetKind::AxisQuota ? axis : capture)) {
        return GameError(ErrorCode::MissingDependency, "ruleset fields do not match");
    }
    auto validated = ValidateRules(parsed);
    if (!validated) {
        return validated;
    }
    out = parsed;
    return Result<void>::Success();
}

void EncodeRenderPacket(const GameRules& rules, const GameState& state, uint8_t (&out)[kRenderPacketBytes]) noexcept {
    memset(out, 0, kRenderPacketBytes);
    memcpy(out, "NBR1", 4);
    out[4] = static_cast<uint8_t>(rules.kind);
    out[5] = static_cast<uint8_t>(state.outcome);
    out[6] = static_cast<uint8_t>(state.reason);
    out[7] = 1;
    const uint64_t tick = state.tick;
    for (unsigned i = 0; i < 8; ++i) {
        out[8 + i] = static_cast<uint8_t>(tick >> (i * 8));
    }
    const uint32_t values[4] = {state.score, static_cast<uint32_t>(state.x), static_cast<uint32_t>(state.y),
                                state.moves};
    for (unsigned v = 0; v < 4; ++v) {
        for (unsigned i = 0; i < 4; ++i) {
            out[16 + v * 4 + i] = static_cast<uint8_t>(values[v] >> (i * 8));
        }
    }
}

GameSession::GameSession(AllocatorContext allocator, const GameRules& rules, WorldKey worldKey) noexcept
    : m_allocator(allocator), m_rules(rules), m_worldKey(worldKey) {}

GameSession::~GameSession() = default;

void GameSession::ResetPartialInit() noexcept {
    m_timeline.Reset();
    m_world.Reset();
    m_router.Shutdown();
    m_player = {};
    m_keys = {};
    m_hostUs = 0;
    m_state = GameState{};
    m_failure = Error{};
    m_running = false;
}

bool GameSession::IsInitialized() const noexcept {
    return static_cast<bool>(m_world) && static_cast<bool>(m_timeline) && m_player.raw != 0 &&
           m_keys.index != UINT32_MAX;
}

Result<void> GameSession::Initialize() noexcept {
    if (!m_allocator.IsValid() || m_worldKey == 0 || m_running || m_world || m_timeline) {
        return GameError(ErrorCode::InvalidState, "invalid session initialization");
    }
    auto rulesValid = ValidateRules(m_rules);
    if (!rulesValid) {
        return rulesValid;
    }
    m_world = MakeUnique<SceneWorld>(m_allocator, m_worldKey, m_allocator);
    if (!m_world) {
        ResetPartialInit();
        return GameError(ErrorCode::OutOfMemory, "scene world allocation");
    }
    auto initialized = m_world->Initialize();
    if (!initialized) {
        ResetPartialInit();
        return initialized;
    }
    input::ActionDef move{};
    move.actionId = 1;
    move.type = input::ActionValueType::Axis2D;
    input::InputBinding wasd{};
    wasd.stableBindingId = 1;
    wasd.actionId = 1;
    wasd.device = input::DeviceKind::Keyboard;
    wasd.primaryCode = 'D';
    wasd.negativeCode = 'A';
    wasd.upCode = 'W';
    wasd.downCode = 'S';
    input::ActionMap map;
    auto loaded = map.Load(m_allocator, Span<const input::ActionDef>(&move, 1),
                           Span<const input::InputBinding>(&wasd, 1));
    if (!loaded) {
        ResetPartialInit();
        return loaded;
    }
    auto routed = m_router.Initialize(m_allocator, input::InputScope{1, m_worldKey, 0}, map);
    if (!routed) {
        ResetPartialInit();
        return routed;
    }
    camera::ScreenAdapter screen;
    camera::ScreenAdapterConfig cfg{};
    cfg.designWidth = static_cast<float>(m_rules.width);
    cfg.designHeight = static_cast<float>(m_rules.height);
    cfg.scaleMode = camera::ScaleMode::Letterbox;
    camera::SurfaceMetrics metrics{};
    metrics.logicalWidth = static_cast<uint32_t>(m_rules.width);
    metrics.logicalHeight = static_cast<uint32_t>(m_rules.height);
    metrics.revision = 1;
    metrics.rawDpr = 1.0f;
    if (!screen.Configure(cfg) || !screen.CommitMetrics(metrics) || !m_router.SetSurface(screen)) {
        ResetPartialInit();
        return GameError(ErrorCode::InvalidState, "screen adapter setup");
    }
    auto connected = m_router.Connect(input::DeviceKind::Keyboard, m_hostUs);
    if (!connected) {
        ResetPartialInit();
        return connected.GetError();
    }
    m_keys = connected.Value();
    m_timeline = MakeUnique<Timeline>(m_allocator, m_allocator);
    if (!m_timeline) {
        ResetPartialInit();
        return GameError(ErrorCode::OutOfMemory, "timeline allocation");
    }
    ReplayHeader header{};
    header.hz = 60;
    header.seed = m_rules.seed;
    header.stream = m_rules.stream;
    auto configured = m_timeline->Configure(header, InputLog(header), false);
    if (!configured) {
        ResetPartialInit();
        return configured;
    }
    m_timeline->SetVelocity(0);
    auto spawned = m_world->Spawn(EntityUUID{1, 1}, {},
                                  Transform2D::Translation({float(m_rules.player.x), float(m_rules.player.y)}));
    if (!spawned) {
        ResetPartialInit();
        return spawned.GetError();
    }
    m_player = spawned.Value();
    auto refreshed = m_world->Refresh();
    if (!refreshed) {
        ResetPartialInit();
        return refreshed.GetError();
    }
    m_timeline->onStage = {&GameSession::OnStage, this};
    m_state = GameState{};
    m_state.x = m_rules.player.x;
    m_state.y = m_rules.player.y;
    m_failure = Error{};
    return Result<void>::Success();
}

void GameSession::OnStage(void* context, SceneStage stage) noexcept {
    if (context == nullptr) {
        return;
    }
    auto& self = *static_cast<GameSession*>(context);
    if (stage == SceneStage::FixedUpdate && self.m_failure.IsOk()) {
        self.FixedUpdate();
    }
}

void GameSession::UpdatePlayerTransform() noexcept {
    if (m_world && m_player.raw != 0) {
        auto updated = m_world->SetLocal(m_player, Transform2D::Translation({float(m_state.x), float(m_state.y)}));
        if (!updated && m_failure.IsOk()) {
            m_failure = updated.GetError();
        }
    }
}

void GameSession::FixedUpdate() noexcept {
    if (m_state.tick == UINT64_MAX) {
        m_failure = GameError(ErrorCode::Overflow, "simulation tick counter overflow");
        return;
    }
    ++m_state.tick;
    auto frame = m_router.Step(m_state.tick);
    if (!frame) {
        m_failure = frame.GetError();
        return;
    }
    if (m_state.outcome != Outcome::Playing) {
        return;
    }
    const input::ActionSnapshot* action = frame.Value()->Find(1);
    const int32_t rawX = action != nullptr ? action->x : 0;
    const int32_t rawY = action != nullptr ? action->y : 0;
    const int32_t dx = rawX > 0 ? m_rules.speed : (rawX < 0 ? -m_rules.speed : 0);
    const int32_t dy = rawY > 0 ? m_rules.speed : (rawY < 0 ? -m_rules.speed : 0);
    if (dx != 0 || dy != 0) {
        if (m_state.moves == UINT32_MAX) {
            m_failure = GameError(ErrorCode::Overflow, "move counter overflow");
            return;
        }
        ++m_state.moves;
    }
    m_state.x = ClampI64ToI32(static_cast<int64_t>(m_state.x) + static_cast<int64_t>(dx), 6, m_rules.width - 6);
    m_state.y = ClampI64ToI32(static_cast<int64_t>(m_state.y) + static_cast<int64_t>(dy), 6, m_rules.height - 6);
    UpdatePlayerTransform();
    if (!m_failure.IsOk()) {
        return;
    }
    if (m_rules.kind == RulesetKind::AxisQuota) {
        const int64_t deltaX = static_cast<int64_t>(m_state.x) - static_cast<int64_t>(m_rules.player.x);
        const int64_t steps = deltaX / static_cast<int64_t>(m_rules.speed);
        m_state.score = steps > 0 ? static_cast<uint32_t>(steps) : 0u;
        if (m_state.score >= m_rules.targetScore) {
            m_state.outcome = Outcome::Won;
            m_state.reason = EndReason::QuotaReached;
        } else if (m_state.moves >= m_rules.moveLimit) {
            m_state.outcome = Outcome::Lost;
            m_state.reason = EndReason::MoveLimit;
        }
    } else {
        const uint32_t zoneLimit =
            m_rules.zoneCount < static_cast<uint32_t>(m_rules.zones.Size())
                ? m_rules.zoneCount
                : static_cast<uint32_t>(m_rules.zones.Size());
        for (uint32_t i = 0; i < zoneLimit; ++i) {
            if ((m_state.zonesMask & (1u << i)) != 0) continue;
            const Vec2i z = m_rules.zones[i];
            if (AbsDiffI32(m_state.x, z.x) <= 14u && AbsDiffI32(m_state.y, z.y) <= 14u) {
                if (m_rules.zoneScore > UINT32_MAX - m_state.score) {
                    m_failure = GameError(ErrorCode::Overflow, "zone score overflow");
                    return;
                }
                m_state.zonesMask |= 1u << i;
                ++m_state.zonesCaptured;
                m_state.score += m_rules.zoneScore;
            }
        }
        if (m_state.score >= m_rules.targetScore && m_state.zonesCaptured >= m_rules.targetZones) {
            m_state.outcome = Outcome::Won;
            m_state.reason = EndReason::TargetReached;
        } else if (m_state.tick >= m_rules.timeLimitTicks) {
            m_state.outcome = Outcome::Lost;
            m_state.reason = EndReason::TimerExpired;
        }
    }
}

Result<void> GameSession::Key(uint32_t code, bool down) noexcept {
    if (!IsInitialized() || m_running) {
        return GameError(ErrorCode::InvalidState, "session not initialized");
    }
    if (m_hostUs == UINT64_MAX) {
        return GameError(ErrorCode::Overflow, "input timestamp overflow");
    }
    input::HostEvent event{};
    event.device = m_keys;
    event.kind = down ? input::EventKind::Down : input::EventKind::Up;
    event.code = code;
    ++m_hostUs;
    return m_router.Collect(event, m_hostUs);
}

Result<void> GameSession::Step(uint32_t ticks) noexcept {
    if (!IsInitialized() || m_running) {
        return GameError(ErrorCode::InvalidState, "session step state");
    }
    if (!m_failure.IsOk()) {
        return m_failure;
    }
    if (static_cast<uint64_t>(ticks) > UINT64_MAX - m_state.tick) {
        return GameError(ErrorCode::Overflow, "simulation tick step overflow");
    }
    m_running = true;
    for (uint32_t i = 0; i < ticks; ++i) {
        auto stepped = m_timeline->StepFixedTicks(*m_world, 1);
        if (!stepped) {
            m_failure = stepped.GetError();
            break;
        }
        if (!m_failure.IsOk()) {
            break;
        }
    }
    m_running = false;
    if (!m_failure.IsOk()) {
        return m_failure;
    }
    return Result<void>::Success();
}

uint64_t GameSession::Fingerprint() const noexcept {
    constexpr size_t kFingerprintBytes = 35u;
    uint8_t buffer[80]{};
    static_assert(kFingerprintBytes <= sizeof(buffer), "fingerprint buffer too small");
    size_t offset = 0;
    auto put = [&](uint64_t value, size_t bytes) noexcept {
        for (size_t i = 0; i < bytes; ++i) {
            buffer[offset++] = static_cast<uint8_t>(value >> (i * 8));
        }
    };
    put(static_cast<uint64_t>(m_rules.kind), 1);
    put(m_state.tick, 8);
    put(static_cast<uint32_t>(m_state.x), 4);
    put(static_cast<uint32_t>(m_state.y), 4);
    put(m_state.score, 4);
    put(m_state.zonesMask, 4);
    put(m_state.zonesCaptured, 4);
    put(m_state.moves, 4);
    put(static_cast<uint64_t>(m_state.outcome), 1);
    put(static_cast<uint64_t>(m_state.reason), 1);
    return Fnv1a64(buffer, offset);
}

Result<void> RunScript(GameSession& session, StringView script) noexcept {
    if ((script.Size() != 0u && script.Data() == nullptr) || script.ContainsEmbeddedNul()) {
        return GameError(ErrorCode::InvalidArgument, "invalid script buffer");
    }
    for (size_t i = 0; i < script.Size();) {
        const char c = script[i];
        if (c == ' ') {
            ++i;
            continue;
        }
        uint32_t code = 0;
        switch (c) {
            case 'R': code = 'D'; break;
            case 'L': code = 'A'; break;
            case 'U': code = 'W'; break;
            case 'D': code = 'S'; break;
            case '.': break;
            default:
                return GameError(ErrorCode::InvalidArgument, "invalid script character");
        }
        if (code != 0) {
            auto down = session.Key(code, true);
            if (!down) return down;
            uint32_t run = 0;
            size_t j = i;
            while (j < script.Size() && script[j] == c) {
                if (run == UINT32_MAX) {
                    (void)session.Key(code, false);
                    return GameError(ErrorCode::Overflow, "script run length overflow");
                }
                ++run;
                ++j;
            }
            auto step = session.Step(run);
            if (!step) {
                (void)session.Key(code, false);
                return step;
            }
            auto up = session.Key(code, false);
            if (!up) return up;
            i = j;
        } else {
            auto step = session.Step(1);
            if (!step) return step;
            ++i;
        }
    }
    return Result<void>::Success();
}

} // namespace nova::bundle_test
