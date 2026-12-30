#!/usr/bin/env bash
# Builds dist/Kodawari-x86_64.AppImage (Qt bundled, runs from Dropbox on any
# recent x86_64 Linux). Tools are cached in tools/cache (git-ignored).
set -euo pipefail
ROOT=$HOME/Dropbox/Development/Apps/kodawari
CACHE=$ROOT/tools/cache
mkdir -p "$CACHE" "$ROOT/dist"
cd "$CACHE"
[[ -x linuxdeploy-x86_64.AppImage ]] || curl -fsSLO https://github.com/linuxdeploy/linuxdeploy/releases/download/continuous/linuxdeploy-x86_64.AppImage
[[ -x linuxdeploy-plugin-qt-x86_64.AppImage ]] || curl -fsSLO https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/continuous/linuxdeploy-plugin-qt-x86_64.AppImage
chmod +x linuxdeploy*.AppImage
cmake -S "$ROOT" -B "$ROOT/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr >/dev/null
cmake --build "$ROOT/build" -j4
rm -rf "$CACHE/AppDir"
DESTDIR="$CACHE/AppDir" cmake --install "$ROOT/build" >/dev/null
export EXTRA_QT_PLUGINS="tls" EXTRA_PLATFORM_PLUGINS="libqoffscreen.so;libqwayland-generic.so" APPIMAGE_EXTRACT_AND_RUN=1 QMAKE=/usr/bin/qmake6 OUTPUT="$ROOT/dist/.Kodawari-x86_64.AppImage.new"
./linuxdeploy-x86_64.AppImage --appdir "$CACHE/AppDir" \
  -d "$ROOT/packaging/kodawari.desktop" -i "$ROOT/assets/kodawari.png" \
  --plugin qt --output appimage
# Rename into place: a running copy keeps its old file instead of blocking the build.
mv -f "$ROOT/dist/.Kodawari-x86_64.AppImage.new" "$ROOT/dist/Kodawari-x86_64.AppImage"
ls -la "$ROOT/dist"
