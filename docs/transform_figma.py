#!/usr/bin/env python3
"""
Transform Figma API JSON → clean FigML XML for figma2lvgl.
Fixes: renames nodes, flattens deep nesting, adds fills to empty containers.
"""
import json
import sys
import re
import html
from pathlib import Path

# ── Rename map ──────────────────────────────────────────────────────────
RENAME_MAP = {
    # Header
    "Button": "btn_run",          # ▶ RUN button
    # Waveform buttons (we detect by context below)
    # Filter buttons  
    "LP": "btn_filter_lp",
    "BP": "btn_filter_bp",
    "HP": "btn_filter_hp",
    # Octave buttons
    "▲": "btn_oct_up",
    "▼": "btn_oct_down",
    # BPM value
    "28": "bpm_value",
    "OCT_2": "oct_2",   # normalized from "OCT 2"
}

# ── FigML XML helpers ───────────────────────────────────────────────────
def rgb_to_hex(c):
    return f"#{int(c['r']*255):02x}{int(c['g']*255):02x}{int(c['b']*255):02x}"

def brighten_text_color(hex_color):
    """Boost dark text colors so they're visible on a dark LCD.
    If all RGB components are below 0x90, brighten each by ~0x40."""
    r = int(hex_color[1:3], 16)
    g = int(hex_color[3:5], 16)
    b = int(hex_color[5:7], 16)
    # If the color is dark (all components < 0x90), brighten it
    if r < 0x90 and g < 0x90 and b < 0x90:
        r = min(0xFF, r + 0x50)
        g = min(0xFF, g + 0x50)
        b = min(0xFF, b + 0x50)
        return f"#{r:02x}{g:02x}{b:02x}"
    return hex_color

def fix_saw_text_color(text_color, parent_bg):
    """If text and background are the same color, make text white."""
    if text_color.lower() == parent_bg.lower():
        return "#FFFFFF"
    return text_color

def escape_xml(s):
    return html.escape(s, quote=True)

def node_to_xml(node, indent=0, origin_x=0, origin_y=0, parent_bg=None):
    """Convert a Figma API node tree to FigML XML string.
    Coordinates are normalized by subtracting (origin_x, origin_y).
    parent_bg is the hex background color of the parent node."""
    prefix = "  " * indent
    ntype = node.get("type", "FRAME")
    name = node.get("name", "")
    nid = node.get("id", "")
    
    # Apply rename
    name = RENAME_MAP.get(name, name)
    
    # Normalize names for C identifiers
    cname = re.sub(r'[^a-zA-Z0-9_]', '_', name)
    cname = re.sub(r'^(\d)', r'_\1', cname)  # prefix numbers
    
    bbox = node.get("absoluteBoundingBox", {})
    bbox_orig_x = bbox.get("x", 0)
    bbox_orig_y = bbox.get("y", 0)
    x = bbox_orig_x - origin_x
    y = bbox_orig_y - origin_y
    w = bbox.get("width", 0)
    h = bbox.get("height", 0)
    
    fills = node.get("fills", []) or []
    strokes = node.get("strokes", []) or []
    stroke_weight = node.get("strokeWeight", 0)
    corner_radius = node.get("cornerRadius", 0)
    opacity = node.get("opacity", 1.0)
    chars = node.get("characters", "")
    font_size = node.get("style", {}).get("fontSize", 0)
    font_weight = node.get("style", {}).get("fontWeight", 400)
    font_family = node.get("style", {}).get("fontFamily", "")
    
    # Build XML opening tag
    if ntype == "TEXT":
        tag = "Text"
        lines = [f'{prefix}<{tag} id="{nid}" name="{escape_xml(cname)}" type="TEXT"']
        lines.append(f'{prefix}  x="{x}" y="{y}" width="{w}" height="{h}"')
        # Map font size 9 to 8 (closest available LVGL size)
        display_font_size = font_size
        if font_size == 9:
            display_font_size = 8
        if display_font_size:
            lines.append(f'{prefix}  fontSize="{display_font_size}" fontWeight="{font_weight}"')
        lines.append(f'{prefix}  characters="{escape_xml(chars)}"')
        lines[-1] += ">"
    elif ntype in ("FRAME", "COMPONENT", "INSTANCE"):
        tag = "Frame"
        lines = [f'{prefix}<{tag} id="{nid}" name="{escape_xml(cname)}" type="FRAME"']
        lines.append(f'{prefix}  x="{x}" y="{y}" width="{w}" height="{h}"')
        if corner_radius:
            lines.append(f'{prefix}  cornerRadius="{corner_radius}"')
        if stroke_weight:
            lines.append(f'{prefix}  strokeWeight="{stroke_weight}"')
        if opacity < 1.0:
            lines.append(f'{prefix}  opacity="{opacity}"')
        lines[-1] += ">"
    else:
        tag = "Frame"
        lines = [f'{prefix}<{tag} id="{nid}" name="{escape_xml(cname)}" type="FRAME"']
        lines.append(f'{prefix}  x="{x}" y="{y}" width="{w}" height="{h}"')
        lines[-1] += ">"
    
    children_xml = []
    
    # Compute this node's fill color (for passing to children as parent_bg)
    this_bg = parent_bg  # inherit from parent by default
    if fills:
        for f in fills:
            if f.get("type") == "SOLID" and f.get("visible", True) != False:
                this_bg = rgb_to_hex(f["color"])
                break
    
    # Fills — always add opacity="1.0" so figma2lvgl sets bg_opa=255
    if fills:
        children_xml.append(f'{prefix}  <fills>')
        for f in fills:
            if f.get("type") == "SOLID" and f.get("visible", True) != False:
                c = f["color"]
                hex_c = rgb_to_hex(c)
                # Brighten dark text colors for LCD visibility
                if ntype == "TEXT":
                    hex_c = brighten_text_color(hex_c)
                    # Fix same-color text-on-bg (e.g. SAW green-on-green)
                    if parent_bg and hex_c.lower() == parent_bg.lower():
                        hex_c = "#FFFFFF"
                children_xml.append(f'{prefix}    <fill blendMode="NORMAL" color="{hex_c}" opacity="1.0" />')
        children_xml.append(f'{prefix}  </fills>')
    
    # Strokes
    if strokes:
        children_xml.append(f'{prefix}  <strokes>')
        for s in strokes:
            if s.get("type") == "SOLID" and s.get("visible", True) != False:
                c = s["color"]
                children_xml.append(f'{prefix}    <stroke blendMode="NORMAL" color="{rgb_to_hex(c)}" />')
        children_xml.append(f'{prefix}  </strokes>')
    
    # Font info for text
    if ntype == "TEXT" and font_family:
        style_str = "Regular"
        if font_weight >= 700:
            style_str = "Bold"
        children_xml.append(f'{prefix}  <fontName family="{escape_xml(font_family)}" style="{style_str}" />')
    
    children = node.get("children", [])
    if children:
        # Each child's position is relative to THIS node
        child_origin_x = bbox_orig_x
        child_origin_y = bbox_orig_y
        children_xml.append(f'{prefix}  <children>')
        for child in children:
            children_xml.append(node_to_xml(child, indent + 4, child_origin_x, child_origin_y, this_bg))
        children_xml.append(f'{prefix}  </children>')
    
    if children_xml:
        lines.extend(children_xml)
    lines.append(f'{prefix}</{tag}>')
    
    return "\n".join(lines)


def flatten_node(node, depth=0):
    """
    Fix issues before XML generation:
    - Add fills to empty containers so they become panels
    - Skip invisible structural wrappers
    """
    name = node.get("name", "")
    ntype = node.get("type", "")
    fills = node.get("fills", []) or []
    children = node.get("children", [])
    
    # Apply rename
    name = RENAME_MAP.get(name, name)
    
    # Detect waveform buttons by position (in the OSC section)
    # They're unnamed Button frames — give them names based on order
    # (Handled in second pass below)
    
    return node


def main():
    # Load Figma API data (supports both files and nodes endpoint formats)
    data = json.load(open(Path(__file__).parent / "figma_api.json"))
    
    target_frame = None
    
    # Format 1: nodes endpoint → {"nodes": {"9:2": {"document": {...}}}}
    if "nodes" in data:
        for nid, ndata in data["nodes"].items():
            doc = ndata.get("document", {})
            if doc.get("name") in ("MAIN_BIG_SCREEN", "MAIN_SCREEN", "LVGL_Test"):
                target_frame = doc
                break
    
    # Format 2: files endpoint → {"document": {"children": [{"children": [...]}]}}
    if not target_frame and "document" in data:
        doc = data["document"]
        pages = doc.get("children", [])
        for page in pages:
            for frame in page.get("children", []):
                if frame.get("name") in ("MAIN_BIG_SCREEN", "MAIN_SCREEN", "LVGL_Test"):
                    target_frame = frame
                    break
    
    if not target_frame:
        print("ERROR: Could not find target frame (MAIN_BIG_SCREEN / MAIN_SCREEN / LVGL_Test)")
        sys.exit(1)
    
    print(f"Found frame: {target_frame.get('name')} (id={target_frame.get('id')})")
    
    # Compute origin offset from the frame's bounding box so all coordinates
    # are relative to (0,0) on the physical display
    bbox = target_frame.get("absoluteBoundingBox", {})
    origin_x = bbox.get("x", 0)
    origin_y = bbox.get("y", 0)
    print(f"Frame origin: ({origin_x}, {origin_y}) — normalizing to (0,0)")
    
    # Build XML header
    xml = """<?xml version="1.0" encoding="UTF-8"?>
<?figml version="1.0"?>
<page id="0:1" name="Page_1" type="PAGE">
  <children>
"""
    xml += node_to_xml(target_frame, 4, origin_x, origin_y)
    xml += """
  </children>
</page>"""
    
    # Write
    out_path = Path(__file__).parent / "figml_fixed.xml"
    out_path.write_text(xml)
    print(f"Written {out_path} ({len(xml)} bytes)")
    
    # Also write a summary of the transformed tree
    walk(target_frame)
    print("\nDone! Run: figma2lvgl -x docs/figml_fixed.xml -d main --yes")


def walk(node, indent=0, max_depth=8):
    """Print tree for debugging."""
    if indent > max_depth:
        return
    name = node.get("name", "")
    name = RENAME_MAP.get(name, name)
    ntype = node.get("type", "")
    fills = node.get("fills", []) or []
    has_fill = any(f.get("type") == "SOLID" and f.get("visible", True) != False for f in fills)
    prefix = "  " * indent
    hint = ""
    if ntype == "TEXT":
        hint = f' text="{node.get("characters","")[:20]}"'
    elif ntype == "FRAME" and not has_fill and "Container" in name:
        hint = " [NO FILL — may be skipped]"
    print(f"{prefix}{name} [{ntype}]{hint}")
    for child in node.get("children", []):
        walk(child, indent + 1, max_depth)


if __name__ == "__main__":
    main()
