#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/procedural/character/human_hair.h>
#include <ludus/content/procedural/character/human_hair_choice.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

// Generated Human component: the recipe a World stores, and what choosing one of its hair styles would do. The hair
// library decides which styles go together (human_hair_choice.h); nothing here repeats its rules.
// Contract: docs/architecture/human-character-generation.md#choose-hair-in-world.

namespace ludus::editor
{
/// One hair region of a Generated Human. An empty Style leaves the region bare.
struct HumanHairPick final
{
    QString Style;
    QString Dye;
    /// Revision of the style's part when it was chosen; the cook rejects an older one.
    foundation::int32 FitRevision = 1;
    /// Keeps the style and dye when another choice conflicts with them.
    bool IsLocked = false;
    [[nodiscard]] bool operator==(const HumanHairPick& other) const = default;
};
/// Control values by control ID. The order is that of the IDs, so equal changes are stored equally.
using HumanControlValues = QMap<QString, foundation::float64>;
/// The authored values of a Generated Human component.
struct HumanRecipe final
{
    /// Project-relative folder of the human's libraries; empty while unset. The recipe files are relative to it.
    QString Folder;
    /// Body recipe; empty for the family's own body.
    QString Build;
    /// Values that replace those of the body recipe.
    HumanControlValues BuildChanges;
    QString Face;
    /// Values that replace those of the face recipe.
    HumanControlValues FaceChanges;
    /// Keeps the face and its changes when a roster member is chosen or a repair would change them.
    bool IsFaceLocked = false;
    QString Appearance;
    QString Hairline;
    /// Choices in HumanHairRegion order.
    foundation::StaticArray<HumanHairPick, content::procedural::HUMAN_HAIR_REGION_COUNT> Hair{};
    /// Which hair reroll the recipe is at. Together with the entity it is the seed of the next one.
    foundation::int32 HairReroll = 0;
    /// Roster the person was chosen from, and their persistent ID in it; empty for a person of no roster. The choices
    /// above are the person's, so a later roster change does not redraw them.
    QString Roster;
    QString RosterPerson;
};

/// Read a component; absent members read as their schema defaults.
[[nodiscard]] HumanRecipe ReadHumanRecipe(const QJsonObject& component);
/// Whether a component may lack this property: Worlds saved before bodies, face changes and rosters do.
[[nodiscard]] bool IsNewHumanProperty(const QString& property);
/// The component that stores a recipe.
[[nodiscard]] QJsonObject MakeHumanComponent(const HumanRecipe& recipe);
/// The recipe's hair choices as the hair cook reads them.
[[nodiscard]] QByteArray MakeHumanHairDocument(const HumanRecipe& recipe);
/// Project-relative path of a file in a human's folder.
[[nodiscard]] QString GetHumanFilePath(const QString& folder, const QString& file);
/// A library ID as a person reads it: `short-beard` becomes `Short beard`.
[[nodiscard]] QString GetHumanChoiceName(const QString& id);
/// The region's slot name, such as `Facial hair`.
[[nodiscard]] QString GetHumanRegionName(content::procedural::HumanHairRegion region);
/// Explain a rejected hair recipe in one or two sentences.
[[nodiscard]] QString DescribeHumanHairReport(const content::procedural::HumanHairReport& report);

/// A validated `hair.json`.
class HumanHairLibrary final
{
public:
    /// Read the library of a human's folder. Failure leaves outLibrary unchanged and says what to restore.
    [[nodiscard]] static bool
    Load(const QString& projectRoot, const QString& folder, HumanHairLibrary& outLibrary, QString& outError);
    /// What the library offers.
    [[nodiscard]] LUDUS_INLINE const content::procedural::HumanHairCatalogue& GetCatalogue() const noexcept
    {
        return mCatalogue;
    }
    /// Style IDs of a region in authored order.
    [[nodiscard]] QStringList GetStyles(content::procedural::HumanHairRegion region) const;
    /// Whether the hair cook would accept the recipe's choices together. outReport explains a rejection.
    [[nodiscard]] bool Check(const HumanRecipe& recipe, content::procedural::HumanHairReport& outReport) const;
    /// The recipe with a region's style replaced and fitted to the part's current revision. An empty style clears
    /// the region and its lock but keeps its dye for the next style.
    [[nodiscard]] HumanRecipe
    WithStyle(const HumanRecipe& recipe, content::procedural::HumanHairRegion region, const QString& style) const;

private:
    QByteArray mBytes;
    content::procedural::HumanHairCatalogue mCatalogue;
};

/// A recipe that resolves a problem, and the button that applies it, such as `Use Short beard`.
struct HumanRepair final
{
    QString Action;
    HumanRecipe Recipe;
};
/// What a requested choice does. Nothing is applied yet.
struct HumanProposal final
{
    /// The recipe with only the requested choice changed.
    HumanRecipe Recipe;
    /// Why Recipe cannot be applied as it is; empty when it can.
    QString Problem;
    /// Problem in a few words for a list entry, such as `blocked by Bob`.
    QString Note;
    /// Ways to go on, best first. None of them replaces a locked choice, unless its Action says so.
    QList<HumanRepair> Repairs;
};
/// Ask for a style in a region; an empty style leaves the region bare. Problems the current recipe already has in
/// other regions do not block the choice.
[[nodiscard]] HumanProposal ProposeHumanStyle(const HumanHairLibrary& library,
                                              const HumanRecipe& current,
                                              content::procedural::HumanHairRegion region,
                                              const QString& style);
/// Ask for a hairline.
[[nodiscard]] HumanProposal
ProposeHumanHairline(const HumanHairLibrary& library, const HumanRecipe& current, const QString& hairline);
/// Explain the first problem of a stored recipe, such as a style that changed since it was chosen, and its repairs.
[[nodiscard]] HumanProposal InspectHumanHair(const HumanHairLibrary& library, const HumanRecipe& recipe);

/// Draw a new style and dye for every region that has a style and no lock, as the next reroll of this person. The same
/// person, recipe and library always give the same result. Unlocked regions share one dye, that of a locked region
/// where there is one, so that brows match kept hair. Bare regions stay bare. The result differs from the current
/// choices and passes HumanHairLibrary::Check; where no such recipe exists, Problem says so and Recipe is the current
/// one.
/// @param person Stable identity of the human, such as its entity key.
[[nodiscard]] HumanProposal
RerollHumanHair(const HumanHairLibrary& library, const HumanRecipe& current, const QString& person);

/// What the picture of a style shows.
struct HumanPictureRecipe final
{
    /// The person with the style, without locks. Equal pictures have equal recipes.
    HumanRecipe Recipe;
    /// What had to differ from the person's choices to show the style, such as `Shown without Bob.`; usually empty.
    QString Note;
};
/// The recipe a style's picture is cooked from: the current person with the style in its own dye. Parts and a hairline
/// the style cannot be worn with give way in the picture only, so that a blocked style can still be seen.
[[nodiscard]] HumanPictureRecipe MakeHumanPictureRecipe(const HumanHairLibrary& library,
                                                        const HumanRecipe& current,
                                                        content::procedural::HumanHairRegion region,
                                                        const QString& style);

/// Recipe files of one kind in a human's folder, such as `faces/a.json` for `faces`, in name order.
[[nodiscard]] QStringList ListHumanFiles(const QString& projectRoot, const QString& folder, const QString& kind);
/// A first recipe for a folder: its neutral body and face and plain appearance where it has them, the first hairline
/// and dye, and the first style that fits in every region except facial hair, which stays bare. Failure leaves
/// outRecipe unchanged and names the missing file.
[[nodiscard]] bool
MakeInitialHumanRecipe(const QString& projectRoot, const QString& folder, HumanRecipe& outRecipe, QString& outError);
} // namespace ludus::editor
