# Tiled terrain and generation kernels

`Ludus::ContentTerrain` (`modules/content/terrain`, headers under
`ludus/content/terrain/`) holds the canonical tiled surface and the serial reference kernels from the [terrain generation architecture](../../architecture/terrain-generation.md#ordered-pipeline).
It is Foundation-only (`FoundationBase`, `FoundationContainers`, `FoundationMath`),
builds for native and browser targets, and is installed in the SDK with
`Ludus::TerrainFormat`. The World editor's default terrain samples its elevation through this
module, so a cooker, a test and the editor agree on every height, and it carves
rivers and bakes its surface colour with the kernels below.

## Canonical tiled terrain

The T0 surface uses square tiles of 1 through 256 cells per side, with one
extra sample on each axis. Heights are row-major with columns along +X, rows
along +Z and elevations along +Y. All tiles in a revision share the same cell
count, horizontal spacing, height origin and quantum. The caller owns revision
identity and keeps the tiles alive for the duration of queries. The bounded
World editor terrain keeps its existing topology and file representation.

1. Import a square window with `TryCookTerrainTile` (`terrain_tile.h`). Supply
   one bounded elevation field in metres, its `TerrainFieldGrid`, and the
   source column and row of the tile's first sample. Fields can come from
   imported height data or the generation kernels below. The complete source
   field uses the tile's spacing on both axes. Adjacent windows overlap by one
   sample. Use one source value per global coordinate.
2. Keep the tile's description alongside its height bytes. Version
   `TERRAIN_TILE_HEIGHT_LAYOUT_VERSION` is a raw sequence of unsigned 16-bit
   or signed two's-complement 32-bit codes in little-endian order. Code zero
   is at the declared origin. The decoder multiplies by the quantum and adds
   the origin in binary64. The cook rounds to the nearest code with ties toward
   positive infinity and rejects heights outside the closed codec range.
   Quantization contributes at most half a quantum in exact arithmetic.
   Binary32 input and metadata conversion and binary64 arithmetic contribute
   additional rounding error. When cooking reports `HeightOutOfRange`, correct
   the source or choose a common origin and quantum that cover the revision.
3. Restore one payload with `TryLoadTerrainTile`. It requires the exact byte
   count, valid metadata, and tile endpoints that fit signed 64-bit lattice
   coordinates. Validate the saved layout version before calling it. Use
   `CheckTerrainTileSeam` before composing neighbouring tiles, including
   diagonal neighbours. It compares all duplicated codes and rejects revision,
   layout or codec mismatches.

`TryLocateTerrainCell` uses floor division. With two cells per side, global
cell X = -1 belongs to tile X = -1 at local column 1. Cell ownership is
half-open. `TrySampleTerrainTile` (`terrain_surface.h`) also permits the
duplicated endpoints for explicit per-tile queries. It takes tile-local XZ in
cell units and returns height in metres and an upward unit contact normal.
Height is piecewise planar on the upward-wound triangles of the fixed
(0,0)–(1,1) diagonal. Equal codes yield equal shared-edge heights. The normal
belongs to the selected triangle and can change across a cell or tile edge.

`TryRaycastTerrainTile` uses tile-local XZ in metres and the same vertical
frame as the height codec. It returns the nearest triangle contact within a
finite segment, testing both sides of each triangle. The headless reference
scan restricts constant horizontal axes and covers the full tile along moving
axes. Supply a cell budget. `BudgetExceeded` means the scan could not establish
a result within that budget, while `Miss` means no triangle intersected.
Point and ray queries do no allocation, loading or graphics work.

Use `GetTerrainTileMeshCounts` to size the position and index buffers for
`TryExportTerrainTileMesh`. The export subtracts the caller's global lattice
origin before scaling XZ to metres in binary64. Use a common nearby origin
across tiles for identical shared positions. Positions and indices use the
same decoded triangles as the queries. Every non-success status preserves
the tile, contact or mesh buffers supplied to the operation.

This slice covers solid height tiles and the raw height payload. Holes, physical
materials, residency and renderer/physics adapters are governed by the
[terrain architecture](../../architecture/terrain.md#performance-and-delivery-gates).

## Versioned page cooking

`terrain_cook.h` cooks one complete elevation field into a terrain revision: a
manifest plus a pack of independently readable height pages. The wire layout is
owned by the header-only `Ludus::TerrainFormat` target
(`ludus/content/terrain_format/`), which both the cooker and any reader include.
It follows the [cooked format contract](../../architecture/terrain-generation.md#cooked-format-and-validation).

1. Describe the revision with a `TerrainRevisionLayout`: the revision number,
   your recipe version and source digest, the first page's tile address, the
   page counts on X and Z, cells per page, spacing and the shared height codec.
   The field has `PagesX * CellsPerPage + 1` columns and
   `PagesZ * CellsPerPage + 1` rows. Field sample (0, 0) is the first page's
   minimum global sample.
2. Call `TryCookTerrainRevision` to cook every page serially. To cook pages on
   several workers, call `TryCookTerrainPage` for each page address from the
   same immutable field, then pass all of them, in any order, to
   `TryAssembleTerrainRevision`. The output bytes do not depend on the order.
3. Store `GetManifestBytes()` and `GetPagePackBytes()`. To read, validate the
   manifest with `TryReadTerrainManifest`, then fetch one page's byte range
   from its `TerrainPageRecord` (`ByteOffset`, `ByteSize`). Decode it with
   `TryReadTerrainPage`, which needs no other page.
4. Use `TerrainPage::GetTile()` with the existing tile queries, mesh export and
   `CheckTerrainTileSeam`. `TryGetTerrainPageHeight` also reads the halo.

Each page stores its core samples and a one-sample halo. The core is exactly the
tile height payload version 1. The halo lets a page compute central-difference
normals at its border without loading a neighbour. Inside the domain a halo
sample repeats the code of the page that owns it. Outside the domain it repeats
the nearest domain sample, so the boundary uses a one-sided difference, as the
manifest's `ClampToEdge` boundary extension declares. Assembly checks every
shared edge, corner and halo sample against its owner and returns
`BorderMismatch` instead of publishing disagreeing pages.

Records carry the page address, the revision that last cooked the page, the
lowest and highest core code, and the largest quantization error in metres. They
also carry an XXH3-128 digest of the payload. Readers check the magic, the
format version, the exact size, the tags, the canonical page order, contiguous
byte ranges, code bounds and both digests before exposing a page. Truncation,
trailing bytes, out-of-range fields and pages from another range fail with a
`TerrainCookStatus` and leave outputs unchanged. `Ludus::TerrainFormat`'s
`limits.h` owns the admission limits.

### Recook after an edit

`TryCollectTerrainEditPages` lists the pages whose core or halo contains a
sample of an edited rectangle. Use it to show the rebuild scope before an
expensive edit. `TryRecookTerrainRevision` takes the base manifest and pack, the
same layout with a later revision, the complete new field and the edited
rectangle. It cooks those pages at the new revision and copies every other page
after checking its digest. Reused pages keep their content revision. The
result decodes to the same heights, and the same payload digests, as a full cook
of the new field. Declare every changed sample in the rectangle. If the
rectangle misses a change next to a page border, the border check rejects the
recook. A change elsewhere is not detected, so derive the rectangle from the
edit's support.

Only heights are cooked. Drainage, rivers and other regional products can
depend on the whole domain; recompute them from the complete field rather than
from the edited pages (see
[Drainage over decoded pages](#drainage-over-decoded-pages)). Material, hole
and coarse-level channels are later format versions. The cooker produces bytes
in memory. Write the manifest last, or into an immutable revision directory, so
an interrupted publication leaves the previous revision usable.

### Drainage over decoded pages

Pages hold quantized heights, not drainage. A consumer that reads decoded
pages and reruns `TryComputeTerrainDrainage` gets a diagnostic, not the source
drainage. The branching basin and shallow saddle in the
`terrain_readback_corpus` measure the gap. The terrain module tests vary page
partition and cook order. The Editor and installed SDK consumer cook those same
source fields at one-metre spacing with 16-cell pages and a 1/64 m height step.
The consumer reads every page independently, assembles the core samples, and
checks the pinned manifest, the traced outlet and the contributing sample
counts at the outlet and the basin confluence or selected saddle pass.

**A branching basin.** Two tributaries cross page edges, join, and drain to
one outlet. The fixture cooks the basin at 16-cell and 8-cell pages in
shuffled order, then reassembles the decoded field. Shared channel heights
agree exactly across every page edge, core or halo, and lie within half a
quantum of the source. Drainage over the decoded field keeps the control's
network, confluence and outlet accumulation. It still differs at a few
hillslope samples: there, two neighbours' drops differ by at most two
quanta per metre of spacing, and the decoded heights pick the other neighbour.
Accumulation along the channels moves by at most the samples those flips
carry.

A dam stamp diverts one tributary across a low divide. The recook rebuilds
only the pages the stamp reaches, and they decode exactly as a clean cook of
the final terrain. The Editor test starts that recook from the preview's base
revision and compares the decoded heights with a clean inspection of the
stamped source. Drainage still changes on reused pages downstream of the
divide. Recompute drainage over the whole field after every edit.

**A shallow saddle.** A lake can spill over two passes on a page edge. The
fixture sets the two pass heights on either side of one quantum. Every decoded
height passes the half-quantum tolerance, and every partition and cook order
decodes the same field and drainage. The route depends on how the pass heights
fall relative to the codes:

| Pass heights | Decoded passes | Decoded route |
| --- | --- | --- |
| 1.25 quanta apart | Different codes | Source outlet kept |
| A quarter quantum apart across a code boundary | Different codes, one quantum apart | Source outlet kept |
| Half a quantum apart in one code; the source route's pass has the higher sample index | Tie | Whole lake moves to the other outlet |
| Half a quantum apart in one code; the source route's pass has the lower sample index | Tie | Outlet kept; one ridge sample moves to the other outlet |

Rounding to the nearest code is monotone. Quantization can therefore merge
two spill heights into one code but never reverses their order. When pass
heights differ by more than one quantum, their codes differ too, so the source
order survives. A merged pair resolves by the kernel's tie rules: the flood
visits equal heights in ascending sample index, and D8 picks equal drops in
`TerrainFlowDirection` order. The pointwise error bound says nothing about
which route that picks.

If a consumer needs the source drainage topology, choose one of these:

- **A codec scale.** Recompute from decoded heights only when every pair of
  competing spill points differs by more than one `QuantumMetres`. Choose the
  quantum against the smallest such difference, for example `Signed32` with a
  finer quantum. Generated and eroded terrain has no lower bound on that
  difference, so this works only for terrain whose saddles you control.
- **A canonical cook-stage drainage product.** Use drainage computed by
  `TryComputeTerrainDrainage` over the complete source field, versioned with
  `TERRAIN_FIELDS_LAYOUT_VERSION`, for rivers, lakes, wetness and materials.
  T1 cooks heights only and does not publish this product yet. Until it does,
  compute drainage from the source field where it is available, and treat
  drainage from decoded pages as a preview.

### Inspect and read a cooked revision

In the Editor, open **Edit Terrain…** and turn on **Show cooked pages**
([World authoring](../../development/editor-workspace.md#s4-scene-authoring)).
The Editor cooks the terrain mesh's heights as one revision. For generated or
grayscale PNG terrain it uses these settings:

- The field is the mesh: one source elevation per vertex, at the mesh's
  spacing. The cooked format has one spacing, so the cells must be square.
- Pages use the smallest common divisor of the two cell counts that leaves at
  most four pages per axis. When no such divisor exists, they use the greatest
  common divisor.
- Heights use signed 32-bit codes of 1/1024 m around a zero origin.
- `RecipeVersion` is the recipe's noise layout. `SourceDigest` is
  `TryComputeTerrainFieldDigest` of the field: XXH3-128 of the grid and every
  elevation's binary32 bits, little endian. A consumer that regenerates the
  field reproduces the manifest bytes.

The Editor reads every page back from its own byte range and draws the page
borders at the decoded heights over the authored terrain. The Terrain panel
reports the largest quantization error from the page records.

For a source that already has measured heights, use **Import → Choose Height
Source…** in the native Editor and select a sampled height JSON file. The World
embeds the source and derives Width and Depth from the spacing and sample
counts. It can be reopened in the browser Editor. Turn off **Carve rivers** and
clear existing sculpt strokes when inspecting the original field. Its cooked
revision records sampled recipe version 4 and uses the file's page size and
quantum with signed 32-bit codes around zero.

```json
{
  "spacingMetres": 1,
  "cellsPerPage": 1,
  "quantumMetres": 0.015625,
  "rows": [[4, 3], [2, 1]]
}
```

Rows advance along local +Z and columns along local +X, starting at the
negative corner of the footprint. Use 2–64 samples per axis, a rectangular
grid, and an exact binary32 spacing that places every sample exactly within a
1–256 m footprint on each axis. Supply elevations in local metres within
±128 m. Write the exact binary32 values as JSON numbers, for example by
promoting float values to binary64 and emitting up to 17 significant digits.
Choose a page size that divides both cell counts and yields at most four pages
per axis. Use an exact binary32 height quantum from 2⁻²³ m to 128 m. The import
reports which limit needs attention when it rejects an input.

To open the drainage fixtures, build the standalone terrain consumer against
an installed SDK. Choose a fixture name and redirect its JSON into a file.

```sh
cmake -S tests/sdk_consumer/terrain_readback -B out/terrain-readback \
  -DCMAKE_PREFIX_PATH=/path/to/ludus-sdk
cmake --build out/terrain-readback
out/terrain-readback/ludus_sdk_terrain_consumer --export-fixture basin > basin.json
out/terrain-readback/ludus_sdk_terrain_consumer --export-fixture saddle-redirected > saddle.json
```

Use `dammed-basin` to inspect the final stamped field. The other saddle cases
are `saddle-separated`, `saddle-across-code-boundary` and
`saddle-same-outlet-tie`. Running the consumer without arguments verifies the
readback corpus.

An SDK consumer reads the same revision with the installed targets:

```cmake
find_package(Ludus CONFIG REQUIRED COMPONENTS ContentTerrain TerrainFormat)
target_link_libraries(game PRIVATE Ludus::ContentTerrain Ludus::TerrainFormat)
```

Validate the manifest with `TryReadTerrainManifest`. For each record, pass
exactly its `ByteOffset`/`ByteSize` range of the page pack to
`TryReadTerrainPage`, then decode samples with `TryGetTerrainPageHeight`.

`tests/sdk_consumer/terrain_readback_corpus.h` also pins this path for both noise
layouts. Its generated field is the Editor terrain with 64 samples over 31.5 m, so the
revision has 3 × 3 pages of 21 cells. The module tests, the Editor tests and
the installed SDK consumer each cook it and compare one manifest digest. The
consumer reads the revision page by page, so the Editor and the SDK check the
same bytes. The Editor tests also compare the World preview with the decoded
pages:

- Each mesh vertex lies within half a quantum of its decoded height.
- Each mesh normal comes from central differences, as the decoded normals do.
  It lies within `sqrt(2) × quantum / spacing` radians of the decoded normal,
  the largest gradient change that half-quantum height errors allow. That is
  2.8 mrad for the corpus.

Both layouts meet this bound. The cubic layout's crease at lattice edges is in
the source heights, so the decoded pages keep it.

## Import Earth terrain in the native Editor

In a default World choose **Add Terrain → Import → Import Earth terrain…**.
Check the latitude and longitude, initially taken from the World's Earth
observer. Choose **Download and preview** to request the area. Check the
preview and apply the edit to keep it. Cancel leaves the previous draft in
place. Opening a World makes no terrain download.

The native Editor uses managed Python and the public
[Copernicus GLO-30 archive](https://registry.opendata.aws/copernicus-dem/).
The host receives your IP address and requests for a degree tile and nearby
blocks, which can reveal the approximate location. A request reads up to
21 MiB over HTTPS with a 45 second deadline. No account or API key is needed.
A missing tile, an unsupported file layout, or a crop crossing a degree
boundary stops the import. Move the centre or use **Choose Height Source…**
with a local grayscale PNG or sampled JSON file. Use the regional workflow
below for detailed bare-earth surveys.

The 33 × 33 preview covers approximately 1,024 m per side. East is +X and
north is −Z. A local tangent-plane approximation and bilinear interpolation
place surface samples 32 m apart. Trees and buildings can affect heights.
The World scales all axes by eight, so each 4 m local interval spans 32 m
in the scene. The centre becomes Y = 0. The embedded `copernicus` record
stores its coordinates, EGM2008 elevation, tile name, SHA-256 of the header
and compressed blocks in read order, credit and terms. Save the World to
reuse the samples offline. When distributing the derived terrain, copy the
credit from the Import panel and follow the
[Copernicus licence and disclaimer](https://dataspace.copernicus.eu/explore-data/data-collections/copernicus-contributing-missions/collections-description/COP-DEM).

## Import a regional elevation survey

The optional native host tool in `tools/terrain-import` takes a fine digital
terrain model (DTM) and a coarser surrounding survey. It writes two ordinary
terrain revisions because version 1 has one sample spacing per revision. It
also exports a static GLB of the joined surface for **World → Import scene…**.
The tool leaves the editor's embedded heightmap limits unchanged.

Use a configured native build and a private Python environment. These commands
use the macOS Development preset and Python 3.12. The runtime and SDK do not
depend on Rasterio.

```sh
cmake --build --preset macos-clang-development --target ludus_terrain_import
export LUDUS_TERRAIN_IMPORT="$PWD/out/build/macos-clang-development/tools/terrain-import/ludus_terrain_import"
python3 -m venv out/import-venv
out/import-venv/bin/python -m pip install rasterio==1.5.2 numpy==2.5.5
out/import-venv/bin/python -O tools/terrain-import/test_import_dtm.py -v
out/import-venv/bin/python tools/terrain-import/import_dtm.py recipe.json "$LUDUS_TERRAIN_IMPORT" out/region
```

Give each crop its source, licence and attribution. Confirm redistribution rights
before packaging. Use local files with embedded georeferencing and NoData masks.
The following example assumes two surveys that share a vertical datum. Paths
are relative to `recipe.json`. Replace the example credits with the actual terms.

```json
{
  "version": 1,
  "datumOffsetMetres": 1500,
  "fine": {
    "path": "summit.tif",
    "source": "Survey collection and crop identifier",
    "licence": "Terms for the summit crop",
    "attribution": "Summit survey provider and version"
  },
  "surroundings": {
    "path": "valley.tif",
    "source": "Surrounding survey identifier",
    "licence": "Terms for the surrounding crop",
    "attribution": "Regional survey provider and version"
  }
}
```

- Use single-band, unscaled Float32 GeoTIFFs with north-up square pixels in
  projected metres. Each file may occupy up to 128 MiB. Use odd square sides,
  small blocks and 0.5–1 m fine spacing. The host bounds comparison arrays
  to 1,201 samples per side and the surrounding mesh to 1,801 samples per
  side at 10–90 m. The importer rejects holes and nonfinite
  samples. For a 600 m area use 601 samples at 1 m or 1,201 at 0.5 m.
  For an 18 km surrounding use 1,801 at 10 m or 601 at 30 m. The comparison
  needs 10 m knots on fine-grid samples, including both ends. A page edge
  contains the greatest common divisor of the cell count and 100. The usual
  [revision limits](#limits-and-status) apply.
- The fine grid defines the centre and CRS. Only the surrounding field can be
  reprojected and bilinearly sampled during import. Record prior conversions in
  each input's optional `preparation` string. Verify vertical alignment upstream.
  The shared offset translates Y into local metres. It cannot convert datums.
- Choose a new destination. The command stages both revisions, decodes every
  cooked page and publishes the directory after mesh and comparison export.
  It prints page counts, cooked bytes and wall times for each native cook and
  readback including worker startup. The manifest and page pack live in
  `fine/` and `surroundings/`. `terrain.source.json` records input hashes,
  coordinates, spacing, credits, alignment and the transition perimeter.
- The GLB origin is the fine grid's centre at the supplied vertical offset.
  X points east, Z south and Y up. The surface keeps every fine sample and
  removes coarse triangles inside the first coarse ring outside the fine square.
  Four strips join existing vertex indices on those rings, sharing positions
  and shading normals. The regression checks winding, edge incidence and area.
  The full coarse revision still overlaps the fine one. Do not draw both
  revisions uncut or query the coarse surface under the fine patch.
- Keep `LICENSE.txt` alongside `region.glb` for the scene importer's licence
  collection. The GLB contains the same credits. The source descriptor is a
  companion file. Place imported `terrain.source.json` descriptors under
  `terrain-sources/` (or `terrain-sources/<region>/`) so native, World and
  browser packaging (`stage_terrain_credits` in
  `scripts/python/ludus_tools/terrain_credits.py`) validates credits, refuses
  `redistribution: "restricted"` entries, copies notices into
  `licenses/Terrain/CREDITS.txt` and points `NOTICE.txt` at them.
- For runtime physical queries and collision across both revisions and the
  welded transition strip, initialize `RegionalTerrainCollision`
  (`ludus/gameplay/terrain/regional_terrain.h`, `Ludus::GameplayTerrain`) from
  the `fine/` and `surroundings/` manifests, page packs and
  `transition.outerFirst`/`outerLast` ring. It builds the same four-sided
  strip topology as `region.py`, cooks it into a `PhysicsCollision`
  `TriangleMesh`, samples the fine revision at its native resolution inside
  the fine footprint, and excludes coarse cells inside the outer ring so
  queries and rays never strike hidden coarse geometry.
- Automatic binding to editable World terrain and interactive Editor and
  native Run grazing-angle inspection remain open in
  [#3068](https://github.com/The-Ludus-Project/Ludus/issues/3068).

### Inspect and treat steep cliffs

Use **Analyze terrain mesh…** on a selected World entity to inspect the source
mesh. See [terrain editing](../../architecture/terrain.md) for the map legend and
the undoable **Relax steep slopes** brush for editable height grids.

The standard indexed raster upload checks meshes with supplied normals when
every face and normal points into the positive local Y hemisphere. Where a
corner normal faces into its triangle, the renderer gives that corner a private
vertex with the geometric face normal and drops its stale tangent. Other
corners keep their shading. This geometric test can also match other upward
sheets. Mixed winding, degenerate faces, meshes without source normals,
visibility geometry and reference transport keep their existing paths. The
repair leaves the source mesh, positions, texture coordinates and collision
unchanged. A deep crease can still cast a shadow.

The regional importer accepts two independent, optional recipe fields.

- Set `cliffEdgeRiseMetres` to a positive value such as `4` to bisect steep
  edges in the fine GLB interior. Both endpoints must be inside the perimeter,
  and rise must exceed both the threshold and horizontal run. Each incident
  face shares the midpoint. Survey vertices, the perimeter, transition strip
  and cooked grids stay fixed. Inspect `transition.addedTriangles` in
  `terrain.source.json`. A smaller threshold can increase the count of thin
  triangles. Subdivision preserves the surface and adds no survey detail.
  Increase the threshold if the export exceeds eight passes or one million
  additional triangles.
- Supply `cliffTexture` to bake a repeating local RGB texture onto steep slopes
  in the fine patch. For example, add the following object alongside `fine`
  and replace the example credits with the actual terms.

```json
{
  "cliffTexture": {
    "path": "rock.png",
    "repeatMetres": 4,
    "source": "Rock texture identifier",
    "licence": "Redistribution terms",
    "attribution": "Texture creator"
  }
}
```

Use a square 8-bit RGB PNG, 2–1024 pixels per side, up to 8 MiB, under the
recipe folder. The repeat distance ranges from 0.1 to 100 m. The bake samples
three local projections in linear colour and weights them by the fourth power
of each normal component. Colour fades to white on gentler surfaces and at
the patch border. The GLB embeds a base-colour atlas and duplicates render
vertices for UV seams. The budget allows 65,535 affected triangles with
16 × 16 texels each, including gutters. Large triangles can undersample
fine detail. Inspect the result at the intended camera distance. This export
does not supply a normal map or change existing GLB materials.

### Evaluate detail below 10 m

`comparison.json` reports height RMSE, maximum absolute error and the 10th,
50th and 90th slope percentiles. Compare `survey.png`, `baseline.png` and
`candidate.png` under the same orthographic overhead view and north-west light.
The baseline interpolates a 10 m subsample of the fine survey. The candidate
adds two crossed waves with slope weighting, bounded by 0.25 m and fading to
zero at survey knots. It never enters the cooked pages.

A 600 m Corvara control at 0.5 m in EPSG:25832 (centre 720025 E, 5159585 N)
used the [South Tyrol DTM](https://geonetwork1.civis.bz.it/geonetwork/srv/api/records/p_bz:Elevation:DigitalTerrainModel-0.5m)
from Provincia Autonoma di Bolzano – Alto Adige (CC0 1.0). Its 18 km
surroundings used [TINITALY 1.1](https://doi.org/10.13127/tinitaly/1.1),
Tarquini, Isola, Favalli, Battistini and Dotta, INGV (2023), CC BY 4.0,
cropped at 10 m and reprojected from EPSG:32632. The two revisions took 144
and 324 pages, respectively, or 6,131,648 and 13,796,048 bytes.

| Corvara surface | Height RMSE (m) | Slope P10 / P50 / P90 (degrees) |
| --- | ---: | --- |
| Survey | 0 | 1.72 / 6.94 / 24.96 |
| Interpolated | 0.35752 | 1.56 / 6.63 / 20.82 |
| Added waves | 0.35779 | 1.54 / 6.63 / 20.93 |

Defer the wave method. The small gain in upper slope percentile left the
terrain smoother than the survey and increased height error.

### Reproduce the reprojected Lagazuoi control

The [MASE geoportal](https://sim.mase.gov.it/pst/) offers **DTM 1x1**,
*Area Dolomitica*, contract 145. This control used features 8903, 8904,
9264 and 9265. The tiles are Float32 on a 0.00001° EPSG:4326 lattice. The
1 m projected grid below is a resampled control. Use the Corvara case above
to test native fine spacing.

1. Obtain the four `areadolomitica_145_D465{2,3}12{00,01}_0101_DTM.tiff`
   tiles from MASE. Check that the archive's dataset identifier matches the
   [national catalogue entry](https://www.dati.gov.it/node/view-dataset/dataset?id=1fcd2d08-995d-44c4-8392-5593f1bea895).
   The archive lacked an XML metadata file. Verify the terms for your copy
   before distribution and credit the Ministero dell'Ambiente e della
   Sicurezza Energetica and the changes you made.
2. Open the tiles with Rasterio and call `rasterio.merge.merge(tiles, nodata=-9999)`.
   Pass band 0 of the returned array and its transform to
   `rasterio.warp.reproject`. Use `src_crs="EPSG:4326"`,
   `dst_crs="EPSG:32632"`, `src_nodata=dst_nodata=-9999`, bilinear resampling
   and `rasterio.transform.from_origin(730424.5, 5157385.5, 1, 1)` for
   the destination. Write a single-band Float32 GeoTIFF of 601 × 601
   samples with that transform, CRS and NoData value. Check all 361,201
   samples. This run yielded heights from 2,283.617 to 2,766.327 m.
3. Request a GeoTIFF from the [TINITALY WCS](https://tinitaly.pi.ingv.it/TINItaly_1_1/wcs)
   with WCS 2.0.1 `GetCoverage`, coverage ID `TINItaly_1_1__tinitaly_dem`,
   subsets `E(721720,739730)` and `N(5148080,5166090)`, format `image/tiff`.
   Check the 1,801 × 1,801 samples at 10 m in EPSG:32632.
4. Set the recipe offset to 2,282 m and record the mosaic and reprojection
   in `fine.preparation`. The joined surface is centred at 730725 E, 5157085 N.
   The fine crop used 36 pages and 1,533,008 bytes. The surrounding revision
   used 324 pages and 13,796,048 bytes. The wave trial increased height RMSE
   from 2.90804 m to 2.90844 m.

Recheck all trail elevations and collision before replacing a playable scene.
The new survey can move the surface by several metres at existing landmarks.

## Elevation recipe (`terrain_noise.h`)

`ComputeTerrainElevation(shape, key, x, z)` sums `TERRAIN_NOISE_OCTAVES` octaves
of addressed two-dimensional gradient noise and remaps the result into the
shape's elevation bounds. `TerrainNoiseShape` carries the minimum and maximum
elevation, the first octave's feature size in metres, the roughness ratio and a
`TerrainNoiseProfile` (`Hills`, `Ridges`, `Flat`). The lattice is global: every
gradient is sampled from FoundationMath's addressed Philox by its lattice
coordinates and octave, so the mesh resolution and traversal order never change
a height. `CanSampleTerrainNoise(shape, halfExtentMetres)` rejects shapes whose
highest octave would address a lattice point beyond
`MAX_TERRAIN_LATTICE_POSITION`.

### Noise layouts and the fade migration

`TerrainNoiseLayout` names the lattice addressing, gradient set, fade and octave
layout. Store its integer with generated content: `TryGetTerrainNoiseLayout`
reads it back and rejects versions this build does not implement, and
`CanSampleTerrainNoise` rejects a shape with an unknown layout.

| Layout | Fade | Status |
| --- | --- | --- |
| 1, `CubicFade` | `3t^2 - 2t^3` (FoundationMath `SmoothStep01`) | Frozen. Every terrain recipe saved before the layout was recorded, and every cook replay of one |
| 2, `QuinticFade` | `6t^5 - 15t^4 + 10t^3`, evaluated as `t^3 (t (6t - 15) + 10)` without fused multiply-adds | Current (`LATEST_TERRAIN_NOISE_LAYOUT`, `TERRAIN_NOISE_LAYOUT_VERSION`); new content records it |

Both layouts read the same gradients at the same lattice addresses, with the
same octave order and normalization; only the fade that blends a cell's four
gradients differs. They therefore agree wherever both fade weights are 0, ½
or 1. Values and first derivatives are continuous across lattice edges in both
layouts. The cubic's second derivative is `6 (1 - 2t)` times a gradient
difference, nonzero at both ends of a cell, so it jumps across each edge; that
crease shows in derivative-derived normals and slope fields. The quintic's
first and second derivatives vanish at both ends, which closes the jump.

The design calls for the quintic, but changing layout 1 would move the terrain
of every saved World. Ludus therefore keeps layout 1 exactly as it was and
adds the quintic as layout 2:

- The World editor's terrain recipe stores the layout in `noiseLayout`. A
  recipe without the field, as every World saved before it does, is layout 1
  and keeps its heights and surface variation. New terrain records layout 2.
  Editing an existing terrain keeps its layout, because a different fade would
  move its saved heights under any sculpt strokes; add a new terrain to use
  layout 2.
- A cooked revision records the layout in its manifest's `RecipeVersion`
  (`terrain_cook.h`), so a replay regenerates the field with the same fade.
- `TerrainNoiseShape::Layout` defaults to the latest layout for new content.
  Readers of stored recipes set the layout the data records.

The module tests pin a digest of a golden grid for each layout; a different
digest requires a new layout version, never an updated constant. A fixed-key
lattice-seam test measures one-sided values and derivatives on both sides of a
lattice edge: values and slopes match for both layouts, the cubic's second
derivative jumps, and the quintic's is zero on both sides. The cook tests run
each layout through two page partitions, a scrambled page order and a
save/reopen replay from the recorded `RecipeVersion`.

## Derived fields (`terrain_fields.h`)

All fields share a `TerrainFieldGrid` (columns along X, rows along Z, and the
metres between samples on each axis) and borrow caller storage through
`BorrowedView`. Cells may be rectangular, as when a terrain's width and depth
differ but its sample counts match; distances, slopes and areas use each axis's
own spacing. Each
operation validates its inputs, allocates scratch, then writes; any failure
leaves every output unchanged and returns a `TerrainFieldStatus`.

| Operation | Output | Notes |
| --- | --- | --- |
| `TryComputeTerrainSlope` | Rise over run per sample | Central differences, one-sided at the border |
| `TryComputeTerrainAspect` | `TerrainAspectSample` (radians clockwise from North `-Z` in `[0, 2*pi)` plus `IsDefined`) | Physical-spacing central differences; `IsDefined == false` when slope is at or below `MinimumSlope` so consumers take an explicit flat-ground branch |
| `TryComputeTerrainCurvature` | `TerrainCurvatureSample` (`MeanPerMetre`, `ProfilePerMetre`, `TangentialPerMetre` in m⁻¹) | Convex-positive (ridges/crests > 0, gullies/cliff feet < 0, planes = 0); central 3×3 differences indoors, one-sided second differences at domain borders |
| `TryComputeTerrainLocalRelief` | `TerrainLocalReliefSample` (`RelativeElevationMetres` and `ElevationSpanMetres` in metres) | Distinguishes local prominence from absolute elevation over a physical disk of `RadiusMetres` |
| `TryComputeTerrainExposure` | Reference-season exposure in `[0, 1]` | Smooth shading normal dot reference direction (same compass azimuth convention as aspect) with optional static terrain horizon shadowing; excludes live weather and moving clouds |
| `TryComputeTerrainDrainage` | Filled elevation, `TerrainFlowDirection`, accumulation and a `TerrainDrainageSummary` | Whole-domain Priority-Flood depression filling, then D8 steepest descent on the filled surface |
| `TryComputeTerrainWetness` | Wetness in `[0, 1]` | Topographic wetness index `ln(a / tan b)` remapped by `TerrainWetnessParameters`; `a` is the upslope area over one sample's contour width |

Derived field version 2 (`TERRAIN_FIELDS_LAYOUT_VERSION`) computes slope differences, D8 drops and cell widths
in binary64. Attribute version 1 (`TERRAIN_ATTRIBUTES_LAYOUT_VERSION`) pins the aspect, curvature, local relief and
static reference exposure conventions jointly for terrain material rules ([#3067](https://github.com/The-Ludus-Project/Ludus/issues/3067))
and environment generation recipes (`Ludus::ProceduralEnvironment`, `environment_fields.h`, [#3458](https://github.com/The-Ludus-Project/Ludus/issues/3458)).
World axes are `+X` East, `+Y` Up and `-Z` North (`+Z` South): aspect azimuth `0` faces North (`-Z`), `pi/2` faces
East (`+X`), `pi` faces South (`+Z`) and `3*pi/2` faces West (`-X`). `ComputeTerrainCompassDirectionWorld` maps an
azimuth to `(sin(a), 0, -cos(a))`. Regenerate stored derived fields from the source heights when
upgrading. A near tie that rounded to equal drops in version 1 can now select
a different neighbour. The cooked height format is unchanged.

Slope preparation needs one scratch float32 per sample. If a slope or fill
depth exceeds the finite float32 range, the operation returns `InvalidArgument`
and preserves all outputs. Reduce the elevation span, or increase the spacing
for an excessive slope. On `AllocationFailed`, free scratch memory before
retrying the complete grid.

Thanks to Bart Wronski for the [comparison of grid difference stencils](https://bartwronski.com/2021/02/28/computing-gradients-on-grids-forward-central-and-diagonal-differences/)
that prompted the range checks. The interior samples remain centred on their
grid points and each boundary uses a one-sided difference.

Drainage is deterministic and acyclic by construction. Depressions fill to
their spill level. A sample without a strictly lower neighbour, which happens on
flats and inside filled lakes, drains along the flood's spanning forest toward
its spill point instead of following an epsilon gradient, so filled heights stay
exact. Ties between equally steep neighbours resolve in `TerrainFlowDirection`
order. Accumulation counts the sample itself plus every upstream sample; the
summary's `OutletAccumulation` equals the sample count, which the tests use as
the conservation check. A streamed page is not a hydrology boundary: pass the
complete drainage domain.

## Material rules and patch palettes (`terrain_materials.h`)

A `TerrainMaterialRule` names a stable global material ID and a positive
weight. Its optional ranges select elevation (metres), slope (rise over run),
wetness, mean curvature (inverse metres) and angular distance from a compass
bearing (degrees). Supply `TryComputeTerrainAspect` and
`TryComputeTerrainCurvature` results when those ranges are constrained.
A 355° bearing is 5° from north. Flats fail a directional rule. Use positive
mean curvature for ridges and negative values for gullies or cliff feet.
All derivatives use the grid's X and Z sample spacing. The plane regression
requires the same slope class at 1 m and 10 m spacing, with slope within
0.000001 m/m of 0.5 even at the edges.

In layout version 2, membership is one within the inclusive interval and
falls smoothly to zero across the feather outside it.
`TryEvaluateTerrainMaterialWeights` multiplies the memberships by the rule
weight. Variation in [0, 1] bounds a fractional perturbation addressed by
seed, column, row and material ID. Rules sharing an ID share that random
draw. Normalize the resulting weights per sample. If all vanish, the first
rule takes weight one and the summary counts an unmatched sample.
An optional nonzero `PhysicalId` writes a separate caller-owned field for
samples with positive membership. Last matching explicit write wins. Visual
strength, random variation, fallback, paint and palette selection have no
effect on that field. The Editor starts it at zero. A gameplay physics adapter
is separate work.

`TryBuildTerrainPatchPalettes` divides the grid's cells into patches of
`TerrainPatchLayout::CellsPerPatch` and gathers each patch's palette from its
footprint plus `HaloSamples` on every side, so neighbouring patches agree on the
materials at their shared edge. A palette lists at most
`TERRAIN_PATCH_MATERIAL_CHANNELS` material IDs in ascending order; rules that
share an ID share a channel. Channel weights are quantized so each sample sums
to `TERRAIN_MATERIAL_WEIGHT_ONE`. When a footprint needs more materials than
the channels allow, the build returns `PaletteOverflow` and the
`TerrainPaletteSummary` names the first overflowing patch and its material count
instead of dropping a layer, as the
[surface material contract](../../architecture/terrain.md#surface-materials-and-attached-systems)
requires. Physical soil remains a separate field; visual palette reduction never
changes it.

For incremental cooking, keep the last accepted source weights, palettes and
patch bytes. Pass them to `TryRefreshTerrainPatchPalettes` with the current
weights in the same order and with the same IDs, grid and layout. Otherwise
request a full build with an empty previous view. `TerrainPatchUpdate` reports
which patches were regenerated and the active input mask for each changed
footprint. Overflow reports all offending patches without replacing accepted
palettes or bytes. The World editor reevaluates the source grid, sums rules
by global ID, then replays the separate paint layer. Comparing those combined
weights includes shared edges, corners and the one-sample halo. Only changed
footprints regenerate weight pages. Mesh and base-colour image generation
still run over the full surface. See [authoring and picking](../../development/editor-workspace.md#s4-scene-authoring).

### Lagazuoi material comparison

The trial uses the [Dolomites-Survival winter assets](https://github.com/The-Ludus-Project/Dolomites-Survival/tree/667bffb9f4a60528d60848617644e168a7fc9f00/assets/terrain)
at revision `667bffb9`. Crop rows and columns 888–912 inclusive from the
1801 × 1801 DEM and the corresponding winter base-colour atlas. Keep the
10 m spacing and subtract 2636 m from elevations to fit the Editor's local
height range. The resulting 240 m square has 16 patches of 6 × 6 cells.
The control maps the crop's texel centres to the same vertices as the
rules. Both views use the same authored directional light and raster graph.

| View (640 × 480) | Winter atlas | Authored rules, seed 2717 |
| --- | --- | --- |
| Editor viewport | ![Editor with the baked winter atlas](../../assets/terrain/lagazuoi-editor-baked.png) | ![Editor with the rule-generated weights](../../assets/terrain/lagazuoi-editor-rules.png) |
| Native Run | ![Player looking along the baked ridge](../../assets/terrain/lagazuoi-run-baked.png) | ![Player looking along the rule-generated ridge](../../assets/terrain/lagazuoi-run-rules.png) |

The Editor eye is (230, 275, 282) m looking at (0, 8, 0) m, +Y up, with a
vertical field of view of 1 radian. The native player spawns at (117, 110,
111) m, pitch −13° and yaw 38°. The rules put lighter snow on the crest and
cool grey rock on the steep face. The background outside this crop is empty.

On Linux with an Intel Core i5-8265U and UHD Graphics 620 (Vulkan), the
Clang 23 development build (`-O1`) averaged **5.99 ms** per full cook during
a concurrent build. The **3,136 bytes** of resident RGBA8 weights are
16 × 7 × 7 × 4 bytes. This measures the crop only.

For a Linux build with Editor preview and tests enabled, put the three files
`lagazuoi-region.f32le.zlib`, `lagazuoi-winter-environment.gltf` and
`lagazuoi-winter-4.bin` in `out/lagazuoi`. Run from the repository root with
a Vulkan desktop session and a fresh output directory.

```sh
build=out/build/linux-clang-development
cmake --build "$build" --target ludus_editor_tests ludus_terrain_player_trial
python3 tests/sdk_consumer/cliff_world/material_trial.py out/lagazuoi "$build" out/material-trial
```

The trial saves and reopens the World, captures the Editor viewport graph,
then runs the prepared snapshots through the native player scene, camera
and raster renderer using the cliff trial driver. The original rule JSON
is in `apps/editor/tests/terrain_material_trial.cpp` and the saved World.
`metrics.json` records the mean of 100 full `BuildTerrain` calls, including
mesh, fields, pages and colour baking. Resident weight bytes include shared
edge copies and exclude palettes, scratch fields and the presentation image.

Thanks to S. Tarquini, I. Isola, M. Favalli, A. Battistini and G. Dotta for
[TINITALY, a digital elevation model of Italy with a 10 meters cell size](https://doi.org/10.13127/tinitaly/1.1),
version 1.1, INGV (2023), [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
The views derive from the game's regional crop, rebased and recoloured here.

## River channels (`terrain_rivers.h`)

Rivers read the drainage outputs of one complete domain. A sample is a channel
when its contributing area, accumulation times the sample area, reaches
`TerrainRiverParameters::MinimumCatchmentSquareMetres`. Contributing area grows
downstream, so every channel drains through channels to an outlet.

`TryExtractTerrainRivers` turns the channels into a network of
`TerrainRiverSegment`s. A segment starts at a source or a confluence, visited in
ascending sample index, and runs downstream to the next confluence or outlet.
A segment that ends at a confluence repeats that sample as its last point, which
is also the first point of the downstream segment, so the polylines join. Each
segment links to its downstream segment and carries its Strahler order. Callers
supply the point and segment storage; too little storage returns
`CapacityExceeded` with the required counts in the summary. Routing that does
not strictly increase accumulation downstream is rejected as `InvalidRouting`,
which also rules out cycles.

`TryCarveTerrainRivers` cuts a channel profile into the terrain. Channel depth
and half-width are power laws of contributing area, with authored coefficients
and exponents in the parameters. The bed of a channel sample is its filled
elevation minus the depth, so the bed descends downstream wherever the filled
surface does. Samples within the half-width are lowered to the bed, and a smooth
bank of width depth over `BankSlope` blends back to the original surface. The
carved surface is the minimum over every profile and the original, so it never
raises terrain and does not depend on traversal order. Each sample takes its
water level from the channel that set its lowest target, so the cut and the
water agree. Profile distances are in metres, so rectangular cells cut the
same shape. A profile reaches at most `MAX_TERRAIN_RIVER_STENCIL_SAMPLES`
samples of the finer axis; wider profiles are clamped and counted.

Carving can move a watershed. Rerun `TryComputeTerrainDrainage` on the carved
surface before deriving slope, wetness or materials from it.

## Landform guides

`TryApplyTerrainLandforms` in `terrain_landforms.h` adds the relief of authored
guides to a complete height field. It writes a new field and never changes the
source, so imported elevations stay available below the guides.

| Kind | Geometry | Effect |
| --- | --- | --- |
| Ridge | Open path, 2 through 32 controls | Raises the ground |
| Valley | Open path, 2 through 32 controls | Lowers the ground |
| Basin | Closed outline, 3 through 32 controls | Lowers the ground inside it |
| Plateau | Closed outline, 3 through 32 controls | Raises the ground inside it |

A guide has its full relief within half its width of the path, or inside its
outline and within half its width around it. Beyond that the relief fades to zero
over the falloff. Variation takes away up to its share of the relief, in a
pattern addressed by position and seed, so moving a control does not shift it.

Guides combine by these rules, whatever their order:

- Of the guides that raise the ground at a sample, the largest relief counts.
  Branches therefore join their range at one height instead of adding up.
- The same holds for the guides that lower it.
- The raising and lowering reliefs add.

A **lock** protects a place such as a saddle. Inside its radius the summed relief
of all guides is exactly the locked value. It blends back to the guides over the
falloff of the guide that owns the lock. A lock fixes the relief above the source,
so sculpting applied after the guides still changes the final ground there.

Each sample depends only on its position, its source height and the guides:

- A sample outside every footprint keeps its exact source height.
- Moving a guide changes only samples of its old and new footprints.
- Tiles that share a border sample at the same position agree on it.

Drainage is not local in this way. Solve
[rivers and lakes](#rivers-lakes-and-shores) again on the whole domain after a
guide moves. `EvaluateTerrainLandforms` reports the guides and the lock that act
at one position, including the one that decides most of the relief.

Guides that contradict each other return `Conflict` with the guide to change, and
leave every output unchanged. `FindTerrainLandformConflict` runs the same check
without a grid:

| Conflict | Resolve it by |
| --- | --- |
| `OutlineCrossesItself` | Reversing the controls between the two crossing segments |
| `RidgeCrossesValley` | Locking a pass at the crossing, or moving one path. Paths that only end at each other are fine |
| `LockOffGuide` | Leading the guide back through the lock, or removing the lock |
| `LocksDisagree` | Giving overlapping locks one relief, or moving them apart |

The Editor keeps guides in the terrain recipe and applies them to the generated
or imported base, before rivers and sculpt strokes. See
[lay out landforms](../../development/editor-workspace.md#lay-out-landforms).

## Rivers, lakes and shores

`TrySolveTerrainWaterways` in `terrain_waterways.h` solves the water of one complete drainage domain from
authored constraints:

- **Outlets** are border samples where water may leave. Without one, the whole
  border drains. `FindNearestTerrainBorderSample` snaps an authored point.
- **Lakes** hold an authored water level over a point in a hollow.
- **Crossings** protect the ground around two landings. A river must pass
  between them, and no channel or bank cuts the landings.

Each pass routes the terrain, carves the channels with the
[river profile](#river-channels-terrain_riversh) and routes the carved ground
again. The solve settles when every channel of the new routing stays in ground
the last pass cut or flooded. It stops after `MaximumPasses`, at most 16, and
reports `Unsettled`. Cuts never exceed `MaximumCutMetres` below the input ground.
A river crosses standing water along the lowest ground below it, so its cut
stays off the shore. With a moved outlet, the river keeps to the valley floor
and follows the closed border to the new outlet.

The outputs are:

| Output | Contract |
| --- | --- |
| Carved ground | Never above the input. A river's level never rises downstream |
| Water surface | One level per sample; above the ground exactly where the sample is wet |
| River paths | Segments as in `terrain_rivers.h`, with a water level at each point |
| Lakes | Level, depth, area and the authored lake, if any |
| Shores | Polylines on the terrain's triangles at the lake level, closed unless they reach the border |
| Exclusions | Water, bank and crossing flags per sample |

A hollow that no channel crosses stays dry unless it holds an authored lake.
Standing water on a river becomes a lake once it is `LakeDepthMetres` deep.
Bank exclusion measures metres between sample centres, so it is exact on
rectangular cells. `TryWriteTerrainPlacementMask` turns the flags into a mask
for placement.

A constraint that cannot hold returns `Conflict`, names the constraint with the
measured value and its limit, and leaves every output unchanged:

| Conflict | Resolve it by |
| --- | --- |
| `LakeHasNoBasin` | Moving the lake into a hollow |
| `LakeIsDry` | Raising its level above the ground |
| `LakeAboveSpill` | Lowering its level to the limit |
| `LakeLevelsDisagree` | Using one level for connected water |
| `CrossingOnOutlet` | Moving the outlet or the crossing |
| `CrossingBlocksRiver` | Moving the crossing or reducing its landings |
| `CrossingFlooded` | Moving the crossing or lowering the water |
| `CrossingMissesRiver` | Moving the crossing to a river |
| `CutTooDeep` | Raising the cut limit, the lake or the minimum catchment |
| `Unsettled` | Raising the minimum catchment |

A lake whose catchment is smaller than the minimum has no outflow river. Dense
rivers on steep ground capture each other and can need cuts of 20 m or more;
raise the minimum catchment first. The solve works in memory on the complete
domain. It does not simulate flow, erosion or sediment.

The views below show one saved and reopened World: a 48 × 24 m watershed over
two pages, with an outlet, a lake at 17.5 m, a protected crossing and a dry
hollow on the far slope.

| Editor viewport | Player |
| --- | --- |
| ![Editor view of a river entering and leaving a round lake](../../assets/terrain/waterways-editor.png) | ![Player view down the same river and lake](../../assets/terrain/waterways-run.png) |

To repeat them on a Linux Vulkan desktop with an Editor preview build, run from
the repository root with a fresh output directory:

```sh
build=$PWD/out/build/linux-clang-development
output=$PWD/out/water-trial
mkdir -p "$output/run"
cmake --build "$build" --target ludus_editor_tests ludus_terrain_player_trial
QT_QPA_PLATFORM=offscreen LUDUS_TERRAIN_TRIAL="$output" "$build/apps/editor/ludus_editor_tests" "[.terrain-water-trial]"
"$build/apps/first_person_player/ludus_terrain_player_trial" "$output" --raster-trial "$output/run"
```

The first program writes `editor.png`, the World and its Play snapshot. The
second draws the snapshot through the native player's scene, camera and raster
renderer into `run/frame.rgba`, 640 × 480 pixels of 8-bit RGBA. The interactive
first-person player itself builds only on macOS and has not run this World.

## Roads and trails

`terrain_routes.h` plans a network of roads and trails between named places on
finished ground and water. Planning only draws lines. It never changes the
terrain and never states that a crossing can be used.

A network holds **nodes** (anchors and junctions), **edges** between them and
**waypoints**. The caller owns every ID. Two operations use it:

- `TryProposeTerrainRouteNetwork` adds the junctions and edges that connect
  every anchor.
- `TryRouteTerrainNetwork` derives the centre line, estimates and problems of
  each edge.

### Route classes

`TerrainRouteClass` sets the rules and the cost terms of a road or trail. Costs
are metres of extra route, so a climb cost of 5 means one metre of climb is
worth a detour of five metres.

| Field | Road default | Trail default |
| --- | --- | --- |
| Width | 5 m | 1.5 m |
| Maximum grade, rise over run | 0.12 | 0.25 |
| Minimum bend radius | 8 m | 2 m |
| Cut or fill limit across the width | 1.5 m | 0.75 m |
| Crossing policy | Bridge | Ford |
| Longest crossing | 40 m | 12 m |
| Deepest ford | Not used | 0.5 m |
| Climb cost per metre | 5 | 3 |
| Earthwork cost per m³ | 0.05 | 0.1 |
| Crossing cost | 40, plus 5 per metre | 10, plus 2 per metre |
| Switchback cost | 20 | 5 |

The defaults are starting points for a game, not an engineering standard.

### Search

An edge without waypoints takes the cheapest path of straight legs between
ground samples:

- Legs follow 48 headings, every offset of up to four samples per axis that is
  not a multiple of a shorter one.
- A bend turns at most 45°, and the legs beside it are long enough for an arc
  of the minimum radius.
- A sharper turn, up to 160°, is a switchback. It needs a dry, unprotected pad
  that the cut or fill limit can level.
- A leg that meets water crosses it in a straight line to the first dry bank.
  A bridge deck must clear the ground and the water between its banks.
- Protected areas keep out the whole width of the route.

An edge with waypoints is the centripetal Catmull–Rom spline through them. The
solver checks the spline and never moves it.

| Edge status | Meaning |
| --- | --- |
| `Routed` | Every rule holds. Its crossings are still unverified |
| `Rejected` | The spline breaks the listed rules. Each entry names the worst segment, its value and the limit |
| `EndBlocked` | An end lies in water, in a protected area or on the other end |
| `NoRoute` | The search finished and no path of its lattice keeps the rules |
| `SearchLimit` | The search stopped at its state limit first, so a route may exist |

A routed edge reports length, climb, descent, steepest grade, cut, fill,
crossing cost and switchbacks. `Direct` names the rule that the straight line
between its ends breaks first, which explains the detour. A `NoRoute` edge lists
**alternatives**: single changes, each checked by its own search, that would
admit a route, with the length of that route. Examples are a steeper grade, a
smaller bend radius, a longer span, a bridge or one protected area removed.

The search covers its lattice, not every possible road. A finer grid, a
waypoint or a moved junction can admit a route where the search found none.
Nothing limits the angle between two edges at a node.

Crossings are proposals. `TerrainRouteCrossing` holds the banks, span and
greatest depth of a line over water. The summary counts the connected parts of
the network with and without crossings, so a caller can tell what depends on a
bridge that does not exist yet.

### Proposals and edits

A proposal keeps every anchor, locked junction, locked edge, edge with waypoints
and node at such an edge's end. It replaces the other junctions and edges.
Starting from the node with the lowest ID, it repeatedly adds the cheapest path
from the connected network to a node outside it. The path may leave an existing
new edge between its ends, which creates a junction. This greedy tree adds no
loops and does not compare all networks. A replaced junction or edge that
returns at the same place keeps its ID.

Every edge is solved alone, from its lower node ID to its higher one, with ties
broken by sample and heading. The order of the inputs therefore changes
nothing, and rerouting one edge leaves the others and their IDs unchanged. The
network does not store derived lines. Solve it again after the ground, the water
or the rules change, and store `TERRAIN_ROUTES_LAYOUT_VERSION` with any line you
keep.

An independent reference in `modules/content/terrain/tests` sweeps all states of
64 small grids to a fixed point. It agrees with the search on whether a route
exists and on its cost.

The hidden `[.terrain-route-trial]` case plans a refused and a bridged network
in the Terrain panel on the native World viewport. It reads the presented
frames with and without the route lines. Every projected line vertex must
change, and the gaps of a dashed route must show the ground. Keep its window on
screen and uncovered; it writes both frames to `LUDUS_TERRAIN_TRIAL`. It passed
on 2026-12-24 on an Apple GPU with Metal; other backends have not run it.

```sh
build=$PWD/out/build/macos-clang-debug
output=$PWD/out/route-trial
mkdir -p "$output"
cmake --build "$build" --target ludus_editor_tests luslc
LUDUS_LUSLC="$build/tools/luslc/luslc" LUDUS_TERRAIN_TRIAL="$output" "$build/apps/editor/ludus_editor_tests" "[.terrain-route-trial]"
```

## Limits and status

| Limit | Value |
| --- | --- |
| Samples per grid axis | 2 through 4097 |
| Cells per tile edge | 1 through 256 |
| Rules per rule set | 16 |
| Cells per patch edge | 1 through 256 |
| Halo samples | 0 through 4 |
| River profile reach | 16 samples from the channel centre |
| Landform guides per terrain | 32 |
| Controls and locks per landform guide | 32 and 8 |
| Landform relief, width, falloff and lock radius | At most 128 m each |
| Outlets, lakes and crossings per solve | 8, 16 and 16 |
| Carving passes per solve | 1 through 16 |
| Bank exclusion reach | 256 rows |
| Samples per route solve | 65536 |
| Nodes, edges and waypoints per route network | 32, 32 and 128 |
| Route classes and protected areas per solve | 4 and 16 |
| Search states per path search | 400000 by default (`DEFAULT_TERRAIN_ROUTE_SEARCH_STATES`) |
| Cells per cooked page edge | 1 through 256 |
| Cells per cooked revision axis | 4096 |
| Pages per cooked revision | 4096 |
| Halo samples per cooked page | 1 |
| Local relief radius per axis | At most 32 samples (`MAX_TERRAIN_LOCAL_RELIEF_RADIUS_SAMPLES`) |
| Reference exposure horizon search | At most 64 samples (`MAX_TERRAIN_EXPOSURE_HORIZON_SAMPLES`) |

The tiled codec, queries and mesh export, elevation recipe, slope, aspect,
curvature, local relief, reference exposure, drainage,
wetness, rules and palettes, landform guides, river networks and carving, waterway solves, route networks, and versioned page
cooking have regression tests in `modules/content/terrain/tests`. Editor DTM imports,
stamps, thermal and hydraulic erosion, material and hole channels, coarse page
levels and blended material textures remain future pipeline work.
The World editor uses
these kernels to carve rivers and bake its terrain surface; see
[World authoring](../../development/editor-workspace.md#s4-scene-authoring).

## References

- John F. O'Callaghan and David M. Mark, *The extraction of drainage networks
  from digital elevation data*, Computer Vision, Graphics, and Image Processing
  28(3), pp. 323–344, 1984. D8 routing and accumulation.
- Richard Barnes, Clarence Lehman and David Mulla, *Priority-Flood: An optimal
  depression-filling and watershed-labeling algorithm for digital elevation
  models*, Computers & Geosciences 62, pp. 117–127, 2014. Border-seeded
  depression filling; Ludus routes flats along the flood forest instead of
  adding an epsilon gradient.
- Keith J. Beven and Mike J. Kirkby, *A physically based, variable contributing
  area model of basin hydrology*, Hydrological Sciences Bulletin 24(1),
  pp. 43–69, 1979. Topographic wetness index.
- Luna B. Leopold and Thomas Maddock Jr., *The hydraulic geometry of stream
  channels and some physiographic implications*, U.S. Geological Survey
  Professional Paper 252, 1953. Channel width and depth as power laws of
  discharge; Ludus uses contributing area as the discharge proxy.
- Arthur N. Strahler, *Quantitative analysis of watershed geomorphology*,
  Transactions, American Geophysical Union 38(6), pp. 913–920, 1957. Stream
  order.
- Kelley, Malin and Nielson, *Terrain Simulation Using a Model of Stream
  Erosion*, SIGGRAPH '88, pp. 263–268
  ([doi:10.1145/378456.378519](https://doi.org/10.1145/378456.378519)).
  Branching drainage networks as terrain structure; the branching-basin
  fixture uses a confluence across pages.
- Yuxiao Li, Mingze Xia, Xin Liang, Bei Wang and Hanqi Guo, *Preserving
  Discrete Morse-Smale Complexes in Error-Bounded Lossy Compression*, IEEE
  TVCG 32(7), pp. 6593–6609 ([arXiv:2409.17346](https://arxiv.org/abs/2409.17346)).
  A bounded pointwise error can still change critical points and their
  connections; the shallow-saddle fixture measures this for the height codec.
- Jean-David Génevaux, Éric Galin, Eric Guérin, Adrien Peytavie and Bedřich
  Beneš, *Terrain Generation Using Procedural Models Based on Hydrology*, ACM
  Transactions on Graphics 32(4), article 143, 2013
  ([doi:10.1145/2461912.2461996](https://doi.org/10.1145/2461912.2461996)).
  Landform primitives with a falloff around their skeletons; Ludus adds their
  relief to an existing field by the larger-relief rule and does not use the
  paper's construction tree or river classification.
- Ken Perlin, *Implementing Improved Perlin Noise*, GPU Gems 1, chapter 5.
  Smooth fade and balanced gradients.
- Ken Perlin, *Improving Noise*, SIGGRAPH '02 (ACM Transactions on Graphics
  21(3)), pp. 681–682
  ([paper](https://www.cs.rpi.edu/~cutler/classes/advancedgraphics/S23/papers/perlin_improving_noise_2002.pdf)).
  The cubic interpolant's nonzero second derivatives at the cell ends and the
  quintic replacement adopted as noise layout 2.
- Éric Galin, Adrien Peytavie, Nicolas Maréchal and Éric Guérin, *Procedural
  Generation of Roads*, Computer Graphics Forum 29(2), pp. 429–438, 2010
  ([doi:10.1111/j.1467-8659.2009.01612.x](https://doi.org/10.1111/j.1467-8659.2009.01612.x)).
  Anisotropic shortest paths over segment masks, with headings in the search
  state. Ludus makes the bend radius a limit on leg length, adds level
  switchback pads and lets a crossing span exactly the water it meets.
- Ferenc Pintér, *Large-Scale Terrain Rendering for Outdoor Games*, GPU Pro 2,
  chapter II.3. Procedural soil maps combined with artist paint.
- Lyle W. Zevenbergen and Colin R. Thorne, *Quantitative Analysis of Land
  Surface Topography*, Earth Surface Processes and Landforms 12(1), pp. 47–56,
  1987 ([doi:10.1002/esp.3290120107](https://doi.org/10.1002/esp.3290120107)),
  and Igor V. Florinsky, *Accuracy of Local Topographic Variables Derived from
  Digital Elevation Models*, International Journal of Geographical Information
  Science 12(1), pp. 47–61, 1998
  ([doi:10.1080/136588198242003](https://doi.org/10.1080/136588198242003)).
  Surface derivatives and mean/profile/tangential curvature.
- Andrew D. Weiss, *Topographic Position and Landforms Analysis*, ESRI User
  Conference, 2001. Neighborhood topographic position (local relief relative to
  surrounding mean elevation).
- Jeff Dozier and James Frew, *Rapid Calculation of Terrain Parameters for
  Radiation Modeling from Digital Elevation Data*, IEEE Transactions on
  Geoscience and Remote Sensing 28(5), pp. 963–969, 1990
  ([doi:10.1109/36.58986](https://doi.org/10.1109/36.58986)). Static directional
  incidence and terrain horizon shadowing.
