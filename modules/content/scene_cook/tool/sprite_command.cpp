#include "sprite_command.h"
#include "biome_command_io.h"
#include "tool_output.h"

#include "importers/image/image_reader.h"

#include <ludus/content/content.h>
#include <ludus/content/scene_cook/scene_assets.h>
#include <ludus/content/sprite_atlas/sprite_atlas_writer.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <string_view>

namespace ludus::tools::cook
{
namespace
{
using foundation::Array;
using foundation::StaticArray;
using foundation::core::uint32;
using foundation::core::uint64;
using foundation::core::uint8;
using foundation::core::usize;
using foundation::parsing::JsonValue;
namespace sprite_atlas = content::sprite_atlas;
namespace sprite_format = content::sprite_format;
namespace importers = content::scene_cook::importers;

/// Schema of a sprite sheet recipe.
constexpr std::string_view RECIPE_SCHEMA = "ludus.sprite-sheet.v1";
/// Largest recipe file.
constexpr usize MAX_RECIPE_BYTES = usize{64} * 1024;
/// Largest encoded source sheet.
constexpr usize MAX_SHEET_FILE_BYTES = usize{64} * 1024 * 1024;
constexpr uint64 NANOSECONDS_PER_MILLISECOND = 1000000;
/// Longest frame a recipe states, which keeps nanoseconds far inside 64 bits.
constexpr uint64 MAX_FRAME_MILLISECONDS = 3600000;

/// Parsed command line.
struct SpriteArguments final
{
    std::string_view Root;
    std::string_view Recipe;
    std::string_view Output;
    bool IsCheckOnly = false;
    bool IsUntrimmed = false;
};

/// Parsed recipe; names and clips borrow the recipe document.
struct SpriteRecipe final
{
    std::string_view Sheet;
    uint32 Columns = 0;
    uint32 Rows = 0;
    uint32 FrameCount = 0;
    sprite_atlas::SpriteCookOptions Options;
    StaticArray<sprite_atlas::SpriteClip, sprite_format::MAX_CLIPS> Clips{};
    usize ClipCount = 0;
};

/// Name the file and the repair on standard error. Always returns false.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): printed in this order, the file then its problem.
bool ReportProblem(std::string_view path, std::string_view message) noexcept
{
    WriteAll(2, path);
    WriteAll(2, ": ");
    WriteAll(2, message);
    WriteAll(2, "\n");
    return false;
}

[[nodiscard]] bool TryParseArguments(int argc, char** argv, SpriteArguments& outArguments) noexcept
{
    constexpr int FIRST_OPERAND = 2;
    constexpr usize OPERAND_COUNT = 3;
    std::string_view* const operands[OPERAND_COUNT]{
        &outArguments.Root,
        &outArguments.Recipe,
        &outArguments.Output,
    };
    usize count = 0;
    for (int i = FIRST_OPERAND; i < argc; ++i)
    {
        const std::string_view argument = argv[i];
        if (argument == "--check")
        {
            outArguments.IsCheckOnly = true;
        }
        else if (argument == "--untrimmed")
        {
            outArguments.IsUntrimmed = true;
        }
        else if (argument.starts_with("--") == true || count == OPERAND_COUNT)
        {
            return false;
        }
        else
        {
            *operands[count++] = argument;
        }
    }
    return count == OPERAND_COUNT;
}

[[nodiscard]] bool TryReadUnsigned(JsonValue value, uint32& outValue) noexcept
{
    uint64 wide = 0;
    if (value.Integer(wide) == false || wide > ~uint32{0})
    {
        return false;
    }
    outValue = static_cast<uint32>(wide);
    return true;
}

[[nodiscard]] bool TryReadClip(JsonValue value, sprite_atlas::SpriteClip& outClip) noexcept
{
    uint64 milliseconds = 0;
    if (value.Fields({"name", "first", "count", "frame_milliseconds", "loop"}) == false ||
        value.Get("name").String(outClip.Name) == false ||
        TryReadUnsigned(value.Get("first"), outClip.FirstFrame) == false ||
        TryReadUnsigned(value.Get("count"), outClip.FrameCount) == false ||
        value.Get("frame_milliseconds").Integer(milliseconds) == false || milliseconds == 0 ||
        milliseconds > MAX_FRAME_MILLISECONDS || value.Get("loop").Boolean(outClip.IsLooping) == false)
    {
        return false;
    }
    outClip.FrameNanoseconds = milliseconds * NANOSECONDS_PER_MILLISECOND;
    return true;
}

/// Read a recipe; false with the reason in outProblem.
[[nodiscard]] bool TryReadRecipe(JsonValue root, SpriteRecipe& outRecipe, std::string_view& outProblem) noexcept
{
    std::string_view schema;
    std::string_view filter;
    if (root.Fields({"schema",
                     "sheet",
                     "columns",
                     "rows",
                     "frames",
                     "pivot",
                     "filter",
                     "gutter",
                     "trim",
                     "max_page_extent",
                     "clips"}) == false ||
        root.Get("schema").String(schema) == false || schema != RECIPE_SCHEMA)
    {
        outProblem = "expected a ludus.sprite-sheet.v1 recipe with sheet, columns, rows, frames, pivot, filter, "
                     "gutter, trim, max_page_extent and clips";
        return false;
    }
    const JsonValue pivot = root.Get("pivot");
    if (root.Get("sheet").String(outRecipe.Sheet) == false || outRecipe.Sheet.empty() == true ||
        TryReadUnsigned(root.Get("columns"), outRecipe.Columns) == false ||
        TryReadUnsigned(root.Get("rows"), outRecipe.Rows) == false ||
        TryReadUnsigned(root.Get("frames"), outRecipe.FrameCount) == false || pivot.Array() == false ||
        pivot.Count() != 2 || TryReadUnsigned(pivot.At(0), outRecipe.Options.PivotX) == false ||
        TryReadUnsigned(pivot.At(1), outRecipe.Options.PivotY) == false ||
        TryReadUnsigned(root.Get("gutter"), outRecipe.Options.GutterTexels) == false ||
        TryReadUnsigned(root.Get("max_page_extent"), outRecipe.Options.MaxPageExtent) == false ||
        root.Get("trim").Boolean(outRecipe.Options.ShouldTrim) == false)
    {
        outProblem = "sheet is a file name, trim is true or false, pivot is two whole texel positions and every count "
                     "is a whole number";
        return false;
    }
    if (root.Get("filter").String(filter) == false || (filter != "nearest" && filter != "linear"))
    {
        outProblem = "filter must be \"nearest\" or \"linear\"";
        return false;
    }
    outRecipe.Options.IsLinear = filter == "linear";
    const JsonValue clips = root.Get("clips");
    if (clips.Array() == false || clips.Count() > sprite_format::MAX_CLIPS)
    {
        outProblem = "clips must be a list of at most 64 clips";
        return false;
    }
    foundation::parsing::JsonArrayReader reader(clips);
    outRecipe.ClipCount = clips.Count();
    for (usize i = 0; i < outRecipe.ClipCount; ++i)
    {
        if (TryReadClip(reader.ReadNext(), outRecipe.Clips[i]) == false)
        {
            outProblem = "a clip needs name, first, count, frame_milliseconds from 1 to 3600000 and loop";
            return false;
        }
    }
    outRecipe.Options.Clips = {outRecipe.Clips.GetData(), outRecipe.ClipCount};
    return true;
}

/// Cook the sheet a recipe names. Paths are relative to ROOT; the sheet is beside the recipe.
[[nodiscard]] bool
TryCook(const SpriteArguments& arguments, Array<uint8>& outBytes, sprite_atlas::SpriteCookReport& outReport) noexcept
{
    content::Bytes source;
    if (TryReadInput(arguments.Root, arguments.Recipe, MAX_RECIPE_BYTES, source) == false)
    {
        return false;
    }
    foundation::parsing::JsonDocument document;
    foundation::parsing::ParseError parseError{};
    if (document.Read(source.String(), parseError) != foundation::parsing::ParseStatus::Ok)
    {
        return ReportProblem(arguments.Recipe, "not valid JSON");
    }
    SpriteRecipe recipe;
    std::string_view problem;
    if (TryReadRecipe(document.Root(), recipe, problem) == false)
    {
        return ReportProblem(arguments.Recipe, problem);
    }
    recipe.Options.ShouldTrim = recipe.Options.ShouldTrim == true && arguments.IsUntrimmed == false;

    const usize separator = arguments.Recipe.find_last_of('/');
    Array<char> sheetPath;
    const std::string_view directory =
        separator == std::string_view::npos ? std::string_view{} : arguments.Recipe.substr(0, separator + 1);
    if (sheetPath.TryAddRange({directory.data(), directory.size()}) == false ||
        sheetPath.TryAddRange({recipe.Sheet.data(), recipe.Sheet.size()}) == false)
    {
        return ReportProblem(arguments.Recipe, "out of memory");
    }
    const std::string_view path{sheetPath.GetData(), sheetPath.GetSize()};
    content::Bytes encoded;
    if (TryReadInput(arguments.Root, path, MAX_SHEET_FILE_BYTES, encoded) == false)
    {
        return false;
    }
    importers::DecodedImage image;
    if (importers::DecodeImage(path, encoded.Data(), image, problem) != importers::ImageResult::Ok)
    {
        return ReportProblem(path, problem);
    }
    sprite_atlas::SpriteAtlasDiagnostic diagnostic;
    if (sprite_atlas::CookSpriteAtlas(
            {
                .Width = image.Width,
                .Height = image.Height,
                .Texels = image.Texels,
                .Columns = recipe.Columns,
                .Rows = recipe.Rows,
                .FrameCount = recipe.FrameCount,
            },
            recipe.Options,
            outBytes,
            outReport,
            diagnostic) == sprite_atlas::SpriteAtlasStatus::Ok)
    {
        return true;
    }
    if (diagnostic.Status == sprite_atlas::SpriteAtlasStatus::InvalidArgument)
    {
        return ReportProblem(arguments.Recipe,
                             "the sheet must divide into whole cells, the pivot must lie in a cell and the gutter "
                             "must be at least one texel");
    }
    sprite_atlas::SpriteMessage message;
    sprite_atlas::DescribeSpriteAtlasProblem(diagnostic, message);
    return ReportProblem(arguments.Recipe, message.GetView());
}

void WriteCount(std::string_view label, uint64 value) noexcept
{
    WriteAll(1, label);
    WriteUnsigned(1, static_cast<usize>(value));
}

void WriteReport(const sprite_atlas::SpriteCookReport& report, usize byteCount) noexcept
{
    WriteCount("sprites: pages ", report.PageCount);
    WriteCount(", page texels ", report.PageTexels);
    WriteCount(", frame texels with gutters ", report.PaddedTexels);
    WriteAll(1, " (");
    WritePercent(static_cast<foundation::core::float64>(report.PaddedTexels),
                 static_cast<foundation::core::float64>(report.PageTexels));
    WriteCount("), frame texels ", report.FrameTexels);
    WriteCount(", visible texels ", report.VisibleTexels);
    WriteCount(", bytes ", byteCount);
    WriteAll(1, "\n");
}

[[nodiscard]] bool IsCurrent(const SpriteArguments& arguments, const Array<uint8>& bytes) noexcept
{
    content::Bytes existing;
    if (content::ReadFile(arguments.Root, arguments.Output, sprite_format::MAX_ATLAS_BYTES, existing) !=
            content::Status::Ok ||
        existing.Data().size() != bytes.GetSize())
    {
        return false;
    }
    for (usize i = 0; i < bytes.GetSize(); ++i)
    {
        if (existing.Data()[i] != bytes[i])
        {
            return false;
        }
    }
    return true;
}
} // namespace

int RunSprites(int argc, char** argv) noexcept
{
    SpriteArguments arguments;
    if (TryParseArguments(argc, argv, arguments) == false)
    {
        return EXIT_USAGE;
    }
    Array<uint8> bytes;
    sprite_atlas::SpriteCookReport report;
    if (TryCook(arguments, bytes, report) == false)
    {
        return EXIT_FAILED;
    }
    WriteReport(report, bytes.GetSize());
    if (arguments.IsCheckOnly == true)
    {
        if (IsCurrent(arguments, bytes) == true)
        {
            return EXIT_OK;
        }
        (void)ReportProblem(arguments.Output,
                            "differs from its sheet and recipe. Run this command again without --check, or build the "
                            "ludus_generate_world_demo_sprites target for the World demo's atlases");
        return EXIT_FAILED;
    }
    Array<char> path;
    content::scene_cook::AssetError error;
    const std::string_view separator = "/";
    if (path.TryAddRange({arguments.Root.data(), arguments.Root.size()}) == false ||
        path.TryAddRange({separator.data(), separator.size()}) == false ||
        path.TryAddRange({arguments.Output.data(), arguments.Output.size()}) == false ||
        content::scene_cook::WriteFileAtomically({path.GetData(), path.GetSize()},
                                                 {bytes.GetData(), bytes.GetSize()},
                                                 error) == false)
    {
        (void)ReportProblem(arguments.Output, "could not be written; check that its directory exists");
        return EXIT_FAILED;
    }
    return EXIT_OK;
}
} // namespace ludus::tools::cook
