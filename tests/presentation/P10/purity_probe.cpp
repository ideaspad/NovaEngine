// Standalone header purity probe for P10 (engine/presentation/tween/).
// Verifies all public headers compile cleanly with -fno-exceptions -fno-rtti
// and zero STL container / GPU / UI / Scene dependencies.

#include "tween_types.hpp"
#include "tween_easing.hpp"
#include "tween_plan.hpp"
#include "tween_engine.hpp"
#include "tween.hpp"

int main() {
    nova::HeapAllocator alloc;
    nova::tween::TweenEngine engine;
    nova::tween::TweenEngineConfig cfg{};
    cfg.maxRoots = 16;
    cfg.maxSegments = 32;
    cfg.maxBindings = 32;
    cfg.maxNotificationsPerStep = 32;
    cfg.maxWritesPerStep = 32;
    cfg.maxCommandsPerQueue = 32;
    cfg.maxRequestReceipts = 32;

    const auto initRes = engine.Initialize(cfg, alloc.Context());
    if (!initRes.IsOk()) {
        return 1;
    }
    const double e0 = nova::tween::EvaluateEase(nova::tween::EaseType::InQuad, 0.0);
    const double e1 = nova::tween::EvaluateEase(nova::tween::EaseType::InQuad, 1.0);
    engine.Shutdown();
    if (e0 != 0.0 || e1 != 1.0) {
        return 2;
    }
    if (alloc.ActiveCount() != 0 || alloc.ActiveBytes() != 0) {
        return 3;
    }
    return 0;
}
