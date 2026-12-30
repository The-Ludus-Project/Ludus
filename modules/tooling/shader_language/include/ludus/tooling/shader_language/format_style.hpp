#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/hash/sha256.hpp>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/tooling/shader_language/status.hpp>

/// @file
/// Project-local shader formatting configuration shared by host tools and the editor.
namespace ludus::tooling::shader_language
{
/// Increment when the Ludus defaults or the interpretation of an option changes.
inline constexpr foundation::uint32 FORMAT_STYLE_VERSION = 4;
/// Maximum bytes in one on-disk or staged shader configuration.
inline constexpr foundation::usize MAX_STYLE_BYTES = foundation::usize{64} * 1024;
/// Maximum UTF-8 bytes in a dotted option name.
inline constexpr foundation::usize MAX_STYLE_KEY_BYTES = 128;
/// Maximum UTF-8 bytes in one scalar, serialized list or repair.
inline constexpr foundation::usize MAX_STYLE_VALUE_BYTES = 256;
/// Bounded text for a style value or explanation.
using StyleText = foundation::StaticString<MAX_STYLE_VALUE_BYTES>;
/// Project-relative configuration path, or "Ludus" for the preset.
using StylePath = foundation::StaticString<foundation::filesystem::MAX_PATH_BYTES>;

/// Effect of a requested property on the shader style.
enum class StyleDisposition : foundation::uint8
{
    Compatible,   ///< Direct assignment.
    Translated,   ///< Shader subset or a spelling translated to a canonical key.
    Protected,    ///< Ignored because it could change tokens or protected ranges.
    Inapplicable, ///< No corresponding shader syntax.
    Unsupported,  ///< Unknown import, subject to the final unsupported-option policy.
    Error,        ///< Invalid configuration. Never format with this result.
};

/// One attempt to set a leaf, including ignored and overridden requests.
struct StyleProperty final
{
    StylePath Path;                                              ///< Origin relative to the pinned project.
    foundation::usize Line = 0;                                  ///< One-based key line, zero for a built-in value.
    foundation::StaticString<MAX_STYLE_KEY_BYTES> Key;           ///< Dotted canonical property name.
    StyleText Value;                                             ///< Unquoted scalar or entire bracketed list.
    StyleDisposition Disposition = StyleDisposition::Compatible; ///< How this request was handled.
    StyleText Repair; ///< Explanation and action for a nontrivial translation or rejection.
};

/// Bytes that a property row needs beyond its fields: the line number, punctuation and disposition.
inline constexpr foundation::usize MAX_STYLE_ROW_PUNCTUATION_BYTES = 64;
/// Largest text of one property row: an origin, a key, a value, a disposition and a repair.
inline constexpr foundation::usize MAX_STYLE_ROW_BYTES = foundation::filesystem::MAX_PATH_BYTES + MAX_STYLE_KEY_BYTES +
                                                         MAX_STYLE_VALUE_BYTES * 2 + MAX_STYLE_ROW_PUNCTUATION_BYTES;
/// Bounded text of one property row, without a line ending.
using StyleRowText = foundation::StaticString<MAX_STYLE_ROW_BYTES>;

/// Describe a property as `path:line: key = value`. A disposition other than Compatible follows in brackets
/// with the repair, as in `.clang-format:3: SortIncludes = true [protected] Preserve ...`.
///
/// `luslc format --show-style` prints these rows. The editor sends the same rows to the shared Slang adapter
/// (`ludus_tools/slang_format.py`), so both routes translate one resolution.
/// @param property Any property or diagnostic of a FormatStyle.
/// @return The complete row. Every field is bounded, so a row is never clipped.
[[nodiscard]] StyleRowText DescribeStyleProperty(const StyleProperty& property) noexcept;

/// Language of the authored source, independent of the name of a virtual buffer.
enum class ShaderDialect : foundation::uint8
{
    Lusl,  ///< LUSL source or header.
    Slang, ///< Slang source or header.
};

/// A positive or negative lookup retained to revalidate a style without directory watchers.
struct StyleProbe final
{
    StylePath Path;                  ///< Candidate under the pinned root.
    bool IsPresent = false;          ///< False if missing at the previous lookup.
    foundation::Sha256Digest Digest; ///< Digest of all bytes when present.
};

/// Owned resolution snapshot. Only Ready permits formatting. Treat published fields as read-only.
struct FormatStyle final
{
    Status Outcome = Status::InvalidRequest;      ///< Last resolution status.
    ShaderDialect Dialect = ShaderDialect::Lusl;  ///< Language used to resolve this snapshot.
    StylePath Source;                             ///< Authored path, empty for untitled sources.
    foundation::Sha256Digest Revision;            ///< Content revision of the search within the project.
    foundation::Array<StyleProbe> Probes;         ///< Every searched file including missing nearer candidates.
    foundation::Array<StyleProperty> Properties;  ///< Preset first, then layers in application order.
    foundation::Array<StyleProperty> Diagnostics; ///< Bounded warnings or errors with repair locations.

    /// Last applicable assignment, or null on failure or for an unknown key. Borrows this snapshot.
    /// @param key Dotted UTF-8 name without a trailing terminator.
    [[nodiscard]] const StyleProperty* FindOrNull(foundation::BorrowedView<const char> key) const noexcept;
};

/// A mapping entry in a staged configuration. Offsets count UTF-8 bytes from the start of the draft.
/// For an empty root flow mapping, Key is empty and Value points just after the opening brace.
struct StyleBinding final
{
    foundation::StaticString<MAX_STYLE_KEY_BYTES> Key; ///< Dotted key including parent mappings.
    foundation::usize Start = 0;                       ///< First byte of the key.
    foundation::usize Value = 0; ///< First byte of the value or end of the opening line for block containers.
    foundation::usize End = 0;   ///< Exclusive end of the pair, including any block list items.
    bool IsFlow = false;         ///< Pair inside braces, separated by commas.
};

/// Resolve as if the source directory contained the supplied .lusl-format bytes. Does not write any file.
/// The root, source and dialect have the same contract as ResolveFormatStyle. An untitled buffer can
/// preview a standalone preset. Both input views must remain valid until return. The snapshot and the
/// mapping locations are replaced on each call. Only use them on Ready. The revision includes the
/// staged bytes and inherited probes. Returns Failed for invalid style or OutOfMemory on allocation failure.
[[nodiscard]] Status PreviewFormatStyle(const foundation::filesystem::Directory& root,
                                        foundation::BorrowedView<const char> source,
                                        ShaderDialect dialect,
                                        foundation::BorrowedView<const char> draft,
                                        foundation::Array<StyleBinding>& outBindings,
                                        FormatStyle& outStyle) noexcept;

/// Resolve the Ludus preset and project overrides without writing or launching another tool.
/// @param root Pinned owning workspace, unused for an untitled source.
/// @param source Canonical slash-separated path relative to root, without a terminator. Pass a virtual
/// source's authored backing path even before creation, or an empty view if it has none.
/// @param dialect Authored language.
/// @param inoutStyle Caller-owned single-entry cache. Revalidates all lookups on request, replacing
/// stale data even on failure. Do not share concurrently. Input views must outlive the call.
/// @return Ready for a usable style, Failed for a configuration error or OutOfMemory on allocation failure.
[[nodiscard]] Status ResolveFormatStyle(const foundation::filesystem::Directory& root,
                                        foundation::BorrowedView<const char> source,
                                        ShaderDialect dialect,
                                        FormatStyle& inoutStyle) noexcept;
} // namespace ludus::tooling::shader_language
