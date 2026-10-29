"""Imports decal libraries' single-texture blood art into Redux.

Usage: python tools/build_blood_art.py <library> [<library> ...]
(needs Pillow, NumPy, and DirectXTex texconv on PATH or in the TEXCONV environment variable)

Each library's marks become variants of the same families, in argument order.
A library is a catalogue or a folder of processed PNGs:
- the Codex expansion catalogue (an object with "entries", "canvas_projection_gu"
  and "intended_size_gu");
- the Qwen batch catalogue (a list with "projection_width_gu"/"projection_height_gu",
  "resulting_visible_*_gu" and its own family names);
  textures for both are under Data/Textures beside the catalogue;
- a folder of Qwen's processed RGBA PNGs named <family>_<nn>_s<seed>.png: only
  families with a PNG_VISIBLE size import, their visible size is measured from
  the alpha and their normal and specular maps are derived from the colour.
A library is named by its folder (the catalogue's parent).
Writes:
  data/Textures/SCISSORS_Redux/Blood/<family>_<nn>_<d|n|s>.dds
  data/plugin/SCISSORS_Redux/TextureSets/ReduxBlood*.yaml (one TXST per variant,
      No Subtextures, decal size range = the whole canvas)
  src/BloodArtCatalogue.h (family table and per-variant canvas ratios)
Then rebuild data/SCISSORS_Redux.esp from data/plugin with Spriggit.
"""
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

import numpy as np
from PIL import Image, ImageFilter

# Decal families Redux places, in table order. Pool and sprite art feed meshes,
# not decal records.
FAMILIES = [
    "round_drop", "tailed_drop", "grazing_streak", "directional_cluster", "castoff_trail",
    "drip_head", "drip_segment", "blood_smear",
    "npc_exit", "npc_laceration", "npc_graze", "npc_blood_run", "npc_fist_bruise", "npc_fine_spatter",
    "npc_stab", "npc_cut", "npc_entry",
]
# The Qwen batch's names for the same marks.
ALIASES = {
    "directional_spatter": "directional_cluster", "drip_trail": "drip_segment", "smear": "blood_smear",
    "bullet_exit": "npc_exit", "bullet_entry": "npc_entry", "laceration": "npc_cut", "graze": "npc_graze",
    "blood_run_skin": "npc_blood_run", "fist_bruise": "npc_fist_bruise", "skin_fine_spatter": "npc_fine_spatter",
    "stab": "npc_stab", "stab_wound": "npc_stab",
}
# Marks a family borrows by (library family, variant), besides its own: a stab
# is a short slit, so it takes Qwen's clean lacerations (cut art).
BORROWED = {"npc_stab": {("laceration", 1), ("laceration", 2), ("laceration", 3), ("laceration", 4)}}
# Libraries a family takes marks from, when not every library: blade and bullet
# wounds use Qwen's art only (the Codex cuts, grazes and gunshots read as
# impact bursts and claw marks in game; user review, 29 Oct 2026), and the
# Codex ragged lacerations serve only skin split by blunt blows.
SOURCES = {"npc_exit": {"art_v2"}, "npc_entry": {"art_v2"}, "npc_graze": {"Scissors_Art_Batch"},
           "npc_laceration": {"expansion"}}
# Visible ranges of families whose marks come from different kinds of art: a
# stab slit is about a knife blade wide (Fallout4.esm knife blade 2.5 units).
VISIBLE = {"npc_stab": {"width": [0.9, 1.6], "height": [3.0, 5.0]}}
# Visible extent (largest axis, game units) of processed-PNG families: a
# gunshot entry with its abrasion collar and seep, and a torn exit.
PNG_VISIBLE = {"npc_entry": [2.5, 3.5], "npc_exit": [4.0, 7.0]}
FIRST_FORM = 0x900  # family i owns records FIRST_FORM + 0x10*i ..
# Skinned decals are cubes: the engine reads one size for the texture square
# and the projection depth (geometry decal constructor 14071EA10), and a hit
# lies on a collision capsule up to ~10 units off the skin. Body art is
# therefore centred on a padded canvas so the smallest placement still
# projects MIN_SKIN_SIDE deep while the mark keeps its size.
MIN_SKIN_SIDE = 24.0
# The smallest placement Blood.cpp makes, as a multiple of the family's
# minimum visible size: blood runs start at 8 units. Blood.cpp keeps skinned
# sides within 24-40.
SKIN_MIN_SCALE = {"npc_blood_run": 8.0 / 3.5}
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


def png_marks(folder):
    """Processed PNG marks whose families have a PNG_VISIBLE size."""
    counts = {}
    for png in sorted(folder.glob("*.png")):
        match = re.fullmatch(r"(.+)_\d+_s\d+", png.stem)
        family = ALIASES.get(match.group(1), match.group(1)) if match else None
        if family not in PNG_VISIBLE:
            continue
        counts[family] = counts.get(family, 0) + 1
        box = Image.open(png).getchannel("A").point(lambda a: 255 if a > 8 else 0).getbbox()
        size = Image.open(png).size
        fraction = ((box[2] - box[0]) / size[0], (box[3] - box[1]) / size[1])
        canvas = [v / max(fraction) for v in PNG_VISIBLE[family]]
        yield [family], folder, {"variant": counts[family], "textures": {"d": png.name}, "png": True, "library": folder.name,
                                 "canvas": {"width": canvas, "height": canvas},
                                 "visible": {"width": [c * fraction[0] for c in canvas], "height": [c * fraction[1] for c in canvas]},
                                 "motion": "None"}


def marks(path):
    """(families, textures root, mark) for one library, in one layout."""
    path = pathlib.Path(path)
    if path.is_dir():
        yield from png_marks(path)
        return
    data = json.loads(path.read_text(encoding="utf-8"))
    root = path.parent / "Data" / "Textures"
    for entry in (data["entries"] if isinstance(data, dict) else data):
        raw, variant = entry["family"], entry["variant"]
        families = [f for f in [ALIASES.get(raw, raw)] if f in FAMILIES]
        families += [f for f, picks in BORROWED.items() if (raw, variant) in picks]
        if not families:
            continue
        if "canvas_projection_gu" in entry:
            canvas, visible, motion = entry["canvas_projection_gu"], entry["intended_size_gu"], MOTION[entry["motion_direction"]]
        else:
            canvas = {"width": entry["projection_width_gu"], "height": entry["projection_height_gu"]}
            visible = {"width": entry["resulting_visible_width_gu"], "height": entry["resulting_visible_height_gu"]}
            motion = MOTION[entry["direction"]]
        yield families, root, {"variant": variant, "textures": entry["textures"], "canvas": canvas,
                               "visible": visible, "motion": motion, "library": path.parent.name}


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


def main():
    repo = pathlib.Path(__file__).resolve().parent.parent
    grouped = {family: [] for family in FAMILIES}
    for library in sys.argv[1:]:
        for families, root, mark in sorted(marks(library), key=lambda m: (m[0], m[2]["variant"])):
            for family in families:
                if mark["library"] in SOURCES.get(family, {mark["library"]}):
                    grouped[family].append((root, mark))
    textures = repo / "data" / "Textures" / "SCISSORS_Redux" / "Blood"
    records = repo / "data" / "plugin" / "SCISSORS_Redux" / "TextureSets"
    for old in textures.glob("*.dds"):
        old.unlink()
    for old in records.glob("ReduxBlood*.yaml"):
        old.unlink()
    textures.mkdir(parents=True, exist_ok=True)

    families, variants = [], []
    for index, family in enumerate(FAMILIES):
        group = grouped[family]
        if not group or len(group) > 0x10:
            raise SystemExit(f"{family}: {len(group)} variants")
        # A non-directional mark can serve a directional family; opposite
        # directions cannot share one.
        motions = {mark["motion"] for _, mark in group} - {"None"} or {"None"}
        if len(motions) != 1:
            raise SystemExit(f"{family}: libraries disagree on motion {motions}")
        first = FIRST_FORM + 0x10 * index
        placed = VISIBLE.get(family, group[0][1]["visible"])  # the family's visible range (else the first library's)
        for offset, (root, mark) in enumerate(group):
            stem = f"{family}_{offset + 1:02d}"
            canvas, visible = mark["canvas"], mark["visible"]
            factor = 1.0
            if family.startswith("npc_"):
                smallest = SKIN_MIN_SCALE.get(family, 1.0) * max(placed["width"][0] * canvas["width"][0] / visible["width"][0],
                                                                 placed["height"][0] * canvas["height"][0] / visible["height"][0])
                factor = max(1.0, MIN_SKIN_SIDE / smallest)
            with tempfile.TemporaryDirectory(dir=repo / "build-fast") as work:
                work = pathlib.Path(work)
                sources = (derived_maps(root / mark["textures"]["d"], work) if mark.get("png")
                           else {kind: root / mark["textures"][kind] for kind in ("d", "n", "s")})
                for kind in ("d", "n", "s"):
                    target = textures / f"{stem}_{kind}.dds"
                    if factor > 1.0 or mark.get("png"):
                        pad(sources[kind], target, factor, work)  # PNG sources are always encoded
                    else:
                        shutil.copyfile(sources[kind], target)
            canvas = {axis: [value * factor for value in canvas[axis]] for axis in canvas}
            form = f"{first + offset:06X}"
            editor = f"ReduxBlood{pascal(family)}{offset + 1:02d}"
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
            variants.append((canvas["width"][0] / visible["width"][0], canvas["height"][0] / visible["height"][0], editor))
        visible = placed
        families.append((pascal(family), first, len(group), len(variants) - len(group), motions.pop(),
                         visible["width"], visible["height"]))

    lines = [
        "#pragma once",
        "// Generated by tools/build_blood_art.py from the decal library catalogues; do not edit.",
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
    for name, first, count, first_variant, motion, width, height in families:
        lines.append(f"        {{0x{first:X},{count},{first_variant},Motion::{motion},"
                     f"{{{literal(width[0])},{literal(width[1])}}},{{{literal(height[0])},{literal(height[1])}}}}}, // {name}")
    lines += ["    }};", f"    inline constexpr std::array<VariantInfo,{len(variants)}> kVariants{{{{"]
    for fw, fh, editor in variants:
        lines.append(f"        {{{fw:.4f}f,{fh:.4f}f}}, // {editor}")
    lines += ["    }};", "}", ""]
    (repo / "src" / "BloodArtCatalogue.h").write_text("\n".join(lines), encoding="utf-8")
    print(len(families), "families,", len(variants), "records")


if __name__ == "__main__":
    main()
