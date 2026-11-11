# Changelog

## Unreleased

First release of the new SCISSORS. It takes over every NPC feature that used to
live in ROCK and adds many more. It replaces the original SCISSORS mod, a
different and retired mod with the same name and DLL; remove that one first.

### Requirements

- Fallout 4 VR 1.2.72.0 and F4SEVR.
- ROCK 1.0 with its requirements. Without ROCK the NPC features stay off; an
  older ROCK stops the game at the main menu with an error box naming the
  mismatch.
- `SCISSORS.esp`, included, active in your load order (wounds and stains).
- Optional: RobCo PALM for the settings pages, RPS UI Framework for
  diagnostic drawing.

### Added

- **NPC collision.** Your hands and held weapons stop against NPCs within 240
  game units, including animated limbs the game leaves without collision.
- **Heavy actors.** Robots, turrets and large creatures (deathclaws, yao guai,
  brahmin, behemoths, mirelurk queens and any race the game sizes large) keep
  solid collision that follows their animation. Your hand can hold on anywhere
  and goes along with them; they are far too heavy to move.
- **Power armor.** A living NPC in power armor collides with the whole suit,
  shaped like the frame and the armor pieces he wears. Grab the suit anywhere
  and your hand holds on. A dead wearer falls as the game's ragdoll; only a
  player in power armor can drag him.
- **Blood and wounds.** Every hit on an NPC leaves a wound shaped by its cause
  (a cut along the swing, a puncture, a blunt split, a bullet wound, a burn) and
  throws blood that flies, falls and stains the surfaces it lands on, on top of
  the game's own blood. Wounds reach the face and run across the neck seam.
  Wounds stay while this is on. Machines and Gen 1-2 synths do not bleed.
- **Blade penetration.** The switchblade, combat knife, machete, Chinese officer
  sword, revolutionary sword and Shishkebab enter an NPC tip first, slide in
  against friction, can come out the far side and come out when withdrawn.
  Pull your hand well off the blade's line and it tears out. Let go of a blade
  that is in him and it stays lodged, moving with him, until you take it back.
- **Physical melee** (experimental, on by default). Only a weapon or free hand
  that actually touches an NPC damages him, judged by its real speed against
  his at the point of contact. Stabs, slashes, blunt blows, gun bashes and
  punches each have their own speed floor, and harder blows deal more. An edge
  drawn along the skin cuts even when slow. An edge-first slash fast enough
  severs a limb or the head through the game's own dismemberment; an NPC who
  loses an arm or a leg bleeds out within seconds.
- **Active ragdoll** (experimental, on by default). The limbs of nearby humans,
  ghouls, super mutants, synths, dogs and other small or medium creatures are
  physical bodies that the game's ragdoll motors pull toward the animation, so
  hands, weapons and the world push them while they keep walking and acting. A
  hit pushes the limb it struck, the body flinches, the NPC can stumble a few
  steps, and where it landed shapes his pose. Feet follow stairs and slopes, and
  arms pass through walls and furniture instead of catching on them.
- **Death falls.** A dying NPC fights the fall as his knees give way, may put a
  hand to the wound, and once down may fight death for several seconds:
  curling, kicking, trying to rise or crawl, weakening until he lies still. How
  long follows the killing blow; a head shot kills at once.
- **Caliber force.** A vanilla bullet pushes what it hits as hard as its caliber
  does, using Flying BRICKS' per-caliber forces (or Flying BRICKS itself when it
  is loaded).
- **Held NPCs.** Grab a living NPC's limb at close range. A calm NPC walks to
  keep that limb where it was, complains, and turns hostile after about seven
  seconds; followers do not mind. Pull a held foot too far or let go with a fast
  hand and he falls. Holding can drain Action Points (`HeldNpcCostsActionPoints`,
  off by default).
- **Thrown objects** you throw at an NPC hit him where they strike, through the
  game's own armor, difficulty and limb damage.
- **Corpses.** Take worn equipment from a dead NPC with ROCK's far grab, and
  hold a corpse's dynamic bodies and detached parts.
- **Grenades.** SCISSORS picks the hostile NPC that sets off a proximity device
  and applies a loose impact throwable's direct damage; ROCK keeps the fuse and
  the detonation.
- **AnotherOne Brutal Death patch** (optional, separate install): the blow that
  killed picks the kind of death line, so a head shot is silent instead of a
  long scream.

### Settings

- `SCISSORS.toml` and the optional `SCISSORS_Developer.toml` in
  `Documents\My Games\Fallout4VR\Mods_Config\SCISSORS\`, each option with its
  help above it. Both reload while the game runs.
- Upgrading from ROCK 0.92: ROCK no longer reads `npcDynamicCollisions` or
  `bBladePenetrationEnabled`; set `NpcDynamicCollisions` and
  `BladePenetrationEnabled` in `SCISSORS.toml`.
- Upgrading from a SCISSORS build that used `SCISSORS.ini`: the first start
  carries every option you changed into the TOML files and deletes the INIs.
- RobCo PALM's **SCISSORS** and **SCISSORS Dev** pages edit every setting in game.

### For mod authors

- SCISSORS publishes **Configuration 2.0** in `include/SCISSORS/Configuration.h`,
  found through `SCISSORS_GetConfiguration` in `SCISSORS.dll`. Major 1 is
  refused. See `docs/api/Configuration.md`.
