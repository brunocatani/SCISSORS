#pragma once

namespace scissors::passive_npcs {
    // Developer test mode (bDebugPassiveNpcs): NPCs never fight. It turns the
    // engine's AI detection and combat AI off (the console's tdetect and tcai)
    // and stops any combat that still starts, such as from a hit, with the
    // console's StopCombatAlarmOnActor. Off restores only what it turned off.
    bool install(); // Load time.
    void update(bool enabled) noexcept; // Game thread, once per frame.
}
