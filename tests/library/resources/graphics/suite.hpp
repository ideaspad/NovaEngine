#pragma once

#include "project/io.hpp"
#include "scene.hpp"

#include <nova/graphics.hpp>
#if defined(NOVA_GRAPHICS_TESTS)
#include <nova/graphics_test.hpp>
#endif
#include <nova/world_resources_bridge.hpp>

#include <stdio.h>

namespace check {
namespace r = nova::resources;
namespace w = nova::world;
namespace g = nova::graphics;
using nova::Status;
inline constexpr uint32_t kWidth = 64;
inline constexpr uint32_t kHeight = 32;
inline constexpr r::Key kBlade{0xc300000000000012ull, 7, 1, r::Kind::Texture};
inline constexpr uint32_t kRed = 0xff0000ff;
inline constexpr uint32_t kGreen = 0x00ff00ff;
inline constexpr uint32_t kBlack = 0x000000ff;
struct Suite;
using Step = bool (*)(Suite&) noexcept;
struct Suite {
    bool Start(const g::Surface&, int argc, char** argv) noexcept;
    // True while the host must keep pumping the same instance.
    bool Tick() noexcept;
    int Exit() const noexcept;
    r::Store& Assets() noexcept {
        return *resources.store;
    }
    w::Store& Worlds() noexcept {
        return *worlds.store;
    }
    g::Display& Screen() noexcept {
        return *config.display;
    }
    bool Queue(uint32_t input) noexcept;
    bool Frame(uint32_t visible = 2, bool readback = true, Step custom = nullptr) noexcept;
    bool Draw(const w::DrawView*, uint32_t count, g::Output output = {}) noexcept;
    void Log(const g::Receipt& accepted) const noexcept;
    uint32_t Pixel(uint32_t x, uint32_t y) const noexcept;
    bool Colors(uint32_t main, uint32_t preview) const noexcept;
    bool Refresh() noexcept;
    bool Done() noexcept {
        done = true;
        return true;
    }

    const char* name = nullptr;
    Step step = nullptr;
    uint32_t stage = 0;
    uint32_t ticks = 0;
    uint32_t count = 0;
    sample::Files files[4]{};
    r::MountInput inputs[4]{};
    nova::RuntimeToken runtime{};
    r::ServiceConfig resources{};
    w::ServiceConfig worlds{};
    ScenePair scenes{};
    g::Config config{};
    r::MountInfo current{};
    r::Change ticket{};
    r::Revision revision{};
    g::Stats stats{};
    nova::FrameToken frame{};
    uint64_t games = 0;
    uint64_t submissions = 0;
    uint32_t visible = 0;
    bool capture = true;
    g::Receipt receipt{};
    uint8_t pixels[kWidth * kHeight * 4]{};
#if defined(NOVA_GRAPHICS_TESTS)
    uint8_t delayed[kWidth * kHeight * 4]{};
#endif

    // Per-case state. Never shared between instances.
    g::Receipt saved{};
    r::Lease leases[4]{};
    r::Batch batches[4]{};
    r::Ticket issued{};
    nova::RequestToken requests[4]{};
    uint64_t values[16]{};
    uint64_t loadMicros[64]{};
    bool paired = false;
    uint64_t sequence = 0;

    bool ownsResources = false;
    bool ownsWorlds = false;
    bool done = false;
    bool failed = false;
    bool stopping = false;
    Step custom = nullptr;
};

bool Report(bool value, const char* file, int line, const char* expression) noexcept;
#define NOVA_CHECK(...)                                                                                                \
    do {                                                                                                               \
        if (!::check::Report((__VA_ARGS__), __FILE__, __LINE__, #__VA_ARGS__)) {                                       \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)
bool Switch(Suite&) noexcept;
bool Hidden(Suite&) noexcept;
bool Atlas(Suite&) noexcept;
bool Load(Suite&) noexcept;
bool Retire(Suite&) noexcept;
bool Direct(Suite&) noexcept;
bool Invalid(Suite&) noexcept;
bool Control(Suite&) noexcept;
#if defined(NOVA_GRAPHICS_TESTS)
bool Loss(Suite&) noexcept;
Status LoseDevice(Suite&) noexcept;
Status RestoreSurface(Suite&) noexcept;
#endif
} // namespace check
