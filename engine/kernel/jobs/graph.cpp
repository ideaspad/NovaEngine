#include "graph.hpp"

namespace nova::jobs {
namespace {
constexpr uint32_t Bit(unsigned i) {
    return uint32_t{1} << i;
}
bool Trace(const Plan& graph, unsigned node, uint32_t& visited, uint32_t active, Chain& chain,
           Span<const System> systems) {
    if (active & Bit(node)) {
        unsigned begin = 0;
        while (chain.names[begin] != systems[node].name) {
            ++begin;
        }
        chain.size -= begin;
        for (unsigned i = 0; i < chain.size; ++i) {
            chain.names[i] = chain.names[i + begin];
        }
        chain.names[chain.size++] = systems[node].name;
        return true;
    }
    if (visited & Bit(node)) {
        return false;
    }
    visited |= Bit(node);
    chain.names[chain.size++] = systems[node].name;
    for (unsigned i = 0; i < graph.count; ++i) {
        if ((graph.requiresMask[node] & Bit(i)) && Trace(graph, i, visited, active | Bit(node), chain, systems)) {
            return true;
        }
    }
    --chain.size;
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
Result<Plan> Compile(Span<const System> systems, Chain& diagnostic, bool modules) {
    diagnostic = {};
    if (systems.Size() > kMaxNodes) {
        return Error{ErrorCode::OutOfCapacity, "Graph", "nodes"};
    }
    Plan graph;
    graph.count = static_cast<unsigned>(systems.Size());
    for (unsigned i = 0; i < graph.count; ++i) {
        const System& s = systems[i];
        const bool nameValid = !s.name.IsEmpty() && s.name.CheckUtf8().IsValid() && !s.name.ContainsEmbeddedNul();
        if (!nameValid || static_cast<unsigned>(s.stage) > 6) {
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
            unsigned j = 0;
            while (j < graph.count && systems[j].name != s.after[d]) {
                ++j;
            }
            if (j == graph.count || s.stage != systems[j].stage || s.barrier != systems[j].barrier) {
                diagnostic.names[0] = s.name;
                diagnostic.names[1] = s.after[d];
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
            for (unsigned i = 0; i < graph.count; ++i) {
                if (Trace(graph, i, visited, 0, diagnostic, systems)) {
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
