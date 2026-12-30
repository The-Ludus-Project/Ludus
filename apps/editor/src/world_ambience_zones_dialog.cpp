#include "internal/world_ambience_zones_dialog.h"

#include "design_tokens.h"
#include "internal/world_ambience.h"
#include "internal/world_ambience_generation.h"
#include "internal/world_ambience_route_panel.h"
#include "internal/world_ambience_zone_fields.h"
#include "internal/world_ambience_zones.h"
#include "internal/world_climate_terrain.h"
#include "internal/world_document.h"

#include <ludus/content/procedural/ambience/ambience_generation.h>
#include <ludus/foundation/base/core.h>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace ludus::editor
{
using namespace foundation;
using namespace Qt::StringLiterals;
namespace ambience = content::ambience;

namespace
{
constexpr int32 DIALOG_WIDTH = 1240;
constexpr int32 DIALOG_HEIGHT = 760;
/// Role of a problem row holding the index of its zone.
constexpr int32 ZONE_ROLE = Qt::UserRole;
constexpr int32 PROBLEM_ROWS = 4;
/// Half the size of a new shelter in metres: a room of 6 by 3 by 6 metres.
constexpr math::Vector3d SHELTER_HALF_SIZE_METRES{3, 1.5, 3};

[[nodiscard]] QString ToQString(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}
} // namespace

WorldAmbienceZonesDialog::WorldAmbienceZonesDialog(const WorldDocument& world,
                                                   const QString& projectRoot,
                                                   QWidget* parentOrNull)
    : QDialog(parentOrNull), mWorld(world), mProjectRoot(projectRoot),
      mMusicIds(ListWorldAmbienceMusicIds(projectRoot)),
      mLoopCue(world.Draft().value("ambience"_L1).toObject().value("cue"_L1).toString())
{
    setObjectName(QStringLiteral("worldAmbienceZonesDialog"));
    setWindowTitle(QStringLiteral("Ambience Zones"));
    resize(DIALOG_WIDTH, DIALOG_HEIGHT);

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setSpacing(design::SPACING_MEDIUM);
    QHBoxLayout* columns = new QHBoxLayout();
    columns->setSpacing(design::SPACING_LARGE);
    QVBoxLayout* left = new QVBoxLayout();
    left->addWidget(buildGeneration());
    left->addWidget(buildZones(), 1);
    columns->addLayout(left, 1);
    QScrollArea* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mFieldsOrNull = new WorldAmbienceZoneFields(mMusicIds, scroll);
    scroll->setWidget(mFieldsOrNull);
    scroll->setMinimumWidth(mFieldsOrNull->minimumSizeHint().width() + design::SPACING_PAGE);
    columns->addWidget(scroll, 1);
    mRouteOrNull = new WorldAmbienceRoutePanel(QDir(projectRoot).filePath(QStringLiteral("content")), this);
    columns->addWidget(mRouteOrNull, 1);
    layout->addLayout(columns, 1);
    mStatusOrNull = new QLabel(this);
    mStatusOrNull->setObjectName(QStringLiteral("worldAmbienceZonesStatus"));
    mStatusOrNull->setWordWrap(true);
    mStatusOrNull->setTextFormat(Qt::PlainText);
    layout->addWidget(mStatusOrNull);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->setObjectName(QStringLiteral("worldAmbienceZonesButtons"));
    layout->addWidget(buttons);
    // OK is confirmed by the owner, which validates the World before accepting.
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(mFieldsOrNull, &WorldAmbienceZoneFields::Edited, this, &WorldAmbienceZonesDialog::applyFields);
    connect(mFieldsOrNull,
            &WorldAmbienceZoneFields::UseGeneratedRequested,
            this,
            &WorldAmbienceZonesDialog::useGenerated,
            // The fields are shown again while their own button is being handled.
            Qt::QueuedConnection);

    QString error;
    if (TryReadWorldAmbienceZones(world.Draft(), mZones, error) == false)
    {
        mStatusOrNull->setText(error);
    }
    mRouteOrNull->SetSolarHour(GetWorldAmbienceHour(world.Draft()));
    showGenerationInputs();
    showZones(0);
}

QWidget* WorldAmbienceZonesDialog::buildGeneration()
{
    QGroupBox* group = new QGroupBox(QStringLiteral("Generate from the landscape"), this);
    QFormLayout* layout = new QFormLayout(group);
    layout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    mTerrainOrNull = new QComboBox(group);
    mTerrainOrNull->setObjectName(QStringLiteral("worldAmbienceTerrain"));
    for (const WorldClimateTerrain& terrain : ListClimateTerrains(mWorld))
    {
        mTerrainOrNull->addItem(terrain.ChoiceName, terrain.Key);
    }
    layout->addRow(QStringLiteral("Terrain"), mTerrainOrNull);
    mRecipeOrNull = new QComboBox(group);
    mRecipeOrNull->setObjectName(QStringLiteral("worldAmbienceRecipe"));
    mRecipeOrNull->addItem(QStringLiteral("No biomes"), QString());
    for (const QString& recipe : ListWorldBiomeRecipes(mProjectRoot))
    {
        mRecipeOrNull->addItem(recipe, recipe);
    }
    mRecipeOrNull->setToolTip(QStringLiteral("A biome recipe (.biomerecipe.json) of this project"));
    layout->addRow(QStringLiteral("Biomes"), mRecipeOrNull);
    mWaterOrNull = new QCheckBox(QStringLiteral("Water of the terrain, heard within"), group);
    mWaterOrNull->setObjectName(QStringLiteral("worldAmbienceWater"));
    mWaterReachOrNull = new QDoubleSpinBox(group);
    mWaterReachOrNull->setObjectName(QStringLiteral("worldAmbienceWaterReach"));
    mWaterReachOrNull->setAccessibleName(QStringLiteral("Distance over which water is heard"));
    mWaterReachOrNull->setRange(1, ambience::MAX_AMBIENCE_WATER_REACH_METRES);
    mWaterReachOrNull->setSuffix(QStringLiteral(" m"));
    layout->addRow(mWaterOrNull, mWaterReachOrNull);
    connect(mWaterOrNull, &QCheckBox::toggled, mWaterReachOrNull, &QWidget::setEnabled);
    mRestoreRemovedOrNull = new QCheckBox(QStringLiteral("Bring back zones I removed"), group);
    mRestoreRemovedOrNull->setObjectName(QStringLiteral("worldAmbienceRestoreRemoved"));
    layout->addRow(mRestoreRemovedOrNull);
    QPushButton* generateButton = new QPushButton(QStringLiteral("Generate"), group);
    generateButton->setObjectName(QStringLiteral("worldAmbienceGenerate"));
    generateButton->setAutoDefault(false);
    layout->addRow(generateButton);
    connect(generateButton, &QPushButton::clicked, this, [this]() { static_cast<void>(generate(false)); });
    return group;
}

QWidget* WorldAmbienceZonesDialog::buildZones()
{
    QWidget* panel = new QWidget(this);
    QVBoxLayout* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(design::SPACING_SMALL);
    mZoneListOrNull = new QTreeWidget(panel);
    mZoneListOrNull->setObjectName(QStringLiteral("worldAmbienceZoneList"));
    mZoneListOrNull->setAccessibleName(QStringLiteral("Ambience zones"));
    mZoneListOrNull->setHeaderLabels({QStringLiteral("Zone"), QStringLiteral("Plays"), QStringLiteral("Priority")});
    mZoneListOrNull->setRootIsDecorated(false);
    mZoneListOrNull->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    layout->addWidget(mZoneListOrNull, 1);
    QHBoxLayout* buttons = new QHBoxLayout();
    QPushButton* shelter = new QPushButton(QStringLiteral("Add Shelter"), panel);
    shelter->setObjectName(QStringLiteral("worldAmbienceAddShelter"));
    shelter->setToolTip(QStringLiteral("Add a box that quiets the outside, at the selected entity"));
    mRemoveOrNull = new QPushButton(QStringLiteral("Remove"), panel);
    mRemoveOrNull->setObjectName(QStringLiteral("worldAmbienceRemoveZone"));
    for (QPushButton* button : {shelter, mRemoveOrNull})
    {
        button->setAutoDefault(false);
        buttons->addWidget(button);
    }
    buttons->addStretch(1);
    layout->addLayout(buttons);
    mProblemsOrNull = new QListWidget(panel);
    mProblemsOrNull->setObjectName(QStringLiteral("worldAmbienceProblems"));
    mProblemsOrNull->setAccessibleName(QStringLiteral("Bindings to repair"));
    mProblemsOrNull->setWordWrap(true);
    mProblemsOrNull->setMaximumHeight(design::SIZE_ROW * 2 * PROBLEM_ROWS);
    layout->addWidget(mProblemsOrNull);
    connect(mZoneListOrNull, &QTreeWidget::currentItemChanged, this, [this]() {
        mFieldsOrNull->ShowZone(getSelectedZone());
        mRemoveOrNull->setEnabled(getSelectedZone() != nullptr);
    });
    connect(shelter, &QPushButton::clicked, this, &WorldAmbienceZonesDialog::addShelter);
    connect(mRemoveOrNull, &QPushButton::clicked, this, &WorldAmbienceZonesDialog::removeZone);
    // A problem leads to the zone whose binding needs the repair.
    const auto showZoneOf = [this](const QListWidgetItem* itemOrNull) {
        if (itemOrNull != nullptr)
        {
            mZoneListOrNull->setCurrentItem(mZoneListOrNull->topLevelItem(itemOrNull->data(ZONE_ROLE).toInt()));
        }
    };
    connect(mProblemsOrNull, &QListWidget::itemClicked, this, showZoneOf);
    connect(mProblemsOrNull, &QListWidget::itemActivated, this, showZoneOf);
    return panel;
}

void WorldAmbienceZonesDialog::showGenerationInputs()
{
    const ambience::AmbienceGeneration& generation = mZones.Generation;
    mWaterOrNull->setChecked(generation.ShouldIncludeWater);
    mWaterReachOrNull->setValue(generation.WaterReachMetres);
    if (generation.IsPresent == false)
    {
        // A project normally has one recipe.
        mRecipeOrNull->setCurrentIndex(mRecipeOrNull->count() > 1 ? 1 : 0);
        return;
    }
    mTerrainOrNull->setCurrentIndex(mTerrainOrNull->findData(ToQString(generation.Terrain.GetView())));
    const QString recipe = ToQString(generation.Recipe.GetView());
    if (mRecipeOrNull->findData(recipe) < 0)
    {
        // Generating names the missing file instead of silently using another recipe.
        mRecipeOrNull->addItem(recipe, recipe);
    }
    mRecipeOrNull->setCurrentIndex(mRecipeOrNull->findData(recipe));
}

bool WorldAmbienceZonesDialog::generate(bool shouldUseRecorded)
{
    const ambience::AmbienceGeneration& recorded = mZones.Generation;
    WorldAmbienceRequest request
    {
        .Terrain = mTerrainOrNull->currentData().toString(),
        .Recipe = mRecipeOrNull->currentData().toString(),
        .ShouldIncludeWater = mWaterOrNull->isChecked(),
        .WaterReachMetres = mWaterReachOrNull->value(),
        .ShouldRestoreRemoved = mRestoreRemovedOrNull->isChecked(),
    };
    if (shouldUseRecorded == true)
    {
        request =
        {
            .Terrain = ToQString(recorded.Terrain.GetView()),
            .Recipe = ToQString(recorded.Recipe.GetView()),
            .ShouldIncludeWater = recorded.ShouldIncludeWater,
            .WaterReachMetres = recorded.WaterReachMetres,
        };
    }
    ambience::AmbienceZones zones;
    QStringList summary;
    QString error;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const bool isGenerated =
        TryGenerateWorldAmbienceZones(mWorld, mProjectRoot, request, mZones, zones, summary, error);
    QApplication::restoreOverrideCursor();
    if (isGenerated == false)
    {
        mStatusOrNull->setText(error);
        return false;
    }
    const usize selected =
        static_cast<usize>(math::Max(mZoneListOrNull->indexOfTopLevelItem(mZoneListOrNull->currentItem()), 0));
    mZones = Move(zones);
    mRestoreRemovedOrNull->setChecked(false);
    mStatusOrNull->setText(summary.join(QStringLiteral(" · ")));
    showZones(selected);
    return true;
}

void WorldAmbienceZonesDialog::addShelter()
{
    if (mZones.Zones.GetSize() >= ambience::MAX_AMBIENCE_ZONES)
    {
        mStatusOrNull->setText(
            QStringLiteral("A World has at most %1 ambience zones. Remove one before adding a shelter.")
                .arg(ambience::MAX_AMBIENCE_ZONES));
        return;
    }
    if (mZones.Zones.TryAdd(content::procedural::MakeAmbienceShelter(mShelterCentreWorld - SHELTER_HALF_SIZE_METRES,
                                                                     mShelterCentreWorld + SHELTER_HALF_SIZE_METRES,
                                                                     mZones)) == false)
    {
        mStatusOrNull->setText(
            QStringLiteral("Not enough memory for another zone. Close other documents and try again."));
        return;
    }
    mStatusOrNull->setText(QStringLiteral("Shelter added. Set its box to the room, and bind a cue for a room tone."));
    showZones(mZones.Zones.GetSize() - 1);
}

void WorldAmbienceZonesDialog::removeZone()
{
    const ambience::AmbienceZone* zoneOrNull = getSelectedZone();
    if (zoneOrNull == nullptr)
    {
        return;
    }
    const usize index = static_cast<usize>(zoneOrNull - mZones.Zones.GetData());
    const bool isGenerated = zoneOrNull->Origin != ambience::AmbienceZoneOrigin::Author;
    const QString name = ToQString(zoneOrNull->Name.GetView());
    if (isGenerated == true && mZones.Generation.Removed.TryAdd(zoneOrNull->Id) == false)
    {
        mStatusOrNull->setText(
            QStringLiteral("Not enough memory to remove the zone. Close other documents and try again."));
        return;
    }
    mZones.Zones.RemoveAt(index);
    mStatusOrNull->setText(
        isGenerated == true ? QStringLiteral("“%1” removed. Generate leaves it out until you choose Bring back zones I "
                                             "removed.")
                                  .arg(name)
                            : QStringLiteral("“%1” removed. Cancel keeps it in the World.").arg(name));
    showZones(index == 0 ? 0 : index - 1);
}

void WorldAmbienceZonesDialog::useGenerated()
{
    ambience::AmbienceZone* zoneOrNull = getSelectedZone();
    if (zoneOrNull == nullptr)
    {
        return;
    }
    const uint32 overrides = zoneOrNull->Overrides;
    zoneOrNull->Overrides = 0;
    // A failed generation leaves the zones in place, so the author's changes stay theirs.
    if (generate(true) == false)
    {
        zoneOrNull->Overrides = overrides;
    }
}

void WorldAmbienceZonesDialog::applyFields()
{
    ambience::AmbienceZone* zoneOrNull = getSelectedZone();
    if (zoneOrNull == nullptr)
    {
        return;
    }
    mFieldsOrNull->ApplyTo(*zoneOrNull);
    QTreeWidgetItem* item = mZoneListOrNull->currentItem();
    item->setText(0, ToQString(zoneOrNull->Name.GetView()));
    item->setText(1, describeZone(*zoneOrNull));
    item->setText(2, QString::number(zoneOrNull->Priority));
    mRouteOrNull->SetZones(mZones);
    showProblems();
}

QString WorldAmbienceZonesDialog::describeZone(const ambience::AmbienceZone& zone) const
{
    if (zone.IsEnabled == false)
    {
        return QStringLiteral("Off");
    }
    if (zone.IsSilence == true)
    {
        return QStringLiteral("Silence");
    }
    return zone.Cue.Length == 0 ? QStringLiteral("No cue yet") : QString::fromUtf8(zone.Cue.View());
}

ambience::AmbienceZone* WorldAmbienceZonesDialog::getSelectedZone()
{
    const int32 index = mZoneListOrNull->indexOfTopLevelItem(mZoneListOrNull->currentItem());
    return index >= 0 && static_cast<usize>(index) < mZones.Zones.GetSize() ? &mZones.Zones[static_cast<usize>(index)]
                                                                            : nullptr;
}

void WorldAmbienceZonesDialog::showZones(usize selected)
{
    {
        const QSignalBlocker blocker(mZoneListOrNull);
        mZoneListOrNull->clear();
        for (const ambience::AmbienceZone& zone : mZones.Zones)
        {
            new QTreeWidgetItem(
                mZoneListOrNull,
                QStringList{ToQString(zone.Name.GetView()), describeZone(zone), QString::number(zone.Priority)});
        }
        const usize count = mZones.Zones.GetSize();
        if (count > 0)
        {
            mZoneListOrNull->setCurrentItem(
                mZoneListOrNull->topLevelItem(static_cast<int32>(math::Min(selected, count - 1))));
        }
    }
    mFieldsOrNull->ShowZone(getSelectedZone());
    mRemoveOrNull->setEnabled(getSelectedZone() != nullptr);
    mRouteOrNull->SetZones(mZones);
    if (mRouteOrNull->GetRoute().trimmed().isEmpty() == true)
    {
        mRouteOrNull->SetRoute(MakeAmbienceRoute(mZones));
    }
    showProblems();
}

void WorldAmbienceZonesDialog::showProblems()
{
    mProblemsOrNull->clear();
    const auto addProblem = [this](usize index, const QString& text) {
        QListWidgetItem* item = new QListWidgetItem(text, mProblemsOrNull);
        item->setData(ZONE_ROLE, static_cast<int32>(index));
    };
    ambience::AmbienceDiagnostic diagnostic;
    if (ambience::ValidateAmbienceZones(mZones, diagnostic) == ambience::AmbienceStatus::Invalid)
    {
        addProblem(diagnostic.ZoneIndex, DescribeAmbienceProblem(mZones, diagnostic));
    }
    for (usize i = 0; i < mZones.Zones.GetSize(); ++i)
    {
        const ambience::AmbienceZone& zone = mZones.Zones[i];
        const QString name = ToQString(zone.Name.GetView());
        const QString cue = QString::fromUtf8(zone.Cue.View());
        if (zone.IsEnabled == false || zone.IsSilence == true)
        {
            continue;
        }
        if (cue.isEmpty() == true)
        {
            addProblem(i, QStringLiteral("“%1” has no cue yet, so Play leaves it out. Choose a cue.").arg(name));
        }
        else if (mMusicIds.contains(cue) == false)
        {
            addProblem(i,
                       QStringLiteral("“%1” plays %2, which is not in Audio content. Choose another cue or save it "
                                      "there.")
                           .arg(name, cue));
        }
        else if (cue == mLoopCue)
        {
            addProblem(i,
                       QStringLiteral("“%1” plays %2, which World Ambience already plays everywhere. Choose another "
                                      "cue.")
                           .arg(name, cue));
        }
    }
    mProblemsOrNull->setVisible(mProblemsOrNull->count() > 0);
}

void WorldAmbienceZonesDialog::SetShelterCentre(const math::Vector3d& centreWorld)
{
    mShelterCentreWorld = centreWorld;
}

void WorldAmbienceZonesDialog::SetRoute(const QString& route)
{
    if (route.isEmpty() == false)
    {
        mRouteOrNull->SetRoute(route);
    }
}

QString WorldAmbienceZonesDialog::GetRoute() const
{
    return mRouteOrNull->GetRoute();
}

bool WorldAmbienceZonesDialog::TryGetMember(QJsonObject& outMember, QString& outError) const
{
    if (mZones.Zones.IsEmpty() == true && mZones.Generation.IsPresent == false)
    {
        outMember = {};
        return true;
    }
    return TryWriteWorldAmbienceZones(mZones, ambience::AmbienceDocumentKind::Authored, outMember, outError);
}

const ambience::AmbienceZones& WorldAmbienceZonesDialog::GetZones() const noexcept
{
    return mZones;
}

void WorldAmbienceZonesDialog::ShowProblem(const QString& text)
{
    mStatusOrNull->setText(text);
}
} // namespace ludus::editor
