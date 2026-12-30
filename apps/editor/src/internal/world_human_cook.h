#pragma once

#include <ludus/foundation/base/types.h>

#include "internal/render_scene.h"
#include "internal/world_human.h"

#include <ludus/foundation/math/transform.hpp>

#include <QByteArray>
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
} // namespace ludus::editor
