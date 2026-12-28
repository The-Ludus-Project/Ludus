// luslc: the LUSL command-line compiler (docs/modules/tooling/shader-language.md#luslc).
// It reads a bounded source snapshot from disk and runs the same Ludus::ShaderLanguage library
// that offline and live builds use; it adds no language behavior of its own.

#include <ludus/foundation/base/config.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/tooling/shader_compiler/compiler.hpp>
#include <ludus/tooling/shader_language/formatter.hpp>
#include <ludus/tooling/shader_language/limits.hpp>
#include <ludus/tooling/shader_language/pipeline.hpp>

#include "language_server.hpp"
#include "migration.hpp"
#include "output_file.hpp"
#include "support.hpp"

#include <cerrno>
#include <string_view>

#if defined(LUDUS_PLATFORM_WINDOWS)
#    include <fcntl.h>
#    include <io.h>
#else
#    include <unistd.h>
#endif

namespace
{
using namespace ludus::tools::luslc;

/// Most `--define` values; the preprocessor admits no more.
constexpr usize MAX_DEFINES = language::MAX_CONFIGURATION_VALUES;
/// Most `--range` values of one format call.
constexpr usize MAX_RANGES = 64;

const std::string_view USAGE =
    "usage: luslc check  [--root DIR] [--include-directory DIR]... [--style strict|warn|off]\n"
    "                    [--argument-bindings compatible|directional] [--define NAME=VALUE]...\n"
    "                    [--max-specializations N] SOURCE\n"
    "       luslc lower  [--root DIR] [--include-directory DIR]... [--style strict|warn|off]\n"
    "                    [--argument-bindings compatible|directional] [--define NAME=VALUE]...\n"
    "                    [--max-specializations N] [--bounds-checks] [--byte-address-record STRUCT]...\n"
    "                    [--output FILE] [--report FILE] SOURCE\n"
    "       luslc format [--root DIR] [--check | --write | --show-style] FILE...\n"
    "       luslc format [--root DIR] [--check | --write] --range OFFSET:LENGTH [--range ...] FILE\n"
    "       luslc format [--root DIR] [--check | --write] --range OFFSET:LENGTH [--range ...] --layout-stdin "
    "SLANG_FILE\n"
    "       luslc migrate [--root DIR] [--argument-bindings compatible|directional] [--all-callers]\n"
    "                    [--check | --write] GROUP [--group GROUP]...\n"
    "                    GROUP: [--define NAME=VALUE]... [--include-directory DIR]... SOURCE...\n"
    "       luslc lsp    [--root DIR] [--include-directory DIR]... [--style strict|warn|off]\n"
    "                    [--argument-bindings compatible|directional] [--define NAME=VALUE]...\n"
    "                    [--translation-unit SOURCE]\n"
    "format wraps shaders at ColumnLimit (default 120). Set ColumnLimit to 0 in .lusl-format to keep authored breaks.\n"
    "--range formats the complete statements in LENGTH bytes at byte OFFSET, or the statement at OFFSET when\n"
    "LENGTH is 0, and leaves the rest of FILE as it is; at most 64 ranges.\n"
    "--layout-stdin takes the layout of a Slang file from clang-format's output for all of it on standard input;\n"
    "ludus_tools/slang_format.py --range runs both.\n"
    "--show-style lists the Ludus preset and inherited shader properties with their origins, without edits.\n"
    "SOURCE, FILE and --include-directory are '/'-separated paths relative to --root (default: the\n"
    "current directory). Calls with an out or inout parameter name every argument: 'name = input',\n"
    "'name => output', 'name <=> state'. --argument-bindings compatible also accepts the positional and\n"
    "marked arguments of sources from before that rule. --max-specializations is the specialization budget, 1 to 256\n"
    "(default 256).\n"
    "--report writes specializations, groupshared clears, bindings, vertex inputs, configuration reads and\n"
    "bounds-check sites. --byte-address-record names a struct whose StructuredBuffer and\n"
    "RWStructuredBuffer are lowered to byte-address storage, for records larger than Direct3D 12's\n"
    "2,048-byte structured-buffer element; at most 64 names. migrate names the arguments of every call with\n"
    "an out or inout parameter and prints the changes as a diff; --write applies them and --check fails when\n"
    "there are any. It also drops the out and inout prefixes of parameter names, unless --argument-bindings\n"
    "compatible keeps them; --all-callers says that SOURCE lists every module that includes their headers, so\n"
    "the names of header parameters change too. Each group\n"
    "checks its modules with its own configuration and include directories. lsp serves the Language Server Protocol "
    "on\n"
    "standard input and output. Without --root it uses the client's workspace root.\n";

struct Options final
{
    std::string_view Command;
    std::string_view Root = ".";
    std::string_view TranslationUnit;
    bool HasRoot = false;
    std::string_view Output;
    std::string_view Report;
    language::LoweringOptions Lowering;
    bool ShouldCheck = false;
    bool ShouldWrite = false;
    bool ShouldShowStyle = false;
    bool HasLayoutInput = false;
    StaticArray<language::ConfigurationValue, MAX_DEFINES> Defines{};
    usize DefineCount = 0;
    StaticArray<std::string_view, compiler::MAX_SOURCE_FILES> Paths{};
    usize PathCount = 0;
    StaticArray<BorrowedView<const char>, language::MAX_INCLUDE_DIRECTORIES> IncludeDirectories{};
    usize IncludeDirectoryCount = 0;
    StaticArray<BorrowedView<const char>, language::MAX_BYTE_ADDRESS_RECORDS> ByteAddressRecords{};
    usize ByteAddressRecordCount = 0;
    StaticArray<language::FormatSpan, MAX_RANGES> Ranges{};
    usize RangeCount = 0;
};

/// True for a name a struct can have: a letter or `_`, then letters, digits and `_`.
[[nodiscard]] bool IsIdentifier(std::string_view text) noexcept
{
    if (text.empty() == true || (text[0] >= '0' && text[0] <= '9'))
    {
        return false;
    }
    for (const char character : text)
    {
        const bool isLetter = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
        if (isLetter == false && (character < '0' || character > '9') && character != '_')
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool ParseStyle(std::string_view text, language::StyleSetting& outStyle) noexcept
{
    if (text == "strict")
    {
        outStyle = language::StyleSetting::Strict;
        return true;
    }
    if (text == "warn")
    {
        outStyle = language::StyleSetting::Warn;
        return true;
    }
    if (text == "off")
    {
        outStyle = language::StyleSetting::Off;
        return true;
    }
    return false;
}

/// A decimal number of at most `limit`, whose tenfold must be representable.
[[nodiscard]] bool ParseNumber(std::string_view text, usize limit, usize& outNumber) noexcept
{
    usize value = 0;
    for (const char character : text)
    {
        if (character < '0' || character > '9')
        {
            return false;
        }
        value = value * DECIMAL_BASE + static_cast<usize>(character - '0');
        if (value > limit)
        {
            return false;
        }
    }
    if (text.empty() == true)
    {
        return false;
    }
    outNumber = value;
    return true;
}

/// A decimal budget from 1 to MAX_SPECIALIZATIONS.
[[nodiscard]] bool ParseBudget(std::string_view text, usize& outBudget) noexcept
{
    usize value = 0;
    if (ParseNumber(text, language::MAX_SPECIALIZATIONS, value) == false || value == 0)
    {
        return false;
    }
    outBudget = value;
    return true;
}

/// `OFFSET:LENGTH` in bytes, each at most the largest source.
[[nodiscard]] bool ParseRange(std::string_view text, language::FormatSpan& outRange) noexcept
{
    const usize separator = text.find(':');
    language::FormatSpan range;
    if (separator == std::string_view::npos ||
        ParseNumber(text.substr(0, separator), compiler::MAX_SOURCE_BYTES, range.Offset) == false ||
        ParseNumber(text.substr(separator + 1), compiler::MAX_SOURCE_BYTES, range.Size) == false)
    {
        return false;
    }
    outRange = range;
    return true;
}

[[nodiscard]] bool IsSlangPath(std::string_view path) noexcept
{
    return path.ends_with(".slang") == true || path.ends_with(".slangh") == true;
}

[[nodiscard]] bool ParseArguments(int argumentCount, char** arguments, Options& outOptions) noexcept
{
    if (argumentCount < 2)
    {
        return false;
    }
    outOptions.Command = arguments[1];
    for (int i = 2; i < argumentCount; ++i)
    {
        const std::string_view argument = arguments[i];
        const bool hasValue = i + 1 < argumentCount;
        if (argument == "--root" && hasValue == true)
        {
            ++i;
            outOptions.Root = arguments[i];
            outOptions.HasRoot = true;
        }
        else if (argument == "--translation-unit" && outOptions.Command == "lsp" && hasValue == true)
        {
            ++i;
            outOptions.TranslationUnit = arguments[i];
            if (filesystem::ValidPath(outOptions.TranslationUnit) == false ||
                outOptions.TranslationUnit.ends_with(".lusl") == false)
            {
                return false;
            }
        }
        else if (argument == "--output" && hasValue == true)
        {
            ++i;
            outOptions.Output = arguments[i];
        }
        else if (argument == "--report" && hasValue == true)
        {
            ++i;
            outOptions.Report = arguments[i];
        }
        else if (argument == "--max-specializations" && hasValue == true)
        {
            ++i;
            if (ParseBudget(arguments[i], outOptions.Lowering.Check.SpecializationBudget) == false)
            {
                Line line;
                line.Append("luslc: --max-specializations takes a whole number from 1 to ");
                line.AppendUnsigned(language::MAX_SPECIALIZATIONS);
                line.Append(", the engine limit\n");
                WriteError(line.GetView());
                return false;
            }
        }
        else if (argument == "--style" && hasValue == true)
        {
            ++i;
            if (ParseStyle(arguments[i], outOptions.Lowering.Check.Style) == false)
            {
                return false;
            }
        }
        else if (argument == "--argument-bindings" && hasValue == true)
        {
            ++i;
            if (ParseArgumentRule(arguments[i], outOptions.Lowering.Check.Arguments) == false)
            {
                WriteError("luslc: --argument-bindings takes compatible or directional\n");
                return false;
            }
        }
        else if (argument == "--define" && hasValue == true)
        {
            ++i;
            const std::string_view define = arguments[i];
            const usize equals = define.find('=');
            if (equals == std::string_view::npos || outOptions.DefineCount >= MAX_DEFINES)
            {
                return false;
            }
            language::ConfigurationValue& value = outOptions.Defines[outOptions.DefineCount];
            value.Name = MakeView(define.substr(0, equals));
            value.Value = MakeView(define.substr(equals + 1));
            ++outOptions.DefineCount;
        }
        else if (argument == "--include-directory" && hasValue == true)
        {
            ++i;
            if (outOptions.IncludeDirectoryCount >= language::MAX_INCLUDE_DIRECTORIES)
            {
                return false;
            }
            outOptions.IncludeDirectories[outOptions.IncludeDirectoryCount] = MakeView(arguments[i]);
            ++outOptions.IncludeDirectoryCount;
        }
        else if (argument == "--bounds-checks")
        {
            outOptions.Lowering.Emit.ShouldCheckBounds = true;
        }
        else if (argument == "--byte-address-record" && hasValue == true)
        {
            ++i;
            const std::string_view name = arguments[i];
            if (IsIdentifier(name) == false)
            {
                Line line;
                line.Append("luslc: --byte-address-record takes a struct name, found '");
                line.Append(name);
                line.Append("'\n");
                WriteError(line.GetView());
                return false;
            }
            if (outOptions.ByteAddressRecordCount >= language::MAX_BYTE_ADDRESS_RECORDS)
            {
                Line line;
                line.Append("luslc: one call takes at most ");
                line.AppendUnsigned(language::MAX_BYTE_ADDRESS_RECORDS);
                line.Append(" --byte-address-record names, the engine limit\n");
                WriteError(line.GetView());
                return false;
            }
            outOptions.ByteAddressRecords[outOptions.ByteAddressRecordCount] = MakeView(name);
            ++outOptions.ByteAddressRecordCount;
        }
        else if (argument == "--range" && hasValue == true && outOptions.Command == "format")
        {
            ++i;
            if (outOptions.RangeCount >= MAX_RANGES ||
                ParseRange(arguments[i], outOptions.Ranges[outOptions.RangeCount]) == false)
            {
                WriteError("luslc: --range takes OFFSET:LENGTH in bytes, for example 120:0; at most 64 ranges\n");
                return false;
            }
            ++outOptions.RangeCount;
        }
        else if (argument == "--show-style" && outOptions.Command == "format")
        {
            outOptions.ShouldShowStyle = true;
        }
        else if (argument == "--layout-stdin" && outOptions.Command == "format")
        {
            outOptions.HasLayoutInput = true;
        }
        else if (argument == "--check")
        {
            outOptions.ShouldCheck = true;
        }
        else if (argument == "--write")
        {
            outOptions.ShouldWrite = true;
        }
        else if (argument.starts_with("--") == false && outOptions.PathCount < compiler::MAX_SOURCE_FILES)
        {
            outOptions.Paths[outOptions.PathCount] = argument;
            ++outOptions.PathCount;
        }
        else if (argument.starts_with("--") == false)
        {
            Line line;
            line.Append("luslc: one call takes at most ");
            line.AppendUnsigned(compiler::MAX_SOURCE_FILES);
            line.Append(" FILE arguments, the shader snapshot limit; split the list into several calls\n");
            WriteError(line.GetView());
            return false;
        }
        else
        {
            return false;
        }
    }
    const bool hasPaths = outOptions.Command == "lsp" ? outOptions.PathCount == 0 : outOptions.PathCount > 0;
    return hasPaths == true &&
           (outOptions.RangeCount == 0 || (outOptions.PathCount == 1 && outOptions.ShouldShowStyle == false)) &&
           (outOptions.HasLayoutInput == false ||
            (outOptions.RangeCount != 0 && IsSlangPath(outOptions.Paths[0]) == true)) &&
           (outOptions.ShouldShowStyle == false ||
            (outOptions.ShouldCheck == false && outOptions.ShouldWrite == false)) &&
           (outOptions.ShouldCheck == false || outOptions.ShouldWrite == false);
}

[[nodiscard]] bool AppendText(std::string_view text, Array<char>& inoutText) noexcept
{
    return inoutText.TryAddRange(ludus::foundation::BorrowedView<const char>(text.data(), text.size())) == true;
}

/// Append `path:line` of `location`, or `<configuration>:line`.
[[nodiscard]] bool
AppendLocation(const Snapshot& snapshot, const language::SourceLocation& location, Array<char>& inoutText) noexcept
{
    Line line;
    line.Append(location.FileIndex == language::CONFIGURATION_SOURCE ? std::string_view("<configuration>")
                                                                     : snapshot.GetPath(location.FileIndex));
    line.Append(":");
    line.AppendUnsigned(location.Line);
    return AppendText(line.GetView(), inoutText);
}

/// Spelling of a resource kind in the report.
[[nodiscard]] std::string_view GetResourceKindName(language::ResourceKind kind) noexcept
{
    switch (kind)
    {
        case language::ResourceKind::Texture2D:
            return "Texture2D";
        case language::ResourceKind::Texture3D:
            return "Texture3D";
        case language::ResourceKind::TextureCube:
            return "TextureCube";
        case language::ResourceKind::Texture2DArray:
            return "Texture2DArray";
        case language::ResourceKind::DepthTexture2D:
            return "DepthTexture2D";
        case language::ResourceKind::ComparisonSampler:
            return "SamplerComparisonState";
        case language::ResourceKind::RWTexture2D:
            return "RWTexture2D";
        case language::ResourceKind::Sampler:
            return "SamplerState";
        case language::ResourceKind::ConstantBuffer:
            return "ConstantBuffer";
        case language::ResourceKind::StructuredBuffer:
            return "StructuredBuffer";
        case language::ResourceKind::RWStructuredBuffer:
            return "RWStructuredBuffer";
    }
    return {};
}

/// The build report of a lowered module, one tab-separated record per line:
/// `specialization <template location> <name> <generated name>`,
/// `groupshared-clear <entry location> <variable location> <unpadded bytes>`,
/// `binding <variable location> <name> <kind> <slot> [<count>]`,
/// `vertex-input <entry location> <name> <location>` and
/// `bounds-check <index location> <failure code>`.
/// Configured requests also report `configuration-read-mask <bits in --define order>`.
[[nodiscard]] bool
ComposeReport(const Snapshot& snapshot, const language::LoweringResult& result, Array<char>& outText) noexcept
{
    outText.Clear();
    if (result.ConfigurationReadMask.IsEmpty() == false)
    {
        if (AppendText("configuration-read-mask\t", outText) == false)
        {
            return false;
        }
        for (const ludus::foundation::uint8 readBit : result.ConfigurationReadMask)
        {
            if (AppendText(readBit != 0 ? "1" : "0", outText) == false)
            {
                return false;
            }
        }
        if (AppendText("\n", outText) == false)
        {
            return false;
        }
    }
    for (const language::SpecializationRecord& record : result.Specializations)
    {
        if (AppendText("specialization\t", outText) == false ||
            AppendLocation(snapshot, record.Template, outText) == false || AppendText("\t", outText) == false ||
            AppendText(record.Name.GetView(), outText) == false || AppendText("\t", outText) == false ||
            AppendText(record.GeneratedName.GetView(), outText) == false || AppendText("\n", outText) == false)
        {
            return false;
        }
    }
    for (const language::BindingRecord& record : result.Bindings)
    {
        Line slot;
        slot.AppendUnsigned(record.Slot);
        if (record.Count > 1)
        {
            slot.Append("\t");
            slot.AppendUnsigned(record.Count);
        }
        if (AppendText("binding\t", outText) == false || AppendLocation(snapshot, record.Variable, outText) == false ||
            AppendText("\t", outText) == false || AppendText(record.Name.GetView(), outText) == false ||
            AppendText("\t", outText) == false || AppendText(GetResourceKindName(record.Kind), outText) == false ||
            AppendText("\t", outText) == false || AppendText(slot.GetView(), outText) == false ||
            AppendText("\n", outText) == false)
        {
            return false;
        }
    }
    for (const language::VertexInputRecord& record : result.VertexInputs)
    {
        Line location;
        location.AppendUnsigned(record.Location);
        if (AppendText("vertex-input\t", outText) == false ||
            AppendLocation(snapshot, record.Entry, outText) == false || AppendText("\t", outText) == false ||
            AppendText(record.Name.GetView(), outText) == false || AppendText("\t", outText) == false ||
            AppendText(location.GetView(), outText) == false || AppendText("\n", outText) == false)
        {
            return false;
        }
    }
    for (const language::BoundsCheckSite& site : result.BoundsChecks)
    {
        Line code;
        code.AppendUnsigned(site.FailureCode);
        if (AppendText("bounds-check\t", outText) == false ||
            AppendLocation(snapshot, site.Location, outText) == false || AppendText("\t", outText) == false ||
            AppendText(code.GetView(), outText) == false || AppendText("\n", outText) == false)
        {
            return false;
        }
    }
    for (const language::GroupsharedClearRecord& record : result.GroupsharedClears)
    {
        Line bytes;
        bytes.AppendUnsigned(record.Bytes);
        if (AppendText("groupshared-clear\t", outText) == false ||
            AppendLocation(snapshot, record.Entry, outText) == false || AppendText("\t", outText) == false ||
            AppendLocation(snapshot, record.Variable, outText) == false || AppendText("\t", outText) == false ||
            AppendText(bytes.GetView(), outText) == false || AppendText("\n", outText) == false)
        {
            return false;
        }
    }
    return true;
}

/// True when a call is written as the compatible argument rule allowed.
[[nodiscard]] bool NeedsArgumentMigration(const Array<language::Diagnostic>& diagnostics) noexcept
{
    for (const language::Diagnostic& diagnostic : diagnostics)
    {
        if (diagnostic.Code == language::DiagnosticCode::UnnamedArgument ||
            diagnostic.Code == language::DiagnosticCode::LegacyArgumentMark ||
            diagnostic.Code == language::DiagnosticCode::LegacyArgumentName)
        {
            return true;
        }
    }
    return false;
}

int RunLowering(const Options& options, const filesystem::Directory& root) noexcept
{
    Snapshot snapshot;
    const BorrowedView<const BorrowedView<const char>> includeDirectories(options.IncludeDirectories.GetData(),
                                                                          options.IncludeDirectoryCount);
    if (snapshot.Initialize() == false || snapshot.TryAdd(root, options.Paths[0], true) == false ||
        snapshot.AddDependencies(root, includeDirectories) == false)
    {
        return EXIT_FAILED;
    }
    language::PreprocessRequest request;
    request.Files = snapshot.GetFiles();
    request.Source = MakeView(options.Paths[0]);
    request.Configuration =
        BorrowedView<const language::ConfigurationValue>(options.Defines.GetData(), options.DefineCount);
    request.IncludeDirectories = includeDirectories;
    language::LoweringOptions lowering = options.Lowering;
    lowering.Emit.ByteAddressRecords =
        BorrowedView<const BorrowedView<const char>>(options.ByteAddressRecords.GetData(),
                                                     options.ByteAddressRecordCount);
    language::LoweringResult result;
    const language::Status outcome = language::LowerToSlang(request, lowering, result);
    for (const language::Diagnostic& diagnostic : result.Diagnostics)
    {
        PrintDiagnostic(snapshot, diagnostic);
    }
    if (result.DroppedDiagnosticCount > 0)
    {
        Line line;
        line.Append("luslc: ");
        line.AppendUnsigned(result.DroppedDiagnosticCount);
        line.Append(" more diagnostics were not shown\n");
        WriteError(line.GetView());
    }
    if (outcome != language::Status::Ready)
    {
        if (NeedsArgumentMigration(result.Diagnostics) == true)
        {
            WriteError("luslc: this source has calls from before directional arguments; 'ludus render-graph "
                       "migrate-arguments' rewrites a render graph's sources and 'luslc migrate' other modules\n");
        }
        return EXIT_FAILED;
    }
    if (options.Command == "check")
    {
        return EXIT_OK;
    }
    if (options.Report.empty() == false)
    {
        Array<char> report;
        if (ComposeReport(snapshot, result, report) == false || WriteFile(options.Report, report) == false)
        {
            WriteError("luslc: the report file cannot be written\n");
            return EXIT_FAILED;
        }
    }
    const std::string_view text(result.Text.GetData(), result.Text.GetSize());
    if (options.Output.empty() == true)
    {
        return WriteAll(STANDARD_OUTPUT, text) == true ? EXIT_OK : EXIT_FAILED;
    }
    if (WriteFile(options.Output, result.Text) == false)
    {
        WriteError("luslc: the output file cannot be written\n");
        return EXIT_FAILED;
    }
    return EXIT_OK;
}

/// Append `--range OFFSET:LENGTH`.
void AppendRange(const language::FormatSpan& range, Line& inoutLine) noexcept
{
    inoutLine.Append("--range ");
    inoutLine.AppendUnsigned(range.Offset);
    inoutLine.Append(":");
    inoutLine.AppendUnsigned(range.Size);
}

/// Say why a range was refused and which ranges would format instead.
void PrintRefusal(const Options& options, const language::FormatRefusal& refusal) noexcept
{
    Line line;
    line.Append(options.Paths[0]);
    line.Append(": ");
    AppendRange(options.Ranges[refusal.SelectionIndex], line);
    line.Append(": ");
    line.Append(language::DescribeFormatRefusal(refusal.Reason));
    line.Append("\n");
    WriteError(line.GetView());
    if (refusal.Reason == language::FormatRefusalReason::IncompleteUnit || refusal.Statement.Size == 0)
    {
        return;
    }
    Line repair;
    repair.Append("luslc: use ");
    AppendRange(refusal.Statement, repair);
    if (refusal.Declaration.Size != 0)
    {
        repair.Append(" for the statement or ");
        AppendRange(refusal.Declaration, repair);
        repair.Append(" for its declaration");
    }
    repair.Append("\n");
    WriteError(repair.GetView());
}

/// Resolve the style of one source and print its diagnostics.
[[nodiscard]] bool
ResolveStyle(const filesystem::Directory& root, std::string_view path, language::FormatStyle& outStyle) noexcept
{
    const language::ShaderDialect dialect =
        IsSlangPath(path) == true ? language::ShaderDialect::Slang : language::ShaderDialect::Lusl;
    const language::Status resolved = language::ResolveFormatStyle(root, MakeView(path), dialect, outStyle);
    for (const language::StyleProperty& diagnostic : outStyle.Diagnostics)
    {
        const language::StyleRowText row = language::DescribeStyleProperty(diagnostic);
        WriteError(row.GetView());
        WriteError("\n");
    }
    if (resolved != language::Status::Ready && outStyle.Diagnostics.IsEmpty() == true)
    {
        WriteError("Cannot resolve the style. Free memory and retry.\n");
    }
    return resolved == language::Status::Ready;
}

[[nodiscard]] bool PrintStyle(std::string_view path, const language::FormatStyle& style) noexcept
{
    Line header;
    header.Append(path);
    header.Append(" Ludus v");
    header.AppendUnsigned(language::FORMAT_STYLE_VERSION);
    header.Append("\n");
    if (WriteAll(STANDARD_OUTPUT, header.GetView()) == false)
    {
        return false;
    }
    for (const language::StyleProperty& property : style.Properties)
    {
        const language::StyleRowText row = language::DescribeStyleProperty(property);
        if (WriteAll(STANDARD_OUTPUT, row.GetView()) == false || WriteAll(STANDARD_OUTPUT, "\n") == false)
        {
            return false;
        }
    }
    return true;
}

/// A source named on the command line, with its text as read.
struct FormatInput final
{
    std::string_view Path;
    std::string_view Text;
};

/// Print, check or write one formatted source, as the options ask.
[[nodiscard]] bool
PublishFormatted(const Options& options, const FormatInput& input, const language::FormatResult& result) noexcept
{
    const std::string_view formatted(result.Text.GetData(), result.Text.GetSize());
    if (options.ShouldCheck == true)
    {
        if (formatted != input.Text)
        {
            Line line;
            line.Append(input.Path);
            line.Append(IsSlangPath(input.Path) == true ? ": not formatted; run slang_format.py --write\n"
                                                        : ": not formatted; run luslc format --write\n");
            WriteError(line.GetView());
        }
        return formatted == input.Text;
    }
    if (options.ShouldWrite == false)
    {
        return WriteAll(STANDARD_OUTPUT, formatted);
    }
    if (formatted == input.Text)
    {
        return true;
    }
    PathText native;
    if (native.TryAssign(options.Root) != StringStatus::Ok || native.TryAppend("/") != StringStatus::Ok ||
        native.TryAppend(input.Path) != StringStatus::Ok || WriteFile(native.GetView(), result.Text) == false)
    {
        WriteError("luslc: a formatted file cannot be written\n");
        return false;
    }
    return true;
}

/// Read clang-format's output for the whole source from standard input.
[[nodiscard]] bool ReadLayout(Array<char>& outLayout) noexcept
{
    isize count = 1;
    while (count > 0 && outLayout.GetSize() <= compiler::MAX_SOURCE_BYTES)
    {
        count = ReadStandardInput(outLayout);
    }
    if (count != 0)
    {
        WriteError("luslc: the layout on standard input cannot be read or is larger than a source can be\n");
    }
    return count == 0;
}

int RunFormat(const Options& options, const filesystem::Directory& root) noexcept
{
    int exitCode = EXIT_OK;
    language::FormatStyle style;
    Array<char> layout;
    if (options.HasLayoutInput == true && ReadLayout(layout) == false)
    {
        return EXIT_FAILED;
    }
    const BorrowedView<const language::FormatSpan> ranges(options.Ranges.GetData(), options.RangeCount);
    for (usize i = 0; i < options.PathCount; ++i)
    {
        Snapshot snapshot;
        if (snapshot.Initialize() == false || snapshot.TryAdd(root, options.Paths[i], true) == false)
        {
            return EXIT_FAILED;
        }
        const std::string_view path = options.Paths[i];
        // The caller of --layout-stdin has already applied the style.
        if (options.HasLayoutInput == false && ResolveStyle(root, path, style) == false)
        {
            exitCode = EXIT_FAILED;
            continue;
        }
        if (options.ShouldShowStyle == true)
        {
            if (PrintStyle(path, style) == false)
            {
                return EXIT_FAILED;
            }
            continue;
        }
        if (IsSlangPath(path) == true && options.HasLayoutInput == false)
        {
            WriteError("luslc formats LUSL only. Format Slang with the SDK's ludus_tools/slang_format.py; "
                       "--show-style inspects its options.\n");
            return EXIT_FAILED;
        }
        const std::string_view text = ViewText(snapshot.GetFiles()[0].Text);
        language::FormatResult result;
        language::FormatRefusal refusal;
        language::Status status = language::Status::InvalidRequest;
        if (options.HasLayoutInput == true)
        {
            status = language::FormatSlangSelections(MakeView(text),
                                                     {layout.GetData(), layout.GetSize()},
                                                     ranges,
                                                     refusal,
                                                     result);
        }
        else if (options.RangeCount == 0)
        {
            status = language::FormatSource(MakeView(text), style, result);
        }
        else
        {
            status = language::FormatSelections(MakeView(text), style, ranges, refusal, result);
        }
        if (status == language::Status::InvalidRequest && options.RangeCount != 0)
        {
            WriteError("luslc: a --range lies outside the file or splits a UTF-8 character\n");
        }
        if (refusal.Reason != language::FormatRefusalReason::None)
        {
            PrintRefusal(options, refusal);
        }
        if (status != language::Status::Ready)
        {
            for (const language::Diagnostic& diagnostic : result.Diagnostics)
            {
                PrintDiagnostic(snapshot, diagnostic);
            }
            exitCode = EXIT_FAILED;
            continue;
        }
        if (PublishFormatted(options, FormatInput{ .Path = path, .Text = text }, result) == false)
        {
            exitCode = EXIT_FAILED;
        }
    }
    return exitCode;
}
} // namespace

int main(int argc, char** argv)
{
#if defined(LUDUS_PLATFORM_WINDOWS)
    // Generated Slang is a byte stream; text mode would translate line endings.
    (void)::_setmode(STANDARD_OUTPUT, _O_BINARY);
#endif
    if (argc > 1 && std::string_view(argv[1]) == "migrate")
    {
        const int exitCode = RunMigrate(argc, argv);
        if (exitCode == EXIT_USAGE)
        {
            WriteError(USAGE);
        }
        return exitCode;
    }
    Options options;
    const bool isValid = ParseArguments(argc, argv, options) == true &&
                         (options.Command == "format" || options.Command == "lsp" || options.PathCount == 1) &&
                         (options.Command == "check" || options.Command == "lower" || options.Command == "format" ||
                          options.Command == "lsp");
    if (isValid == false)
    {
        WriteError(USAGE);
        return EXIT_USAGE;
    }
    if (options.Command == "lsp")
    {
#if defined(LUDUS_PLATFORM_WINDOWS)
        // Base-protocol headers end in CRLF and Content-Length counts bytes; text mode would translate both.
        (void)::_setmode(STANDARD_INPUT, _O_BINARY);
#endif
        LanguageServiceOptions server;
        server.Root = options.HasRoot == true ? options.Root : std::string_view{};
        server.TranslationUnit = options.TranslationUnit;
        server.IncludeDirectories = BorrowedView<const BorrowedView<const char>>(options.IncludeDirectories.GetData(),
                                                                                 options.IncludeDirectoryCount);
        server.Configuration =
            BorrowedView<const language::ConfigurationValue>(options.Defines.GetData(), options.DefineCount);
        server.Style = options.Lowering.Check.Style;
        server.Arguments = options.Lowering.Check.Arguments;
        return RunLanguageServer(server);
    }
    filesystem::Directory root;
    if (root.Open(options.Root).Succeeded() == false)
    {
        WriteError("luslc: the --root directory cannot be opened\n");
        return EXIT_FAILED;
    }
    if (options.Command == "format")
    {
#if defined(LUDUS_PLATFORM_WINDOWS)
        // A layout keeps its own line endings.
        (void)::_setmode(STANDARD_INPUT, _O_BINARY);
#endif
        return RunFormat(options, root);
    }
    return RunLowering(options, root);
}
