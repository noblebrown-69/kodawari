# Kodawari roadmap

## Phase 1: cull (done in 0.1)
Import in place, SQLite catalog, embedded previews + disk thumbnail cache, grid,
loupe, compare, 100% zoom, Lightroom keys, filters, XMP sidecars for Lightroom and darktable, AppImage.

Done in 0.2: sidecar policy (`.kodawari/` subfolder by default; beside/mirror/off; copy-beside on demand), survey view, burst stacks, keywords, search, multi-select, undo,
EXIF info overlay, a multi-threaded full decode with dwell prefetch, basic develop, ACR preset import, and export profiles.

Still open (culling):
- Similar-photo grouping beyond bursts (a dHash "Find Similar", as in LightCraft).
- Face/eye-open and sharpness checks (a local model, CPU, nothing uploaded).
- Collections and smart albums (saved searches), a folder tree, RAW+JPEG pairing, and watch folders.
- Lens and focal length in the overlay (needs EXIF beyond what the catalog has now).

## Phase 2: develop (sliders in 0.2; tone curve, clarity/texture, crop/straighten and a 16-bit pipeline in 0.3)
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

## Phase 4: export (profiles, metadata stripping, watermark, background export in 0.2; editable size/quality, rename templates, output sharpening in 0.3)
- Export profiles: Web (long edge 2048, sRGB, q85), Client (full size, q95), Print (TIFF 16-bit, Adobe RGB), Instagram (1080×1350).
- Renaming templates, metadata stripping (GPS off by default), and text or PNG watermarks with position, opacity and scale.
- Background export queue with progress.

## Culling, done in 0.3
RAW+JPEG pairing, library sidebar, collections and smart albums, filter bar and sort, colour labels 6–9,
Find Similar (dHash), sharpness score with zoom-to-focus, lens info, watch folder.

## Done in 0.4
Crop handles with an aspect lock and a straighten line, a 2–8 point curve, radial and linear masks
(exposure, shadows, clarity), skin smoothing, Auto WB and Auto tone, 10 built-in presets with a hover-preview
browser, sync by group, PNG watermarks, the Print profile (16-bit TIFF, Adobe RGB) and all-picks export.

## Done in 0.5
Brush masks (paint/erase, size, feather, flow, density, edge-aware auto mask, overlay), spot heal/clone with an
automatic or dragged source, mask warmth and saturation, up to 16 masks, and AI masks (subject, person, skin,
background) from local U²-Net ONNX models on ONNX Runtime (CPU), fetched on first use.

## Done in 0.6
Click-to-select masks (MobileSAM), masks stored in original-image coordinates, WebP by content, blink and
best-of-burst suggestions (never auto-rating), four portrait/beach presets, brush speed self-test.

## Done in 0.7
- Click-to-rate stars, Sort by rating, Show 3★+/4★+/5★/Picks, Ctrl+4.
- Toolbar grouped Browse/Rate/Edit/Export, tooltips everywhere, Advanced toggle, Quick tour (?).
- Select Person/Skin/Background with one-click Smooth skin, Brighten, Warm, Sharpen, Blur background; red mask overlay; refine brush; model download with progress.
- Stronger presets (split toning, grain, vignette), 6 new looks, Preset amount 0–150%, hold \\ for before; preset strength self-test.

## Still open
- Face parsing (exclude eyes/lips/hair exactly) instead of the skin-tone gate.
- An on-image curve editor (0.4's point curve lives in the develop panel); not cheap, deferred.
- Blink hints work on thumbnails, so small faces in group shots are skipped.
- AI masks run on the CPU; the RTX GPU is unused (the CUDA ONNX Runtime build is 245–450 MB).
- Spot and brush edits on a multi-photo selection apply to every selected photo, as the sliders do.
- A native TOML preset file format (built-in presets live in code; user presets are ACR `.xmp`).
- TIFF compression (0.4 writes uncompressed baseline TIFF, about 6 bytes per pixel).
- Peak memory during a full 24–26 MP RAW decode is ~0.75 GB (LibRaw working buffers).

## Phase 5: masks
- Brush, linear and radial masks first. Then subject/skin masks from a local
  segmentation model (ONNX Runtime, CPU first, GPU optional), with nothing uploaded.
- Spot heal and clone for retouching.
