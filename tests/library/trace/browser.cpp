#include "app.hpp"

#include <emscripten/emscripten.h>
#include <stdio.h>

// clang-format off
EM_JS(int, NovaCheckCanvas, (unsigned width, unsigned height), {
    const canvas = Module['canvas'];
    return typeof requestAnimationFrame === 'function' &&
           canvas instanceof HTMLCanvasElement && canvas === document.querySelector('#canvas') &&
           canvas.width === width && canvas.height === height;
});

#if defined(NOVA_GRAPHICS_TRACE)
EM_JS(int, NovaLocalBridge, (), {
    const host = location.hostname;
    return (location.protocol === 'http:' || location.protocol === 'https:') &&
           (host === '127.0.0.1' || host === 'localhost' || host === '[::1]') &&
           typeof Module['novaReceive'] === 'function' && typeof Module['novaReply'] === 'function';
});

// No borrowed heap views survive the callback. An invalid line must never
// turn into an executable prefix, even if it contains an embedded NUL.
EM_JS(int, NovaReceive, (char* data, unsigned limit), {
    let line;
    try {
        line = Module['novaReceive']();
    } catch (e) {
        return -3;
    }
    if (line === false) {
        return -4;
    }
    if (line === null) {
        return -1;
    }
    if (typeof line !== 'string' || line.length > limit) {
        return -2;
    }
    for (let i = 0; i < line.length; ++i) {
        const ch = line.charCodeAt(i);
        if (ch < 32 || ch > 126) {
            return -2;
        }
        HEAPU8[data + i] = ch;
    }
    HEAPU8[data + line.length] = 0;
    return line.length;
});

EM_JS(int, NovaReply, (const char* data, unsigned bytes), {
    try {
        const text = new TextDecoder('utf-8', {fatal: true}).decode(HEAPU8.subarray(data, data + bytes));
        Module['novaReply'](text);
        return 1;
    } catch (e) {
        return 0;
    }
});
#endif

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
namespace sample_app {
Status LoseDevice(App&) noexcept {
    return NovaCheckCanvas(kWidth, kHeight) && NovaRequestLoss() ? Status::Ok : Status::Unsupported;
}

Status RestoreSurface(App&) noexcept {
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
} // namespace sample_app
#endif

namespace {
struct Browser {
    sample_app::App app{};
    unsigned frames = 0;
#if defined(NOVA_GRAPHICS_TRACE)
    char command[nova::trace::kCommandBytes + 1]{};
    char response[nova::trace::kReplyBytes + 1]{};

    bool ExchangeOne() noexcept {
        const int count = NovaReceive(command, nova::trace::kCommandBytes);
        if (count == -1) {
            return true;
        }
#if defined(NOVA_TRACE_UPDATES)
        // The read-only page closes its input after the final reply reaches
        // the reader. A session never gains permission to stop the game.
        if (count == -4 && app.update.enabled && !app.control) {
            app.Finish();
            return true;
        }
#endif
        if (count == -3) {
            return false;
        }
        // Both platform hosts consume malformed input as one empty request.
        const uint32_t size = count < 0 ? 0u : static_cast<uint32_t>(count);
        uint32_t used = 0;
        return app.Exchange(size ? command : "", size, response, sizeof(response), used) && used != 0 &&
               used <= nova::trace::kReplyBytes && NovaReply(response, used);
    }
#endif
};

int Finish(int status, unsigned frames) noexcept {
#if defined(NOVA_GRAPHICS_TESTS)
    NovaRemoveListeners();
#endif
    printf("browser=exit status=%d raf=%u\n", status, frames);
    return status;
}

void Tick(void* context) noexcept {
    Browser& browser = *static_cast<Browser*>(context);
    if (++browser.frames == 1) {
        puts("browser=start raf=1");
    }
    if (!browser.app.Tick()) {
        emscripten_cancel_main_loop();
        emscripten_force_exit(Finish(browser.app.Exit(), browser.frames));
    }
#if defined(NOVA_GRAPHICS_TRACE)
    // Network work belongs to the page. The application and channel run
    // serially here, including drain ticks following a stop or failed send.
    if (browser.app.Accepting() && !browser.ExchangeOne()) {
        browser.app.Finish(true);
    }
#endif
}
} // namespace

int main(int argc, char** argv) {
    static Browser browser{};
    const sample_app::g::Surface surface{nullptr, "#canvas", sample_app::kWidth, sample_app::kHeight, 1, 1};
#if defined(NOVA_GRAPHICS_TRACE)
    if (!NovaLocalBridge()) {
        return Finish(1, 0);
    }
#endif
    if (!NovaCheckCanvas(surface.width, surface.height) || !browser.app.Start(surface, argc, argv)) {
        return Finish(1, 0);
    }
    emscripten_set_main_loop_arg(Tick, &browser, 0, true);
    return 0;
}
