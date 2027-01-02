#pragma once

#include "internal/world_human.h"
#include "internal/world_human_files.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>

#include <ludus/content/procedural/character/human_appearance.h>
#include <ludus/content/procedural/character/human_face.h>
#include <ludus/content/procedural/character/human_shape_choice.h>

#include <QString>

// Body and face of a Generated Human: what its folder lets a person change, and what a change would do. The character
// module owns the rules (human_shape_choice.h); nothing here repeats them.
// Contract: docs/architecture/human-character-generation.md#shape-a-human-in-world.

namespace ludus::editor
{
/// Which recipe a control belongs to.
enum class HumanShapePart : foundation::uint8
{
    Body,
    Face,
};

using HumanShapeControlList = foundation::Array<content::procedural::HumanShapeControl>;

/// Explain a rejected face or body in one or two sentences.
[[nodiscard]] QString DescribeHumanFaceReport(const content::procedural::HumanFaceReport& report);
/// Explain a rejected appearance, including the face and body below it.
[[nodiscard]] QString DescribeHumanAppearanceReport(const content::procedural::HumanAppearanceReport& report);

/// The body and face controls of a human's folder.
class HumanShapeLibrary final
{
public:
    /// Read the folder's family, face and, where it has one, body. Failure leaves outLibrary unchanged and says what
    /// to restore.
    [[nodiscard]] static bool
    Load(const QString& projectRoot, const QString& folder, HumanShapeLibrary& outLibrary, QString& outError);
    /// Whether the folder has body controls.
    [[nodiscard]] LUDUS_INLINE bool HasBody() const noexcept
    {
        return mFiles.Body.isEmpty() == false;
    }
    /// Every control with its range, at the neutral value.
    [[nodiscard]] LUDUS_INLINE const content::procedural::HumanShapeControls& GetNeutral() const noexcept
    {
        return mNeutral;
    }
    /// The values a person's recipes resolve to, with the component's changes. Nothing is cooked.
    /// @param outControls Unchanged on failure.
    /// @param outProblem What to change, and the ways to do so where the rules have any.
    [[nodiscard]] bool Resolve(const HumanRecipe& recipe,
                               content::procedural::HumanShapeControls& outControls,
                               HumanProposal& outProblem) const;
    /// The values one part resolves to, whatever the other part has. No rule of this stage joins the two. A part whose
    /// recipe file is empty starts from the neutral one.
    /// @param outControls Unchanged on failure.
    /// @param outReport The first problem of this part. A recipe file that cannot be read is an invalid document.
    [[nodiscard]] bool ResolvePart(const HumanRecipe& recipe,
                                   HumanShapePart part,
                                   HumanShapeControlList& outControls,
                                   content::procedural::HumanFaceReport& outReport) const;
    /// The controls of one part with the values to show. Where the rules reject the part, they are the stored changes
    /// over the values of its recipe file.
    [[nodiscard]] HumanShapeControlList ListControls(const HumanRecipe& recipe, HumanShapePart part) const;
    /// What a report asks a person to change in a recipe, and the ways to do so where the rules have any.
    [[nodiscard]] HumanProposal Explain(const HumanRecipe& recipe,
                                        const content::procedural::HumanFaceReport& report) const;

private:
    QString mProjectRoot;
    HumanShapeFiles mFiles;
    content::procedural::HumanShapeControls mNeutral;
};

/// The recipe with one control changed. Returning to the value of the recipe file removes the change.
[[nodiscard]] HumanRecipe WithHumanControl(const HumanShapeLibrary& library,
                                           const HumanRecipe& recipe,
                                           HumanShapePart part,
                                           const QString& control,
                                           foundation::float64 value);
/// Ask for a control value. A problem that the current recipe already has does not block the change, and does not hide
/// one that the change adds.
/// Whether the cooked surface keeps its shape is known only after the cook (FindHumanRepairs).
[[nodiscard]] HumanProposal ProposeHumanControl(const HumanShapeLibrary& library,
                                                const HumanRecipe& current,
                                                HumanShapePart part,
                                                const QString& control,
                                                foundation::float64 value);
/// Add the repair a rejected body or face reports, if it has one. It unlocks a locked face only by name.
void AddReportedShapeRepair(const HumanRecipe& recipe,
                            const content::procedural::HumanFaceReport& report,
                            HumanProposal& inoutProposal);
/// An action's text inside a longer one: `Set Height to 1` becomes `set Height to 1`.
[[nodiscard]] QString DecapitalizeHumanText(const QString& text);
} // namespace ludus::editor
