#pragma once

#include "events.hpp"
#include <nova/services.hpp>

namespace nova::sample {

inline constexpr uint64_t kServiceA = 1;
inline constexpr uint64_t kServiceB = 2;
inline constexpr uint64_t kApplication = 3;

// Shared by the module and frame consumers. Add the application as the final
// dependent. Its Start and Cleanup record EnterApp and CleanupApp respectively.
struct ServicePair {
    modules::ServiceSet services;
    EventLog events;
    bool failB = false;
    bool pendingB = false;
    bool liveA = false;
    bool liveB = false;
    uint32_t pendingDrains = 0;
    uint32_t cancelCount = 0;
    uint32_t drainCount = 0;
    uint32_t releasedA = 0;
    uint32_t releasedB = 0;

    [[nodiscard]] Status Create(RuntimeToken& out, void* appContext = nullptr,
                                modules::ServiceCallback app = nullptr) noexcept {
        const modules::Service descriptors[] = {
            {kServiceB, &kServiceA, 1, this, RunB},
            {kServiceA, nullptr, 0, this, RunA},
            {kApplication, &kServiceB, 1, appContext, app}
        };
        modules::ServicePath path{};
        return services.Create(descriptors, app ? 3 : 2, path, out);
    }

private:
    static Status RunA(void* context, RuntimeToken, Stage stage, bool& owns) noexcept {
        ServicePair& self = *static_cast<ServicePair*>(context);
        if (stage == Stage::Start) {
            self.liveA = true;
            owns = true;
            return self.events.Push(Event::PrepareA) ? Status::Ok : Status::Failed;
        }
        if (stage == Stage::Cleanup) {
            ++self.releasedA;
            const bool ordered = self.liveA && !self.liveB;
            self.liveA = false;
            return ordered && self.events.Push(Event::ReleaseA) ? Status::Ok : Status::Conflict;
        }
        return Status::Ok;
    }

    static Status RunB(void* context, RuntimeToken, Stage stage, bool& owns) noexcept {
        ServicePair& self = *static_cast<ServicePair*>(context);
        if (!self.liveA) {
            return Status::Conflict;
        }
        if (stage == Stage::Start) {
            self.liveB = true;
            owns = true;
            if (!self.events.Push(Event::PrepareB) || self.failB) {
                return Status::Failed;
            }
        }
        if (stage == Stage::Start || stage == Stage::Poll) {
            return self.pendingB ? Status::Pending : Status::Ok;
        }
        if (stage == Stage::Cancel) {
            ++self.cancelCount;
            return self.events.Push(Event::Cancel) ? Status::Ok : Status::Failed;
        }
        if (stage == Stage::Drain) {
            if (self.drainCount++ == 0 && !self.events.Push(Event::Drain)) {
                return Status::Failed;
            }
            if (self.pendingDrains) {
                --self.pendingDrains;
                return Status::Pending;
            }
            return Status::Ok;
        }
        ++self.releasedB;
        const bool ordered = self.liveB;
        self.liveB = false;
        return ordered && self.events.Push(Event::ReleaseB) ? Status::Ok : Status::Conflict;
    }
};

} // namespace nova::sample
