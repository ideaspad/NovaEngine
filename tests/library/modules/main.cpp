#include <nova/modules.hpp>
#if NOVA_GAME
#include <nova/runtime.hpp>
#endif
#if NOVA_GLOW
#include "halo.hpp"
#include <string.h>
#endif
#include <stdio.h>

#define CHECK(expr)                                      \
    do {                                                 \
        if (!(expr)) {                                   \
            fprintf(stderr, "failure %d: %s\n", __LINE__, #expr); \
            return 1;                                    \
        }                                                \
    } while (false)

int main() {
    const nova::modules::Table types = nova::modules::SelectedTypes();
    CHECK(types.Find(0) == nullptr);
#if NOVA_GAME
    CHECK(types.target == nova::modules::Target::Game);
    nova::RuntimeConfig config{};
    nova::RuntimeToken token{};
    CHECK(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, token) == nova::Status::Ok);
    CHECK(nova::Start(token) == nova::Status::Ok);
#else
    CHECK(types.target == nova::modules::Target::Tool);
#endif

#if NOVA_GLOW
    CHECK(types.count == 1);
    const nova::modules::Type* type = types.Find(project::kHaloGuid);
    CHECK(type && strcmp(type->module, "Glow") == 0 && strcmp(type->name, "Halo") == 0);
    CHECK(types.Find(project::kHaloGuid + 1) == nullptr);
#if NOVA_GAME
    CHECK(!type->As<project::Importer>());
    const project::Factory* factory = type->As<project::Factory>();
    CHECK(factory);
    project::Halo halo{};
    CHECK(factory->create({}, halo) == 1 && !halo.alive);
    CHECK(factory->create({17}, halo) == 0 && halo.alive && !halo.dirty);
    CHECK(factory->setOpacity(halo, 1.5f) == 2 && halo.value.opacity == 1 && !halo.dirty);
    CHECK(factory->setOpacity(halo, 0.25f) == 0 && halo.dirty && halo.value.opacity == 0.25f);
    factory->destroy(halo);
    CHECK(!halo.alive && !halo.dirty && factory->setOpacity(halo, 1) != 0);
#else
    CHECK(!type->As<project::Factory>());
    const project::Importer* importer = type->As<project::Importer>();
    CHECK(importer);
    project::Definition cooked{};
    CHECK(importer->decode({}, cooked) == 1);
    CHECK(importer->decode({17}, cooked) == 0 && cooked.texture == 17 && cooked.opacity == 1);
    CHECK(importer->decode({18, 1.5f}, cooked) == 2 && cooked.texture == 17 && cooked.opacity == 1);
    CHECK(importer->decode({18, 0.25f}, cooked) == 0 && cooked.texture == 18 && cooked.opacity == 0.25f);
#endif
    printf("guid=%llx field=2 rejected=1.5 accepted=0.25\n", static_cast<unsigned long long>(type->guid));
#else
    CHECK(types.count == 0 && types.types == nullptr);
#endif

#if NOVA_GAME
    CHECK(nova::RequestStop(token) == nova::Status::Ok);
    CHECK(nova::Pump(token) == nova::Status::Ok);
    CHECK(nova::Release(token) == nova::Status::Ok);
#endif
    return 0;
}
