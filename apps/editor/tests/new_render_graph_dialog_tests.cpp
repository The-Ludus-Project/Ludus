#include "internal/new_render_graph_dialog.h"
#include "internal/render_graph_availability.h"
#include "internal/render_graph_quick_add.h"
#include "internal/render_graph_template_registry.h"

#include <catch2/catch_test_macros.hpp>

#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QPixmap>
#include <QPushButton>
#include <QSize>

using namespace ludus::editor;

namespace
{
void CheckMinimumSize(NewRenderGraphDialog& inoutDialog)
{
    inoutDialog.resize(inoutDialog.minimumSizeHint());
    QApplication::processEvents();
    for (const QLabel* label : inoutDialog.findChildren<QLabel*>())
    {
        if (label->isVisible() == true)
        {
            CAPTURE(label->text().toStdString());
            CHECK(inoutDialog.rect().contains(label->geometry()) == true);
            if (label->wordWrap() == true)
            {
                CHECK(label->height() >= label->heightForWidth(label->width()));
            }
            else
            {
                CHECK(label->width() >= label->sizeHint().width());
            }
        }
    }
}
} // namespace

TEST_CASE("New Render Graph keeps preview requirements separate and creation portable",
          "[editor][render-graph][templates]")
{
    NewRenderGraphDialog dialog(QStringLiteral("Project"));
    dialog.show();
    CheckMinimumSize(dialog);
    const QSize rasterSize = dialog.size();
    dialog.SelectTemplate(QStringLiteral("restir-di"));
    QLabel* requirementsOrNull = dialog.findChild<QLabel*>(QStringLiteral("newRenderGraphRequirements"));
    QLabel* warningOrNull = dialog.findChild<QLabel*>(QStringLiteral("newRenderGraphWarning"));
    QComboBox* pickerOrNull = dialog.findChild<QComboBox*>(QStringLiteral("newRenderGraphTemplate"));
    QDialogButtonBox* buttonsOrNull = dialog.findChild<QDialogButtonBox*>();
    REQUIRE(requirementsOrNull != nullptr);
    REQUIRE(warningOrNull != nullptr);
    REQUIRE(pickerOrNull != nullptr);
    REQUIRE(buttonsOrNull != nullptr);
    REQUIRE(buttonsOrNull->button(QDialogButtonBox::Ok) != nullptr);
    CHECK(dialog.GetTemplateIdentity() == QStringLiteral("restir-di"));
    CHECK(requirementsOrNull->isVisible() == true);
    CHECK(requirementsOrNull->text().contains(QStringLiteral("Native ray tracing")) == true);
    CHECK(warningOrNull->isVisible() == false);

    RenderGraphDeviceProfile profile;
    profile.Kind = RenderGraphDeviceKind::Native;
    profile.HasCompute = true;
    const QHash<QString, QString> messages = GetUnavailableTemplateRequirements(profile, {});
    dialog.SetUnavailableRequirements(messages);
    CHECK(warningOrNull->isVisible() == true);
    CHECK(warningOrNull->text().contains(QStringLiteral("native ray queries"), Qt::CaseInsensitive) == true);
    CHECK(buttonsOrNull->button(QDialogButtonBox::Ok)->isEnabled() == true);
    CheckMinimumSize(dialog);
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_NEW_GRAPH_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(dialog.grab().save(capture + QStringLiteral("-native.png")) == true);
    }

    RenderGraphQuickAdd palette(RenderGraphTemplateRegistry::GetBuiltIn());
    palette.SetUnavailableRequirements(messages);
    QLineEdit* searchOrNull = palette.findChild<QLineEdit*>(QStringLiteral("renderGraphQuickAddSearch"));
    QLabel* reasonOrNull = palette.findChild<QLabel*>(QStringLiteral("renderGraphQuickAddWarning"));
    REQUIRE(searchOrNull != nullptr);
    REQUIRE(reasonOrNull != nullptr);
    searchOrNull->setText(QStringLiteral("restir di"));
    REQUIRE(palette.GetHighlightedKey() == QStringLiteral("snippet:restir-di"));
    CHECK(warningOrNull->text() == reasonOrNull->text());

    pickerOrNull->setCurrentIndex(pickerOrNull->findData(QStringLiteral("mixed-geometry")));
    CHECK(requirementsOrNull->text().contains(QStringLiteral("Metal or Vulkan compute")) == true);
    CHECK(warningOrNull->isVisible() == false);
    profile.HasCompute = false;
    dialog.SetUnavailableRequirements(GetUnavailableTemplateRequirements(profile, {}));
    CHECK(warningOrNull->isVisible() == true);
    CHECK(warningOrNull->text().contains(QStringLiteral("compute")) == true);
    CHECK(buttonsOrNull->button(QDialogButtonBox::Ok)->isEnabled() == true);

    dialog.SelectTemplate(QStringLiteral("raster"));
    CHECK(requirementsOrNull->isVisible() == false);
    CHECK(warningOrNull->isVisible() == false);
    CheckMinimumSize(dialog);
    CHECK(dialog.size() == rasterSize);
    if (capture.isEmpty() == false)
    {
        REQUIRE(dialog.grab().save(capture + QStringLiteral("-raster.png")) == true);
    }
    for (const RenderGraphTemplate& entry :
         RenderGraphTemplateRegistry::GetBuiltIn().GetTemplates(RenderGraphTemplateKind::Graph))
    {
        CAPTURE(entry.Identity.toStdString());
        dialog.SelectTemplate(entry.Identity);
        CheckMinimumSize(dialog);
    }
}

TEST_CASE("Graph template warnings distinguish missing capabilities from a starting device",
          "[editor][render-graph][templates]")
{
    RenderGraphDeviceProfile profile;
    CHECK(GetUnavailableTemplateRequirements(profile, {}).isEmpty() == true);
    profile.Kind = RenderGraphDeviceKind::Browser;
    CHECK(GetUnavailableTemplateRequirements(profile, {}).contains(QStringLiteral("native-ray-tracing")) == true);
    CHECK(GetUnavailableTemplateRequirements(profile, {}).contains(QStringLiteral("compute-ray-tracing")) == false);
    profile.DeviceName = QStringLiteral("WebGL 2");
    CHECK(GetUnavailableTemplateRequirements(profile, {}).contains(QStringLiteral("compute-ray-tracing")) == true);
    profile.Kind = RenderGraphDeviceKind::Native;
    profile.HasNativeRayQueries = true;
    profile.HasCompute = true;
    CHECK(GetUnavailableTemplateRequirements(profile, {}).isEmpty() == true);
}
