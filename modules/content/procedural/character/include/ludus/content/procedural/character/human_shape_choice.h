#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>

#include <ludus/content/content.h>
#include <ludus/content/procedural/character/human_face.h>
#include <ludus/content/procedural/core/generation_executor.h>

namespace ludus::content::procedural
{
/// A body or face control, its declared range and the value a person's recipes give it.
struct HumanShapeControl final
{
    /// The control as a recipe names it.
    ResourceId Id;
    /// Lower end of the range, inclusive.
    foundation::float64 Minimum = 0;
    /// Upper end of the range, inclusive.
    foundation::float64 Maximum = 0;
    /// The resolved value; zero where the recipe does not set the control.
    foundation::float64 Value = 0;
    /// The body measurement whose request in the recipe decides Value, such as `stature`. Empty for a value that the
    /// recipe sets itself or leaves at zero, and for every face control.
    ResourceId Measurement;
};

/// @brief The controls that shape one person, in the authored order of `body.json` and `face.json`.
struct HumanShapeControls final
{
    /// Body controls; empty for a face on the neutral body.
    foundation::Array<HumanShapeControl> Body;
    /// Persistent identity controls. Transient expressions are not listed.
    foundation::Array<HumanShapeControl> Face;
};

/// @brief List the body and face controls of a person with the values its two recipes resolve to.
///
/// Runs the checks TryCookHumanFace runs before it evaluates a surface for the cache: every document, control names
/// and ranges, body measurement requests and body combination rules. An editor calls it to fill its controls and to
/// explain an edit, and offer the report's repair, before applying it. Whether the shaped surface keeps its triangles,
/// seams, lids and lips is checked only by the cook.
/// @param inputs The documents and recipes TryCookHumanFace would read. Leave the three body views empty for a face on
///        the neutral body.
/// @param outControls Replaced on Success; unchanged on failure.
/// @param outReport Reset on Success; otherwise the report TryCookHumanFace would give.
/// @return Success; InvalidInput or ConstraintFailed with outReport set; CapacityExceeded for an oversized input; or
///         OutOfMemory.
[[nodiscard]] GenerationStatus TryReadHumanShapeControls(const HumanFaceInputs& inputs,
                                                         HumanShapeControls& outControls,
                                                         HumanFaceReport& outReport) noexcept;
} // namespace ludus::content::procedural
