#pragma once

#include <stddef.h>
#include <stdint.h>

#include <foundation.hpp>

#include "das_bindings.hpp"
#include "engine_c_api.h"

namespace nova::wire07 {

struct Wire07Diag {
    ErrorCode code = ErrorCode::Ok;
    uint32_t line = 0u;
    uint64_t fieldId = 0u;
    char detail[256]{};
};

struct Wire07TableAudit {
    uint64_t schemaHash = 0u;
    uint32_t schemaBytes = 0u;
    uint32_t generatedTypeCount = 0u;
    uint32_t generatedPropertyCount = 0u;
    uint32_t generatedMethodCount = 0u;
    uint32_t generatedEnumCount = 0u;
    uint32_t prologueBytes = 0u;
    bool allPropertiesMatchedClassDb = false;
    bool allMethodsMatchedClassDb = false;
    bool allEnumsMatchedClassDb = false;
};

struct Wire07CompatProbeResult {
    bool dropRequiredHpRejected = false;
    bool dropRequiredScoreRejected = false;
    bool dropSaveFlagRejected = false;
    bool retypeHpRejected = false;
    bool retypeScoreI32ToU32Rejected = false;
    bool reuseTombstoneRejected = false;
    bool dropTombstoneRejected = false;
    bool breakMethodSigRejected = false;
    bool staleHeaderMismatchRejected = false;
    bool layoutMismatchRejected = false;
    bool duplicateNameRegisterRejected = false;
    bool droppedScriptCandidateRejected = false;
    ErrorCode dropRequiredHpError = ErrorCode::Ok;
    uint64_t firstMismatchFieldId = 0u;
    char dropRequiredHpMessage[128]{};
    char staleHeaderMismatchDetail[128]{};
};

struct Wire07BindingHostImpl;

// Pure Foundation-facing facade owning ClassDB + ReloadSession + real daScript 0.6.6
// and implementing the generated engine_c_api.h C ABI backed by das_bindings.hpp.
// Compiled in an isolated TU so reflection and scene headers never collide.
class Wire07BindingHost {
public:
    Wire07BindingHost() noexcept = default;
    ~Wire07BindingHost();
    Wire07BindingHost(const Wire07BindingHost&) = delete;
    Wire07BindingHost& operator=(const Wire07BindingHost&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, StringView logicBodySource,
                                          Wire07Diag& outDiag) noexcept;
    void Shutdown() noexcept;

    [[nodiscard]] Wire07TableAudit GetTableAudit() const noexcept;
    [[nodiscard]] NovaPlayerHudState* CAbiHandle() noexcept;
    [[nodiscard]] const NovaPlayerHudState* CAbiHandle() const noexcept;

    // Generic table-driven property reads routed strictly by stable_field_id from das_bindings.hpp.
    [[nodiscard]] Result<int64_t> ReadInt64ByFieldId(uint64_t stableFieldId) const noexcept;
    [[nodiscard]] Result<bool> ReadBoolByFieldId(uint64_t stableFieldId) const noexcept;

    // Invokes ApplyAction via ClassDB VariantCall (validating ActionMode enum) or PtrCall.
    [[nodiscard]] Result<int64_t> InvokeApplyAction(int64_t modeRaw, int64_t delta, bool usePtrCall,
                                                    Wire07Diag& outDiag) noexcept;
    // Invokes ComputeRating via ClassDB PtrCall or VariantCall (with optional default arg).
    [[nodiscard]] Result<int64_t> InvokeComputeRating(int64_t weight, bool usePtrCall, bool useDefaultArg,
                                                      Wire07Diag& outDiag) noexcept;

    // Runs in-process ClassDB::CheckCompatibilityWith negative controls against the live baseline
    // and tests rejecting a daScript candidate whose schema omits required field hp (1002).
    [[nodiscard]] Result<Wire07CompatProbeResult> ProbeSchemaCompatibilityRejections(
        StringView droppedHpScriptBody, Wire07Diag& outDiag) noexcept;

    [[nodiscard]] uint64_t ActiveProgramVersion() const noexcept;
    [[nodiscard]] uint32_t ActiveFieldCount() const noexcept;

private:
    AllocatorContext m_allocator{};
    Wire07BindingHostImpl* m_impl = nullptr;
};

} // namespace nova::wire07
