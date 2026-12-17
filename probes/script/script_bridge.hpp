#pragma once

#include "host_state.hpp"

#include <stdint.h>

#if defined(__EMSCRIPTEN__)
#define NOVA_SCRIPT_EXPORT extern "C" __attribute__((used, visibility("default")))
#elif defined(_WIN32)
#define NOVA_SCRIPT_EXPORT extern "C" __declspec(dllexport)
#else
#define NOVA_SCRIPT_EXPORT extern "C" __attribute__((visibility("default")))
#endif

// Public C ABI shared by both the full libDaScript interpreter shell and the
// Standalone AOT + libDaScriptNano shell. Zero daScript or STL types cross this boundary.

NOVA_SCRIPT_EXPORT int32_t nova_reset() noexcept;
NOVA_SCRIPT_EXPORT int32_t nova_step(int32_t tick, int32_t clicks) noexcept;
NOVA_SCRIPT_EXPORT int32_t nova_read(int32_t field) noexcept;

// Layout inspection and startup validation (DAS-01).
// Returns sizeof/alignof/pointer_size/field offset for fieldIndex [0..9], or -4 if invalid.
NOVA_SCRIPT_EXPORT int32_t nova_layout_info(int32_t query) noexcept;
// Validates a synthetic layout candidate: badCase==0 checks real compiled layout,
// badCase==1 shifts worldKey offset by +4, badCase==2 sets structSize=44, badCase==3 sets align=4.
NOVA_SCRIPT_EXPORT int32_t nova_check_layout_case(int32_t badCase) noexcept;

// Program selection & negative checks (DAS-02 / DAS-03 / DAS-04).
// programId: 0 = "host_a" (known), != 0 = unknown program request.
NOVA_SCRIPT_EXPORT int32_t nova_select_program(int32_t programId) noexcept;
// Triggers an injected script panic/exception and verifies host catches/recovers cleanly.
NOVA_SCRIPT_EXPORT int32_t nova_inject_panic() noexcept;
// Tests binding validation with missing required callback (returns kMissingBinding without changing active bindings).
NOVA_SCRIPT_EXPORT int32_t nova_test_missing_binding() noexcept;
// Tests CodeOfPolicies enforcement on interpreter tier (returns kScriptPolicyRejected for forbidden scripts,
// or kOk if tier has no runtime compiler).
// policyCase: 1 = mutable global variable, 2 = [init] function, 3 = unsafe block.
NOVA_SCRIPT_EXPORT int32_t nova_test_policy(int32_t policyCase) noexcept;
// Returns total score events delivered to the host ScoreEventFn callback since last reset.
NOVA_SCRIPT_EXPORT int32_t nova_event_count() noexcept;
// Returns last score value delivered via the host ScoreEventFn callback.
NOVA_SCRIPT_EXPORT int32_t nova_last_event_score() noexcept;
// Cleanly shuts down script runtime resources and verifies destructor path.
NOVA_SCRIPT_EXPORT int32_t nova_shutdown() noexcept;
