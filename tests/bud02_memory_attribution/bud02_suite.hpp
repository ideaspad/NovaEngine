#pragma once

#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

#include "asset.hpp"
#include "batcher2d.hpp"
#include "bud02_alloc_ledger.hpp"
#include "commands/command_encoder.hpp"
#include "device/device_base.hpp"
#include "draw_types.hpp"
#include "graphics2d.hpp"
#include "hydration.hpp"
#include "memory_pressure.hpp"
#include "ui.hpp"
#include "world/world.hpp"

namespace nova::bud02 {

inline constexpr uint32_t kTargetWidth = 256u;
inline constexpr uint32_t kTargetHeight = 256u;
inline constexpr uint32_t kImageBytes = kTargetWidth * kTargetHeight * 4u;
inline constexpr uint32_t kCaptureCount = 4u; // 0=bundle_a, 1=bundle_b, 2=neg_a_after_oom, 3=neg_b_after_retry
static_assert(kTargetWidth > 0u && kTargetHeight > 0u && kImageBytes == 262144u,
              "BUD-02 target dimensions and RGBA8 image byte size mismatch");

[[nodiscard]] inline bool CheckedAddU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (b > UINT64_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] inline bool CheckedMulSize(size_t a, size_t b, size_t& out) noexcept {
    if (a != 0u && b > SIZE_MAX / a) {
        return false;
    }
    out = a * b;
    return true;
}

[[nodiscard]] inline bool CheckedSubU64ToI64(uint64_t lhs, uint64_t rhs, int64_t& out) noexcept {
    if (lhs >= rhs) {
        const uint64_t diff = lhs - rhs;
        if (diff > static_cast<uint64_t>(INT64_MAX)) {
            return false;
        }
        out = static_cast<int64_t>(diff);
        return true;
    }
    const uint64_t diff = rhs - lhs;
    if (diff > static_cast<uint64_t>(INT64_MAX)) {
        return false;
    }
    out = -static_cast<int64_t>(diff);
    return true;
}

[[nodiscard]] inline bool CheckedSubI64(int64_t lhs, int64_t rhs, int64_t& out) noexcept {
    if ((rhs > 0 && lhs < INT64_MIN + rhs) || (rhs < 0 && lhs > INT64_MAX + rhs)) {
        return false;
    }
    out = lhs - rhs;
    return true;
}

inline constexpr size_t kCfgBytesA = 16384u;
inline constexpr size_t kLargeBlobBytesA = 131072u;     // 128 KiB
inline constexpr size_t kScriptBytesA = 8192u;
inline constexpr uint16_t kTexWidthA = 512u;
inline constexpr uint16_t kTexHeightA = 512u;           // 1,048,576 B GPU + CPU
inline constexpr size_t kTexBytesA = 8u + static_cast<size_t>(kTexWidthA) * static_cast<size_t>(kTexHeightA) * 4u;
inline constexpr size_t kPreloadBytesA = 16384u;
inline constexpr size_t kSceneBytesA = 4096u;
inline constexpr size_t kOptionalCacheBytesA = 524288u; // 512 KiB unpinned reclaimable cache in A

inline constexpr size_t kCfgBytesB = 32768u;
inline constexpr size_t kLargeBlobBytesB = 196608u;     // 192 KiB
inline constexpr size_t kScriptBytesB = 12288u;
inline constexpr uint16_t kTexWidthB = 1024u;
inline constexpr uint16_t kTexHeightB = 512u;           // 2,097,152 B GPU + CPU
inline constexpr size_t kTexBytesB = 8u + static_cast<size_t>(kTexWidthB) * static_cast<size_t>(kTexHeightB) * 4u;
inline constexpr size_t kPreloadBytesB = 24576u;
inline constexpr size_t kSceneBytesB = 6144u;

// Extra GPU textures owned per bundle (uploaded to real DEVICE_LOCAL VRAM / WebGL2)
inline constexpr uint32_t kExtraTexWidth = 1024u;
inline constexpr uint32_t kExtraTexHeight = 512u;       // 2 MiB each
inline constexpr uint32_t kExtraTexCountA = 1u;         // +2 MiB -> 3 MiB total GPU textures for A
inline constexpr uint32_t kExtraTexCountB = 2u;         // +4 MiB -> 6 MiB total GPU textures for B

// Staging bursts: early burst during A (while B == 0) is strictly larger than simultaneous
// switch staging (during A + B), proving non-sum-of-peaks (docs/memory.md §3).
inline constexpr size_t kEarlyStagingBurstBytes = 262144u;  // 256 KiB during A load (B == 0)
inline constexpr size_t kSwitchStagingBytes = 98304u;       // 96 KiB simultaneous with A + B

inline constexpr asset::AssetGUID kGuidCfg = 0x01u;
inline constexpr asset::AssetGUID kGuidLargeBlob = 0x02u;
inline constexpr asset::AssetGUID kGuidScript = 0x03u;
inline constexpr asset::AssetGUID kGuidTexture = 0x04u;
inline constexpr asset::AssetGUID kGuidPreload = 0x05u;
inline constexpr asset::AssetGUID kGuidScene = 0x06u;
inline constexpr asset::AssetGUID kGuidOptionalCache = 0x07u;

inline constexpr EntityUUID kPlayerUuid{1u, 100u};
inline constexpr EntityUUID kFollowerUuid{1u, 101u};
inline constexpr uint32_t kHudStepActionId = 401u;

inline constexpr const char* kManifestA = R"json({
"bundleFormatVersion":1,"engineAbiMajor":1,"engineAbiMinorMin":0,
"scriptMode":"source","requiredFeatures":["scene"],"gameId":"game.alpha",
"logicalResolution":[256,256],"fixedTickHz":60,
"entryScript":"res://main.das","initialScene":"res://level.json",
"assets":[
{"guid":"0x06","type":"Scene","path":"res://level.json","dependencies":["0x02","0x03","0x04","0x05"]},
{"guid":"0x05","type":"Blob","path":"res://preload_fx.bin","dependencies":["0x02"],"preload":true},
{"guid":"0x04","type":"Texture","path":"res://atlas.nrg","dependencies":["0x01"],"width":512,"height":512},
{"guid":"0x03","type":"Script","path":"res://main.das","dependencies":["0x01"]},
{"guid":"0x02","type":"Blob","path":"res://large_level.bin","dependencies":["0x01"]},
{"guid":"0x01","type":"Blob","path":"res://shared_cfg.bin"},
{"guid":"0x07","type":"Blob","path":"res://optional_cache.bin"}
]})json";

inline constexpr const char* kManifestB = R"json({
"bundleFormatVersion":1,"engineAbiMajor":1,"engineAbiMinorMin":0,
"scriptMode":"source","requiredFeatures":["scene"],"gameId":"game.beta",
"logicalResolution":[256,256],"fixedTickHz":60,
"entryScript":"res://main.das","initialScene":"res://level.json",
"assets":[
{"guid":"0x06","type":"Scene","path":"res://level.json","dependencies":["0x02","0x03","0x04","0x05"]},
{"guid":"0x05","type":"Blob","path":"res://preload_fx.bin","dependencies":["0x02"],"preload":true},
{"guid":"0x04","type":"Texture","path":"res://atlas.nrg","dependencies":["0x01"],"width":1024,"height":512},
{"guid":"0x03","type":"Script","path":"res://main.das","dependencies":["0x01"]},
{"guid":"0x02","type":"Blob","path":"res://large_level.bin","dependencies":["0x01"]},
{"guid":"0x01","type":"Blob","path":"res://shared_cfg.bin"},
{"guid":"0x07","type":"Blob","path":"res://optional_cache.bin"}
]})json";

inline constexpr const char* kHudRcss =
    "body { font-family: NovaCJK; font-size: 16px; width: 256px; height: 256px; }\n"
    "#hud_bar { display: block; position: absolute; left: 0px; top: 0px; width: 256px; height: 40px; "
    "background-color: #182230; color: #ffffff; }\n"
    "#btn_step { display: block; position: absolute; left: 16px; top: 200px; width: 96px; height: 36px; "
    "background-color: #c83c14; color: #ffffff; }\n";

inline constexpr const char* kHudRml =
    "<rml><head><link type=\"text/rcss\" href=\"hud.rcss\"/></head>"
    "<body data-model=\"bud02_hud\">"
    "<div id=\"hud_bar\">{{ bundle_name }} {{ score }}</div>"
    "<button id=\"btn_step\" data-event-click=\"step_action(1)\">STEP</button>"
    "</body></rml>";

inline uint8_t gImages[kCaptureCount][kImageBytes]{};

struct OptionalU64 {
    bool available = false;
    uint64_t value = 0;
    const char* unavailableReason = nullptr;

    static OptionalU64 Some(uint64_t v) noexcept { return OptionalU64{true, v, nullptr}; }
    static OptionalU64 Unavailable(const char* reason) noexcept { return OptionalU64{false, 0u, reason}; }
};

struct OptionalI64 {
    bool available = false;
    int64_t value = 0;
    const char* unavailableReason = nullptr;

    static OptionalI64 Some(int64_t v) noexcept { return OptionalI64{true, v, nullptr}; }
    static OptionalI64 Unavailable(const char* reason) noexcept { return OptionalI64{false, 0, reason}; }
};

struct PlatformSample {
    OptionalU64 workingSetBytes{};
    OptionalU64 privateUsageBytes{};
    OptionalU64 peakWorkingSetBytes{};
    OptionalU64 wasmLinearMemoryBytes{};
    OptionalU64 jsHeapUsedBytes{};
    OptionalU64 jsHeapTotalBytes{};
    OptionalU64 jsHeapLimitBytes{};

    OptionalU64 vmaAllocationCount{};
    OptionalU64 vmaMemoryBlockCount{};
    OptionalU64 vmaInternalAlignedBytes{};
    OptionalU64 deviceLocalVramUsageBytes{};
    OptionalU64 deviceLocalVramBudgetBytes{};
    OptionalU64 deviceLocalVramCapacityBytes{};
    OptionalU64 hostVisibleHeapUsageBytes{};
};

struct ShaderPack {
    Span<const uint8_t> quadVs{};
    Span<const uint8_t> quadFs{};
    Span<const uint8_t> meshVs{};
    Span<const uint8_t> meshFs{};
    const char* entryVs = "main";
    const char* entryFs = "main";
};

struct BackendHostHooks {
    const char* backendName = "";
    const char* platformName = "";
    void* user = nullptr;
    ShaderPack shaders{};

    double (*nowUs)(void* user) noexcept = nullptr;
    Result<rhi::DeviceBase*> (*openDevice)(void* user, AllocatorContext renderAlloc, uint32_t sessionIndex) noexcept =
        nullptr;
    Result<void> (*closeDevice)(void* user, uint32_t sessionIndex, bool* outClean) noexcept = nullptr;
    void (*samplePlatform)(void* user, const char* phaseName, uint32_t sampleSeq, bool deviceOpen,
                           PlatformSample& out) noexcept = nullptr;
    Result<void> (*readback)(void* user, rhi::TextureHandle target, Span<uint8_t> outRgba) noexcept = nullptr;
};

// Simple zero-STL growing JSON writer backed by malloc/realloc (isolated from MemoryAccounting).
class JsonBuffer {
public:
    JsonBuffer() noexcept = default;
    ~JsonBuffer() { Reset(); }
    JsonBuffer(const JsonBuffer&) = delete;
    JsonBuffer& operator=(const JsonBuffer&) = delete;
    JsonBuffer(JsonBuffer&&) = delete;
    JsonBuffer& operator=(JsonBuffer&&) = delete;

    void Reset() noexcept {
        if (m_data != nullptr) {
            free(m_data);
            m_data = nullptr;
        }
        m_size = 0;
        m_cap = 0;
        m_failed = false;
    }

    [[nodiscard]] bool AppendRaw(const char* text, size_t len) noexcept {
        if (m_failed) {
            return false;
        }
        if (len == 0u) {
            return true;
        }
        if (text == nullptr) {
            m_failed = true;
            return false;
        }
        size_t required = 0u;
        if (!CheckAddSize(m_size, len, required) || !CheckAddSize(required, 1u, required)) {
            m_failed = true;
            return false;
        }
        if (required > m_cap) {
            size_t nextCap = m_cap > 0u ? m_cap : 16384u;
            while (nextCap < required) {
                if (nextCap > SIZE_MAX / 2u) {
                    nextCap = required;
                    break;
                }
                nextCap *= 2u;
            }
            char* next = static_cast<char*>(realloc(m_data, nextCap));
            if (next == nullptr) {
                m_failed = true;
                return false;
            }
            m_data = next;
            m_cap = nextCap;
        }
        memcpy(m_data + m_size, text, len);
        m_size += len;
        m_data[m_size] = '\0';
        return true;
    }

    [[nodiscard]] bool Append(const char* text) noexcept {
        if (text == nullptr) {
            m_failed = true;
            return false;
        }
        return AppendRaw(text, strlen(text));
    }

    [[nodiscard]] bool AppendEscapedString(const char* text) noexcept {
        if (text == nullptr) {
            return Append("null");
        }
        if (!Append("\"")) {
            return false;
        }
        for (const char* p = text; *p != '\0'; ++p) {
            const unsigned char c = static_cast<unsigned char>(*p);
            if (c == '"') {
                if (!Append("\\\"")) {
                    return false;
                }
            } else if (c == '\\') {
                if (!Append("\\\\")) {
                    return false;
                }
            } else if (c == '\n') {
                if (!Append("\\n")) {
                    return false;
                }
            } else if (c == '\r') {
                if (!Append("\\r")) {
                    return false;
                }
            } else if (c == '\t') {
                if (!Append("\\t")) {
                    return false;
                }
            } else if (c < 0x20u) {
                char esc[8];
                snprintf(esc, sizeof(esc), "\\u%04x", static_cast<unsigned>(c));
                if (!Append(esc)) {
                    return false;
                }
            } else {
                const char ch = static_cast<char>(c);
                if (!AppendRaw(&ch, 1u)) {
                    return false;
                }
            }
        }
        return Append("\"");
    }

    [[nodiscard]] bool AppendU64(uint64_t v) noexcept {
        char buf[32];
        const int written = snprintf(buf, sizeof(buf), "%" PRIu64, v);
        if (written <= 0 || static_cast<size_t>(written) >= sizeof(buf)) {
            m_failed = true;
            return false;
        }
        return AppendRaw(buf, static_cast<size_t>(written));
    }

    [[nodiscard]] bool AppendI64(int64_t v) noexcept {
        char buf[32];
        const int written = snprintf(buf, sizeof(buf), "%" PRId64, v);
        if (written <= 0 || static_cast<size_t>(written) >= sizeof(buf)) {
            m_failed = true;
            return false;
        }
        return AppendRaw(buf, static_cast<size_t>(written));
    }

    [[nodiscard]] bool AppendDouble(double v) noexcept {
        if (!isfinite(v)) {
            m_failed = true;
            return false;
        }
        char buf[64];
        const int written = snprintf(buf, sizeof(buf), "%.3f", v);
        if (written <= 0 || static_cast<size_t>(written) >= sizeof(buf)) {
            m_failed = true;
            return false;
        }
        return AppendRaw(buf, static_cast<size_t>(written));
    }

    [[nodiscard]] bool AppendBool(bool v) noexcept { return Append(v ? "true" : "false"); }

    [[nodiscard]] bool AppendOptU64Field(const char* key, const OptionalU64& opt, bool trailingComma) noexcept {
        if (!Append("\"") || !Append(key) || !Append("\":")) {
            return false;
        }
        if (opt.available) {
            if (!AppendU64(opt.value)) {
                return false;
            }
        } else {
            if (!Append("null")) {
                return false;
            }
        }
        if (!Append(",\"") || !Append(key) || !Append("_unavailable_reason\":")) {
            return false;
        }
        if (opt.available) {
            if (!Append("null")) {
                return false;
            }
        } else {
            const char* reason = (opt.unavailableReason != nullptr && opt.unavailableReason[0] != '\0')
                                     ? opt.unavailableReason
                                     : "unavailable on this platform";
            if (!AppendEscapedString(reason)) {
                return false;
            }
        }
        return trailingComma ? Append(",") : true;
    }

    [[nodiscard]] bool AppendOptI64Field(const char* key, const OptionalI64& opt, bool trailingComma) noexcept {
        if (!Append("\"") || !Append(key) || !Append("\":")) {
            return false;
        }
        if (opt.available) {
            if (!AppendI64(opt.value)) {
                return false;
            }
        } else {
            if (!Append("null")) {
                return false;
            }
        }
        if (!Append(",\"") || !Append(key) || !Append("_unavailable_reason\":")) {
            return false;
        }
        if (opt.available) {
            if (!Append("null")) {
                return false;
            }
        } else {
            const char* reason = (opt.unavailableReason != nullptr && opt.unavailableReason[0] != '\0')
                                     ? opt.unavailableReason
                                     : "unavailable on this platform";
            if (!AppendEscapedString(reason)) {
                return false;
            }
        }
        return trailingComma ? Append(",") : true;
    }

    [[nodiscard]] const char* Data() const noexcept { return m_data != nullptr ? m_data : ""; }
    [[nodiscard]] size_t Size() const noexcept { return m_size; }
    [[nodiscard]] bool Failed() const noexcept { return m_failed; }

private:
    char* m_data = nullptr;
    size_t m_size = 0;
    size_t m_cap = 0;
    bool m_failed = false;
};

inline JsonBuffer gReportJson{};

struct TimelineSample {
    uint32_t sampleSeq = 0;
    char phase[48]{};
    double timestampUs = 0.0;

    MemoryGlobalStats globalCpu{};
    MemoryDomainStats domCore{};
    MemoryDomainStats domScene{};
    MemoryDomainStats domRender{};
    MemoryDomainStats domUi{};
    MemoryDomainStats domAsset{};
    MemoryDomainStats domBundleA{};
    MemoryDomainStats domBundleB{};
    MemoryDomainStats domStaging{};

    uint64_t oracleLiveA = 0;
    uint64_t oracleLiveB = 0;
    uint64_t oracleLiveStaging = 0;
    uint64_t oraclePeakSimultaneous = 0;
    uint64_t oracleIndepPeakSum = 0;
    uint64_t oracleAAtPeak = 0;
    uint64_t oracleBAtPeak = 0;
    uint64_t oracleStagingAtPeak = 0;

    diag::MemoryGlobalSummary tagSummary{};
    bool tagsBalanced = false;
    bool hierarchyValid = false;

    GpuTrackedSnapshot gpu{};
    PlatformSample platform{};

    OptionalI64 thirdPartyUnmanagedOsPrivateBytes{};
    OptionalI64 thirdPartyUnmanagedOsPrivateDeltaFromT0Bytes{};
    OptionalI64 wasmLinearMemoryUnmanagedBytes{};
};

struct NegativeTestReport {
    bool executed = false;
    uint64_t fixedBudgetCapBytes = 0;
    uint64_t bundleABeforeOomBytes = 0;
    uint64_t bundleAGpuBeforeOomBytes = 0;
    uint32_t oomErrorCode = 0;
    uint64_t budgetFailuresAfterOom = 0;
    uint64_t accountingFailureRecords = 0;
    uint64_t bundleBAfterOomRollbackBytes = 0;
    uint64_t stagingAfterOomRollbackBytes = 0;
    uint64_t gpuLiveAfterOomRollbackBytes = 0;
    bool oldBundleAStillActive = false;
    bool oldBundleAPlayableStepOk = false;
    bool oldBundleAUiClickOk = false;
    bool oldBundleARenderParityOk = false;
    uint32_t pressureLevelBeforeReclaim = 0;
    uint32_t pressureLevelAfterReclaim = 0;
    uint64_t reclaimedNowBytes = 0;
    uint64_t bundleAAfterReclaimBytes = 0;
    bool retryBundleBSucceeded = false;
    bool retryBundleBRenderOk = false;
    uint64_t retryPeakAssetBytes = 0;
    uint64_t exitManagedLiveBytes = 0;
    uint64_t exitGpuLiveBytes = 0;
    uint64_t exitLeaks = 0;
    bool exitTagsBalanced = false;
    bool exitDeviceClean = false;
};

struct SuiteReport {
    bool ok = false;
    uint64_t checks = 0;
    uint64_t failures = 0;
    char backend[32]{};
    char platform[32]{};
    TimelineSample timeline[6]{};
    uint32_t timelineCount = 0;
    NegativeTestReport negative{};
};

struct SuiteState {
    uint64_t checks = 0;
    uint64_t failures = 0;

    bool Check(bool cond, const char* expr, int line) noexcept {
        ++checks;
        if (!cond) {
            ++failures;
            printf("BUD02_FAIL line=%d expr=%s\n", line, expr);
            return false;
        }
        return true;
    }
};

#define BUD02_CHECK(st, expr) (st).Check(static_cast<bool>(expr), #expr, __LINE__)

template <class T>
[[nodiscard]] inline Result<void> TakeHandle(Result<T> res, T& out) noexcept {
    if (res.IsErr()) {
        return res.GetError();
    }
    out = res.Value();
    return Result<void>::Success();
}

struct ViewportUboData {
    float x[4]{};
    float y[4]{};
};
static_assert(sizeof(ViewportUboData) == 32u);

// Minimal real GPU 2D renderer consuming engine/rendering/renderer_2d (Graphics2D + Batcher2D)
// and engine/ui (UiSystem / RmlUi) on WebGL2.
class Bud02GpuRenderer {
public:
    Bud02GpuRenderer() noexcept = default;
    Bud02GpuRenderer(const Bud02GpuRenderer&) = delete;
    Bud02GpuRenderer& operator=(const Bud02GpuRenderer&) = delete;
    Bud02GpuRenderer(Bud02GpuRenderer&&) = delete;
    Bud02GpuRenderer& operator=(Bud02GpuRenderer&&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext renderAlloc, rhi::IDevice& device,
                                          const ShaderPack& shaders) noexcept {
        m_alloc = renderAlloc;
        m_device = &device;

        Result<void> step = m_graphics.Initialize(renderAlloc, 64u, 2048u, 4096u);
        if (step.IsOk()) {
            step = m_batcher.Initialize(renderAlloc, 64u, 2048u, 4096u);
        }

        // 4x4 white texture for UI solid quads
        if (step.IsOk()) {
            rhi::TextureDesc td{};
            td.label = StringView("Bud02.WhiteTex");
            td.dimension = rhi::TextureDimension::Dim2D;
            td.format = rhi::Format::RGBA8Unorm;
            td.extent = rhi::Extent3D{4u, 4u, 1u};
            td.mipLevels = 1u;
            td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
            step = TakeHandle(device.CreateTexture(td), m_whiteTex);
        }
        if (step.IsOk()) {
            step = TakeHandle(device.CreateTextureView(m_whiteTex, {StringView("Bud02.WhiteView")}), m_whiteView);
        }
        if (step.IsOk()) {
            uint8_t white[4u * 4u * 4u];
            memset(white, 255, sizeof(white));
            step = UploadTextureRgba8(m_whiteTex, 4u, 4u, Span<const uint8_t>(white, sizeof(white)));
        }

        // Offscreen 256x256 RGBA8 color target
        if (step.IsOk()) {
            rhi::TextureDesc td{};
            td.label = StringView("Bud02.ColorTarget");
            td.dimension = rhi::TextureDimension::Dim2D;
            td.format = rhi::Format::RGBA8Unorm;
            td.extent = rhi::Extent3D{kTargetWidth, kTargetHeight, 1u};
            td.mipLevels = 1u;
            td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
            step = TakeHandle(device.CreateTexture(td), m_colorTex);
        }
        if (step.IsOk()) {
            step = TakeHandle(device.CreateTextureView(m_colorTex, {StringView("Bud02.ColorView")}), m_colorView);
        }

        // Sampler
        if (step.IsOk()) {
            rhi::SamplerDesc sd{};
            sd.label = StringView("Bud02.Nearest");
            sd.minFilter = rhi::FilterMode::Nearest;
            sd.magFilter = rhi::FilterMode::Nearest;
            sd.addressU = rhi::AddressMode::ClampToEdge;
            sd.addressV = rhi::AddressMode::ClampToEdge;
            step = TakeHandle(device.CreateSampler(sd), m_sampler);
        }

        // Bind group layouts & pipeline layouts
        if (step.IsOk()) {
            const rhi::BindingLayoutEntry quadEntries[8] = {
                {0u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
                {1u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
                {2u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
                {3u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
                {4u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
                {5u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
                {6u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
                {7u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
            };
            step = TakeHandle(device.CreateBindGroupLayout({StringView("Bud02.QuadTexBGL"), 0u,
                                                            Span<const rhi::BindingLayoutEntry>(quadEntries, 8u)}),
                              m_quadTexBgl);
        }
        if (step.IsOk()) {
            const rhi::BindingLayoutEntry meshEntries[2] = {
                {0u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
                {1u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
            };
            step = TakeHandle(device.CreateBindGroupLayout({StringView("Bud02.MeshTexBGL"), 0u,
                                                            Span<const rhi::BindingLayoutEntry>(meshEntries, 2u)}),
                              m_meshTexBgl);
        }
        if (step.IsOk()) {
            const rhi::BindingLayoutEntry vpEntry{0u, rhi::BindingType::UniformBuffer, rhi::ShaderStage::Vertex, 1u};
            step = TakeHandle(device.CreateBindGroupLayout({StringView("Bud02.VpBGL"), 1u,
                                                            Span<const rhi::BindingLayoutEntry>(&vpEntry, 1u)}),
                              m_viewportBgl);
        }
        if (step.IsOk()) {
            const rhi::BindGroupLayoutHandle groups[2] = {m_quadTexBgl, m_viewportBgl};
            step = TakeHandle(device.CreatePipelineLayout({StringView("Bud02.QuadPL"),
                                                           Span<const rhi::BindGroupLayoutHandle>(groups, 2u)}),
                              m_quadPipeLayout);
        }
        if (step.IsOk()) {
            const rhi::BindGroupLayoutHandle groups[2] = {m_meshTexBgl, m_viewportBgl};
            step = TakeHandle(device.CreatePipelineLayout({StringView("Bud02.MeshPL"),
                                                           Span<const rhi::BindGroupLayoutHandle>(groups, 2u)}),
                              m_meshPipeLayout);
        }

        // Shader modules
        if (step.IsOk()) {
            step = TakeHandle(
                device.CreateShaderModule({StringView("Bud02.QuadVS"), rhi::ShaderStage::Vertex, shaders.entryVs,
                                           StringView(reinterpret_cast<const char*>(shaders.quadVs.Data()),
                                                      shaders.quadVs.Size())}),
                m_quadVs);
        }
        if (step.IsOk()) {
            step = TakeHandle(
                device.CreateShaderModule({StringView("Bud02.QuadFS"), rhi::ShaderStage::Fragment, shaders.entryFs,
                                           StringView(reinterpret_cast<const char*>(shaders.quadFs.Data()),
                                                      shaders.quadFs.Size())}),
                m_quadFs);
        }
        if (step.IsOk()) {
            step = TakeHandle(
                device.CreateShaderModule({StringView("Bud02.MeshVS"), rhi::ShaderStage::Vertex, shaders.entryVs,
                                           StringView(reinterpret_cast<const char*>(shaders.meshVs.Data()),
                                                      shaders.meshVs.Size())}),
                m_meshVs);
        }
        if (step.IsOk()) {
            step = TakeHandle(
                device.CreateShaderModule({StringView("Bud02.MeshFS"), rhi::ShaderStage::Fragment, shaders.entryFs,
                                           StringView(reinterpret_cast<const char*>(shaders.meshFs.Data()),
                                                      shaders.meshFs.Size())}),
                m_meshFs);
        }

        // Pipelines
        if (step.IsOk()) {
            const render::Instance2DVertexLayoutSpec instSpec = render::MakeInstance2DVertexLayout(0u);
            const render::Vertex2DVertexLayoutSpec meshSpec = render::MakeVertex2DVertexLayout(0u);

            rhi::ColorTargetState alphaTarget{};
            alphaTarget.format = rhi::Format::RGBA8Unorm;
            alphaTarget.blend.enabled = true;
            alphaTarget.blend.color = {rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::OneMinusSrcAlpha,
                                       rhi::BlendOp::Add};
            alphaTarget.blend.alpha = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};

            rhi::RenderPipelineDesc qd{};
            qd.label = StringView("Bud02.QuadAlpha");
            qd.layout = m_quadPipeLayout;
            qd.vertexShader = m_quadVs;
            qd.fragmentShader = m_quadFs;
            qd.vertexLayout = instSpec.Desc();
            qd.primitive.topology = rhi::PrimitiveTopology::TriangleList;
            qd.primitive.cullMode = rhi::CullMode::None;
            qd.colorTargets = Span<const rhi::ColorTargetState>(&alphaTarget, 1u);
            step = TakeHandle(device.CreateRenderPipeline(qd), m_quadPipeline);

            if (step.IsOk()) {
                rhi::RenderPipelineDesc md{};
                md.label = StringView("Bud02.MeshAlpha");
                md.layout = m_meshPipeLayout;
                md.vertexShader = m_meshVs;
                md.fragmentShader = m_meshFs;
                md.vertexLayout = meshSpec.Desc();
                md.primitive.topology = rhi::PrimitiveTopology::TriangleList;
                md.primitive.cullMode = rhi::CullMode::None;
                md.colorTargets = Span<const rhi::ColorTargetState>(&alphaTarget, 1u);
                step = TakeHandle(device.CreateRenderPipeline(md), m_meshPipeline);
            }
        }

        // GPU buffers (viewport UBO + vertex/index/instance)
        if (step.IsOk()) {
            rhi::BufferDesc bd{};
            bd.label = StringView("Bud02.ViewportUBO");
            bd.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst;
            bd.memory = rhi::MemoryType::CPUToGPU;
            bd.size = sizeof(ViewportUboData);
            step = TakeHandle(device.CreateBuffer(bd), m_viewportUbo);
        }
        if (step.IsOk()) {
            // Match Runtime2D's two std140 screen projection rows. Uploaded textures
            // already use the engine's UV orientation, so the flip flag stays zero.
            const ViewportUboData vp{{2.0f / static_cast<float>(kTargetWidth), 0.0f, -1.0f, 0.0f},
                                     {0.0f, -2.0f / static_cast<float>(kTargetHeight), 1.0f, 0.0f}};
            step = device.WriteBuffer(m_viewportUbo, 0u,
                                      Span<const uint8_t>(reinterpret_cast<const uint8_t*>(&vp), sizeof(vp)));
        }
        if (step.IsOk()) {
            const rhi::BindGroupEntry entry{0u, rhi::BindGroupResource::FromBuffer(m_viewportUbo, 0u,
                                                                                   sizeof(ViewportUboData))};
            step = TakeHandle(
                device.CreateBindGroup({StringView("Bud02.VpBG"), m_viewportBgl,
                                        Span<const rhi::BindGroupEntry>(&entry, 1u)}),
                m_viewportBg);
        }
        if (step.IsOk()) {
            rhi::BufferDesc bd{};
            bd.label = StringView("Bud02.Instances");
            bd.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
            bd.memory = rhi::MemoryType::CPUToGPU;
            bd.size = 256u * sizeof(render::Instance2D);
            step = TakeHandle(device.CreateBuffer(bd), m_instanceBuf);
        }
        if (step.IsOk()) {
            rhi::BufferDesc bd{};
            bd.label = StringView("Bud02.MeshVerts");
            bd.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
            bd.memory = rhi::MemoryType::CPUToGPU;
            bd.size = 2048u * sizeof(render::Vertex2D);
            step = TakeHandle(device.CreateBuffer(bd), m_meshVertBuf);
        }
        if (step.IsOk()) {
            rhi::BufferDesc bd{};
            bd.label = StringView("Bud02.MeshIdx16");
            bd.usage = rhi::BufferUsage::Index | rhi::BufferUsage::CopyDst;
            bd.memory = rhi::MemoryType::CPUToGPU;
            bd.size = 4096u * sizeof(uint16_t);
            step = TakeHandle(device.CreateBuffer(bd), m_meshIdx16Buf);
        }
        if (step.IsOk()) {
            rhi::BufferDesc bd{};
            bd.label = StringView("Bud02.MeshIdx32");
            bd.usage = rhi::BufferUsage::Index | rhi::BufferUsage::CopyDst;
            bd.memory = rhi::MemoryType::CPUToGPU;
            bd.size = 1024u * sizeof(uint32_t);
            step = TakeHandle(device.CreateBuffer(bd), m_meshIdx32Buf);
        }

        if (step.IsOk()) {
            m_graphics.SetDefaultPipelines(m_quadPipeline, m_meshPipeline);
            m_graphics.SetDefaultSampler(m_sampler);
            m_graphics.SetWhiteTexture(m_whiteTex);
            m_initialized = true;
        } else {
            Shutdown();
        }
        return step;
    }

    void Shutdown() noexcept {
        if (m_device != nullptr) {
            (void)m_device->WaitIdle();
            auto destroyBuf = [&](rhi::BufferHandle& h) {
                if (h.IsValid()) {
                    (void)m_device->DestroyBuffer(h);
                    h = {};
                }
            };
            auto destroyBg = [&](rhi::BindGroupHandle& h) {
                if (h.IsValid()) {
                    (void)m_device->DestroyBindGroup(h);
                    h = {};
                }
            };
            auto destroyPso = [&](rhi::RenderPipelineHandle& h) {
                if (h.IsValid()) {
                    (void)m_device->DestroyRenderPipeline(h);
                    h = {};
                }
            };
            auto destroySh = [&](rhi::ShaderModuleHandle& h) {
                if (h.IsValid()) {
                    (void)m_device->DestroyShaderModule(h);
                    h = {};
                }
            };
            auto destroyPl = [&](rhi::PipelineLayoutHandle& h) {
                if (h.IsValid()) {
                    (void)m_device->DestroyPipelineLayout(h);
                    h = {};
                }
            };
            auto destroyBgl = [&](rhi::BindGroupLayoutHandle& h) {
                if (h.IsValid()) {
                    (void)m_device->DestroyBindGroupLayout(h);
                    h = {};
                }
            };
            auto destroyView = [&](rhi::TextureViewHandle& h) {
                if (h.IsValid()) {
                    (void)m_device->DestroyTextureView(h);
                    h = {};
                }
            };
            auto destroyTex = [&](rhi::TextureHandle& h) {
                if (h.IsValid()) {
                    (void)m_device->DestroyTexture(h);
                    h = {};
                }
            };

            destroyBg(m_viewportBg);
            destroyBuf(m_meshIdx32Buf);
            destroyBuf(m_meshIdx16Buf);
            destroyBuf(m_meshVertBuf);
            destroyBuf(m_instanceBuf);
            destroyBuf(m_viewportUbo);

            destroyPso(m_meshPipeline);
            destroyPso(m_quadPipeline);
            destroySh(m_meshFs);
            destroySh(m_meshVs);
            destroySh(m_quadFs);
            destroySh(m_quadVs);
            destroyPl(m_meshPipeLayout);
            destroyPl(m_quadPipeLayout);
            destroyBgl(m_viewportBgl);
            destroyBgl(m_meshTexBgl);
            destroyBgl(m_quadTexBgl);
            if (m_sampler.IsValid()) {
                (void)m_device->DestroySampler(m_sampler);
                m_sampler = {};
            }
            destroyView(m_colorView);
            destroyTex(m_colorTex);
            destroyView(m_whiteView);
            destroyTex(m_whiteTex);

            (void)m_device->WaitIdle();
            m_device->CollectGarbage();
        }
        m_batcher.Reset();
        m_graphics = render::Graphics2D{};
        m_device = nullptr;
        m_initialized = false;
    }

    [[nodiscard]] Result<void> UploadTextureRgba8(rhi::TextureHandle tex, uint32_t w, uint32_t h,
                                                  Span<const uint8_t> pixels) noexcept {
        if (m_device == nullptr || !tex.IsValid() || w == 0u || h == 0u) {
            return Error{ErrorCode::InvalidArgument, "Bud02", "invalid texture upload arguments"};
        }
        size_t rowBytes = 0u;
        size_t expectedBytes = 0u;
        if (!CheckedMulSize(static_cast<size_t>(w), 4u, rowBytes) ||
            !CheckedMulSize(rowBytes, static_cast<size_t>(h), expectedBytes) ||
            rowBytes > UINT32_MAX || pixels.Size() != expectedBytes ||
            (expectedBytes != 0u && pixels.Data() == nullptr)) {
            return Error{ErrorCode::InvalidArgument, "Bud02", "texture upload buffer size mismatch"};
        }
        rhi::BufferDesc bd{};
        bd.label = StringView("Bud02.TexUpload");
        bd.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst;
        bd.memory = rhi::MemoryType::CPUToGPU;
        bd.size = pixels.Size();
        rhi::BufferHandle staging{};
        Result<void> step = TakeHandle(m_device->CreateBuffer(bd), staging);
        if (step.IsErr()) {
            return step;
        }
        step = m_device->WriteBuffer(staging, 0u, pixels);
        if (step.IsOk()) {
            rhi::CommandEncoder enc;
            step = enc.Initialize(*m_device, m_alloc, {});
            if (step.IsOk()) {
                rhi::BufferTextureCopy copy{};
                copy.buffer = staging;
                copy.bytesPerRow = w * 4u;
                copy.rowsPerImage = h;
                copy.texture = tex;
                copy.extent = rhi::Extent3D{w, h, 1u};
                step = enc.CopyBufferToTexture(copy);
            }
            if (step.IsOk()) {
                Result<rhi::CommandBuffer> cmd = enc.Finish();
                if (cmd.IsErr()) {
                    step = cmd.GetError();
                } else {
                    Result<rhi::SubmissionToken> sub = m_device->Submit(cmd.Value());
                    if (sub.IsErr()) {
                        step = sub.GetError();
                    } else {
                        step = m_device->WaitIdle();
                    }
                }
            } else {
                enc.Abort();
            }
        }
        const Result<void> destroyed = m_device->DestroyBuffer(staging);
        m_device->Poll();
        m_device->CollectGarbage();
        return step.IsOk() ? destroyed : step;
    }

    [[nodiscard]] Result<void> RenderAndSubmit(rhi::ColorF clearColor) noexcept {
        render::BatcherConfig bcfg{};
        bcfg.maxTextureSlots = 4u;
        bcfg.uploadChunkBytes = 2u * 1024u * 1024u;
        Result<void> step = m_batcher.Compile(m_graphics, bcfg);
        if (step.IsErr()) {
            return step;
        }

        const Span<const render::DrawBatch2D> batches = m_batcher.Batches();
        struct GroupPair {
            rhi::BindGroupHandle handles[2]{};
        };
        struct TransientView {
            rhi::TextureHandle tex{};
            rhi::TextureViewHandle view{};
        };
        Array<GroupPair> pairs(m_alloc);
        Array<render::BatchBindings2D> bindings(m_alloc);
        Array<rhi::BindGroupHandle> frameBgs(m_alloc);
        Array<TransientView> transientViews(m_alloc);
        const size_t reserveCount = batches.Size() > 0u ? batches.Size() : 1u;
        if (!pairs.Reserve(reserveCount) || !bindings.Reserve(reserveCount) ||
            !frameBgs.Reserve(reserveCount) || !transientViews.Reserve(16u)) {
            return Error{ErrorCode::OutOfMemory, "Bud02", "frame binding reserve failed"};
        }

        auto resolveView = [&](rhi::TextureHandle t) -> Result<rhi::TextureViewHandle> {
            if (!t.IsValid() || t == m_whiteTex) {
                return Result<rhi::TextureViewHandle>::Success(m_whiteView);
            }
            for (size_t i = 0; i < transientViews.Size(); ++i) {
                if (transientViews.Data()[i].tex == t) {
                    return Result<rhi::TextureViewHandle>::Success(transientViews.Data()[i].view);
                }
            }
            rhi::TextureViewDesc tvd{};
            tvd.label = StringView("Bud02.FrameView");
            Result<rhi::TextureViewHandle> v = m_device->CreateTextureView(t, tvd);
            if (v.IsErr()) {
                return v.GetError();
            }
            if (!transientViews.TryPushBack(TransientView{t, v.Value()})) {
                (void)m_device->DestroyTextureView(v.Value());
                return Result<rhi::TextureViewHandle>::Failure(Error{ErrorCode::OutOfMemory, "Bud02", "view push"});
            }
            return v;
        };

        for (size_t bi = 0; bi < batches.Size() && step.IsOk(); ++bi) {
            const render::DrawBatch2D& b = batches[bi];
            rhi::BindGroupHandle texBg{};
            if (b.kind == render::Draw2DKind::InstancedQuad48B) {
                rhi::TextureViewHandle views[4] = {m_whiteView, m_whiteView, m_whiteView, m_whiteView};
                for (uint32_t s = 0; s < b.textureSlotCount && s < 4u; ++s) {
                    Result<rhi::TextureViewHandle> tv = resolveView(b.textureSlots[s]);
                    if (tv.IsErr()) {
                        step = tv.GetError();
                        break;
                    }
                    views[s] = tv.Value();
                }
                if (step.IsErr()) {
                    break;
                }
                const rhi::SamplerHandle samp = b.key.sampler.IsValid() ? b.key.sampler : m_sampler;
                const rhi::BindGroupEntry entries[8] = {
                    {0u, rhi::BindGroupResource::FromTextureView(views[0])},
                    {1u, rhi::BindGroupResource::FromTextureView(views[1])},
                    {2u, rhi::BindGroupResource::FromTextureView(views[2])},
                    {3u, rhi::BindGroupResource::FromTextureView(views[3])},
                    {4u, rhi::BindGroupResource::FromSampler(samp)},
                    {5u, rhi::BindGroupResource::FromSampler(samp)},
                    {6u, rhi::BindGroupResource::FromSampler(samp)},
                    {7u, rhi::BindGroupResource::FromSampler(samp)},
                };
                step = TakeHandle(m_device->CreateBindGroup({StringView("Bud02.QuadBG"), m_quadTexBgl,
                                                             Span<const rhi::BindGroupEntry>(entries, 8u)}),
                                  texBg);
            } else {
                const rhi::TextureHandle srcTex = b.textureSlotCount > 0u ? b.textureSlots[0] : rhi::TextureHandle{};
                Result<rhi::TextureViewHandle> tv = resolveView(srcTex);
                if (tv.IsErr()) {
                    step = tv.GetError();
                    break;
                }
                const rhi::SamplerHandle samp = b.key.sampler.IsValid() ? b.key.sampler : m_sampler;
                const rhi::BindGroupEntry entries[2] = {
                    {0u, rhi::BindGroupResource::FromTextureView(tv.Value())},
                    {1u, rhi::BindGroupResource::FromSampler(samp)},
                };
                step = TakeHandle(m_device->CreateBindGroup({StringView("Bud02.MeshBG"), m_meshTexBgl,
                                                             Span<const rhi::BindGroupEntry>(entries, 2u)}),
                                  texBg);
            }
            if (step.IsOk()) {
                if (!frameBgs.TryPushBack(texBg)) {
                    (void)m_device->DestroyBindGroup(texBg);
                    step = Error{ErrorCode::OutOfMemory, "Bud02", "bg list push"};
                } else if (!pairs.TryPushBack(GroupPair{{texBg, m_viewportBg}})) {
                    step = Error{ErrorCode::OutOfMemory, "Bud02", "bg list push"};
                }
            }
        }

        if (step.IsOk()) {
            for (size_t i = 0; i < pairs.Size(); ++i) {
                render::BatchBindings2D bb{};
                bb.groups = Span<const rhi::BindGroupHandle>(pairs.Data()[i].handles, 2u);
                bb.textureGroup = 0u;
                if (!bindings.TryPushBack(bb)) {
                    step = Error{ErrorCode::OutOfMemory, "Bud02", "bindings push"};
                    break;
                }
            }
        }

        if (step.IsOk()) {
            if (batches.IsEmpty()) {
                rhi::CommandEncoder enc;
                step = enc.Initialize(*m_device, m_alloc, {});
                if (step.IsOk()) {
                    rhi::RenderPassColorAttachment att{};
                    att.view = m_colorView;
                    att.loadOp = rhi::LoadOp::Clear;
                    att.storeOp = rhi::StoreOp::Store;
                    att.clearValue = clearColor;
                    rhi::RenderPassDesc pd{};
                    pd.label = StringView("Bud02.Clear");
                    pd.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&att, 1u);
                    step = enc.BeginRenderPass(pd);
                    if (step.IsOk()) {
                        step = enc.EndRenderPass();
                    }
                    if (step.IsOk()) {
                        Result<rhi::CommandBuffer> cmd = enc.Finish();
                        if (cmd.IsErr()) {
                            step = cmd.GetError();
                        } else {
                            Result<rhi::SubmissionToken> sub = m_device->Submit(cmd.Value());
                            step = sub.IsOk() ? m_device->WaitIdle() : sub.GetError();
                        }
                    } else {
                        enc.Abort();
                    }
                }
            } else {
                render::BatchSubmitConfig scfg{};
                scfg.device = m_device;
                scfg.colorTarget = m_colorView;
                scfg.targetExtent = rhi::Extent2D{kTargetWidth, kTargetHeight};
                scfg.instanceGpuBuffer = m_instanceBuf;
                scfg.meshVertexGpuBuffer = m_meshVertBuf;
                scfg.meshIndex16GpuBuffer = m_meshIdx16Buf;
                scfg.meshIndex32GpuBuffer = m_meshIdx32Buf;
                scfg.initialColorLoadOp = rhi::LoadOp::Clear;
                scfg.clearColor = clearColor;
                scfg.completeFinalSubmission = true;
                scfg.bindings = bindings.AsSpan();
                Result<render::BatchSubmitResult> sr = m_batcher.SubmitToDevice(m_graphics, scfg);
                if (sr.IsErr()) {
                    step = sr.GetError();
                } else {
                    step = m_device->WaitIdle();
                }
            }
        }

        for (size_t i = 0; i < frameBgs.Size(); ++i) {
            (void)m_device->DestroyBindGroup(frameBgs.Data()[i]);
        }
        for (size_t i = 0; i < transientViews.Size(); ++i) {
            (void)m_device->DestroyTextureView(transientViews.Data()[i].view);
        }
        m_device->Poll();
        m_device->CollectGarbage();
        return step;
    }

    [[nodiscard]] render::Graphics2D& Graphics() noexcept { return m_graphics; }
    [[nodiscard]] rhi::TextureHandle ColorTarget() const noexcept { return m_colorTex; }
    [[nodiscard]] rhi::TextureHandle WhiteTexture() const noexcept { return m_whiteTex; }
    [[nodiscard]] rhi::SamplerHandle Sampler() const noexcept { return m_sampler; }
    [[nodiscard]] rhi::RenderPipelineHandle QuadPipeline() const noexcept { return m_quadPipeline; }
    [[nodiscard]] rhi::RenderPipelineHandle MeshPipeline() const noexcept { return m_meshPipeline; }

private:
    AllocatorContext m_alloc{};
    rhi::IDevice* m_device = nullptr;
    bool m_initialized = false;

    render::Graphics2D m_graphics;
    render::Batcher2D m_batcher;

    rhi::TextureHandle m_whiteTex{};
    rhi::TextureViewHandle m_whiteView{};
    rhi::TextureHandle m_colorTex{};
    rhi::TextureViewHandle m_colorView{};
    rhi::SamplerHandle m_sampler{};
    rhi::BindGroupLayoutHandle m_quadTexBgl{};
    rhi::BindGroupLayoutHandle m_meshTexBgl{};
    rhi::BindGroupLayoutHandle m_viewportBgl{};
    rhi::PipelineLayoutHandle m_quadPipeLayout{};
    rhi::PipelineLayoutHandle m_meshPipeLayout{};
    rhi::ShaderModuleHandle m_quadVs{};
    rhi::ShaderModuleHandle m_quadFs{};
    rhi::ShaderModuleHandle m_meshVs{};
    rhi::ShaderModuleHandle m_meshFs{};
    rhi::RenderPipelineHandle m_quadPipeline{};
    rhi::RenderPipelineHandle m_meshPipeline{};
    rhi::BufferHandle m_viewportUbo{};
    rhi::BindGroupHandle m_viewportBg{};
    rhi::BufferHandle m_instanceBuf{};
    rhi::BufferHandle m_meshVertBuf{};
    rhi::BufferHandle m_meshIdx16Buf{};
    rhi::BufferHandle m_meshIdx32Buf{};
};

struct BundlePayloads {
    Array<uint8_t> cfg;
    Array<uint8_t> largeBlob;
    Array<uint8_t> script;
    Array<uint8_t> texture;
    Array<uint8_t> preload;
    Array<uint8_t> scene;
    Array<uint8_t> optionalCache;

    uint64_t largeDigest = 0;
    uint64_t textureDigest = 0;

    explicit BundlePayloads(AllocatorContext alloc) noexcept
        : cfg(alloc),
          largeBlob(alloc),
          script(alloc),
          texture(alloc),
          preload(alloc),
          scene(alloc),
          optionalCache(alloc) {}

    static bool FillTagged(Array<uint8_t>& out, const char magic[4], size_t totalBytes, uint8_t seed) noexcept {
        out.Clear();
        if (totalBytes < 4u || !out.Reserve(totalBytes)) {
            return false;
        }
        for (size_t i = 0; i < 4u; ++i) {
            if (!out.TryPushBack(static_cast<uint8_t>(magic[i]))) {
                return false;
            }
        }
        for (size_t i = 4u; i < totalBytes; ++i) {
            if (!out.TryPushBack(static_cast<uint8_t>((seed + i * 31u + (i >> 5)) & 0xffu))) {
                return false;
            }
        }
        return true;
    }

    static bool FillSolidTexture(Array<uint8_t>& out, uint16_t w, uint16_t h, uint8_t r, uint8_t g, uint8_t b,
                                 uint8_t a) noexcept {
        out.Clear();
        const size_t pixelBytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
        const size_t totalBytes = 8u + pixelBytes;
        if (!out.Reserve(totalBytes)) {
            return false;
        }
        const uint8_t hdr[8] = {'N',
                                'R',
                                'G',
                                '1',
                                static_cast<uint8_t>(w & 0xffu),
                                static_cast<uint8_t>((w >> 8) & 0xffu),
                                static_cast<uint8_t>(h & 0xffu),
                                static_cast<uint8_t>((h >> 8) & 0xffu)};
        for (uint8_t byte : hdr) {
            if (!out.TryPushBack(byte)) {
                return false;
            }
        }
        const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
        for (size_t i = 0; i < count; ++i) {
            if (!out.TryPushBack(r) || !out.TryPushBack(g) || !out.TryPushBack(b) || !out.TryPushBack(a)) {
                return false;
            }
        }
        return true;
    }

    bool PopulateA() noexcept {
        // Bundle A renders bright emerald-green sprite (40, 210, 120, 255)
        const bool ok = FillTagged(cfg, "NBL1", kCfgBytesA, 0x11) &&
                        FillTagged(largeBlob, "NBL1", kLargeBlobBytesA, 0x22) &&
                        FillTagged(script, "NSR1", kScriptBytesA, 0x33) &&
                        FillSolidTexture(texture, kTexWidthA, kTexHeightA, 40u, 210u, 120u, 255u) &&
                        FillTagged(preload, "NBL1", kPreloadBytesA, 0x55) &&
                        FillTagged(scene, "NSC1", kSceneBytesA, 0x66) &&
                        FillTagged(optionalCache, "NBL1", kOptionalCacheBytesA, 0x77);
        if (ok) {
            largeDigest = Fnv1a64(largeBlob.Data(), largeBlob.Size());
            textureDigest = Fnv1a64(texture.Data(), texture.Size());
        }
        return ok;
    }

    bool PopulateB() noexcept {
        // Bundle B renders bright royal-blue sprite (60, 130, 240, 255)
        const bool ok = FillTagged(cfg, "NBL1", kCfgBytesB, 0x81) &&
                        FillTagged(largeBlob, "NBL1", kLargeBlobBytesB, 0x92) &&
                        FillTagged(script, "NSR1", kScriptBytesB, 0xa3) &&
                        FillSolidTexture(texture, kTexWidthB, kTexHeightB, 60u, 130u, 240u, 255u) &&
                        FillTagged(preload, "NBL1", kPreloadBytesB, 0xc5) &&
                        FillTagged(scene, "NSC1", kSceneBytesB, 0xd6) &&
                        FillTagged(optionalCache, "NBL1", 4096u, 0xe7);
        if (ok) {
            largeDigest = Fnv1a64(largeBlob.Data(), largeBlob.Size());
            textureDigest = Fnv1a64(texture.Data(), texture.Size());
        }
        return ok;
    }
};

inline asset::Content MakeContent(asset::AssetVersion version, Span<const uint8_t> bytes) noexcept {
    return asset::Content{version, static_cast<uint32_t>(bytes.Size()), Fnv1a64(bytes.Data(), bytes.Size())};
}

struct BundleGpuExtra {
    rhi::TextureHandle textures[4]{};
    uint32_t count = 0;

    Result<void> Allocate(rhi::IDevice& device, Bud02GpuRenderer& renderer, uint32_t texCount, uint8_t r, uint8_t g,
                          uint8_t b, AllocatorContext stagingAlloc) noexcept {
        Release(device);
        const size_t pxBytes = static_cast<size_t>(kExtraTexWidth) * static_cast<size_t>(kExtraTexHeight) * 4u;
        Array<uint8_t> pixels(stagingAlloc);
        if (!pixels.Reserve(pxBytes)) {
            return Error{ErrorCode::OutOfMemory, "Bud02", "extra tex staging oom"};
        }
        for (size_t i = 0; i < static_cast<size_t>(kExtraTexWidth) * static_cast<size_t>(kExtraTexHeight); ++i) {
            if (!pixels.TryPushBack(r) || !pixels.TryPushBack(g) || !pixels.TryPushBack(b) ||
                !pixels.TryPushBack(255u)) {
                return Error{ErrorCode::OutOfMemory, "Bud02", "extra tex pixel fill oom"};
            }
        }
        for (uint32_t i = 0; i < texCount && i < 4u; ++i) {
            rhi::TextureDesc td{};
            td.label = StringView("Bud02.BundleExtraTex");
            td.dimension = rhi::TextureDimension::Dim2D;
            td.format = rhi::Format::RGBA8Unorm;
            td.extent = rhi::Extent3D{kExtraTexWidth, kExtraTexHeight, 1u};
            td.mipLevels = 1u;
            td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
            Result<rhi::TextureHandle> created = device.CreateTexture(td);
            if (created.IsErr()) {
                Release(device);
                return created.GetError();
            }
            textures[count++] = created.Value();
            Result<void> up = renderer.UploadTextureRgba8(created.Value(), kExtraTexWidth, kExtraTexHeight,
                                                          pixels.AsSpan());
            if (up.IsErr()) {
                Release(device);
                return up;
            }
        }
        return Result<void>::Success();
    }

    void Release(rhi::IDevice& device) noexcept {
        for (uint32_t i = 0; i < count; ++i) {
            if (textures[i].IsValid()) {
                (void)device.DestroyTexture(textures[i]);
                textures[i] = {};
            }
        }
        count = 0;
        (void)device.WaitIdle();
        device.Poll();
        device.CollectGarbage();
    }
};

// WP-06 keeps the scene and GPU bridge outside nova_asset. Own them in the
// measured bundle domain, with leases released before the manager is retired.
class BundleMount {
public:
    BundleMount(AllocatorContext allocator, asset::Domain domain, asset::Manifest&& manifest) noexcept
        : registry(std::move(manifest)), world(domain.world, allocator), assets(allocator, domain),
          visual(allocator, assets), bindings(allocator) {}

    const asset::Manifest& Registry() const noexcept { return registry; }
    SceneWorld& World() noexcept { return world; }
    asset::AssetManager& Assets() noexcept { return assets; }
    asset::Hydration& Visual() noexcept { return visual; }
    const asset::ReadLease* Binding(asset::AssetGUID guid) const noexcept {
        for (const auto& lease : bindings) {
            if (lease && lease.Ticket().key.guid == guid) {
                return &lease;
            }
        }
        return nullptr;
    }

private:
    friend class BundleSwitch;
    asset::Manifest registry;
    SceneWorld world;
    asset::AssetManager assets;
    asset::Hydration visual;
    Array<asset::ReadLease> bindings;
};

struct Bud02BinderContext {
    rhi::IDevice* device = nullptr;
    const BundlePayloads* payloads = nullptr;
    size_t stagingScratchBytes = 0;
    bool holdScratchThroughFinalize = false;
    Array<uint8_t>* activeStaging = nullptr;
    uint32_t visited = 0;

    template <class T>
    static Result<asset::ReadLease> LoadPublishAcquire(BundleMount& mount, const asset::BundleEntry& entry,
                                                       Span<const uint8_t> bytes) noexcept {
        auto req = mount.Assets().Load<T>(entry.key, MakeContent(1u, bytes));
        if (!req) {
            return req.GetError();
        }
        const asset::Subscription subscription = req.Value().subscription;
        const asset::LoadTicket ticket = subscription.ticket;
        auto comp = mount.Assets().Complete(ticket, bytes);
        if (!comp) {
            (void)mount.Assets().Cancel(subscription);
            (void)mount.Assets().RetryPendingReleases();
            return comp.GetError();
        }
        auto pub = mount.Assets().Publish(ticket);
        if (!pub) {
            (void)mount.Assets().Cancel(subscription);
            (void)mount.Assets().RetryPendingReleases();
            return pub.GetError();
        }
        return mount.Assets().Acquire(req.Value().handle);
    }

    Result<asset::ReadLease> Bind(BundleMount& mount, const asset::BundleEntry& entry) noexcept {
        ++visited;

        if (stagingScratchBytes > 0u && activeStaging != nullptr && activeStaging->IsEmpty()) {
            if (!activeStaging->Reserve(stagingScratchBytes)) {
                return Error{ErrorCode::OutOfMemory, "Bud02", "staging scratch oom"};
            }
            for (size_t i = 0; i < stagingScratchBytes; ++i) {
                if (!activeStaging->TryPushBack(static_cast<uint8_t>((i * 19u + visited) & 0xffu))) {
                    return Error{ErrorCode::OutOfMemory, "Bud02", "staging fill oom"};
                }
            }
        }

        if (entry.key.guid == kGuidCfg) {
            return LoadPublishAcquire<asset::Blob>(mount, entry, payloads->cfg.AsSpan());
        }
        if (entry.key.guid == kGuidLargeBlob) {
            return LoadPublishAcquire<asset::Blob>(mount, entry, payloads->largeBlob.AsSpan());
        }
        if (entry.key.guid == kGuidScript) {
            return LoadPublishAcquire<asset::Script>(mount, entry, payloads->script.AsSpan());
        }
        if (entry.key.guid == kGuidTexture) {
            auto rebuilt = mount.Visual().Rebuild(*device);
            if (!rebuilt) {
                return rebuilt.GetError();
            }
            const Span<const uint8_t> texBytes = payloads->texture.AsSpan();
            auto pending = mount.Visual().RequestTexture(entry.key, MakeContent(1u, texBytes));
            if (!pending) {
                return pending.GetError();
            }
            const asset::LoadTicket ticket = pending.Value().request.subscription.ticket;
            auto comp = mount.Assets().Complete(ticket, texBytes);
            if (!comp) {
                return comp.GetError();
            }
            auto pub = mount.Assets().Publish(ticket);
            if (!pub) {
                return pub.GetError();
            }
            return mount.Assets().Acquire(pending.Value().request.handle);
        }
        if (entry.key.guid == kGuidPreload) {
            return LoadPublishAcquire<asset::Blob>(mount, entry, payloads->preload.AsSpan());
        }
        if (entry.key.guid == kGuidScene) {
            const bool isAlpha = (mount.Registry().GameId() == StringView("game.alpha"));
            auto player = mount.World().Spawn(kPlayerUuid, Attributes{isAlpha ? 42 : 77, {}},
                                              Transform2D::Translation(isAlpha ? Vec2{128.0f, 120.0f}
                                                                               : Vec2{128.0f, 120.0f}));
            if (!player) {
                return player.GetError();
            }
            auto follower = mount.World().Spawn(kFollowerUuid, Attributes{isAlpha ? 15 : 35, kPlayerUuid},
                                                Transform2D::Translation({16.0f, 12.0f}));
            if (!follower) {
                return follower.GetError();
            }
            auto parented = mount.World().SetParent(follower.Value(), player.Value());
            if (!parented) {
                return parented.GetError();
            }
            auto refreshed = mount.World().Refresh();
            if (!refreshed) {
                return refreshed.GetError();
            }
            return LoadPublishAcquire<asset::Scene>(mount, entry, payloads->scene.AsSpan());
        }
        return Error{ErrorCode::IncompatibleContent, "Bud02", "unknown guid"};
    }

    Result<void> Finalize(BundleMount& mount) noexcept {
        auto ticket = mount.Visual().Upload();
        if (!ticket) {
            return ticket.GetError();
        }
        auto waited = device->WaitIdle();
        if (!waited) {
            return waited.GetError();
        }
        device->Poll();
        device->CollectGarbage();
        auto finished = mount.Visual().Finish(ticket.Value());
        if (!finished) {
            return finished.GetError();
        }
        if (!holdScratchThroughFinalize && activeStaging != nullptr) {
            activeStaging->Reset();
        }
        return Result<void>::Success();
    }
};

// Keep a bound candidate separate until the T3 sample. Only AtomicCommit
// retires the active mount, after which retained ReadLeases still own their data.
class BundleSwitch {
public:
    BundleSwitch(AllocatorContext allocator, uint64_t session) noexcept : m_allocator(allocator), m_session(session) {}

    BundleMount* Active() const noexcept { return m_active.Get(); }
    void Rollback() noexcept {
        m_candidate.Reset();
        m_bound = false;
    }

    [[nodiscard]] Result<void> Prepare(StringView json) noexcept {
        Rollback();
        auto manifest = asset::Manifest::Parse(m_allocator, json, false);
        if (!manifest) {
            return manifest.GetError();
        }
        if (m_epoch == UINT16_MAX) {
            return Error{ErrorCode::Overflow, "Bud02", "bundle switch epoch overflow"};
        }
        const uint16_t slot = ++m_epoch;
        const asset::Domain domain{m_session, slot, PackWorld(slot, 1u)};
        auto candidate = MakeUnique<BundleMount>(m_allocator, m_allocator, domain, std::move(manifest.Value()));
        if (!candidate || !candidate->Assets().IsValid()) {
            return Error{ErrorCode::OutOfMemory, "Bud02", "mount allocation"};
        }
        auto initialized = candidate->World().Initialize();
        if (!initialized) {
            return initialized.GetError();
        }
        m_candidate = std::move(candidate);
        return {};
    }

    [[nodiscard]] Result<void> Bind(Bud02BinderContext& ctx) noexcept {
        if (!m_candidate || m_bound) {
            return Error{ErrorCode::InvalidState, "Bud02", "no prepared candidate"};
        }
        const auto& registry = m_candidate->Registry();
        auto& bindings = m_candidate->bindings;
        if (!bindings.Reserve(registry.Closure().Size())) {
            return Error{ErrorCode::OutOfMemory, "Bud02", "lease table"};
        }
        for (const uint32_t index : registry.Closure()) {
            auto bound = ctx.Bind(*m_candidate, registry.Entries()[index]);
            if (!bound) {
                return bound.GetError();
            }
            if (!bindings.TryPushBack(std::move(bound.Value()))) {
                return Error{ErrorCode::OutOfMemory, "Bud02", "lease append"};
            }
        }
        auto result = ctx.Finalize(*m_candidate);
        m_bound = result.IsOk();
        return result;
    }

    [[nodiscard]] Result<void> AtomicCommit() noexcept {
        if (!m_bound) {
            return Error{ErrorCode::InvalidState, "Bud02", "no bound candidate"};
        }
        m_active = std::move(m_candidate);
        m_bound = false;
        return {};
    }

private:
    AllocatorContext m_allocator;
    uint64_t m_session;
    uint16_t m_epoch = 0;
    bool m_bound = false;
    Unique<BundleMount> m_active;
    Unique<BundleMount> m_candidate;
};

inline void CaptureTimelineSample(SuiteState& st, SuiteReport& report, const BackendHostHooks& hooks,
                                  MemoryAttributionRig& rig, TrackingDeviceProxy* proxy, uint32_t seq,
                                  const char* phaseName, bool deviceOpen,
                                  bool& hasT0Baseline, uint64_t& t0PrivateUsage, uint64_t& t0ManagedCpu) noexcept {
    if (seq >= 6u) {
        return;
    }
    TimelineSample& s = report.timeline[seq];
    s = TimelineSample{};
    s.sampleSeq = seq;
    snprintf(s.phase, sizeof(s.phase), "%s", phaseName != nullptr ? phaseName : "");
    s.timestampUs = hooks.nowUs != nullptr ? hooks.nowUs(hooks.user) : -1.0;
    BUD02_CHECK(st, isfinite(s.timestampUs) && s.timestampUs >= 0.0);
    if (seq > 0u) {
        BUD02_CHECK(st, s.timestampUs >= report.timeline[seq - 1u].timestampUs);
    }

    s.hierarchyValid = rig.VerifyHierarchyInvariants();
    BUD02_CHECK(st, s.hierarchyValid);

    s.globalCpu = rig.accounting.Global();
    s.domCore = rig.accounting.Stats(rig.core);
    s.domScene = rig.accounting.Stats(rig.scene);
    s.domRender = rig.accounting.Stats(rig.render);
    s.domUi = rig.accounting.Stats(rig.ui);
    s.domAsset = rig.accounting.Stats(rig.asset);
    s.domBundleA = rig.accounting.Stats(rig.bundleA);
    s.domBundleB = rig.accounting.Stats(rig.bundleB);
    s.domStaging = rig.accounting.Stats(rig.staging);

    // Explicit overflow-checked rollup & counter-balance assertions.
    uint64_t assetSum = 0u;
    const bool assetSumOk = CheckedAddU64(s.domBundleA.activeBytes, s.domBundleB.activeBytes, assetSum) &&
                            CheckedAddU64(assetSum, s.domStaging.activeBytes, assetSum);
    BUD02_CHECK(st, assetSumOk && s.domAsset.activeBytes == assetSum);
    uint64_t rootSum = 0u;
    const bool rootSumOk = CheckedAddU64(s.domCore.activeBytes, s.domScene.activeBytes, rootSum) &&
                           CheckedAddU64(rootSum, s.domRender.activeBytes, rootSum) &&
                           CheckedAddU64(rootSum, s.domUi.activeBytes, rootSum) &&
                           CheckedAddU64(rootSum, s.domAsset.activeBytes, rootSum);
    BUD02_CHECK(st, rootSumOk && s.globalCpu.activeBytes == rootSum);

    s.oracleLiveA = rig.oracle.liveA;
    s.oracleLiveB = rig.oracle.liveB;
    s.oracleLiveStaging = rig.oracle.liveStaging;
    s.oraclePeakSimultaneous = rig.oracle.peakAssetSimultaneous;
    uint64_t oracleIndepSum = 0u;
    const bool oracleIndepOk = CheckedAddU64(rig.oracle.peakA, rig.oracle.peakB, oracleIndepSum) &&
                               CheckedAddU64(oracleIndepSum, rig.oracle.peakStaging, oracleIndepSum);
    BUD02_CHECK(st, oracleIndepOk);
    s.oracleIndepPeakSum = oracleIndepOk ? oracleIndepSum : UINT64_MAX;
    s.oracleAAtPeak = rig.oracle.aAtSimultaneousPeak;
    s.oracleBAtPeak = rig.oracle.bAtSimultaneousPeak;
    s.oracleStagingAtPeak = rig.oracle.stagingAtSimultaneousPeak;

    s.tagSummary = rig.tagRegistry.GlobalSummary();
    s.tagsBalanced = rig.tagRegistry.VerifyAllBalances();
    BUD02_CHECK(st, s.tagsBalanced && s.tagSummary.cpuLiveBytes == s.globalCpu.activeBytes);

    if (proxy != nullptr) {
        s.gpu = proxy->Snapshot();
    } else {
        s.gpu = GpuTrackedSnapshot{};
    }

    if (hooks.samplePlatform != nullptr) {
        hooks.samplePlatform(hooks.user, phaseName, seq, deviceOpen, s.platform);
    }

    // Never-zero invariant on available browser/WASM counters.
    if (s.platform.wasmLinearMemoryBytes.available) {
        BUD02_CHECK(st, s.platform.wasmLinearMemoryBytes.value > 0u);
    }
    if (s.platform.jsHeapUsedBytes.available) {
        BUD02_CHECK(st, s.platform.jsHeapUsedBytes.value > 0u);
    }
    if (s.platform.jsHeapTotalBytes.available) {
        BUD02_CHECK(st, s.platform.jsHeapTotalBytes.value > 0u);
    }
    if (s.platform.jsHeapLimitBytes.available) {
        BUD02_CHECK(st, s.platform.jsHeapLimitBytes.value > 0u);
    }

    // Preserve legacy residuals. Process-private bytes include runtime overhead,
    // and unused WASM capacity is part of the linear memory residual.
    if (s.platform.privateUsageBytes.available) {
        int64_t unmanaged = 0;
        const bool unmanagedOk =
            CheckedSubU64ToI64(s.platform.privateUsageBytes.value, s.globalCpu.activeBytes, unmanaged);
        BUD02_CHECK(st, unmanagedOk);
        s.thirdPartyUnmanagedOsPrivateBytes =
            unmanagedOk ? OptionalI64::Some(unmanaged)
                        : OptionalI64::Unavailable("signed 64-bit overflow computing OS private residual");
        if (!hasT0Baseline) {
            hasT0Baseline = true;
            t0PrivateUsage = s.platform.privateUsageBytes.value;
            t0ManagedCpu = s.globalCpu.activeBytes;
        }
        int64_t deltaPriv = 0;
        int64_t deltaManaged = 0;
        int64_t deltaUnmanaged = 0;
        const bool deltaOk = CheckedSubU64ToI64(s.platform.privateUsageBytes.value, t0PrivateUsage, deltaPriv) &&
                             CheckedSubU64ToI64(s.globalCpu.activeBytes, t0ManagedCpu, deltaManaged) &&
                             CheckedSubI64(deltaPriv, deltaManaged, deltaUnmanaged);
        BUD02_CHECK(st, deltaOk);
        s.thirdPartyUnmanagedOsPrivateDeltaFromT0Bytes =
            deltaOk ? OptionalI64::Some(deltaUnmanaged)
                    : OptionalI64::Unavailable("signed 64-bit overflow computing OS private delta residual");
    } else {
        s.thirdPartyUnmanagedOsPrivateBytes = OptionalI64::Unavailable(
            "Derived from OS process private_usage_bytes which is unavailable in browser sandbox");
        s.thirdPartyUnmanagedOsPrivateDeltaFromT0Bytes = OptionalI64::Unavailable(
            "Derived from OS process private_usage_bytes which is unavailable in browser sandbox");
    }

    if (s.platform.wasmLinearMemoryBytes.available) {
        int64_t wasmUnmanaged = 0;
        const bool wasmOk =
            CheckedSubU64ToI64(s.platform.wasmLinearMemoryBytes.value, s.globalCpu.activeBytes, wasmUnmanaged);
        BUD02_CHECK(st, wasmOk && wasmUnmanaged > 0);
        s.wasmLinearMemoryUnmanagedBytes =
            wasmOk ? OptionalI64::Some(wasmUnmanaged)
                   : OptionalI64::Unavailable("signed 64-bit overflow computing WASM unmanaged residual");
    } else {
        s.wasmLinearMemoryUnmanagedBytes = OptionalI64::Unavailable(
            "Native Windows x64 process has no WASM linear memory; see third_party_unmanaged_os_private_bytes");
    }

    if (seq + 1u > report.timelineCount) {
        report.timelineCount = seq + 1u;
    }
}

struct HudRuntime {
    ui::UiSystem ui{};
    render::Graphics2D uiScratch{};
    ui::UiContextHandle ctx{};
    ui::UiDocumentHandle doc{};
    uint64_t tickCounter = 1u;

    Result<void> Initialize(AllocatorContext uiAlloc, rhi::IDevice& device, render::Graphics2D& g2d) noexcept {
        Result<void> scratchInit = uiScratch.Initialize(uiAlloc, 64u, 2048u, 4096u);
        if (scratchInit.IsErr()) {
            return scratchInit;
        }
        ui::UiSystemConfig cfg{};
        cfg.allocator = uiAlloc;
        cfg.device = &device;
        cfg.graphics2D = &g2d;
        cfg.atlasConfig.pageWidth = 512u;
        cfg.atlasConfig.pageHeight = 512u;
        cfg.uiCanvasId = 2u;
        cfg.uiCanvasOrder = 100;
        cfg.uiViewportId = 1u;
        Result<void> step = ui.Initialize(cfg);
        if (step.IsErr()) {
            return step;
        }
        step = ui.SetMemoryFile(StringView("hud.rcss"), StringView(kHudRcss));
        if (step.IsErr()) {
            return step;
        }
        Result<ui::UiContextHandle> ctxRes =
            ui.CreateContext(StringView("bud02_hud_ctx"), static_cast<int32_t>(kTargetWidth),
                             static_cast<int32_t>(kTargetHeight), 1.0f);
        if (ctxRes.IsErr()) {
            return ctxRes.GetError();
        }
        ctx = ctxRes.Value();
        step = ui.CreateDataModel(ctx, StringView("bud02_hud"));
        if (step.IsOk()) {
            step = ui.RegisterFieldText(ctx, StringView("bud02_hud"), StringView("bundle_name"),
                                        StringView("EMPTY"));
        }
        if (step.IsOk()) {
            step = ui.RegisterFieldInt32(ctx, StringView("bud02_hud"), StringView("score"), 0);
        }
        if (step.IsOk()) {
            step = ui.BindActionCallback(ctx, StringView("bud02_hud"), StringView("step_action"), kHudStepActionId);
        }
        if (step.IsErr()) {
            return step;
        }
        Result<ui::UiDocumentHandle> docRes =
            ui.LoadDocumentFromMemory(ctx, StringView(kHudRml), StringView("bud02_hud.rml"));
        if (docRes.IsErr()) {
            return docRes.GetError();
        }
        doc = docRes.Value();
        step = ui.SetDispatchContext(ctx, 1u, tickCounter, 1u);
        if (step.IsOk()) {
            step = ui.UpdateContext(ctx, 0.016);
        }
        return step;
    }

    Result<void> UpdateHud(StringView bundleName, int32_t score) noexcept {
        Result<void> step = ui.SetFieldText(ctx, StringView("bud02_hud"), StringView("bundle_name"), bundleName);
        if (step.IsOk()) {
            step = ui.SetFieldInt32(ctx, StringView("bud02_hud"), StringView("score"), score);
        }
        if (step.IsOk()) {
            step = ui.UpdateContext(ctx, 0.016);
        }
        return step;
    }

    Result<bool> ClickStepButton() noexcept {
        ++tickCounter;
        Result<void> step = ui.BeginStep(ctx, tickCounter);
        if (step.IsErr()) {
            return step.GetError();
        }
        // Button is at left=16..112, top=200..236 -> center (64, 218)
        Result<bool> clicked = ui.ProcessPointerClick(ctx, 64, 218, tickCounter);
        if (clicked.IsErr()) {
            return clicked.GetError();
        }
        ui::UiActionEvent evs[4]{};
        const size_t n = ui.DrainActionEvents(ctx, Span<ui::UiActionEvent>(evs, 4u));
        return Result<bool>::Success(clicked.Value() && n == 1u && evs[0].actionId == kHudStepActionId);
    }

    Result<void> RenderToGraphics(Bud02GpuRenderer& renderer) noexcept {
        render::Graphics2D& g2d = renderer.Graphics();
        uiScratch.BeginFrame();
        uiScratch.SetActiveCanvas(2u, 100, 0u, 1u);
        uiScratch.SetDefaultPipelines(renderer.QuadPipeline(), renderer.MeshPipeline());
        uiScratch.SetDefaultSampler(renderer.Sampler());
        uiScratch.SetWhiteTexture(renderer.WhiteTexture());

        ui.BeginFrame();
        Result<void> step = ui.UpdateContext(ctx, 0.016);
        if (step.IsOk()) {
            step = ui.RenderContext(ctx, &uiScratch);
        }
        if (step.IsOk()) {
            Result<uint32_t> flushed = ui.FlushAtlasUploads();
            if (flushed.IsErr()) {
                step = flushed.GetError();
            }
        }
        if (step.IsOk()) {
            g2d.SetActiveCanvas(2u, 100, 0u, 1u);
            const Span<const render::DrawItem2D> items = uiScratch.Items();
            const Span<const render::RecordedMeshPayload> meshes = uiScratch.MeshPayloads();
            const Span<const render::Vertex2D> verts = uiScratch.MeshVertices();
            const Span<const uint16_t> idx16 = uiScratch.MeshIndices16();
            const Span<const uint32_t> idx32 = uiScratch.MeshIndices32();
            for (size_t i = 0; i < items.Size() && step.IsOk(); ++i) {
                const render::DrawItem2D& item = items[i];
                if (item.batchKey.vertexLayout != render::Draw2DKind::IndexedMesh20B) {
                    continue;
                }
                const render::RecordedMeshPayload& mp = meshes[item.payloadIndex];
                if (mp.usesExternalGpuBuffers || mp.vertexCount == 0u || mp.indexCount == 0u) {
                    continue;
                }
                render::Mesh2DData m{};
                m.vertices = verts.Subspan(mp.firstVertex, mp.vertexCount);
                m.indexFormat = mp.indexFormat;
                if (mp.indexFormat == rhi::IndexFormat::Uint16) {
                    m.indices16 = idx16.Subspan(mp.firstIndex, mp.indexCount);
                } else {
                    m.indices32 = idx32.Subspan(mp.firstIndex, mp.indexCount);
                }
                m.texture = item.sourceTexture.IsValid() ? item.sourceTexture : renderer.WhiteTexture();
                m.sampler = renderer.Sampler();
                m.pipeline = renderer.MeshPipeline();
                m.materialBindingId = item.batchKey.materialBindingId;
                m.blendMode = item.batchKey.blendMode;
                m.zDepth = item.zDepth;
                m.isOpaque = item.isOpaque;
                step = g2d.DrawMesh(m, item.sortingLayer, item.zIndex, item.groupOrder, item.groupMode, 0u,
                                    item.entityStableId);
            }
        }
        return step;
    }

    void Shutdown() noexcept {
        ui.Shutdown();
        uiScratch = render::Graphics2D{};
        ctx = {};
        doc = {};
    }
};

inline Result<void> RenderBundleFrame(Bud02GpuRenderer& renderer, HudRuntime& hud, rhi::TextureHandle bundleTex,
                                      bool drawSprite, const BackendHostHooks& hooks, uint32_t captureIndex,
                                      bool doReadback) noexcept {
    render::Graphics2D& g2d = renderer.Graphics();
    g2d.BeginFrame();
    if (drawSprite && bundleTex.IsValid()) {
        g2d.SetActiveCanvas(0u, 0, 0u, 1u);
        render::DrawSubmitOptions opts{};
        opts.pipeline = renderer.QuadPipeline();
        const Rect2 uv{Vec2{0.0f, 0.0f}, Vec2{1.0f, 1.0f}};
        const Rect2 dst{Vec2{64.0f, 64.0f}, Vec2{128.0f, 112.0f}};
        Result<void> ds = g2d.DrawImage(bundleTex, uv, dst, 0.0f, 0.0f, 0xFFFFFFFFu, opts);
        if (ds.IsErr()) {
            return ds;
        }
    }
    Result<void> uiStep = hud.RenderToGraphics(renderer);
    if (uiStep.IsErr()) {
        return uiStep;
    }
    const rhi::ColorF bg{16.0f / 255.0f, 24.0f / 255.0f, 36.0f / 255.0f, 1.0f};
    Result<void> sub = renderer.RenderAndSubmit(bg);
    if (sub.IsErr()) {
        printf("RENDER_ERR step=RenderAndSubmit code=%u msg=%.*s\n", static_cast<unsigned>(sub.Code()),
               static_cast<int>(sub.GetError().message.Size()), sub.GetError().message.Data());
        return sub;
    }
    if (doReadback && captureIndex < kCaptureCount) {
        Result<void> rb = hooks.readback(hooks.user, renderer.ColorTarget(), Span<uint8_t>(gImages[captureIndex], kImageBytes));
        if (rb.IsErr()) {
            printf("RENDER_ERR step=Readback code=%u msg=%.*s\n", static_cast<unsigned>(rb.Code()),
                   static_cast<int>(rb.GetError().message.Size()), rb.GetError().message.Data());
        }
        return rb;
    }
    return Result<void>::Success();
}

inline bool CheckPixelAt(uint32_t captureIndex, uint32_t x, uint32_t y, uint8_t er, uint8_t eg, uint8_t eb,
                         uint8_t ea) noexcept {
    if (captureIndex >= kCaptureCount || x >= kTargetWidth || y >= kTargetHeight) {
        return false;
    }
    const size_t idx = (static_cast<size_t>(y) * kTargetWidth + x) * 4u;
    const uint8_t* p = gImages[captureIndex] + idx;
    return p[0] == er && p[1] == eg && p[2] == eb && p[3] == ea;
}

// Reclaim callback wired into engine/diagnostics MemoryPressureController for negative test.
struct OptionalCacheReclaimCtx {
    BundleMount* mountA = nullptr;
    asset::AssetHandle<asset::Blob> optionalHandle{};
    uint64_t expectedReclaimBytes = 0;
    bool evicted = false;
};

inline diag::ReclaimCallbackResult ReclaimOptionalCacheCallback(void* userData, const diag::ReclaimRequest& req,
                                                                diag::MemoryTagRegistry&) noexcept {
    auto* ctx = static_cast<OptionalCacheReclaimCtx*>(userData);
    diag::ReclaimCallbackResult res{};
    res.tag = diag::MemoryTag::Asset;
    res.priority = 10;
    snprintf(res.name, sizeof(res.name), "BundleA.OptionalCache");
    res.requestedReleaseBytes = req.targetReleaseBytes;
    if (ctx == nullptr || ctx->mountA == nullptr || ctx->evicted) {
        res.status = ErrorCode::Ok;
        return res;
    }
    const uint64_t freed = ctx->mountA->Assets().Reclaim(ctx->expectedReclaimBytes);
    ctx->evicted = (freed > 0u);
    res.reclaimedNowBytes = freed;
    res.status = ErrorCode::Ok;
    return res;
}

inline void SerializeDomainJson(JsonBuffer& jb, const MemoryDomainStats& s) noexcept {
    (void)jb.Append("{\"active_bytes\":");
    (void)jb.AppendU64(s.activeBytes);
    (void)jb.Append(",\"peak_active_bytes\":");
    (void)jb.AppendU64(s.peakActiveBytes);
    (void)jb.Append(",\"reserved_bytes\":");
    (void)jb.AppendU64(s.reservedBytes);
    (void)jb.Append(",\"alloc_count\":");
    (void)jb.AppendU64(s.allocationCount);
    (void)jb.Append(",\"release_count\":");
    (void)jb.AppendU64(s.releaseCount);
    (void)jb.Append("}");
}

inline void SerializeReportToJson(const SuiteReport& r, JsonBuffer& jb) noexcept {
    jb.Reset();
    (void)jb.Append("{");
    (void)jb.Append("\"ok\":");
    (void)jb.AppendBool(r.ok);
    (void)jb.Append(",\"backend\":");
    (void)jb.AppendEscapedString(r.backend);
    (void)jb.Append(",\"platform\":");
    (void)jb.AppendEscapedString(r.platform);
    (void)jb.Append(",\"checks\":");
    (void)jb.AppendU64(r.checks);
    (void)jb.Append(",\"failures\":");
    (void)jb.AppendU64(r.failures);
    (void)jb.Append(",\"timeline\":[");
    for (uint32_t i = 0; i < r.timelineCount; ++i) {
        if (i > 0u) {
            (void)jb.Append(",");
        }
        const TimelineSample& s = r.timeline[i];
        (void)jb.Append("{\"sample_seq\":");
        (void)jb.AppendU64(s.sampleSeq);
        (void)jb.Append(",\"phase\":");
        (void)jb.AppendEscapedString(s.phase);
        (void)jb.Append(",\"timestamp_us\":");
        (void)jb.AppendDouble(s.timestampUs);
        (void)jb.Append(",\"hierarchy_valid\":");
        (void)jb.AppendBool(s.hierarchyValid);
        (void)jb.Append(",\"managed_cpu\":{");
        (void)jb.Append("\"total_active_bytes\":");
        (void)jb.AppendU64(s.globalCpu.activeBytes);
        (void)jb.Append(",\"total_reserved_bytes\":");
        (void)jb.AppendU64(s.globalCpu.reservedBytes);
        (void)jb.Append(",\"total_peak_active_bytes\":");
        (void)jb.AppendU64(s.globalCpu.peakActiveBytes);
        (void)jb.Append(",\"total_pending_free_bytes\":");
        (void)jb.AppendU64(s.globalCpu.pendingFreeBytes);
        (void)jb.Append(",\"total_failure_count\":");
        (void)jb.AppendU64(s.globalCpu.failureCount);
        (void)jb.Append(",\"domains\":{");
        (void)jb.Append("\"Core\":");
        SerializeDomainJson(jb, s.domCore);
        (void)jb.Append(",\"Scene\":");
        SerializeDomainJson(jb, s.domScene);
        (void)jb.Append(",\"Render\":");
        SerializeDomainJson(jb, s.domRender);
        (void)jb.Append(",\"UI\":");
        SerializeDomainJson(jb, s.domUi);
        (void)jb.Append(",\"Asset\":");
        SerializeDomainJson(jb, s.domAsset);
        (void)jb.Append(",\"BundleA\":");
        SerializeDomainJson(jb, s.domBundleA);
        (void)jb.Append(",\"BundleB\":");
        SerializeDomainJson(jb, s.domBundleB);
        (void)jb.Append(",\"Staging\":");
        SerializeDomainJson(jb, s.domStaging);
        (void)jb.Append("},\"asset_simultaneous_oracle\":{");
        (void)jb.Append("\"live_a_bytes\":");
        (void)jb.AppendU64(s.oracleLiveA);
        (void)jb.Append(",\"live_b_bytes\":");
        (void)jb.AppendU64(s.oracleLiveB);
        (void)jb.Append(",\"live_staging_bytes\":");
        (void)jb.AppendU64(s.oracleLiveStaging);
        (void)jb.Append(",\"peak_simultaneous_bytes\":");
        (void)jb.AppendU64(s.oraclePeakSimultaneous);
        (void)jb.Append(",\"independent_peak_sum_bytes\":");
        (void)jb.AppendU64(s.oracleIndepPeakSum);
        (void)jb.Append(",\"a_at_peak_bytes\":");
        (void)jb.AppendU64(s.oracleAAtPeak);
        (void)jb.Append(",\"b_at_peak_bytes\":");
        (void)jb.AppendU64(s.oracleBAtPeak);
        (void)jb.Append(",\"staging_at_peak_bytes\":");
        (void)jb.AppendU64(s.oracleStagingAtPeak);
        (void)jb.Append("},\"diagnostics_tag_registry\":{");
        (void)jb.Append("\"cpu_live_bytes\":");
        (void)jb.AppendU64(s.tagSummary.cpuLiveBytes);
        (void)jb.Append(",\"cpu_high_water_bytes\":");
        (void)jb.AppendU64(s.tagSummary.cpuHighWaterBytes);
        (void)jb.Append(",\"gpu_est_live_bytes\":");
        (void)jb.AppendU64(s.tagSummary.gpuEstLiveBytes);
        (void)jb.Append(",\"gpu_est_pending_fence_bytes\":");
        (void)jb.AppendU64(s.tagSummary.gpuEstPendingFenceBytes);
        (void)jb.Append(",\"gpu_est_high_water_bytes\":");
        (void)jb.AppendU64(s.tagSummary.gpuEstHighWaterBytes);
        (void)jb.Append(",\"all_balanced\":");
        (void)jb.AppendBool(s.tagsBalanced);
        (void)jb.Append("}},\"gpu\":{");
        (void)jb.Append("\"rhi_tracked_total_bytes\":");
        (void)jb.AppendU64(s.gpu.totalLiveBytes);
        (void)jb.Append(",\"rhi_tracked_peak_bytes\":");
        (void)jb.AppendU64(s.gpu.peakLiveBytes);
        (void)jb.Append(",\"rhi_tracked_buffer_bytes\":");
        (void)jb.AppendU64(s.gpu.bufferBytes);
        (void)jb.Append(",\"rhi_tracked_texture_bytes\":");
        (void)jb.AppendU64(s.gpu.textureBytes);
        (void)jb.Append(",\"rhi_pending_fence_bytes\":");
        (void)jb.AppendU64(s.gpu.pendingFenceBytes);
        (void)jb.Append(",\"rhi_live_buffers\":");
        (void)jb.AppendU64(s.gpu.liveBuffers);
        (void)jb.Append(",\"rhi_live_textures\":");
        (void)jb.AppendU64(s.gpu.liveTextures);
        (void)jb.Append(",\"rhi_live_total_resources\":");
        (void)jb.AppendU64(s.gpu.liveTotalResources);
        (void)jb.Append(",\"rhi_pending_deferred\":");
        (void)jb.AppendU64(s.gpu.pendingDeferred);
        (void)jb.Append(",\"upload_ring_capacity_bytes\":");
        (void)jb.AppendU64(s.gpu.uploadRingCapacityBytes);
        (void)jb.Append(",\"upload_ring_used_bytes\":");
        (void)jb.AppendU64(s.gpu.uploadRingUsedBytes);
        (void)jb.Append(",");
        (void)jb.AppendOptU64Field("vma_allocation_count", s.platform.vmaAllocationCount, true);
        (void)jb.AppendOptU64Field("vma_memory_block_count", s.platform.vmaMemoryBlockCount, true);
        (void)jb.AppendOptU64Field("vma_internal_aligned_bytes", s.platform.vmaInternalAlignedBytes, true);
        (void)jb.AppendOptU64Field("device_local_vram_usage_bytes", s.platform.deviceLocalVramUsageBytes, true);
        (void)jb.AppendOptU64Field("device_local_vram_budget_bytes", s.platform.deviceLocalVramBudgetBytes, true);
        (void)jb.AppendOptU64Field("device_local_vram_capacity_bytes", s.platform.deviceLocalVramCapacityBytes, true);
        (void)jb.AppendOptU64Field("host_visible_heap_usage_bytes", s.platform.hostVisibleHeapUsageBytes, false);
        (void)jb.Append("},\"process\":{");
        (void)jb.AppendOptU64Field("working_set_bytes", s.platform.workingSetBytes, true);
        (void)jb.AppendOptU64Field("private_usage_bytes", s.platform.privateUsageBytes, true);
        (void)jb.AppendOptU64Field("peak_working_set_bytes", s.platform.peakWorkingSetBytes, true);
        (void)jb.AppendOptU64Field("wasm_linear_memory_bytes", s.platform.wasmLinearMemoryBytes, true);
        (void)jb.AppendOptU64Field("js_heap_used_bytes", s.platform.jsHeapUsedBytes, true);
        (void)jb.AppendOptU64Field("js_heap_total_bytes", s.platform.jsHeapTotalBytes, true);
        (void)jb.AppendOptU64Field("js_heap_limit_bytes", s.platform.jsHeapLimitBytes, false);
        (void)jb.Append("},\"attribution\":{");
        (void)jb.AppendOptI64Field("third_party_unmanaged_os_private_bytes", s.thirdPartyUnmanagedOsPrivateBytes,
                                   true);
        (void)jb.AppendOptI64Field("third_party_unmanaged_os_private_delta_from_t0_bytes",
                                   s.thirdPartyUnmanagedOsPrivateDeltaFromT0Bytes, true);
        (void)jb.AppendOptI64Field("wasm_linear_memory_unmanaged_bytes", s.wasmLinearMemoryUnmanagedBytes, true);
        (void)jb.AppendOptU64Field(
            "third_party_live_bytes",
            OptionalU64::Unavailable("No third-party allocator counters. Unmanaged residuals include runtime overhead "
                                     "and unused WASM capacity where applicable."),
            false);
        (void)jb.Append("}}");
    }
    (void)jb.Append("],\"negative_budget_exhaustion\":{");
    const NegativeTestReport& n = r.negative;
    (void)jb.Append("\"executed\":");
    (void)jb.AppendBool(n.executed);
    (void)jb.Append(",\"fixed_budget_cap_bytes\":");
    (void)jb.AppendU64(n.fixedBudgetCapBytes);
    (void)jb.Append(",\"bundle_a_before_oom_bytes\":");
    (void)jb.AppendU64(n.bundleABeforeOomBytes);
    (void)jb.Append(",\"bundle_a_gpu_before_oom_bytes\":");
    (void)jb.AppendU64(n.bundleAGpuBeforeOomBytes);
    (void)jb.Append(",\"oom_error_code\":");
    (void)jb.AppendU64(n.oomErrorCode);
    (void)jb.Append(",\"budget_failures_after_oom\":");
    (void)jb.AppendU64(n.budgetFailuresAfterOom);
    (void)jb.Append(",\"accounting_failure_records\":");
    (void)jb.AppendU64(n.accountingFailureRecords);
    (void)jb.Append(",\"bundle_b_after_oom_rollback_bytes\":");
    (void)jb.AppendU64(n.bundleBAfterOomRollbackBytes);
    (void)jb.Append(",\"staging_after_oom_rollback_bytes\":");
    (void)jb.AppendU64(n.stagingAfterOomRollbackBytes);
    (void)jb.Append(",\"gpu_live_after_oom_rollback_bytes\":");
    (void)jb.AppendU64(n.gpuLiveAfterOomRollbackBytes);
    (void)jb.Append(",\"old_bundle_a_still_active\":");
    (void)jb.AppendBool(n.oldBundleAStillActive);
    (void)jb.Append(",\"old_bundle_a_playable_step_ok\":");
    (void)jb.AppendBool(n.oldBundleAPlayableStepOk);
    (void)jb.Append(",\"old_bundle_a_ui_click_ok\":");
    (void)jb.AppendBool(n.oldBundleAUiClickOk);
    (void)jb.Append(",\"old_bundle_a_render_parity_ok\":");
    (void)jb.AppendBool(n.oldBundleARenderParityOk);
    (void)jb.Append(",\"pressure_level_before_reclaim\":");
    (void)jb.AppendU64(n.pressureLevelBeforeReclaim);
    (void)jb.Append(",\"pressure_level_after_reclaim\":");
    (void)jb.AppendU64(n.pressureLevelAfterReclaim);
    (void)jb.Append(",\"reclaimed_now_bytes\":");
    (void)jb.AppendU64(n.reclaimedNowBytes);
    (void)jb.Append(",\"bundle_a_after_reclaim_bytes\":");
    (void)jb.AppendU64(n.bundleAAfterReclaimBytes);
    (void)jb.Append(",\"retry_bundle_b_succeeded\":");
    (void)jb.AppendBool(n.retryBundleBSucceeded);
    (void)jb.Append(",\"retry_bundle_b_render_ok\":");
    (void)jb.AppendBool(n.retryBundleBRenderOk);
    (void)jb.Append(",\"retry_peak_asset_bytes\":");
    (void)jb.AppendU64(n.retryPeakAssetBytes);
    (void)jb.Append(",\"exit_managed_live_bytes\":");
    (void)jb.AppendU64(n.exitManagedLiveBytes);
    (void)jb.Append(",\"exit_gpu_live_bytes\":");
    (void)jb.AppendU64(n.exitGpuLiveBytes);
    (void)jb.Append(",\"exit_leaks\":");
    (void)jb.AppendU64(n.exitLeaks);
    (void)jb.Append(",\"exit_tags_balanced\":");
    (void)jb.AppendBool(n.exitTagsBalanced);
    (void)jb.Append(",\"exit_device_clean\":");
    (void)jb.AppendBool(n.exitDeviceClean);
    (void)jb.Append("}}");
}

// ============================================================================
// Main dual-backend BUD-02 execution:
//   Phase A: 6-point unified timeline (T0_Boot .. T5_Shutdown)
//   Phase B: Low-budget exhaustion negative test (old Bundle A stays renderable
//            and interactive, Staging == 0, reclaim + retry succeeds, zero leaks)
// ============================================================================
inline bool RunBud02Suite(const BackendHostHooks& hooks) noexcept {
    SuiteState st{};
    SuiteReport report{};
    snprintf(report.backend, sizeof(report.backend), "%s", hooks.backendName != nullptr ? hooks.backendName : "");
    snprintf(report.platform, sizeof(report.platform), "%s", hooks.platformName != nullptr ? hooks.platformName : "");

    if (!BUD02_CHECK(st, hooks.nowUs != nullptr && hooks.openDevice != nullptr && hooks.closeDevice != nullptr &&
                             hooks.samplePlatform != nullptr && hooks.readback != nullptr)) {
        report.checks = st.checks;
        report.failures = st.failures;
        report.ok = false;
        SerializeReportToJson(report, gReportJson);
        return false;
    }

    uint64_t measuredBPlusSwitchStagingPeak = 0u;

    // ------------------------------------------------------------------------
    // Phase A: 6-point same-timeline attribution (T0_Boot .. T5_Shutdown)
    // ------------------------------------------------------------------------
    {
        MemoryAttributionRig rig{};
        bool hasT0 = false;
        uint64_t t0Priv = 0u;
        uint64_t t0Managed = 0u;

        // T0_Boot: before GPU device / scene / UI / bundles
        CaptureTimelineSample(st, report, hooks, rig, nullptr, 0u, "T0_Boot", false, hasT0, t0Priv, t0Managed);
        BUD02_CHECK(st, rig.accounting.Global().activeBytes == 0u);

        {
            // Keep source payloads in Core domain (representing host/disk package stream)
            Array<uint8_t> coreMeta(rig.coreAlloc.Context());
            BUD02_CHECK(st, coreMeta.Reserve(4096u));
            for (size_t i = 0; i < 4096u; ++i) {
                (void)coreMeta.TryPushBack(static_cast<uint8_t>(i & 0xffu));
            }
            BundlePayloads payloadsA(rig.coreAlloc.Context());
            BundlePayloads payloadsB(rig.coreAlloc.Context());
            BUD02_CHECK(st, payloadsA.PopulateA());
            BUD02_CHECK(st, payloadsB.PopulateB());

            // Open real GPU device (Chrome 158 WebGL2)
            Result<rhi::DeviceBase*> devRes = hooks.openDevice(hooks.user, rig.renderAlloc.Context(), 0u);
            BUD02_CHECK(st, devRes.IsOk());
            if (devRes.IsOk()) {
                TrackingDeviceProxy proxy(*devRes.Value(), rig.tagRegistry);
                Bud02GpuRenderer renderer;
                HudRuntime hud;
                SceneWorld emptyScene(0xB0200001ull, rig.sceneAlloc.Context());

                BUD02_CHECK(st, renderer.Initialize(rig.renderAlloc.Context(), proxy, hooks.shaders).IsOk());
                BUD02_CHECK(st, hud.Initialize(rig.uiAlloc.Context(), proxy, renderer.Graphics()).IsOk());
                BUD02_CHECK(st, emptyScene.Initialize().IsOk());
                BUD02_CHECK(st, emptyScene.Spawn(EntityUUID{9u, 1u}, Attributes{1, {}},
                                                 Transform2D::Translation({10.0f, 10.0f}))
                                    .IsOk());
                BUD02_CHECK(st, emptyScene.Refresh().IsOk());
                BUD02_CHECK(st, RenderBundleFrame(renderer, hud, rhi::TextureHandle{}, false, hooks, 0u, false).IsOk());

                // T1_EmptyScene
                CaptureTimelineSample(st, report, hooks, rig, &proxy, 1u, "T1_EmptyScene", true, hasT0, t0Priv,
                                      t0Managed);
                BUD02_CHECK(st, rig.accounting.Stats(rig.core).activeBytes > 0u);
                BUD02_CHECK(st, rig.accounting.Stats(rig.scene).activeBytes > 0u);
                BUD02_CHECK(st, rig.accounting.Stats(rig.render).activeBytes > 0u);
                BUD02_CHECK(st, rig.accounting.Stats(rig.ui).activeBytes > 0u);
                BUD02_CHECK(st, rig.accounting.Stats(rig.asset).activeBytes == 0u);
                BUD02_CHECK(st, proxy.Snapshot().totalLiveBytes > 0u);

                {
                    BundleSwitch runtime(rig.bundleAlloc.Context(), 0xB02A0001ull);
                    BundleGpuExtra extraA{};
                    BundleGpuExtra extraB{};

                    // Load Bundle A with early 256 KiB transient staging burst (while BundleB == 0)
                    {
                        DomainScope scopeA(rig.bundleAlloc, rig.bundleA);
                        Array<uint8_t> earlyStaging(rig.stagingAlloc.Context());
                        Bud02BinderContext ctxA{};
                        ctxA.device = &proxy;
                        ctxA.payloads = &payloadsA;
                        ctxA.stagingScratchBytes = kEarlyStagingBurstBytes;
                        ctxA.holdScratchThroughFinalize = false;
                        ctxA.activeStaging = &earlyStaging;

                        BUD02_CHECK(st, runtime.Prepare(kManifestA).IsOk());
                        BUD02_CHECK(st, runtime.Bind(ctxA).IsOk());
                        BUD02_CHECK(st, earlyStaging.IsEmpty());
                        BUD02_CHECK(st, rig.accounting.Stats(rig.staging).activeBytes == 0u);
                        BUD02_CHECK(st, rig.accounting.Stats(rig.staging).peakActiveBytes >= kEarlyStagingBurstBytes);
                        BUD02_CHECK(st, runtime.AtomicCommit().IsOk());
                        BUD02_CHECK(st, extraA.Allocate(proxy, renderer, kExtraTexCountA, 40u, 210u, 120u,
                                                        rig.stagingAlloc.Context())
                                            .IsOk());
                    }

                    BundleMount* mountA = runtime.Active();
                    BUD02_CHECK(st, mountA != nullptr && mountA->Registry().GameId() == StringView("game.alpha"));
                    BUD02_CHECK(st, hud.UpdateHud(StringView("game.alpha"), 42).IsOk());
                    Result<bool> clickA = hud.ClickStepButton();
                    BUD02_CHECK(st, clickA.IsOk() && clickA.Value());
                    BUD02_CHECK(st, RenderBundleFrame(renderer, hud, mountA->Visual().Visual(), true, hooks, 0u, true)
                                        .IsOk());
                    // Verify Bundle A rendered emerald-green sprite at center (128,120), bg at (240,120),
                    // HUD bar at (240,12), and RmlUi button corner at (104,228)
                    BUD02_CHECK(st, CheckPixelAt(0u, 128u, 120u, 40u, 210u, 120u, 255u));
                    BUD02_CHECK(st, CheckPixelAt(0u, 240u, 120u, 16u, 24u, 36u, 255u));
                    BUD02_CHECK(st, CheckPixelAt(0u, 240u, 12u, 24u, 34u, 48u, 255u));
                    BUD02_CHECK(st, CheckPixelAt(0u, 104u, 228u, 200u, 60u, 20u, 255u));

                    // T2_BundleALoaded
                    CaptureTimelineSample(st, report, hooks, rig, &proxy, 2u, "T2_BundleALoaded", true, hasT0, t0Priv,
                                          t0Managed);
                    BUD02_CHECK(st, rig.accounting.Stats(rig.bundleA).activeBytes > 0u);
                    BUD02_CHECK(st, rig.accounting.Stats(rig.bundleB).activeBytes == 0u);
                    BUD02_CHECK(st, rig.accounting.Stats(rig.staging).activeBytes == 0u);

                    // Hold cross-commit ReadLease + SnapshotReader on A while preparing & binding Bundle B + Staging
                    const asset::ReadLease* leaseALargePtr = mountA != nullptr ? mountA->Binding(kGuidLargeBlob) : nullptr;
                    const asset::ReadLease* leaseATexPtr = mountA != nullptr ? mountA->Binding(kGuidTexture) : nullptr;
                    BUD02_CHECK(st, leaseALargePtr != nullptr && leaseATexPtr != nullptr);
                    asset::ReadLease leaseALarge = leaseALargePtr != nullptr ? *leaseALargePtr : asset::ReadLease{};
                    asset::ReadLease leaseATex = leaseATexPtr != nullptr ? *leaseATexPtr : asset::ReadLease{};
                    SnapshotReader snapA;
                    if (mountA != nullptr) {
                        DomainScope scopeA(rig.bundleAlloc, rig.bundleA);
                        auto sr = mountA->World().ReadSnapshot();
                        BUD02_CHECK(st, sr.IsOk());
                        if (sr.IsOk()) {
                            snapA = static_cast<SnapshotReader&&>(sr.Value());
                        }
                    }

                    {
                        DomainScope scopeB(rig.bundleAlloc, rig.bundleB);
                        Array<uint8_t> switchStaging(rig.stagingAlloc.Context());
                        Bud02BinderContext ctxB{};
                        ctxB.device = &proxy;
                        ctxB.payloads = &payloadsB;
                        ctxB.stagingScratchBytes = kSwitchStagingBytes;
                        ctxB.holdScratchThroughFinalize = true;
                        ctxB.activeStaging = &switchStaging;

                        BUD02_CHECK(st, runtime.Prepare(kManifestB).IsOk());
                        BUD02_CHECK(st, runtime.Bind(ctxB).IsOk());
                        BUD02_CHECK(st, extraB.Allocate(proxy, renderer, kExtraTexCountB, 60u, 130u, 240u,
                                                        rig.stagingAlloc.Context())
                                            .IsOk());

                        // T3_DualBundlePeak_AplusB: exact same-instant peak with A + B + Staging CPU & A + B GPU live!
                        CaptureTimelineSample(st, report, hooks, rig, &proxy, 3u, "T3_DualBundlePeak_AplusB", true,
                                              hasT0, t0Priv, t0Managed);

                        const uint64_t liveA = rig.accounting.Stats(rig.bundleA).activeBytes;
                        const uint64_t liveB = rig.accounting.Stats(rig.bundleB).activeBytes;
                        const uint64_t liveSt = rig.accounting.Stats(rig.staging).activeBytes;
                        const uint64_t peakAsset = rig.accounting.Stats(rig.asset).peakActiveBytes;
                        uint64_t indepSum = 0u;
                        const bool indepSumOk =
                            CheckedAddU64(rig.accounting.Stats(rig.bundleA).peakActiveBytes,
                                          rig.accounting.Stats(rig.bundleB).peakActiveBytes, indepSum) &&
                            CheckedAddU64(indepSum, rig.accounting.Stats(rig.staging).peakActiveBytes, indepSum);

                        BUD02_CHECK(st, liveA > 0u && liveB > 0u && liveSt >= kSwitchStagingBytes);
                        BUD02_CHECK(st, peakAsset == rig.oracle.peakAssetSimultaneous);
                        BUD02_CHECK(st, indepSumOk && peakAsset < indepSum);
                        uint64_t bPlusStaging = 0u;
                        BUD02_CHECK(st, CheckedAddU64(liveB, liveSt, bPlusStaging));
                        measuredBPlusSwitchStagingPeak = bPlusStaging;

                        switchStaging.Reset();
                        BUD02_CHECK(st, rig.accounting.Stats(rig.staging).activeBytes == 0u);
                        BUD02_CHECK(st, runtime.AtomicCommit().IsOk());
                    }

                    // Release cross-commit leases + snapshot + Bundle A extra GPU textures
                    BUD02_CHECK(st, rig.accounting.Stats(rig.bundleA).activeBytes > 0u);
                    leaseALarge = {};
                    leaseATex = {};
                    snapA = {};
                    extraA.Release(proxy);
                    BUD02_CHECK(st, rig.accounting.Stats(rig.bundleA).activeBytes == 0u);

                    BundleMount* mountB = runtime.Active();
                    BUD02_CHECK(st, mountB != nullptr && mountB->Registry().GameId() == StringView("game.beta"));
                    BUD02_CHECK(st, hud.UpdateHud(StringView("game.beta"), 77).IsOk());
                    BUD02_CHECK(st, RenderBundleFrame(renderer, hud, mountB->Visual().Visual(), true, hooks, 1u, true)
                                        .IsOk());
                    // Verify Bundle B rendered royal-blue sprite at center (128,120) — distinct from Bundle A!
                    BUD02_CHECK(st, CheckPixelAt(1u, 128u, 120u, 60u, 130u, 240u, 255u));
                    BUD02_CHECK(st, CheckPixelAt(1u, 240u, 120u, 16u, 24u, 36u, 255u));

                    // T4_BundleARetired
                    CaptureTimelineSample(st, report, hooks, rig, &proxy, 4u, "T4_BundleARetired", true, hasT0, t0Priv,
                                          t0Managed);
                    BUD02_CHECK(st, rig.accounting.Stats(rig.bundleA).activeBytes == 0u);
                    BUD02_CHECK(st, rig.accounting.Stats(rig.staging).activeBytes == 0u);
                    BUD02_CHECK(st, rig.accounting.Stats(rig.bundleB).activeBytes > 0u);

                    extraB.Release(proxy);
                }

                // Destroy runtime, HUD, renderer, empty scene, close device cleanly
                BUD02_CHECK(st, proxy.WaitIdle().IsOk());
                proxy.Poll();
                proxy.CollectGarbage();
                hud.Shutdown();
                renderer.Shutdown();

                BUD02_CHECK(st, proxy.WaitIdle().IsOk());
                proxy.Poll();
                proxy.CollectGarbage();
                const GpuTrackedSnapshot preCloseGpu = proxy.Snapshot();
                BUD02_CHECK(st, preCloseGpu.totalLiveBytes == 0u && preCloseGpu.liveTotalResources == 0u &&
                                    preCloseGpu.pendingDeferred == 0u);
            }
            bool devClean = false;
            BUD02_CHECK(st, hooks.closeDevice(hooks.user, 0u, &devClean).IsOk() && devClean);
        }

        // T5_Shutdown: all managed CPU, GPU resources, and VMA blocks must be 0
        CaptureTimelineSample(st, report, hooks, rig, nullptr, 5u, "T5_Shutdown", false, hasT0, t0Priv, t0Managed);
        BUD02_CHECK(st, rig.bundleAlloc.IsZeroLeakClean());
        BUD02_CHECK(st, rig.accounting.Global().activeBytes == 0u);
        BUD02_CHECK(st, rig.tagRegistry.GlobalSummary().gpuEstLiveBytes == 0u);
        BUD02_CHECK(st, rig.tagRegistry.GlobalSummary().gpuEstPendingFenceBytes == 0u);
    }

    // ------------------------------------------------------------------------
    // Phase B: Negative Test — Low-budget exhaustion protects old Bundle A
    //          (renderable + interactive), Staging == 0, reclaim + retry succeeds
    // ------------------------------------------------------------------------
    {
        NegativeTestReport& neg = report.negative;
        neg.executed = true;
        MemoryAttributionRig rig{};
        {
            BundlePayloads payloadsA(rig.coreAlloc.Context());
            BundlePayloads payloadsB(rig.coreAlloc.Context());
            BUD02_CHECK(st, payloadsA.PopulateA());
            BUD02_CHECK(st, payloadsB.PopulateB());

            Result<rhi::DeviceBase*> devRes = hooks.openDevice(hooks.user, rig.renderAlloc.Context(), 1u);
            BUD02_CHECK(st, devRes.IsOk());
            if (devRes.IsOk()) {
                TrackingDeviceProxy proxy(*devRes.Value(), rig.tagRegistry);
                Bud02GpuRenderer renderer;
                HudRuntime hud;
                BUD02_CHECK(st, renderer.Initialize(rig.renderAlloc.Context(), proxy, hooks.shaders).IsOk());
                BUD02_CHECK(st, hud.Initialize(rig.uiAlloc.Context(), proxy, renderer.Graphics()).IsOk());

                {
                    BundleSwitch runtime(rig.bundleAlloc.Context(), 0xB02B0001ull);
                    BundleGpuExtra extraA{};
                    BundleGpuExtra extraB{};

                    // 1) Load Bundle A + 512 KiB unpinned optional cache asset in Bundle A
                    asset::AssetHandle<asset::Blob> optHandle{};
                    {
                        DomainScope scopeA(rig.bundleAlloc, rig.bundleA);
                        Array<uint8_t> initStaging(rig.stagingAlloc.Context());
                        Bud02BinderContext ctxA{};
                        ctxA.device = &proxy;
                        ctxA.payloads = &payloadsA;
                        ctxA.stagingScratchBytes = 32768u;
                        ctxA.holdScratchThroughFinalize = false;
                        ctxA.activeStaging = &initStaging;

                        BUD02_CHECK(st, runtime.Prepare(kManifestA).IsOk());
                        BUD02_CHECK(st, runtime.Bind(ctxA).IsOk());
                        BUD02_CHECK(st, runtime.AtomicCommit().IsOk());
                        BUD02_CHECK(st, extraA.Allocate(proxy, renderer, kExtraTexCountA, 40u, 210u, 120u,
                                                        rig.stagingAlloc.Context())
                                            .IsOk());

                        // Load unpinned 512 KiB optional cache asset into Bundle A
                        BundleMount* mountA = runtime.Active();
                        auto reqOpt = mountA->Assets().Load<asset::Blob>(
                            {kGuidOptionalCache, asset::AssetType::Blob},
                            MakeContent(1u, payloadsA.optionalCache.AsSpan()));
                        BUD02_CHECK(st, reqOpt.IsOk());
                        if (reqOpt.IsOk()) {
                            optHandle = reqOpt.Value().handle;
                            const asset::LoadTicket tk = reqOpt.Value().subscription.ticket;
                            BUD02_CHECK(st, mountA->Assets().Complete(tk, payloadsA.optionalCache.AsSpan()).IsOk());
                            BUD02_CHECK(st, mountA->Assets().Publish(tk).IsOk());
                        }
                    }

                    BundleMount* mountA = runtime.Active();
                    BUD02_CHECK(st, mountA != nullptr);
                    BUD02_CHECK(st, hud.UpdateHud(StringView("game.alpha"), 42).IsOk());

                    const uint64_t aWithCache = rig.accounting.Stats(rig.bundleA).reservedBytes;
                    BUD02_CHECK(st, aWithCache >= kOptionalCacheBytesA);
                    const uint64_t aCoreOnly =
                        (aWithCache >= kOptionalCacheBytesA) ? (aWithCache - kOptionalCacheBytesA) : 0u;
                    // Tight cap: fits (aCoreOnly + B + Staging + 128 KiB headroom), but TOO SMALL for
                    // (aWithCache + B + Staging) since kOptionalCacheBytesA = 512 KiB!
                    const uint64_t bNeed = measuredBPlusSwitchStagingPeak > 0u ? measuredBPlusSwitchStagingPeak
                                                                               : 2500000u;
                    uint64_t fixedCap = 0u;
                    uint64_t aWithCachePlusB = 0u;
                    BUD02_CHECK(st, CheckedAddU64(aCoreOnly, bNeed, fixedCap) &&
                                        CheckedAddU64(fixedCap, 163840u, fixedCap) &&
                                        CheckedAddU64(aWithCache, bNeed, aWithCachePlusB));
                    BUD02_CHECK(st, fixedCap > aWithCache);
                    BUD02_CHECK(st, fixedCap < aWithCachePlusB);

                    neg.fixedBudgetCapBytes = fixedCap;
                    neg.bundleABeforeOomBytes = aWithCache;
                    neg.bundleAGpuBeforeOomBytes = proxy.Snapshot().totalLiveBytes;

                    // Arm strict hard budget cap on Asset domain (covering BundleA + BundleB + Staging)
                    rig.bundleAlloc.SetDomainBudget(rig.asset, fixedCap);

                    // 2) Attempt Bundle B load -> MUST hit budget exhaustion & roll back cleanly!
                    ErrorCode failCode = ErrorCode::Ok;
                    {
                        DomainScope scopeB(rig.bundleAlloc, rig.bundleB);
                        Array<uint8_t> failStaging(rig.stagingAlloc.Context());
                        Bud02BinderContext ctxB{};
                        ctxB.device = &proxy;
                        ctxB.payloads = &payloadsB;
                        ctxB.stagingScratchBytes = kSwitchStagingBytes;
                        ctxB.holdScratchThroughFinalize = true;
                        ctxB.activeStaging = &failStaging;

                        Result<void> prep = runtime.Prepare(kManifestB);
                        Result<void> bindRes = prep.IsOk() ? runtime.Bind(ctxB) : prep;
                        failCode = bindRes.IsErr() ? bindRes.Code() : ErrorCode::Ok;
                        BUD02_CHECK(st, bindRes.IsErr());
                        runtime.Rollback();
                        failStaging.Reset();
                    }
                    BUD02_CHECK(st, proxy.WaitIdle().IsOk());
                    proxy.Poll();
                    proxy.CollectGarbage();

                    neg.oomErrorCode = static_cast<uint32_t>(failCode);
                    neg.budgetFailuresAfterOom = rig.bundleAlloc.BudgetFailures();
                    neg.accountingFailureRecords = rig.accounting.FailureRecordCount();
                    neg.bundleBAfterOomRollbackBytes = rig.accounting.Stats(rig.bundleB).activeBytes;
                    neg.stagingAfterOomRollbackBytes = rig.accounting.Stats(rig.staging).activeBytes;
                    neg.gpuLiveAfterOomRollbackBytes = proxy.Snapshot().totalLiveBytes;
                    neg.oldBundleAStillActive =
                        (runtime.Active() == mountA && mountA->Registry().GameId() == StringView("game.alpha"));

                    BUD02_CHECK(st, neg.budgetFailuresAfterOom >= 1u);
                    BUD02_CHECK(st, neg.accountingFailureRecords >= 1u);
                    BUD02_CHECK(st, neg.bundleBAfterOomRollbackBytes == 0u);
                    BUD02_CHECK(st, neg.stagingAfterOomRollbackBytes == 0u);
                    BUD02_CHECK(st, neg.gpuLiveAfterOomRollbackBytes == neg.bundleAGpuBeforeOomBytes);
                    BUD02_CHECK(st, neg.oldBundleAStillActive);

                    // 3) Prove old Bundle A is STILL playable (gameplay step + UI click + real GPU render parity!)
                    bool stepOk = false;
                    {
                        const EntityHandle player = mountA->World().Resolve(kPlayerUuid);
                        const EntityHandle follower = mountA->World().Resolve(kFollowerUuid);
                        if (player.IsValid() && follower.IsValid()) {
                            const bool moved =
                                mountA->World().SetLocal(player, Transform2D::Translation({140.0f, 128.0f})).IsOk() &&
                                mountA->World().Refresh().IsOk();
                            const auto* followerNode = mountA->World().Tree().Get(follower);
                            const Vec2 fw = followerNode != nullptr
                                                ? followerNode->worldMatrix.Apply({0.0f, 0.0f})
                                                : Vec2{0.0f, 0.0f};
                            const asset::ReadLease* largeLease = mountA->Binding(kGuidLargeBlob);
                            const bool leaseIntact =
                                largeLease != nullptr && largeLease->Bytes().Size() == kLargeBlobBytesA &&
                                Fnv1a64(largeLease->Bytes().Data(), largeLease->Bytes().Size()) ==
                                    payloadsA.largeDigest;
                            stepOk = moved && followerNode != nullptr && fw.x == 156.0f && fw.y == 140.0f &&
                                     leaseIntact;
                        }
                    }
                    neg.oldBundleAPlayableStepOk = stepOk;
                    BUD02_CHECK(st, stepOk);

                    Result<bool> clickAfterOom = hud.ClickStepButton();
                    neg.oldBundleAUiClickOk = clickAfterOom.IsOk() && clickAfterOom.Value();
                    BUD02_CHECK(st, neg.oldBundleAUiClickOk);

                    BUD02_CHECK(st, RenderBundleFrame(renderer, hud, mountA->Visual().Visual(), true, hooks, 2u, true)
                                        .IsOk());
                    neg.oldBundleARenderParityOk = (memcmp(gImages[0], gImages[2], kImageBytes) == 0) &&
                                                   CheckPixelAt(2u, 128u, 120u, 40u, 210u, 120u, 255u) &&
                                                   CheckPixelAt(2u, 104u, 228u, 200u, 60u, 20u, 255u);
                    BUD02_CHECK(st, neg.oldBundleARenderParityOk);

                    // 4) Reclaim idle optional cache via engine/diagnostics MemoryPressureController!
                    diag::MemoryPressureController pressure{};
                    const uint64_t liveCpuBefore = rig.tagRegistry.GlobalSummary().cpuLiveBytes;
                    BUD02_CHECK(st, liveCpuBefore > 409600u);
                    diag::MemoryBudgetConfig pcfg{};
                    pcfg.softThresholdBytes = (liveCpuBefore > 409600u) ? (liveCpuBefore - 409600u) : 1u;
                    pcfg.hardThresholdBytes =
                        (liveCpuBefore > 131072u) ? (liveCpuBefore - 131072u) : pcfg.softThresholdBytes;
                    BUD02_CHECK(st, pressure.Configure(pcfg) == ErrorCode::Ok);

                    OptionalCacheReclaimCtx rctx{mountA, optHandle, kOptionalCacheBytesA, false};
                    BUD02_CHECK(st, pressure.RegisterCallback(diag::MemoryTag::Asset, 10,
                                                              StringView("BundleA.OptionalCache"),
                                                              &ReclaimOptionalCacheCallback, &rctx) == ErrorCode::Ok);
                    diag::ReclaimPassSummary psum{};
                    BUD02_CHECK(st, pressure.EvaluateAndReclaim(rig.tagRegistry, psum) == ErrorCode::Ok);
                    neg.pressureLevelBeforeReclaim = static_cast<uint32_t>(psum.levelBefore);
                    neg.pressureLevelAfterReclaim = static_cast<uint32_t>(psum.levelAfter);
                    neg.reclaimedNowBytes = psum.totalReclaimedNowBytes;
                    neg.bundleAAfterReclaimBytes = rig.accounting.Stats(rig.bundleA).reservedBytes;

                    BUD02_CHECK(st, psum.levelBefore == diag::PressureLevel::Hard);
                    BUD02_CHECK(st, psum.levelAfter == diag::PressureLevel::Normal);
                    BUD02_CHECK(st, neg.reclaimedNowBytes >= kOptionalCacheBytesA);
                    BUD02_CHECK(st, neg.bundleABeforeOomBytes >= neg.bundleAAfterReclaimBytes &&
                                        (neg.bundleABeforeOomBytes - neg.bundleAAfterReclaimBytes) >=
                                            kOptionalCacheBytesA);

                    // 5) Retry Bundle B under the EXACT SAME fixedCap -> MUST SUCCEED!
                    {
                        DomainScope scopeB(rig.bundleAlloc, rig.bundleB);
                        Array<uint8_t> retryStaging(rig.stagingAlloc.Context());
                        Bud02BinderContext ctxB{};
                        ctxB.device = &proxy;
                        ctxB.payloads = &payloadsB;
                        ctxB.stagingScratchBytes = kSwitchStagingBytes;
                        ctxB.holdScratchThroughFinalize = false;
                        ctxB.activeStaging = &retryStaging;

                        const bool okB = runtime.Prepare(kManifestB).IsOk() && runtime.Bind(ctxB).IsOk() &&
                                         runtime.AtomicCommit().IsOk();
                        neg.retryBundleBSucceeded = okB;
                        neg.retryPeakAssetBytes = rig.accounting.Stats(rig.asset).peakActiveBytes;
                        BUD02_CHECK(st, okB);
                        BUD02_CHECK(st, neg.retryPeakAssetBytes <= fixedCap);
                    }
                    rig.bundleAlloc.ClearBudget();
                    extraA.Release(proxy);

                    BundleMount* mountB = runtime.Active();
                    BUD02_CHECK(st, mountB != nullptr && mountB->Registry().GameId() == StringView("game.beta"));
                    BUD02_CHECK(st, hud.UpdateHud(StringView("game.beta"), 77).IsOk());
                    BUD02_CHECK(st, RenderBundleFrame(renderer, hud, mountB->Visual().Visual(), true, hooks, 3u, true)
                                        .IsOk());
                    neg.retryBundleBRenderOk = (memcmp(gImages[1], gImages[3], kImageBytes) == 0) &&
                                               CheckPixelAt(3u, 128u, 120u, 60u, 130u, 240u, 255u);
                    BUD02_CHECK(st, neg.retryBundleBRenderOk);
                    extraB.Release(proxy);
                }

                BUD02_CHECK(st, proxy.WaitIdle().IsOk());
                proxy.Poll();
                proxy.CollectGarbage();
                hud.Shutdown();
                renderer.Shutdown();
                BUD02_CHECK(st, proxy.WaitIdle().IsOk());
                proxy.Poll();
                proxy.CollectGarbage();

                neg.exitGpuLiveBytes = proxy.Snapshot().totalLiveBytes;
                BUD02_CHECK(st, neg.exitGpuLiveBytes == 0u && proxy.Snapshot().liveTotalResources == 0u &&
                                    proxy.Snapshot().pendingDeferred == 0u);
            }
            bool devClean = false;
            BUD02_CHECK(st, hooks.closeDevice(hooks.user, 1u, &devClean).IsOk() && devClean);
            neg.exitDeviceClean = devClean;
        }

        neg.exitManagedLiveBytes = rig.accounting.Global().activeBytes;
        neg.exitLeaks = rig.bundleAlloc.ActiveBlocks() + rig.bundleAlloc.InvalidFreeCount();
        neg.exitTagsBalanced = rig.tagRegistry.VerifyAllBalances() &&
                               rig.tagRegistry.GlobalSummary().cpuLiveBytes == 0u &&
                               rig.tagRegistry.GlobalSummary().gpuEstLiveBytes == 0u;
        BUD02_CHECK(st, neg.exitManagedLiveBytes == 0u && neg.exitGpuLiveBytes == 0u && neg.exitLeaks == 0u &&
                            neg.exitTagsBalanced);
    }

    report.checks = st.checks;
    report.failures = st.failures;
    report.ok = (st.failures == 0u && report.timelineCount == 6u);
    SerializeReportToJson(report, gReportJson);
    return report.ok && !gReportJson.Failed();
}

} // namespace nova::bud02
