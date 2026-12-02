#include <ludus/localization/content/localized_content.hpp>

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <ludus/content/limits.h>

#include <string_view>

namespace ludus::localization
{
namespace detail
{
struct LocalizedContentIndex final
{
    foundation::parsing::JsonDocument Document;
    uint64 Revision{};
};
} // namespace detail

namespace
{
using foundation::Array;
using foundation::BorrowedView;
using foundation::Move;
using foundation::parsing::JsonLimits;
using foundation::parsing::JsonValue;
using foundation::parsing::ParseError;
using foundation::parsing::ParseStatus;

constexpr std::string_view INDEX_PATH = "localized-content.json";
constexpr uint64 INDEX_VERSION = 1;
constexpr usize MAX_ASSET_BYTES = usize{32} * 1024 * 1024;
constexpr std::string_view HEX_DIGITS = "0123456789abcdef";
constexpr uint8 HEX_BITS = 4;
constexpr uint8 HEX_MASK = 0x0f;

bool DoesDigestMatch(const content::Digest& digest, std::string_view expected) noexcept
{
    if (expected.size() != sizeof(digest.Data) * 2)
    {
        return false;
    }
    usize offset = 0;
    for (const uint8 byte : digest.Data)
    {
        if (expected[offset] != HEX_DIGITS[byte >> HEX_BITS] || expected[offset + 1] != HEX_DIGITS[byte & HEX_MASK])
        {
            return false;
        }
        offset += 2;
    }
    return true;
}

std::string_view GetKindLabel(LocalizedAssetKind kind) noexcept
{
    switch (kind)
    {
        case LocalizedAssetKind::AudioSource:
            return "audio-source";
        case LocalizedAssetKind::Image:
            return "image";
        case LocalizedAssetKind::Movie:
            return "movie";
        case LocalizedAssetKind::Font:
            return "font";
    }
    return {};
}

content::Status MapPreparationStatus(Status status) noexcept
{
    switch (status)
    {
        case Status::Ok:
            return content::Status::Ok;
        case Status::NotReady:
            return content::Status::Pending;
        case Status::Limit:
        case Status::BudgetExceeded:
            return content::Status::Limit;
        case Status::OutOfMemory:
            return content::Status::OutOfMemory;
        case Status::BackendUnavailable:
            return content::Status::Unsupported;
        default:
            return content::Status::Invalid;
    }
}

bool ReadRevision(JsonValue node, const char* field, uint64& outRevision) noexcept
{
    return node.Get(field).Integer(outRevision) == true && outRevision != 0;
}
} // namespace

content::Status
LocalizedContent::Open(std::string_view root, const content::Digest& expected, uint64 releaseRevision) noexcept
{
    if (releaseRevision == 0)
    {
        return content::Status::Invalid;
    }
    content::Bytes bytes;
    const content::Status read = content::ReadFile(root, INDEX_PATH, content::MAX_DOCUMENT_BYTES, bytes);
    if (read != content::Status::Ok)
    {
        return read;
    }
    if (content::Hash(bytes.Data()) != expected)
    {
        return content::Status::Conflict;
    }
    foundation::SharedPtr<detail::LocalizedContentIndex> candidate;
    if (foundation::TryMakeShared(foundation::GetSystemAllocationDomain(), candidate) !=
        foundation::OwnershipStatus::Ok)
    {
        return content::Status::OutOfMemory;
    }
    JsonLimits limits;
    limits.MaxInputBytes = content::MAX_DOCUMENT_BYTES;
    limits.MaxObjectMembers = foundation::parsing::MAX_JSON_OBJECT_MEMBERS;
    ParseError error;
    const ParseStatus parsed = candidate->Document.Read(bytes.String(), error, limits);
    if (parsed != ParseStatus::Ok)
    {
        if (parsed == ParseStatus::LimitExceeded)
        {
            return content::Status::Limit;
        }
        return parsed == ParseStatus::OutOfMemory ? content::Status::OutOfMemory : content::Status::Invalid;
    }
    const JsonValue index = candidate->Document.Root();
    uint64 version = 0;
    if (index.Fields({"version", "assets", "dialogue"}) == false || index.Get("version").Integer(version) == false ||
        index.Get("assets").Object() == false || index.Get("dialogue").Object() == false)
    {
        return content::Status::Invalid;
    }
    if (version != INDEX_VERSION)
    {
        return content::Status::Unsupported;
    }
    candidate->Revision = releaseRevision;
    mIndex = Move(candidate);
    return content::Status::Ok;
}

content::Status LocalizedContent::ReadAsset(std::string_view root,
                                            std::string_view identity,
                                            std::string_view locale,
                                            LocalizedAssetKind kind,
                                            content::Bytes& outBytes,
                                            LocalizedAssetRevision& outRevision) const& noexcept
{
    if (mIndex.Get() == nullptr || content::ValidId(identity) == false || locale.empty() == true)
    {
        return content::Status::Invalid;
    }
    const JsonValue asset = mIndex->Document.Root().Get("assets").Get(identity);
    const JsonValue variant = asset.Get("locales").Get(locale);
    if (variant.Valid() == false)
    {
        return content::Status::NotFound;
    }
    LocalizedAssetRevision selected;
    std::string_view kindLabel;
    std::string_view path;
    std::string_view digest;
    uint64 size = 0;
    if (asset.Get("kind").String(kindLabel) == false || kindLabel != GetKindLabel(kind) ||
        ReadRevision(variant, "revision", selected.Revision) == false ||
        variant.Get("locale").String(selected.ProviderLocale) == false || selected.ProviderLocale.empty() == true ||
        variant.Get("path").String(path) == false || variant.Get("sha256").String(digest) == false ||
        variant.Get("bytes").Integer(size) == false || size == 0 || size > MAX_ASSET_BYTES)
    {
        return content::Status::Invalid;
    }
    content::Bytes bytes;
    const content::Status read = content::ReadFile(root, path, static_cast<usize>(size), bytes);
    if (read != content::Status::Ok)
    {
        return read;
    }
    if (bytes.Data().size() != size || DoesDigestMatch(content::Hash(bytes.Data()), digest) == false)
    {
        return content::Status::Conflict;
    }
    outBytes = Move(bytes);
    outRevision = selected;
    return content::Status::Ok;
}

content::Status DialoguePlayback::BeginLine(const LocalizedContent& cooked,
                                            std::string_view root,
                                            std::string_view line,
                                            std::string_view voiceLocale,
                                            bool isVoiceEnabled,
                                            LocalizationContext& inoutSubtitles,
                                            uint64 viewRevision,
                                            const VisibleMessage& subtitle) noexcept
{
    if (mLine.Line.empty() == false)
    {
        return content::Status::Conflict;
    }
    if (cooked.mIndex.Get() == nullptr || content::ValidId(line) == false || viewRevision == 0)
    {
        return content::Status::Invalid;
    }
    LocalizationSnapshot published;
    const Status acquired = inoutSubtitles.AcquireSnapshot(published);
    if (acquired != Status::Ok)
    {
        return MapPreparationStatus(acquired);
    }
    if (published.GetReleaseRevision() != cooked.mIndex->Revision)
    {
        return content::Status::Conflict;
    }
    const JsonValue lines = cooked.mIndex->Document.Root().Get("dialogue");
    const JsonValue record = lines.Get(line);
    if (record.Valid() == false)
    {
        return content::Status::NotFound;
    }
    DialogueLineInfo selected;
    const JsonValue text = record.Get("subtitles").Get(published.GetLocale());
    std::string_view domain;
    std::string_view key;
    if (record.Get("id").String(selected.Line) == false || selected.Line != line ||
        record.Get("speaker").String(selected.Speaker) == false || content::ValidId(selected.Speaker) == false ||
        record.Get("domain").String(domain) == false || domain != subtitle.Descriptor.Key.Domain ||
        record.Get("key").String(key) == false || key != subtitle.Descriptor.Key.Key ||
        text.Get("locale").String(selected.SubtitleLocale) == false ||
        ReadRevision(text, "source_revision", selected.SubtitleSourceRevision) == false ||
        ReadRevision(text, "revision", selected.SubtitleRevision) == false)
    {
        return content::Status::Invalid;
    }
    content::Bytes voiceBytes;
    JsonValue cues;
    if (isVoiceEnabled == true)
    {
        std::string_view identity;
        if (record.Get("voice").String(identity) == false)
        {
            return content::Status::Invalid;
        }
        const content::Status read =
            cooked.ReadAsset(root, identity, voiceLocale, LocalizedAssetKind::AudioSource, voiceBytes, selected.Voice);
        if (read != content::Status::Ok)
        {
            return read;
        }
        const JsonValue voice = record.Get("voices").Get(voiceLocale);
        uint64 revision = 0;
        uint64 rate = 0;
        std::string_view provider;
        if (ReadRevision(voice, "revision", revision) == false || revision != selected.Voice.Revision ||
            voice.Get("locale").String(provider) == false || provider != selected.Voice.ProviderLocale ||
            ReadRevision(voice, "frames", selected.VoiceFrames) == false ||
            ReadRevision(voice, "rate", rate) == false || foundation::TryIntegerCast(rate, selected.VoiceRate) == false)
        {
            return content::Status::Invalid;
        }
        cues = record.Get("alignments").Get(selected.SubtitleLocale).Get(provider);
    }
    if (cues.Valid() == true && (cues.Array() == false || cues.Count() >= MAX_VISIBLE_MESSAGES))
    {
        return content::Status::Invalid;
    }
    Array<VisibleMessage> messages;
    Array<Cue> preparedCues;
    if (messages.TryAdd(subtitle) == false)
    {
        return content::Status::OutOfMemory;
    }
    uint64 previousEnd = 0;
    for (usize index = 0; index < cues.Count(); ++index)
    {
        const JsonValue cue = cues.At(index);
        Cue timing{};
        std::string_view cueKey;
        if (cue.Get("start").Integer(timing.Start) == false || cue.Get("end").Integer(timing.End) == false ||
            timing.Start < previousEnd || timing.End <= timing.Start || timing.End > selected.VoiceFrames ||
            cue.Get("key").String(cueKey) == false || content::ValidId(cueKey) == false)
        {
            return content::Status::Invalid;
        }
        if (preparedCues.TryAdd(timing) == false ||
            messages.TryAdd({MessageDescriptor({domain, cueKey}, {}), {}}) == false)
        {
            return content::Status::OutOfMemory;
        }
        previousEnd = timing.End;
    }
    LocalizationSnapshot prepared;
    const Status status =
        inoutSubtitles.PrepareActiveView(viewRevision,
                                         BorrowedView<const VisibleMessage>(messages.GetData(), messages.GetSize()),
                                         prepared);
    if (status != Status::Ok)
    {
        return MapPreparationStatus(status);
    }
    for (usize index = 0; index < prepared.GetMessageCount(); ++index)
    {
        ResolvedText value;
        if (prepared.GetText(index, value) != Status::Ok || value.ProviderLocale != selected.SubtitleLocale)
        {
            return content::Status::Conflict;
        }
    }
    selected.HasTimedCues = preparedCues.GetSize() != 0;
    mContent = cooked;
    mSubtitles = Move(prepared);
    mVoice = Move(voiceBytes);
    mCues = Move(preparedCues);
    mLine = selected;
    return content::Status::Ok;
}

DialogueLineInfo DialoguePlayback::GetLine() const& noexcept
{
    return mLine;
}

BorrowedView<const uint8> DialoguePlayback::GetVoiceBytes() const& noexcept
{
    return foundation::MakeBorrowedView(mVoice.Data());
}

Status DialoguePlayback::GetSubtitle(uint64 voiceFrame, ResolvedText& outText) const& noexcept
{
    if (mLine.Line.empty() == true)
    {
        return Status::NotReady;
    }
    for (usize index = 0; index < mCues.GetSize(); ++index)
    {
        const Cue& cue = mCues[index];
        if (voiceFrame >= cue.Start && voiceFrame < cue.End)
        {
            return mSubtitles.GetText(index + 1, outText);
        }
    }
    return mSubtitles.GetText(0, outText);
}

void DialoguePlayback::EndLine() noexcept
{
    mLine = {};
    mCues = {};
    mVoice = {};
    mSubtitles = {};
    mContent = {};
}
} // namespace ludus::localization
