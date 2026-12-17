#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <foundation.hpp>

#include "oom_allocator.hpp"

namespace nova::stress_oom {

// Incremental FNV-1a 64-bit stream hasher for bit-identical x64 / wasm32 digests.
class StreamHasher {
public:
    explicit StreamHasher(uint64_t seed = UINT64_C(0xCBF29CE484222325)) noexcept : m_hash(seed) {}

    void MixBytes(const void* data, size_t size) noexcept {
        if (data == nullptr || size == 0u) {
            return;
        }
        const auto* bytes = static_cast<const uint8_t*>(data);
        for (size_t i = 0u; i < size; ++i) {
            m_hash ^= static_cast<uint64_t>(bytes[i]);
            m_hash *= UINT64_C(0x00000100000001B3);
        }
    }

    void MixU64(uint64_t v) noexcept {
        uint8_t le[8]{};
        for (unsigned i = 0u; i < 8u; ++i) {
            le[i] = static_cast<uint8_t>((v >> (i * 8u)) & 0xFFu);
        }
        MixBytes(le, sizeof(le));
    }

    void MixU32(uint32_t v) noexcept {
        uint8_t le[4]{};
        for (unsigned i = 0u; i < 4u; ++i) {
            le[i] = static_cast<uint8_t>((v >> (i * 8u)) & 0xFFu);
        }
        MixBytes(le, sizeof(le));
    }

    void MixI32(int32_t v) noexcept { MixU32(static_cast<uint32_t>(v)); }

    void MixFloat(float v) noexcept {
        uint32_t bits = 0u;
        memcpy(&bits, &v, sizeof(bits));
        if (bits == 0x80000000u) {
            bits = 0u;
        }
        MixU32(bits);
    }

    [[nodiscard]] uint64_t Value() const noexcept { return m_hash; }

private:
    uint64_t m_hash = UINT64_C(0xCBF29CE484222325);
};

struct ScenarioReport {
    const char* name = "";
    uint64_t checks = 0u;
    uint64_t failures = 0u;
    uint64_t injectedFaults = 0u;
    uint64_t recoveries = 0u;
    uint64_t digest = 0u;
    bool zeroLeak = false;
};

class CheckContext {
public:
    explicit CheckContext(const char* scenarioName) noexcept : m_name(scenarioName) {}

    void Expect(bool condition, const char* expr, int line) noexcept {
        ++m_checks;
        if (!condition) {
            ++m_failures;
            fprintf(stderr, "[FAIL] %s:%d %s\n", m_name, line, expr);
        }
    }

    [[nodiscard]] uint64_t Checks() const noexcept { return m_checks; }
    [[nodiscard]] uint64_t Failures() const noexcept { return m_failures; }

private:
    const char* m_name = "";
    uint64_t m_checks = 0u;
    uint64_t m_failures = 0u;
};

#define OOM_CHECK(ctx, cond) (ctx).Expect(static_cast<bool>(cond), #cond, __LINE__)

// Individual subsystem & cross-subsystem OOM / fault-injection endurance scenarios.
[[nodiscard]] ScenarioReport RunS1AssetOomHydration() noexcept;
[[nodiscard]] ScenarioReport RunS3SceneOomRollback() noexcept;
[[nodiscard]] ScenarioReport RunS4VfxOomPressure() noexcept;
[[nodiscard]] ScenarioReport RunS7CrossSubsystemEndurance() noexcept;

// Real target linear-memory / heap-ceiling OOM non-trapping probe (runs outside cross-target hash).
struct LinearCapProbeReport {
    bool hugeRejected = false;
    uint32_t exhaustedBlocks = 0u;
    bool recoveredAfterExhaust = false;
    bool zeroLeak = false;
};
[[nodiscard]] LinearCapProbeReport RunLinearMemoryCapProbe() noexcept;

} // namespace nova::stress_oom
