#include "catalog.hpp"

namespace nova::resources::detail {
namespace {

struct PackRecord {
    Digest hash{};
    uint64_t bytes = 0;
    uint32_t hashStart = 0;
    uint32_t hashEnd = 0;
};

struct PackTable {
    PackRecord startup{};
    PackRecord onDemand{};
    bool hasOnDemand = false;
};

const char* TargetName(Target target) noexcept {
    switch (target) {
    case Target::Windows:
        return "windows";
    case Target::Web:
        return "web";
    case Target::Android:
        return "android";
    case Target::Ios:
        return "ios";
    case Target::None:
    default:
        return nullptr;
    }
}

Result ReadManifest(const Directory& directory, File file, const Digest& pin, Buffer& buffer, IoStats& stats) noexcept {
    uint64_t bytes = 0;
    Result result = Size(directory.source, file, bytes);
    if (result.status != Status::Ok) {
        return result;
    }
    if (bytes == 0) {
        return Fail(Status::Invalid, Fault::Truncated, file, 0, 0, 1);
    }
    if (bytes > kMaxManifest) {
        return Fail(Status::Capacity, Fault::Catalog, file, 0, 0, bytes - kMaxManifest);
    }

    const auto count = static_cast<uint32_t>(bytes);
    if (!buffer.Allocate(directory.allocator, count)) {
        return Fail(Status::Capacity, Fault::Memory, file, 0, 0, count);
    }
    result = Fetch(directory.source, file, 0, 0, buffer.data, count, stats);
    if (result.status != Status::Ok) {
        return result;
    }
    if (Hash(buffer.data, count) != pin) {
        return Fail(Status::Invalid, Fault::Digest, file);
    }
    return {};
}

bool ReadReference(Cursor& cursor, const char* file, Digest& hash) noexcept {
    return cursor.Take('{') && cursor.Field("file") && cursor.Match(file) && cursor.Take(',') &&
           cursor.Field("sha256") && cursor.Hash(hash) && cursor.Take('}');
}

bool ReadPack(Cursor& cursor, const char* file, PackRecord& record) noexcept {
    if (!cursor.Take('{') || !cursor.Field("file") || !cursor.Match(file)) {
        return false;
    }
    // NPK1 binds the canonical catalog except for this member, including its leading comma.
    record.hashStart = cursor.pos;
    if (!cursor.Take(',') || !cursor.Field("sha256") || !cursor.Hash(record.hash)) {
        return false;
    }
    record.hashEnd = cursor.pos;
    return cursor.Take(',') && cursor.Field("size") && cursor.Number(record.bytes) && cursor.Take('}');
}

bool ReadPacks(Cursor& cursor, PackTable& packs) noexcept {
    if (!cursor.Take('{')) {
        return false;
    }
    packs.hasOnDemand = cursor.Field("onDemand");
    if (packs.hasOnDemand && (!ReadPack(cursor, "\"onDemand.pack\"", packs.onDemand) || !cursor.Take(','))) {
        return false;
    }
    return cursor.Field("startup") && ReadPack(cursor, "\"startup.pack\"", packs.startup) && cursor.Take('}');
}

Result ParseIdentity(Cursor& cursor, const MountInput& input, MountInfo& info) noexcept {
    constexpr File kFile = File::Delivery;
    if (!cursor.Take('{') || !cursor.Field("abi")) {
        return Fail(Status::Invalid, Fault::Json, kFile, 0, cursor.pos);
    }
    const uint32_t abiOffset = cursor.pos;
    if (!cursor.Number32(info.abi) || info.abi == 0) {
        return Fail(Status::Invalid, Fault::Json, kFile, 0, abiOffset);
    }
    if (info.abi != input.abi) {
        return Fail(Status::Incompatible, Fault::Version, kFile, 0, abiOffset);
    }
    if (!cursor.Take(',') || !cursor.Field("buildId") || !cursor.Hash(info.buildId)) {
        return Fail(Status::Invalid, Fault::Json, kFile, 0, cursor.pos);
    }
    if (info.buildId == Digest{}) {
        return Fail(Status::Invalid, Fault::Digest, kFile, 0, cursor.pos);
    }
    Digest catalog{};
    if (!cursor.Take(',') || !cursor.Field("catalog") || !ReadReference(cursor, "\"catalog.json\"", catalog) ||
        !cursor.Take(',') || !cursor.Field("compatibility")) {
        return Fail(Status::Invalid, Fault::Json, kFile, 0, cursor.pos);
    }
    const uint32_t compatibilityOffset = cursor.pos;
    if (!cursor.Hash(info.compatibility)) {
        return Fail(Status::Invalid, Fault::Json, kFile, 0, cursor.pos);
    }
    if (info.compatibility != input.compatibility) {
        return Fail(Status::Incompatible, Fault::Version, kFile, 0, compatibilityOffset);
    }
    if (info.compatibility == Digest{}) {
        return Fail(Status::Invalid, Fault::Digest, kFile, 0, compatibilityOffset);
    }
    if (!cursor.Take(',') || !cursor.Field("contentRevision") || !cursor.Hash(info.version.revision)) {
        return Fail(Status::Invalid, Fault::Json, kFile, 0, cursor.pos);
    }
    if (catalog != info.version.revision) {
        return Fail(Status::Invalid, Fault::Catalog, kFile, 0, cursor.pos);
    }
    if (catalog == Digest{}) {
        return Fail(Status::Invalid, Fault::Digest, kFile, 0, cursor.pos);
    }
    return {};
}

Result ParseDelivery(Cursor& cursor, const MountInput& input, MountInfo& info, PackTable& packs) noexcept {
    constexpr File kFile = File::Delivery;
    const Result identity = ParseIdentity(cursor, input, info);
    if (identity.status != Status::Ok) {
        return identity;
    }
    if (!cursor.Take(',') || !cursor.Field("linked") || !cursor.Match("false") || !cursor.Take(',') ||
        !cursor.Field("packs") || !ReadPacks(cursor, packs) || !cursor.Take(',') || !cursor.Field("profile")) {
        return Fail(Status::Invalid, Fault::Json, kFile, 0, cursor.pos);
    }
    const uint32_t profileOffset = cursor.pos;
    Text profile{};
    if (!cursor.String(profile)) {
        return Fail(Status::Invalid, Fault::Json, kFile, 0, cursor.pos);
    }
    if (!Equal(profile, input.profile == Profile::Development ? "development" : "shipping")) {
        return Fail(Status::Incompatible, Fault::Version, kFile, 0, profileOffset);
    }
    if (!cursor.Take(',') || !cursor.Field("schema") || !cursor.Match("\"nova.library.delivery.v1\"")) {
        return Fail(Status::Invalid, Fault::Json, kFile, 0, cursor.pos);
    }
#if !defined(NOVA_RESOURCES_SHIPPING_STRIP) || !NOVA_RESOURCES_SHIPPING_STRIP
    if (input.profile == Profile::Development) {
        if (!cursor.Take(',') || !cursor.Field("sourceMap") ||
            !ReadReference(cursor, "\"sources.json\"", info.sourceMap)) {
            return Fail(Status::Invalid, Fault::Json, kFile, 0, cursor.pos);
        }
        if (info.sourceMap == Digest{}) {
            return Fail(Status::Invalid, Fault::Digest, kFile, 0, cursor.pos);
        }
    }
#else
    if (input.profile == Profile::Development) {
        return Fail(Status::Incompatible, Fault::Version, kFile, 0, profileOffset);
    }
#endif
    if (!cursor.Take(',') || !cursor.Field("target")) {
        return Fail(Status::Invalid, Fault::Json, kFile, 0, cursor.pos);
    }
    const uint32_t targetOffset = cursor.pos;
    Text target{};
    if (!cursor.String(target) || !cursor.Take('}') || cursor.pos != cursor.size) {
        return Fail(Status::Invalid, Fault::Json, kFile, 0, cursor.pos);
    }
    const char* expectedTarget = TargetName(input.target);
    if (!expectedTarget) {
        return Fail(Status::Invalid, Fault::Argument, kFile, 0, targetOffset);
    }
    if (!Equal(target, expectedTarget)) {
        return Fail(Status::Incompatible, Fault::Version, kFile, 0, targetOffset);
    }
    info.delivery = input.delivery;
    info.profile = input.profile;
    info.target = input.target;
    return {};
}

Result CheckLayout(const Directory& directory, File file, Range order, const PackRecord& declared,
                   const PackRecord& pack) noexcept {
    if (pack.hash != declared.hash || pack.bytes != declared.bytes) {
        const uint32_t offset = pack.hash != declared.hash ? pack.hashStart : pack.hashEnd;
        return Fail(Status::Invalid, Fault::Catalog, File::Catalog, 0, offset);
    }
    if (pack.hash == Digest{}) {
        return Fail(Status::Invalid, Fault::Digest, File::Catalog, 0, pack.hashStart);
    }
    uint64_t next = kPackHeader;
    for (uint32_t i = 0; i < order.count; ++i) {
        const uint32_t index = directory.packed[order.first + i];
        if (index >= directory.entries.Size()) {
            return Fail(Status::Invalid, Fault::Graph, File::Catalog, 0, next);
        }
        const Entry& entry = directory.entries[index];
        if (entry.hash == Digest{}) {
            return Fail(Status::Invalid, Fault::Digest, File::Catalog, entry.guid, entry.offset);
        }
        if (entry.pack != file || entry.offset != next || !entry.bytes || entry.bytes > kMaxBlock ||
            next > pack.bytes || entry.bytes > pack.bytes - next) {
            return Fail(Status::Invalid, Fault::Pack, File::Catalog, entry.guid, entry.offset);
        }
        next += entry.bytes;
    }
    if (next != pack.bytes) {
        return Fail(Status::Invalid, Fault::Pack, File::Catalog, 0, next);
    }
    return {};
}

Digest CatalogBinding(const Buffer& catalog, const PackTable& packs) noexcept {
    HashStream stream;
    uint32_t start = 0;
    // Offsets were captured while parsing these same canonical bytes. Keep the original
    // catalog intact because the directory's names are borrowed from it.
    if (packs.hasOnDemand) {
        stream.Update(catalog.data, packs.onDemand.hashStart);
        start = packs.onDemand.hashEnd;
    }
    stream.Update(catalog.data + start, packs.startup.hashStart - start);
    stream.Update(catalog.data + packs.startup.hashEnd, catalog.size - packs.startup.hashEnd);
    return stream.Finish();
}

Result CheckPacks(Directory& directory, const PackTable& declared, const PackTable& packs) noexcept {
    const MountInfo& info = directory.info;
    if (packs.hasOnDemand != declared.hasOnDemand || packs.hasOnDemand != (info.onDemand != 0)) {
        const uint32_t offset = packs.hasOnDemand ? packs.onDemand.hashStart : packs.startup.hashStart;
        return Fail(Status::Invalid, Fault::Catalog, File::Catalog, 0, offset);
    }

    const Range startup = directory.startup.order;
    const Range onDemand = directory.onDemand.order;
    if (info.entries > kMaxAssets || info.entries != directory.entries.Size() ||
        info.entries != directory.packed.Size() || info.startup > info.entries ||
        info.onDemand != info.entries - info.startup || startup.first != 0 || startup.count != info.startup ||
        onDemand.count != info.onDemand || (onDemand.count && onDemand.first != info.startup)) {
        return Fail(Status::Invalid, Fault::Graph, File::Catalog);
    }
    Result result = CheckLayout(directory, File::Startup, startup, declared.startup, packs.startup);
    if (result.status != Status::Ok) {
        return result;
    }
    if (packs.hasOnDemand) {
        result = CheckLayout(directory, File::OnDemand, onDemand, declared.onDemand, packs.onDemand);
        if (result.status != Status::Ok) {
            return result;
        }
    }
    directory.startup.bytes = packs.startup.bytes;
    directory.startup.hash = packs.startup.hash;
    directory.onDemand.bytes = packs.onDemand.bytes;
    directory.onDemand.hash = packs.onDemand.hash;
    directory.binding = CatalogBinding(directory.catalog, packs);
    return {};
}

Result ParseCatalog(Directory& directory, const PackTable& declared, const ServiceConfig& config) noexcept {
    constexpr File kFile = File::Catalog;
    Cursor cursor{directory.catalog.data, directory.catalog.size};
    if (!cursor.Take('{') || !cursor.Field("assets")) {
        return Fail(Status::Invalid, Fault::Json, kFile, 0, cursor.pos);
    }
    Result result = ParseAssets(cursor, directory, config);
    if (result.status != Status::Ok) {
        return result;
    }
    Digest compatibility{};
    if (!cursor.Take(',') || !cursor.Field("compatibility") || !cursor.Hash(compatibility)) {
        return Fail(Status::Invalid, Fault::Json, kFile, 0, cursor.pos);
    }
    if (compatibility != directory.info.compatibility) {
        return Fail(Status::Invalid, Fault::Catalog, kFile, 0, cursor.pos);
    }
    if (!cursor.Take(',') || !cursor.Field("graph")) {
        return Fail(Status::Invalid, Fault::Json, kFile, 0, cursor.pos);
    }
    result = ParseGraph(cursor, directory);
    if (result.status != Status::Ok) {
        return result;
    }
    PackTable packs{};
    Text target{};
    uint32_t version = 0;
    if (!cursor.Take(',') || !cursor.Field("packs") || !ReadPacks(cursor, packs) || !cursor.Take(',') ||
        !cursor.Field("schema") || !cursor.Match("\"nova.library.catalog\"") || !cursor.Take(',') ||
        !cursor.Field("target") || !cursor.String(target) || !cursor.Take(',') || !cursor.Field("version") ||
        !cursor.Number32(version) || !cursor.Take('}') || cursor.pos != cursor.size) {
        return Fail(Status::Invalid, Fault::Json, kFile, 0, cursor.pos);
    }
    if (version != 1) {
        return Fail(Status::Incompatible, Fault::Version, kFile, 0, cursor.pos);
    }
    const char* expectedTarget = TargetName(directory.info.target);
    if (!expectedTarget) {
        return Fail(Status::Invalid, Fault::Argument, kFile, 0, cursor.pos);
    }
    if (!Equal(target, expectedTarget)) {
        return Fail(Status::Invalid, Fault::Catalog, kFile, 0, cursor.pos);
    }
    return CheckPacks(directory, declared, packs);
}

} // namespace

Result LoadDirectory(Directory& directory, const MountInput& input, const ServiceConfig& config,
                     IoStats& stats) noexcept {
    PackTable declared{};
    {
        Buffer delivery;
        Result result = ReadManifest(directory, File::Delivery, input.delivery, delivery, stats);
        if (result.status != Status::Ok) {
            return result;
        }
        Cursor cursor{delivery.data, delivery.size};
        result = ParseDelivery(cursor, input, directory.info, declared);
        if (result.status != Status::Ok) {
            return result;
        }
    }

    const Result result =
        ReadManifest(directory, File::Catalog, directory.info.version.revision, directory.catalog, stats);
    if (result.status != Status::Ok) {
        return result;
    }
    return ParseCatalog(directory, declared, config);
}

} // namespace nova::resources::detail
