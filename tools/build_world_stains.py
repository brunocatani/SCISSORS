"""Build the world paint's stain array from the blood art already in the repository.

Usage: python tools/build_world_stains.py
(needs NumPy, and DirectXTex texconv on PATH or in the TEXCONV environment variable)

The world paint pass (src/WorldPaint.cpp) draws world stains itself, so it needs
their art as one texture: every variant of the world stain families
(RoundDrop .. BloodSmear in src/BloodArtCatalogue.h), in catalogue variant
order, as the 256 px BC3 layers of one Texture2DArray with mips:
data/Textures/SCISSORS/Blood/world_stains.dds. Layer n is the catalogue's
variant n, so the runtime picks a layer as firstVariant + choice.

A layer's alpha is not the art's alpha but its coverage: how much of each
texel the mark covers, the mark being the art's alpha through the decals' alpha
test (43947 / 65535) with a soft edge ALPHA_EDGE either side of it, taken at
the art's own resolution. Every mip is the mean of the one above, so it stays
the true coverage at every distance: a stain far off covers its share of a
pixel instead of vanishing under an alpha test of blurred alpha (a 1-2 cm drop
seen from 2-3 m samples about mip 6, where no texel of the blurred art passes
the test). Colour is the mark's own, averaged over what it covers in linear
light; uncovered texels take the mark's mean colour, so filtering never
darkens its edge.
"""

import os
import re
import struct
import subprocess
import tempfile
from pathlib import Path

import numpy as np

TEXCONV = os.environ.get("TEXCONV", "texconv.exe")
SIZE = 256
MIPS = 9  # 256 down to 1
WORLD_FAMILIES = 8  # RoundDrop .. BloodSmear: the stains that land on the world
DXGI_R8G8B8A8_UNORM = 28
DXGI_BC3_UNORM = 77
ALPHA_TEST, ALPHA_EDGE = 43947 / 65535, 0.04
GAMMA = 2.2  # the shader reads colour as rgb ^ 2.2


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


def texconv(fmt, out, files):
    subprocess.run([TEXCONV, "-f", fmt, "-m", "1", "-dx10", "-singleproc", "-y", "-nologo", "-o", str(out), *map(str, files)],
                   check=True, capture_output=True)


def header(dds):
    """(width, height, DXGI format, pixel data offset) of a DX10 DDS."""
    if dds[:4] != b"DDS " or dds[84:88] != b"DX10":
        raise SystemExit("texconv did not write a DX10 DDS")
    height, width = struct.unpack_from("<II", dds, 12)
    return width, height, struct.unpack_from("<I", dds, 128)[0], 148


def rgba_of(dds_path):
    """A DDS texconv decoded to R8G8B8A8, as a height x width x 4 array."""
    data = dds_path.read_bytes()
    width, height, fmt, offset = header(data)
    if fmt != DXGI_R8G8B8A8_UNORM:
        raise SystemExit(f"{dds_path} is format {fmt}, not R8G8B8A8")
    return np.frombuffer(data, np.uint8, width * height * 4, offset).reshape(height, width, 4)


def write_rgba(path, image):
    """An uncompressed R8G8B8A8 DX10 DDS of one level."""
    height, width = image.shape[:2]
    head = bytearray(148)
    head[0:4] = b"DDS "
    struct.pack_into("<IIIIIII", head, 4, 124, 0x1 | 0x2 | 0x4 | 0x8 | 0x1000, height, width, width * 4, 0, 1)
    struct.pack_into("<II", head, 76, 32, 0x4)
    head[84:88] = b"DX10"
    struct.pack_into("<I", head, 108, 0x1000)
    struct.pack_into("<IIIII", head, 128, DXGI_R8G8B8A8_UNORM, 3, 0, 1, 0)
    path.write_bytes(bytes(head) + np.ascontiguousarray(image, np.uint8).tobytes())


def box(values, factor):
    """Sum over factor x factor blocks of the first two axes."""
    height, width = values.shape[:2]
    return values.reshape(height // factor, factor, width // factor, factor, *values.shape[2:]).sum(axis=(1, 3))


def levels(rgba, source):
    """The layer's mips from its source art, 256 px down to 1: coverage in alpha, the mark's colour in rgb."""
    height, width = rgba.shape[:2]
    if height != width or width % SIZE:
        raise SystemExit(f"{source} is {width}x{height}, not a square multiple of {SIZE}")
    t = np.clip((rgba[..., 3] / 255.0 - (ALPHA_TEST - ALPHA_EDGE)) / (2.0 * ALPHA_EDGE), 0.0, 1.0)
    covered = t * t * (3.0 - 2.0 * t)  # smoothstep across the test's edge
    if not covered.any():
        # Faint art (some thin drip segments) that the decals' test never keeps stays as unseen as it is there.
        print(f"note: {source.name} has no texel near the alpha test (alpha at most {rgba[..., 3].max()}): an empty layer")
    linear = (rgba[..., :3].astype(np.float64) / 255.0) ** GAMMA
    factor = width // SIZE
    area = box(covered, factor)                        # source texels covered under each texel
    colour = box(linear * covered[..., None], factor)  # their colour, weighted by it
    share = float(factor * factor)
    mean = colour.sum(axis=(0, 1)) / area.sum() if area.sum() > 0.0 else linear.reshape(-1, 3).mean(axis=0)
    out = []
    for _ in range(MIPS):
        coverage = area / share
        rgb = np.where(area[..., None] > 0.0, colour / np.maximum(area, 1e-12)[..., None], mean)
        level = np.empty((*area.shape, 4), np.uint8)
        level[..., :3] = np.clip(np.rint(255.0 * rgb ** (1.0 / GAMMA)), 0, 255)
        level[..., 3] = np.clip(np.rint(255.0 * coverage), 0, 255)
        out.append(level)
        if area.shape[0] > 1:
            area, colour, share = box(area, 2), box(colour, 2), share * 4.0
    return out


def main():
    repo = Path(__file__).resolve().parents[1]
    records = repo / "data" / "plugin" / "SCISSORS" / "TextureSets"
    textures = repo / "data" / "Textures"
    rows = families(repo / "src" / "BloodArtCatalogue.h")[:WORLD_FAMILIES]
    layers = []
    with tempfile.TemporaryDirectory(dir=repo / "tools") as work:
        work = Path(work)
        for form, count, first in rows:
            for i in range(count):
                layer = first + i
                source = textures / diffuse_of(records, form + i)
                decoded = work / f"{layer:03d}_source"
                decoded.mkdir()
                texconv("R8G8B8A8_UNORM", decoded, [source])
                plain = work / f"{layer:03d}_levels"
                plain.mkdir()
                names = []
                for mip, level in enumerate(levels(rgba_of(next(decoded.glob("*.dds"))), source)):
                    names.append(plain / f"{layer:03d}_{mip}.dds")
                    write_rgba(names[-1], level)
                packed = work / f"{layer:03d}_bc3"
                packed.mkdir()
                texconv("BC3_UNORM", packed, names)
                data = b""
                for mip, name in enumerate(names):
                    dds = (packed / name.name).read_bytes()
                    width, height, fmt, offset = header(dds)
                    blocks = max(1, (SIZE >> mip) // 4) ** 2 * 16
                    if fmt != DXGI_BC3_UNORM or (width, height) != (SIZE >> mip, SIZE >> mip) or len(dds) - offset != blocks:
                        raise SystemExit(f"layer {layer} mip {mip}: texconv wrote an unexpected DDS")
                    data += dds[offset:]
                layers.append(data)
    header_out = bytearray(148)
    header_out[0:4] = b"DDS "
    struct.pack_into("<IIIIIII", header_out, 4, 124, 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000, SIZE, SIZE, 0, 0, MIPS)
    struct.pack_into("<II", header_out, 76, 32, 0x4)          # pixel format: FourCC
    header_out[84:88] = b"DX10"
    struct.pack_into("<I", header_out, 108, 0x1000 | 0x400000)  # caps: texture, mipmap
    struct.pack_into("<IIIII", header_out, 128, DXGI_BC3_UNORM, 3, 0, len(layers), 0)  # Texture2D, array size
    out = textures / "SCISSORS" / "Blood" / "world_stains.dds"
    out.write_bytes(bytes(header_out) + b"".join(layers))
    print(f"{out}: {len(layers)} layers, {MIPS} mips")


if __name__ == "__main__":
    main()
