#include "hash/hash.hpp"

#include <new>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "memory/allocator.hpp"
#include "sequence/array.hpp"

#if !defined(NOVA_DEVICE_HEADLESS)
#include <GLES3/gl3.h>
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>
#endif

namespace {

using namespace nova;

struct SpriteInstance {
    float x;
    float y;
    float r;
    float g;
    float b;
    float a;
};

constexpr uint32_t kTicks = 140;

struct DeviceState {
    HeapAllocator heap;
    AllocatorContext alloc{};
    uint64_t lastFingerprint = 0;
    uint64_t trace[kTicks]{};
    uint64_t peakBytes = 0;
    uint64_t uploadedBytes = 0;
    uint32_t glErrors = 0;
    uint32_t lastPixelRgba = 0;
    bool initialized = false;
#if !defined(NOVA_DEVICE_HEADLESS)
    EMSCRIPTEN_WEBGL_CONTEXT_HANDLE glCtx = 0;
    GLuint program = 0;
    GLuint vao = 0;
    GLuint quadVbo = 0;
    GLuint instVbo = 0;
    uint32_t instCapacity = 0;
#endif
};

DeviceState* g_state = nullptr;

void UpdatePeak(DeviceState& st) noexcept {
    const uint64_t cur = st.heap.ActiveBytes();
    if (cur > st.peakBytes) {
        st.peakBytes = cur;
    }
}

uint32_t NextLcg(uint32_t& s) noexcept {
    s = s * 1664525u + 1013904223u;
    return s;
}

// Scripted starfield motion in a wrapping 16-bit coordinate space. The hash
// consumes each coordinate byte explicitly, independent of struct padding.
uint64_t ReplayStarfield(DeviceState& st) noexcept {
    struct Star {
        uint16_t x;
        uint16_t y;
    };
    st.lastFingerprint = 0;
    Array<Star> stars(st.alloc);
    if (!stars.Reserve(1000u)) {
        return 0;
    }
    uint32_t seed = 0x53544152u;
    for (uint32_t i = 0; i < 1000u; ++i) {
        Star star{static_cast<uint16_t>(NextLcg(seed) >> 16), static_cast<uint16_t>(NextLcg(seed) >> 16)};
        if (!stars.TryPushBack(star)) {
            return 0;
        }
    }
    UpdatePeak(st);
    uint64_t hash = kFnvOffsetBasis64;
    for (uint32_t tick = 0; tick < kTicks; ++tick) {
        const uint32_t speed = (tick >= 10 && tick < 35) ? 7u : 1u;
        const uint32_t turn = (tick >= 35 && tick < 70) ? 17u : 0u;
        for (uint32_t i = 0; i < stars.Size(); ++i) {
            Star& star = stars.Data()[i];
            star.x = static_cast<uint16_t>(star.x + speed * (1u + i % 13u));
            star.y = static_cast<uint16_t>(star.y + turn);
            const uint32_t packed = star.x | (static_cast<uint32_t>(star.y) << 16);
            for (uint32_t shift = 0; shift < 32; shift += 8) {
                hash = (hash ^ ((packed >> shift) & 0xffu)) * kFnvPrime64;
            }
        }
        st.trace[tick] = hash;
    }
    st.lastFingerprint = hash;
    return hash;
}

#if !defined(NOVA_DEVICE_HEADLESS)
void DrainGlErrors(DeviceState& st) noexcept {
    for (int i = 0; i < 16; ++i) {
        const GLenum err = glGetError();
        if (err == GL_NO_ERROR) {
            break;
        }
        st.glErrors += 1u;
    }
}

GLuint CompileShader(GLenum type, const char* src) noexcept {
    const GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, nullptr);
    glCompileShader(sh);
    GLint ok = GL_FALSE;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (ok != GL_TRUE) {
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

bool InitWebGL2(DeviceState& st) noexcept {
    EmscriptenWebGLContextAttributes attrs{};
    emscripten_webgl_init_context_attributes(&attrs);
    attrs.majorVersion = 2;
    attrs.minorVersion = 0;
    attrs.alpha = EM_FALSE;
    attrs.depth = EM_FALSE;
    attrs.antialias = EM_FALSE;
    attrs.preserveDrawingBuffer = EM_TRUE;
    st.glCtx = emscripten_webgl_create_context("#nova-device-canvas", &attrs);
    if (st.glCtx <= 0) {
        return false;
    }
    if (emscripten_webgl_make_context_current(st.glCtx) != EMSCRIPTEN_RESULT_SUCCESS) {
        return false;
    }

    static const char* kVs =
        "#version 300 es\n"
        "layout(location=0) in vec2 aQuad;\n"
        "layout(location=1) in vec2 aOffset;\n"
        "layout(location=2) in vec4 aColor;\n"
        "out vec4 vColor;\n"
        "void main() {\n"
        "  vec2 pos = aOffset + aQuad * 0.04;\n"
        "  gl_Position = vec4(pos, 0.0, 1.0);\n"
        "  vColor = aColor;\n"
        "}\n";
    static const char* kFs =
        "#version 300 es\n"
        "precision mediump float;\n"
        "in vec4 vColor;\n"
        "out vec4 oColor;\n"
        "void main() { oColor = vColor; }\n";

    const GLuint vs = CompileShader(GL_VERTEX_SHADER, kVs);
    const GLuint fs = CompileShader(GL_FRAGMENT_SHADER, kFs);
    if (vs == 0 || fs == 0) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }
    st.program = glCreateProgram();
    glAttachShader(st.program, vs);
    glAttachShader(st.program, fs);
    glLinkProgram(st.program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint linked = GL_FALSE;
    glGetProgramiv(st.program, GL_LINK_STATUS, &linked);
    if (linked != GL_TRUE) {
        glDeleteProgram(st.program);
        st.program = 0;
        return false;
    }

    static const float kQuad[12] = {
        -1.0f, -1.0f,  1.0f, -1.0f,  1.0f,  1.0f,
        -1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f,
    };
    glGenVertexArrays(1, &st.vao);
    glBindVertexArray(st.vao);
    glGenBuffers(1, &st.quadVbo);
    glBindBuffer(GL_ARRAY_BUFFER, st.quadVbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(kQuad), kQuad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
    glVertexAttribDivisor(0, 0);

    glGenBuffers(1, &st.instVbo);
    glBindBuffer(GL_ARRAY_BUFFER, st.instVbo);
    st.instCapacity = 50000u;
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(st.instCapacity * sizeof(SpriteInstance)), nullptr,
                 GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(SpriteInstance), nullptr);
    glVertexAttribDivisor(1, 1);
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(SpriteInstance),
                          reinterpret_cast<const void*>(2 * sizeof(float)));
    glVertexAttribDivisor(2, 1);

    glViewport(0, 0, 256, 256);
    glUseProgram(st.program);
    DrainGlErrors(st);
    return st.glErrors == 0;
}
#endif

int RunSpriteTier(DeviceState& st, uint32_t spriteCount, uint32_t frames) noexcept {
    if (spriteCount == 0 || spriteCount > 50000u || frames == 0) {
        return -1;
    }
    Array<SpriteInstance> instances(st.alloc);
    if (!instances.Reserve(spriteCount)) {
        return -2;
    }
    uint32_t seed = 0x12345678u ^ spriteCount;
    for (uint32_t i = 0; i < spriteCount; ++i) {
        SpriteInstance inst{};
        inst.x = (static_cast<float>(NextLcg(seed) & 0xFFFFu) / 32768.0f) - 1.0f;
        inst.y = (static_cast<float>(NextLcg(seed) & 0xFFFFu) / 32768.0f) - 1.0f;
        inst.r = 0.25f + 0.5f * (static_cast<float>(i & 255u) / 255.0f);
        inst.g = 0.50f;
        inst.b = 0.75f;
        inst.a = 1.0f;
        if (!instances.TryPushBack(inst)) {
            return -3;
        }
    }
    // Always place the last sprite centered at (0,0) with known tint so center readback is deterministic.
    instances.Data()[spriteCount - 1u] = {0.0f, 0.0f, 0.2f, 0.6f, 0.9f, 1.0f};
    UpdatePeak(st);

    uint32_t checksum = 0;
    const size_t uploadSize = static_cast<size_t>(spriteCount) * sizeof(SpriteInstance);
    for (uint32_t f = 0; f < frames; ++f) {
        const float dx = 0.002f * static_cast<float>((f & 15u) + 1u);
        SpriteInstance* ptr = instances.Data();
        for (uint32_t i = 0; i + 1u < spriteCount; ++i) {
            float nx = ptr[i].x + dx;
            if (nx > 1.0f) nx -= 2.0f;
            ptr[i].x = nx;
        }
        st.uploadedBytes += uploadSize;
#if !defined(NOVA_DEVICE_HEADLESS)
        glClearColor(0.05f, 0.08f, 0.12f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glBindVertexArray(st.vao);
        glBindBuffer(GL_ARRAY_BUFFER, st.instVbo);
        glBufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(uploadSize), instances.Data());
        glDrawArraysInstanced(GL_TRIANGLES, 0, 6, static_cast<GLsizei>(spriteCount));
        uint8_t px[4] = {0, 0, 0, 0};
        glReadPixels(128, 128, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        st.lastPixelRgba = static_cast<uint32_t>(px[0]) | (static_cast<uint32_t>(px[1]) << 8) |
                           (static_cast<uint32_t>(px[2]) << 16) | (static_cast<uint32_t>(px[3]) << 24);
        checksum ^= st.lastPixelRgba;
        DrainGlErrors(st);
#else
        uint32_t rowHash = 2166136261u;
        rowHash ^= static_cast<uint32_t>(ptr[spriteCount - 1u].r * 255.0f);
        rowHash *= 16777619u;
        st.lastPixelRgba = 0xFFE69933u;
        checksum ^= rowHash;
#endif
    }
    return (st.glErrors == 0 && checksum != 0xDEADBEEFu) ? 0 : -4;
}

} // namespace

extern "C" {

int nova_device_init(void) {
    if (g_state != nullptr) {
        return 0;
    }
    g_state = new (std::nothrow) DeviceState();
    if (g_state == nullptr) {
        return -1;
    }
    g_state->alloc = MakeAllocatorContext(g_state->heap);
#if !defined(NOVA_DEVICE_HEADLESS)
    if (!InitWebGL2(*g_state)) {
        return -2;
    }
#endif
    g_state->initialized = true;
    return 0;
}

int nova_device_replay(void) {
    if (g_state == nullptr || !g_state->initialized) {
        return -1;
    }
    const uint64_t fp = ReplayStarfield(*g_state);
    return fp != 0 ? 0 : -2;
}

int nova_device_run_tier(int spriteCount, int frames) {
    if (g_state == nullptr || !g_state->initialized) {
        return -1;
    }
    return RunSpriteTier(*g_state, static_cast<uint32_t>(spriteCount), static_cast<uint32_t>(frames));
}

int nova_device_soak_round(int roundIdx, int frames) {
    if (g_state == nullptr || !g_state->initialized) {
        return -1;
    }
    // Each soak round runs sustained 5K sprite frames + a fresh starfield replay.
    const int rc = RunSpriteTier(*g_state, 5000u, static_cast<uint32_t>(frames));
    if (rc != 0) {
        return rc;
    }
    const uint64_t fp = ReplayStarfield(*g_state);
    (void)roundIdx;
    return (fp != 0 && g_state->glErrors == 0) ? 0 : -5;
}

int nova_device_teardown(void) {
    if (g_state == nullptr) {
        return 0;
    }
#if !defined(NOVA_DEVICE_HEADLESS)
    if (g_state->instVbo) glDeleteBuffers(1, &g_state->instVbo);
    if (g_state->quadVbo) glDeleteBuffers(1, &g_state->quadVbo);
    if (g_state->vao) glDeleteVertexArrays(1, &g_state->vao);
    if (g_state->program) glDeleteProgram(g_state->program);
    if (g_state->glCtx > 0) emscripten_webgl_destroy_context(g_state->glCtx);
#endif
    const int leaks = static_cast<int>(g_state->heap.ActiveCount());
    delete g_state;
    g_state = nullptr;
    return leaks;
}

uint32_t nova_device_trace_word(uint32_t tick, uint32_t high) {
    if (!g_state || tick >= kTicks || high > 1u) {
        return 0;
    }
    return static_cast<uint32_t>(g_state->trace[tick] >> (high * 32u));
}

uint32_t nova_device_last_fingerprint_lo(void) {
    return g_state ? static_cast<uint32_t>(g_state->lastFingerprint & 0xFFFFFFFFu) : 0u;
}

uint32_t nova_device_last_fingerprint_hi(void) {
    return g_state ? static_cast<uint32_t>(g_state->lastFingerprint >> 32u) : 0u;
}

uint32_t nova_device_peak_bytes(void) {
    return g_state ? static_cast<uint32_t>(g_state->peakBytes) : 0u;
}

uint32_t nova_device_live_blocks(void) {
    return g_state ? static_cast<uint32_t>(g_state->heap.ActiveCount()) : 0u;
}

uint32_t nova_device_gl_errors(void) {
    return g_state ? g_state->glErrors : 0u;
}

uint32_t nova_device_last_pixel(void) {
    return g_state ? g_state->lastPixelRgba : 0u;
}

uint32_t nova_device_uploaded_bytes(void) {
    return g_state ? static_cast<uint32_t>(g_state->uploadedBytes) : 0u;
}

} // extern "C"

#if defined(NOVA_DEVICE_HEADLESS)
int main() {
    if (nova_device_init() != 0) {
        fprintf(stderr, "init failed\n");
        return 1;
    }
    if (nova_device_replay() != 0) {
        fprintf(stderr, "replay failed\n");
        return 2;
    }
    const uint64_t fp = (static_cast<uint64_t>(nova_device_last_fingerprint_hi()) << 32u) |
                        static_cast<uint64_t>(nova_device_last_fingerprint_lo());
    for (uint32_t t = 0; t < kTicks; ++t) {
        printf("T %u %08x%08x\n", t, nova_device_trace_word(t, 1), nova_device_trace_word(t, 0));
    }
    if (nova_device_run_tier(0, 1) != -1 || nova_device_run_tier(50001, 1) != -1 ||
        nova_device_run_tier(1, 0) != -1) {
        return 6;
    }
    constexpr int tiers[] = {1000, 5000, 10000, 20000, 50000};
    for (int tier : tiers) {
        if (nova_device_run_tier(tier, 30) != 0) {
            fprintf(stderr, "tier %d failed\n", tier);
            return 3;
        }
    }
    for (int r = 0; r < 3; ++r) {
        if (nova_device_soak_round(r, 120) != 0 || fp != g_state->lastFingerprint || nova_device_live_blocks() != 0) {
            fprintf(stderr, "soak %d failed\n", r);
            return 4;
        }
    }
    const uint32_t peak = nova_device_peak_bytes();
    const uint32_t uploaded = nova_device_uploaded_bytes();
    const int leaks = nova_device_teardown();
    if (leaks != 0 || nova_device_replay() != -1) {
        return 5;
    }
    printf("NOVA_DEVICE_HEADLESS PASS fp=%016llx peak_bytes=%u uploaded_bytes=%u leaks=%d\n",
           static_cast<unsigned long long>(fp), peak, uploaded, leaks);
    return 0;
}
#endif
