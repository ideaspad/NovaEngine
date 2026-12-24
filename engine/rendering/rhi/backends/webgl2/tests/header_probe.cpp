#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <type_traits>

#include "memory/allocator.hpp"
#include "memory/capacity.hpp"
#include "webgl2_device.hpp"

// Zero-STL & zero-SDK compile-time leakage guards (ADR-0012 / WP-03).
#if defined(GL_VERSION) || defined(GL_ES_VERSION_2_0) || defined(GL_ES_VERSION_3_0) || defined(__gl3_h_) ||            \
        defined(__EMSCRIPTEN_major__) || defined(_WINDOWS_) || defined(WIN32_LEAN_AND_MEAN)
#error "Public webgl2_device.hpp must not leak GL/GLES/Emscripten/Win32 SDK headers"
#endif

#if defined(_VECTOR_) || defined(_GLIBCXX_VECTOR) || defined(_LIBCPP_VECTOR) || defined(_STRING_) ||                  \
        defined(_GLIBCXX_STRING) || defined(_LIBCPP_STRING) || defined(_MAP_) || defined(_GLIBCXX_MAP) ||              \
        defined(_LIBCPP_MAP) || defined(_UNORDERED_MAP_) || defined(_GLIBCXX_UNORDERED_MAP) ||                         \
        defined(_LIBCPP_UNORDERED_MAP) || defined(_SET_) || defined(_GLIBCXX_SET) || defined(_LIBCPP_SET) ||           \
        defined(_LIST_) || defined(_GLIBCXX_LIST) || defined(_LIBCPP_LIST) || defined(_DEQUE_) ||                      \
        defined(_GLIBCXX_DEQUE) || defined(_LIBCPP_DEQUE) || defined(_MEMORY_) || defined(_GLIBCXX_MEMORY) ||          \
        defined(_LIBCPP_MEMORY) || defined(_FUNCTIONAL_) || defined(_GLIBCXX_FUNCTIONAL) ||                            \
        defined(_LIBCPP_FUNCTIONAL) || defined(_OPTIONAL_) || defined(_GLIBCXX_OPTIONAL) ||                            \
        defined(_LIBCPP_OPTIONAL) || defined(_VARIANT_) || defined(_GLIBCXX_VARIANT) || defined(_LIBCPP_VARIANT) ||    \
        defined(_ALGORITHM_) || defined(_GLIBCXX_ALGORITHM) || defined(_LIBCPP_ALGORITHM) || defined(_IOSTREAM_) ||    \
        defined(_GLIBCXX_IOSTREAM) || defined(_LIBCPP_IOSTREAM) || defined(_SSTREAM_) || defined(_GLIBCXX_SSTREAM) ||  \
        defined(_LIBCPP_SSTREAM) || defined(_FSTREAM_) || defined(_GLIBCXX_FSTREAM) || defined(_LIBCPP_FSTREAM) ||     \
        defined(_SPAN_) || defined(_GLIBCXX_SPAN) || defined(_LIBCPP_SPAN) || defined(_STRING_VIEW_) ||                \
        defined(_GLIBCXX_STRING_VIEW) || defined(_LIBCPP_STRING_VIEW)
#error "Public webgl2_device.hpp must not transitively include forbidden STL headers (ADR-0012)"
#endif

namespace {

using namespace nova::rhi;
using namespace nova::rhi::webgl2;

// ---- ABI / size / layout / ownership guards for WebGL2 public header ------
static_assert(std::is_base_of_v<DeviceBase, WebGL2Device> && std::is_final_v<WebGL2Device>,
              "WebGL2Device must be final and derive from DeviceBase");
static_assert(!std::is_copy_constructible_v<WebGL2Device> && !std::is_copy_assignable_v<WebGL2Device> &&
              !std::is_move_constructible_v<WebGL2Device> && !std::is_move_assignable_v<WebGL2Device>,
              "WebGL2Device must be non-copyable and non-movable");

static_assert(std::is_trivially_copyable_v<WebGL2DeviceDesc> && std::is_standard_layout_v<WebGL2DeviceDesc>);
static_assert(std::is_trivially_copyable_v<WebGL2ContextInfo> && std::is_standard_layout_v<WebGL2ContextInfo>);
static_assert(sizeof(WebGL2ContextInfo) == 752u && alignof(WebGL2ContextInfo) == 8u,
              "WebGL2ContextInfo ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<WebGL2UniformFieldDesc> &&
              std::is_standard_layout_v<WebGL2UniformFieldDesc>);
static_assert(std::is_trivially_copyable_v<WebGL2UniformBlockField> &&
              std::is_standard_layout_v<WebGL2UniformBlockField>);
static_assert(sizeof(WebGL2UniformBlockField) == 88u && alignof(WebGL2UniformBlockField) == 4u,
              "WebGL2UniformBlockField ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<WebGL2UniformBlockReport> &&
              std::is_standard_layout_v<WebGL2UniformBlockReport>);
static_assert(sizeof(WebGL2UniformBlockReport) == 1424u && alignof(WebGL2UniformBlockReport) == 4u,
              "WebGL2UniformBlockReport ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<WebGL2FramebufferDesc> && std::is_standard_layout_v<WebGL2FramebufferDesc>);
static_assert(sizeof(WebGL2FramebufferDesc) == 48u && alignof(WebGL2FramebufferDesc) == 8u,
              "WebGL2FramebufferDesc ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<WebGL2DefaultFramebuffer> &&
              std::is_standard_layout_v<WebGL2DefaultFramebuffer>);
static_assert(sizeof(WebGL2DefaultFramebuffer) == 48u && alignof(WebGL2DefaultFramebuffer) == 8u,
              "WebGL2DefaultFramebuffer ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<WebGL2TextureUpload> && std::is_standard_layout_v<WebGL2TextureUpload>);
static_assert(sizeof(WebGL2TextureUpload) == 48u && alignof(WebGL2TextureUpload) == 8u,
              "WebGL2TextureUpload ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<WebGL2StateCacheStats> && std::is_standard_layout_v<WebGL2StateCacheStats>);
static_assert(sizeof(WebGL2StateCacheStats) == 184u && alignof(WebGL2StateCacheStats) == 8u,
              "WebGL2StateCacheStats ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<WebGL2ProgramStats> && std::is_standard_layout_v<WebGL2ProgramStats>);
static_assert(sizeof(WebGL2ProgramStats) == 32u && alignof(WebGL2ProgramStats) == 8u,
              "WebGL2ProgramStats ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<WebGL2SyncStats> && std::is_standard_layout_v<WebGL2SyncStats>);
static_assert(sizeof(WebGL2SyncStats) == 120u && alignof(WebGL2SyncStats) == 8u,
              "WebGL2SyncStats ABI layout mismatch");

// Transitive RHI ABI & constexpr validator guards visible through webgl2_device.hpp.
static_assert(sizeof(FormatInfo) == 8u && sizeof(ReadbackLayout) == 72u);
static_assert(sizeof(ResourceState) == 24u && sizeof(Barrier) == 96u && sizeof(ResourceUse) == 88u);
static_assert(sizeof(TextureHandle) == 8u && sizeof(SubmissionToken) == 16u);
static_assert(IsKnownFormatEnum(Format::RGBA8Unorm) && !IsKnownFormatEnum(Format::Undefined));
static_assert(IsValidDeviceTier(DeviceTier::Tier0) && !IsValidDeviceTier(static_cast<DeviceTier>(4u)));
static_assert(IsValidPipelineStageMask(PipelineStage::AllCommands) && IsValidAccessFlags(AllKnownAccess()));
static_assert(GraphicsBackend(GraphicsProfile::WebWebGL2) == BackendType::WebGL2);

class ProbeAllocator final : public nova::IAllocator {
public:
    ProbeAllocator() noexcept : m_instanceId(nova::NextAllocatorInstanceId()) {}
    ~ProbeAllocator() override = default;
    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }
    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        if (!nova::IsValidAlignment(alignment)) {
            return nullptr;
        }
        const size_t effective = alignment > sizeof(void*) ? alignment : sizeof(void*);
        void* base = malloc(sizeBytes + effective + sizeof(void*));
        if (base == nullptr) {
            return nullptr;
        }
        const uintptr_t start = reinterpret_cast<uintptr_t>(base) + sizeof(void*);
        const uintptr_t aligned = (start + effective - 1u) & ~(static_cast<uintptr_t>(effective) - 1u);
        memcpy(reinterpret_cast<void*>(aligned - sizeof(void*)), &base, sizeof(void*));
        return reinterpret_cast<void*>(aligned);
    }
    [[nodiscard]] bool Deallocate(void* ptr, size_t, size_t) noexcept override {
        if (ptr == nullptr) {
            return false;
        }
        void* base = nullptr;
        memcpy(&base, reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(ptr) - sizeof(void*)),
               sizeof(void*));
        free(base);
        return true;
    }

private:
    uint64_t m_instanceId = 0;
};

} // namespace

int main() {
    const WebGL2DeviceDesc defaultDesc{};
    const WebGL2ContextInfo defaultInfo{};
    const WebGL2SyncStats defaultSync{};
    const bool defaultsOk = defaultDesc.width == 65u && defaultDesc.height == 37u &&
                            defaultDesc.uploadRingBytes == 256u * 1024u && !defaultInfo.isWebGL2 &&
                            !defaultInfo.contextLost && defaultSync.inFlightBatches == 0u && !defaultSync.syncFaulted;

    ProbeAllocator allocator;
    const nova::AllocatorContext context = nova::MakeAllocatorContext(allocator);
    nova::String diagnostic(context);
    const bool platformSupported = nova::rhi::webgl2::WebGL2Device::IsPlatformSupported();
    const auto created = nova::rhi::webgl2::WebGL2Device::Create(context, defaultDesc, &diagnostic);
    printf("webgl2_header_probe platform_supported=%d create_ok=%d diagnostic=%s\n", platformSupported ? 1 : 0,
           created.IsOk() ? 1 : 0, diagnostic.View().Data() == nullptr ? "" : diagnostic.View().Data());
    const bool ok = defaultsOk && !platformSupported && created.IsErr() &&
                    created.Code() == nova::ErrorCode::UnsupportedPlatform && diagnostic.View().Size() > 0;
    if (ok) {
        printf("webgl2_header_probe PASS\n");
        return 0;
    }
    printf("webgl2_header_probe FAIL\n");
    return 1;
}
