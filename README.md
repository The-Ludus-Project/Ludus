# Mixed World qualification

Tested [90118b32c](https://github.com/The-Ludus-Project/Ludus/tree/90118b32c410eee59bccb98cdc10178cde97785f/tests/sdk_consumer/diffraction_worlds) on physical Apple M5 Metal, macOS 26.6 (25G72), 2027-01-01. This evidence accompanies [#4715](https://github.com/The-Ludus-Project/Ludus/issues/4715) in [#4707](https://github.com/The-Ludus-Project/Ludus/issues/4707).

![Hybrid primary hit output viewed with the same transfer function](paths.png)

Left to right, the saved World, the Field moved into the light path behind the eye, and the Field removed. Look for the rectangular shadow on the blue receiver. The grey screen stays fixed. These are 64 × 64 single-sample linear RGB arrays displayed at 5× with the same clipping and sRGB transfer. The revision changes the seed between edits. The test compares records from different routes at identical revisions. Run `python3 render_paths.py` in this directory to regenerate the view from the raw hybrid records.

| Request Field edges | Exclude Field edges |
| --- | --- |
| ![Missing Field boundary](missing.png) | ![Inspector repair](repaired.png) |

The Editor test toggles **Exclude from diffraction**. **Enabled** remains checked and the Field blocks a ray in both cases. The test checks optical admission on the extracted World, then undo, redo, saving and reopening.

## Installed packages on the reopened Editor World

| Scan | Ray-only BVH | Hybrid BVH | Detector output |
| --- | --- | --- | --- |
| ![Scan](mixed_scan.png) | ![Ray-only](mixed_ray_only.png) | ![Hybrid](mixed_hybrid.png) | ![Detector](optical_slice.png) |

The Editor presented each exported package with authored World materials at the same revision and camera. The three RGB images matched pixel for pixel. These are unmodified Editor captures, separate from the sRGB visualization of raw data above. The one-cell detector is judged by its raw records.

## Raw measurements

- [Installed comparison](comparison/comparison.json) and [fresh-process replay](comparison/replay/comparison.json) include kernel and package identities, participation counts, path summaries, wave statistics, tolerances and host timings.
- [Full scan](comparison/scan/paths.bin), [ray-only](comparison/ray_only/paths.bin) and [hybrid](comparison/hybrid/paths.bin) each hold 28,672 records in state order. Decode with Python `struct.iter_unpack("<8f2If2If2I", data)`. Each record has linear RGB and vertex count, direct RGB and light count, first primitive and source low word, distance and query status, then continued primitive and distance, seed low word and failure code. The success sentinel is 0xffffffff.
- [Optical output](comparison/wave/run.log) pairs three CPU estimates per state with raw GPU results. Probe fields are complex. Relative detector power remains separate from the calibrated two-band channel. The [cross-directory replay](cross.log) used the clean build with the original comparison. Its first line is the expected rejection of an ambiguous draft.

The hybrid receiver declaration credits only the raster mesh. The first-hit records establish the procedural result for this fixture. Draw timings include the host wait. They do not isolate GPU traversal or qualify a performance improvement. No default changed. Other physical backends remain tracked in [#3706](https://github.com/The-Ludus-Project/Ludus/issues/3706).
