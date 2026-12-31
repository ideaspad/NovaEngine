#include "nova_types.hpp"

#include <stdio.h>

namespace {

const char* Text(const char* value) noexcept {
    return value ? value : "-";
}

} // namespace

int main() {
    namespace decl = nova::declarations;
    static_assert(decl::kVersion == 1);
    static_assert(decl::kFields[0].guid == 0xa001002003004005ULL);
    static_assert(decl::kFields[0].required && !decl::kFields[0].defaultText);
    static_assert((decl::kFields[0].permissions & decl::kUpdate) == 0);
    static_assert((decl::kFields[1].permissions & decl::kUpdate) != 0);
    printf("%u|%s\n", decl::kVersion, decl::kDigest);
    for (const decl::Field& field : decl::kFields) {
        printf("%016llx|%llu|%s|%s|%s|%s|%s|%s|%s|%s|%d|%d|%u\n", static_cast<unsigned long long>(field.guid),
               static_cast<unsigned long long>(field.id), field.typeName, field.name, field.member, field.type,
               field.unit, Text(field.defaultText), Text(field.minimumText), Text(field.maximumText), field.required,
               field.development, field.permissions);
    }
    return 0;
}
