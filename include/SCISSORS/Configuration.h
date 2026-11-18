#pragma once
#include <array>
#include <cstdint>

// SCISSORS configuration: SCISSORS.dll exports kQueryExport.
// Major 1 (1.0 and 1.1) is retired: the export refuses it and returns null.
namespace scissors::configuration {
    inline constexpr std::uint32_t kMajor = 2;
    inline constexpr std::uint32_t kMinor = 0;
    inline constexpr char kQueryExport[] = "SCISSORS_GetConfiguration";

    enum class Group : std::uint32_t { Consumer, Developer };
    enum class Setting : std::uint32_t {
        Collision = 0,
        Penetration = 1,
        Visualizer = 2,
        NativeShapes = 3,
        Supplements = 4,
        Labels = 5,
        PhysicalMelee = 6,
        TestbenchTelemetry = 7,
        Blood = 8,
        InvincibleNpcs = 9,
        ActiveRagdoll = 10,
        Profile = 11,
        HeldNpcActionPoints = 12,
        PassiveNpcs = 13,
        ShotImpacts = 14,
        ShotStumbles = 15,
        DeathFalls = 16,
        HeldNpcFacesPlayer = 17,
        ArmsPassStatics = 18,
        FootIk = 19,
        CaliberForce = 20,
        ForceLimit = 21,
        HideVanillaBloodSpray = 22,
        CraterMeshCuts = 23,
    };
    enum class Number : std::uint32_t {
        FaceWoundLift = 0,
        FaceWoundSeam = 1,
        ReactionStrength = 2,
        StumbleForce = 3,
        Flinch = 4,
        Hunch = 5,
        ClutchChance = 6,
        DeathSupport = 7,
        DeathClutchChance = 8,
        DeathSpasmChance = 9,
        DeathThrow = 10,
        MuscleForce = 11,
        BladeStabMode = 12,
    };
    enum class Status : std::uint32_t { Ok, NotReady, InvalidArgument, IoError, InternalError };

    struct Metadata {
        Setting id;
        Group group;
        const char* key;
        bool defaultValue;
        const char* description;
    };
    // A number's file value is clamped to its range; a UI moves it by step.
    struct NumberMetadata {
        Number id;
        Group group;
        const char* key;
        float defaultValue;
        float minimum;
        float maximum;
        float step;
        const char* description;
    };
    inline constexpr std::array kSettings{
        Metadata{Setting::Collision, Group::Consumer, "NpcDynamicCollisions", true,
            "Dynamic hands and equipped weapons collide with NPCs, including supplemental animated limbs. Native NPC physics remains authoritative; no NPC surface grabs or bracing."},
        Metadata{Setting::Penetration, Group::Consumer, "BladePenetrationEnabled", true,
            "Allows supported swords and knives to enter native NPC bodies tip-first. Requires NpcDynamicCollisions. Stops 3 cm ahead of the grip; disabling releases an embedded blade."},
        Metadata{Setting::Visualizer, Group::Developer, "DebugShowColliders", false,
            "Master switch for SCISSORS NPC collider visualization. Independent of ROCK's hand and weapon visualization master."},
        Metadata{Setting::NativeShapes, Group::Developer, "DebugDrawNpcNativeColliders", false,
            "Native limbs: cyan = native collision present, blue = absent. Requires this module's visualization master. Available with NPC collisions disabled."},
        Metadata{Setting::Supplements, Group::Developer, "DebugDrawNpcSupplementColliders", false,
            "Actual supplemental bodies: magenta = collision enabled, grey = disabled pool. Requires this module's visualization master."},
        Metadata{Setting::Labels, Group::Developer, "DebugDrawNpcColliderLabels", false,
            "Adds NPC/bone/body labels and dimensions to selected shapes. Sphere radius, capsule radius/total length and AABB extents use game units."},
        Metadata{Setting::PhysicalMelee, Group::Developer, "PhysicalMelee", true,
            "Experimental physical melee: only a moving weapon or free hand that touches an NPC damages it. Blades cut with the blade, blunt weapons and guns strike with their whole body (guns bash), and a hand that holds no weapon punches. Replaces the game's swing hits; automatic melee stays native. Requires NpcDynamicCollisions. Applies live."},
        Metadata{Setting::TestbenchTelemetry, Group::Developer, "DebugTestbenchTelemetry", false,
            "Publishes every melee contact, strike and blade entry into the test bench's shared-memory ring (Local\\RPS_Telemetry_SCISSORS) for recordings and replays. No gameplay effect. Applies live."},
        Metadata{Setting::Blood, Group::Consumer, "BloodEffects", true,
            "Every hit on an NPC leaves a wound shaped by what struck it (a cut along the swing, a puncture, a blunt or bullet wound) and throws blood that flies, falls and stains the surfaces it lands on, on top of the game's own blood. Applies live."},
        Metadata{Setting::InvincibleNpcs, Group::Developer, "DebugInvincibleNpcs", false,
            "Testing wounds: hits on NPCs deal no health or limb damage, never stagger and never push them, so they cannot die or be dismembered. Wounds and blood still appear. AI keeps running (the console's tai stops it). Applies live."},
        Metadata{Setting::ActiveRagdoll, Group::Developer, "ActiveRagdoll", true,
            "Experimental active ragdoll for human NPCs near you: their limbs become physical bodies that the game's own ragdoll motors pull toward the animation, so hands, weapons and the world push them while they keep walking and acting normally. Off keeps the regular NPC collision. Applies live."},
        Metadata{Setting::Profile, Group::Developer, "DebugProfile", false,
            "Logs once per second how long each SCISSORS system took per frame, with the number of active ragdolls and NPC collision limbs. No gameplay effect. Applies live."},
        Metadata{Setting::HeldNpcActionPoints, Group::Consumer, "HeldNpcCostsActionPoints", false,
            "Holding a living NPC drains your Action Points (more while he is hostile, less when he is hurt); at zero your hand lets go. Off holds for free. Applies live."},
        Metadata{Setting::PassiveNpcs, Group::Developer, "DebugPassiveNpcs", false,
            "Testing on NPCs: no NPC notices you, starts a fight or attacks, even when you hit them. Turns the game's AI detection and combat AI off (the console's tdetect and tcai) and stops any combat that still starts. They keep walking and doing their routines. Off turns detection and combat AI back on. Applies live."},
        Metadata{Setting::ShotImpacts, Group::Developer, "ActiveRagdollShotImpacts", true,
            "With ActiveRagdoll: a shot or blow that hits an NPC whose ragdoll is active pushes the limb it struck along the hit, as hard as its damage; that limb and its neighbours give way, the rest of the body flinches, and all of it recovers within a second. Off leaves hits without a push. Applies live."},
        Metadata{Setting::ShotStumbles, Group::Developer, "ActiveRagdollShotStumbles", true,
            "With ActiveRagdollShotImpacts: a hit also pushes the NPC off balance, as hard as its damage, most on the body and legs and least on the arms. Pushed further than his feet can hold, he steps back along the hit, still facing the same way, until he has caught himself; quick hits add up to a longer stumble, never a fall. Where it landed shapes his pose: a torso hit bends him over and his free hand may go to the wound, a hit leg sinks him, a struck arm hangs. Off keeps only the push of the struck limb. Applies live."},
        Metadata{Setting::DeathFalls, Group::Developer, "ActiveRagdollDeathFalls", true,
            "With ActiveRagdollShotImpacts: a dying NPC fights the fall for about a second: his knees give way under him, a hand may go to the wound or reach out toward the fall, and he may twitch for a few seconds once down. Off leaves the game's own dead ragdoll alone. Applies live."},
        Metadata{Setting::HeldNpcFacesPlayer, Group::Developer, "HeldNpcFacesPlayer", false,
            "A held NPC led by your hand keeps facing you and steps whichever way the hand takes him. Off he turns toward where he walks. Applies live."},
        Metadata{Setting::ArmsPassStatics, Group::Developer, "ActiveRagdollArmsPassStatics", true,
            "With ActiveRagdoll: the arms of a living NPC whose ragdoll is active pass through walls, furniture and other fixed objects, so they never catch on them. They still hit you, your hands, your weapons, other actors and loose or moving objects. His legs and body keep every collision, and a dead or limp NPC gets all of them back. Applies live."},
        Metadata{Setting::FootIk, Group::Developer, "ActiveRagdollFootIk", true,
            "With ActiveRagdoll: the game's foot placement also shapes the pose the ragdoll aims at, so an NPC's feet follow stairs and slopes instead of the flat ground of the animation. Applies live."},
        Metadata{Setting::CaliberForce, Group::Developer, "CaliberBulletForce", true,
            "A vanilla bullet pushes what it hits as hard as its caliber does, so a struck limb whips with the round: a .308 or .50 far harder than a pistol. These are Flying BRICKS' forces; with Flying BRICKS loaded it sets them itself and this does nothing. Off keeps the game's weak push for every caliber. Applies live."},
        Metadata{Setting::ForceLimit, Group::Developer, "ActiveRagdollForceLimit", true,
            "With ActiveRagdoll: an NPC's muscles have a limit (RagdollMuscleForce), so a limb gives way in proportion to what pushes or hits it: a little to a light touch, a lot to a heavy blow, and it comes back at the speed its muscles allow. Off pulls every limb back to its animation at once, whatever moved it. Applies live."},
        Metadata{Setting::HideVanillaBloodSpray, Group::Developer, "HideVanillaBloodSpray", true,
            "With BloodEffects: the game's own blood spray effect on an NPC hit is not played, so the only blood flying from a wound is SCISSORS' drops, which land where they are seen. The game's blood marks on his body and on the wall behind him stay. Off plays the game's spray as well. Applies live."},
        Metadata{Setting::CraterMeshCuts, Group::Developer, "CraterMeshCuts", false,
            "With BloodEffects: a crater from a heavy round or a close shotgun blast also cuts the skin and armour out of the NPC's mesh, and the game's own gore models show through the gap. Off leaves the crater a painted hole in the skin. Applies to new craters."},
    };
    inline constexpr std::uint32_t bit(Setting id) { return 1u << static_cast<std::uint32_t>(id); }

    inline constexpr std::array kNumbers{
        NumberMetadata{Number::FaceWoundLift, Group::Developer, "FaceWoundLift", 0.1f, 0.0f, 4.0f, 0.05f,
            "How far a face wound stands off the skin, in game units. A mark on the skin itself is drawn over by the face in angular holes; large values float visibly at the head's outline. Applies to new wounds."},
        NumberMetadata{Number::FaceWoundSeam, Group::Developer, "FaceWoundSeam", 8.0f, 0.0f, 20.0f, 0.5f,
            "How close to the neck seam, in game units, a body wound must be to run onto the head; 0 keeps it off the head. Applies to new wounds."},
        NumberMetadata{Number::ReactionStrength, Group::Developer, "RagdollReactionStrength", 1.0f, 0.0f, 10.0f, 0.1f,
            "Every ragdoll reaction reads a hit's damage times this: the push on the struck limb, the stagger, the bend and a dying body's shove. The damage the NPC takes stays the same. Applies live."},
        NumberMetadata{Number::StumbleForce, Group::Developer, "RagdollStumbleForce", 1.0f, 0.0f, 3.0f, 0.1f,
            "How hard a hit pushes an NPC off his balance, as a share of what its damage gives. Applies live."},
        NumberMetadata{Number::Flinch, Group::Developer, "RagdollFlinch", 1.0f, 0.0f, 3.0f, 0.1f,
            "How far the rest of the body gives way when one limb is hit; 0 leaves it to its animation. Feet never give way. Applies live."},
        NumberMetadata{Number::Hunch, Group::Developer, "RagdollHunch", 1.0f, 0.0f, 3.0f, 0.1f,
            "How far a hit bends an NPC over, and how far a hit leg sinks him; 0 keeps him upright. Applies live."},
        NumberMetadata{Number::ClutchChance, Group::Developer, "RagdollClutchChance", 0.7f, 0.0f, 1.0f, 0.05f,
            "The chance that a hit NPC's free hand goes to the wound. Applies live."},
        NumberMetadata{Number::DeathSupport, Group::Developer, "RagdollDeathSupport", 1.0f, 0.0f, 1.5f, 0.1f,
            "How long and how hard a dying NPC's legs hold him up; 0 drops him at once. Applies to later deaths."},
        NumberMetadata{Number::DeathClutchChance, Group::Developer, "RagdollDeathClutchChance", 0.75f, 0.0f, 1.0f, 0.05f,
            "The chance that a dying NPC's hand goes to the wound. Applies to later deaths."},
        NumberMetadata{Number::DeathSpasmChance, Group::Developer, "RagdollDeathSpasmChance", 0.75f, 0.0f, 1.0f, 0.05f,
            "The chance that a dying NPC fights death once down (curling up, kicking, trying to rise or crawl) before he lies still; never after a head shot. Applies to later deaths."},
        NumberMetadata{Number::DeathThrow, Group::Developer, "RagdollDeathThrow", 0.2f, 0.0f, 1.0f, 0.05f,
            "How much of the game's throw along a killing shot a body keeps; 1 is all of it. Very heavy hits keep all of it. Applies to later deaths."},
        NumberMetadata{Number::MuscleForce, Group::Developer, "RagdollMuscleForce", 300.0f, 25.0f, 3000.0f, 25.0f,
            "With ActiveRagdollForceLimit: how strong an NPC's muscles are, in newtons for a 4 kg limb (heavier parts are stronger). Lower and he gives way more to pushes and blows, but his limbs lag behind fast animations; higher and he is stiffer. Applies live."},
        NumberMetadata{Number::BladeStabMode, Group::Developer, "BladeStabMode", 0.0f, 0.0f, 1.0f, 1.0f,
            "How a blade that goes into an NPC is held. 0: on its line through the body it entered, so his turns and steps carry the blade and your hand. 1 (hand authority): on your hand's line; he moves under the blade, not the blade with him, the blade goes in along your hand at up to 80 degrees off his skin, and a slow press enters at once. Both slide in against the same resistance, lodge, and come out when drawn back or, in 1, when the wound ends up off your blade long enough. Applies to the next stab."},
    };

    struct Snapshot {
        std::uint32_t size{sizeof(Snapshot)};
        std::uint32_t values{}; // Bit per Setting. Loaded snapshot; the game applies it next frame.
        std::uint64_t revision{};
    };
    // values[Number] for the first count numbers; revision as in Snapshot.
    struct NumberSnapshot {
        std::uint32_t size{sizeof(NumberSnapshot)};
        std::uint32_t count{};
        std::uint64_t revision{};
        std::array<float, 32> values{};
    };

    struct Api {
        std::uint32_t size{sizeof(Api)};
        std::uint32_t major{kMajor};
        std::uint32_t minor{kMinor};
        std::uint32_t reserved{};
        // Any thread, no I/O, copied snapshot. The caller sets result->size.
        Status (*snapshot)(Snapshot* result) noexcept;
        // Any thread except physics and render callbacks: synchronous file write.
        // Accepts 0 or 1. The error buffer is optional and NUL-terminated.
        // Writes only the owning SCISSORS settings file and keeps the player's notes; a
        // developer setting returned to its default removes that override.
        Status (*setValue)(Setting id, std::uint32_t enabled, char* error, std::uint32_t capacity) noexcept;
        // As snapshot, for the numbers. The caller sets result->size.
        Status (*numbers)(NumberSnapshot* result) noexcept;
        // As setValue, for a number within its range; a number returned to its
        // default in the developer file removes that override.
        Status (*setNumber)(Number id, float value, char* error, std::uint32_t capacity) noexcept;
    };

    // Process-lifetime table for major 2 with minor >= minimumMinor and
    // tableSize >= sizeof(Api); null for anything else, never a fallback.
    using Query = const Api* (*)(std::uint32_t major, std::uint32_t minimumMinor, std::uint32_t tableSize) noexcept;
    static_assert(sizeof(Snapshot) == 16);
    static_assert(sizeof(NumberSnapshot) == 144);
    static_assert(sizeof(Api) == 48);
    static_assert(kNumbers.size() <= std::tuple_size_v<decltype(NumberSnapshot::values)>);
}
