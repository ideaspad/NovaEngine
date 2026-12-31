#pragma once

#include <nova/ui_layout.hpp>

namespace nova::ui::layout {

enum class KeyCode : uint32_t { Next, Previous, Enter, Escape, Backspace };
enum class ImageState : uint32_t { Empty, Pending, Ready, Failed };

struct ImageTicket {
    uint64_t token = 0;
    uint64_t key = 0;
    uint32_t row = kNone;
};

struct ImageView {
    uint64_t key = 0;
    uint64_t generation = 0;
    uint64_t resource = 0;
    ImageState state = ImageState::Empty;
};

struct KeyboardState {
    uint64_t token = 0;
    uint32_t row = kNone;
    Rect area{};
    bool requested = false;
};

struct EditView {
    Utf8 text{};
    Utf8 preedit{};
};

namespace detail {
struct ControlState;
}

// Use the same owner thread and Service throughout. Route all mutations through
// Controls. The owner may read Shown, Candidate and Focused from the service.
class Controls final {
public:
    explicit Controls(Service& service) noexcept;
    ~Controls();
    Controls(const Controls&) = delete;
    Controls& operator=(const Controls&) = delete;
    Controls(Controls&&) = delete;
    Controls& operator=(Controls&&) = delete;

    [[nodiscard]] Status Prepare(const Request& request) noexcept;
    [[nodiscard]] Status Present(const Receipt& receipt) noexcept;
    [[nodiscard]] Hit HitTest(float x, float y) const noexcept;
    [[nodiscard]] Status Focus(uint32_t row) noexcept;
    void Invalidate() noexcept;
    void Blur() noexcept;

    // A press never produces an action. Revoked captures consume their release.
    [[nodiscard]] Hit Press(uint32_t pointer, float x, float y) noexcept;
    [[nodiscard]] Hit Release(uint32_t pointer, float x, float y) noexcept;
    [[nodiscard]] Hit Key(KeyCode code) noexcept;

    // Token rotates on focus changes, cancellation and commit. Borrowed edit
    // strings expire on the next mutation. Only committed text is durable.
    [[nodiscard]] KeyboardState Keyboard() const noexcept;
    [[nodiscard]] EditView Edit(uint32_t row) const noexcept;
    [[nodiscard]] Status Composition(uint64_t token, Utf8 text) noexcept;
    [[nodiscard]] Status Commit(uint64_t token, Utf8 text) noexcept;
    [[nodiscard]] Status Cancel(uint64_t token) noexcept;

    // Positive logical offsets move direct children upwards. A scroll request
    // becomes visible only when the next prepared layout is presented.
    [[nodiscard]] Status ScrollTo(uint32_t row, float offset) noexcept;
    [[nodiscard]] float Offset(uint32_t row) const noexcept;

    // Direct list children use nonzero payloads as unique business row keys.
    // A zero resource reports load failure. Retry with a fresh ticket.
    [[nodiscard]] Status RequestImage(uint32_t row, ImageTicket& out) noexcept;
    [[nodiscard]] Status ResolveImage(const ImageTicket& ticket, uint64_t resource) noexcept;
    [[nodiscard]] ImageView Image(uint32_t row) const noexcept;

private:
    Service& m_service;
    detail::ControlState* m_state = nullptr;
};

} // namespace nova::ui::layout
