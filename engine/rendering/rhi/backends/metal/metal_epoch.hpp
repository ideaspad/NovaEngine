#pragma once

#include "sequence/error.hpp"

#include <stdint.h>

namespace nova::rhi::metal {

// A lost device drops its native implementation before the common resource
// tables can be rebuilt. Keep this state outside that implementation so an
// allocation failure cannot turn the next Open into a fresh-device fast path.
class EpochRestore {
public:
    void Begin(uint32_t nextEpoch) noexcept {
        m_epoch = nextEpoch;
        m_pending = true;
    }

    template <class ResetTables>
    [[nodiscard]] ErrorCode Resume(ResetTables&& reset) noexcept {
        if (!m_pending) return ErrorCode::Ok;
        if (!m_epoch) return ErrorCode::OutOfCapacity;
        if (!reset(m_epoch)) return ErrorCode::OutOfMemory;
        m_pending = false;
        return ErrorCode::Ok;
    }

private:
    uint32_t m_epoch = 0u;
    bool m_pending = false;
};

} // namespace nova::rhi::metal
