#include <nova/halo.hpp>
#if NOVA_CONSUMER_DEVELOPMENT
#include <nova/halo_dev.hpp>
#endif

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <type_traits>

namespace {

using namespace nova::halo;

static_assert(kTypeGuid == 0xa001002003004005ULL);
static_assert(std::is_same_v<decltype(&Bind), Result (*)(const Contract&, const Api*&) noexcept>);
static_assert(std::is_same_v<decltype(Api::open), Result (*)(Context*&) noexcept>);
static_assert(std::is_same_v<decltype(Api::close), Result (*)(Context*&) noexcept>);
static_assert(std::is_same_v<decltype(Api::create), Result (*)(Context&, const Definition&, Token&) noexcept>);
static_assert(std::is_same_v<decltype(Api::setOpacity), Result (*)(Context&, Token, float) noexcept>);
static_assert(std::is_same_v<decltype(Api::commit), Result (*)(Context&, Token) noexcept>);
static_assert(std::is_same_v<decltype(Api::read), Result (*)(Context&, Token, Definition&) noexcept>);
static_assert(std::is_same_v<decltype(Api::destroy), Result (*)(Context&, Token) noexcept>);

#if NOVA_CONSUMER_DEVELOPMENT
constexpr char kProfile[] = "dev";
static_assert(std::is_same_v<decltype(&Inspect), Result (*)(Context&, Token, Inspection&) noexcept>);
static_assert(std::is_same_v<decltype(&Write), Result (*)(Context&, Token, uint64_t, float, bool) noexcept>);
#else
constexpr char kProfile[] = "ship";
#endif

// Check the caller's installed description before attempting the independent library handshake.
bool MatchDigests(const char* publicDigest, const char* profileDigest) noexcept {
    constexpr char kHex[] = "0123456789abcdef";
    if (strlen(publicDigest) != 2 * sizeof(kContract.digest)) {
        return false;
    }
    for (size_t i = 0; i < sizeof(kContract.digest); ++i) {
        const uint8_t value = kContract.digest[i];
        if (publicDigest[2 * i] != kHex[value >> 4] || publicDigest[2 * i + 1] != kHex[value & 15]) {
            return false;
        }
    }
#if NOVA_CONSUMER_DEVELOPMENT
    return strlen(profileDigest) == 64 && strspn(profileDigest, kHex) == 64 &&
           strcmp(profileDigest, kDevelopmentDigest) == 0;
#else
    return strcmp(profileDigest, "-") == 0;
#endif
}

void Check(bool passed, const char* check, int line) noexcept {
    if (!passed) {
        fprintf(stderr, "installed-halo profile=%s line=%d failed=%s\n", kProfile, line, check);
        exit(1);
    }
}

void Expect(Result actual, Result expected, const char* operation, int line) noexcept {
    if (actual.status != expected.status || actual.field != expected.field || actual.mismatch != expected.mismatch) {
        fprintf(stderr, "status=%u field=%llu mismatch=%u expected=%u/%llu/%u\n", static_cast<unsigned>(actual.status),
                static_cast<unsigned long long>(actual.field), static_cast<unsigned>(actual.mismatch),
                static_cast<unsigned>(expected.status), static_cast<unsigned long long>(expected.field),
                static_cast<unsigned>(expected.mismatch));
        Check(false, operation, line);
    }
}

// Evaluate once, including in Release builds.
#define NOVA_CHECK(expression) Check((expression), #expression, __LINE__)
#define NOVA_EXPECT(call, ...) Expect((call), Result{__VA_ARGS__}, #call, __LINE__)

bool Same(const Definition& a, const Definition& b) noexcept {
    return a.texture.guid == b.texture.guid && a.texture.localId == b.texture.localId &&
           a.texture.hasLocalId == b.texture.hasLocalId && a.opacity == b.opacity;
}

Definition Read(const Api& api, Context& context, Token token, Definition expected) noexcept {
    Definition actual{};
    NOVA_EXPECT(api.read(context, token, actual));
    NOVA_CHECK(Same(actual, expected));
    return actual;
}

#if NOVA_CONSUMER_DEVELOPMENT
void InspectState(Context& context, Token token, Definition visible, float pending, uint32_t count) noexcept {
    Inspection state{};
    NOVA_EXPECT(Inspect(context, token, state));
    NOVA_CHECK(Same(state.value, visible));
    NOVA_CHECK(state.pendingOpacity == pending && state.dirty == (visible.opacity != pending));
    NOVA_CHECK(state.submittedCount == count);
}
#endif

void RejectStale(const Api& api, Context& context, Token stale) noexcept {
    const Definition sentinel{{91, 0, 1}, 0.875f};
    Definition output = sentinel;
    NOVA_EXPECT(api.read(context, stale, output), Status::Stale);
    NOVA_CHECK(Same(output, sentinel));
    NOVA_EXPECT(api.setOpacity(context, stale, 0.75f), Status::Stale);
#if NOVA_CONSUMER_DEVELOPMENT
    Inspection state{};
    NOVA_EXPECT(Inspect(context, stale, state), Status::Stale);
    NOVA_EXPECT(Write(context, stale, 2, 0.75f, true), Status::Stale);
#endif
    NOVA_EXPECT(api.commit(context, stale), Status::Stale);
    NOVA_EXPECT(api.destroy(context, stale), Status::Stale);
}

const Api* BindValid() noexcept {
    const Api* table = nullptr;
    NOVA_EXPECT(Bind(kContract, table));
    NOVA_CHECK(table && table->open && table->close && table->create && table->setOpacity);
    NOVA_CHECK(table->read && table->commit && table->destroy);
    return table;
}

unsigned CheckMismatches(const Api& live) noexcept {
    const Mismatch failures[] = {Mismatch::Version, Mismatch::Signature, Mismatch::Digest};
    unsigned count = 0;
    for (const Mismatch failure : failures) {
        Contract changed = kContract;
        if (failure == Mismatch::Version) {
            changed.version ^= 1;
        } else if (failure == Mismatch::Signature) {
            changed.signature ^= UINT64_C(1) << 63;
        } else {
            changed.digest[31] ^= 1;
        }
        const Api* output = &live;
        NOVA_EXPECT(Bind(changed, output), Status::Incompatible, 0, failure);
        NOVA_CHECK(output == nullptr);
        ++count;
    }
    return count;
}

void RejectInvalidDefinitions(const Api& api, Context& context) noexcept {
    const Texture invalid[] = {{0}, {17, 7, 0}, {17, 0, 2}};
    Token empty{};
    for (const Texture texture : invalid) {
        NOVA_EXPECT(api.create(context, {texture}, empty), Status::Invalid, 1);
        NOVA_CHECK(!empty.owner && !empty.slot && !empty.generation);
    }
    NOVA_EXPECT(api.create(context, {{17}, 1.5f}, empty), Status::Invalid, 2);
    NOVA_CHECK(!empty.owner && !empty.slot && !empty.generation);
}

void CheckReuse(const Api& api, Context*& context, Token original) noexcept {
    NOVA_EXPECT(api.setOpacity(*context, original, 0.75f));
    NOVA_EXPECT(api.destroy(*context, original));
    Token occupied = original;
    NOVA_EXPECT(api.create(*context, {{17}}, occupied), Status::Conflict);
    NOVA_CHECK(occupied.owner == original.owner && occupied.slot == original.slot &&
               occupied.generation == original.generation);

    Token fresh{};
    NOVA_EXPECT(api.create(*context, {{17}, 0.0f}, fresh));
    NOVA_CHECK(fresh.owner == original.owner && fresh.slot == original.slot && fresh.generation != original.generation);
    NOVA_EXPECT(api.setOpacity(*context, fresh, 0.25f));
    RejectStale(api, *context, original);
    Read(api, *context, fresh, {{17, 0, 0}, 0.0f});
#if NOVA_CONSUMER_DEVELOPMENT
    InspectState(*context, fresh, {{17, 0, 0}, 0.0f}, 0.25f, 0);
#endif
    NOVA_EXPECT(api.commit(*context, fresh));
    Read(api, *context, fresh, {{17, 0, 0}, 0.25f});
    NOVA_EXPECT(api.destroy(*context, fresh));
    NOVA_EXPECT(api.close(context));
    NOVA_CHECK(context == nullptr);

    // Compare value tokens only. Never borrow or dereference the closed context.
    NOVA_EXPECT(api.open(context));
    NOVA_CHECK(context != nullptr);
    Token reopened{};
    NOVA_EXPECT(api.create(*context, {{UINT64_MAX, UINT64_MAX}}, reopened));
    NOVA_CHECK(reopened.owner != original.owner && reopened.slot == original.slot &&
               reopened.generation == original.generation);
    NOVA_EXPECT(api.setOpacity(*context, reopened, 0.25f));
    RejectStale(api, *context, original);
    RejectStale(api, *context, fresh);
    Read(api, *context, reopened, {{UINT64_MAX, UINT64_MAX, 1}, 1.0f});
    NOVA_EXPECT(api.commit(*context, reopened));
    Read(api, *context, reopened, {{UINT64_MAX, UINT64_MAX, 1}, 0.25f});
    NOVA_EXPECT(api.destroy(*context, reopened));
    NOVA_EXPECT(api.close(context));
    NOVA_CHECK(context == nullptr);
}

} // namespace

int main(int argc, char** argv) {
    using namespace nova::halo;
    if (argc != 3 || !MatchDigests(argv[1], argv[2])) {
        fprintf(stderr, "installed-halo digest-error profile=%s\n", kProfile);
        return 2;
    }
    const Api* api = BindValid();
    Context* first = nullptr;
    Context* second = nullptr;
    NOVA_EXPECT(api->open(first));
    NOVA_EXPECT(api->open(second));
    NOVA_CHECK(first && second && first != second);
    RejectInvalidDefinitions(*api, *first);
    Token a{};
    Token b{};
    NOVA_EXPECT(api->create(*first, {{17, 7}}, a));
    NOVA_EXPECT(api->create(*second, {{17, 0, 1}, 0.5f}, b));
    NOVA_CHECK(a.owner != b.owner && a.slot == b.slot && a.generation == b.generation);
    const Definition initial{{17, 7, 1}, 1.0f};
    const Definition other{{17, 0, 1}, 0.5f};
    Read(*api, *first, a, initial);
    Read(*api, *second, b, other);
    const float invalid[] = {1.5f, NAN, INFINITY, -INFINITY, -0.125f, 1.0f + FLT_EPSILON};
    for (const float value : invalid) {
        NOVA_EXPECT(api->setOpacity(*first, a, value), Status::Invalid, 2);
        NOVA_EXPECT(api->commit(*first, a));
        Read(*api, *first, a, initial);
    }
#if NOVA_CONSUMER_DEVELOPMENT
    InspectState(*first, a, initial, 1.0f, 0);
    NOVA_EXPECT(Write(*second, b, 2, 0.125f, true));
#else
    NOVA_EXPECT(api->setOpacity(*second, b, 0.125f));
#endif
    NOVA_EXPECT(api->setOpacity(*first, a, 0.25f));
    NOVA_EXPECT(api->setOpacity(*first, a, 1.5f), Status::Invalid, 2);
    const unsigned mismatches = CheckMismatches(*api);
    api = BindValid();
    Context* const retained = first;
    NOVA_EXPECT(api->close(first), Status::Conflict);
    NOVA_CHECK(first == retained);
    RejectStale(*api, *first, b);
    RejectStale(*api, *second, a);
#if NOVA_CONSUMER_DEVELOPMENT
    NOVA_EXPECT(Write(*first, a, 1, 0.75f, true), Status::Denied, 1);
    NOVA_EXPECT(Write(*first, a, 3, 0.75f, true), Status::Denied, 3);
    NOVA_EXPECT(Write(*first, a, 2, 0.75f, false), Status::Denied, 2);
    NOVA_EXPECT(Write(*first, a, 2, 1.5f, true), Status::Invalid, 2);
    InspectState(*first, a, initial, 0.25f, 0);
    InspectState(*second, b, other, 0.125f, 0);
#endif
    Read(*api, *first, a, initial);
    Read(*api, *second, b, other);
    NOVA_EXPECT(api->commit(*first, a));
    const Definition committed = Read(*api, *first, a, {{17, 7, 1}, 0.25f});
    NOVA_EXPECT(api->commit(*first, a));
    Read(*api, *first, a, committed);
#if NOVA_CONSUMER_DEVELOPMENT
    InspectState(*first, a, committed, 0.25f, 1);
#endif
    CheckReuse(*api, first, a);
    NOVA_EXPECT(api->commit(*second, b));
    Read(*api, *second, b, {{17, 0, 1}, 0.125f});
    NOVA_EXPECT(api->destroy(*second, b));
    NOVA_EXPECT(api->close(second));
    NOVA_CHECK(second == nullptr);
    printf("installed-halo profile=%s guid=%016llx mismatches=%u opacity=%.2f cleanup=ok\n", kProfile,
           static_cast<unsigned long long>(kTypeGuid), mismatches, static_cast<double>(committed.opacity));
    return 0;
}
