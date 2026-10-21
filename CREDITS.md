# Credits and licences

| Component | Use | Licence |
|---|---|---|
| [LibRaw](https://www.libraw.org) 0.21.4 | vendored in `third_party/LibRaw-0.21.4`, built statically for RAW previews and decoding | LGPL-2.1 or CDDL-1.0 (see its `LICENSE.*` files) |
| [Qt 6](https://www.qt.io) | UI toolkit, bundled in the AppImage | LGPL-3.0 |
| [SQLite](https://sqlite.org) | catalog | public domain |
| [LightCraft](https://github.com/storytold/lightcraft) | design reference (catalog/XMP layout, roadmap ideas). No code copied yet | MIT or Apache-2.0 |
| [darktable](https://www.darktable.org) | XMP sidecar conventions (`NAME.EXT.xmp`, `xmp:Rating=-1` reject). No code copied yet | GPL-3.0 |

Any file ported from LightCraft must keep its copyright notice and be listed here.
Copying any darktable source makes Kodawari as a whole GPL-3.0; list such files here too.

Sample RAWs fetched by `tools/fetch_samples.sh` come from [raw.pixls.us](https://raw.pixls.us) (CC0) and are never committed.
