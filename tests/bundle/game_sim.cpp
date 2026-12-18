#include "game_sim.hpp"

#include <string.h>

namespace nova::bundle_test {
namespace {

Error GameError(ErrorCode code, const char* message, uint32_t position = 0) {
    return Error{code, StringView("GameRules"), StringView(message), position};
}

int32_t AbsInt(int32_t value) noexcept {
    return value < 0 ? -value : value;
}
int32_t ClampInt(int32_t value, int32_t low, int32_t high) noexcept {
    return value < low ? low : value > high ? high : value;
}
void SkipSpace(StringView text, size_t& pos) noexcept {
    while (pos < text.Size() && (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\r' || text[pos] == '\n')) {
        ++pos;
    }
}
bool ParseU32(StringView text, uint32_t& out) noexcept {
    if (text.IsEmpty()) return false;
    uint64_t value = 0;
    for (size_t i = 0; i < text.Size(); ++i) {
        if (text[i] < '0' || text[i] > '9') return false;
        value = value * 10u + static_cast<uint64_t>(text[i] - '0');
        if (value > 0xFFFFFFFFu) return false;
    }
    out = static_cast<uint32_t>(value);
    return true;
}
bool ParseI32(StringView text, int32_t& out) noexcept {
    if (text.IsEmpty()) return false;
    bool negative = false;
    size_t start = 0;
    if (text[0] == '-') {
        negative = true;
        start = 1;
    }
    if (start >= text.Size()) return false;
    uint32_t magnitude = 0;
    if (!ParseU32(text.Substr(start, text.Size() - start), magnitude) || magnitude > 0x7FFFFFFFu) {
        return false;
    }
    out = negative ? -static_cast<int32_t>(magnitude) : static_cast<int32_t>(magnitude);
    return true;
}
bool ParsePos(StringView text, int32_t width, int32_t height, Vec2i& out) noexcept {
    size_t comma = text.Size();
    for (size_t i = 0; i < text.Size(); ++i) {
        if (text[i] == ',') {
            comma = i;
            break;
        }
    }
    if (comma == text.Size()) return false;
    int32_t x = 0;
    int32_t y = 0;
    if (!ParseI32(text.Substr(0, comma), x) || !ParseI32(text.Substr(comma + 1, text.Size() - comma - 1), y)) {
        return false;
    }
    if (x < 0 || y < 0 || x > width || y > height) return false;
    out = Vec2i{x, y};
    return true;
}
bool ParsePosList(StringView text, int32_t width, int32_t height, FixedArray<Vec2i, 8>& out,
                  uint32_t& count) noexcept {
    count = 0;
    size_t start = 0;
    for (size_t i = 0; i <= text.Size(); ++i) {
        if (i == text.Size() || text[i] == ';') {
            if (count >= out.Size()) return false;
            const StringView item = text.Substr(start, i - start);
            if (!ParsePos(item, width, height, out[count])) return false;
            ++count;
            start = i + 1;
        }
    }
    return count != 0;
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
    if (payload.Size() <= 4 || payload.Size() > 512 || memcmp(payload.Data(), "NSC1", 4) != 0) {
        return GameError(ErrorCode::IncompatibleContent, "invalid NSC1 rules payload");
    }
    out = GameRules{};
    if (ruleset == StringView("axis_quota")) {
        out.kind = RulesetKind::AxisQuota;
    } else if (ruleset == StringView("zone_capture")) {
        out.kind = RulesetKind::ZoneCapture;
    } else {
        return GameError(ErrorCode::UnsupportedPlatform, "unknown ruleset");
    }
    uint32_t seen = 0;
    size_t pos = 4;
    while (true) {
        SkipSpace(payload, pos);
        if (pos >= payload.Size()) break;
        const size_t keyStart = pos;
        while (pos < payload.Size() && payload[pos] != '=' && payload[pos] != ' ' && payload[pos] != '\t' &&
               payload[pos] != '\r' && payload[pos] != '\n') {
            ++pos;
        }
        if (pos >= payload.Size() || payload[pos] != '=') {
            return GameError(ErrorCode::InvalidEncoding, "expected key=value in rules", static_cast<uint32_t>(keyStart));
        }
        const StringView key = payload.Substr(keyStart, pos - keyStart);
        ++pos;
        const size_t valueStart = pos;
        while (pos < payload.Size() && payload[pos] != ' ' && payload[pos] != '\t' && payload[pos] != '\r' &&
               payload[pos] != '\n') {
            ++pos;
        }
        const StringView value = payload.Substr(valueStart, pos - valueStart);
        uint32_t number = 0;
        if (key == StringView("ruleset")) {
            if (value != ruleset) {
                return GameError(ErrorCode::IncompatibleContent, "ruleset payload mismatch");
            }
            seen |= 1u << 0;
        } else if (key == StringView("seed")) {
            if (!ParseU32(value, out.seed)) return GameError(ErrorCode::InvalidArgument, "invalid seed");
            seen |= 1u << 1;
        } else if (key == StringView("stream")) {
            if (!ParseU32(value, out.stream)) return GameError(ErrorCode::InvalidArgument, "invalid stream");
            seen |= 1u << 2;
        } else if (key == StringView("width")) {
            if (!ParseU32(value, number) || number < 64 || number > 4096)
                return GameError(ErrorCode::InvalidArgument, "invalid width");
            out.width = static_cast<int32_t>(number);
            seen |= 1u << 3;
        } else if (key == StringView("height")) {
            if (!ParseU32(value, number) || number < 64 || number > 4096)
                return GameError(ErrorCode::InvalidArgument, "invalid height");
            out.height = static_cast<int32_t>(number);
            seen |= 1u << 4;
        } else if (key == StringView("speed")) {
            if (!ParseU32(value, number) || number < 1 || number > 128)
                return GameError(ErrorCode::InvalidArgument, "invalid speed");
            out.speed = static_cast<int32_t>(number);
            seen |= 1u << 5;
        } else if (key == StringView("player")) {
            if (out.width <= 0 || out.height <= 0 || !ParsePos(value, out.width, out.height, out.player))
                return GameError(ErrorCode::InvalidArgument, "invalid player");
            seen |= 1u << 6;
        } else if (key == StringView("moveLimit")) {
            if (!ParseU32(value, number) || number == 0 || number > 10000)
                return GameError(ErrorCode::InvalidArgument, "invalid moveLimit");
            out.moveLimit = number;
            seen |= 1u << 7;
        } else if (key == StringView("zones")) {
            if (out.width <= 0 || out.height <= 0 ||
                !ParsePosList(value, out.width, out.height, out.zones, out.zoneCount))
                return GameError(ErrorCode::InvalidArgument, "invalid zones");
            seen |= 1u << 8;
        } else if (key == StringView("targetScore")) {
            if (!ParseU32(value, number) || number == 0 || number > 100000)
                return GameError(ErrorCode::InvalidArgument, "invalid targetScore");
            out.targetScore = number;
            seen |= 1u << 9;
        } else if (key == StringView("targetZones")) {
            if (!ParseU32(value, number) || number == 0 || number > 8)
                return GameError(ErrorCode::InvalidArgument, "invalid targetZones");
            out.targetZones = number;
            seen |= 1u << 10;
        } else if (key == StringView("timeLimitTicks")) {
            if (!ParseU32(value, number) || number == 0 || number > 100000)
                return GameError(ErrorCode::InvalidArgument, "invalid timeLimitTicks");
            out.timeLimitTicks = number;
            seen |= 1u << 11;
        } else if (key == StringView("zoneScore")) {
            if (!ParseU32(value, number) || number == 0 || number > 10000)
                return GameError(ErrorCode::InvalidArgument, "invalid zoneScore");
            out.zoneScore = number;
            seen |= 1u << 12;
        } else {
            return GameError(ErrorCode::InvalidArgument, "unknown rules key", static_cast<uint32_t>(keyStart));
        }
    }
    // Both inputs use the same envelope. Mixing their rule fields is an error.
    constexpr uint32_t common = 0x7Fu | (1u << 9);
    constexpr uint32_t axis = common | (1u << 7);
    constexpr uint32_t capture = common | (1u << 8) | (1u << 10) | (1u << 11) | (1u << 12);
    if (seen != (out.kind == RulesetKind::AxisQuota ? axis : capture)) {
        return GameError(ErrorCode::MissingDependency, "ruleset fields do not match");
    }
    if (out.player.x < 6 || out.player.x > out.width - 6 || out.player.y < 6 || out.player.y > out.height - 6) {
        return GameError(ErrorCode::InvalidArgument, "player outside arena bounds");
    }
    if (out.kind == RulesetKind::AxisQuota) {
        const auto maxSteps = static_cast<uint32_t>((out.width - 6 - out.player.x) / out.speed);
        if (out.targetScore > out.moveLimit || out.targetScore > maxSteps) {
            return GameError(ErrorCode::InvalidArgument, "unreachable axis quota");
        }
    } else if (out.targetZones > out.zoneCount) {
        return GameError(ErrorCode::InvalidArgument, "targetZones exceeds zone count");
    }
    return Result<void>::Success();
}

void EncodeRenderPacket(const GameRules& rules, const GameState& state, uint8_t (&out)[32]) noexcept {
    memset(out, 0, 32);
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

Result<void> GameSession::Initialize() noexcept {
    if (!m_allocator.IsValid() || m_worldKey == 0) {
        return GameError(ErrorCode::InvalidState, "invalid session initialization");
    }
    m_world = MakeUnique<SceneWorld>(m_allocator, m_worldKey, m_allocator);
    if (!m_world) {
        return GameError(ErrorCode::OutOfMemory, "scene world allocation");
    }
    auto initialized = m_world->Initialize();
    if (!initialized) {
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
        return loaded;
    }
    auto routed = m_router.Initialize(m_allocator, input::InputScope{1, m_worldKey, 0}, map);
    if (!routed) {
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
        return GameError(ErrorCode::InvalidState, "screen adapter setup");
    }
    auto connected = m_router.Connect(input::DeviceKind::Keyboard, m_hostUs);
    if (!connected) {
        return connected.GetError();
    }
    m_keys = connected.Value();
    m_timeline = MakeUnique<Timeline>(m_allocator, m_allocator);
    if (!m_timeline) {
        return GameError(ErrorCode::OutOfMemory, "timeline allocation");
    }
    ReplayHeader header{};
    header.hz = 60;
    header.seed = m_rules.seed;
    header.stream = m_rules.stream;
    auto configured = m_timeline->Configure(header, InputLog(header), false);
    if (!configured) {
        return configured;
    }
    m_timeline->SetVelocity(0);
    auto spawned = m_world->Spawn(EntityUUID{1, 1}, {},
                                  Transform2D::Translation({float(m_rules.player.x), float(m_rules.player.y)}));
    if (!spawned) {
        return spawned.GetError();
    }
    m_player = spawned.Value();
    auto refreshed = m_world->Refresh();
    if (!refreshed) {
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
    auto& self = *static_cast<GameSession*>(context);
    if (stage == SceneStage::FixedUpdate && self.m_failure.IsOk()) {
        self.FixedUpdate();
    }
}

void GameSession::UpdatePlayerTransform() noexcept {
    if (m_world && m_player.raw != 0) {
        (void)m_world->SetLocal(m_player, Transform2D::Translation({float(m_state.x), float(m_state.y)}));
    }
}

void GameSession::FixedUpdate() noexcept {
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
        ++m_state.moves;
    }
    m_state.x = ClampInt(m_state.x + dx, 6, m_rules.width - 6);
    m_state.y = ClampInt(m_state.y + dy, 6, m_rules.height - 6);
    UpdatePlayerTransform();
    if (m_rules.kind == RulesetKind::AxisQuota) {
        const int32_t steps = (m_state.x - m_rules.player.x) / m_rules.speed;
        m_state.score = steps > 0 ? static_cast<uint32_t>(steps) : 0u;
        if (m_state.score >= m_rules.targetScore) {
            m_state.outcome = Outcome::Won;
            m_state.reason = EndReason::QuotaReached;
        } else if (m_state.moves >= m_rules.moveLimit) {
            m_state.outcome = Outcome::Lost;
            m_state.reason = EndReason::MoveLimit;
        }
    } else {
        for (uint32_t i = 0; i < m_rules.zoneCount; ++i) {
            if ((m_state.zonesMask & (1u << i)) != 0) continue;
            const Vec2i z = m_rules.zones[i];
            if (AbsInt(m_state.x - z.x) <= 14 && AbsInt(m_state.y - z.y) <= 14) {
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
    if (!m_world || m_keys.index == UINT32_MAX) {
        return GameError(ErrorCode::InvalidState, "session not initialized");
    }
    input::HostEvent event{};
    event.device = m_keys;
    event.kind = down ? input::EventKind::Down : input::EventKind::Up;
    event.code = code;
    ++m_hostUs;
    return m_router.Collect(event, m_hostUs);
}

Result<void> GameSession::Step(uint32_t ticks) noexcept {
    if (!m_world || !m_timeline || m_running) {
        return GameError(ErrorCode::InvalidState, "session step state");
    }
    if (!m_failure.IsOk()) {
        return m_failure;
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
    uint8_t buffer[80]{};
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
                ++run;
                ++j;
            }
            auto step = session.Step(run);
            if (!step) return step;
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
