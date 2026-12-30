# Qualify the physics workloads

Use this installed-SDK replay to decide when a change to the [serial physics
pipeline](../architecture/physics-systems.md#performance-debugging-and-acceptance)
is worth pursuing. These measurements cover one desktop and its browser.
Budget misses limit the profile a game should choose. The benchmark does
not change shipping defaults.

## Run the comparison

Use the [pinned tools](../wiki/contribute/index.md) and prepare the native
and web Release presets and their dependencies first. Keep the native host
shader compiler available for the web build. Run the following from the
repository root in Bash with the pinned Emscripten SDK activated. Set
`EMSDK` to that SDK root. Use a separate prefix for each configuration.

```bash
set -e
for mode in OFF ON; do
  for preset in linux-clang-release web-emscripten-release; do
    sdk="$PWD/out/install/$preset-$mode"
    build="out/$preset-$mode"
    engine=(-DLUDUS_WARNINGS_AS_ERRORS=ON -DLUDUS_BUILD_TESTS=OFF -DLUDUS_BUILD_SMOKE_APP=OFF)
    consumer=(-DCMAKE_CXX_COMPILER=clang++-23 "-DCMAKE_PREFIX_PATH=$PWD/out/conan/$preset")
    if [[ "$preset" == web-* ]]; then
      engine+=(-DLUDUS_BUILD_WEB_PROBES=OFF "-DLUDUS_LUSLC=$PWD/out/build/linux-clang-release/tools/luslc/luslc")
      consumer=("-DCMAKE_TOOLCHAIN_FILE=$EMSDK/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake"
                "-DCMAKE_CROSSCOMPILING_EMULATOR=$(command -v node)")
    fi
    cmake --preset "$preset" "${engine[@]}" -DLUDUS_PHYSICS_WORKLOAD_PROBES="$mode"
    cmake --build "out/build/$preset"
    cmake --install "out/build/$preset" --prefix "$sdk"
    cmake -S tests/sdk_consumer/physics_workload -B "$build" -G Ninja \
      -DCMAKE_BUILD_TYPE=Release "${consumer[@]}" -DLudus_DIR="$sdk/lib/cmake/Ludus" \
      -DLUDUS_PHYSICS_WORKLOAD_PROBES="$mode"
    cmake --build "$build"
  done
done
mkdir -p out/results
for run in 1 2 3; do
  for mode in OFF ON; do
    "out/linux-clang-release-$mode/physics_workload" >"out/results/native-$mode-$run.txt"
    python3 tests/sdk_consumer/physics_workload/browser.py "out/web-emscripten-release-$mode" \
      >"out/results/web-$mode-$run.txt"
  done
done
```

The browser runner starts headless Google Chrome with a temporary profile
and cross-origin isolation on loopback. Use `--browser` to select the
executable. CTest in either consumer build also runs the checks (Node on
web). A successful process ends with `P5 mesh=1 motion=1 dynamics=1 controls=1`.
Inspect earlier `P5` lines for timings and rejected profiles. Keep the
ordinary build for absolute times. Use the paired probe build for counters,
stage attribution and comparisons within that build. Its private, single-owner
experiments require the matching source tree. Leave probes off for distribution.

## Measurement contract

The target was an Intel Core i5-8265U, Ubuntu 26.04.1 x86-64, Clang 23.1.4
and Chrome 159.0.8154.112 with Emscripten 7.0.5. Release used `-O3`,
one owner thread, solver revision 4, double precision dynamics and queries
over float mesh vertices. All inputs are deterministic formulas without
a random seed. The default tick is 1/60 s with four substeps. Each process
reports nearest ranks 50/95/99 and maximum in nanoseconds. Tables give the
median of three processes per rank and the **worst** observed maximum in
microseconds. Browser clock quantization affects short stages. These are
shared desktop measurements with intermittent concurrent compilation.
The same-build replay and geometry checks run independently of timing.

Set these trial limits before comparing algorithms. Replace them with the
game's actual allocations before using the results for a shipping decision.

- Allow a quarter tick for input and stepping at p95 (4,166 µs at 60 Hz,
  2,083 µs at 120 Hz), one sixteenth of a 60 Hz frame for eight casts
  (130 µs each at p95), and one frame for a fresh cook (median of nine).
- Investigate a stage at 10% of the operation. For rounded mesh contacts
  use 10% of the 1,042 µs collision allocation, or 104 µs per tick.
  Require a 20% reduction in complete p95 on all target stress cases,
  at most 5% small-case regression and unchanged quality and failure
  behavior to adopt a candidate.
- Require at most 10 mm penetration, 50 mm/s speed and 10 mm drift after
  settling, 35 mm chain error and 50 mm driven penetration. Reject invalid
  friction or negative normal impulses. Check replay hashes at every tick
  within each configuration, including warm-up. Require unchanged container
  allocation, free, rejection and failure counts during active runs.

## Static colliders

The five courses share a 625 mm opening and a 24 m by 125 mm appendage.
The sparse control has 10 triangles. The dense floor and ceiling have
8,194 including the appendage. The remaining courses have 1,026 each.
The tilted corridor uses 16 m strips at Y = X and Y = X + 2, first
interleaved and then grouped by wall. The broad control uses horizontal
strips. Each has 100 rays and 100 translating 250 mm radius sphere casts
over five paths with lane order scrambled by a stride of 37 modulo 97.
A near-parallel 12 m pass starts with 15.625 mm horizontal-surface clearance
(15.165 mm on the slope) and drops 1 µm vertically. The neighbor drops
62.5 mm to hit. Also start exactly touching, pass through the opening and
strike the appendage. Run parity before timing.

The [all-triangles oracle](../architecture/physics-collision.md#determinism-and-the-correctness-oracle)
agreed exactly on success, hit or miss, original triangle, first distance,
fraction, normal and cast witnesses. Touch returned fraction zero without
initial penetration. Both routes rejected a separate initial overlap with
output unchanged. No incomplete traversal or identity changes occurred.
The independent preorder audit checked child containment, original corners,
subtree reachability and one leaf owner per source index.

Each comparison starts from the original centroid partition and scalar kernels.
The slab adds one preallocated Y − X interval per node for spheres. The guide
collapses each known quad to a center for partition selection at all levels.
The area trial uses original centroids for levels 1–4. Both score midpoint
splits by summed child AABB area over the original triangles, preferring X,
then Y, then Z on ties. They retain the eight-triangle leaf limit and
quarter-count balance guard, falling back to the original split and count
rule. The proxies never replace query triangles.

In the ordinary SDK the tilted and broad courses exceeded the cast budget
on both targets. N / C means native / Chrome. Times with four ranks
show p50 / p95 / p99 / maximum. A zero time is below clock resolution.

| Course | Native cast | Chrome cast | Native ray | Chrome ray | Cook N / C | Retained B |
| --- | --- | --- | --- | --- | --- | --- |
| sparse | 3.13/4.89/6.51/11.76 | 15/20/35/85 | 0.36/0.5/0.6/2.2 | 5/5/10/15 | 2.18/10 | 800 |
| dense | 1.76/52.14/64.67/87.84 | 5/125/130/630 | 1.11/3.61/4.56/29.11 | 5/20/25/75 | 3651/9430 | 655520 |
| corridor | 182/271/318/379 | 390/525/550/8850 | 17.15/32.28/41.15/77.96 | 35/60/65/90 | 328/435 | 82080 |
| grouped | 204/271/319/982 | 500/610/640/3185 | 17.87/26.04/36.76/63.89 | 45/70/80/195 | 329/400 | 82080 |
| broad | 203/301/318/394 | 440/640/670/810 | 18.81/29.39/41.35/68.26 | 40/65/75/100 | 307/460 | 82080 |

For the paired trials, work is mean visited nodes / bound tests / triangle
tests per query, rounded down. A separate probe pass timed the original
corridor's triangle kernels at 21.03 of 24.91 ms native and 87.54 of
136.29 ms in Chrome across 100 calls. The remainder includes traversal,
query setup and timer overhead. These totals and the high candidate counts
motivated the comparisons. Per-triangle clocks are off for query percentiles.

| Course and trial | Cook N / C | Peak scratch B | Node + slab B | Cast work | Ray work | Cast p95 N / C | Ray p95 N / C |
| --- | --- | --- | --- | --- | --- | --- | --- |
| sparse original | 3.08/10 | 1040 | 108 + 0 | 3/3/6 | 2/3/6 | 4.11/20 | 0.68/5 |
| sparse slab | 3.47/10 | 1040 | 108 + 48 | 3/5/6 | 2/3/6 | 4.06/15 | 0.69/5 |
| sparse guide | 3.35/10 | 1160 | 108 + 0 | 3/3/6 | 2/3/6 | 4.12/15 | 0.67/5 |
| sparse area | 3.57/15 | 1040 | 108 + 0 | 3/3/6 | 2/3/6 | 3.87/10 | 0.57/5 |
| dense original | 4302/7080 | 278600 | 76860 + 0 | 59/59/38 | 25/49/11 | 57.44/120 | 3.92/10 |
| dense slab | 4333/5470 | 278600 | 76860 + 34160 | 59/112/38 | 25/49/11 | 59.93/135 | 5.65/10 |
| dense guide | 7821/15660 | 376928 | 74124 + 0 | 33/33/58 | 9/17/7 | 90.23/185 | 1.82/5 |
| dense area | 5697/9355 | 278600 | 74340 + 0 | 33/33/39 | 10/19/8 | 65.17/145 | 2.12/5 |
| corridor original | 358/505 | 34888 | 9324 + 0 | 169/169/641 | 156/161/604 | 368/645 | 30.62/70 |
| corridor slab | 387/500 | 34888 | 9324 + 4144 | 169/339/641 | 156/161/604 | 329/525 | 41.62/50 |
| corridor guide | 809/1180 | 47200 | 9324 + 0 | 26/26/51 | 9/16/13 | 43.4/55 | 2.41/10 |
| corridor area | 650/610 | 34888 | 9324 + 0 | 27/27/70 | 12/18/33 | 46.43/60 | 3.98/10 |
| grouped original | 372/325 | 34888 | 9324 + 0 | 180/180/672 | 166/172/638 | 325/430 | 43.38/40 |
| grouped slab | 401/465 | 34888 | 9324 + 4144 | 89/169/270 | 166/172/638 | 157/235 | 36.74/40 |
| grouped guide | 737/765 | 47200 | 9324 + 0 | 26/26/51 | 9/16/13 | 36.56/45 | 2.68/5 |
| grouped area | 664/725 | 34888 | 9324 + 0 | 27/27/70 | 13/18/33 | 49.42/80 | 4.29/10 |
| broad original | 407/295 | 34888 | 9324 + 0 | 169/169/641 | 156/161/604 | 365/370 | 45/35 |
| broad slab | 369/305 | 34888 | 9324 + 4144 | 169/337/641 | 156/161/604 | 351/380 | 43.83/55 |
| broad guide | 843/750 | 47200 | 9252 + 0 | 13/13/18 | 5/10/5 | 22.59/25 | 1.43/5 |
| broad area | 618/640 | 34888 | 9324 + 0 | 17/17/33 | 9/14/20 | 40.98/50 | 3.58/5 |

Node and slab bytes count used records. Retained bytes above count requested
container capacity for the cooked mesh. Slab storage is preallocated for one
16-byte interval per source triangle. Peak explicit cook scratch takes the
larger of the simultaneous edge arrays and the 1,040-byte hierarchy stack,
plus 24 bytes per quad for the guide. This excludes allocator metadata,
call frames, fixture buffers and untimed audit storage.

Keep the shipping partition. The slab helped when wall records were grouped
but left 641 triangle tests per cast on the interleaved corridor. The guide
reduced those to 51 but increased dense-mesh work and cook cost. The area
trial reached 70 with no additional scratch, yet dense p95 rose from 57 to
65 µs native and 120 to 145 µs in Chrome. No trial met the gain threshold
across courses. Avoid projecting a corridor speedup to arbitrary assets.

A headless check of the Editor's Explore as Player adapter passed each course
as a single static collider to `StartWorldWalk` for the original and area
builds. The installed traversal controller repeated the check. At Z = 2 the
horizontal courses stayed grounded from X = −1 to +1 over 60 ticks with
2 mm foot clearance. Both tilted orders rejected the standing spawn as
obstructed. The sloped ceiling leaves insufficient clearance across the
footprint. This checks collision and movement, without rendering the viewport.

## Moving proxies

Commit 64 radius 0.5 m spheres for 100 ticks. Use a fixed two-category mask
pattern on an 8 × 8 grid. Translate by 1/128 m per tick, then in a separate
trace reverse travel and relocate 62 slots every five ticks. The crowded
control reduces spacing from 1 m to 1/8 m. Recover the committed bounds
from collider lines at exactly representable coordinates. Compare both pair
sets at every tick to independent inclusive overlap and mutual mask tests
over all 2,016 pairs. Check exact touching, coincident endpoints, refusal
of slot 65 and incomplete zero-output reads with the required count.

The incremental sweep insertion-sorts 128 retained X endpoints with starts
before ends, tests Y and Z and emits bounded partner masks. Both timings
include the identical pose commit (including tree maintenance), candidate
enumeration and the same contact generator over ordered pairs. The sweep
uses already extracted bounds. Debug extraction and the oracle are outside
both times. This isolates alternative enumeration on the installed SDK.
A replacement tree-free update would need its own measurement.

Both routes reproduced all pairs and point counts. Totals include the
initial sort. Bytes are the fixed query buffers for candidates and partner
masks or the sweep order, counters, active slots and masks on native. Web
uses 2,832 bytes for the sweep. These exclude common world storage and
oracle buffers.

| Motion | Pairs / points | Shifts / comparisons | Peak active | Tree / sweep B |
| --- | --- | --- | --- | --- |
| coherent | 18200/9000 | 3556/16249 | 16 | 1536/2840 |
| burst | 18300/9000 | 74046/86473 | 16 | 1536/2840 |
| crowded | 173400/167200 | 3931/16624 | 64 | 1536/2840 |

| Target and motion | Update p95 | Tree / sweep p95 | Narrow p95 | Tree step | Sweep step |
| --- | --- | --- | --- | --- | --- |
| Native coherent | 48.15 | 47.63/14.71 | 281 | 267/383/397/437 | 240/343/372/395 |
| Native burst | 45.89 | 49.74/22.28 | 237 | 260/318/386/392 | 234/285/327/349 |
| Native crowded | 46.43 | 284/37.62 | 3393 | 2576/3704/3818/4548 | 2368/3502/3642/4017 |
| Chrome coherent | 230 | 140/40 | 850 | 555/1220/1370/5560 | 485/1075/1205/1310 |
| Chrome burst | 135 | 90/45 | 545 | 625/745/770/915 | 575/700/725/1315 |
| Chrome crowded | 110 | 420/50 | 5845 | 4845/6310/6605/6960 | 4255/6030/6225/6370 |

The sweep shortened enumeration but missed the whole-step improvement
threshold. Reversals raised endpoint moves more than twentyfold. In the
crowded control all 64 slots were active and narrow-phase work dominated.
Keep the existing tree. Treat high overlap as a separate cost when sizing
the browser workload.

## Serial dynamics

Settle for three seconds and measure 100 ticks (200 for 120 Hz). Run four
stacked cubes, 24 sleeping cubes, an awake 3 × 2 × 4 pile, the same pile
on a kinematic floor rocking at 0.15 rad amplitude and 9 rad/s angular
frequency, a 24-link distance chain and 12 spheres plus 12 cubes over a
two-triangle tile replaced every ten ticks. The tile trace measures resident
support replacement, excluding asset I/O. The driven comparisons hold
physical duration and prescribed motion fixed. Time input and stepping
together. Separately capture all body, contact and joint exports every tick.
Hashing and diagnostic reduction are outside both intervals.

The table shows step ranks, p95 export cost, p95 including export, mean
probe stages (contact preparation / simulation including solving /
publication) and live requested container bytes after setup. The rocker
suffixes 4 and 8 denote substeps at 60 Hz. Rocker120 uses four at 120 Hz.

| Target and scene | Step | Export p95 | Combined p95 | Mean stages | Live B |
| --- | --- | --- | --- | --- | --- |
| Native stack | 53.61/72.25/90.29/165 | 1.27 | 73.48 | 20.34/34.41/1.89 | 555264 |
| Native sleep | 138/202/218/247 | 6.6 | 208 | 120/26.42/1.06 | 557184 |
| Native pile | 1548/1925/2799/3011 | 40.66 | 1951 | 663/935/14.96 | 588032 |
| Native rocker4 | 784/2158/2352/2927 | 24.26 | 2179 | 270/550/16 | 588032 |
| Native rocker8 | 1040/2998/3930/4532 | 24.98 | 3011 | 261/983/16.02 | 588032 |
| Native rocker120 | 751/2423/2676/3007 | 23.16 | 2484 | 242/488/13.15 | 588032 |
| Native chain | 186/228/237/374 | 4.13 | 231 | 3.12/120/26.73 | 594048 |
| Native tiles | 363/413/495/533 | 8.2 | 421 | 132/120/12.75 | 555424 |
| Chrome stack | 125/155/170/215 | 10 | 160 | 36.9/46.15/3.95 | 554240 |
| Chrome sleep | 200/335/360/395 | 15 | 350 | 178/40.85/2.05 | 556160 |
| Chrome pile | 2945/3235/4360/4510 | 65 | 3290 | 1115/806/31.95 | 587008 |
| Chrome rocker4 | 810/2205/3100/4400 | 20 | 2250 | 486/500/39.15 | 587008 |
| Chrome rocker8 | 1335/3345/3885/6055 | 35 | 3360 | 492/947/39.25 | 587008 |
| Chrome rocker120 | 780/2055/2385/3995 | 25 | 2070 | 573/536/43.27 | 587008 |
| Chrome chain | 230/260/320/590 | 10 | 265 | 7.65/155/46.1 | 593024 |
| Chrome tiles | 500/555/575/655 | 15 | 565 | 231/117/29.85 | 554400 |

Counts are sums across measured ticks. Retention is persisted points over
exported points. Activity counts awake dynamic bodies over total dynamic
bodies. Quality values are maxima. Residuals use N·s. Rows shared by both
targets appear once. The chain has 24 joints with 28.88 mm maximum error.
Tiles tested 4,800 triangles.

| Scene | Candidates / tested | Islands / manifolds / rows | Retained / points | Active / dynamic | Peak depth mm | Speed mm/s | Drift mm | Normal / tangent residual |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Native stack | 700/400 | 100/400/4800 | 1600/1600 | 400/400 | 1.657 | 0.01271 | 0.0006207 | 0.000463375/0.000269338 |
| Native sleep | 2400/2400 | 2400/2400/28800 | 9600/9600 | 0/2400 | 0.06907 | 0 | 0 | 0/0 |
| Native pile | 26200/13400 | 100/13400/138342 | 45636/46114 | 2400/2400 | 2.284 | 17.57 | 1.205 | 1.82533/0.736857 |
| Native rocker4 | 14572/7765 | 180/5254/40893 | 11629/13631 | 2400/2400 | 66.94 | 5621 | 2920 | 158.711/85.1762 |
| Native rocker8 | 14642/7798 | 185/5088/39108 | 11169/13036 | 2400/2400 | 51 | 6282 | 3277 | 148.807/75.1303 |
| Native rocker120 | 30300/16131 | 414/10975/87033 | 26426/29011 | 4800/4800 | 16.82 | 5601 | 2998 | 269.935/84.2787 |
| Native chain | 0/0 | 2400/0/0 | 0/0 | 2400/2400 | 0 | 70.26 | 11.35 | 0/0 |
| Native tiles | 2400/2400 | 2400/2400/18000 | 5394/6000 | 2400/2400 | 0.1136 | 0.704 | 0.03789 | 0.294028/0.0217649 |
| Chrome rocker4 | 14574/7766 | 180/5254/40893 | 11629/13631 | 2400/2400 | 66.94 | 5621 | 2920 | 158.711/85.1762 |
| Chrome rocker8 | 14529/7744 | 179/5188/39165 | 11176/13055 | 2400/2400 | 39.51 | 6485 | 3495 | 108.544/45.637 |
| Chrome rocker120 | 29003/15486 | 444/10792/85902 | 26147/28634 | 4800/4800 | 18 | 5933 | 3131 | 235.604/84.2787 |

The settled cases and chain passed their quality limits. At 60 Hz the
driven pile reached 66.94 mm depth. Doubling substeps still exceeded 50 mm
on native. At 120 Hz both targets stayed below 19 mm but native p95 missed
the 2,083 µs deadline under contention. Do not qualify 60 Hz driven motion
as a common profile or assume that higher frequency leaves time to spare.

The awake pile averaged one connected island and passed the native 4,166 µs
deadline. On tiles the 24 point–triangle calls per tick averaged 3.03 µs
native and 17.05 µs in Chrome including timer overhead, below the 104 µs
threshold. Keep scalar contacts. This measurement gives no capsule or SIMD
speedup evidence.

The 128-pair pile first returned `CapacityExceeded` for 134 pairs while
idle. Its tick and state hash stayed unchanged. Growing to 256 at the
boundary admitted the retry at tick zero. Both replays ran without active
container growth. The installed rigid, analytic qualification and
[replay controls](../architecture/physics-rigid.md#native-and-browser-replay)
also passed. The driven trajectories differed across native and web.
Only same-build replay is qualified.
