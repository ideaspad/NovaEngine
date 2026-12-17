// Private RmlUi bridge. Rml types never cross the wasm boundary.
#include "../ui/rml_font_bridge.hpp"
#include <RmlUi/Core.h>
#include <GLES3/gl3.h>
#include <emscripten/emscripten.h>
#include <stddef.h>
#include <stdio.h>

void Solid(GLuint geometry, int count, float x, float y);
void Label(float x, float y, float width, float height, const char* text);

namespace {
struct Geometry {
    GLuint vao;
    GLuint buffers[2];
    int count;
};

struct Renderer final : Rml::RenderInterface {
    int live = 0;
    int draws = 0;
    Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> v, Rml::Span<const int> i) override {
        auto* g = new Geometry{};
        ++live;
        glGenVertexArrays(1, &g->vao);
        glBindVertexArray(g->vao);
        glGenBuffers(2, g->buffers);
        glBindBuffer(GL_ARRAY_BUFFER, g->buffers[0]);
        glBufferData(GL_ARRAY_BUFFER, v.size() * sizeof(Rml::Vertex), v.data(), GL_STATIC_DRAW);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Rml::Vertex), nullptr);
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Rml::Vertex),
                              reinterpret_cast<void*>(offsetof(Rml::Vertex, colour)));
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g->buffers[1]);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, i.size() * sizeof(int), i.data(), GL_STATIC_DRAW);
        g->count = int(i.size());
        return reinterpret_cast<Rml::CompiledGeometryHandle>(g);
    }
    void RenderGeometry(Rml::CompiledGeometryHandle h, Rml::Vector2f pos, Rml::TextureHandle tex) override {
        // The probe font atlas contains diagnostic patterns. The browser rasterises
        // actual Chinese text below at the computed RmlUi layout boxes instead.
        if (!tex) {
            ++draws;
            auto* g = reinterpret_cast<Geometry*>(h);
            Solid(g->vao, g->count, pos.x, pos.y);
        }
    }
    void ReleaseGeometry(Rml::CompiledGeometryHandle h) override {
        auto* g = reinterpret_cast<Geometry*>(h);
        glDeleteBuffers(2, g->buffers);
        glDeleteVertexArrays(1, &g->vao);
        delete g;
        --live;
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
        glScissor(r.Left(), 1280 - r.Bottom(), r.Width(), r.Height());
    }
};
struct Listener final : Rml::EventListener {
    int hits = 0;
    void ProcessEvent(Rml::Event&) override { ++hits; }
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
Rml::Context* context;
Rml::ElementDocument* document;
Rml::Element* button;
Rml::Element* label;

void Text(Rml::Element* element) {
    const auto pos = element->GetAbsoluteOffset(Rml::BoxArea::Border);
    const auto size = element->GetBox().GetSize(Rml::BoxArea::Border);
    Label(pos.x, pos.y, size.x, size.y, element->GetInnerRML().c_str());
}
} // namespace

extern "C" int ui_init() {
    Rml::SetSystemInterface(&systemClock);
    Rml::SetRenderInterface(&renderer);
    Rml::SetFontEngineInterface(&font);
    if (!Rml::Initialise() || !Rml::LoadFontFace("NovaCJK", true)) {
        return 0;
    }
    context = Rml::CreateContext("joined", {720, 1280});
    return context != nullptr;
}

extern "C" int ui_open(const char* caption) {
    if (document) {
        button->RemoveEventListener("click", &listener);
        document->Close();
        context->Update();
    }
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
        return 0;
    }
    button->SetInnerRML(caption);
    button->AddEventListener("click", &listener);
    document->Show();
    context->ProcessMouseMove(0, 0, 0);
    return context->Update();
}

extern "C" int ui_click(int x, int y) {
    const int before = listener.hits;
    context->ProcessMouseMove(x, y, 0);
    context->ProcessMouseButtonDown(0, 0);
    context->ProcessMouseButtonUp(0, 0);
    return listener.hits - before;
}

extern "C" int ui_render(const char* text) {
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
    Rml::Shutdown();
    return renderer.live;
}
