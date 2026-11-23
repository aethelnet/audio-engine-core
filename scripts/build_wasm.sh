#!/usr/bin/env bash
set -euo pipefail

emcc src/wasm/audio_core_wasm.cpp \
  -std=c++20 \
  -O3 \
  -Iinclude \
  -s ALLOW_MEMORY_GROWTH=0 \
  -s INITIAL_MEMORY=16777216 \
  -s MODULARIZE=1 \
  -s EXPORT_NAME="AudioCoreModule" \
  -s ENVIRONMENT=web,worker,node \
  -s EXPORTED_FUNCTIONS='["_wasm_init","_wasm_get_left_buffer","_wasm_get_right_buffer","_wasm_set_drive","_wasm_set_bass","_wasm_set_treble","_wasm_set_comp","_wasm_set_limiter","_wasm_set_synth","_wasm_set_ode_filter","_wasm_set_vactrol_memory","_wasm_process","_malloc","_free"]' \
  -o web/audio_core.js
