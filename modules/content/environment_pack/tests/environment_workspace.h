#pragma once

// Scratch pack libraries and projects shared by the environment pack and construction kit tests.

#include <ludus/content/environment_pack/environment_install.h>

#include <initializer_list>
#include <string>
#include <string_view>

namespace ludus::content::environment_pack::tests
{
std::string Join(std::string_view parent, std::string_view child);
std::string ReadText(const std::string& path);
void WriteText(const std::string& path, std::string_view text);
/// Replace one spelling in a file; the spelling must occur.
void ReplaceInFile(const std::string& path, std::string_view before, std::string_view after);
/// Combined digest of a directory's relative paths and contents, independent of listing order and location.
content::Digest HashTree(const std::string& root);

/// Scratch copy of the shipped library with two clean projects beside it.
class Workspace final
{
public:
    Workspace();
    Workspace(const Workspace&) = delete;
    Workspace& operator=(const Workspace&) = delete;
    ~Workspace();

    [[nodiscard]] std::string GetLibrary() const;
    [[nodiscard]] std::string GetProject(std::string_view name) const;

private:
    std::string mRoot;
};

struct Outcome final
{
    PackStatus Status = PackStatus::Success;
    PackFindings Findings{};
    EnvironmentResolution Resolution{};
};

PackRequirement MakeRequirement(std::string_view id, PackVersion minimum);
EnvironmentProjectSource MakeSelection(std::initializer_list<PackRequirement> packs);
/// Read a project's saved selection.
EnvironmentProjectSource ReadSource(const std::string& project);
/// Load the library, resolve and install, stopping at the first rejected step.
Outcome Install(const std::string& library,
                const std::string& project,
                const EnvironmentProjectSource& source,
                EnvironmentInstallMode mode = EnvironmentInstallMode::Publish);
void RequireInstalled(const Outcome& outcome);
/// The installation must be rejected for one binding, offer a repair and leave the project as it was.
void RequireRejected(const Workspace& workspace,
                     const EnvironmentProjectSource& source,
                     PackFindingCode code,
                     // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the binding, then the message text.
                     std::string_view binding,
                     std::string_view message);
/// Import the ground materials' authoring scene into a project and return one of its mesh or material IDs.
std::string ImportOwnAsset(const std::string& project, std::string_view prefix);
} // namespace ludus::content::environment_pack::tests
