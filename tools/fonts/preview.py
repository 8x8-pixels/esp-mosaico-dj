import json
from pathlib import Path
import re

from PIL import Image


root = Path(__file__).resolve().parents[2]
manifest = json.loads((root / "assets/fonts/noto-sans-jp/manifest.json").read_text(encoding="utf-8"))
source = (root / manifest["output"]).read_text(encoding="utf-8")
bitmap_text = re.search(r"glyph_bitmap\[\]\s*=\s*\{([\s\S]*?)\n\};", source)[1]
bitmap_text = re.sub(r"/\*[\s\S]*?\*/", "", bitmap_text)
bitmap = bytes(int(value, 16) for value in re.findall(r"0x([0-9a-f]+)", bitmap_text))
descriptors = [tuple(map(int, values)) for values in re.findall(
    r"\{\.bitmap_index = (\d+), \.adv_w = (\d+), \.box_w = (\d+), \.box_h = (\d+), \.ofs_x = (-?\d+), \.ofs_y = (-?\d+)", source)]
glyphs = dict(zip(manifest["codepoints"], descriptors[1:]))
canvas = Image.new("RGB", (480, 140), (14, 23, 35))
for row, text in enumerate(("ミツキヨ / 日本語の曲名", "再生 一時停止 設定", "Blue Archive ～Our New Story～", "0123456789 … 音楽")):
    cursor = 16
    for character in text:
        offset, advance, width, height, offset_x, offset_y = glyphs[ord(character)]
        for position in range(width * height):
            value = bitmap[offset + position // 2]
            opacity = ((value >> 4) if position % 2 == 0 else (value & 15)) / 15
            pixel_x = cursor + offset_x + position % width
            pixel_y = 8 + row * 30 + 22 - height - offset_y + position // width
            if 0 <= pixel_x < canvas.width and 0 <= pixel_y < canvas.height:
                canvas.putpixel((pixel_x, pixel_y), tuple(round(background + (foreground - background) * opacity)
                    for background, foreground in zip((14, 23, 35), (229, 236, 246))))
        cursor += round(advance / 16)
output = root / "build/fonts/jp-preview.png"
output.parent.mkdir(parents=True, exist_ok=True)
canvas.resize((960, 280), Image.Resampling.NEAREST).save(output)
print(output)
