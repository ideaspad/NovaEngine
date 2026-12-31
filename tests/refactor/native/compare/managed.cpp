#include "managed.hpp"

#include <nova/coreclr.hpp>

// Compile the installed template once, preserving its validation and lifecycle.
// The two exports below measure actual, synchronous calls on the owner thread.
#define NovaGameInput NovaCompareInput
#define NovaGameDraw NovaCompareDraw
#include "Nova.Game.cpp"
#undef NovaGameDraw
#undef NovaGameInput

namespace {
thread_local fixture::Managed* active = nullptr;
}

extern "C" NOVA_GAME_EXPORT uint32_t NOVA_LANG_CALL NovaGameInput(const NovaLangScope* scope, uint32_t* words,
                                                                  uint32_t count) {
    if (!active) {
        return NOVA_LANG_STALE;
    }
    ++active->calls;
    const uint32_t result = NovaCompareInput(scope, words, count);
    if (result == NOVA_LANG_OK) {
        // Eight header words written, four words per edge. The caller supplied
        // the protocol word. Unused input capacity never crosses the boundary.
        active->copiedBytes += (8u + 4u * words[4]) * sizeof(uint32_t);
    }
    return result;
}

extern "C" NOVA_GAME_EXPORT uint32_t NOVA_LANG_CALL NovaGameDraw(const NovaLangScope* scope, const uint32_t* words,
                                                                 uint32_t count) {
    if (!active) {
        return NOVA_LANG_STALE;
    }
    ++active->calls;
    const uint32_t result = NovaCompareDraw(scope, words, count);
    if (result == NOVA_LANG_OK) {
        ++active->batches;
        // Two header fields plus the ten words per accepted sprite. Exclude
        // the protocol check and any subsequent native-to-native copies.
        active->copiedBytes += (count - 1u) * sizeof(uint32_t);
    }
    return result;
}

namespace fixture {

bool Managed::Open(nova::RuntimeToken runtime, const wchar_t* hostfxr, const wchar_t* config, const wchar_t* dll,
                   uint32_t count) noexcept {
    if (m_game.session.registration || (count != 3 && count != nova::project::kMaxSprites)) {
        return false;
    }
    const nova::coreclr::Config options{hostfxr, config, dll, L"Compare.Game, Managed", L"Enter", NOVA_LANG_BUILD_ID};
    NovaLangGame table{};
    if (nova::coreclr::Load(options, table).status != NOVA_LANG_OK ||
        nova::project::Attach(m_game, runtime, table) != nova::Status::Ok) {
        return false;
    }
    m_count = count;
    frames = 0;
    batches = 0;
    calls = 0;
    copiedBytes = 0;
    state = 0;
    return true;
}

bool Managed::Play(const nova::FrameView& view, nova::project::FrameOutput& output) noexcept {
    if (active || !m_game.session.registration) {
        return false;
    }
    nova::project::FrameInput input{};
    input.width = m_count;
    input.height = 48;
    if (nova::QueryInput(view.token.runtime, input.state) != nova::Status::Ok) {
        return false;
    }
    active = this;
    const nova::Status played = nova::project::Play(m_game, view, input, output);
    active = nullptr;
    if (played != nova::Status::Ok || output.count != m_count || m_game.frames != frames + 1) {
        return false;
    }
    // A redraw can consume an older snapshot. Only the managed update counter
    // carried by the batch is authoritative, never the host's frame id.
    state = output.sprites[0].tag >> 8;
    frames = m_game.frames;
    return state == frames && batches == frames && calls == 2 * frames;
}

bool Managed::Close() noexcept {
    return !active && nova::project::Stop(m_game) == nova::Status::Ok && !m_game.session.registration;
}

} // namespace fixture
