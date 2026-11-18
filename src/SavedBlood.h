#pragma once

// Blood that lasts across a save and a restart: SCISSORS' co-save records
// (unique ID 'SCIS'), body paint ('BPNT', surface_paint) and world stains
// ('WPNT', world_paint), each with its own version. F4SE calls the callbacks
// on the game thread while it saves, reverts and loads a game; a load stages
// what it reads, and the paint adopts it after the session's clear.
namespace scissors::saved_blood {
    // Plugin load. False when F4SE offers no serialization: blood then lasts only the session.
    bool install() noexcept;
}
