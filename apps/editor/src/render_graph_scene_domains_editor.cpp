#include "internal/render_graph_scene_domains_editor.h"

#include "internal/render_graph_scene_domains.h"

#include <QCheckBox>
#include <QGridLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStringList>
#include <QVBoxLayout>

namespace ludus::editor
{
using namespace foundation;
namespace format = content::render_graph_format;
namespace
{
constexpr int32 CLASSES_PER_ROW = 2;
constexpr int32 ROWS_PER_ROLE = 1 + (static_cast<int32>(format::SCENE_CLASS_COUNT) + 1) / CLASSES_PER_ROW;
constexpr int32 CLASS_INDENT = 12;
/// Gap between columns that still fits the narrowest Properties dock.
constexpr int32 COLUMN_SPACING = 4;

QString DescribeIntent(uint32 intent)
{
    if (intent == 0)
    {
        return QStringLiteral("No role is declared, so a build does not check which objects this Scene's passes use.");
    }
    QStringList excluded;
    for (usize index = 0; index < format::SCENE_ROLE_COUNT; ++index)
    {
        const format::SceneRole role = static_cast<format::SceneRole>(index);
        if (format::IsSceneRoleDeclared(intent, role) == true && (intent & format::GetSceneRoleMask(role)) == 0)
        {
            excluded.append(GetSceneRoleName(role));
        }
    }
    QString text = QStringLiteral("A build fails when a pass misses an included class or uses an excluded one.");
    if (excluded.isEmpty() == false)
    {
        text += QStringLiteral(" Every object is excluded from: %1.").arg(excluded.join(QStringLiteral(", ")));
    }
    return text;
}
} // namespace

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): authored intent, then the one suggested from the passes.
RenderGraphSceneDomainsEditor::RenderGraphSceneDomainsEditor(uint32 intent,
                                                             uint32 suggestedIntent,
                                                             const QString& problem,
                                                             QWidget* parentOrNull)
    : QWidget(parentOrNull), mIntent(intent), mSuggestedIntent(suggestedIntent),
      mSuggest(new QPushButton(QStringLiteral("Declare Used Roles"), this)),
      mClear(new QPushButton(QStringLiteral("Clear Domains"), this)), mMessage(new QLabel(this))
{
    setObjectName(QStringLiteral("renderGraphSceneDomainsEditor"));
    // A build diagnostic names this field; node Details outlines and focuses the control that carries it.
    setProperty("renderGraphField", QString::fromLatin1(RENDER_GRAPH_SCENE_DOMAINS_FIELD));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    QGridLayout* grid = new QGridLayout;
    grid->setHorizontalSpacing(COLUMN_SPACING);
    grid->setColumnMinimumWidth(0, CLASS_INDENT);
    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(2, 1);
    layout->addLayout(grid);
    for (usize roleIndex = 0; roleIndex < format::SCENE_ROLE_COUNT; ++roleIndex)
    {
        const format::SceneRole role = static_cast<format::SceneRole>(roleIndex);
        const int32 firstRow = static_cast<int32>(roleIndex) * ROWS_PER_ROLE;
        QCheckBox* declared = new QCheckBox(GetSceneRoleName(role), this);
        declared->setObjectName(QStringLiteral("renderGraphSceneRole_") + GetSceneRoleField(role));
        declared->setToolTip(DescribeSceneRole(role) +
                             QStringLiteral(" Check it to declare which classes the Scene supplies."));
        connect(declared, &QCheckBox::clicked, this, [this, role](bool isDeclared) {
            edit(DeclareSceneRole(mIntent, role, isDeclared));
        });
        grid->addWidget(declared, firstRow, 0, 1, 1 + CLASSES_PER_ROW);
        mRoles[roleIndex] = declared;
        for (usize classIndex = 0; classIndex < format::SCENE_CLASS_COUNT; ++classIndex)
        {
            const format::SceneClass sceneClass = static_cast<format::SceneClass>(classIndex);
            const QString className = GetSceneClassName(sceneClass);
            QCheckBox* included = new QCheckBox(className, this);
            included->setObjectName(
                QStringLiteral("renderGraphSceneClass_%1_%2").arg(GetSceneRoleField(role), className));
            included->setAccessibleName(QStringLiteral("%1 objects as %2").arg(className, GetSceneRoleName(role)));
            connect(included, &QCheckBox::clicked, this, [this, role, sceneClass](bool isIncluded) {
                edit(IncludeSceneClass(mIntent, role, sceneClass, isIncluded));
            });
            if (format::HasSceneRoleModel(role, sceneClass) == false)
            {
                included->setEnabled(false);
                included->setToolTip(QStringLiteral("Distance fields have no edge feature model, so no graph can "
                                                    "diffract light at them. Include them as Blocker to keep their "
                                                    "shadows."));
            }
            grid->addWidget(included,
                            firstRow + 1 + static_cast<int32>(classIndex) / CLASSES_PER_ROW,
                            1 + static_cast<int32>(classIndex) % CLASSES_PER_ROW);
            mClasses[roleIndex][classIndex] = included;
        }
    }
    mSuggest->setObjectName(QStringLiteral("renderGraphDeclareSceneDomains"));
    mSuggest->setToolTip(QStringLiteral("Replace the choices with the roles and classes that the drawing graph's "
                                        "passes serve. Roles it cannot establish stay undeclared."));
    mClear->setObjectName(QStringLiteral("renderGraphClearSceneDomains"));
    connect(mSuggest, &QPushButton::clicked, this, [this]() { edit(mSuggestedIntent); });
    connect(mClear, &QPushButton::clicked, this, [this]() { edit(0); });
    layout->addWidget(mSuggest);
    layout->addWidget(mClear);
    mMessage->setObjectName(QStringLiteral("renderGraphSceneDomainsMessage"));
    mMessage->setTextFormat(Qt::PlainText);
    mMessage->setWordWrap(true);
    mMessage->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    layout->addWidget(mMessage);
    showIntent();
    if (problem.isEmpty() == false)
    {
        mClear->setEnabled(true);
        mMessage->setText(problem);
    }
}

uint32 RenderGraphSceneDomainsEditor::GetIntent() const noexcept
{
    return mIntent;
}

void RenderGraphSceneDomainsEditor::ShowProblem(const QString& message)
{
    mMessage->setText(message);
}

void RenderGraphSceneDomainsEditor::edit(uint32 intent)
{
    mIntent = intent;
    showIntent();
    Q_EMIT IntentEdited(intent);
}

void RenderGraphSceneDomainsEditor::showIntent()
{
    for (usize roleIndex = 0; roleIndex < format::SCENE_ROLE_COUNT; ++roleIndex)
    {
        const format::SceneRole role = static_cast<format::SceneRole>(roleIndex);
        const QSignalBlocker roleBlocker(mRoles[roleIndex]);
        mRoles[roleIndex]->setChecked(format::IsSceneRoleDeclared(mIntent, role));
        for (usize classIndex = 0; classIndex < format::SCENE_CLASS_COUNT; ++classIndex)
        {
            const QSignalBlocker classBlocker(mClasses[roleIndex][classIndex]);
            mClasses[roleIndex][classIndex]->setChecked(
                format::IsSceneClassIntended(mIntent, role, static_cast<format::SceneClass>(classIndex)));
        }
    }
    mSuggest->setEnabled(mSuggestedIntent != 0 && mSuggestedIntent != mIntent);
    mClear->setEnabled(mIntent != 0);
    mMessage->setText(DescribeIntent(mIntent));
}
} // namespace ludus::editor
