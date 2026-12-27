#include "halo.hpp"

namespace project {
namespace {

uint32_t Decode(const Definition& source, Definition& cooked) noexcept {
    const uint32_t field = Check(source);
    if (!field) {
        cooked = source;
    }
    return field;
}

} // namespace

constinit const Importer kHaloImporter{Decode};

} // namespace project
