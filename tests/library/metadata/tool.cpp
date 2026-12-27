#include "provider.hpp"

#include <nova/modules.hpp>

#include <math.h>
#include <stdio.h>

#define REQUIRE(...) do { if (!(__VA_ARGS__)) { printf("failed at line %d\n", __LINE__); return 1; } } while (false)

int main() {
    using namespace nova::halo;
    const nova::modules::Table table = nova::modules::SelectedTypes();
    REQUIRE(table.target == nova::modules::Target::Tool && table.count == 1);
    const nova::modules::Type* type = table.Find(kTypeGuid);
    REQUIRE(type && !type->As<Api>());
    const Importer* tool = type->As<Importer>();
    REQUIRE(tool && tool == &kHaloImporter);
    Texture reference{17};
    REQUIRE(ParseLocalId(nullptr, 0, reference).status == Status::Ok && !reference.hasLocalId);
    REQUIRE(ParseLocalId("0", 1, reference).status == Status::Ok && reference.hasLocalId && !reference.localId);
    REQUIRE(ParseLocalId("18446744073709551615", 20, reference).status == Status::Ok);
    REQUIRE(reference.localId == UINT64_MAX);
    REQUIRE(ParseLocalId("18446744073709551616", 20, reference).field == 1);
    REQUIRE(ParseLocalId("01", 2, reference).field == 1 && reference.localId == UINT64_MAX);
    REQUIRE(ParseLocalId("7", 1, reference).status == Status::Ok && reference.localId == 7);

    Definition output{{91}, 0.5f};
    Input data[] = {{1, Kind::Texture, reference}, {2, Kind::Float32, {}, 1.5f}};
    Contract bad = kContract;
    bad.digest[31] ^= 1;
    REQUIRE(tool->decode(bad, nullptr, 2, output).mismatch == Mismatch::Digest);
    REQUIRE(tool->decode(kContract, nullptr, 0, output).field == 1 && output.texture.guid == 91);
    REQUIRE(tool->decode(kContract, data, 1, output).status == Status::Ok && output.opacity == 1.0f);
    REQUIRE(output.texture.guid == 17 && output.texture.hasLocalId && output.texture.localId == 7);
    const float invalid[] = {1.5f, NAN, INFINITY, -INFINITY, -0.01f, 1.00000012f};
    for (const float value : invalid) {
        data[1].scalar = value;
        const Result error = tool->decode(kContract, data, 2, output);
        REQUIRE(error.status == Status::Invalid && error.field == 2 && output.opacity == 1.0f);
    }
    data[1] = {3, Kind::UInt32};
    REQUIRE(tool->decode(kContract, data, 2, output).status == Status::Denied);
    data[1] = data[0];
    REQUIRE(tool->decode(kContract, data, 2, output).field == 1);
    data[1] = {2, Kind::Texture};
    REQUIRE(tool->decode(kContract, data, 2, output).field == 2);
    data[1] = {2, Kind::Float32, {}, 0.25f};
    REQUIRE(tool->decode(kContract, data, 2, output).status == Status::Ok && output.opacity == 0.25f);
    printf("tool guid=a001002003004005 field=2 rejected=1.5 accepted=0.25 local_id=7\n");
    return 0;
}
