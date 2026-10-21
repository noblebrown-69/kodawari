# Kodawari roadmap

## Phase 1: cull (done in 0.1)
Import in place, SQLite catalog, embedded previews + disk thumbnail cache, grid,
loupe, compare, 100% zoom, Lightroom keys, filters, XMP sidecars for Lightroom and darktable, AppImage.

Phase 1 polish:
- A sidecar policy setting: beside the photo (default), mirrored into a separate folder, or off.
- Survey view (N), stacked RAW+JPEG pairs, a folder tree, and keywords.
- Watch folders for new files, and EXIF in the loupe (lens, shutter, ISO, focal length).

## Phase 2: develop
Start by driving a proven engine instead of writing one:
- **darktable-cli** with a generated XMP history (exposure, filmic/sigmoid, colour balance rgb,
  white balance). Rendered in the background into a preview cache.
- Or **lightcraft-cli** (`develop.set control=… value=…`, `app.export`), which takes JSON
  commands and is permissively licensed. Benchmark both on real shoots before choosing.
- Skin-tone sliders built for swim and boudoir work: skin hue, saturation and luminance (an HSL
  band centred near 25°), skin smoothing (wavelet/texture), warmth and tint, highlight roll-off for
  oiled or wet skin, and exposure/tone.
- Before/after view (`\`), copy/paste settings, and sync across a selection.

## Phase 3: presets
- Import his Lightroom/ACR `.xmp` presets: parse `crs:` (Camera Raw settings) and map
  Exposure2012, Contrast2012, Highlights2012, Shadows2012, Whites2012, Blacks2012, Temperature/Tint,
  HSL, tone curve, Texture/Clarity/Dehaze and grain onto the Phase 2 engine. Report anything that can't be mapped.
- A native preset format in TOML, with a preset browser and hover preview.

## Phase 4: export
- Export profiles: Web (long edge 2048, sRGB, q85), Client (full size, q95), Print (TIFF 16-bit, Adobe RGB), Instagram (1080×1350).
- Renaming templates, metadata stripping (GPS off by default), and text or PNG watermarks with position, opacity and scale.
- Background export queue with progress.

## Phase 5: masks
- Brush, linear and radial masks first. Then subject/skin masks from a local
  segmentation model (ONNX Runtime, CPU first, GPU optional), with nothing uploaded.
- Spot heal and clone for retouching.
