#include "internal/format_style.hpp"

#include <ludus/foundation/base/parse_number.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include "internal/name_style.hpp"

namespace ludus::tooling::shader_language::internal
{
namespace
{
enum class Kind : uint8
{
    Width,
    Number,
    Boolean,
    Choice,
    Columns,
    Marker
};

struct Option final
{
    std::string_view Key;
    std::string_view Default;
    Kind Type;
    std::string_view Choices = "";
};

// The versioned preset and validation schema share a single leaf table. See
// docs/architecture/shader-formatting.md#preset-examples for the two projections.
constexpr core::StaticArray OPTIONS = {
    Option{"ColumnLimit", "120", Kind::Number},
    Option{"IndentWidth", "4", Kind::Width},
    Option{"ContinuationIndentWidth", "4", Kind::Width},
    Option{"TabWidth", "4", Kind::Width},
    Option{"UseTab",
           "Never",
           Kind::Choice,
           "Never|ForIndentation|ForContinuationAndIndentation|AlignWithSpaces|Always"},
    Option{"MaxEmptyLinesToKeep", "1", Kind::Number},
    Option{"IndentCaseLabels", "true", Kind::Boolean},
    Option{"BreakBeforeBraces",
           "Allman",
           Kind::Choice,
           "Allman|Attach|Linux|Mozilla|Stroustrup|WebKit|GNU|Whitesmiths|Custom"},
    Option{"AllowShortBlocksOnASingleLine", "Empty", Kind::Choice, "Never|Empty|Always"},
    Option{"AllowShortFunctionsOnASingleLine", "Empty", Kind::Choice, "None|InlineOnly|Empty|Inline|All"},
    Option{"AllowShortIfStatementsOnASingleLine", "Never", Kind::Choice, "Never|WithoutElse|OnlyFirstIf|AllIfsAndElse"},
    Option{"AllowShortLoopsOnASingleLine", "false", Kind::Boolean},
    Option{"AlignAfterOpenBracket", "true", Kind::Boolean},
    Option{"AllowAllArgumentsOnNextLine", "false", Kind::Boolean},
    Option{"AllowAllParametersOfDeclarationOnNextLine", "false", Kind::Boolean},
    Option{"PackArguments.BinPack", "BinPack", Kind::Choice, "BinPack|OnePerLine|AlwaysOnePerLine"},
    Option{"PackParameters.BinPack", "OnePerLine", Kind::Choice, "BinPack|OnePerLine|AlwaysOnePerLine"},
    Option{"BreakBeforeCloseBracketFunction", "false", Kind::Boolean},
    Option{"PenaltyBreakBeforeFirstCallParameter", "100", Kind::Number},
    Option{"PenaltyBreakAssignment", "100", Kind::Number},
    Option{"BreakBeforeBinaryOperators", "NonAssignment", Kind::Choice, "None|NonAssignment|All"},
    Option{"AlignOperands", "AlignAfterOperator", Kind::Choice, "DontAlign|Align|AlignAfterOperator"},
    Option{"BreakBeforeTernaryOperators", "true", Kind::Boolean},
    Option{"SpaceBeforeAssignmentOperators", "true", Kind::Boolean},
    Option{"SpaceBeforeParens",
           "ControlStatements",
           Kind::Choice,
           "Never|ControlStatements|ControlStatementsExceptControlMacros|NonEmptyParentheses|Always|Custom"},
    Option{"SpacesInParens", "Never", Kind::Choice, "Never|Custom"},
    Option{"SpacesInSquareBrackets", "false", Kind::Boolean},
    Option{"Cpp11BracedListStyle", "Block", Kind::Choice, "Block|FunctionCall|AlignFirstComment"},
    Option{"QualifierAlignment", "Leave", Kind::Choice, "Leave|Left|Right|Custom"},
    Option{"PointerAlignment", "Left", Kind::Choice, "Left|Right|Middle"},
    Option{"ReferenceAlignment", "Left", Kind::Choice, "Left|Right|Middle|Pointer"},
    Option{"AlignConsecutiveDeclarations",
           "Consecutive",
           Kind::Choice,
           "None|Consecutive|AcrossEmptyLines|AcrossComments|AcrossEmptyLinesAndComments"},
    Option{"AlignConsecutiveAssignments.Enabled", "true", Kind::Boolean},
    Option{"AlignConsecutiveAssignments.AlignCompound", "true", Kind::Boolean},
    Option{"AlignConsecutiveAssignments.AcrossEmptyLines", "false", Kind::Boolean},
    Option{"AlignConsecutiveAssignments.AcrossComments", "false", Kind::Boolean},
    Option{"AlignTrailingComments.Kind", "Always", Kind::Choice, "Leave|Always|Never"},
    Option{"AlignTrailingComments.OverEmptyLines", "0", Kind::Number},
    Option{"SpacesBeforeTrailingComments", "2", Kind::Number},
    Option{"ReflowComments", "Always", Kind::Choice, "Never|IndentOnly|Always"},
    Option{"IndentPPDirectives", "AfterHash", Kind::Choice, "None|AfterHash|BeforeHash"},
    Option{"PPIndentWidth", "4", Kind::Width},
    Option{"AlignConsecutiveMacros",
           "Consecutive",
           Kind::Choice,
           "None|Consecutive|AcrossEmptyLines|AcrossComments|AcrossEmptyLinesAndComments"},
    Option{"AlignEscapedNewlines", "Left", Kind::Choice, "DontAlign|Left|Right|LeftWithLastLine"},
    Option{"SortIncludes.Enabled", "false", Kind::Boolean},
    Option{"IncludeBlocks", "Preserve", Kind::Choice, "Preserve|Merge|Regroup"},
    Option{"Ludus.Inheritance.UnsupportedOptions", "Warn", Kind::Choice, "Warn|Ignore|Error"},
    // clang-format formats Slang. ClangFormat keeps a repository's .clang-format in charge of it.
    Option{"Ludus.Slang.StyleSource", "Shader", Kind::Choice, "Shader|ClangFormat"},
    Option{"Ludus.Wrapping.MaxAlignmentColumn", "80", Kind::Number},
    Option{"Ludus.Wrapping.PreferFewerLines", "true", Kind::Boolean},
    Option{"Ludus.Wrapping.PreferInlineAssignmentOnTie", "true", Kind::Boolean},
    Option{"Ludus.Wrapping.Fallback", "BreakAfterAssignment", Kind::Choice},
    Option{"Ludus.Wrapping.NestedCalls", "WrapOuterFirst", Kind::Choice},
    Option{"Ludus.Wrapping.MemberChains", "BreakBeforeMethodsThenFields", Kind::Choice},
    Option{"Ludus.Wrapping.KeepIndexingAndSwizzlesAttached", "true", Kind::Boolean},
    Option{"Ludus.Declarations.LocalColumns", "[QualifiedType, Name, Assignment]", Kind::Columns},
    Option{"Ludus.Declarations.ParameterColumns", "[Qualifier, Type, Name]", Kind::Columns},
    Option{"Ludus.Declarations.StructColumns", "[Type, Name, Semantic]", Kind::Columns},
    Option{"Ludus.Declarations.PreserveStructFieldOrder", "true", Kind::Boolean},
    Option{"Ludus.Declarations.PreserveBlankLineGroups", "true", Kind::Boolean},
    Option{"Ludus.Expressions.MultilineConditions", "AlignLeadingOperatorsAndOperands", Kind::Choice},
    Option{"Ludus.Expressions.MultilineFor", "OneClausePerLine", Kind::Choice},
    Option{"Ludus.Expressions.MultilineTernary", "SeparateBranches", Kind::Choice},
    Option{"Ludus.Expressions.ChainedTernary", "AlignedCascade", Kind::Choice},
    Option{"Ludus.Initializers.ScalarMatrixConstructors", "RightAlignedGrid", Kind::Choice},
    Option{"Ludus.Initializers.OtherMatrixConstructors", "AsCalls", Kind::Choice},
    Option{"Ludus.Initializers.ScalarArrays", "PreserveRowsOtherwisePack", Kind::Choice},
    Option{"Ludus.Initializers.StructuredArrays", "OnePerLineWhenMultiline", Kind::Choice},
    Option{"Ludus.Initializers.AlignNumericColumns", "true", Kind::Boolean},
    Option{"Ludus.Attributes.Lists", "CompactOtherwiseOnePerLine", Kind::Choice},
    Option{"Ludus.Comments.PreserveDiagramsAndCode", "true", Kind::Boolean},
    Option{"Ludus.Comments.PreserveArgumentComments", "true", Kind::Boolean},
    Option{"Ludus.Comments.DropAlignmentBeforeWrapping", "true", Kind::Boolean},
    Option{"Ludus.Comments.ReflowDocumentation", "true", Kind::Boolean},
    Option{"Ludus.Comments.AlignParameterDescriptions", "true", Kind::Boolean},
    Option{"Ludus.Comments.SeparateDocumentationSections", "true", Kind::Boolean},
    Option{"Ludus.Overrides.Disable", "// lusl-format off", Kind::Marker},
    Option{"Ludus.Overrides.Enable", "// lusl-format on", Kind::Marker},
    Option{"Ludus.Overrides.SkipNext", "// lusl-format skip", Kind::Marker},
    Option{"Ludus.Overrides.KeepLineBreaksNext", "// lusl-format keep", Kind::Marker},
};
constexpr usize MAX_INDENT_WIDTH = 32;
constexpr uint64 MAX_OPTION_NUMBER = 0xffffffffU;
constexpr std::string_view UNSUPPORTED_POLICY = "Ludus.Inheritance.UnsupportedOptions";

[[nodiscard]] bool ContainsChoice(std::string_view choices, std::string_view value) noexcept
{
    while (choices.empty() == false)
    {
        const usize end = choices.find('|');
        if (choices.substr(0, end) == value)
        {
            return true;
        }
        if (end == std::string_view::npos)
        {
            break;
        }
        choices.remove_prefix(end + 1);
    }
    return false;
}

[[nodiscard]] bool AreColumnsValid(std::string_view value, std::string_view allowed) noexcept
{
    value = value.substr(1, value.size() - 2);
    while (value.empty() == false)
    {
        const usize end = value.find(", ");
        const std::string_view item = value.substr(0, end);
        const usize start = allowed.find(item);
        if (start == std::string_view::npos || start == 0 || (allowed[start - 1] != ' ' && allowed[start - 1] != '[') ||
            (allowed[start + item.size()] != ',' && allowed[start + item.size()] != ']'))
        {
            return false;
        }
        if (end == std::string_view::npos)
        {
            break;
        }
        value.remove_prefix(end + 2);
        if (value.find(item) != std::string_view::npos)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool IsValidValue(const Option& option, const StyleProperty& property, bool isList) noexcept
{
    const std::string_view value = property.Value.GetView();
    if (isList != (option.Type == Kind::Columns))
    {
        return false;
    }
    switch (option.Type)
    {
        case Kind::Boolean:
            return value == "true" || value == "false";
        case Kind::Width:
        case Kind::Number: {
            uint64 number = 0;
            if (ParseUint64(value.data(), value.size(), number) != NumberParseStatus::Success)
            {
                return false;
            }
            return option.Type == Kind::Width ? number > 0 && number <= MAX_INDENT_WIDTH : number <= MAX_OPTION_NUMBER;
        }
        case Kind::Choice:
            return value == option.Default || ContainsChoice(option.Choices, value) == true;
        case Kind::Columns:
            return AreColumnsValid(value, option.Default);
        case Kind::Marker:
            return value.starts_with("//") == true && value.size() > 2;
    }
    return false;
}

[[nodiscard]] Status UnknownKey(FormatStyle& inoutStyle, const StyleProperty& property) noexcept
{
    std::string_view closest = "BasedOnStyle";
    const std::string_view name = property.Key.GetView();
    uint32 distance = EditDistanceIgnoreCase(name, closest);
    for (const Option& option : OPTIONS)
    {
        const uint32 candidate = EditDistanceIgnoreCase(name, option.Key);
        if (candidate < distance)
        {
            distance = candidate;
            closest = option.Key;
        }
    }
    StyleText message;
    (void)message.TryAssign("Unknown shader option. Open configuration and remove it or use ");
    (void)message.TryAppend(closest);
    (void)message.TryAppend(".");
    return RejectStyle(inoutStyle, property, message.GetView());
}

[[nodiscard]] Status Record(FormatStyle& inoutStyle, const StyleProperty& property) noexcept
{
    if (inoutStyle.Properties.GetSize() >= MAX_STYLE_ENTRIES)
    {
        return RejectStyle(inoutStyle, property, "Reduce the number of inherited properties.");
    }
    return inoutStyle.Properties.TryAdd(property) == true ? Status::Ready : Status::OutOfMemory;
}

[[nodiscard]] bool IsProtected(std::string_view key) noexcept
{
    return ContainsChoice(
               "SortIncludes|IncludeBlocks|QualifierAlignment|QualifierOrder|InsertBraces|RemoveBracesLLVM|"
               "RemoveParentheses|RemoveSemicolon|InsertTrailingCommas|FixNamespaceComments|SortUsingDeclarations|"
               "Ludus.Declarations.PreserveStructFieldOrder",
               key) == true ||
           ContainsChoice("SortIncludes.Enabled|SortIncludes.IgnoreCase|SortIncludes.IgnoreExtension", key) == true;
}

[[nodiscard]] Status ApplyEntry(const StyleEntry& entry, bool isClang, FormatStyle& inoutStyle) noexcept
{
    StyleProperty property = entry.Property;
    const std::string_view name = entry.Property.Key.GetView();
    const std::string_view value = entry.Property.Value.GetView();
    if (name == "BasedOnStyle" || (isClang == true && name == "Language"))
    {
        return Status::Ready;
    }
    if (entry.IsMap == true)
    {
        for (const Option& option : OPTIONS)
        {
            if (option.Key.starts_with(name) == true && option.Key.size() > name.size() &&
                option.Key[name.size()] == '.')
            {
                return Status::Ready;
            }
            if (option.Key == name && (isClang == false || name.starts_with("AlignConsecutive") == false))
            {
                return RejectStyle(inoutStyle, property, "Replace the mapping with a single value.");
            }
        }
        if (isClang == false)
        {
            return UnknownKey(inoutStyle, property);
        }
        return Status::Ready;
    }
    if (IsProtected(name) == true)
    {
        for (const Option& option : OPTIONS)
        {
            if (name == option.Key && IsValidValue(option, property, entry.IsList) == false)
            {
                return RejectStyle(inoutStyle,
                                   property,
                                   "Invalid protected value. Remove this option to preserve source order.");
            }
        }
        if (name == "SortIncludes" && ContainsChoice("true|false|Never|CaseSensitive|CaseInsensitive", value) == false)
        {
            return RejectStyle(inoutStyle, property, "Remove SortIncludes or set its Enabled field to false.");
        }
        property.Disposition = StyleDisposition::Protected;
        (void)property.Repair.TryAssign(
            "Preserve token and field order. Remove this option to keep shader protections.");
    }
    else if (isClang == true && ContainsChoice("AccessModifierOffset|IndentAccessModifiers|NamespaceIndentation|"
                                               "AlwaysBreakTemplateDeclarations|DerivePointerAlignment",
                                               name) == true)
    {
        property.Disposition = StyleDisposition::Inapplicable;
        (void)property.Repair.TryAssign("This C++ setting has no shader equivalent.");
    }
    else
    {
        if (isClang == true && (name == "BinPackParameters" || name == "BinPackArguments"))
        {
            if (value != "true" && value != "false")
            {
                return RejectStyle(inoutStyle, property, "Use true or false.");
            }
            (void)property.Key.TryAssign(name == "BinPackParameters" ? "PackParameters.BinPack"
                                                                     : "PackArguments.BinPack");
            (void)property.Value.TryAssign(value == "true" ? "BinPack" : "OnePerLine");
            property.Disposition = StyleDisposition::Translated;
            (void)property.Repair.TryAssign("Legacy BinPack flag. Use the nested BinPack option.");
        }
        if (isClang == true && name == "AlignAfterOpenBracket" && (value == "Align" || value == "DontAlign"))
        {
            (void)property.Value.TryAssign(value == "Align" ? "true" : "false");
            property.Disposition = StyleDisposition::Translated;
            (void)property.Repair.TryAssign("Legacy bracket alignment. Use true or false.");
        }
        for (const Option& option : OPTIONS)
        {
            if (option.Key != property.Key.GetView() || (isClang == true && name.starts_with("Ludus.") == true))
            {
                continue;
            }
            if (IsValidValue(option, property, entry.IsList) == false)
            {
                StyleText repair;
                (void)repair.TryAssign("Invalid value. Open configuration and use the Ludus default ");
                (void)repair.TryAppend(option.Default);
                (void)repair.TryAppend(".");
                return RejectStyle(inoutStyle, property, repair.GetView());
            }
            if (name == "AlignConsecutiveDeclarations")
            {
                property.Disposition = StyleDisposition::Translated;
                (void)property.Repair.TryAssign("Only contiguous local, parameter and struct groups are eligible. Use "
                                                "Ludus.Declarations for columns.");
            }
            return Record(inoutStyle, property);
        }
        if (isClang == false)
        {
            return UnknownKey(inoutStyle, property);
        }
        property.Disposition = StyleDisposition::Unsupported;
        (void)property.Repair.TryAssign(
            "Unsupported clang option. Remove it or override a supported property in .lusl-format.");
    }
    return Record(inoutStyle, property);
}

[[nodiscard]] Status ValidateEffectiveStyle(FormatStyle& inoutStyle) noexcept
{
    std::string_view policy;
    constexpr usize MARKER_COUNT = 4;
    StaticArray<const StyleProperty*, MARKER_COUNT> markers{};
    usize count = 0;
    for (const StyleProperty& property : inoutStyle.Properties)
    {
        if (property.Disposition != StyleDisposition::Compatible)
        {
            continue;
        }
        if (property.Key.GetView() == UNSUPPORTED_POLICY)
        {
            policy = property.Value.GetView();
        }
        if (property.Key.GetView().starts_with("Ludus.Overrides.") == false)
        {
            continue;
        }
        usize index = 0;
        while (index < count && markers[index]->Key.GetView() != property.Key.GetView())
        {
            ++index;
        }
        if (index == count)
        {
            if (count == markers.GetSize())
            {
                return RejectStyle(inoutStyle, property, "Too many override markers.");
            }
            ++count;
        }
        markers[index] = &property;
    }
    for (usize i = 0; i < count; ++i)
    {
        for (usize j = 0; j < i; ++j)
        {
            if (markers[i]->Value.GetView() == markers[j]->Value.GetView())
            {
                return RejectStyle(inoutStyle,
                                   markers[i]->Line == 0 ? *markers[j] : *markers[i],
                                   "Choose distinct comment markers for each override.");
            }
        }
    }
    for (const StyleProperty& property : inoutStyle.Properties)
    {
        if (property.Disposition != StyleDisposition::Unsupported || policy == "Ignore")
        {
            continue;
        }
        if (policy == "Error")
        {
            return RejectStyle(inoutStyle, property, property.Repair.GetView());
        }
        bool hasWarning = false;
        for (const StyleProperty& warning : inoutStyle.Diagnostics)
        {
            if (warning.Key.GetView() == property.Key.GetView())
            {
                hasWarning = true;
            }
        }
        if (hasWarning == false && inoutStyle.Diagnostics.GetSize() < MAX_STYLE_DIAGNOSTICS &&
            inoutStyle.Diagnostics.TryAdd(property) == false)
        {
            return Status::OutOfMemory;
        }
    }
    return Status::Ready;
}
} // namespace

Status ApplyStyleLayers(const Array<StyleLayer>& layers, FormatStyle& inoutStyle) noexcept
{
    for (const Option& option : OPTIONS)
    {
        StyleProperty property;
        (void)property.Path.TryAssign("Ludus");
        (void)property.Key.TryAssign(option.Key);
        (void)property.Value.TryAssign(option.Default);
        if (inoutStyle.Properties.TryAdd(property) == false)
        {
            return Status::OutOfMemory;
        }
    }
    for (usize i = layers.GetSize(); i > 0; --i)
    {
        const StyleLayer& layer = layers[i - 1];
        for (const StyleEntry& entry : layer.Entries)
        {
            if (entry.Section != layer.CommonSection && entry.Section != layer.CppSection)
            {
                continue;
            }
            const Status status = ApplyEntry(entry, layer.IsClang, inoutStyle);
            if (status != Status::Ready)
            {
                return status;
            }
        }
    }
    return ValidateEffectiveStyle(inoutStyle);
}

std::string_view ReadStyleValue(const FormatStyle* styleOrNull, std::string_view key) noexcept
{
    std::string_view value;
    if (styleOrNull == nullptr)
    {
        for (const Option& option : OPTIONS)
        {
            if (option.Key == key)
            {
                value = option.Default;
                break;
            }
        }
    }
    else
    {
        const StyleProperty* propertyOrNull = styleOrNull->FindOrNull({key.data(), key.size()});
        if (propertyOrNull != nullptr)
        {
            value = propertyOrNull->Value.GetView();
        }
    }
    return value;
}

usize ReadStyleWidth(const FormatStyle* styleOrNull, std::string_view key) noexcept
{
    const std::string_view value = ReadStyleValue(styleOrNull, key);
    uint64 width = 0;
    if (ParseUint64(value.data(), value.size(), width) != NumberParseStatus::Success || width > MAX_OPTION_NUMBER)
    {
        return 0;
    }
    return static_cast<usize>(width);
}
} // namespace ludus::tooling::shader_language::internal
