#pragma once

#include "internal/material_isolated_preview.h"

#include <ludus/content/scene_format/material.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

#include <QDialog>
#include <QJsonObject>
#include <QMap>
#include <QStringList>

QT_BEGIN_NAMESPACE
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
QT_END_NAMESPACE

namespace ludus::editor
{
struct CoatingField;
struct RenderScene;
class WorldDocument;

/// Set up a coating field with a round-trippable initial value for the inspector or Material document.
void SetCoatingInput(QLineEdit& inoutInput, const QJsonValue& value);

/// Parse one numeric material field with a number property (label, min and max). Keep its original precision if its
/// text is unchanged since SetCoatingInput. On failure outError names the field and its accepted range.
[[nodiscard]] bool ReadMaterialNumberInput(const QJsonObject& property,
                                           const QLineEdit& input,
                                           QJsonValue& outValue,
                                           bool& outHasChanged,
                                           QString& outError);

/// Parse one field with the coating schema. Keep its original precision if its text is unchanged.
[[nodiscard]] bool ReadCoatingInput(const CoatingField& field,
                                    const QLineEdit& input,
                                    QJsonValue& outValue,
                                    bool& outHasChanged,
                                    QString& outError);

struct MaterialDocumentState final
{
    QString SlotName;
    QString MaterialName;
    QString ResourceId;
    QStringList Uses;
    QStringList AffectedInheritingSlots;
    qsizetype InheritingUserCount = 0;
    qsizetype OverrideUserCount = 0;
    QJsonObject Coating;
    QJsonObject InheritedCoating;
    QString InheritedSourceLabel;
    foundation::math::Vector3 BaseColorLinear{0.5F, 0.5F, 0.5F};
    foundation::float32 BaseRoughness = 0.5F;
    foundation::float32 BaseMetallic = 0.0F;
    IsolatedPreviewLightingSummary WorldLighting;
    IsolatedPreviewMesh SelectedMesh;
    foundation::float32 ExposureMultiplier = 1.0F;
    QString ExposureLabel;
    QString WorldProfileLabel;
    QString PreviewStatus;
    QString WorldStatus;
    bool IsWorldOnClearCoat = false;
    bool CanToggleWorldProfile = false;
    bool HasSlotOverride = false;
    bool CanEdit = false;
    bool CanEditShared = false;
    bool CanUndo = false;
    bool CanRedo = false;
    bool CanSave = false;
};

/// Find an entity's slot in the presented level, returning an empty object when the resource differs.
[[nodiscard]] QJsonObject
GetPresentedMaterialSlot(const QJsonObject& presentedLevel, const QString& entityId, const QString& resourceId);

/// Read the applied slot, inherited values, affected users and overrides. Imported defaults are taken from a matching
/// presented binding.
void DescribeMaterialDocument(const WorldDocument& world,
                              const QJsonObject& presentedLevel,
                              const RenderScene& presentedScene,
                              const QString& entityId,
                              const QString& resourceId,
                              MaterialDocumentState& inoutState);

/// The editable view of one World slot. World owns the applied values, history, save and preview.
class WorldMaterialDocument final : public QDialog
{
    Q_OBJECT
public:
    /// @param model The slot's coated model, CoatedDiffuse or CoatedConductor; it selects the coating fields
    /// (GetCoatingFields) and the named layers.
    WorldMaterialDocument(QWidget* parent,
                          const QString& entityId,
                          foundation::uint64 worldGeneration,
                          content::scene_format::MaterialModel model);
    [[nodiscard]] bool
    IsEditing(const QString& entityId, const QString& resourceId, foundation::uint64 generation) const;
    [[nodiscard]] const QString& GetEntityId() const noexcept;
    void SetState(const MaterialDocumentState& state);
    void ShowError(const QString& message);
    void AcceptEdits();
    [[nodiscard]] bool HasUnappliedEdits() const noexcept;
    [[nodiscard]] const IsolatedPreviewResult& GetLastPreview() const noexcept;

Q_SIGNALS:
    void CoatingRequested(const QJsonObject& values);
    void SharedCoatingRequested(const QJsonObject& values);
    void InheritanceRequested();
    void WorldProfileToggleRequested(bool shouldUseClearCoat);
    void UndoRequested();
    void RedoRequested();
    void SaveRequested();

protected:
    void reject() override;

private:
    [[nodiscard]] bool readInputs(QJsonObject& outValues, bool& outHasChanged);
    void applyCoating();
    void applySharedCoating();
    void resetInputs();
    void updateActions();
    void updateInheritedLabels();
    void updateIsolatedPreview();

    QString mEntityId;
    foundation::uint64 mWorldGeneration;
    content::scene_format::MaterialModel mModel;
    MaterialDocumentState mState;
    QJsonObject mInputValues;
    QMap<QString, QLineEdit*> mInputs;
    QMap<QString, QLabel*> mInheritedLabels;
    QLabel* mIdentity;
    QLabel* mUsesSummary;
    QLabel* mPreviewStatus;
    QLabel* mStatus;
    QListWidget* mUses;
    QPushButton* mApply;
    QPushButton* mApplyShared;
    QPushButton* mReset;
    QPushButton* mInherit;
    QPushButton* mUndo;
    QPushButton* mRedo;
    QPushButton* mSave;
    QComboBox* mPreviewShape;
    QComboBox* mPreviewLighting;
    QComboBox* mPreviewProfile;
    QPushButton* mWorldProfileButton;
    QLabel* mPreviewInheritedImage;
    QLabel* mPreviewDraftImage;
    QLabel* mPreviewDraftCaption;
    QLabel* mPreviewDelta;
    QLabel* mPreviewMeta;
    QLabel* mPreviewLimitation;
    IsolatedPreviewResult mLastPreview;
    bool mHasInputEdits = false;
};
} // namespace ludus::editor
