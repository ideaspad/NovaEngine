#include "ai_probe.hpp"
#include <stdio.h>
int main() {
    if (nova::probe::Negotiate({1, 1}).GetError().code != nova::ErrorCode::UnsupportedPlatform) {
        return 1;
    }
    puts("SHIPPING disabled");
    return 0;
}
