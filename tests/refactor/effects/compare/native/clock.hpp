#pragma once

#include "host.h"

#include <nova/direct.hpp>

namespace fx {
enum class Query : uint32_t { Ready, Pending, Unsupported, Expired, Lost, Invalid, Overflow };

// Only the test archive supplies this function. The plain host never calls it.
[[nodiscard]] Query PollClock(nova::direct::Display& display, NovaComposeStamp& stamp) noexcept;
} // namespace fx
