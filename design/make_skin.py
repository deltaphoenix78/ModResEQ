#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026-2027 deltaphoenix78
"""make_skin.py - draws ModResEQ's screens and writes skins/ (run it after a build, then build again):

    python3 plugins/ModResEQ/design/make_skin.py

The look follows a Serge panel, like Kraken: white metal, black outlines, black knobs, blue for voltages, red for
gates and danger, amber lamps. The module pages use the SDK's own layout code (tools/gen_ui.py); this script adds what
ui.json cannot say: the ten bands side by side on the main page, several pages on one function key, and the matrix.
Needs Pillow.
"""
import json, math, os, shutil, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__)); PROJ = os.path.dirname(HERE); SDK = os.path.dirname(os.path.dirname(PROJ))
sys.path.insert(0, os.path.join(SDK, "tools"))
import gen_ui as G, skin_art as A
from PIL import Image, ImageDraw
OUT = os.path.join(PROJ, "skins")

PANEL, INK, GREY = "fff6f4ee", "ff17171a", "ff55555c"
RED, BLUE, AMBER = "ffd2322d", "ff2f45a5", "fff2a02c"
STYLE = {"background": PANEL, "accent": RED, "text": INK, "muted": GREY}
BANDS = ["29 Hz", "61 Hz", "115 Hz", "218 Hz", "411 Hz", "777 Hz", "1.5 kHz", "2.8 kHz", "5.2 kHz", "11 kHz"]
SRC = ["Envelope", "Slope A", "Slope B", "Smooth", "Stepped", "Random", "Shift", "Gate"]
DST = BANDS + ["Feedback", "All Bands"]
DST_SHORT = ["29", "61", "115", "218", "411", "777", "1.5k", "2.8k", "5.2k", "11k", "Fdbk", "All"]

# ---------------------------------------------------------------------------------------------------- the pages
def k(p, **o): return dict(param=p, widget="knob", **o)
def menu(p): return k(p, overlay="menu")
def sw(p): return dict(param=p, widget="switch")
def bi(p): return k(p, polarity="bipolar")
E = "empty"
CV = BANDS + ["Feedback", "All"]
def ins(a, b): return [menu(n + " In") for n in CV[a:b]] + [bi(n + " Amt") for n in CV[a:b]]
# (page name, function key, controls, panels: (title, first row, last row, colour))
PAGES = [
    ("EQ", 0, [E] * 12 + [bi("All Bands"), bi("Input"), sw("Output"), k("Level")], None),
    ("BAND INS", 1, ins(0, 4) + ins(4, 8), [("29 HZ TO 218 HZ", 0, 1, BLUE), ("411 HZ TO 2.8 KHZ", 2, 3, BLUE)]),
    ("MORE INS", 1, ins(8, 12), [("5.2 KHZ, 11 KHZ, FEEDBACK, ALL BANDS", 0, 1, BLUE)]),
    ("SLOPES", 2, sum([[sw(c + " Function"), menu(c + " Input"), menu("%s To" % c), bi("%s Amt" % c), k(c + " Rise"), k(c + " Fall"), E, E] for c in "AB"], []),
     [("UNIVERSAL SLOPE A", 0, 1, BLUE), ("UNIVERSAL SLOPE B", 2, 3, BLUE)]),
    ("SMOOTH", 2, [sw("Smooth"), menu("Smooth Input"), menu("Smooth To"), bi("Smooth Amt"), k("Smooth Time"), E, E, E,
                   sw("Stepped"), menu("Stepped Input"), menu("Stepped To"), bi("Stepped Amt"), menu("Stepped Clock"), k("Step Size"), E, E],
     [("SMOOTH", 0, 1, BLUE), ("STEPPED", 2, 3, BLUE)]),
    ("SHIFT", 3, [bi("Ripple"), sw("Ripple Way"), k("Ripple Glide"), E, menu("Shift Input"), menu("Shift Clock"), menu("Tempo Rate"), E,
                  sw("Random Type"), menu("Random Clock"), menu("Random To"), bi("Random Amt"), k("Random Rate"), E, E, E],
     [("ANALOG SHIFT REGISTER", 0, 1, BLUE), ("RANDOM SOURCE", 2, 3, BLUE)]),
    ("ENVELOPE", 3, [sw("Listen To"), k("Sensitivity"), menu("Env To"), bi("Env Amt"), k("Env Rise"), k("Env Fall"), k("Threshold"), E],
     [("ENVELOPE DETECTOR", 0, 1, RED)]),
    ("MATRIX", 4, None, None),
    ("SETUP", 5, [menu("Tempo Rate"), sw("Limiter"), sw("Lights"), E], [("SETUP", 0, 0, INK)]),
]

# ---------------------------------------------------------------------------------------------------- pictures
def save(c, name): c.image().save(os.path.join(OUT, name))
def border_title(c, text, x, y, colour):
    """A title that interrupts the panel outline, as on the Serge panels."""
    f = A.font(22 * A.SS, "Bold"); w = sum(f.getlength(ch) for ch in text) / A.SS + 1.5 * (len(text) - 1)
    c.rect((x - 8, y - 14, w + 16, 28), PANEL); c.text(text, x, y, 22, colour, "Bold", "lm", spacing=1.5)
def panel_page(name, panels):
    c = A.Canvas(A.PAGE_W, A.PAGE_H, PANEL)
    for title, r0, r1, colour in panels:
        y0, y1 = A.SLOT_Y[r0] - 11, A.SLOT_Y[r1] + A.SLOT_H + 11
        c.panel((11, y0, 1258, y1 - y0), radius=14, fill=PANEL, outline=INK, width=2.5)
        border_title(c, title, 44, y0 + 1, colour)
    save(c, name)

def knob_strip(size, name, bipolar, frames=127):
    """A fluted black Serge knob with a white line, and an arc that fills with the value."""
    S = 4; w = size * S; mid = w / 2; ims = []
    for f in range(frames):
        im = Image.new("RGBA", (w, w), (0, 0, 0, 0)); d = ImageDraw.Draw(im); t = f / (frames - 1); a = 135 + 270 * t
        R = mid * 0.95; box = [mid - R, mid - R, mid + R, mid + R]; wd = int(mid * 0.12)
        d.arc(box, 135, 405, fill=A.rgba("ffc9c6bd"), width=wd)
        if bipolar: d.arc(box, min(a, 270), max(a, 270) + 0.5, fill=A.rgba(BLUE), width=wd)
        elif f: d.arc(box, 135, a, fill=A.rgba(BLUE), width=wd)
        r = mid * 0.70
        pts = [(mid + (r - mid * 0.055 * (1 + math.cos(8 * math.radians(q)))) * math.cos(math.radians(q + a)),
                mid + (r - mid * 0.055 * (1 + math.cos(8 * math.radians(q)))) * math.sin(math.radians(q + a))) for q in range(0, 360, 3)]
        d.polygon(pts, fill=A.rgba(INK))
        ca, sa = math.cos(math.radians(a)), math.sin(math.radians(a))
        d.line([mid + r * .30 * ca, mid + r * .30 * sa, mid + r * .92 * ca, mid + r * .92 * sa], fill=(255, 255, 255, 255), width=max(3, int(mid * 0.09)))
        ims.append(im.resize((size, size), Image.LANCZOS))
    A.film_strip(ims, os.path.join(OUT, name))

def buttons():
    for n, w in ((2, 120), (3, 77), (4, 56)):
        for state, fill in (("on", AMBER), ("off", PANEL)):
            c = A.Canvas(w, 56); c.panel((1, 1, w - 2, 54), radius=9, fill=fill, outline=INK, width=2); save(c, "seg%d_%s.png" % (n, state))
    for state in ("on", "off"):                                   # a toggle switch with a red bat handle
        c = A.Canvas(64, 32); on = state == "on"
        c.panel((1, 1, 62, 30), radius=15, fill=AMBER if on else "ffd9d6cc", outline=INK, width=2)
        x = 48 if on else 16; c.ellipse((x - 11, 5, 22, 22), fill=RED if on else INK); save(c, "toggle_%s.png" % state)


# ----- the main page: ten bands, Feedback and Mix side by side, then an ordinary row of four -----
CX, CW, CT, CB = 14, 1252 / 12.0, 36, 466                             # the columns: left edge, pitch, top and bottom of the panel
KNOB, KY, VY = 84, 330, 418                                           # knob size, its top, the value's top
COL_Y, COL_W, COL_H = 57, 88, 401                                       # the part of a column that can be touched
BAR_W, BAR_Y, BAR_H, STEPS = 56, 92, 224, 25
def col_x(i): return CX + CW * i
def bar_y(v): return 10 + (BAR_H - 20) * (1 - v)                      # v: 0 .. 1 over the knob's travel
def bar_strip():
    """The band's level now: up from the middle for boost, amber, red once it resonates; down for cut, blue."""
    fr = []
    for f in range(STEPS):
        c = A.Canvas(BAR_W, BAR_H); v = f / (STEPS - 1.0)
        c.panel((13, 4, 30, BAR_H - 8), radius=9, fill="ffe4e1d8", outline=INK, width=2)
        for t, w in ((1 / 6.0, 7), (0.5, 11), (5 / 6.0, 7)):
            y = bar_y(t)
            c.line([(0, y), (w, y)], INK, 2); c.line([(BAR_W - w, y), (BAR_W, y)], INK, 2)
        def fill(a, b, colour):
            y0, y1 = bar_y(max(a, b)), bar_y(min(a, b))
            if y1 - y0 > 0.5: c.panel((17, y0, 22, y1 - y0), radius=5, fill=colour)
        if v > 0.5:
            fill(0.5, min(v, 5 / 6.0), AMBER)
            if v > 5 / 6.0 + 0.01: fill(5 / 6.0, v, RED)
        elif v < 0.5: fill(v, 0.5, "ff5f77c0")
        y = bar_y(v); c.panel((8, y - 6, 40, 12), radius=5, fill=INK); c.line([(14, y), (42, y)], "ffffffff", 2)
        fr.append(c)
    A.film_strip(fr, os.path.join(OUT, "bar.png"))
def eq_page():
    c = A.Canvas(A.PAGE_W, A.PAGE_H, PANEL)
    c.panel((11, CT, 1258, CB - CT), radius=14, fill=PANEL, outline=INK, width=2.5)
    border_title(c, "RESONANT EQUALIZER", 44, CT + 1, INK)
    x = col_x(10); c.line([(x, CT + 14), (x, CB - 14)], INK, 2)
    for i, n in enumerate(BANDS):
        num, unit = n.split()
        c.text(num if unit == "Hz" else num + "k", col_x(i) + CW / 2, 72, 27, BLUE if i % 2 == 0 else RED, "Bold", "mm")
    for i, n in ((10, "Feedback"), (11, "Mix")): c.text(n, col_x(i) + CW / 2, 312, 23, INK, "SemiBold", "mm")
    cx = col_x(11)                                                    # MAIN's way back to the input
    c.panel((cx - 44, 192, 88, 62), radius=9, fill="ffe4e1d8", outline=INK, width=2.5); c.text("EQ", cx, 223, 28, INK, "Bold", "mm")
    c.line([(cx + 44, 223), (cx + 76, 223), (cx + 76, 150), (cx - 76, 150), (cx - 76, 223), (cx - 58, 223)], RED, 4)
    c.polygon([(cx - 62, 213), (cx - 62, 233), (cx - 45, 223)], fill=RED)
    c.text("Hit", cx + 6, 87, 25, INK, "SemiBold", "lm")
    save(c, "page_eq.png")
    fr = []
    for on in (0, 1):
        q = A.Canvas(36, 36); q.ellipse((3, 3, 30, 30), fill=AMBER if on else "ff3a2c18", outline=INK, width=3)
        if on: q.ellipse((10, 7, 12, 8), fill="ffffe2a8")
        fr.append(q)
    A.film_strip(fr, os.path.join(OUT, "hit.png"))

MX0, MY0, MW, MH = 110, 50, 96, 71                                    # the matrix: first cell, cell pitch
def matrix_page(q):
    r0, c0 = 4 * (q // 3), 4 * (q % 3); c = A.Canvas(A.PAGE_W, A.PAGE_H, PANEL)
    c.panel((MX0 - 3 + c0 * MW, MY0 - 3 + r0 * MH, 4 * MW + 1, 4 * MH + 1), radius=10, fill="fffbe6bd")
    for i in range(9): c.line([(MX0 - 2, MY0 - 2 + i * MH), (MX0 - 2 + 12 * MW, MY0 - 2 + i * MH)], INK if i % 4 == 0 else "ffb5b2a8", 2.5 if i % 4 == 0 else 1)
    for i in range(13): c.line([(MX0 - 2 + i * MW, MY0 - 2), (MX0 - 2 + i * MW, MY0 - 2 + 8 * MH)], INK if i % 4 == 0 else "ffb5b2a8", 2.5 if i % 4 == 0 else 1)
    for i, t in enumerate(SRC): c.text(t, MX0 - 10, MY0 + MH * (i + .5) - 2, 23, RED if t == "Gate" else BLUE, "SemiBold", "rm")
    for i, t in enumerate(DST_SHORT): c.text(t, MX0 + MW * (i + .5), 25, 25, (BLUE if i % 2 == 0 else RED) if i < 10 else INK, "SemiBold", "mm")
    save(c, "page_matrix%d.png" % (q + 1))

# ---------------------------------------------------------------------------------------------------- the skin
def get(o, key):
    for a in o:
        if a[0] == key: return a[1]
def data(): return G.obj(("version", 1), ("handleName", "Data"))
def cell(size, overlay, *widgets):
    return G.component_definition(G.control_actions(overlay), [G.focus_child(STYLE, size)] +
        [G.entry(n, t, d, b, "No", "Show", "Always") for n, t, d, b in widgets], "00000000")
def no_menus(o):
    """Takes out the MPC's menu of choices. For a plugin it opens (double tap, or the big encoder pushed) an empty screen that
    only the MENU button leaves. Turning a knob or the encoder still steps through the choices."""
    menu = lambda x: isinstance(x, list) and any(isinstance(a, tuple) and a in (("additionalData", "menu overlay"), ("key", "menu overlay")) for a in x)
    if isinstance(o, tuple): no_menus(o[1])
    elif isinstance(o, list):
        o[:] = [x for x in o if not menu(x)]
        for x in o: no_menus(x)
def check(tui):
    text = G.dump_json(tui)
    for bad in ("MenuOverlay", "menu overlay"):
        if bad in text: raise SystemExit("make_skin.py: the skin still has a %s, which traps the player on an empty screen" % bad)
def main():
    if os.path.isdir(OUT): shutil.rmtree(OUT)
    os.makedirs(OUT)
    params, _ = G.load_params_and_mpe(os.path.join(PROJ, "build", "params.json")); table = G.ParamTable(params)
    spec = {"kit": "mpc-red", "qlinkGroups": "rows", "style": STYLE, "pages": []}
    for name, fn, controls, panels in PAGES:
        if controls is None: continue
        bg = "page_%s.png" % name.lower().replace(" ", "_"); page = {"name": name, "background": bg, "controls": controls}
        if name == "EQ":
            page["art"] = [dict(image="bar.png", x=round(col_x(i) + (CW - BAR_W) / 2), y=BAR_Y, w=BAR_W, h=BAR_H, param="Show %d" % (i + 1), frames=STEPS) for i in range(10)] \
                + [dict(image="hit.png", x=round(col_x(11)) - 40, y=69, w=36, h=36, param="Hit Light", frames=2)]
        else: panel_page(bg, panels)
        spec["pages"].append(page)
    tmp = os.path.join(tempfile.mkdtemp(), "ui.json"); json.dump(spec, open(tmp, "w"))
    pages, style, knob_image, frames, kit, groups, _m = G.load_ui(tmp, table)
    kit_dir, assets = G.kit_dir_for(kit, os.path.join(PROJ, "build"), OUT)

    plain_overlay = G.overlay_component                             # the MPC draws its big knob and menus in white: keep them on black
    G.overlay_component = lambda t, d, bg: plain_overlay(t, d, "ff1e1d1e")
    tui, ql = G.build_tui(pages, params, style, knob_image, frames, assets, groups), G.build_qlinks(pages, params, groups)
    for img in G.referenced_images(tui, set()):
        src = os.path.join(kit_dir, img)
        if os.path.isfile(src): shutil.copy2(src, os.path.join(OUT, img))
    eq_page(); bar_strip(); buttons()
    knob_strip(90, "knob_uni.png", False); knob_strip(90, "knob_bi.png", True); knob_strip(50, "knob_cell.png", True, 101)

    centred = "horizontallyCentred verticallyCentred"
    size, msize = (COL_W, COL_H), (MW - 5, MH - 5)
    def column(image, overlay):
        return cell(size, overlay, ("knob", "Knob", G.knob_filmstrip_data(image, 127), "%d %d %d %d" % ((COL_W - KNOB) // 2, KY - COL_Y, KNOB, KNOB)),
                    ("value", "Label", G.label_data("Value", INK, 24.0, centred), "0 %d %d 40" % (VY - COL_Y, COL_W)))
    pdata = get(tui, "pageData"); defs = get(get(pdata, "componentDefinitions"), "localComponentDefinitions")
    for key, comp in (("bandColumn", column("knob_bi.png", "knob overlay bipolar")), ("plainColumn", column("knob_uni.png", "knob overlay")),
                      ("matrixCell", cell(msize, "knob overlay bipolar", ("knob", "Knob", G.knob_filmstrip_data("knob_cell.png", 101), "0 8 50 50"),
                                          ("value", "Label", G.label_data("Value", INK, 22.0), "50 13 41 40")))):
        defs.append(G.obj(("key", key), ("value", comp)))

    tabs, qmap = get(pdata, "tabs"), get(get(ql, "Screen Mode Q-Links"), "map")
    by_name = {get(t, "tabName"): (t, q) for t, q in zip(list(tabs), list(qmap))}
    del tabs[:]; del qmap[:]
    subs = {}
    def add(name, fn, comp, rects, links):
        sub = subs.get(fn, 0); subs[fn] = sub + 1
        tabs.append(G.obj(("version", 1), ("tabName", name), ("fnKeyIndex", fn), ("fnKeySubIndex", sub), ("componentDefinition", comp), ("qlinkBoundsData", rects)))
        qmap.append(G.obj(("Tab", fn + 1), ("SubTab", sub + 1), ("Bank Direction", "RowTopDown"), ("Q-Links", links)))
    def place(kind, p, x, y, w, h): return G.entry(p.name, kind, data(), "%d %d %d %d" % (x, y, w, h), "Yes", "Hide", "Always", remap=[("Data", p.handle)])
    for name, fn, controls, _p in PAGES:
        if controls is not None:
            t, q = by_name[name]; comp, rects, links = get(t, "componentDefinition"), get(t, "qlinkBoundsData"), get(q, "Q-Links")
            if name == "EQ":                                          # the twelve columns are the top three rows of Q-Links
                ps = [table.lookup(n, "eq") for n in BANDS + ["Feedback", "Mix"]]
                get(comp, "componentsData").extend(place("bandColumn" if i < 10 else "plainColumn", p, round(col_x(i) + (CW - COL_W) / 2), COL_Y, *size) for i, p in enumerate(ps))
                num = {G.slot_qlink(i // 4, i % 4): p.index for i, p in enumerate(ps)}
                links = G.Obj((n, num.get(int(n.split()[1]), v)) for n, v in links)
                left = [round(col_x(i) + (CW - COL_W) / 2) for i in range(12)]
                rects = ["%d %d %d %d" % (left[4 * r] - 6, COL_Y - 6, left[4 * r + 3] + COL_W - left[4 * r] + 12, COL_H + 12) for r in range(3)] + list(rects)
            add(name, fn, comp, rects, links); continue
        for q in range(6):                                            # the whole matrix six times; each has its own sixth on the Q-Links
            matrix_page(q); r0, c0 = 4 * (q // 3), 4 * (q % 3)
            cross = lambda r, c: table.lookup("%s>%s" % (SRC[r], DST[c]), "matrix")
            kids = [place("matrixCell", cross(r, c), MX0 + c * MW, MY0 + r * MH, *msize) for r in range(8) for c in range(12)]
            links = {G.slot_qlink(r, c): cross(r0 + r, c0 + c).index for r in range(4) for c in range(4)}
            rects = ["%d %d %d %d" % (MX0 - 2 + c0 * MW, MY0 - 2 + (r0 + r) * MH, 4 * MW - 1, MH - 1) for r in range(4)]
            add("MATRIX", fn, G.component_definition([], kids, PANEL, bg_image="page_matrix%d.png" % (q + 1)), rects,
                G.Obj(("Q-Link %d" % n, links[n]) for n in range(1, 17)))
    no_menus(tui)
    for d in defs:                                                    # on buttons and switches the big encoder only turns
        if str(get(d, "key")).startswith(("radio", "toggle")):
            acts = get(get(d, "value"), "actions"); acts[:] = [a for a in acts if get(a, "handler") != "Show Overlay"]
    check(tui)
    for name, o in (("TUI.json", tui), ("Q-Links.json", ql)):
        with open(os.path.join(OUT, name), "w", encoding="utf-8", newline="\n") as f: f.write(G.dump_json(o) + "\n")
    mb = sum(w * h * 4 for w, h in (Image.open(os.path.join(OUT, f)).size for f in os.listdir(OUT) if f.endswith(".png"))) / 1e6
    print("skins/: %d pages, pictures %.0f MB in the MPC's memory" % (len(tabs), mb))
if __name__ == "__main__": main()
