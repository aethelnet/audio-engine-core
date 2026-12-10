#!/usr/bin/env python3
"""
AethelForge — Parametric Constraint-Solving Hardware Compiler for AethelGroove.

Given a declarative variant JSON (compute, display, encoders, step grid, transport,
I/O jacks, battery, enclosure style, optional max dimensions), this compiler:
  1. Solves conflict-free 0.01 mm coordinates & auto-grows PCB + enclosure dimensions.
  2. Solves the exact vertical Z-stackup (bottom bay, standoffs, PCB, switches, faceplate).
  3. Runs 2D/3D DRC & collision checks across top & bottom faces + user hard limits.
  4. Calculates live BOM + healthy Kickstarter pricing (BYO-Pi Kit / Full Kit / Assembled).
  5. Exports 100% synced manufacturing & prototyping files:
       - resolved_spec.json   (single source of truth)
       - faceplate_1to1.svg   (true 1:1 mm printable ergonomics sheet + vector cutouts)
       - enclosure.scad       (parametric 3D OpenSCAD model: shell, faceplate, assembly)
       - faceplate.stl        (watertight binary 3D STL ready for 3D-printer slicers)
       - bottom_shell.stl     (watertight binary 3D STL shell with jack wall cutouts)
       - pcb_starter.kicad_pcb (valid KiCad 8 PCB outline, M2.5 holes, exact markers)
       - blueprint.png        (Top / Bottom / Z-Cross-Section / BOM & DRC blueprint)
"""

from __future__ import annotations

import argparse
import json
import math
import os
import struct
import sys
from pathlib import Path
from typing import Any

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import matplotlib.patches as patches


ROOT = Path(__file__).resolve().parent
CATALOG_PATH = ROOT / "catalog.json"


def r2(v: float) -> float:
    return round(float(v), 2)


def rect_clearance(a: dict, b: dict) -> float:
    """Signed edge-to-edge clearance between two axis-aligned boxes (negative = overlap)."""
    dx = max(a["x0"] - b["x1"], b["x0"] - a["x1"])
    dy = max(a["y0"] - b["y1"], b["y0"] - a["y1"])
    if dx > 0 and dy > 0:
        return math.hypot(dx, dy)
    return max(dx, dy)


def make_box(name: str, kind: str, cx: float, cy: float, w: float, h: float, side: str = "top") -> dict:
    return {
        "name": name,
        "kind": kind,
        "side": side,
        "cx": r2(cx),
        "cy": r2(cy),
        "w": r2(w),
        "h": r2(h),
        "x0": r2(cx - w / 2.0),
        "y0": r2(cy - h / 2.0),
        "x1": r2(cx + w / 2.0),
        "y1": r2(cy + h / 2.0),
    }


def solve_variant(variant: dict, catalog: dict) -> dict:
    enc = variant["enclosure"]
    comp_id = variant["compute"]
    disp_id = variant["display"]
    batt_id = variant.get("battery", "none")

    comp = catalog["compute"][comp_id]
    disp = catalog["displays"][disp_id]
    batt = catalog["batteries"][batt_id]

    enc_cfg = variant["encoders"]
    enc_part = catalog["encoders"][enc_cfg["model"]]
    enc_count = int(enc_cfg["count"])
    enc_place = enc_cfg.get("placement", "right_of_display")
    enc_cols = max(1, int(enc_cfg.get("cols", min(enc_count, 4))))
    enc_rows = max(1, math.ceil(enc_count / enc_cols)) if enc_count > 0 else 0
    enc_pitch = float(enc_cfg.get("pitch_mm", enc_part["min_pitch"]))
    enc_pitch = max(enc_pitch, float(enc_part["min_pitch"]))

    tr_cfg = variant.get("transport") or {}
    tr_labels = list(tr_cfg.get("labels") or [])
    tr_part = catalog["switches"][tr_cfg["model"]] if tr_labels else None

    # Optional display-coupled softkeys (aligned 1:1 directly beneath display active width!)
    sk_cfg = variant.get("softkeys") or {}
    sk_labels = list(sk_cfg.get("labels") or [])
    sk_sec_labels = list(sk_cfg.get("shift_labels") or [])
    sk_part = catalog["switches"][sk_cfg["model"]] if sk_labels else None

    # Optional thumb cluster directly beneath the right-hand Hero Dial
    dc_cfg = variant.get("dial_cluster") or {}
    dc_labels = list(dc_cfg.get("labels") or [])
    dc_sec_labels = list(dc_cfg.get("shift_labels") or [])
    dc_cols = max(1, int(dc_cfg.get("cols", 2)))
    dc_part = catalog["switches"][dc_cfg["model"]] if dc_labels else None

    grid_cfg = variant.get("step_grid") or {"model": "tact_pocket", "rows": 0, "cols": 0}
    sw_part = catalog["switches"][grid_cfg["model"]]
    grid_rows = int(grid_cfg.get("rows", 0))
    grid_cols = int(grid_cfg.get("cols", 0))
    sw_px = max(float(grid_cfg.get("pitch_x_mm", sw_part["pitch_x"])), float(sw_part["cap_w"]) + 1.0)
    sw_py = max(float(grid_cfg.get("pitch_y_mm", sw_part["pitch_y"])), float(sw_part["cap_h"]) + 1.0)

    io_ids = list(variant.get("io_top") or [])
    io_parts = [catalog["io_ports"][pid] for pid in io_ids]

    margin_x = float(enc.get("margin_x_mm", 9.0))
    margin_bottom = float(enc.get("margin_bottom_mm", 9.0))
    wall = float(enc.get("wall_mm", 2.6))
    corner_r = float(enc.get("corner_radius_mm", 4.0))
    min_clr = float((variant.get("constraints") or {}).get("min_clearance_mm", 1.2))

    # 1. Top I/O Zone depth & minimum width
    max_io_depth = max((p["depth"] for p in io_parts), default=8.0)
    io_zone_h = max(float(enc.get("margin_top_mm", 14.0)), max_io_depth + 3.0)
    io_req_w = sum(p["min_pitch"] for p in io_parts) + 12.0 if io_parts else 0.0

    # 2. Upper Deck (Display + optional coupled Softkeys on left | Encoders + optional Dial Cluster on right)
    enc_block_w = (enc_cols - 1) * enc_pitch + enc_part["knob_dia"] if enc_count > 0 else 0.0
    enc_block_h = (enc_rows - 1) * enc_pitch + enc_part["knob_dia"] if enc_count > 0 else 0.0
    deck_gap_x = 10.0
    deck_gap_y = 9.0
    sk_gap_y = 5.5  # Tight visual link right beneath the display bezel!

    # Left column height = Display + optional 1:1 softkeys directly below display active viewport
    sk_h = sk_part["cap_h"] if (sk_labels and sk_part) else 0.0
    sk_pitch = 0.0
    sk_span_w = 0.0
    if sk_labels and sk_part:
        n_sk = len(sk_labels)
        ideal_pitch = disp["active_w"] / n_sk
        sk_pitch = max(ideal_pitch, sk_part["cap_w"] + 2.2)
        sk_span_w = (n_sk - 1) * sk_pitch + sk_part["cap_w"]
    left_col_w = max(disp["outer_w"], sk_span_w)
    left_col_h = disp["outer_h"] + (sk_gap_y + sk_h if sk_h > 0 else 0.0)

    # Right column = Encoders + optional thumb cluster directly under Hero Dial
    dc_rows = math.ceil(len(dc_labels) / dc_cols) if dc_labels else 0
    dc_px = max(dc_part["pitch_x"], dc_part["cap_w"] + 3.0) if dc_part else 0.0
    dc_min_py = (dc_part["cap_h"] + 6.0) if dc_sec_labels else (dc_part["cap_h"] + 2.5) if dc_part else 0.0
    dc_py = max(dc_part["pitch_y"], dc_min_py) if dc_part else 0.0
    dc_w = (dc_cols - 1) * dc_px + dc_part["cap_w"] if (dc_labels and dc_part) else 0.0
    dc_h = (dc_rows - 1) * dc_py + dc_part["cap_h"] if (dc_labels and dc_part) else 0.0
    right_col_w = max(enc_block_w, dc_w)
    right_col_h = enc_block_h + (8.0 + dc_h if dc_h > 0 else 0.0)

    if enc_count == 0 and dc_h == 0:
        upper_w = left_col_w
        upper_h = left_col_h
    elif enc_place == "below_display":
        upper_w = max(left_col_w, right_col_w)
        upper_h = left_col_h + deck_gap_y + right_col_h
    else:  # right_of_display (default)
        upper_w = left_col_w + deck_gap_x + right_col_w
        upper_h = max(left_col_h, right_col_h)

    # 3. Transport Strip
    tr_w = 0.0
    tr_h = 0.0
    if tr_labels and tr_part:
        tr_pitch = max(tr_part["pitch_x"], tr_part["cap_w"] + 2.0)
        tr_w = (len(tr_labels) - 1) * tr_pitch + tr_part["cap_w"]
        tr_h = tr_part["cap_h"]
    else:
        tr_pitch = 0.0

    # 4. Step Grid
    grid_w = (grid_cols - 1) * sw_px + sw_part["cap_w"] if (grid_rows > 0 and grid_cols > 0) else 0.0
    grid_h = (grid_rows - 1) * sw_py + sw_part["cap_h"] if (grid_rows > 0 and grid_cols > 0) else 0.0

    # 5. Bottom Bay (Compute + Optional Battery side-by-side or stacked)
    bay_gap = 6.0
    bay_pad = 10.0  # Keep clear of corner M2.5 standoffs
    if batt["w"] > 0:
        bay_side_w = comp["w"] + bay_gap + batt["w"] + 2 * bay_pad
        bay_side_h = max(comp["h"], batt["h"]) + io_zone_h + margin_bottom + 6.0
        bay_stack_w = max(comp["w"], batt["w"]) + 2 * bay_pad
        bay_stack_h = comp["h"] + bay_gap + batt["h"] + io_zone_h + margin_bottom + 6.0
    else:
        bay_side_w = comp["w"] + 2 * bay_pad
        bay_side_h = comp["h"] + io_zone_h + margin_bottom + 6.0
        bay_stack_w, bay_stack_h = bay_side_w, bay_side_h

    # Auto-grow PCB Width & Height to fit ALL zones cleanly
    top_req_w = max(upper_w, tr_w, grid_w, io_req_w) + 2.0 * margin_x
    top_req_h = (
        io_zone_h
        + upper_h
        + (deck_gap_y + tr_h if tr_h > 0 else 0.0)
        + (deck_gap_y + grid_h if grid_h > 0 else 0.0)
        + margin_bottom
    )

    # Pick side-by-side vs stacked bottom bay whichever avoids unnecessary growth
    use_stacked_bay = False
    if batt["w"] > 0 and bay_side_w > top_req_w + 18.0 and bay_stack_h <= top_req_h + 6.0:
        use_stacked_bay = True

    bay_req_w = bay_stack_w if use_stacked_bay else bay_side_w
    bay_req_h = bay_stack_h if use_stacked_bay else bay_side_h

    # Round PCB dims up cleanly to 1.0 mm Swiss increments
    pcb_w = math.ceil(max(top_req_w, bay_req_w))
    pcb_h = math.ceil(max(top_req_h, bay_req_h))

    # Allow user min dimensions (optional)
    constraints = variant.get("constraints") or {}
    if constraints.get("min_width_mm"):
        pcb_w = max(pcb_w, float(constraints["min_width_mm"]))
    if constraints.get("min_height_mm"):
        pcb_h = max(pcb_h, float(constraints["min_height_mm"]))

    auto_grown_notes = []
    if bay_req_w > top_req_w:
        auto_grown_notes.append(f"Auto-widened PCB by +{r2(bay_req_w - top_req_w)}mm to fit bottom compute+battery bay.")
    if bay_req_h > top_req_h:
        auto_grown_notes.append(f"Auto-tallened PCB by +{r2(bay_req_h - top_req_h)}mm to fit bottom compute+battery bay.")
    if io_req_w + 2 * margin_x > max(upper_w, tr_w, grid_w) + 2 * margin_x:
        auto_grown_notes.append("Auto-widened PCB to fit all top-edge I/O jacks cleanly.")

    # 6. Place Top-Edge I/O Jacks symmetrically (staying clear of corner M2.5 holes at x=5 / pcb_w-5)
    io_placed = []
    if io_parts:
        usable_io_w = pcb_w - 22.0  # 11mm left/right clear of corner standoffs
        n_io = len(io_parts)
        if n_io == 1:
            xs = [pcb_w / 2.0]
        else:
            step = min(18.0, usable_io_w / (n_io - 1))
            total_span = step * (n_io - 1)
            x0 = (pcb_w - total_span) / 2.0
            xs = [x0 + i * step for i in range(n_io)]
        for pid, p, cx in zip(io_ids, io_parts, xs):
            io_placed.append({
                "id": pid,
                "label": p["label"],
                "cx": r2(cx),
                "cy": r2(p["depth"] / 2.0),
                "w": p["w"],
                "depth": p["depth"],
                "h": p["h"],
                "box": make_box(f"IO:{p['label']}", "io", cx, p["depth"] / 2.0, p["w"], p["depth"], "top"),
            })

    # 7. Place Upper Deck (Display + coupled Softkeys | Encoders + optional Dial Cluster)
    upper_top_y = io_zone_h
    upper_left_x = (pcb_w - upper_w) / 2.0
    encoders_placed = []
    softkeys_placed = []
    dial_cluster_placed = []
    enc_labels = list(enc_cfg.get("labels") or [])

    if enc_place == "below_display" or (enc_count == 0 and dc_h == 0):
        disp_cx = pcb_w / 2.0
        disp_cy = upper_top_y + disp["outer_h"] / 2.0
        right_col_cx = pcb_w / 2.0
        enc_start_x = right_col_cx - enc_block_w / 2.0 + enc_part["knob_dia"] / 2.0
        enc_start_y = upper_top_y + left_col_h + deck_gap_y + enc_part["knob_dia"] / 2.0
    else:
        disp_cx = upper_left_x + left_col_w / 2.0
        # If softkeys sit beneath display, align display to top of left column; else center vertically
        disp_cy = upper_top_y + (disp["outer_h"] / 2.0 if sk_h > 0 else upper_h / 2.0)
        right_col_cx = upper_left_x + left_col_w + deck_gap_x + right_col_w / 2.0
        enc_start_x = right_col_cx - enc_block_w / 2.0 + enc_part["knob_dia"] / 2.0
        enc_start_y = upper_top_y + (upper_h - right_col_h) / 2.0 + enc_part["knob_dia"] / 2.0

    display_placed = {
        "id": disp_id,
        "label": disp["label"],
        "cx": r2(disp_cx),
        "cy": r2(disp_cy),
        "outer_w": disp["outer_w"],
        "outer_h": disp["outer_h"],
        "active_cx": r2(disp_cx + disp["active_off_x"]),
        "active_cy": r2(disp_cy + disp["active_off_y"]),
        "active_w": disp["active_w"],
        "active_h": disp["active_h"],
        "softkey_hud": sk_labels,
        "box": make_box("Display", "display", disp_cx, disp_cy, disp["outer_w"], disp["outer_h"], "top"),
    }

    # Place Display-Coupled Softkeys aligned 1:1 directly beneath the display's active viewport!
    if sk_labels and sk_part:
        sk_cy = disp_cy + disp["outer_h"] / 2.0 + sk_gap_y + sk_part["cap_h"] / 2.0
        sk_x0 = display_placed["active_cx"] - (len(sk_labels) - 1) * sk_pitch / 2.0
        for idx, lbl in enumerate(sk_labels):
            scx = sk_x0 + idx * sk_pitch
            sec = sk_sec_labels[idx] if idx < len(sk_sec_labels) else ""
            softkeys_placed.append({
                "index": idx,
                "label": lbl,
                "shift_label": sec,
                "cx": r2(scx),
                "cy": r2(sk_cy),
                "cutout_w": sk_part["cutout_w"],
                "cutout_h": sk_part["cutout_h"],
                "cap_w": sk_part["cap_w"],
                "cap_h": sk_part["cap_h"],
                "box": make_box(f"Soft:{lbl}", "softkey", scx, sk_cy, sk_part["cap_w"], sk_part["cap_h"], "top"),
            })

    for idx in range(enc_count):
        r = idx // enc_cols
        c = idx % enc_cols
        ecx = enc_start_x + c * enc_pitch
        ecy = enc_start_y + r * enc_pitch
        lbl = enc_labels[idx] if idx < len(enc_labels) else f"E{idx + 1}"
        encoders_placed.append({
            "index": idx,
            "label": lbl,
            "cx": r2(ecx),
            "cy": r2(ecy),
            "cutout_dia": enc_part["cutout_dia"],
            "knob_dia": enc_part["knob_dia"],
            "box": make_box(f"Enc:{lbl}", "encoder", ecx, ecy, enc_part["knob_dia"], enc_part["knob_dia"], "top"),
        })

    # Place Thumb Dial Cluster cleanly centered under the Hero Dial
    if dc_labels and dc_part:
        dc_top_y = (enc_start_y + enc_block_h - enc_part["knob_dia"] / 2.0 + 8.0) if enc_count > 0 else upper_top_y
        dc_x0 = right_col_cx - dc_w / 2.0 + dc_part["cap_w"] / 2.0
        dc_y0 = dc_top_y + dc_part["cap_h"] / 2.0
        for idx, lbl in enumerate(dc_labels):
            r = idx // dc_cols
            c = idx % dc_cols
            dcx = dc_x0 + c * dc_px
            dcy = dc_y0 + r * dc_py
            sec = dc_sec_labels[idx] if idx < len(dc_sec_labels) else ""
            dial_cluster_placed.append({
                "index": idx,
                "label": lbl,
                "shift_label": sec,
                "cx": r2(dcx),
                "cy": r2(dcy),
                "cutout_w": dc_part["cutout_w"],
                "cutout_h": dc_part["cutout_h"],
                "cap_w": dc_part["cap_w"],
                "cap_h": dc_part["cap_h"],
                "box": make_box(f"Thumb:{lbl}", "button", dcx, dcy, dc_part["cap_w"], dc_part["cap_h"], "top"),
            })

    # 8. Place Transport Strip
    cur_y = upper_top_y + upper_h
    transport_placed = []
    if tr_labels and tr_part:
        cur_y += deck_gap_y
        tcy = cur_y + tr_part["cap_h"] / 2.0
        # Spread cleanly across grid_w if narrower, else centered
        tx0 = (pcb_w - tr_w) / 2.0 + tr_part["cap_w"] / 2.0
        for idx, lbl in enumerate(tr_labels):
            tcx = tx0 + idx * tr_pitch
            transport_placed.append({
                "index": idx,
                "label": lbl,
                "cx": r2(tcx),
                "cy": r2(tcy),
                "cutout_w": tr_part["cutout_w"],
                "cutout_h": tr_part["cutout_h"],
                "cap_w": tr_part["cap_w"],
                "cap_h": tr_part["cap_h"],
                "box": make_box(f"Btn:{lbl}", "button", tcx, tcy, tr_part["cap_w"], tr_part["cap_h"], "top"),
            })
        cur_y += tr_h

    # 9. Place Step Grid
    steps_placed = []
    if grid_rows > 0 and grid_cols > 0:
        cur_y += deck_gap_y
        gx0 = (pcb_w - grid_w) / 2.0 + sw_part["cap_w"] / 2.0
        gy0 = cur_y + sw_part["cap_h"] / 2.0
        step_num = 1
        for r in range(grid_rows):
            for c in range(grid_cols):
                scx = gx0 + c * sw_px
                scy = gy0 + r * sw_py
                steps_placed.append({
                    "step": step_num,
                    "row": r,
                    "col": c,
                    "label": f"{step_num:02d}",
                    "cx": r2(scx),
                    "cy": r2(scy),
                    "cutout_w": sw_part["cutout_w"],
                    "cutout_h": sw_part["cutout_h"],
                    "cap_w": sw_part["cap_w"],
                    "cap_h": sw_part["cap_h"],
                    "box": make_box(f"Step:{step_num:02d}", "step", scx, scy, sw_part["cap_w"], sw_part["cap_h"], "top"),
                })
                step_num += 1

    # 10. Place M2.5 Mounting Standoffs (4 corners + center support if wide > 155mm)
    hole_off = 4.5
    mount_coords = [
        ("M1_TL", hole_off, hole_off),
        ("M2_TR", pcb_w - hole_off, hole_off),
        ("M3_BL", hole_off, pcb_h - hole_off),
        ("M4_BR", pcb_w - hole_off, pcb_h - hole_off),
    ]
    if pcb_w >= 155.0:
        # Place bottom center standoff safely; top center only if clear of I/O jacks
        mount_coords.append(("M5_BC", pcb_w / 2.0, pcb_h - hole_off))
        top_mid_clear = all(abs(io["cx"] - pcb_w / 2.0) > (io["w"] / 2.0 + 4.0) for io in io_placed)
        if top_mid_clear:
            mount_coords.append(("M6_TC", pcb_w / 2.0, hole_off))

    mounts_placed = [
        {
            "id": mid,
            "cx": r2(mx),
            "cy": r2(my),
            "hole_dia": 2.7,
            "washer_dia": 5.5,
            "box": make_box(mid, "mount", mx, my, 5.5, 5.5, "both"),
        }
        for mid, mx, my in mount_coords
    ]

    # 11. Place Bottom Bay (Compute Module + Optional Battery)
    bay_center_y = io_zone_h + (pcb_h - io_zone_h - margin_bottom) / 2.0
    if batt["w"] > 0:
        if use_stacked_bay:
            tot_h = comp["h"] + bay_gap + batt["h"]
            comp_cx, comp_cy = pcb_w / 2.0, bay_center_y - tot_h / 2.0 + comp["h"] / 2.0
            batt_cx, batt_cy = pcb_w / 2.0, bay_center_y + tot_h / 2.0 - batt["h"] / 2.0
        else:
            tot_w = comp["w"] + bay_gap + batt["w"]
            comp_cx, comp_cy = pcb_w / 2.0 - tot_w / 2.0 + comp["w"] / 2.0, bay_center_y
            batt_cx, batt_cy = pcb_w / 2.0 + tot_w / 2.0 - batt["w"] / 2.0, bay_center_y
    else:
        comp_cx, comp_cy = pcb_w / 2.0, bay_center_y
        batt_cx, batt_cy = 0.0, 0.0

    compute_placed = {
        "id": comp_id,
        "label": comp["label"],
        "cx": r2(comp_cx),
        "cy": r2(comp_cy),
        "w": comp["w"],
        "h": comp["h"],
        "z": comp["z"],
        "box": make_box(f"Compute:{comp_id}", "compute", comp_cx, comp_cy, comp["w"], comp["h"], "bottom"),
    }
    battery_placed = (
        {
            "id": batt_id,
            "label": batt["label"],
            "cx": r2(batt_cx),
            "cy": r2(batt_cy),
            "w": batt["w"],
            "h": batt["h"],
            "z": batt["z"],
            "box": make_box(f"Battery:{batt_id}", "battery", batt_cx, batt_cy, batt["w"], batt["h"], "bottom"),
        }
        if batt["w"] > 0
        else None
    )

    # 12. Solve Exact Vertical Z-Stackup (auto-grows standoff height for Pi 4 / Battery!)
    t_bot = float(enc.get("bottom_thickness_mm", 1.6))
    t_pcb = float(enc.get("pcb_thickness_mm", 1.6))
    t_face = float(enc.get("faceplate_thickness_mm", 1.6))
    bot_cavity_z = r2(max(comp["z"], batt["z"], 4.0) + 2.0)  # +2mm clearance & foam pad
    top_cavity_z = r2(
        max(
            disp["z"] + 0.8,
            enc_part["z_above_pcb"],
            sw_part["z_above_pcb"] - 2.0,  # keycap protrudes cleanly above faceplate
            max((p["h"] for p in io_parts), default=5.5) + 1.0,
        )
    )
    case_z = r2(t_bot + bot_cavity_z + t_pcb + top_cavity_z + t_face)
    case_w = r2(pcb_w + 2.0 * wall + 0.8)  # 0.4mm per-side print/PCB fit tolerance
    case_h = r2(pcb_h + 2.0 * wall + 0.8)

    z_stackup = {
        "bottom_plate_mm": t_bot,
        "bottom_cavity_mm": bot_cavity_z,
        "main_pcb_mm": t_pcb,
        "top_cavity_mm": top_cavity_z,
        "faceplate_mm": t_face,
        "total_case_z_mm": case_z,
        "total_with_knobs_mm": r2(case_z + 11.0),
    }

    # 13. Run Real 2D/3D DRC & Collision Checker!
    conflicts = []
    warnings = list(auto_grown_notes)

    top_boxes = (
        [display_placed["box"]]
        + [e["box"] for e in encoders_placed]
        + [k["box"] for k in softkeys_placed]
        + [k["box"] for k in dial_cluster_placed]
        + [t["box"] for t in transport_placed]
        + [s["box"] for s in steps_placed]
        + [io["box"] for io in io_placed]
        + [m["box"] for m in mounts_placed]
    )
    for i in range(len(top_boxes)):
        a = top_boxes[i]
        # Perimeter check (excluding top-edge I/O which intentionally sits flush at y=0)
        if a["kind"] != "io":
            if a["x0"] < 1.0 or a["y0"] < 1.0 or a["x1"] > pcb_w - 1.0 or a["y1"] > pcb_h - 1.0:
                conflicts.append(f"TOP EDGE OVERFLOW: {a['name']} exceeds PCB bounds ({pcb_w}x{pcb_h}mm)")
        for j in range(i + 1, len(top_boxes)):
            b = top_boxes[j]
            clr = rect_clearance(a, b)
            req = 0.4 if (a["kind"] == "step" and b["kind"] == "step") else min_clr
            if clr < req:
                conflicts.append(
                    f"TOP COLLISION: {a['name']} <-> {b['name']} (clearance={r2(clr)}mm < {req}mm)"
                )

    bot_boxes = [compute_placed["box"]] + ([battery_placed["box"]] if battery_placed else []) + [m["box"] for m in mounts_placed]
    for i in range(len(bot_boxes)):
        a = bot_boxes[i]
        if a["kind"] in ("compute", "battery"):
            if a["x0"] < 2.0 or a["y0"] < 2.0 or a["x1"] > pcb_w - 2.0 or a["y1"] > pcb_h - 2.0:
                conflicts.append(f"BOTTOM BAY OVERFLOW: {a['name']} exceeds inner bay")
        for j in range(i + 1, len(bot_boxes)):
            b = bot_boxes[j]
            clr = rect_clearance(a, b)
            if clr < min_clr:
                conflicts.append(
                    f"BOTTOM COLLISION: {a['name']} <-> {b['name']} (clearance={r2(clr)}mm < {min_clr}mm)"
                )

    # Check hard user envelope limits (e.g., if user pinned max_width_mm for a pocket build!)
    if constraints.get("max_width_mm") and case_w > float(constraints["max_width_mm"]):
        conflicts.append(
            f"MAX WIDTH EXCEEDED: solved case width {case_w}mm > limit {constraints['max_width_mm']}mm "
            f"(overflow +{r2(case_w - float(constraints['max_width_mm']))}mm)"
        )
    if constraints.get("max_height_mm") and case_h > float(constraints["max_height_mm"]):
        conflicts.append(
            f"MAX HEIGHT EXCEEDED: solved case height {case_h}mm > limit {constraints['max_height_mm']}mm "
            f"(overflow +{r2(case_h - float(constraints['max_height_mm']))}mm)"
        )
    if constraints.get("max_depth_mm") and case_z > float(constraints["max_depth_mm"]):
        conflicts.append(
            f"MAX DEPTH EXCEEDED: solved case depth {case_z}mm > limit {constraints['max_depth_mm']}mm"
        )

    # 14. Live BOM & Healthy Kickstarter Pricing Calculator
    pcb_area_cm2 = (pcb_w * pcb_h) / 100.0
    pcb_cost = catalog["pcb_and_plate_base_eur"] + max(0.0, pcb_area_cm2 - 120.0) * 0.045
    if enc.get("style") == "cnc_unibody":
        pcb_cost += 22.0  # CNC aluminum unibody delta at 200-unit batch

    bom_items = [
        ("Audio I2S DAC/ADC + Amp + MIDI", catalog["audio_stage_bom_eur"]),
        (f"PCB + Faceplate ({enc.get('style')})", r2(pcb_cost)),
        (f"Display: {disp['label']}", disp["bom_eur"]),
        (f"{enc_count}x {enc_part['label']}", r2(enc_count * enc_part["bom_eur"])),
        (f"{len(steps_placed)}x {sw_part['label']}", r2(len(steps_placed) * sw_part["bom_eur"])),
    ]
    if softkeys_placed and sk_part:
        bom_items.append((f"{len(softkeys_placed)}x Softkeys ({sk_part['label']})", r2(len(softkeys_placed) * sk_part["bom_eur"])))
    if dial_cluster_placed and dc_part:
        bom_items.append((f"{len(dial_cluster_placed)}x Thumb Keys ({dc_part['label']})", r2(len(dial_cluster_placed) * dc_part["bom_eur"])))
    if transport_placed and tr_part:
        bom_items.append((f"{len(transport_placed)}x Transport ({tr_part['label']})", r2(len(transport_placed) * tr_part["bom_eur"])))
    if io_parts:
        bom_items.append((f"{len(io_parts)}x Top I/O Jacks", r2(sum(p["bom_eur"] for p in io_parts))))
    if batt["bom_eur"] > 0:
        bom_items.append((f"Battery: {batt['label']}", batt["bom_eur"]))
    bom_items.append(("Standoffs, Knobs, Packaging & QA", catalog["hardware_misc_eur"]))

    bom_byo = r2(sum(cost for _, cost in bom_items))
    bom_full = r2(bom_byo + comp["bom_eur"])

    # Healthy KS gross pricing (covers 19% EU VAT + 10% KS/payment fees + ~38% margin/buffer)
    def ks_price(bom_val: float, assembly_eur: float = 0.0) -> int:
        raw = (bom_val + assembly_eur) * 1.62 * 1.19 / 0.90
        return int(math.ceil(raw / 10.0) * 10 - 1)  # Crisp price ending in 9 (e.g. 149, 189, 279)

    economics = {
        "bom_byo_pi_eur": bom_byo,
        "compute_eur": comp["bom_eur"],
        "bom_with_compute_eur": bom_full,
        "suggested_byo_kit_eur": ks_price(bom_byo) if comp["byo_friendly"] else None,
        "suggested_full_kit_eur": ks_price(bom_full),
        "suggested_assembled_eur": ks_price(bom_full, assembly_eur=24.0),
        "items": [{"item": k, "eur": v} for k, v in bom_items] + [{"item": f"Compute: {comp['label']}", "eur": comp["bom_eur"]}],
    }

    return {
        "id": variant["id"],
        "name": variant["name"],
        "tagline": variant.get("tagline", ""),
        "dimensions": {
            "pcb_w_mm": r2(pcb_w),
            "pcb_h_mm": r2(pcb_h),
            "case_w_mm": case_w,
            "case_h_mm": case_h,
            "case_z_mm": case_z,
            "wall_mm": wall,
            "corner_radius_mm": corner_r,
        },
        "z_stackup": z_stackup,
        "display": display_placed,
        "encoders": encoders_placed,
        "softkeys": softkeys_placed,
        "dial_cluster": dial_cluster_placed,
        "transport": transport_placed,
        "steps": steps_placed,
        "io_top": io_placed,
        "mounts": mounts_placed,
        "compute": compute_placed,
        "battery": battery_placed,
        "drc": {
            "passed": len(conflicts) == 0,
            "conflict_count": len(conflicts),
            "conflicts": conflicts,
            "notes": warnings,
        },
        "economics": economics,
    }


# ============================================================================
# 1:1 Millimeter Vector SVG Exporter (Print at 100% on A4 -> Feel Ergonomics!)
# ============================================================================
def export_faceplate_svg(spec: dict, out_path: Path) -> None:
    d = spec["dimensions"]
    cw, ch, wall = d["case_w_mm"], d["case_h_mm"], d["wall_mm"]
    ox = (cw - d["pcb_w_mm"]) / 2.0
    oy = (ch - d["pcb_h_mm"]) / 2.0
    r = d["corner_radius_mm"]

    lines = [
        f'<?xml version="1.0" encoding="UTF-8"?>',
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{cw:.2f}mm" height="{ch:.2f}mm" viewBox="0 0 {cw:.2f} {ch:.2f}">',
        f'  <title>{spec["name"]} — 1:1 Faceplate Cutout Template</title>',
        f'  <rect x="0" y="0" width="{cw:.2f}" height="{ch:.2f}" rx="{r:.2f}" fill="#141416" stroke="#ffffff" stroke-width="0.25"/>',
        f'  <rect x="{ox:.2f}" y="{oy:.2f}" width="{d["pcb_w_mm"]:.2f}" height="{d["pcb_h_mm"]:.2f}" rx="{max(1.0, r-1.5):.2f}" fill="none" stroke="#444" stroke-dasharray="1.5 1.5" stroke-width="0.2"/>',
    ]

    # Display active viewport cutout
    dp = spec["display"]
    dx = ox + dp["active_cx"] - dp["active_w"] / 2.0
    dy = oy + dp["active_cy"] - dp["active_h"] / 2.0
    lines.append(f'  <rect x="{dx:.2f}" y="{dy:.2f}" width="{dp["active_w"]:.2f}" height="{dp["active_h"]:.2f}" rx="1.2" fill="#090b0f" stroke="#50fa7b" stroke-width="0.35"/>')
    lines.append(f'  <text x="{ox + dp["active_cx"]:.2f}" y="{oy + dp["active_cy"]:.2f}" fill="#888" font-family="monospace" font-size="3.2" text-anchor="middle">{dp["label"]}</text>')

    # Encoders (cutout circle + knob outline + label)
    for e in spec["encoders"]:
        cx, cy = ox + e["cx"], oy + e["cy"]
        lines.append(f'  <circle cx="{cx:.2f}" cy="{cy:.2f}" r="{e["knob_dia"]/2:.2f}" fill="none" stroke="#666" stroke-dasharray="1 1" stroke-width="0.25"/>')
        lines.append(f'  <circle cx="{cx:.2f}" cy="{cy:.2f}" r="{e["cutout_dia"]/2:.2f}" fill="#090b0f" stroke="#ff79c6" stroke-width="0.35"/>')
        lines.append(f'  <text x="{cx:.2f}" y="{cy + e["knob_dia"]/2 + 3.0:.2f}" fill="#eaeaea" font-family="monospace" font-size="2.4" text-anchor="middle">{e["label"]}</text>')

    # Softkeys, Dial Thumb Cluster, Transport & Step switches
    for grp, col in [
        (spec.get("softkeys") or [], "#50fa7b"),
        (spec.get("dial_cluster") or [], "#bd93f9"),
        (spec["transport"], "#8be9fd"),
        (spec["steps"], "#f1fa8c"),
    ]:
        for b in grp:
            cx, cy = ox + b["cx"], oy + b["cy"]
            lines.append(f'  <rect x="{cx - b["cap_w"]/2:.2f}" y="{cy - b["cap_h"]/2:.2f}" width="{b["cap_w"]:.2f}" height="{b["cap_h"]:.2f}" rx="1.0" fill="none" stroke="#555" stroke-width="0.2"/>')
            lines.append(f'  <rect x="{cx - b["cutout_w"]/2:.2f}" y="{cy - b["cutout_h"]/2:.2f}" width="{b["cutout_w"]:.2f}" height="{b["cutout_h"]:.2f}" rx="0.4" fill="#090b0f" stroke="{col}" stroke-width="0.3"/>')
            lines.append(f'  <text x="{cx:.2f}" y="{cy + 1.0:.2f}" fill="#eaeaea" font-family="monospace" font-size="2.3" text-anchor="middle">{b["label"]}</text>')
            if b.get("shift_label"):
                lines.append(f'  <text x="{cx:.2f}" y="{cy + b["cap_h"]/2 + 2.5:.2f}" fill="#ff9e64" font-family="monospace" font-size="1.8" text-anchor="middle">{b["shift_label"]}</text>')

    # M2.5 mounting holes
    for m in spec["mounts"]:
        cx, cy = ox + m["cx"], oy + m["cy"]
        lines.append(f'  <circle cx="{cx:.2f}" cy="{cy:.2f}" r="{m["hole_dia"]/2:.2f}" fill="#000" stroke="#ffb86c" stroke-width="0.3"/>')

    # Top I/O silkscreen ticks
    for io in spec["io_top"]:
        cx = ox + io["cx"]
        lines.append(f'  <text x="{cx:.2f}" y="{oy + 3.2:.2f}" fill="#ccc" font-family="monospace" font-size="2.3" text-anchor="middle">{io["label"]}</text>')

    # Swiss branding + exact scale ruler (50mm check bar!)
    lines.append(f'  <text x="{ox + 3.0:.2f}" y="{ch - 2.5:.2f}" fill="#999" font-family="monospace" font-size="2.5">{spec["name"].upper()} · {cw:.1f}x{ch:.1f}x{d["case_z_mm"]:.1f}mm · 1:1</text>')
    lines.append(f'  <line x1="{cw - 55.0:.2f}" y1="{ch - 3.0:.2f}" x2="{cw - 5.0:.2f}" y2="{ch - 3.0:.2f}" stroke="#fff" stroke-width="0.35"/>')
    lines.append(f'  <text x="{cw - 30.0:.2f}" y="{ch - 4.0:.2f}" fill="#aaa" font-family="monospace" font-size="2.1" text-anchor="middle">50.0 mm SCALE CHECK</text>')
    lines.append("</svg>")
    out_path.write_text("\n".join(lines), encoding="utf-8")


# ============================================================================
# Parametric OpenSCAD 3D CAD Exporter (Ready for OpenSCAD / FreeCAD / CNC!)
# ============================================================================
def export_openscad(spec: dict, out_path: Path) -> None:
    d = spec["dimensions"]
    z = spec["z_stackup"]
    cw, ch, cz, wall, cr = d["case_w_mm"], d["case_h_mm"], d["case_z_mm"], d["wall_mm"], d["corner_radius_mm"]
    ox = (cw - d["pcb_w_mm"]) / 2.0
    oy = (ch - d["pcb_h_mm"]) / 2.0

    # OpenSCAD uses Y-up; mirror Y from top-down spec coordinates cleanly!
    def sy(y_top: float) -> float:
        return r2(ch - (oy + y_top))

    def sx(x_left: float) -> float:
        return r2(ox + x_left)

    dp = spec["display"]
    scad = [
        f"// Auto-generated by AethelForge for {spec['name']}",
        f"// Dimensions: {cw} x {ch} x {cz} mm | DRC passed: {spec['drc']['passed']}",
        "$fn = 40;",
        f"CASE_W = {cw}; CASE_H = {ch}; CASE_Z = {cz}; WALL = {wall}; CR = {cr};",
        f"T_BOT = {z['bottom_plate_mm']}; T_FACE = {z['faceplate_mm']};",
        f"BOT_CAVITY = {z['bottom_cavity_mm']}; T_PCB = {z['main_pcb_mm']};",
        "",
        "module rbox(w, h, z, r) {",
        "  linear_extrude(z) hull() {",
        "    translate([r, r]) circle(r);",
        "    translate([w-r, r]) circle(r);",
        "    translate([r, h-r]) circle(r);",
        "    translate([w-r, h-r]) circle(r);",
        "  }",
        "}",
        "",
        "module faceplate() {",
        "  difference() {",
        "    rbox(CASE_W, CASE_H, T_FACE, CR);",
        f"    // Display viewport: {dp['label']}",
        f"    translate([{sx(dp['active_cx']) - dp['active_w']/2:.2f}, {sy(dp['active_cy']) - dp['active_h']/2:.2f}, -0.5])",
        f"      cube([{dp['active_w']:.2f}, {dp['active_h']:.2f}, T_FACE + 1]);",
    ]
    for e in spec["encoders"]:
        scad.append(f"    // Encoder {e['label']}")
        scad.append(f"    translate([{sx(e['cx']):.2f}, {sy(e['cy']):.2f}, -0.5]) cylinder(d={e['cutout_dia']:.2f}, h=T_FACE + 1);")
    for b in (spec.get("softkeys") or []) + (spec.get("dial_cluster") or []) + spec["transport"] + spec["steps"]:
        scad.append(f"    // Switch {b['label']}")
        scad.append(f"    translate([{sx(b['cx']) - b['cutout_w']/2:.2f}, {sy(b['cy']) - b['cutout_h']/2:.2f}, -0.5]) cube([{b['cutout_w']:.2f}, {b['cutout_h']:.2f}, T_FACE + 1]);")
    for m in spec["mounts"]:
        scad.append(f"    translate([{sx(m['cx']):.2f}, {sy(m['cy']):.2f}, -0.5]) cylinder(d={m['hole_dia']:.2f}, h=T_FACE + 1);")
    scad += [
        "  }",
        "}",
        "",
        "module bottom_shell() {",
        "  difference() {",
        "    rbox(CASE_W, CASE_H, CASE_Z - T_FACE, CR);",
        "    translate([WALL, WALL, T_BOT]) rbox(CASE_W - 2*WALL, CASE_H - 2*WALL, CASE_Z, max(1, CR - WALL));",
    ]
    # Top-wall I/O jack cutouts
    jack_z0 = r2(z["bottom_plate_mm"] + z["bottom_cavity_mm"] + z["main_pcb_mm"])
    for io in spec["io_top"]:
        scad.append(f"    // Top I/O cutout: {io['label']}")
        scad.append(f"    translate([{sx(io['cx']) - (io['w']+1.0)/2:.2f}, CASE_H - WALL - 1, {jack_z0:.2f}]) cube([{io['w']+1.0:.2f}, WALL + 2, {io['h']+1.2:.2f}]);")
    scad.append("  }")
    # Internal M2.5 PCB standoffs
    standoff_h = r2(z["bottom_cavity_mm"])
    for m in spec["mounts"]:
        scad.append(f"  translate([{sx(m['cx']):.2f}, {sy(m['cy']):.2f}, T_BOT]) difference() {{ cylinder(d=6.0, h={standoff_h:.2f}); translate([0,0,-0.2]) cylinder(d=2.2, h={standoff_h+0.4:.2f}); }}")
    scad += [
        "}",
        "",
        "// Render full exploded preview by default (comment one to export single part):",
        "bottom_shell();",
        "translate([0, 0, CASE_Z - T_FACE + 8]) color([0.15, 0.15, 0.17]) faceplate();",
    ]
    out_path.write_text("\n".join(scad), encoding="utf-8")


# ============================================================================
# Zero-Dependency Watertight Binary 3D STL Mesh Generator (Ready for Slicer!)
# ============================================================================
def _write_binary_stl(tris: list[tuple], out_path: Path, header_txt: str) -> None:
    hdr = header_txt.encode("ascii", "ignore")[:80].ljust(80, b"\x00")
    buf = bytearray(hdr)
    buf += struct.pack("<I", len(tris))
    for p0, p1, p2 in tris:
        ux, uy, uz = p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]
        vx, vy, vz = p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]
        nx = uy * vz - uz * vy
        ny = uz * vx - ux * vz
        nz = ux * vy - uy * vx
        ln = math.sqrt(nx * nx + ny * ny + nz * nz) or 1.0
        buf += struct.pack("<12fH", nx / ln, ny / ln, nz / ln, *p0, *p1, *p2, 0)
    out_path.write_bytes(buf)


def _add_box_tris(tris: list, x0: float, y0: float, z0: float, x1: float, y1: float, z1: float) -> None:
    if x1 <= x0 or y1 <= y0 or z1 <= z0:
        return
    p000, p100, p110, p010 = (x0, y0, z0), (x1, y0, z0), (x1, y1, z0), (x0, y1, z0)
    p001, p101, p111, p011 = (x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1)
    # Outward CCW winding
    faces = [
        (p001, p101, p111), (p001, p111, p011),  # +Z top
        (p000, p110, p100), (p000, p010, p110),  # -Z bottom
        (p000, p100, p101), (p000, p101, p001),  # -Y front
        (p010, p111, p110), (p010, p011, p111),  # +Y back
        (p000, p001, p011), (p000, p011, p010),  # -X left
        (p100, p110, p111), (p100, p111, p101),  # +X right
    ]
    tris.extend(faces)


def export_stl_parts(spec: dict, out_dir: Path) -> None:
    """Generates directly sliceable 3D-printable STL meshes for bottom shell & perforated faceplate."""
    d = spec["dimensions"]
    z = spec["z_stackup"]
    cw, ch, cz, wall = d["case_w_mm"], d["case_h_mm"], d["case_z_mm"], d["wall_mm"]
    t_bot, t_face = z["bottom_plate_mm"], z["faceplate_mm"]
    ox = (cw - d["pcb_w_mm"]) / 2.0
    oy = (ch - d["pcb_h_mm"]) / 2.0
    shell_h = cz - t_face

    # 1. Bottom Shell STL (solid floor + 4 perimeter walls with top-edge I/O jack cutouts + standoffs!)
    shell_tris: list = []
    _add_box_tris(shell_tris, 0, 0, 0, cw, ch, t_bot)  # Floor
    _add_box_tris(shell_tris, 0, 0, t_bot, cw, wall, shell_h)  # Bottom wall (front)
    _add_box_tris(shell_tris, 0, wall, t_bot, wall, ch - wall, shell_h)  # Left wall
    _add_box_tris(shell_tris, cw - wall, wall, t_bot, cw, ch - wall, shell_h)  # Right wall

    # Top (back) wall segmented cleanly around I/O jack openings!
    jack_z0 = min(shell_h - 1.0, z["bottom_plate_mm"] + z["bottom_cavity_mm"] + z["main_pcb_mm"])
    io_spans = sorted((ox + io["cx"] - (io["w"] + 1.0) / 2.0, ox + io["cx"] + (io["w"] + 1.0) / 2.0, io["h"] + 1.2) for io in spec["io_top"])
    cur_x = 0.0
    for jx0, jx1, jh in io_spans:
        jx0 = max(cur_x, jx0)
        jx1 = min(cw, jx1)
        if jx0 > cur_x:
            _add_box_tris(shell_tris, cur_x, ch - wall, t_bot, jx0, ch, shell_h)
        # Wall sill below jack & bridge above jack
        _add_box_tris(shell_tris, jx0, ch - wall, t_bot, jx1, ch, jack_z0)
        if jack_z0 + jh < shell_h:
            _add_box_tris(shell_tris, jx0, ch - wall, jack_z0 + jh, jx1, ch, shell_h)
        cur_x = jx1
    if cur_x < cw:
        _add_box_tris(shell_tris, cur_x, ch - wall, t_bot, cw, ch, shell_h)

    # Corner/mid PCB support bosses
    sh_z = t_bot + z["bottom_cavity_mm"]
    for m in spec["mounts"]:
        mx = ox + m["cx"]
        my = ch - (oy + m["cy"])
        _add_box_tris(shell_tris, mx - 3.0, my - 3.0, t_bot, mx + 3.0, my + 3.0, sh_z)

    _write_binary_stl(shell_tris, out_dir / "bottom_shell.stl", f"AethelForge bottom_shell {spec['id']}")

    # 2. Faceplate STL (exact 2D cell-decomposition grid around every display/encoder/switch cutout!)
    cutouts = []
    dp = spec["display"]
    cutouts.append((ox + dp["active_cx"] - dp["active_w"] / 2, ch - (oy + dp["active_cy"] + dp["active_h"] / 2),
                    ox + dp["active_cx"] + dp["active_w"] / 2, ch - (oy + dp["active_cy"] - dp["active_h"] / 2)))
    for e in spec["encoders"]:
        r = e["cutout_dia"] / 2.0
        cx, cy = ox + e["cx"], ch - (oy + e["cy"])
        cutouts.append((cx - r, cy - r, cx + r, cy + r))
    for b in (spec.get("softkeys") or []) + (spec.get("dial_cluster") or []) + spec["transport"] + spec["steps"]:
        cx, cy = ox + b["cx"], ch - (oy + b["cy"])
        cutouts.append((cx - b["cutout_w"] / 2, cy - b["cutout_h"] / 2, cx + b["cutout_w"] / 2, cy + b["cutout_h"] / 2))
    for m in spec["mounts"]:
        r = m["hole_dia"] / 2.0
        cx, cy = ox + m["cx"], ch - (oy + m["cy"])
        cutouts.append((cx - r, cy - r, cx + r, cy + r))

    xs = sorted(set([0.0, cw] + [v for c in cutouts for v in (max(0.0, c[0]), min(cw, c[2]))]))
    ys = sorted(set([0.0, ch] + [v for c in cutouts for v in (max(0.0, c[1]), min(ch, c[3]))]))
    face_tris: list = []
    for ix in range(len(xs) - 1):
        x0, x1 = xs[ix], xs[ix + 1]
        if x1 - x0 < 0.05:
            continue
        mx = 0.5 * (x0 + x1)
        for iy in range(len(ys) - 1):
            y0, y1 = ys[iy], ys[iy + 1]
            if y1 - y0 < 0.05:
                continue
            my = 0.5 * (y0 + y1)
            in_hole = any(c[0] < mx < c[2] and c[1] < my < c[3] for c in cutouts)
            if not in_hole:
                _add_box_tris(face_tris, x0, y0, 0.0, x1, y1, t_face)

    _write_binary_stl(face_tris, out_dir / "faceplate.stl", f"AethelForge faceplate {spec['id']}")


# ============================================================================
# Real KiCad 8 S-Expression PCB Starter Exporter (Synced 1:1 with CAD!)
# ============================================================================
def export_kicad_pcb(spec: dict, out_path: Path) -> None:
    d = spec["dimensions"]
    pw, ph = d["pcb_w_mm"], d["pcb_h_mm"]
    ox, oy = 50.0, 50.0  # Comfortable KiCad sheet origin

    lines = [
        '(kicad_pcb (version 20240108) (generator "aethelforge")',
        '  (general (thickness 1.6))',
        '  (paper "A4")',
        '  (layers',
        '    (0 "F.Cu" signal) (31 "B.Cu" signal)',
        '    (36 "B.SilkS" user "B.Silkscreen") (37 "F.SilkS" user "F.Silkscreen")',
        '    (44 "Edge.Cuts" user) (48 "F.Fab" user)',
        '  )',
        '  (net 0 "")',
        f'  (gr_rect (start {ox:.2f} {oy:.2f}) (end {ox+pw:.2f} {oy+ph:.2f}) (stroke (width 0.15) (type solid)) (fill none) (layer "Edge.Cuts"))',
        f'  (gr_text "{spec["name"]} ({pw}x{ph}mm)" (at {ox + pw/2:.2f} {oy + ph - 3.0:.2f}) (layer "F.SilkS") (effects (font (size 1.5 1.5) (thickness 0.25))))',
    ]

    # M2.5 mounting holes
    for m in spec["mounts"]:
        lines.append(
            f'  (footprint "MountingHole:MountingHole_2.7mm_M2.5" (layer "F.Cu") (at {ox+m["cx"]:.2f} {oy+m["cy"]:.2f}) '
            f'(pad "" np_thru_hole circle (at 0 0) (size {m["hole_dia"]:.2f} {m["hole_dia"]:.2f}) (drill {m["hole_dia"]:.2f}) (layers "*.Cu" "*.Mask")))'
        )

    # Silkscreen coordinate crosshairs & labels for every switch, encoder, display & I/O jack
    def add_marker(lbl: str, cx: float, cy: float, w: float, h: float, layer: str = "F.Fab") -> None:
        x0, y0, x1, y1 = ox + cx - w / 2, oy + cy - h / 2, ox + cx + w / 2, oy + cy + h / 2
        lines.append(f'  (gr_rect (start {x0:.2f} {y0:.2f}) (end {x1:.2f} {y1:.2f}) (stroke (width 0.12) (type solid)) (fill none) (layer "{layer}"))')
        lines.append(f'  (gr_text "{lbl}" (at {ox+cx:.2f} {oy+cy:.2f}) (layer "F.SilkS") (effects (font (size 1.2 1.2) (thickness 0.2))))')

    dp = spec["display"]
    add_marker(dp["id"], dp["cx"], dp["cy"], dp["outer_w"], dp["outer_h"])
    for e in spec["encoders"]:
        add_marker(e["label"], e["cx"], e["cy"], 12.0, 12.5)
    for b in (spec.get("softkeys") or []) + (spec.get("dial_cluster") or []) + spec["transport"] + spec["steps"]:
        add_marker(b["label"], b["cx"], b["cy"], b["cutout_w"], b["cutout_h"])
    for io in spec["io_top"]:
        add_marker(io["label"], io["cx"], io["cy"], io["w"], io["depth"])

    lines.append(")")
    out_path.write_text("\n".join(lines), encoding="utf-8")


# ============================================================================
# Swiss Engineering Blueprint PNG (Top Face + Bottom Bay + Z-Section + BOM!)
# ============================================================================
def export_blueprint_png(spec: dict, out_path: Path) -> None:
    d = spec["dimensions"]
    z = spec["z_stackup"]
    cw, ch, pw, ph = d["case_w_mm"], d["case_h_mm"], d["pcb_w_mm"], d["pcb_h_mm"]
    ox, oy = (cw - pw) / 2.0, (ch - ph) / 2.0

    fig = plt.figure(figsize=(14, 8.2), dpi=140, facecolor="#f8f7f3")
    gs = fig.add_gridspec(2, 2, width_ratios=[1.25, 1.0], height_ratios=[1.55, 1.0], wspace=0.18, hspace=0.28)
    ax_top = fig.add_subplot(gs[0, 0])
    ax_bot = fig.add_subplot(gs[0, 1])
    ax_sec = fig.add_subplot(gs[1, 0])
    ax_txt = fig.add_subplot(gs[1, 1])

    # ---- TOP FACE ----
    ax_top.set_facecolor("#f8f7f3")
    ax_top.set_title(f"TOP FACE — {spec['name']}\n{cw} × {ch} × {d['case_z_mm']} mm", fontsize=9.8, fontweight="bold", loc="left", pad=8)
    ax_top.add_patch(patches.FancyBboxPatch((0, 0), cw, ch, boxstyle=f"round,pad=0,rounding_size={d['corner_radius_mm']}", facecolor="#1b1c20", edgecolor="#111", lw=1.6))
    ax_top.add_patch(patches.Rectangle((ox, oy), pw, ph, facecolor="none", edgecolor="#4a4d57", lw=0.8, ls="--"))

    dp = spec["display"]
    ax_top.add_patch(patches.Rectangle((ox + dp["cx"] - dp["outer_w"]/2, oy + dp["cy"] - dp["outer_h"]/2), dp["outer_w"], dp["outer_h"], facecolor="#23262e", edgecolor="#555", lw=0.8))
    ax_top.add_patch(patches.Rectangle((ox + dp["active_cx"] - dp["active_w"]/2, oy + dp["active_cy"] - dp["active_h"]/2), dp["active_w"], dp["active_h"], facecolor="#0d1117", edgecolor="#50fa7b", lw=1.3))
    hud_labels = dp.get("softkey_hud") or []
    if hud_labels:
        # Draw live context Soft-Label HUD strip directly at bottom edge of active display aligned 1:1 with physical softkeys!
        ax_top.text(ox + dp["active_cx"], oy + dp["active_cy"] - 5.0, f"AETHEL ONE · HOLD KEY = PEEK\nDIAL: SHIMMER 48%  [PUSH=10x]", color="#98f5b1", fontsize=6.4, family="monospace", ha="center", va="center")
        hud_h = 7.2
        hud_y = oy + dp["active_cy"] + dp["active_h"] / 2.0 - hud_h
        slot_w = dp["active_w"] / len(hud_labels)
        hud_cols = ["#f8f8f2", "#8be9fd", "#ff79c6", "#f1fa8c", "#ffb86c", "#bd93f9"]
        for hi, hlbl in enumerate(hud_labels):
            hx = ox + dp["active_cx"] - dp["active_w"] / 2.0 + hi * slot_w
            hc = hud_cols[hi % len(hud_cols)]
            ax_top.add_patch(patches.Rectangle((hx + 0.5, hud_y), slot_w - 1.0, hud_h - 0.5, facecolor="#182028", edgecolor=hc, lw=0.8))
            ax_top.text(hx + slot_w / 2.0, hud_y + (hud_h - 0.5) / 2.0, hlbl, color=hc, fontsize=5.8, family="monospace", ha="center", va="center", fontweight="bold")
    else:
        ax_top.text(ox + dp["active_cx"], oy + dp["active_cy"], f"AETHEL GROOVE\n{dp['label']}", color="#98f5b1", fontsize=7.5, family="monospace", ha="center", va="center")

    for e in spec["encoders"]:
        cx, cy = ox + e["cx"], oy + e["cy"]
        ax_top.add_patch(patches.Circle((cx, cy), e["knob_dia"]/2, facecolor="#2b2d36", edgecolor="#ff79c6", lw=1.4))
        ax_top.add_patch(patches.Circle((cx, cy), max(1.4, e["knob_dia"]*0.09), facecolor="#ff79c6", edgecolor="none"))
        ax_top.text(cx, cy + e["knob_dia"]/2 + 2.4, e["label"], color="#d8dae0", fontsize=6.4, family="monospace", ha="center", va="top")

    for grp, fc, ec in [
        (spec.get("softkeys") or [], "#1f2e28", "#50fa7b"),
        (spec.get("dial_cluster") or [], "#2a2338", "#bd93f9"),
        (spec["transport"], "#26333d", "#8be9fd"),
        (spec["steps"], "#2c2b22", "#f1fa8c"),
    ]:
        for b in grp:
            cx, cy = ox + b["cx"], oy + b["cy"]
            ax_top.add_patch(patches.FancyBboxPatch((cx - b["cap_w"]/2, cy - b["cap_h"]/2), b["cap_w"], b["cap_h"], boxstyle="round,pad=0,rounding_size=1.1", facecolor=fc, edgecolor=ec, lw=1.0))
            ax_top.text(cx, cy, b["label"], color="#f2f2f2", fontsize=6.0, family="monospace", ha="center", va="center")
            if b.get("shift_label"):
                ax_top.text(cx, cy + b["cap_h"]/2 + 2.2, b["shift_label"], color="#ffb86c", fontsize=5.0, family="monospace", ha="center", va="top")

    for io in spec["io_top"]:
        cx, cy = ox + io["cx"], oy + io["cy"]
        ax_top.add_patch(patches.Rectangle((cx - io["w"]/2, oy - 1.2), io["w"], io["depth"] + 1.2, facecolor="#363945", edgecolor="#bbb", lw=0.8))
        ax_top.text(cx, oy - 2.6, io["label"], color="#222", fontsize=6.0, family="monospace", ha="center", va="bottom", fontweight="bold")

    for m in spec["mounts"]:
        ax_top.add_patch(patches.Circle((ox + m["cx"], oy + m["cy"]), m["hole_dia"]/2, facecolor="#111", edgecolor="#ffb86c", lw=1.0))

    ax_top.set_xlim(-6, cw + 6)
    ax_top.set_ylim(ch + 6, -8)  # Top-down engineering coords (y=0 at top!)
    ax_top.set_aspect("equal")
    ax_top.set_xlabel("mm", fontsize=8)
    ax_top.set_ylabel("mm", fontsize=8)
    ax_top.tick_params(labelsize=7)

    # ---- BOTTOM COMPUTE + BATTERY BAY ----
    ax_bot.set_facecolor("#f8f7f3")
    ax_bot.set_title("BOTTOM BAY (Compute + Battery + Standoffs)", fontsize=10, fontweight="bold", loc="left", pad=8)
    ax_bot.add_patch(patches.Rectangle((0, 0), cw, ch, facecolor="#e9e7e0", edgecolor="#222", lw=1.3))
    ax_bot.add_patch(patches.Rectangle((ox, oy), pw, ph, facecolor="#244b35", edgecolor="#1a3325", lw=1.0, alpha=0.92))

    cp = spec["compute"]
    ax_bot.add_patch(patches.Rectangle((ox + cp["cx"] - cp["w"]/2, oy + cp["cy"] - cp["h"]/2), cp["w"], cp["h"], facecolor="#1f6f4a", edgecolor="#98f5b1", lw=1.4))
    ax_bot.text(ox + cp["cx"], oy + cp["cy"], f"{cp['label']}\n{cp['w']}×{cp['h']}×{cp['z']}mm", color="#fff", fontsize=6.8, family="monospace", ha="center", va="center")

    if spec["battery"]:
        bt = spec["battery"]
        ax_bot.add_patch(patches.Rectangle((ox + bt["cx"] - bt["w"]/2, oy + bt["cy"] - bt["h"]/2), bt["w"], bt["h"], facecolor="#8c6228", edgecolor="#ffd166", lw=1.4))
        ax_bot.text(ox + bt["cx"], oy + bt["cy"], f"{bt['id']}\n{bt['w']}×{bt['h']}×{bt['z']}mm", color="#fff", fontsize=6.8, family="monospace", ha="center", va="center")

    for io in spec["io_top"]:
        ax_bot.add_patch(patches.Rectangle((ox + io["cx"] - io["w"]/2, oy), io["w"], io["depth"], facecolor="#444", edgecolor="#aaa", lw=0.7, alpha=0.7))
    for m in spec["mounts"]:
        ax_bot.add_patch(patches.Circle((ox + m["cx"], oy + m["cy"]), m["washer_dia"]/2, facecolor="none", edgecolor="#ffb86c", lw=1.0))

    ax_bot.set_xlim(-6, cw + 6)
    ax_bot.set_ylim(ch + 6, -6)
    ax_bot.set_aspect("equal")
    ax_bot.tick_params(labelsize=7)

    # ---- SIDE Z-STACKUP CROSS-SECTION ----
    ax_sec.set_facecolor("#f8f7f3")
    ax_sec.set_title(f"Z-STACKUP CROSS-SECTION (Total Case: {z['total_case_z_mm']} mm · w/ Knobs: {z['total_with_knobs_mm']} mm)", fontsize=9.5, fontweight="bold", loc="left", pad=6)
    y0 = 0.0
    layers = [
        ("Bottom Plate", z["bottom_plate_mm"], "#33353b", "#fff"),
        (f"Bottom Bay ({spec['compute']['id']}" + (f" + {spec['battery']['id']})" if spec["battery"] else ")"), z["bottom_cavity_mm"], "#2f6e4e", "#fff"),
        ("Main Carrier PCB", z["main_pcb_mm"], "#1d4b31", "#98f5b1"),
        ("Top Cavity (Display / Switches / Encoders)", z["top_cavity_mm"], "#3a3d47", "#f1fa8c"),
        ("Faceplate (FR4 / CNC Alu)", z["faceplate_mm"], "#1b1c20", "#fff"),
    ]
    for lbl, thick, fc, tc in layers:
        ax_sec.add_patch(patches.Rectangle((0, y0), cw, thick, facecolor=fc, edgecolor="#111", lw=0.8))
        ax_sec.text(cw / 2, y0 + thick / 2, f"{lbl}  ({thick:.1f} mm)", color=tc, fontsize=7.2, family="monospace", ha="center", va="center")
        y0 += thick
    # Knob protrusion indicator
    ax_sec.add_patch(patches.Rectangle((cw * 0.68, y0), 15.0, 11.0, facecolor="#ff79c6", edgecolor="#111", lw=0.8, alpha=0.85))
    ax_sec.text(cw * 0.68 + 7.5, y0 + 5.5, "Knob", color="#111", fontsize=6.5, family="monospace", ha="center", va="center")
    ax_sec.set_xlim(-5, cw + 5)
    ax_sec.set_ylim(-2, y0 + 14)
    ax_sec.set_xlabel("Case Width (mm)", fontsize=8)
    ax_sec.set_ylabel("Z (mm)", fontsize=8)
    ax_sec.tick_params(labelsize=7)

    # ---- DRC + LIVE BOM & KICKSTARTER ECONOMICS ----
    ax_txt.axis("off")
    drc = spec["drc"]
    ec = spec["economics"]
    status_line = "DRC: PASS (0 collisions)" if drc["passed"] else f"DRC: {drc['conflict_count']} CONFLICT(S)!"
    lines = [
        status_line,
        "-" * 44,
        f"PCB:   {pw:.1f} x {ph:.1f} mm  |  Case: {cw:.1f} x {ch:.1f} x {d['case_z_mm']:.1f} mm",
        f"BOM (BYO-Pi):  {ec['bom_byo_pi_eur']:6.2f} EUR",
        f"BOM (Full):    {ec['bom_with_compute_eur']:6.2f} EUR  (Compute: {ec['compute_eur']:.2f} EUR)",
        "",
        "Kickstarter Pricing (incl. 19% MwSt + 10% KS):",
        f"  BYO-Pi DIY Kit:   {ec['suggested_byo_kit_eur']} EUR" if ec["suggested_byo_kit_eur"] else "  BYO-Pi DIY Kit:   (CM4 integrated)",
        f"  Full DIY Kit:     {ec['suggested_full_kit_eur']} EUR",
        f"  Ready-to-Jam:     {ec['suggested_assembled_eur']} EUR",
        "",
    ]
    if drc["conflicts"]:
        lines.append("CONFLICTS:")
        for c in drc["conflicts"][:4]:
            lines.append(f"  ! {c}")
    elif drc["notes"]:
        lines.append("AUTO-SOLVER NOTES:")
        for n in drc["notes"][:3]:
            lines.append(f"  * {n}")
    else:
        lines.append("All zones, standoffs, I/O & bottom bay verified.")

    ax_txt.text(
        0.02, 0.96, "\n".join(lines),
        transform=ax_txt.transAxes,
        va="top", ha="left",
        fontsize=8.2, family="monospace",
        color="#a31621" if not drc["passed"] else "#18181b",
    )

    fig.savefig(out_path, bbox_inches="tight", dpi=140)
    plt.close(fig)


def build_one(variant_path: Path, catalog: dict, out_root: Path) -> dict:
    variant = json.loads(variant_path.read_text(encoding="utf-8"))
    spec = solve_variant(variant, catalog)
    out_dir = out_root / spec["id"]
    out_dir.mkdir(parents=True, exist_ok=True)

    (out_dir / "resolved_spec.json").write_text(json.dumps(spec, indent=2), encoding="utf-8")
    export_faceplate_svg(spec, out_dir / "faceplate_1to1.svg")
    export_openscad(spec, out_dir / "enclosure.scad")
    export_stl_parts(spec, out_dir)
    export_kicad_pcb(spec, out_dir / "pcb_starter.kicad_pcb")
    export_blueprint_png(spec, out_dir / "blueprint.png")
    return spec


def main() -> int:
    ap = argparse.ArgumentParser(description="AethelForge Parametric Hardware Compiler")
    ap.add_argument("variants", nargs="*", help="Variant JSON file(s); omit to build all in hardware/variants/")
    ap.add_argument("--out", default=str(ROOT / "out"), help="Output directory")
    args = ap.parse_args()

    catalog = json.loads(CATALOG_PATH.read_text(encoding="utf-8"))
    var_files = [Path(p) for p in args.variants] if args.variants else sorted((ROOT / "variants").glob("*.json"))
    out_root = Path(args.out)

    any_conflict = False
    for vf in var_files:
        spec = build_one(vf, catalog, out_root)
        d = spec["dimensions"]
        ec = spec["economics"]
        drc = spec["drc"]
        tag = "PASS" if drc["passed"] else f"CONFLICT({drc['conflict_count']})"
        print(
            f"[{tag:11s}] {spec['id']:12s} | Case {d['case_w_mm']:5.1f}x{d['case_h_mm']:5.1f}x{d['case_z_mm']:4.1f}mm "
            f"| BOM BYO={ec['bom_byo_pi_eur']:5.1f}€ / Full={ec['bom_with_compute_eur']:5.1f}€ "
            f"| KS Kit={ec['suggested_byo_kit_eur'] or '-'}€ / Full={ec['suggested_full_kit_eur']}€ / Built={ec['suggested_assembled_eur']}€"
        )
        for note in drc["notes"]:
            print(f"              note: {note}")
        for err in drc["conflicts"]:
            print(f"              CONFLICT: {err}")
            any_conflict = True
    return 1 if any_conflict else 0


if __name__ == "__main__":
    sys.exit(main())
