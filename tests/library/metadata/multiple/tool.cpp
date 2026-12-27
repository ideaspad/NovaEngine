#include "provider.hpp"

#include <nova/modules.hpp>

#include <stdio.h>

int main() {
    using nova::metadata::Status;
    const nova::modules::Table table = nova::modules::SelectedTypes();
    const nova::modules::Type* glow = table.Find(nova::halo::kTypeGuid);
    const nova::modules::Type* mark = table.Find(nova::badge::kTypeGuid);
    if (table.target != nova::modules::Target::Tool || table.count != 2 || !glow || !mark
        || glow->As<nova::badge::Importer>() || mark->As<nova::halo::Importer>()) {
        return 1;
    }
    const nova::halo::Importer* halo = glow->As<nova::halo::Importer>();
    const nova::badge::Importer* badge = mark->As<nova::badge::Importer>();
    if (halo != &nova::halo::kHaloImporter || badge != &nova::badge::kBadgeImporter) {
        return 2;
    }
    const nova::halo::Input source[] = {
        {1, nova::halo::Kind::Texture, {17}},
        {2, nova::halo::Kind::Float32, {}, 0.25f}
    };
    nova::halo::Definition output{};
    const nova::badge::Input texture{1, nova::badge::Kind::Texture, {99}};
    nova::badge::Definition other{{91}};
    const nova::badge::Result missing = badge->decode(nova::badge::kContract, nullptr, 0, other);
    if (missing.status != Status::Invalid || missing.field != 1 || other.texture.guid != 91
        || badge->decode(nova::badge::kContract, &texture, 1, other).status != Status::Ok || other.texture.guid != 99
        || halo->decode(nova::halo::kContract, source, 2, output).status != Status::Ok
        || output.texture.guid != 17 || output.opacity != 0.25f) {
        return 3;
    }
    puts("tool: two importers, Halo 17 at 0.25 and Badge 99");
    return 0;
}
