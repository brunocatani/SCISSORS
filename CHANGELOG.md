# Changelog

## Unreleased

### Fixed

- The game's own blood effects on NPC hits play again, the red flesh spray
  included; the setting that hid them is gone.
- Blood drops land where they are seen fall: in crowded places they hung in the
  air for up to a second and their stains appeared late.
- The game's blood spray now leaves its stains where its squirts land.
- Arterial wounds jet again: no wound had jetted since the stream jets were
  added. A jet keeps beating through its fade even when the blow kills.
- Blood drops show on the ground: small drops were hidden wherever a floor is
  drawn a little off its collision, and faded out with distance everywhere.

### Added

- Blood lands on the NPC it came from: a weakening jet, a wound's gush and
  drips fall onto his body, soak it and run down him before dripping off.

### Changed

- The patch for AnotherOne Brutal Death is its own download, the SCISSORS
  Brutal Death Patch, and is now an ESL, so it takes no full plugin slot.

## 1.0.0

First release. This SCISSORS replaces the NPC features that used to live inside
ROCK 0.92, and the original SCISSORS mod of the same name: remove that mod
before installing.

### Added

- NPC collision: hands and held weapons stop against NPCs near you, including
  animated limbs the game leaves without collision.
- Heavy actors and power armor: robots, turrets, large creatures and NPCs in
  power armor keep solid collision that follows their animation. You can hold
  on to them, but not move them.
- Blood and wounds: every hit leaves a wound shaped by what struck (a cut, a
  puncture, a blunt split, a bullet wound, a burn) and throws blood that flies
  and stains the surfaces it lands on, on top of the game's own blood. Lost
  limbs jet blood, and blood lasts across saves.
- Blade penetration: supported and measured blades stab in tip first, slide
  along their axis, and can be left lodged in an NPC.
- Physical melee (experimental): only a moving weapon or free hand that touches
  an NPC damages them, judged by its real speed at the point of contact. A fast
  edge-first slash across a limb or the neck severs it, and an NPC who loses an
  arm or a leg bleeds to death.
- Active ragdoll (experimental): the limbs of NPCs and creatures near you
  become physical bodies pulled toward their animation, so hands, weapons and
  shots push them while they keep acting. Hits make them flinch and stumble,
  and a dying NPC fights the fall.
- Held NPCs: grab and lead a living NPC by a limb.
- Thrown objects hurt the NPCs they hit.
- Corpses: take worn equipment from a dead NPC with ROCK's far grab, and hold a
  corpse's bodies and detached parts.
- Grenades: NPC proximity triggers and direct-impact damage.
- Death lines chosen by the killing blow, with the optional patch for AnotherOne
  Brutal Death in `data/patches/BrutalDeath`.
- Settings are in `SCISSORS.toml` and `SCISSORS_Developer.toml` in
  `Documents\My Games\Fallout4VR\Mods_Config\SCISSORS\` and apply while the game
  runs. The first start carries the options changed in earlier INI files over
  and deletes them.
- A settings page in Mods Config FO4 VR covering every option of
  `SCISSORS.toml`, with a Developer page for `SCISSORS_Developer.toml` under it. Each change shows in the game as you make it,
  before you save; Discard or closing the menu puts the files' values back.
  SCISSORS works the same without Mods Config.
