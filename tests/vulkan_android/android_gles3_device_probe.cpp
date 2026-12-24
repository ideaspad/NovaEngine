// Live Android EGL 1.4 + OpenGL ES 3.0/3.2 Hardware Render & Context-Recovery Probe.
// Strict zero-STL C++20 (ADR-0012). Runs headless via EGL pbuffer on physical Android devices.

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <stdint.h>
#include <stdio.h>

namespace {

constexpr EGLint kPbufferWidth = 64;
constexpr EGLint kPbufferHeight = 64;
constexpr GLint kReadPixelX = 32;
constexpr GLint kReadPixelY = 32;
constexpr uint32_t kMaxGlErrorDrain = 16u;

static_assert(kPbufferWidth > 0 && kPbufferHeight > 0, "pbuffer extent must be positive");
static_assert(kReadPixelX >= 0 && kReadPixelX < kPbufferWidth, "readback X must be inside pbuffer");
static_assert(kReadPixelY >= 0 && kReadPixelY < kPbufferHeight, "readback Y must be inside pbuffer");

[[nodiscard]] GLenum DrainGlErrors() noexcept {
    GLenum firstErr = GL_NO_ERROR;
    for (uint32_t i = 0u; i < kMaxGlErrorDrain; ++i) {
        const GLenum err = glGetError();
        if (err == GL_NO_ERROR) {
            break;
        }
        if (firstErr == GL_NO_ERROR) {
            firstErr = err;
        }
    }
    return firstErr;
}

[[nodiscard]] GLuint CompileShader(GLenum type, const char* src) noexcept {
    if (src == nullptr || src[0] == '\0') {
        fprintf(stderr, "GLES3 shader compile error: null or empty source\n");
        return 0u;
    }
    const GLuint shader = glCreateShader(type);
    if (shader == 0u) {
        fprintf(stderr, "GLES3 glCreateShader failed err=0x%04X\n", static_cast<unsigned int>(DrainGlErrors()));
        return 0u;
    }
    glShaderSource(shader, 1, &src, nullptr);
    glCompileShader(shader);
    GLint compiled = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (compiled == GL_FALSE) {
        char log[512]{};
        glGetShaderInfoLog(shader, static_cast<GLsizei>(sizeof(log) - 1u), nullptr, log);
        log[sizeof(log) - 1u] = '\0';
        fprintf(stderr, "GLES3 shader compile error: %s\n", log);
        glDeleteShader(shader);
        return 0u;
    }
    return shader;
}

[[nodiscard]] bool RenderAndReadbackPass(EGLDisplay dpy, EGLConfig cfg, uint32_t passIndex, uint8_t rByte,
                                         uint8_t gByte, uint8_t bByte, bool printDriverInfo) noexcept {
    if (dpy == EGL_NO_DISPLAY || cfg == nullptr) {
        fprintf(stderr, "FAIL pass=%u invalid EGLDisplay or EGLConfig\n", static_cast<unsigned int>(passIndex));
        return false;
    }

    const EGLint pbufAttribs[] = {
        EGL_WIDTH, kPbufferWidth,
        EGL_HEIGHT, kPbufferHeight,
        EGL_NONE,
    };
    EGLSurface surf = eglCreatePbufferSurface(dpy, cfg, pbufAttribs);
    if (surf == EGL_NO_SURFACE) {
        fprintf(stderr, "FAIL pass=%u eglCreatePbufferSurface err=0x%04X\n",
                static_cast<unsigned int>(passIndex), static_cast<unsigned int>(eglGetError()));
        return false;
    }

    EGLint actualWidth = 0;
    EGLint actualHeight = 0;
    if (eglQuerySurface(dpy, surf, EGL_WIDTH, &actualWidth) == EGL_FALSE ||
        eglQuerySurface(dpy, surf, EGL_HEIGHT, &actualHeight) == EGL_FALSE ||
        actualWidth < kPbufferWidth || actualHeight < kPbufferHeight) {
        fprintf(stderr, "FAIL pass=%u invalid pbuffer extent (%d x %d) err=0x%04X\n",
                static_cast<unsigned int>(passIndex), static_cast<int>(actualWidth), static_cast<int>(actualHeight),
                static_cast<unsigned int>(eglGetError()));
        (void)eglDestroySurface(dpy, surf);
        return false;
    }

    const EGLint ctxAttribs[] = {
        EGL_CONTEXT_CLIENT_VERSION, 3,
        EGL_NONE,
    };
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctxAttribs);
    if (ctx == EGL_NO_CONTEXT) {
        fprintf(stderr, "FAIL pass=%u eglCreateContext err=0x%04X\n",
                static_cast<unsigned int>(passIndex), static_cast<unsigned int>(eglGetError()));
        (void)eglDestroySurface(dpy, surf);
        return false;
    }

    if (eglMakeCurrent(dpy, surf, surf, ctx) == EGL_FALSE) {
        fprintf(stderr, "FAIL pass=%u eglMakeCurrent err=0x%04X\n",
                static_cast<unsigned int>(passIndex), static_cast<unsigned int>(eglGetError()));
        (void)eglDestroyContext(dpy, ctx);
        (void)eglDestroySurface(dpy, surf);
        return false;
    }

    if (printDriverInfo) {
        const char* vendor = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
        const char* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
        const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
        const char* glsl = reinterpret_cast<const char*>(glGetString(GL_SHADING_LANGUAGE_VERSION));
        printf("GLES3_DEVICE vendor=\"%s\" renderer=\"%s\" version=\"%s\" glsl=\"%s\"\n",
               vendor != nullptr ? vendor : "", renderer != nullptr ? renderer : "",
               version != nullptr ? version : "", glsl != nullptr ? glsl : "");
    }

    // Drain any pre-existing errors before recording pass errors.
    (void)DrainGlErrors();

    const char* vsSrc =
        "#version 300 es\n"
        "layout(location = 0) in vec2 aPos;\n"
        "void main() { gl_Position = vec4(aPos, 0.0, 1.0); }\n";
    const char* fsSrc =
        "#version 300 es\n"
        "precision mediump float;\n"
        "uniform vec4 uColor;\n"
        "out vec4 oColor;\n"
        "void main() { oColor = uColor; }\n";

    const GLuint vs = CompileShader(GL_VERTEX_SHADER, vsSrc);
    const GLuint fs = CompileShader(GL_FRAGMENT_SHADER, fsSrc);
    GLuint prog = 0u;
    bool ok = (vs != 0u && fs != 0u);
    if (ok) {
        prog = glCreateProgram();
        if (prog == 0u) {
            fprintf(stderr, "GLES3 glCreateProgram failed err=0x%04X\n", static_cast<unsigned int>(DrainGlErrors()));
            ok = false;
        } else {
            glAttachShader(prog, vs);
            glAttachShader(prog, fs);
            glLinkProgram(prog);
            GLint linked = GL_FALSE;
            glGetProgramiv(prog, GL_LINK_STATUS, &linked);
            if (linked == GL_FALSE) {
                char log[512]{};
                glGetProgramInfoLog(prog, static_cast<GLsizei>(sizeof(log) - 1u), nullptr, log);
                log[sizeof(log) - 1u] = '\0';
                fprintf(stderr, "GLES3 link error: %s\n", log);
                ok = false;
            }
        }
    }

    GLuint vao = 0u;
    GLuint vbo = 0u;
    uint8_t pixels[4] = {0u, 0u, 0u, 0u};
    GLenum glErr = GL_NO_ERROR;
    if (ok) {
        const float tri[6] = {-1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f};
        glGenVertexArrays(1, &vao);
        glGenBuffers(1, &vbo);
        if (vao == 0u || vbo == 0u) {
            glErr = DrainGlErrors();
            fprintf(stderr, "FAIL pass=%u glGenVertexArrays/glGenBuffers failed (vao=%u vbo=%u err=0x%04X)\n",
                    static_cast<unsigned int>(passIndex), static_cast<unsigned int>(vao),
                    static_cast<unsigned int>(vbo), static_cast<unsigned int>(glErr));
            ok = false;
        } else {
            glBindVertexArray(vao);
            glBindBuffer(GL_ARRAY_BUFFER, vbo);
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeof(tri)), tri, GL_STATIC_DRAW);
            glEnableVertexAttribArray(0u);
            glVertexAttribPointer(0u, 2, GL_FLOAT, GL_FALSE, static_cast<GLsizei>(2u * sizeof(float)), nullptr);

            glViewport(0, 0, static_cast<GLsizei>(kPbufferWidth), static_cast<GLsizei>(kPbufferHeight));
            glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);

            glUseProgram(prog);
            const GLint loc = glGetUniformLocation(prog, "uColor");
            if (loc < 0) {
                glErr = DrainGlErrors();
                fprintf(stderr, "FAIL pass=%u uniform uColor not found\n", static_cast<unsigned int>(passIndex));
                ok = false;
            } else {
                glUniform4f(loc, static_cast<float>(rByte) / 255.0f, static_cast<float>(gByte) / 255.0f,
                            static_cast<float>(bByte) / 255.0f, 1.0f);
                glDrawArrays(GL_TRIANGLES, 0, 3);
                glFinish();
                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                glReadPixels(kReadPixelX, kReadPixelY, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
                glErr = DrainGlErrors();

                const int dr = static_cast<int>(pixels[0]) - static_cast<int>(rByte);
                const int dg = static_cast<int>(pixels[1]) - static_cast<int>(gByte);
                const int db = static_cast<int>(pixels[2]) - static_cast<int>(bByte);
                const bool colorMatch =
                    (dr >= -1 && dr <= 1 && dg >= -1 && dg <= 1 && db >= -1 && db <= 1 && pixels[3] == 255u);
                ok = (glErr == GL_NO_ERROR) && colorMatch;
            }
        }
    }

    glUseProgram(0u);
    if (vbo != 0u) {
        glBindBuffer(GL_ARRAY_BUFFER, 0u);
        glDeleteBuffers(1, &vbo);
    }
    if (vao != 0u) {
        glBindVertexArray(0u);
        glDeleteVertexArrays(1, &vao);
    }
    if (prog != 0u) {
        if (vs != 0u) {
            glDetachShader(prog, vs);
        }
        if (fs != 0u) {
            glDetachShader(prog, fs);
        }
        glDeleteProgram(prog);
    }
    if (vs != 0u) {
        glDeleteShader(vs);
    }
    if (fs != 0u) {
        glDeleteShader(fs);
    }

    const EGLBoolean unbindOk = eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    const EGLBoolean destroyCtxOk = eglDestroyContext(dpy, ctx);
    const EGLBoolean destroySurfOk = eglDestroySurface(dpy, surf);
    if (unbindOk == EGL_FALSE || destroyCtxOk == EGL_FALSE || destroySurfOk == EGL_FALSE) {
        fprintf(stderr, "FAIL pass=%u EGL teardown failed (unbind=%d ctx=%d surf=%d err=0x%04X)\n",
                static_cast<unsigned int>(passIndex), static_cast<int>(unbindOk), static_cast<int>(destroyCtxOk),
                static_cast<int>(destroySurfOk), static_cast<unsigned int>(eglGetError()));
        ok = false;
    }

    printf("GLES3_PASS index=%u status=%s rgba=(%u,%u,%u,%u) expect=(%u,%u,%u,255) gl_err=0x%04X\n",
           static_cast<unsigned int>(passIndex), ok ? "PASS" : "FAIL",
           static_cast<unsigned int>(pixels[0]), static_cast<unsigned int>(pixels[1]),
           static_cast<unsigned int>(pixels[2]), static_cast<unsigned int>(pixels[3]),
           static_cast<unsigned int>(rByte), static_cast<unsigned int>(gByte),
           static_cast<unsigned int>(bByte), static_cast<unsigned int>(glErr));
    return ok;
}

} // namespace

int main() {
    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (dpy == EGL_NO_DISPLAY) {
        fprintf(stderr, "FATAL: eglGetDisplay failed\n");
        return 1;
    }
    EGLint major = 0;
    EGLint minor = 0;
    if (eglInitialize(dpy, &major, &minor) == EGL_FALSE) {
        fprintf(stderr, "FATAL: eglInitialize failed err=0x%04X\n", static_cast<unsigned int>(eglGetError()));
        return 1;
    }
    printf("GLES3_EGL version=%d.%d\n", static_cast<int>(major), static_cast<int>(minor));
    if (major < 1 || (major == 1 && minor < 4)) {
        fprintf(stderr, "FATAL: EGL 1.4+ required, got %d.%d\n", static_cast<int>(major), static_cast<int>(minor));
        (void)eglTerminate(dpy);
        return 1;
    }
    if (eglBindAPI(EGL_OPENGL_ES_API) == EGL_FALSE) {
        fprintf(stderr, "FATAL: eglBindAPI(EGL_OPENGL_ES_API) failed err=0x%04X\n",
                static_cast<unsigned int>(eglGetError()));
        (void)eglTerminate(dpy);
        return 1;
    }

    const EGLint cfgAttribs[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_NONE,
    };
    EGLConfig cfg = nullptr;
    EGLint numCfg = 0;
    if (eglChooseConfig(dpy, cfgAttribs, &cfg, 1, &numCfg) == EGL_FALSE || numCfg < 1 || cfg == nullptr) {
        fprintf(stderr, "FATAL: eglChooseConfig failed err=0x%04X num=%d\n",
                static_cast<unsigned int>(eglGetError()), static_cast<int>(numCfg));
        (void)eglTerminate(dpy);
        return 1;
    }

    // Pass 1: cold render; Pass 2: destroy & recreate EGL context/surface recovery check.
    const bool p1 = RenderAndReadbackPass(dpy, cfg, 1u, 64u, 192u, 128u, true);
    const bool p2 = RenderAndReadbackPass(dpy, cfg, 2u, 224u, 96u, 48u, false);
    const bool termOk = (eglTerminate(dpy) != EGL_FALSE);
    if (!termOk) {
        fprintf(stderr, "FAIL: eglTerminate failed err=0x%04X\n", static_cast<unsigned int>(eglGetError()));
    }

    const bool ok = p1 && p2 && termOk;
    printf("GLES3_DEVICE_PROBE result=%s cold_pass=%s recovery_pass=%s\n",
           ok ? "PASS" : "FAIL", p1 ? "PASS" : "FAIL", p2 ? "PASS" : "FAIL");
    return ok ? 0 : 2;
}
