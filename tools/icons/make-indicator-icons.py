#!/usr/bin/env python3
"""Generate the taskbar indicator icons in src/tsf/icons.

Usage: make-indicator-icons.py <NotoSansCJK-Medium.ttc> <output directory>

Source of the 双 拼 英 outlines: Noto Sans CJK SC Medium, SIL Open Font License 1.1.
The font itself is neither shipped nor loaded at run time. The brand F is drawn here.
Not part of the build. Run it only to change the artwork. Requires Pillow.
"""
import struct
import sys

from PIL import Image, ImageDraw, ImageFont

SIZES = (16, 20, 24, 28, 32, 40, 48)
GLYPHS = {"shuangpin": "双", "pinyin": "拼", "english": "英"}
WHITE, DARK = (255, 255, 255), (26, 26, 26)
SS = 8  # samples per pixel and axis
SC_FACE = 2


def glyph_mask(font_path, char, size):
    """Coverage of one glyph, placed at the sub-pixel offset with the crispest strokes."""
    font = ImageFont.truetype(font_path, size * SS, index=SC_FACE)
    box = font.getbbox(char)
    x0 = (size * SS - (box[2] - box[0])) // 2 - box[0]
    y0 = (size * SS - (box[3] - box[1])) // 2 - box[1]
    best = None
    for dx in range(-SS // 2, SS // 2):
        for dy in range(-SS // 2, SS // 2):
            big = Image.new("L", (size * SS, size * SS), 0)
            ImageDraw.Draw(big).text((x0 + dx, y0 + dy), char, font=font, fill=255)
            mask = big.resize((size, size), Image.BOX)
            score = sum(v * v for v in mask.tobytes())
            if best is None or score > best[0]:
                best = (score, mask)
    return best[1]


def glyph_icon(mask, colour):
    icon = Image.new("RGBA", mask.size, colour + (0,))
    icon.putalpha(mask)
    return icon


def brand_icon(size):
    """Black F with whole-pixel strokes on a white tile with a half-opacity black edge."""
    big = Image.new("L", (size * SS, size * SS), 0)
    radius = size * SS * 3 // 16
    ImageDraw.Draw(big).rounded_rectangle((0, 0, size * SS - 1, size * SS - 1), radius, fill=255)
    outer = big.resize((size, size), Image.BOX)
    big = Image.new("L", (size * SS, size * SS), 0)
    ImageDraw.Draw(big).rounded_rectangle(
        (SS, SS, (size - 1) * SS - 1, (size - 1) * SS - 1), radius - SS, fill=255)
    inner = big.resize((size, size), Image.BOX)
    icon = Image.new("RGBA", (size, size))
    for y in range(size):
        for x in range(size):
            o, i = outer.getpixel((x, y)), inner.getpixel((x, y))
            alpha = i + (o - i) // 2
            icon.putpixel((x, y), (i * 255 // alpha,) * 3 + (alpha,) if alpha else (0, 0, 0, 0))
    stroke = max(2, round(size / 7))
    height, width = round(size * 0.62), round(size * 0.44)
    left, top = (size - width + 1) // 2, (size - height) // 2
    draw = ImageDraw.Draw(icon)
    black = (0, 0, 0, 255)
    middle = top + (height - stroke) // 2
    draw.rectangle((left, top, left + stroke - 1, top + height - 1), fill=black)
    draw.rectangle((left, top, left + width - 1, top + stroke - 1), fill=black)
    draw.rectangle((left, middle, left + width - 2, middle + stroke - 1), fill=black)
    return icon


def ico(frames):
    """32-bit BGRA DIB frames with an AND mask, the form LoadImage reads everywhere."""
    blobs = []
    for frame in frames:
        n = frame.width
        r, g, b, a = frame.split()
        rows = Image.merge("RGBA", (b, g, r, a)).tobytes()
        pixels = b"".join(rows[y * n * 4:(y + 1) * n * 4] for y in range(n - 1, -1, -1))
        stride = (n + 31) // 32 * 4
        mask = bytearray(stride * n)
        for y in range(n):
            for x in range(n):
                if a.getpixel((x, n - 1 - y)) == 0:
                    mask[y * stride + x // 8] |= 0x80 >> (x % 8)
        blobs.append(struct.pack("<IiiHHIIiiII", 40, n, 2 * n, 1, 32, 0,
                                 len(pixels) + len(mask), 0, 0, 0, 0) + pixels + bytes(mask))
    out = struct.pack("<HHH", 0, 1, len(frames))
    offset = 6 + 16 * len(frames)
    for frame, blob in zip(frames, blobs):
        out += struct.pack("<BBBBHHII", frame.width, frame.width, 0, 0, 1, 32, len(blob), offset)
        offset += len(blob)
    return out + b"".join(blobs)


def main():
    font_path, out_dir = sys.argv[1:3]
    masks = {name: [glyph_mask(font_path, char, s) for s in SIZES]
             for name, char in GLYPHS.items()}
    files = {"brand": [brand_icon(s) for s in SIZES]}
    for name, sizes in masks.items():
        files[name] = [glyph_icon(m, WHITE) for m in sizes]
        files["dark_" + name] = [glyph_icon(m, DARK) for m in sizes]
    for name, frames in files.items():
        with open(f"{out_dir}/{name}.ico", "wb") as handle:
            handle.write(ico(frames))


if __name__ == "__main__":
    main()
