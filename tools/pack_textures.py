#!/usr/bin/env python3
"""Download the CC0 source textures (Poly Haven) and pack them into
assets/textures/sakura.pack for the GPU benchmark.

Textures are stored uncompressed with precomputed mipmaps so every GPU samples
identical data (no BC/ASTC/ETC2 platform differences): colour maps as RGB8,
normal maps as two channels (XY; Z is rebuilt in the shader). The whole payload
is zlib-compressed and embedded into the binary at build time.

Pack layout (little endian):
  magic "INSPACK1", u32 count
  per texture: char name[16], u32 width, u32 height, u32 mips, u32 channels
  zlib stream: every texture's mip chain, level 0 first
Needs Pillow. Usage: tools/pack_textures.py [--size 512]
"""
import io, json, os, struct, sys, urllib.request, zlib
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "assets", "textures", "sakura.pack")
CACHE = os.path.join(ROOT, "build", "texture-cache")

# (pack name, Poly Haven id, map, channels)
TEXTURES = [
    ("bark_c", "bark_brown_02", "Diffuse", 3),
    ("bark_n", "bark_brown_02", "nor_gl", 2),
    ("grass_c", "leafy_grass", "Diffuse", 3),
    ("grass_n", "leafy_grass", "nor_gl", 2),
    ("rock_c", "mossy_rock", "Diffuse", 3),
    ("rock_n", "mossy_rock", "nor_gl", 2),
    ("mud_c", "brown_mud_02", "Diffuse", 3),
    ("mud_n", "brown_mud_02", "nor_gl", 2),
]


def fetch(asset, kind):
    os.makedirs(CACHE, exist_ok=True)
    path = os.path.join(CACHE, f"{asset}_{kind}_1k.png")
    if not os.path.exists(path):
        with urllib.request.urlopen(f"https://api.polyhaven.com/files/{asset}") as r:
            url = json.load(r)[kind]["1k"]["png"]["url"]
        print("download", url)
        urllib.request.urlretrieve(url, path)
    return Image.open(path)


def main():
    size = int(sys.argv[sys.argv.index("--size") + 1]) if "--size" in sys.argv else 512
    header = bytearray(b"INSPACK1" + struct.pack("<I", len(TEXTURES)))
    payload = bytearray()
    for name, asset, kind, channels in TEXTURES:
        img = fetch(asset, kind).convert("RGB").resize((size, size), Image.LANCZOS)
        levels = []
        level = img
        while True:
            raw = level.tobytes()
            if channels == 2:
                raw = bytes(b for i in range(0, len(raw), 3) for b in raw[i:i + 2])
            levels.append(raw)
            if level.width == 1 and level.height == 1:
                break
            level = level.resize((max(1, level.width // 2), max(1, level.height // 2)), Image.BOX)
        header += struct.pack("<16sIIII", name.encode(), size, size, len(levels), channels)
        for raw in levels:
            payload += raw
    blob = bytes(header) + zlib.compress(bytes(payload), 9)
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, "wb").write(blob)
    print(f"wrote {OUT}: {len(blob) / 1e6:.2f} MB ({len(payload) / 1e6:.2f} MB uncompressed)")


if __name__ == "__main__":
    main()
