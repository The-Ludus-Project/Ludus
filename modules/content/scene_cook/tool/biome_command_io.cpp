#include "biome_command_io.h"

#include "tool_output.h"

#include <ludus/content/procedural/biome/biome_source.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <span>

namespace ludus::tools::cook
{
using foundation::Array;
using foundation::core::float64;
using foundation::core::uint32;
using foundation::core::uint8;
using foundation::core::usize;
namespace procedural = content::procedural;

namespace
{
/// Hexadecimal digits of one byte.
constexpr std::string_view HEX_DIGITS = "0123456789abcdef";
/// Bits in a hexadecimal digit.
constexpr uint32 HEX_DIGIT_BITS = 4;
/// Mask of the low hexadecimal digit of a byte.
constexpr uint32 HEX_DIGIT_MASK = 0xF;
/// Longest printed number, including the newline JsonWriter appends.
constexpr usize NUMBER_TEXT_BYTES = 64;
} // namespace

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
    WriteHexadecimal(1, digest.Data);
}

void WriteHexadecimal(int descriptor, foundation::BorrowedView<const uint8> bytes) noexcept
{
    for (const uint8 byte : bytes)
    {
        const char text[2] = {HEX_DIGITS[(byte >> HEX_DIGIT_BITS) & HEX_DIGIT_MASK], HEX_DIGITS[byte & HEX_DIGIT_MASK]};
        WriteAll(descriptor, std::string_view(text, 2));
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

bool TryReadInput(std::string_view root, std::string_view path, usize cap, content::Bytes& outBytes) noexcept
{
    const content::Status status = content::ReadFile(root, path, cap, outBytes);
    if (status == content::Status::Ok)
    {
        return true;
    }
    WriteAll(2, path);
    WriteAll(2,
             status == content::Status::NotFound ? ": file not found below ROOT\n"
             : status == content::Status::Limit  ? ": file exceeds the size limit of its kind\n"
                                                 : ": file could not be read\n");
    return false;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the descriptor precedes the value, as in WriteAll.
void WriteNumber(int descriptor, foundation::core::float64 value) noexcept
{
    foundation::StaticArray<uint8, NUMBER_TEXT_BYTES> storage{};
    foundation::parsing::JsonWriter writer(std::span<uint8>(storage.GetData(), storage.GetSize()));
    // Adding zero prints negative zero as 0.
    writer.Number(value + 0.0);
    std::span<const uint8> output;
    if (writer.Finish(output) != foundation::parsing::ParseStatus::Ok || output.empty() == true)
    {
        WriteAll(descriptor, "?");
        return;
    }
    WriteAll(descriptor, std::string_view(reinterpret_cast<const char*>(output.data()), output.size() - 1));
}

bool TryParseNumber(std::string_view text, foundation::core::float64& outValue) noexcept
{
    foundation::parsing::JsonDocument document;
    foundation::parsing::ParseError error{};
    return document.Read(text, error) == foundation::parsing::ParseStatus::Ok &&
           document.Root().Number(outValue) == true;
}

bool TryLoadDefinitions(std::string_view root,
                        foundation::BorrowedView<const std::string_view> paths,
                        Array<procedural::BiomeDefinition>& outDefinitions) noexcept
{
    bool isOk = true;
    for (const std::string_view path : paths)
    {
        content::Bytes bytes;
        procedural::BiomeDefinition definition;
        procedural::BiomeSourceReport report;
        if (TryReadInput(root, path, procedural::MAX_BIOME_SOURCE_BYTES, bytes) == false)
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

/// Percent with two decimals of a share of a total.
void WritePercent(float64 share, float64 total) noexcept
{
    constexpr float64 HUNDREDTHS_PER_WHOLE = 10000.0;
    constexpr float64 HUNDREDTHS_PER_PERCENT = 100.0;
    WriteNumber(1, foundation::math::Floor(share / total * HUNDREDTHS_PER_WHOLE + 0.5) / HUNDREDTHS_PER_PERCENT);
    WriteAll(1, "%");
}

void WritePosition(float64 xMetres, float64 zMetres) noexcept
{
    WriteAll(1, "(");
    WriteNumber(1, xMetres);
    WriteAll(1, ", ");
    WriteNumber(1, zMetres);
    WriteAll(1, ")");
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the path names the message, as in a diagnostic.
bool ReportFailure(std::string_view path, std::string_view message) noexcept
{
    WriteAll(2, path);
    WriteAll(2, message);
    return false;
}

std::string_view GetUnitsText(procedural::EnvironmentFieldUnits units) noexcept
{
    using procedural::EnvironmentFieldUnits;
    switch (units)
    {
        case EnvironmentFieldUnits::Metres:
            return "m";
        case EnvironmentFieldUnits::RiseOverRun:
            return "rise/run";
        case EnvironmentFieldUnits::RadiansClockwiseFromNorth:
            return "rad clockwise from North";
        case EnvironmentFieldUnits::InverseMetres:
            return "1/m";
        case EnvironmentFieldUnits::DegreesCelsius:
            return "degrees C";
        case EnvironmentFieldUnits::MillimetresPerHour:
            return "mm/h";
        case EnvironmentFieldUnits::MetresPerSecond:
            return "m/s";
        case EnvironmentFieldUnits::SampleCount:
            return "samples";
        default:
            return "of 1";
    }
}
} // namespace ludus::tools::cook
