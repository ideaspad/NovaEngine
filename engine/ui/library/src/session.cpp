#include <nova/ui_layout.hpp>

#include <stdlib.h>
#include <string.h>

namespace nova::ui::layout {
namespace {
[[nodiscard]] bool Contains(const Rect& rect, float x, float y) noexcept {
    return x >= rect.x && y >= rect.y && x < rect.x + rect.width && y < rect.y + rect.height;
}

[[nodiscard]] bool CanFocus(const Row& row) noexcept {
    return row.enabled && row.input == Input::Receive && row.clip.width > 0 && row.clip.height > 0 &&
           row.bounds.width > 0 && row.bounds.height > 0;
}

[[nodiscard]] uint32_t KeepFocus(const Snapshot& old, uint32_t index, const Snapshot& next) noexcept {
    if (index == kNone) {
        return kNone;
    }
    const Row& before = old.rows[index];
    for (uint32_t i = 0; i < next.count; ++i) {
        const Row& row = next.rows[i];
        if (row.source == before.source && row.kind == before.kind && row.action == before.action && CanFocus(row)) {
            return i;
        }
    }
    return kNone;
}
} // namespace

bool Source::operator==(const Source& other) const noexcept {
    return rootGuid == other.rootGuid && instance == other.instance && generation == other.generation &&
           localId == other.localId && component == other.component && placementCount == other.placementCount &&
           (placementCount == 0 || (placements && other.placements && placementCount <= kMaxPlacements &&
                                    memcmp(placements, other.placements, placementCount * sizeof(uint64_t)) == 0));
}

Service::~Service() {
    free(m_buffers[0].memory);
    free(m_buffers[1].memory);
}

Status Service::Prepare(const Request& request) noexcept {
    if (m_busy) {
        return Status::Reentrant;
    }
    Storage& next = m_buffers[1 - m_active];
    next.snapshot = {};
    if (request.frame == 0 || request.version == 0 || request.bindingGeneration == 0 || request.target == 0 ||
        request.targetGeneration == 0) {
        return Status::InvalidArgument;
    }
    const Snapshot& shown = Shown();
    if (request.version <= m_lastVersion || request.frame < m_lastFrame || request.bindingGeneration <= m_revoked ||
        request.bindingGeneration < shown.bindingGeneration ||
        (request.target == shown.target && request.targetGeneration < shown.targetGeneration)) {
        return Status::Stale;
    }
    m_busy = true;
    const Status result = Build(request, next);
    m_busy = false;
    if (result == Status::Ok) {
        m_lastVersion = request.version;
        m_lastFrame = request.frame;
    }
    return result;
}

const Snapshot& Service::Candidate() const noexcept {
    return m_buffers[1 - m_active].snapshot;
}

Status Service::Present(const Receipt& receipt) noexcept {
    if (m_busy) {
        return Status::Reentrant;
    }
    Snapshot& next = m_buffers[1 - m_active].snapshot;
    if (next.version == 0 || next.frame != receipt.frame || next.version != receipt.version ||
        next.target != receipt.target || next.targetGeneration != receipt.targetGeneration ||
        receipt.submission <= m_lastSubmission) {
        return Status::Stale;
    }
    m_lastSubmission = receipt.submission;
    if (!receipt.presented) {
        next = {};
        return Status::NotPresented;
    }
    next.submission = receipt.submission;
    m_focus = KeepFocus(Shown(), m_focus, next);
    m_buffers[m_active].snapshot = {};
    m_active = 1 - m_active;
    return Status::Ok;
}

const Snapshot& Service::Shown() const noexcept {
    return m_buffers[m_active].snapshot;
}

Hit Service::HitTest(float x, float y) const noexcept {
    const Snapshot& view = Shown();
    for (uint32_t n = view.count; n > 0; --n) {
        const Row& row = view.rows[n - 1];
        if (row.input == Input::Pass || !Contains(row.clip, x, y)) {
            continue;
        }
        // Translate both half-open edges with the paint transform. Inverting
        // a fractional scale can round the right edge into the hit area.
        const Rect target{row.transform.m02, row.transform.m12, row.bounds.width * row.transform.m00,
                          row.bounds.height * row.transform.m11};
        if (!Contains(target, x, y)) {
            continue;
        }
        if (!row.enabled || row.input == Input::Block || view.bindingGeneration <= m_revoked) {
            return {Input::Block, n - 1, 0};
        }
        return {Input::Receive, n - 1, row.action};
    }
    return {};
}

Status Service::Focus(uint32_t row) noexcept {
    if (m_busy) {
        return Status::Reentrant;
    }
    if (row != kNone) {
        const Snapshot& shown = Shown();
        if (row >= shown.count) {
            return Status::InvalidArgument;
        }
        if (shown.bindingGeneration <= m_revoked || !CanFocus(shown.rows[row])) {
            return Status::Unavailable;
        }
    }
    m_focus = row;
    return Status::Ok;
}

uint32_t Service::Focused() const noexcept {
    return m_focus;
}

void Service::Invalidate() noexcept {
    if (m_busy) {
        return;
    }
    m_revoked = Shown().bindingGeneration;
    m_focus = kNone;
    m_buffers[1 - m_active].snapshot = {};
}

} // namespace nova::ui::layout
