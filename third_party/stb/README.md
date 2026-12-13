# stb_image

Vendored [stb_image](https://github.com/nothings/stb) 2.30 by Sean Barrett,
pinned in `SOURCE-LOCK.json`. Ludus::SceneCook uses it privately to decode PNG,
JPEG and Radiance HDR images (and its zlib inflater for OpenEXR ZIP chunks) for
the [best-effort scene importers](../../docs/development/best-effort-scene-import.md).
`stb_image_config.h` selects the decoders; `stb_image_allocator.c` bounds every
decoder allocation so oversized images fail as out-of-memory.

CMake verifies the upstream header unchanged. The private build copy restores
the [Radiance midpoint convention](https://github.com/NREL/Radiance/blob/master/src/common/color.c#L283-L298)
inside the RGBE conversion, where the original exponent is still available.
When updating stb, recheck that conversion and run the flat and RLE cases in
`ludus_scene_import_tests` before retaining the adjustment.
