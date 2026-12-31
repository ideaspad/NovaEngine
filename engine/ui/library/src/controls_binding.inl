// Included only by binding.cpp when the controls component is selected.
namespace {
static_assert(sizeof(NovaUiControlEvent) == (kWide ? 72 : 64));
static_assert(alignof(NovaUiControlEvent) == alignof(uint64_t) && offsetof(NovaUiControlEvent, token) == 32 &&
              offsetof(NovaUiControlEvent, text) == 56);
static_assert(sizeof(NovaUiControlResult) == 48 && offsetof(NovaUiControlResult, hit) == 8 &&
              offsetof(NovaUiControlResult, token) == 24 && offsetof(NovaUiControlResult, row) == 40);
static_assert(sizeof(NovaUiControlState) == 72 && offsetof(NovaUiControlState, area) == 16 &&
              offsetof(NovaUiControlState, imageKey) == 32 && offsetof(NovaUiControlState, textSize) == 64);
static_assert(NOVA_UI_MAX_EVENTS <= UINT32_MAX / sizeof(NovaUiControlEvent) &&
              NOVA_UI_MAX_EVENTS <= UINT32_MAX / sizeof(NovaUiControlResult));
static_assert(Code(ui::KeyCode::Next) == NOVA_UI_KEY_NEXT && Code(ui::KeyCode::Previous) == NOVA_UI_KEY_PREVIOUS &&
              Code(ui::KeyCode::Enter) == NOVA_UI_KEY_ENTER && Code(ui::KeyCode::Escape) == NOVA_UI_KEY_ESCAPE &&
              Code(ui::KeyCode::Backspace) == NOVA_UI_KEY_BACKSPACE);
static_assert(Code(ui::ImageState::Empty) == NOVA_UI_IMAGE_EMPTY &&
              Code(ui::ImageState::Pending) == NOVA_UI_IMAGE_PENDING &&
              Code(ui::ImageState::Ready) == NOVA_UI_IMAGE_READY &&
              Code(ui::ImageState::Failed) == NOVA_UI_IMAGE_FAILED);

// Valid() has already checked the extent and alignment of each range.
[[nodiscard]] bool Overlaps(const void* a, uint32_t aBytes, const void* b, uint32_t bBytes) noexcept {
    if (!aBytes || !bBytes) {
        return false;
    }
    const uintptr_t left = reinterpret_cast<uintptr_t>(a);
    const uintptr_t right = reinterpret_cast<uintptr_t>(b);
    return left < right ? right - left < aBytes : left - right < bBytes;
}

[[nodiscard]] bool Finite(float value) noexcept {
    return value >= -FLT_MAX && value <= FLT_MAX;
}

[[nodiscard]] bool ValidEvent(const NovaUiControlEvent& event) noexcept {
    if (event.reserved || !ValidString(event.text)) {
        return false;
    }
    switch (event.kind) {
        case NOVA_UI_PRESS:
        case NOVA_UI_RELEASE:
            return event.pointer < 64 && Finite(event.x) && Finite(event.y);
        case NOVA_UI_KEY:
            return event.key <= NOVA_UI_KEY_BACKSPACE;
        case NOVA_UI_SCROLL_TO:
            return Finite(event.offset);
        case NOVA_UI_BLUR:
        case NOVA_UI_REQUEST_IMAGE:
        case NOVA_UI_RESOLVE_IMAGE:
        case NOVA_UI_COMPOSITION:
        case NOVA_UI_COMMIT:
        case NOVA_UI_CANCEL:
            return true;
        default:
            return false;
    }
}

[[nodiscard]] NovaUiControlResult Dispatch(ui::Controls& controls, const NovaUiControlEvent& event) noexcept {
    ui::Hit hit{};
    ui::ImageTicket ticket{};
    ui::Status status = ui::Status::Ok;
    switch (event.kind) {
        case NOVA_UI_PRESS:
            hit = controls.Press(event.pointer, event.x, event.y);
            break;
        case NOVA_UI_RELEASE:
            hit = controls.Release(event.pointer, event.x, event.y);
            break;
        case NOVA_UI_KEY:
            hit = controls.Key(static_cast<ui::KeyCode>(event.key));
            break;
        case NOVA_UI_BLUR:
            controls.Blur();
            break;
        case NOVA_UI_SCROLL_TO:
            status = controls.ScrollTo(event.row, event.offset);
            break;
        case NOVA_UI_REQUEST_IMAGE:
            status = controls.RequestImage(event.row, ticket);
            break;
        case NOVA_UI_RESOLVE_IMAGE:
            status = controls.ResolveImage({event.token, event.imageKey, event.row}, event.resource);
            break;
        case NOVA_UI_COMPOSITION:
            status = controls.Composition(event.token, {event.text.data, event.text.size});
            break;
        case NOVA_UI_COMMIT:
            status = controls.Commit(event.token, {event.text.data, event.text.size});
            break;
        case NOVA_UI_CANCEL:
            status = controls.Cancel(event.token);
            break;
        default:
            status = ui::Status::InvalidArgument;
            break;
    }
    return {Code(status), 0, {Code(hit.input), hit.row, hit.action}, ticket.token, ticket.key, ticket.row, 0};
}
} // namespace

extern "C" {
uint32_t nova_ui_controls_batch(NovaUiLayout* layout, uint32_t abi, const NovaUiControlEvent* events,
                                uint32_t eventBytes, NovaUiControlResult* results, uint32_t resultBytes,
                                uint32_t count) noexcept {
    if (count > NOVA_UI_MAX_EVENTS) {
        return NOVA_UI_CAPACITY;
    }
    if (abi != NOVA_UI_CONTROLS_ABI || eventBytes != count * sizeof(*events) ||
        resultBytes != count * sizeof(*results)) {
        return NOVA_UI_INCOMPATIBLE_ABI;
    }
    if (!Valid(layout) || !Valid(events, count) || !Valid(results, count) ||
        Overlaps(events, eventBytes, results, resultBytes)) {
        return NOVA_UI_INVALID_ARGUMENT;
    }
    // Validate the entire envelope before any release can consume a capture
    // or overwrite a later command's borrowed text.
    for (uint32_t i = 0; i < count; ++i) {
        if (!ValidEvent(events[i]) || Overlaps(events[i].text.data, events[i].text.size, results, resultBytes)) {
            return NOVA_UI_INVALID_ARGUMENT;
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        results[i] = Dispatch(layout->controls, events[i]);
    }
    return NOVA_UI_OK;
}

uint32_t nova_ui_controls_read(const NovaUiLayout* layout, uint32_t abi, uint32_t row, NovaUiControlState* state,
                               uint32_t stateBytes, char* text, uint32_t textCapacity, char* preedit,
                               uint32_t preeditCapacity) noexcept {
    if (abi != NOVA_UI_CONTROLS_ABI || stateBytes != sizeof(*state)) {
        return NOVA_UI_INCOMPATIBLE_ABI;
    }
    if (!Valid(layout) || !Valid(state) || !Valid(text, textCapacity) || !Valid(preedit, preeditCapacity) ||
        Overlaps(state, stateBytes, text, textCapacity) || Overlaps(state, stateBytes, preedit, preeditCapacity) ||
        Overlaps(text, textCapacity, preedit, preeditCapacity) ||
        (row != NOVA_UI_NONE && row >= layout->service.Shown().count)) {
        return NOVA_UI_INVALID_ARGUMENT;
    }
    const ui::Controls& controls = layout->controls;
    const ui::KeyboardState keyboard = controls.Keyboard();
    const ui::ImageView image = row == NOVA_UI_NONE ? ui::ImageView{} : controls.Image(row);
    const ui::EditView edit = row == NOVA_UI_NONE ? ui::EditView{} : controls.Edit(row);
    const float offset = row == NOVA_UI_NONE ? 0.0f : controls.Offset(row);
    *state = {keyboard.token, keyboard.row,     Code(keyboard.requested), ToRect(keyboard.area),
              image.key,      image.generation, image.resource,           Code(image.state),
              offset,         edit.text.size,   edit.preedit.size};
    if (textCapacity < edit.text.size || preeditCapacity < edit.preedit.size) {
        return NOVA_UI_CAPACITY;
    }
    if (edit.text.size) {
        memcpy(text, edit.text.data, edit.text.size);
    }
    if (edit.preedit.size) {
        memcpy(preedit, edit.preedit.data, edit.preedit.size);
    }
    return NOVA_UI_OK;
}
} // extern "C"
