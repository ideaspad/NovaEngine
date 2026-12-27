#pragma once

#include <nova/language_host.hpp>
#include <nova/resources.hpp>

// Implemented by the game. Borrowed edges are valid only during Play.
namespace nova::project {
struct FrameInput {
    const InputEdge* edges = nullptr;
    uint32_t count = 0;
    InputState state{};
    uint32_t outfit = 0;
};

struct FrameOutput {
    uint32_t outfit = 0;
    uint32_t alpha = 255;
    uint64_t guid = 0;
    uint64_t localId = 0;
};

struct Game {
    NovaLangGame table{};
    NovaLangScope session{};
    NovaLangRequest delivered{};
    uint64_t callbacks = 0;
    uint64_t settled = 0;
    uint64_t cancelled = 0;
    uint64_t frames = 0;
    uint64_t sdkCalls = 0;
    uint64_t copiedBytes = 0;
    uint64_t managedBytes = 0;
    uint64_t batched = 0;
    uint32_t gc[3]{};
    bool managed = false;
    uint64_t batchTicks = 0;
    uint64_t batchFrequency = 0;
    uint64_t emptyTicks = 0;
    uint64_t singleTicks = 0;
    uint64_t callbackTicks = 0;
    uint64_t callbackFrequency = 0;
};

[[nodiscard]] bool BindNative(NovaLangGame&) noexcept;
[[nodiscard]] Status Attach(Game&, RuntimeToken, const NovaLangGame&) noexcept;
[[nodiscard]] Status Play(Game&, const FrameView&, const FrameInput&, FrameOutput&) noexcept;
[[nodiscard]] Status Stop(Game&) noexcept;
[[nodiscard]] bool Supports(void*, uint64_t, const resources::FieldSpec*, uint32_t) noexcept;
[[nodiscard]] resources::Key Texture() noexcept;
} // namespace nova::project
