#pragma once

#include <stdint.h>

namespace comparison {

// Logical viewport 960 x 540. Button (660,238,w,64), editor (100,100,200,40).
// Geometry and pointer coordinates below use physical pixels.
struct Input {
    int32_t width = 80;
    float scale = 1.0f;
    bool blocked = false;
    bool enabled = true;
    uint32_t key = 17;
    bool present = true;
};

struct Geometry {
    int32_t x = 0;
    int32_t y = 0;
    int32_t width = 0;
    int32_t height = 0;
    uint64_t version = 0;
    // Read from the actual visible binding. ASCII path, no quotes or backslashes.
    char source[256]{};
};

enum class EditOp : uint32_t { Focus, Preedit, Commit, Cancel, Read };

struct Text {
    bool requested = false;
    char committed[128]{};
    char preedit[128]{};
};

// Each executable links one implementation. Action zero means no callback.
// An expected failed presentation returns true with the previous layout visible.
[[nodiscard]] const char* Backend() noexcept;
[[nodiscard]] bool Open() noexcept;
[[nodiscard]] bool Layout(const Input& input) noexcept;
[[nodiscard]] bool Inspect(Geometry& out) noexcept;
[[nodiscard]] bool Pointer(bool down, int32_t x, int32_t y, uint32_t& action) noexcept;
[[nodiscard]] bool Edit(EditOp op, const char* utf8, Text& out) noexcept;
[[nodiscard]] bool Close() noexcept;

// Runs separately from timing in a fresh process, after Open and Layout(Input{}).
[[nodiscard]] bool Interaction() noexcept;

} // namespace comparison
