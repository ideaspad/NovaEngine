#include <nova/halo.hpp>
#if NOVA_HALO_TEST_DEVELOPMENT
#include <nova/halo_dev.hpp>
#endif

#include <math.h>
#include <stdio.h>
#include <time.h>

#define REQUIRE(...) do { if (!(__VA_ARGS__)) { printf("failed at line %d\n", __LINE__); return 1; } } while (false)

namespace {

using namespace nova::halo;

bool IsField(Result result, uint64_t field) {
    return result.status == Status::Invalid && result.field == field && result.mismatch == Mismatch::None;
}

} // namespace

int main() {
    using namespace nova::halo;
    const Api* api = nullptr;
    REQUIRE(Bind(kContract, api).status == Status::Ok && api);
    Context* first = nullptr;
    Context* second = nullptr;
    REQUIRE(api->open(first).status == Status::Ok);
    REQUIRE(api->open(first).status == Status::Conflict);
    REQUIRE(api->open(second).status == Status::Ok);
    Token token{};
    REQUIRE(IsField(api->create(*first, {}, token), 1));
    REQUIRE(IsField(api->create(*first, {{17, 7, 0}}, token), 1));
    REQUIRE(IsField(api->create(*first, {{17, 0, 2}}, token), 1));
    REQUIRE(IsField(api->create(*first, {{17, 7}, 1.5f}, token), 2));
    REQUIRE(api->create(*first, {{17, 7}}, token).status == Status::Ok);
    REQUIRE(api->create(*first, {{18}}, token).status == Status::Conflict);
    REQUIRE(api->close(first).status == Status::Conflict && first);

    Definition current{};
    REQUIRE(api->read(*first, token, current).status == Status::Ok && current.opacity == 1);
    REQUIRE(current.texture.guid == 17 && current.texture.localId == 7 && current.texture.hasLocalId == 1);
    REQUIRE(api->setOpacity(*second, token, 0.5f).status == Status::Stale);
    REQUIRE(api->destroy(*second, token).status == Status::Stale);
    for (uint32_t i = 0; i < 3; ++i) {
        Contract bad = kContract;
        Mismatch mismatch = Mismatch::Digest;
        if (i == 0) {
            ++bad.version;
            mismatch = Mismatch::Version;
        } else if (i == 1) {
            bad.signature ^= 1;
            mismatch = Mismatch::Signature;
        } else {
            bad.digest[31] ^= 1;
        }
        const Api* rejected = api;
        const Result error = Bind(bad, rejected);
        REQUIRE(error.status == Status::Incompatible && error.mismatch == mismatch && !rejected);
        REQUIRE(api->read(*first, token, current).status == Status::Ok && current.opacity == 1);
    }

    const float invalid[] = {1.5f, NAN, INFINITY, -INFINITY, -0.01f, 1.00000012f};
    for (const float value : invalid) {
        REQUIRE(IsField(api->setOpacity(*first, token, value), 2));
    }
    REQUIRE(api->read(*first, token, current).status == Status::Ok && current.opacity == 1);

#if NOVA_HALO_TEST_DEVELOPMENT
    Inspection sample{};
    REQUIRE(Inspect(*first, token, sample).status == Status::Ok);
    REQUIRE(!sample.dirty && sample.pendingOpacity == 1 && !sample.submittedCount);
    REQUIRE(Write(*first, token, 2, 0.25f, false).status == Status::Denied);
    REQUIRE(Write(*first, token, 1, 1, true).status == Status::Denied);
    REQUIRE(Write(*first, token, 3, 0, true).status == Status::Denied);
    REQUIRE(Write(*first, token, 99, 1, true).status == Status::Denied);
    REQUIRE(IsField(Write(*first, token, 2, 1.5f, true), 2));
    REQUIRE(Inspect(*first, token, sample).status == Status::Ok && !sample.dirty && sample.pendingOpacity == 1);
    REQUIRE(Write(*first, token, 2, 0.25f, true).status == Status::Ok);
    REQUIRE(IsField(Write(*first, token, 2, 1.5f, true), 2));
    REQUIRE(Inspect(*first, token, sample).status == Status::Ok && sample.dirty);
    REQUIRE(sample.pendingOpacity == 0.25f && sample.value.opacity == 1 && !sample.submittedCount);
#endif
    REQUIRE(api->setOpacity(*first, token, 0.25f).status == Status::Ok);
    REQUIRE(IsField(api->setOpacity(*first, token, 1.5f), 2));
    REQUIRE(api->read(*first, token, current).status == Status::Ok && current.opacity == 1);
    REQUIRE(api->commit(*first, token).status == Status::Ok);
    REQUIRE(api->commit(*first, token).status == Status::Ok);
    REQUIRE(api->read(*first, token, current).status == Status::Ok && current.opacity == 0.25f);
#if NOVA_HALO_TEST_DEVELOPMENT
    REQUIRE(Inspect(*first, token, sample).status == Status::Ok && sample.submittedCount == 1);
    REQUIRE(!sample.dirty && sample.value.opacity == 0.25f && sample.value.texture.guid == 17);
    printf("inspection unauthorized=denied clean=preserved dirty=preserved submitted=1\n");
#endif
    REQUIRE(api->destroy(*first, token).status == Status::Ok);
    Token fresh{};
    REQUIRE(api->create(*first, {{19, 0, 1}, 0}, fresh).status == Status::Ok);
    REQUIRE(token.slot == fresh.slot && token.generation != fresh.generation);
    REQUIRE(api->read(*first, token, current).status == Status::Stale && current.opacity == 0.25f);
    REQUIRE(api->commit(*first, token).status == Status::Stale);
    REQUIRE(api->destroy(*first, token).status == Status::Stale);
#if NOVA_HALO_TEST_DEVELOPMENT
    REQUIRE(Inspect(*first, token, sample).status == Status::Stale);
    REQUIRE(Write(*first, token, 2, 1, true).status == Status::Stale);
    REQUIRE(Inspect(*first, fresh, sample).status == Status::Ok && !sample.submittedCount && !sample.dirty);
#endif
    REQUIRE(api->read(*first, fresh, current).status == Status::Ok && current.opacity == 0);
    REQUIRE(current.texture.hasLocalId == 1 && !current.texture.localId);

    // Boundary counts and logical copy bytes. Clock ticks describe this
    // executable only. No per-call instrumentation or managed host is involved.
    constexpr uint32_t kIterations = 1000000;
    const clock_t start = clock();
    for (uint32_t i = 0; i < kIterations; ++i) {
        const float value = (i % 2) ? 0.25f : 1.0f;
        REQUIRE(api->setOpacity(*first, fresh, value).status == Status::Ok);
        REQUIRE(api->commit(*first, fresh).status == Status::Ok);
        REQUIRE(api->read(*first, fresh, current).status == Status::Ok && current.opacity == value);
    }
    const clock_t elapsed = clock() - start;
    printf("native calls=%u read_bytes=%zu clock_ticks=%lld clock_rate=%lld\n", 3 * kIterations,
           kIterations * sizeof(Definition), static_cast<long long>(elapsed), static_cast<long long>(CLOCKS_PER_SEC));
    REQUIRE(api->destroy(*first, fresh).status == Status::Ok);
    REQUIRE(api->close(first).status == Status::Ok && !first);
    REQUIRE(api->open(first).status == Status::Ok);
    REQUIRE(api->read(*first, fresh, current).status == Status::Stale);
    REQUIRE(api->close(first).status == Status::Ok && api->close(second).status == Status::Ok);
    printf("game guid=a001002003004005 field=2 rejected=1.5 accepted=0.25 stale=checked\n");
    return 0;
}
