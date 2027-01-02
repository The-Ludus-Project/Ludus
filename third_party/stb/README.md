# stb_image

Vendored [stb_image](https://github.com/nothings/stb) by Sean Barrett and
contributors, pinned in `SOURCE-LOCK.json` to upstream commit `593e3c23`, which
follows the tagged 2.34. Ludus::SceneCook uses it privately to decode PNG,
JPEG and Radiance HDR images (and its zlib inflater for OpenEXR ZIP chunks) for
the [best-effort scene importers](../../docs/development/best-effort-scene-import.md).
`stb_image_config.h` selects the decoders; `stb_image_allocator.c` bounds every
decoder allocation so oversized images fail as out-of-memory.

CMake verifies the upstream header, which is compiled unchanged. For the reasons
behind the pin, the behavior it changes, and the rollback, see
[stb_image revision](../../docs/development/best-effort-scene-import.md#stb_image-revision).
