# Fonts

- **Zilla Slab** (Light 300, Regular 400, Medium 500, SemiBold 600, Bold 700, Italic 400)
  — SIL Open Font License 1.1. See `LICENSE-ZillaSlab.txt`.
  Source: https://fonts.google.com/specimen/Zilla+Slab
- **Noto Sans CJK SC** (Regular, Bold) — SIL Open Font License 1.1.
  See `LICENSE-NotoSansSC.txt`. Source: https://github.com/notofonts/noto-cjk

`NotoSansSC-Subset*.woff2` are subsets of Noto Sans CJK SC containing only the
characters used by `MD-7_User_Manual_ZH.html`, so the manual stays small while
still embedding a proper TrueType CJK font (Chrome would otherwise fall back to
Type 3 output for the system Chinese font).

Latin text uses Zilla Slab; Chinese text uses the Noto subset.

`NotoSans-Fraction.woff2` holds only the vulgar fractions (U+2153–2155 range and
U+00BC–00BE) that neither Zilla Slab nor Noto Sans CJK SC provides, so "33⅓" still
embeds as a real outline instead of a Type 3 fallback. It is wired in through
`unicode-range`, so it only ever applies to those code points.

To refresh the CJK subsets, gather every character in the Chinese HTML and subset
a static instance of the Noto Sans SC variable font:

```sh
python3 -m fontTools.subset NotoSansSC-400.ttf --text-file=chars.txt \
  --output-file=NotoSansSC-Subset.woff2 --flavor=woff2 --no-hinting \
  --name-IDs='*' --layout-features='kern,lig,locl,mark,mkmk,ccmp'
```

## Firmware CJK fonts

`main/fonts/font_noto_cjk_14.c` and `main/fonts/font_noto_cjk_16.c` are the
LVGL fallback fonts used by the SD file browsers and the Turntable / Beat &
Sampler name labels so Chinese (and accented Latin) filenames render.  They
are generated from the same Noto Sans CJK SC (SIL Open Font License 1.1,
`LICENSE-NotoSansSC.txt`) static 400 instance at 14 px and 16 px, 4 bpp,
uncompressed (`bitmap_format = 0`, no `CONFIG_LV_USE_FONT_COMPRESSED`
required), with the same GB2312 + Big5 level-1 symbol set (8836 hanzi):

```sh
# Instantiate the Google Fonts variable font at Regular weight
python3 -m fontTools.varLib.instancer 'NotoSansSC[wght].ttf' wght=400 \
  -o NotoSansSC-400.ttf

# has characters = GB2312 + Big5 level-1 (8836 hanzi)
lv_font_conv --size 16 --bpp 4 --format lvgl --font NotoSansSC-400.ttf \
  -r 0x20-0x7E -r 0xA0-0xFF -r 0x2000-0x206F -r 0x3000-0x303F \
  -r 0xFF00-0xFFEF --symbols "$(cat hanzi.txt)" --no-kerning --no-compress \
  --lv-include lvgl.h --lv-font-name font_noto_cjk_16 \
  -o main/fonts/font_noto_cjk_16.c
```

The 14 px font is built the same way with `--size 14` and
`--lv-font-name font_noto_cjk_14`.

The UI applies a fallback of the **same pixel size** as the label's
Montserrat font, on a per-label copy, so ASCII stays in Montserrat and only
the glyphs Montserrat lacks come from Noto — and Chinese names never render
smaller than Latin ones (see `ui_dj_browser.c`, `ui_dj_mixer.c`,
`ui_sd_browser.c`, `ui_beat_sampler.c`).
