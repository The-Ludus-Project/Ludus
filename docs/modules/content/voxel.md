# Voxel grids: format, cook, import and CPU rays

`Ludus::ContentVoxel` (`modules/content/voxel`, headers under
`ludus/content/voxel/`) turns an authored voxel source or a MagicaVoxel `.vox`
file into a canonical cell grid, cooks that grid into deterministic LUVOX bytes
and casts CPU reference rays against its cells. `Ludus::VoxelFormat`
(`modules/content/voxel_format`, headers under `ludus/content/voxel_format/`)
is the header-only cooked format that the cooker and every runtime consumer
share. Both modules depend only on Foundation, build for native and browser
targets and are installed in the SDK.

This is phase V1 of the [voxel worlds architecture](../../architecture/voxel-worlds.md#data-model).
The [V2 query provider](../../development/render-graph-authoring.md#trace-voxel-grids)
reads these same bytes for CPU queries and GPU rendering. You can
[place a cooked grid in the Editor](../../development/editor-workspace.md#place-a-voxel-grid).
Cell editing and collision remain future work.

## Cells, palette and limits

A `VoxelGrid` (`voxel_grid.h`) is a bounded box of cells. Cell (x, y, z) covers
the box from (x, y, z) to (x + 1, y + 1, z + 1) in cell units, with Ludus's
right-handed, +Y-up axes. `Cells` holds one 16-bit palette index per cell, X
fastest, then Y, then Z (`GetVoxelCellIndex`). Index 0 is empty; index *i*
selects `Palette[i - 1]`, a `VoxelMaterial` with 8-bit sRGB base color,
roughness and metallic, and emission in nits. `CellSizeMicrometres` is the
cell edge length in metres, stored in integer micrometres so that the cook
never rounds.

`ValidateVoxelGrid` checks every rule a cook relies on. The format limits
have one owner, `ludus/content/voxel_format/limits.h`:

| Limit | Value | Owner constant |
| --- | --- | --- |
| Cells per grid edge | 1 to 2048 | `MAX_GRID_EDGE_CELLS` |
| Cells per grid | 2²⁵ | `MAX_GRID_CELLS` |
| Palette entries | 65 535 | `MAX_PALETTE_ENTRIES` |
| Cell edge length | 1 µm to 1 km | `MIN_CELL_SIZE_MICROMETRES`, `MAX_CELL_SIZE_MICROMETRES` |
| Emission | 0 to 10 000 nits | `MAX_EMISSION_NITS` |

Each reader also bounds its encoded input: `MAX_VOXEL_SOURCE_BYTES` (4 MiB)
for a source, `MAX_MAGICA_VOXEL_BYTES` (64 MiB) for a `.vox` file and
`MAX_ASSET_BYTES` for cooked bytes, which follows from the grid and palette
limits.

Every reader and the cook return a `VoxelResult`: a `VoxelStatus`, the byte
offset of the failure when known, the field it concerns and the index of the
failing entry. On failure the output grid or byte array is left unchanged.

## Write a voxel source

A voxel source is a JSON document read by `TryParseVoxelSource`
(`voxel_source.h`). Unknown and duplicate keys are rejected.

```json
{
  "format": "ludus.voxel-source",
  "version": 1,
  "cellSizeMetres": 0.25,
  "size": [20, 18, 17],
  "palette": [
    {"baseColor": [120, 110, 96]},
    {"baseColor": [64, 128, 200], "roughness": 0.4, "metallic": 1},
    {"baseColor": [255, 214, 140], "emission": 50}
  ],
  "boxes": [
    {"minimum": [0, 0, 0], "maximum": [16, 16, 16], "material": 1}
  ],
  "cells": [[5, 16, 5, 2], [9, 17, 13, 3]]
}
```

- `cellSizeMetres` is the cell edge length; it rounds to the nearest micrometre.
- `size` is the grid's X, Y and Z cell count.
- `palette` lists materials for indices 1, 2, …. `baseColor` is required, in
  8-bit sRGB. `roughness` (default 1) and `metallic` (default 0) are in
  [0, 1] and are stored as 8-bit unorm values; `emission` (default 0) is in nits.
- `boxes` fills cells from `minimum` (inclusive) to `maximum` (exclusive) with
  a palette index. `cells` sets single cells as `[x, y, z, material]`.
  Both are optional. Cells not named stay empty.
- A cell may be assigned once. An overlapping box or cell fails with
  `DuplicateEntry` and the index of the entry, so the result never depends on
  entry order. At most `MAX_VOXEL_SOURCE_BOXES` boxes and
  `MAX_VOXEL_SOURCE_CELLS` single cells are accepted.

## Import a MagicaVoxel file

`TryImportMagicaVoxel` (`magica_voxel.h`) reads `.vox` versions 150 and 200
with one model. Supply the cell edge length, which `.vox` does not record.

- MagicaVoxel is Z-up. Voxel (x, y, z) of a model of size (X, Y, Z) becomes
  Ludus cell (x, z, Y − 1 − y) of a grid of size (X, Z, Y): a quarter turn
  about X, without mirroring.
- The palette keeps entries up to the highest index the model uses. RGBA entry
  *i* colors index *i* + 1, as in MagicaVoxel. Alpha and `MATL` materials are
  ignored; imported materials have roughness 1, metallic 0 and no emission.
- Scene-graph, layer, material and other chunks are skipped. A file with more
  than one model (`PACK` count above 1), a missing `SIZE`, `XYZI` or `RGBA`
  chunk, a voxel outside the model, a repeated voxel or a chunk that overruns
  its parent fails with an explicit status.

Thanks to ephtracy for the [MagicaVoxel file format](https://github.com/ephtracy/voxel-model/blob/master/MagicaVoxel-file-format-vox.txt).

## Cooked format

`TryCookVoxelGrid` (`voxel_cook.h`) writes LUVOX version 1, defined in
`ludus/content/voxel_format/luvox.h`. Cells group into 4³ blocks and blocks
into 4³ chunks, so a chunk covers 16³ cells; cells outside the grid count as
empty. All fields are little-endian and written field by field.

| Section | Contents |
| --- | --- |
| Header (40 bytes) | Magic `LUVOX01\0`, version, cell size in micrometres, grid size, palette count, mixed-chunk count and stored-block count |
| Palette (9 bytes each) | R, G, B, roughness, metallic, emission as binary32 bits |
| Chunk table (8 bytes each) | Kind, material and mixed-chunk index for every chunk, X fastest |
| Mixed chunks (64 × 8 bytes each) | Kind, material and stored-block index for each of its blocks |
| Blocks (128 bytes each) | 64 cell indices, X fastest |

A node is `Empty`, `Uniform` (one material, nonzero) or `Mixed`. Mixed chunks
are numbered in chunk order. A mixed block whose cells equal an earlier one is
stored once; stored blocks are numbered in order of first reference, so the
same grid always cooks to the same bytes. The cook uses only integer
operations and writes emission −0 as +0.

`TryDecodeVoxelAsset` accepts only this canonical form: it rejects a wrong
magic or version, sizes that disagree with the header, a uniform or mixed node
that should have been empty or uniform, an unreferenced or out-of-order block,
a cell outside the grid that is not empty, an index outside the palette and
nonfinite or negative-zero emission. `VoxelCookStatistics` reports chunk and
block counts by kind and the number of stored blocks.

Thanks to Lukas Ulschmid, Bernhard Kerbl and Michael Wimmer for
"NAADF: Neighbor-Aware Adaptive Distance Fields for Real-Time Voxel Rendering"
(Computer Graphics Forum 2026, [doi:10.1111/cgf.70413](https://doi.org/10.1111/cgf.70413)),
whose shallow 4³ hierarchy and uniform nodes the layout adopts. LUVOX stores
no distance bounds yet; V3 measures them.

## Cast rays against the cells

`RaycastVoxelCells` (`voxel_raycast.h`) is the CPU oracle: it walks cell by
cell from the ray's origin, with no acceleration data, and returns the
closest occupied cell. Faster traversals and GPU providers must match it.

- The ray is position = `Origin` + t × `Direction` in cell units, for t in
  [0, `MaxDistance`]. `Direction` need not be normalized; `Distance` is the
  ray parameter t of the entry point. Multiply a unit direction's t by the cell
  size to get metres.
- `EnteredFace` names the cell face the ray crossed, by outward normal. A ray
  that starts inside an occupied cell reports `None` and distance 0.
- When the ray crosses several cell boundaries at the same t (an edge or a
  corner), all of those axes step together: a cell that the ray only touches
  is not visited. The entered face is then the tied axis in X, Y, Z order.
- A ray lying in a face plane belongs to the cell on the positive side. A ray
  that starts on a face and moves away from it starts in the cell it moves into.
- A ray that only touches the grid's boundary misses. A hit at exactly
  `MaxDistance` counts.
- A nonfinite origin, a zero or nonfinite direction or a negative or NaN
  `MaxDistance` returns `InvalidArgument` and leaves the hit unchanged.

Thanks to John Amanatides and Andrew Woo for
"A Fast Voxel Traversal Algorithm for Ray Tracing" (Eurographics 1987,
pp. 3–10). The oracle recomputes each boundary distance from the cell index
instead of accumulating increments, so long rays do not drift.

## Use the modules from an installed SDK

```cmake
find_package(Ludus CONFIG REQUIRED COMPONENTS ContentVoxel VoxelFormat)
target_link_libraries(my_tool PRIVATE Ludus::ContentVoxel)
```

```cpp
#include <ludus/content/voxel/magica_voxel.h>
#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_raycast.h>

ludus::content::voxel::VoxelGrid grid;
ludus::content::voxel::VoxelResult result =
    ludus::content::voxel::TryImportMagicaVoxel(fileBytes, CELL_SIZE_MICROMETRES, grid);
ludus::foundation::Array<ludus::foundation::uint8> cooked;
if (result.IsSuccess() == true)
{
    result = ludus::content::voxel::TryCookVoxelGrid(grid, cooked, nullptr);
}
```

## Determinism evidence

One golden scene (`tests/sdk_consumer/voxel_golden_corpus.cpp`) is authored
twice, as a voxel source and as a hand-converted `.vox` v200 file with
scene-graph and material chunks the importer skips. Both must cook to the same
bytes, and those bytes and a set of golden ray hits must hash to one recorded
digest in:

- `ludus_content_voxel_tests` on every native platform;
- the `ludus_web_voxel_corpus` browser probe (`tools/web-voxel-probe`), which
  runs the Wasm build under Node;
- the installed-SDK consumer (`tests/sdk_consumer`).

The unit tests also decode cooked bytes back to the source cells, cook 200
random grids twice to check that block sharing does not vary between runs,
compare 4000 random rays with a brute-force slab test and reject a table of
corrupted, truncated and oversized inputs with their expected status.
