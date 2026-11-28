const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');
const { execFileSync } = require('node:child_process');
const opentype = require('lv_font_conv/node_modules/opentype.js');

const root = path.resolve(__dirname, '../..');
process.chdir(root);
const source = 'assets/fonts/noto-sans-jp/NotoSansJP-Medium.otf';
const output = 'components/djlink_gui/fonts/djlink_font_jp_20.c';
const manifestPath = 'assets/fonts/noto-sans-jp/manifest.json';
const sourceHash = 'f396a3b57256e4515be9cb41f7aac54766d654890082a9f1b5c2451b5c093d8a';
const hash = data => crypto.createHash('sha256').update(data).digest('hex');
const sourceData = fs.readFileSync(source);
if (hash(sourceData) !== sourceHash) throw new Error('Unexpected Noto Sans JP source');
const version = require('lv_font_conv/package.json').version;
if (version !== '1.5.3') throw new Error('Unexpected converter version');
const font = opentype.parse(sourceData.buffer.slice(sourceData.byteOffset, sourceData.byteOffset + sourceData.byteLength));
const codepoints = Object.entries(font.tables.cmap.glyphIndexMap)
  .filter(([code, glyph]) => glyph && ![0x3031, 0x3032].includes(Number(code)) &&
    (Number(code) >= 0x20 && Number(code) <= 0x7e || Number(code) >= 0xa0 && Number(code) <= 0xffff))
  .map(([code]) => Number(code)).sort((first, second) => first - second);
const argumentsList = [
  '--size', '20', '--bpp', '4', '--format', 'lvgl', '--font', source,
  '--range', '0x20-0x7e,0xa0-0x3030,0x3033-0xffff', '--no-compress', '--no-kerning',
  '--lv-include', 'lvgl.h',
  '--lv-font-name', 'djlink_font_jp_20', '--output', output,
];
fs.mkdirSync(path.dirname(output), { recursive: true });
const temporary = 'build/fonts/djlink_font_jp_20.c';
fs.mkdirSync(path.dirname(temporary), { recursive: true });
execFileSync(process.execPath, [require.resolve('lv_font_conv/lv_font_conv.js'),
  ...argumentsList.slice(0, -1), temporary], { stdio: 'inherit' });
const generated = Buffer.from(fs.readFileSync(temporary, 'utf8').replace(`--output ${temporary}`, `--output ${output}`));
const bitmap = generated.toString().match(/glyph_bitmap\[\]\s*=\s*\{([\s\S]*?)\n\};/);
if (!bitmap) throw new Error('Missing glyph bitmap');
const bitmapBytes = (bitmap[1].replace(/\/\*[\s\S]*?\*\//g, '').match(/0x[0-9a-f]+/gi) || []).length;
if (bitmapBytes > 3 * 1024 * 1024) throw new Error('Font bitmap exceeds initial 3 MiB budget');
const manifest = {
  upstream: 'https://github.com/notofonts/noto-cjk',
  commit: 'f8d157532fbfaeda587e826d4cd5b21a49186f7c',
  source, source_sha256: sourceHash, copyright: font.names.copyright,
  license: 'SIL Open Font License 1.1', converter: `lv_font_conv ${version}`,
  size_px: 20, bpp: 4, compressed: false, kerning: false,
  output, output_sha256: hash(generated), bitmap_bytes: bitmapBytes,
  glyph_count: codepoints.length, codepoints,
};
const serialized = JSON.stringify(manifest, null, 2) + '\n';
if (process.argv.includes('--check')) {
  if (serialized !== fs.readFileSync(manifestPath, 'utf8')) throw new Error('Generated font differs from manifest');
  if (!generated.equals(fs.readFileSync(output))) throw new Error('Generated font C differs');
} else {
  fs.writeFileSync(output, generated);
  fs.writeFileSync(manifestPath, serialized);
}
console.log(`Noto Sans JP: ${codepoints.length} glyphs, ${bitmapBytes} bitmap bytes`);
