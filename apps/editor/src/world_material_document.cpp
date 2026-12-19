#include "internal/world_material_document.h"
#include "internal/world_renderable.h"

#include "internal/inspector_fields.h"
#include "internal/material_inspection.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"

#include <ludus/runtime/resources/scene.h>

#include <QComboBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <cmath>

namespace ludus::editor
{
namespace
{
constexpr foundation::int32 FLOAT32_ROUND_TRIP_DIGITS = 9;
constexpr foundation::int32 VALUE_DISPLAY_DIGITS = 6;
constexpr qsizetype INLINE_SLOT_LIMIT = 6;
constexpr foundation::float64 DIFFERENCE_EPSILON = 0.0005;
constexpr foundation::float64 FLOAT_COMPARE_EPSILON = 1.0e-6;
constexpr foundation::int32 DIFFERENCE_DECIMALS = 3;

QLabel* MakeMaterialLabel(QWidget* parent)
{
    QLabel* label = new QLabel(parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    return label;
}

QPushButton* MakeMaterialButton(const QString& text, const QString& name, QWidget* parent)
{
    QPushButton* button = new QPushButton(text, parent);
    button->setObjectName(name);
    button->setAutoDefault(false);
    return button;
}

QLabel* MakePreviewImageLabel(const QString& name, const QString& accessibleName, QWidget* parent)
{
    QLabel* label = new QLabel(parent);
    label->setObjectName(name);
    label->setAccessibleName(accessibleName);
    label->setFixedSize(ISOLATED_PREVIEW_EXTENT, ISOLATED_PREVIEW_EXTENT);
    label->setScaledContents(true);
    label->setAlignment(Qt::AlignCenter);
    label->setFrameShape(QFrame::StyledPanel);
    return label;
}

QString FormatCoatingNumber(const QJsonValue& value)
{
    return QString::number(value.toDouble(), 'g', VALUE_DISPLAY_DIGITS);
}

bool TryFindImportedDefaults(const QJsonObject& presentedLevel,
                             const RenderScene& presentedScene,
                             const QString& resourceId,
                             QJsonObject& outDefaults)
{
    if (presentedLevel.value(QStringLiteral("shared_coatings")).toObject().contains(resourceId) == true)
    {
        return false;
    }
    const QJsonArray objects = presentedLevel.value(QStringLiteral("objects")).toArray();
    for (const QJsonValue value : objects)
    {
        const QJsonObject presented = value.toObject();
        if (WorldDocument::GetMaterialResourceId(presented, presentedLevel) != resourceId ||
            presented.contains(QStringLiteral("coating")) == true)
        {
            continue;
        }
        const QString candidateId = presented.value(QStringLiteral("id")).toString();
        const resources::SceneMaterial* materialOrNull = GetSceneObjectMaterialOrNull(presentedScene, candidateId);
        if (materialOrNull == nullptr ||
            content::scene_format::IsCoatedModel(materialOrNull->Scattering.Model) == false)
        {
            continue;
        }
        QJsonObject defaults;
        for (const CoatingField& field : GetCoatingFields(materialOrNull->Scattering.Model))
        {
            field.Write(static_cast<foundation::float64>(field.Read(materialOrNull->Scattering)), defaults);
        }
        outDefaults = defaults;
        return true;
    }
    return false;
}

bool AreValuesEqual(const QJsonValue& left, const QJsonValue& right)
{
    if (left.isDouble() == false || right.isDouble() == false)
    {
        return false;
    }
    return std::abs(left.toDouble() - right.toDouble()) <= FLOAT_COMPARE_EPSILON;
}
} // namespace

void SetCoatingInput(QLineEdit& inoutInput, const QJsonValue& value)
{
    const QString text = QString::number(value.toDouble(), 'g', FLOAT32_ROUND_TRIP_DIGITS);
    inoutInput.setText(text);
    inoutInput.setProperty("initialCoatingText", text);
    inoutInput.setProperty("initialCoatingValue", value.toDouble());
}

bool ReadMaterialNumberInput(const QJsonObject& property,
                             const QLineEdit& input,
                             QJsonValue& outValue,
                             bool& outHasChanged,
                             QString& outError)
{
    const QJsonValue initial = input.property("initialCoatingValue").toDouble();
    QJsonValue value = initial;
    if (input.text() != input.property("initialCoatingText").toString() &&
        WorldDocument::ParseValue(property, input.text(), value, outError) == false)
    {
        outError = QStringLiteral("%1: enter a finite value from %2 to %3.")
                       .arg(property.value(QStringLiteral("label")).toString(),
                            QString::number(property.value(QStringLiteral("min")).toDouble()),
                            QString::number(property.value(QStringLiteral("max")).toDouble()));
        return false;
    }
    outValue = value;
    outHasChanged =
        static_cast<foundation::float32>(value.toDouble()) != static_cast<foundation::float32>(initial.toDouble());
    return true;
}

bool ReadCoatingInput(const CoatingField& field,
                      const QLineEdit& input,
                      QJsonValue& outValue,
                      bool& outHasChanged,
                      QString& outError)
{
    return ReadMaterialNumberInput(field.MakeNumberProperty(), input, outValue, outHasChanged, outError);
}

QJsonObject
GetPresentedMaterialSlot(const QJsonObject& presentedLevel, const QString& entityId, const QString& resourceId)
{
    const QJsonArray objects = presentedLevel.value(QStringLiteral("objects")).toArray();
    for (const QJsonValue value : objects)
    {
        const QJsonObject object = value.toObject();
        if (object.value(QStringLiteral("id")).toString() == entityId &&
            WorldDocument::GetMaterialResourceId(object, presentedLevel) == resourceId)
        {
            return object;
        }
    }
    return {};
}

void DescribeMaterialDocument(const WorldDocument& world,
                              const QJsonObject& presentedLevel,
                              const RenderScene& presentedScene,
                              const QString& entityId,
                              const QString& resourceId,
                              MaterialDocumentState& inoutState)
{
    const QJsonObject entity = world.Entity(entityId);
    const QJsonObject placement = ReadWorldSceneSlot(entity);
    const QJsonObject shared = world.GetSharedCoating(resourceId);
    inoutState.SlotName = entity.value(QStringLiteral("name")).toString();
    inoutState.Coating = placement.value(QStringLiteral("coating")).toObject();
    inoutState.HasSlotOverride = inoutState.Coating.isEmpty() == false;
    inoutState.InheritedCoating = shared;
    inoutState.InheritedSourceLabel = shared.isEmpty() == false ? QStringLiteral("Shared World coating")
                                                                : QStringLiteral("Imported material defaults");
    if (inoutState.InheritedCoating.isEmpty() == true)
    {
        QJsonObject importedDefaults;
        if (TryFindImportedDefaults(presentedLevel, presentedScene, resourceId, importedDefaults) == true)
        {
            inoutState.InheritedCoating = importedDefaults;
        }
        else if (inoutState.HasSlotOverride == true)
        {
            inoutState.InheritedSourceLabel =
                QStringLiteral("Imported material defaults (unavailable while every slot overrides)");
        }
    }
    if (inoutState.HasSlotOverride == false)
    {
        inoutState.Coating = inoutState.InheritedCoating;
    }

    const resources::SceneMaterial* materialOrNull = GetSceneObjectMaterialOrNull(presentedScene, entityId);
    if (materialOrNull != nullptr)
    {
        inoutState.BaseColorLinear = materialOrNull->Reflectance;
        inoutState.BaseRoughness = materialOrNull->Roughness;
        inoutState.BaseMetallic = materialOrNull->Metallic;
        for (const PreviewObject& object : presentedScene.Objects)
        {
            if (object.Id == entityId && object.Surface >= 0 && object.Surface < presentedScene.Surfaces.size())
            {
                const PreviewSurface& surface = presentedScene.Surfaces[object.Surface];
                inoutState.BaseColorLinear = {surface.FlatTint.X, surface.FlatTint.Y, surface.FlatTint.Z};
                break;
            }
        }
    }

    inoutState.Uses.clear();
    inoutState.AffectedInheritingSlots.clear();
    inoutState.InheritingUserCount = 0;
    inoutState.OverrideUserCount = 0;
    const QJsonArray entities = world.Draft().value(QStringLiteral("entities")).toArray();
    for (const QJsonValue value : entities)
    {
        const QJsonObject user = value.toObject();
        const QJsonObject slot = ReadWorldSceneSlot(user);
        if (world.GetMaterialResourceId(slot) == resourceId)
        {
            const QString userId = user.value(QStringLiteral("id")).toString();
            const QString userName = user.value(QStringLiteral("name")).toString();
            const bool isOverride = slot.contains(QStringLiteral("coating")) == true;
            const bool isProjectBrdf = slot.contains(QStringLiteral("project_brdf")) == true;
            const QString selfMarker = userId == entityId ? QStringLiteral(" (this slot)") : QString();
            const QString scope = isOverride == true ? QStringLiteral("slot override") : QStringLiteral("inherits");
            inoutState.Uses.append(QStringLiteral("%1%2 · %3").arg(userName, selfMarker, scope));
            if (isOverride == true)
            {
                ++inoutState.OverrideUserCount;
            }
            else if (isProjectBrdf == false)
            {
                ++inoutState.InheritingUserCount;
                inoutState.AffectedInheritingSlots.append(QStringLiteral("%1 · %2").arg(userName, userId));
            }
        }
    }
    inoutState.WorldLighting = ExtractIsolatedPreviewLighting(presentedScene);
    inoutState.SelectedMesh = ExtractIsolatedPreviewMesh(presentedScene, entityId);
}

WorldMaterialDocument::WorldMaterialDocument(QWidget* parent,
                                             const QString& entityId,
                                             foundation::uint64 worldGeneration,
                                             content::scene_format::MaterialModel model)
    : QDialog(parent), mEntityId(entityId), mWorldGeneration(worldGeneration), mModel(model),
      mIdentity(MakeMaterialLabel(this)), mUsesSummary(MakeMaterialLabel(this)),
      mPreviewStatus(MakeMaterialLabel(this)), mStatus(MakeMaterialLabel(this)), mUses(new QListWidget(this)),
      mApply(MakeMaterialButton(QStringLiteral("Apply to Slot"), QStringLiteral("materialApply"), this)),
      mApplyShared(
          MakeMaterialButton(QStringLiteral("Apply to Shared Coating…"), QStringLiteral("materialApplyShared"), this)),
      mReset(MakeMaterialButton(QStringLiteral("Reset Fields"), QStringLiteral("materialReset"), this)),
      mInherit(MakeMaterialButton(QStringLiteral("Use Inherited Coating"), QStringLiteral("materialInherit"), this)),
      mUndo(MakeMaterialButton(QStringLiteral("Undo World Edit"), QStringLiteral("materialUndo"), this)),
      mRedo(MakeMaterialButton(QStringLiteral("Redo World Edit"), QStringLiteral("materialRedo"), this)),
      mSave(MakeMaterialButton(QStringLiteral("Save World"), QStringLiteral("materialSave"), this)),
      mPreviewShape(new QComboBox(this)), mPreviewLighting(new QComboBox(this)), mPreviewProfile(new QComboBox(this)),
      mWorldProfileButton(MakeMaterialButton(QStringLiteral("Show Clear Coat in World"),
                                             QStringLiteral("materialWorldProfileButton"),
                                             this)),
      mPreviewInheritedImage(MakePreviewImageLabel(QStringLiteral("materialPreviewInherited"),
                                                   QStringLiteral("Inherited material preview"),
                                                   this)),
      mPreviewDraftImage(MakePreviewImageLabel(QStringLiteral("materialPreviewDraft"),
                                               QStringLiteral("Draft material preview"),
                                               this)),
      mPreviewDraftCaption(MakeMaterialLabel(this)), mPreviewDelta(MakeMaterialLabel(this)),
      mPreviewMeta(MakeMaterialLabel(this)), mPreviewLimitation(MakeMaterialLabel(this))
{
    setObjectName(QStringLiteral("worldMaterialDocument"));
    setWindowTitle(QStringLiteral("Material"));
    setAttribute(Qt::WA_DeleteOnClose);

    QVBoxLayout* outerLayout = new QVBoxLayout(this);
    QScrollArea* scrollArea = new QScrollArea(this);
    scrollArea->setWidgetResizable(true);
    scrollArea->setFrameShape(QFrame::NoFrame);
    QWidget* content = new QWidget(scrollArea);
    QVBoxLayout* layout = new QVBoxLayout(content);

    mIdentity->setObjectName(QStringLiteral("materialIdentity"));
    layout->addWidget(mIdentity);

    QFormLayout* fields = new QFormLayout;
    ConfigureInspectorForm(*fields);
    for (const CoatingField& field : GetCoatingFields(mModel))
    {
        const QString key = field.GetName();
        QWidget* rowWidget = new QWidget(content);
        QHBoxLayout* rowLayout = new QHBoxLayout(rowWidget);
        rowLayout->setContentsMargins(0, 0, 0, 0);
        QLineEdit* input = new QLineEdit(rowWidget);
        input->setObjectName(QStringLiteral("materialCoating:") + key);
        input->setAccessibleName(QString::fromUtf8(field.Label));
        QLabel* inheritedLabel = new QLabel(rowWidget);
        inheritedLabel->setObjectName(QStringLiteral("materialInherited:") + key);
        inheritedLabel->setTextFormat(Qt::PlainText);
        rowLayout->addWidget(input, 1);
        rowLayout->addWidget(inheritedLabel);
        fields->addRow(QString::fromUtf8(field.Label), rowWidget);
        mInputs.insert(key, input);
        mInheritedLabels.insert(key, inheritedLabel);
        connect(input, &QLineEdit::textEdited, this, [this]() {
            mHasInputEdits = true;
            mStatus->clear();
            updateActions();
            updateInheritedLabels();
            updateIsolatedPreview();
        });
    }
    layout->addLayout(fields);

    mApply->setToolTip(QStringLiteral("Give only this slot its own coating override. Other slots stay unchanged."));
    mApplyShared->setToolTip(
        QStringLiteral("Review affected inheriting slots and update the shared World coating. Slots with overrides "
                       "keep their own values."));
    QHBoxLayout* editActions = new QHBoxLayout;
    editActions->addWidget(mApply);
    editActions->addWidget(mApplyShared);
    editActions->addWidget(mReset);
    layout->addLayout(editActions);
    layout->addWidget(mInherit);

    QGroupBox* previewBox = new QGroupBox(QStringLiteral("Isolated comparison preview"), content);
    previewBox->setObjectName(QStringLiteral("materialIsolatedPreview"));
    QVBoxLayout* previewLayout = new QVBoxLayout(previewBox);

    QHBoxLayout* previewControls = new QHBoxLayout;
    mPreviewShape->setObjectName(QStringLiteral("materialPreviewShape"));
    mPreviewShape->setAccessibleName(QStringLiteral("Isolated preview shape"));
    mPreviewShape->addItem(QStringLiteral("Sphere"), static_cast<int>(IsolatedPreviewShape::Sphere));
    mPreviewShape->addItem(QStringLiteral("Plane"), static_cast<int>(IsolatedPreviewShape::Plane));
    mPreviewShape->addItem(QStringLiteral("Selected mesh"), static_cast<int>(IsolatedPreviewShape::SelectedMesh));

    mPreviewLighting->setObjectName(QStringLiteral("materialPreviewLighting"));
    mPreviewLighting->setAccessibleName(QStringLiteral("Isolated preview lighting"));
    mPreviewLighting->addItem(QStringLiteral("World lighting"),
                              static_cast<int>(IsolatedPreviewLighting::WorldLighting));
    mPreviewLighting->addItem(QStringLiteral("Neutral preview rig"),
                              static_cast<int>(IsolatedPreviewLighting::NeutralRig));

    mPreviewProfile->setObjectName(QStringLiteral("materialPreviewProfile"));
    mPreviewProfile->setAccessibleName(QStringLiteral("Isolated preview profile"));
    if (mModel == content::scene_format::MaterialModel::CoatedConductor)
    {
        mPreviewProfile->addItem(DescribeIsolatedPreviewProfile(IsolatedPreviewProfile::CoatedConductorRaster),
                                 static_cast<int>(IsolatedPreviewProfile::CoatedConductorRaster));
        mPreviewProfile->setEnabled(false);
    }
    else
    {
        mPreviewProfile->addItem(DescribeIsolatedPreviewProfile(IsolatedPreviewProfile::ClearCoatTrial),
                                 static_cast<int>(IsolatedPreviewProfile::ClearCoatTrial));
        mPreviewProfile->addItem(DescribeIsolatedPreviewProfile(IsolatedPreviewProfile::Lit),
                                 static_cast<int>(IsolatedPreviewProfile::Lit));
    }

    previewControls->addWidget(mPreviewShape);
    previewControls->addWidget(mPreviewLighting);
    previewControls->addWidget(mPreviewProfile);
    previewControls->addWidget(mWorldProfileButton);
    previewLayout->addLayout(previewControls);

    QGridLayout* imagesLayout = new QGridLayout;
    QLabel* inheritedCaption = new QLabel(QStringLiteral("Inherited"), previewBox);
    inheritedCaption->setAlignment(Qt::AlignCenter);
    mPreviewDraftCaption->setAlignment(Qt::AlignCenter);
    mPreviewDraftCaption->setObjectName(QStringLiteral("materialPreviewDraftCaption"));
    mPreviewDraftCaption->setText(QStringLiteral("Current / Draft"));
    imagesLayout->addWidget(mPreviewInheritedImage, 0, 0, Qt::AlignCenter);
    imagesLayout->addWidget(mPreviewDraftImage, 0, 1, Qt::AlignCenter);
    imagesLayout->addWidget(inheritedCaption, 1, 0, Qt::AlignCenter);
    imagesLayout->addWidget(mPreviewDraftCaption, 1, 1, Qt::AlignCenter);
    previewLayout->addLayout(imagesLayout);

    mPreviewDelta->setObjectName(QStringLiteral("materialPreviewDelta"));
    mPreviewMeta->setObjectName(QStringLiteral("materialPreviewMeta"));
    mPreviewLimitation->setObjectName(QStringLiteral("materialPreviewLimitation"));
    previewLayout->addWidget(mPreviewDelta);
    previewLayout->addWidget(mPreviewMeta);
    previewLayout->addWidget(mPreviewLimitation);
    layout->addWidget(previewBox);

    QLabel* usesLabel = new QLabel(QStringLiteral("Slots using this material"), content);
    usesLabel->setBuddy(mUses);
    mUsesSummary->setObjectName(QStringLiteral("materialUsesSummary"));
    mUses->setObjectName(QStringLiteral("materialUses"));
    mUses->setAccessibleName(usesLabel->text());
    layout->addWidget(usesLabel);
    layout->addWidget(mUsesSummary);
    layout->addWidget(mUses);

    mPreviewStatus->setObjectName(QStringLiteral("materialPreviewStatus"));
    layout->addWidget(mPreviewStatus);
    mStatus->setObjectName(QStringLiteral("materialStatus"));
    layout->addWidget(mStatus);

    scrollArea->setWidget(content);
    outerLayout->addWidget(scrollArea, 1);

    QHBoxLayout* worldActions = new QHBoxLayout;
    worldActions->addWidget(mUndo);
    worldActions->addWidget(mRedo);
    worldActions->addWidget(mSave);
    outerLayout->addLayout(worldActions);

    connect(mPreviewShape, &QComboBox::currentIndexChanged, this, &WorldMaterialDocument::updateIsolatedPreview);
    connect(mPreviewLighting, &QComboBox::currentIndexChanged, this, &WorldMaterialDocument::updateIsolatedPreview);
    connect(mPreviewProfile, &QComboBox::currentIndexChanged, this, &WorldMaterialDocument::updateIsolatedPreview);
    connect(mWorldProfileButton, &QPushButton::clicked, this, [this]() {
        Q_EMIT WorldProfileToggleRequested(mState.IsWorldOnClearCoat == false);
    });
    connect(mApply, &QPushButton::clicked, this, &WorldMaterialDocument::applyCoating);
    connect(mApplyShared, &QPushButton::clicked, this, &WorldMaterialDocument::applySharedCoating);
    connect(mReset, &QPushButton::clicked, this, &WorldMaterialDocument::resetInputs);
    connect(mInherit, &QPushButton::clicked, this, [this]() {
        QMessageBox* confirmation = new QMessageBox(
            QMessageBox::Question,
            QStringLiteral("Use inherited coating"),
            QStringLiteral("Remove the coating override from %1 and use its inherited values?").arg(mState.SlotName),
            QMessageBox::Cancel,
            this);
        confirmation->setObjectName(QStringLiteral("materialConfirmInheritance"));
        confirmation->setAttribute(Qt::WA_DeleteOnClose);
        confirmation->setTextFormat(Qt::PlainText);
        QPushButton* apply = confirmation->addButton(QStringLiteral("Remove Override"), QMessageBox::AcceptRole);
        apply->setObjectName(QStringLiteral("materialRemoveOverride"));
        confirmation->setDefaultButton(QMessageBox::Cancel);
        const QJsonObject before = mState.Coating;
        connect(confirmation, &QMessageBox::finished, this, [this, confirmation, apply, before]() {
            if (confirmation->clickedButton() == apply && mInherit->isEnabled() == true && mState.Coating == before)
            {
                Q_EMIT InheritanceRequested();
            }
        });
        confirmation->open();
    });
    connect(mUndo, &QPushButton::clicked, this, &WorldMaterialDocument::UndoRequested);
    connect(mRedo, &QPushButton::clicked, this, &WorldMaterialDocument::RedoRequested);
    connect(mSave, &QPushButton::clicked, this, &WorldMaterialDocument::SaveRequested);
}

bool WorldMaterialDocument::IsEditing(const QString& entityId,
                                      const QString& resourceId,
                                      foundation::uint64 generation) const
{
    return mWorldGeneration == generation && mEntityId == entityId && mState.ResourceId == resourceId;
}

const QString& WorldMaterialDocument::GetEntityId() const noexcept
{
    return mEntityId;
}

void WorldMaterialDocument::SetState(const MaterialDocumentState& state)
{
    if (mState.Uses != state.Uses)
    {
        mUses->clear();
        mUses->addItems(state.Uses);
    }
    const bool hasWorldStatusChanged = mState.WorldStatus != state.WorldStatus;
    mState = state;
    const QString layers =
        mModel == content::scene_format::MaterialModel::CoatedConductor
            ? QStringLiteral("Coated conductor\nLayers: dielectric coat over a rough conductor (metallic paint)")
            : QStringLiteral("Coated diffuse\nLayers: dielectric coat over a diffuse substrate");
    const QString inheritedSource =
        state.InheritedSourceLabel.isEmpty() == false ? state.InheritedSourceLabel : QStringLiteral("Inherited values");
    mIdentity->setText(
        QStringLiteral("%1 · %2\n%3 · %4 · Inherits from: %5\n%6")
            .arg(state.MaterialName,
                 layers,
                 state.SlotName,
                 state.HasSlotOverride == true ? QStringLiteral("Slot override") : QStringLiteral("Inherited coating"),
                 inheritedSource,
                 state.ResourceId));
    mUsesSummary->setText(
        QStringLiteral("%1 %2 use this material · %3 %4 · %5 %6")
            .arg(state.Uses.size())
            .arg(state.Uses.size() == 1 ? QStringLiteral("slot") : QStringLiteral("slots"))
            .arg(state.InheritingUserCount)
            .arg(state.InheritingUserCount == 1 ? QStringLiteral("inherits") : QStringLiteral("inherit"))
            .arg(state.OverrideUserCount)
            .arg(state.OverrideUserCount == 1 ? QStringLiteral("override") : QStringLiteral("overrides")));
    mPreviewStatus->setText(state.PreviewStatus);
    if (mHasInputEdits == false && state.Coating != mInputValues && state.Coating.isEmpty() == false)
    {
        resetInputs();
    }
    if (mHasInputEdits == false && hasWorldStatusChanged == true)
    {
        mStatus->setText(state.WorldStatus);
    }
    updateActions();
    updateInheritedLabels();
    updateIsolatedPreview();
}

void WorldMaterialDocument::ShowError(const QString& message)
{
    mStatus->setText(message);
}

void WorldMaterialDocument::AcceptEdits()
{
    mHasInputEdits = false;
    mStatus->clear();
}

bool WorldMaterialDocument::HasUnappliedEdits() const noexcept
{
    return mHasInputEdits;
}

const IsolatedPreviewResult& WorldMaterialDocument::GetLastPreview() const noexcept
{
    return mLastPreview;
}

void WorldMaterialDocument::reject()
{
    if (mHasInputEdits == false)
    {
        QDialog::reject();
        return;
    }
    QMessageBox* existingOrNull = findChild<QMessageBox*>(QStringLiteral("materialConfirmDiscard"));
    if (existingOrNull != nullptr && existingOrNull->isVisible() == true)
    {
        existingOrNull->raise();
        return;
    }
    QMessageBox* confirmation =
        new QMessageBox(QMessageBox::Question,
                        QStringLiteral("Discard coating edits?"),
                        QStringLiteral("Close this Material document and discard its unapplied fields?"),
                        QMessageBox::Discard | QMessageBox::Cancel,
                        this);
    confirmation->setObjectName(QStringLiteral("materialConfirmDiscard"));
    confirmation->setAttribute(Qt::WA_DeleteOnClose);
    confirmation->setDefaultButton(QMessageBox::Cancel);
    connect(confirmation, &QMessageBox::finished, this, [this](foundation::int32 result) {
        if (result == QMessageBox::Discard)
        {
            QDialog::reject();
        }
    });
    confirmation->open();
}

bool WorldMaterialDocument::readInputs(QJsonObject& outValues, bool& outHasChanged)
{
    QJsonObject values;
    bool hasChanged = false;
    for (const CoatingField& field : GetCoatingFields(mModel))
    {
        QLineEdit* input = mInputs.value(field.GetName());
        QJsonValue value;
        bool hasFieldChanged = false;
        QString error;
        if (ReadCoatingInput(field, *input, value, hasFieldChanged, error) == false)
        {
            ShowError(error);
            input->setFocus();
            return false;
        }
        field.Write(value, values);
        hasChanged = hasChanged == true || hasFieldChanged == true;
    }
    outValues = values;
    outHasChanged = hasChanged;
    return true;
}

void WorldMaterialDocument::applyCoating()
{
    if (mApply->isEnabled() == false)
    {
        return;
    }
    QJsonObject values;
    bool hasChanged = false;
    if (readInputs(values, hasChanged) == false)
    {
        return;
    }
    if (hasChanged == false)
    {
        resetInputs();
        return;
    }
    Q_EMIT CoatingRequested(values);
}

void WorldMaterialDocument::applySharedCoating()
{
    if (mApplyShared->isEnabled() == false)
    {
        return;
    }
    QJsonObject values;
    bool hasChanged = false;
    if (readInputs(values, hasChanged) == false)
    {
        return;
    }
    if (hasChanged == false)
    {
        resetInputs();
        return;
    }
    QStringList affected = mState.AffectedInheritingSlots;
    QString message = QStringLiteral("Apply these values to %1 inherited %2 and future imports of this material?")
                          .arg(affected.size())
                          .arg(affected.size() == 1 ? QStringLiteral("slot") : QStringLiteral("slots"));
    if (mState.OverrideUserCount > 0)
    {
        message += QStringLiteral(" %1 %2 with an override will keep its own values.")
                       .arg(mState.OverrideUserCount)
                       .arg(mState.OverrideUserCount == 1 ? QStringLiteral("slot") : QStringLiteral("slots"));
    }
    QMessageBox* confirmation = new QMessageBox(QMessageBox::Question,
                                                QStringLiteral("Edit shared coating"),
                                                message,
                                                QMessageBox::Cancel,
                                                this);
    confirmation->setObjectName(QStringLiteral("materialConfirmSharedCoating"));
    confirmation->setAttribute(Qt::WA_DeleteOnClose);
    confirmation->setTextFormat(Qt::PlainText);
    const QString affectedSlots = affected.join(QLatin1Char('\n'));
    if (affected.size() <= INLINE_SLOT_LIMIT)
    {
        confirmation->setInformativeText(affectedSlots);
    }
    else
    {
        confirmation->setDetailedText(affectedSlots);
    }
    QPushButton* acceptButton =
        confirmation->addButton(QStringLiteral("Apply to Shared Coating"), QMessageBox::AcceptRole);
    acceptButton->setObjectName(QStringLiteral("materialConfirmSharedApply"));
    confirmation->setDefaultButton(QMessageBox::Cancel);
    const QJsonObject beforeCoating = mState.Coating;
    const QStringList beforeAffected = affected;
    connect(confirmation,
            &QMessageBox::finished,
            this,
            [this, confirmation, acceptButton, values, beforeCoating, beforeAffected]() {
                if (confirmation->clickedButton() != acceptButton)
                {
                    return;
                }
                if (mApplyShared->isEnabled() == false || mState.Coating != beforeCoating ||
                    mState.AffectedInheritingSlots != beforeAffected)
                {
                    ShowError(QStringLiteral(
                        "The World changed while confirming. Review the affected slots and apply again."));
                    return;
                }
                Q_EMIT SharedCoatingRequested(values);
            });
    confirmation->open();
}

void WorldMaterialDocument::resetInputs()
{
    mInputValues = mState.Coating;
    for (const CoatingField& field : GetCoatingFields(mModel))
    {
        QLineEdit* input = mInputs.value(field.GetName());
        const QJsonValue value = field.Read(mInputValues);
        if (value.isDouble() == true)
        {
            SetCoatingInput(*input, value);
        }
        else
        {
            input->clear();
        }
    }
    AcceptEdits();
    updateActions();
    updateInheritedLabels();
    updateIsolatedPreview();
}

void WorldMaterialDocument::updateActions()
{
    const bool hasConflict =
        mHasInputEdits == true && mState.Coating.isEmpty() == false && mInputValues != mState.Coating;
    const bool canEdit = mState.CanEdit == true && hasConflict == false;
    for (QLineEdit* input : mInputs)
    {
        input->setEnabled(canEdit);
    }
    mApply->setEnabled(canEdit == true && mHasInputEdits == true);
    const bool canApplyShared =
        canEdit == true && mHasInputEdits == true && mState.HasSlotOverride == false && mState.CanEditShared == true;
    mApplyShared->setEnabled(canApplyShared);
    if (mState.HasSlotOverride == true)
    {
        mApplyShared->setToolTip(
            QStringLiteral("This slot has its own override. Use Inherited Coating to edit the shared instance for "
                           "all inheriting slots."));
    }
    else
    {
        mApplyShared->setToolTip(
            QStringLiteral("Review affected inheriting slots and update the shared World coating. Slots with "
                           "overrides keep their own values."));
    }
    mReset->setEnabled(mHasInputEdits);
    mInherit->setEnabled(canEdit == true && mHasInputEdits == false && mState.HasSlotOverride == true);
    mUndo->setEnabled(mHasInputEdits == false && mState.CanUndo == true);
    mRedo->setEnabled(mHasInputEdits == false && mState.CanRedo == true);
    mSave->setEnabled(mHasInputEdits == false && mState.CanSave == true);

    mWorldProfileButton->setVisible(mModel == content::scene_format::MaterialModel::CoatedDiffuse);
    mWorldProfileButton->setEnabled(mState.CanToggleWorldProfile);
    mWorldProfileButton->setText(mState.IsWorldOnClearCoat == true ? QStringLiteral("Show Lit in World")
                                                                   : QStringLiteral("Show Clear Coat in World"));
    mWorldProfileButton->setToolTip(
        QStringLiteral("Switch the World viewport's built-in raster comparison without changing the camera or "
                       "World lights."));
    if (hasConflict == true)
    {
        ShowError(QStringLiteral("The coating changed in World. Reset Fields to load its current values."));
    }
}

void WorldMaterialDocument::updateInheritedLabels()
{
    for (const CoatingField& field : GetCoatingFields(mModel))
    {
        QLabel* label = mInheritedLabels.value(field.GetName());
        if (label == nullptr)
        {
            continue;
        }
        const QJsonValue inheritedValue = field.Read(mState.InheritedCoating);
        if (inheritedValue.isDouble() == false)
        {
            label->setText(QStringLiteral("Inherited: unavailable"));
            continue;
        }
        const QJsonValue appliedValue = field.Read(mState.Coating);
        const bool isOverride = mState.HasSlotOverride == true && AreValuesEqual(appliedValue, inheritedValue) == false;
        label->setText(isOverride == true
                           ? QStringLiteral("Inherited: %1 · Override").arg(FormatCoatingNumber(inheritedValue))
                           : QStringLiteral("Inherited: %1").arg(FormatCoatingNumber(inheritedValue)));
    }
}

void WorldMaterialDocument::updateIsolatedPreview()
{
    QJsonObject draftValues = mState.Coating;
    bool isDraftValid = true;
    if (mHasInputEdits == true)
    {
        QJsonObject parsed;
        for (const CoatingField& field : GetCoatingFields(mModel))
        {
            QLineEdit* input = mInputs.value(field.GetName());
            QJsonValue value;
            bool hasFieldChanged = false;
            QString error;
            if (ReadCoatingInput(field, *input, value, hasFieldChanged, error) == false)
            {
                isDraftValid = false;
                break;
            }
            field.Write(value, parsed);
        }
        if (isDraftValid == true)
        {
            draftValues = parsed;
        }
    }

    IsolatedPreviewInput previewInput;
    previewInput.Model = mModel;
    previewInput.InheritedCoating = mState.InheritedCoating;
    previewInput.DraftCoating = draftValues;
    previewInput.BaseColorLinear = mState.BaseColorLinear;
    previewInput.BaseRoughness = mState.BaseRoughness;
    previewInput.BaseMetallic = mState.BaseMetallic;
    previewInput.Shape = static_cast<IsolatedPreviewShape>(mPreviewShape->currentData().toInt());
    previewInput.Lighting = static_cast<IsolatedPreviewLighting>(mPreviewLighting->currentData().toInt());
    previewInput.Profile = static_cast<IsolatedPreviewProfile>(mPreviewProfile->currentData().toInt());
    previewInput.ExposureMultiplier = mState.ExposureMultiplier;
    previewInput.ExposureLabel = mState.ExposureLabel;
    previewInput.WorldProfileLabel = mState.WorldProfileLabel;
    previewInput.WorldLighting = mState.WorldLighting;
    previewInput.SelectedMesh = mState.SelectedMesh;
    RenderIsolatedMaterialPreview(previewInput, mLastPreview);

    mPreviewInheritedImage->setPixmap(QPixmap::fromImage(mLastPreview.InheritedImage));
    mPreviewDraftImage->setPixmap(QPixmap::fromImage(mLastPreview.DraftImage));
    if (isDraftValid == false || mLastPreview.HasValidDraft == false)
    {
        mPreviewDraftCaption->setText(QStringLiteral("Draft invalid · showing last applied"));
    }
    else if (mHasInputEdits == true)
    {
        mPreviewDraftCaption->setText(QStringLiteral("Draft (unapplied)"));
    }
    else if (mState.HasSlotOverride == true)
    {
        mPreviewDraftCaption->setText(QStringLiteral("Slot override (applied)"));
    }
    else
    {
        mPreviewDraftCaption->setText(QStringLiteral("Current (inherited)"));
    }

    if (mLastPreview.MeanAbsoluteDifference < DIFFERENCE_EPSILON)
    {
        mPreviewDelta->setText(QStringLiteral("Comparison: no visible difference in this profile."));
    }
    else
    {
        mPreviewDelta->setText(QStringLiteral("Comparison: Δ mean %1 · max %2 (sRGB display)")
                                   .arg(QString::number(mLastPreview.MeanAbsoluteDifference, 'f', DIFFERENCE_DECIMALS),
                                        QString::number(mLastPreview.MaxChannelDifference, 'f', DIFFERENCE_DECIMALS)));
    }
    mPreviewMeta->setText(QStringLiteral("%1\n%2 · %3\n%4\n%5 · World camera and authored lights are preserved.")
                              .arg(mLastPreview.ShapeLabel,
                                   mLastPreview.LightingLabel,
                                   mLastPreview.EnvironmentLabel,
                                   mLastPreview.ExposureLabel,
                                   mLastPreview.ProfileLabel));
    mPreviewLimitation->setText(QStringLiteral("Profile limit: %1").arg(mLastPreview.ProfileLimitation));
}
} // namespace ludus::editor
