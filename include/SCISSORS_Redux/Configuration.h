#pragma once
#include <array>
#include <cstdint>

// SCISSORS_Redux configuration: SCISSORS_Redux.dll exports kQueryExport.
// Major 1 (1.0 and 1.1) is retired: the export refuses it and returns null.
namespace scissors::configuration {
    inline constexpr std::uint32_t kMajor = 2;
    inline constexpr std::uint32_t kMinor = 0;
    inline constexpr char kQueryExport[] = "SCISSORS_Redux_GetConfiguration";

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
    };
    enum class Status : std::uint32_t { Ok, NotReady, InvalidArgument, IoError, InternalError };

    struct Metadata {
        Setting id;
        Group group;
        const char* key;
        bool defaultValue;
        const char* description;
    };
    inline constexpr std::array kSettings{
        Metadata{Setting::Collision, Group::Consumer, "npcDynamicCollisions", true,
            "Dynamic hands and equipped weapons collide with NPCs, including supplemental animated limbs. Native NPC physics remains authoritative; no NPC surface grabs or bracing."},
        Metadata{Setting::Penetration, Group::Consumer, "bBladePenetrationEnabled", false,
            "Allows supported swords and knives to enter native NPC bodies tip-first. Requires npcDynamicCollisions. Stops 3 cm ahead of the grip; disabling releases an embedded blade."},
        Metadata{Setting::Visualizer, Group::Developer, "bDebugShowColliders", false,
            "Master switch for SCISSORS Redux NPC collider visualization. Independent of ROCK's hand and weapon visualization master."},
        Metadata{Setting::NativeShapes, Group::Developer, "bDebugDrawNpcNativeColliders", false,
            "Native limbs: cyan = native collision present, blue = absent. Requires this module's visualization master. Available with NPC collisions disabled."},
        Metadata{Setting::Supplements, Group::Developer, "bDebugDrawNpcSupplementColliders", false,
            "Actual supplemental bodies: magenta = collision enabled, grey = disabled pool. Requires this module's visualization master."},
        Metadata{Setting::Labels, Group::Developer, "bDebugDrawNpcColliderLabels", false,
            "Adds NPC/bone/body labels and dimensions to selected shapes. Sphere radius, capsule radius/total length and AABB extents use game units."},
        Metadata{Setting::PhysicalMelee, Group::Developer, "bPhysicalMelee", false,
            "Experimental physical melee: only a moving weapon or free hand that touches an NPC damages it. Blades cut with the blade, blunt weapons and guns strike with their whole body (guns bash), and a hand that holds no weapon punches. Replaces the game's swing hits; automatic melee stays native. Requires npcDynamicCollisions. Applies live."},
        Metadata{Setting::TestbenchTelemetry, Group::Developer, "bDebugTestbenchTelemetry", false,
            "Publishes every melee contact, strike and blade entry into the test bench's shared-memory ring (Local\\RPS_Telemetry_SCISSORS_Redux) for recordings and replays. No gameplay effect. Applies live."},
        Metadata{Setting::Blood, Group::Consumer, "bBloodEffects", true,
            "Every hit on an NPC leaves a wound shaped by what struck it (a cut along the swing, a puncture, a blunt or bullet wound) and throws blood that flies, falls and stains the surfaces it lands on. Replaces the game's blood decals. Applies live."},
        Metadata{Setting::InvincibleNpcs, Group::Developer, "bDebugInvincibleNpcs", false,
            "Testing wounds: hits on NPCs deal no health or limb damage, never stagger and never push them, so they cannot die or be dismembered. Wounds and blood still appear. AI keeps running (the console's tai stops it). Applies live."},
        Metadata{Setting::ActiveRagdoll, Group::Developer, "bActiveRagdoll", false,
            "Experimental active ragdoll for human NPCs near you: their limbs become physical bodies that the game's own ragdoll motors pull toward the animation, so hands, weapons and the world push them while they keep walking and acting normally. Off keeps the regular NPC collision. Applies live."},
        Metadata{Setting::Profile, Group::Developer, "bDebugProfile", false,
            "Logs once per second how long each SCISSORS Redux system took per frame, with the number of active ragdolls and NPC collision limbs. No gameplay effect. Applies live."},
        Metadata{Setting::HeldNpcActionPoints, Group::Consumer, "bHeldNpcCostsActionPoints", true,
            "Holding a living NPC drains your Action Points (more while he is hostile, less when he is hurt); at zero your hand lets go. Off holds for free. Applies live."},
        Metadata{Setting::PassiveNpcs, Group::Developer, "bDebugPassiveNpcs", false,
            "Testing on NPCs: no NPC notices you, starts a fight or attacks, even when you hit them. Turns the game's AI detection and combat AI off (the console's tdetect and tcai) and stops any combat that still starts. They keep walking and doing their routines. Off turns detection and combat AI back on. Applies live."},
        Metadata{Setting::ShotImpacts, Group::Developer, "bActiveRagdollShotImpacts", true,
            "With bActiveRagdoll: a shot that hits an NPC whose ragdoll is active pushes the limb it struck along the shot, as hard as the hit's damage; that limb and its neighbours give way and recover within half a second. Off leaves shots without a push. Applies live."},
        Metadata{Setting::ShotStumbles, Group::Developer, "bActiveRagdollShotStumbles", true,
            "With bActiveRagdollShotImpacts: a shot also pushes the NPC off balance, as hard as its damage, most on the body and legs and least on the arms. Pushed further than his feet can hold, he steps back along the shot, still facing the same way, until he has caught himself; quick hits add up, and a push no step can catch knocks him down. Off keeps only the push of the struck limb. Applies live."},
    };
    inline constexpr std::uint32_t bit(Setting id) { return 1u << static_cast<std::uint32_t>(id); }

    struct Snapshot {
        std::uint32_t size{sizeof(Snapshot)};
        std::uint32_t values{}; // Bit per Setting. Loaded snapshot; the game applies it next frame.
        std::uint64_t revision{};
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
        // Writes only the owning Redux INI and preserves unrelated entries; a
        // developer setting returned to its default removes that override.
        Status (*setValue)(Setting id, std::uint32_t enabled, char* error, std::uint32_t capacity) noexcept;
    };

    // Process-lifetime table for major 2 with minor >= minimumMinor and
    // tableSize >= sizeof(Api); null for anything else, never a fallback.
    using Query = const Api* (*)(std::uint32_t major, std::uint32_t minimumMinor, std::uint32_t tableSize) noexcept;
    static_assert(sizeof(Snapshot) == 16);
    static_assert(sizeof(Api) == 32);
}
