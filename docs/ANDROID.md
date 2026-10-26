# Kodawari on Android (Samsung Galaxy) — design and recommendation

Status: research/design, 2026-10-26. No phone code yet.

## TL;DR
Start with **(c) Phone view over Tailscale**: a small HTTP server on Aegis (`kodawari --serve`) that reuses the existing core
(thumb cache, previews, XMP/sidecar writer) plus a browser/PWA culling UI on the phone. No port, no Android toolchain,
originals never leave Aegis, picks land straight in `.kodawari/` sidecars. Then, only if offline culling is wanted,
do **(a) Qt 6 for Android with a QML UI** over a UI-free `kodawari-core` library. (b) native Kotlin/NDK is the most
polished but costs the most and duplicates the UI.

## What is already UI-free (measured from repo, src/, 6,903 lines total)
| Core (no QtWidgets) | lines | Widgets UI | lines |
|---|---|---|---|
| develop, aimask, catalog, photomodel, xmp, exporter, exif, imageio, analysis, thumbcache | ~2,250 | mainwindow, panels, imageview, theme, main | ~2,960 |
(selftest ~810 lines, mixed.) `photomodel` is a `QAbstractItemModel` (QtCore) and can feed QML directly. So roughly
**45% of the code is already portable**; step 1 for any option is moving those files into a `kodawari-core` static/shared
library linked by the desktop app (and by `--serve`).

## Options vs. Noble's priorities (privacy > cost > quality > speed)
### (c) Stream from Aegis over Tailscale — RECOMMENDED FIRST
- Aegis runs `kodawari --serve` bound **only** to the Tailscale interface (100.x / MagicDNS), HTTPS via `tailscale serve`
  or `tailscale cert`. Endpoints: `GET /folders`, `GET /thumb/<id>` (cached JPEG ~400 px), `GET /preview/<id>` (~2560 px),
  `GET /crop/<id>?x&y` (100% tile for focus check), `POST /rate` {id, pick, stars, label}.
- Phone UI: a single-page web app (installable PWA) — no APK, nothing to sideload.
- Privacy: best. Originals stay home; only in-RAM/browser-cache previews traverse the WireGuard tunnel
  (https://tailscale.com/kb/1151/what-is-tailscale). Disable browser persistence (`Cache-Control: no-store`) if desired.
- Cost: lowest (~1–2 days). Quality: previews from the real develop pipeline, identical colour. Speed: ~80 ms preview
  render on Aegis + network; preload next 5/prev 3 as in cull mode. Con: needs Aegis on and connectivity.
### (a) Qt 6 for Android, same C++ core, QML UI
- Qt supports Android arm64-v8a (https://doc.qt.io/qt-6/android.html, https://doc.qt.io/qt-6/android-getting-started.html).
  Qt Widgets are desktop-oriented; Qt Quick/QML is the touch path (https://doc.qt.io/qt-6/qtquick-index.html).
- Pros: offline culling, one codebase, same develop output. Cons: write a QML UI (~2–3 weeks), Qt for Android
  toolchain, APK ~40–80 MB with AI runtime, Android scoped-storage plumbing (SAF content:// URIs).
- Licensing: Qt is LGPLv3 (https://doc.qt.io/qt-6/licensing.html); for a personal sideloaded app the obligations are trivial;
  if ever distributed, ship Qt as shared libs (default on Android) and allow relinking — keep the app's own source available.
### (b) NDK C++ core + Kotlin/Compose shell
- Core built with the NDK/CMake (https://developer.android.com/ndk/guides/cmake), JNI bridge, Compose UI
  (https://developer.android.com/develop/ui/compose). Best native feel (gestures, haptics, Photo Picker).
- Cons: core still depends on QtCore/QtGui types (QImage, QString) → either bundle Qt anyway or refactor to std/plain buffers;
  two UIs to maintain. Highest cost (~4–6 weeks).

## Samsung / Android constraints
- Current Galaxy phones ship One UI 8.x on Android 16 (https://www.samsung.com/us/support/answer/ANS10003469/ ,
  https://developer.samsung.com/one-ui). Target API 35/36, minSdk 29 is safe for any Galaxy from 2019 on.
- All modern Galaxy SoCs (Snapdragon/Exynos) are ARM64; build only `arm64-v8a` (https://developer.android.com/ndk/guides/abis).
  Google Play requires 64-bit (https://developer.android.com/google/play/requirements/64-bit) — irrelevant for sideload but confirms ABI.
- Storage: scoped storage since Android 10/11 (https://developer.android.com/training/data-storage). Reading a Dropbox
  folder means SAF or Dropbox's own app export; there is no plain filesystem view of Dropbox on Android.
- Memory: per-app Java heap is limited (`ActivityManager.getMemoryClass`, typically 256–512 MB; largeHeap more),
  native heap is not capped by it but low-memory-killer applies (https://developer.android.com/topic/performance/memory-overview).
  Desktop peaks 0.75 GB on a full 24 MP RAW decode — on phone use the embedded JPEG preview for culling and decode
  full RAW only for the 100% check, one at a time, tile-cropped.
- Sideload: build signed APK, put it in Dropbox, open on phone, allow "Install unknown apps" for Dropbox
  (https://developer.android.com/distribute/marketing-tools/alternative-distribution). Samsung Auto Blocker (One UI 6+)
  must be turned off to sideload (https://www.samsung.com/us/support/answer/ANS10000741/).

## Libraries on ARM64 Android
- **LibRaw** is plain C++ and builds with the NDK (no deps; https://www.libraw.org/docs). Use `unpack_thumb()` for
  instant culling previews; full `dcraw_process()` only on demand.
- **ONNX Runtime** has an official Android package (AAR, arm64) with NNAPI/XNNPACK execution providers
  (https://onnxruntime.ai/docs/install/#install-on-android, https://onnxruntime.ai/docs/execution-providers/NNAPI-ExecutionProvider.html).
  The same small mask models run; ~10–20 MB extra.
- **Thumbnail cache**: app-private `cacheDir`, LRU capped (e.g. 500 MB), keyed by path+mtime+size like desktop;
  Android may evict cacheDir under pressure, which is fine.

## Phone-first culling UX (all options)
- Swipe **right = pick**, **left = reject**, up = next unrated, tap stars bar 1–5; haptic tick per action; auto-advance.
- Pinch to zoom; **double-tap = 100% at the tap point** (server crop tile in (c)); a "Z" button jumps to sharpest spot
  using the existing sharpness map.
- Hardware keys: volume down = pick / volume up = reject (opt-in; native apps via `onKeyDown`
  https://developer.android.com/reference/android/view/KeyEvent ; browsers cannot capture volume keys, so (c) uses on-screen buttons).
- Burst stack view and SOFT badge as on desktop; passes (all / picks / rated picks).
- Undo button always visible (last 50 actions).

## Sync design (sidecars via Dropbox)
- Source of truth = `<folder>/.kodawari/<file>.xmp`. In (c) the server writes them directly on Aegis (no sync needed).
  In (a)/(b) the phone writes its own copies and Dropbox syncs them.
- Each sidecar field carries `kodawari:modified` (UTC ms) and `kodawari:device` (desktop|phone).
- Conflict rules, applied per field (pick, rating, label, keywords, develop) on load/merge:
  1. Different fields edited on each device → merge both.
  2. Same field → newest timestamp wins; ties → desktop wins.
  3. The losing value is kept in
     `kodawari:history` (last 5) so it can be undone.
  4. Develop settings are only edited on desktop (phone is cull-only), so they never conflict.
  5. Dropbox "conflicted copy" sidecar files are detected by name, merged with rules 1–3, then deleted from `.kodawari/`.
- Writes are atomic (temp file + rename) to keep Dropbox from syncing half files.

## Staged plan
| Stage | Work | Effort |
|---|---|---|
| 0 | Split `kodawari-core` library out of src/ (desktop keeps working) | 1–2 days |
| 1 | `kodawari --serve` (QtHttpServer or tiny embedded server), Tailscale-only bind, token auth | 1 day |
| 2 | PWA culling UI: swipe/pinch/100% tile/undo/passes | 2–3 days |
| 3 | Field timestamps + conflict merge in xmp.cpp (needed by desktop too) | 1 day |
| 4 (optional) | Qt for Android + QML cull-only app, offline via Dropbox-synced folder | 2–3 weeks |
| 5 (optional) | ONNX/AI masks + develop on phone | 1–2 weeks |
(b) instead of 4–5: ~4–6 weeks.

## Aegis toolchain check (2026-10-26)
- Present: `~/Android/Sdk` (cmdline-tools, platform-tools, build-tools, platforms), JDK 17, 936 MB total.
- Missing: NDK and Qt for Android. Both installable: `sdkmanager "ndk;27.x"` (~2 GB) and Qt Online Installer /
  `aqt` for `android_arm64_v8a` (~1.5 GB). Disk: 382 GB free. Not installed in this pass (not needed for stage 1–3).
- `tailscale` is installed on Aegis.

## Open questions for Noble
1. Phone model (and One UI version)?
2. Is Tailscale installed on the phone, and is Aegis usually on when you'd cull?
3. Cull-only on phone, or also develop/export?
4. Offline culling (plane, shoot location) needed? That's what decides whether stage 4 is worth it.
