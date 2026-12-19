#include "sprite_types.hpp"
#include "sprite_map_format.hpp"
#include "sprite_binding_cache.hpp"
#include "sprite_geometry.hpp"
#include "sprite_extractor.hpp"

#include <cstdio>

int main() {
    using namespace nova::presentation::sprites;
    const SpriteImageRef ref = SpriteImageRef::MakeSprite(UINT64_C(0x0020000000000001));
    if (ValidateSpriteImageRef(ref).IsErr()) {
        return 1;
    }
    std::printf("PASS: P14 public header purity probe\n");
    return 0;
}
