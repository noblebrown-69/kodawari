# Kodawari v0.8 design: replace Lightroom (Donald, 2026-12-30)

Inputs: Noble's 7 needs (crop/rotate, lighting, filters, skin smoothing, blemishes, vignette/effects, background blur);
Russell's spec (docs/RETOUCH-SPEC-v0.8.md); the 0.7.0 audit (renders in ~/.cache/kodawari-audit/, local only).
Principles: lean C++/Qt6, CPU-first, Apache/MIT/BSD models only and small, every feature verified on real 24 MP renders
(Oct 24 bikini, Dec 24 boudoir; JPEG, so JPEG highlight handling matters), AppImage, sidecars in the subfolder (Noble's rule; copying beside the photos stays optional).

## Where 0.7.0 stands
Crop ok, lighting ok, presets good, skin smoothing ok (real frequency separation, but no texture-keep and no face protection), heal unverified
(constant-offset patch, not Poisson), effects weak (engine only, no sliders), background blur weak (320 px U²-Net mask upscaled bilinearly, which halos; Gaussian, not lens).
Likely bug: export applies spots and masks after geometry while they're stored in original coordinates.

## Milestones (ship each as a minor release, verified, AppImage)

### 0.8.0 Quick wins (small)
1. Fix the export order: run spots and masks in original coordinates, then geometry, same as the loupe. Self-test: export equals loupe render pixel-wise.
2. Crop: rotate 90° (both ways), flip H/V, aspects 2:3, 9:16 and custom plus a portrait/landscape toggle (X), overlay cycle with O (thirds, golden, diagonal, grid), 0.01° straighten slider ±45°, pixel readout and a warning under 1080 px on the short side.
3. Effects panel: vignette (amount, midpoint, roundness, feather, highlight priority, post-crop), grain (amount, size, roughness, luma-only, seeded), split tone (shadow and highlight hue and saturation, balance). Just exposing and extending what the engine already does.
4. Histogram plus clipping overlay (J).
5. Export presets: IG feed 1080×1350 q90 sRGB, IG Stories 1080×1920, X 2048 long edge, Web 2500 long edge, full JPEG, 16-bit TIFF; strip GPS by default; output sharpening for screen; filename template.

### 0.8.1 Skin and heal (medium; highest quality bar)
1. Skin smoothing v2: guided-filter frequency separation. Low band = guided filter of luminance at radius r (scaled by MP); high band kept × TextureKeep (default 70). Controls: Smoothness, Texture Keep, Radius, Even Color (pull a/b chroma toward the local median in the orange and red band). Gate: pores visible at 100% on the cheek; fine-detail ratio ≥ 0.9 at default.
2. Face protection: face-parsing ONNX (BiSeNet; MIT-licensed weights, ~50 MB, optional download) masks eyes, brows, lips and hair out of the skin mask automatically; fallback is skin-hue gating plus a protect brush.
3. Heal v2: Poisson (seamless) blend solved on the patch box with a few Jacobi/multigrid passes; stroke heal (drag a path); "Visualize spots" high-pass view; copy spots to the selected frames.
4. Dodge and burn brush (flow 5–10%), and an Under-eye preset.
5. Before/after split at 100% locked to a point.

### 0.8.2 Masks and color (medium)
1. One LocalAdjust struct shared by global and masks, so every slider works in every mask.
2. Linear and radial gradients (M, Shift+M) next to brush and AI masks.
3. HSL/Color Mixer, 8 bands × H/S/L, with cosine falloff on hue (no banding); targeted-adjust drag; B&W mixer.
4. Dehaze (dark-channel-lite), WB eyedropper, color grading wheels (shadows, mids, highlights, blending, balance).
5. Presets store a chosen subset of settings (checkboxes) and never touch crop, spots or masks unless saved with them. Add Russell's 11 looks.

### 0.8.3 Background blur v2 (large)
1. Mask edges: refine the U²-Net or person mask at full resolution with a guided filter using the photo as guide (fast, kills most halos); optional MODNet portrait matting (Apache-2.0, ~25 MB) for hair strands and lace. Soft alpha all the way through.
2. Depth: Depth Anything V2 Small ONNX (Apache-2.0, ~100 MB, optional) for graduated blur by distance; fallback is a user near/far gradient. The ground plane at her feet stays sharp.
3. Lens blur: a disc kernel in linear light with highlight boost, so lamps and water glints become discs; computed at reduced scale and upsampled, with blur size from depth.
4. Composite with background color decontamination at the edges (no rim), grain match, a focal-range control, an un-blur brush.
5. Amount 0–100 (default 35, max ≈ f/1.4).
Gate: no visible halo at 100% on the backlit-hair test (C) and arms against the sky; budget under 1.5 s for 24 MP on CPU.

### 0.8.4 Workflow to switch (medium)
History panel and snapshots, virtual copies, 2–4 frame compare, Sync and Auto Sync, Previous, Lightroom shortcuts (R, Q, M, Shift+M, K, G, D, Ctrl+Shift+C/V), full-screen cull (0–5, P, X), color labels.

### Later
RAW (LibRaw: Canon T7 CR2, S25 Expert RAW DNG, lens profiles via lensfun), real highlight recovery from RAW, vectorscope skin line, content-aware remove, color-managed display, Android field app.

## Verification for every release
Self-test green; render harness on the A/B/C photos plus 2 frames from Dec 24 with 100% crops; Russell reviews the sheets for skin, blur and heal; timings logged; AppImage launched and a real edit exported.

## Revision 1 (Russell's review, 2026-12-30 11:42), which supersedes the above where they conflict

New release order (it follows Noble's ranking; masks drive most real lighting work; sync blocks finishing a 278-frame set):
- 0.8.0 quick wins + skin-safe output sharpening + Copy/Paste settings with a picker, Sync, Auto Sync, Previous.
- 0.8.1 masks and color (the former 0.8.2).
- 0.8.2 skin and heal (the former 0.8.1).
- 0.8.3 workflow: full-screen cull, compare, history and snapshots, virtual copies, shortcuts.
- 0.8.4 background blur v2 (last, matching Noble's list).

Skin (0.8.2) changes:
- Three bands, not two. Fine band (pores, vellus hair) kept at 1.0 and never touched by default. Mid band (blotches, bumps) is reduced by Smoothness, with Texture Keep scaling what's left. Low band (tone) is where Even Tone and Even Color work. The fine-detail gate ≥ 0.9 now holds by construction.
- Radius scales with subject size: face-box width, else person-mask height. Not megapixels (pores differ 3–5× between full-length and close-up).
- Separate the bands in L* or log luma; keep the guided filter edge-aware (suit and strap edges).
- Even Color excludes lips, nipples and areolae; keep freckles, moles, beauty marks and tattoos (removing those is a heal decision).
- Body protection: person-minus-skin mask (hair, fabric, lace, stockings) plus a protect brush; the face parser covers the face only.
- JPEG gate: no 8×8 blocking in smoothed low-light areas (Dec 24). Light deblock or matched luma noise.
- Gates: fabric, hair, and lip and eye edges unchanged at 100%.
Heal: Poisson plus source auto-pick matched on texture and luminance, feathered boundary, grain match; test on the bikini line and strap marks.

Blur (0.8.4) changes:
- Fill the subject region of the background layer first (push-pull or inpaint), blur, then composite the sharp subject with soft alpha. That's the main fix for color bleed and glow.
- Focus anchor = median depth inside the person mask; blur ∝ |d − d_subject|; foreground blur off or weak by default.
- Guided-filter refine at full resolution, plus MODNet or trimap-band matting for hair and lace.
- Gates add lace and mesh (background visible through the holes), sheer stockings, and backlit hair.

Licenses to verify before adding any model (weights and training data, not just code; Everthrust is commercial):
- BiSeNet face-parsing: most weights are trained on CelebAMask-HQ, which is non-commercial, so find commercially clean weights or use the fallback (skin-hue gating plus person-minus-skin plus protect brush).
- MODNet: check the weights' own license.
- Depth Anything V2: Small only (Apache-2.0); Base and Large are CC-BY-NC.

Review: render sheets never leave Aegis. Russell reviews from written measurements (detail ratios, halo width, timings) plus Noble's own look on Aegis.

## Revision 2 (2026-12-30 12:07)
- Licenses: per Noble (relayed by Russell), Everthrust isn't commercial yet, so non-commercial model weights and training data (for example BiSeNet on CelebAMask-HQ) are allowed for now. Record each model's code, weights and training-data license in a table here so it can be revisited if Everthrust starts earning.
- Review metrics for Russell on every release: separate fine-band and mid-band detail ratios on skin; halo width in pixels at hair and lace; before/after deltas on lip and eye edges; plus blocking checks and timings.

| Model | Use | Code license | Weights / training data | Notes |
|---|---|---|---|---|
| U²-Net u2netp | subject mask | Apache-2.0 | Apache-2.0 (DUTS) | in 0.7 |
| u2net_human_seg | person mask | Apache-2.0 | check | in 0.7 |
| MobileSAM + SAM decoder | click select | Apache-2.0 | Apache-2.0 (SA-1B terms: check) | in 0.7 |
| BiSeNet face parsing | face protection | MIT | CelebAMask-HQ: non-commercial | allowed for now |
| MODNet | matting | Apache-2.0 | check weights | 0.8.4 |
| Depth Anything V2 Small | depth | Apache-2.0 | Apache-2.0 (Small only) | 0.8.4; only permitted size, Base and Large are NC |

## Revision 3
- Colour grading inside masks is deferred to 0.8.3; 0.8.1 provides colour grading globally only.

The following items are outside review input approved by Noble (2026-12-30). They do not change the scope of 0.8.1.
- (a) 0.8.2: Subject and Background mask types built from the matting mask, usable by every local adjustment. LaMa as a second removal tool for large areas (hair strands, strap marks, background distractions), next to the Poisson skin heal, which stays the default for skin.
- (b) 0.8.3: .cube 3D LUT import as presets (trilinear interpolation). The sidecar/develop record keeps a source fingerprint (size plus a fast hash) and warns when the original changed.
- (c) 0.8.4: Lens blur with a per-pixel radius from depth (CoC = k·|depth − subject median depth|, clamped), a disk gather kernel with mild specular boost, feathered at the soft subject edge, on top of the existing fill-before-blur and focus-at-subject plan. If depth is added, use Depth Anything V2 Small only (Apache-2.0; Base and Large are NC); see the license table in Revision 2.
- (d) Rejected:
  - Separate GPU preview and CPU export paths: separate paths caused the export-order bug. Keep one pipeline; if a GPU path ever comes, require a pixel-equality self-test against the CPU.
  - Rewriting on SDL+ImGui: rejected; keep the existing C++/Qt application.
  - A Windows build: rejected; the target remains Linux first (and sometimes Android).
  - Dropping RAW support or the catalog: rejected; both are core to the photographer's workflow.

## Revision 4 (0.8.2 notes for 0.8.3)
Skin smoothing in 0.8.2 is safe but mild. At the defaults, Dec 24 body regions retain mid-band texture of 0.74–0.92 and cellulite-band texture of 0.70–0.91, against targets of about 0.55 and 0.50. Fine detail stays within its floors (body at least 0.85, face at least 0.92). Heavy is currently clamped and produces the same result as the default. Freckle survival on the décolletage frame is about 73%. The skin mask is nearly empty on Oct 24 photos in hard sun.

First items for 0.8.3:
1. (a) Cellulite and mid strength that reaches the targets with per-pixel fine-floor protection, not a global clamp, so Heavy is actually stronger.
2. (b) A hard-sun skin detector fix for Oct 24.
3. (c) Freckle survival of at least 90% via blob protection that doesn't undo mid reduction.
4. (d) The LUT Amount slider plus a skin-hue warning.
5. (e) .cube import and the source fingerprint.

The LUT Amount slider blends an imported .cube look back toward the ungraded photo. The skin-hue warning appears in the develop panel when the current edit moves cheek skin hue by more than 3 degrees from the original.

- 0.8.2 preset fix: every built-in look keeps photo A cheek skin hue within 3 degrees (self-test). Eight looks got a red/orange HSL hue offset to compensate the shift from lifted blacks and toning.
- 0.8.2 LaMa: Carve/LaMa-ONNX lama_fp32.onnx (big-lama port), Apache-2.0. Used only by the Remove (background) brush; the subject is protected unless the explicit Override: allow subject box is checked.

## Revision 5 (0.8.3)
## 0.8.3: portable models, skin and LUTs
- **Portable AI models.** Put the seven ONNX models in a `models/` folder beside the AppImage (for example `dist/models/`). They travel with the AppImage in Dropbox, so nothing has to be downloaded on a fresh machine. The app names any missing model and where to put it. The Qt OpenSSL TLS backend is included in the AppImage.
- **Skin smoothing.** Four bands with per-pixel protection of fine detail. Heavy is stronger than the default instead of being clamped to it. Hard-sun skin with cool sky fill is now detected, and freckles detected on the original are blended back after smoothing.
- **.cube LUTs.** **Import .cube…** adds a 1D or 3D LUT. Imported LUTs are kept in a `luts/` folder beside the AppImage so they travel with it. **LUT amount** (0–100%) controls the strength, and the edit saves the SHA-256 fingerprint of the source file. The develop panel warns when skin hue moves more than 3 degrees.

### Known skin limitations
At the default settings, six of the seven Dec 24 body regions retain a mid band of **0.78–0.86** (the overhead glutes retain 0.965), against the target of about **0.55**. Fine detail stays above 0.85 on body defaults. Cellulite is on target on pure skin regions: **0.46** on the décolletage and **0.56** on the belly side at default (target about 0.50), and 0.28 and 0.40 at Heavy. Regions near boundaries between skin and other surfaces retain more cellulite-band texture. Median freckle survival on the décolletage is **92%** at default and 89% at Heavy.

## Revision 6 (0.8.4)
- **Matting**: MODNet photographic portrait matting (onnx-community/modnet-webnn, Apache-2.0, 25 MB) + trimap-band 3-channel RGB guided-filter refinement (guidedRefineTrimap).
- **Depth**: Depth Anything V2 Small ONNX (onnx-community/depth-anything-v2-small, Apache-2.0, 95 MB). Sign convention verified on C_orig.jpg: higher = closer (disparity), normalized to 1 = near, 0 = far.
- **Lens blur v2**: push-pull background fill under the dilated subject mask, per-pixel CoC anchored at median subject depth (or click-to-focus), 49-tap Vogel disk gather in linear RGB with specular highlight boost (> 0.88), foreground-decontaminated soft-alpha composite. Preview and export share applyLensBlur.
