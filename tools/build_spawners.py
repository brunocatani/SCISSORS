"""Write SCISSORS' NPC spawners into SCISSORS.esp's Spriggit project (data/plugin/SCISSORS).

Spawn grenades: one per row of NPCS, each a chain WEAP grenade -> PROJ -> EXPL (placed object) -> ACTI
marker, and a free Chemistry Station recipe (Explosives, five a craft).

Spawner pistol: a muzzle mod for any vanilla 10mm pistol (attach point ap_gun_Muzzle, ma_10mm), built at
a weapons workbench. Like the vanilla suppressor it overrides the weapon's projectile (OMOD weapon
property 0x50, OverrideProjectile); that projectile explodes on impact and places the pistol's marker,
which spawns the NPCS row SCISSORS' SpawnerPistolNpc names.

Both markers run SCISSORS:SpawnMarker (tools/spawners/SCISSORS/SpawnMarker.psc). It looks the actor up by
plugin and form ID, so SCISSORS.esp masters only Fallout4.esm and a DLC row spawns nothing without that
DLC. It places him disabled, moves him out of every faction into SCISSORS_SpawnedFaction and makes him
Unaggressive before enabling him; what he does once attacked is SpawnedNpcReaction. SCISSORS writes both
settings into the actor values below on the player (src/SpawnedNpcs.cpp).

usage: build_spawners.py   (then rebuild data/SCISSORS.esp from data/plugin/SCISSORS with Spriggit)
"""
from pathlib import Path

MOD = "SCISSORS.esp"
OUT = Path(__file__).resolve().parent.parent / "data" / "plugin" / "SCISSORS"
PREFIX = "SCISSORS_Spawn"  # every record this tool owns; it rewrites only these files

# (key, display name, plugin, local form ID) of the vanilla leveled actor (or list) a row spawns.
# The row order is SpawnerPistolNpc's numbering: append new rows, never reorder.
NPCS = [
    ("Raider", "Raider", "Fallout4.esm", 0x23D8C6),                # LvlRaiderMixed
    ("RaiderPowerArmor", "Raider Power Armor", "Fallout4.esm", 0x1533A7),
    ("Gunner", "Gunner", "Fallout4.esm", 0x23D8CB),                # LvlGunnerMixed
    ("Triggerman", "Triggerman", "Fallout4.esm", 0x083AD6),
    ("ChildrenOfAtom", "Children of Atom", "Fallout4.esm", 0x02FB88),
    ("BoSSoldier", "BoS Soldier", "Fallout4.esm", 0x23D8D2),       # LvlBoSSoldier_MixedArmor_MixedWeapon
    ("BoSPowerArmor", "BoS Power Armor", "Fallout4.esm", 0x16015F),  # LvlBoSSoldier_PowerArmor_Auto
    ("Synth", "Synth", "Fallout4.esm", 0x07533A),
    ("SuperMutant", "Super Mutant", "Fallout4.esm", 0x23D8C4),     # LvlSupermutantMixed
    ("SuperMutantBehemoth", "Super Mutant Behemoth", "Fallout4.esm", 0x12B97D),  # LCharSMBehemoth
    ("MutantHound", "Mutant Hound", "Fallout4.esm", 0x0948B3),
    ("FeralGhoul", "Feral Ghoul", "Fallout4.esm", 0x075337),
    ("Deathclaw", "Deathclaw", "Fallout4.esm", 0x075338),
    ("YaoGuai", "Yao Guai", "Fallout4.esm", 0x0B3D7E),
    ("Mirelurk", "Mirelurk", "Fallout4.esm", 0x19DDD9),            # LvlMirelurkAll
    ("MirelurkKing", "Mirelurk King", "Fallout4.esm", 0x0FABCD),
    ("MirelurkQueen", "Mirelurk Queen", "Fallout4.esm", 0x1184DF),
    ("Radscorpion", "Radscorpion", "Fallout4.esm", 0x020B88),
    ("Radstag", "Radstag", "Fallout4.esm", 0x090E57),
    ("Molerat", "Mole Rat", "Fallout4.esm", 0x0342C9),
    ("Radroach", "Radroach", "Fallout4.esm", 0x16CA44),
    ("Bloatfly", "Bloatfly", "Fallout4.esm", 0x03320A),
    ("Stingwing", "Stingwing", "Fallout4.esm", 0x07BB0D),
    ("Protectron", "Protectron", "Fallout4.esm", 0x106B07),
    ("MrGutsy", "Mr. Gutsy", "Fallout4.esm", 0x0E9293),
    ("Assaultron", "Assaultron", "Fallout4.esm", 0x0EF3F2),
    ("SentryBot", "Sentry Bot", "Fallout4.esm", 0x0F8617),
    ("Robobrain", "Robobrain", "DLCRobot.esm", 0x00247D),
    ("MechProtectron", "Rust Devil Protectron", "DLCRobot.esm", 0x0026ED),
    ("Angler", "Angler", "DLCCoast.esm", 0x009590),
    ("FogCrawler", "Fog Crawler", "DLCCoast.esm", 0x00A2D4),
    ("Gulper", "Gulper", "DLCCoast.esm", 0x02793A),
    ("HermitCrab", "Hermit Crab", "DLCCoast.esm", 0x04B34F),
    ("Gatorclaw", "Gatorclaw", "DLCNukaWorld.esm", 0x023432),
    ("Disciple", "Disciple Raider", "DLCNukaWorld.esm", 0x00DBD9),
    ("Operator", "Operator Raider", "DLCNukaWorld.esm", 0x00DBDB),
    ("Pack", "Pack Raider", "DLCNukaWorld.esm", 0x00DBDC),
    ("Nukatron", "Nukatron", "DLCNukaWorld.esm", 0x01F5F9),
    ("Novatron", "Novatron", "DLCNukaWorld.esm", 0x01FAF8),
    ("Galactron", "Galactron", "DLCNukaWorld.esm", 0x03290A),
    ("MrFrothy", "Mr. Frothy", "DLCNukaWorld.esm", 0x03299F),
]

WORKBENCH_CHEMLAB = "102158:Fallout4.esm"
RECIPE_CATEGORY_EXPLOSIVES = "245F1A:Fallout4.esm"
AP_GUN_MUZZLE = "02249C:Fallout4.esm"
MUZZLE_PARENT_SLOT = "04B6E1:Fallout4.esm"  # as the vanilla 10mm muzzles
MA_10MM = "017E69:Fallout4.esm"

# Local IDs after the blood art's texture sets. src/SpawnedNpcs.cpp names the two values.
REACTION_ID = 0xC00         # SCISSORS_SpawnedNpcReaction
PISTOL_ROW_ID = 0xC01       # SCISSORS_SpawnerPistolNpc
FACTION_ID = 0xC02
PISTOL_IDS = range(0xC03, 0xC08)  # marker, explosion, projectile, muzzle mod, recipe
FIRST_GRENADE_ID = 0xC08
PISTOL_WEAPON_ID = 0xCD5  # after the 41 grenades; src/SpawnedNpcs.cpp names it
GRENADE_SIZE = 5
FOLDERS = ("ActorValueInformation", "Factions", "Activators", "Explosions", "Projectiles", "Weapons",
           "ObjectModifications", "ConstructibleObjects")


def fk(form_id: int) -> str:
    return f"{form_id:06X}:{MOD}"


def write(folder: str, edid: str, form_id: int, text: str) -> None:
    path = OUT / folder / f"{edid} - {form_id:06X}_{MOD}.yaml"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="ascii", newline="\n")


def actor_value(edid: str, form_id: int, default: int) -> None:
    write("ActorValueInformation", edid, form_id, f"""FormKey: {fk(form_id)}
EditorID: {edid}
Description:
  TargetLanguage: English
  Value: ''
DefaultValue: {default}
Type: Variable
""")


def marker(edid: str, form_id: int, spawn_properties: str) -> None:
    write("Activators", edid, form_id, f"""FormKey: {fk(form_id)}
MajorRecordFlagsRaw: 8388608
EditorID: {edid}
Fallout4MajorRecordFlags:
- 0x800000
VirtualMachineAdapter:
  Scripts:
  - Name: SCISSORS:SpawnMarker
    Properties:
{spawn_properties}    - MutagenObjectType: ScriptObjectProperty
      Name: Reaction
      Object: {fk(REACTION_ID)}
    - MutagenObjectType: ScriptObjectProperty
      Name: SpawnedFaction
      Object: {fk(FACTION_ID)}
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


def explosion(edid: str, form_id: int, placed: int) -> None:
    write("Explosions", edid, form_id, f"""FormKey: {fk(form_id)}
EditorID: {edid}
PlacedObject: {fk(placed)}
VerticalOffsetMult: 0.1
Flags:
- 0x1
- AlwaysUsesWorldOrientation
- IgnoreImageSpaceSwap
SoundLevel: Normal
""")


def grenade(index: int, key: str, name: str, plugin: str, local: int) -> None:
    acti, expl, proj, weap, cobj = range(FIRST_GRENADE_ID + index * GRENADE_SIZE,
                                         FIRST_GRENADE_ID + (index + 1) * GRENADE_SIZE)
    pre = f"{PREFIX}Grenade_{key}"
    marker(f"{pre}_Marker", acti, f"""    - MutagenObjectType: ScriptStringProperty
      Name: SpawnPlugin
      Data: {plugin}
    - MutagenObjectType: ScriptIntProperty
      Name: SpawnFormID
      Data: {local}
""")
    explosion(f"{pre}_Explosion", expl, acti)
    write("Projectiles", f"{pre}_Projectile", proj, f"""FormKey: {fk(proj)}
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
    write("Weapons", pre, weap, f"""FormKey: {fk(weap)}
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
    write("ConstructibleObjects", f"{pre}_Recipe", cobj, f"""FormKey: {fk(cobj)}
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


def pistol() -> None:
    acti, expl, proj, omod, cobj = PISTOL_IDS
    pre = f"{PREFIX}erPistol"
    plugins = "".join(f"      - {plugin}\n" for _, _, plugin, _ in NPCS)
    locals_ = "".join(f"      - {local}\n" for _, _, _, local in NPCS)
    marker(f"{pre}_Marker", acti, f"""    - MutagenObjectType: ScriptStringListProperty
      Name: TablePlugins
      Data:
{plugins}    - MutagenObjectType: ScriptIntListProperty
      Name: TableFormIDs
      Data:
{locals_}    - MutagenObjectType: ScriptObjectProperty
      Name: TableRow
      Object: {fk(PISTOL_ROW_ID)}
""")
    explosion(f"{pre}_Explosion", expl, acti)
    write("Projectiles", f"{pre}_Projectile", proj, f"""FormKey: {fk(proj)}
EditorID: {pre}_Projectile
ObjectBounds:
  First: 0, 0, 0
  Second: 0, 0, 0
Model:
  File: Effects\\DefaultTracerBeam.nif
  Data: 0x0400000000000000000000000000000000000000
Unused: '[]'
Flags:
- Explosion
Type: Missile
Gravity: 0
Speed: 10000
Range: 15000
MuzzleFlash: 004B29:Fallout4.esm
ExplosionAltTriggerTimer: 0
Explosion: {fk(expl)}
MuzzleFlashDuration: 0.05
FadeDuration: 0.5
CollisionRadius: 2
Lifetime: 10
RelaunchInterval: 0.25
CollisionLayer: 088766:Fallout4.esm
MuzzleFlashModel: Effects\\MuzPistolSmall01.nif
TextureFilesHashes: 0x0400000000000000000000000000000000000000
SoundLevel: 1
""")
    write("ObjectModifications", f"{pre}_Muzzle", omod, f"""MutagenObjectType: WeaponModification
FormKey: {fk(omod)}
EditorID: {pre}_Muzzle
Name:
  TargetLanguage: English
  Value: NPC Spawner
Description:
  TargetLanguage: English
  Value: Each shot spawns the NPC set in SCISSORS' SpawnerPistolNpc where it lands. He never starts a fight.
AttachPoint: {AP_GUN_MUZZLE}
AttachParentSlots:
- {MUZZLE_PARENT_SLOT}
TargetOmodKeywords:
- {MA_10MM}
Properties:
- MutagenObjectType: ObjectModFormLinkIntProperty<Weapon+Property>
  Property: OverrideProjectile
  Record: {fk(proj)}
  Value: 1
  FunctionType: Set
""")
    write("ConstructibleObjects", f"{pre}_Recipe", cobj, f"""FormKey: {fk(cobj)}
EditorID: {pre}_Recipe
Description:
  TargetLanguage: English
  Value: Each shot spawns the NPC set in SCISSORS' SpawnerPistolNpc where it lands.
CreatedObject: {fk(omod)}
""")


def pistol_weapon() -> None:
    """The NPC Spawner 10mm: the vanilla 10mm (Fallout4.esm 004822) as Spriggit reads it, with its own
    name instead of the instance naming rule's, and one default template whose muzzle is the spawner
    muzzle instead of mod_Null_Muzzle. SCISSORS' Mods Config button adds it to the player's inventory."""
    omod = PISTOL_IDS[3]
    includes = "".join(f"  - Mod: {mod}\n    DontUseAll: True\n" for mod in (
        "091FC4:Fallout4.esm",  # mod_10mm_Receiver_Standard
        "0231AB:Fallout4.esm",  # mod_10mm_Grip_Standard
        "100E27:Fallout4.esm",  # mod_10mm_Barrel_VeryShort
        "091FC2:Fallout4.esm",  # mod_10mm_Mag_Small
        "148409:Fallout4.esm",  # mod_10mm_Scope_SightsIron
        fk(omod)))
    keywords = "".join(f"- {k}:Fallout4.esm\n" for k in (
        "01F948", "04C7EA", "051748", "03ADB3", "04A0A0", "092A86", "017E69", "0D192E", "0F4AEA",
        "0CF786", "10C485", "03D40B", "1C9E78"))
    write("Weapons", f"{PREFIX}erPistol_Weapon", PISTOL_WEAPON_ID, f"""FormKey: {fk(PISTOL_WEAPON_ID)}
MajorRecordFlagsRaw: 1073741824
EditorID: {PREFIX}erPistol_Weapon
Fallout4MajorRecordFlags:
- 0x40000000
PreviewTransform: 248AB9:Fallout4.esm
Name:
  TargetLanguage: English
  Value: NPC Spawner 10mm
Model:
  File: Weapons\\10mmPistol\\10mmRecieverDummy.nif
  Data: 0x0400000000000000000000000000000000000000
EquipmentType: 04334D:Fallout4.esm
BlockBashImpactDataSet: 0183FF:Fallout4.esm
AlternateBlockMaterial: 077251:Fallout4.esm
PickUpSound: 034922:Fallout4.esm
PutDownSound: 01F5C1:Fallout4.esm
Keywords:
{keywords}Description:
  TargetLanguage: English
  Value: ''
AttachParentSlots:
- 024004:Fallout4.esm
- 1E32C8:Fallout4.esm
ObjectTemplates:
- IsEditorOnly: True
  Name:
    TargetLanguage: English
    Value: Default
  Default: True
  Includes:
{includes}Ammo: 01F276:Fallout4.esm
Speed: 1
ReloadSpeed: 1
Reach: 1
MinRange: 256
MaxRange: 256
AttackDelay: 0.2143
DamageOutOfRangeMult: 0.5
Flags:
- CritEffectOnDeath
Capacity: 12
AnimationType: Gun
SecondaryDamage: 6
Weight: 3
Value: 45
BaseDamage: 18
AttackFailSound: 01EA80:Fallout4.esm
EquipSound: 021B9A:Fallout4.esm
UnequipSound: 1526AC:Fallout4.esm
AnimationAttackSeconds: 0.6666667
ActionPointCost: 28
Stagger: Small
Unknown3: 2139095039
ExtraData:
  AnimationFireSeconds: 1E-05
  RumbleLeftMotorStrength: 0.6
  RumbleRightMotorStrength: 0.6
  RumbleDuration: 0.2
  AnimationReloadSeconds: 2.6666667
  SightedTransitionSeconds: 0.15
  NumProjectiles: 1
CritDamageMult: 2
CritChargeBonus: 1
ImpactDataSet: 004B37:Fallout4.esm
NpcAddAmmoList: 067381:Fallout4.esm
AimModel: 03A75D:Fallout4.esm
Zoom: 04B246:Fallout4.esm
MajorFlags:
- 0x40000000
""")


def main() -> None:
    for folder in FOLDERS:
        for old in (OUT / folder).glob(f"{PREFIX}*.yaml") if (OUT / folder).is_dir() else ():
            old.unlink()
    actor_value("SCISSORS_SpawnedNpcReaction", REACTION_ID, 2)
    actor_value("SCISSORS_SpawnerPistolNpc", PISTOL_ROW_ID, 0)
    write("Factions", "SCISSORS_SpawnedFaction", FACTION_ID, f"""FormKey: {fk(FACTION_ID)}
EditorID: SCISSORS_SpawnedFaction
Name:
  TargetLanguage: English
  Value: Spawned
Flags: []
""")
    pistol()
    pistol_weapon()
    for index, row in enumerate(NPCS):
        grenade(index, *row)
    print(f"spawner pistol and {len(NPCS)} grenades written to {OUT}")


if __name__ == "__main__":
    main()
