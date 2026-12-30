#!/usr/bin/env bash
# Downloads a few public CC0 RAW files from raw.pixls.us and writes synthetic
# JPEGs, so Kodawari can be tried before real shoots are imported.
# Never touches any photo folder other than the one below.
set -euo pipefail
DEST=$HOME/kodawari-samples
BIN=${1:-$HOME/Dropbox/Development/Apps/kodawari/build/kodawari}
mkdir -p "$DEST"
BASE=https://raw.pixls.us/data
files=(
  "Canon/EOS%20R5/Canon_EOS_R5_CRAW_ISO_100_crop_nodual.CR3"
  "Sony/ILCE-7M3/_DSC0009.ARW"
  "Fujifilm/X-T3/AFXT2720.RAF"
)
for f in "${files[@]}"; do
  out="$DEST/$(basename "$f")"
  [[ -s "$out" ]] && { echo "have $(basename "$out")"; continue; }
  echo "fetch $(basename "$out")"
  curl -fsSL --retry 3 -o "$out.part" "$BASE/$f" && mv "$out.part" "$out" || { rm -f "$out.part"; echo "  failed (skipped)"; }
done
QT_QPA_PLATFORM=offscreen "$BIN" --make-samples "$DEST/synthetic"
ls -la "$DEST"
