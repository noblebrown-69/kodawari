# Kodawari v0.8: Russell's retoucher spec (2026-12-30)

The genre is swim (hard Phoenix sun, pool, desert) and boudoir (window light, hotel rooms, LED panels). The rule throughout: skin stays real, with pores visible at 100%. No plastic.

## (1) What "Lightroom-or-better" means for each of the 7

### 1. Crop and rotate
- Aspect presets: Original, 4:5 (IG feed), 1:1, 9:16 (Stories), 2:3, 16:9, and custom. A key toggles portrait/landscape without losing the crop.
- Overlays: thirds, golden ratio, diagonal, and a fine grid while rotating. Cycle them with O.
- Straighten tool: draw a line along the horizon or a door frame and it levels. Also auto-level and a ±45° slider in 0.01° steps.
- Constrain to image: no transparent corners when rotating.
- Non-destructive: a later re-crop can still reach the full frame.
- Flip H/V and rotate 90°. Batch rotate across selected frames.
- Better than Lightroom: a live pixel-dimension readout, and a warning when the crop drops below 1080 px on the short side.

### 2. Lighting
- Must have: Exposure ±5 EV, Contrast, Highlights, Shadows, Whites, Blacks, Temp in Kelvin and Tint, a white-balance eyedropper, Texture, Clarity, Dehaze, Vibrance and Saturation.
- Highlight recovery has to be real. Phoenix noon blows out sand, white suits and shoulders, so pulling Highlights must bring back RAW detail without turning skin grey and muddy.
- Tone curve: parametric (highlights, lights, darks, shadows) and point curve, on RGB and on each R/G/B channel.
- HSL color mixer: 8 bands, with hue, saturation and luminance for each. Orange and red carry skin, so those bands need smooth falloff with no banding. Include a targeted-adjust picker so dragging on skin moves orange luminance.
- Color grading: wheels for shadows, midtones and highlights, with Blending and Balance.
- Masked local adjustments: linear gradient, radial, brush, and the Select Person masks (person, skin, background, and ideally face). Every slider above has to work inside any mask. Most real lighting work is local.
- Clipping overlay (J key, red and blue) and a live histogram.
- Better than Lightroom: a vectorscope with a skin-tone line, so skin warmth can be checked objectively.

### 3. Filters and presets
- A preset stores any subset of settings, picked with checkboxes when saving. Applying a preset never touches crop, spot heals or masks unless they were saved in it.
- Each applied preset gets an Amount slider from 0 to 150%.
- Hover a preset to preview it on the image before applying.
- Import and export presets. Bonus: read Lightroom .xmp presets, at least Basic, HSL, curves, grading, vignette and grain.

### 4. Skin smoothing (the most important one to get right)
- Use frequency separation, not blur: smooth the low-frequency color and tone blotches, and leave the high-frequency texture (pores, fine hair) alone.
- Controls:
  - Smoothness: how much tone is evened out.
  - Texture Keep: 0 to 100, default about 70.
  - Detail Size: the transition frequency in pixels, scaled to the image's megapixels.
  - Even Color: cuts redness and blotchy hue variation in the orange and red bands.
- Apply it only through the skin mask, with a brush to add to or subtract from it. Lips, eyes, brows, nipples, hair and fabric are protected automatically.
- Keep the default subtle. On a 100% crop of the cheek, pores must still show. If it looks like a phone beauty filter, it fails.
- Also needed: a dodge and burn brush at low flow (5–10%), and an under-eye preset (lift shadows, light smoothing, no texture loss).
- Better than Lightroom: a before/after split at 100% that stays locked on the face.

### 5. Blemish removal
- Heal (blends with matched texture) and Clone modes, with size, feather and opacity.
- The tool picks a source automatically, and the source circle can be dragged. The H key hides the overlays.
- Click to fix a spot. Drag to paint out a stroke, such as a stray hair, bikini line, strap mark or tan-line edge.
- Visualize Spots: a high-pass view for finding dust and blemishes.
- It must hold up at 100% with no smudges or halos. Every spot stays editable, and spots can be copied to other frames of the same pose.
- Better than Lightroom: a conservative content-aware remove for larger objects, like a towel or an outlet. It must never invent anatomy.

### 6. Vignette and effects
- Post-crop vignette: Amount, Midpoint, Roundness, Feather, plus a Highlight Priority mode so blown sky doesn't turn grey.
- Grain: Amount, Size and Roughness. It must be luminance-only and look like film, not digital noise.
- Noise reduction for luminance and color, each with a Detail slider.
- Sharpening: Amount, Radius, Detail, and a Masking slider with an Alt-key preview of the mask, so skin isn't sharpened.
- Black-and-white conversion with a per-color B&W mixer. Boudoir uses it a lot.

### 7. Background blur
See section 3 below.

## (2) Must-have presets and looks
Every preset leaves crop, spot heals and masks alone, and every one works with the Amount slider.

### Swim
- **Phoenix Sun:** Highlights −60, Shadows +30, Whites −10, Temp +200K, orange Saturation −5 and Luminance +8, Dehaze +5, Clarity 0. Clean and warm with no crunch.
- **Pool Blue:** aqua and blue Saturation +15 with hue shifted toward cyan, orange Luminance +10, and a touch of contrast. The water pops and skin stays warm.
- **Golden Hour:** Temp +500K, Tint +5, highlights graded amber, shadows slightly teal, Vibrance +10, and a soft roll-off at the top of the curve.
- **SI Clean:** neutral and bright. Exposure +0.3, Contrast +10, Vibrance +10, a light S-curve, and no Clarity on skin.
- **Desert Matte:** blacks lifted to about 8% on the point curve, Saturation −10, warm midtones, Grain 15.

### Boudoir
- **Window Soft:** Contrast −10, Highlights −30, Shadows +20, warm white balance, orange Luminance +5, Vignette −10. Airy and gentle.
- **Low Key:** Exposure −0.5, Blacks −20, Shadows −10, Contrast +15, Vignette −25, warm skin and deep shadows. This is the Horst look.
- **Hotel Night:** white balance corrected from about 3200K but left slightly warm, shadows graded teal-blue, highlights amber, Grain 20.
- **Classic B&W:** orange +15 and red +10 in the B&W mixer so skin glows, Contrast +20, Grain 25 at Size 25. The Newton and Ritts look.
- **Film Portra:** warm, gentle curve, lifted shadows, a slight green shift in the shadows, Saturation −8, Grain 20.
- **Matte Lace:** lifted blacks, low contrast, Saturation −15 on everything except red. Good for black lingerie.

## (3) Background blur
- **Target:** it should look like an 85mm at f/1.8–2.8, with believable optical falloff, not a phone portrait-mode cutout.
- **Depth:** blur builds with distance. The ground at her feet and anything at her depth stays sharp. Use a depth estimate, or a near/far gradient the user draws. A flat, uniform blur behind a sharp cutout fails.
- **Hair:** use a soft alpha matte, not a hard binary mask. Loose strands and flyaways should fade into the blur, never get chopped off or haloed. Test with backlit hair against the sky.
- **Fabric:** lace, mesh, sheer stockings and chiffon must show the blurred background through their holes while the threads stay sharp.
- **Edges:** no halo, glow or sharp rim of background color. Provide a Refine Edge brush with Radius and Shift Edge, plus a mask overlay view.
- **Bokeh:** blurred highlights such as lamps or sun on water should turn into soft discs, not smears. Use a lens-blur kernel, not a Gaussian.
- **Grain match:** add matching grain to the blurred area so it isn't smoother than the subject.
- **Strength:** one Amount slider from 0 to 100, defaulting to about 30–40, with a maximum around f/1.4. Most frames want subtle separation, because the location is a character and should stay readable.
- **Extras:** a Focal Range control that blurs only beyond a set distance, and a brush that removes blur from props she touches, such as a pool edge, chair or bed.

### Interior-skin metric and exclusion masks (0.8.6)
- **Target scope:** the heavy-body mid-band target (**0.40–0.45**, 1–4 px band, after/before RMS ratio) applies **only to interior skin** (blotches, redness, and uneven texture). Default body strength (`sm=60;bsm=50`, `body <= 0.30`) is unchanged and bit-identical to 0.8.5.
- **Excluded from both smoothing and measurement (feathered ~2–3 px, no hard step ring):**
  - Hair strands (thin dark / low-warmth linear ridges).
  - Freckles and moles above the size and contrast threshold (survival **>= 90%**).
  - Silhouette edges and anatomical creases such as the glute crease and hamstring line (contrast **>= 0.85**).
  - Tattoos, nipples and areolae, and the navel.
  - Bikini, tan, and strap lines: protect the narrow contrast edge itself, not the redness next to it.
- **Boundary ring rule:** every exclusion mask is feathered by ~2–3 px (2.2 px Gaussian for mid-band and CIE a*/b* chroma; 6.0 px wide feather for 16–32 px cellulite) so there is no visible ring of texture at the mask boundary (boundary mid ratio stays monotonic between smoothed interior and excluded feature, overshoot < 1.0).
- **Coverage rule:** report interior-skin coverage (% of region skin counted as interior) alongside every ratio. Flag any region under **50%** as `insufficient coverage`, not a pass.

### Weak step-edge protection (0.8.7)
- **Problem fixed:** at heavy, the décolletage and belly lost freckle contrast (0.881, floor 0.90) and edge/crease contrast (0.799 and 0.791, floor 0.85). The loss sat on soft shoulders of collarbone, sternum and belly-fold edges whose L* gradient (sigma 2) is between about 1.2 and 3.4, below the 0.8.6 step-edge threshold of 3.4.
- **Fix, by protecting more:** heavy body skin adds a narrow protection for weak step edges. Gradients from 1.2 up to 3.4 get a 3 px max-dilation and a 1.2 px feather, merged into the exclusion with `max`, so protection stays on the edge instead of spreading the 2.2 px halo into interior skin. It is applied on body skin only (weighted by `1 - face`), so the face is unchanged.
- **Unchanged:** the 0.8.6 thresholds (hair 4.8, step edge 3.4) stay, so the 8x8 synthetic blotch test keeps its meaning; the synthetic blotch gradient stays below 1.2. Default strength (`body <= 0.30`) is bit-identical to 0.8.6 and 0.8.5.
- **Accepted as is (Russell, 2026-12-31):** outdoor back interior mid 0.60-0.63; near-camera hand uses click-to-focus; slight softening of small wet glints at heavy.
- **Result at heavy:** décolletage freckles 0.984, edge 0.951; belly freckles 0.924, edge 0.852. Interior mid rises to 0.576 (décolletage) and 0.561 (belly), the cost of the extra protection.
- **Floors that still hold at heavy:** fine face **>= 0.85**, fine body **>= 0.85** (default >= 0.80), cellulite **>= 0.25** (~0.30 at heavy), low band **>= 0.95**, fabric **0.98–1.03**, and speculars / water droplets preserved.

## (4) Things that would block switching
1. **Batch editing:** Sync Settings across selected frames, Copy and Paste with a checkbox picker, Auto Sync, and Previous (apply the last frame's settings).
2. **Library and culling:** import by date folder, star ratings, pick and reject flags, color labels, and filters on all of them. A full-screen cull view rated from the keyboard (0–5, P, X, arrow keys), a compare view of 2 to 4 frames, a 100% loupe, and fast previews. He culls 500+ RAWs per shoot, so culling speed alone can block the switch.
3. **Comparing and undo:** before/after split and toggle (backslash key), virtual copies, history, and snapshots.
4. **RAW support:** Canon T7 CR2 files and Samsung S25 Ultra Expert RAW DNGs, with lens profiles for the 18–55mm kit lens and the phone's distortion and vignetting corrections.
5. **Export presets:**
   - IG feed: 1080×1350 JPEG, quality 90, sRGB, screen sharpening.
   - IG Stories: 1080×1920.
   - X: 2048 px on the long edge.
   - Web portfolio: 2500 px on the long edge.
   - Client gallery: full-resolution JPEG.
   - Archive: 16-bit TIFF.

   Also: strip GPS by default, keep copyright, filename templates, an optional watermark, and batch export with a progress bar.
6. **Sidecar XMP files** beside the RAWs, so edits move with the files and aren't trapped in a database. Dropbox/Everthrust is the archive.
7. **Lightroom-like shortcuts:**
   - R crop, Q spot heal, M gradient, Shift+M radial, K brush.
   - G grid, D develop.
   - Ctrl+Shift+C/V copy and paste settings, Ctrl+Z undo.
8. **A color-managed display.**

## (5) Russell's edit order for one shot
1. Cull with stars and flags, and develop only the 20–40 picks.
2. Lens corrections, then crop and straighten.
3. White balance off sunlit skin or a grey card.
4. Exposure for skin midtones, then Highlights and Whites for sand, suit and sky, then Shadows and Blacks.
5. Apply the look preset and lower its Amount to taste.
6. HSL: skin first (orange and red), then the environment (aqua, blue).
7. Local masks: Select Person lift of +0.2 to +0.3 EV, a background gradient or burn, and a radial lift on the face.
8. Skin smoothing through the skin mask, then dodge and burn.
9. Spot heal blemishes, then remove distractions.
10. Background blur, only if the frame needs separation.
11. Vignette, grain, sharpening with masking, and noise reduction.
12. Check the before/after at 100% on the face and edges, sync to the set, and fix exposure frame by frame.
13. Export with the presets.

## Open item
Confirm with Noble whether testing may use his real RAWs from Dropbox/Everthrust or should use public sample RAWs. Russell hasn't cleared his photos for that.
