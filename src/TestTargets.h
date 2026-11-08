#pragma once

namespace scissors::test_targets {
    // Developer test mode (bDebugInvincibleNpcs): hits on NPCs keep their wounds,
    // blood and hit events but deal no health or limb damage, never stagger and
    // never push the NPC. Hooks only calls inside the actor hit processing
    // (140E526D0); every other damage source is untouched.
    bool install(); // Load time, before any hit.
    void enable(bool) noexcept; // Any thread; read by hit processing.
}
