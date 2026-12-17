#include "android_shell.hpp"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
using namespace nova;
using namespace nova::mobile;
unsigned checks = 0;
void Check(bool ok, const char* expr, int line) {
    ++checks;
    if (!ok) {
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        exit(1);
    }
}
#define CHECK(x) Check(bool(x), #x, __LINE__)

void Files(AllocatorContext alloc) {
    const Resources memory = Resources::Embedded();
    uint8_t buffer[4096];
    CHECK(memory.VerifyAssets(alloc));
    CHECK(memory.Read(alloc, "res://probe.txt", {buffer, sizeof(buffer)}));
    CHECK(memcmp(buffer, "NOVA-ANDROID-PROBE/1", 20) == 0);
    CHECK(memory.Read(alloc, "res://probe.txt", {buffer, 1}).Code() == ErrorCode::BufferTooSmall);
    CHECK(memory.Read(alloc, "res://missing", {buffer, sizeof(buffer)}).Code() == ErrorCode::NotFound);
    const StringView invalid[] = {"res://../probe.txt", "res:///absolute", "res://a//b", "user://save",
                                  "res://a/./b", "res://C:/file", "res://a\\b", {"res://a\0b", 9}};
    for (auto path : invalid) {
        CHECK(memory.Read(alloc, path, {buffer, sizeof(buffer)}).Code() == ErrorCode::InvalidArgument);
    }
    Resources corrupt{nullptr, [](void*, const char*, Span<uint8_t> out) -> Result<size_t> {
                          out[0] = 1;
                          return size_t(1);
                      }};
    CHECK(corrupt.VerifyAssets(alloc).Code() == ErrorCode::IncompatibleContent);
}

void Open(AndroidShell& app) {
    CHECK(!app.Resume() && !app.Start() && !app.Pause());
    CHECK(app.Create() && !app.Create());
    const auto glesInit = app.Gles3Status();
    CHECK(glesInit.initialized && !glesInit.isRealAndroidEgl && glesInit.surfaceSuspended);
    CHECK(glesInit.contextGeneration == 1 && glesInit.suspendCount == 1 && glesInit.resumeCount == 0);
    CHECK(app.Gles3() != nullptr);
    CHECK(app.Start() && app.Resume());
    CHECK(!app.Running());
    app.WindowFocus(true);
    CHECK(!app.Frame(100));
    CHECK(app.SetSurface(960, 576, 3));
    CHECK(app.Running());
    const auto glesReady = app.Gles3Status();
    CHECK(!glesReady.surfaceSuspended && glesReady.surfaceWidth == 960 && glesReady.surfaceHeight == 576);
    CHECK(glesReady.resumeCount == 1 && glesReady.resizeCount == 0);
}

void Lifecycle(HeapAllocator& heap) {
    AndroidShell app(heap.Context());
    Open(app);
    CHECK(!app.SetSurface(0, 576, 3) && !app.SetSurface(960, 576, 0));
    CHECK(app.Frame(100) && app.Instances().Size() == 26);
    CHECK(app.Instances()[0].sx == 320 && app.Instances()[25].x == 160);
    CHECK(app.Touch(Pointer::Down, 3, 600, 288));
    CHECK(!app.Touch(Pointer::Down, 4, 100, 288));
    CHECK(!app.Touch(Pointer::Up, 4, 100, 288));
    CHECK(app.Frame(16666767) && app.Probe().x == 168 && app.Probe().phase == 5 && app.Probe().pressed);
    CHECK(app.Touch(Pointer::Move, 3, 504, 480));
    CHECK(app.Frame(33333434) && app.Probe().y == 104);
    CHECK(app.Touch(Pointer::Cancel, 3, 0, 0));
    CHECK(app.Key('A', true) && !app.Key('Z', true));
    CHECK(app.Frame(50000100) && app.Probe().x == 160 && !app.Probe().pressed);
    app.WindowFocus(false);
    CHECK(!app.Running() && !app.Key('D', true) && !app.Frame(50000200));
    app.WindowFocus(true);
    CHECK(app.Frame(9000000000) && app.Probe().tick == 3);
    CHECK(app.Frame(9016666667) && app.Probe().moveX == 0);
    CHECK(!app.Frame(1));
    const auto bytes = heap.ActiveBytes();
    app.TrimMemory();
    CHECK(!app.HasFrameStorage() && heap.ActiveBytes() < bytes);
    CHECK(app.Frame(9016666667) && app.HasFrameStorage());
    CHECK(app.SetSurface(576, 960, 3));
    const auto glesResized = app.Gles3Status();
    CHECK(!glesResized.surfaceSuspended && glesResized.surfaceWidth == 576 && glesResized.surfaceHeight == 960);
    CHECK(glesResized.resizeCount == 1 && glesResized.resumeCount == 1);
    CHECK(app.Viewport().y > 0 && !app.Touch(Pointer::Down, 5, 5, 5));
    CHECK(app.Touch(Pointer::Down, 5, 432, 480));
    CHECK(app.Frame(10000000000) && app.Frame(10016666667));
    CHECK(app.Probe().moveX > 0);
    const auto cancelsBeforeDoubleBg = app.InputStatus().pressCancelCount;
    app.WindowFocus(false);
    CHECK(app.Pause() && !app.Pause());
    app.LoseSurface();
    CHECK(app.InputStatus().pressCancelCount == cancelsBeforeDoubleBg + 1);
    CHECK(!app.Running() && !app.Touch(Pointer::Up, 5, 0, 0));
    const auto glesLost = app.Gles3Status();
    CHECK(glesLost.surfaceSuspended && glesLost.surfaceWidth == 0 && glesLost.surfaceHeight == 0);
    CHECK(glesLost.suspendCount == 2);
    CHECK(app.Stop() && !app.Resume() && app.Start() && app.Resume());
    app.WindowFocus(true);
    CHECK(app.SetSurface(960, 576, 3));
    const auto glesReattached = app.Gles3Status();
    CHECK(!glesReattached.surfaceSuspended && glesReattached.surfaceWidth == 960 && glesReattached.surfaceHeight == 576);
    CHECK(glesReattached.resumeCount == 2);
    const auto staleBefore = app.InputStatus().rejectedStaleTouchCount;
    CHECK(!app.Touch(Pointer::Up, 5, 432, 480));
    CHECK(app.InputStatus().rejectedStaleTouchCount == staleBefore + 1);
    CHECK(app.InputStatus().postResumeTouchDownCount == 0);
    CHECK(app.Frame(20000000000) && app.Frame(20016666667));
    CHECK(app.Probe().moveX == 0 && app.Probe().tick == 6);
    CHECK(app.Touch(Pointer::Down, 6, 600, 288) && app.Touch(Pointer::Up, 6, 600, 288));
    CHECK(app.InputStatus().postResumeTouchDownCount == 1);
    CHECK(app.Key('A', true));
    CHECK(app.Pause() && !app.Pause() && !app.Running() && !app.Key('A', false));
    CHECK(app.Stop() && !app.Resume() && app.Start() && app.Resume());
    CHECK(app.Running());
    CHECK(app.Frame(30000000000) && app.Frame(30016666667));
    CHECK(app.Probe().moveX == 0 && app.Probe().tick == 7);
    CHECK(app.Frame(30216666667) && app.Probe().tick == 15);
    CHECK(app.Frame(30216666667) && app.Probe().tick == 19);
    app.Destroy();
    CHECK(!app.Resume() && !app.SetSurface(960, 576, 3) && !app.Frame(30216666667));
    CHECK(app.Gles3() == nullptr && !app.Gles3Status().initialized);
}

void Replay(AllocatorContext allocator, bool late) {
    AndroidShell app(allocator);
    Open(app);
    for (unsigned round = 1; round <= 2; ++round) {
        if (round == 2) {
            CHECK(app.Restart());
        }
        uint64_t origin = uint64_t(round) * 10000000000;
        CHECK(app.Frame(origin));
        for (unsigned tick = 1; tick <= 70; ++tick) {
            const unsigned down = late ? 11 : 10;
            if (tick == down || tick == 12) {
                CHECK(app.Key('D', tick == down));
            }
            if (tick == 61) {
                CHECK(app.Pause());
                for (unsigned i = 0; i < 120; ++i) {
                    CHECK(!app.Frame(origin + 1000000000 + i));
                }
                CHECK(app.Resume());
                origin += 5000000000;
                CHECK(app.Frame(origin + 1000000000));
                CHECK(app.Key(round == 1 ? 'D' : 'S', true));
            }
            CHECK(app.Frame(origin + (uint64_t(tick) * 1000000000 + 59) / 60));
            const auto& sample = app.Probe();
            CHECK(sample.tick == tick && app.Instances().Size() == 26);
            CHECK(app.Instances()[25].x == sample.x && app.Instances()[25].y == sample.y);
            CHECK(app.Instances()[1].sx > 0 && app.Instances()[1].sy > 0);
            printf("T %u %u %d %d %u %u\n", round, tick, int(sample.x), int(sample.y),
                   unsigned(sample.motionSteps), unsigned(sample.phase));
        }
        CHECK(app.Probe().resets == round - 1);
    }
    CHECK(app.Restart() && app.Probe().resets == 2 && app.Probe().tick == 0);
    CHECK(app.Probe().x == 160 && app.Probe().y == 96 && app.Probe().motionSteps == 0);
    app.Destroy();
}
} // namespace

int main(int argc, char** argv) {
    const bool late = argc == 2 && strcmp(argv[1], "late") == 0;
    CHECK(argc == 1 || late);
    HeapAllocator heap;
    Files(heap.Context());
    Lifecycle(heap);
    Replay(heap.Context(), late);
    CHECK(heap.ActiveCount() == 0 && heap.ActiveBytes() == 0);
    CHECK(heap.InvalidDeallocationCount() == 0 && heap.CrossContextDeallocationCount() == 0);
    printf("ANDROID_HOST PASS checks=%u ticks=140 leaks=0\n", checks);
    return 0;
}
