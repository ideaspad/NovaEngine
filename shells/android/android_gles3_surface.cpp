#include "android_gles3_surface.hpp"
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <android/native_window.h>
#include <limits.h>
#include <stdio.h>

namespace nova::mobile {
namespace {
constexpr char kVertex[] = R"(#version 300 es
uniform vec4 rect;
void main() {
    vec2 corner = vec2(gl_VertexID & 1, gl_VertexID >> 1) - 0.5;
    vec2 p = rect.xy + corner * rect.zw;
    gl_Position = vec4(p.x / 160.0 - 1.0, 1.0 - p.y / 96.0, 0.0, 1.0);
})";
constexpr char kFragment[] = R"(#version 300 es
precision mediump float;
uniform vec4 tint;
out vec4 color;
void main() { color = tint; }
)";

void CopyText(char* dst, size_t capacity, const char* src) {
    if (!dst || capacity == 0) {
        return;
    }
    snprintf(dst, capacity, "%s", src ? src : "");
}

bool IsFatalEglSurfaceError(EGLint err) noexcept {
    return err == EGL_CONTEXT_LOST || err == EGL_BAD_SURFACE || err == EGL_BAD_NATIVE_WINDOW ||
           err == EGL_BAD_CONTEXT;
}

void DrainGlErrors() noexcept {
    for (uint32_t i = 0; i < 16u; ++i) {
        if (glGetError() == GL_NO_ERROR) {
            break;
        }
    }
}

bool Compile(GLuint program, GLenum type, const char* text) {
    const GLuint shader = glCreateShader(type);
    if (!shader) {
        return false;
    }
    glShaderSource(shader, 1, &text, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok) {
        glAttachShader(program, shader);
    } else {
        char log[512]{};
        glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        __android_log_print(ANDROID_LOG_ERROR, "NovaShell", "shader: %s", log);
    }
    glDeleteShader(shader);
    return ok != 0;
}
} // namespace

struct EglState {
    ANativeWindow* window = nullptr;
    EGLDisplay display = EGL_NO_DISPLAY;
    bool eglInitialized = false;
    bool contextLost = false;
    EGLSurface surface = EGL_NO_SURFACE;
    EGLContext context = EGL_NO_CONTEXT;
    GLuint program = 0;
    GLint rect = -1;
    GLint tint = -1;
    EGLint width = 0;
    EGLint height = 0;
    Gles3SurfaceInfo info{};

    ~EglState() {
        if (display != EGL_NO_DISPLAY) {
            const bool isCurrentContext = (context != EGL_NO_CONTEXT && eglGetCurrentContext() == context);
            const bool isCurrentSurface =
                (surface != EGL_NO_SURFACE &&
                 (eglGetCurrentSurface(EGL_DRAW) == surface || eglGetCurrentSurface(EGL_READ) == surface));
            if (isCurrentContext && !contextLost && program != 0) {
                glDeleteProgram(program);
            }
            program = 0;
            if (eglGetCurrentDisplay() == display && (isCurrentContext || isCurrentSurface)) {
                eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            }
            if (surface != EGL_NO_SURFACE) {
                eglDestroySurface(display, surface);
                surface = EGL_NO_SURFACE;
            }
            if (context != EGL_NO_CONTEXT) {
                eglDestroyContext(display, context);
                context = EGL_NO_CONTEXT;
            }
            if (eglInitialized) {
                eglTerminate(display);
                eglInitialized = false;
            }
            display = EGL_NO_DISPLAY;
        }
        if (window) {
            ANativeWindow_release(window);
            window = nullptr;
        }
    }
};

Gles3Surface::Gles3Surface() = default;
Gles3Surface::~Gles3Surface() = default;
void Gles3Surface::Detach() { m_state.Reset(); }
bool Gles3Surface::IsAttached() const { return bool(m_state); }
uint32_t Gles3Surface::Width() const {
    return (m_state && m_state->width > 0) ? static_cast<uint32_t>(m_state->width) : 0u;
}
uint32_t Gles3Surface::Height() const {
    return (m_state && m_state->height > 0) ? static_cast<uint32_t>(m_state->height) : 0u;
}
Gles3SurfaceInfo Gles3Surface::Info() const {
    if (m_state) {
        return m_state->info;
    }
    Gles3SurfaceInfo empty{};
    empty.generation = m_generation;
    return empty;
}

bool Gles3Surface::Attach(AllocatorContext allocator, void* nativeWindow) {
    Detach();
    auto* window = static_cast<ANativeWindow*>(nativeWindow);
    if (!window) {
        return false;
    }
    if (!allocator.IsValid()) {
        ANativeWindow_release(window);
        return false;
    }
    auto state = MakeUnique<EglState>(allocator);
    if (!state) {
        ANativeWindow_release(window);
        return false;
    }
    state->window = window;
    state->display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    const EGLDisplay d = state->display;
    EGLint eglMajor = 0;
    EGLint eglMinor = 0;
    if (d == EGL_NO_DISPLAY || !eglInitialize(d, &eglMajor, &eglMinor)) {
        return false;
    }
    state->eglInitialized = true;
    if (!eglBindAPI(EGL_OPENGL_ES_API)) {
        return false;
    }
    const EGLint attrs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
    EGLConfig config{};
    EGLint count = 0;
    EGLint visual = 0;
    if (!eglChooseConfig(d, attrs, &config, 1, &count) || count != 1 ||
        !eglGetConfigAttrib(d, config, EGL_NATIVE_VISUAL_ID, &visual) ||
        ANativeWindow_setBuffersGeometry(window, 0, 0, visual) != 0) {
        return false;
    }
    const EGLint contextAttrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    state->context = eglCreateContext(d, config, EGL_NO_CONTEXT, contextAttrs);
    if (state->context == EGL_NO_CONTEXT) {
        return false;
    }
    state->surface = eglCreateWindowSurface(d, config, window, nullptr);
    if (state->surface == EGL_NO_SURFACE ||
        !eglMakeCurrent(d, state->surface, state->surface, state->context) ||
        !eglQuerySurface(d, state->surface, EGL_WIDTH, &state->width) ||
        !eglQuerySurface(d, state->surface, EGL_HEIGHT, &state->height) ||
        state->width < 1 || state->height < 1 ||
        !IsValidExtent(static_cast<uint32_t>(state->width), static_cast<uint32_t>(state->height))) {
        return false;
    }
    state->program = glCreateProgram();
    if (!state->program || !Compile(state->program, GL_VERTEX_SHADER, kVertex) ||
        !Compile(state->program, GL_FRAGMENT_SHADER, kFragment)) {
        return false;
    }
    glLinkProgram(state->program);
    GLint ok = 0;
    glGetProgramiv(state->program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512]{};
        glGetProgramInfoLog(state->program, sizeof(log), nullptr, log);
        __android_log_print(ANDROID_LOG_ERROR, "NovaShell", "program link: %s", log);
        return false;
    }
    state->rect = glGetUniformLocation(state->program, "rect");
    state->tint = glGetUniformLocation(state->program, "tint");
    if (state->rect < 0 || state->tint < 0) {
        return false;
    }
    const GLenum initErr = glGetError();
    if (initErr != GL_NO_ERROR) {
        ++m_totalGlErrors;
        DrainGlErrors();
        return false;
    }
    ++m_generation;
    state->info.attached = true;
    state->info.generation = m_generation;
    state->info.width = static_cast<uint32_t>(state->width);
    state->info.height = static_cast<uint32_t>(state->height);
    state->info.eglMajor = int32_t(eglMajor);
    state->info.eglMinor = int32_t(eglMinor);
    CopyText(state->info.eglVersion, sizeof(state->info.eglVersion), eglQueryString(d, EGL_VERSION));
    CopyText(state->info.glVersion, sizeof(state->info.glVersion),
             reinterpret_cast<const char*>(glGetString(GL_VERSION)));
    CopyText(state->info.glRenderer, sizeof(state->info.glRenderer),
             reinterpret_cast<const char*>(glGetString(GL_RENDERER)));
    CopyText(state->info.glVendor, sizeof(state->info.glVendor),
             reinterpret_cast<const char*>(glGetString(GL_VENDOR)));
    m_state = std::move(state);
    return true;
}

bool Gles3Surface::Present(const AndroidShell& shell) {
    if (!m_state || !shell.Running()) {
        return false;
    }
    auto& s = *m_state;
    if (s.contextLost || s.display == EGL_NO_DISPLAY || s.surface == EGL_NO_SURFACE ||
        s.context == EGL_NO_CONTEXT) {
        Detach();
        return false;
    }
    if (!eglMakeCurrent(s.display, s.surface, s.surface, s.context)) {
        const EGLint eglErr = eglGetError();
        if (eglErr != EGL_SUCCESS) {
            ++s.info.glErrorCount;
            s.info.lastGlError = static_cast<uint32_t>(eglErr);
            ++m_totalGlErrors;
        }
        __android_log_print(ANDROID_LOG_ERROR, "NovaShell", "egl_make_current_failed err=0x%x",
                            unsigned(eglErr));
        if (IsFatalEglSurfaceError(eglErr)) {
            s.contextLost = (eglErr == EGL_CONTEXT_LOST);
            Detach();
        }
        return false;
    }
    EGLint curWidth = 0;
    EGLint curHeight = 0;
    if (!eglQuerySurface(s.display, s.surface, EGL_WIDTH, &curWidth) ||
        !eglQuerySurface(s.display, s.surface, EGL_HEIGHT, &curHeight) ||
        curWidth < 1 || curHeight < 1 ||
        !IsValidExtent(static_cast<uint32_t>(curWidth), static_cast<uint32_t>(curHeight))) {
        const EGLint eglErr = eglGetError();
        if (eglErr != EGL_SUCCESS) {
            ++s.info.glErrorCount;
            s.info.lastGlError = static_cast<uint32_t>(eglErr);
            ++m_totalGlErrors;
        }
        if (IsFatalEglSurfaceError(eglErr)) {
            s.contextLost = (eglErr == EGL_CONTEXT_LOST);
            Detach();
        }
        return false;
    }
    s.width = curWidth;
    s.height = curHeight;
    s.info.width = static_cast<uint32_t>(curWidth);
    s.info.height = static_cast<uint32_t>(curHeight);

    const auto view = shell.Viewport();
    if (!IsValidExtent(view.width, view.height)) {
        return false;
    }
    const int64_t glY = static_cast<int64_t>(s.height) - static_cast<int64_t>(view.y) -
                        static_cast<int64_t>(view.height);
    if (glY < INT32_MIN || glY > INT32_MAX) {
        return false;
    }
    glViewport(static_cast<GLint>(view.x), static_cast<GLint>(glY),
               static_cast<GLsizei>(view.width), static_cast<GLsizei>(view.height));
    glClearColor(0.025f, 0.04f, 0.08f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(s.program);
    const auto instances = shell.Instances();
    for (size_t i = 0; i < instances.Size(); ++i) {
        const auto& quad = instances[i];
        const uint32_t c = quad.colorRGBA;
        glUniform4f(s.rect, quad.x, quad.y, quad.sx, quad.sy);
        glUniform4f(s.tint, (c & 255u) / 255.f, ((c >> 8) & 255u) / 255.f,
                    ((c >> 16) & 255u) / 255.f, (c >> 24) / 255.f);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    const GLenum err = glGetError();
    if (err != GL_NO_ERROR) {
        ++s.info.glErrorCount;
        s.info.lastGlError = uint32_t(err);
        ++m_totalGlErrors;
        DrainGlErrors();
        return false;
    }
    if (eglSwapBuffers(s.display, s.surface) != EGL_TRUE) {
        const EGLint eglErr = eglGetError();
        if (eglErr != EGL_SUCCESS) {
            ++s.info.glErrorCount;
            s.info.lastGlError = static_cast<uint32_t>(eglErr);
            ++m_totalGlErrors;
        }
        __android_log_print(ANDROID_LOG_ERROR, "NovaShell", "egl_swap_failed err=0x%x",
                            unsigned(eglErr));
        if (IsFatalEglSurfaceError(eglErr)) {
            s.contextLost = (eglErr == EGL_CONTEXT_LOST);
            Detach();
        }
        return false;
    }
    ++s.info.swapCount;
    ++m_totalSwaps;
    return true;
}
} // namespace nova::mobile
