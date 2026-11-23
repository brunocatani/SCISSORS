#pragma once

// Every part the engine dismembers reaches SCISSORS' stump and bleed: a
// gunshot's cripple sever or killing-blow decapitation, an explosion,
// Bloody Mess, Papyrus Actor.Dismember and SCISSORS' own blade severs alike.
// The stump jets (blood::severed); a living NPC who lost an arm or a leg
// bleeds out (bleed_outs::severed) and dies loud (death_voices::maimed).
//
// The engine dismembers one body part in 140E1AA80 once it has decided the
// part goes, by handing a job to its dismemberment queue (140293EB0) at
// 140E1B267; the hook reads that job after the queue took it. 140DEE180, which
// runs when an actor's 3D is set (1403F0090), queues its own jobs and is not seen.
//
// Thread model: the queue call runs on the thread that dismembers (the hit
// handling's, Papyrus', SCISSORS' frame thread); everything it calls takes
// its own lock.
namespace scissors::dismemberments {
    bool install();   // Load time; false leaves dismemberments without stumps or bleeds.
}
