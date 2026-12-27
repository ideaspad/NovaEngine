// TEST-010-07 only. The C++ runtime neither knows about P/Invoke nor exports this surface.
#include "vectors.h"

#include <nova/runtime.hpp>

#include <stddef.h>

#ifdef _WIN32
#define NOVA_PROBE_EXPORT extern "C" __declspec(dllexport)
#else
#define NOVA_PROBE_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace {
using namespace nova;
constexpr uint32_t kVectorCount = sizeof(kV04Vectors) / sizeof(kV04Vectors[0]);

uint32_t Close(RuntimeToken token) noexcept {
    if (RequestStop(token) != Status::Ok || Pump(token) != Status::Ok) {
        return V04_NOT_READY;
    }
    return Release(token) == Status::Ok ? V04_OK : V04_STALE;
}
} // namespace

// Handshake consists solely of fixed-width words. No batch or function pointer
// crosses the boundary until both sides agree on the target's actual layout.
NOVA_PROBE_EXPORT uint32_t NOVA_CALL NovaProbeLayout(const uint32_t* words, uint32_t count) noexcept {
    constexpr uint32_t expected[]{
        V04_VERSION, sizeof(void*), sizeof(V04Batch), alignof(V04Batch),
        offsetof(V04Batch, version), offsetof(V04Batch, bytes), offsetof(V04Batch, id),
        offsetof(V04Batch, generation), offsetof(V04Batch, count), offsetof(V04Batch, stride),
        offsetof(V04Batch, readableBytes), offsetof(V04Batch, capacityBytes), offsetof(V04Batch, input),
        offsetof(V04Batch, output), sizeof(V04Result), alignof(V04Result), offsetof(V04Result, status),
        offsetof(V04Result, requiredBytes), offsetof(V04Result, writtenCount)
    };
    if (!words || count != sizeof(expected) / sizeof(expected[0]) || RuntimeVersion() != kRuntimeVersion) {
        return 0;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (expected[i] != words[i]) {
            return 0;
        }
    }
    return kVectorCount;
}

// Copy fields, not the V04Vector's process-local name pointer or its padding.
NOVA_PROBE_EXPORT uint32_t NOVA_CALL NovaProbeVector(uint32_t index, uint32_t* words, uint32_t count) noexcept {
    if (index >= kVectorCount || !words || count != 13) {
        return V04_INVALID;
    }
    const V04Vector& item = kV04Vectors[index];
    words[0] = item.count;
    words[1] = item.stride;
    words[2] = item.readable;
    words[3] = item.capacity;
    words[4] = item.mutation;
    for (uint32_t i = 0; i < 5; ++i) {
        words[5 + i] = item.input[i];
    }
    words[10] = item.expected.status;
    words[11] = item.expected.requiredBytes;
    words[12] = item.expected.writtenCount;
    return V04_OK;
}

NOVA_PROBE_EXPORT uint32_t NOVA_CALL NovaProbeOpen(uint32_t* id, uint32_t* generation) noexcept {
    if (!id || !generation || id == generation) {
        return V04_INVALID;
    }
    const RuntimeConfig config{};
    RuntimeToken token{};
    if (CreateRuntime(kRuntimeVersion, sizeof(config), &config, token) != Status::Ok) {
        return V04_CAPACITY;
    }
    if (Start(token) != Status::Ok) {
        const uint32_t closed = Close(token);
        return closed == V04_OK ? V04_NOT_READY : closed;
    }
    *id = token.id;
    *generation = token.generation;
    return V04_OK;
}

NOVA_PROBE_EXPORT uint32_t NOVA_CALL NovaProbeClose(uint32_t id, uint32_t generation) noexcept {
    return Close({id, generation});
}

NOVA_PROBE_EXPORT void NOVA_CALL NovaProbeBatch(const V04Batch* batch, V04Result* result) noexcept {
    V04RoundTrip(batch, result);
}

using Completion = uint32_t (NOVA_CALL *)(void*, uint32_t, uint32_t, uint32_t);

// Deliver a value message. The managed side owns the one-shot request and the
// cookie, which is borrowed only for this synchronous dispatch on the application thread.
NOVA_PROBE_EXPORT uint32_t NOVA_CALL NovaProbeDispatch(uint32_t id, uint32_t generation, uint32_t serial,
                                                      void* cookie, Completion callback) noexcept {
    if (!cookie || !callback || !serial) {
        return V04_INVALID;
    }
    RuntimeInfo info{};
    if (QueryRuntime({id, generation}, info) != Status::Ok) {
        return V04_STALE;
    }
    if (info.state != RuntimeState::Ready || info.stopRequested) {
        return V04_NOT_READY;
    }
    return callback(cookie, id, generation, serial);
}
