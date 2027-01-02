# Ludus::FoundationMath

A small, allocation-free math vocabulary for 2D gameplay/UI, 3D camera and
transform work, primitive spatial queries, and repeatable gameplay random
streams. It depends only on `Ludus::FoundationBase` and is an opt-in layer: it is
**not** part of Base's `core.h` or the foundational PCH.

See the specification in `.kiro/specs/math/` (requirements, design, tasks), the
decision record `docs/decisions/0010-foundation-math-module.md`, and the
accuracy/benchmark ledger in `docs/architecture/math-evidence/`.

For shaders, use LUSL and include `foundation_math.luslh`. Slang projects keep using
`math.slang`. The [shared helper workflow](../../architecture/shading-language.md#changing-a-shared-helper)
explains where to edit the implementation and how to test both languages.

## Conventions (frozen)

- Right-handed world/local; **+X right, +Y up, camera looks toward −Z**.
- `Cross(+X, +Y) = +Z`; positive rotation follows the right hand.
- Column vectors: `pOut = M * pIn`. Matrix composition `A * B` applies **B first**
  (`world = parent * local`). Column-major storage; element access `At(row, col)`.
- Hamilton quaternions stored `(x, y, z, w)`, default identity `(0,0,0,1)`;
  `a * b` rotates by **b then a**; the rotations of `q` and `−q` are identical.
- Radians for angles (named `DegreesToRadians`/`RadiansToDegrees`); meter examples
  for distance. No implicit units, no global convention switch.
- Projection NDC: X/Y in `[-1, 1]`, **depth Z in `[0, 1]`, Y up** (WebGPU
  canonical). All projection factories are **reverse-Z** (near→1, far→0).
- Framebuffer coordinates are top-left, Y down, physical pixels.

## Error handling

Every API is `noexcept` (the engine is `-fno-exceptions`). Fallible operations
return `[[nodiscard]] MathStatus` and write caller-owned outputs **only on
success**; on any failure every output — including an aliased input — is left
unchanged. A geometric *miss* is `Success` plus a `Miss` classification, distinct
from invalid input (a failing status). There is no universal epsilon and no fuzzy
`operator==`; tolerances are named per operation (see `scalar.hpp` and the policy
structs). CPU results are numerically equivalent within documented bounds, **not**
bit-exact across libm/Wasm/GPU/compiler versions. The PCG integer sequence and
saved state are the one bit-exact contract.

`TrySmoothStep` accepts any two finite, strictly increasing edges. For example,
the midpoint of the interval from the most negative to the most positive finite
value maps to 0.5, even though the width overflows the input type. Finite values
outside the interval clamp to 0 or 1. Reversed or equal edges and non-finite
inputs leave the output unchanged.

## Complex numbers

Use `<ludus/foundation/math/complex.hpp>` with `Ludus::FoundationMath`. Include
`foundation_math.luslh` from LUSL or `complex.slang` from Slang. The scene interface already
imports these functions. Each value represents **Real + i Imaginary**. The
suffix gives the precision of **each component**.

| Type | Components | C++ size | Shader use |
| --- | --- | --- | --- |
| `Complex32` | two binary32 | 8 bytes | Portable compute path |
| `Complex64` | two binary64 | 16 bytes | Vulkan or D3D12 with native float64 enabled |

```cpp
namespace math = ludus::foundation::math;
const math::Complex64 incident{3, 4};
const math::Complex64 reference{1, -2};
math::Complex64 relative{};
if (math::TryDivideComplex(incident, reference, relative) == math::MathStatus::Success)
{
    // relative is -1 + 2i
    const math::Complex64 delayed = math::MultiplyComplex(relative, math::MakeComplexPolar(1.0, -0.5));
}
```

The shader names carry the width to coexist with older project copies of
`Complex`, `MakeComplex` and `DivideComplex`. For example, in LUSL or Slang
use `Complex32 z = MakeComplex32(3, 4);` and
`Complex32 root = ComputeComplexSquareRoot32(z);`. Append `32` or `64` to
these C++ operations to obtain their shader names.

| Operations | Contract |
| --- | --- |
| `AddComplex`, `SubtractComplex`, `MultiplyComplex`, `ScaleComplex`, `ConjugateComplex` | Cartesian arithmetic. Scale takes a real factor. Conjugation negates the imaginary component. |
| `DivideComplex` | Requires a nonzero divisor. Scale by its largest absolute component before squaring. Divide the numerator first when the scale is at least one, otherwise divide the result last. |
| `ComputeComplexMagnitude`, `ComputeComplexSquaredMagnitude` | Scaled Euclidean length and direct sum of squares respectively. Only the latter requires representable squares. |
| `ComputeComplexPhase`, `MakeComplexPolar` | Radians in (−π, π], zero at the origin, +π for negative real with either imaginary zero. Polar takes a nonnegative radius and a phase in radians. |
| `ComputeComplexExponential` | exp(real) times the unit phasor at the imaginary argument. |
| `ComputeComplexSquareRoot` | Principal root with nonnegative real part, positive imaginary on the negative axis for either zero sign. Zero maps to zero. Solve the larger component first and recover the smaller from the imaginary part of the square. |

Use finite inputs and representable intermediate and output components. An
unchecked operation outside its domain has no portable result. C++
`TryDivideComplex` preserves its output on nonfinite input, a zero divisor or a
nonfinite result. Tiny components may round away during normalization. GPU
targets may flush subnormals to zero. Validate denominators on the target.
The polarization adapter maps a zero index to no transmitted wave. Gaussian
normalization rejects a singular field and preserves its prior output.

### Ownership and precision

FoundationMath owns algebra, phase and branch choices. Renderer adapters keep
the public `WaveField` aggregate and the shader `float2(real, imaginary)` ABI.
The wave operators still choose the propagation sign exp(−i k r), irradiance
normalization, Jones conventions and wavelength units. The Steinberg graph
uses `Complex32` for the refractive index. Its independent CPU oracle, the
frozen Slang comparison graph and FFT references remain separate. Real
reflectance formulas parameterized by index and extinction stay in materials.
For [scoped render variables](../../architecture/render-graph-authoring.md#user-defined-render-variables)
describe the two components explicitly. These types introduce no persistent
wire format, variable lifetime or automatic host-to-shader layout conversion.

LUSL lowers `float64` to Slang `double`. Slang 2026.1.2 can emit invalid
binary64 GLSL.std.450 transcendental instructions. The FP64 implementation
uses half-angle reduction for phase, a reduced sine/cosine series for polar
construction and binary exponent scaling for exp. Supply a phase reduced to
one turn and a real exponent whose exponential is normal and finite.
DXC can lower double `sqrt`, `round` and `ldexp` through single precision.
The shared implementation seeds Newton iteration from the high word, rounds
bounded reduction indices by signed truncation after a half-unit shift,
and restores the exponent with two normal powers of two. Check
[device admission](../graphics/rhi.md#native-float64-shaders) before using
`Complex64`. Metal and WebGPU require explicit `Complex32`.

Build `ludus_native_float64_tests` with the pinned shader tools and run
`ctest --test-dir <build> -V -R '^ludus_native_float64$' --no-tests=error`.
On Windows this test's software adapter is the packaged WARP 1.0.23. The WARP
built into Windows Server 2022 removes the device when a shader calls
`ComputeComplexPhase64`, `ComputeComplexExponential64` or `MakeComplexPolar64`.
The kernel reads and writes binary64 pairs as four 32-bit words. Its 529
vectors include both signs of zero, both sides of the negative real axis,
a phase sweep from −2π to 2π, and exponentials near the normal range limits.
A sum with increments of 2⁻⁴⁵ must match exactly. Each component must be
finite and within `2e-14 * max(1, abs(cpu))`, with purely relative checks
for magnitude, squared magnitude and square root. For the exponential the
absolute allowance is `1e-13 * exp(real)` to include error in range reduction
even near a zero crossing. The subnormal imaginary component of exp(−708 − 0.25i)
may flush to zero. Both components of exp(−708 + πi/4) must stay nonzero.
These are test limits for this corpus. Reduce
long phases before calling. Inspect the validation output and disassembly
for `OpCapability Float64` in SPIR-V and double precision flags in DXIL.
This kernel needs no binary32 operations or 64-bit integers.

The installed random parity consumer and native renderer exercise the same
binary32 cases. Each component must be finite and within
`1e-5 * max(1, abs(cpu))` of the C++ value. This allows differences from
fused operations and transcendental approximations.

WGSL and Vulkan bound f32 `sin` and `cos` on [−π, π] only by an absolute 2⁻¹¹.
On an Intel UHD Graphics 620, the built-in `cos` put 3 of 120 components outside
the bound. `MakeComplexPolar32` and `ComputeComplexExponential32` therefore reduce
the phase to a quarter turn and evaluate a Taylor polynomial from basic
operations. `EvaluateDoubleFloatPhase` uses the same polynomial. Past one turn,
the reduction error grows with the phase like its binary32 spacing. Reduce long
paths first, or use `DoubleFloat`.

See [GPU addressed sampling](../../architecture/randomness.md#gpu-addressed-sampling)
for the browser command and the
[GPU ledger](../../development/gpu-coverage-ledger.md#ledger) for backend evidence.

## Double-float (binary32 pair)

Use `<ludus/foundation/math/double_float.hpp>` with `Ludus::FoundationMath`.
Include `foundation_math.luslh` from LUSL or `double_float.slang` from Slang. A
`DoubleFloat` stores an unevaluated sum `High + Low` of two IEEE binary32 values
(8 bytes on CPU and GPU) in canonical non-overlapping form
(`|Low| <= 0.5 ulp(High)`). It gives about 48 significant bits (relative unit
roundoff `u^2 = 2^-48`, where `u = 2^-24`) within the binary32 exponent range
without requiring native `float64`.

`DoubleFloat` is a distinct explicit type. It never substitutes implicitly for
`float64` or `Complex64`. Metal and WebGPU remain on explicit types; see
[shader language targets](../tooling/shader-language.md#targets).

```cpp
namespace math = ludus::foundation::math;
const math::DoubleFloat distance = math::ComputeDoubleFloatDistance(1.25F, -2.5F, 0.75F, 5001.25F, 0.625F, -0.625F);
const math::DoubleFloat cycles = math::ComputeDoubleFloatFractionalCycles(distance, math::MakeDoubleFloat(0.005F));
const math::Complex32 phasor = math::EvaluateDoubleFloatPhase(math::NegateDoubleFloat(cycles));
```

### Error bounds and relative cost

Error bounds are stated in `u^2 = 2^-48` units (`u = 2^-24`, one binary32 unit
roundoff) from Joldes, Muller, and Popescu (2017) for finite canonical inputs
with normal operands and results in `2^-102 <= |x| <= 2^126`. Operation counts
are scalar floating-point instructions (counting `fma` as one instruction)
compared with a single `float32` operation:

| Operation | Algorithm | Relative error bound | Approximate cost vs `float32` |
| --- | --- | --- | --- |
| `MakeDoubleFloat(float32)` | Store `{value, 0}` | 0 (exact) | 1× (zero arithmetic) |
| `MakeDoubleFloat(high, low)` | Knuth `TwoSum` (skips when `low == 0`) | 0 (exact) | 6 FLOPs |
| `SubtractFloat32Exact(a, b)` | Knuth `TwoSum(a, -b)` | 0 (exact) | 6 FLOPs |
| `RoundDoubleFloatToFloat32` | `High + Low` | 0.5 binary32 ulp | 1 FLOP |
| `NegateDoubleFloat`, `ComputeDoubleFloatAbs` | Sign flip on both parts | 0 (exact) | 2 ops |
| `AddDoubleFloat(df, f32)`, `SubtractDoubleFloat(df, f32)` | JMP17 Alg. 4 (`DWPlusFP`) | ≤ 2 `u^2` | 10 FLOPs (~10×) |
| `AddDoubleFloat(df, df)`, `SubtractDoubleFloat(df, df)` | JMP17 Alg. 6 (`AccurateDWPlusDW`) | ≤ 3 `u^2` + 13 `u^3` | 20 FLOPs (~20×) |
| `MultiplyDoubleFloat(df, f32)` | JMP17 Alg. 8 (`DWTimesFP1`, FMA) | ≤ 2 `u^2` | 6 FLOPs (~6×) |
| `MultiplyDoubleFloat(df, df)` | JMP17 Alg. 12 (`DWTimesDW3`, FMA) | ≤ 4 `u^2` | 9 FLOPs (~9×) |
| `DivideDoubleFloat(df, f32)` | JMP17 Alg. 15 (`DWDivFP`, FMA) | ≤ 3 `u^2` | 1 div + 7 FLOPs (~8×) |
| `DivideDoubleFloat(df, df)` | JMP17 Alg. 17 (`DWDivDW2`, exact residual) | ≤ 10 `u^2` | 2 div + ~27 FLOPs (~30×) |
| `ComputeDoubleFloatSquareRoot(df)` | One Newton step from `sqrt(High)` | ≤ 2 `u^2` (with IEEE `sqrt`) | 1 sqrt + 1 div + ~24 FLOPs (~26×) |
| `ComputeDoubleFloatDistance` | Exact `float32` deltas, 3 squarings, 2 adds, `sqrt` | ~16 `u^2` | ~100 FLOPs |
| `ComputeDoubleFloatFractionalCycles` | Divide + exact `DoubleFloat` `floor` | ~(48 − log₂(d/λ)) fractional bits | ~60 FLOPs |
| `EvaluateDoubleFloatPhase` | Quadrant reduction to [−0.125, 0.125] cycles, `DOUBLE_FLOAT_TAU`, degree 10/11 Horner to `Complex32` | ≤ 1e-6 absolute (~1–2 binary32 ulps) | ~80 FLOPs |
| `IsDoubleFloat*`, `CompareDoubleFloat` | Lexicographical compare on `(High, Low)` | Exact for canonical values | 2–4 comparisons |

### Non-finite, overflow, and subnormal behavior

- **NaN inputs:** propagate NaN in `High`; `Low` is unspecified or NaN. Predicate
  comparisons return `false`; `CompareDoubleFloat` returns `0` for unordered
  operands.
- **Infinity and overflow:** when `High` overflows binary32 (`±3.4028235e38`),
  `TwoSum` and `TwoProduct` compute `Inf - Inf = NaN` in the residual term, and
  the final `QuickTwoSum` adds that NaN back into `High`, yielding `{NaN, NaN}`.
  Intermediate overflow can occur before the final value overflows (for example,
  `dx^2 > FLT_MAX` in `ComputeDoubleFloatDistance`). `MakeDoubleFloat(Inf, 0)`
  preserves `{Inf, 0}` because it skips `TwoSum` when `low == 0`.
- **Subnormals:** `TwoSum` remains exact without flush-to-zero (FTZ).
  `TwoProduct` loses `Low` precision when `|a * b|` falls below `2^-126`.
  On GPUs with FTZ, values with `|High| < 2^-102` lose their `Low` term when it
  flushes to zero.
- **Negative square root:** returns `{NaN, NaN}`, including `{0, negative}`.
  Zero returns `{0, 0}`.
- **Phase range:** `ComputeDoubleFloatFractionalCycles` retains fractional bits
  while `|distance / wavelength| < 2^48`; at `10^6` wavelengths, error stays
  below `1e-7` cycles (compared with more than `1e-2` cycles in `float32`).

### Fast math and compiler output

The error-free transformations require IEEE round-to-nearest without
reassociation. Only C++ and Metal, which guarantee a fused multiply-add
(`fma`), take a product's rounding error from it. Vulkan's `Fma`, HLSL's `mad`
and WGSL's `fma` may round the product first, which would make that error 0.
Shaders for those targets split each factor into 12-bit halves and use Dekker's
product instead. It returns the same error with either rounding, for 11 more
instructions per product. The remaining `fma` calls only refine `Low`; an
unfused one costs a few `u^2`.

- **C++ (`double_float.cpp`):** compiled with `-ffp-contract=off` so only
  explicit `std::fma` calls fuse. `scalar.hpp` rejects `-ffast-math` and
  `-ffinite-math-only`.
- **Metal compute and ray passes:** compiled with `MTLMathModeSafe`
  (`ConfigureMetalComputeLibrary`). Verified on Apple M5 with both direct
  Slang→MSL and Slang→SPIR-V→SPIRV-Cross→MSL: `fma` stays fused and error terms
  stay intact. In the 173,440-case installed parity corpus on Apple M5, all
  `Add`, `Subtract`, `Multiply`, `Abs`, `Compare`, and `EvaluateDoubleFloatPhase`
  results matched the C++ mirror bit for bit; `sqrt(pi)` and the
  1,000,000-wavelength fractional-cycle `Low` word differed by 1 ulp (`3.6e-15`
  and `2.3e-10` cycles respectively) because hardware `float32` division allows
  up to 2.5 ulps even in `MTLMathModeSafe`.
- **Metal raster stages:** vertex and fragment libraries compile with default
  fast math, which folds error terms and destroys long-distance phases (7 of 7
  probe cases mismatched on Apple M5; the 1,000,000-wavelength phase collapsed
  to `(1, 0)`). `compile_graph_stage.py` (`reject_metal_raster_double_float`)
  rejects any Metal vertex or fragment shader that emits `DoubleFloat`.
- **SPIR-V:** without `NoContraction` a driver may simplify `(a + b) - a` to
  `b`, which makes every error term 0. Mesa's llvmpipe and Intel drivers do.
  Slang 2026.1.2 ignores `precise` for SPIR-V, so `double_float_target.slang` decorates the sums
  and products of the error-free transformations with `NoContraction` itself.
- **HLSL:** the same operations use `precise`.
- **WGSL:** Slang keeps the operations as written, with parenthesized error terms
  and exact `f32` literals for `DOUBLE_FLOAT_TAU`. In Chromium's SwiftShader, the
  parity corpus has 0 mismatches both with fused `fma` (arm64 Mac) and with `fma`
  rewritten as a rounded product and a sum. WGSL has no `NoContraction`, so a browser on
  Mesa's Vulkan drivers may still simplify the error terms; that pair is
  [not yet qualified](https://github.com/The-Ludus-Project/Ludus/issues/3975).

### References

- T. J. Dekker, "A floating-point technique for extending the available
  precision", *Numerische Mathematik* 18(3), 224–242, 1971.
  https://doi.org/10.1007/BF01397083
- D. E. Knuth, *The Art of Computer Programming*, Vol. 2, 3rd ed., §4.2.2
  (Theorem B, TwoSum), 1998.
- Y. Hida, X. S. Li, D. H. Bailey, "Algorithms for quad-double precision
  floating point arithmetic", ARITH-15, pp. 155–162, 2001.
  https://doi.org/10.1109/ARITH.2001.930115
- M. Joldes, J.-M. Muller, V. Popescu, "Tight and rigorous error bounds for
  basic building blocks of double-word arithmetic", *ACM TOMS* 44(2), Art. 15,
  2017. https://doi.org/10.1145/3121432

## Quick examples

### 2D affine transform

```cpp
#include <ludus/foundation/math/transform.hpp>
using namespace ludus::foundation::math;

Affine2 t = Affine2::Identity();
t.Translation = Vector2{100.0f, 50.0f};        // move 100,50 px
const Vector2 screen = TransformPoint(t, Vector2{0.0f, 0.0f});
```

### Parent/local 3D composition

```cpp
TransformTRS parentData;
parentData.Scale = Vector3{2.0f, 1.0f, 1.0f};  // non-uniform scale
TransformTRS childData;
TryFromAxisAngle(Vector3{0, 0, 1}, kHalfPiF, childData.Rotation);

const Affine3 parent = ToAffine3(parentData);
const Affine3 child  = ToAffine3(childData);
const Affine3 world  = Compose(parent, child); // retains shear from the mix
const Vector3 p = TransformPoint(world, Vector3{1, 0, 0});
```

### Camera / view + projection

```cpp
#include <ludus/foundation/math/projection.hpp>

Matrix4 view{};
if (TryLookAt(Vector3{0, 2, 5}, Vector3{0, 0, 0}, Vector3{0, 1, 0}, view) == MathStatus::Success)
{
    Matrix4 proj{};
    // reverse-Z: clear depth to 0, compare Greater/GreaterEqual in the renderer.
    (void)TryPerspectiveReverseZ(DegreesToRadians(60.0f), 16.0f / 9.0f, 0.1f, 1000.0f, proj);
    const Matrix4 worldToClip = proj * view;
}
```

### Large-origin conversion

```cpp
#include <ludus/foundation/math/precision.hpp>

Vector3 local{};
// Subtract the shared double origin BEFORE narrowing to float.
(void)TryMakeRelative(playerWorldPosition, cameraOrigin, /*maxAbsComponent=*/4096.0, local);
```

### Correlated Gaussian displacements

Include `ludus/foundation/math/gaussian.hpp` to factor a symmetric 3D covariance
into three displacement axes. `TryComputeGaussianAxes(diagonal, cross, axes)`
returns `bool`; diagonal holds XX/YY/ZZ variances and cross holds XY/XZ/YZ
covariances. On success, the sum of the axes' outer products reconstructs the
covariance within float32 rounding. Zero, planar and linear distributions are
supported. Nonfinite or indefinite input returns false and preserves `axes`.
The allocation-free Cholesky factor is a covariance square root, not an
orientation of principal eigenvectors. `gaussian.slang` provides the same numeric
operation for GPU callers; its output is zeroed/partial on failure.
The [one-more-vertex graph](../../development/render-graph-authoring.md#sample-one-more-vertex-with-a-geometry-hierarchy)
uses these axes for seven-point spatial importance evaluation.

### Half-precision values

`half_float.hpp` converts between binary32 and the IEEE 754 binary16 bit pattern.
`EncodeHalfFloat` rounds to nearest with ties to even, keeps subnormals and signed zero,
and returns infinity above the finite range. `DecodeHalfFloat` is exact.

### Integer-weighted choices

Use `TryNextWeightedIndex` from `random.hpp` for an ordered table of
relative `uint32` weights and a caller-owned `RandomStream`. An addressed owner
can validate the table with `TryGetWeightTotal` and map its own bounded ticket
with `TrySelectWeightedIndex`. A zero weight gives an entry no tickets.
Keep the order stable and resolve the returned index to a stable item identity
before persisting the choice. See the
[weighted selection contract](../../architecture/randomness.md#weighted-selection-and-authored-gameplay-policies).

### Prepared categorical choices

Include `<ludus/foundation/math/prepared_categorical.hpp>` and link
`Ludus::FoundationMath` to prepare several draws from the same weights.
`TryPrepareCategorical` takes a borrowed view of up to 16 finite, nonnegative
binary32 weights. On success the caller owns the table value. It can share a
const table with concurrent readers while keeping the storage alive. Prepare a
replacement when any weight or category identity changes, and synchronize its
publication with readers.

```cpp
const uint32 ticket = SampleUInt32(key, address) >> 8;
const float32 weights[] = {0, 1, 3};
PreparedCategoricalTable table;
if (TryPrepareCategorical(weights, table) == MathStatus::Success)
{
    uint32 category = 0;
    if (table.TrySelect(ticket, category) == true)
    {
        const float32 selectionPmf = table.EvaluatePmf(category);
        // Use selectionPmf as the discrete source probability.
    }
}
```

Supply a uniformly distributed integer `ticket` in `[0, 2^24)`. With
FoundationMath's addressed random sampler use one attempt-zero word's high 24
bits, or multiply its unit-float sample by `2^24` and convert to an integer.
Draws need one coordinate and use no rejection attempts. A binary search finds
the first exclusive upper bound greater than the ticket. Each positive weight
gets one reserved ticket. For each prefix, preparation scales its fraction of the
total by the number of remaining tickets and rounds down. The PMF is the interval width divided by `2^24`, in
discrete category-index measure, and sums exactly to one. Zero weights have
empty intervals. Tiny positive weights retain support at a minimum mass of
`2^-24`. Use the evaluated PMF for estimator weights.

The V1 upload is 72 bytes per table, stored as 18 consecutive `uint32` words.
The words are version, active category count, then 16 exclusive upper bounds
in original category order. Unused bounds are zero. `GetWords()` exposes
read-only data for upload. With the portable shader SDK, bind the upload as
a read-only `StructuredBuffer<uint>` and copy the 18 words at the table's
offset into `PreparedCategoricalTable.Words`. Call
`TrySelectPreparedCategorical` and `EvaluatePreparedCategoricalPmf` on that
value. The owner must bound the read and supply trusted data from successful
preparation.
Host preparation accumulates binary32 inputs in binary64. Shader preparation
uses shared binary32 exponent scaling, including subnormal decoding. Separately
prepared tables can differ by rounding. Given the same V1 words and ticket,
both implementations select the same category and evaluate the same mass.

Empty and all-zero weights report `Degenerate` on C++ or `Empty` on Slang.
NaN, infinity, negative weights and excess categories fail preparation. A
failed preparation preserves the previous table and consumes no random
coordinates. An unprepared table, incompatible shader header or out-of-range
ticket rejects a draw and preserves the selected-index output. PMF evaluation
returns zero for an unprepared table, incompatible shader header or
out-of-range category. See the [ReSTIR DI workload and comparison](../../architecture/renderer-sampling.md#prepared-emitter-selection-in-restir-di).

### Random samples independent of job order

For checked examples, address ownership and reproduction requirements, see the
[wiki randomness guide](../../wiki/guides/randomness.md).

```cpp
#include <ludus/foundation/math/addressed_random.hpp>

RandomKey lootKey;
// These values belong to the world/content protocol. Never derive them from
// a worker index, pointer, iteration position or rendering frame.
if (TryMakeRandomKey(/*worldSeed=*/42, /*persistentLootDomain=*/7, lootKey) == MathStatus::Success)
{
    const RandomAddress drop{ /*entityId=*/123, /*dropOccurrence=*/5, /*itemSlot=*/0 };
    uint32 ticket = 0;
    if (TrySampleBounded(lootKey, drop, 1000, ticket) == MathStatus::Success)
    {
        // ticket repeats for this logical drop regardless of worker scheduling.
    }
}
```

### Domain manifests

Keep a game's domain IDs in one checked-in table and let the compiler check it.
Game IDs use `[1, 0x00FFFFFF]`; engine modules use IDs from `0x01000000`. An ID is
never reused, and renaming a label leaves derived keys unchanged. See
[stable keys and domains](../../architecture/randomness.md#stable-keys-domains-and-identities).

```cpp
#include <ludus/foundation/math/random_domains.hpp>

constexpr RandomDomain GAME_DOMAINS[] = {
    {1, "loot selection"},
    {2, "combat spread"},
};
static_assert(CheckRandomDomains(GAME_DOMAINS, RandomDomainOwner::Game).Status == MathStatus::Success);
```

Persist the root seed, stable domain/address assignments, generator identity
`Philox4x32-10`, and all three v1 contract IDs with the owner's replay/content
version. Use `TryMakeRandomAddress` before narrowing external counters. Reusing
an address repeats a sample; changing a bound changes its mapping. Checked
functions preserve outputs on failure. Rejection attempts stay inside the
address, have a 65536-attempt cap, and report `OutOfRange` on exhaustion. This is
non-cryptographic randomness. `PreparedBound32` amortizes threshold division;
`TrySampleBlock` shares one evaluation across four aligned dimensions.
`RandomMaxDimension` and `RandomBoundedAttemptCount` name the layout's 16-bit
dimension limit and the retry budget.

Kernels use the same contract through `math.slang` (installed with the SDK shader
includes): `SampleRandomUInt32`, `SampleRandomFloat01` and `TrySampleRandomBounded`
reproduce the CPU results bit for bit for the same key and address. The 64-bit
scope is passed as two words, dimensions above 65,535 are a caller error, and
bounded failure is a `false` result to branch on. See
[GPU addressed sampling](../../architecture/randomness.md#gpu-addressed-sampling)
for the exact contract and its Metal/Vulkan evidence.

References: Salmon et al., [Random123 (SC11)](https://www.thesalmons.org/john/random123/papers/random123sc11.pdf),
Lemire, [Fast Random Integer Generation in an Interval](https://arxiv.org/abs/1805.10941),
Vigna's [SplitMix64 finalizer](https://prng.di.unimi.it/splitmix64.c), and
Game Programming Gems 1 §2.0, 2 §1.16, and 3 §2.1. The
[architecture](../../architecture/randomness.md) and
[chapter review](../../architecture/randomness-gems-review.md) explain
the selected ideas and limitations. Random123's BSD notice ships in the SDK.

### Weighted reservoir for resampling

`weighted_reservoir.hpp` streams weighted candidates in a fixed order and keeps
one, with replacement, for resampled importance sampling. Give each candidate
its own ticket dimension and record the payload of the candidate the update
selects:

```cpp
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/weighted_reservoir.hpp>

WeightedReservoir reservoir;
uint32 selectedLight = 0;
float32 selectedTarget = 0.0f;
for (uint32 i = 0; i < candidateCount; ++i)
{
    const RandomAddress ticketAddress{ pixelScope, sampleIndex, static_cast<uint16>(13u + 2u * i) };
    const ReservoirCandidate candidate{ .Weight = targets[i] / sourcePdfs[i],
                                        .Ticket = SampleFloat01(key, ticketAddress) };
    bool isSelected = false;
    if (TryAddReservoirCandidate(candidate, reservoir, isSelected) != MathStatus::Success)
    {
        return; // invalid weight: fail the sample explicitly
    }
    if (isSelected == true)
    {
        selectedLight = lights[i];
        selectedTarget = targets[i];
    }
}
float32 contributionWeight = 0.0f; // zero for an empty reservoir
(void)TryComputeReservoirContributionWeight(reservoir, selectedTarget, contributionWeight);
```

The rule is `w_sum += w`, then select when `ticket * w_sum < w`. Zero weights
never win, an all-zero stream is a valid empty result, and the contribution
weight is `w_sum / (M * target(selected))`. NaN, infinite or negative weights,
tickets outside `[0,1)`, overflow and invalid targets fail with `MathStatus`
and leave outputs unchanged. Weights below `WEIGHTED_RESERVOIR_MINIMUM_WEIGHT`
(`2^-102`) count as zero, so that CPU and GPU selections agree. Kernels use the
same contract through `weighted_reservoir.slang`, installed beside `math.slang`:
`MakeWeightedReservoir`, `TryAddReservoirCandidate`, `HasReservoirSelection` and
`TryComputeReservoirContributionWeight` return `false` on failure. See the
[sequential weighted reservoir](../../architecture/randomness.md#sequential-weighted-reservoir)
contract, its exact-frequency and GPU parity evidence, and the credit to Chris
Wyman's *Ray Tracing Gems II* chapter 22.

### Repeatable random stream

```cpp
#include <ludus/foundation/math/random.hpp>

RandomStream loot;
(void)loot.TryReseed(/*seed=*/questId, /*selector=*/kLootStream);
uint32 roll = 0;
(void)loot.TryNextBounded(100, roll);         // unbiased [0,100)
float chance = loot.NextFloat01();            // [0,1)
```

The caller owns the stream and its logical call order; save/restore
`RandomState` for bit-exact replay. Bounded sampling uses rejection and has no
hard worst-case iteration bound — do not call it from a deadline-bounded
infrastructure callback. This is not a cryptographic generator.

`TryMakeRandomStream(rootSeed, RandomOwner{domain, scope}, stream)` seeds a
stream with the named domain/scope setup convention instead of an ad hoc seed.
`random_checkpoint.hpp` encodes `RandomState` as its explicit 20-byte
little-endian payload and writes, validates and atomically restores whole
random checkpoints with their contract versions, content identity, event
counters and identity allocators; see the
[wiki randomness guide](../../wiki/guides/randomness.md#write-and-restore-a-checkpoint).

## Cubic curves and bicubic patches

Include `cubic.hpp` or `patch.hpp` explicitly. `CubicBezier1/2/3` have four
scalar/2D/3D controls; `BicubicBezierPatch` has `Control[u][v]`. Evaluation,
Hermite conversion and subdivision allocate nothing and preserve outputs on
failure. Inputs use normalized finite parameters in `[0,1]`; there is no implicit
clamping or extrapolation. Results are rounded float32 values computed using
float64 intermediates, without a certified error bound.

```cpp
#include <ludus/foundation/math/cubic.hpp>
using namespace ludus::foundation::math;

CubicBezier3 curve;
const CubicHermite3 source{{0, 0, 0}, {3, 6, 9}, {1, 2, 3}, {1, 2, 3}};
if (IsSuccess(TryFromHermite(source, 3.0, curve)))
{
    CubicSample3 sample;
    if (IsSuccess(TryEvaluateCubic(curve, 0.5, sample)))
    {
        // Position = (1.5,3,4.5). FirstDerivative is per normalized u.
        // Divide it by the source width 3 to recover the source-domain velocity.
    }
}
```

The position-only overload remains usable when derivatives overflow float32.
Patch samples include `DU`, `DV`, `DUU`, `DUV`, `DVV`. `TryPatchNormal` checks
analytic `Cross(DU,DV)` and an explicit `PatchNormalPolicy`; zero/parallel
partials are singular, and a caller can reject short or nearly parallel partials.
Subdivision produces two/four rounded children in their own normalized domains,
with matching stored split controls. Prepared paths, tracks and distance maps
live in [`Ludus::FoundationGeometry`](geometry.md); transported frames,
adjacency, meshes and editor documents remain future work. See the
[architecture](../../architecture/curves-surfaces.md),
[frozen G0 contracts](../../decisions/0024-curves-surfaces-contracts.md) and
[evidence](../../architecture/math-evidence/curves-surfaces.md).

## Outward-rounded enclosures

`enclosure.hpp` provides `Enclosure`, a closed float64 interval `[Lower, Upper]`,
and `TryAddOutward`, `TrySubtractOutward`, `TryMultiplyOutward`,
`TrySquareOutward` and `TrySquareRootOutward`. Each result contains the exact real
result for every operand inside the inputs. The helpers round to nearest, as the
process already does, then step each bound at most one float64 unit outward; the
rounding mode is never changed. Sums and differences detect an exact result with
an error-free transformation and stay tight; products and roots are always
widened unless an operand is zero. Invalid or nonfinite bounds and overflow
return a status and leave the output unchanged.

```cpp
#include <ludus/foundation/math/enclosure.hpp>
using namespace ludus::foundation::math;

Enclosure sum;
if (IsSuccess(TryAddOutward(MakePointEnclosure(0.1), MakePointEnclosure(0.2), sum)))
{
    // sum.Upper == 0.1 + 0.2; sum.Lower is the next float64 below it.
}
```

These enclosures are the reviewed outward-rounded arithmetic behind ADR 0024's
Certified guarantee class. A 200,000-case corpus checks them against exact
Dekker sums and products on the pinned native toolchain (`[enclosure]` tests)
and on the pinned Emscripten toolchain (`ludus_web_math_corpus`). They are not a
general interval library: there is no division, transcendental function or
dependency tracking.

## Aperture sampling

`SampleUnitAperture(bladeCount, sample)` in `aperture.hpp` maps two uniform samples to a
uniformly distributed point of a unit camera aperture. Fewer than three blades is the
unit disk. More is the regular polygon inscribed in the unit circle with a vertex at +X.
Scale the point by the aperture's radius and rotate it by the blade rotation.

```cpp
#include <ludus/foundation/math/aperture.hpp>

const Vector2 lensPoint = SampleUnitAperture(6, sample) * apertureRadius;
```

The shader port `shaders/aperture.lusl`, with a generated `aperture.slang`, evaluates the
same operations. `aperture_tests.cpp` checks the second moments of the disk and of several
polygons, and `aperture_gpu_tests.cpp` compares the port with the CPU values. The
[thin-lens reference camera](../../architecture/renderer-systems.md#thin-lens-camera-rays)
uses both. The circular mapping follows Matt Pharr, Wenzel Jakob and Greg Humphreys,
[*Physically Based Rendering*, fourth edition, §5.2.3](https://pbr-book.org/4ed/Cameras_and_Film/Projective_Camera_Models#TheThinLensModelandDepthofField);
thanks to them.

## Projected solid angle sampling

`projected_solid_angle.hpp` samples a convex polygonal light uniformly in
projected solid angle: directions are distributed proportionally to cos θ inside
the polygon, which removes the cosine term from a diffuse light estimate. It
implements section 3 and supplement A of Christoph Peters, "BRDF Importance
Sampling for Polygonal Lights", *ACM Transactions on Graphics* 40(4), Article 140,
2021 ([DOI](https://doi.org/10.1145/3450626.3459672)). The shader port
`shaders/projected_solid_angle.slang` is installed beside `math.slang` and
evaluates the same operations.

```cpp
#include <ludus/foundation/math/projected_solid_angle.hpp>

// Vertices relative to the shading point, in a frame whose +z is the shading normal.
ProjectedPolygonInput light;
light.VertexCount = 4;
light.PositionsTangent[0] = Vector3{1, -1, 0.5f};
light.PositionsTangent[1] = Vector3{1, -1, 2};
light.PositionsTangent[2] = Vector3{1, 1, 2};
light.PositionsTangent[3] = Vector3{1, 1, 0.5f};
ProjectedSolidAnglePolygon polygon;
if (TryPrepareProjectedSolidAnglePolygon(light, polygon) == MathStatus::Success && polygon.ProjectedSolidAngle > 0)
{
    Vector3 direction;
    if (TrySampleProjectedSolidAnglePolygon(polygon, Vector2{u0, u1}, direction) == MathStatus::Success)
    {
        const float density = EvaluateProjectedSolidAnglePolygonDensity(polygon, direction); // per steradian
    }
}
```

The polygon must be convex and planar with no three collinear vertices and at
most `MAX_PROJECTED_POLYGON_INPUT_VERTICES` (7) vertices; either winding is
accepted. FoundationGeometry's convex polygon partition produces such polygons
from emissive meshes. Preparation clips to the horizon (at most eight vertices
remain), assigns each edge's great circle an ellipse in the projected disk, sorts
vertices with the paper's bitonic sorting networks and computes the sector areas
of Equation (1). A polygon below the horizon or edge-on to the shading point
prepares successfully with zero projected solid angle. Sampling is continuous in
both random numbers, so stratification carries over. Decentral samples (the zenith
outside the polygon) use the two-quad initialization and exactly
`PROJECTED_POLYGON_ITERATION_COUNT` (2) tangent-line iterations; the iteration is
skipped within 1e-5 of a sector boundary, as in the paper. The density evaluator
assumes the direction lies in the polygon, for example because another technique
of the same light sampled it or a ray hit the light.

Departures from the author's `polygon_sampling.glsl`, none of which changes the
sampled distribution:

- Ellipse kinds (outer, inner, degenerate) are stored explicitly instead of in
  the sign bit of u.x and as an infinite u.x, and `positive_atan(y / x)` never
  divides by zero. Ludus compiles Metal shaders with fast math and WGSL does not
  guarantee infinities, NaNs or signed zeros; the paper's encoding produced NaN
  for a vertex at the zenith on Metal. The shader tests finiteness on bit patterns.
- The arctangent is `ComputeArctangent` from FoundationMath's `math.slang`, not
  the backend's `atan`. Vulkan bounds `atan` only to 4096 ulp. Mesa lowers it to a
  polynomial whose absolute error reaches 3.3e-6 near |x| = 1 on lavapipe 25.2.
  Sector areas are differences of these angles, so on that driver the
  99th-percentile relative area error against C++ was 1.5e-3.
  `ComputeArctangent` uses Stephen L. Moshier's Cephes `atanf` range reduction and
  polynomial and stays within 3 ulp of float64 on every backend.
- Sector selection skips sectors without area, so rounding at the end of the
  distribution cannot select an empty sector, where the original produces NaN.
- The iteration's approximate exponent-flip reciprocal is an exact reciprocal,
  the variant the author's comment offers for ports.
- Horizon clipping is an independent implementation with the same result as
  supplement A.1, not its generated code. Its output index is dynamic on GPUs;
  the paper's spill-free switch is a possible later optimization.
- The paper's biased variant (section 6.4) is not provided.

Kahan's difference of products needs a fused multiply-add. The implementation
calls `std::fma` explicitly; contraction stays disabled. Shader targets that
evaluate `fma` unfused keep the algorithm but lose its 1.5 ulp bound.

Evidence: `projected_solid_angle_tests.cpp` checks 4000 random polygons and the
boundary cases of supplement A.2 against an independent float64 oracle, which
clips the polygon, integrates the cosine with Lambert's edge formula and inverts
the distribution by bisection. On Apple M5 the backward error scaled by the
projected solid angle has a 99th percentile of 1.1e-7, matching the paper's
Fig. 6b; the relative backward error grows only for small projected solid angles
(99th percentile 4.2e-5). Two iterations bring the residual sector area below
2e-7 for 99% of samples, against 4.8e-2 relative error for the initialization
alone (paper section 3.6 reports 0.02). A stratified quadrature integrates the
density to one within 0.5%. The renderer's `[polygon-sampling]` GPU test compares
the shader with C++ on 4096 cases; it runs natively on Metal here, and the
WGSL build compiles but is first executed in CI. On Mesa lavapipe 25.2 (Vulkan)
the relative area error has a 99th percentile of 8.8e-5 and the direction error
1.6e-5.

## Linearly transformed cosines over polygons

`linearly_transformed_cosine.hpp` integrates and samples a linearly transformed
cosine (LTC) inside a convex polygon. An LTC with linear transform `M` has the
density `p(ω) = max(0, (M⁻¹ω).z) · |M⁻¹| / (π · ‖M⁻¹ω‖⁴)`. That is a clamped
cosine of the direction `M⁻¹ω / ‖M⁻¹ω‖`, times the Jacobian of that map. Fitted
LTCs approximate specular BRDF lobes.

The header implements these sources from their text:

- Eric Heitz, Jonathan Dupuy, Stephen Hill and David Neubelt, "Real-Time
  Polygonal-Light Shading with Linearly Transformed Cosines", *ACM Transactions
  on Graphics* 35(4), Article 41, 2016, SIGGRAPH 2016
  ([DOI](https://doi.org/10.1145/2897824.2925895)):
  - section 3.1, Equation 1: the density;
  - section 3.2, Equation 3: the polygon integral;
  - Algorithm 1: importance sampling.
- Christoph Peters, "BRDF Importance Sampling for Polygonal Lights", section 4.1
  ([DOI](https://doi.org/10.1145/3450626.3459672)): combining the LTC with
  [projected solid angle sampling](#projected-solid-angle-sampling).

No code from either paper's GPL-licensed utilities is used. The shader port
`shaders/linearly_transformed_cosine.slang` is installed beside
`projected_solid_angle.slang`, which it includes.

```cpp
#include <ludus/foundation/math/linearly_transformed_cosine.hpp>

// M^-1 in the shading frame (+z is the shading normal), for example a fitted BRDF lobe
// rotated so that its view direction matches the receiver's.
LinearlyTransformedCosine lobe;
if (TryMakeLinearlyTransformedCosine(inverseTransform, lobe) == MathStatus::Success)
{
    LinearlyTransformedCosinePolygon polygon;
    if (TryPrepareLinearlyTransformedCosinePolygon(light, lobe, polygon) == MathStatus::Success &&
        GetLinearlyTransformedCosinePolygonIntegral(polygon) > 0)
    {
        Vector3 direction;
        if (TrySampleLinearlyTransformedCosinePolygon(polygon, Vector2{u0, u1}, direction) == MathStatus::Success)
        {
            const float density = EvaluateLinearlyTransformedCosinePolygonDensity(polygon, direction);
        }
    }
}
```

**Preparation.** Preparation transforms the polygon's vertices by `M⁻¹`, clips
them to `z ≥ 0` and prepares the result for projected solid angle sampling.

- **Integral.** The LTC's integral over the polygon (Heitz et al., Equation 3)
  is the transformed polygon's projected solid angle divided by π, a value in
  `[0, 1]`.
- **Empty clip.** If the transformed polygon is empty, the integral is zero. The
  caller must then disable the LTC technique, as Peters prescribes.
- **No horizon clip.** As in Peters' implementation, the polygon is **not**
  clipped against its own shading horizon. The LTC can be positive slightly
  below the horizon, so a sample can point below it, and the caller's BSDF then
  evaluates to zero.

**Sampling.** A sample maps the transformed polygon's projected-solid-angle
sample back with `M` and normalizes it (Heitz et al., Algorithm 1). Its density
is `p(ω)` divided by the integral. As for projected solid angle sampling, the
density evaluator assumes the direction lies in the polygon.

A sharp lobe pointing away from a light squeezes the transformed polygon into a
sliver. When the integral is negligible (the tests observe it below 1e-6), the
single-precision sample of that sliver can be inaccurate and can miss the
polygon. That is the same limit the paper reports for tiny, distant polygons
(section 3.7). A renderer that intersects the sampled direction with the light
then adds nothing for that sample. Its MIS weight is proportional to the
negligible integral.

**Representation.** The distribution depends only on the direction of `M⁻¹ω`
(Heitz et al., section 3.1).

- `TryMakeLinearlyTransformedCosine` stores `M⁻¹` scaled by an exact power of
  two, so its largest-magnitude entry lies in `[1, 2)`.
- For `M` it stores the adjugate of the scaled `M⁻¹`. The adjugate is a positive
  multiple of `M`, so no division is needed.
- Matrices that are not invertible with a positive determinant are rejected.
  Peters requires `|M| > 0`, and a negative determinant would mirror the
  hemisphere.
- Scaled determinants below `MIN_LINEARLY_TRANSFORMED_COSINE_DETERMINANT` (2⁻³²)
  are rejected as ill-conditioned.
- The renderer's sharpest lobe, at perceptual roughness 0.045, has a scaled
  determinant of about `α = 0.002`, far above that limit.

**Shader port.** Metal compiles shaders with fast math, so the port classifies
the scale exponent, determinant and finiteness on bit patterns. It passes
matrices as three `float3` columns, the layout of the C++ `Matrix3`.

**Evidence.** `linearly_transformed_cosine_tests.cpp` compares against an
independent float64 oracle:

- integrals, on 2000 random polygons and lobes with α down to 0.002, against
  the transform and Lambert's formula evaluated in float64;
- densities, against Equation 1;
- integrals, against area-sampled Monte Carlo integration of Equation 1;
- `E[1/pdf]`, against the solid angle of the polygon's support (Van Oosterom
  and Strackee's formula);
- the density's integral over the sphere.

It also covers the identity LTC, scale invariance, empty clips, samples below
the horizon and invalid inputs.

Measured results:

- The integrals agree with the float64 transform within `1e-6 + 1e-3 · integral`.
- Densities match Equation 1 to a 99th-percentile relative error of 5e-6.
- Samples fall outside the polygon at 3 in 14,176 (edge rounding), once
  negligible integrals are excluded.

The renderer's `[polygon-sampling]` GPU test compares the shader with C++ on
4096 cases. These include the identity, a shear reaching below the horizon, an
empty clip, rejected matrices, and random lobes down to α = 0.002.

| Metal on Apple M5, integrals ≥ 1e-4 | 99th percentile | Largest |
| --- | --- | --- |
| Relative integral and density error | 1.9e-4 | 5.2e-4 |
| Direction error | 1.8e-4 | 1.5e-3 |

These errors are larger than the projected-solid-angle port's, because the GPU
rounds the transformed vertices differently.

Below 1e-4, a sliver can hug the transformed polygon's horizon so closely that
its width in `1 - x² - y²` is less than one float32 step (2⁻²⁴). The lift
`z = sqrt(1 - x² - y²)` then resolves `z` only in steps of about 2.4e-4. A GPU
sample one ulp away from the C++ sample can round onto the horizon, where the
density is zero. The sliver's sector areas are differences of O(1) angles, so a
quarter-ulp change in the arctangent can move such a sample by about 2°. On
Metal, one of 889 sliver samples lands on the horizon. The float64 ideal sample
of that case lies between the C++ sample and the GPU sample. The test accepts
such samples only for slivers within `sqrt(8 · 2⁻²⁴)` of the horizon, and only
for at most 1% of sliver samples. The Vulkan/SPIR-V and WGSL builds
compile but are first executed in CI.

## Shading normal clipping

`shading_normal.hpp` clips a shading normal to the hemisphere of the outgoing
(view) direction. It implements one sentence of Christoph Peters, "BRDF Importance
Sampling for Polygonal Lights", section 6.1
([DOI](https://doi.org/10.1145/3450626.3459672)), from its text: "Shading normals
get clipped to the hemisphere of the outgoing light direction to avoid black
pixels due to normal mapping." A normal-mapped normal can face away from the
viewer although the surface faces it, and the BSDF is then zero.

```cpp
#include <ludus/foundation/math/shading_normal.hpp>

// normal and view are unit vectors; view points from the surface to the viewer.
Vector3 clipped;
if (TryClipShadingNormalToOutgoingHemisphere(normal, view, clipped) == MathStatus::Success)
{
    // Build the shading frame, sample and evaluate the BSDF with `clipped`.
}
```

The paper names neither the construction nor a margin. Ludus's choices:

- A normal whose cosine with the view is at least
  `SHADING_NORMAL_MINIMUM_OUTGOING_COSINE` (0.01) is returned unchanged.
- Otherwise the normal moves along the view direction until that cosine is
  0.01, and is renormalized. The result is continuous in both inputs; its cosine
  with the view is at least 0.01/√1.0001, and a normal facing directly away
  becomes the view direction.
- The margin is not zero because the BSDF is zero for a view on the shading
  horizon.

Unit-length inputs are a precondition that is not detected. A nonfinite input
returns `NonFiniteInput` and leaves the output unchanged.

The shader port `shaders/shading_normal.slang`
(`ClipShadingNormalToOutgoingHemisphere`) is installed beside `math.slang`, and
render graphs that declare `polygonal_light_sampling` include it. Whether a back
face is clipped is the caller's decision: the
[polygonal-light](../../development/render-graph-ray-passes.md#compare-brdf-importance-sampling-for-polygonal-lights)
and [RIS](../../development/render-graph-ray-passes.md#resample-many-area-lights-with-projected-solid-angle-sampling)
templates clip front faces only.

**Evidence.** `shading_normal_tests.cpp` checks a facing normal, the margin
itself, a normal facing away, a grazing normal and nonfinite inputs. It compares
4096 random pairs of unit vectors with a float64 evaluation of the same
construction, within 10⁻⁶ divided by the length of `n + (m − c)·v`: that sum
cancels for a normal facing nearly away, and normalization magnifies its float32
rounding. The clipped cosine equals `m / √(1 + m² − c²)`, which is smallest at
`c = 0`. The renderer's GPU tests compare the shader port with the C++ function:
the RIS weight kernel on 4096 views below the shading horizon within 10⁻⁵ per
component, and the polygonal-light estimators kernel through its CPU oracle.

## Standard normal quantile

`ComputeStandardNormalQuantile` in `scalar.hpp` is the inverse CDF of the standard
normal distribution, `Φ⁻¹`. A sampler uses it to map a uniform number to a Gaussian
one. It implements Michael J. Wichura, "Algorithm AS 241: The Percentage Points of
the Normal Distribution", Applied Statistics 37(3), 1988
([DOI](https://doi.org/10.2307/2347330)): PPND16's three rational approximations of
degree 7, with the published coefficients.

```cpp
#include <ludus/foundation/math/scalar.hpp>

// u in the open interval (0, 1); 0, 1, values outside it and NaN return NaN.
const float64 x = ComputeStandardNormalQuantile(u);
```

- **Accuracy.** The float64 overload is accurate to about 10⁻¹⁶ relative. The
  float32 overload evaluates the same polynomials in float32 and is accurate to a
  few float32 ulp.
- **Domain.** It is the open interval (0, 1). Move a `[0, 1)` random number inside
  it first, for example by adding half its 2⁻²⁴ spacing.
- **Shader port.** `math.slang` has `ComputeStandardNormalQuantile(float)`, with the
  same Horner order as the float32 overload. Metal compiles with fast math, so the
  shader has no NaN sentinel: it returns 0 outside the open interval.

**Evidence.** `scalar_tests.cpp` inverts `Φ(x) = erfc(−x/√2)/2` to within
10⁻¹³ relative for probabilities from 10⁻³⁰⁰ to 0.99, which covers all three
branches. It also checks symmetry about 0.5, the float32 overload against the
float64 one at 4095 probabilities, and the rejected inputs. The shader port runs
inside the
[slice-sampling-luminaire template](../../development/render-graph-ray-passes.md#sample-a-directional-luminaire-with-slice-sampling).
Its GPU estimator test checks the port only end to end, through the agreement of
slice sampling with uniform area sampling.

## Shader color types

`math.slang` declares `ColorRgb` and `ColorRgba`, aliases of `float3` and
`float4` that name a linear RGB color. `foundation_math.luslh` declares the LUSL space
`LinearRgb`, which tags the same values (`float32x3<LinearRgb>`) and is
checked by the compiler. They have no C++ counterpart: they describe shader
values only. See [Colors](../tooling/shader-language.md#colors) for their use.

## GPU transfer

CPU value layout is **not** a shader ABI. Use explicit flat-column export helpers
(no `reinterpret_cast` of a `Vector3`/`Matrix3`/`Affine3` into a buffer struct).
Depth clear/compare selection, the single Vulkan Y adaptation, and per-buffer
uniform/storage layout belong to the consuming graphics code. See the shader
fixture plan under `docs/architecture/math-evidence/`.

## PCG provenance and license

The PCG32 (XSH-RR) algorithm and seeding sequence in `random.hpp`/`random.cpp`
are adapted from Melissa O'Neill's PCG reference `pcg-c-basic`
(<https://www.pcg-random.org/>), distributed under the Apache License 2.0. Only
the small integer algorithm is reimplemented in Ludus style; no source file is
copied. The frozen known-answer sequence for `seed=42, selector=54` is
`a15c02b7, 7b47f409, ba1d3330, 83d2f293, bfa4784b, cbed606e`.

## Reference-rendering helpers

`DecodeSrgb` / `EncodeSrgb` implement the W3C CSS Color 4 §10.2 transfer for
finite channels in [0,1]; outside that domain they return NaN. Alpha is not sRGB.
`NextFloatDown` returns the adjacent lower FP32 value (IEEE infinities/NaNs follow
the math boundary). `TryOffsetRayOrigin` accepts finite position, nonnegative
component error and unit geometric normal/direction, projects error onto the
oriented normal and rounds each changed component outward. Failure preserves
output. It follows PBRT 4e §6.1, with a minimum normal step near zero for GPU FTZ;
callers must supply conservative reconstruction error, not a scene-sized epsilon.
The [RT1 profile](../../architecture/renderer-systems.md#l6-implemented-scope-rt0-and-rt1)
records its actual reconstruction allowance and thin-geometry limitations.

## Stochastic pairwise MIS

`stochastic_pairwise_mis.hpp` and the installed `stochastic_pairwise_mis.slang`
provide version 1 of the same checked FP32 scalar operations. C++ calls return
`MathStatus`; shader calls return `bool` and take an initialized `inout` result.
Failure preserves that result. No operation allocates or owns samples, resources,
visibility queries or random dimensions.

| Operation | Purpose |
| --- | --- |
| `TryComputePairwiseConfidenceScale` | Scale every neighbor confidence by `min(drawCount / neighborCount, 1)` |
| `TryComputePairwiseCanonicalBase` | Defensive canonical base weight |
| `TryComputePairwiseNeighborMis` | One deterministic neighbor MIS weight |
| `TryComputePairwiseCanonicalTerm` | One canonical correction term at the canonical sample |
| `TryComputeStochasticMisWeight` | Correct each with-replacement occurrence by `1 / (drawCount * selectionPmf)` |
| `TryComputePairwiseShiftedTarget` | Transform a source target to destination measure by dividing by the forward absolute Jacobian |
| `TryComputePairwiseResamplingWeight` | Form `MIS * destinationTarget * sourceUCW * forwardJacobian` |
| `TryComputePairwiseContributionWeight` | Finalize `weightSum / selectedTarget`, without another sample-count division |

Finite, nonnegative inputs are required; canonical confidence is positive, and
neighbor confidence cannot exceed their sum. Zero Jacobian denotes a failed
partial shift. Invalid domains, nonfinite inputs and overflowing intermediates
fail explicitly. Division and subnormal flushing need numerical CPU/GPU tolerance.
The complete measure, support and sampling contract is in
[the randomness architecture](../../architecture/randomness.md#stochastic-pairwise-mis).
The [render-graph guide](../../development/render-graph-restir-templates.md#use-stochastic-pairwise-mis-for-large-spatial-kernels)
covers the supplied adapters and reusable cell sampler.

## Multiple importance sampling weights

`multiple_importance.hpp` and the installed `multiple_importance.slang` compute
version 1 of the multiple importance sampling (MIS) weights of Veach and Guibas
(SIGGRAPH 1995, section 4) for two or three strategies. Every render-graph scene
program receives the shader port through the scene interface, so a template
selects a heuristic instead of writing its own weight function.

```cpp
#include <ludus/foundation/math/multiple_importance.hpp>

namespace math = ludus::foundation::math;
const math::MultipleImportanceRule rule = math::MakeMultipleImportanceRule(math::MultipleImportanceHeuristic::Power);
const float32 lightWeight = math::ComputeMultipleImportanceWeight(rule, lightDensity, bsdfDensity);
const float32 bsdfWeight = math::ComputeMultipleImportancePowerWeight(bsdfDensity, lightDensity); // beta = 2
```

| Heuristic | Value | Weight of strategy `i` |
| --- | --- | --- |
| `Balance` | 0 | `p_i / sum_k p_k` |
| `Power` | 1 | `p_i^beta / sum_k p_k^beta`; `Exponent` is beta, default 2 |
| `Cutoff` | 2 | Balance among the strategies with `p_k >= alpha * max_k p_k`; `CutoffThreshold` is alpha |
| `Maximum` | 3 | 1 for the largest density; equal largest densities share it |

The values are stable, so a `UInt32` Graph setting converts directly:
`MultipleImportanceHeuristic(MIS_HEURISTIC)` in Slang. Densities are effective
sample densities `n_i p_i` in one measure. A nonfinite or nonpositive sampled
density, a nonfinite other density or an invalid rule (an exponent that is not
finite and positive, a threshold outside `[0, 1]`, an unknown heuristic) returns
0. A zero or negative other density drops that strategy, so pass 0 for a strategy
a pass lacks or one that never proposes the sample, such as BSDF sampling for a
delta light. The weights of one sample sum to one within FP32 rounding. Densities
are divided by the largest before the heuristic, so large ratios neither overflow
nor flush every term to zero, and beta = 2 squares exactly. The shader port
classifies finiteness on bits for Metal fast math. Other exponents call `pow`,
which GPUs may round differently from the CPU; the random-parity corpus compares
the other heuristics bit for bit on every GPU backend.

## Orthonormal basis

`orthonormal_basis.hpp` and the installed `orthonormal_basis.slang` complete a
finite unit normal to a right-handed basis. C++ `MakeOrthonormalBasis(normal)`
returns an `OrthonormalBasis` with `Cross(Tangent, Bitangent) == normal`; the
shader writes the same axes through `out` parameters. It is
the branchless construction of Duff et al., ["Building an Orthonormal Basis,
Revisited"](https://jcgt.org/published/0006/01/01/) (JCGT 6(1), 2017, Listing 3),
which removes the cancellation of Frisvad's formula near the negative z pole.
Negative zero counts as nonnegative. The basis switches hemispheres across
`z = 0`, so a sample mapping built on it changes there; it is exact at both poles.
Render-graph scene programs receive the shader port through the scene interface;
the ReSTIR GI template samples its source hemisphere with it. The CPU tests and a
GPU regression (`orthonormal_basis_gpu_tests.cpp`) check unit length,
orthogonality and handedness within 2e-6 on the paper's binary32
counterexamples, both poles and both sides of the sign boundary, and the GPU
output against the CPU reference.

## Ray-triangle intersection

`ray_triangle.hpp` and the installed `ray_triangle.slang` find where a ray from a
point meets a triangle, in single precision, with the barycentrics that
`GetSurfaceHit` takes. Every render-graph scene program receives the shader port
through the scene interface; the polygonal-light-sampling and
ris-projected-solid-angle templates map a sampled direction to a point on an
emissive triangle with it.

```cpp
#include <ludus/foundation/math/ray_triangle.hpp>

namespace math = ludus::foundation::math;
float32 distance = 0;
math::Vector2 barycentric; // weights of position1 (X) and position2 (Y)
if (math::TryIntersectRayTriangle(origin, direction, position0, position1, position2, distance, barycentric) == true)
{
    const math::Vector3 hit = origin + direction * distance;
}
```

The ray meets the plane at `t = dot(n, position0 - origin) / dot(n, direction)`
with `n = cross(position1 - position0, position2 - position0)`, and the hit is
inside when both barycentrics are nonnegative and sum to at most 1, so points on an
edge or vertex count. `t` is in units of the direction's length and must be
positive. A degenerate triangle, a direction parallel to the plane or not finite, a
plane at or behind the origin, a nonfinite intermediate or a point outside returns
false with zero outputs. Either winding hits. The shader port performs the same
operations in the same order and tests finiteness on bits for Metal fast math. The
random-parity corpus compares it with the CPU function on every GPU backend: the
hit flag exactly, the distance and barycentrics within `1e-5` relative, because a
GPU may fuse the products. Its cases stay at least `0.02` from an edge in
barycentrics, or exactly on one, so rounding cannot move a ray across it.

`ComputeTriangleOffset(point, position0, position1, position2)` returns the
offset from a point to the nearest point of a triangle, in C++ and Slang; its
length is their distance. `ComputeSegmentOffset(begin, end)` does the same for a
segment given relative to the query point. Both work relative to the query point,
so their rounding error grows with the triangle's extent around it and not with
its distance from the world origin. A degenerate triangle is its three segments.
The inputs must be finite. The renderer uses the triangle offset to find a
surface too close to a diffraction point for a ray to separate them. The
random-parity corpus compares the two languages within `1e-5` relative.

## Scalar inference helpers

`TryConvertToFloat32` checks a binary64 input against the finite binary32 range
before narrowing it. Invalid/nonfinite inputs preserve the output; ordinary
rounding, including underflow to signed zero, applies on success. Model setup
uses this boundary before storing JSON training scales in GPU parameters.

`ComputeErrorFunction` exposes the scalar error function in binary32 and binary64
on the CPU, and binary32 in the shared `math.slang` include. The CPU uses the
platform math implementation; the shader uses Abramowitz and Stegun formula
7.1.26 (maximum absolute approximation error about `1.5e-7` before binary32
rounding). Signed zero and infinite endpoints are preserved. Neural GELU uses
this common primitive; it is not a vendor tensor intrinsic. See the attribution
beside the shader implementation for the original formula.
