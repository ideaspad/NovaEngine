// Build with C++20 and link the imported Nova::Halo target.
#include <nova/halo.hpp>

#include <stdio.h>

int main() {
    using namespace nova::halo;
    const Api* api = nullptr;
    if (Bind(kContract, api).status != Status::Ok) {
        return 1;
    }
    Context* context = nullptr;
    if (api->open(context).status != Status::Ok) {
        return 2;
    }
    Token token{};
    const Definition setup{{17, 7}};
    if (api->create(*context, setup, token).status != Status::Ok) {
        const Result closed = api->close(context);
        return closed.status == Status::Ok ? 3 : 4;
    }
    Definition current{};
    const Result rejected = api->setOpacity(*context, token, 1.5f);
    const bool ok = rejected.status == Status::Invalid && rejected.field == 2 &&
                    api->read(*context, token, current).status == Status::Ok && current.opacity == 1.0f &&
                    api->setOpacity(*context, token, 0.25f).status == Status::Ok &&
                    api->commit(*context, token).status == Status::Ok &&
                    api->read(*context, token, current).status == Status::Ok && current.opacity == 0.25f &&
                    current.texture.guid == 17 && current.texture.hasLocalId == 1 && current.texture.localId == 7;
    const Result destroyed = api->destroy(*context, token);
    const Result closed = api->close(context);
    if (!ok || destroyed.status != Status::Ok || closed.status != Status::Ok) {
        return 5;
    }
    printf("Halo texture=%llu localId=%llu field=2 rejected=1.5 accepted=%.2f\n",
           static_cast<unsigned long long>(current.texture.guid), static_cast<unsigned long long>(current.texture.localId),
           static_cast<double>(current.opacity));
    return 0;
}
