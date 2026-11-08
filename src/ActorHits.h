#pragma once

// Every SCISSORS consumer of hits on actors hangs off one native call: the
// actor hit processing (140E526D0) calls the vanilla blood handler for each
// hit that carries health damage and is not a bash. SCISSORS takes that call:
// the vanilla handler runs first, then blood places its wounds and active
// ragdolls take shots, all on the thread that processes the hit.
namespace scissors::actor_hits {
    // Load time, before blood::install. False leaves the call native.
    bool install();
    bool installed() noexcept;
}
