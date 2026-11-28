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
