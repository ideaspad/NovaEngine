#include <nova/runtime.hpp>

#include <stdio.h>

namespace nova {
uint32_t InspectRuntimeSlots(uint64_t& reservations) noexcept;
}

namespace {
using namespace nova;

Status FailStart(void*, RuntimeToken, Stage stage) noexcept {
    switch (stage) {
        case Stage::Start:
            return Status::Failed;
        case Stage::Cleanup:
            return Status::Unavailable;
        default:
            return Status::Ok;
    }
}
} // namespace

int main() {
    using namespace nova;
    RuntimeConfig config{nullptr, FailStart};
    RuntimeToken token{};
    uint64_t reservations = 0;
    if (InspectRuntimeSlots(reservations) != 0 || reservations != 0 ||
        CreateRuntime(0, sizeof(config), &config, token) != Status::Incompatible ||
        CreateRuntime(kRuntimeVersion, sizeof(config) - 1, &config, token) != Status::Invalid ||
        CreateRuntime(kRuntimeVersion, sizeof(config), nullptr, token) != Status::Invalid ||
        InspectRuntimeSlots(reservations) != 0 || reservations != 0) {
        return 1;
    }
    RuntimeInfo info{};
    if (CreateRuntime(kRuntimeVersion, sizeof(config), &config, token) != Status::Ok ||
        InspectRuntimeSlots(reservations) != 1 || reservations != 1 ||
        Start(token) != Status::Failed || Pump(token) != Status::Unavailable ||
        QueryRuntime(token, info) != Status::Ok || info.firstError != Status::Failed ||
        info.cleanupError != Status::Unavailable || info.state != RuntimeState::Stopped ||
        Release(token) != Status::Ok || InspectRuntimeSlots(reservations) != 0) {
        return 2;
    }
    config = {};
    RuntimeToken ids[kRuntimeCapacity]{};
    for (RuntimeToken& id : ids) {
        if (CreateRuntime(kRuntimeVersion, sizeof(config), &config, id) != Status::Ok || Start(id) != Status::Ok) {
            return 3;
        }
    }
    const uint32_t peak = InspectRuntimeSlots(reservations);
    if (peak != kRuntimeCapacity || CreateRuntime(kRuntimeVersion, sizeof(config), &config, token) != Status::Capacity) {
        return 4;
    }
    for (RuntimeToken id : ids) {
        if (RequestStop(id) != Status::Ok || Pump(id) != Status::Ok || Release(id) != Status::Ok) {
            return 5;
        }
    }
    const uint32_t live = InspectRuntimeSlots(reservations);
    printf("Private slots initial=0 invalidReservations=0 peak=%u final=%u totalReservations=%llu\n", peak, live,
           static_cast<unsigned long long>(reservations));
    return live == 0 && reservations == kRuntimeCapacity + 1 ? 0 : 6;
}
