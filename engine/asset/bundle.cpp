#include "bundle.hpp"

namespace nova::asset {
namespace {
Error Bad(ErrorCode code, const char* msg, uint32_t pos = 0) {
    return {code, "Bundle", msg, pos};
}
bool Identifier(StringView s) {
    if (!s.Size() || s.Size() > 128 || s[0] == '.' || s[s.Size() - 1] == '.') {
        return false;
    }
    for (size_t i = 0; i < s.Size(); ++i) {
        char c = s[i];
        if (c == '.' && i && s[i - 1] == '.') {
            return false;
        }
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')) {
            return false;
        }
    }
    return true;
}
bool Path(StringView path) {
    if (!path.StartsWith("res://") || path.Size() > 512) {
        return false;
    }
    size_t start = 6;
    for (size_t i = start; i <= path.Size(); ++i) {
        if (i == path.Size() || path[i] == '/') {
            if (i == start || path[i - 1] == '.' || path[i - 1] == ' ') {
                return false;
            }
            start = i + 1;
        } else {
            char c = path[i];
            if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' ||
                  c == '_')) {
                return false;
            }
        }
    }
    return true;
}
bool SamePath(StringView a, StringView b) {
    if (a.Size() != b.Size()) {
        return false;
    }
    for (size_t i = 0; i < a.Size(); ++i) {
        auto fold = [](char c) { return c >= 'A' && c <= 'Z' ? c + 32 : int(c); };
        if (fold(a[i]) != fold(b[i])) {
            return false;
        }
    }
    return true;
}

struct PathKey {
    StringView path;
    bool operator==(const PathKey& other) const {
        return SamePath(path, other.path);
    }
    friend uint64_t HashKey(const PathKey& key) noexcept {
        uint64_t h = kFnvOffsetBasis64;
        for (size_t i = 0; i < key.path.Size(); ++i) {
            const char c = key.path[i];
            h ^= uint8_t(c >= 'A' && c <= 'Z' ? c + 32 : c);
            h *= kFnvPrime64;
        }
        return h;
    }
};
} // namespace

class ManifestReader {
public:
    explicit ManifestReader(Manifest& manifest) : m(manifest), text(manifest.m_text.View()) {}
    Result<void> Parse(bool layout, DependencyDiagnostic* diagnostic) {
        if (!Eat('{')) {
            return Syntax();
        }
        constexpr const char* keys[] = {"bundleFormatVersion", "engineAbiMajor", "engineAbiMinorMin",
                                        "scriptMode",          "gameId",         "entryScript",
                                        "initialScene",        "assets",         "requiredFeatures",
                                        "logicalResolution",   "fixedTickHz",    "title"};
        uint32_t seen = 0;
        do {
            int key = Field(keys, seen);
            uint32_t n = 0;
            StringView value;
            switch (key) {
                case 0:
                case 1:
                case 2:
                    if (!Number(n) || n != (key == 2 ? 0u : 1u)) {
                        return Bad(ErrorCode::VersionMismatch, "format or ABI");
                    }
                    break;
                case 3:
                    if (!StringToken(value) || value != "source") {
                        return Bad(ErrorCode::UnsupportedPlatform, "source mode required");
                    }
                    break;
                case 4:
                    if (!StringToken(m.m_gameId) || !Identifier(m.m_gameId)) {
                        return Syntax();
                    }
                    break;
                case 5:
                    if (!StringToken(m.m_script) || !Path(m.m_script)) {
                        return Syntax();
                    }
                    break;
                case 6:
                    if (!StringToken(m.m_scene) || !Path(m.m_scene)) {
                        return Syntax();
                    }
                    break;
                case 7: {
                    if (!Eat('[')) {
                        return Syntax();
                    }
                    FlatHashMap<PathKey, uint32_t> paths(m.m_entries.GetAllocator());
                    do {
                        auto& entries = m.m_entries;
                        const auto index = uint32_t(entries.Size());
                        if (index == AssetManager::kCapacity) {
                            return Bad(ErrorCode::OutOfCapacity, "asset count");
                        }
                        BundleEntry entry{};
                        if (!Entry(entry)) {
                            return Syntax();
                        }
                        const PathKey path{entry.path};
                        if (m.m_byGuid.Contains(entry.key.guid) || paths.Contains(path)) {
                            return Bad(ErrorCode::DuplicateKey, "duplicate GUID or path");
                        }
                        if ((index == entries.Capacity() && !entries.Reserve(index ? index * 2 : 8)) ||
                            !entries.TryPushBack(entry) ||
                            m.m_byGuid.TryInsert(entry.key.guid, index) != decltype(m.m_byGuid)::MapStatus::Ok ||
                            paths.TryInsert(path, index) != decltype(paths)::MapStatus::Ok) {
                            return Bad(ErrorCode::OutOfMemory, "manifest entries");
                        }
                    } while (Eat(','));
                    if (!Eat(']')) {
                        return Syntax();
                    }
                    break;
                }
                case 8:
                    if (!Eat('[')) {
                        return Syntax();
                    }
                    if (!Eat(']')) {
                        do {
                            if (!StringToken(value)) {
                                return Syntax();
                            }
                            if (value != "scene" && !(layout && value == "ui-layout")) {
                                return Bad(ErrorCode::UnsupportedPlatform, "feature");
                            }
                        } while (Eat(','));
                        if (!Eat(']')) {
                            return Syntax();
                        }
                    }
                    break;
                case 9:
                    if (!Eat('[') || !Number(n) || !n || n > 16384 || !Eat(',') || !Number(n) || !n || n > 16384 ||
                        !Eat(']')) {
                        return Syntax();
                    }
                    break;
                case 10:
                    if (!Number(n) || !n || n > 1000) {
                        return Syntax();
                    }
                    break;
                case 11:
                    if (!StringToken(value)) {
                        return Syntax();
                    }
                    break;
                default:
                    return Syntax();
            }
        } while (Eat(','));
        if (!Eat('}') || (seen & 255u) != 255u) {
            return Syntax();
        }
        Space();
        if (pos != text.Size()) {
            return Syntax();
        }
        return m.Resolve(diagnostic);
    }

private:
    Error Syntax() const {
        return Bad(ErrorCode::InvalidEncoding, "manifest field, path or syntax", pos);
    }
    void Space() {
        while (pos < text.Size() && (text[pos] == ' ' || text[pos] == '\n' || text[pos] == '\r' || text[pos] == '\t')) {
            ++pos;
        }
    }
    bool Eat(char c) {
        Space();
        if (pos == text.Size() || text[pos] != c) {
            return false;
        }
        ++pos;
        return true;
    }
    bool StringToken(StringView& value) {
        if (!Eat('"')) {
            return false;
        }
        uint32_t start = pos;
        while (pos < text.Size() && text[pos] != '"') {
            if (uint8_t(text[pos]) < 32 || text[pos] == '\\') {
                return false;
            }
            ++pos;
        }
        if (pos == text.Size()) {
            return false;
        }
        value = text.Substr(start, pos - start);
        ++pos;
        return true;
    }
    bool Number(uint32_t& n) {
        Space();
        n = 0;
        uint32_t start = pos;
        while (pos < text.Size() && text[pos] >= '0' && text[pos] <= '9') {
            uint32_t digit = text[pos++] - '0';
            if (n > (UINT32_MAX - digit) / 10) {
                return false;
            }
            n = n * 10 + digit;
        }
        return pos > start && (pos == start + 1 || text[start] != '0');
    }
    template <size_t N> int Field(const char* const (&keys)[N], uint32_t& seen) {
        StringView name;
        if (!StringToken(name) || !Eat(':')) {
            return -1;
        }
        for (uint32_t i = 0; i < N; ++i) {
            if (name == keys[i] && !(seen & (1u << i))) {
                seen |= 1u << i;
                return int(i);
            }
        }
        return -1;
    }
    bool Guid(AssetGUID& id) {
        StringView s;
        if (!StringToken(s) || !s.StartsWith("0x") || s.Size() > 18) {
            return false;
        }
        for (size_t i = 2; i < s.Size(); ++i) {
            char c = s[i];
            if (c >= 'A' && c <= 'F') {
                c = char(c + 32);
            }
            if (c >= 'a' && c <= 'f') {
                id = id * 16 + c - 'a' + 10;
            } else if (c >= '0' && c <= '9') {
                id = id * 16 + c - '0';
            } else {
                return false;
            }
        }
        return id != 0;
    }
    bool Entry(BundleEntry& e) {
        if (!Eat('{')) {
            return false;
        }
        uint32_t seen = 0;
        constexpr const char* keys[] = {"guid", "path", "type", "preload", "dependencies", "width", "height"};
        do {
            switch (Field(keys, seen)) {
                case 0:
                    if (!Guid(e.key.guid)) {
                        return false;
                    }
                    break;
                case 1:
                    if (!StringToken(e.path) || !Path(e.path)) {
                        return false;
                    }
                    break;
                case 2: {
                    StringView name;
                    if (!StringToken(name)) {
                        return false;
                    }
                    constexpr const char* types[] = {"Blob", "Texture", "Scene", "Script", "UIDocument", "UIStyle"};
                    uint32_t i = 0;
                    while (i < 6 && name != types[i]) {
                        ++i;
                    }
                    if (i == 6) {
                        return false;
                    }
                    e.key.type = AssetType(i);
                    break;
                }
                case 3:
                    Space();
                    if (text.Substr(pos, 4) == "true") {
                        pos += 4;
                        e.preload = true;
                    } else if (text.Substr(pos, 5) == "false") {
                        pos += 5;
                    } else {
                        return false;
                    }
                    break;
                case 4:
                    if (!Eat('[')) {
                        return false;
                    }
                    if (!Eat(']')) {
                        do {
                            if (e.dependencyCount == 16 || !Guid(e.dependencies[e.dependencyCount])) {
                                return false;
                            }
                            for (uint32_t j = 0; j < e.dependencyCount; ++j) {
                                if (e.dependencies[j] == e.dependencies[e.dependencyCount]) {
                                    return false;
                                }
                            }
                            ++e.dependencyCount;
                        } while (Eat(','));
                        if (!Eat(']')) {
                            return false;
                        }
                    }
                    break;
                case 5:
                    if (!Number(e.width) || !e.width || e.width > 4096) {
                        return false;
                    }
                    break;
                case 6:
                    if (!Number(e.height) || !e.height || e.height > 4096) {
                        return false;
                    }
                    break;
                default:
                    return false;
            }
        } while (Eat(','));
        return Eat('}') && (seen & 7u) == 7u &&
               ((!e.width && !e.height) || (e.width && e.height && e.key.type == AssetType::Texture));
    }
    Manifest& m;
    StringView text;
    uint32_t pos = 0;
};

Result<Manifest> Manifest::Parse(AllocatorContext allocator, StringView json, bool layoutAvailable,
                                 DependencyDiagnostic* diagnostic) {
    if (diagnostic) {
        *diagnostic = {};
    }
    if (!json.Data() || json.Size() > 4u * 1024 * 1024 || !ValidateUtf8(json.Data(), json.Size()).IsValid()) {
        return Bad(ErrorCode::InvalidEncoding, "manifest input");
    }
    Manifest manifest;
    manifest.m_entries = Array<BundleEntry>(allocator);
    manifest.m_byGuid = FlatHashMap<AssetGUID, uint32_t>(allocator);
    manifest.m_order = Array<uint32_t>(allocator);
    manifest.m_text = String(allocator);
    if (!manifest.m_text.TryAssign(json)) {
        return Bad(ErrorCode::OutOfMemory, "manifest bytes");
    }
    auto result = ManifestReader(manifest).Parse(layoutAvailable, diagnostic);
    if (!result) {
        return result.GetError();
    }
    return manifest;
}
const BundleEntry* Manifest::Find(AssetGUID guid) const {
    const auto* index = m_byGuid.Find(guid);
    return index ? m_entries.Data() + *index : nullptr;
}
Result<void> Manifest::Resolve(DependencyDiagnostic* diagnostic) {
    struct Node {
        uint32_t first = UINT32_MAX;
        uint32_t pending = 0;
        bool required = false;
    };
    struct Edge {
        uint32_t dependent;
        uint32_t next;
    };
    const auto allocator = m_entries.GetAllocator();
    const auto entries = Entries();
    const uint32_t count = uint32_t(entries.Size());
    Array<Node> nodes(allocator);
    Array<Edge> edges(allocator);
    Array<uint32_t> ready(allocator);
    size_t edgeCount = 0;
    for (uint32_t i = 0; i < count; ++i) {
        edgeCount += entries[i].dependencyCount;
    }
    if (!nodes.Reserve(count) || !edges.Reserve(edgeCount) || !ready.Reserve(count) || !m_order.Reserve(count)) {
        return Bad(ErrorCode::OutOfMemory, "dependency graph");
    }
    bool scene = false;
    bool script = false;
    for (uint32_t i = 0; i < count; ++i) {
        const auto& entry = entries[i];
        const bool isScene = entry.path == m_scene;
        const bool isScript = entry.path == m_script;
        scene |= isScene && entry.key.type == AssetType::Scene;
        script |= isScript && entry.key.type == AssetType::Script;
        if (!nodes.TryPushBack({UINT32_MAX, entry.dependencyCount, isScene || isScript || entry.preload})) {
            return Bad(ErrorCode::OutOfCapacity, "dependency nodes");
        }
    }
    // A min-heap preserves the v1 tie-break regardless of source ordering.
    const auto less = [&](uint32_t a, uint32_t b) { return entries[a].key.guid < entries[b].key.guid; };
    const auto enqueue = [&](uint32_t index) {
        size_t child = ready.Size();
        if (!ready.TryPushBack(index)) {
            return false;
        }
        while (child > 0) {
            const size_t parent = (child - 1) / 2;
            if (!less(index, ready.Data()[parent])) {
                break;
            }
            ready.Data()[child] = ready.Data()[parent];
            child = parent;
        }
        ready.Data()[child] = index;
        return true;
    };
    for (uint32_t i = 0; i < count; ++i) {
        const auto& entry = entries[i];
        if (!entry.dependencyCount && !enqueue(i)) {
            return Bad(ErrorCode::OutOfCapacity, "ready entries");
        }
        for (uint32_t j = 0; j < entry.dependencyCount; ++j) {
            const auto* dep = m_byGuid.Find(entry.dependencies[j]);
            if (!dep) {
                if (diagnostic) {
                    diagnostic->ownerGuid = entry.key.guid;
                    diagnostic->missingGuid = entry.dependencies[j];
                    diagnostic->chain[0] = entry.key.guid;
                    diagnostic->chain[1] = entry.dependencies[j];
                    diagnostic->count = 2;
                }
                return Bad(ErrorCode::MissingDependency, "dependency GUID", i);
            }
            auto& first = nodes.Data()[*dep].first;
            if (!edges.TryPushBack({i, first})) {
                return Bad(ErrorCode::OutOfCapacity, "dependency edges");
            }
            first = uint32_t(edges.Size() - 1);
        }
    }
    if (!scene || !script) {
        return Bad(ErrorCode::MissingDependency, "typed entry points");
    }
    while (!ready.IsEmpty()) {
        auto* heap = ready.Data();
        const auto index = heap[0];
        const auto last = heap[ready.Size() - 1];
        ready.PopBack();
        if (!ready.IsEmpty()) {
            size_t pos = 0;
            while (2 * pos + 1 < ready.Size()) {
                size_t child = 2 * pos + 1;
                if (child + 1 < ready.Size() && less(heap[child + 1], heap[child])) {
                    ++child;
                }
                if (!less(heap[child], last)) {
                    break;
                }
                heap[pos] = heap[child];
                pos = child;
            }
            heap[pos] = last;
        }
        if (!m_order.TryPushBack(index)) {
            return Bad(ErrorCode::OutOfCapacity, "dependency order");
        }
        for (auto e = nodes.Data()[index].first; e != UINT32_MAX; e = edges.Data()[e].next) {
            const auto child = edges.Data()[e].dependent;
            if (!--nodes.Data()[child].pending && !enqueue(child)) {
                return Bad(ErrorCode::OutOfCapacity, "ready entries");
            }
        }
    }
    if (m_order.Size() != count) {
        // Deterministically extract a GUID reference chain from the remaining cycle subgraph.
        uint32_t start = UINT32_MAX;
        for (uint32_t i = 0; i < count; ++i) {
            if (nodes.Data()[i].pending > 0 && (start == UINT32_MAX || less(i, start))) {
                start = i;
            }
        }
        uint32_t cyclePos = start == UINT32_MAX ? 0u : start;
        if (diagnostic && start != UINT32_MAX) {
            Array<uint32_t> walk(allocator);
            Array<uint32_t> step(allocator);
            bool ok = walk.Reserve(count) && step.Reserve(count);
            for (uint32_t i = 0; ok && i < count; ++i) {
                ok = step.TryPushBack(0u);
            }
            if (ok) {
                uint32_t cur = start;
                while (cur != UINT32_MAX && !step.Data()[cur]) {
                    if (!walk.TryPushBack(cur)) {
                        break;
                    }
                    step.Data()[cur] = uint32_t(walk.Size());
                    uint32_t nextNode = UINT32_MAX;
                    const auto& ce = entries[cur];
                    for (uint32_t j = 0; j < ce.dependencyCount; ++j) {
                        const auto* dep = m_byGuid.Find(ce.dependencies[j]);
                        if (dep && nodes.Data()[*dep].pending > 0 &&
                            (nextNode == UINT32_MAX || less(*dep, nextNode))) {
                            nextNode = *dep;
                        }
                    }
                    cur = nextNode;
                }
                if (cur != UINT32_MAX && step.Data()[cur] > 0) {
                    const uint32_t begin = step.Data()[cur] - 1u;
                    cyclePos = walk.Data()[begin];
                    diagnostic->ownerGuid = entries[cyclePos].key.guid;
                    uint32_t out = 0;
                    for (uint32_t k = begin; k < walk.Size(); ++k) {
                        if (out < DependencyDiagnostic::kMaxChain) {
                            diagnostic->chain[out++] = entries[walk.Data()[k]].key.guid;
                        } else {
                            diagnostic->truncated = true;
                        }
                    }
                    if (out < DependencyDiagnostic::kMaxChain) {
                        diagnostic->chain[out++] = entries[cur].key.guid;
                    } else {
                        diagnostic->truncated = true;
                    }
                    diagnostic->count = out;
                }
            } else {
                diagnostic->ownerGuid = entries[start].key.guid;
                diagnostic->chain[0] = entries[start].key.guid;
                diagnostic->count = 1;
                diagnostic->truncated = true;
            }
        }
        return Bad(ErrorCode::CyclicDependency, "dependency cycle", cyclePos);
    }
    // Reverse topology marks reachable dependencies, including shared roots.
    // The complete graph is validated even when some entries are optional.
    auto* order = m_order.Data();
    for (uint32_t n = count; n > 0; --n) {
        const auto index = order[n - 1];
        const auto& entry = entries[index];
        if (nodes.Data()[index].required) {
            for (uint32_t j = 0; j < entry.dependencyCount; ++j) {
                nodes.Data()[*m_byGuid.Find(entry.dependencies[j])].required = true;
            }
        }
    }
    for (uint32_t n = 0; n < count; ++n) {
        if (nodes.Data()[order[n]].required) {
            order[m_required++] = order[n];
        }
    }
    return {};
}
Result<String> Mount::SaveKey(AllocatorContext allocator, StringView key) const {
    if (!Identifier(key)) {
        return Bad(ErrorCode::InvalidArgument, "save key");
    }
    String result(allocator);
    if (!result.TryAssign(m_manifest.GameId()) || !result.TryAppend("/") || !result.TryAppend(key)) {
        return Bad(ErrorCode::OutOfMemory, "save key");
    }
    return result;
}
const ReadLease* Mount::Binding(AssetGUID guid) const {
    const auto* entry = m_manifest.Find(guid);
    if (!entry) {
        return nullptr;
    }
    const auto* lease = m_bindings.TryGet(size_t(entry - m_manifest.Entries().Data()));
    return lease && *lease ? lease : nullptr;
}
Result<void> BundleRuntime::Prepare(StringView json, bool layoutAvailable) {
    if (!m_session || m_candidate) {
        return Bad(ErrorCode::InvalidState, "bundle already prepared or invalid session");
    }
    auto manifest = Manifest::Parse(m_allocator, json, layoutAvailable);
    if (!manifest) {
        return manifest.GetError();
    }
    static std::atomic<uint64_t> epoch{0};
    const uint64_t next = epoch.fetch_add(1) + 1;
    if (!next || next > kMaxWorldGeneration) {
        return Bad(ErrorCode::OutOfCapacity, "world generation");
    }
    Domain domain{m_session, next, PackWorld(1, next)};
    auto mount = MakeUnique<Mount>(m_allocator, m_allocator, domain, std::move(manifest.Value()));
    if (!mount || !mount->Assets().IsValid()) {
        return Bad(ErrorCode::OutOfMemory, "candidate");
    }
    const auto count = mount->Registry().Entries().Size();
    if (!mount->m_bindings.Reserve(count)) {
        return Bad(ErrorCode::OutOfMemory, "binding table");
    }
    for (size_t i = 0; i < count; ++i) {
        if (!mount->m_bindings.TryEmplaceBack()) {
            return Bad(ErrorCode::OutOfCapacity, "binding table");
        }
    }
    auto init = mount->World().Initialize();
    if (!init) {
        return init;
    }
    m_candidate = std::move(mount);
    return {};
}
Result<void> BundleRuntime::Bind(Binder binder) {
    if (!m_candidate || m_bound || m_binding || !binder.bind) {
        return Bad(ErrorCode::InvalidState, "bind phase");
    }
    m_binding = true;
    auto& mount = *m_candidate;
    const auto& manifest = mount.Registry();
    const auto order = manifest.Closure();
    for (size_t n = 0; n < order.Size(); ++n) {
        const auto index = order[n];
        const auto& entry = manifest.Entries()[index];
        auto lease = binder.bind(binder.context, mount, entry);
        if (!lease || lease.Value().Ticket().key != entry.key || !mount.Assets().IsCurrent(lease.Value().Ticket())) {
            m_binding = false;
            Rollback();
            return lease ? Bad(ErrorCode::IncompatibleContent, "unbound dependency", uint32_t(n)) : lease.GetError();
        }
        if (entry.width) {
            const auto bytes = lease.Value().Bytes();
            if (bytes.Size() < 8 || bytes[4] + 256u * bytes[5] != entry.width ||
                bytes[6] + 256u * bytes[7] != entry.height) {
                m_binding = false;
                Rollback();
                return Bad(ErrorCode::IncompatibleContent, "texture dimensions", uint32_t(n));
            }
        }
        mount.m_bindings.Data()[index] = std::move(lease.Value());
    }
    auto result = binder.finalize ? binder.finalize(binder.context, mount) : Result<void>{};
    m_binding = false;
    if (!result) {
        Rollback();
        return result;
    }
    m_bound = true;
    return {};
}
Result<void> BundleRuntime::AtomicCommit() {
    if (!m_bound || !m_candidate || m_binding || !m_candidate->World().CanReplace() ||
        (m_active && !m_active->World().CanReplace())) {
        return Bad(ErrorCode::InvalidState, "unsafe switch");
    }
    auto order = m_candidate->Registry().Closure();
    for (size_t i = 0; i < order.Size(); ++i) {
        if (!m_candidate->Assets().IsCurrent(m_candidate->m_bindings.Data()[order[i]].Ticket())) {
            Rollback();
            return Bad(ErrorCode::StaleLease, "candidate changed");
        }
    }
    // One publication point, no fallible work after the pointer exchange.
    auto retired = std::move(m_active);
    m_active = std::move(m_candidate);
    m_bound = false;
    return {};
}
void BundleRuntime::Rollback() {
    if (!m_binding) {
        m_candidate.Reset();
        m_bound = false;
    }
}
Result<void> BundleRuntime::Complete(LoadTicket t, Span<const uint8_t> bytes) {
    if (!m_active || m_active->Assets().Identity() != t.domain) {
        return Bad(ErrorCode::StaleLease, "retired mount");
    }
    return m_active->Assets().Complete(t, bytes);
}
} // namespace nova::asset
