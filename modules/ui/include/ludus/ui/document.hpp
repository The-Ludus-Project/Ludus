#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/localization/catalog.hpp>
#include <ludus/ui/context.h>

namespace ludus::ui
{
/// Authoring v1 is for small panels. Larger runtime trees can still submit Elements directly.
inline constexpr usize MAX_DOCUMENT_NODES = 32;
/// Maximum UTF-8 JSON input size, including whitespace.
inline constexpr usize MAX_DOCUMENT_BYTES = 65536;
/// Bounded message, asset and theme identifiers.
using DocumentKey = foundation::StaticString<localization::kMaxIdentifierBytes>;
/// Owned semantic label, independent of parser and catalog lifetime.
using DocumentLabel = foundation::StaticString<Context::MAXIMUM_SEMANTIC_BYTES>;

/// Caller-owned lookups borrowed for ReadDocument only. No validation callbacks.
struct DocumentBindings final
{
    foundation::BorrowedView<const WidgetId> Actions{nullptr, 0}; ///< Admitted button IDs, also returned by Route.
    foundation::BorrowedView<const char> Variant{nullptr, 0};     ///< Empty selects the authored default.
    foundation::BorrowedView<const char> Locale{nullptr, 0}; ///< Inline translation table key. Empty selects source.
    const localization::Catalog* CatalogOrNull = nullptr; ///< When present, resolve label keys in this domain instead.
};

/// Linear, opaque colors decoded from authored sRGB swatches.
struct DocumentTheme final
{
    Color Surface;  ///< Panel background.
    Color Normal;   ///< Shared button fill.
    Color Focused;  ///< Focus fill before local overrides.
    Color Disabled; ///< Ineligible button fill.
    Color Text;     ///< Label foreground.
    Color Ring;     ///< Focus outline.
};

/// One resolved node, with its source identity and local style provenance.
struct DocumentNode final
{
    WidgetId Id = 0;               ///< Nonzero persistent identity. Buttons bind directly to this action.
    usize Parent = kRoot;          ///< Earlier source index, or kRoot.
    Role Kind = Role::Decoration;  ///< V1 supports group, text, button and decoration.
    DocumentKey LabelKey;          ///< Source message key, empty for decorations.
    DocumentLabel Label;           ///< Selected localized name.
    DocumentKey Asset;             ///< Application asset key, empty for no asset.
    Rect Bounds;                   ///< Parent-relative logical pixels, adjustable by the application's layout policy.
    float32 Minimum = 0;           ///< Required logical width after measurement.
    float32 Gap = 0;               ///< Preferred child spacing in logical pixels.
    bool IsEnabled = true;         ///< Local eligibility before ancestor inheritance.
    bool HasFocusOverride = false; ///< Whether Focused came from the local node.
    Color Focused;                 ///< Effective focus color for this node.
};

/// Owned, editable resolution of one source and locale. Retain the original JSON to edit other variants.
struct Document final
{
    DocumentKey Variant;                                                     ///< Selected theme name.
    DocumentTheme Theme;                                                     ///< Shared theme for this resolution.
    foundation::core::StaticArray<DocumentNode, MAX_DOCUMENT_NODES> Nodes{}; ///< In submission order.
    usize Count = 0;                                                         ///< Number of populated entries in Nodes.
};

/// Source location and actionable correction for the last attempted candidate. Cleared on success.
struct DocumentDiagnostic final
{
    usize Index = kRoot;     ///< Zero-based nodes array position, or kRoot for document errors.
    WidgetId Id = 0;         ///< Authored ID when available.
    usize Offset = kRoot;    ///< JSON byte offset when available.
    const char* Repair = ""; ///< Static UTF-8 description and suggested repair.
};

/// Parse and bind v1 JSON. Failure preserves outDocument. All input storage may be released on return.
[[nodiscard]] Status ReadDocument(foundation::BorrowedView<const char> source,
                                  DocumentBindings bindings,
                                  Document& outDocument,
                                  DocumentDiagnostic& outDiagnostic) noexcept;

/// Resolve button state using effective eligibility. Disabled takes precedence over focus.
[[nodiscard]] Color
ResolveFill(const DocumentTheme& theme, const DocumentNode& node, bool isEnabled, bool isFocused) noexcept;

/// Publish measured nodes to an initialized main-thread context in one transaction.
/// Failure preserves live geometry, semantics, focus and input ownership. Context copies all text.
/// Use ResolveFill with current focus when drawing dynamic states after input.
[[nodiscard]] Status PublishDocument(Context& inoutContext,
                                     const Document& document,
                                     Viewport viewport,
                                     DocumentDiagnostic& outDiagnostic) noexcept;
} // namespace ludus::ui
