#include "internal/recipe.h"
#include "internal/bank.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/audio/midi/import.h>
#include <ludus/content/json.h>
#include <ludus/content/limits.h>

namespace ludus::audio::midi
{
namespace
{
using namespace internal;
using ludus::content::Digest;
using ludus::content::JsonValue;
using ContentStatus = ludus::content::Status;
constexpr std::string_view KEY_DOMAIN = "ludus-midi-recipe";
constexpr std::string_view STARTER_DOMAIN = "ludus-midi-starter-bank";
constexpr std::string_view PROJECT_BANK_NAME = "project";
constexpr std::string_view HEX_DIGITS = "0123456789abcdef";
constexpr uint32 HEX_DIGIT_BITS = 4;
constexpr uint8 HEX_DIGIT_MASK = 15;
/// Bit i selects channel i + 1. Version 1 renders the full mix.
constexpr uint64 ALL_CHANNELS = (uint64{1} << CHANNEL_COUNT) - 1;
constexpr uint64 OVERRIDE_COUNT = 0;
constexpr uint64 OUTPUT_CHANNELS = 2;
constexpr uint64 OUTPUT_BITS = 16;

/// Hash fields unambiguously: integers as eight little-endian bytes, text and digests after their length.
class FieldHasher final
{
public:
    void AddInteger(uint64 value) noexcept
    {
        foundation::StaticArray<uint8, sizeof(uint64)> bytes{};
        mIsOk = mIsOk == true && foundation::TryWriteLittleEndian(value, {bytes.GetData(), bytes.GetSize()}) == true &&
                mHasher.Add({bytes.GetData(), bytes.GetSize()}) == true;
    }
    void AddBytes(std::span<const uint8> bytes) noexcept
    {
        AddInteger(bytes.size());
        mIsOk = mIsOk == true && mHasher.Add(bytes) == true;
    }
    void AddText(std::string_view text) noexcept
    {
        AddBytes({reinterpret_cast<const uint8*>(text.data()), text.size()});
    }
    void AddDigest(const Digest& digest) noexcept
    {
        AddBytes(digest.Data);
    }
    [[nodiscard]] Digest Finish() const noexcept
    {
        // The bounded inputs stay far below the SHA-256 message limit.
        LUDUS_ASSERT(mIsOk == true);
        return mHasher.Finish();
    }

private:
    ludus::content::Hasher mHasher;
    bool mIsOk = true;
};

bool ReadDigit(char character, uint8& outValue) noexcept
{
    const usize position = HEX_DIGITS.find(character);
    outValue = static_cast<uint8>(position);
    return position != std::string_view::npos;
}

bool ReadDigest(JsonValue value, Digest& outDigest) noexcept
{
    std::string_view text;
    if (value.String(text) == false || text.size() != DIGEST_TEXT_BYTES)
    {
        return false;
    }
    for (usize i = 0; i < sizeof(outDigest.Data); ++i)
    {
        uint8 high = 0;
        uint8 low = 0;
        if (ReadDigit(text[2 * i], high) == false || ReadDigit(text[2 * i + 1], low) == false)
        {
            return false;
        }
        outDigest.Data[i] = static_cast<uint8>((high << HEX_DIGIT_BITS) | low);
    }
    return true;
}

bool IsInteger(JsonValue value, uint64 expected) noexcept
{
    uint64 number = 0;
    return value.Integer(number) == true && number == expected;
}

bool ReadSamples(JsonValue rows, foundation::Array<RecipeSample>& outSamples) noexcept
{
    if (rows.Array() == false || rows.Count() > MAX_PATCHES || outSamples.TryResize(rows.Count()) == false)
    {
        return false;
    }
    for (usize i = 0; i < rows.Count(); ++i)
    {
        std::string_view path;
        const JsonValue row = rows.At(i);
        if (row.Fields({"path", "sha256"}) == false || row.Get("path").String(path) == false ||
            ludus::content::ValidPath(path) == false || outSamples[i].Path.Set(path) == false ||
            ReadDigest(row.Get("sha256"), outSamples[i].Revision) == false ||
            (i != 0 && outSamples[i - 1].Path.View() >= path))
        {
            return false;
        }
    }
    return true;
}

void WriteDigest(ludus::content::JsonWriter& inoutWriter, const Digest& digest) noexcept
{
    inoutWriter.String(FormatDigest(digest).View());
}
} // namespace

DigestText internal::FormatDigest(const Digest& digest) noexcept
{
    foundation::StaticArray<char, DIGEST_TEXT_BYTES> text{};
    for (usize i = 0; i < sizeof(digest.Data); ++i)
    {
        text[2 * i] = HEX_DIGITS[digest.Data[i] >> HEX_DIGIT_BITS];
        text[2 * i + 1] = HEX_DIGITS[digest.Data[i] & HEX_DIGIT_MASK];
    }
    DigestText result;
    (void)result.Set({text.GetData(), text.GetSize()});
    return result;
}

Digest internal::HashStarterBank(const Bank& bank) noexcept
{
    FieldHasher hasher;
    hasher.AddText(STARTER_DOMAIN);
    hasher.AddInteger(bank.Patches.GetSize());
    for (const Patch& patch : bank.Patches)
    {
        hasher.AddInteger(patch.Bank);
        hasher.AddInteger(patch.Channel);
        hasher.AddInteger(patch.IsDrum == true ? 1 : 0);
        hasher.AddInteger(patch.Number);
        hasher.AddInteger(patch.Root);
        hasher.AddInteger(patch.Gain);
        hasher.AddInteger(patch.Attack);
        hasher.AddInteger(patch.Release);
        hasher.AddInteger(patch.Begin);
        hasher.AddInteger(patch.End);
        hasher.AddInteger(patch.Pcm.GetSize());
        for (const foundation::int16 sample : patch.Pcm)
        {
            hasher.AddInteger(static_cast<foundation::uint16>(sample));
        }
    }
    return hasher.Finish();
}

Digest ComputeRecipeKey(const Recipe& recipe) noexcept
{
    FieldHasher hasher;
    hasher.AddText(KEY_DOMAIN);
    hasher.AddInteger(RECIPE_VERSION);
    hasher.AddDigest(recipe.Score);
    hasher.AddText(recipe.IsStarterBank == true ? STARTER_BANK_NAME : PROJECT_BANK_NAME);
    hasher.AddDigest(recipe.Bank);
    hasher.AddInteger(recipe.Samples.GetSize());
    for (const RecipeSample& sample : recipe.Samples)
    {
        hasher.AddText(sample.Path.View());
        hasher.AddDigest(sample.Revision);
    }
    hasher.AddInteger(OVERRIDE_COUNT);
    hasher.AddInteger(ALL_CHANNELS);
    hasher.AddInteger(recipe.Gain);
    hasher.AddInteger(recipe.Renderer);
    hasher.AddInteger(DEFAULT_SAMPLE_RATE);
    hasher.AddInteger(OUTPUT_CHANNELS);
    hasher.AddInteger(OUTPUT_BITS);
    hasher.AddInteger(recipe.Frames);
    hasher.AddDigest(recipe.Wav);
    return hasher.Finish();
}

ContentStatus WriteRecipe(const Recipe& recipe, ludus::content::Bytes& outBytes) noexcept
{
    ludus::content::Bytes workspace;
    if (workspace.Resize(ludus::content::MAX_DOCUMENT_BYTES) == false)
    {
        return ContentStatus::OutOfMemory;
    }
    ludus::content::JsonWriter writer(workspace.Data());
    writer.Raw("{\"version\":");
    writer.Integer(RECIPE_VERSION);
    writer.Raw(",\"renderer\":");
    writer.Integer(recipe.Renderer);
    writer.Raw(",\"gain\":");
    writer.Integer(recipe.Gain);
    writer.Raw(",\"channels\":");
    writer.Integer(ALL_CHANNELS);
    writer.Raw(",\"overrides\":[],\"score\":");
    WriteDigest(writer, recipe.Score);
    writer.Raw(",\"bank\":{\"name\":");
    writer.String(recipe.IsStarterBank == true ? STARTER_BANK_NAME : PROJECT_BANK_NAME);
    writer.Raw(",\"sha256\":");
    WriteDigest(writer, recipe.Bank);
    writer.Raw(",\"samples\":[");
    for (usize i = 0; i < recipe.Samples.GetSize(); ++i)
    {
        writer.Raw(i == 0 ? "{\"path\":" : ",{\"path\":");
        writer.String(recipe.Samples[i].Path.View());
        writer.Raw(",\"sha256\":");
        WriteDigest(writer, recipe.Samples[i].Revision);
        writer.Raw("}");
    }
    writer.Raw("]},\"output\":{\"rate\":");
    writer.Integer(DEFAULT_SAMPLE_RATE);
    writer.Raw(",\"channels\":");
    writer.Integer(OUTPUT_CHANNELS);
    writer.Raw(",\"bits\":");
    writer.Integer(OUTPUT_BITS);
    writer.Raw("},\"frames\":");
    writer.Integer(recipe.Frames);
    writer.Raw(",\"wav\":");
    WriteDigest(writer, recipe.Wav);
    writer.Raw("}\n");
    return writer.Finish(outBytes);
}

ContentStatus ReadRecipe(std::string_view json, Recipe& outRecipe) noexcept
{
    ludus::content::JsonDocument document;
    ludus::content::Diagnostic diagnostic;
    const ContentStatus read = document.Read(json, diagnostic);
    if (read != ContentStatus::Ok)
    {
        return read;
    }
    const JsonValue root = document.Root();
    const JsonValue bank = root.Get("bank");
    const JsonValue output = root.Get("output");
    if (root.Fields(
            {"version", "renderer", "gain", "channels", "overrides", "score", "bank", "output", "frames", "wav"}) ==
            false ||
        IsInteger(root.Get("version"), RECIPE_VERSION) == false ||
        IsInteger(root.Get("channels"), ALL_CHANNELS) == false || root.Get("overrides").Array() == false ||
        root.Get("overrides").Count() != OVERRIDE_COUNT || bank.Fields({"name", "sha256", "samples"}) == false ||
        output.Fields({"rate", "channels", "bits"}) == false ||
        IsInteger(output.Get("rate"), DEFAULT_SAMPLE_RATE) == false ||
        IsInteger(output.Get("channels"), OUTPUT_CHANNELS) == false ||
        IsInteger(output.Get("bits"), OUTPUT_BITS) == false)
    {
        return ContentStatus::Unsupported;
    }
    Recipe recipe;
    std::string_view name;
    if (ReadInteger(root, "renderer", recipe.Renderer) == false || ReadInteger(root, "gain", recipe.Gain) == false ||
        recipe.Gain > UNITY_GAIN || root.Get("frames").Integer(recipe.Frames) == false || recipe.Frames == 0 ||
        recipe.Frames > MAX_FRAMES || ReadDigest(root.Get("score"), recipe.Score) == false ||
        ReadDigest(root.Get("wav"), recipe.Wav) == false || ReadDigest(bank.Get("sha256"), recipe.Bank) == false ||
        bank.Get("name").String(name) == false || ReadSamples(bank.Get("samples"), recipe.Samples) == false)
    {
        return ContentStatus::Invalid;
    }
    recipe.IsStarterBank = name == STARTER_BANK_NAME;
    if ((recipe.IsStarterBank == false && name != PROJECT_BANK_NAME) ||
        recipe.IsStarterBank != recipe.Samples.IsEmpty())
    {
        return ContentStatus::Invalid;
    }
    outRecipe = foundation::Move(recipe);
    return ContentStatus::Ok;
}
} // namespace ludus::audio::midi
