# Configuration (major 2)

Header: `include/SCISSORS_Redux/Configuration.h`. Reads and changes SCISSORS
Redux's on/off settings, the same way PALM's Redux pages do. The header
includes only the C++ standard library.

## Discover

`SCISSORS_Redux.dll` exports `SCISSORS_Redux_GetConfiguration`
(`kQueryExport`), a `Query`:

```cpp
const Api* SCISSORS_Redux_GetConfiguration(std::uint32_t major,
    std::uint32_t minimumMinor, std::uint32_t tableSize) noexcept;
```

It returns the process-lifetime table for major 2 when its minor is at least
`minimumMinor` and `tableSize` is at least `sizeof(Api)`, and null for anything
else; there is no fallback. Major 1 (1.0 and 1.1) is retired and always returns
null. If Redux is not loaded, skip its settings.

```cpp
#include <SCISSORS_Redux/Configuration.h>
namespace cfg = scissors::configuration;

const cfg::Api* redux{};
if (auto* module = GetModuleHandleW(L"SCISSORS_Redux.dll")) {
    if (auto query = reinterpret_cast<cfg::Query>(GetProcAddress(module, cfg::kQueryExport)))
        redux = query(cfg::kMajor, cfg::kMinor, sizeof(cfg::Api));
}
```

## Functions

| Function | Thread | Result |
| --- | --- | --- |
| `snapshot(Snapshot*)` | any; no file I/O | Copies the loaded values. Set `result->size = sizeof(Snapshot)` first. `values` has one bit per `Setting` (`bit(id)`); `revision` increases on every change. The game applies a change on its next frame. |
| `setValue(id, enabled, error, capacity)` | any thread except physics and render callbacks (it writes the file synchronously) | Sets one setting to 0 or 1 and saves it to its owning INI, preserving unrelated entries. A developer setting set back to its default removes that override. On failure `error` (optional) receives a NUL-terminated message. |

`Status`: `Ok`, `NotReady`, `InvalidArgument`, `IoError`, `InternalError`.

## Settings

`kSettings` lists every setting with its `Setting` id, `Group`, INI key,
default and description; read it rather than copying this table, which shows
the list at the time of writing. Consumer settings live in
`Mods_Config\SCISSORS_Redux\SCISSORS_Redux.ini`, developer settings in the
optional `SCISSORS_Redux_Developer.ini`.

| Id | Setting | Group | Key | Default |
| --- | --- | --- | --- | --- |
| 0 | `Collision` | Consumer | `npcDynamicCollisions` | on |
| 1 | `Penetration` | Consumer | `bBladePenetrationEnabled` | off |
| 2 | `Visualizer` | Developer | `bDebugShowColliders` | off |
| 3 | `NativeShapes` | Developer | `bDebugDrawNpcNativeColliders` | off |
| 4 | `Supplements` | Developer | `bDebugDrawNpcSupplementColliders` | off |
| 5 | `Labels` | Developer | `bDebugDrawNpcColliderLabels` | off |
| 6 | `PhysicalMelee` | Developer | `bPhysicalMelee` | off |
| 7 | `TestbenchTelemetry` | Developer | `bDebugTestbenchTelemetry` | off |
| 8 | `Blood` | Consumer | `bBloodEffects` | on |
| 9 | `InvincibleNpcs` | Developer | `bDebugInvincibleNpcs` | off |
| 10 | `ActiveRagdoll` | Developer | `bActiveRagdoll` | off |
| 11 | `Profile` | Developer | `bDebugProfile` | off |
| 12 | `HeldNpcActionPoints` | Consumer | `bHeldNpcCostsActionPoints` | on |
| 13 | `PassiveNpcs` | Developer | `bDebugPassiveNpcs` | off |
| 14 | `ShotImpacts` | Developer | `bActiveRagdollShotImpacts` | on |
| 15 | `ShotStumbles` | Developer | `bActiveRagdollShotStumbles` | on |

## Records

- `Snapshot` (16 bytes): `size`, `values`, `revision`.
- `Api` (32 bytes): `size`, `major`, `minor`, `reserved`, then the `snapshot`
  and `setValue` function pointers.
- `Metadata`: `id`, `group`, `key`, `defaultValue`, `description`.

## Example

```cpp
cfg::Snapshot state{};
state.size = sizeof(state);
if (redux && redux->snapshot(&state) == cfg::Status::Ok) {
    const bool blood = state.values & cfg::bit(cfg::Setting::Blood);
    char error[128]{};
    redux->setValue(cfg::Setting::Blood, blood ? 0 : 1, error, sizeof(error));
}
```
