#pragma once

// NovaEngine 2D Renderer umbrella header (DRAW-01..06, CAN-01..04, BATCH-01..09).
// Links ONLY nova_foundation, nova_scene, nova_camera_2d, nova_rhi, and nova_render_core.

#include "batcher2d.hpp"
#include "batch_frames2d.hpp"
#include "canvas_composer.hpp"
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
#include "debug_draw2d.hpp"
#endif
#include "draw_types.hpp"
#include "graphics2d.hpp"
#include "mask_clip2d.hpp"
#include "material_params2d.hpp"
#include "material_slots2d.hpp"
#include "sorting_group2d.hpp"
#include "texture_view_cache2d.hpp"
