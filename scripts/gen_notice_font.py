#!/usr/bin/env python3
"""Generate src/headunit/decoder/nbt_notice.font: DejaVu Sans Bold as 8-bit coverage bitmaps for nbt_decoder's
stability notice (the first 2 minutes of a newly installed version, user 2026-12-11), larger than the trip box's font
(nbt_panel_font.h, scripts/gen_panel_font.py) so it reads easily from the driver's seat.

A file next to nbt_decoder in the slot, not a table in the program (user 2026-12-11: nbt_decoder grew by it, and it is
only needed while a version is being checked): nbt_decoder reads it then (nbt_notice.h, notice_font_load, which
describes the format). Needs Pillow and DejaVuSans-Bold.ttf (Debian/Ubuntu: fonts-dejavu-core; also in matplotlib's
wheel, mpl-data/fonts/ttf). The file is checked in, so the build does not run this. Characters: ASCII 32..126.
DejaVu fonts: Bitstream Vera license (NOTICE.md).
usage: python3 scripts/gen_notice_font.py [font.ttf] [pixel size]
"""
import struct
import sys
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[1]
font_path = sys.argv[1] if len(sys.argv) > 1 else "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
size = int(sys.argv[2]) if len(sys.argv) > 2 else 32
font = ImageFont.truetype(font_path, size)
ascent, descent = font.getmetrics()
height = ascent + descent
chars = [chr(c) for c in range(32, 127)]

glyphs, data = [], bytearray()
for ch in chars:
    left, _, right, _ = font.getbbox(ch, anchor="ls")
    left = min(left, 0)
    width = max(right - left, 0)
    advance = round(font.getlength(ch))
    if width:
        img = Image.new("L", (width, height), 0)
        ImageDraw.Draw(img).text((-left, ascent), ch, font=font, fill=255, anchor="ls")
        bits = img.tobytes()
    else:
        bits = b""
    glyphs.append((advance, left, width, len(data)))
    data += bits

out = bytearray(b"NBTF") + bytes([1, height, ascent, len(chars)])
for advance, left, width, offset in glyphs:
    out += struct.pack("<bbBBI", advance, left, width, 0, offset)
out += struct.pack("<I", len(data)) + data
(ROOT / "src/headunit/decoder/nbt_notice.font").write_bytes(bytes(out))
print("%d glyphs, %d bytes, height %d" % (len(chars), len(data), height))
