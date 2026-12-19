#pragma once

// P01 Presentation Common Protocol - Umbrella Header.
//
// Includes all frozen presentation value contracts:
//   - primitives.hpp : checked bounds/math, LE wire I/O, Mix64, FNV-1a, SHA-256, UTF-8
//   - identity.hpp   : AssetGUID, AssetKey, EntityUUID, WorldKey, handles, time/substeps, FactKey
//   - tickets.hpp    : ContractError, FirstError/FirstErrorLatch, AsyncTicket, CommandReceipt
//   - catalog.hpp    : NPAC v1, NBL1, NPTR v1, NAT2, NSM1 v1, NEF1 v1, SPN1 enums & validators
//   - commands.hpp   : unified command table, batch limits (1024/256/64/2048), wire codec & writer
//
// Zero STL containers/strings/algorithms (ADR-0012). Standalone C++20.

#include "primitives.hpp"
#include "identity.hpp"
#include "tickets.hpp"
#include "catalog.hpp"
#include "commands.hpp"

namespace nova::presentation::contract {

// Cross-header frozen layout invariants verified at compile time.
static_assert(sizeof(AssetGUID) == 8u);
static_assert(sizeof(AssetKey) == 16u);
static_assert(sizeof(EntityUUID) == 16u);
static_assert(sizeof(WorldKey) == 8u);
static_assert(sizeof(EntityHandle) == 8u);
static_assert(sizeof(EntityRef) == 16u);
static_assert(sizeof(ComponentRef) == 32u);
static_assert(sizeof(PresentationHandle) == 32u);
static_assert(sizeof(FactKey) == 48u);
static_assert(sizeof(FirstError) == 40u);
static_assert(sizeof(AsyncTicket) == 64u);
static_assert(sizeof(CommandReceipt) == 88u);
static_assert(sizeof(NpacHeader) == 32u);
static_assert(sizeof(NpacRecord) == 80u);
static_assert(sizeof(NptrHeader) == 64u);
static_assert(sizeof(NptrNode) == 64u);
static_assert(sizeof(NptrComponent) == 40u);
static_assert(sizeof(NptrField) == 24u);
static_assert(sizeof(NptrRef) == 32u);
static_assert(sizeof(Nat2Header) == 20u);
static_assert(sizeof(Nsm1Header) == 64u);
static_assert(sizeof(Nef1Header) == 144u);
static_assert(sizeof(CommandBatchHeader) == 80u);
static_assert(sizeof(CommandRecordHeader) == 40u);
static_assert(sizeof(ParamSliceHeader) == 20u);

static_assert(kMaxSceneOpsPerStep == 1024u);
static_assert(kMaxUiOpsPerStep == 256u);
static_assert(kMaxVfxOpsPerStep == 64u);
static_assert(kMaxTotalOpsPerBatch == 2048u);

} // namespace nova::presentation::contract
