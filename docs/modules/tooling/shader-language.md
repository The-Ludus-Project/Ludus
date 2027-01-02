# ShaderLanguage: the LUSL front end

`Ludus::ShaderLanguage` is the compiler front end of LUSL, the Ludus Shading
Language. The [LUSL design](../../architecture/shading-language.md) owns the
language and the delivery plan. This page covers what is implemented:

- the preprocessor (L1a);
- the parser and the source formatter (L1b; see [Parsing](#parsing) and
  [Formatting](#formatting));
- semantic checking: types, names and calls (L1c-1), then flow rules, style
  rules and fixes (L1c-2); see [Checking](#checking);
- lowering to one Slang module (L1d); see [Lowering to Slang](#lowering-to-slang);
- the `luslc` command-line compiler (L1d); see [luslc](#luslc);
- `.lusl` sources in `ShaderCompiler` requests and the native worker, and SDK
  declarations of FoundationMath (L1e-1); see
  [LUSL in compiler requests](#lusl-in-compiler-requests) and
  [SDK declarations](#sdk-declarations);
- render-graph programs written in LUSL, include directories and the ray
  callback declarations (L1e-2); see [Render-graph programs](#render-graph-programs);
- interfaces, extensions, struct constants and interface-constrained templates
  (L2a); see [Interfaces and templates](#interfaces-and-templates);
- concepts, `requires`, `if constexpr`, constraint ordering and specialization
  (L2b); see [Concepts and specialization](#concepts-and-specialization).

Link `Ludus::ShaderLanguage` and include
`ludus/tooling/shader_language/preprocessor.hpp`. The library builds for native
and browser targets, uses no exceptions and performs no file access.

```cpp
#include <ludus/tooling/shader_language/preprocessor.hpp>

namespace language = ludus::tooling::shader_language;
using ludus::foundation::BorrowedView;

bool PreprocessShade(std::string_view path, std::string_view text, language::PreprocessResult& outResult) noexcept
{
    ludus::tooling::shader_compiler::SourceFile file;
    file.Path = BorrowedView<const char>(path.data(), path.size());
    file.Text = BorrowedView<const char>(text.data(), text.size());
    constexpr std::string_view MODE = "SHADOW_MODE";
    constexpr std::string_view MODE_VALUE = "2";
    language::ConfigurationValue mode;
    mode.Name = BorrowedView<const char>(MODE.data(), MODE.size());
    mode.Value = BorrowedView<const char>(MODE_VALUE.data(), MODE_VALUE.size());

    language::PreprocessRequest request;
    request.Files = BorrowedView<const ludus::tooling::shader_compiler::SourceFile>(&file, 1);
    request.Source = file.Path;
    request.Configuration = BorrowedView<const language::ConfigurationValue>(&mode, 1);
    return language::Preprocess(request, outResult) == language::Status::Ready;
}
```

## Requests and results

A request is the same immutable snapshot `ShaderCompiler` receives: relative
`/`-separated paths and UTF-8 texts, with at most
`shader_compiler::MAX_SOURCE_FILES` files and `shader_compiler::MAX_SOURCE_BYTES`
bytes. The root must be a `.lusl` module.

- **Configuration values** are the selected render-graph configuration values.
  Each becomes an object-like macro that the source can read but not `#define`
  or `#undef`. They are the only macros from outside the source; there is no
  free-form `-D`.
- **Ready** publishes the whole translation unit as tokens, with comments
  removed. Token spellings borrow the request's file texts, so keep them alive
  and use `GetTokenSpelling`.
- **Failed** and **InvalidRequest** publish no tokens. The diagnostics and the
  read masks still describe what was found.
- **Read masks**: `SourceReadMask` and `ConfigurationReadMask` record which
  files and configuration values the source used. Build identity uses them as
  dependencies.
- **SDK headers**: `SdkHeaders` has one entry per request file. A file the
  preprocessor read whose bytes are exactly the renderer's generated
  `scene_shader.luslh` is `SdkHeader::SceneShader`; any edited copy is `None`.
  The checker trusts engine declarations for the
  [visibility-origin warning](../../architecture/shading-language.md#visibility-origin-warning)
  only from such a file. The match is a SHA-256 of files of the header's exact
  size, so recognition reads no extra files and links no renderer code.
- **Macro names**: `MacroNames` lists every macro name the source met: the
  configuration values, then the names of `#define` and `#undef`, including names
  later undefined. A repair uses it to avoid inserting a name that a macro may
  expand. It is empty unless the result is Ready.
- **Diagnostics** carry a stable code, a location and a message. For a token
  produced by macro expansion, `Location` is where it is spelled (inside the
  definition) and `ExpansionLocation` is the outermost macro use. `SpanBytes`,
  when nonzero, is the length of the authored text the finding covers from
  `Location`, such as a whole `hit.PositionWorld`; the language server reports it
  as the diagnostic's range.

Equal requests produce equal results on every host. Calls are reentrant and
keep no state.

## Directives and departures from C

| Directive | Behavior |
| --- | --- |
| `#include "path"` | Searches beside the including file, from the snapshot root, then below each `PreprocessRequest::IncludeDirectories` entry. Accepts only `.luslh` headers; Slang code is declared with `extern slang` instead. Paths cannot be absolute, use `\`, or leave the root. No `<path>` form |
| `#pragma once` | The only pragma; others are errors |
| `#define`, `#undef` | Object-like and function-like macros with C rescanning, `#` and `##`. Identical redefinitions are allowed. Not variadic |
| `#if`, `#elif` | int64 integer constant expressions with decimal and `0x` literals, `true`, `false` and `defined` |
| `#ifdef`, `#ifndef`, `#else`, `#endif` | As in C; no trailing tokens |
| `#error` | Fails with the directive's text |
| `#line` | Reserved for generated code |

Where LUSL differs from C:

- **An identifier left in a condition is an error.** C treats it as `0`, which
  hides misspelled option names.
- **`defined`, `#ifdef` and `#ifndef` must name a known macro**: a
  configuration value, or a macro defined or undefined earlier in the
  translation unit.
- **There is no unary `!`.** Write `defined(X) == 0` or use `#ifndef`.
- **Overflow and division by zero are errors** when the operand is evaluated.
  Operands that `&&`, `||` and `?:` skip are not evaluated.
- **No octal literals and no integer suffixes** in conditions.
- **No character literals.** Non-ASCII text is allowed only in comments and
  strings.

Macro expansion follows Dave Prosser's
["Complete macro expansion algorithm"](https://www.spinellis.gr/blog/20060626/x3J11-86-196.pdf)
(X3J11/86-196), with C99 placemarkers for empty `##` operands.

## Limits

`ludus/tooling/shader_language/limits.hpp` owns these bounds:

| Constant | Value | Bounds |
| --- | --- | --- |
| `MAX_FILE_TOKENS` | 1,048,576 | Tokens lexed from one file or configuration value |
| `MAX_OUTPUT_TOKENS` | 1,048,576 | Tokens in one translation unit |
| `MAX_INCLUDE_DIRECTORIES` | 16 | `PreprocessRequest::IncludeDirectories` |
| `MAX_INCLUDE_DEPTH` | 32 | Include nesting, counting the root |
| `MAX_CONDITIONAL_DEPTH` | 64 | `#if` nesting |
| `MAX_CONDITION_NESTING` | 64 | Nesting inside one condition |
| `MAX_MACROS` | 4,096 | Distinct macro names |
| `MAX_MACRO_PARAMETERS` | 32 | Parameters of one macro |
| `MAX_MACRO_EXPANSION_DEPTH` | 32 | Nested argument expansion |
| `MAX_MACRO_EXPANSIONS` | 262,144 | Expansions per translation unit |
| `MAX_SYNTHESIZED_BYTES` | 1 MiB | Spellings made by `#`, `##` and configuration values |
| `MAX_CONFIGURATION_VALUES` | 256 | Values per request |
| `MAX_CONFIGURATION_TEXT_BYTES` | 1,024 | One configuration name or value |
| `MAX_SYNTAX_NODES` | 2,097,152 | Syntax tree nodes per translation unit |
| `MAX_SYNTAX_DEPTH` | 64 | Statement and expression nesting in the parser; keeps the browser build within its stack |
| `MAX_SEMANTIC_TYPES` | 65,536 | Interned types, built-ins included |
| `MAX_SYMBOLS` | 1,048,576 | Symbols, built-in functions included |
| `MAX_FUNCTION_PARAMETERS` | 64 | Parameters of a function and arguments of a call |
| `MAX_TEMPLATE_PARAMETERS` | 8 | Type parameters of one template or concept |
| `MAX_SPECIALIZATIONS` | 256 | Template specializations per translation unit |
| `MAX_CONSTRAINT_DEPTH` | 32 | Nested concept applications while a constraint is evaluated |
| `MAX_BINDINGS` | 64 | Resource register slots per translation unit, including each array element; RHI pipeline layouts admit fewer (`rhi::RASTER_BINDING_COUNT`) |
| `MAX_VERTEX_ATTRIBUTES` | 16 | Vertex attributes of one vertex entry point, struct fields flattened; WebGPU and Vulkan guarantee 16, and the RHI admits 16 |
| `MAX_INTER_STAGE_VARIABLES` | 16 | Stage-interface varyings of a module, plus one for a fragment entry point's `: FrontFacing`; WebGPU's default `maxInterStageShaderVariables` |
| `MAX_COLOR_TARGETS` | 4 | Color targets one fragment entry point writes; Vulkan's guaranteed `maxColorAttachments` and the RHI's attachment limit |
| `MAX_ARRAY_LENGTH` | 1,048,576 | Elements of one array dimension |
| `MAX_DIAGNOSTICS` | 256 | Retained diagnostics; later ones are counted |
| `MAX_DIAGNOSTIC_MESSAGE_BYTES` | 256 | One message; longer ones are clipped |
| `MAX_IR_NODES` | 4,194,304 | Lowered IR nodes; fallthrough copies make it exceed `MAX_SYNTAX_NODES` |
| `MAX_GENERATED_HELPERS` | 65,536 | Generated Slang helpers per translation unit |
| `MAX_BYTE_ADDRESS_RECORDS` | 64 | `EmitOptions::ByteAddressRecords` names; more is an `invalid-request` |

Exceeding a limit is a diagnostic and a failed result, never truncated output.
The values will be measured against built-in content once shaders are ported in
L1e.

## Diagnostic codes

Codes are displayed as `LUSL` and four digits. `GetDiagnosticCodeName` returns
the name.

| Code | Name | Meaning |
| --- | --- | --- |
| LUSL0001 | `logical-not` | Unary `!` does not exist |
| LUSL0002 | `invalid-request` | Malformed request: path, root, configuration value or snapshot limit |
| LUSL0101 | `invalid-utf8` | A file is not UTF-8 |
| LUSL0102 | `invalid-character` | A byte that cannot start a token |
| LUSL0103 | `unterminated-comment` | `/*` without `*/` |
| LUSL0104 | `unterminated-string` | String without a closing quote on its line |
| LUSL0105 | `invalid-escape` | Escape other than `\\ \" \n \r \t` |
| LUSL0106 | `character-literal` | Character literals do not exist |
| LUSL0107 | `file-token-limit` | `MAX_FILE_TOKENS` exceeded |
| LUSL0201 | `unknown-directive` | Not a LUSL directive |
| LUSL0202 | `malformed-directive` | Missing or extra directive operands |
| LUSL0203 | `include-not-found` | No snapshot file matches |
| LUSL0204 | `include-not-header` | Included file is not `.luslh` |
| LUSL0205 | `invalid-include-path` | Absolute, `\`, empty component or outside the root |
| LUSL0206 | `recursive-include` | A file includes itself without `#pragma once` |
| LUSL0207 | `include-depth-limit` | `MAX_INCLUDE_DEPTH` exceeded |
| LUSL0208 | `macro-redefined` | Different redefinition without `#undef` |
| LUSL0209 | `configuration-modified` | `#define` or `#undef` of a configuration value |
| LUSL0210 | `reserved-macro-name` | `defined` used as a macro name |
| LUSL0211 | `variadic-macro` | `...` in a parameter list |
| LUSL0212 | `duplicate-macro-parameter` | Repeated parameter name |
| LUSL0213 | `stringify-not-parameter` | `#` not followed by a parameter |
| LUSL0214 | `paste-at-edge` | `##` at the start or end of a body |
| LUSL0215 | `invalid-paste` | `##` result is not one token |
| LUSL0216 | `macro-argument-count` | Wrong number of arguments |
| LUSL0217 | `unterminated-macro-invocation` | No closing `)` before the end of the file |
| LUSL0218 | `directive-in-macro-arguments` | A directive inside macro arguments |
| LUSL0219 | `undefined-identifier-in-condition` | Identifier left in a condition |
| LUSL0220 | `unknown-macro-name` | `defined` of an unknown name |
| LUSL0221 | `invalid-condition` | Not a valid condition |
| LUSL0222 | `condition-division-by-zero` | Evaluated division or modulo by zero |
| LUSL0223 | `condition-overflow` | Evaluated int64 overflow or shift out of range |
| LUSL0224 | `unterminated-conditional` | `#if` without `#endif` in its file |
| LUSL0225 | `unmatched-conditional` | `#elif`, `#else` or `#endif` without `#if`, or after `#else` |
| LUSL0226 | `error-directive` | `#error` reached |
| LUSL0227 | `unknown-pragma` | Pragma other than `once` |
| LUSL0228 | `line-directive` | `#line` is reserved |
| LUSL0229 | `conditional-depth-limit` | `#if` or condition nesting limit exceeded |
| LUSL0230 | `macro-expansion-limit` | Expansion count, depth or synthesized bytes exceeded |
| LUSL0231 | `output-token-limit` | `MAX_OUTPUT_TOKENS` exceeded |
| LUSL0232 | `macro-limit` | Too many macro names or parameters |
| LUSL0233 | `defined-from-expansion` | A macro produced `defined` in a condition |
| LUSL0301 | `unexpected-token` | A token the grammar does not allow; the message says what was expected |
| LUSL0302 | `assignment-in-expression` | Assignment, compound assignment, `++` or `--` inside an expression |
| LUSL0303 | `multiple-declarators` | More than one variable in one declaration |
| LUSL0304 | `later-phase-construct` | `dynamic` dispatch and generic structs, which later phases add |
| LUSL0305 | `keyword-as-name` | A keyword where a name is required |
| LUSL0306 | `c-style-cast` | `(Type)value`; write `Type(value)` |
| LUSL0307 | `expression-without-effect` | A statement that is not a call, assignment or `++`/`--`, or an empty `;` |
| LUSL0308 | `positional-after-named` | A positional argument after a named one |
| LUSL0309 | `unscoped-enum` | `enum` without `class` |
| LUSL0310 | `syntax-node-limit` | `MAX_SYNTAX_NODES` exceeded |
| LUSL0311 | `syntax-depth-limit` | `MAX_SYNTAX_DEPTH` exceeded |
| LUSL0312 | `positional-initializer` | A positional element in an initializer list, such as `{ a, b }`; build a struct with `{ .Name = value }`, or declare an array `= 0` and assign each element |
| LUSL0313 | `incomplete-argument-binding` | A named argument without its parameter name or its value, such as `queries <=>` |
| LUSL0401 | `formatted-source-limit` | The formatted text would exceed `shader_compiler::MAX_SOURCE_BYTES` |
| LUSL0501 | `unknown-name` | No visible declaration of the name; [HLSL spellings](#hlsl-spellings) name their LUSL repair |
| LUSL0502 | `unknown-type` | Not a built-in or declared type; [HLSL spellings](#hlsl-spellings) name their LUSL repair |
| LUSL0503 | `redeclaration` | A name declared twice in one scope, or a function signature defined twice |
| LUSL0504 | `type-mismatch` | A value of the wrong type; LUSL has no implicit conversions |
| LUSL0505 | `constant-out-of-range` | An untyped constant its target cannot represent exactly, or a constant index out of range |
| LUSL0506 | `invalid-literal` | Octal, suffixed or malformed numbers |
| LUSL0507 | `invalid-operands` | An operator its operand types do not define |
| LUSL0508 | `non-bool-condition` | A condition that is not a `bool` scalar |
| LUSL0509 | `not-assignable` | Assignment, `++`/`--` or a writable argument whose target is not assignable |
| LUSL0510 | `no-matching-overload` | No overload or built-in function accepts the arguments |
| LUSL0511 | `ambiguous-call` | Several overloads accept the arguments equally well |
| LUSL0512 | `unknown-named-argument` | A named argument that matches no parameter |
| LUSL0513 | `duplicate-argument` | A parameter bound twice |
| LUSL0514 | `missing-argument` | A parameter without argument that is not an input with a default; an [initialized output](#output-initializers) still needs its destination |
| LUSL0515 | `direction-mismatch` | An `out`/`inout` mark or a `=>`/`<=>` operator that does not match its parameter, `const` on an `out` or `inout` parameter, or an initializer on an `inout` one |
| LUSL0516 | `aliased-arguments` | Writable arguments that may overlap |
| LUSL0517 | `array-size-literal` | An array size written as a literal |
| LUSL0518 | `not-constant` | A constant expression is required, such as for an array size, an input default or an [output initializer](#output-initializers) |
| LUSL0519 | `invalid-array-size` | An array size that is not 1 to `MAX_ARRAY_LENGTH` |
| LUSL0520 | `unknown-member` | No such field, method or swizzle |
| LUSL0521 | `invalid-initializer` | A designated initializer without a struct target, or with an unknown or repeated field; misplaced bodies and initializers in `extern slang`; an [output initializer](#output-initializers) that is `= void` or whose declaration has no body |
| LUSL0522 | `invalid-zero-initializer` | `= 0` on an opaque type |
| LUSL0523 | `invalid-return` | A return that does not match the function; `break`/`continue` outside a loop |
| LUSL0524 | `invalid-top-level-variable` | A top-level variable that is neither `static const` nor `groupshared` |
| LUSL0525 | `static-assert-failed` | A false `static_assert` |
| LUSL0526 | `invalid-attribute` | An unknown attribute, or wrong arguments or target |
| LUSL0527 | `invalid-semantic` | An unknown or misplaced system-value semantic |
| LUSL0528 | `invalid-switch` | A non-integer selector, or a repeated or non-constant label |
| LUSL0529 | `constant-overflow` | Constant arithmetic that overflows or divides by zero |
| LUSL0530 | `not-callable` | A call of something that is not a function or type |
| LUSL0531 | `unsupported-construct` | A construct of a later phase, such as type arguments |
| LUSL0532 | `void-value` | The result of a `void` call used as a value |
| LUSL0533 | `invalid-construction` | A construction or conversion with the wrong arguments |
| LUSL0534 | `undefined-function` | A function declared but never defined |
| LUSL0535 | `checker-limit` | Too many types, symbols or arguments |
| LUSL0541 | `use-before-assignment` | A variable read, or written in part, before it is assigned on every path |
| LUSL0542 | `out-parameter-not-assigned` | An `out` parameter may be unwritten at a return |
| LUSL0543 | `missing-return` | A function with a return type can reach its end |
| LUSL0544 | `recursion` | A function calls itself, directly or indirectly |
| LUSL0545 | `groupshared-initializer` | A `groupshared` variable not declared `= 0` or `= void` |
| LUSL0546 | `reserved-name` | A name the generated Slang cannot declare: a Slang keyword such as `let` or `this`, or a name starting with `_lusl` or `__` |
| LUSL0547 | `missing-requirement` | A struct or extension does not provide a method or constant an interface it conforms to requires |
| LUSL0548 | `template-deduction` | A template parameter that no parameter's type names, or call arguments that do not satisfy the template's constraints |
| LUSL0549 | `invalid-constraint` | A malformed concept or constraint, an `if constexpr` condition that is not a constant bool, templates whose constraints do not order, or a specialized template called with template parameters |
| LUSL0550 | `specialization-budget` | A call needs more template specializations than `CheckOptions::SpecializationBudget` allows; the message names the template and both repairs |
| LUSL0551 | `invalid-stage-interface` | A vertex or fragment entry point whose attributes, stage interface or outputs break the layout rules, such as a missing `: ClipPosition`, two stage-interface structs in one module, or one struct in two roles |
| LUSL0552 | `non-uniform-derivative` | `Sample`, `SampleCmp`, `Gather`, `ddx`, `ddy`, `fwidth`, or a call of a function that performs one, in non-uniform control flow; the message names the deciding line, the varying value and the repair |
| LUSL0553 | `non-uniform-argument` | A varying argument for a `uniform` parameter |
| LUSL0554 | `invalid-uniform-parameter` | `uniform` on an `out` or `inout` parameter, or on an entry point's parameter |
| LUSL0555 | `space-mismatch` | Values of two coordinate spaces combined, assigned, passed or returned, or a matrix applied outside its source space; the message names both spaces and suggests a repair |
| LUSL0556 | `invalid-space` | A space argument that names no `space`, the wrong number of spaces, or a tag on a type that cannot carry spaces |
| LUSL0557 | `invalid-atomic` | An `Interlocked` call whose destination is not an `int32` or `uint32` element of an `RWStructuredBuffer` or `groupshared` variable, a marked destination, or an original value that is not an `out` argument of the destination's type |
| LUSL0558 | `atomic-storage-access` | Atomic storage used by a compound assignment, `++`/`--`, an `out`/`inout` argument, or as a whole array or buffer |
| LUSL0559 | `non-uniform-barrier` | A `barrier` statement, or a call of a function that reaches one, in non-uniform control flow; the message names the deciding line and the varying value |
| LUSL0560 | `invalid-barrier` | A vertex or fragment entry point that reaches a `barrier` statement |
| LUSL0561 | `surface-visibility-origin` | **Warning** in every style setting: `TestVisibility` starts at the raw `PositionWorld` of an intact engine surface hit, which can hit the same triangle; pass `receiver = hit` instead, or keep an explicit origin if intended. A [fix](#fixes) makes that change where it is proven safe. Only the SDK's own scene header is recognized; see [the warning's rules](../../architecture/shading-language.md#visibility-origin-warning) |
| LUSL0562 | `unnamed-argument` | A positional argument of a call with an `out` or `inout` parameter, under the [directional rule](#argument-rules) |
| LUSL0563 | `legacy-argument-mark` | `name = out value` or `name = inout value` under the [directional rule](#argument-rules) |
| LUSL0564 | `legacy-argument-name` | A label that keeps the `out` or `inout` prefix its parameter dropped, such as `outRadiance => result` for `radiance`, under the [directional rule](#argument-rules) |
| LUSL0601 | `naming-style` | A name that breaks the naming rules (style) |
| LUSL0602 | `bare-bool-operand` | A `bool` used directly as a condition or `&&`/`||` operand (style) |
| LUSL0701 | `extern-slang-not-found` | The file an `extern slang` block names is not in the snapshot |
| LUSL0702 | `lowering-limit` | The generated Slang would exceed `shader_compiler::MAX_SOURCE_BYTES`, or lowering exceeds `MAX_IR_NODES` or `MAX_GENERATED_HELPERS` |
| LUSL0703 | `byte-address-record-access` | An access to a [byte-address record](#byte-address-records) with no byte-address spelling: an `Interlocked` destination, or a write through an index of a matrix or swizzle |

## Parsing

`Parse` (in `syntax.hpp`) turns a Ready preprocessing result into a syntax tree.
Each node has a `SyntaxKind`, its principal token, the range of tokens it
covers, and its children. The header documents every kind's children and their
order; later stages rely on that order.

```cpp
#include <ludus/tooling/shader_language/syntax.hpp>

bool ParseShade(const language::PreprocessRequest& request, const language::PreprocessResult& preprocessed,
                language::SyntaxTree& outTree) noexcept
{
    return language::Parse(request, preprocessed, outTree) == language::Status::Ready;
}
```

The grammar covers L1 LUSL:

| Area | What parses |
| --- | --- |
| Declarations | Variables with `static`, `const` or `groupshared`, arrays and `= void`; functions with `in`, `out` and `inout` parameters, `const` input parameters, semantics, input defaults and output initializers; `struct` with fields, `static const` members, methods and a base list (`struct Paint : Material`); `interface` with method and constant requirements; `extension Type : Interface { ... }`; `template <Interface T>`, `template <Concept T>` and `template <typename T> requires constraint` functions; `concept Name<T> = constraint;`; `if constexpr`; conformance tests `(T : Interface)` and concept applications `Concept<T>`; `enum class` with an underlying type; `extern slang "path" { ... }`; `static_assert`; attribute lists such as `[stage(compute), threads(8, 8, 1)]` |
| Types | Names, scoped names (`A::B`) and type arguments (`Texture2D<float32x4>`, `Outer<Inner<T>>`) |
| Statements | Blocks, assignments and compound assignments, `++` and `--`, call statements, `if`/`else`, `for`, `while`, `do`/`while`, `switch` with `case`, `default` and `[[fallthrough]]`, `break`, `continue`, `return`, `discard` |
| Expressions | C precedence, `?:`, unary `+ - ~`, calls, member access, indexing, scoped names, named arguments (`ray = r`, `radiance => result`, `queries <=> state`), call-site marks (`out radiance`), designated initializers (`{ .A = a, .B = b }`) |

Parsing enforces LUSL's syntactic rules:

- one declarator per declaration;
- assignment, `++` and `--` only as statements, so `if (a = b)` cannot compile;
- no unary `!`;
- no C casts;
- positional arguments before named ones;
- `=>` and `<=>` only after an argument's parameter name, and both sides of
  every named argument, also when they have the same name;
- only calls, assignments and `++`/`--` as statements;
- braced bodies for every `if` (including `if constexpr`), final `else`, `for`,
  `while` and `do` after preprocessing. Conventional `else if` chains and the
  terminating `while (condition);` of `do`-`while` are accepted, and `switch`
  clause rules are unchanged. A missing `{` is `LUSL0301` under every style
  setting (`strict`, `warn` and `off`), points at the first body token, names
  the construct, tells you to wrap the body in `{ ... }` and recovers for later
  diagnostics. The Editor Tree-sitter grammar enforces the same rule.

See [control-flow blocks](../../architecture/shading-language.md#control-flow-blocks)
for the design and examples.

### Brace copied shaders

Render graph shaders created from a template belong to your project, so an SDK
update does not change them. Copies made before the built-in templates gained
braces still contain bodies such as this one:

```c
if (light.HasSample == false)
    return float32x3(0);
```

They now fail to compile with `LUSL0301` until each body is wrapped in braces.
To update a project:

1. Commit or back up the package, then save and close its graph in the Editor.
2. For a copied ReSTIR DI graph, preview
   [`render-graph update-template`](../../development/render-graph-restir-templates.md#use-the-built-in-restir-di-template).
   It replaces the initial-sampling callback if you have not edited it, along
   with the helpers that callback needs. It does not update other shaders.
3. For any other shader you have not edited, create the same template in an empty
   directory with the updated SDK's `ludus render-graph new` and compare the two
   packages. Copy a file only if braces and indentation are its only differences.
4. In shaders you have edited, wrap each body by hand. Keep an `else if` chain as
   it is and give each arm its own block. Put a comment that belongs to the body
   inside the block.
5. Run `luslc format --write` on the edited files, then rebuild the graph.

Check a body that crosses a preprocessor directive in every variant. Here the
block starts after `#endif`, so it is balanced whether or not `HAS_TINT` is set:

```c
#if HAS_TINT != 0
    if (useTint == true)
    {
        color = tint;
    }
    else
#endif
    {
        color = float32x3(1);
    }
```

The formatter preserves code tokens and cannot add missing braces. Indentation
does not show what a body contains either: in an unbraced `if` followed by two
indented statements, only the first is conditional. Wrap just that statement to
keep the current behavior.

`dynamic` dispatch and generic structs are reported as later-phase constructs.
After an error the parser skips to the next statement or declaration and
continues, so one request reports several independent errors. A Failed tree is
still published, with Error nodes where tokens were skipped, for editors; later
stages consume only a Ready tree.

Types, names, literal values and the remaining rules (conversions, the zero
rule, definite assignment, named-argument binding, style rules) belong to the
checker (L1c).

## Formatting

`FormatSource` (in `formatter.hpp`) formats one source file in the repository's
style: four-space indentation, braces on their own lines, indented `case`
labels, single spaces around binary operators, `{ .A = a }` initializers, and
directives indented after `#` by their conditional depth.

An initializer list that spans lines follows the repository's C++ rule. `=`
ends the line, and `{` and `};` align with the statement. Members are indented
one level, one per line, as written:

```c
RasterVarying result =
{
    .PositionClip = positionClip,
    .Color = value.Color,
};
```

The Ludus preset packs complete call arguments from left to right at 120
columns. It tries a compact call first, then aligns continued arguments under
the first argument. For a direct assignment it also tries a line break after
`=`. Fewer overflows win, then fewer lines, then an inline assignment.
When the alignment would exceed 80 columns, the formatter prefers a shallower
continuation. A nested call splits only when its entire argument cannot fit.
See [SampleKnife at the width boundary](../../architecture/shader-formatting.md#the-authoring-test).

A call whose named arguments start their own lines aligns the `=` characters of
their operators, so the names, directions and values read as columns:

```c
return RejectKnifeSample(
    queries <=> queries, // updated
    reason   = SCENE_FAILURE_INVALID_ARGUMENT);
```

Both sides stay explicit, also when they match. The formatter drops optional
padding if the group would exceed the limit.

With a nonzero column limit, the printer aligns consecutive declarations,
field semantics and assignments. A blank line, comment or directive ends the
group. Short signatures stay compact. Wrapped signatures put each parameter
on its own line with columns for qualifiers, types and names. The printer
drops padding when the group would exceed the limit.

Long conditions use leading logical operators. A wrapped `for` header
puts each clause on its own line. Math breaks at weaker operators first,
and a chain can break before a method or field while indexing and swizzles
stay attached. Wrapped attributes keep their original brackets.

A matrix constructor with one argument per scalar position uses one line
per row, even for a small matrix. The formatter recognizes built-in names
and counts arguments without resolving their types. Conversions and shorter
vector-based lists use ordinary call packing. For example, the two rows
of this rectangular matrix retain their input order.

```c
x = float32x2x3(  1, -20, 300,
                -40,   5,  -6);
```

See the [preset examples](../../architecture/shader-formatting.md#reading-the-output)
for conditional expressions, method chains and signatures.

**Protect a layout.** Put a control on its own line before the code. The
formatter recognizes controls before planning any calls, even in inactive
branches. A string, a trailing comment or a macro continuation cannot act as a
control.

```cpp
// lusl-format off
float32 a    = 1;
float32 beta = 2;
// lusl-format on

// lusl-format skip
void Retain(){Work();}

// lusl-format keep
void Compact(){Work();}
```

The region between `off` and `on` and the complete statement or declaration
following `skip` retain their bytes. Use `keep` for the same unit when only
the line breaks matter. The formatter can still fix spacing and indentation.
Remove a nested or unmatched marker, supply the missing partner or complete
the following unit at the reported location. No partial edit is published.

**Comments and directives.** The preset reflows standalone `//` and `///`
prose to the column limit. A documentation section starts with a blank
`///` line between sections. Consecutive `@param` descriptions share a column
and wrapped lines continue there. Leave two spaces at the end of a line to
request a hard break. The formatter conservatively skips groups containing
lists, tables, diagrams, fences, URLs or unfamiliar tags. Block comments keep
their spelling. Trailing line comments stay attached to their argument or
statement with a two-space gap and align on adjacent lines when they fit.

The printer first verifies every token including comments. After reflow it
checks the ordered words, punctuation, tags and prefix kind of each changed
group between the same code tokens. Other comment and code spellings must
still match exactly. Set `ReflowComments: Never` for whitespace-only edits.
Formatting the result again produces no edits.

**Current limits.**
- A comment, blank line or directive inside a list prevents repacking across it. Calls
  within each conditional branch can still format independently.
- Indivisible tokens, protected text and expressions without a supported
  break can exceed the limit. Code token spelling never changes. The printer
  rejects nesting beyond 64 delimiters and output beyond 4 MiB.
- Layout counts Unicode scalars in the source. Common combining accents and
  variation selectors have zero width, CJK and common emoji take two columns.
  This deterministic approximation does not depend on the editor font.
- Includes retain their order. The printer indents after `#` by conditional
  depth independently of code. It aligns adjacent single-value object macros
  when they fit. Function-like headers, replacement lists, token pasting and
  escaped continuations keep their spelling and internal spacing. If a local
  definition uses stringification, local macro arguments also retain spacing.
  Formatting does not expand includes to discover external macro definitions.
- A source that does not lex, such as one with an unterminated comment, is not
  formatted.

On success, `FormatResult::Edits` describes each changed gap or prose group in
original UTF-8 byte coordinates. Apply edits in reverse order using the
replacement slices of `Text`. `ProtectedSpans` locates verbatim ranges and
unchanged comment and directive tokens. A failed request produces neither edits nor formatted
text.

### Format a selection or statement

`FormatSelections` formats the parts of a source that carets and selections
name, and leaves every other line as written. Ranges are UTF-8 byte offsets.
Controls apply before range selection. A range changes whitespace only,
including the gap before a trailing comment. Use Format Document to reflow
standalone paragraphs, which can change the number of comment lines.

- A caret formats the smallest complete statement, member or declaration around
  it. A caret in blank space between statements is refused.
- A selection must hold complete statements, members or declarations. Blank
  space at either end does not matter.
- Several ranges are resolved together. If one is refused, nothing changes.
- Code layout follows the whole document. A
  declaration in an aligned group therefore takes the group's columns, even
  while its neighbors are not aligned yet.

A refusal says why, names the range, and gives the enclosing statement and
declaration as ranges that would format. The editor and `luslc` offer those
extents as repairs; neither expands a selection on its own.

A unit needs balanced brackets. When the branches of an `#if` repeat a bracket,
as `ShadeMaterialTerms` in `renderer_lit.luslh` does, a selection of that whole
function is refused. Statements inside it and the whole document still format.

`FormatSlangSelections` applies the same rules to Slang. It takes the source and
the whole document as clang-format laid it out, and copies only the space inside
the selected units. Comments keep their text. The second text must hold the same
tokens, comments and directives; anything else is refused.

### Inspect project formatting

Run `luslc format --root Project --show-style Shaders/Water/Foam.lusl` with
the same project root the editor opens. The command reads the project without
writing it. It prints the preset version and each assignment in application
order, with the file and one-based line. Line zero means a built-in default.
The last compatible or translated assignment wins. Protected, inapplicable
and unsupported requests leave the previous value in force. The command also
inspects Slang sources, which [clang-format formats](#format-slang).

For example, put this in `Project/.lusl-format` to give the project two-space
blocks while keeping the remaining Ludus defaults.

```yaml
BasedOnStyle: Ludus
IndentWidth: 2
```

A nearer `.lusl-format` starts over unless it says
`BasedOnStyle: InheritParentConfig`. Use `BasedOnStyle: InheritClangFormat`
to import the nearest explicit `.clang-format` within the project. Use the
LLVM base or inherit a parent in the imported file. Common settings apply
before the C++ section. See the [inheritance example and preset](../../architecture/shader-formatting.md#configuration-resolution)
for nested mappings and the shader-specific options.

The editor, language service and CLI use the same `ResolveFormatStyle` in
`format_style.hpp`. Preset version 4 applies `IndentWidth`,
`ContinuationIndentWidth`, `TabWidth` and `PPIndentWidth` (1–32 spaces),
`ColumnLimit` and `Ludus.Wrapping.MaxAlignmentColumn`. Set `ColumnLimit: 0`
to keep authored breaks and disable automatic wrapping, declaration alignment,
matrix grids and paragraph reflow. The repository also
retains its existing one-space trailing gap and disables comment reflow and
alignment of trailing comments and macros until package migration. Set
`MaxEmptyLinesToKeep: 0` to remove optional blank lines. The preset caps them
at one. See the [control names and comment options](../../architecture/shader-formatting.md#comments-and-protected-regions)
for the protected layouts. For a preview outside that policy, copy a
source to an empty project and run `luslc format --root Project sample.lusl`.
Other settings remain available for inspection.
A configuration error stops formatting of that source. Correct the indicated
file and line and request formatting again. The resolver rereads searched
paths on demand, including missing candidates. A virtual file uses its
authored path and an untitled buffer uses Ludus.

#### Preview a shader style in the editor

Open a LUSL or Slang shader and choose **Shader Formatting** from its context
menu or the command palette. Both the Ludus and VS Code keymaps bind it to
**Ctrl+Alt+I** (**Cmd+Option+I** on macOS). The inspector takes a snapshot
of the open draft, including unsaved text. If the source changes or the view
switches documents, reopen the inspector for a fresh snapshot.

1. Filter **Inspect** by property name. Read the effective value and its
   origin. Select the row to see the assignments from nearest to oldest,
   including ignored settings and their explanations. In the example below,
   the local four-space indent wins over two spaces from the project root.
2. Choose an example, **Current draft** or **Selection**. Select complete
   statements before opening the inspector. The selection preview keeps the
   surrounding source for context. Switch between **Before**, **After** and
   **Diff**. The diff shows one replacement from the first to the last
   changed line. Preview never changes shader text.
3. Choose a base, or enter a value and press **Override**. **Reset** removes
   the selected local assignment. Inspect or edit the staged file in
   **Local YAML**. If a setting fails, the error names the repair and the
   last successful preview stays visible. Undo the edit there or correct
   the indicated value.
4. **Apply** writes the shader directory's `.lusl-format` when the draft
   changed. If the directory has no file, it starts with
   `InheritParentConfig` so you can override a read-only parent. An
   existing local file must be writable. After a conflict, **Export
   overrides** to preserve your work, then **Reload from disk** and
   reapply the intended edits. **Cancel** discards unapplied changes.

**Export overrides** saves the staged local layer, including its base.
**Export expanded** saves resolved values with a Ludus base. Choose a
separate YAML file for either export. Neither includes personal trigger
preferences. Apply stores those per language on this device. Automatic
execution is tracked separately in [SF7](https://github.com/The-Ludus-Project/Ludus/issues/4197).
Slang previews require the desktop adapter described below.

![The shader style inspector shows the local and inherited indent widths alongside the example diff.](shader-style-inspector.png)

#### Format Slang

Slang keeps using the pinned clang-format, never the LUSL printer. The editor's
**Format Document** and **Format Selection or Statement**, the repository checks
and the installed SDK run the same adapter, `ludus_tools/slang_format.py`, so they give the same result. From an
SDK, use its copy. It needs Python 3.10 or later and finds the SDK's `luslc`.

```bash
python3 <sdk>/lib/cmake/Ludus/render_graph/ludus_tools/slang_format.py --root Project --check Shaders/Water.slang
```

`--write` replaces the files, and without either option the result is printed.
`--range OFFSET:LENGTH` formats the statements in that UTF-8 byte range of one
file, by the [selection rules](#format-a-selection-or-statement). Length zero is
a caret. Repeat the option for several ranges. This formats one statement:

```bash
python3 <sdk>/lib/cmake/Ludus/render_graph/ludus_tools/slang_format.py --root Project --write --range 1840:0 Shaders/Water.slang
```

`--clang-format` chooses an executable. Without it the adapter uses
`clang-format-23` or `clang-format` on `PATH` and checks the version. When
several files are listed, a file that cannot be formatted is reported and left
unchanged, and the exit code is 1.

The style is the first of these that applies.

1. The nearest `.lusl-format` up to the root, as resolved above.
2. The nearest `.clang-format` up to the root, used as written.
3. The [Ludus preset](../../architecture/shader-formatting.md#preset-examples).

To keep Slang on a `.clang-format` when a `.lusl-format` also covers it, hand
Slang back with this option. The default is `Shader`.

```yaml
BasedOnStyle: Ludus
Ludus:
  Slang: {StyleSource: ClangFormat}
```

Whatever the style says, the adapter keeps every token, the include order,
qualifier order, attributes such as `[noinline]` and `spirv_asm` blocks. It
changes only the space between tokens, and refuses a result that would do more.
Three cases need attention.

- **A shader rule clang-format lacks.** Setting a `Ludus` layout option such as
  `Ludus.Wrapping.NestedCalls` reports the option's file and line with the
  nearest clang-format option. `Ludus.Inheritance.UnsupportedOptions` turns the
  warning off (`Ignore`) or into an error (`Error`).
- **Override comments.** `// lusl-format off` and `// lusl-format on`, or the
  project's own markers, keep a region as written. So do clang-format's. The
  `skip` and `keep` markers are unavailable for Slang and stop with an error.
- **Generated Slang.** A file whose leading comment says it is generated is
  skipped. Change its source instead.

Unbalanced braces stop with the line of the brace. Complete the code and format
again, or put the marked region between `off` and `on`.

#### Style file limits

The resolver accepts UTF-8 block mappings with space indentation, single-line
flow mappings, simple scalars, quoted strings without escapes and column
lists in brackets or indented with dashes. Use one mapping in a shader file and separate clang language
sections with `---`. Duplicate keys, tags, anchors, aliases and merge keys
are rejected. The workspace root can have symlink ancestry. Under it, use
regular files and directories without symlinks, as required by the
[filesystem](../../architecture/filesystem.md). The search admits 64
candidate paths and 16 files of up to 64 KiB each. A file can have eight
mapping levels, 32 sections and 1,024 entries. The combined history holds
1,024 properties and at most 32 diagnostics. Dotted names take up to 128
UTF-8 bytes and values up to 256.

## Checking

`Check` (in `semantic.hpp`) takes the Ready preprocessing and parsing results
and optional `CheckOptions`, and produces a `SemanticModel`:

- **interned types**;
- **symbols**: variables, parameters, functions, structs, fields, enums,
  enumerators and built-in functions;
- **per-node facts**:
  - each expression's type;
  - the symbol each name, member, call and declaration refers to;
  - the parameter each argument binds to;
  - how each call is lowered (function, method, built-in, construction or
    conversion);
  - the value of each integer or boolean constant.

```cpp
#include <ludus/tooling/shader_language/semantic.hpp>

bool CheckShade(const language::PreprocessRequest& request, const language::PreprocessResult& preprocessed,
                const language::SyntaxTree& tree, language::SemanticModel& outModel) noexcept
{
    return language::Check(request, preprocessed, tree, outModel) == language::Status::Ready;
}
```

### Names and declarations

- **C order:** a name is visible after its declaration. A function may be
  declared with `;` and defined later. A LUSL function that is never defined is
  an error; functions in `extern slang` blocks have no body.
- **Overloads:** functions with the same name and different parameter types are
  overloads. Inner scopes may shadow outer names; one scope cannot declare a name
  twice.
- **Structs:** fields may have constant defaults. Methods read fields by name
  and may call any method of their struct. Assigning a field, or calling a
  mutating method, requires the method to be `[mutating]`. A struct cannot
  contain itself.
- **`enum class`:** the underlying type is an integer scalar. Enumerators number
  from zero or take constant values, and are named as `Mode::On`.
- **`const` locals:** a function-local `const` binds any well-typed value
  read-only, including a scalar or a struct a call returns, as in
  `const LightSample sample = SampleIncidentLight(scene, receiver);`. The
  initializer runs once each time execution reaches the declaration. A `const`
  needs an initializer that produces a value, so a missing initializer or
  `= void` is an error. Assigning the local, one of its fields, elements or
  components, incrementing it, calling a `[mutating]` method on it, or passing
  it or a subobject as `out` or `inout` is `not-assignable`; reads and value
  copies are allowed. A local initialized by a constant expression is itself a
  constant expression and may size an array or decide a `static_assert`; a
  runtime-initialized local, or one built from it, may not (`not-constant`).
  `static const`, at any scope, still requires a constant initializer. The local
  keeps its initializer's uniformity and coordinate spaces
  ([design](../../architecture/shading-language.md#runtime-const-locals)).
- **`const` parameters:** `const` before an input parameter, as in
  `float32x3 Shade(const float32x3 normalWorld)` or `const in uniform uint32 mode`,
  makes the function's copy read-only with the same rules as a `const` local:
  writing it or a subobject, calling a `[mutating]` method on it, or passing it
  as `out` or `inout` is `not-assignable`. `const` with `out` or `inout` is
  `direction-mismatch`, with a fix that removes `const`. A `const` after the
  direction or `uniform` gets a fix that moves it to the front. `const` is not
  part of the signature: it does not make an overload, and declarations,
  definitions and interface requirements match with or without it. An
  unmarked parameter and an `in` parameter match as well. Lowering
  emits an ordinary `in` parameter
  ([design](../../architecture/shading-language.md#const-parameters)).
- **Top-level variables** are `static const` (with a constant initializer),
  `groupshared`, or [resource bindings](#resources-and-bindings). Other globals
  come from render-graph bindings or `extern slang` blocks.
- **`extern slang "path" { ... }`** declares Slang functions, constants and
  structs. `struct Name;` declares an opaque type that LUSL can pass around but
  not look inside or zero.
- **`extern slang { ... }`**, without a path, declares what the including Slang
  code provides, such as the types a render-graph wrapper defines before it
  includes a callback. Lowering writes no `#include` for it.
- **Variables in `extern slang` blocks** (`Material material;`) are uniforms
  the Slang side declares, such as render-graph bindings. They are read-only:
  assigning one, a field or element of one, or passing it as `out` or `inout`
  is `not-assignable`. Copy it into a local to change the value.
- **Extern structs and the zero rule:** `= 0` and designated initializers of an
  extern struct set only the fields LUSL declares. Declare every field when
  either is used.
- **Reserved names:** declarations keep their names in the generated Slang, so
  a LUSL name cannot be a word Slang reserves (`let`, `var`, `this`, `import`,
  `typealias`, ...) or start with `_lusl`, which generated helpers use, or
  `__`. Names inside `extern slang` blocks are exempt.

### Types, constants and conversions

| Rule | Behavior |
| --- | --- |
| Built-in types | `bool`, `int16`, `uint16`, `int32`, `uint32`, `int64`, `uint64`, `float16`, `float32`, `float64`, vectors `float32x3` and matrices `float32x4x4`, plus the exact aliases `float`, `int`, `uint`, `half`, `double`, `float3`, `bool2`, `float4x4` and so on |
| No implicit conversions | Values convert only through a call such as `float32(count)`, `uint32x3(v)`, `uint32(mode)` or `Mode(word)`; `bool` and numbers never convert |
| Untyped constants | Literals and constant expressions have no type until they meet a target. An integer constant converts to an integer type that holds it, or to a float type that represents it exactly; a floating constant converts to float types only. A constant never spreads into a vector implicitly |
| Literals | Decimal and `0x` hexadecimal integers, floating literals such as `1.5`, `.5`, `1.` and `2e-3`; no octal and no suffixes |
| Integer constant folding | Exact int64 arithmetic, so `1 / 2` is `0`; overflow and division by zero are errors, and a typed result must fit its type |
| Zero rule | The literal `0` initializes or assigns a value of any type except an opaque one, zero-filling it: `Hit hit = 0;`, `v = 0;`, field defaults |
| Array sizes | A positive integer constant written as a name or expression, never a bare literal: `float32 w[COUNT];` |
| Conditions | `if`, `while`, `for`, `do` and `?:` take a `bool` scalar; `if (count)` is an error, `if (count != 0)` is not |

**Operators:**
- Arithmetic takes matching numeric operands, or a vector or matrix with a scalar
  of its element type.
- `*` between a matrix and a vector or matrix is the linear-algebra product with
  column vectors. `vector * matrix` is an error.
- `&&` and `||` take `bool`; bitwise operators take integers.
- Comparisons yield `bool`, or `boolxN` for vectors.

**Constructions:**
- Vectors build from components of their element type, or splat one scalar:
  `float32x4(v, 1)`, `float32x3(1.0)`.
- Matrices build from rows or from every component.
- Structs use designated initializers, such as `{ .PositionWorld = p }`, whose
  omitted fields take their default or zero.
- Arrays have no initializer list. Declare the array `= 0` and assign each
  element: `float32x3 corners[CORNER_COUNT] = 0;` then `corners[0] = a;`.
  A positional list such as `{ a, b }` is LUSL0312.

### Calls

A named argument states its parameter's direction with its operator
([design](../../architecture/shading-language.md#directional-argument-bindings)):

```c
bool hasHit = TraceRadiance(scene = scene, ray = ray, radiance => radiance);
FailSceneQuery(queries <=> queries, reason = SCENE_FAILURE_INVALID_ARGUMENT);
```

| Parameter | Named argument | Older forms, rejected by default |
| --- | --- | --- |
| `in` | `name = value` | A positional value, when another parameter is writable |
| `out` | `name => destination` | `out destination`, `name = out destination` |
| `inout` | `name <=> state` | `inout state`, `name = inout state` |

A call whose selected function has an `out` or `inout` parameter names every
argument it supplies. A call with inputs only may stay positional, as in
`length(positionWorld.xz)`.

- **Binding:** positional arguments bind first, then named ones. Each parameter
  binds once. Only inputs with constant defaults may be omitted. An output
  needs its destination even when it declares an
  [initializer](#output-initializers).
- **Overload choice:** among the overloads that accept the arguments, the one
  needing the fewest constant adaptations wins. A tie is an ambiguity error.
  Overloads must differ in parameter types: two that differ only in
  directions are a redeclaration, because call-site marks do not take part in
  the choice. Two that differ only in parameter `const` are a redeclaration
  too.
- **Writable arguments:** an `out` or `inout` parameter needs the matching
  operator or mark on its argument, and an input parameter takes `=` or no
  mark. The direction is checked after the overload is chosen. The argument
  must be assignable.
- **Evaluation order:** arguments are evaluated once each, in the order
  written, whichever order the parameters have. This includes the indices of a
  destination.
- **Aliasing:** two writable arguments of one call may not overlap. Distinct
  fields, distinct constant indices and disjoint swizzles are separate;
  run-time indices are assumed to overlap.

#### Output initializers

An `out` parameter of a function or method with a body may declare the value it
holds when the body starts
([design](../../architecture/shading-language.md#output-parameter-initializers)):

```c
static const uint32 NO_TRIANGLE = 0xffffffff;

bool TryFindTriangle(in float32 distance, out uint32 outTriangle = NO_TRIANGLE, out float32 outWeight = 0)
{
    if (distance < 0.0)
    {
        return false;
    }
    outTriangle = 3;
    outWeight = 1.0 / (1.0 + distance);
    return true;
}
```

- **Value:** a constant expression of the parameter's type, or the literal `0`
  for a type that [has a zero](../../architecture/shading-language.md#zero-initialization).
  Structs also take a designated initializer with constant fields. LUSL
  converts nothing implicitly, as in a variable declaration.
- **On entry:** the compiler assigns each initialized output, in declaration
  order, before the first statement. The body may read it at once, and every
  return copies out what it holds. An early failure returns the initializer; a
  failure after a write returns that write.
- **At the call:** nothing changes. The caller supplies a writable destination,
  and overload choice ignores the initializer. The function replaces the
  destination's old value.
- **Bare outputs** in the same signature must still be
  [assigned on every path](#flow-rules).
- **Repeated declarations:** write the initializer on the definition. An
  earlier declaration without a body cannot have one.
- **Runtime values and publishing together:** move only constant entry values
  into the signature (such as `NO_TRIANGLE` and `0` in `TrySelectEmissiveTriangle`
  or `drawnCandidate = 0` in `AuthoredEmitterProposal::TrySample`). Keep
  runtime computations (such as a drawn `ticket` or an input-derived ray origin)
  in the body. Because returning `false` never rolls back an earlier write,
  compute fallible results in locals and assign the outputs together after the
  last possible failure:

```c
bool TrySelectEmissiveTriangle(in uint32 total, in uint32 ticket,
                               out uint32 triangle = NO_TRIANGLE, out float32 pmf = 0)
{
    if (total == 0 || ticket >= total)
    {
        return false;
    }
    uint32 selectedTriangle = ticket;
    float32 selectedPmf = 1.0 / float32(total);
    triangle = selectedTriangle;
    pmf = selectedPmf;
    return true;
}
```

| Rejected | Diagnostic | Repair |
| --- | --- | --- |
| `out float32 x = scale`, where `scale` is another parameter, a resource or a call | `not-constant` | Assign it at the start of the body |
| `inout float32 x = 0` | `direction-mismatch` | Remove the initializer (offered as a fix), or make the parameter `out` |
| `out float32 x = void` | `invalid-initializer` | Remove the initializer (offered as a fix) |
| Any initializer in an `interface`, `extern slang` or bodyless declaration | `invalid-initializer` | Remove it there (offered as a fix); write it on the LUSL definition |
| A constant of another type | `type-mismatch` | Write a constant of the parameter's type |

A plain `template <typename T>` parameter knows no zero of `T`, so `out T x = 0`
is `invalid-zero-initializer` there. A specialized template checks the
initializer for each concrete type.

#### Argument rules

`CheckOptions::Arguments` (`luslc --argument-bindings`) selects how calls with
writable parameters are written. It is a language rule, so its errors do not
depend on the style setting.

- **`ArgumentRule::Directional`** (the default) is the rule every graph build,
  the Editor and the shader worker use. When the selected function has an `out`
  or `inout` parameter, every argument the call supplies is named
  (`unnamed-argument`) and the operator alone states its direction
  (`legacy-argument-mark`). [Parameter names](#style-rules) have no direction
  prefix, and a label is the parameter's current name (`legacy-argument-name`).
  Calls with inputs only stay positional or named.
- **`ArgumentRule::Compatible`** also accepts the older forms in the table. Use
  it to read or compare sources from before the rule. A label and an authored
  parameter may differ by the `out` or `inout` prefix, so a project that has
  updated only some of its copied helpers can still be migrated.

Each of the three errors has a [fix](#fixes) and names the
[argument migration](#argument-migration), which rewrites a file or a whole
project. To upgrade a render graph copied from an older SDK, follow
[Migrate calls to direction operators](../../development/render-graph-scene-shaders.md#migrate-calls-to-direction-operators).

Built-in functions take positional arguments, except that the
[atomic operations](#resources-and-bindings) also have labels. Most lower to the Slang intrinsic of the same name.

| Signature | Functions |
| --- | --- |
| float T → T | `sqrt`, `rsqrt`, `exp`, `exp2`, `log`, `log2`, `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `floor`, `ceil`, `round`, `trunc`, `frac`, `saturate`, `tanh`, `ddx`, `ddy`, `fwidth` |
| float vector V → V | `normalize` |
| numeric T → T | `abs` |
| signed numeric T → matching `int32` shape | `sign` |
| numeric (T, T) → T | `min`, `max` |
| float (T, T) → T | `pow`, `atan2`, `step`, `fmod` |
| numeric (T, T, T) → T | `clamp` |
| float (T, T, T) → T | `lerp`, `smoothstep`, `fma` |
| (V, V) → scalar | `dot` (numeric), `distance` (float) |
| float V → scalar | `length` |
| float (V, V) → V | `reflect`; `cross` for 3-vectors |
| float (V, V, V) → V | `faceforward` |
| float (V, V, scalar) → V | `refract` |
| square float matrix → scalar | `determinant` |
| (bool or matching bool vector, T, T) → T | `select(condition, whenTrue, whenFalse)` |
| float T → void | `clip` |
| bool T → bool | `any`, `all` |
| 32-bit T → same shape | `asuint`, `asint`, `asfloat` |
| 32-bit integer T → uint32 T | `countbits`, `firstbithigh`, `firstbitlow`, `reversebits` |
| matrix R x C → C x R | `transpose` |

`fwidth(x)` evaluates `x` once and returns `abs(ddx(x)) + abs(ddy(x))`. In a
fragment shader, `clip(x)` discards the fragment if any component is negative.
These lower through helpers accepted by the pinned Slang on Metal and WGSL.

`ddy(x)` is positive when `x` grows toward the bottom of the image on every
backend. WebGL 2 renders bottom-up, so the shader build reverses it there
([ADR 0013](../../decisions/0013-browser-glsl-es-shader-toolchain.md#vertical-derivatives-keep-one-direction-on-every-backend)).

Metal fast math can fold `isfinite`, `isnan`, and `isinf`. Include
FoundationMath's `foundation_math.luslh` and use the scalar bit tests `IsFiniteBits`,
`IsNanBits`, and `IsInfBits`. The checker diagnoses the Slang spelling and
offers a rename for a `float32` argument. For a vector, apply the scalar test
per component to preserve the component mask. Use `IsFiniteBits(float32x3)`
directly when the test should require all three components to be finite.

In the two-, three-operand element-wise rows, a scalar may stand beside vectors:
`lerp(a, b, 0.5)`, `max(v, 0)`.

#### HLSL spellings

Authors coming from HLSL, including Unity-style shader tutorials, reach first for
spellings that LUSL replaces. The checker reports each with its LUSL form. Where
the rewrite keeps the meaning, it also attaches a [fix](#fixes).

| HLSL | Diagnostic | Repair |
| --- | --- | --- |
| `mul(matrix, vector)`, `mul(matrix, matrix)`, `mul` with a scalar | LUSL0501 | Fix to `(a * b)`. When an operand would need parentheses, such as `mul(m, a + b)`, the message gives the form without a fix |
| `mul(vector, vector)` | LUSL0501 | Fix to `dot(a, b)` |
| `mul(vector, matrix)`, the row-vector product | LUSL0501 | Message only: write `transpose(matrix) * vector`. `vector * matrix` gets the same advice as LUSL0507 |
| `fixed`, `fixed4`, `fixed3x3` as a type or construction | LUSL0502 | Fix to the `float` spelling of the same shape. Use the `half` form only where the target profile has `float16` |
| `tex2D`, `tex2Dlod`, `texCUBE` and the other `tex*` reads | LUSL0501 | Message only: read the binding with `texture.Sample(sampler, uv)` or `texture.SampleLevel(sampler, uv, level)` |
| `sampler2D`, `samplerCUBE` and the other combined samplers | LUSL0502 | Message only: declare a texture such as `Texture2D<float32x4>` and a `SamplerState` |

`!condition`, C casts and `if (count)` have their own diagnostics:
LUSL0001, LUSL0306 and LUSL0508.

### Entry points and attributes

**Compute entry points:**
- They are marked `[stage(compute), threads(x, y, z)]` with positive integer
  constants, and return `void`.
- Every parameter is an input with a system-value semantic:
  - `DispatchThreadId`, `GroupThreadId` and `GroupId` (`uint32x3`);
  - `GroupIndex` (`uint32`).
- Semantics appear on entry point parameters only.

See [Choose a compute dispatch ID](../../development/fullscreen-rendering.md#choose-a-compute-dispatch-id)
for the corresponding Slang semantics, indexing examples, and partial workgroups.

**Vertex and fragment entry points** are marked `[stage(vertex)]` and
`[stage(fragment)]` and are free functions. Their interfaces are laid out by
rule; see [Resources and bindings](#resources-and-bindings).

**Other attributes:**
- Functions also take `[noinline]` and `[forceinline]`; methods take
  `[mutating]`.
- Loops take `[unroll]`, `[unroll(count)]` and `[loop]`.
- `if` and `switch` take `[branch]` and `[flatten]`.

**Switch statements:**
- The selector is an integer or an enum.
- Case labels are distinct constants.
- `[[fallthrough]]` ends a case.

### Flow rules

When types, names and calls check without errors, `Check` analyzes each function's
paths. Flow rules are skipped after a type error, so they never cascade from one.

- **Definite assignment.** A local declared without an initializer must be
  written on every path before it is read. Writing part of it (`v.x = 1`) or
  passing it `inout` counts as a read. An `out` argument writes it. A loop may
  run zero times, unless its condition is constant `true`. `T value = void;`
  opts out: such a variable is not tracked.
- **`out` parameters** must be written on every path before each `return` and
  before the end of the function. `discard` ends a path without writing them.
  An [initializer](#output-initializers) is the output's first write.
- **Returns.** A function with a return type must not reach its end. An
  infinite `while (true)` loop without `break` does not reach it.
- **Case endings.** Every `switch` case except the last ends in `break`,
  `return` or `[[fallthrough]]`.
- **Recursion** is rejected, direct or through other functions and methods;
  GPU code has no call stack.
- **`groupshared`** variables are declared `= 0` or `= void`.

Bounds checks on runtime indices and the `groupshared` clear itself are
emitted by the [lowering](#lowering-to-slang).

### Coordinate spaces

The checker applies the
[coordinate-space design](../../architecture/shading-language.md#matrices-and-coordinate-spaces).
Declare a space once, then name it on a numeric scalar, vector or floating-point matrix.

```c
space Object;
space World;
space Clip;

float32x4<Clip> Project(in float32x4x4<Object, World> objectToWorld,
                        in float32x4x4<World, Clip> worldToClip,
                        in float32x3<Object> positionObject)
{
    float32x4<World> positionWorld = objectToWorld * float32x4(positionObject, 1.0);
    return worldToClip * float32x4(positionObject, 1.0); // error LUSL0555
}
```

The error reads: `'*' applies a matrix from World to Clip to a vector in Object;
use a matrix from Object, or transform the operand to World first`.

- `space Name;` is a top-level declaration. Space names are PascalCase, and
  `space` stays usable as an ordinary name elsewhere.
- Floating-point, signed integer and unsigned integer scalars and vectors
  take one space. Floating-point matrices take two, source first. An unknown
  space, wrong count or unsupported type such as `bool<World>` gives LUSL0556.
- Hover and signature help show declared spaces. Tags are erased from Slang
  and leave data layout unchanged.
- Interface-qualified calls and `extern slang` declarations carry no spaces.

For example, scale a pixel coordinate by a ratio of world distances.

```c
space World;
space Pixel;

float32<Pixel> ProjectColumn(in uint32x2<Pixel> positionPixel,
                             in float32x3<World> offsetWorld,
                             in float32<World> spanWorld)
{
    const uint32<Pixel> columnPixel = positionPixel.x;
    const float32<World> distanceWorld = length(offsetWorld);
    return float32(columnPixel) * (distanceWorld / spanWorld);
}
```

The caller supplies a nonzero span. The division cancels the two `World`
tags. The cast keeps `Pixel`, so the product is in pixels. Passing
`float32(columnPixel)` as the divisor instead would mix spaces and give
LUSL0555. Likewise, `uint32x2(columnPixel, rowPixel)` requires compatible
components. Convert coordinates to the desired frame before extracting
components or changing their numeric representation.

Literals and untagged values work in any space. To keep checking across a
local variable or helper, annotate its type or return type. For example,
`float32 x = offsetWorld.x;` discards the tag when you read `x` again.

### Uniformity rules

When the flow rules pass, `Check` applies the
[uniformity design](../../architecture/shading-language.md#uniformity).
Implicit-derivative operations (`Sample`, `SampleCmp`, `Gather`, `ddx`, `ddy` and `fwidth`) must run
in uniform control flow, which WGSL requires and the other targets assume:

```c
float32x4 Shade(in uniform uint32 mode, in float32x2 uv)
{
    if (mode == 1) // `mode` is uniform, so the flow stays uniform
    {
        return image.Sample(imageSampler, uv);
    }
    return float32x4(0.0);
}

[stage(fragment)]
float32x4 FragmentMain(in Interpolated input)
{
    float32x4 color = Shade(settings.Mode, input.Uv); // a ConstantBuffer field is uniform
    if (input.Uv.x > 0.5) // an entry-point input varies
    {
        color = image.Sample(imageSampler, input.Uv); // error LUSL0552
    }
    return color;
}
```

- **Varying values.** These vary:
  - entry-point inputs, except the compute `GroupId`;
  - reads of writable resources and of `groupshared` memory, including the original values of
    atomics (resource sizes from `GetDimensions()` are uniform);
  - mutable globals and a method's own fields;
  - parameters of ordinary functions not declared `uniform`;
  - results of functions that read any of these;
  - a variable assigned a varying value, or assigned in more divergent flow
    than its declaration's.

  Constants, `ConstantBuffer` fields, `extern slang` uniforms and resource
  handles are uniform.
- **Non-uniform flow** starts at an `if`, loop, `switch`, `?:`, `&&` or `||`
  that decides on a varying value. After a `return` in non-uniform flow, the
  rest of the function is non-uniform. After a varying `break` or `continue`,
  the whole loop or `switch` body is. `discard` does not change uniformity.
- **Calls.** A function that samples or takes a derivative, directly or
  through its callees, makes each of its calls a derivative operation. An
  argument for a `uniform` parameter must be uniform (LUSL0553). `uniform`
  qualifies only `in` parameters of ordinary functions (LUSL0554), and
  lowering erases it.
- **Barriers.** A `barrier` statement must be reached by every invocation of its thread group,
  which WGSL's `workgroupBarrier` requires and the other targets assume. It follows the
  derivative rule: in non-uniform flow it is `non-uniform-barrier`, and a function that reaches
  one carries the requirement to its calls. The compute `GroupId` is uniform across the group.
- **Scope.** Specializations are checked with their own types, and each error
  is reported once per source position. Calls through an interface requirement
  inside a Slang generic are not followed; the target compiler validates them.

### Style rules

Style rules report as `CheckOptions::Style` says:
- `StyleSetting::Strict` (the default, used by the engine repository): errors.
- `Warn`: warnings, and the result stays Ready.
- `Off`: not reported.

Language rules do not depend on the setting. Declarations in `extern slang`
blocks are exempt, because they mirror Slang names.

| Name | Rule |
| --- | --- |
| Structs, enums, enumerators, functions, methods, fields | PascalCase |
| Parameters, locals, `groupshared` variables | lowerCamelCase |
| `out` and `inout` parameters | As every parameter, without a direction prefix: `radiance`, `seed`, `isVisible` |
| `static const` constants | UPPER_CASE |
| `bool` fields, parameters and locals | A question: `IsVisible`, `isVisible`, also with Has, Should or Can |

The declaration's `out` or `inout` and the [operator](#calls) at each call state a
parameter's direction, so its name does not repeat it: `out float32 outArea` is
reported with `area` as the suggested name. A word that only starts with those
letters, such as `outgoingWorld`, is not a prefix. C, C++ and Slang keep their
prefixes, and so do the labels of `extern slang` functions. Under
`ArgumentRule::Compatible` the prefixes are required instead.

Naming diagnostics suggest a conforming name; renaming is left to the author
because it changes every use. A `bool` value used directly as a condition or as
an `&&`/`||` operand is reported too: write `isVisible == true`.

### Fixes

A `Diagnostic` may carry a `DiagnosticFix`:
- **What it is:** up to `MAX_FIX_EDITS` text edits to the request's files. Apply
  them from the highest byte offset down.
- **When it is offered:** only when the affected tokens are spelled in a file,
  not produced by a macro or a configuration value, and when the repair keeps
  the expression's grouping.
- **How authors apply it:** the [language server](#language-server) offers each
  fix as a preferred `quickfix` code action. In the Editor's code editor, rest
  the caret on the diagnostic and choose the light bulb or press Ctrl+.; the
  repair is one undoable edit. `luslc check` prints the diagnostic's message only.

| Diagnostic | Fix |
| --- | --- |
| `logical-not` | `!x` becomes `x == false`, parenthesized where the context binds tighter than `==` |
| `type-mismatch` with an explicit conversion available | Wrap the value: `float32(i)`, `float32x3(1.0)` |
| `non-bool-condition` on a numeric scalar | Append ` != 0` when the condition binds tighter than `!=` |
| `direction-mismatch` | Insert, change or remove the `out`/`inout` mark, or change the operator; on an initialized `inout` parameter, remove the initializer |
| `invalid-initializer` on an output | Remove the initializer |
| `unnamed-argument` | Name the call's last positional argument, `name => value`; apply it again for the one before |
| `legacy-argument-mark` | `name = out value` becomes `name => value`, and `name = inout value` becomes `name <=> value` |
| `legacy-argument-name` | `outRadiance => value` becomes `radiance => value`, together with an older mark |
| `use-before-assignment` | Initialize the declaration with ` = 0` |
| `groupshared-initializer` without an initializer | Append ` = 0` |
| `bare-bool-operand` | Append ` == true` |
| `unknown-name` for `mul(a, b)` | `(a * b)` when both operands bind tighter than `*`; `dot(a, b)` for two vectors |
| `unknown-type` for `fixed`, `fixedN`, `fixedNxM` | The `float` spelling of the same shape |
| `surface-visibility-origin` | Pass the hit: remove `.PositionWorld`, and rename a written `originWorld` label to `receiver`. Offered only when the changed call binds the SDK's surface overload and nothing else; see [when it is withheld](../../architecture/shading-language.md#edits-and-feedback) |

Capability-gated types (`float16`, `int16`, 64-bit types) are accepted here;
target profiles gate them when LUSL lowers to Slang.

### Parameter bindings

`CollectParameterBindings` (in `parameter_bindings.hpp`) reports what a checked
model resolved about parameters, for editors and migration tools:

- **Occurrences:** every declaration of a parameter, every use in its function's
  body and every label in a call, with the parameter's symbol and the name's
  span. A local that shadows a parameter, a member with the same name and the
  caller's value beside a label are not occurrences of it.
- **Arguments:** each argument of a resolved call with its parameter, declared
  direction, how it is written, and the spans of the label, operator, mark and
  value.

`SourceSpan::IsEditable` is false for text a macro produced, which a tool cannot
rewrite at one use. A model with errors reports the calls that resolved. The body
of a specialized template is reported once, against the template's own parameters.
`GetBuiltInParameter` gives the labels and directions of the `Interlocked`
arguments, which have no declaration.

`DescribeParameter` reports one declared parameter: its name, its direction,
whether a call must supply it, and the span of its initializer. An initializer on
an input is a default, so the call may omit the argument. On an output it is the
[entry value](#output-initializers), and the argument stays required.

### Argument migration

`PlanArgumentMigration` (in `argument_migration.hpp`) rewrites calls that have an
`out` or `inout` parameter as directional bindings:

```c
// Before
TryMeasure(extent, outAreaWorld = out sensorAreaWorld);
// After
TryMeasure(extent = extent, areaWorld => sensorAreaWorld);
```

- **Whole calls.** Each supplied argument gets its name and operator from the
  parameter the checker resolved. Expressions, their order, comments and omitted
  defaults stay as written. Calls with inputs only do not change.
- **Parameter names.** `ShouldRenameParameters` also drops `out` and `inout`
  prefixes, together with the body's references and the callers' labels.
  `outAreaWorld` becomes `areaWorld`; the caller's variable and unrelated names
  such as `outgoingWorld` keep theirs. Parameters of `extern slang` functions keep
  the names of their Slang module.
- **Labels from an older SDK.** A copied project may still write
  `outAreaWorld = out area` for an SDK parameter now named `areaWorld`. The label
  binds that parameter and is rewritten to its current name. A parameter spelled
  exactly like the label always wins.
- **Several programs** are planned together, so text that programs compile with
  different configurations is edited only where they agree.
- **Checked before it is offered.** The edited programs must resolve every
  argument to the same parameter. Migrating again changes nothing.

What cannot be edited safely stays unchanged, with a `MigrationNote` that names
the place, the reason and the owner or manual fix:

| Issue | Left unchanged |
| --- | --- |
| `program-errors` | Everything in a program that does not check. Repair it first |
| `name-collision`, `name-capture`, `reserved-name` | A parameter whose shorter name is taken, would mean something else in the body, or is a keyword or macro |
| `macro-text`, `inactive-code` | Text a macro writes, text that no given program compiles, or a call whose argument list contains a directive such as `#if` |
| `unavailable-caller` | A header's parameter while other callers may exist, or a parameter that a call this migration cannot edit names |
| `ambiguous-text` | Text the programs resolve differently |
| `generated-file`, `external-file` | Files a generator or another package, such as the SDK, owns |
| `verification-failed` | All edits, when the edited programs would not check the same way |

Three tools use it. [`luslc migrate`](#luslc) takes files, the
[language server](#language-server) offers it at a call or for the open file, and
[`ludus render-graph migrate-arguments`](../../development/render-graph-scene-shaders.md#migrate-calls-to-direction-operators)
migrates a project's render graph, including one copied from a template.

## Resources and bindings

Standalone shaders declare their resources; the compiler assigns their slots and
their stage locations ([design](../../architecture/shading-language.md#resources-and-bindings)).
The renderer's composite recipe, `modules/graphics/renderer/shaders/renderer_composite.lusl`,
is written this way:

```c
Texture2D<float32x4> image;    // slot 0
SamplerState imageSampler;     // slot 1

struct CompositeInput
{
    float32x4 PositionUv;      // vertex input location 0
};

struct CompositeVarying
{
    float32x4 Position : ClipPosition;
    float32x2 Uv;              // varying location 0
};

[stage(vertex)]
CompositeVarying VertexMain(in CompositeInput input)
{
    CompositeVarying output = { .Position = float32x4(input.PositionUv.xy, 0.0, 1.0), .Uv = input.PositionUv.zw };
    return output;
}

[stage(fragment)]
float32x4 FragmentMain(in CompositeVarying input)
{
    return image.Sample(imageSampler, input.Uv);
}
```

**Resource types and operations**

| Type | Element | Operations |
| --- | --- | --- |
| `Texture2D<T>` | `float32`, `int32` or `uint32` scalar or vector | `Sample`, `SampleLevel`, `Gather` with `float32x2` UV; `Load(int32x3)`, `GetDimensions()` |
| `Texture3D<T>` | as `Texture2D` | `Sample`, `SampleLevel` with `float32x3` UVW; `Load(int32x4)`, `GetDimensions()` |
| `TextureCube<T>` | as `Texture2D` | `Sample`, `SampleLevel`, `Gather` with a `float32x3` direction; `GetDimensions()` |
| `Texture2DArray<T>` | as `Texture2D` | `Sample`, `SampleLevel`, `Gather` with `float32x3` UV and layer; `Load(int32x4)`, `GetDimensions()` |
| `DepthTexture2D` | implicit `float32` | `SampleCmp(comparisonSampler, uv, reference)`, `GetDimensions()` |
| `RWTexture2D<T>` | as `Texture2D` | `texture[uint32x2]`, read and written; `GetDimensions()` |
| `SamplerState` | none | color sampler for `Sample`, `SampleLevel`, and `Gather` |
| `SamplerComparisonState` | none | depth comparison sampler for `SampleCmp` |
| `ConstantBuffer<S>` | a struct without `bool` | `buffer.Field`, read-only |
| `StructuredBuffer<T>` | a value type without `bool` | `buffer[uint32]`, read-only; `GetDimensions()` |
| `RWStructuredBuffer<T>` | a value type without `bool` | `buffer[uint32]`, read and written; `GetDimensions()`; `int32`/`uint32` elements take `Interlocked` operations |

An `extern slang` struct may mirror `StructuredBuffer<T>` and
`RWStructuredBuffer<T>` fields declared by Slang. A helper taking that struct
can index a field directly, such as `resources.Edges[0].Weights[edgeIndex]`.
Only the writable resource type permits writes to its elements. The Slang
caller supplies the handles. Buffer element types must contain storage values,
so they cannot contain resource handles.

An `extern slang` function can declare a one-dimensional input parameter as
`in T values[]`. Call it with a fixed array of the same element type. LUSL
keeps the argument's length, and Slang selects the matching array overload.
The scene interface uses this declaration for `SampleSceneWeightedIndex`.

`Sample(sampler, coordinate)` uses an implicit LOD. `SampleLevel` adds a
`float32` LOD. For `Load` the final coordinate is the integer mip level.
`Gather` returns the first component of the four neighboring texels in
Slang gather order. `SampleCmp` returns the filtered scalar comparison result.
Comparison sampling requires a host API that binds depth textures and
comparison samplers. The current Ludus raster sampler API exposes color samplers.

**Sizes.** `GetDimensions()` returns the width and height of mip level zero as
`uint32x2`, with a third component for depth or layer count on `Texture3D`
and `Texture2DArray`. A structured buffer returns its element count as `uint32`.
Binding sizes are uniform, including for writable resources.

```c
uint32x2 size = image.GetDimensions();
uint32 count = values.GetDimensions();
```

**Atomics.** `InterlockedAdd`, `InterlockedAnd`, `InterlockedOr`, `InterlockedXor`,
`InterlockedMin` and `InterlockedMax` take a destination and a value, then an optional `out`
original value. `InterlockedExchange` takes a destination, a value and a required `out` original;
`InterlockedCompareExchange` a destination, a compare value, a value and a required `out`
original; `InterlockedCompareStore` a destination, a compare value and a value. Calls are
statements; values take the destination's type.

```c
groupshared uint32 bins[BIN_COUNT] = 0;
RWStructuredBuffer<uint32> counters;

uint32 ticket = 0;
InterlockedAdd(destination = counters[0], value = 1, original => ticket);
InterlockedMax(bins[groupIndex % BIN_COUNT], value);
```

- **Destinations.** An `int32` or `uint32` element of an `RWStructuredBuffer` binding
  (`counters[i]`) or a `groupshared` scalar or array element (`total`, `bins[i]`). The
  destination is updated in place, so it takes no mark. Locals, fields, vector components and
  textures are `invalid-atomic`.
- **Labels.** The arguments may be named, in any order: `destination`, `compare` (compare
  operations), `value` and `original`, as in
  `InterlockedAdd(destination = counters[0], value = 1, original => ticket);`. The destination
  takes `=`. Under the [directional rule](#argument-rules) a call that binds `original` names every
  argument; a call without it may stay positional.
- **Atomic storage.** A variable an `Interlocked` call updates is atomic storage: lowering
  declares it `RWStructuredBuffer<Atomic<uint>>` or `groupshared Atomic<uint>`, which every target,
  WGSL included, accepts. Reads and `=` stores of its elements stay ordinary syntax and lower to
  `load()` and `store()`. Compound assignments, `++`/`--`, `out`/`inout` arguments and whole-array
  or whole-buffer values have no atomic spelling and are `atomic-storage-access`.
- **`extern slang` storage**, such as an external `Counters` buffer, keeps its Slang declaration:
  any `int32` or `uint32` lvalue under it may be a destination (`Counters[i].y`), and lowering
  writes Slang's `InterlockedAdd(destination, value, original)`.
- **Ordering.** Atomics are relaxed: they order nothing but themselves. Use a barrier to publish
  ordinary writes to the group.

**Barriers.** `barrier groupshared;` waits for every invocation of the thread group and makes its
`groupshared` writes visible; `barrier all;` also covers buffer and texture writes. `barrier` is
contextual: it starts a statement only before `groupshared` or `all` and `;`. Every invocation of
the group must reach a barrier, so the [uniformity rules](#uniformity-rules) require uniform
control flow at the barrier and at each call of a function that reaches one
(`non-uniform-barrier`). Vertex and fragment entry points cannot reach one (`invalid-barrier`).

```c
for (uint32 stride = GROUP_SIZE / 2; stride > 0; stride = stride >> 1)
{
    if (groupIndex < stride)
    {
        partial[groupIndex] = partial[groupIndex] + partial[groupIndex + stride];
    }
    barrier groupshared; // after the if: every invocation reaches it
}
```

- A top-level variable of a resource type, without modifiers or an initializer,
  is a binding. Resources in `extern slang` blocks are the including Slang
  code's bindings and take no slot.
- Resources are handles. They can be passed as `in` arguments to LUSL
  functions. They cannot be locals, fields, return values,
  `out`/`inout` arguments, entry point parameters, assigned or zeroed.
- Resource indices are not bounds-checked; out-of-range buffer reads follow the
  target's robustness rules.

**Binding arrays.** Declare a sampled color texture or `SamplerState` as a
one-dimensional top-level array, using a named positive `static const` length.
Index the binding with an in-range integer constant. Pass an individual resource
to a helper with an `in` parameter. The native raster shader build takes
`NATIVE_BINDING_ARRAYS`; enabled target profiles set their own resource limits.
For example:

```c
static const uint32 IMAGE_COUNT = 2;
Texture2D<float32x4> images[IMAGE_COUNT];
SamplerState imageSampler;
```

**Slots.** One counter starts at 0 and advances in declaration order after
includes expand. Each binding has one group-zero slot; a fixed array has a
descriptor count at that slot and reserves as many consecutive native register
indices. In the example, `images` starts at 0 and `imageSampler` takes slot 2.
Sampled color and depth textures and read-only structured buffers use `t`
registers. Writable textures and buffers use `u`, both sampler kinds use `s`,
and constant buffers use `b`.

**Stage interfaces.**
- **Vertex inputs** are a vertex entry point's `in` parameters: `float32`,
  `int32` and `uint32` scalars and vectors, or structs of them. They take
  locations from 0 in declaration order, struct fields flattened. `: VertexIndex`
  and `: InstanceIndex` (`uint32`) are system values.
- **The stage interface** is the struct a vertex entry point returns and a
  fragment entry point reads. It has exactly one `float32x4 name : ClipPosition`
  field. The other fields take locations from 0 in field order; integer fields
  are interpolated flat. All vertex and fragment entry points of a module use
  one stage-interface struct.
- **Fragment outputs**: a scalar or vector return is color target 0
  (`SV_Target0`). A struct return writes targets from 0 in field order, plus at
  most one `float32 name : Depth` field. `void` writes no color. `: FrontFacing`
  (`bool`) is a fragment system value.
- A struct has one role: vertex input, stage interface or fragment output.
- Locations lower to `[[vk::location(n)]]` with `TEXCOORDn` semantics; every
  backend matches attributes by location.
- **Portable limits.** LUSL checks a module against every portable target, so
  it rejects a layout that some target could not create as `invalid-stage-interface`.
  The diagnostic is on the first field past the limit and names the entry point,
  the count and the limiting constant:

  | Layout | Limit | Why |
  | --- | --- | --- |
  | Vertex attributes, struct fields flattened | 16 (`MAX_VERTEX_ATTRIBUTES`) | Vulkan `maxVertexInputAttributes`, WebGPU `maxVertexAttributes`, RHI raster pipelines |
  | Stage-interface varyings | 16 (`MAX_INTER_STAGE_VARIABLES`) | WebGPU `maxInterStageShaderVariables`; Vulkan's 64 vertex-output components are 16 locations |
  | Varyings a fragment entry point reads, plus 1 for `: FrontFacing` | 16 (`MAX_INTER_STAGE_VARIABLES`) | WebGPU counts `front_facing` against the same limit, so 15 varyings fit beside it |
  | Color targets, without `: Depth` | 4 (`MAX_COLOR_TARGETS`) | Vulkan `maxColorAttachments`, RHI raster pipelines |

  `: ClipPosition`, `: VertexIndex` and `: InstanceIndex` take no location and
  are not counted. A WebGPU adapter at the compatibility feature level, which the
  RHI requests when no core adapter is available, admits 15 inter-stage variables;
  LUSL checks the core limit. Each varying counts as one variable whatever its
  width, so packing scalars into vectors of their type is the repair. Sources:
  [WebGPU § Limits](https://www.w3.org/TR/webgpu/#limits) and
  [Vulkan required limits](https://docs.vulkan.org/spec/latest/chapters/limits.html).

**The slot table.** `EmitResult::Bindings` lists each binding's name, kind,
slot and descriptor count, and `EmitResult::VertexInputs` each vertex input's name and location.
`luslc lower --report` writes them as `binding` and `vertex-input` lines. An array with multiple
descriptors appends its count after the slot.

**Building standalone shaders.** `ludus_compile_shader` accepts a `.lusl`
`SOURCE`:

```cmake
ludus_compile_shader(TARGET my_game NAME composite
    SOURCE shaders/composite.lusl RASTER VERTEX VertexMain FRAGMENT FragmentMain)
```

- Pass `RASTER` for vertex and fragment shaders with resources, so the
  generated header carries the reflected binding table the RHI layout needs.
- `cmake/shaders/lower_lusl.py` lowers it with `luslc`, and the generated
  module is compiled like a Slang source. The helper uses the native build
  tree's `luslc` target, else `LUDUS_LUSLC`, else the SDK's `bin/luslc`.
- **Cross builds take a host `luslc`.** An Emscripten build compiles `luslc` for
  the browser, so it cannot run it. Set `LUDUS_LUSLC` to a host compiler built
  from the same sources: `./scripts/bootstrap-luslc` configures a luslc-only
  native tree (`LUDUS_LUSLC_ONLY`) in `out/build/host-luslc` with the pinned host
  tools and prints the compiler path. Each run rebuilds it incrementally.
  `scripts/build`, `scripts/test` and `scripts/check` for the `web-emscripten-*`
  presets, and `scripts/build-web-editor`, run it and pass the result. An
  installed browser SDK carries that host compiler as its `bin/luslc`, with
  the build machine it runs on recorded in `lib/cmake/Ludus/LudusHostLuslc.cmake`.
  A consumer on the same kind of host (system and processor) uses it without
  `LUDUS_LUSLC`. On another host, set `-DLUDUS_LUSLC=<path>` to a host
  compiler, as for `LUDUS_SLANG_COMPILER`. A missing setting fails
  configuration and names that command. `INCLUDES` accepts shared roots outside the source directory. LUSL
  searches beside the file naming the include, then in the source directory,
  then in the supplied roots in order. A depfile tracks the original files
  behind the lowering snapshot.
- **The GLSL ES variant.** The shader driver defines `LUDUS_GLSL_ES=1` only
  for the WebGL 2 artifact ([ADR 0013](../../decisions/0013-browser-glsl-es-shader-toolchain.md)),
  but the LUSL preprocessor runs before that. When the source or one of its
  headers names `LUDUS_GLSL_ES`, the helper lowers it twice, with `=0` and `=1`.
  It then writes both lowerings into one module that selects one by the
  macro's value. Both lowerings must assign the same slots and locations,
  because host code binds one slot table. Keep resource and input declarations
  outside the condition. A source that does not name the macro is lowered once.
  Without the helper, `luslc lower` needs an explicit `--define LUDUS_GLSL_ES=0`
  or `=1`; an undefined macro in `#if` is `LUSL0219`.
- **The Direct3D 12 variant.** The driver defines `LUDUS_DXIL=1` only for the
  DXIL artifacts, and the render-graph stage compiler for the `dxil` profile. The
  helper treats it like `LUDUS_GLSL_ES`: a source that names it is lowered with
  `=0` and `=1`, for every combination with the other target macro.
  `renderer_output.lusl` drops its display helpers' `[noinline]` on Direct3D 12
  this way, as `LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED` does for Slang.
- **`[noinline]` on Metal.** Slang's Metal backend drops `[noinline]`, and the
  build restores it only on functions whose source line spells `[noinline]`
  (`compile_shader.py`, `restore_metal_noinline`). A literal LUSL `[noinline]` is
  therefore out of line on Metal, while one spelled through a macro is inlined
  there, as the Slang originals' macro-spelled helpers are.
- **`DEFINES` reach the LUSL preprocessor.** The helper passes each entry to
  every lowering as `luslc lower --define`, so `#if` and `#ifndef` in the LUSL
  source see the values a Slang source would see through `-D`. A bare `NAME`
  means `NAME=1`. Changing `DEFINES` lowers and compiles the shader again.
  They are configuration values: LUSL has no optional macros, so a source that
  tests a name with `#if`, `#ifdef` or `#ifndef` needs it in every build's
  `DEFINES` (otherwise `LUSL0219` or `LUSL0220`). A Slang
  `#ifndef NAME / #define NAME <default>` becomes a value every consumer passes,
  or a constant. `LUDUS_GLSL_ES` and `LUDUS_DXIL` belong to the driver; naming
  either in `DEFINES` fails the build.
- `<NAME>_slots.h` is generated beside `<NAME>.h`. Host code binds by these
  constants, never by a literal:

  ```cpp
  #include "composite_slots.h"

  static_assert(ludus::shaders::composite::slots::IMAGE_SAMPLER == 1);
  static_assert(ludus::shaders::composite::locations::INPUT_POSITION_UV == 0);
  ```

  Names are the LUSL names in upper snake case: `imageSampler` becomes
  `IMAGE_SAMPLER`, `input.PositionUv` becomes `INPUT_POSITION_UV`.
- **Slots without a compile.** Code that binds a shader its callers compile,
  such as a library, takes the same table from `ludus_generate_shader_slots`
  (`TARGET`, `NAME`, a `.lusl` `SOURCE`, and the `INCLUDES` and `DEFINES` the
  shader is compiled with). It lowers the source with `luslc` only, needs no
  Slang compiler, and adds `<NAME>_slots.h` to the target's private include
  path. `ludus_generate_renderer_shader_slots(TARGET ... SHADERS ...)` does this
  for built-in LUSL recipes with the recipe roots; the renderer binds
  `renderer_composite`, `renderer_overlay`, `renderer_grid`, the selection
  recipes, `renderer_point_neighbors` and the three Light Transformer compute
  recipes this way, from the same sources its callers compile. It compiles the skin diffusion and atmosphere recipes
  itself and binds their slot tables. `renderer_material` keeps the renderer's fixed material slots 0, 1 and 2, which
  its declaration order produces.
- **Evidence:** a GPU test composites `rg2_bound` with the LUSL
  `renderer_composite` recipe and with its Slang original
  (`modules/graphics/renderer/shaders/renderer_composite.slang`), compares every pixel,
  and checks the slot constants against the reflected bindings.

<a id="shared-layout-headers"></a>
Renderer recipes can include the generated LUSL view of each shared layout header, such as
`point_search_layout.luslh`, `scene_shader_layout.luslh`, `deferred_layout.luslh` (with its
`deferred_binding_slots.luslh`), `lighting_layout.luslh` and `probe_volume_layout.luslh`.
`OWNERS` in `cmake/shaders/generate_lusl_layouts.py` lists every owner. These headers
expose shared layout macros, function-like ones included, and `static const` layout constants from the
corresponding C++ headers, without the `F` and `u` literal suffixes that LUSL rejects. The C/C++ or
Slang header is the only source: never edit a generated view, and never copy an owner's macro into a
hand-written `.luslh`.

- The [pre-commit hook](../../development/building.md#checks) stages the regenerated
  view of every staged owner. Without the hook, run `python3 cmake/shaders/generate_lusl_layouts.py`
  and commit the regenerated headers.
- The `lusl_layout_headers_current` generated-source check rejects a view that differs from its
  owner, including a hand edit of the view.
- `scripts/python/source_policy.py` rejects a hand-written `.luslh` that defines a `LUDUS_*` macro
  a C, C++ or Slang header also defines, and a view that names the generator but is not one of its
  `OWNERS`. To share a new layout header with LUSL, add it to `OWNERS` and generate its view. The
  check is lexical: a value repeated under another name or as a literal still needs review.

The preview layout exposes the host header's default workgroup dimensions. The SDK ships the same
headers alongside its renderer recipes.

- **Evidence:** `tests/shared_memory_tests.cpp` holds golden and diagnostic tests, and the target
  tests compile each construct for SPIR-V, ray-query SPIR-V, WGSL and Metal.
  `modules/graphics/renderer/tests/lusl_shared_memory` runs a LUSL kernel per construct beside
  its Slang equivalent on the GPU and compares every result word.

**Current limits.**
- Binding arrays hold sampled color textures or samplers and take constant indices: no
  runtime-indexed (`NonUniformResourceIndex`) or runtime-sized arrays, no buffer arrays, and no
  manual slots yet. Render-graph programs keep receiving their bindings from the graph.
- `GetDimensions()` has no mip-level form and reports level 0; it does not return a mip count.
- **Buffer lengths on Metal.** Slang's direct Metal backend has no buffer-length query, so a module
  that calls `GetDimensions()` on a structured buffer fails the portable target set. It compiles
  for ray-query SPIR-V; Metal artifacts come from SPIR-V through SPIRV-Cross, whose buffer-size
  table the Metal RHI binds (`ludus_compile_shader` `SOFTWARE_RAY_QUERIES` or `NATIVE_RAY_QUERIES`).
  A built-in renderer recipe sets `"metal_buffer_lengths": true` in `recipes.json` to take that route on
  Apple targets only; Windows rejects those options, and other targets compile as ordinary compute.
- **`extern slang` atomics on WGSL.** Slang's `Interlocked` functions need atomic types on WGSL,
  which only the declaring Slang can provide, so such modules fail the portable set and compile
  for ray-query SPIR-V, as their Slang originals do.
- **Compare-exchange on Metal and WGSL** lowers to the targets' weak compare-exchange, which may
  fail spuriously: the original equals the compare value although nothing was stored. Retry loops
  should check the stored value, not only the original.
- Build tools accept `array<atomic<u32>>` and `array<atomic<i32>>` for a reflected
  read-write `uint32` or `int32` storage buffer in WGSL, the form `Atomic<T>` storage takes; the
  stride is that of the scalar.
- Atomic storage holds `int32` and `uint32` elements only: no fields, vectors, textures or 64-bit
  atomics.

## Lowering to Slang

`EmitSlang` (in `emitter.hpp`) lowers a checked translation unit to one Slang
module. `LowerToSlang` (in `pipeline.hpp`) runs every stage from a snapshot:

```cpp
#include <ludus/tooling/shader_language/pipeline.hpp>

bool LowerShade(const language::PreprocessRequest& request, language::LoweringResult& outResult) noexcept
{
    language::LoweringOptions options;
    options.Emit.ShouldCheckBounds = true; // development build
    return language::LowerToSlang(request, options, outResult) == language::Status::Ready;
}
```

`LowerToSlang` runs Preprocess, Parse, Check and EmitSlang, and stops after the
first stage that fails; warnings do not stop it. The result owns its text, the
source map, the bounds-check sites, the read masks and every stage's
diagnostics.

The generated module belongs beside its source: `main_shaders/shade.lusl`
lowers to `main_shaders/shade.lusl.slang` (`GENERATED_SLANG_SUFFIX`). Add it
to the snapshot under that path and compile it with `ShaderCompiler`.

Lowering works in two steps:
- **Lowering** resolves every rule into a typed, target-independent IR.
- **The emitter** spells that IR as Slang.

The IR is internal. It is the seam for direct backends later.

### What lowering does

| LUSL | Generated Slang |
| --- | --- |
| Types | Fixed-width scalars become Slang scalars (`uint32` is `uint`, `int64` is `int64_t`, `float16` is `half`); vectors and matrices use the short names (`float3`, `uint4x4`) where Slang has them, otherwise `vector<T, N>` and `matrix<T, R, C>` |
| Untyped constants | Spelled in the type the checker gave them: `4u`, `0.5f`, `9000000000ll`, `2.0h`, `0.1l`; integer and bool constant expressions are emitted as their exact folded value |
| The literal `0` | An explicit zero: `float3(0.0f)`, an enum's `Mode(0u)`, or a generated `_luslZeroN()` that zeroes every field and element |
| Designated initializers | A generated `_luslInitN(...)` that takes the written fields in written order; omitted fields take their default or zero |
| Named arguments and defaults | Positional arguments with defaults filled in. When the written order differs from parameter order and an argument calls a function, a generated adapter `_luslCallN` takes them in written order, so they are evaluated as written |
| `out` parameter initializers | Assignments that start the body, in declaration order, mapped to the parameter's line. The Slang signature is that of an uninitialized output |
| `M * v`, `A * B` on matrices | `mul(M, v)`, `mul(A, B)` |
| Signed `+`, `-`, `*`, negation, compound assignment, `++`, `--` | A generated `_luslWrapN` helper whose `__target_switch` writes the operation directly, and through unsigned arithmetic on Metal ([signed overflow](../../architecture/shading-language.md#signed-overflow)) |
| Shifts by a runtime count | The count masked to the operand's width: `value << (count & 31u)` |
| `[[fallthrough]]` | The next case's statements are copied into the case, each case's statements in their own block, so no target needs switch fallthrough |
| `image.GetDimensions()` | A generated `_luslDimensionsN(image)` per resource type that calls Slang's `GetDimensions(out ...)` and returns the size |
| `InterlockedAdd(destination = counters[i], value = 1, original => original)` | `original = counters[i].add(1u)` on `Atomic<T>` storage; Slang's `InterlockedAdd(...)` for `extern slang` storage |
| An `Interlocked` call with a call inside an argument, when the arguments are reordered, the operation is an exchange, or the original's target contains the call | A block that first evaluates the values and the indices of both targets into `_luslArgumentN` locals, in written order. A `for` header has no room for the block, so reordered arguments with calls are `invalid-atomic` there |
| `InterlockedExchange(destination = counters[i], value = value, original => original)` | A `__target_switch`: SPIR-V, whose compare-exchange is strong, exchanges through a compare-exchange loop, because the pinned Slang (2026.1.2) crashes emitting SPIR-V 1.3 for a buffer-element exchange whose original is used; other targets call `exchange`. `groupshared` exchanges lower directly |
| `barrier groupshared;`, `barrier all;` | `GroupMemoryBarrierWithGroupSync();`, `AllMemoryBarrierWithGroupSync();` |
| `groupshared T name = 0;` | Every compute entry point that reaches the variable, through any calls, clears it first: each thread zeroes a strided slice of its elements, then `GroupMemoryBarrierWithGroupSync()`. The entry point reuses its `GroupIndex` parameter, or gains a hidden `SV_GroupIndex` one. `= void` variables are not cleared |
| Fields inside methods | `this.Field`, `this.Method(...)` |
| `[stage(compute), threads(x, y, z)]` | `[shader("compute")]`, `[numthreads(x, y, z)]`; semantics become `SV_DispatchThreadID`, `SV_GroupThreadID`, `SV_GroupID` and `SV_GroupIndex` |
| `extern slang "path"` | `#include` of the resolved snapshot file, relative to the generated module. The file is searched as `#include` searches: beside the declaring file, from the snapshot root, then below each include directory. Each file is included once; a missing file is `extern-slang-not-found`. Before the first include, the module defines each configuration value under `#ifndef`, so the included Slang sees the values LUSL lowered with. `extern slang { ... }` writes nothing |
| `static_assert` | Nothing; the checker evaluated it |

Declarations keep their LUSL names, so Slang code can include the generated
module and call them. Generated helpers start with `_lusl`, which the checker
reserves, and are numbered in first-use order. Equal inputs give
byte-identical text on every host.

### Development bounds checks

With `EmitOptions::ShouldCheckBounds`, every runtime index into a fixed-size
array, vector or matrix goes through a generated `_luslCheckIndexN`:
- an index inside the object is used as is;
- an index outside it is clamped to the last element, and the access's
  failure code is latched in `FAILURE_CODE_VARIABLE` (`_luslFailureCode`), a
  private per-invocation `uint`.

The first failure is kept; zero means no check failed. `EmitResult::BoundsChecks`
maps each failure code to its index expression. Constant indices are checked by
the checker in every build, and release builds emit no checks. Debug and Development graph builds enable these checks for LUSL ray callbacks
and scene compute passes. For a standalone graph build, pass `--bounds-checks`
to `ludus_tools render-graph build`. A latched callback failure marks the ray
invocation as failed even if the clamped access returned a valid color. The
ray-pass summary reports the highest mapped LUSL line among the failures in
that history. Use that line to check the index and its declared extent in the
pass's LUSL sources. The mapping follows the original source, including macro
use sites. Raster callbacks have no invocation failure channel.

### Byte-address records

Direct3D 12 rejects a structured buffer whose element is larger than 2,048
bytes. `EmitOptions::ByteAddressRecords` (`luslc lower --byte-address-record
STRUCT`, repeatable) names record structs by their declared name. LUSL sources
and the checker do not change. For each named struct `T`, the generated module:

- spells `StructuredBuffer<T>` as `ByteAddressBuffer` and
  `RWStructuredBuffer<T>` as `RWByteAddressBuffer` wherever it writes the type
  (bindings, parameters, locals, helper parameters);
- spells each access path into a record as one reference. A path is the
  buffer's element, then any fields, fixed-array elements and vector
  components. `records[i].Edges[k].Begin` becomes
  `_luslRecordReference<float4>(records, address).Value`; a read-only buffer
  uses `_luslReadOnlyRecordReference`. Swizzles and matrix rows apply to
  `.Value`;
- computes `address` as `min(uint(i), T._luslRecordLimit) * T._luslStride`,
  plus `S._luslOffset_Field` for each field of struct `S` and
  `uint(k) * E._luslStride` for each element of type `E`. Fixed arrays are named
  `Array<E, N>`. The clamp keeps a wrapped 32-bit product from reaching valid
  bytes. [Bounds checks](#development-bounds-checks) still wrap `k`;
- returns `bytes / T._luslStride` from `GetDimensions()`.

The code that includes the module defines the names it uses:

- an interface `_luslIRecordValue` with `static const uint _luslStride`, and
  conformances for every type a path names: scalars, vectors, `Array<T, N>` and
  the record structs;
- `static const uint _luslOffset_<Field>` for each field of a record struct,
  and `_luslRecordLimit` on each named struct;
- `_luslRecordReference<T>` and `_luslReadOnlyRecordReference<T>`, constructed
  from the buffer and a byte address, with a `Value` property. The writable
  one has a `[nonmutating] set`.

Buffers of other element types stay structured buffers. A name that matches no
struct is ignored, and without a match the module is byte-identical. The slot
table and the build report keep the structured-buffer kinds.

Two uses are `byte-address-record-access` errors (LUSL0703): an `Interlocked`
call whose destination is in such a record, and a write through an index of a
matrix or swizzle of a record field (the pinned Slang cannot assign through a
subscript of a property). Reads of those are accepted. The pinned Slang has no
Metal `GetDimensions` for byte-address buffers.

### Line mapping

The generated text carries `#line` directives, so Slang's diagnostics, and
debuggers that read them, name LUSL lines. A directive is written only where the
generated line would not already count to the right LUSL line. Code that a
macro produced maps to the macro's outermost use. `EmitResult::SourceMap` also
lists the generated line and the LUSL line and column of every declaration and
statement.

### Targets

`ShaderCompiler` checks one module against every portable target at once:
SPIR-V, WGSL and Metal. A type that one of them lacks therefore fails them all.
For example, WGSL has no 16-bit or 64-bit integers, so `int16` and `int64`
values fail the portable set, and the Slang diagnostic names the type.

Compilation checks whether the selected toolchain can emit an artifact.
Execution also requires the RHI to enable the features used by that artifact.
For example, Slang can emit WGSL for LUSL `float16`, but Ludus's WebGPU device
setup does not request `shader-f16`. The Vulkan device setup does not enable
optional 16-bit arithmetic or storage features. The Windows DXIL profile uses
Shader Model 6.0, while native 16-bit HLSL types require Shader Model 6.2 or
later. Use `float32` arithmetic and 32-bit integer types for shaders that must
run across the current profiles.
[WGSL extensions](https://www.w3.org/TR/WGSL/#enable-extension) ·
[Vulkan float16 arithmetic](https://docs.vulkan.org/refpages/latest/refpages/source/VkPhysicalDeviceShaderFloat16Int8Features.html) ·
[Vulkan 16-bit storage](https://docs.vulkan.org/refpages/latest/refpages/source/VkPhysicalDevice16BitStorageFeatures.html) ·
[DXC 16-bit scalar types](https://github.com/microsoft/DirectXShaderCompiler/wiki/16-Bit-Scalar-Types)

`float64` (`double`) has no Metal or WGSL spelling: neither language has a
64-bit floating-point type. The pinned Slang aborts with an internal error when
a `float64` value reaches either emitter, so the shader build replaces that
crash with `float64 is not available on Metal` (or `on WebGPU`) at the line Slang
was compiling, and the render-graph Error List shows it there. Ray programs
that reach Metal through SPIR-V and SPIRV-Cross report the same error. Use
`float32` and the `float32` constants (`TAU`, not `TAU_F64`) in shaders that
run on these devices. The error also names `DoubleFloat`, described below, for
compute and ray passes that need more precision. For native binary64 on Vulkan or Direct3D 12, see
[device admission and shader build options](../graphics/rhi.md#native-float64-shaders).
Use [Complex64](../foundation/math.md#ownership-and-precision) for binary64 complex
operations. Direct Slang transcendental calls can emit invalid SPIR-V or narrow in DXIL.

When a compute or ray shader on Metal or WebGPU needs extended precision (for
example propagation phase over thousands of wavelengths from `float32`
positions), use FoundationMath's explicit
[`DoubleFloat`](../foundation/math.md#double-float-binary32-pair) type
(`double_float.slang` / `foundation_math.luslh`). It stores a canonical pair of `float32`
values (~48 significant bits) and never substitutes implicitly for `float64`.
Convert the `float32` inputs before the arithmetic: widening a finished `float32`
result does not recover the precision it lost.
Metal compute and ray passes run with `MTLMathModeSafe`, preserving its
error-free transforms; Metal vertex and fragment stages compile with fast math
and reject `DoubleFloat` at build time.
[Metal Shading Language Specification, section 2.1 "Scalar Data Types"](https://developer.apple.com/metal/Metal-Shading-Language-Specification.pdf) ·
[WGSL plain types](https://www.w3.org/TR/WGSL/#plain-types-section)

For a target-specific variant, check arithmetic width and buffer layout
separately in the emitted shader. Verify the required features are enabled and
check the output on the target device from an installed-SDK build.

### Debug views

The emitted module's `#line` directives map each declaration and statement to
its LUSL line ([Line mapping](#line-mapping)). Slang diagnostics use them on
every target. Whether a *debugger* also shows LUSL depends on the target's
debug information, which `ShaderCompiler` emits when
`Request::ShouldEmitDebugInformation` is set. Each target is qualified by the
test "LUSL debug views name LUSL files and lines on each target":

| Target | Debug view | Evidence |
| --- | --- | --- |
| SPIR-V | Qualified | NonSemantic.Shader.DebugInfo.100: the `DebugSource` for the `.lusl` file embeds the LUSL text (not the generated module), and `DebugLine` records name LUSL statement lines |
| SPIR-V with ray queries | Qualified | The same records in the compute-only ray-query profile |
| Metal | Qualified | The MSL carries `#line` directives that name the `.lusl` file and give each statement its LUSL line |
| WGSL | Not available | WGSL has no line directive, and the pinned Slang writes no line information or source map into it. Browser validation errors name WGSL lines. LUSL reports its own errors on LUSL lines first, such as the [uniformity rules](#uniformity-rules) WGSL enforces |
| DXIL | Not yet qualified | Needs Windows evidence of the DXC debug parts; the option is passed through unchanged |

Qualification checks the artifacts; no interactive frame-debugger session is
part of it. Without the option, SPIR-V carries no debug records. Metal retains
line directives, and optimization can combine or remove statements and their
source locations. The option changes artifact bytes, so callers include it
in the build identity. Render-graph builds default to shader debug off. To
produce a debug artifact, pass the build command's `--shader-debug` option. The
Editor's [Target Code](../../development/code-editor.md#target-code) view shows
normal build Metal with shader debug off.

### Current limits

- **Floating constant expressions** such as `0.1 * 3.0` are evaluated in the
  target type when the shader runs. Only integer and bool constants are folded
  exactly.
- **GPU readback** covers wrapping, the zero rule and shift masks through a
  render graph (see [Render-graph programs](#render-graph-programs)). Not yet
  covered: bounds-check failures, which need the render graph to report
  `FAILURE_CODE_VARIABLE`, and the Metal loop code-generation measurement.

## luslc

`luslc` (`tools/luslc`) is the command-line front of the same library:

```bash
luslc check  --root shaders main/shade.lusl
luslc lower  --root shaders --define SHADOW_MODE=2 --bounds-checks --output out/shade.lusl.slang main/shade.lusl
luslc format --root shaders --show-style main/shade.lusl
luslc format --root shaders --check main/shade.lusl main/common.luslh
luslc format --root shaders --write --range 1840:0 main/shade.lusl
luslc migrate --root shaders --include-directory _ludus_ray main/shade.lusl
```

- **Snapshot.** Paths are `/`-separated and relative to `--root`, which
  defaults to the current directory. `luslc` reads the root file, then every
  file that `#include` and `extern slang` name, transitively. Each name is
  resolved beside the naming file, then from the root, as the preprocessor
  resolves it. The scan is lexical, so it may read files that a conditional
  group never uses. The snapshot keeps `ShaderCompiler`'s limits: 64 files and
  4 MiB.
- **Options:**
  - `--include-directory DIR` adds an include directory, relative to `--root`;
    repeat it for more.
  - `--define NAME=VALUE` passes a configuration value; repeat it for more.
  - `--style strict|warn|off` selects the [style setting](#style-rules).
  - `format --range OFFSET:LENGTH` formats the statements in a UTF-8 byte range of
    one file; repeat it for more. With `--layout-stdin` and a Slang file, the new
    space comes from the laid-out document on standard input.
    [`slang_format.py`](#format-slang) uses this.
  - `--argument-bindings compatible|directional` selects the
    [argument rule](#argument-rules); `directional` is the default.
  - `--bounds-checks` emits [development bounds checks](#development-bounds-checks).
  - `--byte-address-record STRUCT` makes `lower` spell the structured buffers of
    that struct as [byte-address records](#byte-address-records); repeat it for
    more, up to 64. `check` and `format` ignore it.
  - `--max-specializations N` sets the [specialization budget](#concepts-and-specialization),
    from 1 to 256 (the default).
  - `--report FILE` (`lower` only) writes the build report of the lowered module,
    one tab-separated record per line:
    `specialization <template file:line> <Shade<CarPaint>> <generated name>`,
    `groupshared-clear <entry file:line> <variable file:line> <unpadded bytes>`,
    `binding <variable file:line> <name> <kind> <slot>` and
    `vertex-input <entry file:line> <name> <location>`. Requests with defines
    also report `configuration-read-mask <bits in --define order>`.
- **`check`** reports diagnostics only.
- **`lower`** writes the Slang module to `--output`, or to standard output.
  The output file is replaced atomically.
- **`format`** formats each file:
  - `--show-style` [lists resolved properties and origins](#inspect-project-formatting) without formatting.
  - by default it prints the result;
  - `--check` fails for files that would change;
  - `--write` rewrites them in place.
- **`migrate`** plans the [argument migration](#argument-migration) of the listed
  modules together:
  - by default it prints the changes as a diff, and what it left unchanged with
    the reason; `--check` fails when there are changes and `--write` applies them;
  - it reads every older form and also drops the `out` and `inout` prefixes of
    parameter names. A header's parameters keep theirs unless `--all-callers` says
    that the listed modules are all that include it;
  - `--argument-bindings compatible` rewrites the calls and keeps every parameter
    name;
  - `--group` starts another set of modules with its own `--define` and
    `--include-directory` options, for programs with different configurations.

  Run `luslc format --write` afterwards to align the new operators.
- **Diagnostics** go to standard error, one per line:
  `main/shade.lusl:4:16: error LUSL0504 type-mismatch: ...`. Diagnostics from
  a macro also name the macro's use.
- **Exit codes:** 0 on success, 1 when a stage fails or a file cannot be read or
  written, 2 for a usage error.

## Language server

`luslc lsp` serves the [Language Server Protocol](https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/)
on standard input and output, over the same library the compilers use:

```bash
luslc lsp --root shaders --include-directory _ludus_ray
```

- **Workspace.** `--root` names the workspace; without it the server takes the
  client's `rootUri` from `initialize`. `--include-directory`, `--style` and
  `--argument-bindings` work as for `luslc check`. For an open `.luslh` header, use
  `--translation-unit main/shade.lusl` to preprocess the including module
  relative to the workspace root. The header keeps its own URI and edit
  positions. Open `.lusl` documents still use their own module.
- **Synchronization.** Documents open and change incrementally (UTF-16
  positions). Every change checks the document again, with the other open
  documents in place of their files on disk, and publishes its diagnostics:
  each carries its `LUSL0504`-style code, severity and the diagnostic name.
  Problems in an included file appear on the document's first line, naming the
  file and line.
- **Requests:**

  | Request | Result |
  | --- | --- |
  | `textDocument/definition` | The declaration of the name under the cursor, also in included files; on an argument label, the called function's parameter |
  | `textDocument/hover` | The declaration (`float32 Scale(in float32 value)`, `float32 power`; a parameter and its labels with their direction, such as `in float32 power`, `const in Light light` or `out float32 areaWorld`) or the expression's type |
  | `textDocument/semanticTokens/full` | One token per parameter declaration, use and label, with its declared direction; see [Parameter tokens](#parameter-tokens) |
  | `textDocument/documentSymbol` | Module-level declarations, with struct, enum and interface members |
  | `textDocument/formatting` | One edit with the [formatter](#formatting)'s layout, or none |
  | `textDocument/rangeFormatting`, `textDocument/rangesFormatting` | Whitespace edits for the [complete units](#format-a-selection-or-statement) in the ranges, or an error that says why a range was refused |
  | `textDocument/completion` | After `.`, the fields and methods of the struct; otherwise keywords, built-in and resource types, the module's names and the parameters and locals visible at the caret. At a call argument, first the [bindings](#same-name-bindings) that complete it |
  | `textDocument/signatureHelp` | The overloads of the function call around the caret, with their `///` documentation and the active parameter; see [Signature help](#signature-help) |
  | `textDocument/codeAction` | One preferred `quickfix` per diagnostic in the range whose [fix](#fixes) the server can offer, titled with the change (``Change `fixed4` to `float4` ``), then the [argument migrations](#argument-migration) that apply |

  Other requests answer `MethodNotFound`. `shutdown` then `exit` ends the
  server with status 0; `exit` alone, or the end of input, with 1.
- **Code actions.** `initialize` advertises `codeActionProvider` with the
  `quickfix` and `refactor.rewrite` kinds. Each repair carries the diagnostic as published and a
  `WorkspaceEdit` with the fix's edits in UTF-16 positions. The server checks
  its current text before it answers, so the edits match the latest change it
  received. When the client supports `documentChanges`, the edit names that
  document version and the client refuses it if its text has moved on. A
  document whose last change the server could not apply gets no actions until
  the client sends its full text. A diagnostic without a fix, a fix that a
  macro or configuration value withdrew, a fix in an included file and a
  request whose `context.only` excludes `quickfix` get no action.
- **Argument migrations.** With the caret in a call that can be migrated, **Write
  this call's arguments with direction operators** rewrites it. **Write every call
  in this file with direction operators** is offered when the author asks for
  actions, not when the client asks on its own. Under the directional rule, a
  prefixed parameter also offers **Drop the out and inout prefixes of this file's
  parameters**. The last two change several places, so their edits need
  confirmation. They are repairs (`quickfix`) under the directional rule and
  rewrites under the compatible one. A call that cannot be edited, for example
  because a macro writes an argument, has the action with its reason in
  `disabled` when the client declares `disabledSupport`.
- **Edits that need confirmation.** The `surface-visibility-origin` fix, **Use
  surface hit as visibility receiver**, moves the start of a ray. Its edits name
  a `ChangeAnnotation` with `needsConfirmation` and a description of the change.
  A client that does not declare `workspaceEdit.documentChanges`, or that sent no
  document version, does not receive this fix; one without
  `workspaceEdit.changeAnnotationSupport` receives it with no annotation. The server
  reads the headers again for each request while its last published check offers
  this fix, so a header that was briefly incomplete does not withdraw it.
- **In process.** The server is a library, `LanguageService`
  (`tools/luslc/language_service.hpp`), that answers one message at a time and
  writes no files. `luslc lsp` adds the standard input and output framing. The
  browser Editor calls the same library directly, since it cannot start programs.
- **Signature help.** `initialize` advertises `signatureHelpProvider`,
  triggered by `(` and `,` and retriggered by `)` and `=`; see
  [Signature help](#signature-help).
- **Limits.** Messages are bounded by twice `shader_compiler::MAX_SOURCE_BYTES`,
  and the snapshot keeps the compiler's file and byte limits. Built-in
  functions have no declaration to navigate to.
- **Evidence.** `luslc_tests` drives the server as a client would: diagnostics
  after opening, an incremental fix, definition in an included header, hover,
  symbols, member and name completion, formatting, unknown requests and the
  exit status. It applies the `logical-not`, `mul(matrix, vector)` and `fixed4`
  code actions, one after non-ASCII text on its line, until the document checks
  clean, and checks versioned answers after a change and the cases with no action.
  For both light types it applies the surface receiver fix to positional and named
  calls and compares the lowered module with a handwritten surface call.
  Its signature help cases use the SDK scene header (below).
  `DirectionalServiceTests` covers parameter tokens, same-name bindings and the
  migration actions, including the cases that offer nothing.

### Parameter tokens

The legend has one token type, `parameter`, with the modifiers `declaration`,
`in`, `out`, `inout` and `label`. A token exists only where the checker resolved
the name to a parameter, so its direction is never guessed from the spelling or
from an assignment:

```c
void AccumulatePower(in float32 contribution, inout float32 total)
{
    total = total + contribution; // both uses of total are `inout`
}
```

- A local, field or function with the same name has no token.
- In `queries <=> queries`, the left name is the callee's parameter and carries
  `label`. The right name is resolved in the caller and has a token only if it
  is one of the caller's own parameters.
- A source that does not check far enough to resolve its names gets no tokens, so
  an editor falls back to its syntax colors.

### Same-name bindings

At an argument of a call, completion offers whole bindings. Typing `quer` in
`RejectKnifeSample(quer, ...)` offers `queries <=> queries`, which replaces only
the typed prefix. The operator comes from the resolved declaration:
`launch = launch` for an input, `ray => ray` for an output.

A binding is offered when exactly one signature fits, the parameter is not bound
yet, and a visible variable has the parameter's exact name and a compatible type.
The checker must also accept it there. It rejects an uninitialized variable for
`inout` (but not for `out`), read-only storage, and a write that overlaps another
argument. When a binding is withheld, the ordinary suggestions stay. The item is
marked `preselect`, and its detail shows the parameter's declaration.

**In the editor.** The code editor registers LUSL (`.lusl`, `.luslh`; a
generated `.lusl.slang` module stays Slang):
- **Coloring** uses the LUSL compiler's keyword table, the fixed-width scalar,
  vector and matrix spellings (`float32x3`, `float32x4x4`) and the resource
  types. Brackets, comments, auto-closing pairs and smart indentation work as
  for Slang.
- **Format Document** and **Format Selection or Statement** run the LUSL
  formatter in process as one undoable edit. Every cursor, selection and fold
  stays with its code, in each view of the file. A source that does not lex is
  retained, with the reason in the status bar. See
  [Format shader source](../../development/render-graph-shader-editing.md#format-shader-source).
- **[Automatic formatting](../../development/render-graph-shader-editing.md#automatic-shader-formatting)**
  in the desktop editor can restrict a save to changed shader units and format
  completed statements and blocks while typing. Choose these options separately
  for LUSL and Slang in the source context menu.
- **Parameter colors** show the [parameter tokens](#parameter-tokens): input,
  output and inout parameters have their own theme colors, and a label keeps the
  plain parameter color. Hover names the direction. Highlighting never changes
  the text, its save state or undo history.
- **Completion, [signature help](#signature-help), Go to Definition and quick
  fixes** in a render-graph program's LUSL source use `luslc lsp`. A quick fix applies as one
  undoable edit, and the next check clears its diagnostic
  (`ludus_code_editor_tests`). When the server asks for confirmation, the editor
  first lists each change with its reason; **Cancel** is the default, and
  **Apply** changes nothing if the source or its package changed meanwhile. `ludus render-graph shader-context`
  stages what the program's lowering reads (the source, its headers, the SDK
  headers below `_ludus_ray` and the generated `_ludus_graph/graph_schemas.luslh`)
  and returns `luslc lsp --root <context> --include-directory ...` as the server
  for the editor to start. The editor edits the source itself, with no wrapper
  around it. For a header, the Editor passes the selected program's source
  as `--translation-unit`. Use an SDK with this option for header navigation.
  A repeated export leaves files that already hold the same bytes untouched, because the
  running server reads them.
  `luslc` comes from the project SDK's `bin` directory or
  `LUDUS_LUSLC`; a missing executable is reported with that repair.
- **The browser Editor** builds the context itself (`MakeRenderGraphLuslContext`)
  and calls the language service in process. The SDK headers are embedded. The
  four `_ludus_graph` headers are generated from the draft with the text the build
  gives them, and a test compares both generators over every shipped package:
    - `graph_schemas.luslh` and `graph_settings.luslh` come from the manifest.
    - `graph_payload.luslh` comes from the authored `ScenePayload` source.
    - `graph_resources.luslh` comes from the Buffer and texture ports of the graph
      and the graphs it imports. A Buffer record in a `.luslh` header is read with
      the LUSL front end instead of shader reflection; the header declares names
      and types only, never offsets.

  Resource members are listed by name, whichever port comes first in the graph.
  When an edit to the graph, the manifest or a record changes a generated header,
  the Editor prepares the context again.
- **Browser limits.** A program keeps syntax colors and formatting only when it
  includes `graph_resources.luslh` and one of its Buffer records is declared in a
  `.slang` source, or a Buffer enters from another graph of a package that uses
  record types. The status line names the Buffer and the repair or the native
  Editor. It also explains a missing `<Function>Resources` parameter, a record or
  payload that does not check and nodes that give one function different ports.
  For a header that several programs include, the Editor starts with the first
  program it can describe; the others stay in the **Shader context** list.

### Signature help

`textDocument/signatureHelp` answers for the innermost function call whose
argument list holds the caret. Nothing is answered after the call's `)`, in a
comment, on a preprocessor line, for a method call (`value.Name(`) or for a
built-in function.

- **Candidates** are the loaded declarations of that name visible at the call:
  functions of the document, its headers and their `extern slang` blocks, in
  declaration order. A specialized template is listed once.
- **Active parameter.** A named argument (`receiver = hit`) selects its
  parameter; a positional one takes the next position, so named arguments may
  be reordered or mixed with positional ones as calls allow. Nested calls
  answer for the innermost. When the checker resolved the call, its binding of
  the caret's argument names the parameter and the resolved overload is the
  active signature.
- **Viable overloads.** The answer lists the overloads that the written
  arguments other than the caret's can still bind to: by name, by position and,
  where the call was checked, by type. If none fits, every overload is listed.
  An unfinished call is checked in a private copy that ends after its completed
  arguments, closed with `)` and the enclosing blocks; if that copy does not
  parse, the function being edited is emptied instead. Published diagnostics
  always describe the real text.
- **Documentation** is the declaration's own `///` comment. `@param name`
  entries describe that parameter; other lines describe the signature. An
  overload written directly after another of the same name, with nothing but
  whitespace between them, shares the comment above the first. A declaration
  written by a macro has none. Signature help never adds text of its own, so a
  project header that declares a function with an SDK name shows only its own
  comment.
- **Positions** are UTF-16, like every request. Parameter labels are UTF-16
  offsets into the signature label when the client sets `labelOffsetSupport`,
  and their spelling otherwise. Each signature carries its own
  `activeParameter`.
- **Requests** are answered in order for the text the server holds when it
  reads them. `$/cancelRequest` needs no answer: the request it names has been
  answered already, and the client discards replies it no longer wants.
- **Limits.** At most 16 overloads are listed, and 64 delimiters may be open
  before the caret. A comment contributes at most 64 lines and 4 KiB of text.

The SDK scene header documents `TestVisibility` this way: pass a `SurfaceHit` as
`receiver` for a point on a scene surface, which starts the ray at
`SpawnSurfaceRay`'s offset, an `EdgeHit` for a checked diffraction point on a
mesh edge, or `originWorld` for an exact free point; all take
an `IncidentLightSample` or a legacy `LightSample`. See
[Choose a visibility receiver](../../development/render-graph-scene-shaders.md#choose-a-visibility-receiver).

`luslc_tests` checks the scene header's overloads for positional, named,
reordered and mixed calls, unfinished calls, a nested call, a line with
non-ASCII text before the caret, both label forms and the places with no
answer, and that the `EdgeHit` receiver is listed and explained. A project header that declares its own `TestVisibility` keeps its own comment.
`ludus_code_editor_tests` drives the same server from the code editor: it shows
the overloads, cycles them with Alt+PageUp/PageDown and discards a reply that
was dismissed with Esc or whose call changed before it arrived.
`test_render_graph_ray` exports a LUSL ray program's editing context and starts
`luslc lsp` with its arguments, as the editor does; the macOS batch runs it with
the installed `luslc` and SDK shader directory. An unfinished call costs one
private check of its repaired copy, as member completion on unparsed text does.

## LUSL in compiler requests

`ShaderCompiler` accepts a `.lusl` root. When `Request::Source` ends in
`.lusl`, `Compiler::Compile` lowers it with `LowerToSlang` before Slang sees
anything. The native worker does the same for requests it receives.

- **Snapshot.** Slang compiles the generated module at
  `Request::Source + ".slang"`, beside the source, so its `#include`
  directives resolve. A file already at that path in the snapshot is replaced.
- **LUSL fields of `Request`** apply only to a `.lusl` Source:
  - `Configuration`: the selected configuration values, visible as macros.
    `shader_language::ConfigurationValue` is the same record.
  - `Style`: the [style setting](#style-rules), `LanguageStyle::Strict` by default.
  - `ShouldCheckBounds`: [development bounds checks](#development-bounds-checks).
- **`ShouldEmitDebugInformation`** applies to Slang and LUSL sources alike. It
  asks for each target's standard debug information; see
  [Debug views](#debug-views). Sessions are cached per debug level, so a
  release artifact is the same bytes whether or not a debug compilation ran
  before it.
- **Results:**
  - `SourceReadMask` has one byte per request file. It counts the files that
    either the LUSL preprocessor or Slang read, so build identity tracks LUSL
    headers and the Slang files their `extern slang` blocks name.
  - `ConfigurationReadMask` records which configuration values the source read.
  - `GeneratedSource` holds the generated module, for read-only display and
    build identity.
- **Diagnostics** take Slang's form: `shaders/shade.lusl(5,16): error LUSL0504:
  expected uint32, found float32`. Existing consumers of compiler diagnostics,
  such as the editor's shader overlay, read them unchanged. LUSL warnings come
  before Slang's diagnostics, and Slang's diagnostics name LUSL lines through
  `#line`.
- **Failures.** If lowering fails, Slang does not run, and the result carries the
  LUSL errors with `CompileFailed`, or `InvalidRequest` for a malformed LUSL
  request such as an invalid configuration name.
- **Wire format.** The worker protocol carries the same fields as optional JSON
  members: `configuration` as `[name, value]` pairs, `style` and
  `bounds_checks` in requests; `configuration_read_mask` and
  `generated_source` in replies. Slang requests omit them. `debug_information`
  is an optional boolean for every request.
- **Worker identity.** The worker's implementation identity hashes the LUSL
  sources too, so build keys that record the worker change with the LUSL
  compiler.

## SDK declarations

LUSL is the default for game shaders and shared libraries. Include
`foundation_math.luslh` in place of the retired `math.luslh`. A standalone
installed CMake project can pass `INCLUDES "${Ludus_DIR}/shaders"` to
`ludus_compile_shader`. Slang projects keep including `math.slang`, which the
SDK ships at the same public path. Both languages call the implementation in
[math.lusl](../../../modules/foundation/math/shaders/math.lusl).

`foundation_math.luslh` declares FoundationMath's `math.slang` for LUSL:
- its [shader math and numeric constants](#shader-math-and-numeric-constants), plus constants such as
  `RANDOM_MAX_DIMENSION`;
- `RandomAddress`;
- its functions, from `ComputeErrorFunction` to `ApplyNormalWorld`;
- the [`LinearRgb` color space](#colors).

It is installed beside `math.slang` in `lib/cmake/Ludus/shaders`. Declarations
keep their Slang names and parameter names, so named arguments use the Slang
parameter names: `MakeRandomAddress(scope = id.xy, event = 0, dimension = 1)`.
A target test calls every declaration and compiles the module for SPIR-V, WGSL
and Metal.

Use `NearlyEqual(first, second, absoluteTolerance, relativeTolerance)` for
scalars. Pass zero for the relative tolerance when the comparison has a fixed
unit-based threshold. The three-argument `NearlyEqual` overload compares
`float32x3` positions by Euclidean distance in world units. Both overloads
reject non-finite operands and negative or non-finite tolerances.

```c
#include "foundation_math.luslh"

bool AreEdgeEndpointsNear(in float32x3 firstWorld,
                          in float32x3 secondWorld,
                          in float32 toleranceWorld)
{
    return NearlyEqual(firstWorld, secondWorld, toleranceWorld);
}
```

Slang shaders call the same overloads via `#include "math.slang"`.

#### Colors

`foundation_math.luslh` declares `space LinearRgb;`, the linear RGB space of shading
colors. Tag a color `float32x3<LinearRgb>`, or `float32x4<LinearRgb>` with
alpha. Like any [coordinate space](../../architecture/shading-language.md#matrices-and-coordinate-spaces),
the tag is erased when LUSL lowers to Slang. The compiler rejects a color that
meets a value in another space, such as a position in `World`.

```c
#include "foundation_math.luslh"

float32x3 Glow(in float32x3 radiance)
{
    float32x3<LinearRgb> glowTint = float32x3(1.0, 0.5, 0.25);
    return radiance * glowTint;
}
```

Slang has no spaces. `math.slang` names the same values with the aliases
`ColorRgb` (`float3`) and `ColorRgba` (`float4`):
`ColorRgb glowTint = float3(1.0, 0.5, 0.25);`. Slang does not check the alias;
it is a `float3`. In both languages, the code editor shows a
[color swatch](../../development/code-editor.md#color-swatches-and-scrubbing)
for literals declared with these types. A scene-interface program already
includes `math.slang` through `scene_shader.slang`. A package shader cannot
include it by name, because includes resolve beside the including file.

#### Shader math and numeric constants

Include `foundation_math.luslh` in LUSL or `math.slang` in Slang. The headers expose the
same typed constants for their shared scalar types.

| Group | Constants |
| --- | --- |
| Angles | `PI`, `TAU`, `HALF_PI`, `QUARTER_PI`, `INV_PI`, `INV_TAU` |
| Angle conversion | `DEGREES_TO_RADIANS`, `RADIANS_TO_DEGREES` |
| Exponentials and roots | `E`, `LN_2`, `LN_10`, `LOG2_E`, `LOG10_E`, `SQRT_2`, `INV_SQRT_2` |
| Signed integer limits | `INT16_MIN`, `INT16_MAX`, `INT32_MIN`, `INT32_MAX`, `INT64_MIN`, `INT64_MAX` |
| Unsigned integer limits | `UINT16_MAX`, `UINT32_MAX`, `UINT64_MAX`. All unsigned minima are zero. |
| Floating-point limits | `FLOAT16_EPSILON`, `FLOAT16_MIN_NORMAL`, `FLOAT16_MAX`, with the same names prefixed `FLOAT32_` and `FLOAT64_` for the other widths |

Angles, conversion factors, exponentials and roots use binary32 by default.
Append `_F64`, as in `PI_F64`, for the binary64 value. `EPSILON` is the gap from
one to the next larger representable value. `MIN_NORMAL` is the least positive
normal value and `MAX` is the greatest finite value. The least finite value is
`-MAX` for that width.

Using a constant of a capability-gated type requires the same target support
as any other value of that type. The shared headers can be included by 32-bit
shaders on every portable target. WGSL half-precision arithmetic requires its
`f16` extension and WebGPU's `shader-f16` device feature. The worker's portable
profile checks SPIR-V, WGSL and Metal together. For widths outside that common
set, use a supported native profile or lower with `luslc` and compile for a
specific target with Slang. Slang also exposes `INT8_MIN`, `INT8_MAX`, and
`UINT8_MAX` on targets that support 8-bit integer values.

`renderer_reference_bindings.luslh` declares the renderer reference kernels' bindings and Slang libraries
(`renderer_reference_bindings.slang`) for `renderer_reference_transport.luslh`: the `Parameters` fields and
buffers as `extern slang` variables, then the libraries' types, constants and functions. The import test supplies the `SceneValue` prototype that the kernel provides.
`renderer_reference_optical_bindings.luslh` adds the wave scene queries of the optical kernel.

`ray_shader.luslh` declares the ray callback types `Ray`, `RayLaunch` and
`RayHit` for [render-graph programs](#render-graph-programs). The ray wrapper
defines them before it includes a callback, so the header uses a path-less
`extern slang` block. `RayLaunch` declares the members every wrapper provides;
scene-interface wrappers add more, such as `SampleIndex`, which LUSL cannot read
yet.

`scene_shader.luslh` declares the [shared scene shader interface](../../architecture/shared-scene-shader-contract.md)
for scene-interface ray callbacks, in a path-less block, because the scene ray
wrapper includes `scene_shader.slang` before any callback:
- the enums `SceneQuery`, `SceneLightKind`, `SceneMaterialKind`, `MaterialModel`,
  `IncidentLightMeasure` and `LightSelectionPolicy`;
- `Ray`, the scene `RayLaunch` (with the camera and sampling state),
  `SceneContext`, `RayQueryContext`, `SurfaceHit`, `MaterialSample`,
  `LightInfo`, `SelectedLight`, `LightSample`, `IncidentLightSample`,
  `SceneLightSample` and `SceneInfo`;
- the public operations, from `TraceClosest`, `TestVisibility`,
  `MakeCameraRay` and `SpawnSurfaceRay` to `EvaluateMaterial`, `SelectLight`,
  `SampleIncidentLight`, both `SampleLight` overloads,
  `SampleUniformFloat01` for addressed or stream draws, `SampleUniformUInt` for
  bounded stream draws, and the array and vector overloads of
  `SampleSceneWeightedIndex`;
- the failure reasons as LUSL constants (`SCENE_FAILURE_AUTHORED_FIRST`, ...).

See [Migrate existing shader draws](../../development/render-graph-scene-shaders.md#migrate-existing-shader-draws)
for the call replacements in existing Slang and LUSL projects.

It includes `foundation_math.luslh`. A scene-interface program includes
`scene_payload.luslh`, which adds the default `ScenePayload` and
`TraceAndShade`; a graph with an authored payload source declares its own
`ScenePayload` and `TraceAndShade` in a path-less block instead:

```c
#include "scene_payload.luslh"

void ShadeMiss(in SceneContext scene, in Ray ray, inout RayQueryContext queries, inout ScenePayload payload)
{
    payload.Radiance = EvaluateEnvironment(scene, ray.DirectionWorld);
}
```

`scene_triangle_queries.luslh` declares the `TriangleQueries` interface that
[triangle query providers](../../development/render-graph-ray-passes.md#bind-triangle-query-providers)
implement, with `Hit`, `QUERY_MISS_TRIANGLE`, `QUERY_FAILED_TRIANGLE` and the
engine queries `TraceTriangleLoop` and `TraceComputeBvh` in a path-less block.
The scene ray wrapper defines them before it includes the build's generated
query entry. Neither query declares a default for `excludedTriangles`, so a
provider passes that argument explicitly. `triangle_loop_queries.luslh` and
`compute_bvh_queries.luslh` implement the interface with those queries. The SDK
catalog `query_providers.json` names them `Ludus.TriangleLoop` and
`Ludus.ComputeBvh` for the
[Algorithm Library](../../development/render-graph-ray-passes.md#use-the-algorithm-library).

**Maintaining an import.** Edit the LUSL owner and regenerate the Slang
module using the [shared helper workflow](../../architecture/shading-language.md#changing-a-shared-helper).
A compatible implementation edit leaves the public header alone. For a new
public symbol, add its import to the corresponding `.luslh` and list the
symbol in [public_imports.json](../../../tools/lusl-declarations/public_imports.json).
The `lusl_declarations_tests` check independently reflects each published
module with its wrapper prelude and compares every listed overload, type
and layout value. Reflection never writes the SDK headers.

## Interfaces and templates

L2a adds the nominal half of the [hybrid design](../../architecture/shading-language.md#interfaces-concepts-and-templates):
interfaces, conformance, extensions and templates constrained by interfaces.
Concepts and specialization follow in [the next section](#concepts-and-specialization).

```c
interface Material
{
    static const uint32 LOBE_COUNT;
    float32x3 Evaluate(in float32x3 normalWorld, in float32x3 lightWorld);
};

struct CarPaint : Material
{
    static const uint32 LOBE_COUNT = 3;
    float32x3 Albedo;
    float32x3 Evaluate(in float32x3 normalWorld, in float32x3 lightWorld)
    {
        return Albedo * dot(normalWorld, lightWorld);
    }
};

extension FoundationGgx : Material // an extern slang struct
{
    static const uint32 LOBE_COUNT = 1;
    float32x3 Evaluate(in float32x3 normalWorld, in float32x3 lightWorld)
    {
        return float32x3(Roughness);
    }
};

template <Material M>
float32x3 Shade(in M material, in float32x3 normalWorld)
{
    return material.Evaluate(normalWorld, lightWorld = normalWorld) * float32(M::LOBE_COUNT);
}
```

- **Interfaces** declare method requirements without bodies and `static const`
  requirements without values. They inherit other interfaces with a base list.
  An interface is a constraint, not a value type: a parameter or variable of
  interface type is an error that suggests a template parameter.
- **Conformance** is explicit. A struct names its interfaces in its base list,
  and an `extension` adds conformances and members to an existing struct,
  including an `extern slang` one. The checker verifies that each requirement,
  including those of base interfaces, is provided:
  - a method with the same name, parameter types, directions and return type;
  - a constant with the same name and type.

  Requirements of `extern slang` structs are left to Slang.
- **Struct constants:** `static const` members with constant values, read as
  `CarPaint::LOBE_COUNT`, or by name inside the struct's methods.
- **Templates** take interface-constrained parameters (`template <Material M>`) or
  unconstrained ones (`template <typename T>`) and declare one function.
  - Calls deduce every template argument from the arguments.
  - Each template parameter must be the type of some parameter.
  - A deduced type must conform to its constraints, through base interfaces too.
  - Inside the template, a value of type `M` offers the methods its constraints
    require, and `M::NAME` reads a constant requirement. Fields, `= 0` and
    designated initializers are not available for `M`, since its type is not
    known there.
  - At equal cost a function is preferred to a template.
  - Templates cannot be entry points.
- **Lowering.** Interfaces, base lists and extensions lower 1:1 to Slang
  `interface`, `struct Name : I` and `extension`. Templates lower to Slang
  generics (`float3 Shade<M : Material>(M material, ...)`), and calls pass
  their deduced arguments explicitly (`Shade<CarPaint>(paint, normalWorld)`).
  `M::NAME` becomes `M.NAME`. Call adapters for reordered named arguments
  become generic too.

## Concepts and specialization

L2b adds the structural half: concepts, `requires`, `if constexpr`, ordering
by constraints, and one specialized copy per concrete type.

```c
concept Opaque<T> = (T : Material) && (T::LOBE_COUNT == 1);
concept Layered<T> = (T : ClearcoatMaterial) && (T::LOBE_COUNT > 1);

static_assert(Layered<CarPaint> == true, "CarPaint must stay layered");

template <Material M>
float32x3 Shade(in M material, in float32x3 normalWorld) { /* general path */ }

template <Layered M> // Layered implies Material, so this overload is more constrained and wins
float32x3 Shade(in M material, in float32x3 normalWorld) { /* layered path */ }

template <Material M>
float32x3 ShadeWithFog(in M material, in float32x3 normalWorld, in FogParameters fog)
{
    float32x3 color = Shade(material = material, normalWorld = normalWorld);
    if constexpr (Opaque<M> == true)
    {
        color = ApplyFog(color = color, fog = fog);
    }
    return color;
}
```

- **Concepts** are compile-time booleans over type parameters. A constraint
  combines:
  - conformance tests `(T : Interface)`;
  - concept applications `Concept<T>`;
  - integer and bool constants;
  - `T::NAME` constants;
  - `&&`, `||`, comparisons and integer arithmetic.

  Concepts declare no members. Members stay in interfaces.
- **Evaluation** happens for concrete types.
  - A part that cannot be evaluated is false, not an error. For example,
    `Opaque<Stone>` is false for a struct without `LOBE_COUNT`, as with
    substitution failure in C++.
  - `&&` and `||` skip their right side once the left side decides.
- **Using concepts:**
  - `template <Concept T>` applies a one-type concept to a parameter.
  - `template <typename T> requires constraint` constrains any parameters.
  - `static_assert` and `if constexpr` read concepts as constant bools.
- **Overload choice.** Among templates that accept the arguments equally well,
  the most constrained one wins, by C++20's ordering by constraints over
  normalized atomic constraints ([temp.constr.order]).
  - Concept applications expand to their constraints.
  - A conformance to an interface implies conformance to its bases, which is how
    `Layered` subsumes `Material`.
  - Other atoms are identical only when they are the same expression of the
    same concept.
  - If neither template's constraints subsume the other's, the call is an
    `invalid-constraint` error; the compiler never picks silently.
- **`if constexpr`** takes a constant bool. Only the branch it selects is
  type-checked, analyzed and lowered; the other gets its syntax checked only.
- **Specialization.** Which templates become a Slang generic and which get one
  copy per concrete type:
  - **Slang generic:** a template constrained only by interfaces, without
    `if constexpr`, and calling no specialized template by name.
  - **Specialized:** every other template. Each concrete set of type arguments
    that a call reaches gets its own copy, checked with the parameters bound to
    those types. Flow rules run on each copy.

  A specialized template calls others with concrete types, so a call from a
  generic template is an error. Copies are named `_luslSpecialization<k>_Name`
  in first-use order. Each one counts toward `MAX_SPECIALIZATIONS`.
- **Budget.** `CheckOptions::SpecializationBudget` (default and maximum
  `MAX_SPECIALIZATIONS`) caps the copies of one translation unit, so a package
  keeps the compile cost it declared. The call that needs one more is a
  `specialization-budget` error. Its message offers two repairs: raise the
  budget, or constrain the template by interfaces only, so it lowers to one
  Slang generic.
- **Build report.** `EmitResult` (and `LoweringResult`) lists:
  - `Specializations`, such as `Shade<CarPaint>` with its generated name;
  - `GroupsharedClears`, with each cleared variable's unpadded bytes per entry
    point.

## Render-graph programs

Scene shader templates include the generated `graph_resources.luslh` and
declare an `in <FunctionName>Resources resources` parameter. Connected Buffer
ports supply the members, with `GetCount()` and `Load(index)` on readable views
and `Store(index, value)` on writable views. The language server checks the same
generated declarations as the build. See [access a Buffer by port
name](../../development/render-graph-ray-passes.md#access-an-ordered-buffer-by-port-name).

Textures marked **Shader read/write** also appear by port name in
`resources`. Each texture view exposes `GetDimensions()`,
`Load(positionPixel)`, and `Store(positionPixel, value)`. See
[write a texture by port name](../../development/render-graph-ray-passes.md#write-a-texture-by-port-name-from-a-ray-shader).

A render-graph program's `source` may name a `.lusl` file:

```json
{
  "id": "Miss",
  "stage": "miss",
  "source": "main_shaders/miss.lusl",
  "function": "ShadeMiss",
  "input": "Ray",
  "output": "Color",
  "bindings": []
}
```

```c
#include "ray_shader.luslh"

float32x3 ShadeMiss(in Ray ray)
{
    return float32x3(0, 0, 1);
}
```

- **Lowering.** The build lowers each `.lusl` source once with `luslc`, from
  the same captured snapshot as the rest of the build
  (`scripts/python/ludus_tools/render_graph_language.py`). SDK headers resolve
  from `_ludus_ray`, where ray builds stage engine helpers. The generated module
  joins the snapshot at `<source>.slang`, and the program names it from then on,
  so wrappers, closures, caches and diagnostics treat it as authored Slang.
- **Engine recipes.** A forward-profile wrapper (`render_graph_forward.py`)
  includes a renderer recipe whose `recipes.json` source is `.lusl` through its
  generated module: the build captures the recipe and every file it names, lowers
  it once per configuration (with `LUDUS_DXIL` at `0` and `1` when it names the
  macro), and suffixes its generated `_lusl` helpers per recipe, so a wrapper can
  also include a lowered authored program. A configuration is the recipe's
  `recipes.json` `defines` with the macros the wrapper selects
  (`LUDUS_GRAPH_REALTIME`, `LUDUS_GRAPH_SURFACE_CHART`) set to `1`. Each one joins
  the snapshot at `<source>.<digest>.slang`. Every forward-profile graph then needs
  `luslc`, which the installed SDK provides.
  Slang diagnostics name LUSL lines through `#line`.
- **Finding `luslc`.**
  - Build-tree graphs use the `luslc` target.
  - Installed SDKs use their `bin/luslc`.
  - `LUDUS_LUSLC` overrides both, for example for the CLI or editor live builds.
  - A graph without LUSL programs needs no `luslc`.
- **Build identity.** The generated module's bytes are part of each program's
  source closure. Packages with LUSL programs also record the `luslc` executable
  and the lowering module, so a new compiler rebuilds them.
- **Specialization budget.** A package may declare `budgets.specializations`
  in its build manifest, beside `budgets.programs`:

  ```json
  "budgets": { "configurations": 8, "programs": 16, "specializations": 8 }
  ```

  It bounds the template specializations of all the package's LUSL sources
  together. Each source is lowered with that budget, and the build then rejects
  a package whose sources need more in total. The message names the count, the
  required budget and the source with the most. Without the key, each source
  keeps the engine limit of 256. `luslc` owns that limit, so a larger value is
  a `luslc` usage error that names it.
- **Build report.** `build-report.json` gains a `lusl` object, keyed by source,
  with each source's `specializations` (template location, name and generated
  name) and `groupshared_clears` (entry point, variable and unpadded bytes).
  Configured sources also report `configuration_reads`, a map from macro name
  to the selected integer value for each set bit in the preprocessor's read mask.
  Every build lowers again, so cache hits report them too.
- **Configuration values.** An authored LUSL program in `.lushader.json` may
  declare `"configuration_values": {"SHADOW_MODE": 2, "USE_SHADOWS": true}`.
  Values are signed 32-bit integers or Booleans (passed as `0` or `1`).
  Use the macro in the LUSL source, for example `#if SHADOW_MODE == 2`.
  Programs sharing a source share one translation unit and must select the
  same values. For multiple selections, declare distinct program records with
  separate entry files and assign them through the graph's existing shader
  program choices. Each linked stage keys its generated source and the macros
  the preprocessor read. Editing an unread value reuses the cached stage.
  Runtime parameters and graph options remain separate from these authored
  compile-time inputs.
- **Style setting.** The project-wide key is the CMake cache variable
  `LUDUS_LUSL_STYLE`, with the values `strict` (the default), `warn` and `off`.
  A game project sets it once, in its `CMakeLists.txt` before compiling graphs or
  in its presets. `ludus_tools` builds outside CMake read the `LUDUS_LUSL_STYLE`
  environment variable. The engine repository always builds `strict`.
- **Schema declarations.** The schema generator has a LUSL output. For each LUSL
  source that a `vertex`, `fragment` or ray program names, the build writes
  `graph_schemas.luslh` below the `_ludus_graph` include directory. It holds a
  path-less `extern slang` block with:
  - the schemas those programs read and write, as structs in name order (ray
    callbacks read `Ray`, `RayLaunch` and `RayHit` from `ray_shader.luslh`
    instead);
  - their bindings, in name order: raster bindings as read-only uniform
    structs, ray bindings as `StructuredBuffer<S>` (`"access": "Read"`) or
    `RWStructuredBuffer<S>`, the structured buffers the ray wrapper declares.

  ```c
  #include "graph_schemas.luslh"

  float32x4 PSMain(in RasterVarying value)
  {
      return float32x4(material.Tint * material.Gain, 1.0);
  }
  ```

  For the `rg2/bound` manifest, the header declares `Material`, `RasterVarying`
  and `RendererStatic`, then `Material material;`. The generated raster wrapper
  declares the same structs and bindings in Slang before it includes the
  lowered module, so the header itself emits nothing. Programs of one source
  that bind one id to two schemas are a build error. The header is not part of
  the package; the lowered module's bytes are.
- **Current limits:**
  - Ray callbacks use the [ray callback declarations](#sdk-declarations):
    `ray_shader.luslh` for the Ray/Color profile, `scene_payload.luslh` (with
    `scene_shader.luslh`) for scene-interface techniques. Graph-owned typed storage belongs to a single ray job. Its contents persist
    across submissions until the graph replaces the storage.
  - Render-graph builds emit no development bounds checks.
- **Evidence:**
  - `rg2_bound_lusl` selects a color branch through a configuration macro.
    Its GPU test compares every output byte with the equivalent Slang package.
  - `rg2_raytracing_lusl` is `rg2_raytracing` with its generation, miss and
    closest-hit callbacks ported to LUSL. A GPU test renders both packages and
    compares every pixel of three frames.
  - `rg2_lusl_semantics` colors its miss pixels with checks computed on the
    GPU: wrapping of signed `+`, `-`, `*`, negation and `++`, the zero rule on a
    struct with an array and a defaulted field, and masked shift counts.
    On Metal this exercises the unsigned-arithmetic rewrite.
  - `rg2_material_permutation_lusl` and `rg2_material_permutation` are the L2
    acceptance sample. Their closest-hit callback shades the bands of each
    triangle as Plastic, CarPaint and Velvet:
    - the LUSL version uses concepts, overload ordering and `if constexpr`, with
      `budgets.specializations` declared;
    - the Slang version uses Slang interfaces and generics, with the
      permutation spelled out by hand.

    A GPU test compares every pixel of three frames, and checks that the first
    frame shows each material and the miss color.
  - `rg2_traversal_parity_lusl` is `rg2_traversal_parity` with its
    scene-interface callbacks in LUSL, against the generated scene
    declarations. A GPU test renders a room with nested blocks through both
    packages; every pixel encodes exact hit, secondary-hit and visibility
    outcomes, and the images are identical.
  - The [installed SDK ray-storage comparison](#ray-storage-comparison) runs
    uniform and mixed control flow in LUSL and hand-authored Slang.
  - `rg2_bound_lusl` is the L3 acceptance graph. It is the raster graph
    `rg2_bound` with its vertex, color and depth callbacks ported to LUSL,
    reading `graph_schemas.luslh`. A GPU test renders both packages with two
    draws of different material values and compares every pixel.
    `rg2_bound_lusl_variant` cooks the same graph with the color calculation
    extracted into a helper called with named arguments in a different order
    from its parameters. It keeps the original arithmetic and bindings. The
    test also compares every output byte of the two LUSL packages on the same
    backend.

### Ray-storage comparison

Build `ludus_sdk_ray_storage_consumer` in the native renderer SDK suite and run
`ctest --test-dir out/renderer-sdk -V --no-tests=error -R '^ludus_sdk_ray_storage_'`.
Each language runs its uniform control and mixed package on one device. Both
use the same two-by-two graph. The Editor's shader-assistance test checks
the generated read-only and writable declarations. Each cook checks reflection
at slots 6 and 7, field offsets 0 and 8, and a 16-byte stride. The consumer
checks the decoded bindings and activates each package separately.

The sample index is uniform. Each pixel writes its own record on the first
submission. After completion the host checks four black sums with count one.
On the second submission each pixel reads its horizontal neighbor and its
own zero-initialized reference. The control reads the same components in
every lane. In the mixed callback even pixels add a scalar to the second
field and odd pixels take the first field. Both use the scalar for blue.
The two pixels in each row take opposite paths in the same 64 × 1 × 1
workgroup. This adapts the divergence and liveness ideas from
[Xiao et al., PLDI 2025, §§4.2–4.3](https://daoyuan14.github.io/papers/PLDI25_ShaDiv.pdf)
to deterministic inputs.

On 2026-12-11, Metal on Apple M5 (macOS 26.6, driver build `25G72`) matched
the independent host sums below with count two in both languages. Redirecting
the control's red read in lowered LUSL still cooked and the host rejected
pixel zero at `(6, 6, 10)`.

| Pixel in row order | Uniform RGB | Mixed RGB |
| --- | --- | --- |
| 0 | (14, 6, 10) | (26, 30, 16) |
| 1 | (13, 5, 9) | (1, 5, 14) |
| 2 | (16, 8, 12) | (32, 36, 20) |
| 3 | (15, 7, 11) | (3, 7, 18) |

Both mixed kernels retained `OpBranchConditional` on pixel parity in the
Metal build's SPIR-V intermediate. The emitted Metal source retained
`if/else` with the scalar computed before the branch and used after it.
Neither stage converted that branch to a select. The driver's final machine
code was not inspected.

| Package | Emitted Metal `GraphRayCompute` SHA-256 |
| --- | --- |
| `ray_storage_lusl` | `f60485bb6ed4bf7b958dadf2792c06b7b41a0aedab78c3bc02f9daf01a5f9e1e` |
| `ray_storage_lusl_mixed` | `dfb1523ba94115840208780720cf7c3cb5c892f11a8a54a4368e4dccc0f7404d` |
| `ray_storage_slang` | `9749b478d5741f6f61269d91a7c1d19112d6ffdf31b3f1f19a1f6f4a9564bbe1` |
| `ray_storage_slang_mixed` | `54922e6091ad5c1794d573793598247192395f7055e1ed9e424976adf815533a` |

The same tests run on Vulkan. [Issue 2997](https://github.com/The-Ludus-Project/Ludus/issues/2997)
tracks execution on a physical device with inline ray queries. A capability
skip or inspection of the Metal intermediate leaves that gap open.

## Tests and fuzzing

`ludus_shader_language_tests` (CTest labels `unit;shader;tooling`) covers:

- the lexer;
- every directive, the C rescanning rules, and `#` and `##` with placemarkers;
- conditions, configuration values, includes and request validation;
- every grammar construct as a golden tree, the parser's syntax rules, and
  error recovery;
- each checker rule with a failing case, and the model's types, symbols,
  bindings and constants;
- each flow and style rule, the style setting, and every fix applied to the
  source and checked again;
- directional argument bindings under both argument rules: each operator and
  repair, naming at every style setting, atomic labels, evaluation order, and
  the same generated Slang as the marked calls, and labels that keep a dropped
  prefix (`directional_argument_tests.cpp`);
- the parameter occurrences and resolved arguments published to tools
  (`parameter_binding_tests.cpp`);
- the argument migration: whole calls, renames, each reason to leave text
  unchanged, several programs and a second run without edits
  (`argument_migration_tests.cpp`);
- the formatter's golden layout, token preservation and idempotence;
- every lowering rule as generated Slang text, the source map and bounds-check
  sites, `extern slang` includes, and lowering failures;
- resource rules, slot and location assignment, stage-interface errors and the
  slot table (`binding_tests.cpp`);
- limits and determinism.

Seeded random tests run the preprocessor, the parser, the formatter and the
checker over token mixtures.

`ludus_shader_language_target_tests` compiles lowered modules with the pinned
Slang through `ShaderCompiler`, for SPIR-V, ray-query SPIR-V, WGSL and Metal,
with and without bounds checks. It also checks:
- that Slang diagnostics name LUSL lines;
- how the portable set treats 16-bit integers;
- `.lusl` requests: read masks, configuration values, diagnostics and the style
  setting;
- the [SDK declarations](#sdk-declarations).

On Windows it also compiles the resource-query, atomic and barrier modules to
signed DXIL. The Windows runtime qualification runs it.

It is built when the native compiler library is (`LUDUS_BUILD_SHADER_WORKER=ON`).
`luslc_tests` runs `luslc` on temporary snapshots and checks that every `.lusl`
and `.luslh` file in the repository is formatted. The worker protocol test
sends a `.lusl` request through a running worker. `test_render_graph_language.py`
covers render-graph lowering with a stand-in `luslc`. The GPU tests of
`ludus_render_graph_ray_tests` cover ported pixels and defined behavior.

For coverage-guided fuzzing with native Clang, configure with
`-DLUDUS_BUILD_SHADER_LANGUAGE_FUZZERS=ON` and run `ludus_shader_language_fuzzer`.
- Its input is split at the first zero byte into a root module and one header.
- It preprocesses, parses and checks the snapshot with style rules off, lowers
  it with and without bounds checks, and formats the root.
