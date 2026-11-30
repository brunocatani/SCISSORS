# Actors 1.0

`include/SCISSORS/Actors.h`, namespace `scissors::api::actors`. See the [overview](Overview.md) for connecting.

Ask what SCISSORS is doing to an NPC right now. Use it for a condition you check when you need it, or to catch up when your mod starts mid-scene; use [Events](Events.md) to be told the moment something happens.

## Calls

| Call | Thread | Does |
| --- | --- | --- |
| `getActorState(actorFormId, outState)` | Any | Writes the NPC's state. `Ok` with every state field zero for an NPC SCISSORS has nothing on |
| `copyActorStates(outStates, maxStates, outCount)` | Any | Writes every NPC that has a state, up to `maxStates`, and the count written. Set `size` in each element first (a default-constructed array has it) |

## ActorState

| Field | Meaning |
| --- | --- |
| `heldHands` | `HandMask` bits: the player's hands that hold him |
| `bladeSlots` | Bit n: the blade of weapon slot n is past his skin |
| `bleeding` | 1 while a lost arm or leg bleeds him out |
| `severedParts` | Bit n: the body part of type n came off (types 0 to 31) |
| `sequence` | `Event::sequence` of the latest event about him |

## Limits

- The state is what SCISSORS' events left: it is current as of the latest event raised, which an Events subscriber is told at the end of that frame.
- It covers the game since the last load. A limb lost or a bleed begun before the load is not known.
- SCISSORS follows at most `kMaxActors` (64) NPCs. When more have a state, the one with nothing but lost parts whose state changed longest ago is forgotten; an NPC who is held, stabbed or bleeding is never forgotten.

## Example

```cpp
scissors::api::actors::ActorState state;  // size and version are already set
if (table->getActorState(actorFormId, &state) == scissors::api::Status::Ok && state.heldHands != 0) {
    // The player holds this NPC right now.
}
```
