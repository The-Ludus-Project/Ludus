#include "internal/options_dialog.h"
#include "internal/theme_preferences.h"
#include "internal/workspace_style.h"

#include <ludus/foundation/base/types.h>

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QStackedWidget>
#include <QStringList>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
// The page list stays narrow; pages get the rest, enough for full tool paths.
constexpr foundation::int32 PAGE_LIST_WIDTH_PIXELS = 160;
constexpr foundation::int32 MINIMUM_DIALOG_WIDTH_PIXELS = 640;
} // namespace

// Thanks to Microsoft, "Options dialog" (Visual Studio documentation),
// https://learn.microsoft.com/en-us/visualstudio/ide/reference/options-dialog-box-visual-studio:
// editor-wide preferences live in one Tools > Options dialog, a page list beside the
// selected page, rather than in the documents they affect.
OptionsDialog::OptionsDialog(QWidget* parentOrNull)
    : QDialog(parentOrNull), mPages(new QListWidget(this)), mStack(new QStackedWidget(this)),
      mKeymap(new QComboBox(this)), mHighContrast(new QCheckBox(QStringLiteral("Always use high contrast"), this)),
      mReduceMotion(new QCheckBox(QStringLiteral("Always reduce motion"), this)), mToolForm(new QFormLayout),
      mOverrideTools(new QCheckBox(QStringLiteral("Override detected shader tools (advanced)"), this)),
      mHelper(new QLineEdit(this)), mCompiler(new QLineEdit(this)), mValidator(new QLineEdit(this)),
      mSpirvCross(new QLineEdit(this)), mWorkerSocket(new QLineEdit(this)), mResolved(new QLabel(this)),
      mProblem(new QLabel(this))
{
    ApplyWorkspaceStyle(this);
    setObjectName(QStringLiteral("optionsDialog"));
    setWindowTitle(QStringLiteral("Options"));
    setMinimumWidth(MINIMUM_DIALOG_WIDTH_PIXELS);
    mPages->setObjectName(QStringLiteral("optionsPages"));
    mPages->setFixedWidth(PAGE_LIST_WIDTH_PIXELS);

    QWidget* general = new QWidget(mStack);
    general->setObjectName(QStringLiteral("optionsGeneralPage"));
    QFormLayout* generalForm = new QFormLayout(general);
    mKeymap->setObjectName(QStringLiteral("optionsKeymap"));
    mKeymap->addItem(QStringLiteral("Ludus"), static_cast<int>(CodeKeymapProfile::Ludus));
    mKeymap->addItem(QStringLiteral("VS Code"), static_cast<int>(CodeKeymapProfile::VsCode));
    generalForm->addRow(QStringLiteral("&Keyboard shortcuts"), mKeymap);
    QLabel* hint = new QLabel(QStringLiteral("Press F1 to search the active shortcuts."), general);
    hint->setProperty("visualRole", QStringLiteral("secondary"));
    generalForm->addRow(hint);
    mHighContrast->setObjectName(QStringLiteral("optionsHighContrast"));
    mReduceMotion->setObjectName(QStringLiteral("optionsReduceMotion"));
    generalForm->addRow(mHighContrast);
    generalForm->addRow(mReduceMotion);
    QLabel* appearanceHint = new QLabel(QStringLiteral("Unchecked options follow your system settings."), general);
    appearanceHint->setProperty("visualRole", QStringLiteral("secondary"));
    appearanceHint->setWordWrap(true);
    generalForm->addRow(appearanceHint);
#if !defined(Q_OS_WASM)
    mStartupSoundOrNull = new QCheckBox(QStringLiteral("Play the startup sound when the editor opens"), general);
    mStartupSoundOrNull->setObjectName(QStringLiteral("optionsPlayStartupSound"));
    mStartupSoundOrNull->setToolTip(
        QStringLiteral("The Ludus theme, about four seconds. LUDUS_STARTUP_SOUND=0 or 1 overrides this choice."));
    generalForm->addRow(mStartupSoundOrNull);
#endif
    mStack->addWidget(general);
    mPages->addItem(QStringLiteral("General"));

    QWidget* renderGraph = new QWidget(mStack);
    renderGraph->setObjectName(QStringLiteral("optionsRenderGraphPage"));
    renderGraph->setLayout(mToolForm);
    QLabel* summary = new QLabel(QStringLiteral("Shader tools are detected automatically from the project's SDK "
                                                "and the editor setup."),
                                 renderGraph);
    summary->setWordWrap(true);
    mToolForm->addRow(summary);
    mResolved->setObjectName(QStringLiteral("renderGraphResolvedTools"));
    mResolved->setWordWrap(true);
    mResolved->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mToolForm->addRow(mResolved);
    mOverrideTools->setObjectName(QStringLiteral("renderGraphOverrideTools"));
    mToolForm->addRow(QStringLiteral("Native shader worker"), mWorkerSocket);
    mToolForm->addRow(mOverrideTools);
    mHelper->setObjectName(QStringLiteral("renderGraphShaderHelper"));
    mCompiler->setObjectName(QStringLiteral("renderGraphCompiler"));
    mValidator->setObjectName(QStringLiteral("renderGraphValidator"));
    mSpirvCross->setObjectName(QStringLiteral("renderGraphSpirvCross"));
    mWorkerSocket->setObjectName(QStringLiteral("renderGraphWorkerSocket"));
    mHelper->setPlaceholderText(QStringLiteral("Automatic from this project's selected SDK"));
    mCompiler->setPlaceholderText(QStringLiteral("Automatic from project setup / prepared editor tools"));
    mValidator->setPlaceholderText(QStringLiteral("Automatic when SPIR-V/GLSL is selected"));
    mSpirvCross->setPlaceholderText(QStringLiteral("Automatic when GLSL is selected"));
    mWorkerSocket->setPlaceholderText(QStringLiteral("existing ludus-shader-worker socket"));
    mToolForm->addRow(QStringLiteral("SDK shader helper"), mHelper);
    mToolForm->addRow(QStringLiteral("Slang compiler"), mCompiler);
    mToolForm->addRow(QStringLiteral("SPIR-V validator"), mValidator);
    mToolForm->addRow(QStringLiteral("SPIRV-Cross"), mSpirvCross);
    mProblem->setObjectName(QStringLiteral("optionsProblem"));
    mProblem->setWordWrap(true);
    mToolForm->addRow(mProblem);
    mStack->addWidget(renderGraph);
    mPages->addItem(QStringLiteral("Render Graph"));
    mPages->setCurrentRow(0);

    QHBoxLayout* body = new QHBoxLayout;
    body->addWidget(mPages);
    body->addWidget(mStack, 1);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->addLayout(body, 1);
    layout->addWidget(buttons);

    connect(mPages, &QListWidget::currentRowChanged, mStack, &QStackedWidget::setCurrentIndex);
    connect(mOverrideTools, &QCheckBox::toggled, this, &OptionsDialog::updateToolFields);
    connect(buttons, &QDialogButtonBox::accepted, this, &OptionsDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &OptionsDialog::reject);
    SetResolvedBuildTools({}, {});
    updateToolFields();
}

void OptionsDialog::SetAppearance(ThemePreferences preferences)
{
    mHighContrast->setChecked(preferences.IsHighContrast);
    mReduceMotion->setChecked(preferences.IsReducedMotion);
}

ThemePreferences OptionsDialog::GetAppearance() const
{
    return
    {
        .IsReducedMotion = mReduceMotion->isChecked(),
        .IsHighContrast = mHighContrast->isChecked(),
    };
}

void OptionsDialog::SetKeymapProfile(CodeKeymapProfile profile)
{
    mKeymap->setCurrentIndex(mKeymap->findData(static_cast<int>(profile)));
}

CodeKeymapProfile OptionsDialog::GetKeymapProfile() const
{
    return static_cast<CodeKeymapProfile>(mKeymap->currentData().toInt());
}

void OptionsDialog::SetBuildSettings(const RenderGraphBuildSettings& settings)
{
    mOverrideTools->setChecked(settings.ShouldOverrideTools);
    mHelper->setText(settings.Tools.Helper);
    mCompiler->setText(settings.Tools.Compiler);
    mValidator->setText(settings.Tools.Validator);
    mSpirvCross->setText(settings.Tools.SpirvCross);
    mWorkerSocket->setText(settings.WorkerSocket);
    mProblem->clear();
    updateToolFields();
}

RenderGraphBuildSettings OptionsDialog::GetBuildSettings() const
{
    return RenderGraphBuildSettings
    {
        .ShouldOverrideTools = mOverrideTools->isChecked(),
        .Tools =
            RenderGraphBuildTools
            {
                .Helper = mHelper->text().trimmed(),
                .Compiler = mCompiler->text().trimmed(),
                .Validator = mValidator->text().trimmed(),
                .SpirvCross = mSpirvCross->text().trimmed(),
            },
        .WorkerSocket = mWorkerSocket->text().trimmed(),
    };
}

void OptionsDialog::SetResolvedBuildTools(const QString& sdk, const RenderGraphBuildTools& tools)
{
    if (sdk.isEmpty() == true)
    {
        mResolved->setText(QStringLiteral("Resolved paths are shown after a successful automatic build."));
        return;
    }
    QStringList lines{QStringLiteral("Last automatic build used SDK %1").arg(sdk)};
    for (const QString& tool : {tools.Helper, tools.Compiler, tools.Validator, tools.SpirvCross})
    {
        if (tool.isEmpty() == false)
        {
            lines.append(tool);
        }
    }
    lines.append(QStringLiteral("Selection and shader tools are detected again for each build."));
    mResolved->setText(lines.join(QLatin1Char('\n')));
}

void OptionsDialog::SetPlaysStartupSound(bool shouldPlay)
{
    if (mStartupSoundOrNull != nullptr)
    {
        mStartupSoundOrNull->setChecked(shouldPlay);
    }
}

bool OptionsDialog::ShouldPlayStartupSound() const
{
    return mStartupSoundOrNull != nullptr && mStartupSoundOrNull->isChecked() == true;
}

void OptionsDialog::accept()
{
    const RenderGraphBuildSettings settings = GetBuildSettings();
    if (settings.ShouldOverrideTools == true &&
        (settings.Tools.Helper.isEmpty() == true || settings.Tools.Compiler.isEmpty() == true))
    {
        mPages->setCurrentRow(mStack->indexOf(mToolForm->parentWidget()));
        (settings.Tools.Helper.isEmpty() == true ? mHelper : mCompiler)->setFocus();
        mProblem->setText(QStringLiteral("An override needs both the SDK shader helper and the Slang compiler. "
                                         "Fill both in, or turn the override off to use the project's SDK."));
        return;
    }
    QDialog::accept();
}

void OptionsDialog::updateToolFields()
{
    mProblem->clear();
    const bool isOverriding = mOverrideTools->isChecked();
    for (QLineEdit* tool : {mHelper, mCompiler, mValidator, mSpirvCross})
    {
        mToolForm->setRowVisible(tool, isOverriding);
        tool->setEnabled(isOverriding);
    }
}
} // namespace ludus::editor
