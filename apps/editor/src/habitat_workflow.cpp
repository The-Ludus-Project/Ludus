#include "internal/habitat_workflow.h"
#include "design_tokens.h"

#include "internal/biome_files.h"

#include <ludus/content/procedural/biome/biome_source.h>

#include <QButtonGroup>
#include <QComboBox>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineF>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QTextCursor>
#include <QToolButton>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
namespace procedural = content::procedural;
using foundation::float64;
using foundation::int32;
using foundation::usize;

constexpr int32 DIALOG_WIDTH = 1160;
constexpr int32 DIALOG_HEIGHT = 760;
constexpr int32 INSPECTION_HEIGHT = 140;
/// Gap around each result in the list, in pixels.
constexpr int32 REPORT_SPACING = design::SPACING_EXTRA_SMALL;
/// Most recipes one project scan loads; a project normally has a few.
constexpr qsizetype MAX_HABITAT_SOURCES = 64;
/// Distance in pixels within which a click on the map also selects a site.
constexpr float64 SITE_PICK_PIXELS = 10;

[[nodiscard]] QString GetFileName(const QString& path)
{
    return QFileInfo(path).fileName();
}

void ConfigureText(QLabel& inoutLabel, const QString& name)
{
    inoutLabel.setObjectName(name);
    inoutLabel.setWordWrap(true);
    inoutLabel.setTextFormat(Qt::PlainText);
    inoutLabel.setTextInteractionFlags(Qt::TextSelectableByMouse);
}

/// Buttons of a dialog take Enter by default, which would plan or save while the author types elsewhere.
void ConfigureButton(QPushButton& inoutButton, const QString& name)
{
    inoutButton.setObjectName(name);
    inoutButton.setAutoDefault(false);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the text, then its error.
[[nodiscard]] bool TryReadText(const QString& path, QString& outText, QString& outError)
{
    QByteArray bytes;
    if (TryReadFileBytes(path, static_cast<qint64>(procedural::MAX_BIOME_SOURCE_BYTES), bytes) == false)
    {
        outError = QStringLiteral("%1 cannot be read. Restore the file or choose another biome recipe.")
                       .arg(GetFileName(path));
        return false;
    }
    outText = QString::fromUtf8(bytes);
    return true;
}
} // namespace

HabitatWorkflow::HabitatWorkflow(QWidget* parentOrNull, const QString& projectRoot, HabitatTerrainSource terrains)
    : QDialog(parentOrNull), mProjectRoot(projectRoot), mTerrainSource(foundation::Move(terrains)),
      mRecipes(new QComboBox(this)), mNew(new QPushButton(QStringLiteral("New…"), this)),
      mTerrains(new QComboBox(this)), mBiomes(new QComboBox(this)),
      mPlan(new QPushButton(QStringLiteral("Plan"), this)), mSpecies(new QComboBox(this)),
      mTools(new QButtonGroup(this)), mMap(new HabitatMapView(this)), mInspection(new QPlainTextEdit(this)),
      mReport(new QListWidget(this)), mStale(new QLabel(this)),
      mKeep(new QPushButton(QStringLiteral("Keep site"), this)),
      mRemove(new QPushButton(QStringLiteral("Remove site"), this)), mEditor(new QPlainTextEdit(this)),
      mUndo(new QPushButton(QStringLiteral("Undo"), this)), mRedo(new QPushButton(QStringLiteral("Redo"), this)),
      mSave(new QPushButton(QStringLiteral("Save"), this)), mClose(new QPushButton(QStringLiteral("Close"), this)),
      mStatus(new QLabel(this))
{
    setWindowTitle(QStringLiteral("Wildlife Habitat"));
    setObjectName(QStringLiteral("habitatWorkflow"));
    resize(DIALOG_WIDTH, DIALOG_HEIGHT);
    buildLayout();
    connectControls();

    const QDir root(projectRoot);
    mBiomes->addItem(QStringLiteral("No biomes"), QString());
    for (const QString& path : ListProjectSources(projectRoot, procedural::BIOME_RECIPE_SUFFIX))
    {
        mBiomes->addItem(QDir::toNativeSeparators(root.relativeFilePath(path)), path);
    }
    const QStringList recipes = ListProjectSources(projectRoot, procedural::HABITAT_RECIPE_SUFFIX);
    for (qsizetype i = 0; i < recipes.size() && i < MAX_HABITAT_SOURCES; ++i)
    {
        static_cast<void>(addSource(recipes[i]));
    }
    refreshSourceList();
    refreshTerrains();
    updateSelection();
    if (mSources.isEmpty() == true)
    {
        setStatus(QStringLiteral("This project has no habitat recipe. Choose New to start one."));
    }
    else
    {
        static_cast<void>(SelectSource(mSources.front().Path));
        setStatus(QStringLiteral("Choose Plan to see the habitat on the selected terrain."));
    }
}

void HabitatWorkflow::buildLayout()
{
    mRecipes->setObjectName(QStringLiteral("habitatRecipe"));
    mTerrains->setObjectName(QStringLiteral("habitatTerrain"));
    mBiomes->setObjectName(QStringLiteral("habitatBiomes"));
    mBiomes->setToolTip(QStringLiteral("The biome recipe that species preferences refer to. Species without "
                                       "preferences need none."));
    mSpecies->setObjectName(QStringLiteral("habitatSpecies"));
    mMap->setObjectName(QStringLiteral("habitatMap"));
    mReport->setObjectName(QStringLiteral("habitatReport"));
    mReport->setWordWrap(true);
    mReport->setSpacing(REPORT_SPACING);
    mEditor->setObjectName(QStringLiteral("habitatSourceText"));
    mEditor->setLineWrapMode(QPlainTextEdit::NoWrap);
    ConfigureButton(*mNew, QStringLiteral("habitatNew"));
    ConfigureButton(*mPlan, QStringLiteral("habitatPlan"));
    ConfigureButton(*mKeep, QStringLiteral("habitatKeepSite"));
    ConfigureButton(*mRemove, QStringLiteral("habitatRemoveSite"));
    ConfigureButton(*mUndo, QStringLiteral("habitatUndo"));
    ConfigureButton(*mRedo, QStringLiteral("habitatRedo"));
    ConfigureButton(*mSave, QStringLiteral("habitatSave"));
    ConfigureButton(*mClose, QStringLiteral("habitatClose"));
    mInspection->setObjectName(QStringLiteral("habitatInspection"));
    mInspection->setReadOnly(true);
    // A fixed height keeps the map still under the pointer whatever the explanation holds.
    mInspection->setFixedHeight(INSPECTION_HEIGHT);
    ConfigureText(*mStale, QStringLiteral("habitatStale"));
    ConfigureText(*mStatus, QStringLiteral("habitatStatus"));
    mInspection->setPlainText(QStringLiteral("Click the map to explain a position."));
    mStale->hide();
    mKeep->setToolTip(QStringLiteral("Write the selected proposal into the recipe, so it stays when the terrain "
                                     "or the profile changes."));
    mRemove->setToolTip(QStringLiteral("Take the selected site out of the plan. A removed proposal is not offered "
                                       "again."));

    QVBoxLayout* layout = new QVBoxLayout(this);
    QFormLayout* inputs = new QFormLayout();
    QHBoxLayout* recipeRow = new QHBoxLayout();
    recipeRow->addWidget(mRecipes, 1);
    recipeRow->addWidget(mNew);
    inputs->addRow(QStringLiteral("Recipe"), recipeRow);
    QHBoxLayout* terrainRow = new QHBoxLayout();
    terrainRow->addWidget(mTerrains, 1);
    terrainRow->addWidget(new QLabel(QStringLiteral("Biomes"), this));
    terrainRow->addWidget(mBiomes, 1);
    terrainRow->addWidget(mPlan);
    inputs->addRow(QStringLiteral("Terrain"), terrainRow);
    layout->addLayout(inputs);

    QSplitter* splitter = new QSplitter(this);
    QWidget* mapSide = new QWidget(splitter);
    QVBoxLayout* mapLayout = new QVBoxLayout(mapSide);
    mapLayout->setContentsMargins(0, 0, 0, 0);
    QHBoxLayout* mapRow = new QHBoxLayout();
    mapRow->addWidget(new QLabel(QStringLiteral("Species"), mapSide));
    mapRow->addWidget(mSpecies, 1);
    const auto addTool = // ludus-style: inferred-type: closure
        [this,
         mapRow,
         // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the object name, then what the button shows.
         mapSide](HabitatMapTool tool, const QString& name, const QString& text, const QString& description) {
            QToolButton* button = new QToolButton(mapSide);
            button->setObjectName(name);
            button->setText(text);
            button->setToolTip(description);
            button->setCheckable(true);
            button->setChecked(tool == HabitatMapTool::Inspect);
            mTools->addButton(button, static_cast<int>(tool));
            mapRow->addWidget(button);
        };
    addTool(HabitatMapTool::Inspect,
            QStringLiteral("habitatInspect"),
            QStringLiteral("Inspect"),
            QStringLiteral("Explain the score at a position."));
    addTool(HabitatMapTool::Barrier,
            QStringLiteral("habitatBarrier"),
            QStringLiteral("Barrier"),
            QStringLiteral("Drag a line that no species can cross."));
    addTool(HabitatMapTool::NoSpawn,
            QStringLiteral("habitatNoSpawn"),
            QStringLiteral("No-spawn"),
            QStringLiteral("Drag a rectangle that holds no sites."));
    mapLayout->addLayout(mapRow);
    mapLayout->addWidget(mMap, 1);
    QLabel* legend = new QLabel(mapSide);
    ConfigureText(*legend, QStringLiteral("habitatLegend"));
    legend->setText(
        QStringLiteral("Green reaches a refuge, hatched orange is cut off, red is no-spawn, grey is unsuitable. "
                       "Squares are refuges, circles are feeding sites, and dotted routes are blocked."));
    mapLayout->addWidget(legend);
    mapLayout->addWidget(mInspection);

    QTabWidget* tabs = new QTabWidget(splitter);
    tabs->setObjectName(QStringLiteral("habitatTabs"));
    QWidget* results = new QWidget(tabs);
    QVBoxLayout* resultLayout = new QVBoxLayout(results);
    resultLayout->addWidget(mStale);
    resultLayout->addWidget(mReport, 1);
    QHBoxLayout* siteRow = new QHBoxLayout();
    siteRow->addStretch();
    siteRow->addWidget(mKeep);
    siteRow->addWidget(mRemove);
    resultLayout->addLayout(siteRow);
    tabs->addTab(results, QStringLiteral("Results"));
    tabs->addTab(mEditor, QStringLiteral("Recipe source"));
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 1);
    layout->addWidget(splitter, 1);
    layout->addWidget(mStatus);

    QHBoxLayout* commands = new QHBoxLayout();
    commands->addWidget(mUndo);
    commands->addWidget(mRedo);
    commands->addStretch();
    commands->addWidget(mSave);
    commands->addWidget(mClose);
    layout->addLayout(commands);
}

void HabitatWorkflow::connectControls()
{
    connect(mNew, &QPushButton::clicked, this, [this]() {
        QString path =
            QFileDialog::getSaveFileName(this,
                                         QStringLiteral("New habitat recipe"),
                                         QDir(mProjectRoot).filePath(QStringLiteral("wildlife.habitat.json")),
                                         QStringLiteral("Habitat recipes (*.habitat.json)"));
        if (path.isEmpty() == false)
        {
            CreateSource(path);
        }
    });
    connect(mRecipes, &QComboBox::activated, this, [this](int row) {
        if (row >= 0 && row < mSources.size())
        {
            static_cast<void>(SelectSource(mSources[row].Path));
        }
    });
    connect(mPlan, &QPushButton::clicked, this, [this]() { static_cast<void>(Plan()); });
    connect(mSpecies, &QComboBox::activated, this, [this]() {
        mSpeciesId = mSpecies->currentText();
        showPlan();
    });
    connect(mTools, &QButtonGroup::idClicked, this, [this](int tool) {
        mMap->SetTool(static_cast<HabitatMapTool>(tool));
    });
    connect(mMap, &HabitatMapView::Inspected, this, &HabitatWorkflow::inspect);
    connect(mMap,
            &HabitatMapView::BarrierDrawn,
            this,
            [this](const procedural::HabitatPoint& start, const procedural::HabitatPoint& end) {
                addShape(HabitatMapTool::Barrier, start, end);
            });
    connect(mMap,
            &HabitatMapView::NoSpawnDrawn,
            this,
            [this](const procedural::HabitatPoint& start, const procedural::HabitatPoint& end) {
                addShape(HabitatMapTool::NoSpawn, start, end);
            });
    connect(mReport, &QListWidget::currentRowChanged, this, &HabitatWorkflow::updateSelection);
    connect(mKeep, &QPushButton::clicked, this, [this]() { static_cast<void>(KeepSelectedSite()); });
    connect(mRemove, &QPushButton::clicked, this, [this]() { static_cast<void>(RemoveSelectedSite()); });
    connect(mEditor, &QPlainTextEdit::textChanged, this, [this]() {
        storeEditorText();
        refreshSourceList();
        showStaleness();
    });
    connect(mEditor, &QPlainTextEdit::undoAvailable, mUndo, &QPushButton::setEnabled);
    connect(mEditor, &QPlainTextEdit::redoAvailable, mRedo, &QPushButton::setEnabled);
    mUndo->setEnabled(false);
    mRedo->setEnabled(false);
    connect(mUndo, &QPushButton::clicked, this, [this]() { moveThroughHistory(false); });
    connect(mRedo, &QPushButton::clicked, this, [this]() { moveThroughHistory(true); });
    connect(mSave, &QPushButton::clicked, this, [this]() { static_cast<void>(SaveSelectedSource()); });
    connect(mClose, &QPushButton::clicked, this, &QDialog::close);
}

bool HabitatWorkflow::addSource(const QString& path)
{
    const QString absolute = QFileInfo(path).absoluteFilePath();
    QByteArray bytes;
    if (TryReadFileBytes(absolute, static_cast<qint64>(procedural::MAX_BIOME_SOURCE_BYTES), bytes) == false)
    {
        return false;
    }
    mSources.append({ .Path = absolute, .SavedBytes = bytes, .Text = QString::fromUtf8(bytes) });
    return true;
}

bool HabitatWorkflow::CreateSource(const QString& path)
{
    const QString suffix = ToQString(procedural::HABITAT_RECIPE_SUFFIX);
    const QString complete = path.endsWith(suffix) == true ? path : path + suffix;
    QFile file(complete);
    const QByteArray bytes = MakeStarterHabitatText().toUtf8();
    if (file.open(QIODevice::WriteOnly | QIODevice::NewOnly) == false || file.write(bytes) != bytes.size() ||
        file.flush() == false)
    {
        setStatus(QStringLiteral("%1 was not created: %2. Choose a new name in a writable folder.")
                      .arg(GetFileName(complete), file.errorString()));
        return false;
    }
    file.close();
    if (addSource(complete) == false)
    {
        setStatus(QStringLiteral("%1 was created but cannot be read back.").arg(GetFileName(complete)));
        return false;
    }
    refreshSourceList();
    static_cast<void>(SelectSource(mSources.back().Path));
    setStatus(QStringLiteral("Created %1 with one example species. Replace its values under Recipe source, then "
                             "choose Plan.")
                  .arg(GetFileName(complete)));
    return true;
}

bool HabitatWorkflow::SelectSource(const QString& path)
{
    const QString absolute = QFileInfo(path).absoluteFilePath();
    storeEditorText();
    for (qsizetype i = 0; i < mSources.size(); ++i)
    {
        if (mSources[i].Path != absolute)
        {
            continue;
        }
        if (mSelected != i)
        {
            mSelected = i;
            const QSignalBlocker blocker(mEditor);
            mEditor->setPlainText(mSources[i].Text);
            mUndo->setEnabled(false);
            mRedo->setEnabled(false);
            refreshSourceList();
            showStaleness();
        }
        return true;
    }
    return false;
}

void HabitatWorkflow::ReplaceSourceText(const QString& text)
{
    QTextCursor cursor(mEditor->document());
    cursor.beginEditBlock();
    cursor.select(QTextCursor::Document);
    cursor.insertText(text);
    cursor.endEditBlock();
    storeEditorText();
}

bool HabitatWorkflow::Plan()
{
    storeEditorText();
    refreshTerrains();
    if (mSelected < 0)
    {
        setStatus(QStringLiteral("There is no recipe to plan. Choose New to start one."));
        return false;
    }
    if (mTerrains->count() == 0)
    {
        setStatus(QStringLiteral("The open World has no terrain. Choose Add Terrain in the World, then choose Plan "
                                 "here."));
        return false;
    }
    QString error;
    HabitatBiomeInputs biomes;
    const QString biomeRecipe = mBiomes->currentData().toString();
    const bool hasBiomes = biomeRecipe.isEmpty() == false;
    if (hasBiomes == true)
    {
        bool isRead = TryReadText(biomeRecipe, biomes.Recipe, error);
        for (const QString& path : ListProjectSources(mProjectRoot, procedural::BIOME_DEFINITION_SUFFIX))
        {
            QString definition;
            isRead = isRead == true && TryReadText(path, definition, error) == true;
            biomes.Definitions.append(definition);
        }
        if (isRead == false)
        {
            setStatus(error);
            return false;
        }
    }
    const QString text = GetSourceText();
    HabitatPlanningResult candidate;
    if (mTerrainSource.TryBuildFields(mTerrains->currentData().toString(), candidate.Fields, error) == false ||
        TryPlanHabitat(text, hasBiomes == true ? &biomes : nullptr, candidate, error) == false)
    {
        setStatus(error);
        return false;
    }
    mMap->SetResult(nullptr, 0);
    mResult = foundation::Move(candidate);
    mHasResult = true;
    mPlannedText = text;
    showPlan();
    showStaleness();
    setStatus(QStringLiteral("Planned %1 on %2. Corridors are candidates on the planning grid; characters still need "
                             "their own collision checks.")
                  .arg(GetFileName(mSources[mSelected].Path), mTerrains->currentText()));
    return true;
}

void HabitatWorkflow::showPlan()
{
    const foundation::BorrowedView<const procedural::HabitatSpeciesSummary> species = mResult.Plan.GetSpecies();
    const QSignalBlocker speciesBlocker(mSpecies);
    mSpecies->clear();
    for (const procedural::HabitatSpeciesSummary& summary : species)
    {
        mSpecies->addItem(ToQString(summary.Id.GetView()));
    }
    mSpecies->setCurrentIndex(species.IsEmpty() == true ? -1 : qMax(0, mSpecies->findText(mSpeciesId)));
    const usize index = species.IsEmpty() == true ? 0 : static_cast<usize>(mSpecies->currentIndex());
    {
        const QSignalBlocker reportBlocker(mReport);
        mLines = DescribeHabitat(mResult, index);
        mReport->clear();
        for (const HabitatReportLine& line : mLines)
        {
            mReport->addItem(line.Text);
        }
        if (species.IsEmpty() == true)
        {
            mReport->addItem(QStringLiteral("The recipe lists no species, so there is nothing to plan."));
        }
    }
    mInspection->setPlainText(QStringLiteral("Click the map to explain a position."));
    mMap->SetResult(&mResult, index);
    updateSelection();
}

void HabitatWorkflow::showStaleness()
{
    const bool isStale = mHasResult == true && mPlannedText != GetSourceText();
    mStale->setText(QStringLiteral("The recipe changed since this plan. Choose Plan to update it."));
    mStale->setVisible(isStale);
}

void HabitatWorkflow::inspect(const procedural::HabitatPoint& positionMetres)
{
    if (mHasResult == false || mSpecies->currentIndex() < 0)
    {
        return;
    }
    const usize species = static_cast<usize>(mSpecies->currentIndex());
    float64 nearest = SITE_PICK_PIXELS;
    usize picked = procedural::HABITAT_NO_INDEX;
    for (usize i = 0; i < mResult.Plan.GetSites().GetSize(); ++i)
    {
        const procedural::HabitatSite& site = mResult.Plan.GetSites()[i];
        const float64 distance =
            QLineF(mMap->GetWidgetPosition(site.PositionMetres), mMap->GetWidgetPosition(positionMetres)).length();
        if (site.Species == species && distance <= nearest)
        {
            nearest = distance;
            picked = i;
        }
    }
    if (picked != procedural::HABITAT_NO_INDEX)
    {
        SelectResult(HabitatReportSubject::Site, picked);
    }
    mInspection->setPlainText(DescribeHabitatNode(mResult, species, positionMetres));
}

void HabitatWorkflow::SelectResult(HabitatReportSubject subject, usize index)
{
    for (qsizetype row = 0; row < mLines.size(); ++row)
    {
        if (mLines[row].Subject == subject && mLines[row].Index == index)
        {
            mReport->setCurrentRow(static_cast<int>(row));
            return;
        }
    }
}

void HabitatWorkflow::updateSelection()
{
    const int row = mReport->currentRow();
    const HabitatReportLine line = row >= 0 && row < mLines.size() ? mLines[row] : HabitatReportLine{};
    mMap->SetSelection(line.Subject == HabitatReportSubject::Site ? line.Index : procedural::HABITAT_NO_INDEX,
                       line.Subject == HabitatReportSubject::Corridor ? line.Index : procedural::HABITAT_NO_INDEX);
    const procedural::HabitatSite* siteOrNull = findSelectedSite();
    mKeep->setEnabled(siteOrNull != nullptr && siteOrNull->IsAuthored == false);
    mRemove->setEnabled(siteOrNull != nullptr);
}

const procedural::HabitatSite* HabitatWorkflow::findSelectedSite() const
{
    const int row = mReport->currentRow();
    return mHasResult == true && row >= 0 && row < mLines.size() && mLines[row].Subject == HabitatReportSubject::Site
               ? &mResult.Plan.GetSites()[mLines[row].Index]
               : nullptr;
}

bool HabitatWorkflow::tryBeginEdit(procedural::HabitatRecipe& outRecipe)
{
    if (mHasResult == false || mPlannedText != GetSourceText())
    {
        setStatus(QStringLiteral("The recipe changed since this plan, so the map no longer describes it. Choose Plan, "
                                 "then repeat the edit."));
        return false;
    }
    QString error;
    if (TryReadHabitatText(mPlannedText, outRecipe, error) == false)
    {
        setStatus(error);
        return false;
    }
    return true;
}

bool HabitatWorkflow::commitEdit(const procedural::HabitatRecipe& recipe, const QString& message)
{
    QString text;
    QString error;
    if (TryWriteHabitatText(recipe, text, error) == false)
    {
        setStatus(error);
        return false;
    }
    ReplaceSourceText(text);
    // The edit stays when planning fails: the status then names the cause, and Undo reverts it.
    if (Plan() == true)
    {
        setStatus(message);
    }
    return true;
}

bool HabitatWorkflow::KeepSelectedSite()
{
    const procedural::HabitatSite* siteOrNull = findSelectedSite();
    procedural::HabitatRecipe recipe;
    if (siteOrNull == nullptr || tryBeginEdit(recipe) == false)
    {
        return false;
    }
    if (TryKeepHabitatSite(mResult, mLines[mReport->currentRow()].Index, recipe) == false)
    {
        setStatus(QStringLiteral("The site is already in the recipe, or the recipe holds its maximum of %1 authored "
                                 "sites. Remove one and try again.")
                      .arg(procedural::MAX_HABITAT_AUTHORED_SITES));
        return false;
    }
    return commitEdit(recipe,
                      QStringLiteral("The site is now authored and stays where it is when the terrain changes. Undo "
                                     "returns it to a proposal; Save writes the recipe."));
}

bool HabitatWorkflow::RemoveSelectedSite()
{
    const procedural::HabitatSite* siteOrNull = findSelectedSite();
    procedural::HabitatRecipe recipe;
    if (siteOrNull == nullptr || tryBeginEdit(recipe) == false)
    {
        return false;
    }
    const bool wasAuthored = siteOrNull->IsAuthored;
    if (TryRemoveHabitatSite(mResult, mLines[mReport->currentRow()].Index, recipe) == false)
    {
        setStatus(QStringLiteral("The recipe already lists its maximum of %1 removed proposals. Delete entries of "
                                 "removed_sites that are no longer needed and try again.")
                      .arg(procedural::MAX_HABITAT_REMOVED_SITES));
        return false;
    }
    return commitEdit(
        recipe,
        wasAuthored == true
            ? QStringLiteral("The authored site was removed. Undo restores it; Save writes the recipe.")
            : QStringLiteral("The proposal was removed and will not return. Undo restores it; Save writes "
                             "the recipe."));
}

void HabitatWorkflow::addShape(HabitatMapTool shape,
                               const procedural::HabitatPoint& start,
                               const procedural::HabitatPoint& end)
{
    procedural::HabitatRecipe recipe;
    if (tryBeginEdit(recipe) == false)
    {
        return;
    }
    const bool isBarrier = shape == HabitatMapTool::Barrier;
    const bool isAdded =
        isBarrier == true ? TryAddHabitatBarrier(start, end, recipe) : TryAddHabitatNoSpawn(start, end, recipe);
    if (isAdded == false)
    {
        setStatus(
            isBarrier == true
                ? QStringLiteral("The barrier was not added. Drag between two different points; a recipe holds at "
                                 "most %1 barriers.")
                      .arg(procedural::MAX_HABITAT_BARRIERS)
                : QStringLiteral("The no-spawn region was not added. Drag a rectangle with an area; a recipe "
                                 "holds at most %1 regions.")
                      .arg(procedural::MAX_HABITAT_NO_SPAWN_REGIONS));
        return;
    }
    static_cast<void>(commitEdit(
        recipe,
        isBarrier == true
            ? QStringLiteral("Added a barrier for every species. The results show the corridors and areas it cuts off. "
                             "Undo removes it.")
            : QStringLiteral("Added a no-spawn region for every species. Undo removes it.")));
}

void HabitatWorkflow::moveThroughHistory(bool isRedo)
{
    const bool wasCurrent = mHasResult == true && mPlannedText == GetSourceText();
    if (isRedo == true)
    {
        mEditor->redo();
    }
    else
    {
        mEditor->undo();
    }
    // Map edits plan at once, so stepping over them does too. Text being typed waits for Plan.
    if (wasCurrent == true && Plan() == true)
    {
        setStatus(isRedo == true ? QStringLiteral("Restored the edit.") : QStringLiteral("Reverted the last edit."));
    }
}

bool HabitatWorkflow::SaveSelectedSource()
{
    storeEditorText();
    if (mSelected < 0)
    {
        setStatus(QStringLiteral("There is no recipe to save. Choose New to start one."));
        return false;
    }
    Source& source = mSources[mSelected];
    procedural::HabitatRecipe recipe;
    QString canonical;
    QString error;
    if (TryReadHabitatText(source.Text, recipe, error) == false ||
        TryWriteHabitatText(recipe, canonical, error) == false ||
        TrySaveSource(source.Path, source.SavedBytes, canonical.toUtf8(), error) == false)
    {
        setStatus(QStringLiteral("%1 was not saved. %2").arg(GetFileName(source.Path), error));
        return false;
    }
    source.SavedBytes = canonical.toUtf8();
    if (source.Text != canonical)
    {
        const bool wasCurrent = mPlannedText == source.Text;
        ReplaceSourceText(canonical);
        // Canonical form changes the layout only, so a current plan stays current.
        mPlannedText = wasCurrent == true ? canonical : mPlannedText;
    }
    refreshSourceList();
    showStaleness();
    setStatus(QStringLiteral("Saved %1.").arg(GetFileName(source.Path)));
    return true;
}

const HabitatPlanningResult* HabitatWorkflow::GetResult() const noexcept
{
    return mHasResult == true ? &mResult : nullptr;
}

QString HabitatWorkflow::GetSourceText() const
{
    return mEditor->toPlainText();
}

QString HabitatWorkflow::GetStatusText() const
{
    return mStatus->text();
}

void HabitatWorkflow::reject()
{
    storeEditorText();
    QStringList edited;
    for (const Source& source : mSources)
    {
        if (source.Text != QString::fromUtf8(source.SavedBytes))
        {
            edited.append(GetFileName(source.Path));
        }
    }
    if (edited.isEmpty() == false)
    {
        QMessageBox confirmation(this);
        confirmation.setObjectName(QStringLiteral("habitatDiscardConfirmation"));
        confirmation.setIcon(QMessageBox::Question);
        confirmation.setWindowTitle(QStringLiteral("Discard habitat edits?"));
        confirmation.setText(
            QStringLiteral("Closing discards the unsaved edits of %1. Cancel to go back and save them.")
                .arg(edited.join(QStringLiteral(", "))));
        QPushButton* discard = confirmation.addButton(QStringLiteral("Discard edits"), QMessageBox::DestructiveRole);
        confirmation.addButton(QMessageBox::Cancel);
        confirmation.setDefaultButton(QMessageBox::Cancel);
        confirmation.exec();
        if (confirmation.clickedButton() != discard)
        {
            return;
        }
    }
    QDialog::reject();
}

void HabitatWorkflow::changeEvent(QEvent* event)
{
    QDialog::changeEvent(event);
    // The World may have gained or lost a terrain while another window was in front.
    if (event->type() == QEvent::ActivationChange && isActiveWindow() == true)
    {
        refreshTerrains();
    }
}

void HabitatWorkflow::refreshTerrains()
{
    const QString chosen = mTerrains->currentData().toString();
    const QSignalBlocker blocker(mTerrains);
    mTerrains->clear();
    for (const HabitatTerrainChoice& terrain : mTerrainSource.ListTerrains())
    {
        mTerrains->addItem(terrain.Name, terrain.Key);
    }
    mTerrains->setCurrentIndex(mTerrains->count() == 0 ? -1 : qMax(0, mTerrains->findData(chosen)));
}

void HabitatWorkflow::refreshSourceList()
{
    const QSignalBlocker blocker(mRecipes);
    const QDir root(mProjectRoot);
    mRecipes->clear();
    for (const Source& source : mSources)
    {
        const bool isEdited = source.Text != QString::fromUtf8(source.SavedBytes);
        mRecipes->addItem(QDir::toNativeSeparators(root.relativeFilePath(source.Path)) +
                          (isEdited == true ? QStringLiteral(" *") : QString()));
    }
    mRecipes->setCurrentIndex(static_cast<int>(mSelected));
    mEditor->setEnabled(mSelected >= 0);
}

void HabitatWorkflow::storeEditorText()
{
    if (mSelected >= 0 && mSelected < mSources.size())
    {
        mSources[mSelected].Text = mEditor->toPlainText();
    }
}

void HabitatWorkflow::setStatus(const QString& text)
{
    mStatus->setText(text);
}

void OpenHabitatWorkflow(QWidget& inoutParent, const QString& projectRoot, HabitatTerrainSource terrains)
{
    HabitatWorkflow* workflow = new HabitatWorkflow(&inoutParent, projectRoot, foundation::Move(terrains));
    workflow->setAttribute(Qt::WA_DeleteOnClose);
    workflow->show();
}
} // namespace ludus::editor
