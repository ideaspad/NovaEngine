#include "vectors.h"

#include <nova/runtime.hpp>

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#if defined(_WIN32) || defined(__EMSCRIPTEN_PTHREADS__)
#include <thread>
#endif

extern "C" int NOVA_CALL CheckV04Layout(const size_t* expected, size_t count);
extern "C" void NOVA_CALL InvokeV04FromC(const V04Batch* batch, V04Result* result);

namespace {
using namespace nova;

bool CheckLayout() {
    constexpr size_t expected[] = {
        sizeof(void*), sizeof(V04Batch), alignof(V04Batch),
        offsetof(V04Batch, version), offsetof(V04Batch, bytes),
        offsetof(V04Batch, id), offsetof(V04Batch, generation),
        offsetof(V04Batch, count), offsetof(V04Batch, stride),
        offsetof(V04Batch, readableBytes), offsetof(V04Batch, capacityBytes),
        offsetof(V04Batch, input), offsetof(V04Batch, output),
        sizeof(V04Result), alignof(V04Result),
        offsetof(V04Result, status), offsetof(V04Result, requiredBytes), offsetof(V04Result, writtenCount)
    };
    return CheckV04Layout(expected, sizeof(expected) / sizeof(expected[0])) == 1;
}

bool CheckVector(RuntimeToken token, const V04Vector& sample, V04Result expected) {
    alignas(4) unsigned char input[24]{};
    alignas(4) unsigned char output[24];
    unsigned char reference[sizeof(output)];
    memset(output, 0xa5, sizeof(output));
    memset(reference, 0xa5, sizeof(reference));
    memcpy(reference + 4, kV04Output, expected.writtenCount * 8);
    V04Batch batch{V04_VERSION, sizeof(V04Batch), token.id, token.generation, sample.count,
                   sample.stride, sample.readable, sample.capacity, input, output + 4};
    unsigned char* source = input;
    switch (sample.mutation) {
    case V04_NORMAL: break;
    case V04_NULL_BOTH: batch.input = nullptr; batch.output = nullptr; break;
    case V04_NULL_INPUT: batch.input = nullptr; break;
    case V04_NULL_OUTPUT: batch.output = nullptr; break;
    case V04_UNALIGNED_INPUT: batch.input = ++source; break;
    case V04_UNALIGNED_OUTPUT: batch.output = output + 5; break;
    case V04_BAD_VERSION: ++batch.version; break;
    case V04_SHORT_HEADER: --batch.bytes; break;
    case V04_STALE_TOKEN: batch.generation = 0; break;
    default: return false;
    }
    memcpy(source, sample.input, sizeof(sample.input));
    V04Result result{UINT32_MAX, UINT32_MAX, UINT32_MAX};
    InvokeV04FromC(&batch, &result);
    printf("%s instance=%u/%u status=%u required=%u written=%u\n", sample.name, batch.id, batch.generation,
           result.status, result.requiredBytes, result.writtenCount);
    if (result.status != expected.status || result.requiredBytes != expected.requiredBytes ||
        result.writtenCount != expected.writtenCount || memcmp(output, reference, sizeof(output)) != 0 ||
        memcmp(source, sample.input, sizeof(sample.input)) != 0) {
        fprintf(stderr, "%s expected status=%u required=%u written=%u and exact buffers\n", sample.name,
                expected.status, expected.requiredBytes, expected.writtenCount);
        return false;
    }
    return true;
}

bool Retry(RuntimeToken token) {
    return CheckVector(token, kV04Vectors[0], kV04Vectors[0].expected);
}

bool CheckVectors(RuntimeToken token) {
    for (const V04Vector& sample : kV04Vectors) {
        if (!CheckVector(token, sample, sample.expected)) {
            return false;
        }
        // The next case after V04f repairs only the bad generation first.
        if (sample.expected.status != V04_OK && strcmp(sample.name, "V04f") != 0 && !Retry(token)) {
            return false;
        }
    }
    uint32_t records[] = {7, 2, 9, 4, 0};
    const uint32_t copy[] = {7, 2, 9, 4, 0};
    V04Batch overlap{V04_VERSION, sizeof(V04Batch), token.id, token.generation, 2, 8, 16, 16,
                     records, records + 1};
    V04Result result{};
    V04RoundTrip(&overlap, &result);
    if (result.status != V04_INVALID || result.requiredBytes || result.writtenCount ||
        memcmp(records, copy, sizeof(records)) != 0 || !Retry(token)) {
        return false;
    }
    overlap.output = records;
    V04RoundTrip(&overlap, &result);
    if (result.status != V04_INVALID || result.requiredBytes || result.writtenCount ||
        memcmp(records, copy, sizeof(records)) != 0 || !Retry(token)) {
        return false;
    }
    overlap.output = &overlap.count;
    unsigned char descriptor[sizeof(overlap)]{};
    memcpy(descriptor, &overlap, sizeof(overlap));
    V04RoundTrip(&overlap, &result);
    if (result.status != V04_INVALID || result.requiredBytes || result.writtenCount ||
        memcmp(descriptor, &overlap, sizeof(overlap)) != 0 || !Retry(token)) {
        return false;
    }
    puts("V04 rejected partial, exact and descriptor aliases; retries passed");
#if defined(_WIN32) || defined(__EMSCRIPTEN_PTHREADS__)
    bool rejected = false;
    std::thread worker([token, &rejected] {
        rejected = CheckVector(token, kV04Vectors[0], {V04_WRONG_THREAD, 0, 0});
    });
    worker.join();
    if (!rejected || !Retry(token)) {
        return false;
    }
#else
    puts("Wrong-thread test not run on this target");
#endif
    return true;
}

struct Ticket {
    RuntimeToken owner{};
    uint32_t sequence = 0;
    bool operator==(const Ticket&) const = default;
};

struct Receiver {
    uint32_t deliveries = 0;
    uint32_t observed = 0;

    void OnValue(uint32_t value) {
        ++deliveries;
        observed = value;
    }
};

// One owned payload slot. Completion carries identity, never borrowed addresses.
struct Queue {
    Receiver& application;
    Ticket ticket{};
    uint32_t pendingValue = 0;
    uint32_t settlements = 0;
    uint32_t reclaimed = 0;

    bool Submit(Ticket request, uint32_t value) {
        RuntimeInfo info{};
        if (pendingValue || !value || QueryRuntime(request.owner, info) != Status::Ok ||
            info.state != RuntimeState::Ready) {
            return false;
        }
        ticket = request;
        pendingValue = value;
        return true;
    }

    bool Finish(Ticket incoming, bool cancel) {
        if (!pendingValue || incoming != ticket) {
            return false;
        }
        RuntimeInfo info{};
        const bool deliver = !cancel && QueryRuntime(incoming.owner, info) == Status::Ok &&
                             info.state == RuntimeState::Ready;
        const uint32_t value = pendingValue;
        ++settlements;
        pendingValue = 0;
        ++reclaimed;
        if (deliver) {
            application.OnValue(value);
        }
        return true;
    }
};

bool Stop(RuntimeToken token) {
    return RequestStop(token) == Status::Ok && CheckVector(token, kV04Vectors[0], {V04_NOT_READY, 0, 0}) &&
           Pump(token) == Status::Ok && Release(token) == Status::Ok;
}

bool Run() {
    const RuntimeConfig config{};
    RuntimeToken first{};
    if (CreateRuntime(kRuntimeVersion, sizeof(config), &config, first) != Status::Ok ||
        !CheckVector(first, kV04Vectors[0], {V04_NOT_READY, 0, 0}) || Start(first) != Status::Ok ||
        !CheckVectors(first)) {
        return false;
    }
    Receiver application{};
    Queue requests{application};
    const Ticket old{first, 1};
    if (!requests.Submit(old, 37) || !requests.Finish(old, true) || !Stop(first)) {
        return false;
    }
    RuntimeToken next{};
    if (CreateRuntime(kRuntimeVersion, sizeof(config), &config, next) != Status::Ok ||
        next.id != first.id || next.generation == first.generation || Start(next) != Status::Ok ||
        !CheckVector(first, kV04Vectors[0], {V04_STALE, 0, 0}) || !Retry(next)) {
        return false;
    }
    const Ticket fresh{next, 1};
    if (!requests.Submit(fresh, 91) || requests.Finish(old, false) || requests.Finish(old, false) ||
        application.deliveries != 0 || requests.settlements != 1 || requests.reclaimed != 1 ||
        requests.pendingValue != 91 || !requests.Finish(fresh, false) || requests.Finish(fresh, false) ||
        application.deliveries != 1 || application.observed != 91 || requests.settlements != 2 ||
        requests.reclaimed != 2 || requests.pendingValue) {
        return false;
    }
    printf("V04 old deliveries=0 new deliveries=%u settlements=%u reclaimed=%u\n",
           application.deliveries, requests.settlements, requests.reclaimed);
    return Stop(next);
}
} // namespace

int main() {
    return CheckLayout() && Run() ? 0 : 1;
}
