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
     blemish heal/clone (v1). Brush mask later; no skin smoothing.
3. **Export / share.**
   - Render at full resolution from the original (not the proxy), at the chosen IG/X preset (see Export presets),
     JPEG q≈90, sRGB. Then hand it to the Android share sheet with `ACTION_SEND` and a FileProvider URI
     (https://developer.android.com/training/sharing/send).
   - Strip GPS by default, and keep camera/date EXIF as a per-profile choice (the same rules as desktop export).
   - Save the edited copy to `Pictures/Kodawari/` via MediaStore. The original is never modified.

## Formats
- **JPEG:** Qt's own decoder. **HEIC/HEIF:** decode with Android's ImageDecoder (HEIF decode is device-optional from Android 9; check `ImageDecoder.isMimeTypeSupported("image/heif")`; 10-bit needs HEVC Main10)
  (https://developer.android.com/media/platform/supported-formats) through JNI, because Qt's own HEIF plugin isn't available on Android *(unverified)*.
- **HDR, decided for Noble:** in plain words, some Samsung shots carry hidden extra brightness data for HDR screens,
  and Instagram/X don't reliably show it, so Kodawari **edits and exports a normal (SDR) photo that looks the same everywhere**.
  Technically: Samsung "Super HDR" uses the Ultra HDR format, a JPEG with a gain map; legacy readers show the SDR base
  (https://developer.android.com/media/grow/ultra-hdr , https://developer.android.com/media/platform/hdr-image-format).
  We edit the SDR base and drop the gain map on export.
- **Colour (so exports don't look flat):** read the embedded ICC profile (sRGB or Display P3 *(that Samsung tags P3
  is unverified; handle both)*), edit in a wide internal space, and convert to **sRGB with an embedded sRGB profile** on export.
  Instagram converts other colour spaces to sRGB anyway
  (https://developers.facebook.com/docs/instagram-platform/instagram-graph-api/reference/ig-user/media/), so doing it
  ourselves avoids a second, uncontrolled conversion. Test: the same image exported from Gallery and from Kodawari should match side by side.
- **Expert RAW DNG:** late and optional. Noble shoots with the regular Samsung camera app. (If ever needed, newer
  Expert RAW DNGs use JPEG XL inside, https://github.com/ImageMagick/ImageMagick/issues/8387 , and need a LibRaw build that supports it.)

## Export presets (Instagram and X)
| Preset | Size | Format | Limit (source) |
|---|---|---|---|
| IG portrait 4:5 | 1080×1350 | JPEG q90, sRGB | IG keeps up to 1080 px wide, ratio 1.91:1–4:5 (https://help.instagram.com/1631821640426723/); 8 MB max via API (https://developers.facebook.com/docs/instagram-platform/instagram-graph-api/reference/ig-user/media/) |
| IG square 1:1 | 1080×1080 | JPEG q90 | same |
| IG story 9:16 | 1080×1920 | JPEG q90 | 9:16 recommended, 8 MB (same API page) |
| X landscape 16:9 | 1600×900 | JPEG q90 | images ≤ 5 MB (https://docs.x.com/x-api/media/quickstart/best-practices) |
| X portrait 4:5 | 1080×1350 | JPEG q90 | ≤ 5 MB; that X shows 3:4–2:1 uncropped is from third-party guides *(unverified from X)* |
The exporter checks the file size and steps quality down (90→85→80) if a file would exceed the cap. At these sizes,
q90 should land around 0.5–1.5 MB *(estimate)*. GPS is stripped by default.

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

## Install (as wireless as possible)
**Recommended: a Google Play internal testing track, private to Noble.**
- Play Console account: **US$25 one-time**, with ID verification, and personal accounts must verify an Android device
  through the Play Console app (https://support.google.com/googleplay/android-developer/answer/6112435).
- **Internal testing:** up to 100 testers added by email list; builds are usually available within seconds; no
  testing requirement to use it; and internal tracks are exempt from the Data safety section
  (https://support.google.com/googleplay/android-developer/answer/9845334 ,
  https://support.google.com/googleplay/android-developer/answer/14151465). Noble adds his own Google account,
  opens the opt-in link once, then installs and updates from the Play Store like any app, fully wireless.
- **A public store listing is optional:** a personal account created after 13 Nov 2023 needs a closed test with
  **12 testers opted in for 14 consecutive days** before production access (answer/14151465 above). Not needed for his own use.
- **Build:** Qt produces signed AABs (`-DQT_ANDROID_SIGN_AAB=ON`) for Play (https://doc.qt.io/qt-6/android-publishing-to-googleplay.html).
- **Developer verification:** apps distributed via Play are registered automatically
  (https://developer.android.com/developer-verification/guides).
- **Data safety form:** required only for a production listing. Our answer would be "no data collected or shared",
  since the app has no network calls unless sync is on (https://support.google.com/googleplay/android-developer/answer/10787469).
- **Privacy:** the Play upload contains app code only, never photos.

**Alternative: Samsung Galaxy Store** via Seller Portal (https://seller.samsungapps.com/). It needs app review;
fees and beta-testing options are *(unverified)*. It's not worth it over Play internal testing.

**Fallback: sideload.**
- Copy the APK through Dropbox, or install wirelessly with `adb pair` / `adb connect` over Wi-Fi or Tailscale
  (https://developer.android.com/tools/adb#connect-to-a-device-over-wi-fi).
- Samsung **Auto Blocker** must be off (Settings > Security and privacy > Auto Blocker,
  https://www.samsung.com/us/support/answer/ANS10003636/), and "Install unknown apps" allowed for Dropbox
  (https://developer.android.com/distribute/marketing-tools/alternative-distribution).
- Unregistered APKs still install through adb, or through the 2026 "advanced flow" (one-time 24-hour wait)
  (https://developer.android.com/blog/posts/android-developer-verification-building-a-safer-ecosystem-together).

## Emulation on Aegis
- **Checked 2026-10-26:** `/dev/kvm` exists and `user` is in the `kvm` group; the CPU has virtualisation
  (24 threads with vmx/svm); 30 GB RAM; 382 GB disk free. Not installed yet: `emulator` (37.2.12) and any system image.
- **Images available** (`sdkmanager --list`): Android 36/36.1 Google APIs and Play images, including **16 KB page-size**
  `ps16k` variants, and `android-37.2;google_apis_playstore_ps16k;x86_64` (Android 17). The Android 17 16 KB x86_64 image
  is **~2.46 GB**, so it isn't downloaded yet, pending approval. Recommended: that image, which tests API 37 and 16 KB pages at once.
- **Acceleration:** KVM on Linux (https://developer.android.com/studio/run/emulator-acceleration). Runs headless
  from the command line (https://developer.android.com/studio/run/emulator-commandline).
- **"S25-like" AVD:** a custom hardware profile at 1440×3120, ~500 dpi, 12 GB RAM configured (`hw.ramSize=12288`,
  capped by the host's 30 GB), arm64 app code via the x86_64 image's ARM translation *(unverified for Qt .so files; build an x86_64 ABI too for the emulator)*.
- **Can't be emulated:**
  - Snapdragon speed: emulator timings are not phone timings.
  - S Pen pressure.
  - The real Samsung camera, Gallery, One UI and Auto Blocker.
  - Samsung's HEIC/Super HDR output exactly as the phone writes it.
  - Real thermal throttling.
- **Test images:** only **public sample photos** (e.g. the repo's existing public samples, or CC0 test images),
  pushed with `adb push` into `/sdcard/DCIM/Camera` and then a media scan. **Never Noble's photos.**
- **Smoke test** (scripted, `tools/android-smoke.sh` later):
  1. Boot the AVD headless and `adb install` the app.
  2. Push 3 public JPEGs, 1 HEIC and 1 P3-tagged JPEG.
  3. Launch "Edit latest" via the shortcut intent and check that the newest image opens.
  4. Apply a preset, exposure +0.5, a 4:5 crop and one heal tap via `adb shell input`.
  5. Export the IG 4:5 preset, pull it back, and check 1080×1350, sRGB profile, no GPS and < 8 MB.
  6. Send an image in via `am start -a android.intent.action.SEND`, and check it opens.
  7. Rotate, background and restore the app, and check that undo survives.
  8. Check the 16 KB alignment of every .so (`llvm-readelf -l`).
  9. Repeat on the Android 16 image.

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
| 0 | NDK r27c + Qt Android kits; emulator + Android 17 16 KB image (~2.5 GB, needs approval); hello-world APK/AAB with the AVD smoke test | 1 day |
| 1 | Split `kodawari-core` out of src/ | 1–2 days |
| 2 | Minimal app: open latest, Photo Picker, share target; presets, exposure/warmth/contrast; crop with IG/X aspect presets; share-sheet export (sRGB, GPS stripped, size caps) | 4–6 days |
| 3 | Play Console setup (Noble pays the $25 and verifies his ID) + internal testing track, so updates arrive wirelessly | 0.5 day plus Google review time |
| 4 | Blemish heal/clone, gestures and undo, S Pen (brush masks later; no skin smoothing) | 3–4 days |
| 5 | HEIC, Ultra HDR → SDR, the P3 → sRGB colour check on a real phone | 2–3 days |
| 6 (optional) | AI masks (ONNX CPU, small model) | 3–4 days |
| 7 (optional) | Sync back to Aegis and edit packs | 2–3 days |
| 8 (optional, late) | Expert RAW DNG | 3–5 days |
Stages 0–4 give a usable field app in about 2–2.5 weeks.

## Toolchain on Aegis (checked 2026-10-26)
Present: `~/Android/Sdk` (cmdline-tools, platform-tools, build-tools, platforms) and JDK 17 (which Qt 6.10 requires).
Missing: the NDK and Qt for Android. They can be installed with `sdkmanager "ndk;27.2.12479018"` and Qt's installer or `aqt`. Disk: 382 GB free.

## Decisions (Noble, 2026-10-26)
- **No watermark** on Instagram/X exports.
- **v1 retouching = blemish healing only** (spot heal/clone). **No skin smoothing** in v1; brush masks come later.
- Play Console account: Noble signs up himself, later (US$25, ID check). Until then, sideload/adb.
- Approved and done: emulator and Android 17 image on Aegis (below).

## Stage 0 status (2026-10-26)
Installed under `~/Android/Sdk` with sdkmanager (standard Google SDK licenses only):
| Package | Disk |
|---|---|
| `emulator` 37.2.12 | 863 MB |
| `system-images;android-37.2;google_apis_playstore_ps16k;x86_64` | 8.2 GB unpacked (~2.46 GB download) |
| `ndk;27.2.12479018` (r27c, Qt's NDK) | 2.0 GB |
| `platforms;android-37.2` | 167 MB |
AVD **`s25-sim`** (`~/.android/avd`, 1.1 GB): 1440×3120 at 480 dpi, `hw.ramSize=12288`, KVM.
Headless boot (`-no-window -no-audio -no-snapshot -gpu swiftshader_indirect`) took under 30 s. adb results:
`sys.boot_completed=1`, `ro.build.version.sdk=37` (Android 17), `getconf PAGE_SIZE=16384` (16 KB pages), MemTotal ≈ 11.7 GiB.
Harmless swiftshader log noise ("Failed to find ColorBuffer"); `wm size` is only ready a few seconds after boot_completed.
Shut down cleanly (`adb emu kill`). No images were pushed.
Still to do in Stage 0: install the Qt for Android kit and build the hello-world APK (not started, by decision).
Launch: `~/Android/Sdk/emulator/emulator -avd s25-sim -no-window -no-audio -no-snapshot -gpu swiftshader_indirect`.

## Open questions
1. OK to create a Play Console account in his name ($25, ID verification)? Only he can do the sign-up and payment.
2. OK to download the ~2.46 GB Android 17 emulator image (plus the emulator package) onto Aegis?
