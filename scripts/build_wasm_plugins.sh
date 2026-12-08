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
compile_one "dub_delay.cpp"     "${OUT_DIR}"
compile_one "plate_reverb.cpp"  "${OUT_DIR}"
compile_one "stereo_chorus.cpp" "${OUT_DIR}"
compile_one "wavefolder.cpp"    "${OUT_DIR}"

# Sovereign WASM3 Synth Instrument Plugins
compile_one "fm_dx_bell.cpp"    "${SYNTH_OUT_DIR}"
compile_one "karplus_pluck.cpp" "${SYNTH_OUT_DIR}"
compile_one "acid_303.cpp"      "${SYNTH_OUT_DIR}"

ls -lh "${OUT_DIR}"/*.wasm "${SYNTH_OUT_DIR}"/*.wasm
