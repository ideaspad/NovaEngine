#pragma once

#include <stddef.h>
#include <stdint.h>

namespace nova::modules {

enum class Target : uint8_t { Tool, Game };

// Each generated registration references a constinit API of the selected target.
// Type tags are local to one linked image. Never persist them or pass them across an ABI.
struct Type {
    uint64_t guid;
    const char* module;
    const char* name;

    template<class Api>
    constexpr Type(uint64_t typeGuid, const char* owner, const char* typeName, const Api* api) noexcept
        : guid(typeGuid), module(owner), name(typeName), m_api(api), m_tag(&s_tag<Api>) {}

    // Resolve once at assembly time. A mismatch cannot expose a different provider layout.
    template<class Api>
    [[nodiscard]] const Api* As() const noexcept {
        return m_tag == &s_tag<Api> ? static_cast<const Api*>(m_api) : nullptr;
    }

private:
    template<class Api>
    static inline unsigned char s_tag = 0;
    const void* m_api;
    const unsigned char* m_tag;
};

struct Table {
    Target target;
    const Type* types;
    size_t count;

    [[nodiscard]] const Type* Find(uint64_t guid) const noexcept {
        for (size_t i = 0; i < count; ++i) {
            if (types[i].guid == guid) {
                return &types[i];
            }
        }
        return nullptr;
    }
};

// Defined by the project generator. Immutable process-lifetime data, including
// provider APIs. Registration creates no services and conveys no instance readiness.
[[nodiscard]] Table SelectedTypes() noexcept;

} // namespace nova::modules
