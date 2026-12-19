// Compile-time & binary alignment verification between P07 (engine/asset/presentation_catalog.hpp)
// and P01 (engine/runtime_2d/presentation/contract/catalog.hpp).
// Note: engine/asset/ MUST NOT include engine/runtime_2d/; this test lives strictly in tests/presentation/P07/.

#include "catalog.hpp"
#include "presentation_catalog.hpp"

#include <stdio.h>

namespace {

namespace p07 = nova::asset;
namespace p01 = nova::presentation::contract;

// 1:1 CatalogKind enum value alignment
static_assert(static_cast<uint16_t>(p07::CatalogKind::Unknown) == static_cast<uint16_t>(p01::CatalogKind::Invalid));
static_assert(static_cast<uint16_t>(p07::CatalogKind::TextureNrg1) ==
              static_cast<uint16_t>(p01::CatalogKind::TextureNrg1));
static_assert(static_cast<uint16_t>(p07::CatalogKind::AtlasNat2) == static_cast<uint16_t>(p01::CatalogKind::AtlasNat2));
static_assert(static_cast<uint16_t>(p07::CatalogKind::SpriteMap) ==
              static_cast<uint16_t>(p01::CatalogKind::SpriteMapNsm1));
static_assert(static_cast<uint16_t>(p07::CatalogKind::PrefabTree) ==
              static_cast<uint16_t>(p01::CatalogKind::PrefabTreeNptr));
static_assert(static_cast<uint16_t>(p07::CatalogKind::Material) == static_cast<uint16_t>(p01::CatalogKind::Material));
static_assert(static_cast<uint16_t>(p07::CatalogKind::Effect) == static_cast<uint16_t>(p01::CatalogKind::EffectNef1));
static_assert(static_cast<uint16_t>(p07::CatalogKind::Mesh) == static_cast<uint16_t>(p01::CatalogKind::Mesh));
static_assert(static_cast<uint16_t>(p07::CatalogKind::Spine) == static_cast<uint16_t>(p01::CatalogKind::SpineSpn1));

// 1:1 NPAC v1 wire constants alignment
static_assert(p07::PresentationCatalog::kMajorVersion == p01::kNpacMajorVersion);
static_assert(p07::PresentationCatalog::kMinorVersion == p01::kNpacMinorVersion);
static_assert(p07::PresentationCatalog::kHeaderBytes == p01::kNpacHeaderBytes);
static_assert(p07::PresentationCatalog::kRecordBytes == p01::kNpacRecordBytes);

// 1:1 NBL1 envelope rule alignment across all valid kinds
static_assert(p07::CatalogKindUsesNbl1(p07::CatalogKind::TextureNrg1) ==
              p01::RequiresNbl1Envelope(p01::CatalogKind::TextureNrg1));
static_assert(p07::CatalogKindUsesNbl1(p07::CatalogKind::AtlasNat2) ==
              p01::RequiresNbl1Envelope(p01::CatalogKind::AtlasNat2));
static_assert(p07::CatalogKindUsesNbl1(p07::CatalogKind::SpriteMap) ==
              p01::RequiresNbl1Envelope(p01::CatalogKind::SpriteMapNsm1));
static_assert(p07::CatalogKindUsesNbl1(p07::CatalogKind::PrefabTree) ==
              p01::RequiresNbl1Envelope(p01::CatalogKind::PrefabTreeNptr));
static_assert(p07::CatalogKindUsesNbl1(p07::CatalogKind::Material) ==
              p01::RequiresNbl1Envelope(p01::CatalogKind::Material));
static_assert(p07::CatalogKindUsesNbl1(p07::CatalogKind::Effect) ==
              p01::RequiresNbl1Envelope(p01::CatalogKind::EffectNef1));
static_assert(p07::CatalogKindUsesNbl1(p07::CatalogKind::Mesh) == p01::RequiresNbl1Envelope(p01::CatalogKind::Mesh));
static_assert(p07::CatalogKindUsesNbl1(p07::CatalogKind::Spine) ==
              p01::RequiresNbl1Envelope(p01::CatalogKind::SpineSpn1));

// 1:1 Body version & header size alignment
static_assert(p07::SpriteMapView::kVersion == 1u);
static_assert(p07::SpriteMapView::kHeaderBytes == 64u);
static_assert(p07::SpriteMapView::kRowStride == 80u);
static_assert(p07::PrefabTreeView::kVersion == 1u);
static_assert(p07::PrefabTreeView::kHeaderBytes == 64u);
static_assert(p07::EffectBodyView::kVersion == 1u);
static_assert(p07::EffectBodyView::kHeaderBytes == 144u);
static_assert(p07::SpineManifestView::kVersion == 1u);
static_assert(p07::SpineManifestView::kHeaderBytes == 64u);

} // namespace

int main() {
    // Runtime GUID & Mix64 cross-check between P01 and P07
    const p01::AssetGUID p01Red = p01::AssetGUID::FromHiLo(2097152u, 0u);
    const p01::AssetGUID p01Green = p01::AssetGUID::FromHiLo(2097152u, 1u);
    const p07::AssetGUID p07Red = p07::MakeAssetGuid(2097152u, 0u);
    const p07::AssetGUID p07Green = p07::MakeAssetGuid(2097152u, 1u);
    if (p01Red.value != p07Red || p01Green.value != p07Green || p07Red == p07Green) {
        return 1;
    }

    const p07::Uuid128 p07Site3{0u, 3u};
    const p07::Uuid128 u7 = p07::DerivePrefabEntityUuid(7u, 41u, 0x0020000000000002ull, {&p07Site3, 1u}, {0u, 9u});
    const p01::EntityUUID p01Site3{0u, 3u};
    const p01::EntityUUID u1 =
        p01::DerivePrefabEntityUuid(7u, 41u, p01::AssetGUID{0x0020000000000002ull}, &p01Site3, 1u, p01::EntityUUID{0u, 9u});
    if (u7.high != u1.high || u7.low != u1.low) {
        return 2;
    }

    puts("NOVA_P07_P01_ALIGNMENT PASS");
    return 0;
}
