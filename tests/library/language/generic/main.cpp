#include <nova/language_host.hpp>

#include <stdio.h>

#if defined(NOVA_LANG_HALO_VERSION)
#error Expected the generic language ABI
#endif

namespace {
using namespace nova;
using namespace nova::language;

// The generic table ends after its six common entries. No reserved sample slots.
static_assert(sizeof(NovaLangApi) == 8 + 6 * sizeof(NovaLangDeliverFn));

#define NOVA_CHECK(expression)                                                           \
    do {                                                                                 \
        if (!(expression)) {                                                             \
            fprintf(stderr, "generic language failed at %d: %s\n", __LINE__, #expression); \
            return false;                                                                \
        }                                                                                \
    } while (false)

uint32_t deliveries = 0;
uint32_t settlements = 0;
uint32_t cancellations = 0;

uint32_t NOVA_LANG_CALL Deliver(const NovaLangRequest*, uint64_t value) noexcept {
    ++deliveries;
    return value == 42 ? NOVA_LANG_OK : NOVA_LANG_INVALID;
}

void NOVA_LANG_CALL Settle(const NovaLangRequest*, uint32_t status) noexcept {
    settlements += status == NOVA_LANG_OK;
    cancellations += status == NOVA_LANG_CANCELLED;
}

bool Live(void*, uint32_t slot, uint32_t generation) noexcept {
    return slot == 7 && generation == 4;
}

bool Exercise() {
    uint32_t words[NOVA_LANG_WORD_COUNT]{};
    uint32_t bad = 0;
    const NovaLangApi* api = nullptr;
    NOVA_CHECK(NovaLangLayout(words, NOVA_LANG_WORD_COUNT) == NOVA_LANG_WORD_COUNT);
    NOVA_CHECK(NovaLangBind(words, NOVA_LANG_WORD_COUNT, &api, &bad) == NOVA_LANG_OK);
    NOVA_CHECK(api && api->version == NOVA_LANG_VERSION && api->bytes == sizeof(*api));
    const NovaLangApi* rejected = api;
    NOVA_CHECK(NovaLangBind(words, NOVA_LANG_WORD_COUNT - 1, &rejected, &bad) == NOVA_LANG_INCOMPATIBLE);
    NOVA_CHECK(!rejected);
    words[NOVA_LANG_WORD_COUNT - 1] ^= 1;
    NOVA_CHECK(NovaLangBind(words, NOVA_LANG_WORD_COUNT, &rejected, &bad) == NOVA_LANG_INCOMPATIBLE);
    NOVA_CHECK(!rejected && bad == NOVA_LANG_WORD_COUNT - 1);

    RuntimeConfig config{};
    RuntimeToken runtime{};
    NOVA_CHECK(CreateRuntime(kRuntimeVersion, sizeof(config), &config, runtime) == Status::Ok);
    NOVA_CHECK(Start(runtime) == Status::Ok);
    NovaLangScope session{};
    const HostHooks hooks{nullptr, Live, Deliver, Settle};
    NOVA_CHECK(Attach(runtime, api, hooks, session) == NOVA_LANG_OK);
    uint32_t records[]{7, 4, 7, 3};
    uint32_t output[4]{};
    NovaLangBatch batch{NOVA_LANG_VERSION, sizeof(NovaLangBatch), session.id, session.generation,
                        2, 8, sizeof(records), sizeof(output), records, output};
    NovaLangResult result{};
    NOVA_CHECK(api->batch(&session, &batch, &result) == NOVA_LANG_STALE);
    NOVA_CHECK(!result.writtenCount && !output[0]);
    records[3] = 4;
    NOVA_CHECK(api->batch(&session, &batch, &result) == NOVA_LANG_OK);
    NOVA_CHECK(result.writtenCount == 2 && output[0] == 7 && output[3] == 4);
    const uint8_t input[]{0xc3, 0xa9};
    uint8_t copy[2]{};
    const NovaLangText text{NOVA_LANG_VERSION, sizeof(NovaLangText), session.id, session.generation,
                            2, 2, 2, 0, input, copy};
    NovaLangTextResult copied{};
    NOVA_CHECK(api->copyUtf8(&session, &text, &copied) == NOVA_LANG_OK);
    NOVA_CHECK(copied.writtenBytes == 2 && copy[0] == input[0] && copy[1] == input[1]);

    NovaLangRequest first{}, second{};
    NOVA_CHECK(api->beginRequest(&session, &first) == NOVA_LANG_OK);
    NOVA_CHECK(api->cancelRequest(&first) == NOVA_LANG_OK && cancellations == 1);
    NOVA_CHECK(api->postCompletion(&first, 42) == NOVA_LANG_STALE);
    NOVA_CHECK(api->beginRequest(&session, &second) == NOVA_LANG_OK);
    NOVA_CHECK(api->postCompletion(&second, 42) == NOVA_LANG_OK);
    FrameReport report{};
    NOVA_CHECK(RunHeadlessFrame(runtime, {1}, {}, report) == Status::Ok);
    NOVA_CHECK(report.closed && deliveries == 1 && settlements == 1 && cancellations == 1);
    const NovaLangScope old = session;
    NOVA_CHECK(Detach(session) == NOVA_LANG_OK && !session.registration);
    NOVA_CHECK(Attach(runtime, api, hooks, session) == NOVA_LANG_OK);
    NOVA_CHECK(api->requestStop(&old) == NOVA_LANG_STALE);
    NOVA_CHECK(api->requestStop(&session) == NOVA_LANG_OK);
    NOVA_CHECK(Detach(session) == NOVA_LANG_OK);
    NOVA_CHECK(Pump(runtime) == Status::Ok && Release(runtime) == Status::Ok);
    return true;
}
} // namespace

int main() {
    return Exercise() ? 0 : 1;
}
