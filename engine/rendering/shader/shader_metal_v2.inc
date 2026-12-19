// Included inside nova::shader by shader_artifact.cpp. RFC-0014 §6.1 uses
// absolute offsets. Keep all offset arithmetic wide until checked against EOF.
namespace {

constexpr uint64_t kMetalStageBytes = 128;
constexpr uint64_t kMetalLibraryBytes = 48;
constexpr uint64_t kMetalRemapBytes = 20;
constexpr uint32_t kMinMetalIosVersion = 0x000F0000u; // ADR-0031: iOS / iPadOS 15.0
constexpr uint32_t kMinMetalMslVersion = 0x00020400u; // ADR-0031: MSL 2.4
constexpr uint32_t kMaxMetalBindingsPerStage = 64u;

[[nodiscard]] constexpr uint8_t ExpectedMtlbFunctionType(rhi::ShaderStage stage) noexcept {
    switch (stage) {
        case rhi::ShaderStage::Vertex: return 0u;
        case rhi::ShaderStage::Fragment: return 1u;
        case rhi::ShaderStage::Compute: return 2u;
        default: return 0xFFu;
    }
}

[[nodiscard]] bool ExtractMtlbFunctionMeta(const uint8_t* data, uint64_t recordStart, uint64_t stop,
                                           StringView& outName, bool& outHasName,
                                           uint8_t& outType, bool& outHasType) noexcept {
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
        if (!memcmp(tag, "NAME", 4u)) {
            if (outHasName || n < 2u || tag[6u + n - 1u] != 0u) {
                return false;
            }
            const StringView candidate(reinterpret_cast<const char*>(tag + 6u), static_cast<size_t>(n - 1u));
            if (candidate.ContainsEmbeddedNul() || !candidate.CheckUtf8().IsValid()) {
                return false;
            }
            outName = candidate;
            outHasName = true;
        } else if (!memcmp(tag, "TYPE", 4u)) {
            if (outHasType || n != 1u || tag[6u] > 2u) {
                return false;
            }
            outType = tag[6u];
            outHasType = true;
        }
    }
    return true;
}

// A valid NVSH checksum authenticates neither the platform nor the actual
// deployment target. Inspect each linked MTLB once, before exposing any stage.
[[nodiscard]] bool MatchesDeviceLibrary(const uint8_t* data, uint32_t size, uint32_t minIos,
                                         uint32_t msl) noexcept {
    // MTLB executable, 64-bit iPhoneOS (2). Simulator (7) is a distinct target.
    if (minIos < kMinMetalIosVersion || !(msl >> 16u) || (msl & 255u) || ((msl >> 8u) & 255u) > 99u ||
        size < 92 || memcmp(data, "MTLB", 4) || ReadLe16(data + 4) != 1 || data[10] != 0 || data[11] != 0x82 ||
        ReadLe16(data + 12) != minIos >> 16 || data[14] != ((minIos >> 8) & 255u) || data[15] != (minIos & 255u) ||
        ReadLe64(data + 16) != size) {
        return false;
    }
    const uint64_t start = ReadLe64(data + 24);
    const uint64_t length = ReadLe64(data + 32);
    const uint64_t modules = ReadLe64(data + 72);
    const uint64_t moduleBytes = ReadLe64(data + 80);
    if (start < 88 || start > size - 4u || length > size - start - 4u || modules < start + 4 + length ||
        modules > size || !moduleBytes || moduleBytes > size - modules) {
        return false;
    }
    const uint32_t count = ReadLe32(data + start);
    uint64_t cursor = start + 4;
    const uint64_t end = cursor + length;
    bool hasAnyName = false;
    for (uint32_t i = 0; i < count; ++i) {
        if (cursor + 4 > end) {
            return false;
        }
        const uint64_t recordStart = cursor;
        const uint32_t bytes = ReadLe32(data + cursor);
        const uint64_t stop = cursor + bytes;
        if (bytes < 8 || stop > end || memcmp(data + stop - 4, "ENDT", 4)) {
            return false;
        }
        cursor += 4;
        bool foundVers = false;
        bool foundName = false;
        bool foundType = false;
        StringView currentName{};
        while (cursor < stop - 4) {
            if (cursor + 6 > stop - 4) {
                return false;
            }
            const uint8_t* tag = data + cursor;
            const uint16_t n = ReadLe16(tag + 4);
            cursor += 6 + n;
            if (cursor > stop - 4) {
                return false;
            }
            // VERS contains AIR major/minor followed by MSL major/minor.
            if (!memcmp(tag, "VERS", 4)) {
                if (foundVers || n != 8 || ReadLe16(tag + 6) == 0u || ReadLe16(tag + 10) != msl >> 16 ||
                    ReadLe16(tag + 12) != ((msl >> 8) & 255u)) {
                    return false;
                }
                foundVers = true;
            } else if (!memcmp(tag, "NAME", 4)) {
                if (foundName || n < 2u || tag[6u + n - 1u] != 0u) {
                    return false;
                }
                const StringView candidate(reinterpret_cast<const char*>(tag + 6u), static_cast<size_t>(n - 1u));
                if (candidate.ContainsEmbeddedNul() || !candidate.CheckUtf8().IsValid()) {
                    return false;
                }
                currentName = candidate;
                foundName = true;
                hasAnyName = true;
            } else if (!memcmp(tag, "TYPE", 4)) {
                if (foundType || n != 1u || tag[6u] > 2u) {
                    return false;
                }
                foundType = true;
            }
        }
        if (!foundVers) {
            return false;
        }
        if (foundName) {
            // Reject duplicate function names within the same library (zero heap allocation).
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
        }
        cursor = stop;
    }
    (void)hasAnyName;
    return count && cursor == end;
}

// When an MTLB carries NAME/TYPE tags (every real Apple metallib and full
// fixtures), verify the stage's entry point exists and matches the stage type.
[[nodiscard]] bool VerifyMetalLibraryEntry(const uint8_t* data, uint32_t size,
                                           StringView entryPoint, rhi::ShaderStage stage) noexcept {
    const uint8_t expectedType = ExpectedMtlbFunctionType(stage);
    if (expectedType == 0xFFu || size < 92u) {
        return false;
    }
    const uint64_t start = ReadLe64(data + 24);
    const uint64_t length = ReadLe64(data + 32);
    const uint32_t count = ReadLe32(data + start);
    uint64_t cursor = start + 4u;
    const uint64_t end = cursor + length;
    bool hasNamedFunctions = false;
    for (uint32_t i = 0; i < count; ++i) {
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
        if (hasName) {
            hasNamedFunctions = true;
            if (funcName == entryPoint) {
                return !hasType || funcType == expectedType;
            }
        }
        cursor = stop;
    }
    return !hasNamedFunctions;
}

[[nodiscard]] bool IsMetalPadding(const uint8_t* raw, uint64_t start, uint64_t end, size_t size) noexcept {
    if (end != ((start + 7u) & ~uint64_t{7}) || end > size) {
        return false;
    }
    for (uint64_t i = start; i < end; ++i) {
        if (raw[i]) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool ReadMetalBindings(Array<MetalBindingRemap>& out, const uint8_t* rows,
                                      uint32_t count, rhi::ShaderStage stage) noexcept {
    if ((stage != rhi::ShaderStage::Vertex && stage != rhi::ShaderStage::Fragment &&
         stage != rhi::ShaderStage::Compute) ||
        count > kMaxMetalBindingsPerStage) {
        return false;
    }
    // Vertex buffers 0 and 1 belong to the vertex streams. Fragment and compute
    // buffers start at 0. Slots are stage-local; the device may cap further.
    uint32_t next[] = {0u, stage == rhi::ShaderStage::Vertex ? 2u : 0u, 0u, 0u};
    uint32_t previous = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* row = rows + kMetalRemapBytes * i;
        const MetalBindingRemap item{ReadLe32(row), ReadLe32(row + 4), ReadLe32(row + 8),
                                     ReadLe32(row + 12), ReadLe32(row + 16)};
        if (item.group >= rhi::kDefaultMaxBindGroups || item.binding >= rhi::kDefaultMaxBindingsPerBindGroup ||
            item.element != 0u || item.kind < 1u || item.kind > 3u || item.index != next[item.kind] ||
            (item.kind == 1u && item.index >= 31u) ||
            (item.kind == 2u && item.index >= rhi::kDefaultMaxSampledTexturesPerStage) ||
            (item.kind == 3u && item.index >= 16u)) {
            return false;
        }
        const uint32_t key = item.group * rhi::kDefaultMaxBindingsPerBindGroup + item.binding;
        if ((i && key <= previous) || !out.TryPushBack(item)) {
            return false;
        }
        ++next[item.kind];
        previous = key;
    }
    return true;
}

[[nodiscard]] bool SameMetalFunction(const ShaderVariantArtifact& a, const ShaderVariantArtifact& b) noexcept {
    if (a.stage != b.stage || a.layoutSha256 != b.layoutSha256 || a.reflectionSha256 != b.reflectionSha256 ||
        a.metalBindings.Size() != b.metalBindings.Size()) {
        return false;
    }
    for (size_t i = 0; i < a.metalBindings.Size(); ++i) {
        const auto& x = a.metalBindings[i];
        const auto& y = b.metalBindings[i];
        if (x.group != y.group || x.binding != y.binding || x.element != y.element ||
            x.kind != y.kind || x.index != y.index) {
            return false;
        }
    }
    return true;
}

} // namespace

Result<void> ShaderArtifactBundle::LoadMetalV2(AllocatorContext allocator, Span<const uint8_t> bytes,
                                               const BundleLoadOptions& options) noexcept {
    const auto reject = [](const char* message, uint32_t pos = 0u) noexcept {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::IncompatibleContent, message, pos));
    };
    const uint8_t* src = bytes.Data();
    if (src[13] != 1u || src[14] != 1u || src[15] ||
        options.metalMinIosVersion < kMinMetalIosVersion ||
        !(options.metalMslVersion >> 16u) || (options.metalMslVersion & 255u) ||
        ((options.metalMslVersion >> 8u) & 255u) > 99u) {
        return reject("expected locked iPhoneOS 15.0+ arm64 target");
    }
#if (defined(NOVA_SHIPPING) && NOVA_SHIPPING) || (defined(__APPLE__) && TARGET_OS_IOS)
    if (options.metalMslVersion < kMinMetalMslVersion) {
        return reject("iPhoneOS shipping target requires MSL 2.4+");
    }
#endif
    const uint32_t stages = ReadLe32(src + 20);
    const uint32_t libraries = ReadLe32(src + 28);
    const uint32_t mappings = ReadLe32(src + 36);
    if (!stages || stages > kMaxBundleVariants || !libraries || libraries > stages || mappings > kMaxBundleRemaps) {
        return reject("invalid Metal table counts");
    }
    const uint64_t libraryOffset = kShaderBundleHeaderSize + kMetalStageBytes * stages;
    const uint64_t mappingOffset = libraryOffset + kMetalLibraryBytes * libraries;
    const uint64_t namesOffset = mappingOffset + kMetalRemapBytes * mappings;
    const uint64_t namesEnd = namesOffset + ReadLe32(src + 48);
    const uint64_t payloadOffset = ReadLe32(src + 52);
    if (ReadLe32(src + 24) != kShaderBundleHeaderSize || ReadLe32(src + 32) != libraryOffset ||
        ReadLe32(src + 40) != mappingOffset || ReadLe32(src + 44) != namesOffset ||
        !IsMetalPadding(src, namesEnd, payloadOffset, bytes.Size())) {
        return reject("invalid Metal table layout");
    }
    const Digest32 checksum = ComputeBundleSha256(bytes);
    if (memcmp(checksum.bytes, src + kBundleChecksumOffset, kSha256Size)) {
        return reject("Metal bundle checksum mismatch");
    }

    ShaderArtifactBundle staged;
    staged.m_allocator = allocator;
    staged.m_bundleBackend = rhi::BackendType::Metal;
    staged.m_bundleSha256 = checksum;
    staged.m_metalLibraryCount = libraries;
    staged.m_entries = Array<ShaderVariantArtifact>(allocator);
    staged.m_order = Array<uint32_t>(allocator);
    staged.m_metalKeys = Array<char>(allocator);
    staged.m_metalBindings = Array<MetalBindingRemap>(allocator);
    staged.m_rawBuffer = static_cast<uint8_t*>(allocator.AllocateRaw(bytes.Size(), kBundleRawAlignment));
    staged.m_rawSize = bytes.Size();
    if (!staged.m_rawBuffer || !staged.m_entries.Reserve(stages) || !staged.m_order.Reserve(stages) ||
        !staged.m_metalKeys.Reserve(stages * 65u) || !staged.m_metalBindings.Reserve(mappings)) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::OutOfMemory, "Metal bundle allocation failed"));
    }
    memcpy(staged.m_rawBuffer, bytes.Data(), bytes.Size());
    const uint8_t* raw = staged.m_rawBuffer;
    uint64_t cursor = payloadOffset;
    for (uint32_t i = 0; i < libraries; ++i) {
        const uint8_t* lib = raw + libraryOffset + i * kMetalLibraryBytes;
        const uint64_t offset = ReadLe32(lib + 32);
        const uint32_t length = ReadLe32(lib + 36);
        if (!length || offset + length > bytes.Size() || !IsMetalPadding(raw, cursor, offset, bytes.Size()) ||
            (i && memcmp(lib - kMetalLibraryBytes, lib, kSha256Size) >= 0) ||
            ReadLe32(lib + 40) != options.metalMinIosVersion || ReadLe32(lib + 44) != options.metalMslVersion) {
            return reject("invalid Metal library range, order or target", i + 1u);
        }
        const Digest32 digest = ComputeSha256(raw + offset, length);
        if (memcmp(digest.bytes, lib, kSha256Size)) {
            return reject("Metal library checksum mismatch", i + 1u);
        }
        if (!MatchesDeviceLibrary(raw + offset, length, options.metalMinIosVersion, options.metalMslVersion)) {
            return reject("incompatible iPhoneOS Metal library", i + 1u);
        }
        cursor = offset + length;
    }
    if (cursor != bytes.Size()) {
        return reject("trailing data after Metal library");
    }

    uint64_t nextName = namesOffset;
    uint64_t nextMap = 0;
    for (uint32_t i = 0; i < stages; ++i) {
        const uint8_t* row = raw + kShaderBundleHeaderSize + i * kMetalStageBytes;
        const uint32_t libraryIndex = ReadLe32(row + 100);
        const uint32_t nameSize = ReadLe32(row + 108);
        const uint32_t mapCount = ReadLe32(row + 116);
        if (libraryIndex >= libraries || ReadLe16(row + 98) || ReadLe64(row + 120) ||
            ReadLe32(row + 104) != nextName || !nameSize || nameSize > kMaxEntryPointBytes ||
            nextName + nameSize > namesEnd ||
            ReadLe32(row + 112) != nextMap || nextMap + mapCount > mappings) {
            return reject("invalid Metal stage references", i + 1u);
        }
        ShaderVariantArtifact art{};
        Digest32 key{};
        memcpy(key.bytes, row, kSha256Size);
        memcpy(art.layoutSha256.bytes, row + 32, kSha256Size);
        memcpy(art.reflectionSha256.bytes, row + 64, kSha256Size);
        if (key.IsZero() || art.layoutSha256.IsZero() || art.reflectionSha256.IsZero() ||
            (i && memcmp(row - kMetalStageBytes, row, kSha256Size) >= 0)) {
            return reject("invalid Metal digest or stage order", i + 1u);
        }
        art.stage = static_cast<rhi::ShaderStage>(row[96]);
        art.surfaceKind = static_cast<ShaderSurfaceKind>(row[97]);
        art.targetBackend = rhi::BackendType::Metal;
        art.payloadFormat = ShaderPayloadFormat::MetalLibrary;
        art.compiled = true;
        art.metalLibraryIndex = libraryIndex;
        art.metalMinIosVersion = options.metalMinIosVersion;
        art.metalMslVersion = options.metalMslVersion;
        art.entryPoint = StringView(reinterpret_cast<const char*>(raw + nextName), nameSize);
        const uint8_t* lib = raw + libraryOffset + libraryIndex * kMetalLibraryBytes;
        memcpy(art.payloadSha256.bytes, lib, kSha256Size);
        art.payload = {raw + ReadLe32(lib + 32), ReadLe32(lib + 36)};
        if (ValidatePayloadForTarget(art.targetBackend, art.payloadFormat, art.stage, art.payload, art.entryPoint).IsErr() ||
            !IsValidSurfaceKind(art.surfaceKind) ||
            (art.stage != rhi::ShaderStage::Vertex && art.surfaceKind != ShaderSurfaceKind::Direct)) {
            return reject("invalid Metal stage type, orientation or entry point", i + 1u);
        }
        if (art.stage == rhi::ShaderStage::Compute && options.metalMslVersion < kMinMetalMslVersion) {
            return reject("Metal compute stage requires MSL 2.4+", i + 1u);
        }
        if (!VerifyMetalLibraryEntry(art.payload.Data(), static_cast<uint32_t>(art.payload.Size()),
                                     art.entryPoint, art.stage)) {
            return reject("Metal library missing entry point or stage type mismatch", i + 1u);
        }
        if (!ReadMetalBindings(staged.m_metalBindings, raw + mappingOffset + nextMap * kMetalRemapBytes,
                               mapCount, art.stage)) {
            return reject("invalid Metal stage binding", i + 1u);
        }
        if (mapCount) {
            art.metalBindings = {staged.m_metalBindings.Data() + nextMap, mapCount};
        }
        char hex[65];
        FormatDigestHex(key, hex);
        for (char c : hex) {
            (void)staged.m_metalKeys.TryPushBack(c);
        }
        art.variantKey = StringView(staged.m_metalKeys.Data() + i * 65u, 64u);
        art.variantHash64 = ComputeCanonicalVariantHash64(art.shaderId, art.variantKey, art.entryPoint,
                art.stage, art.targetBackend, art.payloadFormat, art.surfaceKind, art.layoutSha256, art.payloadSha256);
        (void)staged.m_entries.TryPushBack(art);
        (void)staged.m_order.TryPushBack(i);
        nextName += nameSize;
        nextMap += mapCount;
    }
    if (nextName != namesEnd || nextMap != mappings) {
        return reject("unreferenced Metal names or bindings");
    }

    // Group references by library and function for a bounded alias check.
    // The file itself is already in variantKey order, so restore that index.
    detail::SortIndex(staged.m_order, [&](uint32_t a, uint32_t b) noexcept {
        const auto& x = *staged.Entry(a);
        const auto& y = *staged.Entry(b);
        return x.metalLibraryIndex == y.metalLibraryIndex ? detail::CompareKey(x.entryPoint, y.entryPoint) < 0
                                                          : x.metalLibraryIndex < y.metalLibraryIndex;
    });
    const ShaderVariantArtifact* previous = nullptr;
    uint32_t used = 0;
    for (uint32_t i = 0; i < stages; ++i) {
        const uint32_t index = staged.m_order.Data()[i];
        const auto* current = staged.Entry(index);
        if (!previous || current->metalLibraryIndex != previous->metalLibraryIndex) {
            ++used;
        } else if (current->entryPoint == previous->entryPoint && !SameMetalFunction(*current, *previous)) {
            return reject("conflicting Metal library function", index + 1u);
        }
        previous = current;
        staged.m_order.Data()[i] = i;
    }
    if (used != libraries) {
        return reject("unreferenced Metal library");
    }
    staged.m_loaded = true;
    *this = std::move(staged);
    return Result<void>::Success();
}
