#pragma once

#include "internal/world_climate_generation.h"
#include "internal/world_wind_preview.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QWidget;
QT_END_NAMESPACE

// The World's Environment tool: edits a draft of the World climate (WORLD_CLIMATE) and previews it, then
// requests one undoable commit (docs/modules/gameplay/weather.md#edit-a-climate-in-the-environment-tool).
// The draft is validated on every edit by the engine cooker, and failures stay in this panel with their repair.
namespace ludus::editor
{
class ClimateRecordOrigin;
class WorldClimateGenerator;
class WorldWindFields;

/// Environment tab of the World sidebar: domain, presets, schedules, regions and wind of the World climate, a
/// preview tick and a position inspector. The panel never edits the document; ApplyRequested carries the
/// draft to WorldDocument::SetClimate.
class WorldEnvironmentPanel final : public QWidget
{
    Q_OBJECT

public:
    explicit WorldEnvironmentPanel(QWidget* parentOrNull = nullptr);

    /// Show the World's committed climate. Unapplied edits are kept unless shouldReplaceDraft is true, so a
    /// document refresh never discards them; Revert and a successful Apply replace them.
    /// @param climate The World's climate member; undefined when the World has none.
    /// @param canAuthor Whether the World is an editable built-in World.
    /// @param shouldReplaceDraft Discard unapplied edits and show the committed climate.
    void SetCommittedClimate(const QJsonValue& climate, bool canAuthor, bool shouldReplaceDraft);

    /// Refresh local exposure at the inspected position, leaving the climate draft intact.
    void SetRainSettings(const QJsonValue& settings);

    /// Edit a validated World rain member without changing the climate draft.
    [[nodiscard]] bool TryEditRain(const QJsonObject& settings, QJsonObject& outSettings);

    /// Whether the draft differs from the committed climate.
    [[nodiscard]] bool HasPendingEdits() const noexcept;

    /// The draft climate member; undefined when the draft has no climate.
    [[nodiscard]] QJsonValue GetDraft() const;

    /// Wind sources, wind at the inspected position and cloud movement for the viewport to draw, in World metres.
    /// Empty while the draft has no valid climate.
    [[nodiscard]] const QList<QList<foundation::math::Vector3>>& GetWindLines() const noexcept;

    /// Offer the World's terrains to climate generation.
    void SetTerrains(const QList<WorldClimateTerrain>& terrains);

    /// Generate the draft's seasonal climate, keeping every record the author owns. A failure leaves the draft
    /// unchanged and shows its repair in this panel.
    /// @param request Inputs that GenerationRequested carried.
    /// @param fields Fields of the request's terrain.
    void GenerateDraft(const WorldClimateRequest& request, const content::procedural::EnvironmentFieldSet& fields);

    /// Show a message, such as a refused Apply with its repair, in this panel.
    void ShowStatus(const QString& message);

    /// The inspector's current text, for tests and accessibility.
    [[nodiscard]] QString GetInspection() const;

Q_SIGNALS:
    /// Open the built-in World's looping music settings.
    void AmbienceRequested();
    /// Open the rain receiver settings for the saved climate.
    void RainRequested();
    /// The author asked for the Ambience Zones dialog.
    void AmbienceZonesRequested();
    /// Commit the climate (undefined removes it) in one undoable World edit.
    void ApplyRequested(const QJsonValue& climate);
    /// Read the request's terrain, then call GenerateDraft.
    void GenerationRequested(const WorldClimateRequest& request);
    /// The draft changed, so the region overlay should redraw.
    void DraftChanged();
    /// The preview time or the inspected position changed, so the wind lines should redraw.
    void PreviewChanged();

private:
    QJsonValue mRainSettings{QJsonValue::Undefined};
    QPushButton* mRainOrNull = nullptr;
    QPushButton* mAmbienceOrNull = nullptr;
    QPushButton* mAmbienceZonesOrNull = nullptr;
    void buildLayout();
    void rebuildFields();
    void rebuildPresetFields();
    void rebuildScheduleFields();
    void rebuildRegionFields();
    void rebuildWindFields();
    void editPreview();
    void editDraft(const QJsonObject& draft);
    void editRecord(QLatin1StringView list, qsizetype index, QLatin1StringView key, const QJsonValue& value);
    void addRecord(QLatin1StringView list);
    void removeRecord(QLatin1StringView list);
    void validateDraft();
    void updateInspection();
    void updateOrigins();
    void confirmRemoval();
    void requestGeneration(const WorldClimateRequest& request);
    [[nodiscard]] QJsonArray getRecords(QLatin1StringView list) const;
    [[nodiscard]] qsizetype getSelected(QLatin1StringView list) const;

    QJsonValue mCommitted;
    QJsonObject mDraft;
    bool mHasDraft = false;
    bool mCanAuthor = false;
    bool mIsRebuilding = false;
    QString mValidationError;
    WorldWindPreview mWindPreview;

    ClimateRecordOrigin* mPresetOriginOrNull = nullptr;
    ClimateRecordOrigin* mScheduleOriginOrNull = nullptr;
    ClimateRecordOrigin* mRegionOriginOrNull = nullptr;
    QLabel* mStatus;
    QWidget* mEmpty;
    QPushButton* mAddClimate;
    WorldClimateGenerator* mGenerator;
    QWidget* mEditor;
    QDoubleSpinBox* mDomainMinimumX;
    QDoubleSpinBox* mDomainMinimumZ;
    QDoubleSpinBox* mDomainMaximumX;
    QDoubleSpinBox* mDomainMaximumZ;
    QComboBox* mDefaultSchedule;
    QComboBox* mPresets;
    QWidget* mPresetFields;
    QFormLayout* mPresetForm;
    QComboBox* mSchedules;
    QLineEdit* mScheduleName;
    QSpinBox* mLoopStart;
    QTableWidget* mEntries;
    QComboBox* mRegions;
    QWidget* mRegionFields;
    QFormLayout* mRegionForm;
    WorldWindFields* mWind;
    QSpinBox* mPreviewTick;
    QDoubleSpinBox* mInspectX;
    QDoubleSpinBox* mInspectY;
    QDoubleSpinBox* mInspectZ;
    QLabel* mInspection;
    QPushButton* mApply;
    QPushButton* mRevert;
    QPushButton* mRemove;
};
} // namespace ludus::editor
