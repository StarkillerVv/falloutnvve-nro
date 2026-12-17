#!/usr/bin/env bash
# Builds FalloutNVVE.nro with the devkitPro toolchain already on this
# machine (the same install the FNV-NX installer uses).
set -euo pipefail

export DEVKITPRO="${DEVKITPRO:-$HOME/workspace/tools/dkp-20240827/root/opt/devkitpro}"
ROOT="$(cd "$(dirname "$0")" && pwd)"
cd "$ROOT"

make -j"$(nproc)" "$@"
ls -la FalloutNVVE.nro
