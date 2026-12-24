// Wave 11 C08 unit tests:
// 1. NVSH v1/v2 zero-alloc diagnostic inspector (InspectShaderPackageSummary) - valid + fail-closed.
// 2. PipelineCache hitch & warm-hit telemetry (PipelineCacheTelemetry) across device generations.
// Strictly zero-STL (ADR-0012) and verified for zero heap leaks.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "core/pipeline_cache.hpp"
#include "device/device_base.hpp"
#include "memory/allocator.hpp"
#include "memory/ownership.hpp"
#include "sequence/array.hpp"
#include "shader/shader.hpp"

namespace {

using namespace nova;
using namespace nova::shader;

#define CHECK(expr)                                                                                                  \
    do {                                                                                                             \
        if (!(expr)) {                                                                                               \
            fprintf(stderr, "W11_SHADER_DIAG FAIL line %d: %s\n", __LINE__, #expr);                                  \
            return false;                                                                                            \
        }                                                                                                            \
    } while (0)

void WriteLe16(uint8_t* p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
}

void WriteLe32(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
}

void ResealBundleChecksum(uint8_t* data, size_t size) noexcept {
    memset(data + 56u, 0, 32u);
    const Digest32 sha = ComputeSha256(data, size);
    memcpy(data + 56u, sha.bytes, 32u);
}

bool CopyBuffer(AllocatorContext alloc, Span<const uint8_t> src, Array<uint8_t>& out) noexcept {
    out = Array<uint8_t>(alloc);
    if (!out.Reserve(src.Size())) {
        return false;
    }
    for (size_t i = 0u; i < src.Size(); ++i) {
        if (!out.TryPushBack(src[i])) {
            return false;
        }
    }
    return true;
}

// Build a minimal valid SPIR-V 1.3 binary header (20 bytes).
void MakeSpirvPayload(uint8_t (&out)[20], uint8_t tag) noexcept {
    memset(out, 0, sizeof(out));
    WriteLe32(out + 0u, kSpirvMagic);
    WriteLe32(out + 4u, 0x00010300u); // SPIR-V 1.3
    WriteLe32(out + 8u, tag);         // generator magic tag
    WriteLe32(out + 12u, 16u);        // bound > 0
    WriteLe32(out + 16u, 0u);         // schema == 0
}

// Build a minimal valid signed DXBC + DXIL program container matching HasDxilProgram().
void MakeDxilPayload(uint8_t (&out)[72], rhi::ShaderStage stage, uint8_t tag) noexcept {
    memset(out, 0, sizeof(out));
    // DXBC header (32 bytes) + 1 part offset (4 bytes) = 36 bytes; DXIL part = 8 + 28 = 36 bytes; total = 72 bytes.
    WriteLe32(out + 0u, kDxbcMagic);
    out[4u] = static_cast<uint8_t>(0xA0u + tag); // Non-zero signature digest
    WriteLe32(out + 20u, 1u);                    // DXBC version 1
    WriteLe32(out + 24u, 72u);                   // Total container size
    WriteLe32(out + 28u, 1u);                    // partCount = 1
    WriteLe32(out + 32u, 36u);                   // part[0] offset = 36

    uint8_t* part = out + 36u;
    WriteLe32(part + 0u, 0x4C495844u); // "DXIL"
    WriteLe32(part + 4u, 28u);         // part length = 28 bytes (7 dwords)

    uint8_t* prog = part + 8u;
    const uint32_t kind =
            stage == rhi::ShaderStage::Vertex ? 1u : (stage == rhi::ShaderStage::Fragment ? 0u : 5u);
    WriteLe32(prog + 0u, (kind << 16u) | 0x0060u); // Shader Model 6.0
    WriteLe32(prog + 4u, 7u);                      // size in dwords (7 * 4 == 28)
    WriteLe32(prog + 8u, 0x4C495844u);             // "DXIL"
    WriteLe32(prog + 12u, 0x00000100u);            // DXIL 1.0
    WriteLe32(prog + 16u, 16u);                    // bitcodeOffset = 16
    WriteLe32(prog + 20u, 4u);                     // bitcodeSize = 4
    WriteLe32(prog + 24u, 0xDEC04342u);            // LLVM bitcode magic
}

// Build a valid NVSH v2 Metal bundle with 3 stages (VS, FS, CS) sharing 1 MTLB library and 4 Metal bindings.
// Layout:
//   Header:      88 bytes  [0..88)
//   3 Stages:   384 bytes  [88..472)    (3 * 128)
//   1 Library:   48 bytes  [472..520)   (1 * 48)
//   4 Mappings:  80 bytes  [520..600)   (4 * 20)
//   Names:       18 bytes  [600..618)   ("vsMainfsMaincsMain")
//   Padding:      6 bytes  [618..624)   (zero pad to 8-byte boundary)
//   MTLB payload: 222 bytes [624..846)  (88 header + 4 count + 3*42 records + 4 module bytes)
inline constexpr uint32_t kMetalV2LibOffset = 624u;
inline constexpr uint32_t kMetalV2LibSize = 222u;
inline constexpr uint32_t kMetalV2WireSize = kMetalV2LibOffset + kMetalV2LibSize;
inline constexpr uint32_t kMetalV2MinIos = 0x000F0000u;
inline constexpr uint32_t kMetalV2Msl = 0x00020400u;

void BuildValidMetalV2Wire(uint8_t (&wire)[kMetalV2WireSize]) noexcept {
    memset(wire, 0, sizeof(wire));
    WriteLe32(wire + 0u, kShaderBundleMagic);
    WriteLe16(wire + 4u, kMetalBundleVersion);
    WriteLe16(wire + 6u, 0u);
    WriteLe32(wire + 8u, kShaderBundleHeaderSize);
    wire[12u] = static_cast<uint8_t>(rhi::BackendType::Metal);
    wire[13u] = 1u; // iPhoneOS
    wire[14u] = 1u; // arm64
    wire[15u] = 0u;
    WriteLe32(wire + 16u, kMetalV2WireSize);
    WriteLe32(wire + 20u, 3u);   // stages
    WriteLe32(wire + 24u, 88u);  // stageTableOffset
    WriteLe32(wire + 28u, 1u);   // libraries
    WriteLe32(wire + 32u, 472u); // libraryTableOffset
    WriteLe32(wire + 36u, 4u);   // mappings
    WriteLe32(wire + 40u, 520u); // mappingTableOffset
    WriteLe32(wire + 44u, 600u); // namesOffset
    WriteLe32(wire + 48u, 18u);  // namesSize
    WriteLe32(wire + 52u, kMetalV2LibOffset);

    const uint8_t stageCodes[3] = {
            static_cast<uint8_t>(rhi::ShaderStage::Vertex),
            static_cast<uint8_t>(rhi::ShaderStage::Fragment),
            static_cast<uint8_t>(rhi::ShaderStage::Compute),
    };
    const uint32_t mapOffsets[3] = {0u, 1u, 3u};
    const uint32_t mapCounts[3] = {1u, 2u, 1u};
    for (uint32_t i = 0u; i < 3u; ++i) {
        uint8_t* row = wire + 88u + i * 128u;
        memset(row + 0u, static_cast<int>(0x11u + i * 0x11u), 32u);  // strictly ascending variantKey
        memset(row + 32u, static_cast<int>(0x41u + i), 32u);         // layoutSha256
        memset(row + 64u, static_cast<int>(0x51u + i), 32u);         // reflectionSha256
        row[96u] = stageCodes[i];
        row[97u] = static_cast<uint8_t>(ShaderSurfaceKind::Direct);
        WriteLe32(row + 100u, 0u);             // libraryIndex = 0
        WriteLe32(row + 104u, 600u + i * 6u);  // nameOffset
        WriteLe32(row + 108u, 6u);             // nameSize
        WriteLe32(row + 112u, mapOffsets[i]);  // mapOffset
        WriteLe32(row + 116u, mapCounts[i]);   // mapCount
    }

    // 4 Metal binding remaps (20 bytes each):
    //   [0] VS: group 0, binding 0, kind 1 (buffer), index 2 (VS buffers start at 2)
    //   [1] FS: group 1, binding 0, kind 2 (texture), index 0
    //   [2] FS: group 1, binding 1, kind 3 (sampler), index 0
    //   [3] CS: group 0, binding 0, kind 1 (buffer), index 0
    const uint32_t remapRows[4][5] = {
            {0u, 0u, 0u, 1u, 2u},
            {1u, 0u, 0u, 2u, 0u},
            {1u, 1u, 0u, 3u, 0u},
            {0u, 0u, 0u, 1u, 0u},
    };
    for (uint32_t m = 0u; m < 4u; ++m) {
        uint8_t* row = wire + 520u + m * 20u;
        WriteLe32(row + 0u, remapRows[m][0]);
        WriteLe32(row + 4u, remapRows[m][1]);
        WriteLe32(row + 8u, remapRows[m][2]);
        WriteLe32(row + 12u, remapRows[m][3]);
        WriteLe32(row + 16u, remapRows[m][4]);
    }

    memcpy(wire + 600u, "vsMainfsMaincsMain", 18u);

    // MTLB container at offset 624 (222 bytes).
    uint8_t* lib = wire + kMetalV2LibOffset;
    memcpy(lib + 0u, "MTLB", 4u);
    WriteLe16(lib + 4u, 1u);
    lib[6u] = 2u;
    lib[8u] = 6u;
    lib[10u] = 0u;
    lib[11u] = 0x82u; // iPhoneOS 64-bit
    WriteLe16(lib + 12u, 15u);
    lib[14u] = 0u;
    lib[15u] = 0u;
    WriteLe32(lib + 16u, kMetalV2LibSize);
    WriteLe32(lib + 24u, 88u);        // function table start
    WriteLe32(lib + 32u, 3u * 42u);   // function table byte length = 126
    WriteLe32(lib + 72u, 218u);       // modules offset (88 + 4 + 126 = 218)
    WriteLe32(lib + 80u, 4u);         // module bytes = 4
    WriteLe32(lib + 88u, 3u);         // function count = 3

    const char* funcNames[3] = {"vsMain", "fsMain", "csMain"};
    const uint8_t funcTypes[3] = {0u, 1u, 2u};
    for (uint32_t i = 0u; i < 3u; ++i) {
        uint8_t* rec = lib + 92u + i * 42u;
        WriteLe32(rec + 0u, 42u);
        memcpy(rec + 4u, "VERS", 4u);
        WriteLe16(rec + 8u, 8u);
        WriteLe16(rec + 10u, 2u); // AIR major
        WriteLe16(rec + 12u, 4u); // AIR minor
        WriteLe16(rec + 14u, 2u); // MSL major
        WriteLe16(rec + 16u, 4u); // MSL minor
        memcpy(rec + 18u, "NAME", 4u);
        WriteLe16(rec + 22u, 7u);
        memcpy(rec + 24u, funcNames[i], 7u);
        memcpy(rec + 31u, "TYPE", 4u);
        WriteLe16(rec + 35u, 1u);
        rec[37u] = funcTypes[i];
        memcpy(rec + 38u, "ENDT", 4u);
    }
    lib[218u] = 0x42u;
    lib[219u] = 0x43u;
    lib[220u] = 0xC0u;
    lib[221u] = 0xDEu;

    // Library table entry at offset 472 (48 bytes).
    uint8_t* libEntry = wire + 472u;
    const Digest32 libSha = ComputeSha256(lib, kMetalV2LibSize);
    memcpy(libEntry + 0u, libSha.bytes, 32u);
    WriteLe32(libEntry + 32u, kMetalV2LibOffset);
    WriteLe32(libEntry + 36u, kMetalV2LibSize);
    WriteLe32(libEntry + 40u, kMetalV2MinIos);
    WriteLe32(libEntry + 44u, kMetalV2Msl);

    ResealBundleChecksum(wire, sizeof(wire));
}

bool TestInspectNvshV1Valid(AllocatorContext alloc) noexcept {
    // 1A: Vulkan SPIR-V 1.3 covering VS + FS + CS.
    uint8_t spvVs[20]{};
    uint8_t spvFs[20]{};
    uint8_t spvCs[20]{};
    MakeSpirvPayload(spvVs, 1u);
    MakeSpirvPayload(spvFs, 2u);
    MakeSpirvPayload(spvCs, 3u);

    ShaderVariantInput vkInputs[3]{};
    vkInputs[0].shaderId = StringView("sprite.quad");
    vkInputs[0].variantKey = StringView("vk_vs_01");
    vkInputs[0].entryPoint = StringView("vsMain");
    vkInputs[0].stage = rhi::ShaderStage::Vertex;
    vkInputs[0].targetBackend = rhi::BackendType::Vulkan;
    vkInputs[0].payloadFormat = ShaderPayloadFormat::Spirv13;
    vkInputs[0].uniformBlockCount = 2u;
    vkInputs[0].samplerSlotCount = 0u;
    vkInputs[0].vertexAttributeCount = 4u;
    vkInputs[0].payload = Span<const uint8_t>(spvVs, sizeof(spvVs));
    vkInputs[0].layoutSha256 = ComputeSha256("vk_vs_layout", 12u);
    vkInputs[0].reflectionSha256 = ComputeSha256("vk_vs_refl", 10u);

    vkInputs[1].shaderId = StringView("sprite.quad");
    vkInputs[1].variantKey = StringView("vk_fs_01");
    vkInputs[1].entryPoint = StringView("fsMain");
    vkInputs[1].stage = rhi::ShaderStage::Fragment;
    vkInputs[1].targetBackend = rhi::BackendType::Vulkan;
    vkInputs[1].payloadFormat = ShaderPayloadFormat::Spirv13;
    vkInputs[1].uniformBlockCount = 1u;
    vkInputs[1].samplerSlotCount = 3u;
    vkInputs[1].vertexAttributeCount = 0u;
    vkInputs[1].payload = Span<const uint8_t>(spvFs, sizeof(spvFs));
    vkInputs[1].layoutSha256 = ComputeSha256("vk_fs_layout", 12u);
    vkInputs[1].reflectionSha256 = ComputeSha256("vk_fs_refl", 10u);

    vkInputs[2].shaderId = StringView("vfx.sim");
    vkInputs[2].variantKey = StringView("vk_cs_01");
    vkInputs[2].entryPoint = StringView("csSim");
    vkInputs[2].stage = rhi::ShaderStage::Compute;
    vkInputs[2].targetBackend = rhi::BackendType::Vulkan;
    vkInputs[2].payloadFormat = ShaderPayloadFormat::Spirv13;
    vkInputs[2].uniformBlockCount = 1u;
    vkInputs[2].samplerSlotCount = 0u;
    vkInputs[2].payload = Span<const uint8_t>(spvCs, sizeof(spvCs));
    vkInputs[2].layoutSha256 = ComputeSha256("vk_cs_layout", 12u);
    vkInputs[2].reflectionSha256 = ComputeSha256("vk_cs_refl", 10u);

    Array<uint8_t> vkBytes(alloc);
    CHECK(SerializeShaderBundle(alloc, rhi::BackendType::Vulkan, Span<const ShaderVariantInput>(vkInputs, 3u), vkBytes)
                  .IsOk());

    const ShaderPackageSummary vkSummary = InspectShaderPackageSummary(vkBytes.AsSpan());
    CHECK(vkSummary.IsValid());
    CHECK(vkSummary.integrity == ShaderPackageIntegrityStatus::Valid);
    CHECK(vkSummary.formatVersion == 1u);
    CHECK(vkSummary.bundleBackend == rhi::BackendType::Vulkan);
    CHECK(vkSummary.totalBytes == vkBytes.Size());
    CHECK(vkSummary.variantCount == 3u);
    CHECK(vkSummary.metalLibraryCount == 0u);
    CHECK(vkSummary.compiledVariantCount == 3u);
    CHECK(vkSummary.uncompiledVariantCount == 0u);
    CHECK(vkSummary.HasStage(rhi::ShaderStage::Vertex));
    CHECK(vkSummary.HasStage(rhi::ShaderStage::Fragment));
    CHECK(vkSummary.HasStage(rhi::ShaderStage::Compute));
    CHECK(vkSummary.HasPayloadFormat(ShaderPayloadFormatMask::Spirv13));
    CHECK(!vkSummary.HasPayloadFormat(ShaderPayloadFormatMask::GlslEs300));
    CHECK(!vkSummary.HasPayloadFormat(ShaderPayloadFormatMask::Dxil));
    CHECK(!vkSummary.HasPayloadFormat(ShaderPayloadFormatMask::MetalLibrary));
    CHECK(vkSummary.uniformBlockCount == 4u);
    CHECK(vkSummary.samplerBindingCount == 3u);
    CHECK(vkSummary.totalBindingCount == 7u);
    CHECK(vkSummary.vertexAttributeCount == 4u);
    CHECK(vkSummary.totalPayloadBytes == 60u);
    CHECK(vkSummary.entryPointCount == 3u);
    CHECK(vkSummary.entryPointOverflowCount == 0u);
    CHECK(vkSummary.entryPoints[0].NameView() == StringView("vsMain") &&
          vkSummary.entryPoints[0].stage == rhi::ShaderStage::Vertex &&
          vkSummary.entryPoints[0].payloadFormat == ShaderPayloadFormat::Spirv13);
    CHECK(vkSummary.entryPoints[1].NameView() == StringView("fsMain") &&
          vkSummary.entryPoints[1].stage == rhi::ShaderStage::Fragment);
    CHECK(vkSummary.entryPoints[2].NameView() == StringView("csSim") &&
          vkSummary.entryPoints[2].stage == rhi::ShaderStage::Compute);
    CHECK(!vkSummary.bundleSha256.IsZero());

    // Cross-check SHA-256 parity with ShaderArtifactBundle loader.
    ShaderArtifactBundle vkLoaded;
    CHECK(vkLoaded.LoadFromBytes(alloc, vkBytes.AsSpan()).IsOk());
    CHECK(vkLoaded.BundleSha256().Equals(vkSummary.bundleSha256));

    // 1B: WebGL2 GLSL ES 3.00 with UBO & combined sampler remap tables.
    const char* glslVs = "#version 300 es\nlayout(location=0) in vec2 p; void main(){ gl_Position=vec4(p,0.0,1.0); }\n";
    const char* glslFs = "#version 300 es\nprecision mediump float; out vec4 c; void main(){ c=vec4(1.0); }\n";
    const UniformBlockRemap vsUbos[1] = {{0u, 0u, 0u, StringView("ViewportUBO")}};
    const UniformBlockRemap fsUbos[1] = {{1u, 0u, 1u, StringView("MaterialUBO")}};
    const CombinedSamplerRemap fsSamplers[2] = {
            {1u, 1u, 1u, 2u, 0u, StringView("uAlbedo")},
            {1u, 3u, 1u, 4u, 1u, StringView("uMask")},
    };

    ShaderVariantInput glInputs[2]{};
    glInputs[0].shaderId = StringView("sprite.gl");
    glInputs[0].variantKey = StringView("gl_vs_01");
    glInputs[0].entryPoint = StringView("main");
    glInputs[0].stage = rhi::ShaderStage::Vertex;
    glInputs[0].targetBackend = rhi::BackendType::WebGL2;
    glInputs[0].payloadFormat = ShaderPayloadFormat::GlslEs300;
    glInputs[0].uniformBlockCount = 1u;
    glInputs[0].samplerSlotCount = 0u;
    glInputs[0].vertexAttributeCount = 2u;
    glInputs[0].payload = Span<const uint8_t>(reinterpret_cast<const uint8_t*>(glslVs), strlen(glslVs));
    glInputs[0].uniformBlocks = Span<const UniformBlockRemap>(vsUbos, 1u);
    glInputs[0].layoutSha256 = ComputeSha256("gl_vs_layout", 12u);

    glInputs[1].shaderId = StringView("sprite.gl");
    glInputs[1].variantKey = StringView("gl_fs_01");
    glInputs[1].entryPoint = StringView("main");
    glInputs[1].stage = rhi::ShaderStage::Fragment;
    glInputs[1].targetBackend = rhi::BackendType::WebGL2;
    glInputs[1].payloadFormat = ShaderPayloadFormat::GlslEs300;
    glInputs[1].uniformBlockCount = 1u;
    glInputs[1].samplerSlotCount = 2u;
    glInputs[1].payload = Span<const uint8_t>(reinterpret_cast<const uint8_t*>(glslFs), strlen(glslFs));
    glInputs[1].uniformBlocks = Span<const UniformBlockRemap>(fsUbos, 1u);
    glInputs[1].combinedSamplers = Span<const CombinedSamplerRemap>(fsSamplers, 2u);
    glInputs[1].layoutSha256 = ComputeSha256("gl_fs_layout", 12u);

    Array<uint8_t> glBytes(alloc);
    CHECK(SerializeShaderBundle(alloc, rhi::BackendType::WebGL2, Span<const ShaderVariantInput>(glInputs, 2u), glBytes)
                  .IsOk());

    const ShaderPackageSummary glSummary = InspectShaderPackageSummary(glBytes.AsSpan());
    CHECK(glSummary.IsValid());
    CHECK(glSummary.formatVersion == 1u);
    CHECK(glSummary.bundleBackend == rhi::BackendType::WebGL2);
    CHECK(glSummary.HasStage(rhi::ShaderStage::Vertex) && glSummary.HasStage(rhi::ShaderStage::Fragment));
    CHECK(!glSummary.HasStage(rhi::ShaderStage::Compute));
    CHECK(glSummary.HasPayloadFormat(ShaderPayloadFormatMask::GlslEs300));
    CHECK(glSummary.uniformBlockCount == 2u && glSummary.uniformRemapCount == 2u);
    CHECK(glSummary.samplerBindingCount == 2u && glSummary.samplerRemapCount == 2u);
    CHECK(glSummary.totalBindingCount == 4u && glSummary.vertexAttributeCount == 2u);
    CHECK(glSummary.entryPointCount == 2u);
    CHECK(glSummary.entryPoints[0].NameView() == StringView("main") &&
          glSummary.entryPoints[0].stage == rhi::ShaderStage::Vertex);
    CHECK(glSummary.entryPoints[1].NameView() == StringView("main") &&
          glSummary.entryPoints[1].stage == rhi::ShaderStage::Fragment);

    // 1C: D3D12 DXIL bundle covering VS + PS + CS.
    uint8_t dxVs[72]{};
    uint8_t dxPs[72]{};
    uint8_t dxCs[72]{};
    MakeDxilPayload(dxVs, rhi::ShaderStage::Vertex, 1u);
    MakeDxilPayload(dxPs, rhi::ShaderStage::Fragment, 2u);
    MakeDxilPayload(dxCs, rhi::ShaderStage::Compute, 3u);

    ShaderVariantInput dxInputs[3]{};
    dxInputs[0].shaderId = StringView("sprite.dx12");
    dxInputs[0].variantKey = StringView("dx_vs_01");
    dxInputs[0].entryPoint = StringView("VSMain");
    dxInputs[0].stage = rhi::ShaderStage::Vertex;
    dxInputs[0].targetBackend = rhi::BackendType::D3D12;
    dxInputs[0].payloadFormat = ShaderPayloadFormat::Dxil;
    dxInputs[0].uniformBlockCount = 1u;
    dxInputs[0].vertexAttributeCount = 3u;
    dxInputs[0].payload = Span<const uint8_t>(dxVs, sizeof(dxVs));
    dxInputs[0].layoutSha256 = ComputeSha256("dx_vs_layout", 12u);

    dxInputs[1].shaderId = StringView("sprite.dx12");
    dxInputs[1].variantKey = StringView("dx_ps_01");
    dxInputs[1].entryPoint = StringView("PSMain");
    dxInputs[1].stage = rhi::ShaderStage::Fragment;
    dxInputs[1].targetBackend = rhi::BackendType::D3D12;
    dxInputs[1].payloadFormat = ShaderPayloadFormat::Dxil;
    dxInputs[1].uniformBlockCount = 1u;
    dxInputs[1].samplerSlotCount = 2u;
    dxInputs[1].payload = Span<const uint8_t>(dxPs, sizeof(dxPs));
    dxInputs[1].layoutSha256 = ComputeSha256("dx_ps_layout", 12u);

    dxInputs[2].shaderId = StringView("vfx.dx12");
    dxInputs[2].variantKey = StringView("dx_cs_01");
    dxInputs[2].entryPoint = StringView("CSMain");
    dxInputs[2].stage = rhi::ShaderStage::Compute;
    dxInputs[2].targetBackend = rhi::BackendType::D3D12;
    dxInputs[2].payloadFormat = ShaderPayloadFormat::Dxil;
    dxInputs[2].uniformBlockCount = 2u;
    dxInputs[2].payload = Span<const uint8_t>(dxCs, sizeof(dxCs));
    dxInputs[2].layoutSha256 = ComputeSha256("dx_cs_layout", 12u);

    Array<uint8_t> dxBytes(alloc);
    CHECK(SerializeShaderBundle(alloc, rhi::BackendType::D3D12, Span<const ShaderVariantInput>(dxInputs, 3u), dxBytes)
                  .IsOk());

    const ShaderPackageSummary dxSummary = InspectShaderPackageSummary(dxBytes.AsSpan());
    CHECK(dxSummary.IsValid());
    CHECK(dxSummary.formatVersion == 1u && dxSummary.bundleBackend == rhi::BackendType::D3D12);
    CHECK(dxSummary.HasStage(rhi::ShaderStage::Vertex) && dxSummary.HasStage(rhi::ShaderStage::Fragment) &&
          dxSummary.HasStage(rhi::ShaderStage::Compute));
    CHECK(dxSummary.HasPayloadFormat(ShaderPayloadFormatMask::Dxil));
    CHECK(dxSummary.uniformBlockCount == 4u && dxSummary.samplerBindingCount == 2u && dxSummary.totalBindingCount == 6u);
    CHECK(dxSummary.uniformRemapCount == 0u && dxSummary.samplerRemapCount == 0u);
    CHECK(dxSummary.entryPointCount == 3u);
    CHECK(dxSummary.entryPoints[0].NameView() == StringView("VSMain"));
    CHECK(dxSummary.entryPoints[1].NameView() == StringView("PSMain"));
    CHECK(dxSummary.entryPoints[2].NameView() == StringView("CSMain"));

    // 1D: Legacy multi-backend Auto bundle combining SPIR-V + GLSL + DXIL payload format coverage.
    ShaderVariantInput multiInputs[3] = {vkInputs[0], glInputs[1], dxInputs[2]};
    Array<uint8_t> multiBytes(alloc);
    CHECK(SerializeShaderBundle(alloc, rhi::BackendType::Auto, Span<const ShaderVariantInput>(multiInputs, 3u),
                                multiBytes)
                  .IsOk());
    const ShaderPackageSummary multiSummary = InspectShaderPackageSummary(multiBytes.AsSpan());
    CHECK(multiSummary.IsValid());
    CHECK(multiSummary.bundleBackend == rhi::BackendType::Auto);
    CHECK(multiSummary.HasPayloadFormat(ShaderPayloadFormatMask::Spirv13));
    CHECK(multiSummary.HasPayloadFormat(ShaderPayloadFormatMask::GlslEs300));
    CHECK(multiSummary.HasPayloadFormat(ShaderPayloadFormatMask::Dxil));
    CHECK(!multiSummary.HasPayloadFormat(ShaderPayloadFormatMask::MetalLibrary));
    CHECK(multiSummary.HasStage(rhi::ShaderStage::Vertex) && multiSummary.HasStage(rhi::ShaderStage::Fragment) &&
          multiSummary.HasStage(rhi::ShaderStage::Compute));

    ShaderPackageInspectOptions strictOpts{};
    strictOpts.allowLegacyAutoBackend = false;
    const ShaderPackageSummary strictReject = InspectShaderPackageSummary(multiBytes.AsSpan(), strictOpts);
    CHECK(!strictReject.IsValid() && strictReject.integrity == ShaderPackageIntegrityStatus::InvalidBackend);

    // 1E: Bounded entry point cap (> kShaderInspectorMaxEntryPoints == 32).
    constexpr uint32_t kManyCount = kShaderInspectorMaxEntryPoints + 4u;
    char keyBufs[kManyCount][24]{};
    char epBufs[kManyCount][24]{};
    ShaderVariantInput manyInputs[kManyCount]{};
    for (uint32_t i = 0u; i < kManyCount; ++i) {
        snprintf(keyBufs[i], sizeof(keyBufs[i]), "var_%02u", i);
        snprintf(epBufs[i], sizeof(epBufs[i]), "entry_%02u", i);
        manyInputs[i].shaderId = StringView("many");
        manyInputs[i].variantKey = StringView(keyBufs[i]);
        manyInputs[i].entryPoint = StringView(epBufs[i]);
        manyInputs[i].stage = rhi::ShaderStage::Vertex;
        manyInputs[i].targetBackend = rhi::BackendType::Vulkan;
        manyInputs[i].payloadFormat = ShaderPayloadFormat::Spirv13;
        manyInputs[i].payload = Span<const uint8_t>(spvVs, sizeof(spvVs));
        manyInputs[i].layoutSha256 = ComputeSha256("many_layout", 11u);
    }
    Array<uint8_t> manyBytes(alloc);
    CHECK(SerializeShaderBundle(alloc, rhi::BackendType::Vulkan, Span<const ShaderVariantInput>(manyInputs, kManyCount),
                                manyBytes)
                  .IsOk());
    const ShaderPackageSummary manySummary = InspectShaderPackageSummary(manyBytes.AsSpan());
    CHECK(manySummary.IsValid());
    CHECK(manySummary.variantCount == kManyCount);
    CHECK(manySummary.entryPointCount == kShaderInspectorMaxEntryPoints);
    CHECK(manySummary.entryPointOverflowCount == 4u);
    CHECK(manySummary.entryPoints[0].NameView() == StringView("entry_00"));
    CHECK(manySummary.entryPoints[kShaderInspectorMaxEntryPoints - 1u].NameView() == StringView("entry_31"));
    return true;
}

bool TestInspectNvshV1FailClosed(AllocatorContext alloc) noexcept {
    // Empty & null spans.
    {
        const ShaderPackageSummary empty = InspectShaderPackageSummary({});
        CHECK(!empty.IsValid() && empty.integrity == ShaderPackageIntegrityStatus::EmptyInput);
        const uint8_t dummy[1] = {0u};
        const ShaderPackageSummary zeroLen = InspectShaderPackageSummary(Span<const uint8_t>(dummy, 0u));
        CHECK(!zeroLen.IsValid() && zeroLen.integrity == ShaderPackageIntegrityStatus::EmptyInput);
    }

    // Build a valid base NVSH v1 Vulkan bundle to mutate and truncate.
    uint8_t spv[20]{};
    MakeSpirvPayload(spv, 7u);
    ShaderVariantInput row{};
    row.shaderId = StringView("base");
    row.variantKey = StringView("base_vs");
    row.entryPoint = StringView("vsMain");
    row.stage = rhi::ShaderStage::Vertex;
    row.targetBackend = rhi::BackendType::Vulkan;
    row.payloadFormat = ShaderPayloadFormat::Spirv13;
    row.uniformBlockCount = 1u;
    row.payload = Span<const uint8_t>(spv, sizeof(spv));
    row.layoutSha256 = ComputeSha256("base_layout", 11u);

    Array<uint8_t> valid(alloc);
    CHECK(SerializeShaderBundle(alloc, rhi::BackendType::Vulkan, Span<const ShaderVariantInput>(&row, 1u), valid).IsOk());
    CHECK(InspectShaderPackageSummary(valid.AsSpan()).IsValid());

    // Sweep EVERY truncated prefix length 0..size-1 -> must fail closed with zeroed aggregates.
    for (size_t cut = 0u; cut < valid.Size(); ++cut) {
        const ShaderPackageSummary s = InspectShaderPackageSummary(Span<const uint8_t>(valid.Data(), cut));
        CHECK(!s.IsValid());
        CHECK(s.stageMask == rhi::ShaderStage::None);
        CHECK(s.payloadFormatMask == ShaderPayloadFormatMask::None);
        CHECK(s.entryPointCount == 0u);
        CHECK(s.totalBindingCount == 0u);
        if (cut == 0u) {
            CHECK(s.integrity == ShaderPackageIntegrityStatus::EmptyInput);
        } else if (cut < kShaderBundleHeaderSize) {
            CHECK(s.integrity == ShaderPackageIntegrityStatus::TruncatedHeader);
        } else {
            CHECK(s.integrity == ShaderPackageIntegrityStatus::SizeMismatch);
        }
    }

    Array<uint8_t> bad(alloc);

    // Bad magic.
    CHECK(CopyBuffer(alloc, valid.AsSpan(), bad));
    bad.Data()[0u] = 'X';
    CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::InvalidMagic);

    // Unsupported version & non-zero header flags.
    CHECK(CopyBuffer(alloc, valid.AsSpan(), bad));
    WriteLe16(bad.Data() + 4u, 3u);
    CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::UnsupportedVersion);

    CHECK(CopyBuffer(alloc, valid.AsSpan(), bad));
    WriteLe16(bad.Data() + 6u, 1u);
    CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::UnsupportedVersion);

    // Invalid header size.
    CHECK(CopyBuffer(alloc, valid.AsSpan(), bad));
    WriteLe32(bad.Data() + 8u, 64u);
    CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::InvalidHeaderSize);

    // Corrupted payload byte without re-sealing -> bundle ChecksumMismatch.
    CHECK(CopyBuffer(alloc, valid.AsSpan(), bad));
    bad.Data()[bad.Size() - 1u] ^= 0xFFu;
    CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::ChecksumMismatch);

    // Re-sealed with corrupted payload byte -> variant payload SHA-256 ChecksumMismatch (failedIndex == 1).
    ResealBundleChecksum(bad.Data(), bad.Size());
    {
        const ShaderPackageSummary s = InspectShaderPackageSummary(bad.AsSpan());
        CHECK(!s.IsValid() && s.integrity == ShaderPackageIntegrityStatus::ChecksumMismatch && s.failedIndex == 1u);
    }

    // Re-sealed with mutated variantHash64 -> ChecksumMismatch.
    CHECK(CopyBuffer(alloc, valid.AsSpan(), bad));
    bad.Data()[kShaderBundleHeaderSize + 72u] ^= 1u;
    ResealBundleChecksum(bad.Data(), bad.Size());
    CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::ChecksumMismatch);

    // Re-sealed with out-of-bounds string table -> TableOutOfBounds.
    CHECK(CopyBuffer(alloc, valid.AsSpan(), bad));
    WriteLe32(bad.Data() + 48u, 0x100000u);
    ResealBundleChecksum(bad.Data(), bad.Size());
    CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::TableOutOfBounds);

    // Re-sealed with Metal backend byte in v1 header -> InvalidBackend.
    CHECK(CopyBuffer(alloc, valid.AsSpan(), bad));
    bad.Data()[12u] = static_cast<uint8_t>(rhi::BackendType::Metal);
    ResealBundleChecksum(bad.Data(), bad.Size());
    CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::InvalidBackend);

    // Re-sealed with embedded NUL in string table -> InvalidStringRef.
    CHECK(CopyBuffer(alloc, valid.AsSpan(), bad));
    const uint32_t strOff =
            static_cast<uint32_t>(bad.Data()[44u]) | (static_cast<uint32_t>(bad.Data()[45u]) << 8u) |
            (static_cast<uint32_t>(bad.Data()[46u]) << 16u) | (static_cast<uint32_t>(bad.Data()[47u]) << 24u);
    bad.Data()[strOff] = 0u;
    ResealBundleChecksum(bad.Data(), bad.Size());
    CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::InvalidStringRef);

    // Re-sealed with invalid SPIR-V magic in payload (matching SHA + canonical hash) -> InvalidPayloadRange.
    uint8_t badSpv[20]{};
    MakeSpirvPayload(badSpv, 9u);
    badSpv[0u] = 0xDEu;
    ShaderVariantInput badSpvRow = row;
    badSpvRow.payload = Span<const uint8_t>(badSpv, sizeof(badSpv));
    Array<uint8_t> badSpvBundle(alloc);
    CHECK(SerializeShaderBundle(alloc, rhi::BackendType::Vulkan, Span<const ShaderVariantInput>(&badSpvRow, 1u),
                                badSpvBundle)
                  .IsOk());
    {
        const ShaderPackageSummary s = InspectShaderPackageSummary(badSpvBundle.AsSpan());
        CHECK(!s.IsValid() && s.integrity == ShaderPackageIntegrityStatus::InvalidPayloadRange && s.failedIndex == 1u);
    }

    // Trailing extra byte -> SizeMismatch.
    CHECK(CopyBuffer(alloc, valid.AsSpan(), bad));
    CHECK(bad.Reserve(bad.Size() + 1u) && bad.TryPushBack(0u));
    CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::SizeMismatch);

    return true;
}

bool TestInspectNvshV2Metal(AllocatorContext alloc) noexcept {
    uint8_t wire[kMetalV2WireSize]{};
    BuildValidMetalV2Wire(wire);
    const Span<const uint8_t> validSpan(wire, sizeof(wire));

    // Verify valid NVSH v2 inspection.
    const ShaderPackageSummary s = InspectShaderPackageSummary(validSpan);
    CHECK(s.IsValid());
    CHECK(s.integrity == ShaderPackageIntegrityStatus::Valid);
    CHECK(s.formatVersion == 2u);
    CHECK(s.bundleBackend == rhi::BackendType::Metal);
    CHECK(s.totalBytes == kMetalV2WireSize);
    CHECK(s.variantCount == 3u);
    CHECK(s.metalLibraryCount == 1u);
    CHECK(s.metalMinIosVersion == kMetalV2MinIos);
    CHECK(s.metalMslVersion == kMetalV2Msl);
    CHECK(s.HasStage(rhi::ShaderStage::Vertex));
    CHECK(s.HasStage(rhi::ShaderStage::Fragment));
    CHECK(s.HasStage(rhi::ShaderStage::Compute));
    CHECK(s.HasPayloadFormat(ShaderPayloadFormatMask::MetalLibrary));
    CHECK(!s.HasPayloadFormat(ShaderPayloadFormatMask::Spirv13));
    CHECK(!s.HasPayloadFormat(ShaderPayloadFormatMask::GlslEs300));
    CHECK(!s.HasPayloadFormat(ShaderPayloadFormatMask::Dxil));
    CHECK(s.uniformBlockCount == 2u);   // 1 VS buffer + 1 CS buffer
    CHECK(s.samplerBindingCount == 2u); // 1 FS texture + 1 FS sampler
    CHECK(s.metalBindingCount == 4u);
    CHECK(s.totalBindingCount == 4u);
    CHECK(s.compiledVariantCount == 3u && s.uncompiledVariantCount == 0u);
    CHECK(s.totalPayloadBytes == kMetalV2LibSize);
    CHECK(s.entryPointCount == 3u && s.entryPointOverflowCount == 0u);
    CHECK(s.entryPoints[0].NameView() == StringView("vsMain") &&
          s.entryPoints[0].stage == rhi::ShaderStage::Vertex &&
          s.entryPoints[0].payloadFormat == ShaderPayloadFormat::MetalLibrary);
    CHECK(s.entryPoints[1].NameView() == StringView("fsMain") &&
          s.entryPoints[1].stage == rhi::ShaderStage::Fragment);
    CHECK(s.entryPoints[2].NameView() == StringView("csMain") &&
          s.entryPoints[2].stage == rhi::ShaderStage::Compute);

    // Cross-verify against ShaderArtifactBundle::LoadFromBytes for full binary compatibility!
    ShaderArtifactBundle loaded;
    BundleLoadOptions loadOpts{};
    loadOpts.expectedBackend = rhi::BackendType::Metal;
    loadOpts.metalMinIosVersion = kMetalV2MinIos;
    loadOpts.metalMslVersion = kMetalV2Msl;
    CHECK(loaded.LoadFromBytes(alloc, validSpan, loadOpts).IsOk());
    CHECK(loaded.Version() == s.formatVersion && loaded.VariantCount() == s.variantCount);
    CHECK(loaded.BundleSha256().Equals(s.bundleSha256));

    // Sweep EVERY truncated prefix length 0..size-1 -> fail closed.
    for (size_t cut = 0u; cut < sizeof(wire); ++cut) {
        const ShaderPackageSummary cutSum = InspectShaderPackageSummary(Span<const uint8_t>(wire, cut));
        CHECK(!cutSum.IsValid());
        CHECK(cutSum.stageMask == rhi::ShaderStage::None);
        CHECK(cutSum.payloadFormatMask == ShaderPayloadFormatMask::None);
        CHECK(cutSum.entryPointCount == 0u);
        CHECK(cutSum.totalBindingCount == 0u);
    }

    uint8_t mutated[kMetalV2WireSize]{};

    // Corrupted checksum -> ChecksumMismatch.
    memcpy(mutated, wire, sizeof(wire));
    mutated[kMetalV2WireSize - 1u] ^= 0x55u;
    CHECK(InspectShaderPackageSummary(Span<const uint8_t>(mutated, sizeof(mutated))).integrity ==
          ShaderPackageIntegrityStatus::ChecksumMismatch);

    // Corrupted library checksum after re-sealing bundle -> ChecksumMismatch (library 1).
    ResealBundleChecksum(mutated, sizeof(mutated));
    {
        const ShaderPackageSummary ms = InspectShaderPackageSummary(Span<const uint8_t>(mutated, sizeof(mutated)));
        CHECK(!ms.IsValid() && ms.integrity == ShaderPackageIntegrityStatus::ChecksumMismatch && ms.failedIndex == 1u);
    }

    // Corrupted MTLB simulator platform flag (0x87 instead of 0x82) with valid library + bundle hashes -> InvalidMetalLibrary.
    memcpy(mutated, wire, sizeof(wire));
    mutated[kMetalV2LibOffset + 11u] = 0x87u;
    memcpy(mutated + 472u, ComputeSha256(mutated + kMetalV2LibOffset, kMetalV2LibSize).bytes, 32u);
    ResealBundleChecksum(mutated, sizeof(mutated));
    CHECK(InspectShaderPackageSummary(Span<const uint8_t>(mutated, sizeof(mutated))).integrity ==
          ShaderPackageIntegrityStatus::InvalidMetalLibrary);

    // Missing entry point in MTLB (rename "csMain" -> "xsMain" inside MTLB) -> InvalidMetalLibrary.
    memcpy(mutated, wire, sizeof(wire));
    mutated[kMetalV2LibOffset + 92u + 2u * 42u + 24u] = 'x';
    memcpy(mutated + 472u, ComputeSha256(mutated + kMetalV2LibOffset, kMetalV2LibSize).bytes, 32u);
    ResealBundleChecksum(mutated, sizeof(mutated));
    {
        const ShaderPackageSummary ms = InspectShaderPackageSummary(Span<const uint8_t>(mutated, sizeof(mutated)));
        CHECK(!ms.IsValid() && ms.integrity == ShaderPackageIntegrityStatus::InvalidMetalLibrary && ms.failedIndex == 3u);
    }

    // Non-zero padding byte between names and payload -> TableOutOfBounds.
    memcpy(mutated, wire, sizeof(wire));
    mutated[618u] = 0x01u;
    ResealBundleChecksum(mutated, sizeof(mutated));
    CHECK(InspectShaderPackageSummary(Span<const uint8_t>(mutated, sizeof(mutated))).integrity ==
          ShaderPackageIntegrityStatus::TableOutOfBounds);

    // Invalid Metal binding slot (reserved vertex buffer slot 0) -> InvalidRemapTable.
    memcpy(mutated, wire, sizeof(wire));
    WriteLe32(mutated + 520u + 16u, 0u);
    ResealBundleChecksum(mutated, sizeof(mutated));
    CHECK(InspectShaderPackageSummary(Span<const uint8_t>(mutated, sizeof(mutated))).integrity ==
          ShaderPackageIntegrityStatus::InvalidRemapTable);

    // Duplicate stage variant key -> InvalidEntry.
    memcpy(mutated, wire, sizeof(wire));
    memcpy(mutated + 88u + 128u, mutated + 88u, 32u);
    ResealBundleChecksum(mutated, sizeof(mutated));
    CHECK(InspectShaderPackageSummary(Span<const uint8_t>(mutated, sizeof(mutated))).integrity ==
          ShaderPackageIntegrityStatus::InvalidEntry);

    return true;
}

// ---------------------------------------------------------------------------
// PipelineCache Hitch & Warm-Hit Telemetry Tests Across Device Generations
// ---------------------------------------------------------------------------

struct SyntheticClockState {
    double currentUs = 1000.0;
    double stepOnNextCallUs = 0.0;
    uint32_t callCount = 0u;
    bool advanceOnSecondCall = false;
    bool expectingSecond = false;
};

SyntheticClockState gClock{};

double SyntheticNowUs() noexcept {
    ++gClock.callCount;
    if (gClock.advanceOnSecondCall) {
        if (!gClock.expectingSecond) {
            gClock.expectingSecond = true;
            return gClock.currentUs;
        }
        gClock.expectingSecond = false;
        gClock.currentUs += gClock.stepOnNextCallUs;
        return gClock.currentUs;
    }
    return gClock.currentUs;
}

class EpochControlDevice final : public rhi::DeviceBase {
public:
    explicit EpochControlDevice(AllocatorContext allocator) noexcept
        : DeviceBase(allocator, rhi::DeviceCaps{rhi::BackendType::Null}, rhi::DeviceDesc{rhi::BackendType::Null}) {}

    bool AdvanceGeneration() noexcept {
        return ResetResourceTablesForNewEpoch(AllocateNextDeviceEpoch());
    }
};

struct LeaseState {
    uint32_t liveIdMask = 0u;
};

bool CheckLeaseLive(void* ctx, render::PipelineLeaseTag lease, rhi::u32) noexcept {
    const auto* st = static_cast<const LeaseState*>(ctx);
    return st != nullptr && lease.id > 0u && lease.id < 32u && ((st->liveIdMask & (1u << lease.id)) != 0u);
}

struct PipelineFixture {
    rhi::ShaderModuleHandle vs{};
    rhi::ShaderModuleHandle fs{};
    rhi::PipelineLayoutHandle layout{};
    rhi::VertexBufferLayout vb{};
    rhi::VertexAttribute attr{};
    rhi::ColorTargetState color{};

    bool Init(rhi::IDevice& dev, const char* tag) noexcept {
        const auto vsRes = dev.CreateShaderModule(
                rhi::ShaderModuleDesc{StringView(tag), rhi::ShaderStage::Vertex, StringView("main"), StringView("vs")});
        const auto fsRes = dev.CreateShaderModule(
                rhi::ShaderModuleDesc{StringView(tag), rhi::ShaderStage::Fragment, StringView("main"), StringView("fs")});
        rhi::PipelineLayoutDesc layoutDesc{};
        const auto layoutRes = dev.CreatePipelineLayout(layoutDesc);
        if (vsRes.IsErr() || fsRes.IsErr() || layoutRes.IsErr()) {
            return false;
        }
        vs = vsRes.Value();
        fs = fsRes.Value();
        layout = layoutRes.Value();
        vb.slot = 0u;
        vb.stride = 16u;
        attr.location = 0u;
        attr.bufferSlot = 0u;
        attr.format = rhi::VertexFormat::Float32x4;
        attr.offset = 0u;
        color.format = rhi::Format::RGBA8Unorm;
        return true;
    }

    rhi::RenderPipelineDesc MakeDesc(const char* label, rhi::ColorTargetState& targetOut, bool blendEnabled) const noexcept {
        targetOut = color;
        targetOut.blend.enabled = blendEnabled;
        rhi::RenderPipelineDesc d{};
        d.label = StringView(label);
        d.layout = layout;
        d.vertexShader = vs;
        d.fragmentShader = fs;
        d.vertexLayout.buffers = Span<const rhi::VertexBufferLayout>(&vb, 1u);
        d.vertexLayout.attributes = Span<const rhi::VertexAttribute>(&attr, 1u);
        d.colorTargets = Span<const rhi::ColorTargetState>(&targetOut, 1u);
        return d;
    }
};

bool ApproxEqual(double a, double b) noexcept {
    return fabs(a - b) < 1e-6;
}

bool TestPipelineCacheTelemetry(HeapAllocator& heap) noexcept {
    const AllocatorContext alloc = heap.Context();
    auto dev = MakeUnique<EpochControlDevice>(alloc, alloc);
    CHECK(dev.Get() != nullptr && dev->IsInitialized());

    render::PipelineCache cache;
    CHECK(cache.Initialize(alloc, *dev).IsOk());

    LeaseState leaseState{};
    leaseState.liveIdMask = (1u << 1u) | (1u << 2u) | (1u << 3u);
    cache.SetLeaseValidator(render::PipelineLeaseValidator{&leaseState, &CheckLeaseLive});

    // 1. Idle state: zero overhead, all counters zero, no clock calls.
    gClock = SyntheticClockState{};
    gClock.advanceOnSecondCall = true;
    {
        const render::PipelineCacheTelemetry t0 = cache.Telemetry();
        CHECK(t0.totalLookups == 0u && t0.cacheHits == 0u && t0.prewarmHits == 0u);
        CHECK(t0.prewarmCompiles == 0u && t0.coldRuntimeCompiles == 0u);
        CHECK(t0.deviceGenerationInvalidations == 0u && t0.evictions == 0u);
        CHECK(ApproxEqual(t0.maxSingleCompileUs, 0.0) && ApproxEqual(t0.maxColdRuntimeCompileUs, 0.0));
        CHECK(!t0.HasRuntimeHitch() && ApproxEqual(t0.HitRate(), 0.0));
        CHECK(gClock.callCount == 0u);
    }

    PipelineFixture fx1{};
    CHECK(fx1.Init(*dev, "gen1"));
    rhi::ColorTargetState ctA{};
    rhi::ColorTargetState ctB{};
    rhi::ColorTargetState ctC{};
    rhi::ColorTargetState ctD{};
    const rhi::RenderPipelineDesc descA = fx1.MakeDesc("psoA", ctA, false);
    const rhi::RenderPipelineDesc descB = fx1.MakeDesc("psoB", ctB, true);
    rhi::RenderPipelineDesc descC = fx1.MakeDesc("psoC", ctC, false);
    descC.depthStencil.format = rhi::Format::D32Float;
    descC.depthStencil.depthWriteEnabled = true;
    rhi::RenderPipelineDesc descD = fx1.MakeDesc("psoD", ctD, true);
    descD.depthStencil.format = rhi::Format::D32Float;
    descD.depthStencil.depthWriteEnabled = true;

    const render::PipelineLeaseTag lease1{1u, 1u};
    const render::PipelineLeaseTag lease2{2u, 1u};
    const render::PipelineLeaseTag lease3{3u, 1u};

    // 2. Prewarm psoA (450 us) and psoB (1200 us): zero runtime hitches!
    gClock.stepOnNextCallUs = 450.0;
    const auto pwA = cache.Prewarm(render::ShaderDomain::Canvas2D, descA, lease1, &SyntheticNowUs);
    CHECK(pwA.IsOk() && !pwA.Value().fromCache && ApproxEqual(pwA.Value().createUs, 450.0));

    gClock.stepOnNextCallUs = 1200.0;
    const auto pwB = cache.Prewarm(render::ShaderDomain::Canvas2D, descB, lease1, &SyntheticNowUs);
    CHECK(pwB.IsOk() && !pwB.Value().fromCache && ApproxEqual(pwB.Value().createUs, 1200.0));

    {
        const render::PipelineCacheTelemetry t = cache.Telemetry();
        CHECK(t.totalLookups == 2u && t.cacheHits == 0u && t.prewarmHits == 0u);
        CHECK(t.prewarmCompiles == 2u && t.coldRuntimeCompiles == 0u && !t.HasRuntimeHitch());
        CHECK(ApproxEqual(t.maxSingleCompileUs, 1200.0) && ApproxEqual(t.maxColdRuntimeCompileUs, 0.0));
    }

    // 3. Runtime hits on prewarmed entries: warm hits avoid hitches and perform zero allocations & zero clock calls!
    const size_t blocksBeforeHits = heap.ActiveCount();
    const size_t bytesBeforeHits = heap.ActiveBytes();
    const uint32_t clockBeforeHits = gClock.callCount;
    const auto hitA1 = cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, descA, lease1, &SyntheticNowUs);
    const auto hitA2 = cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, descA, lease1, &SyntheticNowUs);
    const auto hitB1 = cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, descB, lease1, &SyntheticNowUs);
    CHECK(hitA1.IsOk() && hitA1.Value().fromCache && hitA1.Value().handle == pwA.Value().handle);
    CHECK(hitA2.IsOk() && hitA2.Value().fromCache && hitA2.Value().handle == pwA.Value().handle);
    CHECK(hitB1.IsOk() && hitB1.Value().fromCache && hitB1.Value().handle == pwB.Value().handle);
    CHECK(heap.ActiveCount() == blocksBeforeHits && heap.ActiveBytes() == bytesBeforeHits);
    CHECK(gClock.callCount == clockBeforeHits); // Zero timer calls on cache hits!

    {
        const render::PipelineCacheTelemetry t = cache.Telemetry();
        CHECK(t.totalLookups == 5u && t.cacheHits == 3u && t.prewarmHits == 3u);
        CHECK(t.prewarmCompiles == 2u && t.coldRuntimeCompiles == 0u && !t.HasRuntimeHitch());
        CHECK(ApproxEqual(t.HitRate(), 3.0 / 5.0));
    }

    // 4. Cold runtime compile on un-prewarmed psoC (850 us) -> hitch detected!
    gClock.stepOnNextCallUs = 850.0;
    const auto coldC = cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, descC, lease2, &SyntheticNowUs);
    CHECK(coldC.IsOk() && !coldC.Value().fromCache && ApproxEqual(coldC.Value().createUs, 850.0));
    {
        const render::PipelineCacheTelemetry t = cache.Telemetry();
        CHECK(t.totalLookups == 6u && t.cacheHits == 3u && t.prewarmHits == 3u);
        CHECK(t.prewarmCompiles == 2u && t.coldRuntimeCompiles == 1u && t.HasRuntimeHitch());
        CHECK(ApproxEqual(t.maxSingleCompileUs, 1200.0));
        CHECK(ApproxEqual(t.maxColdRuntimeCompileUs, 850.0));
    }

    // Subsequent hits on cold-compiled psoC increment cacheHits but NOT prewarmHits.
    const auto hitC1 = cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, descC, lease2, &SyntheticNowUs);
    const auto hitC2 = cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, descC, lease2, &SyntheticNowUs);
    CHECK(hitC1.IsOk() && hitC1.Value().fromCache && hitC2.IsOk() && hitC2.Value().fromCache);
    {
        const render::PipelineCacheTelemetry t = cache.Telemetry();
        CHECK(t.totalLookups == 8u && t.cacheHits == 5u && t.prewarmHits == 3u && t.coldRuntimeCompiles == 1u);
    }

    // Worse cold runtime compile on psoD (2400 us) updates both maxSingleCompileUs and maxColdRuntimeCompileUs.
    gClock.stepOnNextCallUs = 2400.0;
    const auto coldD = cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, descD, lease2, &SyntheticNowUs);
    CHECK(coldD.IsOk() && !coldD.Value().fromCache);
    {
        const render::PipelineCacheTelemetry t = cache.Telemetry();
        CHECK(t.totalLookups == 9u && t.coldRuntimeCompiles == 2u);
        CHECK(ApproxEqual(t.maxSingleCompileUs, 2400.0) && ApproxEqual(t.maxColdRuntimeCompileUs, 2400.0));
    }

    // 5. Explicit ResetTelemetry() zeros counters without evicting cached PSOs or losing prewarmed tag.
    const rhi::u64 legacyHitsBeforeReset = cache.Hits();
    const rhi::u64 legacyMissesBeforeReset = cache.Misses();
    cache.ResetTelemetry();
    {
        const render::PipelineCacheTelemetry t = cache.Telemetry();
        CHECK(t.totalLookups == 0u && t.cacheHits == 0u && t.prewarmHits == 0u);
        CHECK(t.prewarmCompiles == 0u && t.coldRuntimeCompiles == 0u);
        CHECK(t.deviceGenerationInvalidations == 0u && t.evictions == 0u);
        CHECK(ApproxEqual(t.maxSingleCompileUs, 0.0) && ApproxEqual(t.maxColdRuntimeCompileUs, 0.0));
        CHECK(!t.HasRuntimeHitch());
        CHECK(cache.Size() == 4u);
        CHECK(cache.Hits() == legacyHitsBeforeReset && cache.Misses() == legacyMissesBeforeReset);
    }

    // After ResetTelemetry, hitting prewarmed psoA still records prewarmHits, while psoC only records cacheHits.
    CHECK(cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, descA, lease1).IsOk());
    CHECK(cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, descC, lease2).IsOk());
    {
        const render::PipelineCacheTelemetry t = cache.Telemetry();
        CHECK(t.totalLookups == 2u && t.cacheHits == 2u && t.prewarmHits == 1u && t.coldRuntimeCompiles == 0u);
    }

    // 6. Explicit lease invalidation evictions.
    const size_t evictedLease1 = cache.InvalidateLease(lease1, true);
    CHECK(evictedLease1 == 2u && cache.Size() == 2u);
    CHECK(cache.Telemetry().evictions == 2u);

    // Passive expired lease eviction during lookup scan (revoke lease2, look up descC under lease3).
    leaseState.liveIdMask &= ~(1u << 2u);
    gClock.stepOnNextCallUs = 300.0;
    const auto recompiledC = cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, descC, lease3, &SyntheticNowUs);
    CHECK(recompiledC.IsOk() && !recompiledC.Value().fromCache);
    {
        const render::PipelineCacheTelemetry t = cache.Telemetry();
        CHECK(t.evictions == 3u); // 2 from InvalidateLease + 1 passive eviction of expired lease2 descC
        CHECK(t.coldRuntimeCompiles == 1u && ApproxEqual(t.maxColdRuntimeCompileUs, 300.0));
        CHECK(cache.Size() == 2u); // expired lease2 descD + new lease3 descC
    }

    // 7. Device generation advance (Epoch 1 -> Epoch 2): clears 2 entries and increments deviceGenerationInvalidations.
    CHECK(dev->AdvanceGeneration());
    PipelineFixture fx2{};
    CHECK(fx2.Init(*dev, "gen2"));
    rhi::ColorTargetState ctG2{};
    const rhi::RenderPipelineDesc descG2 = fx2.MakeDesc("psoG2", ctG2, false);

    gClock.stepOnNextCallUs = 600.0;
    const auto pwG2 = cache.Prewarm(render::ShaderDomain::Canvas2D, descG2, lease3, &SyntheticNowUs);
    CHECK(pwG2.IsOk() && !pwG2.Value().fromCache);
    {
        const render::PipelineCacheTelemetry t = cache.Telemetry();
        CHECK(t.deviceGenerationInvalidations == 1u);
        CHECK(t.evictions == 5u); // 3 prior + 2 cleared on epoch 1 -> 2
        CHECK(t.prewarmCompiles == 1u && t.coldRuntimeCompiles == 1u);
        CHECK(ApproxEqual(t.maxSingleCompileUs, 600.0) && ApproxEqual(t.maxColdRuntimeCompileUs, 300.0));
        CHECK(cache.DeviceEpoch() == dev->GetEpoch());
    }

    // Warm hit in Gen 2.
    const auto hitG2 = cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, descG2, lease3, &SyntheticNowUs);
    CHECK(hitG2.IsOk() && hitG2.Value().fromCache && hitG2.Value().handle == pwG2.Value().handle);
    CHECK(cache.Telemetry().prewarmHits == 2u);

    // 8. Second device generation advance (Epoch 2 -> Epoch 3): clears 1 entry + cold runtime hitch (3100 us).
    CHECK(dev->AdvanceGeneration());
    PipelineFixture fx3{};
    CHECK(fx3.Init(*dev, "gen3"));
    rhi::ColorTargetState ctG3{};
    const rhi::RenderPipelineDesc descG3 = fx3.MakeDesc("psoG3", ctG3, false);

    gClock.stepOnNextCallUs = 3100.0;
    const auto coldG3 = cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, descG3, lease3, &SyntheticNowUs);
    CHECK(coldG3.IsOk() && !coldG3.Value().fromCache);
    {
        const render::PipelineCacheTelemetry t = cache.Telemetry();
        CHECK(t.deviceGenerationInvalidations == 2u);
        CHECK(t.evictions == 6u); // 5 prior + 1 cleared on epoch 2 -> 3
        CHECK(t.coldRuntimeCompiles == 2u && t.HasRuntimeHitch());
        CHECK(ApproxEqual(t.maxSingleCompileUs, 3100.0));
        CHECK(ApproxEqual(t.maxColdRuntimeCompileUs, 3100.0));
    }

    // 9. Stale dependency eviction: destroy FS shader while entry stays cached, then re-acquire with fresh FS.
    const auto fs3b = dev->CreateShaderModule(
            rhi::ShaderModuleDesc{StringView("gen3b"), rhi::ShaderStage::Fragment, StringView("main"), StringView("fs")});
    CHECK(fs3b.IsOk());
    // Destroy pipeline handle directly on device so cache entry becomes stale.
    CHECK(dev->DestroyRenderPipeline(coldG3.Value().handle).IsOk());
    gClock.stepOnNextCallUs = 150.0;
    const auto rebuiltG3 = cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, descG3, lease3, &SyntheticNowUs);
    CHECK(rebuiltG3.IsOk() && !rebuiltG3.Value().fromCache && rebuiltG3.Value().handle != coldG3.Value().handle);
    CHECK(cache.Telemetry().evictions == 7u);
    CHECK(cache.Telemetry().coldRuntimeCompiles == 3u);

    // 10. DestroyAllPipelines() preserves telemetry counters for post-teardown inspection.
    const render::PipelineCacheTelemetry beforeTeardown = cache.Telemetry();
    cache.DestroyAllPipelines();
    CHECK(cache.Size() == 0u);
    const render::PipelineCacheTelemetry afterTeardown = cache.Telemetry();
    CHECK(afterTeardown.totalLookups == beforeTeardown.totalLookups &&
          afterTeardown.cacheHits == beforeTeardown.cacheHits &&
          afterTeardown.deviceGenerationInvalidations == beforeTeardown.deviceGenerationInvalidations &&
          afterTeardown.evictions == beforeTeardown.evictions &&
          ApproxEqual(afterTeardown.maxSingleCompileUs, beforeTeardown.maxSingleCompileUs));

    return true;
}

} // namespace

int main() {
    HeapAllocator heap;
    if (!TestInspectNvshV1Valid(heap.Context()) || heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u) {
        fprintf(stderr, "FAIL TestInspectNvshV1Valid (leaks: count=%zu bytes=%zu)\n", heap.ActiveCount(),
                heap.ActiveBytes());
        return 1;
    }
    if (!TestInspectNvshV1FailClosed(heap.Context()) || heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u) {
        fprintf(stderr, "FAIL TestInspectNvshV1FailClosed (leaks: count=%zu bytes=%zu)\n", heap.ActiveCount(),
                heap.ActiveBytes());
        return 1;
    }
    if (!TestInspectNvshV2Metal(heap.Context()) || heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u) {
        fprintf(stderr, "FAIL TestInspectNvshV2Metal (leaks: count=%zu bytes=%zu)\n", heap.ActiveCount(),
                heap.ActiveBytes());
        return 1;
    }
    if (!TestPipelineCacheTelemetry(heap) || heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u) {
        fprintf(stderr, "FAIL TestPipelineCacheTelemetry (leaks: count=%zu bytes=%zu)\n", heap.ActiveCount(),
                heap.ActiveBytes());
        return 1;
    }
    printf("PASS W11 C08 shader package inspector (NVSH v1/v2 valid + fail-closed) & pipeline cache hitch telemetry (0 leaks)\n");
    return 0;
}
