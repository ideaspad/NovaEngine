#include "shader/shader_artifact.hpp"

#include "shader/sorted_index.hpp"

#include <string.h>
#include <utility>

#include "memory/capacity.hpp"

namespace nova::shader {

namespace {

inline constexpr size_t kBundleRawAlignment = 8u;
inline constexpr size_t kBundleChecksumOffset = 56u;
inline constexpr uint32_t kMinSpirvVersion = 0x00010000u;
inline constexpr uint32_t kMaxSpirvVersion = 0x00010300u;  // Spirv13 on Vulkan 1.1 (ADR-0028).
inline constexpr size_t kMaxEntryPointBytes = 127u;

// Root targets select a single backend. The standalone Web export template
// also builds Shipping without a NOVA_BACKEND_* define. Host tests read all
// wire formats, including those of platforms unavailable on the test host.
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
constexpr auto kReaderBackend = rhi::BackendType::Auto;
#elif defined(NOVA_BACKEND_WEBGL2) || defined(NOVA_BACKEND_GLES3)
constexpr auto kReaderBackend = rhi::BackendType::WebGL2;
#elif defined(NOVA_BACKEND_VULKAN)
constexpr auto kReaderBackend = rhi::BackendType::Vulkan;
#elif defined(NOVA_BACKEND_D3D12)
constexpr auto kReaderBackend = rhi::BackendType::D3D12;
#elif defined(NOVA_BACKEND_METAL)
constexpr auto kReaderBackend = rhi::BackendType::Metal;
#elif defined(__EMSCRIPTEN__)
constexpr auto kReaderBackend = rhi::BackendType::WebGL2;
#else
constexpr auto kReaderBackend = rhi::BackendType::Null;
#endif

[[nodiscard]] constexpr bool CanRead(rhi::BackendType backend) noexcept {
    return kReaderBackend == rhi::BackendType::Auto || kReaderBackend == backend;
}

#if defined(__EMSCRIPTEN__) && defined(NOVA_SHIPPING) && NOVA_SHIPPING
[[nodiscard]] __attribute__((noinline)) Error MakeArtifactErrorShipping(ErrorCode code, uint32_t pos = 0) noexcept {
    return Error{code, StringView{}, StringView{}, pos};
}
[[nodiscard]] inline Error MakeArtifactError(ErrorCode code, const char*, uint32_t pos = 0) noexcept {
    return MakeArtifactErrorShipping(code, pos);
}
#else
[[nodiscard]] Error MakeArtifactError(ErrorCode code, const char* message, uint32_t pos = 0) noexcept {
    return Error{code, StringView("Shader.Artifact"), StringView(message), pos};
}
#endif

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

void WriteLe16(uint8_t* p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xffu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xffu);
}

void WriteLe32(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xffu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xffu);
    p[2] = static_cast<uint8_t>((v >> 16u) & 0xffu);
    p[3] = static_cast<uint8_t>((v >> 24u) & 0xffu);
}

void WriteLe64(uint8_t* p, uint64_t v) noexcept {
    WriteLe32(p, static_cast<uint32_t>(v & 0xffffffffu));
    WriteLe32(p + 4u, static_cast<uint32_t>((v >> 32u) & 0xffffffffu));
}

[[nodiscard]] bool CheckRange(size_t total, size_t offset, size_t count) noexcept {
    return offset <= total && count <= (total - offset);
}

[[nodiscard]] bool IsValidStage(rhi::ShaderStage stage) noexcept {
    return stage == rhi::ShaderStage::Vertex || stage == rhi::ShaderStage::Fragment ||
           stage == rhi::ShaderStage::Compute;
}

[[nodiscard]] bool IsValidPayloadFormat(ShaderPayloadFormat fmt) noexcept {
    return (CanRead(rhi::BackendType::Vulkan) && fmt == ShaderPayloadFormat::Spirv13) ||
           (CanRead(rhi::BackendType::WebGL2) && fmt == ShaderPayloadFormat::GlslEs300) ||
           (CanRead(rhi::BackendType::D3D12) && fmt == ShaderPayloadFormat::Dxil);
}

[[nodiscard]] bool IsValidSurfaceKind(ShaderSurfaceKind kind) noexcept {
    return kind == ShaderSurfaceKind::Direct || kind == ShaderSurfaceKind::OffscreenFbo;
}

[[nodiscard]] bool IsValidBundleHeaderBackend(rhi::BackendType backend, bool allowLegacyAuto) noexcept {
    return (CanRead(rhi::BackendType::Auto) && allowLegacyAuto && backend == rhi::BackendType::Auto) ||
           IsSupportedNvshV1Backend(backend);
}

[[nodiscard]] bool StartsWith(StringView text, StringView prefix) noexcept {
    if (text.Size() < prefix.Size()) {
        return false;
    }
    return memcmp(text.Data(), prefix.Data(), prefix.Size()) == 0;
}

[[nodiscard]] bool ContainsSubstring(StringView text, StringView needle) noexcept {
    if (needle.IsEmpty() || needle.Size() > text.Size()) {
        return false;
    }
    const size_t limit = text.Size() - needle.Size();
    for (size_t i = 0; i <= limit; ++i) {
        if (memcmp(text.Data() + i, needle.Data(), needle.Size()) == 0) {
            return true;
        }
    }
    return false;
}

// Check for forbidden GLSL ES 3.00 layout(... binding = ...) qualifiers or #extension directives.
[[nodiscard]] bool HasForbiddenGlslEs300Directive(StringView source) noexcept {
    size_t i = 0;
    while (i < source.Size()) {
        const size_t lineStart = i;
        while (i < source.Size() && source.Data()[i] != '\n') {
            ++i;
        }
        const size_t lineEnd = i;
        if (i < source.Size()) {
            ++i;
        }
        size_t pos = lineStart;
        while (pos < lineEnd && (source.Data()[pos] == ' ' || source.Data()[pos] == '\t' || source.Data()[pos] == '\r')) {
            ++pos;
        }
        const StringView trimmed(source.Data() + pos, lineEnd - pos);
        if (StartsWith(trimmed, StringView("#extension "))) {
            return true;
        }
        if (ContainsSubstring(trimmed, StringView("layout")) && ContainsSubstring(trimmed, StringView("binding"))) {
            // Check for binding = inside layout(...)
            for (size_t k = 0; k + 6u < trimmed.Size(); ++k) {
                if (memcmp(trimmed.Data() + k, "layout", 6u) == 0) {
                    size_t p = k + 6u;
                    while (p < trimmed.Size() && (trimmed.Data()[p] == ' ' || trimmed.Data()[p] == '\t')) {
                        ++p;
                    }
                    if (p < trimmed.Size() && trimmed.Data()[p] == '(') {
                        size_t close = p + 1u;
                        while (close < trimmed.Size() && trimmed.Data()[close] != ')') {
                            ++close;
                        }
                        if (close < trimmed.Size()) {
                            const StringView inner(trimmed.Data() + p + 1u, close - (p + 1u));
                            if (ContainsSubstring(inner, StringView("binding"))) {
                                return true;
                            }
                        }
                    }
                }
            }
        }
    }
    return false;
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

[[nodiscard]] Result<StringView> ReadStringRef(const uint8_t* raw,
                                               size_t stringTableOffset,
                                               size_t stringTableSize,
                                               uint32_t relOffset,
                                               uint32_t length,
                                               bool allowEmpty,
                                               uint32_t pos) noexcept {
    if (!allowEmpty && length == 0) {
        return Result<StringView>::Failure(MakeArtifactError(ErrorCode::InvalidEncoding, "empty required string", pos));
    }
    if (!CheckRange(stringTableSize, relOffset, length)) {
        return Result<StringView>::Failure(MakeArtifactError(ErrorCode::InvalidEncoding, "string out of bounds", pos));
    }
    const char* ptr = reinterpret_cast<const char*>(raw + stringTableOffset + relOffset);
    for (uint32_t i = 0; i < length; ++i) {
        if (ptr[i] == '\0') {
            return Result<StringView>::Failure(
                    MakeArtifactError(ErrorCode::InvalidEncoding, "embedded NUL in metadata string", pos));
        }
    }
    return Result<StringView>::Success(StringView(ptr, length));
}

template <typename T>
[[nodiscard]] bool GrowForPush(Array<T>& arr, size_t extra = 1u) noexcept {
    size_t needed = 0;
    if (!CheckAddSize(arr.Size(), extra, needed)) {
        return false;
    }
    if (needed <= arr.Capacity()) {
        return true;
    }
    size_t nextCap = arr.Capacity() == 0 ? 16u : arr.Capacity();
    while (nextCap < needed) {
        size_t doubled = 0;
        if (!CheckAddSize(nextCap, nextCap, doubled)) {
            nextCap = needed;
            break;
        }
        nextCap = doubled;
    }
    return arr.Reserve(nextCap);
}

[[nodiscard]] bool AppendString(Array<uint8_t>& table, StringView text, uint32_t& outOffset, uint32_t& outLen) noexcept {
    if (text.ContainsEmbeddedNul()) {
        return false;
    }
    if (table.Size() > UINT32_MAX || text.Size() > UINT32_MAX - table.Size() - 1u) {
        return false;
    }
    if (!GrowForPush(table, text.Size() + 1u)) {
        return false;
    }
    outOffset = static_cast<uint32_t>(table.Size());
    outLen = static_cast<uint32_t>(text.Size());
    for (size_t i = 0; i < text.Size(); ++i) {
        if (!table.TryPushBack(static_cast<uint8_t>(text.Data()[i]))) {
            return false;
        }
    }
    return table.TryPushBack(0u);
}

[[nodiscard]] size_t AlignUp4(size_t value) noexcept {
    return (value + 3u) & ~static_cast<size_t>(3u);
}

// DXC may emit odd-length signature parts (including ISG1). Only the NVSH
// payload offset is aligned. Read each DXBC field as individual bytes.
// Signature verification belongs to the locked offline dxil.dll validator.
[[nodiscard]] bool HasDxilProgram(Span<const uint8_t> payload, uint32_t partCount,
                                  rhi::ShaderStage stage) noexcept {
    constexpr uint32_t kDxil = 0x4c495844u;
    const uint8_t* raw = payload.Data();
    const uint8_t unsignedDigest[16]{};
    if (memcmp(raw + 4, unsignedDigest, sizeof(unsignedDigest)) == 0) {
        return false;
    }
    uint64_t cursor = 32u + 4ull * partCount;
    bool found = false;
    for (uint32_t i = 0; i < partCount; ++i) {
        const uint32_t offset = ReadLe32(raw + 32u + 4u * i);
        if (offset != cursor || cursor + 8u > payload.Size()) {
            return false;
        }
        const uint8_t* part = raw + offset;
        const uint32_t length = ReadLe32(part + 4);
        cursor += 8ull + length;
        if (cursor > payload.Size()) {
            return false;
        }
        if (ReadLe32(part) != kDxil) {
            continue;
        }
        if (found || length < 28u) {
            return false;
        }
        const uint8_t* program = part + 8;
        const uint32_t kind = stage == rhi::ShaderStage::Vertex ? 1u : (stage == rhi::ShaderStage::Fragment ? 0u : 5u);
        const uint32_t profile = ReadLe32(program);
        const uint32_t bitcodeOffset = ReadLe32(program + 16);
        const uint32_t bitcodeSize = ReadLe32(program + 20);
        const uint64_t bitcodeEnd = 8ull + bitcodeOffset + bitcodeSize;
        if ((profile >> 16u) != kind || (profile & 0xfff0u) != 0x60u ||
            ReadLe32(program + 4) * 4ull != length || ReadLe32(program + 8) != kDxil ||
            (ReadLe32(program + 12) >> 8u) != 1u || bitcodeOffset < 16u || bitcodeSize < 4u ||
            bitcodeEnd > length || length - bitcodeEnd > 3u ||
            ReadLe32(program + 8u + bitcodeOffset) != 0xdec04342u) {
            return false;
        }
        found = true;
    }
    return found && cursor == payload.Size();
}

} // namespace

bool IsSupportedShaderBackend(rhi::BackendType backend) noexcept {
    return IsSupportedNvshV1Backend(backend) || (CanRead(rhi::BackendType::Metal) && backend == rhi::BackendType::Metal);
}

bool IsSupportedNvshV1Backend(rhi::BackendType backend) noexcept {
    return CanRead(backend) && (backend == rhi::BackendType::Vulkan || backend == rhi::BackendType::WebGL2 ||
                                backend == rhi::BackendType::D3D12);
}

ShaderPayloadFormat ExpectedPayloadFormatForBackend(rhi::BackendType backend) noexcept {
    if (!CanRead(backend)) {
        return ShaderPayloadFormat::Unknown;
    }
    switch (backend) {
        case rhi::BackendType::Vulkan: return ShaderPayloadFormat::Spirv13;
        case rhi::BackendType::WebGL2: return ShaderPayloadFormat::GlslEs300;
        case rhi::BackendType::D3D12: return ShaderPayloadFormat::Dxil;
        case rhi::BackendType::Metal: return ShaderPayloadFormat::MetalLibrary;
        default: return ShaderPayloadFormat::Unknown;
    }
}

uint64_t ComputeCanonicalVariantHash64(StringView shaderId,
                                       StringView variantKey,
                                       StringView entryPoint,
                                       rhi::ShaderStage stage,
                                       rhi::BackendType targetBackend,
                                       ShaderPayloadFormat payloadFormat,
                                       ShaderSurfaceKind surfaceKind,
                                       const Digest32& layoutSha256,
                                       const Digest32& payloadSha256) noexcept {
    Sha256Hasher hasher;
    hasher.Update(StringView("NVSHVAR1"));
    auto mixBytes = [&](const void* data, size_t size) noexcept {
        uint8_t lenBuf[8]{};
        WriteLe64(lenBuf, static_cast<uint64_t>(size));
        hasher.Update(lenBuf, sizeof(lenBuf));
        if (size > 0 && data != nullptr) {
            hasher.Update(data, size);
        }
    };
    mixBytes(shaderId.Data(), shaderId.Size());
    mixBytes(variantKey.Data(), variantKey.Size());
    mixBytes(entryPoint.Data(), entryPoint.Size());

    uint8_t meta[8]{};
    WriteLe32(meta, static_cast<uint32_t>(stage));
    meta[4] = static_cast<uint8_t>(targetBackend);
    meta[5] = static_cast<uint8_t>(payloadFormat);
    meta[6] = static_cast<uint8_t>(surfaceKind);
    meta[7] = 1u; // canonical hash version 1
    hasher.Update(meta, sizeof(meta));
    hasher.Update(layoutSha256.bytes, kSha256Size);
    hasher.Update(payloadSha256.bytes, kSha256Size);

    const Digest32 digest = hasher.Finalize();
    const uint64_t h = ReadLe64(digest.bytes);
    return h == 0 ? 1u : h;
}

Result<void> ValidatePayloadForTarget(rhi::BackendType targetBackend,
                                      ShaderPayloadFormat payloadFormat,
                                      rhi::ShaderStage stage,
                                      Span<const uint8_t> payload,
                                      StringView entryPoint) noexcept {
    if (CanRead(rhi::BackendType::Metal) && targetBackend == rhi::BackendType::Metal) {
        if (payloadFormat != ShaderPayloadFormat::MetalLibrary || payload.IsEmpty() ||
            (stage != rhi::ShaderStage::Vertex && stage != rhi::ShaderStage::Fragment &&
             stage != rhi::ShaderStage::Compute) ||
            entryPoint.IsEmpty() || entryPoint.ContainsEmbeddedNul() || !entryPoint.CheckUtf8().IsValid()) {
            return Result<void>::Failure(MakeArtifactError(ErrorCode::IncompatibleContent, "invalid Metal library stage"));
        }
        return Result<void>::Success();
    }
    if (!IsSupportedNvshV1Backend(targetBackend)) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::UnsupportedPlatform, "unsupported NVSH v1 target backend", 1));
    }
    if (!IsValidPayloadFormat(payloadFormat)) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::IncompatibleContent, "unknown shader payload format", 2));
    }
    if (!IsValidStage(stage)) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::InvalidArgument, "invalid shader stage", 3));
    }
    if (entryPoint.IsEmpty() || entryPoint.Size() > kMaxEntryPointBytes || entryPoint.ContainsEmbeddedNul()) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::InvalidArgument, "invalid shader entry point", 4));
    }
    if (payload.IsEmpty()) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::IncompatibleContent, "empty shader payload", 5));
    }

    const ShaderPayloadFormat expectedFormat = ExpectedPayloadFormatForBackend(targetBackend);
    if (expectedFormat == ShaderPayloadFormat::Unknown || payloadFormat != expectedFormat) {
        return Result<void>::Failure(MakeArtifactError(
                ErrorCode::IncompatibleContent, "shader payload format does not match target backend", 6));
    }

    if (CanRead(rhi::BackendType::Vulkan) && payloadFormat == ShaderPayloadFormat::Spirv13) {
        if (payload.Size() < 20u || (payload.Size() % 4u) != 0u) {
            return Result<void>::Failure(
                    MakeArtifactError(ErrorCode::IncompatibleContent, "truncated or unaligned SPIR-V payload", 7));
        }
        const uint32_t magic = ReadLe32(payload.Data());
        if (magic != kSpirvMagic) {
            return Result<void>::Failure(
                    MakeArtifactError(ErrorCode::IncompatibleContent, "invalid SPIR-V magic word", 8));
        }
        const uint32_t spvVersion = ReadLe32(payload.Data() + 4u);
        if (spvVersion < kMinSpirvVersion || spvVersion > kMaxSpirvVersion || (spvVersion & 0xffu) != 0u) {
            return Result<void>::Failure(
                    MakeArtifactError(ErrorCode::VersionMismatch, "unsupported SPIR-V version", 9));
        }
        const uint32_t bound = ReadLe32(payload.Data() + 12u);
        const uint32_t schema = ReadLe32(payload.Data() + 16u);
        if (bound == 0u || schema != 0u) {
            return Result<void>::Failure(
                    MakeArtifactError(ErrorCode::IncompatibleContent, "malformed SPIR-V header fields", 10));
        }
        return Result<void>::Success();
    }

    if (CanRead(rhi::BackendType::D3D12) && payloadFormat == ShaderPayloadFormat::Dxil) {
        // DXIL lives in a DXBC container (minimum 32 bytes: magic + 16B digest + ver=1 + totalSize + partCount).
        // Real DXC / Slang signed DXBC containers are not always 4-byte multiples in byte length;
        // inter-payload alignment inside NVSH v1 is handled by AlignUp4(payloadOffset).
        if (payload.Size() < 32u) {
            return Result<void>::Failure(
                    MakeArtifactError(ErrorCode::IncompatibleContent, "truncated DXIL payload", 16));
        }
        const uint32_t magic = ReadLe32(payload.Data());
        if (magic != kDxbcMagic) {
            return Result<void>::Failure(
                    MakeArtifactError(ErrorCode::IncompatibleContent, "invalid DXBC magic word for DXIL payload", 17));
        }
        const uint32_t dxbcVersion = ReadLe32(payload.Data() + 20u);
        const uint32_t declaredSize = ReadLe32(payload.Data() + 24u);
        const uint32_t partCount = ReadLe32(payload.Data() + 28u);
        const size_t maxParts = (payload.Size() - 32u) / 4u;
        if (dxbcVersion != 1u || declaredSize != payload.Size() || partCount == 0u ||
            static_cast<size_t>(partCount) > maxParts) {
            return Result<void>::Failure(
                    MakeArtifactError(ErrorCode::IncompatibleContent, "malformed DXBC container header fields", 18));
        }
        if (!HasDxilProgram(payload, partCount, stage)) {
            return Result<void>::Failure(
                    MakeArtifactError(ErrorCode::IncompatibleContent, "missing or malformed DXIL stage program", 19));
        }
        return Result<void>::Success();
    }

    // GLSL ES 3.00 (WebGL2 Tier 0)
    if (stage == rhi::ShaderStage::Compute) {
        return Result<void>::Failure(MakeArtifactError(
                ErrorCode::UnsupportedPlatform, "WebGL2 GLSL ES 3.00 does not support compute shaders", 11));
    }
    // Reject accidental SPIR-V binary bytes labeled as GLSL ES 3.00.
    if (payload.Size() >= 4u && ReadLe32(payload.Data()) == kSpirvMagic) {
        return Result<void>::Failure(MakeArtifactError(
                ErrorCode::IncompatibleContent, "SPIR-V binary payload fed as GLSL ES 3.00", 12));
    }
    const StringView glsl(reinterpret_cast<const char*>(payload.Data()), payload.Size());
    if (glsl.ContainsEmbeddedNul()) {
        return Result<void>::Failure(
                MakeArtifactError(ErrorCode::InvalidEncoding, "embedded NUL byte in GLSL ES 3.00 source", 13));
    }
    if (!StartsWith(glsl, StringView("#version 300 es"))) {
        return Result<void>::Failure(
                MakeArtifactError(ErrorCode::IncompatibleContent, "GLSL ES 3.00 source missing #version 300 es header", 14));
    }
    if (HasForbiddenGlslEs300Directive(glsl)) {
        return Result<void>::Failure(MakeArtifactError(
                ErrorCode::IncompatibleContent, "GLSL ES 3.00 source contains forbidden layout(binding) or #extension", 15));
    }
    return Result<void>::Success();
}

Result<void> SerializeShaderBundle(AllocatorContext allocator,
                                   rhi::BackendType bundleBackend,
                                   Span<const ShaderVariantInput> variants,
                                   Array<uint8_t>& outBytes) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::InvalidArgument, "invalid allocator", 1));
    }
    if (!IsValidBundleHeaderBackend(bundleBackend, true)) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::UnsupportedPlatform, "invalid bundle backend", 2));
    }
    if (variants.Size() > kMaxBundleVariants) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::OutOfCapacity, "too many variants in bundle", 3));
    }

    Array<uint8_t> stringTable(allocator);
    struct WireEntryMeta {
        uint32_t shaderIdOff = 0;
        uint32_t shaderIdLen = 0;
        uint32_t variantKeyOff = 0;
        uint32_t variantKeyLen = 0;
        uint32_t entryPointOff = 0;
        uint32_t entryPointLen = 0;
        uint32_t uniformStart = 0;
        uint32_t uniformLen = 0;
        uint32_t samplerStart = 0;
        uint32_t samplerLen = 0;
        uint32_t payloadRelOff = 0;
        uint64_t variantHash64 = 0;
        Digest32 payloadSha256{};
    };
    struct WireUniformMeta {
        uint32_t group = 0;
        uint32_t binding = 0;
        uint32_t uniformBlockIndex = 0;
        uint32_t nameOff = 0;
        uint32_t nameLen = 0;
    };
    struct WireSamplerMeta {
        uint32_t imageGroup = 0;
        uint32_t imageBinding = 0;
        uint32_t samplerGroup = 0;
        uint32_t samplerBinding = 0;
        uint32_t textureUnit = 0;
        uint32_t nameOff = 0;
        uint32_t nameLen = 0;
    };

    Array<WireEntryMeta> entryMetas(allocator);
    Array<WireUniformMeta> uniformMetas(allocator);
    Array<WireSamplerMeta> samplerMetas(allocator);
    if (!entryMetas.Reserve(variants.Size())) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::OutOfMemory, "entry meta allocation failed", 4));
    }

    size_t payloadCursor = 0;
    for (size_t i = 0; i < variants.Size(); ++i) {
        const ShaderVariantInput& in = variants[i];
        if (in.targetBackend == rhi::BackendType::Metal || in.payloadFormat == ShaderPayloadFormat::MetalLibrary) {
            return Result<void>::Failure(MakeArtifactError(ErrorCode::UnsupportedPlatform, "Metal requires NVSH v2"));
        }
        WireEntryMeta meta{};
        if (!AppendString(stringTable, in.shaderId, meta.shaderIdOff, meta.shaderIdLen) ||
            !AppendString(stringTable, in.variantKey, meta.variantKeyOff, meta.variantKeyLen) ||
            !AppendString(stringTable, in.entryPoint, meta.entryPointOff, meta.entryPointLen)) {
            return Result<void>::Failure(MakeArtifactError(ErrorCode::OutOfMemory, "string table append failed", static_cast<uint32_t>(i + 1)));
        }

        meta.uniformStart = static_cast<uint32_t>(uniformMetas.Size());
        meta.uniformLen = static_cast<uint32_t>(in.uniformBlocks.Size());
        if (!GrowForPush(uniformMetas, in.uniformBlocks.Size())) {
            return Result<void>::Failure(MakeArtifactError(ErrorCode::OutOfMemory, "uniform remap reserve failed", static_cast<uint32_t>(i + 1)));
        }
        for (size_t j = 0; j < in.uniformBlocks.Size(); ++j) {
            const UniformBlockRemap& u = in.uniformBlocks[j];
            WireUniformMeta wm{};
            wm.group = u.group;
            wm.binding = u.binding;
            wm.uniformBlockIndex = u.uniformBlockIndex;
            if (!AppendString(stringTable, u.blockName, wm.nameOff, wm.nameLen) || !uniformMetas.TryPushBack(wm)) {
                return Result<void>::Failure(MakeArtifactError(ErrorCode::OutOfMemory, "uniform remap append failed", static_cast<uint32_t>(i + 1)));
            }
        }

        meta.samplerStart = static_cast<uint32_t>(samplerMetas.Size());
        meta.samplerLen = static_cast<uint32_t>(in.combinedSamplers.Size());
        if (!GrowForPush(samplerMetas, in.combinedSamplers.Size())) {
            return Result<void>::Failure(MakeArtifactError(ErrorCode::OutOfMemory, "sampler remap reserve failed", static_cast<uint32_t>(i + 1)));
        }
        for (size_t j = 0; j < in.combinedSamplers.Size(); ++j) {
            const CombinedSamplerRemap& s = in.combinedSamplers[j];
            WireSamplerMeta sm{};
            sm.imageGroup = s.imageGroup;
            sm.imageBinding = s.imageBinding;
            sm.samplerGroup = s.samplerGroup;
            sm.samplerBinding = s.samplerBinding;
            sm.textureUnit = s.textureUnit;
            if (!AppendString(stringTable, s.uniformName, sm.nameOff, sm.nameLen) || !samplerMetas.TryPushBack(sm)) {
                return Result<void>::Failure(MakeArtifactError(ErrorCode::OutOfMemory, "sampler remap append failed", static_cast<uint32_t>(i + 1)));
            }
        }

        payloadCursor = AlignUp4(payloadCursor);
        if (payloadCursor > UINT32_MAX || in.payload.Size() > UINT32_MAX - payloadCursor) {
            return Result<void>::Failure(MakeArtifactError(ErrorCode::SizeOverflow, "payload region overflow", static_cast<uint32_t>(i + 1)));
        }
        meta.payloadRelOff = static_cast<uint32_t>(payloadCursor);
        payloadCursor += in.payload.Size();

        meta.payloadSha256 = in.payloadSha256.IsZero() ? ComputeSha256(in.payload) : in.payloadSha256;
        meta.variantHash64 = ComputeCanonicalVariantHash64(
                in.shaderId, in.variantKey, in.entryPoint, in.stage, in.targetBackend, in.payloadFormat,
                in.surfaceKind, in.layoutSha256, meta.payloadSha256);
        if (!entryMetas.TryPushBack(meta)) {
            return Result<void>::Failure(MakeArtifactError(ErrorCode::OutOfMemory, "entry meta push failed", static_cast<uint32_t>(i + 1)));
        }
    }

    const size_t entryTableOffset = kShaderBundleHeaderSize;
    size_t entryTableBytes = 0;
    size_t uniformTableBytes = 0;
    size_t samplerTableBytes = 0;
    if (!CheckByteSize(variants.Size(), kShaderEntryWireSize, entryTableBytes) ||
        !CheckByteSize(uniformMetas.Size(), kUniformBlockRemapWireSize, uniformTableBytes) ||
        !CheckByteSize(samplerMetas.Size(), kCombinedSamplerRemapWireSize, samplerTableBytes)) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::SizeOverflow, "table size overflow", 5));
    }

    size_t uniformTableOffset = 0;
    size_t samplerTableOffset = 0;
    size_t stringTableOffset = 0;
    size_t payloadRegionOffset = 0;
    size_t totalSize = 0;
    if (!CheckAddSize(entryTableOffset, entryTableBytes, uniformTableOffset) ||
        !CheckAddSize(uniformTableOffset, uniformTableBytes, samplerTableOffset) ||
        !CheckAddSize(samplerTableOffset, samplerTableBytes, stringTableOffset) ||
        !CheckAddSize(stringTableOffset, stringTable.Size(), payloadRegionOffset)) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::SizeOverflow, "offset overflow", 6));
    }
    payloadRegionOffset = AlignUp4(payloadRegionOffset);
    if (!CheckAddSize(payloadRegionOffset, payloadCursor, totalSize) || totalSize > kMaxBundleBytes ||
        totalSize > UINT32_MAX) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::OutOfCapacity, "bundle exceeds maximum size", 7));
    }

    Array<uint8_t> buffer(allocator);
    if (!buffer.Reserve(totalSize)) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::OutOfMemory, "bundle buffer allocation failed", 8));
    }
    for (size_t z = 0; z < totalSize; ++z) {
        (void)buffer.TryPushBack(0u);
    }
    uint8_t* dst = buffer.Data();

    // Header
    WriteLe32(dst + 0u, kShaderBundleMagic);
    WriteLe16(dst + 4u, kShaderBundleVersion);
    WriteLe16(dst + 6u, 0u);
    WriteLe32(dst + 8u, kShaderBundleHeaderSize);
    dst[12u] = static_cast<uint8_t>(bundleBackend);
    WriteLe32(dst + 16u, static_cast<uint32_t>(totalSize));
    WriteLe32(dst + 20u, static_cast<uint32_t>(variants.Size()));
    WriteLe32(dst + 24u, static_cast<uint32_t>(entryTableOffset));
    WriteLe32(dst + 28u, static_cast<uint32_t>(uniformMetas.Size()));
    WriteLe32(dst + 32u, static_cast<uint32_t>(uniformTableOffset));
    WriteLe32(dst + 36u, static_cast<uint32_t>(samplerMetas.Size()));
    WriteLe32(dst + 40u, static_cast<uint32_t>(samplerTableOffset));
    WriteLe32(dst + 44u, static_cast<uint32_t>(stringTableOffset));
    WriteLe32(dst + 48u, static_cast<uint32_t>(stringTable.Size()));
    WriteLe32(dst + 52u, static_cast<uint32_t>(payloadRegionOffset));

    // Entries
    for (size_t i = 0; i < variants.Size(); ++i) {
        const ShaderVariantInput& in = variants[i];
        const WireEntryMeta& meta = *entryMetas.TryGet(i);
        uint8_t* e = dst + entryTableOffset + i * kShaderEntryWireSize;
        WriteLe32(e + 0u, meta.shaderIdOff);
        WriteLe32(e + 4u, meta.shaderIdLen);
        WriteLe32(e + 8u, meta.variantKeyOff);
        WriteLe32(e + 12u, meta.variantKeyLen);
        WriteLe32(e + 16u, meta.entryPointOff);
        WriteLe32(e + 20u, meta.entryPointLen);
        WriteLe32(e + 24u, static_cast<uint32_t>(in.stage));
        e[28u] = static_cast<uint8_t>(in.targetBackend);
        e[29u] = static_cast<uint8_t>(in.payloadFormat);
        e[30u] = static_cast<uint8_t>(in.surfaceKind);
        e[31u] = 0u;
        ShaderEntryFlags flags = ShaderEntryFlags::None;
        if (in.compiled) {
            flags = flags | ShaderEntryFlags::Compiled;
        }
        if (in.fixupClipspace) {
            flags = flags | ShaderEntryFlags::FixupClipspace;
        }
        if (in.flipVertY) {
            flags = flags | ShaderEntryFlags::FlipVertY;
        }
        WriteLe32(e + 32u, static_cast<uint32_t>(flags));
        WriteLe16(e + 36u, in.samplerSlotCount);
        WriteLe16(e + 38u, in.uniformBlockCount);
        WriteLe16(e + 40u, in.vertexAttributeCount);
        WriteLe16(e + 42u, 0u);
        const uint32_t absPayloadOff = static_cast<uint32_t>(payloadRegionOffset + meta.payloadRelOff);
        WriteLe32(e + 44u, absPayloadOff);
        WriteLe32(e + 48u, static_cast<uint32_t>(in.payload.Size()));
        WriteLe32(e + 52u, meta.uniformStart);
        WriteLe32(e + 56u, meta.uniformLen);
        WriteLe32(e + 60u, meta.samplerStart);
        WriteLe32(e + 64u, meta.samplerLen);
        WriteLe32(e + 68u, 0u);
        WriteLe64(e + 72u, meta.variantHash64);
        memcpy(e + 80u, meta.payloadSha256.bytes, kSha256Size);
        memcpy(e + 112u, in.reflectionSha256.bytes, kSha256Size);
        memcpy(e + 144u, in.layoutSha256.bytes, kSha256Size);

        if (!in.payload.IsEmpty()) {
            memcpy(dst + absPayloadOff, in.payload.Data(), in.payload.Size());
        }
    }

    // Uniform remaps
    for (size_t i = 0; i < uniformMetas.Size(); ++i) {
        const WireUniformMeta& wm = *uniformMetas.TryGet(i);
        uint8_t* u = dst + uniformTableOffset + i * kUniformBlockRemapWireSize;
        WriteLe32(u + 0u, wm.group);
        WriteLe32(u + 4u, wm.binding);
        WriteLe32(u + 8u, wm.uniformBlockIndex);
        WriteLe32(u + 12u, wm.nameOff);
        WriteLe32(u + 16u, wm.nameLen);
    }

    // Sampler remaps
    for (size_t i = 0; i < samplerMetas.Size(); ++i) {
        const WireSamplerMeta& sm = *samplerMetas.TryGet(i);
        uint8_t* s = dst + samplerTableOffset + i * kCombinedSamplerRemapWireSize;
        WriteLe32(s + 0u, sm.imageGroup);
        WriteLe32(s + 4u, sm.imageBinding);
        WriteLe32(s + 8u, sm.samplerGroup);
        WriteLe32(s + 12u, sm.samplerBinding);
        WriteLe32(s + 16u, sm.textureUnit);
        WriteLe32(s + 20u, sm.nameOff);
        WriteLe32(s + 24u, sm.nameLen);
    }

    // String table
    if (!stringTable.IsEmpty()) {
        memcpy(dst + stringTableOffset, stringTable.Data(), stringTable.Size());
    }

    // Whole-bundle SHA-256 checksum
    const Digest32 checksum = ComputeBundleSha256(Span<const uint8_t>(dst, totalSize));
    memcpy(dst + kBundleChecksumOffset, checksum.bytes, kSha256Size);

    outBytes = std::move(buffer);
    return Result<void>::Success();
}

ShaderArtifactBundle::ShaderArtifactBundle(ShaderArtifactBundle&& other) noexcept
    : m_allocator(other.m_allocator),
      m_rawBuffer(other.m_rawBuffer),
      m_rawSize(other.m_rawSize),
      m_bundleBackend(other.m_bundleBackend),
      m_bundleSha256(other.m_bundleSha256),
      m_entries(std::move(other.m_entries)),
      m_order(std::move(other.m_order)),
      m_uniformBlocks(std::move(other.m_uniformBlocks)),
      m_combinedSamplers(std::move(other.m_combinedSamplers)),
      m_metalBindings(std::move(other.m_metalBindings)),
      m_metalKeys(std::move(other.m_metalKeys)),
      m_metalLibraryCount(other.m_metalLibraryCount),
      m_loaded(other.m_loaded) {
    other.m_metalLibraryCount = 0;
    other.m_rawBuffer = nullptr;
    other.m_rawSize = 0;
    other.m_bundleBackend = rhi::BackendType::Auto;
    other.m_bundleSha256 = Digest32{};
    other.m_loaded = false;
}

ShaderArtifactBundle& ShaderArtifactBundle::operator=(ShaderArtifactBundle&& other) noexcept {
    if (this != &other) {
        Reset();
        m_allocator = other.m_allocator;
        m_rawBuffer = other.m_rawBuffer;
        m_rawSize = other.m_rawSize;
        m_bundleBackend = other.m_bundleBackend;
        m_bundleSha256 = other.m_bundleSha256;
        m_entries = std::move(other.m_entries);
        m_order = std::move(other.m_order);
        m_uniformBlocks = std::move(other.m_uniformBlocks);
        m_combinedSamplers = std::move(other.m_combinedSamplers);
        m_metalBindings = std::move(other.m_metalBindings);
        m_metalKeys = std::move(other.m_metalKeys);
        m_metalLibraryCount = other.m_metalLibraryCount;
        other.m_metalLibraryCount = 0;
        m_loaded = other.m_loaded;
        other.m_rawBuffer = nullptr;
        other.m_rawSize = 0;
        other.m_bundleBackend = rhi::BackendType::Auto;
        other.m_bundleSha256 = Digest32{};
        other.m_loaded = false;
    }
    return *this;
}

void ShaderArtifactBundle::Reset() noexcept {
    m_order.Reset();
    m_entries.Reset();
    m_uniformBlocks.Reset();
    m_combinedSamplers.Reset();
    m_metalBindings.Reset();
    m_metalKeys.Reset();
    m_metalLibraryCount = 0;
    if (m_rawBuffer != nullptr && m_allocator.IsValid()) {
        (void)m_allocator.DeallocateRaw(m_rawBuffer, m_rawSize, kBundleRawAlignment);
    }
    m_rawBuffer = nullptr;
    m_rawSize = 0;
    m_bundleBackend = rhi::BackendType::Auto;
    m_bundleSha256 = Digest32{};
    m_loaded = false;
}

#include "shader/shader_metal_v2.inc"

Result<void> ShaderArtifactBundle::LoadFromBytes(AllocatorContext allocator,
                                                 Span<const uint8_t> bytes,
                                                 const BundleLoadOptions& options) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::InvalidArgument, "invalid allocator", 1));
    }
    if (bytes.Size() < 8u || !bytes.Data()) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::IncompatibleContent, "truncated shader bundle header", 2));
    }
    if (bytes.Size() > kMaxBundleBytes) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::OutOfCapacity, "shader bundle exceeds maximum size", 3));
    }

    const uint8_t* src = bytes.Data();
    const uint32_t magic = ReadLe32(src + 0u);
    if (magic != kShaderBundleMagic) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::IncompatibleContent, "invalid NVSH bundle magic", 4));
    }
    const uint16_t version = ReadLe16(src + 4u);
    const bool metal = CanRead(rhi::BackendType::Metal) && options.expectedBackend == rhi::BackendType::Metal;
    if (version != (metal ? kMetalBundleVersion : kShaderBundleVersion) || ReadLe16(src + 6u) != 0u) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::VersionMismatch, "unsupported NVSH bundle version", 5));
    }
    if (bytes.Size() < kShaderBundleHeaderSize) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::IncompatibleContent, "truncated shader bundle header", 2));
    }
    const uint32_t headerSize = ReadLe32(src + 8u);
    if (headerSize != kShaderBundleHeaderSize) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::IncompatibleContent, "invalid NVSH header size", 6));
    }
    const auto bundleBackend = static_cast<rhi::BackendType>(src[12u]);
    if (options.expectedBackend != rhi::BackendType::Auto && bundleBackend != options.expectedBackend) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::UnsupportedPlatform, "unexpected NVSH backend", 7));
    }
    if (!metal && !IsValidBundleHeaderBackend(bundleBackend, options.allowLegacyAutoBackend)) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::UnsupportedPlatform, "invalid bundle backend type", 7));
    }
    const uint32_t totalSize = ReadLe32(src + 16u);
    if (totalSize != bytes.Size()) {
        return Result<void>::Failure(
                MakeArtifactError(ErrorCode::IncompatibleContent, "bundle size does not match header totalSize", 8));
    }

    if (metal) {
        return LoadMetalV2(allocator, bytes, options);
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
    if (CanRead(rhi::BackendType::D3D12) && bundleBackend == rhi::BackendType::D3D12 &&
        (variantCount == 0u || uniformRemapCount != 0u || samplerRemapCount != 0u)) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::IncompatibleContent, "invalid DXIL tables"));
    }

    if (variantCount > kMaxBundleVariants || uniformRemapCount > kMaxBundleRemaps ||
        samplerRemapCount > kMaxBundleRemaps) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::OutOfCapacity, "bundle table counts exceed limits", 9));
    }

    size_t entryTableBytes = 0;
    size_t uniformTableBytes = 0;
    size_t samplerTableBytes = 0;
    if (!CheckByteSize(variantCount, kShaderEntryWireSize, entryTableBytes) ||
        !CheckByteSize(uniformRemapCount, kUniformBlockRemapWireSize, uniformTableBytes) ||
        !CheckByteSize(samplerRemapCount, kCombinedSamplerRemapWireSize, samplerTableBytes)) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::SizeOverflow, "bundle table byte size overflow", 10));
    }

    if (entryTableOffset < kShaderBundleHeaderSize || !CheckRange(bytes.Size(), entryTableOffset, entryTableBytes) ||
        !CheckRange(bytes.Size(), uniformRemapOffset, uniformTableBytes) ||
        !CheckRange(bytes.Size(), samplerRemapOffset, samplerTableBytes) ||
        !CheckRange(bytes.Size(), stringTableOffset, stringTableSize) ||
        payloadRegionOffset > bytes.Size()) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::IncompatibleContent, "bundle section out of bounds", 11));
    }

    Digest32 storedBundleSha{};
    memcpy(storedBundleSha.bytes, src + kBundleChecksumOffset, kSha256Size);
    if (options.verifyChecksums) {
        const Digest32 computedBundleSha = ComputeBundleSha256(bytes);
        if (!storedBundleSha.Equals(computedBundleSha)) {
            return Result<void>::Failure(
                    MakeArtifactError(ErrorCode::IncompatibleContent, "bundle SHA-256 checksum mismatch", 12));
        }
    }

    // Stage into temporary bundle so any error leaves *this untouched (atomic load).
    ShaderArtifactBundle staged;
    staged.m_allocator = allocator;
    staged.m_bundleBackend = bundleBackend;
    staged.m_bundleSha256 = storedBundleSha;
    staged.m_entries = Array<ShaderVariantArtifact>(allocator);
    staged.m_uniformBlocks = Array<UniformBlockRemap>(allocator);
    staged.m_combinedSamplers = Array<CombinedSamplerRemap>(allocator);

    void* rawMem = allocator.AllocateRaw(bytes.Size(), kBundleRawAlignment);
    if (rawMem == nullptr) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::OutOfMemory, "bundle raw buffer allocation failed", 13));
    }
    staged.m_rawBuffer = static_cast<uint8_t*>(rawMem);
    staged.m_rawSize = bytes.Size();
    memcpy(staged.m_rawBuffer, bytes.Data(), bytes.Size());

    if (!staged.m_entries.Reserve(variantCount) || !staged.m_uniformBlocks.Reserve(uniformRemapCount) ||
        !staged.m_combinedSamplers.Reserve(samplerRemapCount)) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::OutOfMemory, "bundle table allocation failed", 14));
    }

    const uint8_t* raw = staged.m_rawBuffer;

    // Parse uniform block remaps
    for (uint32_t i = 0; i < uniformRemapCount; ++i) {
        const uint8_t* u = raw + uniformRemapOffset + static_cast<size_t>(i) * kUniformBlockRemapWireSize;
        UniformBlockRemap item{};
        item.group = ReadLe32(u + 0u);
        item.binding = ReadLe32(u + 4u);
        item.uniformBlockIndex = ReadLe32(u + 8u);
        const Result<StringView> nameRes =
                ReadStringRef(raw, stringTableOffset, stringTableSize, ReadLe32(u + 12u), ReadLe32(u + 16u), false, i + 1u);
        if (nameRes.IsErr()) {
            return Result<void>::Failure(nameRes.GetError());
        }
        item.blockName = nameRes.Value();
        (void)staged.m_uniformBlocks.TryPushBack(item);
    }

    // Parse combined sampler remaps
    for (uint32_t i = 0; i < samplerRemapCount; ++i) {
        const uint8_t* s = raw + samplerRemapOffset + static_cast<size_t>(i) * kCombinedSamplerRemapWireSize;
        CombinedSamplerRemap item{};
        item.imageGroup = ReadLe32(s + 0u);
        item.imageBinding = ReadLe32(s + 4u);
        item.samplerGroup = ReadLe32(s + 8u);
        item.samplerBinding = ReadLe32(s + 12u);
        item.textureUnit = ReadLe32(s + 16u);
        const Result<StringView> nameRes =
                ReadStringRef(raw, stringTableOffset, stringTableSize, ReadLe32(s + 20u), ReadLe32(s + 24u), false, i + 1u);
        if (nameRes.IsErr()) {
            return Result<void>::Failure(nameRes.GetError());
        }
        item.uniformName = nameRes.Value();
        (void)staged.m_combinedSamplers.TryPushBack(item);
    }

    // Parse & verify each variant entry
    for (uint32_t i = 0; i < variantCount; ++i) {
        const uint8_t* e = raw + entryTableOffset + static_cast<size_t>(i) * kShaderEntryWireSize;
        const uint32_t pos = i + 1u;

        const Result<StringView> shaderIdRes =
                ReadStringRef(raw, stringTableOffset, stringTableSize, ReadLe32(e + 0u), ReadLe32(e + 4u), false, pos);
        if (shaderIdRes.IsErr()) {
            return Result<void>::Failure(shaderIdRes.GetError());
        }
        const Result<StringView> variantKeyRes =
                ReadStringRef(raw, stringTableOffset, stringTableSize, ReadLe32(e + 8u), ReadLe32(e + 12u), false, pos);
        if (variantKeyRes.IsErr()) {
            return Result<void>::Failure(variantKeyRes.GetError());
        }
        const Result<StringView> entryPointRes =
                ReadStringRef(raw, stringTableOffset, stringTableSize, ReadLe32(e + 16u), ReadLe32(e + 20u), false, pos);
        if (entryPointRes.IsErr()) {
            return Result<void>::Failure(entryPointRes.GetError());
        }

        ShaderVariantArtifact art{};
        art.shaderId = shaderIdRes.Value();
        art.variantKey = variantKeyRes.Value();
        art.entryPoint = entryPointRes.Value();
        art.stage = static_cast<rhi::ShaderStage>(ReadLe32(e + 24u));
        art.targetBackend = static_cast<rhi::BackendType>(e[28u]);
        art.payloadFormat = static_cast<ShaderPayloadFormat>(e[29u]);
        art.surfaceKind = static_cast<ShaderSurfaceKind>(e[30u]);

        if (!IsValidStage(art.stage)) {
            return Result<void>::Failure(MakeArtifactError(ErrorCode::InvalidArgument, "invalid variant shader stage", pos));
        }
        if (!IsSupportedNvshV1Backend(art.targetBackend)) {
            return Result<void>::Failure(MakeArtifactError(ErrorCode::UnsupportedPlatform, "invalid variant target backend for NVSH v1", pos));
        }
        if (bundleBackend != rhi::BackendType::Auto && art.targetBackend != bundleBackend) {
            return Result<void>::Failure(
                    MakeArtifactError(ErrorCode::IncompatibleContent, "variant backend disagrees with single-backend bundle", pos));
        }
        if (!IsValidPayloadFormat(art.payloadFormat) || !IsValidSurfaceKind(art.surfaceKind)) {
            return Result<void>::Failure(MakeArtifactError(ErrorCode::IncompatibleContent, "invalid format or surface kind", pos));
        }

        const auto flags = static_cast<ShaderEntryFlags>(ReadLe32(e + 32u));
        art.compiled = HasEntryFlag(flags, ShaderEntryFlags::Compiled);
        art.fixupClipspace = HasEntryFlag(flags, ShaderEntryFlags::FixupClipspace);
        art.flipVertY = HasEntryFlag(flags, ShaderEntryFlags::FlipVertY);
        if (art.stage == rhi::ShaderStage::Compute &&
            (art.surfaceKind != ShaderSurfaceKind::Direct || art.fixupClipspace || art.flipVertY)) {
            return Result<void>::Failure(MakeArtifactError(ErrorCode::IncompatibleContent, "invalid compute stage orientation or flags", pos));
        }
        if (CanRead(rhi::BackendType::D3D12) && art.targetBackend == rhi::BackendType::D3D12 &&
            (art.payloadFormat != ShaderPayloadFormat::Dxil || art.fixupClipspace || art.flipVertY ||
             (art.stage != rhi::ShaderStage::Vertex && art.surfaceKind != ShaderSurfaceKind::Direct))) {
            return Result<void>::Failure(MakeArtifactError(ErrorCode::IncompatibleContent, "invalid DXIL stage flags", pos));
        }
        art.samplerSlotCount = ReadLe16(e + 36u);
        art.uniformBlockCount = ReadLe16(e + 38u);
        art.vertexAttributeCount = ReadLe16(e + 40u);

        if (!art.compiled && options.rejectUncompiled) {
            return Result<void>::Failure(MakeArtifactError(ErrorCode::CompileFailed, "uncompiled shader variant in bundle", pos));
        }

        const uint32_t payloadOffset = ReadLe32(e + 44u);
        const uint32_t payloadSize = ReadLe32(e + 48u);
        if (payloadOffset < payloadRegionOffset || !CheckRange(staged.m_rawSize, payloadOffset, payloadSize)) {
            return Result<void>::Failure(
                    MakeArtifactError(ErrorCode::IncompatibleContent, "variant payload out of bounds", pos));
        }
        if ((art.payloadFormat == ShaderPayloadFormat::Spirv13 || art.payloadFormat == ShaderPayloadFormat::Dxil) &&
            (payloadOffset % 4u) != 0u) {
            return Result<void>::Failure(
                    MakeArtifactError(ErrorCode::InvalidAlignment, "binary shader payload offset is not 4-byte aligned", pos));
        }
        art.payload = Span<const uint8_t>(raw + payloadOffset, payloadSize);

        const uint32_t uniformStart = ReadLe32(e + 52u);
        const uint32_t uniformLen = ReadLe32(e + 56u);
        const uint32_t samplerStart = ReadLe32(e + 60u);
        const uint32_t samplerLen = ReadLe32(e + 64u);
        if (art.targetBackend != rhi::BackendType::WebGL2 && (uniformLen != 0u || samplerLen != 0u)) {
            return Result<void>::Failure(MakeArtifactError(
                    ErrorCode::IncompatibleContent, "non-WebGL2 NVSH v1 variant must not carry ESSL remap tables", pos));
        }
        if (!CheckRange(staged.m_uniformBlocks.Size(), uniformStart, uniformLen) ||
            !CheckRange(staged.m_combinedSamplers.Size(), samplerStart, samplerLen)) {
            return Result<void>::Failure(
                    MakeArtifactError(ErrorCode::IncompatibleContent, "variant remap slice out of bounds", pos));
        }
        art.uniformBlocks = Span<const UniformBlockRemap>(
                uniformLen > 0 ? staged.m_uniformBlocks.Data() + uniformStart : nullptr, uniformLen);
        art.combinedSamplers = Span<const CombinedSamplerRemap>(
                samplerLen > 0 ? staged.m_combinedSamplers.Data() + samplerStart : nullptr, samplerLen);
        if (art.targetBackend == rhi::BackendType::WebGL2) {
            if (uniformLen != static_cast<uint32_t>(art.uniformBlockCount) ||
                samplerLen != static_cast<uint32_t>(art.samplerSlotCount)) {
                return Result<void>::Failure(MakeArtifactError(
                        ErrorCode::IncompatibleContent, "WebGL2 NVSH v1 remap table length disagrees with entry count", pos));
            }
            for (size_t ui = 0; ui < art.uniformBlocks.Size(); ++ui) {
                const UniformBlockRemap& u = art.uniformBlocks[ui];
                if (u.group >= rhi::kDefaultMaxBindGroups || u.binding >= rhi::kDefaultMaxBindingsPerBindGroup) {
                    return Result<void>::Failure(MakeArtifactError(
                            ErrorCode::IncompatibleContent, "NVSH v1 uniform block remap group or binding out of range", pos));
                }
                for (size_t uk = 0; uk < ui; ++uk) {
                    const UniformBlockRemap& prev = art.uniformBlocks[uk];
                    if ((prev.group == u.group && prev.binding == u.binding) ||
                        prev.uniformBlockIndex == u.uniformBlockIndex ||
                        prev.blockName == u.blockName) {
                        return Result<void>::Failure(MakeArtifactError(
                                ErrorCode::IncompatibleContent, "duplicate NVSH v1 uniform block remap entry or name", pos));
                    }
                }
            }
            for (size_t si = 0; si < art.combinedSamplers.Size(); ++si) {
                const CombinedSamplerRemap& s = art.combinedSamplers[si];
                if (s.imageGroup >= rhi::kDefaultMaxBindGroups ||
                    s.imageBinding >= rhi::kDefaultMaxBindingsPerBindGroup ||
                    s.samplerGroup >= rhi::kDefaultMaxBindGroups ||
                    s.samplerBinding >= rhi::kDefaultMaxBindingsPerBindGroup) {
                    return Result<void>::Failure(MakeArtifactError(
                            ErrorCode::IncompatibleContent, "NVSH v1 combined sampler remap group or binding out of range", pos));
                }
                for (size_t sk = 0; sk < si; ++sk) {
                    const CombinedSamplerRemap& prev = art.combinedSamplers[sk];
                    if (prev.textureUnit == s.textureUnit ||
                        (prev.imageGroup == s.imageGroup && prev.imageBinding == s.imageBinding &&
                         prev.samplerGroup == s.samplerGroup && prev.samplerBinding == s.samplerBinding) ||
                        prev.uniformName == s.uniformName) {
                        return Result<void>::Failure(MakeArtifactError(
                                ErrorCode::IncompatibleContent, "duplicate NVSH v1 combined sampler remap unit, pair, or name", pos));
                    }
                }
                for (size_t ui = 0; ui < art.uniformBlocks.Size(); ++ui) {
                    if (art.uniformBlocks[ui].blockName == s.uniformName) {
                        return Result<void>::Failure(MakeArtifactError(
                                ErrorCode::IncompatibleContent, "NVSH v1 combined sampler name collides with uniform block name", pos));
                    }
                }
            }
        }

        art.variantHash64 = ReadLe64(e + 72u);
        memcpy(art.payloadSha256.bytes, e + 80u, kSha256Size);
        memcpy(art.reflectionSha256.bytes, e + 112u, kSha256Size);
        memcpy(art.layoutSha256.bytes, e + 144u, kSha256Size);

        if (art.compiled) {
            if (options.verifyChecksums) {
                if (art.payloadSha256.IsZero()) {
                    return Result<void>::Failure(
                            MakeArtifactError(ErrorCode::IncompatibleContent, "missing payload SHA-256 digest", pos));
                }
                const Digest32 actualPayloadSha = ComputeSha256(art.payload);
                if (!actualPayloadSha.Equals(art.payloadSha256)) {
                    return Result<void>::Failure(
                            MakeArtifactError(ErrorCode::IncompatibleContent, "variant payload SHA-256 mismatch", pos));
                }
            }
            const uint64_t expectedHash = ComputeCanonicalVariantHash64(
                    art.shaderId, art.variantKey, art.entryPoint, art.stage, art.targetBackend,
                    art.payloadFormat, art.surfaceKind, art.layoutSha256, art.payloadSha256);
            if (art.variantHash64 != expectedHash) {
                return Result<void>::Failure(
                        MakeArtifactError(ErrorCode::IncompatibleContent, "variant canonical hash mismatch", pos));
            }
            if (options.validatePayloads) {
                const Result<void> valid = ValidatePayloadForTarget(
                        art.targetBackend, art.payloadFormat, art.stage, art.payload, art.entryPoint);
                if (valid.IsErr()) {
                    return valid;
                }
            }
        }

        (void)staged.m_entries.TryPushBack(art);
    }

    staged.m_order = Array<uint32_t>(allocator);
    if (!staged.m_order.Reserve(variantCount)) {
        return Result<void>::Failure(MakeArtifactError(ErrorCode::OutOfMemory, "bundle index allocation failed"));
    }
    for (uint32_t i = 0; i < variantCount; ++i) {
        (void)staged.m_order.TryPushBack(i);
    }
    detail::SortIndex(staged.m_order, [&](uint32_t a, uint32_t b) noexcept {
        const ShaderVariantArtifact& x = *staged.Entry(a);
        const ShaderVariantArtifact& y = *staged.Entry(b);
        const int key = detail::CompareKey(x.variantKey, y.variantKey);
        return key ? key < 0 : x.targetBackend < y.targetBackend;
    });
    for (size_t i = 1; i < variantCount; ++i) {
        const ShaderVariantArtifact& x = *staged.Entry(staged.m_order.Data()[i - 1u]);
        const ShaderVariantArtifact& y = *staged.Entry(staged.m_order.Data()[i]);
        if (x.variantKey == y.variantKey && x.targetBackend == y.targetBackend) {
            return Result<void>::Failure(MakeArtifactError(
                    ErrorCode::DuplicateKey, "duplicate variant key for target backend", staged.m_order.Data()[i] + 1u));
        }
    }

    staged.m_loaded = true;
    *this = std::move(staged);
    return Result<void>::Success();
}

const ShaderVariantArtifact* ShaderArtifactBundle::FindVariant(StringView variantKey,
                                                               rhi::BackendType targetBackend,
                                                               rhi::ShaderStage stage) const noexcept {
    if (!m_loaded || variantKey.IsEmpty()) {
        return nullptr;
    }
    const size_t first = detail::LowerBound(m_order, [&](uint32_t slot) noexcept {
        return detail::CompareKey(Entry(slot)->variantKey, variantKey) < 0;
    });
    for (size_t i = first; i < m_order.Size(); ++i) {
        const ShaderVariantArtifact* entry = Entry(m_order.Data()[i]);
        if (entry->variantKey != variantKey) {
            break;
        }
        if (entry->targetBackend == targetBackend && (stage == rhi::ShaderStage::None || entry->stage == stage)) {
            return entry;
        }
    }
    return nullptr;
}

const ShaderVariantArtifact* ShaderArtifactBundle::FindByShaderAndVariant(StringView shaderId,
                                                                          StringView variantKey,
                                                                          rhi::BackendType targetBackend) const noexcept {
    if (!m_loaded || shaderId.IsEmpty() || variantKey.IsEmpty()) {
        return nullptr;
    }
    const ShaderVariantArtifact* entry = FindVariant(variantKey, targetBackend);
    return entry && entry->shaderId == shaderId ? entry : nullptr;
}

Result<size_t> ShaderArtifactBundle::CollectVariantsForBackend(
        rhi::BackendType targetBackend,
        Array<const ShaderVariantArtifact*>& out) const noexcept {
    if (!m_loaded) {
        return Result<size_t>::Failure(MakeArtifactError(ErrorCode::InvalidState, "bundle not loaded", 0));
    }
    if (!IsSupportedShaderBackend(targetBackend)) {
        return Result<size_t>::Failure(MakeArtifactError(ErrorCode::UnsupportedPlatform, "unsupported target backend", 0));
    }
    size_t matching = 0;
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        if (m_entries.TryGet(i)->targetBackend == targetBackend) {
            ++matching;
        }
    }
    if (!GrowForPush(out, matching)) {
        return Result<size_t>::Failure(MakeArtifactError(ErrorCode::OutOfMemory, "output array reserve failed", 0));
    }
    size_t added = 0;
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        const ShaderVariantArtifact* entry = m_entries.TryGet(i);
        if (entry->targetBackend == targetBackend) {
            if (!out.TryPushBack(entry)) {
                return Result<size_t>::Failure(MakeArtifactError(ErrorCode::OutOfMemory, "output array push failed", 0));
            }
            ++added;
        }
    }
    return Result<size_t>::Success(added);
}

} // namespace nova::shader
