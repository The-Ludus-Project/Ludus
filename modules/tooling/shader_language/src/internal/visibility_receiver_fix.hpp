#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/tooling/shader_language/diagnostic.hpp>

#include "analysis.hpp"

#include <string_view>

namespace ludus::tooling::shader_language::internal
{
/// An engine `TestVisibility` call whose `originWorld` argument reads `PositionWorld` from an intact
/// surface hit, and the overload that takes the hit itself.
struct VisibilityReceiverSite final
{
    /// The CallExpression node.
    foundation::uint32 Call = NO_NODE;
    /// The Argument node bound to `originWorld`.
    foundation::uint32 Argument = NO_NODE;
    /// The `hit.PositionWorld` MemberExpression node inside the argument.
    foundation::uint32 Member = NO_NODE;
    /// The engine's `SurfaceHit` type.
    foundation::uint32 SurfaceHitType = NO_TYPE;
    /// The engine overload with a `receiver` in place of `originWorld` and the same light type, or
    /// NO_SYMBOL when the header has none.
    foundation::uint32 ReceiverOverload = NO_SYMBOL;
};

/// The parameter that takes the surface hit, and the label a named argument gets.
inline constexpr std::string_view RECEIVER_PARAMETER = "receiver";

/// @brief The edits that pass the surface hit as `receiver`: delete the `.PositionWorld` suffix and,
/// for a named argument, change its label.
///
/// The fix is offered only when the edited call provably binds VisibilityReceiverSite::ReceiverOverload
/// and nothing else changes. It is empty when
/// - another visible overload would accept the edited arguments as well,
/// - any token of the call comes from a macro, a configuration value or an included file, or a
///   preprocessor line divides the call, so that the same text can mean something else elsewhere,
/// - `receiver` names a macro and the label would expand, or
/// - a comment lies inside the deleted suffix.
/// @pre The model checked without errors, and `site` was found in a body that `inputs.Model`
/// describes for every caller: a specialized template has one meaning per instance and gets no fix.
[[nodiscard]] DiagnosticFix MakeVisibilityReceiverFix(const AnalysisInputs& inputs,
                                                      const VisibilityReceiverSite& site) noexcept;
} // namespace ludus::tooling::shader_language::internal
