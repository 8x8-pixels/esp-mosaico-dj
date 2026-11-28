# Noto Sans JP Medium / Mosaico bitmap derivative

Copyright © 2014-2021 Adobe (http://www.adobe.com/).
Font source and bitmap derivative: SIL Open Font License 1.1, see [OFL.txt](OFL.txt).
Keep this notice and OFL with redistributed font assets/firmware packages.

- Official repository: https://github.com/notofonts/noto-cjk
- Commit: `f8d157532fbfaeda587e826d4cd5b21a49186f7c`
- Upstream file: `Sans/SubsetOTF/JP/NotoSansJP-Medium.otf` (Japanese regional subset, static Medium).
- This is an existing free font, not newly designed glyphs.
- Generated derivative symbol: `djlink_font_jp_20`; source OTF is unchanged.
- Source SHA-256, output SHA-256, copyright and full codepoint list: [manifest.json](manifest.json).

## Coverage and storage

20 px, 4 bpp, no kerning, no RLE compression. 16075 source-supported BMP characters from
U+0020–007E / U+00A0–FFFF, excluding vertical repeat marks U+3031/U+3032 (38 px tall).
The horizontal UI font has line height 29 px and baseline 7 px. This is not a complete Unicode font:
emoji/supplementary-plane kanji and characters absent in the official JP subset are not supported.
No catalog-derived subset is used; later tracks use the same coverage. Missing characters use LVGL's
missing-glyph placeholder, not a silent replacement with a different Japanese character.

Bitmap: 2902877 bytes. Mosaico object rodata (bitmap/metrics/cmaps): 3183958 bytes (about 3.04 MiB).
This exceeds the initial 3 MiB guideline by 38230 bytes; the complete app still fits the 8 MiB partition.
The C bitmap/metrics live in Flash as const. Do not load the OTF or copy the whole font to PSRAM.
LVGL may still use per-glyph draw buffers/cache; no additional full-font RAM allocation is introduced.

## Reproduction

Normal firmware builds use the checked-in C asset and need no Node/npm/network.
Only conversion needs Node.js (verified with 22.22.3) and the locked converter:

```powershell
npm ci --prefix tools/fonts --ignore-scripts --no-audit --no-fund
node tools/fonts/generate.cjs
node tools/fonts/generate.cjs --check
```

Do not hand-edit generated C/manifest. `--check` regenerates into `build/fonts` and compares without
modifying checked-in output. `tests/font_asset_test.py` validates assets without npm/network.
The converter is `lv_font_conv` 1.5.3 (MIT), pinned by package-lock; its upstream metadata/license
remain in the npm package. Font assets retain OFL independently of the converter license.

Optional pixel preview: `python tools/fonts/preview.py` (Pillow required, verified with 12.1.1).
It renders the generated bitmap/metrics, not a PC fallback font, to `build/fonts/jp-preview.png`.
This checks glyph appearance only, not target LVGL positioning, ellipsis or display performance.
