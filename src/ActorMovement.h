#pragma once
#include <RE/NetImmerse/NiPoint.h>

namespace RE { class Actor; }

// The native knockdown push. Where an NPC goes while a hand or a blade holds
// him is his balance's (stumbles::Runtime), through the active ragdoll's root
// authority: nothing here asks his movement controller for anything.
//
// Thread model: ROCK's NativeInteraction Update (game thread), never physics
// callbacks.
namespace scissors::movement {
    // Load time: verifies the push function. False leaves knockdowns off.
    bool install();
    bool installed() noexcept;

    // ObjectReference.PushActorAway's native push: queues a knockdown away
    // from 'from' (game units) with the engine's knockback force. An owned
    // active ragdoll is handed back by the native add-ragdoll hook.
    bool knockDown(RE::Actor* actor,const RE::NiPoint3& from,float force) noexcept;
}
