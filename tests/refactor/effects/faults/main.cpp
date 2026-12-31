#include <nova/effects.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {
constexpr NovaFxEmitter kStars{101, 0, 0, 12, 500, 4, 77};
constexpr uint64_t kGeneration = 17;

struct Effect {
    NovaFx* value = nullptr;
    Effect() = default;
    Effect(const Effect&) = delete;
    Effect& operator=(const Effect&) = delete;
    ~Effect() {
        if (value) {
            NovaFxDestroy(value);
        }
    }
};

struct Results {
    uint32_t cases = 0;
    NovaFxState first{};
    uint32_t maxDropped = 0;
    uint32_t duplicate = 0;

    bool Expect(uint32_t actual, uint32_t expected) {
        if (actual != expected) {
            fprintf(stderr, "expected status %u, got %u\n", expected, actual);
            return false;
        }
        ++cases;
        return true;
    }
};

// Keep the failure line and checks active in Release.
#define NOVA_CHECK(test)                                                                                               \
    do {                                                                                                               \
        if (!(test)) {                                                                                                 \
            fprintf(stderr, "main.cpp:%d: %s\n", __LINE__, #test);                                                     \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)
#define NOVA_STATUS(call, expected) NOVA_CHECK(results.Expect((call), (expected)))

bool CheckLimits(Results& results) {
    constexpr uint32_t kCount = NOVA_FX_MAX_EMITTERS;
    NovaFxEmitter emitters[kCount + 1]{};
    NovaFxDependency edges[NOVA_FX_MAX_DEPENDENCIES + 1]{};
    uint32_t used = 0;
    for (uint32_t i = 0; i <= kCount; ++i) {
        emitters[i] = {i + 1, 0, 0, 0, 500, 1, 1};
        for (uint32_t j = 0; j < i && used <= NOVA_FX_MAX_DEPENDENCIES; ++j) {
            edges[used++] = {i + 1, j + 1};
        }
    }
    NOVA_CHECK(used == NOVA_FX_MAX_DEPENDENCIES + 1);
    Effect group;
    NOVA_STATUS(NovaFxCreate(NOVA_FX_ABI, 1, emitters, kCount + 1, nullptr, 0, &group.value), NOVA_FX_CAPACITY);
    NOVA_CHECK(!group.value);
    NOVA_STATUS(NovaFxCreate(NOVA_FX_ABI, 1, emitters, kCount, edges, used, &group.value), NOVA_FX_CAPACITY);
    NOVA_CHECK(!group.value);
    for (NovaFxEmitter& emitter : emitters) {
        emitter.capacity = NOVA_FX_MAX_PARTICLES / kCount;
    }
    ++emitters[0].capacity;
    NOVA_STATUS(NovaFxCreate(NOVA_FX_ABI, 1, emitters, kCount, edges, used - 1, &group.value), NOVA_FX_CAPACITY);
    NOVA_CHECK(!group.value);
    --emitters[0].capacity;
    NOVA_STATUS(NovaFxCreate(NOVA_FX_ABI, 1, emitters, kCount, edges, used - 1, &group.value), NOVA_FX_OK);
    const NovaFxInput input{1, 1, 1, 1, 0, 0, 0};
    NovaFxReport report{};
    NOVA_STATUS(NovaFxStep(group.value, &input, &report), NOVA_FX_OK);
    NOVA_CHECK(report.live == 0);
    NovaFxState states[kCount]{};
    NOVA_STATUS(NovaFxRead(group.value, 1, 1, states, kCount, nullptr, 0), NOVA_FX_OK);
    for (uint32_t i = 0; i < kCount; ++i) {
        NOVA_CHECK(states[i].localId == i + 1 && !states[i].requested && !states[i].live);
    }
    return true;
}

bool CheckLargeRequest(Results& results) {
    const NovaFxEmitter emitter{9, 0, 0, UINT32_MAX, 500, 2, 88};
    Effect effect;
    NOVA_STATUS(NovaFxCreate(NOVA_FX_ABI, 2, &emitter, 1, nullptr, 0, &effect.value), NOVA_FX_OK);
    const NovaFxInput input{2, 1, 1, 1000000, 0, 0, 0};
    NovaFxReport report{};
    NOVA_STATUS(NovaFxStep(effect.value, &input, &report), NOVA_FX_OK);
    NovaFxState state{};
    NovaFxParticle particles[2]{};
    NOVA_STATUS(NovaFxRead(effect.value, 2, 1, &state, 1, particles, 2), NOVA_FX_OK);
    NOVA_CHECK(state.requested == UINT32_MAX && state.accepted == 2 && state.dropped == UINT32_MAX - 2);
    NOVA_CHECK(report.live == 2 && state.live == 2 && report.clockUs == 1000000);
    results.maxDropped = state.dropped;
    return true;
}

bool CheckReplacement(Results& results, NovaFx* active) {
    constexpr uint64_t kNext = kGeneration + 1;
    NovaFx* candidate = active;
    const NovaFxEmitter invalid[] = {
        {0, 0, 0, 1, 500, 1, 9}, {1, 0, 2, 1, 500, 1, 9}, {1, 0, 0, 1, 0, 1, 9}, {1, 0, 0, 1, 500, 0, 9}};
    NOVA_STATUS(NovaFxCreate(NOVA_FX_ABI + 1, kNext, &kStars, 1, nullptr, 0, &candidate), NOVA_FX_VERSION);
    NOVA_CHECK(candidate == active);
    NOVA_STATUS(NovaFxCreate(NOVA_FX_ABI, 0, &kStars, 1, nullptr, 0, &candidate), NOVA_FX_INVALID);
    NOVA_CHECK(candidate == active);
    NOVA_STATUS(NovaFxCreate(NOVA_FX_ABI, kNext, &kStars, 1, nullptr, 0, nullptr), NOVA_FX_INVALID);
    NOVA_STATUS(NovaFxCreate(NOVA_FX_ABI, kNext, &kStars, 1, nullptr, 1, &candidate), NOVA_FX_INVALID);
    NOVA_CHECK(candidate == active);
    NOVA_STATUS(NovaFxCreate(NOVA_FX_ABI, kNext, nullptr, 1, nullptr, 0, &candidate), NOVA_FX_INVALID);
    NOVA_CHECK(candidate == active);
    NOVA_STATUS(NovaFxCreate(NOVA_FX_ABI, kNext, &kStars, 0, nullptr, 0, &candidate), NOVA_FX_INVALID);
    NOVA_CHECK(candidate == active);
    for (const NovaFxEmitter& emitter : invalid) {
        NOVA_STATUS(NovaFxCreate(NOVA_FX_ABI, kNext, &emitter, 1, nullptr, 0, &candidate), NOVA_FX_INVALID);
        NOVA_CHECK(candidate == active);
    }

    NovaFxEmitter plan[]{kStars, kStars, kStars};
    NOVA_STATUS(NovaFxCreate(NOVA_FX_ABI, kNext, plan, 3, nullptr, 0, &candidate), NOVA_FX_INVALID);
    NOVA_CHECK(candidate == active);
    plan[1].localId = 55;
    plan[2].localId = 901;
    struct Rejection {
        NovaFxDependency edges[3];
        uint32_t count;
        uint32_t status;
    };
    const Rejection invalidPlans[]{{{{101, 777}}, 1, NOVA_FX_DEPENDENCY},
                                   {{{777, 101}}, 1, NOVA_FX_DEPENDENCY},
                                   {{{101, 55}, {101, 55}}, 2, NOVA_FX_DEPENDENCY},
                                   {{{55, 55}}, 1, NOVA_FX_CYCLE},
                                   {{{101, 55}, {55, 901}, {901, 101}}, 3, NOVA_FX_CYCLE}};
    for (const Rejection& bad : invalidPlans) {
        NOVA_STATUS(NovaFxCreate(NOVA_FX_ABI, kNext, plan, 3, bad.edges, bad.count, &candidate), bad.status);
        NOVA_CHECK(candidate == active);
    }

    // Remove the closing edge and retry the same generation. Reuse the original event number.
    Effect repaired;
    NovaFxDependency edges[]{{101, 55}, {55, 901}};
    NOVA_STATUS(NovaFxCreate(NOVA_FX_ABI, kNext, plan, 3, edges, 2, &repaired.value), NOVA_FX_OK);
    plan[2].count = 0;
    edges[0].prerequisite = 101;
    NovaFxInput input{kGeneration, 1, 41, 10000, 0, 0, 0};
    NovaFxReport report{};
    NOVA_STATUS(NovaFxStep(repaired.value, &input, &report), NOVA_FX_STALE);
    input.generation = kNext;
    NOVA_STATUS(NovaFxStep(repaired.value, &input, &report), NOVA_FX_OK);
    NOVA_CHECK(report.live == 12 && !report.duplicate && report.generation == kNext);
    NovaFxState states[3]{};
    NovaFxParticle rows[12]{};
    NOVA_STATUS(NovaFxRead(repaired.value, kNext, 1, states, 3, rows, 12), NOVA_FX_OK);
    const uint64_t order[]{901, 55, 101};
    for (uint32_t i = 0; i < 3; ++i) {
        NOVA_CHECK(states[i].localId == order[i] && states[i].accepted == 4 && states[i].dropped == 8);
        for (uint32_t j = 0; j < 4; ++j) {
            NOVA_CHECK(rows[4 * i + j].localId == order[i]);
        }
    }
    return true;
}

struct Snapshot {
    NovaFxState state;
    NovaFxParticle rows[4];
};

bool CheckReadFailures(Results& results, NovaFx* active) {
    struct Read {
        uint64_t generation;
        uint64_t tick;
        uint32_t states;
        uint32_t particles;
        uint32_t status;
    };
    const Read invalidReads[]{{kGeneration, 1, 0, 4, NOVA_FX_CAPACITY},
                              {kGeneration, 1, 1, 3, NOVA_FX_CAPACITY},
                              {kGeneration + 1, 1, 1, 4, NOVA_FX_STALE},
                              {kGeneration, 2, 1, 4, NOVA_FX_STALE}};
    // Poison both buffers, including the trailing slot beyond the stated capacity.
    Snapshot poison;
    memset(&poison, 0x5a, sizeof(poison));
    Snapshot output;
    memcpy(&output, &poison, sizeof(output));
    NOVA_STATUS(NovaFxRead(nullptr, kGeneration, 1, &output.state, 1, output.rows, 4), NOVA_FX_INVALID);
    NOVA_CHECK(memcmp(&output, &poison, sizeof(output)) == 0);
    NOVA_STATUS(NovaFxRead(active, kGeneration, 1, nullptr, 1, output.rows, 4), NOVA_FX_INVALID);
    NOVA_CHECK(memcmp(&output, &poison, sizeof(output)) == 0);
    NOVA_STATUS(NovaFxRead(active, kGeneration, 1, &output.state, 1, nullptr, 4), NOVA_FX_INVALID);
    NOVA_CHECK(memcmp(&output, &poison, sizeof(output)) == 0);
    for (const Read& bad : invalidReads) {
        NOVA_STATUS(NovaFxRead(active, bad.generation, bad.tick, &output.state, bad.states, output.rows, bad.particles),
                    bad.status);
        NOVA_CHECK(memcmp(&output, &poison, sizeof(output)) == 0);
    }
    return true;
}

bool CheckStepFailures(Results& results, NovaFx* active) {
    const NovaFxInput invalid[]{{kGeneration, 2, 42, 0, 0, 0, 0},      {kGeneration, 2, 42, 1000001, 0, 0, 0},
                                {kGeneration, 2, 42, 0, 1, 0, 0},      {kGeneration, 2, 0, 1000, 1, 0, 0},
                                {kGeneration, 2, 42, 1000, 0, NAN, 0}, {kGeneration, 2, 42, 1000, 0, 0, INFINITY}};
    const NovaFxReport sentinel{11, 22, 33, 44, 55};
    NovaFxReport report = sentinel;
    const NovaFxInput valid{kGeneration, 2, 42, 10000, 0, 0, 0};
    NOVA_STATUS(NovaFxStep(active, &valid, nullptr), NOVA_FX_INVALID);
    NOVA_STATUS(NovaFxStep(active, nullptr, &report), NOVA_FX_INVALID);
    NOVA_CHECK(memcmp(&report, &sentinel, sizeof(report)) == 0);
    NOVA_STATUS(NovaFxStep(nullptr, &valid, &report), NOVA_FX_INVALID);
    NOVA_CHECK(memcmp(&report, &sentinel, sizeof(report)) == 0);
    for (const NovaFxInput& input : invalid) {
        NOVA_STATUS(NovaFxStep(active, &input, &report), NOVA_FX_INVALID);
        NOVA_CHECK(memcmp(&report, &sentinel, sizeof(report)) == 0);
    }
    NovaFxInput stale{kGeneration, 1, 42, 1000, 0, 0, 0};
    NOVA_STATUS(NovaFxStep(active, &stale, &report), NOVA_FX_STALE);
    NOVA_CHECK(memcmp(&report, &sentinel, sizeof(report)) == 0);
    stale.tick = 0;
    NOVA_STATUS(NovaFxStep(active, &stale, &report), NOVA_FX_STALE);
    NOVA_CHECK(memcmp(&report, &sentinel, sizeof(report)) == 0);
    return true;
}

bool CheckRecovery(Results& results) {
    Effect effect;
    NOVA_STATUS(NovaFxCreate(NOVA_FX_ABI, kGeneration, &kStars, 1, nullptr, 0, &effect.value), NOVA_FX_OK);
    NovaFx* const active = effect.value;
    Snapshot snapshot{};
    NOVA_STATUS(NovaFxRead(active, kGeneration, 1, &snapshot.state, 1, snapshot.rows, 4), NOVA_FX_STALE);
    NovaFxInput input{kGeneration, 1, 41, 10000, 0, 5, 7};
    NovaFxReport report{};
    NOVA_STATUS(NovaFxStep(active, &input, &report), NOVA_FX_OK);
    NOVA_CHECK(report.clockUs == 10000 && report.live == 4 && !report.duplicate);
    NOVA_STATUS(NovaFxRead(active, kGeneration, 1, &snapshot.state, 1, snapshot.rows, 4), NOVA_FX_OK);
    results.first = snapshot.state;
    NOVA_CHECK(results.first.requested == 12 && results.first.accepted == 4 && results.first.dropped == 8);
    NOVA_CHECK(CheckReplacement(results, active));
    NOVA_CHECK(CheckReadFailures(results, active));
    NOVA_CHECK(CheckStepFailures(results, active));
    Snapshot retry{};
    NOVA_STATUS(NovaFxRead(active, kGeneration, 1, &retry.state, 1, retry.rows, 4), NOVA_FX_OK);
    static_assert(sizeof(Snapshot) == 24 + 4 * 32);
    NOVA_CHECK(memcmp(&retry, &snapshot, sizeof(snapshot)) == 0);

    // Repair the rejected tick. Even an entirely dropped event is consumed once.
    input = {kGeneration, 2, 42, 10000, 0, 500, 700};
    NOVA_STATUS(NovaFxStep(active, &input, &report), NOVA_FX_OK);
    NOVA_CHECK(report.tick == 2 && report.clockUs == 20000 && !report.duplicate && report.live == 4);
    NOVA_STATUS(NovaFxRead(active, kGeneration, 2, &snapshot.state, 1, snapshot.rows, 4), NOVA_FX_OK);
    NOVA_CHECK(snapshot.state.requested == 12 && snapshot.state.dropped == 12 && !snapshot.state.accepted);
    for (const NovaFxParticle& row : snapshot.rows) {
        NOVA_CHECK(row.localId == kStars.localId && row.age > 0);
    }

    // Expire the particles so a full pool cannot hide a second emission.
    input = {kGeneration, 3, 42, 500001, 0, 0, 0};
    NOVA_STATUS(NovaFxStep(active, &input, &report), NOVA_FX_OK);
    NOVA_CHECK(report.duplicate == 1 && report.clockUs == 520001 && !report.live);
    results.duplicate = report.duplicate;
    NOVA_STATUS(NovaFxRead(active, kGeneration, 3, &snapshot.state, 1, nullptr, 0), NOVA_FX_OK);
    NOVA_CHECK(!snapshot.state.requested && !snapshot.state.accepted && !snapshot.state.dropped &&
               !snapshot.state.live);
    input = {kGeneration, 4, 41, 1, 0, 0, 0};
    NOVA_STATUS(NovaFxStep(active, &input, &report), NOVA_FX_OK);
    NOVA_CHECK(report.duplicate == 1 && report.clockUs == 520002 && !report.live);
    input = {kGeneration, 5, 43, 1, 0, 0, 0};
    NOVA_STATUS(NovaFxStep(active, &input, &report), NOVA_FX_OK);
    NOVA_CHECK(!report.duplicate && report.live == 4 && report.clockUs == 520003);
    return true;
}

// Birth is at step end. Use an integer oracle independent of the simulator's age representation.
bool CheckLifetime(Results& results, uint32_t lifetimeMs, uint32_t stepUs, bool pause, bool refill) {
    NovaFxEmitter stars = kStars;
    stars.lifetimeMs = lifetimeMs;
    Effect effect;
    NOVA_STATUS(NovaFxCreate(NOVA_FX_ABI, 3, &stars, 1, nullptr, 0, &effect.value), NOVA_FX_OK);
    uint64_t tick = 1;
    NovaFxInput input{3, tick, 1, 1000, 0, 0, 0};
    NovaFxReport report{};
    NOVA_STATUS(NovaFxStep(effect.value, &input, &report), NOVA_FX_OK);
    NOVA_CHECK(report.live == 4 && report.clockUs == 1000);
    uint64_t remaining = static_cast<uint64_t>(lifetimeMs) * 1000;
    const uint64_t deadline = report.clockUs + remaining;
    Snapshot output{};
    while (remaining) {
        if (pause && remaining == 1) {
            input = {3, ++tick, 0, 0, 1, 0, 0};
            NOVA_STATUS(NovaFxStep(effect.value, &input, &report), NOVA_FX_OK);
            NOVA_CHECK(report.live == 4 && report.clockUs == deadline - 1);
            NOVA_STATUS(NovaFxRead(effect.value, 3, tick, &output.state, 1, output.rows, 4), NOVA_FX_OK);
            NOVA_CHECK(!output.state.requested && !output.state.accepted && !output.state.dropped);
        }
        uint32_t delta = remaining > stepUs ? stepUs : static_cast<uint32_t>(remaining);
        if (pause && remaining > 1 && delta == remaining) {
            --delta;
        }
        remaining -= delta;
        const uint64_t event = !remaining && refill ? 2 : 0;
        input = {3, ++tick, event, delta, 0, 0, 0};
        NOVA_STATUS(NovaFxStep(effect.value, &input, &report), NOVA_FX_OK);
        if (report.clockUs != deadline - remaining || report.live != (remaining || refill ? 4u : 0u)) {
            fprintf(stderr, "lifetime=%u ms, step=%u us, remaining=%llu us, live=%u\n", lifetimeMs, stepUs,
                    static_cast<unsigned long long>(remaining), report.live);
            return false;
        }
    }
    NOVA_STATUS(NovaFxRead(effect.value, 3, tick, &output.state, 1, output.rows, 4), NOVA_FX_OK);
    if (refill) {
        NOVA_CHECK(output.state.requested == 12 && output.state.accepted == 4 && output.state.dropped == 8);
        for (const NovaFxParticle& row : output.rows) {
            NOVA_CHECK(row.localId == stars.localId && row.age == 0);
        }
    } else {
        NOVA_CHECK(!output.state.requested && !output.state.live);
    }
    return true;
}
} // namespace

int main() {
    Results results;
    if (!CheckRecovery(results) || !CheckLimits(results) || !CheckLargeRequest(results)) {
        return 1;
    }
    const bool repeated = CheckLifetime(results, 500, 1000, false, false);
    const bool refill = CheckLifetime(results, 500, 1000000, true, true);
    const bool extended = CheckLifetime(results, 16778, 1000000, true, false);
    if (!repeated || !refill || !extended) {
        return 1;
    }
    printf("{\"ok\":true,\"cases\":%u,\"requested\":%u,\"accepted\":%u,\"dropped\":%u,"
           "\"maxDropped\":%u,\"duplicate\":%u,\"recovered\":true}\n",
           results.cases, results.first.requested, results.first.accepted, results.first.dropped, results.maxDropped,
           results.duplicate);
    return 0;
}
