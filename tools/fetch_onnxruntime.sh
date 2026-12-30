#!/usr/bin/env bash
# Fetches the ONNX Runtime CPU build (MIT) into tools/cache (git-ignored).
# Kodawari builds without it; AI masks (Select subject/person/skin/background) need it.
set -euo pipefail
ROOT=$HOME/Dropbox/Development/Apps/kodawari
VER=1.31.1
DIR=$ROOT/tools/cache/onnxruntime-linux-x64-$VER
[[ -f $DIR/lib/libonnxruntime.so ]] && { echo "have $DIR"; exit 0; }
mkdir -p "$ROOT/tools/cache"
curl -fsSL "https://github.com/microsoft/onnxruntime/releases/download/v$VER/onnxruntime-linux-x64-$VER.tgz" | tar xz -C "$ROOT/tools/cache"
echo "fetched $DIR"
