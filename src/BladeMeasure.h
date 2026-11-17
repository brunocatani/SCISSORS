#pragma once
#include "BladePolicy.h"
#include "Services.h"

// A melee weapon SCISSORS has no blade profile for (mod knives, spears,
// swords) is measured from ROCK's collision sources of it, so a pointed blade
// stabs, penetrates and severs like a profiled one. Only ROCK's bounds and
// support points are read. A source is a blade when its long axis runs at
// least kShortestBlade past the grip and its far end is a point: the support
// point along the blade tilted kPointProbeDegrees toward either edge stays
// within kPointLateral of the tip, as only an end narrower than the probe's
// angle keeps it (a rounded or square end slides it to its corners). Of
// several, the one reaching farthest past the grip is the blade.
//
// The measured frame follows the profiles' convention (+Y to the tip, X
// across the edges, Z through the flats), so every blade test reads it like
// a profiled source: composed onto the source's own transform, with its
// bounds starting a hand's clearance past the grip.
//
// Thread: the slot's weapon update, as getSourceGeometry requires.
namespace scissors::blade {
    inline constexpr float kShortestBlade=4.0f;        // game units past the grip
    inline constexpr float kSwordLength=20.0f;         // longer blades take a sword's rules
    inline constexpr float kPointProbeDegrees=50.0f;
    inline constexpr float kPointLateral=0.25f;        // game units
    struct Measured {
        std::uint32_t source{ni::kInvalidBody};
        Family family{Family::None};
        RE::NiTransform bladeInSource{};               // rows: edge, tip and flat axes in source space
        RE::NiPoint3 minimum{},maximum{};              // blade frame bounds, from past the grip
        RE::NiPoint3 tipSource{},tipAxisSource{};
        float length{};                                // game units past the grip
    };
    bool measure(Services& api,std::uint32_t slot,const ni::WeaponFrame& frame,Measured& result);
}
