#include "internal/environment_plan.h"
#include "internal/pack_json.h"

namespace ludus::content::environment_pack
{
namespace
{
constexpr usize DIGEST_BYTES = sizeof(content::Digest::Data);
constexpr uint32 HEX_DIGIT_BITS = 4;
constexpr uint32 HEX_DIGIT_MASK = (1U << HEX_DIGIT_BITS) - 1U;
constexpr uint8 HEX_LETTER_VALUE = 10;
constexpr std::string_view PROJECT_SOURCE = "project";
} // namespace

[[nodiscard]] DigestText FormatDigest(const content::Digest& digest) noexcept
{
    static constexpr std::string_view HEX = "0123456789abcdef";
    DigestText text{};
    for (const uint8 byte : digest.Data)
    {
        for (const uint32 digit : {static_cast<uint32>(byte) >> HEX_DIGIT_BITS, byte & HEX_DIGIT_MASK})
        {
            const foundation::StringStatus status = text.TryAppend(HEX.substr(digit, 1));
            static_cast<void>(status);
        }
    }
    return text;
}

[[nodiscard]] bool TryParseDigest(std::string_view text, content::Digest& outDigest) noexcept
{
    content::Digest digest{};
    if (text.size() != 2 * DIGEST_BYTES)
    {
        return false;
    }
    for (usize i = 0; i < text.size(); ++i)
    {
        const char character = text[i];
        const bool isDigit = character >= '0' && character <= '9';
        if (isDigit == false && (character < 'a' || character > 'f'))
        {
            return false;
        }
        const uint8 value = static_cast<uint8>(isDigit == true ? character - '0' : character - 'a' + HEX_LETTER_VALUE);
        digest.Data[i / 2] = static_cast<uint8>((digest.Data[i / 2] << HEX_DIGIT_BITS) | value);
    }
    outDigest = digest;
    return true;
}

namespace
{
[[nodiscard]] content::Digest HashBytes(const foundation::Array<uint8>& bytes) noexcept
{
    return content::Hash({bytes.GetData(), bytes.GetSize()});
}

[[nodiscard]] std::string_view GetSourceName(const EnvironmentPlan& plan, usize owner) noexcept
{
    return owner == PROJECT_OWNER ? PROJECT_SOURCE : plan.Packs[owner].GetManifest().Id.GetView();
}

void WriteDigest(CanonicalWriter& inoutWriter, std::string_view name, const content::Digest& digest) noexcept
{
    const DigestText text = FormatDigest(digest);
    inoutWriter.Member(name, text.GetView());
}

void WritePacks(const EnvironmentPlan& plan, CanonicalWriter& inoutWriter) noexcept
{
    inoutWriter.Key("packs");
    inoutWriter.BeginArray();
    for (const PackContents& pack : plan.Packs)
    {
        const PackVersionText version = FormatPackVersion(pack.GetManifest().Version);
        inoutWriter.BeginObject();
        inoutWriter.Member("id", pack.GetManifest().Id.GetView());
        inoutWriter.Member("version", version.GetView());
        WriteDigest(inoutWriter, "sha256", pack.PackDigest);
        inoutWriter.EndObject();
    }
    inoutWriter.EndArray();
}

void WriteBindings(const EnvironmentPlan& plan, CanonicalWriter& inoutWriter) noexcept
{
    inoutWriter.Key("bindings");
    inoutWriter.BeginArray();
    for (const EnvironmentBinding& binding : plan.Bindings)
    {
        inoutWriter.BeginObject();
        inoutWriter.Member("binding", binding.Name.GetView());
        inoutWriter.Member("source", GetSourceName(plan, binding.Provider));
        if (binding.Assets.IsEmpty() == false)
        {
            inoutWriter.Key("assets");
            inoutWriter.BeginArray();
            for (const BoundAsset& asset : binding.Assets)
            {
                inoutWriter.BeginObject();
                inoutWriter.Member("resource", asset.Resource.View());
                inoutWriter.Member("source", GetSourceName(plan, asset.Owner));
                if (asset.DistanceMetres > 0)
                {
                    inoutWriter.Key("distance_metres");
                    inoutWriter.Number(asset.DistanceMetres);
                }
                else
                {
                    inoutWriter.Key("weight");
                    inoutWriter.Integer(asset.Weight);
                }
                inoutWriter.EndObject();
            }
            inoutWriter.EndArray();
        }
        inoutWriter.EndObject();
    }
    inoutWriter.EndArray();
}

void WriteResources(const EnvironmentPlan& plan, CanonicalWriter& inoutWriter) noexcept
{
    inoutWriter.Key("resources");
    inoutWriter.BeginArray();
    for (usize pack = 0; pack < plan.Packs.GetSize(); ++pack)
    {
        for (const scene_cook::AssetClosureRecord& record : plan.Closures[pack])
        {
            inoutWriter.BeginObject();
            inoutWriter.Member("id", record.Resource.View());
            inoutWriter.Member("source", GetSourceName(plan, pack));
            WriteDigest(inoutWriter, "key", record.Key);
            WriteDigest(inoutWriter, "sha256", record.ContentDigest);
            inoutWriter.Key("bytes");
            inoutWriter.Integer(record.ByteCount);
            inoutWriter.EndObject();
        }
    }
    inoutWriter.EndArray();
    inoutWriter.Key("audio");
    inoutWriter.BeginArray();
    for (usize i = 0; i < plan.Audio.GetSize(); ++i)
    {
        inoutWriter.BeginObject();
        inoutWriter.Member("id", plan.Audio[i].Resource.Id.View());
        inoutWriter.Member("source", GetSourceName(plan, plan.AudioOwners[i]));
        inoutWriter.Member("path", plan.Audio[i].Resource.Path.View());
        WriteDigest(inoutWriter, "sha256", HashBytes(plan.Audio[i].Bytes));
        inoutWriter.EndObject();
    }
    inoutWriter.EndArray();
}

void WriteCredits(const EnvironmentPlan& plan, CanonicalWriter& inoutWriter) noexcept
{
    inoutWriter.Key("credits");
    inoutWriter.BeginArray();
    for (usize pack = 0; pack < plan.Packs.GetSize(); ++pack)
    {
        const EnvironmentPackManifest& manifest = plan.Packs[pack].GetManifest();
        for (usize i = 0; i < manifest.Credits.GetSize(); ++i)
        {
            const PackCredit& credit = manifest.Credits[i];
            if (IsCreditUsed(plan, pack, credit) == false)
            {
                continue;
            }
            inoutWriter.BeginObject();
            inoutWriter.Member("pack", manifest.Id.GetView());
            inoutWriter.Member("id", credit.Id.GetView());
            inoutWriter.Member("title", credit.Title.View());
            inoutWriter.Member("attribution", credit.Attribution.View());
            inoutWriter.Member("source", credit.Source.View());
            inoutWriter.Member("license", credit.License.View());
            inoutWriter.Member("redistribution", GetPackRedistributionName(credit.Redistribution));
            if (credit.Notice.Length > 0)
            {
                content::ResourcePath notice{};
                SetNoticePath(notice, manifest.Id, credit.Id);
                inoutWriter.Member("notice", notice.View());
            }
            if (credit.Redistribution == PackRedistribution::Restricted)
            {
                inoutWriter.Key("restricted_bindings");
                inoutWriter.BeginArray();
                for (const RestrictedBinding& restricted : plan.Restricted)
                {
                    if (restricted.Pack == pack && restricted.Credit == i)
                    {
                        inoutWriter.Text(restricted.Binding.GetView());
                    }
                }
                inoutWriter.EndArray();
            }
            inoutWriter.EndObject();
        }
    }
    inoutWriter.EndArray();
}

/// Read each object of an array member through a callable that takes (object) and returns whether it is valid.
template <typename ReadType>
[[nodiscard]] bool ReadObjects(parsing::JsonValue root, const char* member, const ReadType& read) noexcept
{
    const parsing::JsonValue array = root.Get(member);
    parsing::JsonArrayReader elements(array);
    bool isOk = array.Array();
    for (parsing::JsonValue element = elements.ReadNext(); element.Valid() == true && isOk == true;
         element = elements.ReadNext())
    {
        isOk = read(element);
    }
    return isOk;
}

[[nodiscard]] bool ReadDigest(parsing::JsonValue object, const char* member, content::Digest& outDigest) noexcept
{
    std::string_view text;
    return object.Get(member).String(text) == true && TryParseDigest(text, outDigest) == true;
}

template <usize CAPACITY>
[[nodiscard]] bool ReadText(parsing::JsonValue object, const char* member, content::Text<CAPACITY>& outText) noexcept
{
    std::string_view text;
    return object.Get(member).String(text) == true && outText.Set(text) == true;
}

[[nodiscard]] bool ReadLockEntries(parsing::JsonValue root, EnvironmentLock& outLock) noexcept
{
    return ReadObjects(root,
                       "resources",
                       [&](parsing::JsonValue value) noexcept {
                           scene_cook::AssetClosureRecord record{};
                           return ReadText(value, "id", record.Resource) == true &&
                                  ReadDigest(value, "key", record.Key) == true &&
                                  ReadDigest(value, "sha256", record.ContentDigest) == true &&
                                  value.Get("bytes").Integer(record.ByteCount) == true &&
                                  outLock.Resources.TryAdd(record) == true;
                       }) == true &&
           ReadObjects(root,
                       "audio",
                       [&](parsing::JsonValue value) noexcept {
                           LockedAudio audio{};
                           return ReadText(value, "id", audio.Resource) == true &&
                                  ReadText(value, "path", audio.Path) == true &&
                                  content::ValidPath(audio.Path.View()) == true &&
                                  ReadDigest(value, "sha256", audio.ContentDigest) == true &&
                                  outLock.Audio.TryAdd(audio) == true;
                       }) == true &&
           ReadObjects(root, "files", [&](parsing::JsonValue value) noexcept {
               LockedFile file{};
               return ReadText(value, "path", file.Path) == true && content::ValidPath(file.Path.View()) == true &&
                      ReadDigest(value, "sha256", file.ContentDigest) == true && outLock.Files.TryAdd(file) == true;
           }) == true;
}
} // namespace

PackStatus WriteLock(const EnvironmentPlan& plan,
                     const foundation::Array<EnvironmentOutputFile>& files,
                     foundation::Array<uint8>& outBytes) noexcept
{
    const auto write = [&](CanonicalWriter& inoutWriter) noexcept {
        inoutWriter.BeginObject();
        inoutWriter.Key("schema");
        inoutWriter.Integer(ENVIRONMENT_LOCK_SCHEMA_VERSION);
        inoutWriter.Member("profile", plan.Profile.GetView());
        if (plan.Recipe.IsEmpty() == false)
        {
            inoutWriter.Member("recipe", plan.Recipe.GetView());
            inoutWriter.Key("seed");
            inoutWriter.Integer(plan.Seed);
        }
        WritePacks(plan, inoutWriter);
        WriteBindings(plan, inoutWriter);
        WriteResources(plan, inoutWriter);
        WriteCredits(plan, inoutWriter);
        inoutWriter.Key("files");
        inoutWriter.BeginArray();
        for (const EnvironmentOutputFile& file : files)
        {
            inoutWriter.BeginObject();
            inoutWriter.Member("path", file.Path.View());
            WriteDigest(inoutWriter, "sha256", HashBytes(file.Bytes));
            inoutWriter.EndObject();
        }
        inoutWriter.EndArray();
        inoutWriter.EndObject();
    };
    return TryWriteCanonical(write, outBytes);
}

bool ReadLock(std::string_view text, EnvironmentLock& outLock, FindingCollector& inoutFindings) noexcept
{
    SourceReader reader(inoutFindings);
    parsing::JsonValue root;
    EnvironmentLock lock{};
    if (reader.ReadRoot(text, ENVIRONMENT_LOCK_SCHEMA_VERSION, root) == false)
    {
        return false;
    }
    if (ReadLockEntries(root, lock) == false)
    {
        inoutFindings.Reject(PackFindingCode::MalformedSource,
                             {ENVIRONMENT_DIRECTORY, "/", ENVIRONMENT_LOCK_FILE},
                             {"The lock file does not match its schema."},
                             {"Restore ", ENVIRONMENT_DIRECTORY, "/ from version control."});
        return false;
    }
    outLock.Resources.Swap(lock.Resources);
    outLock.Audio.Swap(lock.Audio);
    outLock.Files.Swap(lock.Files);
    return true;
}
} // namespace ludus::content::environment_pack
