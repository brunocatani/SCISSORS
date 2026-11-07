"""Imports decal libraries' single-texture blood art into Redux.

Usage: python tools/build_blood_art.py <catalogue> [<catalogue> ...] <wound PNG folder>
(needs Pillow, NumPy, and DirectXTex texconv on PATH or in the TEXCONV environment variable)

Stains (CATALOGUE_FAMILIES) come from decal library catalogues, their marks
becoming variants of the same families in argument order:
- the Codex expansion catalogue (an object with "entries", "canvas_projection_gu"
  and "intended_size_gu");
- the Qwen batch catalogue (a list with "projection_width_gu"/"projection_height_gu",
  "resulting_visible_*_gu" and its own family names);
  textures for both are under Data/Textures beside the catalogue.
Wounds (WOUNDS) come from the folder of Qwen's processed RGBA PNGs named
<source>_<nn>_s<seed>.png (art_v2): each wound family names the PNGs it takes,
its visible size is measured from the alpha, and its normal and specular maps
are derived from the colour.
Writes:
  data/Textures/SCISSORS_Redux/Blood/<family>_<nn>_<d|n|s>.dds
  data/plugin/SCISSORS_Redux/TextureSets/ReduxBlood*.yaml (one TXST per variant,
      No Subtextures, decal size range = the whole canvas)
  src/BloodArtCatalogue.h (family table and per-variant canvas ratios)
Then rebuild data/SCISSORS_Redux.esp from data/plugin with Spriggit.
"""
import json
import math
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

import numpy as np
from PIL import Image, ImageFilter

# Stain families from the catalogues, in table order. Pool and sprite art feed
# meshes, not decal records.
CATALOGUE_FAMILIES = [
    "round_drop", "tailed_drop", "grazing_streak", "directional_cluster", "castoff_trail",
    "drip_head", "drip_segment", "blood_smear", "npc_fine_spatter",
]
# The Qwen batch's names for the same marks.
ALIASES = {
    "directional_spatter": "directional_cluster", "drip_trail": "drip_segment", "smear": "blood_smear",
    "skin_fine_spatter": "npc_fine_spatter",
}
# Wound families on the skin, after the stains in table order: the art_v2 PNGs
# each takes (a name prefix; one ending in a seed takes that seed only), the
# visible size of its mark along its largest axis (game units, 0.7 per cm), the
# image direction its motion points to, whether the mark is turned so its long
# axis is vertical (Blood.cpp then lays that axis along the cut, the blade's
# edge or the rake), and how much longer than the source the mark is drawn.
# A skinned decal's square spans only 24-40 units, so a family's largest mark
# can be at most 40/24 times its smallest (checked below): cuts therefore come
# in four lengths of the same incisions, the longer ones drawn out thinner so
# a long slash keeps a blade's narrow gape.
# Sizes: a gunshot entry with its collar and seep, and its exit (as the user
# approved them); a knife's slit about its 2.5-unit blade, a sword's a little
# wider; a syringe or stinger puncture; cuts of 3.5-28 cm; chops and wounds to
# the bone; claw rakes of 11-18 cm (gauntlet) and 17-29 cm (deathclaw); blunt
# splits of 4-10 cm and bruises of 5-11 cm; bites; shotgun wounds from a
# point-blank crater to a spread of pellets; burns.
SKIN_SPAN = 40.0 / 24.0
WOUNDS = [
    ("npc_entry", ["bullet_entry_"], [2.5, 3.5], "None", False, 1.0),
    ("npc_exit", ["bullet_exit_"], [4.0, 6.67], "None", False, 1.0),
    ("npc_ghoul_entry", ["ghoul_wound_01_", "ghoul_wound_02_s1"], [3.0, 5.0], "None", False, 1.0),
    ("npc_graze", ["graze_"], [4.0, 6.67], "Up", True, 1.0),
    ("npc_stab_single", ["stab_01_"], [2.0, 3.33], "None", True, 1.0),
    ("npc_stab_double", ["stab_02_"], [2.8, 4.67], "None", True, 1.0),
    ("npc_puncture", ["stab_03_"], [1.0, 1.67], "None", False, 1.0),
    ("npc_cut", ["incision_"], [2.5, 4.17], "None", True, 1.0),
    ("npc_cut_medium", ["incision_"], [4.17, 6.94], "None", True, 1.35),
    ("npc_cut_long", ["incision_"], [6.94, 11.57], "None", True, 1.8),
    ("npc_cut_xlong", ["incision_"], [11.57, 19.29], "None", True, 2.4),
    ("npc_chop", ["chop_"], [6.5, 10.8], "None", True, 1.0),
    ("npc_bone_gash", ["bone_gash_01_"], [8.4, 14.0], "None", True, 1.0),
    ("npc_bone_splinter", ["bone_gash_02_"], [6.6, 11.0], "None", True, 1.0),
    ("npc_shred", ["bone_gash_03_"], [8.0, 13.3], "None", True, 1.0),
    ("npc_claw_shallow", ["claw_rake_01_"], [7.5, 12.5], "Up", True, 1.0),
    ("npc_claw_deep", ["claw_rake_02_", "claw_rake_03_"], [12.0, 20.0], "Up", True, 1.0),
    ("npc_laceration", ["laceration_01_", "laceration_02_"], [3.0, 5.0], "None", True, 1.0),
    ("npc_butt_laceration", ["laceration_03_"], [3.3, 5.5], "None", True, 1.0),
    ("npc_knuckle_split", ["laceration_04_"], [3.0, 5.0], "None", True, 1.0),
    ("npc_burst", ["laceration_05_"], [4.2, 7.0], "None", False, 1.0),
    ("npc_bruise", ["bruise_01_", "bruise_04_"], [3.6, 6.0], "None", False, 1.0),
    ("npc_deep_bruise", ["bruise_02_"], [4.8, 8.0], "None", False, 1.0),
    ("npc_bite", ["bite_01_"], [3.6, 6.0], "None", False, 1.0),
    ("npc_small_bite", ["bite_02_"], [2.1, 3.5], "None", False, 1.0),
    ("npc_shotgun_blast", ["shotgun_wound_03_"], [2.7, 4.5], "None", False, 1.0),
    ("npc_shotgun_cluster", ["shotgun_wound_01_"], [4.2, 7.0], "None", False, 1.0),
    ("npc_shotgun_spread", ["shotgun_wound_02_"], [8.4, 14.0], "None", False, 1.0),
    ("npc_laser_burn", ["laser_burn_"], [1.5, 2.5], "None", False, 1.0),
    ("npc_plasma_burn", ["plasma_burn_"], [3.6, 6.0], "None", False, 1.0),
    ("npc_flame_burn", ["flamer_burn_"], [8.4, 14.0], "None", False, 1.0),
]
# Left out of art_v2: old (three-day) bruises, a bite with teeth left in it, a
# bayonet's three-pointed puncture (no such weapon), the ghoul wound whose
# matte lost the mark, and the skin blood runs (they did not read as blood
# running from a wound in game); the stains are still the catalogues'.
FIRST_FORM = 0x900  # family i owns records FIRST_FORM + 0x10*i ..
# Skinned decals are cubes: the engine reads one size for the texture square
# and the projection depth (geometry decal constructor 14071EA10), and the
# box must reach the skin. Wound art is therefore centred on a padded canvas
# so the smallest placement still projects MIN_SKIN_SIDE deep while the mark
# keeps its size. Blood.cpp keeps skinned sides within 24-40.
MIN_SKIN_SIDE = 24.0
# A mark this much longer than wide (alpha-weighted axes) is turned upright.
ELONGATED = 1.4
TEXCONV = os.environ.get("TEXCONV", "texconv.exe")  # DirectXTex texconv, used to re-encode padded art
FORMATS = {"d": "BC3_UNORM", "n": "BC5_UNORM", "s": "BC5_UNORM"}

# The image direction a mark travels or flows toward; an axis-aligned mark
# (axis_up) lies along the same image axis.
MOTION = {"none": "None", "up": "Up", "down": "Down", "motion_up": "Up", "axis_up": "Up", "flow_down_from_top": "Down"}


def literal(value):
    text = f"{value:g}"
    return (text if "." in text or "e" in text else text + ".0") + "f"


def pascal(name):
    return "".join(part.capitalize() for part in name.split("_"))


def upright(image):
    """The mark turned (smallest turn) so its long axis is vertical, on a
    square canvas of the same size; unchanged when it is not elongated."""
    alpha = np.asarray(image.getchannel("A"), dtype=np.float64)
    weight = np.where(alpha > 8, alpha, 0.0)
    total = weight.sum()
    if total <= 0:
        return image, 0.0
    ys, xs = np.indices(weight.shape)
    mx, my = (weight * xs).sum() / total, (weight * ys).sum() / total
    cxx = (weight * (xs - mx) ** 2).sum() / total
    cyy = (weight * (ys - my) ** 2).sum() / total
    cxy = (weight * (xs - mx) * (ys - my)).sum() / total
    spread = math.sqrt(((cxx - cyy) / 2) ** 2 + cxy ** 2)
    major, minor = (cxx + cyy) / 2 + spread, (cxx + cyy) / 2 - spread
    if minor <= 0 or math.sqrt(major / minor) < ELONGATED:
        return image, 0.0
    # Long axis angle from +x toward +y (image y points down); PIL turns
    # counter-clockwise on screen, so the axis reaches +y after theta - 90.
    theta = math.degrees(0.5 * math.atan2(2 * cxy, cxx - cyy))
    turn = theta - 90.0
    if turn <= -90.0:
        turn += 180.0
    if abs(turn) < 3.0:
        return image, 0.0
    background = image.getpixel((0, 0))
    turned = image.rotate(turn, resample=Image.BICUBIC, expand=True, fillcolor=background)
    side = max(turned.size)
    canvas = Image.new("RGBA", (side, side), background)
    canvas.paste(turned, ((side - turned.width) // 2, (side - turned.height) // 2))
    return canvas.resize(image.size, Image.LANCZOS), turn


def stretched(image, factor):
    """The mark drawn factor times taller, as wide as before, on a square
    canvas of the same size."""
    if factor == 1.0:
        return image
    box = image.getchannel("A").point(lambda a: 255 if a > 8 else 0).getbbox()
    mark = image.crop(box)
    mark = mark.resize((mark.width, max(1, round(mark.height * factor))), Image.LANCZOS)
    side = round(max(mark.width, mark.height) / 0.82)  # the batch's central 82%
    canvas = Image.new("RGBA", (side, side), image.getpixel((0, 0)))
    canvas.paste(mark, ((side - mark.width) // 2, (side - mark.height) // 2))
    return canvas.resize(image.size, Image.LANCZOS)


def wound_marks(folder):
    """(family, mark) for every wound family's art_v2 PNGs, turned upright
    where the family asks; the turned PNGs are written to `work` later."""
    files = sorted(folder.glob("*.png"))
    for family, sources, visible, motion, orient, stretch in WOUNDS:
        if visible[1] / visible[0] > SKIN_SPAN * 1.005:  # two-decimal ranges round up a little
            raise SystemExit(f"{family}: {visible} spans more than a skinned decal's 24-40 units")
        chosen = [p for p in files if any(p.stem == s or (not s.endswith(("_s1", "_s2")) and p.stem.startswith(s)) for s in sources)]
        if not chosen:
            raise SystemExit(f"{family}: no PNG matches {sources}")
        for number, png in enumerate(chosen, 1):
            yield family, {"variant": number, "png": png, "visible_range": visible, "motion": motion, "orient": orient, "stretch": stretch}


def measured(image, visible_range):
    """Canvas and visible extents (game units) of a PNG mark whose largest
    visible axis spans visible_range."""
    box = image.getchannel("A").point(lambda a: 255 if a > 8 else 0).getbbox()
    fraction = ((box[2] - box[0]) / image.size[0], (box[3] - box[1]) / image.size[1])
    canvas = [v / max(fraction) for v in visible_range]
    return ({"width": canvas, "height": canvas},
            {"width": [c * fraction[0] for c in canvas], "height": [c * fraction[1] for c in canvas]})


def catalogue_marks(path):
    """(families, textures root, mark) for one catalogue, in one layout."""
    data = json.loads(path.read_text(encoding="utf-8"))
    root = path.parent / "Data" / "Textures"
    for entry in (data["entries"] if isinstance(data, dict) else data):
        raw, variant = entry["family"], entry["variant"]
        families = [f for f in [ALIASES.get(raw, raw)] if f in CATALOGUE_FAMILIES]
        if not families:
            continue
        if "canvas_projection_gu" in entry:
            canvas, visible, motion = entry["canvas_projection_gu"], entry["intended_size_gu"], MOTION[entry["motion_direction"]]
        else:
            canvas = {"width": entry["projection_width_gu"], "height": entry["projection_height_gu"]}
            visible = {"width": entry["resulting_visible_width_gu"], "height": entry["resulting_visible_height_gu"]}
            motion = MOTION[entry["direction"]]
        yield families, root, {"variant": variant, "textures": entry["textures"], "canvas": canvas,
                               "visible": visible, "motion": motion}


def derived_maps(diffuse, work):
    """Diffuse, normal and specular sources for a processed PNG. Darker paint
    reads as deeper (open wounds, holes); wet red blood is glossy."""
    image = Image.open(diffuse).convert("RGBA")
    rgba = np.asarray(image, dtype=np.float32) / 255
    alpha = rgba[..., 3]
    light = np.asarray(image.convert("L").filter(ImageFilter.GaussianBlur(1.5)), dtype=np.float32) / 255
    gy, gx = np.gradient(light * alpha)
    strength = 6.0  # DirectX tangent space, as the Qwen batch: Nx = -dH/dx, Ny = +dH/dy
    normal = np.dstack([-gx * strength, gy * strength, np.ones_like(gx)])
    normal /= np.linalg.norm(normal, axis=2, keepdims=True)
    wet = alpha * np.clip((rgba[..., 0] - np.maximum(rgba[..., 1], rgba[..., 2])) * 2.0, 0, 1)
    specular = np.dstack([0.6 * wet, (0.25 + 0.5 * wet) * alpha, np.zeros_like(wet)])
    def u8(array):
        return np.uint8(np.clip(np.rint(array), 0, 255))
    maps = {"d": diffuse, "n": work / f"{diffuse.stem}_src_n.png", "s": work / f"{diffuse.stem}_src_s.png"}
    Image.fromarray(u8(normal * 127.5 + 127.5), "RGB").save(maps["n"])
    Image.fromarray(u8(specular * 255), "RGB").resize((image.width // 2, image.height // 2), Image.LANCZOS).save(maps["s"])
    return maps


# The vanilla ground blood (Decals\Blood_Splatter_Drip06_d and its kin): one dark
# red everywhere, its thickness carried by alpha alone, so the floor shows through
# thin blood and darkens under it. The catalogues' stains were almost opaque
# (94% of a round drop above 0.9 alpha, against 38% for vanilla's) and more
# crimson, so in game they read as red paint beside the vanilla blood.
VANILLA_BLOOD = np.array([66.0, 8.0, 0.0])


def stain_tone(diffuse, work):
    """A catalogue stain recoloured to the vanilla blood, its thickness (darker
    paint and the mark's body, away from its edges) turned into alpha."""
    image = Image.open(diffuse).convert("RGBA")
    rgba = np.asarray(image, dtype=np.float32)
    alpha = rgba[..., 3] / 255
    mark = alpha > 0.05
    light = rgba[..., :3].mean(axis=2)
    low, high = np.percentile(light[mark], [5, 95]) if mark.any() else (0.0, 1.0)
    darkness = np.clip((high - light) / max(high - low, 1.0), 0, 1)
    body = np.asarray(image.getchannel("A").filter(ImageFilter.GaussianBlur(max(1.0, image.width / 64))), dtype=np.float32) / 255
    thickness = np.clip(0.5 * darkness + 0.5 * body, 0, 1)
    colour = VANILLA_BLOOD[None, None, :] * (1.15 - 0.35 * thickness[..., None])
    out = np.dstack([colour, alpha * (0.4 + 0.55 * thickness) * 255])
    path = work / f"{pathlib.Path(diffuse).stem}_toned.png"
    Image.fromarray(np.uint8(np.clip(np.rint(out), 0, 255)), "RGBA").save(path)
    return path


def pad(source, target, factor, work):
    """Writes source shrunk by factor onto the centre of a same-size canvas."""
    image = Image.open(source)
    size = image.size
    inner = (max(1, round(size[0] / factor)), max(1, round(size[1] / factor)))
    background = image.getpixel((0, 0))  # the border: transparent colour, flat normal, no specular
    canvas = Image.new(image.mode, size, background)
    canvas.paste(image.resize(inner, Image.LANCZOS), ((size[0] - inner[0]) // 2, (size[1] - inner[1]) // 2))
    png = work / (target.stem + ".png")
    canvas.save(png)
    kind = target.stem[-1]
    subprocess.run([TEXCONV, "-f", FORMATS[kind], "-m", "0", "-singleproc", "-y", "-nologo", "-o", str(work), str(png)],
                   check=True, stdout=subprocess.DEVNULL)
    shutil.move(work / (target.stem + ".dds"), target)


def record(records, form, editor, stem, canvas):
    (records / f"{editor} - {form}_SCISSORS_Redux.esp.yaml").write_text(
        f"FormKey: {form}:SCISSORS_Redux.esp\n"
        f"EditorID: {editor}\n"
        f"Diffuse: SCISSORS_Redux/Blood/{stem}_d.dds\n"
        f"NormalOrGloss: SCISSORS_Redux/Blood/{stem}_n.dds\n"
        f"SmoothSpec: SCISSORS_Redux/Blood/{stem}_s.dds\n"
        "Decal:\n"
        f"  MinWidth: {canvas['width'][0]:g}\n  MaxWidth: {canvas['width'][1]:g}\n"
        f"  MinHeight: {canvas['height'][0]:g}\n  MaxHeight: {canvas['height'][1]:g}\n"
        "  Depth: 32\n  Shininess: 1\n  ParallaxScale: 1\n  ParallaxPasses: 16\n"
        "  Flags:\n  - NoSubtextures\n"
        "  AlphaThreshold: 43947\n"
        "  Color: '#00FFFFFF'\n",
        encoding="utf-8")


def main():
    repo = pathlib.Path(__file__).resolve().parent.parent
    arguments = [pathlib.Path(a) for a in sys.argv[1:]]
    folders = [a for a in arguments if a.is_dir()]
    if len(folders) != 1:
        raise SystemExit("pass the catalogues and exactly one wound PNG folder")
    grouped = {family: [] for family in CATALOGUE_FAMILIES}
    for library in (a for a in arguments if not a.is_dir()):
        for families, root, mark in sorted(catalogue_marks(library), key=lambda m: (m[0], m[2]["variant"])):
            for family in families:
                grouped[family].append((root, mark))
    for family, mark in wound_marks(folders[0]):
        grouped.setdefault(family, []).append((None, mark))
    textures = repo / "data" / "Textures" / "SCISSORS_Redux" / "Blood"
    records = repo / "data" / "plugin" / "SCISSORS_Redux" / "TextureSets"
    for old in textures.glob("*.dds"):
        old.unlink()
    for old in records.glob("ReduxBlood*.yaml"):
        old.unlink()
    textures.mkdir(parents=True, exist_ok=True)

    families, variants = [], []
    for index, family in enumerate(grouped):
        group = grouped[family]
        if not group or len(group) > 0x10:
            raise SystemExit(f"{family}: {len(group)} variants")
        # A non-directional mark can serve a directional family; opposite
        # directions cannot share one.
        motions = {mark["motion"] for _, mark in group} - {"None"} or {"None"}
        if len(motions) != 1:
            raise SystemExit(f"{family}: libraries disagree on motion {motions}")
        first = FIRST_FORM + 0x10 * index
        placed = None  # the family's visible range: its first mark's
        for offset, (root, mark) in enumerate(group):
            stem = f"{family}_{offset + 1:02d}"
            with tempfile.TemporaryDirectory(dir=repo / "build-fast") as work:
                work = pathlib.Path(work)
                if root is None:
                    image = Image.open(mark["png"]).convert("RGBA")
                    turn = 0.0
                    if mark["orient"]:
                        image, turn = upright(image)
                    image = stretched(image, mark["stretch"])
                    source = work / f"{mark['png'].stem}.png"
                    image.save(source)
                    canvas, visible = measured(image, mark["visible_range"])
                    sources = derived_maps(source, work)
                    print(f"{stem}: {mark['png'].name} turned {turn:.0f} degrees")
                else:
                    canvas, visible = mark["canvas"], mark["visible"]
                    sources = {kind: root / mark["textures"][kind] for kind in ("d", "n", "s")}
                    if not family.startswith("npc_"):
                        sources["d"] = stain_tone(sources["d"], work)
                placed = placed or visible
                factor = 1.0
                if family.startswith("npc_"):
                    # Upright marks are sized by their length alone (Blood.cpp
                    # skinSide), so every variant's shortest mark spans 24.
                    lengthwise = root is None and mark["orient"]
                    smallest = (placed["height"][0] * canvas["height"][0] / visible["height"][0] if lengthwise else
                                max(placed["width"][0] * canvas["width"][0] / visible["width"][0],
                                    placed["height"][0] * canvas["height"][0] / visible["height"][0]))
                    factor = max(1.0, MIN_SKIN_SIDE / smallest)
                for kind in ("d", "n", "s"):
                    target = textures / f"{stem}_{kind}.dds"
                    if factor > 1.0 or pathlib.Path(sources[kind]).suffix.lower() == ".png":
                        pad(sources[kind], target, factor, work)  # PNG sources are always encoded
                    else:
                        shutil.copyfile(sources[kind], target)
            canvas = {axis: [value * factor for value in canvas[axis]] for axis in canvas}
            editor = f"ReduxBlood{pascal(family)}{offset + 1:02d}"
            record(records, f"{first + offset:06X}", editor, stem, canvas)
            variants.append((canvas["width"][0] / visible["width"][0], canvas["height"][0] / visible["height"][0], editor))
        families.append((pascal(family), first, len(group), len(variants) - len(group), motions.pop(),
                         placed["width"], placed["height"], family))

    lines = [
        "#pragma once",
        "// Generated by tools/build_blood_art.py from the decal library catalogues and art_v2; do not edit.",
        "#include <array>",
        "#include <cstdint>",
        "",
        "namespace redux::blood::art {",
        "    enum class Family : std::uint8_t {" + ",".join(f[0] for f in families) + ",Count};",
        "    enum class Motion : std::uint8_t {None,Up,Down};",
        "    // Records first..first+variants-1 in SCISSORS_Redux.esp, with canvas",
        "    // ratios kVariants[firstVariant..]. Visible sizes are the family's mark",
        "    // extent in game units (width across, height along).",
        "    struct FamilyInfo {std::uint32_t first;std::uint8_t variants;std::uint16_t firstVariant;Motion motion;",
        "        float visibleWidth[2],visibleHeight[2];};",
        "    // A decal spanning a variant's whole canvas is visible * canvasPerVisible.",
        "    struct VariantInfo {float canvasPerVisibleWidth,canvasPerVisibleHeight;};",
        f"    inline constexpr std::array<FamilyInfo,{len(families)}> kFamilies{{{{",
    ]
    for name, first, count, first_variant, motion, width, height, _ in families:
        lines.append(f"        {{0x{first:X},{count},{first_variant},Motion::{motion},"
                     f"{{{literal(width[0])},{literal(width[1])}}},{{{literal(height[0])},{literal(height[1])}}}}}, // {name}")
    lines += ["    }};", "    // Family names, for logs.",
              f"    inline constexpr std::array<const char*,{len(families)}> kFamilyNames{{{{"
              + ",".join(f'"{f[7]}"' for f in families) + "}};",
              f"    inline constexpr std::array<VariantInfo,{len(variants)}> kVariants{{{{"]
    for fw, fh, editor in variants:
        lines.append(f"        {{{fw:.4f}f,{fh:.4f}f}}, // {editor}")
    lines += ["    }};", "}", ""]
    (repo / "src" / "BloodArtCatalogue.h").write_text("\n".join(lines), encoding="utf-8")
    print(len(families), "families,", len(variants), "records")


if __name__ == "__main__":
    main()
