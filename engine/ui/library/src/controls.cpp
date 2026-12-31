#include <nova/ui_controls.hpp>

#include <atomic>
#include <new>
#include <string.h>

namespace nova::ui::layout {
namespace detail {

// Only interaction state. The layout service remains the sole owner of
// geometry, text measurement, focus and hit testing.
struct Slot {
    uint64_t id = 0;
    uint64_t scope = 0;
    uint64_t listOwner = 0;
    uint64_t restore = 0;
    uint64_t ticket = 0;
    ImageView image{};
    char* edited = nullptr;
    uint32_t bytes = 0;
    float offset = 0;
    float requested = 0;
    float remaining = 0;
    uint32_t previous = kNone;
    uint32_t head = kNone;
    uint32_t next = kNone;
    uint32_t keyHead = kNone;
    uint32_t keyNext = kNone;
};

struct Frame {
    Slot* slots = nullptr;
    uint32_t capacity = 0;
    uint32_t count = 0;
    uint32_t modal = kNone;
    Frame() noexcept = default;
    Frame(const Frame&) = delete;
    Frame& operator=(const Frame&) = delete;

    void Reset() noexcept {
        for (uint32_t i = 0; i < count; ++i) {
            delete[] slots[i].edited;
            slots[i] = {};
        }
        count = 0;
        modal = kNone;
    }

    ~Frame() {
        Reset();
        delete[] slots;
    }

    [[nodiscard]] bool Reserve(uint32_t size) noexcept {
        Reset();
        if (size > capacity) {
            Slot* next = new (std::nothrow) Slot[size];
            if (!next) {
                return false;
            }
            delete[] slots;
            slots = next;
            capacity = size;
        }
        count = size;
        return true;
    }

    [[nodiscard]] uint64_t Id(uint32_t row) const noexcept {
        return row < count ? slots[row].id : 0;
    }

    [[nodiscard]] uint32_t Find(uint64_t id) const noexcept {
        if (id) {
            for (uint32_t i = 0; i < count; ++i) {
                if (slots[i].id == id) {
                    return i;
                }
            }
        }
        return kNone;
    }
};

struct ControlState {
    Frame frames[2]{};
    uint32_t active = 0;
    uint64_t capture[64]{};
    uint64_t held = 0;
    uint64_t interrupted = 0;
    uint64_t keyboard = 0;
    uint32_t composing = 0;
    uint32_t editBytes = 0;
    char preedit[kMaxTextBytes]{};
    Node* nodes = nullptr;
    uint32_t capacity = 0;
    bool busy = false;
    bool blurred = false;

    ControlState() noexcept = default;
    ControlState(const ControlState&) = delete;
    ControlState& operator=(const ControlState&) = delete;
    ~ControlState() {
        delete[] nodes;
    }

    [[nodiscard]] Frame& Shown() noexcept {
        return frames[active];
    }
    [[nodiscard]] Frame& Next() noexcept {
        return frames[1 - active];
    }

    [[nodiscard]] uint64_t Issue() noexcept {
        // Only uniqueness crosses owner threads, no state is published by this counter.
        static std::atomic<uint64_t> serial{0};
        uint64_t current = serial.load(std::memory_order_relaxed);
        while (current != UINT64_MAX) {
            if (serial.compare_exchange_weak(current, current + 1, std::memory_order_relaxed)) {
                return current + 1;
            }
        }
        return 0;
    }

    void ClearInput() noexcept {
        // A late up is still consumed. A new ordered down can start the
        // next gesture even if the OS never delivered the interrupted up.
        interrupted = held;
        memset(capture, 0, sizeof(capture));
        keyboard = 0;
        composing = 0;
    }

    [[nodiscard]] bool Reserve(uint32_t count) noexcept {
        if (count > capacity) {
            Node* next = new (std::nothrow) Node[count];
            if (!next) {
                return false;
            }
            delete[] nodes;
            nodes = next;
            capacity = count;
        }
        return Next().Reserve(count);
    }
};
} // namespace detail

namespace {
using detail::ControlState;
using detail::Frame;
using detail::Slot;

constexpr Hit kBlocked{Input::Block, kNone, 0};
constexpr uint32_t kMaxEditBytes = 64u * 1024 * 1024;

[[nodiscard]] uint32_t Bucket(const Source& source, uint32_t count) noexcept {
    const uint64_t hash = (source.localId * 1099511628211ull) ^ source.instance ^ (source.rootGuid >> 16);
    return static_cast<uint32_t>((hash ^ (hash >> 32)) % count);
}

[[nodiscard]] uint32_t Previous(const Frame& before, const Snapshot& shown, const Node& node) noexcept {
    if (!before.count) {
        return kNone;
    }
    uint32_t i = before.slots[Bucket(node.source, before.count)].head;
    while (i != kNone) {
        const Row& row = shown.rows[i];
        if (row.source == node.source && row.kind == node.kind && row.action == node.action) {
            return i;
        }
        i = before.slots[i].next;
    }
    return kNone;
}

[[nodiscard]] bool AddKey(Frame& next, const Node* nodes, uint32_t row) noexcept {
    const Node& node = nodes[row];
    if (!node.payload) {
        return false;
    }
    uint32_t& head = next.slots[(node.payload ^ node.parent) % next.count].keyHead;
    for (uint32_t i = head; i != kNone; i = next.slots[i].keyNext) {
        if (nodes[i].payload == node.payload && nodes[i].parent == node.parent) {
            return false;
        }
    }
    next.slots[row].keyNext = head;
    head = row;
    return true;
}

[[nodiscard]] bool Scrolls(Kind kind) noexcept {
    return kind == Kind::Scroll || kind == Kind::List;
}

[[nodiscard]] Status Stage(ControlState& state, const Request& request, const Snapshot& shown) noexcept {
    if (request.count > kMaxNodes) {
        return Status::Capacity;
    }
    if (request.count && !request.nodes) {
        return Status::InvalidArgument;
    }
    if (!state.Reserve(request.count)) {
        return Status::Capacity;
    }

    const Frame& before = state.Shown();
    Frame& next = state.Next();
    for (uint32_t i = 0; i < request.count; ++i) {
        Node& node = state.nodes[i];
        node = request.nodes[i];
        if (node.parent != kNone && node.parent >= i) {
            return Status::InvalidTree;
        }
        const Slot* parent = node.parent == kNone ? nullptr : &next.slots[node.parent];
        const Kind owner = parent ? state.nodes[node.parent].kind : Kind::Panel;
        Slot& slot = next.slots[i];
        slot.scope = parent ? parent->scope : 0;
        if (parent) {
            slot.listOwner = parent->image.key ? parent->id : parent->listOwner;
        }
        if (owner == Kind::List) {
            if (!AddKey(next, state.nodes, i)) {
                return Status::InvalidTree;
            }
            slot.listOwner = parent->id;
        }
        if (request.bindingGeneration == shown.bindingGeneration) {
            slot.previous = Previous(before, shown, node);
        }
        if (slot.previous != kNone) {
            const Slot& prior = before.slots[slot.previous];
            if (prior.listOwner != slot.listOwner || prior.image.key != (owner == Kind::List ? node.payload : 0)) {
                slot.previous = kNone;
            }
        }
        if (slot.previous != kNone) {
            const Slot& prior = before.slots[slot.previous];
            slot.id = prior.id;
            slot.offset = prior.requested;
            slot.requested = prior.requested;
            slot.restore = prior.restore;
            if (prior.edited) {
                node.text = {prior.edited, prior.bytes};
            }
        } else {
            slot.id = state.Issue();
            if (!slot.id) {
                return Status::Capacity;
            }
        }
        if (node.kind == Kind::Layer) {
            slot.scope = slot.id;
            next.modal = i;
        }
        if (owner == Kind::List) {
            slot.image = {node.payload, slot.id};
        }
        if (Scrolls(node.kind)) {
            node.clip = true;
        }
        if (Scrolls(owner)) {
            const Node& container = state.nodes[node.parent];
            if (container.flow == Flow::Column && parent->offset > 0) {
                // The flow cursor already absorbs the previous child's displacement.
                float& remaining = next.slots[node.parent].remaining;
                node.y -= remaining;
                const float height = node.height < node.minHeight   ? node.minHeight
                                     : node.height > node.maxHeight ? node.maxHeight
                                                                    : node.height;
                if (node.height == kAuto && remaining > 0) {
                    return Status::InvalidArgument;
                }
                const float advance = height + request.nodes[i].y;
                if (advance > 0) {
                    remaining = advance >= remaining ? 0 : remaining - advance;
                }
            } else {
                node.y -= parent->offset;
            }
        }
        slot.remaining = slot.offset;
        uint32_t& head = next.slots[Bucket(node.source, request.count)].head;
        slot.next = head;
        head = i;
    }
    return Status::Ok;
}

[[nodiscard]] bool InScope(const Frame& frame, uint32_t row) noexcept {
    return row < frame.count && (frame.modal == kNone || frame.slots[row].scope == frame.Id(frame.modal));
}

[[nodiscard]] Rect Visible(const Row& row) noexcept {
    const Transform& t = row.transform;
    const Rect& clip = row.clip;
    const float left = t.m02 < clip.x ? clip.x : t.m02;
    const float top = t.m12 < clip.y ? clip.y : t.m12;
    const float right = t.m02 + t.m00 * row.bounds.width;
    const float bottom = t.m12 + t.m11 * row.bounds.height;
    const float width = (right > clip.x + clip.width ? clip.x + clip.width : right) - left;
    const float height = (bottom > clip.y + clip.height ? clip.y + clip.height : bottom) - top;
    return {left, top, width > 0 ? width : 0, height > 0 ? height : 0};
}

[[nodiscard]] bool Available(const Frame& frame, const Snapshot& shown, uint32_t row) noexcept {
    if (!InScope(frame, row)) {
        return false;
    }
    const Row& item = shown.rows[row];
    const Rect visible = Visible(item);
    return item.enabled && item.input == Input::Receive && visible.width > 0 && visible.height > 0;
}

[[nodiscard]] uint32_t MoveFocus(const Frame& frame, const Snapshot& shown, uint32_t index, bool reverse) noexcept {
    for (uint32_t visited = 0; visited < frame.count; ++visited) {
        if (reverse) {
            index = index == kNone || !index ? frame.count - 1 : index - 1;
        } else {
            index = index == kNone || index + 1 == frame.count ? 0 : index + 1;
        }
        if (Available(frame, shown, index) && shown.rows[index].kind != Kind::Layer) {
            return index;
        }
    }
    return kNone;
}

void UpdateKeyboard(ControlState& state, const Service& service) noexcept {
    state.composing = 0;
    const uint32_t index = service.Focused();
    const bool edit = index != kNone && service.Shown().rows[index].kind == Kind::TextInput;
    state.keyboard = edit ? state.Issue() : 0;
}

// If an intermediate modal is unloaded while its child remains on top,
// splice its saved focus out of the return path before retiring the old rows.
[[nodiscard]] uint64_t ReturnTarget(const Frame& before, const Frame& next, uint64_t id) noexcept {
    for (uint32_t depth = 0; id && depth < before.count; ++depth) {
        if (next.Find(id) != kNone) {
            return id;
        }
        const uint32_t previous = before.Find(id);
        if (previous == kNone) {
            break;
        }
        const uint64_t owner = before.slots[previous].scope;
        const uint32_t layer = before.Find(owner);
        if (layer == kNone || next.Find(owner) != kNone) {
            break;
        }
        id = before.slots[layer].restore;
    }
    return 0;
}

// Edits or image completions may arrive after preparation but before display.
void Adopt(ControlState& state) noexcept {
    Frame& next = state.Next();
    Frame& before = state.Shown();
    state.editBytes = 0;
    for (uint32_t i = 0; i < next.count; ++i) {
        Slot& slot = next.slots[i];
        if (slot.previous == kNone) {
            continue;
        }
        Slot& prior = before.slots[slot.previous];
        slot.restore = ReturnTarget(before, next, slot.restore);
        slot.image = prior.image;
        // Tickets carry the row index at issue time. A moved row may keep
        // its resolved resource, but a pending one needs an explicit retry.
        if (slot.previous != i && prior.ticket) {
            slot.image.state = ImageState::Empty;
        } else {
            slot.ticket = prior.ticket;
        }
        slot.requested = prior.requested;
        slot.bytes = prior.bytes;
        state.editBytes += prior.bytes;
        slot.edited = prior.edited;
        prior.edited = nullptr;
    }
    before.Reset();
    state.active = 1 - state.active;
}

void Restore(ControlState& state, Service& service, uint64_t focusId, uint64_t layerId, uint64_t saved,
             bool sameTarget) noexcept {
    const Snapshot& shown = service.Shown();
    Frame& frame = state.Shown();
    const uint64_t top = frame.Id(frame.modal);
    uint32_t focus = frame.Find(focusId);
    if (layerId != top) {
        if (top && frame.slots[frame.modal].previous == kNone) {
            frame.slots[frame.modal].restore = focus != kNone ? focusId : saved;
        }
        if (!InScope(frame, focus)) {
            focus = frame.Find(saved);
        }
    }
    if (state.blurred) {
        focus = kNone;
    } else if (!Available(frame, shown, focus)) {
        const bool entering = layerId != top;
        focus = (entering || (top && focusId)) ? MoveFocus(frame, shown, kNone, false) : kNone;
    }
    if (service.Focus(focus) != Status::Ok) {
        focus = kNone;
    }
    if (frame.Id(focus) != focusId || !sameTarget) {
        UpdateKeyboard(state, service);
    }
    for (uint64_t& capture : state.capture) {
        if (capture && (!sameTarget || !Available(frame, shown, frame.Find(capture)))) {
            capture = 0;
        }
    }
}

[[nodiscard]] bool IsUtf8(Utf8 text) noexcept {
    if (text.size != 0 && !text.data) {
        return false;
    }
    for (uint32_t i = 0; i < text.size;) {
        const uint8_t first = static_cast<uint8_t>(text.data[i++]);
        if (!first) {
            return false;
        }
        if (first <= 0x7f) {
            continue;
        }
        if (first < 0xc2 || first > 0xf4) {
            return false;
        }
        const uint32_t extra = first < 0xe0 ? 1u : first < 0xf0 ? 2u : 3u;
        if (extra > text.size - i) {
            return false;
        }
        const uint8_t second = static_cast<uint8_t>(text.data[i]);
        if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second > 0x9f) || (first == 0xf0 && second < 0x90) ||
            (first == 0xf4 && second > 0x8f)) {
            return false;
        }
        for (uint32_t j = 0; j < extra; ++j) {
            if ((static_cast<uint8_t>(text.data[i++]) & 0xc0) != 0x80) {
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] Status Replace(ControlState& state, uint32_t row, Utf8 prefix, Utf8 append) noexcept {
    Slot& slot = state.Shown().slots[row];
    if (append.size > kMaxTextBytes - prefix.size) {
        return Status::Capacity;
    }
    const uint32_t length = prefix.size + append.size;
    const uint32_t remaining = state.editBytes - slot.bytes;
    if (length > kMaxEditBytes - remaining) {
        return Status::Capacity;
    }
    char* next = new (std::nothrow) char[length + 1];
    if (!next) {
        return Status::Capacity;
    }
    if (prefix.size) {
        memcpy(next, prefix.data, prefix.size);
    }
    if (append.size) {
        memcpy(next + prefix.size, append.data, append.size);
    }
    next[length] = 0;
    delete[] slot.edited;
    slot.edited = next;
    slot.bytes = length;
    state.editBytes = remaining + length;
    state.composing = 0;
    state.keyboard = state.Issue();
    return Status::Ok;
}

} // namespace

Controls::Controls(Service& service) noexcept : m_service(service), m_state(new(std::nothrow) ControlState) {}

Controls::~Controls() {
    delete m_state;
}

Status Controls::Prepare(const Request& request) noexcept {
    if (!m_state) {
        return Status::Capacity;
    }
    ControlState& state = *m_state;
    if (state.busy) {
        return Status::Reentrant;
    }
    const Status prepared = Stage(state, request, m_service.Shown());
    if (prepared != Status::Ok) {
        // A failed adapter check must invalidate any earlier pending receipt.
        const Status rejected = m_service.Prepare({});
        return rejected == Status::Reentrant ? rejected : prepared;
    }
    Request staged = request;
    staged.nodes = state.nodes;
    state.busy = true;
    const Status result = m_service.Prepare(staged);
    state.busy = false;
    return result;
}

Status Controls::Present(const Receipt& receipt) noexcept {
    if (!m_state) {
        return Status::Capacity;
    }
    ControlState& state = *m_state;
    const Frame& old = state.Shown();
    const uint64_t focus = old.Id(m_service.Focused());
    const uint64_t layer = old.Id(old.modal);
    const uint64_t saved = layer ? old.slots[old.modal].restore : 0;
    const Snapshot& shown = m_service.Shown();
    const bool same = receipt.target == shown.target && receipt.targetGeneration == shown.targetGeneration;
    const Status published = m_service.Present(receipt);
    if (published == Status::Ok) {
        const uint64_t fallback = ReturnTarget(old, state.Next(), saved);
        Adopt(state);
        Restore(state, m_service, focus, layer, fallback, same);
    }
    return published;
}

Hit Controls::HitTest(float x, float y) const noexcept {
    const Hit hit = m_service.HitTest(x, y);
    if (!m_state) {
        return kBlocked;
    }
    const Frame& frame = m_state->Shown();
    if (frame.modal != kNone && !InScope(frame, hit.row)) {
        return {Input::Block, frame.modal, 0};
    }
    return hit;
}

Status Controls::Focus(uint32_t row) noexcept {
    if (!m_state) {
        return Status::Capacity;
    }
    const Frame& frame = m_state->Shown();
    if (row != kNone && row < frame.count && !Available(frame, m_service.Shown(), row)) {
        return Status::Unavailable;
    }
    const uint32_t old = m_service.Focused();
    const Status status = m_service.Focus(row);
    if (status == Status::Ok && row != kNone) {
        m_state->blurred = false;
    }
    if (status == Status::Ok && old != row) {
        // An explicit focus transition (including keyboard traversal) must
        // not deliver late releases to the previously focused control.
        const uint64_t lost = frame.Id(old);
        for (uint64_t& capture : m_state->capture) {
            if (capture == lost) {
                capture = 0;
            }
        }
        UpdateKeyboard(*m_state, m_service);
    }
    return status;
}

void Controls::Blur() noexcept {
    if (!m_state || m_state->busy) {
        return;
    }
    // Reject a late presentation without revoking the last shown binding.
    if (m_service.Candidate().version) {
        static_cast<void>(m_service.Prepare({}));
        m_state->Next().Reset();
    }
    m_state->blurred = true;
    m_state->ClearInput();
    static_cast<void>(m_service.Focus(kNone));
}

void Controls::Invalidate() noexcept {
    if (!m_state || m_state->busy) {
        return;
    }
    const bool lostFocus = m_state->blurred;
    Blur();
    m_state->blurred = lostFocus;
    m_service.Invalidate();
    m_state->Shown().Reset();
    m_state->Next().Reset();
    m_state->editBytes = 0;
}

Hit Controls::Press(uint32_t pointer, float x, float y) noexcept {
    if (!m_state || m_state->busy || pointer >= 64) {
        return kBlocked;
    }
    ControlState& state = *m_state;
    const uint64_t bit = uint64_t{1} << pointer;
    if (state.interrupted & bit) {
        state.interrupted &= ~bit;
        state.held &= ~bit;
    }
    if (state.held & bit) {
        return kBlocked;
    }
    Hit hit = HitTest(x, y);
    if (hit.input == Input::Pass) {
        return hit;
    }
    state.held |= bit;
    // Pointer ownership is independent. An additional touch can acquire
    // keyboard focus without dropping an earlier touch on a different child.
    const uint32_t prior = m_service.Focused();
    if (hit.input == Input::Receive && m_service.Focus(hit.row) == Status::Ok) {
        state.blurred = false;
        if (prior != hit.row) {
            UpdateKeyboard(state, m_service);
        }
        state.capture[pointer] = state.Shown().Id(hit.row);
    }
    hit.action = 0;
    return hit;
}

Hit Controls::Release(uint32_t pointer, float x, float y) noexcept {
    if (!m_state || m_state->busy || pointer >= 64) {
        return kBlocked;
    }
    ControlState& state = *m_state;
    const uint64_t bit = uint64_t{1} << pointer;
    const Hit hit = HitTest(x, y);
    if (!(state.held & bit)) {
        return hit.input == Input::Pass ? Hit{} : kBlocked;
    }
    state.held &= ~bit;
    state.interrupted &= ~bit;
    const uint64_t owner = state.capture[pointer];
    state.capture[pointer] = 0;
    return owner && hit.input == Input::Receive && owner == state.Shown().Id(hit.row) ? hit : kBlocked;
}

Hit Controls::Key(KeyCode code) noexcept {
    if (!m_state || m_state->busy) {
        return kBlocked;
    }
    ControlState& state = *m_state;
    const Frame& frame = state.Shown();
    const Snapshot& shown = m_service.Shown();
    const uint32_t row = m_service.Focused();
    if (state.blurred && code != KeyCode::Next && code != KeyCode::Previous) {
        return kBlocked;
    }
    if (state.composing) {
        if (code == KeyCode::Escape) {
            static_cast<void>(Cancel(state.keyboard));
        }
        return kBlocked;
    }
    if (code == KeyCode::Next || code == KeyCode::Previous) {
        const uint32_t target = MoveFocus(frame, shown, row, code == KeyCode::Previous);
        if (target != kNone && Focus(target) == Status::Ok) {
            return {Input::Receive, target, 0};
        }
    }
    if (code == KeyCode::Escape && frame.modal != kNone) {
        const Row& layer = shown.rows[frame.modal];
        if (layer.enabled) {
            return {Input::Receive, frame.modal, layer.action};
        }
        return kBlocked;
    }
    if (code == KeyCode::Enter && Available(frame, shown, row)) {
        return {Input::Receive, row, shown.rows[row].action};
    }
    if (code == KeyCode::Backspace && state.keyboard) {
        Utf8 prefix = Edit(row).text;
        if (prefix.size) {
            do {
                --prefix.size;
            } while (prefix.size && (static_cast<uint8_t>(prefix.data[prefix.size]) & 0xc0) == 0x80);
            if (Replace(state, row, prefix, {}) != Status::Ok) {
                return kBlocked;
            }
        }
        return {Input::Receive, row, 0};
    }
    return frame.modal == kNone ? Hit{} : kBlocked;
}

KeyboardState Controls::Keyboard() const noexcept {
    if (!m_state || !m_state->keyboard) {
        return {};
    }
    const uint32_t row = m_service.Focused();
    if (row >= m_state->Shown().count) {
        return {};
    }
    return {m_state->keyboard, row, Visible(m_service.Shown().rows[row]), true};
}

EditView Controls::Edit(uint32_t row) const noexcept {
    if (!m_state || row >= m_state->Shown().count || m_service.Shown().rows[row].kind != Kind::TextInput) {
        return {};
    }
    const Slot& slot = m_state->Shown().slots[row];
    const Utf8 text = slot.edited ? Utf8{slot.edited, slot.bytes} : m_service.Shown().rows[row].text;
    if (row == m_service.Focused() && m_state->composing) {
        return {text, {m_state->preedit, m_state->composing}};
    }
    return {text, {}};
}

Status Controls::Composition(uint64_t token, Utf8 text) noexcept {
    if (!m_state || !token || token != m_state->keyboard) {
        return Status::Stale;
    }
    if (m_state->busy) {
        return Status::Reentrant;
    }
    if (text.size > kMaxTextBytes) {
        return Status::Capacity;
    }
    if (!IsUtf8(text)) {
        return Status::InvalidArgument;
    }
    if (text.size) {
        memmove(m_state->preedit, text.data, text.size);
    }
    m_state->composing = text.size;
    return Status::Ok;
}

Status Controls::Commit(uint64_t token, Utf8 text) noexcept {
    if (!m_state || !token || token != m_state->keyboard) {
        return Status::Stale;
    }
    if (m_state->busy) {
        return Status::Reentrant;
    }
    if (text.size > kMaxTextBytes) {
        return Status::Capacity;
    }
    if (!text.size || !IsUtf8(text)) {
        return Status::InvalidArgument;
    }
    const uint32_t row = m_service.Focused();
    return Replace(*m_state, row, Edit(row).text, text);
}

Status Controls::Cancel(uint64_t token) noexcept {
    if (!m_state || !token || token != m_state->keyboard) {
        return Status::Stale;
    }
    if (m_state->busy) {
        return Status::Reentrant;
    }
    UpdateKeyboard(*m_state, m_service);
    return Status::Ok;
}

Status Controls::ScrollTo(uint32_t row, float offset) noexcept {
    if (!m_state || !(offset >= 0 && offset <= kMaxExtent)) {
        return Status::InvalidArgument;
    }
    if (m_state->busy) {
        return Status::Reentrant;
    }
    Frame& frame = m_state->Shown();
    if (!InScope(frame, row) || !Scrolls(m_service.Shown().rows[row].kind) || !m_service.Shown().rows[row].enabled) {
        return Status::Unavailable;
    }
    frame.slots[row].requested = offset;
    return Status::Ok;
}

float Controls::Offset(uint32_t row) const noexcept {
    return m_state && row < m_state->Shown().count ? m_state->Shown().slots[row].offset : 0;
}

Status Controls::RequestImage(uint32_t row, ImageTicket& out) noexcept {
    if (!m_state || row >= m_state->Shown().count) {
        return Status::Unavailable;
    }
    if (m_state->busy) {
        return Status::Reentrant;
    }
    Slot& slot = m_state->Shown().slots[row];
    if (!slot.image.key) {
        return Status::Unavailable;
    }
    const uint64_t token = m_state->Issue();
    if (!token) {
        return Status::Capacity;
    }
    slot.ticket = token;
    slot.image.state = ImageState::Pending;
    slot.image.resource = 0;
    out = {token, slot.image.key, row};
    return Status::Ok;
}

Status Controls::ResolveImage(const ImageTicket& ticket, uint64_t resource) noexcept {
    if (!m_state || !ticket.token || ticket.row >= m_state->Shown().count) {
        return Status::Stale;
    }
    if (m_state->busy) {
        return Status::Reentrant;
    }
    Slot& slot = m_state->Shown().slots[ticket.row];
    if (slot.ticket != ticket.token || slot.image.key != ticket.key) {
        return Status::Stale;
    }
    slot.ticket = 0;
    slot.image.resource = resource;
    slot.image.state = resource ? ImageState::Ready : ImageState::Failed;
    return resource ? Status::Ok : Status::MissingResource;
}

ImageView Controls::Image(uint32_t row) const noexcept {
    if (!m_state || row >= m_state->Shown().count) {
        return {};
    }
    return m_state->Shown().slots[row].image;
}

} // namespace nova::ui::layout
