// Live Android EGL 1.4 + OpenGL ES 3.0/3.2 Hardware Render & Context-Recovery Probe.
// Strict zero-STL C++20 (ADR-0012). Runs headless via EGL pbuffer on physical Android devices.

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace {

GLuint CompileShader(GLenum type, const char* src) noexcept {
    GLuint s = glCreateShader(type);
    if (!s) {
        return 0u;
    }
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = GL_FALSE;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512]{};
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        fprintf(stderr, "GLES3 shader compile error: %s\n", log);
        glDeleteShader(s);
        return 0u;
    }
    return s;
}

bool RenderAndReadbackPass(EGLDisplay dpy, EGLConfig cfg, uint32_t passIndex, uint8_t rByte, uint8_t gByte,
                           uint8_t bByte, bool printDriverInfo) noexcept {
    const EGLint pbufAttribs[] = {
        EGL_WIDTH, 64,
        EGL_HEIGHT, 64,
        EGL_NONE,
    };
    EGLSurface surf = eglCreatePbufferSurface(dpy, cfg, pbufAttribs);
    if (surf == EGL_NO_SURFACE) {
        fprintf(stderr, "FAIL pass=%u eglCreatePbufferSurface err=0x%04X\n", passIndex, eglGetError());
        return false;
    }

    const EGLint ctxAttribs[] = {
        EGL_CONTEXT_CLIENT_VERSION, 3,
        EGL_NONE,
    };
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctxAttribs);
    if (ctx == EGL_NO_CONTEXT) {
        fprintf(stderr, "FAIL pass=%u eglCreateContext err=0x%04X\n", passIndex, eglGetError());
        eglDestroySurface(dpy, surf);
        return false;
    }

    if (!eglMakeCurrent(dpy, surf, surf, ctx)) {
        fprintf(stderr, "FAIL pass=%u eglMakeCurrent err=0x%04X\n", passIndex, eglGetError());
        eglDestroyContext(dpy, ctx);
        eglDestroySurface(dpy, surf);
        return false;
    }

    if (printDriverInfo) {
        const char* vendor = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
        const char* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
        const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
        const char* glsl = reinterpret_cast<const char*>(glGetString(GL_SHADING_LANGUAGE_VERSION));
        printf("GLES3_DEVICE vendor=\"%s\" renderer=\"%s\" version=\"%s\" glsl=\"%s\"\n",
               vendor ? vendor : "", renderer ? renderer : "", version ? version : "", glsl ? glsl : "");
    }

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

    GLuint vs = CompileShader(GL_VERTEX_SHADER, vsSrc);
    GLuint fs = CompileShader(GL_FRAGMENT_SHADER, fsSrc);
    GLuint prog = 0u;
    bool ok = (vs != 0u && fs != 0u);
    if (ok) {
        prog = glCreateProgram();
        glAttachShader(prog, vs);
        glAttachShader(prog, fs);
        glLinkProgram(prog);
        GLint linked = GL_FALSE;
        glGetProgramiv(prog, GL_LINK_STATUS, &linked);
        if (!linked) {
            char log[512]{};
            glGetProgramInfoLog(prog, sizeof(log), nullptr, log);
            fprintf(stderr, "GLES3 link error: %s\n", log);
            ok = false;
        }
    }

    GLuint vao = 0u;
    GLuint vbo = 0u;
    uint8_t pixels[4] = {0u, 0u, 0u, 0u};
    GLenum glErr = GL_NO_ERROR;
    if (ok) {
        const float tri[6] = {-1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f};
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glGenBuffers(1, &vbo);
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glBufferData(GL_ARRAY_BUFFER, sizeof(tri), tri, GL_STATIC_DRAW);
        glEnableVertexAttribArray(0u);
        glVertexAttribPointer(0u, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);

        glViewport(0, 0, 64, 64);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        glUseProgram(prog);
        const GLint loc = glGetUniformLocation(prog, "uColor");
        glUniform4f(loc, static_cast<float>(rByte) / 255.0f, static_cast<float>(gByte) / 255.0f,
                    static_cast<float>(bByte) / 255.0f, 1.0f);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glFinish();
        glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        glErr = glGetError();

        const int dr = static_cast<int>(pixels[0]) - static_cast<int>(rByte);
        const int dg = static_cast<int>(pixels[1]) - static_cast<int>(gByte);
        const int db = static_cast<int>(pixels[2]) - static_cast<int>(bByte);
        const bool colorMatch = (dr >= -1 && dr <= 1 && dg >= -1 && dg <= 1 && db >= -1 && db <= 1 && pixels[3] == 255u);
        ok = (glErr == GL_NO_ERROR) && colorMatch;

        glDeleteBuffers(1, &vbo);
        glDeleteVertexArrays(1, &vao);
    }

    if (prog) {
        glDeleteProgram(prog);
    }
    if (vs) {
        glDeleteShader(vs);
    }
    if (fs) {
        glDeleteShader(fs);
    }

    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, ctx);
    eglDestroySurface(dpy, surf);

    printf("GLES3_PASS index=%u status=%s rgba=(%u,%u,%u,%u) expect=(%u,%u,%u,255) gl_err=0x%04X\n",
           passIndex, ok ? "PASS" : "FAIL", pixels[0], pixels[1], pixels[2], pixels[3], rByte, gByte, bByte, glErr);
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
    if (!eglInitialize(dpy, &major, &minor)) {
        fprintf(stderr, "FATAL: eglInitialize failed err=0x%04X\n", eglGetError());
        return 1;
    }
    printf("GLES3_EGL version=%d.%d\n", major, minor);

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
    if (!eglChooseConfig(dpy, cfgAttribs, &cfg, 1, &numCfg) || numCfg < 1) {
        fprintf(stderr, "FATAL: eglChooseConfig failed err=0x%04X num=%d\n", eglGetError(), numCfg);
        eglTerminate(dpy);
        return 1;
    }

    // Pass 1: cold render; Pass 2: destroy & recreate EGL context/surface recovery check.
    const bool p1 = RenderAndReadbackPass(dpy, cfg, 1u, 64u, 192u, 128u, true);
    const bool p2 = RenderAndReadbackPass(dpy, cfg, 2u, 224u, 96u, 48u, false);
    eglTerminate(dpy);

    const bool ok = p1 && p2;
    printf("GLES3_DEVICE_PROBE result=%s cold_pass=%s recovery_pass=%s\n",
           ok ? "PASS" : "FAIL", p1 ? "PASS" : "FAIL", p2 ? "PASS" : "FAIL");
    return ok ? 0 : 2;
}
