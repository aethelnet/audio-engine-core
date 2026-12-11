#!/usr/bin/env python3
"""
Batch-compiles unmodified MIT-licensed Airwindows LinuxVST C++ plugins into
zero-import standalone Sovereign WASM3 (.wasm) modules for Aethel Engine.

Usage:
  python3 scripts/build_airwindows_wasm.py \
      --source /home/nikahrlyn/Projects/airwindows-source \
      --out plugins/wasm/airwindows \
      --jobs 4
"""
import argparse
import concurrent.futures
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def find_wasi_sdk(explicit: str | None) -> Path:
    candidates: list[Path] = []
    if explicit:
        candidates.append(Path(explicit))
    if os.environ.get("WASI_SDK_PATH"):
        candidates.append(Path(os.environ["WASI_SDK_PATH"]))
    cache_dir = Path.home() / ".cache" / "wasi-sdk"
    if cache_dir.is_dir():
        for p in sorted(cache_dir.glob("wasi-sdk-*"), reverse=True):
            candidates.append(p)
    for c in [Path("/opt/wasi-sdk"), Path("/usr/local/wasi-sdk")]:
        candidates.append(c)
    for p in candidates:
        if (p / "bin" / "clang++").is_file():
            return p
    raise FileNotFoundError("Could not locate wasi-sdk (bin/clang++). Pass --wasi-sdk.")


def find_lib(wasi_sdk: Path, patterns: list[str]) -> Path:
    for pat in patterns:
        hits = sorted(wasi_sdk.glob(pat))
        if hits:
            return hits[0]
    raise FileNotFoundError(f"Could not locate {patterns} under {wasi_sdk}")


def check_wasm_zero_imports(wasm_path: Path) -> tuple[bool, int]:
    """Parse WebAssembly binary sections to verify valid header and 0 imports."""
    data = wasm_path.read_bytes()
    if len(data) < 8 or data[:4] != b"\x00asm":
        return False, -1
    pos = 8
    n = len(data)

    def read_uleb() -> int:
        nonlocal pos
        val, shift = 0, 0
        while pos < n:
            b = data[pos]
            pos += 1
            val |= (b & 0x7F) << shift
            if not (b & 0x80):
                return val
            shift += 7
        return val

    while pos < n:
        sec_id = data[pos]
        pos += 1
        sec_len = read_uleb()
        sec_end = pos + sec_len
        if sec_id == 2:  # Import section
            imp_count = read_uleb()
            return (imp_count == 0), imp_count
        pos = sec_end
    return True, 0


def sanitize_ui_text(s: str) -> str:
    """Keep text cleanly inside Aethel Groove's kUiGlyphRanges (0x20..0xFF + 0x2013..0x2022)."""
    s = s.replace("\t", " ").replace("\r", "").replace("\n", " ").strip()
    out = []
    for ch in s:
        cp = ord(ch)
        if (0x20 <= cp <= 0xFF) or (0x2013 <= cp <= 0x2022):
            out.append(ch)
        elif ch in ("‘", "’"):
            out.append("'")
        elif ch in ("“", "”"):
            out.append('"')
        else:
            out.append(" ")
    return re.sub(r"\s+", " ", "".join(out)).strip()


def parse_what_txt(what_path: Path) -> dict[str, tuple[str, bool]]:
    """Return {PluginName: (description, is_recommended)} from Airwindows what.txt."""
    meta: dict[str, tuple[str, bool]] = {}
    if not what_path.is_file():
        return meta
    for raw in what_path.read_text(errors="ignore").splitlines():
        line = raw.strip()
        if not line or line.startswith("These are MIT"):
            continue
        m_coll = re.search(r"\[coll=([^\]]*)\]", line)
        coll = m_coll.group(1) if m_coll else ""
        rec = ("Recommended" in coll) or ("Basic" in coll)
        clean = re.sub(r"\[coll=[^\]]*\]", "", line).strip()
        parts = clean.split(" ", 1)
        if len(parts) == 2:
            meta[parts[0].strip()] = (sanitize_ui_text(parts[1]), rec)
    return meta


def classify_plugin(name: str, desc: str) -> str:
    n = name.lower()
    d = desc.lower()
    if any(k in n for k in ("console", "desk", "mackeq", "mackity", "channel", "cstrip", "purestconsole", "busscolors")):
        return "Console"
    if any(k in n for k in ("tape", "ironoxide", "toVinyl".lower(), "flutter", "dubly", "cassette", "reel")):
        return "Tape"
    if any(k in n for k in ("galactic", "verb", "kplate", "kcathedral", "kchamber", "kbeyond", "kwoodroom", "kguitarhall", "kstation", "clearcoat", "matrixverb", "chamber", "infinity", "starChild".lower(), "nonlinearspace", "brightambience", "hombre", "mv")) or "reverb" in d:
        return "Reverb"
    if any(k in n for k in ("delay", "echo", "adt", "slap", "triple", "glitchshifter", "pitchdelay")) or "delay" in d:
        return "Delay"
    if any(k in n for k in ("comp", "pressure", "pop", "purestwarm", "vari", "blockparty", "curve", "dynamics", "logical", "brassrider", "drumslam", "surge", "gatelope", "digitalblack", "adclip", "cliponly", "clipsoftly", "finalclip", "nc17", "acceleration", "inflate", "maximize")) or any(k in d for k in ("compress", "limiter", "clipper", "maximizer")):
        return "Comp"
    if any(k in n for k in ("drive", "density", "mojo", "spiral", "tube", "fireamp", "grindamp", "leadamp", "bigamp", "bassamp", "midamp", "cabs", "chimey", "fuzz", "dist", "hardvacuum", "slew", "holt", "crunch", "bite", "coils", "apicolypse", "purestdrive", "purestsquish", "loud", "overheads", "mojo", "punch")) or any(k in d for k in ("saturat", "overdrive", "distort", "tube", "amp ", "fuzz")):
        return "Drive"
    if any(k in n for k in ("eq", "baxandall", "air", "tone", "treble", "basskit", "tilt", "shelv", "presence", "hermepass", "hypersonic", "ultrasonic", "subtight", "weight", "focus", "voice")) or " eq" in d or "shelving" in d:
        return "EQ"
    if any(k in n for k in ("filter", "biquad", "capacitor", "lowpass", "highpass", "bandpass", "notch", "zacid", "zlow", "zhigh", "zband", "znotch", "zregion", "ylow", "yhigh", "yband", "ynotch", "xlow", "xhigh", "xband", "xnotch", "xregion", "aura", "average", "stonefire", "resEQ".lower(), "isolator")) or "filter" in d:
        return "Filter"
    if any(k in n for k in ("chorus", "flang", "phas", "trem", "vibr", "autopan", "ensemble", "widen", "wider", "stereo", "pan", "side", "mid", "splay", "spatial", "distance", "atmosphere", "discontinuity", "ringmod", "pitch")):
        return "Mod"
    if any(k in n for k in ("derez", "bit", "lofi", "crackle", "vinyl", "dust", "noise", "dither", "tpdf", "naturalize", "beam", "studio", "paulwide", "njad", "dark", "monitoring")):
        return "LoFi"
    return "Utility"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", default="/home/nikahrlyn/Projects/airwindows-source", help="Path to airwindows git repo")
    ap.add_argument("--out", default=None, help="Output directory for .wasm files")
    ap.add_argument("--wasi-sdk", default=None, help="Path to extracted wasi-sdk")
    ap.add_argument("--jobs", type=int, default=4, help="Parallel compile workers (keep <= 4 on laptop)")
    ap.add_argument("--only", nargs="*", default=None, help="Optional subset of plugin names to compile")
    args = ap.parse_args()

    repo_root = Path(__file__).resolve().parent.parent
    aw_root = Path(args.source).resolve()
    src_root = aw_root / "plugins" / "LinuxVST" / "src"
    if not src_root.is_dir():
        print(f"[ERROR] Airwindows LinuxVST/src not found at {src_root}", file=sys.stderr)
        return 1

    out_dir = Path(args.out).resolve() if args.out else (repo_root / "plugins" / "wasm" / "airwindows")
    out_dir.mkdir(parents=True, exist_ok=True)

    wasi_sdk = find_wasi_sdk(args.wasi_sdk)
    clangxx = wasi_sdk / "bin" / "clang++"
    libm = find_lib(wasi_sdk, ["share/wasi-sysroot/lib/wasm32-wasip1/libc.a", "share/wasi-sysroot/lib/wasm32-wasi/libc.a", "share/wasi-sysroot/lib/*/libc.a"])
    builtins = find_lib(wasi_sdk, ["lib/clang/*/lib/wasm32-unknown-wasip1/libclang_rt.builtins.a", "lib/clang/*/lib/wasi/libclang_rt.builtins-wasm32.a", "lib/clang/*/lib/*/libclang_rt.builtins*.a"])

    aw_sdk_dir = repo_root / "plugins" / "airwindows_wasm_sdk"
    shims_dir = aw_sdk_dir / "shims"
    wasm_sdk_dir = repo_root / "plugins" / "wasm_sdk"
    entry_cpp = aw_sdk_dir / "airwindows_wasm_entry.cpp"

    what_meta = parse_what_txt(aw_root / "what.txt")

    plugin_names = sorted(d.name for d in src_root.iterdir() if d.is_dir())
    if args.only:
        want = set(args.only)
        plugin_names = [p for p in plugin_names if p in want]

    print(f"[Airwindows->WASM] SDK: {wasi_sdk.name} | libm: {libm.name} | Plugins: {len(plugin_names)} | Jobs: {args.jobs}")
    t0 = time.time()

    stage_root = Path(tempfile.mkdtemp(prefix="aw_wasm_stage_"))
    try:
        def build_one(name: str) -> tuple[str, bool, int, int, str]:
            pdir = src_root / name
            h_file = pdir / f"{name}.h"
            cpp_file = pdir / f"{name}.cpp"
            proc_file = pdir / f"{name}Proc.cpp"
            if not (h_file.is_file() and cpp_file.is_file() and proc_file.is_file()):
                return (name, False, 0, 0, "missing source files")

            h_txt = h_file.read_text(errors="ignore")
            m_np = re.search(r"kNumParameters\s*=\s*(\d+)", h_txt)
            num_params = int(m_np.group(1)) if m_np else 0

            cpp_txt = re.sub(r"\bthrow\s*;", "break;", cpp_file.read_text(errors="ignore"))
            proc_txt = re.sub(r"\bthrow\s*;", "break;", proc_file.read_text(errors="ignore"))
            if name == "LRConvolve3":
                # Upstream sign bug fix: when carrier < 0.0, sqrt(carrier/modulate) produced NaN
                proc_txt = proc_txt.replace(
                    "if (carrier < 0.0) carrier = -sqrt(carrier/modulate)*modulate;",
                    "if (carrier < 0.0) carrier = -sqrt(-carrier/modulate)*modulate;",
                )

            tu_path = stage_root / f"{name}_tu.cpp"
            tu_path.write_text(
                f'#include "{h_file.as_posix()}"\n'
                f"{cpp_txt}\n"
                f"{proc_txt}\n"
                f"#define AW_PLUGIN_CLASS {name}\n"
                f'#include "{entry_cpp.as_posix()}"\n',
                encoding="utf-8",
            )

            out_wasm = out_dir / f"{name}.wasm"
            cmd = [
                str(clangxx),
                "--target=wasm32-wasip1",
                "-mcpu=mvp",
                "-std=c++17",
                "-O3",
                "-fno-exceptions",
                "-fno-rtti",
                "-fno-threadsafe-statics",
                "-nostdlib",
                "-ffunction-sections",
                "-fdata-sections",
                "-Wno-multichar",
                "-Wno-unused-value",
                "-Wno-unused-variable",
                "-Wno-deprecated-declarations",
                "-Wno-parentheses",
                "-Wno-shift-op-parentheses",
                "-I", str(shims_dir),
                "-I", str(wasm_sdk_dir),
                "-I", str(pdir),
                str(tu_path),
                str(libm),
                str(builtins),
                "-Wl,--no-entry",
                "-Wl,--export-dynamic",
                "-Wl,--gc-sections",
                "-Wl,--strip-all",
                "-Wl,-z,stack-size=65536",
                "-o", str(out_wasm),
            ]
            res = subprocess.run(cmd, capture_output=True, text=True)
            if res.returncode != 0:
                err = (res.stderr or res.stdout).strip().splitlines()
                return (name, False, num_params, 0, " | ".join(err[-6:]))

            zero_ok, imp_cnt = check_wasm_zero_imports(out_wasm)
            if not zero_ok:
                out_wasm.unlink(missing_ok=True)
                return (name, False, num_params, 0, f"non-zero WASM imports ({imp_cnt})")

            return (name, True, num_params, out_wasm.stat().st_size, "")

        ok_rows = []
        failed = []
        with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as ex:
            for name, ok, np, sz, err in ex.map(build_one, plugin_names):
                if ok:
                    desc, rec = what_meta.get(name, ("Airwindows MIT DSP plugin.", False))
                    cat = classify_plugin(name, desc)
                    ok_rows.append((f"{name}.wasm", name, cat, 1 if rec else 0, np, sz, desc))
                else:
                    failed.append((name, err))

        # Only overwrite catalog.tsv on full builds (or when catalog.tsv doesn't exist yet)
        if not args.only or not (out_dir / "catalog.tsv").exists():
            cat_path = out_dir / "catalog.tsv"
            with cat_path.open("w", encoding="utf-8") as f:
                f.write("file\tname\tcategory\trecommended\tparams\tsize_bytes\tdescription\n")
                for row in sorted(ok_rows, key=lambda r: r[1].lower()):
                    f.write(f"{row[0]}\t{row[1]}\t{row[2]}\t{row[3]}\t{row[4]}\t{row[5]}\t{row[6]}\n")

        total_bytes = sum(r[5] for r in ok_rows)
        elapsed = time.time() - t0
        print(
            f"[Airwindows->WASM] Built {len(ok_rows)}/{len(plugin_names)} plugins in {elapsed:.1f}s "
            f"(Total size: {total_bytes / (1024 * 1024):.2f} MB, avg {total_bytes / max(1, len(ok_rows)) / 1024:.1f} KB/plugin)"
        )
        if failed:
            print(f"[Airwindows->WASM] {len(failed)} failures:")
            for nm, err in failed[:25]:
                print(f"  FAIL {nm}: {err}")
            return 1
        return 0
    finally:
        shutil.rmtree(stage_root, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
