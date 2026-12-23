// Physical-device test caller. Never linked into an exported game.
#import <UIKit/UIKit.h>
#import <QuartzCore/QuartzCore.h>

#include "native_package.hpp"
#include "arena_tick.hpp"
#include "spacing_probe.hpp"
#include "tests/arena_simulation.hpp"
#include "content.inc"

namespace nova::native {
StringView Target() noexcept { return "ios"; }
StringView Backend() noexcept { return "Metal"; }
StringView BuildId() noexcept { return kDeviceBuild; }
Error PackageError() noexcept { return {}; }

namespace {
ui::UiWindowStack* hud = nullptr;
ArenaClock cadence{};
bool replay = false;
} // namespace

bool Prepare(runtime2d::ProjectConfig& config) noexcept {
    runtime2d::test::UseArena(config);
    config.configureHud = [](ui::UiWindowStack& stack) noexcept {
        auto result = runtime2d::test::hud_fixture::Configure(stack);
        if (result.IsOk()) {
            hud = &stack;
        }
        return result;
    };
    config.gameId = "NovaDeviceArena";
    config.buildId = BuildId();
    config.requireExplicitSessionIdentity = true;
    config.initialLocale = "zh-Hans";
    config.shaderManifestV2 = {manifest, sizeof(manifest)};
    config.builtinNvsh = {nvsh, sizeof(nvsh)};
    return true;
}

namespace {

void Rotate(UIInterfaceOrientationMask orientation) {
    if (@available(iOS 16.0, *)) {
        for (UIScene* scene in UIApplication.sharedApplication.connectedScenes) {
            if (scene.activationState == UISceneActivationStateForegroundActive &&
                [scene isKindOfClass:UIWindowScene.class]) {
                auto* geometry = [[UIWindowSceneGeometryPreferencesIOS alloc] initWithInterfaceOrientations:orientation];
                [(UIWindowScene*)scene requestGeometryUpdateWithPreferences:geometry errorHandler:^(NSError* error) {
                    NSLog(@"Nova QA orientation error %@", error);
                }];
            }
        }
    }
}

void Exercise(runtime2d::Runtime2DApp& app, unsigned step) {
    using Kind = input::EventKind;
    const auto snapshot = app.Snapshot();
    NSLog(@"Nova QA step=%u tick=%llu actors=%u score=%d locale=%s draws=%u ui=%u glyphs=%llu "
          @"frame=%llu heap=%llu resources=%llu fatal=%d lost=%d suspend=%llu resume=%llu",
          step, snapshot.simTick, snapshot.activeActorCount, snapshot.score, snapshot.activeLocale,
          snapshot.lastRenderStats.drawCalls, snapshot.uiDrawCommands, snapshot.uiGlyphsRasterized,
          app.PresentFrameId(), snapshot.memory.globalActiveBytes, snapshot.memory.gpuResourceBytes, snapshot.hasFatalError,
          snapshot.deviceLost, app.HostSuspendTransitionCount(), app.HostResumeTransitionCount());
    if (step == 1 || step == 5 || step == 9) {
        const auto controls = app.QueryHudLayout();
        const auto button = step == 5 ? controls.localeBtn : controls.actionBtn;
        const float x = static_cast<float>(button.CenterX());
        const float y = static_cast<float>(button.CenterY());
        const uint64_t now = static_cast<uint64_t>(CACurrentMediaTime() * 1000000.0);
        const bool ok = !button.IsEmpty() && app.FeedTouch(Kind::Down, x, y, 1, now).IsOk() &&
                        app.FeedTouch(Kind::Up, x, y, 1, now + 1).IsOk();
        NSLog(@"Nova QA button at %.0f %.0f accepted=%d", x, y, ok);
    } else if (step == 2 || step == 8) {
        bool ok = true;
        uint64_t now = static_cast<uint64_t>(CACurrentMediaTime() * 1000000.0);
        for (Kind kind : {Kind::Down, Kind::Cancel}) {
            for (uint64_t finger = 1; finger <= 2; ++finger) {
                ok &= app.FeedTouch(kind, 300.0f * finger, 720.0f, finger, ++now).IsOk();
            }
        }
        NSLog(@"Nova QA two-touch cancellation accepted=%d", ok);
    } else if (step == 4) {
        Rotate(UIInterfaceOrientationMaskLandscapeLeft);
    } else if (step == 7) {
        Rotate(UIInterfaceOrientationMaskPortrait);
    }
}
} // namespace

bool Ready(runtime2d::Runtime2DApp& app) noexcept {
    if (!app.IsInitialized()) {
        return false;
    }
    if ([NSProcessInfo.processInfo.arguments containsObject:@"-NovaQATextSpacing"]) {
        const unsigned failed = ios_host::test::CheckSpacing();
        if (failed) {
            NSLog(@"Nova iOS CoreText spacing FAIL build=%s case=%u", kDeviceBuild, failed);
            return false;
        }
        NSLog(@"Nova iOS CoreText spacing PASS build=%s cases=13", kDeviceBuild);
    }
    cadence = {};
    replay = [NSProcessInfo.processInfo.arguments containsObject:@"-NovaQAReplay"];
    return true;
}

void TickArena(runtime2d::Runtime2DApp& app, double timestamp) noexcept {
    if (!hud || !app.IsInitialized() || !app.CanAcceptUiInput() || !cadence.Due(timestamp)) return;
    const auto snapshot = app.Snapshot();
    if (hud->SetModelText("hud", "level_text", snapshot.hudLevelUtf8).IsErr() ||
        hud->SetModelText("hud", "score_text", snapshot.hudScoreUtf8).IsErr()) {
        NSLog(@"Nova QA HUD update failed");
    }
    if (replay && cadence.interval % 5 == 0) Exercise(app, cadence.interval / 5);
}

void Shutdown() noexcept {
    cadence = {};
    replay = false;
    hud = nullptr;
}
} // namespace nova::native
