#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <utility>

#include "backends/null/null_device.hpp"
#include "foundation.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "shader/shader.hpp"
#include "text/string.hpp"
#include "text/string_view.hpp"

namespace {

using namespace nova;
using namespace nova::shader;

struct TestCtx {
    uint64_t checks = 0;
    uint64_t failures = 0;
};

TestCtx g_ctx{};

#define CHECK(expr)                                                               \
    do {                                                                          \
        ++g_ctx.checks;                                                           \
        if (!(expr)) {                                                            \
            ++g_ctx.failures;                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);       \
        }                                                                         \
    } while (0)

// Deterministic canonical JSON digest helper (returns 64-char lowercase hex String).
[[nodiscard]] String Sha256Hex(AllocatorContext alloc, StringView text) noexcept {
    const Digest32 d = ComputeSha256(text.Data(), text.Size());
    char hex[65]{};
    FormatDigestHex(d, hex);
    String out(alloc);
    (void)out.TryAssign(StringView(hex, 64u));
    return out;
}

[[nodiscard]] Digest32 Sha256Bytes(Span<const uint8_t> bytes) noexcept {
    return ComputeSha256(bytes.Data(), bytes.Size());
}

[[nodiscard]] String BytesHex(AllocatorContext alloc, const Digest32& d) noexcept {
    char hex[65]{};
    FormatDigestHex(d, hex);
    String out(alloc);
    (void)out.TryAssign(StringView(hex, 64u));
    return out;
}

[[nodiscard]] String Join(AllocatorContext alloc, Span<const StringView> parts) noexcept {
    String out(alloc);
    for (size_t i = 0; i < parts.Size(); ++i) {
        (void)out.TryAppend(parts[i]);
    }
    return out;
}

[[nodiscard]] String Concat(AllocatorContext alloc, StringView a, StringView b) noexcept {
    const StringView parts[2] = {a, b};
    return Join(alloc, Span<const StringView>(parts, 2u));
}

// Minimal valid SPIR-V 1.3 binary (5 words = 20 bytes, magic + v1.3 + gen + bound=4 + schema=0).
void MakeMinimalSpirv13(Array<uint8_t>& out, uint32_t boundVal) noexcept {
    out.Clear();
    const uint32_t words[5] = {0x07230203u, 0x00010300u, 0u, boundVal, 0u};
    (void)out.Reserve(sizeof(words));
    const uint8_t* raw = reinterpret_cast<const uint8_t*>(words);
    for (size_t i = 0; i < sizeof(words); ++i) {
        (void)out.TryPushBack(raw[i]);
    }
}

// Minimal valid signed-header DXBC container carrying a valid DXIL program for stage (VS=1, PS=0, CS=5).
void MakeMinimalDxil(Array<uint8_t>& out, rhi::ShaderStage stage, uint32_t tagByte) noexcept {
    out.Clear();
    const uint32_t partCount = 1u;
    const uint32_t partOffset = 36u;
    const uint32_t dxilProgBytes = 28u; // 7 uint32 words
    const uint32_t totalBytes = 36u + 8u + dxilProgBytes;
    (void)out.Reserve(totalBytes);
    for (uint32_t i = 0; i < totalBytes; ++i) (void)out.TryPushBack(0u);
    uint8_t* p = out.Data();
    auto put32 = [&](size_t off, uint32_t v) noexcept {
        p[off + 0u] = static_cast<uint8_t>(v & 0xffu);
        p[off + 1u] = static_cast<uint8_t>((v >> 8u) & 0xffu);
        p[off + 2u] = static_cast<uint8_t>((v >> 16u) & 0xffu);
        p[off + 3u] = static_cast<uint8_t>((v >> 24u) & 0xffu);
    };
    put32(0u, kDxbcMagic);
    p[4u] = static_cast<uint8_t>(0xA5u ^ (tagByte & 0xFFu)); // non-zero signature digest
    put32(20u, 1u); // dxbcVersion = 1
    put32(24u, totalBytes);
    put32(28u, partCount);
    put32(32u, partOffset);
    put32(36u, 0x4C495844u); // "DXIL"
    put32(40u, dxilProgBytes);
    const uint32_t kind = stage == rhi::ShaderStage::Vertex ? 1u : (stage == rhi::ShaderStage::Fragment ? 0u : 5u);
    const uint32_t profile = (kind << 16u) | 0x0060u; // SM 6.0
    put32(44u, profile);
    put32(48u, dxilProgBytes / 4u);
    put32(52u, 0x4C495844u);
    put32(56u, 0x00000100u); // dxil major=1
    put32(60u, 16u);         // bitcodeOffset = 16
    put32(64u, 4u);          // bitcodeSize = 4
    put32(68u, 0xDEC04342u); // LLVM bitcode wrapper magic
}

// Helper to build canonical JSON stage/program/pipeline/compute records deterministically.
struct StageBuildResult {
    String variantKey;
    String json;
    Digest32 payloadSha{};
    Digest32 layoutSha{};
    Digest32 reflSha{};
    String shaderId;
    String entryPoint;
    rhi::ShaderStage stage = rhi::ShaderStage::Vertex;
    ShaderSurfaceKind orientation = ShaderSurfaceKind::Direct;
};

struct StageSpec {
    uint32_t schemaVersion = 3u;
    StringView target;
    StringView backend;
    uint32_t nvshVersion = 1u;
    rhi::ShaderStage stage = rhi::ShaderStage::Vertex;
    StringView entryPoint;
    ShaderSurfaceKind orientation = ShaderSurfaceKind::Direct;
    StringView bundlePath;
    StringView shaderId;
    StringView sourcePath;
    StringView sourceEntry;
    StringView definesJson;  // e.g. "[]" or "[[\"NOVA_TEXTURE_SLOTS\",\"1\"]]"
    StringView inputsJson;   // e.g. "[]"
    StringView resourcesJson;
    StringView blocksJson;
    StringView pairsJson;
    StringView metalBindingsJson;
    Span<const uint8_t> payload;
};

[[nodiscard]] StageBuildResult BuildStageJson(AllocatorContext alloc, const StageSpec& s) noexcept {
    StageBuildResult r{};
    r.stage = s.stage;
    r.orientation = s.orientation;
    r.payloadSha = Sha256Bytes(s.payload);
    r.shaderId = String(alloc);
    r.entryPoint = String(alloc);
    (void)r.shaderId.TryAssign(s.shaderId);
    (void)r.entryPoint.TryAssign(s.entryPoint);

    const StringView layoutParts[] = {
        StringView("{\"inputs\":"), s.inputsJson, StringView(",\"resources\":"), s.resourcesJson, StringView("}")
    };
    const String layoutJson = Join(alloc, Span<const StringView>(layoutParts, 5u));
    r.layoutSha = ComputeSha256(layoutJson.View().Data(), layoutJson.View().Size());

    const StringView reflParts[] = {
        StringView("{\"blocks\":"), s.blocksJson,
        StringView(",\"layout\":"), layoutJson.View(),
        StringView(",\"metalBindings\":"), s.metalBindingsJson,
        StringView(",\"pairs\":"), s.pairsJson, StringView("}")
    };
    const String reflJson = Join(alloc, Span<const StringView>(reflParts, 9u));
    r.reflSha = ComputeSha256(reflJson.View().Data(), reflJson.View().Size());

    const String srcDigest = Sha256Hex(alloc, s.sourcePath);
    const String toolDigest = Sha256Hex(alloc, StringView("nova-slang-2026"));
    const StringView reqParts[] = {
        StringView("{\"defines\":"), s.definesJson,
        StringView(",\"dependencies\":[],\"options\":[[\"slang\",[\"-O2\"]]],\"shaderId\":\""), s.shaderId,
        StringView("\",\"source\":[\""), s.sourcePath, StringView("\",\""), srcDigest.View(),
        StringView("\"],\"sourceEntry\":\""), s.sourceEntry,
        StringView("\",\"tools\":[[\"slang\",\"2026.24\",\""), toolDigest.View(), StringView("\"]]}")
    };
    const String reqJson = Join(alloc, Span<const StringView>(reqParts, 13u));

    const char* stageName = s.stage == rhi::ShaderStage::Vertex ? "vertex"
                          : (s.stage == rhi::ShaderStage::Fragment ? "fragment" : "compute");
    const char* orientName = s.orientation == ShaderSurfaceKind::OffscreenFbo ? "OffscreenFbo" : "Direct";
    char verBuf[16]{};
    (void)snprintf(verBuf, sizeof(verBuf), "%u", static_cast<unsigned>(s.schemaVersion));
    char nvshBuf[16]{};
    (void)snprintf(nvshBuf, sizeof(nvshBuf), "%u", static_cast<unsigned>(s.nvshVersion));

    const String layoutHex = BytesHex(alloc, r.layoutSha);
    const String reflHex = BytesHex(alloc, r.reflSha);
    const String payHex = BytesHex(alloc, r.payloadSha);

    const StringView vkParts[] = {
        StringView("[\"stage\","), StringView(verBuf), StringView(",\""), s.target, StringView("\",\""), s.backend,
        StringView("\","), StringView(nvshBuf), StringView(",\""), StringView(stageName), StringView("\",\""),
        s.entryPoint, StringView("\",\""), StringView(orientName), StringView("\","), reqJson.View(),
        StringView(",\""), layoutHex.View(), StringView("\"]")
    };
    const String vkInput = Join(alloc, Span<const StringView>(vkParts, 19u));
    r.variantKey = Sha256Hex(alloc, vkInput.View());

    const StringView stParts[] = {
        StringView("{\"bundlePath\":\""), s.bundlePath,
        StringView("\",\"entryPoint\":\""), s.entryPoint,
        StringView("\",\"layoutSha256\":\""), layoutHex.View(),
        StringView("\",\"nvshVersion\":"), StringView(nvshBuf),
        StringView(",\"outputOrientation\":\""), StringView(orientName),
        StringView("\",\"payloadSha256\":\""), payHex.View(),
        StringView("\",\"reflection\":"), reflJson.View(),
        StringView(",\"reflectionSha256\":\""), reflHex.View(),
        StringView("\",\"request\":"), reqJson.View(),
        StringView(",\"stage\":\""), StringView(stageName),
        StringView("\",\"variantKey\":\""), r.variantKey.View(), StringView("\"}")
    };
    r.json = Join(alloc, Span<const StringView>(stParts, 23u));
    return r;
}

struct ProgramBuildResult {
    String programKey;
    String json;
};

[[nodiscard]] ProgramBuildResult BuildProgramJson(AllocatorContext alloc,
                                                  uint32_t schemaVersion,
                                                  StringView target,
                                                  StringView backend,
                                                  const StageBuildResult& vs,
                                                  const StageBuildResult& fs,
                                                  StringView inputsJson,
                                                  StringView matLayoutJson,
                                                  StringView mappingJson) noexcept {
    ProgramBuildResult out{};
    const String mapHex = Sha256Hex(alloc, mappingJson);
    const String vsPay = BytesHex(alloc, vs.payloadSha);
    const String fsPay = BytesHex(alloc, fs.payloadSha);
    const String vsRefl = BytesHex(alloc, vs.reflSha);
    const String fsRefl = BytesHex(alloc, fs.reflSha);
    char verBuf[16]{};
    (void)snprintf(verBuf, sizeof(verBuf), "%u", static_cast<unsigned>(schemaVersion));

    const StringView pkParts[] = {
        StringView("[\"program\","), StringView(verBuf), StringView(",\""), target, StringView("\",\""), backend,
        StringView("\",\""), vs.variantKey.View(), StringView("\",\""), fs.variantKey.View(),
        StringView("\",\""), vsPay.View(), StringView("\",\""), fsPay.View(),
        StringView("\",\""), vsRefl.View(), StringView("\",\""), fsRefl.View(),
        StringView("\","), inputsJson, StringView(","), matLayoutJson,
        StringView(",\""), mapHex.View(), StringView("\",[]]")
    };
    const String pkInput = Join(alloc, Span<const StringView>(pkParts, 25u));
    out.programKey = Sha256Hex(alloc, pkInput.View());

    const StringView progParts[] = {
        StringView("{\"fs\":\""), fs.variantKey.View(),
        StringView("\",\"inputs\":"), inputsJson,
        StringView(",\"linkOptions\":[],\"mapping\":"), mappingJson,
        StringView(",\"mappingSha256\":\""), mapHex.View(),
        StringView("\",\"materialLayout\":"), matLayoutJson,
        StringView(",\"programKey\":\""), out.programKey.View(),
        StringView("\",\"vs\":\""), vs.variantKey.View(), StringView("\"}")
    };
    out.json = Join(alloc, Span<const StringView>(progParts, 15u));
    return out;
}

struct PipelineBuildResult {
    String pipelineKey;
    String json;
};

[[nodiscard]] PipelineBuildResult BuildPipelineJson(AllocatorContext alloc,
                                                    uint32_t schemaVersion,
                                                    StringView programKey,
                                                    StringView vertexAttrsJson,
                                                    StringView vertexBufsJson,
                                                    StringView depthStencilJson,
                                                    StringView colorTargetsJson) noexcept {
    PipelineBuildResult out{};
    char verBuf[16]{};
    (void)snprintf(verBuf, sizeof(verBuf), "%u", static_cast<unsigned>(schemaVersion));
    const StringView primJson = StringView("[\"TriangleList\",\"None\",\"CounterClockwise\"]");

    const StringView keyParts[] = {
        StringView("[\"graphics\","), StringView(verBuf), StringView(",\""), programKey,
        StringView("\",{\"attributes\":"), vertexAttrsJson,
        StringView(",\"buffers\":"), vertexBufsJson,
        StringView("},"), primJson, StringView(","), depthStencilJson,
        StringView(","), colorTargetsJson, StringView(",1]")
    };
    const String keyInput = Join(alloc, Span<const StringView>(keyParts, 15u));
    out.pipelineKey = Sha256Hex(alloc, keyInput.View());

    const StringView pipeParts[] = {
        StringView("{\"colorTargets\":"), colorTargetsJson,
        StringView(",\"depthStencil\":"), depthStencilJson,
        StringView(",\"pipelineKey\":\""), out.pipelineKey.View(),
        StringView("\",\"primitive\":"), primJson,
        StringView(",\"programKey\":\""), programKey,
        StringView("\",\"sampleCount\":1,\"vertexLayout\":{\"attributes\":"), vertexAttrsJson,
        StringView(",\"buffers\":"), vertexBufsJson, StringView("}}")
    };
    out.json = Join(alloc, Span<const StringView>(pipeParts, 15u));
    return out;
}

struct ComputePipeBuildResult {
    String computePipelineKey;
    String outputLayoutSha;
    String json;
};

[[nodiscard]] ComputePipeBuildResult BuildComputePipelineJson(AllocatorContext alloc,
                                                              uint32_t schemaVersion,
                                                              StringView target,
                                                              StringView backend,
                                                              const StageBuildResult& cs,
                                                              StringView wgJson,
                                                              StringView sharedMemJson,
                                                              StringView capsJson,
                                                              StringView layoutJson,
                                                              StringView mappingJson,
                                                              StringView writableResourcesJson,
                                                              StringView overrideOutputSha = {}) noexcept {
    ComputePipeBuildResult out{};
    const String mapHex = Sha256Hex(alloc, mappingJson);
    out.outputLayoutSha = overrideOutputSha.IsEmpty() ? Sha256Hex(alloc, writableResourcesJson) : String(alloc);
    if (!overrideOutputSha.IsEmpty()) (void)out.outputLayoutSha.TryAssign(overrideOutputSha);
    const String csPay = BytesHex(alloc, cs.payloadSha);
    const String csRefl = BytesHex(alloc, cs.reflSha);
    char verBuf[16]{};
    (void)snprintf(verBuf, sizeof(verBuf), "%u", static_cast<unsigned>(schemaVersion));

    const StringView keyParts[] = {
        StringView("[\"compute\","), StringView(verBuf), StringView(",\""), target, StringView("\",\""), backend,
        StringView("\",\""), cs.variantKey.View(), StringView("\",\""), csPay.View(), StringView("\",\""), csRefl.View(),
        StringView("\","), wgJson, StringView(","), sharedMemJson, StringView(","), capsJson,
        StringView(","), layoutJson, StringView(",\""), mapHex.View(), StringView("\",\""), out.outputLayoutSha.View(),
        StringView("\"]")
    };
    const String keyInput = Join(alloc, Span<const StringView>(keyParts, 25u));
    out.computePipelineKey = Sha256Hex(alloc, keyInput.View());

    const StringView cpParts[] = {
        StringView("{\"computePipelineKey\":\""), out.computePipelineKey.View(),
        StringView("\",\"cs\":\""), cs.variantKey.View(),
        StringView("\",\"layout\":"), layoutJson,
        StringView(",\"mapping\":"), mappingJson,
        StringView(",\"mappingSha256\":\""), mapHex.View(),
        StringView("\",\"outputLayoutSha256\":\""), out.outputLayoutSha.View(),
        StringView("\",\"requiredCapabilities\":"), capsJson,
        StringView(",\"sharedMemoryBytes\":"), sharedMemJson,
        StringView(",\"workgroupSize\":"), wgJson, StringView("}")
    };
    out.json = Join(alloc, Span<const StringView>(cpParts, 19u));
    return out;
}

struct KeyJsonPair {
    String key;
    String json;
};

[[nodiscard]] bool StringViewLess(StringView a, StringView b) noexcept {
    const size_t minLen = a.Size() < b.Size() ? a.Size() : b.Size();
    if (minLen > 0) {
        const int cmp = ::memcmp(a.Data(), b.Data(), minLen);
        if (cmp != 0) return cmp < 0;
    }
    return a.Size() < b.Size();
}

void SortPairs(Array<KeyJsonPair>& items) noexcept {
    for (size_t i = 1; i < items.Size(); ++i) {
        for (size_t j = i; j > 0; --j) {
            if (StringViewLess(items[j].key.View(), items[j - 1u].key.View())) {
                KeyJsonPair tmp = std::move(items.Data()[j]);
                items.Data()[j] = std::move(items.Data()[j - 1u]);
                items.Data()[j - 1u] = std::move(tmp);
            } else {
                break;
            }
        }
    }
}

void SortStrings(Array<String>& items) noexcept {
    for (size_t i = 1; i < items.Size(); ++i) {
        for (size_t j = i; j > 0; --j) {
            if (StringViewLess(items[j].View(), items[j - 1u].View())) {
                String tmp = std::move(items.Data()[j]);
                items.Data()[j] = std::move(items.Data()[j - 1u]);
                items.Data()[j - 1u] = std::move(tmp);
            } else {
                break;
            }
        }
    }
}

[[nodiscard]] String JoinJsonArray(AllocatorContext alloc, const Array<KeyJsonPair>& items) noexcept {
    String out(alloc);
    (void)out.TryAssign(StringView("["));
    for (size_t i = 0; i < items.Size(); ++i) {
        if (i > 0) (void)out.TryAppend(StringView(","));
        (void)out.TryAppend(items[i].json.View());
    }
    (void)out.TryAppend(StringView("]"));
    return out;
}

[[nodiscard]] String JoinStringJsonArray(AllocatorContext alloc, const Array<String>& items) noexcept {
    String out(alloc);
    (void)out.TryAssign(StringView("["));
    for (size_t i = 0; i < items.Size(); ++i) {
        if (i > 0) (void)out.TryAppend(StringView(","));
        (void)out.TryAppend(StringView("\""));
        (void)out.TryAppend(items[i].View());
        (void)out.TryAppend(StringView("\""));
    }
    (void)out.TryAppend(StringView("]"));
    return out;
}

void PushUniqueString(AllocatorContext alloc, Array<String>& arr, StringView val) noexcept {
    for (size_t i = 0; i < arr.Size(); ++i) {
        if (arr[i].View() == val) return;
    }
    String s(alloc);
    (void)s.TryAssign(val);
    (void)arr.Reserve(arr.Size() + 1u);
    (void)arr.TryPushBack(std::move(s));
}

void PushPair(AllocatorContext alloc, Array<KeyJsonPair>& arr, StringView key, StringView json) noexcept {
    for (size_t i = 0; i < arr.Size(); ++i) {
        if (arr[i].key.View() == key) return;
    }
    KeyJsonPair kv{String(alloc), String(alloc)};
    (void)kv.key.TryAssign(key);
    (void)kv.json.TryAssign(json);
    (void)arr.Reserve(arr.Size() + 1u);
    (void)arr.TryPushBack(std::move(kv));
}

[[nodiscard]] String AssembleRootManifest(AllocatorContext alloc,
                                          uint32_t schemaVersion,
                                          StringView target,
                                          StringView backend,
                                          StringView buildId,
                                          Array<KeyJsonPair>& stages,
                                          Array<KeyJsonPair>& programs,
                                          Array<KeyJsonPair>& pipelines,
                                          Array<KeyJsonPair>& uses,
                                          Array<KeyJsonPair>& computePipelines,
                                          Array<KeyJsonPair>& computeUses,
                                          Array<String>& tierBoot,
                                          Array<String>& tierScene,
                                          Array<String>& tierOpt,
                                          Array<String>& builtinPipes,
                                          Array<String>& reqVars) noexcept {
    SortPairs(stages);
    SortPairs(programs);
    SortPairs(pipelines);
    SortPairs(uses);
    SortPairs(computePipelines);
    SortPairs(computeUses);
    SortStrings(tierBoot);
    SortStrings(tierScene);
    SortStrings(tierOpt);
    SortStrings(builtinPipes);
    SortStrings(reqVars);

    const String stagesJson = JoinJsonArray(alloc, stages);
    const String progsJson = JoinJsonArray(alloc, programs);
    const String pipesJson = JoinJsonArray(alloc, pipelines);
    const String usesJson = JoinJsonArray(alloc, uses);
    const String cpJson = JoinJsonArray(alloc, computePipelines);
    const String cuJson = JoinJsonArray(alloc, computeUses);
    const String bootJson = JoinStringJsonArray(alloc, tierBoot);
    const String sceneJson = JoinStringJsonArray(alloc, tierScene);
    const String optJson = JoinStringJsonArray(alloc, tierOpt);
    const String bPipeJson = JoinStringJsonArray(alloc, builtinPipes);
    const String reqJson = JoinStringJsonArray(alloc, reqVars);

    char verBuf[16]{};
    (void)snprintf(verBuf, sizeof(verBuf), "%u", static_cast<unsigned>(schemaVersion));
    char totalBuf[16]{};
    (void)snprintf(totalBuf, sizeof(totalBuf), "%u", static_cast<unsigned>(stages.Size()));

    String out(alloc);
    (void)out.TryAppend(StringView("{\"backendType\":\""));
    (void)out.TryAppend(backend);
    (void)out.TryAppend(StringView("\",\"buildId\":\""));
    (void)out.TryAppend(buildId);
    (void)out.TryAppend(StringView("\",\"builtinPipelines\":"));
    (void)out.TryAppend(bPipeJson.View());
    if (schemaVersion == 3u) {
        (void)out.TryAppend(StringView(",\"computePipelines\":"));
        (void)out.TryAppend(cpJson.View());
        (void)out.TryAppend(StringView(",\"computeUses\":"));
        (void)out.TryAppend(cuJson.View());
    }
    (void)out.TryAppend(StringView(",\"diskCacheHeader\":{\"backendType\":\""));
    (void)out.TryAppend(backend);
    (void)out.TryAppend(StringView("\",\"buildId\":\""));
    (void)out.TryAppend(buildId);
    (void)out.TryAppend(StringView("\",\"deviceId\":null,\"driverVersion\":null,\"engineCacheVersion\":1,\"gpuVendorId\":null}"));
    (void)out.TryAppend(StringView(",\"pipelines\":"));
    (void)out.TryAppend(pipesJson.View());
    (void)out.TryAppend(StringView(",\"programs\":"));
    (void)out.TryAppend(progsJson.View());
    (void)out.TryAppend(StringView(",\"requiredVariants\":"));
    (void)out.TryAppend(reqJson.View());
    (void)out.TryAppend(StringView(",\"schemaVersion\":"));
    (void)out.TryAppend(StringView(verBuf));
    (void)out.TryAppend(StringView(",\"stages\":"));
    (void)out.TryAppend(stagesJson.View());
    (void)out.TryAppend(StringView(",\"target\":\""));
    (void)out.TryAppend(target);
    (void)out.TryAppend(StringView("\",\"tiers\":{\"bootstrap\":"));
    (void)out.TryAppend(bootJson.View());
    (void)out.TryAppend(StringView(",\"optional\":"));
    (void)out.TryAppend(optJson.View());
    (void)out.TryAppend(StringView(",\"scene\":"));
    (void)out.TryAppend(sceneJson.View());
    (void)out.TryAppend(StringView("},\"totalVariants\":"));
    (void)out.TryAppend(StringView(totalBuf));
    (void)out.TryAppend(StringView(",\"uses\":"));
    (void)out.TryAppend(usesJson.View());
    (void)out.TryAppend(StringView("}"));
    return out;
}

// ---------------------------------------------------------------------------
// T01: SHADER_PACKAGE.md §6 Cross-Implementation Mapping Hashes & Screen Blend
// ---------------------------------------------------------------------------
void TestT01MappingVectorsAndBlendPresets() noexcept {
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        // §6 Dual-sampler single texture mapping vector.
        StageReflection vs{};
        vs.inputs = Array<StageReflectionInput>(alloc);
        vs.resources = Array<StageReflectionResource>(alloc);
        vs.blocks = Array<StageReflectionBlock>(alloc);
        vs.pairs = Array<StageReflectionPair>(alloc);
        vs.metalBindings = Array<StageMetalBinding>(alloc);

        StageReflection fs{};
        fs.inputs = Array<StageReflectionInput>(alloc);
        fs.resources = Array<StageReflectionResource>(alloc);
        fs.blocks = Array<StageReflectionBlock>(alloc);
        fs.pairs = Array<StageReflectionPair>(alloc);
        fs.metalBindings = Array<StageMetalBinding>(alloc);

        auto addRes = [&](uint32_t g, uint32_t b, ReflectionResourceKind k) {
            StageReflectionResource r{};
            r.group = g;
            r.binding = b;
            r.kind = k;
            r.members = Array<UboMemberReflection>(alloc);
            (void)fs.resources.Reserve(fs.resources.Size() + 1u);
            (void)fs.resources.TryPushBack(std::move(r));
        };
        addRes(2u, 0u, ReflectionResourceKind::Texture);
        addRes(2u, 1u, ReflectionResourceKind::Sampler);
        addRes(2u, 2u, ReflectionResourceKind::Sampler);

        auto addPair = [&](uint32_t ig, uint32_t ib, uint32_t sg, uint32_t sb, const char* name) {
            StageReflectionPair p{};
            p.imageGroup = ig;
            p.imageBinding = ib;
            p.samplerGroup = sg;
            p.samplerBinding = sb;
            p.name = String(alloc);
            (void)p.name.TryAssign(StringView(name));
            p.mayOptimize = false;
            (void)fs.pairs.Reserve(fs.pairs.Size() + 1u);
            (void)fs.pairs.TryPushBack(std::move(p));
        };
        addPair(2u, 0u, 2u, 1u, "zNearest");
        addPair(2u, 0u, 2u, 2u, "aLinear");

        Array<ProgramResourceEntry> mergedLayout(alloc);
        ProgramMapping mergedMapping{};
        Digest32 mergedSha{};
        ShaderPackageDiagnostic diag{};
        CHECK(MergeStageReflections(alloc, vs, fs, true, false, mergedLayout, mergedMapping, mergedSha, &diag).IsOk());
        const String hex = BytesHex(alloc, mergedSha);
        CHECK(hex.View() == StringView("3ffc3487868a0d16ce8ac70637982751aa7af263aebdef2dbfbe5dccae409fc5"));

        // §6 Empty mapping vector.
        ProgramMapping emptyMap{};
        emptyMap.blocks = Array<ProgramBlockMapping>(alloc);
        emptyMap.pairs = Array<ProgramPairMapping>(alloc);
        emptyMap.metalBindings = Array<ProgramMetalBinding>(alloc);
        String emptyJson;
        Digest32 emptySha{};
        CHECK(SerializeProgramMappingCanonical(alloc, emptyMap, emptyJson, emptySha).IsOk());
        CHECK(BytesHex(alloc, emptySha).View() ==
              StringView("a16b51a2a4563ccc94897ae8fbd38dc1be4175aecbf75746b0335bcee8771132"));

        // BlendPreset::Screen contract (material.md §5).
        const BlendPresetSpec& screen = GetBlendPresetSpec(BlendPreset::Screen);
        CHECK(StringView(screen.name) == StringView("Screen"));
        CHECK(screen.blend.enabled);
        CHECK(screen.premultipliedInput);
        CHECK(screen.blend.color.srcFactor == rhi::BlendFactor::One);
        CHECK(screen.blend.color.dstFactor == rhi::BlendFactor::OneMinusSrcColor);
        CHECK(screen.blend.color.operation == rhi::BlendOp::Add);
        CHECK(screen.blend.alpha.srcFactor == rhi::BlendFactor::One);
        CHECK(screen.blend.alpha.dstFactor == rhi::BlendFactor::OneMinusSrcAlpha);
        CHECK(screen.blend.alpha.operation == rhi::BlendOp::Add);
    }
    CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    printf("P02-T01 PASS mapping_vectors_and_screen_blend leaks=%" PRIu64 "\n", heap.ActiveCount());
}

// ---------------------------------------------------------------------------
// T02: Unified v3 WebGL2 Graphics Container (Base + Extended Inline/Paged + Analytic + Offscreen + Stencil + TD-019)
// ---------------------------------------------------------------------------
void TestT02UnifiedGraphicsWebGL2() noexcept {
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        const char* kGlslVs = "#version 300 es\nvoid main(){gl_Position=vec4(0.0);}\n";
        const char* kGlslVsFbo = "#version 300 es\n//fbo\nvoid main(){gl_Position=vec4(0.0);}\n";
        const char* kGlslVsInline = "#version 300 es\n//inline\nvoid main(){gl_Position=vec4(0.0);}\n";
        const char* kGlslVsAnalytic = "#version 300 es\n//analytic\nvoid main(){gl_Position=vec4(0.0);}\n";
        const char* kGlslFs = "#version 300 es\nprecision mediump float;out vec4 o;void main(){o=vec4(1.0);}\n";
        const char* kGlslFsInline = "#version 300 es\n//inline\nprecision mediump float;out vec4 o;void main(){o=vec4(1.0);}\n";
        const char* kGlslFsPaged = "#version 300 es\n//paged\nprecision mediump float;out vec4 o;void main(){o=vec4(1.0);}\n";
        auto asSpan = [](const char* s) noexcept {
            return Span<const uint8_t>(reinterpret_cast<const uint8_t*>(s), strlen(s));
        };

        const StringView kBundlePath = StringView("shaders/web/WebGL2/unified.nvsh");
        const StringView kViewportRes =
            StringView("[[1,0,\"buffer\",32,[[\"viewport\",\"f32\",4,1,0,16,1,0,0,false],[\"viewportY\",\"f32\",4,1,16,16,1,0,0,false]]]]");
        const StringView kViewportBlocks = StringView("[[1,0,\"ViewportUBO\",false]]");

        // 1) Base Quad VS (Direct + OffscreenFbo) & FS (k=1)
        const StringView kQuadInputs = StringView("[[0,\"f32\",4],[1,\"f32\",2],[2,\"f32\",4],[3,\"u32\",1],[4,\"f32\",4]]");
        const StringView kQuadAttrs = StringView("[[0,0,\"Float32x4\",0],[1,0,\"Float32x2\",16],[2,0,\"Unorm8x4\",24],[3,0,\"Uint32\",28],[4,0,\"Float32x4\",32]]");
        const StringView kQuadBufs = StringView("[[0,48,true]]");
        const StringView kFsK1Res = StringView("[[0,0,\"texture\",0,[]],[0,1,\"sampler\",0,[]]]");
        const StringView kFsK1Pairs = StringView("[[0,0,0,1,\"uTex0\",false]]");

        StageSpec vsQuadDirectSpec{3u, "web", "WebGL2", 1u, rhi::ShaderStage::Vertex, "main",
            ShaderSurfaceKind::Direct, kBundlePath, "Runtime2D.quad.vertex", "quad2d_inst.slang", "vertexMain",
            "[]", kQuadInputs, kViewportRes, kViewportBlocks, "[]", "[]", asSpan(kGlslVs)};
        StageBuildResult vsQuadDirect = BuildStageJson(alloc, vsQuadDirectSpec);

        StageSpec vsQuadFboSpec = vsQuadDirectSpec;
        vsQuadFboSpec.orientation = ShaderSurfaceKind::OffscreenFbo;
        vsQuadFboSpec.payload = asSpan(kGlslVsFbo);
        StageBuildResult vsQuadFbo = BuildStageJson(alloc, vsQuadFboSpec);

        StageSpec fsQuadSpec{3u, "web", "WebGL2", 1u, rhi::ShaderStage::Fragment, "main",
            ShaderSurfaceKind::Direct, kBundlePath, "Runtime2D.quad.fragment", "quad2d_inst.slang", "fragmentMain",
            "[[\"NOVA_TEXTURE_SLOTS\",\"1\"]]", "[]", kFsK1Res, "[]", kFsK1Pairs, "[]", asSpan(kGlslFs)};
        StageBuildResult fsQuad = BuildStageJson(alloc, fsQuadSpec);

        const StringView kBaseMatLayout =
            StringView("[[0,0,\"texture\",0,[],2],[0,1,\"sampler\",0,[],2],[1,0,\"buffer\",32,[[\"viewport\",\"f32\",4,1,0,16,1,0,0,false],[\"viewportY\",\"f32\",4,1,16,16,1,0,0,false]],1]]");
        const StringView kBaseMap =
            StringView("{\"blocks\":[[1,0,0,[[1,\"ViewportUBO\",false]]]],\"metalBindings\":[],\"pairs\":[[0,0,0,1,0,[[2,\"uTex0\",false]]]]}");

        ProgramBuildResult progQuadDirect = BuildProgramJson(alloc, 3u, "web", "WebGL2", vsQuadDirect, fsQuad, kQuadInputs, kBaseMatLayout, kBaseMap);
        ProgramBuildResult progQuadFbo = BuildProgramJson(alloc, 3u, "web", "WebGL2", vsQuadFbo, fsQuad, kQuadInputs, kBaseMatLayout, kBaseMap);

        const StringView kAlphaTarget = StringView("[[\"RGBA8Unorm\",15,true,[\"SrcAlpha\",\"OneMinusSrcAlpha\",\"Add\"],[\"One\",\"OneMinusSrcAlpha\",\"Add\"]]]");
        const StringView kScreenTarget = StringView("[[\"RGBA8Unorm\",15,true,[\"One\",\"OneMinusSrcColor\",\"Add\"],[\"One\",\"OneMinusSrcAlpha\",\"Add\"]]]");
        const StringView kNoDepth = StringView("[\"Undefined\",false,\"Always\",false]");
        const StringView kStencilDepth = StringView("[\"D24UnormS8Uint\",false,\"Always\",true]");

        PipelineBuildResult pipeQuadDirect = BuildPipelineJson(alloc, 3u, progQuadDirect.programKey.View(), kQuadAttrs, kQuadBufs, kNoDepth, kAlphaTarget);
        PipelineBuildResult pipeQuadFboScreen = BuildPipelineJson(alloc, 3u, progQuadFbo.programKey.View(), kQuadAttrs, kQuadBufs, kStencilDepth, kScreenTarget);

        // 2) Extended Quad Inline (48B + 4B slot 1, Group 2 fixed 16B UBO + mask) & Paged (Group 3 param page) - TD-019 project passes!
        const StringView kExtInputs = StringView("[[0,\"f32\",4],[1,\"f32\",2],[2,\"f32\",4],[3,\"u32\",1],[4,\"f32\",4],[5,\"u32\",1]]");
        const StringView kExtAttrs = StringView("[[0,0,\"Float32x4\",0],[1,0,\"Float32x2\",16],[2,0,\"Unorm8x4\",24],[3,0,\"Uint32\",28],[4,0,\"Float32x4\",32],[5,1,\"Uint32\",0]]");
        const StringView kExtBufs = StringView("[[0,48,true],[1,4,true]]");
        const StringView kInlineFsRes =
            StringView("[[0,0,\"texture\",0,[]],[0,1,\"sampler\",0,[]],[2,0,\"buffer\",16,[[\"flashTint\",\"f32\",4,1,0,16,1,0,0,false]]],[2,1,\"texture\",0,[]],[2,2,\"sampler\",0,[]]]");
        const StringView kInlineFsBlocks = StringView("[[2,0,\"HeroMatUBO\",false]]");
        const StringView kInlineFsPairs = StringView("[[0,0,0,1,\"uTex0\",false],[2,1,2,2,\"uMask\",false]]");

        StageSpec vsExtSpec{3u, "web", "WebGL2", 1u, rhi::ShaderStage::Vertex, "main",
            ShaderSurfaceKind::Direct, kBundlePath, "hero.inline.v", "shaders/hero.slang", "vertexMain",
            "[[\"HERO_INLINE\",\"1\"]]", kExtInputs, kViewportRes, kViewportBlocks, "[]", "[]", asSpan(kGlslVsInline)};
        StageBuildResult vsExt = BuildStageJson(alloc, vsExtSpec);

        StageSpec fsInlineSpec{3u, "web", "WebGL2", 1u, rhi::ShaderStage::Fragment, "main",
            ShaderSurfaceKind::Direct, kBundlePath, "hero.inline.f", "shaders/hero.slang", "fragmentMain",
            "[[\"HERO_INLINE\",\"1\"],[\"NOVA_TEXTURE_SLOTS\",\"1\"]]", "[]", kInlineFsRes, kInlineFsBlocks, kInlineFsPairs, "[]", asSpan(kGlslFsInline)};
        StageBuildResult fsInline = BuildStageJson(alloc, fsInlineSpec);

        const StringView kInlineMatLayout =
            StringView("[[0,0,\"texture\",0,[],2],[0,1,\"sampler\",0,[],2],[1,0,\"buffer\",32,[[\"viewport\",\"f32\",4,1,0,16,1,0,0,false],[\"viewportY\",\"f32\",4,1,16,16,1,0,0,false]],1],[2,0,\"buffer\",16,[[\"flashTint\",\"f32\",4,1,0,16,1,0,0,false]],2],[2,1,\"texture\",0,[],2],[2,2,\"sampler\",0,[],2]]");
        const StringView kInlineMap =
            StringView("{\"blocks\":[[1,0,0,[[1,\"ViewportUBO\",false]]],[2,0,1,[[2,\"HeroMatUBO\",false]]]],\"metalBindings\":[],\"pairs\":[[0,0,0,1,0,[[2,\"uTex0\",false]]],[2,1,2,2,1,[[2,\"uMask\",false]]]]}");

        ProgramBuildResult progInline = BuildProgramJson(alloc, 3u, "web", "WebGL2", vsExt, fsInline, kExtInputs, kInlineMatLayout, kInlineMap);
        PipelineBuildResult pipeInline = BuildPipelineJson(alloc, 3u, progInline.programKey.View(), kExtAttrs, kExtBufs, kNoDepth, kAlphaTarget);

        // Paged variant adding Group 3 (3,0) param texture + (3,1) sampler.
        const StringView kPagedFsRes =
            StringView("[[0,0,\"texture\",0,[]],[0,1,\"sampler\",0,[]],[2,0,\"buffer\",16,[[\"flashTint\",\"f32\",4,1,0,16,1,0,0,false]]],[2,1,\"texture\",0,[]],[2,2,\"sampler\",0,[]],[3,0,\"texture\",0,[]],[3,1,\"sampler\",0,[]]]");
        const StringView kPagedFsPairs = StringView("[[0,0,0,1,\"uTex0\",false],[2,1,2,2,\"uMask\",false],[3,0,3,1,\"uParamPage\",false]]");
        StageSpec fsPagedSpec{3u, "web", "WebGL2", 1u, rhi::ShaderStage::Fragment, "main",
            ShaderSurfaceKind::Direct, kBundlePath, "hero.page.f", "shaders/hero.slang", "fragmentMain",
            "[[\"HERO_PAGED\",\"1\"],[\"NOVA_TEXTURE_SLOTS\",\"1\"]]", "[]", kPagedFsRes, kInlineFsBlocks, kPagedFsPairs, "[]", asSpan(kGlslFsPaged)};
        StageBuildResult fsPaged = BuildStageJson(alloc, fsPagedSpec);

        const StringView kPagedMatLayout =
            StringView("[[0,0,\"texture\",0,[],2],[0,1,\"sampler\",0,[],2],[1,0,\"buffer\",32,[[\"viewport\",\"f32\",4,1,0,16,1,0,0,false],[\"viewportY\",\"f32\",4,1,16,16,1,0,0,false]],1],[2,0,\"buffer\",16,[[\"flashTint\",\"f32\",4,1,0,16,1,0,0,false]],2],[2,1,\"texture\",0,[],2],[2,2,\"sampler\",0,[],2],[3,0,\"texture\",0,[],2],[3,1,\"sampler\",0,[],2]]");
        const StringView kPagedMap =
            StringView("{\"blocks\":[[1,0,0,[[1,\"ViewportUBO\",false]]],[2,0,1,[[2,\"HeroMatUBO\",false]]]],\"metalBindings\":[],\"pairs\":[[0,0,0,1,0,[[2,\"uTex0\",false]]],[2,1,2,2,1,[[2,\"uMask\",false]]],[3,0,3,1,2,[[2,\"uParamPage\",false]]]]}");

        ProgramBuildResult progPaged = BuildProgramJson(alloc, 3u, "web", "WebGL2", vsExt, fsPaged, kExtInputs, kPagedMatLayout, kPagedMap);
        PipelineBuildResult pipePaged = BuildPipelineJson(alloc, 3u, progPaged.programKey.View(), kExtAttrs, kExtBufs, kNoDepth, kAlphaTarget);

        // 3) Analytic Particle Dual-Stream (20B geom slot 0 + 64B birth slot 1, 128B VS emitter UBO, VS curve tex/sampler)
        const StringView kAnalyticInputs =
            StringView("[[0,\"f32\",2],[1,\"f32\",4],[2,\"f32\",2],[3,\"f32\",4],[4,\"f32\",4],[5,\"f32\",4],[6,\"u32\",1],[7,\"u32\",1],[8,\"u32\",1],[9,\"u32\",1]]");
        const StringView kAnalyticAttrs =
            StringView("[[0,0,\"Float32x2\",0],[1,0,\"Unorm8x4\",8],[2,0,\"Float32x2\",12],[3,1,\"Float32x4\",0],[4,1,\"Float32x4\",16],[5,1,\"Float32x4\",32],[6,1,\"Uint32\",48],[7,1,\"Uint32\",52],[8,1,\"Uint32\",56],[9,1,\"Uint32\",60]]");
        const StringView kAnalyticBufs = StringView("[[0,20,false],[1,64,true]]");
        const StringView kAnalyticVsRes =
            StringView("[[1,0,\"buffer\",32,[[\"viewport\",\"f32\",4,1,0,16,1,0,0,false],[\"viewportY\",\"f32\",4,1,16,16,1,0,0,false]]],[1,1,\"buffer\",128,[[\"stepAndSeeds\",\"u32\",4,1,0,16,1,0,0,false],[\"emitterRows\",\"u32\",4,1,16,16,1,0,0,false],[\"kinematics\",\"f32\",4,1,32,16,1,0,0,false],[\"affine0\",\"f32\",4,1,48,16,1,0,0,false],[\"affine1\",\"f32\",4,1,64,16,1,0,0,false],[\"curveCounts\",\"u32\",4,1,80,16,1,0,0,false],[\"sizeCurve\",\"u32\",4,1,96,16,1,0,0,false],[\"tint\",\"f32\",4,1,112,16,1,0,0,false]]],[1,2,\"texture\",0,[]],[1,3,\"sampler\",0,[]]]");
        const StringView kAnalyticVsBlocks = StringView("[[1,0,\"ViewportUBO\",false],[1,1,\"AnalyticUBO\",false]]");
        const StringView kAnalyticVsPairs = StringView("[[1,2,1,3,\"uCurveTex\",false]]");

        StageSpec vsAnalyticSpec{3u, "web", "WebGL2", 1u, rhi::ShaderStage::Vertex, "main",
            ShaderSurfaceKind::Direct, kBundlePath, "Runtime2D.analytic.vertex", "vfx/analytic_quad.slang", "vertexMain",
            "[]", kAnalyticInputs, kAnalyticVsRes, kAnalyticVsBlocks, kAnalyticVsPairs, "[]", asSpan(kGlslVsAnalytic)};
        StageBuildResult vsAnalytic = BuildStageJson(alloc, vsAnalyticSpec);

        const StringView kAnalyticMatLayout =
            StringView("[[0,0,\"texture\",0,[],2],[0,1,\"sampler\",0,[],2],[1,0,\"buffer\",32,[[\"viewport\",\"f32\",4,1,0,16,1,0,0,false],[\"viewportY\",\"f32\",4,1,16,16,1,0,0,false]],1],[1,1,\"buffer\",128,[[\"stepAndSeeds\",\"u32\",4,1,0,16,1,0,0,false],[\"emitterRows\",\"u32\",4,1,16,16,1,0,0,false],[\"kinematics\",\"f32\",4,1,32,16,1,0,0,false],[\"affine0\",\"f32\",4,1,48,16,1,0,0,false],[\"affine1\",\"f32\",4,1,64,16,1,0,0,false],[\"curveCounts\",\"u32\",4,1,80,16,1,0,0,false],[\"sizeCurve\",\"u32\",4,1,96,16,1,0,0,false],[\"tint\",\"f32\",4,1,112,16,1,0,0,false]],1],[1,2,\"texture\",0,[],1],[1,3,\"sampler\",0,[],1]]");
        const StringView kAnalyticMap =
            StringView("{\"blocks\":[[1,0,0,[[1,\"ViewportUBO\",false]]],[1,1,1,[[1,\"AnalyticUBO\",false]]]],\"metalBindings\":[],\"pairs\":[[0,0,0,1,0,[[2,\"uTex0\",false]]],[1,2,1,3,1,[[1,\"uCurveTex\",false]]]]}");

        ProgramBuildResult progAnalytic = BuildProgramJson(alloc, 3u, "web", "WebGL2", vsAnalytic, fsQuad, kAnalyticInputs, kAnalyticMatLayout, kAnalyticMap);
        PipelineBuildResult pipeAnalytic = BuildPipelineJson(alloc, 3u, progAnalytic.programKey.View(), kAnalyticAttrs, kAnalyticBufs, kNoDepth, kAlphaTarget);

        Array<KeyJsonPair> stages(alloc), programs(alloc), pipelines(alloc), uses(alloc), cp(alloc), cu(alloc);
        Array<String> boot(alloc), scene(alloc), opt(alloc), builtins(alloc), reqVars(alloc);

        PushPair(alloc, stages, vsQuadDirect.variantKey.View(), vsQuadDirect.json.View());
        PushPair(alloc, stages, vsQuadFbo.variantKey.View(), vsQuadFbo.json.View());
        PushPair(alloc, stages, fsQuad.variantKey.View(), fsQuad.json.View());
        PushPair(alloc, stages, vsExt.variantKey.View(), vsExt.json.View());
        PushPair(alloc, stages, fsInline.variantKey.View(), fsInline.json.View());
        PushPair(alloc, stages, fsPaged.variantKey.View(), fsPaged.json.View());
        PushPair(alloc, stages, vsAnalytic.variantKey.View(), vsAnalytic.json.View());

        PushPair(alloc, programs, progQuadDirect.programKey.View(), progQuadDirect.json.View());
        PushPair(alloc, programs, progQuadFbo.programKey.View(), progQuadFbo.json.View());
        PushPair(alloc, programs, progInline.programKey.View(), progInline.json.View());
        PushPair(alloc, programs, progPaged.programKey.View(), progPaged.json.View());
        PushPair(alloc, programs, progAnalytic.programKey.View(), progAnalytic.json.View());

        PushPair(alloc, pipelines, pipeQuadDirect.pipelineKey.View(), pipeQuadDirect.json.View());
        PushPair(alloc, pipelines, pipeQuadFboScreen.pipelineKey.View(), pipeQuadFboScreen.json.View());
        PushPair(alloc, pipelines, pipeInline.pipelineKey.View(), pipeInline.json.View());
        PushPair(alloc, pipelines, pipePaged.pipelineKey.View(), pipePaged.json.View());
        PushPair(alloc, pipelines, pipeAnalytic.pipelineKey.View(), pipeAnalytic.json.View());

        auto addUse = [&](StringView src, StringView mat, StringView pass, StringView sc, StringView tier, StringView k, StringView pkey) {
            const StringView parts[] = {
                StringView("[\""), src, StringView("\",\""), mat, StringView("\",\""), pass, StringView("\",\""),
                sc, StringView("\",\""), tier, StringView("\","), k, StringView(",\""), pkey, StringView("\"]")
            };
            const String row = Join(alloc, Span<const StringView>(parts, 15u));
            const StringView sortParts[] = {src, StringView("|"), mat, StringView("|"), pass, StringView("|"), sc, StringView("|"), tier, StringView("|"), k, StringView("|"), pkey};
            const String sortKey = Join(alloc, Span<const StringView>(sortParts, 13u));
            PushPair(alloc, uses, sortKey.View(), row.View());
        };
        addUse("builtin", "Runtime2D.QuadAlpha", "main", "", "bootstrap", "1", pipeQuadDirect.pipelineKey.View());
        addUse("builtin", "Runtime2D.QuadScreen", "main", "", "bootstrap", "1", pipeQuadFboScreen.pipelineKey.View());
        addUse("builtin", "Runtime2D.AnalyticQuad", "main", "", "bootstrap", "1", pipeAnalytic.pipelineKey.View());
        addUse("project", "hero.fx", "pma.inline", "battle", "scene", "1", pipeInline.pipelineKey.View());
        addUse("project", "hero.fx", "pma.page", "battle", "scene", "1", pipePaged.pipelineKey.View());

        PushUniqueString(alloc, boot, pipeQuadDirect.pipelineKey.View());
        PushUniqueString(alloc, boot, pipeQuadFboScreen.pipelineKey.View());
        PushUniqueString(alloc, boot, pipeAnalytic.pipelineKey.View());
        PushUniqueString(alloc, scene, pipeInline.pipelineKey.View());
        PushUniqueString(alloc, scene, pipePaged.pipelineKey.View());
        PushUniqueString(alloc, builtins, pipeQuadDirect.pipelineKey.View());
        PushUniqueString(alloc, builtins, pipeQuadFboScreen.pipelineKey.View());
        PushUniqueString(alloc, builtins, pipeAnalytic.pipelineKey.View());
        PushUniqueString(alloc, reqVars, vsQuadDirect.variantKey.View());
        PushUniqueString(alloc, reqVars, vsQuadFbo.variantKey.View());
        PushUniqueString(alloc, reqVars, fsQuad.variantKey.View());
        PushUniqueString(alloc, reqVars, vsExt.variantKey.View());
        PushUniqueString(alloc, reqVars, fsInline.variantKey.View());
        PushUniqueString(alloc, reqVars, fsPaged.variantKey.View());
        PushUniqueString(alloc, reqVars, vsAnalytic.variantKey.View());

        const String manifestJson = AssembleRootManifest(
            alloc, 3u, "web", "WebGL2", "p02-unified-webgl2",
            stages, programs, pipelines, uses, cp, cu, boot, scene, opt, builtins, reqVars);

        ShaderPackageManifest manifest;
        ShaderPackageDiagnostic diag{};
        Result<void> loaded = LoadUnifiedShaderContainerV3(alloc, manifestJson.View(), manifest, &diag);
        CHECK(loaded.IsOk());
        CHECK(manifest.SchemaVersion() == 3u);
        CHECK(manifest.StageCount() == 7u);
        CHECK(manifest.ProgramCount() == 5u);
        CHECK(manifest.PipelineCount() == 5u);
        CHECK(manifest.ComputePipelineCount() == 0u);
        CHECK(manifest.ComputeUseCount() == 0u);

        // Classify & validate every graphics pipeline purpose!
        const PipelineUseV2* uBase = manifest.FindUse(PipelineUseSource::Builtin, "Runtime2D.QuadAlpha", "main", ShaderSurfaceKind::Direct, 1u);
        const PipelineUseV2* uFbo = manifest.FindUse(PipelineUseSource::Builtin, "Runtime2D.QuadScreen", "main", ShaderSurfaceKind::OffscreenFbo, 1u);
        const PipelineUseV2* uAnalytic = manifest.FindUse(PipelineUseSource::Builtin, "Runtime2D.AnalyticQuad", "main", ShaderSurfaceKind::Direct, 1u);
        const PipelineUseV2* uInline = manifest.FindUse(PipelineUseSource::Project, "hero.fx", "pma.inline", ShaderSurfaceKind::Direct, 1u, "battle");
        const PipelineUseV2* uPaged = manifest.FindUse(PipelineUseSource::Project, "hero.fx", "pma.page", ShaderSurfaceKind::Direct, 1u, "battle");
        CHECK(uBase != nullptr && uFbo != nullptr && uAnalytic != nullptr && uInline != nullptr && uPaged != nullptr);

        // Orientation isolation: QuadAlpha has NO OffscreenFbo variant!
        CHECK(manifest.FindUse(PipelineUseSource::Builtin, "Runtime2D.QuadAlpha", "main", ShaderSurfaceKind::OffscreenFbo, 1u) == nullptr);

        PipelineContractSummary sum{};
        CHECK(InspectGraphicsPipelineContract(manifest, uBase->pipelineIndex, sum).IsOk());
        CHECK(sum.purpose == ShaderPipelinePurpose::QuadBase && sum.orientation == ShaderSurfaceKind::Direct && !sum.usesStencil);

        CHECK(InspectGraphicsPipelineContract(manifest, uFbo->pipelineIndex, sum).IsOk());
        CHECK(sum.purpose == ShaderPipelinePurpose::QuadBase && sum.orientation == ShaderSurfaceKind::OffscreenFbo && sum.usesStencil);

        CHECK(InspectGraphicsPipelineContract(manifest, uInline->pipelineIndex, sum).IsOk());
        CHECK(sum.purpose == ShaderPipelinePurpose::QuadExtendedInline && !sum.usesParamPage &&
              sum.materialConstantBytes == 16u && sum.materialFixedTextureCount == 1u);
        CHECK(ValidateQuadExtendedPipeline(manifest, uInline->pipelineIndex, false).IsOk());
        CHECK(ValidateQuadExtendedPipeline(manifest, uInline->pipelineIndex, true).IsErr());
        CHECK(ValidateFixedMaterialUboSize(manifest, uInline->pipelineIndex, 2u, 0u, 16u).IsOk());
        // P00 vector: fixed UBO reflected 12B instead of 16B -> shader_program!
        CHECK(ValidateFixedMaterialUboSize(manifest, uInline->pipelineIndex, 2u, 0u, 12u, &diag).IsErr());
        CHECK(diag.code == ShaderPackageErrorCode::Program);

        CHECK(InspectGraphicsPipelineContract(manifest, uPaged->pipelineIndex, sum).IsOk());
        CHECK(sum.purpose == ShaderPipelinePurpose::QuadExtendedPaged && sum.usesParamPage);
        CHECK(ValidateQuadExtendedPipeline(manifest, uPaged->pipelineIndex, true).IsOk());

        CHECK(InspectGraphicsPipelineContract(manifest, uAnalytic->pipelineIndex, sum).IsOk());
        CHECK(sum.purpose == ShaderPipelinePurpose::AnalyticParticle && sum.usesCurveTexture &&
              sum.vsTextureUnitCount == 1u && sum.fsTextureUnitCount == 1u && sum.combinedTextureUnitCount == 2u);
        CHECK(ValidateAnalyticParticlePipeline(manifest, uAnalytic->pipelineIndex, true).IsOk());

        // TD-019 project uses enumeration
        Array<uint32_t> projUses(alloc);
        Result<size_t> projRes = manifest.CollectProjectUses(alloc, "battle", projUses);
        CHECK(projRes.IsOk() && projRes.Value() == 2u);

        // Build matching NVSH v1 WebGL2 bundle and cross-verify via ValidateBundleForPath + MountPackageV2!
        const UniformBlockRemap vpRemap[1] = {{1u, 0u, 0u, "ViewportUBO"}};
        const UniformBlockRemap analyticRemap[2] = {{1u, 0u, 0u, "ViewportUBO"}, {1u, 1u, 1u, "AnalyticUBO"}};
        const UniformBlockRemap heroRemap[1] = {{2u, 0u, 0u, "HeroMatUBO"}};
        const CombinedSamplerRemap fsK1Remap[1] = {{0u, 0u, 0u, 1u, 0u, "uTex0"}};
        const CombinedSamplerRemap vsCurveRemap[1] = {{1u, 2u, 1u, 3u, 0u, "uCurveTex"}};
        const CombinedSamplerRemap fsInlineRemap[2] = {{0u, 0u, 0u, 1u, 0u, "uTex0"}, {2u, 1u, 2u, 2u, 1u, "uMask"}};
        const CombinedSamplerRemap fsPagedRemap[3] = {{0u, 0u, 0u, 1u, 0u, "uTex0"}, {2u, 1u, 2u, 2u, 1u, "uMask"}, {3u, 0u, 3u, 1u, 2u, "uParamPage"}};

        auto makeVar = [&](const StageBuildResult& st, Span<const uint8_t> payload,
                           uint16_t attrs, Span<const UniformBlockRemap> ubos, Span<const CombinedSamplerRemap> smps) {
            ShaderVariantInput v{};
            v.shaderId = st.shaderId.View();
            v.variantKey = st.variantKey.View();
            v.entryPoint = st.entryPoint.View();
            v.stage = st.stage;
            v.targetBackend = rhi::BackendType::WebGL2;
            v.payloadFormat = ShaderPayloadFormat::GlslEs300;
            v.surfaceKind = st.orientation;
            v.compiled = true;
            v.fixupClipspace = (st.stage == rhi::ShaderStage::Vertex);
            v.flipVertY = (st.stage == rhi::ShaderStage::Vertex && st.orientation == ShaderSurfaceKind::OffscreenFbo);
            v.samplerSlotCount = static_cast<uint16_t>(smps.Size());
            v.uniformBlockCount = static_cast<uint16_t>(ubos.Size());
            v.vertexAttributeCount = attrs;
            v.payloadSha256 = st.payloadSha;
            v.reflectionSha256 = st.reflSha;
            v.layoutSha256 = st.layoutSha;
            v.payload = payload;
            v.uniformBlocks = ubos;
            v.combinedSamplers = smps;
            return v;
        };

        ShaderVariantInput nvshVars[7] = {
            makeVar(vsQuadDirect, asSpan(kGlslVs), 5u, Span<const UniformBlockRemap>(vpRemap, 1u), {}),
            makeVar(vsQuadFbo, asSpan(kGlslVsFbo), 5u, Span<const UniformBlockRemap>(vpRemap, 1u), {}),
            makeVar(fsQuad, asSpan(kGlslFs), 0u, {}, Span<const CombinedSamplerRemap>(fsK1Remap, 1u)),
            makeVar(vsExt, asSpan(kGlslVsInline), 6u, Span<const UniformBlockRemap>(vpRemap, 1u), {}),
            makeVar(fsInline, asSpan(kGlslFsInline), 0u, Span<const UniformBlockRemap>(heroRemap, 1u), Span<const CombinedSamplerRemap>(fsInlineRemap, 2u)),
            makeVar(fsPaged, asSpan(kGlslFsPaged), 0u, Span<const UniformBlockRemap>(heroRemap, 1u), Span<const CombinedSamplerRemap>(fsPagedRemap, 3u)),
            makeVar(vsAnalytic, asSpan(kGlslVsAnalytic), 10u, Span<const UniformBlockRemap>(analyticRemap, 2u), Span<const CombinedSamplerRemap>(vsCurveRemap, 1u)),
        };

        Array<uint8_t> bundleBytes(alloc);
        CHECK(SerializeShaderBundle(alloc, rhi::BackendType::WebGL2, Span<const ShaderVariantInput>(nvshVars, 7u), bundleBytes).IsOk());

        ShaderArtifactBundle bundle;
        BundleLoadOptions loadOpts{};
        loadOpts.expectedBackend = rhi::BackendType::WebGL2;
        CHECK(bundle.LoadFromBytes(alloc, bundleBytes.AsSpan(), loadOpts).IsOk());
        Result<size_t> ver = manifest.ValidateBundleForPath(bundle, kBundlePath, &diag);
        CHECK(ver.IsOk() && ver.Value() == 7u);

        // Cross-target ESSL reuse rejection (P00 vector: web/WebGL2 bundle mounted on android/GLES3 library -> shader_target).
        rhi::DeviceDesc devDesc{};
        devDesc.backend = rhi::BackendType::Null;
        auto devRes = rhi::NullDevice::Create(alloc, devDesc);
        CHECK(devRes.IsOk());
        ShaderLibrary glesLib;
        ShaderLibraryConfig glesCfg{};
        glesCfg.targetBackend = rhi::BackendType::WebGL2;
        glesCfg.graphicsProfile = rhi::GraphicsProfile::AndroidGLES3;
        CHECK(glesLib.Initialize(alloc, *devRes.Value(), glesCfg).IsOk());
        const NamedBundleBytes namedBundle{kBundlePath, bundleBytes.AsSpan()};
        Result<MountReport> crossMount = glesLib.MountPackageV2(manifest, Span<const NamedBundleBytes>(&namedBundle, 1u), nullptr, &diag);
        CHECK(crossMount.IsErr() && diag.code == ShaderPackageErrorCode::Target);
        glesLib.Shutdown();

        // Mount on matching web/WebGL2 ShaderLibrary -> PASS!
        ShaderLibrary webLib;
        ShaderLibraryConfig webCfg{};
        webCfg.targetBackend = rhi::BackendType::WebGL2;
        webCfg.graphicsProfile = rhi::GraphicsProfile::WebWebGL2;
        CHECK(webLib.Initialize(alloc, *devRes.Value(), webCfg).IsOk());
        PackageLeaseToken lease{};
        Result<MountReport> okMount = webLib.MountPackageV2(manifest, Span<const NamedBundleBytes>(&namedBundle, 1u), &lease, &diag);
        CHECK(okMount.IsOk() && lease.IsValid() && okMount.Value().acceptedForTarget == 7u);

        // P00 vector: ForceGpu / compute selection on WebGL2 fails with UnsupportedPlatform!
        Array<uint32_t> compCands(alloc);
        Result<size_t> compOnWeb = manifest.SelectLegalComputeCandidatesForUse(
            alloc, PipelineUseSource::Builtin, "VfxCompute.Sim", "step", "", ComputeDrawMode::DirectInstanced,
            devRes.Value()->GetLimits(), rhi::Feature::None, false, compCands, &diag);
        CHECK(compOnWeb.IsErr() && compOnWeb.Code() == ErrorCode::UnsupportedPlatform && diag.code == ShaderPackageErrorCode::Target);

        webLib.Shutdown();
    }
    CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    printf("P02-T02 PASS unified_webgl2_graphics_and_td019 leaks=%" PRIu64 "\n", heap.ActiveCount());
}

// ---------------------------------------------------------------------------
// T03: Unified v3 Native Compute + Paired Graphics Container (Vulkan SPIR-V 1.3 & D3D12 DXIL)
// ---------------------------------------------------------------------------
void TestT03UnifiedComputeAndPairing() noexcept {
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        Array<uint8_t> spvVs(alloc), spvFs(alloc), spvCs(alloc);
        MakeMinimalSpirv13(spvVs, 16u);
        MakeMinimalSpirv13(spvFs, 20u);
        MakeMinimalSpirv13(spvCs, 24u);

        const StringView kBundlePath = StringView("shaders/android/Vulkan/vfx_compute.nvsh");
        const StringView kMeshInputs = StringView("[[0,\"f32\",2],[1,\"f32\",4],[2,\"f32\",2]]");
        const StringView kMeshAttrs = StringView("[[0,0,\"Float32x2\",0],[1,0,\"Unorm8x4\",8],[2,0,\"Float32x2\",12]]");
        const StringView kMeshBufs = StringView("[[0,20,false]]");
        const StringView kAlphaTarget = StringView("[[\"RGBA8Unorm\",15,true,[\"SrcAlpha\",\"OneMinusSrcAlpha\",\"Add\"],[\"One\",\"OneMinusSrcAlpha\",\"Add\"]]]");
        const StringView kNoDepth = StringView("[\"Undefined\",false,\"Always\",false]");

        // Shared 64B particle state storage layout at (group=2, binding=0):
        // Compute writes storage_buffer_rw; Graphics VS reads storage_buffer_ro with exact same members!
        const StringView kStorageMembers =
            StringView("[[\"pos\",\"f32\",2,1,0,8,1,0,0,false],[\"vel\",\"f32\",2,1,8,8,1,0,0,false],[\"lifeAndStep\",\"u32\",4,1,16,16,1,0,0,false],[\"color\",\"u32\",4,1,32,16,1,0,0,false],[\"extra\",\"f32\",4,1,48,16,1,0,0,false]]");
        const String kVsRes = Concat(alloc,
            StringView("[[1,0,\"buffer\",32,[[\"viewport\",\"f32\",4,1,0,16,1,0,0,false],[\"viewportY\",\"f32\",4,1,16,16,1,0,0,false]]],[2,0,\"storage_buffer_ro\",64,"),
            Concat(alloc, kStorageMembers, StringView("]]")).View());
        const StringView kFsRes = StringView("[[0,0,\"texture\",0,[]],[0,1,\"sampler\",0,[]]]");
        const String kCsRes = Concat(alloc,
            StringView("[[1,0,\"buffer\",32,[[\"simStep\",\"u32\",4,1,0,16,1,0,0,false],[\"simDt\",\"f32\",4,1,16,16,1,0,0,false]]],[2,0,\"storage_buffer_rw\",64,"),
            Concat(alloc, kStorageMembers, StringView("]]")).View());
        const String kCsWritable = Concat(alloc,
            StringView("[[2,0,\"storage_buffer_rw\",64,"),
            Concat(alloc, kStorageMembers, StringView("]]")).View());

        StageSpec vsSpec{3u, "android", "Vulkan", 1u, rhi::ShaderStage::Vertex, "vertexMain",
            ShaderSurfaceKind::Direct, kBundlePath, "VfxCompute.draw.vertex", "vfx/compute_draw.slang", "vertexMain",
            "[]", kMeshInputs, kVsRes.View(), "[[1,0,\"ViewportUBO\",false]]", "[]", "[]", spvVs.AsSpan()};
        StageBuildResult vs = BuildStageJson(alloc, vsSpec);

        StageSpec fsSpec{3u, "android", "Vulkan", 1u, rhi::ShaderStage::Fragment, "fragmentMain",
            ShaderSurfaceKind::Direct, kBundlePath, "VfxCompute.draw.fragment", "vfx/compute_draw.slang", "fragmentMain",
            "[[\"NOVA_TEXTURE_SLOTS\",\"1\"]]", "[]", kFsRes, "[]", "[[0,0,0,1,\"\",false]]", "[]", spvFs.AsSpan()};
        StageBuildResult fs = BuildStageJson(alloc, fsSpec);

        StageSpec csSpec{3u, "android", "Vulkan", 1u, rhi::ShaderStage::Compute, "computeMain",
            ShaderSurfaceKind::Direct, kBundlePath, "VfxCompute.sim.kernel", "vfx/compute_sim.slang", "computeMain",
            "[]", "[]", kCsRes.View(), "[[1,0,\"SimUBO\",false]]", "[]", "[]", spvCs.AsSpan()};
        StageBuildResult cs = BuildStageJson(alloc, csSpec);

        const String kMatLayout = Concat(alloc,
            StringView("[[0,0,\"texture\",0,[],2],[0,1,\"sampler\",0,[],2],[1,0,\"buffer\",32,[[\"viewport\",\"f32\",4,1,0,16,1,0,0,false],[\"viewportY\",\"f32\",4,1,16,16,1,0,0,false]],1],[2,0,\"storage_buffer_ro\",64,"),
            Concat(alloc, kStorageMembers, StringView(",1]]")).View());
        const StringView kGfxMap =
            StringView("{\"blocks\":[[1,0,0,[[1,\"ViewportUBO\",false]]]],\"metalBindings\":[],\"pairs\":[[0,0,0,1,0,[[2,\"\",false]]]]}");

        ProgramBuildResult prog = BuildProgramJson(alloc, 3u, "android", "Vulkan", vs, fs, kMeshInputs, kMatLayout.View(), kGfxMap);
        PipelineBuildResult pipe = BuildPipelineJson(alloc, 3u, prog.programKey.View(), kMeshAttrs, kMeshBufs, kNoDepth, kAlphaTarget);

        const String kCsLayout = Concat(alloc,
            StringView("[[1,0,\"buffer\",32,[[\"simStep\",\"u32\",4,1,0,16,1,0,0,false],[\"simDt\",\"f32\",4,1,16,16,1,0,0,false]],4],[2,0,\"storage_buffer_rw\",64,"),
            Concat(alloc, kStorageMembers, StringView(",4]]")).View());
        const StringView kCsMap = StringView("{\"blocks\":[[1,0,0,[[4,\"SimUBO\",false]]]],\"metalBindings\":[],\"pairs\":[]}");

        ComputePipeBuildResult cpDirect = BuildComputePipelineJson(
            alloc, 3u, "android", "Vulkan", cs, "[64,1,1]", "256",
            "[\"Compute\",\"StorageBuffer\"]", kCsLayout.View(), kCsMap, kCsWritable.View());
        ComputePipeBuildResult cpIndirect = BuildComputePipelineJson(
            alloc, 3u, "android", "Vulkan", cs, "[64,1,1]", "256",
            "[\"Compute\",\"IndirectIndexed\",\"StorageBuffer\"]", kCsLayout.View(), kCsMap, kCsWritable.View());

        Array<KeyJsonPair> stages(alloc), programs(alloc), pipelines(alloc), uses(alloc), cps(alloc), cus(alloc);
        Array<String> boot(alloc), scene(alloc), opt(alloc), builtins(alloc), reqVars(alloc);

        PushPair(alloc, stages, vs.variantKey.View(), vs.json.View());
        PushPair(alloc, stages, fs.variantKey.View(), fs.json.View());
        PushPair(alloc, stages, cs.variantKey.View(), cs.json.View());
        PushPair(alloc, programs, prog.programKey.View(), prog.json.View());
        PushPair(alloc, pipelines, pipe.pipelineKey.View(), pipe.json.View());

        const StringView useRowParts[3] = {
            StringView("[\"builtin\",\"Runtime2D.ComputeDraw\",\"main\",\"\",\"bootstrap\",1,\""),
            pipe.pipelineKey.View(), StringView("\"]")
        };
        const String useRow = Join(alloc, Span<const StringView>(useRowParts, 3u));
        PushPair(alloc, uses, "a", useRow.View());

        PushPair(alloc, cps, cpDirect.computePipelineKey.View(), cpDirect.json.View());
        PushPair(alloc, cps, cpIndirect.computePipelineKey.View(), cpIndirect.json.View());

        const StringView cuDirectParts[5] = {
            StringView("[\"builtin\",\"VfxCompute.Sim\",\"step\",\"\",\"bootstrap\",\"DirectInstanced\",\""),
            pipe.pipelineKey.View(), StringView("\",\""), cpDirect.computePipelineKey.View(), StringView("\"]")
        };
        const String cuDirectRow = Join(alloc, Span<const StringView>(cuDirectParts, 5u));
        const StringView cuIndirectParts[5] = {
            StringView("[\"builtin\",\"VfxCompute.Sim\",\"step\",\"\",\"bootstrap\",\"IndirectIndexed\",\""),
            pipe.pipelineKey.View(), StringView("\",\""), cpIndirect.computePipelineKey.View(), StringView("\"]")
        };
        const String cuIndirectRow = Join(alloc, Span<const StringView>(cuIndirectParts, 5u));
        PushPair(alloc, cus, "1", cuDirectRow.View());
        PushPair(alloc, cus, "2", cuIndirectRow.View());

        PushUniqueString(alloc, boot, pipe.pipelineKey.View());
        PushUniqueString(alloc, builtins, pipe.pipelineKey.View());
        PushUniqueString(alloc, reqVars, vs.variantKey.View());
        PushUniqueString(alloc, reqVars, fs.variantKey.View());
        PushUniqueString(alloc, reqVars, cs.variantKey.View());

        const String manifestJson = AssembleRootManifest(
            alloc, 3u, "android", "Vulkan", "p02-vulkan-compute",
            stages, programs, pipelines, uses, cps, cus, boot, scene, opt, builtins, reqVars);

        ShaderPackageManifest manifest;
        ShaderPackageDiagnostic diag{};
        Result<void> loaded = LoadUnifiedShaderContainerV3(alloc, manifestJson.View(), manifest, &diag);
        CHECK(loaded.IsOk());
        CHECK(manifest.ComputePipelineCount() == 2u && manifest.ComputeUseCount() == 2u && manifest.HasComputeUses());
        CHECK(ValidateUnifiedComputePipeline(manifest, 0u).IsOk());
        CHECK(ValidateComputeGraphicsPairing(manifest, 0u, 0u).IsOk());

        // Validate NVSH v1 Vulkan SPIR-V 1.3 bundle containing VS + FS + CS!
        auto makeSpvVar = [&](const StageBuildResult& st, Span<const uint8_t> spv, uint16_t attrs, uint16_t ubos, uint16_t smps) {
            ShaderVariantInput v{};
            v.shaderId = st.shaderId.View();
            v.variantKey = st.variantKey.View();
            v.entryPoint = st.entryPoint.View();
            v.stage = st.stage;
            v.targetBackend = rhi::BackendType::Vulkan;
            v.payloadFormat = ShaderPayloadFormat::Spirv13;
            v.surfaceKind = ShaderSurfaceKind::Direct;
            v.compiled = true;
            v.vertexAttributeCount = attrs;
            v.uniformBlockCount = ubos;
            v.samplerSlotCount = smps;
            v.payloadSha256 = st.payloadSha;
            v.reflectionSha256 = st.reflSha;
            v.layoutSha256 = st.layoutSha;
            v.payload = spv;
            return v;
        };
        ShaderVariantInput vkVars[3] = {
            makeSpvVar(vs, spvVs.AsSpan(), 3u, 1u, 0u),
            makeSpvVar(fs, spvFs.AsSpan(), 0u, 0u, 1u),
            makeSpvVar(cs, spvCs.AsSpan(), 0u, 1u, 0u),
        };
        Array<uint8_t> vkBundleBytes(alloc);
        CHECK(SerializeShaderBundle(alloc, rhi::BackendType::Vulkan, Span<const ShaderVariantInput>(vkVars, 3u), vkBundleBytes).IsOk());
        ShaderArtifactBundle vkBundle;
        BundleLoadOptions vkOpts{};
        vkOpts.expectedBackend = rhi::BackendType::Vulkan;
        CHECK(vkBundle.LoadFromBytes(alloc, vkBundleBytes.AsSpan(), vkOpts).IsOk());
        Result<size_t> ver = manifest.ValidateBundleForPath(vkBundle, kBundlePath, &diag);
        CHECK(ver.IsOk() && ver.Value() == 3u);

        // Capability selection checks (DirectInstanced vs IndirectIndexed, missing feature, workgroup limit).
        rhi::Limits lim{};
        lim.maxStorageBufferBindingSize = 65536u;
        lim.maxComputeWorkgroupSizeX = 64u;
        lim.maxComputeWorkgroupSizeY = 64u;
        lim.maxComputeWorkgroupSizeZ = 64u;
        const rhi::Feature computeFeats = rhi::Feature::Compute | rhi::Feature::StorageBuffer;
        Array<uint32_t> cands(alloc);

        // Direct succeeds with supportsDrawIndexedIndirect=false; Indirect rejected when false, succeeds when true!
        CHECK(manifest.SelectLegalComputeCandidatesForUse(
            alloc, PipelineUseSource::Builtin, "VfxCompute.Sim", "step", "", ComputeDrawMode::DirectInstanced,
            lim, computeFeats, false, cands).IsOk() && cands.Size() == 1u);
        CHECK(manifest.SelectLegalComputeCandidatesForUse(
            alloc, PipelineUseSource::Builtin, "VfxCompute.Sim", "step", "", ComputeDrawMode::IndirectIndexed,
            lim, computeFeats, false, cands).IsErr());
        CHECK(manifest.SelectLegalComputeCandidatesForUse(
            alloc, PipelineUseSource::Builtin, "VfxCompute.Sim", "step", "", ComputeDrawMode::IndirectIndexed,
            lim, computeFeats, true, cands).IsOk() && cands.Size() == 1u);

        // Workgroup limit exceeded (maxX=32 < 64) -> rejected!
        rhi::Limits smallLim = lim;
        smallLim.maxComputeWorkgroupSizeX = 32u;
        CHECK(manifest.SelectLegalComputeCandidatesForUse(
            alloc, PipelineUseSource::Builtin, "VfxCompute.Sim", "step", "", ComputeDrawMode::DirectInstanced,
            smallLim, computeFeats, true, cands).IsErr());

        // Missing StorageBuffer feature -> rejected!
        CHECK(manifest.SelectLegalComputeCandidatesForUse(
            alloc, PipelineUseSource::Builtin, "VfxCompute.Sim", "step", "", ComputeDrawMode::DirectInstanced,
            lim, rhi::Feature::Compute, true, cands).IsErr());

        // Also verify D3D12 DXIL compute (cs_6_0) payload validation in NVSH v1!
        Array<uint8_t> dxilCs(alloc);
        MakeMinimalDxil(dxilCs, rhi::ShaderStage::Compute, 1u);
        CHECK(ValidatePayloadForTarget(rhi::BackendType::D3D12, ShaderPayloadFormat::Dxil,
                                       rhi::ShaderStage::Compute, dxilCs.AsSpan(), "computeMain").IsOk());
        // Feeding a VS DXIL binary as a Compute stage MUST be rejected!
        Array<uint8_t> dxilVs(alloc);
        MakeMinimalDxil(dxilVs, rhi::ShaderStage::Vertex, 2u);
        CHECK(ValidatePayloadForTarget(rhi::BackendType::D3D12, ShaderPayloadFormat::Dxil,
                                       rhi::ShaderStage::Compute, dxilVs.AsSpan(), "computeMain").IsErr());
    }
    CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    printf("P02-T03 PASS unified_compute_vulkan_dxil_and_pairing leaks=%" PRIu64 "\n", heap.ActiveCount());
}

// ---------------------------------------------------------------------------
// T04: Comprehensive Negative / Mismatch Vectors (P00 + P02.a)
// ---------------------------------------------------------------------------
void TestT04MismatchAndRejectionVectors() noexcept {
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        const char* kGlslVs = "#version 300 es\nvoid main(){gl_Position=vec4(0.0);}\n";
        const char* kGlslFs = "#version 300 es\nprecision mediump float;out vec4 o;void main(){o=vec4(1.0);}\n";
        auto asSpan = [](const char* s) noexcept {
            return Span<const uint8_t>(reinterpret_cast<const uint8_t*>(s), strlen(s));
        };
        Array<uint8_t> spvVs(alloc), spvFs(alloc), spvCs(alloc);
        MakeMinimalSpirv13(spvVs, 16u);
        MakeMinimalSpirv13(spvFs, 20u);
        MakeMinimalSpirv13(spvCs, 24u);

        // Helper to test a single graphics pipeline manifest and assert exact expected error code.
        auto expectGraphicsReject = [&](uint32_t schemaVer, StringView target, StringView backend,
                                        rhi::ShaderStage vsStage, ShaderSurfaceKind fsOrient,
                                        StringView inputsJson, StringView vsRes, StringView vsBlocks, StringView vsPairs,
                                        StringView fsRes, StringView fsBlocks, StringView fsPairs,
                                        StringView matLayoutJson, StringView mapJson,
                                        StringView attrsJson, StringView bufsJson,
                                        StringView depthJson, StringView useSrc, StringView useMat,
                                        ShaderPackageErrorCode expectedCode) {
            const bool isEssl = (backend == StringView("WebGL2") || backend == StringView("GLES3"));
            const Span<const uint8_t> pVs = isEssl ? asSpan(kGlslVs) : spvVs.AsSpan();
            const Span<const uint8_t> pFs = isEssl ? asSpan(kGlslFs) : spvFs.AsSpan();
            const StringView bp = isEssl ? StringView("shaders/web/WebGL2/t.nvsh") : StringView("shaders/android/Vulkan/t.nvsh");
            StageBuildResult vs = BuildStageJson(alloc, {schemaVer, target, backend, 1u, vsStage, isEssl ? "main" : "vertexMain",
                ShaderSurfaceKind::Direct, bp, "s.v", "t.slang", "vertexMain", "[]", inputsJson, vsRes, vsBlocks, vsPairs, "[]", pVs});
            StageBuildResult fs = BuildStageJson(alloc, {schemaVer, target, backend, 1u, rhi::ShaderStage::Fragment, isEssl ? "main" : "fragmentMain",
                fsOrient, bp, "s.f", "t.slang", "fragmentMain", "[]", "[]", fsRes, fsBlocks, fsPairs, "[]", pFs});
            ProgramBuildResult prog = BuildProgramJson(alloc, schemaVer, target, backend, vs, fs, inputsJson, matLayoutJson, mapJson);
            PipelineBuildResult pipe = BuildPipelineJson(alloc, schemaVer, prog.programKey.View(), attrsJson, bufsJson, depthJson,
                "[[\"RGBA8Unorm\",15,false,[\"One\",\"Zero\",\"Add\"],[\"One\",\"Zero\",\"Add\"]]]");

            Array<KeyJsonPair> stages(alloc), programs(alloc), pipelines(alloc), uses(alloc), cps(alloc), cus(alloc);
            Array<String> boot(alloc), scene(alloc), opt(alloc), builtins(alloc), reqVars(alloc);
            PushPair(alloc, stages, vs.variantKey.View(), vs.json.View());
            PushPair(alloc, stages, fs.variantKey.View(), fs.json.View());
            PushPair(alloc, programs, prog.programKey.View(), prog.json.View());
            PushPair(alloc, pipelines, pipe.pipelineKey.View(), pipe.json.View());
            const StringView useRowParts[7] = {
                StringView("[\""), useSrc, StringView("\",\""), useMat, StringView("\",\"main\",\"\",\"bootstrap\",0,\""),
                pipe.pipelineKey.View(), StringView("\"]")
            };
            const String useRow = Join(alloc, Span<const StringView>(useRowParts, 7u));
            PushPair(alloc, uses, "u", useRow.View());
            PushUniqueString(alloc, boot, pipe.pipelineKey.View());
            if (useSrc == StringView("builtin")) PushUniqueString(alloc, builtins, pipe.pipelineKey.View());
            PushUniqueString(alloc, reqVars, vs.variantKey.View());
            PushUniqueString(alloc, reqVars, fs.variantKey.View());

            const String json = AssembleRootManifest(alloc, schemaVer, target, backend, "neg-build",
                stages, programs, pipelines, uses, cps, cus, boot, scene, opt, builtins, reqVars);
            ShaderPackageManifest m;
            ShaderPackageDiagnostic diag{};
            Result<void> res = m.LoadFromCanonicalJson(alloc, json.View(), &diag);
            CHECK(res.IsErr());
            CHECK(diag.code == expectedCode);
        };

        const StringView kEmptyMap = StringView("{\"blocks\":[],\"metalBindings\":[],\"pairs\":[]}");
        const StringView kNoDepth = StringView("[\"Undefined\",false,\"Always\",false]");

        // Vector 1: P00 quad_inline_attr5_on_analytic_particle -> shader_pipeline (scalar/overlap!)
        expectGraphicsReject(
            3u, "web", "WebGL2", rhi::ShaderStage::Vertex, ShaderSurfaceKind::Direct,
            "[[0,\"f32\",2],[1,\"f32\",4],[2,\"f32\",2],[3,\"f32\",4],[4,\"f32\",4],[5,\"f32\",4],[6,\"u32\",1],[9,\"u32\",1]]",
            "[]", "[]", "[]", "[]", "[]", "[]", "[]", kEmptyMap,
            "[[0,0,\"Float32x2\",0],[1,0,\"Unorm8x4\",8],[2,0,\"Float32x2\",12],[3,1,\"Float32x4\",0],[4,1,\"Float32x4\",16],[5,1,\"Uint32\",0],[6,1,\"Uint32\",48],[9,1,\"Uint32\",60]]",
            "[[0,20,false],[1,64,true]]", kNoDepth, "builtin", "Runtime2D.BadAnalytic", ShaderPackageErrorCode::Pipeline);

        // Vector 2: P00 analytic_loc6_float_instead_of_uint32 -> shader_pipeline!
        expectGraphicsReject(
            3u, "web", "WebGL2", rhi::ShaderStage::Vertex, ShaderSurfaceKind::Direct,
            "[[0,\"f32\",2],[1,\"f32\",4],[2,\"f32\",2],[3,\"f32\",4],[4,\"f32\",4],[5,\"f32\",4],[6,\"u32\",1],[9,\"u32\",1]]",
            "[]", "[]", "[]", "[]", "[]", "[]", "[]", kEmptyMap,
            "[[0,0,\"Float32x2\",0],[1,0,\"Unorm8x4\",8],[2,0,\"Float32x2\",12],[3,1,\"Float32x4\",0],[4,1,\"Float32x4\",16],[5,1,\"Float32x4\",32],[6,1,\"Float32\",48],[9,1,\"Uint32\",60]]",
            "[[0,20,false],[1,64,true]]", kNoDepth, "builtin", "Runtime2D.BadLoc6", ShaderPackageErrorCode::Pipeline);

        // Vector 3: P00 analytic_stride_short_by_1_byte (63B instead of 64B) -> shader_pipeline!
        expectGraphicsReject(
            3u, "web", "WebGL2", rhi::ShaderStage::Vertex, ShaderSurfaceKind::Direct,
            "[[0,\"f32\",2],[1,\"f32\",4],[2,\"f32\",2],[3,\"f32\",4],[4,\"f32\",4],[5,\"f32\",4],[6,\"u32\",1],[9,\"u32\",1]]",
            "[]", "[]", "[]", "[]", "[]", "[]", "[]", kEmptyMap,
            "[[0,0,\"Float32x2\",0],[1,0,\"Unorm8x4\",8],[2,0,\"Float32x2\",12],[3,1,\"Float32x4\",0],[4,1,\"Float32x4\",16],[5,1,\"Float32x4\",32],[6,1,\"Uint32\",48],[9,1,\"Uint32\",60]]",
            "[[0,20,false],[1,63,true]]", kNoDepth, "builtin", "Runtime2D.ShortStride", ShaderPackageErrorCode::Pipeline);

        // Vector 4: Overlapping vertex attributes in same buffer slot -> shader_pipeline!
        expectGraphicsReject(
            3u, "web", "WebGL2", rhi::ShaderStage::Vertex, ShaderSurfaceKind::Direct,
            "[[0,\"f32\",4],[1,\"f32\",2]]",
            "[]", "[]", "[]", "[]", "[]", "[]", "[]", kEmptyMap,
            "[[0,0,\"Float32x4\",0],[1,0,\"Float32x2\",12]]",
            "[[0,24,false]]", kNoDepth, "builtin", "Runtime2D.OverlapAttr", ShaderPackageErrorCode::Pipeline);

        // Vector 5: Misaligned vertex attribute offset (offset=2 for Uint32) -> shader_pipeline!
        expectGraphicsReject(
            3u, "web", "WebGL2", rhi::ShaderStage::Vertex, ShaderSurfaceKind::Direct,
            "[[0,\"u32\",1]]",
            "[]", "[]", "[]", "[]", "[]", "[]", "[]", kEmptyMap,
            "[[0,0,\"Uint32\",2]]",
            "[[0,8,false]]", kNoDepth, "builtin", "Runtime2D.MisalignedAttr", ShaderPackageErrorCode::Pipeline);

        // Vector 6: Unused dangling vertex buffer slot -> shader_pipeline!
        expectGraphicsReject(
            3u, "web", "WebGL2", rhi::ShaderStage::Vertex, ShaderSurfaceKind::Direct,
            "[[0,\"f32\",2]]",
            "[]", "[]", "[]", "[]", "[]", "[]", "[]", kEmptyMap,
            "[[0,0,\"Float32x2\",0]]",
            "[[0,8,false],[1,16,true]]", kNoDepth, "builtin", "Runtime2D.DanglingSlot", ShaderPackageErrorCode::Pipeline);

        // Vector 7: stencilEnabled=true on D32Float (no stencil aspect) -> shader_pipeline!
        expectGraphicsReject(
            3u, "web", "WebGL2", rhi::ShaderStage::Vertex, ShaderSurfaceKind::Direct,
            "[[0,\"f32\",2]]",
            "[]", "[]", "[]", "[]", "[]", "[]", "[]", kEmptyMap,
            "[[0,0,\"Float32x2\",0]]",
            "[[0,8,false]]", "[\"D32Float\",false,\"Always\",true]", "builtin", "Runtime2D.BadStencil", ShaderPackageErrorCode::Pipeline);

        // Vector 8: Wrong RT orientation (OffscreenFbo on Fragment stage) -> shader_stage!
        expectGraphicsReject(
            3u, "web", "WebGL2", rhi::ShaderStage::Vertex, ShaderSurfaceKind::OffscreenFbo,
            "[[0,\"f32\",2]]",
            "[]", "[]", "[]", "[]", "[]", "[]", "[]", kEmptyMap,
            "[[0,0,\"Float32x2\",0]]",
            "[[0,8,false]]", kNoDepth, "builtin", "Runtime2D.BadFsOrient", ShaderPackageErrorCode::Stage);

        // Vector 9: Storage buffer on WebGL2 -> shader_target!
        expectGraphicsReject(
            3u, "web", "WebGL2", rhi::ShaderStage::Vertex, ShaderSurfaceKind::Direct,
            "[[0,\"f32\",2]]",
            "[[2,0,\"storage_buffer_ro\",16,[[\"v\",\"f32\",4,1,0,16,1,0,0,false]]]]", "[]", "[]",
            "[]", "[]", "[]",
            "[[2,0,\"storage_buffer_ro\",16,[[\"v\",\"f32\",4,1,0,16,1,0,0,false]],1]]", kEmptyMap,
            "[[0,0,\"Float32x2\",0]]",
            "[[0,8,false]]", kNoDepth, "builtin", "Runtime2D.StorageWebGL", ShaderPackageErrorCode::Target);

        // Vector 10: Writable storage buffer in Vertex stage on Vulkan -> shader_stage!
        expectGraphicsReject(
            3u, "android", "Vulkan", rhi::ShaderStage::Vertex, ShaderSurfaceKind::Direct,
            "[[0,\"f32\",2]]",
            "[[2,0,\"storage_buffer_rw\",16,[[\"v\",\"f32\",4,1,0,16,1,0,0,false]]]]", "[]", "[]",
            "[]", "[]", "[]",
            "[[2,0,\"storage_buffer_rw\",16,[[\"v\",\"f32\",4,1,0,16,1,0,0,false]],1]]", kEmptyMap,
            "[[0,0,\"Float32x2\",0]]",
            "[[0,8,false]]", kNoDepth, "builtin", "Runtime2D.WriteInVs", ShaderPackageErrorCode::Stage);

        // Vector 11: Project shaderPasses using reserved Runtime2D. prefix -> shader_coverage!
        expectGraphicsReject(
            3u, "web", "WebGL2", rhi::ShaderStage::Vertex, ShaderSurfaceKind::Direct,
            "[[0,\"f32\",2]]",
            "[]", "[]", "[]", "[]", "[]", "[]", "[]", kEmptyMap,
            "[[0,0,\"Float32x2\",0]]",
            "[[0,8,false]]", kNoDepth, "project", "Runtime2D.Spoofed", ShaderPackageErrorCode::Coverage);

        // Vector 12: ESSL uniform block / sampler name collision -> shader_program!
        expectGraphicsReject(
            3u, "web", "WebGL2", rhi::ShaderStage::Vertex, ShaderSurfaceKind::Direct,
            "[[0,\"f32\",2]]",
            "[[1,0,\"buffer\",16,[[\"v\",\"f32\",4,1,0,16,1,0,0,false]]]]", "[[1,0,\"uShared\",false]]", "[]",
            "[[0,0,\"texture\",0,[]],[0,1,\"sampler\",0,[]]]", "[]", "[[0,0,0,1,\"uShared\",false]]",
            "[[0,0,\"texture\",0,[],2],[0,1,\"sampler\",0,[],2],[1,0,\"buffer\",16,[[\"v\",\"f32\",4,1,0,16,1,0,0,false]],1]]",
            "{\"blocks\":[[1,0,0,[[1,\"uShared\",false]]]],\"metalBindings\":[],\"pairs\":[[0,0,0,1,0,[[2,\"uShared\",false]]]]}",
            "[[0,0,\"Float32x2\",0]]",
            "[[0,8,false]]", kNoDepth, "builtin", "Runtime2D.NameCollide", ShaderPackageErrorCode::Program);

        // Vector 13: P00 legacy v2 manifest rejected by strict LoadUnifiedShaderContainerV3 -> shader_schema!
        {
            StageBuildResult vs = BuildStageJson(alloc, {2u, "web", "WebGL2", 1u, rhi::ShaderStage::Vertex, "main",
                ShaderSurfaceKind::Direct, "shaders/web/WebGL2/v2.nvsh", "s.v", "t.slang", "vertexMain", "[]",
                "[[0,\"f32\",2]]", "[]", "[]", "[]", "[]", asSpan(kGlslVs)});
            StageBuildResult fs = BuildStageJson(alloc, {2u, "web", "WebGL2", 1u, rhi::ShaderStage::Fragment, "main",
                ShaderSurfaceKind::Direct, "shaders/web/WebGL2/v2.nvsh", "s.f", "t.slang", "fragmentMain", "[]",
                "[]", "[]", "[]", "[]", "[]", asSpan(kGlslFs)});
            ProgramBuildResult prog = BuildProgramJson(alloc, 2u, "web", "WebGL2", vs, fs, "[[0,\"f32\",2]]", "[]", kEmptyMap);
            PipelineBuildResult pipe = BuildPipelineJson(alloc, 2u, prog.programKey.View(), "[[0,0,\"Float32x2\",0]]", "[[0,8,false]]", kNoDepth,
                "[[\"RGBA8Unorm\",15,false,[\"One\",\"Zero\",\"Add\"],[\"One\",\"Zero\",\"Add\"]]]");
            Array<KeyJsonPair> stages(alloc), programs(alloc), pipelines(alloc), uses(alloc), cps(alloc), cus(alloc);
            Array<String> boot(alloc), scene(alloc), opt(alloc), builtins(alloc), reqVars(alloc);
            PushPair(alloc, stages, vs.variantKey.View(), vs.json.View());
            PushPair(alloc, stages, fs.variantKey.View(), fs.json.View());
            PushPair(alloc, programs, prog.programKey.View(), prog.json.View());
            PushPair(alloc, pipelines, pipe.pipelineKey.View(), pipe.json.View());
            const String uRow = Concat(alloc, StringView("[\"builtin\",\"Runtime2D.V2\",\"main\",\"\",\"bootstrap\",0,\""),
                                       Concat(alloc, pipe.pipelineKey.View(), StringView("\"]")).View());
            PushPair(alloc, uses, "u", uRow.View());
            PushUniqueString(alloc, boot, pipe.pipelineKey.View());
            PushUniqueString(alloc, builtins, pipe.pipelineKey.View());
            PushUniqueString(alloc, reqVars, vs.variantKey.View());
            PushUniqueString(alloc, reqVars, fs.variantKey.View());
            const String v2Json = AssembleRootManifest(alloc, 2u, "web", "WebGL2", "v2-legacy",
                stages, programs, pipelines, uses, cps, cus, boot, scene, opt, builtins, reqVars);

            // Standard LoadFromCanonicalJson accepts v2 (backward compatible).
            ShaderPackageManifest compat;
            CHECK(compat.LoadFromCanonicalJson(alloc, v2Json.View()).IsOk() && compat.SchemaVersion() == 2u);
            // Strict next-gen LoadUnifiedShaderContainerV3 rejects v2 with shader_schema!
            ShaderPackageManifest strictV3;
            ShaderPackageDiagnostic diag{};
            CHECK(LoadUnifiedShaderContainerV3(alloc, v2Json.View(), strictV3, &diag).IsErr());
            CHECK(diag.code == ShaderPackageErrorCode::Schema);
        }

        // Vector 14: P00 compute_storage_layout_write_read_stride_mismatch (64B compute write vs 48B VS read) -> shader_program!
        // Vector 15: Compute zero workgroup [0,1,1] -> shader_pipeline!
        // Vector 16: Compute IndirectIndexed missing capability -> shader_coverage!
        {
            const StringView bp = StringView("shaders/android/Vulkan/bad_comp.nvsh");
            const StringView kMem64 = StringView("[[\"a\",\"f32\",4,1,0,16,1,0,0,false],[\"b\",\"f32\",4,1,16,16,1,0,0,false],[\"c\",\"f32\",4,1,32,16,1,0,0,false],[\"d\",\"f32\",4,1,48,16,1,0,0,false]]");
            const StringView kMem48 = StringView("[[\"a\",\"f32\",4,1,0,16,1,0,0,false],[\"b\",\"f32\",4,1,16,16,1,0,0,false],[\"c\",\"f32\",4,1,32,16,1,0,0,false]]");
            const String kVs48 = Concat(alloc, StringView("[[2,0,\"storage_buffer_ro\",48,"), Concat(alloc, kMem48, StringView("]]")).View());
            const String kMat48 = Concat(alloc, StringView("[[2,0,\"storage_buffer_ro\",48,"), Concat(alloc, kMem48, StringView(",1]]")).View());
            const String kCs64 = Concat(alloc, StringView("[[2,0,\"storage_buffer_rw\",64,"), Concat(alloc, kMem64, StringView("]]")).View());
            const String kCsLay64 = Concat(alloc, StringView("[[2,0,\"storage_buffer_rw\",64,"), Concat(alloc, kMem64, StringView(",4]]")).View());

            StageBuildResult vs = BuildStageJson(alloc, {3u, "android", "Vulkan", 1u, rhi::ShaderStage::Vertex, "vertexMain",
                ShaderSurfaceKind::Direct, bp, "c.v", "c.slang", "vertexMain", "[]", "[[0,\"f32\",2]]", kVs48.View(), "[]", "[]", "[]", spvVs.AsSpan()});
            StageBuildResult fs = BuildStageJson(alloc, {3u, "android", "Vulkan", 1u, rhi::ShaderStage::Fragment, "fragmentMain",
                ShaderSurfaceKind::Direct, bp, "c.f", "c.slang", "fragmentMain", "[]", "[]", "[]", "[]", "[]", "[]", spvFs.AsSpan()});
            StageBuildResult cs = BuildStageJson(alloc, {3u, "android", "Vulkan", 1u, rhi::ShaderStage::Compute, "computeMain",
                ShaderSurfaceKind::Direct, bp, "c.cs", "c.slang", "computeMain", "[]", "[]", kCs64.View(), "[]", "[]", "[]", spvCs.AsSpan()});
            ProgramBuildResult prog = BuildProgramJson(alloc, 3u, "android", "Vulkan", vs, fs, "[[0,\"f32\",2]]", kMat48.View(), kEmptyMap);
            PipelineBuildResult pipe = BuildPipelineJson(alloc, 3u, prog.programKey.View(), "[[0,0,\"Float32x2\",0]]", "[[0,8,false]]", kNoDepth,
                "[[\"RGBA8Unorm\",15,false,[\"One\",\"Zero\",\"Add\"],[\"One\",\"Zero\",\"Add\"]]]");

            auto runComputeCase = [&](StringView wg, StringView caps, StringView drawMode, StringView pairedKey, ShaderPackageErrorCode expectErr) {
                ComputePipeBuildResult cp = BuildComputePipelineJson(alloc, 3u, "android", "Vulkan", cs, wg, "0", caps, kCsLay64.View(), kEmptyMap, kCs64.View());
                Array<KeyJsonPair> stages(alloc), programs(alloc), pipelines(alloc), uses(alloc), cps(alloc), cus(alloc);
                Array<String> boot(alloc), scene(alloc), opt(alloc), builtins(alloc), reqVars(alloc);
                PushPair(alloc, stages, vs.variantKey.View(), vs.json.View());
                PushPair(alloc, stages, fs.variantKey.View(), fs.json.View());
                PushPair(alloc, stages, cs.variantKey.View(), cs.json.View());
                PushPair(alloc, programs, prog.programKey.View(), prog.json.View());
                PushPair(alloc, pipelines, pipe.pipelineKey.View(), pipe.json.View());
                const String uRow = Concat(alloc, StringView("[\"builtin\",\"Runtime2D.CDraw\",\"main\",\"\",\"bootstrap\",0,\""),
                                           Concat(alloc, pipe.pipelineKey.View(), StringView("\"]")).View());
                PushPair(alloc, uses, "u", uRow.View());
                PushPair(alloc, cps, cp.computePipelineKey.View(), cp.json.View());
                const StringView cuRowParts[7] = {
                    StringView("[\"builtin\",\"Vfx.Sim\",\"step\",\"\",\"bootstrap\",\""), drawMode, StringView("\",\""),
                    pairedKey, StringView("\",\""), cp.computePipelineKey.View(), StringView("\"]")
                };
                const String cuRow = Join(alloc, Span<const StringView>(cuRowParts, 7u));
                PushPair(alloc, cus, "c", cuRow.View());
                PushUniqueString(alloc, boot, pipe.pipelineKey.View());
                PushUniqueString(alloc, builtins, pipe.pipelineKey.View());
                PushUniqueString(alloc, reqVars, vs.variantKey.View());
                PushUniqueString(alloc, reqVars, fs.variantKey.View());
                PushUniqueString(alloc, reqVars, cs.variantKey.View());
                const String json = AssembleRootManifest(alloc, 3u, "android", "Vulkan", "bad-comp",
                    stages, programs, pipelines, uses, cps, cus, boot, scene, opt, builtins, reqVars);
                ShaderPackageManifest m;
                ShaderPackageDiagnostic diag{};
                CHECK(m.LoadFromCanonicalJson(alloc, json.View(), &diag).IsErr());
                CHECK(diag.code == expectErr);
            };

            // 64B compute write vs 48B graphics VS read -> shader_program!
            runComputeCase("[64,1,1]", "[\"Compute\",\"StorageBuffer\"]", "DirectInstanced", pipe.pipelineKey.View(), ShaderPackageErrorCode::Program);
            // Zero workgroup [0,1,1] -> shader_pipeline!
            runComputeCase("[0,1,1]", "[\"Compute\",\"StorageBuffer\"]", "DirectInstanced", "", ShaderPackageErrorCode::Pipeline);
            // Oversized workgroup [32,32,2] = 2048 > 1024 -> shader_pipeline!
            runComputeCase("[32,32,2]", "[\"Compute\",\"StorageBuffer\"]", "DirectInstanced", "", ShaderPackageErrorCode::Pipeline);
            // Missing StorageBuffer capability -> shader_pipeline!
            runComputeCase("[64,1,1]", "[\"Compute\"]", "DirectInstanced", "", ShaderPackageErrorCode::Pipeline);
            // IndirectIndexed drawMode without IndirectIndexed capability -> shader_coverage!
            runComputeCase("[64,1,1]", "[\"Compute\",\"StorageBuffer\"]", "IndirectIndexed", "", ShaderPackageErrorCode::Coverage);
        }

        // Vector 17: Direct standalone range/width/curve contract validators (P00 & V02 & particle-analytic).
        // Integer attribute width checks:
        CHECK(ValidateIntegerAttributeWidth(PackageVertexFormat::Uint32, ReflectionScalar::U32, 1u, 32u).IsOk());
        CHECK(ValidateIntegerAttributeWidth(PackageVertexFormat::Float32, ReflectionScalar::U32, 1u, 32u).IsErr());
        CHECK(ValidateIntegerAttributeWidth(PackageVertexFormat::Uint8x4, ReflectionScalar::U32, 4u, 32u).IsErr());
        CHECK(ValidateIntegerAttributeWidth(PackageVertexFormat::Uint16x2, ReflectionScalar::U32, 2u, 32u).IsErr());
        // Vertex stream byte-range checks (64B analytic birth stream, 1B short & overflow):
        CHECK(ValidateVertexStreamRange(512u, 64u, 64u, 7u).IsOk());
        CHECK(ValidateVertexStreamRange(511u, 64u, 64u, 7u).IsErr()); // 1B short!
        CHECK(ValidateVertexStreamRange(512u, 0u, 63u, 1u).IsErr());  // non-4B-aligned stride!
        CHECK(ValidateVertexStreamRange(UINT64_MAX, 64u, 64u, UINT32_MAX).IsOk()); // fits in 64-bit
        // Param page bounds preflight (V02: 2 texels wide = 32B/row, 128 rows tall, 100 written rows [0..99]):
        CHECK(ValidateParamPageRange(2u, 128u, 32u, 100u, 0u, 100u).IsOk());
        CHECK(ValidateParamPageRange(2u, 128u, 32u, 100u, 100u, 1u).IsErr()); // row 100 unwritten -> REJECT!
        CHECK(ValidateParamPageRange(2u, 128u, 32u, 129u, 0u, 1u).IsErr());   // written > height -> REJECT!
        CHECK(ValidateParamPageRange(2u, 128u, 24u, 100u, 0u, 1u).IsErr());   // wrong bytesPerRow -> REJECT!
        // Curve texture contract (256x8 R32Float, 1..64 records/row):
        CHECK(ValidateCurveTextureContract(256u, 8u, rhi::Format::R32Float, 0u, 2u).IsOk());
        CHECK(ValidateCurveTextureContract(256u, 8u, rhi::Format::R32Float, 4u, 64u).IsOk());
        CHECK(ValidateCurveTextureContract(256u, 8u, rhi::Format::RGBA8Unorm, 0u, 2u).IsErr());
        CHECK(ValidateCurveTextureContract(128u, 8u, rhi::Format::R32Float, 0u, 2u).IsErr());
        CHECK(ValidateCurveTextureContract(256u, 6u, rhi::Format::R32Float, 0u, 2u).IsErr()); // non-POT height
        CHECK(ValidateCurveTextureContract(256u, 8u, rhi::Format::R32Float, 8u, 2u).IsErr()); // row OOB
        CHECK(ValidateCurveTextureContract(256u, 8u, rhi::Format::R32Float, 0u, 65u).IsErr()); // > 64 records
    }
    CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    printf("P02-T04 PASS mismatch_and_rejection_vectors leaks=%" PRIu64 "\n", heap.ActiveCount());
}

// ---------------------------------------------------------------------------
// T05: Verifier Audit Regressions (Metal v3 compute/storage, multi-SSBO pairing,
//      and P02<->P08 ambiguity-key parity on stencilEnabled & pairedGraphics)
// ---------------------------------------------------------------------------
void TestT05VerifierAuditRegressions() noexcept {
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        const uint8_t kMtlLib[8] = {'M', 'T', 'L', 'B', 1u, 0u, 0u, 0u};
        const Span<const uint8_t> mtlBytes(kMtlLib, sizeof(kMtlLib));
        const StringView kMtlBundle = StringView("shaders/ios/Metal/vfx_compute.nvsh");
        const StringView kMem64 = StringView("[[\"a\",\"f32\",4,1,0,16,1,0,0,false],[\"b\",\"f32\",4,1,16,16,1,0,0,false],[\"c\",\"f32\",4,1,32,16,1,0,0,false],[\"d\",\"f32\",4,1,48,16,1,0,0,false]]");
        const StringView kMem48 = StringView("[[\"a\",\"f32\",4,1,0,16,1,0,0,false],[\"b\",\"f32\",4,1,16,16,1,0,0,false],[\"c\",\"f32\",4,1,32,16,1,0,0,false]]");
        const StringView kColorOpaque = StringView("[[\"RGBA8Unorm\",15,false,[\"One\",\"Zero\",\"Add\"],[\"One\",\"Zero\",\"Add\"]]]");
        const StringView kNoDepth = StringView("[\"Undefined\",false,\"Always\",false]");

        // 1. iOS/Metal v3 unified compute + VS storage_buffer_ro + CS storage_buffer_rw & storage_texture_rw!
        {
            const String vsRes = Concat(alloc, StringView("[[1,0,\"buffer\",32,[[\"vp\",\"f32\",4,1,0,16,1,0,0,false],[\"vp2\",\"f32\",4,1,16,16,1,0,0,false]]],[2,0,\"storage_buffer_ro\",64,"),
                                        Concat(alloc, kMem64, StringView("]]")).View());
            const StringView vsMetal = StringView("[[1,0,0,\"buffer\",2],[2,0,0,\"buffer\",3]]");
            const String csRes = Concat(alloc, StringView("[[1,0,\"buffer\",32,[[\"s\",\"u32\",4,1,0,16,1,0,0,false],[\"dt\",\"f32\",4,1,16,16,1,0,0,false]]],[2,0,\"storage_buffer_rw\",64,"),
                                        Concat(alloc, kMem64, StringView("],[2,1,\"storage_texture_rw\",0,[]]]")).View());
            const StringView csMetal = StringView("[[1,0,0,\"buffer\",0],[2,0,0,\"buffer\",1],[2,1,0,\"texture\",0]]");
            const String csWritable = Concat(alloc, StringView("[[2,0,\"storage_buffer_rw\",64,"),
                                             Concat(alloc, kMem64, StringView("],[2,1,\"storage_texture_rw\",0,[]]]")).View());

            StageBuildResult vs = BuildStageJson(alloc, {3u, "ios", "Metal", 2u, rhi::ShaderStage::Vertex, "vs_0",
                ShaderSurfaceKind::Direct, kMtlBundle, "Mtl.draw.v", "m.slang", "vertexMain",
                "[]", "[[0,\"f32\",2]]", vsRes.View(), "[[1,0,\"VpUBO\",false]]", "[]", vsMetal, mtlBytes});
            StageBuildResult fs = BuildStageJson(alloc, {3u, "ios", "Metal", 2u, rhi::ShaderStage::Fragment, "fs_0",
                ShaderSurfaceKind::Direct, kMtlBundle, "Mtl.draw.f", "m.slang", "fragmentMain",
                "[]", "[]", "[]", "[]", "[]", "[]", mtlBytes});
            StageBuildResult cs = BuildStageJson(alloc, {3u, "ios", "Metal", 2u, rhi::ShaderStage::Compute, "cs_0",
                ShaderSurfaceKind::Direct, kMtlBundle, "Mtl.sim.c", "m.slang", "computeMain",
                "[]", "[]", csRes.View(), "[[1,0,\"SimUBO\",false]]", "[]", csMetal, mtlBytes});

            const String matLay = Concat(alloc, StringView("[[1,0,\"buffer\",32,[[\"vp\",\"f32\",4,1,0,16,1,0,0,false],[\"vp2\",\"f32\",4,1,16,16,1,0,0,false]],1],[2,0,\"storage_buffer_ro\",64,"),
                                         Concat(alloc, kMem64, StringView(",1]]")).View());
            const StringView gfxMap = StringView("{\"blocks\":[[1,0,0,[[1,\"VpUBO\",false]]]],\"metalBindings\":[[1,1,0,0,\"buffer\",2],[1,2,0,0,\"buffer\",3]],\"pairs\":[]}");
            const String csLay = Concat(alloc, StringView("[[1,0,\"buffer\",32,[[\"s\",\"u32\",4,1,0,16,1,0,0,false],[\"dt\",\"f32\",4,1,16,16,1,0,0,false]],4],[2,0,\"storage_buffer_rw\",64,"),
                                        Concat(alloc, kMem64, StringView(",4],[2,1,\"storage_texture_rw\",0,[],4]]")).View());
            const StringView csMap = StringView("{\"blocks\":[[1,0,0,[[4,\"SimUBO\",false]]]],\"metalBindings\":[[4,1,0,0,\"buffer\",0],[4,2,0,0,\"buffer\",1],[4,2,1,0,\"texture\",0]],\"pairs\":[]}");

            ProgramBuildResult prog = BuildProgramJson(alloc, 3u, "ios", "Metal", vs, fs, "[[0,\"f32\",2]]", matLay.View(), gfxMap);
            PipelineBuildResult pipe = BuildPipelineJson(alloc, 3u, prog.programKey.View(), "[[0,0,\"Float32x2\",0]]", "[[0,8,false]]", kNoDepth, kColorOpaque);
            ComputePipeBuildResult cp = BuildComputePipelineJson(alloc, 3u, "ios", "Metal", cs, "[64,1,1]", "0",
                "[\"Compute\",\"StorageBuffer\",\"StorageTexture\"]", csLay.View(), csMap, csWritable.View());

            Array<KeyJsonPair> stages(alloc), programs(alloc), pipelines(alloc), uses(alloc), cps(alloc), cus(alloc);
            Array<String> boot(alloc), scene(alloc), opt(alloc), builtins(alloc), reqVars(alloc);
            PushPair(alloc, stages, vs.variantKey.View(), vs.json.View());
            PushPair(alloc, stages, fs.variantKey.View(), fs.json.View());
            PushPair(alloc, stages, cs.variantKey.View(), cs.json.View());
            PushPair(alloc, programs, prog.programKey.View(), prog.json.View());
            PushPair(alloc, pipelines, pipe.pipelineKey.View(), pipe.json.View());
            const StringView uParts[3] = {StringView("[\"builtin\",\"Runtime2D.MtlDraw\",\"main\",\"\",\"bootstrap\",0,\""), pipe.pipelineKey.View(), StringView("\"]")};
            PushPair(alloc, uses, "u", Join(alloc, Span<const StringView>(uParts, 3u)).View());
            PushPair(alloc, cps, cp.computePipelineKey.View(), cp.json.View());
            const StringView cuParts[5] = {StringView("[\"builtin\",\"Vfx.MtlSim\",\"step\",\"\",\"bootstrap\",\"DirectInstanced\",\""),
                pipe.pipelineKey.View(), StringView("\",\""), cp.computePipelineKey.View(), StringView("\"]")};
            PushPair(alloc, cus, "c", Join(alloc, Span<const StringView>(cuParts, 5u)).View());
            PushUniqueString(alloc, boot, pipe.pipelineKey.View());
            PushUniqueString(alloc, builtins, pipe.pipelineKey.View());
            PushUniqueString(alloc, reqVars, vs.variantKey.View());
            PushUniqueString(alloc, reqVars, fs.variantKey.View());
            PushUniqueString(alloc, reqVars, cs.variantKey.View());

            const String mtlJson = AssembleRootManifest(alloc, 3u, "ios", "Metal", "mtl-v3",
                stages, programs, pipelines, uses, cps, cus, boot, scene, opt, builtins, reqVars);
            ShaderPackageManifest mtlManifest;
            ShaderPackageDiagnostic diag{};
            CHECK(LoadUnifiedShaderContainerV3(alloc, mtlJson.View(), mtlManifest, &diag).IsOk());
            CHECK(mtlManifest.ComputePipelineCount() == 1u && mtlManifest.ComputeUseCount() == 1u);
            CHECK(ValidateComputeGraphicsPairing(mtlManifest, 0u, 0u, &diag).IsOk());

            // Negative: Metal metalBindings using wrong wire kind ("texture" for storage_buffer_rw) -> shader_stage!
            StageBuildResult badCs = BuildStageJson(alloc, {3u, "ios", "Metal", 2u, rhi::ShaderStage::Compute, "cs_0",
                ShaderSurfaceKind::Direct, kMtlBundle, "Mtl.sim.c", "m.slang", "computeMain",
                "[]", "[]", csRes.View(), "[[1,0,\"SimUBO\",false]]", "[]",
                "[[1,0,0,\"buffer\",0],[2,0,0,\"texture\",0],[2,1,0,\"texture\",1]]", mtlBytes});
            const StringView badCsMap = StringView("{\"blocks\":[[1,0,0,[[4,\"SimUBO\",false]]]],\"metalBindings\":[[4,1,0,0,\"buffer\",0],[4,2,0,0,\"texture\",0],[4,2,1,0,\"texture\",1]],\"pairs\":[]}");
            ComputePipeBuildResult badCp = BuildComputePipelineJson(alloc, 3u, "ios", "Metal", badCs, "[64,1,1]", "0",
                "[\"Compute\",\"StorageBuffer\",\"StorageTexture\"]", csLay.View(), badCsMap, csWritable.View());
            Array<KeyJsonPair> bStages(alloc), bCps(alloc), bCus(alloc);
            Array<String> bReq(alloc);
            PushPair(alloc, bStages, vs.variantKey.View(), vs.json.View());
            PushPair(alloc, bStages, fs.variantKey.View(), fs.json.View());
            PushPair(alloc, bStages, badCs.variantKey.View(), badCs.json.View());
            PushPair(alloc, bCps, badCp.computePipelineKey.View(), badCp.json.View());
            const StringView bCuParts[5] = {StringView("[\"builtin\",\"Vfx.MtlSim\",\"step\",\"\",\"bootstrap\",\"DirectInstanced\",\""),
                pipe.pipelineKey.View(), StringView("\",\""), badCp.computePipelineKey.View(), StringView("\"]")};
            PushPair(alloc, bCus, "c", Join(alloc, Span<const StringView>(bCuParts, 5u)).View());
            PushUniqueString(alloc, bReq, vs.variantKey.View());
            PushUniqueString(alloc, bReq, fs.variantKey.View());
            PushUniqueString(alloc, bReq, badCs.variantKey.View());
            const String badMtlJson = AssembleRootManifest(alloc, 3u, "ios", "Metal", "mtl-v3-bad",
                bStages, programs, pipelines, uses, bCps, bCus, boot, scene, opt, builtins, bReq);
            ShaderPackageManifest badMtlManifest;
            CHECK(LoadUnifiedShaderContainerV3(alloc, badMtlJson.View(), badMtlManifest, &diag).IsErr());
            CHECK(diag.code == ShaderPackageErrorCode::Stage);
        }

        // 2. Paired VS with 1st matching storage_buffer_ro (64B @ (2,0)) AND 2nd unmatched storage_buffer_ro (48B @ (2,1)) -> REJECT!
        {
            Array<uint8_t> spvVs(alloc), spvFs(alloc), spvCs(alloc);
            MakeMinimalSpirv13(spvVs, 31u);
            MakeMinimalSpirv13(spvFs, 32u);
            MakeMinimalSpirv13(spvCs, 33u);
            const StringView bp = StringView("shaders/android/Vulkan/audit_pair.nvsh");
            const StringView kEmptyMap = StringView("{\"blocks\":[],\"metalBindings\":[],\"pairs\":[]}");

            const String vsTwoRo = Concat(alloc,
                Concat(alloc, StringView("[[2,0,\"storage_buffer_ro\",64,"), Concat(alloc, kMem64, StringView("],[2,1,\"storage_buffer_ro\",48,")).View()).View(),
                Concat(alloc, kMem48, StringView("]]")).View());
            const String matTwoRo = Concat(alloc,
                Concat(alloc, StringView("[[2,0,\"storage_buffer_ro\",64,"), Concat(alloc, kMem64, StringView(",1],[2,1,\"storage_buffer_ro\",48,")).View()).View(),
                Concat(alloc, kMem48, StringView(",1]]")).View());
            const String csOneRw = Concat(alloc, StringView("[[2,0,\"storage_buffer_rw\",64,"), Concat(alloc, kMem64, StringView("]]")).View());
            const String csOneLay = Concat(alloc, StringView("[[2,0,\"storage_buffer_rw\",64,"), Concat(alloc, kMem64, StringView(",4]]")).View());

            StageBuildResult vs = BuildStageJson(alloc, {3u, "android", "Vulkan", 1u, rhi::ShaderStage::Vertex, "vertexMain",
                ShaderSurfaceKind::Direct, bp, "p.v", "p.slang", "vertexMain", "[]", "[[0,\"f32\",2]]", vsTwoRo.View(), "[]", "[]", "[]", spvVs.AsSpan()});
            StageBuildResult fs = BuildStageJson(alloc, {3u, "android", "Vulkan", 1u, rhi::ShaderStage::Fragment, "fragmentMain",
                ShaderSurfaceKind::Direct, bp, "p.f", "p.slang", "fragmentMain", "[]", "[]", "[]", "[]", "[]", "[]", spvFs.AsSpan()});
            StageBuildResult cs = BuildStageJson(alloc, {3u, "android", "Vulkan", 1u, rhi::ShaderStage::Compute, "computeMain",
                ShaderSurfaceKind::Direct, bp, "p.cs", "p.slang", "computeMain", "[]", "[]", csOneRw.View(), "[]", "[]", "[]", spvCs.AsSpan()});
            ProgramBuildResult prog = BuildProgramJson(alloc, 3u, "android", "Vulkan", vs, fs, "[[0,\"f32\",2]]", matTwoRo.View(), kEmptyMap);
            PipelineBuildResult pipe = BuildPipelineJson(alloc, 3u, prog.programKey.View(), "[[0,0,\"Float32x2\",0]]", "[[0,8,false]]", kNoDepth, kColorOpaque);
            ComputePipeBuildResult cp = BuildComputePipelineJson(alloc, 3u, "android", "Vulkan", cs, "[64,1,1]", "0",
                "[\"Compute\",\"StorageBuffer\"]", csOneLay.View(), kEmptyMap, csOneRw.View());

            Array<KeyJsonPair> stages(alloc), programs(alloc), pipelines(alloc), uses(alloc), cps(alloc), cus(alloc);
            Array<String> boot(alloc), scene(alloc), opt(alloc), builtins(alloc), reqVars(alloc);
            PushPair(alloc, stages, vs.variantKey.View(), vs.json.View());
            PushPair(alloc, stages, fs.variantKey.View(), fs.json.View());
            PushPair(alloc, stages, cs.variantKey.View(), cs.json.View());
            PushPair(alloc, programs, prog.programKey.View(), prog.json.View());
            PushPair(alloc, pipelines, pipe.pipelineKey.View(), pipe.json.View());
            const StringView uParts[3] = {StringView("[\"builtin\",\"Runtime2D.DualRo\",\"main\",\"\",\"bootstrap\",0,\""), pipe.pipelineKey.View(), StringView("\"]")};
            PushPair(alloc, uses, "u", Join(alloc, Span<const StringView>(uParts, 3u)).View());
            PushPair(alloc, cps, cp.computePipelineKey.View(), cp.json.View());
            const StringView cuParts[5] = {StringView("[\"builtin\",\"Vfx.OneRw\",\"step\",\"\",\"bootstrap\",\"DirectInstanced\",\""),
                pipe.pipelineKey.View(), StringView("\",\""), cp.computePipelineKey.View(), StringView("\"]")};
            PushPair(alloc, cus, "c", Join(alloc, Span<const StringView>(cuParts, 5u)).View());
            PushUniqueString(alloc, boot, pipe.pipelineKey.View());
            PushUniqueString(alloc, builtins, pipe.pipelineKey.View());
            PushUniqueString(alloc, reqVars, vs.variantKey.View());
            PushUniqueString(alloc, reqVars, fs.variantKey.View());
            PushUniqueString(alloc, reqVars, cs.variantKey.View());

            const String json = AssembleRootManifest(alloc, 3u, "android", "Vulkan", "audit-unmatched-ro",
                stages, programs, pipelines, uses, cps, cus, boot, scene, opt, builtins, reqVars);
            ShaderPackageManifest m;
            ShaderPackageDiagnostic diag{};
            CHECK(LoadUnifiedShaderContainerV3(alloc, json.View(), m, &diag).IsErr());
            CHECK(diag.code == ShaderPackageErrorCode::Program);
        }

        // 3. P02<->P08 parity: (a) two D24UnormS8Uint uses differing ONLY by stencilEnabled (false vs true), AND
        //    (b) two computeUses for same (material, pass, drawMode) differing ONLY by pairedGraphicsPipelineKey!
        {
            Array<uint8_t> spvVs(alloc), spvFs(alloc), spvCsA(alloc), spvCsB(alloc);
            MakeMinimalSpirv13(spvVs, 41u);
            MakeMinimalSpirv13(spvFs, 42u);
            MakeMinimalSpirv13(spvCsA, 43u);
            MakeMinimalSpirv13(spvCsB, 44u);
            const StringView bp = StringView("shaders/android/Vulkan/audit_parity.nvsh");
            const StringView kEmptyMap = StringView("{\"blocks\":[],\"metalBindings\":[],\"pairs\":[]}");

            const String vsRo = Concat(alloc, StringView("[[2,0,\"storage_buffer_ro\",64,"), Concat(alloc, kMem64, StringView("]]")).View());
            const String matRo = Concat(alloc, StringView("[[2,0,\"storage_buffer_ro\",64,"), Concat(alloc, kMem64, StringView(",1]]")).View());
            const String csRw = Concat(alloc, StringView("[[2,0,\"storage_buffer_rw\",64,"), Concat(alloc, kMem64, StringView("]]")).View());
            const String csLay = Concat(alloc, StringView("[[2,0,\"storage_buffer_rw\",64,"), Concat(alloc, kMem64, StringView(",4]]")).View());

            StageBuildResult vs = BuildStageJson(alloc, {3u, "android", "Vulkan", 1u, rhi::ShaderStage::Vertex, "vertexMain",
                ShaderSurfaceKind::Direct, bp, "par.v", "par.slang", "vertexMain", "[]", "[[0,\"f32\",2]]", vsRo.View(), "[]", "[]", "[]", spvVs.AsSpan()});
            StageBuildResult fs = BuildStageJson(alloc, {3u, "android", "Vulkan", 1u, rhi::ShaderStage::Fragment, "fragmentMain",
                ShaderSurfaceKind::Direct, bp, "par.f", "par.slang", "fragmentMain", "[]", "[]", "[]", "[]", "[]", "[]", spvFs.AsSpan()});
            StageBuildResult csA = BuildStageJson(alloc, {3u, "android", "Vulkan", 1u, rhi::ShaderStage::Compute, "computeMain",
                ShaderSurfaceKind::Direct, bp, "par.csA", "par.slang", "computeMain", "[]", "[]", csRw.View(), "[]", "[]", "[]", spvCsA.AsSpan()});
            StageBuildResult csB = BuildStageJson(alloc, {3u, "android", "Vulkan", 1u, rhi::ShaderStage::Compute, "computeMain",
                ShaderSurfaceKind::Direct, bp, "par.csB", "par.slang", "computeMain", "[]", "[]", csRw.View(), "[]", "[]", "[]", spvCsB.AsSpan()});

            ProgramBuildResult prog = BuildProgramJson(alloc, 3u, "android", "Vulkan", vs, fs, "[[0,\"f32\",2]]", matRo.View(), kEmptyMap);
            PipelineBuildResult pipeNoStencil = BuildPipelineJson(alloc, 3u, prog.programKey.View(), "[[0,0,\"Float32x2\",0]]", "[[0,8,false]]",
                "[\"D24UnormS8Uint\",false,\"Always\",false]", kColorOpaque);
            PipelineBuildResult pipeWithStencil = BuildPipelineJson(alloc, 3u, prog.programKey.View(), "[[0,0,\"Float32x2\",0]]", "[[0,8,false]]",
                "[\"D24UnormS8Uint\",false,\"Always\",true]", kColorOpaque);
            ComputePipeBuildResult cpA = BuildComputePipelineJson(alloc, 3u, "android", "Vulkan", csA, "[64,1,1]", "0",
                "[\"Compute\",\"StorageBuffer\"]", csLay.View(), kEmptyMap, csRw.View());
            ComputePipeBuildResult cpB = BuildComputePipelineJson(alloc, 3u, "android", "Vulkan", csB, "[64,1,1]", "0",
                "[\"Compute\",\"StorageBuffer\"]", csLay.View(), kEmptyMap, csRw.View());

            Array<KeyJsonPair> stages(alloc), programs(alloc), pipelines(alloc), uses(alloc), cps(alloc), cus(alloc);
            Array<String> boot(alloc), scene(alloc), opt(alloc), builtins(alloc), reqVars(alloc);
            PushPair(alloc, stages, vs.variantKey.View(), vs.json.View());
            PushPair(alloc, stages, fs.variantKey.View(), fs.json.View());
            PushPair(alloc, stages, csA.variantKey.View(), csA.json.View());
            PushPair(alloc, stages, csB.variantKey.View(), csB.json.View());
            PushPair(alloc, programs, prog.programKey.View(), prog.json.View());
            PushPair(alloc, pipelines, pipeNoStencil.pipelineKey.View(), pipeNoStencil.json.View());
            PushPair(alloc, pipelines, pipeWithStencil.pipelineKey.View(), pipeWithStencil.json.View());
            const StringView u1Parts[3] = {StringView("[\"builtin\",\"Runtime2D.StencilParity\",\"main\",\"\",\"bootstrap\",0,\""), pipeNoStencil.pipelineKey.View(), StringView("\"]")};
            const StringView u2Parts[3] = {StringView("[\"builtin\",\"Runtime2D.StencilParity\",\"main\",\"\",\"bootstrap\",0,\""), pipeWithStencil.pipelineKey.View(), StringView("\"]")};
            const String u1 = Join(alloc, Span<const StringView>(u1Parts, 3u));
            const String u2 = Join(alloc, Span<const StringView>(u2Parts, 3u));
            PushPair(alloc, uses, pipeNoStencil.pipelineKey.View(), u1.View());
            PushPair(alloc, uses, pipeWithStencil.pipelineKey.View(), u2.View());

            PushPair(alloc, cps, cpA.computePipelineKey.View(), cpA.json.View());
            PushPair(alloc, cps, cpB.computePipelineKey.View(), cpB.json.View());
            const StringView cu1Parts[5] = {StringView("[\"builtin\",\"Vfx.Parity\",\"step\",\"\",\"bootstrap\",\"DirectInstanced\",\""),
                pipeNoStencil.pipelineKey.View(), StringView("\",\""), cpA.computePipelineKey.View(), StringView("\"]")};
            const StringView cu2Parts[5] = {StringView("[\"builtin\",\"Vfx.Parity\",\"step\",\"\",\"bootstrap\",\"DirectInstanced\",\""),
                pipeWithStencil.pipelineKey.View(), StringView("\",\""), cpB.computePipelineKey.View(), StringView("\"]")};
            const String cu1 = Join(alloc, Span<const StringView>(cu1Parts, 5u));
            const String cu2 = Join(alloc, Span<const StringView>(cu2Parts, 5u));
            PushPair(alloc, cus, pipeNoStencil.pipelineKey.View(), cu1.View());
            PushPair(alloc, cus, pipeWithStencil.pipelineKey.View(), cu2.View());

            PushUniqueString(alloc, boot, pipeNoStencil.pipelineKey.View());
            PushUniqueString(alloc, boot, pipeWithStencil.pipelineKey.View());
            PushUniqueString(alloc, builtins, pipeNoStencil.pipelineKey.View());
            PushUniqueString(alloc, builtins, pipeWithStencil.pipelineKey.View());
            PushUniqueString(alloc, reqVars, vs.variantKey.View());
            PushUniqueString(alloc, reqVars, fs.variantKey.View());
            PushUniqueString(alloc, reqVars, csA.variantKey.View());
            PushUniqueString(alloc, reqVars, csB.variantKey.View());

            const String json = AssembleRootManifest(alloc, 3u, "android", "Vulkan", "audit-parity",
                stages, programs, pipelines, uses, cps, cus, boot, scene, opt, builtins, reqVars);
            ShaderPackageManifest m;
            ShaderPackageDiagnostic diag{};
            CHECK(LoadUnifiedShaderContainerV3(alloc, json.View(), m, &diag).IsOk());
            CHECK(m.PipelineCount() == 2u && m.UseCount() == 2u && m.ComputePipelineCount() == 2u && m.ComputeUseCount() == 2u);
        }
    }
    CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    printf("P02-T05 PASS verifier_audit_regressions leaks=%" PRIu64 "\n", heap.ActiveCount());
}

// ---------------------------------------------------------------------------
// T06: NVSH v1 / v2 Binary Container Truncation, Corruption, Alignment & Inspector Bounds
// ---------------------------------------------------------------------------
void PutLe16(uint8_t* p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xffu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xffu);
}

void PutLe32(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xffu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xffu);
    p[2] = static_cast<uint8_t>((v >> 16u) & 0xffu);
    p[3] = static_cast<uint8_t>((v >> 24u) & 0xffu);
}

void PutLe64(uint8_t* p, uint64_t v) noexcept {
    PutLe32(p, static_cast<uint32_t>(v & 0xffffffffu));
    PutLe32(p + 4u, static_cast<uint32_t>((v >> 32u) & 0xffffffffu));
}

[[nodiscard]] uint32_t GetLe32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8u) |
           (static_cast<uint32_t>(p[2]) << 16u) | (static_cast<uint32_t>(p[3]) << 24u);
}

void RecomputeNvshBundleSha256(Array<uint8_t>& buf) noexcept {
    if (buf.Size() < kShaderBundleHeaderSize) {
        return;
    }
    constexpr size_t kChecksumOff = 56u;
    Sha256Hasher h;
    h.Update(buf.Data(), kChecksumOff);
    const uint8_t zeros[kSha256Size]{};
    h.Update(zeros, kSha256Size);
    if (buf.Size() > kChecksumOff + kSha256Size) {
        h.Update(buf.Data() + kChecksumOff + kSha256Size, buf.Size() - (kChecksumOff + kSha256Size));
    }
    const Digest32 d = h.Finalize();
    memcpy(buf.Data() + kChecksumOff, d.bytes, kSha256Size);
}

void AppendZeroBytes(Array<uint8_t>& buf, size_t n) noexcept {
    (void)buf.Reserve(buf.Size() + n);
    for (size_t i = 0u; i < n; ++i) {
        (void)buf.TryPushBack(0u);
    }
}

void AppendRawBytes(Array<uint8_t>& buf, const void* src, size_t n) noexcept {
    const uint8_t* p = static_cast<const uint8_t*>(src);
    (void)buf.Reserve(buf.Size() + n);
    for (size_t i = 0u; i < n; ++i) {
        (void)buf.TryPushBack(p[i]);
    }
}

// Builds a minimal valid iPhoneOS arm64 MTLB binary containing the named functions.
struct MtlbFuncSpec {
    StringView name;
    uint8_t type; // 0=vertex, 1=fragment, 2=compute
};

void BuildMinimalMtlb(AllocatorContext alloc,
                      uint32_t minIos,
                      uint32_t msl,
                      Span<const MtlbFuncSpec> funcs,
                      Array<uint8_t>& out,
                      uint8_t platformByte = 0x82u) noexcept {
    out.Clear();
    Array<uint8_t> table(alloc);
    for (size_t i = 0u; i < funcs.Size(); ++i) {
        const StringView nm = funcs[i].name;
        // Record: u32 totalBytes + NAME(6+len+1) + TYPE(6+1) + VERS(6+8) + ENDT(4)
        const uint16_t namePayload = static_cast<uint16_t>(nm.Size() + 1u);
        const uint32_t recBytes = 4u + (6u + namePayload) + (6u + 1u) + (6u + 8u) + 4u;
        const size_t start = table.Size();
        AppendZeroBytes(table, recBytes);
        uint8_t* r = table.Data() + start;
        PutLe32(r + 0u, recBytes);
        size_t c = 4u;
        memcpy(r + c, "NAME", 4u);
        PutLe16(r + c + 4u, namePayload);
        memcpy(r + c + 6u, nm.Data(), nm.Size());
        r[c + 6u + nm.Size()] = 0u;
        c += 6u + namePayload;

        memcpy(r + c, "TYPE", 4u);
        PutLe16(r + c + 4u, 1u);
        r[c + 6u] = funcs[i].type;
        c += 7u;

        memcpy(r + c, "VERS", 4u);
        PutLe16(r + c + 4u, 8u);
        PutLe16(r + c + 6u, 2u); // AIR major
        PutLe16(r + c + 8u, 4u); // AIR minor
        PutLe16(r + c + 10u, static_cast<uint16_t>(msl >> 16u));
        PutLe16(r + c + 12u, static_cast<uint16_t>((msl >> 8u) & 0xffu));
        c += 14u;

        memcpy(r + c, "ENDT", 4u);
    }

    const uint64_t funcStart = 88u;
    const uint64_t funcLen = table.Size();
    const uint64_t modStart = funcStart + 4u + funcLen;
    const uint64_t modLen = 8u;
    const uint64_t totalSize = modStart + modLen;

    AppendZeroBytes(out, static_cast<size_t>(totalSize));
    uint8_t* p = out.Data();
    memcpy(p + 0u, "MTLB", 4u);
    PutLe16(p + 4u, 1u);
    p[10u] = 0u;
    p[11u] = platformByte; // 0x82 = 64-bit iPhoneOS
    PutLe16(p + 12u, static_cast<uint16_t>(minIos >> 16u));
    p[14u] = static_cast<uint8_t>((minIos >> 8u) & 0xffu);
    p[15u] = static_cast<uint8_t>(minIos & 0xffu);
    PutLe64(p + 16u, totalSize);
    PutLe64(p + 24u, funcStart);
    PutLe64(p + 32u, funcLen);
    PutLe64(p + 72u, modStart);
    PutLe64(p + 80u, modLen);

    PutLe32(p + funcStart, static_cast<uint32_t>(funcs.Size()));
    if (!table.IsEmpty()) {
        memcpy(p + funcStart + 4u, table.Data(), table.Size());
    }
    memcpy(p + modStart, "BC\xC0\xDE\x01\x02\x03\x04", 8u);
}

struct NvshV2StageRowSpec {
    Digest32 key{};
    Digest32 layoutSha{};
    Digest32 reflSha{};
    rhi::ShaderStage stage = rhi::ShaderStage::Vertex;
    ShaderSurfaceKind surfaceKind = ShaderSurfaceKind::Direct;
    uint32_t libraryIndex = 0u;
    StringView entryPoint{};
    Span<const MetalBindingRemap> bindings{};
};

void BuildMinimalNvshV2(AllocatorContext alloc,
                        uint32_t minIos,
                        uint32_t msl,
                        Span<const NvshV2StageRowSpec> stageSpecs,
                        Span<const uint8_t> mtlbPayload,
                        Array<uint8_t>& outBytes) noexcept {
    outBytes.Clear();
    const uint32_t stageCount = static_cast<uint32_t>(stageSpecs.Size());
    const uint32_t libCount = 1u;
    uint32_t mapCount = 0u;
    uint32_t namesLen = 0u;
    for (uint32_t i = 0u; i < stageCount; ++i) {
        mapCount += static_cast<uint32_t>(stageSpecs[i].bindings.Size());
        namesLen += static_cast<uint32_t>(stageSpecs[i].entryPoint.Size());
    }

    const uint32_t stageOff = kShaderBundleHeaderSize; // 88
    const uint32_t libOff = stageOff + 128u * stageCount;
    const uint32_t mapOff = libOff + 48u * libCount;
    const uint32_t namesOff = mapOff + 20u * mapCount;
    const uint32_t namesEnd = namesOff + namesLen;
    const uint32_t payloadOff = (namesEnd + 7u) & ~7u;
    const uint32_t totalSize = payloadOff + static_cast<uint32_t>(mtlbPayload.Size());

    AppendZeroBytes(outBytes, totalSize);
    uint8_t* dst = outBytes.Data();
    PutLe32(dst + 0u, kShaderBundleMagic);
    PutLe16(dst + 4u, kMetalBundleVersion);
    PutLe16(dst + 6u, 0u);
    PutLe32(dst + 8u, kShaderBundleHeaderSize);
    dst[12u] = static_cast<uint8_t>(rhi::BackendType::Metal);
    dst[13u] = 1u;
    dst[14u] = 1u;
    dst[15u] = 0u;
    PutLe32(dst + 16u, totalSize);
    PutLe32(dst + 20u, stageCount);
    PutLe32(dst + 24u, stageOff);
    PutLe32(dst + 28u, libCount);
    PutLe32(dst + 32u, libOff);
    PutLe32(dst + 36u, mapCount);
    PutLe32(dst + 40u, mapOff);
    PutLe32(dst + 44u, namesOff);
    PutLe32(dst + 48u, namesLen);
    PutLe32(dst + 52u, payloadOff);

    uint32_t nextName = namesOff;
    uint32_t nextMap = 0u;
    for (uint32_t i = 0u; i < stageCount; ++i) {
        const NvshV2StageRowSpec& st = stageSpecs[i];
        uint8_t* row = dst + stageOff + i * 128u;
        memcpy(row + 0u, st.key.bytes, kSha256Size);
        memcpy(row + 32u, st.layoutSha.bytes, kSha256Size);
        memcpy(row + 64u, st.reflSha.bytes, kSha256Size);
        row[96u] = static_cast<uint8_t>(st.stage);
        row[97u] = static_cast<uint8_t>(st.surfaceKind);
        PutLe16(row + 98u, 0u);
        PutLe32(row + 100u, st.libraryIndex);
        PutLe32(row + 104u, nextName);
        PutLe32(row + 108u, static_cast<uint32_t>(st.entryPoint.Size()));
        PutLe32(row + 112u, nextMap);
        PutLe32(row + 116u, static_cast<uint32_t>(st.bindings.Size()));
        PutLe64(row + 120u, 0u);

        memcpy(dst + nextName, st.entryPoint.Data(), st.entryPoint.Size());
        nextName += static_cast<uint32_t>(st.entryPoint.Size());

        for (size_t b = 0u; b < st.bindings.Size(); ++b) {
            uint8_t* m = dst + mapOff + (nextMap + static_cast<uint32_t>(b)) * 20u;
            PutLe32(m + 0u, st.bindings[b].group);
            PutLe32(m + 4u, st.bindings[b].binding);
            PutLe32(m + 8u, st.bindings[b].element);
            PutLe32(m + 12u, st.bindings[b].kind);
            PutLe32(m + 16u, st.bindings[b].index);
        }
        nextMap += static_cast<uint32_t>(st.bindings.Size());
    }

    const Digest32 libSha = ComputeSha256(mtlbPayload);
    uint8_t* lib = dst + libOff;
    memcpy(lib + 0u, libSha.bytes, kSha256Size);
    PutLe32(lib + 32u, payloadOff);
    PutLe32(lib + 36u, static_cast<uint32_t>(mtlbPayload.Size()));
    PutLe32(lib + 40u, minIos);
    PutLe32(lib + 44u, msl);

    memcpy(dst + payloadOff, mtlbPayload.Data(), mtlbPayload.Size());
    RecomputeNvshBundleSha256(outBytes);
    (void)alloc;
}

void TestT06NvshV1V2BoundsAndCorruption() noexcept {
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        // =====================================================================
        // Part A: NVSH v1 (Vulkan SPIR-V 1.3 & WebGL2 ESSL) truncation,
        //         corruption, 4-byte alignment, remap bounds & atomic load.
        // =====================================================================
        Array<uint8_t> spvVs(alloc), spvFs(alloc);
        MakeMinimalSpirv13(spvVs, 12u);
        MakeMinimalSpirv13(spvFs, 14u);

        const Digest32 dLayout = ComputeSha256("layout-v1", 9u);
        const Digest32 dRefl = ComputeSha256("refl-v1", 7u);

        ShaderVariantInput vkVars[2]{};
        vkVars[0].shaderId = "p02.t06.vs";
        vkVars[0].variantKey = "0000000000000000000000000000000000000000000000000000000000000001";
        vkVars[0].entryPoint = "vertexMain";
        vkVars[0].stage = rhi::ShaderStage::Vertex;
        vkVars[0].targetBackend = rhi::BackendType::Vulkan;
        vkVars[0].payloadFormat = ShaderPayloadFormat::Spirv13;
        vkVars[0].surfaceKind = ShaderSurfaceKind::Direct;
        vkVars[0].compiled = true;
        vkVars[0].vertexAttributeCount = 3u;
        vkVars[0].layoutSha256 = dLayout;
        vkVars[0].reflectionSha256 = dRefl;
        vkVars[0].payload = spvVs.AsSpan();

        vkVars[1] = vkVars[0];
        vkVars[1].shaderId = "p02.t06.fs";
        vkVars[1].variantKey = "0000000000000000000000000000000000000000000000000000000000000002";
        vkVars[1].entryPoint = "fragmentMain";
        vkVars[1].stage = rhi::ShaderStage::Fragment;
        vkVars[1].vertexAttributeCount = 0u;
        vkVars[1].payload = spvFs.AsSpan();

        Array<uint8_t> vkBytes(alloc);
        CHECK(SerializeShaderBundle(alloc, rhi::BackendType::Vulkan, Span<const ShaderVariantInput>(vkVars, 2u), vkBytes).IsOk());

        // Baseline valid load + zero-alloc inspector parity + 4-byte SPIR-V alignment guarantee
        BundleLoadOptions vkOpts{};
        vkOpts.expectedBackend = rhi::BackendType::Vulkan;
        ShaderArtifactBundle vkBundle;
        CHECK(vkBundle.LoadFromBytes(alloc, vkBytes.AsSpan(), vkOpts).IsOk());
        CHECK(vkBundle.Version() == kShaderBundleVersion && vkBundle.VariantCount() == 2u);
        for (size_t i = 0u; i < vkBundle.VariantCount(); ++i) {
            const ShaderVariantArtifact* art = vkBundle.Entry(i);
            CHECK(art != nullptr && (reinterpret_cast<uintptr_t>(art->payload.Data()) % 4u) == 0u);
        }

        const ShaderPackageSummary vkSum = InspectShaderPackageSummary(vkBytes.AsSpan());
        CHECK(vkSum.IsValid() && vkSum.formatVersion == 1u && vkSum.bundleBackend == rhi::BackendType::Vulkan);
        CHECK(vkSum.variantCount == 2u && vkSum.compiledVariantCount == 2u && vkSum.uncompiledVariantCount == 0u);
        CHECK(vkSum.HasStage(rhi::ShaderStage::Vertex) && vkSum.HasStage(rhi::ShaderStage::Fragment));
        CHECK(vkSum.HasPayloadFormat(ShaderPayloadFormatMask::Spirv13));
        CHECK(vkSum.bundleSha256.Equals(vkBundle.BundleSha256()));
        CHECK(vkSum.entryPointCount == 2u && vkSum.totalPayloadBytes == 40u);

        // 1. Empty & header/body truncation sweep across both loader and zero-alloc inspector
        {
            const ShaderPackageSummary emptySum = InspectShaderPackageSummary(Span<const uint8_t>{});
            CHECK(!emptySum.IsValid() && emptySum.integrity == ShaderPackageIntegrityStatus::EmptyInput &&
                  emptySum.variantCount == 0u && emptySum.entryPointCount == 0u);
            ShaderArtifactBundle tmp;
            CHECK(tmp.LoadFromBytes(alloc, Span<const uint8_t>{}, vkOpts).IsErr());

            const size_t truncLens[] = {1u, 4u, 7u, 8u, 55u, 87u, 88u, 160u, vkBytes.Size() - 1u};
            for (size_t k = 0u; k < sizeof(truncLens) / sizeof(truncLens[0]); ++k) {
                const Span<const uint8_t> slice(vkBytes.Data(), truncLens[k]);
                CHECK(tmp.LoadFromBytes(alloc, slice, vkOpts).IsErr());
                const ShaderPackageSummary s = InspectShaderPackageSummary(slice);
                CHECK(!s.IsValid() && s.entryPointCount == 0u && s.totalBindingCount == 0u);
                if (truncLens[k] < kShaderBundleHeaderSize) {
                    CHECK(s.integrity == ShaderPackageIntegrityStatus::TruncatedHeader);
                } else {
                    CHECK(s.integrity == ShaderPackageIntegrityStatus::SizeMismatch);
                }
            }
        }

        // Helper to clone vkBytes for targeted single-fault mutation tests
        auto cloneBytes = [&](const Array<uint8_t>& src) noexcept {
            Array<uint8_t> copy(alloc);
            AppendRawBytes(copy, src.Data(), src.Size());
            return copy;
        };

        // 2. Header corruption: bad magic, bad version, non-zero header flags, wrong headerSize,
        //    bad reserved backend bytes, exceeds limits, entryTableOffset < 88, bad checksum.
        {
            ShaderArtifactBundle tmp;
            Array<uint8_t> bad = cloneBytes(vkBytes);
            PutLe32(bad.Data() + 0u, 0xDEADBEEFu);
            CHECK(tmp.LoadFromBytes(alloc, bad.AsSpan(), vkOpts).IsErr());
            CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::InvalidMagic);

            bad = cloneBytes(vkBytes);
            PutLe16(bad.Data() + 4u, 3u);
            CHECK(tmp.LoadFromBytes(alloc, bad.AsSpan(), vkOpts).IsErr());
            CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::UnsupportedVersion);

            bad = cloneBytes(vkBytes);
            PutLe16(bad.Data() + 6u, 1u); // non-zero reserved flags
            CHECK(tmp.LoadFromBytes(alloc, bad.AsSpan(), vkOpts).IsErr());
            CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::UnsupportedVersion);

            bad = cloneBytes(vkBytes);
            PutLe32(bad.Data() + 8u, 84u);
            CHECK(tmp.LoadFromBytes(alloc, bad.AsSpan(), vkOpts).IsErr());
            CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::InvalidHeaderSize);

            bad = cloneBytes(vkBytes);
            bad.Data()[56u] ^= 0x01u; // flip bundle SHA-256 bit
            CHECK(tmp.LoadFromBytes(alloc, bad.AsSpan(), vkOpts).IsErr());
            CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::ChecksumMismatch);

            bad = cloneBytes(vkBytes);
            PutLe32(bad.Data() + 20u, kMaxBundleVariants + 1u);
            RecomputeNvshBundleSha256(bad);
            CHECK(tmp.LoadFromBytes(alloc, bad.AsSpan(), vkOpts).IsErr());
            CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::ExceedsLimits);

            bad = cloneBytes(vkBytes);
            PutLe32(bad.Data() + 24u, 80u); // entryTableOffset < 88
            RecomputeNvshBundleSha256(bad);
            CHECK(tmp.LoadFromBytes(alloc, bad.AsSpan(), vkOpts).IsErr());
            CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::TableOutOfBounds);

            bad = cloneBytes(vkBytes);
            bad.Data()[13u] = 1u; // non-zero reserved header byte in v1
            RecomputeNvshBundleSha256(bad);
            CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::InvalidBackend);
        }

        // 3. NVSH v1 4-byte alignment violation on SPIR-V payload -> ErrorCode::InvalidAlignment!
        {
            Array<uint8_t> unaligned = cloneBytes(vkBytes);
            // Append 4 trailing bytes so shifted payload (+1) remains strictly within file bounds.
            AppendZeroBytes(unaligned, 4u);
            const uint32_t newTotal = static_cast<uint32_t>(unaligned.Size());
            PutLe32(unaligned.Data() + 16u, newTotal);
            const uint32_t entry0Off = GetLe32(unaligned.Data() + 24u);
            const uint32_t origPayOff = GetLe32(unaligned.Data() + entry0Off + 44u);
            const uint32_t origPaySize = GetLe32(unaligned.Data() + entry0Off + 48u);
            // Copy SPIR-V payload to origPayOff + 1 (misaligned by 1 byte!)
            memmove(unaligned.Data() + origPayOff + 1u, unaligned.Data() + origPayOff, origPaySize);
            PutLe32(unaligned.Data() + entry0Off + 44u, origPayOff + 1u);
            RecomputeNvshBundleSha256(unaligned);

            ShaderArtifactBundle tmp;
            const Result<void> alignRes = tmp.LoadFromBytes(alloc, unaligned.AsSpan(), vkOpts);
            CHECK(alignRes.IsErr() && alignRes.Code() == ErrorCode::InvalidAlignment);
            const ShaderPackageSummary alignSum = InspectShaderPackageSummary(unaligned.AsSpan());
            CHECK(!alignSum.IsValid() && alignSum.integrity == ShaderPackageIntegrityStatus::InvalidPayloadRange &&
                  alignSum.failedIndex == 1u);
        }

        // 4. NVSH v1 payload bounds OOB, embedded NUL in string ref, payload SHA mismatch,
        //    corrupted SPIR-V magic/version, and atomic load preservation on existing bundle!
        {
            ShaderArtifactBundle tmp;
            // Payload offset < payloadRegionOffset
            Array<uint8_t> bad = cloneBytes(vkBytes);
            const uint32_t entry0Off = GetLe32(bad.Data() + 24u);
            const uint32_t payRegion = GetLe32(bad.Data() + 52u);
            PutLe32(bad.Data() + entry0Off + 44u, payRegion - 4u);
            RecomputeNvshBundleSha256(bad);
            CHECK(tmp.LoadFromBytes(alloc, bad.AsSpan(), vkOpts).IsErr());
            CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::InvalidPayloadRange);

            // Integer wraparound in payloadOffset + payloadSize
            bad = cloneBytes(vkBytes);
            PutLe32(bad.Data() + entry0Off + 44u, UINT32_MAX - 4u);
            PutLe32(bad.Data() + entry0Off + 48u, 16u);
            RecomputeNvshBundleSha256(bad);
            CHECK(tmp.LoadFromBytes(alloc, bad.AsSpan(), vkOpts).IsErr());
            CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::InvalidPayloadRange);

            // Embedded NUL inside shaderId string table slice
            bad = cloneBytes(vkBytes);
            const uint32_t strOff = GetLe32(bad.Data() + 44u);
            const uint32_t idRel = GetLe32(bad.Data() + entry0Off + 0u);
            bad.Data()[strOff + idRel + 2u] = 0u;
            RecomputeNvshBundleSha256(bad);
            CHECK(tmp.LoadFromBytes(alloc, bad.AsSpan(), vkOpts).IsErr());
            CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::InvalidStringRef);

            // Payload body bit-flip with recomputed bundle SHA -> entry payloadSha256 mismatch!
            bad = cloneBytes(vkBytes);
            const uint32_t p0Off = GetLe32(bad.Data() + entry0Off + 44u);
            bad.Data()[p0Off + 12u] ^= 0x01u;
            RecomputeNvshBundleSha256(bad);
            CHECK(tmp.LoadFromBytes(alloc, bad.AsSpan(), vkOpts).IsErr());
            CHECK(InspectShaderPackageSummary(bad.AsSpan()).integrity == ShaderPackageIntegrityStatus::ChecksumMismatch);

            // Atomic load invariant: failed LoadFromBytes on already-loaded vkBundle MUST leave vkBundle intact!
            const Digest32 beforeSha = vkBundle.BundleSha256();
            CHECK(vkBundle.LoadFromBytes(alloc, bad.AsSpan(), vkOpts).IsErr());
            CHECK(vkBundle.IsLoaded() && vkBundle.VariantCount() == 2u && vkBundle.BundleSha256().Equals(beforeSha));
            CHECK(vkBundle.FindVariant(vkVars[0].variantKey, rhi::BackendType::Vulkan) != nullptr);
        }

        // 5. NVSH v1 WebGL2 remap corruption & duplicate variantKey detection
        {
            const char* kGlsl = "#version 300 es\nprecision mediump float;out vec4 o;void main(){o=vec4(1.0);}\n";
            const Span<const uint8_t> glslSpan(reinterpret_cast<const uint8_t*>(kGlsl), strlen(kGlsl));
            const UniformBlockRemap dupUbos[2] = {{1u, 0u, 0u, "UboA"}, {1u, 1u, 0u, "UboB"}}; // duplicate block index 0
            ShaderVariantInput badRemapVar{};
            badRemapVar.shaderId = "p02.t06.gl";
            badRemapVar.variantKey = "0000000000000000000000000000000000000000000000000000000000000010";
            badRemapVar.entryPoint = "main";
            badRemapVar.stage = rhi::ShaderStage::Fragment;
            badRemapVar.targetBackend = rhi::BackendType::WebGL2;
            badRemapVar.payloadFormat = ShaderPayloadFormat::GlslEs300;
            badRemapVar.compiled = true;
            badRemapVar.uniformBlockCount = 2u;
            badRemapVar.uniformBlocks = Span<const UniformBlockRemap>(dupUbos, 2u);
            badRemapVar.layoutSha256 = dLayout;
            badRemapVar.reflectionSha256 = dRefl;
            badRemapVar.payload = glslSpan;

            Array<uint8_t> dupRemapBytes(alloc);
            CHECK(SerializeShaderBundle(alloc, rhi::BackendType::WebGL2, Span<const ShaderVariantInput>(&badRemapVar, 1u),
                                        dupRemapBytes).IsOk());
            BundleLoadOptions glOpts{};
            glOpts.expectedBackend = rhi::BackendType::WebGL2;
            ShaderArtifactBundle tmp;
            CHECK(tmp.LoadFromBytes(alloc, dupRemapBytes.AsSpan(), glOpts).IsErr());
            CHECK(InspectShaderPackageSummary(dupRemapBytes.AsSpan()).integrity ==
                  ShaderPackageIntegrityStatus::InvalidRemapTable);

            // Duplicate variantKey in same bundle -> ErrorCode::DuplicateKey
            ShaderVariantInput dupKeys[2] = {vkVars[0], vkVars[0]};
            Array<uint8_t> dupKeyBytes(alloc);
            CHECK(SerializeShaderBundle(alloc, rhi::BackendType::Vulkan, Span<const ShaderVariantInput>(dupKeys, 2u),
                                        dupKeyBytes).IsOk());
            const Result<void> dupRes = tmp.LoadFromBytes(alloc, dupKeyBytes.AsSpan(), vkOpts);
            CHECK(dupRes.IsErr() && dupRes.Code() == ErrorCode::DuplicateKey);
            CHECK(InspectShaderPackageSummary(dupKeyBytes.AsSpan()).integrity ==
                  ShaderPackageIntegrityStatus::InvalidEntry);
        }

        // =====================================================================
        // Part B: NVSH v2 (iOS Metal MTLB) valid load, padding/alignment bounds,
        //         truncation, MTLB entry/type/platform/MSL corruption & parity.
        // =====================================================================
        {
            constexpr uint32_t kIos15 = 0x000F0000u;
            constexpr uint32_t kMsl24 = 0x00020400u;
            const MtlbFuncSpec mtlFuncs[2] = {{"vs_main", 0u}, {"cs_main", 2u}};
            Array<uint8_t> mtlb(alloc);
            BuildMinimalMtlb(alloc, kIos15, kMsl24, Span<const MtlbFuncSpec>(mtlFuncs, 2u), mtlb);

            const MetalBindingRemap vsBind[1] = {{1u, 0u, 0u, 1u, 2u}}; // Vertex buffer starts at slot 2
            const MetalBindingRemap csBind[1] = {{2u, 0u, 0u, 1u, 0u}}; // Compute buffer starts at slot 0

            NvshV2StageRowSpec v2Stages[2]{};
            v2Stages[0].key.bytes[0] = 0x10u; // strictly ascending keys
            v2Stages[0].layoutSha = dLayout;
            v2Stages[0].reflSha = dRefl;
            v2Stages[0].stage = rhi::ShaderStage::Vertex;
            v2Stages[0].surfaceKind = ShaderSurfaceKind::Direct;
            v2Stages[0].libraryIndex = 0u;
            v2Stages[0].entryPoint = "vs_main"; // len=7, +7=14 -> forces 2 bytes of zero padding to 8B align!
            v2Stages[0].bindings = Span<const MetalBindingRemap>(vsBind, 1u);

            v2Stages[1].key.bytes[0] = 0x20u;
            v2Stages[1].layoutSha = dLayout;
            v2Stages[1].reflSha = dRefl;
            v2Stages[1].stage = rhi::ShaderStage::Compute;
            v2Stages[1].surfaceKind = ShaderSurfaceKind::Direct;
            v2Stages[1].libraryIndex = 0u;
            v2Stages[1].entryPoint = "cs_main";
            v2Stages[1].bindings = Span<const MetalBindingRemap>(csBind, 1u);

            Array<uint8_t> v2Bytes(alloc);
            BuildMinimalNvshV2(alloc, kIos15, kMsl24, Span<const NvshV2StageRowSpec>(v2Stages, 2u), mtlb.AsSpan(),
                               v2Bytes);

            BundleLoadOptions mtlOpts{};
            mtlOpts.expectedBackend = rhi::BackendType::Metal;
            mtlOpts.metalMinIosVersion = kIos15;
            mtlOpts.metalMslVersion = kMsl24;

            ShaderArtifactBundle mtlBundle;
            CHECK(mtlBundle.LoadFromBytes(alloc, v2Bytes.AsSpan(), mtlOpts).IsOk());
            CHECK(mtlBundle.Version() == kMetalBundleVersion && mtlBundle.MetalLibraryCount() == 1u &&
                  mtlBundle.VariantCount() == 2u);

            const ShaderPackageSummary v2Sum = InspectShaderPackageSummary(v2Bytes.AsSpan());
            CHECK(v2Sum.IsValid() && v2Sum.formatVersion == kMetalBundleVersion &&
                  v2Sum.bundleBackend == rhi::BackendType::Metal);
            CHECK(v2Sum.variantCount == 2u && v2Sum.metalLibraryCount == 1u && v2Sum.metalBindingCount == 2u);
            CHECK(v2Sum.metalMinIosVersion == kIos15 && v2Sum.metalMslVersion == kMsl24);
            CHECK(v2Sum.HasStage(rhi::ShaderStage::Vertex) && v2Sum.HasStage(rhi::ShaderStage::Compute));
            CHECK(v2Sum.HasPayloadFormat(ShaderPayloadFormatMask::MetalLibrary));
            CHECK(v2Sum.bundleSha256.Equals(mtlBundle.BundleSha256()));

            ShaderArtifactBundle tmp;
            // 1. NVSH v2 truncation (tail -1 byte and header 87 bytes)
            CHECK(tmp.LoadFromBytes(alloc, Span<const uint8_t>(v2Bytes.Data(), v2Bytes.Size() - 1u), mtlOpts).IsErr());
            CHECK(InspectShaderPackageSummary(Span<const uint8_t>(v2Bytes.Data(), v2Bytes.Size() - 1u)).integrity ==
                  ShaderPackageIntegrityStatus::SizeMismatch);
            CHECK(tmp.LoadFromBytes(alloc, Span<const uint8_t>(v2Bytes.Data(), 87u), mtlOpts).IsErr());
            CHECK(InspectShaderPackageSummary(Span<const uint8_t>(v2Bytes.Data(), 87u)).integrity ==
                  ShaderPackageIntegrityStatus::TruncatedHeader);

            // 2. Non-zero padding byte between namesEnd and 8-byte-aligned payloadOffset!
            {
                Array<uint8_t> badPad = cloneBytes(v2Bytes);
                const uint32_t namesOff = GetLe32(badPad.Data() + 44u);
                const uint32_t namesLen = GetLe32(badPad.Data() + 48u);
                const uint32_t payloadOff = GetLe32(badPad.Data() + 52u);
                CHECK(payloadOff > namesOff + namesLen); // non-empty 8B alignment pad exists
                badPad.Data()[namesOff + namesLen] = 0xAAu;
                RecomputeNvshBundleSha256(badPad);
                CHECK(tmp.LoadFromBytes(alloc, badPad.AsSpan(), mtlOpts).IsErr());
                CHECK(InspectShaderPackageSummary(badPad.AsSpan()).integrity ==
                      ShaderPackageIntegrityStatus::TableOutOfBounds);
            }

            // 3. Trailing byte after Metal library (declared totalSize matches file, but cursor != size)
            {
                Array<uint8_t> trailing = cloneBytes(v2Bytes);
                AppendZeroBytes(trailing, 1u);
                PutLe32(trailing.Data() + 16u, static_cast<uint32_t>(trailing.Size()));
                RecomputeNvshBundleSha256(trailing);
                CHECK(tmp.LoadFromBytes(alloc, trailing.AsSpan(), mtlOpts).IsErr());
                CHECK(InspectShaderPackageSummary(trailing.AsSpan()).integrity ==
                      ShaderPackageIntegrityStatus::SizeMismatch);
            }

            // 4. Corrupted Metal library SHA-256 checksum
            {
                Array<uint8_t> badLibSha = cloneBytes(v2Bytes);
                const uint32_t libOff = GetLe32(badLibSha.Data() + 32u);
                badLibSha.Data()[libOff] ^= 0x80u;
                RecomputeNvshBundleSha256(badLibSha);
                CHECK(tmp.LoadFromBytes(alloc, badLibSha.AsSpan(), mtlOpts).IsErr());
                CHECK(InspectShaderPackageSummary(badLibSha.AsSpan()).integrity ==
                      ShaderPackageIntegrityStatus::ChecksumMismatch);
            }

            // 5. Non-zero reserved field in Metal stage row (row+98)
            {
                Array<uint8_t> badRes = cloneBytes(v2Bytes);
                PutLe16(badRes.Data() + kShaderBundleHeaderSize + 98u, 1u);
                RecomputeNvshBundleSha256(badRes);
                CHECK(tmp.LoadFromBytes(alloc, badRes.AsSpan(), mtlOpts).IsErr());
                CHECK(InspectShaderPackageSummary(badRes.AsSpan()).integrity ==
                      ShaderPackageIntegrityStatus::InvalidEntry);
            }

            // 6. Illegal vertex Metal binding slot (buffer slot 0 collides with vertex stream 0/1)
            {
                Array<uint8_t> badBind = cloneBytes(v2Bytes);
                const uint32_t mapOff = GetLe32(badBind.Data() + 40u);
                PutLe32(badBind.Data() + mapOff + 16u, 0u); // vertex buffer must start at 2
                RecomputeNvshBundleSha256(badBind);
                CHECK(tmp.LoadFromBytes(alloc, badBind.AsSpan(), mtlOpts).IsErr());
                CHECK(InspectShaderPackageSummary(badBind.AsSpan()).integrity ==
                      ShaderPackageIntegrityStatus::InvalidRemapTable);
            }

            // 7. Simulator MTLB platform byte (0x87 instead of iPhoneOS 0x82) rejected!
            {
                Array<uint8_t> simMtlb(alloc);
                BuildMinimalMtlb(alloc, kIos15, kMsl24, Span<const MtlbFuncSpec>(mtlFuncs, 2u), simMtlb, 0x87u);
                Array<uint8_t> simV2(alloc);
                BuildMinimalNvshV2(alloc, kIos15, kMsl24, Span<const NvshV2StageRowSpec>(v2Stages, 2u), simMtlb.AsSpan(),
                                   simV2);
                CHECK(tmp.LoadFromBytes(alloc, simV2.AsSpan(), mtlOpts).IsErr());
                CHECK(InspectShaderPackageSummary(simV2.AsSpan()).integrity ==
                      ShaderPackageIntegrityStatus::InvalidMetalLibrary);
            }

            // 8. MTLB stage TYPE mismatch (vs_main marked as fragment type=1) rejected!
            {
                const MtlbFuncSpec wrongTypeFuncs[2] = {{"vs_main", 1u}, {"cs_main", 2u}};
                Array<uint8_t> wtMtlb(alloc);
                BuildMinimalMtlb(alloc, kIos15, kMsl24, Span<const MtlbFuncSpec>(wrongTypeFuncs, 2u), wtMtlb);
                Array<uint8_t> wtV2(alloc);
                BuildMinimalNvshV2(alloc, kIos15, kMsl24, Span<const NvshV2StageRowSpec>(v2Stages, 2u), wtMtlb.AsSpan(),
                                   wtV2);
                CHECK(tmp.LoadFromBytes(alloc, wtV2.AsSpan(), mtlOpts).IsErr());
                CHECK(InspectShaderPackageSummary(wtV2.AsSpan()).integrity ==
                      ShaderPackageIntegrityStatus::InvalidMetalLibrary);
            }

            // 9. Duplicate function name inside MTLB rejected!
            {
                const MtlbFuncSpec dupFuncs[2] = {{"vs_main", 0u}, {"vs_main", 0u}};
                Array<uint8_t> dupMtlb(alloc);
                BuildMinimalMtlb(alloc, kIos15, kMsl24, Span<const MtlbFuncSpec>(dupFuncs, 2u), dupMtlb);
                Array<uint8_t> dupV2(alloc);
                BuildMinimalNvshV2(alloc, kIos15, kMsl24, Span<const NvshV2StageRowSpec>(&v2Stages[0], 1u),
                                   dupMtlb.AsSpan(), dupV2);
                CHECK(tmp.LoadFromBytes(alloc, dupV2.AsSpan(), mtlOpts).IsErr());
                CHECK(InspectShaderPackageSummary(dupV2.AsSpan()).integrity ==
                      ShaderPackageIntegrityStatus::InvalidMetalLibrary);
            }

            // 10. Compute stage with MSL < 2.4 (MSL 2.3 = 0x00020300) rejected!
            {
                constexpr uint32_t kMsl23 = 0x00020300u;
                Array<uint8_t> oldMtlb(alloc);
                BuildMinimalMtlb(alloc, kIos15, kMsl23, Span<const MtlbFuncSpec>(mtlFuncs, 2u), oldMtlb);
                Array<uint8_t> oldV2(alloc);
                BuildMinimalNvshV2(alloc, kIos15, kMsl23, Span<const NvshV2StageRowSpec>(v2Stages, 2u), oldMtlb.AsSpan(),
                                   oldV2);
                BundleLoadOptions oldOpts = mtlOpts;
                oldOpts.metalMslVersion = kMsl23;
                CHECK(tmp.LoadFromBytes(alloc, oldV2.AsSpan(), oldOpts).IsErr());
                CHECK(InspectShaderPackageSummary(oldV2.AsSpan()).integrity ==
                      ShaderPackageIntegrityStatus::InvalidMetalLibrary);
            }
        }
    }
    CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    printf("P02-T06 PASS nvsh_v1_v2_bounds_alignment_corruption leaks=%" PRIu64 "\n", heap.ActiveCount());
}

} // namespace

int main() {
    TestT01MappingVectorsAndBlendPresets();
    TestT02UnifiedGraphicsWebGL2();
    TestT03UnifiedComputeAndPairing();
    TestT04MismatchAndRejectionVectors();
    TestT05VerifierAuditRegressions();
    TestT06NvshV1V2BoundsAndCorruption();
    printf("P02 SUMMARY checks=%" PRIu64 " failures=%" PRIu64 "\n", g_ctx.checks, g_ctx.failures);
    return g_ctx.failures == 0u ? 0 : 1;
}
