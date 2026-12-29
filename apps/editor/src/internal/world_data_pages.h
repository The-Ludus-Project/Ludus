#pragma once

// Tabs of the World Data window (WD6). A page shows one part of the candidate and proposes complete replacements; the
// window owns the candidate, its history and every publication.

#include "internal/world_data_declaration.h"
#include "internal/world_data_host.h"
#include "internal/world_data_mapping.h"
#include "internal/world_data_preview.h"

#include <ludus/foundation/base/types.h>
#include <ludus/runtime/world_data/elements.hpp>

#include <QList>
#include <QString>
#include <QTreeWidget>
#include <QWidget>

#include <functional>

QT_BEGIN_NAMESPACE
class QCheckBox;
class QComboBox;
class QDropEvent;
class QLabel;
class QLineEdit;
class QMimeData;
class QPushButton;
class QSpinBox;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Unapplied declaration and the graph input it will use.
struct WorldDataCandidate final
{
    WorldDataEntry Entry;
    WorldDataInput Input;

    [[nodiscard]] bool operator==(const WorldDataCandidate&) const = default;
};

/// What every page renders from. Members are borrowed for the call.
struct WorldDataView final
{
    const WorldDataCandidate& Candidate;
    const WorldDataWorld* WorldOrNull;
    const WorldDataLayout& Layout;
    const QList<WorldDataSourceField>& Sources;
    const QList<WorldDataIssue>& Issues;
    const WorldDataPreview& Preview;
    const QList<WorldDataProvider>& Providers;
    /// Selected operation, or null for Read Component and for a disconnected provider.
    const runtime::world_data::WorldElementOperation* OperationOrNull;
};

/// The window behind the pages.
class WorldDataPageOwner
{
public:
    /// Make the candidate the next undoable step. An equal candidate changes nothing.
    /// @param name History name with static storage duration.
    virtual void CommitCandidate(const WorldDataCandidate& candidate, const char* name) = 0;
    [[nodiscard]] virtual const WorldDataCandidate& GetCandidate() const = 0;
    /// Select entities in the World and say what happened in this window.
    virtual void LocateEntities(const QStringList& entities) = 0;
    [[nodiscard]] virtual WorldDataHost& GetHost() = 0;

protected:
    ~WorldDataPageOwner() = default;
};

/// Which entities match, with their live members.
class WorldDataSelectionPage final : public QWidget
{
public:
    explicit WorldDataSelectionPage(WorldDataPageOwner& inoutOwner);
    void Render(const WorldDataView& view);

private:
    void commit(const char* name);

    WorldDataPageOwner& mOwner;
    QComboBox* mSource;
    QComboBox* mComponent;
    QComboBox* mTag;
    QComboBox* mKind;
    QComboBox* mEnabled;
    QCheckBox* mExactlyOne;
    QSpinBox* mCapacity;
    QPushButton* mUseSelection;
    QPushButton* mLocate;
    QPushButton* mHighlight;
    QLabel* mSummary;
    QTreeWidget* mMembers;
};

/// How a source becomes records. Operations come from the connected providers.
class WorldDataExtractionPage final : public QWidget
{
public:
    explicit WorldDataExtractionPage(WorldDataPageOwner& inoutOwner);
    void Render(const WorldDataView& view);

private:
    void commit(const char* name);
    void chooseOperation();
    void addPredicate();
    void removePredicate();

    WorldDataPageOwner& mOwner;
    QComboBox* mOperation;
    QLabel* mCapability;
    QComboBox* mSpace;
    QComboBox* mCoverage;
    QCheckBox* mExactlyOne;
    QSpinBox* mMaxElements;
    QWidget* mElementControls;
    QTreeWidget* mPredicates;
    QComboBox* mPredicateField;
    QComboBox* mPredicateComparison;
    QLineEdit* mPredicateValue;
    QPushButton* mAddPredicate;
    QPushButton* mRemovePredicate;
    QLabel* mCounts;
};

/// Graph input, record struct, capacity and the reflected offsets.
class WorldDataLayoutPage final : public QWidget
{
public:
    explicit WorldDataLayoutPage(WorldDataPageOwner& inoutOwner);
    void Render(const WorldDataView& view, const WorldDataRenderState& render);

private:
    void commit(const char* name);
    void chooseInput();

    WorldDataPageOwner& mOwner;
    QComboBox* mInput;
    QComboBox* mType;
    QSpinBox* mCapacity;
    QPushButton* mOpenType;
    QPushButton* mRebuild;
    QLabel* mSummary;
    QTreeWidget* mFields;
};

/// Fields that accept a dragged source.
class WorldDataFieldTree final : public QTreeWidget
{
    Q_OBJECT
public:
    explicit WorldDataFieldTree(QWidget* parentOrNull = nullptr);
    /// Encode a source ID for a drag.
    [[nodiscard]] static QMimeData* MakeSourceData(const QString& source);

Q_SIGNALS:
    void SourceDropped(const QString& destination, const QString& source);

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    [[nodiscard]] QString findDestination(const QDropEvent& event) const;
};

/// Sources beside shader fields, automatic suggestions, constants and local repairs.
class WorldDataMappingPage final : public QWidget
{
public:
    explicit WorldDataMappingPage(WorldDataPageOwner& inoutOwner);
    void Render(const WorldDataView& view);
    /// Map a source to a field, as a drop or the menu does.
    void MapSource(const QString& destination, const QString& source);
    /// Select a field, for navigation from a problem.
    void SelectField(const QString& destination);

private:
    [[nodiscard]] QString getSelectedField() const;
    [[nodiscard]] QString getSelectedSource() const;
    void showFieldMenu(const QPoint& position);
    void enterConstant();
    void clearField();
    void reviewSuggestions();
    void repairField();
    void updateActions();
    void commitMapping(const QString& destination, const WorldDataMapping& mapping, const char* name);

    WorldDataPageOwner& mOwner;
    QTreeWidget* mSourceTree;
    WorldDataFieldTree* mFieldTree;
    QPushButton* mMap;
    QPushButton* mConstant;
    QPushButton* mClear;
    QPushButton* mAutoMap;
    QPushButton* mRepair;
    QLabel* mProblem;
    QList<WorldDataSourceField> mSources;
    QList<WorldDataIssue> mIssues;
    WorldDataLayout mLayout;
};

/// When the records are packed, and what they depend on.
class WorldDataSchedulingPage final : public QWidget
{
public:
    WorldDataSchedulingPage();
    void Render(const WorldDataView& view, const WorldDataRenderState& render);

private:
    QTreeWidget* mDependencies;
    QLabel* mSummary;
};

/// Run an action for Return in an item view. macOS views use that key for renaming, so they never report activation.
void ConnectWorldDataReturn(QWidget& inoutView, const std::function<void()>& action);
/// Ask before a repair changes authored data. Cancel is the default.
/// @param change Exactly what the repair changes.
/// @param action Text of the button that applies it.
[[nodiscard]] bool ConfirmWorldDataChange(QWidget& inoutParent, const QString& change, const QString& action);
} // namespace ludus::editor
