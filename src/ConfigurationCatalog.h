#pragma once
#include <array>
#include <cstdint>

// Every SCISSORS option: its key in the TOML files, the file it lives in
// (Consumer: SCISSORS.toml, Developer: SCISSORS_Developer.toml), its default
// and help, and a number's range. src/Configuration.cpp places each in a
// table; the Mods Config FO4 VR page
// (data/mod/ModsConfigFO4/Config/SCISSORS/spec.json) shows each one, which
// ScissorsModsConfigSpecTests checks.
namespace scissors::configuration {
    enum class Group : std::uint32_t { Consumer, Developer };
    enum class Setting : std::uint32_t {
        Penetration = 0,
        Visualizer = 1,
        NativeShapes = 2,
        Supplements = 3,
        Labels = 4,
        TestbenchTelemetry = 5,
        Blood = 6,
        InvincibleNpcs = 7,
        Profile = 8,
        HeldNpcActionPoints = 9,
        PassiveNpcs = 10,
        ShotImpacts = 11,
        ShotStumbles = 12,
        HeldNpcFacesPlayer = 13,
        CraterMeshCuts = 14,
        SaveBlood = 15,
        WeaponBlood = 16,
        GameBloodFixes = 17,
        AuthoredReactions = 18,
    };
    enum class Number : std::uint32_t {
        FaceWoundLift = 0,
        FaceWoundSeam = 1,
        ReactionStrength = 2,
        StumbleForce = 3,
        Flinch = 4,
        Hunch = 5,
        ClutchChance = 6,
        DeathClutchChance = 7,
        DeathSpasmChance = 8,
        DeathThrow = 9,
        SpawnedNpcReaction = 10,
        SpawnerPistolNpc = 11,
    };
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
        Metadata{Setting::Penetration, Group::Consumer, "BladePenetrationEnabled", true,
            "Knives and swords stab into NPCs tip first and stop 3 cm ahead of your grip. Turning it off releases a blade that is in someone."},
        Metadata{Setting::Visualizer, Group::Developer, "DebugShowColliders", false,
            "Master switch for SCISSORS NPC collider visualization. Independent of ROCK's hand and weapon visualization master."},
        Metadata{Setting::NativeShapes, Group::Developer, "DebugDrawNpcNativeColliders", false,
            "Native limbs: cyan = native collision present, blue = absent. Requires this module's visualization master."},
        Metadata{Setting::Supplements, Group::Developer, "DebugDrawNpcSupplementColliders", false,
            "Actual supplemental bodies: magenta = collision enabled, grey = disabled pool. Requires this module's visualization master."},
        Metadata{Setting::Labels, Group::Developer, "DebugDrawNpcColliderLabels", false,
            "Adds NPC/bone/body labels and dimensions to selected shapes. Sphere radius, capsule radius/total length and AABB extents use game units."},
        Metadata{Setting::TestbenchTelemetry, Group::Developer, "DebugTestbenchTelemetry", false,
            "Publishes every melee contact, strike and blade entry into the test bench's shared-memory ring (Local\\RPS_Telemetry_SCISSORS) for recordings and replays. No gameplay effect. Applies live."},
        Metadata{Setting::Blood, Group::Consumer, "BloodEffects", true,
            "Every hit on an NPC leaves a wound shaped by what struck it (a cut along the swing, a puncture, a blunt or bullet wound) and throws blood that flies, falls and stains the surfaces it lands on, on top of the game's own blood. Off leaves only the game's own blood. Applies live."},
        Metadata{Setting::InvincibleNpcs, Group::Developer, "DebugInvincibleNpcs", false,
            "Testing wounds: hits on NPCs deal no health or limb damage, never stagger and never push them, so they cannot die or be dismembered. Wounds and blood still appear. AI keeps running (the console's tai stops it). Applies live."},
        Metadata{Setting::Profile, Group::Developer, "DebugProfile", false,
            "Logs once per second how long each SCISSORS system took per frame, with the number of active ragdolls and NPC collision limbs. No gameplay effect. Applies live."},
        Metadata{Setting::HeldNpcActionPoints, Group::Consumer, "HeldNpcCostsActionPoints", false,
            "Holding a living NPC drains your Action Points (more while he is hostile, less when he is hurt); at zero your hand lets go. Off holds for free. Applies live."},
        Metadata{Setting::PassiveNpcs, Group::Developer, "DebugPassiveNpcs", false,
            "Testing on NPCs: no NPC notices you, starts a fight or attacks, even when you hit them. Turns the game's AI detection and combat AI off (the console's tdetect and tcai) and stops any combat that still starts. They keep walking and doing their routines. Off turns detection and combat AI back on. Applies live."},
        Metadata{Setting::ShotImpacts, Group::Consumer, "ActiveRagdollShotImpacts", true,
            "A shot or blow that hits an NPC pushes the limb it struck along the hit, as hard as its damage; that limb and its neighbours give way, the rest of the body flinches, and all of it recovers within a second. A bullet also pushes what it hits as hard as its caliber does: a .308 or .50 far harder than a pistol (Flying BRICKS sets these forces itself when it is loaded). Off leaves hits without a push and bullets with the game's weak push. Applies live."},
        Metadata{Setting::ShotStumbles, Group::Consumer, "ActiveRagdollShotStumbles", true,
            "With ActiveRagdollShotImpacts: a hit also pushes the NPC off balance, as hard as its damage, most on the body and legs and least on the arms, and a hard enough push staggers him along the hit; quick hits add up, never to a fall. How he staggers is the developer option ActiveRagdollAuthoredReactions: the game's authored animations chosen by the push, or SCISSORS' procedural steps. Off leaves staggering to the game's own rules. Applies live."},
        Metadata{Setting::HeldNpcFacesPlayer, Group::Developer, "HeldNpcFacesPlayer", false,
            "A held NPC turns to face you while your hand takes him along. Off he keeps the way he was facing. Applies live."},
        Metadata{Setting::CraterMeshCuts, Group::Developer, "CraterMeshCuts", false,
            "With BloodEffects: a crater from a heavy round or a close shotgun blast also cuts the skin and armour out of the NPC's mesh, and the game's own gore models show through the gap. Off leaves the crater a painted hole in the skin. Applies to new craters."},
        Metadata{Setting::SaveBlood, Group::Consumer, "SaveBlood", false,
            "With BloodEffects: blood and wounds on NPCs, weapons and the world are written into your save and come back after a load. Off writes nothing, and a load starts without them; blood still lasts until you load or quit. Applies to the next save and load."},
        Metadata{Setting::WeaponBlood, Group::Consumer, "WeaponAndHandBlood", false,
            "With BloodEffects: your weapons and your hands get bloody from the wounds you open and the blood you touch. Off they stay clean, and blood already on them is removed; NPCs and the world still take blood. Applies live."},
        Metadata{Setting::GameBloodFixes, Group::Consumer, "GameBloodFixes", true,
            "Without BloodEffects: the game's own blood on NPCs is fixed and nothing else is added. Its marks stay instead of fading or giving way to newer ones (the game's decal lifetime and count limits are lifted), they also cover heads and necks, which the game leaves clean, and they land as splats instead of sideways streaks. BloodEffects always does this, whatever is set here. Off, with BloodEffects off, leaves the game's blood exactly as the game makes it. Applies live."},
        Metadata{Setting::AuthoredReactions, Group::Developer, "ActiveRagdollAuthoredReactions", true,
            "Which of SCISSORS' two answers to a hard enough hit runs, kept side by side until one is chosen. On: the game's own stagger and hit reaction animations, started by SCISSORS and chosen by the side the push came from, its size and the limb it landed on. Off: SCISSORS' own procedural stagger, where his feet step to catch him, his torso leans and bends, a hand may go to the wound and a struck arm hangs. Either way the struck limb is pushed physically. Applies live."},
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
        NumberMetadata{Number::DeathClutchChance, Group::Developer, "RagdollDeathClutchChance", 0.75f, 0.0f, 1.0f, 0.05f,
            "The chance that a dying NPC's hand goes to the wound. Applies to later deaths."},
        NumberMetadata{Number::DeathSpasmChance, Group::Developer, "RagdollDeathSpasmChance", 0.75f, 0.0f, 1.0f, 0.05f,
            "The chance that a dying NPC fights death once down (curling up, kicking, trying to rise or crawl) before he lies still; never after a head shot. Applies to later deaths."},
        NumberMetadata{Number::DeathThrow, Group::Developer, "RagdollDeathThrow", 0.2f, 0.0f, 1.0f, 0.05f,
            "How much of the game's throw along a killing blow a body keeps, for every NPC and every weapon; 1 is all of it. Applies live."},
        NumberMetadata{Number::SpawnedNpcReaction, Group::Developer, "SpawnedNpcReaction", 2.0f, 0.0f, 2.0f, 1.0f,
            "What an NPC from a spawn grenade or the NPC Spawner pistol does once something attacks it. It never starts a fight, takes every hit and can die in every mode. 0: fights back. 1: runs away. 2: stays passive and never fights. Applies the next time one is attacked."},
        // The rows are tools/build_spawners.py's NPCS table, in its order.
        NumberMetadata{Number::SpawnerPistolNpc, Group::Developer, "SpawnerPistolNpc", 0.0f, 0.0f, 40.0f, 1.0f,
            "Which NPC the NPC Spawner pistol (a 10mm muzzle mod) spawns where its shot lands. 0 Raider, 1 Raider Power Armor, 2 Gunner, 3 Triggerman, 4 Children of Atom, 5 BoS Soldier, 6 BoS Power Armor, 7 Synth, 8 Super Mutant, 9 Super Mutant Behemoth, 10 Mutant Hound, 11 Feral Ghoul, 12 Deathclaw, 13 Yao Guai, 14 Mirelurk, 15 Mirelurk King, 16 Mirelurk Queen, 17 Radscorpion, 18 Radstag, 19 Mole Rat, 20 Radroach, 21 Bloatfly, 22 Stingwing, 23 Protectron, 24 Mr. Gutsy, 25 Assaultron, 26 Sentry Bot; with Automatron: 27 Robobrain, 28 Rust Devil Protectron; with Far Harbor: 29 Angler, 30 Fog Crawler, 31 Gulper, 32 Hermit Crab; with Nuka-World: 33 Gatorclaw, 34 Disciple, 35 Operator, 36 Pack, 37 Nukatron, 38 Novatron, 39 Galactron, 40 Mr. Frothy. Applies to the next shot."},
    };

    // The published on/off settings, a bit per Setting; revision advances
    // whenever one of them changes. The game applies it next frame.
    struct Snapshot {
        std::uint32_t values{};
        std::uint64_t revision{};
    };
    static_assert(kSettings.size() <= 32, "a Setting is a bit of Snapshot::values");
}
