# AethelForge — Parametric Hardware Baukasten (`hardware/`)

Declarative, constraint-solving CAD & KiCad compiler for **AethelGroove** hardware variants.
Change **one line** in a variant JSON (bigger display, more encoders, different button matrix, another Pi/Radxa compute module, or a larger battery) and AethelForge automatically:

1. **Auto-grows** PCB & enclosure dimensions (`X × Y × Z`) cleanly around all modules.
2. **Solves exact `0.01 mm` coordinates** for Display, Encoders, Transport, Step Grid, Top-Edge I/O Jacks, M2.5 Standoffs, and the Bottom Compute + Battery Bay.
3. **Runs 2D/3D DRC & Collision Checks** (top face, bottom bay, jack rear depth, and optional hard `max_width_mm` / `max_height_mm` / `max_depth_mm` limits).
4. **Calculates Live BOM & Kickstarter Pricing** (BYO-Pi DIY Kit, Full DIY Kit, Ready-to-Jam Assembled, incl. 19% MwSt & 10% KS fees).
5. **Exports 100% synced files** into `hardware/out/<variant_id>/`:
   - `blueprint.png` — Top Face, Bottom Bay, Z-Stackup Cross-Section & BOM/DRC sheet
   - `faceplate_1to1.svg` — True **1:1 mm** printable paper ergonomics template (with 50 mm scale bar)
   - `faceplate.stl` & `bottom_shell.stl` — Directly 3D-printable binary STL meshes
   - `enclosure.scad` — Parametric OpenSCAD 3D CAD (OpenSCAD / FreeCAD / CNC)
   - `pcb_starter.kicad_pcb` — Valid KiCad 8 PCB outline, M2.5 mounting holes & exact component markers
   - `resolved_spec.json` — Complete single-source-of-truth coordinate JSON

## Quick Start

```bash
# Compile all variants in hardware/variants/
python3 hardware/forge.py

# Compile a single custom variant
python3 hardware/forge.py hardware/variants/desk_16.json
```

## Included Starter Variants
- `variants/pocket_8.json` — Compact pocket groovebox (Pi Zero 2W, 2.8" IPS, 4 encoders, 8 steps, 2500mAh LiPo)
- `variants/desk_16.json` — DIY Kit sweet spot (Radxa Zero 3W / BYO-Pi, 3.5" IPS, 6 encoders, 16 Kailh Choc steps)
- `variants/studio_pro.json` — Flagship CNC studio unit (Pi CM4, 4.3" IPS, 8 macro encoders, 16 steps, 5000mAh LiPo)
