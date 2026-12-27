#include "catalog.hpp"

namespace nova::resources::detail {
namespace {

// v1 catalog limits from the texture importer and the per-source edge budget.
constexpr uint32_t kMaxDimension = 4096;
constexpr uint32_t kMaxReferences = 4096;

bool Less(const Alias& left, const Alias& right) noexcept {
    return Compare(left.name, right.name) < 0;
}

bool Less(uint64_t left, uint64_t right) noexcept {
    return left < right;
}

// Sort the lookup tables only. The node and component arrays must retain their
// serialized order for the graph's path indices and the contiguous NBL1 ranges.
template <class T> void SiftDown(Array<T>& rows, size_t pos, size_t end) noexcept {
    const T value = rows[pos];
    while (pos < end / 2) {
        size_t next = pos * 2 + 1;
        if (next + 1 < end && Less(rows[next], rows[next + 1])) {
            ++next;
        }
        if (!Less(value, rows[next])) {
            break;
        }
        rows[pos] = rows[next];
        pos = next;
    }
    rows[pos] = value;
}

template <class T> void Sort(Array<T>& rows) noexcept {
    for (size_t i = rows.Size() / 2; i; --i) {
        SiftDown(rows, i - 1, rows.Size());
    }
    for (size_t end = rows.Size(); end > 1; --end) {
        const T maxValue = rows[0];
        rows[0] = rows[end - 1];
        rows[end - 1] = maxValue;
        SiftDown(rows, 0, end - 1);
    }
}

// Every appended row consumes bytes from a catalog bounded by kMaxManifest.
// Store indices across growing arrays, never pointers into reallocatable storage.
template <class T> uint32_t Count(const Array<T>& rows) noexcept {
    return static_cast<uint32_t>(rows.Size());
}

struct AssetParser {
    Cursor& input;
    Directory& output;
    const ServiceConfig& config;
    Array<uint64_t> nodeIds;
    uint64_t guid = 0;
    uint32_t referenceCount = 0;
    Result error{};

    bool Reject(Fault fault = Fault::Catalog, Status status = Status::Invalid) noexcept {
        error = Fail(status, fault, File::Catalog, guid, input.pos);
        return false;
    }

    bool NoMemory() noexcept {
        return Reject(Fault::Memory, Status::Capacity);
    }

    bool ReadAliases() noexcept;
    bool ReadKey(bool hasAliases) noexcept;
    bool ReadSlices(Entry& entry) noexcept;
    bool ReadNodes(Entry& entry) noexcept;
    bool ReadComponent(bool intrinsic) noexcept;
    bool ReadField(bool intrinsic, uint64_t previous) noexcept;
    bool ReadAsset(Entry& entry) noexcept;
    Result Parse() noexcept;
};

bool AssetParser::ReadAliases() noexcept {
    if (!input.Field("aliases") || !input.Take('[')) {
        return Reject(Fault::Key);
    }
    if (input.Take(']')) {
        return true;
    }
    Text previous{};
    do {
        Text key{};
        if (!input.String(key) || !IsKey(key) || (previous.size && Compare(previous, key) >= 0)) {
            return Reject(Fault::Key);
        }
        if (!Append(output.names, Alias{key, Count(output.entries)})) {
            return NoMemory();
        }
        previous = key;
    } while (input.Take(','));
    return input.Take(']') || Reject(Fault::Key);
}

bool AssetParser::ReadKey(bool hasAliases) noexcept {
    if (!input.Field("key")) {
        return Reject(Fault::Key);
    }
    if (input.Match("null")) {
        return !hasAliases || Reject(Fault::Key);
    }
    Text name{};
    if (!input.String(name) || !IsKey(name)) {
        return Reject(Fault::Key);
    }
    return Append(output.names, Alias{name, Count(output.entries)}) || NoMemory();
}

bool AssetParser::ReadSlices(Entry& entry) noexcept {
    if (!input.Field("slices") || !input.Take('[')) {
        return Reject();
    }
    entry.slices.first = Count(output.slices);
    if (input.Take(']')) {
        return true;
    }
    uint64_t previous = 0;
    do {
        Slice slice{};
        if (!input.Take('{') || !input.Field("localId") || !input.Id(slice.localId) ||
            (entry.slices.count && slice.localId <= previous)) {
            return Reject(Fault::LocalId);
        }
        if (!input.Take(',')) {
            return Reject();
        }
        if (input.Field("name")) {
            Text ignored{};
            if (!input.String(ignored) || !input.Take(',')) {
                return Reject();
            }
        }
        if (!input.Field("rect") || !input.Take('[') || !input.Number32(slice.x) || !input.Take(',') ||
            !input.Number32(slice.y) || !input.Take(',') || !input.Number32(slice.width) || !input.Take(',') ||
            !input.Number32(slice.height) || !input.Take(']') || !input.Take('}') || !slice.width || !slice.height ||
            slice.y >= entry.height || slice.height > entry.height - slice.y) {
            return Reject();
        }
        // The asset width follows the slice table in canonical JSON.
        if (!Append(output.slices, slice)) {
            return NoMemory();
        }
        ++entry.slices.count;
        previous = slice.localId;
    } while (input.Take(','));
    return input.Take(']') || Reject();
}

bool AssetParser::ReadField(bool intrinsic, uint64_t previous) noexcept {
    FieldSpec field{};
    if (!input.Take('{')) {
        return Reject();
    }
    const bool hasBits = input.Field("bits");
    if (hasBits && (!input.Number32(field.bits) || !input.Take(','))) {
        return Reject(Fault::Type);
    }
    Text kind{};
    if (!input.Field("stableFieldId")) {
        return Reject();
    }
    if (!input.Id(field.id) || field.id <= previous || !input.Take(',') || !input.Field("type") ||
        !input.String(kind)) {
        return Reject(Fault::Type);
    }
    if (!input.Take('}')) {
        return Reject();
    }
    if (Equal(kind, "Texture")) {
        field.kind = Kind::Texture;
    } else if (Equal(kind, "Prefab")) {
        field.kind = Kind::Prefab;
    } else if (Equal(kind, "float32")) {
        field.kind = Kind::Float32;
    } else if (Equal(kind, "uint32")) {
        field.kind = Kind::UInt32;
    } else {
        return Reject(Fault::Type);
    }
    if (intrinsic) {
        if (!((field.id == 1 && field.kind == Kind::Texture) || (field.id == 2 && field.kind == Kind::Prefab))) {
            return Reject(Fault::Type);
        }
    } else if (field.kind == Kind::Prefab ||
               (field.kind == Kind::Float32 && (field.bits & 0x7f800000u) == 0x7f800000u)) {
        return Reject(Fault::Type);
    }
    const bool reference = field.kind == Kind::Texture || field.kind == Kind::Prefab;
    if (reference == hasBits) {
        return Reject();
    }
    if (reference && ++referenceCount > kMaxReferences) {
        return Reject(Fault::Graph);
    }
    // ParseGraph fills the reference at the exact field index. A scalar's
    // placeholder stays empty so missing and explicit local ID zero stay distinct.
    if (!Append(output.fields, field) || !Append(output.references, Key{})) {
        return NoMemory();
    }
    return true;
}

bool AssetParser::ReadComponent(bool intrinsic) noexcept {
    Component component{};
    component.fields.first = Count(output.fields);
    if (!input.Take('{') || !input.Field("fields") || !input.Take('[')) {
        return Reject();
    }
    if (!input.Take(']')) {
        uint64_t previous = 0;
        do {
            if (!ReadField(intrinsic, previous)) {
                return false;
            }
            previous = output.fields[output.fields.Size() - 1].id;
            ++component.fields.count;
        } while (input.Take(','));
        if (!input.Take(']')) {
            return Reject();
        }
    }
    if (!input.Take(',') || !input.Field("typeGuid") || !input.Guid(component.type) ||
        (component.type == kPrefabType) != intrinsic || component.type == kTextureType) {
        return Reject(Fault::Type);
    }
    if (!input.Take('}')) {
        return Reject();
    }
    if (!intrinsic) {
        if (!config.supports) {
            return Reject(Fault::Type, Status::Incompatible);
        }
        // Required fields and defaults belong to the selected project schema.
        // Even an empty component needs an explicit provider.
        const FieldSpec* data = component.fields.count ? output.fields.Data() + component.fields.first : nullptr;
        if (!config.supports(config.context, component.type, data, component.fields.count)) {
            return Reject(Fault::Type);
        }
    }
    return Append(output.components, component) || NoMemory();
}

bool AssetParser::ReadNodes(Entry& entry) noexcept {
    if (!input.Field("nodes") || !input.Take('[')) {
        return Reject();
    }
    entry.nodes.first = Count(output.nodes);
    if (input.Take(']')) {
        return true;
    }
    nodeIds.Clear();
    do {
        Node node{};
        node.components.first = Count(output.components);
        if (!input.Take('{') || !input.Field("components") || !input.Take('[')) {
            return Reject();
        }
        // The intrinsic Prefab row is mandatory, including on a marker with no fields.
        do {
            if (!ReadComponent(node.components.count == 0)) {
                return false;
            }
            ++node.components.count;
        } while (input.Take(','));
        if (!input.Take(']') || !input.Take(',') || !input.Field("localId")) {
            return Reject();
        }
        if (!input.Id(node.localId)) {
            return Reject(Fault::LocalId);
        }
        if (!input.Take('}')) {
            return Reject();
        }
        if (!Append(nodeIds, node.localId) || !Append(output.nodes, node)) {
            return NoMemory();
        }
        ++entry.nodes.count;
    } while (input.Take(','));
    if (!input.Take(']')) {
        return Reject();
    }
    Sort(nodeIds);
    for (size_t i = 1; i < nodeIds.Size(); ++i) {
        if (nodeIds[i - 1] == nodeIds[i]) {
            return Reject(Fault::LocalId);
        }
    }
    return true;
}

bool AssetParser::ReadAsset(Entry& entry) noexcept {
    const size_t firstName = output.names.Size();
    if (!ReadAliases()) {
        return false;
    }
    if (!input.Take(',')) {
        return Reject();
    }
    const bool texture = input.Field("height");
    if (texture &&
        (!input.Number32(entry.height) || !entry.height || entry.height > kMaxDimension || !input.Take(','))) {
        return Reject();
    }
    if (!ReadKey(output.names.Size() != firstName)) {
        return false;
    }
    if (!input.Take(',')) {
        return Reject();
    }
    const uint32_t firstComponent = Count(output.components);
    const uint32_t firstField = Count(output.fields);
    if (!texture) {
        if (!ReadNodes(entry)) {
            return false;
        }
        if (!input.Take(',')) {
            return Reject();
        }
    }
    Text group{};
    if (!input.Field("offset")) {
        return Reject();
    }
    if (!input.Number(entry.offset) || entry.offset < kPackHeader || entry.offset % 8 ||
        entry.offset > kPackHeader + uint64_t{kMaxAssets - 1} * kMaxBlock || !input.Take(',') || !input.Field("pack") ||
        !input.String(group)) {
        return Reject(Fault::Pack);
    }
    if (Equal(group, "startup")) {
        entry.pack = File::Startup;
    } else if (Equal(group, "onDemand")) {
        entry.pack = File::OnDemand;
    } else {
        return Reject(Fault::Pack);
    }
    if (!input.Take(',') || !input.Field("sha256") || !input.Hash(entry.hash) || !input.Take(',')) {
        return Reject();
    }
    if (!input.Field("size") || !input.Number32(entry.bytes) || entry.bytes > kMaxBlock || !input.Take(',')) {
        return Reject(Fault::Block);
    }
    if (texture) {
        if (!ReadSlices(entry)) {
            return false;
        }
        if (!input.Take(',')) {
            return Reject();
        }
    }
    Text type{};
    uint64_t typeGuid = 0;
    if (!input.Field("type") || !input.String(type) || !Equal(type, texture ? "Texture" : "Prefab") ||
        !input.Take(',') || !input.Field("typeGuid") || !input.Guid(typeGuid) ||
        typeGuid != (texture ? kTextureType : kPrefabType)) {
        return Reject(Fault::Type);
    }
    entry.type = texture ? Kind::Texture : Kind::Prefab;
    uint32_t version = 0;
    if (!input.Take(',') || !input.Field("version") || !input.Number32(version) || version != 1) {
        return Reject(Fault::Version, Status::Incompatible);
    }
    // A v1 block starts with a 24-byte header and a 16-byte type-specific
    // header. Widen before multiplication on wasm32, including pixel counts.
    uint64_t size = 40;
    if (texture) {
        if (!input.Take(',') || !input.Field("width") || !input.Number32(entry.width) || !entry.width ||
            entry.width > kMaxDimension) {
            return Reject();
        }
        for (uint32_t i = 0; i < entry.slices.count; ++i) {
            const Slice& slice = output.slices[entry.slices.first + i];
            if (slice.x >= entry.width || slice.width > entry.width - slice.x) {
                return Reject();
            }
        }
        size += 24ull * entry.slices.count + 4ull * entry.width * entry.height;
        size = (size + 7) & ~7ull;
    } else {
        size += 16ull * entry.nodes.count + 16ull * (Count(output.components) - firstComponent) +
                32ull * (Count(output.fields) - firstField);
    }
    if (!input.Take('}')) {
        return Reject();
    }
    return size == entry.bytes || Reject(Fault::Block);
}

Result AssetParser::Parse() noexcept {
    if (!input.Take('{')) {
        return Fail(Status::Invalid, Fault::Catalog, File::Catalog, 0, input.pos);
    }
    uint32_t startup = 0;
    if (!input.Take('}')) {
        do {
            Entry entry{};
            if (output.entries.Size() >= kMaxAssets || !input.Guid(entry.guid) || entry.guid <= guid ||
                !input.Take(':') || !input.Take('{')) {
                return Fail(Status::Invalid, Fault::Catalog, File::Catalog, entry.guid, input.pos);
            }
            guid = entry.guid;
            referenceCount = 0;
            if (!ReadAsset(entry)) {
                return error;
            }
            if (!Append(output.entries, entry)) {
                return Fail(Status::Capacity, Fault::Memory, File::Catalog, guid, input.pos);
            }
            if (entry.pack == File::Startup) {
                ++startup;
            }
        } while (input.Take(','));
        if (!input.Take('}')) {
            return Fail(Status::Invalid, Fault::Catalog, File::Catalog, guid, input.pos);
        }
    }
    Sort(output.names);
    for (size_t i = 1; i < output.names.Size(); ++i) {
        const Alias& name = output.names[i];
        if (Compare(output.names[i - 1].name, name.name) == 0) {
            const uint32_t offset = static_cast<uint32_t>(name.name.data - input.data);
            return Fail(Status::Invalid, Fault::Key, File::Catalog, output.entries[name.entry].guid, offset);
        }
    }
    output.info.entries = Count(output.entries);
    output.info.startup = startup;
    output.info.onDemand = output.info.entries - startup;
    return {};
}

} // namespace

Result ParseAssets(Cursor& input, Directory& output, const ServiceConfig& config) noexcept {
    AssetParser parser{input, output, config, Array<uint64_t>(output.allocator)};
    return parser.Parse();
}

} // namespace nova::resources::detail
