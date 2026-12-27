#pragma once

#include "store.hpp"

namespace nova::resources::detail {
inline bool Stopped(const Store& store) noexcept {
    RuntimeInfo info{};
    return store.stopping || QueryRuntime(store.runtime, info) != Status::Ok || info.stopRequested;
}

// The directory is private and synchronous until publication. Check for
// shutdown on each external return so a stop in one file prevents the next
// size, read or project-type callback. Restore the original source before
// releasing, retrying or handing the catalog to a worker.
class OwnerRead {
public:
    OwnerRead(Store& store, Catalog& catalog) noexcept
        : m_store(store), m_source(catalog.directory.source), m_original(m_source) {
        m_source = {this, nullptr, nullptr, SizeOf, ReadAt, nullptr};
    }
    OwnerRead(const OwnerRead&) = delete;
    OwnerRead& operator=(const OwnerRead&) = delete;
    ~OwnerRead() noexcept {
        m_source = m_original;
    }

    ServiceConfig Validator() noexcept {
        ServiceConfig config = m_store.config;
        if (config.supports) {
            config.context = this;
            config.supports = Supports;
        }
        return config;
    }

private:
    static Status SizeOf(void* context, File file, uint64_t& bytes) noexcept {
        auto& self = *static_cast<OwnerRead*>(context);
        const Status status = self.m_original.size(self.m_original.context, file, bytes);
        return Stopped(self.m_store) ? Status::Cancelled : status;
    }
    static Status ReadAt(void* context, File file, uint64_t job, uint64_t offset, uint8_t* data, uint32_t bytes,
                         uint32_t& actual) noexcept {
        auto& self = *static_cast<OwnerRead*>(context);
        const Status status = self.m_original.read(self.m_original.context, file, job, offset, data, bytes, actual);
        return Stopped(self.m_store) ? Status::Cancelled : status;
    }
    static bool Supports(void* context, uint64_t guid, const FieldSpec* fields, uint32_t count) noexcept {
        auto& self = *static_cast<OwnerRead*>(context);
        const ServiceConfig& config = self.m_store.config;
        return config.supports(config.context, guid, fields, count) && !Stopped(self.m_store);
    }

    Store& m_store;
    Source& m_source;
    Source m_original;
};
} // namespace nova::resources::detail
