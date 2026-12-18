#pragma once

#include <stdint.h>

namespace nova::ios_host {

enum class Lifecycle : uint32_t { Boot, Background, Foreground, Terminate, LowMemory, Orientation };
using LifecycleHook = void (*)(uint32_t);

int Run(int argc, char** argv, LifecycleHook hook);

} // namespace nova::ios_host
