#include "internal/project_descriptor_reader.h"

#include "internal/project_descriptor_limits.h"

#include <ludus/foundation/base/target.hpp>

namespace ludus::editor
{
namespace
{
using foundation::parsing::JsonValue;

// String views here adapt the FoundationParsing JsonValue counted-string API.
foundation::BorrowedView<const char> BorrowText(std::string_view text) noexcept
{
    return {text.data(), text.size()};
}

std::string_view GetText(foundation::BorrowedView<const char> text) noexcept
{
    return {text.GetDataOrNull(), text.GetSize()};
}

DescriptorReadResult DescribeError(DescriptorReadStatus status, std::string_view field, const char* message) noexcept
{
    return {status, BorrowText(field), message};
}

DescriptorReadResult ReportInvalid(std::string_view field, const char* message) noexcept
{
    return DescribeError(DescriptorReadStatus::InvalidProject, field, message);
}

// The supported sets are small, space-delimited identifier lists, including the
// native preset registry generated at configure time. Match whole identifiers.
bool ContainsWord(std::string_view words, std::string_view value) noexcept
{
    while (words.empty() == false)
    {
        const usize space = words.find(' ');
        if (words.substr(0, space) == value)
        {
            return true;
        }
        if (space == std::string_view::npos)
        {
            break;
        }
        words.remove_prefix(space + 1);
    }
    return false;
}

DescriptorReadResult CheckObject(std::string_view field, JsonValue object, std::string_view keys) noexcept
{
    if (object.Object() == false)
    {
        return ReportInvalid(field, "Expected a JSON object.");
    }
    for (usize index = 0; index < object.MemberCount(); ++index)
    {
        std::string_view key;
        JsonValue member;
        if (object.MemberAt(index, key, member) == false || ContainsWord(keys, key) == false)
        {
            return ReportInvalid(key, "Remove the unknown field or correct its spelling.");
        }
    }
    return {};
}

bool ReadText(JsonValue value, usize limit, std::string_view& outText) noexcept
{
    return value.String(outText) == true && outText.size() <= limit && outText.find('\0') == std::string_view::npos;
}

bool ReadText(JsonValue value, usize limit, foundation::BorrowedView<const char>& outText) noexcept
{
    std::string_view text;
    if (ReadText(value, limit, text) == false)
    {
        return false;
    }
    outText = BorrowText(text);
    return true;
}

bool IsRelativePath(std::string_view value) noexcept
{
    if (value.empty() == true || value.starts_with('/') == true || value.starts_with(':') == true)
    {
        return false;
    }
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
    if (value.starts_with('\\') == true || (value.size() >= 2 && value[1] == ':'))
    {
        return false;
    }
#endif
    return true;
}

enum class TokenKind : foundation::uint8
{
    Target,
    Component,
    Feature,
    Version,
};

bool IsValidToken(std::string_view text, TokenKind kind) noexcept
{
    for (usize index = 0; index < text.size(); ++index)
    {
        const char letter = text[index];
        const bool isLetter = (letter >= 'A' && letter <= 'Z') || (letter >= 'a' && letter <= 'z');
        const bool isDigit = letter >= '0' && letter <= '9';
        if (isLetter == true || (isDigit == true && (index != 0 || kind != TokenKind::Component)))
        {
            continue;
        }
        if (kind == TokenKind::Target && letter == '_')
        {
            continue;
        }
        if (index == 0 || kind == TokenKind::Component)
        {
            return false;
        }
        if (letter != '.' && letter != '_' && letter != '-' &&
            (letter != '+' || (kind != TokenKind::Target && kind != TokenKind::Version)))
        {
            return false;
        }
    }
    return text.empty() == false;
}

bool IsValidTokenList(JsonValue list, usize maxCount, TokenKind kind, usize maxBytes) noexcept
{
    if (list.Valid() == false)
    {
        return true;
    }
    if (list.Array() == false || list.Count() > maxCount)
    {
        return false;
    }
    for (usize index = 0; index < list.Count(); ++index)
    {
        std::string_view text;
        if (ReadText(list.At(index), maxBytes, text) == false || IsValidToken(text, kind) == false)
        {
            return false;
        }
        for (usize earlier = 0; earlier < index; ++earlier)
        {
            std::string_view previous;
            if (list.At(earlier).String(previous) == true && previous == text)
            {
                return false;
            }
        }
    }
    return true;
}

DescriptorReadResult ReadRun(JsonValue run, ProjectDescriptorFields& outFields) noexcept
{
    const DescriptorReadResult shape = CheckObject("run", run, "cwd args");
    if (shape.Status != DescriptorReadStatus::Ok)
    {
        return shape;
    }
    if (ReadText(run.Get("cwd"), limits::MAX_PATH_BYTES, outFields.WorkingDirectory) == false ||
        IsRelativePath(GetText(outFields.WorkingDirectory)) == false)
    {
        return ReportInvalid("run.cwd", "Choose a relative working directory within 4096 UTF-8 bytes.");
    }
    outFields.Arguments = run.Get("args");
    if (outFields.Arguments.Array() == false || outFields.Arguments.Count() > limits::MAX_ARGUMENT_COUNT)
    {
        return ReportInvalid("run.args", "Supply an array of at most 64 arguments.");
    }
    usize total = 0;
    for (usize index = 0; index < outFields.Arguments.Count(); ++index)
    {
        std::string_view argument;
        if (ReadText(outFields.Arguments.At(index), limits::MAX_ARGUMENT_BYTES, argument) == false)
        {
            return ReportInvalid("run.args", "Use strings within 4096 UTF-8 bytes, without NUL.");
        }
        total += argument.size();
    }
    return total <= limits::MAX_ARGUMENTS_TOTAL_BYTES ? DescriptorReadResult{}
                                                      : ReportInvalid("run.args", "Reduce arguments to 32 KiB total.");
}

DescriptorReadResult ReadRequirements(JsonValue root, ProjectDescriptorFields& inoutFields) noexcept
{
    const JsonValue engine = root.Get("engine");
    if (inoutFields.IsCmake == true)
    {
        const DescriptorReadResult shape = CheckObject("engine", engine, "version components features");
        if (shape.Status != DescriptorReadStatus::Ok)
        {
            return shape;
        }
        if (ReadText(engine.Get("version"), limits::MAX_VERSION_BYTES, inoutFields.EngineVersion) == false ||
            IsValidToken(GetText(inoutFields.EngineVersion), TokenKind::Version) == false)
        {
            return ReportInvalid("engine.version", "Specify an exact release token within 128 bytes.");
        }
        inoutFields.Components = engine.Get("components");
        inoutFields.Features = engine.Get("features");
        if (IsValidTokenList(inoutFields.Components,
                             limits::MAX_COMPONENT_COUNT,
                             TokenKind::Component,
                             limits::MAX_COMPONENT_BYTES) == false)
        {
            return ReportInvalid(
                "engine.components",
                "Use at most 64 distinct alphanumeric component names, each starting with a letter and "
                "within 128 bytes.");
        }
        if (IsValidTokenList(inoutFields.Features,
                             limits::MAX_FEATURE_COUNT,
                             TokenKind::Feature,
                             limits::MAX_FEATURE_BYTES) == false)
        {
            return ReportInvalid("engine.features", "Use at most 64 distinct feature tokens, each within 128 bytes.");
        }
    }
    else if (engine.Valid() == true)
    {
        return ReportInvalid("engine", "Remove the engine requirement for a Ludus provider.");
    }

    const JsonValue projectTemplate = root.Get("template");
    if (projectTemplate.Valid() == false)
    {
        return {};
    }
    const DescriptorReadResult shape = CheckObject("template", projectTemplate, "id version");
    if (shape.Status != DescriptorReadStatus::Ok)
    {
        return shape;
    }
    if (ReadText(projectTemplate.Get("id"), limits::MAX_TEMPLATE_ID_BYTES, inoutFields.TemplateId) == false ||
        IsValidToken(GetText(inoutFields.TemplateId), TokenKind::Feature) == false)
    {
        return ReportInvalid("template.id", "Choose an identifier token within 128 bytes.");
    }
    constexpr foundation::uint64 MAX_TEMPLATE_VERSION = 1000000;
    foundation::float64 version = 0;
    if (projectTemplate.Get("version").Number(version) == false || version < 1 || version > MAX_TEMPLATE_VERSION ||
        static_cast<foundation::float64>(static_cast<foundation::uint64>(version)) != version)
    {
        return ReportInvalid("template.version", "Choose a whole-number version between 1 and 1000000.");
    }
    inoutFields.TemplateVersion = static_cast<foundation::uint64>(version);
    return {};
}

DescriptorReadResult ReadProject(JsonValue root, ProjectDescriptorFields& outFields) noexcept
{
    const JsonValue versionValue = root.Get("version");
    if (versionValue.Valid() == false)
    {
        return ReportInvalid("version", "Supply descriptor version 1 or 2.");
    }
    foundation::float64 version = 0;
    if (versionValue.Number(version) == false || (version != 1 && version != 2))
    {
        return DescribeError(DescriptorReadStatus::UnsupportedVersion,
                             "version",
                             "Choose supported descriptor version 1 or 2.");
    }
    outFields.Version = static_cast<foundation::uint32>(version);
    const DescriptorReadResult shape =
        CheckObject("project",
                    root,
                    version == 1 ? "version name provider source_dir preset target run"
                                 : "version name provider source_dir preset target run engine template");
    if (shape.Status != DescriptorReadStatus::Ok)
    {
        return shape;
    }
    if (ReadText(root.Get("name"), limits::MAX_NAME_BYTES, outFields.Name) == false || outFields.Name.IsEmpty() == true)
    {
        return ReportInvalid("name", "Enter a nonempty name within 128 UTF-8 bytes, without NUL.");
    }
    std::string_view provider;
    if (root.Get("provider").String(provider) == false || (provider != "cmake" && provider != "ludus"))
    {
        return ReportInvalid("provider", "Choose 'cmake' or 'ludus'.");
    }
    outFields.IsCmake = provider == "cmake";
    if (ReadText(root.Get("source_dir"), limits::MAX_PATH_BYTES, outFields.SourceDirectory) == false ||
        IsRelativePath(GetText(outFields.SourceDirectory)) == false)
    {
        return ReportInvalid("source_dir", "Choose a relative source directory within 4096 UTF-8 bytes.");
    }
    if (ReadText(root.Get("preset"), limits::MAX_FILE_BYTES, outFields.Preset) == false ||
        (ContainsWord("linux-clang-debug linux-clang-development", GetText(outFields.Preset)) == false &&
         (version == 1 || ContainsWord(GetNativeProjectProfileNames(), GetText(outFields.Preset)) == false)))
    {
        return ReportInvalid("preset",
                             "Choose a supported native preset (linux-clang-debug or linux-clang-development for v1).");
    }
    if (ReadText(root.Get("target"), limits::MAX_TARGET_BYTES, outFields.Target) == false ||
        IsValidToken(GetText(outFields.Target), TokenKind::Target) == false)
    {
        return ReportInvalid("target", "Enter a target matching [A-Za-z0-9_][A-Za-z0-9_.+-]* within 256 bytes.");
    }
    const DescriptorReadResult run = ReadRun(root.Get("run"), outFields);
    if (run.Status != DescriptorReadStatus::Ok || version == 1)
    {
        return run;
    }
    return ReadRequirements(root, outFields);
}
} // namespace

const char* GetNativeProjectProfileNames() noexcept
{
    return LUDUS_EDITOR_NATIVE_PROJECT_PROFILES;
}

DescriptorReadResult ProjectDescriptorReader::Read(foundation::BorrowedView<const char> bytes) noexcept
{
    mFields = {};
    if (bytes.IsValid() == false || bytes.IsEmpty() == true || bytes.GetSize() > limits::MAX_FILE_BYTES)
    {
        return ReportInvalid("project", "Supply a nonempty JSON descriptor within 64 KiB.");
    }
    foundation::parsing::ParseError error;
    foundation::parsing::JsonLimits bounds;
    bounds.MaxInputBytes = limits::MAX_FILE_BYTES;
    const std::string_view input = GetText(bytes);
    if (input.find('\0') != std::string_view::npos)
    {
        return ReportInvalid("project", "Remove the NUL byte from the descriptor.");
    }
    const foundation::parsing::ParseStatus status = mDocument.Read(input, error, bounds);
    if (status == foundation::parsing::ParseStatus::OutOfMemory)
    {
        return DescribeError(DescriptorReadStatus::OutOfMemory,
                             "project",
                             "Could not allocate the descriptor workspace. Free memory and retry.");
    }
    if (status != foundation::parsing::ParseStatus::Ok)
    {
        return ReportInvalid("project", "Supply valid UTF-8 JSON with unique field names.");
    }
    ProjectDescriptorFields fields;
    const DescriptorReadResult result = ReadProject(mDocument.Root(), fields);
    if (result.Status == DescriptorReadStatus::Ok)
    {
        mFields = fields;
    }
    return result;
}
} // namespace ludus::editor
