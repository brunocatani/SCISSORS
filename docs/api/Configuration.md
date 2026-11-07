# Configuration (major 2)

Header: `include/SCISSORS_Redux/Configuration.h`. Reads and changes SCISSORS
Redux's on/off settings and its numbers, the same way PALM's Redux pages do. The
header includes only the C++ standard library.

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
| `numbers(NumberSnapshot*)` | any; no file I/O | Copies the loaded numbers. Set `result->size = sizeof(NumberSnapshot)` first. `values[id]` holds each `Number` for the first `count` numbers; `revision` is the same counter as `snapshot`'s. |
| `setNumber(id, value, error, capacity)` | as `setValue` | Sets one number and saves it to its owning INI. A value outside its range returns `InvalidArgument`. A developer number set back to its default removes that override. |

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
| 1 | `Penetration` | Consumer | `bBladePenetrationEnabled` | on |
| 2 | `Visualizer` | Developer | `bDebugShowColliders` | off |
| 3 | `NativeShapes` | Developer | `bDebugDrawNpcNativeColliders` | off |
| 4 | `Supplements` | Developer | `bDebugDrawNpcSupplementColliders` | off |
| 5 | `Labels` | Developer | `bDebugDrawNpcColliderLabels` | off |
| 6 | `PhysicalMelee` | Developer | `bPhysicalMelee` | on |
| 7 | `TestbenchTelemetry` | Developer | `bDebugTestbenchTelemetry` | off |
| 8 | `Blood` | Consumer | `bBloodEffects` | on |
| 9 | `InvincibleNpcs` | Developer | `bDebugInvincibleNpcs` | off |
| 10 | `ActiveRagdoll` | Developer | `bActiveRagdoll` | on |
| 11 | `Profile` | Developer | `bDebugProfile` | off |
| 12 | `HeldNpcActionPoints` | Consumer | `bHeldNpcCostsActionPoints` | off |
| 13 | `PassiveNpcs` | Developer | `bDebugPassiveNpcs` | off |
| 14 | `ShotImpacts` | Developer | `bActiveRagdollShotImpacts` | on |
| 15 | `ShotStumbles` | Developer | `bActiveRagdollShotStumbles` | on |
| 16 | `DeathFalls` | Developer | `bActiveRagdollDeathFalls` | on |
| 17 | `HeldNpcFacesPlayer` | Developer | `bHeldNpcFacesPlayer` | off |
| 18 | `ArmsPassStatics` | Developer | `bActiveRagdollArmsPassStatics` | on |
| 19 | `FootIk` | Developer | `bActiveRagdollFootIk` | on |
| 20 | `CaliberForce` | Developer | `bCaliberBulletForce` | on |

## Numbers

`kNumbers` lists every number with its `Number` id, `Group`, INI key, default,
range, step and description, again for reading rather than copying. A value in
the file outside its range is clamped when read; a malformed one keeps every
last valid value.

| Id | Number | Group | Key | Default | Range | Step |
| --- | --- | --- | --- | --- | --- | --- |
| 0 | `FaceWoundLift` | Developer | `fFaceWoundLift` | 0.1 | 0 to 4 | 0.05 |
| 1 | `FaceWoundSeam` | Developer | `fFaceWoundSeam` | 8 | 0 to 20 | 0.5 |
| 2 | `ReactionStrength` | Developer | `fRagdollReactionStrength` | 1 | 0 to 10 | 0.1 |
| 3 | `StumbleForce` | Developer | `fRagdollStumbleForce` | 1 | 0 to 3 | 0.1 |
| 4 | `Flinch` | Developer | `fRagdollFlinch` | 1 | 0 to 3 | 0.1 |
| 5 | `Hunch` | Developer | `fRagdollHunch` | 1 | 0 to 3 | 0.1 |
| 6 | `ClutchChance` | Developer | `fRagdollClutchChance` | 0.7 | 0 to 1 | 0.05 |
| 7 | `DeathSupport` | Developer | `fRagdollDeathSupport` | 1 | 0 to 1.5 | 0.1 |
| 8 | `DeathClutchChance` | Developer | `fRagdollDeathClutchChance` | 0.75 | 0 to 1 | 0.05 |
| 9 | `DeathSpasmChance` | Developer | `fRagdollDeathSpasmChance` | 0.75 | 0 to 1 | 0.05 |
| 10 | `DeathThrow` | Developer | `fRagdollDeathThrow` | 0.2 | 0 to 1 | 0.05 |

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
if (redux && redux->snapshot(&state) == cfg::Status::Ok) {
    const bool blood = state.values & cfg::bit(cfg::Setting::Blood);
    char error[128]{};
    redux->setValue(cfg::Setting::Blood, blood ? 0 : 1, error, sizeof(error));
}
```
