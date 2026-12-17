"""The retained Demos sub-page (docs/dev/ui-visual-design.md sections 3, 6, 8,
9 and 13.13; FLOW-013, FLOW-050): DEMOS on the Multiplayer page goes one level
deeper to guis/menu/demos.rui on the sub-page frame; Back climbs out onto DEMOS.

Modern streamlined Master-Detail library matching Join Game and Start Server:
- Full-bleed responsive workspace expanding across 4:3, 16:10, 16:9, 21:9 and
  32:9 (up to 1400 dp max width), stacking cleanly in portrait (< 1:1) and
  enlarging targets/cards in VR (view.variant=="vr").
- Unified Command & Filter Bar: filter chips (ALL / MULTI-VIEW / RENDER /
  LEGACY / INCOMPLETE), recessed inline Search bar (name or map), crisp iconic
  utility buttons with tooltips (Refresh, Open Folder) and a 3-way View
  Switcher persisted in ui_demosView (0 Table, 1 Media List, 2 Graphical Tiles).
- Three sleek views using each recording's MP-22 thumbnail or map levelshot:
  * 0: Compact Table (aligned NAME / MAP / DATE / DURATION columns).
  * 1: Media List (chamfered strip cards with 94x54 dp art thumbnail, format
       badge and duration).
  * 2: Graphical Tiles (responsive 3-col on 16:9+ / 2-col on 4:3, portrait &
       VR chamfered media cards with full-bleed art, scrim, format pill,
       duration badge and title/map/date).
- Docked Right-Hand Demo Inspector (bottom horizontal deck in portrait) with
  hero 16:10 art preview, error overlay banner, format/status/detail telemetry
  and crisp non-wordy footer (1-word PLAY + iconic Delete button).
"""
from __future__ import annotations

from build_retained_screens import (
    ACCEL, ASPECT_STATE, BOTTOM_TO_PAGE, CANVAS_W, CRUMB_SCALE, CRUMB_SLOT, CRUMB_SPAN,
    FULL, LANGUAGES, LARGER, OLIVE, ORANGE, PAGE_TITLE_H, PAGE_TITLE_W, RAIL_CARD,
    SUBPAGE_SLOT, TEXT, TITLE_SLOT, TOP_TO_PAGE, TOP_TO_SUBPAGE, U, VALUE,
    VERB_DELETE, VERB_PLAY, Document, absolute, by_language, colour, confirmation,
    crumb_fits, crumb_transform, fixed_text, framing_bands, group, keyword, label,
    length, linear, lit_field, number, objectives_scrollbar, page_prompts, page_title,
    path, picture, rgb, row_prompt, solid, stroke, text_source, text_times, text_width,
    track, transform, typeface, variant_is, vector,
)
from retained_mp_menus import dedupe_symbols
from retained_saves import BACKING_ALPHA, ERROR, HEADING, PLACEHOLDER, backing, lines_needed, table_text
from retained_tooltips import CARD as TOOLTIP_CARD, ENTER as TOOLTIP_ENTER, LEAVE as TOOLTIP_LEAVE, STATE as TOOLTIP_STATE
from retained_tooltips import card as tooltip_card

ROWS = 64                      # RETAINED_DEMO_ROWS in the session
TITLE = "#str_41500"           # DEMOS
COLUMNS = (("name", "#str_231530"), ("map", "#str_200040"), ("date", "#str_200243"), ("length", "#str_231531"))
TAGS = (("tag-mvd", "#str_41503"), ("tag-render", "#str_41504"), ("tag-legacy", "#str_41505"), ("tag-incomplete", "#str_41506"))

ROW_H_TABLE = 32.0
ROW_H_TABLE_VR = 42.0
ROW_H_LIST = 66.0
ROW_H_LIST_VR = 78.0
TILE_H = 178.0
TILE_H_VR = 196.0
TILE_HERO_H = 102.0
TILE_HERO_H_VR = 112.0


def _f(fraction: float, dp: float = 0.0) -> dict:
    return {"fraction": fraction, "dp": dp}


def _s(name: str) -> dict:
    return {"state": name}


def _eq(a, b) -> dict:
    return {"op": "==", "args": [a, b]}


def _ne(a, b) -> dict:
    return {"op": "!=", "args": [a, b]}


def _and(a, b) -> dict:
    return {"op": "&&", "args": [a, b]}


def _or(a, b) -> dict:
    return {"op": "||", "args": [a, b]}


def _not(a) -> dict:
    return {"op": "!", "args": [a]}


def _sel(cond, yes, no) -> dict:
    return {"op": "select", "args": [cond, yes, no]}


def _icon_folder(tint: list) -> list:
    """Crisp 14x12 dp folder icon for Open Demos Folder."""
    return [
        path("folder", [
            (_f(0.5, -7), _f(0.5, -5.5)), (_f(0.5, -1.5), _f(0.5, -5.5)),
            (_f(0.5, 0), _f(0.5, -3.5)), (_f(0.5, 7), _f(0.5, -3.5)),
            (_f(0.5, 7), _f(0.5, 5.5)), (_f(0.5, -7), _f(0.5, 5.5)),
        ], stroke=stroke(solid(tint), 1.4)),
    ]


def _icon_trash(tint: list) -> list:
    """Crisp 14x14 dp trash-can icon for Delete Demo."""
    return [
        path("lid", [(_f(0.5, -6), _f(0.5, -4.5)), (_f(0.5, 6), _f(0.5, -4.5))],
             closed=False, stroke=stroke(solid(tint), 1.5)),
        path("handle", [(_f(0.5, -2.5), _f(0.5, -4.5)), (_f(0.5, -2.5), _f(0.5, -6.5)),
                        (_f(0.5, 2.5), _f(0.5, -6.5)), (_f(0.5, 2.5), _f(0.5, -4.5))],
             closed=False, stroke=stroke(solid(tint), 1.3)),
        path("bin", [(_f(0.5, -4.5), _f(0.5, -4)), (_f(0.5, -3.5), _f(0.5, 6.5)),
                     (_f(0.5, 3.5), _f(0.5, 6.5)), (_f(0.5, 4.5), _f(0.5, -4))],
             closed=False, stroke=stroke(solid(tint), 1.4)),
        path("rib1", [(_f(0.5, -1.5), _f(0.5, -1.5)), (_f(0.5, -1.2), _f(0.5, 4))],
             closed=False, stroke=stroke(solid(tint), 1.2)),
        path("rib2", [(_f(0.5, 1.5), _f(0.5, -1.5)), (_f(0.5, 1.2), _f(0.5, 4))],
             closed=False, stroke=stroke(solid(tint), 1.2)),
    ]


def check_demo_text_fits() -> None:
    """Every shipped language's text fits its box; generation fails otherwise."""
    one_line = [
        ("#str_231523", "marine", 17.0, 178.0),
        ("#str_234284", "marine", 14, 140.0),
        ("#str_234286", "lowpixel", 12.5, 86.0),
        ("#str_231114", "marine", 20, 360.0),
        ("#str_231116", "marine", 15, 300.0),
        ("#str_231117", "marine", 15, 300.0),
        (TITLE, "marine", 18, U * 300),
        ("#str_41556", "marine", 18, 316.0),
    ]
    wrapped = [
        ("#str_231115", "lowpixel", 15, 380.0, 3),
        ("#str_231118", "lowpixel", 15, 380.0, 3),
        ("#str_234296", "lowpixel", 15, 380.0, 3),
        ("#str_231119", "lowpixel", 14, 280.0, 3),
        ("#str_231120", "lowpixel", 14, 280.0, 3),
    ]
    for key, face, size, width in one_line:
        texts = table_text(key)
        if sorted(texts) != sorted(LANGUAGES):
            raise SystemExit(f"{key} is missing from {sorted(set(LANGUAGES) - set(texts))}")
        for language, text in texts.items():
            if text_width(face, text, size) > width:
                raise SystemExit(f"{key} in {language} ({text!r}) needs {text_width(face, text, size):.0f} dp of {width:.0f}")
    for key, face, size, width, allowed in wrapped:
        texts = table_text(key)
        if sorted(texts) != sorted(LANGUAGES):
            raise SystemExit(f"{key} is missing from {sorted(set(LANGUAGES) - set(texts))}")
        for language, text in texts.items():
            if lines_needed(face, text, size, width) > allowed:
                raise SystemExit(f"{key} in {language} needs {lines_needed(face, text, size, width)} lines of {allowed}")


def _filter_chip(doc: Document, ident: str, key: str, index: int, vr_cond: dict) -> dict:
    """A chamfered filter chip (ALL, Multi-view, Render, Legacy, Incomplete)."""
    from retained_join_game import chamfer_outline
    chosen = _eq(_s("demos.filter"), index)
    shape = chamfer_outline(cut_tl=5.0)
    bg = vector(f"{ident}-plate", {**FULL, "opacity": number(0.42), "pointer-events": keyword("none")}, [
        path("f", shape, fill=solid([0, 0, 0, 0.7])),
        path("r", [(0.6, _f(1, -0.6)), (0.6, 5.2), (5.2, 0.6), (_f(1, -0.6), 0.6)], closed=False,
             stroke=stroke(solid(rgb(OLIVE, 0.72)), 1.0)),
    ])
    lit = vector(f"{ident}-plate-set", {**FULL, "display": keyword("none"), "pointer-events": keyword("none")}, [
        path("f", shape, fill=solid(rgb(ORANGE, 0.28))),
        path("e", chamfer_outline(cut_tl=5.0, inset=0.6), stroke=stroke(solid(rgb(ORANGE)), 1.2)),
    ])
    doc.bind(f"{ident}-plate-set.display", f"{ident}-plate-set", "display", _sel(chosen, "block", "none"))
    lbl = label(f"{ident}-label", key, {
        "position": keyword("relative"), "display": keyword("block"),
        **typeface("lowpixel", 12.5, 22, [1, 1, 1, 0.76]), "white-space": keyword("nowrap"),
        "pointer-events": keyword("none"),
    })
    doc.bind(f"{ident}-label.color", f"{ident}-label", "color",
             [_sel(chosen, 1, 1), _sel(chosen, 1, 1), _sel(chosen, 1, 1), _sel(chosen, 0.98, 0.76)])

    event = f"filterTag{index}"
    if index == 0:
        doc.events[event] = [{"op": "setState", "values": {"demos.filter": 0}}, {"op": "action", "action": "filter"}]
    else:
        doc.events[event] = [
            {"op": "setState", "values": {"demos.filter": _sel(chosen, 0, index)}},
            {"op": "action", "action": "filter"},
        ]
    ids = doc.states(ident, {
        "default": [(f"{ident}-plate", "opacity", number(0.42))],
        "hover": [(f"{ident}-plate", "opacity", number(0.85))],
        "focus": [(f"{ident}-plate", "opacity", number(1))],
        "pressed": [(f"{ident}-plate", "opacity", number(1))],
        "disabled": [(f"{ident}-plate", "opacity", number(0.2))],
    })
    node = group(ident, {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("row"),
        "align-items": keyword("center"), "justify-content": keyword("center"),
        "height": length(28), "padding-left": length(10), "padding-right": length(10),
        "margin-right": length(4), "margin-bottom": length(4), "flex-shrink": number(0),
    }, [bg, lit, lbl], control={"role": "button", "label": key, "tooltip": key, "event": event, "states": ids})
    doc.bind(f"vr.{ident}.height", ident, "height", _sel(vr_cond, 38.0, 28.0))
    return node


def _demo_search_bar(doc: Document, vr_cond: dict) -> dict:
    """Recessed inline Demo Search field + contextual clear cross."""
    from retained_join_game import _icon_cross, _icon_search, chamfer_outline, icon_button

    doc.state["demos.search"] = {"type": "string", "initial": ""}
    doc.session("demosSearch", "demosSearch")
    doc.session("demosSearchClear", "demosSearchClear")
    doc.events["demoSearchEntered"] = [{"op": "action", "action": "demosSearch"}]

    shape = chamfer_outline(cut_tl=6.0)
    bg = vector("demo-search-plate", {**FULL, "opacity": number(0.88), "pointer-events": keyword("none")}, [
        path("bg", shape, fill=solid([0.03, 0.045, 0.03, 0.94])),
        path("rail", chamfer_outline(cut_tl=6.0, inset=0.5), stroke=stroke(solid(rgb(OLIVE, 0.52)), 1.0)),
    ])
    focus_rail = vector("demo-search-focus", {**FULL, "opacity": number(0), "pointer-events": keyword("none")}, [
        path("rail", chamfer_outline(cut_tl=6.0, inset=0.6), stroke=stroke(solid(rgb(ORANGE)), 1.3)),
    ])
    icon = vector("demo-search-icon", {
        "position": keyword("relative"), "display": keyword("block"), "width": length(16), "height": length(16),
        "margin-left": length(8), "margin-right": length(4), "flex-shrink": number(0), "pointer-events": keyword("none"),
    }, _icon_search([1, 1, 1, 0.55]))

    parts = {part: f"demo-search-{part}" for part in ("viewport", "text", "selection", "caret", "composition", "validation")}
    whole = [(0, 0), (_f(1), 0), (_f(1), _f(1)), (0, _f(1))]
    ink = lambda name, tint, w, h: vector(name, {**absolute(left=0, top=0, width=w, height=h), "display": keyword("block"),
                                                 "opacity": number(1), "pointer-events": keyword("none")},
                                          [path("ink", whole, fill=solid(tint))])
    text_node = label(parts["text"], PLACEHOLDER, {
        **absolute(left=2, top=0, width=4096, height=26),
        **typeface("lowpixel", 13.5, 26, rgb(VALUE, 0.95)), "white-space": keyword("pre"), "text-align": keyword("left"),
    })
    hint = label("demo-search-hint", "#str_234285", {
        **absolute(left=2, top=0, right=2), "bottom": length(0), "display": keyword("block"),
        **typeface("lowpixel", 12.5, 26, [1, 1, 1, 0.36]), "white-space": keyword("nowrap"),
        "overflow": keyword("hidden"), "text-overflow": keyword("ellipsis"), "pointer-events": keyword("none"),
        "opacity": number(1),
    })
    has_q = _ne(_s("demos.search"), "")
    doc.bind("demo-search-hint.display", "demo-search-hint", "display", _sel(has_q, "none", "block"))
    viewport = group(parts["viewport"], {
        "position": keyword("relative"), "display": keyword("block"), "flex-grow": number(1), "min-width": length(0),
        "height": length(26), "overflow": keyword("hidden"),
    }, [hint, ink(parts["selection"], rgb(ORANGE, 0.4), 0, 26), text_node,
        ink(parts["caret"], [1, 1, 1, 1], 1, 26), ink(parts["composition"], rgb(ORANGE), 0, 1)])
    validation = label(parts["validation"], PLACEHOLDER, {
        **absolute(left=0, top=0, width=0, height=0), "display": keyword("none"),
        **typeface("lowpixel", 11, 14, rgb(ERROR)),
    })
    action = "enter.demo-search"
    doc.actions[action] = {"input": "string", "operation": "ui.state.set",
                           "arguments": {"key": "demos.search", "value": {"input": "value"}, "event": "demoSearchEntered"}}
    ids = doc.states("demo-search", {
        "default": [("demo-search-plate", "opacity", number(0.88)), ("demo-search-focus", "opacity", number(0)),
                    ("demo-search-hint", "opacity", number(1))],
        "hover": [("demo-search-plate", "opacity", number(1)), ("demo-search-focus", "opacity", number(0.6)),
                  ("demo-search-hint", "opacity", number(0.85))],
        "focus": [("demo-search-plate", "opacity", number(1)), ("demo-search-focus", "opacity", number(1)),
                  ("demo-search-hint", "opacity", number(0))],
        "pressed": [("demo-search-plate", "opacity", number(1)), ("demo-search-focus", "opacity", number(1)),
                    ("demo-search-hint", "opacity", number(0))],
        "disabled": [("demo-search-plate", "opacity", number(0.35)), ("demo-search-focus", "opacity", number(0)),
                     ("demo-search-hint", "opacity", number(0.35))],
    })
    field = group("demo-search", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("row"),
        "align-items": keyword("center"), "flex-grow": number(1), "min-width": length(0), "height": length(28),
    }, [bg, focus_rail, icon, viewport, validation], control={
        "role": "text", "label": "#str_234285", "tooltip": "#str_234285", "action": action,
        "value": _s("demos.search"), "maxBytes": 31, "allowEmpty": True, "parts": parts, "states": ids,
    })
    doc.bind("vr.demo-search.height", "demo-search", "height", _sel(vr_cond, 38.0, 28.0))

    clear_btn = icon_button(doc, "demo_search_clear", "#str_234284", tooltip_key="#str_234284",
                            paths_rest=_icon_cross(rgb(VALUE), 4.0), action="demosSearchClear",
                            width=26.0, height=28.0, vr_cond=vr_cond, cut=0.0)
    clear_btn["properties"]["display"] = keyword("none")
    clear_btn["properties"]["margin-left"] = length(2)
    doc.bind("demo_search_clear.display", "demo_search_clear", "display", _sel(has_q, "flex", "none"))

    return group("demo-search-wrap", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("row"),
        "align-items": keyword("center"), "flex-grow": number(1), "min-width": length(120), "max-width": length(280),
        "margin-left": length(6), "margin-right": length(6), "margin-bottom": length(4),
    }, [field, clear_btn])


def _adaptive_demo_item(doc: Document, index: int, is_table: dict, is_list: dict, is_tile: dict,
                        tile_3col: dict, vr_cond: dict) -> dict:
    """One adaptive demo item (`row-<i>`): switches cleanly between Compact
    Table (0), Media List with 94x54 dp thumbnail (1), and Graphical Tiles (2)."""
    from retained_join_game import chamfer_outline

    ident, key = f"row-{index}", f"demos.row{index}"
    for field in ("name", "map", "date", "length", "kind", "shot"):
        doc.state[f"{key}.{field}"] = {"type": "string", "initial": ""}
    doc.state[f"{key}.playable"] = {"type": "boolean", "initial": True}

    demo_idx = {"op": "+", "args": [_s("demos.first"), index]}
    visible = {"op": "<", "args": [demo_idx, _s("demos.count")]}
    selected = _eq(_s("demos.selected"), demo_idx)

    # Background plates (shared frame + hover/selected/focus feedback)
    tile_shape = chamfer_outline(cut_tl=8.0, cut_br=10.0)
    bg = vector(f"{ident}-plate", {**FULL, "pointer-events": keyword("none")}, [
        path("bg", tile_shape, fill=solid([0.04, 0.055, 0.035, 0.72])),
        path("rule", [(0, _f(1, -0.5)), (_f(1), _f(1, -0.5))], closed=False,
             stroke=stroke(solid(rgb(OLIVE, 0.25)), 1.0)),
    ])
    card_edge = vector(f"{ident}-card-edge", {**FULL, "display": keyword("none"), "pointer-events": keyword("none")}, [
        path("e", chamfer_outline(cut_tl=8.0, cut_br=10.0, inset=0.6), stroke=stroke(solid(rgb(OLIVE, 0.45)), 1.0)),
    ])
    doc.bind(f"{ident}-card-edge.display", f"{ident}-card-edge", "display", _sel(is_table, "none", "block"))

    hover = vector(f"{ident}-hover", {**FULL, "opacity": number(0), "pointer-events": keyword("none")}, [
        path("w", tile_shape, fill=solid(rgb(ORANGE, 0.14))),
    ])
    sel_node = vector(f"{ident}-selected", {**FULL, "display": keyword("none"), "pointer-events": keyword("none")}, [
        path("w", tile_shape, fill=linear((0, 0), (_f(1), 0), [(0, rgb(ORANGE, 0.28)), (1, rgb(ORANGE, 0.08))])),
        path("rail", [(0, 0), (3.5, 0), (3.5, _f(1)), (0, _f(1))], fill=solid(rgb(ORANGE))),
        path("e", chamfer_outline(cut_tl=8.0, cut_br=10.0, inset=0.7), stroke=stroke(solid(rgb(ORANGE, 0.9)), 1.4)),
    ])
    doc.bind(f"{ident}-selected.display", f"{ident}-selected", "display", _sel(selected, "block", "none"))
    focus_node = vector(f"{ident}-focus", {**FULL, "opacity": number(0), "pointer-events": keyword("none")}, [
        path("e", chamfer_outline(cut_tl=8.0, cut_br=10.0, inset=0.7), stroke=stroke(solid(rgb(ORANGE)), 1.8)),
    ])

    # --- 1. Compact Table Row (view == 0) ---
    cell_props = {"position": keyword("relative"), "display": keyword("block"), "white-space": keyword("nowrap"),
                  "overflow": keyword("hidden"), "text-overflow": keyword("ellipsis"), "pointer-events": keyword("none")}
    t_name = label(f"{ident}-name", PLACEHOLDER, {
        **cell_props, "flex-grow": number(1), "min-width": length(0), "padding-right": length(8),
        **typeface("lowpixel", 14.5, 22, [1, 1, 1, 0.92]),
    })
    t_map = label(f"{ident}-map", PLACEHOLDER, {
        **cell_props, "width": length(156), "flex-shrink": number(0), "padding-right": length(12), "box-sizing": keyword("border-box"),
        **typeface("lowpixel", 13.5, 22, [1, 1, 1, 0.68]),
    })
    t_date = label(f"{ident}-date", PLACEHOLDER, {
        **cell_props, "width": length(92), "flex-shrink": number(0), "padding-right": length(8),
        **typeface("lowpixel", 13.0, 22, [1, 1, 1, 0.62]),
    })
    t_len = label(f"{ident}-length", PLACEHOLDER, {
        **cell_props, "width": length(68), "flex-shrink": number(0), "text-align": keyword("right"),
        **typeface("lowpixel", 13.5, 22, rgb(VALUE, 0.92)),
    })
    for col_node, field in ((t_name, "name"), (t_map, "map"), (t_date, "date"), (t_len, "length")):
        doc.bind(f"{col_node['id']}.text", col_node["id"], "text", _s(f"{key}.{field}"))
    table_body = group(f"{ident}-table", {
        **FULL, "display": keyword("flex"), "flex-direction": keyword("row"), "align-items": keyword("center"),
        "padding-left": length(12), "padding-right": length(12), "box-sizing": keyword("border-box"),
        "pointer-events": keyword("none"),
    }, [t_name, t_map, t_date, t_len])
    doc.bind(f"{ident}-table.display", f"{ident}-table", "display", _sel(is_table, "flex", "none"))

    # --- 2. Media List Strip (view == 1) ---
    m_shot = picture(f"{ident}-mshot", "", {
        "position": keyword("relative"), "display": keyword("block"), "width": length(94), "height": length(54),
        "margin-right": length(12), "flex-shrink": number(0), "background-color": colour([0, 0, 0, 0.6]),
        "pointer-events": keyword("none"),
    }, fit="cover")
    doc.bind(f"{ident}-mshot.image", f"{ident}-mshot", "image", _s(f"{key}.shot"))
    m_name = label(f"{ident}-mname", PLACEHOLDER, {
        **cell_props, "width": length(100, "%"), **typeface("marine", 14.5, 20, [1, 1, 1, 0.95]),
        "margin-bottom": length(3),
    })
    doc.bind(f"{ident}-mname.text", f"{ident}-mname", "text", _s(f"{key}.name"))
    m_sub = group(f"{ident}-msub", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("row"),
        "align-items": keyword("center"), "width": length(100, "%"), "pointer-events": keyword("none"),
    }, [
        label(f"{ident}-mkind", PLACEHOLDER, {**cell_props, "margin-right": length(10), **typeface("lowpixel", 12.0, 16, rgb(VALUE, 0.9))}),
        label(f"{ident}-mmap", PLACEHOLDER, {**cell_props, "flex-grow": number(1), "min-width": length(0), "margin-right": length(8),
                                             **typeface("lowpixel", 12.5, 16, [1, 1, 1, 0.68])}),
        label(f"{ident}-mdate", PLACEHOLDER, {**cell_props, "margin-right": length(10), **typeface("lowpixel", 12.0, 16, [1, 1, 1, 0.56])}),
        label(f"{ident}-mlen", PLACEHOLDER, {**cell_props, **typeface("lowpixel", 13.0, 16, rgb(VALUE, 0.96))}),
    ])
    for cid, fld in (("mkind", "kind"), ("mmap", "map"), ("mdate", "date"), ("mlen", "length")):
        doc.bind(f"{ident}-{cid}.text", f"{ident}-{cid}", "text", _s(f"{key}.{fld}"))
    m_meta = group(f"{ident}-mmeta", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("column"),
        "justify-content": keyword("center"), "flex-grow": number(1), "min-width": length(0),
        "pointer-events": keyword("none"),
    }, [m_name, m_sub])
    media_body = group(f"{ident}-media", {
        **FULL, "display": keyword("none"), "flex-direction": keyword("row"), "align-items": keyword("center"),
        "padding-left": length(8), "padding-right": length(12), "box-sizing": keyword("border-box"),
        "pointer-events": keyword("none"),
    }, [m_shot, m_meta])
    doc.bind(f"{ident}-media.display", f"{ident}-media", "display", _sel(is_list, "flex", "none"))

    # --- 3. Graphical Tile Card (view == 2) ---
    g_shot = picture(f"{ident}-gshot", "", {**FULL, "pointer-events": keyword("none")}, fit="cover")
    doc.bind(f"{ident}-gshot.image", f"{ident}-gshot", "image", _s(f"{key}.shot"))
    g_scrim = vector(f"{ident}-gscrim", {**FULL, "pointer-events": keyword("none")}, [
        path("g", [(0, 0), (_f(1), 0), (_f(1), _f(1)), (0, _f(1))],
             fill=linear((0, 0), (0, _f(1)), [(0, [0, 0, 0, 0.45]), (0.45, [0, 0, 0, 0.18]), (1, [0, 0, 0, 0.90])])),
    ])
    g_kind_lbl = label(f"{ident}-gkind", PLACEHOLDER, {
        "position": keyword("relative"), "display": keyword("block"),
        **typeface("lowpixel", 11.0, 15, [1, 1, 1, 0.94]), "white-space": keyword("nowrap"),
        "pointer-events": keyword("none"),
    })
    doc.bind(f"{ident}-gkind.text", f"{ident}-gkind", "text", _s(f"{key}.kind"))
    g_kind_pill = group(f"{ident}-gkind-pill", {
        "position": keyword("relative"), "display": keyword("block"), "padding-left": length(6), "padding-right": length(6),
        "padding-top": length(1), "padding-bottom": length(1), "background-color": colour([0, 0, 0, 0.72]),
        "pointer-events": keyword("none"),
    }, [g_kind_lbl])
    g_len_lbl = label(f"{ident}-glen", PLACEHOLDER, {
        "position": keyword("relative"), "display": keyword("block"),
        **typeface("lowpixel", 11.5, 15, rgb(VALUE, 0.96)), "white-space": keyword("nowrap"),
        "pointer-events": keyword("none"),
    })
    doc.bind(f"{ident}-glen.text", f"{ident}-glen", "text", _s(f"{key}.length"))
    g_len_pill = group(f"{ident}-glen-pill", {
        "position": keyword("relative"), "display": keyword("block"), "padding-left": length(6), "padding-right": length(6),
        "padding-top": length(1), "padding-bottom": length(1), "background-color": colour([0, 0, 0, 0.72]),
        "pointer-events": keyword("none"),
    }, [g_len_lbl])
    g_top = group(f"{ident}-gtop", {
        **absolute(left=6, right=6, top=6), "display": keyword("flex"), "flex-direction": keyword("row"),
        "justify-content": keyword("space-between"), "align-items": keyword("center"), "pointer-events": keyword("none"),
    }, [g_kind_pill, g_len_pill])
    g_hero = group(f"{ident}-ghero", {
        "position": keyword("relative"), "display": keyword("block"), "width": length(100, "%"),
        "height": length(TILE_HERO_H), "overflow": keyword("hidden"), "pointer-events": keyword("none"),
    }, [g_shot, g_scrim, g_top])
    doc.bind(f"vr.{ident}-ghero.height", f"{ident}-ghero", "height", _sel(vr_cond, TILE_HERO_H_VR, TILE_HERO_H))

    g_name = label(f"{ident}-gname", PLACEHOLDER, {
        **cell_props, "width": length(100, "%"), **typeface("marine", 13.5, 19, [1, 1, 1, 0.96]),
        "margin-bottom": length(3),
    })
    doc.bind(f"{ident}-gname.text", f"{ident}-gname", "text", _s(f"{key}.name"))
    g_map = label(f"{ident}-gmap", PLACEHOLDER, {
        **cell_props, "flex-grow": number(1), "min-width": length(0), "margin-right": length(6),
        **typeface("lowpixel", 12.0, 16, [0.76, 0.82, 0.62, 0.88]),
    })
    doc.bind(f"{ident}-gmap.text", f"{ident}-gmap", "text", _s(f"{key}.map"))
    g_date = label(f"{ident}-gdate", PLACEHOLDER, {
        **cell_props, "flex-shrink": number(0), **typeface("lowpixel", 11.5, 16, [1, 1, 1, 0.54]),
    })
    doc.bind(f"{ident}-gdate.text", f"{ident}-gdate", "text", _s(f"{key}.date"))
    g_foot = group(f"{ident}-gfoot", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("column"),
        "justify-content": keyword("center"), "flex-grow": number(1), "width": length(100, "%"),
        "padding-left": length(9), "padding-right": length(9), "padding-top": length(6), "padding-bottom": length(6),
        "box-sizing": keyword("border-box"), "pointer-events": keyword("none"),
    }, [g_name, group(f"{ident}-gmeta", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("row"),
        "justify-content": keyword("space-between"), "width": length(100, "%"), "pointer-events": keyword("none"),
    }, [g_map, g_date])])
    tile_body = group(f"{ident}-tile", {
        **FULL, "display": keyword("none"), "flex-direction": keyword("column"),
        "pointer-events": keyword("none"),
    }, [g_hero, g_foot])
    doc.bind(f"{ident}-tile.display", f"{ident}-tile", "display", _sel(is_tile, "flex", "none"))

    inner = group(f"{ident}-inner", {
        "position": keyword("relative"), "display": keyword("block"),
        "width": length(100, "%"), "height": length(100, "%"), "overflow": keyword("hidden"),
        "pointer-events": keyword("none"),
    }, [bg, card_edge, table_body, media_body, tile_body, hover, sel_node, focus_node])

    event = f"demosRow{index}"
    doc.events[event] = [
        {"op": "if", "condition": selected,
         "then": [{"op": "if", "condition": _s("demos.canPlay"), "then": [{"op": "action", "action": "play"}]}],
         "else": [{"op": "setState", "values": {"demos.pick": index}}, {"op": "action", "action": "select"}]}
    ]
    ids = doc.states(ident, {
        "default": [(f"{ident}-hover", "opacity", number(0)), (f"{ident}-focus", "opacity", number(0)),
                    (f"{ident}-name", "color", colour([1, 1, 1, 0.92]))],
        "hover": [(f"{ident}-hover", "opacity", number(1)), (f"{ident}-focus", "opacity", number(0)),
                  (f"{ident}-name", "color", colour([1, 1, 1, 1]))],
        "focus": [(f"{ident}-hover", "opacity", number(0.5)), (f"{ident}-focus", "opacity", number(1)),
                  (f"{ident}-name", "color", colour(rgb(ORANGE)))],
        "pressed": [(f"{ident}-hover", "opacity", number(1)), (f"{ident}-focus", "opacity", number(1)),
                    (f"{ident}-name", "color", colour(rgb(ORANGE)))],
        "disabled": [(f"{ident}-hover", "opacity", number(0)), (f"{ident}-focus", "opacity", number(0)),
                     (f"{ident}-name", "color", colour([1, 1, 1, 0.35]))],
    })

    row_h_table = _sel(vr_cond, ROW_H_TABLE_VR, _sel(LARGER, text_times(ROW_H_TABLE), ROW_H_TABLE))
    row_h_list = _sel(vr_cond, ROW_H_LIST_VR, ROW_H_LIST)
    row_h_tile = _sel(vr_cond, TILE_H_VR, TILE_H)
    slot_w = _sel(is_tile, _sel(tile_3col, 33.333, 50.0), 100.0)
    slot_h = _sel(is_tile, row_h_tile, _sel(is_list, row_h_list, row_h_table))

    slot = group(ident, {
        "position": keyword("relative"), "display": keyword("none"), "box-sizing": keyword("border-box"),
        "width": length(100, "%"), "height": length(ROW_H_TABLE),
        "padding-right": length(0), "padding-bottom": length(2), "flex-shrink": number(0),
    }, [inner], control={
        "role": "button", "label": PLACEHOLDER, "event": event, "states": ids,
        "prompt": row_prompt(VERB_PLAY, _and(selected, _s("demos.canPlay"))),
    })
    doc.bind(f"{ident}.display", ident, "display", _sel(visible, "block", "none"))
    doc.bind(f"{ident}.width", ident, "width", slot_w)
    doc.bind(f"{ident}.height", ident, "height", slot_h)
    doc.bind(f"{ident}.padding-right", ident, "padding-right", _sel(is_tile, 8.0, 0.0))
    doc.bind(f"{ident}.padding-bottom", ident, "padding-bottom", _sel(is_tile, 8.0, _sel(is_list, 6.0, 2.0)))
    return slot


def _inspector_panel(doc: Document, portrait: dict, wide_cols: dict, vr_cond: dict) -> dict:
    """Docked Demo Inspector (right panel on landscape, horizontal deck on
    portrait): hero chamfered preview + error banner, selected demo metadata,
    and concise non-wordy footer (1-word PLAY + iconic Delete button)."""
    from retained_join_game import chamfer_outline, icon_button

    has_sel = {"op": ">=", "args": [_s("demos.selected"), 0]}
    frame = vector("demo-inspector-frame", {**FULL, "pointer-events": keyword("none")}, [
        path("bg", chamfer_outline(cut_tr=10.0, cut_bl=14.0), fill=solid([0.035, 0.048, 0.03, 0.92])),
        path("rail", chamfer_outline(cut_tr=10.0, cut_bl=14.0, inset=0.6),
             stroke=stroke(solid(rgb(RAIL_CARD, 0.72)), 1.1)),
        path("accent", [(0.75, 18.0), (0.75, 0.75), (48.0, 0.75)], closed=False,
             stroke=stroke(solid(rgb(ORANGE, 0.78)), 1.5)),
    ])

    # Idle placeholder when no demo is selected
    idle_shot = picture("demo-idle-shot", "gfx/guis/loadscreens/generic", {
        "position": keyword("relative"), "display": keyword("block"),
        "width": length(100, "%"), "height": length(118), "opacity": number(0.35),
        "margin-bottom": length(12), "pointer-events": keyword("none"),
    }, fit="fill")
    idle = group("demo-inspector-idle", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("column"),
        "justify-content": keyword("center"), "flex-grow": number(1), "padding-left": length(14), "padding-right": length(14),
        "box-sizing": keyword("border-box"),
    }, [
        idle_shot,
        label("demo-idle-head", "#str_234287", {
            "position": keyword("relative"), "display": keyword("block"),
            **typeface("marine", 16.0, 22, [1, 1, 1, 0.65]), "margin-bottom": length(6),
        }),
        label("demo-idle-hint", "#str_234288", {
            "position": keyword("relative"), "display": keyword("block"),
            **typeface("lowpixel", 13.5, 19, [1, 1, 1, 0.45]), "white-space": keyword("normal"),
        }),
    ])
    doc.bind("demo-inspector-idle.display", "demo-inspector-idle", "display", _sel(has_sel, "none", "flex"))

    # Active inspector body
    shot = picture("demo-shot", "", {**FULL, "pointer-events": keyword("none")}, fit="cover")
    doc.bind("demo-shot.image", "demo-shot", "image", _s("demos.shot"))
    shot_frame = vector("demo-shot-frame", {**FULL, "pointer-events": keyword("none")}, [
        path("e", chamfer_outline(cut_tl=8.0, cut_br=8.0, inset=0.6), stroke=stroke(solid(rgb(OLIVE, 0.72)), 1.1)),
    ])
    error_strip = group("demo-error", {
        **absolute(left=0, right=0, bottom=0), "display": keyword("none"),
        "background-color": colour([0, 0, 0, 0.86]), "padding-left": length(8), "padding-right": length(8),
        "padding-top": length(5), "padding-bottom": length(5), "box-sizing": keyword("border-box"),
    }, [
        label("demo-error-text", PLACEHOLDER, {
            "position": keyword("relative"), "display": keyword("block"), "width": length(100, "%"),
            **typeface("lowpixel", 13.5, 17, rgb(ERROR)), "white-space": keyword("normal"),
        }),
    ])
    doc.bind("demo-error.display", "demo-error", "display", _sel(_ne(_s("demos.error"), ""), "block", "none"))
    doc.bind("demo-error-text.text", "demo-error-text", "text", _s("demos.error"))

    shot_box = group("demo-shot-back", {
        "position": keyword("relative"), "display": keyword("block"), "width": length(100, "%"),
        "height": length(164), "margin-bottom": length(10), "overflow": keyword("hidden"),
        "background-color": colour([0, 0, 0, 0.7]), "flex-shrink": number(0),
    }, [shot, error_strip, shot_frame])
    doc.bind("layout.demo-shot-back.height", "demo-shot-back", "height", _sel(portrait, 134.0, 164.0))
    doc.bind("layout.demo-shot-back.width", "demo-shot-back", "width", _sel(portrait, 42.0, 100.0))
    doc.bind("layout.demo-shot-back.margin-right", "demo-shot-back", "margin-right", _sel(portrait, 12.0, 0.0))
    shot_box["properties"]["margin-right"] = length(0)

    sel_name = label("demo-sel-name", PLACEHOLDER, {
        "position": keyword("relative"), "display": keyword("block"), "width": length(100, "%"),
        **typeface("marine", 17.0, 22, [1, 1, 1, 0.96]), "white-space": keyword("normal"),
        "margin-bottom": length(6),
    })
    doc.bind("demo-sel-name.text", "demo-sel-name", "text", _s("demos.selected_name"))

    def meta_pill(ident: str, state_key: str, tint: list) -> dict:
        lbl = label(f"{ident}-text", PLACEHOLDER, {
            "position": keyword("relative"), "display": keyword("block"),
            **typeface("lowpixel", 12.0, 17, tint), "white-space": keyword("nowrap"),
        })
        doc.bind(f"{ident}-text.text", f"{ident}-text", "text", _s(state_key))
        return group(ident, {
            "position": keyword("relative"), "display": keyword("block"),
            "padding-left": length(7), "padding-right": length(7), "padding-top": length(1), "padding-bottom": length(1),
            "margin-right": length(5), "margin-bottom": length(4),
            "background-color": colour([0.06, 0.08, 0.05, 0.9]),
            "border-width": length(1), "border-color": colour(rgb(OLIVE, 0.4)),
        }, [lbl])

    meta_pills = group("demo-meta-pills", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("row"),
        "flex-wrap": keyword("wrap"), "width": length(100, "%"), "margin-bottom": length(8),
    }, [
        meta_pill("demo-pill-map", "demos.selected_map", [0.85, 0.9, 0.74, 0.92]),
        meta_pill("demo-pill-len", "demos.selected_length", rgb(VALUE, 0.96)),
        meta_pill("demo-pill-date", "demos.selected_date", [1, 1, 1, 0.65]),
    ])

    kind_lbl = label("demo-kind", PLACEHOLDER, {
        "position": keyword("relative"), "display": keyword("block"), "width": length(100, "%"),
        **typeface("lowpixel", 14.5, 20, [1, 1, 1, 0.88]), "margin-bottom": length(4),
    })
    status_lbl = label("demo-status", PLACEHOLDER, {
        "position": keyword("relative"), "display": keyword("block"), "width": length(100, "%"),
        **typeface("lowpixel", 14.5, 20, [1, 1, 1, 0.92]), "margin-bottom": length(4),
    })
    detail_lbl = label("demo-detail", PLACEHOLDER, {
        "position": keyword("relative"), "display": keyword("block"), "width": length(100, "%"),
        **typeface("lowpixel", 13.5, 19, [1, 1, 1, 0.62]), "white-space": keyword("normal"),
    })
    doc.bind("demo-kind.text", "demo-kind", "text", _s("demos.kind"))
    doc.bind("demo-status.text", "demo-status", "text", _s("demos.status"))
    doc.bind("demo-detail.text", "demo-detail", "text", _s("demos.detail"))
    doc.bind("demo-status.color", "demo-status", "color", [
        _sel(_s("demos.playable"), 1, 0.8941), _sel(_s("demos.playable"), 1, 0.4275),
        _sel(_s("demos.playable"), 1, 0.3373), 0.92,
    ])

    meta_col = group("demo-inspector-meta", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("column"),
        "flex-grow": number(1), "min-width": length(0), "overflow": keyword("auto"),
    }, [sel_name, meta_pills, kind_lbl, status_lbl, detail_lbl])

    active_body = group("demo-inspector-active", {
        "position": keyword("relative"), "display": keyword("none"), "flex-direction": keyword("column"),
        "flex-grow": number(1), "min-height": length(0), "width": length(100, "%"),
        "padding-left": length(12), "padding-right": length(12), "padding-top": length(12), "padding-bottom": length(8),
        "box-sizing": keyword("border-box"), "overflow": keyword("hidden"),
    }, [shot_box, meta_col])
    doc.bind("demo-inspector-active.display", "demo-inspector-active", "display", _sel(has_sel, "flex", "none"))
    doc.bind("layout.demo-inspector-active.flex-direction", "demo-inspector-active", "flex-direction",
             _sel(portrait, "row", "column"))

    # Non-wordy Action Footer: 1-word PLAY primary plate + iconic Trash-Can Delete button
    play_shape = chamfer_outline(cut_bl=12.0)
    play_plate = vector("demo_play-plate", {**FULL, "opacity": number(0.86), "pointer-events": keyword("none")}, [
        path("bg", play_shape, fill=linear((0, 0), (_f(1), 0), [
            (0, rgb(OLIVE, 0.62)), (0.55, rgb(OLIVE, 0.40)), (1, rgb(OLIVE, 0.14))])),
        path("rail", [(0.75, 0), (0.75, _f(1, -12)), (12, _f(1, -0.75)), (_f(1), _f(1, -0.75))],
             closed=False, stroke=stroke(solid(rgb(ORANGE, 0.9)), 1.6)),
    ])
    play_focus = vector("demo_play-focus", {**FULL, "opacity": number(0), "pointer-events": keyword("none")}, [
        path("glow", play_shape, fill=linear((0, 0), (_f(1), 0), [(0, rgb(ORANGE, 0.34)), (1, rgb(ORANGE, 0.08))])),
        path("inset", [(3.5, 3), (3.5, _f(1, -11)), (13, _f(1, -3.5)), (_f(1, -10), _f(1, -3.5))],
             closed=False, stroke=stroke(solid(rgb(ORANGE)), 1.4)),
    ])
    play_marker = vector("demo_play-marker", {
        "position": keyword("relative"), "display": keyword("block"), "width": length(10), "height": length(10),
        "margin-right": length(9), "flex-shrink": number(0), "pointer-events": keyword("none"),
    }, [path("tri", [(0, 0), (10, 5), (0, 10)], fill=solid(rgb(ORANGE)))])
    play_lbl = label("demo_play-label", "#str_231523", {
        "position": keyword("relative"), "display": keyword("block"),
        **typeface("marine", 17.0, 22, [1, 1, 1, 0.96]), "white-space": keyword("nowrap"),
        "pointer-events": keyword("none"),
    })
    play_ids = doc.states("demo_play", {
        "default": [("demo_play-plate", "opacity", number(0.86)), ("demo_play-focus", "opacity", number(0)),
                    ("demo_play-label", "color", colour([1, 1, 1, 0.96]))],
        "hover": [("demo_play-plate", "opacity", number(1)), ("demo_play-focus", "opacity", number(0.65)),
                  ("demo_play-label", "color", colour(rgb(ORANGE)))],
        "focus": [("demo_play-plate", "opacity", number(1)), ("demo_play-focus", "opacity", number(1)),
                  ("demo_play-label", "color", colour(rgb(ORANGE)))],
        "pressed": [("demo_play-plate", "opacity", number(1)), ("demo_play-focus", "opacity", number(1)),
                    ("demo_play-label", "color", colour([1, 1, 1, 1]))],
        "disabled": [("demo_play-plate", "opacity", number(0.28)), ("demo_play-focus", "opacity", number(0)),
                     ("demo_play-label", "color", colour([1, 1, 1, 0.35]))],
    })
    play_btn = group("demo_play", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("row"),
        "align-items": keyword("center"), "justify-content": keyword("center"),
        "flex-grow": number(1), "height": length(40), "margin-right": length(8),
    }, [play_plate, play_focus, play_marker, play_lbl], control={
        "role": "button", "label": "#str_231523", "action": "play", "prompt": VERB_PLAY, "states": play_ids,
    })
    doc.bind("demo_play.enabled", "demo_play", "enabled", _s("demos.canPlay"))
    doc.bind("vr.demo_play.height", "demo_play", "height", _sel(vr_cond, 46.0, 40.0))

    del_btn = icon_button(doc, "demo_delete", "#str_231521", tooltip_key="#str_234295",
                          paths_rest=_icon_trash(rgb(ERROR, 0.9)), event="deleteModalShow",
                          width=42.0, height=40.0, vr_cond=vr_cond, cut=6.0)
    del_btn["control"]["prompt"] = VERB_DELETE
    doc.bind("demo_delete.enabled", "demo_delete", "enabled", _s("demos.canDelete"))

    footer = group("demo-inspector-footer", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("row"),
        "align-items": keyword("center"), "width": length(100, "%"),
        "padding-left": length(12), "padding-right": length(12),
        "padding-top": length(10), "padding-bottom": length(12), "box-sizing": keyword("border-box"),
        "border-top-width": length(1), "border-top-color": colour(rgb(OLIVE, 0.32)),
        "flex-shrink": number(0),
    }, [play_btn, del_btn])

    inspector = group("demo-inspector", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("column"),
        "width": length(100, "%"), "max-width": length(276), "height": length(100, "%"), "max-height": length(1000),
        "margin-left": length(12), "margin-top": length(0), "flex-shrink": number(0), "overflow": keyword("hidden"),
    }, [frame, idle, active_body, footer])
    doc.bind("layout.demo-inspector.max-width", "demo-inspector", "max-width",
             _sel(portrait, 1400.0, _sel(vr_cond, 344.0, _sel(wide_cols, 324.0, 276.0))))
    doc.bind("layout.demo-inspector.max-height", "demo-inspector", "max-height", _sel(portrait, 236.0, 1000.0))
    doc.bind("layout.demo-inspector.margin-left", "demo-inspector", "margin-left", _sel(portrait, 0.0, 12.0))
    doc.bind("layout.demo-inspector.margin-top", "demo-inspector", "margin-top", _sel(portrait, 10.0, 0.0))
    return inspector


def _subpage_frame(doc: Document, stage: dict, back_bar: dict, overlays: list, activate: list) -> dict:
    """Full-bleed widescreen-aware Demos sub-page frame preserving exact
    Multiplayer -> Demos -> Multiplayer band, crumb and title choreography."""
    panel = group("demo-panel", {**absolute(left=0, top=0, right=0, bottom=0), "opacity": number(1)}, [stage, back_bar])
    content = group("content", {**absolute(left=0, top=0, right=0, bottom=0), "transform": transform(), "opacity": number(1)}, [panel])

    canvas_titles = {**absolute(top=0, width=CANVAS_W, height=720), "left": length(50, "%"), "margin-left": length(-CANVAS_W / 2)}
    titles = group("titles", {**canvas_titles, "pointer-events": keyword("none")}, [
        group("crumb-clip", {**absolute(left=U * CRUMB_SLOT[0], top=0, width=U * CRUMB_SPAN, height=U * 40), "overflow": keyword("hidden")}, [
            label("crumb", "#str_200002", {**absolute(left=0, top=U * TITLE_SLOT[1], width=U * PAGE_TITLE_W, height=U * PAGE_TITLE_H),
                                           **typeface("marine", 18, U * PAGE_TITLE_H, [1, 1, 1, 0.4]), "white-space": keyword("nowrap"),
                                           "transform": crumb_transform()})]),
        page_title("title", TITLE, *SUBPAGE_SLOT),
    ])
    fixed_text(doc, titles)

    bands = framing_bands("band")
    page_top, sub_top = transform(*TOP_TO_PAGE), transform(*TOP_TO_SUBPAGE)
    bands[0]["properties"]["transform"] = sub_top
    bands[1]["properties"]["transform"] = transform(*BOTTOM_TO_PAGE)
    for drawn in bands[1].get("paths", []):
        for command in drawn["commands"]:
            for pt in command.get("points", []):
                if isinstance(pt[1], (int, float)):
                    pt[1] = {"fraction": 1, "dp": round(pt[1] - 720, 4)}

    backing_node = backing("demo-backing")
    backing_node["properties"] = {**FULL, "opacity": number(1), "pointer-events": keyword("none")}
    backing_node["paths"] = [path("shade", [(0, 0), (_f(1), 0), (_f(1), _f(1)), (0, _f(1))],
                                  fill=solid([0, 0, 0, BACKING_ALPHA]))]

    identity, swept_left = transform(), transform(-640 * U, 0)
    white = lambda alpha: colour([1, 1, 1, alpha])  # noqa: E731
    fits = crumb_fits("#str_200002")
    variants = [("", CRUMB_SCALE)] + [(f"-{language}", fit) for language, fit in fits.items()]
    doc.timelines.add("arrive", 150, [
        track("content", "opacity", [(0, number(1)), (1, number(1)), (150, number(1))]),
        track("content", "transform", [(0, identity), (1, identity), (150, identity)]),
        track("demo-panel", "opacity", [(0, number(0)), (1, number(0)), (150, number(1))]),
        track("demo-backing", "opacity", [(0, number(0)), (1, number(0)), (150, number(1))]),
        track("title", "color", [(0, white(0.5)), (1, white(0.5)), (150, white(0.5))]),
    ])
    doc.timelines.add("rest", 1, [
        track("band-top", "transform", [(0, sub_top), (1, sub_top)]),
        track("content", "transform", [(0, identity), (1, identity)]),
        track("content", "opacity", [(0, number(1)), (1, number(1))]),
        track("demo-panel", "opacity", [(0, number(0)), (1, number(0))]),
        track("demo-backing", "opacity", [(0, number(0)), (1, number(0))]),
        track("title", "color", [(0, white(0.5)), (1, white(0.5))]),
        track("crumb", "color", [(0, white(0.4)), (1, white(0.4))]),
        track("crumb-clip", "width", [(0, length(U * CRUMB_SPAN)), (1, length(U * CRUMB_SPAN))]),
    ])
    doc.timelines.add("subpageLeave", 300, [
        track("title", "color", [(0, white(0)), (1, white(0)), (300, white(0))]),
        track("demo-panel", "opacity", [(0, number(1)), (250, number(0)), (300, number(0))]),
        track("demo-backing", "opacity", [(0, number(1)), (250, number(0)), (300, number(0))]),
        track("content", "transform", [(0, identity), (300, swept_left)]),
        track("band-top", "transform", [(0, sub_top, ACCEL), (300, page_top)]),
        track("crumb", "color", [(0, white(0.4)), (150, white(0.4)), (300, white(0.5))]),
        track("crumb-clip", "width", [(0, length(U * CRUMB_SPAN)), (150, length(U * CRUMB_SPAN)),
                                      (151, length(U * PAGE_TITLE_W)), (300, length(U * PAGE_TITLE_W))]),
    ])
    for suffix, scale in variants:
        doc.timelines.add(f"crumbRest{suffix}", 1, [track("crumb", "transform", [(0, crumb_transform(scale)), (1, crumb_transform(scale))])])
        doc.timelines.add(f"crumbLeave{suffix}", 300, [
            track("crumb", "transform", [(0, crumb_transform(scale)), (150, crumb_transform(scale)), (300, identity)])])
    doc.events["onActivate"] = [{"op": "playTimeline", "timeline": "arrive"}, *by_language(doc, "crumbRest", fits), *activate]
    doc.events["onDeactivate"] = [{"op": "playTimeline", "timeline": "rest"}, *by_language(doc, "crumbRest", fits)]
    doc.events["subpageLeave"] = [{"op": "playTimeline", "timeline": "subpageLeave"}, *by_language(doc, "crumbLeave", fits)]

    # Attach tooltip popover card for all iconic buttons
    tt_node, tt_enter, tt_leave = tooltip_card(doc.state, doc.bindings)
    doc.timelines.items.extend((tt_enter, tt_leave))
    result = doc.build(group("screen", {**FULL, "background-color": colour([0, 0, 0, 1])}, [
        *lit_field("field", 0.7), backing_node, *bands, content, titles, *overlays, tt_node,
    ]))
    result["canvas"]["minWidth"] = 960
    result["tooltip"] = {"state": TOOLTIP_STATE, "card": TOOLTIP_CARD, "enter": TOOLTIP_ENTER, "leave": TOOLTIP_LEAVE}
    return dedupe_symbols(result)


def demos_document() -> dict:
    from retained_join_game import (
        _icon_refresh, _icon_view_list, _icon_view_table, _icon_view_tiles,
        chamfer_outline, icon_button,
    )

    check_demo_text_fits()
    doc = Document("openq4.demos")
    text_source(doc)
    doc.state.update({
        ASPECT_STATE: {"type": "number", "initial": 1.7778, "view": "aspect"},
        "demos.view": {"type": "number", "initial": 0, "cvar": "ui_demosView"},
        "demos.count": {"type": "number", "initial": 0},
        "demos.total": {"type": "number", "initial": 0},
        "demos.first": {"type": "number", "initial": 0},
        "demos.selected": {"type": "number", "initial": -1},
        "demos.pick": {"type": "number", "initial": -1},
        "demos.filter": {"type": "number", "initial": 0},
        "demos.shot": {"type": "string", "initial": ""},
        "demos.selected_name": {"type": "string", "initial": ""},
        "demos.selected_map": {"type": "string", "initial": ""},
        "demos.selected_date": {"type": "string", "initial": ""},
        "demos.selected_length": {"type": "string", "initial": ""},
        "demos.kind": {"type": "string", "initial": ""},
        "demos.status": {"type": "string", "initial": ""},
        "demos.detail": {"type": "string", "initial": ""},
        "demos.playable": {"type": "boolean", "initial": False},
        "demos.canPlay": {"type": "boolean", "initial": False},
        "demos.canDelete": {"type": "boolean", "initial": False},
        "demos.error": {"type": "string", "initial": ""},
        "demos.confirm": {"type": "string", "initial": ""},
        "demos.canOpenFolder": {"type": "boolean", "initial": False},
    })
    for action, command in (("back", "demosBack"), ("select", "demosSelect"), ("play", "demosPlay"), ("delete", "demosDelete"),
                            ("refresh", "demosRefresh"), ("filter", "demosFilter"), ("newer", "demosNewer"), ("older", "demosOlder"),
                            ("openFolder", "demosOpenFolder")):
        doc.session(action, command)
    for action, value in (("demoViewTable", 0), ("demoViewList", 1), ("demoViewTiles", 2)):
        doc.actions[action] = {"operation": "settings.player.set", "arguments": {"cvar": "ui_demosView", "value": value}}
    doc.events["onBack"] = [{"op": "action", "action": "back"}]

    aspect = _s(ASPECT_STATE)
    portrait = {"op": "<", "args": [aspect, 1.0]}
    wide_cols = {"op": ">=", "args": [aspect, 1.45]}
    vr_cond = variant_is(doc, "vr")
    is_table = _eq(_s("demos.view"), 0)
    is_list = _eq(_s("demos.view"), 1)
    is_tile = _eq(_s("demos.view"), 2)
    tile_3col = _and(wide_cols, _and(_not(vr_cond), _not(LARGER)))

    # --- Top Unified Command & Filter Bar ---
    chips = [_filter_chip(doc, "tag-all", "#str_234286", 0, vr_cond)]
    for idx, (ident, key) in enumerate(TAGS, start=1):
        chips.append(_filter_chip(doc, ident, key, idx, vr_cond))
    filter_group = group("demo-filters", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("row"),
        "flex-wrap": keyword("wrap"), "align-items": keyword("center"),
    }, chips)

    search_bar = _demo_search_bar(doc, vr_cond)

    refresh_btn = icon_button(doc, "demo_refresh", "#str_231536", tooltip_key="#str_234293",
                              paths_rest=_icon_refresh([1, 1, 1, 0.85]), action="refresh",
                              width=30.0, height=28.0, vr_cond=vr_cond, cut=5.0)
    open_folder = icon_button(doc, "demo_openfolder", "#str_234156", tooltip_key="#str_234294",
                              paths_rest=_icon_folder([1, 1, 1, 0.85]), action="openFolder",
                              width=30.0, height=28.0, vr_cond=vr_cond, cut=5.0)
    open_folder["properties"]["display"] = keyword("none")
    open_folder["properties"]["margin-left"] = length(4)
    doc.bind("demo_openfolder.display", "demo_openfolder", "display", _sel(_s("demos.canOpenFolder"), "flex", "none"))

    v_table = icon_button(doc, "demo_view_table", "#str_234262", tooltip_key="#str_234262",
                          paths_rest=_icon_view_table([1, 1, 1, 0.72]), paths_active=_icon_view_table([1, 1, 1, 1]),
                          action="demoViewTable", active=is_table, width=30.0, height=28.0, vr_cond=vr_cond, cut=5.0)
    v_table["properties"]["margin-left"] = length(8)
    v_list = icon_button(doc, "demo_view_list", "#str_234263", tooltip_key="#str_234263",
                         paths_rest=_icon_view_list([1, 1, 1, 0.72]), paths_active=_icon_view_list([1, 1, 1, 1]),
                         action="demoViewList", active=is_list, width=30.0, height=28.0, vr_cond=vr_cond, cut=5.0)
    v_list["properties"]["margin-left"] = length(3)
    v_tiles = icon_button(doc, "demo_view_tiles", "#str_234264", tooltip_key="#str_234264",
                          paths_rest=_icon_view_tiles([1, 1, 1, 0.72]), paths_active=_icon_view_tiles([1, 1, 1, 1]),
                          action="demoViewTiles", active=is_tile, width=30.0, height=28.0, vr_cond=vr_cond, cut=5.0)
    v_tiles["properties"]["margin-left"] = length(3)

    util_group = group("demo-utils", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("row"),
        "align-items": keyword("center"), "margin-bottom": length(4), "flex-shrink": number(0),
    }, [refresh_btn, open_folder, v_table, v_list, v_tiles])

    topbar = group("demo-topbar", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("row"),
        "flex-wrap": keyword("wrap"), "align-items": keyword("center"), "justify-content": keyword("space-between"),
        "width": length(100, "%"), "padding-left": length(10), "padding-right": length(10),
        "padding-top": length(8), "padding-bottom": length(4), "margin-bottom": length(8),
        "box-sizing": keyword("border-box"), "background-color": colour([0.03, 0.042, 0.028, 0.85]),
        "border-bottom-width": length(1), "border-bottom-color": colour(rgb(OLIVE, 0.36)),
        "flex-shrink": number(0),
    }, [filter_group, search_bar, util_group])

    # --- Table Column Headers (shown in Table view 0 alone) ---
    h_style = {"position": keyword("relative"), "display": keyword("block"), **typeface("lowpixel", 12.0, 22, [1, 1, 1, 0.48]),
               "white-space": keyword("nowrap"), "overflow": keyword("hidden")}
    thead = group("demo-thead", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("row"),
        "align-items": keyword("center"), "width": length(100, "%"), "height": length(26),
        "padding-left": length(12), "padding-right": length(26), "box-sizing": keyword("border-box"),
        "border-bottom-width": length(1), "border-bottom-color": colour(rgb(OLIVE, 0.34)),
        "flex-shrink": number(0),
    }, [
        label("demo-head-name", "#str_231530", {**h_style, "flex-grow": number(1), "min-width": length(0), "padding-right": length(8)}),
        label("demo-head-map", "#str_200040", {**h_style, "width": length(156), "flex-shrink": number(0), "padding-right": length(12), "box-sizing": keyword("border-box")}),
        label("demo-head-date", "#str_200243", {**h_style, "width": length(92), "flex-shrink": number(0), "padding-right": length(8)}),
        label("demo-head-length", "#str_231531", {**h_style, "width": length(68), "flex-shrink": number(0), "text-align": keyword("right")}),
    ])
    doc.bind("demo-thead.display", "demo-thead", "display", _sel(is_table, "flex", "none"))

    # --- Master Demo List / Grid ---
    def demo_pager(ident: str, key: str, action: str, shown: dict) -> dict:
        bg = vector(f"{ident}-bg", {**FULL, "opacity": number(0.7), "pointer-events": keyword("none")}, [
            path("p", chamfer_outline(cut_tl=6.0), fill=solid([0.05, 0.07, 0.05, 0.85]),
                 stroke=stroke(solid(rgb(OLIVE, 0.55)), 1.0)),
        ])
        lbl = label(f"{ident}-label", key, {
            "position": keyword("relative"), "display": keyword("block"),
            **typeface("marine", 14.0, 26, [1, 1, 1, 0.86]), "white-space": keyword("nowrap"),
            "pointer-events": keyword("none"),
        })
        ids = doc.states(ident, {
            "default": [(f"{ident}-bg", "opacity", number(0.7)), (f"{ident}-label", "color", colour([1, 1, 1, 0.86]))],
            "hover": [(f"{ident}-bg", "opacity", number(1)), (f"{ident}-label", "color", colour(rgb(ORANGE)))],
            "focus": [(f"{ident}-bg", "opacity", number(1)), (f"{ident}-label", "color", colour(rgb(ORANGE)))],
            "pressed": [(f"{ident}-bg", "opacity", number(1)), (f"{ident}-label", "color", colour([1, 1, 1, 1]))],
            "disabled": [(f"{ident}-bg", "opacity", number(0.3)), (f"{ident}-label", "color", colour([1, 1, 1, 0.35]))],
        })
        node = group(ident, {
            "position": keyword("relative"), "display": keyword("none"), "flex-direction": keyword("row"),
            "align-items": keyword("center"), "justify-content": keyword("center"),
            "width": length(100, "%"), "height": length(30), "margin-bottom": length(4), "flex-shrink": number(0),
        }, [bg, lbl], control={"role": "button", "label": key, "action": action, "states": ids})
        doc.bind(f"{ident}.display", ident, "display", _sel(shown, "flex", "none"))
        return node

    newer = demo_pager("page-newer", "#str_231116", "newer", {"op": ">", "args": [_s("demos.first"), 0]})
    older = demo_pager("page-older", "#str_231117", "older",
                       {"op": "<", "args": [{"op": "+", "args": [_s("demos.first"), ROWS]}, _s("demos.count")]})
    rows = [_adaptive_demo_item(doc, index, is_table, is_list, is_tile, tile_3col, vr_cond) for index in range(ROWS)]
    column = group("demo-column", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("column"),
        "flex-wrap": keyword("nowrap"),
        "width": length(100, "%"), "box-sizing": keyword("border-box"),
    }, [newer, *rows, older])
    doc.bind("demo-column.flex-direction", "demo-column", "flex-direction", _sel(is_tile, "row", "column"))
    doc.bind("demo-column.flex-wrap", "demo-column", "flex-wrap", _sel(is_tile, "wrap", "nowrap"))

    viewport = group("demo-list", {
        "position": keyword("relative"), "display": keyword("block"),
        "flex-grow": number(1), "min-width": length(0), "height": length(100, "%"), "overflow": keyword("auto"),
    }, [column])
    scrollbar = objectives_scrollbar(doc, "demo_scroll", "demo-list", OLIVE, ORANGE, 0, 0, 100,
                                     line_step=ROW_H_TABLE, key=TITLE)
    scrollbar["properties"] = {
        "position": keyword("relative"), "display": keyword("block"),
        "width": length(12), "height": length(100, "%"), "margin-left": length(2), "flex-shrink": number(0),
    }

    # Empty state
    filtered = _ne(_s("demos.filter"), 0)
    searched = _ne(_s("demos.search"), "")
    has_query = _or(filtered, searched)
    doc.events["clearDemoFilter"] = [
        {"op": "setState", "values": {"demos.filter": 0, "demos.search": ""}},
        {"op": "action", "action": "demosSearchClear"},
        {"op": "action", "action": "filter"},
    ]
    clr_bg = vector("demo_emptyclear-bg", {**FULL, "opacity": number(0.82), "pointer-events": keyword("none")}, [
        path("p", chamfer_outline(cut_bl=10.0), fill=solid(rgb(OLIVE, 0.38)), stroke=stroke(solid(rgb(ORANGE, 0.85)), 1.3)),
    ])
    clr_lbl = label("demo_emptyclear-label", "#str_234284", {
        "position": keyword("relative"), "display": keyword("block"),
        **typeface("marine", 15.0, 24, [1, 1, 1, 0.94]), "white-space": keyword("nowrap"),
        "pointer-events": keyword("none"),
    })
    clr_ids = doc.states("demo_emptyclear", {
        "default": [("demo_emptyclear-bg", "opacity", number(0.82)), ("demo_emptyclear-label", "color", colour([1, 1, 1, 0.94]))],
        "hover": [("demo_emptyclear-bg", "opacity", number(1)), ("demo_emptyclear-label", "color", colour(rgb(ORANGE)))],
        "focus": [("demo_emptyclear-bg", "opacity", number(1)), ("demo_emptyclear-label", "color", colour(rgb(ORANGE)))],
        "pressed": [("demo_emptyclear-bg", "opacity", number(1)), ("demo_emptyclear-label", "color", colour([1, 1, 1, 1]))],
        "disabled": [("demo_emptyclear-bg", "opacity", number(0.3)), ("demo_emptyclear-label", "color", colour([1, 1, 1, 0.35]))],
    })
    clear_btn = group("demo_emptyclear", {
        "position": keyword("relative"), "display": keyword("none"), "flex-direction": keyword("row"),
        "align-items": keyword("center"), "justify-content": keyword("center"),
        "height": length(36), "padding-left": length(22), "padding-right": length(22), "margin-top": length(14),
    }, [clr_bg, clr_lbl], control={"role": "button", "label": "#str_234284", "event": "clearDemoFilter", "states": clr_ids})
    doc.bind("demo_emptyclear.display", "demo_emptyclear", "display", _sel(has_query, "flex", "none"))

    empty_text = label("demo-empty-text", "#str_231115", {
        "position": keyword("relative"), "display": keyword("block"), "max-width": length(380),
        **typeface("lowpixel", 15.0, 21, [1, 1, 1, 0.72]), "white-space": keyword("normal"),
        "text-align": keyword("center"),
    })
    doc.bind("demo-empty-text.text", "demo-empty-text", "text",
             _sel(searched, "#str_234296", _sel(filtered, "#str_231118", "#str_231115")))
    empty = group("demo-empty", {
        **FULL, "display": keyword("none"), "flex-direction": keyword("column"),
        "align-items": keyword("center"), "justify-content": keyword("center"),
        "padding-left": length(20), "padding-right": length(20), "box-sizing": keyword("border-box"),
    }, [
        label("demo-empty-heading", "#str_231114", {
            "position": keyword("relative"), "display": keyword("block"),
            **typeface("marine", 20.0, 26, HEADING), "margin-bottom": length(8),
        }),
        empty_text,
        clear_btn,
    ])
    doc.bind("demo-empty.display", "demo-empty", "display", _sel(_eq(_s("demos.count"), 0), "flex", "none"))

    list_shell = group("demo-list-shell", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("row"),
        "flex-grow": number(1), "min-height": length(0), "width": length(100, "%"),
    }, [viewport, scrollbar, empty])

    browser_col = group("demo-browser", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("column"),
        "flex-grow": number(1), "min-width": length(0), "min-height": length(0),
        "background-color": colour([0.02, 0.028, 0.018, 0.62]),
    }, [thead, list_shell])

    inspector = _inspector_panel(doc, portrait, wide_cols, vr_cond)
    workspace = group("demo-workspace", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("row"),
        "flex-grow": number(1), "min-height": length(0), "width": length(100, "%"), "overflow": keyword("hidden"),
    }, [browser_col, inspector])
    doc.bind("portrait.demo-workspace.flex-direction", "demo-workspace", "flex-direction", _sel(portrait, "column", "row"))

    shell = group("demo-shell", {
        "position": keyword("relative"), "display": keyword("flex"), "flex-direction": keyword("column"),
        "width": length(100, "%"), "max-width": length(1400), "height": length(100, "%"),
        "margin-left": keyword("auto"), "margin-right": keyword("auto"),
        "padding-left": length(16), "padding-right": length(16), "box-sizing": keyword("border-box"),
        "overflow": keyword("hidden"),
    }, [topbar, workspace])
    stage = group("demo-stage", {
        **absolute(left=0, top=64, right=0, bottom=56), "display": keyword("flex"), "flex-direction": keyword("column"),
        "overflow": keyword("hidden"),
    }, [shell])

    # Controller View button cycles Table -> Media List -> Graphical Tiles
    doc.events["onViewButton"] = [{"op": "if", "condition": _not(_s("deleteModal.visible")), "then": [
        {"op": "if", "condition": is_table, "then": [{"op": "action", "action": "demoViewList"}],
         "else": [{"op": "if", "condition": is_list, "then": [{"op": "action", "action": "demoViewTiles"}],
                   "else": [{"op": "action", "action": "demoViewTable"}]}]}]}]

    back = page_prompts(doc, "demo_back", action="back", verbs=(VERB_PLAY, VERB_DELETE), in_canvas=False)
    back["properties"].pop("top", None)
    back["properties"]["bottom"] = length(13.5)

    modal = confirmation(doc, "deleteModal", "#str_41556", PLACEHOLDER, None, yes_event="deleteConfirmed")
    doc.bind("deleteModal-body.text", "deleteModal-body", "text", _s("demos.confirm"))
    doc.events["deleteConfirmed"] = [{"op": "call", "event": "deleteModalHide"}, {"op": "action", "action": "delete"}]

    for node in (topbar, thead, scrollbar, inspector, empty):
        fixed_text(doc, node)

    activate = [
        {"op": "focus", "control": "demo_refresh"},
        {"op": "if", "condition": {"op": ">", "args": [_s("demos.count"), 0]}, "then": [{"op": "focus", "control": "row-0"}]},
    ]
    doc.events["pagedOlder"] = [{"op": "focus", "control": "row-0"}]
    doc.events["pagedNewer"] = [{"op": "focus", "control": f"row-{ROWS - 1}"}]
    return _subpage_frame(doc, stage, back, [modal], activate=activate)
