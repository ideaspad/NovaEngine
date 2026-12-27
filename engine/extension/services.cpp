#include <nova/services.hpp>

namespace nova::modules {
namespace {

// Wait edges belong to startup, independently of the generated link graph.
// The path is also the bounded DFS stack. Preserve it on the first failure.
struct Plan {
    bool complete[kServiceCapacity]{};
    uint32_t order[kServiceCapacity]{};
    uint32_t size = 0;

    Status Visit(const Service* services, uint32_t count, uint64_t id, ServicePath& path) noexcept {
        path.ids[path.count++] = id;
        uint32_t index = 0;
        while (index < count && services[index].id != id) {
            ++index;
        }
        if (index == count) {
            return Status::Unavailable;
        }
        if (!complete[index]) {
            for (uint32_t i = 0; i + 1 < path.count; ++i) {
                if (path.ids[i] == id) {
                    return Status::Conflict;
                }
            }
            const Service& service = services[index];
            for (uint32_t i = 0; i < service.waitCount; ++i) {
                const Status status = Visit(services, count, service.waits[i], path);
                if (status != Status::Ok) {
                    return status;
                }
            }
            order[size++] = index;
            complete[index] = true;
        }
        --path.count;
        return Status::Ok;
    }
};

} // namespace

Status ServiceSet::Create(const Service* services, uint32_t count, ServicePath& path, RuntimeToken& out) noexcept {
    path = {};
    RuntimeInfo state{};
    if (out != RuntimeToken{} || (m_token.id && QueryRuntime(m_token, state) != Status::Stale)) {
        return Status::Conflict;
    }
    if (count > kServiceCapacity) {
        return Status::Capacity;
    }
    if (count && !services) {
        return Status::Invalid;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const Service& service = services[i];
        if (!service.id || !service.invoke || (service.waitCount && !service.waits)) {
            return Status::Invalid;
        }
        if (service.waitCount > kServiceCapacity) {
            return Status::Capacity;
        }
        for (uint32_t j = 0; j < i; ++j) {
            if (services[j].id == service.id) {
                path.ids[path.count++] = service.id;
                return Status::Conflict;
            }
        }
    }
    Plan plan{};
    for (uint32_t i = 0; i < count; ++i) {
        const Status status = plan.Visit(services, count, services[i].id, path);
        if (status != Status::Ok) {
            return status;
        }
    }

    const RuntimeConfig config{this, Advance};
    RuntimeToken created{};
    const Status result = CreateRuntime(kRuntimeVersion, sizeof(config), &config, created);
    if (result != Status::Ok) {
        return result;
    }
    m_token = created;
    m_report = {};
    m_count = count;
    m_entered = 0;
    m_draining = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const Service& source = services[plan.order[i]];
        m_order[i] = {source.id, source.context, source.invoke, false};
    }
    out = created;
    return Status::Ok;
}

Status ServiceSet::Query(RuntimeToken token, uint64_t id) const noexcept {
    RuntimeInfo info{};
    const Status checked = QueryRuntime(token, info);
    if (checked != Status::Ok || token != m_token) {
        return checked == Status::Ok ? Status::Stale : checked;
    }
    for (uint32_t i = 0; i < m_count; ++i) {
        if (m_order[i].id == id) {
            if (info.firstError != Status::Ok) {
                return info.firstError;
            }
            if (info.stopRequested) {
                return Status::Unavailable;
            }
            return info.state == RuntimeState::Ready || info.state == RuntimeState::InFrame
                       ? Status::Ok
                       : Status::Pending;
        }
    }
    return Status::Unsupported;
}

Status ServiceSet::Inspect(RuntimeToken token, ServiceReport& out) const noexcept {
    RuntimeInfo state{};
    const Status checked = QueryRuntime(token, state);
    if (checked != Status::Ok || token != m_token) {
        return checked == Status::Ok ? Status::Stale : checked;
    }
    out = m_report;
    return Status::Ok;
}

Status ServiceSet::InspectOwners(RuntimeToken token, ServiceOwner* out, uint32_t capacity,
                                 uint32_t& required) const noexcept {
    RuntimeInfo state{};
    const Status checked = QueryRuntime(token, state);
    if (checked != Status::Ok || token != m_token) {
        return checked == Status::Ok ? Status::Stale : checked;
    }
    const uint32_t draining = state.stopRequested ? m_draining : 0;
    uint32_t count = draining;
    for (uint32_t i = draining; i < m_entered; ++i) {
        if (m_order[i].owns) {
            ++count;
        }
    }
    if (capacity < count) {
        required = count;
        return Status::Capacity;
    }
    if (count && !out) {
        return Status::Invalid;
    }
    uint32_t destination = 0;
    for (uint32_t i = 0; i < m_entered; ++i) {
        const Entry& entry = m_order[i];
        if (entry.owns || i < draining) {
            out[destination++] = {entry.id, entry.owns, i < draining};
        }
    }
    required = count;
    return Status::Ok;
}

Status ServiceSet::CheckCompletion(RuntimeToken token, uint64_t id) const noexcept {
    RuntimeInfo state{};
    const Status checked = QueryRuntime(token, state);
    if (checked != Status::Ok) {
        return checked;
    }
    if (token != m_token || state.state != RuntimeState::Starting || state.stopRequested || !id
        || id != m_report.waiting) {
        return Status::Stale;
    }
    return Status::Ok;
}

Status ServiceSet::Advance(void* context, RuntimeToken token, Stage stage) noexcept {
    ServiceSet& self = *static_cast<ServiceSet*>(context);
    if (self.m_token != token) {
        return Status::Stale;
    }
    if (stage == Stage::Start || stage == Stage::Poll) {
        return self.Prepare(stage);
    }
    return self.Stop(stage);
}

Status ServiceSet::Invoke(Entry& entry, Stage stage) noexcept {
    bool owns = entry.owns;
    Status status = entry.invoke(entry.context, m_token, stage, owns);
    const bool preparing = stage == Stage::Start || stage == Stage::Poll;
    if (preparing && owns) {
        entry.owns = true;
    }
    if (stage == Stage::Cleanup) {
        entry.owns = false;
        if (status == Status::Pending) {
            status = Status::Invalid;
        }
    }
    if (status != Status::Ok && status != Status::Pending) {
        if (!m_report.firstFailure) {
            m_report.firstFailure = entry.id;
        }
        if (!preparing && !m_report.cleanupFailure) {
            m_report.cleanupFailure = entry.id;
        }
    }
    return status;
}

Status ServiceSet::Prepare(Stage stage) noexcept {
    m_report.waiting = 0;
    while (stage == Stage::Poll || m_entered < m_count) {
        if (stage == Stage::Start) {
            ++m_entered;
            // Stop can be requested before the next pump reaches Cancel.
            m_draining = m_entered;
        }
        Entry& entry = m_order[m_entered - 1];
        const Status status = Invoke(entry, stage);
        if (status == Status::Pending) {
            m_report.waiting = entry.id;
        }
        if (status != Status::Ok) {
            return status;
        }
        RuntimeInfo state{};
        const Status checked = QueryRuntime(m_token, state);
        if (checked != Status::Ok || state.stopRequested) {
            return checked;
        }
        stage = Stage::Start;
    }
    return Status::Ok;
}

Status ServiceSet::Stop(Stage stage) noexcept {
    Status first = Status::Ok;
    if (stage == Stage::Cancel) {
        m_report.waiting = 0;
        for (uint32_t i = m_entered; i > 0; --i) {
            const Status status = Invoke(m_order[i - 1], stage);
            if (first == Status::Ok && status != Status::Pending) {
                first = status;
            }
        }
    } else if (stage == Stage::Drain) {
        // Already confirmed services must not see Drain a second time.
        while (m_draining) {
            Entry& entry = m_order[m_draining - 1];
            const Status status = Invoke(entry, stage);
            if (status != Status::Ok) {
                m_report.waiting = entry.id;
                return status;
            }
            --m_draining;
        }
        m_report.waiting = 0;
    } else {
        while (m_entered) {
            Entry& entry = m_order[m_entered - 1];
            if (entry.owns) {
                const Status status = Invoke(entry, stage);
                if (first == Status::Ok) {
                    first = status;
                }
            }
            --m_entered;
        }
    }
    return first;
}

} // namespace nova::modules
