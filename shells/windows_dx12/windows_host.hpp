#pragma once

#include "sequence/error.hpp"

namespace nova::runtime2d {
struct ProjectConfig;
class Runtime2DApp;
} // namespace nova::runtime2d

namespace nova::windows {

struct GamePackage {
    StringView target;
    StringView backend;
    bool (*prepare)(runtime2d::ProjectConfig&) noexcept;
    bool (*ready)(runtime2d::Runtime2DApp&) noexcept;
    void (*shutdown)() noexcept;
    Error (*error)() noexcept;
    StringView packageDir{};
};

[[nodiscard]] int RunWindowsGame(const GamePackage& package, bool validation = false) noexcept;

} // namespace nova::windows
