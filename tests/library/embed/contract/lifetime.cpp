#include "frame_sample.hpp"

#include <stdio.h>

namespace {
using namespace nova;
using namespace nova::sample;

bool Open(RuntimeToken& token) {
    const RuntimeConfig config{};
    return CreateRuntime(kRuntimeVersion, sizeof(config), &config, token) == Status::Ok &&
           Start(token) == Status::Ok;
}

bool Stop(RuntimeToken token) {
    return RequestStop(token) == Status::Ok && Pump(token) == Status::Ok && Release(token) == Status::Ok;
}

bool CheckFrames() {
    RuntimeToken a{};
    RuntimeToken b{};
    if (!Open(a) || !Open(b)) {
        return false;
    }
    FrameSample first{{a, 1}};
    FrameSample second{{b, 1}};
    if (first.Close(second.current) != Status::Stale || second.Close(first.current) != Status::Stale ||
        first.Close({a, 0}) != Status::Stale || first.Close({a, 2}) != Status::Stale ||
        first.closed || second.closed || first.Close(first.current) != Status::Ok ||
        first.Close(first.current) != Status::Conflict || !first.closed || second.closed) {
        return false;
    }
    FrameSample copied{{a, 1}};
    RuntimeToken next{};
    if (!Stop(a) || !Open(next) || next.id != a.id || next.generation == a.generation ||
        copied.Close(copied.current) != Status::Stale || copied.closed) {
        return false;
    }
    FrameSample replacement{{next, 1}};
    if (replacement.Close(first.current) != Status::Stale || replacement.closed ||
        replacement.Close(replacement.current) != Status::Ok || second.Close(second.current) != Status::Ok) {
        return false;
    }
    printf("Frame samples: A=%u/%u B=%u/%u replacement=%u/%u frame=1\n",
           a.id, a.generation, b.id, b.generation, next.id, next.generation);
    return Stop(next) && Stop(b);
}
} // namespace

int main() {
    return CheckFrames() ? 0 : 1;
}
