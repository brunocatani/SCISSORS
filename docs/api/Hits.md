# Hits 1.0

`include/SCISSORS/Hits.h`, namespace `scissors::api::hits`. See the [overview](Overview.md) for connecting.

SCISSORS sizes a hit's wound, its blood and the push it gives the body by the hit's health damage. A mod that rewrites damage sometimes has to put a number there that says something else:

- a token above zero, so the engine still plays the impact of a round the armor held;
- the target's whole health, so a hit that must kill does.

A note tells SCISSORS what the hit really was.

## Call

| Call | Thread | Does |
| --- | --- | --- |
| `noteHit(note)` | Any | Copies the note. `InvalidArgument` for a zero target, a location that is not finite, or an `effectDamage` that is negative or not finite while its flag is set |

## HitNote

| Field | Meaning |
| --- | --- |
| `targetFormId` | The actor the hit is for |
| `location` | The hit's impact location (`HitData`'s), world space, game units |
| `flags` | `NoWound`: the hit broke no skin, so it leaves no wound and no blood. `EffectDamage`: `effectDamage` is set |
| `effectDamage` | The health damage the hit would deal by its own force. It sizes the wound, the blood and the push in place of the hit's health damage |

## Matching

- SCISSORS matches a note to the engine's hit by its target and impact location (within half a game unit) when the actor takes the hit.
- A note is used once, by the first such hit within half a second, and then dropped. Several pellets on one spot each need their own note.
- Write the note while the hit is being built: after the engine has set the hit's impact location, and before the actor takes the hit. The engine builds and delivers a hit on one thread, so a hook in the hit's damage pipeline is the place.
- A hit with no note is sized by its own health damage, as before. A hit whose health damage is under 0.01 leaves no wound with or without a note.

## Example

A damage hook that has just replaced the hit's health damage with the target's health so the hit kills:

```cpp
scissors::api::hits::HitNote note;  // size and version are already set
note.targetFormId = target->GetFormID();
note.location = { hit->impactData.location.x, hit->impactData.location.y, hit->impactData.location.z };
note.flags = static_cast<std::uint32_t>(scissors::api::hits::HitFlag::EffectDamage);
note.effectDamage = damageBeforeItWasRaised;
table->noteHit(&note);
```
