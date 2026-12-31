#pragma once

#include "io.hpp"

#include <nova/resources.hpp>

#include <stdint.h>

namespace fixture {
inline constexpr uint32_t kWidth = 3;
inline constexpr uint32_t kHeight = 2;
inline constexpr uint8_t kRgba[kWidth * kHeight * 4] = {
    255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 0, 255, 255, 0, 255, 255, 0, 255, 255, 255,
};

// Keep this object and the immutable directory alive through resource service cleanup.
struct Assets {
    nova::resources::MountInput input{};
    const nova::resources::Key key{0x1720000000000001ull, 0, 0, nova::resources::Kind::Texture};

    [[nodiscard]] bool Open(const char* directory, const char* compatibility, const char* delivery) noexcept {
        const char* args[] = {directory, "windows", "shipping", "3", compatibility, delivery};
        return !input.source.context && sample::Parse(args, m_files, input);
    }

    [[nodiscard]] bool Released() const noexcept {
        return m_files.refs == 0 && m_files.retains != 0 && m_files.retains == m_files.releases;
    }

private:
    sample::Files m_files{};
};
} // namespace fixture
