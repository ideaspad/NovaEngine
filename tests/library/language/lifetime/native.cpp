#include <nova/language_host.hpp>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

namespace {
using namespace nova;

constexpr uint32_t kWarmup = 2000;
constexpr uint32_t kSamples = 10000;
constexpr uint32_t kMaxPairs = 256;
constexpr uint32_t kSizes[] = {0, 1, 2, kMaxPairs};
constexpr uint32_t kPairBytes = 2 * sizeof(uint32_t);
constexpr uint32_t kGuard = 0xa5a5a5a5;
constexpr uint32_t kPattern[] = {7, 2, 9, 4};
enum class Mode { Clock, Scalar, Batch };

struct Sample {
    uint64_t ticks;
    uint32_t calls;
    uint32_t required;
    uint32_t written;
    uint32_t verified;
};

struct Group {
    Mode mode;
    uint32_t pairs;
    Sample samples[kSamples];
};

// No file writes during the frame. Raw samples stay off the stack.
Group groups[1 + 2 * (sizeof(kSizes) / sizeof(kSizes[0]))];

struct Buffers {
    uint32_t input[2 * kMaxPairs + 4];
    uint32_t output[2 * kMaxPairs + 4];
};

struct Host {
    const NovaLangApi* api = nullptr;
    NovaLangScope session{};
    uint32_t round = 0;
};

bool VmLoaded() noexcept {
    return GetModuleHandleW(L"hostfxr.dll") || GetModuleHandleW(L"hostpolicy.dll") ||
           GetModuleHandleW(L"coreclr.dll") || GetModuleHandleW(L"clr.dll") ||
           GetModuleHandleW(L"clrjit.dll") || GetModuleHandleW(L"mscoree.dll");
}

bool IsLive(void*, uint32_t slot, uint32_t generation) noexcept {
    return (slot == 7 && generation == 2) || (slot == 9 && generation == 4);
}

bool Recover(const NovaLangApi& api, const NovaLangScope& frame) noexcept {
    uint32_t input[] = {7, 2, 9, 3};
    uint32_t output[8];
    memset(output, 0xa5, sizeof(output));
    NovaLangBatch batch{NOVA_LANG_VERSION, sizeof(NovaLangBatch), frame.id, frame.generation,
                        2, kPairBytes, sizeof(input), kPairBytes, input, output + 2};
    NovaLangResult result{};
    const uint32_t stale = api.batch(&frame, &batch, &result);
    if (stale != NOVA_LANG_STALE || result.status != stale || result.requiredBytes || result.writtenCount) {
        return false;
    }
    for (uint32_t word : output) {
        if (word != kGuard) {
            return false;
        }
    }
    input[3] = 4;
    const uint32_t capacity = api.batch(&frame, &batch, &result);
    if (capacity != NOVA_LANG_CAPACITY || result.status != capacity || result.requiredBytes != sizeof(input) ||
        result.writtenCount) {
        return false;
    }
    for (uint32_t word : output) {
        if (word != kGuard) {
            return false;
        }
    }
    batch.capacityBytes = result.requiredBytes;
    if (api.batch(&frame, &batch, &result) != NOVA_LANG_OK || result.status != NOVA_LANG_OK ||
        result.writtenCount != 2 || result.requiredBytes != sizeof(input) ||
        memcmp(output + 2, kPattern, sizeof(kPattern)) || output[0] != kGuard || output[1] != kGuard ||
        output[6] != kGuard || output[7] != kGuard) {
        return false;
    }
    printf("V04 stale=%u capacity=%u required=%u written=%u bytes=%u guard=1\n",
           stale, capacity, batch.capacityBytes, result.writtenCount, result.requiredBytes);
    return fflush(stdout) == 0;
}

bool Call(const NovaLangApi& api, const NovaLangScope& frame, Buffers& buffers,
          uint32_t first, uint32_t count, Sample& sum) noexcept {
    const uint32_t offset = 2 + 2 * first;
    const uint32_t bytes = count * kPairBytes;
    const NovaLangBatch batch{NOVA_LANG_VERSION, sizeof(NovaLangBatch), frame.id, frame.generation,
                              count, kPairBytes, bytes, bytes, count ? buffers.input + offset : nullptr,
                              count ? buffers.output + offset : nullptr};
    NovaLangResult result{};
    const uint32_t status = api.batch(&frame, &batch, &result);
    ++sum.calls;
    sum.required += result.requiredBytes;
    sum.written += result.writtenCount;
    return status == NOVA_LANG_OK && result.status == status &&
           result.requiredBytes == bytes && result.writtenCount == count;
}

bool Measure(const NovaLangApi& api, const NovaLangScope& frame, Buffers& buffers,
             Mode mode, uint32_t pairs, Sample& out) noexcept {
    out = {};
    LARGE_INTEGER begin{}, end{};
    if (mode == Mode::Clock) {
        const BOOL started = QueryPerformanceCounter(&begin);
        const BOOL stopped = QueryPerformanceCounter(&end);
        if (!started || !stopped) {
            return false;
        }
    } else {
        const uint32_t bytes = pairs * kPairBytes;
        memset(buffers.output, 0xa5, bytes + 2 * kPairBytes);
        if (!QueryPerformanceCounter(&begin)) {
            return false;
        }
        if (mode == Mode::Scalar && pairs) {
            for (uint32_t i = 0; i < pairs; ++i) {
                if (!Call(api, frame, buffers, i, 1, out)) {
                    return false;
                }
            }
        } else if (!Call(api, frame, buffers, 0, pairs, out)) {
            return false;
        }
        if (!QueryPerformanceCounter(&end)) {
            return false;
        }

        const uint32_t tail = 2 + 2 * pairs;
        if (out.calls != (mode == Mode::Scalar && pairs ? pairs : 1) || out.required != bytes ||
            out.written != pairs || buffers.input[0] != kGuard || buffers.input[1] != kGuard ||
            buffers.output[0] != kGuard || buffers.output[1] != kGuard ||
            buffers.input[tail] != kGuard || buffers.input[tail + 1] != kGuard ||
            buffers.output[tail] != kGuard || buffers.output[tail + 1] != kGuard) {
            return false;
        }
        const auto* expected = reinterpret_cast<const unsigned char*>(kPattern);
        const auto* source = reinterpret_cast<const unsigned char*>(buffers.input + 2);
        const auto* target = reinterpret_cast<const unsigned char*>(buffers.output + 2);
        for (uint32_t i = 0; i < bytes; ++i) {
            if (source[i] != expected[i % sizeof(kPattern)] || target[i] != source[i]) {
                return false;
            }
            ++out.verified;
        }
    }
    if (begin.QuadPart < 0 || end.QuadPart < begin.QuadPart) {
        return false;
    }
    out.ticks = static_cast<uint64_t>(end.QuadPart - begin.QuadPart);
    return true;
}

bool Collect(const Host& host, const NovaLangScope& frame) noexcept {
    if (VmLoaded() || !Recover(*host.api, frame)) {
        return false;
    }
    groups[0].mode = Mode::Clock;
    uint32_t index = 1;
    for (uint32_t count : kSizes) {
        groups[index].pairs = count;
        groups[index++].mode = host.round % 2 ? Mode::Scalar : Mode::Batch;
        groups[index].pairs = count;
        groups[index++].mode = host.round % 2 ? Mode::Batch : Mode::Scalar;
    }
    Buffers buffers{};
    for (Group& group : groups) {
        memset(buffers.input, 0xa5, sizeof(buffers.input));
        for (uint32_t i = 0; i < 2 * group.pairs; ++i) {
            buffers.input[i + 2] = kPattern[i % 4];
        }
        Sample warm{};
        for (uint32_t i = 0; i < kWarmup; ++i) {
            if (!Measure(*host.api, frame, buffers, group.mode, group.pairs, warm)) {
                return false;
            }
        }
        for (Sample& sample : group.samples) {
            if (!Measure(*host.api, frame, buffers, group.mode, group.pairs, sample)) {
                return false;
            }
        }
    }
    return !VmLoaded();
}

Status Game(void* context, const FrameView& view) noexcept {
    const auto& host = *static_cast<const Host*>(context);
    NovaLangScope frame{};
    if (language::EnterFrame(host.session, view, frame) != NOVA_LANG_OK) {
        return Status::Failed;
    }
    const bool measured = Collect(host, frame);
    const uint32_t left = language::LeaveFrame(frame);
    return measured && left == NOVA_LANG_OK ? Status::Ok : Status::Failed;
}

bool Run(Host& host) noexcept {
    uint32_t words[NOVA_LANG_WORD_COUNT]{};
    uint32_t bad = 0;
    if (NovaLangLayout(words, NOVA_LANG_WORD_COUNT) != NOVA_LANG_WORD_COUNT ||
        NovaLangBind(words, NOVA_LANG_WORD_COUNT, &host.api, &bad) != NOVA_LANG_OK || !host.api) {
        return false;
    }
    RuntimeToken runtime{};
    const RuntimeConfig config{};
    if (CreateRuntime(kRuntimeVersion, sizeof(config), &config, runtime) != Status::Ok) {
        return false;
    }
    const language::HostHooks hooks{nullptr, IsLive, nullptr, nullptr};
    bool ok = Start(runtime) == Status::Ok &&
              language::Attach(runtime, host.api, hooks, host.session) == NOVA_LANG_OK;
    if (ok) {
        FrameReport report{};
        ok = RunHeadlessFrame(runtime, {100, true}, {&host, Game}, report) == Status::Ok &&
             report.entered && report.closed && !report.submitted && report.firstError == Status::Ok;
        const uint32_t quiet = language::Quiesce(host.session);
        const uint32_t detached = language::Detach(host.session);
        ok = ok && quiet == NOVA_LANG_OK && detached == NOVA_LANG_OK && !host.session.registration;
    }
    RuntimeInfo info{};
    if (QueryRuntime(runtime, info) != Status::Ok ||
        (!info.stopRequested && RequestStop(runtime) != Status::Ok) || Pump(runtime) != Status::Ok ||
        QueryRuntime(runtime, info) != Status::Ok || info.state != RuntimeState::Stopped) {
        return false;
    }
    return Release(runtime) == Status::Ok && QueryRuntime(runtime, info) == Status::Stale && ok;
}

bool WriteCsv(FILE* samples, FILE* totals, uint64_t frequency) noexcept {
    if (fprintf(samples, "mode,pairs,index,ticks,calls,required,written,verifiedBytes\n") < 0 ||
        fprintf(totals, "mode,pairs,frequency,warmup,samples,calls,crossings,records,payloadBytes,"
                        "allocatedBytes,gc0,gc1,gc2\n") < 0) {
        return false;
    }
    for (const Group& group : groups) {
        const char* mode = group.mode == Mode::Clock ? "clock" : group.mode == Mode::Scalar ? "scalar" : "batch";
        uint64_t calls = 0, records = 0, payload = 0;
        for (uint32_t i = 0; i < kSamples; ++i) {
            const Sample& row = group.samples[i];
            calls += row.calls;
            records += row.written;
            payload += row.verified;
            if (fprintf(samples, "%s,%u,%u,%llu,%u,%u,%u,%u\n", mode, group.pairs, i, row.ticks,
                        row.calls, row.required, row.written, row.verified) < 0) {
                return false;
            }
        }
        // The installed libraries expose no dynamic allocation counter. Report static buffers separately.
        if (fprintf(totals, "%s,%u,%llu,%u,%u,%llu,0,%llu,%llu,NA,NA,NA,NA\n", mode, group.pairs,
                    frequency, kWarmup, kSamples, calls, records, payload) < 0) {
            return false;
        }
    }
    return true;
}

bool Save(const wchar_t* directory, uint64_t frequency) noexcept {
    wchar_t path[32768];
    FILE* samples = nullptr;
    FILE* totals = nullptr;
    if (swprintf_s(path, L"%ls\\samples.csv", directory) < 0 || _wfopen_s(&samples, path, L"wbx")) {
        return false;
    }
    const bool opened = swprintf_s(path, L"%ls\\groups.csv", directory) >= 0 &&
                        _wfopen_s(&totals, path, L"wbx") == 0;
    const bool saved = opened && WriteCsv(samples, totals, frequency);
    const bool closed = opened && fclose(totals) == 0;
    return fclose(samples) == 0 && closed && saved;
}
} // namespace

int main(int argc, char**) {
    const bool before = VmLoaded();
    wchar_t directory[32768]{};
    wchar_t round[3]{};
    const DWORD length = GetEnvironmentVariableW(L"NOVA_LIFETIME_DIR", directory, 32768);
    LARGE_INTEGER frequency{};
    if (argc != 1 || before || length < 3 || length > 32750 ||
        GetEnvironmentVariableW(L"NOVA_LIFETIME_ROUND", round, 3) != 1 || round[0] < L'1' || round[0] > L'3' ||
        !QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) {
        fprintf(stderr, "Native control requires an output directory, round 1..3, QPC and no VM.\n");
        return 1;
    }
    Host host{};
    host.round = static_cast<uint32_t>(round[0] - L'0');
    if (!Run(host)) {
        fprintf(stderr, "Native binding, frame measurement or shutdown failed.\n");
        return 2;
    }
    if (!Save(directory, static_cast<uint64_t>(frequency.QuadPart))) {
        fprintf(stderr, "Could not create both CSV files in the fresh output directory.\n");
        return 3;
    }
    const bool after = VmLoaded();
    printf("NBUFFERS groupsBytes=%zu ioBytes=%zu\n", sizeof(groups), sizeof(Buffers));
    fflush(stdout);
    printf("NFINAL pid=%lu round=%u vmBefore=%u vmAfter=%u released=1 errors=%u\n",
           GetCurrentProcessId(), host.round, before ? 1u : 0u, after ? 1u : 0u, after ? 1u : 0u);
    return fflush(stdout) == 0 && !after ? 0 : 4;
}
