#pragma once
#include <nova/trace_session.hpp>
#include <nova/world_update_bridge.hpp>

namespace sample_app {
struct App;

struct Use {
    uint64_t frame = 0;
    uint64_t submission = 0;
    uint64_t presented = 0;
};

struct Assignment {
    nova::world::TextureUpdate field{};
    uint32_t states[3]{};
    uint64_t layer = 0;
    uint64_t write = 0;
};

struct Frozen {
    nova::trace::Key key{};
    Assignment source{};
};

struct Updates {
    bool enabled = false;
    uint32_t visible = 2;
    nova::resources::MountInfo catalogs[2]{};
    nova::resources::UpdateGate gate{0, 1, 0, 1};
    nova::resources::UpdateTicket pending{};
    uint64_t layer = 1;
    uint64_t accepted = 0;
    uint64_t prepared = 0;
    uint64_t published = 0;
    uint64_t failedStage = 0;
    uint64_t failedGuid = 0;
    uint64_t lastPhase = 0;
    uint64_t acceptedSession = 0;
    uint64_t acceptedSeq = 0;
    nova::world::Edit edit{};
    bool rejectUpload = false;
    bool fenced = false;
    Assignment live{};
    Frozen history[8]{};
    uint32_t cursor = 0;
    uint64_t observedMount = 0;
    Use firstTexture{};
    Use firstMain{};
    Use firstPreview{};
};

// These hooks are part of this external project only.
nova::Status UpdateFrame(App&) noexcept;
nova::Status RecordUse(App&, const nova::graphics::Receipt&, const nova::trace::Frame* saved) noexcept;
nova::Status ObserveUpdate(void*, const nova::trace::Reply&, nova::trace::Properties&) noexcept;
nova::Status CommandUpdate(void*, const nova::trace::Request&, const char*, uint32_t) noexcept;
nova::Status SyncUpdate(App&) noexcept;
void RevokeUpdate(App&) noexcept;
} // namespace sample_app
