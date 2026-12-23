#pragma once

#include <math.h>
#include "sequence/error.hpp"

namespace nova::ios_host {

enum class NativeEdit { Marked, Accepted, Correct, Retire };

struct NativeEditResult {
    NativeEdit action;
    ErrorCode code = ErrorCode::Ok;
};

// One UIKit text field per Runtime2D focus generation. The native field owns
// unaccepted characters, so no queued copy can migrate into the next control.
struct TextInputLease {
    uint64_t generation = 0;
    bool composing = false;
    bool correcting = false;

    [[nodiscard]] bool Matches(uint64_t active) const noexcept { return generation && generation == active; }

    template <class App>
    NativeEditResult Apply(App& app, StringView text, bool marked, bool retry) noexcept {
        if (!Matches(app.TextInputGeneration())) return Retire(ErrorCode::StaleLease);
        if (marked && !text.IsEmpty()) composing = true;
        if (correcting && (!retry || marked) && !text.IsEmpty()) {
            return {NativeEdit::Correct};
        }
        if (text.ContainsEmbeddedNul() || !text.CheckUtf8().IsValid()) {
            correcting = true;
            return {NativeEdit::Correct, ErrorCode::InvalidEncoding};
        }
        Result<void> sent{};
        if (text.IsEmpty()) {
            if (composing) sent = app.ImeCancelComposition();
        } else if (marked) {
            sent = app.ImeSetComposition(text);
        } else {
            sent = composing ? app.ImeCommitComposition(text) : app.FeedTextInput(text);
        }
        if (sent.IsErr()) {
            const auto code = sent.GetError().code;
            if (code == ErrorCode::StaleLease || code == ErrorCode::InvalidState ||
                code == ErrorCode::DeviceLost || code == ErrorCode::SurfaceLost ||
                code == ErrorCode::Canceled || code == ErrorCode::CrossContext ||
                !Matches(app.TextInputGeneration())) {
                return Retire(code);
            }
            // Retain both the native text and original commit route. Explicit
            // correction/retry only. An IME refusal is never ordinary input.
            correcting = true;
            return {NativeEdit::Correct, code};
        }
        correcting = false;
        composing = marked && !text.IsEmpty();
        return {composing ? NativeEdit::Marked : NativeEdit::Accepted};
    }

    template <class App>
    void Cancel(App& app) noexcept {
        if (composing && Matches(app.TextInputGeneration())) (void)app.ImeCancelComposition();
        *this = {};
    }

private:
    NativeEditResult Retire(ErrorCode code) noexcept {
        *this = {};
        return {NativeEdit::Retire, code};
    }
};

struct CaretPoints {
    double x = 0, y = 0, height = 1;
};

[[nodiscard]] inline CaretPoints NativeCaret(bool available, double x, double y, double height,
                                             double scale, double width, double viewHeight) noexcept {
    if (!available || !isfinite(x) || !isfinite(y) || !isfinite(height) || !isfinite(scale) ||
        !isfinite(width) || !isfinite(viewHeight) || scale <= 0 || height <= 0 || width < 1 || viewHeight < 1) {
        return {};
    }
    const double h = fmin(viewHeight, fmax(1.0, height / scale));
    return {fmin(width - 1, fmax(0.0, x / scale)), fmin(viewHeight - h, fmax(0.0, y / scale)), h};
}

} // namespace nova::ios_host
