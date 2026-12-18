#pragma once

#include <ludus/foundation/base/types.h>

/// @file
/// Admission limits owned by the LUSL front end (docs/architecture/shading-language.md).
///
/// The number of files and total source bytes in one snapshot are owned by the shader compiler
/// (`shader_compiler::MAX_SOURCE_FILES` and `shader_compiler::MAX_SOURCE_BYTES`), because LUSL
/// sources travel in the same snapshot as the Slang sources they lower to. Exceeding a limit below
/// produces a diagnostic and a failed result; it never truncates output.
namespace ludus::tooling::shader_language
{
/// Most tokens lexed from one file or configuration value.
inline constexpr foundation::usize MAX_FILE_TOKENS = foundation::usize{1} << 20;
/// Most tokens in one preprocessed translation unit.
inline constexpr foundation::usize MAX_OUTPUT_TOKENS = foundation::usize{1} << 20;
/// Most PreprocessRequest::IncludeDirectories, including the renderer shared library roots.
inline constexpr foundation::usize MAX_INCLUDE_DIRECTORIES = 16;
/// Deepest `#include` nesting; the root file is depth one.
inline constexpr foundation::usize MAX_INCLUDE_DEPTH = 32;
/// Deepest nesting of `#if` groups in one translation unit.
inline constexpr foundation::usize MAX_CONDITIONAL_DEPTH = 64;
/// Deepest parenthesis and operator nesting inside one `#if` or `#elif` expression.
inline constexpr foundation::usize MAX_CONDITION_NESTING = 64;
/// Most distinct macro names, defined or undefined, including configuration values.
inline constexpr foundation::usize MAX_MACROS = 4096;
/// Most parameters of one function-like macro.
inline constexpr foundation::usize MAX_MACRO_PARAMETERS = 32;
/// Deepest nesting of macro-argument expansion, such as `F(G(H(x)))`.
inline constexpr foundation::usize MAX_MACRO_EXPANSION_DEPTH = 32;
/// Most macro expansions performed while preprocessing one translation unit.
inline constexpr foundation::usize MAX_MACRO_EXPANSIONS = foundation::usize{1} << 18;
/// Most bytes of token spellings created by `#`, `##` and configuration values.
inline constexpr foundation::usize MAX_SYNTHESIZED_BYTES = foundation::usize{1} << 20;
/// Most configuration values in one request.
inline constexpr foundation::usize MAX_CONFIGURATION_VALUES = 256;
/// Longest configuration value name or value text, in bytes.
inline constexpr foundation::usize MAX_CONFIGURATION_TEXT_BYTES = 1024;
/// Most syntax tree nodes produced by parsing one translation unit.
inline constexpr foundation::usize MAX_SYNTAX_NODES = foundation::usize{1} << 21;
/// Deepest nesting of statements and expressions the parser accepts. The parser recurses once per
/// level, so this bound also keeps the browser build within its stack.
inline constexpr foundation::usize MAX_SYNTAX_DEPTH = 64;
/// Most interned types in one semantic model, built-in types included.
inline constexpr foundation::usize MAX_SEMANTIC_TYPES = foundation::usize{1} << 16;
/// Most symbols in one semantic model, built-in functions included.
inline constexpr foundation::usize MAX_SYMBOLS = foundation::usize{1} << 20;
/// Most parameters of one function, and most arguments of one call.
inline constexpr foundation::usize MAX_FUNCTION_PARAMETERS = 64;
/// Most type parameters of one template.
inline constexpr foundation::usize MAX_TEMPLATE_PARAMETERS = 8;
/// Most specializations of templates in one translation unit; each is a generated function, so
/// the budget bounds the generated code (docs/architecture/shading-language.md).
inline constexpr foundation::usize MAX_SPECIALIZATIONS = 256;
/// Deepest nesting of concept applications while a constraint is evaluated.
inline constexpr foundation::usize MAX_CONSTRAINT_DEPTH = 32;
/// Resource register slots of one translation unit, including each array element.
/// The RHI enforces its own binding and descriptor limits when creating pipeline layouts.
inline constexpr foundation::usize MAX_BINDINGS = 64;
// Portable stage-layout limits. Thanks to the W3C GPU for the Web Working Group, WebGPU, § 3.6.2
// "Limits" (maxVertexAttributes, maxInterStageShaderVariables) and the inter-stage interface
// validation that counts front_facing: https://www.w3.org/TR/webgpu/#limits; and to The Khronos
// Group, Vulkan specification, "Required Limits" (maxVertexInputAttributes,
// maxVertexOutputComponents, maxColorAttachments):
// https://docs.vulkan.org/spec/latest/chapters/limits.html

/// Vertex input attributes of one vertex entry point, struct fields flattened. Vulkan's
/// `maxVertexInputAttributes` and WebGPU's `maxVertexAttributes` guarantee 16, and the RHI admits
/// at most 16, so a module that passes LUSL can create its pipeline on every portable target.
inline constexpr foundation::usize MAX_VERTEX_ATTRIBUTES = 16;
/// Inter-stage variables of one module: the stage-interface varyings, plus, for a fragment entry
/// point, one for `: FrontFacing`, which WebGPU counts against the same limit. `: ClipPosition` is
/// not counted. WebGPU's default `maxInterStageShaderVariables` is 16, and Vulkan's 64 guaranteed
/// vertex-output components are 16 four-component locations. A compatibility-level WebGPU device
/// admits 15; LUSL checks the core limit.
inline constexpr foundation::usize MAX_INTER_STAGE_VARIABLES = 16;
/// Color targets one fragment entry point writes. Vulkan guarantees four color attachments
/// (`maxColorAttachments`), and the RHI creates raster pipelines with at most four.
inline constexpr foundation::usize MAX_COLOR_TARGETS = 4;
/// Most elements of one array dimension.
inline constexpr foundation::usize MAX_ARRAY_LENGTH = foundation::usize{1} << 20;
/// Most diagnostics retained for one request; later ones are counted as dropped.
inline constexpr foundation::usize MAX_DIAGNOSTICS = 256;
/// Longest retained diagnostic message, in bytes; longer messages are clipped.
inline constexpr foundation::usize MAX_DIAGNOSTIC_MESSAGE_BYTES = 256;
/// Most lowered IR nodes for one translation unit. Lowering duplicates the statements of cases
/// that fall through, so this exceeds MAX_SYNTAX_NODES.
inline constexpr foundation::usize MAX_IR_NODES = foundation::usize{1} << 22;
/// Most generated Slang helpers (zero values, initializers, wrapping operations, call adapters)
/// for one translation unit.
inline constexpr foundation::usize MAX_GENERATED_HELPERS = foundation::usize{1} << 16;
/// Most EmitOptions::ByteAddressRecords names in one request.
inline constexpr foundation::usize MAX_BYTE_ADDRESS_RECORDS = 64;
} // namespace ludus::tooling::shader_language
