#pragma once
#include <RE/NetImmerse/NiPoint.h>
#include <array>
#include <cstddef>
#include <cstdint>

namespace RE { class Actor; class NiAVObject; }
namespace F4SE { class SerializationInterface; }

// Surface paint: blood, wounds and other marks SCISSORS writes into the
// scene's surfaces before lighting, so they are lit like the surface itself.
// SCISSORS owns it alone and publishes no interface for it.
//
// The pass runs inside the engine's deferred renderer, right after the
// G-buffer is complete and before decals and lighting read it: SCISSORS
// replaces the G-buffer end job's call slot (its std::function _Do_call), calls
// the engine's job first, then paints. Evidence:
// DOCS_STORAGE/SCISSORS/17-11-2026/FO4VR_Render_Hook_Research.md.
//
// Bodies: each painted skinned shape is drawn again with SCISSORS' shaders,
// skinned from the shape's own bone palette exactly as the engine's skinned
// vertex shader does it (both eyes in one instanced draw), and its stains are
// evaluated per pixel in the shape's bind space, so they stay on the skin
// however he moves. Only the albedo is written for now. Items (the player's
// weapon) are rigid shapes drawn after the bodies from their world transform
// (below).
//
// Thread model: soak, publish, clearSession and every item call run on the
// game thread. The hook runs on the engine's render submission thread with
// the renderer lock held, once per world frame, while the game thread waits
// for the queue; it reads only the snapshot publish made for that frame, and
// a rigid shape's world transform as the engine's own draw of it does.
// Paint outlives its shape: when a painted shape leaves the scene (his 3D
// rebuilt as he gets up, changes clothes or his cell reloads) its marks and
// holes are kept by actor, shape name and triangle count, and go back onto
// that shape when it is in the scene again (restore). They are in its bind
// space, so they land where they were. The co-save carries them (save, load).
namespace scissors::surface_paint {
    // Load time. Verifies every engine site the pass reads or replaces and
    // installs the hook; false leaves surface paint off.
    bool install() noexcept;
    // Any thread after load: the pass is installed, so the wounds, bruises
    // and soaks laid below are drawn. Set once at load, before any hit.
    bool installed() noexcept;
    // kGameDataReady, main thread. Loads the game's own flesh textures (the
    // human meat cap and collar texture sets of Fallout4.esm) that line wound
    // cavities; without them the cavities keep flat colours.
    void loadFlesh() noexcept;
    // Game thread. Blood soaks into the skin around point (world), radius in
    // game units, strength 0..1, on every body shape of the actor it reaches,
    // and outward into the hair over it: on each hair shape the skin's
    // outward normal there crosses, from its innermost layer to its outermost.
    void soak(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept;
    // Game thread. A blow's bruise under the skin around point, as soak lays
    // blood (a red flush that spreads and darkens to blue-purple over minutes,
    // never wet), only on bare skin (decals::Surfaces::BareSkin), never on
    // clothing, armour or hair. bruiseAlong lays one capsule from `from` to
    // `to` (world, on the skin) on every bare-skin shape both ends reach.
    void bruise(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept;
    void bruiseAlong(RE::Actor& actor,const RE::NiPoint3& from,const RE::NiPoint3& to,float radius,float strength) noexcept;
    // Game thread. The trauma halo round an opening (a shot, a stab, a cut),
    // laid as a bruise is, on bare skin only: inflamed skin, red at once and
    // a dusky red within minutes, never a bruise's blue-purple, never wet.
    void flush(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept;
    void flushAlong(RE::Actor& actor,const RE::NiPoint3& from,const RE::NiPoint3& to,float radius,float strength) noexcept;
    // Game thread. Fine blood droplets round a shot wound on every surface
    // within radius (skin, clothing and hair alike), densest at point and
    // thinning to none at radius; strength 0..1 is how many there are.
    void speckle(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept;
    // Game thread. Burns (a fourth mark kind, heat, never blood: not wet, not
    // aged as blood, no blood cover) on every surface within radius, skin and
    // hair alike: on bare skin a red, blistered flush that darkens over minutes
    // round a char core that grows with strength (none under 0.5) and stays;
    // on cloth a brown singe round the char; on hard armour soot; on hair a
    // singe. burn lays one per shape (an energy wound's burn ring);
    // flameBurn builds the burn a flame stream lays: a hit within reach of a
    // burn the shape has feeds it (strength, radius, and its capsule stretched
    // toward the hit) instead of laying a new mark, and a shape takes at most
    // four new burns in one burst (its flame hits less than 1.5 s apart),
    // every hit past them feeding the nearest.
    // singeHair: the burn along a beam's line through the hair before it
    // reaches the skin, as throughHair soaks it.
    struct Burned {std::uint32_t laid{},fed{};};
    void burn(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept;
    Burned flameBurn(RE::Actor& actor,const RE::NiPoint3& point,float radius,float strength) noexcept;
    void singeHair(RE::Actor& actor,const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,float radius,float strength) noexcept;
    // Game thread. One mark on a shape: a capsule from `from` to `to` in the
    // shape's bind space (decals::PosedShape::bind). A shape keeps its last 1024
    // marks. The handle lets the caller move the mark's end while it is the
    // same mark; once replaced, extend does nothing.
    struct Mark {std::uint32_t slot{},index{},generation{};};
    // What made an opening, which decides the damaged skin round it: its
    // torn lip at the edge and the band past it (kHoleShader).
    // BulletEntry: a tight abrasion collar, nearly black at the edge.
    // BulletExit, Crater: everted and torn, a wide irregular raw red lip.
    // Slit (a stab, a cut's link): a thin wet dark-red lip, almost no band.
    // Split (a blunt blow's split): bruised, swollen-looking red-purple edges.
    // LaserBurn, PlasmaBurn (energy weapons; a plasma blast is a wide, shallow
    // PlasmaBurn): cauterised, a dry charred lip and a seared band, walls of
    // char and cooked flesh, never the game's raw meat, never wet; plasma's lip
    // melted to a glaze with a faint green residue. On cloth a scorched hole,
    // on hard armour a soot ring round a shallow pit.
    enum class HoleProfile : std::uint32_t {BulletEntry,BulletExit,Crater,Slit,Split,LaserBurn,PlasmaBurn};
    // Game thread. A wound's opening on the skin nearest point (world): a
    // cavity along `into` (world, into the body), elliptical with
    // radiusAcross along `across` and radiusSide perpendicular to it,
    // narrowing toward depth (game units); ragged: how far its edge wanders,
    // in radii (0.25 a clean puncture, more for a torn exit). The profile
    // shapes its surround, whose width paint takes from the profile and the
    // radii in game units. A shape keeps its last 256.
    void hole(RE::Actor& actor,const RE::NiPoint3& point,const RE::NiPoint3& into,const RE::NiPoint3& across,float radiusAcross,float radiusSide,float depth,float ragged,HoleProfile profile) noexcept;
    Mark mark(RE::Actor& actor,RE::NiAVObject* shape,const RE::NiPoint3& from,const RE::NiPoint3& to,float radius,float strength) noexcept;
    void extend(const Mark& handle,const RE::NiPoint3& to,float strength) noexcept;
    // Game thread. A run's trail carried onto the hair over the skin at `to`
    // (world), outward the skin's outward normal there: on each hair shape the
    // normal crosses (decals::crossHair), at that shape's outermost crossing,
    // its visible top, or else on an overlay within reach of the skin point.
    // `open` holds the trail's mark on each shape: one still on its shape is
    // extended, any other shape takes a new mark from `from`; shapes no longer
    // over the run drop out. Empty where no hair lies.
    inline constexpr std::size_t kHairLayers=4;
    using HairTrail=std::array<Mark,kHairLayers>;
    void hairTrail(RE::Actor& actor,HairTrail& open,const RE::NiPoint3& from,const RE::NiPoint3& to,const RE::NiPoint3& outward,float radius,float strength) noexcept;
    // What blood does on a shape, decided once when the shape takes a paint
    // slot (and again from the live shape when kept paint goes back on it),
    // from what the actor wears, never from saved data:
    // Skin: bare skin (decals::bareSkin), hair, and the actor's own skin
    //   (a creature's or a super mutant's body: no worn item holds it); a
    //   tight soak, runs flow freely.
    // Absorbent: worn clothing and outfits, the default; blood wicks out
    //   into a wider, darker, matte patch that grows for half a minute, and
    //   runs soak in short.
    // Hard: worn armour plates (an item in a [A] torso, arm or leg slot,
    //   41-45, that does not also take the body slot 33, which full-body
    //   outfits that block armour take), power armour and its frame
    //   (ArmorTypePower) and the combat, metal and synth helmets; no patch,
    //   only a small sharp splash, and runs bead and flow fast and thin.
    enum class SurfaceClass : std::uint8_t {Skin,Absorbent,Hard};
    // Game thread: the class of a shape of the actor (its paint slot's, or classified now).
    SurfaceClass surfaceOf(RE::Actor& actor,RE::NiAVObject* shape) noexcept;
    // Power armour is metal over the wearer, never his skin: an opening laid
    // on a shape of a worn piece or frame (ArmorTypePower) is drawn as damage
    // to the plate, whatever its profile: a bullet's a shallow pit and a
    // blade's a scratch of bare gouged steel in a ring of chipped paint, with
    // no flesh, no blood ageing and no wet look (an energy wound keeps hard
    // armour's soot and pit). Blood that lands there from elsewhere lies as
    // on any hard surface.
    // plating: the skin nearest point (world) within reach is such a shape,
    // so what struck there struck metal and nothing there bleeds. False for
    // an actor wearing no power armour, without any skin search. Hit thread
    // or game thread (decals::bindPoints' threads); reads only the actor's
    // biped data and the posed skin.
    bool plating(RE::Actor& actor,const RE::NiPoint3& point,float reach) noexcept;
    // Game thread. A stroke's line through the actor's hair before it reaches
    // the skin (or past an exit): on each hair shape it crosses within
    // `length` of start, a matted soak from its first crossing to its last
    // (radius as the wound's soak takes, strength 0..1), and where
    // speckleRadius is above zero a shot's speckle at the first crossing.
    void throughHair(RE::Actor& actor,const RE::NiPoint3& start,const RE::NiPoint3& direction,float length,float radius,float strength,float speckleRadius,float speckleStrength) noexcept;
    // ---- Paint on items: the player's weapon (weapon_blood) ----
    // A weapon item's paint is owned by its native item identity, the key
    // ROCK's loose item state, PAPER and DIAMOND share: its weapon form plus
    // the inventory owner and ExtraUniqueID, or the dropped reference and 0.
    // Its shapes are rigid (no skin instance) and painted right after the
    // engine's own draw of each, with that draw's world rows; its marks lie
    // in each shape's own vertex frame, so they move
    // with it and go back onto the same NIF's shapes in any 3D of that item
    // (the held first-person model, the dropped reference's), matched by
    // shape name and triangle count, as body paint is.
    // Slots: the player's paint (items and his own body) holds at most
    // kPlayerSlots of the 64; an NPC shape never evicts it, and it never
    // evicts an NPC's while it is under that share, so a fight's bodies
    // cannot strip the weapon and the weapon cannot starve them.
    struct ItemKey {
        std::uint32_t weapon{},owner{},unique{};
        bool operator==(const ItemKey&) const = default;
        [[nodiscard]] bool valid() const noexcept {return weapon&&owner;}
    };
    inline constexpr std::size_t kPlayerSlots=16;
    // Game thread: the item the player holds in a ROCK weapon slot (0 the
    // primary, 1 the second) and its first-person 3D (that slot's equipment
    // node), or an invalid key and null. Kept paint of that key goes back
    // onto it (restore).
    inline constexpr std::uint32_t kHeldSlots=2;
    void heldItem(std::uint32_t slot,const ItemKey& key,RE::NiAVObject* root) noexcept;
    // Game thread. Blood on every rigid shape under root (the item's 3D)
    // within radius of the segment from `from` to `to`, all in root's own
    // frame (the held weapon's: ROCK's weapon space): one mark per shape in
    // its own frame, carried there through the local transforms between root
    // and the shape.
    // coat: a coat (mark kind 4), round at `from`, cut off in a clean line at
    // `to` and heavier toward `from`, as blood on a blade from its tip to
    // where the skin stopped it; otherwise blood as a soak lies. age: how old
    // the blood already is, in seconds. Returns the marks laid.
    std::size_t coatItem(const ItemKey& key,RE::NiAVObject* root,const RE::NiPoint3& from,const RE::NiPoint3& to,float radius,float strength,bool coat,float age=0.0f) noexcept;
    // Game thread: the item's identity changed (a drop, a pickup, a move
    // between containers); its paint, live and kept, follows. A zero owner is
    // the item's end: its paint goes.
    void rekeyItem(const ItemKey& from,const ItemKey& to) noexcept;
    // Game thread: kept paint exists for this key (live or archived).
    bool itemPainted(const ItemKey& key) noexcept;
    // Game thread: every item's paint and the paint on the player's own
    // shapes goes, live, kept and staged (WeaponAndHandBlood off).
    void clearPlayerPaint() noexcept;
    // Game thread: the keys of this weapon's paint left on a dropped
    // reference ({weapon, reference, 0}), live or archived, up to capacity;
    // returns how many there are.
    std::size_t droppedItems(std::uint32_t weapon,ItemKey* out,std::size_t capacity) noexcept;
    // Game thread. How much fresh blood lies on the actor's skin within reach
    // of point (world), 0..1: the strongest blood mark (soak, run, speckle)
    // still wet by kBloodAgeing's fresh time, or open wound younger than its
    // crust time, on the shapes whose skin lies nearest point.
    float wetBloodAt(RE::Actor& actor,const RE::NiPoint3& point,float reach) noexcept;
    // Game thread. Blood on the player's own skinned shapes (bare hands,
    // gloves, sleeves; never hair) whose skin lies within reach of point
    // (world): a soak of radius at the skin point nearest point on each, as
    // soak lays it. Returns the marks laid, counted for the report.
    std::size_t handSoak(RE::Actor& player,const RE::NiPoint3& point,float reach,float radius,float strength) noexcept;
    // Co-save record WBLD: item paint, the weapon form and the owner as saved forms.
    void saveItems(const F4SE::SerializationInterface& io) noexcept;
    void loadItems(const F4SE::SerializationInterface& io,std::uint32_t version,std::uint32_t length) noexcept;
    // Game thread: marks weapon_blood laid, for the 5 s SURFACE_PAINT report.
    void countWeaponMarks(std::uint32_t marks) noexcept;
    // Game thread, every frame: what the next world render paints.
    void publish() noexcept;
    // Game thread, first frame after a save load or new game.
    void clearSession() noexcept;
    // Game thread, each update before publish: kept paint back onto shapes in the scene again.
    void restore() noexcept;
    // Co-save (game thread): every shape's paint, ages in seconds; load stages
    // it (record version and length), and the next restore after the session's clear adopts it.
    void save(const F4SE::SerializationInterface& io) noexcept;
    void load(const F4SE::SerializationInterface& io,std::uint32_t version,std::uint32_t length) noexcept;
    void revert() noexcept;

    // How blood ages, the one HLSL definition every blood surface compiles in
    // ahead of its own shader (body marks, wound openings and hair here, world
    // stains and pools in world_paint): fresh (bright arterial red, wet and
    // glossy), clotting (darker, deeper red, the gloss going dull) and a dried
    // crust (matte; each surface's own colours, darker where it was thick and
    // rustier where thin). Thin blood dries sooner: each stage boundary
    // moves from its thin time to its thick time with thickness (0 a smear,
    // a soak's edge, a speckle; 1 a full soak; a pool's middle goes past 1).
    // A pure function of age and thickness: blood saved before keeps only its
    // age and shows the stage that age gives. The stage is one number, 0
    // fresh, 1 a set clot, 2 crust, so marks can keep the freshest at a pixel.
    // Cracks, on world stains and pools only (a cracked crust on skin read as
    // a burn): a thick crust's value noise near its mid level (crackOf, n
    // in 0..1 from a noise of the surface's own position, never of time), a
    // meandering network of lines where the crust has flaked; faded out
    // before a pixel spans a crack cell, so they never shimmer.
    //
    // The blood's colour is one palette too (kBlood*), the albedo blood has
    // by stage and thickness, linear: every surface takes its reds from it, so
    // a pool, the stains round it, the blood on a body and in his hair and
    // the blood in a wound are one red, lighter where it lies thin and darker
    // where thick, and never a shade of their own. World blood replaces the
    // surface's albedo with bloodColour. Body marks multiply the albedo
    // instead, so their tints are the thin colours over kBloodSkinAlbedo, the
    // skin they are judged on: there they give the palette's colour, and
    // hair strands take that product as their albedo. Colours kept per
    // surface drift apart: the stain art's own red is 0.04 linear, nearly
    // black once lit, which lay beside a pool of 0.10 and blood of 0.25, and
    // more orange, on skin and hair. The one exception is a thick crust on a body
    // (kBloodCrustOnSkin), lighter than a thick crust on the ground: as dark
    // as that, dried blood on skin read as a burn. A wound's tissue (torn
    // skin, fat, muscle, a bruised lip) is flesh and keeps its own colours.
    inline constexpr char kBloodAgeing[]=R"(
static const float3 kBloodFreshThin = float3(0.180, 0.0108, 0.0081), kBloodFreshThick = float3(0.120, 0.0072, 0.0054);
static const float3 kBloodClotThin = float3(0.095, 0.0071, 0.0050), kBloodClotThick = float3(0.065, 0.0049, 0.0034);
static const float3 kBloodCrustThin = float3(0.130, 0.0260, 0.0156), kBloodCrustThick = float3(0.050, 0.0080, 0.0050);
static const float3 kBloodCrustOnSkin = float3(0.096, 0.0153, 0.0099);
static const float3 kBloodSkinAlbedo = float3(0.6, 0.45, 0.38);
static const float2 kFreshUntil = float2(30.0, 75.0);   // thin, thick: seconds bright and wet
static const float2 kCrustBy = float2(180.0, 480.0);    // thin, thick: seconds to a full crust
static const float kClotShare = 0.35;   // the clot has set this share of the way from fresh to crust
static const float kClotSheen = 0.3;    // the wet look a set clot keeps, gone by the crust
static const float kCrackScale = 2.5;   // crack cells per game unit (about 6 mm)
static const float kCrackWidth = 0.035; // a crack's half width in noise level
static const float kFlake = 0.55;       // how much of the crust a crack line has lost
struct BloodAge { float clot, crust, wet; };
// Per mark only the two linear ramps (one divide); ageOf eases them once per pixel.
float bloodStage(float age, float thickness) {
    float fresh = lerp(kFreshUntil.x, kFreshUntil.y, thickness);
    float t = (age - fresh) / (lerp(kCrustBy.x, kCrustBy.y, thickness) - fresh);
    return saturate(t / kClotShare) + saturate((t - kClotShare) / (1.0 - kClotShare));
}
BloodAge ageOf(float stage) {
    BloodAge g;
    g.clot = smoothstep(0.0, 1.0, stage);
    g.crust = smoothstep(1.0, 2.0, stage);
    g.wet = (1.0 - (1.0 - kClotSheen) * g.clot) * (1.0 - g.crust);
    return g;
}
BloodAge bloodAge(float age, float thickness) { return ageOf(bloodStage(age, thickness)); }
// Blood's albedo at a stage, thickness 0 a thin film to 1 thick blood.
float3 bloodColour(BloodAge g, float thickness) {
    float t = saturate(thickness);
    float3 wet = lerp(lerp(kBloodFreshThin, kBloodFreshThick, t), lerp(kBloodClotThin, kBloodClotThick, t), g.clot);
    return lerp(wet, lerp(kBloodCrustThin, kBloodCrustThick, t), g.crust);
}
// footprint: the pixel's size in game units.
float crackOf(float n, float footprint) {
    float soft = max(0.03, 3.0 * kCrackScale * footprint);
    return kFlake * (1.0 - smoothstep(kCrackWidth, kCrackWidth + soft, abs(n - 0.5))) * (1.0 - smoothstep(0.08, 0.2, footprint));
}
)";
}
