#pragma once

#include <nova/coreclr.hpp>

namespace nova::coreclr {

// Call on the bootstrap thread with an empty table, before creating a window.
// Resolve only the deployed game and app-local runtime relative to this EXE.
// On failure out remains empty. Successful delegates live until process exit.
[[nodiscard]] Result LoadGame(NovaLangGame& out) noexcept;

} // namespace nova::coreclr
