// Test-only VM with a single typed host operation. Isolated from gameplay modules.
#include "../dascript_runtime_lease.hpp"
#include <daScript/daScript.h>
#include <nova_embedded_builtin_das.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#else
#include <windows.h>
#endif

namespace {
using Update = int32_t (*)(int32_t, int32_t, bool) noexcept;
constexpr int32_t kMaxMeasureCount = 60000;
constexpr size_t kMaxChannelNameLen = 64u;

bool g_batch = false;
Update g_update = nullptr;

struct CallbackGuard final {
    explicit CallbackGuard(Update update) noexcept {
        g_update = update;
        g_batch = false;
    }
    ~CallbackGuard() noexcept {
        g_update = nullptr;
        g_batch = false;
    }
    CallbackGuard(const CallbackGuard&) = delete;
    CallbackGuard& operator=(const CallbackGuard&) = delete;
};

bool IsValidChannelName(const char* channel) noexcept {
    if (channel == nullptr || channel[0] == '\0') {
        return false;
    }
    size_t len = 0u;
    while (channel[len] != '\0') {
        const unsigned char c = static_cast<unsigned char>(channel[len]);
        if (len >= kMaxChannelNameLen || c < 0x21u || c > 0x7Eu) {
            return false;
        }
        ++len;
    }
    return true;
}

int32_t Advance(int32_t index, int32_t delta) {
    if (g_update == nullptr || index < 0) {
        return -1;
    }
    return g_update(index, delta, g_batch);
}

class Module_E02 final : public das::Module {
public:
    Module_E02() : das::Module("nova_e02") {
        das::ModuleLibrary lib(this);
        lib.addBuiltInModule();
        das::addExtern<DAS_BIND_FUN(Advance)>(*this, lib, "advance", das::SideEffects::modifyExternal, "Advance");
    }
};

double Microseconds() noexcept {
#if defined(__EMSCRIPTEN__)
    return emscripten_get_now() * 1000.0;
#else
    LARGE_INTEGER frequency{};
    LARGE_INTEGER tick{};
    if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0 || !QueryPerformanceCounter(&tick)) {
        return 0.0;
    }
    return static_cast<double>(tick.QuadPart) * 1.0e6 / static_cast<double>(frequency.QuadPart);
#endif
}

constexpr char kSource[] = R"(options gen2
require nova_e02
[export]
def step(first : int; count : int) : int {
    var total = 0
    for (i in range(first, first + count)) {
        total += advance(i, 3)
    }
    return total
}
)";
} // namespace
REGISTER_MODULE(Module_E02);

namespace {
void InitE02Core() {
    das::setDasRoot(".");
    NEED_MODULE(Module_BuiltIn);
    NEED_FUSION;
}
void RegisterE02Module() {
    if (das::Module::require("nova_e02") == nullptr) {
        NEED_MODULE(Module_E02);
    }
}
void FinalizeE02Init() {
    das::Module::Initialize();
}
void ShutdownE02Modules() {
    try {
        das::Module::Shutdown();
    } catch (...) {
    }
}
} // namespace

// Both consumers supply a pre-reserved, dense pool in stable order. Setup and row validation
// are outside timed regions. Each step crosses script -> host N times, even for a batch.
bool MeasureE02(int32_t n, const char* channel, Update update, bool (*verify)(int32_t) noexcept) noexcept {
    if (n <= 0 || n > kMaxMeasureCount || !IsValidChannelName(channel) || update == nullptr || verify == nullptr) {
        return false;
    }
    constexpr int kSamples = 9;
    constexpr int kSteps = 8;
    bool success = false;
    try {
        nova::dascript::DasRuntimeLease lease(&InitE02Core, &RegisterE02Module, &FinalizeE02Init, &ShutdownE02Modules);
        if (!lease.IsActive()) {
            return false;
        }
        das::ModuleGroup group;
        auto access = das::make_smart<das::FileAccess>();
        char path[512]{};
        const int written = snprintf(path, sizeof(path), "%s/daslib/builtin.das", das::getDasRoot().c_str());
        if (written <= 0 || static_cast<size_t>(written) >= sizeof(path)) {
            return false;
        }
        access->setFileInfo(path, das::FileInfoPtr(new das::TextFileInfo(
            reinterpret_cast<const char*>(kNovaBuiltinDasBytes), kNovaBuiltinDasLen, false)));
        access->setFileInfo("bench.das", das::FileInfoPtr(new das::TextFileInfo(kSource, sizeof(kSource) - 1, false)));
        access->lock();
        das::CodeOfPolicies policies;
        policies.no_init = true;
        policies.no_global_variables = true;
        policies.no_unsafe = true;
        policies.version_2_syntax = true;
        policies.fail_on_no_aot = false;
        das::TextWriter log;
        auto program = das::compileDaScript("bench.das", access, log, group, policies);
        if (program && !program->failed()) {
            das::Context context(program->getContextStackSize());
            if (das::simulateProgram(program, context, log)) {
                auto* step = context.findFunction("step");
                success = step != nullptr && step->debugInfo != nullptr &&
                          das::verifyCall<int32_t, int32_t, int32_t>(step->debugInfo, group);
                CallbackGuard callbackGuard(update);
                int32_t rounds = 0;
                double times[2][kSamples]{};
                for (int sample = -1; success && sample < kSamples; ++sample) {
                    for (int side = 0; success && side < 2; ++side) {
                        const int batch = (side + sample + 1) % 2;
                        g_batch = batch != 0;
                        const int32_t width = batch ? n : 1;
                        int64_t sum = 0;
                        const double start = Microseconds();
                        for (int pass = 0; pass < kSteps && success; ++pass) {
                            for (int32_t i = 0; i < n; i += width) {
                                vec4f args[] = {das::cast<int32_t>::from(i), das::cast<int32_t>::from(width)};
                                const vec4f value = context.evalWithCatch(step, args);
                                if (context.getException()) {
                                    context.restart();
                                    success = false;
                                    break;
                                }
                                sum += das::cast<int32_t>::to(value);
                            }
                        }
                        double elapsed = (Microseconds() - start) / kSteps;
                        if (elapsed < 0.0) {
                            elapsed = 0.0;
                        }
                        const int64_t n64 = static_cast<int64_t>(n);
                        const int64_t rounds64 = static_cast<int64_t>(rounds);
                        const int64_t expected = n64 * kSteps * (n64 - 1 + 3 * (2 * rounds64 + kSteps + 1)) / 2;
                        rounds += kSteps;
                        success = success && sum == expected && verify(rounds);
                        if (sample >= 0) {
                            printf("sample %d %s %s %d %.4f\n", n, channel, batch ? "batch" : "single", sample, elapsed);
                            int index = sample;
                            while (index && times[batch][index - 1] > elapsed) {
                                times[batch][index] = times[batch][index - 1];
                                --index;
                            }
                            times[batch][index] = elapsed;
                        }
                    }
                }
                if (success) {
                    printf("E02 %d %s single_us=%.3f batch_us=%.3f rounds=%d\n", n, channel,
                           times[0][kSamples / 2], times[1][kSamples / 2], rounds);
                }
            }
        }
        if (!success) {
            fprintf(stderr, "E02 mismatch %s %d %s\n", channel, n, log.str().c_str());
            if (program) {
                for (const auto& error : program->errors) {
                    fprintf(stderr, "%s\n", error.what.c_str());
                }
            }
        }
    } catch (...) {
        success = false;
    }
    return success;
}
