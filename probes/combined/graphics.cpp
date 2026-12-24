#include "foundation.hpp"
#include <GLES3/gl3.h>
#include <emscripten/html5.h>
#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

namespace {
nova::HeapAllocator heap;
using Context = EMSCRIPTEN_WEBGL_CONTEXT_HANDLE;
Context context = 0;
GLuint program = 0;
GLuint atlas = 0;
GLint rect = -1;
GLint mode = -1;
bool booted = false;

struct Quad {
    float x, y, w, h;
};

Quad* sprites = nullptr;
GLuint vao = 0;
GLuint instances = 0;
constexpr unsigned kMax = 20000u;
constexpr int kMaxLabelDim = 4096;
constexpr size_t kSpriteBufferBytes = size_t(kMax) * sizeof(Quad);

static_assert(kMax > 0u, "kMax must be positive");
static_assert(kMax <= SIZE_MAX / sizeof(Quad), "sprite buffer byte count overflow");
static_assert(kSpriteBufferBytes <= size_t(INT32_MAX), "sprite buffer exceeds GLsizeiptr int32 bound");

constexpr char kVertex[] = R"(#version 300 es
uniform vec4 rect;
uniform int mode;
layout(location=0) in vec4 instance;
layout(location=1) in vec2 xy;
layout(location=2) in vec4 rgba;
out vec2 uv;
out vec4 color;
void main(){
    uv=vec2(gl_VertexID & 1,(gl_VertexID >> 1) & 1);
    vec4 q=(mode==1)?instance:rect;
    vec2 p=q.xy+uv*q.zw;
    if(mode==2) p=xy+rect.xy;
    gl_Position=vec4(p.x/360.-1.,1.-p.y/640.,0.,1.);
    color=rgba;
})";

constexpr char kFragment[] = R"(#version 300 es
precision highp float;
precision highp int;
in vec4 color;
in vec2 uv;
uniform int mode;
uniform sampler2D glyphs;
out vec4 outColor;
void main(){
    if(mode==3) outColor=texture(glyphs,uv);
    else if(mode==2) outColor=color;
    else outColor=vec4(0.18,0.86,0.65,1.);
})";

bool IsReady() noexcept {
    return booted && context > 0 && program != 0 && vao != 0 && atlas != 0 &&
           instances != 0 && rect >= 0 && mode >= 0 && sprites != nullptr;
}

int SaturateSizeToInt(size_t value) noexcept {
    return value > size_t(INT_MAX) ? INT_MAX : int(value);
}

GLenum CleanupGraphics() noexcept {
    if (sprites != nullptr) {
        heap.Context().DeallocateRaw(sprites, kSpriteBufferBytes, alignof(Quad));
        sprites = nullptr;
    }
    GLenum error = GL_NO_ERROR;
    if (context > 0) {
        if (instances != 0) {
            glDeleteBuffers(1, &instances);
            instances = 0;
        }
        if (vao != 0) {
            glDeleteVertexArrays(1, &vao);
            vao = 0;
        }
        if (atlas != 0) {
            glDeleteTextures(1, &atlas);
            atlas = 0;
        }
        if (program != 0) {
            glDeleteProgram(program);
            program = 0;
        }
        error = glGetError();
        emscripten_webgl_destroy_context(context);
        context = 0;
    } else {
        instances = 0;
        vao = 0;
        atlas = 0;
        program = 0;
    }
    rect = -1;
    mode = -1;
    booted = false;
    return error;
}

bool Attach(GLenum type, const char* src) {
    if (!src || program == 0) {
        return false;
    }
    GLuint shader = glCreateShader(type);
    if (shader == 0) {
        return false;
    }
    glShaderSource(shader, 1, &src, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok) {
        glAttachShader(program, shader);
    } else {
        char info[512]{};
        glGetShaderInfoLog(shader, sizeof(info), nullptr, info);
        fprintf(stderr, "%s\n", info);
    }
    glDeleteShader(shader);
    return ok != 0;
}

void Clear() {
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.04f, 0.08f, 0.15f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(program);
    glBindVertexArray(vao);
}
} // namespace

extern "C" int boot() {
    if (booted || context > 0 || sprites != nullptr || program != 0) {
        return -1;
    }
    EmscriptenWebGLContextAttributes a;
    emscripten_webgl_init_context_attributes(&a);
    a.majorVersion = 2;
    a.antialias = a.depth = a.stencil = false;
    context = emscripten_webgl_create_context("#game", &a);
    if (context <= 0) {
        context = 0;
        return -1;
    }
    if (emscripten_webgl_make_context_current(context) != EMSCRIPTEN_RESULT_SUCCESS) {
        CleanupGraphics();
        return -1;
    }
    program = glCreateProgram();
    if (program == 0 || !Attach(GL_VERTEX_SHADER, kVertex) || !Attach(GL_FRAGMENT_SHADER, kFragment)) {
        CleanupGraphics();
        return -2;
    }
    glLinkProgram(program);
    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char info[512]{};
        glGetProgramInfoLog(program, sizeof(info), nullptr, info);
        fprintf(stderr, "%s\n", info);
        CleanupGraphics();
        return -3;
    }
    rect = glGetUniformLocation(program, "rect");
    mode = glGetUniformLocation(program, "mode");
    if (rect < 0 || mode < 0) {
        CleanupGraphics();
        return -3;
    }
    const GLint glyphs = glGetUniformLocation(program, "glyphs");
    glUseProgram(program);
    if (glyphs >= 0) {
        glUniform1i(glyphs, 0);
    }
    glGenTextures(1, &atlas);
    glGenVertexArrays(1, &vao);
    glGenBuffers(1, &instances);
    if (atlas == 0 || vao == 0 || instances == 0) {
        CleanupGraphics();
        return -4;
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, atlas);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, instances);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(kSpriteBufferBytes), nullptr, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(Quad), nullptr);
    glVertexAttribDivisor(0, 1);
    glViewport(0, 0, 720, 1280);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    sprites = static_cast<Quad*>(heap.Context().AllocateRaw(kSpriteBufferBytes, alignof(Quad)));
    const char* versionTag = nova::FoundationVersionTag();
    if (!sprites || !versionTag || versionTag[0] == '\0') {
        CleanupGraphics();
        return -4;
    }
    const GLenum err = glGetError();
    if (err != GL_NO_ERROR) {
        CleanupGraphics();
        return int(err);
    }
    booted = true;
    return 0;
}

extern "C" int active_bytes() { return SaturateSizeToInt(heap.ActiveBytes()); }

extern "C" void scene(int x, int y) {
    if (!IsReady()) {
        return;
    }
    Clear();
    glUniform1i(mode, 0);
    glUniform4f(rect, float(x) - 32.f, float(y) - 32.f, 64.f, 64.f);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

extern "C" int batch(unsigned count, unsigned frame) {
    if (!IsReady() || count > kMax || count == 0u) {
        return -1;
    }
    Clear();
    for (unsigned i = 0u; i < count; ++i) {
        const uint64_t sx = (uint64_t(i) * 73ULL + uint64_t(frame)) % 704ULL;
        const uint64_t sy = (uint64_t(i) * 137ULL + uint64_t(frame)) % 1264ULL;
        sprites[i] = {float(sx), float(sy), 16.f, 16.f};
    }
    glBindBuffer(GL_ARRAY_BUFFER, instances);
    glBufferSubData(GL_ARRAY_BUFFER, 0, GLsizeiptr(size_t(count) * sizeof(Quad)), sprites);
    glUniform1i(mode, 1);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, GLsizei(count));
    return 0;
}

void Solid(GLuint geometry, int count, float x, float y) {
    if (!IsReady() || geometry == 0 || count <= 0 || !isfinite(x) || !isfinite(y)) {
        return;
    }
    glBindVertexArray(geometry);
    glUniform1i(mode, 2);
    glUniform4f(rect, x, y, 0.f, 0.f);
    glDrawElements(GL_TRIANGLES, GLsizei(count), GL_UNSIGNED_INT, nullptr);
}

void Label(float x, float y, float w, float h, const char* text) {
    if (!IsReady() || !text || !isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h)) {
        return;
    }
    if (w < 1.f || h < 1.f || w > float(kMaxLabelDim) || h > float(kMaxLabelDim)) {
        return;
    }
    const int iw = int(w);
    const int ih = int(h);
    if (iw <= 0 || ih <= 0 || iw > kMaxLabelDim || ih > kMaxLabelDim) {
        return;
    }
    glBindVertexArray(vao);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, atlas);
    glUniform1i(mode, 3);
    glUniform4f(rect, x, y, w, h);
    // Rasterise only the RmlUi text runs. Upload to the *same* WebGL2 context.
    EM_ASM({
        const c = Module.glyphCanvas || (Module.glyphCanvas = document.createElement('canvas'));
        c.width = $0;
        c.height = $1;
        const g = c.getContext('2d');
        if (!g || !GLctx) return;
        g.textAlign = 'center';
        g.textBaseline = 'middle';
        g.font = 'bold 32px "Microsoft YaHei", sans-serif';
        g.fillStyle = 'white';
        g.fillText(UTF8ToString($2), c.width / 2, c.height / 2);
        GLctx.pixelStorei(GLctx.UNPACK_PREMULTIPLY_ALPHA_WEBGL, true);
        GLctx.texImage2D(GLctx.TEXTURE_2D, 0, GLctx.RGBA, GLctx.RGBA, GLctx.UNSIGNED_BYTE, c);
    }, iw, ih, text);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

extern "C" int release_graphics() {
    const GLenum error = CleanupGraphics();
    if (error != GL_NO_ERROR) {
        return -1;
    }
    const size_t leaks = heap.ActiveCount() + heap.ActiveBytes() +
        heap.InvalidDeallocationCount() + heap.CrossContextDeallocationCount();
    return SaturateSizeToInt(leaks);
}
