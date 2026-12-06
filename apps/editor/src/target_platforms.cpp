#include "internal/target_platforms.h"

#include "design_tokens.h"
#include "internal/controller.h"
#include "internal/workspace_style.h"

#include <QByteArray>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
const QString LINUX_X64 = QStringLiteral("linux-x64");
const QString MACOS_ARM64 = QStringLiteral("macos-arm64");
const QString MACOS_X64 = QStringLiteral("macos-x64");
/// Relative path of the generated build/test workflow (ludus_tools.ci_setup.WORKFLOW_RELPATH).
const QString WORKFLOW_RELPATH = QStringLiteral(".github/workflows/ci.yml");
/// Relative path of the target platforms record (ludus_tools.target_platforms.PLATFORMS_RELPATH).
const QString PLATFORMS_RELPATH = QStringLiteral("ludus.platforms.json");
const QString VERSION_FIELD = QStringLiteral("version");
const QString PLATFORMS_FIELD = QStringLiteral("platforms");
/// Largest accepted record (ludus_tools.target_platforms.MAX_FILE_BYTES).
constexpr foundation::int64 MAX_PLATFORMS_FILE_BYTES = 4 * 1024;
/// The record format version this Editor reads (ludus_tools.target_platforms.FORMAT_VERSION).
constexpr foundation::int64 PLATFORMS_FORMAT_VERSION = 1;
/// Wide enough for the three platform checkboxes and the manual workflow instructions.
constexpr foundation::int32 DIALOG_MINIMUM_WIDTH_PIXELS = 560;

/// Matches ludus_tools.target_platforms._invalid, so the Editor and the tooling name the same repairs.
QString describeInvalidRecord(const QString& message)
{
    return QStringLiteral("%1: %2; correct it, choose the platforms again in Project Settings, or delete the file to "
                          "target the build profile's platform")
        .arg(PLATFORMS_RELPATH, message);
}

QString checkRecord(const QByteArray& data, QStringList& outPlatforms)
{
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(data, &error);
    if (error.error != QJsonParseError::NoError)
    {
        return QStringLiteral("not valid UTF-8 JSON (%1)").arg(error.errorString());
    }
    if (document.isObject() == false)
    {
        return QStringLiteral("expected a JSON object");
    }
    const QJsonObject root = document.object();
    for (const QString& key : root.keys())
    {
        if (key != VERSION_FIELD && key != PLATFORMS_FIELD)
        {
            return QStringLiteral("unknown field '%1'").arg(key);
        }
    }
    const QJsonValue version = root.value(VERSION_FIELD);
    if (version.isDouble() == false || version.toInteger(PLATFORMS_FORMAT_VERSION + 1) != PLATFORMS_FORMAT_VERSION)
    {
        return QStringLiteral("'version' must be %1").arg(PLATFORMS_FORMAT_VERSION);
    }
    const QJsonValue platformsValue = root.value(PLATFORMS_FIELD);
    QStringList platforms;
    bool isListValid = platformsValue.isArray() == true;
    for (const QJsonValue item : platformsValue.toArray())
    {
        isListValid = isListValid == true && item.isString() == true;
        platforms.append(item.toString());
    }
    QStringList ordered;
    for (const QString& platform : GetTargetPlatforms())
    {
        if (platforms.contains(platform) == true)
        {
            ordered.append(platform);
        }
    }
    if (isListValid == false || platforms.isEmpty() == true || platforms != ordered)
    {
        return QStringLiteral("'platforms' must list one or more of %1 once each, in that order")
            .arg(GetTargetPlatforms().join(QStringLiteral(", ")));
    }
    outPlatforms = platforms;
    return QString();
}
} // namespace

QStringList GetTargetPlatforms()
{
    return {LINUX_X64, MACOS_ARM64, MACOS_X64};
}

TargetPlatformsRecord ReadTargetPlatformsRecord(const QString& projectDirectory)
{
    TargetPlatformsRecord record;
    const QFileInfo info(QDir(projectDirectory).filePath(PLATFORMS_RELPATH));
    if (info.isSymLink() == false && info.exists() == false)
    {
        return record;
    }
    if (info.isSymLink() == true || info.isFile() == false)
    {
        record.Problem = describeInvalidRecord(QStringLiteral("expected a regular file"));
        return record;
    }
    QFile file(info.filePath());
    if (file.open(QIODevice::ReadOnly) == false)
    {
        record.Problem = describeInvalidRecord(QStringLiteral("cannot read the file (%1)").arg(file.errorString()));
        return record;
    }
    const QByteArray data = file.read(MAX_PLATFORMS_FILE_BYTES + 1);
    if (data.size() > MAX_PLATFORMS_FILE_BYTES)
    {
        record.Problem =
            describeInvalidRecord(QStringLiteral("the file exceeds %1 bytes").arg(MAX_PLATFORMS_FILE_BYTES));
        return record;
    }
    QStringList platforms;
    const QString problem = checkRecord(data, platforms);
    if (problem.isEmpty() == false)
    {
        record.Problem = describeInvalidRecord(problem);
        return record;
    }
    record.Platforms = platforms;
    return record;
}

QString GetHostTargetPlatform()
{
#if defined(Q_OS_LINUX) && !defined(Q_OS_WASM)
    return LINUX_X64;
#elif defined(Q_OS_MACOS) && defined(Q_PROCESSOR_ARM_64)
    return MACOS_ARM64;
#elif defined(Q_OS_MACOS)
    return MACOS_X64;
#else
    return QString();
#endif
}

QString DescribeTargetPlatform(const QString& platform)
{
    if (platform == LINUX_X64)
    {
        return QStringLiteral("Linux (x64)");
    }
    if (platform == MACOS_ARM64)
    {
        return QStringLiteral("macOS (Apple silicon)");
    }
    if (platform == MACOS_X64)
    {
        return QStringLiteral("macOS (Intel)");
    }
    return platform;
}

QStringList GetEffectiveTargetPlatforms(const QStringList& recorded, const QString& preset)
{
    if (recorded.isEmpty() == false)
    {
        return recorded;
    }
    if (preset.startsWith(QStringLiteral("linux-")) == true)
    {
        return {LINUX_X64};
    }
    if (preset.startsWith(QStringLiteral("macos-")) == true)
    {
        const QString host = GetHostTargetPlatform();
        return {host == MACOS_X64 ? MACOS_X64 : MACOS_ARM64};
    }
    return {};
}

QString CheckTargetPlatforms(const QStringList& platforms, bool isPlatformRequired, bool hasGitHubCi)
{
    if (platforms.isEmpty() == true && isPlatformRequired == true)
    {
        return QStringLiteral("Choose at least one target platform.");
    }
    if (hasGitHubCi == true && platforms.contains(MACOS_X64) == true)
    {
        // Mirrors ludus_tools.workflow_steps._UNAVAILABLE_HOSTED_PLATFORMS.
        return QStringLiteral("GitHub-hosted runners cannot build macOS (Intel): Homebrew ships no Intel macOS "
                              "bottles for the pinned LLVM and LLVM publishes no macOS x64 release binaries. Clear "
                              "macOS (Intel), or build without the GitHub workflow.");
    }
    return QString();
}

TargetPlatformChooser::TargetPlatformChooser(const QString& objectNamePrefix, QWidget* parentOrNull)
    : QWidget(parentOrNull)
{
    QHBoxLayout* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(design::SPACING_MEDIUM);
    const QStringList platforms = GetTargetPlatforms();
    LUDUS_ASSERT(static_cast<foundation::usize>(platforms.size()) == TARGET_PLATFORM_COUNT);
    for (foundation::usize i = 0; i < TARGET_PLATFORM_COUNT; ++i)
    {
        const QString& platform = platforms.at(static_cast<qsizetype>(i));
        QCheckBox* box = new QCheckBox(DescribeTargetPlatform(platform), this);
        box->setObjectName(objectNamePrefix + platform);
        box->setProperty("platform", platform);
        connect(box, &QCheckBox::toggled, this, &TargetPlatformChooser::SelectionChanged);
        layout->addWidget(box);
        mBoxes[i] = box;
    }
    layout->addStretch();
}

QStringList TargetPlatformChooser::GetSelected() const
{
    QStringList selected;
    for (const QCheckBox* box : mBoxes)
    {
        if (box->isChecked() == true)
        {
            selected.append(box->property("platform").toString());
        }
    }
    return selected;
}

void TargetPlatformChooser::SetSelected(const QStringList& platforms)
{
    for (QCheckBox* box : mBoxes)
    {
        box->setChecked(platforms.contains(box->property("platform").toString()));
    }
}

TargetPlatformsDialog::TargetPlatformsDialog(EditorController& inoutController, QWidget* parentOrNull)
    : QDialog(parentOrNull), mController(inoutController)
{
    setObjectName(QStringLiteral("targetPlatformsDialog"));
    setWindowTitle(QStringLiteral("Target Platforms"));
    setMinimumWidth(DIALOG_MINIMUM_WIDTH_PIXELS);
    ApplyWorkspaceStyle(this);
    const WorkspaceState& state = inoutController.State();
    mProjectDirectory = QFileInfo(state.DescriptorPath).absolutePath();
    mWorkflowPath = QDir(mProjectDirectory).filePath(WORKFLOW_RELPATH);
    const TargetPlatformsRecord record = ReadTargetPlatformsRecord(mProjectDirectory);

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(design::SPACING_LARGE,
                               design::SPACING_LARGE,
                               design::SPACING_LARGE,
                               design::SPACING_LARGE);
    layout->setSpacing(design::SPACING_MEDIUM);
    QLabel* intro = new QLabel(QStringLiteral("Choose the platforms this game targets. Ludus records them in "
                                              "ludus.platforms.json; every platform's build profiles stay available."),
                               this);
    intro->setWordWrap(true);
    layout->addWidget(intro);
    mChooserOrNull = new TargetPlatformChooser(QStringLiteral("targetPlatform-"), this);
    mChooserOrNull->SetSelected(GetEffectiveTargetPlatforms(record.Platforms, state.Saved.Preset));
    layout->addWidget(mChooserOrNull);
    QLabel* note = new QLabel(this);
    note->setObjectName(QStringLiteral("targetPlatformsNote"));
    note->setWordWrap(true);
    QString noteText =
        QFileInfo::exists(mWorkflowPath) == true
            ? QStringLiteral("Ludus updates %1 to build these platforms while the file is still exactly as Ludus "
                             "generated it. An edited workflow is never overwritten; Ludus shows the jobs to add or "
                             "delete instead.")
                  .arg(WORKFLOW_RELPATH)
            : QStringLiteral("This project has no GitHub Actions workflow. `ludus project ci init` builds the "
                             "recorded platforms when you add one.");
    if (record.Platforms.isEmpty() == true && record.Problem.isEmpty() == true)
    {
        noteText += QStringLiteral(" No platforms are recorded yet: the selection shows the build profile's "
                                   "platform.");
    }
    note->setText(noteText);
    layout->addWidget(note);
    // An unreadable record is not an edit refusal: Apply replaces it, which is the repair it names.
    QLabel* recordProblem =
        new QLabel(record.Problem.isEmpty() == true
                       ? QString()
                       : QStringLiteral("%1. Apply records the selection below in its place.").arg(record.Problem),
                   this);
    recordProblem->setObjectName(QStringLiteral("targetPlatformsRecordProblem"));
    recordProblem->setWordWrap(true);
    recordProblem->setProperty("visualRole", QStringLiteral("error"));
    recordProblem->setVisible(record.Problem.isEmpty() == false);
    layout->addWidget(recordProblem);
    mValidationOrNull = new QLabel(this);
    mValidationOrNull->setObjectName(QStringLiteral("targetPlatformsValidation"));
    mValidationOrNull->setWordWrap(true);
    mValidationOrNull->setProperty("visualRole", QStringLiteral("error"));
    layout->addWidget(mValidationOrNull);
    mStatusOrNull = new QLabel(this);
    mStatusOrNull->setObjectName(QStringLiteral("targetPlatformsStatus"));
    mStatusOrNull->setWordWrap(true);
    mStatusOrNull->hide();
    layout->addWidget(mStatusOrNull);
    mResultOrNull = new QPlainTextEdit(this);
    mResultOrNull->setObjectName(QStringLiteral("targetPlatformsResult"));
    mResultOrNull->setReadOnly(true);
    mResultOrNull->setLineWrapMode(QPlainTextEdit::NoWrap);
    mResultOrNull->hide();
    layout->addWidget(mResultOrNull, 1);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    mApplyOrNull = buttons->addButton(QStringLiteral("Apply"), QDialogButtonBox::ApplyRole);
    mApplyOrNull->setObjectName(QStringLiteral("targetPlatformsApply"));
    mApplyOrNull->setProperty("visualRole", QStringLiteral("primary"));
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(mApplyOrNull, &QPushButton::clicked, this, [this]() { apply(); });
    connect(mChooserOrNull, &TargetPlatformChooser::SelectionChanged, this, [this]() {
        mFailure.clear();
        update();
    });
    connect(&inoutController,
            &EditorController::PlatformsChangeFinished,
            this,
            [this](bool isSuccessful, const QString& text) { showOutcome(isSuccessful, text); });
    connect(&inoutController, &EditorController::StateChanged, this, [this]() { update(); });
    update();
}

void TargetPlatformsDialog::update()
{
    const QString problem = CheckTargetPlatforms(mChooserOrNull->GetSelected(), true, QFileInfo::exists(mWorkflowPath));
    if (mIsPending == false)
    {
        const QString shown = problem.isEmpty() == true ? mFailure : problem;
        mValidationOrNull->setText(shown);
        mValidationOrNull->setVisible(shown.isEmpty() == false);
    }
    mChooserOrNull->setEnabled(mIsPending == false);
    mApplyOrNull->setEnabled(mIsPending == false && problem.isEmpty() == true &&
                             mController.Caps().CanChangePlatforms == true);
    if (mIsPending == false && mController.Caps().CanChangePlatforms == false)
    {
        mApplyOrNull->setToolTip(QStringLiteral("Save Project Settings and wait for the current task to finish."));
    }
    else
    {
        mApplyOrNull->setToolTip(QString());
    }
}

void TargetPlatformsDialog::apply()
{
    update();
    if (mApplyOrNull->isEnabled() == false)
    {
        return;
    }
    mIsPending = true;
    mFailure.clear();
    mValidationOrNull->hide();
    mResultOrNull->hide();
    mStatusOrNull->setText(QStringLiteral("Updating target platforms…"));
    mStatusOrNull->show();
    update();
    mController.ChangePlatforms(mChooserOrNull->GetSelected());
}

void TargetPlatformsDialog::showOutcome(bool isSuccessful, const QString& text)
{
    if (mIsPending == false)
    {
        return;
    }
    mIsPending = false;
    if (isSuccessful == true)
    {
        const TargetPlatformsRecord record = ReadTargetPlatformsRecord(mProjectDirectory);
        mChooserOrNull->SetSelected(GetEffectiveTargetPlatforms(record.Platforms, mController.State().Saved.Preset));
        if (QLabel* recordProblemOrNull = findChild<QLabel*>(QStringLiteral("targetPlatformsRecordProblem")))
        {
            recordProblemOrNull->setText(record.Problem);
            recordProblemOrNull->setVisible(record.Problem.isEmpty() == false);
        }
        mFailure.clear();
        mStatusOrNull->setText(QStringLiteral("Saved the target platforms."));
        mResultOrNull->setPlainText(text);
        mResultOrNull->show();
    }
    else
    {
        mStatusOrNull->hide();
        mFailure = QStringLiteral("Target platforms were not changed: %1").arg(text);
    }
    update();
}
} // namespace ludus::editor
