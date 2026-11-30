# SCISSORS

[![License: GPL-3.0-only](https://img.shields.io/badge/license-GPL--3.0--only-blue.svg?style=flat-square)](LICENSE)

> A Fallout 4 VR F4SE plugin that adds NPC interactions to ROCK: your hands and held weapons collide with NPCs, every hit leaves a wound shaped by what struck it, blades stab and cut, and nearby NPCs can become physical bodies you can push and hold.

## Table of Contents

- [Background](#background)
- [Install](#install)
- [Configuration](#configuration)
- [For mod authors](#for-mod-authors)
- [Building SCISSORS from source](#building-scissors-from-source)
- [License](#license)

## Background

[ROCK](https://github.com/brunocatani/ROCK) gives the player physical hands and weapons; SCISSORS decides what they do to NPCs. It runs as an F4SE plugin (`SCISSORS.dll`) with a small plugin file that holds its wound art and NPC spawners, and their script. It replaces the NPC features that used to live inside ROCK, and the original SCISSORS mod of the same name.

What it provides:

- **NPC collision** - hands and held weapons stop against NPCs within 240 game units of you, including animated limbs the game leaves without collision. SCISSORS adds a passive copy of such a limb's shape, and removes it when the limb's own collision returns. Each limb's shape is fitted to the NPC's own body as drawn: his body mesh (vanilla or a replacer such as CBBE, Fusion Girl or BodyTalk, with its preset), what he wears, his height and his skeleton, so hands and blades stop at what you see. Tails, wings and other long parts a skeleton mod adds get a shape per bone that follows them, and breasts, buttocks and bellies one that follows their swing.
- **Soft tissue** - the breast, buttock, belly, thigh and genital bones of an NPC's body (the game's own and the physics bones of an extended skeleton such as ZeX) swing on springs as he or she speeds up, stops, turns or lands a step, for every living NPC within 2000 game units, and a hand pressing on one pushes it in. No physics plugin is needed, and none should run beside it: SCISSORS has to be the only mod moving those bones.
- **Heavy actors** - robots, turrets and large creatures (deathclaws, yao guai, brahmin, behemoths, mirelurk queens and any race the game sizes large) keep solid collision that follows their animation. Grab them anywhere: your hand holds on and goes along with them, but they are far too heavy to pull or push.
- **Power armor** - a living NPC in power armor collides with the whole suit, not the thin body inside: each part is shaped like the frame, or like the frame with its armor piece while that piece is worn (a head without a helmet stays a head). Their ragdoll is never made active. You can grab them anywhere: your hand holds onto the suit and goes along with it, but it is far too heavy to pull or push. Once dead, the suit falls as the game's own ragdoll; only a player in power armor can drag it like any corpse, anyone else's hand just holds on. ROCK's own grab of the empty frame's hand points is unchanged.
- **Blood and wounds** - every hit on an NPC leaves a wound shaped by its cause (a cut along the swing, a puncture, a blunt split, a bullet wound, a burn) and throws blood that flies, falls and stains the surfaces it lands on. These go on top of the game's own blood, whose spray also stains every surface it is seen to land on. Every lost limb or head, whether shot, blown or cut off, jets blood from its stump, and an NPC who survives losing an arm or a leg bleeds to death within seconds. A bullet leaves an exit wound only when its round gets through what it hit: a handgun round stays in a chest or a head and comes out of an arm, a neck or a flank, while a rifle round goes through; a round that stays in throws no blood out of the far side. A blade leaves one only when its tip really comes out of the far side. Machines and Gen 1-2 synths take none. Power armor is metal: a hit on a worn piece or the frame leaves no wound and no blood, only damage to the plate (a bullet's pit, a blade's scratch or slit of bare steel in chipped paint, an energy weapon's soot), while a bare head above the suit is wounded as any other. While this is on, SCISSORS overrides the game's decal lifetime and count settings so wounds stay.
- **Game blood fixes** - for when blood and wounds are turned off to save frame time: the game's own blood, fixed, with nothing added. Its marks on NPCs stay instead of fading or giving way to newer ones, they also cover heads and necks, which the game leaves clean, and they land as splats instead of sideways streaks. Hair itself takes no mark, as in the game; blood on hair is part of blood and wounds. This lifts the game's decal lifetime and count settings, and puts them back when both this and blood and wounds are off, which leaves the game's blood exactly as the game makes it.
- **Corpses** - take worn equipment from a dead NPC with ROCK's far grab, and hold a corpse's dynamic bodies and detached parts.
- **Grenades** - ROCK owns the fuse and the detonation. SCISSORS picks the hostile NPC that sets off a proximity device and applies a loose impact throwable's direct damage.
- **Blade penetration** - a supported blade enters an NPC tip-first, on a stab of at least 2 m/s or when you push the tip in; the push need not be straight along the blade, and a faster hand needs less of it. A slow tip catches on his skin for a moment while your push builds, instead of skating off. The blade passes the gap between his collision shape and his skin freely and wounds him where it breaks the skin, slides along its own axis against friction, deals one deep hit and one skewer hit if the tip leaves the far side, and comes out when withdrawn. Keep your hand well off the blade's line and it tears out instead of holding your hand: about 11 cm for a moment when the tip is barely in, farther and longer the deeper the blade is; while it is in a ragdolled limb, your hand pushes that limb with a limited force. While your blade is in a living NPC he cannot walk or run off it: he goes where the blade takes him, as one held by the hand does. Let go of a blade that is in him (ROCK's Weapon Equip Mode 3 or 4) and it stays lodged in him, dead or alive, moving with him, until you take it back, it is knocked out, or the game is reloaded; take it back and it slides out against his flesh. It stops 3 cm ahead of your grip.
- **Physical melee** - only a moving weapon or free hand that actually touches an NPC damages them, judged by the weapon's real speed at the point it hits him against his own motion there, as in Blade & Sorcery. Contacts Havok predicts before the shapes meet never strike. The hand itself must swing the part that hits him at that speed too, so an NPC who walks or moves a limb into a held weapon is not struck. A stab needs 2 m/s and strikes where the tip breaks the skin; a slash needs 4 m/s, a blunt weapon 3 m/s, a gun bash or a punch 3.5 m/s, and harder blows deal more. An edge pressed into him and drawn along his skin by the hand cuts, for less than a swing. Blades cut with the edge and stab with the point; a blade swung broadside on strikes with its flat as a blunt blow. Other weapons strike with their whole body, and a melee weapon whose record gives it one of the game's club impact sets is a club whatever its shape. A gun bash or a blunt blow bruises, and splits the skin only when struck hard. Nothing strikes while the game has your fighting controls turned off (scenes, pre-war Sanctuary). A stroke is judged as contact begins, so touching, resting or pushing afterwards never strikes. An edge-first slash with a sword, a machete or another long blade across a limb or the neck severs it through the game's own dismemberment, at Blade & Sorcery's speeds: 9 m/s for the machete, 12 m/s for the swords and the Shishkebab. A knife, a bayonet or a hatchet never severs, and neither does anything else you strike with: a stab, a gun bash, a club or a punch that kills leaves his head and limbs on. The one exception is a very heavy club: a blow of 9 m/s to the head with a club that weighs 16 or more (the Super Sledge weighs 20; the sledgehammer, at 12, and the baseball bat, at 3, do not) bursts it. The weight is the weapon's own with its mods, so a mod's weapon is judged the same way. A blow with the flat never severs, and the torso never severs. A severed head kills him at once. An NPC who loses an arm or a leg, here or to a gunshot or explosion, bleeds to death within seconds (a leg faster than an arm) and dies screaming. This replaces your native swing hits. Automatic melee, thrown weapons and NPC attacks stay native.
- **Active ragdoll** - the limbs of NPCs and creatures near you (humans and children, ghouls, super mutants, synths, dogs, cats and other small or medium creatures) become physical bodies that the game's own ragdoll motors pull toward the animation, so hands, weapons and the world push them while they keep walking and acting. A hit pushes the limb it struck and the whole body flinches. A harder push staggers them along the hit, in one of two ways (`ActiveRagdollAuthoredReactions`, a developer option): by the game's own stagger and hit reaction animations, chosen by the side the push came from, its size and the limb it landed on and carried along the push, or by SCISSORS' own procedural stagger, where their feet step to catch them, the torso bends, a free hand may go to the wound and a struck arm hangs. A killed NPC drops limp with nothing holding them up, a hand may go to the wound, and they may fight death for a few seconds once down. The game's throw along a killing blow, which sends a body flying even from a pistol round, is cut for every NPC. Knockdown and get-up ragdolls stay the game's, and the death ragdoll is the game's own, nudged by impulses.
- **Held NPCs** - grab a living NPC's limb at close range. They go where your hand takes them, calm or hostile, walking along at the pace you set, forward, sideways or backward, with their own walk animation where it fits your pace and stepping to keep their feet under them where it does not, and cannot walk off while you hold on; a hostile one keeps fighting. A calm NPC complains and turns hostile after about seven seconds; followers do not mind. Pulling a held foot too far, or letting go with a fast hand, knocks them down, and a nearly dead NPC collapses when grabbed. Holding is free unless you turn on `HeldNpcCostsActionPoints`, which drains Action Points, more while they are hostile and less when they are hurt, and lets go at zero.
- **NPC spawners** (developer tools, with their options on the Developer page) - spawn grenades, one for each of 41 NPCs, from raiders and synths to deathclaws and robots, and with their DLC the Automatron, Far Harbor and Nuka-World creatures: free recipes at a Chemistry Station (Explosives, five a craft). And the NPC Spawner pistol: a muzzle mod for any 10mm pistol, built at a weapons workbench, or a ready NPC Spawner 10mm that the Give button on the Developer page of SCISSORS' Mods Config page puts in your inventory, whose every shot spawns the NPC `SpawnerPistolNpc` names where it lands. Each spawns one leveled NPC who never starts a fight, takes every hit and can die: no essential or protected flag, no health change, no follower. `SpawnedNpcReaction` decides what he does once something attacks him: fight back, run away or stay passive.

## Install

Install the zip from [Releases](https://github.com/brunocatani/SCISSORS/releases/latest) with your mod manager.

### Requirements

- Fallout 4 VR `1.2.72.0` and [F4SEVR](https://f4se.silverlock.org/). SCISSORS refuses any other game version.
- [ROCK](https://github.com/brunocatani/ROCK) 1.0.4 or newer with its requirements. Without it the NPC features stay off.
- `SCISSORS.esp`, included with the mod, active in your load order. Without it wounds and stains stay off and the game's own blood remains.
- Optional: [Mods Config FO4 VR](https://www.nexusmods.com/games/fallout4/mods/110945), for SCISSORS' in-game settings page.
- Optional: [RPS UI Framework](https://github.com/brunocatani/RPS_UI_Framework), only for SCISSORS' diagnostic drawing.

### Files

A mod manager installs these into `Data`:

```text
F4SE/Plugins/SCISSORS.dll
SCISSORS.esp
Scripts/SCISSORS/SpawnMarker.pex
Textures/SCISSORS/
Meshes/SCISSORS/
Materials/SCISSORS/
ModsConfigFO4/Config/SCISSORS/spec.json
```

### Compatibility

- **The original SCISSORS mod** is a different, retired mod that this one replaces under the same name and DLL; remove it before installing.
- **An older ROCK** (0.92 or earlier, or any ROCK that does not serve the API SCISSORS was built for) leaves the NPC features off: `SCISSORS.log` says ROCK and SCISSORS do not match, and the game keeps running. Install matching versions.
- **Upgrading from ROCK 0.92:** ROCK no longer reads `NpcDynamicCollisions` or `BladePenetrationEnabled`, and SCISSORS never reads ROCK's settings. Blade penetration is set in `SCISSORS.toml`; NPC collision has no setting.
- **AnotherOne Brutal Death:** its death lines play at random, so a head shot can end in a long scream. With the SCISSORS Brutal Death Patch ([`SCISSORS_BrutalDeath.esp`](data/patches/BrutalDeath/SCISSORS_BrutalDeath.esp) in this repository, an ESL that is not part of the release zip; download it, install it as its own mod and load it after `BrutalDeath.esp`), the blow that killed picks the kind of line. A head shot, or a blow far past the health left, is silent. The neck, chest or upper spine gives a quiet death or a death rattle. The belly, pelvis or a limb gives a loud death, and so does any death but a head shot after an arm or leg was cut off. A death SCISSORS did not see (fire, a fall, a script) keeps the mod's random choice, and burning deaths stay with the mod's own lines. Brutal Death itself is still required; the patch changes only when its lines play.
- **Flying BRICKS:** tells SCISSORS when its armor held a round, which then leaves no wound, and what a lethal hit dealt by its own force, so a head shot's wound and push match the round and not the health it took.
- **Modded blades:** the vanilla switchblade, combat knife, machete, Chinese officer sword, revolutionary sword and Shishkebab are recognized by form and blade shape. A knife, sword or spear from another mod is measured from its own shape: a weapon with a blade cuts, one whose blade reaches 43 cm past the grip also severs, and one with a point also stabs and penetrates. Other weapons strike with their whole body and never penetrate.

## Configuration

SCISSORS reads two files under your Windows Documents folder:

```text
My Games/Fallout4VR/Mods_Config/SCISSORS/SCISSORS.toml
My Games/Fallout4VR/Mods_Config/SCISSORS/SCISSORS_Developer.toml
```

SCISSORS creates `SCISSORS.toml` from its compiled defaults when it is missing, and at every start adds options a new version brings, with their defaults. Each option has its help above it as `##` lines, which SCISSORS rewrites; your own notes on single-`#` lines above an option stay with it. An option SCISSORS no longer reads moves to a commented block at the end of the file. The developer file is optional, holds only options changed from their defaults, and is removed when none remain. Both reload while the game runs, and changes apply on the next frame. A value of the wrong type is logged with its line, and that option keeps its last value.

With Mods Config FO4 VR installed, SCISSORS has a page in its menu that edits both files in place. Each change shows in the game as you make it, before you save; Discard or closing the menu puts the files' values back. The **Developer** page under it edits `SCISSORS_Developer.toml` and writes only the options that differ from their defaults. Without Mods Config, SCISSORS works the same and reads only its files.

`SCISSORS.toml`:

| Setting | Default | Purpose |
| --- | --- | --- |
| `BloodEffects` | `true` | Blood and wounds, the heaviest option. Off leaves only the game's own blood, fixed or untouched by `GameBloodFixes`. |
| `GameBloodFixes` | `true` | With `BloodEffects` off: the game's own blood stays, covers heads and necks and lands as splats. Off leaves it exactly as the game makes it. `BloodEffects` always includes these fixes. |
| `SaveBlood` | `false` | Blood and wounds on NPCs, weapons and the world are written into your save and come back after a load. Off writes nothing, and a load starts without them. |
| `WeaponAndHandBlood` | `false` | Your weapons and your hands get bloody. Off they stay clean; NPCs and the world still take blood. |
| `BladePenetrationEnabled` | `true` | Blade penetration. Turning it off releases an embedded blade. |
| `ActiveRagdollShotImpacts` | `true` | A shot or blow pushes the limb it struck and the body flinches, and a vanilla bullet pushes what it hits as hard as its caliber does (Flying BRICKS sets those forces itself when it is loaded). |
| `ActiveRagdollShotStumbles` | `true` | With shot impacts, a hard enough hit also staggers the NPC along the hit. How is the developer option `ActiveRagdollAuthoredReactions`. |
| `HeldNpcCostsActionPoints` | `false` | Holding a living NPC drains Action Points. |

`SCISSORS_Developer.toml`:

| Setting | Default | Purpose |
| --- | --- | --- |
| `HeldNpcFacesPlayer` | `false` | A held NPC turns to face you while your hand takes him along. Off he keeps the way he was facing. |
| `ActiveRagdollAuthoredReactions` | `true` | Which of the two answers to a hard enough hit runs. On: the game's own stagger and hit reaction animations, chosen by the push. Off: SCISSORS' procedural stagger (steps, lean, bend, a hand to the wound, a struck arm hanging). |
| `RagdollReactionStrength` | `1.0` | Every reaction reads a hit's damage times this (0 to 10). The damage the NPC takes stays the same. |
| `RagdollDeathSpasmChance` | `0.75` | The chance that a dying NPC fights death once down (0 to 1): curling up, kicking, trying to rise or crawl, weakening until he lies still. Belly, pelvis and limb wounds, or a lost limb, fight for 6 to 14 seconds, neck and chest wounds for 3 to 7; a head shot or a blow far past his health kills at once. |
| `RagdollDeathThrow` | `0.2` | How much of the game's throw along a killing blow a body keeps, for every NPC and every weapon (0 to 1; 1 is all of it). |
| `SpawnedNpcReaction` | `2` | What an NPC from a spawn grenade or the NPC Spawner pistol does once attacked. 0 fights back, 1 runs away, 2 stays passive and never fights. Applies the next time one is attacked. |
| `SpawnerPistolNpc` | `0` | Which NPC the NPC Spawner pistol spawns, by number (0 to 40; the list is on the Mods Config Developer page): 0 Raider, 2 Gunner, 7 Synth, 8 Super Mutant, 11 Feral Ghoul, 12 Deathclaw, 26 Sentry Bot, and from 27 the DLC NPCs, which need their DLC. Applies to the next shot. |
| `RagdollStumbleForce` | `1.0` | How hard a hit pushes an NPC off balance (0 to 3). |
| `RagdollFlinch` | `1.0` | How far the rest of the body gives way when one limb is hit (0 to 3). |
| `RagdollHunch` | `1.0` | How far a hit bends an NPC over, and how far a hit leg sinks them (0 to 3). Procedural stagger only. |
| `RagdollClutchChance` | `0.7` | The chance that a hit NPC's free hand goes to the wound (0 to 1). Procedural stagger only. |
| `RagdollDeathClutchChance` | `0.75` | The chance that a dying NPC's hand goes to the wound (0 to 1). |
| `CraterMeshCuts` | `false` | With blood, a crater from a heavy round or a close shotgun blast also cuts the skin and armour out of the NPC's mesh. |
| `DebugShowColliders` | `false` | Master switch for SCISSORS' diagnostic drawing, separate from ROCK's. It also marks submitted melee hits, and shows a supported blade's test shapes. Needs RPS UI Framework. |
| `DebugDrawNpcNativeColliders` | `false` | Native limbs: cyan with collision, blue without. |
| `DebugDrawNpcSupplementColliders` | `false` | SCISSORS' copies: magenta enabled, grey disabled. |
| `DebugDrawNpcColliderLabels` | `false` | NPC, bone and body labels with dimensions in game units. |
| `DebugInvincibleNpcs` | `false` | Testing wounds: hits deal no damage and never stagger or push. |
| `DebugPassiveNpcs` | `false` | No NPC notices you or fights. Sets the game's AI detection and combat AI off. |
| `DebugProfile` | `false` | Logs each system's time per frame, once per second. |
| `DebugTestbenchTelemetry` | `false` | Publishes melee contacts, strikes and blade entries to a shared-memory ring for recordings. |
| `FaceWoundLift` | `0.1` | How far a face wound stands off the skin, in game units (0 to 4). |
| `FaceWoundSeam` | `8.0` | How close to the neck seam, in game units (0 to 20), a body wound must be to run onto the head. |

[SCISSORS_example.toml](data/config/SCISSORS_example.toml) and [SCISSORS_Developer_example.toml](data/config/SCISSORS_Developer_example.toml) document every option with its table. They are references only, never files to install.

The log is `Documents/My Games/Fallout4VR/F4SE/SCISSORS.log`. When reporting a problem, include the weapon, the kind of NPC, the action that failed and the log from that game session.

## For mod authors

Other F4SE plugins can be told what SCISSORS does to an NPC, ask what it is doing to one, and tell it what a hit really was. The headers are in [include/SCISSORS](include/SCISSORS/) and need only the C++ standard library; [docs/api/Overview.md](docs/api/Overview.md) explains how to connect and links each interface's page.

## Building SCISSORS from source

### Prerequisites

- Windows x64 with Visual Studio 2022 (v143 toolset and a Windows SDK), with Desktop development with C++.
- CMake 4.2 or newer, which RPS Framework's build requires.
- [vcpkg](https://github.com/microsoft/vcpkg), with the `VCPKG_ROOT` environment variable pointing to it.
- Checkouts of [CommonLibF4VR](https://github.com/ArthurHub/CommonLibF4VR), [ROCK](https://github.com/brunocatani/ROCK), [RPS UI Framework](https://github.com/brunocatani/RPS_UI_Framework) and [RPS Framework](https://github.com/brunocatani/RPS_Framework).

SCISSORS uses C++23. vcpkg installs the other libraries from `vcpkg.json`.

### Build

First build RPS Framework from its own checkout. Its `custom-fast` preset stages the package SCISSORS links:

```powershell
cmake --preset custom-fast
cmake --build --preset custom-fast
```

Then copy [CMakeUserPresets.json.template](CMakeUserPresets.json.template) to `CMakeUserPresets.json`, which Git ignores, and set:

- `COPY_PLUGIN_BASE_PATH` to the mod folder the build deploys into (an MO2 mod folder or the game's `Data` folder);
- `COMMON_LIB_F4VR_PATH` to your CommonLibF4VR checkout;
- `ROCK_INCLUDE_DIR` and `RPSUI_INCLUDE_DIR` to the `include` directories of ROCK and RPS UI Framework;
- `RPSFramework_DIR` to `build-fast/stage/lib/cmake/RPSFramework` in your RPS Framework checkout.

From this repository's root:

```powershell
cmake --preset custom-fast
cmake --build build-fast --config Release --target SCISSORS
```

The build copies `SCISSORS.dll` and `.pdb` to `F4SE/Plugins` in that folder, and `SCISSORS.esp`, `Textures/SCISSORS`, the blood pool's mesh and material and the Mods Config page (`data/mod`) to its root. It copies but never deletes, so remove renamed textures by hand.

### Tests

Tests share `build-fast` but are built only on request:

```powershell
cmake --build build-fast --config Release --target build_tests
ctest --test-dir build-fast -C Release --output-on-failure
```

They cover the settings files, live preview and the example files, the Mods Config page against the settings catalog, melee and blade penetration policy, NPC collision sources, native transforms and leg IK.

### Release package

Your `CMakeUserPresets.json` also has a `custom-release` preset:

```powershell
cmake --preset custom-release
cmake --build build-release --config Release --target SCISSORS
```

This writes a release's two files to `build-release/package`: a `.zip` that installs as it is, holding only `F4SE/Plugins/SCISSORS.dll`, `SCISSORS.esp`, `Textures/SCISSORS/`, the blood pool's mesh and material and `ModsConfigFO4/Config/SCISSORS/spec.json`, and this readme beside it. It publishes nothing.

### Blood art

`data/plugin` is the Spriggit source of `SCISSORS.esp`; rebuild the plugin from it with Spriggit. [tools/build_blood_art.py](tools/build_blood_art.py) generates the texture sets and needs Pillow, NumPy and DirectXTex `texconv`.

### Source layout

| Path | Contents |
| --- | --- |
| [data/mod](data/mod/) | Game data for the mod package: the Mods Config FO4 VR page (`ModsConfigFO4/Config/SCISSORS/spec.json`) |
| [data/config](data/config/) | Example settings files, references only (regenerate with `ScissorsConfigurationTests --write-examples data/config`) |
| [data/plugin](data/plugin/), [data/Textures](data/Textures/), `data/SCISSORS.esp` | Plugin source, blood art and the built plugin |
| `src/Main.cpp` | F4SE Query and Load, the ROCK connection and callback wiring |
| [include/SCISSORS](include/SCISSORS/), `src/Provider.cpp`, [docs/api](docs/api/) | The public API (Events, Actors, Hits), its provider and its pages |
| `src/NpcCollision.cpp`, `src/Havok.cpp` | NPC limb tracking and SCISSORS' own collision bodies |
| `src/PowerArmor.cpp`, `src/PowerArmorShells.h`, [tools/build_power_armor_shells.py](tools/build_power_armor_shells.py) | Power armor wearers: suit hulls (generated from the vanilla frame and T-60 meshes) and the hand latch |
| `src/PhysicalMelee.cpp`, `src/NativeMeleeBridge.cpp` | Physical melee and its native hit hooks |
| `src/BladePenetration.cpp`, `src/BladePolicy.h` | Blade profiles and penetration |
| `src/ActiveRagdoll.cpp`, `src/RagdollImpacts.cpp`, `src/ShotStumbles.cpp` | Active ragdoll and shot reactions |
| `src/HeldActors.cpp`, `src/ActorMovement.cpp` | Held NPC behaviour and the native knockdown push |
| `src/Blood.cpp`, `src/Decals.cpp`, `src/ActorHits.cpp` | Wounds, blood and the hit hook |
| `src/CorpseInteraction.cpp`, `src/CorpseEquipment.cpp`, `src/ActorEffects.cpp` | Corpse selection and equipment, grenade effects |
| `src/DeathVoices.cpp`, [data/patches/BrutalDeath](data/patches/BrutalDeath/), [tools/build_brutal_death_patch.py](tools/build_brutal_death_patch.py) | Death lines chosen by the killing blow, and the Brutal Death patch with its builder |
| `src/SpawnedNpcs.cpp`, [tools/build_spawners.py](tools/build_spawners.py), [tools/spawners](tools/spawners/) | NPC spawners: their settings, records builder and marker script source |
| `src/ConfigurationCatalog.h`, `src/Configuration.cpp` | The settings catalog, the settings files (RPS Framework's `RPS::Settings`), their table layout, and the live preview layer |
| `src/ModsConfigClient.cpp`, `src/ModsConfigFO4Api.h` | SCISSORS' client of Mods Config FO4 VR (live preview, Save, menu events); `ModsConfigFO4Api.h` is Mods Config's header, copied as is |
| [tests](tests/) | Tests |
| [cmake](cmake/) | Release packaging |

## License

[GNU GPL v3 only (GPL-3.0-only)](LICENSE).
