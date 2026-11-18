# Configuration (major 2)

Header: `include/SCISSORS/Configuration.h`. Reads and changes SCISSORS
SCISSORS' on/off settings and its numbers, the same way PALM's SCISSORS pages do. The
header includes only the C++ standard library.

## Discover

`SCISSORS.dll` exports `SCISSORS_GetConfiguration`
(`kQueryExport`), a `Query`:

```cpp
const Api* SCISSORS_GetConfiguration(std::uint32_t major,
    std::uint32_t minimumMinor, std::uint32_t tableSize) noexcept;
```

It returns the process-lifetime table for major 2 when its minor is at least
`minimumMinor` and `tableSize` is at least `sizeof(Api)`, and null for anything
else; there is no fallback. Major 1 (1.0 and 1.1) is retired and always returns
null. If SCISSORS is not loaded, skip its settings.

```cpp
#include <SCISSORS/Configuration.h>
namespace cfg = scissors::configuration;

const cfg::Api* scissors{};
if (auto* module = GetModuleHandleW(L"SCISSORS.dll")) {
    if (auto query = reinterpret_cast<cfg::Query>(GetProcAddress(module, cfg::kQueryExport)))
        scissors = query(cfg::kMajor, cfg::kMinor, sizeof(cfg::Api));
}
```

## Functions

| Function | Thread | Result |
| --- | --- | --- |
| `snapshot(Snapshot*)` | any; no file I/O | Copies the loaded values. Set `result->size = sizeof(Snapshot)` first. `values` has one bit per `Setting` (`bit(id)`); `revision` increases on every change. The game applies a change on its next frame. |
| `setValue(id, enabled, error, capacity)` | any thread except physics and render callbacks (it writes the file synchronously) | Sets one setting to 0 or 1 and saves it to its owning settings file, keeping the player's notes. A developer setting set back to its default removes that override. On failure `error` (optional) receives a NUL-terminated message. |
| `numbers(NumberSnapshot*)` | any; no file I/O | Copies the loaded numbers. Set `result->size = sizeof(NumberSnapshot)` first. `values[id]` holds each `Number` for the first `count` numbers; `revision` is the same counter as `snapshot`'s. |
| `setNumber(id, value, error, capacity)` | as `setValue` | Sets one number and saves it to its owning settings file. A value outside its range returns `InvalidArgument`. A developer number set back to its default removes that override. |

`Status`: `Ok`, `NotReady`, `InvalidArgument`, `IoError`, `InternalError`.

## Settings

`kSettings` lists every setting with its `Setting` id, `Group`, key,
default and description; read it rather than copying this table, which shows
the list at the time of writing. Consumer settings live in
`Mods_Config\SCISSORS\SCISSORS.toml`, developer settings in the
optional `SCISSORS_Developer.toml`, each under a table (see the example files
in `data/config`). Consumers address a setting by id, never by table.

| Id | Setting | Group | Key | Default |
| --- | --- | --- | --- | --- |
| 0 | `Collision` | Consumer | `NpcDynamicCollisions` | on |
| 1 | `Penetration` | Consumer | `BladePenetrationEnabled` | on |
| 2 | `Visualizer` | Developer | `DebugShowColliders` | off |
| 3 | `NativeShapes` | Developer | `DebugDrawNpcNativeColliders` | off |
| 4 | `Supplements` | Developer | `DebugDrawNpcSupplementColliders` | off |
| 5 | `Labels` | Developer | `DebugDrawNpcColliderLabels` | off |
| 6 | `PhysicalMelee` | Developer | `PhysicalMelee` | on |
| 7 | `TestbenchTelemetry` | Developer | `DebugTestbenchTelemetry` | off |
| 8 | `Blood` | Consumer | `BloodEffects` | on |
| 9 | `InvincibleNpcs` | Developer | `DebugInvincibleNpcs` | off |
| 10 | `ActiveRagdoll` | Developer | `ActiveRagdoll` | on |
| 11 | `Profile` | Developer | `DebugProfile` | off |
| 12 | `HeldNpcActionPoints` | Consumer | `HeldNpcCostsActionPoints` | off |
| 13 | `PassiveNpcs` | Developer | `DebugPassiveNpcs` | off |
| 14 | `ShotImpacts` | Developer | `ActiveRagdollShotImpacts` | on |
| 15 | `ShotStumbles` | Developer | `ActiveRagdollShotStumbles` | on |
| 16 | `DeathFalls` | Developer | `ActiveRagdollDeathFalls` | on |
| 17 | `HeldNpcFacesPlayer` | Developer | `HeldNpcFacesPlayer` | off |
| 18 | `ArmsPassStatics` | Developer | `ActiveRagdollArmsPassStatics` | on |
| 19 | `FootIk` | Developer | `ActiveRagdollFootIk` | on |
| 20 | `CaliberForce` | Developer | `CaliberBulletForce` | on |
| 21 | `ForceLimit` | Developer | `ActiveRagdollForceLimit` | on |
| 22 | `HideVanillaBloodSpray` | Developer | `HideVanillaBloodSpray` | on |
| 23 | `CraterMeshCuts` | Developer | `CraterMeshCuts` | off |

## Numbers

`kNumbers` lists every number with its `Number` id, `Group`, key, default,
range, step and description, again for reading rather than copying. A value in
the file outside its range is clamped when read; a value of the wrong type keeps
its last valid value.

| Id | Number | Group | Key | Default | Range | Step |
| --- | --- | --- | --- | --- | --- | --- |
| 0 | `FaceWoundLift` | Developer | `FaceWoundLift` | 0.1 | 0 to 4 | 0.05 |
| 1 | `FaceWoundSeam` | Developer | `FaceWoundSeam` | 8 | 0 to 20 | 0.5 |
| 2 | `ReactionStrength` | Developer | `RagdollReactionStrength` | 1 | 0 to 10 | 0.1 |
| 3 | `StumbleForce` | Developer | `RagdollStumbleForce` | 1 | 0 to 3 | 0.1 |
| 4 | `Flinch` | Developer | `RagdollFlinch` | 1 | 0 to 3 | 0.1 |
| 5 | `Hunch` | Developer | `RagdollHunch` | 1 | 0 to 3 | 0.1 |
| 6 | `ClutchChance` | Developer | `RagdollClutchChance` | 0.7 | 0 to 1 | 0.05 |
| 7 | `DeathSupport` | Developer | `RagdollDeathSupport` | 1 | 0 to 1.5 | 0.1 |
| 8 | `DeathClutchChance` | Developer | `RagdollDeathClutchChance` | 0.75 | 0 to 1 | 0.05 |
| 9 | `DeathSpasmChance` | Developer | `RagdollDeathSpasmChance` | 0.75 | 0 to 1 | 0.05 |
| 10 | `DeathThrow` | Developer | `RagdollDeathThrow` | 0.2 | 0 to 1 | 0.05 |
| 11 | `MuscleForce` | Developer | `RagdollMuscleForce` | 300 | 25 to 3000 | 25 |
| 12 | `BladeStabMode` | Developer | `BladeStabMode` | 0 | 0 to 1 | 1 |

## Records

- `Snapshot` (16 bytes): `size`, `values`, `revision`.
- `NumberSnapshot` (144 bytes): `size`, `count`, `revision`, 32 `values`.
- `Api` (48 bytes): `size`, `major`, `minor`, `reserved`, then the `snapshot`,
  `setValue`, `numbers` and `setNumber` function pointers.
- `Metadata`: `id`, `group`, `key`, `defaultValue`, `description`.
- `NumberMetadata`: `id`, `group`, `key`, `defaultValue`, `minimum`, `maximum`,
  `step`, `description`.

## Example

```cpp
cfg::Snapshot state{};
state.size = sizeof(state);
if (scissors && scissors->snapshot(&state) == cfg::Status::Ok) {
    const bool blood = state.values & cfg::bit(cfg::Setting::Blood);
    char error[128]{};
    scissors->setValue(cfg::Setting::Blood, blood ? 0 : 1, error, sizeof(error));
}
```
