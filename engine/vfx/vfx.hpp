#pragma once

// NovaEngine VFX Core umbrella header (FX-01..05, P12.a..d, docs/vfx.md).
// Links ONLY nova_foundation and nova_rhi (zero reverse dependency on Renderer2D).
// Every included header also compiles standalone.

#include "data/nef1_format.hpp"
#include "data/vfx_data_loader.hpp"
#include "emitter.hpp"
#include "particle_buffer.hpp"
#include "vfx_cpu_runtime.hpp"
#include "vfx_plan.hpp"
#include "vfx_system.hpp"
