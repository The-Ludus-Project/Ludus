#pragma once

#include <ludus/foundation/base/types.h>

#include "internal/render_scene.h"
#include "internal/world_human.h"

#include <ludus/foundation/math/transform.hpp>

#include <ludus/content/procedural/character/human_face.h>
#include <ludus/content/procedural/character/human_hair.h>

#include <QByteArray>
#include <QSharedPointer>
#include <QString>

// Cooks a Generated Human into the parts a scene snapshot draws. The character module owns the cook; this keeps its
// caches between extractions, so that a dye edit reuses the hair geometry.
// Contract: docs/architecture/human-character-generation.md#choose-hair-in-world.

namespace ludus::editor
{
/// One Generated Human of a World.
struct HumanPlacement final
{
    QString Id;   ///< Entity key, which every drawn part shares.
    QString Name; ///< Entity name.
    HumanRecipe Recipe;
    foundation::math::Affine3 HumanToWorld;
};
/// Cook a human and append its skin, eyes, mouth and hair to a scene. Call it after every other authored object, whose
/// surfaces have a limit of their own.
/// @param previous Caches of an earlier extraction. The one of this entity continues in inoutScene.Humans.
/// @param inoutAssetsIdentity Receives a digest of every file and choice the result depends on.
/// @param outError What to change on failure, which leaves inoutScene unchanged.
[[nodiscard]] bool AppendHumanToScene(const QString& projectRoot,
                                      const HumanPlacement& placement,
                                      const WorldHumanCache& previous,
                                      RenderScene& inoutScene,
                                      QByteArray& inoutAssetsIdentity,
                                      QString& outError);
/// Identify the state on disk of every file a cook of this human reads, without reading the large ones. It changes when
/// one is edited, replaced, removed or restored.
[[nodiscard]] QByteArray DescribeHumanFiles(const QString& projectRoot, const HumanRecipe& recipe);
/// Cook stages the session's last human ran rather than reused.
[[nodiscard]] foundation::uint32 GetExecutedHumanStages(HumanCookSession& inoutSession);

/// Where a cook stopped.
enum class HumanCookStage : foundation::uint8
{
    Files, ///< A file is missing or cannot be read.
    Shape, ///< The body or face does not keep its shape.
    Skin,  ///< The skin or eyes do not fit the shape, or a surface file is wrong.
    Hair,  ///< A hair style does not fit the shape, or a hair file is wrong.
};
/// Why a human cannot be cooked.
struct HumanCookFailure final
{
    HumanCookStage Stage = HumanCookStage::Files;
    QString Problem;
    content::procedural::HumanFaceReport Shape;
    /// The hair region of a failure in the Hair stage.
    content::procedural::HumanHairRegion Region = content::procedural::HumanHairRegion::Scalp;
};
/// Caches for a series of checks.
[[nodiscard]] QSharedPointer<HumanCookSession> MakeHumanCookSession();
/// Cook a human without drawing it. Thread-safe.
/// @return Whether a viewport could draw the recipe; otherwise outFailure says why not.
[[nodiscard]] bool CheckHumanCook(HumanCookSession& inoutSession,
                                  const QString& projectRoot,
                                  const HumanRecipe& recipe,
                                  HumanCookFailure& outFailure);
} // namespace ludus::editor
