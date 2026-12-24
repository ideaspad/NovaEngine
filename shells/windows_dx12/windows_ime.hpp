#pragma once

#include "sequence/error.hpp"

#include <float.h>
#include <windows.h>
#include <imm.h>

namespace nova::windows {

// A composition belongs to one editable control. Rejected packets never
// establish a new owner, even if the focus later returns to the same field.
struct ImeSession {
    uint64_t owner = 0;
    bool canceled = false;

    [[nodiscard]] bool IsActive() const noexcept { return owner != 0 && !canceled; }

    void Start(uint64_t generation) noexcept {
        owner = generation;
        canceled = generation == 0;
    }

    void Cancel() noexcept {
        owner = 0;
        canceled = true;
    }

    [[nodiscard]] bool Accept(uint64_t generation) noexcept {
        if (!generation || canceled || (owner && generation != owner)) {
            Cancel();
            return false;
        }
        owner = generation;
        return true;
    }

    enum class Action { Continue, Retry, Cancel, Report };

    // Only the result of set-preedit/commit enters this policy. In particular,
    // do not reinterpret an unrelated queue overflow or cancellation failure.
    [[nodiscard]] Action Resolve(ErrorCode code) noexcept {
        if (code == ErrorCode::Ok)
            return Action::Continue;
        if (code == ErrorCode::OutOfCapacity)
            return Action::Retry;
        if (code == ErrorCode::StaleLease) {
            Cancel();
            return Action::Cancel;
        }
        return Action::Report;
    }
};

struct ImeCaret {
    long left = 0;
    long top = 0;
    long bottom = 0;

    [[nodiscard]] bool Set(float x, float y, float height, long width, long rows) noexcept {
        if (width <= 0 || rows <= 0 || !_finite(x) || !_finite(y) || !_finite(height) || height <= 0)
            return false;
        auto pixel = [](double value, long limit) noexcept -> long {
            return value <= 0 ? 0 : value >= limit ? limit : static_cast<long>(value);
        };
        left = pixel(x, width - 1);
        top = pixel(y, rows - 1);
        bottom = pixel(static_cast<double>(y) + height, rows);
        if (bottom <= top)
            bottom = top + 1;
        return true;
    }
};

[[nodiscard]] inline bool PositionIme(HIMC context, const ImeCaret& caret) noexcept {
    COMPOSITIONFORM composition{};
    composition.dwStyle = CFS_POINT;
    composition.ptCurrentPos = {caret.left, caret.top};
    CANDIDATEFORM candidate{};
    candidate.dwStyle = CFS_EXCLUDE;
    candidate.ptCurrentPos = {caret.left, caret.bottom};
    candidate.rcArea = {caret.left, caret.top, caret.left + 1, caret.bottom};
    const BOOL moved = ImmSetCompositionWindow(context, &composition);
    const BOOL placed = ImmSetCandidateWindow(context, &candidate);
    return moved && placed;
}

} // namespace nova::windows
