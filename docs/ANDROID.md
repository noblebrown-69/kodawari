# Kodawari on Android — field edit-and-post app (design)

Status: design, revised 2026-10-26. No phone code yet. Every version/spec claim below has a source link; anything
not confirmed is marked *(unverified)*.

## Use case
Noble is out in the field: shoots with the phone camera, makes a quick edit, posts immediately. Photos are born on
the phone (Samsung Camera JPEG/HEIC, maybe Expert RAW DNG). No culling on the phone. Syncing back to Aegis is a
later, optional extra.

## Target device
- **Galaxy S25 Ultra** (US model): Snapdragon 8 Elite for Galaxy, 12 GB RAM, 256 GB/512 GB/1 TB, S Pen supported
  (https://www.samsung.com/us/smartphones/galaxy-s25-ultra/ , https://www.samsung.com/sa_en/business/smartphones/galaxy-s/galaxy-s25-ultra-sm-s938bztimea/).
- **One UI 9.0 / Android 17 (API 37)**: Android 17 = API 37 (https://source.android.com/docs/setup/reference/build-numbers);
  stable One UI 9.0 reached US S25 models in Oct 2026 (https://www.sammobile.com/news/galaxy-s25s-stable-one-ui-9-0-update-reaches-more-countries/).
- Android 17 adds app memory limits based on total device RAM, more strictly enforced
  (https://developer.android.com/about/versions/17/summary). Apps targeting API 37 can't lock orientation on
  large screens (sw ≥ 600 dp) (https://developer.android.com/about/versions/17/release-notes); a phone is below that, but the UI should still resize.

## Recommendation
Build a **Qt 6 for Android edit app with a Qt Quick (QML) touch UI** over the existing C++ develop core,
split out into `kodawari-core`. It runs fully offline, and phone edits use the same develop code as the desktop,
so sidecars mean the same thing on both. Prefer QML over Widgets: Widgets are desktop-oriented
(https://doc.qt.io/qt-6/qtquick-index.html).

Core that ports as-is (from src/, ~2,250 of 6,900 lines are already free of QtWidgets): develop (sliders, curve,
clarity, crop/straighten, 16-bit pipeline), masks (gradient/brush), spot heal/clone, presets, xmp/sidecars, exporter, exif, aimask.

| Option | Offline | Reuses core | Fast native feel | Cost |
|---|---|---|---|---|
| **Qt 6 + QML (chosen)** | yes | all of it | good | medium |
| Web app/PWA | weak: needs Aegis or a WASM port of the core | partly | poor (no share-target/MediaStore depth, *(unverified)* volume keys) | low but wrong fit |
| Kotlin/Compose + NDK core | yes | core via JNI, but core uses QtCore/QtGui types | best | highest (two UIs) |
The earlier "cull over Tailscale" idea is **dropped**.

### Qt support caveat (important)
The current Qt docs (6.11 and 6.12) list **Android 9 (API 28) to 16 (API 36)**, arm64-v8a, NDK r27c
(https://doc.qt.io/qt-6/android.html , https://doc.qt.io/qt-6.11/android.html). Android 17 / API 37 is **not yet listed**.
Qt said 6.8 LTS would get Android 17 support in summer 2026 (https://www.qt.io/blog/android-15-and-16-support), and its
policy is that a spring release supports the previous fall's Android version
(https://doc.qt.io/qt-6.11/android-supported-versions-selection-guidelines.html). Plan: **target API 36, run on the
Android 17 phone** (an app targeting a lower API still runs on newer Android), and bump when Qt lists 37.

### 16 KB pages
Android 15+ devices may use 16 KB pages; native libs must be 16 KB ELF-aligned. NDK r28+ does this by default; with
r27 (Qt's NDK) add `-Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384`
(https://developer.android.com/guide/practices/page-sizes). Qt 6.10+ supports 16 KB pages
(https://www.qt.io/blog/qt-6.10-released). LibRaw/ONNX/our own .so files must all be built that way; check with
`llvm-readelf -l` on every .so in the APK.

## Phone flow
1. **Open the photo.**
   - One tap opens the newest camera shot: query MediaStore for the newest `DCIM/Camera` image
     (https://developer.android.com/training/data-storage/shared/media); needs `READ_MEDIA_IMAGES`, or the
     Photo Picker (https://developer.android.com/training/data-storage/shared/photopicker) to avoid broad access.
     Prefer the picker plus a "latest" button that uses MediaStore.
   - **Share / "Open with":** register for `ACTION_SEND` and `ACTION_EDIT`/`ACTION_VIEW` on `image/*`
     (https://developer.android.com/training/sharing/receive), so Samsung Gallery's share sheet hands the photo straight to Kodawari.
   - **Quick launch:** a launcher shortcut, "Edit latest" (https://developer.android.com/develop/ui/views/launch/shortcuts).
     A Quick Settings tile is possible later.
2. **Edit, fast.**
   - Work on a screen-size proxy (~2048 px long edge, about 4 MP) so slider previews stay interactive.
     The desktop does a full edit on a preview in about 53–78 ms on x86; ARM64 speed is *(unverified)*, so measure on the S25.
   - Tools in order: preset strip with thumbnails; exposure, warmth/tint, contrast and shadows sliders; crop and straighten;
     spot heal/clone; skin smoothing; brush mask.
3. **Export / share.**
   - Render at full resolution from the original (not the proxy), at a post-friendly size such as 2048 px long edge,
     JPEG q≈90, sRGB. Then hand it to the Android share sheet with `ACTION_SEND` and a FileProvider URI
     (https://developer.android.com/training/sharing/send).
   - Strip GPS by default, and keep camera/date EXIF as a per-profile choice (the same rules as desktop export).
   - Save the edited copy to `Pictures/Kodawari/` via MediaStore. The original is never modified.

## Formats
- **JPEG:** Qt's own decoder. **HEIC/HEIF:** decode with Android's ImageDecoder (HEIF decode is device-optional from Android 9; check `ImageDecoder.isMimeTypeSupported("image/heif")`; 10-bit needs HEVC Main10)
  (https://developer.android.com/media/platform/supported-formats) through JNI, because Qt's own HEIF plugin isn't available on Android *(unverified)*.
- **Ultra HDR** (Samsung's "Super HDR" uses it): a JPEG with a gain map. Legacy readers show the SDR base image
  (https://developer.android.com/media/grow/ultra-hdr , https://developer.android.com/media/platform/hdr-image-format).
  v1: edit the SDR base and export SDR, dropping the gain map. Later: re-encode the gain map with libultrahdr (https://github.com/google/libultrahdr).
- **Expert RAW DNG:** Samsung says it saves JPEG plus linear 16-bit DNG
  (https://www.samsung.com/jp/support/mobile-devices/professional-photography-with-galaxy-expert-raw-app/).
  Newer files use JPEG XL compression inside the DNG, which some tools can't read yet
  (https://github.com/ImageMagick/ImageMagick/issues/8387). Need a LibRaw build with JPEG XL DNG support
  (https://www.libraw.org/docs). Mark DNG as stage 5 until tested.

## Memory, speed and AI
- **Memory:** 12 GB phone, but Android 17 enforces per-app limits (see link above); query `ActivityManager.getMemoryClass`.
  A 50 MP frame at 16-bit RGBA is about 400 MB, so edit on the proxy and render the full-size image in tiles at export.
  The desktop peaked around 0.75 GB on a full 24 MP RAW decode.
- **Speed:** keep the develop pipeline on the CPU with threads; move it to the GPU (Vulkan/RHI) only if measurements demand it.
- **AI masks:** use the official `onnxruntime-android` AAR (https://onnxruntime.ai/docs/install/#install-on-android)
  on the CPU provider with a small model only. Android deprecated NNAPI in Android 15
  (https://developer.android.com/ndk/guides/neuralnetworks/migration-guide), and apps targeting 17 must declare
  `android.hardware.npu` to use NPUs (https://developer.android.com/about/versions/17/summary). Skip the NPU.

## Touch UX
- Pinch zooms and two-finger drag pans everywhere. One finger is the active tool: brush paints, heal taps or drags
  a source, crop drags handles. Two-finger tap = undo, three-finger tap = redo *(convention, our choice)*;
  there's always an on-screen undo too (50 steps).
- Long-press the image to show before/after. Brush size changes with a slider or by pinching while holding the size chip.
- **S Pen:** Qt reports stylus input as a pen-type `QPointingDevice` with pressure *(unverified on Samsung)*.
  If it works, pen = brush with pressure-controlled flow and finger = pan. That's cheap, so it's in stage 3.

## Install (sideload)
- Build a signed APK, and copy it to the phone over Tailscale/Dropbox or with `adb install`.
- Samsung **Auto Blocker** blocks non-store installs until turned off: Settings > Security and privacy > Auto Blocker
  (https://www.samsung.com/us/support/answer/ANS10003636/). Also allow "Install unknown apps" for the source app
  (https://developer.android.com/distribute/marketing-tools/alternative-distribution).
- **Android developer verification (2026):** unregistered apps still install through `adb`, or through the "advanced flow"
  (developer options, a one-time 24-hour wait). A free limited-distribution account covers up to 20 devices
  (https://developer.android.com/developer-verification/guides ,
  https://developer.android.com/blog/posts/android-developer-verification-building-a-safer-ecosystem-together).
  Store registration is currently required only in BR/ID/SG/TH, with a global rollout in 2027 or later. Recommended:
  `adb install` from Aegis over USB or wireless debugging, or a limited-distribution account if the rules reach the US.

## Licensing
Qt is LGPLv3 (https://doc.qt.io/qt-6/licensing.html). For a personal sideloaded app this is trivial. If it is ever
distributed, link Qt dynamically and allow relinking.

## Sync back to Aegis (optional, later)
- After an edit, the phone writes `Pictures/Kodawari/.kodawari/<name>.xmp` (develop settings) next to the edited copy.
- Optional "Send to Aegis": push the original, the sidecar and the edited JPEG over Tailscale to an inbox folder on Aegis,
  or into his Dropbox folder. Aegis then re-renders full quality from the original with the same sidecar.
- Conflicts (only if a photo is edited on both devices): merge field by field, newest timestamp wins, and the desktop
  wins a tie; the losing value is kept in `kodawari:history`; writes are atomic (temp file + rename); Dropbox
  "conflicted copy" files get merged and then removed.
- Older shots: an optional "edit pack" of ~2048 px previews plus sidecars from Aegis to the phone; edits come back as
  sidecars, and Aegis renders the final from the RAW.

## Privacy
Photos stay on **his phone and Aegis** (plus his own Dropbox/Tailscale if he opts into sync). The phone copies are on
his own device. The app makes no network calls unless sync is enabled. Nothing goes to GitHub or any other cloud:
test images for CI are public samples only. TODO: add image extensions and `.kodawari/` to `.gitignore` (not there yet).
Posting is his explicit act through the share sheet.

## Staged plan
| Stage | Work | Estimate |
|---|---|---|
| 0 | Install the NDK r27c and Qt 6.x Android (arm64) kits on Aegis; build a hello-world APK, check 16 KB alignment, adb-install it | 0.5–1 day |
| 1 | Split `kodawari-core` out of src/ (desktop keeps passing self-test) | 1–2 days |
| 2 | Minimal phone app: open latest, Photo Picker, share target; presets, exposure/warmth/contrast; crop/straighten; share-sheet export with GPS stripped | 4–6 days |
| 3 | Spot heal/clone, brush mask, skin smoothing, touch gestures and undo, S Pen | 4–6 days |
| 4 | HEIC via ImageDecoder, Ultra HDR SDR path, export profiles | 2–3 days |
| 5 | Expert RAW DNG (LibRaw with JPEG XL), on-device speed and memory tuning | 3–5 days |
| 6 (optional) | AI masks (ONNX CPU, small model) | 3–4 days |
| 7 (optional) | Sync back to Aegis and edit packs | 2–3 days |
Stages 0–3 give a usable field app in about 2–3 weeks.

## Toolchain on Aegis (checked 2026-10-26)
Present: `~/Android/Sdk` (cmdline-tools, platform-tools, build-tools, platforms) and JDK 17 (which Qt 6.10 requires).
Missing: the NDK and Qt for Android. They can be installed with `sdkmanager "ndk;27.2.12479018"` and Qt's installer or `aqt`. Disk: 382 GB free.

## Open questions
1. Which apps does he post to (Instagram, X, other)? That decides export sizes and aspect presets.
2. Does he shoot Expert RAW in the field, or only JPEG/HEIC? (It decides whether stage 5 is needed early.)
3. Should HDR posts stay HDR (Ultra HDR gain map) or always be SDR?
4. Install route: `adb` over USB or wireless, or a free limited-distribution developer account?
5. Is skin smoothing needed in v1, or is heal alone enough?
