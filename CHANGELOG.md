# Changelog

## v0.2.0

SCISSORS' first release. It replaces the NPC features that used to live inside
ROCK 0.92, and the original SCISSORS mod of the same name: remove that mod
before installing.

### Added

- Public API for other mods (`include/SCISSORS`, `docs/api`): events for what
  SCISSORS does to an NPC (held, stabbed, struck, hit by a throw, severed,
  bleeding out, knocked down), queries for an NPC's current state, and notes
  by which a damage mod says what a hit really was.
- NPC collision: hands and held weapons stop against NPCs near you, including
  animated limbs the game leaves without collision.
- Heavy actors and power armor: robots, turrets, large creatures and NPCs in
  power armor keep solid collision that follows their animation. You can hold
  on to them, but not move them.
- Blood and wounds: every hit leaves a wound shaped by what struck (a cut, a
  puncture, a blunt split, a bullet wound, a burn) and throws blood that flies
  and stains the surfaces it lands on, near or far. It goes on top of the
  game's own blood effects, whose spray also stains where its squirts land.
  A wound that opens an artery jets blood with the heartbeat for up to ten
  seconds, even after a killing blow, and lost limbs jet too. Blood that falls
  on the NPC soaks into him and runs down his body before dripping off. With
  `SaveBlood` on, blood lasts across saves.
- Game blood fixes: with `BloodEffects` off, `GameBloodFixes` (on by default)
  keeps the game's own blood and fixes it. Its marks on NPCs stay instead of
  fading or giving way to newer ones, cover heads and necks, and land as splats
  instead of streaks. With both off the game's blood is untouched.
- Blade penetration: supported and measured blades stab in tip first, slide
  along their axis, and can be left lodged in an NPC.
- Physical melee: only a moving weapon or free hand that touches
  an NPC damages them, judged by its real speed at the point of contact and by
  the hand's own swing. Blades cut with the edge and stab with the point; the
  flat of a blade, a club and a gun's bash bruise, and split the skin only when
  struck hard. A fast edge-first slash with a sword, a machete or another long
  blade across a limb or the neck severs it, and a hard blow to the head with a
  club as heavy as the Super Sledge bursts it; knives and everything else you
  strike with leave heads and limbs on. An NPC who loses an arm or a leg bleeds
  to death.
- Active ragdoll: the limbs of NPCs and creatures near you
  become physical bodies pulled toward their animation, so hands, weapons and
  shots push them while they keep acting. A hit makes them flinch, and a
  harder one staggers them along the hit: by the game's own stagger and hit
  reaction animations, chosen by the side the push came from, its size and
  the limb it landed on, or by SCISSORS' own procedural stagger (the
  developer option `ActiveRagdollAuthoredReactions` picks which).
  A killed NPC drops limp and may fight death on the ground, and the game's
  throw along a killing blow is cut for every NPC. His legs fold all the way
  as he goes down, so he no longer springs back up off his knees.
- Held NPCs: grab and lead a living NPC by a limb.
- Thrown objects hurt the NPCs they hit.
- Corpses: take worn equipment from a dead NPC with ROCK's far grab, and hold a
  corpse's bodies and detached parts.
- Grenades: NPC proximity triggers and direct-impact damage.
- Death lines chosen by the killing blow, for AnotherOne Brutal Death through
  the SCISSORS Brutal Death Patch, an ESL in the repository under
  `data/patches/BrutalDeath`.
- Developer tools: NPC spawners. Spawn grenades for 41 base-game and DLC NPCs,
  and the NPC Spawner pistol, a 10mm muzzle mod (or a ready NPC Spawner 10mm
  from the Give button on the Mods Config Developer page). The NPC never starts
  a fight, takes every hit and can die.
- Settings are in `SCISSORS.toml` in
  `Documents\My Games\Fallout4VR\Mods_Config\SCISSORS\` and apply while the game
  runs: blood and wounds, blood on your weapons and hands, blade penetration,
  shot impacts and stumbles, and whether holding an NPC costs Action Points.
- A settings page in Mods Config FO4 VR covering every option of
  `SCISSORS.toml`, with a Developer page for `SCISSORS_Developer.toml` under it. Each change shows in the game as you make it,
  before you save; Discard or closing the menu puts the files' values back.
  SCISSORS works the same without Mods Config.
