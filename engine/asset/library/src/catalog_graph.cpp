#include "catalog.hpp"

#include "text/utf8.hpp"

namespace nova::resources::detail {
namespace {

constexpr uint8_t kStartup = 1;
constexpr uint8_t kOnDemand = 2;
constexpr uint32_t kHit = 1u << 31;
constexpr uint32_t kMaxReferences = 4096;

struct Visit {
    uint32_t level = 0;
    uint32_t edgeGroup = 0;
    uint32_t dependency = 0;
    uint8_t roots = 0;
    bool packed = false;
};

struct Edge {
    Text path{};
    Key target{};
    uint64_t source = 0;
    uint64_t node = 0;
    uint64_t component = 0;
    uint64_t field = 0;
};

bool ReadEdge(Cursor& cursor, Edge& edge) noexcept {
    Text expected{};
    if (!cursor.Take('{') || !cursor.Field("expectedType") || !cursor.String(expected) || !cursor.Take(',') ||
        !cursor.Field("field") || !cursor.String(edge.path) || !cursor.Take(',') || !cursor.Field("localId")) {
        return false;
    }
    if (Equal(expected, "Texture")) {
        edge.target.type = Kind::Texture;
    } else if (Equal(expected, "Prefab")) {
        edge.target.type = Kind::Prefab;
    } else {
        return false;
    }
    if (!cursor.Match("null")) {
        if (!cursor.Id(edge.target.localId)) {
            return false;
        }
        edge.target.hasLocalId = 1;
    }
    return cursor.Take(',') && cursor.Field("nodeLocalId") && cursor.Id(edge.node) && cursor.Take(',') &&
           cursor.Field("source") && cursor.Guid(edge.source) && cursor.Take(',') && cursor.Field("stableFieldId") &&
           cursor.Id(edge.field) && cursor.Take(',') && cursor.Field("target") && cursor.Guid(edge.target.guid) &&
           cursor.Take(',') && cursor.Field("typeGuid") && cursor.Guid(edge.component) && cursor.Take('}');
}

uint32_t FindField(const Directory& directory, Range fields, uint64_t id) noexcept {
    uint32_t first = fields.first;
    const uint32_t end = first + fields.count;
    uint32_t last = end;
    while (first < last) {
        const uint32_t mid = first + (last - first) / 2;
        if (directory.fields[mid].id < id) {
            first = mid + 1;
        } else {
            last = mid;
        }
    }
    return first < end && directory.fields[first].id == id ? first : kNone;
}

// Edge paths use source indices. Each cooked node has one additional leading intrinsic component.
bool BindField(Directory& directory, const Entry& entry, const Edge& edge) noexcept {
    Cursor path{edge.path.data, edge.path.size};
    uint32_t nodeIndex = 0;
    if (!path.Match("nodes[") || !path.Number32(nodeIndex) || nodeIndex >= entry.nodes.count || !path.Match("].")) {
        return false;
    }
    const Node& node = directory.nodes[entry.nodes.first + nodeIndex];
    if (node.localId != edge.node || node.components.count == 0) {
        return false;
    }
    uint32_t componentIndex = 0;
    uint64_t id = 0;
    if (path.Match("image")) {
        id = 1;
        if (!edge.target.hasLocalId) {
            return false;
        }
    } else if (path.Match("prefab")) {
        id = 2;
        if (edge.target.hasLocalId) {
            return false;
        }
    } else {
        if (!path.Match("components[") || !path.Number32(componentIndex) ||
            componentIndex >= node.components.count - 1 || !path.Match("].fields.") || !path.Number(id)) {
            return false;
        }
        ++componentIndex;
    }
    const Component& component = directory.components[node.components.first + componentIndex];
    if (path.pos != path.size || component.type != edge.component || edge.field != id) {
        return false;
    }
    const uint32_t slot = FindField(directory, component.fields, id);
    if (slot == kNone || directory.fields[slot].kind != edge.target.type || directory.references[slot].guid != 0) {
        return false;
    }
    directory.references[slot] = edge.target;
    return true;
}

// A referenced asset may have been bound already by another field. Every reference slot
// still needs its own edge, and a missing slot must report its owner rather than the last edge.
bool AllBound(const Directory& directory, const Entry& entry) noexcept {
    for (uint32_t i = 0; i < entry.nodes.count; ++i) {
        const Range components = directory.nodes[entry.nodes.first + i].components;
        for (uint32_t j = 0; j < components.count; ++j) {
            const Range fields = directory.components[components.first + j].fields;
            for (uint32_t k = 0; k < fields.count; ++k) {
                const uint32_t slot = fields.first + k;
                const Kind kind = directory.fields[slot].kind;
                if ((kind == Kind::Texture || kind == Kind::Prefab) && !directory.references[slot].guid) {
                    return false;
                }
            }
        }
    }
    return true;
}

// The project builder rejects blank names, control characters and ambiguous field locations.
// String() keeps canonical JSON escapes, so a quoted character is the only valid escape here.
bool ValidCollection(Text name) noexcept {
    if (!name.size) {
        return false;
    }
    const uint8_t first = name.data[0];
    if (name.size >= 3 && name.data[1] == ':' && name.data[2] == '/' &&
        ((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z'))) {
        return false;
    }
    bool nonBlank = false;
    uint32_t start = 0;
    uint32_t pos = 0;
    while (true) {
        if (pos == name.size || name.data[pos] == '/') {
            const Text part{name.data + start, pos - start};
            if (!part.size || Equal(part, ".") || Equal(part, "..")) {
                return false;
            }
            if (pos == name.size) {
                return nonBlank;
            }
            start = ++pos;
            nonBlank = true;
            continue;
        }
        if (name.data[pos] == '\\') {
            if (++pos == name.size || name.data[pos] != '"') {
                return false;
            }
        }
        const Utf8Decoded decoded = DecodeUtf8(name.data, name.size, pos);
        const uint32_t c = decoded.codePoint;
        if (decoded.error != Utf8Error::Ok || c < 0x20 || c == '[' || c == ']') {
            return false;
        }
        if (!(c == 0x20 || c == 0x85 || c == 0xa0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200a) || c == 0x2028 ||
              c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000)) {
            nonBlank = true;
        }
        pos += decoded.byteLength;
    }
}

bool RootField(Text field, Text collection, bool fromCollection, uint32_t group) noexcept {
    Cursor path{field.data, field.size};
    if (fromCollection) {
        if (!path.Match("collections.") || !ValidCollection(collection) || collection.size > path.size - path.pos ||
            Compare(collection, Text{path.data + path.pos, collection.size}) != 0) {
            return false;
        }
        path.pos += collection.size;
    } else if (!path.Match(group == kStartup ? "groups.startup" : "groups.onDemand")) {
        return false;
    }
    uint64_t number = 0;
    return path.Take('[') && path.Number(number) && path.Take(']') && path.pos == path.size;
}

// Parser state is local to a single, unpublished directory. All scratch is proportional to its asset count.
class GraphReader {
public:
    GraphReader(Cursor& cursor, Directory& directory) noexcept
        : m_cursor(cursor), m_directory(directory), m_visits(directory.allocator), m_order(directory.allocator) {}

    Result Parse() noexcept {
        if (m_directory.entries.Size() > kMaxAssets || m_directory.fields.Size() != m_directory.references.Size() ||
            !m_cursor.Take('{') || !m_cursor.Field("dependencies")) {
            return Invalid();
        }
        const uint32_t count = static_cast<uint32_t>(m_directory.entries.Size());
        if (!m_visits.Reserve(count) || !m_order.Reserve(count) || !m_directory.packed.Reserve(count)) {
            return OutOfMemory();
        }
        uint32_t startup = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (!m_visits.TryPushBack(Visit{}) || !m_directory.packed.TryPushBack(kNone)) {
                return OutOfMemory();
            }
            if (m_directory.entries[i].pack == File::Startup) {
                ++startup;
            }
        }
        m_directory.startup.order = {0, startup};
        m_directory.onDemand.order = {startup, count - startup};
        const Result dependencies = ReadDependencies();
        if (dependencies.status != Status::Ok) {
            return dependencies;
        }
        if (!m_cursor.Take(',') || !m_cursor.Field("edges") || !ReadEdges() || !m_cursor.Take(',') ||
            !m_cursor.Field("groups") || !m_cursor.Take('{') || !m_cursor.Field("onDemand") || !ReadRoots(kOnDemand) ||
            !m_cursor.Take(',') || !m_cursor.Field("startup") || !ReadRoots(kStartup) || !m_cursor.Take('}') ||
            !m_cursor.Take(',') || !m_cursor.Field("onDemand") ||
            !ReadPack(File::OnDemand, m_directory.onDemand.order) || !m_cursor.Take(',') || !m_cursor.Field("order") ||
            !ReadOrder() || !m_cursor.Take(',') || !m_cursor.Field("startup") ||
            !ReadPack(File::Startup, m_directory.startup.order) || !m_cursor.Take('}') || !CheckClosure()) {
            return Invalid();
        }
        return {};
    }

private:
    Result Invalid() const noexcept {
        return Fail(Status::Invalid, Fault::Graph, File::Catalog, m_guid, m_cursor.pos);
    }

    Result OutOfMemory() const noexcept {
        return Fail(Status::Capacity, Fault::Memory, File::Catalog, m_guid, m_cursor.pos);
    }

    Result ReadDependencies() noexcept {
        if (!m_cursor.Take('{')) {
            return Invalid();
        }
        for (uint32_t i = 0; i < m_directory.entries.Size(); ++i) {
            Entry& entry = m_directory.entries[i];
            m_guid = entry.guid;
            uint64_t source = 0;
            if ((i && !m_cursor.Take(',')) || !m_cursor.Guid(source) || source != entry.guid || !m_cursor.Take(':') ||
                !m_cursor.Take('[')) {
                return Invalid();
            }
            Range& range = entry.dependencies;
            range.first = static_cast<uint32_t>(m_directory.dependencies.Size());
            uint64_t previous = 0;
            while (!m_cursor.Take(']')) {
                uint64_t target = 0;
                if (range.count >= kMaxReferences || (range.count && !m_cursor.Take(',')) || !m_cursor.Guid(target) ||
                    target <= previous) {
                    return Invalid();
                }
                const uint32_t index = Find(m_directory, target);
                if (index == kNone || index == i) {
                    return Invalid();
                }
                if (!Append(m_directory.dependencies, index)) {
                    return OutOfMemory();
                }
                ++range.count;
                previous = target;
            }
        }
        m_guid = 0;
        return m_cursor.Take('}') ? Result{} : Invalid();
    }

    bool ReadEdges() noexcept {
        if (!m_cursor.Take('[')) {
            return false;
        }
        uint32_t source = kNone;
        uint32_t remaining = 0;
        uint32_t group = 0;
        Text previous{};
        while (!m_cursor.Take(']')) {
            Edge edge{};
            if ((source != kNone && !m_cursor.Take(',')) || !ReadEdge(m_cursor, edge)) {
                m_guid = edge.source;
                return false;
            }
            if (edge.source != m_guid) {
                if (remaining != 0) {
                    return false;
                }
                m_guid = edge.source;
                source = Find(m_directory, m_guid);
                if (source == kNone || m_visits[source].edgeGroup != 0) {
                    return false;
                }
                m_visits[source].edgeGroup = ++group;
                const Range deps = m_directory.entries[source].dependencies;
                remaining = deps.count;
                // Stamp this source's direct dependencies. Many fields may use one target.
                for (uint32_t i = 0; i < deps.count; ++i) {
                    m_visits[m_directory.dependencies[deps.first + i]].dependency = group;
                }
            } else if (Compare(previous, edge.path) >= 0) {
                return false;
            }
            previous = edge.path;
            const uint32_t target = Find(m_directory, edge.target.guid);
            if (target == kNone || (m_visits[target].dependency & ~kHit) != group) {
                return false;
            }
            const Entry& asset = m_directory.entries[target];
            if (asset.type != edge.target.type ||
                (edge.target.hasLocalId && !FindSlice(m_directory, asset, edge.target.localId)) ||
                !BindField(m_directory, m_directory.entries[source], edge)) {
                return false;
            }
            if (m_visits[target].dependency == group) {
                m_visits[target].dependency |= kHit;
                --remaining;
            }
        }
        if (remaining != 0) {
            return false;
        }
        m_guid = 0;
        return true;
    }

    bool ReadRoots(uint8_t group) noexcept {
        if (!m_cursor.Take('[')) {
            return false;
        }
        uint32_t count = 0;
        while (!m_cursor.Take(']')) {
            if (count >= kMaxAssets || (count && !m_cursor.Take(',')) || !m_cursor.Take('{')) {
                return false;
            }
            ++count;
            Text collection{};
            Text field{};
            Text source{};
            const bool fromCollection = m_cursor.Field("collection");
            if (fromCollection && (!m_cursor.String(collection) || !m_cursor.Take(','))) {
                return false;
            }
            if (!m_cursor.Field("field") || !m_cursor.String(field) || !m_cursor.Take(',') || !m_cursor.Field("guid") ||
                !m_cursor.Guid(m_guid) || !m_cursor.Take(',') || !m_cursor.Field("source") ||
                !m_cursor.String(source) || !Equal(source, "nova.project.json") || !m_cursor.Take('}') ||
                !RootField(field, collection, fromCollection, group)) {
                return false;
            }
            const uint32_t index = Find(m_directory, m_guid);
            if (index == kNone) {
                return false;
            }
            m_visits[index].roots |= group;
            m_guid = 0;
        }
        return true;
    }

    bool ReadPack(File file, Range range) noexcept {
        if (!m_cursor.Take('[')) {
            return false;
        }
        uint32_t count = 0;
        while (!m_cursor.Take(']')) {
            if ((count && !m_cursor.Take(',')) || !m_cursor.Guid(m_guid)) {
                return false;
            }
            const uint32_t index = Find(m_directory, m_guid);
            if (index == kNone || count >= range.count || m_directory.entries[index].pack != file ||
                m_visits[index].packed) {
                return false;
            }
            m_visits[index].packed = true;
            m_directory.packed[range.first + count] = index;
            ++count;
            m_guid = 0;
        }
        if (count != range.count) {
            for (uint32_t i = 0; i < m_directory.entries.Size(); ++i) {
                if (m_directory.entries[i].pack == file && !m_visits[i].packed) {
                    m_guid = m_directory.entries[i].guid;
                    break;
                }
            }
            return false;
        }
        return true;
    }

    bool ReadOrder() noexcept {
        if (!m_cursor.Take('[')) {
            return false;
        }
        uint32_t previousLevel = 0;
        uint64_t previousGuid = 0;
        uint32_t edgeGroup = 0;
        while (!m_cursor.Take(']')) {
            if ((m_order.Size() && !m_cursor.Take(',')) || !m_cursor.Guid(m_guid)) {
                return false;
            }
            const uint32_t source = Find(m_directory, m_guid);
            if (source == kNone || m_visits[source].level || !AllBound(m_directory, m_directory.entries[source])) {
                return false;
            }
            Visit& visit = m_visits[source];
            const Range deps = m_directory.entries[source].dependencies;
            if (deps.count && visit.edgeGroup != ++edgeGroup) {
                return false;
            }
            // A zero level is unvisited. Every cycle has a dependency that has not yet appeared.
            uint32_t level = 1;
            for (uint32_t j = 0; j < deps.count; ++j) {
                const uint32_t prior = m_visits[m_directory.dependencies[deps.first + j]].level;
                if (!prior) {
                    return false;
                }
                if (level <= prior) {
                    level = prior + 1;
                }
            }
            if (level < previousLevel || (level == previousLevel && m_guid <= previousGuid) ||
                !m_order.TryPushBack(source)) {
                return false;
            }
            visit.level = level;
            previousLevel = level;
            previousGuid = m_guid;
            m_guid = 0;
        }
        if (m_order.Size() != m_directory.entries.Size()) {
            for (uint32_t i = 0; i < m_visits.Size(); ++i) {
                if (!m_visits[i].level) {
                    m_guid = m_directory.entries[i].guid;
                    break;
                }
            }
            return false;
        }
        return true;
    }

    bool CheckClosure() noexcept {
        // Dependants precede their dependencies in reverse order. Propagate both groups once.
        for (size_t i = m_order.Size(); i > 0; --i) {
            const uint32_t source = m_order[i - 1];
            const Entry& entry = m_directory.entries[source];
            const uint8_t roots = m_visits[source].roots;
            const File pack = (roots & kStartup) ? File::Startup : File::OnDemand;
            if (!roots || entry.pack != pack) {
                m_guid = entry.guid;
                return false;
            }
            for (uint32_t j = 0; j < entry.dependencies.count; ++j) {
                const uint32_t target = m_directory.dependencies[entry.dependencies.first + j];
                m_visits[target].roots |= roots;
            }
        }
        uint32_t startup = m_directory.startup.order.first;
        uint32_t demand = m_directory.onDemand.order.first;
        for (uint32_t i = 0; i < m_order.Size(); ++i) {
            const uint32_t source = m_order[i];
            const Entry& entry = m_directory.entries[source];
            const uint32_t position = entry.pack == File::Startup ? startup++ : demand++;
            if (m_directory.packed[position] != source) {
                m_guid = entry.guid;
                return false;
            }
        }
        return true;
    }

    Cursor& m_cursor;
    Directory& m_directory;
    Array<Visit> m_visits;
    Array<uint32_t> m_order;
    uint64_t m_guid = 0;
};

} // namespace

Result ParseGraph(Cursor& cursor, Directory& directory) noexcept {
    return GraphReader(cursor, directory).Parse();
}

} // namespace nova::resources::detail
