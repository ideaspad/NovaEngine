#pragma once

#include <nova/ui_layout.hpp>

namespace nova::ui::layout {
// Optional Nova::UiTextWin32 callback. Synchronous on the layout caller's thread.
// The context is ignored and can be null. All strings are borrowed for this call,
// nonempty UTF-8 without NUL. Exceeding kMaxTextBytes (text) or kMaxNameBytes
// (family or language) returns Capacity. Sizes are in scaled pixels and the
// weight is 1 through 999.
// The requested family must exist. DirectWrite can substitute individual glyph
// runs, counted in fallbacks. Width includes trailing spaces, baseline is the
// first line's. A missing family or glyph returns MissingResource. Failure leaves
// output untouched. The caller can retry with a different family or input.
[[nodiscard]] Status MeasureDirectWrite(void* context, const TextRequest& request, TextMetrics& output) noexcept;
} // namespace nova::ui::layout
