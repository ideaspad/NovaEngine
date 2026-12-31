#pragma once

#include "project.hpp"

namespace fixture {

struct Managed {
    [[nodiscard]] bool Open(nova::RuntimeToken runtime, const wchar_t* hostfxr, const wchar_t* config,
                            const wchar_t* dll, uint32_t count) noexcept;
    [[nodiscard]] bool Play(const nova::FrameView& view, nova::project::FrameOutput& output) noexcept;
    [[nodiscard]] bool Close() noexcept;

    uint64_t frames = 0;
    uint64_t batches = 0;
    uint64_t calls = 0;
    uint64_t copiedBytes = 0;
    uint64_t state = 0;

private:
    nova::project::Game m_game{};
    uint32_t m_count = 0;
};

} // namespace fixture
