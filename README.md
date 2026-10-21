# こだわり Kodawari

*Kodawari*: an uncompromising attention to detail. A lean C++17 / Qt 6 photo
culler for Linux, built around a Lightroom-style shoot workflow: import in place,
cull fast, flag, rate and label, and keep it all in XMP sidecars that Lightroom and
darktable read.

![grid](docs/screenshots/grid.png)

## Phase 1 (culling MVP)
- **Import in place.** Folders are indexed into a SQLite catalog
  (`$XDG_DATA_HOME/kodawari/catalog.db`). Files are never moved or copied.
- **Instant browsing.** Embedded RAW previews via LibRaw (full decode fallback),
  a background thread pool and a disk thumbnail cache (`$XDG_CACHE_HOME/kodawari/thumbs`).
- **Views.** Grid (G), loupe with filmstrip (E), side-by-side compare (C). Click or
  press Z for 100%; the full-resolution RAW decode is swapped in for focus checks. Drag to pan.
- **Lightroom keys.** P pick, X reject, U unflag, 0–5 stars, 6–9 red/yellow/green/blue
  (press again to clear), Shift+key or Caps Lock auto-advance, arrows, Home/End, Esc back to grid.
- **Filters.** Flag, minimum rating, colour label.
- **XMP.** Writes `NAME.xmp` (Lightroom/ACR) and `NAME.EXT.xmp` (darktable), updating
  existing sidecars in place without touching develop settings or darktable history.
  Rejects are `xmp:Rating="-1"`; picks are `kodawari:Pick` (Lightroom keeps picks catalog-only).

## Build and run
```
cmake -S . -B build -G Ninja && cmake --build build
build/kodawari /path/to/shoot          # or use Import…
build/kodawari --self-test             # headless checks (+ sample RAWs if present)
tools/fetch_samples.sh                 # public CC0 RAWs into ~/kodawari-samples
tools/build_appimage.sh                # dist/Kodawari-x86_64.AppImage
```
Other flags: `--catalog FILE`, `--view grid|loupe|compare`, `--screenshot PNG`,
`--bench DIR…` (read-only timing that prints aggregate numbers only), `--render-icon PNG`.

LibRaw 0.21.4 is vendored in `third_party/` and linked statically. See CREDITS.md.
