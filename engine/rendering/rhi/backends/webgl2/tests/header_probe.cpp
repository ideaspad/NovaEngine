#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "memory/allocator.hpp"
#include "memory/capacity.hpp"
#include "webgl2_device.hpp"

namespace {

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
    ProbeAllocator allocator;
    const nova::AllocatorContext context = nova::MakeAllocatorContext(allocator);
    nova::String diagnostic(context);
    const bool platformSupported = nova::rhi::webgl2::WebGL2Device::IsPlatformSupported();
    const auto created = nova::rhi::webgl2::WebGL2Device::Create(context, nova::rhi::webgl2::WebGL2DeviceDesc{},
                                                                 &diagnostic);
    printf("webgl2_header_probe platform_supported=%d create_ok=%d diagnostic=%s\n", platformSupported ? 1 : 0,
           created.IsOk() ? 1 : 0, diagnostic.View().Data() == nullptr ? "" : diagnostic.View().Data());
    const bool ok = !platformSupported && created.IsErr() && diagnostic.View().Size() > 0;
    if (ok) {
        printf("webgl2_header_probe PASS\n");
        return 0;
    }
    printf("webgl2_header_probe FAIL\n");
    return 1;
}
