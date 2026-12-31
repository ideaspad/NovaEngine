#pragma once

#include <nova/frame.hpp>
#include <nova/language.h>

namespace nova::language {

// One application thread owns each registration. No callback is made under
// the worker lock. isLive is a pure lookup in the caller's stable record set.
// The context and callback targets remain alive through successful Detach.
struct HostHooks {
    void* context = nullptr;
    bool (*isLive)(void*, uint32_t slot, uint32_t generation) noexcept = nullptr;
    NovaLangDeliverFn deliver = nullptr;
    NovaLangSettleFn settle = nullptr;
};

// Bind first. Supply a separate, empty output for Attach and EnterFrame.
// The trusted host must bracket the current FrameWork::game callback, using
// its actual view. Always LeaveFrame before returning, including on failure.
[[nodiscard]] uint32_t Attach(RuntimeToken runtime, const NovaLangApi* api, const HostHooks& hooks,
                              NovaLangScope& out) noexcept;
[[nodiscard]] uint32_t EnterFrame(const NovaLangScope& session, const FrameView& frame, NovaLangScope& out) noexcept;
[[nodiscard]] uint32_t LeaveFrame(const NovaLangScope& frame) noexcept;

// Quiesce revokes new work. Pending means unwind the callback or pump the
// stopping Runtime, then retry. Keep settlement targets rooted until drained.
// Release optional extension tokens with the session scope before Detach.
// Conflict retains ownership. Success clears the session. Release the Runtime afterwards.
[[nodiscard]] uint32_t Quiesce(const NovaLangScope& session) noexcept;
[[nodiscard]] uint32_t Detach(NovaLangScope& session) noexcept;
[[nodiscard]] uint32_t FromRuntime(Status code) noexcept;
[[nodiscard]] Status ToRuntime(uint32_t code) noexcept;

} // namespace nova::language
