// Private vendor implementation unit for Vulkan Memory Allocator (VMA 3.0.1).
// ADR-0012 / ADR-0028 boundary: <vk_mem_alloc.h> stays strictly isolated inside
// nova_rhi_vulkan (never included from public RHI/RenderCore headers).
// VMA 3.0.1 requires snprintf from <stdio.h> on MinGW toolchains.
#include <stdio.h>

#ifndef VMA_STATIC_VULKAN_FUNCTIONS
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#endif
#ifndef VMA_DYNAMIC_VULKAN_FUNCTIONS
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#endif

static_assert(VMA_STATIC_VULKAN_FUNCTIONS == 0,
              "NovaEngine VMA requires VMA_STATIC_VULKAN_FUNCTIONS=0 to avoid static Vulkan loader imports");
static_assert(VMA_DYNAMIC_VULKAN_FUNCTIONS == 1,
              "NovaEngine VMA requires VMA_DYNAMIC_VULKAN_FUNCTIONS=1 to share RHI instance/device dispatch");

#ifndef VMA_IMPLEMENTATION
#define VMA_IMPLEMENTATION
#endif

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wnullability-completeness"
#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wunused-variable"
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#pragma clang diagnostic ignored "-Wunused-private-field"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wtype-limits"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4100 4127 4189 4324 4505)
#endif

#include <vk_mem_alloc.h>

#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

#if !defined(AMD_VULKAN_MEMORY_ALLOCATOR_H)
#error "Expected unmodified Vulkan Memory Allocator header (AMD_VULKAN_MEMORY_ALLOCATOR_H)"
#endif
