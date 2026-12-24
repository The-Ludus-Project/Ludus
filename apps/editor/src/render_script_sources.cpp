#include "internal/render_script_sources.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// Largest callback the project tools accept (render_graph_script_session.MAX_SOURCE_BYTES).
constexpr qsizetype MAX_CALLBACK_BYTES = qsizetype{128} * 1024;

/// Read a callback. False with a repair when it cannot be edited as text.
[[nodiscard]] bool ReadCallback(const QString& absolutePath, QByteArray& outBytes, QString& outError)
{
    QFile file(absolutePath);
    if (QFileInfo(absolutePath).isFile() == false || file.open(QIODevice::ReadOnly) == false)
    {
        outError = QStringLiteral("%1 is missing or unreadable. Restore it, or choose another source.")
                       .arg(QDir::toNativeSeparators(absolutePath));
        return false;
    }
    const QByteArray bytes = file.read(MAX_CALLBACK_BYTES + 1);
    if (bytes.size() > MAX_CALLBACK_BYTES || QString::fromUtf8(bytes).toUtf8() != bytes)
    {
        outError = QStringLiteral("%1 is not a UTF-8 callback of at most 128 KiB. Convert or split it.")
                       .arg(QDir::toNativeSeparators(absolutePath));
        return false;
    }
    outBytes = bytes;
    return true;
}
} // namespace

RenderScriptSources::RenderScriptSources(QObject* parentOrNull) : QObject(parentOrNull) {}

void RenderScriptSources::SetProject(const QString& root)
{
    Q_EMIT Closing();
    mRoot = root;
    mSources.clear();
}

QString RenderScriptSources::getAbsolutePath(const QString& path) const
{
    return QDir(mRoot).filePath(path);
}

ScriptCodeDocument*
RenderScriptSources::OpenOrNull(const QString& path, const QByteArray& stagedSource, QString& outError)
{
    if (ScriptCodeDocument* openOrNull = FindOrNull(path); openOrNull != nullptr)
    {
        if (stagedSource.isNull() == false && openOrNull->GetBaseline() != stagedSource)
        {
            openOrNull->SetBaseline(stagedSource);
        }
        return openOrNull;
    }
    QByteArray bytes = stagedSource;
    if (stagedSource.isNull() == true && ReadCallback(getAbsolutePath(path), bytes, outError) == false)
    {
        return nullptr;
    }
    Source source;
    source.Host = QSharedPointer<ScriptCodeDocument>::create();
    source.Host->SetBaseline(bytes);
    mSources.insert(path, source);
    return source.Host.get();
}

ScriptCodeDocument* RenderScriptSources::FindOrNull(const QString& path) const
{
    const QMap<QString, Source>::const_iterator found = mSources.constFind(path);
    return found == mSources.constEnd() ? nullptr : found.value().Host.get();
}

void RenderScriptSources::NotifyEdited(const QString& path)
{
    Q_EMIT Changed(path);
}

bool RenderScriptSources::IsDirty() const
{
    const QStringList paths = mSources.keys();
    for (const QString& path : paths)
    {
        if (IsDirty(path) == true && isDetached(path) == false)
        {
            return true;
        }
    }
    return false;
}

void RenderScriptSources::SetAttached(const QStringList& paths)
{
    mAttached = paths;
}

bool RenderScriptSources::isDetached(const QString& path) const
{
    return mAttached.contains(path) == false && QFileInfo::exists(getAbsolutePath(path)) == false;
}

bool RenderScriptSources::IsDirty(const QString& path) const
{
    const ScriptCodeDocument* hostOrNull = FindOrNull(path);
    return hostOrNull != nullptr && hostOrNull->IsDirty() == true;
}

bool RenderScriptSources::HasConflict(const QString& path) const
{
    return mSources.value(path).HasConflict;
}

QMap<QString, QString> RenderScriptSources::GetDrafts() const
{
    QMap<QString, QString> drafts;
    for (QMap<QString, Source>::const_iterator entry = mSources.constBegin(); entry != mSources.constEnd(); ++entry)
    {
        if (entry.value().Host->IsDirty() == true)
        {
            drafts.insert(entry.key(), QString::fromUtf8(entry.value().Host->GetDraft()));
        }
    }
    return drafts;
}

bool RenderScriptSources::Save(QString& outError)
{
    static_cast<void>(RefreshFromDisk());
    const QStringList paths = mSources.keys();
    for (const QString& path : paths)
    {
        if (IsDirty(path) == false || isDetached(path) == true)
        {
            continue;
        }
        if (HasConflict(path) == true)
        {
            outError = QStringLiteral("%1 changed on disk while you edited it. In Scripts, choose Keep My Version or "
                                      "Reload File, then save again.")
                           .arg(path);
            return false;
        }
        if (SaveOver(path, outError) == false)
        {
            return false;
        }
    }
    return true;
}

bool RenderScriptSources::SaveOver(const QString& path, QString& outError)
{
    ScriptCodeDocument* hostOrNull = FindOrNull(path);
    if (hostOrNull == nullptr)
    {
        return true;
    }
    QSaveFile file(getAbsolutePath(path));
    if (QFileInfo(getAbsolutePath(path)).isSymLink() == true || file.open(QIODevice::WriteOnly) == false ||
        file.write(hostOrNull->GetDraft()) != hostOrNull->GetDraft().size() || file.commit() == false)
    {
        outError = QStringLiteral("%1 could not be written. Check the folder's permissions, then save again. Your "
                                  "draft is kept.")
                       .arg(path);
        return false;
    }
    hostOrNull->MarkSaved();
    mSources[path].HasConflict = false;
    Q_EMIT Changed(path);
    return true;
}

bool RenderScriptSources::Reload(const QString& path, QString& outError)
{
    ScriptCodeDocument* hostOrNull = FindOrNull(path);
    QByteArray bytes;
    if (hostOrNull == nullptr || ReadCallback(getAbsolutePath(path), bytes, outError) == false)
    {
        return false;
    }
    hostOrNull->SetBaseline(bytes);
    mSources[path].HasConflict = false;
    Q_EMIT Changed(path);
    return true;
}

bool RenderScriptSources::RefreshFromDisk()
{
    QStringList changed;
    for (QMap<QString, Source>::iterator entry = mSources.begin(); entry != mSources.end(); ++entry)
    {
        QByteArray bytes;
        QString ignored;
        // A staged or removed file keeps its draft; the attachment reports a missing source.
        if (ReadCallback(getAbsolutePath(entry.key()), bytes, ignored) == false ||
            bytes == entry.value().Host->GetBaseline())
        {
            continue;
        }
        if (entry.value().Host->IsDirty() == false)
        {
            entry.value().Host->SetBaseline(bytes);
            changed.append(entry.key());
        }
        else if (entry.value().HasConflict == false)
        {
            entry.value().HasConflict = true;
            changed.append(entry.key());
        }
    }
    for (const QString& path : changed)
    {
        Q_EMIT Changed(path);
    }
    return changed.isEmpty() == false;
}

void RenderScriptSources::Discard()
{
    const QStringList paths = mSources.keys();
    for (const QString& path : paths)
    {
        if (IsDirty(path) == false)
        {
            continue;
        }
        const QByteArray baseline = FindOrNull(path)->GetBaseline();
        FindOrNull(path)->SetBaseline(baseline);
        mSources[path].HasConflict = false;
        Q_EMIT Changed(path);
    }
}
} // namespace ludus::editor
