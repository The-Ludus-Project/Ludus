#include "internal/project_store.h"

#include "internal/document_save.h"
#include "internal/project_descriptor_reader.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QSaveFile>
#include <QStringList>

namespace ludus::editor
{
namespace
{
/// How long a save waits for another editor's project lock before reporting Busy.
constexpr int PROJECT_LOCK_WAIT_MILLISECONDS = 250;

// A validation failure carries a code and a field-specific message. Returned by
// value so no exception path is involved.
ParseOutcome Fail(ResultCode code, const QString& message)
{
    ParseOutcome outcome;
    outcome.Code = code;
    outcome.Message = message;
    return outcome;
}

} // namespace

QString Sha256Hex(const QByteArray& bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

const QStringList& GetNativeProjectPresets()
{
    static const QStringList presets = QString::fromLatin1(GetNativeProjectProfileNames()).split(QLatin1Char(' '));
    return presets;
}

ParseOutcome ParseDescriptor(const QByteArray& bytes)
{
    ProjectDescriptorReader reader;
    const DescriptorReadResult result = reader.Read({bytes.constData(), static_cast<usize>(bytes.size())});
    if (result.Status != DescriptorReadStatus::Ok)
    {
        const QString field =
            QString::fromUtf8(result.Field.GetDataOrNull(), static_cast<qsizetype>(result.Field.GetSize()));
        const QString message = field.isEmpty() == true
                                    ? QString::fromLatin1(result.Message)
                                    : QStringLiteral("'%1': %2").arg(field, QString::fromLatin1(result.Message));
        return Fail(result.Status == DescriptorReadStatus::UnsupportedVersion ? ResultCode::UnsupportedVersion
                                                                              : ResultCode::InvalidProject,
                    message);
    }
    const ProjectDescriptorFields& fields = reader.GetFields();
    const auto copyText = [](foundation::BorrowedView<const char> text) {
        return QString::fromUtf8(text.GetDataOrNull(), static_cast<qsizetype>(text.GetSize()));
    };
    const auto copyList = [&copyText](foundation::parsing::JsonValue list) {
        QStringList values;
        for (usize index = 0; index < list.Count(); ++index)
        {
            std::string_view value;
            if (list.At(index).String(value) == true)
            {
                values.append(copyText({value.data(), value.size()}));
            }
        }
        return values;
    };
    ProjectDescriptor descriptor;
    descriptor.Version = fields.Version;
    descriptor.ProviderKind = fields.IsCmake == true ? Provider::Cmake : Provider::Ludus;
    descriptor.Name = copyText(fields.Name);
    descriptor.SourceDir = copyText(fields.SourceDirectory);
    descriptor.Preset = copyText(fields.Preset);
    descriptor.Target = copyText(fields.Target);
    descriptor.RunCwd = copyText(fields.WorkingDirectory);
    descriptor.RunArgs = copyList(fields.Arguments);
    descriptor.HasEngine = fields.EngineVersion.IsEmpty() == false;
    descriptor.Engine.Version = copyText(fields.EngineVersion);
    descriptor.Engine.Components = copyList(fields.Components);
    descriptor.Engine.Features = copyList(fields.Features);
    descriptor.HasTemplate = fields.TemplateVersion != 0;
    descriptor.Template.Id = copyText(fields.TemplateId);
    descriptor.Template.Version = fields.TemplateVersion;
    ParseOutcome outcome;
    outcome.Code = ResultCode::Ok;
    outcome.Descriptor = descriptor;
    return outcome;
}

QByteArray SerializeDescriptor(const ProjectDescriptor& descriptor)
{
    // Build the object in a stable, documented order. QJsonObject sorts keys
    // alphabetically on output, which is deterministic; to control order and
    // indentation precisely we emit the text ourselves.
    const auto escape = [](const QString& value) -> QString {
        QString out;
        out.reserve(value.size() + 2);
        for (const QChar c : value)
        {
            const ushort u = c.unicode();
            switch (u)
            {
                case u'"':
                    out += QStringLiteral("\\\"");
                    break;
                case u'\\':
                    out += QStringLiteral("\\\\");
                    break;
                case u'\b':
                    out += QStringLiteral("\\b");
                    break;
                case u'\f':
                    out += QStringLiteral("\\f");
                    break;
                case u'\n':
                    out += QStringLiteral("\\n");
                    break;
                case u'\r':
                    out += QStringLiteral("\\r");
                    break;
                case u'\t':
                    out += QStringLiteral("\\t");
                    break;
                default:
                    if (u < 0x20)
                    {
                        out += QStringLiteral("\\u%1").arg(u, 4, 16, QLatin1Char('0'));
                    }
                    else
                    {
                        out += c;
                    }
            }
        }
        return out;
    };

    const QString provider =
        descriptor.ProviderKind == Provider::Ludus ? QStringLiteral("ludus") : QStringLiteral("cmake");
    const foundation::uint32 version = descriptor.Version == 2 ? 2u : 1u;

    QString text;
    text += QStringLiteral("{\n");
    text += QStringLiteral("  \"version\": %1,\n").arg(version);
    text += QStringLiteral("  \"name\": \"%1\",\n").arg(escape(descriptor.Name));
    text += QStringLiteral("  \"provider\": \"%1\",\n").arg(provider);
    text += QStringLiteral("  \"source_dir\": \"%1\",\n").arg(escape(descriptor.SourceDir));
    text += QStringLiteral("  \"preset\": \"%1\",\n").arg(escape(descriptor.Preset));
    text += QStringLiteral("  \"target\": \"%1\",\n").arg(escape(descriptor.Target));
    text += QStringLiteral("  \"run\": {\n");
    text += QStringLiteral("    \"cwd\": \"%1\",\n").arg(escape(descriptor.RunCwd));
    if (descriptor.RunArgs.isEmpty())
    {
        text += QStringLiteral("    \"args\": []\n");
    }
    else
    {
        text += QStringLiteral("    \"args\": [\n");
        for (int i = 0; i < descriptor.RunArgs.size(); ++i)
        {
            const bool last = i + 1 == descriptor.RunArgs.size();
            text += QStringLiteral("      \"%1\"%2\n")
                        .arg(escape(descriptor.RunArgs.at(i)), last ? QString() : QStringLiteral(","));
        }
        text += QStringLiteral("    ]\n");
    }
    // Close run with a comma when a version-2 engine/template object follows.
    const bool hasTrailer = version == 2 && (descriptor.HasEngine || descriptor.HasTemplate);
    text += hasTrailer ? QStringLiteral("  },\n") : QStringLiteral("  }\n");

    const auto emitStringArray = [&](const QString& key, const QStringList& items, bool trailingComma) {
        if (items.isEmpty())
        {
            text += QStringLiteral("    \"%1\": []%2\n").arg(key, trailingComma ? QStringLiteral(",") : QString());
            return;
        }
        text += QStringLiteral("    \"%1\": [\n").arg(key);
        for (int i = 0; i < items.size(); ++i)
        {
            const bool last = i + 1 == items.size();
            text += QStringLiteral("      \"%1\"%2\n").arg(escape(items.at(i)), last ? QString() : QStringLiteral(","));
        }
        text += QStringLiteral("    ]%1\n").arg(trailingComma ? QStringLiteral(",") : QString());
    };

    if (version == 2 && descriptor.HasEngine)
    {
        text += QStringLiteral("  \"engine\": {\n");
        text += QStringLiteral("    \"version\": \"%1\",\n").arg(escape(descriptor.Engine.Version));
        emitStringArray(QStringLiteral("components"), descriptor.Engine.Components, /*trailingComma=*/true);
        emitStringArray(QStringLiteral("features"), descriptor.Engine.Features, /*trailingComma=*/false);
        text += descriptor.HasTemplate ? QStringLiteral("  },\n") : QStringLiteral("  }\n");
    }
    if (version == 2 && descriptor.HasTemplate)
    {
        text += QStringLiteral("  \"template\": {\n");
        text += QStringLiteral("    \"id\": \"%1\",\n").arg(escape(descriptor.Template.Id));
        text += QStringLiteral("    \"version\": %1\n").arg(descriptor.Template.Version);
        text += QStringLiteral("  }\n");
    }
    text += QStringLiteral("}\n");
    return text.toUtf8();
}

LoadOutcome ProjectStore::Load(const QString& descriptorPath) const
{
    LoadOutcome outcome;
    QFile file(descriptorPath);
    const QFileInfo info(descriptorPath);
    if (info.size() > static_cast<qint64>(limits::MAX_FILE_BYTES))
    {
        outcome.Parse = Fail(ResultCode::InvalidProject, QStringLiteral("descriptor exceeds the 64 KiB size limit"));
        return outcome;
    }
    if (file.open(QIODevice::ReadOnly) == false)
    {
        outcome.Parse =
            Fail(ResultCode::InvalidProject, QStringLiteral("cannot open descriptor: %1").arg(file.errorString()));
        return outcome;
    }
    outcome.Bytes = file.read(static_cast<qint64>(limits::MAX_FILE_BYTES) + 1);
    if (file.error() != QFileDevice::NoError)
    {
        outcome.Bytes.clear();
        outcome.Parse = Fail(ResultCode::InvalidProject,
                             QStringLiteral("Could not read the descriptor. Check read access and retry."));
        return outcome;
    }
    file.close();
    outcome.Digest = Sha256Hex(outcome.Bytes);
    outcome.Parse = ParseDescriptor(outcome.Bytes);
    return outcome;
}

namespace
{
bool WriteDescriptor(const QString& descriptorPath,
                     const QByteArray& bytes,
                     const ProjectStore::FaultHooks& hooks,
                     QString& outError)
{
    QSaveFile save(descriptorPath);
    // Direct-write fallback disabled: without the temporary-file replacement we
    // would lose atomic-replacement protection (design section 4).
    save.setDirectWriteFallback(false);
    if (save.open(QIODevice::WriteOnly) == false)
    {
        outError = QStringLiteral("cannot open descriptor for writing: %1").arg(save.errorString());
        return false;
    }

    // Honor a test-injected short write, otherwise write all bytes.
    QByteArray toWrite = bytes;
    if (static_cast<bool>(hooks.TruncateWriteTo) == true)
    {
        const foundation::isize truncate = hooks.TruncateWriteTo(bytes);
        if (truncate >= 0 && truncate < static_cast<foundation::isize>(bytes.size()))
        {
            toWrite = bytes.left(static_cast<int>(truncate));
        }
    }
    const qint64 written = save.write(toWrite);
    if (written != bytes.size())
    {
        // Short/failed write: abandon the temporary file; destination unchanged.
        save.cancelWriting();
        outError =
            QStringLiteral("short write while saving descriptor (%1 of %2 bytes)").arg(written).arg(bytes.size());
        return false;
    }

    if (static_cast<bool>(hooks.FailCommit) == true && hooks.FailCommit() == true)
    {
        save.cancelWriting();
        outError = QStringLiteral("commit failed while saving descriptor");
        return false;
    }

    if (save.commit() == false)
    {
        // Commit failure preserves the previous destination and the dirty draft.
        outError = QStringLiteral("commit failed while saving descriptor: %1").arg(save.errorString());
        return false;
    }

    return true;
}
} // namespace

SaveOutcome
ProjectStore::Save(const QString& descriptorPath, const ProjectDescriptor& draft, const QString& expectedDigest) const
{
    SaveOutcome outcome;

    // Validate the complete draft by serializing then reparsing: the only bytes
    // ever written are bytes that parse back to the same descriptor.
    const QByteArray bytes = SerializeDescriptor(draft);
    const ParseOutcome check = ParseDescriptor(bytes);
    if (check.Ok() == false || (check.Descriptor == draft) == false)
    {
        outcome.Code = ResultCode::InvalidProject;
        outcome.Message = check.Ok() ? QStringLiteral("draft failed round-trip validation") : check.Message;
        return outcome;
    }

    const QFileInfo info(descriptorPath);
    const QDir settingsDir = info.absoluteDir();
    const QString lockDirPath = settingsDir.filePath(QStringLiteral(".ludus"));
    QDir().mkpath(lockDirPath);
    QLockFile lock(QDir(lockDirPath).filePath(info.fileName() + QStringLiteral(".lock")));
    lock.setStaleLockTime(0);
    if (lock.tryLock(PROJECT_LOCK_WAIT_MILLISECONDS) == false)
    {
        outcome.Code = ResultCode::Busy;
        outcome.Message = QStringLiteral("another editor holds the project settings lock");
        return outcome;
    }

    QFile current(descriptorPath);
    DestinationState destination = DestinationState::Missing;
    QString observedDigest;
    if (current.exists() == true || info.isSymLink() == true)
    {
        destination = DestinationState::Unreadable;
        if (current.open(QIODevice::ReadOnly) == true)
        {
            const QByteArray currentBytes = current.read(static_cast<qint64>(limits::MAX_FILE_BYTES) + 1);
            if (current.error() == QFileDevice::NoError)
            {
                // An oversized disk file cannot equal any admitted baseline.
                destination = DestinationState::Readable;
                if (static_cast<usize>(currentBytes.size()) <= limits::MAX_FILE_BYTES)
                {
                    observedDigest = Sha256Hex(currentBytes);
                }
            }
            current.close();
        }
    }
    const DocumentSaveStatus status =
        PublishDocumentSave(expectedDigest.isEmpty() == true ? nullptr : &expectedDigest,
                            destination,
                            observedDigest,
                            [&]() { return WriteDescriptor(descriptorPath, bytes, Hooks_, outcome.Message); });
    switch (status)
    {
        case DocumentSaveStatus::Appeared:
            outcome.Message = QStringLiteral("A descriptor already exists here. Open it or choose an unused path.");
            break;
        case DocumentSaveStatus::Deleted:
            outcome.Message =
                QStringLiteral("The saved descriptor was deleted. Restore the file or save to a new path.");
            break;
        case DocumentSaveStatus::Changed:
            outcome.Message = QStringLiteral("The descriptor changed on disk. Review the changes before reloading.");
            break;
        case DocumentSaveStatus::Unreadable:
            outcome.Message = QStringLiteral("Cannot check the descriptor on disk. Check read access and retry.");
            break;
        case DocumentSaveStatus::WriteFailed:
            return outcome;
        case DocumentSaveStatus::Saved:
            outcome.Code = ResultCode::Ok;
            outcome.Digest = Sha256Hex(bytes);
            return outcome;
    }
    outcome.Code = ResultCode::Conflict;
    return outcome;
}

} // namespace ludus::editor
