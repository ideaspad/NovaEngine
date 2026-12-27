#include "case.hpp"

#include <emscripten/emscripten.h>
#include <string.h>

// clang-format off
EM_JS(int, NovaBindSurfaceCanvas, (unsigned width, unsigned height), {
    const canvas = Module['canvas'];
    const host = location.hostname;
    if ((location.protocol !== 'http:' && location.protocol !== 'https:') ||
        (host !== '127.0.0.1' && host !== 'localhost' && host !== '[::1]') ||
        typeof requestAnimationFrame !== 'function' || !(canvas instanceof HTMLCanvasElement) ||
        canvas !== document.querySelector('#canvas') || canvas.width !== width || canvas.height !== height) {
        return 0;
    }
    // The graphics backend must create the context with its own attributes.
    Module['novaSurfaceClient'] = {canvas, gl:null};
    return 1;
});

EM_JS(int, NovaSetSurfaceSize, (unsigned oldWidth, unsigned oldHeight, unsigned width, unsigned height), {
    const client = Module['novaSurfaceClient'];
    if (!client || width <= 0 || height <= 0) {
        return 0;
    }
    const canvas = client.canvas;
    const owned = () => canvas === Module['canvas'] && canvas === document.querySelector('#canvas');
    if (!owned()) {
        return 0;
    }
    const gl = canvas.getContext('webgl2');
    if (!(gl instanceof WebGL2RenderingContext) || gl.canvas !== canvas || (client.gl && client.gl !== gl)) {
        return 0;
    }
    const matches = (w, h) => owned() && !gl.isContextLost() && canvas.width === w && canvas.height === h &&
                              gl.drawingBufferWidth === w && gl.drawingBufferHeight === h;
    if (!matches(oldWidth, oldHeight)) {
        return 0;
    }
    client.gl = gl;
    canvas.width = width;
    canvas.height = height;
    return matches(width, height) && canvas.getContext('webgl2') === gl ? 1 : 0;
});
// clang-format on

namespace surface_case {
bool SetClient(const nova::graphics::Surface& current, uint32_t width, uint32_t height) noexcept {
    return !current.window && current.canvas && !strcmp(current.canvas, "#canvas") && current.target == 1 &&
           current.generation && NovaSetSurfaceSize(current.width, current.height, width, height);
}
} // namespace surface_case

namespace {
void Frame(void*) noexcept {
    if (!surface_case::Tick()) {
        emscripten_cancel_main_loop();
        emscripten_force_exit(surface_case::Exit());
    }
}
} // namespace

int main(int argc, char** argv) {
    const nova::graphics::Surface surface{nullptr, "#canvas", 64, 32, 1, 1};
    if (!NovaBindSurfaceCanvas(surface.width, surface.height) || !surface_case::Start(surface, argc, argv)) {
        return 1;
    }
    emscripten_set_main_loop_arg(Frame, nullptr, 0, true);
    return 0;
}
