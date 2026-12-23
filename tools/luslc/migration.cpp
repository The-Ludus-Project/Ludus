#include "migration.hpp"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/tooling/shader_compiler/compiler.hpp>
#include <ludus/tooling/shader_language/argument_migration.hpp>
#include <ludus/tooling/shader_language/status.hpp>

#include "output_file.hpp"
#include "support.hpp"

#include <string_view>

namespace ludus::tools::luslc
{
namespace
{
/// Unchanged lines printed around a change, as other diff tools do.
constexpr usize DIFF_CONTEXT_LINES = 3;

/// What to do with the edits.
enum class MigrationMode : uint8
{
    /// Print them as a unified diff.
    Preview,
    /// Print the diff, and fail when there is one.
    Check,
    /// Replace the files.
    Write,
};

/// Modules checked with one configuration and one list of include directories.
struct ProgramGroup final
{
    Array<language::ConfigurationValue> Configuration;
    Array<BorrowedView<const char>> IncludeDirectories;
    Array<std::string_view> Paths;

    [[nodiscard]] BorrowedView<const BorrowedView<const char>> GetIncludeDirectories() const noexcept
    {
        return BorrowedView<const BorrowedView<const char>>(IncludeDirectories.GetData(), IncludeDirectories.GetSize());
    }
};

struct MigrationRequest final
{
    std::string_view RootPath = ".";
    Array<ProgramGroup> Groups;
    bool ShouldRenameParameters = false;
    bool AreAllCallersGiven = false;
    MigrationMode Mode = MigrationMode::Preview;
};

/// Parse the arguments of one `--define`, `--include-directory` or SOURCE into `inoutGroup`.
[[nodiscard]] bool
ParseGroupArgument(int argumentCount, char** arguments, int& inoutIndex, ProgramGroup& inoutGroup) noexcept
{
    const std::string_view argument = arguments[inoutIndex];
    if (argument.starts_with("--") == false)
    {
        return inoutGroup.Paths.TryAdd(argument);
    }
    if (inoutIndex + 1 >= argumentCount)
    {
        return false;
    }
    ++inoutIndex;
    const std::string_view value = arguments[inoutIndex];
    if (argument == "--include-directory")
    {
        return inoutGroup.IncludeDirectories.TryAdd(MakeView(value));
    }
    const usize equals = value.find('=');
    return argument == "--define" && equals != std::string_view::npos &&
           inoutGroup.Configuration.TryAdd(language::ConfigurationValue
           {
               .Name = MakeView(value.substr(0, equals)),
               .Value = MakeView(value.substr(equals + 1)),
           }) == true;
}

[[nodiscard]] bool ParseRequest(int argumentCount, char** arguments, MigrationRequest& outRequest) noexcept
{
    if (outRequest.Groups.TryAdd(ProgramGroup{}) == false)
    {
        return false;
    }
    for (int i = 2; i < argumentCount; ++i)
    {
        const std::string_view argument = arguments[i];
        const bool hasValue = i + 1 < argumentCount;
        language::ArgumentRule rule = language::ArgumentRule::Compatible;
        bool isValid = true;
        if (argument == "--root" && hasValue == true)
        {
            ++i;
            outRequest.RootPath = arguments[i];
        }
        else if (argument == "--argument-bindings" && hasValue == true)
        {
            ++i;
            isValid = ParseArgumentRule(arguments[i], rule);
            outRequest.ShouldRenameParameters = rule == language::ArgumentRule::Directional;
        }
        else if (argument == "--all-callers")
        {
            outRequest.AreAllCallersGiven = true;
        }
        else if (argument == "--check" || argument == "--write")
        {
            isValid = outRequest.Mode == MigrationMode::Preview;
            outRequest.Mode = argument == "--check" ? MigrationMode::Check : MigrationMode::Write;
        }
        else if (argument == "--group")
        {
            isValid = outRequest.Groups.TryAdd(ProgramGroup{});
        }
        else
        {
            isValid =
                ParseGroupArgument(argumentCount, arguments, i, outRequest.Groups[outRequest.Groups.GetSize() - 1]);
        }
        if (isValid == false)
        {
            return false;
        }
    }
    for (const ProgramGroup& group : outRequest.Groups)
    {
        if (group.Paths.IsEmpty() == true)
        {
            return false;
        }
    }
    return true;
}

/// One line of a text, without its line feed.
struct TextLine final
{
    usize Offset = 0;
    usize Size = 0;
    bool HasLineFeed = true;
};

[[nodiscard]] bool SplitLines(std::string_view text, Array<TextLine>& outLines) noexcept
{
    outLines.Clear();
    usize offset = 0;
    while (offset < text.size())
    {
        const usize end = text.find('\n', offset);
        const bool hasLineFeed = end != std::string_view::npos;
        const usize size = (hasLineFeed == true ? end : text.size()) - offset;
        if (outLines.TryAdd(TextLine{ .Offset = offset, .Size = size, .HasLineFeed = hasLineFeed }) == false)
        {
            return false;
        }
        offset += size + 1;
    }
    return true;
}

/// Collects a unified diff of two texts with the same number of lines; the migration's edits never
/// add or remove one.
class DiffWriter final
{
public:
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a path, then the texts before and after.
    [[nodiscard]] bool Write(std::string_view path, std::string_view before, std::string_view after) noexcept
    {
        mBefore = before;
        mAfter = after;
        if (SplitLines(before, mBeforeLines) == false || SplitLines(after, mAfterLines) == false ||
            mBeforeLines.GetSize() != mAfterLines.GetSize())
        {
            return false;
        }
        append("--- ");
        append(path);
        append("\n+++ ");
        append(path);
        append("\n");
        const usize count = mBeforeLines.GetSize();
        usize line = 0;
        while (line < count)
        {
            if (isChanged(line) == false)
            {
                ++line;
                continue;
            }
            const usize first = line > DIFF_CONTEXT_LINES ? line - DIFF_CONTEXT_LINES : 0;
            usize last = line;
            for (usize next = line + 1; next < count && next <= last + DIFF_CONTEXT_LINES * 2; ++next)
            {
                last = isChanged(next) == true ? next : last;
            }
            const usize end = last + DIFF_CONTEXT_LINES + 1 < count ? last + DIFF_CONTEXT_LINES + 1 : count;
            writeHunk(first, end);
            line = end;
        }
        return mIsOk == true && WriteAll(STANDARD_OUTPUT, std::string_view(mText.GetData(), mText.GetSize())) == true;
    }

private:
    [[nodiscard]] std::string_view getBefore(usize line) const noexcept
    {
        return mBefore.substr(mBeforeLines[line].Offset, mBeforeLines[line].Size);
    }

    [[nodiscard]] std::string_view getAfter(usize line) const noexcept
    {
        return mAfter.substr(mAfterLines[line].Offset, mAfterLines[line].Size);
    }

    [[nodiscard]] bool isChanged(usize line) const noexcept
    {
        return getBefore(line) != getAfter(line);
    }

    void append(std::string_view text) noexcept
    {
        mIsOk = mIsOk == true && mText.TryAddRange(BorrowedView<const char>(text.data(), text.size())) == true;
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a prefix, then the line's text.
    void appendLine(std::string_view prefix, std::string_view text, bool hasLineFeed) noexcept
    {
        append(prefix);
        append(text);
        append(hasLineFeed == true ? std::string_view("\n") : std::string_view("\n\\ No newline at end of file\n"));
    }

    /// Lines [first, end), zero-based.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the first line, then the end.
    void writeHunk(usize first, usize end) noexcept
    {
        Line range;
        range.AppendUnsigned(first + 1);
        range.Append(",");
        range.AppendUnsigned(end - first);
        append("@@ -");
        append(range.GetView());
        append(" +");
        append(range.GetView());
        append(" @@\n");
        usize line = first;
        while (line < end)
        {
            if (isChanged(line) == false)
            {
                appendLine(" ", getBefore(line), mBeforeLines[line].HasLineFeed);
                ++line;
                continue;
            }
            usize changedEnd = line;
            while (changedEnd < end && isChanged(changedEnd) == true)
            {
                appendLine("-", getBefore(changedEnd), mBeforeLines[changedEnd].HasLineFeed);
                ++changedEnd;
            }
            for (; line < changedEnd; ++line)
            {
                appendLine("+", getAfter(line), mAfterLines[line].HasLineFeed);
            }
        }
    }

    std::string_view mBefore;
    std::string_view mAfter;
    Array<TextLine> mBeforeLines;
    Array<TextLine> mAfterLines;
    Array<char> mText;
    bool mIsOk = true;
};

/// Print `path:line:column: note name-collision: message`.
void PrintNote(const Snapshot& snapshot, const language::MigrationNote& note) noexcept
{
    Line line;
    if (note.Location.IsValid() == true && note.Location.FileIndex != language::CONFIGURATION_SOURCE)
    {
        line.Append(snapshot.GetPath(note.Location.FileIndex));
        line.Append(":");
        line.AppendUnsigned(note.Location.Line);
        line.Append(":");
        line.AppendUnsigned(note.Location.Column);
        line.Append(": ");
    }
    else
    {
        line.Append("luslc: ");
    }
    line.Append("note ");
    line.Append(language::GetMigrationIssueName(note.Issue));
    line.Append(": ");
    line.Append(note.Message.GetView());
    line.Append("\n");
    WriteError(line.GetView());
}

void PrintSummary(const language::MigrationPlan& plan, usize fileCount, MigrationMode mode) noexcept
{
    Line line;
    line.Append("luslc: ");
    line.AppendUnsigned(plan.RewrittenCallCount);
    line.Append(" calls and ");
    line.AppendUnsigned(plan.RenamedParameterCount);
    line.Append(" parameter names in ");
    line.AppendUnsigned(fileCount);
    line.Append(mode == MigrationMode::Write ? " files changed" : " files would change");
    if (plan.Notes.IsEmpty() == false)
    {
        line.Append("; ");
        line.AppendUnsigned(plan.Notes.GetSize());
        line.Append(" notes above need an author");
    }
    line.Append("\n");
    WriteError(line.GetView());
}

/// Print or write one edited file.
[[nodiscard]] bool PublishFile(const MigrationRequest& request,
                               std::string_view path,
                               std::string_view before,
                               const Array<char>& after) noexcept
{
    if (request.Mode != MigrationMode::Write)
    {
        DiffWriter writer;
        return writer.Write(path, before, std::string_view(after.GetData(), after.GetSize()));
    }
    PathText native;
    if (native.TryAssign(request.RootPath) == StringStatus::Ok && native.TryAppend("/") == StringStatus::Ok &&
        native.TryAppend(path) == StringStatus::Ok && WriteFile(native.GetView(), after) == true)
    {
        return true;
    }
    Line line;
    line.Append("luslc: '");
    line.Append(path);
    line.Append("' cannot be written; the other files keep their changes, so migrate again after fixing it\n");
    WriteError(line.GetView());
    return false;
}

/// Read every module with the files it names, and list the programs over them.
[[nodiscard]] bool ReadPrograms(const MigrationRequest& request,
                                const filesystem::Directory& root,
                                Snapshot& outSnapshot,
                                Array<language::PreprocessRequest>& outPrograms) noexcept
{
    if (outSnapshot.Initialize() == false)
    {
        WriteError("luslc: out of memory\n");
        return false;
    }
    for (const ProgramGroup& group : request.Groups)
    {
        for (const std::string_view path : group.Paths)
        {
            if (outSnapshot.TryAdd(root, path, true) == false)
            {
                return false;
            }
        }
        if (outSnapshot.AddDependencies(root, group.GetIncludeDirectories()) == false)
        {
            return false;
        }
    }
    for (const ProgramGroup& group : request.Groups)
    {
        for (const std::string_view path : group.Paths)
        {
            language::PreprocessRequest program;
            program.Files = outSnapshot.GetFiles();
            program.Source = MakeView(path);
            program.Configuration = BorrowedView<const language::ConfigurationValue>(group.Configuration.GetData(),
                                                                                     group.Configuration.GetSize());
            program.IncludeDirectories = group.GetIncludeDirectories();
            if (path.ends_with(".lusl") == true && outPrograms.TryAdd(program) == false)
            {
                WriteError("luslc: out of memory\n");
                return false;
            }
        }
    }
    if (outPrograms.IsEmpty() == true)
    {
        WriteError("luslc: migrate needs at least one .lusl module; headers are migrated with the modules that "
                   "include them\n");
        return false;
    }
    return true;
}

/// Migrate `request`. Returns false when a file cannot be read or written, a module has errors, or
/// Check finds edits.
[[nodiscard]] bool RunMigration(const MigrationRequest& request, const filesystem::Directory& root) noexcept
{
    Snapshot snapshot;
    Array<language::PreprocessRequest> programs;
    if (ReadPrograms(request, root, snapshot, programs) == false)
    {
        return false;
    }
    Array<BorrowedView<const char>> includeDirectories;
    Array<language::SourceOwner> owners;
    bool isStored = true;
    for (const ProgramGroup& group : request.Groups)
    {
        isStored = isStored == true && includeDirectories.TryAddRange(group.GetIncludeDirectories()) == true;
    }
    isStored =
        isStored == true && CollectOwners(snapshot,
                                          BorrowedView<const BorrowedView<const char>>(includeDirectories.GetData(),
                                                                                       includeDirectories.GetSize()),
                                          owners) == true;
    language::MigrationOptions options;
    options.ShouldRenameParameters = request.ShouldRenameParameters;
    options.AreHeaderCallersKnown = request.AreAllCallersGiven;
    options.Owners = BorrowedView<const language::SourceOwner>(owners.GetData(), owners.GetSize());
    language::MigrationPlan plan;
    if (isStored == false ||
        language::PlanArgumentMigration(
            BorrowedView<const language::PreprocessRequest>(programs.GetData(), programs.GetSize()),
            options,
            plan) != language::Status::Ready)
    {
        WriteError("luslc: the migration ran out of memory\n");
        return false;
    }
    bool isOk = true;
    for (const language::MigrationNote& note : plan.Notes)
    {
        PrintNote(snapshot, note);
        isOk = isOk == true && note.Issue != language::MigrationIssue::ProgramErrors &&
               note.Issue != language::MigrationIssue::VerificationFailed;
    }
    usize fileCount = 0;
    for (usize edit = 0; edit < plan.Edits.GetSize(); ++edit)
    {
        const usize file = plan.Edits[edit].Edit.FileIndex;
        if (edit > 0 && plan.Edits[edit - 1].Edit.FileIndex == file)
        {
            continue;
        }
        Array<char> edited;
        const std::string_view text = snapshot.GetText(file);
        if (language::ApplyMigration(plan, file, text, edited) != language::Status::Ready)
        {
            WriteError("luslc: the migration ran out of memory\n");
            return false;
        }
        isOk = PublishFile(request, snapshot.GetPath(file), text, edited) == true && isOk == true;
        ++fileCount;
    }
    PrintSummary(plan, fileCount, request.Mode);
    return isOk == true && (request.Mode != MigrationMode::Check || fileCount == 0);
}
} // namespace

int RunMigrate(int argumentCount, char** arguments) noexcept
{
    MigrationRequest request;
    if (ParseRequest(argumentCount, arguments, request) == false)
    {
        return EXIT_USAGE;
    }
    filesystem::Directory root;
    if (root.Open(request.RootPath).Succeeded() == false)
    {
        WriteError("luslc: the --root directory cannot be opened\n");
        return EXIT_FAILED;
    }
    return RunMigration(request, root) == true ? EXIT_OK : EXIT_FAILED;
}
} // namespace ludus::tools::luslc
