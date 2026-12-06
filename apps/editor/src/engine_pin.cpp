#include "internal/engine_pin.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSysInfo>

namespace ludus::editor
{
namespace
{
using foundation::int64;

// Mirrors ludus_tools.identity.MAX_MANIFEST_BYTES.
constexpr int64 MAX_MANIFEST_BYTES = int64{256} * 1024;

// Mirrors ludus_tools.identity.MANIFEST_RELPATH.
QString GetManifestRelativePath()
{
    return QStringLiteral("share/Ludus/LudusSdkManifest.json");
}

// Mirrors ludus_tools.engine_pin.EDITOR_INSTALL_RELPATH.
QString GetEditorInstallRelativePath()
{
    return QStringLiteral("out/install");
}
// Mirror ludus_tools.sdkstore: published entries live in `<store>/sdks/<slug>`.
QString GetStoreEntriesRelativePath()
{
    return QStringLiteral("sdks");
}

// Mirrors ludus_tools.sdkstore.STAGING_SUFFIX, CORRUPT_MARKER and ORIGIN_FILE.
QString GetStagingSuffix()
{
    return QStringLiteral(".staging");
}

QString GetCorruptMarker()
{
    return QStringLiteral(".ludus-corrupt");
}

QString GetOriginFileName()
{
    return QStringLiteral(".ludus-origin.json");
}

// An archive install has no origin record; ludus_tools reports it as `release`.
QString GetReleaseOrigin()
{
    return QStringLiteral("release");
}

// Store slugs end in `-<first 16 digest digits>`.
constexpr qsizetype STORE_DIGEST_SUFFIX_LENGTH = 16;

// Revisions are shown abbreviated like `git log --oneline`.
constexpr qsizetype SHORT_REVISION_LENGTH = 7;

bool IsBuildFolder(const QDir& folder)
{
    // Only a CMake build tree contains these; an installed engine never does.
    return folder.exists(QStringLiteral("CMakeCache.txt")) || folder.exists(QStringLiteral("build.ninja")) ||
           folder.exists(QStringLiteral("CMakeFiles")) || folder.exists(QStringLiteral("cmake/LudusSdkManifest.json"));
}

std::optional<QJsonObject> ReadBoundedJsonObject(const QString& path)
{
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false || file.size() > MAX_MANIFEST_BYTES)
    {
        return std::nullopt;
    }
    const QJsonDocument document = QJsonDocument::fromJson(file.read(MAX_MANIFEST_BYTES));
    if (document.isObject() == false)
    {
        return std::nullopt;
    }
    return document.object();
}

std::optional<QJsonObject> ReadManifest(const QDir& folder)
{
    return ReadBoundedJsonObject(folder.filePath(GetManifestRelativePath()));
}

bool IsAcceptedValue(const QString& required, const QString& actual)
{
    return required.isEmpty() == true || required == actual;
}

QString AbbreviateRevision(const QString& revision)
{
    return revision.isEmpty() == true ? QStringLiteral("unknown") : revision.left(SHORT_REVISION_LENGTH);
}
} // namespace

std::optional<EnginePinState> ParseEnginePinState(const QString& text) noexcept
{
    if (text == QStringLiteral("current"))
    {
        return EnginePinState::Current;
    }
    if (text == QStringLiteral("stale"))
    {
        return EnginePinState::Stale;
    }
    if (text == QStringLiteral("invalid"))
    {
        return EnginePinState::Invalid;
    }
    if (text == QStringLiteral("unknown"))
    {
        return EnginePinState::Unknown;
    }
    return std::nullopt;
}

bool ShouldOfferEditorEngine(const EnginePinStatus& status) noexcept
{
    return status.State == EnginePinState::Stale || status.State == EnginePinState::Invalid;
}

QString GetFlavorForProfile(const QString& profile)
{
    if (profile.endsWith(QStringLiteral("-debug")))
    {
        return QStringLiteral("Debug");
    }
    if (profile.endsWith(QStringLiteral("-development")))
    {
        return QStringLiteral("Development");
    }
    if (profile.endsWith(QStringLiteral("-profile")) == true)
    {
        return QStringLiteral("Profile");
    }
    if (profile.endsWith(QStringLiteral("-release")))
    {
        return QStringLiteral("Release");
    }
    return {};
}

EngineInstallCheck CheckEngineInstallFolder(const QString& folder, const QString& expectedFlavor)
{
    EngineInstallCheck check;
    const QFileInfo info(folder);
    if (folder.isEmpty() || info.isAbsolute() == false)
    {
        check.Message = QStringLiteral("Enter the absolute path of an installed engine folder.");
        return check;
    }
    if (info.isDir() == false)
    {
        check.Message = QStringLiteral("This folder does not exist.");
        return check;
    }
    const QDir directory(folder);
    const std::optional<QJsonObject> manifest = ReadManifest(directory);
    if (manifest.has_value() == false)
    {
        check.Message =
            IsBuildFolder(directory)
                ? QStringLiteral("This is a CMake build folder, not an installed engine. Choose an install folder "
                                 "(for example out/install/<profile>-<id>), or choose Build and install the engine "
                                 "used by this editor.")
                : QStringLiteral("This folder is not an installed Ludus engine: %1 is missing or unreadable.")
                      .arg(GetManifestRelativePath());
        return check;
    }
    check.Flavor = manifest->value(QStringLiteral("build_flavor")).toString();
    check.Revision = manifest->value(QStringLiteral("source_revision")).toString();
    if (manifest->value(QStringLiteral("name")).toString() != QStringLiteral("Ludus") || check.Flavor.isEmpty())
    {
        check.Message = QStringLiteral("This folder's engine manifest is incomplete; reinstall the engine.");
        return check;
    }
    if (expectedFlavor.isEmpty() == false && check.Flavor != expectedFlavor)
    {
        check.Message = QStringLiteral("This engine was built for %1, but the project's profile needs %2.")
                            .arg(check.Flavor, expectedFlavor);
        return check;
    }
    check.IsInstall = true;
    check.Message = QStringLiteral("Installed Ludus engine · %1 · revision %2")
                        .arg(check.Flavor, AbbreviateRevision(check.Revision));
    return check;
}

QStringList DiscoverEngineInstalls(const QString& toolingRoot, const QString& expectedFlavor)
{
    QStringList installs;
    if (toolingRoot.isEmpty())
    {
        return installs;
    }
    const QDir root(QDir(toolingRoot).filePath(GetEditorInstallRelativePath()));
    const QStringList names = root.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QString& name : names)
    {
        const QString candidate = root.absoluteFilePath(name);
        if (CheckEngineInstallFolder(candidate, expectedFlavor).IsInstall)
        {
            installs.append(candidate);
        }
    }
    return installs;
}

QString GetDefaultSdkStoreRoot()
{
    const QString overrideRoot = qEnvironmentVariable("LUDUS_SDK_STORE");
    if (overrideRoot.isEmpty() == false)
    {
        return overrideRoot;
    }
    const QString dataHome = qEnvironmentVariable("XDG_DATA_HOME");
    if (dataHome.isEmpty() == false)
    {
        return QDir(dataHome).filePath(QStringLiteral("ludus"));
    }
#if defined(Q_OS_MACOS)
    return QDir::home().filePath(QStringLiteral("Library/Application Support/Ludus"));
#else
    return QDir::home().filePath(QStringLiteral(".local/share/ludus"));
#endif
}

QString GetTargetTripleForProfile(const QString& profile)
{
    if (profile.startsWith(QStringLiteral("linux-")) == true)
    {
        return QStringLiteral("x86_64-linux-gnu");
    }
    if (profile.startsWith(QStringLiteral("windows-msvc-")) == true)
    {
        return QStringLiteral("x86_64-pc-windows-msvc");
    }
    if (profile.startsWith(QStringLiteral("macos-")) == true)
    {
        const QString architecture = QSysInfo::currentCpuArchitecture();
        if (architecture == QStringLiteral("arm64"))
        {
            return QStringLiteral("arm64-apple-darwin");
        }
        if (architecture == QStringLiteral("x86_64"))
        {
            return QStringLiteral("x86_64-apple-darwin");
        }
    }
    return {};
}

QList<StoreEngineInstall> DiscoverStoreEngineInstalls(const QString& storeRoot,
                                                      const EngineInstallRequirement& requirement)
{
    QList<StoreEngineInstall> installs;
    if (storeRoot.isEmpty() == true)
    {
        return installs;
    }
    const QDir entries(QDir(storeRoot).filePath(GetStoreEntriesRelativePath()));
    const QStringList names = entries.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QString& name : names)
    {
        const QDir entry(entries.absoluteFilePath(name));
        if (name.endsWith(GetStagingSuffix()) == true || entry.exists(GetCorruptMarker()) == true)
        {
            continue;
        }
        const std::optional<QJsonObject> manifest = ReadManifest(entry);
        if (manifest.has_value() == false ||
            manifest->value(QStringLiteral("name")).toString() != QStringLiteral("Ludus") ||
            IsAcceptedValue(requirement.Flavor, manifest->value(QStringLiteral("build_flavor")).toString()) == false ||
            IsAcceptedValue(requirement.EngineVersion, manifest->value(QStringLiteral("version")).toString()) ==
                false ||
            IsAcceptedValue(requirement.TargetTriple, manifest->value(QStringLiteral("target_triple")).toString()) ==
                false)
        {
            continue;
        }
        const std::optional<QJsonObject> origin = ReadBoundedJsonObject(entry.filePath(GetOriginFileName()));
        const QString kind = origin.has_value() == true ? origin->value(QStringLiteral("kind")).toString() : QString();
        installs.append(
        {
            .Folder = entry.absolutePath(),
            .Revision = manifest->value(QStringLiteral("source_revision")).toString(),
            .Origin = kind.isEmpty() == true ? GetReleaseOrigin() : kind,
        });
    }
    return installs;
}

QString DescribeStoreEngineInstall(const StoreEngineInstall& install)
{
    QString origin = install.Origin;
    if (origin == QStringLiteral("tooling-checkout"))
    {
        origin = QStringLiteral("prepared by an editor");
    }
    else if (origin == QStringLiteral("selected-install"))
    {
        origin = QStringLiteral("copied from a chosen install");
    }
    else if (origin == GetReleaseOrigin())
    {
        origin = QStringLiteral("release SDK");
    }
    return QStringLiteral("Shared SDK store · %1 · revision %2 · %3")
        .arg(origin,
             AbbreviateRevision(install.Revision),
             QFileInfo(install.Folder).fileName().right(STORE_DIGEST_SUFFIX_LENGTH));
}
} // namespace ludus::editor
