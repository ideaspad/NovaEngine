#include <nova/badge.hpp>
#include <nova/halo.hpp>
#include <nova/modules.hpp>

#include <stdio.h>

int main() {
    using nova::metadata::Status;
    const nova::modules::Table table = nova::modules::SelectedTypes();
    const nova::modules::Type* glow = table.Find(nova::halo::kTypeGuid);
    const nova::modules::Type* mark = table.Find(nova::badge::kTypeGuid);
    if (table.target != nova::modules::Target::Game || table.count != 2 || !glow || !mark
        || glow->As<nova::badge::Api>() || mark->As<nova::halo::Api>()) {
        return 1;
    }
    const nova::halo::Api* halo = nullptr;
    const nova::badge::Api* badge = nullptr;
    if (nova::halo::Bind(nova::halo::kContract, halo).status != Status::Ok || !halo
        || nova::badge::Bind(nova::badge::kContract, badge).status != Status::Ok || !badge
        || halo != glow->As<nova::halo::Api>() || badge != mark->As<nova::badge::Api>()) {
        return 2;
    }

    nova::badge::Definition copy{{91}};
    const nova::badge::Result invalid = badge->copy({}, copy);
    if (invalid.status != Status::Invalid || invalid.field != 1 || copy.texture.guid != 91
        || badge->copy({{99}}, copy).status != Status::Ok || copy.texture.guid != 99) {
        return 3;
    }

    nova::halo::Context* context = nullptr;
    if (halo->open(context).status != Status::Ok) {
        return 4;
    }
    nova::halo::Token token{};
    if (halo->create(*context, {{17}}, token).status != Status::Ok) {
        const nova::halo::Result closed = halo->close(context);
        return closed.status == Status::Ok ? 5 : 6;
    }
    nova::halo::Definition output{};
    const nova::halo::Result bad = halo->setOpacity(*context, token, 1.5f);
    const bool valid = bad.status == Status::Invalid && bad.field == 2
                       && halo->read(*context, token, output).status == Status::Ok && output.opacity == 1
                       && halo->setOpacity(*context, token, 0.25f).status == Status::Ok
                       && halo->commit(*context, token).status == Status::Ok
                       && halo->read(*context, token, output).status == Status::Ok && output.opacity == 0.25f
                       && output.texture.guid == 17;
    const nova::halo::Result destroyed = halo->destroy(*context, token);
    const nova::halo::Result closed = halo->close(context);
    if (!valid || destroyed.status != Status::Ok || closed.status != Status::Ok) {
        return 7;
    }
    puts("game: two factories, Halo 17 at 0.25 and Badge 99");
    return 0;
}
