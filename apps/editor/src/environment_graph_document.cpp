#include "internal/environment_graph_document.h"

#include "internal/biome_files.h"

#include <ludus/content/procedural/biome/biome_source.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>

namespace ludus::editor
{
namespace
{
using namespace content::procedural;
using foundation::Array;
using foundation::Move;
using foundation::uint8;
using foundation::usize;
constexpr qint64 SOURCE_LIMIT = static_cast<qint64>(MAX_BIOME_SOURCE_BYTES);
constexpr int MAX_NODE_OFFSET = 1000000;

QString GetLayoutPath(const QString& recipePath)
{
    return recipePath + QStringLiteral(".graph.json");
}

QString Describe(const BiomeDiagnostic& finding)
{
    return QStringLiteral("%1 %2  %3 %4")
        .arg(ToQString(finding.Biome.GetView()),
             ToQString(finding.Property.GetView()),
             ToQString(finding.Message.View()),
             ToQString(finding.Repair.Description.View()))
        .trimmed();
}

QString GetStorageError()
{
    return QStringLiteral(
        "The biome sources exceed available space. Check the library size and free memory, then retry.");
}
} // namespace

bool EnvironmentGraphDocument::Open(const QDir& root, const QString& recipePath)
{
    mError.clear();
    QStringList paths = ListProjectSources(root.path(), BIOME_DEFINITION_SUFFIX);
    if (paths.isEmpty() == true || paths.size() > static_cast<qsizetype>(MAX_BIOME_LIBRARY_DEFINITIONS))
    {
        mError = QStringLiteral("Found %1 definitions. Provide 1 to %2 project *.biome.json files.")
                     .arg(paths.size())
                     .arg(MAX_BIOME_LIBRARY_DEFINITIONS);
        return false;
    }
    paths.append(recipePath);
    Snapshot candidate;
    for (const QString& path : paths)
    {
        QByteArray bytes;
        if (TryReadFileBytes(path, SOURCE_LIMIT, bytes) == false)
        {
            mError = QStringLiteral("Check read access and the %1 byte limit for %2.").arg(SOURCE_LIMIT).arg(path);
            return false;
        }
        candidate.Sources.append(bytes);
    }
    const QString layout = GetLayoutPath(recipePath);
    QByteArray bytes;
    if (QFileInfo::exists(layout) == true)
    {
        if (TryReadFileBytes(layout, SOURCE_LIMIT, bytes) == false ||
            QJsonDocument::fromJson(bytes).isObject() == false)
        {
            mError = QStringLiteral("Cannot read graph layout. Repair or move aside %1 and reopen.").arg(layout);
            return false;
        }
        candidate.Layout = QJsonDocument::fromJson(bytes).object();
    }
    if (compile(candidate) == false)
    {
        return false;
    }
    mPaths = Move(paths);
    mLayoutBytes = Move(bytes);
    mSaved = candidate;
    mCurrent = Move(candidate);
    mHistory.Reset();
    return true;
}

bool EnvironmentGraphDocument::compile(const Snapshot& candidate)
{
    Array<BiomeDefinition> definitions;
    BiomeSourceReport report;
    for (qsizetype i = 0; i + 1 < candidate.Sources.size(); ++i)
    {
        BiomeDefinition definition;
        if (TryReadBiomeDefinitionSource(ToView(candidate.Sources[i]), definition, report) != BiomeStatus::Success)
        {
            mError = Describe(report.Failure);
            return false;
        }
        if (definitions.TryAdd(definition) == false)
        {
            mError = GetStorageError();
            return false;
        }
    }
    BiomeClassificationRecipe recipe;
    if (TryReadBiomeRecipeSource(ToView(candidate.Sources.last()), recipe, report) != BiomeStatus::Success)
    {
        mError = Describe(report.Failure);
        return false;
    }
    BiomeDiagnostics diagnostics;
    if (TryCreateBiomeClassifier(definitions.AsView(), recipe, mClassifier, diagnostics) != BiomeStatus::Success)
    {
        mError = diagnostics.Items.IsEmpty() == true ? GetStorageError() : Describe(diagnostics.Items[0]);
        return false;
    }
    mDefinitions = Move(definitions);
    mRecipe = Move(recipe);
    return true;
}

bool EnvironmentGraphDocument::commit(const Snapshot& candidate, const char* name)
{
    mError.clear();
    if (candidate == mCurrent)
    {
        return true;
    }
    DocumentHistory<Snapshot> history = mHistory;
    if (history.Commit(mCurrent, candidate, false, name) == false)
    {
        mError = QStringLiteral("History is full. Save and reopen the recipe.");
        return false;
    }
    if (candidate.Sources != mCurrent.Sources && compile(candidate) == false)
    {
        return false;
    }
    mHistory = Move(history);
    mCurrent = candidate;
    return true;
}

bool EnvironmentGraphDocument::SetRule(usize index, const BiomeDefinition& rule)
{
    Array<uint8> bytes;
    if (index >= mDefinitions.GetSize() || rule.Id.GetView() != mDefinitions[index].Id.GetView() ||
        TryWriteBiomeDefinitionSource(rule, bytes) != BiomeStatus::Success)
    {
        mError = GetStorageError();
        return false;
    }
    Snapshot candidate = mCurrent;
    candidate.Sources[static_cast<qsizetype>(index)] = ToByteArray(bytes);
    return commit(candidate, "Edit biome rule");
}

bool EnvironmentGraphDocument::SetRecipe(const BiomeClassificationRecipe& recipe)
{
    Array<uint8> bytes;
    if (TryWriteBiomeRecipeSource(recipe, bytes) != BiomeStatus::Success)
    {
        mError = GetStorageError();
        return false;
    }
    Snapshot candidate = mCurrent;
    candidate.Sources.last() = ToByteArray(bytes);
    return commit(candidate, "Edit classification recipe");
}

bool EnvironmentGraphDocument::restore(bool isUndo)
{
    mError.clear();
    Snapshot candidate = mCurrent;
    DocumentHistory<Snapshot> history = mHistory;
    if ((isUndo == true ? history.Undo(candidate) : history.Redo(candidate)) == false ||
        (candidate.Sources != mCurrent.Sources && compile(candidate) == false))
    {
        return false;
    }
    mHistory = Move(history);
    mCurrent = Move(candidate);
    return true;
}

bool EnvironmentGraphDocument::Undo()
{
    return restore(true);
}
bool EnvironmentGraphDocument::Redo()
{
    return restore(false);
}
bool EnvironmentGraphDocument::CanUndo() const
{
    return mHistory.CanUndo();
}
bool EnvironmentGraphDocument::CanRedo() const
{
    return mHistory.CanRedo();
}
bool EnvironmentGraphDocument::IsModified() const
{
    return mCurrent != mSaved;
}
QString EnvironmentGraphDocument::GetError() const
{
    return mError;
}
const BiomeClassificationRecipe& EnvironmentGraphDocument::GetRecipe() const
{
    return mRecipe;
}
const BiomeClassifier& EnvironmentGraphDocument::GetClassifier() const
{
    return mClassifier;
}
foundation::BorrowedView<const BiomeDefinition> EnvironmentGraphDocument::GetDefinitions() const
{
    return mDefinitions.AsView();
}

QPoint EnvironmentGraphDocument::GetPosition(const QString& node, QPoint fallback) const
{
    const QJsonObject data = mCurrent.Layout.value(node).toObject();
    const int x = data.value(QStringLiteral("x")).toInt(fallback.x());
    const int y = data.value(QStringLiteral("y")).toInt(fallback.y());
    return x >= 0 && y >= 0 && x <= MAX_NODE_OFFSET && y <= MAX_NODE_OFFSET ? QPoint(x, y) : fallback;
}

bool EnvironmentGraphDocument::setLayout(const QString& node, const QJsonObject& data)
{
    Snapshot candidate = mCurrent;
    candidate.Layout.insert(node, data);
    return commit(candidate, "Edit recipe layout");
}

bool EnvironmentGraphDocument::MoveNode(const QString& node, QPoint position)
{
    QJsonObject data = mCurrent.Layout.value(node).toObject();
    data.insert(QStringLiteral("x"), position.x());
    data.insert(QStringLiteral("y"), position.y());
    return setLayout(node, data);
}

bool EnvironmentGraphDocument::IsWeightExposed(const QString& node) const
{
    return mCurrent.Layout.value(node).toObject().value(QStringLiteral("weight")).toBool();
}

bool EnvironmentGraphDocument::ExposeWeight(const QString& node, bool isExposed)
{
    QJsonObject data = mCurrent.Layout.value(node).toObject();
    data.insert(QStringLiteral("weight"), isExposed);
    return setLayout(node, data);
}

bool EnvironmentGraphDocument::Save()
{
    mError.clear();
    if (mPaths.isEmpty() == true)
    {
        mError = QStringLiteral("Open a project recipe before saving.");
        return false;
    }
    // Check the whole dependency set before the first write. Never reformat a source for a layout change.
    for (qsizetype i = 0; i < mPaths.size(); ++i)
    {
        QByteArray disk;
        if (TryReadFileBytes(mPaths[i], SOURCE_LIMIT, disk) == false || disk != mSaved.Sources[i])
        {
            mError = QStringLiteral("%1 changed on disk. Reopen and reapply your changes.").arg(mPaths[i]);
            return false;
        }
    }
    const QString layout = GetLayoutPath(mPaths.last());
    const bool hasLayoutEdit = mCurrent.Layout != mSaved.Layout;
    const QByteArray bytes = QJsonDocument(mCurrent.Layout).toJson();
    QByteArray disk;
    if (hasLayoutEdit == true &&
        (bytes.size() > SOURCE_LIMIT ||
         (mLayoutBytes.isNull() == true
              ? QFileInfo::exists(layout)
              : (TryReadFileBytes(layout, SOURCE_LIMIT, disk) == false || disk != mLayoutBytes))))
    {
        mError = QStringLiteral("Check the size and external changes to %1, then reopen.").arg(layout);
        return false;
    }
    QList<qsizetype> written;
    for (qsizetype i = 0; i < mPaths.size(); ++i)
    {
        if (mCurrent.Sources[i] == mSaved.Sources[i])
        {
            continue;
        }
        if (TrySaveSource(mPaths[i], mSaved.Sources[i], mCurrent.Sources[i], mError) == false)
        {
            break;
        }
        written.append(i);
    }
    if (mError.isEmpty() == true && hasLayoutEdit == true)
    {
        if (mLayoutBytes.isNull() == true)
        {
            QFile file(layout);
            if (file.open(QIODevice::WriteOnly | QIODevice::NewOnly) == false)
            {
                mError = QStringLiteral("Check write access to %1 and retry.").arg(layout);
            }
            else if (file.write(bytes) != bytes.size() || file.flush() == false)
            {
                file.remove();
                mError = QStringLiteral("Free space for %1 and retry.").arg(layout);
            }
        }
        else
        {
            static_cast<void>(TrySaveSource(layout, mLayoutBytes, bytes, mError));
        }
    }
    if (mError.isEmpty() == false)
    {
        for (qsizetype i : written)
        {
            QString error;
            if (TrySaveSource(mPaths[i], mCurrent.Sources[i], mSaved.Sources[i], error) == false)
            {
                mError += QStringLiteral(" Could not restore %1. %2").arg(mPaths[i], error);
            }
        }
        return false;
    }
    if (hasLayoutEdit == true)
    {
        mLayoutBytes = bytes;
    }
    mSaved = mCurrent;
    return true;
}
} // namespace ludus::editor
