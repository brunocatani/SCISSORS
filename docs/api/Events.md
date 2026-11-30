# Events 1.0

`include/SCISSORS/Events.h`, namespace `scissors::api::events`. See the [overview](Overview.md) for connecting.

SCISSORS calls your callback for what it did to an NPC, or saw happen to one. An event says that something happened, never how SCISSORS brought it about.

## Calls

| Call | Thread | Does |
| --- | --- | --- |
| `subscribe(subscription, outToken)` | Any | Registers a callback. `modName` must be a nonempty NUL-terminated name, `callback` set and `kindMask` nonzero (`kAllKinds`, or `maskOf(kind)` bits). At most `kMaxSubscribers` (16) at once: `CapacityFull` beyond that |
| `unsubscribe(token)` | Any | Stops future calls. It does not wait for a call already started, so the callback and its `userData` must stay valid through it. `NotFound` for an unknown token |

## Delivery

- Callbacks run on the game thread, at most once a frame, in the order the events were raised. They never run inside a physics step or an engine hit, so a callback may call the game.
- The `Event` is borrowed for the call; copy what you keep.
- Events wait for the frame in a queue of 128. When more wait for one frame, the newest are dropped and the count is logged in `SCISSORS.log`.
- Events of a game that a load replaced are dropped, and `sequence` keeps counting.
- A callback must not throw.

## Kinds

Every event fills `kind`, `actorFormId` and `sequence`. A field not listed for a kind keeps its default (`kNoBodyPart`, `Hand::None`, `kNoWeaponSlot`, zero).

| Kind | When | Fields |
| --- | --- | --- |
| `Held` | A player's hand took hold of a living NPC | `hand`, `bodyPart` (the limb in the hand) |
| `Released` | That hand no longer holds him | `hand` |
| `BladeEntered` | The tip of the player's blade broke his skin (a corpse's too) | `weaponSlot`, `sourceFormId` (the weapon), `bodyPart`, `point` (the wound); flag `Resumed` for a lodged blade the hand took again |
| `BladeLeft` | The blade is no longer driven into him | `weaponSlot`, `sourceFormId`, `value` (the deepest the tip stood past the skin, game units); flag `Lodged` when the hand let go and the blade stayed in him |
| `Struck` | A physical blow of the player's weapon or free hand landed | `bodyPart`, `point`, `value` (the hit's damage before his resistances), `sourceFormId` (the weapon, 0 for a free hand), and `weaponSlot` for a weapon or `hand` with flag `Unarmed` |
| `ThrownHit` | An object the player threw hit him | `bodyPart`, `point`, `value` (health damage), `sourceFormId` (the thrown object's base form) |
| `Severed` | A body part came off, by any cause: a blade, a gunshot, an explosion, a script | `bodyPart`; flag `Alive` when he survived it |
| `BleedingStarted` | A living NPC who lost an arm or a leg began to bleed out; once for each limb lost | `bodyPart`, `value` (seconds until it kills him at his health then) |
| `BleedingEnded` | His bleed ended | flag `Died` when he is dead as it ends, by the bleed or anything else |
| `KnockedDown` | A held NPC was thrown off his feet | `value` (the push's force) |

A blade going into an NPC raises `BladeEntered` and `BladeLeft`, not `Struck`: the hits it deals on the way in are part of the one stab.

`Held` and `Released` need SCISSORS' held-NPC behaviour, which is off when its engine checks fail at load (logged).

## Example

```cpp
#include <SCISSORS/Discovery.h>
#include <SCISSORS/Events.h>

namespace events = scissors::api::events;

void SCISSORS_CALL onEvent(const events::Event* event, void*) noexcept
{
    if (event->kind == events::Kind::Severed && (event->flags & static_cast<std::uint32_t>(events::EventFlag::Alive))) {
        // event->actorFormId lost body part event->bodyPart and is still alive.
    }
}

// Once, from kPostLoad on, with `table` acquired as the overview shows.
void subscribe(const events::Api* table)
{
    events::Subscription subscription;
    strcpy_s(subscription.modName, "MyMod");
    subscription.kindMask = events::maskOf(events::Kind::Severed) | events::maskOf(events::Kind::BleedingStarted);
    subscription.callback = &onEvent;
    std::uint64_t token = 0;
    if (table->subscribe(&subscription, &token) != scissors::api::Status::Ok) {
        // Not subscribed: run without SCISSORS' events.
    }
}
```
