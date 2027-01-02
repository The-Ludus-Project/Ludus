#include <ludus/audio/source_import/source_replacement.h>

#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/filesystem/persistence.hpp>

#include <ludus/audio/content/definitions.h>
#include <ludus/audio/content/music_score.h>
#include <ludus/content/limits.h>

// Reuses Content's bounded codecs, dependency validation and compare-and-swap
// saves. Immutable candidates adapt the publication contract in
// docs/architecture/content-resources.md, "Saving and replacing content".
namespace ludus::audio::source_import
{
namespace
{
using namespace ludus::foundation;
using ContentStatus = ludus::content::Status;
using ludus::content::Bytes;
using ludus::content::Digest;
using ludus::content::Resource;
constexpr std::string_view CATALOG_PATH = "catalog.json";
/// Temporary that SaveFile leaves beside the catalog when its process is killed.
constexpr std::string_view CATALOG_TEMPORARY_PATH = "catalog.json.ludus-save";

template <typename... Parts>
ImportOutcome Fail(ContentStatus status, ImportStage stage, Parts... parts) noexcept
{
    ImportOutcome outcome;
    outcome.Result = status;
    outcome.Stage = stage;
    (outcome.Message.Append(parts), ...);
    return outcome;
}

bool IsCancelled(const ImportCallbacks& callbacks) noexcept
{
    return callbacks.IsCancelledOrNull != nullptr && callbacks.IsCancelledOrNull(callbacks.ContextOrNull) == true;
}

void Report(const ImportCallbacks& callbacks, const ImportProgress& progress) noexcept
{
    if (callbacks.ReportProgressOrNull != nullptr)
    {
        callbacks.ReportProgressOrNull(callbacks.ContextOrNull, progress);
    }
}

bool IsDefinition(const Resource& resource) noexcept
{
    return resource.Type == ludus::content::Kind::Sound || resource.Type == ludus::content::Kind::Music;
}

SourceFormat GetFormat(std::string_view path) noexcept
{
    return path.ends_with(".flac") ? SourceFormat::Flac : SourceFormat::Wav;
}

ContentStatus ConvertStatus(filesystem::Status status) noexcept
{
    using FileStatus = filesystem::Status;
    switch (status)
    {
        case FileStatus::Ok:
            return ContentStatus::Ok;
        case FileStatus::CorruptData:
        case FileStatus::InvalidArgument:
            return ContentStatus::Invalid;
        case FileStatus::NotFound:
            return ContentStatus::NotFound;
        case FileStatus::LimitExceeded:
            return ContentStatus::Limit;
        case FileStatus::OutOfMemory:
            return ContentStatus::OutOfMemory;
        case FileStatus::Conflict:
        case FileStatus::Changed:
            return ContentStatus::Conflict;
        case FileStatus::Unsupported:
            return ContentStatus::Unsupported;
        case FileStatus::AccessDenied:
        case FileStatus::NotRegularFile:
        case FileStatus::IoError:
            break;
    }
    return ContentStatus::IoError;
}

ContentStatus SaveNewFile(std::string_view root, const CandidateFile& file) noexcept
{
    filesystem::WriteDirectory directory;
    const filesystem::Result opened = directory.Open(root);
    if (opened.Code == filesystem::Status::Unsupported)
    {
        // The browser session filesystem has no native publisher.
        return ludus::content::SaveFile(root, file.Path.View(), file.Data, nullptr);
    }
    if (opened.Succeeded() == false)
    {
        return ConvertStatus(opened.Code);
    }
    // Unique temporary names keep an interrupted attempt from blocking its retry.
    filesystem::WriteOptions options;
    options.MaxBytes = ludus::content::MAX_SAVE_BYTES;
    options.Sync = filesystem::SyncPolicy::File;
    options.Condition = filesystem::WriteCondition::Missing;
    const filesystem::PublicationResult result = directory.Publish(file.Path.View(), file.Data, options);
    return result.Published == true ? ContentStatus::Ok : ConvertStatus(result.Outcome.Code);
}
} // namespace

std::string_view GetStageName(ImportStage stage) noexcept
{
    switch (stage)
    {
        case ImportStage::Reading:
            return "reading";
        case ImportStage::Resolving:
            return "resolving";
        case ImportStage::Rendering:
            return "rendering";
        case ImportStage::Validating:
            return "validating";
        case ImportStage::Checking:
            return "checking";
        case ImportStage::Publishing:
            return "publishing";
    }
    return "unknown";
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the directory, then an ID in it, as Content orders them.
ImportOutcome SourceReplacement::Begin(std::string_view root,
                                       std::string_view id,
                                       SourceOrigin origin,
                                       const Digest* expectedCatalogOrNull) noexcept
{
    constexpr ImportStage STAGE = ImportStage::Resolving;
    mDependencies.Clear();
    mCatalog = ludus::content::Catalog();
    if (ludus::content::ValidId(id) == false || mId.Set(id) == false)
    {
        return Fail(ContentStatus::Invalid, STAGE, "Use a stable lowercase resource ID, with digits, slash or hyphen.");
    }
    if (root.empty() == true || mRoot.Set(root) == false)
    {
        return Fail(ContentStatus::Invalid, STAGE, "Choose an existing content directory.");
    }
    Bytes document;
    const ContentStatus read =
        ludus::content::ReadFile(root, CATALOG_PATH, ludus::content::MAX_DOCUMENT_BYTES, document);
    mHasCatalog = read != ContentStatus::NotFound;
    ludus::content::Diagnostic diagnostic;
    if (mHasCatalog == true &&
        (read != ContentStatus::Ok || mCatalog.Read(document.String(), diagnostic) != ContentStatus::Ok))
    {
        return Fail(read == ContentStatus::Ok ? ContentStatus::Invalid : read,
                    STAGE,
                    "Catalog is unreadable or invalid; it has not been replaced.");
    }
    filesystem::WriteDirectory directory;
    if (mHasCatalog == false && directory.Open(root).Code == filesystem::Status::NotFound)
    {
        return Fail(ContentStatus::NotFound,
                    STAGE,
                    "The content directory ",
                    root,
                    " does not exist. Create it, or choose the one that holds your catalog.");
    }
    mCatalogRevision = ludus::content::Hash(document.Data());
    if (expectedCatalogOrNull != nullptr && (mHasCatalog == false || mCatalogRevision != *expectedCatalogOrNull))
    {
        return Fail(ContentStatus::Conflict, STAGE, "Catalog changed since browsing; refresh before importing.");
    }
    const Resource* activeOrNull = FindActive();
    if (activeOrNull == nullptr)
    {
        return {};
    }
    if (activeOrNull->Type != ludus::content::Kind::AudioSource)
    {
        return Fail(ContentStatus::Conflict, STAGE, "This ID belongs to a different resource kind.");
    }
    const bool isMidi = activeOrNull->Path.View().starts_with(MIDI_SOURCE_DIRECTORY);
    if (isMidi == true && origin == SourceOrigin::File)
    {
        return Fail(ContentStatus::Conflict,
                    STAGE,
                    id,
                    " is rendered from a saved MIDI recipe. Replace it with ludus-midi import, or import this "
                    "file under a new ID.");
    }
    if (isMidi == false && origin == SourceOrigin::Midi)
    {
        return Fail(ContentStatus::Conflict,
                    STAGE,
                    id,
                    " holds an imported audio file. Choose a new ID for the MIDI render.");
    }
    return {};
}

const Resource* SourceReplacement::FindActive() const noexcept
{
    return mCatalog.Find(mId.View());
}

ContentStatus SourceReplacement::addDependency(std::string_view id, const Digest& revision) noexcept
{
    const std::span<const Resource> entries = mCatalog.Entries();
    const Resource* entryOrNull = mCatalog.Find(id);
    if (entryOrNull == nullptr)
    {
        return ContentStatus::NotFound;
    }
    const usize index = static_cast<usize>(entryOrNull - entries.data());
    for (const Dependency& dependency : mDependencies)
    {
        if (dependency.EntryIndex == index)
        {
            return dependency.Revision == revision ? ContentStatus::Ok : ContentStatus::Conflict;
        }
    }
    return mDependencies.TryAdd({ .EntryIndex = index, .Revision = revision }) == true ? ContentStatus::Ok
                                                                                     : ContentStatus::OutOfMemory;
}

ContentStatus
SourceReplacement::inspectPeer(std::string_view id, SourceInfo& outInfo, Digest& outRevision) const noexcept
{
    const Resource* peerOrNull = mCatalog.Find(id);
    if (peerOrNull == nullptr || peerOrNull->Type != ludus::content::Kind::AudioSource)
    {
        return ContentStatus::NotFound;
    }
    Bytes bytes;
    const ContentStatus read =
        ludus::content::ReadFile(mRoot.View(), peerOrNull->Path.View(), BROWSER_ENCODED_CAP_BYTES, bytes);
    if (read != ContentStatus::Ok)
    {
        return read;
    }
    if (InspectSource(bytes.Data(), GetFormat(peerOrNull->Path.View()), outInfo) != Status::Ok)
    {
        return ContentStatus::Invalid;
    }
    outRevision = ludus::content::Hash(bytes.Data());
    return ContentStatus::Ok;
}

ImportOutcome
SourceReplacement::describeShortLoop(const Resource& dependent, const SourceInfo& info, uint64 loopEnd) const noexcept
{
    ImportOutcome outcome = Fail(ContentStatus::Invalid,
                                 ImportStage::Validating,
                                 "Dependency validation failed for ",
                                 mId.View(),
                                 ". The replacement has ");
    outcome.Message.AppendNumber(info.Frames).Append(" frames at ").AppendNumber(info.SampleRate);
    outcome.Message.Append(" Hz. The saved loop in ").Append(dependent.Id.View());
    outcome.Message.Append(" ends at frame ").AppendNumber(loopEnd).Append(".");
    if (FindActive() != nullptr)
    {
        outcome.Message.Append(" The active source stays in use.");
    }
    outcome.Guidance.Append("Choose a replacement with at least ").AppendNumber(loopEnd);
    outcome.Guidance.Append(" frames to keep the saved loop.");
    return outcome;
}

ImportOutcome SourceReplacement::validateSound(const Resource& dependent,
                                               std::string_view document,
                                               const SourceInfo& info,
                                               const ImportCallbacks& callbacks) noexcept
{
    constexpr ImportStage STAGE = ImportStage::Validating;
    content::Sound sound;
    ludus::content::Diagnostic diagnostic;
    if (content::ReadSound(document, sound, diagnostic) != ContentStatus::Ok || sound.Id.View() != dependent.Id.View())
    {
        return Fail(ContentStatus::Invalid, STAGE, "Invalid sound definition: ", dependent.Id.View());
    }
    bool isReferenced = false;
    for (usize i = 0; i < sound.VariationCount; ++i)
    {
        isReferenced = isReferenced == true || sound.Variations[i].View() == mId.View();
    }
    if (isReferenced == false || sound.Region.Enabled == false)
    {
        return {};
    }
    for (usize i = 0; i < sound.VariationCount; ++i)
    {
        if (IsCancelled(callbacks) == true)
        {
            return Fail(ContentStatus::Cancelled, STAGE, "Import cancelled during dependency validation.");
        }
        const std::string_view variation = sound.Variations[i].View();
        if (variation == mId.View())
        {
            continue;
        }
        SourceInfo peer;
        Digest revision;
        if (inspectPeer(variation, peer, revision) != ContentStatus::Ok || peer.SampleRate != info.SampleRate)
        {
            return Fail(ContentStatus::Invalid, STAGE, "Loop variations need matching sample rates.");
        }
        const ContentStatus added = addDependency(variation, revision);
        if (added != ContentStatus::Ok)
        {
            return Fail(added, STAGE, "Dependency changed during validation; retry.");
        }
    }
    return sound.Region.End > info.Frames ? describeShortLoop(dependent, info, sound.Region.End) : ImportOutcome{};
}

// Inspect only sections touched by this replacement. Pin every peer consulted
// for alignment in the final revision check.
ImportOutcome
SourceReplacement::validateScore(const Resource& dependent, std::string_view document, const SourceInfo& info) noexcept
{
    constexpr ImportStage STAGE = ImportStage::Validating;
    content::MusicScore score;
    ludus::content::Diagnostic diagnostic;
    if (content::ReadMusicScore(document, score, diagnostic) != ContentStatus::Ok ||
        score.Id.View() != dependent.Id.View())
    {
        return Fail(ContentStatus::Invalid,
                    STAGE,
                    "Repair ",
                    std::string_view(diagnostic.Field),
                    " in score ",
                    dependent.Id.View(),
                    " and retry.");
    }
    for (usize i = 0; i < score.SectionCount; ++i)
    {
        const content::MusicSection& section = score.Sections[i];
        bool isReferenced = false;
        for (usize j = 0; j < section.LayerCount; ++j)
        {
            isReferenced = isReferenced == true || section.Layers[j].Source.View() == mId.View();
        }
        if (isReferenced == false)
        {
            continue;
        }
        if (info.Frames < section.LoopEnd)
        {
            ImportOutcome outcome =
                Fail(ContentStatus::Invalid, STAGE, score.Id.View(), " / ", section.Id.View(), " needs at least ");
            outcome.Message.AppendNumber(section.LoopEnd).Append(" frames for its loop. The replacement for ");
            outcome.Message.Append(mId.View()).Append(" has ").AppendNumber(info.Frames);
            outcome.Message.Append(". Export the full stem and retry.");
            return outcome;
        }
        for (usize j = 0; j < section.LayerCount; ++j)
        {
            const std::string_view id = section.Layers[j].Source.View();
            if (id == mId.View())
            {
                continue;
            }
            SourceInfo peer;
            Digest revision;
            if (inspectPeer(id, peer, revision) != ContentStatus::Ok)
            {
                return Fail(ContentStatus::Invalid,
                            STAGE,
                            "Restore ",
                            id,
                            " in ",
                            score.Id.View(),
                            " / ",
                            section.Id.View(),
                            " before replacing this stem.");
            }
            if (content::AreMusicLayersAligned(peer, info) == false)
            {
                ImportOutcome outcome = Fail(ContentStatus::Invalid,
                                             STAGE,
                                             "Match ",
                                             id,
                                             " in ",
                                             score.Id.View(),
                                             " / ",
                                             section.Id.View(),
                                             ". Export ");
                outcome.Message.AppendNumber(peer.Frames).Append(" frames at ").AppendNumber(peer.SampleRate);
                outcome.Message.Append(" Hz with ").AppendNumber(peer.Channels).Append(" channels.");
                return outcome;
            }
            const ContentStatus added = addDependency(id, revision);
            if (added != ContentStatus::Ok)
            {
                return Fail(added, STAGE, "A stem changed during validation. Refresh and retry.");
            }
        }
    }
    return {};
}

ImportOutcome
SourceReplacement::validateMusic(const Resource& dependent, std::string_view document, const SourceInfo& info) noexcept
{
    if (content::IsDynamicMusicDocument(document) == true)
    {
        return validateScore(dependent, document, info);
    }
    content::Music music;
    ludus::content::Diagnostic diagnostic;
    if (content::ReadMusic(document, music, diagnostic) != ContentStatus::Ok || music.Id.View() != dependent.Id.View())
    {
        return Fail(ContentStatus::Invalid, ImportStage::Validating, "Invalid music definition: ", dependent.Id.View());
    }
    const bool isShort =
        music.Source.View() == mId.View() && music.Region.Enabled == true && music.Region.End > info.Frames;
    return isShort == true ? describeShortLoop(dependent, info, music.Region.End) : ImportOutcome{};
}

ImportOutcome SourceReplacement::Validate(const SourceInfo& info, const ImportCallbacks& callbacks) noexcept
{
    constexpr ImportStage STAGE = ImportStage::Validating;
    mDependencies.Clear();
    ImportProgress progress{ .Stage = STAGE };
    for (const Resource& dependent : mCatalog.Entries())
    {
        progress.TotalSteps += IsDefinition(dependent) == true ? 1 : 0;
    }
    Report(callbacks, progress);
    for (const Resource& dependent : mCatalog.Entries())
    {
        if (IsCancelled(callbacks) == true)
        {
            return Fail(ContentStatus::Cancelled, STAGE, "Import cancelled during validation.");
        }
        if (IsDefinition(dependent) == false)
        {
            continue;
        }
        ++progress.CompletedSteps;
        Report(callbacks, progress);
        Bytes document;
        ContentStatus status =
            ludus::content::ReadFile(mRoot.View(), dependent.Path.View(), ludus::content::MAX_DOCUMENT_BYTES, document);
        if (status == ContentStatus::Ok)
        {
            status = addDependency(dependent.Id.View(), ludus::content::Hash(document.Data()));
        }
        if (status != ContentStatus::Ok)
        {
            return Fail(status, STAGE, "Cannot validate dependency: ", dependent.Id.View());
        }
        const ImportOutcome outcome = dependent.Type == ludus::content::Kind::Music
                                          ? validateMusic(dependent, document.String(), info)
                                          : validateSound(dependent, document.String(), info, callbacks);
        if (outcome.Result != ContentStatus::Ok)
        {
            return outcome;
        }
    }
    return {};
}

ImportOutcome SourceReplacement::makeCatalog(std::string_view path, Bytes& outBytes) const noexcept
{
    constexpr ImportStage STAGE = ImportStage::Checking;
    Resource replacement;
    replacement.Id = mId;
    replacement.Type = ludus::content::Kind::AudioSource;
    ludus::content::Catalog next;
    for (const Resource& entry : mCatalog.Entries())
    {
        const ContentStatus status = entry.Id.View() == mId.View() ? ContentStatus::Ok : next.Put(entry);
        if (status != ContentStatus::Ok)
        {
            return Fail(status, STAGE, "Cannot prepare candidate catalog.");
        }
    }
    ContentStatus status = replacement.Path.Set(path) == true ? next.Put(replacement) : ContentStatus::Limit;
    if (status == ContentStatus::Ok)
    {
        status = next.Write(outBytes);
    }
    return status == ContentStatus::Ok ? ImportOutcome{}
                                       : Fail(status, STAGE, "Cannot prepare candidate catalog within content limits.");
}

ImportOutcome SourceReplacement::checkRevisions(const ImportCallbacks& callbacks) const noexcept
{
    constexpr ImportStage STAGE = ImportStage::Checking;
    ImportProgress progress{ .Stage = STAGE, .TotalSteps = static_cast<uint32>(mDependencies.GetSize()) + 1 };
    Report(callbacks, progress);
    if (callbacks.RecheckInputsOrNull != nullptr)
    {
        const ImportOutcome inputs = callbacks.RecheckInputsOrNull(callbacks.ContextOrNull);
        if (inputs.Result != ContentStatus::Ok)
        {
            return inputs;
        }
    }
    ++progress.CompletedSteps;
    Report(callbacks, progress);
    for (const Dependency& dependency : mDependencies)
    {
        if (IsCancelled(callbacks) == true)
        {
            return Fail(ContentStatus::Cancelled, STAGE, "Import cancelled during revision checks.");
        }
        ++progress.CompletedSteps;
        Report(callbacks, progress);
        Bytes current;
        if (ludus::content::ReadFile(mRoot.View(),
                                     mCatalog.Entries()[dependency.EntryIndex].Path.View(),
                                     BROWSER_ENCODED_CAP_BYTES,
                                     current) != ContentStatus::Ok ||
            ludus::content::Hash(current.Data()) != dependency.Revision)
        {
            return Fail(ContentStatus::Conflict, STAGE, "Dependency changed during validation; refresh and retry.");
        }
    }
    return {};
}

ImportOutcome SourceReplacement::stageFile(const CandidateFile& file) const noexcept
{
    constexpr ImportStage STAGE = ImportStage::Publishing;
    const std::string_view path = file.Path.View();
    const usize separator = path.rfind('/');
    if (separator != std::string_view::npos)
    {
        const filesystem::Result created = filesystem::CreateDirectories(mRoot.View(), path.substr(0, separator));
        if (created.Succeeded() == false)
        {
            return Fail(ConvertStatus(created.Code), STAGE, "Cannot create the content source directory.");
        }
    }
    ContentStatus status = SaveNewFile(mRoot.View(), file);
    if (status != ContentStatus::Conflict)
    {
        return status == ContentStatus::Ok
                   ? ImportOutcome{}
                   : Fail(status, STAGE, "Candidate publication failed; the old catalog is retained.");
    }
    Bytes existing;
    const ContentStatus read = ludus::content::ReadFile(mRoot.View(), path, ludus::content::MAX_SAVE_BYTES, existing);
    if (read == ContentStatus::Ok && ludus::content::Hash(existing.Data()) == ludus::content::Hash(file.Data))
    {
        return {};
    }
    if (read == ContentStatus::NotFound)
    {
        return Fail(status,
                    STAGE,
                    "Candidate publication failed; the old catalog is retained. Another save holds ",
                    path.substr(0, separator),
                    ". Retry when it finishes.");
    }
    return Fail(status,
                STAGE,
                "Candidate publication failed; the old catalog is retained. ",
                path,
                " does not hold the bytes that its name promises. Restore it from source control or move it "
                "away, then retry.");
}

ImportOutcome SourceReplacement::Publish(std::span<const CandidateFile> files,
                                         usize activeIndex,
                                         const ImportCallbacks& callbacks) noexcept
{
    constexpr ImportStage STAGE = ImportStage::Publishing;
    if (activeIndex >= files.size())
    {
        return Fail(ContentStatus::Invalid, STAGE, "Supply the audio file that the catalog should name.");
    }
    Bytes catalog;
    ImportOutcome outcome = makeCatalog(files[activeIndex].Path.View(), catalog);
    if (outcome.Result != ContentStatus::Ok)
    {
        return outcome;
    }
    // Recheck every consulted revision before the publication boundary. SaveFile
    // still supplies the final catalog compare-and-swap.
    outcome = checkRevisions(callbacks);
    if (outcome.Result != ContentStatus::Ok)
    {
        return outcome;
    }
    if (IsCancelled(callbacks) == true || (callbacks.TryBeginPublicationOrNull != nullptr &&
                                           callbacks.TryBeginPublicationOrNull(callbacks.ContextOrNull) == false))
    {
        return Fail(ContentStatus::Cancelled, STAGE, "Import cancelled before publication.");
    }
    ImportProgress progress{ .Stage = STAGE, .TotalSteps = static_cast<uint32>(files.size()) + 1 };
    Report(callbacks, progress);
    for (const CandidateFile& file : files)
    {
        outcome = stageFile(file);
        if (outcome.Result != ContentStatus::Ok)
        {
            return outcome;
        }
        ++progress.CompletedSteps;
        Report(callbacks, progress);
    }
    const ContentStatus switched = ludus::content::SaveFile(mRoot.View(),
                                                            CATALOG_PATH,
                                                            catalog.Data(),
                                                            mHasCatalog == true ? &mCatalogRevision : nullptr);
    if (switched != ContentStatus::Ok)
    {
        outcome = Fail(switched,
                       STAGE,
                       "Catalog publication failed; the old version is retained. Unreferenced candidate: ",
                       files[activeIndex].Path.View());
        outcome.Candidate = files[activeIndex].Path;
        Bytes leftover;
        if (ludus::content::ReadFile(mRoot.View(), CATALOG_TEMPORARY_PATH, ludus::content::MAX_SAVE_BYTES, leftover) ==
            ContentStatus::Ok)
        {
            outcome.Message.Append(". An interrupted save left ").Append(CATALOG_TEMPORARY_PATH);
            outcome.Message.Append(". Delete it when no other tool is saving, then retry.");
        }
        return outcome;
    }
    ++progress.CompletedSteps;
    Report(callbacks, progress);
    return {};
}
} // namespace ludus::audio::source_import
