// Migration of call arguments to directional bindings
// (docs/modules/tooling/shader-language.md#argument-migration). Every name and direction comes from
// the checked model; the raw text is scanned only to find uses that no program compiles, which stop
// a rename instead of being guessed.

#include <ludus/tooling/shader_language/argument_migration.hpp>

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/tooling/shader_compiler/compiler.hpp>
#include <ludus/tooling/shader_language/parameter_bindings.hpp>
#include <ludus/tooling/shader_language/semantic.hpp>
#include <ludus/tooling/shader_language/syntax.hpp>

#include "internal/diagnostic_sink.hpp"
#include "internal/keywords.hpp"
#include "internal/lexer.hpp"
#include "internal/name_style.hpp"
#include "internal/slang_names.hpp"
#include "internal/token_text.hpp"

namespace ludus::tooling::shader_language
{
namespace
{
using foundation::Array;
using foundation::BorrowedView;
using foundation::uint16;
using foundation::uint32;
using foundation::uint8;
using foundation::usize;
using internal::ComposeMessage;
using shader_compiler::SourceFile;

/// No record at an index.
constexpr uint32 NO_RECORD = 0xffffffffU;

/// What the tree says about an identifier token.
enum class TokenRole : uint8
{
    /// Nothing resolved: a name in an unused template, or no name at all.
    Unknown,
    /// A name that resolved, or the name of a declaration.
    Resolved,
    /// A member, field designator, attribute or semantic, which no parameter can capture.
    Qualified,
    /// The label of an argument that resolved.
    BoundLabel,
    /// The label of an argument that did not resolve.
    LooseLabel,
};

[[nodiscard]] std::string_view ViewText(const BorrowedView<const char>& view) noexcept
{
    return view.IsValid() == true ? std::string_view(view.GetDataOrNull(), view.GetSize()) : std::string_view{};
}

[[nodiscard]] bool IsLanguageFile(std::string_view path) noexcept
{
    return path.ends_with(".lusl") == true || path.ends_with(".luslh") == true;
}

[[nodiscard]] std::string_view SpellOperator(ParameterDirection direction) noexcept
{
    return direction == ParameterDirection::Out ? "=>" : direction == ParameterDirection::Inout ? "<=>" : "=";
}

/// One program's front-end results.
struct Program final
{
    PreprocessResult Preprocessed;
    SyntaxTree Tree;
    SemanticModel Model;
    ParameterBindings Bindings;
};

/// Run the front end on `request` with the rule and style that accept every form of a call.
[[nodiscard]] Status CheckProgram(const PreprocessRequest& request, Program& outProgram) noexcept
{
    CheckOptions options;
    options.Style = StyleSetting::Off;
    options.Arguments = ArgumentRule::Compatible;
    Status status = Preprocess(request, outProgram.Preprocessed);
    if (status == Status::Ready)
    {
        status = Parse(request, outProgram.Preprocessed, outProgram.Tree);
    }
    if (status == Status::Ready)
    {
        status = Check(request, outProgram.Preprocessed, outProgram.Tree, options, outProgram.Model);
    }
    if (status == Status::Ready)
    {
        status = CollectParameterBindings(request,
                                          outProgram.Preprocessed,
                                          outProgram.Tree,
                                          outProgram.Model,
                                          outProgram.Bindings);
    }
    return status;
}

/// The first error of a program that did not check, or null.
[[nodiscard]] const Diagnostic* FindErrorOrNull(const Program& program) noexcept
{
    for (const Array<Diagnostic>* list :
         {&program.Preprocessed.Diagnostics, &program.Tree.Diagnostics, &program.Model.Diagnostics})
    {
        for (const Diagnostic& diagnostic : *list)
        {
            if (diagnostic.Level == Severity::Error)
            {
                return &diagnostic;
            }
        }
    }
    return nullptr;
}

/// A parameter whose prefix the migration drops.
struct RenamedParameter final
{
    /// Where the name is declared.
    SourceLocation Location;
    /// The declared name, in the text of its file.
    std::string_view Name;
    FixText NewName;
    /// Bytes of the function's declaration in the same file, end exclusive.
    uint32 FunctionFirst = 0;
    uint32 FunctionLast = 0;
    /// The parameter calls bind to: itself, or that of the definition when this is a prototype's.
    uint32 Definition = NO_RECORD;
    bool IsBlocked = false;
};

/// A place that writes a renamed parameter's name.
struct RenamedUse final
{
    uint32 Parameter = NO_RECORD;
    SourceLocation Location;
    uint32 Bytes = 0;
};

/// A label the checker could not resolve; it may name any parameter spelled like it.
struct LooseLabel final
{
    SourceLocation Location;
    std::string_view Name;
};

/// One argument of a call to rewrite.
struct MigratedArgument final
{
    /// The declared name, in a file's text or static storage.
    std::string_view Name;
    /// Index of the renamed parameter, or NO_RECORD when it keeps its name.
    uint32 Parameter = NO_RECORD;
    ParameterDirection Direction = ParameterDirection::In;
    ArgumentBinding Binding = ArgumentBinding::Positional;
    /// Where a label goes before an unmarked positional value.
    SourceLocation Insertion;
    SourceSpan Operator;
    SourceSpan Mark;
};

/// One call to rewrite.
struct MigratedCall final
{
    SourceLocation Location;
    uint32 FirstArgument = 0;
    uint32 ArgumentCount = 0;
    bool IsSkipped = false;
};

class MigrationPlanner final
{
public:
    MigrationPlanner(BorrowedView<const PreprocessRequest> programs,
                     const MigrationOptions& options,
                     MigrationPlan& outPlan) noexcept
        : mPrograms(programs), mFiles(programs[0].Files), mOptions(options), mPlan(outPlan)
    {
    }

    /// Fill the plan; false when out of memory.
    [[nodiscard]] bool Run() noexcept
    {
        if (initialize() == false)
        {
            return false;
        }
        for (const PreprocessRequest& program : mPrograms)
        {
            captureProgram(program);
        }
        reportUnresolvedCalls();
        blockUncompiledUses();
        blockUnavailableCallers();
        blockPrototypes();
        addRenames();
        addCalls();
        if (mIsOutOfMemory == true)
        {
            return false;
        }
        finish();
        return true;
    }

private:
    // ----- Files ---------------------------------------------------------------------------------

    [[nodiscard]] bool initialize() noexcept
    {
        uint32 total = 0;
        for (usize i = 0; i < mFiles.GetSize(); ++i)
        {
            if (mFileStarts.TryAdd(total) == false || mHasOwnerNote.TryAdd(0) == false)
            {
                return false;
            }
            total += static_cast<uint32>(mFiles[i].Text.GetSize()) + 1;
        }
        return mIsCompiled.TryResize(total, 0) == true && mIsDirective.TryResize(total, 0) == true &&
               mParameterAt.TryResize(total, NO_RECORD) == true && mCallAt.TryResize(total, NO_RECORD) == true &&
               lexFiles() == true;
    }

    /// Lex the raw text of every LUSL file and mark where its directives start.
    [[nodiscard]] bool lexFiles() noexcept
    {
        if (mRawTokens.TryResize(mFiles.GetSize()) == false)
        {
            return false;
        }
        for (usize file = 0; file < mFiles.GetSize(); ++file)
        {
            if (IsLanguageFile(getPath(file)) == false)
            {
                continue;
            }
            Array<Diagnostic> diagnostics;
            usize droppedCount = 0;
            internal::DiagnosticSink sink(diagnostics, droppedCount);
            internal::LexInput input;
            input.Text = getText(file);
            input.FileIndex = static_cast<uint16>(file);
            if (internal::LexText(input, mRawTokens[file], sink) == internal::LexOutcome::OutOfMemory)
            {
                return false;
            }
            for (const Token& token : mRawTokens[file])
            {
                if (isDirectiveStart(token) == true)
                {
                    mIsDirective[getPlace(token.Location)] = 1;
                }
            }
        }
        return true;
    }

    [[nodiscard]] static bool isDirectiveStart(const Token& token) noexcept
    {
        return token.IsAtLineStart == true && token.Symbol == Punctuator::Hash;
    }

    [[nodiscard]] std::string_view getText(usize file) const noexcept
    {
        return file < mFiles.GetSize() ? ViewText(mFiles[file].Text) : std::string_view{};
    }

    [[nodiscard]] std::string_view getPath(usize file) const noexcept
    {
        return file < mFiles.GetSize() ? ViewText(mFiles[file].Path) : std::string_view{};
    }

    [[nodiscard]] SourceOwner getOwner(usize file) const noexcept
    {
        return file < mOptions.Owners.GetSize() ? mOptions.Owners[file] : SourceOwner::Author;
    }

    /// The place of `location` in the arrays with one entry per byte of every file.
    /// @pre `location` is in a request file.
    [[nodiscard]] usize getPlace(const SourceLocation& location) const noexcept
    {
        return usize{mFileStarts[location.FileIndex]} + location.ByteOffset;
    }

    [[nodiscard]] bool isInFile(const SourceLocation& location) const noexcept
    {
        return location.FileIndex < mFiles.GetSize() && location.ByteOffset < mFiles[location.FileIndex].Text.GetSize();
    }

    // ----- Notes ---------------------------------------------------------------------------------

    void addNote(MigrationIssue issue, const SourceLocation& location, const DiagnosticMessage& message) noexcept
    {
        for (const MigrationNote& existing : mPlan.Notes)
        {
            if (existing.Issue == issue && existing.Location.FileIndex == location.FileIndex &&
                existing.Location.ByteOffset == location.ByteOffset)
            {
                return;
            }
        }
        if (mPlan.Notes.TryAdd(MigrationNote{ .Issue = issue, .Location = location, .Message = message }) == false)
        {
            mIsOutOfMemory = true;
        }
    }

    /// Say once per file who must change it.
    void addOwnerNote(const SourceLocation& location) noexcept
    {
        if (mHasOwnerNote[location.FileIndex] != 0)
        {
            return;
        }
        mHasOwnerNote[location.FileIndex] = 1;
        if (getOwner(location.FileIndex) == SourceOwner::Generator)
        {
            addNote(
                MigrationIssue::GeneratedFile,
                location,
                ComposeMessage("'",
                               getPath(location.FileIndex),
                               "' is generated; change the generator its first line names, then generate it again"));
            return;
        }
        addNote(MigrationIssue::ExternalFile,
                location,
                ComposeMessage("'",
                               getPath(location.FileIndex),
                               "' belongs to another package, such as the SDK; its owner migrates it"));
    }

    void block(uint32 record,
               MigrationIssue issue,
               const SourceLocation& location,
               const DiagnosticMessage& message) noexcept
    {
        if (mParameters[record].IsBlocked == false)
        {
            mParameters[record].IsBlocked = true;
            addNote(issue, location, message);
        }
    }

    // ----- One program ---------------------------------------------------------------------------

    void captureProgram(const PreprocessRequest& request) noexcept
    {
        Program program;
        const Status status = CheckProgram(request, program);
        if (status == Status::OutOfMemory)
        {
            mIsOutOfMemory = true;
            return;
        }
        if (status != Status::Ready)
        {
            const Diagnostic* errorOrNull = FindErrorOrNull(program);
            addNote(MigrationIssue::ProgramErrors,
                    errorOrNull == nullptr ? SourceLocation{} : errorOrNull->Location,
                    ComposeMessage("'",
                                   ViewText(request.Source),
                                   "' was not migrated; fix its first error, then migrate again: ",
                                   errorOrNull == nullptr ? std::string_view("the program cannot be read")
                                                          : errorOrNull->Message.GetView()));
            return;
        }
        mRequestOrNull = &request;
        mProgramOrNull = &program;
        markCompiledTokens();
        const usize tokenCount = program.Preprocessed.Tokens.GetSize();
        mRoles.Clear();
        mTokenParameters.Clear();
        mSymbolParameters.Clear();
        if (mRoles.TryResize(tokenCount, TokenRole::Unknown) == false ||
            mTokenParameters.TryResize(tokenCount, NO_RECORD) == false ||
            mSymbolParameters.TryResize(program.Model.Symbols.GetSize(), NO_RECORD) == false)
        {
            mIsOutOfMemory = true;
            return;
        }
        classifyTokens();
        if (mOptions.ShouldRenameParameters == true)
        {
            collectParameters();
            collectUses();
            checkFunctions();
        }
        collectCalls();
        collectUnresolvedCalls();
    }

    [[nodiscard]] const Token& getToken(uint32 token) const noexcept
    {
        return mProgramOrNull->Preprocessed.Tokens[token];
    }

    [[nodiscard]] const SyntaxNode& getNode(uint32 node) const noexcept
    {
        return mProgramOrNull->Tree.Nodes[node];
    }

    [[nodiscard]] std::string_view spell(uint32 token) const noexcept
    {
        return token == NO_TOKEN ? std::string_view{}
                                 : GetTokenSpelling(*mRequestOrNull, mProgramOrNull->Preprocessed, getToken(token));
    }

    /// True when `token` is written once, in a file and outside every macro.
    [[nodiscard]] bool isAuthored(uint32 token) const noexcept
    {
        return token != NO_TOKEN && getToken(token).ExpansionIndex == NO_EXPANSION &&
               getToken(token).IsSynthesized == false && isInFile(getToken(token).Location) == true;
    }

    /// Where a reader finds `token`: the macro use when a macro wrote it.
    [[nodiscard]] SourceLocation getUseLocation(uint32 token) const noexcept
    {
        const Token& written = getToken(token);
        return written.ExpansionIndex == NO_EXPANSION ? written.Location
                                                      : mProgramOrNull->Preprocessed.Expansions[written.ExpansionIndex];
    }

    void markCompiledTokens() noexcept
    {
        for (uint32 token = 0; token < mProgramOrNull->Preprocessed.Tokens.GetSize(); ++token)
        {
            if (getToken(token).IsSynthesized == false && isInFile(getToken(token).Location) == true)
            {
                mIsCompiled[getPlace(getToken(token).Location)] = 1;
            }
        }
    }

    void setRole(uint32 token, TokenRole role) noexcept
    {
        if (token != NO_TOKEN && mRoles[token] == TokenRole::Unknown)
        {
            mRoles[token] = role;
        }
    }

    void classifyTokens() noexcept
    {
        const Program& program = *mProgramOrNull;
        for (const ResolvedArgument& argument : program.Bindings.Arguments)
        {
            if (argument.Binding != ArgumentBinding::Positional)
            {
                setRole(getNode(argument.Argument).Token, TokenRole::BoundLabel);
            }
        }
        for (uint32 node = 0; node < program.Tree.Nodes.GetSize(); ++node)
        {
            const SyntaxNode& syntax = getNode(node);
            switch (syntax.Kind)
            {
                case SyntaxKind::MemberExpression:
                case SyntaxKind::FieldInitializer:
                case SyntaxKind::Semantic:
                case SyntaxKind::Attribute:
                    setRole(syntax.Token, TokenRole::Qualified);
                    break;
                case SyntaxKind::Argument:
                    if (syntax.Binding != ArgumentBinding::Positional)
                    {
                        captureLooseLabel(syntax.Token);
                    }
                    break;
                default:
                    if (program.Model.NodeSymbols[node] != NO_SYMBOL && syntax.Token != NO_TOKEN)
                    {
                        setRole(syntax.Token, TokenRole::Resolved);
                    }
                    break;
            }
        }
    }

    void captureLooseLabel(uint32 token) noexcept
    {
        if (mRoles[token] == TokenRole::BoundLabel)
        {
            return;
        }
        mRoles[token] = TokenRole::LooseLabel;
        if (getToken(token).IsSynthesized == false &&
            mLooseLabels.TryAdd(LooseLabel{ .Location = getUseLocation(token), .Name = spell(token) }) == false)
        {
            mIsOutOfMemory = true;
        }
    }

    // ----- Parameters ----------------------------------------------------------------------------

    /// The name of `parameter` without its direction prefix; empty when it has none.
    [[nodiscard]] static FixText makeName(const Symbol& parameter, std::string_view name, bool isBool) noexcept
    {
        FixText result;
        const std::string_view prefix = parameter.Direction == ParameterDirection::Out     ? "out"
                                        : parameter.Direction == ParameterDirection::Inout ? "inout"
                                                                                           : std::string_view{};
        if (prefix.empty() == true || internal::HasWordPrefix(name, prefix) == false)
        {
            return result;
        }
        // A repeated prefix goes too, so migrating the result again changes nothing.
        const std::string_view repeated = parameter.Direction == ParameterDirection::Out ? "Out" : "Inout";
        std::string_view rest = name.substr(prefix.size());
        while (internal::HasWordPrefix(rest, repeated) == true)
        {
            rest.remove_prefix(repeated.size());
        }
        const char first = internal::ToLower(rest[0]);
        bool isOk = true;
        if (isBool == true && internal::IsQuestion(rest, true) == false)
        {
            isOk = result.TryAssign("is") == foundation::StringStatus::Ok &&
                   result.TryAppend(rest) == foundation::StringStatus::Ok;
        }
        else
        {
            isOk = result.TryAssign(std::string_view(&first, 1)) == foundation::StringStatus::Ok &&
                   result.TryAppend(rest.substr(1)) == foundation::StringStatus::Ok;
        }
        return isOk == true ? result : FixText{};
    }

    [[nodiscard]] bool isBoolean(uint32 type) const noexcept
    {
        const Array<SemanticType>& types = mProgramOrNull->Model.Types;
        return type < types.GetSize() && types[type].Kind == TypeKind::Scalar && types[type].Scalar == ScalarKind::Bool;
    }

    void collectParameters() noexcept
    {
        const SemanticModel& model = mProgramOrNull->Model;
        for (uint32 node = 0; node < mProgramOrNull->Tree.Nodes.GetSize(); ++node)
        {
            const uint32 function = model.NodeSymbols[node];
            if (getNode(node).Kind == SyntaxKind::FunctionDeclaration && function != NO_SYMBOL &&
                model.Symbols[function].IsExtern == false)
            {
                collectFunction(node);
            }
        }
        // A prototype's parameters follow those of the definition that calls bind to.
        for (uint32 node = 0; node < mProgramOrNull->Tree.Nodes.GetSize(); ++node)
        {
            const uint32 function = model.NodeSymbols[node];
            if (getNode(node).Kind != SyntaxKind::FunctionDeclaration || function == NO_SYMBOL)
            {
                continue;
            }
            uint32 position = 0;
            for (uint32 child = getNode(node).FirstChild; child != NO_NODE; child = getNode(child).NextSibling)
            {
                if (getNode(child).Kind != SyntaxKind::Parameter)
                {
                    continue;
                }
                const uint32 declared = getParameter(model.NodeSymbols[child]);
                const uint32 bound = position < model.Symbols[function].MemberCount
                                         ? getParameter(model.Members[model.Symbols[function].FirstMember + position])
                                         : NO_RECORD;
                if (declared != NO_RECORD && bound != NO_RECORD && bound != declared)
                {
                    mParameters[declared].Definition = bound;
                }
                ++position;
            }
        }
    }

    [[nodiscard]] uint32 getParameter(uint32 symbol) const noexcept
    {
        return symbol < mSymbolParameters.GetSize() ? mSymbolParameters[symbol] : NO_RECORD;
    }

    void collectFunction(uint32 node) noexcept
    {
        const SemanticModel& model = mProgramOrNull->Model;
        const SyntaxNode& function = getNode(node);
        for (uint32 child = function.FirstChild; child != NO_NODE; child = getNode(child).NextSibling)
        {
            const uint32 symbol = getNode(child).Kind == SyntaxKind::Parameter ? model.NodeSymbols[child] : NO_SYMBOL;
            if (symbol == NO_SYMBOL)
            {
                continue;
            }
            const Symbol& parameter = model.Symbols[symbol];
            const std::string_view name = spell(parameter.NameToken);
            const FixText newName = makeName(parameter, name, isBoolean(parameter.Type));
            if (newName.IsEmpty() == true)
            {
                continue;
            }
            if (isAuthored(parameter.NameToken) == false || isAuthored(function.FirstToken) == false ||
                isAuthored(function.LastToken) == false ||
                getToken(function.FirstToken).Location.FileIndex != getToken(parameter.NameToken).Location.FileIndex ||
                getToken(function.LastToken).Location.FileIndex != getToken(parameter.NameToken).Location.FileIndex)
            {
                addNote(MigrationIssue::MacroText,
                        getUseLocation(parameter.NameToken),
                        ComposeMessage("a macro writes the declaration of '", name, "'; rename it in the macro"));
                continue;
            }
            const SourceLocation& location = getToken(parameter.NameToken).Location;
            if (getOwner(location.FileIndex) != SourceOwner::Author)
            {
                if (getOwner(location.FileIndex) == SourceOwner::Generator)
                {
                    addOwnerNote(location);
                }
                continue;
            }
            mSymbolParameters[symbol] = addParameter(function, location, name, newName);
        }
    }

    [[nodiscard]] uint32 addParameter(const SyntaxNode& function,
                                      const SourceLocation& location,
                                      std::string_view name,
                                      const FixText& newName) noexcept
    {
        const usize place = getPlace(location);
        if (mParameterAt[place] != NO_RECORD)
        {
            // Another program reads the same header.
            return mParameterAt[place];
        }
        const Token& last = getToken(function.LastToken);
        RenamedParameter record
        {
            .Location = location,
            .Name = name,
            .NewName = newName,
            .FunctionFirst = getToken(function.FirstToken).Location.ByteOffset,
            .FunctionLast = last.Location.ByteOffset + last.SpellingSize,
        };
        if (mParameters.TryAdd(record) == false)
        {
            mIsOutOfMemory = true;
            return NO_RECORD;
        }
        mParameterAt[place] = static_cast<uint32>(mParameters.GetSize() - 1);
        return mParameterAt[place];
    }

    void collectUses() noexcept
    {
        for (const ParameterOccurrence& occurrence : mProgramOrNull->Bindings.Occurrences)
        {
            const uint32 record = getParameter(occurrence.Parameter);
            if (record == NO_RECORD)
            {
                continue;
            }
            const uint32 token = getNode(occurrence.Node).Token;
            mTokenParameters[token] = record;
            if (occurrence.Name.IsEditable == false)
            {
                block(record,
                      MigrationIssue::MacroText,
                      getUseLocation(token),
                      ComposeMessage("a macro uses parameter '",
                                     mParameters[record].Name,
                                     "' here; rename the parameter and the macro together"));
                continue;
            }
            const SourceLocation& location = occurrence.Name.Location;
            if (getOwner(location.FileIndex) != SourceOwner::Author)
            {
                block(record,
                      MigrationIssue::UnavailableCaller,
                      mParameters[record].Location,
                      ComposeMessage("'",
                                     getPath(location.FileIndex),
                                     "' names parameter '",
                                     mParameters[record].Name,
                                     "' and is not edited here; migrate it first, or rename both by hand"));
                continue;
            }
            const usize place = getPlace(location);
            if (occurrence.Use != ParameterUse::Declaration && mParameterAt[place] == record)
            {
                continue;
            }
            if (mParameterAt[place] != NO_RECORD && mParameterAt[place] != record)
            {
                const DiagnosticMessage message = ComposeMessage(
                    "this name binds to different parameters in different programs; rename the parameters by hand");
                block(record, MigrationIssue::AmbiguousText, location, message);
                block(mParameterAt[place], MigrationIssue::AmbiguousText, location, message);
                continue;
            }
            if (occurrence.Use == ParameterUse::Declaration && hasUse(record) == true)
            {
                continue;
            }
            mParameterAt[place] = record;
            if (mUses.TryAdd(RenamedUse
            {
                .Parameter = record,
                .Location = location,
                .Bytes = occurrence.Name.Bytes,
            }) == false)
            {
                mIsOutOfMemory = true;
            }
        }
    }

    /// True when the declaration of `record` is already among the uses.
    [[nodiscard]] bool hasUse(uint32 record) const noexcept
    {
        for (const RenamedUse& use : mUses)
        {
            if (use.Parameter == record && use.Location.FileIndex == mParameters[record].Location.FileIndex &&
                use.Location.ByteOffset == mParameters[record].Location.ByteOffset)
            {
                return true;
            }
        }
        return false;
    }

    /// Look in each function of this program for names that a rename would capture or miss.
    void checkFunctions() noexcept
    {
        for (uint32 node = 0; node < mProgramOrNull->Tree.Nodes.GetSize(); ++node)
        {
            if (getNode(node).Kind != SyntaxKind::FunctionDeclaration)
            {
                continue;
            }
            for (uint32 child = getNode(node).FirstChild; child != NO_NODE; child = getNode(child).NextSibling)
            {
                const uint32 record = getNode(child).Kind == SyntaxKind::Parameter
                                          ? getParameter(mProgramOrNull->Model.NodeSymbols[child])
                                          : NO_RECORD;
                if (record != NO_RECORD)
                {
                    checkCollision(node, child, record);
                    checkReserved(record);
                    checkCapture(node, record);
                }
            }
        }
    }

    /// `parameter` declares `record` in `function`.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a function, its parameter, then the record.
    void checkCollision(uint32 function, uint32 parameter, uint32 record) noexcept
    {
        const std::string_view newName = mParameters[record].NewName.GetView();
        for (uint32 child = getNode(function).FirstChild; child != NO_NODE; child = getNode(child).NextSibling)
        {
            if (child == parameter || getNode(child).Kind != SyntaxKind::Parameter)
            {
                continue;
            }
            const uint32 other = getParameter(mProgramOrNull->Model.NodeSymbols[child]);
            if (spell(getNode(child).Token) == newName ||
                (other != NO_RECORD && mParameters[other].NewName.GetView() == newName))
            {
                block(record,
                      MigrationIssue::NameCollision,
                      mParameters[record].Location,
                      ComposeMessage("'",
                                     mParameters[record].Name,
                                     "' would become '",
                                     newName,
                                     "', which another parameter of this function uses; choose distinct names"));
            }
        }
    }

    void checkReserved(uint32 record) noexcept
    {
        const std::string_view newName = mParameters[record].NewName.GetView();
        bool isReserved = internal::IsKeyword(newName) == true || internal::IsReservedSlangName(newName) == true;
        for (const Token& macro : mProgramOrNull->Preprocessed.MacroNames)
        {
            isReserved =
                isReserved == true || GetTokenSpelling(*mRequestOrNull, mProgramOrNull->Preprocessed, macro) == newName;
        }
        if (isReserved == true)
        {
            block(record,
                  MigrationIssue::ReservedName,
                  mParameters[record].Location,
                  ComposeMessage("'",
                                 mParameters[record].Name,
                                 "' would become '",
                                 newName,
                                 "', a keyword, macro or reserved name; choose another name"));
        }
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a function node, then the record it declares.
    void checkCapture(uint32 function, uint32 record) noexcept
    {
        const std::string_view name = mParameters[record].Name;
        const std::string_view newName = mParameters[record].NewName.GetView();
        for (uint32 token = getNode(function).FirstToken; token <= getNode(function).LastToken; ++token)
        {
            const TokenRole role = mRoles[token];
            if (getToken(token).Kind != TokenKind::Identifier || role == TokenRole::Qualified ||
                role == TokenRole::BoundLabel || role == TokenRole::LooseLabel ||
                (token > 0 && getToken(token - 1).Symbol == Punctuator::ColonColon))
            {
                continue;
            }
            const std::string_view word = spell(token);
            if (word == newName)
            {
                block(record,
                      MigrationIssue::NameCapture,
                      getUseLocation(token),
                      ComposeMessage("'",
                                     name,
                                     "' would become '",
                                     newName,
                                     "' and capture this name; rename one of them"));
            }
            else if (word == name && mTokenParameters[token] != record)
            {
                block(record,
                      role == TokenRole::Resolved ? MigrationIssue::NameCapture : MigrationIssue::InactiveCode,
                      getUseLocation(token),
                      ComposeMessage("this '",
                                     name,
                                     role == TokenRole::Resolved
                                         ? std::string_view("' is another declaration; rename one of them by hand")
                                         : std::string_view("' is in a template no program uses; rename it by hand")));
            }
        }
    }

    // ----- Calls ---------------------------------------------------------------------------------

    void collectCalls() noexcept
    {
        const Array<ResolvedArgument>& arguments = mProgramOrNull->Bindings.Arguments;
        usize first = 0;
        while (first < arguments.GetSize())
        {
            usize end = first;
            bool isWritable = false;
            while (end < arguments.GetSize() && arguments[end].Call == arguments[first].Call)
            {
                isWritable = isWritable == true || arguments[end].Direction == ParameterDirection::Out ||
                             arguments[end].Direction == ParameterDirection::Inout;
                ++end;
            }
            if (isWritable == true)
            {
                collectCall(first, end);
            }
            first = end;
        }
    }

    [[nodiscard]] static ArgumentBinding getBinding(ParameterDirection direction) noexcept
    {
        return direction == ParameterDirection::Out     ? ArgumentBinding::Output
               : direction == ParameterDirection::Inout ? ArgumentBinding::Update
                                                        : ArgumentBinding::Equal;
    }

    /// Resolved arguments [first, end) are those of one call with a writable parameter.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the first argument, then the end.
    void collectCall(usize first, usize end) noexcept
    {
        const Array<ResolvedArgument>& arguments = mProgramOrNull->Bindings.Arguments;
        const uint32 call = arguments[first].Call;
        const uint32 callee = getNode(getNode(call).FirstChild).Token;
        bool isDirectional = true;
        for (usize i = first; i < end; ++i)
        {
            isDirectional = isDirectional == true && arguments[i].Mark.Location.IsValid() == false &&
                            arguments[i].Binding == getBinding(arguments[i].Direction);
        }
        if (isDirectional == true)
        {
            return;
        }
        const SourceLocation location = getUseLocation(callee);
        if (isAuthored(callee) == false)
        {
            addNote(
                MigrationIssue::MacroText,
                location,
                ComposeMessage("a macro writes this call of '", spell(callee), "'; name its arguments in the macro"));
            return;
        }
        if (getOwner(location.FileIndex) != SourceOwner::Author)
        {
            addOwnerNote(location);
            return;
        }
        if (hasDirective(location, getUseLocation(getNode(call).LastToken)) == true)
        {
            // Another configuration may give the call other arguments, which would keep the old form.
            addNote(MigrationIssue::InactiveCode,
                    location,
                    ComposeMessage("a preprocessor directive splits the arguments of '",
                                   spell(callee),
                                   "'; name them by hand in every branch"));
            return;
        }
        MigratedCall record;
        record.Location = location;
        record.FirstArgument = static_cast<uint32>(mArguments.GetSize());
        for (usize i = first; i < end; ++i)
        {
            MigratedArgument argument;
            if (makeArgument(arguments[i], argument) == false)
            {
                mArguments.Resize(record.FirstArgument);
                addNote(MigrationIssue::MacroText,
                        location,
                        ComposeMessage("a macro writes part of the arguments of '",
                                       spell(callee),
                                       "'; write them out or name them in the macro"));
                return;
            }
            if (mArguments.TryAdd(argument) == false)
            {
                mIsOutOfMemory = true;
                return;
            }
        }
        record.ArgumentCount = static_cast<uint32>(end - first);
        const usize place = getPlace(location);
        if (mCallAt[place] != NO_RECORD)
        {
            MigratedCall& earlier = mCalls[mCallAt[place]];
            if (isSameCall(earlier, record) == false && earlier.IsSkipped == false)
            {
                earlier.IsSkipped = true;
                addNote(MigrationIssue::AmbiguousText,
                        location,
                        ComposeMessage("this call of '",
                                       spell(callee),
                                       "' binds differently in different programs; name its arguments by hand"));
            }
            mArguments.Resize(record.FirstArgument);
            return;
        }
        mCallAt[place] = static_cast<uint32>(mCalls.GetSize());
        if (mCalls.TryAdd(record) == false)
        {
            mIsOutOfMemory = true;
        }
    }

    /// True when a directive stands between two places, or an included file holds the second.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the first place, then the last.
    [[nodiscard]] bool hasDirective(const SourceLocation& first, const SourceLocation& last) const noexcept
    {
        if (first.FileIndex != last.FileIndex || isInFile(last) == false)
        {
            return true;
        }
        for (usize place = getPlace(first); place < getPlace(last); ++place)
        {
            if (mIsDirective[place] != 0)
            {
                return true;
            }
        }
        return false;
    }

    /// Remember marked arguments the checker did not bind, as in a template that no program uses.
    void collectUnresolvedCalls() noexcept
    {
        const Array<SyntaxNode>& nodes = mProgramOrNull->Tree.Nodes;
        Array<uint8> isBound;
        if (isBound.TryResize(nodes.GetSize(), 0) == false)
        {
            mIsOutOfMemory = true;
            return;
        }
        for (const ResolvedArgument& argument : mProgramOrNull->Bindings.Arguments)
        {
            isBound[argument.Argument] = 1;
        }
        for (uint32 node = 0; node < nodes.GetSize(); ++node)
        {
            if (nodes[node].Kind != SyntaxKind::CallExpression || nodes[node].FirstChild == NO_NODE)
            {
                continue;
            }
            const uint32 callee = nodes[nodes[node].FirstChild].Token;
            bool isUnresolved = false;
            for (uint32 child = nodes[nodes[node].FirstChild].NextSibling; child != NO_NODE;
                 child = nodes[child].NextSibling)
            {
                const bool isMarked = nodes[child].Direction != ParameterDirection::Unmarked &&
                                      (nodes[child].Binding == ArgumentBinding::Positional ||
                                       nodes[child].Binding == ArgumentBinding::Equal);
                isUnresolved = isUnresolved == true || (isMarked == true && isBound[child] == 0);
            }
            if (isUnresolved == true && isAuthored(callee) == true &&
                mUnresolvedCalls.TryAdd(getToken(callee).Location) == false)
            {
                mIsOutOfMemory = true;
            }
        }
    }

    /// Say which calls stay unresolved after every program was read.
    void reportUnresolvedCalls() noexcept
    {
        for (const SourceLocation& location : mUnresolvedCalls)
        {
            if (mCallAt[getPlace(location)] == NO_RECORD && getOwner(location.FileIndex) == SourceOwner::Author)
            {
                addNote(MigrationIssue::InactiveCode,
                        location,
                        ComposeMessage("this call is in a template no given program uses; migrate with a program that "
                                       "does, or name its arguments by hand"));
            }
        }
    }

    [[nodiscard]] bool isSameCall(const MigratedCall& left, const MigratedCall& right) const noexcept
    {
        if (left.ArgumentCount != right.ArgumentCount)
        {
            return false;
        }
        for (uint32 i = 0; i < left.ArgumentCount; ++i)
        {
            const MigratedArgument& a = mArguments[left.FirstArgument + i];
            const MigratedArgument& b = mArguments[right.FirstArgument + i];
            if (a.Name != b.Name || a.Parameter != b.Parameter || a.Direction != b.Direction)
            {
                return false;
            }
        }
        return true;
    }

    /// Record where `argument` is edited; false when a macro writes that text.
    [[nodiscard]] bool makeArgument(const ResolvedArgument& argument, MigratedArgument& outArgument) const noexcept
    {
        const SyntaxNode& syntax = getNode(argument.Argument);
        outArgument.Name = argument.Name;
        outArgument.Parameter = getParameter(argument.Parameter);
        outArgument.Direction = argument.Direction;
        outArgument.Binding = argument.Binding;
        outArgument.Operator = argument.Operator;
        outArgument.Mark = argument.Mark;
        if (argument.Parameter != NO_SYMBOL)
        {
            // The name must outlive this program.
            const uint32 name = mProgramOrNull->Model.Symbols[argument.Parameter].NameToken;
            if (name == NO_TOKEN || getToken(name).IsSynthesized == true)
            {
                return false;
            }
        }
        if (argument.Mark.Location.IsValid() == true && argument.Mark.IsEditable == false)
        {
            return false;
        }
        if (argument.Binding != ArgumentBinding::Positional)
        {
            return argument.Operator.IsEditable;
        }
        if (argument.Mark.Location.IsValid() == true)
        {
            return true;
        }
        const uint32 first = getNode(syntax.FirstChild).FirstToken;
        const Token& token = getToken(first);
        if (token.ExpansionIndex == NO_EXPANSION)
        {
            outArgument.Insertion = token.Location;
            return isAuthored(first);
        }
        // A value that begins with a macro use is labelled before the use, unless the macro also wrote
        // what precedes the value.
        outArgument.Insertion = getUseLocation(first);
        return first > 0 && getToken(first - 1).ExpansionIndex != token.ExpansionIndex &&
               isInFile(outArgument.Insertion) == true;
    }

    // ----- Uses outside the programs -------------------------------------------------------------

    /// Look in the raw text for names that no program compiles.
    void blockUncompiledUses() noexcept
    {
        for (usize file = 0; file < mFiles.GetSize() && mIsOutOfMemory == false; ++file)
        {
            const Array<Token>& tokens = mRawTokens[file];
            Array<Punctuator> before;
            if (findPrecedingSymbols(tokens, before) == false)
            {
                mIsOutOfMemory = true;
                return;
            }
            bool hasMarkNote = getOwner(file) != SourceOwner::Author;
            for (usize i = 0; i < tokens.GetSize(); ++i)
            {
                if (tokens[i].Kind != TokenKind::Identifier || mIsCompiled[getPlace(tokens[i].Location)] != 0)
                {
                    continue;
                }
                if (hasMarkNote == false && isMarkedArgument(tokens, i, before[i]) == true)
                {
                    hasMarkNote = true;
                    addNote(MigrationIssue::InactiveCode,
                            tokens[i].Location,
                            ComposeMessage("no given program compiles this call; migrate with a program and "
                                           "configuration that do, or name its arguments by hand"));
                }
                blockUncompiledName(tokens, i, before[i]);
            }
        }
    }

    /// For each raw token, the symbol before it in its own configuration: a branch of `#if` continues
    /// the text before the `#if`, not the branch above it. A name in a macro's body may begin an argument,
    /// so it counts as following a comma. False when out of memory.
    [[nodiscard]] bool findPrecedingSymbols(const Array<Token>& tokens, Array<Punctuator>& outBefore) const noexcept
    {
        Array<Punctuator> branches;
        Punctuator previous = Punctuator::None;
        bool isStored = outBefore.TryResize(tokens.GetSize(), Punctuator::None);
        for (usize i = 0; isStored == true && i < tokens.GetSize(); ++i)
        {
            if (isDirectiveStart(tokens[i]) == false)
            {
                outBefore[i] = previous;
                previous = tokens[i].Symbol;
                continue;
            }
            const usize directive = i;
            while (i + 1 < tokens.GetSize() && tokens[i + 1].IsAtLineStart == false)
            {
                const Punctuator written = tokens[i].Symbol;
                ++i;
                outBefore[i] = written == Punctuator::None || written == Punctuator::RightParenthesis
                                   ? Punctuator::Comma
                                   : written;
            }
            const std::string_view name = i > directive ? spellRaw(tokens[directive + 1]) : std::string_view{};
            if (name.starts_with("if") == true)
            {
                isStored = branches.TryAdd(previous);
            }
            else if (name.starts_with("el") == true && branches.IsEmpty() == false)
            {
                previous = branches[branches.GetSize() - 1];
            }
            else if (name == "endif" && branches.IsEmpty() == false)
            {
                branches.Resize(branches.GetSize() - 1);
            }
        }
        return isStored;
    }

    [[nodiscard]] std::string_view spellRaw(const Token& token) const noexcept
    {
        return getText(token.Location.FileIndex).substr(token.SpellingOffset, token.SpellingSize);
    }

    /// True when `out` or `inout` at `index`, after `before`, marks an argument rather than declaring a parameter.
    [[nodiscard]] bool isMarkedArgument(const Array<Token>& tokens, usize index, Punctuator before) const noexcept
    {
        const std::string_view word = spellRaw(tokens[index]);
        if ((word != "out" && word != "inout") || index == 0 || index + 2 >= tokens.GetSize())
        {
            return false;
        }
        const Token& after = tokens[index + 2];
        return (before == Punctuator::Equal || before == Punctuator::Comma || before == Punctuator::LeftParenthesis) &&
               tokens[index + 1].Kind == TokenKind::Identifier &&
               (after.Symbol == Punctuator::Comma || after.Symbol == Punctuator::RightParenthesis ||
                after.Symbol == Punctuator::Period || after.Symbol == Punctuator::LeftBracket ||
                isDirectiveStart(after) == true);
    }

    /// `before` is the symbol before `tokens[index]`; see findPrecedingSymbols.
    void blockUncompiledName(const Array<Token>& tokens, usize index, Punctuator before) noexcept
    {
        const Token& token = tokens[index];
        const std::string_view word = spellRaw(token);
        const Punctuator after = index + 1 < tokens.GetSize() ? tokens[index + 1].Symbol : Punctuator::None;
        const bool isLabel =
            (before == Punctuator::Comma || before == Punctuator::LeftParenthesis) &&
            (after == Punctuator::Equal || after == Punctuator::EqualGreater || after == Punctuator::LessEqualGreater);
        for (uint32 record = 0; record < mParameters.GetSize(); ++record)
        {
            const RenamedParameter& parameter = mParameters[record];
            const bool isInside = parameter.Location.FileIndex == token.Location.FileIndex &&
                                  token.Location.ByteOffset >= parameter.FunctionFirst &&
                                  token.Location.ByteOffset < parameter.FunctionLast;
            if (word == parameter.Name && isLabel == true)
            {
                block(record,
                      MigrationIssue::UnavailableCaller,
                      token.Location,
                      ComposeMessage("this call names '",
                                     parameter.Name,
                                     "' but no given program compiles it; migrate the programs together"));
            }
            else if (isInside == true && before != Punctuator::Period &&
                     (word == parameter.Name || word == parameter.NewName.GetView()))
            {
                block(record,
                      MigrationIssue::InactiveCode,
                      token.Location,
                      ComposeMessage("no given program compiles this '",
                                     word,
                                     "'; rename '",
                                     parameter.Name,
                                     "' by hand or migrate with the configuration that selects it"));
            }
        }
    }

    void blockUnavailableCallers() noexcept
    {
        for (uint32 record = 0; record < mParameters.GetSize(); ++record)
        {
            for (const LooseLabel& label : mLooseLabels)
            {
                if (label.Name == mParameters[record].Name)
                {
                    block(record,
                          MigrationIssue::UnavailableCaller,
                          label.Location,
                          ComposeMessage("this label '",
                                         label.Name,
                                         "' is in a call no program resolves; rename it by hand"));
                }
            }
            if (mOptions.AreHeaderCallersKnown == false &&
                getPath(mParameters[record].Location.FileIndex).ends_with(".luslh") == true)
            {
                block(record,
                      MigrationIssue::UnavailableCaller,
                      mParameters[record].Location,
                      ComposeMessage("other programs may name '",
                                     mParameters[record].Name,
                                     "' of this header; migrate the whole project to rename it"));
            }
        }
    }

    /// A prototype and its definition keep or change their names together.
    void blockPrototypes() noexcept
    {
        for (RenamedParameter& parameter : mParameters)
        {
            if (parameter.Definition != NO_RECORD && mParameters[parameter.Definition].IsBlocked == true)
            {
                parameter.IsBlocked = true;
            }
        }
        for (RenamedParameter& parameter : mParameters)
        {
            if (parameter.Definition != NO_RECORD && parameter.IsBlocked == true)
            {
                mParameters[parameter.Definition].IsBlocked = true;
            }
        }
    }

    // ----- Edits ---------------------------------------------------------------------------------

    void addEdit(MigrationEditKind kind,
                 const SourceLocation& location,
                 uint32 removedBytes,
                 const FixText& inserted) noexcept
    {
        MigrationEdit edit;
        edit.Kind = kind;
        edit.Edit.FileIndex = location.FileIndex;
        edit.Edit.ByteOffset = location.ByteOffset;
        edit.Edit.RemovedBytes = removedBytes;
        edit.Edit.Inserted = inserted;
        if (mPlan.Edits.TryAdd(edit) == false)
        {
            mIsOutOfMemory = true;
        }
    }

    void addRenames() noexcept
    {
        for (const RenamedUse& use : mUses)
        {
            if (mParameters[use.Parameter].IsBlocked == false)
            {
                addEdit(MigrationEditKind::ParameterName, use.Location, use.Bytes, mParameters[use.Parameter].NewName);
            }
        }
        for (const RenamedParameter& parameter : mParameters)
        {
            mPlan.RenamedParameterCount += parameter.IsBlocked == false ? 1 : 0;
        }
    }

    [[nodiscard]] std::string_view getName(const MigratedArgument& argument) const noexcept
    {
        return argument.Parameter != NO_RECORD && mParameters[argument.Parameter].IsBlocked == false
                   ? mParameters[argument.Parameter].NewName.GetView()
                   : argument.Name;
    }

    void addCalls() noexcept
    {
        for (const MigratedCall& call : mCalls)
        {
            if (call.IsSkipped == true)
            {
                continue;
            }
            bool isShort = true;
            for (uint32 i = 0; i < call.ArgumentCount; ++i)
            {
                FixText label;
                isShort = isShort == true && makeLabel(mArguments[call.FirstArgument + i], label) == true;
            }
            if (isShort == false)
            {
                addNote(
                    MigrationIssue::ReservedName,
                    call.Location,
                    ComposeMessage("a parameter name of this call is too long to insert; name its arguments by hand"));
                continue;
            }
            for (uint32 i = 0; i < call.ArgumentCount; ++i)
            {
                addArgument(mArguments[call.FirstArgument + i]);
            }
            ++mPlan.RewrittenCallCount;
        }
    }

    /// `name =`, `name =>` or `name <=>`, and a space when the value follows it directly.
    [[nodiscard]] bool makeLabel(const MigratedArgument& argument, FixText& outLabel) const noexcept
    {
        return outLabel.TryAssign(getName(argument)) == foundation::StringStatus::Ok &&
               outLabel.TryAppend(" ") == foundation::StringStatus::Ok &&
               outLabel.TryAppend(SpellOperator(argument.Direction)) == foundation::StringStatus::Ok &&
               (argument.Mark.Location.IsValid() == true || outLabel.TryAppend(" ") == foundation::StringStatus::Ok);
    }

    void addArgument(const MigratedArgument& argument) noexcept
    {
        const bool hasMark = argument.Mark.Location.IsValid();
        if (argument.Binding == ArgumentBinding::Positional)
        {
            FixText label;
            static_cast<void>(makeLabel(argument, label));
            addEdit(MigrationEditKind::ArgumentBinding,
                    hasMark == true ? argument.Mark.Location : argument.Insertion,
                    hasMark == true ? argument.Mark.Bytes : 0,
                    label);
            return;
        }
        if (argument.Binding != getBinding(argument.Direction))
        {
            FixText symbol;
            static_cast<void>(symbol.TryAssign(SpellOperator(argument.Direction)));
            addEdit(MigrationEditKind::ArgumentBinding, argument.Operator.Location, argument.Operator.Bytes, symbol);
        }
        if (hasMark == true)
        {
            const usize end = usize{argument.Mark.Location.ByteOffset} + argument.Mark.Bytes;
            const std::string_view text = getText(argument.Mark.Location.FileIndex);
            const uint32 space = end < text.size() && text[end] == ' ' ? 1 : 0;
            addEdit(MigrationEditKind::ArgumentBinding, argument.Mark.Location, argument.Mark.Bytes + space, FixText{});
        }
    }

    void finish() noexcept
    {
        foundation::Sort(mPlan.Edits.GetData(),
                         mPlan.Edits.GetSize(),
                         [](const MigrationEdit& left, const MigrationEdit& right) noexcept {
                             if (left.Edit.FileIndex != right.Edit.FileIndex)
                             {
                                 return left.Edit.FileIndex < right.Edit.FileIndex;
                             }
                             return left.Edit.ByteOffset != right.Edit.ByteOffset
                                        ? left.Edit.ByteOffset < right.Edit.ByteOffset
                                        : left.Edit.RemovedBytes < right.Edit.RemovedBytes;
                         });
    }

    BorrowedView<const PreprocessRequest> mPrograms;
    BorrowedView<const SourceFile> mFiles;
    const MigrationOptions& mOptions;
    MigrationPlan& mPlan;
    /// First place of each file; see getPlace.
    Array<uint32> mFileStarts;
    Array<uint8> mHasOwnerNote;
    /// Tokens of each LUSL file as written, with the directives and every branch.
    Array<Array<Token>> mRawTokens;
    /// Per place: whether a directive's `#` is there.
    Array<uint8> mIsDirective;
    /// Per place: whether some program compiled a token that starts there.
    Array<uint8> mIsCompiled;
    /// Per place: the renamed parameter whose name starts there.
    Array<uint32> mParameterAt;
    /// Per place: the call whose callee starts there.
    Array<uint32> mCallAt;
    Array<RenamedParameter> mParameters;
    Array<RenamedUse> mUses;
    Array<LooseLabel> mLooseLabels;
    /// Callees of calls with marks the checker did not bind.
    Array<SourceLocation> mUnresolvedCalls;
    Array<MigratedCall> mCalls;
    Array<MigratedArgument> mArguments;
    /// The program being captured.
    const PreprocessRequest* mRequestOrNull = nullptr;
    const Program* mProgramOrNull = nullptr;
    /// Facts of its tokens and symbols.
    Array<TokenRole> mRoles;
    Array<uint32> mTokenParameters;
    Array<uint32> mSymbolParameters;
    bool mIsOutOfMemory = false;
};

/// True when `after` binds its arguments to the same parameters as `before`.
[[nodiscard]] bool AreSameBindings(const ParameterBindings& before, const ParameterBindings& after) noexcept
{
    if (before.Arguments.GetSize() != after.Arguments.GetSize() ||
        before.Occurrences.GetSize() > after.Occurrences.GetSize())
    {
        return false;
    }
    for (usize i = 0; i < before.Arguments.GetSize(); ++i)
    {
        const ResolvedArgument& left = before.Arguments[i];
        const ResolvedArgument& right = after.Arguments[i];
        if (left.Parameter != right.Parameter || left.Position != right.Position || left.Direction != right.Direction)
        {
            return false;
        }
    }
    return true;
}

/// Check each program with the edits applied. `outIsSame` receives whether every program that
/// checked before still does, with the same bindings.
[[nodiscard]] Status
VerifyPlan(BorrowedView<const PreprocessRequest> programs, const MigrationPlan& plan, bool& outIsSame) noexcept
{
    outIsSame = false;
    const BorrowedView<const SourceFile> files = programs[0].Files;
    Array<Array<char>> texts;
    Array<SourceFile> edited;
    if (texts.TryResize(files.GetSize()) == false || edited.TryResize(files.GetSize()) == false)
    {
        return Status::OutOfMemory;
    }
    for (usize i = 0; i < files.GetSize(); ++i)
    {
        const Status applied = ApplyMigration(plan, i, ViewText(files[i].Text), texts[i]);
        if (applied != Status::Ready)
        {
            return applied == Status::OutOfMemory ? applied : Status::Ready;
        }
        edited[i].Path = files[i].Path;
        edited[i].Text = BorrowedView<const char>(texts[i].GetData(), texts[i].GetSize());
    }
    for (const PreprocessRequest& request : programs)
    {
        Program before;
        Program after;
        PreprocessRequest changed = request;
        changed.Files = BorrowedView<const SourceFile>(edited.GetData(), edited.GetSize());
        const Status original = CheckProgram(request, before);
        const Status result = original == Status::Ready ? CheckProgram(changed, after) : original;
        if (result == Status::OutOfMemory)
        {
            return result;
        }
        if (original == Status::Ready &&
            (result != Status::Ready || AreSameBindings(before.Bindings, after.Bindings) == false))
        {
            return Status::Ready;
        }
    }
    outIsSame = true;
    return Status::Ready;
}

[[nodiscard]] Status PlanVerified(BorrowedView<const PreprocessRequest> programs,
                                  const MigrationOptions& options,
                                  MigrationPlan& outPlan,
                                  bool& outIsSame) noexcept
{
    outPlan = MigrationPlan{};
    MigrationPlanner planner(programs, options, outPlan);
    if (planner.Run() == false)
    {
        return Status::OutOfMemory;
    }
    outIsSame = true;
    return outPlan.Edits.IsEmpty() == true ? Status::Ready : VerifyPlan(programs, outPlan, outIsSame);
}

[[nodiscard]] bool AddVerificationNote(std::string_view message, MigrationPlan& inoutPlan) noexcept
{
    return inoutPlan.Notes.TryAdd(MigrationNote
    {
        .Issue = MigrationIssue::VerificationFailed,
        .Location = SourceLocation{},
        .Message = ComposeMessage(message),
    });
}
} // namespace

Status PlanArgumentMigration(BorrowedView<const PreprocessRequest> programs,
                             const MigrationOptions& options,
                             MigrationPlan& outPlan) noexcept
{
    outPlan = MigrationPlan{};
    if (programs.GetSize() == 0)
    {
        return Status::InvalidRequest;
    }
    for (const PreprocessRequest& request : programs)
    {
        if (request.Files.GetDataOrNull() != programs[0].Files.GetDataOrNull() ||
            request.Files.GetSize() != programs[0].Files.GetSize())
        {
            return Status::InvalidRequest;
        }
    }
    bool isSame = false;
    Status status = PlanVerified(programs, options, outPlan, isSame);
    bool isStored = true;
    if (status == Status::Ready && isSame == false && options.ShouldRenameParameters == true)
    {
        // Overloads that named arguments tell apart can collide once their parameters are renamed.
        MigrationOptions keepNames = options;
        keepNames.ShouldRenameParameters = false;
        status = PlanVerified(programs, keepNames, outPlan, isSame);
        isStored = AddVerificationNote("the renamed parameters would change which function a call selects, so every "
                                       "parameter keeps its name; rename them one at a time",
                                       outPlan);
    }
    if (status == Status::Ready && isSame == false)
    {
        outPlan.Edits.Clear();
        outPlan.RenamedParameterCount = 0;
        outPlan.RewrittenCallCount = 0;
        isStored = isStored == true &&
                   AddVerificationNote("the rewritten calls did not check the same way, so nothing was changed; name "
                                       "the arguments by hand",
                                       outPlan) == true;
    }
    if (status != Status::Ready || isStored == false)
    {
        outPlan = MigrationPlan{};
        outPlan.Outcome = status == Status::Ready ? Status::OutOfMemory : status;
        return outPlan.Outcome;
    }
    foundation::Sort(outPlan.Notes.GetData(),
                     outPlan.Notes.GetSize(),
                     [](const MigrationNote& left, const MigrationNote& right) noexcept {
                         return left.Location.FileIndex != right.Location.FileIndex
                                    ? left.Location.FileIndex < right.Location.FileIndex
                                    : left.Location.ByteOffset < right.Location.ByteOffset;
                     });
    outPlan.Outcome = Status::Ready;
    return Status::Ready;
}

Status ApplyMigration(const MigrationPlan& plan, usize fileIndex, std::string_view text, Array<char>& outText) noexcept
{
    outText.Clear();
    usize cursor = 0;
    for (const MigrationEdit& edit : plan.Edits)
    {
        if (edit.Edit.FileIndex != fileIndex)
        {
            continue;
        }
        const usize offset = edit.Edit.ByteOffset;
        if (offset < cursor || offset > text.size() || edit.Edit.RemovedBytes > text.size() - offset)
        {
            outText.Clear();
            return Status::InvalidRequest;
        }
        const std::string_view kept = text.substr(cursor, offset - cursor);
        const std::string_view inserted = edit.Edit.Inserted.GetView();
        if (outText.TryAddRange(BorrowedView<const char>(kept.data(), kept.size())) == false ||
            outText.TryAddRange(BorrowedView<const char>(inserted.data(), inserted.size())) == false)
        {
            outText.Clear();
            return Status::OutOfMemory;
        }
        cursor = offset + edit.Edit.RemovedBytes;
    }
    const std::string_view rest = text.substr(cursor);
    if (outText.TryAddRange(BorrowedView<const char>(rest.data(), rest.size())) == false)
    {
        outText.Clear();
        return Status::OutOfMemory;
    }
    return Status::Ready;
}

bool IsGeneratedSource(std::string_view text) noexcept
{
    return text.starts_with("// Generated ");
}

std::string_view GetMigrationIssueName(MigrationIssue issue) noexcept
{
    switch (issue)
    {
        case MigrationIssue::ProgramErrors:
            return "program-errors";
        case MigrationIssue::NameCollision:
            return "name-collision";
        case MigrationIssue::NameCapture:
            return "name-capture";
        case MigrationIssue::ReservedName:
            return "reserved-name";
        case MigrationIssue::MacroText:
            return "macro-text";
        case MigrationIssue::InactiveCode:
            return "inactive-code";
        case MigrationIssue::UnavailableCaller:
            return "unavailable-caller";
        case MigrationIssue::AmbiguousText:
            return "ambiguous-text";
        case MigrationIssue::GeneratedFile:
            return "generated-file";
        case MigrationIssue::ExternalFile:
            return "external-file";
        case MigrationIssue::VerificationFailed:
            return "verification-failed";
    }
    return {};
}
} // namespace ludus::tooling::shader_language
