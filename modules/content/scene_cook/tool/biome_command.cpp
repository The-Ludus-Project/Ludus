#include "biome_command.h"

#include "tool_output.h"

#include <ludus/content/content.h>
#include <ludus/content/procedural/biome/biome_definition.h>
#include <ludus/content/procedural/biome/biome_source.h>
#include <ludus/foundation/containers/array.hpp>

#include <string_view>

namespace ludus::tools::cook
{
namespace
{
using foundation::Array;
using foundation::core::uint32;
using foundation::core::uint8;
using foundation::core::usize;
namespace procedural = content::procedural;

/// Catalog a palette is checked against when --catalog is absent, relative to ROOT.
constexpr std::string_view DEFAULT_CATALOG_PATH = "assets/catalog.json";
/// Hexadecimal digits of one byte.
constexpr std::string_view HEX_DIGITS = "0123456789abcdef";
/// Bits in a hexadecimal digit.
constexpr uint32 HEX_DIGIT_BITS = 4;
/// Mask of the low hexadecimal digit of a byte.
constexpr uint32 HEX_DIGIT_MASK = 0xF;

/// Parsed `biome` command line: ROOT, the definition or source files and options.
struct BiomeArguments final
{
    std::string_view Root;
    Array<std::string_view> Files;
    std::string_view PalettePath;
    std::string_view CatalogPath = DEFAULT_CATALOG_PATH;
    bool IsCheckOnly = false;
};

[[nodiscard]] bool EndsWith(std::string_view text, std::string_view suffix) noexcept
{
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

[[nodiscard]] bool TryParseArguments(int argc, char** argv, BiomeArguments& outArguments) noexcept
{
    constexpr int FIRST_OPERAND = 3;
    if (argc <= FIRST_OPERAND)
    {
        return false;
    }
    outArguments.Root = argv[FIRST_OPERAND];
    for (int i = FIRST_OPERAND + 1; i < argc; ++i)
    {
        const std::string_view argument = argv[i];
        if ((argument == "--palette" || argument == "--catalog") && i + 1 < argc)
        {
            (argument == "--palette" ? outArguments.PalettePath : outArguments.CatalogPath) = argv[i + 1];
            ++i;
        }
        else if (argument == "--check")
        {
            outArguments.IsCheckOnly = true;
        }
        else if (argument.starts_with("--") == true || outArguments.Files.TryAdd(argument) == false)
        {
            return false;
        }
    }
    return true;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the descriptor precedes the value, as in WriteAll.
void WriteUnsigned(int descriptor, usize value) noexcept
{
    constexpr usize MAX_DIGITS = 20;
    constexpr usize DECIMAL_BASE = 10;
    char digits[MAX_DIGITS];
    usize count = 0;
    do
    {
        digits[MAX_DIGITS - 1 - count] = static_cast<char>('0' + value % DECIMAL_BASE);
        value /= DECIMAL_BASE;
        ++count;
    } while (value != 0 && count < MAX_DIGITS);
    WriteAll(descriptor, std::string_view(digits + MAX_DIGITS - count, count));
}

void WriteDigest(const procedural::GenerationDigest& digest) noexcept
{
    for (const uint8 byte : digest.Data)
    {
        const char text[2] = {HEX_DIGITS[(byte >> HEX_DIGIT_BITS) & HEX_DIGIT_MASK], HEX_DIGITS[byte & HEX_DIGIT_MASK]};
        WriteAll(1, std::string_view(text, 2));
    }
}

void WriteDiagnostic(int descriptor, std::string_view file, const procedural::BiomeDiagnostic& diagnostic) noexcept
{
    WriteAll(descriptor, file);
    WriteAll(descriptor, ": ");
    if (diagnostic.Property.GetView().empty() == false)
    {
        WriteAll(descriptor, diagnostic.Property.GetView());
        WriteAll(descriptor, ": ");
    }
    WriteAll(descriptor, diagnostic.Message.View());
    WriteAll(descriptor, "\n");
    if (diagnostic.Repair.Description.View().empty() == false)
    {
        WriteAll(descriptor, diagnostic.Repair.IsConfirmationRequired == true ? "  repair (confirm): " : "  repair: ");
        WriteAll(descriptor, diagnostic.Repair.Description.View());
        WriteAll(descriptor, "\n");
    }
}

/// Read a ROOT-relative file, reporting a failure on standard error.
[[nodiscard]] bool
TryReadInput(std::string_view root, std::string_view path, usize cap, content::Bytes& outBytes) noexcept
{
    const content::Status status = content::ReadFile(root, path, cap, outBytes);
    if (status == content::Status::Ok)
    {
        return true;
    }
    WriteAll(2, path);
    WriteAll(2,
             status == content::Status::NotFound ? ": file not found below ROOT\n"
             : status == content::Status::Limit  ? ": file exceeds the biome source limit\n"
                                                 : ": file could not be read\n");
    return false;
}

[[nodiscard]] bool TryLoadDefinitions(const BiomeArguments& arguments,
                                      Array<procedural::BiomeDefinition>& outDefinitions) noexcept
{
    bool isOk = true;
    for (const std::string_view path : arguments.Files)
    {
        content::Bytes bytes;
        procedural::BiomeDefinition definition;
        procedural::BiomeSourceReport report;
        if (TryReadInput(arguments.Root, path, procedural::MAX_BIOME_SOURCE_BYTES, bytes) == false)
        {
            isOk = false;
            continue;
        }
        if (procedural::TryReadBiomeDefinitionSource(bytes.String(), definition, report) !=
            procedural::BiomeStatus::Success)
        {
            WriteDiagnostic(2, path, report.Failure);
            isOk = false;
            continue;
        }
        if (outDefinitions.TryAdd(definition) == false)
        {
            WriteAll(2, "biome: out of memory\n");
            return false;
        }
    }
    return isOk;
}

[[nodiscard]] bool TryLoadPalette(const BiomeArguments& arguments, procedural::BiomePalette& outPalette) noexcept
{
    content::Bytes bytes;
    procedural::BiomeSourceReport report;
    if (TryReadInput(arguments.Root, arguments.PalettePath, procedural::MAX_BIOME_SOURCE_BYTES, bytes) == false)
    {
        return false;
    }
    if (procedural::TryReadBiomePaletteSource(bytes.String(), outPalette, report) != procedural::BiomeStatus::Success)
    {
        WriteDiagnostic(2, arguments.PalettePath, report.Failure);
        return false;
    }
    return true;
}

int RunCheck(const BiomeArguments& arguments) noexcept
{
    Array<procedural::BiomeDefinition> definitions;
    if (TryLoadDefinitions(arguments, definitions) == false)
    {
        return EXIT_FAILED;
    }
    procedural::BiomeDiagnostics library;
    if (procedural::ValidateBiomeLibrary(definitions, library) != procedural::BiomeStatus::Success)
    {
        WriteAll(2, "biome: the library exceeds its bounds or memory is unavailable\n");
        return EXIT_FAILED;
    }
    usize findingCount = library.Items.GetSize() + library.OmittedCount;
    for (const procedural::BiomeDiagnostic& diagnostic : library.Items)
    {
        const bool hasFile = diagnostic.Element < arguments.Files.GetSize();
        WriteDiagnostic(1,
                        hasFile == true ? arguments.Files[diagnostic.Element] : std::string_view("library"),
                        diagnostic);
    }
    if (arguments.PalettePath.empty() == false)
    {
        procedural::BiomePalette palette;
        content::Bytes catalogBytes;
        Array<procedural::BiomeAssetRecord> inventory;
        procedural::BiomeSourceReport report;
        if (TryLoadPalette(arguments, palette) == false || TryReadInput(arguments.Root,
                                                                        arguments.CatalogPath,
                                                                        procedural::MAX_BIOME_CATALOG_SOURCE_BYTES,
                                                                        catalogBytes) == false)
        {
            return EXIT_FAILED;
        }
        if (procedural::TryReadBiomeAssetInventory(catalogBytes.String(), inventory, report) !=
            procedural::BiomeStatus::Success)
        {
            WriteDiagnostic(2, arguments.CatalogPath, report.Failure);
            return EXIT_FAILED;
        }
        procedural::BiomeDiagnostics paletteFindings;
        if (procedural::ValidateBiomePalette(definitions, palette, inventory, paletteFindings) !=
            procedural::BiomeStatus::Success)
        {
            WriteAll(2, "biome: the palette exceeds its bounds or memory is unavailable\n");
            return EXIT_FAILED;
        }
        findingCount += paletteFindings.Items.GetSize() + paletteFindings.OmittedCount;
        for (const procedural::BiomeDiagnostic& diagnostic : paletteFindings.Items)
        {
            WriteDiagnostic(1, arguments.PalettePath, diagnostic);
        }
    }
    if (findingCount == 0)
    {
        WriteAll(1, "biome check: no findings\n");
        return EXIT_OK;
    }
    WriteAll(1, "biome check: ");
    WriteUnsigned(1, findingCount);
    WriteAll(1, findingCount == 1 ? " finding\n" : " findings\n");
    return EXIT_FAILED;
}

/// Canonical bytes of one definition or palette source; false after reporting a read failure.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the path names the text, as in a diagnostic.
[[nodiscard]] bool
TryFormatSource(std::string_view path, std::string_view text, Array<uint8>& outBytes, bool& outWasUpgraded) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    procedural::BiomeSourceReport report;
    procedural::BiomeStatus status = procedural::BiomeStatus::Success;
    if (EndsWith(path, procedural::BIOME_PALETTE_SUFFIX) == true)
    {
        procedural::BiomePalette palette;
        status = procedural::TryReadBiomePaletteSource(text, palette, report);
        if (status == procedural::BiomeStatus::Success)
        {
            status = procedural::TryWriteBiomePaletteSource(palette, outBytes);
        }
    }
    else
    {
        procedural::BiomeDefinition definition;
        status = procedural::TryReadBiomeDefinitionSource(text, definition, report);
        if (status == procedural::BiomeStatus::Success)
        {
            status = procedural::TryWriteBiomeDefinitionSource(definition, outBytes);
        }
    }
    if (status != procedural::BiomeStatus::Success)
    {
        if (report.Failure.Message.View().empty() == false)
        {
            WriteDiagnostic(2, path, report.Failure);
        }
        else
        {
            WriteAll(2, path);
            WriteAll(2, ": the source could not be written canonically\n");
        }
        return false;
    }
    outWasUpgraded = report.WasUpgraded;
    return true;
}

int RunFormat(const BiomeArguments& arguments) noexcept
{
    if (arguments.Files.IsEmpty() == true || arguments.PalettePath.empty() == false)
    {
        return EXIT_USAGE;
    }
    bool isOk = true;
    bool hasChanges = false;
    for (const std::string_view path : arguments.Files)
    {
        content::Bytes original;
        Array<uint8> canonical;
        bool wasUpgraded = false;
        if (TryReadInput(arguments.Root, path, procedural::MAX_BIOME_SOURCE_BYTES, original) == false ||
            TryFormatSource(path, original.String(), canonical, wasUpgraded) == false)
        {
            isOk = false;
            continue;
        }
        const std::string_view canonicalText(reinterpret_cast<const char*>(canonical.GetData()), canonical.GetSize());
        if (canonicalText == original.String())
        {
            WriteAll(1, "unchanged ");
            WriteAll(1, path);
            WriteAll(1, "\n");
            continue;
        }
        hasChanges = true;
        if (arguments.IsCheckOnly == false)
        {
            const content::Digest expected = content::Hash(original.Data());
            const content::Status saved =
                content::SaveFile(arguments.Root, path, {canonical.GetData(), canonical.GetSize()}, &expected);
            if (saved != content::Status::Ok)
            {
                WriteAll(2, path);
                WriteAll(2,
                         saved == content::Status::Conflict ? ": changed while formatting; run the command again\n"
                                                            : ": could not be saved\n");
                isOk = false;
                continue;
            }
        }
        WriteAll(1,
                 arguments.IsCheckOnly == true ? (wasUpgraded == true ? "would upgrade " : "would format ")
                                               : (wasUpgraded == true ? "upgraded " : "formatted "));
        WriteAll(1, path);
        WriteAll(1, "\n");
    }
    if (isOk == false)
    {
        return EXIT_FAILED;
    }
    return arguments.IsCheckOnly == true && hasChanges == true ? EXIT_FAILED : EXIT_OK;
}

int RunDigest(const BiomeArguments& arguments) noexcept
{
    Array<procedural::BiomeDefinition> definitions;
    if (TryLoadDefinitions(arguments, definitions) == false)
    {
        return EXIT_FAILED;
    }
    for (usize i = 0; i < definitions.GetSize(); ++i)
    {
        WriteDigest(procedural::ComputeBiomeDefinitionDigest(definitions[i]));
        WriteAll(1, "  ");
        WriteAll(1, arguments.Files[i]);
        WriteAll(1, "\n");
    }
    WriteDigest(procedural::ComputeBiomeLibraryDigest(definitions));
    WriteAll(1, "  library\n");
    if (arguments.PalettePath.empty() == false)
    {
        procedural::BiomePalette palette;
        if (TryLoadPalette(arguments, palette) == false)
        {
            return EXIT_FAILED;
        }
        WriteDigest(procedural::ComputeBiomePaletteDigest(palette));
        WriteAll(1, "  ");
        WriteAll(1, arguments.PalettePath);
        WriteAll(1, "\n");
    }
    return EXIT_OK;
}
} // namespace

int RunBiome(int argc, char** argv) noexcept
{
    constexpr int SUBCOMMAND = 2;
    BiomeArguments arguments;
    if (argc <= SUBCOMMAND || TryParseArguments(argc, argv, arguments) == false)
    {
        return EXIT_USAGE;
    }
    const std::string_view subcommand = argv[SUBCOMMAND];
    if (subcommand == "check" && arguments.IsCheckOnly == false)
    {
        return RunCheck(arguments);
    }
    if (subcommand == "format")
    {
        return RunFormat(arguments);
    }
    if (subcommand == "digest" && arguments.IsCheckOnly == false)
    {
        return RunDigest(arguments);
    }
    return EXIT_USAGE;
}
} // namespace ludus::tools::cook
