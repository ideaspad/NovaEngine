#include "shader/shader_inspector.hpp"

#include <string.h>

#include "memory/capacity.hpp"

namespace nova::shader {

namespace {

inline constexpr size_t kBundleChecksumOffset = 56u;
inline constexpr size_t kMaxEntryPointBytes = 127u;
inline constexpr uint64_t kMetalStageBytes = 128u;
inline constexpr uint64_t kMetalLibraryBytes = 48u;
inline constexpr uint64_t kMetalRemapBytes = 20u;
inline constexpr uint32_t kMinMetalIosVersion = 0x000F0000u;
inline constexpr uint32_t kMinMetalMslVersion = 0x00020400u;
inline constexpr uint32_t kMaxMetalBindingsPerStage = 64u;

[[nodiscard]] uint16_t ReadLe16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8u));
}

[[nodiscard]] uint32_t ReadLe32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8u) |
           (static_cast<uint32_t>(p[2]) << 16u) | (static_cast<uint32_t>(p[3]) << 24u);
}

[[nodiscard]] uint64_t ReadLe64(const uint8_t* p) noexcept {
    const uint64_t lo = ReadLe32(p);
    const uint64_t hi = ReadLe32(p + 4u);
    return lo | (hi << 32u);
}

[[nodiscard]] bool CheckRange(size_t total, size_t offset, size_t count) noexcept {
    return offset <= total && count <= (total - offset);
}

[[nodiscard]] uint32_t SaturatingAddU32(uint32_t a, uint32_t b) noexcept {
    return (b > UINT32_MAX - a) ? UINT32_MAX : (a + b);
}

[[nodiscard]] bool IsValidStage(rhi::ShaderStage stage) noexcept {
    return stage == rhi::ShaderStage::Vertex || stage == rhi::ShaderStage::Fragment ||
           stage == rhi::ShaderStage::Compute;
}

[[nodiscard]] bool IsValidSurfaceKind(ShaderSurfaceKind kind) noexcept {
    return kind == ShaderSurfaceKind::Direct || kind == ShaderSurfaceKind::OffscreenFbo;
}

[[nodiscard]] bool IsNvshV1Backend(rhi::BackendType backend) noexcept {
    return backend == rhi::BackendType::Vulkan || backend == rhi::BackendType::WebGL2 ||
           backend == rhi::BackendType::D3D12;
}

[[nodiscard]] ShaderPayloadFormat ExpectedV1PayloadFormat(rhi::BackendType backend) noexcept {
    switch (backend) {
        case rhi::BackendType::Vulkan: return ShaderPayloadFormat::Spirv13;
        case rhi::BackendType::WebGL2: return ShaderPayloadFormat::GlslEs300;
        case rhi::BackendType::D3D12: return ShaderPayloadFormat::Dxil;
        default: return ShaderPayloadFormat::Unknown;
    }
}

[[nodiscard]] Digest32 ComputeBundleSha256(Span<const uint8_t> bytes) noexcept {
    Sha256Hasher hasher;
    hasher.Update(bytes.Data(), kBundleChecksumOffset);
    const uint8_t zeroChecksum[kSha256Size]{};
    hasher.Update(zeroChecksum, kSha256Size);
    const size_t tailOffset = kBundleChecksumOffset + kSha256Size;
    if (bytes.Size() > tailOffset) {
        hasher.Update(bytes.Data() + tailOffset, bytes.Size() - tailOffset);
    }
    return hasher.Finalize();
}

[[nodiscard]] bool ReadCheckedStringRef(const uint8_t* raw,
                                        size_t stringTableOffset,
                                        size_t stringTableSize,
                                        uint32_t relOffset,
                                        uint32_t length,
                                        StringView& outView) noexcept {
    outView = {};
    if (length == 0u || !CheckRange(stringTableSize, relOffset, length)) {
        return false;
    }
    const char* ptr = reinterpret_cast<const char*>(raw + stringTableOffset + relOffset);
    for (uint32_t i = 0u; i < length; ++i) {
        if (ptr[i] == '\0') {
            return false;
        }
    }
    outView = StringView(ptr, length);
    return true;
}

[[nodiscard]] ShaderPackageSummary MakeFailedSummary(ShaderPackageIntegrityStatus status,
                                                     uint16_t formatVersion = 0u,
                                                     rhi::BackendType backend = rhi::BackendType::Null,
                                                     uint32_t totalBytes = 0u,
                                                     uint32_t failedIndex = 0u) noexcept {
    ShaderPackageSummary failed{};
    failed.integrity = status;
    failed.formatVersion = formatVersion;
    failed.bundleBackend = backend;
    failed.totalBytes = totalBytes;
    failed.failedIndex = failedIndex;
    return failed;
}

void RecordEntryPoint(ShaderPackageSummary& summary,
                      StringView entryPoint,
                      rhi::ShaderStage stage,
                      ShaderPayloadFormat payloadFormat) noexcept {
    for (uint32_t i = 0u; i < summary.entryPointCount; ++i) {
        const ShaderEntryPointSummary& existing = summary.entryPoints[i];
        if (existing.stage == stage && existing.payloadFormat == payloadFormat &&
            existing.NameView() == entryPoint) {
            return;
        }
    }
    if (summary.entryPointCount >= kShaderInspectorMaxEntryPoints) {
        summary.entryPointOverflowCount = SaturatingAddU32(summary.entryPointOverflowCount, 1u);
        return;
    }
    ShaderEntryPointSummary& slot = summary.entryPoints[summary.entryPointCount++];
    const size_t copyLen = entryPoint.Size() < (kShaderInspectorMaxEntryPointNameBytes - 1u)
                                   ? entryPoint.Size()
                                   : (kShaderInspectorMaxEntryPointNameBytes - 1u);
    if (copyLen > 0u) {
        memcpy(slot.name, entryPoint.Data(), copyLen);
    }
    slot.name[copyLen] = '\0';
    slot.nameLength = static_cast<uint16_t>(copyLen);
    slot.stage = stage;
    slot.payloadFormat = payloadFormat;
}

[[nodiscard]] constexpr uint8_t ExpectedMtlbFunctionType(rhi::ShaderStage stage) noexcept {
    switch (stage) {
        case rhi::ShaderStage::Vertex: return 0u;
        case rhi::ShaderStage::Fragment: return 1u;
        case rhi::ShaderStage::Compute: return 2u;
        default: return 0xFFu;
    }
}

[[nodiscard]] bool ExtractMtlbFunctionMeta(const uint8_t* data,
                                           uint64_t recordStart,
                                           uint64_t stop,
                                           StringView& outName,
                                           bool& outHasName,
                                           uint8_t& outType,
                                           bool& outHasType) noexcept {
    outName = {};
    outHasName = false;
    outType = 0xFFu;
    outHasType = false;
    uint64_t cursor = recordStart + 4u;
    while (cursor < stop - 4u) {
        if (cursor + 6u > stop - 4u) {
            return false;
        }
        const uint8_t* tag = data + cursor;
        const uint16_t n = ReadLe16(tag + 4u);
        cursor += 6u + n;
        if (cursor > stop - 4u) {
            return false;
        }
        if (memcmp(tag, "NAME", 4u) == 0) {
            if (outHasName || n < 2u || tag[6u + n - 1u] != 0u) {
                return false;
            }
            const StringView candidate(reinterpret_cast<const char*>(tag + 6u), static_cast<size_t>(n - 1u));
            if (candidate.ContainsEmbeddedNul() || !candidate.CheckUtf8().IsValid()) {
                return false;
            }
            outName = candidate;
            outHasName = true;
        } else if (memcmp(tag, "TYPE", 4u) == 0) {
            if (outHasType || n != 1u || tag[6u] > 2u) {
                return false;
            }
            outType = tag[6u];
            outHasType = true;
        }
    }
    return true;
}

[[nodiscard]] bool ValidateMetalLibraryPayload(const uint8_t* data,
                                               uint32_t size,
                                               uint32_t minIos,
                                               uint32_t msl) noexcept {
    if (minIos < kMinMetalIosVersion || !(msl >> 16u) || (msl & 255u) != 0u || ((msl >> 8u) & 255u) > 99u ||
        size < 92u || memcmp(data, "MTLB", 4u) != 0 || ReadLe16(data + 4u) != 1u || data[10u] != 0u ||
        data[11u] != 0x82u || ReadLe16(data + 12u) != (minIos >> 16u) ||
        data[14u] != ((minIos >> 8u) & 255u) || data[15u] != (minIos & 255u) || ReadLe64(data + 16u) != size) {
        return false;
    }
    const uint64_t start = ReadLe64(data + 24u);
    const uint64_t length = ReadLe64(data + 32u);
    const uint64_t modules = ReadLe64(data + 72u);
    const uint64_t moduleBytes = ReadLe64(data + 80u);
    if (start < 88u || start > size - 4u || length > size - start - 4u || modules < start + 4u + length ||
        modules > size || moduleBytes == 0u || moduleBytes > size - modules) {
        return false;
    }
    const uint32_t count = ReadLe32(data + start);
    uint64_t cursor = start + 4u;
    const uint64_t end = cursor + length;
    for (uint32_t i = 0u; i < count; ++i) {
        if (cursor + 4u > end) {
            return false;
        }
        const uint64_t recordStart = cursor;
        const uint32_t bytes = ReadLe32(data + cursor);
        const uint64_t stop = cursor + bytes;
        if (bytes < 8u || stop > end || memcmp(data + stop - 4u, "ENDT", 4u) != 0) {
            return false;
        }
        cursor += 4u;
        bool foundVers = false;
        bool foundName = false;
        bool foundType = false;
        StringView currentName{};
        while (cursor < stop - 4u) {
            if (cursor + 6u > stop - 4u) {
                return false;
            }
            const uint8_t* tag = data + cursor;
            const uint16_t n = ReadLe16(tag + 4u);
            cursor += 6u + n;
            if (cursor > stop - 4u) {
                return false;
            }
            if (memcmp(tag, "VERS", 4u) == 0) {
                if (foundVers || n != 8u || ReadLe16(tag + 6u) == 0u || ReadLe16(tag + 10u) != (msl >> 16u) ||
                    ReadLe16(tag + 12u) != ((msl >> 8u) & 255u)) {
                    return false;
                }
                foundVers = true;
            } else if (memcmp(tag, "NAME", 4u) == 0) {
                if (foundName || n < 2u || tag[6u + n - 1u] != 0u) {
                    return false;
                }
                const StringView candidate(reinterpret_cast<const char*>(tag + 6u), static_cast<size_t>(n - 1u));
                if (candidate.ContainsEmbeddedNul() || !candidate.CheckUtf8().IsValid()) {
                    return false;
                }
                currentName = candidate;
                foundName = true;
            } else if (memcmp(tag, "TYPE", 4u) == 0) {
                if (foundType || n != 1u || tag[6u] > 2u) {
                    return false;
                }
                foundType = true;
            }
        }
        if (!foundVers || !foundName || !foundType) {
            return false;
        }
        uint64_t scan = start + 4u;
        while (scan < recordStart) {
            const uint32_t prevBytes = ReadLe32(data + scan);
            const uint64_t prevStop = scan + prevBytes;
            StringView prevName{};
            bool prevHasName = false;
            uint8_t prevType = 0xFFu;
            bool prevHasType = false;
            if (!ExtractMtlbFunctionMeta(data, scan, prevStop, prevName, prevHasName, prevType, prevHasType)) {
                return false;
            }
            if (prevHasName && prevName == currentName) {
                return false;
            }
            scan = prevStop;
        }
        cursor = stop;
    }
    return count != 0u && cursor == end;
}

[[nodiscard]] bool VerifyMetalLibraryEntry(const uint8_t* data,
                                           uint32_t size,
                                           StringView entryPoint,
                                           rhi::ShaderStage stage) noexcept {
    const uint8_t expectedType = ExpectedMtlbFunctionType(stage);
    if (expectedType == 0xFFu || size < 92u) {
        return false;
    }
    const uint64_t start = ReadLe64(data + 24u);
    const uint64_t length = ReadLe64(data + 32u);
    const uint32_t count = ReadLe32(data + start);
    uint64_t cursor = start + 4u;
    const uint64_t end = cursor + length;
    for (uint32_t i = 0u; i < count; ++i) {
        const uint32_t bytes = ReadLe32(data + cursor);
        const uint64_t stop = cursor + bytes;
        if (stop > end) {
            return false;
        }
        StringView funcName{};
        bool hasName = false;
        uint8_t funcType = 0xFFu;
        bool hasType = false;
        if (!ExtractMtlbFunctionMeta(data, cursor, stop, funcName, hasName, funcType, hasType)) {
            return false;
        }
        if (hasName && funcName == entryPoint) {
            return hasType && funcType == expectedType;
        }
        cursor = stop;
    }
    return false;
}

[[nodiscard]] bool IsZeroMetalPadding(const uint8_t* raw,
                                      uint64_t start,
                                      uint64_t end,
                                      size_t totalSize) noexcept {
    if (end != ((start + 7u) & ~uint64_t{7u}) || end > totalSize) {
        return false;
    }
    for (uint64_t i = start; i < end; ++i) {
        if (raw[i] != 0u) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool ValidateMetalBindingRows(const uint8_t* rows,
                                            uint32_t count,
                                            rhi::ShaderStage stage,
                                            uint32_t& outBufferCount,
                                            uint32_t& outTextureOrSamplerCount) noexcept {
    outBufferCount = 0u;
    outTextureOrSamplerCount = 0u;
    if (!IsValidStage(stage) || count > kMaxMetalBindingsPerStage) {
        return false;
    }
    uint32_t next[4] = {0u, stage == rhi::ShaderStage::Vertex ? 2u : 0u, 0u, 0u};
    uint32_t previous = 0u;
    for (uint32_t i = 0u; i < count; ++i) {
        const uint8_t* row = rows + static_cast<size_t>(kMetalRemapBytes) * i;
        const uint32_t group = ReadLe32(row + 0u);
        const uint32_t binding = ReadLe32(row + 4u);
        const uint32_t element = ReadLe32(row + 8u);
        const uint32_t kind = ReadLe32(row + 12u);
        const uint32_t index = ReadLe32(row + 16u);
        if (group >= rhi::kDefaultMaxBindGroups || binding >= rhi::kDefaultMaxBindingsPerBindGroup ||
            element != 0u || kind < 1u || kind > 3u || index != next[kind] ||
            (kind == 1u && index >= 31u) ||
            (kind == 2u && index >= rhi::kDefaultMaxSampledTexturesPerStage) ||
            (kind == 3u && index >= 16u)) {
            return false;
        }
        const uint32_t key = group * rhi::kDefaultMaxBindingsPerBindGroup + binding;
        if (i != 0u && key <= previous) {
            return false;
        }
        if (kind == 1u) {
            ++outBufferCount;
        } else {
            ++outTextureOrSamplerCount;
        }
        ++next[kind];
        previous = key;
    }
    return true;
}

[[nodiscard]] ShaderPackageSummary InspectNvshV1(Span<const uint8_t> bytes,
                                                 rhi::BackendType bundleBackend,
                                                 const Digest32& storedBundleSha,
                                                 const ShaderPackageInspectOptions& options) noexcept {
    const uint8_t* src = bytes.Data();
    const uint32_t totalBytes = static_cast<uint32_t>(bytes.Size());
    if (src[13u] != 0u || src[14u] != 0u || src[15u] != 0u) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidBackend, kShaderBundleVersion, bundleBackend,
                                 totalBytes, 0u);
    }
    const bool validHeaderBackend =
            IsNvshV1Backend(bundleBackend) || (options.allowLegacyAutoBackend && bundleBackend == rhi::BackendType::Auto);
    if (!validHeaderBackend) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidBackend, kShaderBundleVersion, bundleBackend,
                                 totalBytes, 0u);
    }

    const uint32_t variantCount = ReadLe32(src + 20u);
    const uint32_t entryTableOffset = ReadLe32(src + 24u);
    const uint32_t uniformRemapCount = ReadLe32(src + 28u);
    const uint32_t uniformRemapOffset = ReadLe32(src + 32u);
    const uint32_t samplerRemapCount = ReadLe32(src + 36u);
    const uint32_t samplerRemapOffset = ReadLe32(src + 40u);
    const uint32_t stringTableOffset = ReadLe32(src + 44u);
    const uint32_t stringTableSize = ReadLe32(src + 48u);
    const uint32_t payloadRegionOffset = ReadLe32(src + 52u);

    if (variantCount > kMaxBundleVariants || uniformRemapCount > kMaxBundleRemaps ||
        samplerRemapCount > kMaxBundleRemaps) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::ExceedsLimits, kShaderBundleVersion, bundleBackend,
                                 totalBytes, 0u);
    }

    if (bundleBackend == rhi::BackendType::D3D12 &&
        (variantCount == 0u || uniformRemapCount != 0u || samplerRemapCount != 0u)) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidRemapTable, kShaderBundleVersion, bundleBackend,
                                 totalBytes, 0u);
    }

    size_t entryTableBytes = 0u;
    size_t uniformTableBytes = 0u;
    size_t samplerTableBytes = 0u;
    if (!CheckByteSize(variantCount, kShaderEntryWireSize, entryTableBytes) ||
        !CheckByteSize(uniformRemapCount, kUniformBlockRemapWireSize, uniformTableBytes) ||
        !CheckByteSize(samplerRemapCount, kCombinedSamplerRemapWireSize, samplerTableBytes)) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::TableOutOfBounds, kShaderBundleVersion, bundleBackend,
                                 totalBytes, 0u);
    }

    if (entryTableOffset < kShaderBundleHeaderSize || !CheckRange(bytes.Size(), entryTableOffset, entryTableBytes) ||
        !CheckRange(bytes.Size(), uniformRemapOffset, uniformTableBytes) ||
        !CheckRange(bytes.Size(), samplerRemapOffset, samplerTableBytes) ||
        !CheckRange(bytes.Size(), stringTableOffset, stringTableSize) || payloadRegionOffset > bytes.Size()) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::TableOutOfBounds, kShaderBundleVersion, bundleBackend,
                                 totalBytes, 0u);
    }

    // Validate uniform & sampler remap tables zero-alloc before iterating variants.
    for (uint32_t i = 0u; i < uniformRemapCount; ++i) {
        const uint8_t* u = src + uniformRemapOffset + static_cast<size_t>(i) * kUniformBlockRemapWireSize;
        StringView blockName{};
        if (!ReadCheckedStringRef(src, stringTableOffset, stringTableSize, ReadLe32(u + 12u), ReadLe32(u + 16u),
                                  blockName)) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidStringRef, kShaderBundleVersion,
                                     bundleBackend, totalBytes, i + 1u);
        }
    }
    for (uint32_t i = 0u; i < samplerRemapCount; ++i) {
        const uint8_t* s = src + samplerRemapOffset + static_cast<size_t>(i) * kCombinedSamplerRemapWireSize;
        StringView uniformName{};
        if (!ReadCheckedStringRef(src, stringTableOffset, stringTableSize, ReadLe32(s + 20u), ReadLe32(s + 24u),
                                  uniformName)) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidStringRef, kShaderBundleVersion,
                                     bundleBackend, totalBytes, i + 1u);
        }
    }

    ShaderPackageSummary summary{};
    summary.integrity = ShaderPackageIntegrityStatus::Valid;
    summary.formatVersion = kShaderBundleVersion;
    summary.bundleBackend = bundleBackend;
    summary.totalBytes = totalBytes;
    summary.variantCount = variantCount;
    summary.uniformRemapCount = uniformRemapCount;
    summary.samplerRemapCount = samplerRemapCount;
    summary.bundleSha256 = storedBundleSha;

    for (uint32_t i = 0u; i < variantCount; ++i) {
        const uint32_t pos = i + 1u;
        const uint8_t* e = src + entryTableOffset + static_cast<size_t>(i) * kShaderEntryWireSize;

        StringView shaderId{};
        StringView variantKey{};
        StringView entryPoint{};
        if (!ReadCheckedStringRef(src, stringTableOffset, stringTableSize, ReadLe32(e + 0u), ReadLe32(e + 4u),
                                  shaderId) ||
            !ReadCheckedStringRef(src, stringTableOffset, stringTableSize, ReadLe32(e + 8u), ReadLe32(e + 12u),
                                  variantKey) ||
            !ReadCheckedStringRef(src, stringTableOffset, stringTableSize, ReadLe32(e + 16u), ReadLe32(e + 20u),
                                  entryPoint) ||
            entryPoint.Size() > kMaxEntryPointBytes) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidStringRef, kShaderBundleVersion,
                                     bundleBackend, totalBytes, pos);
        }

        const auto stage = static_cast<rhi::ShaderStage>(ReadLe32(e + 24u));
        const auto targetBackend = static_cast<rhi::BackendType>(e[28u]);
        const auto payloadFormat = static_cast<ShaderPayloadFormat>(e[29u]);
        const auto surfaceKind = static_cast<ShaderSurfaceKind>(e[30u]);

        if (!IsValidStage(stage) || !IsValidSurfaceKind(surfaceKind) || e[31u] != 0u) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidEntry, kShaderBundleVersion, bundleBackend,
                                     totalBytes, pos);
        }
        if (!IsNvshV1Backend(targetBackend) ||
            (bundleBackend != rhi::BackendType::Auto && targetBackend != bundleBackend)) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidBackend, kShaderBundleVersion, bundleBackend,
                                     totalBytes, pos);
        }
        if (payloadFormat != ExpectedV1PayloadFormat(targetBackend)) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidEntry, kShaderBundleVersion, bundleBackend,
                                     totalBytes, pos);
        }

        const auto flags = static_cast<ShaderEntryFlags>(ReadLe32(e + 32u));
        const bool compiled = HasEntryFlag(flags, ShaderEntryFlags::Compiled);
        const bool fixupClipspace = HasEntryFlag(flags, ShaderEntryFlags::FixupClipspace);
        const bool flipVertY = HasEntryFlag(flags, ShaderEntryFlags::FlipVertY);
        if (stage == rhi::ShaderStage::Compute &&
            (surfaceKind != ShaderSurfaceKind::Direct || fixupClipspace || flipVertY)) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidEntry, kShaderBundleVersion, bundleBackend,
                                     totalBytes, pos);
        }
        if (targetBackend == rhi::BackendType::D3D12 &&
            (fixupClipspace || flipVertY ||
             (stage != rhi::ShaderStage::Vertex && surfaceKind != ShaderSurfaceKind::Direct))) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidEntry, kShaderBundleVersion, bundleBackend,
                                     totalBytes, pos);
        }

        const uint16_t samplerSlotCount = ReadLe16(e + 36u);
        const uint16_t uniformBlockCount = ReadLe16(e + 38u);
        const uint16_t vertexAttributeCount = ReadLe16(e + 40u);

        const uint32_t payloadOffset = ReadLe32(e + 44u);
        const uint32_t payloadSize = ReadLe32(e + 48u);
        if (payloadOffset < payloadRegionOffset || !CheckRange(bytes.Size(), payloadOffset, payloadSize)) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidPayloadRange, kShaderBundleVersion,
                                     bundleBackend, totalBytes, pos);
        }
        if ((payloadFormat == ShaderPayloadFormat::Spirv13 || payloadFormat == ShaderPayloadFormat::Dxil) &&
            (payloadOffset % 4u) != 0u) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidPayloadRange, kShaderBundleVersion,
                                     bundleBackend, totalBytes, pos);
        }

        const uint32_t uniformStart = ReadLe32(e + 52u);
        const uint32_t uniformLen = ReadLe32(e + 56u);
        const uint32_t samplerStart = ReadLe32(e + 60u);
        const uint32_t samplerLen = ReadLe32(e + 64u);
        if (targetBackend != rhi::BackendType::WebGL2 && (uniformLen != 0u || samplerLen != 0u)) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidRemapTable, kShaderBundleVersion,
                                     bundleBackend, totalBytes, pos);
        }
        if (!CheckRange(uniformRemapCount, uniformStart, uniformLen) ||
            !CheckRange(samplerRemapCount, samplerStart, samplerLen)) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidRemapTable, kShaderBundleVersion,
                                     bundleBackend, totalBytes, pos);
        }
        if (targetBackend == rhi::BackendType::WebGL2) {
            if (uniformLen != static_cast<uint32_t>(uniformBlockCount) ||
                samplerLen != static_cast<uint32_t>(samplerSlotCount)) {
                return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidRemapTable, kShaderBundleVersion,
                                         bundleBackend, totalBytes, pos);
            }
            for (uint32_t ui = 0u; ui < uniformLen; ++ui) {
                const uint8_t* u =
                        src + uniformRemapOffset + static_cast<size_t>(uniformStart + ui) * kUniformBlockRemapWireSize;
                const uint32_t group = ReadLe32(u + 0u);
                const uint32_t binding = ReadLe32(u + 4u);
                const uint32_t blockIdx = ReadLe32(u + 8u);
                StringView name{};
                (void)ReadCheckedStringRef(src, stringTableOffset, stringTableSize, ReadLe32(u + 12u),
                                           ReadLe32(u + 16u), name);
                if (group >= rhi::kDefaultMaxBindGroups || binding >= rhi::kDefaultMaxBindingsPerBindGroup) {
                    return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidRemapTable, kShaderBundleVersion,
                                             bundleBackend, totalBytes, pos);
                }
                for (uint32_t uk = 0u; uk < ui; ++uk) {
                    const uint8_t* prev = src + uniformRemapOffset +
                                          static_cast<size_t>(uniformStart + uk) * kUniformBlockRemapWireSize;
                    StringView prevName{};
                    (void)ReadCheckedStringRef(src, stringTableOffset, stringTableSize, ReadLe32(prev + 12u),
                                               ReadLe32(prev + 16u), prevName);
                    if ((ReadLe32(prev + 0u) == group && ReadLe32(prev + 4u) == binding) ||
                        ReadLe32(prev + 8u) == blockIdx || prevName == name) {
                        return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidRemapTable, kShaderBundleVersion,
                                                 bundleBackend, totalBytes, pos);
                    }
                }
            }
            for (uint32_t si = 0u; si < samplerLen; ++si) {
                const uint8_t* s = src + samplerRemapOffset +
                                   static_cast<size_t>(samplerStart + si) * kCombinedSamplerRemapWireSize;
                const uint32_t imgG = ReadLe32(s + 0u);
                const uint32_t imgB = ReadLe32(s + 4u);
                const uint32_t smpG = ReadLe32(s + 8u);
                const uint32_t smpB = ReadLe32(s + 12u);
                const uint32_t unit = ReadLe32(s + 16u);
                StringView name{};
                (void)ReadCheckedStringRef(src, stringTableOffset, stringTableSize, ReadLe32(s + 20u),
                                           ReadLe32(s + 24u), name);
                if (imgG >= rhi::kDefaultMaxBindGroups || imgB >= rhi::kDefaultMaxBindingsPerBindGroup ||
                    smpG >= rhi::kDefaultMaxBindGroups || smpB >= rhi::kDefaultMaxBindingsPerBindGroup) {
                    return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidRemapTable, kShaderBundleVersion,
                                             bundleBackend, totalBytes, pos);
                }
                for (uint32_t sk = 0u; sk < si; ++sk) {
                    const uint8_t* prev = src + samplerRemapOffset +
                                          static_cast<size_t>(samplerStart + sk) * kCombinedSamplerRemapWireSize;
                    StringView prevName{};
                    (void)ReadCheckedStringRef(src, stringTableOffset, stringTableSize, ReadLe32(prev + 20u),
                                               ReadLe32(prev + 24u), prevName);
                    if (ReadLe32(prev + 16u) == unit ||
                        (ReadLe32(prev + 0u) == imgG && ReadLe32(prev + 4u) == imgB &&
                         ReadLe32(prev + 8u) == smpG && ReadLe32(prev + 12u) == smpB) ||
                        prevName == name) {
                        return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidRemapTable, kShaderBundleVersion,
                                                 bundleBackend, totalBytes, pos);
                    }
                }
                for (uint32_t ui = 0u; ui < uniformLen; ++ui) {
                    const uint8_t* u = src + uniformRemapOffset +
                                       static_cast<size_t>(uniformStart + ui) * kUniformBlockRemapWireSize;
                    StringView blockName{};
                    (void)ReadCheckedStringRef(src, stringTableOffset, stringTableSize, ReadLe32(u + 12u),
                                               ReadLe32(u + 16u), blockName);
                    if (blockName == name) {
                        return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidRemapTable, kShaderBundleVersion,
                                                 bundleBackend, totalBytes, pos);
                    }
                }
            }
        }

        // Duplicate (variantKey, targetBackend) check (zero heap allocation).
        for (uint32_t prevIdx = 0u; prevIdx < i; ++prevIdx) {
            const uint8_t* prev = src + entryTableOffset + static_cast<size_t>(prevIdx) * kShaderEntryWireSize;
            if (static_cast<rhi::BackendType>(prev[28u]) != targetBackend) {
                continue;
            }
            const uint32_t prevKeyLen = ReadLe32(prev + 12u);
            if (prevKeyLen == variantKey.Size() &&
                memcmp(src + stringTableOffset + ReadLe32(prev + 8u), variantKey.Data(), prevKeyLen) == 0) {
                return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidEntry, kShaderBundleVersion,
                                         bundleBackend, totalBytes, pos);
            }
        }

        const uint64_t variantHash64 = ReadLe64(e + 72u);
        Digest32 payloadSha{};
        Digest32 layoutSha{};
        memcpy(payloadSha.bytes, e + 80u, kSha256Size);
        memcpy(layoutSha.bytes, e + 144u, kSha256Size);
        const Span<const uint8_t> payload(src + payloadOffset, payloadSize);

        if (compiled) {
            if (options.verifyChecksums) {
                if (payloadSha.IsZero() || !ComputeSha256(payload).Equals(payloadSha)) {
                    return MakeFailedSummary(ShaderPackageIntegrityStatus::ChecksumMismatch, kShaderBundleVersion,
                                             bundleBackend, totalBytes, pos);
                }
            }
            const uint64_t expectedHash = ComputeCanonicalVariantHash64(
                    shaderId, variantKey, entryPoint, stage, targetBackend, payloadFormat, surfaceKind, layoutSha,
                    payloadSha);
            if (variantHash64 != expectedHash) {
                return MakeFailedSummary(ShaderPackageIntegrityStatus::ChecksumMismatch, kShaderBundleVersion,
                                         bundleBackend, totalBytes, pos);
            }
            if (options.validatePayloads) {
                if (ValidatePayloadForTarget(targetBackend, payloadFormat, stage, payload, entryPoint).IsErr()) {
                    return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidPayloadRange, kShaderBundleVersion,
                                             bundleBackend, totalBytes, pos);
                }
            }
            summary.compiledVariantCount = SaturatingAddU32(summary.compiledVariantCount, 1u);
        } else {
            summary.uncompiledVariantCount = SaturatingAddU32(summary.uncompiledVariantCount, 1u);
        }

        summary.stageMask = summary.stageMask | stage;
        summary.payloadFormatMask |= PayloadFormatToMask(payloadFormat);
        summary.uniformBlockCount = SaturatingAddU32(summary.uniformBlockCount, uniformBlockCount);
        summary.samplerBindingCount = SaturatingAddU32(summary.samplerBindingCount, samplerSlotCount);
        summary.totalBindingCount =
                SaturatingAddU32(summary.totalBindingCount,
                                 static_cast<uint32_t>(uniformBlockCount) + static_cast<uint32_t>(samplerSlotCount));
        summary.vertexAttributeCount = SaturatingAddU32(summary.vertexAttributeCount, vertexAttributeCount);
        summary.totalPayloadBytes = SaturatingAddU32(summary.totalPayloadBytes, payloadSize);
        RecordEntryPoint(summary, entryPoint, stage, payloadFormat);
    }

    return summary;
}

[[nodiscard]] ShaderPackageSummary InspectNvshV2(Span<const uint8_t> bytes,
                                                 rhi::BackendType bundleBackend,
                                                 const Digest32& storedBundleSha,
                                                 const ShaderPackageInspectOptions& options) noexcept {
    const uint8_t* src = bytes.Data();
    const uint32_t totalBytes = static_cast<uint32_t>(bytes.Size());
    if (bundleBackend != rhi::BackendType::Metal || src[13u] != 1u || src[14u] != 1u || src[15u] != 0u) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidBackend, kMetalBundleVersion, bundleBackend,
                                 totalBytes, 0u);
    }

    const uint32_t stages = ReadLe32(src + 20u);
    const uint32_t libraries = ReadLe32(src + 28u);
    const uint32_t mappings = ReadLe32(src + 36u);
    if (stages == 0u || libraries == 0u || libraries > stages) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidEntry, kMetalBundleVersion, bundleBackend,
                                 totalBytes, 0u);
    }
    if (stages > kMaxBundleVariants || mappings > kMaxBundleRemaps) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::ExceedsLimits, kMetalBundleVersion, bundleBackend,
                                 totalBytes, 0u);
    }

    const uint64_t libraryOffset = kShaderBundleHeaderSize + kMetalStageBytes * stages;
    const uint64_t mappingOffset = libraryOffset + kMetalLibraryBytes * libraries;
    const uint64_t namesOffset = mappingOffset + kMetalRemapBytes * mappings;
    const uint64_t namesEnd = namesOffset + ReadLe32(src + 48u);
    const uint64_t payloadOffset = ReadLe32(src + 52u);
    if (ReadLe32(src + 24u) != kShaderBundleHeaderSize || ReadLe32(src + 32u) != libraryOffset ||
        ReadLe32(src + 40u) != mappingOffset || ReadLe32(src + 44u) != namesOffset ||
        !IsZeroMetalPadding(src, namesEnd, payloadOffset, bytes.Size())) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::TableOutOfBounds, kMetalBundleVersion, bundleBackend,
                                 totalBytes, 0u);
    }

    ShaderPackageSummary summary{};
    summary.integrity = ShaderPackageIntegrityStatus::Valid;
    summary.formatVersion = kMetalBundleVersion;
    summary.bundleBackend = bundleBackend;
    summary.totalBytes = totalBytes;
    summary.variantCount = stages;
    summary.metalLibraryCount = libraries;
    summary.metalBindingCount = mappings;
    summary.bundleSha256 = storedBundleSha;

    uint64_t cursor = payloadOffset;
    for (uint32_t i = 0u; i < libraries; ++i) {
        const uint32_t pos = i + 1u;
        const uint8_t* lib = src + libraryOffset + static_cast<size_t>(i) * kMetalLibraryBytes;
        const uint64_t offset = ReadLe32(lib + 32u);
        const uint32_t length = ReadLe32(lib + 36u);
        const uint32_t minIos = ReadLe32(lib + 40u);
        const uint32_t msl = ReadLe32(lib + 44u);
        if (length == 0u || offset > bytes.Size() || length > bytes.Size() - offset ||
            !IsZeroMetalPadding(src, cursor, offset, bytes.Size()) ||
            (i != 0u && memcmp(lib - kMetalLibraryBytes, lib, kSha256Size) >= 0) ||
            minIos < kMinMetalIosVersion || !(msl >> 16u) || (msl & 255u) != 0u || ((msl >> 8u) & 255u) > 99u) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidMetalLibrary, kMetalBundleVersion,
                                     bundleBackend, totalBytes, pos);
        }
        if (options.verifyChecksums) {
            const Digest32 actual = ComputeSha256(src + offset, length);
            if (memcmp(actual.bytes, lib, kSha256Size) != 0) {
                return MakeFailedSummary(ShaderPackageIntegrityStatus::ChecksumMismatch, kMetalBundleVersion,
                                         bundleBackend, totalBytes, pos);
            }
        }
        if (options.validatePayloads && !ValidateMetalLibraryPayload(src + offset, length, minIos, msl)) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidMetalLibrary, kMetalBundleVersion,
                                     bundleBackend, totalBytes, pos);
        }
        if (i == 0u) {
            summary.metalMinIosVersion = minIos;
            summary.metalMslVersion = msl;
        }
        summary.totalPayloadBytes = SaturatingAddU32(summary.totalPayloadBytes, length);
        cursor = offset + length;
    }
    if (cursor != bytes.Size()) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::SizeMismatch, kMetalBundleVersion, bundleBackend,
                                 totalBytes, 0u);
    }

    // Track referenced libraries in a fixed 512-byte stack bitset (covers up to kMaxBundleVariants == 4096).
    uint64_t usedLibs[(kMaxBundleVariants + 63u) / 64u]{};
    uint64_t nextName = namesOffset;
    uint64_t nextMap = 0u;

    for (uint32_t i = 0u; i < stages; ++i) {
        const uint32_t pos = i + 1u;
        const uint8_t* row = src + kShaderBundleHeaderSize + static_cast<size_t>(i) * kMetalStageBytes;
        const uint32_t libraryIndex = ReadLe32(row + 100u);
        const uint32_t nameOffset = ReadLe32(row + 104u);
        const uint32_t nameSize = ReadLe32(row + 108u);
        const uint32_t mapOffset = ReadLe32(row + 112u);
        const uint32_t mapCount = ReadLe32(row + 116u);

        if (libraryIndex >= libraries || ReadLe16(row + 98u) != 0u || ReadLe64(row + 120u) != 0u) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidEntry, kMetalBundleVersion, bundleBackend,
                                     totalBytes, pos);
        }
        if (nameOffset != nextName || nameSize == 0u || nameSize > kMaxEntryPointBytes ||
            nameSize > namesEnd - nextName) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidStringRef, kMetalBundleVersion, bundleBackend,
                                     totalBytes, pos);
        }
        if (mapOffset != nextMap || mapCount > mappings - nextMap) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidRemapTable, kMetalBundleVersion,
                                     bundleBackend, totalBytes, pos);
        }

        Digest32 key{};
        Digest32 layoutSha{};
        Digest32 reflectionSha{};
        memcpy(key.bytes, row + 0u, kSha256Size);
        memcpy(layoutSha.bytes, row + 32u, kSha256Size);
        memcpy(reflectionSha.bytes, row + 64u, kSha256Size);
        if (key.IsZero() || layoutSha.IsZero() || reflectionSha.IsZero() ||
            (i != 0u && memcmp(row - kMetalStageBytes, row, kSha256Size) >= 0)) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidEntry, kMetalBundleVersion, bundleBackend,
                                     totalBytes, pos);
        }

        const auto stage = static_cast<rhi::ShaderStage>(row[96u]);
        const auto surfaceKind = static_cast<ShaderSurfaceKind>(row[97u]);
        if (!IsValidStage(stage) || !IsValidSurfaceKind(surfaceKind) ||
            (stage != rhi::ShaderStage::Vertex && surfaceKind != ShaderSurfaceKind::Direct)) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidEntry, kMetalBundleVersion, bundleBackend,
                                     totalBytes, pos);
        }

        const StringView entryPoint(reinterpret_cast<const char*>(src + nextName), nameSize);
        if (entryPoint.ContainsEmbeddedNul() || !entryPoint.CheckUtf8().IsValid()) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidStringRef, kMetalBundleVersion, bundleBackend,
                                     totalBytes, pos);
        }

        const uint8_t* lib = src + libraryOffset + static_cast<size_t>(libraryIndex) * kMetalLibraryBytes;
        const uint32_t libOffset = ReadLe32(lib + 32u);
        const uint32_t libLength = ReadLe32(lib + 36u);
        const uint32_t libMsl = ReadLe32(lib + 44u);
        if (stage == rhi::ShaderStage::Compute && libMsl < kMinMetalMslVersion) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidMetalLibrary, kMetalBundleVersion,
                                     bundleBackend, totalBytes, pos);
        }
        if (options.validatePayloads && !VerifyMetalLibraryEntry(src + libOffset, libLength, entryPoint, stage)) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidMetalLibrary, kMetalBundleVersion,
                                     bundleBackend, totalBytes, pos);
        }

        uint32_t stageBufferBindings = 0u;
        uint32_t stageTexSamplerBindings = 0u;
        if (!ValidateMetalBindingRows(src + mappingOffset + static_cast<size_t>(nextMap) * kMetalRemapBytes, mapCount,
                                      stage, stageBufferBindings, stageTexSamplerBindings)) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidRemapTable, kMetalBundleVersion,
                                     bundleBackend, totalBytes, pos);
        }

        // Reject conflicting stage aliases referencing the same (libraryIndex, entryPoint) with differing metadata.
        for (uint32_t prevIdx = 0u; prevIdx < i; ++prevIdx) {
            const uint8_t* prev = src + kShaderBundleHeaderSize + static_cast<size_t>(prevIdx) * kMetalStageBytes;
            if (ReadLe32(prev + 100u) != libraryIndex) {
                continue;
            }
            const uint32_t prevNameSize = ReadLe32(prev + 108u);
            if (prevNameSize != nameSize ||
                memcmp(src + ReadLe32(prev + 104u), entryPoint.Data(), nameSize) != 0) {
                continue;
            }
            const uint32_t prevMapCount = ReadLe32(prev + 116u);
            const uint32_t prevMapOffset = ReadLe32(prev + 112u);
            if (prev[96u] != row[96u] || memcmp(prev + 32u, row + 32u, 64u) != 0 || prevMapCount != mapCount ||
                (mapCount != 0u &&
                 memcmp(src + mappingOffset + static_cast<size_t>(prevMapOffset) * kMetalRemapBytes,
                        src + mappingOffset + static_cast<size_t>(nextMap) * kMetalRemapBytes,
                        static_cast<size_t>(mapCount) * kMetalRemapBytes) != 0)) {
                return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidEntry, kMetalBundleVersion,
                                         bundleBackend, totalBytes, pos);
            }
        }

        usedLibs[libraryIndex >> 6u] |= (uint64_t{1u} << (libraryIndex & 63u));
        summary.stageMask = summary.stageMask | stage;
        summary.payloadFormatMask |= ShaderPayloadFormatMask::MetalLibrary;
        summary.uniformBlockCount = SaturatingAddU32(summary.uniformBlockCount, stageBufferBindings);
        summary.samplerBindingCount = SaturatingAddU32(summary.samplerBindingCount, stageTexSamplerBindings);
        summary.totalBindingCount = SaturatingAddU32(summary.totalBindingCount, mapCount);
        summary.compiledVariantCount = SaturatingAddU32(summary.compiledVariantCount, 1u);
        RecordEntryPoint(summary, entryPoint, stage, ShaderPayloadFormat::MetalLibrary);

        nextName += nameSize;
        nextMap += mapCount;
    }

    if (nextName != namesEnd || nextMap != mappings) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::TableOutOfBounds, kMetalBundleVersion, bundleBackend,
                                 totalBytes, 0u);
    }

    for (uint32_t li = 0u; li < libraries; ++li) {
        if ((usedLibs[li >> 6u] & (uint64_t{1u} << (li & 63u))) == 0u) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidMetalLibrary, kMetalBundleVersion,
                                     bundleBackend, totalBytes, li + 1u);
        }
    }

    return summary;
}

} // namespace

ShaderPackageSummary InspectShaderPackageSummary(Span<const uint8_t> bytes,
                                                 const ShaderPackageInspectOptions& options) noexcept {
    if (bytes.Data() == nullptr || bytes.IsEmpty()) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::EmptyInput);
    }
    if (bytes.Size() > kMaxBundleBytes) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::ExceedsLimits, 0u, rhi::BackendType::Null,
                                 UINT32_MAX, 0u);
    }
    const uint32_t totalBytes = static_cast<uint32_t>(bytes.Size());
    if (bytes.Size() < 8u) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::TruncatedHeader, 0u, rhi::BackendType::Null,
                                 totalBytes, 0u);
    }

    const uint8_t* src = bytes.Data();
    if (ReadLe32(src + 0u) != kShaderBundleMagic) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidMagic, 0u, rhi::BackendType::Null,
                                 totalBytes, 0u);
    }

    const uint16_t version = ReadLe16(src + 4u);
    const uint16_t headerFlags = ReadLe16(src + 6u);
    if ((version != kShaderBundleVersion && version != kMetalBundleVersion) || headerFlags != 0u) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::UnsupportedVersion, version, rhi::BackendType::Null,
                                 totalBytes, 0u);
    }

    if (bytes.Size() < kShaderBundleHeaderSize) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::TruncatedHeader, version, rhi::BackendType::Null,
                                 totalBytes, 0u);
    }

    const uint32_t headerSize = ReadLe32(src + 8u);
    const auto bundleBackend = static_cast<rhi::BackendType>(src[12u]);
    if (headerSize != kShaderBundleHeaderSize) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::InvalidHeaderSize, version, bundleBackend,
                                 totalBytes, 0u);
    }

    const uint32_t declaredSize = ReadLe32(src + 16u);
    if (declaredSize != totalBytes) {
        return MakeFailedSummary(ShaderPackageIntegrityStatus::SizeMismatch, version, bundleBackend, totalBytes, 0u);
    }

    Digest32 storedBundleSha{};
    memcpy(storedBundleSha.bytes, src + kBundleChecksumOffset, kSha256Size);
    if (options.verifyChecksums) {
        const Digest32 computed = ComputeBundleSha256(bytes);
        if (!storedBundleSha.Equals(computed)) {
            return MakeFailedSummary(ShaderPackageIntegrityStatus::ChecksumMismatch, version, bundleBackend,
                                     totalBytes, 0u);
        }
    }

    if (version == kMetalBundleVersion) {
        return InspectNvshV2(bytes, bundleBackend, storedBundleSha, options);
    }
    return InspectNvshV1(bytes, bundleBackend, storedBundleSha, options);
}

} // namespace nova::shader
