#include <ludus/content/environment_pack/environment_install.h>

#include "internal/environment_plan.h"

#include <utility>

namespace ludus::content::environment_pack
{
namespace
{
/// Largest generated file the installer re-reads: a notice, a biome source or the lock.
constexpr usize MAX_GENERATED_FILE_BYTES = usize{64} * 1024 * 1024;

/// Compares a resolution with the project and assembles the publication that installs it.
class Installer final
{
public:
    Installer(std::string_view projectRoot,
              const EnvironmentResolution& resolution,
              const EnvironmentProjectSource* editedSourceOrNull,
              FindingCollector& inoutFindings) noexcept
        : mProjectRoot(projectRoot), mResolution(resolution), mEditedSourceOrNull(editedSourceOrNull),
          mFindings(inoutFindings)
    {
    }

    [[nodiscard]] bool Run(EnvironmentInstallMode mode) noexcept
    {
        if (readInstalled() == false || prepareAudio() == false || prepareProjectSource() == false ||
            prepareViews() == false)
        {
            return false;
        }
        const scene_cook::AssetPublication publication
        {
            .Sources = mSources.AsView(),
            .Replaceable = mInstalled.Resources.AsView(),
            .Documents = mDocuments.AsView(),
            .Directory = ENVIRONMENT_DIRECTORY,
            .Files = mFiles.AsView(),
            .ExpectedFileCount = mInstalledFileCount,
        };
        scene_cook::AssetError error{};
        const bool isOk = mode == EnvironmentInstallMode::Publish
                              ? scene_cook::PublishAssets(mProjectRoot, publication, {}, error)
                              : scene_cook::CheckAssetPublication(mProjectRoot, publication, error);
        if (isOk == false)
        {
            reject(error);
        }
        return isOk;
    }

private:
    void reject(const scene_cook::AssetError& error) noexcept
    {
        PackFindingCode code = PackFindingCode::StorageFailure;
        std::string_view repair = "Check the project folder's permissions and free space, then install again.";
        switch (error.Code)
        {
            case scene_cook::AssetErrorCode::OutOfMemory:
                mFindings.FailAllocation();
                return;
            case scene_cook::AssetErrorCode::Conflict:
            case scene_cook::AssetErrorCode::InvalidScene:
                code = PackFindingCode::ProjectConflict;
                repair = "Make the change the message names, then install again. Nothing was changed.";
                break;
            case scene_cook::AssetErrorCode::AssetCorrupt:
                code = PackFindingCode::CorruptAsset;
                repair = "Restore the named file from version control or its pack, then install again.";
                break;
            case scene_cook::AssetErrorCode::Busy:
                repair = "Close the other import or save the World that is being written, then install again.";
                break;
            default:
                break;
        }
        mFindings.Reject(code, {ENVIRONMENT_DIRECTORY}, {error.Message}, {repair});
    }

    [[nodiscard]] bool check(bool isAdded) noexcept
    {
        if (isAdded == false)
        {
            mFindings.FailAllocation();
        }
        return isAdded;
    }

    /// Read the previous lock and check that no generated file changed since it was written.
    [[nodiscard]] bool readInstalled() noexcept
    {
        foundation::String path;
        content::Bytes bytes;
        if (check(TryJoin(path, {ENVIRONMENT_DIRECTORY, "/", ENVIRONMENT_LOCK_FILE})) == false)
        {
            return false;
        }
        const content::Status status = content::ReadFile(mProjectRoot, path.GetView(), MAX_GENERATED_FILE_BYTES, bytes);
        if (status == content::Status::NotFound)
        {
            return true;
        }
        if (status != content::Status::Ok)
        {
            mFindings.Reject(PackFindingCode::StorageFailure,
                             {path.GetView()},
                             {"Cannot read ", path.GetView(), "."},
                             {"Restore the file from version control and check its permissions."});
            return false;
        }
        if (ReadLock(bytes.String(), mInstalled, mFindings) == false)
        {
            return false;
        }
        mInstalledFileCount = mInstalled.Files.GetSize() + 1;
        for (const LockedFile& file : mInstalled.Files)
        {
            if (check(TryJoin(path, {ENVIRONMENT_DIRECTORY, "/", file.Path})) == false)
            {
                return false;
            }
            if (content::ReadFile(mProjectRoot, path.GetView(), MAX_GENERATED_FILE_BYTES, bytes) !=
                    content::Status::Ok ||
                (content::Hash(bytes.Data()) == file.ContentDigest) == false)
            {
                mFindings.Reject(PackFindingCode::ProjectConflict,
                                 {path.GetView()},
                                 {path.GetView(), " was edited or removed after Ludus generated it."},
                                 {"State the change as an override in ",
                                  ENVIRONMENT_PROJECT_FILE,
                                  ", then restore the file from version control."});
            }
        }
        return mFindings.IsOk();
    }

    [[nodiscard]] const LockedAudio* findInstalledAudio(std::string_view id) const noexcept
    {
        for (const LockedAudio& audio : mInstalled.Audio)
        {
            if (audio.Resource.View() == id)
            {
                return &audio;
            }
        }
        return nullptr;
    }

    [[nodiscard]] const EnvironmentAudioResource* findNextAudio(std::string_view path) const noexcept
    {
        for (const EnvironmentAudioResource& audio : mResolution.Audio)
        {
            if (audio.Resource.Path.View() == path)
            {
                return &audio;
            }
        }
        return nullptr;
    }

    [[nodiscard]] const LockedAudio* findInstalledPath(std::string_view path) const noexcept
    {
        for (const LockedAudio& audio : mInstalled.Audio)
        {
            if (audio.Path.View() == path)
            {
                return &audio;
            }
        }
        return nullptr;
    }

    /// Add a document; its path is viewed once every document is added.
    [[nodiscard]] bool addDocument(TextParts path,
                                   foundation::BorrowedView<const uint8> bytes,
                                   const content::Digest* expectedOrNull,
                                   bool shouldRemove) noexcept
    {
        foundation::String text;
        if (check(TryJoin(text, path)) == false)
        {
            return false;
        }
        scene_cook::PublicationDocument document{};
        document.Bytes = bytes;
        document.HasExpected = expectedOrNull != nullptr;
        document.ExpectedDigest = expectedOrNull != nullptr ? *expectedOrNull : content::Digest{};
        document.ShouldRemove = shouldRemove;
        return check(mDocumentPaths.TryAdd(std::move(text))) == true && check(mDocuments.TryAdd(document)) == true;
    }

    /// Replace the audio files and catalog entries of the previous installation with the resolution's.
    [[nodiscard]] bool prepareAudio() noexcept
    {
        if (mResolution.Audio.IsEmpty() == true && mInstalled.Audio.IsEmpty() == true)
        {
            return true;
        }
        content::Catalog current;
        content::Catalog next;
        content::Bytes currentBytes;
        if (ReadAudioCatalog(mProjectRoot, currentBytes, current, mFindings) == false)
        {
            return false;
        }
        for (const content::Resource& entry : current.Entries())
        {
            const LockedAudio* installedOrNull = findInstalledAudio(entry.Id.View());
            const bool isInstalled = installedOrNull != nullptr && installedOrNull->Path.View() == entry.Path.View();
            if (isInstalled == false && check(next.Put(entry) == content::Status::Ok) == false)
            {
                return false;
            }
        }
        for (const EnvironmentAudioResource& audio : mResolution.Audio)
        {
            if (next.Find(audio.Resource.Id.View()) != nullptr)
            {
                mFindings.Reject(
                    PackFindingCode::ProjectConflict,
                    {CONTENT_CATALOG_FILE, "[", audio.Resource.Id, "]"},
                    {"The project already has its own audio resource ", audio.Resource.Id, "."},
                    {"Rename the project's resource, or bind another cue in ", ENVIRONMENT_PROJECT_FILE, "."});
                continue;
            }
            if (next.Put(audio.Resource) != content::Status::Ok)
            {
                mFindings.Reject(PackFindingCode::ProjectConflict,
                                 {CONTENT_CATALOG_FILE},
                                 {"Cannot add ",
                                  audio.Resource.Id,
                                  "; the catalog holds at most ",
                                  content::MAX_RESOURCES,
                                  " resources."},
                                 {"Remove unused audio resources from the project."});
                return false;
            }
        }
        return mFindings.IsOk() == true && prepareAudioFiles() == true &&
               prepareAudioCatalog(next, currentBytes) == true;
    }

    [[nodiscard]] bool prepareAudioFiles() noexcept
    {
        for (const EnvironmentAudioResource& audio : mResolution.Audio)
        {
            const std::string_view path = audio.Resource.Path.View();
            const LockedAudio* installedOrNull = findInstalledPath(path);
            // The document check reports an installed file that was edited, also when its content would not change.
            if (addDocument({CONTENT_PREFIX, path},
                            audio.Bytes.AsView(),
                            installedOrNull != nullptr ? &installedOrNull->ContentDigest : nullptr,
                            false) == false)
            {
                return false;
            }
        }
        for (const LockedAudio& installed : mInstalled.Audio)
        {
            if (findNextAudio(installed.Path.View()) == nullptr &&
                addDocument({CONTENT_PREFIX, installed.Path}, {}, &installed.ContentDigest, true) == false)
            {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool prepareAudioCatalog(const content::Catalog& next, const content::Bytes& currentBytes) noexcept
    {
        if (check(next.Write(mAudioCatalog) == content::Status::Ok) == false)
        {
            return false;
        }
        const std::span<const uint8> bytes = mAudioCatalog.Data();
        const bool hasCurrent = currentBytes.Data().empty() == false;
        const content::Digest currentDigest = content::Hash(currentBytes.Data());
        return addDocument({CONTENT_CATALOG_FILE},
                           {bytes.data(), bytes.size()},
                           hasCurrent == true ? &currentDigest : nullptr,
                           false);
    }

    [[nodiscard]] bool prepareProjectSource() noexcept
    {
        if (mEditedSourceOrNull == nullptr)
        {
            return true;
        }
        if (check(TryWriteEnvironmentProject(mEditedSourceOrNull->Project, mProjectSource) == PackStatus::Success) ==
            false)
        {
            return false;
        }
        return addDocument({ENVIRONMENT_PROJECT_FILE},
                           mProjectSource.AsView(),
                           mEditedSourceOrNull->HasFile == true ? &mEditedSourceOrNull->SourceDigest : nullptr,
                           false);
    }

    [[nodiscard]] bool prepareViews() noexcept
    {
        for (usize i = 0; i < mDocuments.GetSize(); ++i)
        {
            mDocuments[i].Path = mDocumentPaths[i].GetView();
        }
        for (const ResolvedEnvironmentPack& pack : mResolution.Packs)
        {
            if (pack.Resources.IsEmpty() == false &&
                check(mSources.TryAdd({ .Root = pack.Root.GetView(), .Records = pack.Resources.AsView() })) == false)
            {
                return false;
            }
        }
        for (const EnvironmentOutputFile& file : mResolution.Files)
        {
            if (check(mFiles.TryAdd({ .Path = file.Path.View(), .Bytes = file.Bytes.AsView() })) == false)
            {
                return false;
            }
        }
        return true;
    }

    std::string_view mProjectRoot;
    const EnvironmentResolution& mResolution;
    const EnvironmentProjectSource* mEditedSourceOrNull;
    FindingCollector& mFindings;
    EnvironmentLock mInstalled{};
    usize mInstalledFileCount = 0;
    content::Bytes mAudioCatalog;
    foundation::Array<uint8> mProjectSource;
    foundation::Array<foundation::String> mDocumentPaths;
    foundation::Array<scene_cook::PublicationDocument> mDocuments;
    foundation::Array<scene_cook::AssetStoreSource> mSources;
    foundation::Array<scene_cook::PublicationFile> mFiles;
};
} // namespace

PackStatus ReadEnvironmentProjectSource(std::string_view projectRoot,
                                        EnvironmentProjectSource& outSource,
                                        PackFindings& outFindings) noexcept
{
    FindingCollector findings(outFindings);
    content::Bytes bytes;
    if (projectRoot.empty() == true)
    {
        return PackStatus::InvalidArgument;
    }
    const content::Status status =
        content::ReadFile(projectRoot, ENVIRONMENT_PROJECT_FILE, MAX_ENVIRONMENT_SOURCE_BYTES, bytes);
    if (status == content::Status::NotFound)
    {
        EnvironmentProjectSource initial{};
        const foundation::StringStatus profileStatus = initial.Project.Profile.TryAssign(DEFAULT_ENVIRONMENT_PROFILE);
        static_cast<void>(profileStatus);
        outSource = std::move(initial);
        return PackStatus::Success;
    }
    if (status != content::Status::Ok)
    {
        findings.Reject(PackFindingCode::StorageFailure,
                        {ENVIRONMENT_PROJECT_FILE},
                        {"Cannot read ", ENVIRONMENT_PROJECT_FILE, " in ", projectRoot, "."},
                        {"Check the project folder and the file's permissions."});
        return findings.GetStatus();
    }
    EnvironmentProjectSource source{};
    const PackStatus readStatus = TryReadEnvironmentProject(bytes.String(), source.Project, outFindings);
    if (readStatus == PackStatus::Success)
    {
        source.SourceDigest = content::Hash(bytes.Data());
        source.HasFile = true;
        outSource = std::move(source);
    }
    return readStatus;
}

PackStatus InstallEnvironment(std::string_view projectRoot,
                              const EnvironmentResolution& resolution,
                              const EnvironmentProjectSource* editedSourceOrNull,
                              EnvironmentInstallMode mode,
                              PackFindings& outFindings) noexcept
{
    FindingCollector findings(outFindings);
    if (projectRoot.empty() == true || resolution.Files.IsEmpty() == true)
    {
        return PackStatus::InvalidArgument;
    }
    Installer installer(projectRoot, resolution, editedSourceOrNull, findings);
    const bool isInstalled = installer.Run(mode);
    const PackStatus status = findings.GetStatus();
    // A failure without a finding can only be storage that a bounded text could not hold.
    return isInstalled == false && status == PackStatus::Success ? PackStatus::AllocationFailed : status;
}
} // namespace ludus::content::environment_pack
