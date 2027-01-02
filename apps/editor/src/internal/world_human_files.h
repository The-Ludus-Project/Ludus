#pragma once

#include "internal/world_human.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <ludus/content/content.h>
#include <ludus/content/procedural/character/human_appearance.h>
#include <ludus/content/procedural/character/human_face.h>

#include <QByteArray>
#include <QString>
#include <QVector>

// The files of a human's folder as the character cooks read them, shared by the viewport's cook, the shape controls
// and the roster cook. Thread-safe: every function reads the disk and touches nothing else.

namespace ludus::editor
{
/// The bytes stay owned by the argument, which must outlive the view.
[[nodiscard]] foundation::BorrowedView<const foundation::uint8> BorrowBytes(const QByteArray& bytes);

/// Files a manifest names. A missing one is left out: the cook reports it only if a choice needs it.
struct HumanDeclaredFiles final
{
    QVector<QByteArray> Names;
    QVector<QByteArray> Bytes;
};
/// Read the files that exist. False when one exists and cannot be read, or exceeds maximumBytes.
[[nodiscard]] bool ReadHumanDeclaredFiles(const QString& projectRoot,
                                          const QString& folder,
                                          const foundation::Array<content::ResourcePath>& names,
                                          foundation::usize maximumBytes,
                                          HumanDeclaredFiles& outFiles,
                                          QString& outError);

/// The documents a body and face cook reads. Body, BodyTargets and BodyRecipe are empty for the family's own body.
struct HumanShapeFiles final
{
    QByteArray Family;
    QByteArray Mesh;
    QByteArray Face;
    QByteArray FaceTargets;
    /// The person's face recipe with the component's changes in it.
    QByteArray FaceRecipe;
    QByteArray Body;
    QByteArray BodyTargets;
    /// The person's body recipe with the component's changes in it.
    QByteArray BodyRecipe;
    /// Views into the members, which must outlive them.
    [[nodiscard]] content::procedural::HumanFaceInputs Borrow() const;
};
/// Whether the folder describes body controls.
[[nodiscard]] bool HasHumanBodyFiles(const QString& projectRoot, const QString& folder);
/// Read the folder's family and face, and its body where isBodyWanted. The recipes stay empty.
[[nodiscard]] bool ReadHumanFamilyFiles(const QString& projectRoot,
                                        const QString& folder,
                                        bool isBodyWanted,
                                        HumanShapeFiles& outFiles,
                                        QString& outError);
/// Read the person's body recipe and put the component's changes in it. It stays empty unless inoutFiles has a body.
[[nodiscard]] bool ReadHumanBodyRecipe(const QString& projectRoot,
                                       const HumanRecipe& recipe,
                                       HumanShapeFiles& inoutFiles,
                                       QString& outError);
/// Read the person's face recipe and put the component's changes in it.
[[nodiscard]] bool ReadHumanFaceRecipe(const QString& projectRoot,
                                       const HumanRecipe& recipe,
                                       HumanShapeFiles& inoutFiles,
                                       QString& outError);
/// Put changes in the face recipe that inoutFiles already has.
void MergeHumanFaceChanges(const HumanControlValues& changes, HumanShapeFiles& inoutFiles);
/// The numbers a body or face recipe sets, as written: unknown controls and values outside their range included.
[[nodiscard]] HumanControlValues ReadHumanRecipeControls(const QByteArray& recipe);

/// The documents a skin and eye cook reads beside the shape.
struct HumanSurfaceFiles final
{
    QByteArray Surface;
    QByteArray SurfaceMesh;
    HumanDeclaredFiles Maps;
};
[[nodiscard]] bool ReadHumanSurfaceFiles(const QString& projectRoot,
                                         const QString& folder,
                                         HumanSurfaceFiles& outFiles,
                                         QString& outError);
/// Views into maps, which must outlive them.
[[nodiscard]] QVector<content::procedural::HumanMapInput> BorrowHumanMaps(const HumanDeclaredFiles& maps);
} // namespace ludus::editor
