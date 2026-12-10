#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT_DIR="${ROOT_DIR}/plugins/wasm"
SYNTH_OUT_DIR="${ROOT_DIR}/plugins/wasm_synths"
mkdir -p "${OUT_DIR}" "${SYNTH_OUT_DIR}"

compile_one() {
    local src_name="$1"
    local target_dir="${2:-${OUT_DIR}}"
    local rel_out="${target_dir#${ROOT_DIR}/}"
    local base="${src_name%.cpp}"
    echo "[WASM SDK] Compiling ${src_name} -> ${rel_out}/${base}.wasm"
    if command -v emcc >/dev/null 2>&1; then
        emcc "${ROOT_DIR}/plugins/wasm_src/${src_name}" \
            -std=c++20 -O3 -fno-exceptions -fno-rtti \
            -I"${ROOT_DIR}/plugins/wasm_sdk" \
            -s STANDALONE_WASM=1 --no-entry \
            -s ALLOW_MEMORY_GROWTH=0 \
            -s INITIAL_MEMORY=2097152 \
            -s STACK_SIZE=65536 \
            -s ERROR_ON_UNDEFINED_SYMBOLS=1 \
            -o "${target_dir}/${base}.wasm"
    else
        podman run --rm --security-opt label=disable --userns=keep-id \
            -v "${ROOT_DIR}:/work" -w /work \
            docker.io/emscripten/emsdk:3.1.64 \
            emcc "plugins/wasm_src/${src_name}" \
            -std=c++20 -O3 -fno-exceptions -fno-rtti \
            -Iplugins/wasm_sdk \
            -s STANDALONE_WASM=1 --no-entry \
            -s ALLOW_MEMORY_GROWTH=0 \
            -s INITIAL_MEMORY=2097152 \
            -s STACK_SIZE=65536 \
            -s ERROR_ON_UNDEFINED_SYMBOLS=1 \
            -o "${rel_out}/${base}.wasm"
    fi
}

# Sovereign WASM3 Audio FX Plugins
FX_PLUGINS=(
    "dub_delay.cpp"
    "plate_reverb.cpp"
    "stereo_chorus.cpp"
    "wavefolder.cpp"
    "tape_cassette.cpp"
    "shimmer_verb.cpp"
    "lofi_sp1200.cpp"
    "auto_wah_filter.cpp"
    "analog_phaser.cpp"
    "transient_punch.cpp"
    "ott_glue_comp.cpp"
    "stereo_imager.cpp"
    "pultec_tilt_eq.cpp"
    "granular_freeze.cpp"
)

# Sovereign WASM3 Synth Instrument Plugins
SYNTH_PLUGINS=(
    "fm_dx_bell.cpp"
    "karplus_pluck.cpp"
    "acid_303.cpp"
)

if command -v emcc >/dev/null 2>&1; then
    for src in "${FX_PLUGINS[@]}"; do
        compile_one "${src}" "${OUT_DIR}"
    done
    for src in "${SYNTH_PLUGINS[@]}"; do
        compile_one "${src}" "${SYNTH_OUT_DIR}"
    done
else
    # Compile all plugins inside a single podman emsdk container for fast builds
    podman run --rm --security-opt label=disable --userns=keep-id \
        -v "${ROOT_DIR}:/work" -w /work \
        docker.io/emscripten/emsdk:3.1.64 \
        bash -euo pipefail -c '
            compile_in() {
                local src="$1" outdir="$2" base="${1%.cpp}"
                echo "[WASM SDK] Compiling ${src} -> ${outdir}/${base}.wasm"
                emcc "plugins/wasm_src/${src}" \
                    -std=c++20 -O3 -fno-exceptions -fno-rtti \
                    -Iplugins/wasm_sdk \
                    -s STANDALONE_WASM=1 --no-entry \
                    -s ALLOW_MEMORY_GROWTH=0 \
                    -s INITIAL_MEMORY=2097152 \
                    -s STACK_SIZE=65536 \
                    -s ERROR_ON_UNDEFINED_SYMBOLS=1 \
                    -o "${outdir}/${base}.wasm"
            }
            for s in dub_delay.cpp plate_reverb.cpp stereo_chorus.cpp wavefolder.cpp \
                     tape_cassette.cpp shimmer_verb.cpp lofi_sp1200.cpp auto_wah_filter.cpp \
                     analog_phaser.cpp transient_punch.cpp ott_glue_comp.cpp stereo_imager.cpp \
                     pultec_tilt_eq.cpp granular_freeze.cpp; do
                compile_in "$s" "plugins/wasm"
            done
            for s in fm_dx_bell.cpp karplus_pluck.cpp acid_303.cpp; do
                compile_in "$s" "plugins/wasm_synths"
            done
        '
fi

ls -lh "${OUT_DIR}"/*.wasm "${SYNTH_OUT_DIR}"/*.wasm
