#include "internal/pack_audio.h"

#include "internal/pack_contents.h"

#include <ludus/audio/content/definitions.h>
#include <ludus/audio/content/music_score.h>

#include <utility>

namespace ludus::content::environment_pack
{
namespace
{
/// Folder of installed pack audio below the project's content folder.
constexpr std::string_view INSTALLED_PREFIX = "environment-packs/";

class AudioClosure final
{
public:
    AudioClosure(std::string_view root,
                 const PackIdentifier& pack,
                 const content::Catalog& catalog,
                 const PackAudio& cue,
                 foundation::Array<EnvironmentAudioResource>& inoutResources,
                 FindingCollector& inoutFindings) noexcept
        : mRoot(root), mPack(pack), mCatalog(catalog), mCue(cue), mResources(inoutResources), mFindings(inoutFindings)
    {
    }

    [[nodiscard]] bool Collect() noexcept
    {
        const content::Resource* resourceOrNull = mCatalog.Find(mCue.Resource.View());
        const bool isMusic = resourceOrNull != nullptr && resourceOrNull->Type == content::Kind::Music;
        return visit(mCue.Resource.View(), isMusic == true ? content::Kind::Music : content::Kind::Sound);
    }

private:
    [[nodiscard]] bool rejectDefinition(std::string_view id, std::string_view field) noexcept
    {
        mFindings.Reject(PackFindingCode::MalformedSource,
                         {"audio/", mCue.Id},
                         {"The audio definition ", id, " is invalid at '", field, "'."},
                         {"Open the definition in Audio content, correct it and save."});
        return false;
    }

    /// Copy a resource of the expected kind and visit what its definition references. The kinds descend from music to
    /// sound to source, so a definition cannot reference itself.
    [[nodiscard]] bool visit(std::string_view id, content::Kind expected) noexcept
    {
        const content::Resource* resourceOrNull = mCatalog.Find(id);
        content::Bytes bytes;
        if (resourceOrNull == nullptr)
        {
            mFindings.Reject(PackFindingCode::MissingReference,
                             {"audio/", mCue.Id},
                             {id, " is not in ", CONTENT_CATALOG_FILE, "."},
                             {"Add the audio resource to the catalog, or bind an existing one."});
            return false;
        }
        if (resourceOrNull->Type != expected)
        {
            mFindings.Reject(
                PackFindingCode::IncompatibleAsset,
                {"audio/", mCue.Id},
                {id, " is not ", expected == content::Kind::AudioSource ? "an audio source." : "a sound or music."},
                {"Reference a resource of that kind from the same catalog."});
            return false;
        }
        foundation::String path;
        if (TryJoin(path, {CONTENT_PREFIX, resourceOrNull->Path}) == false)
        {
            mFindings.FailAllocation();
            return false;
        }
        if (content::ReadFile(mRoot, path.GetView(), content::MAX_SAVE_BYTES, bytes) != content::Status::Ok)
        {
            mFindings.Reject(PackFindingCode::CorruptAsset,
                             {"audio/", mCue.Id},
                             {"Cannot read ", path.GetView(), " of ", id, "."},
                             {"Restore the file; pack audio files hold at most 32 MiB."});
            return false;
        }
        return add(*resourceOrNull, bytes) == true && visitReferences(*resourceOrNull, bytes) == true;
    }

    [[nodiscard]] bool add(const content::Resource& resource, const content::Bytes& bytes) noexcept
    {
        const std::span<const uint8> data = bytes.Data();
        for (const EnvironmentAudioResource& existing : mResources)
        {
            if (existing.Resource.Id.View() != resource.Id.View())
            {
                continue;
            }
            if (content::Hash(data) == content::Hash({existing.Bytes.GetData(), existing.Bytes.GetSize()}))
            {
                return true;
            }
            mFindings.Reject(PackFindingCode::DuplicateIdentifier,
                             {"audio/", mCue.Id},
                             {"Two selected packs hold different audio under ", resource.Id, "."},
                             {"Rename the audio resource in one pack."});
            return false;
        }
        EnvironmentAudioResource item{};
        foundation::String path;
        item.Resource = resource;
        if (TryJoin(path, {INSTALLED_PREFIX, mPack, "/", resource.Path}) == false ||
            item.Bytes.TryAddRange({data.data(), data.size()}) == false)
        {
            mFindings.FailAllocation();
            return false;
        }
        if (item.Resource.Path.Set(path.GetView()) == false)
        {
            mFindings.Reject(PackFindingCode::InvalidValue,
                             {"audio/", mCue.Id},
                             {"The installed path of ", resource.Id, " is too long."},
                             {"Shorten the file's path in the pack."});
            return false;
        }
        if (mResources.TryAdd(std::move(item)) == false)
        {
            mFindings.FailAllocation();
            return false;
        }
        return true;
    }

    [[nodiscard]] bool visitReferences(const content::Resource& resource, const content::Bytes& bytes) noexcept
    {
        content::Diagnostic diagnostic{};
        if (resource.Type == content::Kind::Sound)
        {
            audio::content::Sound sound{};
            if (audio::content::ReadSound(bytes.String(), sound, diagnostic) != content::Status::Ok)
            {
                return rejectDefinition(resource.Id.View(), diagnostic.Field);
            }
            for (usize i = 0; i < sound.VariationCount; ++i)
            {
                if (visit(sound.Variations[i].View(), content::Kind::AudioSource) == false)
                {
                    return false;
                }
            }
            return true;
        }
        if (resource.Type != content::Kind::Music)
        {
            return true;
        }
        if (audio::content::IsDynamicMusicDocument(bytes.String()) == true)
        {
            return visitScore(resource, bytes);
        }
        audio::content::Music music{};
        return audio::content::ReadMusic(bytes.String(), music, diagnostic) == content::Status::Ok
                   ? visit(music.Source.View(), content::Kind::AudioSource)
                   : rejectDefinition(resource.Id.View(), diagnostic.Field);
    }

    [[nodiscard]] bool visitScore(const content::Resource& resource, const content::Bytes& bytes) noexcept
    {
        content::Diagnostic diagnostic{};
        // A score holds every section, state and transition inline, so keep it off the stack.
        foundation::Array<audio::content::MusicScore> storage;
        if (storage.TryResize(1) == false)
        {
            mFindings.FailAllocation();
            return false;
        }
        audio::content::MusicScore& score = storage[0];
        if (audio::content::ReadMusicScore(bytes.String(), score, diagnostic) != content::Status::Ok)
        {
            return rejectDefinition(resource.Id.View(), diagnostic.Field);
        }
        for (usize section = 0; section < score.SectionCount; ++section)
        {
            for (usize layer = 0; layer < score.Sections[section].LayerCount; ++layer)
            {
                if (visit(score.Sections[section].Layers[layer].Source.View(), content::Kind::AudioSource) == false)
                {
                    return false;
                }
            }
        }
        for (usize stinger = 0; stinger < score.StingerCount; ++stinger)
        {
            if (visit(score.Stingers[stinger].Sound.View(), content::Kind::Sound) == false)
            {
                return false;
            }
        }
        return true;
    }

    std::string_view mRoot;
    const PackIdentifier& mPack;
    const content::Catalog& mCatalog;
    const PackAudio& mCue;
    foundation::Array<EnvironmentAudioResource>& mResources;
    FindingCollector& mFindings;
};
} // namespace

bool ReadAudioClosure(std::string_view root,
                      const PackIdentifier& pack,
                      const content::Catalog& catalog,
                      const PackAudio& cue,
                      foundation::Array<EnvironmentAudioResource>& inoutResources,
                      FindingCollector& inoutFindings) noexcept
{
    AudioClosure closure(root, pack, catalog, cue, inoutResources, inoutFindings);
    return closure.Collect();
}
} // namespace ludus::content::environment_pack
