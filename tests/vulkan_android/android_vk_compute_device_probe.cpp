// Live Android Vulkan 1.1 Compute + P19 Compaction + TD-021 Buffer Sync Hardware Probe.
// Strict zero-STL C++20 (ADR-0012). Links nova_rhi_vulkan (vulkan_compute.inc).

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <type_traits>

extern "C" {

struct VkComputeDeviceInfo {
    uint32_t apiVersion;
    uint32_t driverVersion;
    uint32_t vendorId;
    uint32_t deviceId;
    uint32_t computeQueueFamily;
    uint64_t nonCoherentAtomSize;
    uint32_t maxWorkGroupCountX;
    uint32_t maxWorkGroupInvocations;
    uint32_t maxSharedMemoryBytes;
    uint32_t timestampValidBits;
    float timestampPeriodNs;
    char deviceName[256];
};

struct VkComputeBindingSpec {
    uint32_t binding;
    uint32_t isUniform;
};

struct VkComputeBufferBindArg {
    uint32_t binding;
    uint32_t bufferId;
    uint64_t offset;
    uint64_t size;
    uint32_t isWrite;
    uint32_t isUniform;
};

struct VkComputeDispatchStep {
    uint32_t pipelineId;
    uint32_t groupCountX;
    uint32_t groupCountY;
    uint32_t groupCountZ;
    uint32_t bindingCount;
    const VkComputeBufferBindArg* bindings;
};

struct VkComputeWriteSyncMetrics {
    uint64_t waitNs;
    uint64_t requiredSubmit;
    uint32_t didBlockingWait;
    uint32_t polledCompleted;
    uint64_t flushOffset;
    uint64_t flushBytes;
};

void* nova_vk_compute_create(void* outDeviceInfo) noexcept;
void nova_vk_compute_destroy(void* ctx) noexcept;
uint32_t nova_vk_compute_create_buffer(void* ctx, uint64_t sizeBytes) noexcept;
void nova_vk_compute_destroy_buffer(void* ctx, uint32_t bufferId) noexcept;
int nova_vk_compute_write_buffer(void* ctx, uint32_t bufferId, uint64_t offset, const void* data, uint64_t sizeBytes,
                                 int usePerResourceSync, void* outMetrics) noexcept;
int nova_vk_compute_read_buffer(void* ctx, uint32_t bufferId, uint64_t offset, void* outData,
                                uint64_t sizeBytes) noexcept;
uint32_t nova_vk_compute_create_pipeline(void* ctx, const uint32_t* spirvWords, uint32_t wordCount,
                                         const char* entryPoint, const void* bindings,
                                         uint32_t bindingCount) noexcept;
void nova_vk_compute_destroy_pipeline(void* ctx, uint32_t pipelineId) noexcept;
uint64_t nova_vk_compute_submit_chain(void* ctx, const void* steps, uint32_t stepCount) noexcept;
int nova_vk_compute_wait(void* ctx, uint64_t submitValue) noexcept;
int nova_vk_compute_wait_idle(void* ctx) noexcept;
uint64_t nova_vk_compute_last_gpu_ns(void* ctx) noexcept;

} // extern "C"

static_assert(std::is_standard_layout_v<VkComputeDeviceInfo>, "VkComputeDeviceInfo must be standard-layout");
static_assert(std::is_standard_layout_v<VkComputeBindingSpec>, "VkComputeBindingSpec must be standard-layout");
static_assert(std::is_standard_layout_v<VkComputeBufferBindArg>, "VkComputeBufferBindArg must be standard-layout");
static_assert(std::is_standard_layout_v<VkComputeDispatchStep>, "VkComputeDispatchStep must be standard-layout");
static_assert(std::is_standard_layout_v<VkComputeWriteSyncMetrics>,
              "VkComputeWriteSyncMetrics must be standard-layout");

namespace {

constexpr uint64_t kNsPerSecond = 1000000000ull;
constexpr size_t kMinSpirvBytes = 20u; // 5-word SPIR-V header
constexpr size_t kMaxSpirvBytes = 16u * 1024u * 1024u;
constexpr uint32_t kSpirvMagic = 0x07230203u;

[[nodiscard]] uint64_t NowNs() noexcept {
    struct timespec ts {};
#if defined(CLOCK_MONOTONIC)
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0 && ts.tv_sec >= 0 && ts.tv_nsec >= 0) {
        const uint64_t sec = static_cast<uint64_t>(ts.tv_sec);
        const uint64_t nsec = static_cast<uint64_t>(ts.tv_nsec);
        if (nsec < kNsPerSecond && sec <= (UINT64_MAX - nsec) / kNsPerSecond) {
            return sec * kNsPerSecond + nsec;
        }
    }
#elif defined(TIME_UTC)
    if (timespec_get(&ts, TIME_UTC) == TIME_UTC && ts.tv_sec >= 0 && ts.tv_nsec >= 0) {
        const uint64_t sec = static_cast<uint64_t>(ts.tv_sec);
        const uint64_t nsec = static_cast<uint64_t>(ts.tv_nsec);
        if (nsec < kNsPerSecond && sec <= (UINT64_MAX - nsec) / kNsPerSecond) {
            return sec * kNsPerSecond + nsec;
        }
    }
#endif
    return 0u;
}

[[nodiscard]] FILE* OpenBinaryRead(const char* path) noexcept {
    if (path == nullptr || path[0] == '\0') {
        return nullptr;
    }
#if defined(_MSC_VER)
    FILE* fp = nullptr;
    if (fopen_s(&fp, path, "rb") != 0) {
        return nullptr;
    }
    return fp;
#else
    return fopen(path, "rb");
#endif
}

[[nodiscard]] bool IsSafeFilename(const char* filename) noexcept {
    if (filename == nullptr || filename[0] == '\0') {
        return false;
    }
    if (strchr(filename, '/') != nullptr || strchr(filename, '\\') != nullptr) {
        return false;
    }
    if (strstr(filename, "..") != nullptr) {
        return false;
    }
    return true;
}

[[nodiscard]] uint32_t* LoadSpirvFile(const char* dir, const char* filename, uint32_t& outWordCount) noexcept {
    outWordCount = 0u;
    if (dir == nullptr || dir[0] == '\0' || !IsSafeFilename(filename)) {
        fprintf(stderr, "ERROR: invalid SPIR-V directory or filename\n");
        return nullptr;
    }
    char path[512]{};
    const int n = snprintf(path, sizeof(path), "%s/%s", dir, filename);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) {
        fprintf(stderr, "ERROR: SPIR-V path too long\n");
        return nullptr;
    }
    FILE* fp = OpenBinaryRead(path);
    if (fp == nullptr) {
        fprintf(stderr, "ERROR: cannot open SPIR-V file %s\n", path);
        return nullptr;
    }
    if (fseek(fp, 0L, SEEK_END) != 0) {
        fclose(fp);
        return nullptr;
    }
    const long sz = ftell(fp);
    if (sz < static_cast<long>(kMinSpirvBytes) || static_cast<uint64_t>(sz) > static_cast<uint64_t>(kMaxSpirvBytes) ||
        (sz % 4L) != 0L) {
        fclose(fp);
        fprintf(stderr, "ERROR: invalid SPIR-V size %ld for %s\n", sz, path);
        return nullptr;
    }
    if (fseek(fp, 0L, SEEK_SET) != 0) {
        fclose(fp);
        return nullptr;
    }
    const size_t byteCount = static_cast<size_t>(sz);
    auto* words = static_cast<uint32_t*>(malloc(byteCount));
    if (words == nullptr) {
        fclose(fp);
        return nullptr;
    }
    const size_t got = fread(words, 1u, byteCount, fp);
    const int readErr = ferror(fp);
    fclose(fp);
    if (got != byteCount || readErr != 0) {
        free(words);
        fprintf(stderr, "ERROR: short read on SPIR-V file %s\n", path);
        return nullptr;
    }
    if (words[0] != kSpirvMagic) {
        free(words);
        fprintf(stderr, "ERROR: invalid SPIR-V magic in %s\n", path);
        return nullptr;
    }
    outWordCount = static_cast<uint32_t>(byteCount / sizeof(uint32_t));
    return words;
}

void SiftDownU64(uint64_t* values, uint32_t start, uint32_t end) noexcept {
    uint32_t root = start;
    while (root <= (end - 1u) / 2u) {
        const uint32_t left = root * 2u + 1u;
        uint32_t swapIdx = root;
        if (values[swapIdx] < values[left]) {
            swapIdx = left;
        }
        if (left + 1u <= end && values[swapIdx] < values[left + 1u]) {
            swapIdx = left + 1u;
        }
        if (swapIdx == root) {
            return;
        }
        const uint64_t tmp = values[root];
        values[root] = values[swapIdx];
        values[swapIdx] = tmp;
        root = swapIdx;
    }
}

void SortU64(uint64_t* values, uint32_t count) noexcept {
    if (values == nullptr || count < 2u) {
        return;
    }
    for (uint32_t i = count / 2u; i > 0u; --i) {
        SiftDownU64(values, i - 1u, count - 1u);
    }
    for (uint32_t end = count - 1u; end > 0u; --end) {
        const uint64_t tmp = values[end];
        values[end] = values[0];
        values[0] = tmp;
        SiftDownU64(values, 0u, end - 1u);
    }
}

[[nodiscard]] double PercentileUs(const uint64_t* sorted, uint32_t count, double p) noexcept {
    if (sorted == nullptr || count == 0u) {
        return 0.0;
    }
    const double idxD = p * static_cast<double>(count - 1u);
    uint32_t idx = static_cast<uint32_t>(idxD + 0.5);
    if (idx >= count) {
        idx = count - 1u;
    }
    return static_cast<double>(sorted[idx]) / 1000.0;
}

struct LatencyStats {
    double p50Us = 0.0;
    double p95Us = 0.0;
    double p99Us = 0.0;
    double maxUs = 0.0;
    double meanUs = 0.0;
};

[[nodiscard]] LatencyStats ComputeStats(const uint64_t* samplesNs, uint32_t count) noexcept {
    LatencyStats out{};
    if (samplesNs == nullptr || count == 0u || static_cast<size_t>(count) > SIZE_MAX / sizeof(uint64_t)) {
        return out;
    }
    auto* sorted = static_cast<uint64_t*>(malloc(static_cast<size_t>(count) * sizeof(uint64_t)));
    if (sorted == nullptr) {
        return out;
    }
    double sum = 0.0;
    for (uint32_t i = 0u; i < count; ++i) {
        sorted[i] = samplesNs[i];
        sum += static_cast<double>(samplesNs[i]);
    }
    SortU64(sorted, count);
    out.p50Us = PercentileUs(sorted, count, 0.50);
    out.p95Us = PercentileUs(sorted, count, 0.95);
    out.p99Us = PercentileUs(sorted, count, 0.99);
    out.maxUs = static_cast<double>(sorted[count - 1u]) / 1000.0;
    out.meanUs = (sum / static_cast<double>(count)) / 1000.0;
    free(sorted);
    return out;
}

void DestroyBufferIfValid(void* ctx, uint32_t bufferId) noexcept {
    if (ctx != nullptr && bufferId != 0u) {
        nova_vk_compute_destroy_buffer(ctx, bufferId);
    }
}

void DestroyPipelineIfValid(void* ctx, uint32_t pipelineId) noexcept {
    if (ctx != nullptr && pipelineId != 0u) {
        nova_vk_compute_destroy_pipeline(ctx, pipelineId);
    }
}

// --- Test 1: Live P18 65-item / wg64 sentinel dispatch & VRAM readback ---
[[nodiscard]] bool RunSentinel65Test(void* ctx, const char* spvDir) noexcept {
    if (ctx == nullptr || spvDir == nullptr) {
        return false;
    }
    uint32_t wordCount = 0u;
    uint32_t* words = LoadSpirvFile(spvDir, "p18_sentinel65.spv", wordCount);
    if (words == nullptr) {
        return false;
    }
    const VkComputeBindingSpec specs[2] = {
        {0u, 1u}, // uParams UBO
        {1u, 0u}, // bState SSBO
    };
    const uint32_t pipe = nova_vk_compute_create_pipeline(ctx, words, wordCount, "main", specs, 2u);
    free(words);
    if (pipe == 0u) {
        fprintf(stderr, "FAIL P18_SENTINEL65: create pipeline failed\n");
        return false;
    }

    constexpr uint32_t kLead = 64u;
    constexpr uint32_t kCount = 65u;
    constexpr uint32_t kTrail = 80u;
    constexpr uint32_t kTotalU32 = kLead + kCount + kTrail;
    constexpr uint32_t kLeadMagic = 0xDEADBEEFu;
    constexpr uint32_t kTrailMagic = 0xCAFEBABEu;
    const uint32_t params[4] = {kCount, kLead, 0u, 0u};
    static_assert(sizeof(params) == 16u, "sentinel params UBO must be 16 bytes");

    const uint32_t ubo = nova_vk_compute_create_buffer(ctx, sizeof(params));
    const uint32_t ssbo = nova_vk_compute_create_buffer(ctx, static_cast<uint64_t>(kTotalU32) * sizeof(uint32_t));
    if (ubo == 0u || ssbo == 0u) {
        fprintf(stderr, "FAIL P18_SENTINEL65: create buffers failed (ubo=%u ssbo=%u)\n",
                static_cast<unsigned int>(ubo), static_cast<unsigned int>(ssbo));
        DestroyBufferIfValid(ctx, ssbo);
        DestroyBufferIfValid(ctx, ubo);
        DestroyPipelineIfValid(ctx, pipe);
        return false;
    }

    uint32_t initBuf[kTotalU32]{};
    for (uint32_t i = 0u; i < kLead; ++i) {
        initBuf[i] = kLeadMagic;
    }
    for (uint32_t i = 0u; i < kCount; ++i) {
        initBuf[kLead + i] = 0u;
    }
    for (uint32_t i = 0u; i < kTrail; ++i) {
        initBuf[kLead + kCount + i] = kTrailMagic;
    }

    bool ok = nova_vk_compute_write_buffer(ctx, ubo, 0u, params, sizeof(params), 1, nullptr) != 0 &&
              nova_vk_compute_write_buffer(ctx, ssbo, 0u, initBuf, sizeof(initBuf), 1, nullptr) != 0;

    const VkComputeBufferBindArg bindArgs[2] = {
        {0u, ubo, 0u, sizeof(params), 0u, 1u},
        {1u, ssbo, 0u, sizeof(initBuf), 1u, 0u},
    };
    const VkComputeDispatchStep step = {pipe, 2u, 1u, 1u, 2u, bindArgs}; // 2 * 64 = 128 invocations for 65 items
    const uint64_t sub = ok ? nova_vk_compute_submit_chain(ctx, &step, 1u) : 0u;
    const bool waitOk = (sub != 0u) && (nova_vk_compute_wait(ctx, sub) != 0);
    if (sub != 0u && !waitOk) {
        (void)nova_vk_compute_wait_idle(ctx);
    }
    ok = ok && waitOk;

    uint32_t readback[kTotalU32]{};
    ok = ok && nova_vk_compute_read_buffer(ctx, ssbo, 0u, readback, sizeof(readback)) != 0;

    uint32_t leadOk = 0u;
    uint32_t payloadOk = 0u;
    uint32_t trailOk = 0u;
    if (ok) {
        for (uint32_t i = 0u; i < kLead; ++i) {
            if (readback[i] == kLeadMagic) {
                ++leadOk;
            }
        }
        for (uint32_t i = 0u; i < kCount; ++i) {
            const uint32_t expected = (i + 1u) * 100u + 7u;
            if (readback[kLead + i] == expected) {
                ++payloadOk;
            }
        }
        for (uint32_t i = 0u; i < kTrail; ++i) {
            if (readback[kLead + kCount + i] == kTrailMagic) {
                ++trailOk;
            }
        }
    }

    const uint32_t elem0 = readback[kLead + 0u];
    const uint32_t elem63 = readback[kLead + 63u];
    const uint32_t elem64 = readback[kLead + 64u];
    const uint64_t gpuNs = nova_vk_compute_last_gpu_ns(ctx);

    ok = ok && leadOk == kLead && payloadOk == kCount && trailOk == kTrail && elem64 == 6507u;
    printf("P18_SENTINEL65 status=%s dispatch=(2,1,1) wg=64 count=65 lead_ok=%u/%u payload_ok=%u/%u trail_ok=%u/%u "
           "elem0=%u elem63=%u elem64=%u gpu_us=%.3f\n",
           ok ? "PASS" : "FAIL", static_cast<unsigned int>(leadOk), static_cast<unsigned int>(kLead),
           static_cast<unsigned int>(payloadOk), static_cast<unsigned int>(kCount),
           static_cast<unsigned int>(trailOk), static_cast<unsigned int>(kTrail),
           static_cast<unsigned int>(elem0), static_cast<unsigned int>(elem63),
           static_cast<unsigned int>(elem64), static_cast<double>(gpuNs) / 1000.0);

    DestroyBufferIfValid(ctx, ssbo);
    DestroyBufferIfValid(ctx, ubo);
    DestroyPipelineIfValid(ctx, pipe);
    return ok;
}

// --- Test 2: Live P19 SPIR-V 1.1 Compaction (1010 cap-4 + 3 -> 0,2,4,5) ---
struct P19SimUniforms {
    uint32_t capacity;
    uint32_t substepLow;
    uint32_t substepHigh;
    uint32_t workgroupSize;
    float stepDt;
    float drag;
    float speedLimit;
    uint32_t flags;
    float gravity[2];
    float viewportMin[2];
    float viewportMax[2];
    uint32_t emitterId;
    uint32_t playGeneration;
    uint32_t spawnRequestCount;
    uint32_t pad0;
    uint32_t pad1;
    uint32_t pad2;
};
static_assert(sizeof(P19SimUniforms) == 80u, "SimUniforms must be 80 bytes");

struct P19IndirectArgs {
    uint32_t indexCount;
    uint32_t instanceCount;
    uint32_t firstIndex;
    int32_t vertexOffset;
    uint32_t firstInstance;
};
static_assert(sizeof(P19IndirectArgs) == 20u, "DrawIndexedIndirectArgsGpu must be 20 bytes");

[[nodiscard]] bool StoreU32(uint8_t* base, size_t cap, size_t offset, uint32_t v) noexcept {
    if (base == nullptr || offset > cap || sizeof(v) > cap - offset) {
        return false;
    }
    memcpy(base + offset, &v, sizeof(v));
    return true;
}

[[nodiscard]] bool StoreF32(uint8_t* base, size_t cap, size_t offset, float v) noexcept {
    if (base == nullptr || offset > cap || sizeof(v) > cap - offset) {
        return false;
    }
    memcpy(base + offset, &v, sizeof(v));
    return true;
}

[[nodiscard]] bool LoadU32(const uint8_t* base, size_t cap, size_t offset, uint32_t& outValue) noexcept {
    outValue = 0u;
    if (base == nullptr || offset > cap || sizeof(outValue) > cap - offset) {
        return false;
    }
    memcpy(&outValue, base + offset, sizeof(outValue));
    return true;
}

[[nodiscard]] bool LoadF32(const uint8_t* base, size_t cap, size_t offset, float& outValue) noexcept {
    outValue = 0.0f;
    if (base == nullptr || offset > cap || sizeof(outValue) > cap - offset) {
        return false;
    }
    memcpy(&outValue, base + offset, sizeof(outValue));
    return true;
}

[[nodiscard]] bool RunP19CompactionTest(void* ctx, const char* spvDir) noexcept {
    if (ctx == nullptr || spvDir == nullptr) {
        return false;
    }
    uint32_t scanWc = 0u;
    uint32_t compactWc = 0u;
    uint32_t emitWc = 0u;
    uint32_t indirectWc = 0u;
    uint32_t* scanW = LoadSpirvFile(spvDir, "p19_cs_prefix_scan_local.spv", scanWc);
    uint32_t* compactW = LoadSpirvFile(spvDir, "p19_cs_stable_compact.spv", compactWc);
    uint32_t* emitW = LoadSpirvFile(spvDir, "p19_cs_normal_emit.spv", emitWc);
    uint32_t* indirectW = LoadSpirvFile(spvDir, "p19_cs_write_indirect_args.spv", indirectWc);
    if (scanW == nullptr || compactW == nullptr || emitW == nullptr || indirectW == nullptr) {
        free(scanW);
        free(compactW);
        free(emitW);
        free(indirectW);
        return false;
    }

    const VkComputeBindingSpec scanSpecs[5] = {{0u, 1u}, {1u, 0u}, {3u, 0u}, {4u, 0u}, {5u, 0u}};
    const VkComputeBindingSpec compactSpecs[6] = {{0u, 1u}, {1u, 0u}, {2u, 0u}, {3u, 0u}, {4u, 0u}, {5u, 0u}};
    const VkComputeBindingSpec emitSpecs[5] = {{0u, 1u}, {1u, 0u}, {2u, 0u}, {5u, 0u}, {9u, 0u}};
    const VkComputeBindingSpec indirectSpecs[4] = {{0u, 1u}, {2u, 0u}, {5u, 0u}, {7u, 0u}};

    const uint32_t pScan = nova_vk_compute_create_pipeline(ctx, scanW, scanWc, "main", scanSpecs, 5u);
    const uint32_t pCompact = nova_vk_compute_create_pipeline(ctx, compactW, compactWc, "main", compactSpecs, 6u);
    const uint32_t pEmit = nova_vk_compute_create_pipeline(ctx, emitW, emitWc, "main", emitSpecs, 5u);
    const uint32_t pIndirect = nova_vk_compute_create_pipeline(ctx, indirectW, indirectWc, "main", indirectSpecs, 4u);
    free(scanW);
    free(compactW);
    free(emitW);
    free(indirectW);
    if (pScan == 0u || pCompact == 0u || pEmit == 0u || pIndirect == 0u) {
        fprintf(stderr, "FAIL P19_COMPACT: pipeline creation failed (%u,%u,%u,%u)\n",
                static_cast<unsigned int>(pScan), static_cast<unsigned int>(pCompact),
                static_cast<unsigned int>(pEmit), static_cast<unsigned int>(pIndirect));
        DestroyPipelineIfValid(ctx, pIndirect);
        DestroyPipelineIfValid(ctx, pEmit);
        DestroyPipelineIfValid(ctx, pCompact);
        DestroyPipelineIfValid(ctx, pScan);
        return false;
    }

    constexpr uint32_t kCap = 4u;
    constexpr uint32_t kPageBytes = 64u + 60u * kCap; // 304 B
    constexpr uint32_t kSpawnBytes = 3u * 64u;        // 192 B
    static_assert(kPageBytes == 304u && kSpawnBytes == 192u, "P19 buffer byte layout mismatch");

    const uint32_t bSim = nova_vk_compute_create_buffer(ctx, sizeof(P19SimUniforms));
    const uint32_t bReadPage = nova_vk_compute_create_buffer(ctx, kPageBytes);
    const uint32_t bWritePage = nova_vk_compute_create_buffer(ctx, kPageBytes);
    const uint32_t bAliveFlags = nova_vk_compute_create_buffer(ctx, kCap * sizeof(uint32_t));
    const uint32_t bPrefixSums = nova_vk_compute_create_buffer(ctx, kCap * sizeof(uint32_t));
    const uint32_t bBlockSums = nova_vk_compute_create_buffer(ctx, 16u);
    const uint32_t bIndirectArgs = nova_vk_compute_create_buffer(ctx, 32u);
    const uint32_t bSpawnReqs = nova_vk_compute_create_buffer(ctx, kSpawnBytes);

    P19SimUniforms sim{};
    sim.capacity = kCap;
    sim.substepLow = 11u;
    sim.substepHigh = 0u;
    sim.workgroupSize = 64u;
    sim.stepDt = 1.0f / 60.0f;
    sim.viewportMax[0] = 1280.0f;
    sim.viewportMax[1] = 720.0f;
    sim.emitterId = 1u;
    sim.playGeneration = 1u;
    sim.spawnRequestCount = 3u;

    bool ok = (bSim != 0u && bReadPage != 0u && bWritePage != 0u && bAliveFlags != 0u && bPrefixSums != 0u &&
               bBlockSums != 0u && bIndirectArgs != 0u && bSpawnReqs != 0u);

    uint8_t readPage[kPageBytes]{};
    ok = ok && StoreU32(readPage, sizeof(readPage), 0u, 4u);  // aliveCount = 4
    ok = ok && StoreU32(readPage, sizeof(readPage), 4u, 4u);  // capacity = 4
    ok = ok && StoreU32(readPage, sizeof(readPage), 8u, 4u);  // nextBirthSeqLow = 4
    ok = ok && StoreU32(readPage, sizeof(readPage), 12u, 0u); // nextBirthSeqHigh = 0
    ok = ok && StoreU32(readPage, sizeof(readPage), 24u, 10u);
    ok = ok && StoreU32(readPage, sizeof(readPage), 32u, 1u); // layoutRevision = 1
    for (uint32_t i = 0u; i < kCap; ++i) {
        ok = ok && StoreF32(readPage, sizeof(readPage), 64u + static_cast<size_t>(i) * 8u,
                            100.0f + static_cast<float>(i));
        ok = ok && StoreF32(readPage, sizeof(readPage), 64u + static_cast<size_t>(i) * 8u + 4u,
                            200.0f + static_cast<float>(i));
        ok = ok && StoreU32(readPage, sizeof(readPage), 64u + kCap * 24u + static_cast<size_t>(i) * 8u, i);
        ok = ok && StoreU32(readPage, sizeof(readPage), 64u + kCap * 24u + static_cast<size_t>(i) * 8u + 4u, 0u);
        ok = ok && StoreU32(readPage, sizeof(readPage), 64u + kCap * 48u + static_cast<size_t>(i) * 4u,
                            0xAA000000u | i);
        ok = ok && StoreU32(readPage, sizeof(readPage), 64u + kCap * 52u + static_cast<size_t>(i) * 8u, 5u);
        ok = ok && StoreU32(readPage, sizeof(readPage), 64u + kCap * 52u + static_cast<size_t>(i) * 8u + 4u, 0u);
    }

    uint8_t zeroPage[kPageBytes]{};
    const uint32_t aliveFlags[kCap] = {1u, 0u, 1u, 0u}; // canonical "1010" mask
    const uint32_t zeroU32[4] = {0u, 0u, 0u, 0u};
    uint8_t zeroIndirect[32]{};
    uint8_t spawnReqs[kSpawnBytes]{};
    for (uint32_t k = 0u; k < 3u; ++k) {
        const size_t off = static_cast<size_t>(k) * 64u;
        ok = ok && StoreF32(spawnReqs, sizeof(spawnReqs), off + 0u, 500.0f + static_cast<float>(k));
        ok = ok && StoreF32(spawnReqs, sizeof(spawnReqs), off + 4u, 600.0f + static_cast<float>(k));
        ok = ok && StoreF32(spawnReqs, sizeof(spawnReqs), off + 8u, 1.0f);
        ok = ok && StoreF32(spawnReqs, sizeof(spawnReqs), off + 12u, 2.0f);
        ok = ok && StoreF32(spawnReqs, sizeof(spawnReqs), off + 16u, 2.0f);
        ok = ok && StoreU32(spawnReqs, sizeof(spawnReqs), off + 20u, 120u);
        ok = ok && StoreF32(spawnReqs, sizeof(spawnReqs), off + 32u, 8.0f);
        ok = ok && StoreF32(spawnReqs, sizeof(spawnReqs), off + 36u, 8.0f);
        ok = ok && StoreU32(spawnReqs, sizeof(spawnReqs), off + 40u, 0xBB000000u | k);
    }

    ok = ok && nova_vk_compute_write_buffer(ctx, bSim, 0u, &sim, sizeof(sim), 1, nullptr) != 0;
    ok = ok && nova_vk_compute_write_buffer(ctx, bReadPage, 0u, readPage, sizeof(readPage), 1, nullptr) != 0;
    ok = ok && nova_vk_compute_write_buffer(ctx, bWritePage, 0u, zeroPage, sizeof(zeroPage), 1, nullptr) != 0;
    ok = ok && nova_vk_compute_write_buffer(ctx, bAliveFlags, 0u, aliveFlags, sizeof(aliveFlags), 1, nullptr) != 0;
    ok = ok && nova_vk_compute_write_buffer(ctx, bPrefixSums, 0u, zeroU32, sizeof(zeroU32), 1, nullptr) != 0;
    ok = ok && nova_vk_compute_write_buffer(ctx, bBlockSums, 0u, zeroU32, sizeof(zeroU32), 1, nullptr) != 0;
    ok = ok && nova_vk_compute_write_buffer(ctx, bIndirectArgs, 0u, zeroIndirect, sizeof(zeroIndirect), 1, nullptr) != 0;
    ok = ok && nova_vk_compute_write_buffer(ctx, bSpawnReqs, 0u, spawnReqs, sizeof(spawnReqs), 1, nullptr) != 0;

    const VkComputeBufferBindArg scanBind[5] = {
        {0u, bSim, 0u, sizeof(sim), 0u, 1u},
        {1u, bReadPage, 0u, kPageBytes, 0u, 0u},
        {3u, bAliveFlags, 0u, sizeof(aliveFlags), 0u, 0u},
        {4u, bPrefixSums, 0u, sizeof(zeroU32), 1u, 0u},
        {5u, bBlockSums, 0u, 16u, 1u, 0u},
    };
    const VkComputeBufferBindArg compactBind[6] = {
        {0u, bSim, 0u, sizeof(sim), 0u, 1u},
        {1u, bReadPage, 0u, kPageBytes, 0u, 0u},
        {2u, bWritePage, 0u, kPageBytes, 1u, 0u},
        {3u, bAliveFlags, 0u, sizeof(aliveFlags), 0u, 0u},
        {4u, bPrefixSums, 0u, sizeof(zeroU32), 0u, 0u},
        {5u, bBlockSums, 0u, 16u, 0u, 0u},
    };
    const VkComputeBufferBindArg emitBind[5] = {
        {0u, bSim, 0u, sizeof(sim), 0u, 1u},
        {1u, bReadPage, 0u, kPageBytes, 0u, 0u},
        {2u, bWritePage, 0u, kPageBytes, 1u, 0u},
        {5u, bBlockSums, 0u, 16u, 0u, 0u},
        {9u, bSpawnReqs, 0u, kSpawnBytes, 0u, 0u},
    };
    const VkComputeBufferBindArg indirectBind[4] = {
        {0u, bSim, 0u, sizeof(sim), 0u, 1u},
        {2u, bWritePage, 0u, kPageBytes, 0u, 0u},
        {5u, bBlockSums, 0u, 16u, 0u, 0u},
        {7u, bIndirectArgs, 0u, 32u, 1u, 0u},
    };

    const VkComputeDispatchStep chain[4] = {
        {pScan, 1u, 1u, 1u, 5u, scanBind},
        {pCompact, 1u, 1u, 1u, 6u, compactBind},
        {pEmit, 1u, 1u, 1u, 5u, emitBind},
        {pIndirect, 1u, 1u, 1u, 4u, indirectBind},
    };
    const uint64_t sub = ok ? nova_vk_compute_submit_chain(ctx, chain, 4u) : 0u;
    const bool waitOk = (sub != 0u) && (nova_vk_compute_wait(ctx, sub) != 0);
    if (sub != 0u && !waitOk) {
        (void)nova_vk_compute_wait_idle(ctx);
    }
    ok = ok && waitOk;

    uint32_t outPrefix[4]{};
    uint32_t outBlock[4]{};
    uint8_t outPage[kPageBytes]{};
    P19IndirectArgs outIndirect{};
    ok = ok && nova_vk_compute_read_buffer(ctx, bPrefixSums, 0u, outPrefix, sizeof(outPrefix)) != 0;
    ok = ok && nova_vk_compute_read_buffer(ctx, bBlockSums, 0u, outBlock, sizeof(outBlock)) != 0;
    ok = ok && nova_vk_compute_read_buffer(ctx, bWritePage, 0u, outPage, sizeof(outPage)) != 0;
    ok = ok && nova_vk_compute_read_buffer(ctx, bIndirectArgs, 0u, &outIndirect, sizeof(outIndirect)) != 0;

    uint32_t outAlive = 0u;
    uint32_t outCap = 0u;
    uint32_t outNextSeq = 0u;
    uint32_t outDropped = 0u;
    uint32_t outSubstep = 0u;
    ok = ok && LoadU32(outPage, sizeof(outPage), 0u, outAlive);
    ok = ok && LoadU32(outPage, sizeof(outPage), 4u, outCap);
    ok = ok && LoadU32(outPage, sizeof(outPage), 8u, outNextSeq);
    ok = ok && LoadU32(outPage, sizeof(outPage), 16u, outDropped);
    ok = ok && LoadU32(outPage, sizeof(outPage), 24u, outSubstep);

    uint32_t bseq[4]{};
    uint32_t bstep[4]{};
    uint32_t col[4]{};
    float posX[4]{};
    for (uint32_t i = 0u; i < 4u; ++i) {
        ok = ok && LoadF32(outPage, sizeof(outPage), 64u + static_cast<size_t>(i) * 8u, posX[i]);
        ok = ok && LoadU32(outPage, sizeof(outPage), 64u + kCap * 24u + static_cast<size_t>(i) * 8u, bseq[i]);
        ok = ok && LoadU32(outPage, sizeof(outPage), 64u + kCap * 48u + static_cast<size_t>(i) * 4u, col[i]);
        ok = ok && LoadU32(outPage, sizeof(outPage), 64u + kCap * 52u + static_cast<size_t>(i) * 8u, bstep[i]);
    }

    const bool prefixOk = (outPrefix[0] == 0u && outPrefix[1] == 1u && outPrefix[2] == 1u && outPrefix[3] == 2u &&
                           outBlock[0] == 2u);
    const bool headerOk = (outAlive == 4u && outCap == 4u && outNextSeq == 6u && outDropped == 1u && outSubstep == 11u);
    const bool seqOk = (bseq[0] == 0u && bseq[1] == 2u && bseq[2] == 4u && bseq[3] == 5u);
    const bool stepOk = (bstep[0] == 5u && bstep[1] == 5u && bstep[2] == 11u && bstep[3] == 11u);
    const bool colOk = (col[0] == 0xAA000000u && col[1] == 0xAA000002u && col[2] == 0xBB000000u && col[3] == 0xBB000001u);
    const bool posOk = (posX[0] == 100.0f && posX[1] == 102.0f && posX[2] == 500.0f && posX[3] == 501.0f);
    const bool indOk = (outIndirect.indexCount == 6u && outIndirect.instanceCount == 2u && outIndirect.firstIndex == 0u &&
                        outIndirect.vertexOffset == 0 && outIndirect.firstInstance == 0u);
    ok = ok && prefixOk && headerOk && seqOk && stepOk && colOk && posOk && indOk;

    const uint64_t gpuNs = nova_vk_compute_last_gpu_ns(ctx);
    printf("P19_COMPACT status=%s prefix=[%u,%u,%u,%u] surviving=%u alive=%u cap=%u nextSeq=%u dropped=%u substep=%u "
           "birthSeq=[%u,%u,%u,%u] birthStep=[%u,%u,%u,%u] colors=[0x%08X,0x%08X,0x%08X,0x%08X] "
           "indirect=(idx=%u,inst=%u) gpu_us=%.3f\n",
           ok ? "PASS" : "FAIL",
           static_cast<unsigned int>(outPrefix[0]), static_cast<unsigned int>(outPrefix[1]),
           static_cast<unsigned int>(outPrefix[2]), static_cast<unsigned int>(outPrefix[3]),
           static_cast<unsigned int>(outBlock[0]), static_cast<unsigned int>(outAlive),
           static_cast<unsigned int>(outCap), static_cast<unsigned int>(outNextSeq),
           static_cast<unsigned int>(outDropped), static_cast<unsigned int>(outSubstep),
           static_cast<unsigned int>(bseq[0]), static_cast<unsigned int>(bseq[1]),
           static_cast<unsigned int>(bseq[2]), static_cast<unsigned int>(bseq[3]),
           static_cast<unsigned int>(bstep[0]), static_cast<unsigned int>(bstep[1]),
           static_cast<unsigned int>(bstep[2]), static_cast<unsigned int>(bstep[3]),
           static_cast<unsigned int>(col[0]), static_cast<unsigned int>(col[1]),
           static_cast<unsigned int>(col[2]), static_cast<unsigned int>(col[3]),
           static_cast<unsigned int>(outIndirect.indexCount), static_cast<unsigned int>(outIndirect.instanceCount),
           static_cast<double>(gpuNs) / 1000.0);

    DestroyBufferIfValid(ctx, bSpawnReqs);
    DestroyBufferIfValid(ctx, bIndirectArgs);
    DestroyBufferIfValid(ctx, bBlockSums);
    DestroyBufferIfValid(ctx, bPrefixSums);
    DestroyBufferIfValid(ctx, bAliveFlags);
    DestroyBufferIfValid(ctx, bWritePage);
    DestroyBufferIfValid(ctx, bReadPage);
    DestroyBufferIfValid(ctx, bSim);
    DestroyPipelineIfValid(ctx, pIndirect);
    DestroyPipelineIfValid(ctx, pEmit);
    DestroyPipelineIfValid(ctx, pCompact);
    DestroyPipelineIfValid(ctx, pScan);
    return ok;
}

// --- Test 3: Live TD-021 Hardware Benchmark ---
[[nodiscard]] uint32_t ExpectedAlu(uint32_t inputWord, uint32_t frameTag, uint32_t iterations) noexcept {
    const uint32_t v = inputWord ^ (frameTag * 0x9e3779b9u);
    uint32_t acc = v;
    for (uint32_t it = 0u; it < iterations; ++it) {
        acc = (acc * 1664525u + 1013904223u) ^ (acc >> 13u);
        acc = (acc ^ v) + it * 2654435761u;
    }
    return acc;
}

[[nodiscard]] bool VerifySamples(void* ctx, uint32_t outBuf, uint64_t outOffset, uint32_t seedTag, uint32_t frameTag,
                                 uint32_t elementCount, uint32_t iterations) noexcept {
    if (ctx == nullptr || outBuf == 0u || elementCount < 128u) {
        return false;
    }
    const uint32_t sampleIdx[5] = {0u, 1u, 127u, elementCount / 2u, elementCount - 1u};
    for (uint32_t s = 0u; s < 5u; ++s) {
        const uint32_t idx = sampleIdx[s];
        const uint64_t byteOff = static_cast<uint64_t>(idx) * sizeof(uint32_t);
        if (byteOff > UINT64_MAX - outOffset) {
            return false;
        }
        uint32_t got = 0u;
        if (nova_vk_compute_read_buffer(ctx, outBuf, outOffset + byteOff, &got, sizeof(got)) == 0) {
            return false;
        }
        const uint32_t inWord = seedTag * 0x10001u + idx;
        const uint32_t want = ExpectedAlu(inWord, frameTag, iterations);
        if (got != want) {
            fprintf(stderr, "CORRUPTION idx=%u got=0x%08X want=0x%08X (seed=%u tag=%u)\n",
                    static_cast<unsigned int>(idx), static_cast<unsigned int>(got), static_cast<unsigned int>(want),
                    static_cast<unsigned int>(seedTag), static_cast<unsigned int>(frameTag));
            return false;
        }
    }
    return true;
}

void FillPayload(uint32_t* dst, uint32_t count, uint32_t seedTag) noexcept {
    if (dst == nullptr) {
        return;
    }
    for (uint32_t i = 0u; i < count; ++i) {
        dst[i] = seedTag * 0x10001u + i;
    }
}

[[nodiscard]] bool RunTd021Bench(void* ctx, const char* spvDir) noexcept {
    if (ctx == nullptr || spvDir == nullptr) {
        return false;
    }
    uint32_t wc = 0u;
    uint32_t* words = LoadSpirvFile(spvDir, "td021_heavy_alu.spv", wc);
    if (words == nullptr) {
        return false;
    }
    const VkComputeBindingSpec specs[3] = {
        {0u, 1u}, // uParams UBO
        {1u, 0u}, // bInput SSBO
        {2u, 0u}, // bOutput SSBO
    };
    const uint32_t pipe = nova_vk_compute_create_pipeline(ctx, words, wc, "main", specs, 3u);
    free(words);
    if (pipe == 0u) {
        fprintf(stderr, "FAIL TD021_BENCH: create pipeline failed\n");
        return false;
    }

    constexpr uint32_t kElements = 16384u; // 64 KiB
    constexpr uint64_t kSliceBytes = static_cast<uint64_t>(kElements) * sizeof(uint32_t);
    constexpr uint32_t kGroupsX = kElements / 64u; // 256 workgroups
    constexpr uint32_t kIterations = 768u;
    constexpr uint32_t kWarmup = 4u;
    constexpr uint32_t kRounds = 3u;
    constexpr uint32_t kFramesPerRound = 40u;
    constexpr uint32_t kTotalSamples = kRounds * kFramesPerRound; // 120 timed frames per mode

    static_assert(kElements >= 128u && (kElements % 64u) == 0u, "TD-021 element count must be a multiple of 64 >= 128");
    static_assert(kSliceBytes <= UINT64_MAX / 3u, "TD-021 ring buffer size overflow");
    static_assert(static_cast<size_t>(kTotalSamples) <= SIZE_MAX / sizeof(uint64_t), "sample allocation overflow");

    auto* hostPayload = static_cast<uint32_t*>(malloc(static_cast<size_t>(kSliceBytes)));
    auto* waitSamples = static_cast<uint64_t*>(malloc(static_cast<size_t>(kTotalSamples) * sizeof(uint64_t)));
    auto* wallSamples = static_cast<uint64_t*>(malloc(static_cast<size_t>(kTotalSamples) * sizeof(uint64_t)));
    auto* gpuSamples = static_cast<uint64_t*>(malloc(static_cast<size_t>(kTotalSamples) * sizeof(uint64_t)));
    if (hostPayload == nullptr || waitSamples == nullptr || wallSamples == nullptr || gpuSamples == nullptr) {
        free(hostPayload);
        free(waitSamples);
        free(wallSamples);
        free(gpuSamples);
        DestroyPipelineIfValid(ctx, pipe);
        return false;
    }

    uint32_t uBuf[3]{};
    uint32_t inBuf[3]{};
    uint32_t outBuf[3]{};
    bool buffersOk = true;
    for (uint32_t i = 0u; i < 3u; ++i) {
        uBuf[i] = nova_vk_compute_create_buffer(ctx, 16u);
        inBuf[i] = nova_vk_compute_create_buffer(ctx, kSliceBytes);
        outBuf[i] = nova_vk_compute_create_buffer(ctx, kSliceBytes);
        if (uBuf[i] == 0u || inBuf[i] == 0u || outBuf[i] == 0u) {
            buffersOk = false;
        }
    }
    const uint32_t ringBuf = nova_vk_compute_create_buffer(ctx, kSliceBytes * 3u);
    if (ringBuf == 0u) {
        buffersOk = false;
    }

    if (!buffersOk) {
        fprintf(stderr, "FAIL TD021_BENCH: create buffers failed\n");
        DestroyBufferIfValid(ctx, ringBuf);
        for (uint32_t i = 0u; i < 3u; ++i) {
            DestroyBufferIfValid(ctx, outBuf[i]);
            DestroyBufferIfValid(ctx, inBuf[i]);
            DestroyBufferIfValid(ctx, uBuf[i]);
        }
        free(gpuSamples);
        free(wallSamples);
        free(waitSamples);
        free(hostPayload);
        DestroyPipelineIfValid(ctx, pipe);
        return false;
    }

    bool allOk = true;

    // Modes 0..3:
    // 0: global_wait_idle_buf   (usePerResourceSync=0, 3 independent 64 KiB buffers)
    // 1: td021_per_res_idle_buf (usePerResourceSync=1, 3 independent 64 KiB buffers)
    // 2: td021_disjoint_ring    (usePerResourceSync=1, 1x 192 KiB ring, 3 disjoint 64 KiB slices)
    // 3: td021_overlap_hazard   (usePerResourceSync=1, 1x 64 KiB buffer, immediate overlapping write)
    const char* modeNames[4] = {
        "global_wait_idle_buf",
        "td021_per_res_idle_buf",
        "td021_disjoint_ring",
        "td021_overlap_hazard",
    };

    for (uint32_t mode = 0u; mode < 4u; ++mode) {
        const int perRes = (mode == 0u) ? 0 : 1;
        uint32_t sampleCount = 0u;
        uint32_t gpuCount = 0u;
        uint32_t blockingWaits = 0u;
        uint32_t polledDones = 0u;
        uint32_t corruptions = 0u;
        bool modeRunOk = true;

        // Seed slot 0 before starting.
        uint32_t seedCounter = 100u + mode * 1000u;
        uint32_t inSeed[3] = {0u, 0u, 0u};
        uint32_t outExpectedSeed[3] = {0u, 0u, 0u};
        uint32_t outExpectedTag[3] = {0u, 0u, 0u};
        uint64_t outSubmit[3] = {0u, 0u, 0u};

        for (uint32_t r = 0u; r < kRounds; ++r) {
            if (nova_vk_compute_wait_idle(ctx) == 0) {
                modeRunOk = false;
                break;
            }
            outSubmit[0] = outSubmit[1] = outSubmit[2] = 0u;
            FillPayload(hostPayload, kElements, ++seedCounter);
            inSeed[0] = seedCounter;
            const int seedWriteOk = (mode == 2u)
                                        ? nova_vk_compute_write_buffer(ctx, ringBuf, 0u, hostPayload, kSliceBytes, 1,
                                                                       nullptr)
                                        : nova_vk_compute_write_buffer(ctx, inBuf[0], 0u, hostPayload, kSliceBytes, 1,
                                                                       nullptr);
            if (seedWriteOk == 0) {
                modeRunOk = false;
                break;
            }

            const uint32_t totalIters = kWarmup + kFramesPerRound;
            for (uint32_t f = 0u; f < totalIters; ++f) {
                const uint32_t curSlot = (mode == 3u) ? 0u : (f % 3u);
                const uint32_t nextSlot = (mode == 3u) ? 0u : ((f + 1u) % 3u);
                const uint32_t frameTag = seedCounter * 7u + f + 1u;

                // Before reusing outBuf[oSlot], if an older submit wrote it (and has retired), verify its checksum!
                const uint32_t uSlot = f % 3u;
                const uint32_t oSlot = f % 3u;
                if (outSubmit[oSlot] != 0u) {
                    if (nova_vk_compute_wait(ctx, outSubmit[oSlot]) == 0) {
                        modeRunOk = false;
                    }
                    if (!VerifySamples(ctx, outBuf[oSlot], 0u, outExpectedSeed[oSlot], outExpectedTag[oSlot], kElements,
                                       kIterations)) {
                        ++corruptions;
                    }
                    outSubmit[oSlot] = 0u;
                }

                const uint32_t params[4] = {kElements, kIterations, frameTag, 0u};
                if (nova_vk_compute_write_buffer(ctx, uBuf[uSlot], 0u, params, sizeof(params), 1, nullptr) == 0) {
                    modeRunOk = false;
                    break;
                }

                const uint32_t srcBuf = (mode == 2u) ? ringBuf : inBuf[curSlot];
                const uint64_t srcOff = (mode == 2u) ? (static_cast<uint64_t>(curSlot) * kSliceBytes) : 0u;
                const VkComputeBufferBindArg bindArgs[3] = {
                    {0u, uBuf[uSlot], 0u, sizeof(params), 0u, 1u},
                    {1u, srcBuf, srcOff, kSliceBytes, 0u, 0u},
                    {2u, outBuf[oSlot], 0u, kSliceBytes, 1u, 0u},
                };
                const VkComputeDispatchStep step = {pipe, kGroupsX, 1u, 1u, 3u, bindArgs};
                const uint64_t sub = nova_vk_compute_submit_chain(ctx, &step, 1u);
                if (sub == 0u) {
                    modeRunOk = false;
                    break;
                }
                outSubmit[oSlot] = sub;
                outExpectedTag[oSlot] = frameTag;
                outExpectedSeed[oSlot] = inSeed[curSlot];

                // Immediately write the NEXT frame's input payload while `sub` is in-flight.
                const uint32_t nextSeed = ++seedCounter;
                FillPayload(hostPayload, kElements, nextSeed);
                const uint32_t dstBuf = (mode == 2u) ? ringBuf : inBuf[nextSlot];
                const uint64_t dstOff = (mode == 2u) ? (static_cast<uint64_t>(nextSlot) * kSliceBytes) : 0u;

                VkComputeWriteSyncMetrics m{};
                const uint64_t t0 = NowNs();
                const int wOk = nova_vk_compute_write_buffer(ctx, dstBuf, dstOff, hostPayload, kSliceBytes, perRes, &m);
                const uint64_t t1 = NowNs();
                if (wOk == 0) {
                    modeRunOk = false;
                    break;
                }
                inSeed[nextSlot] = nextSeed;

                if (f >= kWarmup && sampleCount < kTotalSamples) {
                    waitSamples[sampleCount] = m.waitNs;
                    wallSamples[sampleCount] = t1 >= t0 ? (t1 - t0) : 0u;
                    ++sampleCount;
                    blockingWaits += m.didBlockingWait;
                    polledDones += m.polledCompleted;
                    const uint64_t gpuNs = nova_vk_compute_last_gpu_ns(ctx);
                    if (gpuNs > 0u && gpuCount < kTotalSamples) {
                        gpuSamples[gpuCount++] = gpuNs;
                    }
                }
            }

            // Drain and verify all remaining in-flight outputs for this round.
            if (nova_vk_compute_wait_idle(ctx) == 0) {
                modeRunOk = false;
            }
            for (uint32_t s = 0u; s < 3u; ++s) {
                if (outSubmit[s] != 0u) {
                    if (!VerifySamples(ctx, outBuf[s], 0u, outExpectedSeed[s], outExpectedTag[s], kElements,
                                       kIterations)) {
                        ++corruptions;
                    }
                    outSubmit[s] = 0u;
                }
            }
        }

        const LatencyStats waitSt = ComputeStats(waitSamples, sampleCount);
        const LatencyStats wallSt = ComputeStats(wallSamples, sampleCount);
        const LatencyStats gpuSt = ComputeStats(gpuSamples, gpuCount);

        bool modeOk = (modeRunOk && corruptions == 0u && sampleCount == kTotalSamples);
        if (mode == 0u) {
            modeOk = modeOk && (blockingWaits == kTotalSamples);
        } else if (mode == 1u || mode == 2u) {
            modeOk = modeOk && (blockingWaits == 0u);
        } else if (mode == 3u) {
            modeOk = modeOk && ((blockingWaits + polledDones) == kTotalSamples);
        }
        allOk = allOk && modeOk;

        printf("TD021_LIVE_BENCH mode=%s status=%s rounds=%u frames=%u blocking_waits=%u polled_done=%u corruptions=%u "
               "wait_us(p50=%.1f,p95=%.1f,p99=%.1f,max=%.1f,mean=%.1f) "
               "wall_us(p50=%.1f,p95=%.1f,p99=%.1f,max=%.1f,mean=%.1f) "
               "gpu_ts_samples=%u gpu_us(p50=%.1f,p95=%.1f,max=%.1f)\n",
               modeNames[mode], modeOk ? "PASS" : "FAIL", static_cast<unsigned int>(kRounds),
               static_cast<unsigned int>(sampleCount), static_cast<unsigned int>(blockingWaits),
               static_cast<unsigned int>(polledDones), static_cast<unsigned int>(corruptions),
               waitSt.p50Us, waitSt.p95Us, waitSt.p99Us, waitSt.maxUs, waitSt.meanUs, wallSt.p50Us, wallSt.p95Us,
               wallSt.p99Us, wallSt.maxUs, wallSt.meanUs, static_cast<unsigned int>(gpuCount), gpuSt.p50Us,
               gpuSt.p95Us, gpuSt.maxUs);
    }

    (void)nova_vk_compute_wait_idle(ctx);
    DestroyBufferIfValid(ctx, ringBuf);
    for (uint32_t i = 0u; i < 3u; ++i) {
        DestroyBufferIfValid(ctx, outBuf[i]);
        DestroyBufferIfValid(ctx, inBuf[i]);
        DestroyBufferIfValid(ctx, uBuf[i]);
    }
    free(gpuSamples);
    free(wallSamples);
    free(waitSamples);
    free(hostPayload);
    DestroyPipelineIfValid(ctx, pipe);
    return allOk;
}

} // namespace

int main(int argc, char** argv) {
    const char* spvDir = (argc > 1 && argv != nullptr && argv[1] != nullptr && argv[1][0] != '\0') ? argv[1] : ".";
    VkComputeDeviceInfo info{};
    void* ctx = nova_vk_compute_create(&info);
    if (ctx == nullptr) {
        fprintf(stderr, "FATAL: nova_vk_compute_create failed\n");
        return 1;
    }
    info.deviceName[sizeof(info.deviceName) - 1u] = '\0';

    const uint32_t apiMaj = (info.apiVersion >> 22u) & 0x7Fu;
    const uint32_t apiMin = (info.apiVersion >> 12u) & 0x3FFu;
    const uint32_t apiPatch = info.apiVersion & 0xFFFu;
    printf("VK_DEVICE name=\"%s\" api=%u.%u.%u driver=0x%08X vendor=0x%04X device=0x%04X queueFamily=%u "
           "nonCoherentAtom=%llu maxWgX=%u maxWgInv=%u maxShared=%u tsValidBits=%u tsPeriodNs=%.3f\n",
           info.deviceName, static_cast<unsigned int>(apiMaj), static_cast<unsigned int>(apiMin),
           static_cast<unsigned int>(apiPatch), static_cast<unsigned int>(info.driverVersion),
           static_cast<unsigned int>(info.vendorId), static_cast<unsigned int>(info.deviceId),
           static_cast<unsigned int>(info.computeQueueFamily),
           static_cast<unsigned long long>(info.nonCoherentAtomSize),
           static_cast<unsigned int>(info.maxWorkGroupCountX),
           static_cast<unsigned int>(info.maxWorkGroupInvocations),
           static_cast<unsigned int>(info.maxSharedMemoryBytes),
           static_cast<unsigned int>(info.timestampValidBits),
           static_cast<double>(info.timestampPeriodNs));

    const bool t1 = RunSentinel65Test(ctx, spvDir);
    const bool t2 = RunP19CompactionTest(ctx, spvDir);
    const bool t3 = RunTd021Bench(ctx, spvDir);

    (void)nova_vk_compute_wait_idle(ctx);
    nova_vk_compute_destroy(ctx);
    const bool allPass = t1 && t2 && t3;
    printf("VK_COMPUTE_DEVICE_PROBE result=%s sentinel65=%s p19_compact=%s td021_bench=%s\n",
           allPass ? "PASS" : "FAIL", t1 ? "PASS" : "FAIL", t2 ? "PASS" : "FAIL", t3 ? "PASS" : "FAIL");
    return allPass ? 0 : 2;
}
