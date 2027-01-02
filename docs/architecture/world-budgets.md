# Landscape budgets and their measurement

**Budget contract and resident baseline.** [OW1](https://github.com/The-Ludus-Project/Ludus/issues/3453)
owns this page. It pins the reference workloads and the numeric budget table that
[open-world creation](open-world.md#streaming-and-scale) uses. It also records the measurement procedure and
the first measured baseline. The table lives in code, in `Ludus::WorldBudget`
(`modules/content/world_budget`). Editor preview, cooking and runtime admission read the same rows, so the
table on this page documents the code, not a second policy.

## Who reads the budget

| Stage | Consumer | What happens over budget |
| --- | --- | --- |
| Preview | The World **Terrain** panel states each cooked revision's estimated reads and peak CPU and GPU bytes next to its page summary | The panel names the limiting metric and the smallest coarser sample spacing or smaller extent that fits. It never changes the recipe. |
| Cooking | `CheckWorldBudget` before generation and cooking. The baseline calls it first; the Editor's terrain recipes are capped at 64 samples per side, far inside the resident row | The baseline refuses the workload and prints the limiting metric and reduction. A cook tool applies the reduction only on an explicit choice. |
| Runtime admission | `TerrainRevisionInput::MaximumGpuBytes` in the static terrain renderer, and `rhi::StorageLimits::ResourceBytes` on the device | `TryLoadRevision` returns `CapacityExceeded` before it prepares or uploads a page. The published revision remains drawable. |

`TryFindWorldBudgetReduction` tries one parameter at a time: up to four doublings of the sample spacing, then
halvings of the foliage density, the resident radius and the larger extent. It proposes the change with the
fewest steps and evaluates the result again. Metrics that only a measurement can supply stay *unverified* and do
not block a proposal. A workload that no single change can fit returns `NoReduction`. An example is a streamed
World checked against the resident row, which admits no reads after first control.

## Reference workloads

All three workloads use the planar terrain path, 256-cell pages, 32-cell render patches and 16-bit height codes.
The renderer path is the static terrain renderer with 48-byte vertices. The resident World starts at the
origin. The streamed Worlds are centred on it, so their routes cross negative page addresses.

| | Resident | Traversal | Stress |
| --- | --- | --- | --- |
| Extent | 1,024 × 1,024 m | 16,384 × 16,384 m | 65,536 × 65,536 m |
| Sample spacing | 1 m | 2 m | 4 m |
| Foliage | 0.25 placements per m², 32 m pages | 0.05 per m², 64 m pages | 0.002 per m², 128 m pages |
| Residency | Whole World | 2,048 m around each demand point | 4,096 m around each demand point |
| Route speed | 6 m/s walk | 20 m/s ride | 60 m/s flight |
| Route | Along Z = 512 m from X = 64 m to 960 m, then back to 704 m, at 1.7 m eye height, looking 100 m ahead and 10 m down | From (−4,000 m, 0) 8 km east across X = 0, a 180° turn-away, a 6 km diagonal, then a teleport to (−6,000 m, −6,000 m) | From (−20 km, 0) 40 km east, then teleports to (±30 km, ±30 km) |
| Data | Hills recipe: seed 3453, 0–120 m, 400 m features, roughness 0.5, quintic fade; one foliage layer, 2 m cells, 2 slots | Same recipe family with its own pinned seed, which OV1 publishes before the trial | Sparse desert recipe, which OV2 publishes before the trial |
| Measured by | The [resident baseline](#resident-baseline) | [OV1](https://github.com/The-Ludus-Project/Ludus/issues/3476) after OW2 and OW3 | [OV2](https://github.com/The-Ludus-Project/Ludus/issues/3477) after OW2 and OW3 |

Every run uses the `macos-clang-release` preset and an output of 1920 × 1080 at 60 Hz. It records the adapter
name the RHI reports. A **cold** start opens a World with no cooked products: it generates, cooks and writes
them before loading. A **warm** start opens the same World with its cooked products already on disk. Each
start is a separate process, so device, pipeline and allocation peaks do not carry over between runs.

## Budget table

The rows below are the `native-desktop-1080p60` profile. Its limits apply to a desktop-class GPU at 1920 × 1080
and 60 Hz in a release build. The calibration host is an Apple M5 with 16 GiB on macOS 26.6 through Metal.
Browser, Vulkan, D3D12 and lower-end profiles have no row yet. Each needs its own qualification, recorded per
backend and capability in the [GPU coverage ledger](../development/gpu-coverage-ledger.md).

| Metric | Resident | Traversal | Stress | Source |
| --- | --- | --- | --- | --- |
| Cold time to first control | 10 s | 20 s | 20 s | Creation trials OV0–OV2 |
| Warm time to first control | 3 s | 5 s | 5 s | Creation trials OV0–OV2 |
| Peak CPU bytes | 1 GiB | 2 GiB | 2 GiB | Includes cook scratch, staging and retiring copies |
| Peak GPU bytes | 384 MiB | 768 MiB | 768 MiB | Includes candidates and retiring revisions; resident stays under the 512 MiB RHI default |
| Reads before control | 256 MiB | 512 MiB | 512 MiB | Cooked products only |
| Reads per metre travelled | 0 | 256 KiB | 256 KiB | A resident World streams nothing |
| Frame CPU p99 | 16.7 ms | 16.7 ms | 16.7 ms | One 60 Hz period |
| Frame GPU p99 | 16.7 ms | 16.7 ms | 16.7 ms | One 60 Hz period |
| Worst frame | 33.3 ms | 33.3 ms | 33.3 ms | Two periods |
| Stall frames (over two periods) | 0 | 0 | 0 | On the warm route |
| Terrain CPU p99 | 0.75 ms | 0.75 ms | 0.75 ms | [Terrain targets](terrain.md#performance-and-delivery-gates): 0.5 ms selection plus 0.25 ms install |
| Terrain GPU p99 | 2 ms | 2 ms | 2 ms | [Terrain targets](terrain.md#performance-and-delivery-gates) |
| Foliage CPU p95 | 0.75 ms | 0.75 ms | 0.75 ms | [Foliage targets](foliage.md#qualification-and-backlog) |
| Foliage GPU p95 | 2.5 ms | 2.5 ms | 2.5 ms | [Foliage targets](foliage.md#qualification-and-backlog) |
| Generation | 30 s | 30 min | 60 min | Background work; it never blocks control in a streamed World |
| Preview | 0.25 s | 0.25 s | 0.25 s | From a recipe edit to a drawable preview |

These limits are proposed before the streamed trials. OV1 and OV2 either confirm a row or publish a revised one
with its measurements. They never loosen a row to pass a run.

## Measured, estimated and unknown values

Every value carries its provenance, and a report never mixes the kinds:

- **Measured**: recorded on the profile's hardware by the procedure below.
- **Estimated**: computed from the workload by the model below and the profile's calibration rates.
- **Lower bound**: an estimate that omits a component with no model. Foliage GPU cost has no model until
  [F1](https://github.com/The-Ludus-Project/Ludus/issues/1695) draws foliage, so peak GPU bytes for a forested
  workload is a lower bound.
- **Unknown**: there is no model or calibration for the metric. Frame percentiles, stalls and preview time are
  always unknown until measured.

A measured or estimated value above its limit is **over**. A lower bound above its limit is also over, because
the true value is larger. An unknown value, or a lower bound at or below its limit, is **unverified**. The
report names the over metric with the largest ratio to its limit. An excess over a zero limit outranks any
finite ratio.

### Estimation model

Cooked terrain uses `GetPageBlobBytes` per page plus one manifest per revision of at most 4,096 × 4,096 cells
and 4,096 pages. Each terrain page occupies one GPU vertex buffer of 64 patches of 33 × 33 vertices, and all
patches share one index pattern.

For a workload with foliage, the model counts 32-byte placement records, page records and a header, one layer
and one species per [LUFOL page set](foliage.md#lufol-page-sets). Divide the page count by 16,384 and the
estimated placement count by 2,097,152. Round each up and use the larger result. For example, the stress
workload needs 16 sets for its 262,144 pages even though its placements would fit in five. This is the
minimum implied by the two capacities. Terrain domain boundaries or uneven placement density can require
more sets. Measure the actual products during traversal.

- **Peak GPU bytes.** A resident World doubles its terrain bytes: a recook or reload keeps the published
  revision until the candidate is ready. A streamed World keeps a window of pages covering its resident radius.
  It adds one arriving and one retiring window edge in flight. Both add the profile's color and depth targets
  and its upload staging ring.
- **Peak CPU bytes.** The larger of two peaks. Cooking holds one revision's binary32 field and its share of the
  cooked products. Running holds the resident cooked products, a resident replacement copy and one page of
  prepared vertices.
- **Reads.** A resident World reads every cooked product before control. A streamed World reads its window
  before control and then the window width times the cooked bytes per square metre for every metre travelled.
- **Times.** Generation divides samples and placements by the measured cook rates. Warm time to first control
  adds the startup time, the reads divided by the read rate and the GPU bytes divided by the preparation rate.
  A cold start also generates what the first view needs: the whole resident World, or the streamed spawn window.

## Measurement procedure

Prepare the release preset with tests, build the GPU test executable and run the wrapper:

```bash
./init.sh --with-tests --preset-only macos-clang-release
```

```bash
./scripts/build macos-clang-release --target ludus_graphics_terrain_gpu_tests
```

```bash
./scripts/world-budget-baseline --executable out/build/macos-clang-release/modules/graphics/terrain/ludus_graphics_terrain_gpu_tests --cold-runs 3 --warm-runs 5 --output out/world-budget-baseline.json
```

The wrapper first runs the over-budget case, then the cold processes, each against an empty cache directory,
then the warm processes against the cooked cache. A last process compares the
[terrain submission paths](../modules/graphics/terrain.md#verify-stitched-terrain-and-submission-cost). Each process prints the estimate and the admission decision. It then prints each metric with
its value, evidence, limit and verdict, followed by the run record and the calibration rates. The definitions
are:

| Metric | How the run measures it |
| --- | --- |
| Time to first control | From opening the World until the first frame at the spawn pose is submitted. The ground page under the spawn point must already be decoded. A cold run includes generation, cooking and writing. |
| Peak CPU bytes | `PeakRequestedBytes` of the engine's `Containers` allocation domain over the process. Framework and driver memory is outside this domain. |
| Peak GPU bytes | `PeakResourceBytes` from `rhi::GetStorageUsage` after the route and a whole-revision replacement, plus the upload ring's staging backing from `rhi::GetUploadRingUsage`. It includes the 1920 × 1080 color and depth targets and the retiring revision. |
| Reads | Bytes returned by FoundationFilesystem reads of the manifest, page pack and foliage page set. |
| Frame CPU | Wall time from reading the previous GPU sample to the end of frame submission, including any wait for a frame slot. |
| Frame GPU | `GetGpuTiming` for frames whose timing is available. Terrain is the only GPU work, so it is also the terrain GPU time. |
| Terrain CPU | `TrySetView`, `Poll` and `Record`: per-view detail selection, draw preparation, publication and draw recording, in wall time. The run record splits it into selection and recording, and adds the CPU time that the thread itself used. |
| Stalls and worst frame | Every CPU frame time and every GPU frame sample. The device keeps one GPU probe in flight, so GPU times sample the route rather than cover every frame. A time longer than two 60 Hz periods counts as a stall. |
| Generation | Field generation, terrain cook, foliage cook and writes, in the cold run. |

The route renders offscreen without presentation pacing, one fixed 60 Hz step per frame. The record holds the
host's one-minute load average around each process, the median and spread of every measured metric, and frame
and terrain medians beside the percentiles. Other processes on the host can only slow a run. The calibration
therefore takes the best rate and the shortest startup over all runs; `Ludus::WorldBudget` rounds the rates down
and the startup up. Report the median and the spread of the warm runs, keep the cold runs separate, and publish
failures and over-budget results with the same detail as passes.

## Resident baseline

Captured on 29 December 2026 on the calibration host: Apple M5, 16 GiB, macOS 26.6, Metal, `macos-clang-release`,
1920 × 1080 offscreen, three cold and five warm runs of the pinned resident workload. The one-minute load average
was 11 to 12 around the runs. The route draws 11,521 frames over 1,152 m. The revision holds 16 pages, 53.5 MB of
vertices and 256 KB of index patterns. Detail selection draws about 27,000 triangles per view, in at most 14 draws.
The cold run cooks 262,653 foliage placements.

| Metric | Limit | Estimate | Cold runs | Warm runs (median, range) | Verdict |
| --- | --- | --- | --- | --- | --- |
| Time to first control | 10 s cold, 3 s warm | 1.15 s, 0.51 s | 0.65–0.73 s | 0.39 s (0.36–0.57) | Within |
| Peak CPU bytes | 1 GiB | 24.5 MB | 42.2 MB | 16.4 MB | Within |
| Peak GPU bytes | 384 MiB | 124.7 MB (lower bound) | 124.2 MB | 124.2 MB | Within |
| Reads before control | 256 MiB | 10.60 MB | 10.61 MB | 10.61 MB | Within |
| Generation | 30 s | 0.64 s | 0.36–0.44 s | — | Within |
| Frame CPU p99 | 16.7 ms | Unknown | 0.89–1.63 ms | 1.88 ms (1.22–2.06) | Within |
| Frame GPU p99 | 16.7 ms | Unknown | 0.51–1.42 ms | 1.80 ms (0.58–2.39) | Within |
| Worst frame | 33.3 ms | Unknown | 7.8–30.2 ms | 10.4 ms (8.3–12.9) | Within |
| Stall frames | 0 | Unknown | 0 | 0 | Within |
| Terrain CPU p99 | 0.75 ms | Unknown | 0.44–0.50 ms | 0.44 ms (0.43–0.54) | Within |
| Terrain GPU p99 | 2 ms | Unknown | 0.51–1.42 ms | 1.80 ms (0.58–2.39) | Over in two warm runs |
| Foliage CPU p95, GPU p95 | 0.75 ms, 2.5 ms | Unknown | Unknown | Unknown | Unverified |
| Preview | 0.25 s | Unknown | Unknown | Unknown | Unverified |

The byte estimates match the measurements. Peak GPU bytes is within 0.5 %: the estimate counts the 1 MiB
upload ring, while the Metal backend creates these buffers in shared memory and allocated no staging. Reads are
within 16 KB. The peak CPU estimate is high for a warm start and low for a cold one, because the model leaves out
the cook's working copies: the foliage cook's terrain tiles and the foliage set held both decoded and encoded.
Both peaks stay below 5 % of the limit.

Terrain CPU time fits its target in all eight runs. The run records split it as follows:

| Terrain CPU | Median over a run | p99 over a run |
| --- | --- | --- |
| Selection and draw preparation (`TrySetView`, `Poll`) | 0.095–0.115 ms | 0.21–0.31 ms |
| Recording (`Record`) | 0.099–0.118 ms | 0.23–0.28 ms |
| Both | 0.194–0.237 ms | 0.43–0.54 ms |
| Both, thread CPU time | 0.188–0.231 ms | 0.35–0.43 ms |

The renderer [groups the patches of a page and palette](../modules/graphics/terrain.md#group-draws-by-page-and-palette)
into one draw. The baseline of 15 December issued one draw per patch: `Record` took 0.83–1.06 ms at the median, and
terrain CPU p99 was 3.0 ms in its quietest run. On the same poses and host load as the grouped draws, the previous
path still takes 0.74 ms at the median and 1.87 ms at p99.

The wall-clock tails follow the host load. The calibration host also runs other work, so the same day has six series
of three cold and five warm runs:

| Load average | Terrain CPU median | Terrain CPU p99 | Thread CPU p99 | Runs within 0.75 ms |
| --- | --- | --- | --- | --- |
| 82–149 | 0.31–0.33 ms | 26–61 ms | Not measured | 0 of 8 |
| 30–39 | 0.27–0.30 ms | 3.2–16.5 ms | 0.45–0.52 ms | 0 of 8 |
| 16–48 | 0.24–0.29 ms | 0.64–6.2 ms | 0.40–0.47 ms | 2 of 8 |
| 15–20 | 0.23–0.27 ms | 0.42–2.7 ms | 0.37–0.43 ms | 4 of 8 |
| 12–17 | 0.16–0.25 ms | 0.51–1.07 ms | 0.37–0.38 ms | 4 of 8 |
| 11–12 (table above) | 0.19–0.24 ms | 0.43–0.54 ms | 0.35–0.43 ms | 8 of 8 |

The median and the thread's own CPU time fit the target in every series that measured them. Qualify wall-clock tails
only at a load average near the ten processors of the host.

Terrain GPU p99 exceeded its 2 ms limit in two warm runs, at 2.05 and 2.39 ms. In the busier series it stayed near
0.7 ms at the median. A lower GPU clock on the idle device would explain this, but no run measured the clock, so
treat terrain GPU time as unqualified.

The calibration in `Ludus::WorldBudget` comes from the best observation of each rate over the eight runs of 15
December, at load averages of 27 to 46:
2.6 million samples and 1.1 million placements cooked per second, 6.1 GB/s read, 130 MB/s of terrain vertices
prepared, and 0.097 s of device and pipeline startup. The quiet runs above were up to twice as fast. The calibration
keeps the slower rates, so its time estimates stay conservative.

The estimates for the streamed rows on this calibration are as follows. Traversal: 5.2 s cold and 2.2 s warm to
first control, 402 MB of GPU bytes as a lower bound, 9.8 KB read per metre and 38 s of generation. Stress: 4.4 s
cold and 2.2 s warm, 402 MB of GPU bytes and 1.8 KB per metre, with 111 s of generation. All are within their
rows; no measurement exists yet.

## Over-budget example

Changing the resident sample spacing to 0.25 m multiplies the sample count by 16. The estimate needs about
1.6 GiB of GPU bytes with the replacement copy, against the 384 MiB limit, so peak GPU bytes is the limiting
metric. Loading it would also take about 6.7 s against the 3 s warm limit. The reduction search rejects one
doubling to 0.5 m, which still needs 446 MB. It proposes two doublings to 1 m, the reference spacing. The baseline's `[.world-budget-over]` case prints that rejection before any
loading. It then cooks the 0.25 m revision and passes it to the static terrain renderer with the same
allotment, and `TryLoadRevision` returns `CapacityExceeded` without uploading a page. The Terrain panel would
show the same message as text, with the reduction as its next step.

## Coordinated traversal replay

The [OW3 replay](world-partition.md#replay-the-signed-seam) measures 100 trips
across two signed cells on four 8 m terrain pages. It crosses the seam,
reverses after superseding a request and rejecting a floating replacement,
teleports to a distant page and returns. Each request waits at least one tick
for collision. The first also waits for a required resource.

Safe entry is the longest interval from request to successful publication,
including the intervening ticks. CPU samples cover traversal work per tick
including the checks. Live and retiring bytes are encoded charges. Peak
container bytes use the resident baseline's allocation counter. Cancellations
count superseded and explicitly discarded requests. A held reader stands in
for an outstanding GPU submission.

The [OW1 resident baseline](#resident-baseline) includes offscreen rendering
on Metal and measures startup through first submission. Compare the tick
tails with the 16.7 ms and 33.3 ms CPU limits only as a check on the cost of
this stage. These headless timings do not qualify rendering or the full
OV1 and OV2 routes.

## Known gaps

- Foliage is cooked, written and read but not drawn, because
  [F1](https://github.com/The-Ludus-Project/Ludus/issues/1695) has no raster path yet. Foliage CPU and GPU times stay
  unknown, and peak GPU bytes is a lower bound for forested workloads.
- The run decodes the ground page under the spawn point as a stand-in for physical collision. Terrain collision
  residency belongs to [terrain streaming](https://github.com/The-Ludus-Project/Ludus/issues/1202).
- Preview time needs an editor measurement of a recipe edit. It stays unknown in this baseline.
- OV1 and OV2 still need full traversal and stress measurements with the
  [coordinated loading path](world-partition.md#coordinate-a-traversal). Their rows hold estimates only.
- Other targets, backends and resolutions need their own rows and calibration.
- The calibration host is shared. Repeat a tail at a load average near its processor count before treating it as
  a pass or a regression.
- Terrain GPU p99 needs a run that records or fixes the GPU clock.
- The peak CPU estimate leaves out the cook's working copies (see the resident baseline).
