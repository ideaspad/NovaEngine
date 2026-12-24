#include "foundation.hpp"

namespace nova {

static_assert(kFoundationAbiMajor == 0u && kFoundationAbiMinor == 1u,
              "Foundation ABI version constant invariant");
static_assert(sizeof(kFoundationVersionTag) == 20u &&
                  StringView(kFoundationVersionTag) == StringView("nova-foundation-0.1"),
              "FoundationVersionTag literal ABI invariant");

const char* FoundationVersionTag() noexcept {
    return kFoundationVersionTag;
}

} // namespace nova
