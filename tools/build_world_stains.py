"""Build the world paint's stain array from the blood art already in the repository.

Usage: python tools/build_world_stains.py
(needs DirectXTex texconv on PATH or in the TEXCONV environment variable)

The world paint pass (src/WorldPaint.cpp) draws world stains itself, so it needs
their art as one texture: every variant of the world stain families
(RoundDrop .. BloodSmear in src/BloodArtCatalogue.h), in catalogue variant
order, scaled to 256 px BC3 with mips, as the layers of one Texture2DArray:
data/Textures/SCISSORS/Blood/world_stains.dds. Layer n is the catalogue's
variant n, so the runtime picks a layer as firstVariant + choice.
"""

import os
import re
import struct
import subprocess
import tempfile
from pathlib import Path

TEXCONV = os.environ.get("TEXCONV", "texconv.exe")
SIZE = 256
MIPS = 9  # 256 down to 1
WORLD_FAMILIES = 8  # RoundDrop .. BloodSmear: the stains that land on the world
DXGI_BC3_UNORM = 77


def families(catalogue):
    """(first form, variants, first variant) of each family in the catalogue header's order."""
    rows = re.findall(r"\{0x([0-9A-F]+),(\d+),(\d+),Motion::", catalogue.read_text(encoding="utf-8"))
    return [(int(form, 16), int(count), int(first)) for form, count, first in rows]


def diffuse_of(records, form):
    """The Diffuse path of the texture set record with this form id."""
    for path in records.glob(f"* - {form:06X}_SCISSORS.esp.yaml"):
        match = re.search(r"^Diffuse: (.+)$", path.read_text(encoding="utf-8"), re.M)
        if match:
            return match.group(1).strip()
    raise SystemExit(f"no texture set record for form {form:06X}")


def payload(dds):
    """The pixel data of a BC3 DDS (legacy DXT5 or DX10 header) and its mip count."""
    data = dds.read_bytes()
    if data[:4] != b"DDS ":
        raise SystemExit(f"{dds} is not a DDS file")
    height, width = struct.unpack_from("<II", data, 12)
    mips = max(1, struct.unpack_from("<I", data, 28)[0])
    offset = 128 + (20 if data[84:88] == b"DX10" else 0)
    if (width, height) != (SIZE, SIZE):
        raise SystemExit(f"{dds} is {width}x{height}, not {SIZE}")
    return data[offset:], mips


def main():
    repo = Path(__file__).resolve().parents[1]
    records = repo / "data" / "plugin" / "SCISSORS" / "TextureSets"
    textures = repo / "data" / "Textures"
    rows = families(repo / "src" / "BloodArtCatalogue.h")[:WORLD_FAMILIES]
    layers = []
    with tempfile.TemporaryDirectory(dir=repo / "tools") as work:
        for form, count, first in rows:
            for i in range(count):
                source = textures / diffuse_of(records, form + i)
                target = Path(work) / f"{first + i:03d}"
                target.mkdir()
                # An explicit mip count: older texconv builds refuse "-m 0" for a compressed source.
                subprocess.run([TEXCONV, "-w", str(SIZE), "-h", str(SIZE), "-f", "BC3_UNORM", "-m", str(MIPS), "-dx10", "-singleproc",
                                "-y", "-nologo", "-o", str(target), str(source)], check=True, capture_output=True)
                layers.append(payload(next(target.glob("*.dds"))))
    mips = layers[0][1]
    if any(m != mips for _, m in layers):
        raise SystemExit("layers differ in mip count")
    header = bytearray(148)
    header[0:4] = b"DDS "
    struct.pack_into("<IIIIIII", header, 4, 124, 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000, SIZE, SIZE, 0, 0, mips)
    struct.pack_into("<II", header, 76, 32, 0x4)          # pixel format: FourCC
    header[84:88] = b"DX10"
    struct.pack_into("<I", header, 108, 0x1000 | 0x400000)  # caps: texture, mipmap
    struct.pack_into("<IIIII", header, 128, DXGI_BC3_UNORM, 3, 0, len(layers), 0)  # Texture2D, array size
    out = textures / "SCISSORS" / "Blood" / "world_stains.dds"
    out.write_bytes(bytes(header) + b"".join(data for data, _ in layers))
    print(f"{out}: {len(layers)} layers, {mips} mips")


if __name__ == "__main__":
    main()
