#include "shader/shader_package.hpp"

#include "memory/capacity.hpp"
#include "shader/sorted_index.hpp"

#include <stdio.h>
#include <string.h>
#include <utility>

#if defined(__GNUC__) || defined(__clang__)
#define NOVA_SHADER_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_SHADER_NOINLINE __declspec(noinline)
#else
#define NOVA_SHADER_NOINLINE
#endif

namespace nova::shader {

namespace {

inline constexpr uint32_t kMaxCanonicalJsonDepth = 32u;

// Web shipping accepts only web/WebGL2, even though Android GLES3 uses the
// same ESSL encoding. Keep cross-target inspection in tools and non-shipping tests.
#if defined(__EMSCRIPTEN__) && defined(NOVA_SHIPPING) && NOVA_SHIPPING
#define NOVA_SHADER_WEB_SHIPPING 1
inline constexpr bool kWebShipping = true;
#else
#define NOVA_SHADER_WEB_SHIPPING 0
inline constexpr bool kWebShipping = false;
#endif

// Desktop/mobile native targets (and P02 Emscripten container tests with
// NOVA_SHADER_ENABLE_COMPUTE_PARSER=1) parse and validate v3 compute sections.
// Default WebGL2 builds fail-closed on non-empty computePipelines/computeUses
// or storage_* resources without carrying the desktop compute validator in WASM.
#if !defined(__EMSCRIPTEN__) || defined(NOVA_SHADER_ENABLE_COMPUTE_PARSER)
#define NOVA_SHADER_HAS_COMPUTE_PARSER 1
inline constexpr bool kEnableComputeParser = true;
#else
#define NOVA_SHADER_HAS_COMPUTE_PARSER 0
inline constexpr bool kEnableComputeParser = false;
#endif

[[nodiscard]] NOVA_SHADER_NOINLINE bool TryCopyString(AllocatorContext alloc, StringView src, String& out) noexcept {
    String tmp(alloc);
    if (!tmp.TryAssign(src)) {
        return false;
    }
    out = std::move(tmp);
    return true;
}

[[nodiscard]] NOVA_SHADER_NOINLINE bool ComputeNextGrowCapacity(
        size_t curSize, size_t curCap, size_t extra, size_t& outCap) noexcept {
    size_t needed = 0;
    if (!CheckAddSize(curSize, extra, needed)) {
        return false;
    }
    if (needed <= curCap) {
        outCap = curCap;
        return true;
    }
    size_t nextCap = curCap == 0 ? 8u : curCap;
    while (nextCap < needed) {
        size_t doubled = 0;
        if (!CheckAddSize(nextCap, nextCap, doubled)) {
            nextCap = needed;
            break;
        }
        nextCap = doubled;
    }
    outCap = nextCap;
    return true;
}

template <typename T>
[[nodiscard]] bool GrowArray(Array<T>& arr, size_t extra = 1u) noexcept {
    size_t nextCap = 0;
    if (!ComputeNextGrowCapacity(arr.Size(), arr.Capacity(), extra, nextCap)) {
        return false;
    }
    return nextCap <= arr.Capacity() || arr.Reserve(nextCap);
}

#if NOVA_SHADER_WEB_SHIPPING
[[nodiscard]] NOVA_SHADER_NOINLINE Error MakePackageErrorShipping(
        ShaderPackageDiagnostic* diag,
        ShaderPackageErrorCode pkgCode,
        ErrorCode code,
        uint32_t tableIndex = 0) noexcept {
    if (diag != nullptr) {
        diag->Reset();
        diag->code = pkgCode;
        diag->errorCode = code;
        diag->tableIndex = tableIndex;
    }
    return Error{code, StringView{}, StringView{}, tableIndex};
}

[[nodiscard]] inline Error MakePackageError(ShaderPackageDiagnostic* diag,
                                            AllocatorContext,
                                            ShaderPackageErrorCode pkgCode,
                                            ErrorCode code,
                                            const char*,
                                            const char* = "",
                                            uint32_t tableIndex = 0,
                                            StringView = {},
                                            StringView = {},
                                            StringView = {},
                                            StringView = {},
                                            StringView = {},
                                            StringView = {},
                                            StringView = {}) noexcept {
    return MakePackageErrorShipping(diag, pkgCode, code, tableIndex);
}
#else
[[nodiscard]] NOVA_SHADER_NOINLINE Error MakePackageError(ShaderPackageDiagnostic* diag,
                                     AllocatorContext alloc,
                                     ShaderPackageErrorCode pkgCode,
                                     ErrorCode code,
                                     const char* message,
                                     const char* fieldPath = "",
                                     uint32_t tableIndex = 0,
                                     StringView key = {},
                                     StringView expected = {},
                                     StringView actual = {},
                                     StringView target = {},
                                     StringView backend = {},
                                     StringView buildId = {},
                                     StringView relPath = {}) noexcept {
    if (diag != nullptr) {
        diag->Reset();
        diag->code = pkgCode;
        diag->errorCode = code;
        diag->tableIndex = tableIndex;
        if (alloc.IsValid()) {
            (void)TryCopyString(alloc, target, diag->target);
            (void)TryCopyString(alloc, backend, diag->backendType);
            (void)TryCopyString(alloc, buildId, diag->buildId);
            (void)TryCopyString(alloc, relPath, diag->relativePath);
            (void)TryCopyString(alloc, StringView(fieldPath), diag->fieldPath);
            (void)TryCopyString(alloc, key, diag->key);
            (void)TryCopyString(alloc, expected, diag->expected);
            (void)TryCopyString(alloc, actual, diag->actual);
            (void)TryCopyString(alloc, StringView(message), diag->message);
        }
    }
    return Error{code, StringView(ShaderPackageErrorCodeName(pkgCode)), StringView(message), tableIndex};
}
#endif

[[nodiscard]] const char* ScalarName(ReflectionScalar s) noexcept {
    switch (s) {
        case ReflectionScalar::F32: return "f32";
        case ReflectionScalar::I32: return "i32";
        case ReflectionScalar::U32: return "u32";
    }
    return "";
}

[[nodiscard]] bool ParseScalar(StringView text, bool allowI32, ReflectionScalar& out) noexcept {
    if (text == StringView("f32")) {
        out = ReflectionScalar::F32;
        return true;
    }
    if (text == StringView("u32")) {
        out = ReflectionScalar::U32;
        return true;
    }
    if (allowI32 && text == StringView("i32")) {
        out = ReflectionScalar::I32;
        return true;
    }
    return false;
}

[[nodiscard]] const char* ResourceKindName(ReflectionResourceKind k) noexcept {
    switch (k) {
        case ReflectionResourceKind::Buffer: return "buffer";
        case ReflectionResourceKind::Texture: return "texture";
        case ReflectionResourceKind::Sampler: return "sampler";
        case ReflectionResourceKind::StorageBufferRead: return "storage_buffer_ro";
        case ReflectionResourceKind::StorageBufferReadWrite: return "storage_buffer_rw";
        case ReflectionResourceKind::StorageTextureRead: return "storage_texture_ro";
        case ReflectionResourceKind::StorageTextureReadWrite: return "storage_texture_rw";
    }
    return "";
}

[[nodiscard]] bool ParseResourceKind(StringView text, ReflectionResourceKind& out) noexcept {
    if (text == StringView("buffer")) {
        out = ReflectionResourceKind::Buffer;
        return true;
    }
    if (text == StringView("texture")) {
        out = ReflectionResourceKind::Texture;
        return true;
    }
    if (text == StringView("sampler")) {
        out = ReflectionResourceKind::Sampler;
        return true;
    }
#if NOVA_SHADER_HAS_COMPUTE_PARSER
    if (text == StringView("storage_buffer_ro")) {
        out = ReflectionResourceKind::StorageBufferRead;
        return true;
    }
    if (text == StringView("storage_buffer_rw")) {
        out = ReflectionResourceKind::StorageBufferReadWrite;
        return true;
    }
    if (text == StringView("storage_texture_ro")) {
        out = ReflectionResourceKind::StorageTextureRead;
        return true;
    }
    if (text == StringView("storage_texture_rw")) {
        out = ReflectionResourceKind::StorageTextureReadWrite;
        return true;
    }
#endif
    return false;
}

#if NOVA_SHADER_HAS_COMPUTE_PARSER
[[nodiscard]] bool ParseComputeDrawMode(StringView text, ComputeDrawMode& out) noexcept {
    if (text == StringView("DirectInstanced")) {
        out = ComputeDrawMode::DirectInstanced;
        return true;
    }
    if (text == StringView("IndirectIndexed")) {
        out = ComputeDrawMode::IndirectIndexed;
        return true;
    }
    return false;
}

[[nodiscard]] bool ParseComputeCapability(StringView text, ComputeCapabilityBits& out) noexcept {
    if (text == StringView("Compute")) { out = ComputeCapabilityBits::Compute; return true; }
    if (text == StringView("IndirectIndexed")) { out = ComputeCapabilityBits::IndirectIndexed; return true; }
    if (text == StringView("StorageBuffer")) { out = ComputeCapabilityBits::StorageBuffer; return true; }
    if (text == StringView("StorageTexture")) { out = ComputeCapabilityBits::StorageTexture; return true; }
    if (text == StringView("Subgroup")) { out = ComputeCapabilityBits::Subgroup; return true; }
    return false;
}
#endif

[[nodiscard]] const char* OrientationV2Name(ShaderSurfaceKind k) noexcept {
    return k == ShaderSurfaceKind::OffscreenFbo ? "OffscreenFbo" : "Direct";
}

[[nodiscard]] bool ParseOrientationV2(StringView text, ShaderSurfaceKind& out) noexcept {
    if (text == StringView("Direct")) {
        out = ShaderSurfaceKind::Direct;
        return true;
    }
    if (text == StringView("OffscreenFbo")) {
        out = ShaderSurfaceKind::OffscreenFbo;
        return true;
    }
    return false;
}

[[nodiscard]] const char* StageV2Name(rhi::ShaderStage stage) noexcept {
    if (stage == rhi::ShaderStage::Vertex) return "vertex";
    if (stage == rhi::ShaderStage::Fragment) return "fragment";
    if (stage == rhi::ShaderStage::Compute) return "compute";
    return "";
}

[[nodiscard]] bool ParseStageV2(StringView text, rhi::ShaderStage& out) noexcept {
    if (text == StringView("vertex")) {
        out = rhi::ShaderStage::Vertex;
        return true;
    }
    if (text == StringView("fragment")) {
        out = rhi::ShaderStage::Fragment;
        return true;
    }
    if (text == StringView("compute")) {
        out = rhi::ShaderStage::Compute;
        return true;
    }
    return false;
}

[[nodiscard]] const char* TopologyName(rhi::PrimitiveTopology t) noexcept {
    switch (t) {
        case rhi::PrimitiveTopology::TriangleList: return "TriangleList";
        case rhi::PrimitiveTopology::TriangleStrip: return "TriangleStrip";
        case rhi::PrimitiveTopology::LineList: return "LineList";
        case rhi::PrimitiveTopology::PointList: return "PointList";
    }
    return "";
}

[[nodiscard]] bool ParseTopology(StringView text, rhi::PrimitiveTopology& out) noexcept {
    if (text == StringView("TriangleList")) { out = rhi::PrimitiveTopology::TriangleList; return true; }
    if (text == StringView("TriangleStrip")) { out = rhi::PrimitiveTopology::TriangleStrip; return true; }
    if (text == StringView("LineList")) { out = rhi::PrimitiveTopology::LineList; return true; }
    if (text == StringView("PointList")) { out = rhi::PrimitiveTopology::PointList; return true; }
    return false;
}

[[nodiscard]] const char* CullModeName(rhi::CullMode c) noexcept {
    switch (c) {
        case rhi::CullMode::None: return "None";
        case rhi::CullMode::Front: return "Front";
        case rhi::CullMode::Back: return "Back";
    }
    return "";
}

[[nodiscard]] bool ParseCullMode(StringView text, rhi::CullMode& out) noexcept {
    if (text == StringView("None")) { out = rhi::CullMode::None; return true; }
    if (text == StringView("Front")) { out = rhi::CullMode::Front; return true; }
    if (text == StringView("Back")) { out = rhi::CullMode::Back; return true; }
    return false;
}

[[nodiscard]] const char* FrontFaceName(rhi::FrontFace f) noexcept {
    switch (f) {
        case rhi::FrontFace::CounterClockwise: return "CounterClockwise";
        case rhi::FrontFace::Clockwise: return "Clockwise";
    }
    return "";
}

[[nodiscard]] bool ParseFrontFace(StringView text, rhi::FrontFace& out) noexcept {
    if (text == StringView("CounterClockwise")) { out = rhi::FrontFace::CounterClockwise; return true; }
    if (text == StringView("Clockwise")) { out = rhi::FrontFace::Clockwise; return true; }
    return false;
}

[[nodiscard]] const char* CompareOpName(rhi::CompareOp op) noexcept {
    switch (op) {
        case rhi::CompareOp::Never: return "Never";
        case rhi::CompareOp::Less: return "Less";
        case rhi::CompareOp::Equal: return "Equal";
        case rhi::CompareOp::LessEqual: return "LessEqual";
        case rhi::CompareOp::Greater: return "Greater";
        case rhi::CompareOp::NotEqual: return "NotEqual";
        case rhi::CompareOp::GreaterEqual: return "GreaterEqual";
        case rhi::CompareOp::Always: return "Always";
    }
    return "";
}

[[nodiscard]] bool ParseCompareOp(StringView text, rhi::CompareOp& out) noexcept {
    if (text == StringView("Never")) { out = rhi::CompareOp::Never; return true; }
    if (text == StringView("Less")) { out = rhi::CompareOp::Less; return true; }
    if (text == StringView("Equal")) { out = rhi::CompareOp::Equal; return true; }
    if (text == StringView("LessEqual")) { out = rhi::CompareOp::LessEqual; return true; }
    if (text == StringView("Greater")) { out = rhi::CompareOp::Greater; return true; }
    if (text == StringView("NotEqual")) { out = rhi::CompareOp::NotEqual; return true; }
    if (text == StringView("GreaterEqual")) { out = rhi::CompareOp::GreaterEqual; return true; }
    if (text == StringView("Always")) { out = rhi::CompareOp::Always; return true; }
    return false;
}

[[nodiscard]] const char* BlendFactorName(rhi::BlendFactor f) noexcept {
    switch (f) {
        case rhi::BlendFactor::Zero: return "Zero";
        case rhi::BlendFactor::One: return "One";
        case rhi::BlendFactor::SrcColor: return "SrcColor";
        case rhi::BlendFactor::OneMinusSrcColor: return "OneMinusSrcColor";
        case rhi::BlendFactor::SrcAlpha: return "SrcAlpha";
        case rhi::BlendFactor::OneMinusSrcAlpha: return "OneMinusSrcAlpha";
        case rhi::BlendFactor::DstColor: return "DstColor";
        case rhi::BlendFactor::OneMinusDstColor: return "OneMinusDstColor";
        case rhi::BlendFactor::DstAlpha: return "DstAlpha";
        case rhi::BlendFactor::OneMinusDstAlpha: return "OneMinusDstAlpha";
    }
    return "";
}

[[nodiscard]] bool ParseBlendFactor(StringView text, rhi::BlendFactor& out) noexcept {
    if (text == StringView("Zero")) { out = rhi::BlendFactor::Zero; return true; }
    if (text == StringView("One")) { out = rhi::BlendFactor::One; return true; }
    if (text == StringView("SrcColor")) { out = rhi::BlendFactor::SrcColor; return true; }
    if (text == StringView("OneMinusSrcColor")) { out = rhi::BlendFactor::OneMinusSrcColor; return true; }
    if (text == StringView("SrcAlpha")) { out = rhi::BlendFactor::SrcAlpha; return true; }
    if (text == StringView("OneMinusSrcAlpha")) { out = rhi::BlendFactor::OneMinusSrcAlpha; return true; }
    if (text == StringView("DstColor")) { out = rhi::BlendFactor::DstColor; return true; }
    if (text == StringView("OneMinusDstColor")) { out = rhi::BlendFactor::OneMinusDstColor; return true; }
    if (text == StringView("DstAlpha")) { out = rhi::BlendFactor::DstAlpha; return true; }
    if (text == StringView("OneMinusDstAlpha")) { out = rhi::BlendFactor::OneMinusDstAlpha; return true; }
    return false;
}

[[nodiscard]] const char* BlendOpName(rhi::BlendOp op) noexcept {
    switch (op) {
        case rhi::BlendOp::Add: return "Add";
        case rhi::BlendOp::Subtract: return "Subtract";
        case rhi::BlendOp::ReverseSubtract: return "ReverseSubtract";
        case rhi::BlendOp::Min: return "Min";
        case rhi::BlendOp::Max: return "Max";
    }
    return "";
}

[[nodiscard]] bool ParseBlendOp(StringView text, rhi::BlendOp& out) noexcept {
    if (text == StringView("Add")) { out = rhi::BlendOp::Add; return true; }
    if (text == StringView("Subtract")) { out = rhi::BlendOp::Subtract; return true; }
    if (text == StringView("ReverseSubtract")) { out = rhi::BlendOp::ReverseSubtract; return true; }
    if (text == StringView("Min")) { out = rhi::BlendOp::Min; return true; }
    if (text == StringView("Max")) { out = rhi::BlendOp::Max; return true; }
    return false;
}

[[nodiscard]] const char* PackageFormatName(rhi::Format fmt) noexcept {
    switch (fmt) {
        case rhi::Format::Undefined: return "Undefined";
        case rhi::Format::R8Unorm: return "R8Unorm";
        case rhi::Format::RG8Unorm: return "RG8Unorm";
        case rhi::Format::RGBA8Unorm: return "RGBA8Unorm";
        case rhi::Format::RGBA8Srgb: return "RGBA8Srgb";
        case rhi::Format::BGRA8Unorm: return "BGRA8Unorm";
        case rhi::Format::BGRA8Srgb: return "BGRA8Srgb";
        case rhi::Format::R16Float: return "R16Float";
        case rhi::Format::RG16Float: return "RG16Float";
        case rhi::Format::RGBA16Float: return "RGBA16Float";
        case rhi::Format::R32Float: return "R32Float";
        case rhi::Format::R32Uint: return "R32Uint";
        case rhi::Format::RGB10A2Unorm: return "RGB10A2Unorm";
        case rhi::Format::RG11B10Float: return "RG11B10Float";
        case rhi::Format::D16Unorm: return "D16Unorm";
        case rhi::Format::D24UnormS8Uint: return "D24UnormS8Uint";
        case rhi::Format::D32Float: return "D32Float";
        case rhi::Format::BC1RGBAUnorm: return "BC1RGBAUnorm";
        case rhi::Format::BC2RGBAUnorm: return "BC2RGBAUnorm";
        case rhi::Format::BC3RGBAUnorm: return "BC3RGBAUnorm";
        case rhi::Format::BC4RUnorm: return "BC4RUnorm";
        case rhi::Format::BC5RGUnorm: return "BC5RGUnorm";
        case rhi::Format::BC6HRGBUfloat: return "BC6HRGBUfloat";
        case rhi::Format::BC7RGBAUnorm: return "BC7RGBAUnorm";
        case rhi::Format::ETC2RGB8Unorm: return "ETC2RGB8Unorm";
        case rhi::Format::ETC2RGBA8Unorm: return "ETC2RGBA8Unorm";
        case rhi::Format::ASTC4x4Unorm: return "ASTC4x4Unorm";
    }
    return "";
}

[[nodiscard]] bool ParseFormat(StringView text, rhi::Format& out) noexcept {
    if (text == StringView("Undefined")) { out = rhi::Format::Undefined; return true; }
    if (text == StringView("R8Unorm")) { out = rhi::Format::R8Unorm; return true; }
    if (text == StringView("RG8Unorm")) { out = rhi::Format::RG8Unorm; return true; }
    if (text == StringView("RGBA8Unorm")) { out = rhi::Format::RGBA8Unorm; return true; }
    if (text == StringView("RGBA8Srgb")) { out = rhi::Format::RGBA8Srgb; return true; }
    if (text == StringView("BGRA8Unorm")) { out = rhi::Format::BGRA8Unorm; return true; }
    if (text == StringView("BGRA8Srgb")) { out = rhi::Format::BGRA8Srgb; return true; }
    if (text == StringView("R16Float")) { out = rhi::Format::R16Float; return true; }
    if (text == StringView("RG16Float")) { out = rhi::Format::RG16Float; return true; }
    if (text == StringView("RGBA16Float")) { out = rhi::Format::RGBA16Float; return true; }
    if (text == StringView("R32Float")) { out = rhi::Format::R32Float; return true; }
    if (text == StringView("R32Uint")) { out = rhi::Format::R32Uint; return true; }
    if (text == StringView("RGB10A2Unorm")) { out = rhi::Format::RGB10A2Unorm; return true; }
    if (text == StringView("RG11B10Float")) { out = rhi::Format::RG11B10Float; return true; }
    if (text == StringView("D16Unorm")) { out = rhi::Format::D16Unorm; return true; }
    if (text == StringView("D24UnormS8Uint")) { out = rhi::Format::D24UnormS8Uint; return true; }
    if (text == StringView("D32Float")) { out = rhi::Format::D32Float; return true; }
    if (text == StringView("BC1RGBAUnorm")) { out = rhi::Format::BC1RGBAUnorm; return true; }
    if (text == StringView("BC2RGBAUnorm")) { out = rhi::Format::BC2RGBAUnorm; return true; }
    if (text == StringView("BC3RGBAUnorm")) { out = rhi::Format::BC3RGBAUnorm; return true; }
    if (text == StringView("BC4RUnorm")) { out = rhi::Format::BC4RUnorm; return true; }
    if (text == StringView("BC5RGUnorm")) { out = rhi::Format::BC5RGUnorm; return true; }
    if (text == StringView("BC6HRGBUfloat")) { out = rhi::Format::BC6HRGBUfloat; return true; }
    if (text == StringView("BC7RGBAUnorm")) { out = rhi::Format::BC7RGBAUnorm; return true; }
    if (text == StringView("ETC2RGB8Unorm")) { out = rhi::Format::ETC2RGB8Unorm; return true; }
    if (text == StringView("ETC2RGBA8Unorm")) { out = rhi::Format::ETC2RGBA8Unorm; return true; }
    if (text == StringView("ASTC4x4Unorm")) { out = rhi::Format::ASTC4x4Unorm; return true; }
    return false;
}

[[nodiscard]] bool IsDepthStencilFormat(rhi::Format fmt) noexcept {
    return fmt == rhi::Format::D16Unorm || fmt == rhi::Format::D24UnormS8Uint || fmt == rhi::Format::D32Float;
}

[[nodiscard]] bool IsColorTargetFormat(rhi::Format fmt) noexcept {
    return fmt != rhi::Format::Undefined && !IsDepthStencilFormat(fmt);
}

[[nodiscard]] bool ParseUseSource(StringView text, PipelineUseSource& out) noexcept {
    if (text == StringView("builtin")) { out = PipelineUseSource::Builtin; return true; }
    if (text == StringView("project")) { out = PipelineUseSource::Project; return true; }
    return false;
}

[[nodiscard]] bool ParseTierV2(StringView text, WarmupTier& out) noexcept {
    if (text == StringView("bootstrap")) { out = WarmupTier::Bootstrap; return true; }
    if (text == StringView("scene")) { out = WarmupTier::Scene; return true; }
    if (text == StringView("optional")) { out = WarmupTier::Optional; return true; }
    return false;
}

// ---------------------------------------------------------------------------
// Strict Canonical JSON Writer (matches manifest.py canonical_json_bytes)
// ---------------------------------------------------------------------------
class CanonicalJsonWriter {
public:
    explicit CanonicalJsonWriter(AllocatorContext alloc) noexcept : m_out(alloc) {}

    [[nodiscard]] NOVA_SHADER_NOINLINE bool AppendRaw(StringView text) noexcept { return m_out.TryAppend(text); }
    [[nodiscard]] bool AppendChar(char c) noexcept { return m_out.TryAppend(StringView(&c, 1u)); }

    [[nodiscard]] NOVA_SHADER_NOINLINE bool WriteU32(uint32_t value) noexcept {
        char buf[16]{};
        const int n = snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(value));
        if (n <= 0 || static_cast<size_t>(n) >= sizeof(buf)) {
            return false;
        }
        return m_out.TryAppend(StringView(buf, static_cast<size_t>(n)));
    }

    [[nodiscard]] bool WriteBool(bool value) noexcept {
        return AppendRaw(value ? StringView("true") : StringView("false"));
    }

    [[nodiscard]] NOVA_SHADER_NOINLINE bool WriteHexDigest(const Digest32& digest) noexcept {
        char hex[65]{};
        FormatDigestHex(digest, hex);
        return WriteString(StringView(hex, 64u));
    }

    [[nodiscard]] NOVA_SHADER_NOINLINE bool WriteString(StringView utf8) noexcept {
        if (!AppendChar('"')) {
            return false;
        }
        const unsigned char* data = reinterpret_cast<const unsigned char*>(utf8.Data());
        const size_t size = utf8.Size();
        size_t i = 0;
        while (i < size) {
            const unsigned char b0 = data[i];
            if (b0 < 0x80u) {
                ++i;
                if (b0 == '"') {
                    if (!AppendRaw(StringView("\\\""))) return false;
                } else if (b0 == '\\') {
                    if (!AppendRaw(StringView("\\\\"))) return false;
                } else if (b0 < 0x20u || b0 == 0x7Fu) {
                    char esc[7]{};
                    (void)snprintf(esc, sizeof(esc), "\\u%04x", static_cast<unsigned>(b0));
                    if (!AppendRaw(StringView(esc, 6u))) return false;
                } else {
                    const char ch = static_cast<char>(b0);
                    if (!AppendChar(ch)) return false;
                }
                continue;
            }
            // Decode UTF-8 multi-byte code point into UTF-16 \uXXXX lowercase escapes.
            uint32_t cp = 0;
            size_t seqLen = 0;
            if ((b0 & 0xE0u) == 0xC0u) {
                seqLen = 2u;
                cp = b0 & 0x1Fu;
            } else if ((b0 & 0xF0u) == 0xE0u) {
                seqLen = 3u;
                cp = b0 & 0x0Fu;
            } else if ((b0 & 0xF8u) == 0xF0u) {
                seqLen = 4u;
                cp = b0 & 0x07u;
            } else {
                return false;
            }
            if (i + seqLen > size) {
                return false;
            }
            for (size_t k = 1u; k < seqLen; ++k) {
                if ((data[i + k] & 0xC0u) != 0x80u) {
                    return false;
                }
                cp = (cp << 6u) | (data[i + k] & 0x3Fu);
            }
            i += seqLen;
            if (cp <= 0xFFFFu) {
                char esc[7]{};
                (void)snprintf(esc, sizeof(esc), "\\u%04x", static_cast<unsigned>(cp));
                if (!AppendRaw(StringView(esc, 6u))) return false;
            } else {
                const uint32_t v = cp - 0x10000u;
                const uint32_t hi = 0xD800u + (v >> 10u);
                const uint32_t lo = 0xDC00u + (v & 0x3FFu);
                char esc[13]{};
                (void)snprintf(esc, sizeof(esc), "\\u%04x\\u%04x", static_cast<unsigned>(hi), static_cast<unsigned>(lo));
                if (!AppendRaw(StringView(esc, 12u))) return false;
            }
        }
        return AppendChar('"');
    }

    [[nodiscard]] StringView View() const noexcept { return m_out.View(); }
    [[nodiscard]] String Take() noexcept { return std::move(m_out); }

private:
    String m_out;
};

// ---------------------------------------------------------------------------
// Strict Canonical JSON Reader (rejects BOM, whitespace, trailing bytes, non-canonical escapes)
// ---------------------------------------------------------------------------
class CanonicalJsonReader {
public:
    CanonicalJsonReader(StringView input, AllocatorContext alloc, ShaderPackageDiagnostic* diag) noexcept
        : m_data(input.Data()), m_size(input.Size()), m_alloc(alloc), m_diag(diag) {}

    [[nodiscard]] size_t Pos() const noexcept { return m_pos; }
    [[nodiscard]] bool AtEnd() const noexcept { return m_pos == m_size; }

    [[nodiscard]] bool Peek(char& out) const noexcept {
        if (m_pos >= m_size) return false;
        out = m_data[m_pos];
        return true;
    }

    [[nodiscard]] bool Consume(char expected) noexcept {
        if (m_pos >= m_size || m_data[m_pos] != expected) return false;
        ++m_pos;
        return true;
    }

    [[nodiscard]] bool TryConsumeNull() noexcept {
        if (m_size - m_pos >= 4u && memcmp(m_data + m_pos, "null", 4u) == 0) {
            m_pos += 4u;
            return true;
        }
        return false;
    }

    [[nodiscard]] NOVA_SHADER_NOINLINE Result<bool> ReadBoolImpl(const char* fieldPath) noexcept {
        if (m_size - m_pos >= 4u && memcmp(m_data + m_pos, "true", 4u) == 0) {
            m_pos += 4u;
            return Result<bool>::Success(true);
        }
        if (m_size - m_pos >= 5u && memcmp(m_data + m_pos, "false", 5u) == 0) {
            m_pos += 5u;
            return Result<bool>::Success(false);
        }
        return Result<bool>::Failure(MakePackageError(
                m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                "expected canonical JSON boolean", fieldPath));
    }
    [[nodiscard]] inline Result<bool> ReadBool(const char* fieldPath) noexcept {
#if NOVA_SHADER_WEB_SHIPPING
        (void)fieldPath;
        return ReadBoolImpl("");
#else
        return ReadBoolImpl(fieldPath);
#endif
    }

    [[nodiscard]] NOVA_SHADER_NOINLINE Result<uint32_t> ReadU32Impl(const char* fieldPath) noexcept {
        if (m_pos >= m_size || m_data[m_pos] < '0' || m_data[m_pos] > '9') {
            return Result<uint32_t>::Failure(MakePackageError(
                    m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                    "expected canonical uint32", fieldPath));
        }
        if (m_data[m_pos] == '0' && m_pos + 1u < m_size && m_data[m_pos + 1u] >= '0' && m_data[m_pos + 1u] <= '9') {
            return Result<uint32_t>::Failure(MakePackageError(
                    m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                    "leading zero in canonical integer", fieldPath));
        }
        uint64_t val = 0;
        while (m_pos < m_size && m_data[m_pos] >= '0' && m_data[m_pos] <= '9') {
            val = val * 10u + static_cast<uint64_t>(m_data[m_pos] - '0');
            if (val > UINT32_MAX) {
                return Result<uint32_t>::Failure(MakePackageError(
                        m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::Overflow,
                        "uint32 overflow in canonical JSON", fieldPath));
            }
            ++m_pos;
        }
        if (m_pos < m_size && (m_data[m_pos] == '.' || m_data[m_pos] == 'e' || m_data[m_pos] == 'E')) {
            return Result<uint32_t>::Failure(MakePackageError(
                    m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                    "floating point not allowed for uint32 field", fieldPath));
        }
        return Result<uint32_t>::Success(static_cast<uint32_t>(val));
    }
    [[nodiscard]] inline Result<uint32_t> ReadU32(const char* fieldPath) noexcept {
#if NOVA_SHADER_WEB_SHIPPING
        (void)fieldPath;
        return ReadU32Impl("");
#else
        return ReadU32Impl(fieldPath);
#endif
    }

    [[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ReadStringImpl(String& out, bool allowEmpty, const char* fieldPath) noexcept {
        if (m_pos >= m_size || m_data[m_pos] != '"') {
            return Result<void>::Failure(MakePackageError(
                    m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                    "expected canonical JSON string", fieldPath));
        }
        ++m_pos;
        String value(m_alloc);
        auto readHex4 = [&](uint32_t& outUnit) noexcept -> bool {
            if (m_size - m_pos < 4u) return false;
            uint32_t u = 0;
            for (size_t k = 0; k < 4u; ++k) {
                const char h = m_data[m_pos++];
                uint32_t d = 0;
                if (h >= '0' && h <= '9') d = static_cast<uint32_t>(h - '0');
                else if (h >= 'a' && h <= 'f') d = static_cast<uint32_t>(10 + (h - 'a'));
                else return false; // uppercase hex forbidden in canonical JSON
                u = (u << 4u) | d;
            }
            outUnit = u;
            return true;
        };
        auto appendCodePoint = [&](uint32_t cp) noexcept -> bool {
            char utf8[4]{};
            size_t len = 0;
            if (cp < 0x80u) {
                utf8[0] = static_cast<char>(cp);
                len = 1u;
            } else if (cp < 0x800u) {
                utf8[0] = static_cast<char>(0xC0u | (cp >> 6u));
                utf8[1] = static_cast<char>(0x80u | (cp & 0x3Fu));
                len = 2u;
            } else if (cp < 0x10000u) {
                utf8[0] = static_cast<char>(0xE0u | (cp >> 12u));
                utf8[1] = static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu));
                utf8[2] = static_cast<char>(0x80u | (cp & 0x3Fu));
                len = 3u;
            } else {
                utf8[0] = static_cast<char>(0xF0u | (cp >> 18u));
                utf8[1] = static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu));
                utf8[2] = static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu));
                utf8[3] = static_cast<char>(0x80u | (cp & 0x3Fu));
                len = 4u;
            }
            return value.TryAppend(StringView(utf8, len));
        };

        while (m_pos < m_size) {
            const unsigned char c = static_cast<unsigned char>(m_data[m_pos++]);
            if (c == '"') {
                if (!allowEmpty && value.View().IsEmpty()) {
                    return Result<void>::Failure(MakePackageError(
                            m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument,
                            "empty string not allowed for required field", fieldPath));
                }
                out = std::move(value);
                return Result<void>::Success();
            }
            if (c < 0x20u || c >= 0x7Fu) {
                return Result<void>::Failure(MakePackageError(
                        m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                        "non-canonical raw control or non-ASCII byte in JSON string", fieldPath));
            }
            if (c != '\\') {
                const char ch = static_cast<char>(c);
                if (!value.TryAppend(StringView(&ch, 1u))) {
                    return Result<void>::Failure(MakePackageError(
                            m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory,
                            "string allocation failed", fieldPath));
                }
                continue;
            }
            if (m_pos >= m_size) {
                return Result<void>::Failure(MakePackageError(
                        m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                        "truncated escape in JSON string", fieldPath));
            }
            const char esc = m_data[m_pos++];
            if (esc == '"' || esc == '\\') {
                if (!value.TryAppend(StringView(&esc, 1u))) {
                    return Result<void>::Failure(MakePackageError(
                            m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory,
                            "string allocation failed", fieldPath));
                }
            } else if (esc == 'u') {
                uint32_t u1 = 0;
                if (!readHex4(u1)) {
                    return Result<void>::Failure(MakePackageError(
                            m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                            "invalid or non-lowercase \\u escape", fieldPath));
                }
                if (u1 < 0x7Fu) {
                    return Result<void>::Failure(MakePackageError(
                            m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                            "control or ASCII \\u escape forbidden in canonical JSON", fieldPath));
                }
                if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
                    return Result<void>::Failure(MakePackageError(
                            m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                            "lone low surrogate in JSON string", fieldPath));
                }
                uint32_t cp = u1;
                if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
                    if (m_size - m_pos < 6u || m_data[m_pos] != '\\' || m_data[m_pos + 1u] != 'u') {
                        return Result<void>::Failure(MakePackageError(
                                m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                                "lone high surrogate in JSON string", fieldPath));
                    }
                    m_pos += 2u;
                    uint32_t u2 = 0;
                    if (!readHex4(u2) || u2 < 0xDC00u || u2 > 0xDFFFu) {
                        return Result<void>::Failure(MakePackageError(
                                m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                                "invalid low surrogate in JSON string", fieldPath));
                    }
                    cp = 0x10000u + ((u1 - 0xD800u) << 10u) + (u2 - 0xDC00u);
                }
                if (!appendCodePoint(cp)) {
                    return Result<void>::Failure(MakePackageError(
                            m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory,
                            "string allocation failed", fieldPath));
                }
            } else {
                // Reject \/ and control escapes (\n,\r,\t,\b,\f) per SHADER_PACKAGE.md §1.
                return Result<void>::Failure(MakePackageError(
                        m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                        "forbidden or non-canonical escape in JSON string", fieldPath));
            }
        }
        return Result<void>::Failure(MakePackageError(
                m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                "unterminated JSON string", fieldPath));
    }
    [[nodiscard]] inline Result<void> ReadString(String& out, bool allowEmpty, const char* fieldPath) noexcept {
#if NOVA_SHADER_WEB_SHIPPING
        (void)fieldPath;
        return ReadStringImpl(out, allowEmpty, "");
#else
        return ReadStringImpl(out, allowEmpty, fieldPath);
#endif
    }

    [[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ReadStrictDigestImpl(Digest32& outDigest, String* outText, const char* fieldPath) noexcept {
        String hex;
        Result<void> r = ReadString(hex, false, fieldPath);
        if (r.IsErr()) return r;
        if (!ParseStrictLowerHexDigest(hex.View(), outDigest)) {
            return Result<void>::Failure(MakePackageError(
                    m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                    "expected non-zero 64-char lowercase hex SHA-256", fieldPath, 0, hex.View()));
        }
        if (outText != nullptr) {
            *outText = std::move(hex);
        }
        return Result<void>::Success();
    }
    [[nodiscard]] inline Result<void> ReadStrictDigest(Digest32& outDigest, String* outText, const char* fieldPath) noexcept {
#if NOVA_SHADER_WEB_SHIPPING
        (void)fieldPath;
        return ReadStrictDigestImpl(outDigest, outText, "");
#else
        return ReadStrictDigestImpl(outDigest, outText, fieldPath);
#endif
    }

    using ObjectFieldFn = Result<void> (*)(void*, StringView, uint32_t) noexcept;
    using ArrayItemFn = Result<void> (*)(void*, size_t, uint32_t) noexcept;

    [[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ReadObjectImpl(
            uint32_t depth, const char* fieldPath, void* ctx, ObjectFieldFn onField) noexcept {
        if (depth >= kMaxCanonicalJsonDepth) {
            return Result<void>::Failure(MakePackageError(
                    m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfCapacity,
                    "JSON nesting exceeds depth limit", fieldPath));
        }
        if (!Consume('{')) {
            return Result<void>::Failure(MakePackageError(
                    m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                    "expected '{'", fieldPath));
        }
        if (Consume('}')) {
            return Result<void>::Success();
        }
        String prevKey(m_alloc);
        bool hasPrev = false;
        for (;;) {
            String key;
            Result<void> kr = ReadString(key, false, fieldPath);
            if (kr.IsErr()) return kr;
            if (hasPrev && detail::CompareKey(prevKey.View(), key.View()) >= 0) {
                return Result<void>::Failure(MakePackageError(
                        m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                        "object keys must be strictly ascending without duplicates", fieldPath, 0, key.View()));
            }
            if (!Consume(':')) {
                return Result<void>::Failure(MakePackageError(
                        m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                        "expected ':'", fieldPath, 0, key.View()));
            }
            Result<void> fr = onField(ctx, key.View(), depth + 1u);
            if (fr.IsErr()) return fr;
            prevKey = std::move(key);
            hasPrev = true;
            if (Consume(',')) {
                continue;
            }
            if (Consume('}')) {
                return Result<void>::Success();
            }
            return Result<void>::Failure(MakePackageError(
                    m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                    "expected ',' or '}'", fieldPath));
        }
    }

    template <typename Fn>
    [[nodiscard]] inline Result<void> ReadObject(uint32_t depth, const char* fieldPath, Fn&& onField) noexcept {
#if NOVA_SHADER_WEB_SHIPPING
        (void)fieldPath;
        const char* p = "";
#else
        const char* p = fieldPath;
#endif
        return ReadObjectImpl(depth, p, &onField,
                              [](void* ctx, StringView key, uint32_t nextDepth) noexcept -> Result<void> {
                                  return (*static_cast<Fn*>(ctx))(key, nextDepth);
                              });
    }

    [[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ReadArrayImpl(
            uint32_t depth, const char* fieldPath, size_t maxItems, void* ctx, ArrayItemFn onItem) noexcept {
        if (depth >= kMaxCanonicalJsonDepth) {
            return Result<void>::Failure(MakePackageError(
                    m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfCapacity,
                    "JSON nesting exceeds depth limit", fieldPath));
        }
        if (!Consume('[')) {
            return Result<void>::Failure(MakePackageError(
                    m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                    "expected '['", fieldPath));
        }
        if (Consume(']')) {
            return Result<void>::Success();
        }
        size_t index = 0;
        for (;;) {
            if (index >= maxItems) {
                return Result<void>::Failure(MakePackageError(
                        m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfCapacity,
                        "array length exceeds table limit", fieldPath, static_cast<uint32_t>(index)));
            }
            Result<void> ir = onItem(ctx, index, depth + 1u);
            if (ir.IsErr()) return ir;
            ++index;
            if (Consume(',')) {
                continue;
            }
            if (Consume(']')) {
                return Result<void>::Success();
            }
            return Result<void>::Failure(MakePackageError(
                    m_diag, m_alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                    "expected ',' or ']'", fieldPath, static_cast<uint32_t>(index)));
        }
    }

    template <typename Fn>
    [[nodiscard]] inline Result<void> ReadArray(uint32_t depth, const char* fieldPath, size_t maxItems, Fn&& onItem) noexcept {
#if NOVA_SHADER_WEB_SHIPPING
        (void)fieldPath;
        const char* p = "";
#else
        const char* p = fieldPath;
#endif
        return ReadArrayImpl(depth, p, maxItems, &onItem,
                             [](void* ctx, size_t idx, uint32_t nextDepth) noexcept -> Result<void> {
                                 return (*static_cast<Fn*>(ctx))(idx, nextDepth);
                             });
    }

private:
    const char* m_data = nullptr;
    size_t m_size = 0;
    size_t m_pos = 0;
    AllocatorContext m_alloc{};
    ShaderPackageDiagnostic* m_diag = nullptr;
};

// ---------------------------------------------------------------------------
// Canonical serialization helpers matching SHADER_PACKAGE.md §2-§4
// ---------------------------------------------------------------------------
[[nodiscard]] bool WriteInputsJson(CanonicalJsonWriter& w, Span<const StageReflectionInput> inputs) noexcept {
    if (!w.AppendChar('[')) return false;
    for (size_t i = 0; i < inputs.Size(); ++i) {
        if (i > 0 && !w.AppendChar(',')) return false;
        const StageReflectionInput& in = inputs[i];
        if (!w.AppendChar('[') || !w.WriteU32(in.location) || !w.AppendChar(',') ||
            !w.WriteString(StringView(ScalarName(in.scalar))) || !w.AppendChar(',') ||
            !w.WriteU32(in.components) || !w.AppendChar(']')) {
            return false;
        }
    }
    return w.AppendChar(']');
}

[[nodiscard]] bool WriteMembersJson(CanonicalJsonWriter& w, Span<const UboMemberReflection> members) noexcept {
    if (!w.AppendChar('[')) return false;
    for (size_t i = 0; i < members.Size(); ++i) {
        if (i > 0 && !w.AppendChar(',')) return false;
        const UboMemberReflection& m = members[i];
        if (!w.AppendChar('[') || !w.WriteString(m.name.View()) || !w.AppendChar(',') ||
            !w.WriteString(StringView(ScalarName(m.scalar))) || !w.AppendChar(',') ||
            !w.WriteU32(m.rows) || !w.AppendChar(',') || !w.WriteU32(m.columns) || !w.AppendChar(',') ||
            !w.WriteU32(m.offset) || !w.AppendChar(',') || !w.WriteU32(m.size) || !w.AppendChar(',') ||
            !w.WriteU32(m.count) || !w.AppendChar(',') || !w.WriteU32(m.arrayStride) || !w.AppendChar(',') ||
            !w.WriteU32(m.matrixStride) || !w.AppendChar(',') || !w.WriteBool(m.rowMajor) || !w.AppendChar(']')) {
            return false;
        }
    }
    return w.AppendChar(']');
}

[[nodiscard]] bool WriteStageResourcesJson(CanonicalJsonWriter& w, Span<const StageReflectionResource> res) noexcept {
    if (!w.AppendChar('[')) return false;
    for (size_t i = 0; i < res.Size(); ++i) {
        if (i > 0 && !w.AppendChar(',')) return false;
        const StageReflectionResource& r = res[i];
        if (!w.AppendChar('[') || !w.WriteU32(r.group) || !w.AppendChar(',') || !w.WriteU32(r.binding) ||
            !w.AppendChar(',') || !w.WriteString(StringView(ResourceKindName(r.kind))) || !w.AppendChar(',') ||
            !w.WriteU32(r.byteSize) || !w.AppendChar(',') ||
            !WriteMembersJson(w, Span<const UboMemberReflection>(r.members.Data(), r.members.Size())) ||
            !w.AppendChar(']')) {
            return false;
        }
    }
    return w.AppendChar(']');
}

[[nodiscard]] bool WriteStageLayoutJson(CanonicalJsonWriter& w, const StageReflection& refl) noexcept {
    return w.AppendRaw(StringView("{\"inputs\":")) &&
           WriteInputsJson(w, Span<const StageReflectionInput>(refl.inputs.Data(), refl.inputs.Size())) &&
           w.AppendRaw(StringView(",\"resources\":")) &&
           WriteStageResourcesJson(w, Span<const StageReflectionResource>(refl.resources.Data(), refl.resources.Size())) &&
           w.AppendChar('}');
}

[[nodiscard]] bool WriteStageReflectionJson(CanonicalJsonWriter& w, const StageReflection& refl) noexcept {
    if constexpr (kWebShipping) {
        if (!refl.metalBindings.IsEmpty()) return false;
    }
    if (!w.AppendRaw(StringView("{\"blocks\":["))) return false;
    for (size_t i = 0; i < refl.blocks.Size(); ++i) {
        if (i > 0 && !w.AppendChar(',')) return false;
        const StageReflectionBlock& b = refl.blocks[i];
        if (!w.AppendChar('[') || !w.WriteU32(b.group) || !w.AppendChar(',') || !w.WriteU32(b.binding) ||
            !w.AppendChar(',') || !w.WriteString(b.name.View()) || !w.AppendChar(',') ||
            !w.WriteBool(b.mayOptimize) || !w.AppendChar(']')) {
            return false;
        }
    }
    if (!w.AppendRaw(StringView("],\"layout\":")) || !WriteStageLayoutJson(w, refl)) return false;
    if (!w.AppendRaw(StringView(",\"metalBindings\":["))) return false;
    for (size_t i = 0; !kWebShipping && i < refl.metalBindings.Size(); ++i) {
        if (i > 0 && !w.AppendChar(',')) return false;
        const StageMetalBinding& mb = refl.metalBindings[i];
        if (!w.AppendChar('[') || !w.WriteU32(mb.group) || !w.AppendChar(',') || !w.WriteU32(mb.binding) ||
            !w.AppendChar(',') || !w.WriteU32(mb.element) || !w.AppendChar(',') ||
            !w.WriteString(StringView(ResourceKindName(mb.kind))) || !w.AppendChar(',') ||
            !w.WriteU32(mb.index) || !w.AppendChar(']')) {
            return false;
        }
    }
    if (!w.AppendRaw(StringView("],\"pairs\":["))) return false;
    for (size_t i = 0; i < refl.pairs.Size(); ++i) {
        if (i > 0 && !w.AppendChar(',')) return false;
        const StageReflectionPair& p = refl.pairs[i];
        if (!w.AppendChar('[') || !w.WriteU32(p.imageGroup) || !w.AppendChar(',') || !w.WriteU32(p.imageBinding) ||
            !w.AppendChar(',') || !w.WriteU32(p.samplerGroup) || !w.AppendChar(',') || !w.WriteU32(p.samplerBinding) ||
            !w.AppendChar(',') || !w.WriteString(p.name.View()) || !w.AppendChar(',') ||
            !w.WriteBool(p.mayOptimize) || !w.AppendChar(']')) {
            return false;
        }
    }
    return w.AppendRaw(StringView("]}"));
}

[[nodiscard]] bool WriteStageRequestJson(CanonicalJsonWriter& w, const StageRequestV2& req) noexcept {
    if (!w.AppendRaw(StringView("{\"defines\":["))) return false;
    for (size_t i = 0; i < req.defines.Size(); ++i) {
        if (i > 0 && !w.AppendChar(',')) return false;
        const DefinePair& d = req.defines[i];
        if (!w.AppendChar('[') || !w.WriteString(d.name.View()) || !w.AppendChar(',') ||
            !w.WriteString(d.value.View()) || !w.AppendChar(']')) {
            return false;
        }
    }
    if (!w.AppendRaw(StringView("],\"dependencies\":["))) return false;
    for (size_t i = 0; i < req.dependencies.Size(); ++i) {
        if (i > 0 && !w.AppendChar(',')) return false;
        const PathDigestPair& dep = req.dependencies[i];
        if (!w.AppendChar('[') || !w.WriteString(dep.path.View()) || !w.AppendChar(',') ||
            !w.WriteHexDigest(dep.sha256) || !w.AppendChar(']')) {
            return false;
        }
    }
    if (!w.AppendRaw(StringView("],\"options\":["))) return false;
    for (size_t i = 0; i < req.options.Size(); ++i) {
        if (i > 0 && !w.AppendChar(',')) return false;
        const ToolOptionRecord& opt = req.options[i];
        if (!w.AppendChar('[') || !w.WriteString(opt.toolName.View()) || !w.AppendRaw(StringView(",["))) return false;
        for (size_t j = 0; j < opt.args.Size(); ++j) {
            if (j > 0 && !w.AppendChar(',')) return false;
            if (!w.WriteString(opt.args[j].View())) return false;
        }
        if (!w.AppendRaw(StringView("]]"))) return false;
    }
    if (!w.AppendRaw(StringView("],\"shaderId\":")) || !w.WriteString(req.shaderId.View())) return false;
    if (!w.AppendRaw(StringView(",\"source\":[")) || !w.WriteString(req.source.path.View()) ||
        !w.AppendChar(',') || !w.WriteHexDigest(req.source.sha256) || !w.AppendChar(']')) {
        return false;
    }
    if (!w.AppendRaw(StringView(",\"sourceEntry\":")) || !w.WriteString(req.sourceEntry.View())) return false;
    if (!w.AppendRaw(StringView(",\"tools\":["))) return false;
    for (size_t i = 0; i < req.tools.Size(); ++i) {
        if (i > 0 && !w.AppendChar(',')) return false;
        const ToolRecord& t = req.tools[i];
        if (!w.AppendChar('[') || !w.WriteString(t.name.View()) || !w.AppendChar(',') ||
            !w.WriteString(t.version.View()) || !w.AppendChar(',') || !w.WriteHexDigest(t.sha256) ||
            !w.AppendChar(']')) {
            return false;
        }
    }
    return w.AppendRaw(StringView("]}"));
}

[[nodiscard]] bool WriteAliasesJson(CanonicalJsonWriter& w, Span<const ProgramBindingAlias> aliases) noexcept {
    if (!w.AppendChar('[')) return false;
    for (size_t i = 0; i < aliases.Size(); ++i) {
        if (i > 0 && !w.AppendChar(',')) return false;
        const ProgramBindingAlias& a = aliases[i];
        if (!w.AppendChar('[') || !w.WriteU32(a.stageBit) || !w.AppendChar(',') ||
            !w.WriteString(a.name.View()) || !w.AppendChar(',') || !w.WriteBool(a.mayOptimize) ||
            !w.AppendChar(']')) {
            return false;
        }
    }
    return w.AppendChar(']');
}

[[nodiscard]] bool WriteProgramMappingJson(CanonicalJsonWriter& w, const ProgramMapping& mapping) noexcept {
    if constexpr (kWebShipping) {
        if (!mapping.metalBindings.IsEmpty()) return false;
    }
    if (!w.AppendRaw(StringView("{\"blocks\":["))) return false;
    for (size_t i = 0; i < mapping.blocks.Size(); ++i) {
        if (i > 0 && !w.AppendChar(',')) return false;
        const ProgramBlockMapping& b = mapping.blocks[i];
        if (!w.AppendChar('[') || !w.WriteU32(b.group) || !w.AppendChar(',') || !w.WriteU32(b.binding) ||
            !w.AppendChar(',') || !w.WriteU32(b.point) || !w.AppendChar(',') ||
            !WriteAliasesJson(w, Span<const ProgramBindingAlias>(b.aliases.Data(), b.aliases.Size())) ||
            !w.AppendChar(']')) {
            return false;
        }
    }
    if (!w.AppendRaw(StringView("],\"metalBindings\":["))) return false;
    for (size_t i = 0; !kWebShipping && i < mapping.metalBindings.Size(); ++i) {
        if (i > 0 && !w.AppendChar(',')) return false;
        const ProgramMetalBinding& mb = mapping.metalBindings[i];
        if (!w.AppendChar('[') || !w.WriteU32(mb.stageBit) || !w.AppendChar(',') || !w.WriteU32(mb.group) ||
            !w.AppendChar(',') || !w.WriteU32(mb.binding) || !w.AppendChar(',') || !w.WriteU32(mb.element) ||
            !w.AppendChar(',') || !w.WriteString(StringView(ResourceKindName(mb.kind))) || !w.AppendChar(',') ||
            !w.WriteU32(mb.index) || !w.AppendChar(']')) {
            return false;
        }
    }
    if (!w.AppendRaw(StringView("],\"pairs\":["))) return false;
    for (size_t i = 0; i < mapping.pairs.Size(); ++i) {
        if (i > 0 && !w.AppendChar(',')) return false;
        const ProgramPairMapping& p = mapping.pairs[i];
        if (!w.AppendChar('[') || !w.WriteU32(p.imageGroup) || !w.AppendChar(',') || !w.WriteU32(p.imageBinding) ||
            !w.AppendChar(',') || !w.WriteU32(p.samplerGroup) || !w.AppendChar(',') || !w.WriteU32(p.samplerBinding) ||
            !w.AppendChar(',') || !w.WriteU32(p.unit) || !w.AppendChar(',') ||
            !WriteAliasesJson(w, Span<const ProgramBindingAlias>(p.aliases.Data(), p.aliases.Size())) ||
            !w.AppendChar(']')) {
            return false;
        }
    }
    return w.AppendRaw(StringView("]}"));
}

[[nodiscard]] bool WriteMaterialLayoutJson(CanonicalJsonWriter& w, Span<const ProgramResourceEntry> layout) noexcept {
    if (!w.AppendChar('[')) return false;
    for (size_t i = 0; i < layout.Size(); ++i) {
        if (i > 0 && !w.AppendChar(',')) return false;
        const ProgramResourceEntry& r = layout[i];
        if (!w.AppendChar('[') || !w.WriteU32(r.group) || !w.AppendChar(',') || !w.WriteU32(r.binding) ||
            !w.AppendChar(',') || !w.WriteString(StringView(ResourceKindName(r.kind))) || !w.AppendChar(',') ||
            !w.WriteU32(r.byteSize) || !w.AppendChar(',') ||
            !WriteMembersJson(w, Span<const UboMemberReflection>(r.members.Data(), r.members.Size())) ||
            !w.AppendChar(',') || !w.WriteU32(r.stageVisibility) || !w.AppendChar(']')) {
            return false;
        }
    }
    return w.AppendChar(']');
}

[[nodiscard]] bool WritePipelineKeyInputJson(CanonicalJsonWriter& w, const PipelineRecordV2& p,
                                             uint32_t schemaVersion) noexcept {
    if (!w.AppendRaw(StringView("[\"graphics\",")) || !w.WriteU32(schemaVersion) || !w.AppendChar(',') ||
        !w.WriteString(p.programKey.View()) ||
        !w.AppendRaw(StringView(",{\"attributes\":["))) {
        return false;
    }
    for (size_t i = 0; i < p.vertexAttributes.Size(); ++i) {
        if (i > 0 && !w.AppendChar(',')) return false;
        const PackageVertexAttribute& a = p.vertexAttributes[i];
        if (!w.AppendChar('[') || !w.WriteU32(a.location) || !w.AppendChar(',') || !w.WriteU32(a.bufferSlot) ||
            !w.AppendChar(',') || !w.WriteString(StringView(PackageVertexFormatName(a.format))) ||
            !w.AppendChar(',') || !w.WriteU32(a.offset) || !w.AppendChar(']')) {
            return false;
        }
    }
    if (!w.AppendRaw(StringView("],\"buffers\":["))) return false;
    for (size_t i = 0; i < p.vertexBuffers.Size(); ++i) {
        if (i > 0 && !w.AppendChar(',')) return false;
        const rhi::VertexBufferLayout& b = p.vertexBuffers[i];
        if (!w.AppendChar('[') || !w.WriteU32(b.slot) || !w.AppendChar(',') ||
            !w.WriteU32(static_cast<uint32_t>(b.stride)) || !w.AppendChar(',') ||
            !w.WriteBool(b.perInstance) || !w.AppendChar(']')) {
            return false;
        }
    }
    if (!w.AppendRaw(StringView("]},[")) ||
        !w.WriteString(StringView(TopologyName(p.primitive.topology))) || !w.AppendChar(',') ||
        !w.WriteString(StringView(CullModeName(p.primitive.cullMode))) || !w.AppendChar(',') ||
        !w.WriteString(StringView(FrontFaceName(p.primitive.frontFace))) || !w.AppendRaw(StringView("],[")) ||
        !w.WriteString(StringView(PackageFormatName(p.depthStencil.format))) || !w.AppendChar(',') ||
        !w.WriteBool(p.depthStencil.depthWriteEnabled) || !w.AppendChar(',') ||
        !w.WriteString(StringView(CompareOpName(p.depthStencil.depthCompare))) || !w.AppendChar(',') ||
        !w.WriteBool(p.depthStencil.stencilEnabled) || !w.AppendRaw(StringView("],["))) {
        return false;
    }
    for (size_t i = 0; i < p.colorTargets.Size(); ++i) {
        if (i > 0 && !w.AppendChar(',')) return false;
        const rhi::ColorTargetState& ct = p.colorTargets[i];
        if (!w.AppendChar('[') || !w.WriteString(StringView(PackageFormatName(ct.format))) || !w.AppendChar(',') ||
            !w.WriteU32(ct.writeMask) || !w.AppendChar(',') || !w.WriteBool(ct.blend.enabled) ||
            !w.AppendRaw(StringView(",[")) ||
            !w.WriteString(StringView(BlendFactorName(ct.blend.color.srcFactor))) || !w.AppendChar(',') ||
            !w.WriteString(StringView(BlendFactorName(ct.blend.color.dstFactor))) || !w.AppendChar(',') ||
            !w.WriteString(StringView(BlendOpName(ct.blend.color.operation))) || !w.AppendRaw(StringView("],[")) ||
            !w.WriteString(StringView(BlendFactorName(ct.blend.alpha.srcFactor))) || !w.AppendChar(',') ||
            !w.WriteString(StringView(BlendFactorName(ct.blend.alpha.dstFactor))) || !w.AppendChar(',') ||
            !w.WriteString(StringView(BlendOpName(ct.blend.alpha.operation))) || !w.AppendRaw(StringView("]]"))) {
            return false;
        }
    }
    return w.AppendRaw(StringView("],")) && w.WriteU32(p.sampleCount) && w.AppendChar(']');
}

// ---------------------------------------------------------------------------
// Equality helpers for reflection & mapping verification
// ---------------------------------------------------------------------------
[[nodiscard]] bool MembersEqual(const Array<UboMemberReflection>& a, const Array<UboMemberReflection>& b) noexcept {
    if (a.Size() != b.Size()) return false;
    for (size_t i = 0; i < a.Size(); ++i) {
        const UboMemberReflection& x = a[i];
        const UboMemberReflection& y = b[i];
        if (x.name.View() != y.name.View() || x.scalar != y.scalar || x.rows != y.rows ||
            x.columns != y.columns || x.offset != y.offset || x.size != y.size || x.count != y.count ||
            x.arrayStride != y.arrayStride || x.matrixStride != y.matrixStride || x.rowMajor != y.rowMajor) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool CloneMembers(AllocatorContext alloc, const Array<UboMemberReflection>& src,
                                Array<UboMemberReflection>& dst) noexcept {
    Array<UboMemberReflection> out(alloc);
    if (!out.Reserve(src.Size())) return false;
    for (size_t i = 0; i < src.Size(); ++i) {
        UboMemberReflection m{};
        if (!TryCopyString(alloc, src[i].name.View(), m.name)) return false;
        m.scalar = src[i].scalar;
        m.rows = src[i].rows;
        m.columns = src[i].columns;
        m.offset = src[i].offset;
        m.size = src[i].size;
        m.count = src[i].count;
        m.arrayStride = src[i].arrayStride;
        m.matrixStride = src[i].matrixStride;
        m.rowMajor = src[i].rowMajor;
        if (!out.TryPushBack(std::move(m))) return false;
    }
    dst = std::move(out);
    return true;
}

[[nodiscard]] bool InputsEqual(const Array<StageReflectionInput>& a, const Array<StageReflectionInput>& b) noexcept {
    if (a.Size() != b.Size()) return false;
    for (size_t i = 0; i < a.Size(); ++i) {
        if (a[i].location != b[i].location || a[i].scalar != b[i].scalar || a[i].components != b[i].components) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool MaterialLayoutsEqual(const Array<ProgramResourceEntry>& a,
                                        const Array<ProgramResourceEntry>& b) noexcept {
    if (a.Size() != b.Size()) return false;
    for (size_t i = 0; i < a.Size(); ++i) {
        const ProgramResourceEntry& x = a[i];
        const ProgramResourceEntry& y = b[i];
        if (x.group != y.group || x.binding != y.binding || x.kind != y.kind ||
            x.byteSize != y.byteSize || x.stageVisibility != y.stageVisibility ||
            !MembersEqual(x.members, y.members)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool AliasesEqual(const Array<ProgramBindingAlias>& a, const Array<ProgramBindingAlias>& b) noexcept {
    if (a.Size() != b.Size()) return false;
    for (size_t i = 0; i < a.Size(); ++i) {
        if (a[i].stageBit != b[i].stageBit || a[i].name.View() != b[i].name.View() ||
            a[i].mayOptimize != b[i].mayOptimize) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool MappingsEqual(const ProgramMapping& a, const ProgramMapping& b) noexcept {
    if (a.blocks.Size() != b.blocks.Size() || a.pairs.Size() != b.pairs.Size() ||
        a.metalBindings.Size() != b.metalBindings.Size()) {
        return false;
    }
    for (size_t i = 0; i < a.blocks.Size(); ++i) {
        if (a.blocks[i].group != b.blocks[i].group || a.blocks[i].binding != b.blocks[i].binding ||
            a.blocks[i].point != b.blocks[i].point || !AliasesEqual(a.blocks[i].aliases, b.blocks[i].aliases)) {
            return false;
        }
    }
    for (size_t i = 0; i < a.pairs.Size(); ++i) {
        if (a.pairs[i].imageGroup != b.pairs[i].imageGroup || a.pairs[i].imageBinding != b.pairs[i].imageBinding ||
            a.pairs[i].samplerGroup != b.pairs[i].samplerGroup ||
            a.pairs[i].samplerBinding != b.pairs[i].samplerBinding || a.pairs[i].unit != b.pairs[i].unit ||
            !AliasesEqual(a.pairs[i].aliases, b.pairs[i].aliases)) {
            return false;
        }
    }
    for (size_t i = 0; i < a.metalBindings.Size(); ++i) {
        if (a.metalBindings[i].stageBit != b.metalBindings[i].stageBit ||
            a.metalBindings[i].group != b.metalBindings[i].group ||
            a.metalBindings[i].binding != b.metalBindings[i].binding ||
            a.metalBindings[i].element != b.metalBindings[i].element ||
            a.metalBindings[i].kind != b.metalBindings[i].kind ||
            a.metalBindings[i].index != b.metalBindings[i].index) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] int ComparePair4(uint32_t ag, uint32_t ab, uint32_t asg, uint32_t asb,
                               uint32_t bg, uint32_t bb, uint32_t bsg, uint32_t bsb) noexcept {
    if (ag != bg) return ag < bg ? -1 : 1;
    if (ab != bb) return ab < bb ? -1 : 1;
    if (asg != bsg) return asg < bsg ? -1 : 1;
    if (asb != bsb) return asb < bsb ? -1 : 1;
    return 0;
}

[[nodiscard]] int CompareGroupBinding(uint32_t ag, uint32_t ab, uint32_t bg, uint32_t bb) noexcept {
    if (ag != bg) return ag < bg ? -1 : 1;
    if (ab != bb) return ab < bb ? -1 : 1;
    return 0;
}

[[nodiscard]] int CompareUseTuple(const PipelineUseV2& a, const PipelineUseV2& b) noexcept {
    const char* as = a.source == PipelineUseSource::Builtin ? "builtin" : "project";
    const char* bs = b.source == PipelineUseSource::Builtin ? "builtin" : "project";
    int c = detail::CompareKey(StringView(as), StringView(bs));
    if (c != 0) return c;
    c = detail::CompareKey(a.materialId.View(), b.materialId.View());
    if (c != 0) return c;
    c = detail::CompareKey(a.passId.View(), b.passId.View());
    if (c != 0) return c;
    c = detail::CompareKey(a.sceneId.View(), b.sceneId.View());
    if (c != 0) return c;
    c = detail::CompareKey(StringView(WarmupTierName(a.tier)), StringView(WarmupTierName(b.tier)));
    if (c != 0) return c;
    if (a.slotCountK != b.slotCountK) return a.slotCountK < b.slotCountK ? -1 : 1;
    return detail::CompareKey(a.pipelineKey.View(), b.pipelineKey.View());
}

[[nodiscard]] bool AttachmentsEqual(const PipelineRecordV2& a, const PipelineRecordV2& b) noexcept {
    if (a.sampleCount != b.sampleCount || a.depthStencil.format != b.depthStencil.format ||
        a.depthStencil.stencilEnabled != b.depthStencil.stencilEnabled ||
        a.colorTargets.Size() != b.colorTargets.Size()) {
        return false;
    }
    for (size_t i = 0; i < a.colorTargets.Size(); ++i) {
        if (a.colorTargets[i].format != b.colorTargets[i].format) {
            return false;
        }
    }
    return true;
}

#if NOVA_SHADER_HAS_COMPUTE_PARSER
[[nodiscard]] int CompareComputeUseTuple(const ComputeUseRecord& a, const ComputeUseRecord& b) noexcept {
    const char* as = a.source == PipelineUseSource::Builtin ? "builtin" : "project";
    const char* bs = b.source == PipelineUseSource::Builtin ? "builtin" : "project";
    int c = detail::CompareKey(StringView(as), StringView(bs));
    if (c != 0) return c;
    c = detail::CompareKey(a.materialId.View(), b.materialId.View());
    if (c != 0) return c;
    c = detail::CompareKey(a.passId.View(), b.passId.View());
    if (c != 0) return c;
    c = detail::CompareKey(a.sceneId.View(), b.sceneId.View());
    if (c != 0) return c;
    c = detail::CompareKey(StringView(WarmupTierName(a.tier)), StringView(WarmupTierName(b.tier)));
    if (c != 0) return c;
    c = detail::CompareKey(StringView(ComputeDrawModeName(a.drawMode)), StringView(ComputeDrawModeName(b.drawMode)));
    if (c != 0) return c;
    c = detail::CompareKey(a.pairedGraphicsPipelineKey.View(), b.pairedGraphicsPipelineKey.View());
    if (c != 0) return c;
    return detail::CompareKey(a.computePipelineKey.View(), b.computePipelineKey.View());
}
#endif

[[nodiscard]] bool IsReservedEngineMaterialId(StringView materialId) noexcept {
    return materialId.StartsWith(StringView("Runtime2D."));
}

[[nodiscard]] bool IsValidSlotCountK(uint32_t k) noexcept {
    return k == 0u || k == 1u || k == 2u || k == 4u || k == 8u;
}

[[nodiscard]] bool IsMemberValid(const UboMemberReflection& m, uint32_t blockSize) noexcept {
    if (m.name.View().IsEmpty() || m.rows < 1u || m.rows > 4u || m.columns < 1u || m.columns > 4u || m.count < 1u) {
        return false;
    }
    if ((m.offset % 4u) != 0u || (m.size % 4u) != 0u || (m.arrayStride % 4u) != 0u || (m.matrixStride % 4u) != 0u) {
        return false;
    }
    if (m.count == 1u && m.arrayStride != 0u) return false;
    if (m.columns == 1u && (m.matrixStride != 0u || m.rowMajor)) return false;

    size_t elemMin = static_cast<size_t>(m.rows) * static_cast<size_t>(m.columns) * 4u;
    if (m.columns > 1u) {
        const size_t minorDim = m.rowMajor ? m.columns : m.rows;
        const size_t majorDim = m.rowMajor ? m.rows : m.columns;
        if (static_cast<size_t>(m.matrixStride) < minorDim * 4u) {
            return false;
        }
        size_t matBytes = 0;
        if (!CheckByteSize(majorDim, static_cast<size_t>(m.matrixStride), matBytes)) {
            return false;
        }
        if (matBytes > elemMin) {
            elemMin = matBytes;
        }
    }

    size_t minTotal = elemMin;
    if (m.count > 1u) {
        if (static_cast<size_t>(m.arrayStride) < elemMin) {
            return false;
        }
        if (!CheckByteSize(static_cast<size_t>(m.count), static_cast<size_t>(m.arrayStride), minTotal)) {
            return false;
        }
    }
    if (static_cast<size_t>(m.size) < minTotal) {
        return false;
    }
    size_t end = 0;
    if (!CheckAddSize(static_cast<size_t>(m.offset), static_cast<size_t>(m.size), end)) {
        return false;
    }
    return end <= static_cast<size_t>(blockSize);
}

// Parse reflection helpers
[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseInputsArray(CanonicalJsonReader& r, AllocatorContext alloc, uint32_t depth,
                                            Array<StageReflectionInput>& out, const char* path,
                                            ShaderPackageDiagnostic* diag) noexcept {
    out = Array<StageReflectionInput>(alloc);
    return r.ReadArray(depth, path, kMaxVertexInputLocations, [&](size_t idx, uint32_t d) noexcept -> Result<void> {
        if (!r.Consume('[')) {
            return Result<void>::Failure(MakePackageError(
                    diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected input tuple", path));
        }
        StageReflectionInput item{};
        Result<uint32_t> loc = r.ReadU32(path);
        if (loc.IsErr()) return loc.GetError();
        item.location = loc.Value();
        if (!r.Consume(',')) {
            return Result<void>::Failure(MakePackageError(
                    diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ',' in input", path));
        }
        String scalarStr;
        Result<void> sr = r.ReadString(scalarStr, false, path);
        if (sr.IsErr()) return sr;
        if (!ParseScalar(scalarStr.View(), false, item.scalar)) {
            return Result<void>::Failure(MakePackageError(
                    diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "invalid input scalar", path));
        }
        if (!r.Consume(',')) {
            return Result<void>::Failure(MakePackageError(
                    diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ',' in input", path));
        }
        Result<uint32_t> comp = r.ReadU32(path);
        if (comp.IsErr()) return comp.GetError();
        item.components = comp.Value();
        if (!r.Consume(']')) {
            return Result<void>::Failure(MakePackageError(
                    diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']' in input", path));
        }
        (void)d;
        if (item.location >= kMaxVertexInputLocations || item.components < 1u || item.components > 4u) {
            return Result<void>::Failure(MakePackageError(
                    diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument,
                    "input location or component count out of range", path, static_cast<uint32_t>(idx)));
        }
        if (out.Size() > 0 && item.location <= out[out.Size() - 1u].location) {
            return Result<void>::Failure(MakePackageError(
                    diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument,
                    "inputs must be strictly ascending by location", path, static_cast<uint32_t>(idx)));
        }
        if (!GrowArray(out) || !out.TryPushBack(item)) {
            return Result<void>::Failure(MakePackageError(
                    diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "input alloc failed", path));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseMembersArray(CanonicalJsonReader& r, AllocatorContext alloc, uint32_t depth,
                                             uint32_t blockSize, Array<UboMemberReflection>& out, const char* path,
                                             ShaderPackageDiagnostic* diag) noexcept {
    out = Array<UboMemberReflection>(alloc);
    size_t prevEnd = 0;
    return r.ReadArray(depth, path, 256u, [&](size_t idx, uint32_t) noexcept -> Result<void> {
        if (!r.Consume('[')) {
            return Result<void>::Failure(MakePackageError(
                    diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected member tuple", path));
        }
        UboMemberReflection m{};
        Result<void> nr = r.ReadString(m.name, false, path);
        if (nr.IsErr()) return nr;
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", path));
        String scalarStr;
        nr = r.ReadString(scalarStr, false, path);
        if (nr.IsErr()) return nr;
        if (!ParseScalar(scalarStr.View(), true, m.scalar)) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "invalid member scalar", path));
        }
        auto readNextU32 = [&](uint32_t& dst) noexcept -> Result<void> {
            if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", path));
            Result<uint32_t> v = r.ReadU32(path);
            if (v.IsErr()) return v.GetError();
            dst = v.Value();
            return Result<void>::Success();
        };
        if (Result<void> e = readNextU32(m.rows); e.IsErr()) return e;
        if (Result<void> e = readNextU32(m.columns); e.IsErr()) return e;
        if (Result<void> e = readNextU32(m.offset); e.IsErr()) return e;
        if (Result<void> e = readNextU32(m.size); e.IsErr()) return e;
        if (Result<void> e = readNextU32(m.count); e.IsErr()) return e;
        if (Result<void> e = readNextU32(m.arrayStride); e.IsErr()) return e;
        if (Result<void> e = readNextU32(m.matrixStride); e.IsErr()) return e;
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", path));
        Result<bool> rm = r.ReadBool(path);
        if (rm.IsErr()) return rm.GetError();
        m.rowMajor = rm.Value();
        if (!r.Consume(']')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", path));

        if (!IsMemberValid(m, blockSize)) {
            return Result<void>::Failure(MakePackageError(
                    diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument,
                    "invalid UBO member layout or out of block bounds", path, static_cast<uint32_t>(idx), m.name.View()));
        }
        if (idx > 0 && static_cast<size_t>(m.offset) < prevEnd) {
            return Result<void>::Failure(MakePackageError(
                    diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument,
                    "UBO members must be ascending and non-overlapping", path, static_cast<uint32_t>(idx), m.name.View()));
        }
        for (size_t k = 0; k < out.Size(); ++k) {
            if (out[k].name.View() == m.name.View()) {
                return Result<void>::Failure(MakePackageError(
                        diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::DuplicateKey,
                        "duplicate UBO member name", path, static_cast<uint32_t>(idx), m.name.View()));
            }
        }
        size_t memberEnd = 0;
        if (!CheckAddSize(static_cast<size_t>(m.offset), static_cast<size_t>(m.size), memberEnd)) {
            return Result<void>::Failure(MakePackageError(
                    diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::Overflow,
                    "UBO member offset+size overflow", path, static_cast<uint32_t>(idx), m.name.View()));
        }
        prevEnd = memberEnd;
        if (!GrowArray(out) || !out.TryPushBack(std::move(m))) {
            return Result<void>::Failure(MakePackageError(
                    diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "member alloc failed", path));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseStageResourcesArray(CanonicalJsonReader& r, AllocatorContext alloc, uint32_t depth,
                                                    Array<StageReflectionResource>& out, const char* path,
                                                    ShaderPackageDiagnostic* diag) noexcept {
    out = Array<StageReflectionResource>(alloc);
    return r.ReadArray(depth, path, 64u, [&](size_t idx, uint32_t d) noexcept -> Result<void> {
        if (!r.Consume('[')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected resource tuple", path));
        StageReflectionResource item{};
        Result<uint32_t> g = r.ReadU32(path);
        if (g.IsErr()) return g.GetError();
        item.group = g.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", path));
        Result<uint32_t> b = r.ReadU32(path);
        if (b.IsErr()) return b.GetError();
        item.binding = b.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", path));
        String kindStr;
        Result<void> kr = r.ReadString(kindStr, false, path);
        if (kr.IsErr()) return kr;
        if (!ParseResourceKind(kindStr.View(), item.kind)) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "unsupported resource kind", path));
        }
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", path));
        Result<uint32_t> sz = r.ReadU32(path);
        if (sz.IsErr()) return sz.GetError();
        item.byteSize = sz.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", path));
        Result<void> mr = ParseMembersArray(r, alloc, d, item.byteSize, item.members, path, diag);
        if (mr.IsErr()) return mr;
        if (!r.Consume(']')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", path));

        if (item.group >= kMaxDescriptorGroups || item.binding >= kMaxDescriptorBindings) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "resource group or binding out of range", path, static_cast<uint32_t>(idx)));
        }
        if (!IsBufferResourceKind(item.kind)) {
            if (item.byteSize != 0u || !item.members.IsEmpty()) {
                return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "non-buffer resource must have byteSize=0 and empty members", path, static_cast<uint32_t>(idx)));
            }
        } else if (item.byteSize == 0u) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "buffer resource requires byteSize > 0", path, static_cast<uint32_t>(idx)));
        }
        if (out.Size() > 0 && CompareGroupBinding(out[out.Size() - 1u].group, out[out.Size() - 1u].binding,
                                                  item.group, item.binding) >= 0) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "resources must be strictly ascending by (group,binding)", path, static_cast<uint32_t>(idx)));
        }
        if (!GrowArray(out) || !out.TryPushBack(std::move(item))) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "resource alloc failed", path));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] const StageReflectionResource* FindStageResource(const Array<StageReflectionResource>& res,
                                                               uint32_t group, uint32_t binding) noexcept {
    for (size_t i = 0; i < res.Size(); ++i) {
        if (res[i].group == group && res[i].binding == binding) {
            return res.TryGet(i);
        }
    }
    return nullptr;
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseStageReflectionBlocks(
        CanonicalJsonReader& r, AllocatorContext alloc, uint32_t d,
        Array<StageReflectionBlock>& outBlocks, ShaderPackageDiagnostic* diag) noexcept {
    return r.ReadArray(d, "reflection.blocks", 64u, [&](size_t idx, uint32_t) noexcept -> Result<void> {
        if (!r.Consume('[')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected block tuple", "reflection.blocks"));
        StageReflectionBlock b{};
        Result<uint32_t> gv = r.ReadU32("reflection.blocks");
        if (gv.IsErr()) return gv.GetError();
        b.group = gv.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "reflection.blocks"));
        Result<uint32_t> bv = r.ReadU32("reflection.blocks");
        if (bv.IsErr()) return bv.GetError();
        b.binding = bv.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "reflection.blocks"));
        Result<void> nr = r.ReadString(b.name, false, "reflection.blocks");
        if (nr.IsErr()) return nr;
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "reflection.blocks"));
        Result<bool> opt = r.ReadBool("reflection.blocks");
        if (opt.IsErr()) return opt.GetError();
        b.mayOptimize = opt.Value();
        if (!r.Consume(']')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", "reflection.blocks"));
        if (outBlocks.Size() > 0 &&
            CompareGroupBinding(outBlocks[outBlocks.Size() - 1u].group,
                                outBlocks[outBlocks.Size() - 1u].binding, b.group, b.binding) >= 0) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "blocks must be strictly ascending", "reflection.blocks", static_cast<uint32_t>(idx)));
        }
        if (!GrowArray(outBlocks) || !outBlocks.TryPushBack(std::move(b))) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "block alloc failed", "reflection.blocks"));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] Result<void> RequireEmptyMetalBindings(CanonicalJsonReader& r, AllocatorContext alloc,
                                                     ShaderPackageDiagnostic* diag) noexcept {
    if (!r.Consume('[') || !r.Consume(']')) {
        return Result<void>::Failure(MakePackageError(
                diag, alloc, ShaderPackageErrorCode::Target, ErrorCode::IncompatibleContent,
                "WebGL2 requires an empty Metal binding table", "metalBindings"));
    }
    return Result<void>::Success();
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseStageReflectionMetal(
        CanonicalJsonReader& r, AllocatorContext alloc, uint32_t d,
        Array<StageMetalBinding>& outMetal, ShaderPackageDiagnostic* diag) noexcept {
    return r.ReadArray(d, "reflection.metalBindings", 64u, [&](size_t idx, uint32_t) noexcept -> Result<void> {
        if (!r.Consume('[')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected metalBinding tuple", "reflection.metalBindings"));
        StageMetalBinding mb{};
        Result<uint32_t> gv = r.ReadU32("reflection.metalBindings");
        if (gv.IsErr()) return gv.GetError();
        mb.group = gv.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "reflection.metalBindings"));
        Result<uint32_t> bv = r.ReadU32("reflection.metalBindings");
        if (bv.IsErr()) return bv.GetError();
        mb.binding = bv.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "reflection.metalBindings"));
        Result<uint32_t> ev = r.ReadU32("reflection.metalBindings");
        if (ev.IsErr()) return ev.GetError();
        mb.element = ev.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "reflection.metalBindings"));
        String kindStr;
        Result<void> kr = r.ReadString(kindStr, false, "reflection.metalBindings");
        if (kr.IsErr()) return kr;
        if (!ParseResourceKind(kindStr.View(), mb.kind)) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "invalid metalBinding kind", "reflection.metalBindings"));
        }
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "reflection.metalBindings"));
        Result<uint32_t> iv = r.ReadU32("reflection.metalBindings");
        if (iv.IsErr()) return iv.GetError();
        mb.index = iv.Value();
        if (!r.Consume(']')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", "reflection.metalBindings"));
        if (mb.element != 0u) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "metalBinding element must be 0", "reflection.metalBindings", static_cast<uint32_t>(idx)));
        }
        if (outMetal.Size() > 0) {
            const StageMetalBinding& prev = outMetal[outMetal.Size() - 1u];
            const int ord = CompareGroupBinding(prev.group, prev.binding, mb.group, mb.binding);
            if (ord > 0 || (ord == 0 && prev.element >= mb.element)) {
                return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "metalBindings must be strictly ascending", "reflection.metalBindings", static_cast<uint32_t>(idx)));
            }
        }
        if (!GrowArray(outMetal) || !outMetal.TryPushBack(mb)) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "metalBinding alloc failed", "reflection.metalBindings"));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseStageReflectionPairs(
        CanonicalJsonReader& r, AllocatorContext alloc, uint32_t d,
        Array<StageReflectionPair>& outPairs,
        ShaderPackageDiagnostic* diag) noexcept {
    return r.ReadArray(d, "reflection.pairs", 64u, [&](size_t idx, uint32_t) noexcept -> Result<void> {
        if (!r.Consume('[')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected pair tuple", "reflection.pairs"));
        StageReflectionPair p{};
        Result<uint32_t> ig = r.ReadU32("reflection.pairs");
        if (ig.IsErr()) return ig.GetError();
        p.imageGroup = ig.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "reflection.pairs"));
        Result<uint32_t> ib = r.ReadU32("reflection.pairs");
        if (ib.IsErr()) return ib.GetError();
        p.imageBinding = ib.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "reflection.pairs"));
        Result<uint32_t> sg = r.ReadU32("reflection.pairs");
        if (sg.IsErr()) return sg.GetError();
        p.samplerGroup = sg.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "reflection.pairs"));
        Result<uint32_t> sb = r.ReadU32("reflection.pairs");
        if (sb.IsErr()) return sb.GetError();
        p.samplerBinding = sb.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "reflection.pairs"));
        // Canonical JSON lists stages before target. Validate backend-dependent
        // names only in ValidateStagesV2, once the full target tuple is known.
        Result<void> nr = r.ReadString(p.name, true, "reflection.pairs");
        if (nr.IsErr()) return nr;
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "reflection.pairs"));
        Result<bool> opt = r.ReadBool("reflection.pairs");
        if (opt.IsErr()) return opt.GetError();
        p.mayOptimize = opt.Value();
        if (!r.Consume(']')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", "reflection.pairs"));

        if (outPairs.Size() > 0) {
            const StageReflectionPair& prev = outPairs[outPairs.Size() - 1u];
            if (ComparePair4(prev.imageGroup, prev.imageBinding, prev.samplerGroup, prev.samplerBinding,
                             p.imageGroup, p.imageBinding, p.samplerGroup, p.samplerBinding) >= 0) {
                return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "pairs must be strictly ascending", "reflection.pairs", static_cast<uint32_t>(idx)));
            }
        }
        if (!GrowArray(outPairs) || !outPairs.TryPushBack(std::move(p))) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "pair alloc failed", "reflection.pairs"));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseStageReflection(CanonicalJsonReader& r, AllocatorContext alloc, uint32_t depth,
                                                StageReflection& out, const char* path,
                                                ShaderPackageDiagnostic* diag) noexcept {
    StageReflection refl{};
    refl.inputs = Array<StageReflectionInput>(alloc);
    refl.resources = Array<StageReflectionResource>(alloc);
    refl.blocks = Array<StageReflectionBlock>(alloc);
    refl.pairs = Array<StageReflectionPair>(alloc);
    refl.metalBindings = Array<StageMetalBinding>(alloc);
    bool hasBlocks = false, hasLayout = false, hasMetal = false, hasPairs = false;

    Result<void> objRes = r.ReadObject(depth, path, [&](StringView key, uint32_t d) noexcept -> Result<void> {
        if (key == StringView("blocks")) {
            hasBlocks = true;
            return ParseStageReflectionBlocks(r, alloc, d, refl.blocks, diag);
        }
        if (key == StringView("layout")) {
            hasLayout = true;
            bool hasInputs = false, hasResources = false;
            Result<void> lr = r.ReadObject(d, "reflection.layout", [&](StringView lk, uint32_t ld) noexcept -> Result<void> {
                if (lk == StringView("inputs")) {
                    hasInputs = true;
                    return ParseInputsArray(r, alloc, ld, refl.inputs, "reflection.layout.inputs", diag);
                }
                if (lk == StringView("resources")) {
                    hasResources = true;
                    return ParseStageResourcesArray(r, alloc, ld, refl.resources, "reflection.layout.resources", diag);
                }
                return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "unknown field in reflection.layout", "reflection.layout", 0, lk));
            });
            if (lr.IsErr()) return lr;
            if (!hasInputs || !hasResources) {
                return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "reflection.layout missing inputs or resources", "reflection.layout"));
            }
            return Result<void>::Success();
        }
        if (key == StringView("metalBindings")) {
            hasMetal = true;
            if (kWebShipping) return RequireEmptyMetalBindings(r, alloc, diag);
            return ParseStageReflectionMetal(r, alloc, d, refl.metalBindings, diag);
        }
        if (key == StringView("pairs")) {
            hasPairs = true;
            return ParseStageReflectionPairs(r, alloc, d, refl.pairs, diag);
        }
        return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "unknown field in reflection", path, 0, key));
    });
    if (objRes.IsErr()) return objRes;
    if (!hasBlocks || !hasLayout || !hasMetal || !hasPairs) {
        return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "reflection missing required fields", path));
    }
    // Stage and backend constraints are applied by ValidateStagesV2 after parsing.
    // Verify blocks <-> buffer resources 1-to-1 and pairs -> (texture,sampler) resources.
    size_t bufferResourceCount = 0;
    for (size_t i = 0; i < refl.resources.Size(); ++i) {
        if (refl.resources[i].kind == ReflectionResourceKind::Buffer) {
            ++bufferResourceCount;
        }
    }
    if (refl.blocks.Size() != bufferResourceCount) {
        return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Stage, ErrorCode::IncompatibleContent, "reflection blocks count must match buffer resources in layout.resources", "reflection.blocks"));
    }
    for (size_t i = 0; i < refl.blocks.Size(); ++i) {
        const StageReflectionResource* res = FindStageResource(refl.resources, refl.blocks[i].group, refl.blocks[i].binding);
        if (res == nullptr || res->kind != ReflectionResourceKind::Buffer) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Stage, ErrorCode::IncompatibleContent, "reflection block does not resolve to buffer resource", "reflection.blocks", static_cast<uint32_t>(i)));
        }
    }
    for (size_t i = 0; i < refl.pairs.Size(); ++i) {
        const StageReflectionResource* img = FindStageResource(refl.resources, refl.pairs[i].imageGroup, refl.pairs[i].imageBinding);
        const StageReflectionResource* smp = FindStageResource(refl.resources, refl.pairs[i].samplerGroup, refl.pairs[i].samplerBinding);
        if (img == nullptr || img->kind != ReflectionResourceKind::Texture ||
            smp == nullptr || smp->kind != ReflectionResourceKind::Sampler) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Stage, ErrorCode::IncompatibleContent, "reflection pair does not resolve to (texture,sampler) resources", "reflection.pairs", static_cast<uint32_t>(i)));
        }
    }
    out = std::move(refl);
    return Result<void>::Success();
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseRequestDefinesArray(
        CanonicalJsonReader& r, AllocatorContext alloc, uint32_t d,
        Array<DefinePair>& outDefines, ShaderPackageDiagnostic* diag) noexcept {
    return r.ReadArray(d, "request.defines", 256u, [&](size_t idx, uint32_t) noexcept -> Result<void> {
        if (!r.Consume('[')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected define tuple", "request.defines"));
        DefinePair dp{};
        Result<void> dr = r.ReadString(dp.name, false, "request.defines");
        if (dr.IsErr()) return dr;
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "request.defines"));
        dr = r.ReadString(dp.value, true, "request.defines");
        if (dr.IsErr()) return dr;
        if (!r.Consume(']')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", "request.defines"));
        if (outDefines.Size() > 0 && detail::CompareKey(outDefines[outDefines.Size() - 1u].name.View(), dp.name.View()) >= 0) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "defines must be strictly ascending by name", "request.defines", static_cast<uint32_t>(idx)));
        }
        if (!GrowArray(outDefines) || !outDefines.TryPushBack(std::move(dp))) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "define alloc failed", "request.defines"));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseRequestDepsArray(
        CanonicalJsonReader& r, AllocatorContext alloc, uint32_t d,
        Array<PathDigestPair>& outDeps, ShaderPackageDiagnostic* diag) noexcept {
    return r.ReadArray(d, "request.dependencies", 256u, [&](size_t idx, uint32_t) noexcept -> Result<void> {
        if (!r.Consume('[')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected dependency tuple", "request.dependencies"));
        PathDigestPair dep{};
        Result<void> dr = r.ReadString(dep.path, false, "request.dependencies");
        if (dr.IsErr()) return dr;
        if (!IsValidPackageRelativePath(dep.path.View())) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Artifact, ErrorCode::InvalidArgument, "invalid dependency relative path", "request.dependencies", static_cast<uint32_t>(idx), dep.path.View()));
        }
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "request.dependencies"));
        dr = r.ReadStrictDigest(dep.sha256, nullptr, "request.dependencies");
        if (dr.IsErr()) return dr;
        if (!r.Consume(']')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", "request.dependencies"));
        if (outDeps.Size() > 0 && detail::CompareKey(outDeps[outDeps.Size() - 1u].path.View(), dep.path.View()) >= 0) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "dependencies must be strictly ascending by path", "request.dependencies", static_cast<uint32_t>(idx)));
        }
        if (!GrowArray(outDeps) || !outDeps.TryPushBack(std::move(dep))) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "dep alloc failed", "request.dependencies"));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseRequestOptionsArray(
        CanonicalJsonReader& r, AllocatorContext alloc, uint32_t d,
        Array<ToolOptionRecord>& outOpts, ShaderPackageDiagnostic* diag) noexcept {
    return r.ReadArray(d, "request.options", 64u, [&](size_t, uint32_t od) noexcept -> Result<void> {
        if (!r.Consume('[')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected option tuple", "request.options"));
        ToolOptionRecord opt{};
        opt.args = Array<String>(alloc);
        Result<void> tr = r.ReadString(opt.toolName, false, "request.options");
        if (tr.IsErr()) return tr;
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "request.options"));
        tr = r.ReadArray(od, "request.options.args", 128u, [&](size_t, uint32_t) noexcept -> Result<void> {
            String arg;
            Result<void> ar = r.ReadString(arg, true, "request.options.args");
            if (ar.IsErr()) return ar;
            if (!GrowArray(opt.args) || !opt.args.TryPushBack(std::move(arg))) {
                return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "arg alloc failed", "request.options.args"));
            }
            return Result<void>::Success();
        });
        if (tr.IsErr()) return tr;
        if (!r.Consume(']')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", "request.options"));
        if (!GrowArray(outOpts) || !outOpts.TryPushBack(std::move(opt))) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "opt alloc failed", "request.options"));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseRequestToolsArray(
        CanonicalJsonReader& r, AllocatorContext alloc, uint32_t d,
        Array<ToolRecord>& outTools, ShaderPackageDiagnostic* diag) noexcept {
    return r.ReadArray(d, "request.tools", 32u, [&](size_t idx, uint32_t) noexcept -> Result<void> {
        if (!r.Consume('[')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected tool tuple", "request.tools"));
        ToolRecord t{};
        Result<void> tr = r.ReadString(t.name, false, "request.tools");
        if (tr.IsErr()) return tr;
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "request.tools"));
        tr = r.ReadString(t.version, false, "request.tools");
        if (tr.IsErr()) return tr;
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "request.tools"));
        tr = r.ReadStrictDigest(t.sha256, nullptr, "request.tools");
        if (tr.IsErr()) return tr;
        if (!r.Consume(']')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", "request.tools"));
        if (outTools.Size() > 0 && detail::CompareKey(outTools[outTools.Size() - 1u].name.View(), t.name.View()) >= 0) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "tools must be strictly ascending by name", "request.tools", static_cast<uint32_t>(idx)));
        }
        if (!GrowArray(outTools) || !outTools.TryPushBack(std::move(t))) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "tool alloc failed", "request.tools"));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseStageRequest(CanonicalJsonReader& r, AllocatorContext alloc, uint32_t depth,
                                             StageRequestV2& out, const char* path,
                                             ShaderPackageDiagnostic* diag) noexcept {
    StageRequestV2 req{};
    req.dependencies = Array<PathDigestPair>(alloc);
    req.defines = Array<DefinePair>(alloc);
    req.tools = Array<ToolRecord>(alloc);
    req.options = Array<ToolOptionRecord>(alloc);
    bool hasDefines = false, hasDeps = false, hasOpts = false, hasShaderId = false;
    bool hasSource = false, hasSourceEntry = false, hasTools = false;

    Result<void> res = r.ReadObject(depth, path, [&](StringView key, uint32_t d) noexcept -> Result<void> {
        if (key == StringView("defines")) {
            hasDefines = true;
            return ParseRequestDefinesArray(r, alloc, d, req.defines, diag);
        }
        if (key == StringView("dependencies")) {
            hasDeps = true;
            return ParseRequestDepsArray(r, alloc, d, req.dependencies, diag);
        }
        if (key == StringView("options")) {
            hasOpts = true;
            return ParseRequestOptionsArray(r, alloc, d, req.options, diag);
        }
        if (key == StringView("shaderId")) {
            hasShaderId = true;
            return r.ReadString(req.shaderId, false, "request.shaderId");
        }
        if (key == StringView("source")) {
            hasSource = true;
            if (!r.Consume('[')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected source tuple", "request.source"));
            Result<void> sr = r.ReadString(req.source.path, false, "request.source");
            if (sr.IsErr()) return sr;
            if (!IsValidPackageRelativePath(req.source.path.View())) {
                return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Artifact, ErrorCode::InvalidArgument, "invalid source relative path", "request.source", 0, req.source.path.View()));
            }
            if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "request.source"));
            sr = r.ReadStrictDigest(req.source.sha256, nullptr, "request.source");
            if (sr.IsErr()) return sr;
            if (!r.Consume(']')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", "request.source"));
            return Result<void>::Success();
        }
        if (key == StringView("sourceEntry")) {
            hasSourceEntry = true;
            return r.ReadString(req.sourceEntry, false, "request.sourceEntry");
        }
        if (key == StringView("tools")) {
            hasTools = true;
            return ParseRequestToolsArray(r, alloc, d, req.tools, diag);
        }
        return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "unknown field in request", path, 0, key));
    });
    if (res.IsErr()) return res;
    if (!hasDefines || !hasDeps || !hasOpts || !hasShaderId || !hasSource || !hasSourceEntry || !hasTools) {
        return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "request missing required fields", path));
    }
    if (req.tools.IsEmpty()) {
        return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "request tools must be non-empty", "request.tools"));
    }
    // Check source is not duplicated in dependencies, and options tool names exist in tools.
    for (size_t i = 0; i < req.dependencies.Size(); ++i) {
        if (req.dependencies[i].path.View() == req.source.path.View()) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "request dependencies must exclude primary source", "request.dependencies", static_cast<uint32_t>(i)));
        }
    }
    for (size_t i = 0; i < req.options.Size(); ++i) {
        bool foundTool = false;
        for (size_t j = 0; j < req.tools.Size(); ++j) {
            if (req.tools[j].name.View() == req.options[i].toolName.View()) {
                foundTool = true;
                break;
            }
        }
        if (!foundTool) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "request option references undeclared tool", "request.options", static_cast<uint32_t>(i), req.options[i].toolName.View()));
        }
    }
    out = std::move(req);
    return Result<void>::Success();
}

[[nodiscard]] Result<void> ParseAliasesArray(CanonicalJsonReader& r, AllocatorContext alloc, uint32_t depth,
                                             Array<ProgramBindingAlias>& out, const char* path,
                                             ShaderPackageDiagnostic* diag) noexcept {
    out = Array<ProgramBindingAlias>(alloc);
    return r.ReadArray(depth, path, 4u, [&](size_t idx, uint32_t) noexcept -> Result<void> {
        if (!r.Consume('[')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected alias tuple", path));
        ProgramBindingAlias a{};
        Result<uint32_t> sb = r.ReadU32(path);
        if (sb.IsErr()) return sb.GetError();
        a.stageBit = sb.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", path));
        Result<void> nr = r.ReadString(a.name, true, path);
        if (nr.IsErr()) return nr;
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", path));
        Result<bool> opt = r.ReadBool(path);
        if (opt.IsErr()) return opt.GetError();
        a.mayOptimize = opt.Value();
        if (!r.Consume(']')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", path));
        if (a.stageBit != 1u && a.stageBit != 2u && a.stageBit != 4u) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Program, ErrorCode::InvalidArgument, "alias stageBit must be 1, 2, or 4", path, static_cast<uint32_t>(idx)));
        }
        if (out.Size() > 0 && a.stageBit <= out[out.Size() - 1u].stageBit) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Program, ErrorCode::InvalidArgument, "aliases must be strictly ascending by stageBit", path, static_cast<uint32_t>(idx)));
        }
        if (!GrowArray(out) || !out.TryPushBack(std::move(a))) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "alias alloc failed", path));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseMappingBlocksArray(
        CanonicalJsonReader& r, AllocatorContext alloc, uint32_t d,
        Array<ProgramBlockMapping>& outBlocks, ShaderPackageDiagnostic* diag) noexcept {
    return r.ReadArray(d, "program.mapping.blocks", 64u, [&](size_t, uint32_t bd) noexcept -> Result<void> {
        if (!r.Consume('[')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected mapping block tuple", "program.mapping.blocks"));
        ProgramBlockMapping b{};
        Result<uint32_t> gv = r.ReadU32("program.mapping.blocks");
        if (gv.IsErr()) return gv.GetError();
        b.group = gv.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "program.mapping.blocks"));
        Result<uint32_t> bv = r.ReadU32("program.mapping.blocks");
        if (bv.IsErr()) return bv.GetError();
        b.binding = bv.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "program.mapping.blocks"));
        Result<uint32_t> pv = r.ReadU32("program.mapping.blocks");
        if (pv.IsErr()) return pv.GetError();
        b.point = pv.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "program.mapping.blocks"));
        Result<void> ar = ParseAliasesArray(r, alloc, bd, b.aliases, "program.mapping.blocks.aliases", diag);
        if (ar.IsErr()) return ar;
        if (!r.Consume(']')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", "program.mapping.blocks"));
        if (!GrowArray(outBlocks) || !outBlocks.TryPushBack(std::move(b))) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "mapping block alloc failed", "program.mapping.blocks"));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseMappingMetalArray(
        CanonicalJsonReader& r, AllocatorContext alloc, uint32_t d,
        Array<ProgramMetalBinding>& outMetal, ShaderPackageDiagnostic* diag) noexcept {
    return r.ReadArray(d, "program.mapping.metalBindings", 128u, [&](size_t, uint32_t) noexcept -> Result<void> {
        if (!r.Consume('[')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected metal binding tuple", "program.mapping.metalBindings"));
        ProgramMetalBinding mb{};
        Result<uint32_t> sb = r.ReadU32("program.mapping.metalBindings");
        if (sb.IsErr()) return sb.GetError();
        mb.stageBit = sb.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "program.mapping.metalBindings"));
        Result<uint32_t> gv = r.ReadU32("program.mapping.metalBindings");
        if (gv.IsErr()) return gv.GetError();
        mb.group = gv.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "program.mapping.metalBindings"));
        Result<uint32_t> bv = r.ReadU32("program.mapping.metalBindings");
        if (bv.IsErr()) return bv.GetError();
        mb.binding = bv.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "program.mapping.metalBindings"));
        Result<uint32_t> ev = r.ReadU32("program.mapping.metalBindings");
        if (ev.IsErr()) return ev.GetError();
        mb.element = ev.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "program.mapping.metalBindings"));
        String kindStr;
        Result<void> kr = r.ReadString(kindStr, false, "program.mapping.metalBindings");
        if (kr.IsErr()) return kr;
        if (!ParseResourceKind(kindStr.View(), mb.kind)) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "invalid metal binding kind", "program.mapping.metalBindings"));
        }
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "program.mapping.metalBindings"));
        Result<uint32_t> iv = r.ReadU32("program.mapping.metalBindings");
        if (iv.IsErr()) return iv.GetError();
        mb.index = iv.Value();
        if (!r.Consume(']')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", "program.mapping.metalBindings"));
        if (!GrowArray(outMetal) || !outMetal.TryPushBack(mb)) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "metal alloc failed", "program.mapping.metalBindings"));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseMappingPairsArray(
        CanonicalJsonReader& r, AllocatorContext alloc, uint32_t d,
        Array<ProgramPairMapping>& outPairs, ShaderPackageDiagnostic* diag) noexcept {
    return r.ReadArray(d, "program.mapping.pairs", 64u, [&](size_t, uint32_t pd) noexcept -> Result<void> {
        if (!r.Consume('[')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected mapping pair tuple", "program.mapping.pairs"));
        ProgramPairMapping p{};
        Result<uint32_t> ig = r.ReadU32("program.mapping.pairs");
        if (ig.IsErr()) return ig.GetError();
        p.imageGroup = ig.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "program.mapping.pairs"));
        Result<uint32_t> ib = r.ReadU32("program.mapping.pairs");
        if (ib.IsErr()) return ib.GetError();
        p.imageBinding = ib.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "program.mapping.pairs"));
        Result<uint32_t> sg = r.ReadU32("program.mapping.pairs");
        if (sg.IsErr()) return sg.GetError();
        p.samplerGroup = sg.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "program.mapping.pairs"));
        Result<uint32_t> sb = r.ReadU32("program.mapping.pairs");
        if (sb.IsErr()) return sb.GetError();
        p.samplerBinding = sb.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "program.mapping.pairs"));
        Result<uint32_t> uv = r.ReadU32("program.mapping.pairs");
        if (uv.IsErr()) return uv.GetError();
        p.unit = uv.Value();
        if (!r.Consume(',')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "program.mapping.pairs"));
        Result<void> ar = ParseAliasesArray(r, alloc, pd, p.aliases, "program.mapping.pairs.aliases", diag);
        if (ar.IsErr()) return ar;
        if (!r.Consume(']')) return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", "program.mapping.pairs"));
        if (!GrowArray(outPairs) || !outPairs.TryPushBack(std::move(p))) {
            return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "mapping pair alloc failed", "program.mapping.pairs"));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseProgramMapping(CanonicalJsonReader& r, AllocatorContext alloc, uint32_t depth,
                                               ProgramMapping& out, const char* path,
                                               ShaderPackageDiagnostic* diag) noexcept {
    ProgramMapping m{};
    m.blocks = Array<ProgramBlockMapping>(alloc);
    m.pairs = Array<ProgramPairMapping>(alloc);
    m.metalBindings = Array<ProgramMetalBinding>(alloc);
    bool hasBlocks = false, hasMetal = false, hasPairs = false;
    Result<void> res = r.ReadObject(depth, path, [&](StringView key, uint32_t d) noexcept -> Result<void> {
        if (key == StringView("blocks")) {
            hasBlocks = true;
            return ParseMappingBlocksArray(r, alloc, d, m.blocks, diag);
        }
        if (key == StringView("metalBindings")) {
            hasMetal = true;
            if (kWebShipping) return RequireEmptyMetalBindings(r, alloc, diag);
            return ParseMappingMetalArray(r, alloc, d, m.metalBindings, diag);
        }
        if (key == StringView("pairs")) {
            hasPairs = true;
            return ParseMappingPairsArray(r, alloc, d, m.pairs, diag);
        }
        return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "unknown field in program.mapping", path, 0, key));
    });
    if (res.IsErr()) return res;
    if (!hasBlocks || !hasMetal || !hasPairs) {
        return Result<void>::Failure(MakePackageError(diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "program.mapping missing required fields", path));
    }
    out = std::move(m);
    return Result<void>::Success();
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseSortedKeyArray(CanonicalJsonReader& r, AllocatorContext alloc, uint32_t depth,
                                               Array<String>& out, const char* path,
                                               ShaderPackageDiagnostic* diag) noexcept {
    out = Array<String>(alloc);
    return r.ReadArray(depth, path, kMaxShaderPackageTableItems, [&](size_t idx, uint32_t) noexcept -> Result<void> {
        Digest32 d{};
        String key;
        Result<void> kr = r.ReadStrictDigest(d, &key, path);
        if (kr.IsErr()) return kr;
        if (out.Size() > 0 && detail::CompareKey(out[out.Size() - 1u].View(), key.View()) >= 0) {
            return Result<void>::Failure(MakePackageError(
                    diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument,
                    "derived key array must be strictly ascending without duplicates", path, static_cast<uint32_t>(idx), key.View()));
        }
        if (!GrowArray(out) || !out.TryPushBack(std::move(key))) {
            return Result<void>::Failure(MakePackageError(
                    diag, alloc, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "key array alloc failed", path));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] bool StringArraysEqual(const Array<String>& a, const Array<String>& b) noexcept {
    if (a.Size() != b.Size()) return false;
    for (size_t i = 0; i < a.Size(); ++i) {
        if (a[i].View() != b[i].View()) return false;
    }
    return true;
}

[[nodiscard]] bool PushUniqueSortedString(AllocatorContext alloc, Array<String>& arr, StringView value) noexcept {
    const size_t pos = detail::LowerBound(arr, [&](const String& s) noexcept {
        return detail::CompareKey(s.View(), value) < 0;
    });
    if (pos < arr.Size() && arr[pos].View() == value) {
        return true;
    }
    if (!GrowArray(arr)) return false;
    String copy(alloc);
    if (!copy.TryAssign(value)) return false;
    if (!arr.TryPushBack(std::move(copy))) return false;
    for (size_t i = arr.Size() - 1u; i > pos; --i) {
        String tmp = std::move(arr.Data()[i]);
        arr.Data()[i] = std::move(arr.Data()[i - 1u]);
        arr.Data()[i - 1u] = std::move(tmp);
    }
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// Public Helper Functions
// ---------------------------------------------------------------------------

bool ResolveTargetBackendProfile(StringView target, StringView backendName, TargetBackendProfile& outProfile) noexcept {
    const rhi::GraphicsProfile profile = rhi::ResolveGraphicsProfile(target, backendName);
    if constexpr (kWebShipping) {
        if (profile != rhi::GraphicsProfile::WebWebGL2) return false;
    }
    // The views outlive the caller's strings, including moves of a parsed manifest.
    switch (profile) {
        case rhi::GraphicsProfile::WebWebGL2: target = "web"; backendName = "WebGL2"; break;
        case rhi::GraphicsProfile::AndroidGLES3: target = "android"; backendName = "GLES3"; break;
        case rhi::GraphicsProfile::AndroidVulkan: target = "android"; backendName = "Vulkan"; break;
        case rhi::GraphicsProfile::WindowsD3D12: target = "windows"; backendName = "D3D12"; break;
        case rhi::GraphicsProfile::IosMetal: target = "ios"; backendName = "Metal"; break;
        default: return false;
    }
    const rhi::BackendType backend = rhi::GraphicsBackend(profile);
    const bool metal = backend == rhi::BackendType::Metal;
    outProfile = {target, backendName, metal ? kMetalBundleVersion : kShaderBundleVersion,
                  backend, ExpectedPayloadFormatForBackend(backend),
                  backend == rhi::BackendType::WebGL2, metal, profile};
    return true;
}

bool IsValidPackageRelativePath(StringView path) noexcept {
    if (path.IsEmpty() || path.Data()[0] == '/' || path.Data()[path.Size() - 1u] == '/') {
        return false;
    }
    size_t segStart = 0;
    for (size_t i = 0; i <= path.Size(); ++i) {
        const bool isSep = (i == path.Size()) || (path.Data()[i] == '/');
        if (!isSep) {
            const unsigned char c = static_cast<unsigned char>(path.Data()[i]);
            if (c < 0x20u || c == 0x7Fu || c == '\\' || c == ':' || c == '%') {
                return false;
            }
            continue;
        }
        const size_t segLen = i - segStart;
        if (segLen == 0u) {
            return false; // empty segment ("//")
        }
        if ((segLen == 1u && path.Data()[segStart] == '.') ||
            (segLen == 2u && path.Data()[segStart] == '.' && path.Data()[segStart + 1u] == '.')) {
            return false;
        }
        segStart = i + 1u;
    }
    return true;
}

bool IsValidBuildId(StringView buildId) noexcept {
    if (buildId.IsEmpty() || buildId.Size() > 63u) {
        return false;
    }
    for (size_t i = 0; i < buildId.Size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(buildId.Data()[i]);
        if (c < 0x20u || c == 0x7Fu) {
            return false;
        }
    }
    return true;
}

bool ParseStrictLowerHexDigest(StringView hex, Digest32& outDigest) noexcept {
    if (hex.Size() != 64u) {
        return false;
    }
    uint8_t acc = 0;
    for (size_t i = 0; i < 32u; ++i) {
        const char c0 = hex.Data()[i * 2u];
        const char c1 = hex.Data()[i * 2u + 1u];
        int hi = -1;
        int lo = -1;
        if (c0 >= '0' && c0 <= '9') hi = c0 - '0';
        else if (c0 >= 'a' && c0 <= 'f') hi = 10 + (c0 - 'a');
        if (c1 >= '0' && c1 <= '9') lo = c1 - '0';
        else if (c1 >= 'a' && c1 <= 'f') lo = 10 + (c1 - 'a');
        if (hi < 0 || lo < 0) {
            return false;
        }
        const uint8_t b = static_cast<uint8_t>((hi << 4) | lo);
        outDigest.bytes[i] = b;
        acc |= b;
    }
    return acc != 0u;
}

uint32_t PackageVertexFormatByteSize(PackageVertexFormat fmt) noexcept {
    switch (fmt) {
        case PackageVertexFormat::Float32: return 4u;
        case PackageVertexFormat::Float32x2: return 8u;
        case PackageVertexFormat::Float32x3: return 12u;
        case PackageVertexFormat::Float32x4: return 16u;
        case PackageVertexFormat::Uint8x4: return 4u;
        case PackageVertexFormat::Uint16x2: return 4u;
        case PackageVertexFormat::Uint16x4: return 8u;
        case PackageVertexFormat::Uint32: return 4u;
        case PackageVertexFormat::Unorm8x4: return 4u;
    }
    return 0u;
}

uint32_t PackageVertexFormatComponents(PackageVertexFormat fmt) noexcept {
    switch (fmt) {
        case PackageVertexFormat::Float32: return 1u;
        case PackageVertexFormat::Float32x2: return 2u;
        case PackageVertexFormat::Float32x3: return 3u;
        case PackageVertexFormat::Float32x4: return 4u;
        case PackageVertexFormat::Uint8x4: return 4u;
        case PackageVertexFormat::Uint16x2: return 2u;
        case PackageVertexFormat::Uint16x4: return 4u;
        case PackageVertexFormat::Uint32: return 1u;
        case PackageVertexFormat::Unorm8x4: return 4u;
    }
    return 0u;
}

ReflectionScalar PackageVertexFormatScalar(PackageVertexFormat fmt) noexcept {
    switch (fmt) {
        case PackageVertexFormat::Float32:
        case PackageVertexFormat::Float32x2:
        case PackageVertexFormat::Float32x3:
        case PackageVertexFormat::Float32x4:
        case PackageVertexFormat::Unorm8x4:
            return ReflectionScalar::F32;
        case PackageVertexFormat::Uint8x4:
        case PackageVertexFormat::Uint16x2:
        case PackageVertexFormat::Uint16x4:
        case PackageVertexFormat::Uint32:
            return ReflectionScalar::U32;
    }
    return ReflectionScalar::F32;
}

bool PackageVertexFormatIsNormalized(PackageVertexFormat fmt) noexcept {
    return fmt == PackageVertexFormat::Unorm8x4;
}

bool ParsePackageVertexFormat(StringView text, PackageVertexFormat& outFmt) noexcept {
    if (text == StringView("Float32")) { outFmt = PackageVertexFormat::Float32; return true; }
    if (text == StringView("Float32x2")) { outFmt = PackageVertexFormat::Float32x2; return true; }
    if (text == StringView("Float32x3")) { outFmt = PackageVertexFormat::Float32x3; return true; }
    if (text == StringView("Float32x4")) { outFmt = PackageVertexFormat::Float32x4; return true; }
    if (text == StringView("Uint8x4")) { outFmt = PackageVertexFormat::Uint8x4; return true; }
    if (text == StringView("Uint16x2")) { outFmt = PackageVertexFormat::Uint16x2; return true; }
    if (text == StringView("Uint16x4")) { outFmt = PackageVertexFormat::Uint16x4; return true; }
    if (text == StringView("Uint32")) { outFmt = PackageVertexFormat::Uint32; return true; }
    if (text == StringView("Unorm8x4")) { outFmt = PackageVertexFormat::Unorm8x4; return true; }
    return false;
}

const char* PackageVertexFormatName(PackageVertexFormat fmt) noexcept {
    switch (fmt) {
        case PackageVertexFormat::Float32: return "Float32";
        case PackageVertexFormat::Float32x2: return "Float32x2";
        case PackageVertexFormat::Float32x3: return "Float32x3";
        case PackageVertexFormat::Float32x4: return "Float32x4";
        case PackageVertexFormat::Uint8x4: return "Uint8x4";
        case PackageVertexFormat::Uint16x2: return "Uint16x2";
        case PackageVertexFormat::Uint16x4: return "Uint16x4";
        case PackageVertexFormat::Uint32: return "Uint32";
        case PackageVertexFormat::Unorm8x4: return "Unorm8x4";
    }
    return "";
}

rhi::VertexFormat ToRhiVertexFormat(PackageVertexFormat fmt) noexcept {
    switch (fmt) {
        case PackageVertexFormat::Float32: return rhi::VertexFormat::Float32;
        case PackageVertexFormat::Float32x2: return rhi::VertexFormat::Float32x2;
        case PackageVertexFormat::Float32x3: return rhi::VertexFormat::Float32x3;
        case PackageVertexFormat::Float32x4: return rhi::VertexFormat::Float32x4;
        case PackageVertexFormat::Uint8x4: return rhi::VertexFormat::Uint8x4;
        case PackageVertexFormat::Uint16x2: return rhi::VertexFormat::Uint16x2;
        case PackageVertexFormat::Uint16x4: return rhi::VertexFormat::Uint16x4;
        case PackageVertexFormat::Uint32: return rhi::VertexFormat::Uint32;
        case PackageVertexFormat::Unorm8x4: return rhi::VertexFormat::Unorm8x4;
    }
    return rhi::VertexFormat::Float32;
}

bool DiskCacheHeaderV2::MatchesRuntime(const DiskCacheIdentity& runtime,
                                       StringView expectedBackendName) const noexcept {
    const StringView runtimeBackend(rhi::BackendTypeName(runtime.backendType));
    if (expectedBackendName != runtimeBackend &&
        !(expectedBackendName == StringView("GLES3") && runtime.backendType == rhi::BackendType::WebGL2)) {
        return false;
    }
    if (!hasGpuVendorId || !hasDeviceId || !hasDriverVersion) {
        return false;
    }
    const rhi::ShaderCacheIdentity identity{gpuVendorId, deviceId, driverVersion.View()};
    return identity.IsAvailable() && engineCacheVersion != 0u &&
           !buildId.View().IsEmpty() && backendType.View() == expectedBackendName &&
           gpuVendorId == runtime.gpuVendorId && deviceId == runtime.deviceId &&
           engineCacheVersion == runtime.engineCacheVersion &&
           driverVersion.View() == runtime.driverVersion && buildId.View() == runtime.buildId;
}

Result<void> SerializeProgramMappingCanonical(AllocatorContext allocator,
                                              const ProgramMapping& mapping,
                                              String& outCanonicalJson,
                                              Digest32& outSha256) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("shader_schema"),
                                           StringView("invalid allocator"), 0});
    }
    CanonicalJsonWriter writer(allocator);
    if (!WriteProgramMappingJson(writer, mapping)) {
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("shader_schema"),
                                           StringView("mapping serialization failed"), 0});
    }
    const StringView view = writer.View();
    outSha256 = ComputeSha256(view.Data(), view.Size());
    outCanonicalJson = writer.Take();
    return Result<void>::Success();
}

Result<void> MergeStageReflections(AllocatorContext allocator,
                                   const StageReflection& vs,
                                   const StageReflection& fs,
                                   bool isEssl,
                                   bool isMetal,
                                   Array<ProgramResourceEntry>& outMaterialLayout,
                                   ProgramMapping& outMapping,
                                   Digest32& outMappingSha256,
                                   ShaderPackageDiagnostic* outDiag) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakePackageError(
                outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "invalid allocator"));
    }

    // 1. Merge layout.resources (VS=1, FS=2), requiring identical definitions on shared (group, binding).
    Array<ProgramResourceEntry> mergedLayout(allocator);
    size_t vi = 0;
    size_t fi = 0;
    while (vi < vs.resources.Size() || fi < fs.resources.Size()) {
        int cmp = 0;
        if (vi < vs.resources.Size() && fi < fs.resources.Size()) {
            cmp = CompareGroupBinding(vs.resources[vi].group, vs.resources[vi].binding,
                                      fs.resources[fi].group, fs.resources[fi].binding);
        } else if (vi < vs.resources.Size()) {
            cmp = -1;
        } else {
            cmp = 1;
        }
        ProgramResourceEntry entry{};
        const StageReflectionResource* src = nullptr;
        if (cmp < 0) {
            src = vs.resources.TryGet(vi++);
            entry.stageVisibility = 1u;
        } else if (cmp > 0) {
            src = fs.resources.TryGet(fi++);
            entry.stageVisibility = 2u;
        } else {
            const StageReflectionResource& vr = vs.resources[vi++];
            const StageReflectionResource& fr = fs.resources[fi++];
            if (vr.kind != fr.kind || vr.byteSize != fr.byteSize || !MembersEqual(vr.members, fr.members)) {
                return Result<void>::Failure(MakePackageError(
                        outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::IncompatibleContent,
                        "VS/FS shared resource definition mismatch", "programs.materialLayout"));
            }
            src = &vr;
            entry.stageVisibility = 3u;
        }
        entry.group = src->group;
        entry.binding = src->binding;
        entry.kind = src->kind;
        entry.byteSize = src->byteSize;
        if (!CloneMembers(allocator, src->members, entry.members)) {
            return Result<void>::Failure(MakePackageError(
                    outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::OutOfMemory, "member clone failed"));
        }
        if (!GrowArray(mergedLayout) || !mergedLayout.TryPushBack(std::move(entry))) {
            return Result<void>::Failure(MakePackageError(
                    outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::OutOfMemory, "layout push failed"));
        }
    }

    // 2. Merge blocks by (group, binding) -> sequential point = 0..N-1.
    ProgramMapping merged{};
    merged.blocks = Array<ProgramBlockMapping>(allocator);
    merged.pairs = Array<ProgramPairMapping>(allocator);
    merged.metalBindings = Array<ProgramMetalBinding>(allocator);

    vi = 0;
    fi = 0;
    uint32_t nextBlockPoint = 0;
    while (vi < vs.blocks.Size() || fi < fs.blocks.Size()) {
        int cmp = 0;
        if (vi < vs.blocks.Size() && fi < fs.blocks.Size()) {
            cmp = CompareGroupBinding(vs.blocks[vi].group, vs.blocks[vi].binding,
                                      fs.blocks[fi].group, fs.blocks[fi].binding);
        } else if (vi < vs.blocks.Size()) {
            cmp = -1;
        } else {
            cmp = 1;
        }
        ProgramBlockMapping bm{};
        bm.aliases = Array<ProgramBindingAlias>(allocator);
        bm.point = nextBlockPoint++;
        auto pushAlias = [&](uint32_t stageBit, const StageReflectionBlock& b) noexcept -> bool {
            ProgramBindingAlias a{};
            a.stageBit = stageBit;
            a.mayOptimize = b.mayOptimize;
            if (!TryCopyString(allocator, b.name.View(), a.name)) return false;
            return GrowArray(bm.aliases) && bm.aliases.TryPushBack(std::move(a));
        };
        if (cmp < 0) {
            bm.group = vs.blocks[vi].group;
            bm.binding = vs.blocks[vi].binding;
            if (!pushAlias(1u, vs.blocks[vi++])) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::OutOfMemory, "block alias alloc failed"));
            }
        } else if (cmp > 0) {
            bm.group = fs.blocks[fi].group;
            bm.binding = fs.blocks[fi].binding;
            if (!pushAlias(2u, fs.blocks[fi++])) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::OutOfMemory, "block alias alloc failed"));
            }
        } else {
            bm.group = vs.blocks[vi].group;
            bm.binding = vs.blocks[vi].binding;
            if (!pushAlias(1u, vs.blocks[vi++]) || !pushAlias(2u, fs.blocks[fi++])) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::OutOfMemory, "block alias alloc failed"));
            }
        }
        if (!GrowArray(merged.blocks) || !merged.blocks.TryPushBack(std::move(bm))) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::OutOfMemory, "block push failed"));
        }
    }

    // 3. Merge pairs by (imageGroup, imageBinding, samplerGroup, samplerBinding) -> sequential unit = 0..M-1.
    vi = 0;
    fi = 0;
    uint32_t nextUnit = 0;
    while (vi < vs.pairs.Size() || fi < fs.pairs.Size()) {
        int cmp = 0;
        if (vi < vs.pairs.Size() && fi < fs.pairs.Size()) {
            cmp = ComparePair4(vs.pairs[vi].imageGroup, vs.pairs[vi].imageBinding,
                               vs.pairs[vi].samplerGroup, vs.pairs[vi].samplerBinding,
                               fs.pairs[fi].imageGroup, fs.pairs[fi].imageBinding,
                               fs.pairs[fi].samplerGroup, fs.pairs[fi].samplerBinding);
        } else if (vi < vs.pairs.Size()) {
            cmp = -1;
        } else {
            cmp = 1;
        }
        ProgramPairMapping pm{};
        pm.aliases = Array<ProgramBindingAlias>(allocator);
        pm.unit = nextUnit++;
        auto pushAlias = [&](uint32_t stageBit, const StageReflectionPair& p) noexcept -> bool {
            ProgramBindingAlias a{};
            a.stageBit = stageBit;
            a.mayOptimize = p.mayOptimize;
            if (!TryCopyString(allocator, p.name.View(), a.name)) return false;
            return GrowArray(pm.aliases) && pm.aliases.TryPushBack(std::move(a));
        };
        if (cmp < 0) {
            pm.imageGroup = vs.pairs[vi].imageGroup;
            pm.imageBinding = vs.pairs[vi].imageBinding;
            pm.samplerGroup = vs.pairs[vi].samplerGroup;
            pm.samplerBinding = vs.pairs[vi].samplerBinding;
            if (!pushAlias(1u, vs.pairs[vi++])) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::OutOfMemory, "pair alias alloc failed"));
            }
        } else if (cmp > 0) {
            pm.imageGroup = fs.pairs[fi].imageGroup;
            pm.imageBinding = fs.pairs[fi].imageBinding;
            pm.samplerGroup = fs.pairs[fi].samplerGroup;
            pm.samplerBinding = fs.pairs[fi].samplerBinding;
            if (!pushAlias(2u, fs.pairs[fi++])) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::OutOfMemory, "pair alias alloc failed"));
            }
        } else {
            pm.imageGroup = vs.pairs[vi].imageGroup;
            pm.imageBinding = vs.pairs[vi].imageBinding;
            pm.samplerGroup = vs.pairs[vi].samplerGroup;
            pm.samplerBinding = vs.pairs[vi].samplerBinding;
            if (!pushAlias(1u, vs.pairs[vi++]) || !pushAlias(2u, fs.pairs[fi++])) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::OutOfMemory, "pair alias alloc failed"));
            }
        }
        if (!GrowArray(merged.pairs) || !merged.pairs.TryPushBack(std::move(pm))) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::OutOfMemory, "pair push failed"));
        }
    }

    // 4. ESSL rule (§3): same-kind same-name MUST point to the same logical item.
    if (isEssl) {
        for (size_t i = 0; i < merged.blocks.Size(); ++i) {
            for (size_t ai = 0; ai < merged.blocks[i].aliases.Size(); ++ai) {
                const StringView nameA = merged.blocks[i].aliases[ai].name.View();
                for (size_t j = i + 1u; j < merged.blocks.Size(); ++j) {
                    for (size_t aj = 0; aj < merged.blocks[j].aliases.Size(); ++aj) {
                        if (nameA == merged.blocks[j].aliases[aj].name.View()) {
                            return Result<void>::Failure(MakePackageError(
                                    outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::DuplicateKey,
                                    "ESSL uniform block name collides across distinct logical bindings",
                                    "programs.mapping.blocks", static_cast<uint32_t>(j), nameA));
                        }
                    }
                }
            }
        }
        for (size_t i = 0; i < merged.pairs.Size(); ++i) {
            for (size_t ai = 0; ai < merged.pairs[i].aliases.Size(); ++ai) {
                const StringView nameA = merged.pairs[i].aliases[ai].name.View();
                for (size_t j = i + 1u; j < merged.pairs.Size(); ++j) {
                    for (size_t aj = 0; aj < merged.pairs[j].aliases.Size(); ++aj) {
                        if (nameA == merged.pairs[j].aliases[aj].name.View()) {
                            return Result<void>::Failure(MakePackageError(
                                    outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::DuplicateKey,
                                    "ESSL combined sampler name collides across distinct logical pairs",
                                    "programs.mapping.pairs", static_cast<uint32_t>(j), nameA));
                        }
                    }
                }
            }
        }
        for (size_t i = 0; i < merged.blocks.Size(); ++i) {
            for (size_t ai = 0; ai < merged.blocks[i].aliases.Size(); ++ai) {
                const StringView nameA = merged.blocks[i].aliases[ai].name.View();
                for (size_t j = 0; j < merged.pairs.Size(); ++j) {
                    for (size_t aj = 0; aj < merged.pairs[j].aliases.Size(); ++aj) {
                        if (nameA == merged.pairs[j].aliases[aj].name.View()) {
                            return Result<void>::Failure(MakePackageError(
                                    outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::DuplicateKey,
                                    "ESSL uniform block name collides with combined sampler name",
                                    "programs.mapping.pairs", static_cast<uint32_t>(j), nameA));
                        }
                    }
                }
            }
        }
    }

    // 5. Merge Metal bindings (VS=1 first, then FS=2) with RFC-0014 §6 slot invariant checks:
    //    VS buffer indices start at 2 (slots 0..1 reserved for vertex buffers); FS buffers,
    //    textures, and samplers start at 0 with contiguous numbering per stage & kind.
    if constexpr (kWebShipping) {
        if (isMetal) {
            return Result<void>::Failure(MakePackageError(
                    outDiag, allocator, ShaderPackageErrorCode::Target, ErrorCode::IncompatibleContent,
                    "Metal program mapping unavailable in WebGL2"));
        }
    }
    if (isMetal) {
        auto validateStageMetal = [&](uint32_t stageBit, const Array<StageMetalBinding>& list) noexcept -> Result<void> {
            uint32_t nextBuf = (stageBit == 1u) ? 2u : 0u;
            uint32_t nextTex = 0u;
            uint32_t nextSmp = 0u;
            for (size_t i = 0; i < list.Size(); ++i) {
                const StageMetalBinding& src = list[i];
                if (IsBufferResourceKind(src.kind)) {
                    if (stageBit == 1u && src.index < 2u) {
                        return Result<void>::Failure(MakePackageError(
                                outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::InvalidArgument,
                                "Metal VS buffer index < 2 collides with reserved vertex slots 0..1",
                                "programs.mapping.metalBindings", static_cast<uint32_t>(i)));
                    }
                    if (src.index != nextBuf) {
                        return Result<void>::Failure(MakePackageError(
                                outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::InvalidArgument,
                                "Metal buffer binding indices must be contiguous",
                                "programs.mapping.metalBindings", static_cast<uint32_t>(i)));
                    }
                    ++nextBuf;
                } else if (IsTextureResourceKind(src.kind)) {
                    if (src.index != nextTex) {
                        return Result<void>::Failure(MakePackageError(
                                outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::InvalidArgument,
                                "Metal texture binding indices must be contiguous from 0",
                                "programs.mapping.metalBindings", static_cast<uint32_t>(i)));
                    }
                    ++nextTex;
                } else {
                    if (src.index != nextSmp) {
                        return Result<void>::Failure(MakePackageError(
                                outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::InvalidArgument,
                                "Metal sampler binding indices must be contiguous from 0",
                                "programs.mapping.metalBindings", static_cast<uint32_t>(i)));
                    }
                    ++nextSmp;
                }
                ProgramMetalBinding dst{stageBit, src.group, src.binding, src.element, src.kind, src.index};
                if (!GrowArray(merged.metalBindings) || !merged.metalBindings.TryPushBack(dst)) {
                    return Result<void>::Failure(MakePackageError(
                            outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::OutOfMemory,
                            "metal merge alloc failed"));
                }
            }
            return Result<void>::Success();
        };
        Result<void> vm = validateStageMetal(1u, vs.metalBindings);
        if (vm.IsErr()) return vm;
        Result<void> fm = validateStageMetal(2u, fs.metalBindings);
        if (fm.IsErr()) return fm;
    }

    String canonicalJson;
    Digest32 sha{};
    Result<void> ser = SerializeProgramMappingCanonical(allocator, merged, canonicalJson, sha);
    if (ser.IsErr()) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ser.Code(), "mapping canonicalization failed"));
    }

    outMaterialLayout = std::move(mergedLayout);
    outMapping = std::move(merged);
    outMappingSha256 = sha;
    return Result<void>::Success();
}

// ---------------------------------------------------------------------------
// ShaderPackageManifest Implementation
// ---------------------------------------------------------------------------

void ShaderPackageManifest::Reset() noexcept {
    m_schemaVersion = 0;
    m_target.Release();
    m_backendName.Release();
    m_profile = {};
    m_buildId.Release();
    m_header.backendType.Release();
    m_header.buildId.Release();
    m_header.engineCacheVersion = 0;
    m_header.hasGpuVendorId = false;
    m_header.gpuVendorId = 0;
    m_header.hasDeviceId = false;
    m_header.deviceId = 0;
    m_header.hasDriverVersion = false;
    m_header.driverVersion.Release();
    m_manifestSha256 = {};
    m_stages.Reset();
    m_programs.Reset();
    m_pipelines.Reset();
    m_uses.Reset();
    m_computePipelines.Reset();
    m_computeUses.Reset();
    m_tierBootstrap.Reset();
    m_tierScene.Reset();
    m_tierOptional.Reset();
    m_builtinPipelines.Reset();
    m_requiredVariants.Reset();
    m_loaded = false;
}

const StageRecordV2* ShaderPackageManifest::FindStage(StringView variantKey) const noexcept {
    const size_t i = detail::LowerBound(m_stages, [&](const StageRecordV2& s) noexcept {
        return detail::CompareKey(s.variantKey.View(), variantKey) < 0;
    });
    return (i < m_stages.Size() && m_stages[i].variantKey.View() == variantKey) ? m_stages.TryGet(i) : nullptr;
}

const ProgramRecordV2* ShaderPackageManifest::FindProgram(StringView programKey) const noexcept {
    const size_t i = detail::LowerBound(m_programs, [&](const ProgramRecordV2& p) noexcept {
        return detail::CompareKey(p.programKey.View(), programKey) < 0;
    });
    return (i < m_programs.Size() && m_programs[i].programKey.View() == programKey) ? m_programs.TryGet(i) : nullptr;
}

const PipelineRecordV2* ShaderPackageManifest::FindPipeline(StringView pipelineKey) const noexcept {
    const size_t i = detail::LowerBound(m_pipelines, [&](const PipelineRecordV2& p) noexcept {
        return detail::CompareKey(p.pipelineKey.View(), pipelineKey) < 0;
    });
    return (i < m_pipelines.Size() && m_pipelines[i].pipelineKey.View() == pipelineKey) ? m_pipelines.TryGet(i) : nullptr;
}

const ComputePipelineRecord* ShaderPackageManifest::FindComputePipeline(StringView computePipelineKey) const noexcept {
    const size_t i = detail::LowerBound(m_computePipelines, [&](const ComputePipelineRecord& p) noexcept {
        return detail::CompareKey(p.computePipelineKey.View(), computePipelineKey) < 0;
    });
    return (i < m_computePipelines.Size() && m_computePipelines[i].computePipelineKey.View() == computePipelineKey)
                   ? m_computePipelines.TryGet(i)
                   : nullptr;
}

namespace {

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseRootDiskCacheHeader(
        CanonicalJsonReader& reader, AllocatorContext allocator, uint32_t d,
        DiskCacheHeaderV2& outHeader, ShaderPackageDiagnostic* outDiag) noexcept {
    bool hBackend = false, hBuild = false, hDev = false, hDrv = false, hVer = false, hVen = false;
    Result<void> hr = reader.ReadObject(d, "diskCacheHeader", [&](StringView hk, uint32_t) noexcept -> Result<void> {
        if (hk == StringView("backendType")) {
            hBackend = true;
            return reader.ReadString(outHeader.backendType, false, "diskCacheHeader.backendType");
        }
        if (hk == StringView("buildId")) {
            hBuild = true;
            return reader.ReadString(outHeader.buildId, false, "diskCacheHeader.buildId");
        }
        if (hk == StringView("deviceId")) {
            hDev = true;
            if (reader.TryConsumeNull()) {
                outHeader.hasDeviceId = false;
                outHeader.deviceId = 0;
                return Result<void>::Success();
            }
            Result<uint32_t> v = reader.ReadU32("diskCacheHeader.deviceId");
            if (v.IsErr()) return v.GetError();
            outHeader.hasDeviceId = true;
            outHeader.deviceId = v.Value();
            return Result<void>::Success();
        }
        if (hk == StringView("driverVersion")) {
            hDrv = true;
            if (reader.TryConsumeNull()) {
                outHeader.hasDriverVersion = false;
                outHeader.driverVersion.Release();
                return Result<void>::Success();
            }
            outHeader.hasDriverVersion = true;
            return reader.ReadString(outHeader.driverVersion, false, "diskCacheHeader.driverVersion");
        }
        if (hk == StringView("engineCacheVersion")) {
            hVer = true;
            Result<uint32_t> v = reader.ReadU32("diskCacheHeader.engineCacheVersion");
            if (v.IsErr()) return v.GetError();
            outHeader.engineCacheVersion = v.Value();
            return Result<void>::Success();
        }
        if (hk == StringView("gpuVendorId")) {
            hVen = true;
            if (reader.TryConsumeNull()) {
                outHeader.hasGpuVendorId = false;
                outHeader.gpuVendorId = 0;
                return Result<void>::Success();
            }
            Result<uint32_t> v = reader.ReadU32("diskCacheHeader.gpuVendorId");
            if (v.IsErr()) return v.GetError();
            outHeader.hasGpuVendorId = true;
            outHeader.gpuVendorId = v.Value();
            return Result<void>::Success();
        }
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "unknown field in diskCacheHeader", "diskCacheHeader", 0, hk));
    });
    if (hr.IsErr()) return hr;
    if (!hBackend || !hBuild || !hDev || !hDrv || !hVer || !hVen) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "diskCacheHeader missing required fields", "diskCacheHeader"));
    }
    return Result<void>::Success();
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParsePipelineColorTargets(
        CanonicalJsonReader& reader, AllocatorContext allocator, uint32_t fd,
        Array<rhi::ColorTargetState>& outColorTargets, ShaderPackageDiagnostic* outDiag) noexcept {
    return reader.ReadArray(fd, "pipelines.colorTargets", 8u, [&](size_t, uint32_t) noexcept -> Result<void> {
        if (!reader.Consume('[')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected colorTarget tuple", "pipelines.colorTargets"));
        rhi::ColorTargetState ct{};
        String fmtStr;
        Result<void> fr = reader.ReadString(fmtStr, false, "pipelines.colorTargets");
        if (fr.IsErr()) return fr;
        if (!ParseFormat(fmtStr.View(), ct.format) || !IsColorTargetFormat(ct.format)) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "invalid color target format", "pipelines.colorTargets"));
        }
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "pipelines.colorTargets"));
        Result<uint32_t> mask = reader.ReadU32("pipelines.colorTargets");
        if (mask.IsErr()) return mask.GetError();
        if (mask.Value() > 15u) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "writeMask exceeds 15", "pipelines.colorTargets"));
        ct.writeMask = static_cast<uint8_t>(mask.Value());
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "pipelines.colorTargets"));
        Result<bool> en = reader.ReadBool("pipelines.colorTargets");
        if (en.IsErr()) return en.GetError();
        ct.blend.enabled = en.Value();
        auto parseBlendComp = [&](rhi::BlendComponent& bc) noexcept -> Result<void> {
            if (!reader.Consume(',') || !reader.Consume('[')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected blend tuple", "pipelines.colorTargets"));
            String s0, s1, s2;
            if (Result<void> e = reader.ReadString(s0, false, "pipelines.colorTargets"); e.IsErr()) return e;
            if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "pipelines.colorTargets"));
            if (Result<void> e = reader.ReadString(s1, false, "pipelines.colorTargets"); e.IsErr()) return e;
            if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "pipelines.colorTargets"));
            if (Result<void> e = reader.ReadString(s2, false, "pipelines.colorTargets"); e.IsErr()) return e;
            if (!reader.Consume(']')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", "pipelines.colorTargets"));
            if (!ParseBlendFactor(s0.View(), bc.srcFactor) || !ParseBlendFactor(s1.View(), bc.dstFactor) || !ParseBlendOp(s2.View(), bc.operation)) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "invalid blend factor or op", "pipelines.colorTargets"));
            }
            return Result<void>::Success();
        };
        if (Result<void> e = parseBlendComp(ct.blend.color); e.IsErr()) return e;
        if (Result<void> e = parseBlendComp(ct.blend.alpha); e.IsErr()) return e;
        if (!reader.Consume(']')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", "pipelines.colorTargets"));
        if (!ct.blend.enabled) {
            const bool defaultBlend =
                    ct.blend.color.srcFactor == rhi::BlendFactor::One &&
                    ct.blend.color.dstFactor == rhi::BlendFactor::Zero &&
                    ct.blend.color.operation == rhi::BlendOp::Add &&
                    ct.blend.alpha.srcFactor == rhi::BlendFactor::One &&
                    ct.blend.alpha.dstFactor == rhi::BlendFactor::Zero &&
                    ct.blend.alpha.operation == rhi::BlendOp::Add;
            if (!defaultBlend) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "disabled blend must use One/Zero/Add", "pipelines.colorTargets"));
            }
        }
        if (!GrowArray(outColorTargets) || !outColorTargets.TryPushBack(ct)) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "colorTarget alloc failed", "pipelines.colorTargets"));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParsePipelineVertexLayout(
        CanonicalJsonReader& reader, AllocatorContext allocator, uint32_t fd,
        Array<rhi::VertexBufferLayout>& outBuffers, Array<PackageVertexAttribute>& outAttrs,
        ShaderPackageDiagnostic* outDiag) noexcept {
    bool hasAttrs = false, hasBufs = false;
    Result<void> vr = reader.ReadObject(fd, "pipelines.vertexLayout", [&](StringView vk, uint32_t vd) noexcept -> Result<void> {
        if (vk == StringView("attributes")) {
            hasAttrs = true;
            return reader.ReadArray(vd, "pipelines.vertexLayout.attributes", kMaxVertexInputLocations, [&](size_t aidx, uint32_t) noexcept -> Result<void> {
                if (!reader.Consume('[')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected attribute tuple", "pipelines.vertexLayout.attributes"));
                PackageVertexAttribute a{};
                Result<uint32_t> loc = reader.ReadU32("pipelines.vertexLayout.attributes");
                if (loc.IsErr()) return loc.GetError();
                a.location = loc.Value();
                if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "pipelines.vertexLayout.attributes"));
                Result<uint32_t> sl = reader.ReadU32("pipelines.vertexLayout.attributes");
                if (sl.IsErr()) return sl.GetError();
                a.bufferSlot = sl.Value();
                if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "pipelines.vertexLayout.attributes"));
                String fmtStr;
                if (Result<void> e = reader.ReadString(fmtStr, false, "pipelines.vertexLayout.attributes"); e.IsErr()) return e;
                if (!ParsePackageVertexFormat(fmtStr.View(), a.format)) {
                    return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "invalid vertex format", "pipelines.vertexLayout.attributes"));
                }
                if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "pipelines.vertexLayout.attributes"));
                Result<uint32_t> off = reader.ReadU32("pipelines.vertexLayout.attributes");
                if (off.IsErr()) return off.GetError();
                a.offset = off.Value();
                if (!reader.Consume(']')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", "pipelines.vertexLayout.attributes"));
                if (outAttrs.Size() > 0 && a.location <= outAttrs[outAttrs.Size() - 1u].location) {
                    return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "vertex attributes must be strictly ascending by location", "pipelines.vertexLayout.attributes", static_cast<uint32_t>(aidx)));
                }
                if (!GrowArray(outAttrs) || !outAttrs.TryPushBack(a)) {
                    return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "attr alloc failed", "pipelines.vertexLayout.attributes"));
                }
                return Result<void>::Success();
            });
        }
        if (vk == StringView("buffers")) {
            hasBufs = true;
            return reader.ReadArray(vd, "pipelines.vertexLayout.buffers", 16u, [&](size_t bidx, uint32_t) noexcept -> Result<void> {
                if (!reader.Consume('[')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected buffer tuple", "pipelines.vertexLayout.buffers"));
                rhi::VertexBufferLayout b{};
                Result<uint32_t> sl = reader.ReadU32("pipelines.vertexLayout.buffers");
                if (sl.IsErr()) return sl.GetError();
                b.slot = sl.Value();
                if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "pipelines.vertexLayout.buffers"));
                Result<uint32_t> st = reader.ReadU32("pipelines.vertexLayout.buffers");
                if (st.IsErr()) return st.GetError();
                b.stride = st.Value();
                if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "pipelines.vertexLayout.buffers"));
                Result<bool> pi = reader.ReadBool("pipelines.vertexLayout.buffers");
                if (pi.IsErr()) return pi.GetError();
                b.perInstance = pi.Value();
                if (!reader.Consume(']')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", "pipelines.vertexLayout.buffers"));
                if (outBuffers.Size() > 0 && b.slot <= outBuffers[outBuffers.Size() - 1u].slot) {
                    return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "vertex buffers must be strictly ascending by slot", "pipelines.vertexLayout.buffers", static_cast<uint32_t>(bidx)));
                }
                if (!GrowArray(outBuffers) || !outBuffers.TryPushBack(b)) {
                    return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "vbuf alloc failed", "pipelines.vertexLayout.buffers"));
                }
                return Result<void>::Success();
            });
        }
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "unknown field in vertexLayout", "pipelines.vertexLayout", 0, vk));
    });
    if (vr.IsErr()) return vr;
    if (!hasAttrs || !hasBufs) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "vertexLayout missing buffers or attributes", "pipelines.vertexLayout"));
    }
    return Result<void>::Success();
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseRootPipelines(
        CanonicalJsonReader& reader, AllocatorContext allocator, uint32_t d,
        Array<PipelineRecordV2>& outPipelines, ShaderPackageDiagnostic* outDiag) noexcept {
    return reader.ReadArray(d, "pipelines", kMaxShaderPackageTableItems, [&](size_t idx, uint32_t pd) noexcept -> Result<void> {
        PipelineRecordV2 p{};
        p.vertexBuffers = Array<rhi::VertexBufferLayout>(allocator);
        p.vertexAttributes = Array<PackageVertexAttribute>(allocator);
        p.colorTargets = Array<rhi::ColorTargetState>(allocator);
        bool pColor = false, pDepth = false, pKey = false, pPrim = false, pProg = false, pSample = false, pVert = false;

        Result<void> pr = reader.ReadObject(pd, "pipelines", [&](StringView pk, uint32_t fd) noexcept -> Result<void> {
            if (pk == StringView("colorTargets")) {
                pColor = true;
                return ParsePipelineColorTargets(reader, allocator, fd, p.colorTargets, outDiag);
            }
            if (pk == StringView("depthStencil")) {
                pDepth = true;
                if (!reader.Consume('[')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected depthStencil tuple", "pipelines.depthStencil"));
                String fmtStr, cmpStr;
                if (Result<void> e = reader.ReadString(fmtStr, false, "pipelines.depthStencil"); e.IsErr()) return e;
                if (!ParseFormat(fmtStr.View(), p.depthStencil.format) ||
                    (p.depthStencil.format != rhi::Format::Undefined && !IsDepthStencilFormat(p.depthStencil.format))) {
                    return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "invalid depthStencil format", "pipelines.depthStencil"));
                }
                if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "pipelines.depthStencil"));
                Result<bool> dw = reader.ReadBool("pipelines.depthStencil");
                if (dw.IsErr()) return dw.GetError();
                p.depthStencil.depthWriteEnabled = dw.Value();
                if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "pipelines.depthStencil"));
                if (Result<void> e = reader.ReadString(cmpStr, false, "pipelines.depthStencil"); e.IsErr()) return e;
                if (!ParseCompareOp(cmpStr.View(), p.depthStencil.depthCompare)) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "invalid depthCompare", "pipelines.depthStencil"));
                if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "pipelines.depthStencil"));
                Result<bool> st = reader.ReadBool("pipelines.depthStencil");
                if (st.IsErr()) return st.GetError();
                p.depthStencil.stencilEnabled = st.Value();
                if (!reader.Consume(']')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", "pipelines.depthStencil"));
                return Result<void>::Success();
            }
            if (pk == StringView("pipelineKey")) {
                pKey = true;
                Digest32 d0{};
                return reader.ReadStrictDigest(d0, &p.pipelineKey, "pipelines.pipelineKey");
            }
            if (pk == StringView("primitive")) {
                pPrim = true;
                if (!reader.Consume('[')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected primitive tuple", "pipelines.primitive"));
                String s0, s1, s2;
                if (Result<void> e = reader.ReadString(s0, false, "pipelines.primitive"); e.IsErr()) return e;
                if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "pipelines.primitive"));
                if (Result<void> e = reader.ReadString(s1, false, "pipelines.primitive"); e.IsErr()) return e;
                if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "pipelines.primitive"));
                if (Result<void> e = reader.ReadString(s2, false, "pipelines.primitive"); e.IsErr()) return e;
                if (!reader.Consume(']')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", "pipelines.primitive"));
                if (!ParseTopology(s0.View(), p.primitive.topology) || !ParseCullMode(s1.View(), p.primitive.cullMode) || !ParseFrontFace(s2.View(), p.primitive.frontFace)) {
                    return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "invalid primitive enum", "pipelines.primitive"));
                }
                return Result<void>::Success();
            }
            if (pk == StringView("programKey")) {
                pProg = true;
                Digest32 d0{};
                return reader.ReadStrictDigest(d0, &p.programKey, "pipelines.programKey");
            }
            if (pk == StringView("sampleCount")) {
                pSample = true;
                Result<uint32_t> sc = reader.ReadU32("pipelines.sampleCount");
                if (sc.IsErr()) return sc.GetError();
                p.sampleCount = sc.Value();
                return Result<void>::Success();
            }
            if (pk == StringView("vertexLayout")) {
                pVert = true;
                return ParsePipelineVertexLayout(reader, allocator, fd, p.vertexBuffers, p.vertexAttributes, outDiag);
            }
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "unknown field in pipeline", "pipelines", static_cast<uint32_t>(idx), pk));
        });
        if (pr.IsErr()) return pr;
        if (!pColor || !pDepth || !pKey || !pPrim || !pProg || !pSample || !pVert) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "pipeline missing required fields", "pipelines", static_cast<uint32_t>(idx)));
        }
        if (outPipelines.Size() > 0 &&
            detail::CompareKey(outPipelines[outPipelines.Size() - 1u].pipelineKey.View(), p.pipelineKey.View()) >= 0) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "pipelines must be strictly ascending by pipelineKey", "pipelines", static_cast<uint32_t>(idx), p.pipelineKey.View()));
        }
        if (!GrowArray(outPipelines) || !outPipelines.TryPushBack(std::move(p))) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "pipeline push failed", "pipelines"));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseProgramMaterialLayoutArray(
        CanonicalJsonReader& reader, AllocatorContext allocator, uint32_t fd,
        Array<ProgramResourceEntry>& outLayout, ShaderPackageDiagnostic* outDiag,
        uint32_t allowedVisMask = 3u, const char* path = "programs.materialLayout") noexcept {
    return reader.ReadArray(fd, path, 64u, [&](size_t ridx, uint32_t rd) noexcept -> Result<void> {
        if (!reader.Consume('[')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected materialLayout tuple", path));
        ProgramResourceEntry item{};
        Result<uint32_t> g = reader.ReadU32(path);
        if (g.IsErr()) return g.GetError();
        item.group = g.Value();
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", path));
        Result<uint32_t> b = reader.ReadU32(path);
        if (b.IsErr()) return b.GetError();
        item.binding = b.Value();
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", path));
        String ks;
        if (Result<void> e = reader.ReadString(ks, false, path); e.IsErr()) return e;
        if (!ParseResourceKind(ks.View(), item.kind)) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::InvalidArgument, "invalid materialLayout kind", path));
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", path));
        Result<uint32_t> sz = reader.ReadU32(path);
        if (sz.IsErr()) return sz.GetError();
        item.byteSize = sz.Value();
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", path));
        if (Result<void> e = ParseMembersArray(reader, allocator, rd, item.byteSize, item.members, "materialLayout.members", outDiag); e.IsErr()) return e;
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", path));
        Result<uint32_t> vis = reader.ReadU32(path);
        if (vis.IsErr()) return vis.GetError();
        item.stageVisibility = vis.Value();
        if (!reader.Consume(']')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", path));
        if (item.group >= kMaxDescriptorGroups || item.binding >= kMaxDescriptorBindings) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "layout group or binding out of range", path, static_cast<uint32_t>(ridx)));
        }
        if (item.stageVisibility == 0u || (item.stageVisibility & ~allowedVisMask) != 0u) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::InvalidArgument, "invalid stageVisibility mask", path, static_cast<uint32_t>(ridx)));
        }
        if (!GrowArray(outLayout) || !outLayout.TryPushBack(std::move(item))) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "materialLayout push failed", path));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseRootPrograms(
        CanonicalJsonReader& reader, AllocatorContext allocator, uint32_t d,
        Array<ProgramRecordV2>& outPrograms, ShaderPackageDiagnostic* outDiag) noexcept {
    return reader.ReadArray(d, "programs", kMaxShaderPackageTableItems, [&](size_t idx, uint32_t pd) noexcept -> Result<void> {
        ProgramRecordV2 prog{};
        prog.inputs = Array<StageReflectionInput>(allocator);
        prog.materialLayout = Array<ProgramResourceEntry>(allocator);
        prog.linkOptions = Array<String>(allocator);
        bool hFs = false, hIn = false, hOpt = false, hMap = false, hMapSha = false, hMat = false, hKey = false, hVs = false;
        Result<void> pr = reader.ReadObject(pd, "programs", [&](StringView pk, uint32_t fd) noexcept -> Result<void> {
            if (pk == StringView("fs")) {
                hFs = true;
                Digest32 d0{};
                return reader.ReadStrictDigest(d0, &prog.fsKey, "programs.fs");
            }
            if (pk == StringView("inputs")) {
                hIn = true;
                return ParseInputsArray(reader, allocator, fd, prog.inputs, "programs.inputs", outDiag);
            }
            if (pk == StringView("linkOptions")) {
                hOpt = true;
                return reader.ReadArray(fd, "programs.linkOptions", 32u, [&](size_t, uint32_t) noexcept -> Result<void> {
                    String opt;
                    if (Result<void> e = reader.ReadString(opt, false, "programs.linkOptions"); e.IsErr()) return e;
                    if (!GrowArray(prog.linkOptions) || !prog.linkOptions.TryPushBack(std::move(opt))) {
                        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "linkOption alloc failed", "programs.linkOptions"));
                    }
                    return Result<void>::Success();
                });
            }
            if (pk == StringView("mapping")) {
                hMap = true;
                return ParseProgramMapping(reader, allocator, fd, prog.mapping, "programs.mapping", outDiag);
            }
            if (pk == StringView("mappingSha256")) {
                hMapSha = true;
                return reader.ReadStrictDigest(prog.mappingSha256, nullptr, "programs.mappingSha256");
            }
            if (pk == StringView("materialLayout")) {
                hMat = true;
                return ParseProgramMaterialLayoutArray(reader, allocator, fd, prog.materialLayout, outDiag);
            }
            if (pk == StringView("programKey")) {
                hKey = true;
                Digest32 d0{};
                return reader.ReadStrictDigest(d0, &prog.programKey, "programs.programKey");
            }
            if (pk == StringView("vs")) {
                hVs = true;
                Digest32 d0{};
                return reader.ReadStrictDigest(d0, &prog.vsKey, "programs.vs");
            }
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "unknown field in program", "programs", static_cast<uint32_t>(idx), pk));
        });
        if (pr.IsErr()) return pr;
        if (!hFs || !hIn || !hOpt || !hMap || !hMapSha || !hMat || !hKey || !hVs) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "program missing required fields", "programs", static_cast<uint32_t>(idx)));
        }
        if (outPrograms.Size() > 0 &&
            detail::CompareKey(outPrograms[outPrograms.Size() - 1u].programKey.View(), prog.programKey.View()) >= 0) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "programs must be strictly ascending by programKey", "programs", static_cast<uint32_t>(idx), prog.programKey.View()));
        }
        if (!GrowArray(outPrograms) || !outPrograms.TryPushBack(std::move(prog))) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "program push failed", "programs"));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseRootStages(
        CanonicalJsonReader& reader, AllocatorContext allocator, uint32_t d,
        Array<StageRecordV2>& outStages,
        ShaderPackageDiagnostic* outDiag) noexcept {
    return reader.ReadArray(d, "stages", kMaxShaderPackageTableItems, [&](size_t idx, uint32_t sd) noexcept -> Result<void> {
        StageRecordV2 st{};
        bool hBundle = false, hEntry = false, hLayout = false, hNvsh = false, hOrient = false;
        bool hPay = false, hRefl = false, hReflSha = false, hReq = false, hStage = false, hKey = false;
        Result<void> sr = reader.ReadObject(sd, "stages", [&](StringView sk, uint32_t fd) noexcept -> Result<void> {
            if (sk == StringView("bundlePath")) {
                hBundle = true;
                Result<void> r0 = reader.ReadString(st.bundlePath, false, "stages.bundlePath");
                if (r0.IsErr()) return r0;
                if (!IsValidPackageRelativePath(st.bundlePath.View())) {
                    return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Artifact, ErrorCode::InvalidArgument, "invalid stage bundlePath", "stages.bundlePath", static_cast<uint32_t>(idx), st.bundlePath.View()));
                }
                return Result<void>::Success();
            }
            if (sk == StringView("entryPoint")) {
                hEntry = true;
                return reader.ReadString(st.entryPoint, false, "stages.entryPoint");
            }
            if (sk == StringView("layoutSha256")) {
                hLayout = true;
                return reader.ReadStrictDigest(st.layoutSha256, nullptr, "stages.layoutSha256");
            }
            if (sk == StringView("nvshVersion")) {
                hNvsh = true;
                Result<uint32_t> nv = reader.ReadU32("stages.nvshVersion");
                if (nv.IsErr()) return nv.GetError();
                st.nvshVersion = nv.Value();
                return Result<void>::Success();
            }
            if (sk == StringView("outputOrientation")) {
                hOrient = true;
                String os;
                if (Result<void> e = reader.ReadString(os, false, "stages.outputOrientation"); e.IsErr()) return e;
                if (!ParseOrientationV2(os.View(), st.outputOrientation)) {
                    return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Target, ErrorCode::InvalidArgument, "invalid outputOrientation", "stages.outputOrientation", static_cast<uint32_t>(idx), os.View()));
                }
                return Result<void>::Success();
            }
            if (sk == StringView("payloadSha256")) {
                hPay = true;
                return reader.ReadStrictDigest(st.payloadSha256, nullptr, "stages.payloadSha256");
            }
            if (sk == StringView("reflection")) {
                hRefl = true;
                return ParseStageReflection(reader, allocator, fd, st.reflection, "stages.reflection", outDiag);
            }
            if (sk == StringView("reflectionSha256")) {
                hReflSha = true;
                return reader.ReadStrictDigest(st.reflectionSha256, nullptr, "stages.reflectionSha256");
            }
            if (sk == StringView("request")) {
                hReq = true;
                return ParseStageRequest(reader, allocator, fd, st.request, "stages.request", outDiag);
            }
            if (sk == StringView("stage")) {
                hStage = true;
                String ss;
                if (Result<void> e = reader.ReadString(ss, false, "stages.stage"); e.IsErr()) return e;
                if (!ParseStageV2(ss.View(), st.stage)) {
                    return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Stage, ErrorCode::InvalidArgument, "invalid stage value", "stages.stage", static_cast<uint32_t>(idx), ss.View()));
                }
                return Result<void>::Success();
            }
            if (sk == StringView("variantKey")) {
                hKey = true;
                Digest32 d0{};
                return reader.ReadStrictDigest(d0, &st.variantKey, "stages.variantKey");
            }
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "unknown field in stage", "stages", static_cast<uint32_t>(idx), sk));
        });
        if (sr.IsErr()) return sr;
        if (!hBundle || !hEntry || !hLayout || !hNvsh || !hOrient || !hPay || !hRefl || !hReflSha || !hReq || !hStage || !hKey) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "stage missing required fields", "stages", static_cast<uint32_t>(idx)));
        }
        if (outStages.Size() > 0 &&
            detail::CompareKey(outStages[outStages.Size() - 1u].variantKey.View(), st.variantKey.View()) >= 0) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "stages must be strictly ascending by variantKey", "stages", static_cast<uint32_t>(idx), st.variantKey.View()));
        }
        if (!GrowArray(outStages) || !outStages.TryPushBack(std::move(st))) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "stage push failed", "stages"));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseRootTiers(
        CanonicalJsonReader& reader, AllocatorContext allocator, uint32_t d,
        Array<String>& outBoot, Array<String>& outScene, Array<String>& outOpt,
        ShaderPackageDiagnostic* outDiag) noexcept {
    bool tb = false, to = false, ts = false;
    Result<void> tr = reader.ReadObject(d, "tiers", [&](StringView tk, uint32_t td) noexcept -> Result<void> {
        if (tk == StringView("bootstrap")) {
            tb = true;
            return ParseSortedKeyArray(reader, allocator, td, outBoot, "tiers.bootstrap", outDiag);
        }
        if (tk == StringView("optional")) {
            to = true;
            return ParseSortedKeyArray(reader, allocator, td, outOpt, "tiers.optional", outDiag);
        }
        if (tk == StringView("scene")) {
            ts = true;
            return ParseSortedKeyArray(reader, allocator, td, outScene, "tiers.scene", outDiag);
        }
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "unknown field in tiers", "tiers", 0, tk));
    });
    if (tr.IsErr()) return tr;
    if (!tb || !to || !ts) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "tiers missing bootstrap/scene/optional", "tiers"));
    }
    return Result<void>::Success();
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseRootUses(
        CanonicalJsonReader& reader, AllocatorContext allocator, uint32_t d,
        Array<PipelineUseV2>& outUses, ShaderPackageDiagnostic* outDiag) noexcept {
    return reader.ReadArray(d, "uses", kMaxShaderPackageTableItems * 4u, [&](size_t idx, uint32_t) noexcept -> Result<void> {
        if (!reader.Consume('[')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected use tuple", "uses"));
        PipelineUseV2 u{};
        String srcStr, tierStr;
        if (Result<void> e = reader.ReadString(srcStr, false, "uses"); e.IsErr()) return e;
        if (!ParseUseSource(srcStr.View(), u.source)) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::InvalidArgument, "invalid use source", "uses", static_cast<uint32_t>(idx)));
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "uses"));
        if (Result<void> e = reader.ReadString(u.materialId, false, "uses"); e.IsErr()) return e;
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "uses"));
        if (Result<void> e = reader.ReadString(u.passId, false, "uses"); e.IsErr()) return e;
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "uses"));
        if (Result<void> e = reader.ReadString(u.sceneId, true, "uses"); e.IsErr()) return e;
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "uses"));
        if (Result<void> e = reader.ReadString(tierStr, false, "uses"); e.IsErr()) return e;
        if (!ParseTierV2(tierStr.View(), u.tier)) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::InvalidArgument, "invalid use tier", "uses", static_cast<uint32_t>(idx)));
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "uses"));
        Result<uint32_t> kv = reader.ReadU32("uses");
        if (kv.IsErr()) return kv.GetError();
        u.slotCountK = kv.Value();
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "uses"));
        Digest32 pd{};
        if (Result<void> e = reader.ReadStrictDigest(pd, &u.pipelineKey, "uses"); e.IsErr()) return e;
        if (!reader.Consume(']')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", "uses"));

        if (u.source == PipelineUseSource::Project && IsReservedEngineMaterialId(u.materialId.View())) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::InvalidArgument, "project use cannot use reserved Runtime2D. materialId prefix", "uses", static_cast<uint32_t>(idx), u.materialId.View()));
        }
        if (!IsValidSlotCountK(u.slotCountK)) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::InvalidArgument, "invalid slotCountK (must be 0,1,2,4,8)", "uses", static_cast<uint32_t>(idx)));
        }
        if ((u.tier == WarmupTier::Scene && u.sceneId.View().IsEmpty()) ||
            (u.tier != WarmupTier::Scene && !u.sceneId.View().IsEmpty())) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::InvalidArgument, "sceneId must be non-empty iff tier is scene", "uses", static_cast<uint32_t>(idx)));
        }
        if (outUses.Size() > 0 && CompareUseTuple(outUses[outUses.Size() - 1u], u) >= 0) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "uses must be strictly ascending without duplicates", "uses", static_cast<uint32_t>(idx)));
        }
        if (!GrowArray(outUses) || !outUses.TryPushBack(std::move(u))) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "use push failed", "uses"));
        }
        return Result<void>::Success();
    });
}

#if NOVA_SHADER_HAS_COMPUTE_PARSER
[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseRootComputePipelines(
        CanonicalJsonReader& reader, AllocatorContext allocator, uint32_t d,
        Array<ComputePipelineRecord>& outComputePipelines, ShaderPackageDiagnostic* outDiag) noexcept {
    return reader.ReadArray(d, "computePipelines", kMaxShaderPackageTableItems, [&](size_t idx, uint32_t pd) noexcept -> Result<void> {
        ComputePipelineRecord cp{};
        cp.requiredCapabilityNames = Array<String>(allocator);
        cp.layout = Array<ProgramResourceEntry>(allocator);
        bool hKey = false, hCs = false, hLay = false, hMap = false, hMapSha = false;
        bool hOutSha = false, hCaps = false, hShared = false, hWg = false;
        Result<void> pr = reader.ReadObject(pd, "computePipelines", [&](StringView pk, uint32_t fd) noexcept -> Result<void> {
            if (pk == StringView("computePipelineKey")) {
                hKey = true;
                Digest32 d0{};
                return reader.ReadStrictDigest(d0, &cp.computePipelineKey, "computePipelines.computePipelineKey");
            }
            if (pk == StringView("cs")) {
                hCs = true;
                Digest32 d0{};
                return reader.ReadStrictDigest(d0, &cp.csKey, "computePipelines.cs");
            }
            if (pk == StringView("layout")) {
                hLay = true;
                return ParseProgramMaterialLayoutArray(reader, allocator, fd, cp.layout, outDiag, 4u, "computePipelines.layout");
            }
            if (pk == StringView("mapping")) {
                hMap = true;
                return ParseProgramMapping(reader, allocator, fd, cp.mapping, "computePipelines.mapping", outDiag);
            }
            if (pk == StringView("mappingSha256")) {
                hMapSha = true;
                return reader.ReadStrictDigest(cp.mappingSha256, nullptr, "computePipelines.mappingSha256");
            }
            if (pk == StringView("outputLayoutSha256")) {
                hOutSha = true;
                return reader.ReadStrictDigest(cp.outputLayoutSha256, nullptr, "computePipelines.outputLayoutSha256");
            }
            if (pk == StringView("requiredCapabilities")) {
                hCaps = true;
                return reader.ReadArray(fd, "computePipelines.requiredCapabilities", 16u, [&](size_t cidx, uint32_t) noexcept -> Result<void> {
                    String capName;
                    if (Result<void> e = reader.ReadString(capName, false, "computePipelines.requiredCapabilities"); e.IsErr()) return e;
                    ComputeCapabilityBits bit = ComputeCapabilityBits::None;
                    if (!ParseComputeCapability(capName.View(), bit)) {
                        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "unknown compute capability", "computePipelines.requiredCapabilities", static_cast<uint32_t>(cidx), capName.View()));
                    }
                    if (cp.requiredCapabilityNames.Size() > 0 &&
                        detail::CompareKey(cp.requiredCapabilityNames[cp.requiredCapabilityNames.Size() - 1u].View(), capName.View()) >= 0) {
                        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "requiredCapabilities must be strictly ascending without duplicates", "computePipelines.requiredCapabilities", static_cast<uint32_t>(cidx), capName.View()));
                    }
                    cp.requiredCapabilities = cp.requiredCapabilities | bit;
                    if (!GrowArray(cp.requiredCapabilityNames) || !cp.requiredCapabilityNames.TryPushBack(std::move(capName))) {
                        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "cap alloc failed", "computePipelines.requiredCapabilities"));
                    }
                    return Result<void>::Success();
                });
            }
            if (pk == StringView("sharedMemoryBytes")) {
                hShared = true;
                Result<uint32_t> sm = reader.ReadU32("computePipelines.sharedMemoryBytes");
                if (sm.IsErr()) return sm.GetError();
                cp.sharedMemoryBytes = sm.Value();
                return Result<void>::Success();
            }
            if (pk == StringView("workgroupSize")) {
                hWg = true;
                if (!reader.Consume('[')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected workgroupSize tuple", "computePipelines.workgroupSize"));
                for (uint32_t axis = 0u; axis < 3u; ++axis) {
                    if (axis > 0u && !reader.Consume(',')) {
                        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ',' in workgroupSize", "computePipelines.workgroupSize"));
                    }
                    Result<uint32_t> v = reader.ReadU32("computePipelines.workgroupSize");
                    if (v.IsErr()) return v.GetError();
                    cp.workgroupSize[axis] = v.Value();
                }
                if (!reader.Consume(']')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']' in workgroupSize", "computePipelines.workgroupSize"));
                return Result<void>::Success();
            }
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "unknown field in computePipeline", "computePipelines", static_cast<uint32_t>(idx), pk));
        });
        if (pr.IsErr()) return pr;
        if (!hKey || !hCs || !hLay || !hMap || !hMapSha || !hOutSha || !hCaps || !hShared || !hWg) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "computePipeline missing required fields", "computePipelines", static_cast<uint32_t>(idx)));
        }
        if (outComputePipelines.Size() > 0 &&
            detail::CompareKey(outComputePipelines[outComputePipelines.Size() - 1u].computePipelineKey.View(), cp.computePipelineKey.View()) >= 0) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "computePipelines must be strictly ascending by computePipelineKey", "computePipelines", static_cast<uint32_t>(idx), cp.computePipelineKey.View()));
        }
        if (!GrowArray(outComputePipelines) || !outComputePipelines.TryPushBack(std::move(cp))) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "computePipeline push failed", "computePipelines"));
        }
        return Result<void>::Success();
    });
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ParseRootComputeUses(
        CanonicalJsonReader& reader, AllocatorContext allocator, uint32_t d,
        Array<ComputeUseRecord>& outComputeUses, ShaderPackageDiagnostic* outDiag) noexcept {
    return reader.ReadArray(d, "computeUses", kMaxShaderPackageTableItems * 4u, [&](size_t idx, uint32_t) noexcept -> Result<void> {
        if (!reader.Consume('[')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected computeUse tuple", "computeUses"));
        ComputeUseRecord cu{};
        String srcStr, tierStr, modeStr;
        if (Result<void> e = reader.ReadString(srcStr, false, "computeUses"); e.IsErr()) return e;
        if (!ParseUseSource(srcStr.View(), cu.source)) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::InvalidArgument, "invalid computeUse source", "computeUses", static_cast<uint32_t>(idx)));
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "computeUses"));
        if (Result<void> e = reader.ReadString(cu.materialId, false, "computeUses"); e.IsErr()) return e;
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "computeUses"));
        if (Result<void> e = reader.ReadString(cu.passId, false, "computeUses"); e.IsErr()) return e;
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "computeUses"));
        if (Result<void> e = reader.ReadString(cu.sceneId, true, "computeUses"); e.IsErr()) return e;
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "computeUses"));
        if (Result<void> e = reader.ReadString(tierStr, false, "computeUses"); e.IsErr()) return e;
        if (!ParseTierV2(tierStr.View(), cu.tier)) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::InvalidArgument, "invalid computeUse tier", "computeUses", static_cast<uint32_t>(idx)));
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "computeUses"));
        if (Result<void> e = reader.ReadString(modeStr, false, "computeUses"); e.IsErr()) return e;
        if (!ParseComputeDrawMode(modeStr.View(), cu.drawMode)) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::InvalidArgument, "invalid computeUse drawMode", "computeUses", static_cast<uint32_t>(idx)));
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "computeUses"));
        if (Result<void> e = reader.ReadString(cu.pairedGraphicsPipelineKey, true, "computeUses"); e.IsErr()) return e;
        if (!cu.pairedGraphicsPipelineKey.View().IsEmpty()) {
            Digest32 pgd{};
            if (!ParseStrictLowerHexDigest(cu.pairedGraphicsPipelineKey.View(), pgd)) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "invalid pairedGraphicsPipelineKey digest", "computeUses", static_cast<uint32_t>(idx), cu.pairedGraphicsPipelineKey.View()));
            }
        }
        if (!reader.Consume(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ','", "computeUses"));
        Digest32 cpd{};
        if (Result<void> e = reader.ReadStrictDigest(cpd, &cu.computePipelineKey, "computeUses"); e.IsErr()) return e;
        if (!reader.Consume(']')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected ']'", "computeUses"));

        if (cu.source == PipelineUseSource::Project && IsReservedEngineMaterialId(cu.materialId.View())) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::InvalidArgument, "project computeUse cannot use reserved Runtime2D. prefix", "computeUses", static_cast<uint32_t>(idx), cu.materialId.View()));
        }
        if ((cu.tier == WarmupTier::Scene && cu.sceneId.View().IsEmpty()) ||
            (cu.tier != WarmupTier::Scene && !cu.sceneId.View().IsEmpty())) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::InvalidArgument, "computeUse sceneId must be non-empty iff tier is scene", "computeUses", static_cast<uint32_t>(idx)));
        }
        if (outComputeUses.Size() > 0 && CompareComputeUseTuple(outComputeUses[outComputeUses.Size() - 1u], cu) >= 0) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "computeUses must be strictly ascending without duplicates", "computeUses", static_cast<uint32_t>(idx)));
        }
        if (!GrowArray(outComputeUses) || !outComputeUses.TryPushBack(std::move(cu))) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "computeUse push failed", "computeUses"));
        }
        return Result<void>::Success();
    });
}
#else
[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ExpectEmptyComputeArray(
        CanonicalJsonReader& reader, AllocatorContext allocator, uint32_t d,
        const char* fieldPath, ShaderPackageDiagnostic* outDiag) noexcept {
    if (d >= kMaxCanonicalJsonDepth) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::OutOfCapacity, "JSON nesting exceeds depth limit", fieldPath));
    }
    if (!reader.Consume('[')) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "expected '['", fieldPath));
    }
    if (!reader.Consume(']')) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Target, ErrorCode::UnsupportedPlatform, "WebGL2 requires empty compute tables", fieldPath));
    }
    return Result<void>::Success();
}
#endif

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ValidateStagesV2(
        AllocatorContext allocator,
        uint32_t schemaVersion,
        const TargetBackendProfile& profile,
        StringView target,
        StringView backendName,
        StringView buildId,
        const Array<StageRecordV2>& stages,
        ShaderPackageDiagnostic* outDiag) noexcept {
    for (size_t i = 0; i < stages.Size(); ++i) {
        const StageRecordV2& st = stages[i];
        if (st.nvshVersion != profile.nvshVersion) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Target, ErrorCode::VersionMismatch, "stage nvshVersion mismatches target profile", "stages.nvshVersion", static_cast<uint32_t>(i), st.variantKey.View(), {}, {}, target, backendName, buildId, st.bundlePath.View()));
        }
        if (st.stage == rhi::ShaderStage::Compute) {
            if (schemaVersion < kShaderPackageUnifiedSchemaVersion) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::VersionMismatch, "compute stage requires unified schemaVersion=3", "stages.stage", static_cast<uint32_t>(i), st.variantKey.View()));
            }
            if (profile.isEssl) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Target, ErrorCode::UnsupportedPlatform, "ESSL targets (WebGL2/GLES3) forbid compute stages", "stages.stage", static_cast<uint32_t>(i), st.variantKey.View(), {}, {}, target, backendName, buildId, st.bundlePath.View()));
            }
            if (st.outputOrientation != ShaderSurfaceKind::Direct) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Stage, ErrorCode::InvalidArgument, "compute outputOrientation must be Direct", "stages.outputOrientation", static_cast<uint32_t>(i), st.variantKey.View()));
            }
            if (!st.reflection.inputs.IsEmpty()) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Stage, ErrorCode::InvalidArgument, "compute stage inputs must be empty", "stages.reflection.layout.inputs", static_cast<uint32_t>(i), st.variantKey.View()));
            }
        }
        for (size_t ri = 0; ri < st.reflection.resources.Size(); ++ri) {
            const StageReflectionResource& r = st.reflection.resources[ri];
            if (IsStorageResourceKind(r.kind)) {
                if (schemaVersion < kShaderPackageUnifiedSchemaVersion) {
                    return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::VersionMismatch, "storage resources require unified schemaVersion=3", "stages.reflection.layout.resources", static_cast<uint32_t>(i), st.variantKey.View()));
                }
                if (profile.isEssl) {
                    return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Target, ErrorCode::UnsupportedPlatform, "ESSL targets (WebGL2/GLES3) forbid storage resources", "stages.reflection.layout.resources", static_cast<uint32_t>(i), st.variantKey.View(), {}, {}, target, backendName, buildId, st.bundlePath.View()));
                }
                if (IsWritableResourceKind(r.kind) && st.stage != rhi::ShaderStage::Compute) {
                    return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Stage, ErrorCode::InvalidArgument, "writable storage resources are only permitted in compute stages", "stages.reflection.layout.resources", static_cast<uint32_t>(i), st.variantKey.View()));
                }
            }
        }
        if (profile.isEssl && st.entryPoint.View() != StringView("main")) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Stage, ErrorCode::InvalidArgument, "ESSL stage entryPoint must be 'main'", "stages.entryPoint", static_cast<uint32_t>(i), st.variantKey.View(), StringView("main"), st.entryPoint.View()));
        }
        if (st.stage == rhi::ShaderStage::Fragment) {
            if (st.outputOrientation != ShaderSurfaceKind::Direct) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Stage, ErrorCode::InvalidArgument, "fragment outputOrientation must be Direct", "stages.outputOrientation", static_cast<uint32_t>(i), st.variantKey.View()));
            }
            if (!st.reflection.inputs.IsEmpty()) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Stage, ErrorCode::InvalidArgument, "fragment stage inputs must be empty", "stages.reflection.layout.inputs", static_cast<uint32_t>(i), st.variantKey.View()));
            }
        }
        if (!profile.isMetal && !st.reflection.metalBindings.IsEmpty()) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Target, ErrorCode::InvalidArgument, "non-Metal stage must have empty metalBindings", "stages.reflection.metalBindings", static_cast<uint32_t>(i), st.variantKey.View()));
        }
        if (!kWebShipping && profile.isMetal) {
            if (st.reflection.metalBindings.Size() != st.reflection.resources.Size()) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Stage, ErrorCode::IncompatibleContent, "Metal stage metalBindings count must match layout.resources", "stages.reflection.metalBindings", static_cast<uint32_t>(i), st.variantKey.View()));
            }
            for (size_t mi = 0; mi < st.reflection.metalBindings.Size(); ++mi) {
                const StageMetalBinding& mb = st.reflection.metalBindings[mi];
                const bool validWireKind = (mb.kind == ReflectionResourceKind::Buffer ||
                                            mb.kind == ReflectionResourceKind::Texture ||
                                            mb.kind == ReflectionResourceKind::Sampler);
                const StageReflectionResource* res = FindStageResource(st.reflection.resources, mb.group, mb.binding);
                if (!validWireKind || res == nullptr ||
                    MetalWireKindForResource(res->kind) != MetalWireKindForResource(mb.kind)) {
                    return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Stage, ErrorCode::IncompatibleContent, "Metal binding does not match layout.resources entry", "stages.reflection.metalBindings", static_cast<uint32_t>(i), st.variantKey.View()));
                }
            }
        }
        for (size_t pi = 0; pi < st.reflection.pairs.Size(); ++pi) {
            const StageReflectionPair& p = st.reflection.pairs[pi];
            if (profile.isEssl && p.name.View().IsEmpty()) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Stage, ErrorCode::InvalidArgument, "ESSL pair requires non-empty uniform name", "stages.reflection.pairs", static_cast<uint32_t>(i), st.variantKey.View()));
            }
            if (!profile.isEssl && (!p.name.View().IsEmpty() || p.mayOptimize)) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Stage, ErrorCode::InvalidArgument, "non-ESSL pair must have empty name and mayOptimize=false", "stages.reflection.pairs", static_cast<uint32_t>(i), st.variantKey.View()));
            }
        }

        CanonicalJsonWriter lw(allocator);
        if (!WriteStageLayoutJson(lw, st.reflection)) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Stage, ErrorCode::OutOfMemory, "layout serialize failed"));
        }
        const Digest32 expectedLayout = ComputeSha256(lw.View().Data(), lw.View().Size());
        if (expectedLayout != st.layoutSha256) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Stage, ErrorCode::IncompatibleContent, "stage layoutSha256 mismatch", "stages.layoutSha256", static_cast<uint32_t>(i), st.variantKey.View()));
        }

        CanonicalJsonWriter rw(allocator);
        if (!WriteStageReflectionJson(rw, st.reflection)) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Stage, ErrorCode::OutOfMemory, "reflection serialize failed"));
        }
        const Digest32 expectedRefl = ComputeSha256(rw.View().Data(), rw.View().Size());
        if (expectedRefl != st.reflectionSha256) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Stage, ErrorCode::IncompatibleContent, "stage reflectionSha256 mismatch", "stages.reflectionSha256", static_cast<uint32_t>(i), st.variantKey.View()));
        }

        CanonicalJsonWriter vw(allocator);
        if (!vw.AppendRaw(StringView("[\"stage\",")) || !vw.WriteU32(schemaVersion) ||
            !vw.AppendChar(',') || !vw.WriteString(target) ||
            !vw.AppendChar(',') || !vw.WriteString(backendName) ||
            !vw.AppendChar(',') || !vw.WriteU32(st.nvshVersion) ||
            !vw.AppendChar(',') || !vw.WriteString(StringView(StageV2Name(st.stage))) ||
            !vw.AppendChar(',') || !vw.WriteString(st.entryPoint.View()) ||
            !vw.AppendChar(',') || !vw.WriteString(StringView(OrientationV2Name(st.outputOrientation))) ||
            !vw.AppendChar(',') || !WriteStageRequestJson(vw, st.request) ||
            !vw.AppendChar(',') || !vw.WriteHexDigest(st.layoutSha256) || !vw.AppendChar(']')) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Stage, ErrorCode::OutOfMemory, "variantKey serialize failed"));
        }
        const Digest32 expectedVariantDigest = ComputeSha256(vw.View().Data(), vw.View().Size());
        char expectedVariantHex[65]{};
        FormatDigestHex(expectedVariantDigest, expectedVariantHex);
        if (st.variantKey.View() != StringView(expectedVariantHex, 64u)) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Stage, ErrorCode::IncompatibleContent, "stage variantKey mismatch", "stages.variantKey", static_cast<uint32_t>(i), st.variantKey.View(), StringView(expectedVariantHex, 64u), st.variantKey.View()));
        }
    }
    return Result<void>::Success();
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ValidateProgramsV2(
        AllocatorContext allocator,
        uint32_t schemaVersion,
        const TargetBackendProfile& profile,
        StringView target,
        StringView backendName,
        const Array<StageRecordV2>& stages,
        Array<ProgramRecordV2>& programs,
        ShaderPackageDiagnostic* outDiag) noexcept {
    for (size_t i = 0; i < programs.Size(); ++i) {
        ProgramRecordV2& prog = programs.Data()[i];
        if (!prog.linkOptions.IsEmpty()) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::InvalidArgument, "v2 programs only allow empty linkOptions", "programs.linkOptions", static_cast<uint32_t>(i), prog.programKey.View()));
        }
        const size_t vsIdx = detail::LowerBound(stages, [&](const StageRecordV2& s) noexcept {
            return detail::CompareKey(s.variantKey.View(), prog.vsKey.View()) < 0;
        });
        const size_t fsIdx = detail::LowerBound(stages, [&](const StageRecordV2& s) noexcept {
            return detail::CompareKey(s.variantKey.View(), prog.fsKey.View()) < 0;
        });
        if (vsIdx >= stages.Size() || stages[vsIdx].variantKey.View() != prog.vsKey.View() ||
            stages[vsIdx].stage != rhi::ShaderStage::Vertex) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::NotFound, "program vs does not resolve to vertex stage", "programs.vs", static_cast<uint32_t>(i), prog.vsKey.View()));
        }
        if (fsIdx >= stages.Size() || stages[fsIdx].variantKey.View() != prog.fsKey.View() ||
            stages[fsIdx].stage != rhi::ShaderStage::Fragment) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::NotFound, "program fs does not resolve to fragment stage", "programs.fs", static_cast<uint32_t>(i), prog.fsKey.View()));
        }
        prog.vsIndex = static_cast<uint32_t>(vsIdx);
        prog.fsIndex = static_cast<uint32_t>(fsIdx);

        const StageRecordV2& vs = stages[vsIdx];
        const StageRecordV2& fs = stages[fsIdx];
        if (!InputsEqual(prog.inputs, vs.reflection.inputs)) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::IncompatibleContent, "program inputs disagree with VS reflection inputs", "programs.inputs", static_cast<uint32_t>(i), prog.programKey.View()));
        }

        Array<ProgramResourceEntry> mergedLayout(allocator);
        ProgramMapping mergedMapping{};
        Digest32 mergedMappingSha{};
        Result<void> mr = MergeStageReflections(allocator, vs.reflection, fs.reflection,
                                                profile.isEssl, profile.isMetal,
                                                mergedLayout, mergedMapping, mergedMappingSha, outDiag);
        if (mr.IsErr()) return mr;

        if (!MaterialLayoutsEqual(prog.materialLayout, mergedLayout)) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::IncompatibleContent, "program materialLayout disagrees with merged stage reflections", "programs.materialLayout", static_cast<uint32_t>(i), prog.programKey.View()));
        }
        if (!MappingsEqual(prog.mapping, mergedMapping) || prog.mappingSha256 != mergedMappingSha) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::IncompatibleContent, "program mapping or mappingSha256 disagrees with merged stage reflections", "programs.mapping", static_cast<uint32_t>(i), prog.programKey.View()));
        }

        CanonicalJsonWriter pw(allocator);
        if (!pw.AppendRaw(StringView("[\"program\",")) || !pw.WriteU32(schemaVersion) ||
            !pw.AppendChar(',') || !pw.WriteString(target) ||
            !pw.AppendChar(',') || !pw.WriteString(backendName) ||
            !pw.AppendChar(',') || !pw.WriteString(prog.vsKey.View()) ||
            !pw.AppendChar(',') || !pw.WriteString(prog.fsKey.View()) ||
            !pw.AppendChar(',') || !pw.WriteHexDigest(vs.payloadSha256) ||
            !pw.AppendChar(',') || !pw.WriteHexDigest(fs.payloadSha256) ||
            !pw.AppendChar(',') || !pw.WriteHexDigest(vs.reflectionSha256) ||
            !pw.AppendChar(',') || !pw.WriteHexDigest(fs.reflectionSha256) ||
            !pw.AppendChar(',') || !WriteInputsJson(pw, Span<const StageReflectionInput>(prog.inputs.Data(), prog.inputs.Size())) ||
            !pw.AppendChar(',') || !WriteMaterialLayoutJson(pw, Span<const ProgramResourceEntry>(prog.materialLayout.Data(), prog.materialLayout.Size())) ||
            !pw.AppendChar(',') || !pw.WriteHexDigest(prog.mappingSha256) ||
            !pw.AppendRaw(StringView(",[]]"))) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::OutOfMemory, "programKey serialize failed"));
        }
        const Digest32 expectedProgDigest = ComputeSha256(pw.View().Data(), pw.View().Size());
        char expectedProgHex[65]{};
        FormatDigestHex(expectedProgDigest, expectedProgHex);
        if (prog.programKey.View() != StringView(expectedProgHex, 64u)) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::IncompatibleContent, "programKey mismatch", "programs.programKey", static_cast<uint32_t>(i), prog.programKey.View(), StringView(expectedProgHex, 64u), prog.programKey.View()));
        }
    }
    return Result<void>::Success();
}

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ValidatePipelinesV2(
        AllocatorContext allocator,
        uint32_t schemaVersion,
        const Array<ProgramRecordV2>& programs,
        Array<PipelineRecordV2>& pipelines,
        ShaderPackageDiagnostic* outDiag) noexcept {
    for (size_t i = 0; i < pipelines.Size(); ++i) {
        PipelineRecordV2& pipe = pipelines.Data()[i];
        const size_t progIdx = detail::LowerBound(programs, [&](const ProgramRecordV2& p) noexcept {
            return detail::CompareKey(p.programKey.View(), pipe.programKey.View()) < 0;
        });
        if (progIdx >= programs.Size() || programs[progIdx].programKey.View() != pipe.programKey.View()) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::NotFound, "pipeline programKey not found", "pipelines.programKey", static_cast<uint32_t>(i), pipe.pipelineKey.View()));
        }
        pipe.programIndex = static_cast<uint32_t>(progIdx);
        const ProgramRecordV2& prog = programs[progIdx];

        if (pipe.sampleCount == 0u || (pipe.sampleCount != 1u && pipe.sampleCount != 2u && pipe.sampleCount != 4u && pipe.sampleCount != 8u)) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "invalid sampleCount", "pipelines.sampleCount", static_cast<uint32_t>(i), pipe.pipelineKey.View()));
        }
        if (pipe.colorTargets.IsEmpty() && pipe.depthStencil.format == rhi::Format::Undefined) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "pipeline has no color or depth attachment", "pipelines.colorTargets", static_cast<uint32_t>(i), pipe.pipelineKey.View()));
        }
        if (pipe.depthStencil.format == rhi::Format::Undefined &&
            (pipe.depthStencil.depthWriteEnabled || pipe.depthStencil.depthCompare != rhi::CompareOp::Always ||
             pipe.depthStencil.stencilEnabled)) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "undefined depth format must use [Undefined,false,Always,false]", "pipelines.depthStencil", static_cast<uint32_t>(i), pipe.pipelineKey.View()));
        }
        if (pipe.depthStencil.stencilEnabled && pipe.depthStencil.format != rhi::Format::D24UnormS8Uint) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "stencilEnabled requires D24UnormS8Uint depth-stencil format", "pipelines.depthStencil", static_cast<uint32_t>(i), pipe.pipelineKey.View()));
        }
        if (pipe.vertexAttributes.Size() != prog.inputs.Size()) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::IncompatibleContent, "vertexAttributes count mismatches VS reflection inputs", "pipelines.vertexLayout.attributes", static_cast<uint32_t>(i), pipe.pipelineKey.View()));
        }
        bool bufSlotUsed[8]{};
        for (size_t bi = 0; bi < pipe.vertexBuffers.Size(); ++bi) {
            if (pipe.vertexBuffers[bi].slot >= 8u || pipe.vertexBuffers[bi].stride == 0u || pipe.vertexBuffers[bi].stride > 4096u ||
                (pipe.vertexBuffers[bi].stride % 4u) != 0u) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "invalid vertex buffer slot or stride", "pipelines.vertexLayout.buffers", static_cast<uint32_t>(i), pipe.pipelineKey.View()));
            }
        }
        for (size_t ai = 0; ai < pipe.vertexAttributes.Size(); ++ai) {
            const PackageVertexAttribute& attr = pipe.vertexAttributes[ai];
            const StageReflectionInput& inp = prog.inputs[ai];
            if (attr.location >= kMaxVertexInputLocations || attr.location != inp.location ||
                PackageVertexFormatScalar(attr.format) != inp.scalar ||
                PackageVertexFormatComponents(attr.format) != inp.components) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::IncompatibleContent, "vertex attribute does not match VS input scalar/components", "pipelines.vertexLayout.attributes", static_cast<uint32_t>(i), pipe.pipelineKey.View()));
            }
            const rhi::VertexBufferLayout* vbuf = nullptr;
            size_t vbufIdx = 0;
            for (size_t bi = 0; bi < pipe.vertexBuffers.Size(); ++bi) {
                if (pipe.vertexBuffers[bi].slot == attr.bufferSlot) {
                    vbuf = pipe.vertexBuffers.TryGet(bi);
                    vbufIdx = bi;
                    break;
                }
            }
            if (vbuf == nullptr) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::NotFound, "vertex attribute references missing buffer slot", "pipelines.vertexLayout.attributes", static_cast<uint32_t>(i), pipe.pipelineKey.View()));
            }
            bufSlotUsed[vbufIdx] = true;
            const uint32_t fmtBytes = PackageVertexFormatByteSize(attr.format);
            const uint32_t attrAlign = (attr.format == PackageVertexFormat::Uint16x2 || attr.format == PackageVertexFormat::Uint16x4) ? 2u : 4u;
            if ((attr.offset % attrAlign) != 0u) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidAlignment, "vertex attribute offset is misaligned for its format", "pipelines.vertexLayout.attributes", static_cast<uint32_t>(i), pipe.pipelineKey.View()));
            }
            if (attr.offset > vbuf->stride || static_cast<uint64_t>(fmtBytes) > vbuf->stride - attr.offset) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "vertex attribute exceeds buffer stride", "pipelines.vertexLayout.attributes", static_cast<uint32_t>(i), pipe.pipelineKey.View()));
            }
            const uint64_t aStart = attr.offset;
            const uint64_t aEnd = aStart + fmtBytes;
            for (size_t aj = 0; aj < ai; ++aj) {
                const PackageVertexAttribute& prev = pipe.vertexAttributes[aj];
                if (prev.bufferSlot != attr.bufferSlot) {
                    continue;
                }
                const uint64_t bStart = prev.offset;
                const uint64_t bEnd = bStart + PackageVertexFormatByteSize(prev.format);
                if (aStart < bEnd && bStart < aEnd) {
                    return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "overlapping vertex attribute byte ranges in same buffer slot", "pipelines.vertexLayout.attributes", static_cast<uint32_t>(i), pipe.pipelineKey.View()));
                }
            }
        }
        for (size_t bi = 0; bi < pipe.vertexBuffers.Size(); ++bi) {
            if (!bufSlotUsed[bi]) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "unused vertex buffer slot declared without attributes", "pipelines.vertexLayout.buffers", static_cast<uint32_t>(i), pipe.pipelineKey.View()));
            }
        }

        CanonicalJsonWriter kw(allocator);
        if (!WritePipelineKeyInputJson(kw, pipe, schemaVersion)) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::OutOfMemory, "pipelineKey serialize failed"));
        }
        const Digest32 expectedPipeDigest = ComputeSha256(kw.View().Data(), kw.View().Size());
        char expectedPipeHex[65]{};
        FormatDigestHex(expectedPipeDigest, expectedPipeHex);
        if (pipe.pipelineKey.View() != StringView(expectedPipeHex, 64u)) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::IncompatibleContent, "pipelineKey mismatch", "pipelines.pipelineKey", static_cast<uint32_t>(i), pipe.pipelineKey.View(), StringView(expectedPipeHex, 64u), pipe.pipelineKey.View()));
        }
    }
    return Result<void>::Success();
}

#if NOVA_SHADER_HAS_COMPUTE_PARSER
[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ValidateComputePipelinesV3(
        AllocatorContext allocator,
        uint32_t schemaVersion,
        const TargetBackendProfile& profile,
        StringView target,
        StringView backendName,
        const Array<StageRecordV2>& stages,
        Array<ComputePipelineRecord>& computePipelines,
        ShaderPackageDiagnostic* outDiag) noexcept {
    if (profile.isEssl && !computePipelines.IsEmpty()) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Target, ErrorCode::UnsupportedPlatform, "ESSL targets require empty computePipelines", "computePipelines"));
    }
    for (size_t i = 0; i < computePipelines.Size(); ++i) {
        ComputePipelineRecord& cp = computePipelines.Data()[i];
        const size_t csIdx = detail::LowerBound(stages, [&](const StageRecordV2& s) noexcept {
            return detail::CompareKey(s.variantKey.View(), cp.csKey.View()) < 0;
        });
        if (csIdx >= stages.Size() || stages[csIdx].variantKey.View() != cp.csKey.View() ||
            stages[csIdx].stage != rhi::ShaderStage::Compute) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::NotFound, "computePipeline cs does not resolve to compute stage", "computePipelines.cs", static_cast<uint32_t>(i), cp.csKey.View()));
        }
        cp.csIndex = static_cast<uint32_t>(csIdx);
        const StageRecordV2& cs = stages[csIdx];

        if (cp.workgroupSize[0] == 0u || cp.workgroupSize[1] == 0u || cp.workgroupSize[2] == 0u) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "compute workgroupSize axes must all be >= 1", "computePipelines.workgroupSize", static_cast<uint32_t>(i), cp.computePipelineKey.View()));
        }
        size_t xy = 0;
        size_t xyz = 0;
        if (!CheckByteSize(cp.workgroupSize[0], cp.workgroupSize[1], xy) ||
            !CheckByteSize(xy, cp.workgroupSize[2], xyz) || xyz > kMaxComputeWorkgroupThreads) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::OutOfCapacity, "compute workgroup thread count exceeds limit", "computePipelines.workgroupSize", static_cast<uint32_t>(i), cp.computePipelineKey.View()));
        }
        if (cp.sharedMemoryBytes > kMaxComputeSharedMemoryBytes) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::OutOfCapacity, "compute sharedMemoryBytes exceeds limit", "computePipelines.sharedMemoryBytes", static_cast<uint32_t>(i), cp.computePipelineKey.View()));
        }
        if (!HasComputeCapability(cp.requiredCapabilities, ComputeCapabilityBits::Compute)) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "computePipeline must declare Compute capability", "computePipelines.requiredCapabilities", static_cast<uint32_t>(i), cp.computePipelineKey.View()));
        }

        // Independently derive layout (visibility=4), mapping (stageBit=4), and outputLayoutSha256.
        Array<ProgramResourceEntry> expectedLayout(allocator);
        Array<StageReflectionResource> writableResources(allocator);
        bool usesStorageBuf = false;
        bool usesStorageTex = false;
        for (size_t ri = 0; ri < cs.reflection.resources.Size(); ++ri) {
            const StageReflectionResource& r = cs.reflection.resources[ri];
            if (r.kind == ReflectionResourceKind::StorageBufferRead ||
                r.kind == ReflectionResourceKind::StorageBufferReadWrite) {
                usesStorageBuf = true;
            }
            if (r.kind == ReflectionResourceKind::StorageTextureRead ||
                r.kind == ReflectionResourceKind::StorageTextureReadWrite) {
                usesStorageTex = true;
            }
            ProgramResourceEntry pe{};
            pe.group = r.group;
            pe.binding = r.binding;
            pe.kind = r.kind;
            pe.byteSize = r.byteSize;
            pe.stageVisibility = 4u;
            if (!CloneMembers(allocator, r.members, pe.members) ||
                !GrowArray(expectedLayout) || !expectedLayout.TryPushBack(std::move(pe))) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::OutOfMemory, "compute layout build failed"));
            }
            if (IsWritableResourceKind(r.kind)) {
                StageReflectionResource wr{};
                wr.group = r.group;
                wr.binding = r.binding;
                wr.kind = r.kind;
                wr.byteSize = r.byteSize;
                if (!CloneMembers(allocator, r.members, wr.members) ||
                    !GrowArray(writableResources) || !writableResources.TryPushBack(std::move(wr))) {
                    return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::OutOfMemory, "compute output layout build failed"));
                }
            }
        }
        if (usesStorageBuf && !HasComputeCapability(cp.requiredCapabilities, ComputeCapabilityBits::StorageBuffer)) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "computePipeline using storage buffer must declare StorageBuffer capability", "computePipelines.requiredCapabilities", static_cast<uint32_t>(i), cp.computePipelineKey.View()));
        }
        if (usesStorageTex && !HasComputeCapability(cp.requiredCapabilities, ComputeCapabilityBits::StorageTexture)) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument, "computePipeline using storage texture must declare StorageTexture capability", "computePipelines.requiredCapabilities", static_cast<uint32_t>(i), cp.computePipelineKey.View()));
        }
        if (!MaterialLayoutsEqual(cp.layout, expectedLayout)) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::IncompatibleContent, "computePipeline layout disagrees with compute stage reflection", "computePipelines.layout", static_cast<uint32_t>(i), cp.computePipelineKey.View()));
        }

        ProgramMapping expectedMapping{};
        expectedMapping.blocks = Array<ProgramBlockMapping>(allocator);
        expectedMapping.pairs = Array<ProgramPairMapping>(allocator);
        expectedMapping.metalBindings = Array<ProgramMetalBinding>(allocator);
        for (size_t bi = 0; bi < cs.reflection.blocks.Size(); ++bi) {
            const StageReflectionBlock& b = cs.reflection.blocks[bi];
            ProgramBlockMapping bm{};
            bm.group = b.group;
            bm.binding = b.binding;
            bm.point = static_cast<uint32_t>(bi);
            bm.aliases = Array<ProgramBindingAlias>(allocator);
            ProgramBindingAlias alias{};
            alias.stageBit = 4u;
            alias.mayOptimize = b.mayOptimize;
            if (!TryCopyString(allocator, b.name.View(), alias.name) ||
                !GrowArray(bm.aliases) || !bm.aliases.TryPushBack(std::move(alias)) ||
                !GrowArray(expectedMapping.blocks) || !expectedMapping.blocks.TryPushBack(std::move(bm))) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::OutOfMemory, "compute mapping block build failed"));
            }
        }
        for (size_t pi = 0; pi < cs.reflection.pairs.Size(); ++pi) {
            const StageReflectionPair& p = cs.reflection.pairs[pi];
            ProgramPairMapping pm{};
            pm.imageGroup = p.imageGroup;
            pm.imageBinding = p.imageBinding;
            pm.samplerGroup = p.samplerGroup;
            pm.samplerBinding = p.samplerBinding;
            pm.unit = static_cast<uint32_t>(pi);
            pm.aliases = Array<ProgramBindingAlias>(allocator);
            ProgramBindingAlias alias{};
            alias.stageBit = 4u;
            alias.mayOptimize = p.mayOptimize;
            if (!TryCopyString(allocator, p.name.View(), alias.name) ||
                !GrowArray(pm.aliases) || !pm.aliases.TryPushBack(std::move(alias)) ||
                !GrowArray(expectedMapping.pairs) || !expectedMapping.pairs.TryPushBack(std::move(pm))) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::OutOfMemory, "compute mapping pair build failed"));
            }
        }
        if (profile.isMetal) {
            uint32_t nextBuf = 0u, nextTex = 0u, nextSmp = 0u;
            for (size_t mi = 0; mi < cs.reflection.metalBindings.Size(); ++mi) {
                const StageMetalBinding& src = cs.reflection.metalBindings[mi];
                if (IsBufferResourceKind(src.kind)) {
                    if (src.index != nextBuf++) {
                        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::InvalidArgument, "Metal compute buffer binding indices must be contiguous from 0", "computePipelines.mapping.metalBindings", static_cast<uint32_t>(mi)));
                    }
                } else if (IsTextureResourceKind(src.kind)) {
                    if (src.index != nextTex++) {
                        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::InvalidArgument, "Metal compute texture binding indices must be contiguous from 0", "computePipelines.mapping.metalBindings", static_cast<uint32_t>(mi)));
                    }
                } else {
                    if (src.index != nextSmp++) {
                        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::InvalidArgument, "Metal compute sampler binding indices must be contiguous from 0", "computePipelines.mapping.metalBindings", static_cast<uint32_t>(mi)));
                    }
                }
                ProgramMetalBinding dst{4u, src.group, src.binding, src.element, src.kind, src.index};
                if (!GrowArray(expectedMapping.metalBindings) || !expectedMapping.metalBindings.TryPushBack(dst)) {
                    return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::OutOfMemory, "compute metal binding build failed"));
                }
            }
        }
        String mappingJson;
        Digest32 expectedMapSha{};
        Result<void> serMap = SerializeProgramMappingCanonical(allocator, expectedMapping, mappingJson, expectedMapSha);
        if (serMap.IsErr()) return serMap;
        if (!MappingsEqual(cp.mapping, expectedMapping) || cp.mappingSha256 != expectedMapSha) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::IncompatibleContent, "computePipeline mapping or mappingSha256 mismatch", "computePipelines.mapping", static_cast<uint32_t>(i), cp.computePipelineKey.View()));
        }

        CanonicalJsonWriter ow(allocator);
        if (!WriteStageResourcesJson(ow, Span<const StageReflectionResource>(writableResources.Data(), writableResources.Size()))) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::OutOfMemory, "compute outputLayout serialize failed"));
        }
        const Digest32 expectedOutSha = ComputeSha256(ow.View().Data(), ow.View().Size());
        if (expectedOutSha != cp.outputLayoutSha256) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::IncompatibleContent, "computePipeline outputLayoutSha256 mismatch", "computePipelines.outputLayoutSha256", static_cast<uint32_t>(i), cp.computePipelineKey.View()));
        }

        CanonicalJsonWriter cw(allocator);
        if (!cw.AppendRaw(StringView("[\"compute\",")) || !cw.WriteU32(schemaVersion) ||
            !cw.AppendChar(',') || !cw.WriteString(target) ||
            !cw.AppendChar(',') || !cw.WriteString(backendName) ||
            !cw.AppendChar(',') || !cw.WriteString(cp.csKey.View()) ||
            !cw.AppendChar(',') || !cw.WriteHexDigest(cs.payloadSha256) ||
            !cw.AppendChar(',') || !cw.WriteHexDigest(cs.reflectionSha256) ||
            !cw.AppendRaw(StringView(",[")) || !cw.WriteU32(cp.workgroupSize[0]) ||
            !cw.AppendChar(',') || !cw.WriteU32(cp.workgroupSize[1]) ||
            !cw.AppendChar(',') || !cw.WriteU32(cp.workgroupSize[2]) ||
            !cw.AppendRaw(StringView("],")) || !cw.WriteU32(cp.sharedMemoryBytes) ||
            !cw.AppendRaw(StringView(",["))) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::OutOfMemory, "computePipelineKey serialize failed"));
        }
        for (size_t ci = 0; ci < cp.requiredCapabilityNames.Size(); ++ci) {
            if (ci > 0 && !cw.AppendChar(',')) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::OutOfMemory, "computePipelineKey serialize failed"));
            if (!cw.WriteString(cp.requiredCapabilityNames[ci].View())) return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::OutOfMemory, "computePipelineKey serialize failed"));
        }
        if (!cw.AppendRaw(StringView("],")) ||
            !WriteMaterialLayoutJson(cw, Span<const ProgramResourceEntry>(cp.layout.Data(), cp.layout.Size())) ||
            !cw.AppendChar(',') || !cw.WriteHexDigest(cp.mappingSha256) ||
            !cw.AppendChar(',') || !cw.WriteHexDigest(cp.outputLayoutSha256) ||
            !cw.AppendChar(']')) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::OutOfMemory, "computePipelineKey serialize failed"));
        }
        const Digest32 expectedCpDigest = ComputeSha256(cw.View().Data(), cw.View().Size());
        char expectedCpHex[65]{};
        FormatDigestHex(expectedCpDigest, expectedCpHex);
        if (cp.computePipelineKey.View() != StringView(expectedCpHex, 64u)) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::IncompatibleContent, "computePipelineKey mismatch", "computePipelines.computePipelineKey", static_cast<uint32_t>(i), cp.computePipelineKey.View(), StringView(expectedCpHex, 64u), cp.computePipelineKey.View()));
        }
    }
    return Result<void>::Success();
}
#endif

[[nodiscard]] NOVA_SHADER_NOINLINE Result<void> ValidateCoverageV2(
        AllocatorContext allocator,
        const TargetBackendProfile& profile,
        uint32_t declaredTotalVariants,
        const Array<StageRecordV2>& stages,
        const Array<ProgramRecordV2>& programs,
        const Array<PipelineRecordV2>& pipelines,
        Array<PipelineUseV2>& uses,
        const Array<ComputePipelineRecord>& computePipelines,
        Array<ComputeUseRecord>& computeUses,
        const Array<String>& tierBootstrap,
        const Array<String>& tierScene,
        const Array<String>& tierOptional,
        const Array<String>& builtinPipelines,
        const Array<String>& requiredVariants,
        ShaderPackageDiagnostic* outDiag) noexcept {
    if ((profile.isEssl || !kEnableComputeParser) && (!computePipelines.IsEmpty() || !computeUses.IsEmpty())) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Target, ErrorCode::UnsupportedPlatform, "ESSL targets require empty computeUses", "computeUses"));
    }
    Array<uint8_t> stageUsed(allocator);
    Array<uint8_t> programUsed(allocator);
    Array<uint8_t> pipelineUsed(allocator);
    Array<uint8_t> pipelineBestTier(allocator);
#if NOVA_SHADER_HAS_COMPUTE_PARSER
    Array<uint8_t> computePipeUsed(allocator);
    Array<uint8_t> computePipeBestTier(allocator);
    if (!computePipeUsed.Reserve(computePipelines.Size()) || !computePipeBestTier.Reserve(computePipelines.Size())) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "coverage alloc failed"));
    }
    for (size_t i = 0; i < computePipelines.Size(); ++i) {
        (void)computePipeUsed.TryPushBack(0u);
        (void)computePipeBestTier.TryPushBack(255u);
    }
#endif
    if (!stageUsed.Reserve(stages.Size()) || !programUsed.Reserve(programs.Size()) ||
        !pipelineUsed.Reserve(pipelines.Size()) || !pipelineBestTier.Reserve(pipelines.Size())) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::OutOfMemory, "coverage alloc failed"));
    }
    for (size_t i = 0; i < stages.Size(); ++i) (void)stageUsed.TryPushBack(0u);
    for (size_t i = 0; i < programs.Size(); ++i) (void)programUsed.TryPushBack(0u);
    for (size_t i = 0; i < pipelines.Size(); ++i) {
        (void)pipelineUsed.TryPushBack(0u);
        (void)pipelineBestTier.TryPushBack(255u);
    }

    Array<String> expectedBuiltin(allocator);
    bool hasAnyBuiltin = false;
    for (size_t i = 0; i < uses.Size(); ++i) {
        PipelineUseV2& u = uses.Data()[i];
        const size_t pIdx = detail::LowerBound(pipelines, [&](const PipelineRecordV2& p) noexcept {
            return detail::CompareKey(p.pipelineKey.View(), u.pipelineKey.View()) < 0;
        });
        if (pIdx >= pipelines.Size() || pipelines[pIdx].pipelineKey.View() != u.pipelineKey.View()) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::NotFound, "use references unknown pipelineKey", "uses", static_cast<uint32_t>(i), u.pipelineKey.View()));
        }
        u.pipelineIndex = static_cast<uint32_t>(pIdx);
        pipelineUsed.Data()[pIdx] = 1u;
        const uint8_t tierRank = static_cast<uint8_t>(u.tier);
        if (tierRank < pipelineBestTier.Data()[pIdx]) {
            pipelineBestTier.Data()[pIdx] = tierRank;
        }
        const PipelineRecordV2& pipe = pipelines[pIdx];
        const ProgramRecordV2& prog = programs[pipe.programIndex];
        // The slot tier is part of the compiled fragment variant. Never relabel
        // a higher tier to bypass device limits, or count sampler aliases twice.
        const StageRecordV2& fs = stages[prog.fsIndex];
        bool hasSlotDefine = false;
        bool matchesSlotCount = true;
        for (size_t di = 0; di < fs.request.defines.Size(); ++di) {
            const DefinePair& def = fs.request.defines[di];
            if (def.name.View() == StringView("NOVA_TEXTURE_SLOTS")) {
                hasSlotDefine = true;
                const char expected = static_cast<char>('0' + u.slotCountK);
                matchesSlotCount = def.value.View() == StringView(&expected, 1u);
                break;
            }
        }
        size_t textureCount = 0;
        for (size_t ri = 0; ri < fs.reflection.resources.Size(); ++ri) {
            if (fs.reflection.resources[ri].kind == ReflectionResourceKind::Texture) {
                ++textureCount;
            }
        }
        if (hasSlotDefine != (u.slotCountK != 0u) || !matchesSlotCount || textureCount < u.slotCountK) {
            return Result<void>::Failure(MakePackageError(
                    outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::InvalidArgument,
                    "slot tier does not match fragment variant and reflected textures", "uses",
                    static_cast<uint32_t>(i), u.pipelineKey.View()));
        }
        programUsed.Data()[pipe.programIndex] = 1u;
        stageUsed.Data()[prog.vsIndex] = 1u;
        stageUsed.Data()[prog.fsIndex] = 1u;

        if (u.source == PipelineUseSource::Builtin) {
            hasAnyBuiltin = true;
            if (!PushUniqueSortedString(allocator, expectedBuiltin, u.pipelineKey.View())) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::OutOfMemory, "builtin index alloc failed"));
            }
        }
    }

    for (size_t i = 0; i < uses.Size(); ++i) {
        const PipelineUseV2& a = uses[i];
        const PipelineRecordV2& pa = pipelines[a.pipelineIndex];
        const ShaderSurfaceKind orientA = stages[programs[pa.programIndex].vsIndex].outputOrientation;
        for (size_t j = i + 1u; j < uses.Size(); ++j) {
            const PipelineUseV2& b = uses[j];
            if (a.source != b.source || a.materialId.View() != b.materialId.View() ||
                a.passId.View() != b.passId.View() || a.slotCountK != b.slotCountK) {
                continue;
            }
            const PipelineRecordV2& pb = pipelines[b.pipelineIndex];
            const ShaderSurfaceKind orientB = stages[programs[pb.programIndex].vsIndex].outputOrientation;
            if (orientA == orientB && AttachmentsEqual(pa, pb) && a.pipelineIndex != b.pipelineIndex) {
                return Result<void>::Failure(MakePackageError(
                        outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::DuplicateKey,
                        "conflicting pipelines for identical (material,pass,orientation,attachments,k)",
                        "uses", static_cast<uint32_t>(j), b.pipelineKey.View()));
            }
        }
    }

#if NOVA_SHADER_HAS_COMPUTE_PARSER
    // Validate compute uses, compute->graphics output storage layout pairing, and reachability.
    for (size_t i = 0; i < computeUses.Size(); ++i) {
        ComputeUseRecord& cu = computeUses.Data()[i];
        const size_t cpIdx = detail::LowerBound(computePipelines, [&](const ComputePipelineRecord& p) noexcept {
            return detail::CompareKey(p.computePipelineKey.View(), cu.computePipelineKey.View()) < 0;
        });
        if (cpIdx >= computePipelines.Size() || computePipelines[cpIdx].computePipelineKey.View() != cu.computePipelineKey.View()) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::NotFound, "computeUse references unknown computePipelineKey", "computeUses", static_cast<uint32_t>(i), cu.computePipelineKey.View()));
        }
        cu.computePipelineIndex = static_cast<uint32_t>(cpIdx);
        computePipeUsed.Data()[cpIdx] = 1u;
        const uint8_t tierRank = static_cast<uint8_t>(cu.tier);
        if (tierRank < computePipeBestTier.Data()[cpIdx]) {
            computePipeBestTier.Data()[cpIdx] = tierRank;
        }
        const ComputePipelineRecord& cp = computePipelines[cpIdx];
        stageUsed.Data()[cp.csIndex] = 1u;
        if (cu.drawMode == ComputeDrawMode::IndirectIndexed &&
            !HasComputeCapability(cp.requiredCapabilities, ComputeCapabilityBits::IndirectIndexed)) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::InvalidArgument, "IndirectIndexed computeUse requires IndirectIndexed capability on computePipeline", "computeUses", static_cast<uint32_t>(i), cu.computePipelineKey.View()));
        }
        cu.pairedGraphicsPipelineIndex = UINT32_MAX;
        if (!cu.pairedGraphicsPipelineKey.View().IsEmpty()) {
            const size_t gpIdx = detail::LowerBound(pipelines, [&](const PipelineRecordV2& p) noexcept {
                return detail::CompareKey(p.pipelineKey.View(), cu.pairedGraphicsPipelineKey.View()) < 0;
            });
            if (gpIdx >= pipelines.Size() || pipelines[gpIdx].pipelineKey.View() != cu.pairedGraphicsPipelineKey.View()) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::NotFound, "computeUse pairedGraphicsPipelineKey not found", "computeUses", static_cast<uint32_t>(i), cu.pairedGraphicsPipelineKey.View()));
            }
            cu.pairedGraphicsPipelineIndex = static_cast<uint32_t>(gpIdx);
            // Cross-check EVERY paired graphics VS storage_buffer_ro binding against compute
            // storage_buffer_rw writers (exact byteSize and members; aligned 1:1 with P08 container.py).
            const ProgramRecordV2& gpProg = programs[pipelines[gpIdx].programIndex];
            const StageRecordV2& gpVs = stages[gpProg.vsIndex];
            for (size_t vi = 0; vi < gpVs.reflection.resources.Size(); ++vi) {
                const StageReflectionResource& vr = gpVs.reflection.resources[vi];
                if (vr.kind != ReflectionResourceKind::StorageBufferRead) {
                    continue;
                }
                const ProgramResourceEntry* sameSlotWriter = nullptr;
                bool matchedAnyWriter = false;
                for (size_t ci = 0; ci < cp.layout.Size(); ++ci) {
                    const ProgramResourceEntry& cr = cp.layout[ci];
                    if (cr.kind != ReflectionResourceKind::StorageBufferReadWrite) {
                        continue;
                    }
                    if (cr.group == vr.group && cr.binding == vr.binding) {
                        sameSlotWriter = &cr;
                        break;
                    }
                    if (cr.byteSize == vr.byteSize && MembersEqual(vr.members, cr.members)) {
                        matchedAnyWriter = true;
                    }
                }
                if (sameSlotWriter != nullptr) {
                    if (sameSlotWriter->byteSize != vr.byteSize ||
                        !MembersEqual(vr.members, sameSlotWriter->members)) {
                        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::IncompatibleContent, "compute writer storage layout mismatches paired graphics VS reader layout", "computeUses", static_cast<uint32_t>(i), cu.computePipelineKey.View()));
                    }
                } else if (!matchedAnyWriter) {
                    return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Program, ErrorCode::IncompatibleContent, "paired graphics VS storage_buffer_ro has no matching compute storage_buffer_rw layout", "computeUses", static_cast<uint32_t>(i), cu.computePipelineKey.View()));
                }
            }
        }
        for (size_t j = 0; j < i; ++j) {
            const ComputeUseRecord& prev = computeUses[j];
            if (prev.source == cu.source && prev.materialId.View() == cu.materialId.View() &&
                prev.passId.View() == cu.passId.View() && prev.drawMode == cu.drawMode &&
                prev.pairedGraphicsPipelineKey.View() == cu.pairedGraphicsPipelineKey.View() &&
                prev.computePipelineIndex != cu.computePipelineIndex) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::DuplicateKey, "conflicting computePipelines for identical (material,pass,drawMode,pairedGraphics)", "computeUses", static_cast<uint32_t>(i), cu.computePipelineKey.View()));
            }
        }
    }
#endif

    if (!hasAnyBuiltin) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::InvalidArgument, "formal shader package requires at least one builtin use", "uses"));
    }

#if NOVA_SHADER_HAS_COMPUTE_PARSER
    for (size_t i = 0; i < computePipelines.Size(); ++i) {
        if (!computePipeUsed[i]) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::IncompatibleContent, "unreachable computePipeline in manifest", "computePipelines", static_cast<uint32_t>(i), computePipelines[i].computePipelineKey.View()));
        }
    }
#endif
    for (size_t i = 0; i < pipelines.Size(); ++i) {
        if (!pipelineUsed[i]) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::IncompatibleContent, "unreachable pipeline in manifest", "pipelines", static_cast<uint32_t>(i), pipelines[i].pipelineKey.View()));
        }
    }
    for (size_t i = 0; i < programs.Size(); ++i) {
        if (!programUsed[i]) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::IncompatibleContent, "unreachable program in manifest", "programs", static_cast<uint32_t>(i), programs[i].programKey.View()));
        }
    }
    for (size_t i = 0; i < stages.Size(); ++i) {
        if (!stageUsed[i]) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::IncompatibleContent, "unreachable stage in manifest", "stages", static_cast<uint32_t>(i), stages[i].variantKey.View()));
        }
    }

    Array<String> expBoot(allocator);
    Array<String> expScene(allocator);
    Array<String> expOpt(allocator);
    Array<String> expReqVars(allocator);
    for (size_t i = 0; i < pipelines.Size(); ++i) {
        const StringView pKey = pipelines[i].pipelineKey.View();
        const uint8_t rank = pipelineBestTier[i];
        bool ok = true;
        if (rank == static_cast<uint8_t>(WarmupTier::Bootstrap)) {
            ok = PushUniqueSortedString(allocator, expBoot, pKey);
        } else if (rank == static_cast<uint8_t>(WarmupTier::Scene)) {
            ok = PushUniqueSortedString(allocator, expScene, pKey);
        } else {
            ok = PushUniqueSortedString(allocator, expOpt, pKey);
        }
        if (!ok) {
            return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::OutOfMemory, "tier index alloc failed"));
        }
        if (rank <= static_cast<uint8_t>(WarmupTier::Scene)) {
            const ProgramRecordV2& prog = programs[pipelines[i].programIndex];
            if (!PushUniqueSortedString(allocator, expReqVars, prog.vsKey.View()) ||
                !PushUniqueSortedString(allocator, expReqVars, prog.fsKey.View())) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::OutOfMemory, "requiredVariants alloc failed"));
            }
        }
    }
#if NOVA_SHADER_HAS_COMPUTE_PARSER
    for (size_t i = 0; i < computePipelines.Size(); ++i) {
        if (computePipeBestTier[i] <= static_cast<uint8_t>(WarmupTier::Scene)) {
            if (!PushUniqueSortedString(allocator, expReqVars, computePipelines[i].csKey.View())) {
                return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::OutOfMemory, "compute requiredVariants alloc failed"));
            }
        }
    }
#endif

    if (declaredTotalVariants != stages.Size()) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::IncompatibleContent, "totalVariants disagrees with stages length", "totalVariants"));
    }
    if (!StringArraysEqual(tierBootstrap, expBoot) ||
        !StringArraysEqual(tierScene, expScene) ||
        !StringArraysEqual(tierOptional, expOpt)) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::IncompatibleContent, "derived tiers index disagrees with uses", "tiers"));
    }
    if (!StringArraysEqual(builtinPipelines, expectedBuiltin)) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::IncompatibleContent, "derived builtinPipelines disagrees with uses", "builtinPipelines"));
    }
    if (!StringArraysEqual(requiredVariants, expReqVars)) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::IncompatibleContent, "derived requiredVariants disagrees with bootstrap/scene tiers", "requiredVariants"));
    }
    return Result<void>::Success();
}

} // namespace

Result<void> ShaderPackageManifest::LoadFromCanonicalJson(AllocatorContext allocator,
                                                          StringView jsonBytes,
                                                          ShaderPackageDiagnostic* outDiag) noexcept {
    if (outDiag != nullptr) {
        outDiag->Reset();
    }
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakePackageError(
                outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "invalid allocator"));
    }
    if (jsonBytes.IsEmpty()) {
        return Result<void>::Failure(MakePackageError(
                outDiag, allocator, ShaderPackageErrorCode::Artifact, ErrorCode::InvalidEncoding,
                "empty shader package manifest"));
    }
    if (jsonBytes.Size() > kMaxShaderPackageBytes) {
        return Result<void>::Failure(MakePackageError(
                outDiag, allocator, ShaderPackageErrorCode::Artifact, ErrorCode::OutOfCapacity,
                "shader package manifest exceeds 4 MiB limit"));
    }
    // Reject UTF-8 BOM explicitly.
    if (jsonBytes.Size() >= 3u &&
        static_cast<unsigned char>(jsonBytes.Data()[0]) == 0xEFu &&
        static_cast<unsigned char>(jsonBytes.Data()[1]) == 0xBBu &&
        static_cast<unsigned char>(jsonBytes.Data()[2]) == 0xBFu) {
        return Result<void>::Failure(MakePackageError(
                outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding,
                "UTF-8 BOM forbidden in canonical manifest"));
    }

    ShaderPackageManifest staged;
    staged.m_stages = Array<StageRecordV2>(allocator);
    staged.m_programs = Array<ProgramRecordV2>(allocator);
    staged.m_pipelines = Array<PipelineRecordV2>(allocator);
    staged.m_uses = Array<PipelineUseV2>(allocator);
    staged.m_computePipelines = Array<ComputePipelineRecord>(allocator);
    staged.m_computeUses = Array<ComputeUseRecord>(allocator);
    staged.m_tierBootstrap = Array<String>(allocator);
    staged.m_tierScene = Array<String>(allocator);
    staged.m_tierOptional = Array<String>(allocator);
    staged.m_builtinPipelines = Array<String>(allocator);
    staged.m_requiredVariants = Array<String>(allocator);

    bool hasBackendType = false, hasBuildId = false, hasBuiltinPipelines = false, hasDiskCacheHeader = false;
    bool hasComputePipelines = false, hasComputeUses = false;
    bool hasPipelines = false, hasPrograms = false, hasRequiredVariants = false, hasSchemaVersion = false;
    bool hasStages = false, hasTarget = false, hasTiers = false, hasTotalVariants = false, hasUses = false;
    uint32_t declaredTotalVariants = 0;

    CanonicalJsonReader reader(jsonBytes, allocator, outDiag);
    Result<void> rootRes = reader.ReadObject(0u, "root", [&](StringView key, uint32_t d) noexcept -> Result<void> {
        if (key == StringView("backendType")) {
            hasBackendType = true;
            return reader.ReadString(staged.m_backendName, false, "backendType");
        }
        if (key == StringView("buildId")) {
            hasBuildId = true;
            return reader.ReadString(staged.m_buildId, false, "buildId");
        }
        if (key == StringView("builtinPipelines")) {
            hasBuiltinPipelines = true;
            return ParseSortedKeyArray(reader, allocator, d, staged.m_builtinPipelines, "builtinPipelines", outDiag);
        }
        if (key == StringView("computePipelines")) {
            hasComputePipelines = true;
#if NOVA_SHADER_HAS_COMPUTE_PARSER
            return ParseRootComputePipelines(reader, allocator, d, staged.m_computePipelines, outDiag);
#else
            return ExpectEmptyComputeArray(reader, allocator, d, "computePipelines", outDiag);
#endif
        }
        if (key == StringView("computeUses")) {
            hasComputeUses = true;
#if NOVA_SHADER_HAS_COMPUTE_PARSER
            return ParseRootComputeUses(reader, allocator, d, staged.m_computeUses, outDiag);
#else
            return ExpectEmptyComputeArray(reader, allocator, d, "computeUses", outDiag);
#endif
        }
        if (key == StringView("diskCacheHeader")) {
            hasDiskCacheHeader = true;
            return ParseRootDiskCacheHeader(reader, allocator, d, staged.m_header, outDiag);
        }
        if (key == StringView("pipelines")) {
            hasPipelines = true;
            return ParseRootPipelines(reader, allocator, d, staged.m_pipelines, outDiag);
        }
        if (key == StringView("programs")) {
            hasPrograms = true;
            return ParseRootPrograms(reader, allocator, d, staged.m_programs, outDiag);
        }
        if (key == StringView("requiredVariants")) {
            hasRequiredVariants = true;
            return ParseSortedKeyArray(reader, allocator, d, staged.m_requiredVariants, "requiredVariants", outDiag);
        }
        if (key == StringView("schemaVersion")) {
            hasSchemaVersion = true;
            Result<uint32_t> sv = reader.ReadU32("schemaVersion");
            if (sv.IsErr()) return sv.GetError();
            staged.m_schemaVersion = sv.Value();
            if (staged.m_schemaVersion != kShaderPackageSchemaVersion &&
                staged.m_schemaVersion != kShaderPackageUnifiedSchemaVersion) {
                return Result<void>::Failure(MakePackageError(
                        outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::VersionMismatch,
                        "unsupported shader package schemaVersion (expected 2 or 3)", "schemaVersion", staged.m_schemaVersion));
            }
            return Result<void>::Success();
        }
        if (key == StringView("stages")) {
            hasStages = true;
            return ParseRootStages(reader, allocator, d, staged.m_stages, outDiag);
        }
        if (key == StringView("target")) {
            hasTarget = true;
            return reader.ReadString(staged.m_target, false, "target");
        }
        if (key == StringView("tiers")) {
            hasTiers = true;
            return ParseRootTiers(reader, allocator, d, staged.m_tierBootstrap, staged.m_tierScene, staged.m_tierOptional, outDiag);
        }
        if (key == StringView("totalVariants")) {
            hasTotalVariants = true;
            Result<uint32_t> tv = reader.ReadU32("totalVariants");
            if (tv.IsErr()) return tv.GetError();
            declaredTotalVariants = tv.Value();
            return Result<void>::Success();
        }
        if (key == StringView("uses")) {
            hasUses = true;
            return ParseRootUses(reader, allocator, d, staged.m_uses, outDiag);
        }
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "unknown root field", "root", 0, key));
    });
    if (rootRes.IsErr()) return rootRes;
    if (!reader.AtEnd()) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidEncoding, "trailing bytes or whitespace after canonical JSON root", "root"));
    }
    if (!hasBackendType || !hasBuildId || !hasBuiltinPipelines || !hasDiskCacheHeader || !hasPipelines ||
        !hasPrograms || !hasRequiredVariants || !hasSchemaVersion || !hasStages || !hasTarget ||
        !hasTiers || !hasTotalVariants || !hasUses) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "manifest missing required root fields", "root"));
    }
    if (staged.m_schemaVersion == kShaderPackageSchemaVersion && (hasComputePipelines || hasComputeUses)) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "schemaVersion=2 forbids computePipelines/computeUses", "root"));
    }
    if (staged.m_schemaVersion == kShaderPackageUnifiedSchemaVersion && (!hasComputePipelines || !hasComputeUses)) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidArgument, "schemaVersion=3 requires explicit computePipelines and computeUses fields", "root"));
    }

    // -----------------------------------------------------------------------
    // §5 Step 3: Target & header validation (shader_target)
    // -----------------------------------------------------------------------
    if (!IsValidBuildId(staged.m_buildId.View())) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Target, ErrorCode::InvalidArgument, "invalid C23-01 buildId", "buildId", 0, staged.m_buildId.View()));
    }
    if (!ResolveTargetBackendProfile(staged.m_target.View(), staged.m_backendName.View(), staged.m_profile)) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Target, ErrorCode::UnsupportedPlatform, "unsupported (target, backendType) tuple", "target", 0, {}, {}, staged.m_backendName.View(), staged.m_target.View(), staged.m_backendName.View(), staged.m_buildId.View()));
    }
    if (staged.m_header.backendType.View() != staged.m_backendName.View() ||
        staged.m_header.buildId.View() != staged.m_buildId.View() ||
        staged.m_header.engineCacheVersion != kShaderPackageEngineCacheVersion) {
        return Result<void>::Failure(MakePackageError(outDiag, allocator, ShaderPackageErrorCode::Target, ErrorCode::IncompatibleContent, "diskCacheHeader disagrees with root backendType/buildId/engineCacheVersion", "diskCacheHeader", 0, {}, {}, {}, staged.m_target.View(), staged.m_backendName.View(), staged.m_buildId.View()));
    }

    // §5 Steps 4-7 delegated to noinline helpers to keep WASM stack frames small (< 4096 B).
    if (Result<void> vr = ValidateStagesV2(allocator, staged.m_schemaVersion, staged.m_profile, staged.m_target.View(), staged.m_backendName.View(), staged.m_buildId.View(), staged.m_stages, outDiag); vr.IsErr()) {
        return vr;
    }
    if (Result<void> vr = ValidateProgramsV2(allocator, staged.m_schemaVersion, staged.m_profile, staged.m_target.View(), staged.m_backendName.View(), staged.m_stages, staged.m_programs, outDiag); vr.IsErr()) {
        return vr;
    }
    if (Result<void> vr = ValidatePipelinesV2(allocator, staged.m_schemaVersion, staged.m_programs, staged.m_pipelines, outDiag); vr.IsErr()) {
        return vr;
    }
#if NOVA_SHADER_HAS_COMPUTE_PARSER
    if (staged.m_schemaVersion == kShaderPackageUnifiedSchemaVersion) {
        if (Result<void> vr = ValidateComputePipelinesV3(allocator, staged.m_schemaVersion, staged.m_profile, staged.m_target.View(), staged.m_backendName.View(), staged.m_stages, staged.m_computePipelines, outDiag); vr.IsErr()) {
            return vr;
        }
    }
#endif
    if (Result<void> vr = ValidateCoverageV2(allocator, staged.m_profile, declaredTotalVariants, staged.m_stages, staged.m_programs, staged.m_pipelines, staged.m_uses, staged.m_computePipelines, staged.m_computeUses, staged.m_tierBootstrap, staged.m_tierScene, staged.m_tierOptional, staged.m_builtinPipelines, staged.m_requiredVariants, outDiag); vr.IsErr()) {
        return vr;
    }

    staged.m_manifestSha256 = ComputeSha256(jsonBytes.Data(), jsonBytes.Size());
    staged.m_loaded = true;
    *this = std::move(staged);
    return Result<void>::Success();
}

Result<size_t> ShaderPackageManifest::ValidateBundleForPath(const ShaderArtifactBundle& bundle,
                                                            StringView bundlePath,
                                                            ShaderPackageDiagnostic* outDiag) const noexcept {
    if (outDiag != nullptr) {
        outDiag->Reset();
    }
    if (!m_loaded) {
        return Result<size_t>::Failure(MakePackageError(
                outDiag, AllocatorContext{}, ShaderPackageErrorCode::Schema, ErrorCode::InvalidState, "manifest not loaded"));
    }
    if (!bundle.IsLoaded()) {
        return Result<size_t>::Failure(MakePackageError(
                outDiag, AllocatorContext{}, ShaderPackageErrorCode::Artifact, ErrorCode::InvalidState, "bundle not loaded"));
    }
    if (m_profile.nvshVersion != bundle.Version()) {
        return Result<size_t>::Failure(MakePackageError(
                outDiag, AllocatorContext{}, ShaderPackageErrorCode::Target, ErrorCode::VersionMismatch,
                "NVSH version does not match target profile"));
    }
    // Formal v2 bundles MUST declare exact NVSH backend (never Auto).
    if (bundle.BundleBackend() == rhi::BackendType::Auto || bundle.BundleBackend() != m_profile.nvshBackend) {
        return Result<size_t>::Failure(MakePackageError(
                outDiag, AllocatorContext{}, ShaderPackageErrorCode::Target, ErrorCode::IncompatibleContent,
                "NVSH bundle backend must match exact profile backend (Auto forbidden)"));
    }

    size_t verified = 0;
    for (size_t i = 0; i < m_stages.Size(); ++i) {
        const StageRecordV2& st = m_stages[i];
        if (st.bundlePath.View() != bundlePath) {
            continue;
        }
        const ShaderVariantArtifact* art = bundle.FindVariant(st.variantKey.View(), m_profile.nvshBackend, st.stage);
        if (art == nullptr) {
            return Result<size_t>::Failure(MakePackageError(
                    outDiag, AllocatorContext{}, ShaderPackageErrorCode::Stage, ErrorCode::NotFound,
                    "manifest stage missing in NVSH bundle", "stages", static_cast<uint32_t>(i)));
        }
        const bool expectFixup = m_profile.isEssl && st.stage == rhi::ShaderStage::Vertex;
        const bool expectFlipY = expectFixup && st.outputOrientation == ShaderSurfaceKind::OffscreenFbo;
        // Only v1 carries the source identifier and the three reflection counts.
        const bool invalidV1 = !m_profile.isMetal &&
                (art->shaderId != st.request.shaderId.View() ||
                 art->vertexAttributeCount != st.reflection.inputs.Size() ||
                 art->uniformBlockCount != st.reflection.blocks.Size() ||
                 art->samplerSlotCount != st.reflection.pairs.Size());
        if (invalidV1 || !art->compiled || art->targetBackend != m_profile.nvshBackend ||
            art->payloadFormat != m_profile.payloadFormat || art->entryPoint != st.entryPoint.View() ||
            art->surfaceKind != st.outputOrientation ||
            art->fixupClipspace != expectFixup || art->flipVertY != expectFlipY ||
            art->payloadSha256 != st.payloadSha256 || art->layoutSha256 != st.layoutSha256 ||
            art->reflectionSha256 != st.reflectionSha256 ||
            art->metalBindings.Size() != st.reflection.metalBindings.Size()) {
            return Result<size_t>::Failure(MakePackageError(
                    outDiag, AllocatorContext{}, ShaderPackageErrorCode::Stage, ErrorCode::IncompatibleContent,
                    "NVSH stage entry disagrees with v2 manifest metadata or digests", "stages", static_cast<uint32_t>(i)));
        }
        if (kWebShipping || m_profile.isEssl) {
            if (art->uniformBlocks.Size() != st.reflection.blocks.Size() ||
                art->combinedSamplers.Size() != st.reflection.pairs.Size()) {
                return Result<size_t>::Failure(MakePackageError(
                        outDiag, AllocatorContext{}, ShaderPackageErrorCode::Stage, ErrorCode::IncompatibleContent,
                        "ESSL NVSH remap table count mismatch", "stages", static_cast<uint32_t>(i)));
            }
            for (size_t bi = 0; bi < st.reflection.blocks.Size(); ++bi) {
                const UniformBlockRemap& nb = art->uniformBlocks[bi];
                const StageReflectionBlock& rb = st.reflection.blocks[bi];
                if (nb.group != rb.group || nb.binding != rb.binding || nb.uniformBlockIndex != bi ||
                    nb.blockName != rb.name.View()) {
                    return Result<size_t>::Failure(MakePackageError(
                            outDiag, AllocatorContext{}, ShaderPackageErrorCode::Stage, ErrorCode::IncompatibleContent,
                            "ESSL NVSH uniform block remap disagrees with stage reflection", "stages", static_cast<uint32_t>(i)));
                }
            }
            for (size_t pi = 0; pi < st.reflection.pairs.Size(); ++pi) {
                const CombinedSamplerRemap& np = art->combinedSamplers[pi];
                const StageReflectionPair& rp = st.reflection.pairs[pi];
                if (np.imageGroup != rp.imageGroup || np.imageBinding != rp.imageBinding ||
                    np.samplerGroup != rp.samplerGroup || np.samplerBinding != rp.samplerBinding ||
                    np.textureUnit != pi || np.uniformName != rp.name.View()) {
                    return Result<size_t>::Failure(MakePackageError(
                            outDiag, AllocatorContext{}, ShaderPackageErrorCode::Stage, ErrorCode::IncompatibleContent,
                            "ESSL NVSH combined sampler remap disagrees with stage reflection", "stages", static_cast<uint32_t>(i)));
                }
            }
        } else {
            if (!art->uniformBlocks.IsEmpty() || !art->combinedSamplers.IsEmpty()) {
                return Result<size_t>::Failure(MakePackageError(
                        outDiag, AllocatorContext{}, ShaderPackageErrorCode::Stage, ErrorCode::IncompatibleContent,
                        "non-ESSL NVSH must not carry ESSL remap tables", "stages", static_cast<uint32_t>(i)));
            }
            for (size_t mi = 0; mi < art->metalBindings.Size(); ++mi) {
                const MetalBindingRemap& binding = art->metalBindings[mi];
                const StageMetalBinding& expected = st.reflection.metalBindings[mi];
                // RFC-0014 §6.1 numbers the three resource kinds from one (buffer/storage_buffer=1, texture/storage_texture=2, sampler=3).
                if (binding.group != expected.group || binding.binding != expected.binding ||
                    binding.element != expected.element || binding.index != expected.index ||
                    binding.kind != MetalWireKindForResource(expected.kind)) {
                    return Result<size_t>::Failure(MakePackageError(
                            outDiag, AllocatorContext{}, ShaderPackageErrorCode::Stage, ErrorCode::IncompatibleContent,
                            "Metal NVSH mapping disagrees with reflection", "stages.reflection.metalBindings",
                            static_cast<uint32_t>(i)));
                }
            }
        }
        ++verified;
    }
    if (verified == 0u || verified != bundle.VariantCount()) {
        return Result<size_t>::Failure(MakePackageError(
                outDiag, AllocatorContext{}, ShaderPackageErrorCode::Stage, ErrorCode::IncompatibleContent,
                "NVSH contains undeclared variants or has no matching stages", "stages"));
    }
    return Result<size_t>::Success(verified);
}

Result<size_t> ShaderPackageManifest::SelectLegalCandidatesForUse(
        AllocatorContext allocator,
        PipelineUseSource source,
        StringView materialId,
        StringView passId,
        StringView sceneId,
        ShaderSurfaceKind orientation,
        const rhi::Limits& deviceLimits,
        Array<uint32_t>& outCandidateUseIndices,
        ShaderPackageDiagnostic* outDiag,
        const AttachmentSelectionFilter* attachmentFilter) const noexcept {
    if (outDiag != nullptr) {
        outDiag->Reset();
    }
    if (!m_loaded || !allocator.IsValid()) {
        return Result<size_t>::Failure(MakePackageError(
                outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidState, "manifest not loaded or invalid allocator"));
    }

    Array<uint32_t> candidates(allocator);
    bool matchedAnyUse = false;
    for (size_t i = 0; i < m_uses.Size(); ++i) {
        const PipelineUseV2& u = m_uses[i];
        if (u.source != source || u.materialId.View() != materialId || u.passId.View() != passId) {
            continue;
        }
        if (u.tier == WarmupTier::Scene) {
            if (sceneId.IsEmpty() || u.sceneId.View() != sceneId) {
                continue;
            }
        }
        const PipelineRecordV2& pipe = m_pipelines[u.pipelineIndex];
        const ProgramRecordV2& prog = m_programs[pipe.programIndex];
        const StageRecordV2& vs = m_stages[prog.vsIndex];
        const StageRecordV2& fs = m_stages[prog.fsIndex];
        if (vs.outputOrientation != orientation) {
            continue;
        }
        if (attachmentFilter != nullptr) {
            if (pipe.sampleCount != attachmentFilter->sampleCount ||
                pipe.depthStencil.format != attachmentFilter->depthFormat ||
                pipe.colorTargets.Size() != attachmentFilter->colorFormats.Size()) {
                continue;
            }
            bool colorMatch = true;
            for (size_t ci = 0; ci < pipe.colorTargets.Size(); ++ci) {
                if (pipe.colorTargets[ci].format != attachmentFilter->colorFormats[ci]) {
                    colorMatch = false;
                    break;
                }
            }
            if (!colorMatch) {
                continue;
            }
        }
        matchedAnyUse = true;

        // Deduplicate by pipelineIndex when the same physical pipeline appears across tiers/uses.
        bool dupPipeline = false;
        for (size_t ci = 0; ci < candidates.Size(); ++ci) {
            if (m_uses[candidates[ci]].pipelineIndex == u.pipelineIndex) {
                dupPipeline = true;
                break;
            }
        }
        if (dupPipeline) {
            continue;
        }

        // Check per-stage and combined device limits (deducting material extra units automatically
        // since prog.mapping and stage reflections include all declared blocks & pairs).
        uint32_t maxGroupPlusOne = 0u;
        uint32_t groupCounts[kMaxDescriptorGroups]{};
        bool uboSizeOk = true;
        bool storageOk = true;
        uint32_t vsTexRes = 0u, fsTexRes = 0u, vsSmpRes = 0u, fsSmpRes = 0u;
        for (size_t ri = 0; ri < prog.materialLayout.Size(); ++ri) {
            const ProgramResourceEntry& r = prog.materialLayout[ri];
            if (r.group + 1u > maxGroupPlusOne) maxGroupPlusOne = r.group + 1u;
            if (r.group < kMaxDescriptorGroups) ++groupCounts[r.group];
            if (r.kind == ReflectionResourceKind::Buffer && r.byteSize > deviceLimits.maxUniformBufferBindingSize) {
                uboSizeOk = false;
            }
            if ((r.kind == ReflectionResourceKind::StorageBufferRead ||
                 r.kind == ReflectionResourceKind::StorageBufferReadWrite) &&
                (deviceLimits.maxStorageBufferBindingSize == 0u || r.byteSize > deviceLimits.maxStorageBufferBindingSize)) {
                storageOk = false;
            }
            if (IsTextureResourceKind(r.kind)) {
                if ((r.stageVisibility & 1u) != 0u) ++vsTexRes;
                if ((r.stageVisibility & 2u) != 0u) ++fsTexRes;
            } else if (r.kind == ReflectionResourceKind::Sampler) {
                if ((r.stageVisibility & 1u) != 0u) ++vsSmpRes;
                if ((r.stageVisibility & 2u) != 0u) ++fsSmpRes;
            }
        }

        bool groupsOk = (maxGroupPlusOne <= deviceLimits.maxBindGroups);
        for (uint32_t g = 0; g < kMaxDescriptorGroups; ++g) {
            if (groupCounts[g] > deviceLimits.maxBindingsPerBindGroup) {
                groupsOk = false;
            }
        }

        bool samplersOk = true;
        if (kWebShipping || m_profile.isEssl) {
            // WebGL2 / GLES3: each combined image+sampler pair consumes 1 texture unit.
            // Combined budget across VS + FS is bounded by 2 * maxSampledTexturesPerShaderStage,
            // matching RHI ValidatePipelineProgramDesc.
            const uint32_t vsUnits = static_cast<uint32_t>(vs.reflection.pairs.Size());
            const uint32_t fsUnits = static_cast<uint32_t>(fs.reflection.pairs.Size());
            const uint32_t totalUnits = static_cast<uint32_t>(prog.mapping.pairs.Size());
            const uint32_t maxCombinedUnits = deviceLimits.maxSampledTexturesPerShaderStage <= (UINT32_MAX / 2u)
                                                      ? deviceLimits.maxSampledTexturesPerShaderStage * 2u
                                                      : UINT32_MAX;
            samplersOk = vsUnits <= deviceLimits.maxSampledTexturesPerShaderStage &&
                         fsUnits <= deviceLimits.maxSampledTexturesPerShaderStage &&
                         totalUnits <= maxCombinedUnits;
        } else {
            // Vulkan / Metal: independent sampled textures and samplers per stage.
            samplersOk = vsTexRes <= deviceLimits.maxSampledTexturesPerShaderStage &&
                         fsTexRes <= deviceLimits.maxSampledTexturesPerShaderStage &&
                         vsSmpRes <= deviceLimits.maxSampledTexturesPerShaderStage &&
                         fsSmpRes <= deviceLimits.maxSampledTexturesPerShaderStage;
        }

        const bool fitsVertex = pipe.vertexBuffers.Size() <= deviceLimits.maxVertexBuffers &&
                                pipe.vertexAttributes.Size() <= deviceLimits.maxVertexAttributes &&
                                pipe.colorTargets.Size() <= deviceLimits.maxColorAttachments;

        if (!uboSizeOk || !storageOk || !groupsOk || !samplersOk || !fitsVertex) {
            continue;
        }
        if (!GrowArray(candidates) || !candidates.TryPushBack(static_cast<uint32_t>(i))) {
            return Result<size_t>::Failure(MakePackageError(
                    outDiag, allocator, ShaderPackageErrorCode::Device, ErrorCode::OutOfMemory, "candidate alloc failed"));
        }
    }

    if (!matchedAnyUse) {
        return Result<size_t>::Failure(MakePackageError(
                outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::NotFound,
                "no declared use matches requested material/pass/orientation", "uses", 0, materialId));
    }
    if (candidates.IsEmpty()) {
        return Result<size_t>::Failure(MakePackageError(
                outDiag, allocator, ShaderPackageErrorCode::Device, ErrorCode::OutOfCapacity,
                "no declared slot-count tier fits within device limits", "uses", 0, materialId));
    }

    // Sort candidates by descending slotCountK (8 -> 4 -> 2 -> 1 -> 0).
    detail::SortIndex(candidates, [&](uint32_t a, uint32_t b) noexcept {
        const uint32_t ka = m_uses[a].slotCountK;
        const uint32_t kb = m_uses[b].slotCountK;
        return ka != kb ? (ka > kb) : (a < b);
    });
    const size_t count = candidates.Size();
    outCandidateUseIndices = std::move(candidates);
    return Result<size_t>::Success(count);
}

Result<size_t> ShaderPackageManifest::SelectLegalComputeCandidatesForUse(
        AllocatorContext allocator,
        PipelineUseSource source,
        StringView materialId,
        StringView passId,
        StringView sceneId,
        ComputeDrawMode drawMode,
        const rhi::Limits& deviceLimits,
        rhi::Feature deviceFeatures,
        bool supportsDrawIndexedIndirect,
        Array<uint32_t>& outCandidateComputeUseIndices,
        ShaderPackageDiagnostic* outDiag) const noexcept {
    if (outDiag != nullptr) {
        outDiag->Reset();
    }
    if (!m_loaded || !allocator.IsValid()) {
        return Result<size_t>::Failure(MakePackageError(
                outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidState,
                "manifest not loaded or invalid allocator"));
    }
    if (m_profile.isEssl || !kEnableComputeParser) {
        return Result<size_t>::Failure(MakePackageError(
                outDiag, allocator, ShaderPackageErrorCode::Target, ErrorCode::UnsupportedPlatform,
                "ESSL targets do not support compute pipelines", "computeUses", 0, materialId));
    }

#if NOVA_SHADER_HAS_COMPUTE_PARSER
    Array<uint32_t> candidates(allocator);
    bool matchedAnyUse = false;
    for (size_t i = 0; i < m_computeUses.Size(); ++i) {
        const ComputeUseRecord& cu = m_computeUses[i];
        if (cu.source != source || cu.materialId.View() != materialId || cu.passId.View() != passId ||
            cu.drawMode != drawMode) {
            continue;
        }
        if (cu.tier == WarmupTier::Scene && (sceneId.IsEmpty() || cu.sceneId.View() != sceneId)) {
            continue;
        }
        matchedAnyUse = true;

        const ComputePipelineRecord& cp = m_computePipelines[cu.computePipelineIndex];
        if (!rhi::HasFeature(deviceFeatures, rhi::Feature::Compute)) {
            continue;
        }
        if (HasComputeCapability(cp.requiredCapabilities, ComputeCapabilityBits::StorageBuffer) &&
            !rhi::HasFeature(deviceFeatures, rhi::Feature::StorageBuffer)) {
            continue;
        }
        if (HasComputeCapability(cp.requiredCapabilities, ComputeCapabilityBits::StorageTexture) &&
            !rhi::HasFeature(deviceFeatures, rhi::Feature::StorageTexture)) {
            continue;
        }
        if (HasComputeCapability(cp.requiredCapabilities, ComputeCapabilityBits::Subgroup) &&
            !rhi::HasFeature(deviceFeatures, rhi::Feature::Subgroup)) {
            continue;
        }
        if ((cu.drawMode == ComputeDrawMode::IndirectIndexed ||
             HasComputeCapability(cp.requiredCapabilities, ComputeCapabilityBits::IndirectIndexed)) &&
            !supportsDrawIndexedIndirect) {
            continue;
        }
        if (cp.workgroupSize[0] > deviceLimits.maxComputeWorkgroupSizeX ||
            cp.workgroupSize[1] > deviceLimits.maxComputeWorkgroupSizeY ||
            cp.workgroupSize[2] > deviceLimits.maxComputeWorkgroupSizeZ) {
            continue;
        }

        uint32_t maxGroupPlusOne = 0u;
        uint32_t groupCounts[kMaxDescriptorGroups]{};
        uint32_t texRes = 0u, smpRes = 0u;
        bool limitsOk = true;
        for (size_t ri = 0; ri < cp.layout.Size(); ++ri) {
            const ProgramResourceEntry& r = cp.layout[ri];
            if (r.group + 1u > maxGroupPlusOne) maxGroupPlusOne = r.group + 1u;
            if (r.group < kMaxDescriptorGroups) ++groupCounts[r.group];
            if (r.kind == ReflectionResourceKind::Buffer && r.byteSize > deviceLimits.maxUniformBufferBindingSize) {
                limitsOk = false;
            }
            if ((r.kind == ReflectionResourceKind::StorageBufferRead ||
                 r.kind == ReflectionResourceKind::StorageBufferReadWrite) &&
                (deviceLimits.maxStorageBufferBindingSize == 0u || r.byteSize > deviceLimits.maxStorageBufferBindingSize)) {
                limitsOk = false;
            }
            if (IsTextureResourceKind(r.kind)) ++texRes;
            if (r.kind == ReflectionResourceKind::Sampler) ++smpRes;
        }
        if (maxGroupPlusOne > deviceLimits.maxBindGroups ||
            texRes > deviceLimits.maxSampledTexturesPerShaderStage ||
            smpRes > deviceLimits.maxSampledTexturesPerShaderStage) {
            limitsOk = false;
        }
        for (uint32_t g = 0; g < kMaxDescriptorGroups; ++g) {
            if (groupCounts[g] > deviceLimits.maxBindingsPerBindGroup) {
                limitsOk = false;
            }
        }
        if (!limitsOk) {
            continue;
        }
        if (!GrowArray(candidates) || !candidates.TryPushBack(static_cast<uint32_t>(i))) {
            return Result<size_t>::Failure(MakePackageError(
                    outDiag, allocator, ShaderPackageErrorCode::Device, ErrorCode::OutOfMemory, "compute candidate alloc failed"));
        }
    }

    if (!matchedAnyUse) {
        return Result<size_t>::Failure(MakePackageError(
                outDiag, allocator, ShaderPackageErrorCode::Coverage, ErrorCode::NotFound,
                "no declared computeUse matches requested material/pass/drawMode", "computeUses", 0, materialId));
    }
    if (candidates.IsEmpty()) {
        return Result<size_t>::Failure(MakePackageError(
                outDiag, allocator, ShaderPackageErrorCode::Device, ErrorCode::UnsupportedPlatform,
                "device lacks required compute capability or limits for computeUse", "computeUses", 0, materialId));
    }
    const size_t count = candidates.Size();
    outCandidateComputeUseIndices = std::move(candidates);
    return Result<size_t>::Success(count);
#else
    (void)source;
    (void)passId;
    (void)sceneId;
    (void)drawMode;
    (void)deviceLimits;
    (void)deviceFeatures;
    (void)supportsDrawIndexedIndirect;
    (void)outCandidateComputeUseIndices;
    return Result<size_t>::Failure(MakePackageError(
            outDiag, allocator, ShaderPackageErrorCode::Target, ErrorCode::UnsupportedPlatform,
            "compute parser disabled on target", "computeUses", 0, materialId));
#endif
}

Result<size_t> ShaderPackageManifest::CollectProjectUses(
        AllocatorContext allocator,
        StringView sceneId,
        Array<uint32_t>& outUseIndices) const noexcept {
    if (!m_loaded || !allocator.IsValid()) {
        return Result<size_t>::Failure(Error{ErrorCode::InvalidState, StringView("shader_schema"),
                                             StringView("manifest not loaded or invalid allocator"), 0});
    }
    Array<uint32_t> found(allocator);
    for (size_t i = 0; i < m_uses.Size(); ++i) {
        const PipelineUseV2& u = m_uses[i];
        if (u.source != PipelineUseSource::Project) {
            continue;
        }
        if (!sceneId.IsEmpty() && u.tier == WarmupTier::Scene && u.sceneId.View() != sceneId) {
            continue;
        }
        if (!GrowArray(found) || !found.TryPushBack(static_cast<uint32_t>(i))) {
            return Result<size_t>::Failure(Error{ErrorCode::OutOfMemory, StringView("shader_coverage"),
                                                 StringView("project use list alloc failed"), 0});
        }
    }
    const size_t count = found.Size();
    outUseIndices = std::move(found);
    return Result<size_t>::Success(count);
}

const PipelineUseV2* ShaderPackageManifest::FindUse(
        PipelineUseSource source,
        StringView materialId,
        StringView passId,
        ShaderSurfaceKind orientation,
        uint32_t slotCountK,
        StringView sceneId) const noexcept {
    if (!m_loaded) {
        return nullptr;
    }
    for (size_t i = 0; i < m_uses.Size(); ++i) {
        const PipelineUseV2& u = m_uses[i];
        if (u.source != source || u.materialId.View() != materialId || u.passId.View() != passId ||
            u.slotCountK != slotCountK) {
            continue;
        }
        if (u.tier == WarmupTier::Scene && !sceneId.IsEmpty() && u.sceneId.View() != sceneId) {
            continue;
        }
        const PipelineRecordV2& pipe = m_pipelines[u.pipelineIndex];
        const ProgramRecordV2& prog = m_programs[pipe.programIndex];
        if (m_stages[prog.vsIndex].outputOrientation == orientation) {
            return m_uses.TryGet(i);
        }
    }
    return nullptr;
}

Result<void> ShaderPackageManifest::BuildRhiPipelineProgramDesc(
        AllocatorContext allocator,
        size_t pipelineIndex,
        PreparedPipelineProgramDesc& outPrepared,
        ShaderPackageDiagnostic* outDiag) const noexcept {
    if (outDiag != nullptr) {
        outDiag->Reset();
    }
    if (!m_loaded || !allocator.IsValid()) {
        return Result<void>::Failure(MakePackageError(
                outDiag, allocator, ShaderPackageErrorCode::Schema, ErrorCode::InvalidState,
                "manifest not loaded or invalid allocator"));
    }
    const PipelineRecordV2* pipe = m_pipelines.TryGet(pipelineIndex);
    if (pipe == nullptr) {
        return Result<void>::Failure(MakePackageError(
                outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::InvalidArgument,
                "pipeline index out of range", "pipelines", static_cast<uint32_t>(pipelineIndex)));
    }
    const ProgramRecordV2& prog = m_programs[pipe->programIndex];
    const StageRecordV2& vs = m_stages[prog.vsIndex];
    const StageRecordV2& fs = m_stages[prog.fsIndex];

    PreparedPipelineProgramDesc prep{};
    prep.inputs = Array<rhi::PipelineShaderInputDesc>(allocator);
    prep.uniformRanges = Array<rhi::PipelineUniformRangeDesc>(allocator);
    prep.uniformBlocks = Array<rhi::PipelineUniformBlockMapping>(allocator);
    prep.combinedSamplers = Array<rhi::PipelineCombinedSamplerMapping>(allocator);
    prep.metalBindings = Array<rhi::PipelineMetalBinding>(allocator);
    prep.vertexAttributes = Array<rhi::VertexAttribute>(allocator);

    auto stageMaskFromBits = [](uint32_t bits) noexcept -> rhi::ShaderStage {
        rhi::ShaderStage st = rhi::ShaderStage::None;
        if ((bits & 1u) != 0u) st = st | rhi::ShaderStage::Vertex;
        if ((bits & 2u) != 0u) st = st | rhi::ShaderStage::Fragment;
        return st;
    };
    auto toRhiScalar = [](ReflectionScalar s) noexcept -> rhi::ShaderScalarType {
        switch (s) {
            case ReflectionScalar::F32: return rhi::ShaderScalarType::Float32;
            case ReflectionScalar::I32: return rhi::ShaderScalarType::Int32;
            case ReflectionScalar::U32: return rhi::ShaderScalarType::Uint32;
        }
        return rhi::ShaderScalarType::Float32;
    };
    auto toRhiBindingType = [](ReflectionResourceKind k) noexcept -> rhi::BindingType {
        switch (k) {
            case ReflectionResourceKind::Buffer: return rhi::BindingType::UniformBuffer;
            case ReflectionResourceKind::Texture: return rhi::BindingType::SampledTexture;
            case ReflectionResourceKind::Sampler: return rhi::BindingType::Sampler;
            case ReflectionResourceKind::StorageBufferRead: return rhi::BindingType::ReadOnlyStorageBuffer;
            case ReflectionResourceKind::StorageBufferReadWrite: return rhi::BindingType::StorageBuffer;
            case ReflectionResourceKind::StorageTextureRead:
            case ReflectionResourceKind::StorageTextureReadWrite:
                return rhi::BindingType::StorageTexture;
        }
        return rhi::BindingType::UniformBuffer;
    };

    if (!prep.inputs.Reserve(prog.inputs.Size()) ||
        !prep.uniformBlocks.Reserve(prog.mapping.blocks.Size()) ||
        !prep.combinedSamplers.Reserve(prog.mapping.pairs.Size()) ||
        !prep.metalBindings.Reserve(prog.mapping.metalBindings.Size()) ||
        !prep.vertexAttributes.Reserve(pipe->vertexAttributes.Size())) {
        return Result<void>::Failure(MakePackageError(
                outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::OutOfMemory,
                "prepared pipeline desc allocation failed"));
    }

    for (size_t i = 0; i < prog.inputs.Size(); ++i) {
        rhi::PipelineShaderInputDesc d{};
        d.location = prog.inputs[i].location;
        d.scalar = toRhiScalar(prog.inputs[i].scalar);
        d.components = static_cast<rhi::u8>(prog.inputs[i].components);
        (void)prep.inputs.TryPushBack(d);
    }

    for (size_t i = 0; i < pipe->vertexAttributes.Size(); ++i) {
        const PackageVertexAttribute& src = pipe->vertexAttributes[i];
        rhi::VertexAttribute dst{};
        dst.location = src.location;
        dst.bufferSlot = src.bufferSlot;
        dst.format = ToRhiVertexFormat(src.format);
        dst.offset = src.offset;
        (void)prep.vertexAttributes.TryPushBack(dst);
    }

    // Materialize uniform member ranges from merged materialLayout.
    for (size_t i = 0; i < prog.materialLayout.Size(); ++i) {
        const ProgramResourceEntry& res = prog.materialLayout[i];
        if (res.kind != ReflectionResourceKind::Buffer) {
            continue;
        }
        const rhi::ShaderStage vis = stageMaskFromBits(res.stageVisibility);
        for (size_t mi = 0; mi < res.members.Size(); ++mi) {
            const UboMemberReflection& m = res.members[mi];
            rhi::PipelineUniformRangeDesc ur{};
            ur.group = res.group;
            ur.binding = res.binding;
            ur.visibility = vis;
            ur.byteOffset = m.offset;
            ur.byteSize = m.size;
            ur.blockByteSize = res.byteSize;
            ur.arrayStride = m.arrayStride;
            ur.matrixStride = m.matrixStride;
            ur.rowMajor = m.rowMajor;
            if (!GrowArray(prep.uniformRanges) || !prep.uniformRanges.TryPushBack(ur)) {
                return Result<void>::Failure(MakePackageError(
                        outDiag, allocator, ShaderPackageErrorCode::Pipeline, ErrorCode::OutOfMemory,
                        "uniform range allocation failed"));
            }
        }
    }

    for (size_t i = 0; i < prog.mapping.blocks.Size(); ++i) {
        const ProgramBlockMapping& b = prog.mapping.blocks[i];
        rhi::PipelineUniformBlockMapping outB{};
        outB.group = b.group;
        outB.binding = b.binding;
        outB.bindingPoint = b.point;
        for (size_t ri = 0; ri < prog.materialLayout.Size(); ++ri) {
            if (prog.materialLayout[ri].group == b.group && prog.materialLayout[ri].binding == b.binding) {
                outB.visibility = stageMaskFromBits(prog.materialLayout[ri].stageVisibility);
                outB.byteSize = prog.materialLayout[ri].byteSize;
                break;
            }
        }
        outB.aliasCount = static_cast<rhi::u32>(b.aliases.Size() > 2u ? 2u : b.aliases.Size());
        for (rhi::u32 ai = 0; ai < outB.aliasCount; ++ai) {
            outB.aliases[ai].stage = stageMaskFromBits(b.aliases[ai].stageBit);
            outB.aliases[ai].name = b.aliases[ai].name.View();
            outB.aliases[ai].mayOptimize = b.aliases[ai].mayOptimize;
        }
        (void)prep.uniformBlocks.TryPushBack(outB);
    }

    for (size_t i = 0; i < prog.mapping.pairs.Size(); ++i) {
        const ProgramPairMapping& p = prog.mapping.pairs[i];
        rhi::PipelineCombinedSamplerMapping outP{};
        outP.imageGroup = p.imageGroup;
        outP.imageBinding = p.imageBinding;
        outP.samplerGroup = p.samplerGroup;
        outP.samplerBinding = p.samplerBinding;
        outP.textureUnit = p.unit;
        uint32_t visBits = 0u;
        outP.aliasCount = static_cast<rhi::u32>(p.aliases.Size() > 2u ? 2u : p.aliases.Size());
        for (rhi::u32 ai = 0; ai < outP.aliasCount; ++ai) {
            visBits |= p.aliases[ai].stageBit;
            outP.aliases[ai].stage = stageMaskFromBits(p.aliases[ai].stageBit);
            outP.aliases[ai].name = p.aliases[ai].name.View();
            outP.aliases[ai].mayOptimize = p.aliases[ai].mayOptimize;
        }
        outP.visibility = stageMaskFromBits(visBits);
        (void)prep.combinedSamplers.TryPushBack(outP);
    }

    for (size_t i = 0; !kWebShipping && i < prog.mapping.metalBindings.Size(); ++i) {
        const ProgramMetalBinding& mb = prog.mapping.metalBindings[i];
        rhi::PipelineMetalBinding outM{};
        outM.stage = stageMaskFromBits(mb.stageBit);
        outM.group = mb.group;
        outM.binding = mb.binding;
        outM.element = mb.element;
        outM.type = toRhiBindingType(mb.kind);
        outM.metalIndex = mb.index;
        (void)prep.metalBindings.TryPushBack(outM);
    }

    prep.programDesc.version = rhi::kPipelineProgramDescVersion1;
    prep.programDesc.structSize = static_cast<rhi::u32>(sizeof(rhi::PipelineProgramDesc));
    prep.programDesc.targetBackend = m_profile.nvshBackend;
    prep.programDesc.outputOrientation = (vs.outputOrientation == ShaderSurfaceKind::OffscreenFbo)
                                                 ? rhi::PipelineOutputOrientation::OffscreenFbo
                                                 : rhi::PipelineOutputOrientation::Direct;
    memcpy(prep.programDesc.vertexPayloadDigest.bytes, vs.payloadSha256.bytes, 32u);
    memcpy(prep.programDesc.fragmentPayloadDigest.bytes, fs.payloadSha256.bytes, 32u);
    memcpy(prep.programDesc.mappingDigest.bytes, prog.mappingSha256.bytes, 32u);
    outPrepared = std::move(prep);
    outPrepared.programDesc.inputs =
            Span<const rhi::PipelineShaderInputDesc>(outPrepared.inputs.Data(), outPrepared.inputs.Size());
    outPrepared.programDesc.uniformRanges =
            Span<const rhi::PipelineUniformRangeDesc>(outPrepared.uniformRanges.Data(), outPrepared.uniformRanges.Size());
    outPrepared.programDesc.uniformBlocks =
            Span<const rhi::PipelineUniformBlockMapping>(outPrepared.uniformBlocks.Data(), outPrepared.uniformBlocks.Size());
    outPrepared.programDesc.combinedSamplers =
            Span<const rhi::PipelineCombinedSamplerMapping>(outPrepared.combinedSamplers.Data(), outPrepared.combinedSamplers.Size());
    outPrepared.programDesc.metalBindings =
            Span<const rhi::PipelineMetalBinding>(outPrepared.metalBindings.Data(), outPrepared.metalBindings.Size());
    return Result<void>::Success();
}

} // namespace nova::shader
