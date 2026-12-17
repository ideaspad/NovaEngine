#include "foundation.hpp"
#include <GLES3/gl3.h>
#include <emscripten/html5.h>
#include <stdio.h>
#include <stdlib.h>

namespace {
nova::HeapAllocator heap;
using Context = EMSCRIPTEN_WEBGL_CONTEXT_HANDLE;
Context context;
GLuint program;
GLuint atlas;
GLint rect, mode;
struct Quad {
    float x, y, w, h;
};
Quad* sprites;
GLuint vao, instances;
constexpr unsigned kMax = 20000;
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

bool Attach(GLenum type, const char* src) {
    GLuint shader = glCreateShader(type);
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
    return ok;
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
    EmscriptenWebGLContextAttributes a;
    emscripten_webgl_init_context_attributes(&a);
    a.majorVersion = 2;
    a.antialias = a.depth = a.stencil = false;
    context = emscripten_webgl_create_context("#game", &a);
    if (context <= 0 || emscripten_webgl_make_context_current(context) != EMSCRIPTEN_RESULT_SUCCESS) {
        return -1;
    }
    program = glCreateProgram();
    if (!Attach(GL_VERTEX_SHADER, kVertex) || !Attach(GL_FRAGMENT_SHADER, kFragment)) {
        return -2;
    }
    glLinkProgram(program);
    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char info[512]{};
        glGetProgramInfoLog(program, sizeof(info), nullptr, info);
        fprintf(stderr, "%s\n", info);
        return -3;
    }
    rect = glGetUniformLocation(program, "rect");
    mode = glGetUniformLocation(program, "mode");
    glGenTextures(1, &atlas);
    glBindTexture(GL_TEXTURE_2D, atlas);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &instances);
    glBindBuffer(GL_ARRAY_BUFFER, instances);
    glBufferData(GL_ARRAY_BUFFER, kMax * sizeof(Quad), nullptr, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(Quad), nullptr);
    glVertexAttribDivisor(0, 1);
    glViewport(0, 0, 720, 1280);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    sprites = static_cast<Quad*>(heap.Context().AllocateRaw(kMax * sizeof(Quad), alignof(Quad)));
    return sprites && nova::FoundationVersionTag()[0] ? int(glGetError()) : -4;
}

extern "C" int active_bytes() { return int(heap.ActiveBytes()); }

extern "C" void scene(int x, int y) {
    Clear();
    glUniform1i(mode, 0);
    glUniform4f(rect, x - 32.f, y - 32.f, 64, 64);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

extern "C" int batch(unsigned count, unsigned frame) {
    if (!sprites || count > kMax || !count) {
        return -1;
    }
    Clear();
    for (unsigned i = 0; i < count; ++i) {
        sprites[i] = {float((i * 73 + frame) % 704), float((i * 137 + frame) % 1264), 16, 16};
    }
    glBindBuffer(GL_ARRAY_BUFFER, instances);
    glBufferSubData(GL_ARRAY_BUFFER, 0, count * sizeof(Quad), sprites);
    glUniform1i(mode, 1);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, count);
    return 0;
}

void Solid(GLuint geometry, int count, float x, float y) {
    glBindVertexArray(geometry);
    glUniform1i(mode, 2);
    glUniform4f(rect, x, y, 0, 0);
    glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_INT, nullptr);
}

void Label(float x, float y, float w, float h, const char* text) {
    glBindVertexArray(vao);
    glBindTexture(GL_TEXTURE_2D, atlas);
    glUniform1i(mode, 3);
    glUniform4f(rect, x, y, w, h);
    // Rasterise only the RmlUi text runs. Upload to the *same* WebGL2 context.
    EM_ASM({
        const c = Module.glyphCanvas || (Module.glyphCanvas = document.createElement('canvas'));
        c.width = $0;
        c.height = $1;
        const g = c.getContext('2d');
        g.textAlign = 'center';
        g.textBaseline = 'middle';
        g.font = 'bold 32px "Microsoft YaHei", sans-serif';
        g.fillStyle = 'white';
        g.fillText(UTF8ToString($2), c.width / 2, c.height / 2);
        GLctx.pixelStorei(GLctx.UNPACK_PREMULTIPLY_ALPHA_WEBGL, true);
        GLctx.texImage2D(GLctx.TEXTURE_2D, 0, GLctx.RGBA, GLctx.RGBA, GLctx.UNSIGNED_BYTE, c);
    }, int(w), int(h), text);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

extern "C" int release_graphics() {
    heap.Context().DeallocateRaw(sprites, kMax * sizeof(Quad), alignof(Quad));
    sprites = nullptr;
    glDeleteBuffers(1, &instances);
    glDeleteVertexArrays(1, &vao);
    glDeleteTextures(1, &atlas);
    glDeleteProgram(program);
    const GLenum error = glGetError();
    emscripten_webgl_destroy_context(context);
    return error ? -1 : int(heap.ActiveCount() + heap.ActiveBytes() +
        heap.InvalidDeallocationCount() + heap.CrossContextDeallocationCount());
}
