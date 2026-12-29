# Shader formatting for LUSL and Slang

**Proposed design.** This page specifies the target behavior for shader authors,
editor developers and SDK maintainers. [Planning issue #4190](https://github.com/The-Ludus-Project/Ludus/issues/4190)
tracks the design. The [implementation backlog](#implementation-backlog) tracks delivery.
Use the [LUSL guide](../modules/tooling/shader-language.md#formatting) for
current commands and limitations. No project file is required to try today's formatter.

## The authoring test

Place the caret anywhere in this SampleKnife statement, even inside `float32x2(0)`,
and invoke **Format Selection or Statement** without selecting text.

```cpp
    const bool hasValidSensorFootprint = TryComputeSensorFootprint(
        launch, float32x2(0), extent,
        out visibleSensorMinWorld, out visibleSensorMaxWorld, out visibleSensorAreaWorld);
```

The Ludus preset at 120 columns must produce exactly these three lines.

```cpp
    const bool hasValidSensorFootprint = TryComputeSensorFootprint(launch, float32x2(0), extent,
                                                                   out visibleSensorMinWorld, out visibleSensorMaxWorld,
                                                                   out visibleSensorAreaWorld);
```

Including the four leading spaces, the widths are **96, 120, 95**. The first
argument starts at column 68 (one-based). At 119 the two middle arguments no
longer fit together. Re-evaluate the assignment fallback. At 121 retain the
three-line form. Formatting again must emit no edits. Undo once restores the
original text and selection. No adjacent statement changes.

Keep this exact example as a compatible-mode fixture. Today's graph builds
use [directional arguments](../modules/tooling/shader-language.md#argument-rules)
by default. Exercise the corresponding named form using the signature in
`tests/sdk_consumer/rg2/legacy_arguments/migrated/sensor_footprint.luslh`.
Preserve the labels and the operators as single tokens. When bindings start
their own lines, align the equals signs, including the middle of `<=>`.
Changing call syntax is a separate migration.

```cpp
    if (TryComputeSensorFootprint(launch     = launch, lowerPixel = float32x2(0.0), upperPixel = extent,
                                  lowerWorld => sensorLowerWorld, upperWorld => sensorUpperWorld,
                                  areaWorld  => sensorAreaWorld) == false)
    {
        return RejectSensorSample(queries <=> queries, reason = SCENE_FAILURE_INVALID_ARGUMENT);
    }
```

## Boundaries and evidence

The [language tooling](shading-language.md#tooling) owns LUSL syntax.
The [editor document host](code-editor.md#documents-buffers-and-views) owns
drafts, history and saves. A game that consumes a cooked graph has no formatter
dependency. Formatting must never change struct storage, shader specialization,
binding order, reflection or render-graph execution.

| Boundary | Current evidence | Proposed responsibility |
| --- | --- | --- |
| LUSL | `FormatSource` in `modules/tooling/shader_language/src/formatter.cpp` packs calls and returns verified whitespace edits and protected spans. `formatter_tests.cpp` checks repeat formatting. | Extend the shared library with layout choices, ranges, diagnostics and an edit map. Use it from `luslc format`, LSP and the editor. |
| Slang | `scripts/python/ludus_tools/slang_format.py` holds the style translation and syntax guards. The editor, repository checks and installed SDK run it. `tests/slang_format/cases.json` checks that they agree. | Keep one adapter for documents and ranges. Keep C++ policy independent. |
| Editor | `FormatLuslDocument` in `apps/editor/src/lusl_formatting.cpp` publishes whitespace edits and maps each view's cursors and folds by token. `ShaderFormatting` in `shader_formatting.cpp` sends Slang through the same transaction. | Keep both shader paths on the one revision-checked edit transaction. |
| SDK and CI | The installed `luslc` can check or write sources. Projects can include generated views and copied templates. | Ship the resolver with the tools. Resolve from each authored file and avoid mass rewrites of existing packages. |

A local probe with clang-format 23.1.3 reproduced the three-line layout
with the preset below. The same experiment on a call from
`conditional_restir/main_shaders/shade.lusl` changed `outHit => primary` to
`outHit = > primary`. Keep LUSL away from the C++ parser even when the file
looks like Slang. The earlier LUSL service preserved both the token and
the original SampleKnife breaks. These observations establish the gap.
They do not qualify a new formatter.

## Configuration resolution

The [project resolver](../modules/tooling/shader-language.md#inspect-project-formatting)
ships with the shader tools. That guide lists its YAML subset, filesystem
limits and the options the current printers consume. The inspector, watcher
integration and additional layout rules below remain planned.

The minimum project configuration is a single YAML mapping in `.lusl-format`.

```yaml
BasedOnStyle: Ludus
```

Use the same canonical source path and project root in every client. The root
is the owning project or explicitly supplied workspace root, including the
CLI's `--root`. An untitled buffer uses the built-in preset until associated
with a project path. A virtual source uses its authored backing path when one
exists. Resolve symlinks, reject escapes and never traverse above the root.

1. Start in the source directory. Walk up to the nearest `.lusl-format`,
   inclusive of the root. No match or an omitted base selects `Ludus`.
2. `InheritParentConfig` resumes the search **above the declaring directory**.
   Without a parent, use `Ludus`. A named preset starts a fresh chain.
3. `InheritClangFormat` starts a fresh chain from the Ludus defaults. Find the
   nearest `.clang-format` starting in the declaring directory. Apply its
   applicable common and C++ sections using the pinned LLVM option vocabulary,
   resolving explicit clang parent references within the same root. A missing
   explicit import is a configuration error. Offer **Use Ludus** or **Open folder**.
4. Overlay the local shader values last, then any inheriting descendants in
   order. Merge mappings by key. Replace scalar and list values wholesale.
   Protected source ranges always win. Personal editor settings govern triggers
   only. Ignore machine-global style files.
5. Reject duplicate keys, cycles, unsafe YAML tags, unbounded alias expansion
   and invalid values. Bound file size, nesting, ancestors and diagnostics with
   named limits in the resolver. Return a path, line, property and repair.
   A project cannot select an executable or load a plugin through this file.

For example, suppose the project contains the following three files.

```yaml
# Project/.clang-format
ColumnLimit: 140
IndentWidth: 4
SortIncludes: CaseSensitive
```

```yaml
# Project/.lusl-format
BasedOnStyle: InheritClangFormat
ColumnLimit: 120
Ludus:
  Wrapping:
    MaxAlignmentColumn: 80
```

```yaml
# Project/Shaders/Water/.lusl-format
BasedOnStyle: InheritParentConfig
IndentWidth: 2
```

`Shaders/Water/Foam.lusl` gets 2-space indentation, 120 columns and the
80-column safeguard. `Shaders/Sky.lusl` gets 4 spaces and the same limits.
Changing the Water base to `Ludus` severs the parent link. A new project
column limit would then affect Sky alone.

| Imported setting | Disposition in the inspector |
| --- | --- |
| `IndentWidth: 4` | Inherit directly and show origin. |
| `ColumnLimit: 140` overridden by `120` | Show both sources and the winner without warning. |
| `AlignConsecutiveDeclarations: Consecutive` | Describe which declaration groups the shader backend can align. Disclose partial translations. |
| `AccessModifierOffset` for a language with no access labels | Mark inapplicable and stay quiet. |
| Include sorting, qualifier reordering or token insertion | Preserve the source and explain the protection. |
| Unknown imported setting | Warn once per style revision and retain the prior supported value. Allow `Ludus.Inheritance.UnsupportedOptions` to select `Warn`, `Ignore` or `Error`. |
| Misspelled native property, malformed file or impossible combination | Reject the style. Show the nearest valid key and **Open configuration**. Never silently substitute another style for a write. |

Cache the resolved values **and their provenance** by canonical root, path,
language, preset version and formatter build. Watch searched directories as
well as files so adding a nearer config, renaming or deleting a parent
invalidates affected entries. Revalidate on request when watches are unavailable.
Pass the style revision into every job. Never poll on idle.

## Preset examples

The proposed preset uses four spaces, no tabs, braces on their own lines,
one blank line at most and indented case labels. Keep short expressions on
one line. The Slang adapter can send the following projection of the Ludus preset to
the pinned tool. Only the resolver needs to maintain this mapping.

```yaml
BasedOnStyle: LLVM
ColumnLimit: 120
IndentWidth: 4
ContinuationIndentWidth: 4
TabWidth: 4
UseTab: Never
MaxEmptyLinesToKeep: 1
IndentCaseLabels: true
BreakBeforeBraces: Allman
AllowShortBlocksOnASingleLine: Empty
AllowShortFunctionsOnASingleLine: Empty
AllowShortIfStatementsOnASingleLine: Never
AllowShortLoopsOnASingleLine: false
AlignAfterOpenBracket: true
AllowAllArgumentsOnNextLine: false
AllowAllParametersOfDeclarationOnNextLine: false
PackArguments: {BinPack: BinPack}
PackParameters: {BinPack: OnePerLine}
BreakBeforeCloseBracketFunction: false
PenaltyBreakBeforeFirstCallParameter: 100
PenaltyBreakAssignment: 100
BreakBeforeBinaryOperators: NonAssignment
AlignOperands: AlignAfterOperator
BreakBeforeTernaryOperators: true
SpaceBeforeAssignmentOperators: true
SpaceBeforeParens: ControlStatements
SpacesInParens: Never
SpacesInSquareBrackets: false
Cpp11BracedListStyle: Block
QualifierAlignment: Leave
PointerAlignment: Left
ReferenceAlignment: Left
AlignConsecutiveDeclarations: Consecutive
AlignConsecutiveAssignments:
  Enabled: true
  AlignCompound: true
  AcrossEmptyLines: false
  AcrossComments: false
AlignTrailingComments: {Kind: Always, OverEmptyLines: 0}
SpacesBeforeTrailingComments: 2
ReflowComments: Always
IndentPPDirectives: AfterHash
PPIndentWidth: 4
AlignConsecutiveMacros: Consecutive
AlignEscapedNewlines: Left
SortIncludes: {Enabled: false}
IncludeBlocks: Preserve
```

Resolve shader-specific options separately. Expose the following defaults in
the inspector and in the expanded export. An adapter must report any requested
rule it cannot honor.

```yaml
BasedOnStyle: Ludus
Ludus:
  Inheritance:
    UnsupportedOptions: Warn
  Slang:
    StyleSource: Shader
  Wrapping:
    MaxAlignmentColumn: 80
    PreferFewerLines: true
    PreferInlineAssignmentOnTie: true
    Fallback: BreakAfterAssignment
    NestedCalls: WrapOuterFirst
    MemberChains: BreakBeforeMethodsThenFields
    KeepIndexingAndSwizzlesAttached: true
  Declarations:
    LocalColumns: [QualifiedType, Name, Assignment]
    ParameterColumns: [Qualifier, Type, Name]
    StructColumns: [Type, Name, Semantic]
    PreserveStructFieldOrder: true
    PreserveBlankLineGroups: true
  Expressions:
    MultilineConditions: AlignLeadingOperatorsAndOperands
    MultilineFor: OneClausePerLine
    MultilineTernary: SeparateBranches
    ChainedTernary: AlignedCascade
  Initializers:
    ScalarMatrixConstructors: RightAlignedGrid
    OtherMatrixConstructors: AsCalls
    ScalarArrays: PreserveRowsOtherwisePack
    StructuredArrays: OnePerLineWhenMultiline
    AlignNumericColumns: true
  Attributes:
    Lists: CompactOtherwiseOnePerLine
  Comments:
    PreserveDiagramsAndCode: true
    PreserveArgumentComments: true
    DropAlignmentBeforeWrapping: true
    ReflowDocumentation: true
    AlignParameterDescriptions: true
    SeparateDocumentationSections: true
  Overrides:
    Disable: "// lusl-format off"
    Enable: "// lusl-format on"
    SkipNext: "// lusl-format skip"
    KeepLineBreaksNext: "// lusl-format keep"
```

### Reading the output

Treat a qualified type as one column for locals. Align names and assignment
operators, including compound assignments, within a contiguous group. A blank
line, standalone comment, directive or protected span ends it. Preserve
declaration order. Use separate columns for parameter direction, type and
name in wrapped signatures. A short signature stays compact.

```cpp
bool TryComputeSensorFootprint(    uint32x2  launch,
                                   float32x2 sensorOffset,
                                   uint32x2  extent,
                               out float32x2 visibleSensorMinWorld,
                               out float32x2 visibleSensorMaxWorld,
                               out float32   visibleSensorAreaWorld)
{
    // Signature layout example. Body omitted.
}

const float32x3 normalWorld = surface.NormalWorld;
float32x3       radiance    = float32x3(0.0);
const float32   roughness   = surface.Roughness;
```

Use single spaces around binary, assignment, conditional and binding
operators. Attach unary operators, increments, indexing, scope resolution
and member access. Retain spaces that prevent token fusion. Keep parentheses
compact. Wrap math at a low-precedence operator with the operator leading
the next line. Put a multiline ternary's two branches on separate lines.
Align a chain of false branches and indent a nested true branch.

```cpp
const float32x3 radiance = EvaluateDirectLighting(surface, lightSamples, visibleLightCount)
                         + EvaluateIndirectLighting(surface, bounceCount)
                         + surface.Emission;

const float32 weight = isDiffuse == true      ? diffuseWeight
                     : isSpecular == true     ? specularWeight
                     : isTransmission == true ? transmissionWeight
                                              : fallbackWeight;
```

For a wrapped `if`, `else if` or `while`, align operands and give leading
operators their own column. Keep short parenthesized groups intact.
For a wrapped `for`, use one clause per line with trailing semicolons.
Keep the closing parenthesis on the final line.

```cpp
if (   hasValidSensorFootprint == true
    && visibleSensorAreaWorld > 0.0
    && IsInsideSensorBounds(samplePositionWorld, visibleSensorMinWorld, visibleSensorMaxWorld))
{
    for (uint32 sampleIndex = firstSampleIndex;
         sampleIndex < endSampleIndex && accumulatedWeight < targetWeight;
         sampleIndex += sampleStride)
    {
        AccumulateSample(index = sampleIndex, weight <=> accumulatedWeight);
    }
}
```

Align chained dots with the first dot when a chain wraps. Prefer a new
line before each method and keep short field runs together. Split long
field-only chains at member boundaries. Retain indexing and swizzles
with their owners. Keep an attribute list compact or put one attribute
per line inside the **original** brackets. Never combine separate lists.

A full scalar matrix constructor uses one row per logical matrix row even
for a 2 by 2 matrix. Right-align columns independently without transposing
values. Vector and conversion constructors follow normal call rules.

```cpp
const float32x2x2 rotation = float32x2x2(cosTheta, -sinTheta,
                                         sinTheta,  cosTheta);
```

Where a language admits positional array initializers, retain authored row
boundaries and align numeric columns. Pack ungrouped scalars and put each
structured element on its own line when multiline. Slang can use this rule.
[Current LUSL syntax](../modules/tooling/shader-language.md#formatting)
rejects positional lists with `LUSL0312`. Keep designated members on
separate lines in multiline initializers. Never insert commas, braces,
semantics, casts or arguments to obtain the desired appearance.

## Layout engine

1. Capture immutable source, language, request scope, host identity, document
   revision, style revision and cancellation token. Resolve protected ranges
   before building layout choices. Represent edits as UTF-8 byte ranges
   against that snapshot.
2. Lex **before** preprocessing. Maintain a lossless sequence of tokens,
   comments, directives, line endings and whitespace. Use balanced delimiters
   and recoverable syntax nodes to find safe units. Preserve inactive branches.
   No shader build, GPU, include expansion or successful semantic check is
   required to format a complete statement.
3. Represent each unit as text, indentation, alignment anchors, mandatory
   breaks and optional breaks. Cache flat widths and measure grouped alternatives
   before printing. Count columns independently of pixel width. Use a pinned
   Unicode width policy across hosts, expand tabs to tab stops and test
   combining marks, wide characters and surrogate pairs. Keep byte, UTF-16
   and display coordinates distinct.
4. Try the compact form first, except for explicit grid or protected layouts.
   Pack whole arguments left to right. Break the outermost list before
   recursively splitting an inner call. Align beneath the first argument.
   Compare that form with a break after assignment and one extra indent.
   Prefer a legal fit, then fewer lines, then keeping the assignment inline.
   When alignment consumes **more than 80** leading columns, prefer the
   fallback if it reduces indentation. With no assignment, indent one level
   from the owning expression. The column limit still applies after this
   fallback. A protected region, long literal or indivisible identifier may exceed
   the width. Never split tokens.
5. Measure alignment groups before final emission. Drop optional padding
   before forcing extra wraps. Recheck affected lines once after computing
   columns. Cache candidate widths by unit, start column and style. Bound
   alternatives, nesting, scratch bytes and output size. On exhausted search,
   choose a deterministic valid fallback. If verification or a hard limit
   fails, return no edits and a local repair. Cancellation yields no partial
   result. Wall-clock time must never select a different layout.
6. Compare output with input using the language lexer and the comment
   contract below. Emit ordered, non-overlapping changes to affected gaps
   and approved comments. Applying these edits again must yield an empty
   edit set. Make this a regression property, with no second full formatting
   pass required on each keystroke.

Thanks to the Prettier contributors for the measurable intermediate document
described in [Technical Details, Printing](https://prettier.io/docs/technical-details).
Ludus adapts that idea to unexpanded shader tokens and bounded local alternatives.
Thanks to the LLVM contributors for the option vocabulary and parent lookup in
[Clang-Format Style Options, Configuring Style with .clang-format](https://clang.llvm.org/docs/ClangFormatStyleOptions.html).
The SDK pins the supported subset and version. No external printer implementation
is embedded in the language library.

## Comments and protected regions

Recognize markers only in standalone line comments outside strings, directives
and macro continuations. The same protection applies to every trigger, including
range formatting and headless writes.

| Marker | Scope |
| --- | --- |
| `// lusl-format off` and `// lusl-format on` | Preserve every byte between marker lines. |
| `// lusl-format skip` | Preserve the next complete statement or declaration, including nested bodies. |
| `// lusl-format keep` | Preserve its line breaks while correcting safe indentation and spacing. |

Treat nested or unmatched region markers and a missing next unit as errors.
Identify the marker and offer the matching marker or removal. Never reflow
markers. A selected range cannot bypass them.

- Keep at least two spaces before a trailing comment and align contiguous
  groups when they fit. Drop padding before wrapping code. A line comment
  on an argument must stay attached and force a break. Preserve diagrams,
  code fences, URLs, tables, separators, lists and intentional hard breaks.
- Reflow ordinary prose paragraphs automatically. In documentation add
  section gaps, align parameter descriptions and indent continuation text
  under the first description word. Keep tag names, parameter order and
  association. Skip uncertain content.
- The existing formatter promises identical comments. Introduce an explicit
  **prose transformation** in the contract before enabling it. Validate the
  same ordered words, punctuation, tags and anchors, permitting changes only
  to whitespace and repeated comment prefixes in identified paragraphs.
  Compare all executable token spellings and ordering exactly. The strict
  whitespace-only path still compares comment tokens byte for byte.
- Put `#` at the left margin. Indent the directive after it by conditional
  depth. Keep code indentation independent. Preserve include order. Align
  simple object-like definitions within a group where safe. Preserve macro
  parameter adjacency, stringification, pasting and escaped-newline semantics.
  Align existing continuation backslashes only where proven safe. Leave
  uncertain directives verbatim. Check all fixture configurations.

```cpp
#if ENABLE_LIGHTING
#    if ENABLE_SHADOWS
#        define MAX_SHADOWS 16
#    else
#        define MAX_SHADOWS 0
#    endif
#endif
```

## Slang adapter

`scripts/python/ludus_tools/slang_format.py` is the one Slang formatter. The
editor starts it for **Format Document** and **Format Selection or Statement**,
`formatting.py` imports it for the
repository checks and the SDK installs it. The
[user guide](../modules/tooling/shader-language.md#format-slang) covers its
commands, style order and messages.

clang-format reads Slang as C++, so the adapter prepares the text and checks
what comes back.

1. Split the source into tokens, comments and directives. Refuse LUSL,
   generated sources and unbalanced brackets before a tool starts.
2. Give each construct that C++ reads differently a stand-in of the same width.
   A declaration attribute such as `[noinline]` becomes a comment, a
   `spirv_asm` block becomes one name, `public` and `private` become comments,
   and a type that ends its line gets the semicolon Slang omits.
3. Run clang-format with an explicit style. The resolver's compatible options
   come first. The protected options follow, so no project can turn on include
   sorting, qualifier reordering or token insertion.
4. Split the result the same way and require the same tokens in the same order.
   Take only the space between tokens from it. Anything else is an error that
   names the line, and the source stays as it was.

For a range, clang-format still lays out the whole document, with
`ReflowComments: Never` so every comment stays comparable. `FormatSlangSelections`
in the shader library then finds the complete units exactly as it does for LUSL
and takes the new space only from inside them. clang-format's own `--lines` is
not used: it works on lines, so it can reach a neighboring statement and cannot
refuse a selection that cuts through one. The adapter pipes its layout to
`luslc format --layout-stdin`; the editor calls the function in process.

`tests/slang_format/cases.json` holds the shared cases. The Python tests, the
editor tests and `tests/sdk_consumer/verify_slang_format.py` run all of them, so
a difference between the source, editor and installed adapters fails a test.
The adapter never claims to match the LUSL printer. A shader rule without a
clang-format equivalent is reported with its nearest option. Formatting C++
does not go through the adapter.

### Process or library worker

The adapter starts a process for each request. The alternative is a persistent
worker linked to clang-format's library, which the comparison below includes as
a prototype. Every case formats the same text, and both routes returned the
same bytes.

| Document | Editor request | Warm adapter, process | Warm adapter, library | Library alone |
| --- | ---: | ---: | ---: | ---: |
| 48 lines, 1.7 KiB | 55 / 56 / 57 ms | 13 / 14 / 14 ms | 1.8 / 2.0 / 2.1 ms | 0.5 / 0.6 / 0.6 ms |
| 396 lines, 22 KiB | 72 / 73 / 74 ms | 31 / 32 / 33 ms | 17 / 18 / 21 ms | 4.3 / 4.4 / 4.5 ms |
| 1,656 lines, 82 KiB | 160 / 161 / 162 ms | 118 / 121 / 125 ms | 100 / 103 / 106 ms | 40 / 41 / 42 ms |

Each cell is p50 / p95 / p99 of 100 requests after five unrecorded ones, with no
timeout and no omitted sample. The editor also checks the tool's version before
each request, which adds 51 / 53 / 53 ms. Resolving the style takes under 2 ms.
The largest process of a request held 77 MiB. The prototype held 20 MiB and is
a 3.4 MB program. Stopping the adapter and a stuck clang-format took 1.3 ms at
p50 and 1.4 ms at most in 20 cancellations, and a 250 ms deadline reported its error after 292 ms.
The host was a four-processor Linux cloud machine with clang-format 23.1.8 and
Python 3.13.18. It is not an editor reference host. The
[raw results](../development/slang-formatting-measurements.json) record source
and adapter hashes. The recorded revision is the commit the change is based on.

**Decision.** Keep the process. An explicit command runs off the input path and
finishes in about 0.1 to 0.2 s, so a packaged library would add a per-platform
binary to save time nobody waits for. It would also leave most of the cost in
place, because Python starts for each request. Formatting while typing (SF7)
changes that. At 40 ms for 82 KiB, the library alone already misses the
full-document budget below, so reaching the proposed warm latency targets would need a persistent adapter
and a printer that lays out only the selected range.

Repeat the measurement on an idle machine. The `--llvm-prefix` option needs the
LLVM development package and is optional.

```bash
python3 scripts/python/measure_slang_format.py --clang-format clang-format-23 --luslc <luslc> --llvm-prefix /usr/lib/llvm-23 --json measurements.json
```

One request runs per document. A newer one replaces the request that waits, and
runs when the active one ends. Cancelling, closing the document or reaching the
deadline stops the adapter together with its clang-format and leaves the draft
unchanged. The adapter leads a process group on Linux and macOS, and joins a
job object that ends with it on Windows. This follows LLVM's [LibFormat](https://clang.llvm.org/docs/LibFormat.html)
and [ClangFormat](https://clang.llvm.org/docs/ClangFormat.html) documentation.
Thanks to their authors.

## Editing contract

| Intent | macOS | Windows and Linux | Scope |
| --- | --- | --- | --- |
| Format Document | Cmd+Shift+I | Ctrl+Shift+I | All editable units |
| Format Selection or Statement | Option+Shift+F | Alt+Shift+F | Selected complete units or the containing statement at a caret |

Expose both commands in the palette and source context menu. Check both
keymap profiles and allow rebinding. A nonempty selection never authorizes
edits outside its bounds. If it cuts through a unit, offer **Expand to statement**
or **Select enclosing declaration** with the proposed extent highlighted.
With no selection prefer the complete statement, even inside a nested call.
At a declaration header choose the declaration. In ambiguous whitespace
leave the document unchanged and explain how to select a target. Merge
overlapping targets for multiple cursors. Refuse read-only and generated
sources with a link to the editable owner when known.

One invocation publishes one `CodeEditSet` through `CodeDocumentController`.
Discard stale document, project, path, generation or style identities.
Capture live selection boundaries before applying the result. Map both ends
by token identity, occurrence and offset with affinity at whitespace edges.
Preserve reversed selections, all cursors, scroll anchor, folds, bookmarks,
breakpoints, line endings, BOM and unaffected bytes. Reuse replacement maps
or a bounded diff for whole-text backends. No-op results create no history.

**Regression.** In the opening example, `visibleSensorAreaWorld` moves
117 ASCII bytes. The old offset lands inside `visibleSensorMinWorld`.
Verify caret identity before, after, on undo and on redo, including a second
view and a non-ASCII prefix. Check the main workspace and shader tabs.
Expose equivalent range edits over LSP with the negotiated position encoding.
The CLI, editor and LSP must agree for the same language, contents, root,
style, range and tool version.

**Delivered (SF6).** The commands and both default shortcuts work for LUSL and
Slang in the graph source view, its shader tabs and shader files opened from the
Project Explorer. `luslc format --range`, the Slang adapter's `--range` and the
LUSL language server's range requests give the same edits; see
[Format a selection or statement](../modules/tooling/shader-language.md#format-a-selection-or-statement)
and [Format shader source](../development/render-graph-authoring.md#format-shader-source).
`CodeWhitespaceMap` pairs the two texts token by token, so each view maps its own
cursors, folds and scroll position on the edit, Undo and Redo. **Limits.** Slang's
language server is `slangd`, which Ludus does not extend, so other editors get
Slang ranges from the adapter instead of LSP. When Format Document reflows a
Slang block comment, the marks inside it change; that edit places cursors by
offset.

## Automatic formatting

**Desktop implementation (SF7).** [Automatic shader formatting](../development/render-graph-authoring.md#automatic-shader-formatting)
is opt-in. The parser partitions both snapshots by syntax unit before the
bounded sequence diff. Only surviving changed units contribute ranges.
The two-worker pool uses a 35 ms quiet period for typing and a shared
750 ms deadline per save. The synchronous host waits for its worker without
dispatching nested UI events. The worker has no access to the live document.
One failed graph layout discards all proposed layouts for that save.

The Slang adapter still starts a process on the worker and lays out the whole
source before selecting gaps. This keeps process startup off the typing path.
It does not establish the warm formatter throughput targets below. The browser
retains local Enter handling and explicit LUSL commands.

Enter computes local indentation immediately, including hanging calls and
documentation prefixes. It never requires a formatter process. On `;` format
the completed statement alone. On `}` reindent the closing brace and format
the completed block, including adjacent alignment groups within it. Suppress
triggers in strings, comments, macro continuations, `for` separators, unfinished
initializers, IME composition and active completion. Do not treat pasted text
as a series of typed triggers. Keep paste formatting off by default.

```cpp
// After typing the final semicolon
const float32 roughness=surface.Roughness;
const float32 metallic = Saturate(surface.Metallic);

// After closing the containing block
const float32 roughness = surface.Roughness;
const float32 metallic  = Saturate(surface.Metallic);
```

Group immediate automatic edits with the keystroke when they belong to the
same transaction. Undo must never retrigger formatting. If a newer input
arrives, cancel pending work and keep typing responsive. Never move the
caret back to an old selection when an asynchronous response arrives.

**Format on Save** is a per-language editor preference. Preserve existing
opt-outs. Default newly enabled shader profiles to **Modified functions**.

| Mode | If only `metallic` changed |
| --- | --- |
| Off | Write the authored draft. |
| Modified regions | Format its statement and contiguous alignment group. |
| Modified functions | Format its owning function, leaving unrelated functions alone. |
| Entire document | Format every eligible unit. |

Compare the draft to the last successfully saved or accepted reload snapshot.
Expand changed spans to their current function, struct or top-level declaration,
including attached attributes and documentation. Deduplicate overlapping units.
Handle deleted lines through the old-to-new map. A deleted declaration alone
does not dirty its neighbor. A new file has no clean units. An edit reverted
before save has no remaining scope. If a boundary is ambiguous, skip it with
an explanation instead of expanding to the file.

Save captures a revision and preferred mode. Run at most one formatting job
for it under the host deadline. Route the validated result through the normal
save transaction and existing conflict checks. A timeout or formatter error
saves the requested authored snapshot if it is still current and shows
**Saved without formatting** with a repair. A newer revision invalidates the
pending publication. Reconcile with the host's save queue, never mark newer
edits clean, and never overwrite a conflicting disk revision. Only a successful
write advances the baseline. Keep the complete draft available after a failed
write. Do not schedule another format from the automatic edit.

## Style inspector

Under **Settings → Code Editor → Shader Formatting**, keep project style
and personal triggers in distinct groups. Start with a preset selector,
the resolved file path and **Inspect**. Show inheritance without requiring
authors to read YAML. The following is a proposed interaction sketch.

```text
Shader Formatting                         SampleKnife.lusl
Style    Ludus    Open configuration      Inspect effective style
Preview  Example | Current file | Selection     Before | After | Diff

Property               Value     Origin                    Action
Column limit             120     Project/.lusl-format      Reset
Indent width               2     Water/.lusl-format        Reset
Include sorting     Disabled     Protected                 Explain
Alignment limit           80     Ludus preset              Override

Personal preferences
On save    Modified functions     [x] On ;     [x] On }

Restore defaults     Export style                Cancel    Apply
```

Select a property to show the source line, overridden value, language
availability, reason and repair. Reset removes the local override. Preview
uses the same resolver and printer on an in-memory copy. Coalesce changes
and publish only the newest valid diff. Keep the last successful preview
visible with a clearly labeled error when a draft setting fails. **Cancel**
drops staged changes. **Apply** checks the file revision and writes only the
chosen settings. **Export** offers minimal overrides or the expanded profile.
A preview never modifies a shader. Show a read-only source's owning layer
and offer an editable override. Provide keyboard access, a visible focus
indicator and text labels for diff states. Test both keymaps and host IME.

## Qualification and rollout

Keep a single active request and the newest pending request per document.
Bound shared workers, retained snapshots and cache bytes. Invalidate touched
tokens, enclosing layout groups and dependent alignment decisions. Stop
incremental reuse at an uncertain delimiter or directive. Recompute safely
on a worker. Cache immutable measurements by revision and context. Release
them on close. No foreground process launch, synchronous filesystem search
per keypress, unbounded retry or idle polling.

These are **proposed p95 acceptance budgets**, subject to measurement on the
[editor reference hosts](code-editor.md#threading-and-performance). Include
queueing, edit mapping and publication in request latency. Report UI time
and input-to-paint separately. Do not add the formatter allowance to the
editor's total input budget.

| Measurement | Target |
| --- | ---: |
| Local indentation | < 0.5 ms |
| Formatting work on UI thread per keystroke | < 1 ms |
| Warm statement, up to 512 bytes | < 1 ms |
| Warm completed block, up to 4 KiB | < 4 ms |
| Warm settings preview, example up to 4 KiB | < 16 ms |
| Warm full document, 250 KiB | < 20 ms |
| Warm full document, 1 MiB | < 75 ms |

1. Record actual tool versions, revision, source hashes, platform, hardware,
   language, host, scope, cache state and counts. Compare the same requests
   before and after. Measure cold startup independently. Use repeated runs,
   at least 100 measured warm requests per case, report p50/p95/p99, maximum
   resident memory, cancellations, timeouts and samples omitted with reasons.
   Exercise both no-op and changed text. A skipped request is not a fast edit.
2. Include the opening example, directional calls from the SDK graph fixtures,
   `renderer_reference_transport.luslh`, real Slang attributes, mixed line
   endings across files, long identifiers, 100 cursors, malformed input,
   nested inactive branches, matrix tables, protected prose and rapid edits.
   Use deterministic extra fixtures for the exact size tiers. Test keyboard
   editing at 60 and 120 Hz under concurrent syntax and diagnostics traffic.
3. Compare byte output across library, installed CLI, LSP, editor, preview
   and CI for supported paths. Require a stable second pass, exact non-comment
   tokens, verified prose, preserved protected bytes, bounded changes, correct
   ranges and deterministic diagnostics. Check, lower and compile representative
   valid fixtures under matching definitions and compare interfaces. Open,
   edit, save, build and reopen a copied shader graph in a clean SDK project.
   Cover invalid configurations, timeouts and unavailable tools separately.
4. Start with preview and explicit commands. Publish a dry-run inventory by
   rule, language and package. Exclude generated layout views and vendor
   sources. Review any mechanical migration separately. Activate automatic
   paths only after latency and undo checks pass. Introduce a changed-source
   gate before considering a corpus-wide check. Keep the previous formatter
   version and style available for rollback. Disabling automation must not
   modify a project's sources. Update the module guide and installed help
   with each delivered capability.

## Implementation backlog

The [Ludus Kanban](https://github.com/orgs/The-Ludus-Project/projects/1)
owns live status and priorities. GitHub **Blocked by** records the prerequisites.
Each issue owns its acceptance evidence. The design PR delivers no runtime changes.

| Work item | Required input | Demonstration |
| --- | --- | --- |
| [SF1 · Style resolution](https://github.com/The-Ludus-Project/Ludus/issues/4191) | Existing project roots | Same effective values and origin chain in a clean SDK and editor |
| [SF2 · LUSL layout engine](https://github.com/The-Ludus-Project/Ludus/issues/4192) | SF1 | SampleKnife at three widths, stable tokens and edits |
| [SF3 · Shader layout rules](https://github.com/The-Ludus-Project/Ludus/issues/4193) | SF2 | Reviewed language-specific output fixtures |
| [SF4 · Comments and overrides](https://github.com/The-Ludus-Project/Ludus/issues/4194) | SF2 | Protected spans and verified prose across macro branches |
| [SF5 · Slang adapter](https://github.com/The-Ludus-Project/Ludus/issues/4195) | SF1 | Pinned editor, SDK and tool outputs agree |
| [SF6 · Ranges and history](https://github.com/The-Ludus-Project/Ludus/issues/4196) | SF2 | Cursor, selection, undo and stale-result journeys |
| [SF7 · Typing and save](https://github.com/The-Ludus-Project/Ludus/issues/4197) | SF6 | Correct scopes and failure recovery during rapid input |
| [SF8 · Style inspector](https://github.com/The-Ludus-Project/Ludus/issues/4198) | SF6 | Interactive preview, provenance, export and cancel |
| [SF9 · Qualification](https://github.com/The-Ludus-Project/Ludus/issues/4199) | SF3, SF4, SF5, SF7, SF8 | Installed workflow, reference-host budgets and adoption decision |
