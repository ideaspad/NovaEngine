#pragma once

// NovaEngine UI umbrella header (UI-01..03, GEOM-01..03, FONT-01..06, MODEL-01..04, HUD-01..02).
// Public headers are 100% zero-STL and zero-RmlUi per ADR-0012.

#include <type_traits>

#include "glyph_atlas.hpp"
#include "ui_dom.hpp"
#include "ui_system.hpp"
#include "window_stack/ui_window_stack.hpp"

namespace nova::ui {

#if defined(NOVA_SHIPPING) && (NOVA_SHIPPING != 0)
static_assert(NOVA_UI_ENABLE_DESKTOP_RASTERIZER == 0,
              "Shipping builds must compile out synthetic DesktopGlyphRasterizer (RFC-0012)");
#endif

static_assert(std::is_trivially_copyable_v<UiContextHandle> && sizeof(UiContextHandle) == 8u &&
                  alignof(UiContextHandle) == 4u,
              "UiContextHandle ABI layout invariant");
static_assert(std::is_trivially_copyable_v<UiDocumentHandle> && sizeof(UiDocumentHandle) == 12u &&
                  alignof(UiDocumentHandle) == 4u,
              "UiDocumentHandle ABI layout invariant");
static_assert(std::is_trivially_copyable_v<UiWindowHandle> && sizeof(UiWindowHandle) == 12u &&
                  alignof(UiWindowHandle) == 4u,
              "UiWindowHandle ABI layout invariant");
static_assert(std::is_trivially_copyable_v<UiPointerId> && sizeof(UiPointerId) == 16u &&
                  alignof(UiPointerId) == alignof(uint64_t),
              "UiPointerId ABI layout invariant");
static_assert(std::is_trivially_copyable_v<GlyphKey> && sizeof(GlyphKey) == 16u && alignof(GlyphKey) == 4u,
              "GlyphKey ABI layout invariant");
static_assert(std::is_trivially_copyable_v<UiFixedText<64>>, "UiFixedText must remain trivially copyable");
static_assert(!UiContextHandle{}.IsValid() && UiContextHandle{1u, 1u}.IsValid(),
              "UiContextHandle validity invariant");
static_assert(!UiDocumentHandle{}.IsValid() && UiDocumentHandle{1u, 1u, 1u}.IsValid(),
              "UiDocumentHandle validity invariant");
static_assert(!UiWindowHandle{}.IsValid() && UiWindowHandle{1u, 1u, 1u}.IsValid(),
              "UiWindowHandle validity invariant");
static_assert(!std::is_copy_constructible_v<UiSystem> && !std::is_copy_assignable_v<UiSystem>,
              "UiSystem must be non-copyable");
static_assert(!std::is_copy_constructible_v<UiWindowStack> && !std::is_copy_assignable_v<UiWindowStack>,
              "UiWindowStack must be non-copyable");
static_assert(kDefaultAtlasMaxPages <= kMaxAtlasPagesHardLimit &&
                  kDefaultColorAtlasMaxPages <= kMaxColorAtlasPagesHardLimit,
              "Default glyph atlas page limits must stay within hard limits");

} // namespace nova::ui
