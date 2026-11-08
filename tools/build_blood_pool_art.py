"""Writes the blood pools' surface texture.

Usage: python tools/build_blood_pool_art.py
(needs NumPy, Pillow, and DirectXTex texconv on PATH or in the TEXCONV environment variable)

The pool mesh (src/BloodPools.cpp) maps this texture across the ground in world
units and shapes the pool itself with its outline and vertex colours, so the
texture is the inside of a pool: wet blood, tileable, with slow variation in
colour, nearly opaque. Its colour is fresh blood as it reads lit beside the
spatter decals; the vanilla decals' (66, 8, 0) goes nearly black once lit
and blended (bench). The material that uses it,
data/Materials/SCISSORS_Redux/BloodPool.bgsm, is the vanilla blood puddle's
(PuddleBloodDecal01.bgsm) with this diffuse in place of the vanilla one.
Writes data/Textures/SCISSORS_Redux/Blood/Pool/BloodPool_d.dds.
The noise has a fixed seed, so every run writes the same texture.
"""
import os
import pathlib
import shutil
import subprocess
import tempfile

import numpy as np
from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parent.parent
TARGET = ROOT / "data" / "Textures" / "SCISSORS_Redux" / "Blood" / "Pool" / "BloodPool_d.dds"
TEXCONV = os.environ.get("TEXCONV", "texconv.exe")
SIZE = 512
FRESH_BLOOD = np.array([20.0, 70.0, 230.0])  # TEMPORARY: blue while the pool's flow is tested


def periodic_noise(rng, size, wavelength):
    """Tileable noise: white noise low-passed in the frequency domain, scaled to [-1, 1]."""
    spectrum = np.fft.fft2(rng.standard_normal((size, size)))
    frequency = np.fft.fftfreq(size)
    radius = np.sqrt(frequency[:, None] ** 2 + frequency[None, :] ** 2)
    noise = np.real(np.fft.ifft2(spectrum * np.exp(-(radius * wavelength) ** 2)))
    return noise / np.abs(noise).max()


def main():
    rng = np.random.default_rng(0x5C155025)
    broad = periodic_noise(rng, SIZE, 40.0)
    fine = periodic_noise(rng, SIZE, 10.0)
    # Thicker patches darken a little; blood lets almost nothing through.
    thickness = 0.5 + 0.35 * broad + 0.15 * fine
    color = FRESH_BLOOD[None, None, :] * (1.1 - 0.2 * thickness)[..., None]
    alpha = 255.0 * (0.96 + 0.04 * thickness)
    pixels = np.dstack([color, alpha]).clip(0, 255).astype(np.uint8)
    TARGET.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / "tools") as work:
        work = pathlib.Path(work)
        png = work / (TARGET.stem + ".png")
        Image.fromarray(pixels, "RGBA").save(png)
        subprocess.run([TEXCONV, "-f", "BC3_UNORM", "-m", "0", "-singleproc", "-y", "-nologo", "-o", str(work), str(png)],
                       check=True, stdout=subprocess.DEVNULL)
        shutil.move(work / (TARGET.stem + ".dds"), TARGET)
    print(f"wrote {TARGET.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
