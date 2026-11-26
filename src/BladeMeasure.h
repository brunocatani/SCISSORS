#pragma once
#include "BladePolicy.h"
#include "Services.h"

// A melee weapon SCISSORS has no blade profile for (mod knives, spears,
// swords, and a mod's replacement blade on a profiled family) is measured
// from ROCK's collision sources of it. Only ROCK's bounds and support points
// are read. The weapon is edged by the game's own data (native_melee's Blade
// owner), so its blade is the source whose long axis reaches farthest past
// the grip, at least kShortestBlade: it slashes and severs whatever its end
// looks like. Whether it also stabs is its point, judged against the blade's
// own width, never an absolute size (a window of a quarter unit passed only
// needles, and a real sword tip, a few units of taper to a small flat, lost
// its whole blade). The support point along the blade tilted
// kPointProbeDegrees toward each edge slides off the tip to the corner where
// the end stops narrowing. The end is a point when the two corners span at
// most kPointShare of the blade's width (a square end spans all of it, a
// round one most of it), or when each corner lies at least as far back along
// the blade as it lies to the side (a taper of 45 degrees or less a side,
// however wide the blade). A blade with no point slashes and severs but
// never pierces or penetrates. Of two sources reaching equally far, the
// pointed one is the blade.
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
    inline constexpr float kPointShare=0.75f;          // of the blade's width, between the two probed corners
    inline constexpr float kPointPreference=1.0f;      // game units of reach a pointed source may fall short by
    struct Measured {
        std::uint32_t source{ni::kInvalidBody};
        Family family{Family::None};
        bool pointed{};                                // its end is a point: it stabs and penetrates
        RE::NiTransform bladeInSource{};               // rows: edge, tip and flat axes in source space
        RE::NiPoint3 minimum{},maximum{};              // blade frame bounds, from past the grip
        RE::NiPoint3 tipSource{},tipAxisSource{};
        float length{};                                // game units past the grip
    };
    bool measure(Services& api,std::uint32_t slot,const ni::WeaponFrame& frame,Measured& result);
}
