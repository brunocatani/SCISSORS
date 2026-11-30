# SCISSORS public API

SCISSORS publishes three interfaces to other F4SE plugins. Their headers are in `include/SCISSORS/`, use only the C++ standard library, and are the only copy: add SCISSORS' `include/` directory to your build (for example through a CMake cache variable such as `SCISSORS_INCLUDE_DIR`) and include `<SCISSORS/...>`. There is nothing to link.

| Interface | Header | Version | What it is for |
| --- | --- | --- | --- |
| [Events](Events.md) | `Events.h` | 1.0 | Be told what SCISSORS did to an NPC: held, stabbed, struck, hit by a throw, severed, bleeding out, knocked down |
| [Actors](Actors.md) | `Actors.h` | 1.0 | Ask what SCISSORS is doing to an NPC right now |
| [Hits](Hits.md) | `Hits.h` | 1.0 | A damage mod tells SCISSORS what a hit really was when its damage number says something else |

`Abi.h` holds the shared values (status codes, interface IDs, hands, points) and `Discovery.h` the handshake.

## Connecting

Resolve the export from the loaded DLL, from F4SE's `kPostLoad` message on, and ask for the interface your headers declare:

```cpp
#include <SCISSORS/Discovery.h>
#include <SCISSORS/Events.h>

const scissors::api::events::Api* events = nullptr;
if (const auto module = GetModuleHandleW(scissors::api::kModuleName)) {
    const auto query = reinterpret_cast<scissors::api::QueryInterfaceV1>(
        GetProcAddress(module, scissors::api::kQueryExportName));
    scissors::api::acquire(query, events);  // Status::Ok, or events stays null
}
```

- Without SCISSORS, or when a request is refused, turn your SCISSORS features off and keep running.
- Request exactly the versions your headers declare and never probe for others. Every refusal is written to `SCISSORS.log` with the name of the DLL that asked.
- A table and its descriptor stay valid for the life of the process.
- A SCISSORS with a higher minor version, or a larger table, serves a consumer built for a lower one.

## Common rules

- Every record starts with `size` and `version`. Leave them at the values the header initializes; SCISSORS refuses a record whose `size` or `version` it does not read with `Status::InvalidSize`.
- Actors are named by their reference form ID. Positions are world space in game units.
- A body part is the engine's own body part type number (`BGSBodyPartDefs`): on a human, 0 is the torso, 1, 2, 5 and 16 are the parts of the head (head, eye, second head part, brain), 6 to 9 the arms and 10 to 15 the legs; other races number their parts their own way. `kNoBodyPart` (-1) means SCISSORS could not name one.
- A weapon slot is ROCK's: 0 the first equipped weapon, 1 the second.
- The interfaces work only while SCISSORS itself does: its NPC features need ROCK, and events are delivered from ROCK's frame.
