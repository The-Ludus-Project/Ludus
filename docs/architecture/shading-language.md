# Ludus Shading Language (LUSL)

Status: proposed, November 4, 2026; the design's open questions were resolved the
same day (see [resolved questions](#resolved-questions)). L1 is implemented in
`Ludus::ShaderLanguage`, `luslc`, `ShaderCompiler` and the render-graph build:
the preprocessor (L1a), parser and formatter (L1b), checker (L1c), IR, Slang
emitter and `luslc` (L1d), `.lusl` sources in compiler requests (L1e-1), and
render-graph programs with a ported shader (L1e-2). The
[module guide](../modules/tooling/shader-language.md) describes their exact
behavior and limits. Still open from L1:
- reporting development bounds-check failures through the render graph;
- the Metal loop code-generation measurement.

L2 is implemented:
- L2a: interfaces, conformance, extensions, struct constants and
  interface-constrained templates lowered to Slang generics;
- L2b: concepts, `requires`, `if constexpr`, constraint ordering, specialization,
  and the specialization and `groupshared` clear reports;
- L2c: specialization budgets declared by render-graph packages
  (`budgets.specializations`), the reports in `build-report.json`, and the
  material-permutation sample, whose pixels match its Slang-interface version
  on the GPU.

L3 is in progress:
- L3a: raster render-graph callbacks in LUSL, the schema generator's LUSL
  output (`graph_schemas.luslh`), read-only `extern slang` uniforms, and a
  ported raster graph whose pixels match its Slang original on the GPU.

- L3b: resource types, vertex and fragment entry points, automatic binding
  slots and stage locations, the reported slot table with generated C++
  constants, `.lusl` sources in `ludus_compile_shader`, and a composite shader
  whose pixels match its Slang original on the GPU.

- L3c: the original SDK headers generated from Slang reflection (retired in wave 5)
  (`lusl-declarations`, `generate_luslh.py`, `ShaderCompiler::ReflectDeclarations`),
  and generated declarations of ray-callback storage bindings.

- L3d: the shared scene shader interface for LUSL (`scene_shader.luslh`,
  `scene_payload.luslh`), generated with enums, wrapper preludes and macro
  constants, and scene-interface callbacks in LUSL whose query outcomes match
  their Slang originals on the GPU.

L3 ray storage has installed-SDK execution evidence for uniform and mixed
control flow on Metal (Apple M5).
The [ray-storage fixture](../modules/tooling/shader-language.md#ray-storage-comparison)
also targets SPIR-V. Execution on a Vulkan device with inline ray queries remains open;
the [GPU coverage ledger](../development/gpu-coverage-ledger.md#ledger) records it as a gap.

L4 is in progress:
- L4a: the language server, `luslc lsp`: diagnostics on every change,
  definition, hover, document symbols, formatting and completion over the
  compiler library.
- L4b: the code editor's LUSL language: coloring from the compiler's keyword
  table, structural editing, in-process formatting, and completion and
  navigation of render-graph LUSL sources through `luslc lsp`.
- L4c: [uniformity](#uniformity): derivative operations in non-uniform control
  flow are errors on their LUSL lines, functions carry the requirement to their
  calls, and `uniform` parameters take only uniform arguments.

- L4d: [coordinate-space types](#matrices-and-coordinate-spaces):
  `space` declarations, numeric types that name their spaces, and errors
  where values of two spaces meet.
- L4e: debug-view qualification per target, behind
  `Request::ShouldEmitDebugInformation`, and the
  [dynamic dispatch evaluation](#interfaces-concepts-and-templates), which keeps
  `dynamic` reserved.

The tree-sitter grammar shipped with the code editor's syntax-service
milestone, under the
[ADR 0026 amendment](../decisions/0026-tree-sitter-syntax-dependency.md#amendment-the-lusl-grammar)
for Ludus-owned grammars ([code editor](code-editor.md)).

L5 is proposed: [migrating the repository's shaders](#migrating-the-repositorys-shaders-l5)
from Slang to LUSL, in Ludus and in the Sample project.

[ADR 0027](../decisions/0027-ludus-shading-language.md) records the decision to
build LUSL as a front end that emits Slang, and the alternatives it rejected.

This page owns the LUSL language design, its compiler architecture and its
delivery plan. The [render graph architecture](render-graph-authoring.md) keeps
ownership of shader configurations, schemas, build identity and packages. The
[shared scene shader contract](shared-scene-shader-contract.md) keeps ownership
of the scene shader API. `Ludus::ShaderCompiler` keeps ownership of the pinned
Slang session and target artifacts ([ADR 0010](../decisions/0010-shader-toolchain-feasibility.md),
[ADR 0013](../decisions/0013-browser-glsl-es-shader-toolchain.md)). The
[code editor architecture](code-editor.md) owns language registration and
editor services.

## Goal

LUSL is a C-based shading language whose rules match the Ludus coding
standards. Its compiler checks LUSL source and lowers it to Slang. The existing
pinned Slang chain then produces every portable target: SPIR-V, ray-query SPIR-V,
WGSL and Metal, plus GLSL ES and DXIL through their existing paths. LUSL inherits
those targets, the reflection and layout checks and the package format without
changing them.

Several Ludus rules can only be checked in review today, because
`source_policy.py` is lexical and Slang accepts code that breaks them. LUSL
makes them compile errors:

- no unary `!`: write `condition == false`;
- no implicit conversions;
- one declarator per declaration;
- `out` and `inout` written at the call site, and no aliasing between writable
  arguments;
- named sizes in array declarations;
- no read before a definite write, unless explicitly opted out.

It also adds what the author asked for: named arguments, `= 0` zero-filling any
type, a C preprocessor, and concept-based metaprogramming to select material and
permutation variants.

Non-goals:

- **Slang stays supported.** LUSL lowers to Slang, LUSL and Slang code call
  each other, and game projects may keep writing Slang. L1–L4 migrated no
  existing file; [L5](#migrating-the-repositorys-shaders-l5) migrates the
  repository's own shaders once LUSL can express them.
- **No new GPU capability.** LUSL cannot express anything the RHI and the
  selected target profile do not already support.
- **No runtime shader generation.** Shipping runtimes consume cooked packages
  and need neither the LUSL nor the Slang compiler.
- **Not a visual shader-expression language.** That stays conditional, as the
  render graph architecture states.

## Name and files

The language is **LUSL**, the Ludus Shading Language.

- `.lusl` files are compilable modules.
- `.luslh` files are include-only declarations, mirroring `.slang`/`.slangh`.
- The `lu` prefix matches the existing `.luscene.json`, `.lushader.json` and
  LUSCN names.
- *LSL* was rejected because it already names the Linden Scripting Language and
  the Lab Streaming Layer.

## Compiler architecture

```text
Immutable source snapshot (.lusl, .luslh, .slang) + selected configuration values
  -> preprocessor        configuration macros only; keeps every token's source position
  -> lexer and parser    bounded, recovers from errors, no exceptions
  -> semantic analysis   names, types, constants, definite assignment, calls, concepts
  -> LUSL IR             typed and target-independent; the seam for later direct backends
  -> Slang emitter       deterministic Slang module plus source map
  -> ShaderCompiler      pinned Slang session, reflection, target artifacts (unchanged)
  -> render-graph build  layout validation, packages, diagnostics (unchanged)
```

| Owner | Responsibility |
| --- | --- |
| `Ludus::ShaderLanguage` (new, `modules/tooling/shader_language`) | Preprocessor, parser, checker, IR, Slang emitter, formatter, source maps and structured diagnostics |
| `Ludus::ShaderCompiler` (existing, `modules/tooling/shader_compiler`) | Accepts `.lusl` files in a request snapshot, lowers them before the Slang session, maps Slang diagnostics back through the source map |
| Render-graph build | Unchanged ownership of configurations, budgets, identity and packages; a program source may name a `.lusl` file |
| `luslc` (new, `tools/luslc`) | Command-line lowering, checking and formatting for the CMake helpers, tests and external projects; uses the same library |
| Code editor | Registry record, syntax grammar and language services ([tooling](#tooling)) |

Rules for the compiler:

- **One compiler core.** Offline builds and live builds use the same library, as
  the render graph architecture requires for Slang. The editor does not get a
  second compiler.
- **Generated Slang is an intermediate.**
  - A `.lusl` source lowers to a generated Slang file at a derived path in the
    request snapshot (`main_shaders/shade.lusl` becomes
    `main_shaders/shade.lusl.slang`). The generated render-graph wrappers
    include that file.
  - The editor shows it read-only, and nobody edits it.
  - The build regenerates it from the LUSL source.
- **Engine implementation rules apply.** The compiler is C++23 with no
  exceptions, STL containers or algorithms. It uses Ludus containers and
  FoundationParsing, returns explicit statuses, and admits only bounded input.
- **No new compiler host.** The library also builds with Emscripten, so the
  browser editor can check and format LUSL. Producing target artifacts in the
  browser follows `ShaderCompiler`'s existing platform support.
- **One owner per limit.**
  - The snapshot's file count and byte limits stay owned by `ShaderCompiler`
    (`MAX_SOURCE_FILES`, `MAX_SOURCE_BYTES`), and the generated Slang must fit
    them.
  - `ShaderLanguage` owns its own limits: tokens, include depth, macro expansion
    depth and count, syntax nodes, specializations and retained diagnostics.
  - Their values are set in L1, measured against built-in content. The
    preprocessor's limits are listed in the
    [module guide](../modules/tooling/shader-language.md#limits).

## Language

The examples below illustrate the proposal. The L1 implementation turns them
into grammar, golden tests and a usage guide.

### Preprocessor

LUSL keeps a C preprocessor, run before parsing:

- **Directives**: `#include "path"`, `#pragma once`, object-like and
  function-like `#define`, `#undef`, `#if`, `#ifdef`, `#ifndef`, `#elif`,
  `#else`, `#endif`, `defined(...)` and `#error`.
- **Includes** take only quoted paths, resolved inside the captured snapshot.
  There is no filesystem fallback.
- **An undefined identifier in `#if` is an error**, not C's silent `0`. This
  catches misspelled option names.
- **External macros come only from configuration values.** A request carries
  the selected render-graph configuration values. Neither the build nor `luslc`
  has a free-form `-D`, keeping the render graph's rule against raw macro
  injection.
- **Unknown configuration names are rejected.** A file that tests a name no
  declared configuration sets is an error.
- **Macro reads join the build key.** Every configuration macro a file reads is
  part of its identity.
- **Diagnostics show the expansion stack** from the macro use to its
  definition.
- **The emitted Slang contains no LUSL macros.** Slang files included through
  [`extern slang`](#slang-interoperability) keep their own preprocessing.
- **Stringification (`#`) and token pasting (`##`)** have their C meanings.
  - A pasted result must form one valid token, or the expansion is an error.
  - Strings exist only in `static_assert` messages, `#error` and attribute
    arguments, so stringification is useful only there.
  - Every check, including naming, runs on the expanded declarations. Its
    diagnostic points at both the macro use and the definition that pasted the
    name.

### Declarations and statements

- Declarations are C-like: `Type name = initializer;`. The grammar allows
  exactly one declarator per declaration, including struct members and loop
  initializers.
- `static const` declares a module constant. Its initializer is a constant
  expression evaluated by the front end.
- Array sizes must be a named constant or a template parameter, never a literal:
  `float32 weights[LOBE_COUNT];`.
- Assignment (`=` and compound forms) and `++`/`--` are **statements, not
  expressions**. `if (a = b)` cannot compile, and `name = value` inside a call is
  unambiguous.
- Removed from C: the comma operator, `goto`, pointers, references, function
  pointers, unions and recursion (rejected from the call graph).
- Control flow: `if`, `else`, `for`, `while`, `do`, `switch`, `break`,
  `continue`, `return` and `discard`.
  - A `switch` case must end in `break`, `return` or an explicit
    `[[fallthrough]]`.
  - Loop and branch attributes such as `[unroll]` and `[loop]` pass through to
    Slang from an allowlist.

#### Control flow blocks

Every `if` (including `if constexpr`), final `else`, `for`, `while` and `do`
requires a braced body. Both the compiler parser and the Editor's Tree-sitter
grammar enforce this rule. For shaders copied from older templates, see
[Brace copied shaders](../modules/tooling/shader-language.md#brace-copied-shaders).

This makes the extent of a branch explicit even when it contains only a `return`
or `continue`. An `else` can introduce another `if` directly. Each arm of the
chain still has its own block.

```c
if (distance <= 0.0)
{
    continue;
}
else if (distance > maximumDistance)
{
    return false;
}
```

Use an empty block for an intentionally empty body. A lone semicolon is
invalid. In a `do` loop the trailing `while (condition);` closes the loop
and takes no second body. The rules for `switch` cases stay unchanged.

After preprocessing, the parser reports `LUSL0301` at the first token where it
expected `{`, names the construct and tells the author to wrap the body in
braces. It recovers from the missing braces so later diagnostics are still
reported. This is a syntax error under every [style setting](#style-rules).
The [formatter](#tooling) changes whitespace only. Put braces on their own
lines, keep expressions on one line when they fit and leave no blank lines
between arms. For C++ and Slang, the equivalent convention belongs in
formatting or lint checks.

#### Runtime const locals

A function-local `const` accepts any well-typed initializer, including a
runtime function call. The initializer is evaluated once each time execution
reaches the declaration. A `const` local requires an initializer
that produces a value, so `= void` is invalid.

The local and its fields and elements are read-only after initialization.
The checker rejects assignments, increments and decrements, mutating method
calls, and uses of the local or its subobjects as `out` or `inout` arguments.
Reads and value copies are allowed.

Constant-expression eligibility still depends on the initializer. A local
initialized by a constant expression keeps its existing compile-time uses.
A runtime-initialized local is invalid in constant-expression positions such
as an array size or `static_assert`. Module and struct `static const`
declarations still require compile-time initializers. Uniformity and
coordinate spaces follow the existing analysis of the initializer.

Functions can return related values together in a named struct. The caller can
bind the whole result read-only with a local declaration:

```c
const LightSample sample = SampleIncidentLight(scene, selected, receiver, shapeSample);
```

The checker records a runtime-initialized local as `Symbol::IsRuntimeConstant`,
and lowering writes it as an ordinary Slang local initialized at its
declaration. Usage and diagnostics are in the
[module guide](../modules/tooling/shader-language.md#names-and-declarations);
[issue 2214](https://github.com/The-Ludus-Project/Ludus/issues/2214) delivered it.

### Types

| Kind | Spelling | Slang lowering |
| --- | --- | --- |
| Boolean | `bool` | `bool` |
| Integers | `int32`, `uint32`; `int16`, `uint16`, `int64`, `uint64` when the target profile supports them | `int`, `uint`, `int16_t`, ... |
| Floating point | `float32`; `float16`, `float64` when the target profile supports them | `float`, `half`, `double` |
| Vectors | `float32x3`, `uint32x2`, `boolx4`, ... | `float3`, `uint2`, `bool4`, ... |
| Matrices | `float32x4x4` (rows × columns) | `float4x4`, with the orientation below |
| Arrays | `T name[COUNT]` with a named count | fixed-size array |
| Aggregates | `struct`, `enum class` with an explicit underlying type, `interface` | same |
| Resources and contexts | declared by generated render-graph bindings or [`extern slang`](#slang-interoperability) | unchanged |

- Scalar names match the C++ fixed-width aliases. Using a type the selected
  target profile lacks is a compile error naming the profile.
- `bool` may not appear in a struct that crosses the buffer boundary. Use
  `uint32`, matching the render graph's rejection of accidental host `bool`
  layouts.
- **Slang/HLSL-style aliases are accepted.**
  - The aliases: `float`, `int`, `uint`, `half` and `double`, plus the vector
    and matrix forms built from them (`float3`, `uint2`, `bool4`, `half3`,
    `float4x4`, ...).
  - Each is an exact alias of the fixed-width type with the same width:
    `float3` *is* `float32x3`. Mixing the two spellings is therefore never a
    conversion.
  - Diagnostics name the fixed-width spelling.
  - The formatter keeps whichever spelling the author wrote.

### Matrices and coordinate spaces

- **Same conventions as FoundationMath**:
  - column vectors: `positionClip = WorldToClip * positionWorld`;
  - `A * B` applies `B` first;
  - column-major storage for matrices visible to buffers.
- **`*` is the linear-algebra product** between a matrix and a vector or two
  matrices. The emitter lowers it to Slang `mul` with whichever operand order
  that storage convention needs. The convention is verified on every target by
  the L1 tests.
- **Component-wise products** stay as `*` between vectors.
  `MultiplyComponents(a, b)` spells the rare component-wise matrix product.
- **Space suffixes** (`PositionWorld`, `WorldToClip`) follow the existing naming
  rules.
- **Coordinate-space types (L4d)** let the compiler check those suffixes'
  meaning:

  ```c
  space World;
  space Clip;

  float32x4<Clip> Project(in float32x4x4<World, Clip> worldToClip,
                          in float32x4<World> positionWorld)
  {
      return worldToClip * positionWorld;
  }
  ```

  - `space Name;` declares a space at the top level. `space` is contextual, so
    existing names stay valid.
  - A numeric scalar or vector can name one space. This covers floating-point,
    signed integer and unsigned integer elements of every supported width.
    A floating-point matrix names its source and destination spaces
    (`float32x4x4<World, Clip>`), in the order of the `WorldToClip` naming rule.
    Booleans, enums and integer matrices cannot carry space annotations.
  - `M * v` needs `v` in `M`'s source space and gives `M`'s destination space.
    `A * B` needs `B`'s destination to be `A`'s source. A scalar scale
    preserves the transform. A matrix entry has no single coordinate space.
  - Declared fields, array elements, parameters and function results carry
    their annotations. A vector component (`v.x` or `v[i]`) and a swizzle
    inherit the vector's space. The index selects the component and contributes
    no space. Numeric casts, splats and constructors preserve the common space
    of their inputs, so `float32(pixel.x)` still has space `Pixel`.
  - A buffer or texture can store tagged elements. Indexing
    `StructuredBuffer<uint32<Pixel>>` yields `uint32<Pixel>`. Texture loads
    and samples also preserve the element tag. Addresses, sampling coordinates
    and `GetDimensions()` are independent of the stored value's space.
  - The checker rejects conflicting tags in arithmetic, comparisons, branches
    of `?:`, intrinsic arguments, constructors and assignments, including
    initializers, call arguments and returns. Comparisons yield untagged
    booleans. Arithmetic keeps the common space, with one exception. **Dividing
    two tagged scalars in the same space produces an untagged ratio.** Dividing
    by an untagged scale keeps the tag. Vector division remains component-wise
    and preserves the vector's space.
  - `length` and `distance` return a scalar in the input space. Component-wise
    operations such as `abs`, `min`, `max` and `clamp` preserve the common
    space. `dot`, `determinant`, `sign`, `atan2`, `step` and `smoothstep`
    check their inputs and produce untagged results. `transpose` swaps a
    matrix's spaces.
  - **A value without a space adopts its context's space.** An untagged
    declaration drops the initializer's tag on later reads. A cast alone
    cannot change a coordinate's frame. These checks do not track physical
    dimensions, powers of units or the distinction between points and directions.
  - The row-vector product `v * M` is not modeled.
  - Spaces are compile-time only: lowering erases them, so layouts, build
    identity and generated Slang do not change.

### Conversions and literals

- **No implicit conversions.** That includes integer to float, float to integer,
  `bool` to or from integers, enums to integers, a scalar spread into a vector,
  and a vector shortened to fewer components.
- **Conversions are explicit and use functional syntax**:
  - `float32(count)`, `uint32(index)`;
  - `float32x3(1.0)` to fill a vector from a scalar;
  - swizzles such as `value.xyz` to shorten a vector.

  C cast syntax `(T)x` is not available.
- **Vector-scalar arithmetic** (`direction * distance`) is an operator defined
  for those operand types, not a conversion. Every other binary operator needs
  identical operand types.
- **Literals are untyped constants**, as in Go:
  - An integer literal becomes the target type when its value is exactly
    representable. A floating literal becomes a floating type when it is in
    range, rounded to nearest.
  - `float32 x = 1;` is valid. `uint32 u = -1;` and `int32 i = 1.5;` are errors.
  - Constant expressions are evaluated exactly by the front end, and overflow is
    an error.
- **Boolean operators**: `&&` and `||` take only `bool`, and conditions in `if`,
  `while`, `for` and `?:` must be `bool`. Unary `!` does not exist; write
  `condition == false`.
- **Bare `bool` operands are a style warning.**
  - Ludus style writes `condition == true` instead of a bare boolean operand.
    For Slang and C++ that rule is review-only, because the lexical gate cannot
    see types. The LUSL checker can.
  - Where it fires: a `bool` value used directly as an `if`, `while`, `for` or
    `?:` condition, or as an operand of `&&` or `||`.
  - Examples: `if (isVisible)`, `isA && isB`.
  - Each warning carries an automatic fix that inserts `== true`, and the
    formatter can apply it.
  - The warning follows the [style setting](#style-rules): an error in the
    engine repository.
  - Non-`bool` conditions such as `if (count)` are always errors, because there
    are no implicit conversions.

### Zero initialization

Assigning or initializing **the literal `0`** to a value of any type zero-fills
the whole value.

- **What zero means per type:**
  - integers become `0`;
  - floats become `+0.0`;
  - `bool` becomes `false`;
  - vectors, matrices, arrays and structs are filled recursively.
- **Forms:** `T value = 0;`, `value = 0;` (including assignment to an `out`
  parameter) and struct member defaults.
- **Only the literal token `0` triggers it.** `0.0`, or a named constant equal
  to zero, does not.
- **Rejected targets:** resources, interface-typed values and other opaque
  values, which have no zero.
- **Lowering:** the emitter produces an explicit Slang zero construction.
  Readback tests on each target prove the memory is zeroed.

```c
ScenePayload payload = 0;          // every member zero
float32x4 accumulated[TAP_COUNT] = 0;
payload = 0;                       // reset in a loop
```

Declarations without an initializer:

- **Definite assignment.** `T value;` is legal only if the checker proves a
  write before every read on every path. The same applies to `out` parameters
  before each `return`. A possible read before a write is an error that offers
  `= 0` as a fix.
- **`= void` opts out.** `T value = void;` leaves the value uninitialized and
  skips the analysis, as in D. Use it for large arrays filled by loops the
  analysis cannot follow. Reading it before writing it gives an unspecified
  value.

`groupshared` declarations must say `= 0` or `= void`:

- `= 0` makes the emitter insert a cooperative clear at the start of every
  compute entry point that reaches the declaration. Each thread clears a strided
  slice, then a group barrier runs before any user code.
- That needs a constant thread-group size.
- L1 emits the clear. The build report of the cleared bytes per entry point,
  which makes the cost visible, arrives in L2.

### Functions, parameters and calls

Parameters are copied: `in` (the default), `out` (written, must be definitely
assigned) and `inout`. There are no references. An input parameter may also be
`const`, which keeps the function's own copy read-only
([const parameters](#const-parameters)).

A call with a writable parameter names every argument, and the operator states its
direction ([Directional argument bindings](#directional-argument-bindings)).

```c
float32x3 radiance;  // no initializer: the output below is its first write
bool hasHit = TraceRadiance(scene = scene, ray = ray, radiance => radiance);
```

- **Aliasing:** one variable may not reach two writable parameters of a call.
  Overlapping parts count, such as `hit` and `hit.NormalWorld`. Copy-in/copy-out
  therefore always matches what a reference would have done.
- **Named arguments** follow Python's call rules:
  - positional arguments come first, then named ones; a call with a writable
    parameter has named arguments only;
  - bind each supplied argument once and supply every writable destination;
  - only an input with a constant default can be omitted.
- **Evaluation order** is the order written, left to right. When that differs
  from parameter order, the emitter introduces temporaries, so the emitted Slang
  never relies on named-argument support.
- **Parameter names are part of a function's interface.** Renaming one breaks
  named callers, and the diagnostic names the old and new spelling.
- **Overload resolution** considers names as well as types. Named arguments
  work for interface methods and constructors too.

#### Output parameter initializers

**Designed in [#4014](https://github.com/The-Ludus-Project/Ludus/issues/4014);
implemented in the compiler by [#4015](https://github.com/The-Ludus-Project/Ludus/issues/4015).**
A LUSL function or method with a body can declare a constant entry value for an
`out` parameter. The caller still supplies a destination. The
[language reference](../modules/tooling/shader-language.md#output-initializers)
lists the rules and diagnostics.

For example, given a finite density, a diffraction sampler can reject a
candidate before publishing either result.

```c
bool TryAcceptSample(in Ray candidate, in float32 density,
                     out Ray ray = 0, out float32 azimuthDensity = 0)
{
    if (density <= 0)
    {
        return false;
    }
    ray = candidate;
    azimuthDensity = density;
    return true;
}
```

| Declaration | At the call | On entry to the body |
| --- | --- | --- |
| `in float32 scale = 1` | May omit the input | Use the supplied value or the default |
| `out Ray ray = 0` | Supply a writable destination | Zero every field before the first statement |
| `out Ray ray` | Supply a writable destination | Require a write before any read and on every normal exit |
| `inout RayQueryContext queries` | Supply initialized writable state | Read the caller's value and reject a declaration initializer |

**Failure behavior.** The early return above copies out two zero values.
If the function instead writes `azimuthDensity` and then returns `false`,
the caller receives that write. The Boolean result never rolls back a write
or resets `inout` state. When failure must preserve the declared values,
validate local candidates first and assign the outputs together after the
last possible failure. Callers still check success before using the sample.

**When to use it.** Prefer a declaration initializer when a fallible helper
starts every call with the same fallback, such as `NO_TRIANGLE` and zero
probability in `TrySelectEmissiveTriangle`. Leave the output bare when a
missing assignment should be a compile error. Keep input-dependent values
such as the original position in `TryOffsetOrigin` in the body.

**Compiler rules**

- Check the expression against the output type using the existing constant
  expression and literal-zero rules. Reject `= void`, run-time values and
  initializers on bodyless declarations, including interface requirements
  and `extern slang`. Point to the initializer and suggest moving a run-time
  assignment into the body or removing an invalid initializer.
- Lower each initializer once, in declaration order, as a whole-value
  assignment before the first statement. Map it to the declaration. Start
  definite-assignment tracking for that output with this write. Preserve
  the existing checks for every other output.
- Keep entry values separate from optional arguments in overload resolution
  and binding. Preserve evaluation order, writable destination and overlap
  checks, copy-out and reflection. For the example, bind `ray => cameraRay`; the
  [operator](#directional-argument-bindings) requires the destination.

Target tests compare the artifacts and reflection of initialized outputs with
those of equivalent body assignments. A GPU test compares early failure, success
and failure after a write with explicit Slang assignments.
[#4016](https://github.com/The-Ludus-Project/Ludus/issues/4016) adds the
[Editor display](code-editor.md#lusl-output-initializers), the actionable
missing-destination diagnostic, header refresh on edit, and the installed SDK
verification (`tests/sdk_consumer/verify_output_initializers.py`). Widespread
migration of existing renderer and SDK shaders remains outside #4016.

#### Directional argument bindings

**Designed in [#3998](https://github.com/The-Ludus-Project/Ludus/issues/3998) and
enforced by default since [#4001](https://github.com/The-Ludus-Project/Ludus/issues/4001).**
The [argument rules](../modules/tooling/shader-language.md#argument-rules) document
the diagnostics and the option that reads older sources.

If the selected signature has any `out` or `inout` parameter, **name every
supplied argument**, including inputs. Input-only calls keep their existing
rules, so expressions such as `length(positionWorld.xz)` stay short. This is
a language rule at every style setting.

The parameter name goes on the left and the caller's expression on the right.
Every binding operator contains `=`. Only the two that write back end in `>`.

| Declared direction | Binding | What the caller supplies |
| --- | --- | --- |
| `in` or omitted | `name = expression` | A value to read |
| `out` | `name => destination` | An assignable destination whose old value is unused |
| `inout` | `name <=> state` | An initialized, assignable value to read and write back |

**Parameter names.** In LUSL, drop direction prefixes from parameter names.
Keep the direction keyword in the declaration and use the same lowerCamelCase
style for all parameters. Write `out float32 areaWorld`,
`inout RayQueryContext queries` and `out bool isVisible`. Boolean names still
read as questions. The binding operator shows direction at the call site.
Inside the function, the Editor uses
[semantic highlighting](code-editor.md#lusl-parameter-highlighting)
to distinguish inputs, outputs and state updates.

This change is specific to LUSL. Keep the existing `out` and `inout` prefix
conventions in C, C++ and Slang. When a LUSL library is published as a Slang
module, the generator restores the prefix, so Slang callers, SDK imports and the
Editor's Shader API show the same names. Declarations in `extern slang` mirror
the published interface, so `MultiplyWide(a = left, b = right, outLow => low,
outHigh => high)` names `outLow` while its LUSL implementation declares `low`.

Consider a sensor footprint calculation. With marked arguments the reader had to
look up which pixel corner `extent` represents, and the failure path repeated
`inout` next to the caller's variable name.

```c
// Marked arguments, no longer accepted
if (TryComputeSensorFootprint(launch, float32x2(0), extent,
                              out sensorMinWorld, out sensorMaxWorld, out sensorAreaWorld) == false)
{
    FailSceneQuery(inout inoutQueries, SCENE_FAILURE_INVALID_ARGUMENT);
    return float32x3(0);
}
```

```c
// Directional bindings
if (TryComputeSensorFootprint(
        launch     = launch,
        lowerPixel = float32x2(0),
        upperPixel = extent,
        lowerWorld => sensorMinWorld,
        upperWorld => sensorMaxWorld,
        areaWorld  => sensorAreaWorld) == false)
{
    FailSceneQuery(
        queries <=> queries,
        reason   = SCENE_FAILURE_INVALID_ARGUMENT);
    return float32x3(0);
}
```

The success flag is still the return value. The formatter aligns the `=`
characters in multiline calls. A short call can stay on one line.

**Same-name completion.** Keep both sides of every named binding explicit
in source, even when the names match. The left side identifies the parameter
and the right side identifies the caller's variable. Either can be renamed
independently. The language has no shorthand for an omitted side.

For example, type `quer` at the start of an argument to `RejectKnifeSample`.
The Editor offers `queries <=> queries`. Accepting it replaces the
typed prefix with the full binding in one undoable edit.

```c
return RejectKnifeSample(
    queries <=> queries,
    reason   = SCENE_FAILURE_INVALID_ARGUMENT);
```

The LUSL language service matches an unbound parameter to a visible variable
with the same spelling and a compatible type. The declared direction selects
the operator, so the same feature offers `launch = launch` for an input and
`ray => ray` for an output. Apply the usual access, initialization and
alias checks. If the signature is ambiguous or the variable is unsuitable,
leave ordinary completion available without guessing a binding. Dismissing
the suggestion leaves the typed text intact.

**Binding and checking.** Recognize the operators only after an argument
label. Resolve overloads by names and types as today, then check direction.
For example, `TraceRadiance(scene, ray, radiance => radiance)` still has
positional inputs. Its repair is
`TraceRadiance(scene = scene, ray = ray, radiance => radiance)`.
The rule also rejects `radiance = out radiance` and a mismatched
operator. Preserve defaults, exactly-once evaluation in written order,
definite assignment and the checks on overlapping destinations.

**Scope.** Declarations keep `in`, `out` and `inout`. Copy-in and copy-out
semantics stay the same regardless of how the backend passes values. An input
can hold a handle to writable storage. For example, a call to
`DepositPower(words, index, power)` can still update a buffer through `words`.
The operators describe parameter direction alone.

Apply the rule to LUSL calls through `extern slang` as well. Slang source
keeps its own syntax.

**Built-in labels.** The `Interlocked` operations name their arguments
`destination`, `compare` (compare operations only), `value` and `original`.
The labels are part of the language. A form that returns the original value has
an output, so it names every argument; the form without one can stay
positional:

```c
InterlockedAdd(destination = counters[0], value = 1, original => ticket);
InterlockedAdd(counters[0], 1);
```

The destination takes `=`. It names shared storage that the operation updates
in place, so nothing is copied in or out and `<=>` would promise the wrong
semantics. Its [storage rules](../modules/tooling/shader-language.md#resources-and-bindings)
are unchanged.

**Migration.** A parameter rename changes the interface. Preview the declaration, its bound uses and
named labels together. For example, migrating `outAreaWorld = out sensorAreaWorld`
to `areaWorld => sensorAreaWorld` leaves the caller's variable intact.
Preserve expression order and comments. If a new name would collide, a
reference is ambiguous or callers cannot be updated safely, explain the
conflict and leave the affected rename unapplied. Never strip text from
unrelated identifiers such as `outgoingWorld`.

1. [Compiler and built-in signatures (#3999)](https://github.com/The-Ludus-Project/Ludus/issues/3999)
   implement and test both the migration path and the target rules. Done:
   `CheckOptions::Arguments` selects between them, and
   [`CollectParameterBindings`](../modules/tooling/shader-language.md#parameter-bindings)
   gives tools the resolved parameters and spans.
2. [Formatter, Editor and migration tools (#4000)](https://github.com/The-Ludus-Project/Ludus/issues/4000)
   provide parameter highlighting, same-name completion and a previewable,
   undoable migration. Done for the compatible and directional rules: see
   [parameter tokens](../modules/tooling/shader-language.md#parameter-tokens),
   [same-name bindings](../modules/tooling/shader-language.md#same-name-bindings) and the
   [argument migration](../modules/tooling/shader-language.md#argument-migration).
3. [Migration and enforcement (#4001)](https://github.com/The-Ludus-Project/Ludus/issues/4001)
   update generators, shipped shaders and author guidance together. Done: the
   directional rule is the default of `luslc`, graph builds and the Editor. A
   label that keeps a prefix its parameter dropped names that parameter, so
   `render-graph migrate-arguments` also upgrades projects copied before the SDK
   parameters were renamed
   ([upgrade steps](../development/render-graph-scene-shaders.md#migrate-calls-to-direction-operators)).

#### Const parameters

`const` marks an input parameter that the function body must not change, such
as a normal that a long shading function should not reuse as scratch space:

```c
float32x3 Shade(const float32x3 normalWorld, const in uniform uint32 mode);
```

`const` comes first, before the direction and `uniform`. It applies to `in`
parameters, written or implied, of functions, methods, interface method
requirements and templates. `const` with `out` or `inout` contradicts the
direction and is `direction-mismatch`. Its fix removes `const`; the message
also names the other repair, removing the direction to make a read-only input.

In the body, the parameter follows the [rules of a `const` local](#runtime-const-locals):
the parameter and its fields, elements and components are read-only. Reads and
value copies are allowed. Assignments, increments and decrements, mutating
method calls, and uses as `out` or `inout` arguments are `not-assignable`,
and the message spells the parameter's `const` declaration.

As with a top-level `const` on a C++ value parameter, `const` is not part of
the function's signature. Neither is the choice between writing `in` and
leaving it implied: callers see both as `in`.

- It does not distinguish overloads, so two functions that differ only in
  `const` are a redeclaration.
- A declaration and its definition match with or without it, and the
  definition's spelling governs the body.
- An implementation conforms to an interface requirement whether or not
  either side uses `const`.

The argument stays a runtime value: uniformity, coordinate-space and
definite-assignment analysis treat a `const` parameter as any other `in`
parameter. Lowering emits it as an ordinary `in` parameter, so the Slang is the
same with and without `const`. The checker records it as
`Symbol::IsConstParameter`. [Issue 3952](https://github.com/The-Ludus-Project/Ludus/issues/3952)
delivered it.

Struct values are built with designated initializers. Omitted members take their
declared default or zero, consistent with the zero rule. Positional brace
initialization is not available:

```c
SurfaceHit hit = { .PositionWorld = positionWorld, .NormalWorld = normalWorld };
```

Function attributes from an allowlist (for example `[noinline]`) pass through
to Slang with their existing target caveats.

### Interfaces, concepts and templates

LUSL uses a hybrid of nominal interfaces and structural concepts:

| | `interface` | `concept` |
| --- | --- | --- |
| Contains | Member functions, and constant members, a type must provide | A compile-time boolean over interface conformance, constants and other concepts |
| A type opts in | Explicitly (`struct X : Material`) or with `extension` | Never; the concept is evaluated |
| Declares callable members | Yes, and only interfaces do | No |
| Lowers to | A Slang `interface`, 1:1 | Nothing; the front end resolves overloads and specializes code |

```c
interface Material
{
    float32x3 Evaluate(in float32x3 normalWorld, in float32x3 viewWorld, in float32x3 lightWorld);
};

interface ClearcoatMaterial : Material
{
    float32x3 EvaluateClearcoat(in float32x3 normalWorld, in float32x3 viewWorld);
};

struct CarPaint : ClearcoatMaterial
{
    static const uint32 LOBE_COUNT = 3;
    // ...
};

extension FoundationGgx : Material { /* existing Slang type */ }

concept Opaque<T> = (T : Material) && (T::LOBE_COUNT == 1);
concept Layered<T> = (T : ClearcoatMaterial) && (T::LOBE_COUNT > 1);

static_assert(Layered<CarPaint> == true, "CarPaint must stay layered");

template <Material M>
float32x3 Shade(in M material, in SurfaceHit hit) { /* general path */ }

template <Layered M> // Layered implies Material, so this overload is more constrained and wins
float32x3 Shade(in M material, in SurfaceHit hit) { /* layered path */ }

template <Material M>
float32x3 ShadeWithFog(in M material, in SurfaceHit hit, in FogParameters fog)
{
    float32x3 color = Shade(material = material, hit = hit);
    if constexpr (Opaque<M> == true)
    {
        color = ApplyFog(color = color, fog = fog);
    }
    return color;
}
```

- **Conformance checks member signatures only.** Value conditions such as
  `LOBE_COUNT > 1` live only in concepts.
- **Template forms:** `template <Concept T>` and
  `template <typename T> requires expression`. Constant integral template
  parameters (`template <uint32 COUNT>`) can size arrays.
- **Overload choice** follows C++20 ordering by constraints over normalized
  atomic constraints. If neither candidate's constraints cover the other's, the
  call is an ambiguity error; the compiler never picks silently.
- **`if constexpr`** checks the syntax of the discarded branch but does not
  type-check or instantiate it.
- **Lowering:**
  - A template constrained only by interfaces, with no value constraint or
    `if constexpr`, lowers to a Slang generic.
  - Otherwise the front end emits one specialized copy per concrete type that
    reaches it, with deterministic names derived from the declaration and type
    names.
- **Specializations are configurations.**
  - The concrete types are closed by the package: material implementations are
    listed in the package closure, as the render graph's
    [compilation choices](render-graph-authoring.md#author-owned-compilation-choices)
    already require.
  - Every specialization counts toward that budget and appears in the build
    report.
  - LUSL never creates a configuration the author did not list.
- **Runtime dispatch** (a `dynamic Material` parameter) stays deferred, and
  `dynamic` stays reserved. The L4e evaluation of Slang dynamic dispatch, with
  the pinned Slang 2026.1.2, found:
  - **It compiles on every portable target.** A non-generic function taking an
    `[anyValueSize(N)]` interface, with objects from `createDynamicObject`,
    compiles for SPIR-V, WGSL, Metal and HLSL. It lowers to a `switch` over a
    type id that calls each conforming type's methods.
  - **It needs a closed, numbered type list.** Slang rejects the program
    ("No type conformances are found") unless each implementation is linked as
    a type conformance, such as `-conformance Plastic:IMaterial=0`, whose
    sequential id is the runtime type id. That is the same closed set the
    package closure already lists for specialization.
  - **Payloads are bounded and untyped.** Each object travels as `anyValueSize`
    bytes, so a material's fields would cross the buffer boundary without the
    render graph's schema checks.
  - **The cost is a branch per call.** Specialization (L2) compiles the same
    closed set to one direct call per configuration, with no runtime type id.

  `dynamic` therefore earns its place only when a renderer feature must choose
  materials per pixel or per hit among more types than its configurations can
  enumerate. Three prerequisites come first:
  1. type-conformance lists in `ShaderCompiler` requests, derived from the
     package closure;
  2. payload layouts generated from the schema;
  3. GPU parity tests per target.

### Entry points and authored functions

- **Authored functions first.** The first use is the function a render-graph
  pipeline names (raygen, closest-hit, miss and compute callbacks). The
  generated wrappers call it as they call Slang functions today.
- **Compute entry points** take attributes with named constants:
  `[stage(compute), threads(TILE_WIDTH, TILE_HEIGHT, 1)]`. System values are
  parameter semantics, for example
  `in uint32x3 dispatchThread : DispatchThreadId`.
- **Vertex and fragment entry points** (L3) take `[stage(vertex)]` and
  `[stage(fragment)]`. Their interfaces are laid out by rule, never by
  hand-written locations:
  - **Vertex inputs** are the `in` parameters of a vertex entry point: numeric
    scalars and vectors, or structs of them. They take locations from 0 in
    declaration order, struct fields flattened in field order. `VertexIndex`
    and `InstanceIndex` parameter semantics are system values and take no
    location.
  - **The stage interface** is the struct a vertex entry point returns and a
    fragment entry point reads. Exactly one field is `float32x4 name :
    ClipPosition`. The other fields take locations from 0 in field order;
    integer fields are interpolated flat automatically. In one module, every
    fragment entry point reads the struct the vertex entry points return.
  - **Fragment outputs**: a scalar or vector return is color target 0; a struct
    return writes targets from 0 in field order, plus at most one `float32
    name : Depth` field. `void` writes no color. A `bool` parameter with
    `: FrontFacing` is a system value.
  - A struct has one role: vertex input, stage interface or fragment output.
  - Each layout is checked against the portable limits: 16 vertex attributes,
    16 inter-stage variables (varyings, plus one for `: FrontFacing` in a
    fragment entry point) and 4 color targets. A module that passes LUSL can
    create its pipeline on every portable target; the limits table is in
    [the LUSL guide](../modules/tooling/shader-language.md#limits).
- **Ray tracing** uses the shared scene shader API (`TraceClosest`,
  `TestVisibility`, ...) through its LUSL declarations. Native ray queries keep
  their existing out-of-line requirements on Metal.

### Uniformity

Implicit-derivative operations (`Texture2D.Sample`, `ddx`, `ddy`) compare values
across neighboring invocations. They are defined only in **uniform control
flow**, where every invocation of the group takes the same path. WGSL rejects
them anywhere else, and the other targets give undefined results. LUSL checks
the rule itself (L4c), so the error names a LUSL line rather than a line of
generated WGSL.

- **Varying values** differ between invocations. These are varying:
  - entry-point inputs, except the compute `GroupId`;
  - reads of `RWTexture2D`, `RWStructuredBuffer` and `groupshared` memory,
    including the original values atomics return, but not resource sizes;
  - mutable globals;
  - the parameters of ordinary functions, unless they are declared `uniform`;
  - the fields of a method's own struct;
  - any value computed from a varying value;
  - a variable assigned a varying value, or assigned in more divergent control
    flow than its declaration's, anywhere in its function.

  Constants, literals, `ConstantBuffer` fields, `extern slang` uniforms, reads
  of read-only resources at uniform coordinates, and `uniform` parameters are
  uniform.
- **Non-uniform control flow** starts where an `if`, `switch`, loop, `?:`, `&&`
  or `||` decides on a varying value. It continues for the rest of the function
  after a `return` in non-uniform flow, and for a whole loop or `switch` body
  after a `break` or `continue` in non-uniform flow. Control flow reconverges
  after the statement. `discard` demotes the invocation to a helper, as in
  WGSL, so derivatives after it stay defined.
- **Functions carry the requirement.** A function that performs a derivative
  operation, or calls one that does, needs uniform control flow at each of its
  call sites. The compiler infers this from the bodies; recursion is already
  rejected, so the inference is finite.
- **`uniform` parameters** make the contract explicit. `in uniform T name` (or
  `uniform T name`) declares that every invocation passes the same value. In
  the body the parameter is uniform, so the function can branch on it and still
  sample. At each call the argument must be uniform. `uniform` applies only to
  `in` parameters of ordinary functions; entry-point inputs have fixed
  uniformity. Lowering erases the qualifier, because Slang's own `uniform`
  means a constant-buffer parameter.
- **Errors name the cause and the repair.** A derivative operation, or a call
  to a function that needs uniform control flow, in non-uniform flow names the
  deciding condition's line and the varying value it reads. It proposes moving
  the operation before the branch, or `SampleLevel` with an explicit level.
  A varying argument to a `uniform` parameter names the value it reads. It
  proposes passing a uniform value or removing `uniform` from the parameter.
- **The analysis is conservative.** It tracks each variable once per function,
  not per path, so a variable that ever holds a varying value is varying
  everywhere in its function. It follows calls of LUSL functions and of
  specializations. A call through an interface requirement inside a Slang
  generic is not followed, because the implementation is chosen later; the
  target compiler still validates those calls.

### Resources and bindings

- **Render-graph programs receive their bindings.** The graph build generates
  binding, schema and entry wrappers; LUSL code reads them through generated
  `extern slang` declarations (`graph_schemas.luslh`, `ray_shader.luslh`).
- **Standalone shaders declare resources and the compiler binds them (L3).**
  The resource types are `Texture2D<T>`, `RWTexture2D<T>`, `SamplerState`,
  `ConstantBuffer<S>`, `StructuredBuffer<T>` and `RWStructuredBuffer<T>`.
  A top-level variable of one of these types, without `static`, `const`,
  `groupshared` or an initializer, is a binding:

  ```c
  Texture2D<float32x4> image;    // slot 0
  SamplerState imageSampler;     // slot 1
  ```

  - **Slots are assigned, never written.** One counter numbers the module's
    bindings from 0 in declaration order, after includes are expanded, across
    all resource kinds. That matches the RHI's single group-zero slot space,
    and the emitted bindings are in ascending slot order, which Metal's
    declaration-order numbering needs. Lowering writes each slot through the
    RHI boundary's annotations: `[[vk::binding(n, 0)]]` and the HLSL
    `register` of the same number.
  - **The slot table is an output.** The compiler reports each binding's name,
    kind and slot, and each vertex input's location. Host code uses the
    generated constants, never a literal. Adding or reordering a declaration
    renumbers later slots, which changes the shader's build identity like any
    other edit.
  - **Resources are handles, not values.** They can be read through their
    operations and passed as `in` arguments. They cannot be locals, fields,
    array elements, return values, `out`/`inout` arguments, assigned or
    zeroed.
  - **No manual slots and no bindless.** An explicit-slot escape hatch is added
    only when an interop case needs it; existing fixed Slang layouts stay
    behind `extern slang`. Binding arrays wait for the RHI.
- **The schema stays authoritative.** Generated schemas remain the single source
  of host/shader layout. LUSL does not become a second schema owner. The schema
  generator gains a LUSL declaration output instead.

### Slang interoperability

Ludus Slang code shares definitions with `#include`. A LUSL file cannot parse
Slang text, so Slang declarations reach LUSL through `extern slang` blocks in
`.luslh` files:

```c
// foundation_math.luslh, installed beside math.slang
extern slang "math.slang"
{
    static const float32 PI;
    float32 ComputeLuminance(in float32x3 linearRgb);
};
```

- **Lowering:** the emitter writes `#include "math.slang"` into the generated
  Slang and calls the declarations by their unchanged names.
- **Checking:** the Slang compile of the emitted module verifies each
  declaration. A mismatch is a Slang diagnostic mapped back to the `extern`
  line.
- **SDK declarations:**
  - L1 ships hand-written `.luslh` files for the shared scene API and
    FoundationMath. A test calls every declaration on every target.
  - L3 generates them deterministically from Slang reflection: templates name
    the declarations, the shader-worker build's Slang reflection spells them,
    and a test rejects a checked-in header that differs from its generation.
- **Slang can use LUSL too.** A `.slang` file can include the generated Slang
  of a LUSL module. Public LUSL declarations, overloads included, keep their
  names; only specializations and generated helpers get derived names.

### Defined behavior

Targets disagree on several operations. LUSL defines each one once:

| Case | Constant expression | Runtime |
| --- | --- | --- |
| Unsigned overflow | Wraps | Wraps |
| Signed overflow | Error | Two's-complement wrap on every target ([below](#signed-overflow)) |
| Integer division or modulo by zero | Error | Unspecified value; the emitted code never traps |
| Shift count at or above the bit width | Error | Count masked to `width - 1` by the emitter |
| Local or `groupshared` array index out of range | Error | Development builds clamp and latch a failure ([below](#development-bounds-checks)); release builds give an unspecified value |
| NaN and infinity | No literals or sentinel constants | Test finiteness through bit-inspection functions; Metal compiles render stages with fast math |
| Float to integer out of range | Error | Unspecified value |
| Two writable arguments alias | Compile error | — |
| Read before definite assignment | Compile error, unless declared `= void` | — |

#### Signed overflow

Signed `+`, `-` and `*` wrap on every target, as unsigned arithmetic does:
`INT32_MAX + 1` is `INT32_MIN`.

- **Most targets need nothing extra.** SPIR-V, HLSL/DXIL and WGSL already
  define signed arithmetic as wrapping, so the emitter writes the operation
  directly.
- **Metal needs a rewrite.** The Metal Shading Language is based on C++, where
  signed overflow is undefined behavior and the compiler may assume it never
  happens.
  - For the Metal target only, the emitter writes the operation through
    unsigned arithmetic and converts back: `int32(uint32(a) + uint32(b))`.
  - GPUs use the same instruction for signed and unsigned addition, so this is
    expected to cost nothing, while the emitted Metal source gets longer.
- **L1 measures one risk.** The only expected loss is loop optimizations that
  rely on signed counters never overflowing. L1 compares Metal code generation
  and timing for loops with signed counters before and after the rewrite.
  - If the cost is measurable, the design records an explicit exemption, such
    as loop counters, with the measurement.
  - The language rule itself stays "wraps".

#### Development bounds checks

- **Constant indices** into fixed-size local and `groupshared` arrays are
  checked at compile time in every build: `weights[LOBE_COUNT]` on a
  `LOBE_COUNT`-element array is an error.
- **Runtime indices in development builds:**
  - **Check:** the emitter adds a comparison before each such access.
  - **On failure:**
    - the index is clamped, so the access stays inside the array;
    - a per-invocation failure flag is set, with a failure code identifying the
      access.
  - **No signature changes.** The flag is a private per-thread global, so
    function signatures and Slang interoperability are unchanged.
  - **Reporting:** the generated render-graph wrapper combines the flag with the
    existing invocation failure latch of the
    [shared scene shader contract](shared-scene-shader-contract.md#public-shader-operations).
    The invocation shows the error color, and the failure code maps back
    through the source map to the LUSL line.
  - **Opting out:** a development build can turn the checks off. This helps
    when a bug depends on the generated code and the extra comparisons hide it.
- **Release builds emit no checks.** Development and release are already
  separate build keys, so checked and unchecked artifacts never mix.
- **Costs:** development shaders run slower, with an extra comparison and a few
  extra registers per checked access.
- **Buffers are out of scope.** Buffer resources (`StructuredBuffer` and
  similar) are not checked: the graphics APIs define their out-of-range
  behavior, and their sizes are known only at run time.

## Tooling

The [shader formatting proposal](shader-formatting.md) extends the current
whitespace contract with a shared style resolver, measured line wrapping
and a separately validated comment pass. See the
[current formatting limits](../modules/tooling/shader-language.md#formatting)
before relying on proposed behavior.

- **Formatter:** `luslc format` formats in the repository's style.
  - It works on tokens and comments before preprocessing, like clang-format, so
    macros, conditional groups and comments survive. A formatter driven by the
    syntax tree could not keep them.
  - It changes only whitespace.
  - `scripts/check --format` and `source_policy.py` cover `.lusl` and `.luslh`.
    Checks the compiler enforces are not repeated lexically.
- **Naming and bare `bool` operands** are [style rules](#style-rules), checked
  by the compiler.
- **Diagnostics are structured.** Each carries file, line, column, stable code
  (`LUSL0001`), message and, where safe, a fix. Examples: `!x` offers
  `x == false`; an implicit conversion offers the explicit constructor; a read
  before assignment offers `= 0`. They feed the render graph's mapped
  diagnostics and the editor's quick fixes.
- **Debugging:** the emitted Slang carries `#line` directives, so Slang
  diagnostics, debug information and frame-debugger source views point at LUSL
  lines. Each target's debug view is qualified separately (L4e):
  - SPIR-V (with and without ray queries) and Metal are qualified;
  - WGSL has no line information to qualify;
  - DXIL waits for Windows evidence.

  The [module guide](../modules/tooling/shader-language.md#debug-views)
  records the evidence.
- **Editor:**
  - a language registry record for `.lusl` and `.luslh`;
  - a Ludus-owned tree-sitter grammar under the
    [ADR 0026](../decisions/0026-tree-sitter-syntax-dependency.md#amendment-the-lusl-grammar)
    recipe and pinning rules, whose keywords a test keeps equal to the
    compiler's;
  - a language-server mode of the same library in L4.

### Visibility origin warning

Status: the warning (#3938), signature help (#3940) and the quick fix under
[Edits and feedback](#edits-and-feedback) (#3939) are implemented.

After `LoadVisibilitySurface` returns `SceneQuery::Surface`, these calls
select different overloads. In the single-slit experiment the first ray
could hit the sensor itself. The second uses the triangle's error bound
through `SpawnSurfaceRay` and removed the shadow acne.

```c
TestVisibility(scene = scene, queries <=> queries,
               originWorld = hit.PositionWorld, light = incidentLightSample);
TestVisibility(scene = scene, queries <=> queries,
               receiver = hit, light = incidentLightSample);
```

`LUSL0561` (`surface-visibility-origin`) is a semantic **warning**.
It underlines `hit.PositionWorld` and explains “Starting visibility at the raw
surface position can hit the same triangle. Pass the surface hit as
`receiver` to offset the ray, or keep an explicit origin if intended.”
The checker can prove the argument's origin. It cannot predict a runtime
intersection or certify the validity of a hit. Keep the call legal in
every style mode, including strict. Preserve success, generated code,
reflection and render publication when there are only warnings.

#### When to warn

1. Identify the engine declarations once per snapshot. Associate the
   staged or installed scene header with its SDK declaration identities
   at include resolution, for example by matching its generated content
   digest in the engine include set. Pass that information through the
   source snapshot to `ShaderLanguage` without linking the renderer.
   A path-less `extern slang` block, basename or spelling alone is
   insufficient. If the SDK identity is unknown, stay silent.
2. After successful overload resolution, use the binding from written
   argument to formal parameter. Require the engine `TestVisibility`
   overload with `float32x3 originWorld` and either `IncidentLightSample`
   or legacy `LightSample`. This covers positional, mixed and reordered
   named calls. Skip incomplete, ambiguous and erroneous calls.
3. Require a direct read of the canonical `SurfaceHit.PositionWorld`
   field from an intact hit. Strip parentheses and resolve type aliases.
   Track the declaration and its current value within the function.
   Seed from engine hit producers (`LoadVisibilitySurface`, `TraceClosest`,
   `LoadPrimaryHitSurface`, `GetSurfaceHit`) and engine callback parameters
   guaranteed to carry a surface hit. An arbitrary helper parameter's
   type alone supplies no such guarantee. Propagate whole-hit copies.
   Kill the fact on partial writes, unknown assignments or writable
   escapes, including `out` and `inout` calls other than recognized
   producers. Keep it at joins only if all incoming paths agree. Treat
   loop-carried uncertainty as unknown. A constructed or edited hit may
   already contain an offset.

Stop at the member read in this first version. A vector local, even one
copied from a hit, an arithmetic offset, cast, swizzle, helper result,
volume sample, edge point or unrelated `PositionWorld` stays silent.
Leave `SampleLight`, `TestVisibilityExcludingTriangles`, user overloads
and the typed receiver calls alone. Never infer the rule from vector
type, variable name or textual matching.

#### How the checker applies it

- **SDK identity.** The preprocessor records, per snapshot file, whether its
  text is byte for byte the renderer's public `scene_shader.luslh`
  (`PreprocessResult::SdkHeaders`). It compares the SHA-256 of a file of the
  exact size with a digest CMake takes from the checked-in header when it
  configures `Ludus::ShaderLanguage`, so the front end links neither Renderer
  nor Content. Source, staged and installed copies match; an edited project
  copy, a lookalike or a header of another engine version does not, and the
  warning stays silent. Regenerating the header reconfigures the build.
- **Declarations.** Only functions, structs and fields declared in that file
  count: the four `TestVisibility` origin overloads, `SurfaceHit` and its
  `PositionWorld`. Aliases resolve to their canonical type.
- **Seeds.** `TraceClosest`, `TraceClosestExcludingTriangles`,
  `LoadVisibilitySurface`, `LoadPrimaryHitSurface` and `TryGetSurfaceHit`
  produce a hit through their `out` argument and `GetSurfaceHit` through its
  value. A closest-hit callback's hit counts when the function has the exact
  callback contract (`in SceneContext`, `in SurfaceHit`,
  `inout RayQueryContext`, `inout` payload struct, `void`) and the module never
  calls it; a called function is a helper whose hit may be edited.
- **Flow.** A forward must-analysis per function body tracks up to 256 hit
  locals and parameters. Joins intersect, a conditional operand (`?:`, the
  right side of `&&`/`||`) only invalidates, and a loop or `switch`
  invalidates, at its entry, every hit it writes anywhere, so no fixed point is
  needed. Arguments are evaluated before the call is checked, so an argument
  that writes the hit silences it.
- **Bounds.** The pass runs last, only when the flow rules found no error, and
  visits each statement once per specialization. Reports coalesce per authored
  token. At most 64 warnings are retained, and 64 diagnostic slots stay free
  for later stages, so errors after the warning still show; further findings
  are counted as dropped. `Diagnostic::SpanBytes` carries the underlined
  `hit.PositionWorld`, which the language server converts to its range.

#### Edits and feedback

Offer **Use surface hit as visibility receiver** only for a stable local
or parameter read whose replacement uniquely binds the engine surface
overload with the same light type and unchanged other bindings. For
`originWorld = hit.PositionWorld`, delete the member suffix and replace just
the label with `receiver`. A positional argument of an older source has no label
to replace. Use one bounded `DiagnosticFix` with
nonoverlapping byte edits. Preserve parentheses, whitespace outside the
edits, comments, order and writable marks. Withhold the fix if it would
remove a comment, change evaluation, span expansions
or files, touch generated or read-only text, or exceed edit limits.
Keep a proven warning even where no safe edit exists.

Implemented:

- **Proof.** The checker binds the call again with the hit in place of its
  `PositionWorld`, using the binder that resolves every call, against all
  functions of that name. It offers the fix only when exactly one candidate
  accepts the arguments and that candidate is the SDK header's surface overload
  for the same light type. A project overload that would also accept the call
  withdraws the fix.
- **Withheld, with the warning kept.** Any token of the call comes from a macro
  or a configuration value; the call is in an included file; a preprocessor line
  stands inside the call; a comment stands between the `.` and `PositionWorld`;
  a macro named `receiver` would rewrite the new label; or the call is in the
  body of a specialized template, whose instances may bind differently.
- **Side effects.** The edit reorders no argument, so other arguments keep their
  evaluation. An argument that writes the hit already silences the warning.
- **Confirmation.** The language server marks the edit with an LSP
  `ChangeAnnotation` whose `needsConfirmation` is set, because the ray's origin
  changes. The Editor then shows its change preview, with **Cancel** as the
  default, before it touches the draft. The server withholds the
  fix from a client that does not support versioned document edits. A client
  without change annotations gets the versioned edit with no annotation.
- **Stale answers.** The server rechecks headers on disk before it offers the
  fix. The Editor drops a reply for an older draft, and an accepted preview
  changes nothing when the draft, another file of the package or the
  configuration changed while it was open.

Use the same diagnostic through `luslc check`, lowering, shader worker,
language server and Editor. Test identical code, severity and authored
location after source mapping, including headers. Coalesce repeated
reports for one range and configuration. Convert bytes to UTF-16 for
the [language server](../modules/tooling/shader-language.md#language-server).
Return a preferred versioned `quickfix` only for the current synchronized
document. Withhold it for clients unable to check the document version.
Reject stale text, include snapshots and configuration changes.
Show the change before applying it in the Editor with explicit confirmation
and Cancel by default. One undo restores both tokens. Recheck the draft
after apply, undo and redo, clearing or restoring the warning in the
editor and Error List without a save.

Add `textDocument/signatureHelp` to `luslc lsp` and reuse the Editor's
signature display. Derive candidates from the loaded declarations. Map
the active argument by name or position, including nested calls. Show
viable alternatives during incomplete input and highlight the resolved
one when known. Explain surface offset, exact point origins and, [checked edge receivers](shared-scene-shader-contract.md#edge-visibility-for-diffraction).
Keep deliberate point calls easy to discover.
Implemented: the explanation is the SDK header's own `///` comment on
`TestVisibility`, so a project declaration of the same name shows only its
own comment; see [signature help](../modules/tooling/shader-language.md#signature-help).

Reuse existing binding and flow facts. Bound work by visited syntax and
live locals, with no per-call file reads, full rechecks or downstream
shader builds. Compare cold checks and repeated edit latency on the same
large graph before and after, recording median, p95, memory and diagnostic
truncation. Exercise many calls at the diagnostic limit and verify real
errors remain visible.

### Style rules

The checker separates style rules from language errors. The
[visibility advisory](#visibility-origin-warning) is independent of both categories.

- **Style rules:**
  - **Current naming**, from the engine's Slang naming rules:
    - PascalCase types, functions and struct members;
    - lowerCamelCase parameters and locals;
    - writable parameters without an `out` or `inout` prefix, because the
      declaration and the [binding operator](#directional-argument-bindings)
      state the direction;
    - UPPER_CASE constants;
    - boolean names that read as questions (`isVisible`, `hasHit`).
  - **[Bare `bool` operands](#conversions-and-literals).**
- **Language errors** include violations of these rules:
  - no unary `!`;
  - no implicit conversions;
  - named arguments with direction operators, and the aliasing check;
  - definite assignment;
  - one declarator per declaration;
  - named array sizes.

  They are always errors, everywhere.

Style rules follow a style setting:

| Setting | Effect | Where it applies |
| --- | --- | --- |
| `strict` | Style findings are errors | Always in the engine repository; the default for game projects |
| `warn` | Style findings are warnings | Game projects that choose it |
| `off` | Style findings are not reported | Game projects that choose it |

- **The setting is project-wide.** It lives in the game project's
  configuration and reaches the compiler as `CheckOptions::Style`; L1e defines
  the configuration key.
- **No per-file switch.** Code borrowed from another engine or library
  normally stays in Slang or GLSL. It reaches LUSL through
  [`extern slang`](#slang-interoperability) instead of being relaxed in place.
- **Typical relaxed projects:**
  - teams porting shaders that use Unreal-style or `snake_case` names, or `g_`
    globals;
  - studios with an existing convention, such as camelCase functions or
    booleans without question prefixes.

## Determinism and build identity

A LUSL interface or template describes valid shader code. The
[graph shader extension contract](render-graph-authoring.md#typed-shader-extension-points-proposed)
owns which concrete implementations and technique tuples a package can select.
Translation-unit specialization limits and package artifact/recipe limits
measure different work; a generic that lowers once can still be linked into
several target programs. Editing ordinary parameter values does not select a
new type or technique.

- **Byte-identical output.** The same snapshot, configuration values and
  compiler version produce the same Slang and source map, on every host.
- **Stable derived names.** Specialization and helper names come from
  declaration and first-use order and type names, never from addresses or
  hash-map order.
- **Build key additions.** The render-graph build key gains the LUSL compiler
  version, the hash of the emitted Slang, and the configuration macros each
  file read. Moving a node or editing runtime values still rebuilds nothing.

## Testing

| Kind | Evidence |
| --- | --- |
| Golden | LUSL source to emitted Slang text, per language feature |
| Diagnostics | One failing source per rule, with expected code, position and fix |
| Targets | Emitted Slang compiled through `ShaderCompiler` for `Spirv`, `SpirvRayQuery`, `Wgsl` and `Metal`, validated by spirv-val and the WGSL validator; DXIL in Windows CI |
| Differential | A ported built-in render-graph shader produces the same pixel hashes as its Slang original |
| Zero rule | GPU readback proves zeroed locals, arrays, structs and cleared `groupshared` memory |
| Signed overflow | GPU readback proves wrapping on every target, including Metal; L1 records the Metal loop code-generation and timing comparison |
| Bounds checks | A development build clamps an out-of-range index and shows the error color with the mapped LUSL line; the release build of the same source contains no checks |
| Style setting | The same sources under `strict`, `warn` and `off` give errors, warnings and no findings, while language-rule errors stay identical |
| Determinism | Two compilations, on two hosts, compare byte for byte |
| Robustness | Bounded fuzzing of the preprocessor and parser under ASan/UBSan: no crash, bounded diagnostics |

## Migrating the repository's shaders (L5)

Status: proposed, November 17, 2026. The author asked to migrate every Slang
source in Ludus and in the Sample project to LUSL. L1–L4 proved the language on
selected ports; they did not make every existing shader expressible. L5 closes
the gaps first, then migrates in waves, each with its own evidence.

### Inventory

Counted on `develop` 7c3c2fac2 and Sample 066e06f. A file is blocked when it
uses a construct LUSL lacks, or includes a blocked file.

| Scope | Slang files | Lines | Uses a gap | Blocked, with includes |
| --- | --- | --- | --- | --- |
| Ludus | 495 | 41,839 | 66 | 158 |
| Sample (tracked) | 81 | 12,611 | 10 | 33 |

Ludus's files are mostly in the renderer (291: 195 render-graph template
files, 71 recipe shaders, 25 tests) and the SDK consumer tests (169). Sample's
are its `graphs/Main` programs, most of them instances of engine templates.

### What stays Slang

- The lowering target: generated `.lusl.slang` modules.
- The RHI interface vocabulary that lowering writes against
  (`modules/graphics/rhi/shaders`), and RHI tests of Slang input.
- Slang originals kept as differential oracles, such as the Slang sources of
  the renderer recipes ported in wave 2, whose pixels GPU tests compare with
  the LUSL recipes'.
- Tests of Slang interoperability and `extern slang`, and the legacy-format
  fixtures in `scripts/python/fixtures`.
- Game projects' own sources: Slang remains an accepted source language, and
  the installed SDK keeps a Slang-callable surface for every shared library.

L5 records the retained files in one list under `config/`, each with its reason.

**The migrated-scope gate.** `config/lusl_migration.json` lists the
directories whose shaders are LUSL (`migrated`) and the Slang files or
directories the repository keeps (`retained`), each with its reason. The
changed-source gate (`scripts/python/source_policy.py`, through
`lusl_migration.py`) reads the whole tree. It rejects every `.slang` or
`.slangh` file under a migrated directory that the retained list does not name,
however the file arrived: added, renamed or copied. It also rejects a stale
entry, a retained path that is not Slang, a duplicate and a reason too short to
say why the file stays. A wave adds the directories it ports to `migrated` in
the change that deletes their Slang originals.

### L5a: language and library gaps

| Gap | Ludus files | Sample files | Proposed form |
| --- | --- | --- | --- |
| `GetDimensions` on textures and buffers | 35 | 10 | Methods returning `uint32x2`/`uint32` by value, not `out` parameters |
| Atomics on `RWStructuredBuffer` elements and `groupshared` | 4 | 0 | `InterlockedAdd`, `InterlockedCompareExchange` and the rest of the set, with `out` original values marked at the call |
| Explicit group barriers | 4 | 0 | A barrier statement that the uniformity rules require in uniform control flow |
| Texture kinds and operations: 3D, cube, arrays, `SampleCmp`, `Gather` | 5 | 0 | Resource types and methods in the binding model |
| Binding arrays | 2 | 0 | Bounded resource arrays with a named size |
| Manual slots (`vk::binding`, `register`) | 26 | 0 | Host code binds by the generated `<NAME>_slots.h` constants; manual slots only for an RHI-fixed layout, recorded with its reason |
| Intrinsics: `select`, `sign`, `fma`, `tanh`, `faceforward`, `determinant`, `refract`, `clip` | 17 | 2 | Intrinsic table entries; `fwidth` becomes `abs(ddx) + abs(ddy)`, which the pinned Slang accepts on Metal |
| Float classification: `isfinite`, `isnan`, `isinf` | 80 | 29 | No new intrinsics: Metal compiles render stages with fast math, which can fold them. Ports call FoundationMath's `IsFiniteBits` |

**Status of L5a resource queries, atomics and barriers:** implemented
([issue 1729](https://github.com/The-Ludus-Project/Ludus/issues/1729)). `GetDimensions()`
returns sizes by value, `Interlocked` operations lower to `Atomic<T>` storage (Slang's
`Interlocked` functions for `extern slang` storage), and `barrier groupshared;` and
`barrier all;` must be in uniform control flow of a compute stage. Two gaps of the pinned Slang
remain: buffer lengths have no direct Metal spelling, and `extern slang` atomics have no WGSL
spelling; both programs compile through ray-query SPIR-V as their Slang originals do. See the
[module guide](../modules/tooling/shader-language.md#resources-and-bindings).

**L5a textures, arrays and intrinsics.** The
[module guide](../modules/tooling/shader-language.md#resources-and-bindings)
defines coordinate widths, sampler types, and slot allocation for the new
texture shapes and named binding arrays. Fixed arrays use constant descriptor
indices and the native binding-array profile. The Metal readback fixture
compares LUSL and Slang with the same textures and checks the result against the
authored texels and depth comparisons.

Generic structs (`LUSL0304`) and `dynamic` dispatch are not needed by any
current file and stay deferred. Tracked in issues [1729](https://github.com/The-Ludus-Project/Ludus/issues/1729) (resource queries,
atomics, barriers) and [1730](https://github.com/The-Ludus-Project/Ludus/issues/1730) (texture kinds, binding arrays, intrinsics).

### L5b: shared libraries and build paths

- **Includes outside the source directory.** Standalone LUSL accepts the
  renderer's shared include roots (FoundationMath, FoundationGeometry,
  SceneFormat, RenderGraphFormat, RHI and renderer headers).
- **Host/shader layout headers.** The LUSL headers for GPU preview, reference
  rendering, the scene shader interface and point search derive their macros
  from the corresponding C++ owners. The same qualification recipe builds in
  the source tree and installed SDK. See the
  [standalone shader workflow](../modules/tooling/shader-language.md#resources-and-bindings)
  for regeneration.
- **Ownership of shared libraries.** Use LUSL for new shaders. A shared
  library has one implementation in a `.lusl` translation unit. Existing Slang
  callers and the Editor still need its generated module at the original
  include path. See [Changing a shared helper](#changing-a-shared-helper).
- **Editor authoring.** Shader creation writes `<name>.lusl` (or `.slang`) in a chosen package folder, and
  render-graph templates instantiate LUSL files. New programs default to
  `.lusl`, with Slang still selectable, so the Editor does not keep making
  Slang after its templates migrate.
- **Configuration values for render-graph programs** are authored on LUSL
  program records. The [module guide](../modules/tooling/shader-language.md#render-graph-programs)
  describes the fields and stage cache behavior.

Tracked in issues [1731](https://github.com/The-Ludus-Project/Ludus/issues/1731) (include roots and layout headers), [1732](https://github.com/The-Ludus-Project/Ludus/issues/1732)
(Editor authoring) and [1733](https://github.com/The-Ludus-Project/Ludus/issues/1733) (configuration values).

#### Changing a shared helper

To change the carry calculation in `MultiplyWide`, edit
[FoundationMath's math.lusl](../../modules/foundation/math/shaders/math.lusl).
Keep the public low-word and high-word order. Regenerate
[math.slang](../../modules/foundation/math/shaders/math.slang) with
`cmake --build out/build/<preset> --target ludus_generate_shared_shaders`.
Commit the owner and output together. The
[generator](../../cmake/shaders/generate_shared_shaders.py) compiles every
configuration named for the module and gives compiler-private helpers distinct
names. `ludus_shared_shader_modules` rebuilds the outputs in scratch and checks
their bytes.

L3c took declarations from the Slang implementation. That would make a build
product responsible for defining the public LUSL API. Wave 5 retires the old
`math.luslh` and its reflection template. LUSL authors now include the explicit
[foundation_math.luslh imports](../../modules/foundation/math/shaders/foundation_math.luslh).
[Import checks](../../tools/lusl-declarations/check_public_imports.py) still
compare the selected signatures and layout values with compiler reflection.
When an input already takes an output's unprefixed name, record the published
name in the generator's `PUBLISHED_PARAMETERS`.
The [SDK install rule](../../modules/foundation/math/CMakeLists.txt) must keep
shipping `math.slang`. A Slang game can compile without the Ludus checkout
and without running the library generator.

Run the [relocated SDK check](../../tests/sdk_consumer/composite_recipe/verify_shared_stages.py)
with the arguments in [the macOS check plan](../../scripts/ci/macos_native.py)
(`composite-recipe-sdk`). It inspects the install and both stage dependency
files, compares the [Slang caller](../../tests/sdk_consumer/composite_recipe/shared_stages.slang)
with the [LUSL caller](../../tests/sdk_consumer/composite_recipe/shared_stages.lusl)
and the existing composite image. Both callers include the same
[game helper](../../tests/sdk_consumer/composite_recipe/game_product.luslh).
The fixture edits the helper and the owner in isolation. Red checks the vertex
result and green the fragment result. If the carry expression changes, update
the fixture's owner edit to keep the one-unit high-word change.
The [random parity consumer](../../tests/sdk_consumer/random_parity.cpp)
also compares both product words against host arithmetic with the operands
reversed in Slang. Keep the full Slang corpus when changing the paired cases.

### L5c: qualification before bulk migration

- Vulkan device execution of the ray-storage GPU and SDK fixture
  ([issue 2997](https://github.com/The-Ludus-Project/Ludus/issues/2997)). Metal
  execution is qualified ([issue 1385](https://github.com/The-Ludus-Project/Ludus/issues/1385)).
- Development bounds-check failures reported through the render graph.
- The Metal loop code-generation and timing measurement for signed-overflow
  lowering, on a migrated hot kernel.
- Out-of-line native ray queries: lowering keeps `[noinline]` effective with
  `out`/`inout` parameters on Metal, and the build still rejects an inlined
  query in a merged kernel.
- DXIL validation of migrated programs in Windows CI.

The items other than ray storage are tracked in issue [1734](https://github.com/The-Ludus-Project/Ludus/issues/1734).

For signed-overflow lowering, the migrated workgroup reduction
(`tests/lusl_shared_memory/barriers.lusl` under the renderer) exercises signed
index and accumulator additions in each reduction step. Slang 2026.1.2 emits
signed additions in the original Metal loop. The LUSL output keeps the same loop
and threadgroup barrier, and emits two calls to the same wrapping helper per
active thread. The helper adds `uint` bit patterns and bitcasts the result back
to `int`. This comparison inspects emitted Metal source.

On Apple M5 (macOS 26.6, 25G72, Metal safe math), each dispatch used 4,096 groups
of 64 threads and checked every group sum and neighbor exchange against the CPU
formula. The measurement used one dispatch per command buffer and subtracted
Metal's GPU start timestamp from its end timestamp. After five warmup dispatches
per variant, 60 measurements per variant alternated which variant ran first.

| Shader | p10 (µs) | Median (µs) | p90 (µs) |
| --- | ---: | ---: | ---: |
| Slang | 76.92 | 77.08 | 273.87 |
| LUSL | 76.92 | 77.19 | 196.25 |

The medians differ by 0.11 µs (0.14%), with substantial tail variation. The
measurement covers this kernel and device.

`traversal_parity_lusl` checks Metal's native-query path against the original
Slang callbacks. A caller can keep its `inout RayQueryContext` signature while
passing a value copy to the isolated helper and copying back the helper's
explicit `out` result. Slang emits `DontInline` for that helper, and the Metal
translator restores it as `noinline`. The existing merged-kernel check rejects
intersection queries placed directly in the kernel. The native GPU fixture
checks both the emitted annotation and identical query results.

The Windows source runtime's raster graph suite cooks the LUSL vertex, color,
and depth callbacks in `rg2_bound_lusl` through the pinned DXIL toolchain.
It checks the cooked color stages for signed DXIL and compares the graph's
Direct3D 12 WARP pixels with the original Slang graph.

### L5d: migration waves

Each wave ports files that only depend on LUSL or retained Slang, deletes the
Slang originals in the same change and adds the migrated directories to the
changed-source gate, which then rejects new Slang sources there.

| Wave | Files | Notes | Issue |
| --- | --- | --- | --- |
| 1 | Tools, examples, `apps/smoke`, the Editor's shader, standalone SDK consumer shaders | Leaves; shared libraries reached through `extern slang`; adds the retained list and the gate | [1735](https://github.com/The-Ludus-Project/Ludus/issues/1735) |
| 2 | Renderer recipe shaders (`recipes.json`) | Host binding by generated slot constants | [1736](https://github.com/The-Ludus-Project/Ludus/issues/1736) |
| 3 | Render-graph templates, one template per change | Sample's instances of a template migrate in a Sample change built against that SDK | [1737](https://github.com/The-Ludus-Project/Ludus/issues/1737) |
| 4 | Sample's project-only programs | After the templates they include | [1738](https://github.com/The-Ludus-Project/Ludus/issues/1738) |
| 5 | Shared libraries: FoundationMath, FoundationGeometry, the scene shader API, reservoir and sampling helpers; the GPU preview kernel retained from wave 2 | Last: every remaining consumer is LUSL or reaches them through generated Slang | [1739](https://github.com/The-Ludus-Project/Ludus/issues/1739) |

**Wave 5 ownership.** The migration gate covers the repository root. The
[manifest](../../config/lusl_migration.json) distinguishes retained inputs
from generated compatibility files. Shared owners include
[point search](../../modules/foundation/geometry/shaders/point_search.lusl),
[weighted reservoirs](../../modules/foundation/math/shaders/weighted_reservoir.lusl),
[pairwise reuse](../../modules/graphics/renderer/shaders/stochastic_reuse.lusl)
and the [scene API](../../modules/graphics/renderer/shaders/scene_shader.lusl).
Follow [Changing a shared helper](#changing-a-shared-helper) for edits.

**Wave 1 status.** The retained list, the gate, and the Editor's texture
viewer depth pack (`apps/editor/shaders`) are migrated. The standalone shader
helper lowers sources that name `LUDUS_GLSL_ES` once per value, as the
[module guide](../modules/tooling/shader-language.md#resources-and-bindings)
describes. Browser builds lower LUSL with a host `luslc` (`LUDUS_LUSLC`, built
by `./scripts/bootstrap-luslc`). With it, the Cornell box
(`examples/cornell-box/shaders`), `apps/smoke/shaders` and the shader probe
(`tools/shader-probe`) are migrated. The helper forwards `DEFINES` to `luslc`.
The RHI render tests (Vulkan, Metal and Direct3D 12) and the generic SDK render
consumer draw the fullscreen diagnostic from
`tests/sdk_consumer/shaders/diagnostic.lusl`. `diagnostic.slang` and its
`uniforms.slang` are retained: the installed helper's contract scripts use them
to check that it still accepts Slang sources, and the RHI parity test compares
the two programs' pixels on each backend in the same run. The benchmark tools'
kernels (`tools/luminaire-benchmark/shaders`, `tools/sms-benchmark/shaders`) are
migrated. They reach render-graph template code through `extern slang`.
`portable_flow.slang` is retained, because the luminaire exporter splices it into
the `slice_sampling_luminaire` template's Slang. The standalone SDK consumer
shaders (`tests/sdk_consumer/shaders`) are migrated, and their host code binds by
the generated `<NAME>_slots.h` constants. Five Slang files stay there, each
listed in the retained list with its reason:
- `raster.slang`: the helper's manual-binding checks in `verify_raster_build.py`.
- `r11.slang`, `r11buffers.slang`, `r11storage.slang`: the non-uniform,
  runtime-sized, constant-buffer and storage-buffer binding arrays. LUSL binding
  arrays take sampled textures and samplers with constant indices.
- `mip_streaming.slang`: it reads the bound view's mip count, and
  `GetDimensions()` returns only level-zero extents.

**Wave 2 status.** The self-contained raster recipes are LUSL:
`renderer_composite`, `renderer_overlay`, `renderer_grid`,
`renderer_selection_mask`, `renderer_selection_outline`, the unlit material
program, `renderer_material`, and the forward-profile support recipes `renderer_flat`,
`renderer_shadow`, `renderer_output` and `renderer_deferred_depth`. So are the skin
diffusion passes of the clustered deferred profile, `renderer_skin_blur` and
`renderer_skin_composite`, the atmosphere table and display passes,
`renderer_atmosphere_transmittance`, `renderer_atmosphere_multiple`,
`renderer_atmosphere_sky` and `renderer_atmosphere_display`, the GPU reference path tracer,
`renderer_reference`, `renderer_reference_reduce`, `renderer_reference_optical` and its
wavefront hit-shading diagnostics, the point-neighbor kernel,
`renderer_point_neighbors`, and the Light Transformer compute kernels,
`renderer_light_transformer_encoder`, `renderer_light_transformer_decoder` and
`renderer_light_transformer_encoded_queries`. The renderer binds them by their generated
`<NAME>_slots.h` constants. For the recipes its callers compile, its build takes
the tables from the recipe sources with `ludus_generate_renderer_shader_slots`
(lowering only, see the [module guide](../modules/tooling/shader-language.md#resources-and-bindings)).
Their Slang originals stay unchanged beside them, out of the recipe manifest and the installed
SDK, and the retained list names each one. In the same run, the renderer GPU suites draw each recipe
and its original on one device and require identical bytes. The composite and skin comparisons are in
the render-graph pixel suite, which also runs on Direct3D 12 (WARP). The others run in the
Vulkan and Metal renderer suites. The grid, skin and Light Transformer cases have an in-process
A/B timing mode (`LUDUS_RENDERER_BENCHMARK`), which alternates GPU-timed blocks of the two programs.
The Light Transformer timing is a separate hidden case, because it has nothing to check without the
variable and the Linux Vulkan validation step rejects a default run with skipped cases. Select it with
`LUDUS_RENDERER_BENCHMARK=1 ludus_light_transformer_render_tests "[benchmark][light-transformer]"`.

The skin recipes share `renderer_skin_diffusion.luslh`, the port of the originals'
`renderer_skin_diffusion.slang`, and the fullscreen vertex stage
`renderer_deferred_fullscreen.luslh`. The header declares every binding in the original's order,
so the blur and the composite share one slot table, which is also the original's manual layout.
The composite reaches `display_tone_mapping.slang` through `extern slang`. The other deferred
recipes still include it and `renderer_deferred_fullscreen.slang`. The point-neighbor kernel
reaches FoundationGeometry's `point_search.slang` through `extern slang` and defines the
`ReadPointSearchNodeWord` callback that the library calls. Lowering writes the library's
`#include` above the callback, which Slang resolves because global declarations need no
particular order. `cmake/shaders/generate_lusl_layouts.py` also generates
`deferred_layout.luslh` and `skin_diffusion_layout.luslh` from their C++ owners. LUSL needs
`static const` array bounds, which an `extern slang` constant cannot provide.
The Editor's live viewport shaders capture `.lusl` recipes and their includes, and the shader
worker lowers them from the same snapshot. Interface varyings that the Slang originals marked
`nointerpolation` travel as `asuint` bit patterns in integer fields, which LUSL interpolates
flat, so the fragment stages read identical values.

The two Light Transformer query decoders share `renderer_light_transformer_decoder.luslh`, the
port of the cooperative decoder in `renderer_light_transformer_decoder.slang`. Each kernel
declares its own buffers before the include and defines the reads the header declares, so the
header names no buffer and replaces the original's `LUDUS_LIGHT_TRANSFORMER_PACKED_ENCODER`
conditionals. The decoder and encoder keep their originals' manual layouts as their declaration
order. The encoded-query kernel declares only its three buffers, so its results move from the
original's slot 3 to slot 2. Its GPU test binds the original through the renderer-internal
`PrepareLightTransformerPacketQueries` overload that takes explicit slots. The original decoder
leaves early when lane 0's neighbour search fails, which it publishes in group memory. A LUSL
return on a group-memory value would put every later barrier in non-uniform control flow
(`non-uniform-barrier`). The port therefore takes the uniform exits before the first barrier
(an invalid packet, or fewer anchors than neighbours). After a failed search, it decodes
anchor 0 and writes the original's quiet-NaN record. The parity test covers both failure
paths with crafted packets. `generate_lusl_layouts.py` also writes `light_transformer_layout.luslh`
and `light_transformer_encoder_layout.luslh`, including the function-like
`LUDUS_LIGHT_TRANSFORMER_AFFINE_SIZE`. `renderer_light_transformer_query.slang` stays Slang.
It is not a recipe: `render_graph_ray.py` splices it into the Slang wrapper of packages that
request `scene_interface.light_transformer`, where it reads the embedding buffer. It
migrates with the render-graph scene interface.

The four atmosphere recipes share `renderer_atmosphere.lusl`, the port of `renderer_atmosphere.slang`, whose
declaration order is the originals' manual layout: the view uniform, then the transmittance, sky and
multiple-scattering tables. They reach the transport, celestial, cloud and aurora libraries and
`display_tone_mapping.slang` through `extern slang`, because the deferred lighting recipes and the render-graph
helpers still include them. Those libraries declare the cloud and aurora row counts as Slang constants, which
cannot size the view uniform's arrays, so the port names them from `renderer_atmosphere_layout.luslh`.
`generate_lusl_layouts.py` also writes that header and `lighting_layout.luslh`, which supplies the planet capacity.
The deferred atmosphere resolve, `renderer_atmosphere_deferred`, stays Slang with the deferred lighting recipe. In
the default-graph pixel suite, eight sky scenes (single and multiple scattering, a night sky with stars, a planet
and the Moon, a cloud slab, auroral curtains and an orbital limb, with their controls) draw identical bytes with
both programs. A test-only override (`SetAtmosphereTableShadersForTesting`) draws the original. The renderer binds
the shared slot table of `renderer_atmosphere_display_slots.h`. `renderer_material` keeps the slots 0, 1 and 2 and
the `Tint`, `UvTransform` and `Options` members that the renderer's L3 schema checks. Its parity test draws the L3
material scene, which covers implicit and explicit LOD and masked and painter alpha.

The five reference recipe files define the four configuration macros (repeated closest and visibility traversals,
permuted pixels, optical connections) and include `renderer_reference_transport.luslh`, the port of
`renderer_reference.slang`'s transport, sampling and accumulation. Its bindings stay manual: the shared libraries it
calls read the `Parameters` fields as Slang globals (`ray_bvh_traversal.slang` reads `Counts` and `Offsets`,
`reference_medium.slang` reads `Tile`), and `ltc_table.slang` and `ggx_albedo_table.slang` declare their table at a
slot defined before their inclusion. LUSL bindings express neither, so `renderer_reference_bindings.slang` keeps the
original's layout and includes every library once. The kernel reaches it through `extern slang`, and the libraries
call the kernel's `SceneValue` and `IsBvhCandidateAccepted`, which Slang resolves in any order. The generated
`renderer_reference_bindings.luslh` declares the fields as `extern slang` variables and the libraries' declarations.
`renderer_reference_optical_bindings.slang` adds `wave_reference_scene.slang` for the optical kernel. The binding adapters keep the native slots. The port tests finiteness with `IsFiniteBits`, which
LUSL requires in place of `isfinite`, and passes `TraceBvh`'s default exclusion explicitly. Every GPU raw-AOV case
of the CPU-oracle suite also draws its scene with the Slang original on the same device and requires identical
bytes and path-event counts. The cases cover uniform and resampled light sampling, environment and atmosphere
skies, the four optical connections and the three diagnostics. `ludus_reference_benchmark`'s `slang` kernel times
the two programs in one process. The port found a lowering defect: zeroing an enum field wrote a bare `0`, which
Slang rejects. Lowering now writes `Mode(0u)`.

The composite verification fixture (`tests/sdk_consumer/composite_recipe_fixture.h`) feeds
an asymmetric 4×2 texture through the composite stages. It uses a cropped quad and a nearest
sampler, binds by the generated slots, and checks every pixel against the image derived from
the fixture inputs. The original must produce the same bytes. A linear sampler, standing in
for a wrong sampler binding, must change the pixels next to each texel edge. The macOS batch
plan builds and runs the same fixture from a relocated copy of the installed SDK. That run
prints the reflected binding kinds, and both runs print the image's hash. 

The render-graph forward profile (`scripts/python/ludus_tools/render_graph_forward.py`) includes renderer
recipes in generated Slang wrappers and calls their entry points by name (`ForwardFlatShadow`,
`DeferredDepthCopy`), and `cmake/LudusRenderGraph.cmake` stages their sources as render-graph helpers. For a
recipe whose source is LUSL, the profile lowers the captured recipe with `luslc` and includes the generated module,
whose `_lusl` helpers it suffixes per recipe. The flat, shadow, output and deferred depth recipes are ported this
way. Their structs and entry names stay those the wrappers name (`Input`, `Varying`, `DeferredVarying`,
`DeferredDepthOutput`), and the manifest renames the flat entries `VertexMain` and `FragmentMain`.
`DeferredDepthMain` stays a plain function, as in the original, because the shader worker's Slang never finished
that entry point's parameter transform. `renderer_output.lusl` replaces its search-offset table with a switch,
because LUSL has no constant array initializer. It spells its display helpers' `[noinline]` through a macro,
as the original's `LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED` does. The macro is empty under the `LUDUS_DXIL` target
macro, which `lower_lusl.py` and the render-graph lowering now treat like `LUDUS_GLSL_ES`. The shader compiler,
which the Editor's live shader reload and the shader worker use, defines both for its request's target:
`LUDUS_DXIL` is 1 only for DXIL and `LUDUS_GLSL_ES` is 0, and a request may not set them. SPIR-V keeps the
attribute as `DontInline`. The Metal build restores `[noinline]` only where a source line spells it
(`restore_metal_noinline`), so Metal inlines these helpers for both programs. A first port that spelled
`[noinline]` directly kept them out of line on Metal and made the 1080p Balanced pass 0.74–0.90 ms slower; the
in-process A/B timing found it. The viewport's display pass draws all 24 combinations of antialiasing mode, tone curve,
colour mode and backdrop with both programs. The L4 shadow scene draws its cascade and spot atlases with both,
before and after its caster moves. Every byte matches. The default-graph pixel suites cook the default graph
through the lowered recipes.

The GPU preview's image pass, `renderer_gpu_preview_image.lusl`, keeps the parameters and colours at slots 0 and 1 in
declaration order. The render-graph ray profile (`render_graph_ray.py`) lowers it like the forward profile's recipes
and includes the generated module in its image wrappers, so every ray graph now needs `luslc`. Its Reinhard branch
tests finiteness with `IsFiniteBits`: the original's `isfinite` may fold away under Metal's fast math. The parity case
draws the pass-through, Reinhard and PBR Neutral modes over a fixed colour buffer, including an invalid pixel, with
both programs on one device. Every byte matches.

Wave 5 moves preview transport, shading, sampling and accumulation to
[renderer_gpu_preview.lusl](../../modules/graphics/renderer/shaders/renderer_gpu_preview.lusl).
The seven LUSL variants select the workgroup, cache or traversal configuration.
The generated Slang keeps the ray wrapper's include name and dispatch signature.
The [retained list](../../config/lusl_migration.json) identifies native ray queries,
per-invocation capture and resolve state, callback dispatch and binding adapters.
The graph wrapper still supplies its own entry and authored callbacks.

The lit recipes share `renderer_lit.lusl`, which includes `renderer_lit.luslh`, the port of `renderer_lit.slang`. Its
seven variant files (`renderer_clustered.slang`, `renderer_surface.slang`, `renderer_authored.slang` and so on)
become configurations: each recipe names its values in `recipes.json` as `defines`, and every recipe sets all nine
macros (`LUDUS_CLUSTERED`, `LUDUS_SURFACE_FIDELITY`, `LUDUS_AUTHORED_INPUTS`, `LUDUS_DEBUG_VIEW`,
`LUDUS_GRAPH_REALTIME`, `LUDUS_GRAPH_SURFACE_CHART`, `LUDUS_OPAQUE_COVERAGE`, `LUDUS_DEFERRED_MESH_LIGHTS`,
`LUDUS_ATMOSPHERE_SURFACE`), because LUSL rejects a test of an undeclared name.
`ludus_compile_renderer_shaders` passes them as `DEFINES`, the editor's live shaders as the request's configuration,
and the forward profile lowers the recipe once per configuration, with the macro each wrapper used to `#define`
(`LUDUS_GRAPH_REALTIME`, `LUDUS_GRAPH_SURFACE_CHART`, `LUDUS_OPAQUE_COVERAGE`, `LUDUS_GRAPH_PROBE_GI`) set to
`1`. The textures and samplers keep the original's
manual slots in `renderer_lit_bindings.slang`, because a slot's resource depends on the configuration (slot 7) and the
realtime forward profile omits the bake texture at slot 3 while later slots keep their numbers. LUSL lowering now
defines each configuration value before its `extern slang` includes, so that file sees the same values. The
constant buffer is LUSL's, at slot 0, so the reflected bindings list it last; the renderer and the forward profile
check slots, not order. `generate_lusl_layouts.py` also writes `renderer_environment_layout.luslh` and
`probe_volume_layout.luslh`, and `foundation_math.luslh` declares `GOLDEN_ANGLE_RADIANS`. The port evaluates the spherical
harmonic basis through a switch, because LUSL has no array initializer. The original now declares the clustered
`IsDirectReference` varying before the authored ones, matching its semantic index: SPIR-V numbers varyings in
declaration order and Metal matches them by semantic, and LUSL numbers them in declaration order. Every configuration
draws a parity scene with both programs on one device: eight
lit tiles under directional, point and spot lights with a shadow atlas and a masked caster, with surface maps,
authored inputs, an environment map and the debug views where the configuration reads them. The L4 shadow scene
draws the forward configuration with both. Every byte matches. In three 1080p in-process A/B runs on Metal, no
configuration was slower in every run; on a quiet host every median difference was within 20 µs of a 2.6–3.9 ms
frame, as was the original timed against itself (`LUDUS_RENDERER_BENCHMARK_CONTROL`).

The deferred G-buffer recipe, `renderer_deferred_material.lusl`, includes `renderer_lit.luslh` in the clustered
authored configuration and adds the probe and surface-chart packings (`LUDUS_GRAPH_PROBE_GI`,
`LUDUS_GRAPH_SURFACE_CHART`). The four resolve recipes share `renderer_deferred_lighting.lusl`: with
`LUDUS_DEFERRED_MESH_LIGHTS` the lit body shades a G-buffer sample with the near directional cascades, sky visibility
and the Atmosphere (`LUDUS_ATMOSPHERE_SURFACE`), and `LUDUS_DEFERRED_SKIN` adds the skin resolve's
`DeferredSkinLightingMain`. `LUDUS_DEFERRED_LIGHTING_VIEW` compiles the diagnostic
[lighting views](../development/render-graph-authoring.md#lighting-views) and is set only in the two `_view` recipes, which
have no Slang originals of their own. LUSL allows one stage interface per module, so the lit body's forward vertex and depth
entries are left out of the resolve, which draws a full-screen triangle. The mesh-light and Atmosphere libraries
(`renderer_mesh_lights.slang`, `renderer_atmosphere_surface.slang` and the cloud, aurora and transport files they
include) stay Slang. They read the resolve's bindings, `material` and the lit body's `SurfaceSample` and
`ComputeFifth` as Slang globals, and the deferred program binds fixed slots, so `renderer_deferred_lighting_bindings.slang`
declares the G-buffer textures and the view buffer and includes them; Slang resolves those names in any order. The
generated module declares the `deferred_layout.h` constants once (`deferred_layout.luslh`), and neither bindings file
includes `deferred_layout.h`, whose constants would be declared twice. Every deferred binding keeps its native
register, so Metal keeps its slot whatever the declaration order. For parity, the default-graph pixel suites also
cook the default graph from the retained originals (a test-only replacement recipe manifest for that graph's
helpers), and the clustered deferred, mesh-light and directional shadow, and sky visibility cases require every frame
of the two graphs to match. The skin and Atmosphere cases also swap the native skin and Atmosphere resolves for their
originals (`SetSkinDiffusionShadersForTesting`, `SetAtmosphereTableShadersForTesting`). The renderer shader directory
joins the migrated scope with the last recipe sources, the GPU preview kernels.

**Wave 3 status.** `compute_ray_tracing` (`modules/graphics/renderer/render_graphs/compute_ray_tracing`) is migrated as
the first wave-3 template slice ([issue 1737](https://github.com/The-Ludus-Project/Ludus/issues/1737)): its six shaders
(`geometry.lusl`, `color.lusl`, `depth.lusl`, `hit_record.luslh`, `primary.lusl` and `shade.lusl`) are LUSL, its Slang
originals are deleted and the directory is in `config/lusl_migration.json`'s `migrated` list. A verbatim Slang copy
stays only as a test-only differential oracle (`modules/graphics/renderer/tests/fixtures/compute_ray_tracing_slang_oracle`).
`scene_shader.luslh` adds the failure-code macros, checked imports for `CoatingRandomContext`,
standard BSDF evaluation, specular-chain traversal and primary hit records, and hand-written `extern slang` declarations
for the atomic and primary-hit-record helpers (because `lusl-declarations` does not yet reflect
`RWStructuredBuffer<T>` parameters). Template closure scanning in both the build tool (`render_graph_language.py`,
`render_graph_build.py`) and Editor template instantiation (`render_graph_shader_includes.cpp`,
`render_graph_compute_template.cpp`) skips SDK-provided `.luslh` headers while still copying local template headers such
as `hit_record.luslh`. In `ludus_render_graph_ray_tests "[lusl-parity]"`, the migrated template and its Slang oracle
render on one device and require identical bytes and FNV-1a 64-bit hashes for both `ComputeBvh` and `NativeQuery`. In
1080p in-process A/B GPU timing on Metal (`LUDUS_RENDERER_BENCHMARK=1`, 12 blocks of 20 frames), LUSL had median diffs
of −18.0 µs on `ComputeBvh` (279.7 µs vs 288.2 µs; Slang-vs-Slang control −5.7 µs) and −14.7 µs on `NativeQuery`
(165.4 µs vs 199.2 µs; control −11.9 µs). Installed-SDK Sample qualification verified: (1) a partially migrated Sample
with LUSL `UtdRgb` beside retained Slang `UtdWave` (keeping `hit_record.slang` for `utd_sums.slang` until wave 4)
builds, cooks cleanly and matches pre-migration `UtdRgb` bit-for-bit on Metal; (2) a transitive edit to
`hit_record.luslh` in a warm build agrees bit-for-bit with a clean build in package SHA-256 and Metal pixels, changes
only `GraphRayCompute`'s artifact key while all non-`shader_struct` retained stages hit cache, and restores to the
original hash via cache hit when reverted (observing a pre-existing `checked_cache` miss on `UtdWave`'s `shader_struct`
stages from integer/tuple JSON round-tripping in `native_graph_records`/`native_graph_layouts` despite unchanged keys);
and (3) an author-edited pre-migration Slang copy of `compute_ray_tracing` keeps unchanged manifest and `.slang` SHA-256
hashes and reproduces its exact pre-migration Metal pixel hash when rebuilt with the wave-3 installed SDK, beside a
fresh LUSL template import control. The `checked_cache` JSON round-trip bug found on `UtdWave` was fixed in
[issue 3028](https://github.com/The-Ludus-Project/Ludus/issues/3028).

`simple_compute_ray_tracing` (`modules/graphics/renderer/render_graphs/simple_compute_ray_tracing`) is migrated as the
second wave-3 template slice: its four shaders (`geometry.lusl`, `color.lusl`, `depth.lusl` and `trace.lusl`) are LUSL,
its Slang originals move to a test-only differential oracle
(`modules/graphics/renderer/tests/fixtures/simple_compute_ray_tracing_slang_oracle`), and the directory is in
`config/lusl_migration.json`'s `migrated` list. `scene_shader.luslh` adds checked imports for
`TriangleData` and `GetTriangle`, and `trace.lusl` uses `IsFiniteBits` in place of `isfinite`. In
`ludus_render_graph_ray_tests "[simple-compute-template][lusl-parity]"`, LUSL and the Slang oracle produce identical
bytes and FNV-1a 64-bit hashes on one device (`0xab91466ca49304a7` on Metal); 1080p in-process A/B GPU timing on Metal
(12 blocks of 20 frames) measured a median difference of −11.9 µs (Slang 267.0 µs, LUSL 277.4 µs; Slang-vs-Slang
control +0.1 µs). Against the installed wave-3 SDK, Sample's `SimpleComputeRayTrace` (`trace.lusl`) builds, cooks
cleanly alongside `UtdRgb`, and matches pre-migration Slang `SimpleComputeRt` bit-for-bit on Metal (`0x9b1bb50dcc545bab`).

`visibility_buffer` (`modules/graphics/renderer/render_graphs/visibility_buffer`, covering both the `visibility-buffer`
and `opaque-material-resolve` starters) is migrated as the third wave-3 template slice: its four shaders
(`geometry.lusl`, `color.lusl`, `depth.lusl` and `resolve.lusl`) are LUSL, its Slang originals move to a test-only
differential oracle (`modules/graphics/renderer/tests/fixtures/visibility_buffer_slang_oracle`), and the directory is in
`config/lusl_migration.json`'s `migrated` list. `render_graph_language.py` emits `GetRasterPrimitiveIndex` and
`EncodeVisibility` in `graph_schemas.luslh` for raster programs using the 8-field visibility `RendererStatic` schema,
`scene_shader.luslh` adds `LoadVisibilitySurface`, and the Editor's visibility template copier skips SDK-provided
`.luslh` headers while sharing `visibility_buffer`'s LUSL raster producer across still-Slang visibility ray templates.
In `ludus_render_graph_ray_tests "[visibility-buffer][lusl-parity]"`, both starters match their Slang oracles byte for
byte on one device (`visibility_buffer` `0x6601d8cfbfef2b7b`, `opaque_material_resolve` `0x3149c5bd0d36d6bd` on Metal);
1080p in-process A/B GPU timing of `opaque_material_resolve` on Metal (12 blocks of 20 frames) measured a median
difference of −4.9 µs (Slang 191.6 µs, LUSL 182.5 µs; Slang-vs-Slang control −21.0 µs). Against the installed wave-3
SDK, Sample's `VisibilityGeometry` and `VisibilityColor` (`geometry.lusl`, `color.lusl`) build, cook with 19/19 warm
cache hits, and match pre-migration Slang `vbufferRt` bit-for-bit on Metal (`0xd94d94030b6a6dfa`) while feeding Sample's
retained Slang secondary-ray pass.

The remaining 24 built-in render-graph templates (`forward_lit`, `default`, `light_transformer`,
`visibility_secondary_rays`, `hybrid_shadows`, `hybrid_reflections`, `hybrid_indirect_diffuse`, `tiled_vbuffer_nee`,
`veach_guibas_mis`, `line_sampling`, `salesin_jarosz_lines`, `polygonal_light_sampling`, `slice_sampling_luminaire`,
`one_more_vertex_nee`, `ris_projected_solid_angle`, `rao_blackwell_mh`, `rough_pair_slice`, `wave_tracing`,
`steinberg_plt`, `steinberg_physical_optics`, `conditional_restir`, `restir_gi`, `guided_restir_fg_plus` and
`restir_di`) are now migrated to strict LUSL, completing all 27 templates in `modules/graphics/renderer/render_graphs/`
and registering every template in `config/lusl_migration.json`'s `migrated` list with verbatim Slang differential
oracles under `modules/graphics/renderer/tests/fixtures/<template>_slang_oracle`. Shared SDK/tooling additions cover
`scene_shader.luslh` (including `EvaluateWaveConnectionToReceiver` and wave/line/polygon/metropolis/pairwise
interfaces), `scene_payload.luslh`, non-generic `RWStructuredBuffer<uint4>` pairwise-reuse wrappers in
`stochastic_reuse.slang` (`ComputeBufferReuseCellMass`, `SampleBufferReuseCellNeighbor`), and generated
`graph_settings.luslh`, `graph_payload.luslh` and `SurfaceSample` fields in `render_graph_language.py`. On Metal, all
26 sections of `ludus_render_graph_ray_tests "[lusl-parity]"` pass on one device (25 bit-exact FNV-1a 64-bit pixel
hashes plus per-channel mean-radiance parity with zero failures on `guided_restir_fg_plus`, whose lock-free atomic
photon list is non-deterministic even on Slang-vs-Slang control), alongside `ludus_render_graph_ray_tests "[restir]"`
(`Default`, `Production` and `StochasticPairwise`), `"[pairwise-reuse]"`, `ludus_light_transformer_render_tests` and
`ludus_renderer_render_tests` (`default` LUSL vs `default_slang_oracle` and `forward_lit`). In 1080p in-process A/B GPU
timing on Metal (`LUDUS_RENDERER_BENCHMARK=1`, 12 blocks of 20 frames), median frame differences stayed within or faster
than Slang-vs-Slang control noise: `hybrid_reflections` −51.8 µs (269.4 µs vs 370.1 µs; control +41.7 µs),
`tiled_vbuffer_nee` +50.6 µs (392.6 µs vs 395.8 µs; control −32.5 µs), `veach_guibas_mis` −52.8 µs (642.3 µs vs
741.7 µs; control −28.9 µs), `restir_gi` −495.3 µs (2545.4 µs vs 3073.0 µs; control +20.4 µs) and `restir_di`
+16.8 µs (836.8 µs vs 826.2 µs; control −21.3 µs). Against the installed wave-3 SDK, Sample's remaining template
instances (`graphs/forward_lit/`, `graphs/HybridReflections/`, `graphs/Main/main_shaders/` and all 16 remaining
template subdirectories under `graphs/Main/`, leaving wave-4 project-only Slang files untouched) build and pass `ctest`,
clean-cook and warm-cook with full cache hits (`18/18` on `forward_lit`, `9/9` on `HybridReflections`, `19/19` on
`Main`), and match pre-migration Metal baselines (`HybridReflections` bit-exact `0x9b0c90ed3df0ca08`, `Main/UtdRgb`
bit-exact `0xd66c862922318792`, `Main/Default` and `Main/UtdWave` matching 6-digit `mean_rgb=0.255531 0.223310 0.197344`
with zero failures). A differential visibility-identity check renders two instanced quads through the LUSL and
retained Slang `visibility_buffer` and `opaque_material_resolve` packages and decodes each sampled record against the
instance and primitive the fixture submitted, so an encoding error both languages share cannot pass by agreement
alone. On physical Metal (Apple M5) every `[lusl-parity]` case passes, and the identities and both shaded outputs match
byte for byte, including a package cooked from Sample's `visibility_buffer` instance. No physical Vulkan or D3D12
adapter runs these cases: batch CI runs them on Linux only under Lavapipe, which skips the native-query sections, and
no Windows job builds them. The [GPU coverage ledger](../development/gpu-coverage-ledger.md) records both gaps,
tracked by [#3292](https://github.com/The-Ludus-Project/Ludus/issues/3292) and
[#3293](https://github.com/The-Ludus-Project/Ludus/issues/3293).

**Wave 4 status.** Sample's own programs are LUSL: the ray callbacks, G-buffer and edge-construction programs of
`graphs/Main`, its UTD tracer, its `slice_sampling`, `slice_sampling_coupled` and `slice_sampling_gi` techniques, the
visibility-buffer ray generators, the `graphs/IdealUtd` sensor and the `tests/ideal_utd` field test. Sample has no
Slang sources left. Two build limits appeared with this port and are fixed in `ludus_tools`:

- A program whose pass the selected route skips had no Buffer record or named texture type, so one such LUSL program
  failed the whole cook. The build now reads both from the graph document.
- Each LUSL source and its lowered Slang module both counted against the 4 MiB snapshot limit. Lowered modules now have
  [their own limit](../development/render-graph-authoring.md#source-ownership-and-finite-choices).

`graphs/Main` cooks for Metal and WGSL and repeats with 19/19 warm cache hits and an identical runtime package. The
Slang and LUSL packages of each route were rendered twice on one physical Metal device (Apple M5, 128 × 128):

| Route | Worlds | Result |
| --- | --- | --- |
| Default ray pipeline (`raytracing`) | 23 | Bit-exact; seven of the Worlds render black on this route |
| `vbufferRt`, `defaultVbuffer` and `SliceSamplingCoupled` | 2 | Bit-exact |
| `SliceSampling`, `sliceSampling`, `SliceSamplingGi` | 1 | Bit-exact |
| `IdealUtd` sensor | 1 | Bit-exact |
| `UTD` (the shipped configurations) | 23 | Bit-exact on 14 Worlds. On the rest 1–109 pixels differ, by at most 2.3 × 10⁻⁵ of their value; two runs of the Slang package differ on 1–125 pixels, by up to 2.3 × 10⁻³ |

No route reported a failed pixel. The 23 Worlds are every World that Sample tracks. `test` renders black on both of
the first and last routes and `sponza` nearly so, so those two say little. Four Worlds needed a disposable copy of the
project: `skin`, `test` and `bathroom` have sources that changed or moved after their import, so the comparison used
their cooked data, and `terrainworld.json` has no authored camera, so one was supplied. `hair` was submitted with its
masked hair declared opaque for raster coverage, because these routes have no masked raster pass.

Sample's graph manifests target `metal` and `wgsl`, and their ray programs compile only for Metal. Every shipped
configuration of `Main` and `IdealUtd` has a ray pass, so neither has Vulkan, D3D12 or WebGPU pixels to compare.

The dependency trace used `IdealUtd` with SDK revision `068116653`, copied to a new location, in a process that could
not read the Ludus checkout. All 82 captured sources had an owner: 7 from Sample, 70 byte-identical to the SDK copy and
5 lowered from those. The rendered World matched the Slang baseline bit for bit. Removing `scene_shader.luslh` from the
SDK copy stopped a clean cook in Ninja (`missing and no known rule to make it`) and in the graph builder
(`LUSL0203 include-not-found`), both naming the file. Restoring it reproduced the same runtime package and pixels.

### Acceptance

For every migrated program:
- Pixel hashes match its Slang original on each native backend in the same
  run, as in the L1 and L3 differential tests.
- Reference path-tracing programs keep their
  [CPU oracle parity](renderer-systems.md#cpu-and-gpu-reference-implementation-requirement):
  raw linear outputs within the existing tolerances. The CPU oracle does not
  change in the same wave.
- GPU timings of hot passes are compared A/B in one run, because clocks vary
  between runs; a regression beyond noise needs an explanation before merge.

L5 completes when no repository-owned Slang source remains outside the
retained list, the changed-source gate enforces it, Sample builds without
Slang sources, and the shader guides describe LUSL as the default.

#### Investigate a hot-pass timing regression

Repeat the paired test with the same scene, inputs, device, driver, optimization
settings and pipeline state. Interleave the Slang and LUSL runs and include a
baseline-against-itself control to estimate timing noise. Save the stage,
entry point, artifact hashes and emitted code for both versions. Compare native
instruction counts, register allocation and spills where the target tools
expose them. Treat those counts as clues and use GPU counters to establish
changes in runtime occupancy or stalls. Time optimized runs with capture and
shader dumps disabled.

For a regression in edit turnaround, cook time or app startup, use the
[shader and pipeline cost qualification](https://github.com/The-Ludus-Project/Ludus/issues/1253)
to measure host compilation, native pipeline readiness and GPU execution.
Link each timing to its corresponding artifact and record the cache conditions
for cold and warm runs.

Thanks to Charu Chandrasekaran and Marcello Maggioni for the distinctions
between compiler cost, resource use and GPU time, and for examples of how
inlining and unrolling affect code size and register pressure.
[Apple LLVM GPU Compiler: Embedded Dragons, 2017 LLVM Developers’ Meeting, slides 7, 19–22, 24–39 and 70](https://llvm.org/devmtg/2017-10/slides/Chandrasekaran-Maggioni-Apple%20LLVM%20GPU%20Compiler.pdf#page=7)

## Delivery plan

| Phase | Scope | Acceptance |
| --- | --- | --- |
| L0 | This design and ADR 0027 | Reviewed and accepted into `develop` |
| L1 | `Ludus::ShaderLanguage` and `luslc`: preprocessor (with `#` and `##`), parser, types and their aliases, untyped literals, the zero rule, definite assignment, `in`/`out`/`inout` with call-site marks, named arguments, designated initializers, `extern slang`, signed-overflow lowering, development bounds checks, style rules and setting, Slang emitter, source map, formatter; authored render-graph functions and compute entry points | Golden, diagnostic, target, signed-overflow, bounds-check, style-setting, determinism and fuzz tests; one built-in graph shader ported with identical pixels |
| L2 | Interfaces, concepts, templates, `if constexpr`, constraint ordering, specialization budget report, `groupshared` clear report | A material-permutation sample matches its Slang-interface version |
| L3 | Vertex and fragment stages, the standalone binding model, `.luslh` generated from Slang reflection, LUSL output from the schema generator | A raster graph ported with identical pixels |
| L4 | Language server, tree-sitter grammar, uniformity qualifiers, coordinate-space types, debug-view qualification, dynamic dispatch evaluation | Code editor acceptance for LUSL |
| L5 (proposed) | [Migrating the repository's shaders](#migrating-the-repositorys-shaders-l5): the missing language features, LUSL-owned shared libraries and build paths, the open qualification items, then migration in waves in Ludus and Sample | No repository-owned Slang source outside the retained list, enforced by the changed-source gate; every migrated program matches its Slang original |

## Resolved questions

The design's six open questions were resolved by the author on November 4,
2026:

| Question | Decision | Section |
| --- | --- | --- |
| Accept `float3`-style aliases? | Yes, as exact aliases of the fixed-width types | [Types](#types) |
| Preprocessor `#` and `##`? | Yes, with C semantics | [Preprocessor](#preprocessor) |
| Signed overflow on Metal | Wrap on every target; Metal lowers through unsigned arithmetic, and L1 measures loop code generation | [Signed overflow](#signed-overflow) |
| Warn on bare `bool` operands? | Yes, as a style warning with an automatic `== true` fix; an error in the engine repository | [Conversions and literals](#conversions-and-literals) |
| May game projects relax naming? | Yes, through a project-wide `strict`/`warn`/`off` style setting. The engine is always `strict`, and language rules are never relaxed | [Style rules](#style-rules) |
| Development bounds checks on local arrays? | Yes, for local and `groupshared` arrays: clamp and latch a mapped failure. Release builds emit no checks | [Development bounds checks](#development-bounds-checks) |

## Conferences and journals to follow

Start with the Khronos shading symposium for changes in Slang and shader
tooling. Use the graphics and programming-language research venues to evaluate
language changes, and the game-development archives to see how those choices
affect shader authors and shipped games.

| Resource | Type | Focus for LUSL |
| --- | --- | --- |
| Khronos Real-Time Shading Symposium | Practitioner and research symposium | Follow Slang, HLSL and GLSL compiler development, reflection, source-level debugging and backend portability. Check proposed improvements against LUSL's [Slang lowering and target pipeline](#compiler-architecture). [Khronos program](https://www.khronos.org/events/real-time-shading-symposium-2027) and [2026 Shading Languages Symposium archive](https://www.khronos.org/events/shading-languages-symposium-2026) |
| ACM SIGGRAPH and SIGGRAPH Asia | Research conferences | Search the technical programs for shader languages, modular materials and cross-stage composition. Compare how those systems express the same material families with [LUSL interfaces and concepts](#interfaces-concepts-and-templates). [ACM SIGGRAPH conference archives](https://www.siggraph.org/siggraph-events/conferences/) |
| ACM Transactions on Graphics (TOG) | Journal | Look for full language and rendering-system evaluations with representative scenes. Use their baselines to design shader-library migration comparisons for authoring effort, permutation counts and GPU output. [ACM journal](https://dl.acm.org/journal/tog) |
| High-Performance Graphics (HPG) | Research conference | Look for GPU execution studies, specialized pipelines and shader performance measurements. Use them to choose workloads for timing and generated-code comparisons during [L5 qualification](#l5c-qualification-before-bulk-migration). [HPG programs](https://highperformancegraphics.org/) |
| ACM SIGPLAN PLDI and OOPSLA, and Proceedings of the ACM on Programming Languages (PACMPL) | Research conferences and journal | Follow compiler correctness and testing at PLDI and language design and type systems at OOPSLA. Search their PACMPL issues for techniques to extend [uniformity checking](#uniformity), [space types](#matrices-and-coordinate-spaces) and differential shader tests. [SIGPLAN conferences](https://sigplan-www.sigplan.hosting.acm.org/Conferences/) and [PACMPL](https://sigplan-www.sigplan.hosting.acm.org/PACMPL/) |
| IEEE/ACM International Symposium on Code Generation and Optimization (CGO) | Research conference | Look for compiler IR, lowering and optimization studies. Use their measurement methods when evaluating [emitted shader code](#testing) or a future direct backend. [CGO conference series](https://cgo.org/) |
| GDC Festival of Gaming | Industry conference | Search the programming and graphics sessions for shader cooks, variant budgets and editor iteration. Use production case studies to choose what to measure during the Sample migration and in installed-SDK builds. [GDC Vault](https://gdcvault.com/) |
| SIGGRAPH Advances in Real-Time Rendering in Games | Industry and research course series | Follow production renderers for patterns that stress shader interfaces, such as material layering and libraries shared across passes. Use them to choose representative Editor and cooked-package fixtures. [Course archive](https://advances.realtimerendering.com/) |
| Journal of Computer Graphics Techniques (JCGT) | Journal | Look for shader-based techniques with enough implementation detail to reproduce them. Use them as small workloads for [LUSL and Slang parity tests](#testing). [JCGT issues](https://jcgt.org/read.html) |

## References

These sources informed the design. Code comments will cite them where each idea
is implemented.

- Yong He, Kayvon Fatahalian and Tim Foley, "Slang: language mechanisms for
  extensible real-time shading systems," *ACM Transactions on Graphics* 37(4),
  SIGGRAPH 2018, [doi:10.1145/3197517.3201380](https://doi.org/10.1145/3197517.3201380).
  Interfaces with explicit conformance and generics specialized at compile time.
  LUSL lowers interfaces to them unchanged.
- ISO/IEC 14882:2020 (C++20), [temp.constr] "Template constraints".
  Concepts, `requires` and ordering overloads by constraints. LUSL keeps that
  ordering, but member requirements stay in interfaces.
- The Go Programming Language Specification,
  ["Constants"](https://go.dev/ref/spec#Constants). Untyped constants, which
  replace implicit conversions for literals.
- D Language Specification, ["Void Initializations"](https://dlang.org/spec/declaration.html#void_init).
  The `= void` opt-out from initialization.
- The Python Language Reference, ["Calls"](https://docs.python.org/3/reference/expressions.html#calls).
  Positional-then-keyword argument binding.
- ECMA-334 C# Language Specification, "Definite assignment" and output
  parameters. The definite-assignment analysis and the `out` marker at call
  sites.
- Modelica Association, [Modelica Language Specification 3.6, §§12.1 and 12.4.4](https://specification.modelica.org/maint/3.6/functions.html).
  The [output initializer proposal](#output-parameter-initializers) follows
  Modelica's distinction between input defaults and output initialization
  on entry. LUSL initially restricts the latter to constant expressions.
- Open Shading Language 1.15.7, [§4.2, Shader parameters](https://open-shading-language.readthedocs.io/en/v1.15.7.0/grosssyntax.html)
  and [§6.5, Functions](https://open-shading-language.readthedocs.io/en/v1.15.7.0/syntax.html).
  OSL uses this syntax for shader outputs. The LUSL proposal extends it to
  ordinary helper functions.
- Alan Baker, Mehmet Oguz Derin and David Neto (editors), *WebGPU Shading
  Language*, W3C, ["Uniformity Analysis"](https://www.w3.org/TR/WGSL/#uniformity).
  The rules for uniform control flow, derivative operations and `discard` as
  demotion. LUSL declares `uniform` parameters instead of inferring
  per-parameter requirements.

### References for further work

- Yong He, Theresa Foley, Teguh Hofstee, Haomin Long and Kayvon Fatahalian,
  “Shader Components: Modular and High Performance Shader Development,”
  *ACM Transactions on Graphics* 36(4), SIGGRAPH 2017, §§5.6–6. The paper
  specializes reusable shader components by implementation and parameter value.
  During the [shared-library migration](#l5b-shared-libraries-and-build-paths),
  a material or lighting helper with two concrete implementations could test
  whether LUSL's [interfaces and concepts](#interfaces-concepts-and-templates)
  remove duplicated shader code while staying within the existing package
  budgets and preserving the output of each cooked variant.
  [Author-hosted paper](https://graphics.cs.cmu.edu/projects/shadercomp/he17_shadercomp.pdf)
- Damian Nachman (Unity Technologies), “Improvements to shader build times
  and memory usage in 2021 LTS,” December 2022, “Shader variant
  prefiltering.” Unity excludes combinations early
  using render-pipeline settings to reduce enumeration work. If the Sample
  migration slows shader cooking, measure clean and incremental cook times,
  package size, and the separate configuration, program and specialization
  counts. Use the package's authored configurations as the baseline. Cook and
  run the affected configurations through the SDK to check that each still
  resolves to the expected programs.
  [Unity engineering article](https://unity.com/blog/engine-platform/2021-lts-improvements-to-shader-build-times-and-memory-usage)
- Dietrich Geisler, Irene Yoon, Aditi Kabra, Horace He, Yinnon Sanders and Adrian
  Sampson, “Geometry Types for Graphics Programming,” *Proceedings of the ACM on
  Programming Languages* 4, OOPSLA 2020, §§3–5. Gator distinguishes reference
  frames, geometric kinds such as points and directions, and coordinate
  representations. When porting shared geometry helpers, test mismatched
  frames, legal transform composition and the translation behavior of points
  and directions. Use the last case to assess whether
  [LUSL's explicit space types](#matrices-and-coordinate-spaces) need a
  point/direction distinction at those interfaces.
  [Paper](https://doi.org/10.1145/3428241)
- LLVM Project, “Convergence and Uniformity,” “Temporal Divergence” and “Static
  Uniformity Analysis.” LLVM models values produced by threads that leave a
  loop on different iterations. If real shaders expose limitations in
  [LUSL's conservative uniformity checker](#uniformity), use paired loop
  fixtures to distinguish valid reconvergence from values that remain varying
  after a loop. Check that rejected cases point the Editor author to the
  deciding LUSL condition and that accepted cases compile on supported targets.
  [LLVM design documentation](https://llvm.org/docs/ConvergenceAndUniformity.html)
- Alastair F. Donaldson, Hugues Evrard, Andrei Lascu and Paul Thomson,
  “Automated Testing of Graphics Shader Compilers,” *Proceedings of the ACM
  on Programming Languages* 1, OOPSLA 2017, §§1.1 and 3. GLFuzz compares
  rendering from shaders related by a transformation that preserves behavior.
  Ludus already applies that idea in the
  [same-backend raster fixture](https://github.com/The-Ludus-Project/Ludus/issues/1634)
  for helper calls and named arguments. The same method can cover other lowering
  changes during L5 by cooking equivalent LUSL shaders with shared inputs and
  comparing readback on each backend.
  [Paper](https://doi.org/10.1145/3133917)
- Bastien Lecoeur, Hasan Mohsin and Alastair F. Donaldson, “Program
  Reconditioning: Avoiding Undefined Behaviour When Finding and Reducing
  Compiler Bugs,” *Proceedings of the ACM on Programming Languages* 7,
  PLDI 2023, §§3–5. GLSLsmith and WGSLsmith constrain generated and reduced
  programs to avoid undefined behavior and reduce false mismatches. To extend
  [LUSL's existing fuzz and parity checks](#testing), start with bounded
  compute programs that exercise defined integer behavior and compare exact
  readback against an independently computed result. Add floating-point
  cases once their comparison rules account for rounding on each target.
  [Paper](https://doi.org/10.1145/3591294)
- Microsoft PIX team, “Using automatic shader PDB resolution in PIX,” “PDB
  Best Practices” and “Emitting PDBs for DXIL Shaders.” PIX can discover
  external shader debug data using the compiler's suggested name. For the
  [DXIL debug-view qualification](#tooling), capture a cooked SDK shader on
  Windows and verify that PIX resolves its symbols and opens the original
  `.lusl` file at the expected line through LUSL's lowering chain.
  [Microsoft PIX engineering article](https://devblogs.microsoft.com/pix/using-automatic-shader-pdb-resolution-in-pix/)
