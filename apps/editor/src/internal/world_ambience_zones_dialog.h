#pragma once

#include <ludus/content/ambience/ambience_zones.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

#include <QDialog>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <QtGlobal>

QT_BEGIN_NAMESPACE
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QListWidget;
class QPushButton;
class QTreeWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
class WorldAmbienceRoutePanel;
class WorldAmbienceZoneFields;
class WorldDocument;

/// Ambience Zones dialog: generates zones from a terrain, edits them, and walks a route through them.
/// Nothing changes in the World until the owner applies GetMember.
class WorldAmbienceZonesDialog final : public QDialog
{
    Q_OBJECT
public:
    /// @param world World to edit; borrowed for the dialog's lifetime and not changed.
    /// @param projectRoot Project with the biome sources and Audio content.
    WorldAmbienceZonesDialog(const WorldDocument& world, const QString& projectRoot, QWidget* parentOrNull);

    /// Where Add Shelter places its box, in World metres.
    void SetShelterCentre(const foundation::math::Vector3d& centreWorld);
    /// The route the author last walked, or an empty text for one through every zone.
    void SetRoute(const QString& route);
    [[nodiscard]] QString GetRoute() const;
    /// The edited zones as the World member. Empty when nothing remains to save.
    [[nodiscard]] bool TryGetMember(QJsonObject& outMember, QString& outError) const;
    [[nodiscard]] const content::ambience::AmbienceZones& GetZones() const noexcept;
    /// Show a refusal inside the dialog.
    void ShowProblem(const QString& text);

private:
    [[nodiscard]] QWidget* buildGeneration();
    [[nodiscard]] QWidget* buildZones();
    void showGenerationInputs();
    /// Generate again with the chosen or the recorded inputs.
    [[nodiscard]] bool generate(bool shouldUseRecorded);
    void addShelter();
    void removeZone();
    void useGenerated();
    void applyFields();
    void showZones(foundation::usize selected);
    void showProblems();
    [[nodiscard]] QString describeZone(const content::ambience::AmbienceZone& zone) const;
    [[nodiscard]] content::ambience::AmbienceZone* getSelectedZone();

    const WorldDocument& mWorld;
    QString mProjectRoot;
    QStringList mMusicIds;
    QString mLoopCue;
    content::ambience::AmbienceZones mZones;
    foundation::math::Vector3d mShelterCentreWorld{};
    QComboBox* mTerrainOrNull = nullptr;
    QComboBox* mRecipeOrNull = nullptr;
    QCheckBox* mWaterOrNull = nullptr;
    QDoubleSpinBox* mWaterReachOrNull = nullptr;
    QCheckBox* mRestoreRemovedOrNull = nullptr;
    QTreeWidget* mZoneListOrNull = nullptr;
    QPushButton* mRemoveOrNull = nullptr;
    QListWidget* mProblemsOrNull = nullptr;
    QLabel* mStatusOrNull = nullptr;
    WorldAmbienceZoneFields* mFieldsOrNull = nullptr;
    WorldAmbienceRoutePanel* mRouteOrNull = nullptr;
};
} // namespace ludus::editor
