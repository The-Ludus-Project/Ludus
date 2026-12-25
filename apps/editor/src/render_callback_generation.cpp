#include "internal/render_callback_generation.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>

namespace ludus::editor
{
namespace callbacks = runtime::render_callbacks;
using foundation::BorrowedView;
using foundation::int32;
using foundation::uint8;
using foundation::usize;

namespace
{
constexpr qint64 MAX_MANIFEST_BYTES = qint64{4} * 1024 * 1024;
constexpr int MANIFEST_SCHEMA = 1;
constexpr int MANIFEST_FORMAT = 1;

[[nodiscard]] QString GetProgramPath(const QString& directory, const QString& name)
{
#if defined(Q_OS_WIN)
    return QDir(directory).filePath(name + QStringLiteral(".exe"));
#else
    return QDir(directory).filePath(name);
#endif
}
} // namespace

foundation::core::UniquePtr<RenderCallbackGeneration> RenderCallbackGeneration::Load(const QString& directory,
                                                                                     QString& outError)
{
    QFile file(QDir(directory).filePath(QStringLiteral("manifest.json")));
    if (file.open(QIODevice::ReadOnly) == false || file.size() > MAX_MANIFEST_BYTES)
    {
        outError = QStringLiteral("The built callbacks are missing. Choose Build & Apply again.");
        return {};
    }
    const QJsonObject document = QJsonDocument::fromJson(file.readAll()).object();
    if (document.value(QStringLiteral("schema")).toInt() != MANIFEST_SCHEMA ||
        document.value(QStringLiteral("format")).toInt() != MANIFEST_FORMAT)
    {
        outError = QStringLiteral("The project's SDK builds callbacks for another Editor version. Choose Project > Set "
                                  "Up Project and select this Editor's engine.");
        return {};
    }
    RenderCallbackGeneration* created = new RenderCallbackGeneration;
    foundation::core::UniquePtr<RenderCallbackGeneration> generation(created);
    generation->mDirectory = directory;
    if (generation->read(document) == false)
    {
        outError = QStringLiteral("The built callback manifest is malformed. Choose Build & Apply again.");
        return {};
    }
    return generation;
}

bool RenderCallbackGeneration::read(const QJsonObject& document)
{
    mDigest = document.value(QStringLiteral("digest")).toString().toLatin1();
    if (static_cast<usize>(mDigest.size()) != callbacks::DIGEST_BYTES || mTables.Read(document) == false)
    {
        return false;
    }
    for (const QJsonValueConstRef value : document.value(QStringLiteral("slots")).toArray())
    {
        const QJsonObject row = value.toObject();
        mVariables.append(
        {
            .Id = row.value(QStringLiteral("id")).toString(),
            .Owner = row.value(QStringLiteral("owner")).toString(),
            .Scope = row.value(QStringLiteral("scope")).toString(),
            .Line = row.value(QStringLiteral("line")).toInt(),
        });
    }
    for (const QJsonValueConstRef value : document.value(QStringLiteral("operations")).toArray())
    {
        const QJsonObject row = value.toObject();
        mOperations.append(
        {
            .Id = row.value(QStringLiteral("id")).toString(),
            .Source = row.value(QStringLiteral("source")).toString(),
            .Line = row.value(QStringLiteral("line")).toInt(1),
            .IsNative = row.value(QStringLiteral("native")).toBool(),
        });
    }
    for (const QJsonValueConstRef value : document.value(QStringLiteral("references")).toArray())
    {
        const QJsonObject row = value.toObject();
        mReferences.append(
        {
            .File = row.value(QStringLiteral("file")).toString(),
            .Line = row.value(QStringLiteral("line")).toInt(),
            .Id = row.value(QStringLiteral("id")).toString(),
            .IsOperation = row.value(QStringLiteral("kind")).toString() == QStringLiteral("operation"),
        });
    }
    return true;
}

callbacks::SessionPlan RenderCallbackGeneration::GetPlan() const noexcept
{
    return mTables.GetPlan();
}

int32 RenderCallbackGeneration::FindVariable(const QString& id) const
{
    for (qsizetype index = 0; index < mVariables.size(); ++index)
    {
        if (mVariables.at(index).Id == id)
        {
            return static_cast<int32>(index);
        }
    }
    return -1;
}

int32 RenderCallbackGeneration::FindOperation(const QString& id) const
{
    for (qsizetype index = 0; index < mOperations.size(); ++index)
    {
        if (mOperations.at(index).Id == id)
        {
            return static_cast<int32>(index);
        }
    }
    return -1;
}

const RenderCallbackReference* RenderCallbackGeneration::FindReferenceOrNull(const QString& file, int32 line) const
{
    const RenderCallbackReference* bestOrNull = nullptr;
    for (const RenderCallbackReference& reference : mReferences)
    {
        if (reference.File == file && reference.Line <= line &&
            (bestOrNull == nullptr || reference.Line > bestOrNull->Line))
        {
            bestOrNull = &reference;
        }
    }
    return bestOrNull;
}

QString RenderCallbackGeneration::DescribeValue(int32 variable, BorrowedView<const uint8> value) const
{
    return mTables.DescribeValue(variable, value);
}

QString RenderCallbackGeneration::GetWorkerPath() const
{
    return GetProgramPath(mDirectory, QStringLiteral("worker"));
}

QString RenderCallbackGeneration::GetReplayPath() const
{
    return GetProgramPath(mDirectory, QStringLiteral("replay"));
}
} // namespace ludus::editor
