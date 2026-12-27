#pragma once

#include <nova/language_host.hpp>

namespace nova::language::detail {

// Called only after validating the readable, fixed-width transport prefix.
[[nodiscard]] uint32_t ResolveTransport(const NovaLangScope* scope, uint32_t id, uint32_t generation,
                                        HostHooks& out) noexcept;
uint32_t NOVA_LANG_CALL Batch(const NovaLangScope*, const NovaLangBatch*, NovaLangResult*) noexcept;
uint32_t NOVA_LANG_CALL CopyUtf8(const NovaLangScope*, const NovaLangText*, NovaLangTextResult*) noexcept;

uint32_t NOVA_LANG_CALL Begin(const NovaLangScope*, NovaLangRequest*) noexcept;
uint32_t NOVA_LANG_CALL Cancel(const NovaLangRequest*) noexcept;
uint32_t NOVA_LANG_CALL Post(const NovaLangRequest*, uint64_t value) noexcept;
uint32_t NOVA_LANG_CALL Stop(const NovaLangScope*) noexcept;
[[nodiscard]] uint32_t Drain(const NovaLangScope& session) noexcept;
[[nodiscard]] uint32_t ResolveRequestOwner(const NovaLangScope& scope, bool allowClosing, HostHooks& hooks) noexcept;
[[nodiscard]] bool IsDelivering(RuntimeToken token) noexcept;
[[nodiscard]] bool IsInCallback(RuntimeToken token) noexcept;

} // namespace nova::language::detail
