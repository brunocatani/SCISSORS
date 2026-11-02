#pragma once
#include <RE/NetImmerse/NiPoint.h>
#include <cstdint>

namespace RE { class Actor; }

// Redux's control of where a held NPC walks, through the engine's own
// movement: the planner direct control of his MovementControllerNPC
// (Skyrim's ForceMovement machinery, unused by vanilla FO4), which replaces
// path following while held and keeps his standard locomotion animation, and
// the native knockdown push. It walks calm NPCs only: a hostile one ignores
// its speed and facing. Shot staggers move an NPC through the active
// ragdoll's root authority instead, and end when a hand leads him. Engine
// facts: Docs/SCISSORS_Redux/docs/ActiveRagdoll.md.
//
// One lead per actor (HeldActors' hands). A release resets the planner agent
// (facing included).
//
// Thread model: ROCK's NativeInteraction Update (game thread) and the save
// message, never physics callbacks. The graph's AnimationDrivenHandler,
// hooked here, runs on animation worker threads and only reads the led form
// IDs published as atomics.
namespace redux::movement {
    // Load time: verifies the functions and vtables and hooks the
    // animation-driven handler. False leaves held NPCs off.
    bool install();
    // Game data ready: the interface name is created by static initialization.
    void bindNames();
    bool installed() noexcept;

    // Leads the actor: he walks along moveHeading (radians, FO4 heading:
    // forward = (sin h, cos h)) at speed (game units per second, 0 stands),
    // facing faceHeading when given, else the way he walks. While he walks,
    // an idle that holds him animation-driven is broken with the engine's
    // quiet bump, at most once a second, and his idle's animation-driven
    // requests are not applied. False: not led (no NPC movement controller
    // or every lead is taken).
    bool lead(RE::Actor* actor,float moveHeading,float speed,const float* faceHeading) noexcept;
    // Ends the lead (actor null: no longer loaded, the lead is only
    // forgotten). Returns the animation-driven requests held off during it.
    std::uint32_t release(std::uint32_t form,RE::Actor* actor) noexcept;
    // Before a save (the controller saves its agents) and on disconnect.
    void releaseAll() noexcept;
    bool leads(std::uint32_t form) noexcept;
    // Diagnostics: his movement controller's state index (8: Planner Direct
    // Control, 2: path follower; 0, 4, 5, 9 animation-driven), -1 without
    // an NPC movement controller.
    int movementState(RE::Actor* actor) noexcept;

    // ObjectReference.PushActorAway's native push: ends any lead, then
    // queues a knockdown away from 'from' (game units) with the engine's
    // knockback force. An owned active ragdoll is handed back by the native
    // add-ragdoll hook.
    bool knockDown(RE::Actor* actor,const RE::NiPoint3& from,float force) noexcept;
}
