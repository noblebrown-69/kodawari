# こだわり Kodawari

*Kodawari*: an uncompromising attention to detail. A lean C++17 / Qt 6 photo
culler for Linux, built around a Lightroom-style shoot workflow: import in place,
cull fast, flag, rate and label, and keep it all in XMP sidecars that Lightroom and
darktable read.

![grid](docs/screenshots/grid.png)

## 0.8.7: weak step-edge protection at heavy
- **Soft edge shoulders protected:** at heavy, body-skin step edges with L* gradient between 1.2 and 3.4 (collarbone, sternum, belly folds, strap shoulders) get a narrow 3 px / 1.2 px-feather protection, so décolletage and belly freckles stay >= 90% and edge contrast >= 85%. Face and default output are unchanged.

## 0.8.6: heavy body skin smoothing
- **Interior-skin heavy body pass:** above the default body strength (`bsm > 50` at `sm=60`), `skinSmooth3` targets the 1–4 px mid band and CIE a*/b* redness blotches on interior body skin while leaving the default strength bit-identical to 0.8.5.
- **Feathered exclusion masks:** hair strands, freckles and moles (>= 90% survival), silhouette edges, anatomical creases (>= 0.85 contrast), nipples/areolae/navel/tattoos, and bikini/tan/strap contrast edges are protected with a ~2.2 px feathered mask (and a 6.0 px wide feather for the 16–32 px cellulite band) so mask boundaries stay ring-free.
- **Fine pore protection:** at heavy, local fine-floor protection restores only the < 1 px pore band without putting 1–4 px blotches back.

## 0.8.5: pipeline hardening
- Lens blur now analyses the healed image before tone changes, keeps grain uniform across subject and background, and includes small documentation, mask-kind and portability cleanups.

## 0.8.4: background blur v2
- **Portrait matting.** Replaces 320 px U2-Net upscale with **MODNet** (modnet_photographic_portrait_matting.onnx, Apache-2.0, 25 MB) plus trimap-band 3-channel RGB guided-filter refinement for hair strands and lace.
- **Depth-aware lens blur.** Uses **Depth Anything V2 Small** (depth_anything_v2_small.onnx, Apache-2.0, 95 MB; normalized 1 = near, 0 = far) with focus anchored at median subject depth (or click-to-focus on the photo).
- **No-halo push-pull fill + disk bokeh.** Fills the background behind the dilated subject mask before blurring so subject colours never bleed into the halo; gathers with a 49-tap Vogel disk kernel in linear RGB with specular bokeh boost (> 0.88), composited with foreground colour decontamination. Preview and export share one exact pipeline.
- **Gates & timings.** Halo width 0-1 px at 100% across backlit hair (C), Dec 24 lace (d1, d3), and rim-lit Oct 24 thighs (o390, o420) against the <= 3 px target; flat backgrounds stay pixel-exact flat; 24 MP full-res renders in ~1.36 s (1400 px preview ~445 ms cold on CPU).

## 0.8.3: portable models, skin and LUTs
- **Portable AI models.** Put the seven ONNX models in a `models/` folder beside the AppImage (for example `dist/models/`). They travel with the AppImage in Dropbox, so nothing has to be downloaded on a fresh machine. The app names any missing model and where to put it. The Qt OpenSSL TLS backend is included in the AppImage.
- **Skin smoothing.** Four bands with per-pixel protection of fine detail. Heavy is stronger than the default instead of being clamped to it. Hard-sun skin with cool sky fill is now detected, and freckles detected on the original are blended back after smoothing.
- **.cube LUTs.** **Import .cube…** adds a 1D or 3D LUT. Imported LUTs are kept in a `luts/` folder beside the AppImage so they travel with it. **LUT amount** (0–100%) controls the strength, and the edit saves the SHA-256 fingerprint of the source file. The develop panel warns when skin hue moves more than 3 degrees.

### Known skin limitations
At the default settings, six of the seven Dec 24 body regions retain a mid band of **0.78–0.86** (the overhead glutes retain 0.965), against the target of about **0.55**. Fine detail stays above 0.85 on body defaults. Cellulite is on target on pure skin regions: **0.46** on the décolletage and **0.56** on the belly side at default (target about 0.50), and 0.28 and 0.40 at Heavy. Regions near boundaries between skin and other surfaces retain more cellulite-band texture. Median freckle survival on the décolletage is **92%** at default and 89% at Heavy.

## 0.8.2: heal, removal and masks
- **Skin smoothing.** Separate Face and Body smoothing amounts. Eyes, lips, brows and bright speculars are protected.
- **Poisson heal.** Spot heal blends the source with a Poisson solve and matches grain. The preview shows a fast coarse solve, then the full-resolution solve finishes in the background; export always uses the full solve.
- **Remove (background).** A brush that removes painted background objects with LaMa, stored as a non-destructive op and re-rendered on export. Skin and the subject are protected unless **Override: allow subject** is checked.
- **Subject and Background masks.** Built from the matting mask, with edge refinement, and usable by every local adjustment.
- **Looks.** Every built-in look keeps skin hue within 3 degrees on the cheek. Output sharpening stays off flat dark backgrounds.

### Known skin limitations in 0.8.2
Skin smoothing in 0.8.2 is safe but mild. At the defaults, Dec 24 body regions retain mid-band texture of 0.74–0.92 and cellulite-band texture of 0.70–0.91, against targets of about 0.55 and 0.50. Fine detail stays within its floors (body at least 0.85, face at least 0.92). Heavy is currently clamped and produces the same result as the default. Freckle survival on the décolletage frame is about 73%. The skin mask is nearly empty on Oct 24 photos in hard sun.

## 0.8.1: masks and colour
- **Shared local adjustments.** The global edit and every mask use the same set of adjustment sliders:
  exposure, contrast, highlights, shadows, whites, blacks, white balance, vibrance, saturation, skin colour,
  texture, clarity, dehaze, skin smoothing and the colour mixer. Develop settings saved by 0.8.0 still open.
- **Gradients.** **M** adds a linear gradient and **Shift+M** a radial gradient, next to brush and AI masks.
- **Colour mixer and B&W.** Eight hue bands with hue, saturation and luminance and a smooth cosine falloff.
  **Targeted** lets you drag up or down on the photo to change the luminance of the colour under the pointer.
  **Black & white** converts the photo and uses the same bands as a B&W mixer.
- **White-balance picker.** Click a neutral spot on the photo to set warmth and tint.
- **Colour grading and dehaze.** Grade shadows, midtones and highlights (hue, saturation, luminance), with
  blending and balance. Dehaze removes haze (+) or adds it (−). Colour grading inside masks is planned for 0.8.3.
- **Presets.** When saving a preset, checkboxes choose which settings it stores. Applying a preset leaves
  crop, spots and masks alone unless they were saved in it. Eleven new looks: Phoenix Sun, Pool Blue,
  Golden Hour, SI Clean, Desert Matte, Window Soft, Low Key, Hotel Night, Classic B&W mixer, Film Portra
  and Matte Lace.
- **Skin-safe sharpening.** Output sharpening leaves skin texture closer to untouched while still sharpening edges.

## 0.8: quick wins for retouching
- **Export matches the loupe.** Spots and masks are applied in the order the loupe uses, so a heal or
  mask on a cropped, straightened photo lands in the same place in the export. The self-test renders
  photo A both ways: the difference is 0.000 levels (0.7 put 217,844 pixels off by more than 8).
- **Crop tools.** Rotate 90° left or right, flip horizontal or vertical, aspect ratios 2:3, 9:16 and
  custom (w:h), **X** swaps portrait and landscape while cropping, **O** cycles the overlay (thirds,
  golden ratio, diagonals, grid), straighten in 0.01° steps, and a live output-size readout that warns
  when the short side is under 1080 px.
- **Effects panel.** Vignette amount, midpoint, roundness, feather and highlight priority; grain amount,
  size and roughness (luminance only); split toning with shadow and highlight hue and a balance slider.
  Photos edited in 0.7 look the same.
- **Histogram and clipping.** A live RGB histogram with clipped-pixel percentages; **J** paints clipped
  highlights red and clipped shadows blue.
- **Batch editing.** Copy and paste settings with a checkbox picker (Ctrl+Shift+C / Ctrl+Shift+V),
  **Sync** across the selected photos (Ctrl+Shift+S), an **Auto Sync** toggle that carries each edit to
  the other selected photos, and **Previous** (Ctrl+Alt+V). Crop, spots and masks are unchecked by
  default, so each photo keeps its own. All of it is undoable in one step. The **Batch** toolbar menu
  lists these.
- **Export presets.** IG feed 1080×1350 (q90, sRGB), IG Stories 1080×1920, X (2048 px long edge),
  Web 2500, full-size JPEG and 16-bit TIFF. GPS is removed by default and copyright is kept; screen
  output sharpening skips skin, so smoothed skin stays smooth. Batch export shows a progress bar.
- **Develop sidebar.** The section menu above the sliders jumps straight to Effects, Crop or any other
  section; the controls also scroll. Export file names use a template, by default {name}_{profile};
  {preset} is the same as {profile}. TIFF exports keep the artist and copyright too.
- Design and retoucher notes: docs/DESIGN-v0.8.md and docs/RETOUCH-SPEC-v0.8.md.

## 0.7: easier to use
- **Rate by clicking.** Every grid thumbnail and the single-photo bar show 5 stars: click one to rate,
  click the same star again to clear (keys 1–5 and 0 still work; a first-run tip says so).
  **Sort by** Rating (highest first) / Date / Name, and **Show** All / 3★+ / 4★+ / 5★ / Picks
  (Ctrl+4 toggles 4★+). Both are remembered. Ratings go to the catalog and the sidecar.
- **Plain buttons.** The toolbar is grouped Browse / Rate / Edit / Export, every control has a
  one-sentence tooltip, jargon was renamed (Blurry, Best of series, Group series, Look-alikes,
  Pick from several) and specialist controls hide behind **Advanced**. **Help > Quick tour** (or ?) lists the keys.
- **Select Person, one click.** In Edit, *Select Person* masks the person (feathered edges; the
  176 MB model downloads once with a size prompt and progress bar), plus *Select Skin* and
  *Select Background*. One-click effects with amount sliders: Smooth skin, Brighten, Warm, Sharpen,
  Blur background. *Show mask* paints a red overlay; *Refine + / −* brush adds or removes areas.
  Smooth skin is frequency-separated (fine pore texture kept, blotches evened) and only works inside
  the mask: the self-test shows 0 levels of change outside. Eyes, lips, hair and clothing are left
  alone by a skin-tone gate (hue and chroma) on top of the person mask, not by a face-parsing model,
  so very skin-coloured clothing or hair can be smoothed a little; paint it out with Refine −.
- **Presets with punch.** All presets were strengthened (tone curve, split toning, grain, vignette)
  and 6 looks added: Golden-hour glow, Clean bright commercial, Dark & dramatic, Soft matte film,
  Cinematic teal & orange, High-contrast B&W. A **Preset amount** slider (0–150%) re-applies the
  last preset at any strength; hold **\\** to see the original. A self-test checks every look moves a
  test scene by at least 6 levels.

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
- **XMP.** Can write `NAME.xmp` (Lightroom/ACR) and `NAME.EXT.xmp` (darktable), updating
  existing sidecars in place without touching develop settings or darktable history.
  Rejects are `xmp:Rating="-1"`; picks are `kodawari:Pick` (Lightroom keeps picks catalog-only).

## 0.2 additions
- **Faster 100%.** Full RAW decodes run multi-threaded (OpenMP LibRaw, 1-pass X-Trans): 8.4 s to 0.7 s
  on a 26 MP Fuji file. The loupe also prefetches the full decode after a 300 ms dwell, so zooming is instant.
- **Survey (N).** Shows the current burst or the grid selection side by side. Arrows move within the set.
- **Bursts.** Frames from one camera taken 2 s apart or less are stacked (an `n/N` badge). S collapses each stack to one frame.
- **Selection edits and undo.** Shift/Ctrl-click in the grid, then the keys apply to every selected photo. Ctrl+Z undoes.
- **Keywords and search.** Ctrl+K edits keywords (written to `dc:subject`). Ctrl+F searches name, keyword and camera.
- **Info overlay (I).** Shows camera, exposure and burst position.
- **Develop panel** beside the loupe has exposure, contrast, highlights, shadows, warmth, tint, vibrance, saturation, and
  skin saturation/brightness. `\` toggles before/after, and Ctrl+Shift+C/V copies and pastes settings.
  Develop settings are stored in the catalog and the XMP (`kodawari:Develop`).
- **Presets.** Import Lightroom/Camera Raw `.xmp` presets. Mapped settings apply, and anything not yet supported is listed.
  You can also save your own presets.
- **Export (Ctrl+Shift+E).** Profiles are Web 2048/q85, Client full/q95, Instagram 1350/q90 and Proof 1600 with a watermark
  (Print, 16-bit TIFF, added in 0.4). Output is an sRGB JPEG with metadata stripped (no GPS), and existing files are never overwritten.
  From the command line: `kodawari SHOOT --export web --out DIR` exports the picks.
- **Sidecars (Ctrl+,).** By default every folder Kodawari works in gets a hidden `.kodawari/`
  subfolder holding `NAME.EXT.xmp` for each photo (ratings, labels, picks, keywords, develop settings),
  so photo folders stay clean. Existing Lightroom/darktable `.xmp` files next to photos are read and
  imported, never modified, and their develop settings carry into the subfolder sidecar.
  Other modes: *next to the photo* (Lightroom compatible), *separate mirror folder*, *off* (catalog only).
  **Sidecars → Lightroom** (toolbar) or `--sidecars-beside FOLDER` copies sidecars next to the photos on demand.
  Per run: `--sidecars subfolder|beside|off|mirror:DIR`. Photos themselves are never written.

![survey](docs/screenshots/survey.png)
![loupe](docs/screenshots/loupe.png)

## 0.3 additions
- **Library sidebar (Tab).** Recent folders (last 10), collections and smart albums, and a folder tree.
  Folders and collections open unfiltered; a smart album restores its saved filter.
- **Collections and smart albums.** Right-click → *Add to collection*; *Save as smart album…* stores the
  current filter bar across the whole catalog. Both live in the catalog (schema v3).
- **Filter bar and sort.** Flag, rating, colour label, keyword, camera, focus (sharp/soft) and search
  (name, keyword, camera, lens). Sort by capture time, name, rating or sharpness.
- **Colour labels 6–9** (red, yellow, green, blue as in Lightroom); purple from the right-click menu.
- **RAW+JPEG pairs** show as one frame with a `RAW+JPG` badge; ratings, flags, labels and keywords go to both.
- **Find Similar (F).** A 64-bit perceptual hash (dHash); frames within 12 bits are shown. Esc or F clears.
- **Sharpness score** (0–100, best 1/25 tile of the thumbnail by Laplacian variance) in the loupe caption,
  a `BLURRY` badge under 40, a focus filter, and **Z** zooms to 100% at the sharpest spot.
  Analysis costs about 0.6 ms per photo in the background.
- **Lens** in the overlay and search. **Watch folder:** new photos in the open folder appear within ~1.5 s,
  keeping your place and undo history.
- **Develop:** a 5-point tone curve (blacks, darks, mids, lights, whites), clarity and texture,
  straighten (auto-crop, no empty corners) and per-side crop. Processing runs at 16 bits per channel;
  exports from RAW decode at 16 bits and are only reduced to 8 bits when the JPEG is written.
- **Export:** long edge, JPEG quality, output sharpening and a file-name template
  (`{name} {date} {seq} {profile} {rating}`) are editable and remembered per profile.
- **Memory:** preview and full-resolution caches have byte budgets (192 MB and 256 MB) and full RAW
  decodes run one at a time. All decodes share a 1.5 GB budget; worker pools are fixed (thumbnails 4,
  analysis 2, previews 3, export 2), and heal copies only the box around each spot. The self-test opens
  447 photos and makes 50 heal clicks on a 24 MP image, and fails if peak RSS reaches 2.5 GB.

![library](docs/screenshots/library.png)
![develop](docs/screenshots/develop.png)

## 0.4 additions
- **Crop on the photo (R).** Eight handles plus drag-to-move, rule-of-thirds guides and an aspect lock
  (free, 4:5, 1:1, 3:2, 16:9). **Ctrl+drag** along a horizon or vertical to straighten. Enter or Esc finishes.
- **Point curve.** 2–8 points (monotone, no overshoot) in the develop panel. Double-click or right-click removes a point.
- **Local adjustments.** Radial and linear masks with on-image handles, each with its own exposure, shadows and clarity,
  plus feather and invert.
- **Skin smoothing.** Frequency separation limited to skin tones, so eyes, hair and fabric keep their texture.
- **Auto WB and Auto tone.** Auto WB neutralises near-neutral mid-tones (a grey-world fallback); warmth ±100 is
  now a ±40% red/blue gain, so tungsten casts are corrected without hitting the limit.
- **Presets.** Ten built-in starting looks (Bright & airy, Warm skin, Moody low-key, Clean beach, Soft glow,
  Golden hour, Film matte, Pool blue, Classic B&W, Skin retouch). The preset browser shows each look on the current
  photo, with a large preview on hover. Presets never change a photo's crop.
- **Sync settings (Ctrl+Shift+S)** across the selection by group: light, curve, colour, presence, crop, masks. One undo step.
- **Export.** A PNG logo watermark (9 positions, size as % of the long edge, opacity); a **Print** profile that writes
  full-size 16-bit TIFF with an embedded Adobe RGB (1998) profile; and **All picks (ignore filters)** for batch export.

![crop](docs/screenshots/crop.png)
![masks](docs/screenshots/masks.png)
![presets](docs/screenshots/presets.png)

## 0.5 additions
- **Brush masks** (+ Brush): paint on the photo, Alt or right-drag erases. Brush size, feather and flow; per-mask
  density and an optional **edge-aware auto mask** that stops at colour edges. A tinted overlay (O) shows the mask.
  Each stroke is one undo step.
- **Spot heal and clone (H).** Click a blemish to heal it from an automatically chosen source, or drag from the spot
  to pick the source yourself. Heal matches the surrounding colour, Clone copies exactly. Size, feather and opacity;
  click a spot to select it, drag its dashed source circle, Delete spot / Clear spots. Up to 500 spots per photo,
  stored in original-image coordinates, so crop and straighten don't move them.
- **Zoom while healing or brushing.** Wheel or pinch zooms at the cursor, +/- zoom in steps, Z toggles fit and 1:1.
  Pan with middle-drag, or hold Space and drag. A navigator shows the visible area. The brush circle stays the
  same size in image pixels, and a zoomed view renders from the full-resolution decode.
- **AI masks** (+ AI): Select subject, Select person, Select skin, Select background. Small local U²-Net models run by
  ONNX Runtime on the CPU (about 0.1 s for subject, 0.2 s for person at 320 px); nothing is uploaded. The models are
  fetched on first use into `~/.cache/kodawari/models` (4.6 MB subject, 176 MB person) and checked by SHA-256.
  Skin is the person mask limited to skin tones; background is the inverted subject.
- Every mask type (radial, linear, brush, AI) now has exposure, shadows, clarity, **warmth** and **saturation**, plus
  invert. Up to 16 masks per photo, stored in the catalog and the XMP sidecar like the rest of the develop settings.
- Fix: closing a window while previews were still decoding could crash.

![brush](docs/screenshots/brush.png)
![ai-mask](docs/screenshots/ai-mask.png)
![heal](docs/screenshots/heal.png)

## 0.6 additions
- **Click to select** (+ AI → Click to select): click any object and a local MobileSAM encoder plus SAM decoder
  turns it into a mask (first click on a photo ~0.3 s, later clicks 12–16 ms). Click again to move the point.
- **Masks follow the photo**: brush and gradient masks are stored in original-image coordinates, so changing the
  crop or straighten afterwards no longer shifts them (old catalogs are migrated).
- **WebP read by content**: a WebP file saved with a `.jpg` name now opens (libwebp, optional at build time).
- **Cull hints (suggestions only, never ratings)**: the Suggest box shows *Blinks (eyes closed)* or *Best of each
  burst*. Blinks uses a small face detector (YuNet, MIT, 0.2 MB) and an open/closed-eye classifier (Apache-2.0,
  46 KB) on the cached thumbnails, so faces narrower than ~40 px in the thumbnail are skipped. Best of burst picks
  the sharpest frame with no blink. BLINK and BEST badges appear on the grid; nothing is rated or flagged for you.
- New presets: Sun-kissed swim, Bright beach high-key, Window-light glow, Low-key portrait.
- Self-test now checks brush speed: a 2,000-dab stroke at 2048 px takes ~0.12 s.

![click-select](docs/screenshots/click-select.png)

## Performance (0.4.0, Aegis: 24 threads, release build)
| Run | Files | Decoded | Thumbnail median / p95 | Loupe preview median / p95 | Peak RSS |
|---|---|---|---|---|---|
| Public samples (12 JPEG + ARW, CR3, RAF) | 15 | 100% | 5 / 41 ms | 8 / 36 ms | 150 MB |
| Read-only run on a real library (JPEG/PNG) | 26,778 | 99.99% | 43 / 58 ms | 79 / 114 ms | 309 MB |

Analysis (sharpness + hash) takes 0.6 ms per photo. The library run changed 0 files and created 0 `.kodawari`
folders (checked by a before/after snapshot of every path, size and mtime). Of the 3 files that did not decode,
an independent check (Pillow) also fails on 2: one damaged JPEG and one that has no image signature. The third
was a WebP image saved with a `.jpg` name; since 0.6 WebP is detected by content (libwebp) and it decodes. Re-run with 0.6.0: 26,776 of 26,778 decode (99.99%); 2 remain undecodable, one a damaged 42 MB JPEG. Thumb median 43 ms (p95 59), loupe preview median 79 ms (p95 114). A develop pass with a point curve, 2 masks and skin smoothing takes 53 ms at 2048 px (78 ms with the 0.5 mask engine).

## Build and run
```
cmake -S . -B build -G Ninja && cmake --build build
build/kodawari /path/to/shoot          # or use Open folder…
build/kodawari --self-test             # headless checks (+ sample RAWs if present)
tools/fetch_samples.sh                 # public CC0 RAWs into $HOME/kodawari-samples
tools/fetch_onnxruntime.sh             # optional: ONNX Runtime (MIT) for AI masks, into tools/cache
tools/build_appimage.sh                # dist/Kodawari-x86_64.AppImage
```
Other flags: `--catalog FILE`, `--view grid|loupe|compare|survey`, `--sidecars MODE`, `--export PROFILE --out DIR`, `--screenshot PNG`,
`--bench DIR…` (read-only timing that prints aggregate numbers only), `--render-icon PNG`.

LibRaw 0.21.4 is vendored in `third_party/` and linked statically. See CREDITS.md.
