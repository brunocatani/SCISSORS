"""Write the SCISSORS Spawn Grenades addon (SCISSORS_SpawnGrenades.esp) as a Spriggit YAML project.

Each NPC in NPCS gets one grenade chain:
    WEAP grenade -> PROJ -> EXPL -> ACTI marker (SCISSORS:SpawnGrenadeMarker) -> NPC_.
The NPC_ templates every trait, stat, inventory, script, package and keyword from the vanilla
leveled actor but not its factions or AI data: those are this record's own, so the spawned actor
is only in the neutral SCISSORS_SpawnedFaction and Unaggressive. He is not essential, not protected
and keeps his own health, so he never starts a fight, takes every hit and can die. What he does once
attacked is SCISSORS' SpawnedNpcReaction, which SCISSORS writes into the actor value
SCISSORS_SpawnedNpcReaction (local 0x800, src/SpawnedNpcs.cpp) on the player and the marker script
reads (tools/spawn_grenades/SCISSORS/SpawnGrenadeMarker.psc).

Each grenade is a free Chemistry Station recipe in the Explosives category, five a craft.
The addon masters the three creature DLCs, so it is its own plugin, never part of SCISSORS.esp.
It is flagged ESL: every record's local ID is in the light range.

usage: build_spawn_grenades.py <output Spriggit directory>
then:  Spriggit deserialize (YAML -> data/patches/SpawnGrenades/SCISSORS_SpawnGrenades.esp)
"""
import json
import shutil
import sys
from pathlib import Path

MOD = "SCISSORS_SpawnGrenades.esp"
MASTERS = ["Fallout4.esm", "DLCRobot.esm", "DLCCoast.esm", "DLCNukaWorld.esm"]

# (key, display name, vanilla leveled actor or list it templates)
NPCS = [
    ("Raider", "Raider", "23D8C6:Fallout4.esm"),                 # LvlRaiderMixed
    ("RaiderPowerArmor", "Raider Power Armor", "1533A7:Fallout4.esm"),
    ("Gunner", "Gunner", "23D8CB:Fallout4.esm"),                 # LvlGunnerMixed
    ("Triggerman", "Triggerman", "083AD6:Fallout4.esm"),
    ("ChildrenOfAtom", "Children of Atom", "02FB88:Fallout4.esm"),
    ("BoSSoldier", "BoS Soldier", "23D8D2:Fallout4.esm"),        # LvlBoSSoldier_MixedArmor_MixedWeapon
    ("BoSPowerArmor", "BoS Power Armor", "16015F:Fallout4.esm"),  # LvlBoSSoldier_PowerArmor_Auto
    ("Synth", "Synth", "07533A:Fallout4.esm"),
    ("SuperMutant", "Super Mutant", "23D8C4:Fallout4.esm"),      # LvlSupermutantMixed
    ("SuperMutantBehemoth", "Super Mutant Behemoth", "12B97D:Fallout4.esm"),  # LCharSMBehemoth
    ("MutantHound", "Mutant Hound", "0948B3:Fallout4.esm"),
    ("FeralGhoul", "Feral Ghoul", "075337:Fallout4.esm"),
    ("Deathclaw", "Deathclaw", "075338:Fallout4.esm"),
    ("YaoGuai", "Yao Guai", "0B3D7E:Fallout4.esm"),
    ("Mirelurk", "Mirelurk", "19DDD9:Fallout4.esm"),             # LvlMirelurkAll
    ("MirelurkKing", "Mirelurk King", "0FABCD:Fallout4.esm"),
    ("MirelurkQueen", "Mirelurk Queen", "1184DF:Fallout4.esm"),
    ("Radscorpion", "Radscorpion", "020B88:Fallout4.esm"),
    ("Radstag", "Radstag", "090E57:Fallout4.esm"),
    ("Molerat", "Mole Rat", "0342C9:Fallout4.esm"),
    ("Radroach", "Radroach", "16CA44:Fallout4.esm"),
    ("Bloatfly", "Bloatfly", "03320A:Fallout4.esm"),
    ("Stingwing", "Stingwing", "07BB0D:Fallout4.esm"),
    ("Protectron", "Protectron", "106B07:Fallout4.esm"),
    ("MrGutsy", "Mr. Gutsy", "0E9293:Fallout4.esm"),
    ("Assaultron", "Assaultron", "0EF3F2:Fallout4.esm"),
    ("SentryBot", "Sentry Bot", "0F8617:Fallout4.esm"),
    ("Robobrain", "Robobrain", "00247D:DLCRobot.esm"),
    ("MechProtectron", "Rust Devil Protectron", "0026ED:DLCRobot.esm"),
    ("Angler", "Angler", "009590:DLCCoast.esm"),
    ("FogCrawler", "Fog Crawler", "00A2D4:DLCCoast.esm"),
    ("Gulper", "Gulper", "02793A:DLCCoast.esm"),
    ("HermitCrab", "Hermit Crab", "04B34F:DLCCoast.esm"),
    ("Gatorclaw", "Gatorclaw", "023432:DLCNukaWorld.esm"),
    ("Disciple", "Disciple Raider", "00DBD9:DLCNukaWorld.esm"),
    ("Operator", "Operator Raider", "00DBDB:DLCNukaWorld.esm"),
    ("Pack", "Pack Raider", "00DBDC:DLCNukaWorld.esm"),
    ("Nukatron", "Nukatron", "01F5F9:DLCNukaWorld.esm"),
    ("Novatron", "Novatron", "01FAF8:DLCNukaWorld.esm"),
    ("Galactron", "Galactron", "03290A:DLCNukaWorld.esm"),
    ("MrFrothy", "Mr. Frothy", "03299F:DLCNukaWorld.esm"),
]

# Template flags: every part but Factions (0x4), AI Data (0x10) and the unused 0x40.
USE_TEMPLATE_ACTORS = 0x1FFF & ~0x4 & ~0x10 & ~0x40
TEMPLATE_SLOTS = [
    "TraitTemplate", "StatsTemplate", "SpellListTemplate", "AiPackagesTemplate",
    "BaseDataTemplate", "InventoryTemplate", "ScriptTemplate", "DefPackListTemplate",
    "AttackDataTemplate", "KeywordsTemplate",
]
WORKBENCH_CHEMLAB = "102158:Fallout4.esm"
RECIPE_CATEGORY_EXPLOSIVES = "245F1A:Fallout4.esm"
HUMAN_RACE = "013746:Fallout4.esm"  # placeholder: the traits template supplies the race

REACTION_ID = 0x800  # SCISSORS_SpawnedNpcReaction, read by src/SpawnedNpcs.cpp
FACTION_ID = 0x801
FIRST_CHAIN_ID = 0x802
CHAIN_SIZE = 6


def fk(form_id: int) -> str:
    return f"{form_id:06X}:{MOD}"


class Writer:
    def __init__(self, out: Path):
        self.out = out

    def record(self, folder: str, edid: str, form_id: int, text: str) -> None:
        path = self.out / folder / f"{edid} - {form_id:06X}_{MOD}.yaml"
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="ascii", newline="\n")

    def header(self, record_count: int) -> None:
        masters = "".join(f"  - Master: {m}\n    FileSize: 0\n" for m in MASTERS)
        (self.out / "RecordData.yaml").write_text(f"""SpriggitSource:
  PackageName: Spriggit.Yaml.Fallout4
  Version: 0.40
ModKey: {MOD}
GameRelease: Fallout4VR
ModHeader:
  Flags:
  - Small
  Stats:
    Version: 0.95
    NumRecords: {record_count}
    NextFormID: {FIRST_CHAIN_ID + len(NPCS) * CHAIN_SIZE}
  Author: SCISSORS
  Description: Grenades that spawn NPCs who never start a fight, take every hit and can die. SCISSORS' SpawnedNpcReaction decides what they do when attacked. Requires SCISSORS.
  MasterReferences:
{masters}  INTV: 0x01000000
""", encoding="ascii", newline="\n")
        (self.out / "spriggit-meta.json").write_text(json.dumps({
            "PackageName": "Spriggit.Yaml.Fallout4", "Version": "0.40",
            "Release": "Fallout4VR", "ModKey": MOD}, indent=2), encoding="ascii", newline="\n")


def shared(w: Writer) -> None:
    w.record("ActorValueInformation", "SCISSORS_SpawnedNpcReaction", REACTION_ID, f"""FormKey: {fk(REACTION_ID)}
EditorID: SCISSORS_SpawnedNpcReaction
Description:
  TargetLanguage: English
  Value: ''
DefaultValue: 2
Type: Variable
""")
    w.record("Factions", "SCISSORS_SpawnedFaction", FACTION_ID, f"""FormKey: {fk(FACTION_ID)}
EditorID: SCISSORS_SpawnedFaction
Name:
  TargetLanguage: English
  Value: Spawned
Flags: []
""")


def chain(w: Writer, index: int, key: str, name: str, template: str) -> None:
    npc, acti, expl, proj, weap, cobj = range(FIRST_CHAIN_ID + index * CHAIN_SIZE,
                                               FIRST_CHAIN_ID + (index + 1) * CHAIN_SIZE)
    pre = f"SCISSORS_SpawnGrenade_{key}"
    slots = "".join(f"  {slot}: {template}\n" for slot in TEMPLATE_SLOTS)

    w.record("Npcs", f"{pre}_Actor", npc, f"""FormKey: {fk(npc)}
EditorID: {pre}_Actor
Level:
  MutagenObjectType: NpcLevel
  Level: 1
UseTemplateActors: {USE_TEMPLATE_ACTORS}
Factions:
- Faction: {fk(FACTION_ID)}
  Rank: 0
DefaultTemplate: {template}
TemplateActors:
{slots}Race: {HUMAN_RACE}
Aggression: Unaggressive
Confidence: Average
EnergyLevel: 50
Responsibility: NoCrime
Assistance: HelpsNobody
HeightMin: 1
HeightMax: 1
Weight:
  Thin: 0.5
  Muscular: 0.5
""")

    w.record("Activators", f"{pre}_Marker", acti, f"""FormKey: {fk(acti)}
MajorRecordFlagsRaw: 8388608
EditorID: {pre}_Marker
Fallout4MajorRecordFlags:
- 0x800000
VirtualMachineAdapter:
  Scripts:
  - Name: SCISSORS:SpawnGrenadeMarker
    Properties:
    - MutagenObjectType: ScriptObjectProperty
      Name: ActorToSpawn
      Object: {fk(npc)}
    - MutagenObjectType: ScriptObjectProperty
      Name: Reaction
      Object: {fk(REACTION_ID)}
ObjectBounds:
  First: -68, -75, 0
  Second: 68, 75, 21
Model:
  File: Markers\\Marker_FactionI.nif
  Data: 0x0400000000000000000000000000000000000000
MarkerColor: '#00CC4C33'
Flags: []
MajorFlags:
- IsMarker
""")

    w.record("Explosions", f"{pre}_Explosion", expl, f"""FormKey: {fk(expl)}
EditorID: {pre}_Explosion
PlacedObject: {fk(acti)}
VerticalOffsetMult: 0.1
Flags:
- 0x1
- AlwaysUsesWorldOrientation
- IgnoreImageSpaceSwap
SoundLevel: Normal
""")

    w.record("Projectiles", f"{pre}_Projectile", proj, f"""FormKey: {fk(proj)}
EditorID: {pre}_Projectile
ObjectBounds:
  First: -1, -7, -2
  Second: 2, 4, 2
Model:
  File: Weapons\\Grenade\\PulseGrenadeProjectile.nif
  Data: 0x0400000000000000000000000000000000000000
Destructible:
  Data:
    Health: 5
    DESTCount: 1
  Stages:
  - Flags:
    - Disable
    - Destroy
    Explosion: 0E574F:Fallout4.esm
Unused: '[]'
Flags:
- Explosion
Type: Missile
Gravity: 0.5
Speed: 1400
Range: 15000
MuzzleFlash: 004B29:Fallout4.esm
ExplosionAltTriggerTimer: 1
Explosion: {fk(expl)}
MuzzleFlashDuration: 0.05
FadeDuration: 0.5
CollisionRadius: 5
Lifetime: 100
RelaunchInterval: 0.25
CollisionLayer: 088766:Fallout4.esm
MuzzleFlashModel: Effects\\MuzMachineGun01.nif
TextureFilesHashes: 0x0400000000000000000000000000000000000000
SoundLevel: 1
""")

    w.record("Weapons", pre, weap, f"""FormKey: {fk(weap)}
EditorID: {pre}
ObjectBounds:
  First: -1, -7, -2
  Second: 2, 4, 2
PreviewTransform: 12EF94:Fallout4.esm
Name:
  TargetLanguage: English
  Value: 'Spawn Grenade: {name}'
Model:
  File: Weapons\\Grenade\\PulseGrenadeInstitute.nif
  Data: 0x0400000000000000000000000000000000000000
EquipmentType: 046AAC:Fallout4.esm
Keywords:
- 0F4AEA:Fallout4.esm
- 10C415:Fallout4.esm
- 1CC46A:Fallout4.esm
- 04C922:Fallout4.esm
Description:
  TargetLanguage: English
  Value: ''
Speed: 1
ReloadSpeed: 1
Reach: 1
MinRange: 1000
MaxRange: 2000
DamageOutOfRangeMult: 1
Flags:
- CritEffectOnDeath
AnimationType: Grenade
Weight: 0.5
BaseDamage: 0
SoundLevel: Silent
AttackFailSound: 01DACD:Fallout4.esm
UnequipSound: 1526AC:Fallout4.esm
AnimationAttackSeconds: 1.8333334
ActionPointCost: 20
Stagger: None
Unknown3: 2139095039
ExtraData:
  AnimationFireSeconds: 0.7
  RumbleLeftMotorStrength: 0.1
  RumbleRightMotorStrength: 0.3
  RumbleDuration: 0.15
  AnimationReloadSeconds: 2.3333
  SightedTransitionSeconds: 0.25
  NumProjectiles: 1
  ProjectileOverride: {fk(proj)}
CritDamageMult: 2
CritChargeBonus: 1
ImpactDataSet: 0E41E6:Fallout4.esm
Zoom: 04B246:Fallout4.esm
""")

    w.record("ConstructibleObjects", f"{pre}_Recipe", cobj, f"""FormKey: {fk(cobj)}
EditorID: {pre}_Recipe
Description:
  TargetLanguage: English
  Value: 'Spawns a {name} who never starts a fight.'
CreatedObject: {fk(weap)}
WorkbenchKeyword: {WORKBENCH_CHEMLAB}
Categories:
- {RECIPE_CATEGORY_EXPLOSIVES}
CreatedObjectCounts:
- Count: 5
  Priority: 0
""")


def main() -> None:
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    out = Path(sys.argv[1])
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    w = Writer(out)
    shared(w)
    for index, (key, name, template) in enumerate(NPCS):
        chain(w, index, key, name, template)
    w.header(2 + len(NPCS) * CHAIN_SIZE)
    print(f"{len(NPCS)} grenades written to {out}")


if __name__ == "__main__":
    main()
