#pragma once

#include <stddef.h>
#include <stdint.h>

#include "memory/allocator.hpp"
#include "sequence/error.hpp"
#include "text/string.hpp"
#include "text/string_view.hpp"

namespace nova::stress_unicode {

// Isolated translation-unit facade for nova_reflection (Variant, ClassDB, PtrCall, VariantCall).
// Keeps engine/reflection/value/value_types.hpp separate from engine/scene/world/entity.hpp
// (known RFC-0005 EntityHandle/EntityRef header collision) while linking real nova_reflection
// directly into the same executable with zero mocks.
struct ReflectionPipelineHost;

[[nodiscard]] ReflectionPipelineHost* CreateReflectionPipelineHost(AllocatorContext allocator) noexcept;
void DestroyReflectionPipelineHost(ReflectionPipelineHost* host) noexcept;

// Wraps localizedText + localeTag into COW nova::Variant::TryFromString, validates
// Variant layout & refcount transitions (1 -> 3 -> 1), dispatches via ClassDB::CallVariantByName
// on registered UnicodeLabelComponent, and returns the exact Variant UTF-8 bytes in outReflected.
[[nodiscard]] Result<void> DispatchReflectionBanner(ReflectionPipelineHost* host, StringView localizedText,
                                                    StringView localeTag, int64_t sequence, String& outReflected,
                                                    uint64_t& outChecksAdded) noexcept;

[[nodiscard]] int64_t GetReflectionHostUpdateCount(const ReflectionPipelineHost* host) noexcept;
[[nodiscard]] uint64_t GetReflectionHostDigest(const ReflectionPipelineHost* host) noexcept;

// Executes Suite 3 (REFLECTION_VARIANT_COW_UNICODE_STRESS) directly against nova_reflection.
struct ReflectionSuiteResult {
    uint64_t checks = 0u;
    uint64_t failures = 0u;
    uint64_t allocs = 0u;
    uint64_t deallocs = 0u;
    uint64_t leaks = 0u;
    uint64_t fingerprint = 0u;
    bool passed = false;
};

[[nodiscard]] ReflectionSuiteResult RunReflectionVariantCowUnicodeSuite() noexcept;

} // namespace nova::stress_unicode
