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
        CaliberForce = 18,
        CraterMeshCuts = 19,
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
        SpawnedNpcReaction = 13,
        SpawnerPistolNpc = 14,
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
        Metadata{Setting::PhysicalMelee, Group::Consumer, "PhysicalMelee", true,
            "Experimental physical melee: only a moving weapon or free hand that touches an NPC damages it. Blades cut with the blade, blunt weapons and guns strike with their whole body (guns bash), and a hand that holds no weapon punches. Replaces the game's swing hits; automatic melee stays native. Requires NpcDynamicCollisions. Applies live."},
        Metadata{Setting::TestbenchTelemetry, Group::Developer, "DebugTestbenchTelemetry", false,
            "Publishes every melee contact, strike and blade entry into the test bench's shared-memory ring (Local\\RPS_Telemetry_SCISSORS) for recordings and replays. No gameplay effect. Applies live."},
        Metadata{Setting::Blood, Group::Consumer, "BloodEffects", true,
            "Every hit on an NPC leaves a wound shaped by what struck it (a cut along the swing, a puncture, a blunt or bullet wound) and throws blood that flies, falls and stains the surfaces it lands on, on top of the game's own blood. Applies live."},
        Metadata{Setting::InvincibleNpcs, Group::Developer, "DebugInvincibleNpcs", false,
            "Testing wounds: hits on NPCs deal no health or limb damage, never stagger and never push them, so they cannot die or be dismembered. Wounds and blood still appear. AI keeps running (the console's tai stops it). Applies live."},
        Metadata{Setting::ActiveRagdoll, Group::Consumer, "ActiveRagdoll", true,
            "Experimental active ragdoll for human NPCs near you: their limbs become physical bodies that the game's own ragdoll motors pull toward the animation, so hands, weapons and the world push them while they keep walking and acting normally. Off keeps the regular NPC collision. Applies live."},
        Metadata{Setting::Profile, Group::Developer, "DebugProfile", false,
            "Logs once per second how long each SCISSORS system took per frame, with the number of active ragdolls and NPC collision limbs. No gameplay effect. Applies live."},
        Metadata{Setting::HeldNpcActionPoints, Group::Consumer, "HeldNpcCostsActionPoints", false,
            "Holding a living NPC drains your Action Points (more while he is hostile, less when he is hurt); at zero your hand lets go. Off holds for free. Applies live."},
        Metadata{Setting::PassiveNpcs, Group::Developer, "DebugPassiveNpcs", false,
            "Testing on NPCs: no NPC notices you, starts a fight or attacks, even when you hit them. Turns the game's AI detection and combat AI off (the console's tdetect and tcai) and stops any combat that still starts. They keep walking and doing their routines. Off turns detection and combat AI back on. Applies live."},
        Metadata{Setting::ShotImpacts, Group::Consumer, "ActiveRagdollShotImpacts", true,
            "With ActiveRagdoll: a shot or blow that hits an NPC whose ragdoll is active pushes the limb it struck along the hit, as hard as its damage; that limb and its neighbours give way, the rest of the body flinches, and all of it recovers within a second. Off leaves hits without a push. Applies live."},
        Metadata{Setting::ShotStumbles, Group::Consumer, "ActiveRagdollShotStumbles", true,
            "With ActiveRagdollShotImpacts: a hit also pushes the NPC off balance, as hard as its damage, most on the body and legs and least on the arms. Pushed further than his feet can hold, he steps back along the hit, still facing the same way, until he has caught himself; quick hits add up to a longer stumble, never a fall. Where it landed shapes his pose: a torso hit bends him over and his free hand may go to the wound, a hit leg sinks him, a struck arm hangs. Off keeps only the push of the struck limb. Applies live."},
        Metadata{Setting::DeathFalls, Group::Consumer, "ActiveRagdollDeathFalls", true,
            "With ActiveRagdollShotImpacts: a dying NPC fights the fall for about a second: his knees give way under him, a hand may go to the wound or reach out toward the fall, and he may twitch for a few seconds once down. Off leaves the game's own dead ragdoll alone. Applies live."},
        Metadata{Setting::HeldNpcFacesPlayer, Group::Consumer, "HeldNpcFacesPlayer", false,
            "A held NPC led by your hand keeps facing you and steps whichever way the hand takes him. Off he turns toward where he walks. Applies live."},
        Metadata{Setting::CaliberForce, Group::Consumer, "CaliberBulletForce", true,
            "A vanilla bullet pushes what it hits as hard as its caliber does, so a struck limb whips with the round: a .308 or .50 far harder than a pistol. These are Flying BRICKS' forces; with Flying BRICKS loaded it sets them itself and this does nothing. Off keeps the game's weak push for every caliber. Applies live."},
        Metadata{Setting::CraterMeshCuts, Group::Developer, "CraterMeshCuts", false,
            "With BloodEffects: a crater from a heavy round or a close shotgun blast also cuts the skin and armour out of the NPC's mesh, and the game's own gore models show through the gap. Off leaves the crater a painted hole in the skin. Applies to new craters."},
    };
    inline constexpr std::uint32_t bit(Setting id) { return 1u << static_cast<std::uint32_t>(id); }

    inline constexpr std::array kNumbers{
        NumberMetadata{Number::FaceWoundLift, Group::Developer, "FaceWoundLift", 0.1f, 0.0f, 4.0f, 0.05f,
            "How far a face wound stands off the skin, in game units. A mark on the skin itself is drawn over by the face in angular holes; large values float visibly at the head's outline. Applies to new wounds."},
        NumberMetadata{Number::FaceWoundSeam, Group::Developer, "FaceWoundSeam", 8.0f, 0.0f, 20.0f, 0.5f,
            "How close to the neck seam, in game units, a body wound must be to run onto the head; 0 keeps it off the head. Applies to new wounds."},
        NumberMetadata{Number::ReactionStrength, Group::Consumer, "RagdollReactionStrength", 1.0f, 0.0f, 10.0f, 0.1f,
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
        NumberMetadata{Number::DeathSpasmChance, Group::Consumer, "RagdollDeathSpasmChance", 0.75f, 0.0f, 1.0f, 0.05f,
            "The chance that a dying NPC fights death once down (curling up, kicking, trying to rise or crawl) before he lies still; never after a head shot. Applies to later deaths."},
        NumberMetadata{Number::DeathThrow, Group::Consumer, "RagdollDeathThrow", 0.2f, 0.0f, 1.0f, 0.05f,
            "How much of the game's throw along a killing shot a body keeps; 1 is all of it. Very heavy hits keep all of it. Applies to later deaths."},
        NumberMetadata{Number::MuscleForce, Group::Consumer, "RagdollMuscleForce", 300.0f, 25.0f, 3000.0f, 25.0f,
            "With ActiveRagdoll: how strong an NPC's muscles are, in newtons for a 4 kg limb (heavier parts are stronger), so a limb gives way in proportion to what pushes or hits it and comes back at the speed its muscles allow. Lower and he gives way more to pushes and blows, but his limbs lag behind fast animations; higher and he is stiffer. Applies live."},
        NumberMetadata{Number::BladeStabMode, Group::Developer, "BladeStabMode", 0.0f, 0.0f, 1.0f, 1.0f,
            "How a blade that goes into an NPC is held. 0: on its line through the body it entered, so his turns and steps carry the blade and your hand. 1 (blade authority): you hold the blade like any weapon and his wound stays on it, so a light limb is carried on the blade, a body drags behind it, and a yank he cannot follow tears it out; a limb the game does not simulate is held as in 0. Both slide in against the same resistance, lodge, and come out when drawn back. Applies to the next stab."},
        NumberMetadata{Number::SpawnedNpcReaction, Group::Consumer, "SpawnedNpcReaction", 2.0f, 0.0f, 2.0f, 1.0f,
            "What an NPC from a spawn grenade or the NPC Spawner pistol does once something attacks it. It never starts a fight, takes every hit and can die in every mode. 0: fights back. 1: runs away. 2: stays passive and never fights. Applies the next time one is attacked."},
        // The rows are tools/build_spawners.py's NPCS table, in its order.
        NumberMetadata{Number::SpawnerPistolNpc, Group::Consumer, "SpawnerPistolNpc", 0.0f, 0.0f, 40.0f, 1.0f,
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
