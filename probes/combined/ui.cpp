// Private RmlUi bridge. Rml types never cross the wasm boundary.
#include "../ui/rml_font_bridge.hpp"
#include <RmlUi/Core.h>
#include <GLES3/gl3.h>
#include <emscripten/emscripten.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

void Solid(GLuint geometry, int count, float x, float y);
void Label(float x, float y, float width, float height, const char* text);

namespace {
constexpr size_t kMaxUiTextBytes = 4096u;
constexpr int64_t kViewportHeight = 1280;

static_assert(sizeof(int) == sizeof(GLuint), "RmlUi index type must match GLuint");

struct Geometry {
    GLuint vao = 0;
    GLuint buffers[2] = {0, 0};
    int count = 0;
};

bool BoundedCString(const char* text, size_t maxBytes) noexcept {
    if (!text) {
        return false;
    }
    return strnlen(text, maxBytes + 1u) <= maxBytes;
}

GLint ClampI64ToGLInt(int64_t value) noexcept {
    if (value < int64_t(INT32_MIN)) {
        return GLint(INT32_MIN);
    }
    if (value > int64_t(INT32_MAX)) {
        return GLint(INT32_MAX);
    }
    return GLint(value);
}

struct Renderer final : Rml::RenderInterface {
    int live = 0;
    int draws = 0;

    Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> v, Rml::Span<const int> i) override {
        if (v.empty() || i.empty() || !v.data() || !i.data()) {
            return 0;
        }
        if (v.size() > SIZE_MAX / sizeof(Rml::Vertex) || i.size() > SIZE_MAX / sizeof(int)) {
            return 0;
        }
        const size_t vertexBytes = v.size() * sizeof(Rml::Vertex);
        const size_t indexBytes = i.size() * sizeof(int);
        if (vertexBytes > size_t(INT32_MAX) || indexBytes > size_t(INT32_MAX) || i.size() > size_t(INT32_MAX)) {
            return 0;
        }
        for (size_t idx = 0; idx < i.size(); ++idx) {
            if (i[idx] < 0 || size_t(i[idx]) >= v.size()) {
                return 0;
            }
        }

        auto* g = new Geometry{};
        glGenVertexArrays(1, &g->vao);
        glGenBuffers(2, g->buffers);
        if (g->vao == 0 || g->buffers[0] == 0 || g->buffers[1] == 0) {
            if (g->buffers[0] != 0 || g->buffers[1] != 0) {
                glDeleteBuffers(2, g->buffers);
            }
            if (g->vao != 0) {
                glDeleteVertexArrays(1, &g->vao);
            }
            delete g;
            return 0;
        }

        glBindVertexArray(g->vao);
        glBindBuffer(GL_ARRAY_BUFFER, g->buffers[0]);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(vertexBytes), v.data(), GL_STATIC_DRAW);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Rml::Vertex), nullptr);
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Rml::Vertex),
                              reinterpret_cast<void*>(offsetof(Rml::Vertex, colour)));
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g->buffers[1]);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(indexBytes), i.data(), GL_STATIC_DRAW);
        g->count = int(i.size());
        ++live;
        return reinterpret_cast<Rml::CompiledGeometryHandle>(g);
    }

    void RenderGeometry(Rml::CompiledGeometryHandle h, Rml::Vector2f pos, Rml::TextureHandle tex) override {
        // The probe font atlas contains diagnostic patterns. The browser rasterises
        // actual Chinese text below at the computed RmlUi layout boxes instead.
        if (!tex && h != 0) {
            auto* g = reinterpret_cast<Geometry*>(h);
            if (g->vao != 0 && g->count > 0) {
                ++draws;
                Solid(g->vao, g->count, pos.x, pos.y);
            }
        }
    }

    void ReleaseGeometry(Rml::CompiledGeometryHandle h) override {
        if (h == 0) {
            return;
        }
        auto* g = reinterpret_cast<Geometry*>(h);
        if (g->buffers[0] != 0 || g->buffers[1] != 0) {
            glDeleteBuffers(2, g->buffers);
            g->buffers[0] = 0;
            g->buffers[1] = 0;
        }
        if (g->vao != 0) {
            glDeleteVertexArrays(1, &g->vao);
            g->vao = 0;
        }
        delete g;
        if (live > 0) {
            --live;
        }
    }

    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte>, Rml::Vector2i) override { return 1; }
    Rml::TextureHandle LoadTexture(Rml::Vector2i&, const Rml::String&) override { return 0; }
    void ReleaseTexture(Rml::TextureHandle) override {}

    void EnableScissorRegion(bool on) override {
        if (on) {
            glEnable(GL_SCISSOR_TEST);
        } else {
            glDisable(GL_SCISSOR_TEST);
        }
    }

    void SetScissorRegion(Rml::Rectanglei r) override {
        const GLint width = r.Width() > 0 ? GLint(r.Width()) : 0;
        const GLint height = r.Height() > 0 ? GLint(r.Height()) : 0;
        const GLint y = ClampI64ToGLInt(kViewportHeight - int64_t(r.Bottom()));
        glScissor(GLint(r.Left()), y, width, height);
    }
};

struct Listener final : Rml::EventListener {
    int hits = 0;
    void ProcessEvent(Rml::Event&) override {
        if (hits < INT_MAX) {
            ++hits;
        }
    }
};

struct System final : Rml::SystemInterface {
    double GetElapsedTime() override { return emscripten_get_now() / 1000.; }
    bool LogMessage(Rml::Log::Type type, const Rml::String& msg) override {
        if (type <= Rml::Log::LT_WARNING) {
            fprintf(stderr, "RmlUi: %s\n", msg.c_str());
        }
        return true;
    }
};

System systemClock;
Renderer renderer;
Listener listener;
nova::ui_probe::NovaRmlFontEngine font;
Rml::Context* context = nullptr;
Rml::ElementDocument* document = nullptr;
Rml::Element* button = nullptr;
Rml::Element* label = nullptr;
bool rmlInitialized = false;

void CloseActiveDocument() {
    if (button) {
        button->RemoveEventListener("click", &listener);
    }
    if (document) {
        document->Close();
    }
    button = nullptr;
    label = nullptr;
    document = nullptr;
    if (context) {
        context->Update();
    }
}

void Text(Rml::Element* element) {
    if (!element) {
        return;
    }
    const auto pos = element->GetAbsoluteOffset(Rml::BoxArea::Border);
    const auto size = element->GetBox().GetSize(Rml::BoxArea::Border);
    const Rml::String inner = element->GetInnerRML();
    Label(pos.x, pos.y, size.x, size.y, inner.c_str());
}
} // namespace

extern "C" int ui_init() {
    if (rmlInitialized || context != nullptr) {
        return 0;
    }
    Rml::SetSystemInterface(&systemClock);
    Rml::SetRenderInterface(&renderer);
    Rml::SetFontEngineInterface(&font);
    if (!Rml::Initialise()) {
        return 0;
    }
    rmlInitialized = true;
    if (!Rml::LoadFontFace("NovaCJK", true)) {
        Rml::Shutdown();
        rmlInitialized = false;
        return 0;
    }
    context = Rml::CreateContext("joined", {720, 1280});
    if (!context) {
        Rml::Shutdown();
        rmlInitialized = false;
        return 0;
    }
    return 1;
}

extern "C" int ui_open(const char* caption) {
    if (!rmlInitialized || !context || !BoundedCString(caption, kMaxUiTextBytes)) {
        return 0;
    }
    CloseActiveDocument();
    listener.hits = 0;
    document = context->LoadDocumentFromMemory(R"(<rml><head><style>
body {width:720px;height:1280px;margin:0px;font-family:NovaCJK;font-size:32px;}
#hud {display:block;width:360px;height:72px;margin-left:180px;margin-top:192px;background-color:#193058;}
#action {display:block;width:240px;height:88px;margin-left:240px;margin-top:42px;background-color:#2353c7;}
</style></head><body><div id="hud">0</div><button id="action">+</button></body></rml>)");
    if (!document) {
        return 0;
    }
    button = document->GetElementById("action");
    label = document->GetElementById("hud");
    if (!button || !label) {
        CloseActiveDocument();
        return 0;
    }
    button->SetInnerRML(caption);
    button->AddEventListener("click", &listener);
    document->Show();
    context->ProcessMouseMove(0, 0, 0);
    if (!context->Update()) {
        CloseActiveDocument();
        return 0;
    }
    return 1;
}

extern "C" int ui_click(int x, int y) {
    if (!rmlInitialized || !context || !document || !button) {
        return 0;
    }
    listener.hits = 0;
    context->ProcessMouseMove(x, y, 0);
    context->ProcessMouseButtonDown(0, 0);
    context->ProcessMouseButtonUp(0, 0);
    return listener.hits;
}

extern "C" int ui_render(const char* text) {
    if (!rmlInitialized || !context || !document || !label || !button ||
        !BoundedCString(text, kMaxUiTextBytes)) {
        return -1;
    }
    label->SetInnerRML(text);
    renderer.draws = 0;
    if (!context->Update() || !context->Render() || label->GetInnerRML() != text) {
        return -1;
    }
    glDisable(GL_SCISSOR_TEST);
    Text(label);
    Text(button);
    return renderer.draws;
}

extern "C" int ui_close() {
    if (button) {
        button->RemoveEventListener("click", &listener);
    }
    if (document) {
        document->Close();
    }
    button = nullptr;
    label = nullptr;
    document = nullptr;
    context = nullptr;
    listener.hits = 0;
    renderer.draws = 0;
    if (rmlInitialized) {
        Rml::Shutdown();
        rmlInitialized = false;
    }
    return renderer.live < 0 ? -1 : renderer.live;
}
