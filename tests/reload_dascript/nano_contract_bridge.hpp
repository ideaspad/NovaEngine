#pragma once

// Pure Foundation header for the C20-01 Static Nano AOT 16-field contract probe.
// Zero daScript headers, zero STL, zero exceptions (ADR-0012).

#include <stdint.h>

#include "runtime2d_types.hpp"

namespace nova::c20_nano {

struct NanoContractHostImpl;

class NanoContractHost2D final : public nova::runtime2d::IScriptHost2D {
public:
    NanoContractHost2D() noexcept = default;
    ~NanoContractHost2D() override;
    NanoContractHost2D(const NanoContractHost2D&) = delete;
    NanoContractHost2D& operator=(const NanoContractHost2D&) = delete;

    [[nodiscard]] nova::Result<void> Initialize(nova::AllocatorContext allocator) noexcept;
    void Shutdown() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept;

    [[nodiscard]] nova::Result<void> LoadSource(nova::StringView moduleName, nova::StringView dasSource) noexcept override;
    [[nodiscard]] nova::Result<void> TryReload(nova::StringView moduleName, nova::StringView dasSource) noexcept override;
    [[nodiscard]] nova::Result<void> Step(const nova::runtime2d::ScriptTickInput& input,
                                          nova::runtime2d::ScriptTickOutput& out) noexcept override;
    [[nodiscard]] nova::Result<void> ExportState(nova::Span<nova::runtime2d::ScriptFieldKV> outFields,
                                                 uint32_t& outCount) const noexcept override;
    [[nodiscard]] nova::Result<void> ImportState(nova::Span<const nova::runtime2d::ScriptFieldKV> fields) noexcept override;
    [[nodiscard]] nova::Result<void> Reset() noexcept override;
    // Test helper to pass levelId to on_reset for overflow/REC-02 negative probes.
    [[nodiscard]] nova::Result<void> ResetWithLevel(uint32_t levelId) noexcept;
    [[nodiscard]] uint32_t CurrentVersion() const noexcept override;
    [[nodiscard]] uint32_t BindingFailureCount() const noexcept override;
    [[nodiscard]] nova::StringView LastDiagnostic() const noexcept override;

private:
    nova::AllocatorContext m_allocator{};
    NanoContractHostImpl* m_impl = nullptr;
};

} // namespace nova::c20_nano
