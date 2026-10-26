# Credits and licences

| Component | Use | Licence |
|---|---|---|
| [LibRaw](https://www.libraw.org) 0.21.4 | vendored in `third_party/LibRaw-0.21.4`, built statically for RAW previews and decoding | LGPL-2.1 or CDDL-1.0 (see its `LICENSE.*` files) |
| [Qt 6](https://www.qt.io) | UI toolkit, bundled in the AppImage | LGPL-3.0 |
| [SQLite](https://sqlite.org) | catalog | public domain |
| [ONNX Runtime](https://github.com/microsoft/onnxruntime) 1.31.1 (CPU) | runs the AI mask models; fetched by `tools/fetch_onnxruntime.sh`, bundled in the AppImage, never committed | MIT |
| [U²-Net](https://github.com/xuebinqin/U-2-Net) models `u2netp` (4.6 MB, subject/background) and `u2net_human_seg` (176 MB, person/skin) | downloaded on first use into `~/.cache/kodawari/models`, SHA-256 checked; not bundled | Apache-2.0 |
| [MobileSAM](https://github.com/ChaoningZhang/MobileSAM) image encoder (28 MB) + [Segment Anything](https://github.com/facebookresearch/segment-anything) ViT-H prompt decoder, quantised (8.8 MB): click to select | downloaded on first use into `~/.cache/kodawari/models`, SHA-256 checked; not bundled | Apache-2.0 |
| [YuNet](https://github.com/opencv/opencv_zoo/tree/main/models/face_detection_yunet) face detector (0.2 MB) and OpenVINO [open-closed-eye-0001](https://github.com/openvinotoolkit/open_model_zoo/tree/master/models/public/open-closed-eye-0001) (46 KB): blink hints | downloaded on first use, SHA-256 checked; not bundled | MIT / Apache-2.0 |
| [rembg](https://github.com/danielgatis/rembg) | hosts the ONNX exports of the U²-Net models; its input normalisation (divide by max, ImageNet mean/std) is followed. No code copied | MIT |
| [LightCraft](https://github.com/storytold/lightcraft) | design reference (catalog/XMP layout, roadmap ideas). No code copied yet | MIT or Apache-2.0 |
| [darktable](https://www.darktable.org) | XMP sidecar conventions (`NAME.EXT.xmp`, `xmp:Rating=-1` reject). No code copied yet | GPL-3.0 |

## Ideas borrowed (no code copied)
| Idea | From | Where in Kodawari |
|---|---|---|
| Burst/similar grouping kept in sync with the grid; "Find Similar" (perceptual hash, dHash idea from Neal Krawetz's "Kind of Like That", own code) | LightCraft v0.12–v0.14 ([releases](https://github.com/storytold/lightcraft/releases)) | `photomodel.cpp` stacks |
| Fast keyword entry (Ctrl+K) and keywords in `dc:subject` | LightCraft keyword shortcuts | `MainWindow::editKeywords`, `xmp.cpp` |
| Escaping/stripping XML-forbidden characters in XMP | LightCraft v0.14 fix | `xmp.cpp` escape helpers |
| Smart albums (saved searches) | LightCraft | `MainWindow::saveSmartAlbum`, catalog `collections` |
| Monotone tone curve (Fritsch–Carlson interpolation) | Fritsch & Carlson, 1980 (published method) | `develop.cpp` `evalCurve` |
| Point curve with Fritsch–Carlson monotone interpolation, radial/linear graduated masks, aspect-locked crop and a straighten line | Lightroom Classic / darktable workflow (behaviour only) | `develop.cpp`, `imageview.cpp`, `panels.cpp` |
| Skin smoothing by frequency separation (a common retouching technique), limited to a skin-tone weight | retouching practice | `develop.cpp` `skinSmooth` |
| Grey-world / near-neutral white balance | Buchsbaum, 1980 (published method) | `develop.cpp` `autoWhiteBalance` |
| Adobe RGB (1998) ICC profile via `QColorSpace`; baseline TIFF 6.0 writer (own code) | Qt 6, TIFF 6.0 specification | `exporter.cpp` `writeTiff16` |
| Sharpness by Laplacian variance | Pech-Pacheco et al., 2000 (published method) | `analysis.cpp` |
| Prefetching the full-resolution image before zoom is requested | darktable 5.4 (pre-calculating a larger area on zoom) | `MainWindow::requestFull` dwell prefetch |
| Brush masks with an edge-aware auto mask, spot heal/clone with an automatic source, AI subject/person/skin/background masks | darktable 5.6 and LightCraft (behaviour and ideas only, no code) | `develop.cpp` `maskMap`/`applySpots`, `aimask.cpp` |
| Workspaces and local AI masks (SAM-style, ONNX, CPU first): roadmap | darktable 5.4/5.6 ([5.6.0 notes](https://github.com/darktable-org/darktable/releases/tag/release-5.6.0)) | ROADMAP Phase 5 |

Any file ported from LightCraft must keep its copyright notice and be listed here.
Copying any darktable source makes Kodawari as a whole GPL-3.0; list such files here too.

Sample RAWs fetched by `tools/fetch_samples.sh` come from [raw.pixls.us](https://raw.pixls.us) (CC0) and are never committed.
