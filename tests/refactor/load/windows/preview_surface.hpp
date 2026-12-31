#pragma once

#include "project.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace rfload {
struct Receipt {
    uint64_t device = 0;
    uint64_t target = 0;
    uint64_t targetGeneration = 0;
    uint64_t epoch = 0;
    uint64_t value = 0;
    uint64_t textureGeneration = 0;
    uint64_t submission = 0;
    uint64_t present = 0;
    uint32_t vendor = 0;
    uint32_t adapter = 0;
    bool submitted = false;
    bool readback = false;
    bool presented = false;
};

// Single owner thread. Keep the window and empty resource service alive up to Close.
[[nodiscard]] bool Open(HWND window, uint32_t width, uint32_t height, nova::RuntimeToken runtime,
                        nova::resources::Store& store) noexcept;

// Borrow PNG bytes only during this call. Prepare at most one replacement before
// BeginFrame. Discard cancels the pending binding without retiring the live one.
[[nodiscard]] bool Stage(const uint8_t* png, uint32_t size, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                         bool failUpload) noexcept;
void Discard() noexcept;

// Submit callback only. RGBA8 is tightly packed and valid only on receipt.readback.
// A candidate becomes current on successful submission, readback and presentation.
[[nodiscard]] bool Present(nova::FrameToken frame, const nova::project::FrameOutput& output, bool useCandidate,
                           bool failPresent, uint8_t* rgba, uint32_t bytes, Receipt& receipt) noexcept;
[[nodiscard]] bool Close() noexcept;
} // namespace rfload
