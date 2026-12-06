#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <QDialog>
#include <QString>
#include <QStringList>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QCheckBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
QT_END_NAMESPACE

namespace ludus::editor
{
class EditorController;

/// Number of native target platforms a project can record (GetTargetPlatforms).
inline constexpr foundation::usize TARGET_PLATFORM_COUNT = 3u;

/// A project's `ludus.platforms.json`, which records the native platforms the game targets. The Python tooling
/// (ludus_tools.target_platforms) owns the format and writes the file; the Editor only reads it.
struct TargetPlatformsRecord
{
    /// Recorded platforms in GetTargetPlatforms order; empty when the file is absent or invalid.
    QStringList Platforms;
    /// Why the file cannot be used, naming its repair; empty when the file is absent or valid.
    QString Problem;
};

/// Return the native target platforms a project can record (linux-x64, macos-arm64, macos-x64) in their required
/// order. Generated CI uses the same names (ludus_tools.target_platforms.PLATFORMS).
[[nodiscard]] QStringList GetTargetPlatforms();
/// Read `ludus.platforms.json` in `projectDirectory`. A missing file gives an empty record: the project predates the
/// file and targets its build profile's platform. A file that is not a regular file, exceeds 4 KiB, or is not a
/// version-1 object whose only other field, `platforms`, lists known platforms once each in order gives a Problem.
/// Reads the file on every call; callers cache the result.
[[nodiscard]] TargetPlatformsRecord ReadTargetPlatformsRecord(const QString& projectDirectory);
/// Return the target platform of the machine running the Editor, or an empty string for a host outside
/// GetTargetPlatforms (Windows).
[[nodiscard]] QString GetHostTargetPlatform();
/// Return a readable name for a target platform, such as "macOS (Apple silicon)".
[[nodiscard]] QString DescribeTargetPlatform(const QString& platform);
/// Return the platforms a saved project targets: its recorded list, or for a project that records none, the
/// platform its preset builds on this host (as ludus_tools.project_platforms.recorded_platforms infers).
[[nodiscard]] QStringList GetEffectiveTargetPlatforms(const QStringList& recorded, const QString& preset);
/// Return why `platforms` cannot be chosen, with the repair, or an empty string. `isPlatformRequired` refuses an
/// empty choice; `hasGitHubCi` refuses platforms that GitHub-hosted runners cannot build.
[[nodiscard]] QString CheckTargetPlatforms(const QStringList& platforms, bool isPlatformRequired, bool hasGitHubCi);

/// One checkbox per native target platform, in GetTargetPlatforms order. Each box is named `<prefix><platform>`, such
/// as newProjectPlatform-linux-x64.
class TargetPlatformChooser final : public QWidget
{
    Q_OBJECT

public:
    explicit TargetPlatformChooser(const QString& objectNamePrefix, QWidget* parentOrNull = nullptr);
    /// Return the checked platforms in GetTargetPlatforms order.
    [[nodiscard]] QStringList GetSelected() const;
    /// Check exactly the platforms in `platforms`; unknown names are ignored.
    void SetSelected(const QStringList& platforms);

Q_SIGNALS:
    void SelectionChanged();

private:
    foundation::StaticArray<QCheckBox*, TARGET_PLATFORM_COUNT> mBoxes{};
};

/// Project Settings > Change platforms: records the saved project's target platforms through the shared tooling and
/// shows its outcome, including workflow edits to make by hand, in the dialog itself.
class TargetPlatformsDialog final : public QDialog
{
public:
    /// `inoutController` must outlive the dialog; the dialog reads the saved project's ludus.platforms.json when
    /// constructed and again after a successful change.
    explicit TargetPlatformsDialog(EditorController& inoutController, QWidget* parentOrNull = nullptr);

private:
    void update();
    void apply();
    void showOutcome(bool isSuccessful, const QString& text);

    EditorController& mController;
    QString mProjectDirectory;
    QString mWorkflowPath;
    TargetPlatformChooser* mChooserOrNull = nullptr;
    QLabel* mValidationOrNull = nullptr;
    QLabel* mStatusOrNull = nullptr;
    QPlainTextEdit* mResultOrNull = nullptr;
    QPushButton* mApplyOrNull = nullptr;
    QString mFailure; // the last refused change, shown until the selection changes or Apply runs again
    bool mIsPending = false;
};
} // namespace ludus::editor
