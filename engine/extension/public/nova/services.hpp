#pragma once

#include <nova/runtime.hpp>

namespace nova::modules {

inline constexpr uint32_t kServiceCapacity = 64;

// Owner-thread callbacks. Start is called once. Pending schedules Poll. Set owns
// on the first acquisition, including partial failure. Ownership stays until
// Cleanup. Cancel (once) and Drain (repeat until Ok) cover all entered services.
// Cleanup is final, only for owners, and may report an error but cannot defer.
using ServiceCallback = Status (*)(void* context, RuntimeToken token, Stage stage, bool& owns) noexcept;

struct Service {
    uint64_t id = 0;
    const uint64_t* waits = nullptr;
    uint32_t waitCount = 0;
    void* context = nullptr;
    ServiceCallback invoke = nullptr;
};

struct ServicePath {
    uint64_t ids[kServiceCapacity + 1]{};
    uint32_t count = 0;
};

struct ServiceReport {
    uint64_t waiting = 0; // Pending preparation or the first unconfirmed drain.
    uint64_t firstFailure = 0;
    uint64_t cleanupFailure = 0;
};

struct ServiceOwner {
    uint64_t id = 0;
    bool owns = false;
    bool pendingDrain = false; // Stop requested and not confirmed, including services not yet polled.
};

// One non-moving set per Runtime. All calls use the Runtime owner thread.
// Keep the set and callback contexts alive until Stopped. Service descriptors
// and waits are borrowed only during Create. Reuse the set after Release.
class ServiceSet {
public:
    ServiceSet() noexcept = default;
    ServiceSet(const ServiceSet&) = delete;
    ServiceSet& operator=(const ServiceSet&) = delete;

    // Check the wait graph before allocating the Runtime. Supply an empty token.
    // On failure the output and any live instance are unchanged.
    [[nodiscard]] Status Create(const Service* services, uint32_t count, ServicePath& path,
                                RuntimeToken& out) noexcept;
    // No public readiness until every service has prepared. Missing is Unsupported.
    [[nodiscard]] Status Query(RuntimeToken token, uint64_t id) const noexcept;
    [[nodiscard]] Status Inspect(RuntimeToken token, ServiceReport& out) const noexcept;
    // Snapshot in preparation order. Include owners and outstanding drains. Inspect().waiting
    // identifies the actual wait point. Capacity writes only required. Null is valid to
    // probe with zero capacity. Other errors leave both outputs unchanged.
    [[nodiscard]] Status InspectOwners(RuntimeToken token, ServiceOwner* out, uint32_t capacity,
                                       uint32_t& required) const noexcept;
    // Check on the owner thread before accepting data for a pending preparation.
    // No transfer on rejection. The provider owns single settlement of its work.
    [[nodiscard]] Status CheckCompletion(RuntimeToken token, uint64_t id) const noexcept;

private:
    struct Entry {
        uint64_t id = 0;
        void* context = nullptr;
        ServiceCallback invoke = nullptr;
        bool owns = false;
    };

    static Status Advance(void* context, RuntimeToken token, Stage stage) noexcept;
    Status Prepare(Stage stage) noexcept;
    Status Stop(Stage stage) noexcept;
    Status Invoke(Entry& entry, Stage stage) noexcept;

    RuntimeToken m_token{};
    ServiceReport m_report{};
    Entry m_order[kServiceCapacity]{};
    uint32_t m_count = 0;
    uint32_t m_entered = 0;
    uint32_t m_draining = 0;
};

} // namespace nova::modules
