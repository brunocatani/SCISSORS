#pragma once

namespace scissors::spawned_npcs {
    // The SCISSORS Spawn Grenades addon (SCISSORS_SpawnGrenades.esp) spawns
    // NPCs that never start a fight. What one does once attacked is the
    // consumer number SpawnedNpcReaction (0 fight back, 1 flee, 2 passive);
    // SCISSORS keeps it in the addon's actor value SCISSORS_SpawnedNpcReaction
    // on the player, which the addon's spawn script reads each time its NPC
    // enters combat. Without the addon this does nothing.
    void bind() noexcept;   // Data loaded.
    void update() noexcept; // Game thread, once per frame.
}
