#pragma once

#include "android_shell.hpp"

namespace nova::mobile {
struct EglState;

struct Gles3SurfaceInfo {
    bool attached = false;
    uint32_t generation = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    int32_t eglMajor = 0;
    int32_t eglMinor = 0;
    uint32_t swapCount = 0;
    uint32_t glErrorCount = 0;
    uint32_t lastGlError = 0;
    char eglVersion[64]{};
    char glVersion[128]{};
    char glRenderer[128]{};
    char glVendor[128]{};
};

// All GL operations belong to the Activity UI thread. Attach takes ownership
// of one ANativeWindow reference, including on failure. Detach is idempotent.
// Present detaches automatically on EGL_CONTEXT_LOST or lost window surfaces.
class Gles3Surface {
public:
    static constexpr uint32_t kMaxSurfaceDimension = 32768u;

    [[nodiscard]] static constexpr bool IsValidExtent(uint32_t width, uint32_t height) noexcept {
        return width >= 1u && height >= 1u && width <= kMaxSurfaceDimension && height <= kMaxSurfaceDimension;
    }

    Gles3Surface();
    ~Gles3Surface();
    Gles3Surface(const Gles3Surface&) = delete;
    Gles3Surface& operator=(const Gles3Surface&) = delete;
    Gles3Surface(Gles3Surface&&) = delete;
    Gles3Surface& operator=(Gles3Surface&&) = delete;
    [[nodiscard]] bool Attach(AllocatorContext allocator, void* nativeWindow);
    void Detach();
    [[nodiscard]] bool Present(const AndroidShell& shell);
    bool IsAttached() const;
    uint32_t Width() const;
    uint32_t Height() const;
    uint32_t Generation() const { return m_generation; }
    uint32_t TotalSwaps() const { return m_totalSwaps; }
    uint32_t TotalGlErrors() const { return m_totalGlErrors; }
    Gles3SurfaceInfo Info() const;

private:
    Unique<EglState> m_state;
    uint32_t m_generation = 0;
    uint32_t m_totalSwaps = 0;
    uint32_t m_totalGlErrors = 0;
};
} // namespace nova::mobile
