#include "compare.hpp"

#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <string.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <psapi.h>

namespace comparison {
namespace {

enum class Gesture { Click, Down, Up };

struct Scene {
    const char* name;
    Input input;
    Gesture gesture = Gesture::Click;
};

// The same translation unit is built separately with each backend. Changing a
// key between press and release must not transfer the old click to the new row.
constexpr Scene kScenes[] = {
    {"normal", {}},
    {"failed", {.width = 120, .present = false}},
    {"wide", {.width = 120}},
    {"narrow", {}},
    {"blocked", {.blocked = true}},
    {"disabled", {.enabled = false}},
    {"scaled", {.width = 120, .scale = 1.5f}},
    {"restored", {}},
    {"capture", {}, Gesture::Down},
    {"rebind", {.key = 18}, Gesture::Up},
    {"reused", {.key = 18}},
    {"reset", {}},
};

const char* Bool(bool value) noexcept {
    return value ? "true" : "false";
}

bool Trace(const Scene& scene, const Geometry& rect, int32_t x, int32_t y) noexcept {
    const Input& in = scene.input;
    char down[16] = "null";
    char up[16] = "null";
    uint32_t action = 0;
    if (scene.gesture != Gesture::Up) {
        if (!Pointer(true, x, y, action)) {
            return false;
        }
        snprintf(down, sizeof(down), "%u", action);
    }
    if (scene.gesture != Gesture::Down) {
        action = 0;
        if (!Pointer(false, x, y, action)) {
            return false;
        }
        snprintf(up, sizeof(up), "%u", action);
    }
    return printf("{\"backend\":\"%s\",\"case\":\"%s\",\"width\":%d,\"scale\":%g,\"blocked\":%s,"
                  "\"enabled\":%s,\"key\":%u,\"present\":%s,\"rect\":[%d,%d,%d,%d],\"version\":%llu,"
                  "\"source\":\"%s\",\"x\":%d,\"y\":%d,\"down\":%s,\"up\":%s}\n",
                  Backend(), scene.name, in.width, in.scale, Bool(in.blocked), Bool(in.enabled), in.key,
                  Bool(in.present), rect.x, rect.y, rect.width, rect.height, rect.version, rect.source, x, y, down,
                  up) > 0;
}

bool Replay(const Scene& scene) noexcept {
    Geometry rect{};
    if (!Layout(scene.input) || !Inspect(rect) || !memchr(rect.source, 0, sizeof(rect.source))) {
        return false;
    }
    if (scene.gesture != Gesture::Click) {
        return Trace(scene, rect, 700, 270);
    }
    if (scene.input.scale != 1.0f) {
        constexpr int32_t kOffsets[] = {119, 150, 180};
        for (const int32_t offset : kOffsets) {
            if (!Trace(scene, rect, 990 + offset, 405)) {
                return false;
            }
        }
    } else {
        constexpr int32_t kOffsets[] = {-1, 0, 79, 80, 100, 119, 120};
        for (const int32_t offset : kOffsets) {
            if (!Trace(scene, rect, 660 + offset, 270)) {
                return false;
            }
        }
    }
    return true;
}

bool Verify() noexcept {
    for (const Scene& scene : kScenes) {
        if (!Replay(scene)) {
            fprintf(stderr, "Cannot replay %s (%s)\n", scene.name, Backend());
            return false;
        }
    }
    return true;
}

constexpr int32_t kHz = 60;

int64_t Tick() noexcept {
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}

struct Memory {
    char bytes[96]{};

    bool Read() noexcept {
        PROCESS_MEMORY_COUNTERS_EX data{};
        if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&data),
                                  sizeof(data))) {
            return false;
        }
        const int count = snprintf(bytes, sizeof(bytes), "[%zu,%zu,%zu,%zu]", data.WorkingSetSize, data.PrivateUsage,
                                   data.PeakWorkingSetSize, data.PeakPagefileUsage);
        return count > 0 && static_cast<size_t>(count) < sizeof(bytes);
    }
};

// Waiting never touches global timer resolution. A late operation is retained
// and marked late in the report, never used to remove an input from the trace.
bool Wait(HANDLE timer, int64_t target, int64_t frequency) noexcept {
    for (;;) {
        const int64_t remaining = target - Tick();
        if (remaining <= 0) {
            return true;
        }
        LARGE_INTEGER due{};
        due.QuadPart = -(remaining * 10'000'000 / frequency + 1);
        if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) ||
            WaitForSingleObject(timer, 5000) != WAIT_OBJECT_0) {
            return false;
        }
    }
}

bool Step(int32_t index) noexcept {
    const Input input{.width = index % 2 == 0 ? 120 : 80};
    uint32_t down = 0;
    uint32_t up = 0;
    const int64_t begin = Tick();
    if (!Layout(input)) {
        return false;
    }
    const int64_t layout = Tick();
    if (!Pointer(true, 760, 270, down) || !Pointer(false, 760, 270, up)) {
        return false;
    }
    const int64_t end = Tick();
    const int count = printf("{\"kind\":\"step\",\"i\":%d,\"width\":%d,\"x\":760,\"y\":270,\"action\":%u,"
                             "\"begin\":%lld,\"layout\":%lld,\"end\":%lld}\n",
                             index, input.width, up, begin, layout, end);
    return count > 0 && down == 0 && up == (input.width == 120 ? 1017u : 0u);
}

bool Collect(HANDLE timer, int64_t frequency, int64_t origin, int32_t offset, int32_t seconds) noexcept {
    for (int32_t i = 0; i < seconds * kHz; ++i) {
        const int64_t target = origin + (i * frequency + kHz - 1) / kHz;
        const int32_t index = offset * kHz + i;
        if (!Wait(timer, target, frequency) || !Step(index)) {
            fprintf(stderr, "Failed at step %d (%s)\n", index, Backend());
            return false;
        }
        if ((i + 1) % kHz == 0) {
            Memory memory;
            if (!memory.Read() ||
                printf("{\"kind\":\"memory\",\"second\":%d,\"tick\":%lld,\"values\":%s}\n", (index + 1) / kHz, Tick(),
                       memory.bytes) <= 0 ||
                fflush(stdout) != 0) {
                return false;
            }
        }
    }
    return Wait(timer, origin + seconds * frequency, frequency);
}

struct Timing {
    int32_t warmup = 0;
    int32_t sample = 0;
    int64_t warm = 0;
    int64_t measure = 0;
    int64_t finish = 0;
};

bool Profile(Timing& timing, int64_t start, int64_t opened, const Memory& before) noexcept {
    if (!Layout(Input{})) {
        return false;
    }
    const int64_t first = Tick();
    LARGE_INTEGER frequency{};
    Memory ready;
    if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0 || frequency.QuadPart > 10'000'000'000LL ||
        !ready.Read()) {
        return false;
    }
    const int64_t freq = frequency.QuadPart;
    if (printf("{\"kind\":\"start\",\"backend\":\"%s\",\"warmup\":%d,\"sample\":%d,\"hz\":%d,"
               "\"freq\":%lld,\"start\":%lld,\"open\":%lld,\"first\":%lld,\"before\":%s,\"ready\":%s}\n",
               Backend(), timing.warmup, timing.sample, kHz, freq, start, opened, first, before.bytes,
               ready.bytes) <= 0) {
        return false;
    }
    const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                TIMER_MODIFY_STATE | SYNCHRONIZE);
    if (!timer) {
        return false;
    }
    timing.warm = Tick();
    const bool warmed = Collect(timer, freq, timing.warm, 0, timing.warmup);
    timing.measure = Tick();
    const bool sampled = warmed && Collect(timer, freq, timing.measure, timing.warmup, timing.sample);
    timing.finish = Tick();
    return CloseHandle(timer) && sampled;
}

bool Run(const char* mode) noexcept {
    Timing timing{};
    const bool interaction = strcmp(mode, "--interaction") == 0;
    if (strcmp(mode, "--trial") == 0) {
        timing = {1, 2};
    } else if (strcmp(mode, "--trial-steady") == 0) {
        timing = {0, 3};
    } else if (strcmp(mode, "--sample") == 0) {
        timing = {30, 120};
    } else if (strcmp(mode, "--steady") == 0) {
        timing = {0, 1800};
    } else if (*mode && !interaction) {
        return false;
    }

    Memory before;
    if (!before.Read()) {
        return false;
    }
    const int64_t start = Tick();
    if (!Open()) {
        return false;
    }
    const int64_t opened = Tick();
    bool ok = false;
    if (timing.sample) {
        ok = Profile(timing, start, opened, before);
    } else if (interaction) {
        ok = Layout(Input{}) && Interaction();
    } else {
        ok = Verify();
    }
    if (!Close() || !ok) {
        return false;
    }
    if (timing.sample) {
        const int64_t closed = Tick();
        Memory after;
        if (!after.Read() || printf("{\"kind\":\"stop\",\"warm\":%lld,\"measure\":%lld,\"finish\":%lld,\"closed\":%lld,"
                                    "\"after\":%s}\n",
                                    timing.warm, timing.measure, timing.finish, closed, after.bytes) <= 0) {
            return false;
        }
    }
    return fflush(stdout) == 0 && !ferror(stdout);
}

} // namespace
} // namespace comparison

int main(int argc, char** argv) {
    if (argc > 2 || _setmode(_fileno(stdout), _O_BINARY) == -1 || !comparison::Run(argc == 1 ? "" : argv[1])) {
        fprintf(stderr, "RFUI-03 execution failed (%s)\n", comparison::Backend());
        return 1;
    }
    return 0;
}
