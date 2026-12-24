#include "graph.hpp"

namespace nova::jobs {
namespace {
constexpr uint32_t Bit(unsigned i) {
    return uint32_t{1} << i;
}
bool IsValidNodeName(StringView name) {
    return !name.IsEmpty() && name.CheckUtf8().IsValid() && !name.ContainsEmbeddedNul();
}
bool Trace(const Plan& graph, unsigned node, uint32_t& visited, uint32_t active, Chain& chain,
           Span<const System> systems, bool modules) {
    if (active & Bit(node)) {
        unsigned begin = 0;
        while (begin < chain.size && chain.names[begin] != systems[node].name) {
            ++begin;
        }
        if (begin >= chain.size) {
            chain = {};
            chain.names[0] = systems[node].name;
            chain.names[1] = systems[node].name;
            chain.size = 2;
            return true;
        }
        chain.size -= begin;
        for (unsigned i = 0; i < chain.size; ++i) {
            chain.names[i] = chain.names[i + begin];
        }
        if (chain.size < chain.names.Size()) {
            chain.names[chain.size++] = systems[node].name;
        }
        for (unsigned i = chain.size; i < chain.names.Size(); ++i) {
            chain.names[i] = {};
        }
        return true;
    }
    if (visited & Bit(node)) {
        return false;
    }
    visited |= Bit(node);
    if (chain.size >= kMaxNodes) {
        return false;
    }
    chain.names[chain.size++] = systems[node].name;
    uint32_t remainingDeps = graph.requiresMask[node];
    while (remainingDeps) {
        unsigned next = graph.count;
        for (unsigned i = 0; i < graph.count; ++i) {
            if (!(remainingDeps & Bit(i))) {
                continue;
            }
            if (next == graph.count || (!modules && systems[i].stableId < systems[next].stableId)) {
                next = i;
            }
        }
        if (next == graph.count) {
            break;
        }
        remainingDeps &= ~Bit(next);
        if (Trace(graph, next, visited, active | Bit(node), chain, systems, modules)) {
            return true;
        }
    }
    --chain.size;
    chain.names[chain.size] = {};
    return false;
}
} // namespace
bool Access::Conflicts(const Access& b) const {
    return (writes & (b.reads | b.writes)) || (reads & b.writes) ||
           (externalWrites & (b.externalReads | b.externalWrites)) || (externalReads & b.externalWrites);
}
bool Plan::Valid() const {
    if (count > kMaxNodes) {
        return false;
    }
    uint32_t seen = 0;
    for (unsigned i = 0; i < count; ++i) {
        const unsigned n = order[i];
        if (n >= count || (seen & Bit(n)) || (requiresMask[n] & ~seen)) {
            return false;
        }
        seen |= Bit(n);
    }
    return true;
}
bool Plan::DependsOn(unsigned node, unsigned prerequisite) const {
    if (count > kMaxNodes || node >= count || prerequisite >= count) {
        return false;
    }
    return (requiresMask[node] & Bit(prerequisite)) != 0u;
}
unsigned Plan::OrderPosition(unsigned node) const {
    if (count > kMaxNodes || node >= count) {
        return kMaxNodes;
    }
    for (unsigned i = 0; i < count; ++i) {
        if (order[i] == node) {
            return i;
        }
    }
    return kMaxNodes;
}
Error Plan::SelectFirstError(Span<const Error> nodeErrors, bool canonicalOrder) const {
    if (!Valid()) {
        return Error{ErrorCode::InvalidState, "Graph", "invalid plan"};
    }
    if (nodeErrors.Size() < count) {
        return Error{ErrorCode::InvalidArgument, "Graph", "error span too small"};
    }
    for (unsigned i = 0; i < count; ++i) {
        const unsigned node = canonicalOrder ? order[i] : i;
        if (!nodeErrors[node].IsOk()) {
            Error error = nodeErrors[node];
            if (error.position == 0) {
                error.position = node;
            }
            return error;
        }
    }
    return {};
}
Result<Plan> Compile(Span<const System> systems, Chain& diagnostic, bool modules) {
    diagnostic = {};
    if (systems.Size() > kMaxNodes) {
        return Error{ErrorCode::OutOfCapacity, "Graph", "nodes"};
    }
    Plan graph;
    graph.count = static_cast<unsigned>(systems.Size());
    for (unsigned i = 0; i < graph.count; ++i) {
        const System& s = systems[i];
        const bool nameValid = IsValidNodeName(s.name);
        if (!nameValid || static_cast<unsigned>(s.stage) > static_cast<unsigned>(Stage::Last)) {
            if (nameValid) {
                diagnostic.names[0] = s.name;
                diagnostic.size = 1;
            }
            return Error{ErrorCode::InvalidArgument, "Graph", "descriptor", i};
        }
        for (unsigned j = 0; j < i; ++j) {
            if (s.name == systems[j].name || s.stableId == systems[j].stableId) {
                diagnostic.names[0] = s.name;
                diagnostic.names[1] = systems[j].name;
                diagnostic.size = 2;
                return Error{ErrorCode::AlreadyExists, "Graph", "duplicate", i};
            }
        }
    }
    for (unsigned i = 0; i < graph.count; ++i) {
        const System& s = systems[i];
        for (size_t d = 0; d < s.after.Size(); ++d) {
            const StringView dep = s.after[d];
            if (!IsValidNodeName(dep)) {
                diagnostic.names[0] = s.name;
                diagnostic.size = 1;
                return Error{ErrorCode::InvalidArgument, "Graph", "dependency", i};
            }
            unsigned j = 0;
            while (j < graph.count && systems[j].name != dep) {
                ++j;
            }
            if (j == graph.count || s.stage != systems[j].stage || s.barrier != systems[j].barrier) {
                diagnostic.names[0] = s.name;
                diagnostic.names[1] = dep;
                diagnostic.size = 2;
                return Error{j == graph.count ? ErrorCode::MissingDependency : ErrorCode::InvalidState, "Graph",
                             j == graph.count ? "missing producer" : "cross-barrier", i};
            }
            graph.requiresMask[i] |= Bit(j);
        }
    }
    // Prefer the actual offending edge over a generic phase mismatch.
    for (unsigned i = 1; i < graph.count; ++i) {
        const System& s = systems[i];
        if (s.stage != systems[0].stage || s.barrier != systems[0].barrier) {
            diagnostic.names[0] = s.name;
            diagnostic.names[1] = systems[0].name;
            diagnostic.size = 2;
            return Error{ErrorCode::InvalidState, "Graph", "mixed phase", i};
        }
    }
    uint32_t emitted = 0;
    for (unsigned n = 0; n < graph.count; ++n) {
        unsigned best = graph.count;
        for (unsigned i = 0; i < graph.count; ++i) {
            if ((emitted & Bit(i)) || (graph.requiresMask[i] & ~emitted)) {
                continue;
            }
            if (best == graph.count || (!modules && systems[i].stableId < systems[best].stableId)) {
                best = i;
            }
        }
        if (best == graph.count) {
            uint32_t visited = emitted;
            uint32_t candidates =
                (graph.count == kMaxNodes ? UINT32_MAX : (Bit(graph.count) - 1u)) & ~emitted;
            while (candidates) {
                unsigned start = graph.count;
                for (unsigned i = 0; i < graph.count; ++i) {
                    if (!(candidates & Bit(i))) {
                        continue;
                    }
                    if (start == graph.count || (!modules && systems[i].stableId < systems[start].stableId)) {
                        start = i;
                    }
                }
                if (start == graph.count) {
                    break;
                }
                candidates &= ~Bit(start);
                if (Trace(graph, start, visited, 0, diagnostic, systems, modules)) {
                    break;
                }
            }
            return Error{ErrorCode::CyclicDependency, "Graph", "dependency cycle"};
        }
        graph.order[n] = best;
        // Orient implicit conflicts along a valid explicit topological order.
        for (unsigned j = 0; j < n; ++j) {
            const unsigned prior = graph.order[j];
            if (systems[best].access.Conflicts(systems[prior].access)) {
                graph.requiresMask[best] |= Bit(prior);
            }
        }
        emitted |= Bit(best);
    }
    return graph;
}
} // namespace nova::jobs
