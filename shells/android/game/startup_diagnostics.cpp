#include "startup_diagnostics.hpp"

#include <stdio.h>
#include <string.h>

namespace nova::android_game {
namespace {

// Bit values mirror nova::rhi::vulkan::Requirement so GLES3 builds stay isolated from Vulkan headers.
constexpr uint32_t kReqSurface = 1u << 1;
constexpr uint32_t kReqAndroidSurface = 1u << 2;
constexpr uint32_t kReqSurfaceCapabilities2 = 1u << 3;
constexpr uint32_t kReqSurfaceMaintenance = 1u << 4;
constexpr uint32_t kReqDebugUtils = 1u << 5;
constexpr uint32_t kReqValidationLayer = 1u << 6;
constexpr uint32_t kReqSyncValidation = 1u << 7;
constexpr uint32_t kReqSwapchain = 1u << 9;
constexpr uint32_t kReqSwapchainMaintenance = 1u << 10;
constexpr uint32_t kReqPresentFences = 1u << 11;
constexpr uint32_t kReqDynamicRendering = 1u << 12;
constexpr uint32_t kReqSynchronization2 = 1u << 13;
constexpr uint32_t kReqTimeline = 1u << 14;
constexpr uint32_t kReqGraphicsPresent = 1u << 15;
constexpr uint32_t kReqDepth32 = 1u << 16;
constexpr uint32_t kReqLoader11 = 1u << 17;
constexpr uint32_t kReqSurfaceColor = 1u << 19;
constexpr uint32_t kReqRgba8 = 1u << 20;
constexpr uint32_t kReqR8 = 1u << 21;

constexpr uint32_t kReqInstanceCore = kReqLoader11 | kReqSurface | kReqAndroidSurface;
constexpr uint32_t kReqValidationMask = kReqValidationLayer | kReqDebugUtils | kReqSyncValidation;
constexpr uint32_t kReqModernFeatures = kReqDynamicRendering | kReqSynchronization2 | kReqTimeline;
constexpr uint32_t kReqBaseFormats = kReqDepth32 | kReqRgba8 | kReqR8;

constexpr uint32_t kVkVersion11 = 0x00401000u;
constexpr uint32_t kVkVersion13 = 0x00403000u;

// Stage numeric indices mirror nova::rhi::vulkan::Stage.
constexpr uint8_t kStageLoader = 0;
constexpr uint8_t kStageInstance = 1;
constexpr uint8_t kStageValidation = 2;
constexpr uint8_t kStageSurface = 3;
constexpr uint8_t kStageAdapters = 4;
constexpr uint8_t kStageLogicalDevice = 5;
constexpr uint8_t kStageDispatch = 6;
constexpr uint8_t kStageAllocator = 7;

#if defined(NOVA_ANDROID_VULKAN) || defined(NOVA_STARTUP_DIAGNOSTICS_WITH_VULKAN_REQUIREMENTS)
static_assert(kReqSurface == rhi::vulkan::Surface);
static_assert(kReqAndroidSurface == rhi::vulkan::AndroidSurface);
static_assert(kReqSurfaceCapabilities2 == rhi::vulkan::SurfaceCapabilities2);
static_assert(kReqSurfaceMaintenance == rhi::vulkan::SurfaceMaintenance);
static_assert(kReqDebugUtils == rhi::vulkan::DebugUtils);
static_assert(kReqValidationLayer == rhi::vulkan::ValidationLayer);
static_assert(kReqSyncValidation == rhi::vulkan::SyncValidation);
static_assert(kReqSwapchain == rhi::vulkan::Swapchain);
static_assert(kReqSwapchainMaintenance == rhi::vulkan::SwapchainMaintenance);
static_assert(kReqPresentFences == rhi::vulkan::PresentFences);
static_assert(kReqDynamicRendering == rhi::vulkan::DynamicRendering);
static_assert(kReqSynchronization2 == rhi::vulkan::Synchronization2);
static_assert(kReqTimeline == rhi::vulkan::Timeline);
static_assert(kReqGraphicsPresent == rhi::vulkan::GraphicsPresent);
static_assert(kReqDepth32 == rhi::vulkan::Depth32);
static_assert(kReqLoader11 == rhi::vulkan::Loader11);
static_assert(kReqSurfaceColor == rhi::vulkan::SurfaceColor);
static_assert(kReqRgba8 == rhi::vulkan::Rgba8);
static_assert(kReqR8 == rhi::vulkan::R8);
static_assert(kVkVersion11 == rhi::vulkan::kVersion11);
static_assert(kVkVersion13 == rhi::vulkan::kVersion13);
static_assert(static_cast<uint8_t>(rhi::vulkan::Stage::Allocator) == kStageAllocator);
#endif

constexpr bool VersionAtLeast(uint32_t version, uint32_t minimum) noexcept {
    return (version >> 29) == 0u && version >= minimum;
}

constexpr FeatureSupport FromBit(uint32_t bits, uint32_t mask) noexcept {
    return (bits & mask) == mask ? FeatureSupport::Supported : FeatureSupport::Unsupported;
}

StartupFailureStage MapVulkanStage(uint8_t stage) noexcept {
    switch (stage) {
        case kStageLoader: return StartupFailureStage::Loader;
        case kStageInstance: return StartupFailureStage::Instance;
        case kStageValidation: return StartupFailureStage::Validation;
        case kStageSurface: return StartupFailureStage::Surface;
        case kStageAdapters: return StartupFailureStage::Adapters;
        case kStageLogicalDevice: return StartupFailureStage::LogicalDevice;
        case kStageDispatch: return StartupFailureStage::Dispatch;
        case kStageAllocator: return StartupFailureStage::Allocator;
        default: return StartupFailureStage::None;
    }
}

struct LineBuilder {
    char* out = nullptr;
    size_t capacity = 0;
    size_t total = 0;

    void Append(const char* text) noexcept {
        if (!text) return;
        const size_t len = strlen(text);
        if (out && capacity > 0 && total < capacity - 1u) {
            const size_t avail = (capacity - 1u) - total;
            const size_t copy = len < avail ? len : avail;
            memcpy(out + total, text, copy);
        }
        total += len;
    }

    void AppendChar(char c) noexcept {
        if (out && capacity > 0 && total < capacity - 1u) {
            out[total] = c;
        }
        ++total;
    }

    void AppendU64(uint64_t value) noexcept {
        char buf[32]{};
        snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(value));
        Append(buf);
    }

    void AppendU32(uint32_t value) noexcept {
        char buf[16]{};
        snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(value));
        Append(buf);
    }

    void AppendI32(int32_t value) noexcept {
        char buf[16]{};
        snprintf(buf, sizeof(buf), "%d", static_cast<int>(value));
        Append(buf);
    }

    void AppendFeature(const char* key, FeatureSupport state, bool comma) noexcept {
        if (comma) AppendChar(',');
        Append(key);
        AppendChar(':');
        AppendChar(FeatureSupportChar(state));
    }

    void Finish() noexcept {
        if (out && capacity > 0) {
            const size_t end = total < capacity - 1u ? total : capacity - 1u;
            out[end] = '\0';
        }
    }
};

struct RestrictionEntry {
    uint32_t bit;
    const char* name;
};

constexpr RestrictionEntry kRestrictionTable[] = {
    {kRestrictInvalidWindow, "invalid_window"},
    {kRestrictInvalidExtent, "invalid_extent"},
    {kRestrictProfileMismatch, "profile_mismatch"},
    {kRestrictLoaderBelow11, "loader_below_1_1"},
    {kRestrictLoaderBelow13, "loader_below_1_3"},
    {kRestrictMissingInstanceExt, "missing_instance_ext"},
    {kRestrictMissingValidation, "missing_validation"},
    {kRestrictMissingSurfaceCaps2, "missing_surface_caps2"},
    {kRestrictMissingSurfaceMaint1, "missing_surface_maint1"},
    {kRestrictNoEligibleAdapter, "no_eligible_adapter"},
    {kRestrictDeviceBelow13, "device_below_1_3"},
    {kRestrictMissingSwapchainMaint1, "missing_swapchain_maint1"},
    {kRestrictMissingPresentFences, "missing_present_fences"},
    {kRestrictMissingDynamicRendering, "missing_dynamic_rendering"},
    {kRestrictMissingSync2, "missing_sync2"},
    {kRestrictMissingTimeline, "missing_timeline"},
    {kRestrictDriverRestriction, "driver_restriction"},
    {kRestrictGles3Unavailable, "gles3_unavailable"},
    {kRestrictSwapchainUnavailable, "swapchain_unavailable"},
};

// ---------------------------------------------------------------------------
// Zero-STL JSON scanner & SHA-256 helpers for Android host manifest parity
// ---------------------------------------------------------------------------

constexpr uint32_t kMaxManifestJsonDepth = 32u;

void CopyStrBounded(char* dst, size_t cap, const char* src, size_t len) noexcept {
    if (dst == nullptr || cap == 0u) return;
    if (src == nullptr || len == 0u) {
        dst[0] = '\0';
        return;
    }
    const size_t n = len < (cap - 1u) ? len : (cap - 1u);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

void CopyCstrBounded(char* dst, size_t cap, const char* src) noexcept {
    CopyStrBounded(dst, cap, src, src != nullptr ? strlen(src) : 0u);
}

AndroidManifestParseResult MakeParseFailure(ManifestParseStatus status, uint32_t idx, const char* msg) noexcept {
    AndroidManifestParseResult r{};
    r.status = status;
    r.errorIndex = idx;
    CopyCstrBounded(r.diagnostic, sizeof(r.diagnostic), msg);
    return r;
}

constexpr bool IsAsciiAlpha(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

constexpr bool IsAsciiAlnum(char c) noexcept {
    return IsAsciiAlpha(c) || (c >= '0' && c <= '9');
}

constexpr int HexDigitValue(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

struct JsonSlice {
    const char* data = nullptr;
    size_t size = 0u;
};

struct JsonCursor {
    const char* data = nullptr;
    size_t size = 0u;
    size_t pos = 0u;

    JsonCursor(const char* d, size_t s) noexcept : data(d), size(s), pos(0u) {}

    void SkipWs() noexcept {
        while (pos < size) {
            const char c = data[pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos;
            } else {
                break;
            }
        }
    }

    [[nodiscard]] bool Eof() const noexcept { return pos >= size; }
    [[nodiscard]] char Peek() const noexcept { return pos < size ? data[pos] : '\0'; }
};

bool SliceEqualsCstr(JsonSlice s, const char* lit) noexcept {
    if (lit == nullptr) return false;
    const size_t n = strlen(lit);
    return s.size == n && (n == 0u || (s.data != nullptr && memcmp(s.data, lit, n) == 0));
}

bool SkipJsonString(JsonCursor& cur) noexcept {
    if (cur.Eof() || cur.Peek() != '"') return false;
    ++cur.pos;
    while (!cur.Eof()) {
        const unsigned char c = static_cast<unsigned char>(cur.data[cur.pos++]);
        if (c == '"') return true;
        if (c < 0x20u) return false;
        if (c == '\\') {
            if (cur.Eof()) return false;
            const char esc = cur.data[cur.pos++];
            if (esc == '"' || esc == '\\' || esc == '/' || esc == 'b' || esc == 'f' ||
                esc == 'n' || esc == 'r' || esc == 't') {
                continue;
            }
            if (esc == 'u') {
                if (cur.pos + 4u > cur.size) return false;
                uint32_t cp = 0u;
                for (size_t i = 0u; i < 4u; ++i) {
                    const int d = HexDigitValue(cur.data[cur.pos++]);
                    if (d < 0) return false;
                    cp = (cp << 4u) | static_cast<uint32_t>(d);
                }
                if (cp == 0u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
                continue;
            }
            return false;
        }
    }
    return false;
}

bool ParseJsonStringInto(JsonCursor& cur, char* out, size_t cap, size_t& outLen) noexcept {
    outLen = 0u;
    if (out != nullptr && cap > 0u) out[0] = '\0';
    if (cur.Eof() || cur.Peek() != '"') return false;
    ++cur.pos;
    auto emit = [&](char ch) noexcept -> bool {
        if (out == nullptr || outLen + 1u >= cap) return false;
        out[outLen++] = ch;
        out[outLen] = '\0';
        return true;
    };
    while (!cur.Eof()) {
        const unsigned char c = static_cast<unsigned char>(cur.data[cur.pos++]);
        if (c == '"') return true;
        if (c < 0x20u) return false;
        if (c == '\\') {
            if (cur.Eof()) return false;
            const char esc = cur.data[cur.pos++];
            switch (esc) {
                case '"': if (!emit('"')) return false; break;
                case '\\': if (!emit('\\')) return false; break;
                case '/': if (!emit('/')) return false; break;
                case 'b': if (!emit('\b')) return false; break;
                case 'f': if (!emit('\f')) return false; break;
                case 'n': if (!emit('\n')) return false; break;
                case 'r': if (!emit('\r')) return false; break;
                case 't': if (!emit('\t')) return false; break;
                case 'u': {
                    if (cur.pos + 4u > cur.size) return false;
                    uint32_t cp = 0u;
                    for (size_t i = 0u; i < 4u; ++i) {
                        const int d = HexDigitValue(cur.data[cur.pos++]);
                        if (d < 0) return false;
                        cp = (cp << 4u) | static_cast<uint32_t>(d);
                    }
                    if (cp == 0u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
                    if (cp < 0x80u) {
                        if (!emit(static_cast<char>(cp))) return false;
                    } else if (cp < 0x800u) {
                        if (!emit(static_cast<char>(0xC0u | (cp >> 6u))) ||
                            !emit(static_cast<char>(0x80u | (cp & 0x3Fu)))) {
                            return false;
                        }
                    } else {
                        if (!emit(static_cast<char>(0xE0u | (cp >> 12u))) ||
                            !emit(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu))) ||
                            !emit(static_cast<char>(0x80u | (cp & 0x3Fu)))) {
                            return false;
                        }
                    }
                    break;
                }
                default:
                    return false;
            }
        } else {
            if (!emit(static_cast<char>(c))) return false;
        }
    }
    return false;
}

bool SkipJsonNumber(JsonCursor& cur) noexcept {
    if (cur.Eof()) return false;
    if (cur.Peek() == '-') ++cur.pos;
    if (cur.Eof()) return false;
    if (cur.Peek() == '0') {
        ++cur.pos;
    } else if (cur.Peek() >= '1' && cur.Peek() <= '9') {
        while (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') ++cur.pos;
    } else {
        return false;
    }
    if (!cur.Eof() && cur.Peek() == '.') {
        ++cur.pos;
        if (cur.Eof() || cur.Peek() < '0' || cur.Peek() > '9') return false;
        while (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') ++cur.pos;
    }
    if (!cur.Eof() && (cur.Peek() == 'e' || cur.Peek() == 'E')) {
        ++cur.pos;
        if (!cur.Eof() && (cur.Peek() == '+' || cur.Peek() == '-')) ++cur.pos;
        if (cur.Eof() || cur.Peek() < '0' || cur.Peek() > '9') return false;
        while (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') ++cur.pos;
    }
    return true;
}

bool SkipJsonValue(JsonCursor& cur, uint32_t depth) noexcept {
    if (depth > kMaxManifestJsonDepth) return false;
    cur.SkipWs();
    if (cur.Eof()) return false;
    const char c = cur.Peek();
    if (c == '"') return SkipJsonString(cur);
    if (c == '{') {
        ++cur.pos;
        cur.SkipWs();
        if (!cur.Eof() && cur.Peek() == '}') {
            ++cur.pos;
            return true;
        }
        for (;;) {
            cur.SkipWs();
            if (!SkipJsonString(cur)) return false;
            cur.SkipWs();
            if (cur.Eof() || cur.Peek() != ':') return false;
            ++cur.pos;
            if (!SkipJsonValue(cur, depth + 1u)) return false;
            cur.SkipWs();
            if (cur.Eof()) return false;
            if (cur.Peek() == '}') {
                ++cur.pos;
                return true;
            }
            if (cur.Peek() != ',') return false;
            ++cur.pos;
        }
    }
    if (c == '[') {
        ++cur.pos;
        cur.SkipWs();
        if (!cur.Eof() && cur.Peek() == ']') {
            ++cur.pos;
            return true;
        }
        for (;;) {
            if (!SkipJsonValue(cur, depth + 1u)) return false;
            cur.SkipWs();
            if (cur.Eof()) return false;
            if (cur.Peek() == ']') {
                ++cur.pos;
                return true;
            }
            if (cur.Peek() != ',') return false;
            ++cur.pos;
        }
    }
    if (c == 't') {
        if (cur.pos + 4u <= cur.size && memcmp(cur.data + cur.pos, "true", 4u) == 0) {
            cur.pos += 4u;
            return true;
        }
        return false;
    }
    if (c == 'f') {
        if (cur.pos + 5u <= cur.size && memcmp(cur.data + cur.pos, "false", 5u) == 0) {
            cur.pos += 5u;
            return true;
        }
        return false;
    }
    if (c == 'n') {
        if (cur.pos + 4u <= cur.size && memcmp(cur.data + cur.pos, "null", 4u) == 0) {
            cur.pos += 4u;
            return true;
        }
        return false;
    }
    return SkipJsonNumber(cur);
}

enum class FieldLookup : uint8_t {
    Found = 0u,
    NotFound = 1u,
    Malformed = 2u,
};

FieldLookup FindJsonObjectField(JsonSlice obj, const char* targetKey, JsonSlice& outValue) noexcept {
    outValue = JsonSlice{};
    if (obj.data == nullptr || obj.size == 0u || targetKey == nullptr) {
        return FieldLookup::Malformed;
    }
    JsonCursor cur(obj.data, obj.size);
    cur.SkipWs();
    if (cur.Eof() || cur.Peek() != '{') {
        return FieldLookup::Malformed;
    }
    ++cur.pos;
    cur.SkipWs();
    if (!cur.Eof() && cur.Peek() == '}') {
        ++cur.pos;
        cur.SkipWs();
        return cur.Eof() ? FieldLookup::NotFound : FieldLookup::Malformed;
    }
    bool found = false;
    char keyBuf[128]{};
    const size_t targetLen = strlen(targetKey);
    for (;;) {
        cur.SkipWs();
        size_t keyLen = 0u;
        const size_t keyStart = cur.pos;
        const bool parsedKey = ParseJsonStringInto(cur, keyBuf, sizeof(keyBuf), keyLen);
        if (!parsedKey) {
            cur.pos = keyStart;
            if (!SkipJsonString(cur)) return FieldLookup::Malformed;
            keyLen = 0u;
        }
        cur.SkipWs();
        if (cur.Eof() || cur.Peek() != ':') return FieldLookup::Malformed;
        ++cur.pos;
        cur.SkipWs();
        const size_t valStart = cur.pos;
        if (!SkipJsonValue(cur, 1u)) return FieldLookup::Malformed;
        const size_t valEnd = cur.pos;
        if (parsedKey && keyLen == targetLen && (targetLen == 0u || memcmp(keyBuf, targetKey, targetLen) == 0)) {
            if (found) return FieldLookup::Malformed;
            found = true;
            outValue = JsonSlice{cur.data + valStart, valEnd - valStart};
        }
        cur.SkipWs();
        if (cur.Eof()) return FieldLookup::Malformed;
        if (cur.Peek() == '}') {
            ++cur.pos;
            cur.SkipWs();
            if (!cur.Eof()) return FieldLookup::Malformed;
            return found ? FieldLookup::Found : FieldLookup::NotFound;
        }
        if (cur.Peek() != ',') return FieldLookup::Malformed;
        ++cur.pos;
    }
}

bool IsJsonNull(JsonSlice s) noexcept {
    JsonCursor cur(s.data, s.size);
    cur.SkipWs();
    if (cur.pos + 4u <= cur.size && memcmp(cur.data + cur.pos, "null", 4u) == 0) {
        cur.pos += 4u;
        cur.SkipWs();
        return cur.Eof();
    }
    return false;
}

bool ParseJsonStringSlice(JsonSlice s, char* out, size_t cap, size_t& outLen) noexcept {
    JsonCursor cur(s.data, s.size);
    cur.SkipWs();
    if (!ParseJsonStringInto(cur, out, cap, outLen)) return false;
    cur.SkipWs();
    return cur.Eof();
}

bool ParseJsonU32Slice(JsonSlice s, uint32_t& out) noexcept {
    JsonCursor cur(s.data, s.size);
    cur.SkipWs();
    if (cur.Eof() || cur.Peek() < '0' || cur.Peek() > '9') return false;
    uint64_t v = 0u;
    if (cur.Peek() == '0') {
        ++cur.pos;
        if (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') return false;
    } else {
        while (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') {
            v = v * 10u + static_cast<uint64_t>(cur.Peek() - '0');
            if (v > UINT32_MAX) return false;
            ++cur.pos;
        }
    }
    cur.SkipWs();
    if (!cur.Eof()) return false;
    out = static_cast<uint32_t>(v);
    return true;
}

// Pure FIPS 180-4 streaming SHA-256 (zero heap allocations, zero STL).
struct Sha256State {
    uint32_t h[8]{
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };
    uint64_t totalBytes = 0u;
    uint8_t block[64]{};
    size_t blockUsed = 0u;

    static constexpr uint32_t RotR(uint32_t x, uint32_t n) noexcept {
        return (x >> n) | (x << (32u - n));
    }

    void Compress(const uint8_t b[64]) noexcept {
        static constexpr uint32_t k[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffaU, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
        };
        uint32_t w[64]{};
        for (size_t i = 0u; i < 16u; ++i) {
            w[i] = (static_cast<uint32_t>(b[i * 4u]) << 24u) |
                   (static_cast<uint32_t>(b[i * 4u + 1u]) << 16u) |
                   (static_cast<uint32_t>(b[i * 4u + 2u]) << 8u) |
                   static_cast<uint32_t>(b[i * 4u + 3u]);
        }
        for (size_t i = 16u; i < 64u; ++i) {
            const uint32_t s0 = RotR(w[i - 15u], 7u) ^ RotR(w[i - 15u], 18u) ^ (w[i - 15u] >> 3u);
            const uint32_t s1 = RotR(w[i - 2u], 17u) ^ RotR(w[i - 2u], 19u) ^ (w[i - 2u] >> 10u);
            w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
        }
        uint32_t a = h[0], b0 = h[1], c = h[2], d = h[3];
        uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
        for (size_t i = 0u; i < 64u; ++i) {
            const uint32_t s1 = RotR(e, 6u) ^ RotR(e, 11u) ^ RotR(e, 25u);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = hh + s1 + ch + k[i] + w[i];
            const uint32_t s0 = RotR(a, 2u) ^ RotR(a, 13u) ^ RotR(a, 22u);
            const uint32_t maj = (a & b0) ^ (a & c) ^ (b0 & c);
            const uint32_t temp2 = s0 + maj;
            hh = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b0;
            b0 = a;
            a = temp1 + temp2;
        }
        h[0] += a;
        h[1] += b0;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
    }

    void Update(const uint8_t* data, size_t len) noexcept {
        if (data == nullptr || len == 0u) return;
        totalBytes += len;
        size_t off = 0u;
        if (blockUsed > 0u) {
            const size_t need = 64u - blockUsed;
            const size_t take = len < need ? len : need;
            memcpy(block + blockUsed, data, take);
            blockUsed += take;
            off += take;
            if (blockUsed == 64u) {
                Compress(block);
                blockUsed = 0u;
            }
        }
        while (off + 64u <= len) {
            Compress(data + off);
            off += 64u;
        }
        if (off < len) {
            blockUsed = len - off;
            memcpy(block, data + off, blockUsed);
        }
    }

    void Finalize(AndroidPluginSha256& out) noexcept {
        const uint64_t totalBits = totalBytes * 8u;
        block[blockUsed++] = 0x80u;
        if (blockUsed > 56u) {
            while (blockUsed < 64u) block[blockUsed++] = 0u;
            Compress(block);
            blockUsed = 0u;
        }
        while (blockUsed < 56u) block[blockUsed++] = 0u;
        for (size_t i = 0u; i < 8u; ++i) {
            block[56u + i] = static_cast<uint8_t>((totalBits >> (56u - i * 8u)) & 0xFFu);
        }
        Compress(block);
        for (size_t i = 0u; i < 8u; ++i) {
            out.bytes[i * 4u] = static_cast<uint8_t>((h[i] >> 24u) & 0xFFu);
            out.bytes[i * 4u + 1u] = static_cast<uint8_t>((h[i] >> 16u) & 0xFFu);
            out.bytes[i * 4u + 2u] = static_cast<uint8_t>((h[i] >> 8u) & 0xFFu);
            out.bytes[i * 4u + 3u] = static_cast<uint8_t>(h[i] & 0xFFu);
        }
    }
};

} // namespace

char FeatureSupportChar(FeatureSupport state) noexcept {
    switch (state) {
        case FeatureSupport::Supported: return 'S';
        case FeatureSupport::Unsupported: return 'U';
        case FeatureSupport::QueryFailed: return 'F';
        case FeatureSupport::Unqueried:
        default: return 'Q';
    }
}

const char* StartupBackendName(StartupBackend backend) noexcept {
    return backend == StartupBackend::Vulkan ? "Vulkan" : "GLES3";
}

const char* StartupCandidateName(StartupPolicy policy) noexcept {
    switch (policy) {
        case StartupPolicy::GLES3: return "gles3";
        case StartupPolicy::Classic: return "classic";
        case StartupPolicy::Modern: return "modern";
        case StartupPolicy::Enhanced: return "enhanced";
        case StartupPolicy::Unready:
        default: return "none";
    }
}

const char* StartupFinalPolicyName(StartupPolicy policy) noexcept {
    switch (policy) {
        case StartupPolicy::GLES3: return "gles3";
        case StartupPolicy::Classic: return "classic";
        case StartupPolicy::Modern: return "modern";
        case StartupPolicy::Enhanced: return "enhanced";
        case StartupPolicy::Unready:
        default: return "unready";
    }
}

const char* StartupEnabledSetName(StartupBackend backend, StartupPolicy enabledPolicy,
                                  bool swapchainEnabled) noexcept {
    if (enabledPolicy == StartupPolicy::Unready) {
        return "none";
    }
    if (backend == StartupBackend::GLES3) {
        return swapchainEnabled ? "egl+gles3+rgba8_swapchain" : "egl+gles3";
    }
    switch (enabledPolicy) {
        case StartupPolicy::Enhanced:
            return "vk13+swapchain+swapchain_maint1+dynamic_rendering+sync2+timeline+present_fences";
        case StartupPolicy::Modern:
            return "vk13+swapchain+dynamic_rendering+sync2+timeline";
        case StartupPolicy::Classic:
            return "vk11+swapchain";
        default:
            return "none";
    }
}

const char* StartupFailureStageName(StartupFailureStage stage) noexcept {
    switch (stage) {
        case StartupFailureStage::Window: return "window";
        case StartupFailureStage::Profile: return "profile";
        case StartupFailureStage::Loader: return "loader";
        case StartupFailureStage::Instance: return "instance";
        case StartupFailureStage::Validation: return "validation";
        case StartupFailureStage::Surface: return "surface";
        case StartupFailureStage::Adapters: return "adapters";
        case StartupFailureStage::LogicalDevice: return "logical_device";
        case StartupFailureStage::Dispatch: return "dispatch";
        case StartupFailureStage::Allocator: return "allocator";
        case StartupFailureStage::Gles3Device: return "gles3_device";
        case StartupFailureStage::Swapchain: return "swapchain";
        case StartupFailureStage::None:
        default: return "none";
    }
}

const char* StartupOutcomeName(StartupOutcome outcome) noexcept {
    switch (outcome) {
        case StartupOutcome::Ready: return "ready";
        case StartupOutcome::RetrySurface: return "retry_surface";
        case StartupOutcome::Failed:
        default: return "failed";
    }
}

StartupDiagnosticRecord BuildVulkanStartupRecord(const VulkanStartupInput& input) noexcept {
    StartupDiagnosticRecord rec{};
    rec.runId = input.runId;
    rec.deviceGeneration = input.deviceGeneration;
    rec.width = input.width;
    rec.height = input.height;
    rec.backend = StartupBackend::Vulkan;
    rec.restrictions = input.extraRestrictions;
    rec.outcome = input.outcome;

    if (!input.windowValid || input.width == 0u || input.height == 0u) {
        if (!input.windowValid) rec.restrictions |= kRestrictInvalidWindow;
        if (input.width == 0u || input.height == 0u) rec.restrictions |= kRestrictInvalidExtent;
        rec.firstFailedStage = StartupFailureStage::Window;
        return rec;
    }
    if (input.profileMismatch) {
        rec.restrictions |= kRestrictProfileMismatch;
        rec.firstFailedStage = StartupFailureStage::Profile;
        return rec;
    }

    auto& raw = rec.vulkanRaw;
    if (input.loaderVersion == 0u) {
        raw.loader11 = FeatureSupport::QueryFailed;
        raw.loader13 = FeatureSupport::QueryFailed;
    } else {
        raw.loader11 = VersionAtLeast(input.loaderVersion, kVkVersion11) ? FeatureSupport::Supported
                                                                         : FeatureSupport::Unsupported;
        raw.loader13 = VersionAtLeast(input.loaderVersion, kVkVersion13) ? FeatureSupport::Supported
                                                                         : FeatureSupport::Unsupported;
    }

    if (input.stage == kStageLoader) {
        if (raw.loader11 != FeatureSupport::Supported) {
            rec.restrictions |= kRestrictLoaderBelow11;
        }
        rec.firstFailedStage = StartupFailureStage::Loader;
        return rec;
    }

    const bool instanceQueried = input.instanceVersion != 0u || input.availableInstance != 0u ||
                                 input.missingInstance != 0u || input.stage > kStageInstance;
    if (instanceQueried) {
        raw.surface = FromBit(input.availableInstance, kReqSurface);
        raw.androidSurface = FromBit(input.availableInstance, kReqAndroidSurface);
        raw.surfaceCaps2 = FromBit(input.availableInstance, kReqSurfaceCapabilities2);
        raw.surfaceMaint1 = FromBit(input.availableInstance, kReqSurfaceMaintenance);
    } else {
        raw.surface = FeatureSupport::QueryFailed;
        raw.androidSurface = FeatureSupport::QueryFailed;
        raw.surfaceCaps2 = FeatureSupport::QueryFailed;
        raw.surfaceMaint1 = FeatureSupport::QueryFailed;
    }

    if (input.missingInstance & kReqInstanceCore) {
        rec.restrictions |= kRestrictMissingInstanceExt;
    }
    if (input.missingInstance & kReqValidationMask) {
        rec.restrictions |= kRestrictMissingValidation;
    }

    if (input.stage >= kStageAdapters && input.hasAdapter) {
        raw.device11 = VersionAtLeast(input.adapterApiVersion, kVkVersion11) ? FeatureSupport::Supported
                                                                             : FeatureSupport::Unsupported;
        raw.device13 = VersionAtLeast(input.adapterApiVersion, kVkVersion13) ? FeatureSupport::Supported
                                                                             : FeatureSupport::Unsupported;
        if (raw.device11 == FeatureSupport::Supported) {
            raw.swapchain = FromBit(input.adapterAvailable, kReqSwapchain);
            raw.swapchainMaint1 = FromBit(input.adapterAvailable, kReqSwapchainMaintenance);
            raw.graphicsPresent = FromBit(input.adapterAvailable, kReqGraphicsPresent);
            raw.formats = FromBit(input.adapterAvailable, kReqBaseFormats);
            if ((input.adapterAvailable & kReqGraphicsPresent) && (input.adapterAvailable & kReqSwapchain)) {
                raw.surfaceColor = FromBit(input.adapterAvailable, kReqSurfaceColor);
            }
            const bool enhancedChainQueried = VersionAtLeast(input.instanceVersion, kVkVersion13) &&
                                              raw.device13 == FeatureSupport::Supported &&
                                              (input.adapterAvailable & kReqSwapchain) != 0u &&
                                              (input.adapterAvailable & kReqSwapchainMaintenance) != 0u;
            const bool renderFeaturesQueried = enhancedChainQueried ||
                                               ((input.adapterAvailable & kReqModernFeatures) != 0u);
            if (renderFeaturesQueried) {
                raw.dynamicRendering = FromBit(input.adapterAvailable, kReqDynamicRendering);
                raw.sync2 = FromBit(input.adapterAvailable, kReqSynchronization2);
                raw.timeline = FromBit(input.adapterAvailable, kReqTimeline);
            }
            if (enhancedChainQueried) {
                raw.presentFences = FromBit(input.adapterAvailable, kReqPresentFences);
            }
        }
    }

    const bool hasSelected = input.selected < input.examined && input.hasAdapter && input.enabledVersion != 0u;
    if (hasSelected) {
        if (input.enhanced) {
            rec.candidate = StartupPolicy::Enhanced;
        } else if (VersionAtLeast(input.enabledVersion, kVkVersion13) &&
                   (input.adapterAvailable & kReqModernFeatures) == kReqModernFeatures) {
            rec.candidate = StartupPolicy::Modern;
        } else {
            rec.candidate = StartupPolicy::Classic;
        }
    } else if (input.stage >= kStageAdapters && !input.deviceCreated) {
        rec.restrictions |= kRestrictNoEligibleAdapter;
    }

    // Record restriction reasons only for capabilities observed as unsupported (never unqueried).
    if (rec.candidate != StartupPolicy::Enhanced) {
        if (raw.loader11 == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictLoaderBelow11;
        } else if (raw.loader13 == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictLoaderBelow13;
        }
        if (raw.surfaceCaps2 == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictMissingSurfaceCaps2;
        }
        if (raw.surfaceMaint1 == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictMissingSurfaceMaint1;
        }
        if (raw.device13 == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictDeviceBelow13;
        }
        if (raw.swapchainMaint1 == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictMissingSwapchainMaint1;
        }
        if (raw.dynamicRendering == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictMissingDynamicRendering;
        }
        if (raw.sync2 == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictMissingSync2;
        }
        if (raw.timeline == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictMissingTimeline;
        }
        if (raw.presentFences == FeatureSupport::Unsupported) {
            rec.restrictions |= kRestrictMissingPresentFences;
        }
    }

    if (input.deviceCreated) {
        rec.enabledPolicy = rec.candidate;
        rec.swapchainEnabled = input.swapchainCreated;
    }
    if (input.deviceCreated && input.swapchainCreated && input.outcome == StartupOutcome::Ready) {
        rec.finalPolicy = rec.candidate;
        rec.firstFailedStage = StartupFailureStage::None;
    } else {
        rec.finalPolicy = StartupPolicy::Unready;
        if (input.deviceCreated && !input.swapchainCreated) {
            rec.restrictions |= kRestrictSwapchainUnavailable;
            rec.firstFailedStage = StartupFailureStage::Swapchain;
        } else {
            rec.firstFailedStage = MapVulkanStage(input.stage);
        }
    }
    return rec;
}

StartupDiagnosticRecord BuildGles3StartupRecord(const Gles3StartupInput& input) noexcept {
    StartupDiagnosticRecord rec{};
    rec.runId = input.runId;
    rec.deviceGeneration = input.deviceGeneration;
    rec.width = input.width;
    rec.height = input.height;
    rec.backend = StartupBackend::GLES3;
    rec.restrictions = input.extraRestrictions;
    rec.outcome = input.outcome;

    auto& raw = rec.gles3Raw;
    if (!input.windowValid || input.width == 0u || input.height == 0u) {
        raw.window = FeatureSupport::Unsupported;
        if (!input.windowValid) rec.restrictions |= kRestrictInvalidWindow;
        if (input.width == 0u || input.height == 0u) rec.restrictions |= kRestrictInvalidExtent;
        rec.firstFailedStage = StartupFailureStage::Window;
        return rec;
    }
    raw.window = FeatureSupport::Supported;

    if (input.profileMismatch) {
        rec.restrictions |= kRestrictProfileMismatch;
        rec.firstFailedStage = StartupFailureStage::Profile;
        return rec;
    }

    rec.candidate = StartupPolicy::GLES3;
    if (!input.deviceCreated) {
        raw.egl = FeatureSupport::QueryFailed;
        raw.gles3 = FeatureSupport::QueryFailed;
        rec.restrictions |= kRestrictGles3Unavailable;
        rec.firstFailedStage = StartupFailureStage::Gles3Device;
        return rec;
    }

    raw.egl = FeatureSupport::Supported;
    raw.gles3 = FeatureSupport::Supported;
    rec.enabledPolicy = StartupPolicy::GLES3;
    rec.swapchainEnabled = input.swapchainCreated;
    if (!input.swapchainCreated || input.outcome != StartupOutcome::Ready) {
        raw.swapchain = FeatureSupport::QueryFailed;
        rec.restrictions |= kRestrictSwapchainUnavailable;
        rec.finalPolicy = StartupPolicy::Unready;
        rec.firstFailedStage = StartupFailureStage::Swapchain;
        return rec;
    }

    raw.swapchain = FeatureSupport::Supported;
    rec.finalPolicy = StartupPolicy::GLES3;
    rec.firstFailedStage = StartupFailureStage::None;
    return rec;
}

size_t FormatStartupDiagnosticLine(const StartupDiagnosticRecord& record, char* out, size_t capacity) noexcept {
    LineBuilder b{out, capacity, 0};
    b.Append("Startup run=");
    b.AppendU64(record.runId);
    b.Append(" gen=");
    b.AppendU32(record.deviceGeneration);
    b.Append(" backend=");
    b.Append(StartupBackendName(record.backend));
    b.Append(" size=");
    b.AppendU32(record.width);
    b.AppendChar('x');
    b.AppendU32(record.height);
    b.Append(" raw=");
    if (record.backend == StartupBackend::Vulkan) {
        const auto& r = record.vulkanRaw;
        b.AppendFeature("l11", r.loader11, false);
        b.AppendFeature("l13", r.loader13, true);
        b.AppendFeature("surf", r.surface, true);
        b.AppendFeature("asurf", r.androidSurface, true);
        b.AppendFeature("sc2", r.surfaceCaps2, true);
        b.AppendFeature("sm1", r.surfaceMaint1, true);
        b.AppendFeature("d11", r.device11, true);
        b.AppendFeature("d13", r.device13, true);
        b.AppendFeature("swp", r.swapchain, true);
        b.AppendFeature("swm1", r.swapchainMaint1, true);
        b.AppendFeature("dr", r.dynamicRendering, true);
        b.AppendFeature("s2", r.sync2, true);
        b.AppendFeature("tl", r.timeline, true);
        b.AppendFeature("pf", r.presentFences, true);
        b.AppendFeature("gp", r.graphicsPresent, true);
        b.AppendFeature("sc", r.surfaceColor, true);
        b.AppendFeature("fmt", r.formats, true);
    } else {
        const auto& r = record.gles3Raw;
        b.AppendFeature("win", r.window, false);
        b.AppendFeature("egl", r.egl, true);
        b.AppendFeature("gles3", r.gles3, true);
        b.AppendFeature("swp", r.swapchain, true);
    }
    b.Append(" candidate=");
    b.Append(StartupCandidateName(record.candidate));
    b.Append(" restrictions=");
    if (record.restrictions == kRestrictNone) {
        b.Append("none");
    } else {
        bool any = false;
        for (const auto& entry : kRestrictionTable) {
            if (record.restrictions & entry.bit) {
                if (any) b.AppendChar(',');
                b.Append(entry.name);
                any = true;
            }
        }
        if (!any) {
            b.Append("none");
        }
    }
    b.Append(" enabled=");
    b.Append(StartupEnabledSetName(record.backend, record.enabledPolicy, record.swapchainEnabled));
    b.Append(" policy=");
    b.Append(StartupFinalPolicyName(record.finalPolicy));
    b.Append(" firstFailedStage=");
    b.Append(StartupFailureStageName(record.firstFailedStage));
    b.Append(" outcome=");
    b.Append(StartupOutcomeName(record.outcome));
    b.Finish();
    return b.total;
}

// ---------------------------------------------------------------------------
// Wave 5 Android Native Host Manifest Parity implementation
// ---------------------------------------------------------------------------

const char* ManifestParseStatusName(ManifestParseStatus status) noexcept {
    switch (status) {
        case ManifestParseStatus::Ok: return "ok";
        case ManifestParseStatus::MalformedJson: return "malformed_json";
        case ManifestParseStatus::InvalidWorkerThreads: return "invalid_worker_threads";
        case ManifestParseStatus::InvalidThemeId: return "invalid_theme_id";
        case ManifestParseStatus::InvalidThemesJsonPath: return "invalid_themes_json_path";
        case ManifestParseStatus::ConflictingThemesJsonPath: return "conflicting_themes_json_path";
        case ManifestParseStatus::InvalidPluginsArray: return "invalid_plugins_array";
        case ManifestParseStatus::TooManyPlugins: return "too_many_plugins";
        case ManifestParseStatus::InvalidPluginId: return "invalid_plugin_id";
        case ManifestParseStatus::DuplicatePluginId: return "duplicate_plugin_id";
        case ManifestParseStatus::UnsafePluginPath: return "unsafe_plugin_path";
        case ManifestParseStatus::InvalidPluginSymbol: return "invalid_plugin_symbol";
        case ManifestParseStatus::InvalidPluginSha256: return "invalid_plugin_sha256";
        case ManifestParseStatus::InvalidPluginCapabilities: return "invalid_plugin_capabilities";
        case ManifestParseStatus::ManifestMismatch: return "manifest_mismatch";
        default: return "unknown";
    }
}

bool ValidateAndroidUiThemeId(const char* themeId, size_t len) noexcept {
    if (themeId == nullptr || len == 0u || len >= kMaxAndroidThemeIdBytes) {
        return false;
    }
    if (!IsAsciiAlnum(themeId[0])) {
        return false;
    }
    for (size_t i = 0u; i < len; ++i) {
        const char c = themeId[i];
        if (!IsAsciiAlnum(c) && c != '.' && c != '_' && c != '-') {
            return false;
        }
        if (c == '.' && i + 1u < len && themeId[i + 1u] == '.') {
            return false;
        }
    }
    return true;
}

bool ValidateAndroidSafeRelativePath(const char* relPath, size_t len) noexcept {
    if (relPath == nullptr || len == 0u || len >= kMaxAndroidThemesJsonPathBytes) {
        return false;
    }
    if (relPath[0] == '/' || relPath[0] == '\\') {
        return false;
    }
    size_t segStart = 0u;
    for (size_t i = 0u; i <= len; ++i) {
        const char c = (i < len) ? relPath[i] : '/';
        const unsigned char uc = static_cast<unsigned char>(c);
        if (c == '\\' || c == ':' || c == '\0' || uc < 0x20u || uc == 0x7Fu) {
            return false;
        }
        if (c == '.' && i + 1u < len && relPath[i + 1u] == '.') {
            return false;
        }
        if (c == '/') {
            const size_t segLen = i - segStart;
            if (segLen == 0u) return false;
            if (relPath[segStart] == '.') return false;
            if (relPath[i - 1u] == '.' || relPath[i - 1u] == ' ') return false;
            segStart = i + 1u;
        }
    }
    return true;
}

bool ValidateAndroidPluginId(const char* pluginId, size_t len) noexcept {
    if (pluginId == nullptr || len == 0u || len >= kMaxAndroidPluginIdBytes) {
        return false;
    }
    if (!IsAsciiAlnum(pluginId[0])) {
        return false;
    }
    for (size_t i = 0u; i < len; ++i) {
        const char c = pluginId[i];
        if (!IsAsciiAlnum(c) && c != '.' && c != '_' && c != '-') {
            return false;
        }
        if (c == '.' && i + 1u < len && pluginId[i + 1u] == '.') {
            return false;
        }
    }
    return true;
}

bool ValidateAndroidPluginSymbol(const char* symbol, size_t len) noexcept {
    if (symbol == nullptr || len == 0u || len >= kMaxAndroidPluginSymbolBytes) {
        return false;
    }
    if (!IsAsciiAlpha(symbol[0]) && symbol[0] != '_') {
        return false;
    }
    for (size_t i = 1u; i < len; ++i) {
        const char c = symbol[i];
        if (!IsAsciiAlnum(c) && c != '_') {
            return false;
        }
    }
    return true;
}

bool ValidateAndroidPluginRelativeSoPath(const char* relPath, size_t len) noexcept {
    if (relPath == nullptr || len == 0u || len >= kMaxAndroidPluginPathBytes) {
        return false;
    }
    if (relPath[0] == '/' || relPath[0] == '\\') {
        return false;
    }
    size_t segStart = 0u;
    size_t lastSegStart = 0u;
    for (size_t i = 0u; i <= len; ++i) {
        const char c = (i < len) ? relPath[i] : '/';
        const unsigned char uc = static_cast<unsigned char>(c);
        if (c == '\\' || c == ':' || c == '\0' || uc <= 0x20u || uc >= 0x7Fu ||
            c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' || c == '%') {
            return false;
        }
        if (c == '.' && i + 1u < len && relPath[i + 1u] == '.') {
            return false;
        }
        if (c == '/') {
            const size_t segLen = i - segStart;
            if (segLen == 0u) return false;
            if (relPath[segStart] == '.') return false;
            if (relPath[i - 1u] == '.') return false;
            lastSegStart = segStart;
            segStart = i + 1u;
        }
    }
    // Require non-empty filename stem + exact lowercase ".so" extension (POSIX/Android ELF convention).
    const size_t fileLen = len - lastSegStart;
    if (fileLen <= 3u) {
        return false;
    }
    return relPath[len - 3u] == '.' && relPath[len - 2u] == 's' && relPath[len - 1u] == 'o';
}

bool ParseAndroidSha256Hex(const char* hex64, size_t len, AndroidPluginSha256& out) noexcept {
    out = AndroidPluginSha256{};
    if (hex64 == nullptr || len != kAndroidPluginSha256HexLen) {
        return false;
    }
    for (size_t i = 0u; i < kAndroidPluginSha256Bytes; ++i) {
        const int hi = HexDigitValue(hex64[i * 2u]);
        const int lo = HexDigitValue(hex64[i * 2u + 1u]);
        if (hi < 0 || lo < 0) {
            out = AndroidPluginSha256{};
            return false;
        }
        out.bytes[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    if (out.IsZero()) {
        out = AndroidPluginSha256{};
        return false;
    }
    return true;
}

void ComputeAndroidSha256(const uint8_t* data, size_t len, AndroidPluginSha256& out) noexcept {
    out = AndroidPluginSha256{};
    Sha256State st{};
    st.Update(data, len);
    st.Finalize(out);
}

bool ComputeAndroidFileSha256(const char* filePath, AndroidPluginSha256& out,
                              char* outDiag, size_t diagCap) noexcept {
    out = AndroidPluginSha256{};
    if (filePath == nullptr || filePath[0] == '\0') {
        CopyCstrBounded(outDiag, diagCap, "invalid file path for plugin SHA-256 preflight");
        return false;
    }
    FILE* f = nullptr;
#if defined(_MSC_VER)
    if (fopen_s(&f, filePath, "rb") != 0 || f == nullptr) {
        CopyCstrBounded(outDiag, diagCap, "plugin binary not found for SHA-256 preflight");
        return false;
    }
#else
    f = fopen(filePath, "rb");
    if (f == nullptr) {
        CopyCstrBounded(outDiag, diagCap, "plugin binary not found for SHA-256 preflight");
        return false;
    }
#endif
    Sha256State st{};
    uint8_t chunk[4096]{};
    size_t totalRead = 0u;
    for (;;) {
        const size_t got = fread(chunk, 1u, sizeof(chunk), f);
        if (got > 0u) {
            totalRead += got;
            if (totalRead > kMaxAndroidPluginFileBytes) {
                fclose(f);
                CopyCstrBounded(outDiag, diagCap, "plugin binary exceeds 64 MiB SHA-256 preflight limit");
                return false;
            }
            st.Update(chunk, got);
        }
        if (got < sizeof(chunk)) {
            if (ferror(f) != 0) {
                fclose(f);
                CopyCstrBounded(outDiag, diagCap, "read error during plugin SHA-256 preflight");
                return false;
            }
            break;
        }
    }
    fclose(f);
    if (totalRead == 0u) {
        CopyCstrBounded(outDiag, diagCap, "plugin binary is empty during SHA-256 preflight");
        return false;
    }
    st.Finalize(out);
    return true;
}

bool ParseAndroidWorkerThreadsValue(const char* valueJson, size_t len, int32_t& outPolicy) noexcept {
    outPolicy = 0;
    if (valueJson == nullptr || len == 0u) {
        return false;
    }
    JsonCursor cur(valueJson, len);
    cur.SkipWs();
    if (cur.Eof()) {
        return false;
    }
    const char first = cur.Peek();
    if (first == '"') {
        char buf[16]{};
        size_t strLen = 0u;
        if (!ParseJsonStringInto(cur, buf, sizeof(buf), strLen)) {
            return false;
        }
        cur.SkipWs();
        if (!cur.Eof() || !SliceEqualsCstr(JsonSlice{buf, strLen}, "auto")) {
            return false;
        }
        outPolicy = kAndroidWorkerPolicyAuto;
        return true;
    }
    if (first >= '0' && first <= '9') {
        int32_t val = 0;
        if (first == '0') {
            ++cur.pos;
            if (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') {
                return false; // Reject leading zeros (e.g. 01).
            }
            val = 0;
        } else {
            while (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') {
                const int32_t d = static_cast<int32_t>(cur.Peek() - '0');
                if (val > 1000) return false;
                val = val * 10 + d;
                ++cur.pos;
            }
        }
        cur.SkipWs();
        // Reject fractional/scientific numbers (2.0, 2.5, 1e1) and trailing tokens.
        if (!cur.Eof() || val < 0 || val > kAndroidMaxWorkerThreads) {
            return false;
        }
        outPolicy = val;
        return true;
    }
    return false;
}

bool ResolveAndroidWorkerPolicy(int32_t policy, uint32_t hardwareConcurrency,
                                AndroidWorkerThreadManifest& outResolved) noexcept {
    if (policy < kAndroidWorkerPolicyAuto || policy > kAndroidMaxWorkerThreads) {
        outResolved.valid = false;
        return false;
    }
    outResolved.requestedPolicy = policy;
    outResolved.hardwareConcurrency = hardwareConcurrency;
    outResolved.valid = true;

    const uint32_t available = hardwareConcurrency > 1u ? (hardwareConcurrency - 1u) : 0u;
    const uint32_t maxCap = static_cast<uint32_t>(kAndroidMaxWorkerThreads);
    const uint32_t capped = available > maxCap ? maxCap : available;

    if (policy == kAndroidWorkerPolicyAuto) {
        outResolved.effectiveWorkers = capped;
        outResolved.clampedForPlatform = (available > maxCap) || (hardwareConcurrency <= 1u);
    } else if (policy == kAndroidWorkerPolicyInlineZero) {
        outResolved.effectiveWorkers = 0u;
        outResolved.clampedForPlatform = false;
    } else {
        const uint32_t req = static_cast<uint32_t>(policy);
        outResolved.effectiveWorkers = req > capped ? capped : req;
        outResolved.clampedForPlatform = (req > capped);
    }
    return true;
}

AndroidManifestParseResult ParseAndroidHostManifest(const char* manifestJson, size_t len,
                                                    AndroidHostManifest& outManifest,
                                                    int32_t defaultWorkerPolicy,
                                                    uint32_t hardwareConcurrency) noexcept {
    outManifest = AndroidHostManifest{};
    AndroidHostManifest parsed{};
    if (!ResolveAndroidWorkerPolicy(defaultWorkerPolicy, hardwareConcurrency, parsed.workers)) {
        return MakeParseFailure(ManifestParseStatus::InvalidWorkerThreads, 0u,
                                "invalid default worker thread policy");
    }
    if (manifestJson == nullptr || len == 0u) {
        return MakeParseFailure(ManifestParseStatus::MalformedJson, 0u, "empty manifest JSON");
    }
    if (len > kMaxAndroidManifestJsonBytes) {
        return MakeParseFailure(ManifestParseStatus::MalformedJson, 0u, "manifest JSON exceeds size limit");
    }
    const JsonSlice doc{manifestJson, len};

    // 1. Optional runtime.workerThreads (0..8 or "auto").
    JsonSlice runtimeSlice{};
    const FieldLookup rtSt = FindJsonObjectField(doc, "runtime", runtimeSlice);
    if (rtSt == FieldLookup::Malformed) {
        return MakeParseFailure(ManifestParseStatus::MalformedJson, 0u,
                                "malformed manifest JSON document");
    }
    if (rtSt == FieldLookup::Found && !IsJsonNull(runtimeSlice)) {
        JsonCursor rtCur(runtimeSlice.data, runtimeSlice.size);
        rtCur.SkipWs();
        if (rtCur.Eof() || rtCur.Peek() != '{') {
            return MakeParseFailure(ManifestParseStatus::InvalidWorkerThreads, 0u,
                                    "manifest 'runtime' must be a JSON object");
        }
        parsed.workers.hasRuntimeBlock = true;

        JsonSlice wtSlice{};
        const FieldLookup wtSt = FindJsonObjectField(runtimeSlice, "workerThreads", wtSlice);
        if (wtSt == FieldLookup::Malformed) {
            return MakeParseFailure(ManifestParseStatus::MalformedJson, 0u,
                                    "malformed manifest 'runtime' object");
        }
        if (wtSt == FieldLookup::Found) {
            int32_t parsedPolicy = 0;
            if (!ParseAndroidWorkerThreadsValue(wtSlice.data, wtSlice.size, parsedPolicy) ||
                !ResolveAndroidWorkerPolicy(parsedPolicy, hardwareConcurrency, parsed.workers)) {
                return MakeParseFailure(ManifestParseStatus::InvalidWorkerThreads, 0u,
                                        "runtime.workerThreads must be exact integer 0..8 or \"auto\"");
            }
            parsed.workers.hasWorkerThreads = true;
        }
    }

    // 2. Optional ui.defaultTheme, ui.themesJson, ui.themes, uiThemesJson, runtime2d.uiThemesJson.
    JsonSlice uiSlice{};
    const FieldLookup uiSt = FindJsonObjectField(doc, "ui", uiSlice);
    if (uiSt == FieldLookup::Malformed) {
        return MakeParseFailure(ManifestParseStatus::MalformedJson, 0u, "malformed manifest 'ui' field");
    }
    if (uiSt == FieldLookup::Found && !IsJsonNull(uiSlice)) {
        JsonCursor uiCur(uiSlice.data, uiSlice.size);
        uiCur.SkipWs();
        if (uiCur.Eof() || uiCur.Peek() != '{') {
            return MakeParseFailure(ManifestParseStatus::InvalidThemeId, 0u,
                                    "manifest 'ui' must be a JSON object");
        }
        parsed.uiTheme.hasUiBlock = true;

        JsonSlice dtSlice{};
        const FieldLookup dtSt = FindJsonObjectField(uiSlice, "defaultTheme", dtSlice);
        if (dtSt == FieldLookup::Malformed) {
            return MakeParseFailure(ManifestParseStatus::MalformedJson, 0u,
                                    "malformed ui.defaultTheme field");
        }
        if (dtSt == FieldLookup::Found && !IsJsonNull(dtSlice)) {
            size_t dtLen = 0u;
            if (!ParseJsonStringSlice(dtSlice, parsed.uiTheme.defaultTheme,
                                      sizeof(parsed.uiTheme.defaultTheme), dtLen) ||
                !ValidateAndroidUiThemeId(parsed.uiTheme.defaultTheme, dtLen)) {
                return MakeParseFailure(ManifestParseStatus::InvalidThemeId, 0u,
                                        "invalid ui.defaultTheme identifier");
            }
            parsed.uiTheme.hasDefaultTheme = true;
        }

        JsonSlice tjSlice{};
        const FieldLookup tjSt = FindJsonObjectField(uiSlice, "themesJson", tjSlice);
        if (tjSt == FieldLookup::Malformed) {
            return MakeParseFailure(ManifestParseStatus::MalformedJson, 0u,
                                    "malformed ui.themesJson field");
        }
        if (tjSt == FieldLookup::Found && !IsJsonNull(tjSlice)) {
            size_t tjLen = 0u;
            if (!ParseJsonStringSlice(tjSlice, parsed.uiTheme.themesJsonPath,
                                      sizeof(parsed.uiTheme.themesJsonPath), tjLen) ||
                !ValidateAndroidSafeRelativePath(parsed.uiTheme.themesJsonPath, tjLen)) {
                return MakeParseFailure(ManifestParseStatus::InvalidThemesJsonPath, 0u,
                                        "unsafe or invalid ui.themesJson path");
            }
            parsed.uiTheme.hasThemesJson = true;
        }

        JsonSlice inlineSlice{};
        const FieldLookup itSt = FindJsonObjectField(uiSlice, "themes", inlineSlice);
        if (itSt == FieldLookup::Malformed) {
            return MakeParseFailure(ManifestParseStatus::MalformedJson, 0u, "malformed ui.themes field");
        }
        if (itSt == FieldLookup::Found && !IsJsonNull(inlineSlice)) {
            JsonCursor itCur(inlineSlice.data, inlineSlice.size);
            itCur.SkipWs();
            if (itCur.Eof() || itCur.Peek() != '[') {
                return MakeParseFailure(ManifestParseStatus::InvalidThemeId, 0u,
                                        "ui.themes must be a JSON array");
            }
            parsed.uiTheme.hasInlineThemes = true;
        }
    }

    auto applyExtraThemesPath = [&](JsonSlice candidate) noexcept -> AndroidManifestParseResult {
        char pathBuf[kMaxAndroidThemesJsonPathBytes]{};
        size_t pathLen = 0u;
        if (!ParseJsonStringSlice(candidate, pathBuf, sizeof(pathBuf), pathLen) ||
            !ValidateAndroidSafeRelativePath(pathBuf, pathLen)) {
            return MakeParseFailure(ManifestParseStatus::InvalidThemesJsonPath, 0u,
                                    "unsafe or invalid uiThemesJson path");
        }
        if (parsed.uiTheme.hasThemesJson && strcmp(parsed.uiTheme.themesJsonPath, pathBuf) != 0) {
            return MakeParseFailure(ManifestParseStatus::ConflictingThemesJsonPath, 0u,
                                    "conflicting uiThemesJson paths in manifest");
        }
        CopyStrBounded(parsed.uiTheme.themesJsonPath, sizeof(parsed.uiTheme.themesJsonPath),
                       pathBuf, pathLen);
        parsed.uiTheme.hasThemesJson = true;
        return AndroidManifestParseResult{};
    };

    JsonSlice topThemesSlice{};
    const FieldLookup topThemesSt = FindJsonObjectField(doc, "uiThemesJson", topThemesSlice);
    if (topThemesSt == FieldLookup::Malformed) {
        return MakeParseFailure(ManifestParseStatus::MalformedJson, 0u,
                                "malformed top-level uiThemesJson field");
    }
    if (topThemesSt == FieldLookup::Found && !IsJsonNull(topThemesSlice)) {
        const AndroidManifestParseResult r = applyExtraThemesPath(topThemesSlice);
        if (!r.IsOk()) return r;
    }

    JsonSlice r2dSlice{};
    const FieldLookup r2dSt = FindJsonObjectField(doc, "runtime2d", r2dSlice);
    if (r2dSt == FieldLookup::Malformed) {
        return MakeParseFailure(ManifestParseStatus::MalformedJson, 0u, "malformed runtime2d field");
    }
    if (r2dSt == FieldLookup::Found && !IsJsonNull(r2dSlice)) {
        JsonCursor r2dCur(r2dSlice.data, r2dSlice.size);
        r2dCur.SkipWs();
        if (!r2dCur.Eof() && r2dCur.Peek() == '{') {
            JsonSlice r2dThemesSlice{};
            const FieldLookup r2dThemesSt = FindJsonObjectField(r2dSlice, "uiThemesJson", r2dThemesSlice);
            if (r2dThemesSt == FieldLookup::Malformed) {
                return MakeParseFailure(ManifestParseStatus::MalformedJson, 0u,
                                        "malformed runtime2d.uiThemesJson field");
            }
            if (r2dThemesSt == FieldLookup::Found && !IsJsonNull(r2dThemesSlice)) {
                const AndroidManifestParseResult r = applyExtraThemesPath(r2dThemesSlice);
                if (!r.IsOk()) return r;
            }
        }
    }

    // 3. Optional plugins[] (strictly relative `.so` paths + optional symbol & SHA-256).
    JsonSlice pluginsSlice{};
    const FieldLookup plSt = FindJsonObjectField(doc, "plugins", pluginsSlice);
    if (plSt == FieldLookup::Malformed) {
        return MakeParseFailure(ManifestParseStatus::MalformedJson, 0u,
                                "malformed manifest 'plugins' field");
    }
    if (plSt == FieldLookup::Found && !IsJsonNull(pluginsSlice)) {
        JsonCursor cur(pluginsSlice.data, pluginsSlice.size);
        cur.SkipWs();
        if (cur.Eof() || cur.Peek() != '[') {
            return MakeParseFailure(ManifestParseStatus::InvalidPluginsArray, 0u,
                                    "manifest 'plugins' must be a JSON array");
        }
        ++cur.pos;
        cur.SkipWs();
        parsed.plugins.present = true;
        if (!cur.Eof() && cur.Peek() == ']') {
            ++cur.pos;
            cur.SkipWs();
            if (!cur.Eof()) {
                return MakeParseFailure(ManifestParseStatus::MalformedJson, 0u,
                                        "trailing characters after plugins[] array");
            }
            outManifest = parsed;
            return AndroidManifestParseResult{};
        }

        for (;;) {
            const uint32_t idx = parsed.plugins.count;
            if (idx >= kMaxAndroidManifestPlugins) {
                return MakeParseFailure(ManifestParseStatus::TooManyPlugins, idx,
                                        "manifest plugins[] exceeds maximum capacity");
            }
            cur.SkipWs();
            const size_t elemStart = cur.pos;
            if (!SkipJsonValue(cur, 1u)) {
                return MakeParseFailure(ManifestParseStatus::MalformedJson, idx,
                                        "malformed plugin entry in plugins[]");
            }
            const JsonSlice elem{cur.data + elemStart, cur.pos - elemStart};
            JsonCursor elemCur(elem.data, elem.size);
            elemCur.SkipWs();
            if (elemCur.Eof() || elemCur.Peek() != '{') {
                return MakeParseFailure(ManifestParseStatus::InvalidPluginsArray, idx,
                                        "plugin manifest entry must be a JSON object");
            }

            AndroidPluginManifestEntry entry{};
            JsonSlice idSlice{};
            size_t idLen = 0u;
            const FieldLookup idSt = FindJsonObjectField(elem, "id", idSlice);
            if (idSt == FieldLookup::Malformed) {
                return MakeParseFailure(ManifestParseStatus::MalformedJson, idx,
                                        "malformed plugin 'id' field");
            }
            if (idSt != FieldLookup::Found ||
                !ParseJsonStringSlice(idSlice, entry.id, sizeof(entry.id), idLen) ||
                !ValidateAndroidPluginId(entry.id, idLen)) {
                return MakeParseFailure(ManifestParseStatus::InvalidPluginId, idx,
                                        "invalid or missing plugin 'id'");
            }
            for (uint32_t prev = 0u; prev < idx; ++prev) {
                if (strcmp(parsed.plugins.entries[prev].id, entry.id) == 0) {
                    return MakeParseFailure(ManifestParseStatus::DuplicatePluginId, idx,
                                            "duplicate plugin 'id' in manifest");
                }
            }

            JsonSlice pathSlice{};
            size_t pathLen = 0u;
            const FieldLookup pathSt = FindJsonObjectField(elem, "path", pathSlice);
            if (pathSt == FieldLookup::Malformed) {
                return MakeParseFailure(ManifestParseStatus::MalformedJson, idx,
                                        "malformed plugin 'path' field");
            }
            if (pathSt != FieldLookup::Found ||
                !ParseJsonStringSlice(pathSlice, entry.path, sizeof(entry.path), pathLen) ||
                !ValidateAndroidPluginRelativeSoPath(entry.path, pathLen)) {
                return MakeParseFailure(ManifestParseStatus::UnsafePluginPath, idx,
                                        "unsafe or invalid relative '.so' plugin 'path'");
            }

            JsonSlice symSlice{};
            const FieldLookup symSt = FindJsonObjectField(elem, "symbol", symSlice);
            if (symSt == FieldLookup::Malformed) {
                return MakeParseFailure(ManifestParseStatus::MalformedJson, idx,
                                        "malformed plugin 'symbol' field");
            }
            if (symSt == FieldLookup::Found && !IsJsonNull(symSlice)) {
                size_t symLen = 0u;
                if (!ParseJsonStringSlice(symSlice, entry.symbol, sizeof(entry.symbol), symLen) ||
                    !ValidateAndroidPluginSymbol(entry.symbol, symLen)) {
                    return MakeParseFailure(ManifestParseStatus::InvalidPluginSymbol, idx,
                                            "invalid plugin 'symbol' identifier");
                }
            }

            JsonSlice shaSlice{};
            const FieldLookup shaSt = FindJsonObjectField(elem, "sha256", shaSlice);
            if (shaSt == FieldLookup::Malformed) {
                return MakeParseFailure(ManifestParseStatus::MalformedJson, idx,
                                        "malformed plugin 'sha256' field");
            }
            if (shaSt == FieldLookup::Found && !IsJsonNull(shaSlice)) {
                char shaBuf[80]{};
                size_t shaLen = 0u;
                if (!ParseJsonStringSlice(shaSlice, shaBuf, sizeof(shaBuf), shaLen) ||
                    !ParseAndroidSha256Hex(shaBuf, shaLen, entry.expectedSha256)) {
                    return MakeParseFailure(ManifestParseStatus::InvalidPluginSha256, idx,
                                            "invalid plugin 'sha256' hex digest");
                }
                CopyStrBounded(entry.expectedSha256Hex, sizeof(entry.expectedSha256Hex), shaBuf, shaLen);
                entry.hasSha256 = true;
            }

            JsonSlice capSlice{};
            const FieldLookup capSt = FindJsonObjectField(elem, "requiredCapabilities", capSlice);
            if (capSt == FieldLookup::Malformed) {
                return MakeParseFailure(ManifestParseStatus::MalformedJson, idx,
                                        "malformed plugin 'requiredCapabilities' field");
            }
            if (capSt == FieldLookup::Found && !IsJsonNull(capSlice)) {
                uint32_t reqCaps = 0u;
                if (!ParseJsonU32Slice(capSlice, reqCaps)) {
                    return MakeParseFailure(ManifestParseStatus::InvalidPluginCapabilities, idx,
                                            "invalid plugin 'requiredCapabilities' integer");
                }
                entry.requiredCapabilities = reqCaps;
            }

            parsed.plugins.entries[parsed.plugins.count++] = entry;

            cur.SkipWs();
            if (cur.Eof()) {
                return MakeParseFailure(ManifestParseStatus::MalformedJson, parsed.plugins.count,
                                        "unterminated plugins[] array");
            }
            if (cur.Peek() == ']') {
                ++cur.pos;
                cur.SkipWs();
                if (!cur.Eof()) {
                    return MakeParseFailure(ManifestParseStatus::MalformedJson, parsed.plugins.count,
                                            "trailing characters after plugins[] array");
                }
                break;
            }
            if (cur.Peek() != ',') {
                return MakeParseFailure(ManifestParseStatus::MalformedJson, parsed.plugins.count,
                                        "expected ',' or ']' in plugins[] array");
            }
            ++cur.pos;
        }
    }

    outManifest = parsed;
    return AndroidManifestParseResult{};
}

bool ExtractAndroidManifestUiObjectSlice(const char* manifestJson, size_t len,
                                         const char*& outSlice, size_t& outSliceLen) noexcept {
    outSlice = nullptr;
    outSliceLen = 0u;
    if (manifestJson == nullptr || len == 0u || len > kMaxAndroidManifestJsonBytes) return false;
    JsonSlice uiSlice{};
    if (FindJsonObjectField(JsonSlice{manifestJson, len}, "ui", uiSlice) != FieldLookup::Found ||
        IsJsonNull(uiSlice)) {
        return false;
    }
    JsonCursor cur(uiSlice.data, uiSlice.size);
    cur.SkipWs();
    if (cur.Eof() || cur.Peek() != '{') return false;
    outSlice = uiSlice.data;
    outSliceLen = uiSlice.size;
    return true;
}

bool SameAndroidHostManifest(const AndroidHostManifest& a, const AndroidHostManifest& b) noexcept {
    if (a.workers.hasRuntimeBlock != b.workers.hasRuntimeBlock ||
        a.workers.hasWorkerThreads != b.workers.hasWorkerThreads ||
        (a.workers.hasWorkerThreads && a.workers.requestedPolicy != b.workers.requestedPolicy)) {
        return false;
    }
    if (a.uiTheme.hasUiBlock != b.uiTheme.hasUiBlock ||
        a.uiTheme.hasDefaultTheme != b.uiTheme.hasDefaultTheme ||
        a.uiTheme.hasThemesJson != b.uiTheme.hasThemesJson ||
        a.uiTheme.hasInlineThemes != b.uiTheme.hasInlineThemes ||
        (a.uiTheme.hasDefaultTheme && strcmp(a.uiTheme.defaultTheme, b.uiTheme.defaultTheme) != 0) ||
        (a.uiTheme.hasThemesJson && strcmp(a.uiTheme.themesJsonPath, b.uiTheme.themesJsonPath) != 0)) {
        return false;
    }
    if (a.plugins.present != b.plugins.present || a.plugins.count != b.plugins.count) {
        return false;
    }
    for (uint32_t i = 0u; i < a.plugins.count; ++i) {
        const AndroidPluginManifestEntry& ea = a.plugins.entries[i];
        const AndroidPluginManifestEntry& eb = b.plugins.entries[i];
        if (strcmp(ea.id, eb.id) != 0 ||
            strcmp(ea.path, eb.path) != 0 ||
            strcmp(ea.symbol, eb.symbol) != 0 ||
            ea.hasSha256 != eb.hasSha256 ||
            ea.requiredCapabilities != eb.requiredCapabilities ||
            (ea.hasSha256 && !ea.expectedSha256.Equals(eb.expectedSha256))) {
            return false;
        }
    }
    return true;
}

size_t FormatHostManifestDiagnosticLine(const AndroidHostManifestDiagnostics& diag, char* out,
                                        size_t capacity) noexcept {
    LineBuilder b{out, capacity, 0};
    b.Append("HostManifest parsed=");
    b.AppendChar(diag.manifestParsed ? '1' : '0');
    b.Append(" workerPolicy=");
    if (diag.requestedWorkerPolicy == kAndroidWorkerPolicyAuto) {
        b.Append("auto");
    } else if (diag.requestedWorkerPolicy < 0) {
        b.AppendI32(0);
    } else if (diag.requestedWorkerPolicy > kAndroidMaxWorkerThreads) {
        b.AppendI32(kAndroidMaxWorkerThreads);
    } else {
        b.AppendI32(diag.requestedWorkerPolicy);
    }
    b.Append(" activeWorkers=");
    b.AppendU32(diag.activeWorkers);
    b.Append(" hwConcurrency=");
    b.AppendU32(diag.hardwareConcurrency);
    b.Append(" workerSource=");
    b.Append(diag.workerFromManifest ? "manifest" : "default");
    b.Append(" workerClamped=");
    b.AppendChar(diag.workerClamped ? '1' : '0');
    b.Append(" uiTheme=");
    size_t themeLen = 0u;
    bool themeTerminated = false;
    for (size_t i = 0u; i < sizeof(diag.defaultTheme); ++i) {
        if (diag.defaultTheme[i] == '\0') {
            themeLen = i;
            themeTerminated = true;
            break;
        }
    }
    if (!themeTerminated) {
        b.Append("invalid");
    } else if (themeLen == 0u) {
        b.Append("none");
    } else if (ValidateAndroidUiThemeId(diag.defaultTheme, themeLen)) {
        b.Append(diag.defaultTheme);
    } else {
        b.Append("invalid");
    }
    b.Append(" uiThemeConfigured=");
    b.AppendChar(diag.uiThemeConfigured ? '1' : '0');
    b.Append(" uiThemeMounted=");
    b.AppendChar(diag.uiThemeMounted ? '1' : '0');
    b.Append(" pluginsDeclared=");
    b.AppendU32(diag.declaredPluginCount);
    b.Append(" pluginsLoaded=");
    b.AppendU32(diag.loadedPluginCount);
    b.Append(" pluginsUnloaded=");
    b.AppendU32(diag.unloadedPluginCount);
    b.Append(" pluginStatus=");
    b.AppendI32(diag.pluginLastStatus);
    b.Finish();
    return b.total;
}

} // namespace nova::android_game
