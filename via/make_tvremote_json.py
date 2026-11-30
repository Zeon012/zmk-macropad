"""Writes via/tvremote.json, the VIA definition for the TV remote shield, from
boards/shields/tvremote/tvremote.overlay (key positions and matrix transform).

Keys sit where they are on the remote (1 VIA unit = 10 mm, keys 0.8 units).
customKeycodes: the macropad's eight (same order as src/via/via_keycodes.c),
then SELECT DVD / VIDEO, then one per IR function in include/dt-bindings/zmk/ir.h order.

Run: python via/make_tvremote_json.py
"""
import json
import re
from pathlib import Path

HERE = Path(__file__).parent
overlay = (HERE.parent / "boards/shields/tvremote/tvremote.overlay").read_text()
macropad = json.loads((HERE / "macropad.json").read_text())

attrs = re.findall(r"<&key_physical_attrs\s+(\d+)\s+(\d+)\s+(-?\d+)\s+(-?\d+)[^>]*>\s*//\s*(.+)", overlay)
rc = re.findall(r"RC\((\d+),\s*(\d+)\)", overlay)
rows = int(re.search(r"rows\s*=\s*<(\d+)>", overlay).group(1))
cols = int(re.search(r"columns\s*=\s*<(\d+)>", overlay).group(1))
assert len(attrs) == len(rc), (len(attrs), len(rc))

# One KLE row per key: a new row starts one unit below the last, so y is relative.
keymap, last_y = [], -1.0
for (w, h, x, y, name), (r, c) in sorted(zip(attrs, rc), key=lambda k: (int(k[0][3]), int(k[0][2]))):
    xu, yu = int(x) / 100, int(y) / 100
    keymap.append([{"x": round(xu, 2), "y": round(yu - (last_y + 1), 2), "w": int(w) / 100, "h": int(h) / 100},
                   f"{r},{c}"])
    last_y = yu

IR_FUNCTIONS = [
    ("Power", "Power"), ("Vol+", "Volume up"), ("Vol-", "Volume down"), ("Mute", "Mute"),
    ("Ch+", "Channel up"), ("Ch-", "Channel down"),
    *[(str(n), f"Digit {n}") for n in range(10)],
    ("Up", "Up"), ("Down", "Down"), ("Left", "Left"), ("Right", "Right"), ("OK", "OK"), ("Menu", "Menu"),
    ("Back", "Back"), ("Home", "Home"), ("Exit", "Exit"), ("Info", "Info"), ("Input", "Input"), ("Guide", "Guide"),
    ("Play", "Play"), ("Pause", "Pause"), ("Stop", "Stop"), ("FF", "Fast forward"), ("Rew", "Rewind"),
    ("Next", "Next"), ("Prev", "Previous"), ("Rec", "Record"), ("Red", "Red"), ("Green", "Green"),
    ("Yellow", "Yellow"), ("Blue", "Blue"), ("Subs", "Subtitles"), ("Audio", "Audio"), ("Eject", "Eject"),
    ("Sleep", "Sleep"), ("Temp+", "Temperature up"), ("Temp-", "Temperature down"), ("Mode", "Mode"),
    ("Fan", "Fan"),
]
assert len(IR_FUNCTIONS) == 48
custom = macropad["customKeycodes"][:8] + [
    {"name": "DVD", "title": "SELECT DVD: infrared, code set 1", "shortName": "DVD"},
    {"name": "VIDEO", "title": "SELECT VIDEO: Bluetooth keyboard", "shortName": "VIDEO"},
] + [{"name": f"IR {short}", "title": f"Infrared: {title} (from the code set in use)", "shortName": f"IR{short}"}
     for short, title in IR_FUNCTIONS]
assert len(custom) <= 64   # QK_KB range

definition = {
    "name": "TV Remote (ZMK)",
    "vendorId": "0x1209",
    "productId": "0x0002",
    "matrix": {"rows": rows, "cols": cols},
    "customKeycodes": custom,
    "menus": [],
    "keycodes": [],
    "layouts": {"keymap": keymap},
}
(HERE / "tvremote.json").write_text(json.dumps(definition, indent=2) + "\n")
print(f"via/tvremote.json: {len(keymap)} keys, matrix {rows}x{cols}, {len(custom)} custom keycodes")
