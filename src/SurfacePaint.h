#pragma once

// Surface paint: blood, wounds and other marks SCISSORS writes into the
// scene's surfaces before lighting, so they are lit like the surface itself.
// SCISSORS owns it alone and publishes no interface for it.
//
// The pass runs inside the engine's deferred renderer, right after the
// G-buffer is complete and before decals and lighting read it: SCISSORS
// replaces the G-buffer end job's call slot (its std::function _Do_call), calls
// the engine's job first, then paints. Evidence:
// DOCS_STORAGE/SCISSORS/17-11-2026/FO4VR_Render_Hook_Research.md.
//
// Thread model: the hook runs on the engine's render submission thread with
// the renderer lock held, once per world frame. It reads only what the game
// thread publishes for it and never touches game objects.
namespace scissors::surface_paint {
    // Load time. Verifies every engine site the pass reads or replaces and
    // installs the hook; false leaves surface paint off.
    bool install() noexcept;
}
