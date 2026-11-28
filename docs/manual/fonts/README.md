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
