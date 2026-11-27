#pragma once
#include <string>

namespace scissors::spawned_npcs {
    // SCISSORS.esp's spawn grenades and NPC Spawner pistol (tools/build_spawners.py)
    // spawn NPCs that never start a fight; their marker script reads two consumer
    // numbers from actor values on the player: SpawnedNpcReaction (what the NPC
    // does once attacked: 0 fight back, 1 flee, 2 passive) in
    // SCISSORS_SpawnedNpcReaction, and SpawnerPistolNpc (the pistol's row of the
    // NPC table) in SCISSORS_SpawnerPistolNpc. This keeps both values current.
    void bind() noexcept;   // Data loaded.
    void update() noexcept; // Game thread, once per frame.
    // Adds one NPC Spawner 10mm (the vanilla 10mm with the spawner muzzle) to
    // the player's inventory; the text says what happened. Game's main thread:
    // SCISSORS' Mods Config button runs it.
    bool giveSpawnerPistol(std::string& message) noexcept;
}
