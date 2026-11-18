#pragma once
#include <RE/NetImmerse/NiPoint.h>

namespace RE { class Actor; class HitData; }

// The game's own gore, where SCISSORS' blood takes its place.
//
// No engine dismemberment for a hit that is not an explosion: the hit
// handling (140E526D0) calls the dismemberment (140DEE700) at 140E5380B (a
// crippled limb that severs), 140E538D1 (one that explodes) and 140E53929 (a
// killing blow), and the dismemberment decides there whether the part is cut
// or blown off (the part's chances, critical hits, Bloody Mess). With blood on,
// those calls are skipped unless the hit (HitData +0xC4 bit 20) is an
// explosion: a gunshot opens a crater instead of taking the whole part, and
// Bloody Mess has nothing left to do. SCISSORS' own severs (the Papyrus
// Dismember path) and explosions keep the engine's.
//
// The burst: the game's limb and head explosion effect
// (Effects\GoreExplosionLimbRed01.nif, the model of GoreHeadExplosionRed,
// 00054A73) played at a crater through the impact effect spawner (140722870),
// as the blood handler plays its impact models: the effect only, no
// explosion, force or damage.
//
// Thread model: the dismember sites run on the hit handling's thread, which
// HitScope marks for the hit it handles; burst runs on the game thread.
namespace scissors::vanilla_gore {
    bool install();             // Load time; false leaves the engine's dismemberment and no burst.
    void enable(bool value) noexcept;
    // Death voices' wrapper round the hit handling: the hit handled on this thread.
    struct HitScope {
        explicit HitScope(const RE::HitData* hit) noexcept;
        ~HitScope();
        HitScope(const HitScope&)=delete;HitScope& operator=(const HitScope&)=delete;
        const RE::HitData* previous{};
    };
    // Game thread. The gore burst at a point on him, facing out along outward.
    void burst(RE::Actor& actor,const RE::NiPoint3& point,const RE::NiPoint3& outward) noexcept;
}
