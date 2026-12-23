#include <cstdio>
#include "spine_reference_fixture.hpp"

int main(int argc, char** argv) {
    if (argc != 2)
        return 2;
    uint8_t buffer[4096]{};
    const auto fixture = nova::spine::BuildCanonicalSpine42Spn1({buffer, sizeof(buffer)});
    if (fixture.IsErr())
        return 1;
    FILE* output = nullptr;
    if (fopen_s(&output, argv[1], "wb") != 0 || !output)
        return 1;
    const size_t written = std::fwrite(buffer, 1u, fixture.Value(), output);
    return std::fclose(output) == 0 && written == fixture.Value() ? 0 : 1;
}
