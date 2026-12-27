#include "internal/world_workspace.h"

#include "internal/world_play_behavior.h"

#include "internal/inspector_section.h"

#include <QComboBox>
#include <QDir>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>

namespace ludus::editor
{
void WorldWorkspace::RevealFlashlightField(const QString& entity, const QString& field)
{
    if (SelectEntity(entity) == false)
    {
        return;
    }
    InspectorSection* sectionOrNull =
        mPropertiesPanel->findChild<InspectorSection*>(QStringLiteral("worldComponent:flashlight"));
    QWidget* editorOrNull = Fields_.value(QStringLiteral("flashlight/") + field);
    if (sectionOrNull != nullptr && editorOrNull != nullptr)
    {
        Q_EMIT MaterialPropertiesRequested();
        sectionOrNull->SetCollapsed(false);
        editorOrNull->setFocus();
        QScrollArea* scrollOrNull = mPropertiesPanel->findChild<QScrollArea*>(QStringLiteral("worldInspectorScroll"));
        if (scrollOrNull != nullptr)
        {
            scrollOrNull->ensureWidgetVisible(editorOrNull);
        }
    }
}

void WorldWorkspace::RevealSwitchRule(const QString& entity, const QString& repair)
{
    if (SelectEntity(entity) == false)
    {
        return;
    }
    InspectorSection* sectionOrNull =
        mPropertiesPanel->findChild<InspectorSection*>(QStringLiteral("worldComponent:onInteract"));
    QLabel* hintOrNull = mPropertiesPanel->findChild<QLabel*>(QStringLiteral("worldSwitchPickHint"));
    if (sectionOrNull == nullptr || hintOrNull == nullptr)
    {
        return;
    }
    Q_EMIT MaterialPropertiesRequested();
    sectionOrNull->SetCollapsed(false);
    hintOrNull->setText(repair);
    hintOrNull->show();
    QScrollArea* scrollOrNull = mPropertiesPanel->findChild<QScrollArea*>(QStringLiteral("worldInspectorScroll"));
    if (scrollOrNull != nullptr)
    {
        scrollOrNull->ensureWidgetVisible(sectionOrNull);
    }
}

void WorldWorkspace::BeginSwitchTrace(const QString& world)
{
    mSwitchInspector.Begin(QDir(Root_).filePath(world));
    refreshSwitchTrace();
}

void WorldWorkspace::AppendSwitchTrace(const QString& chunk)
{
    mSwitchInspector.AppendOutput(chunk);
    refreshSwitchTrace();
}

void WorldWorkspace::EndSwitchTrace()
{
    mSwitchInspector.End();
    refreshSwitchTrace();
}

void WorldWorkspace::refreshSwitchTrace()
{
    QLabel* outcomeOrNull = mPropertiesPanel->findChild<QLabel*>(QStringLiteral("worldSwitchOutcome"));
    QLabel* inputOrNull = mPropertiesPanel->findChild<QLabel*>(QStringLiteral("worldSwitchInput"));
    if (outcomeOrNull == nullptr || inputOrNull == nullptr)
    {
        return;
    }
    const bool hasTrace = mSwitchInspector.IsForWorld(Path_);
    outcomeOrNull->setText(hasTrace == true ? mSwitchInspector.DescribeAttempt(Document_, Selected_)
                                            : QStringLiteral("Start Play and press E to inspect an attempt."));
    inputOrNull->setText(hasTrace == true ? mSwitchInspector.DescribeInput() : QString());
    inputOrNull->setVisible(inputOrNull->text().isEmpty() == false);
}

void WorldWorkspace::addSwitchInspector(QFormLayout& inoutRows, QComboBox& inoutTarget)
{
    QWidget* group = inoutRows.parentWidget();
    QLabel* rule = new QLabel(group);
    rule->setTextFormat(Qt::PlainText);
    rule->setTextInteractionFlags(Qt::TextSelectableByMouse);
    rule->setWordWrap(true);
    inoutRows.addRow(rule);
    QPushButton* choose = new QPushButton(QStringLiteral("Pick Light in Viewport"), group);
    choose->setObjectName(QStringLiteral("worldSwitchPick"));
    QPushButton* locate = new QPushButton(QStringLiteral("Select Target Light"), group);
    inoutRows.addRow(choose);
    inoutRows.addRow(locate);
    QLabel* pickHint = new QLabel(group);
    pickHint->setObjectName(QStringLiteral("worldSwitchPickHint"));
    pickHint->setWordWrap(true);
    pickHint->hide();
    inoutRows.addRow(pickHint);
    connect(choose, &QPushButton::clicked, this, [this, choose, pickHint]() {
        if (mSwitchPickOwner == Selected_)
        {
            setSwitchLightPickOwner({});
            pickHint->hide();
            choose->setText(QStringLiteral("Pick Light in Viewport"));
            return;
        }
        setSwitchLightPickOwner(Selected_);
        pickHint->setText(QStringLiteral("Click an eligible Light in the World viewport."));
        pickHint->show();
        choose->setText(QStringLiteral("Cancel Target Pick"));
    });
    connect(locate, &QPushButton::clicked, this, [this, &inoutTarget, pickHint]() {
        if (Pending_ == true)
        {
            pickHint->setText(QStringLiteral("Apply the rule before selecting its target."));
            pickHint->show();
            return;
        }
        static_cast<void>(SelectEntity(inoutTarget.currentData().toString()));
    });
    const auto updateRule = [this, rule, locate, &inoutTarget]() {
        const QString target = inoutTarget.currentData().toString();
        const QJsonObject light = Document_.Entity(target);
        const bool canToggle = CanToggleWorldLight(light);
        locate->setEnabled(canToggle);
        rule->setText(
            canToggle == true
                ? QStringLiteral("On Interact → Toggle Light · %1").arg(Document_.GetQualifiedEntityName(target))
                : (target.isEmpty() == true
                       ? QStringLiteral("On Interact → Toggle Light · Choose a target light.")
                       : QStringLiteral("Target %1 is unavailable. Choose another light and Apply.").arg(target)));
    };
    connect(&inoutTarget, &QComboBox::currentIndexChanged, rule, updateRule);
    updateRule();
    for (const QString& name : {QStringLiteral("worldSwitchOutcome"), QStringLiteral("worldSwitchInput")})
    {
        QLabel* label = new QLabel(group);
        label->setObjectName(name);
        label->setTextFormat(Qt::PlainText);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        label->setWordWrap(true);
        inoutRows.addRow(label);
    }
}

bool WorldWorkspace::pickSwitchLight(const QString& target)
{
    if (mSwitchPickOwner.isEmpty() == true)
    {
        return false;
    }
    if (mSwitchPickOwner != Selected_)
    {
        setSwitchLightPickOwner({});
        return false;
    }
    QComboBox* choicesOrNull = mPropertiesPanel->findChild<QComboBox*>(QStringLiteral("worldField:onInteract/light"));
    QLabel* hintOrNull = mPropertiesPanel->findChild<QLabel*>(QStringLiteral("worldSwitchPickHint"));
    if (choicesOrNull == nullptr || hintOrNull == nullptr)
    {
        setSwitchLightPickOwner({});
        return false;
    }
    const foundation::int32 index = choicesOrNull->findData(target);
    if (index < 0 || CanToggleWorldLight(Document_.Entity(target)) == false)
    {
        hintOrNull->setText(QStringLiteral("Choose an enabled, non-baked Light with positive brightness."));
        return true;
    }
    setSwitchLightPickOwner({});
    choicesOrNull->setCurrentIndex(index);
    QPushButton* chooseOrNull = mPropertiesPanel->findChild<QPushButton*>(QStringLiteral("worldSwitchPick"));
    if (chooseOrNull != nullptr)
    {
        chooseOrNull->setText(QStringLiteral("Pick Light in Viewport"));
    }
    hintOrNull->setText(QStringLiteral("Target selected. Apply to commit the rule."));
    return true;
}
} // namespace ludus::editor
