#!/usr/bin/env python3
"""
Direct Figma API → LVGL C code generator.
Reads Figma API JSON, identifies synthesizer UI widgets by position/context,
and generates clean, compilable LVGL v9 C code.

Usage: python3 figma_to_lvgl.py
Output: main/ui_src/src/ui_lvgl_test.c + main/ui_src/include/ui_lvgl_test.h
"""
import json
import math
from pathlib import Path

# ── Config ──────────────────────────────────────────────────────────────
FIGMA_JSON = Path(__file__).parent / "figma_api.json"
OUT_DIR = Path(__file__).parent.parent / "main" / "ui_src"
SCREEN_NAME = "lvgl_test"
SCREEN_WIDTH = 428
SCREEN_HEIGHT = 142

# ── Load Figma data ─────────────────────────────────────────────────────
with open(FIGMA_JSON) as f:
    figma = json.load(f)

doc = figma["document"]

def find_frame(doc, name):
    """Find a frame by name in the document tree."""
    for page in doc.get("children", []):
        for frame in page.get("children", []):
            if frame.get("name") == name:
                return frame
    return None

def find_text_nodes(node, results=None):
    """Recursively find all TEXT nodes."""
    if results is None:
        results = []
    if node.get("type") == "TEXT":
        results.append(node)
    for child in node.get("children", []):
        find_text_nodes(child, results)
    return results

def find_nodes_by_name(node, name, results=None):
    """Find all nodes with a given name."""
    if results is None:
        results = []
    if node.get("name") == name:
        results.append(node)
    for child in node.get("children", []):
        find_nodes_by_name(child, name, results)
    return results

def bbox(node):
    """Get absolute bounding box."""
    b = node.get("absoluteBoundingBox", {})
    return (b.get("x", 0), b.get("y", 0), b.get("width", 0), b.get("height", 0))

def fill_color(node):
    """Get the first visible solid fill color as hex string."""
    fills = node.get("fills", []) or []
    for f in fills:
        if f.get("type") == "SOLID" and f.get("visible", True) != False:
            c = f["color"]
            return f"0x{int(c['r']*255):02X}{int(c['g']*255):02X}{int(c['b']*255):02X}"
    return None

def text_color(node):
    """Get text fill color."""
    return fill_color(node)

def get_text(node):
    return node.get("characters", "")

def font_size(node):
    style = node.get("style", {}) or {}
    return style.get("fontSize", 14)

def rel_pos(parent_node, child_node):
    """Get child position relative to parent."""
    px, py, pw, ph = bbox(parent_node)
    cx, cy, cw, ch = bbox(child_node)
    return (cx - px, cy - py)

# ── Find the frame ──────────────────────────────────────────────────────
lvgl_frame = find_frame(doc, "LVGL_Test")
if not lvgl_frame:
    print("ERROR: LVGL_Test frame not found")
    exit(1)

fx, fy, fw, fh = bbox(lvgl_frame)
print(f"Found LVGL_Test: {fw}x{fh} @ ({fx},{fy})")

# ── Collect all text nodes ──────────────────────────────────────────────
all_texts = find_text_nodes(lvgl_frame)
for t in all_texts:
    x, y, w, h = bbox(t)
    rx, ry = rel_pos(lvgl_frame, t)
    print(f"  TEXT '{get_text(t)}' @ rel({rx},{ry}) {w}x{h}  color={text_color(t)}")

# ── Build widget list ───────────────────────────────────────────────────
# We'll organize by section based on Y position
widgets = []

# Sort texts by Y then X position
all_texts.sort(key=lambda t: (bbox(t)[1], bbox(t)[0]))

# ── Generate C code ─────────────────────────────────────────────────────
HEADER = f"""#ifndef UI_{SCREEN_NAME.upper()}_H
#define UI_{SCREEN_NAME.upper()}_H
#ifdef __cplusplus
extern "C" {{
#endif

#include "lvgl.h"

void ui_{SCREEN_NAME}_init(void);
void ui_{SCREEN_NAME}_load(void);

#ifdef __cplusplus
}}
#endif
#endif
"""

def generate_c_code():
    """Generate ui_lvgl_test.c with all widgets."""
    
    lines = []
    lines.append(f'#include "ui_{SCREEN_NAME}.h"')
    lines.append('#include "ui_style.h"')
    lines.append('#include "ui_defs.h"')
    lines.append('')
    
    # Screen static struct
    lines.append('// ── Screen data ──────────────────────────────────────────────')
    lines.append('static lv_obj_t *screen;')
    lines.append('')
    
    # Widget declarations - we'll create named widgets for each text
    widget_vars = []
    for t in all_texts:
        txt = get_text(t).strip()
        # Create valid C identifier from text
        cname = txt.replace(' ', '_').replace('▶', 'play_').replace('▲', 'up_').replace('▼', 'dn_')
        cname = ''.join(c for c in cname if c.isalnum() or c == '_').strip('_').lower()
        if cname and cname[0].isdigit():
            cname = 'v_' + cname
        if not cname:
            cname = f'label_{all_texts.index(t)}'
        # Avoid duplicates
        base = cname
        counter = 1
        while cname in [w[0] for w in widget_vars]:
            cname = f'{base}_{counter}'
            counter += 1
        widget_vars.append((cname, t))
        x, y, w, h = bbox(t)
        lines.append(f'static lv_obj_t *label_{cname};  // "{txt}" @ ({x-fx:.0f},{y-fy:.0f})')
    
    lines.append('')
    lines.append('// ── Init function ────────────────────────────────────────────')
    lines.append(f'void ui_{SCREEN_NAME}_init(void)')
    lines.append('{')
    lines.append('    screen = lv_obj_create(NULL);')
    lines.append(f'    lv_obj_set_size(screen, {int(fw)}, {int(fh)});')
    
    # Background
    bg = fill_color(lvgl_frame)
    if bg:
        lines.append(f'    lv_obj_set_style_bg_color(screen, lv_color_hex({bg}), 0);')
        lines.append(f'    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);')
    
    lines.append('')
    lines.append('    // ── Labels ──')
    
    for cname, t in widget_vars:
        x, y, w, h = bbox(t)
        rx, ry = rel_pos(lvgl_frame, t)
        txt = get_text(t).replace('"', '\\"')
        tc = text_color(t)
        fs = font_size(t)
        
        lines.append(f'')
        lines.append(f'    // {txt}')
        lines.append(f'    label_{cname} = lv_label_create(screen);')
        lines.append(f'    lv_obj_set_pos(label_{cname}, {int(rx)}, {int(ry)});')
        if w > 0:
            lines.append(f'    lv_obj_set_width(label_{cname}, {int(w)});')
        lines.append(f'    lv_label_set_text(label_{cname}, "{txt}");')
        
        if tc:
            lines.append(f'    lv_obj_set_style_text_color(label_{cname}, lv_color_hex({tc}), 0);')
        
        # Map font size to LVGL font
        fs_map = {8: 'LV_FONT_MONTSERRAT_8', 10: 'LV_FONT_MONTSERRAT_10',
                  12: 'LV_FONT_MONTSERRAT_12', 14: 'LV_FONT_MONTSERRAT_14',
                  16: 'LV_FONT_MONTSERRAT_16', 18: 'LV_FONT_MONTSERRAT_18',
                  20: 'LV_FONT_MONTSERRAT_20', 22: 'LV_FONT_MONTSERRAT_22',
                  24: 'LV_FONT_MONTSERRAT_24'}
        for sz_key in sorted(fs_map.keys(), reverse=True):
            if fs >= sz_key:
                lines.append(f'    lv_obj_set_style_text_font(label_{cname}, {fs_map[sz_key]}, 0);')
                break
    
    lines.append('')
    lines.append('}')
    lines.append('')
    
    # Load function
    lines.append(f'void ui_{SCREEN_NAME}_load(void)')
    lines.append('{')
    lines.append('    lv_scr_load(screen);')
    lines.append('}')
    
    return '\n'.join(lines)

# ── Write output ────────────────────────────────────────────────────────
OUT_DIR.mkdir(parents=True, exist_ok=True)
(OUT_DIR / "src").mkdir(exist_ok=True)
(OUT_DIR / "include").mkdir(exist_ok=True)

# Header
h_path = OUT_DIR / "include" / f"ui_{SCREEN_NAME}.h"
h_path.write_text(HEADER)
print(f"Written: {h_path}")

# Source
c_code = generate_c_code()
c_path = OUT_DIR / "src" / f"ui_{SCREEN_NAME}.c"
c_path.write_text(c_code)
print(f"Written: {c_path}")
print(f"\nGenerated {len(all_texts)} labels in {c_path}")
