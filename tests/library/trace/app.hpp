#pragma once
#include "project/io.hpp"
#include <nova/graphics.hpp>
#include <nova/world_prefab.hpp>
#include <nova/world_resources_bridge.hpp>
#if defined(NOVA_GRAPHICS_TRACE)
#include <nova/trace_session.hpp>
#if defined(NOVA_TRACE_UPDATES)
#include "updates/game.hpp"
#endif
#endif
#if defined(NOVA_GRAPHICS_TESTS)
#include <nova/graphics_test.hpp>
#endif

namespace sample_app {
using nova::Status;
namespace r = nova::resources;
namespace w = nova::world;
namespace g = nova::graphics;
inline constexpr uint32_t kWidth = 64;
inline constexpr uint32_t kHeight = 32;
inline constexpr uint32_t kBytes = kWidth * kHeight * 4;
inline constexpr r::Key kBlade{0xc300000000000012ull, 7, 1, r::Kind::Texture};

struct ScenePair {
    w::WorldRef worlds[2]{};
    w::CollectionRef collections[2]{};
    w::ComponentRef sprites[2]{};
    w::Snapshot snapshots[2]{};
    uint64_t leases[2]{};
#if defined(NOVA_TRACE_UPDATES)
    bool nested = false;
    w::ComponentRef sibling{};
    uint64_t siblingLease = 0;
    void ConfigureUpdate(w::ServiceConfig&) noexcept;
    bool OpenUpdate(r::Store&, w::Store&) noexcept;
    bool InspectUpdate(w::Store&, w::TextureUpdate& target, uint32_t (&states)[3]) const noexcept;
    bool CaptureUpdate(w::Store&) noexcept;
#endif
    void Configure(w::ServiceConfig&) noexcept;
    bool Open(r::Store&, w::Store&) noexcept;
    bool Validate(w::Store&) const noexcept;
    bool Capture(w::Store&) noexcept;
    bool Release(w::Store&) noexcept;
    bool Close(w::Store&) noexcept;
};
struct Hud {
    bool pressed = false;
    uint64_t consumed = 0;
    bool Input(const nova::InputEdge&) noexcept;
    void Reset() noexcept;
    // Build the lower project batch and the UI item, clipped by the upper viewport.
    void Build(const w::Binding&, uint32_t offset, w::DirectDraw& batch, w::DirectDraw& ui,
               g::Rect& clip) const noexcept;
};
#if defined(NOVA_GRAPHICS_TRACE)
namespace t = nova::trace;
struct Late {
    t::Key key{};
    uint8_t pixels[kBytes]{};
};
#endif

struct App {
    sample::Files files[4]{};
    r::MountInput inputs[4]{};
    nova::RuntimeToken runtime{};
    r::ServiceConfig resources{};
    w::ServiceConfig worlds{};
    g::Config config{};
    r::MountInfo current{};
    r::Batch batch{};
    ScenePair scenes{};
    Hud hud{};
    uint64_t games = 0;
    uint64_t consumed = 0;
    nova::FrameReport report{};
    g::Receipt receipt{};
    uint8_t pixels[kBytes]{};
    bool ownsResources = false;
    bool ownsWorlds = false;
    bool started = false;
    bool opened = false;
    bool ready = false;
    bool quitting = false;
    bool draining = false;
    bool failed = false;
    uint32_t ticks = 0;
    g::Stats stats{};

    bool Start(const g::Surface&, int argc, char** argv) noexcept;
    // Pump from the real platform loop until false, even after EOF or a failed command.
    bool Tick() noexcept;
    void Finish(bool error = false) noexcept;
    int Exit() const noexcept;
    Status Play(uint64_t nowNs) noexcept;

#if defined(NOVA_GRAPHICS_TRACE)
#if defined(NOVA_TRACE_UPDATES)
    Updates update{};
#endif
    t::Channel* channel = nullptr;
    t::State state = t::State::Running;
    uint64_t run = 0;
    r::Digest allowedMap{};
    uint64_t changeOwner = 0;
    r::Revision change{};
    bool control = false;
    // Borrowed only during an explicit step.
    const t::Request* action = nullptr;
    t::Reply* reply = nullptr;
    t::History* history = nullptr;
    Late late[2]{};
    uint32_t lateCount = 0;
    uint64_t lateOwner = 0;
    uint64_t previousNs = 0;
    bool Accepting() const noexcept;
    bool Exchange(const char* line, uint32_t size, char* out, uint32_t capacity, uint32_t& used) noexcept;
#endif
#if defined(NOVA_GRAPHICS_TESTS)
    bool testLoss = false;
    uint32_t lossStage = 0;
    uint64_t lostDevice = 0;
    uint32_t lossTicks = 0;
#endif
};
#if defined(NOVA_GRAPHICS_TESTS)
Status LoseDevice(App&) noexcept;
Status RestoreSurface(App&) noexcept;
#endif
} // namespace sample_app
