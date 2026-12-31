#include <nova/effects.h>

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {
constexpr NovaFxEmitter kStars{9007199254740992ULL, 0xc300000000000012ULL, 7, 12, 500, 48, 42};
constexpr uint64_t kReward = 9007199254740995ULL;
constexpr uint32_t kStepUs = 125000;
constexpr uint32_t kSteps = 10;

struct Instance {
    NovaFx* handle = nullptr;
    Instance() = default;
    Instance(const Instance&) = delete;
    Instance& operator=(const Instance&) = delete;
    ~Instance() {
        if (handle) {
            NovaFxDestroy(handle);
        }
    }
};

struct Snapshot {
    NovaFxState states[3]{};
    NovaFxParticle rows[kStars.count]{};
};

struct Record {
    NovaFxReport ui[kSteps]{};
    NovaFxReport world[kSteps]{};
    NovaFxState burst{};
    NovaFxState partial{};
    NovaFxState held{};
    uint64_t hashes[2]{};
    uint64_t order[3]{};
    uint32_t reads = 0;
    uint32_t draws = 0;
};

bool Read(const Instance& player, const NovaFxReport& report, Snapshot& frame, Record& record,
          uint32_t count = 1) noexcept {
    if (report.live > kStars.count || count > 3 ||
        NovaFxRead(player.handle, report.generation, report.tick, frame.states, count,
                   report.live ? frame.rows : nullptr, report.live) != NOVA_FX_OK) {
        return false;
    }
    ++record.reads;
    return true;
}

bool Same(const Snapshot& a, const Snapshot& b) noexcept {
    const NovaFxState& left = a.states[0];
    const NovaFxState& right = b.states[0];
    if (left.localId != right.localId || left.requested != right.requested || left.accepted != right.accepted ||
        left.dropped != right.dropped || left.live != right.live) {
        return false;
    }
    for (uint32_t i = 0; i < left.live; ++i) {
        const NovaFxParticle& first = a.rows[i];
        const NovaFxParticle& second = b.rows[i];
        if (first.localId != second.localId || first.x != second.x || first.y != second.y ||
            first.width != second.width || first.height != second.height || first.age != second.age ||
            first.rgba != second.rgba) {
            return false;
        }
    }
    return true;
}

// Two CPU targets owned by this external application. A camera sees a copied,
// read-only snapshot and has no access to the simulation clock.
constexpr int kSide = 128;
constexpr int kDx = 16;
constexpr int kDy = 8;

struct Target {
    uint32_t pixels[kSide][kSide]{};

    uint64_t Hash() const noexcept {
        uint64_t hash = 14695981039346656037ULL;
        for (const auto& row : pixels) {
            for (uint32_t color : row) {
                hash = (hash ^ color) * 1099511628211ULL;
            }
        }
        return hash;
    }
};

int Edge(double value) noexcept {
    if (value <= 0) {
        return 0;
    }
    if (value >= kSide) {
        return kSide;
    }
    return static_cast<int>(ceil(value - .5));
}

uint32_t Over(uint32_t source, uint32_t destination) noexcept {
    const uint32_t alpha = source & 255u;
    uint32_t result = alpha + ((destination & 255u) * (255u - alpha) + 127u) / 255u;
    for (uint32_t shift = 8; shift <= 24; shift += 8) {
        const uint32_t src = (source >> shift) & 255u;
        const uint32_t dst = (destination >> shift) & 255u;
        result |= ((src * alpha + dst * (255u - alpha) + 127u) / 255u) << shift;
    }
    return result;
}

// Premultiplied RGBA8 target, straight source modulation, no texture sampling.
void Draw(const Snapshot& frame, int dx, int dy, Target& target, Record& record) noexcept {
    ++record.draws;
    memset(target.pixels, 0, sizeof(target.pixels));
    for (uint32_t i = 0; i < frame.states[0].live; ++i) {
        const NovaFxParticle& row = frame.rows[i];
        const double x = row.x - 240.0 + 56 + dx;
        const double y = row.y - 286.0 + 60 + dy;
        const int left = Edge(x - row.width * .5);
        const int right = Edge(x + row.width * .5);
        const int top = Edge(y - row.height * .5);
        const int bottom = Edge(y + row.height * .5);
        for (int py = top; py < bottom; ++py) {
            for (int px = left; px < right; ++px) {
                uint32_t& color = target.pixels[py][px];
                color = Over(row.rgba, color);
            }
        }
    }
}

bool Views(const Instance& player, const NovaFxReport& report, const Snapshot& frame, Record& record) noexcept {
    Target first{};
    Target second{};
    Draw(frame, 0, 0, first, record);
    Draw(frame, kDx, kDy, second, record);
    bool painted = false;
    for (int y = 0; y < kSide; ++y) {
        for (int x = 0; x < kSide; ++x) {
            const uint32_t shifted = y >= kDy && x >= kDx ? first.pixels[y - kDy][x - kDx] : 0u;
            if (second.pixels[y][x] != shifted) {
                return false;
            }
            painted |= shifted != 0;
        }
    }
    if (painted != (report.live != 0)) {
        return false;
    }

    // Read the same tick again and redraw in the opposite camera order.
    Snapshot copy{};
    if (!Read(player, report, copy, record) || !Same(frame, copy)) {
        return false;
    }
    Target redraw{};
    Draw(copy, kDx, kDy, redraw, record);
    if (memcmp(redraw.pixels, second.pixels, sizeof(redraw.pixels))) {
        return false;
    }
    Draw(copy, 0, 0, redraw, record);
    if (memcmp(redraw.pixels, first.pixels, sizeof(redraw.pixels))) {
        return false;
    }
    if (report.tick == 4) {
        record.hashes[0] = first.Hash();
        record.hashes[1] = second.Hash();
        if (record.hashes[0] == record.hashes[1]) {
            return false;
        }
    }
    if (report.tick == 5 || report.tick == 6) {
        if (record.hashes[0] != first.Hash() || record.hashes[1] != second.Hash()) {
            return false;
        }
    }
    // Overwriting client storage must not affect the service or the first reader.
    copy.states[0].live = UINT32_MAX;
    copy.rows[0].rgba = 0;
    return Read(player, report, copy, record) && Same(frame, copy);
}

// The first two decisions (disabled, failed) issue no reward. The game
// delivers one successful receipt twice before pausing only the UI clock.
bool Step(const Instance& player, uint64_t generation, uint32_t tick, uint32_t elapsedSteps, bool pause,
          NovaFxReport& report, Snapshot& frame, Record& record) noexcept {
    const bool reward = tick == 3 || tick == 4;
    const NovaFxInput input{generation, tick, reward ? kReward : 0, pause ? 0u : kStepUs, pause ? 1u : 0u, 240, 286};
    const uint32_t live = elapsedSteps >= 3 && elapsedSteps < 7 ? kStars.count : 0;
    const uint32_t births = tick == 3 ? kStars.count : 0;
    if (NovaFxStep(player.handle, &input, &report) != NOVA_FX_OK || report.generation != generation ||
        report.tick != tick || report.clockUs != elapsedSteps * kStepUs || report.live != live ||
        report.duplicate != (tick == 4 ? 1u : 0u) || !Read(player, report, frame, record)) {
        return false;
    }
    const NovaFxState& state = frame.states[0];
    if (state.localId != kStars.localId || state.requested != births || state.accepted != births || state.dropped ||
        state.live != live) {
        return false;
    }
    for (uint32_t i = 0; i < live; ++i) {
        const NovaFxParticle& p = frame.rows[i];
        const uint32_t age = elapsedSteps - 3;
        const float size = static_cast<float>(8 - 2 * age);
        constexpr uint32_t kAlpha[]{255, 191, 128, 64};
        const double radius = hypot(p.x - 240.0, p.y - 286.0);
        // At pi/2 the degree-7/8 sin and cos truncation bounds are 0.000161
        // and 0.000026. Allow the combined radial error and three float steps.
        const double distance = 12.5 * age;
        const double tolerance = age ? distance * .00017 + .0001 : 0.0;
        if (p.localId != kStars.localId || p.age != static_cast<float>(age) * .125f || p.width != size ||
            p.height != size || p.rgba != (0xffffff00u | kAlpha[age]) || !(fabs(radius - distance) <= tolerance)) {
            fprintf(stderr, "particle %u at tick %u: radius=%.9g age=%g size=%gx%g rgba=%08x\n", i, tick, radius, p.age,
                    p.width, p.height, p.rgba);
            return false;
        }
    }
    return true;
}

bool Timeline(Record& record) noexcept {
    Instance world;
    Instance ui;
    Instance different;
    NovaFxEmitter alternate = kStars;
    ++alternate.seed;
    if (NovaFxCreate(NOVA_FX_ABI, 1, &kStars, 1, nullptr, 0, &world.handle) != NOVA_FX_OK ||
        NovaFxCreate(NOVA_FX_ABI, 2, &kStars, 1, nullptr, 0, &ui.handle) != NOVA_FX_OK ||
        NovaFxCreate(NOVA_FX_ABI, 3, &alternate, 1, nullptr, 0, &different.handle) != NOVA_FX_OK) {
        return false;
    }
    // Compare at equal local times, even while the two clocks are apart.
    Snapshot history[kSteps]{};
    uint32_t uiSteps = 0;
    for (uint32_t i = 0; i < kSteps; ++i) {
        const uint32_t tick = i + 1;
        const bool pause = tick == 5 || tick == 6;
        if (!pause) {
            ++uiSteps;
        }
        Snapshot current{};
        if (!Step(world, 1, tick, tick, false, record.world[i], history[i], record) ||
            !Step(ui, 2, tick, uiSteps, pause, record.ui[i], current, record) || !Same(current, history[uiSteps - 1]) ||
            !Views(ui, record.ui[i], current, record)) {
            fprintf(stderr, "clock or view mismatch at tick %u\n", tick);
            return false;
        }
        if (tick == 3) {
            record.burst = current.states[0];
        }
        if (tick <= 4) {
            Snapshot changed{};
            NovaFxReport report{};
            if (!Step(different, 3, tick, tick, false, report, changed, record) ||
                Same(changed, history[i]) != (tick < 4)) {
                fprintf(stderr, "seed control at tick %u\n", tick);
                return false;
            }
        }
    }
    return true;
}

bool Dependencies(Record& record) noexcept {
    // A shared prerequisite must be evaluated once. Distinct lifetimes also
    // move the boundaries between contiguous ranges as particles expire.
    NovaFxEmitter plan[]{{31, 0, 0, 3, 500, 4, 1}, {41, 0, 0, 4, 250, 4, 2}, {51, 0, 0, 1, 125, 4, 3}};
    NovaFxDependency edges[]{{31, 41}, {31, 51}, {41, 51}};
    Instance player;
    if (NovaFxCreate(NOVA_FX_ABI, 4, plan, 3, edges, 3, &player.handle) != NOVA_FX_OK) {
        return false;
    }
    plan[0] = {};
    edges[0] = {};
    constexpr uint64_t kOrder[]{51, 41, 31};
    constexpr uint32_t kCounts[]{1, 4, 3};
    constexpr uint32_t kLifetimes[]{1, 2, 4};
    for (uint32_t tick = 1; tick <= 5; ++tick) {
        const NovaFxInput input{4, tick, tick == 1 ? kReward : 0, kStepUs, 0, 240, 286};
        NovaFxReport report{};
        Snapshot frame{};
        if (NovaFxStep(player.handle, &input, &report) != NOVA_FX_OK || report.generation != 4 || report.tick != tick ||
            report.clockUs != tick * kStepUs || report.duplicate || !Read(player, report, frame, record, 3)) {
            return false;
        }
        uint32_t offset = 0;
        for (uint32_t i = 0; i < 3; ++i) {
            const NovaFxState& state = frame.states[i];
            const uint32_t births = tick == 1 ? kCounts[i] : 0;
            const uint32_t live = tick <= kLifetimes[i] ? kCounts[i] : 0;
            if (state.localId != kOrder[i] || state.requested != births || state.accepted != births || state.dropped ||
                state.live != live || offset + live > report.live) {
                return false;
            }
            record.order[i] = state.localId;
            for (uint32_t j = 0; j < live; ++j) {
                const NovaFxParticle& particle = frame.rows[offset++];
                if (particle.localId != state.localId || particle.age != static_cast<float>(tick - 1) * .125f) {
                    return false;
                }
            }
        }
        if (offset != report.live) {
            return false;
        }
    }
    return true;
}

bool PauseAfterBurst(Record& record) noexcept {
    // This pause follows a nonempty receipt directly. The previous step's
    // counts must disappear without aging survivors or forgetting the event.
    NovaFxEmitter limited = kStars;
    limited.capacity = 4;
    Instance player;
    if (NovaFxCreate(NOVA_FX_ABI, 5, &limited, 1, nullptr, 0, &player.handle) != NOVA_FX_OK) {
        return false;
    }
    constexpr NovaFxInput kSequence[]{{5, 1, kReward, kStepUs, 0, 240, 286},
                                      {5, 2, 0, 0, 1, 240, 286},
                                      {5, 3, kReward, kStepUs, 0, 240, 286},
                                      {5, 4, 0, 3 * kStepUs, 0, 240, 286}};
    Snapshot birth{};
    uint64_t clockUs = 0;
    for (const NovaFxInput& input : kSequence) {
        clockUs += input.deltaUs;
        NovaFxReport report{};
        Snapshot frame{};
        if (NovaFxStep(player.handle, &input, &report) != NOVA_FX_OK || report.generation != 5 ||
            report.tick != input.tick || report.clockUs != clockUs || report.live != (input.tick == 4 ? 0u : 4u) ||
            report.duplicate != (input.tick == 3 ? 1u : 0u) || !Read(player, report, frame, record)) {
            return false;
        }
        const NovaFxState& state = frame.states[0];
        if (state.localId != kStars.localId || state.live != report.live) {
            return false;
        }
        if (input.tick == 1) {
            record.partial = state;
            birth = frame;
            birth.states[0] = {kStars.localId, 0, 0, 0, 4};
            if (state.requested != 12 || state.accepted != 4 || state.dropped != 8) {
                return false;
            }
        } else if (state.requested || state.accepted || state.dropped) {
            return false;
        }
        if (input.paused) {
            record.held = state;
            if (!Same(frame, birth)) {
                return false;
            }
        }
    }
    return true;
}

void Trace(const NovaFxReport (&reports)[kSteps], bool clock) noexcept {
    for (uint32_t i = 0; i < kSteps; ++i) {
        printf("%s%" PRIu64, i ? "," : "", clock ? reports[i].clockUs : reports[i].live);
    }
}

bool Report(const Record& record) noexcept {
    printf("{\"cases\":3,\"views\":2,\"reads\":%u,\"draws\":%u,"
           "\"requested\":%u,\"accepted\":%u,\"dropped\":%u,\"duplicate\":%u,"
           "\"paused\":%u,\"resumed\":%u,\"expired\":%u,\"sameSeed\":true,\"changedSeed\":true,"
           "\"dependencies\":[%" PRIu64 ",%" PRIu64 ",%" PRIu64 "],"
           "\"viewHashes\":[\"%016" PRIx64 "\",\"%016" PRIx64 "\"],\"live\":[",
           record.reads, record.draws, record.burst.requested, record.burst.accepted, record.burst.dropped,
           record.ui[3].duplicate, record.ui[5].live, record.ui[6].live, record.ui[8].live, record.order[0],
           record.order[1], record.order[2], record.hashes[0], record.hashes[1]);
    Trace(record.ui, false);
    printf("],\"clockUs\":[");
    Trace(record.ui, true);
    printf("],\"worldLive\":[");
    Trace(record.world, false);
    printf("],\"worldClockUs\":[");
    Trace(record.world, true);
    printf("],\"partial\":[%u,%u,%u,%u],\"held\":[%u,%u,%u,%u]}\n", record.partial.requested, record.partial.accepted,
           record.partial.dropped, record.partial.live, record.held.requested, record.held.accepted,
           record.held.dropped, record.held.live);
    return fflush(stdout) == 0 && !ferror(stdout);
}
} // namespace

int main() {
    Record record{};
    if (!Timeline(record) || !Dependencies(record) || !PauseAfterBurst(record)) {
        fputs("effects_native failed\n", stderr);
        return 1;
    }
    return Report(record) ? 0 : 1;
}
