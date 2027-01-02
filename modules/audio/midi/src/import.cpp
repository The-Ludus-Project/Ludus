#include "internal/bank.h"
#include "internal/recipe.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/audio/audio_source.h>
#include <ludus/audio/midi/import.h>
#include <ludus/content/limits.h>

// Implements docs/architecture/midi.md, "Reproducible publication". The shared
// SourceReplacement owns dependency checks and the catalog switch.
namespace ludus::audio::midi
{
namespace
{
using namespace internal;
using foundation::MakeBorrowedView;
using ludus::content::Bytes;
using ludus::content::Digest;
using ludus::content::ResourcePath;
using source_import::CandidateFile;
using source_import::ImportCallbacks;
using source_import::ImportOutcome;
using source_import::ImportStage;
using source_import::SourceReplacement;
using ContentStatus = ludus::content::Status;
/// Catalog path bytes before the sample path: "sources/midi/<key>/bank/".
constexpr std::string_view BANK_DIRECTORY = "bank/";
/// Audio, score, recipe and optional bank manifest.
constexpr usize MAX_FIXED_FILES = 4;

template <typename... Parts>
ImportOutcome Fail(ContentStatus status, ImportStage stage, Parts... parts) noexcept
{
    ImportOutcome outcome;
    outcome.Result = status;
    outcome.Stage = stage;
    (outcome.Message.Append(parts), ...);
    return outcome;
}

ContentStatus ConvertStatus(Status status) noexcept
{
    switch (status)
    {
        case Status::Ok:
            return ContentStatus::Ok;
        case Status::Unsupported:
            return ContentStatus::Unsupported;
        case Status::Limit:
            return ContentStatus::Limit;
        case Status::Cancelled:
            return ContentStatus::Cancelled;
        case Status::OutOfMemory:
            return ContentStatus::OutOfMemory;
        case Status::Malformed:
        case Status::Overflow:
            break;
    }
    return ContentStatus::Invalid;
}

void AppendLimits(const Diagnostic& diagnostic, ImportOutcome& inoutOutcome) noexcept
{
    inoutOutcome.Message.Append(diagnostic.Repair);
    if (diagnostic.Allowed != 0)
    {
        inoutOutcome.Message.Append(" Required ").AppendNumber(diagnostic.Required);
        inoutOutcome.Message.Append(", allowed ").AppendNumber(diagnostic.Allowed).Append(".");
    }
}

ImportOutcome DescribeScore(const Diagnostic& diagnostic, ImportStage stage) noexcept
{
    ImportOutcome outcome = Fail(ConvertStatus(diagnostic.Result), stage);
    if (diagnostic.Source.Track != MAX_TRACKS)
    {
        outcome.Message.Append("Track ").AppendNumber(diagnostic.Source.Track);
        outcome.Message.Append(", tick ").AppendNumber(diagnostic.Source.Tick);
        outcome.Message.Append(", byte ").AppendNumber(diagnostic.Source.ByteOffset).Append(". ");
    }
    AppendLimits(diagnostic, outcome);
    return outcome;
}

ImportOutcome DescribeBank(const Diagnostic& diagnostic, std::string_view name) noexcept
{
    ImportOutcome outcome = Fail(ConvertStatus(diagnostic.Result), ImportStage::Resolving, "Check ", name, " at row ");
    outcome.Message.AppendNumber(diagnostic.Source.Ordinal).Append(" or byte ");
    outcome.Message.AppendNumber(diagnostic.Source.ByteOffset).Append(". ");
    AppendLimits(diagnostic, outcome);
    return outcome;
}

ImportOutcome DescribeRender(const RenderReport& render, uint32 gain) noexcept
{
    ImportOutcome outcome = DescribeScore(render.Error, ImportStage::Rendering);
    if (render.Channel != 0)
    {
        outcome.Message.Append(" Channel ").AppendNumber(render.Channel);
        outcome.Message.Append(" uses bank ").AppendNumber(render.BankNumber);
        outcome.Message.Append(render.Channel == PERCUSSION_CHANNEL ? " drum key " : " program ");
        outcome.Message.AppendNumber(render.Number).Append(".");
    }
    if (render.SuggestedGain < gain)
    {
        outcome.Message.Append(" Peak ").AppendNumber(render.Peak);
        outcome.Message.Append(". Retry with gain ").AppendNumber(render.SuggestedGain).Append(".");
    }
    return outcome;
}

struct Snapshot final
{
    ResourcePath Path;
    Bytes Data;
};

/// Exact bytes used by this render. Source paths are Root plus Prefix plus the recorded path.
struct BankCapture final
{
    std::string_view Root;
    std::string_view Prefix;
    Bytes Manifest;
    foundation::Array<Snapshot> Samples;
    usize SampleBytes = 0;
};

bool JoinPath(std::string_view prefix, std::string_view path, ResourcePath& outPath) noexcept
{
    source_import::ImportMessage joined;
    joined.Append(prefix).Append(path);
    return joined.GetView().size() == prefix.size() + path.size() && outPath.Set(joined.GetView()) == true;
}

Diagnostic
LoadSnapshot(void* contextOrNull, std::string_view path, foundation::BorrowedView<const uint8>& outEncoded) noexcept
{
    BankCapture& capture = *static_cast<BankCapture*>(contextOrNull);
    usize index = 0;
    while (index < capture.Samples.GetSize() && capture.Samples[index].Path.View() < path)
    {
        ++index;
    }
    if (index == capture.Samples.GetSize() || capture.Samples[index].Path.View() != path)
    {
        ResourcePath file;
        Snapshot snapshot;
        if (JoinPath(capture.Prefix, path, file) == false || snapshot.Path.Set(path) == false ||
            ludus::content::ReadFile(capture.Root, file.View(), BROWSER_ENCODED_CAP_BYTES, snapshot.Data) !=
                ContentStatus::Ok)
        {
            return SAMPLE_UNREADABLE;
        }
        const usize size = snapshot.Data.Data().size();
        if (size > MAX_SNAPSHOT_BYTES - capture.SampleBytes)
        {
            return {Status::Limit,
                    {},
                    "Shorten the bank samples or encode them as FLAC so their files fit in one saved revision.",
                    capture.SampleBytes + size,
                    MAX_SNAPSHOT_BYTES};
        }
        if (capture.Samples.TryInsertAt(index, foundation::Move(snapshot)) == nullptr)
        {
            return {Status::OutOfMemory, {}, "Free memory and retry loading the bank."};
        }
        capture.SampleBytes += size;
    }
    outEncoded = MakeBorrowedView(std::span<const uint8>(capture.Samples[index].Data.Data()));
    return {};
}

/// One synchronous import. Owns every capture until the catalog switch finishes.
class Importer final
{
public:
    Importer(const ImportRequest& request, const ImportCallbacks& callbacks, ImportReport& outReport) noexcept
        : mRequest(request), mCallbacks(callbacks), mReport(outReport)
    {
    }
    [[nodiscard]] ImportOutcome Run() noexcept;

private:
    using Step = ImportOutcome (Importer::*)() noexcept;
    [[nodiscard]] ImportOutcome checkRequest() noexcept;
    [[nodiscard]] ImportOutcome resolveActive() noexcept;
    [[nodiscard]] ImportOutcome readActiveRecipe(std::string_view path) noexcept;
    [[nodiscard]] ImportOutcome captureScore() noexcept;
    [[nodiscard]] ImportOutcome captureBank() noexcept;
    [[nodiscard]] ImportOutcome checkSavedBank() const noexcept;
    [[nodiscard]] ImportOutcome render() noexcept;
    [[nodiscard]] ImportOutcome compareRenderer() noexcept;
    [[nodiscard]] ImportOutcome validate() noexcept;
    [[nodiscard]] ImportOutcome publish() noexcept;
    [[nodiscard]] ImportOutcome recheckInputs() const noexcept;
    [[nodiscard]] ImportOutcome describeDamage(std::string_view file) const noexcept;
    [[nodiscard]] bool addFile(std::string_view name, std::span<const uint8> data) noexcept;
    [[nodiscard]] bool isSavedScore() const noexcept
    {
        return mRequest.Score.empty();
    }
    [[nodiscard]] bool isSavedBank() const noexcept
    {
        return mRequest.Bank.empty() == true && mReport.HasPrevious == true;
    }
    [[nodiscard]] bool isSelfContained() const noexcept
    {
        return isSavedScore() == false && mRequest.Bank.empty() == false && mRequest.HasGain == true;
    }
    [[nodiscard]] bool isStarterBank() const noexcept
    {
        return mReport.Settings.IsStarterBank;
    }
    [[nodiscard]] Cancellation getCancellation() const noexcept
    {
        return { .IsRequestedOrNull = mCallbacks.IsCancelledOrNull, .ContextOrNull = mCallbacks.ContextOrNull };
    }
    void reportStage(ImportStage stage, uint32 completedSteps) const noexcept
    {
        if (mCallbacks.ReportProgressOrNull != nullptr)
        {
            mCallbacks.ReportProgressOrNull(mCallbacks.ContextOrNull,
                                            { .Stage = stage, .CompletedSteps = completedSteps, .TotalSteps = 1 });
        }
    }

    const ImportRequest& mRequest;
    const ImportCallbacks& mCallbacks;
    ImportReport& mReport;
    SourceReplacement mReplacement;
    ResourcePath mActiveDirectory;
    ResourcePath mActiveBankDirectory;
    ResourcePath mDirectory;
    Bytes mScoreBytes;
    BankCapture mBankCapture;
    Score mScore;
    Bank mBank;
    foundation::Array<uint8> mWav;
    foundation::Array<CandidateFile> mFiles;
};

ImportOutcome Importer::Run() noexcept
{
    constexpr usize STEP_COUNT = 8;
    constexpr foundation::StaticArray<Step, STEP_COUNT> STEPS{{&Importer::checkRequest,
                                                               &Importer::resolveActive,
                                                               &Importer::captureScore,
                                                               &Importer::captureBank,
                                                               &Importer::render,
                                                               &Importer::compareRenderer,
                                                               &Importer::validate,
                                                               &Importer::publish}};
    for (const Step step : STEPS)
    {
        ImportOutcome outcome = (this->*step)();
        if (outcome.Result != ContentStatus::Ok)
        {
            return outcome;
        }
    }
    return {};
}

ImportOutcome Importer::checkRequest() noexcept
{
    constexpr ImportStage STAGE = ImportStage::Reading;
    reportStage(STAGE, 0);
    if (mRequest.Project.empty() == true || mRequest.Project.size() > ludus::content::MAX_ROOT_BYTES)
    {
        return Fail(ContentStatus::Invalid, STAGE, "Choose an existing project directory.");
    }
    if (mRequest.HasGain == true && mRequest.Gain > UNITY_GAIN)
    {
        return Fail(ContentStatus::Invalid, STAGE, "Choose an integer master gain from 0 to 1000.");
    }
    return {};
}

ImportOutcome Importer::describeDamage(std::string_view file) const noexcept
{
    return Fail(ContentStatus::Invalid,
                ImportStage::Resolving,
                "The saved revision ",
                mActiveDirectory.View(),
                " is incomplete or changed. Restore ",
                file,
                " from source control, or supply the score, bank and gain to replace the revision.");
}

ImportOutcome Importer::readActiveRecipe(std::string_view path) noexcept
{
    const usize separator = path.rfind('/');
    const std::string_view directory = path.substr(0, separator + 1);
    Bytes bytes;
    ResourcePath file;
    Recipe recipe;
    if (mActiveDirectory.Set(directory) == false || path.substr(separator + 1) != MIX_FILE ||
        JoinPath(directory, BANK_DIRECTORY, mActiveBankDirectory) == false ||
        JoinPath(directory, RECIPE_FILE, file) == false ||
        ludus::content::ReadFile(mRequest.Content, file.View(), ludus::content::MAX_DOCUMENT_BYTES, bytes) !=
            ContentStatus::Ok)
    {
        return describeDamage(RECIPE_FILE);
    }
    const ContentStatus read = ReadRecipe(bytes.String(), recipe);
    if (read == ContentStatus::Unsupported)
    {
        return Fail(read,
                    ImportStage::Resolving,
                    file.View(),
                    " uses a recipe schema that this version cannot read. Update Ludus and retry.");
    }
    ResourcePath expected;
    const DigestText key = FormatDigest(ComputeRecipeKey(recipe));
    if (read != ContentStatus::Ok || JoinPath(source_import::MIDI_SOURCE_DIRECTORY, key.View(), expected) == false ||
        directory.substr(0, separator) != expected.View())
    {
        return describeDamage(RECIPE_FILE);
    }
    mReport.Previous = foundation::Move(recipe);
    mReport.HasPrevious = true;
    return {};
}

ImportOutcome Importer::resolveActive() noexcept
{
    constexpr ImportStage STAGE = ImportStage::Resolving;
    reportStage(STAGE, 0);
    ImportOutcome outcome = mReplacement.Begin(mRequest.Content,
                                               mRequest.Id,
                                               source_import::SourceOrigin::Midi,
                                               mRequest.ExpectedCatalogOrNull);
    if (outcome.Result != ContentStatus::Ok)
    {
        return outcome;
    }
    const ludus::content::Resource* activeOrNull = mReplacement.FindActive();
    if (activeOrNull != nullptr)
    {
        outcome = readActiveRecipe(activeOrNull->Path.View());
        if (outcome.Result != ContentStatus::Ok && isSelfContained() == false)
        {
            return outcome;
        }
    }
    else if (isSavedScore() == true)
    {
        return Fail(ContentStatus::NotFound,
                    STAGE,
                    mRequest.Id,
                    " has no saved recipe. Supply a MIDI file to import it.");
    }
    mReport.Settings.Gain = mRequest.HasGain == true      ? mRequest.Gain
                            : mReport.HasPrevious == true ? mReport.Previous.Gain
                                                          : UNITY_GAIN;
    mReport.Settings.IsStarterBank = isSavedBank() == true
                                         ? mReport.Previous.IsStarterBank
                                         : mRequest.Bank.empty() == true || mRequest.Bank == STARTER_BANK_NAME;
    return {};
}

ImportOutcome Importer::captureScore() noexcept
{
    constexpr ImportStage STAGE = ImportStage::Reading;
    ResourcePath saved;
    if (isSavedScore() == true)
    {
        if (JoinPath(mActiveDirectory.View(), SCORE_FILE, saved) == false ||
            ludus::content::ReadFile(mRequest.Content, saved.View(), MAX_FILE_BYTES, mScoreBytes) !=
                ContentStatus::Ok ||
            ludus::content::Hash(mScoreBytes.Data()) != mReport.Previous.Score)
        {
            return describeDamage(SCORE_FILE);
        }
    }
    else
    {
        const ContentStatus read =
            ludus::content::ReadFile(mRequest.Project, mRequest.Score, MAX_FILE_BYTES, mScoreBytes);
        if (read != ContentStatus::Ok)
        {
            ImportOutcome outcome = Fail(read, STAGE, "Cannot read ", mRequest.Score);
            outcome.Message.Append(". Choose a project-relative MIDI file of at most ").AppendNumber(MAX_FILE_BYTES);
            outcome.Message.Append(" bytes.");
            return outcome;
        }
    }
    mReport.Settings.Score = ludus::content::Hash(mScoreBytes.Data());
    const Diagnostic diagnostic =
        ReadScore(MakeBorrowedView(std::span<const uint8>(mScoreBytes.Data())), mScore, getCancellation());
    return diagnostic.Result == Status::Ok ? ImportOutcome{} : DescribeScore(diagnostic, STAGE);
}

ImportOutcome Importer::checkSavedBank() const noexcept
{
    const Recipe& previous = mReport.Previous;
    const Recipe& settings = mReport.Settings;
    bool isIntact = settings.Bank == previous.Bank && settings.Samples.GetSize() == previous.Samples.GetSize();
    for (usize i = 0; isIntact == true && i < settings.Samples.GetSize(); ++i)
    {
        isIntact = settings.Samples[i].Path.View() == previous.Samples[i].Path.View() &&
                   settings.Samples[i].Revision == previous.Samples[i].Revision;
    }
    return isIntact == true ? ImportOutcome{} : describeDamage(BANK_DIRECTORY);
}

ImportOutcome Importer::captureBank() noexcept
{
    constexpr ImportStage STAGE = ImportStage::Resolving;
    Recipe& settings = mReport.Settings;
    if (isStarterBank() == true)
    {
        const Diagnostic diagnostic = MakeStarterBank(mBank);
        if (diagnostic.Result != Status::Ok)
        {
            return DescribeBank(diagnostic, STARTER_BANK_NAME);
        }
        settings.Bank = HashStarterBank(mBank);
        return {};
    }
    const bool isSaved = isSavedBank();
    ResourcePath manifest;
    const bool hasPath =
        isSaved == true ? JoinPath(mActiveDirectory.View(), BANK_FILE, manifest) : manifest.Set(mRequest.Bank);
    mBankCapture.Root = isSaved == true ? mRequest.Content : mRequest.Project;
    mBankCapture.Prefix = isSaved == true ? mActiveBankDirectory.View() : std::string_view{};
    const ContentStatus read = hasPath == true ? ludus::content::ReadFile(mBankCapture.Root,
                                                                          manifest.View(),
                                                                          ludus::content::MAX_DOCUMENT_BYTES,
                                                                          mBankCapture.Manifest)
                                               : ContentStatus::Invalid;
    if (read != ContentStatus::Ok)
    {
        return isSaved == true ? describeDamage(BANK_FILE)
                               : Fail(read,
                                      STAGE,
                                      "Cannot read bank ",
                                      mRequest.Bank,
                                      ". Choose starter-v1 or a project-relative bank JSON file.");
    }
    settings.Bank = ludus::content::Hash(mBankCapture.Manifest.Data());
    if (isSaved == true && settings.Bank != mReport.Previous.Bank)
    {
        return describeDamage(BANK_FILE);
    }
    const Diagnostic diagnostic = ReadBankFrom({ .ContextOrNull = &mBankCapture, .Load = LoadSnapshot },
                                               MakeBorrowedView(std::span<const uint8>(mBankCapture.Manifest.Data())),
                                               mBank,
                                               getCancellation());
    if (diagnostic.Result != Status::Ok)
    {
        return DescribeBank(diagnostic, manifest.View());
    }
    if (settings.Samples.TryEnsureCapacity(mBankCapture.Samples.GetSize()) == false)
    {
        return Fail(ContentStatus::OutOfMemory, STAGE, "Free memory and retry loading the bank.");
    }
    for (const Snapshot& snapshot : mBankCapture.Samples)
    {
        settings.Samples.Add({ .Path = snapshot.Path, .Revision = ludus::content::Hash(snapshot.Data.Data()) });
    }
    return isSaved == true ? checkSavedBank() : ImportOutcome{};
}

ImportOutcome Importer::render() noexcept
{
    constexpr ImportStage STAGE = ImportStage::Rendering;
    reportStage(STAGE, 0);
    Recipe& settings = mReport.Settings;
    mReport.Render = RenderScore(mScore, mBank, mWav, { .Gain = settings.Gain }, getCancellation());
    if (mReport.Render.Error.Result != Status::Ok)
    {
        return DescribeRender(mReport.Render, settings.Gain);
    }
    settings.Frames = mReport.Render.Frames;
    settings.Wav = ludus::content::Hash(foundation::MakeSpan(mWav));
    mReport.IsReproduced = mReport.HasPrevious == true && settings.Wav == mReport.Previous.Wav;
    mReport.Key = ComputeRecipeKey(settings);
    ResourcePath revision;
    const DigestText key = FormatDigest(mReport.Key);
    if (JoinPath(source_import::MIDI_SOURCE_DIRECTORY, key.View(), revision) == false ||
        JoinPath(revision.View(), "/", mDirectory) == false ||
        JoinPath(mDirectory.View(), MIX_FILE, mReport.Path) == false)
    {
        return Fail(ContentStatus::Limit, STAGE, "The revision path exceeds the Content path limit.");
    }
    reportStage(STAGE, 1);
    return {};
}

ImportOutcome Importer::compareRenderer() noexcept
{
    const Recipe& previous = mReport.Previous;
    const Recipe& settings = mReport.Settings;
    const bool hasSameInputs =
        previous.Score == settings.Score && previous.Gain == settings.Gain && isSavedBank() == true;
    const bool isUnexplained = hasSameInputs == true && mReport.IsReproduced == false;
    if (mReport.HasPrevious == false || mRequest.ShouldAcceptRenderer == true || mRequest.IsDryRun == true ||
        (previous.Renderer == settings.Renderer && isUnexplained == false))
    {
        return {};
    }
    ImportOutcome outcome = Fail(ContentStatus::Conflict, ImportStage::Rendering, mRequest.Id);
    outcome.Message.Append(" was saved by renderer ").AppendNumber(previous.Renderer);
    outcome.Message.Append(" with ").AppendNumber(previous.Frames).Append(" frames. Renderer ");
    outcome.Message.AppendNumber(settings.Renderer).Append(" produces ").AppendNumber(settings.Frames);
    outcome.Message.Append(mReport.IsReproduced == true ? " frames with identical audio."
                                                        : " frames with different audio.");
    outcome.Message.Append(" The active source stays in use. Listen to both renders, then retry and accept the new "
                           "renderer (--accept-renderer).");
    return outcome;
}

ImportOutcome Importer::validate() noexcept
{
    SourceInfo info;
    if (InspectSource(foundation::MakeSpan(mWav), SourceFormat::Wav, info) != audio::Status::Ok ||
        info.Frames != mReport.Settings.Frames || info.SampleRate != DEFAULT_SAMPLE_RATE)
    {
        return Fail(ContentStatus::Invalid,
                    ImportStage::Validating,
                    "The rendered WAV failed inspection. Report this score as a renderer defect.");
    }
    return mReplacement.Validate(info, mCallbacks);
}

ImportOutcome Importer::recheckInputs() const noexcept
{
    constexpr ImportStage STAGE = ImportStage::Checking;
    const auto hasChanged = [this](std::string_view path, usize maximum, std::span<const uint8> captured) noexcept {
        Bytes current;
        return ludus::content::ReadFile(mRequest.Project, path, maximum, current) != ContentStatus::Ok ||
               ludus::content::Hash(current.Data()) != ludus::content::Hash(captured);
    };
    if (isSavedScore() == false && hasChanged(mRequest.Score, MAX_FILE_BYTES, mScoreBytes.Data()) == true)
    {
        return Fail(ContentStatus::Conflict, STAGE, mRequest.Score, " changed during the import. Retry.");
    }
    if (isStarterBank() == true || isSavedBank() == true)
    {
        return {};
    }
    if (hasChanged(mRequest.Bank, ludus::content::MAX_DOCUMENT_BYTES, mBankCapture.Manifest.Data()) == true)
    {
        return Fail(ContentStatus::Conflict, STAGE, mRequest.Bank, " changed during the import. Retry.");
    }
    for (const Snapshot& sample : mBankCapture.Samples)
    {
        if (hasChanged(sample.Path.View(), BROWSER_ENCODED_CAP_BYTES, sample.Data.Data()) == true)
        {
            return Fail(ContentStatus::Conflict, STAGE, sample.Path.View(), " changed during the import. Retry.");
        }
    }
    return {};
}

bool Importer::addFile(std::string_view name, std::span<const uint8> data) noexcept
{
    CandidateFile file;
    file.Data = data;
    return JoinPath(mDirectory.View(), name, file.Path) == true && mFiles.TryAdd(file) == true;
}

ImportOutcome Importer::publish() noexcept
{
    constexpr ImportStage STAGE = ImportStage::Publishing;
    Bytes recipe;
    const ContentStatus written = WriteRecipe(mReport.Settings, recipe);
    if (written != ContentStatus::Ok)
    {
        return Fail(written, STAGE, "Cannot encode the recipe within the Content document limit.");
    }
    bool isComplete = mFiles.TryEnsureCapacity(mBankCapture.Samples.GetSize() + MAX_FIXED_FILES) == true &&
                      addFile(MIX_FILE, foundation::MakeSpan(mWav)) == true &&
                      addFile(SCORE_FILE, mScoreBytes.Data()) == true &&
                      (isStarterBank() == true || addFile(BANK_FILE, mBankCapture.Manifest.Data()) == true);
    ResourcePath bankDirectory;
    isComplete = isComplete == true && JoinPath(mDirectory.View(), BANK_DIRECTORY, bankDirectory) == true;
    for (const Snapshot& sample : mBankCapture.Samples)
    {
        CandidateFile file;
        file.Data = sample.Data.Data();
        if (JoinPath(bankDirectory.View(), sample.Path.View(), file.Path) == false)
        {
            return Fail(ContentStatus::Limit, STAGE, "Shorten the sample path ", sample.Path.View(), " and retry.");
        }
        isComplete = isComplete == true && mFiles.TryAdd(file) == true;
    }
    // The recipe marks completion, so it goes last.
    if (isComplete == false || addFile(RECIPE_FILE, recipe.Data()) == false)
    {
        return Fail(ContentStatus::OutOfMemory, STAGE, "Free memory and retry the import.");
    }
    if (mRequest.IsDryRun == true)
    {
        return {};
    }
    struct HookContext final
    {
        const Importer& Owner;
        const ImportCallbacks& User;
    } context{ .Owner = *this, .User = mCallbacks };
    ImportCallbacks hooks;
    hooks.ContextOrNull = &context;
    hooks.IsCancelledOrNull = [](void* inputOrNull) noexcept {
        const ImportCallbacks& user = static_cast<const HookContext*>(inputOrNull)->User;
        return user.IsCancelledOrNull != nullptr && user.IsCancelledOrNull(user.ContextOrNull) == true;
    };
    hooks.ReportProgressOrNull = [](void* inputOrNull, const source_import::ImportProgress& progress) noexcept {
        const ImportCallbacks& user = static_cast<const HookContext*>(inputOrNull)->User;
        if (user.ReportProgressOrNull != nullptr)
        {
            user.ReportProgressOrNull(user.ContextOrNull, progress);
        }
    };
    hooks.RecheckInputsOrNull = [](void* inputOrNull) noexcept {
        const HookContext& hook = *static_cast<const HookContext*>(inputOrNull);
        ImportOutcome outcome;
        if (hook.User.RecheckInputsOrNull != nullptr)
        {
            outcome = hook.User.RecheckInputsOrNull(hook.User.ContextOrNull);
        }
        return outcome.Result == ContentStatus::Ok ? hook.Owner.recheckInputs() : outcome;
    };
    hooks.TryBeginPublicationOrNull = [](void* inputOrNull) noexcept {
        const ImportCallbacks& user = static_cast<const HookContext*>(inputOrNull)->User;
        return user.TryBeginPublicationOrNull == nullptr || user.TryBeginPublicationOrNull(user.ContextOrNull) == true;
    };
    return mReplacement.Publish(foundation::MakeSpan(mFiles), 0, hooks);
}
} // namespace

ImportReport ImportScore(const ImportRequest& request, const ImportCallbacks& callbacks) noexcept
{
    ImportReport report;
    Importer importer(request, callbacks, report);
    report.Outcome = importer.Run();
    return report;
}
} // namespace ludus::audio::midi
