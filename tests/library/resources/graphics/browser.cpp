#include "suite.hpp"

#include <emscripten/emscripten.h>

// clang-format off
EM_JS(int, NovaCheckCanvas, (unsigned width, unsigned height), {
    const canvas = Module['canvas'];
    return typeof requestAnimationFrame === 'function' &&
           canvas instanceof HTMLCanvasElement && canvas === document.querySelector('#canvas') &&
           canvas.width === width && canvas.height === height;
});

#if defined(NOVA_GRAPHICS_TESTS)
// Keep the listeners on the original DOM node, independent of Emscripten's
// per-context handlers. Deleting the old GL handle must not erase this evidence.
EM_JS(int, NovaRequestLoss, (), {
    if (Module['novaLoss']) {
        return 0;
    }
    const canvas = Module['canvas'];
    const gl = canvas.getContext('webgl2');
    const extension = gl && gl.getExtension('WEBGL_lose_context');
    if (!extension || gl.isContextLost()) {
        return 0;
    }
    const state = {canvas, gl, extension, phase: 'losing'};
    state.lost = (event) => {
        if (!event.isTrusted || event.target !== canvas) {
            return;
        }
        event.preventDefault();
        state.phase = state.phase === 'losing' && event.defaultPrevented && gl.isContextLost()
            ? 'lost' : 'failed';
    };
    state.restored = (event) => {
        if (!event.isTrusted || event.target !== canvas) {
            return;
        }
        state.phase = state.phase === 'restoring' && !gl.isContextLost() ? 'restored' : 'failed';
    };
    Module['novaLoss'] = state;
    canvas.addEventListener('webglcontextlost', state.lost);
    canvas.addEventListener('webglcontextrestored', state.restored);
    extension.loseContext();
    return 1;
});

// The loss case polls the old device before entering this function. Only a
// later RAF may request restoration, outside the synchronous lost handler.
EM_JS(int, NovaPollRestore, (), {
    const state = Module['novaLoss'];
    if (!state || state.canvas !== Module['canvas']) {
        return -1;
    }
    switch (state.phase) {
        case 'losing':
        case 'restoring':
            return 0;
        case 'lost':
            if (!state.gl.isContextLost()) {
                return -1;
            }
            state.phase = 'restoring';
            state.extension.restoreContext();
            return 1;
        case 'restored':
            return state.gl.isContextLost() ? -1 : 2;
        default:
            return -1;
    }
});

EM_JS(void, NovaRemoveListeners, (), {
    const state = Module['novaLoss'];
    if (state) {
        state.canvas.removeEventListener('webglcontextlost', state.lost);
        state.canvas.removeEventListener('webglcontextrestored', state.restored);
        delete Module['novaLoss'];
    }
});
#endif
// clang-format on

#if defined(NOVA_GRAPHICS_TESTS)
namespace check {
Status LoseDevice(Suite&) noexcept {
    return NovaCheckCanvas(kWidth, kHeight) && NovaRequestLoss() ? Status::Ok : Status::Unsupported;
}

Status RestoreSurface(Suite&) noexcept {
    if (!NovaCheckCanvas(kWidth, kHeight)) {
        return Status::Failed;
    }
    switch (NovaPollRestore()) {
        case 0:
            return Status::Pending;
        case 1:
            puts("browser=lost trusted=1");
            return Status::Pending;
        case 2:
            puts("browser=restored trusted=1");
            NovaRemoveListeners();
            return Status::Ok;
        default:
            return Status::Failed;
    }
}
} // namespace check
#endif

namespace {
struct Host {
    check::Suite suite{};
    unsigned frames = 0;
};

int Finish(int status, unsigned frames) noexcept {
#if defined(NOVA_GRAPHICS_TESTS)
    NovaRemoveListeners();
#endif
    printf("browser=exit status=%d raf=%u\n", status, frames);
    return status;
}

void Tick(void* data) noexcept {
    Host& host = *static_cast<Host*>(data);
    ++host.frames;
    if (!host.suite.Tick()) {
        emscripten_cancel_main_loop();
        emscripten_force_exit(Finish(host.suite.Exit(), host.frames));
    }
}
} // namespace

int main(int argc, char** argv) {
    static Host host{};
    const check::g::Surface surface{nullptr, "#canvas", check::kWidth, check::kHeight, 1, 1};
    if (!NovaCheckCanvas(surface.width, surface.height) || !host.suite.Start(surface, argc, argv)) {
        return Finish(1, 0);
    }
    // Zero FPS selects the browser's requestAnimationFrame scheduler.
    emscripten_set_main_loop_arg(Tick, &host, 0, true);
    return 0;
}
