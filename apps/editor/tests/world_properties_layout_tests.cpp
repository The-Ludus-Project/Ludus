#include "internal/controller.h"
#include "internal/editor_style.h"
#include "internal/inspector_fields.h"
#include "internal/inspector_section.h"
#include "internal/theme_colour.h"
#include "internal/workspace_style.h"
#include "internal/world_renderable.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/types.h>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPoint>
#include <QPushButton>
#include <QRect>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QSettings>
#include <QString>
#include <QStyle>
#include <QStyleOptionButton>
#include <QTemporaryDir>
#include <QTest>
#include <QVBoxLayout>

#include <catch2/catch_test_macros.hpp>

#include <iterator>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;

constexpr int32 SETTLE_TIMEOUT_MILLISECONDS = 10000;
constexpr int32 TEXTURE_SIZE = 4;
/// Tall enough that every section is laid out on screen, so the screenshots show the whole inspector.
constexpr int32 DOCK_HEIGHT = 2000;
/// A docked Properties panel at the editor's usual window size, where a component added after Transform must show.
constexpr int32 DOCKED_PANEL_HEIGHT = 508;
/// Dock widths from the narrowest the editor allows to a roomy one.
constexpr int32 NARROW_DOCK_WIDTH = 260;
constexpr int32 MEDIUM_DOCK_WIDTH = 320;
/// Where a Mac capture showed the Colour row keep R and drop G and B.
constexpr int32 COLOUR_WRAP_DOCK_WIDTH = 300;
/// A light range typed in the round-trip test, in metres.
constexpr float64 EDITED_RANGE_METRES = 12;
constexpr int32 WIDE_DOCK_WIDTH = 480;
/// The six material presets a metallic-roughness slot offers, in the order its "Convert to" menu lists them.
struct MaterialPresetExpectation
{
    const char* ObjectName;
    const char* Text;
};
constexpr MaterialPresetExpectation MATERIAL_PRESETS[] = {
    {"worldMakeDiffuse", "Make Diffuse…"},
    {"worldMakeCoatedDiffuse", "Make Coated Diffuse…"},
    {"worldMakeCoatedConductor", "Make Coated Conductor…"},
    {"worldAssignHairCard", "Make Hair Card"},
    {"worldAssignSkin", "Make Skin"},
    {"worldAssignEye", "Make Eye"},
};
/// Before the menu, each preset was a full-width button on a row of its own.
constexpr int32 STACKED_PRESET_BUTTON_COUNT = 6;
/// A metallic-roughness slot's menu starts with the current model and a separator.
constexpr int32 PRESET_MENU_HEADER_ACTION_COUNT = 2;
/// The section may end a row or two below the control (its own padding and the next section's spacing), no more.
constexpr int32 TRAILING_ROW_COUNT = 2;
constexpr int32 DOCK_WIDTHS[] = {
    WORLD_PROPERTIES_MINIMUM_WIDTH,
    NARROW_DOCK_WIDTH,
    COLOUR_WRAP_DOCK_WIDTH,
    MEDIUM_DOCK_WIDTH,
    WIDE_DOCK_WIDTH,
};
/// Wide enough for a section's whole help on one line, so narrowing it brings "More" in during a resize.
constexpr int32 WIDE_SECTION_WIDTH = 2000;
/// The range of section widths the help line is cut at, and the step between them (pixels); the step is prime so
/// the widths do not line up with the glyph advances.
constexpr int32 MINIMUM_HELP_WIDTH = 120;
constexpr int32 MAXIMUM_HELP_WIDTH = 640;
constexpr int32 HELP_WIDTH_STEP = 7;

void WriteFixtureFile(const QString& path, const QByteArray& bytes)
{
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

/// A textured floor lit by one point light, so Properties shows a scene instance with a base colour map.
void WriteTexturedSource(const QString& path)
{
    WriteFixtureFile(path,
                     QByteArrayLiteral("LookAt 0 2 5  0 0 0  0 1 0\n"
                                       "Camera \"perspective\" \"float fov\" [45]\nWorldBegin\n"
                                       "LightSource \"point\" \"rgb I\" [3 3 3] \"point3 from\" [0 2 0]\n"
                                       "Texture \"checks\" \"spectrum\" \"imagemap\" \"string filename\" "
                                       "\"textures/checks.png\"\n"
                                       "Material \"diffuse\" \"texture reflectance\" \"checks\"\n"
                                       "Shape \"trianglemesh\" \"point3 P\" [-3 0 -3  3 0 -3  3 0 3  -3 0 3]\n"
                                       "\"point2 uv\" [0 0  1 0  1 1  0 1] \"integer indices\" [0 1 2  0 2 3]\n"));
    QImage texture(TEXTURE_SIZE, TEXTURE_SIZE, QImage::Format_RGB32);
    texture.fill(QColor(Qt::darkCyan));
    texture.setPixelColor(0, 0, QColor(Qt::white));
    const QString texturePath = QDir(QFileInfo(path).absolutePath()).filePath(QStringLiteral("textures/checks.png"));
    REQUIRE(QDir().mkpath(QFileInfo(texturePath).absolutePath()) == true);
    REQUIRE(texture.save(texturePath) == true);
    WriteFixtureFile(QDir(QFileInfo(path).absolutePath()).filePath(QStringLiteral("LICENSE.txt")),
                     QByteArrayLiteral("CC0 synthetic fixture\n"));
}

void WaitForWorld(WorldWorkspace& inoutWorkspace)
{
    REQUIRE(QTest::qWaitFor([&inoutWorkspace]() { return inoutWorkspace.CanSave() == true; },
                            SETTLE_TIMEOUT_MILLISECONDS) == true);
}

ToolingPaths MakeSceneTools()
{
    ToolingPaths tools;
    tools.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    return tools;
}

void CreateImportedWorld(const QString& root, const QString& path, const QString& source)
{
    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(path) == true);
    REQUIRE(workspace.ImportScene(source) == true);
    WaitForWorld(workspace);
    REQUIRE(workspace.Save() == true);
    WaitForWorld(workspace);
    workspace.StopPreview();
}

void AttachComponent(QWidget& inoutProperties, const QString& component)
{
    INFO(component.toStdString());
    QPushButton* attachOrNull = inoutProperties.findChild<QPushButton*>(QStringLiteral("worldAttach"));
    REQUIRE(attachOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([attachOrNull]() { return attachOrNull->isEnabled() == true; },
                            SETTLE_TIMEOUT_MILLISECONDS) == true);
    const QString name = QStringLiteral("worldAttach:") + component;
    QAction* choiceOrNull = inoutProperties.findChild<QAction*>(name);
    REQUIRE(choiceOrNull != nullptr);
    choiceOrNull->trigger();
    REQUIRE(inoutProperties.findChild<QAction*>(name) == nullptr);
}

QString Describe(const QWidget& widget)
{
    QString name = QString::fromLatin1(widget.metaObject()->className()) + QStringLiteral(" ") + widget.objectName();
    const QLabel* labelOrNull = qobject_cast<const QLabel*>(&widget);
    if (labelOrNull != nullptr)
    {
        name += QStringLiteral(" \"") + labelOrNull->text() + QStringLiteral("\"");
    }
    const QAbstractButton* buttonOrNull = qobject_cast<const QAbstractButton*>(&widget);
    if (buttonOrNull != nullptr)
    {
        name += QStringLiteral(" \"") + buttonOrNull->text() + QStringLiteral("\"");
    }
    const QLineEdit* fieldOrNull = qobject_cast<const QLineEdit*>(&widget);
    if (fieldOrNull != nullptr)
    {
        name += QStringLiteral(" \"") + fieldOrNull->text() + QStringLiteral("\"");
    }
    return name;
}

/// Whether widget sits inside a scroll bar or a combo box's own popup machinery, which lay themselves out.
bool IsInternal(const QWidget& widget, const QWidget& root)
{
    for (const QWidget* ancestorOrNull = &widget; ancestorOrNull != nullptr && ancestorOrNull != &root;
         ancestorOrNull = ancestorOrNull->parentWidget())
    {
        if (qobject_cast<const QScrollBar*>(ancestorOrNull) != nullptr ||
            (ancestorOrNull != &widget && qobject_cast<const QComboBox*>(ancestorOrNull) != nullptr))
        {
            return true;
        }
    }
    return false;
}

/// Every visible widget in the Properties panel lies within its parent horizontally and has the room its text
/// needs: labels show their whole text (or wrap to their full height), number fields show their whole value,
/// buttons and choices have their natural width. Only ElidedLabel may shorten its text, and then it carries the
/// full text as its tooltip.
void CheckNothingClipped(const QWidget& panel)
{
    const QScrollArea* scrollOrNull = panel.findChild<QScrollArea*>(QStringLiteral("worldInspectorScroll"));
    REQUIRE(scrollOrNull != nullptr);
    REQUIRE(scrollOrNull->widget() != nullptr);
    // The inspector never needs a horizontal scroll bar: its content follows the dock's width.
    CHECK(scrollOrNull->widget()->width() <= scrollOrNull->viewport()->width());
    for (const QWidget* widget : panel.findChildren<QWidget*>())
    {
        if (widget->isVisible() == false || IsInternal(*widget, panel) == true || widget->isWindow() == true)
        {
            continue;
        }
        INFO(Describe(*widget).toStdString());
        const QWidget* parentOrNull = widget->parentWidget();
        if (parentOrNull != nullptr && parentOrNull != scrollOrNull->viewport())
        {
            CHECK(widget->geometry().left() >= 0);
            CHECK(widget->geometry().right() <= parentOrNull->width() - 1);
        }
        const QRect onPanel(widget->mapTo(&panel, QPoint(0, 0)), widget->size());
        CHECK(onPanel.left() >= 0);
        CHECK(onPanel.right() <= panel.width() - 1);
        const ElidedLabel* elidedOrNull = qobject_cast<const ElidedLabel*>(widget);
        const InspectorLabel* inspectorLabelOrNull = qobject_cast<const InspectorLabel*>(widget);
        const QLabel* labelOrNull = qobject_cast<const QLabel*>(widget);
        if (inspectorLabelOrNull != nullptr && inspectorLabelOrNull->IsElided() == true)
        {
            // A label shortened by the shared column keeps its whole text in the tooltip, before any detail.
            CHECK(inspectorLabelOrNull->toolTip().startsWith(inspectorLabelOrNull->text()) == true);
        }
        else if (elidedOrNull != nullptr)
        {
            if (elidedOrNull->IsElided() == true)
            {
                CHECK(elidedOrNull->toolTip().isEmpty() == false);
                // Material values use descriptive tooltips with the texture's role and metadata, checked below.
                if (elidedOrNull->objectName().startsWith(QStringLiteral("worldMaterial:")) == false)
                {
                    const QString head = elidedOrNull->text().section(QStringLiteral("…"), 0, 0);
                    CHECK(elidedOrNull->toolTip().startsWith(head) == true);
                }
            }
        }
        else if (labelOrNull != nullptr && labelOrNull->text().isEmpty() == false)
        {
            if (labelOrNull->wordWrap() == true)
            {
                CHECK(labelOrNull->heightForWidth(labelOrNull->width()) <= labelOrNull->height());
            }
            else
            {
                CHECK(labelOrNull->sizeHint().width() <= labelOrNull->width());
            }
        }
        const QLineEdit* fieldOrNull = qobject_cast<const QLineEdit*>(widget);
        bool isNumber = false;
        if (fieldOrNull != nullptr)
        {
            static_cast<void>(fieldOrNull->text().toDouble(&isNumber));
        }
        if (isNumber == true)
        {
            CHECK(fieldOrNull->width() >= ComputeLineEditWidth(*fieldOrNull, fieldOrNull->text()));
        }
        if (qobject_cast<const QAbstractButton*>(widget) != nullptr ||
            qobject_cast<const QComboBox*>(widget) != nullptr)
        {
            CHECK(widget->width() >= widget->minimumSizeHint().width());
        }
        if (qobject_cast<const QPushButton*>(widget) != nullptr)
        {
            CHECK(widget->width() >= widget->sizeHint().width());
        }
        if (qobject_cast<const InspectorSection*>(widget) != nullptr)
        {
            CHECK(widget->width() >= widget->minimumSizeHint().width());
            if (widget->hasHeightForWidth() == true)
            {
                CHECK(widget->height() >= widget->heightForWidth(widget->width()));
            }
        }
    }
}
/// Waits until the dock has this width and its sections and buttons have laid out at it.
void WaitForDockWidth(QWidget& inoutDock, const QWidget& panel, const QScrollArea& scroll, const int32 width)
{
    inoutDock.resize(width, DOCK_HEIGHT);
    CHECK(QTest::qWaitFor(
              [&inoutDock, &panel, &scroll, width]() {
                  if (inoutDock.width() != width || scroll.widget()->width() > scroll.viewport()->width())
                  {
                      return false;
                  }
                  for (const InspectorSection* group : inoutDock.findChildren<InspectorSection*>())
                  {
                      if (group->isVisible() == true && group->hasHeightForWidth() == true &&
                          group->height() < group->heightForWidth(group->width()))
                      {
                          return false;
                      }
                  }
                  for (const QAbstractButton* button : panel.findChildren<QAbstractButton*>())
                  {
                      if (button->isVisible() == true && IsInternal(*button, panel) == false &&
                          button->width() < button->minimumSizeHint().width())
                      {
                          return false;
                      }
                  }
                  return true;
              },
              SETTLE_TIMEOUT_MILLISECONDS) == true);
}
/// Where a widget sits inside one of its ancestors.
QRect GetRectangleIn(const QWidget& ancestor, const QWidget& widget)
{
    return {widget.mapTo(&ancestor, QPoint(0, 0)), widget.size()};
}
} // namespace

TEST_CASE("Properties keeps every field, label and value whole from the narrowest dock width",
          "[editor][world][inspector][layout]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString projectPath = QDir(directory.path()).filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(projectPath) == true);
    const QString root = QFileInfo(projectPath).canonicalFilePath();
    const QString source = directory.filePath(QStringLiteral("source/textured.pbrt"));
    WriteTexturedSource(source);
    const QString path = QDir(root).filePath(QStringLiteral("textured.world.json"));
    CreateImportedWorld(root, path, source);

    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    // The shell hosts the inspector in its Properties tool window; this widget stands in for that dock.
    QWidget dock;
    dock.setObjectName(QStringLiteral("propertiesDockStandIn"));
    QVBoxLayout* dockLayout = new QVBoxLayout(&dock);
    dockLayout->setContentsMargins(0, 0, 0, 0);
    QWidget* panelOrNull = workspace.TakePropertiesPanel(&dock);
    REQUIRE(panelOrNull != nullptr);
    dockLayout->addWidget(panelOrNull);
    ApplyWorkspaceStyle(&dock);
    REQUIRE(workspace.Open(path) == true);
    WaitForWorld(workspace);

    QString floor;
    for (const QJsonValue value : workspace.Document().Draft().value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = value.toObject();
        if (HasWorldSceneSlot(entity) == true && floor.isEmpty() == true)
        {
            floor = workspace.Document().GetEntityKey(entity);
        }
    }
    REQUIRE(floor.isEmpty() == false);
    REQUIRE(workspace.SelectEntity(floor) == true);
    dock.resize(WIDE_DOCK_WIDTH, DOCK_HEIGHT);
    dock.show();
    // The imported floor already owns its Renderable. A World-created cube exercises the authored colour rows below.
    REQUIRE(dock.findChildren<InspectorSection*>(QStringLiteral("worldComponent:renderable")).size() == 1);
    CHECK(dock.findChild<QAction*>(QStringLiteral("worldAttach:renderable")) == nullptr);
    REQUIRE(QTest::qWaitFor(
                [&dock]() {
                    const QWidget* thumbnailOrNull =
                        dock.findChild<QWidget*>(QStringLiteral("worldMaterialThumbnail:Base colour"));
                    return thumbnailOrNull != nullptr && thumbnailOrNull->isVisible() == true;
                },
                SETTLE_TIMEOUT_MILLISECONDS) == true);
    REQUIRE(dock.findChild<InspectorSection*>(QStringLiteral("worldMaterial")) != nullptr);
    REQUIRE(dock.findChild<QLineEdit*>(QStringLiteral("worldField:scene/position2")) != nullptr);
    const QScrollArea* scrollOrNull = dock.findChild<QScrollArea*>(QStringLiteral("worldInspectorScroll"));
    REQUIRE(scrollOrNull != nullptr);
    REQUIRE(scrollOrNull->widget() != nullptr);

    const auto checkDockWidth = [&dock, panelOrNull, scrollOrNull](const int32 width) {
        INFO("Dock width " << width);
        // The forms wrap at the new width. Let the scroll area process the resulting layout requests
        // before checking the geometry, including the height that the wrapped rows need.
        // Thanks to the Qt contributors for QScrollArea::event's layout-request handling:
        // https://github.com/qt/qtbase/blob/v6.8.3/src/widgets/widgets/qscrollarea.cpp#L252-L267
        WaitForDockWidth(dock, *panelOrNull, *scrollOrNull, width);
        CHECK(dock.width() == width);
        CheckNothingClipped(*panelOrNull);
    };

    for (const int32 width : DOCK_WIDTHS)
    {
        INFO("Imported floor, dock width " << width);
        checkDockWidth(width);
        // The Material section's labels read whole at every width, beside their values or above them ("Reflectance",
        // not "Reflectance (li…" or "Mod…"), and from the narrow dock up the texture reads whole beside its thumbnail.
        InspectorSection* materialOrNull = dock.findChild<InspectorSection*>(QStringLiteral("worldMaterial"));
        REQUIRE(materialOrNull != nullptr);
        for (const InspectorLabel* label : materialOrNull->GetFields().findChildren<InspectorLabel*>())
        {
            INFO(label->text().toStdString());
            CHECK((label->isVisible() == false || label->IsElided() == false));
        }
        const ElidedLabel* textureOrNull = dock.findChild<ElidedLabel*>(QStringLiteral("worldMaterial:Base colour"));
        REQUIRE(textureOrNull != nullptr);
        CHECK((width < NARROW_DOCK_WIDTH || textureOrNull->IsElided() == false));
        CHECK(textureOrNull->toolTip().startsWith(QStringLiteral("Base colour map: texture")) == true);
        CHECK(textureOrNull->toolTip().contains(QStringLiteral("%1 × %1, sRGB colour").arg(TEXTURE_SIZE)) == true);
        if (qEnvironmentVariableIsSet("LUDUS_PROPERTIES_SCREENSHOT_DIRECTORY") == true)
        {
            const QDir shots(qEnvironmentVariable("LUDUS_PROPERTIES_SCREENSHOT_DIRECTORY"));
            // The inspector's whole content at this width, then the dock as it shows.
            REQUIRE(scrollOrNull->widget()->grab().save(
                        shots.filePath(QStringLiteral("properties-%1.png").arg(width))) == true);
        }
    }

    QAction* createCubeOrNull = workspace.findChild<QAction*>(QStringLiteral("worldCreateCube"));
    REQUIRE(createCubeOrNull != nullptr);
    createCubeOrNull->trigger();
    WaitForWorld(workspace);
    REQUIRE(workspace.GetSelectedEntity() != floor);
    REQUIRE(dock.findChildren<InspectorSection*>(QStringLiteral("worldComponent:renderable")).size() == 1);
    // A long colour value, as the staircase's Renderable showed it ("0.818579" read as "818579").
    QLineEdit* redOrNull = dock.findChild<QLineEdit*>(QStringLiteral("worldField:renderable/r"));
    REQUIRE(redOrNull != nullptr);
    redOrNull->setText(QStringLiteral("0.818579"));
    for (const int32 width : DOCK_WIDTHS)
    {
        INFO("World-created cube");
        checkDockWidth(width);
    }

    // The default World's Transform reads as one Position, Rotation and Scale line each, typed or scrubbed by its
    // axis letters rather than dragged on nine sliders.
    const auto findField = [&dock](const char* key) {
        QLineEdit* fieldOrNull =
            dock.findChild<QLineEdit*>(QStringLiteral("worldField:transform/") + QString::fromLatin1(key));
        REQUIRE(fieldOrNull != nullptr);
        return fieldOrNull;
    };
    const QLineEdit& xField = *findField("x");
    const QLineEdit& yField = *findField("y");
    const QLineEdit& zField = *findField("z");
    CHECK(QTest::qWaitFor(
              [&dock, &xField, &yField, &zField]() {
                  const QRect x = GetRectangleIn(dock, xField);
                  const QRect y = GetRectangleIn(dock, yField);
                  const QRect z = GetRectangleIn(dock, zField);
                  return x.right() < y.left() && y.right() < z.left();
              },
              SETTLE_TIMEOUT_MILLISECONDS) == true);
    const QRect x = GetRectangleIn(dock, xField);
    const QRect y = GetRectangleIn(dock, yField);
    const QRect z = GetRectangleIn(dock, zField);
    CHECK(y.top() < x.bottom());
    CHECK(z.top() < x.bottom());
    CHECK(GetRectangleIn(dock, *findField("rx")).top() >= x.bottom());
    CHECK(GetRectangleIn(dock, *findField("sx")).top() >= GetRectangleIn(dock, *findField("rx")).bottom());
    for (const char* key : {"x", "rx", "sx"})
    {
        CHECK(findField(key)->parentWidget()->findChild<BoundedSlider*>(QString(), Qt::FindDirectChildrenOnly) ==
              nullptr);
    }

    // Apply and Reset appear only with unapplied edits, and say how many fields changed.
    const QWidget* footerOrNull = dock.findChild<QWidget*>(QStringLiteral("worldCommitFooter"));
    const QLabel* summaryOrNull = dock.findChild<QLabel*>(QStringLiteral("worldPendingSummary"));
    REQUIRE(footerOrNull != nullptr);
    REQUIRE(summaryOrNull != nullptr);
    CHECK(footerOrNull->isVisible() == false);
    QLineEdit* scaleOrNull = dock.findChild<QLineEdit*>(QStringLiteral("worldField:transform/sz"));
    REQUIRE(scaleOrNull != nullptr);
    scaleOrNull->selectAll();
    QTest::keyClicks(scaleOrNull, QStringLiteral("2"));
    CHECK(footerOrNull->isVisible() == true);
    // Reset brings back the applied values and hides the footer again.
    QPushButton* resetOrNull = dock.findChild<QPushButton*>(QStringLiteral("worldReset"));
    REQUIRE(resetOrNull != nullptr);
    resetOrNull->click();
    CHECK(footerOrNull->isVisible() == false);
    scaleOrNull = dock.findChild<QLineEdit*>(QStringLiteral("worldField:transform/sz"));
    REQUIRE(scaleOrNull != nullptr);
    scaleOrNull->selectAll();
    QTest::keyClicks(scaleOrNull, QStringLiteral("2"));
    CHECK(summaryOrNull->text() == QStringLiteral("1 unapplied change"));
    QLineEdit* greenOrNull = dock.findChild<QLineEdit*>(QStringLiteral("worldField:renderable/g"));
    REQUIRE(greenOrNull != nullptr);
    greenOrNull->selectAll();
    QTest::keyClicks(greenOrNull, QStringLiteral("0.5"));
    CHECK(summaryOrNull->text() == QStringLiteral("2 unapplied changes"));
    // The edits preview in the viewport first; Reset is available again once that preview has settled.
    REQUIRE(QTest::qWaitFor([resetOrNull]() { return resetOrNull->isEnabled() == true; },
                            SETTLE_TIMEOUT_MILLISECONDS) == true);
    resetOrNull->click();
    CHECK(footerOrNull->isVisible() == false);
    workspace.StopPreview();
}

namespace
{
/// The text of the label beside inoutField in its inspector form, or empty when it has none.
QString GetFormLabelText(QWidget& inoutField)
{
    for (QWidget* rowOrNull = &inoutField; rowOrNull != nullptr; rowOrNull = rowOrNull->parentWidget())
    {
        QWidget* parentOrNull = rowOrNull->parentWidget();
        QFormLayout* formOrNull =
            parentOrNull == nullptr ? nullptr : qobject_cast<QFormLayout*>(parentOrNull->layout());
        if (formOrNull != nullptr && formOrNull->indexOf(rowOrNull) >= 0)
        {
            const QLabel* labelOrNull = qobject_cast<QLabel*>(formOrNull->labelForField(rowOrNull));
            return labelOrNull == nullptr ? QString() : labelOrNull->text();
        }
    }
    return {};
}

/// The light component of entity as the World draft holds it.
QJsonObject GetDraftLight(const WorldWorkspace& workspace, const QString& entity)
{
    return workspace.Document()
        .Entity(entity)
        .value(QStringLiteral("components"))
        .toObject()
        .value(QStringLiteral("light"))
        .toObject();
}

/// Clicks Apply Changes once the World is ready for it.
void ApplyChanges(QWidget& inoutProperties, WorldWorkspace& inoutWorkspace)
{
    QPushButton* applyOrNull = inoutProperties.findChild<QPushButton*>(QStringLiteral("worldApply"));
    REQUIRE(applyOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([applyOrNull]() { return applyOrNull->isEnabled() == true; },
                            SETTLE_TIMEOUT_MILLISECONDS) == true);
    applyOrNull->click();
    WaitForWorld(inoutWorkspace);
    QTest::qWait(0);
}
} // namespace

TEST_CASE("Light fields follow the light's kind, and an untouched number keeps every stored digit",
          "[editor][world][inspector]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString projectPath = QDir(directory.path()).filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(projectPath) == true);
    const QString root = QFileInfo(projectPath).canonicalFilePath();
    const QString source = directory.filePath(QStringLiteral("source/textured.pbrt"));
    WriteTexturedSource(source);
    const QString path = QDir(root).filePath(QStringLiteral("textured.world.json"));
    CreateImportedWorld(root, path, source);

    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    QWidget dock;
    QVBoxLayout* dockLayout = new QVBoxLayout(&dock);
    QWidget* panelOrNull = workspace.TakePropertiesPanel(&dock);
    REQUIRE(panelOrNull != nullptr);
    dockLayout->addWidget(panelOrNull);
    REQUIRE(workspace.Open(path) == true);
    WaitForWorld(workspace);
    QString floor;
    for (const QJsonValue value : workspace.Document().Draft().value(QStringLiteral("entities")).toArray())
    {
        if (HasWorldSceneSlot(value.toObject()) == true && floor.isEmpty() == true)
        {
            floor = workspace.Document().GetEntityKey(value.toObject());
        }
    }
    REQUIRE(floor.isEmpty() == false);
    REQUIRE(workspace.SelectEntity(floor) == true);
    dock.resize(WIDE_DOCK_WIDTH, DOCK_HEIGHT);
    dock.show();
    AttachComponent(dock, QStringLiteral("light"));
    WaitForWorld(workspace);

    // A directional light has no range or cone, and its intensity reads in lux; a spot light shows both in candela.
    const auto find = [&dock](const char* key) {
        QWidget* fieldOrNull = dock.findChild<QWidget*>(QStringLiteral("worldField:light/") + QString::fromLatin1(key));
        REQUIRE(fieldOrNull != nullptr);
        return fieldOrNull;
    };
    QComboBox* kindOrNull = qobject_cast<QComboBox*>(find("kind"));
    REQUIRE(kindOrNull != nullptr);
    // A widget added to a shown layout appears once queued events run.
    REQUIRE(QTest::qWaitFor([kindOrNull, &dock]() { return kindOrNull->isVisibleTo(&dock) == true; },
                            SETTLE_TIMEOUT_MILLISECONDS) == true);
    kindOrNull->setCurrentIndex(kindOrNull->findData(QStringLiteral("directional")));
    CHECK(find("range")->isVisibleTo(&dock) == false);
    CHECK(find("innerAngle")->isVisibleTo(&dock) == false);
    CHECK(find("outerAngle")->isVisibleTo(&dock) == false);
    CHECK(GetFormLabelText(*find("intensity")) == QStringLiteral("Intensity (lx)"));
    kindOrNull->setCurrentIndex(kindOrNull->findData(QStringLiteral("spot")));
    CHECK(find("range")->isVisibleTo(&dock) == true);
    CHECK(find("outerAngle")->isVisibleTo(&dock) == true);
    CHECK(GetFormLabelText(*find("intensity")) == QStringLiteral("Intensity (cd)"));
    kindOrNull->setCurrentIndex(kindOrNull->findData(QStringLiteral("point")));
    CHECK(find("range")->isVisibleTo(&dock) == true);
    CHECK(find("outerAngle")->isVisibleTo(&dock) == false);

    // A float32 intensity shows its short text, keeps every digit in the tooltip, and an unrelated Apply leaves
    // the stored number exactly as it was.
    QLineEdit* intensityOrNull = qobject_cast<QLineEdit*>(find("intensity"));
    REQUIRE(intensityOrNull != nullptr);
    intensityOrNull->selectAll();
    QTest::keyClicks(intensityOrNull, QStringLiteral("43.46527099609375"));
    ApplyChanges(dock, workspace);
    const QJsonValue stored = GetDraftLight(workspace, floor).value(QStringLiteral("intensity"));
    REQUIRE(stored.isDouble() == true);
    intensityOrNull = qobject_cast<QLineEdit*>(find("intensity"));
    REQUIRE(intensityOrNull != nullptr);
    CHECK(intensityOrNull->text() == QStringLiteral("43.46527"));
    CHECK(intensityOrNull->toolTip().contains(FormatStoredNumber(stored.toDouble())) == true);
    QLineEdit* rangeOrNull = qobject_cast<QLineEdit*>(find("range"));
    REQUIRE(rangeOrNull != nullptr);
    rangeOrNull->selectAll();
    QTest::keyClicks(rangeOrNull, FormatInspectorNumber(EDITED_RANGE_METRES));
    ApplyChanges(dock, workspace);
    CHECK(GetDraftLight(workspace, floor).value(QStringLiteral("intensity")) == stored);
    CHECK(GetDraftLight(workspace, floor).value(QStringLiteral("range")).toDouble() == EDITED_RANGE_METRES);
    workspace.StopPreview();
}

TEST_CASE("Material presets share one Convert to menu that stays whole and compact at every dock width",
          "[editor][world][inspector][layout]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString projectPath = QDir(directory.path()).filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(projectPath) == true);
    const QString root = QFileInfo(projectPath).canonicalFilePath();
    // One painted wall on the plain metallic-roughness model, which offers all six presets.
    const QString source = directory.filePath(QStringLiteral("source/wall.luscene.json"));
    WriteFixtureFile(source, QByteArrayLiteral(R"({
        "format":"ludus.scene","version":1,"name":"Wall scene",
        "materials":[{"name":"Paint","model":"metallic_roughness","base_color":[0.8,0.8,0.8],"roughness":1}],
        "objects":[{"name":"White wall","material":"Paint",
                    "positions":[[2,0,0],[3,0,0],[2,1,0]],"polygons":[[0,1,2]]}]
    })"));
    const QString path = QDir(root).filePath(QStringLiteral("presets.world.json"));
    CreateImportedWorld(root, path, source);

    InstallEditorStyle();
    const QPalette original = QApplication::palette();
    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    QWidget dock;
    dock.setObjectName(QStringLiteral("propertiesDockStandIn"));
    QVBoxLayout* dockLayout = new QVBoxLayout(&dock);
    dockLayout->setContentsMargins(0, 0, 0, 0);
    QWidget* panelOrNull = workspace.TakePropertiesPanel(&dock);
    REQUIRE(panelOrNull != nullptr);
    dockLayout->addWidget(panelOrNull);
    ApplyWorkspaceStyle(&dock);
    REQUIRE(workspace.Open(path) == true);
    WaitForWorld(workspace);
    QString wall;
    for (const QJsonValue value : workspace.Document().Draft().value(QStringLiteral("entities")).toArray())
    {
        if (HasWorldSceneSlot(value.toObject()) == true && wall.isEmpty() == true)
        {
            wall = workspace.Document().GetEntityKey(value.toObject());
        }
    }
    REQUIRE(wall.isEmpty() == false);
    REQUIRE(workspace.SelectEntity(wall) == true);
    dock.resize(WIDE_DOCK_WIDTH, DOCK_HEIGHT);
    dock.show();
    const QScrollArea* scrollOrNull = dock.findChild<QScrollArea*>(QStringLiteral("worldInspectorScroll"));
    REQUIRE(scrollOrNull != nullptr);
    REQUIRE(scrollOrNull->widget() != nullptr);
    REQUIRE(QTest::qWaitFor(
                [&dock]() {
                    const QPushButton* presetsOrNull =
                        dock.findChild<QPushButton*>(QStringLiteral("worldMaterialPresets"));
                    return presetsOrNull != nullptr && presetsOrNull->isVisible() == true;
                },
                SETTLE_TIMEOUT_MILLISECONDS) == true);

    for (const bool isDark : {true, false})
    {
        QApplication::setPalette(MakeEditorPalette(original, isDark, false));
        GetEditorStyleOrNull()->Refresh();
        const QString themeName = isDark == true ? QStringLiteral("dark") : QStringLiteral("light");
        for (const int32 width : DOCK_WIDTHS)
        {
            INFO(themeName.toStdString() << " dock width " << width);
            WaitForDockWidth(dock, *panelOrNull, *scrollOrNull, width);
            CheckNothingClipped(*panelOrNull);
            if (qEnvironmentVariableIsSet("LUDUS_PROPERTIES_SCREENSHOT_DIRECTORY") == true)
            {
                const QDir shots(qEnvironmentVariable("LUDUS_PROPERTIES_SCREENSHOT_DIRECTORY"));
                // The panel keeps the row heights of its stacked narrow layout when it is widened again until the
                // next resize, so the capture is taken after one more step at the width.
                WaitForDockWidth(dock, *panelOrNull, *scrollOrNull, width + 1);
                WaitForDockWidth(dock, *panelOrNull, *scrollOrNull, width);
                REQUIRE(scrollOrNull->widget()->grab().save(
                            shots.filePath(QStringLiteral("material-%1-%2.png").arg(themeName).arg(width))) == true);
                const QPushButton* menuButtonOrNull =
                    dock.findChild<QPushButton*>(QStringLiteral("worldMaterialPresets"));
                if (menuButtonOrNull != nullptr && menuButtonOrNull->menu() != nullptr)
                {
                    // The menu as it opens, to read its words and current-model line.
                    REQUIRE(menuButtonOrNull->menu()->grab().save(
                                shots.filePath(QStringLiteral("menu-%1.png").arg(themeName))) == true);
                }
            }

            // One control carries every preset: no full-width preset button is left, and each preset is reachable
            // from the menu with its own id, words and a tooltip, enabled as the old button was.
            const QRegularExpression stackedButton(
                QStringLiteral("^world(Make|Assign)(Diffuse|Coated|HairCard|Skin|Eye)"));
            CHECK(dock.findChildren<QPushButton*>(stackedButton).isEmpty() == true);
            QPushButton* presetsOrNull = dock.findChild<QPushButton*>(QStringLiteral("worldMaterialPresets"));
            REQUIRE(presetsOrNull != nullptr);
            CHECK(dock.findChildren<QPushButton*>(QStringLiteral("worldMaterialPresets")).size() == 1);
            REQUIRE(presetsOrNull->menu() != nullptr);
            QMenu& menu = *presetsOrNull->menu();
            CHECK(menu.actions().size() == PRESET_MENU_HEADER_ACTION_COUNT + std::size(MATERIAL_PRESETS));
            // The menu names the slot's current model before the presets.
            REQUIRE(menu.actions().isEmpty() == false);
            CHECK(menu.actions().first()->isEnabled() == false);
            CHECK(menu.actions().first()->text().contains(QStringLiteral("Metallic-roughness")) == true);
            qsizetype menuPosition = PRESET_MENU_HEADER_ACTION_COUNT;
            for (const MaterialPresetExpectation& preset : MATERIAL_PRESETS)
            {
                INFO(preset.ObjectName);
                QAction* actionOrNull = dock.findChild<QAction*>(QString::fromUtf8(preset.ObjectName));
                REQUIRE(actionOrNull != nullptr);
                CHECK(actionOrNull->text() == QString::fromUtf8(preset.Text));
                CHECK(actionOrNull->toolTip().isEmpty() == false);
                CHECK(actionOrNull->isEnabled() == true);
                CHECK(menu.actions().value(menuPosition) == actionOrNull);
                ++menuPosition;
            }

            // The presets take one row: the control is a single button's height, where six stacked buttons took
            // six, and it sits inside the Material section at its natural width.
            InspectorSection* materialOrNull = dock.findChild<InspectorSection*>(QStringLiteral("worldMaterial"));
            REQUIRE(materialOrNull != nullptr);
            const QRect presetsRectangle = GetRectangleIn(*materialOrNull, *presetsOrNull);
            // Six buttons stacked, as the section had them, would need this much height; the control is a sixth.
            const int32 stackedHeight = presetsOrNull->sizeHint().height() * STACKED_PRESET_BUTTON_COUNT;
            CHECK(presetsRectangle.height() * STACKED_PRESET_BUTTON_COUNT <= stackedHeight);
            CHECK(presetsRectangle.height() <= presetsOrNull->sizeHint().height());
            CHECK(presetsRectangle.left() >= 0);
            CHECK(presetsRectangle.right() < materialOrNull->width());
            CHECK(presetsRectangle.bottom() < materialOrNull->height());
            // Nothing else follows the control but the section's own padding, where the stack took six buttons.
            const int32 naturalHeight = materialOrNull->hasHeightForWidth() == true
                                            ? materialOrNull->heightForWidth(materialOrNull->width())
                                            : materialOrNull->sizeHint().height();
            const int32 below = naturalHeight - presetsRectangle.bottom();
            CHECK(below < presetsRectangle.height() * TRAILING_ROW_COUNT);
            // The label and the button read whole.
            QStyleOptionButton option;
            option.initFrom(presetsOrNull);
            option.text = presetsOrNull->text();
            option.features = QStyleOptionButton::HasMenu;
            const QRect contents =
                presetsOrNull->style()->subElementRect(QStyle::SE_PushButtonContents, &option, presetsOrNull);
            CHECK(presetsOrNull->fontMetrics().horizontalAdvance(presetsOrNull->text()) <= contents.width());

            // "Show in Materials" sits beside the Material resource identifier, off the identifier's text.
            QAbstractButton* revealOrNull = dock.findChild<QAbstractButton*>(QStringLiteral("worldRevealMaterial"));
            REQUIRE(revealOrNull != nullptr);
            CHECK(revealOrNull->toolTip() == QStringLiteral("Show in Materials"));
            CHECK(revealOrNull->accessibleName() == QStringLiteral("Show in Materials"));
            const QWidget* identifierOrNull =
                revealOrNull->parentWidget()->findChild<QWidget*>(QStringLiteral("inspectorIdentifier"));
            REQUIRE(identifierOrNull != nullptr);
            CHECK(GetRectangleIn(*panelOrNull, *identifierOrNull)
                      .intersects(GetRectangleIn(*panelOrNull, *revealOrNull)) == false);
            CHECK(revealOrNull->height() <= revealOrNull->sizeHint().height());
        }
    }
    QApplication::setPalette(original);
    GetEditorStyleOrNull()->Refresh();
    workspace.StopPreview();
}

TEST_CASE("Properties sections share one label column and stack together when the dock is narrow",
          "[editor][world][inspector][layout]")
{
    QWidget root;
    QVBoxLayout* rootLayout = new QVBoxLayout(&root);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    // A dock can be narrower than its content asks for; the column must cope rather than the window grow.
    rootLayout->setSizeConstraint(QLayout::SetNoConstraint);
    InspectorLabelColumn* column = new InspectorLabelColumn(root);
    InspectorSection* transform = new InspectorSection(QStringLiteral("Transform"), QString(), &root);
    QFormLayout* transformRows = new QFormLayout(&transform->GetFields());
    ConfigureInspectorForm(*transformRows);
    QLineEdit* x = new QLineEdit(QStringLiteral("0.25"), &transform->GetFields());
    InspectorLabel& xLabel = AddInspectorRow(*transformRows, QStringLiteral("X"), *x);
    InspectorSection* light = new InspectorSection(QStringLiteral("Light"), QString(), &root);
    QFormLayout* lightRows = new QFormLayout(&light->GetFields());
    ConfigureInspectorForm(*lightRows);
    QLineEdit* angle = new QLineEdit(QStringLiteral("25"), &light->GetFields());
    InspectorLabel& angleLabel =
        AddInspectorRow(*lightRows, QStringLiteral("Outer half angle of the spot cone in degrees"), *angle);
    QCheckBox* enabled = new QCheckBox(&light->GetFields());
    InspectorLabel& enabledLabel = AddInspectorRow(*lightRows, QStringLiteral("Enabled"), *enabled);
    rootLayout->addWidget(transform);
    rootLayout->addWidget(light);
    rootLayout->addStretch();
    root.resize(WIDE_DOCK_WIDTH, DOCK_HEIGHT);
    root.show();
    column->Update();
    QTest::qWait(0);

    // One column: a short label in one section and a long one in another start and end at the same place.
    CHECK(column->IsStacked() == false);
    CHECK(xLabel.width() == column->GetLabelWidth());
    CHECK(angleLabel.width() == column->GetLabelWidth());
    CHECK(xLabel.mapTo(&root, QPoint(0, 0)).x() == angleLabel.mapTo(&root, QPoint(0, 0)).x());
    CHECK(x->mapTo(&root, QPoint(0, 0)).x() == angle->mapTo(&root, QPoint(0, 0)).x());
    // The long label shortens at its end and keeps the whole text in its tooltip.
    CHECK(angleLabel.IsElided() == true);
    CHECK(angleLabel.toolTip() == angleLabel.text());
    // The check box sits in the field column on its label's row, and clicking the label toggles it.
    CHECK(enabledLabel.isVisible() == true);
    CHECK(enabled->text().isEmpty() == true);
    CHECK(enabled->mapTo(&root, QPoint(0, 0)).x() == angle->mapTo(&root, QPoint(0, 0)).x());
    QTest::mouseClick(&enabledLabel, Qt::LeftButton);
    CHECK(enabled->isChecked() == true);

    // Too narrow for a number beside the column: every section puts its labels above its fields at once.
    root.resize(column->GetLabelWidth(), DOCK_HEIGHT);
    column->Update();
    QTest::qWait(0);
    CHECK(column->IsStacked() == true);
    CHECK(transformRows->rowWrapPolicy() == QFormLayout::WrapAllRows);
    CHECK(lightRows->rowWrapPolicy() == QFormLayout::WrapAllRows);
    // A check box never sits alone under its label: it carries the label beside the box instead.
    CHECK(enabledLabel.isHidden() == true);
    CHECK(enabled->text() == QStringLiteral("Enabled"));

    root.resize(WIDE_DOCK_WIDTH, DOCK_HEIGHT);
    column->Update();
    CHECK(column->IsStacked() == false);
    CHECK(enabledLabel.isHidden() == false);
    CHECK(enabled->text().isEmpty() == true);
}

TEST_CASE("A Properties section folds away, keeps that state and offers its actions in one menu",
          "[editor][world][inspector][layout]")
{
    const QString key = QStringLiteral("r9-layout-test-section");
    QSettings().remove(QStringLiteral("inspector/collapsedSections/") + key);
    {
        InspectorSection section(QStringLiteral("Light"), key, nullptr);
        section.SetIcon(EditorIcon::Lighting);
        section.SetHelp(QStringLiteral("Authored photometric light. Point and spot lights use candela; directional "
                                       "lights use lux at the surface they face."));
        QAction& remove = section.AddMenuAction(QStringLiteral("Remove Component"), QStringLiteral("removeIt"));
        QFormLayout* rows = new QFormLayout(&section.GetFields());
        rows->addRow(QStringLiteral("Range"), new QLineEdit(QStringLiteral("10"), &section.GetFields()));
        // Start wide enough for the whole help, then narrow it: "More" appears from a resize, inside a layout pass.
        section.resize(WIDE_SECTION_WIDTH, DOCK_HEIGHT);
        section.show();
        QTest::qWait(0);
        section.resize(NARROW_DOCK_WIDTH, DOCK_HEIGHT);
        QTest::qWait(0);
        CHECK(section.findChild<QAction*>(QStringLiteral("removeIt")) == &remove);
        const QWidget* menuOrNull = section.findChild<QWidget*>(QStringLiteral("inspectorSectionMenu"));
        REQUIRE(menuOrNull != nullptr);
        CHECK(menuOrNull->isVisible() == true);
        // The help is one caption line; "More" shows all of it.
        const InspectorLabel* helpOrNull = section.findChild<InspectorLabel*>(QStringLiteral("inspectorSectionHelp"));
        REQUIRE(helpOrNull != nullptr);
        CHECK(helpOrNull->IsElided() == true);
        QAbstractButton* moreOrNull = section.findChild<QAbstractButton*>(QStringLiteral("inspectorSectionMore"));
        REQUIRE(moreOrNull != nullptr);
        CHECK(moreOrNull->isVisible() == true);
        // The help row lays "More" out in full rather than leaving it zero pixels wide at the row's end.
        CHECK(QTest::qWaitFor([moreOrNull]() { return moreOrNull->width() >= moreOrNull->minimumSizeHint().width(); },
                              SETTLE_TIMEOUT_MILLISECONDS) == true);
        CHECK(moreOrNull->geometry().right() <= moreOrNull->parentWidget()->width() - 1);
        moreOrNull->click();
        QTest::qWait(0);
        CHECK(section.IsHelpExpanded() == true);
        CHECK(helpOrNull->wordWrap() == true);
        // Folding hides the fields and is remembered for the next section with the same key.
        QAbstractButton* toggleOrNull = section.findChild<QAbstractButton*>(QStringLiteral("inspectorSectionToggle"));
        REQUIRE(toggleOrNull != nullptr);
        toggleOrNull->click();
        CHECK(section.IsCollapsed() == true);
        CHECK(section.GetFields().isVisible() == false);
    }
    {
        InspectorSection again(QStringLiteral("Light"), key, nullptr);
        CHECK(again.IsCollapsed() == true);
        again.SetCollapsed(false);
    }
    CHECK(QSettings().contains(QStringLiteral("inspector/collapsedSections/") + key) == false);
}

TEST_CASE("A Properties help line is cut after a whole word and More opens it in place",
          "[editor][world][inspector][layout]")
{
    const QString help =
        QStringLiteral("Opaque flat screen with a centred slit, generated from these sizes. It lies in the "
                       "entity's local XY plane with its front face toward +Z.");
    InspectorSection section(QStringLiteral("Aperture"), QString(), nullptr);
    section.SetHelp(help);
    section.resize(WIDE_SECTION_WIDTH, DOCK_HEIGHT);
    section.show();
    QTest::qWait(0);
    const InspectorLabel* helpOrNull = section.findChild<InspectorLabel*>(QStringLiteral("inspectorSectionHelp"));
    REQUIRE(helpOrNull != nullptr);
    CHECK(helpOrNull->GetShouldElideAtWordBoundary() == true);
    // At every width the shown text is the whole help or ends its last word before the ellipsis, never inside one.
    const QString ellipsis = QStringLiteral("\u2026");
    for (int32 width = MINIMUM_HELP_WIDTH; width < MAXIMUM_HELP_WIDTH; width += HELP_WIDTH_STEP)
    {
        section.resize(width, DOCK_HEIGHT);
        QTest::qWait(0);
        const QString shown = helpOrNull->GetShownText();
        INFO(width);
        INFO(shown.toStdString());
        if (shown == help)
        {
            continue;
        }
        REQUIRE(shown.endsWith(ellipsis) == true);
        const QString kept = shown.chopped(ellipsis.size());
        REQUIRE(help.startsWith(kept) == true);
        // What follows the cut is a space, or the comma or full stop the cut dropped with it.
        CHECK(help.at(kept.size()).isLetterOrNumber() == false);
        CHECK(kept.endsWith(QLatin1Char(' ')) == false);
    }
    // More opens the whole help where it is: it wraps, shows every word and the section grows to hold it.
    section.resize(NARROW_DOCK_WIDTH, DOCK_HEIGHT);
    QTest::qWait(0);
    REQUIRE(helpOrNull->IsElided() == true);
    const int32 closedHeight = section.sizeHint().height();
    QAbstractButton* moreOrNull = section.findChild<QAbstractButton*>(QStringLiteral("inspectorSectionMore"));
    REQUIRE(moreOrNull != nullptr);
    moreOrNull->click();
    QTest::qWait(0);
    CHECK(helpOrNull->wordWrap() == true);
    CHECK(helpOrNull->IsElided() == false);
    CHECK(helpOrNull->text() == help);
    CHECK(section.sizeHint().height() > closedHeight);
    CHECK(moreOrNull->text() == QStringLiteral("Less"));
}

// A name or an identifier is not prose: it keeps the cut that shows the most of it.
TEST_CASE("An inspector label cuts names by character unless asked to cut at words", "[editor][inspector][layout]")
{
    InspectorLabel label(QStringLiteral("emitter_field_diffusion_longname"), nullptr);
    label.resize(NARROW_DOCK_WIDTH / 2, label.sizeHint().height());
    CHECK(label.GetShouldElideAtWordBoundary() == false);
    CHECK(label.IsElided() == true);
    const QString characterCut = label.GetShownText();
    label.SetShouldElideAtWordBoundary(true);
    // One word wider than the room still shows what fits of it.
    CHECK(label.GetShownText() == characterCut);
}

namespace
{
/// The Position, Rotation and Scale fields of one Transform, by their World field keys.
struct TransformFieldKeys final
{
    const char* Name;
    QStringList Position;
    QStringList Rotation;
    QStringList Scale;
};

/// Types text into the field with key, as a person does.
void TypeInto(QWidget& inoutDock, const QString& key, const QString& text)
{
    QLineEdit* fieldOrNull = inoutDock.findChild<QLineEdit*>(QStringLiteral("worldField:") + key);
    INFO(key.toStdString());
    REQUIRE(fieldOrNull != nullptr);
    fieldOrNull->selectAll();
    QTest::keyClicks(fieldOrNull, text);
}

/// Each of the Transform's vectors is one row of the shared transform grid, X, Y and Z side by side on one line.
void CheckCompactTransform(QWidget& inoutDock, const TransformFieldKeys& keys)
{
    INFO(keys.Name);
    for (const QStringList& vector : {keys.Position, keys.Rotation, keys.Scale})
    {
        QVector<const QLineEdit*> fields;
        for (const QString& key : vector)
        {
            INFO(key.toStdString());
            const QLineEdit* fieldOrNull = inoutDock.findChild<QLineEdit*>(QStringLiteral("worldField:") + key);
            REQUIRE(fieldOrNull != nullptr);
            REQUIRE(fieldOrNull->parentWidget() != nullptr);
            // Position, Rotation and Scale are rows of one transform grid, which keeps X, Y and Z on one line here.
            const TransformGrid* gridOrNull =
                qobject_cast<const TransformGrid*>(fieldOrNull->parentWidget()->parentWidget());
            REQUIRE(gridOrNull != nullptr);
            CHECK(gridOrNull->GetArrangement() != TransformGridArrangement::Stacked);
            // The whole shown number fits its field.
            CHECK(fieldOrNull->width() >= ComputeLineEditWidth(*fieldOrNull, fieldOrNull->text()));
            fields.append(fieldOrNull);
        }
        REQUIRE(fields.size() == 3);
        CHECK(GetRectangleIn(inoutDock, *fields[0]).top() == GetRectangleIn(inoutDock, *fields[1]).top());
        CHECK(GetRectangleIn(inoutDock, *fields[1]).top() == GetRectangleIn(inoutDock, *fields[2]).top());
    }
}
} // namespace

TEST_CASE("Every entity kind's Transform uses the same compact vector rows", "[editor][world][inspector][layout]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString projectPath = QDir(directory.path()).filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(projectPath) == true);
    const QString root = QFileInfo(projectPath).canonicalFilePath();
    const QString source = directory.filePath(QStringLiteral("source/textured.pbrt"));
    WriteTexturedSource(source);
    const QString path = QDir(root).filePath(QStringLiteral("kinds.world.json"));
    CreateImportedWorld(root, path, source);

    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    QWidget dock;
    QVBoxLayout* dockLayout = new QVBoxLayout(&dock);
    dockLayout->setContentsMargins(0, 0, 0, 0);
    QWidget* panelOrNull = workspace.TakePropertiesPanel(&dock);
    REQUIRE(panelOrNull != nullptr);
    dockLayout->addWidget(panelOrNull);
    ApplyWorkspaceStyle(&dock);
    REQUIRE(workspace.Open(path) == true);
    WaitForWorld(workspace);
    const QScrollArea* scrollOrNull = dock.findChild<QScrollArea*>(QStringLiteral("worldInspectorScroll"));
    REQUIRE(scrollOrNull != nullptr);
    // The Mac capture's narrow width is the content's: its scroll bar floats over the content. A bar that the style
    // lays beside the content stays shown and widens the dock by its room.
    const int32 barRoom = scrollOrNull->verticalScrollBarPolicy() == Qt::ScrollBarAlwaysOn
                              ? scrollOrNull->verticalScrollBar()->sizeHint().width()
                              : 0;
    dock.resize(NARROW_DOCK_WIDTH + barRoom, DOCK_HEIGHT);
    dock.show();

    // Long stored numbers, as the Mac capture's Sun showed them (1.8778648, -100.82808).
    const QStringList longValues{QStringLiteral("1.8778648"), QStringLiteral("18.757229"), QStringLiteral("2.4809227")};
    const QStringList longAngles{QStringLiteral("-55.906113"), QStringLiteral("-100.82808"), QStringLiteral("0.5")};
    const TransformFieldKeys sceneKeys{
        "scene instance",
        {QStringLiteral("scene/position0"), QStringLiteral("scene/position1"), QStringLiteral("scene/position2")},
        {QStringLiteral("scene/rotation0"), QStringLiteral("scene/rotation1"), QStringLiteral("scene/rotation2")},
        {QStringLiteral("scene/scale0"), QStringLiteral("scene/scale1"), QStringLiteral("scene/scale2")}};
    const TransformFieldKeys componentKeys{
        "transform component",
        {QStringLiteral("transform/x"), QStringLiteral("transform/y"), QStringLiteral("transform/z")},
        {QStringLiteral("transform/rx"), QStringLiteral("transform/ry"), QStringLiteral("transform/rz")},
        {QStringLiteral("transform/sx"), QStringLiteral("transform/sy"), QStringLiteral("transform/sz")}};
    const auto enterLongValues = [&dock, &workspace, &longValues, &longAngles](const TransformFieldKeys& keys) {
        for (qsizetype axis = 0; axis < longValues.size(); ++axis)
        {
            TypeInto(dock, keys.Position[axis], longValues[axis]);
            TypeInto(dock, keys.Rotation[axis], longAngles[axis]);
        }
        ApplyChanges(dock, workspace);
    };

    // An imported scene instance.
    QString floor;
    for (const QJsonValue value : workspace.Document().Draft().value(QStringLiteral("entities")).toArray())
    {
        if (HasWorldSceneSlot(value.toObject()) == true && floor.isEmpty() == true)
        {
            floor = workspace.Document().GetEntityKey(value.toObject());
        }
    }
    REQUIRE(floor.isEmpty() == false);
    REQUIRE(workspace.SelectEntity(floor) == true);
    enterLongValues(sceneKeys);
    REQUIRE(workspace.SelectEntity(floor) == true);
    QTest::qWait(0);
    CheckCompactTransform(dock, sceneKeys);
    const QString captures = qEnvironmentVariable("LUDUS_PROPERTIES_SCREENSHOT_DIRECTORY");
    if (captures.isEmpty() == false)
    {
        REQUIRE(scrollOrNull->widget()->grab().save(QDir(captures).filePath(QStringLiteral("transform-scene.png"))));
    }

    // Lights, a player, a probe volume and plain geometry share the same row, with the same number formatting.
    for (const char* preset : {"worldCreateSun",
                               "worldCreatePointLight",
                               "worldCreateSpotLight",
                               "worldCreateFirstPersonPlayer",
                               "worldCreateGIProbeVolume",
                               "worldCreateCube"})
    {
        INFO(preset);
        QAction* createOrNull = workspace.findChild<QAction*>(QString::fromLatin1(preset));
        REQUIRE(createOrNull != nullptr);
        REQUIRE(QTest::qWaitFor([&workspace]() { return workspace.CanSave() == true; }, SETTLE_TIMEOUT_MILLISECONDS));
        createOrNull->trigger();
        WaitForWorld(workspace);
        const QJsonArray entities = workspace.Document().Draft().value(QStringLiteral("entities")).toArray();
        const QString entity = workspace.Document().GetEntityKey(entities.last().toObject());
        REQUIRE(workspace.SelectEntity(entity) == true);
        if (dock.findChild<QLineEdit*>(QStringLiteral("worldField:transform/x")) == nullptr)
        {
            continue;
        }
        enterLongValues(componentKeys);
        REQUIRE(workspace.SelectEntity(entity) == true);
        QTest::qWait(0);
        CheckCompactTransform(dock, componentKeys);
        if (QString::fromLatin1(preset) == QStringLiteral("worldCreateSun"))
        {
            // Short numbers on screen, every stored digit in the tooltip and in the World: an unrelated Apply leaves
            // the stored position exactly as it was.
            const auto getStoredX = [&workspace, &entity]() {
                return workspace.Document()
                    .Entity(entity)
                    .value(QStringLiteral("components"))
                    .toObject()
                    .value(QStringLiteral("transform"))
                    .toObject()
                    .value(QStringLiteral("x"));
            };
            const QLineEdit* xOrNull = dock.findChild<QLineEdit*>(QStringLiteral("worldField:transform/x"));
            REQUIRE(xOrNull != nullptr);
            CHECK(xOrNull->text() == QStringLiteral("1.878"));
            CHECK(xOrNull->toolTip().contains(QStringLiteral("Stored value: 1.8778648")) == true);
            const QJsonValue stored = getStoredX();
            REQUIRE(stored.isDouble() == true);
            TypeInto(dock, QStringLiteral("transform/sz"), QStringLiteral("2"));
            ApplyChanges(dock, workspace);
            CHECK(getStoredX() == stored);
        }
        if (captures.isEmpty() == false)
        {
            REQUIRE(scrollOrNull->widget()->grab().save(
                QDir(captures).filePath(QStringLiteral("transform-%1.png").arg(QString::fromLatin1(preset)))));
        }
    }
    workspace.StopPreview();
}

TEST_CASE("Properties binds a Flashlight to the player, prop and spotlight",
          "[editor][world][flashlight][world-switch]")
{
    using namespace Qt::StringLiterals;
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    const QString root = QFileInfo(temporary.path()).canonicalFilePath();
    workspace.SetProject(root, 1);
    const QString path = QDir(root).filePath("gallery.world.json"_L1);
    REQUIRE(workspace.Create(path) == true);
    const auto create = [&](const QString& action) {
        QAction* createOrNull = workspace.findChild<QAction*>(action);
        REQUIRE(createOrNull != nullptr);
        createOrNull->trigger();
        WaitForWorld(workspace);
        return workspace.GetSelectedEntity();
    };
    const QString prop = create("worldCreateCube"_L1);
    const QString light = create("worldCreateSpotLight"_L1);
    TypeInto(workspace, "light/intensity"_L1, "80"_L1);
    TypeInto(workspace, "light/range"_L1, "9"_L1);
    TypeInto(workspace, "light/innerAngle"_L1, "12"_L1);
    TypeInto(workspace, "light/outerAngle"_L1, "19"_L1);
    ApplyChanges(workspace, workspace);
    const QString player = create("worldCreateFirstPersonPlayer"_L1);
    AttachComponent(workspace, "flashlight"_L1);
    const auto choose = [&](const QString& field, const QString& value) {
        QComboBox* choiceOrNull = workspace.findChild<QComboBox*>("worldField:flashlight/"_L1 + field);
        REQUIRE(choiceOrNull != nullptr);
        const int32 index = choiceOrNull->findData(value);
        REQUIRE(index >= 0);
        choiceOrNull->setCurrentIndex(index);
    };
    choose("player"_L1, player);
    choose("pickup"_L1, prop);
    choose("light"_L1, light);
    choose("attachment"_L1, "Right shoulder"_L1);
    choose("action"_L1, "Lantern (L)"_L1);
    TypeInto(workspace, "flashlight/offsetX"_L1, "0.15"_L1);
    QCheckBox* startOrNull = workspace.findChild<QCheckBox*>(QStringLiteral("worldField:flashlight/startsOn"));
    REQUIRE(startOrNull != nullptr);
    startOrNull->click();
    ApplyChanges(workspace, workspace);
    REQUIRE(workspace.Save() == true);
    WaitForWorld(workspace);
    REQUIRE(workspace.Open(path) == true);
    const QJsonObject rule =
        workspace.Document().Entity(player).value("components"_L1).toObject().value("flashlight"_L1).toObject();
    CHECK(rule.value("player"_L1).toString() == player);
    CHECK(rule.value("pickup"_L1).toString() == prop);
    CHECK(rule.value("light"_L1).toString() == light);
    CHECK(rule.value("action"_L1).toString() == "Lantern (L)"_L1);
    CHECK(rule.value("attachment"_L1).toString() == "Right shoulder"_L1);
    // The numeric inspector commits the same binary32 value that Play mounts.
    CHECK(rule.value("offsetX"_L1).toDouble() == static_cast<float64>(0.15F));
    CHECK(rule.value("startsOn"_L1).toBool() == true);
    const QJsonObject beam =
        workspace.Document().Entity(light).value("components"_L1).toObject().value("light"_L1).toObject();
    CHECK(beam.value("intensity"_L1).toDouble() == 80);
    CHECK(beam.value("range"_L1).toDouble() == 9);
    CHECK(beam.value("innerAngle"_L1).toDouble() == 12);
    CHECK(beam.value("outerAngle"_L1).toDouble() == 19);
    WaitForWorld(workspace);
    REQUIRE(workspace.SelectEntity(prop) == true);
    workspace.RevealFlashlightField(player, "light"_L1);
    CHECK(workspace.GetSelectedEntity() == player);
    CHECK(workspace.findChild<QComboBox*>(QStringLiteral("worldField:flashlight/light")) != nullptr);
    workspace.StopPreview();
}

TEST_CASE("Properties authors a Fluid Surface and saves its settings", "[editor][world][fluid-surface]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    const QString root = QFileInfo(temporary.path()).canonicalFilePath();
    workspace.SetProject(root, 1);
    const QString path = QDir(root).filePath(QStringLiteral("pool.world.json"));
    REQUIRE(workspace.Create(path) == true);
    QAction* planeOrNull = workspace.findChild<QAction*>(QStringLiteral("worldCreatePlane"));
    REQUIRE(planeOrNull != nullptr);
    planeOrNull->trigger();
    const QString pool = workspace.GetSelectedEntity();
    REQUIRE(pool.isEmpty() == false);
    const QString component = QStringLiteral("fluidSurface");
    AttachComponent(workspace, component);
    TypeInto(workspace, QStringLiteral("fluidSurface/restingDepth"), QStringLiteral("0.75"));
    QCheckBox* waterOrNull = workspace.findChild<QCheckBox*>(QStringLiteral("worldField:fluidSurface/proceduralWater"));
    REQUIRE(waterOrNull != nullptr);
    CHECK(waterOrNull->isChecked() == false);
    waterOrNull->click();
    ApplyChanges(workspace, workspace);
    WaitForWorld(workspace);
    REQUIRE(workspace.Save() == true);
    WaitForWorld(workspace);
    REQUIRE(workspace.Open(path) == true);
    const QJsonObject settings =
        workspace.Document().Entity(pool).value(QStringLiteral("components")).toObject().value(component).toObject();
    CHECK(settings.value(QStringLiteral("restingDepth")).toDouble() == 0.75);
    CHECK(settings.value(QStringLiteral("initialRipple")).toDouble() == 0.03);
    CHECK(settings.value(QStringLiteral("proceduralWater")).toBool() == true);
    workspace.StopPreview();
}

namespace
{
/// Tall enough that no entity's Properties needs to scroll.
constexpr int32 TALL_DOCK_HEIGHT = 1500;
/// Short enough that a light's Properties needs to scroll near the width where the vector rows switch between one row
/// and stacked axes. A platform with taller rows may scroll every entity's Properties here; the tall height still
/// supplies samples that do not scroll.
constexpr int32 SHORT_DOCK_HEIGHT = 900;
constexpr int32 SWEEP_FIRST_WIDTH = WORLD_PROPERTIES_MINIMUM_WIDTH;
constexpr int32 SWEEP_LAST_WIDTH = 420;
/// Dock widths between samples. Each sample selects an entity and waits for layout, so every width would cost minutes
/// under ASan; a band of inconsistent widths as narrow as the scroll bar still contains several samples. Under
/// MSVC ASan step 3 took 149 s on a hosted runner (batch 52436951882); step 8 still puts two in a 17 pixel bar.
#if defined(LUDUS_BUILD_SANITIZED)
constexpr int32 SWEEP_STEP_WIDTH = 8;
#else
constexpr int32 SWEEP_STEP_WIDTH = 3;
#endif
constexpr int32 TRANSFORM_VECTOR_COUNT = 3;
/// Time for the dock to lay out again after a resize or a change of entity, in milliseconds.
constexpr int32 LAYOUT_SETTLE_MILLISECONDS = 30;

/// The grid that holds the World field with key, or null when it is not in one.
const TransformGrid* FindTransformGrid(const QWidget& dock, const QString& key)
{
    const QLineEdit* fieldOrNull = dock.findChild<QLineEdit*>(QStringLiteral("worldField:") + key);
    if (fieldOrNull == nullptr || fieldOrNull->parentWidget() == nullptr)
    {
        return nullptr;
    }
    return qobject_cast<const TransformGrid*>(fieldOrNull->parentWidget()->parentWidget());
}

/// The World field keys under dock, for failure messages.
QStringList GetWorldFieldKeys(const QWidget& dock)
{
    QStringList keys;
    for (const QLineEdit* field : dock.findChildren<QLineEdit*>())
    {
        if (field->objectName().startsWith(QStringLiteral("worldField:")) == true)
        {
            keys.append(field->objectName().mid(QStringLiteral("worldField:").size()));
        }
    }
    return keys;
}

/// Whether each of the selected entity's Transform vectors (Position, Rotation, Scale) stacks its axes, read from
/// the axes' positions: stacked when the second axis sits below the first.
QVector<bool> GetTransformStacking(const QWidget& dock)
{
    QVector<bool> stacked;
    const auto isBelow = [&dock](const QString& first, const QString& second, bool& outStacked) {
        const QLineEdit* firstOrNull = dock.findChild<QLineEdit*>(QStringLiteral("worldField:") + first);
        const QLineEdit* secondOrNull = dock.findChild<QLineEdit*>(QStringLiteral("worldField:") + second);
        if (firstOrNull == nullptr || secondOrNull == nullptr)
        {
            return false;
        }
        outStacked = secondOrNull->mapTo(&dock, QPoint(0, 0)).y() > firstOrNull->mapTo(&dock, QPoint(0, 0)).y();
        return true;
    };
    for (const QString& vector : {QStringLiteral(""), QStringLiteral("r"), QStringLiteral("s")})
    {
        bool isStacked = false;
        if (isBelow(QStringLiteral("transform/") + vector + QStringLiteral("x"),
                    QStringLiteral("transform/") + vector + QStringLiteral("y"),
                    isStacked) == true)
        {
            stacked.append(isStacked);
        }
    }
    if (stacked.isEmpty() == false)
    {
        return stacked;
    }
    for (const QString& vector : {QStringLiteral("position"), QStringLiteral("rotation"), QStringLiteral("scale")})
    {
        bool isStacked = false;
        if (isBelow(QStringLiteral("scene/") + vector + QStringLiteral("0"),
                    QStringLiteral("scene/") + vector + QStringLiteral("1"),
                    isStacked) == true)
        {
            stacked.append(isStacked);
        }
    }
    return stacked;
}
} // namespace

TEST_CASE("Transform vector rows keep one layout at a dock width whether or not Properties needs to scroll",
          "[editor][world][inspector][layout]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString projectPath = QDir(directory.path()).filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(projectPath) == true);
    const QString root = QFileInfo(projectPath).canonicalFilePath();
    const QString source = directory.filePath(QStringLiteral("source/textured.pbrt"));
    WriteTexturedSource(source);
    const QString path = QDir(root).filePath(QStringLiteral("stable.world.json"));
    CreateImportedWorld(root, path, source);

    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    QWidget dock;
    QVBoxLayout* dockLayout = new QVBoxLayout(&dock);
    dockLayout->setContentsMargins(0, 0, 0, 0);
    QWidget* panelOrNull = workspace.TakePropertiesPanel(&dock);
    REQUIRE(panelOrNull != nullptr);
    dockLayout->addWidget(panelOrNull);
    ApplyWorkspaceStyle(&dock);
    REQUIRE(workspace.Open(path) == true);
    WaitForWorld(workspace);
    dock.resize(MEDIUM_DOCK_WIDTH, TALL_DOCK_HEIGHT);
    dock.show();
    // A sun and a point light show more sections than a cube, so their Properties scroll where the cube's does not.
    for (const char* preset : {"worldCreateSun", "worldCreatePointLight", "worldCreateCube"})
    {
        QAction* createOrNull = workspace.findChild<QAction*>(QString::fromLatin1(preset));
        REQUIRE(createOrNull != nullptr);
        REQUIRE(QTest::qWaitFor([&workspace]() { return workspace.CanSave() == true; }, SETTLE_TIMEOUT_MILLISECONDS) ==
                true);
        createOrNull->trigger();
        WaitForWorld(workspace);
    }
    const QScrollArea* scrollOrNull = dock.findChild<QScrollArea*>(QStringLiteral("worldInspectorScroll"));
    REQUIRE(scrollOrNull != nullptr);
    const QScrollBar* bar = scrollOrNull->verticalScrollBar();
    // A bar beside the content stays shown, so the content's width does not depend on its height.
    const bool isBarTransient = bar->style()->styleHint(QStyle::SH_ScrollBar_Transient, nullptr, bar) != 0;
    CHECK(scrollOrNull->verticalScrollBarPolicy() ==
          (isBarTransient == true ? Qt::ScrollBarAsNeeded : Qt::ScrollBarAlwaysOn));
    QStringList entities;
    for (const QJsonValue value : workspace.Document().Draft().value(QStringLiteral("entities")).toArray())
    {
        entities.append(workspace.Document().GetEntityKey(value.toObject()));
    }
    REQUIRE(entities.size() >= 4);

    struct Sample
    {
        QVector<bool> Stacked;
        TransformGridArrangement Arrangement = TransformGridArrangement::Columns;
        bool IsScrollable = false;
        bool HasScrollBar = false;
    };
    const auto sample = [&](const QString& entity, int32 width, int32 height) {
        REQUIRE(workspace.SelectEntity(entity) == true);
        dock.resize(width, height);
        QTest::qWait(LAYOUT_SETTLE_MILLISECONDS);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        QTest::qWait(LAYOUT_SETTLE_MILLISECONDS);
        Sample result;
        result.Stacked = GetTransformStacking(dock);
        result.IsScrollable = bar->maximum() > 0;
        result.HasScrollBar = bar->isVisible();
        // An imported mesh's Renderable holds its transform as scene/position, rotation and scale.
        const TransformGrid* gridOrNull = FindTransformGrid(dock, QStringLiteral("transform/x")) != nullptr
                                              ? FindTransformGrid(dock, QStringLiteral("transform/x"))
                                              : FindTransformGrid(dock, QStringLiteral("scene/position0"));
        INFO("Entity " << entity.toStdString() << " fields "
                       << QStringList(GetWorldFieldKeys(dock)).join(QStringLiteral(", ")).toStdString());
        REQUIRE(gridOrNull != nullptr);
        result.Arrangement = gridOrNull->GetArrangement();
        REQUIRE(result.Stacked.size() == TRANSFORM_VECTOR_COUNT);
        if (isBarTransient == false)
        {
            CHECK(result.HasScrollBar == true);
        }
        // The three vectors of one Transform always agree.
        CHECK(result.Stacked[1] == result.Stacked[0]);
        CHECK(result.Stacked[2] == result.Stacked[0]);
        return result;
    };

    bool hasScrollingDiffered = false;
    QSet<int32> arrangements;
    for (int32 width = SWEEP_FIRST_WIDTH; width <= SWEEP_LAST_WIDTH; width += SWEEP_STEP_WIDTH)
    {
        INFO("Dock width " << width);
        // Every entity, at both heights, shows the same arrangement: it follows the dock's width, never whether
        // Properties needs to scroll.
        std::optional<TransformGridArrangement> expected;
        QString expectedSample;
        bool isAnyScrollable = false;
        bool isAnyUnscrollable = false;
        for (const int32 height : {TALL_DOCK_HEIGHT, SHORT_DOCK_HEIGHT})
        {
            for (const QString& entity : entities)
            {
                const Sample current = sample(entity, width, height);
                const QString description = QStringLiteral("height %1 entity %2 scrollable %3 scroll bar %4")
                                                .arg(height)
                                                .arg(entity)
                                                .arg(current.IsScrollable == true ? 1 : 0)
                                                .arg(current.HasScrollBar == true ? 1 : 0);
                if (expected.has_value() == false)
                {
                    expected = current.Arrangement;
                    expectedSample = description;
                }
                INFO("Sample " << description.toStdString() << ", first sample " << expectedSample.toStdString());
                CHECK(current.Arrangement == expected.value());
                CHECK(current.Stacked[0] == (current.Arrangement == TransformGridArrangement::Stacked));
                isAnyScrollable = isAnyScrollable || current.IsScrollable == true;
                isAnyUnscrollable = isAnyUnscrollable || current.IsScrollable == false;
            }
        }
        REQUIRE(expected.has_value() == true);
        arrangements.insert(static_cast<int32>(expected.value()));
        hasScrollingDiffered = hasScrollingDiffered || (isAnyScrollable == true && isAnyUnscrollable == true);
    }
    // The sweep crosses at least one change of arrangement (titles beside the fields, above them, or every field
    // stacked) and a width where Properties scrolls for one sample and not another.
    CHECK(arrangements.size() >= 2);
    CHECK(hasScrollingDiffered == true);
    workspace.StopPreview();
}

namespace
{
/// A transform grid with Position, Rotation and Scale rows under a Name row, in one section of a root that shares
/// one label column, as the Properties dock does.
struct GridFixture final
{
    QWidget Root;
    InspectorLabelColumn* ColumnOrNull = nullptr;
    QLineEdit* NameOrNull = nullptr;
    InspectorLabel* NameLabelOrNull = nullptr;
    TransformGrid* GridOrNull = nullptr;
    QVector<QLineEdit*> Fields;
    int32 EditCount = 0;
};

/// Grid widths swept from wide to narrow, in logical pixels.
constexpr int32 GRID_SWEEP_NARROWEST = 120;
constexpr int32 GRID_SWEEP_WIDEST = WIDE_DOCK_WIDTH;
/// A typed rotation that Reset returns to zero.
constexpr const char* TYPED_ROTATION = "45";

void MakeGridFixture(GridFixture& outFixture)
{
    QVBoxLayout* rootLayout = new QVBoxLayout(&outFixture.Root);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSizeConstraint(QLayout::SetNoConstraint);
    outFixture.ColumnOrNull = new InspectorLabelColumn(outFixture.Root);
    InspectorSection* section = new InspectorSection(QStringLiteral("Transform"), QString(), &outFixture.Root);
    QWidget* fields = &section->GetFields();
    QFormLayout* rows = new QFormLayout(fields);
    ConfigureInspectorForm(*rows);
    outFixture.NameOrNull = new QLineEdit(QStringLiteral("Bag · canvas bag 1"), fields);
    outFixture.NameLabelOrNull = &AddInspectorRow(*rows, QStringLiteral("Name"), *outFixture.NameOrNull);
    outFixture.GridOrNull = new TransformGrid(fields, [&outFixture]() { ++outFixture.EditCount; });
    rows->addRow(outFixture.GridOrNull);
    struct Vector final
    {
        const char* Title;
        const char* Unit;
        float64 Value;
        float64 Default;
    };
    // Long stored numbers, as the Mac capture's Sun showed them, shown in the compact form.
    constexpr Vector VECTORS[] = {
        {"Position", "m", 18.757229, 0},
        {"Rotation", "°", -100.82808, 0},
        {"Scale", "", 1, 1},
    };
    for (const Vector& vector : VECTORS)
    {
        QVector<VectorComponent> components;
        for (const QString& axis : {QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")})
        {
            QLineEdit* field = new QLineEdit(FormatCompactInspectorNumber(vector.Value), fields);
            field->setObjectName(QStringLiteral("gridField:%1%2").arg(QString::fromUtf8(vector.Title), axis));
            MarkCompactNumberField(*field);
            outFixture.Fields.append(field);
            components.append(
            {
                .Name = axis,
                .FieldOrNull = field,
                .Settings =
                {
                    .Minimum = -1000,
                    .Maximum = 1000,
                },
            });
        }
        const QString fallback = FormatCompactInspectorNumber(vector.Default);
        outFixture.GridOrNull->AddRow(
        {
            .Title = QString::fromUtf8(vector.Title),
            .Unit = QString::fromUtf8(vector.Unit),
            .Components = components,
            .DefaultTexts = {fallback, fallback, fallback},
        });
    }
    rootLayout->addWidget(section);
    rootLayout->addStretch();
}

/// Resizes the fixture's root and lets the label column and the grid place their rows at the new width.
void ResizeGrid(GridFixture& inoutFixture, int32 width)
{
    inoutFixture.Root.resize(width, DOCK_HEIGHT);
    inoutFixture.ColumnOrNull->Update();
    QTest::qWait(0);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
}

} // namespace

TEST_CASE("The transform grid heads X, Y and Z once and lines its titles up with the label column",
          "[editor][inspector][layout]")
{
    GridFixture fixture;
    MakeGridFixture(fixture);
    TransformGrid& grid = *fixture.GridOrNull;
    fixture.Root.show();
    ResizeGrid(fixture, WIDE_DOCK_WIDTH);
    REQUIRE(grid.GetRowCount() == 3);

    // Wide: one header row over three field columns; the row titles take the shared label column.
    CHECK(grid.GetArrangement() == TransformGridArrangement::Columns);
    QVector<const QLabel*> headers;
    for (const char* axis : {"X", "Y", "Z"})
    {
        const QLabel* headerOrNull =
            grid.findChild<QLabel*>(QStringLiteral("inspectorTransformHeader:") + QString::fromLatin1(axis));
        REQUIRE(headerOrNull != nullptr);
        CHECK(headerOrNull->isVisible() == true);
        headers.append(headerOrNull);
    }
    const QLabel* positionTitleOrNull = grid.findChild<QLabel*>(QStringLiteral("inspectorTransformTitle:Position"));
    REQUIRE(positionTitleOrNull != nullptr);
    // The unit shows once, in the title, not after every field.
    CHECK(positionTitleOrNull->text() == QStringLiteral("Position (m)"));
    CHECK(grid.findChildren<QLabel*>(QStringLiteral("inspectorUnit")).isEmpty() == true);
    CHECK(GetRectangleIn(fixture.Root, *positionTitleOrNull).left() ==
          GetRectangleIn(fixture.Root, *fixture.NameLabelOrNull).left());
    CHECK(positionTitleOrNull->width() == fixture.ColumnOrNull->GetLabelWidth());
    const QLineEdit& positionX = *fixture.Fields[0];
    // The first column starts where every other value does, and each header sits over its own column.
    CHECK(GetRectangleIn(fixture.Root, *positionX.parentWidget()).left() ==
          GetRectangleIn(fixture.Root, *fixture.NameOrNull).left());
    for (qsizetype axis = 0; axis < headers.size(); ++axis)
    {
        const QRect header = GetRectangleIn(fixture.Root, *headers[axis]);
        const QRect field = GetRectangleIn(fixture.Root, *fixture.Fields[axis]);
        CHECK(header.bottom() < field.top());
        CHECK(header.center().x() >= field.left());
        CHECK(header.center().x() <= field.right());
    }
    for (qsizetype row = 0; row < grid.GetRowCount(); ++row)
    {
        const QRect x = GetRectangleIn(fixture.Root, *fixture.Fields[row * 3]);
        const QRect y = GetRectangleIn(fixture.Root, *fixture.Fields[row * 3 + 1]);
        const QRect z = GetRectangleIn(fixture.Root, *fixture.Fields[row * 3 + 2]);
        CHECK(x.top() == y.top());
        CHECK(y.top() == z.top());
        CHECK(x.right() < y.left());
        CHECK(y.right() < z.left());
    }
    // Each field carries its axis colour on a strip that scrubs it; the header names the axis, so the colour is
    // never the only cue.
    const QList<ScrubLabel*> handles = grid.findChildren<ScrubLabel*>();
    REQUIRE(handles.size() == 9);
    for (qsizetype i = 0; i < handles.size(); ++i)
    {
        const ScrubLabel& handle = *handles[i];
        CHECK(handle.IsCompact() == true);
        const design::ThemeColour expected = i % 3 == 0   ? design::ThemeColour::AxisX
                                             : i % 3 == 1 ? design::ThemeColour::AxisY
                                                          : design::ThemeColour::AxisZ;
        CHECK(handle.GetAxisTint() == GetThemeQColour(expected));
        CHECK(handle.accessibleName().endsWith(handle.text()) == true);
    }

    // Narrowing the panel moves the titles above their rows, then puts each field on its own line with its letter;
    // it never jumps back on the way down, and every number stays whole.
    TransformGridArrangement previous = TransformGridArrangement::Columns;
    bool hasRows = false;
    bool hasStacked = false;
    for (int32 width = GRID_SWEEP_WIDEST; width >= GRID_SWEEP_NARROWEST; --width)
    {
        INFO("Width " << width);
        ResizeGrid(fixture, width);
        const TransformGridArrangement arrangement = grid.GetArrangement();
        CHECK(static_cast<int32>(arrangement) >= static_cast<int32>(previous));
        previous = arrangement;
        for (const QLineEdit* field : fixture.Fields)
        {
            CHECK(field->width() >= ComputeLineEditWidth(*field, field->text()));
        }
        const QRect x = GetRectangleIn(fixture.Root, positionX);
        const QRect y = GetRectangleIn(fixture.Root, *fixture.Fields[1]);
        const QRect title = GetRectangleIn(fixture.Root, *positionTitleOrNull);
        if (arrangement == TransformGridArrangement::Rows && hasRows == false)
        {
            hasRows = true;
            CHECK(headers[0]->isVisible() == true);
            CHECK(title.bottom() < x.top());
            CHECK(x.top() == y.top());
        }
        if (arrangement == TransformGridArrangement::Stacked && hasStacked == false)
        {
            hasStacked = true;
            CHECK(headers[0]->isVisible() == false);
            CHECK(y.top() > x.bottom());
            for (const ScrubLabel* handle : handles)
            {
                CHECK(handle->IsCompact() == false);
            }
        }
    }
    CHECK(hasRows == true);
    CHECK(hasStacked == true);
    ResizeGrid(fixture, WIDE_DOCK_WIDTH);
    CHECK(grid.GetArrangement() == TransformGridArrangement::Columns);
    for (const ScrubLabel* handle : handles)
    {
        CHECK(handle->IsCompact() == true);
    }
}

TEST_CASE("The transform grid tabs across each row and resets a row to its defaults", "[editor][inspector][layout]")
{
    GridFixture fixture;
    MakeGridFixture(fixture);
    fixture.Root.show();
    ResizeGrid(fixture, WIDE_DOCK_WIDTH);
    static_cast<void>(QTest::qWaitForWindowExposed(&fixture.Root));

    // Tab runs Position X, Y, Z, then Rotation X, Y, Z, then Scale.
    fixture.NameOrNull->setFocus();
    for (const QLineEdit* expected : fixture.Fields)
    {
        INFO(expected->objectName().toStdString());
        QWidget* focusedOrNull = fixture.Root.focusWidget();
        REQUIRE(focusedOrNull != nullptr);
        QTest::keyClick(focusedOrNull, Qt::Key_Tab);
        CHECK(fixture.Root.focusWidget() == expected);
    }

    // Reset writes the defaults as typing does, so the owner sees an edit it can apply or reset.
    TransformGrid& grid = *fixture.GridOrNull;
    QLineEdit& rotationY = *fixture.Fields[4];
    QStringList edited;
    for (QLineEdit* field : fixture.Fields)
    {
        QObject::connect(field, &QLineEdit::textEdited, field, [&edited, field]() {
            edited.append(field->objectName());
        });
    }
    rotationY.setText(QString::fromLatin1(TYPED_ROTATION));
    REQUIRE(grid.CanResetRow(1) == true);
    CHECK(grid.GetRowTitle(1) == QStringLiteral("Rotation"));
    const QLabel* titleOrNull = grid.findChild<QLabel*>(QStringLiteral("inspectorTransformTitle:Rotation"));
    REQUIRE(titleOrNull != nullptr);
    CHECK(titleOrNull->contextMenuPolicy() == Qt::CustomContextMenu);
    CHECK(titleOrNull->toolTip().startsWith(QStringLiteral("Rotation (°)")) == true);
    CHECK(titleOrNull->toolTip().contains(QStringLiteral("reset to 0, 0, 0")) == true);
    grid.ResetRow(1);
    for (qsizetype axis = 3; axis < 6; ++axis)
    {
        CHECK(fixture.Fields[axis]->text() == QStringLiteral("0"));
    }
    CHECK(edited.contains(rotationY.objectName()) == true);
    CHECK(fixture.EditCount == 1);
    // Position and Scale were not touched.
    CHECK(fixture.Fields[0]->text() == FormatCompactInspectorNumber(18.757229));
    CHECK(fixture.Fields[6]->text() == QStringLiteral("1"));
    // Resetting a row already at its defaults is not an edit.
    grid.ResetRow(1);
    CHECK(fixture.EditCount == 1);
}

TEST_CASE("Properties shows Transform as one grid, identifiers in Metadata, and undoes a numeric edit",
          "[editor][world][inspector][layout]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString projectPath = QDir(directory.path()).filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(projectPath) == true);
    const QString root = QFileInfo(projectPath).canonicalFilePath();
    const QString source = directory.filePath(QStringLiteral("source/textured.pbrt"));
    WriteTexturedSource(source);
    const QString path = QDir(root).filePath(QStringLiteral("grid.world.json"));
    CreateImportedWorld(root, path, source);

    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    QWidget dock;
    QVBoxLayout* dockLayout = new QVBoxLayout(&dock);
    dockLayout->setContentsMargins(0, 0, 0, 0);
    QWidget* panelOrNull = workspace.TakePropertiesPanel(&dock);
    REQUIRE(panelOrNull != nullptr);
    dockLayout->addWidget(panelOrNull);
    ApplyWorkspaceStyle(&dock);
    REQUIRE(workspace.Open(path) == true);
    WaitForWorld(workspace);
    dock.resize(WIDE_DOCK_WIDTH, DOCK_HEIGHT);
    dock.show();
    const QScrollArea* scrollOrNull = dock.findChild<QScrollArea*>(QStringLiteral("worldInspectorScroll"));
    REQUIRE(scrollOrNull != nullptr);
    const QString captures = qEnvironmentVariable("LUDUS_PROPERTIES_SCREENSHOT_DIRECTORY");

    // An imported mesh: its Stable ID, mesh and material identifiers sit together in Metadata, after the components.
    QString floor;
    for (const QJsonValue value : workspace.Document().Draft().value(QStringLiteral("entities")).toArray())
    {
        if (HasWorldSceneSlot(value.toObject()) == true && floor.isEmpty() == true)
        {
            floor = workspace.Document().GetEntityKey(value.toObject());
        }
    }
    REQUIRE(floor.isEmpty() == false);
    REQUIRE(workspace.SelectEntity(floor) == true);
    // The rebuilt rows show once the event loop runs.
    QTest::qWait(0);
    for (const int32 width : {WORLD_PROPERTIES_MINIMUM_WIDTH, NARROW_DOCK_WIDTH, MEDIUM_DOCK_WIDTH, WIDE_DOCK_WIDTH})
    {
        INFO("Imported mesh, dock width " << width);
        WaitForDockWidth(dock, *panelOrNull, *scrollOrNull, width);
        CheckNothingClipped(*panelOrNull);
        const InspectorSection* metadataOrNull = dock.findChild<InspectorSection*>(QStringLiteral("worldMetadata"));
        REQUIRE(metadataOrNull != nullptr);
        CHECK(metadataOrNull->GetTitle() == QStringLiteral("Metadata"));
        const QWidget* identifierOrNull = dock.findChild<QWidget*>(QStringLiteral("worldEntityIdentifier"));
        REQUIRE(identifierOrNull != nullptr);
        CHECK(metadataOrNull->isAncestorOf(identifierOrNull) == true);
        const QList<IdentifierRow*> identifiers = metadataOrNull->findChildren<IdentifierRow*>();
        CHECK(identifiers.size() == dock.findChildren<IdentifierRow*>().size());
        bool hasMesh = false;
        bool hasMaterial = false;
        for (const IdentifierRow* row : identifiers)
        {
            hasMesh = hasMesh || row->GetIdentifier().startsWith(QStringLiteral("mesh/")) == true;
            hasMaterial = hasMaterial || row->GetIdentifier().startsWith(QStringLiteral("material/")) == true;
            // Read-only values read as values, not as fields.
            const ElidedLabel* textOrNull = row->findChild<ElidedLabel*>(QStringLiteral("inspectorIdentifierText"));
            REQUIRE(textOrNull != nullptr);
            CHECK(textOrNull->foregroundRole() == QPalette::PlaceholderText);
            CHECK(textOrNull->toolTip().contains(row->GetIdentifier()) == true);
        }
        CHECK(hasMesh == true);
        CHECK(hasMaterial == true);
        // Its labels read whole at usual widths: "Material", not "Material resou…".
        for (const InspectorLabel* label : metadataOrNull->findChildren<InspectorLabel*>())
        {
            if (label->objectName() == QStringLiteral("inspectorSectionHelp"))
            {
                continue;
            }
            INFO(label->text().toStdString());
            CHECK((label->isVisible() == false || label->IsElided() == false));
        }
        for (const InspectorSection* section : dock.findChildren<InspectorSection*>())
        {
            if (section != metadataOrNull && section->isVisible() == true)
            {
                CHECK(GetRectangleIn(dock, *section).top() < GetRectangleIn(dock, *metadataOrNull).top());
            }
        }
        // The imported Transform is one grid: a header row and three rows, titles beside the fields when there is
        // room and above them otherwise.
        const TransformGrid* gridOrNull = FindTransformGrid(dock, QStringLiteral("scene/position0"));
        REQUIRE(gridOrNull != nullptr);
        CHECK(gridOrNull->GetRowCount() == 3);
        // At the narrowest dock width the grid may stack each field on its own line.
        CHECK((width == WORLD_PROPERTIES_MINIMUM_WIDTH ||
               gridOrNull->GetArrangement() != TransformGridArrangement::Stacked));
        CHECK((width < WIDE_DOCK_WIDTH || gridOrNull->GetArrangement() == TransformGridArrangement::Columns));
        CHECK(FindTransformGrid(dock, QStringLiteral("scene/scale2")) == gridOrNull);
        // Every row, Scale included, stays inside the grid whichever arrangement the width gives it: the form must
        // give the grid the height its arrangement needs, not the height of the Columns arrangement.
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        QTest::qWait(LAYOUT_SETTLE_MILLISECONDS);
        INFO("Grid " << Describe(*gridOrNull).toStdString() << " arrangement "
                     << static_cast<int>(gridOrNull->GetArrangement()));
        CHECK(gridOrNull->height() >= gridOrNull->heightForWidth(gridOrNull->width()));
        for (const QWidget* child : gridOrNull->findChildren<QWidget*>())
        {
            if (child->isVisible() == true)
            {
                INFO("Child " << Describe(*child).toStdString());
                CHECK(gridOrNull->rect().contains(QRect(child->mapTo(gridOrNull, QPoint(0, 0)), child->size())) ==
                      true);
            }
        }
        if (captures.isEmpty() == false)
        {
            REQUIRE(scrollOrNull->widget()->grab().save(
                QDir(captures).filePath(QStringLiteral("grid-imported-%1.png").arg(width))));
        }
    }
    // Add Component sits right under the name now that the Stable ID moved to Metadata.
    const QWidget* attachOrNull = dock.findChild<QWidget*>(QStringLiteral("worldAttach"));
    const QWidget* nameOrNull = dock.findChild<QWidget*>(QStringLiteral("worldEntityName"));
    REQUIRE(attachOrNull != nullptr);
    REQUIRE(nameOrNull != nullptr);
    CHECK(GetRectangleIn(dock, *attachOrNull).top() > GetRectangleIn(dock, *nameOrNull).bottom());

    // A World-created cube's Transform component uses the same grid.
    QAction* createCubeOrNull = workspace.findChild<QAction*>(QStringLiteral("worldCreateCube"));
    REQUIRE(createCubeOrNull != nullptr);
    createCubeOrNull->trigger();
    WaitForWorld(workspace);
    const QString cube = workspace.GetSelectedEntity();
    REQUIRE(cube != floor);
    QTest::qWait(0);
    WaitForDockWidth(dock, *panelOrNull, *scrollOrNull, WIDE_DOCK_WIDTH);
    const TransformGrid* gridOrNull = FindTransformGrid(dock, QStringLiteral("transform/x"));
    REQUIRE(gridOrNull != nullptr);
    CHECK(FindTransformGrid(dock, QStringLiteral("transform/rz")) == gridOrNull);
    CHECK(FindTransformGrid(dock, QStringLiteral("transform/sz")) == gridOrNull);
    // Reset Position, Rotation and Scale are in the Transform section's menu, where the keyboard reaches them.
    for (const char* name : {"worldResetVector:Position", "worldResetVector:Rotation", "worldResetVector:Scale"})
    {
        CHECK(dock.findChild<QAction*>(QString::fromLatin1(name)) != nullptr);
    }

    // Keyboard: Tab goes across Position, then down to Rotation and Scale.
    static_cast<void>(QTest::qWaitForWindowExposed(&dock));
    const QStringList order{QStringLiteral("x"),
                            QStringLiteral("y"),
                            QStringLiteral("z"),
                            QStringLiteral("rx"),
                            QStringLiteral("ry"),
                            QStringLiteral("rz"),
                            QStringLiteral("sx"),
                            QStringLiteral("sy"),
                            QStringLiteral("sz")};
    QLineEdit* firstOrNull = dock.findChild<QLineEdit*>(QStringLiteral("worldField:transform/x"));
    REQUIRE(firstOrNull != nullptr);
    firstOrNull->setFocus();
    for (qsizetype i = 1; i < order.size(); ++i)
    {
        INFO(order[i].toStdString());
        QWidget* focusedOrNull = dock.focusWidget();
        REQUIRE(focusedOrNull != nullptr);
        QTest::keyClick(focusedOrNull, Qt::Key_Tab);
        REQUIRE(dock.focusWidget() != nullptr);
        INFO("Focused " << Describe(*dock.focusWidget()).toStdString());
        CHECK(dock.focusWidget() == dock.findChild<QLineEdit*>(QStringLiteral("worldField:transform/") + order[i]));
    }

    // A typed number applies as one undoable edit, and Undo brings back the stored value and the field's text.
    const auto getStoredX = [&workspace, &cube]() {
        return workspace.Document()
            .Entity(cube)
            .value(QStringLiteral("components"))
            .toObject()
            .value(QStringLiteral("transform"))
            .toObject()
            .value(QStringLiteral("x"));
    };
    const QJsonValue originalX = getStoredX();
    const QString originalText = firstOrNull->text();
    TypeInto(dock, QStringLiteral("transform/x"), QStringLiteral("2.5"));
    ApplyChanges(dock, workspace);
    CHECK(getStoredX().toDouble() == 2.5);
    REQUIRE(QTest::qWaitFor([&workspace]() { return workspace.CanUndo() == true; }, SETTLE_TIMEOUT_MILLISECONDS));
    workspace.Undo();
    WaitForWorld(workspace);
    CHECK(getStoredX() == originalX);
    const QLineEdit* restoredOrNull = dock.findChild<QLineEdit*>(QStringLiteral("worldField:transform/x"));
    REQUIRE(restoredOrNull != nullptr);
    CHECK(restoredOrNull->text() == originalText);
    workspace.Redo();
    WaitForWorld(workspace);
    CHECK(getStoredX().toDouble() == 2.5);

    // The section menu's Reset Position stages zeros as an unapplied edit, like typing them.
    QAction* resetPositionOrNull = dock.findChild<QAction*>(QStringLiteral("worldResetVector:Position"));
    REQUIRE(resetPositionOrNull != nullptr);
    resetPositionOrNull->trigger();
    const QLineEdit* resetXOrNull = dock.findChild<QLineEdit*>(QStringLiteral("worldField:transform/x"));
    REQUIRE(resetXOrNull != nullptr);
    CHECK(resetXOrNull->text() == QStringLiteral("0"));
    const QWidget* footerOrNull = dock.findChild<QWidget*>(QStringLiteral("worldCommitFooter"));
    REQUIRE(footerOrNull != nullptr);
    CHECK(footerOrNull->isVisible() == true);
    ApplyChanges(dock, workspace);
    CHECK(getStoredX().toDouble() == 0);
    if (captures.isEmpty() == false)
    {
        for (const int32 width :
             {WORLD_PROPERTIES_MINIMUM_WIDTH, NARROW_DOCK_WIDTH, MEDIUM_DOCK_WIDTH, WIDE_DOCK_WIDTH})
        {
            WaitForDockWidth(dock, *panelOrNull, *scrollOrNull, width);
            REQUIRE(scrollOrNull->widget()->grab().save(
                QDir(captures).filePath(QStringLiteral("grid-cube-%1.png").arg(width))));
        }
    }
    workspace.StopPreview();
}

TEST_CASE("A component added after Transform starts right below the Transform fields",
          "[editor][world][inspector][layout]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    WorldWorkspace workspace;
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(QDir(root).filePath(QStringLiteral("added.world.json"))) == true);
    QWidget dock;
    QVBoxLayout* dockLayout = new QVBoxLayout(&dock);
    dockLayout->setContentsMargins(0, 0, 0, 0);
    QWidget* panelOrNull = workspace.TakePropertiesPanel(&dock);
    REQUIRE(panelOrNull != nullptr);
    dockLayout->addWidget(panelOrNull);
    ApplyWorkspaceStyle(&dock);
    dock.resize(WIDE_DOCK_WIDTH, DOCKED_PANEL_HEIGHT);
    dock.show();
    const QScrollArea* scrollOrNull = dock.findChild<QScrollArea*>(QStringLiteral("worldInspectorScroll"));
    REQUIRE(scrollOrNull != nullptr);
    QAction* addOrNull = workspace.findChild<QAction*>(QStringLiteral("worldAdd"));
    REQUIRE(addOrNull != nullptr);
    addOrNull->trigger();
    AttachComponent(dock, QStringLiteral("transform"));
    AttachComponent(dock, QStringLiteral("analyticSurface"));

    // Without scrolling, the added component shows its title and its first field.
    const QWidget* shapeOrNull = dock.findChild<QWidget*>(QStringLiteral("worldField:analyticSurface/shape"));
    REQUIRE(shapeOrNull != nullptr);
    const QWidget& viewport = *scrollOrNull->viewport();
    CHECK(QTest::qWaitFor(
              [shapeOrNull, &viewport]() {
                  return shapeOrNull->isVisible() == true &&
                         viewport.rect().contains(GetRectangleIn(viewport, *shapeOrNull)) == true;
              },
              SETTLE_TIMEOUT_MILLISECONDS) == true);

    // The section follows the grid's arrangement as the dock narrows and widens again, leaving no room behind.
    const InspectorSection* transformOrNull =
        dock.findChild<InspectorSection*>(QStringLiteral("worldComponent:transform"));
    REQUIRE(transformOrNull != nullptr);
    const TransformGrid* gridOrNull = FindTransformGrid(dock, QStringLiteral("transform/x"));
    REQUIRE(gridOrNull != nullptr);
    for (const int32 width : {WIDE_DOCK_WIDTH, NARROW_DOCK_WIDTH, WORLD_PROPERTIES_MINIMUM_WIDTH, WIDE_DOCK_WIDTH})
    {
        WaitForDockWidth(dock, *panelOrNull, *scrollOrNull, width);
        const QWidget* fieldsOrNull = gridOrNull->parentWidget();
        REQUIRE(fieldsOrNull != nullptr);
        static_cast<void>(QTest::qWaitFor(
            [fieldsOrNull, gridOrNull]() {
                return fieldsOrNull->height() == gridOrNull->heightForWidth(gridOrNull->width());
            },
            SETTLE_TIMEOUT_MILLISECONDS));
        INFO("Dock width " << width << ", arrangement " << static_cast<int>(gridOrNull->GetArrangement()));
        CHECK(transformOrNull->isAncestorOf(fieldsOrNull) == true);
        CHECK(fieldsOrNull->height() == gridOrNull->heightForWidth(gridOrNull->width()));
    }
    workspace.StopPreview();
}
