#include "internal/world_workspace.h"
#include "internal/world_import_plan.h"

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "internal/viewport_graph_binding.h"
#endif

#include "internal/world_play_behavior.h"
#include "internal/world_sequence_timeline.h"

#include "internal/document_save.h"
#include "internal/world_parent_conflict.h"

#include "design_tokens.h"
#include "internal/builtin_world.h"
#include "internal/flow_layout.h"
#include "internal/import_report.h"
#include "internal/inspector_fields.h"
#include "internal/inspector_section.h"
#include "internal/item_selection.h"
#include "internal/preview_viewport.h"
#include "internal/render_scene.h"
#include "internal/renderer_workspace.h"
#include "internal/theme_fonts.h"
#include "internal/viewport_debug_text.h"
#include "internal/voxel_edit_session.h"
#include "internal/world_celestial_light.h"
#include "internal/world_earth_location.h"
#include "internal/world_earth_time_field.h"
#include "internal/world_earth_time_zone.h"
#include "internal/world_entity_search.h"
#include "internal/world_grid_save.h"
#include "internal/world_human_panel.h"
#include "internal/world_light_flicker.h"
#include "internal/world_planar_mask.h"
#include "internal/world_planar_screen.h"
#include "internal/world_probe_volume.h"
#include "internal/world_property_editor.h"
#include "internal/world_renderable.h"
#include "internal/world_strip_panel.h"
#include "internal/world_voxel_panel.h"
#include <ludus/content/voxel_format/limits.h>
#include <ludus/content/voxel_format/luvox.h>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/transform.hpp>

#include "internal/controller.h"
#include "internal/edit_history.h"
#include "internal/editor_files.h"
#include "internal/editor_icons.h"
#include "internal/editor_identity.h"
#include "internal/level_workspace.h"
#include "internal/material_inspection.h"
#include "internal/material_scattering_check.h"
#include "internal/render_panel.h"
#include "internal/render_preview.h"
#include "internal/state_view.h"
#include "internal/world_absorbing_medium.h"
#include "internal/world_ambience.h"
#include "internal/world_ambience_dialog.h"
#include "internal/world_ambience_zones_dialog.h"
#if !defined(Q_OS_WASM)
#    include "internal/world_cells_dialog.h"
#endif
#include "internal/world_camera_panel.h"
#include "internal/world_climate.h"
#include "internal/world_climate_generation.h"
#include "internal/world_climate_terrain.h"
#include "internal/world_demo_support.h"
#include "internal/world_environment_comparison_panel.h"
#include "internal/world_environment_panel.h"
#include "internal/world_lights_panel.h"
#include "internal/world_map_view.h"
#include "internal/world_material_creation.h"
#include "internal/world_material_document.h"
#include "internal/world_materials_panel.h"
#include "internal/world_terrain.h"
#include "internal/world_visibility.h"
#include "internal/world_weather_start.h"

#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/core.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <ludus/foundation/base/parse_number.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/runtime/resources/scene.h>
#include <string_view>

#include <QAbstractButton>
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QSpinBox>

#include <QClipboard>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHash>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QListWidget>
#include <QLocale>
#include <QLockFile>
#include <QMap>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPoint>
#include <QPushButton>
#include <QRect>
#include <QResizeEvent>
#include <QSaveFile>
#include <QScrollArea>
#include <QSet>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSplitter>
#include <QStringList>
#include <QStringView>
#include <QStyle>
#include <QStyleOption>
#include <QTabWidget>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>
#include <QVector>
#include <QWidgetAction>

#if defined(Q_OS_WASM)
#    include <QEvent>
#    include <QScreen>

#    include <emscripten.h>
#endif

namespace ludus::editor
{
namespace
{
bool HasScreenConstruction(const WorldDocument& world, const QString& component, const QJsonObject& values)
{
    return world.HasBuiltInSchema() == true && component == GetAnalyticSurfaceComponentId() &&
           values.contains(WORLD_PLANAR_SCREEN) == true;
}

bool IsDirectMaskField(const QString& property)
{
    return property == QStringLiteral("shape") || IsWorldPlanarMaskProperty(property) == true;
}

#if defined(Q_OS_WASM)
// Opt-in browser test trace for the World extraction that actually entered the preview.
// clang-format off
EM_JS(void, TracePublishedWorldPlacement, (const char* scene, foundation::int32 length), {
    const HEX_RADIX = 16;
    const screen = document.getElementById('screen');
    if (screen?.dataset.measureWorldEdits !== 'true') return;
    screen.dispatchEvent(new CustomEvent('ludusworldplacement', {
        bubbles: true, detail: {identity: Array.from(HEAPU8.subarray(scene, scene + length),
            byte => byte.toString(HEX_RADIX).padStart(2, '0')).join(""), milliseconds: performance.now()},
    }));
});
EM_JS(void, TraceAcceptedWorldEdit, (), {
    const screen = document.getElementById('screen');
    if (screen?.dataset.measureWorldEdits !== 'true') return;
    screen.dispatchEvent(new CustomEvent('ludusworldeditaccepted', {
        bubbles: true, detail: performance.now(),
    }));
});
EM_JS(void, TraceWorldApplyAvailability, (foundation::int32 isEnabled), {
    const screen = document.getElementById('screen');
    if (screen?.dataset.measureWorldEdits !== 'true') return;
    screen.dataset.worldApplyEnabled = isEnabled !== 0 ? 'true' : 'false';
});
EM_JS(void, TraceImportedWorldScene, (), {
    const screen = document.getElementById('screen');
    if (screen?.dataset.measureWorldEdits !== 'true') return;
    screen.dataset.worldImports = Number(screen.dataset.worldImports ?? 0) + 1;
});
EM_JS(void, TraceWorldSceneActions, (foundation::int32 canSave, foundation::int32 canImport), {
    const screen = document.getElementById('screen');
    if (screen?.dataset.measureWorldEdits !== 'true') return;
    screen.dataset.worldSaveEnabled = canSave !== 0 ? 'true' : 'false';
    screen.dataset.worldImportEnabled = canImport !== 0 ? 'true' : 'false';
});
EM_JS(foundation::int32, IsWorldEditMeasurementEnabled, (), {
    return document.getElementById('screen')?.dataset.measureWorldEdits === 'true' ? 1 : 0;
});
EM_JS(void, TraceWorldControlPoint, (const char* name, foundation::int32 x, foundation::int32 y,
                                     foundation::int32 width, foundation::int32 height), {
    const screen = document.getElementById('screen');
    if (screen == null || width <= 0 || height <= 0) return;
    const bounds = screen.getBoundingClientRect();
    const point = JSON.stringify({x: bounds.left + x * bounds.width / width,
        y: bounds.top + y * bounds.height / height, width: innerWidth, height: innerHeight});
    const key = UTF8ToString(name);
    if (screen.dataset[key] !== point) screen.dataset[key] = point;
});
// clang-format on

// Qt/Wasm draws these controls on a canvas. Publish their painted centers for
// the opt-in browser qualification, which still clicks and types through Qt.
class WorldControlPointTrace final : public QObject
{
public:
    WorldControlPointTrace(QWidget& inoutControl, const char* name)
        : QObject(&inoutControl), mControl(inoutControl), mName(name)
    {
        inoutControl.installEventFilter(this);
    }

private:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::Paint)
        {
            const QPoint center = mControl.rect().center();
            if (mControl.visibleRegion().contains(center) == true)
            {
                const QScreen* screen = mControl.screen();
                LUDUS_REQUIRE(screen != nullptr);
                const QRect bounds = screen->geometry();
                const QPoint position = mControl.mapToGlobal(center) - bounds.topLeft();
                TraceWorldControlPoint(mName, position.x(), position.y(), bounds.width(), bounds.height());
            }
        }
        return QObject::eventFilter(watched, event);
    }

    QWidget& mControl;
    const char* mName;
};
#endif

/// Room in a recovery envelope for its header line and SHA-256 hex digest line.
constexpr foundation::int64 MAX_RECOVERY_HEADER_BYTES = 256;
/// The entity list never shrinks below a few rows, and entities take more of the column than lights (parts of 5).
/// Side of a texture's swatch in a material row: an icon with a little room around it.
constexpr foundation::int32 MATERIAL_SWATCH_EXTENT = design::SPACING_LARGE + design::SPACING_SMALL;
/// Inclusive limits of a scene instance's saved position (metres), rotation (degrees) and scale.
/// Axes in a transform or colour row: X, Y and Z, or red, green and blue.
constexpr qsizetype VECTOR_COMPONENT_COUNT = 3;
constexpr foundation::float64 SCENE_POSITION_LIMIT = 1000000;
constexpr foundation::float64 SCENE_ROTATION_LIMIT = 360;
constexpr foundation::float64 SCENE_SCALE_MINIMUM = 0.000001;
constexpr foundation::int32 ENTITY_LIST_MINIMUM_HEIGHT = 96;
/// Narrowest the entity column may be dragged, in logical pixels.
constexpr foundation::int32 HIERARCHY_MINIMUM_WIDTH = 130;
/// The entity hierarchy's default width. It does not grow with the document: a wider window widens the viewport.
constexpr foundation::int32 HIERARCHY_DEFAULT_WIDTH = 260;
/// Initial splitter sizes of the viewport panes and of the inspector while it is still inside the World document.
constexpr foundation::int32 INITIAL_VIEWPORT_SPLIT_WIDTH = 520;
constexpr foundation::int32 INITIAL_INSPECTOR_SPLIT_WIDTH = 300;
constexpr foundation::int32 ENTITY_SECTION_STRETCH = 0;
constexpr foundation::int32 WORLD_LISTS_SECTION_STRETCH = 1;
/// Smallest pane for a tab that does not fit its rows (Environment, Scatter): tab bar and a short form.
constexpr foundation::int32 WORLD_LISTS_MINIMUM_HEIGHT = 180;
/// Slack added to the entity section so the last row is not flush with the divider.
constexpr foundation::int32 ENTITY_SECTION_PADDING = design::SPACING_EXTRA_SMALL;
/// The extension every World file carries; the breadcrumb leaves it out.
constexpr QLatin1StringView WORLD_FILE_SUFFIX(".world.json");
constexpr QLatin1StringView LEVEL_FILE_SUFFIX(".lulevel");
/// Between the folders and the name in the breadcrumb.
constexpr QStringView WORLD_BREADCRUMB_SEPARATOR = u" › ";
/// Starts the breadcrumb while the World has unsaved changes; it stays visible however narrow the row is.
constexpr QStringView WORLD_UNSAVED_MARK = u"● ";
/// The Lights / Materials / Environment tabs, as tall as the tab on show rather than the tallest tab, so a short list
/// is not held open by the Environment form. Switching tabs changes the height; the width stays that of the widest.
class WorldListTabs final : public QTabWidget
{
public:
    using QTabWidget::QTabWidget;
    [[nodiscard]] QSize minimumSizeHint() const override
    {
        const QWidget* pageOrNull = currentWidget();
        if (pageOrNull == nullptr)
        {
            return QTabWidget::minimumSizeHint();
        }
        QStyleOptionTabWidgetFrame option;
        initStyleOption(&option);
        // Budget the space outside the page using the same rectangle Qt gives it.
        const QRect pageRectangle = style()->subElementRect(QStyle::SE_TabWidgetTabContents, &option, this);
        const foundation::int32 frameHeight = option.rect.height() - pageRectangle.height();
        return QSize(QTabWidget::minimumSizeHint().width(), frameHeight + pageOrNull->minimumSizeHint().height());
    }
};
/// A project-relative World path as a breadcrumb: "authoring/starter.world.json" reads "authoring › starter".
QString MakeWorldBreadcrumb(const QString& relativePath)
{
    QString crumb = relativePath;
    if (crumb.endsWith(WORLD_FILE_SUFFIX, Qt::CaseInsensitive) == true)
    {
        crumb.chop(WORLD_FILE_SUFFIX.size());
    }
    return crumb.replace(QLatin1Char('/'), WORLD_BREADCRUMB_SEPARATOR.toString());
}
bool Read(const QString& path, QByteArray& output, foundation::int64 limit)
{
    const QFileInfo info(path);
    if (info.isFile() == false || info.isSymLink() || info.canonicalFilePath() != info.absoluteFilePath())
    {
        return false;
    }
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false || file.size() <= 0 || file.size() > limit)
    {
        return false;
    }
    const auto bytes = file.read(limit + 1);
    if (file.error() != QFileDevice::NoError || bytes.size() != file.size() || bytes.size() > limit)
    {
        return false;
    }
    output = bytes;
    return true;
}
bool Replace(const QString& path, const QByteArray& bytes)
{
    if (QFileInfo(path).isSymLink())
    {
        return false;
    }
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}
QString FieldKey(const QString& component, const QString& property)
{
    return component + QLatin1Char('/') + property;
}
const QString RENDERABLE_COMPONENT = GetWorldRenderableComponentId();
/// Inspector field key of one component of a per-draw coverage value.
/// @param coverage FieldKey of the coverage's component and property.
QString GetCoverageValueFieldKey(const QString& coverage, const QString& name, qsizetype component)
{
    return coverage + QLatin1Char('/') + name + QLatin1Char('/') + QString::number(component);
}
constexpr foundation::int32 WORLD_PROPERTY_LAYOUT_WIDTH = 360;
/// Entries above which the Add Component menu offers a search field.
constexpr foundation::int32 COMPONENT_MENU_SEARCH_THRESHOLD = 8;
/// The icon a component's Properties section leads with, from what the component is about.
EditorIcon GetComponentIcon(const QString& component)
{
    const QString name = component.toLower();
    if (name.contains(QStringLiteral("light")) == true || name.contains(QStringLiteral("probe")) == true ||
        name.contains(QStringLiteral("atmosphere")) == true || name.contains(QStringLiteral("sky")) == true)
    {
        return EditorIcon::Lighting;
    }
    if (component == GetGeneratedHumanComponentId())
    {
        return EditorIcon::Player;
    }
    if (name.contains(QStringLiteral("render")) == true || name.contains(QStringLiteral("mesh")) == true)
    {
        return EditorIcon::Mesh;
    }
    if (name.contains(QStringLiteral("material")) == true)
    {
        return EditorIcon::Material;
    }
    if (name.contains(QStringLiteral("transform")) == true || name.contains(QStringLiteral("collider")) == true ||
        name.contains(QStringLiteral("terrain")) == true || name.contains(QStringLiteral("medium")) == true)
    {
        return EditorIcon::Geometry;
    }
    if (name.contains(QStringLiteral("audio")) == true || name.contains(QStringLiteral("sound")) == true)
    {
        return EditorIcon::AudioSource;
    }
    if (name.contains(QStringLiteral("camera")) == true || name.contains(QStringLiteral("aperture")) == true)
    {
        return EditorIcon::Preview;
    }
    return EditorIcon::Configuration;
}
/// Puts a schema default into a component field, as Reset to defaults does; text is the value as a text field
/// shows it.
void SetFieldToValue(QWidget& inoutField, const QJsonValue& value, const QString& text)
{
    if (QCheckBox* checkOrNull = qobject_cast<QCheckBox*>(&inoutField); checkOrNull != nullptr)
    {
        checkOrNull->setChecked(value.toBool());
        return;
    }
    if (QComboBox* choicesOrNull = qobject_cast<QComboBox*>(&inoutField); choicesOrNull != nullptr)
    {
        const int index = choicesOrNull->findData(value.toString());
        if (index >= 0)
        {
            choicesOrNull->setCurrentIndex(index);
        }
        return;
    }
    if (QLineEdit* textOrNull = qobject_cast<QLineEdit*>(&inoutField); textOrNull != nullptr)
    {
        textOrNull->setText(text);
    }
}
/// A vector row under its caption and unit ("Position (m)"), so the three fields share the panel's full width
/// instead of what is left beside a label column. The block takes the row's place under its parent.
QWidget* MakeVectorBlock(const QString& title, const QString& unit, QWidget& inoutRow)
{
    QWidget* block = new QWidget(inoutRow.parentWidget());
    block->setObjectName(QStringLiteral("inspectorVectorBlock"));
    QVBoxLayout* blockLayout = new QVBoxLayout(block);
    blockLayout->setContentsMargins(0, 0, 0, 0);
    blockLayout->setSpacing(design::SPACING_EXTRA_SMALL);
    QLabel* caption = new QLabel(unit.isEmpty() == true ? title : QStringLiteral("%1 (%2)").arg(title, unit), block);
    caption->setForegroundRole(QPalette::PlaceholderText);
    blockLayout->addWidget(caption);
    inoutRow.setParent(block);
    blockLayout->addWidget(&inoutRow);
    return block;
}
/// Offers each transform grid row's Reset in its section's "⋯" menu as well as in the row title's context menu, so
/// the keyboard reaches it too.
void AddTransformResetActions(InspectorSection& inoutSection, TransformGrid& inoutGrid)
{
    for (qsizetype row = 0; row < inoutGrid.GetRowCount(); ++row)
    {
        if (inoutGrid.CanResetRow(row) == false)
        {
            continue;
        }
        QAction& reset = inoutSection.AddMenuAction(QStringLiteral("Reset %1").arg(inoutGrid.GetRowTitle(row)),
                                                    QStringLiteral("worldResetVector:") + inoutGrid.GetRowTitle(row));
        QObject::connect(&reset, &QAction::triggered, &inoutGrid, [grid = &inoutGrid, row]() { grid->ResetRow(row); });
    }
}
/// The widget that holds field's row in rows: field itself, or the row a slider wraps it in.
QWidget* GetFormRowWidget(const QFormLayout& rows, QWidget* field)
{
    LUDUS_ASSERT(field != nullptr);
    for (QWidget* widgetOrNull = field; widgetOrNull != nullptr; widgetOrNull = widgetOrNull->parentWidget())
    {
        if (rows.indexOf(widgetOrNull) >= 0)
        {
            return widgetOrNull;
        }
    }
    return field;
}
/// Applies a component's schema "when" and "unit_for" hints: a row shows only while its sibling enum holds one of the
/// listed choices, and a label's unit follows that enum ("Intensity (cd)" for a point light, "(lx)" for a directional
/// one). Hidden rows keep their fields, so Apply writes their authored values back unchanged.
void ConfigureConditionalFields(QFormLayout& inoutRows,
                                const QJsonObject& component,
                                const QMap<QString, QWidget*>& fields,
                                const std::function<void()>& relayout)
{
    struct ConditionalRow final
    {
        QWidget* Field;
        QString Label;
        QComboBox* VisibleSelectorOrNull;
        QStringList VisibleChoices;
        QComboBox* UnitSelectorOrNull;
        QJsonObject Units;
    };
    const QString componentId = component.value(QStringLiteral("id")).toString();
    QVector<ConditionalRow> conditionalRows;
    QSet<QComboBox*> selectors;
    const auto findSelector = [&fields, &componentId](const QJsonObject& condition) -> QComboBox* {
        if (condition.isEmpty() == true)
        {
            return nullptr;
        }
        return qobject_cast<QComboBox*>(fields.value(FieldKey(componentId, condition.begin().key())));
    };
    for (const QJsonValue value : component.value(QStringLiteral("properties")).toArray())
    {
        const QJsonObject property = value.toObject();
        const QJsonObject when = property.value(QStringLiteral("when")).toObject();
        const QJsonObject unitFor = property.value(QStringLiteral("unit_for")).toObject();
        QWidget* fieldOrNull = fields.value(FieldKey(componentId, property.value(QStringLiteral("id")).toString()));
        if ((when.isEmpty() == true && unitFor.isEmpty() == true) || fieldOrNull == nullptr)
        {
            continue;
        }
        ConditionalRow row
        {
            .Field = fieldOrNull,
            .Label = property.value(QStringLiteral("label")).toString(),
            .VisibleSelectorOrNull = findSelector(when),
            .VisibleChoices = {},
            .UnitSelectorOrNull = findSelector(unitFor),
            .Units = unitFor.isEmpty() == true ? QJsonObject() : unitFor.begin().value().toObject(),
        };
        if (when.isEmpty() == false)
        {
            for (const QJsonValue choice : when.begin().value().toArray())
            {
                row.VisibleChoices.append(choice.toString());
            }
        }
        for (QComboBox* selectorOrNull : {row.VisibleSelectorOrNull, row.UnitSelectorOrNull})
        {
            if (selectorOrNull != nullptr)
            {
                selectors.insert(selectorOrNull);
            }
        }
        conditionalRows.append(row);
    }
    if (conditionalRows.isEmpty() == true)
    {
        return;
    }
    const auto update = [&inoutRows, conditionalRows, relayout]() {
        for (const ConditionalRow& row : conditionalRows)
        {
            QWidget* rowWidget = GetFormRowWidget(inoutRows, row.Field);
            if (row.VisibleSelectorOrNull != nullptr)
            {
                inoutRows.setRowVisible(
                    rowWidget,
                    row.VisibleChoices.contains(row.VisibleSelectorOrNull->currentData().toString()));
            }
            QLabel* labelOrNull = qobject_cast<QLabel*>(inoutRows.labelForField(rowWidget));
            if (row.UnitSelectorOrNull != nullptr && labelOrNull != nullptr)
            {
                const QString unit = row.Units.value(row.UnitSelectorOrNull->currentData().toString()).toString();
                const QString title =
                    unit.isEmpty() == true ? row.Label : QStringLiteral("%1 (%2)").arg(row.Label, unit);
                labelOrNull->setText(title);
                // The label column may shorten the title, so its tooltip keeps the whole one.
                labelOrNull->setToolTip(title);
            }
        }
        relayout();
    };
    for (QComboBox* selector : selectors)
    {
        QObject::connect(selector, &QComboBox::currentIndexChanged, selector, update);
    }
    update();
}
bool TryParseEarthCoordinate(const QLineEdit& field, foundation::float64& outCoordinate)
{
    const QByteArray bytes = field.text().trimmed().toLatin1();
    foundation::float32 coordinate = 0;
    if (foundation::ParseFloat32(bytes.constData(), static_cast<foundation::usize>(bytes.size()), coordinate) !=
        foundation::NumberParseStatus::Success)
    {
        return false;
    }
    outCoordinate = static_cast<foundation::float64>(coordinate);
    return true;
}

/// Explain that the Earth date, time and location belong to the World rather than to one light.
/// @param otherEarthLights Names of the World's other Earth Sun and Earth Moon lights.
QString MakeSharedEarthObserverText(const QStringList& otherEarthLights)
{
    if (otherEarthLights.isEmpty() == true)
    {
        return QStringLiteral("Every Earth Sun and Earth Moon light in this World shares this date, time and "
                              "location, and the Atmosphere night sky uses them.");
    }
    return QStringLiteral("Shared with %1. Changing the date, time or location here changes them for every Earth "
                          "light and the Atmosphere night sky in this World.")
        .arg(otherEarthLights.join(QStringLiteral(", ")));
}

void ConfigureCelestialLightFields(QWidget& inoutGroup,
                                   QFormLayout& inoutRows,
                                   const QMap<QString, QWidget*>& fields,
                                   const QStringList& otherEarthLights)
{
    const QString component = QStringLiteral("light");
    QComboBox* kindOrNull = qobject_cast<QComboBox*>(fields.value(FieldKey(component, QStringLiteral("kind"))));
    QComboBox* roleOrNull = qobject_cast<QComboBox*>(fields.value(FieldKey(component, WORLD_CELESTIAL_ROLE)));
    QComboBox* driverOrNull = qobject_cast<QComboBox*>(fields.value(FieldKey(component, WORLD_CELESTIAL_DRIVER)));
    if (kindOrNull == nullptr || roleOrNull == nullptr || driverOrNull == nullptr)
    {
        return;
    }

    struct CelestialRow final
    {
        WorldCelestialFieldGroup Group;
        QWidget* Field;
    };
    QVector<CelestialRow> celestialRows;
    const QString componentPrefix = FieldKey(component, QString());
    for (const QString& key : fields.keys())
    {
        if (key.startsWith(componentPrefix) == true)
        {
            const WorldCelestialFieldGroup group =
                GetWorldCelestialFieldGroup(QStringView(key).sliced(componentPrefix.size()));
            QWidget* fieldOrNull = fields.value(key);
            if (group != WorldCelestialFieldGroup::Other && fieldOrNull != nullptr)
            {
                celestialRows.append({group, fieldOrNull});
            }
        }
    }
    QLineEdit* latitudeOrNull = qobject_cast<QLineEdit*>(fields.value(FieldKey(component, WORLD_CELESTIAL_LATITUDE)));
    QLineEdit* longitudeOrNull = qobject_cast<QLineEdit*>(fields.value(FieldKey(component, WORLD_CELESTIAL_LONGITUDE)));
    QComboBox* timeZoneOrNull = qobject_cast<QComboBox*>(fields.value(FieldKey(component, WORLD_CELESTIAL_TIME_ZONE)));
    if (latitudeOrNull != nullptr && longitudeOrNull != nullptr)
    {
        QPushButton* location = new QPushButton(QStringLiteral("Choose Earth Location…"), &inoutGroup);
        location->setObjectName(QStringLiteral("worldEarthChooseLocation"));
        foundation::int32 longitudeRow = 0;
        QFormLayout::ItemRole longitudeRole = QFormLayout::FieldRole;
        inoutRows.getWidgetPosition(longitudeOrNull, &longitudeRow, &longitudeRole);
        inoutRows.insertRow(longitudeRow + 1, location);
        celestialRows.append({WorldCelestialFieldGroup::Earth, location});
        QObject::connect(location,
                         &QPushButton::clicked,
                         location,
                         [location, latitudeOrNull, longitudeOrNull, timeZoneOrNull]() {
                             OpenWorldEarthLocation(*location, *latitudeOrNull, *longitudeOrNull, timeZoneOrNull);
                         });
    }
    QCheckBox* manualOrNull =
        qobject_cast<QCheckBox*>(fields.value(FieldKey(component, WORLD_CELESTIAL_MANUAL_PHOTOMETRY)));
    WorldEarthTimeField* timeOrNull =
        qobject_cast<WorldEarthTimeField*>(fields.value(FieldKey(component, WORLD_CELESTIAL_TIME)));
    if (timeOrNull != nullptr && timeZoneOrNull != nullptr)
    {
        // A different zone keeps the clock reading, so a chosen time of day stays put at the new place.
        QObject::connect(timeZoneOrNull, &QComboBox::currentIndexChanged, timeOrNull, [timeOrNull, timeZoneOrNull]() {
            timeOrNull->SetTimeZoneKeepingClock(timeZoneOrNull->currentData().toString());
        });
    }
    if (manualOrNull == nullptr || timeOrNull == nullptr || latitudeOrNull == nullptr || longitudeOrNull == nullptr)
    {
        return;
    }
    timeOrNull->setToolTip(QStringLiteral("The starting date and time for the World’s day–night cycle. "
                                          "All Earth lights share this instant."));
    QLabel* shared = new QLabel(MakeSharedEarthObserverText(otherEarthLights), &inoutGroup);
    shared->setObjectName(QStringLiteral("worldEarthSharedObserver"));
    shared->setWordWrap(true);
    foundation::int32 timeRow = 0;
    QFormLayout::ItemRole timeRole = QFormLayout::FieldRole;
    inoutRows.getWidgetPosition(timeOrNull, &timeRow, &timeRole);
    inoutRows.insertRow(timeRow, shared);
    celestialRows.append({WorldCelestialFieldGroup::Earth, shared});
    QLabel* calculated = new QLabel(&inoutGroup);
    calculated->setObjectName(QStringLiteral("worldEarthComputedPhotometry"));
    calculated->setWordWrap(true);
    calculated->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    inoutRows.addRow(calculated);
    QWidget* intensityOrNull = fields.value(FieldKey(component, QStringLiteral("intensity")));
    QWidget* redOrNull = fields.value(FieldKey(component, QStringLiteral("r")));
    const auto updatePhotometry = [calculated,
                                   manualOrNull,
                                   timeOrNull,
                                   latitudeOrNull,
                                   longitudeOrNull,
                                   driverOrNull,
                                   kindOrNull,
                                   roleOrNull,
                                   intensityOrNull,
                                   redOrNull,
                                   &inoutRows,
                                   &inoutGroup]() {
        foundation::float64 latitude = 0;
        foundation::float64 longitude = 0;
        const bool isLatitudeValid = TryParseEarthCoordinate(*latitudeOrNull, latitude);
        const bool isLongitudeValid = TryParseEarthCoordinate(*longitudeOrNull, longitude);
        const QJsonObject light{{QStringLiteral("kind"), kindOrNull->currentData().toString()},
                                {WORLD_CELESTIAL_ROLE, roleOrNull->currentData().toString()},
                                {WORLD_CELESTIAL_DRIVER, driverOrNull->currentData().toString()},
                                {WORLD_CELESTIAL_TIME, timeOrNull->GetDaysSinceEpoch()},
                                {WORLD_CELESTIAL_LATITUDE, latitude},
                                {WORLD_CELESTIAL_LONGITUDE, longitude}};
        const bool hasEarth = IsWorldEarthLight(light);
        const bool isAutomatic = hasEarth == true && manualOrNull->isChecked() == false;
        for (QWidget* fieldOrNull : {intensityOrNull, redOrNull})
        {
            if (fieldOrNull != nullptr)
            {
                GetFormRowWidget(inoutRows, fieldOrNull)->setEnabled(isAutomatic == false);
            }
        }
        inoutRows.setRowVisible(calculated, isAutomatic);
        if (isAutomatic == false)
        {
            return;
        }
        gameplay::world::EarthCelestialLighting sample;
        if (isLatitudeValid == false || isLongitudeValid == false || TrySampleWorldEarthLight(light, sample) == false)
        {
            calculated->setText(QStringLiteral("Enter a valid Earth date and observer location."));
            return;
        }
        namespace math = foundation::math;
        constexpr math::Vector3 LUMINANCE_WEIGHTS{0.2126F, 0.7152F, 0.0722F}; // Linear Rec. 709 Y.
        constexpr foundation::int32 SIGNIFICANT_DIGITS = 4;
        const math::Vector3 illuminance = sample.GroundIlluminance;
        const foundation::float32 lux = math::Dot(illuminance, LUMINANCE_WEIGHTS);
        const foundation::float32 peak = math::Max(illuminance.X, math::Max(illuminance.Y, illuminance.Z));
        const math::Vector3 colour = peak > 0 ? illuminance / peak : math::Vector3{1, 1, 1};
        const foundation::float32 diameterDegrees = math::RadiansToDegrees(2 * sample.AngularRadiusRadians);
        calculated->setText(
            QStringLiteral("Calculated Earth light\n%1 lx at sea level · %2° diameter\nLinear RGB %3, %4, %5")
                .arg(QString::number(static_cast<foundation::float64>(lux), 'g', SIGNIFICANT_DIGITS),
                     QString::number(static_cast<foundation::float64>(diameterDegrees), 'g', SIGNIFICANT_DIGITS),
                     QString::number(static_cast<foundation::float64>(colour.X), 'g', SIGNIFICANT_DIGITS),
                     QString::number(static_cast<foundation::float64>(colour.Y), 'g', SIGNIFICANT_DIGITS),
                     QString::number(static_cast<foundation::float64>(colour.Z), 'g', SIGNIFICANT_DIGITS)));
        inoutGroup.setMinimumHeight(inoutRows.totalHeightForWidth(WORLD_PROPERTY_LAYOUT_WIDTH));
    };
    QObject::connect(manualOrNull, &QCheckBox::toggled, calculated, updatePhotometry);
    QObject::connect(timeOrNull, &WorldEarthTimeField::Edited, calculated, updatePhotometry);
    QObject::connect(latitudeOrNull, &QLineEdit::textChanged, calculated, updatePhotometry);
    QObject::connect(longitudeOrNull, &QLineEdit::textChanged, calculated, updatePhotometry);
    const auto updateRows =
        [&inoutGroup, &inoutRows, kindOrNull, roleOrNull, driverOrNull, celestialRows, updatePhotometry]() {
            const bool isDirectional = kindOrNull->currentData().toString() == QStringLiteral("directional");
            const bool hasDriver =
                isDirectional == true && roleOrNull->currentData().toString() == WORLD_CELESTIAL_DYNAMIC;
            const QString driver = driverOrNull->currentData().toString();
            const bool hasObserver = hasDriver == true && driver != WORLD_CELESTIAL_AUTHORED;
            const bool hasOrbit = hasObserver == true && driver == WORLD_CELESTIAL_ORBIT;
            const bool hasEarth = hasObserver == true && hasOrbit == false;
            for (const CelestialRow& row : celestialRows)
            {
                const bool isVisible = (row.Group == WorldCelestialFieldGroup::Role && isDirectional == true) ||
                                       (row.Group == WorldCelestialFieldGroup::Driver && hasDriver == true) ||
                                       (row.Group == WorldCelestialFieldGroup::Observer && hasObserver == true) ||
                                       (row.Group == WorldCelestialFieldGroup::Earth && hasEarth == true) ||
                                       (row.Group == WorldCelestialFieldGroup::Orbit && hasOrbit == true);
                inoutRows.setRowVisible(GetFormRowWidget(inoutRows, row.Field), isVisible);
            }
            updatePhotometry();
            inoutGroup.setMinimumHeight(inoutRows.totalHeightForWidth(WORLD_PROPERTY_LAYOUT_WIDTH));
        };
    QObject::connect(kindOrNull, &QComboBox::currentIndexChanged, roleOrNull, updateRows);
    QObject::connect(roleOrNull, &QComboBox::currentIndexChanged, roleOrNull, updateRows);
    QObject::connect(driverOrNull, &QComboBox::currentIndexChanged, roleOrNull, updateRows);
    updateRows();
}
/// Keep a Properties group tall enough for its visible rows. A form without a visible word-wrapped row has no
/// height for width, so it reports -1 and its size hint gives the height instead.
void FitInspectorGroupHeight(QWidget& inoutGroup, const QFormLayout& rows)
{
    const foundation::int32 height = rows.totalHeightForWidth(WORLD_PROPERTY_LAYOUT_WIDTH);
    inoutGroup.setMinimumHeight(height >= 0 ? height : rows.totalSizeHint().height());
}
/// Show which Earth date and place drive the Atmosphere's night sky, and hide the Sun disk size while the
/// linked Sun's Earth preset supplies its own. The cloud layer's fields show only while the layer is ticked.
void ConfigureAtmosphereFields(QWidget& inoutGroup,
                               QFormLayout& inoutRows,
                               const QMap<QString, QWidget*>& fields,
                               const WorldDocument& world)
{
    const QString component = GetWorldAtmosphereComponentId();
    QComboBox* sunOrNull = qobject_cast<QComboBox*>(fields.value(FieldKey(component, QStringLiteral("sun"))));
    QComboBox* moonOrNull = qobject_cast<QComboBox*>(fields.value(FieldKey(component, QStringLiteral("moon"))));
    QWidget* radiusOrNull = fields.value(FieldKey(component, QStringLiteral("solarRadius")));
    if (sunOrNull == nullptr || moonOrNull == nullptr || radiusOrNull == nullptr)
    {
        return;
    }
    QLabel* sky = new QLabel(&inoutGroup);
    sky->setObjectName(QStringLiteral("worldAtmosphereEarthObserver"));
    sky->setWordWrap(true);
    sky->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    inoutRows.addRow(sky);
    const auto getLight = [&world](const QComboBox& selector) {
        return world.Entity(selector.currentData().toString())
            .value(QStringLiteral("components"))
            .toObject()
            .value(QStringLiteral("light"))
            .toObject();
    };
    const auto update = [&inoutGroup, &inoutRows, &world, sunOrNull, moonOrNull, radiusOrNull, sky, getLight]() {
        const QJsonObject sun = getLight(*sunOrNull);
        const QJsonObject moon = getLight(*moonOrNull);
        const bool isEarthSun = IsWorldEarthLight(sun);
        inoutRows.setRowVisible(GetFormRowWidget(inoutRows, radiusOrNull),
                                sunOrNull->currentData().toString().isEmpty() == false && isEarthSun == false);
        const QJsonObject earth = isEarthSun == true ? sun : moon;
        const bool hasEarth = isEarthSun == true || IsWorldEarthLight(moon) == true;
        inoutRows.setRowVisible(sky, hasEarth);
        if (hasEarth == true)
        {
            const QJsonObject observer = MakeWorldLightValues(earth, world.Draft());
            sky->setText(
                QStringLiteral("Night sky: %1 at %2°, %3°. Change the World's Earth date, time and "
                               "location on any Earth Sun or Earth Moon light.")
                    .arg(WorldEarthTimeField::FormatDaysSinceEpoch(observer.value(WORLD_CELESTIAL_TIME).toDouble()),
                         FormatInspectorNumber(observer.value(WORLD_CELESTIAL_LATITUDE).toDouble()),
                         FormatInspectorNumber(observer.value(WORLD_CELESTIAL_LONGITUDE).toDouble())));
        }
        FitInspectorGroupHeight(inoutGroup, inoutRows);
    };
    QObject::connect(sunOrNull, &QComboBox::currentIndexChanged, sky, update);
    QObject::connect(moonOrNull, &QComboBox::currentIndexChanged, sky, update);
    update();
    const auto connectLayerFields = [&](const QString& toggle, const QString& propertyPrefix) {
        QCheckBox* enabledOrNull = qobject_cast<QCheckBox*>(fields.value(FieldKey(component, toggle)));
        if (enabledOrNull == nullptr)
        {
            return;
        }
        QList<QWidget*> layerRows;
        const QString prefix = FieldKey(component, propertyPrefix);
        for (const QString& key : fields.keys())
        {
            QWidget* field = fields.value(key);
            if (key.startsWith(prefix) == true && field != enabledOrNull)
            {
                layerRows.append(GetFormRowWidget(inoutRows, field));
            }
        }
        const auto updateLayer = [&inoutGroup, &inoutRows, layerRows, enabledOrNull]() {
            for (QWidget* row : layerRows)
            {
                inoutRows.setRowVisible(row, enabledOrNull->isChecked());
            }
            FitInspectorGroupHeight(inoutGroup, inoutRows);
        };
        QObject::connect(enabledOrNull, &QCheckBox::toggled, enabledOrNull, updateLayer);
        updateLayer();
    };
    connectLayerFields(QStringLiteral("clouds"), QStringLiteral("cloud"));
    connectLayerFields(QStringLiteral("aurora"), QStringLiteral("aurora"));
}
QString Display(const QJsonValue& value)
{
    if (value.isDouble())
    {
        return FormatInspectorNumber(value.toDouble());
    }
    return value.toString();
}
/// A Transform axis as its one-line vector row shows it (FormatCompactInspectorNumber).
QString DisplayCompact(const QJsonValue& value)
{
    if (value.isDouble())
    {
        return FormatCompactInspectorNumber(value.toDouble());
    }
    return value.toString();
}
/// Shows a Transform axis compactly in field, keeping every stored digit in its tooltip below tooltip.
void ShowCompactNumber(QLineEdit& inoutField, const QJsonValue& value, const QString& tooltip)
{
    MarkCompactNumberField(inoutField);
    inoutField.setText(DisplayCompact(value));
    QString text = tooltip;
    if (value.isDouble() == true && FormatStoredNumber(value.toDouble()) != inoutField.text() &&
        text.contains(QStringLiteral("Stored value:")) == false)
    {
        text += (text.isEmpty() == true ? QString() : QStringLiteral("\n")) +
                QStringLiteral("Stored value: %1").arg(FormatStoredNumber(value.toDouble()));
    }
    inoutField.setToolTip(text);
}
/// Whether field still shows value as the inspector put it there, so Apply keeps the stored number exactly.
bool IsShownUnchanged(const QLineEdit& field, const QJsonValue& value)
{
    // A user can deliberately type the rounded display text as a new exact value.
    return field.text() == Display(value) || (IsCompactNumberField(field) == true && field.isModified() == false &&
                                              field.text() == DisplayCompact(value));
}
/// Editor preference holding the Play mode; project data never records it.
[[nodiscard]] LUDUS_INLINE QString GetPlayModeKey()
{
    return QStringLiteral("play/mode");
}
[[nodiscard]] LUDUS_INLINE QString GetViewportPlayModeValue()
{
    return QStringLiteral("viewport");
}
[[nodiscard]] LUDUS_INLINE QString GetSeparateWindowPlayModeValue()
{
    return QStringLiteral("window");
}
/// What the World document is for; the path label's tooltip, below the full path.
QString GetWorldIntroduction()
{
    return QStringLiteral("Create or open a world, import a scene, and edit placement and components together. "
                          "Projects may supply authoring/world.schema.json for gameplay fields. Runtime binding "
                          "belongs to the game.");
}
/// Name the project materials that a failed scene operation identifies only by resource ID. A missing provider no
/// longer has a catalog record to read its name from, so take the name from the last presented World, whose slots
/// still draw that material.
QString NameProjectMaterials(const QString& message, const QJsonObject& presentedLevel, const RenderScene& presented)
{
    const QString prefix = QStringLiteral("The project material ");
    if (message.contains(prefix + QStringLiteral("material/")) == false)
    {
        return message;
    }
    QString named = message;
    for (const QJsonValue value : presentedLevel.value(QStringLiteral("objects")).toArray())
    {
        const QJsonObject object = value.toObject();
        const QString resource =
            object.value(QStringLiteral("project_brdf")).toObject().value(QStringLiteral("material")).toString();
        const resources::SceneMaterial* materialOrNull =
            resource.isEmpty() == true || named.contains(prefix + resource) == false
                ? nullptr
                : GetSceneObjectMaterialOrNull(presented, object.value(QStringLiteral("id")).toString());
        if (materialOrNull == nullptr)
        {
            continue;
        }
        const std::string_view name = materialOrNull->Name.View();
        named.replace(prefix + resource,
                      QStringLiteral("%1'%2' (%3)")
                          .arg(prefix, QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size())), resource));
    }
    return named;
}
/// The one "Convert to" control the material presets of a slot share. The first preset a slot offers creates the row:
/// a button that opens a menu naming the slot's current model above the presets, so six presets take one row of the
/// Material group instead of six full-width buttons.
QMenu& GetMaterialPresetMenu(QFormLayout& inoutRows, const resources::SceneMaterial& material)
{
    QWidget* group = inoutRows.parentWidget();
    QPushButton* existingOrNull = group->findChild<QPushButton*>(QStringLiteral("worldMaterialPresets"));
    if (existingOrNull != nullptr)
    {
        return *existingOrNull->menu();
    }
    QPushButton* button = new QPushButton(QStringLiteral("Choose preset"), group);
    button->setObjectName(QStringLiteral("worldMaterialPresets"));
    button->setToolTip(QStringLiteral("Convert this slot to a material preset."));
    QMenu* menu = new QMenu(button);
    menu->setObjectName(QStringLiteral("worldMaterialPresetMenu"));
    menu->setToolTipsVisible(true);
    QAction* current =
        menu->addAction(QStringLiteral("Current model: %1").arg(DescribeMaterialModel(material.Scattering.Model)));
    current->setEnabled(false);
    menu->addSeparator();
    button->setMenu(menu);
    AddInspectorRow(inoutRows, QStringLiteral("Convert to"), *button);
    return *menu;
}
/// The id and words of one material preset.
struct MaterialPresetWords
{
    QString ObjectName;
    QString Text;
    QString ToolTip;
};
/// Add one preset to the slot's "Convert to" menu. The action keeps the id and the words the button it replaces had.
QAction&
AddMaterialPreset(QFormLayout& inoutRows, const resources::SceneMaterial& material, const MaterialPresetWords& words)
{
    QMenu& menu = GetMaterialPresetMenu(inoutRows, material);
    QAction* action = menu.addAction(words.Text);
    action->setObjectName(words.ObjectName);
    action->setToolTip(words.ToolTip);
    return *action;
}
} // namespace
WorldWorkspace::WorldWorkspace(QWidget* parent) : WorldWorkspace(ToolingPaths{}, parent) {}
WorldWorkspace::WorldWorkspace(const ToolingPaths& tooling, QWidget* parent)
    : QWidget(parent), mSaveWriter(&GetDefaultSaveWriter()),
      mExploreFirstPersonButton(new QPushButton(QStringLiteral("Explore as Player"), this))
{
    setObjectName(QStringLiteral("worldWorkspace"));
    auto* layout = new QVBoxLayout(this);
    // Everything above the viewport shares one container, so focusing the viewport hides it
    // without disturbing the visibility each control derives from the document.
    mHeader = new QWidget(this);
    mHeader->setObjectName(QStringLiteral("worldHeader"));
    QVBoxLayout* header = new QVBoxLayout(mHeader);
    header->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(mHeader);

    QFrame* openProblem = new QFrame(this);
    openProblem->setObjectName(QStringLiteral("worldOpenProblem"));
    openProblem->setFrameShape(QFrame::StyledPanel);
    mOpenProblem = openProblem;
    QVBoxLayout* problemLayout = new QVBoxLayout(openProblem);
    problemLayout->setSpacing(design::SPACING_SMALL);
    mOpenProblemText = new QLabel(openProblem);
    mOpenProblemText->setObjectName(QStringLiteral("worldOpenProblemText"));
    mOpenProblemText->setTextFormat(Qt::PlainText);
    mOpenProblemText->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    mOpenProblemText->setWordWrap(true);
    problemLayout->addWidget(mOpenProblemText);
    QHBoxLayout* problemActions = new QHBoxLayout;
    mRetryOpen = new QPushButton(GetEditorIcon(EditorIcon::Error), QStringLiteral("Retry open"), openProblem);
    mRetryOpen->setObjectName(QStringLiteral("worldRetryOpen"));
    problemActions->addWidget(mRetryOpen);
    QPushButton* chooseAnother = new QPushButton(QStringLiteral("Choose another World…"), openProblem);
    chooseAnother->setObjectName(QStringLiteral("worldChooseAnother"));
    problemActions->addWidget(chooseAnother);
    problemActions->addStretch();
    problemLayout->addLayout(problemActions);
    layout->addWidget(openProblem);
    openProblem->hide();
    connect(mRetryOpen, &QPushButton::clicked, this, [this]() {
        const QString path = mFailedOpenPath;
        if (path.isEmpty() == false)
        {
            static_cast<void>(Open(path));
        }
    });
#if defined(Q_OS_WASM)
    // The browser note says where Worlds live; it stays visible instead of a tooltip.
    QLabel* intro = new QLabel(this);
    intro->setWordWrap(true);
    intro->setToolTip(GetWorldIntroduction());
    header->addWidget(intro);
#endif
    // One row: the open document's path, its World and Viewport menus, then the commands that apply now. Creating,
    // opening and importing are occasional, so they share the World menu instead of three buttons that competed with
    // the viewport below; the buttons stay as hidden widgets the menu presses, so automation and tests that name them
    // keep working. Rarely available commands (Restore Recovery, Cancel scene operation, Play This World) appear only
    // while they apply.
    // A narrow row shortens the breadcrumb's folders first and keeps the name at its end, and the label keeps a
    // readable minimum. The commands then keep their whole labels and wrap onto a second row instead of shrinking
    // until a label is clipped; the row only grows taller.
    FlowLayout* files = new FlowLayout(nullptr, design::SPACING_SMALL);
    files->SetKeepsNaturalWidths(true);
    files->SetCentresItemsVertically(true);
    ElidedLabel* breadcrumb = new ElidedLabel(QString(), this);
    breadcrumb->SetIsFlexibleWidth(true);
    breadcrumb->SetBreadcrumb(WORLD_BREADCRUMB_SEPARATOR.toString(), WORLD_UNSAVED_MARK.toString());
    PathLabel_ = breadcrumb;
    PathLabel_->setObjectName(QStringLiteral("worldPath"));
    PathLabel_->setTextFormat(Qt::PlainText);
    PathLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    files->addWidget(PathLabel_);
    files->SetFlexibleWidget(PathLabel_);
    QToolButton* worldMenuButton = new QToolButton(this);
    worldMenuButton->setObjectName(QStringLiteral("worldFileMenu"));
    worldMenuButton->setText(QStringLiteral("World"));
    worldMenuButton->setAccessibleName(QStringLiteral("World file commands"));
    worldMenuButton->setToolTip(QStringLiteral("Create, open or import a World. Save is in the File menu (Ctrl+S)."));
    worldMenuButton->setPopupMode(QToolButton::InstantPopup);
    worldMenuButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    worldMenuButton->setAutoRaise(true);
    QMenu* worldMenu = new QMenu(worldMenuButton);
    worldMenu->setObjectName(QStringLiteral("worldFileMenuItems"));
    worldMenu->setToolTipsVisible(true);
    worldMenuButton->setMenu(worldMenu);
    files->addWidget(worldMenuButton);
    const auto compact = [](QPushButton* button) {
        button->setProperty("density", QStringLiteral("compact"));
        return button;
    };
    QPushButton* create = compact(new QPushButton(QStringLiteral("New World…"), this));
    create->setObjectName(QStringLiteral("worldNew"));
    QPushButton* open = compact(new QPushButton(QStringLiteral("Open World…"), this));
    open->setObjectName(QStringLiteral("worldOpen"));
    Recovery_ = compact(new QPushButton(QStringLiteral("Restore Recovery"), this));
    Recovery_->setObjectName(QStringLiteral("worldRecover"));
    Recovery_->setToolTip(QStringLiteral("Replace the open World with the unsaved edits recovered after the editor "
                                         "stopped unexpectedly. Undo restores the saved World."));
    create->setToolTip(QStringLiteral("Create an empty World file in this project and open it."));
    open->setToolTip(QStringLiteral("Open another World file from this project."));
    files->addWidget(Recovery_);
    Import_ = compact(new QPushButton(QStringLiteral("Import scene…"), this));
    Import_->setObjectName(QStringLiteral("worldImportScene"));
    Import_->setToolTip(QStringLiteral("Preview a PBRT, glTF, OBJ or Ludus scene, then import it into this World."));
    // The menu presses the hidden buttons, so each command keeps its one implementation and its enabled state.
    for (QPushButton* button : {create, open, Import_})
    {
        button->hide();
        QAction* action = worldMenu->addAction(button->text());
        action->setObjectName(button->objectName() + QStringLiteral("Action"));
        action->setToolTip(button->toolTip());
        if (button == Import_)
        {
            worldMenu->insertSeparator(action);
        }
#if defined(Q_OS_WASM)
        // The browser's import button holds a menu of sources; the World menu shows it as a submenu instead.
        if (button == Import_)
        {
            continue;
        }
#endif
        connect(action, &QAction::triggered, button, &QPushButton::click);
    }
    connect(worldMenu, &QMenu::aboutToShow, this, [worldMenu, create, open, this]() {
        for (QAction* action : worldMenu->actions())
        {
            for (const QPushButton* button : {create, open, Import_})
            {
                if (action->objectName() == button->objectName() + QStringLiteral("Action"))
                {
                    action->setEnabled(button->isEnabled());
                }
            }
        }
    });
    // Reimport lists the World's imports when the menu opens, so it always reflects the accepted scene.
    QMenu* reimportMenu = new QMenu(QStringLiteral("Reimport scene"), worldMenu);
    reimportMenu->setObjectName(QStringLiteral("worldReimportSceneMenu"));
    reimportMenu->setToolTipsVisible(true);
    QAction* reimportAction = worldMenu->addMenu(reimportMenu);
    reimportAction->setObjectName(QStringLiteral("worldReimportSceneAction"));
    reimportAction->setToolTip(QStringLiteral("Preview an imported scene again from its source, starting from the "
                                              "import options stored with it."));
    connect(worldMenu, &QMenu::aboutToShow, this, [this, reimportAction]() {
        reimportAction->setEnabled(Import_->isEnabled() == true && Scene_->ImportSources().isEmpty() == false);
    });
    connect(reimportMenu, &QMenu::aboutToShow, this, [this, reimportMenu]() { populateReimportMenu(*reimportMenu); });
#if !defined(Q_OS_WASM)
    QAction* cookCells = worldMenu->addAction(QStringLiteral("Cook World Cells…"));
    cookCells->setObjectName(QStringLiteral("worldCookCells"));
    cookCells->setToolTip(QStringLiteral("Divide this World into the cells that open-world streaming loads, and show "
                                         "what changed since the previous cook."));
    connect(cookCells, &QAction::triggered, this, &WorldWorkspace::cookWorldCells);
    connect(worldMenu, &QMenu::aboutToShow, this, [this, cookCells]() {
        cookCells->setEnabled(Document_.Loaded() == true && Document_.HasBuiltInSchema() == true);
    });
#endif
    // Render Graphs: which project graphs this World can select (WB2). The choices live in Project Settings.
    QMenu* graphsMenu = new QMenu(QStringLiteral("Render Graphs"), worldMenu);
    graphsMenu->setObjectName(QStringLiteral("worldRenderGraphsMenu"));
    graphsMenu->setToolTipsVisible(true);
    QAction* graphsAction = worldMenu->addMenu(graphsMenu);
    graphsAction->setObjectName(QStringLiteral("worldRenderGraphsAction"));
    graphsAction->setToolTip(QStringLiteral("Choose which project render graphs this World can select and starts "
                                            "with. The choices are saved with Project Settings."));
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): objectName, label, then tool tip
    const auto addGraphCommand = [this, graphsMenu](const QString& name,
                                                    const QString& text,
                                                    const QString& toolTip,
                                                    WorldGraphBindingCommand command) {
        QAction* action = graphsMenu->addAction(text);
        action->setObjectName(name);
        action->setToolTip(toolTip);
        connect(action, &QAction::triggered, this, [this, command]() { Q_EMIT GraphBindingsRequested(command); });
    };
    addGraphCommand(QStringLiteral("worldCustomizeGraphBindings"),
                    QStringLiteral("Customize for this World"),
                    QStringLiteral("Give this World its own render graph choices, starting as a copy of the shared "
                                   "ones, and edit them in Project Settings."),
                    WorldGraphBindingCommand::Customize);
    addGraphCommand(QStringLiteral("worldUseSharedGraphChoices"),
                    QStringLiteral("Use Shared Choices"),
                    QStringLiteral("Remove this World's own render graph choices so it inherits the shared ones."),
                    WorldGraphBindingCommand::UseShared);
    addGraphCommand(QStringLiteral("worldShowGraphBindings"),
                    QStringLiteral("Show Graph Bindings"),
                    QStringLiteral("Show the render graphs this World can select in Project Settings."),
                    WorldGraphBindingCommand::Show);
    CancelScene_ = compact(new QPushButton(QStringLiteral("Cancel scene operation"), this));
    CancelScene_->setObjectName(QStringLiteral("worldCancelScene"));
    // It shows for the length of every scene operation. While it is hidden it takes no room, so the viewport keeps
    // the height; the row wraps only while the command itself needs another row.
    files->addWidget(CancelScene_);
    connect(CancelScene_, &QPushButton::clicked, this, [this]() {
        Scene_->CancelOperation();
        // The Level status label is hidden inside the World workspace; mirror the cancel state here.
        Changed(Scene_->StatusText());
    });
#if defined(Q_OS_WASM)
    // Browser: a scene folder is read in place; single files and .zip archives are copied into MEMFS.
    // Either way the scene is then cooked in process.
    QMenu* importChoices = new QMenu(Import_);
    const auto importBrowserScene = [this](bool isFolder) {
        OpenBrowserSceneImport(this, isFolder, [this](const QString& source) {
            mReimportId.clear();
            (void)PreviewImportScene(source);
        });
    };
    connect(importChoices->addAction(QStringLiteral("Scene folder…")),
            &QAction::triggered,
            this,
            [importBrowserScene]() { importBrowserScene(true); });
    connect(importChoices->addAction(QStringLiteral("Scene files or .zip…")),
            &QAction::triggered,
            this,
            [importBrowserScene]() { importBrowserScene(false); });
    Import_->setMenu(importChoices);
    worldMenu->findChild<QAction*>(QStringLiteral("worldImportSceneAction"))->setMenu(importChoices);
#else
    connect(Import_, &QPushButton::clicked, this, [this]() {
        const QString source = QFileDialog::getOpenFileName(
            this,
            QStringLiteral("Import scene"),
            {},
            QStringLiteral("Scenes (*.pbrt *.gltf *.glb *.obj *.luscene.json *.vox *.luvox.json);;PBRT v4 "
                           "(*.pbrt);;glTF 2.0 (*.gltf *.glb);;Wavefront OBJ "
                           "(*.obj);;Ludus scene (*.luscene.json);;Voxels "
                           "(*.vox *.luvox.json)"));
        if (source.isEmpty() == false)
        {
            mReimportId.clear();
            (void)PreviewImportScene(source);
        }
    });
#endif
    // Named for what it plays: this open World, with its applied edits. The main toolbar's Play plays the project's
    // Starting World instead, and Build and Launch runs the built game outside the editor.
    PlayButton_ = compact(new QPushButton(QStringLiteral("Play This World"), this));
    PlayButton_->setObjectName(QStringLiteral("worldPlay"));
    PlayButton_->setIcon(GetEditorIcon(EditorIcon::Play));
    PlayButton_->setToolTip(QStringLiteral("Play this World from its latest applied snapshot (including unsaved "
                                           "edits), in the viewport or a separate window as chosen beside it. Play on "
                                           "the main toolbar plays the project's Starting World; Build and Launch "
                                           "runs the built game outside the editor."));
    files->addWidget(PlayButton_);
    connect(PlayButton_, &QPushButton::clicked, this, [this]() { Q_EMIT PlayActionRequested(GetPlayMode()); });
    mPlayModeBox = new QComboBox(this);
    mPlayModeBox->setObjectName(QStringLiteral("worldPlayMode"));
    mPlayModeBox->setAccessibleName(QStringLiteral("Play mode"));
    // Belongs to Play This World, so it reads as a quiet option of that button rather than a command of its own.
    mPlayModeBox->setProperty("visualRole", QStringLiteral("ghost"));
    mPlayModeBox->setToolTip(QStringLiteral("Where Play This World opens the game. The choice is an editor "
                                            "preference and applies to the next Play."));
    mPlayModeBox->addItem(QStringLiteral("In viewport"), static_cast<int>(PlayMode::InViewport));
    mPlayModeBox->addItem(QStringLiteral("In separate window"), static_cast<int>(PlayMode::SeparateWindow));
    const bool isSeparateWindowSaved =
        QSettings().value(GetPlayModeKey()).toString() == GetSeparateWindowPlayModeValue();
    mPlayModeBox->setCurrentIndex(mPlayModeBox->findData(
        static_cast<int>(isSeparateWindowSaved == true ? PlayMode::SeparateWindow : PlayMode::InViewport)));
    files->addWidget(mPlayModeBox);
    connect(mPlayModeBox, &QComboBox::activated, this, [this]() {
        SetPlayMode(static_cast<PlayMode>(mPlayModeBox->currentData().toInt()));
    });
    mPlayUnavailableLabel = new QLabel(this);
    mPlayUnavailableLabel->setObjectName(QStringLiteral("worldPlayUnavailable"));
    mPlayUnavailableLabel->setTextFormat(Qt::PlainText);
    mPlayUnavailableLabel->setWordWrap(true);
    mPlayUnavailableLabel->hide();
    QHBoxLayout* playNotice = new QHBoxLayout;
    playNotice->addWidget(mPlayUnavailableLabel, 1);
    mPlayElsewhereButton = new QPushButton(QStringLiteral("Play in a separate window"), this);
    mPlayElsewhereButton->setObjectName(QStringLiteral("worldPlayElsewhere"));
    mPlayElsewhereButton->setToolTip(QStringLiteral("Open the game in its own window this time. The Play mode "
                                                    "preference is unchanged."));
    mPlayElsewhereButton->hide();
    playNotice->addWidget(mPlayElsewhereButton);
    connect(mPlayElsewhereButton, &QPushButton::clicked, this, [this]() {
        Q_EMIT PlayActionRequested(PlayMode::SeparateWindow);
    });
    mImportReportToggleOrNull = new QToolButton(this);
    mImportReportToggleOrNull->setObjectName(QStringLiteral("worldImportReportToggle"));
    mImportReportToggleOrNull->setText(QStringLiteral("Import report"));
    mImportReportToggleOrNull->setCheckable(true);
    mImportReportToggleOrNull->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    // A pressed toggle with the report icon, not a disclosure arrow: the report opens below the header row.
    mImportReportToggleOrNull->setIcon(GetEditorIcon(EditorIcon::Information));
    mImportReportToggleOrNull->setAutoRaise(true);
    mImportReportToggleOrNull->setToolTip(QStringLiteral("Show or hide what the last scene import reported."));
    mImportReportToggleOrNull->hide();
    files->addWidget(mImportReportToggleOrNull);
    header->addLayout(files);
    header->addLayout(playNotice);
    initializeSequenceTimeline(*files, *header);
    QHBoxLayout* previewRow = new QHBoxLayout;
    ImportPreview_ = new QPlainTextEdit(this);
    ImportPreview_->setObjectName(QStringLiteral("worldImportPreview"));
    ImportPreview_->setAccessibleName(QStringLiteral("Import preview"));
    ImportPreview_->setReadOnly(true);
    ImportPreview_->setMaximumHeight(160);
    ImportPreview_->hide();
    ConfirmImport_ = new QPushButton(QStringLiteral("Import previewed scene"), this);
    ConfirmImport_->setObjectName(QStringLiteral("worldImportConfirm"));
    ConfirmImport_->hide();
    DiscardImport_ = new QPushButton(QStringLiteral("Discard preview"), this);
    DiscardImport_->setObjectName(QStringLiteral("worldImportDiscard"));
    DiscardImport_->hide();
    QVBoxLayout* previewActions = new QVBoxLayout;
    mChooseImportEnvironmentOrNull = new QPushButton(QStringLiteral("Choose environment…"), this);
    mChooseImportEnvironmentOrNull->setObjectName(QStringLiteral("worldImportEnvironment"));
    mChooseImportEnvironmentOrNull->setToolTip(
        QStringLiteral("Use a latitude/longitude lighting image inside the scene's source folder."));
    mChooseImportEnvironmentOrNull->hide();
    mClearImportEnvironmentOrNull = new QPushButton(QStringLiteral("Use source lighting"), this);
    mClearImportEnvironmentOrNull->setObjectName(QStringLiteral("worldImportSourceLighting"));
    mClearImportEnvironmentOrNull->hide();
    connect(mChooseImportEnvironmentOrNull, &QPushButton::clicked, this, [this]() {
        const QString source = PreviewedSource_;
        const QString environment = QFileDialog::getOpenFileName(
            this,
            QStringLiteral("Choose lighting environment"),
            QFileInfo(source).absolutePath(),
            QStringLiteral("Lighting images (*.hdr *.exr *.pfm *.png *.jpg *.jpeg *.tga)"));
        if (environment.isEmpty() == false)
        {
            (void)PreviewImportScene(source, environment);
        }
    });
    connect(mClearImportEnvironmentOrNull, &QPushButton::clicked, this, [this]() {
        const QString source = PreviewedSource_;
        (void)PreviewImportScene(source);
    });
    previewActions->addWidget(mChooseImportEnvironmentOrNull);
    previewActions->addWidget(mClearImportEnvironmentOrNull);
    previewActions->addWidget(ConfirmImport_);
    previewActions->addWidget(DiscardImport_);
    previewActions->addStretch();
    previewRow->addWidget(ImportPreview_, 1);
    previewRow->addLayout(previewActions);
    header->addLayout(previewRow);
    connect(ConfirmImport_, &QPushButton::clicked, this, [this]() { (void)ConfirmImportPreview(); });
    connect(DiscardImport_, &QPushButton::clicked, this, [this]() {
        PreviewedSource_.clear();
        mReimportId.clear();
        ShowImportPreview(false);
        Changed(QStringLiteral("Import preview discarded; nothing was written."));
    });
    ImportReport_ = new QPlainTextEdit(this);
    ImportReport_->setObjectName(QStringLiteral("worldImportReport"));
    ImportReport_->setAccessibleName(QStringLiteral("Import report"));
    ImportReport_->setReadOnly(true);
    ImportReport_->setMinimumHeight(100);
    ImportReport_->setMaximumHeight(160);
    ImportReport_->hide();
    connect(mImportReportToggleOrNull, &QToolButton::toggled, this, [this](bool isExpanded) {
        ImportReport_->setVisible(isExpanded);
    });
    Render_ = new RenderPanel(this);
    header->addWidget(Render_);
    // The viewport's command menu reads after the World menu, on the row that already holds its commands.
    files->InsertWidget(files->IndexOfWidget(worldMenuButton) + 1, &Render_->GetViewportMenuButton());
    files->InsertWidget(files->IndexOfWidget(worldMenuButton) + 2, mExploreFirstPersonButton);
    connect(Render_, &RenderPanel::Starting, this, [this]() {
        updateShownRenderPreview(false);
        Q_EMIT PreviewStarting();
    });
    connect(Render_, &RenderPanel::TintRequested, this, &WorldWorkspace::PickTint);
    // On open the first light list precedes the bound viewport's asynchronous extraction.
    // Only the accepted World supplies the light binding and the locked bake participants.
    connect(Render_, &RenderPanel::Loaded, this, [this](bool isAccepted) {
        if (isAccepted == true && Document_.Draft().contains(QStringLiteral("scene")) == false &&
            Render_->IsPresentingWorld() == true)
        {
            restoreVoxelPreview();
            renderLights();
        }
        showHumanCookError(isAccepted == true ? QString() : Render_->GetLoadError());
    });
    // The viewport's pauses, Play states and failures reach the window's status bar like the World's own messages.
    connect(Render_, &RenderPanel::StatusAnnounced, this, &WorldWorkspace::StatusMessage);
    connect(Render_, &RenderPanel::PlayStateChanged, this, [this]() {
        // The game's images were refused after launch: Play ended, and the offer stands.
        if (Render_->IsPlaying() == false && Render_->GetPlayUnavailableReason().isEmpty() == false)
        {
            showPlayUnavailable(Render_->GetPlayUnavailableReason());
        }
        Q_EMIT PlayInViewportChanged();
    });
    auto* split = new QSplitter(this);
    Split_ = split;
    split->setObjectName(QStringLiteral("worldSplitter"));
    layout->addWidget(split, 1);
    // The column does not scroll as a whole: the entity list and the World lists share its height through the divider
    // below and each scrolls itself, so the first entity row is never half under the top edge.
    QWidget* left = new QWidget(split);
    mHierarchy = left;
    left->setObjectName(QStringLiteral("worldHierarchy"));
    left->setMinimumWidth(HIERARCHY_MINIMUM_WIDTH);
    QVBoxLayout* hierarchy = new QVBoxLayout(left);
    hierarchy->setContentsMargins(0, 0, 0, 0);
    // The divider lets the entity hierarchy and the World lists share the column's height.
    QSplitter* sections = new QSplitter(Qt::Vertical, left);
    mHierarchySectionsOrNull = sections;
    sections->setObjectName(QStringLiteral("worldHierarchySections"));
    sections->setChildrenCollapsible(false);
    hierarchy->addWidget(sections, 1);
    QWidget* entityColumn = new QWidget(sections);
    QVBoxLayout* entityLayout = new QVBoxLayout(entityColumn);
    entityLayout->setContentsMargins(0, 0, 0, 0);
    WorldEntityTree* entityTree = new WorldEntityTree(entityColumn);
    mEntities = entityTree;
    ConfigureItemSelection(*mEntities);
    mEntities->setHeaderHidden(true);
    mEntities->setExpandsOnDoubleClick(false);
    mEntities->setObjectName(QStringLiteral("worldEntities"));
    mEntities->setAccessibleName(QStringLiteral("World entities"));
    mEntities->setToolTip(QStringLiteral("Double-click a row or press F to frame it in the viewport. "
                                         "Right-click to add, rename, duplicate, hide or delete entities."));
    mEntities->setMinimumHeight(ENTITY_LIST_MINIMUM_HEIGHT);
    mEntitySearch = new WorldEntitySearch(*entityTree, entityColumn);
    // Search, its count, the type filter, Frame Selected and the add button share one row above the list.
    QHBoxLayout* searchRow = new QHBoxLayout;
    searchRow->setSpacing(design::SPACING_EXTRA_SMALL);
    searchRow->addWidget(mEntitySearch, 1);
    entityLayout->addLayout(searchRow);
    entityLayout->addWidget(mEntities, 1);
    mEntityMenu = new QMenu(this);
    mEntityMenu->setObjectName(QStringLiteral("worldEntityContextMenu"));
    // Framing and renaming lead the menu with their keys beside them, so the shortcuts are learnt from the menu. The
    // keys are the list's own (eventFilter, bindCommand): the actions' shortcuts are shown here, never bound twice.
    mFrameSelectedEntity =
        mEntityMenu->addAction(GetEditorIcon(EditorIcon::FrameAll), QStringLiteral("Frame Selected"));
    mFrameSelectedEntity->setObjectName(QStringLiteral("worldFrameSelected"));
    mFrameSelectedEntity->setShortcut(QKeySequence(Qt::Key_F));
    mFrameSelectedEntity->setShortcutContext(Qt::WidgetShortcut);
    mFrameSelectedEntity->setShortcutVisibleInContextMenu(true);
    mFrameSelectedEntity->setIconVisibleInMenu(false);
    mFrameSelectedEntity->setToolTip(QStringLiteral("Frame Selected (F): move the viewport camera to the selected "
                                                    "entity. Double-clicking its row does the same."));
    mShowRenderParticipation = mEntityMenu->addAction(QStringLiteral("Show Render Participation"));
    mShowRenderParticipation->setObjectName(QStringLiteral("worldShowRenderParticipation"));
    mShowRenderParticipation->setToolTip(QStringLiteral("Explain whether the drawing render graph shows this object, "
                                                        "lets it cast shadows and includes it in reflections."));
    mRenameEntity = mEntityMenu->addAction(QStringLiteral("Rename"));
    mRenameEntity->setObjectName(QStringLiteral("worldRename"));
    mRenameEntity->setShortcut(QKeySequence(Qt::Key_F2));
    mRenameEntity->setShortcutContext(Qt::WidgetShortcut);
    mRenameEntity->setShortcutVisibleInContextMenu(true);
    // The list handles the key itself, so this shortcut is only a label. A search or closed group limits both alike.
    QAction* selectAll = mEntityMenu->addAction(QStringLiteral("Select All"));
    selectAll->setObjectName(QStringLiteral("worldSelectAll"));
    selectAll->setShortcut(QKeySequence(QKeySequence::SelectAll));
    selectAll->setShortcutContext(Qt::WidgetShortcut);
    selectAll->setShortcutVisibleInContextMenu(true);
    connect(selectAll, &QAction::triggered, mEntities, &QTreeWidget::selectAll);
    connect(mEntityMenu, &QMenu::aboutToShow, selectAll, [this, selectAll]() {
        selectAll->setEnabled(mEntities->isEnabled() == true && mEntities->topLevelItemCount() > 0);
    });
    mEntityMenu->addSeparator();
    mAddEntity = mEntityMenu->addAction(QStringLiteral("Add Entity"));
    mAddEntity->setObjectName(QStringLiteral("worldAdd"));
    mDuplicateEntities = mEntityMenu->addAction(QStringLiteral("Duplicate"));
    mDuplicateEntities->setObjectName(QStringLiteral("worldDuplicate"));
    mToggleEntityVisibility = mEntityMenu->addAction(QStringLiteral("Hide"));
    mToggleEntityVisibility->setObjectName(QStringLiteral("worldToggleVisibility"));
    QMenu* transformParents = mEntityMenu->addMenu(tr("Set Parent (Keep World Pose)"));
    transformParents->setObjectName(QStringLiteral("worldTransformParents"));
    connect(mEntityMenu, &QMenu::aboutToShow, this, [this, transformParents]() {
        populateTransformParents(*transformParents);
    });
    mDeleteEntities = mEntityMenu->addAction(QStringLiteral("Delete"));
    mDeleteEntities->setObjectName(QStringLiteral("worldDelete"));
    mEntities->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(mEntities, &QWidget::customContextMenuRequested, this, [this](const QPoint& positionList) {
        const QTreeWidgetItem* itemOrNull = mEntities->itemAt(positionList);
        showEntityMenu(mEntities->viewport()->mapToGlobal(positionList),
                       itemOrNull == nullptr || itemOrNull->flags().testFlag(Qt::ItemIsSelectable) == false
                           ? QString()
                           : itemOrNull->data(0, Qt::UserRole).toString());
    });
    QToolButton* addObject = new QToolButton(entityColumn);
    mAddObjectButton = addObject;
    addObject->setObjectName(QStringLiteral("worldAddObject"));
    addObject->setText(QStringLiteral("Add World Preset"));
    addObject->setAccessibleName(addObject->text());
    addObject->setIcon(GetEditorIcon(EditorIcon::Add));
    addObject->setToolButtonStyle(Qt::ToolButtonIconOnly);
    addObject->setAutoRaise(true);
    addObject->setToolTip(QStringLiteral("Add World Preset"));
    addObject->setPopupMode(QToolButton::InstantPopup);
    QMenu* objectMenu = new QMenu(addObject->text(), addObject);
    mEntityMenu->addSeparator();
    mEntityMenu->addMenu(objectMenu);
    addObject->setMenu(objectMenu);
    // Presets exist only in a default World; a project schema adds entities from the context menu instead, so the
    // button and the submenu are hidden rather than offering a menu of disabled items (see Changed).
    // Frame Selected sits beside the list so the selected entity can be found in the viewport without a shortcut.
    QToolButton* frameSelected = new QToolButton(entityColumn);
    frameSelected->setObjectName(QStringLiteral("worldFrameSelectedButton"));
    frameSelected->setDefaultAction(mFrameSelectedEntity);
    frameSelected->setToolButtonStyle(Qt::ToolButtonIconOnly);
    frameSelected->setAutoRaise(true);
    frameSelected->setAccessibleName(QStringLiteral("Frame Selected"));
    searchRow->addWidget(frameSelected);
    searchRow->addWidget(addObject);
    mExploreFirstPersonButton->setObjectName(QStringLiteral("worldExploreFirstPerson"));
    mExploreFirstPersonButton->setToolTip(
        QStringLiteral("Hold the right mouse button to look, WASD to walk, Shift to run, and Space to jump. "
                       "Press Escape to return to the editor view."));
    mExploreFirstPersonButton->setProperty("density", QStringLiteral("compact"));
    mExploreFirstPersonButton->setIcon(GetEditorIcon(EditorIcon::Player));
    // Shown beside the Viewport menu only while a player is selected: the header row has room to spare, so showing
    // it moves neither the entity list nor the row that was clicked, and it reserves no blank band otherwise.
    mExploreFirstPersonButton->hide();
    connect(mExploreFirstPersonButton, &QPushButton::clicked, this, &WorldWorkspace::exploreFirstPerson);
    for (const QString& preset : {QStringLiteral("Hinge"),
                                  QStringLiteral("Cube"),
                                  QStringLiteral("Plane"),
                                  QStringLiteral("Sphere"),
                                  QStringLiteral("Voxel Grid"),
                                  QStringLiteral("Generated Human"),
                                  QStringLiteral("Distance Field"),
                                  QStringLiteral("Analytic Sphere"),
                                  QStringLiteral("Analytic Plane"),
                                  QStringLiteral("Analytic Half-Plane"),
                                  QStringLiteral("Analytic Planar Mask"),
                                  QStringLiteral("Point Light"),
                                  QStringLiteral("Spot Light"),
                                  QStringLiteral("Directional Light"),
                                  QStringLiteral("Sun"),
                                  QStringLiteral("Luminaire"),
                                  QStringLiteral("Atmosphere"),
                                  QStringLiteral("GI Probe Volume"),
                                  QStringLiteral("First Person Player"),
                                  QStringLiteral("Aperture Slit"),
                                  QStringLiteral("Absorbing Medium"),
                                  QStringLiteral("Virtual Detector")})
    {
        QAction* action = objectMenu->addAction(preset);
        action->setObjectName(QStringLiteral("worldCreate") +
                              QString(preset).remove(QLatin1Char(' ')).remove(QLatin1Char('-')));
        connect(objectMenu, &QMenu::aboutToShow, action, [this, action]() {
            action->setEnabled(mAddEntity->isEnabled() == true && IsBuiltInWorld(Document_) == true);
            // No tooltip: a tip beside the open menu would cover the viewport. The status line says it instead.
            action->setStatusTip(QStringLiteral("Create an object in a default World."));
        });
        connect(action, &QAction::triggered, this, [this, preset]() {
            QString id;
            QString error;
            if (mAddEntity->isEnabled() == false)
            {
                return;
            }
            if (preset == QStringLiteral("Sun"))
            {
                // Aimed like the imported scene's disabled sun when it has one (FitWorldSun).
                const bool hasScene = Document_.Draft().contains(QStringLiteral("scene"));
                const RenderScene& scene = hasScene == true ? Scene_->PreviewScene() : Render_->Preview().Scene();
                static_cast<void>(addSun(FitWorldSun(SummarizeWorldLighting(scene, true))));
                return;
            }
            if (CreateWorldObject(Document_, mEntropy, preset, id, error) == false)
            {
                Changed(error);
                return;
            }
            Selected_ = id;
            mSelectedEntities = {id};
            Render();
            Snapshot();
            Changed(preset +
                    QStringLiteral(" created. Edit its Transform and properties in the inspector. Undo is available."));
        });
    }

    objectMenu->addSeparator();
    QAction* generateTerrain = objectMenu->addAction(QStringLiteral("Add Terrain…"));
    generateTerrain->setObjectName(QStringLiteral("worldGenerateTerrain"));
    connect(objectMenu, &QMenu::aboutToShow, generateTerrain, [this, generateTerrain]() {
        generateTerrain->setEnabled(mAddEntity->isEnabled() == true && Document_.HasBuiltInTerrain() == true &&
                                    isSceneWorkerActive() == false);
    });
    connect(generateTerrain, &QAction::triggered, this, [this]() { showTerrainAuthoring(); });
#if LUDUS_TARGET_OS != LUDUS_OS_WEB
    QMenu* kitAssemblies = objectMenu->addMenu(QStringLiteral("Kit Assembly"));
    kitAssemblies->setObjectName(QStringLiteral("worldKitAssemblies"));
    connect(kitAssemblies, &QMenu::aboutToShow, this, [this, kitAssemblies]() {
        populateKitAssemblies(*kitAssemblies);
    });
#endif

    mWorldLists = new WorldListTabs(sections);
    mWorldLists->setObjectName(QStringLiteral("worldSidebarLists"));
    mLightsPanel = new WorldLightsPanel(mWorldLists);
    mMaterialsPanel = new WorldMaterialsPanel(mWorldLists);
    mWorldLists->addTab(mLightsPanel, QStringLiteral("Lights"));
    mWorldLists->addTab(mMaterialsPanel, QStringLiteral("Materials"));
    mCameraPanel = new WorldCameraPanel(mWorldLists);
    mWorldLists->addTab(mCameraPanel, QStringLiteral("Camera"));
    mEnvironmentPanel = new WorldEnvironmentPanel(mWorldLists);
    mWorldLists->addTab(mEnvironmentPanel, QStringLiteral("Environment"));
    mComparisonPanel = new WorldEnvironmentComparisonPanel(mWorldLists);
    mWorldLists->addTab(mComparisonPanel, QStringLiteral("Compare"));
    // Staged room scatter with author overrides; only World-demo Worlds generate scatter, and only an Editor built with
    // the World Demo sample has the tab.
    if (const WorldDemoSupport* supportOrNull = GetWorldDemoSupportOrNull(); supportOrNull != nullptr)
    {
        mScatterTabOrNull = supportOrNull->CreateScatterTab(mWorldLists);
        mWorldLists->addTab(mScatterTabOrNull, QStringLiteral("Scatter"));
        mWorldLists->setTabVisible(mWorldLists->indexOf(mScatterTabOrNull), false);
        connect(mScatterTabOrNull, &WorldDemoScatterTab::RecordChanged, this, &WorldWorkspace::applyScatterRecord);
    }
    connect(mEnvironmentPanel, &WorldEnvironmentPanel::RainRequested, this, [this]() {
        if (SceneBusy() == true || Pending_ == true || Document_.Draft().contains(WORLD_CLIMATE) == false)
        {
            mEnvironmentPanel->ShowStatus(
                QStringLiteral("Apply a climate and finish pending World edits before editing rain."));
            return;
        }
        QJsonObject settings;
        if (mEnvironmentPanel->TryEditRain(Document_.Draft().value(WORLD_RAIN).toObject(), settings) == false)
        {
            return;
        }
        QString error;
        if (Document_.SetRain(settings, error) == false)
        {
            mEnvironmentPanel->ShowStatus(error);
            return;
        }
        Render();
        Snapshot();
        const QString message = QStringLiteral("Rain settings applied. Undo is available. Save before Play.");
        mEnvironmentPanel->ShowStatus(message);
        Changed(message);
    });
    connect(mEnvironmentPanel, &WorldEnvironmentPanel::ApplyRequested, this, &WorldWorkspace::applyClimateChange);
    connect(mEnvironmentPanel, &WorldEnvironmentPanel::GenerationRequested, this, &WorldWorkspace::generateClimate);
    connect(mEnvironmentPanel, &WorldEnvironmentPanel::AmbienceRequested, this, &WorldWorkspace::editAmbience);
    connect(mEnvironmentPanel,
            &WorldEnvironmentPanel::AmbienceZonesRequested,
            this,
            &WorldWorkspace::editAmbienceZones);
    connect(mEnvironmentPanel, &WorldEnvironmentPanel::DraftChanged, this, &WorldWorkspace::updateClimateOverlay);
    connect(mEnvironmentPanel, &WorldEnvironmentPanel::PreviewChanged, this, &WorldWorkspace::updateClimateOverlay);
    connect(mWorldLists, &QTabWidget::currentChanged, this, &WorldWorkspace::updateClimateOverlay);
    connect(mWorldLists, &QTabWidget::currentChanged, this, [this]() {
        // The controls that end a comparison are on its tab, so leaving the tab ends it.
        if (mWorldLists->currentWidget() != mComparisonPanel)
        {
            mComparisonPanel->StopPreview();
        }
    });
    connect(mComparisonPanel,
            &WorldEnvironmentComparisonPanel::ComparisonChanged,
            this,
            [this](const WorldEnvironmentComparison& comparison, const char* commandName) {
                QString error;
                if (canEditEnvironment() == true)
                {
                    finishEnvironmentEdit(Document_.SetEnvironmentComparison(comparison, error, commandName),
                                          error,
                                          QStringLiteral("Comparison saved. Undo is available."));
                }
            });
    connect(mComparisonPanel,
            &WorldEnvironmentComparisonPanel::StartRequested,
            this,
            [this](const WorldEnvironmentState& state) {
                QString error;
                if (canEditEnvironment() == true)
                {
                    finishEnvironmentEdit(Document_.SetEnvironmentStart(state, error),
                                          error,
                                          QStringLiteral("Starting state set. Undo restores the earlier start, and "
                                                         "Play uses it after you save."));
                }
            });
    connect(mComparisonPanel, &WorldEnvironmentComparisonPanel::StartCleared, this, [this]() {
        QString error;
        if (canEditEnvironment() == true)
        {
            finishEnvironmentEdit(Document_.ClearWeatherStart(error),
                                  error,
                                  QStringLiteral("Play starts at tick 0 of the schedule. Undo is available."));
        }
    });
    sections->setStretchFactor(0, ENTITY_SECTION_STRETCH);
    sections->setStretchFactor(1, WORLD_LISTS_SECTION_STRETCH);
    connect(sections, &QSplitter::splitterMoved, this, [this]() { mHasUserMovedHierarchySections = true; });
    // The tabs ask for different heights, so the divider follows the tab shown and the rows it lists.
    connect(mWorldLists, &QTabWidget::currentChanged, this, [this]() {
        mWorldLists->updateGeometry();
        updateHierarchySectionSizes();
    });
    connect(mLightsPanel,
            &WorldLightsPanel::PreferredHeightChanged,
            this,
            &WorldWorkspace::updateHierarchySectionSizes);
    connect(mMaterialsPanel,
            &WorldMaterialsPanel::PreferredHeightChanged,
            this,
            &WorldWorkspace::updateHierarchySectionSizes);
    connect(mMaterialsPanel, &WorldMaterialsPanel::RenderableActivated, this, [this](const QString& id) {
        if (Pending_ == false && SceneBusy() == false && SelectEntity(id) == false)
        {
            mMaterialsPanel->ShowMissingRenderable();
        }
    });
    connect(mMaterialsPanel, &WorldMaterialsPanel::ScatteringCheckRequested, this, [this](const QString& id) {
        const QJsonObject entity = Document_.Entity(id);
        const QString resource = Document_.GetMaterialResourceId(ReadWorldSceneSlot(entity));
        const RenderScene& scene = Scene_->GetPresentedScene();
        const resources::SceneMaterial* materialOrNull = GetSceneObjectMaterialOrNull(scene, id);
        if (Pending_ == true || SceneBusy() == true || Scene_->GetPlacementValidation() != PlacementValidation::Ready ||
            isPresentingAppliedWorld() == false || materialOrNull == nullptr || resource.isEmpty() == true ||
            GetPresentedMaterialSlot(Scene_->GetPresentedLevel(), id, resource).isEmpty() == true)
        {
            mMaterialsPanel->ShowStatus(
                QStringLiteral("No validated response for this slot. Apply or reset pending fields, "
                               "show the object and wait for preparation. Undo a failed edit and retry."));
            return;
        }
        const std::string_view name = materialOrNull->Name.View();
        const QJsonArray imports = Scene_->GetPresentedLevel().value(QStringLiteral("imports")).toArray();
        QStringList sources;
        for (const QJsonValue source : imports)
        {
            sources.append(source.toString());
        }
        const QString identity = QStringLiteral("World %1 · scene revision %2\nSlot %3 · %4\nMaterial %5 · %6\n")
                                     .arg(QFileInfo(Path()).fileName(),
                                          QString::fromLatin1(scene.Identity.toHex()),
                                          entity.value(QStringLiteral("name")).toString(),
                                          id,
                                          QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size())),
                                          resource);
        const QString scope =
            QStringLiteral("\n\nAssignment and roughness edits affect this slot only.\n%1\n"
                           "World imports · %2")
                .arg(DescribeMaterialConsumers(Document_, resource), sources.join(QStringLiteral(", ")));
        mMaterialsPanel->ShowScatteringReport(identity + CheckMaterialScattering(*scene.Definition, *materialOrNull) +
                                              scope);
    });
    connect(mMaterialsPanel, &WorldMaterialsPanel::MaterialEditRequested, this, [this](const QString& id) {
        QString error;
        if (openMaterialDocument(id, error) == false)
        {
            mMaterialsPanel->ShowStatus(error);
        }
    });
    connect(mLightsPanel, &WorldLightsPanel::LightsChangeRequested, this, &WorldWorkspace::applyLightChange);
    connect(mLightsPanel, &WorldLightsPanel::LightSelected, this, &WorldWorkspace::selectLight);

    BoundViewport_ = Render_->TakeViewport(split);
    mTerrainPython = tooling.PythonPath;
    Scene_ = new LevelWorkspace(tooling, this);
    Scene_->hide();
    Viewport_ = Scene_->TakeViewport(split);
    for (PreviewViewport* viewport : {&Render_->GetViewport(), &Scene_->GetViewport()})
    {
        viewport->SetFocusViewportAvailable(true);
        connect(&viewport->GetDebugText(),
                &ViewportDebugText::SourceRequested,
                this,
                &WorldWorkspace::BehaviorScriptRequested);
        connect(viewport, &PreviewViewport::FocusViewportRequested, this, &WorldWorkspace::FocusViewportRequested);
    }
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    Render_->GetViewport().SetWorldWorkspace(*this);
    Scene_->GetViewport().SetWorldWorkspace(*this);
#endif
    Viewport_->setObjectName(QStringLiteral("worldSceneViewport"));
    Viewport_->hide();
    connect(Scene_, &LevelWorkspace::OperationFinished, this, &WorldWorkspace::SceneCompleted);
    connect(Scene_, &LevelWorkspace::AssetsVerified, this, &WorldWorkspace::SceneVerified);
    connect(Scene_, &LevelWorkspace::PlacementValidationFinished, this, &WorldWorkspace::placementValidationFinished);
    connect(Scene_, &LevelWorkspace::ImportPreviewFinished, this, &WorldWorkspace::ShowImportPreview);
    // After each handler above: a resume that waited for the busy scene runs once the scene is idle.
    connect(Scene_, &LevelWorkspace::OperationFinished, this, &WorldWorkspace::resumePendingPreview);
    connect(Scene_, &LevelWorkspace::AssetsVerified, this, &WorldWorkspace::resumePendingPreview);
    connect(Scene_, &LevelWorkspace::PlacementValidationFinished, this, &WorldWorkspace::resumePendingPreview);
    connect(Scene_, &LevelWorkspace::ImportPreviewFinished, this, &WorldWorkspace::resumePendingPreview);
    connect(Scene_, &LevelWorkspace::DocumentChanged, this, [this]() { Changed(); });
    connect(Scene_, &LevelWorkspace::PreviewStarting, this, [this]() {
        Render_->Stop();
        // The candidate scene commits only after its first rendered frame, and the
        // native surface is created only once its widget is shown. Show the scene
        // viewport beside the current World view; Render() hides the old view after
        // the commit, or hides the candidate again if the import fails.
        Viewport_->show();
        updateShownRenderPreview(true);
        Q_EMIT PreviewStarting();
    });
    QWidget* inspectorPanel = new QWidget(split);
    inspectorPanel->setObjectName(QStringLiteral("worldProperties"));
    mPropertiesPanel = inspectorPanel;
    QVBoxLayout* inspectorPanelLayout = new QVBoxLayout(inspectorPanel);
    inspectorPanelLayout->setContentsMargins(0, 0, 0, 0);
    QScrollArea* scroll = new QScrollArea(inspectorPanel);
    inspectorPanelLayout->addWidget(scroll, 1);
    scroll->setObjectName(QStringLiteral("worldInspectorScroll"));
    scroll->setWidgetResizable(true);
    // The inspector follows the dock's width: rows wrap and stack rather than hide behind a horizontal scroll bar
    // (macOS draws none until scrolling, so the right edge just looked cut off).
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // A vertical bar beside the content keeps its room, so the same dock width lays every entity's rows out alike.
    ReserveVerticalScrollBar(*scroll);
    QWidget* inspector = new QWidget(scroll);
    QVBoxLayout* inspectorLayout = new QVBoxLayout(inspector);
    inspectorLayout->setSizeConstraint(QLayout::SetMinimumSize);
    // Diagnostics belong to the scrollable inspector, so opening a long report
    // cannot take height away from the viewport or hierarchy.
    inspectorLayout->addWidget(ImportReport_);
    QWidget* fields = new QWidget(inspector);
    Inspector_ = new QVBoxLayout(fields);
    Inspector_->setContentsMargins(0, 0, 0, 0);
    Inspector_->setSizeConstraint(QLayout::SetMinimumSize);
    inspectorLayout->addWidget(fields, 1);
    scroll->setWidget(inspector);
    // The viewport takes the document's extra width; the hierarchy keeps its default until the user drags the divider.
    split->setStretchFactor(0, 0);
    split->setStretchFactor(1, 3);
    split->setStretchFactor(2, 3);
    split->setStretchFactor(3, 1);
    split->setSizes({HIERARCHY_DEFAULT_WIDTH,
                     INITIAL_VIEWPORT_SPLIT_WIDTH,
                     INITIAL_VIEWPORT_SPLIT_WIDTH,
                     INITIAL_INSPECTOR_SPLIT_WIDTH});
    // After the inspector, so splitter states saved before the map existed keep every pane's size.
    initializeWorldMap(*split, *files);
    // Every form in the inspector shares one label column, so Transform, Light and Material line up.
    mLabelColumn = new InspectorLabelColumn(*fields);
    mLabelColumn->SetViewport(*scroll->viewport());
    Inspector_->setSpacing(0);
    inspectorLayout->setContentsMargins(design::SPACING_SMALL,
                                        design::SPACING_SMALL,
                                        design::SPACING_SMALL,
                                        design::SPACING_SMALL);
    // Add Component sits under the entity's name; RenderInspector places it there.
    mAttachRow = new QWidget(fields);
    mAttachRow->setObjectName(QStringLiteral("worldAttachRow"));
    QHBoxLayout* attachLayout = new QHBoxLayout(mAttachRow);
    attachLayout->setContentsMargins(0, design::SPACING_SMALL, 0, design::SPACING_SMALL);
    Attach_ = new QPushButton(GetEditorIcon(EditorIcon::Add), QStringLiteral("Add Component"), mAttachRow);
    Attach_->setObjectName(QStringLiteral("worldAttach"));
    Attach_->setToolTip(QStringLiteral("Add a component to the selected entity"));
    mComponentMenu = new QMenu(Attach_);
    mComponentMenu->setObjectName(QStringLiteral("worldComponentMenu"));
    Attach_->setMenu(mComponentMenu);
    attachLayout->addWidget(Attach_);
    attachLayout->addStretch(1);
    mAttachRow->hide();
    // Apply and Reset stay out of the way until there is something to apply: a footer under the scrolling fields
    // appears with the first edit, says how many fields changed, and gives its room back once applied or reset.
    mCommitFooter = new QWidget(inspectorPanel);
    mCommitFooter->setObjectName(QStringLiteral("worldCommitFooter"));
    WrappingRowLayout* footerLayout = new WrappingRowLayout(mCommitFooter, design::SPACING_SMALL);
    footerLayout->setContentsMargins(design::SPACING_SMALL,
                                     design::SPACING_SMALL,
                                     design::SPACING_SMALL,
                                     design::SPACING_SMALL);
    mPendingSummary = new QLabel(mCommitFooter);
    mPendingSummary->setObjectName(QStringLiteral("worldPendingSummary"));
    mPendingSummary->setFont(MakeTypeFont(mPendingSummary->font(), TypeRole::Caption));
    mPendingSummary->setForegroundRole(QPalette::PlaceholderText);
    QWidget* commitButtons = new QWidget(mCommitFooter);
    WrappingRowLayout* commit = new WrappingRowLayout(commitButtons, design::SPACING_SMALL);
    Reset_ = new QPushButton(QStringLiteral("Reset Fields"), commitButtons);
    Reset_->setObjectName(QStringLiteral("worldReset"));
    Reset_->setToolTip(QStringLiteral("Return the fields to the last applied edit"));
    Apply_ = new QPushButton(QStringLiteral("Apply Changes"), commitButtons);
    Apply_->setObjectName(QStringLiteral("worldApply"));
#if defined(Q_OS_WASM)
    if (IsWorldEditMeasurementEnabled() != 0)
    {
        new WorldControlPointTrace(*Apply_, "worldApplyPoint");
    }
#endif
    Apply_->setProperty("visualRole", QStringLiteral("primary"));
    Apply_->setToolTip(QStringLiteral("Validate the edited fields together and apply them as one undo step"));
    commit->AddWidget(*Reset_, 1);
    commit->AddWidget(*Apply_, 1);
    for (QPushButton* button : {Attach_, Apply_, Reset_})
    {
        button->setProperty("density", QStringLiteral("compact"));
    }
    footerLayout->AddWidget(*mPendingSummary, 1);
    footerLayout->AddWidget(*commitButtons, 0);
    mCommitFooter->hide();
    inspectorPanelLayout->addWidget(mCommitFooter);
    Status_ = new QLabel(this);
    Status_->setObjectName(QStringLiteral("worldStatus"));
    Status_->setTextFormat(Qt::PlainText);
    Status_->setWordWrap(true);
    Status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    // The window's status bar shows each message (StatusMessage), so the World keeps no wrapped line of its own
    // under the panels; the label only holds the latest message for state capture.
    Status_->hide();
    layout->addWidget(Status_);
    const auto pick = [this](bool creating) {
        if (Root_.isEmpty())
        {
            Changed(QStringLiteral("Open a project first."));
            return;
        }
        auto* picker = new QFileDialog(this,
                                       creating ? QStringLiteral("New World") : QStringLiteral("Open World"),
                                       Root_,
                                       QStringLiteral("World documents (*.world.json *.lulevel *.json)"));
        picker->setAttribute(Qt::WA_DeleteOnClose);
        picker->setFileMode(creating ? QFileDialog::AnyFile : QFileDialog::ExistingFile);
        picker->setAcceptMode(creating ? QFileDialog::AcceptSave : QFileDialog::AcceptOpen);
        picker->setDefaultSuffix(QStringLiteral("world.json"));
        const auto epoch = Epoch_;
        connect(picker, &QFileDialog::fileSelected, this, [this, creating, epoch](const QString& path) {
            if (Epoch_ != epoch)
            {
                Changed(QStringLiteral("Project changed while choosing a file. Choose again."));
                return;
            }
            if (creating)
            {
                (void)Create(path);
            }
            else
            {
                (void)Open(path);
            }
        });
        picker->open();
    };
    connect(open, &QPushButton::clicked, this, [pick]() { pick(false); });
    connect(chooseAnother, &QPushButton::clicked, this, [pick]() { pick(false); });
    connect(create, &QPushButton::clicked, this, [pick]() { pick(true); });
    const auto updateSelection = [this]() {
        if (Rendering_ == true || Pending_ == true)
        {
            return;
        }
        mSelectedEntities.clear();
        for (const QTreeWidgetItem* item : mEntities->selectedItems())
        {
            mSelectedEntities.append(item->data(0, Qt::UserRole).toString());
        }
        const QTreeWidgetItem* currentOrNull = mEntities->currentItem();
        Selected_ = currentOrNull != nullptr && currentOrNull->isSelected() == true
                        ? currentOrNull->data(0, Qt::UserRole).toString()
                        : mSelectedEntities.value(0);
        RenderInspector();
        Changed();
    };
    connect(mEntitySearch, &WorldEntitySearch::SelectionChanged, this, updateSelection);
    connect(mEntities, &QTreeWidget::currentItemChanged, this, updateSelection);
    connect(mEntities, &QTreeWidget::itemSelectionChanged, this, updateSelection);
    connect(mEntities, &QTreeWidget::itemDoubleClicked, this, [this](const QTreeWidgetItem* item) {
        if (item->flags().testFlag(Qt::ItemIsSelectable) == true)
        {
            frameEntity(item->data(0, Qt::UserRole).toString());
        }
    });
    const auto bindCommand = [this](const QKeySequence& key, QAction* action) {
        QShortcut* shortcut = new QShortcut(key, mEntities);
        shortcut->setContext(Qt::WidgetShortcut);
        connect(shortcut, &QShortcut::activated, action, &QAction::trigger);
    };
    bindCommand(QKeySequence(Qt::CTRL | Qt::Key_D), mDuplicateEntities);
    // The menu shows the list's keys; the action shortcuts only label it (a widget shortcut on a menu action).
    for (QAction* action : {mDuplicateEntities, mDeleteEntities})
    {
        action->setShortcutContext(Qt::WidgetShortcut);
        action->setShortcutVisibleInContextMenu(true);
    }
    mDuplicateEntities->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_D));
    QList<QKeySequence> deleteKeys = QKeySequence::keyBindings(QKeySequence::Delete);
#if defined(Q_OS_MACOS)
    const QKeySequence backspace(Qt::Key_Backspace);
    if (deleteKeys.contains(backspace) == false)
    {
        deleteKeys.append(backspace);
    }
#endif
    for (const QKeySequence& key : deleteKeys)
    {
        bindCommand(key, mDeleteEntities);
    }
    mDeleteEntities->setShortcut(deleteKeys.value(0));
    const auto rename = [this]() {
        if (mEntities->isEnabled() == true && mSelectedEntities.size() == 1 && Name_ != nullptr)
        {
            Name_->setFocus();
            Name_->selectAll();
        }
    };
    QShortcut* renameShortcut = new QShortcut(QKeySequence(Qt::Key_F2), mEntities);
    renameShortcut->setContext(Qt::WidgetShortcut);
    connect(renameShortcut, &QShortcut::activated, this, rename);
    connect(mRenameEntity, &QAction::triggered, this, rename);
    connect(mShowRenderParticipation, &QAction::triggered, this, [this]() {
        if (mSelectedEntities.size() == 1)
        {
            Q_EMIT RenderParticipationRequested(mSelectedEntities.first());
        }
    });
    connect(mFrameSelectedEntity, &QAction::triggered, this, [this]() {
        if (mSelectedEntities.size() == 1)
        {
            frameEntity(mSelectedEntities.first());
        }
    });
#if defined(Q_OS_MACOS)
    QShortcut* renameReturn = new QShortcut(QKeySequence(Qt::Key_Return), mEntities);
    renameReturn->setContext(Qt::WidgetShortcut);
    connect(renameReturn, &QShortcut::activated, this, rename);
#endif
    connect(mAddEntity, &QAction::triggered, this, [this]() {
        QString id;
        QString error;
        if (Document_.CreateEntity(mEntropy, error, QStringLiteral("Entity"), id) == false)
        {
            Changed(error);
            return;
        }
        Selected_ = foundation::Move(id);
        mSelectedEntities = {Selected_};
        Render();
        Snapshot();
        Changed(QStringLiteral("Entity created. Give it a meaningful name in the inspector."));
    });
    connect(mDuplicateEntities, &QAction::triggered, this, [this]() {
        QStringList copies;
        QString error;
        if (Document_.DuplicateEntities(mEntropy, mSelectedEntities, copies, error) == false)
        {
            Changed(error);
            return;
        }
        mSelectedEntities = copies;
        Selected_ = copies.value(0);
        Render();
        Snapshot();
        Changed(QStringLiteral("Selected entities duplicated with new stable IDs. Undo is available."));
    });
    connect(mToggleEntityVisibility, &QAction::triggered, this, [this]() {
        static_cast<void>(setEntitiesVisible(mSelectedEntities, mToggleEntityVisibility->data().toBool()));
    });
    connect(mEntitySearch,
            &WorldEntitySearch::VisibilityToggleRequested,
            this,
            &WorldWorkspace::toggleEntityVisibility);
    connect(mDeleteEntities, &QAction::triggered, this, [this]() {
        QMessageBox confirmation(QMessageBox::Question,
                                 QStringLiteral("Delete Entities"),
                                 QStringLiteral("Delete %1 selected entities? Undo can restore them. References from "
                                                "surviving entities must be cleared first.")
                                     .arg(mSelectedEntities.size()),
                                 QMessageBox::Cancel,
                                 this);
        QPushButton* remove = confirmation.addButton(QStringLiteral("Delete"), QMessageBox::DestructiveRole);
        remove->setObjectName(QStringLiteral("worldDeleteConfirm"));
        confirmation.setDefaultButton(QMessageBox::Cancel);
        static_cast<void>(confirmation.exec());
        if (confirmation.clickedButton() != remove)
        {
            return;
        }
        QString error;
        if (Document_.RemoveEntities(mSelectedEntities, error) == false)
        {
            Changed(error);
            return;
        }
        Selected_.clear();
        mSelectedEntities.clear();
        Render();
        Snapshot();
        Changed(QStringLiteral("Selected entities deleted. Undo is available."));
    });
    connect(mComponentMenu, &QMenu::triggered, this, [this](QAction* action) {
        QString error;
        const QString component = action->data().toString();
        if (component.isEmpty() == true)
        {
            return;
        }
        const bool isMultipleSelection = mSelectedEntities.size() > 1;
        const QStringList targets =
            isMultipleSelection == true ? getComponentTargets(component) : QStringList{Selected_};
        if (Document_.AttachToEntities(targets, error, component) == false)
        {
            Changed(error);
            return;
        }
        // Render rebuilds Add Component. Qt still walks the triggering action's
        // menu chain after this signal, so keep it alive until dispatch returns.
        action->setParent(this);
        action->setObjectName({});
        action->deleteLater();
        Render();
        Snapshot();
        Changed(isMultipleSelection == true
                    ? QStringLiteral("%1 added to %2 selected entities. Undo is available.")
                          .arg(Document_.Component(component).value(QStringLiteral("label")).toString())
                          .arg(targets.size())
                    : QStringLiteral("Component added with project defaults."));
    });
    connect(Apply_, &QPushButton::clicked, this, &WorldWorkspace::requestApply);
    connect(Reset_, &QPushButton::clicked, this, [this]() {
        DraftTimer_.stop();
        mIsApplyQueued = false;
        Pending_ = false;
        PreviewDraft();
        Render();
        Changed(QStringLiteral("Fields reset to the last applied edit."));
    });
    connect(Recovery_, &QPushButton::clicked, this, [this]() {
        if (ConfirmDiscard())
        {
            (void)Recover();
        }
    });
#if defined(Q_OS_WASM)
    intro->setText(
        QStringLiteral("Browser Worlds are saved to a project folder opened from disk in Chrome or Edge; "
                       "otherwise download the project to keep them. Import scene… reads a scene folder in "
                       "place, or copies a .zip or .pbrt with its files, and cooks it here. Play and runtime "
                       "binding require the native editor."));
#endif
    initializeTerrainAuthoring();
    initializeVoxelAuthoring();
    bindViewportInteraction();
    DraftTimer_.setSingleShot(true);
    DraftTimer_.setInterval(180);
    connect(&DraftTimer_, &QTimer::timeout, this, &WorldWorkspace::PreviewDraft);
    Render();
    Changed(QStringLiteral("Open a project to begin authoring its world."));
}
void WorldWorkspace::SetProject(const QString& root, foundation::uint64 epoch)
{
    const auto canonical = root.isEmpty() ? QString() : QFileInfo(root).canonicalFilePath();
    if (Root_ == canonical && Epoch_ == epoch)
    {
        return;
    }
    DraftTimer_.stop();
    DraftPreview_ = false;
    mIsApplyQueued = false;
    if (mVoxelPanelOrNull != nullptr)
    {
        mVoxelPanelOrNull->Reset();
    }
    StopPreview();
    Render_->Preview().RestoreNavigation({});
    Scene_->RestoreNavigation({});
    Scene_->SetProject(canonical, epoch);
    ClearImportState();
    invalidateScene();
    SceneError_.clear();
    Importing_ = false;
    SavePending_ = false;
    SaveValidated_ = false;
    mPlaySaveGeneration = 0;
    mConversionSource.clear();
    mShouldDiscardOnConversion = false;
    clearOpenFailure();
    setSwitchLightPickOwner({});
    mSwitchInspector = {};
    Root_ = canonical;
    Epoch_ = epoch;
    Path_.clear();
    mHasInterruptedSave = false;
    Q_EMIT RenderTargetChanged(Path_);
    Selected_.clear();
    mSelectedEntities.clear();
    Disk_.clear();
#if defined(Q_OS_WASM)
    mUnpublishedBrowserSave.clear();
#endif
    SchemaDisk_.clear();
    Pending_ = false;
    Unsaved_ = false;
    ++DocumentGeneration_;
    Document_.Clear();
    Render_->SetWorld(Root_, &Document_);
    RecoveryFailed_ = false;
    Render();
    Changed(Root_.isEmpty() ? QStringLiteral("Open a project to begin.")
                            : QStringLiteral("Create or open a World, then import a scene or add gameplay entities."));
}
bool WorldWorkspace::Inside(const QString& path, bool existing) const
{
    if (Root_.isEmpty())
    {
        return false;
    }
    const QFileInfo info(path);
    const auto absolute = info.absoluteFilePath();
    if (absolute.startsWith(Root_ + QLatin1Char('/')) == false || info.isSymLink())
    {
        return false;
    }
    if (existing)
    {
        return info.isFile() && info.canonicalFilePath() == absolute;
    }
    const QFileInfo parent(info.absolutePath());
    return info.exists() == false && parent.isDir() && parent.canonicalFilePath() == parent.absoluteFilePath();
}
bool WorldWorkspace::loadProjectSchema(WorldDocument& inoutCandidate,
                                       QByteArray& outSchema,
                                       QString& outError,
                                       bool isWorldDemo) const
{
    const QString path = QDir(Root_).filePath(QStringLiteral("authoring/world.schema.json"));
    if (QFileInfo::exists(path) == false && QFileInfo(path).isSymLink() == false)
    {
        if (isWorldDemo == true)
        {
            const WorldDemoSupport* supportOrNull = GetWorldDemoSupportOrNull();
            if (supportOrNull == nullptr)
            {
                outError = DescribeWorldDemoUnavailable();
                return false;
            }
            if (supportOrNull->ReadSchema(outSchema, outError) == false)
            {
                return false;
            }
        }
        else if (ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), outSchema, outError) == false)
        {
            return false;
        }
        return inoutCandidate.LoadSchema(outSchema, outError, Root_);
    }
    if (Inside(path, true) == false || Read(path, outSchema, WorldDocument::MAX_SCHEMA_BYTES) == false)
    {
        outError = QStringLiteral("The project schema authoring/world.schema.json is unreadable or unsafe. "
                                  "Restore a readable project schema and retry.");
        return false;
    }
    if (inoutCandidate.LoadSchema(outSchema, outError, Root_) == false)
    {
        outError = QStringLiteral("The project schema authoring/world.schema.json could not be loaded. %1 "
                                  "Restore the matching project schema from a working revision and retry.")
                       .arg(outError);
        return false;
    }
    return true;
}

bool WorldWorkspace::reportOpenFailure(const QString& path, const WorldOpenFailure& failure)
{
    mFailedOpenPath = path;
    const QString repair = failure.NextStep.isEmpty() == true
                               ? QStringLiteral("Open a working backup from this project, or restore a known-good "
                                                "copy from version control and retry.")
                               : failure.NextStep;
    const QString message =
        QStringLiteral("Could not open “%1”. %2 %3").arg(QFileInfo(path).fileName(), failure.Reason, repair);
    mOpenProblemText->setText(message);
    mOpenProblem->show();
    Q_EMIT OpenProblemChanged(path, message);
    return false;
}

void WorldWorkspace::clearOpenFailure()
{
    if (mOpenProblem->isHidden() == true)
    {
        return;
    }
    mFailedOpenPath.clear();
    mOpenProblemText->clear();
    mOpenProblem->hide();
    Q_EMIT OpenProblemChanged({}, {});
}

void WorldWorkspace::FocusOpenProblem()
{
    if (mOpenProblem->isHidden() == false)
    {
        mRetryOpen->setFocus();
    }
}

bool WorldWorkspace::Open(const QString& path)
{
    return openWorld(path, false);
}

bool WorldWorkspace::openWorld(const QString& path, bool hasConfirmedDiscard)
{
    if (isSceneWorkerActive() == true)
    {
        return reportOpenFailure(path,
                                 {
                                     .Reason = QStringLiteral("A scene operation is still running."),
                                     .NextStep = QStringLiteral("Wait for it to finish or cancel it, then retry."),
                                 });
    }
    if (Inside(path, true) == false)
    {
        const QString reason = QFileInfo::exists(path) == true
                                   ? QStringLiteral("This location is outside the project or is a symbolic link.")
                                   : QStringLiteral("The file is missing.");
        return reportOpenFailure(
            path,
            {
                .Reason = reason,
                .NextStep = QStringLiteral("Choose a regular file inside the project, or restore it at this "
                                           "location and retry."),
            });
    }
    if (path.endsWith(LEVEL_FILE_SUFFIX) == true)
    {
        const QString destination = path.chopped(LEVEL_FILE_SUFFIX.size()) + WORLD_FILE_SUFFIX;
        if (Inside(destination, false) == false)
        {
            return reportOpenFailure(
                path,
                {
                    .Reason = QStringLiteral("Conversion needs a new sibling file named “%1”.")
                                  .arg(QFileInfo(destination).fileName()),
                    .NextStep = QStringLiteral("Open the sibling World if it already exists, or copy the "
                                               "level to a new name inside the project and retry."),
                });
        }
        WorldDocument candidate;
        QByteArray schema;
        QString error;
        if (loadProjectSchema(candidate, schema, error) == false || candidate.New(error) == false)
        {
            return reportOpenFailure(path, { .Reason = error });
        }
        const WorldCloseDecision decision = requestCloseDecision();
        if (decision == WorldCloseDecision::Cancel)
        {
            return false;
        }
        mConversionSource = path;
        mShouldDiscardOnConversion = decision == WorldCloseDecision::Discard;
        ConversionSchema_ = foundation::Move(schema);
        SceneGeneration_ = DocumentGeneration_;
        Importing_ = true;
        Scene_->SetWorldSnapshot(candidate);
        if (Scene_->Open(path) == false)
        {
            Importing_ = false;
            mConversionSource.clear();
            mShouldDiscardOnConversion = false;
            return reportOpenFailure(path, { .Reason = Scene_->StatusText() });
        }
        Changed(QStringLiteral("Converting the level to a World document; the original level is preserved."));
        return true;
    }
    QString settledNote;
    if (settleInterruptedSave(path, settledNote) == false)
    {
        return false;
    }
    if (Inside(path, true) == false)
    {
        // Restoring removed a World that only the unfinished save had created.
        Changed(settledNote);
        return false;
    }
    WorldDocument candidate;
    QByteArray schema;
    QByteArray bytes;
    QString error;
    if (Read(path, bytes, WorldDocument::MAX_BYTES) == false)
    {
        const foundation::int64 size = QFileInfo(path).size();
        if (size > WorldDocument::MAX_BYTES)
        {
            return reportOpenFailure(
                path,
                {
                    .Reason = QStringLiteral("The file is %1 bytes. This Editor can open Worlds up to %2 bytes.")
                                  .arg(size)
                                  .arg(WorldDocument::MAX_BYTES),
                    .NextStep = QStringLiteral("Open a smaller backup, or use the Editor version that saved "
                                               "this World."),
                });
        }
        return reportOpenFailure(
            path,
            {
                .Reason = QStringLiteral("The file could not be read."),
                .NextStep = QStringLiteral("Check that you have read access or choose a working backup, "
                                           "then retry."),
            });
    }
    const QJsonObject incoming = QJsonDocument::fromJson(bytes).object();
    const bool isLegacy =
        incoming.contains(QStringLiteral("schema")) == false && incoming.contains(QStringLiteral("settings")) == true;
    const bool isDemo =
        isLegacy == true || incoming.value(QStringLiteral("schema")) == QJsonValue(GetWorldDemoSchemaId());
    const WorldDemoSupport* demoSupportOrNull = GetWorldDemoSupportOrNull();
    if (isDemo == true && demoSupportOrNull == nullptr)
    {
        return reportOpenFailure(
            path,
            { .Reason = DescribeWorldDemoUnavailableReason(), .NextStep = DescribeWorldDemoRepair() });
    }
    if (loadProjectSchema(candidate, schema, error, isDemo) == false)
    {
        return reportOpenFailure(path, { .Reason = error });
    }
    const QString destination =
        isLegacy == true
            ? QFileInfo(path).dir().filePath(QFileInfo(path).completeBaseName() + QStringLiteral(".world.json"))
            : path;
    if (isLegacy == true && Inside(destination, false) == false)
    {
        return reportOpenFailure(
            path,
            {
                .Reason = QStringLiteral("Conversion needs a new sibling file named “%1”.")
                              .arg(QFileInfo(destination).fileName()),
                .NextStep = QStringLiteral("Open the sibling World if it already exists, or copy the "
                                           "legacy document to a new name inside the project and retry."),
            });
    }
    if ((isLegacy == true ? demoSupportOrNull->ImportLegacy(candidate, mEntropy, bytes, error)
                          : candidate.Load(bytes, error)) == false)
    {
        return reportOpenFailure(path, { .Reason = error });
    }
    if (HasWorldDemoSchema(candidate) == true && demoSupportOrNull == nullptr)
    {
        // A World without a schema member takes the project's schema, which can be the sample's.
        return reportOpenFailure(
            path,
            { .Reason = DescribeWorldDemoUnavailableReason(), .NextStep = DescribeWorldDemoRepair() });
    }
    const WorldCloseDecision decision =
        hasConfirmedDiscard == true ? WorldCloseDecision::Discard : requestCloseDecision();
    if (decision == WorldCloseDecision::Cancel)
    {
        return false;
    }
    // Save in the confirmation can change the same file being reopened. Keep any edits
    // marked for discard until the replacement has passed validation.
    // Validate the current bytes again before replacing the live document.
    QByteArray currentSchema;
    WorldDocument currentDefinition;
    if (loadProjectSchema(currentDefinition, currentSchema, error, isDemo) == false || currentSchema != schema ||
        currentDefinition.GetProjectTags() != candidate.GetProjectTags() || Inside(path, true) == false ||
        (isLegacy == true && Inside(destination, false) == false) ||
        Read(path, bytes, WorldDocument::MAX_BYTES) == false)
    {
        return reportOpenFailure(
            path,
            {
                .Reason = QStringLiteral("The World file or project schema changed while opening."),
                .NextStep = QStringLiteral("Wait for the file to finish updating, then retry."),
            });
    }
    if ((isLegacy == true ? demoSupportOrNull->ImportLegacy(candidate, mEntropy, bytes, error)
                          : candidate.Load(bytes, error)) == false)
    {
        return reportOpenFailure(path, { .Reason = error });
    }
    if (decision == WorldCloseDecision::Discard)
    {
        removeDiscardedRecovery();
    }
    clearOpenFailure();
    RecoveryFailed_ = false;
    StopPreview();
    invalidateScene();
    SceneError_.clear();
    mVoxelPanelOrNull->Reset();
    ++DocumentGeneration_;
    Document_ = foundation::Move(candidate);
    Document_.SetDirectory(QFileInfo(destination).absolutePath());
    ClearImportState();
    Render_->SetWorld(Root_, &Document_);
    SchemaDisk_ = foundation::Move(schema);
    Disk_ = isLegacy ? QByteArray() : bytes;
#if defined(Q_OS_WASM)
    mUnpublishedBrowserSave.clear();
#endif
    Path_ = QFileInfo(destination).absoluteFilePath();
    mHasInterruptedSave = false;
    Q_EMIT RenderTargetChanged(Path_);
    Selected_.clear();
    mSelectedEntities.clear();
    Pending_ = false;
    Unsaved_ = isLegacy;
    Render();
    RefreshScene();
    Changed(settledNote.isEmpty() == true
                ? QStringLiteral("World opened. Select an entity or add one; recovery is restored only when requested.")
                : QStringLiteral("World opened. ") + settledNote);
    return true;
}
bool WorldWorkspace::Create(const QString& path)
{
    if (isSceneWorkerActive() == true)
    {
        Changed(QStringLiteral("Wait for the scene operation to finish before creating a World."));
        return false;
    }
    if (Inside(path, false) == false)
    {
        Changed(QStringLiteral(
            "Choose a new file inside the project's source folder. Existing files are never replaced by New World."));
        return false;
    }
    QString settledNote;
    if (settleInterruptedSave(path, settledNote) == false)
    {
        return false;
    }
    if (QFileInfo::exists(path) == true)
    {
        // Finishing the save created the World the user is asking for.
        return openWorld(path, false);
    }
    WorldDocument candidate;
    QByteArray schema;
    QString error;
    if (loadProjectSchema(candidate, schema, error, HasWorldDemoSchema(Document_)) == false ||
        candidate.New(error) == false)
    {
        Changed(error);
        return false;
    }
    if (ConfirmDiscard() == false)
    {
        return false;
    }
    clearOpenFailure();
    RecoveryFailed_ = false;
    StopPreview();
    invalidateScene();
    SceneError_.clear();
    mVoxelPanelOrNull->Reset();
    ++DocumentGeneration_;
    Document_ = foundation::Move(candidate);
    Document_.SetDirectory(QFileInfo(path).absolutePath());
    ClearImportState();
    Render_->SetWorld(Root_, &Document_);
    SchemaDisk_ = foundation::Move(schema);
    Disk_.clear();
#if defined(Q_OS_WASM)
    mUnpublishedBrowserSave.clear();
#endif
    Path_ = QFileInfo(path).absoluteFilePath();
    mHasInterruptedSave = false;
    Q_EMIT RenderTargetChanged(Path_);
    Selected_.clear();
    mSelectedEntities.clear();
    Pending_ = false;
    Unsaved_ = true;
    Render();
    Changed(QStringLiteral("New world. Add entities, then Save World to create the file."));
    return true;
}
void WorldWorkspace::SetEntropySource(const foundation::identity::EntropySource& entropy) noexcept
{
    mEntropy = entropy;
    Scene_->SetEntropySource(entropy);
}
bool WorldWorkspace::SceneBusy() const noexcept
{
    return Scene_ != nullptr && (Scene_->Busy() == true || mIsSceneRefreshDeferred == true);
}
bool WorldWorkspace::isSceneWorkerActive() const noexcept
{
    return SceneBusy() == true || (Scene_ != nullptr && Scene_->CanStartOperation() == false);
}
bool WorldWorkspace::ImportScene(const QString& source)
{
    if (Scene_->SetImportEnvironmentFile({}) == false)
    {
        return false;
    }
    return StartSceneImport(source, false);
}
bool WorldWorkspace::StartSceneImport(const QString& source, bool isPreviewed)
{
    if (Document_.Loaded() == false)
    {
        Changed(QStringLiteral("Create or open a World before importing a scene."));
        return false;
    }
    if (Pending_ == true)
    {
        Changed(QStringLiteral("Apply or reset the inspector edits before importing a scene."));
        return false;
    }
    if (isSceneWorkerActive() == true)
    {
        Changed(QStringLiteral("A scene operation is still running; wait for it or cancel it before importing."));
        return false;
    }
    if (Document_.HasUuidRecords() == true)
    {
        Changed(QStringLiteral("Version-2 World records do not support scene import yet; the World was preserved."));
        return false;
    }
    auto level = Document_.SceneLevel();
    if (level.isEmpty())
    {
        QString levelId;
        if (TryGenerateUuidText(mEntropy, levelId) == false)
        {
            Changed(DescribeEntropyUnavailable());
            return false;
        }
        level = QJsonObject{{QStringLiteral("version"), 1},
                            {QStringLiteral("id"), levelId},
                            {QStringLiteral("name"), QFileInfo(Path_).completeBaseName()},
                            {QStringLiteral("profile"), QStringLiteral("resident-reference-v1")},
                            {QStringLiteral("objects"), QJsonArray{}},
                            {QStringLiteral("imports"), QJsonArray{}},
                            {QStringLiteral("camera"),
                             QJsonObject{{QStringLiteral("eye"), QJsonArray{0, 0, 3}},
                                         {QStringLiteral("target"), QJsonArray{0, 0, 0}},
                                         {QStringLiteral("up"), QJsonArray{0, 1, 0}},
                                         {QStringLiteral("fov"), 1.0471975512}}}};
    }
    SceneGeneration_ = DocumentGeneration_;
    Importing_ = true;
    Scene_->SetWorldSnapshot(Document_);
    const bool isStarted =
        isPreviewed == true ? Scene_->ImportPreviewedInto(level, source) : Scene_->ImportInto(level, source);
    if (isStarted == false)
    {
        Importing_ = false;
        const QString status = Scene_->StatusText();
        Changed(status.isEmpty() == false ? status : QStringLiteral("Could not start the scene import."));
        return false;
    }
    Changed(QStringLiteral("Importing scene assets into World…"));
    return true;
}
// Ordered scene and optional environment paths match the import request.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool WorldWorkspace::PreviewImportScene(const QString& source, const QString& environmentFile)
{
    if (Document_.Loaded() == false)
    {
        Changed(QStringLiteral("Create or open a World before importing a scene."));
        return false;
    }
    if (Pending_ == true)
    {
        Changed(QStringLiteral("Apply or reset the inspector edits before importing a scene."));
        return false;
    }
    if (isSceneWorkerActive() == true)
    {
        Changed(QStringLiteral("A scene operation is still running; wait for it or cancel it before importing."));
        return false;
    }
    // The cook defers scene source apertures only for a default World, so plan against this one.
    Scene_->SetWorldSnapshot(Document_);
    const QFileInfo sourceInfo(source);
    const QDir directory(sourceInfo.isDir() == true ? source : sourceInfo.absolutePath());
    const QString relativeEnvironment =
        environmentFile.isEmpty() == true ? QString{} : directory.relativeFilePath(environmentFile);
    if (Scene_->SetImportEnvironmentFile(relativeEnvironment) == false)
    {
        Changed(QStringLiteral("Wait for the current scene operation before choosing its environment."));
        return false;
    }
    PreviewedSource_.clear();
    ShowImportPreview(false);
    if (Scene_->PreviewImport(source) == false)
    {
        Changed(Scene_->StatusText());
        return false;
    }
    PreviewedSource_ = source;
    Changed(QStringLiteral("Planning the import (dry run)…"));
    return true;
}
bool WorldWorkspace::ConfirmImportPreview()
{
    const QString source = PreviewedSource_;
    if (source.isEmpty() == true || Scene_->ImportPreview().isEmpty() == true)
    {
        Changed(QStringLiteral("The import preview is no longer available; choose Import scene… again."));
        return false;
    }
    PreviewedSource_.clear();
    mReimportId.clear();
    ShowImportPreview(false);
    return StartSceneImport(source, true);
}
void WorldWorkspace::ClearImportState()
{
    PreviewedSource_.clear();
    mReimportId.clear();
    Scene_->ClearImportState();
    ShowImportPreview(false);
    ImportReport_->clear();
    ImportReport_->hide();
    mImportReportToggleOrNull->setChecked(false);
    mImportReportToggleOrNull->hide();
}
void WorldWorkspace::ShowImportPreview(bool isAccepted)
{
    const bool isShown = isAccepted == true && PreviewedSource_.isEmpty() == false;
    if (isAccepted == false && PreviewedSource_.isEmpty() == false)
    {
        PreviewedSource_.clear();
        Changed(Scene_->StatusText());
    }
    const QString notice = isShown == true ? describeReimportNotice() : QString();
    QStringList sections;
    if (isShown == true)
    {
        const QJsonObject preview = Scene_->ImportPreview();
        sections = {notice,
                    DescribeImportPlan(Document_, preview.value(QStringLiteral("import_plan")).toObject()),
                    DescribeImportPreview(preview)};
        sections.removeAll(QString());
    }
    ImportPreview_->setPlainText(sections.join(QLatin1Char('\n')));
    ImportPreview_->setVisible(isShown);
    ConfirmImport_->setVisible(isShown);
    mChooseImportEnvironmentOrNull->setVisible(isShown);
    mClearImportEnvironmentOrNull->setVisible(isShown);
    DiscardImport_->setVisible(isShown);
    if (isShown == true)
    {
        Changed(notice.isEmpty() == false
                    ? notice
                    : QStringLiteral("Import plan ready. Choose Import previewed scene to add it to this World."));
    }
}
bool WorldWorkspace::ReimportScene(const QString& importId)
{
    const QJsonObject source = Scene_->ImportSources().value(importId).toObject();
    QString origin = source.value(QStringLiteral("source_origin")).toString();
    if (origin.isEmpty() == true)
    {
        Changed(QStringLiteral("This World has no import %1 with a recorded source. Use Import scene… to choose the "
                               "scene again.")
                    .arg(importId));
        return false;
    }
    // A pbrt-v4 scene-v4.pbrt that fell back to best effort records its directory as the origin; reimport the entry
    // so the same fallback applies. Reference-profile directories keep their directory import.
    const QString importer = source.value(QStringLiteral("importer")).toString();
    if (QFileInfo(origin).isDir() == true && importer.contains(QStringLiteral("best-effort")) == true)
    {
        origin = QDir(origin).filePath(QStringLiteral("scene-v4.pbrt"));
    }
    if (QFileInfo::exists(origin) == false)
    {
        Changed(QStringLiteral("The source %1 of this import no longer exists. Restore it, or use Import scene… to "
                               "choose another source; the accepted import is unchanged.")
                    .arg(origin));
        return false;
    }
    QString environment;
    const QJsonValue options = source.value(QStringLiteral("import_options"));
    const QString storedEnvironment = options.toObject().value(QStringLiteral("environment_file")).toString();
    if (storedEnvironment.isEmpty() == false)
    {
        environment = QDir(SplitImportSource(origin).Directory).filePath(storedEnvironment);
        if (QFileInfo::exists(environment) == false)
        {
            showMissingImportOption(importId, origin, storedEnvironment);
            return false;
        }
    }
    if (PreviewImportScene(origin, environment) == false)
    {
        return false;
    }
    mReimportId = importId;
    return true;
}
void WorldWorkspace::showMissingImportOption(const QString& importId, const QString& source, const QString& environment)
{
    if (Document_.Loaded() == false || Pending_ == true || isSceneWorkerActive() == true ||
        Scene_->SetImportEnvironmentFile({}) == false)
    {
        Changed(QStringLiteral("Finish the current edit or scene operation, then choose Reimport scene again."));
        return;
    }
    const QString message =
        QStringLiteral("The stored lighting environment %1 no longer exists in %2. Choose environment… to pick "
                       "another image, or Use source lighting to reimport without one. The accepted import is "
                       "unchanged.")
            .arg(environment, QDir::toNativeSeparators(SplitImportSource(source).Directory));
    mReimportId = importId;
    PreviewedSource_ = source;
    ImportPreview_->setPlainText(message);
    ImportPreview_->setVisible(true);
    ConfirmImport_->setVisible(false);
    mChooseImportEnvironmentOrNull->setVisible(true);
    mClearImportEnvironmentOrNull->setVisible(true);
    DiscardImport_->setVisible(true);
    Changed(message);
}
QString WorldWorkspace::describeReimportNotice() const
{
    if (mReimportId.isEmpty() == true)
    {
        return {};
    }
    const QJsonObject source = Scene_->ImportSources().value(mReimportId).toObject();
    const QString name = QFileInfo(source.value(QStringLiteral("source_origin")).toString()).fileName();
    if (source.value(QStringLiteral("import_options")).isObject() == false)
    {
        return QStringLiteral("Reimport of %1. It was imported before Ludus stored import options, so this preview "
                              "uses the default options (source lighting). Choose environment… selects a lighting "
                              "image.")
            .arg(name);
    }
    return QStringLiteral("Reimport of %1, starting from the import options stored with it. Change them before "
                          "importing; Discard preview keeps the accepted import.")
        .arg(name);
}
void WorldWorkspace::populateReimportMenu(QMenu& inoutMenu)
{
    inoutMenu.clear();
    const QJsonObject sources = Scene_->ImportSources();
    QStringList identities = sources.keys();
    identities.sort();
    for (const QString& identity : identities)
    {
        const QJsonObject source = sources.value(identity).toObject();
        const QString origin = source.value(QStringLiteral("source_origin")).toString();
        QAction* action = inoutMenu.addAction(QFileInfo(origin).fileName());
        action->setData(identity);
        action->setToolTip(
            QStringLiteral("%1\n%2").arg(QDir::toNativeSeparators(origin),
                                         DescribeImportOptions(source.value(QStringLiteral("import_options")))));
        connect(action, &QAction::triggered, this, [this, identity]() { (void)ReimportScene(identity); });
    }
}
void WorldWorkspace::ShowImportReports()
{
    const QString text =
        DescribeImportReports(QJsonObject{{QStringLiteral("import_reports"), Scene_->ImportReports()},
                                          {QStringLiteral("import_sources"), Scene_->ImportSources()}});
    ImportReport_->setPlainText(text);
    mImportReportToggleOrNull->setVisible(text.isEmpty() == false);
    ImportReport_->setVisible(text.isEmpty() == false && mImportReportToggleOrNull->isChecked() == true);
}
void WorldWorkspace::invalidateScene()
{
    ValidatedScene_ = {};
    ValidatedWorld_.clear();
    mIsSceneRefreshDeferred = false;
    Scene_->ClearPlacementPresentation();
}
void WorldWorkspace::RefreshScene()
{
    const RenderPreview& preview = GetRenderPreview();
    if (preview.IsExploringFirstPerson() == true &&
        preview.Scene().StaticColliderEntityIds != GetWorldStaticColliderEntityIds(Document_))
    {
        Render_->GetViewport().EndFirstPerson();
        Scene_->GetViewport().EndFirstPerson();
    }
    const QJsonObject level = Document_.SceneLevel();
    if (level.isEmpty())
    {
        Scene_->StopPreview();
        invalidateScene();
        return;
    }
    if (SceneBusy() == true)
    {
        return;
    }
    // A placement-only edit is presented at once; its cook then validates it in the background.
    const PlacementPublication publication = Scene_->PublishPlacement(level, Document_);
#if defined(Q_OS_WASM)
    if (publication == PlacementPublication::Published || publication == PlacementPublication::Unchanged)
    {
        const QByteArray& identity = Scene_->GetPresentedScene().Identity;
        TracePublishedWorldPlacement(identity.constData(), static_cast<foundation::int32>(identity.size()));
    }
#endif
    if (publication == PlacementPublication::Published)
    {
        mPlacementWorld = Document_.Encode();
        mPlacementDocumentGeneration = DocumentGeneration_;
        return;
    }
    // A validated World can be hidden by an accepted inspector preview. Undo must show its own inputs again.
    if (publication == PlacementPublication::Unchanged)
    {
        return;
    }
    if (Scene_->PublishProbeVolume(level, Document_) == true)
    {
        if (Scene_->GetPlacementValidation() == PlacementValidation::Ready)
        {
            ValidatedWorld_ = Document_.Encode();
        }
        else
        {
            mPlacementWorld = Document_.Encode();
        }
        return;
    }
    // Switching imported lights changes no cooked asset: the presented scene is re-derived at once.
    const PlacementPublication switched = Scene_->PublishLightSwitches(level, Document_);
    if (switched == PlacementPublication::Published)
    {
        if (level == ValidatedScene_)
        {
            ValidatedWorld_ = Document_.Encode();
        }
        renderLights();
        return;
    }
    if (switched == PlacementPublication::Unchanged)
    {
        return;
    }
    if (Scene_->CanStartOperation() == false)
    {
        // The placement cook still occupies the operation thread: stop it and assemble once it drains.
        mIsSceneRefreshDeferred = true;
        Scene_->CancelPlacementValidation();
        return;
    }
    SceneGeneration_ = DocumentGeneration_;
    Scene_->SetWorldSnapshot(Document_);
    (void)Scene_->Assemble(level);
}
void WorldWorkspace::placementValidationFinished(PlacementValidationResult result)
{
    QString message;
    if (mIsSceneRefreshDeferred == true)
    {
        // The edit that deferred this refresh needs a full assembly, which supersedes the placement cook.
        mIsSceneRefreshDeferred = false;
        RefreshScene();
    }
    else if (result != PlacementValidationResult::Superseded && mPlacementDocumentGeneration == DocumentGeneration_)
    {
        if (result == PlacementValidationResult::Accepted)
        {
            SceneError_.clear();
            ValidatedScene_ = Scene_->Document();
            ValidatedWorld_ = mPlacementWorld;
            message = QStringLiteral("Scene assets validated.");
        }
        else
        {
            SceneError_ =
                NameProjectMaterials(Scene_->StatusText(), Scene_->GetPresentedLevel(), Scene_->GetPresentedScene());
            message = SceneError_;
        }
    }
    Changed(message);
    // A save waits for the presented placement's validation; a newer placement's cook starts after this.
    if (SavePending_ == true && Scene_->Busy() == false &&
        Scene_->GetPlacementValidation() == PlacementValidation::Ready)
    {
        SavePending_ = false;
        completePlayAfterSave(Save());
    }
}
void WorldWorkspace::SceneCompleted(bool accepted)
{
    if (DraftPreview_)
    {
        DraftPreview_ = false;
        // This packet represents only inspector buffers; Apply/Reset still own the document.
        if (accepted == false)
        {
            Changed(Scene_->StatusText());
        }
        else
        {
            Changed();
        }
        if (mIsApplyQueued == true)
        {
            // Apply reads the fields now, so the edit holds what was typed after the click too, and
            // a refused draft reports its field here.
            mIsApplyQueued = false;
            static_cast<void>(Apply());
        }
        return;
    }

    if (SceneGeneration_ != DocumentGeneration_)
    {
        return;
    }
    const bool isImporting = Importing_;
    Importing_ = false;
    const QString conversionSource = mConversionSource;
    const bool shouldDiscard = mShouldDiscardOnConversion;
    mConversionSource.clear();
    mShouldDiscardOnConversion = false;
    const bool isConverting = conversionSource.isEmpty() == false;
    if (accepted == false)
    {
        SceneError_ =
            NameProjectMaterials(Scene_->StatusText(), Scene_->GetPresentedLevel(), Scene_->GetPresentedScene());
        Render();
        if (isConverting == true)
        {
            static_cast<void>(reportOpenFailure(conversionSource, { .Reason = SceneError_ }));
        }
        else if (Document_.Draft().contains(QStringLiteral("scene")) == false)
        {
            Render_->ShowSceneFailure(SceneError_);
        }
        else
        {
            Scene_->ShowSceneFailure(SceneError_);
        }
        Changed(SceneError_);
        if (SavePending_)
        {
            SavePending_ = false;
            completePlayAfterSave(Save());
        }
        return;
    }
    SceneError_.clear();
    ShowImportReports();
    if (isConverting == true)
    {
        const QString conversion = conversionSource.chopped(LEVEL_FILE_SUFFIX.size()) + WORLD_FILE_SUFFIX;
        WorldDocument candidate;
        QString error;
        WorldDocument currentDefinition;
        QByteArray currentSchema;
        if (Inside(conversion, false) == false || loadProjectSchema(currentDefinition, currentSchema, error) == false ||
            currentSchema != ConversionSchema_ || candidate.LoadSchema(ConversionSchema_, error, Root_) == false ||
            candidate.New(error) == false || candidate.ImportScene(Scene_->Document(), error) == false)
        {
            invalidateScene();
            RefreshScene();
            static_cast<void>(reportOpenFailure(
                conversionSource,
                {
                    .Reason = error.isEmpty() == true
                                  ? QStringLiteral("The destination or project schema changed during conversion.")
                                  : error,
                    .NextStep = QStringLiteral(
                        "If the sibling World now exists, open it directly. Otherwise retry conversion."),
                }));
            return;
        }
        if (shouldDiscard == true)
        {
            removeDiscardedRecovery();
        }
        clearOpenFailure();
        mVoxelPanelOrNull->Reset();
        Document_ = foundation::Move(candidate);
        Document_.SetDirectory(QFileInfo(conversion).absolutePath());
        SchemaDisk_ = ConversionSchema_;
        Disk_.clear();
#if defined(Q_OS_WASM)
        mUnpublishedBrowserSave.clear();
#endif
        Path_ = conversion;
        mHasInterruptedSave = false;
        Q_EMIT RenderTargetChanged(Path_);
        Unsaved_ = true;
        Pending_ = false;
        Selected_.clear();
        mSelectedEntities.clear();
        ++DocumentGeneration_;
        Render_->SetWorld(Root_, &Document_);
    }
    ValidatedScene_ = Scene_->Document();
    if (isImporting == true && isConverting == false)
    {
        QString error;
        if (Document_.ImportScene(Scene_->Document(), error, Scene_->ImportedEntities(), Scene_->ImportPlan()) == false)
        {
            invalidateScene();
            RefreshScene();
            Changed(error);
            return;
        }
#if defined(Q_OS_WASM)
        TraceImportedWorldScene();
#endif
        Render();
        Snapshot();
    }
    ValidatedWorld_ = Document_.Encode();
    Render();
    restoreVoxelPreview();
    QString status = QStringLiteral("Scene assets validated.");
    if (isImporting == true)
    {
        status = Scene_->GetPublicationNotice().isEmpty() == false
                     ? Scene_->GetPublicationNotice()
                     : QStringLiteral("Scene imported. Select its entities to edit placement and gameplay components.");
    }
    Changed(status);
    if (SavePending_)
    {
        SavePending_ = false;
        completePlayAfterSave(Save());
    }
}
void WorldWorkspace::SceneVerified(bool accepted)
{
    if (SceneGeneration_ != DocumentGeneration_)
    {
        return;
    }
    const bool saving = SavePending_;
    SavePending_ = false;
    if (accepted == false)
    {
        completePlayAfterSave(false);
        Changed(Scene_->StatusText());
        return;
    }
    if (saving == true)
    {
        SaveValidated_ = true;
        completePlayAfterSave(Save());
    }
}
void WorldWorkspace::SaveAndRequestPlay(PlayMode mode)
{
    mComparisonPanel->StopPreview();
    if (mSequenceTimelineOrNull != nullptr)
    {
        mSequenceTimelineOrNull->StopPreview();
    }
    mPlaySaveGeneration = DocumentGeneration_;
    mPlaySaveMode = mode;
    completePlayAfterSave(Save());
}
void WorldWorkspace::completePlayAfterSave(bool isSaved)
{
    if (mPlaySaveGeneration == 0 || (isSaved == true && SavePending_ == true))
    {
        return;
    }
    const bool shouldLaunch = mPlaySaveGeneration == DocumentGeneration_ && isSaved == true && Dirty() == false;
    mPlaySaveGeneration = 0;
    if (shouldLaunch == true)
    {
        hidePlayUnavailable();
        Q_EMIT PlayRequested(mPlaySaveMode);
    }
}
void WorldWorkspace::Render()
{
    Rendering_ = true;
    mEntitySearch->Rebuild(Document_, mSelectedEntities, Selected_, getRenderableBinding());
    QStringList retained;
    for (const QTreeWidgetItem* item : mEntities->selectedItems())
    {
        retained.append(item->data(0, Qt::UserRole).toString());
    }
    mSelectedEntities = retained;
    if (mSelectedEntities.contains(Selected_) == false)
    {
        Selected_ = mSelectedEntities.value(0);
    }
    Rendering_ = false;
    // The light list first: the inspector mirrors the entity selection into it and may show its selected light.
    renderLights();
    mMaterialsPanel->SetRows(
        CollectWorldMaterialRows(Document_, Scene_->GetPresentedLevel(), Scene_->GetPresentedScene()));
    renderCamera();
    mEnvironmentPanel->SetTerrains(ListClimateTerrains(Document_));
    mEnvironmentPanel->SetRainSettings(Document_.Draft().value(WORLD_RAIN));
    mEnvironmentPanel->SetCommittedClimate(Document_.Draft().value(WORLD_CLIMATE),
                                           Document_.Loaded() == true && Document_.HasBuiltInSchema() == true,
                                           false);
    mComparisonPanel->SetWorld(Document_.Draft(), Document_.Loaded() == true && Document_.HasBuiltInSchema() == true);
    updateClimateOverlay();
    renderScatter();
    RenderInspector();
    const bool scene = Document_.Draft().contains(QStringLiteral("scene"));
    Viewport_->setVisible(scene);
    // World-demo Worlds render in the same bound viewport as every other scene-less World.
    BoundViewport_->setVisible(scene == false);
    Render_->setVisible(scene == false);
    const bool isPlayable = HasWorldDemoSchema(Document_);
    bool canPlayBuiltIn = false;
#if defined(Q_OS_MACOS)
    canPlayBuiltIn = Document_.Loaded() == true && Document_.HasBuiltInSchema() == true;
#endif
    PlayButton_->setVisible(isPlayable == true || canPlayBuiltIn == true);
    // The box only configures Play This World; without the button it would be an unexplained control.
    mPlayModeBox->setVisible(isPlayable == true || canPlayBuiltIn == true);
    updateShownRenderPreview(scene);
    updateHierarchySectionSizes();
}

void WorldWorkspace::renderScatter()
{
    if (mScatterTabOrNull == nullptr)
    {
        return;
    }
    const bool isWorldDemo = Document_.Loaded() == true && HasWorldDemoSchema(Document_) == true;
    mWorldLists->setTabVisible(mWorldLists->indexOf(mScatterTabOrNull), isWorldDemo == true);
    if (isWorldDemo == true)
    {
        mScatterTabOrNull->ShowWorld(Document_, Path_);
    }
}

void WorldWorkspace::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    updateHierarchySectionSizes();
}

foundation::int32 WorldWorkspace::entitySectionContentHeight() const
{
    if (mEntities == nullptr)
    {
        return ENTITY_LIST_MINIMUM_HEIGHT;
    }
    foundation::int32 searchHeight = 0;
    if (mEntitySearch != nullptr)
    {
        searchHeight = mEntitySearch->sizeHint().height();
        if (QWidget* rowOrNull = mEntitySearch->parentWidget();
            rowOrNull != nullptr && rowOrNull != mEntities->parentWidget())
        {
            searchHeight = std::max(searchHeight, rowOrNull->sizeHint().height());
        }
    }
    const QVBoxLayout* layoutOrNull = mEntities->parentWidget() != nullptr
                                          ? qobject_cast<QVBoxLayout*>(mEntities->parentWidget()->layout())
                                          : nullptr;
    const foundation::int32 spacing = layoutOrNull != nullptr ? layoutOrNull->spacing() : 0;
    foundation::int32 rowHeight = mEntities->sizeHintForRow(0);
    if (rowHeight <= 0)
    {
        rowHeight = mEntities->fontMetrics().height() + design::SPACING_SMALL;
    }
    foundation::int32 rows = 0;
    QTreeWidgetItemIterator iterator(mEntities);
    while (*iterator != nullptr)
    {
        if ((*iterator)->isHidden() == false)
        {
            ++rows;
        }
        ++iterator;
    }
    const foundation::int32 treeHeight =
        mEntities->frameWidth() * 2 + std::max(rows * rowHeight, ENTITY_LIST_MINIMUM_HEIGHT);
    return searchHeight + spacing + treeHeight + ENTITY_SECTION_PADDING;
}

foundation::int32 WorldWorkspace::worldListsPreferredHeight() const
{
    if (mWorldLists == nullptr)
    {
        return WORLD_LISTS_MINIMUM_HEIGHT;
    }
    const QWidget* currentOrNull = mWorldLists->currentWidget();
    if (currentOrNull == nullptr)
    {
        return WORLD_LISTS_MINIMUM_HEIGHT;
    }
    // The tab bar and the frame around the page: what the tabs add to the page they show.
    const foundation::int32 chrome =
        mWorldLists->minimumSizeHint().height() - currentOrNull->minimumSizeHint().height();
    if (currentOrNull == mLightsPanel || currentOrNull == mMaterialsPanel)
    {
        // Both lists ask for the same room, so the divider stays put when the user flips between them.
        return chrome + std::max(mLightsPanel->GetPreferredHeight(), mMaterialsPanel->GetPreferredHeight());
    }
    return std::max(mWorldLists->minimumSizeHint().height(), WORLD_LISTS_MINIMUM_HEIGHT);
}

void WorldWorkspace::updateHierarchySectionSizes()
{
    if (mHierarchySectionsOrNull == nullptr || mHasUserMovedHierarchySections == true ||
        mWorldLists->parentWidget() != mHierarchySectionsOrNull)
    {
        return;
    }
    const foundation::int32 total = mHierarchySectionsOrNull->height();
    if (total <= 0)
    {
        return;
    }
    const foundation::int32 handle = mHierarchySectionsOrNull->handleWidth();
    const foundation::int32 entityMinimum =
        (mEntitySearch != nullptr ? mEntitySearch->sizeHint().height() : 0) + ENTITY_LIST_MINIMUM_HEIGHT;
    const foundation::int32 entityHint = std::max(entitySectionContentHeight(), entityMinimum);
    const foundation::int32 listsPreferred = worldListsPreferredHeight();
    foundation::int32 entitySize = entityHint;
    foundation::int32 listsSize = total - handle - entitySize;
    if (listsSize < listsPreferred && total - handle - listsPreferred >= entityMinimum)
    {
        listsSize = listsPreferred;
        entitySize = total - handle - listsSize;
    }
    if (listsSize < 0)
    {
        listsSize = 0;
        entitySize = std::max(0, total - handle);
    }
    mHierarchySectionsOrNull->setSizes({entitySize, listsSize});
}

void WorldWorkspace::renderLights()
{
    if (Document_.Loaded() == false)
    {
        mLightsPanel->SetRows({}, {});
        return;
    }
    // A scene-less World lists its authored lights from the bound viewport's extraction.
    const bool hasScene = Document_.Draft().contains(QStringLiteral("scene"));
    const RenderScene& scene = hasScene == true ? Scene_->PreviewScene() : Render_->Preview().Scene();
    mLightsPanel->SetRows(CollectWorldLightRows(Document_, scene), Document_.GetLightSwitches());
}
void WorldWorkspace::applyLightChange(const WorldLightChange& change, const QString& message)
{
    QString error;
    const bool hasScene = Document_.Draft().contains(QStringLiteral("scene"));
    const RenderScene& scene = hasScene == true ? Scene_->PreviewScene() : Render_->Preview().Scene();
    if (SceneBusy() == true || Pending_ == true ||
        Document_.SetLightSwitches(change.Switches, scene.LightBinding, change.WorldLights, error) == false)
    {
        renderLights();
        Changed(error.isEmpty() == true ? QStringLiteral("Lights cannot change while the scene is busy.") : error);
        return;
    }
    Render();
    Snapshot();
    Changed(message);
}
void WorldWorkspace::applyScatterRecord(const QString& message)
{
    if (mScatterTabOrNull == nullptr)
    {
        return;
    }
    QJsonValue member;
    QString error;
    if (SceneBusy() == true || Pending_ == true)
    {
        error = QStringLiteral("Apply or discard the pending World edits and wait for the scene to finish, then make "
                               "the scatter edit again.");
    }
    else if (mScatterTabOrNull->TryGetRecord(member, error) == true &&
             Document_.SetScatterGeneration(member, error) == true)
    {
        Render();
        Snapshot();
        Changed(message);
        return;
    }
    // The World is unchanged, so the tab goes back to the World's saved overrides and accepted placements.
    mScatterTabOrNull->ForgetShownDraft();
    renderScatter();
    mScatterTabOrNull->ShowRecordRefused(error);
}

void WorldWorkspace::editAmbience()
{
    const QJsonObject original = Document_.Draft();
    const QJsonObject binding = original.value(QStringLiteral("ambience")).toObject();
    WorldAmbienceDialog dialog(binding, ListWorldAmbienceMusicIds(Root_), this);
    QDialogButtonBox* buttonsOrNull = dialog.findChild<QDialogButtonBox*>(QStringLiteral("worldAmbienceButtons"));
    connect(buttonsOrNull, &QDialogButtonBox::accepted, &dialog, [&]() {
        if (SceneBusy() == true || Pending_ == true || original != Document_.Draft())
        {
            dialog.ShowProblem(QStringLiteral("Cancel, finish pending World edits and reopen World Ambience."));
            return;
        }
        QString error;
        if (Document_.Restore(dialog.ApplyTo(original), error, "Edit Ambience") == false)
        {
            dialog.ShowProblem(error);
            return;
        }
        dialog.accept();
    });
    if (dialog.exec() == QDialog::Accepted && original != Document_.Draft())
    {
        Render();
        Snapshot();
        Changed(QStringLiteral("Ambience updated. Save the World to use the change in Play."));
    }
}

void WorldWorkspace::editAmbienceZones()
{
    const QJsonObject original = Document_.Draft();
    WorldAmbienceZonesDialog dialog(Document_, Root_, this);
    const QJsonObject transform = Document_.Entity(Selected_)
                                      .value(QStringLiteral("components"))
                                      .toObject()
                                      .value(QStringLiteral("transform"))
                                      .toObject();
    dialog.SetShelterCentre({transform.value(QStringLiteral("x")).toDouble(),
                             transform.value(QStringLiteral("y")).toDouble(),
                             transform.value(QStringLiteral("z")).toDouble()});
    dialog.SetRoute(mAmbienceRoute);
    QDialogButtonBox* buttonsOrNull = dialog.findChild<QDialogButtonBox*>(QStringLiteral("worldAmbienceZonesButtons"));
    connect(buttonsOrNull, &QDialogButtonBox::accepted, &dialog, [&]() {
        if (SceneBusy() == true || Pending_ == true || original != Document_.Draft())
        {
            dialog.ShowProblem(QStringLiteral("Cancel, finish pending World edits and reopen Ambience Zones."));
            return;
        }
        QJsonObject member;
        QString error;
        if (dialog.TryGetMember(member, error) == false || Document_.SetAmbienceZones(member, error) == false)
        {
            dialog.ShowProblem(error);
            return;
        }
        dialog.accept();
    });
    const bool isAccepted = dialog.exec() == QDialog::Accepted;
    mAmbienceRoute = dialog.GetRoute();
    if (isAccepted == true && original != Document_.Draft())
    {
        Render();
        Snapshot();
        Changed(QStringLiteral("Ambience zones updated. Save the World to use the change in Play."));
    }
}

#if !defined(Q_OS_WASM)
void WorldWorkspace::cookWorldCells()
{
    if (Document_.Loaded() == false || Pending_ == true || SceneBusy() == true)
    {
        Changed(QStringLiteral("Apply or reset the open fields and wait for the scene to finish, then cook the World "
                               "cells again."));
        return;
    }
    WorldCellsDialog dialog(this);
    const auto cook = [this, &dialog]() {
        dialog.Cook(
        {
            .Root = Root_,
            .RelativeWorld = QDir(Root_).relativeFilePath(Path_),
            .World = QSharedPointer<const WorldDocument>::create(Document_),
            .HasUnsavedEdits = Dirty(),
        });
    };
    connect(&dialog, &WorldCellsDialog::AlwaysLoadedRequested, this, [this, &dialog, cook](const QStringList& keys) {
        QString error;
        if (Document_.AttachToEntities(keys, error, GetAlwaysLoadedComponentId()) == false)
        {
            dialog.ShowProblem(error);
            return;
        }
        Render();
        Snapshot();
        Changed(QStringLiteral("Always Loaded added to %1 entities. Undo is available.").arg(keys.size()));
        cook();
    });
    cook();
    dialog.exec();
}
#endif

bool WorldWorkspace::confirmWeatherStartRemoval()
{
    QMessageBox confirmation(QMessageBox::Question,
                             QStringLiteral("Remove starting weather"),
                             QStringLiteral("Remove the World's starting weather and apply this climate?"),
                             QMessageBox::Cancel,
                             this);
    confirmation.setObjectName(QStringLiteral("worldWeatherStartRemoval"));
    confirmation.setInformativeText(
        QStringLiteral("The climate no longer has the preset or region Play starts with. Play will start at tick 0 of "
                       "the schedule. The date and time stay. One Undo restores the climate and the starting "
                       "weather."));
    const QPushButton* remove = confirmation.addButton(QStringLiteral("Remove and Apply"), QMessageBox::AcceptRole);
    confirmation.setDefaultButton(QMessageBox::Cancel);
    confirmation.exec();
    return confirmation.clickedButton() == remove;
}
void WorldWorkspace::applyClimateChange(const QJsonValue& climate)
{
    if (SceneBusy() == true || Pending_ == true)
    {
        mEnvironmentPanel->ShowStatus(
            QStringLiteral("Apply or discard the pending World edits and wait for the scene to finish, then apply the "
                           "climate again."));
        return;
    }
    const bool shouldRemoveStart = Document_.CanKeepWeatherStart(climate) == false;
    if (shouldRemoveStart == true && confirmWeatherStartRemoval() == false)
    {
        mEnvironmentPanel->ShowStatus(
            QStringLiteral("The climate was not applied. Choose another starting state in the Compare tab, or keep its "
                           "preset and region."));
        return;
    }
    QString error;
    if (Document_.SetClimate(climate, error, shouldRemoveStart) == false)
    {
        mEnvironmentPanel->ShowStatus(error);
        return;
    }
    mEnvironmentPanel->SetCommittedClimate(Document_.Draft().value(WORLD_CLIMATE),
                                           Document_.HasBuiltInSchema() == true,
                                           true);
    Render();
    Snapshot();
    const QString message =
        climate.isUndefined() == true
            ? QStringLiteral("Climate removed. Undo restores it.")
            : QStringLiteral("Climate applied. Undo is available, and Play uses it after you save.");
    mEnvironmentPanel->ShowStatus(message);
    Changed(message);
}
bool WorldWorkspace::canEditEnvironment()
{
    if (SceneBusy() == true || Pending_ == true)
    {
        mComparisonPanel->ShowStatus(QStringLiteral("Apply or discard the pending World edits and wait for the scene "
                                                    "to finish, then try again."));
        return false;
    }
    return true;
}
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the refusal, then the message of an accepted edit.
void WorldWorkspace::finishEnvironmentEdit(bool isAccepted, const QString& error, const QString& message)
{
    if (isAccepted == false)
    {
        mComparisonPanel->ShowStatus(error);
        return;
    }
    Render();
    Snapshot();
    mComparisonPanel->ShowStatus(message);
    Changed(message);
}
void WorldWorkspace::generateClimate(const WorldClimateRequest& request)
{
    content::procedural::EnvironmentFieldSet fields;
    QString error;
    if (TryBuildClimateTerrainFields(Document_, request.Terrain.Key, false, fields, error) == false)
    {
        mEnvironmentPanel->ShowStatus(QStringLiteral("%1 To generate without it, choose No terrain.").arg(error));
        return;
    }
    mEnvironmentPanel->GenerateDraft(request, fields);
}
void WorldWorkspace::updateClimateOverlay()
{
    QJsonValue climate = QJsonValue::Undefined;
    QList<QList<foundation::math::Vector3>> windLinesWorld;
    if (mWorldLists->currentWidget() == mEnvironmentPanel)
    {
        climate = mEnvironmentPanel->GetDraft();
        windLinesWorld = mEnvironmentPanel->GetWindLines();
    }
    Render_->GetViewport().GetObjectInteraction().SetClimateOverlay(climate, windLinesWorld);
    Scene_->GetViewport().GetObjectInteraction().SetClimateOverlay(climate, windLinesWorld);
}
void WorldWorkspace::selectLight(const WorldLightRow& row)
{
    // Like a hierarchy click, a light selection never replaces an inspector holding unapplied edits.
    if (Pending_ == true)
    {
        return;
    }
    for (const QString& key : row.EntityKeys)
    {
        if (SelectEntity(key) == true)
        {
            return;
        }
    }
    Selected_.clear();
    mSelectedEntities.clear();
    Render();
    Changed();
}
void WorldWorkspace::addLightGroup(const WorldLightRow& row)
{
    InspectorSection* section = new InspectorSection(QStringLiteral("Light"), QStringLiteral("importedLight"), nullptr);
    section->setObjectName(QStringLiteral("worldLight"));
    section->SetIcon(EditorIcon::Lighting);
    QWidget* group = &section->GetFields();
    QFormLayout* rows = new QFormLayout(group);
    ConfigureInspectorForm(*rows);
    const QString origin = row.Origin == WorldLightOrigin::Missing
                               ? row.Detail
                               : QStringLiteral("Imported with the scene; it has no World entity. Switch it in the "
                                                "Lights list. Its values change only when the scene is re-imported.");
    QLabel* help = new QLabel(origin, group);
    help->setObjectName(QStringLiteral("worldLightHelp"));
    help->setTextFormat(Qt::PlainText);
    help->setWordWrap(true);
    rows->addRow(help);
    QLabel* name = new QLabel(row.Label, group);
    MarkReadOnlyValue(*name);
    AddInspectorRow(*rows, QStringLiteral("Name"), *name);
    QString state = row.IsEnabled == true ? QStringLiteral("On") : QStringLiteral("Off");
    if (row.Origin == WorldLightOrigin::Missing)
    {
        state = QStringLiteral("Off (missing from the scene)");
    }
    QLabel* switchState = new QLabel(state, group);
    MarkReadOnlyValue(*switchState);
    AddInspectorRow(*rows, QStringLiteral("Switch"), *switchState);
    for (const WorldLightProperty& property : row.Properties)
    {
        QLabel* value = new QLabel(property.Value, group);
        value->setObjectName(QStringLiteral("worldLight:") + property.Label);
        value->setTextFormat(Qt::PlainText);
        value->setWordWrap(true);
        MarkReadOnlyValue(*value);
        AddInspectorRow(*rows, property.Label, *value);
    }
    Inspector_->addWidget(section);
}
void WorldWorkspace::updateShownRenderPreview(bool isSceneShown)
{
    RenderPreview* shown = isSceneShown == true ? &Scene_->GetRenderPreview() : &Render_->Preview();
    shown->SetSurfaceBakeWorldPath(Path_);
    if (shown != mShownRenderPreviewOrNull)
    {
        mShownRenderPreviewOrNull = shown;
        mComparisonPanel->SetPreview(shown);
        Q_EMIT RenderPreviewChanged();
    }
}
void WorldWorkspace::addSubstituteLight(bool isSpot)
{
    if (Pending_ == true || SceneBusy() == true || mAddEntity->isEnabled() == false)
    {
        Changed(QStringLiteral("Apply pending edits and try adding the substitute light when the World is ready."));
        return;
    }
    QString id;
    QString error;
    if (CreateWorldSubstituteLight(Document_, mEntropy, Scene_->PreviewScene(), Selected_, isSpot, id, error) == false)
    {
        Changed(error);
        return;
    }
    Selected_ = id;
    mSelectedEntities = {id};
    Render();
    Snapshot();
    Changed(QStringLiteral(
        "Substitute light added and the fixture mesh set to Display-only. Tune the light in Properties."));
}

void WorldWorkspace::linkSubstituteLights()
{
    if (Pending_ == true || SceneBusy() == true)
    {
        Changed(QStringLiteral("Apply pending edits and wait for the World to finish before linking lights."));
        return;
    }
    const QString meshId = Selected_;
    const QString worldPath = Path_;
    QDialog* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName(QStringLiteral("worldLinkSubstituteLightsDialog"));
    dialog->setWindowTitle(QStringLiteral("Link Existing Lights"));
    QVBoxLayout* layout = new QVBoxLayout(dialog);
    QLabel* help = new QLabel(QStringLiteral("Select the lights to attach to this mesh. "
                                             "They keep their world positions and aim."),
                              dialog);
    help->setWordWrap(true);
    layout->addWidget(help);
    QListWidget* lights = new QListWidget(dialog);
    lights->setObjectName(QStringLiteral("worldAvailableSubstituteLights"));
    lights->setAccessibleName(QStringLiteral("Available Point Lights and Spotlights"));
    ConfigureItemSelection(*lights);
    layout->addWidget(lights);
    const auto getFixtureId = [](const QJsonObject& entity) {
        const QJsonObject components = entity.value(QStringLiteral("components")).toObject();
        return components.value(QStringLiteral("light")).toObject().value(WORLD_LIGHT_FIXTURE_MESH).toString();
    };
    QList<QJsonObject> linkable;
    for (const QJsonValue entry : Document_.Draft().value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = entry.toObject();
        if (CanLinkWorldSubstituteLight(entity) == true && getFixtureId(entity) != meshId)
        {
            linkable.append(entity);
        }
    }
    const QStringList names = Document_.GetEntityChoiceNames(linkable);
    for (qsizetype i = 0; i < linkable.size(); ++i)
    {
        const QString& name = names[i];
        const QString fixtureId = getFixtureId(linkable[i]);
        const QString label =
            fixtureId.isEmpty() == true
                ? name
                : QStringLiteral("%1 (move from %2)")
                      .arg(name, Document_.Entity(fixtureId).value(QStringLiteral("name")).toString());
        QListWidgetItem* item = new QListWidgetItem(label, lights);
        item->setData(Qt::UserRole, Document_.GetEntityKey(linkable[i]));
    }
    QLabel* problem = new QLabel(dialog);
    problem->setTextFormat(Qt::PlainText);
    problem->setWordWrap(true);
    problem->setVisible(false);
    layout->addWidget(problem);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, dialog);
    QPushButton* selectAll = buttons->addButton(QStringLiteral("Select All"), QDialogButtonBox::ActionRole);
    selectAll->setObjectName(QStringLiteral("worldSelectAllSubstituteLights"));
    QPushButton* link = buttons->addButton(QStringLiteral("Link Selected Lights"), QDialogButtonBox::AcceptRole);
    link->setObjectName(QStringLiteral("worldApplySubstituteLightLinks"));
    link->setEnabled(false);
    selectAll->setEnabled(lights->count() > 0);
    layout->addWidget(buttons);
    if (lights->count() == 0)
    {
        help->setText(QStringLiteral("There are no other editable Point Lights or Spotlights in this World."));
    }
    connect(selectAll, &QPushButton::clicked, lights, &QListWidget::selectAll);
    connect(lights, &QListWidget::itemSelectionChanged, dialog, [lights, link, problem]() {
        link->setEnabled(lights->selectedItems().isEmpty() == false);
        problem->hide();
    });
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, dialog, [this, dialog, meshId, worldPath, lights, problem]() {
        QString error;
        if (Pending_ == true || SceneBusy() == true || Path_ != worldPath || Selected_ != meshId)
        {
            error = QStringLiteral("The World changed. Cancel, select the fixture mesh again, then retry.");
        }
        else
        {
            QStringList selectedIds;
            for (const QListWidgetItem* item : lights->selectedItems())
            {
                selectedIds.append(item->data(Qt::UserRole).toString());
            }
            if (LinkWorldSubstituteLights(Document_, Scene_->PreviewScene(), meshId, selectedIds, error) == true)
            {
                if (selectedIds.size() == 1)
                {
                    Selected_ = selectedIds.first();
                    mSelectedEntities = {Selected_};
                }
                dialog->accept();
                Render();
                Snapshot();
                Changed(
                    selectedIds.size() == 1
                        ? QStringLiteral("Light linked and the mesh set to Display-only.")
                        : QStringLiteral("%1 lights linked and the mesh set to Display-only.").arg(selectedIds.size()));
                return;
            }
        }
        problem->setText(error);
        problem->show();
    });
    lights->setFocus();
    dialog->open();
}

void WorldWorkspace::addSubstituteLightActions(QFormLayout& inoutRows)
{
    QPushButton* addLight = new QPushButton(QStringLiteral("Add Substitute Light"), inoutRows.parentWidget());
    addLight->setObjectName(QStringLiteral("worldAddSubstituteLight"));
    addLight->setToolTip(QStringLiteral("Add an editable fixture light and set this mesh to Display-only."));
    QMenu* choices = new QMenu(addLight);
    choices->addAction(QStringLiteral("Point Light"), this, [this]() { addSubstituteLight(false); });
    choices->addAction(QStringLiteral("Spotlight"), this, [this]() { addSubstituteLight(true); });
    addLight->setMenu(choices);
    inoutRows.addRow(addLight);

    QPushButton* linkLight = new QPushButton(QStringLiteral("Link Existing Lights…"), inoutRows.parentWidget());
    linkLight->setObjectName(QStringLiteral("worldLinkSubstituteLight"));
    linkLight->setToolTip(QStringLiteral("Attach lights to this mesh while keeping their world positions and aim."));
    connect(linkLight, &QPushButton::clicked, this, &WorldWorkspace::linkSubstituteLights);
    inoutRows.addRow(linkLight);
    const QString meshId = Selected_;
    for (const QJsonValue entry : Document_.Draft().value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = entry.toObject();
        const QJsonObject light =
            entity.value(QStringLiteral("components")).toObject().value(QStringLiteral("light")).toObject();
        const QString fixtureId = light.value(WORLD_LIGHT_FIXTURE_MESH).toString();
        const QString id = Document_.GetEntityKey(entity);
        const QString name = entity.value(QStringLiteral("name")).toString();
        if (fixtureId == meshId)
        {
            QPushButton* openLight = new QPushButton(name, inoutRows.parentWidget());
            openLight->setToolTip(QStringLiteral("Select the light attached to this fixture."));
            connect(openLight, &QPushButton::clicked, this, [this, id]() { static_cast<void>(SelectEntity(id)); });
            AddInspectorRow(inoutRows, QStringLiteral("Substitute light"), *openLight);
        }
    }
}

void WorldWorkspace::addMaterialGroup()
{
    InspectorSection* section = new InspectorSection(QStringLiteral("Material"), QStringLiteral("material"), nullptr);
    section->setObjectName(QStringLiteral("worldMaterial"));
    section->SetIcon(EditorIcon::Material);
    QWidget* group = &section->GetFields();
    QFormLayout* rows = new QFormLayout(group);
    ConfigureInspectorForm(*rows);
    const RenderScene& presented = Scene_->PreviewScene();
    const resources::SceneMaterial* materialOrNull = GetSceneObjectMaterialOrNull(presented, Selected_);
    const QJsonObject scene = ReadWorldSceneSlot(Document_.Entity(Selected_));
    const QJsonObject localCoating = scene.value(QStringLiteral("coating")).toObject();
    const QJsonObject sharedCoating = Document_.GetSharedCoating(Document_.GetInheritedMaterialId(scene));
    const QJsonObject coating = localCoating.isEmpty() == true ? sharedCoating : localCoating;
    const bool canEditCoating =
        materialOrNull != nullptr && content::scene_format::IsCoatedModel(materialOrNull->Scattering.Model) == true;
    const bool isHairCardSlot = scene.contains(QStringLiteral("hair_card"));
    const bool isSkinSlot = scene.contains(QStringLiteral("skin"));
    QVector<MaterialPropertyRow> properties;
    if (DescribeSceneObjectMaterial(presented, Selected_, properties) == false)
    {
        QLabel* pending =
            new QLabel(QStringLiteral("Material values appear once the viewport has loaded the scene."), group);
        pending->setWordWrap(true);
        rows->addRow(pending);
    }
    for (const MaterialPropertyRow& property : properties)
    {
        if ((canEditCoating == true && property.IsCoatingParameter == true) ||
            (isHairCardSlot == true && property.IsHairCardParameter == true) ||
            (isSkinSlot == true && property.IsSkinParameter == true))
        {
            continue;
        }
        // A texture reference ("1024 × 512 · sRGB") stays on one line beside its thumbnail, shortened in the middle
        // when the panel is narrow, rather than wrapping into a column of fragments.
        const bool isReference = property.Thumbnail.isNull() == false;
        QLabel* value =
            isReference == true ? new ElidedLabel(property.Value, group) : new QLabel(property.Value, group);
        value->setObjectName(QStringLiteral("worldMaterial:") + property.Label);
        value->setTextFormat(Qt::PlainText);
        if (isReference == false)
        {
            value->setWordWrap(true);
        }
        // Labels stay short enough for the label column ("Reflectance", not "Reflectance (linear RGB)"); what they
        // leave out, and which texture a reference is, read in the tooltip of the label and the value.
        const QString detail = property.Detail.isEmpty() == true ? property.Value : property.Detail;
        if (isReference == true || property.Detail.isEmpty() == false)
        {
            value->setToolTip(detail);
        }
        MarkReadOnlyValue(*value);
        const auto addRow = [&rows, &property](QWidget& inoutField) {
            InspectorLabel& label = AddInspectorRow(*rows, property.Label, inoutField);
            if (property.Detail.isEmpty() == false)
            {
                label.setToolTip(property.Label + QLatin1Char('\n') + property.Detail);
            }
        };
        if (property.Swatch.isValid() == false && property.Thumbnail.isNull() == true)
        {
            addRow(*value);
            continue;
        }
        // A colour or texture row leads with what it looks like, then its numbers.
        QWidget* row = new QWidget(group);
        QHBoxLayout* rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(0, 0, 0, 0);
        if (property.Swatch.isValid() == true)
        {
            rowLayout->addWidget(new ColourChip(property.Swatch, row));
        }
        if (property.Thumbnail.isNull() == false)
        {
            QLabel* thumbnail = new QLabel(row);
            thumbnail->setObjectName(QStringLiteral("worldMaterialThumbnail:") + property.Label);
            // Swatch-sized beside its text: what the texture looks like at a glance, not a large square.
            const qreal pixelRatio = thumbnail->devicePixelRatioF();
            QPixmap swatch = QPixmap::fromImage(
                property.Thumbnail.scaled(QSize(MATERIAL_SWATCH_EXTENT, MATERIAL_SWATCH_EXTENT) * pixelRatio,
                                          Qt::KeepAspectRatio,
                                          Qt::SmoothTransformation));
            swatch.setDevicePixelRatio(pixelRatio);
            thumbnail->setPixmap(swatch);
            thumbnail->setToolTip(detail);
            thumbnail->setAccessibleName(property.Label + QStringLiteral(" preview"));
            rowLayout->addWidget(thumbnail);
        }
        rowLayout->addWidget(value, 1);
        addRow(*row);
    }
    if (scene.contains(QStringLiteral("cliff_repeat_metres")) == true ||
        (materialOrNull != nullptr && materialOrNull->Repeat == true && materialOrNull->IsAlphaMasked == false &&
         materialOrNull->SurfaceTexture != content::scene_format::NO_TEXTURE &&
         materialOrNull->EmissionTexture == content::scene_format::NO_TEXTURE &&
         materialOrNull->Scattering.Model == content::scene_format::MaterialModel::MetallicRoughness))
    {
        const QString key = QStringLiteral("scene/cliff_repeat_metres");
        constexpr foundation::int32 FLOAT32_ROUND_TRIP_DIGITS = 9;
        const QString text = QString::number(scene.value(QStringLiteral("cliff_repeat_metres")).toDouble(),
                                             'g',
                                             FLOAT32_ROUND_TRIP_DIGITS);
        QLineEdit* field = new QLineEdit(text, group);
        field->setObjectName(QStringLiteral("worldField:") + key);
        field->setProperty("initialRepeat", text);
        field->setToolTip(QStringLiteral("Raster only. Enter the tile width in World metres or zero for mesh UVs."));
        Fields_.insert(key, field);
        connect(field, &QLineEdit::textEdited, this, &WorldWorkspace::markInspectorPendingWithoutPreview);
        AddInspectorRow(*rows, QStringLiteral("Cliff repeat (m)"), *field);
    }
    if (materialOrNull != nullptr &&
        materialOrNull->Scattering.Model != content::scene_format::MaterialModel::Unresolved &&
        (materialOrNull->Emission != foundation::math::Vector3{} || materialOrNull->IsEmissionDisplayOnly == true ||
         scene.contains(QStringLiteral("emission_mode")) == true))
    {
        QComboBox* mode = new QComboBox(group);
        const QString key = QStringLiteral("scene/emission_mode");
        mode->setObjectName(QStringLiteral("worldField:") + key);
        mode->addItem(QStringLiteral("Inherited"), QString());
        mode->addItem(QStringLiteral("Physical"), QStringLiteral("physical"));
        mode->addItem(QStringLiteral("Display-only"), QStringLiteral("display_only"));
        mode->setCurrentIndex(mode->findData(scene.value(QStringLiteral("emission_mode")).toString()));
        mode->setToolTip(QStringLiteral("Display-only keeps the authored glow in direct Raster views. "
                                        "It emits no light in reflections, bakes, or reference views. To dim the glow "
                                        "with a linked light, select the light and turn on Glow follows light."));
        connect(mode, &QComboBox::currentIndexChanged, this, &WorldWorkspace::markInspectorPending);
        Fields_.insert(key, mode);
        AddInspectorRow(*rows, QStringLiteral("Emission mode"), *mode);
        if (Document_.HasBuiltInSchema() == true && materialOrNull->Emission != foundation::math::Vector3{})
        {
            addSubstituteLightActions(*rows);
        }
    }
    if (materialOrNull != nullptr &&
        materialOrNull->Scattering.Model == content::scene_format::MaterialModel::Unresolved)
    {
        addMaterialRepair(*rows);
    }
    else if (scene.contains(QStringLiteral("project_brdf")) == false &&
             Document_.GetSceneMaterialDefinition(Document_.GetInheritedMaterialId(scene)).isEmpty() == false)
    {
        addCreatedMaterial(*rows);
    }
    if (canEditCoating == true)
    {
        QLabel* help = new QLabel(
            localCoating.isEmpty() == true
                ? QStringLiteral("This slot inherits its coating. Apply Changes creates a slot-only instance. "
                                 "Apply to Shared Coating edits the inherited instance for all its slots.")
                : QStringLiteral("This slot has its own coating instance. Use Inherited Coating to rejoin "
                                 "the shared instance."),
            group);
        help->setWordWrap(true);
        rows->addRow(help);
        QPushButton* open = new QPushButton(QStringLiteral("Edit Material…"), group);
        open->setObjectName(QStringLiteral("worldEditMaterial"));
        connect(open, &QPushButton::clicked, this, [this]() {
            QString error;
            if (openMaterialDocument(Selected_, error) == false)
            {
                Changed(error);
            }
        });
        rows->addRow(open);
        for (const CoatingField& property : GetCoatingFields(materialOrNull->Scattering.Model))
        {
            const QJsonValue authored = property.Read(coating);
            const QJsonValue initial =
                authored.isDouble() == true
                    ? authored
                    : QJsonValue(static_cast<foundation::float64>(property.Read(materialOrNull->Scattering)));
            QLineEdit* field = new QLineEdit(group);
            SetCoatingInput(*field, initial);
            const QString fieldKey = QStringLiteral("scene/coating/") + property.GetName();
            field->setObjectName(QStringLiteral("worldField:") + fieldKey);
            Fields_.insert(fieldKey, field);
            connect(field, &QLineEdit::textEdited, this, &WorldWorkspace::markInspectorPendingWithoutPreview);
            AddInspectorRow(*rows, QString::fromUtf8(property.Label), *field);
        }
        if (localCoating.isEmpty() == true)
        {
            QPushButton* shared = new QPushButton(QStringLiteral("Apply to Shared Coating"), group);
            shared->setObjectName(QStringLiteral("worldApplySharedCoating"));
            shared->setEnabled(Pending_ == true && SceneBusy() == false);
            connect(shared, &QPushButton::clicked, this, &WorldWorkspace::applySharedCoating);
            rows->addRow(shared);
        }
    }
    if (localCoating.isEmpty() == false && scene.contains(QStringLiteral("project_brdf")) == false)
    {
        QPushButton* restore = new QPushButton(QStringLiteral("Use Inherited Coating"), group);
        restore->setObjectName(QStringLiteral("worldRestoreCoating"));
        connect(restore, &QPushButton::clicked, this, &WorldWorkspace::restoreInheritedCoating);
        rows->addRow(restore);
    }
    addMaterialModelControls(*rows, materialOrNull, scene);
    addHairCardControls(*rows, materialOrNull, scene);
    addSkinControls(*rows, materialOrNull, scene);
    addEyeControls(*rows, materialOrNull, scene);
    addProjectBrdfControls(*rows, materialOrNull, scene);
    Inspector_->addWidget(section);
}

void WorldWorkspace::addMaterialModelControls(QFormLayout& inoutRows,
                                              const resources::SceneMaterial* materialOrNull,
                                              const QJsonObject& placement)
{
    using content::scene_format::MaterialModel;
    // Offer material conversions only on an ordinary resolved reflection slot that is not already coated and
    // carries no override that would lose data. A project BRDF, hair card or skin slot returns to its material first;
    // an unresolved slot uses Create material from import instead.
    if (materialOrNull == nullptr || placement.contains(QStringLiteral("project_brdf")) == true ||
        placement.contains(QStringLiteral("hair_card")) == true || placement.contains(QStringLiteral("skin")) == true ||
        placement.contains(QStringLiteral("eye")) == true ||
        materialOrNull->Scattering.Model == MaterialModel::Unresolved ||
        materialOrNull->Scattering.Model == MaterialModel::MediumInterface ||
        content::scene_format::IsCoatedModel(materialOrNull->Scattering.Model) == true)
    {
        return;
    }
    const QString source = Document_.GetInheritedMaterialId(placement);
    if (source.isEmpty() == true || Document_.GetSceneMaterialDefinition(source).isEmpty() == false)
    {
        return;
    }
    if (materialOrNull->Scattering.Model == MaterialModel::MetallicRoughness &&
        materialOrNull->IsAlphaMasked == false && materialOrNull->SurfaceTexture == content::scene_format::NO_TEXTURE &&
        materialOrNull->EmissionTexture == content::scene_format::NO_TEXTURE)
    {
        QAction& makeDiffuse =
            AddMaterialPreset(inoutRows,
                              *materialOrNull,
                              MaterialPresetWords{QStringLiteral("worldMakeDiffuse"),
                                                  QStringLiteral("Make Diffuse…"),
                                                  QStringLiteral("Convert this slot to a plain diffuse material.")});
        makeDiffuse.setEnabled(Pending_ == false && SceneBusy() == false);
        connect(&makeDiffuse, &QAction::triggered, this, [this, source]() {
            createImportedMaterial(source, QString::fromLatin1(CREATED_MATERIAL_DIFFUSE));
        });
    }
    QAction& assign =
        AddMaterialPreset(inoutRows,
                          *materialOrNull,
                          MaterialPresetWords{QStringLiteral("worldMakeCoatedDiffuse"),
                                              QStringLiteral("Make Coated Diffuse…"),
                                              QStringLiteral("Add a clear coat over this slot's base colour.")});
    assign.setEnabled(Pending_ == false && SceneBusy() == false);
    connect(&assign, &QAction::triggered, this, [this, source]() {
        createImportedMaterial(source, QString::fromLatin1(CREATED_MATERIAL_COATED_DIFFUSE));
    });
    QAction& paint = AddMaterialPreset(
        inoutRows,
        *materialOrNull,
        MaterialPresetWords{
            QStringLiteral("worldMakeCoatedConductor"),
            QStringLiteral("Make Coated Conductor…"),
            QStringLiteral("Make this slot metallic paint: a clear coat over a conductor of its base colour.")});
    paint.setEnabled(Pending_ == false && SceneBusy() == false);
    connect(&paint, &QAction::triggered, this, [this, source]() {
        createImportedMaterial(source, QString::fromLatin1(CREATED_MATERIAL_COATED_CONDUCTOR));
    });
}

void WorldWorkspace::addHairCardControls(QFormLayout& inoutRows,
                                         const resources::SceneMaterial* materialOrNull,
                                         const QJsonObject& placement)
{
    using content::scene_format::MaterialModel;
    QWidget* group = inoutRows.parentWidget();
    if (placement.contains(QStringLiteral("hair_card")) == false)
    {
        // Any resolved surface can become a card; a project BRDF slot first returns to its inherited material.
        if (materialOrNull == nullptr || placement.contains(QStringLiteral("project_brdf")) == true ||
            placement.contains(QStringLiteral("skin")) == true || placement.contains(QStringLiteral("eye")) == true ||
            materialOrNull->Scattering.Model == MaterialModel::Unresolved ||
            materialOrNull->Scattering.Model == MaterialModel::MediumInterface ||
            materialOrNull->Scattering.Model == MaterialModel::HairCard)
        {
            return;
        }
        QAction& assign = AddMaterialPreset(
            inoutRows,
            *materialOrNull,
            MaterialPresetWords{
                QStringLiteral("worldAssignHairCard"),
                QStringLiteral("Make Hair Card"),
                QStringLiteral("Shade this slot as a two-sided hair card with strand-aligned highlights.")});
        connect(&assign, &QAction::triggered, this, [this]() { assignHairCard(true); });
        return;
    }
    const QJsonObject hair = placement.value(QStringLiteral("hair_card")).toObject();
    QLabel* help = new QLabel(QStringLiteral("This slot is a hair card. Its highlights follow the strand direction, "
                                             "measured from the surface tangent (increasing texture U) toward the "
                                             "bitangent. Apply Changes updates the viewport."),
                              group);
    help->setWordWrap(true);
    inoutRows.addRow(help);
    for (const HairCardField& field : HAIR_CARD_FIELDS)
    {
        const QString key = QString::fromLatin1(field.Key);
        QLineEdit* input = new QLineEdit(group);
        SetCoatingInput(*input, hair.value(key));
        const QString fieldKey = QStringLiteral("scene/hair_card/") + key;
        input->setObjectName(QStringLiteral("worldField:") + fieldKey);
        Fields_.insert(fieldKey, input);
        connect(input, &QLineEdit::textEdited, this, &WorldWorkspace::markInspectorPendingWithoutPreview);
        AddInspectorRow(inoutRows, QString::fromUtf8(field.Label), *input);
    }
    if (materialOrNull != nullptr && materialOrNull->IsAlphaMasked == true)
    {
        // The cutoff is offered only where the imported material has a mask to cut.
        const QString key = QString::fromLatin1(HAIR_CARD_CUTOFF_KEY);
        QLineEdit* input = new QLineEdit(group);
        SetCoatingInput(*input,
                        hair.contains(key) == true
                            ? hair.value(key)
                            : QJsonValue(static_cast<foundation::float64>(materialOrNull->AlphaCutoff)));
        const QString fieldKey = QStringLiteral("scene/hair_card/") + key;
        input->setObjectName(QStringLiteral("worldField:") + fieldKey);
        Fields_.insert(fieldKey, input);
        connect(input, &QLineEdit::textEdited, this, &WorldWorkspace::markInspectorPendingWithoutPreview);
        AddInspectorRow(inoutRows, MakeHairCardCutoffProperty().value(QStringLiteral("label")).toString(), *input);
    }
    QLabel* error = new QLabel(group);
    error->setObjectName(QStringLiteral("worldHairCardError"));
    error->setTextFormat(Qt::PlainText);
    error->setWordWrap(true);
    error->setVisible(false);
    inoutRows.addRow(error);
    QPushButton* restore = new QPushButton(QStringLiteral("Use Inherited Material"), group);
    restore->setObjectName(QStringLiteral("worldRestoreHairCard"));
    connect(restore, &QPushButton::clicked, this, [this]() { assignHairCard(false); });
    inoutRows.addRow(restore);
}

void WorldWorkspace::assignHairCard(bool isAssigned)
{
    if (Pending_ == true || SceneBusy() == true)
    {
        return;
    }
    const QJsonObject entity = Document_.Entity(Selected_);
    QJsonObject scene = ReadWorldSceneSlot(entity);
    if (isAssigned == true && scene.contains(QStringLiteral("coating")) == true)
    {
        QMessageBox confirmation(QMessageBox::Question,
                                 QStringLiteral("Make hair card"),
                                 QStringLiteral("Replace this slot's coating with a hair card?"),
                                 QMessageBox::Cancel,
                                 this);
        confirmation.setInformativeText(
            QStringLiteral("The slot's own coating instance is removed. Undo restores it."));
        QPushButton* replace = confirmation.addButton(QStringLiteral("Replace Coating"), QMessageBox::AcceptRole);
        replace->setObjectName(QStringLiteral("worldConfirmHairCard"));
        confirmation.setDefaultButton(QMessageBox::Cancel);
        confirmation.exec();
        if (confirmation.clickedButton() != replace)
        {
            Changed(QStringLiteral("The slot keeps its coating."));
            return;
        }
        scene.remove(QStringLiteral("coating"));
    }
    if (isAssigned == true)
    {
        scene.insert(QStringLiteral("hair_card"), MakeDefaultHairCard());
    }
    else
    {
        scene.remove(QStringLiteral("hair_card"));
    }
    QString error;
    if (Document_.Edit(Selected_,
                       entity.value(QStringLiteral("components")).toObject(),
                       entity.value(QStringLiteral("name")).toString(),
                       error,
                       &scene,
                       isAssigned == true ? "Make Hair Card" : "Restore Material") == false)
    {
        Changed(error);
        return;
    }
    Snapshot();
    Changed(isAssigned == true ? QStringLiteral("Hair card assigned to this slot. Undo is available.")
                               : QStringLiteral("Inherited material restored. Undo is available."));
}

bool WorldWorkspace::readHairCardFields(QJsonObject& inoutScene, QString& outError, QWidget*& outInvalidOrNull)
{
    if (inoutScene.contains(QStringLiteral("hair_card")) == false)
    {
        return true;
    }
    QJsonObject hair = inoutScene.value(QStringLiteral("hair_card")).toObject();
    bool hasChanged = false;
    const auto readField = [&](const QString& key, const QJsonObject& property) {
        QLineEdit* fieldOrNull = qobject_cast<QLineEdit*>(Fields_.value(QStringLiteral("scene/hair_card/") + key));
        if (fieldOrNull == nullptr)
        {
            return true;
        }
        QJsonValue value;
        bool hasFieldChanged = false;
        if (ReadMaterialNumberInput(property, *fieldOrNull, value, hasFieldChanged, outError) == false)
        {
            outInvalidOrNull = fieldOrNull;
            return false;
        }
        if (hasFieldChanged == true)
        {
            hair.insert(key, value);
            hasChanged = true;
        }
        return true;
    };
    for (const HairCardField& field : HAIR_CARD_FIELDS)
    {
        if (readField(QString::fromLatin1(field.Key), field.MakeNumberProperty()) == false)
        {
            return false;
        }
    }
    if (readField(QString::fromLatin1(HAIR_CARD_CUTOFF_KEY), MakeHairCardCutoffProperty()) == false)
    {
        return false;
    }
    if (hasChanged == true)
    {
        inoutScene.insert(QStringLiteral("hair_card"), hair);
    }
    return true;
}

void WorldWorkspace::showHairCardError(const QWidget* invalidOrNull, const QString& error)
{
    QLabel* labelOrNull = findChild<QLabel*>(QStringLiteral("worldHairCardError"));
    if (labelOrNull == nullptr)
    {
        return;
    }
    const bool isHairCardField = invalidOrNull != nullptr && invalidOrNull->objectName().startsWith(
                                                                 QStringLiteral("worldField:scene/hair_card/")) == true;
    labelOrNull->setText(isHairCardField == true ? error : QString());
    labelOrNull->setVisible(isHairCardField == true);
}

void WorldWorkspace::addEyeControls(QFormLayout& inoutRows,
                                    const resources::SceneMaterial* materialOrNull,
                                    const QJsonObject& placement)
{
    QWidget* group = inoutRows.parentWidget();
    const QJsonValue authored = placement.value(QStringLiteral("eye"));
    if (authored.isObject() == false)
    {
        if (materialOrNull == nullptr || materialOrNull->IsAlphaMasked == true ||
            placement.contains(QStringLiteral("coating")) == true ||
            placement.contains(QStringLiteral("project_brdf")) == true ||
            placement.contains(QStringLiteral("hair_card")) == true ||
            placement.contains(QStringLiteral("skin")) == true)
        {
            return;
        }
        using content::scene_format::MaterialModel;
        const MaterialModel model = materialOrNull->Scattering.Model;
        if (model != MaterialModel::Eye && model != MaterialModel::MetallicRoughness && model != MaterialModel::Diffuse)
        {
            return;
        }
        QAction& assign = AddMaterialPreset(
            inoutRows,
            *materialOrNull,
            MaterialPresetWords{
                QStringLiteral("worldAssignEye"),
                QStringLiteral("Make Eye"),
                QStringLiteral("Use a refracting cornea on a spherical eyeball with front-projected UVs.")});
        connect(&assign, &QAction::triggered, this, [this]() { assignEye(true); });
        return;
    }
    const QJsonObject eye = authored.toObject();
    for (const content::scene_format::EyeField& field : content::scene_format::EYE_FIELDS)
    {
        const QString key = QString::fromLatin1(field.Key);
        const QString fieldKey = QStringLiteral("scene/eye/") + key;
        QLineEdit* input = new QLineEdit(group);
        SetCoatingInput(*input, eye.value(key));
        input->setObjectName(QStringLiteral("worldField:") + fieldKey);
        Fields_.insert(fieldKey, input);
        connect(input, &QLineEdit::textEdited, this, &WorldWorkspace::markInspectorPendingWithoutPreview);
        AddInspectorRow(inoutRows, MakeEyeNumberProperty(field).value(QStringLiteral("label")).toString(), *input);
    }
    QLabel* error = new QLabel(group);
    error->setObjectName(QStringLiteral("worldEyeError"));
    error->setTextFormat(Qt::PlainText);
    error->setWordWrap(true);
    error->setVisible(false);
    inoutRows.addRow(error);
    QPushButton* restore = new QPushButton(QStringLiteral("Use Inherited Material"), group);
    restore->setObjectName(QStringLiteral("worldRestoreEye"));
    connect(restore, &QPushButton::clicked, this, [this]() { assignEye(false); });
    inoutRows.addRow(restore);
}

void WorldWorkspace::assignEye(bool isAssigned)
{
    if (Pending_ == true || SceneBusy() == true)
    {
        return;
    }
    const QJsonObject entity = Document_.Entity(Selected_);
    QJsonObject scene = ReadWorldSceneSlot(entity);
    if (isAssigned == true)
    {
        content::scene_format::EyeParameters eye;
        const resources::SceneMaterial* materialOrNull =
            GetSceneObjectMaterialOrNull(Scene_->PreviewScene(), Selected_);
        if (materialOrNull != nullptr && materialOrNull->Scattering.Model == content::scene_format::MaterialModel::Eye)
        {
            eye = content::scene_format::GetEyeParameters(materialOrNull->Scattering);
        }
        scene.insert(QStringLiteral("eye"), MakeWorldEye(eye));
    }
    else
    {
        scene.remove(QStringLiteral("eye"));
    }
    QString error;
    if (Document_.Edit(Selected_,
                       entity.value(QStringLiteral("components")).toObject(),
                       entity.value(QStringLiteral("name")).toString(),
                       error,
                       &scene,
                       isAssigned == true ? "Make Eye" : "Restore Material") == false)
    {
        Changed(error);
        return;
    }
    Snapshot();
    Changed(isAssigned == true ? QStringLiteral("Eye assigned to this slot. Undo is available.")
                               : QStringLiteral("Inherited material restored. Undo is available."));
}

bool WorldWorkspace::readEyeFields(QJsonObject& inoutScene, QString& outError, QWidget*& outInvalidOrNull)
{
    if (inoutScene.contains(QStringLiteral("eye")) == false)
    {
        return true;
    }
    QJsonObject eye = inoutScene.value(QStringLiteral("eye")).toObject();
    for (const content::scene_format::EyeField& field : content::scene_format::EYE_FIELDS)
    {
        const QString key = QString::fromLatin1(field.Key);
        QLineEdit* inputOrNull = qobject_cast<QLineEdit*>(Fields_.value(QStringLiteral("scene/eye/") + key));
        if (inputOrNull == nullptr)
        {
            continue;
        }
        QJsonValue value;
        bool hasChanged = false;
        if (ReadMaterialNumberInput(MakeEyeNumberProperty(field), *inputOrNull, value, hasChanged, outError) == false)
        {
            outInvalidOrNull = inputOrNull;
            return false;
        }
        if (hasChanged == true)
        {
            eye.insert(key, value);
        }
    }
    QString invalidField;
    if (ReadWorldEye(eye, invalidField, outError) == false)
    {
        outInvalidOrNull = Fields_.value(QStringLiteral("scene/eye/") + invalidField);
        return false;
    }
    inoutScene.insert(QStringLiteral("eye"), eye);
    return true;
}

void WorldWorkspace::showEyeError(const QWidget* invalidOrNull, const QString& error)
{
    QLabel* labelOrNull = findChild<QLabel*>(QStringLiteral("worldEyeError"));
    if (labelOrNull == nullptr)
    {
        return;
    }
    const bool isEyeField =
        invalidOrNull != nullptr && invalidOrNull->objectName().startsWith(QStringLiteral("worldField:scene/eye/"));
    labelOrNull->setText(isEyeField == true ? error : QString());
    labelOrNull->setVisible(isEyeField == true);
}

void WorldWorkspace::addSkinControls(QFormLayout& inoutRows,
                                     const resources::SceneMaterial* materialOrNull,
                                     const QJsonObject& placement)
{
    using content::scene_format::MaterialModel;
    QWidget* group = inoutRows.parentWidget();
    if (placement.contains(QStringLiteral("skin")) == false)
    {
        // Any resolved surface can become skin; a project BRDF or hair-card slot first returns to its inherited
        // material.
        if (materialOrNull == nullptr || placement.contains(QStringLiteral("project_brdf")) == true ||
            placement.contains(QStringLiteral("hair_card")) == true ||
            placement.contains(QStringLiteral("eye")) == true ||
            materialOrNull->Scattering.Model == MaterialModel::Unresolved ||
            materialOrNull->Scattering.Model == MaterialModel::MediumInterface ||
            materialOrNull->Scattering.Model == MaterialModel::HairCard)
        {
            return;
        }
        QAction& assign = AddMaterialPreset(
            inoutRows,
            *materialOrNull,
            MaterialPresetWords{QStringLiteral("worldAssignSkin"),
                                QStringLiteral("Make Skin"),
                                QStringLiteral("Shade this slot as skin: light spreads under the surface.")});
        connect(&assign, &QAction::triggered, this, [this]() { assignSkin(true); });
        return;
    }
    const QJsonObject skin = placement.value(QStringLiteral("skin")).toObject();
    const QJsonArray distance = skin.value(QString::fromLatin1(SKIN_DISTANCE_KEY)).toArray();
    QLabel* help = new QLabel(QStringLiteral("This slot is skin. Light spreads under its surface over each colour's "
                                             "scattering distance, so model the object at real scale; human skin "
                                             "spreads red furthest, a few millimetres. The base colour scales the "
                                             "base colour map. The default render graph shows the spread. Apply "
                                             "Changes updates the viewport."),
                              group);
    help->setWordWrap(true);
    inoutRows.addRow(help);
    for (const SkinDistanceField& field : SKIN_DISTANCE_FIELDS)
    {
        QLineEdit* input = new QLineEdit(group);
        SetCoatingInput(*input, distance.at(static_cast<qsizetype>(field.Channel)).toDouble() * MILLIMETRES_PER_METRE);
        const QString fieldKey = QStringLiteral("scene/skin/") + QString::fromLatin1(field.Key);
        input->setObjectName(QStringLiteral("worldField:") + fieldKey);
        Fields_.insert(fieldKey, input);
        connect(input, &QLineEdit::textEdited, this, &WorldWorkspace::markInspectorPendingWithoutPreview);
        AddInspectorRow(inoutRows, QString::fromUtf8(field.Label), *input);
    }
    // The base colour and roughness show the slot's own values, or the inherited material's until edited.
    const QJsonArray baseColor = skin.value(QString::fromLatin1(SKIN_BASE_COLOR_KEY)).toArray();
    const QJsonValue roughness = skin.value(QString::fromLatin1(SKIN_ROUGHNESS_KEY));
    for (const SkinSurfaceField& field : SKIN_SURFACE_FIELDS)
    {
        QJsonValue value =
            field.IsRoughness() == true ? roughness : baseColor.at(static_cast<qsizetype>(field.Channel));
        if (value.isDouble() == true)
        {
            value = GetShortestFloat32Decimal(static_cast<foundation::float32>(value.toDouble()));
        }
        else if (materialOrNull != nullptr)
        {
            const foundation::math::Vector3& reflectance = materialOrNull->Reflectance;
            const foundation::StaticArray<foundation::float32, content::scene_format::MATERIAL_RGB_CHANNELS> inherited{
                {reflectance.X, reflectance.Y, reflectance.Z}};
            value = GetShortestFloat32Decimal(field.IsRoughness() == true ? materialOrNull->Roughness
                                                                          : inherited[field.Channel]);
        }
        if (value.isDouble() == false)
        {
            continue;
        }
        QLineEdit* input = new QLineEdit(group);
        SetCoatingInput(*input, value);
        const QString fieldKey = QStringLiteral("scene/skin/") + QString::fromLatin1(field.Key);
        input->setObjectName(QStringLiteral("worldField:") + fieldKey);
        Fields_.insert(fieldKey, input);
        connect(input, &QLineEdit::textEdited, this, &WorldWorkspace::markInspectorPendingWithoutPreview);
        AddInspectorRow(inoutRows, QString::fromUtf8(field.Label), *input);
    }
    QLabel* error = new QLabel(group);
    error->setObjectName(QStringLiteral("worldSkinError"));
    error->setTextFormat(Qt::PlainText);
    error->setWordWrap(true);
    error->setVisible(false);
    inoutRows.addRow(error);
    QPushButton* restore = new QPushButton(QStringLiteral("Use Inherited Material"), group);
    restore->setObjectName(QStringLiteral("worldRestoreSkin"));
    connect(restore, &QPushButton::clicked, this, [this]() { assignSkin(false); });
    inoutRows.addRow(restore);
}

void WorldWorkspace::assignSkin(bool isAssigned)
{
    if (Pending_ == true || SceneBusy() == true)
    {
        return;
    }
    const QJsonObject entity = Document_.Entity(Selected_);
    QJsonObject scene = ReadWorldSceneSlot(entity);
    if (isAssigned == true && scene.contains(QStringLiteral("coating")) == true)
    {
        QMessageBox confirmation(QMessageBox::Question,
                                 QStringLiteral("Make skin"),
                                 QStringLiteral("Replace this slot's coating with skin?"),
                                 QMessageBox::Cancel,
                                 this);
        confirmation.setInformativeText(
            QStringLiteral("The slot's own coating instance is removed. Undo restores it."));
        QPushButton* replace = confirmation.addButton(QStringLiteral("Replace Coating"), QMessageBox::AcceptRole);
        replace->setObjectName(QStringLiteral("worldConfirmSkin"));
        confirmation.setDefaultButton(QMessageBox::Cancel);
        confirmation.exec();
        if (confirmation.clickedButton() != replace)
        {
            Changed(QStringLiteral("The slot keeps its coating."));
            return;
        }
        scene.remove(QStringLiteral("coating"));
    }
    if (isAssigned == true)
    {
        scene.insert(QStringLiteral("skin"),
                     MakeDefaultSkin(GetSceneObjectMaterialOrNull(Scene_->PreviewScene(), Selected_)));
    }
    else
    {
        scene.remove(QStringLiteral("skin"));
    }
    QString error;
    if (Document_.Edit(Selected_,
                       entity.value(QStringLiteral("components")).toObject(),
                       entity.value(QStringLiteral("name")).toString(),
                       error,
                       &scene,
                       isAssigned == true ? "Make Skin" : "Restore Material") == false)
    {
        Changed(error);
        return;
    }
    Snapshot();
    Changed(isAssigned == true ? QStringLiteral("Skin assigned to this slot. Undo is available.")
                               : QStringLiteral("Inherited material restored. Undo is available."));
}

bool WorldWorkspace::readSkinFields(QJsonObject& inoutScene, QString& outError, QWidget*& outInvalidOrNull)
{
    if (inoutScene.contains(QStringLiteral("skin")) == false)
    {
        return true;
    }
    QJsonObject skin = inoutScene.value(QStringLiteral("skin")).toObject();
    QJsonArray distance = skin.value(QString::fromLatin1(SKIN_DISTANCE_KEY)).toArray();
    bool hasChanged = false;
    for (const SkinDistanceField& field : SKIN_DISTANCE_FIELDS)
    {
        QLineEdit* fieldOrNull =
            qobject_cast<QLineEdit*>(Fields_.value(QStringLiteral("scene/skin/") + QString::fromLatin1(field.Key)));
        if (fieldOrNull == nullptr)
        {
            continue;
        }
        QJsonValue millimetres;
        bool hasFieldChanged = false;
        if (ReadMaterialNumberInput(field.MakeNumberProperty(), *fieldOrNull, millimetres, hasFieldChanged, outError) ==
            false)
        {
            outInvalidOrNull = fieldOrNull;
            return false;
        }
        // An unchanged field keeps the stored metres exactly.
        if (hasFieldChanged == true)
        {
            distance.replace(static_cast<qsizetype>(field.Channel), millimetres.toDouble() / MILLIMETRES_PER_METRE);
            hasChanged = true;
        }
    }
    if (hasChanged == true)
    {
        skin.insert(QString::fromLatin1(SKIN_DISTANCE_KEY), distance);
    }
    // A changed base colour channel writes all three; an untouched base colour or roughness stays inherited.
    QJsonArray baseColor;
    bool hasBaseColorChanged = false;
    for (const SkinSurfaceField& field : SKIN_SURFACE_FIELDS)
    {
        QLineEdit* fieldOrNull =
            qobject_cast<QLineEdit*>(Fields_.value(QStringLiteral("scene/skin/") + QString::fromLatin1(field.Key)));
        if (fieldOrNull == nullptr)
        {
            continue;
        }
        QJsonValue number;
        bool hasFieldChanged = false;
        if (ReadMaterialNumberInput(field.MakeNumberProperty(), *fieldOrNull, number, hasFieldChanged, outError) ==
            false)
        {
            outInvalidOrNull = fieldOrNull;
            return false;
        }
        // The cook stores float32; the World keeps the shortest decimal that reads back as it ("0.7").
        number = GetShortestFloat32Decimal(static_cast<foundation::float32>(number.toDouble()));
        if (field.IsRoughness() == false)
        {
            baseColor.append(number);
            hasBaseColorChanged = hasBaseColorChanged == true || hasFieldChanged == true;
        }
        else if (hasFieldChanged == true)
        {
            skin.insert(QString::fromLatin1(SKIN_ROUGHNESS_KEY), number);
            hasChanged = true;
        }
    }
    if (hasBaseColorChanged == true &&
        baseColor.size() == static_cast<qsizetype>(content::scene_format::MATERIAL_RGB_CHANNELS))
    {
        skin.insert(QString::fromLatin1(SKIN_BASE_COLOR_KEY), baseColor);
        hasChanged = true;
    }
    if (hasChanged == true)
    {
        inoutScene.insert(QStringLiteral("skin"), skin);
    }
    return true;
}

void WorldWorkspace::showSkinError(const QWidget* invalidOrNull, const QString& error)
{
    QLabel* labelOrNull = findChild<QLabel*>(QStringLiteral("worldSkinError"));
    if (labelOrNull == nullptr)
    {
        return;
    }
    const bool isSkinField =
        invalidOrNull != nullptr && invalidOrNull->objectName().startsWith(QStringLiteral("worldField:scene/skin/"));
    labelOrNull->setText(isSkinField == true ? error : QString());
    labelOrNull->setVisible(isSkinField == true);
}

void WorldWorkspace::addProjectBrdfControls(QFormLayout& inoutRows,
                                            const resources::SceneMaterial* materialOrNull,
                                            const QJsonObject& placement)
{
    if (placement.contains(QStringLiteral("eye")) == true)
    {
        return;
    }
    using content::scene_format::MaterialModel;
    QWidget* group = inoutRows.parentWidget();
    const QJsonObject binding = placement.value(QStringLiteral("project_brdf")).toObject();
    const bool isProjectBrdf =
        materialOrNull != nullptr && materialOrNull->Scattering.Model == MaterialModel::ProjectBrdf;
    if (isProjectBrdf == true)
    {
        const QJsonValue initial = binding.value(QStringLiteral("roughness"));
        constexpr foundation::int32 FLOAT32_ROUND_TRIP_DIGITS = 9;
        const QString text =
            QString::number(initial.toDouble(static_cast<foundation::float64>(materialOrNull->Roughness)),
                            'g',
                            FLOAT32_ROUND_TRIP_DIGITS);
        QLineEdit* field = new QLineEdit(text, group);
        const QString key = QStringLiteral("scene/project_brdf/roughness");
        field->setObjectName(QStringLiteral("worldField:") + key);
        field->setProperty("initialRoughnessText", text);
        Fields_.insert(key, field);
        connect(field, &QLineEdit::textEdited, this, &WorldWorkspace::markInspectorPendingWithoutPreview);
        AddInspectorRow(inoutRows, QStringLiteral("Project BRDF roughness"), *field);
    }
    if (binding.isEmpty() == false)
    {
        QPushButton* restore = new QPushButton(QStringLiteral("Use Inherited Material"), group);
        restore->setObjectName(QStringLiteral("worldRestoreProjectBrdf"));
        connect(restore, &QPushButton::clicked, this, [this]() { assignProjectBrdf({}); });
        inoutRows.addRow(restore);
    }
    const RenderScene& scene = Scene_->PreviewScene();
    if (scene.Definition == nullptr)
    {
        return;
    }
    QHash<QString, QString> bindings;
    const QJsonArray entities = Document_.Draft().value(QStringLiteral("entities")).toArray();
    for (const QJsonValue value : entities)
    {
        const QJsonObject entity = value.toObject();
        const QJsonObject slot = ReadWorldSceneSlot(entity);
        if (slot.isEmpty() == false)
        {
            // A default World keys entities by UUID; GetEntityKey matches the presented object IDs either way.
            bindings.insert(Document_.GetEntityKey(entity), Document_.GetMaterialResourceId(slot));
        }
    }
    QComboBox* choices = new QComboBox(group);
    choices->setObjectName(QStringLiteral("worldProjectBrdfChoice"));
    choices->setAccessibleName(QStringLiteral("Project BRDF"));
    const QString current = Document_.GetMaterialResourceId(placement);
    // A project material is project-owned reflection data: a version-1 project BRDF or a closure program, such as
    // an Oren-Nayar lobe, imported from the project's provider scene.
    const auto isProjectMaterial = [](MaterialModel model) {
        return model == MaterialModel::ProjectBrdf || model == MaterialModel::Program;
    };
    const bool isAssignedProjectMaterial =
        materialOrNull != nullptr && isProjectMaterial(materialOrNull->Scattering.Model) == true;
    QSet<QString> listed;
    for (const PreviewObject& object : scene.Objects)
    {
        const QString identity = bindings.value(object.Id);
        if (identity.isEmpty() == true || listed.contains(identity) == true ||
            (isAssignedProjectMaterial == true && current == identity) || object.Surface < 0 ||
            static_cast<foundation::usize>(object.Surface) >= scene.Definition->Materials.GetSize())
        {
            continue;
        }
        const resources::SceneMaterial& material =
            scene.Definition->Materials[static_cast<foundation::usize>(object.Surface)];
        if (isProjectMaterial(material.Scattering.Model) == false)
        {
            continue;
        }
        const std::string_view name = material.Name.View();
        const QString display =
            QStringLiteral("%1 (%2)").arg(QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size())),
                                          object.Name);
        choices->addItem(display, identity);
        listed.insert(identity);
    }
    if (choices->count() > 0)
    {
        AddInspectorRow(inoutRows, QStringLiteral("Project BRDF"), *choices);
        QPlainTextEdit* scope = new QPlainTextEdit(group);
        scope->setObjectName(QStringLiteral("worldProjectBrdfScope"));
        scope->setAccessibleName(QStringLiteral("Existing users of the proposed project BRDF"));
        scope->setReadOnly(true);
        scope->setTabChangesFocus(true);
        constexpr foundation::int32 SCOPE_LINES = 5;
        scope->setFixedHeight(scope->fontMetrics().lineSpacing() * SCOPE_LINES);
        const auto updateScope = [this, choices, scope]() {
            const QString consumers = DescribeMaterialConsumers(Document_, choices->currentData().toString());
            scope->setPlainText(QStringLiteral("Assign to this slot only. Unchanged users:\n") + consumers);
        };
        connect(choices, &QComboBox::currentIndexChanged, scope, updateScope);
        updateScope();
        inoutRows.addRow(scope);
        QPushButton* assign = new QPushButton(QStringLiteral("Assign Project BRDF"), group);
        assign->setObjectName(QStringLiteral("worldAssignProjectBrdf"));
        connect(assign, &QPushButton::clicked, this, [this, choices]() {
            assignProjectBrdf(choices->currentData().toString());
        });
        inoutRows.addRow(assign);
    }
    else
    {
        delete choices;
    }
}

void WorldWorkspace::assignProjectBrdf(const QString& material)
{
    if (Pending_ == true || SceneBusy() == true)
    {
        return;
    }
    const QJsonObject entity = Document_.Entity(Selected_);
    QJsonObject scene = ReadWorldSceneSlot(entity);
    if (material.isEmpty() == true)
    {
        scene.remove(QStringLiteral("project_brdf"));
    }
    else
    {
        scene.insert(QStringLiteral("project_brdf"), QJsonObject{{QStringLiteral("material"), material}});
    }
    QString error;
    if (Document_.Edit(Selected_,
                       entity.value(QStringLiteral("components")).toObject(),
                       entity.value(QStringLiteral("name")).toString(),
                       error,
                       &scene,
                       "Change Material") == false)
    {
        Changed(error);
        return;
    }
    Snapshot();
    Changed(material.isEmpty() == true ? QStringLiteral("Inherited material restored. Undo is available.")
                                       : QStringLiteral("Project BRDF assigned to this slot. Undo is available."));
}

void WorldWorkspace::addMaterialRepair(QFormLayout& inoutRows)
{
    QWidget* group = inoutRows.parentWidget();
    QLabel* explanation = new QLabel(
        QStringLiteral("This imported PBRT material has no Ludus shading implementation. Map it to a material "
                       "already assigned to a supported slot in this World, or create a material from its "
                       "imported values."),
        group);
    explanation->setWordWrap(true);
    inoutRows.addRow(explanation);
    const QString source =
        Document_.ScenePlacement(Document_.Entity(Selected_)).value(QStringLiteral("material")).toString();
    const QJsonObject mappings = Document_.Draft()
                                     .value(QStringLiteral("scene"))
                                     .toObject()
                                     .value(QStringLiteral("material_mappings"))
                                     .toObject();
    QComboBox* replacements = new QComboBox(group);
    replacements->setObjectName(QStringLiteral("worldMaterialReplacement"));
    replacements->setAccessibleName(QStringLiteral("Replacement material"));
    const RenderScene& scene = Scene_->PreviewScene();
    QHash<QString, QString> bindings;
    const QJsonArray entities = Document_.Draft().value(QStringLiteral("entities")).toArray();
    for (const QJsonValue value : entities)
    {
        const QJsonObject entity = value.toObject();
        const QJsonObject placement = ReadWorldSceneSlot(entity);
        if (placement.isEmpty() == false && placement.contains(QStringLiteral("project_brdf")) == false)
        {
            bindings.insert(entity.value(QStringLiteral("id")).toString(),
                            placement.value(QStringLiteral("material")).toString());
        }
    }
    QSet<QString> listed;
    for (const PreviewObject& object : scene.Objects)
    {
        const QString identity = bindings.value(object.Id);
        if (identity.isEmpty() == true || identity == source || mappings.contains(identity) == true ||
            listed.contains(identity) == true)
        {
            continue;
        }
        if (scene.Definition == nullptr || object.Surface < 0 ||
            static_cast<foundation::usize>(object.Surface) >= scene.Definition->Materials.GetSize())
        {
            continue;
        }
        const resources::SceneMaterial& material =
            scene.Definition->Materials[static_cast<foundation::usize>(object.Surface)];
        if (material.Scattering.Model == content::scene_format::MaterialModel::Unresolved)
        {
            continue;
        }
        const std::string_view name = material.Name.View();
        const QString display =
            name.empty() == true
                ? object.Name
                : QStringLiteral("%1 (%2)").arg(QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size())),
                                                object.Name);
        replacements->addItem(display, identity);
        listed.insert(identity);
    }
    if (replacements->count() == 0)
    {
        replacements->addItem(QStringLiteral("Import a supported material to map this slot."));
        replacements->setEnabled(false);
    }
    AddInspectorRow(inoutRows, QStringLiteral("Replacement"), *replacements);
    QPushButton* map = new QPushButton(QStringLiteral("Map to existing material"), group);
    map->setObjectName(QStringLiteral("worldMapMaterial"));
    map->setEnabled(replacements->isEnabled() == true && Pending_ == false && SceneBusy() == false);
    connect(map, &QPushButton::clicked, this, [this, replacements, source]() {
        mapImportedMaterial(source, replacements->currentData().toString(), replacements->currentText());
    });
    inoutRows.addRow(map);
    QPushButton* create = new QPushButton(QStringLiteral("Create material from import…"), group);
    create->setObjectName(QStringLiteral("worldCreateMaterial"));
    create->setEnabled(Pending_ == false && SceneBusy() == false);
    connect(create, &QPushButton::clicked, this, [this, source]() { createImportedMaterial(source); });
    inoutRows.addRow(create);
}

void WorldWorkspace::addCreatedMaterial(QFormLayout& inoutRows)
{
    QWidget* group = inoutRows.parentWidget();
    const QString source = Document_.GetInheritedMaterialId(Document_.ScenePlacement(Document_.Entity(Selected_)));
    QLabel* explanation = new QLabel(
        QStringLiteral("This World created this material from an unsupported imported material. Every slot and "
                       "future import of the source material uses it."),
        group);
    explanation->setObjectName(QStringLiteral("worldCreatedMaterial"));
    explanation->setWordWrap(true);
    inoutRows.addRow(explanation);
    QPushButton* edit = new QPushButton(QStringLiteral("Edit created material…"), group);
    edit->setObjectName(QStringLiteral("worldEditCreatedMaterial"));
    edit->setEnabled(Pending_ == false && SceneBusy() == false);
    connect(edit, &QPushButton::clicked, this, [this, source]() { createImportedMaterial(source); });
    inoutRows.addRow(edit);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the source resource ID and the preferred model are distinct.
void WorldWorkspace::createImportedMaterial(const QString& source, const QString& preferredModel)
{
    const RenderScene& presented = Scene_->PreviewScene();
    const resources::SceneMaterial* materialOrNull = GetSceneObjectMaterialOrNull(presented, Selected_);
    if (Pending_ == true || SceneBusy() == true || source.isEmpty() == true || materialOrNull == nullptr ||
        presented.Definition == nullptr)
    {
        Changed(QStringLiteral("Finish the current World edit before creating a material."));
        return;
    }
    MaterialCreationRequest request;
    request.SourceId = source;
    const std::string_view name = materialOrNull->Name.View();
    request.SourceName = QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size()));
    request.KeptInputs = DescribeKeptMaterialInputs(*presented.Definition, *materialOrNull);
    request.Draft = Document_.GetSceneMaterialDefinition(source);
    request.IsEditing = request.Draft.isEmpty() == false;
    if (request.IsEditing == false)
    {
        request.Draft = preferredModel == QString::fromLatin1(CREATED_MATERIAL_COATED_DIFFUSE)
                            ? MakeCoatedDiffuseMaterialDraft(*materialOrNull)
                        : preferredModel == QString::fromLatin1(CREATED_MATERIAL_COATED_CONDUCTOR)
                            ? MakeCoatedConductorMaterialDraft(*materialOrNull)
                            : MakeCreatedMaterialDraft(*materialOrNull);
        if (preferredModel == QString::fromLatin1(CREATED_MATERIAL_DIFFUSE))
        {
            request.Draft.insert(QString::fromLatin1(CREATED_MATERIAL_MODEL_KEY), preferredModel);
        }
    }
    for (const QJsonValue value : Document_.Draft().value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = value.toObject();
        const QJsonObject placement = ReadWorldSceneSlot(entity);
        if (placement.isEmpty() == false && placement.contains(QStringLiteral("project_brdf")) == false &&
            Document_.GetInheritedMaterialId(placement) == source)
        {
            request.AffectedSlots.append(entity.value(QStringLiteral("name")).toString() + QStringLiteral(" · ") +
                                         entity.value(QStringLiteral("id")).toString());
        }
    }
    const QByteArray before = Document_.Encode();
    const QString done = request.IsEditing == true
                             ? QStringLiteral("Created material changed for %1 slots. Undo is available.")
                             : QStringLiteral("Material created for %1 slots. Undo is available.");
    const qsizetype affected = request.AffectedSlots.size();
    WorldMaterialCreationDialog dialog(request, this);
    connect(&dialog,
            &WorldMaterialCreationDialog::CreationRequested,
            this,
            [this, &dialog, &before, &source, &done, affected](const QJsonObject& definition) {
                if (Document_.Encode() != before || Pending_ == true || SceneBusy() == true)
                {
                    dialog.ShowError(QStringLiteral("The World changed while this dialog was open. Cancel, review "
                                                    "the affected slots and create the material again."));
                    return;
                }
                QString error;
                if (Document_.DefineSceneMaterial(source, definition, error) == false)
                {
                    dialog.ShowError(error);
                    return;
                }
                Snapshot();
                Changed(done.arg(affected));
                dialog.accept();
            });
    dialog.exec();
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the source, replacement path and label are distinct.
void WorldWorkspace::mapImportedMaterial(const QString& source, const QString& replacement, const QString& label)
{
    if (Pending_ == true || SceneBusy() == true || source.isEmpty() == true || replacement.isEmpty() == true)
    {
        Changed(QStringLiteral("Finish the current World edit before mapping a material."));
        return;
    }
    QStringList affected;
    for (const QJsonValue value : Document_.Draft().value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = value.toObject();
        const QJsonObject placement = ReadWorldSceneSlot(entity);
        if (placement.value(QStringLiteral("material")).toString() == source)
        {
            affected.append(entity.value(QStringLiteral("name")).toString() + QStringLiteral(" · ") +
                            entity.value(QStringLiteral("id")).toString());
        }
    }
    const QByteArray before = Document_.Encode();
    QMessageBox confirmation(QMessageBox::Question,
                             QStringLiteral("Map shared material"),
                             QStringLiteral("Use %1 for %2 World slots and for future imports of this source material?")
                                 .arg(label)
                                 .arg(affected.size()),
                             QMessageBox::Cancel,
                             this);
    confirmation.setTextFormat(Qt::PlainText);
    constexpr qsizetype INLINE_AFFECTED_SLOT_LIMIT = 6;
    const QString affectedSlots = affected.join(QLatin1Char('\n'));
    if (affected.size() <= INLINE_AFFECTED_SLOT_LIMIT)
    {
        confirmation.setInformativeText(affectedSlots);
    }
    else
    {
        confirmation.setDetailedText(affectedSlots);
    }
    QPushButton* apply = confirmation.addButton(QStringLiteral("Map and apply"), QMessageBox::AcceptRole);
    apply->setObjectName(QStringLiteral("worldConfirmMaterialMapping"));
    confirmation.setDefaultButton(QMessageBox::Cancel);
    confirmation.exec();
    if (confirmation.clickedButton() != apply)
    {
        return;
    }
    if (Document_.Encode() != before || Pending_ == true || SceneBusy() == true)
    {
        Changed(QStringLiteral("The World changed while confirming. Review the affected slots and map again."));
        return;
    }
    QString error;
    if (Document_.MapSceneMaterial(source, replacement, error) == false)
    {
        Changed(error);
        return;
    }
    Snapshot();
    Changed(QStringLiteral("Material mapped for %1 slots. Undo is available.").arg(affected.size()));
}

bool WorldWorkspace::openMaterialDocument(const QString& entityId, QString& outError)
{
    if (Pending_ == true || SceneBusy() == true)
    {
        outError = QStringLiteral("Apply or reset the World fields and wait for scene preparation before editing.");
        return false;
    }
    const RenderScene& presentedScene = Scene_->GetPresentedScene();
    const resources::SceneMaterial* materialOrNull = GetSceneObjectMaterialOrNull(presentedScene, entityId);
    const QString resourceId = Document_.GetMaterialResourceId(ReadWorldSceneSlot(Document_.Entity(entityId)));
    if (materialOrNull == nullptr || content::scene_format::IsCoatedModel(materialOrNull->Scattering.Model) == false ||
        resourceId.isEmpty() == true ||
        GetPresentedMaterialSlot(Scene_->GetPresentedLevel(), entityId, resourceId).isEmpty() == true)
    {
        outError = QStringLiteral("Choose a renderable with a loaded coated-diffuse or coated-conductor material.");
        return false;
    }
    const content::scene_format::MaterialModel model = materialOrNull->Scattering.Model;
    const std::string_view sourceName = materialOrNull->Name.View();
    // An unnamed material reads "Material N", as the Materials list and the Name row in Properties call it.
    foundation::int32 surface = 0;
    for (const PreviewObject& object : presentedScene.Objects)
    {
        if (object.Id == entityId)
        {
            surface = object.Surface;
        }
    }
    const QString materialName = sourceName.empty() == true
                                     ? GetFallbackMaterialName(surface + 1)
                                     : QString::fromUtf8(sourceName.data(), static_cast<qsizetype>(sourceName.size()));
    MaterialDocumentState initial;
    DescribeMaterialDocument(Document_, Scene_->GetPresentedLevel(), presentedScene, entityId, resourceId, initial);
    if (initial.Coating.isEmpty() == true)
    {
        outError =
            QStringLiteral("The coating is still unavailable. Restore the last working World edit and try again.");
        return false;
    }
    const foundation::uint64 generation = DocumentGeneration_;
    WorldMaterialDocument* existingOrNull = mMaterialDocumentOrNull.data();
    if (existingOrNull != nullptr && existingOrNull->isVisible() == true)
    {
        if (existingOrNull->IsEditing(entityId, resourceId, generation) == true)
        {
            existingOrNull->raise();
            existingOrNull->activateWindow();
            return true;
        }
        if (existingOrNull->HasUnappliedEdits() == true)
        {
            existingOrNull->ShowError(
                QStringLiteral("Apply or reset these fields before opening another object's Material document."));
            existingOrNull->raise();
            existingOrNull->activateWindow();
            outError = QStringLiteral("Apply or reset the open Material document before editing another slot.");
            return false;
        }
        if (existingOrNull->close() == false)
        {
            outError = QStringLiteral("Close the Material document before editing another slot.");
            return false;
        }
    }

    WorldMaterialDocument* view = new WorldMaterialDocument(this, entityId, generation, model);
    mMaterialDocumentOrNull = view;
    const auto isTargetCurrent = [this, generation, entityId, resourceId]() {
        return DocumentGeneration_ == generation &&
               Document_.GetMaterialResourceId(ReadWorldSceneSlot(Document_.Entity(entityId))) == resourceId;
    };
    const auto refresh = [this, view, isTargetCurrent, entityId, resourceId, materialName, model]() {
        MaterialDocumentState state;
        state.ResourceId = resourceId;
        state.MaterialName = materialName;
        if (isTargetCurrent() == false)
        {
            state.PreviewStatus = QStringLiteral(
                "This slot or its material changed. Reopen the Material document from the current World slot.");
            view->SetState(state);
            return;
        }
        DescribeMaterialDocument(Document_,
                                 Scene_->GetPresentedLevel(),
                                 Scene_->GetPresentedScene(),
                                 entityId,
                                 resourceId,
                                 state);
        const bool isBusy = SceneBusy();
        RenderPreview& preview = Scene_->GetRenderPreview();
        const PreviewShading shading = preview.GetShading();
        const foundation::float32 exposureStops = preview.GetRasterExposureStops();
        const ViewportExposure exposure = preview.ResolveExposure();
        state.CanEdit = isBusy == false && Pending_ == false && state.Coating.isEmpty() == false;
        state.CanEditShared = state.CanEdit == true && state.HasSlotOverride == false;
        state.CanUndo = CanUndo();
        state.CanRedo = CanRedo();
        state.CanSave = CanSave() == true && Pending_ == false && Dirty() == true;
        state.WorldStatus = Status_->text();
        state.ExposureMultiplier = static_cast<foundation::float32>(std::pow(2.0F, exposureStops));
        if (exposure.Mode == graphics::renderer::ExposureMode::Physical)
        {
            state.ExposureLabel = QStringLiteral("Exposure: EV100 %1 · comp %2 EV (sRGB)")
                                      .arg(QString::number(static_cast<double>(exposure.ExposureValue100), 'f', 1),
                                           QString::number(static_cast<double>(exposureStops), 'f', 1));
        }
        else
        {
            state.ExposureLabel = QStringLiteral("Exposure: %1%2 EV (sRGB)")
                                      .arg(exposureStops >= 0.0F ? QStringLiteral("+") : QString(),
                                           QString::number(static_cast<double>(exposureStops), 'f', 1));
        }
        state.IsWorldOnClearCoat = shading == PreviewShading::ClearCoatTrial;
        state.CanToggleWorldProfile = isBusy == false && model == content::scene_format::MaterialModel::CoatedDiffuse;
        state.WorldProfileLabel = shading == PreviewShading::ClearCoatTrial
                                      ? QStringLiteral("Raster: Clear coat (experimental)")
                                  : shading == PreviewShading::Lit ? QStringLiteral("Raster: Lit")
                                                                   : GetPreviewShadingName(shading);
        if (isBusy == true && SavePending_ == false)
        {
            state.PreviewStatus = QStringLiteral("Preparing the World viewport. The last drawable view stays visible.");
        }
        else if (SceneError_.isEmpty() == false &&
                 (Document_.Encode() != ValidatedWorld_ || Scene_->GetPresentedScene().Definition == nullptr))
        {
            state.PreviewStatus = QStringLiteral("Viewport preparation failed. %1 Undo World Edit to return to the "
                                                 "working coating.")
                                      .arg(SceneError_);
            state.WorldStatus.clear();
        }
        else if (Pending_ == true)
        {
            state.PreviewStatus = QStringLiteral("Apply or reset the World inspector fields to continue here.");
        }
        else if (model == content::scene_format::MaterialModel::CoatedConductor)
        {
            state.PreviewStatus = QStringLiteral(
                "The raster viewport draws the paint as its conductor's metallic approximation. Compatible reference "
                "captures use every coat and conductor value. The coat runs an internal walk, so a fixed-dimension "
                "profile cannot capture it; choose a compatible reference profile or keep the raster approximation.");
        }
        else if (shading == PreviewShading::ClearCoatTrial)
        {
            state.PreviewStatus = QStringLiteral(
                "Raster: Clear coat (experimental) approximates the dielectric coat with GGX reflection, IOR and "
                "optical thickness on opaque slots (Beer-Lambert attenuation, no internal walk). For the layered "
                "reference, choose a capture profile that supports the coat’s internal walk.");
        }
        else
        {
            state.PreviewStatus = QStringLiteral(
                "Raster: Lit approximates coat roughness. Choose Raster: Clear coat (experimental) to preview all "
                "three "
                "values on opaque slots. For the layered reference, choose a capture profile that supports the coat’s "
                "internal walk.");
        }
        view->SetState(state);
    };
    connect(this, &WorldWorkspace::DocumentChanged, view, refresh);
    connect(&Scene_->GetRenderPreview(), &RenderPreview::Changed, view, refresh);
    connect(&Scene_->GetRenderPreview(), &RenderPreview::RasterExposureChanged, view, refresh);
    const auto apply = [this, view, isTargetCurrent, entityId](const QJsonObject& coating) {
        if (isTargetCurrent() == false)
        {
            view->ShowError(QStringLiteral("The slot changed. Open its current material to edit it."));
            return;
        }
        QString error;
        if (setSlotCoating(entityId, coating, error) == false)
        {
            view->ShowError(error);
            return;
        }
        view->AcceptEdits();
        RenderInspector();
        Snapshot();
        Changed(coating.isEmpty() == true ? QStringLiteral("Inherited coating restored. Undo is available.")
                                          : QStringLiteral("Coating applied to this slot. Undo is available."));
    };
    const auto applyShared = [this, view, isTargetCurrent, entityId, resourceId](const QJsonObject& coating) {
        if (isTargetCurrent() == false)
        {
            view->ShowError(QStringLiteral("The slot changed. Open its current material to edit it."));
            return;
        }
        if (Pending_ == true || SceneBusy() == true)
        {
            view->ShowError(
                QStringLiteral("The shared coating cannot be edited now. Finish pending World edits or wait for the "
                               "scene."));
            return;
        }
        const QJsonObject placement = ReadWorldSceneSlot(Document_.Entity(entityId));
        if (placement.contains(QStringLiteral("coating")) == true)
        {
            view->ShowError(
                QStringLiteral("This slot has its own override. Use Inherited Coating before editing the shared "
                               "coating."));
            return;
        }
        QString error;
        if (Document_.SetSharedCoating(resourceId, coating, error) == false)
        {
            view->ShowError(error);
            return;
        }
        view->AcceptEdits();
        RenderInspector();
        Snapshot();
        Changed(QStringLiteral("Shared coating applied to inheriting slots. Undo is available."));
    };
    connect(view, &WorldMaterialDocument::CoatingRequested, this, apply);
    connect(view, &WorldMaterialDocument::SharedCoatingRequested, this, applyShared);
    connect(view, &WorldMaterialDocument::InheritanceRequested, this, [apply]() { apply({}); });
    connect(view, &WorldMaterialDocument::WorldProfileToggleRequested, this, [this](bool shouldUseClearCoat) {
        if (SceneBusy() == true)
        {
            return;
        }
        Scene_->GetRenderPreview().SetShading(shouldUseClearCoat == true ? PreviewShading::ClearCoatTrial
                                                                         : PreviewShading::Lit);
    });
    connect(view, &WorldMaterialDocument::UndoRequested, this, &WorldWorkspace::Undo);
    connect(view, &WorldMaterialDocument::RedoRequested, this, &WorldWorkspace::Redo);
    connect(view, &WorldMaterialDocument::SaveRequested, this, [this]() { static_cast<void>(Save()); });
    refresh();
    view->show();
    return true;
}

bool WorldWorkspace::setSlotCoating(const QString& entityId, const QJsonObject& coating, QString& outError)
{
    const QJsonObject entity = Document_.Entity(entityId);
    QJsonObject scene = ReadWorldSceneSlot(entity);
    if (Pending_ == true || SceneBusy() == true || scene.isEmpty() == true)
    {
        outError = QStringLiteral("The slot cannot be edited now. Finish pending World edits or wait for the scene.");
        return false;
    }
    if (coating.isEmpty() == true)
    {
        scene.remove(QStringLiteral("coating"));
    }
    else
    {
        scene.insert(QStringLiteral("coating"), coating);
    }
    return Document_.Edit(entityId,
                          entity.value(QStringLiteral("components")).toObject(),
                          entity.value(QStringLiteral("name")).toString(),
                          outError,
                          &scene,
                          coating.isEmpty() == true ? "Remove Coating" : "Edit Coating");
}

void WorldWorkspace::restoreInheritedCoating()
{
    const QJsonObject scene = ReadWorldSceneSlot(Document_.Entity(Selected_));
    if (scene.contains(QStringLiteral("coating")) == false)
    {
        return;
    }
    QString error;
    if (setSlotCoating(Selected_, {}, error) == false)
    {
        Changed(error);
        return;
    }
    Snapshot();
    Changed(QStringLiteral("Inherited coating restored to this slot. Undo is available."));
}

void WorldWorkspace::applySharedCoating()
{
    if (Pending_ == false || SceneBusy() == true)
    {
        return;
    }
    const QJsonObject placement = ReadWorldSceneSlot(Document_.Entity(Selected_));
    const QString material = Document_.GetInheritedMaterialId(placement);
    if (material.isEmpty() == true || placement.contains(QStringLiteral("coating")) == true)
    {
        return;
    }
    WorldDocument candidate = Document_;
    QString error;
    QWidget* invalidOrNull = nullptr;
    QJsonObject edit;
    if (readCoatingFields(edit, error, invalidOrNull) == false ||
        readDraft(candidate, error, invalidOrNull, false) == false)
    {
        if (invalidOrNull != nullptr)
        {
            invalidOrNull->setFocus();
        }
        Changed(error);
        return;
    }
    const QJsonObject coating = edit.value(QStringLiteral("coating")).toObject();
    if (coating.isEmpty() == true || candidate.Draft() != Document_.Draft())
    {
        Changed(QStringLiteral("Change coating values only, or apply or reset your other edits first."));
        return;
    }

    QStringList affected;
    for (const QJsonValue value : Document_.Draft().value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = value.toObject();
        const QJsonObject slot = ReadWorldSceneSlot(entity);
        if (Document_.GetInheritedMaterialId(slot) == material && slot.contains(QStringLiteral("coating")) == false &&
            slot.contains(QStringLiteral("project_brdf")) == false)
        {
            affected.append(entity.value(QStringLiteral("name")).toString() + QStringLiteral(" · ") +
                            entity.value(QStringLiteral("id")).toString());
        }
    }
    const QJsonObject before = Document_.Draft();
    QMessageBox confirmation(
        QMessageBox::Question,
        QStringLiteral("Edit shared coating"),
        QStringLiteral("Apply these values to %1 inherited slots and future imports of this material?")
            .arg(affected.size()),
        QMessageBox::Cancel,
        this);
    confirmation.setTextFormat(Qt::PlainText);
    constexpr qsizetype INLINE_SLOT_LIMIT = 6;
    const QString affectedSlots = affected.join(QLatin1Char('\n'));
    if (affected.size() <= INLINE_SLOT_LIMIT)
    {
        confirmation.setInformativeText(affectedSlots);
    }
    else
    {
        confirmation.setDetailedText(affectedSlots);
    }
    QPushButton* apply = confirmation.addButton(QStringLiteral("Apply to Shared Coating"), QMessageBox::AcceptRole);
    apply->setObjectName(QStringLiteral("worldConfirmSharedCoating"));
    confirmation.setDefaultButton(QMessageBox::Cancel);
    confirmation.exec();
    if (confirmation.clickedButton() != apply)
    {
        return;
    }
    if (Document_.Draft() != before || SceneBusy() == true)
    {
        Changed(QStringLiteral("The World changed while confirming. Review the slots and apply again."));
        return;
    }
    if (Document_.SetSharedCoating(material, coating, error) == false)
    {
        Changed(error);
        return;
    }
    DraftTimer_.stop();
    Pending_ = false;
    Snapshot();
    Changed(QStringLiteral("Shared coating applied to %1 slots. Undo is available.").arg(affected.size()));
}

void WorldWorkspace::addPropertyEditor()
{
    QWidget* parentOrNull = Inspector_->parentWidget();
    LUDUS_ASSERT(parentOrNull != nullptr);
    WorldPropertyEditor* editor = new WorldPropertyEditor(Document_, mSelectedEntities, *parentOrNull);
    if (mSelectedEntities.size() == 1 && editor->HasFields() == false)
    {
        delete editor;
        return;
    }
    mPropertyEditorOrNull = editor;
    Inspector_->addWidget(editor);
    connect(editor, &WorldPropertyEditor::DraftChanged, this, &WorldWorkspace::markInspectorPendingWithoutPreview);
    connect(editor, &WorldPropertyEditor::Reordered, this, [this]() {
        Snapshot();
        Changed(QStringLiteral("List reordered. Undo restores the previous order."));
    });
}

void WorldWorkspace::addImportedRenderableRows(InspectorSection& inoutSection,
                                               QFormLayout& inoutRows,
                                               const WorldRenderable& meshSlot)
{
    QWidget* group = &inoutSection.GetFields();
    const QJsonObject& scene = meshSlot.Properties;
    inoutSection.SetHelp(QStringLiteral("Position is local to the parent. Rotation (X, Y, Z) and scale adjust the "
                                        "imported basis; zero rotation and unit scale preserve the source geometry."));
    // Visibility is its own undoable edit, like the entity list's eye, rather than a pending inspector field.
    QCheckBox* visible = new QCheckBox(group);
    visible->setObjectName(QStringLiteral("worldEntityVisible"));
    visible->setAccessibleName(QStringLiteral("Visible"));
    const WorldEntityVisibility visibility = GetWorldEntityVisibility(Document_,
                                                                      Document_.Entity(Selected_),
                                                                      {},
                                                                      GetHiddenSceneEntityKeys(Document_.Draft()));
    visible->setChecked(visibility != WorldEntityVisibility::Hidden);
    visible->setToolTip(visibility == WorldEntityVisibility::HiddenByParent
                            ? QStringLiteral("A hidden parent hides this mesh. Show the parent to show it.")
                            : QStringLiteral("Draw this mesh in the viewport and in Play. A hidden mesh, and every "
                                             "mesh parented to it, neither draws nor collides."));
    connect(visible, &QCheckBox::toggled, this, [this, visible, key = Selected_](bool isChecked) {
        if (Pending_ == true)
        {
            // Unapplied fields stay as typed; the box returns to the World's setting.
            const QSignalBlocker blocker(visible);
            visible->setChecked(isChecked == false);
            Changed(QStringLiteral("Apply or reset the inspector edits before hiding or showing this mesh."));
            return;
        }
        // Queued: the edit rebuilds the inspector, which deletes this box.
        QMetaObject::invokeMethod(
            this,
            [this, key, isChecked]() { static_cast<void>(setEntitiesVisible({key}, isChecked)); },
            Qt::QueuedConnection);
    });
    AddInspectorRow(inoutRows, QStringLiteral("Visible"), *visible);
    if (Document_.Schema().contains(QStringLiteral("scene_transform")) == false)
    {
        struct SceneVector final
        {
            QString Key;
            QString Title;
            QString Unit;
            QString StepUnit;
            foundation::float64 Minimum;
            foundation::float64 Maximum;
            foundation::float64 Default; ///< Zero rotation and unit scale preserve the source geometry.
        };
        const QVector<SceneVector> vectors{{QStringLiteral("position"),
                                            QStringLiteral("Position"),
                                            QStringLiteral("m"),
                                            QStringLiteral("m"),
                                            -SCENE_POSITION_LIMIT,
                                            SCENE_POSITION_LIMIT,
                                            0},
                                           {QStringLiteral("rotation"),
                                            QStringLiteral("Rotation"),
                                            QStringLiteral("°"),
                                            QStringLiteral("°"),
                                            -SCENE_ROTATION_LIMIT,
                                            SCENE_ROTATION_LIMIT,
                                            0},
                                           {QStringLiteral("scale"),
                                            QStringLiteral("Scale"),
                                            QString(),
                                            QStringLiteral("×"),
                                            SCENE_SCALE_MINIMUM,
                                            SCENE_POSITION_LIMIT,
                                            1}};
        // One grid: X, Y and Z head the columns, and Position, Rotation and Scale each take one row of three fields.
        TransformGrid* grid = new TransformGrid(group, [this]() { markInspectorPending(); });
        inoutRows.addRow(grid);
        for (const SceneVector& vector : vectors)
        {
            const QJsonArray values = scene.value(vector.Key).toArray();
            QVector<VectorComponent> components;
            for (foundation::int32 axis = 0; axis < VECTOR_COMPONENT_COUNT; ++axis)
            {
                const QString fieldKey = QStringLiteral("scene/") + vector.Key + QString::number(axis);
                QLineEdit* field = new QLineEdit(group);
                // Every Transform shows its axes the same way: short numbers on one line, stored digits in the
                // tooltip.
                ShowCompactNumber(*field, values[axis], QString());
                field->setObjectName(QStringLiteral("worldField:") + fieldKey);
                field->setAccessibleName(vector.Title + QStringLiteral(" ") + QString(QChar('X' + axis)));
#if defined(Q_OS_WASM)
                if (fieldKey == QStringLiteral("scene/position0") && IsWorldEditMeasurementEnabled() != 0)
                {
                    new WorldControlPointTrace(*field, "worldPositionXPoint");
                }
#endif
                Fields_.insert(fieldKey, field);
                connect(field, &QLineEdit::textEdited, this, &WorldWorkspace::markInspectorPending);
                components.append(
                {
                    .Name = QString(QChar('X' + axis)),
                    .FieldOrNull = field,
                    .Settings =
                    {
                        .Minimum = vector.Minimum,
                        .Maximum = vector.Maximum,
                        .Step = GetScrubStep(vector.StepUnit, vector.Minimum, vector.Maximum),
                    },
                });
            }
            const QString defaultText = FormatCompactInspectorNumber(vector.Default);
            grid->AddRow(
            {
                .Title = vector.Title,
                .Unit = vector.Unit,
                .Components = components,
                .DefaultTexts = {defaultText, defaultText, defaultText},
            });
        }
        AddTransformResetActions(inoutSection, *grid);
    }
    // The mesh and material identifiers are details most edits never need: they join the Stable ID in the Metadata
    // section at the end, where their short labels read whole.
    QFormLayout& identifierRows = mMetadataRowsOrNull != nullptr ? *mMetadataRowsOrNull : inoutRows;
    QWidget* identifierParent = identifierRows.parentWidget();
    AddInspectorRow(identifierRows, QStringLiteral("Mesh"), *new IdentifierRow(meshSlot.GetMesh(), identifierParent));
    const QString material = Document_.GetMaterialResourceId(scene);
    // The shortcut to the Materials list sits beside the identifier it opens, as a small icon like Copy, not on a
    // row of its own.
    QWidget* materialRow = new QWidget(identifierParent);
    QHBoxLayout* materialRowLayout = new QHBoxLayout(materialRow);
    materialRowLayout->setContentsMargins(0, 0, 0, 0);
    materialRowLayout->setSpacing(design::SPACING_SMALL);
    materialRowLayout->addWidget(new IdentifierRow(material, materialRow), 1);
    QToolButton* showMaterial = new QToolButton(materialRow);
    showMaterial->setObjectName(QStringLiteral("worldRevealMaterial"));
    showMaterial->setIcon(GetEditorIcon(EditorIcon::Material));
    showMaterial->setIconSize(QSize(design::SPACING_LARGE, design::SPACING_LARGE));
    showMaterial->setToolButtonStyle(Qt::ToolButtonIconOnly);
    showMaterial->setText(QStringLiteral("Show in Materials"));
    showMaterial->setToolTip(QStringLiteral("Show in Materials"));
    showMaterial->setAccessibleName(QStringLiteral("Show in Materials"));
    showMaterial->setAutoRaise(true);
    connect(showMaterial, &QToolButton::clicked, this, [this, material]() {
        mWorldLists->setCurrentWidget(mMaterialsPanel);
        mMaterialsPanel->RevealResource(material);
        Q_EMIT WorldListsRequested();
    });
    materialRowLayout->addWidget(showMaterial);
    // "Material" rather than "Material resource", which the label column cut to "Material resou…" at usual widths.
    InspectorLabel& materialLabel = AddInspectorRow(identifierRows, QStringLiteral("Material"), *materialRow);
    materialLabel.setToolTip(QStringLiteral("Material resource: the World material this mesh draws with"));
    materialRow->setAccessibleName(QStringLiteral("Material resource"));
    const QString sourceMaterial = scene.value(QStringLiteral("material")).toString();
    if (material != sourceMaterial)
    {
        AddInspectorRow(identifierRows,
                        QStringLiteral("Source material"),
                        *new IdentifierRow(sourceMaterial, identifierParent));
    }
}
void WorldWorkspace::RenderInspector()
{
    Scene_->SetSelection(Selected_);
    Render_->SetSelection(Selected_, Pending_);
    mLightsPanel->SelectEntityLight(Selected_);
    if (Pending_ == true && mPropertyEditorOrNull != nullptr && mPropertyEditorOrNull->HasDraft() == true)
    {
        // Finishing a scene refresh after an independent reorder must keep the staged edit and its input.
        return;
    }
    setSwitchLightPickOwner({});
    Fields_.clear();
    Name_ = nullptr;
    mPropertyEditorOrNull = nullptr;
    mLightFlickerEditorOrNull = nullptr;
    while (auto* item = Inspector_->takeAt(0))
    {
        // The Add Component row lives as long as the workspace; only the rows built for this entity go.
        if (item->widget() != mAttachRow)
        {
            delete item->widget();
        }
        delete item;
    }
    closeStaleHumanPicker();
    mAttachRow->hide();
    for (QAction* action : mComponentMenu->actions())
    {
        if (action->menu() != nullptr)
        {
            action->menu()->clear();
        }
    }
    mComponentMenu->clear();
    if (mSelectedEntities.size() > 1)
    {
        QString summaryText = QStringLiteral("%1 entities selected. Duplicate or Delete acts on the whole selection.")
                                  .arg(mSelectedEntities.size());
        QStringList choices{GetStaticColliderComponentId(), GetAlwaysLoadedComponentId()};
        choices.append(Document_.GetProjectTags());
        for (const QString& component : choices)
        {
            const QStringList targets = getComponentTargets(component);
            if (targets.isEmpty() == true)
            {
                continue;
            }
            const QString label = Document_.Component(component).value(QStringLiteral("label")).toString();
            addComponentChoice(label, component);
            summaryText +=
                QStringLiteral(" Add Component can add %1 to %2 selected entities.").arg(label).arg(targets.size());
        }
        QLabel* summary = new QLabel(summaryText);
        summary->setWordWrap(true);
        Inspector_->addWidget(summary);
        if (mComponentMenu->isEmpty() == false)
        {
            Inspector_->addWidget(mAttachRow);
            mAttachRow->show();
        }
        finishComponentMenu();
        addPropertyEditor();
        Inspector_->addStretch();
        return;
    }
    const auto entity = Document_.Entity(Selected_);
    if (entity.isEmpty())
    {
        if (Document_.Loaded() == false)
        {
            StateView* empty = new StateView;
            StateViewContent state;
            state.Icon = EditorIcon::World;
            state.Message = QStringLiteral("No world open.");
            state.ShortcutHint = QStringLiteral("Open a world from the Project Explorer.");
            empty->SetContent(state);
            Inspector_->addWidget(empty);
            Inspector_->addStretch();
            return;
        }
        const WorldLightRow* lightOrNull = mLightsPanel->GetSelectedRowOrNull();
        if (lightOrNull != nullptr && lightOrNull->EntityKeys.isEmpty() == true)
        {
            addLightGroup(*lightOrNull);
            Inspector_->addStretch();
            return;
        }
        auto* hint = new QLabel(
            QStringLiteral("Select an entity. Add Entity starts with the components your project requires."));
        hint->setTextFormat(Qt::PlainText);
        hint->setWordWrap(true);
        Inspector_->addWidget(hint);
        Inspector_->addStretch();
        return;
    }
    auto* form = new QWidget;
    auto* nameLayout = new QFormLayout(form);
    ConfigureInspectorForm(*nameLayout);
    Name_ = new QLineEdit(entity.value(QStringLiteral("name")).toString(), form);
    Name_->setObjectName(QStringLiteral("worldEntityName"));
    Name_->setAccessibleName(QStringLiteral("Entity name"));
    AddInspectorRow(*nameLayout, QStringLiteral("Name"), *Name_);
    Inspector_->addWidget(form);
    connect(Name_, &QLineEdit::textEdited, this, &WorldWorkspace::markInspectorPending);
    if (Document_.HasUuidRecords() == true)
    {
        QLabel* label = new QLabel(QStringLiteral("Label: %1").arg(Document_.GetEntityLabel(entity)));
        label->setObjectName(QStringLiteral("worldEntityLabel"));
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        label->setWordWrap(true);
        Inspector_->addWidget(label);
    }
    // The Stable ID, and a mesh's resource identifiers, are details most edits never need: a compact Metadata section
    // after the components holds them, each with a copy button and its whole value in the tooltip. It joins the
    // layout now, so the clean-up deletes it on every path, and moves to the end once the components are in.
    InspectorSection* metadata = new InspectorSection(QStringLiteral("Metadata"), QStringLiteral("metadata"), nullptr);
    metadata->setObjectName(QStringLiteral("worldMetadata"));
    metadata->SetIcon(EditorIcon::Information);
    QFormLayout* metadataRows = new QFormLayout(&metadata->GetFields());
    ConfigureInspectorForm(*metadataRows);
    IdentifierRow* identifier = new IdentifierRow(Selected_, &metadata->GetFields());
    identifier->setObjectName(QStringLiteral("worldEntityIdentifier"));
    AddInspectorRow(*metadataRows,
                    Document_.HasUuidRecords() == true ? QStringLiteral("UUID") : QStringLiteral("Stable ID"),
                    *identifier);
    Inspector_->addWidget(metadata);
    mMetadataRowsOrNull = metadataRows;
    Inspector_->addWidget(mAttachRow);
    mAttachRow->show();
    const WorldRenderable meshSlot = ReadWorldRenderable(entity);
    const bool hasImportedMesh = meshSlot.Source == WorldRenderableSource::ImportedMesh;
    const bool shouldUseRenderableSection = hasImportedMesh == true && Document_.HasBuiltInSchema() == true;
    if (hasImportedMesh == true && shouldUseRenderableSection == false)
    {
        InspectorSection* section =
            new InspectorSection(QStringLiteral("Scene instance"), QStringLiteral("scene"), nullptr);
        section->setObjectName(QStringLiteral("worldSceneInstance"));
        section->SetIcon(EditorIcon::Scene);
        QFormLayout* rows = new QFormLayout(&section->GetFields());
        ConfigureInspectorForm(*rows);
        addImportedRenderableRows(*section, *rows, meshSlot);
        Inspector_->addWidget(section);
        addMaterialGroup();
    }
    const auto attached = entity.value(QStringLiteral("components")).toObject();
    for (const auto definition : Document_.Schema().value(QStringLiteral("components")).toArray())
    {
        const auto component = definition.toObject();
        const auto cid = component.value(QStringLiteral("id")).toString();
        const auto label = component.value(QStringLiteral("label")).toString();
        if (Document_.HasBuiltInSchema() == true && cid == WORLD_TRANSFORM_PARENT)
        {
            continue; // The hierarchy rebases the Transform and changes the link together.
        }
        if (Document_.HasBuiltInTerrain() == true && cid == GetTerrainComponentId())
        {
            if (attached.contains(cid) == true)
            {
                InspectorSection* section = new InspectorSection(label, cid, nullptr);
                section->setObjectName(QStringLiteral("worldComponent:") + cid);
                section->SetIcon(GetComponentIcon(cid));
                QWidget* group = &section->GetFields();
                QVBoxLayout* layout = new QVBoxLayout(group);
                layout->setContentsMargins(0, 0, 0, 0);
                QPushButton* editGeneration = new QPushButton(QStringLiteral("Edit Terrain…"), group);
                editGeneration->setObjectName(QStringLiteral("worldEditTerrainGeneration"));
                layout->addWidget(editGeneration);
                connect(editGeneration, &QPushButton::clicked, this, [this, key = Selected_]() {
                    showTerrainAuthoring(key);
                });
                Inspector_->addWidget(section);
            }
            continue;
        }
        const bool isImportedRenderable = shouldUseRenderableSection == true && cid == RENDERABLE_COMPONENT;
        if (attached.contains(cid) == false && isImportedRenderable == false)
        {
            if (Document_.HasBuiltInSchema() == false || cid != GetStaticColliderComponentId() ||
                CanAttachWorldStaticCollider(entity) == true)
            {
                addComponentChoice(label, cid);
            }
            continue;
        }
        const QJsonObject light = attached.value(QStringLiteral("light")).toObject();
        const bool isFixtureLocal = Document_.HasBuiltInSchema() == true && cid == QStringLiteral("transform") &&
                                    light.value(WORLD_LIGHT_FIXTURE_MESH).toString().isEmpty() == false;
        const bool isHingeLocal = Document_.HasBuiltInSchema() == true && cid == QStringLiteral("transform") &&
                                  attached.contains(WORLD_TRANSFORM_PARENT) == true;
        const QString sectionTitle = isHingeLocal == true     ? tr("Parent-local Transform")
                                     : isFixtureLocal == true ? QStringLiteral("Fixture-local Transform")
                                                              : label;
        InspectorSection* section = new InspectorSection(sectionTitle, cid, nullptr);
        section->setObjectName(QStringLiteral("worldComponent:") + cid);
        section->SetIcon(GetComponentIcon(cid));
        section->SetHelp(
            isHingeLocal == true
                ? tr("Position and rotation are relative to %1. Use Set Parent in the hierarchy to change it.")
                      .arg(Document_.GetQualifiedEntityName(Document_.GetHierarchyParent(entity)))
            : isFixtureLocal == true
                ? QStringLiteral("Position and rotation are relative to the fixture mesh. Move the mesh "
                                 "to move this light with it.")
                : component.value(QStringLiteral("help")).toString());
        QWidget* group = &section->GetFields();
        auto* rows = new QFormLayout(group);
        ConfigureInspectorForm(*rows);
        if (Document_.HasBuiltInSchema() == true && cid == GetVoxelComponentId())
        {
            QPushButton* editVoxels = new QPushButton(QStringLiteral("Edit Voxels…"), group);
            editVoxels->setObjectName(QStringLiteral("worldEditVoxels"));
            rows->addRow(editVoxels);
            connect(editVoxels, &QPushButton::clicked, this, [this, key = Selected_]() { showVoxelAuthoring(key); });
        }
        if (isImportedRenderable == true)
        {
            addImportedRenderableRows(*section, *rows, meshSlot);
            Inspector_->addWidget(section);
            addMaterialGroup();
            continue;
        }
        QJsonObject values = attached.value(cid).toObject();
        if (Document_.HasBuiltInSchema() == true && cid == GetGeneratedHumanComponentId())
        {
            // The panel replaces the raw fields: it lists what the human's folder offers and explains conflicts.
            WorldHumanPanel* panel = new WorldHumanPanel(*group, Root_, Selected_, values);
            rows->addRow(panel);
            bindHumanPanel(*panel);
            addComponentActions(*section, component);
            Inspector_->addWidget(section);
            continue;
        }
        const bool hasConstruction = HasScreenConstruction(Document_, cid, values);
        if (Document_.HasBuiltInSchema() == true && cid == GetAnalyticSurfaceComponentId() &&
            (hasConstruction == true || IsWorldPlanarMask(values) == true ||
             values.value(QStringLiteral("shape")).toString() == QStringLiteral("plane")))
        {
            if (mStripEntity != Selected_)
            {
                mStripEntity = Selected_;
                mStripSelection = {};
            }
            WorldStripPanel* panel = new WorldStripPanel(*group,
                                                         values.value(WORLD_PLANAR_SCREEN).toObject(),
                                                         mStripSelection,
                                                         Document_.GetHistory().Revision());
            rows->addRow(panel);
            bindStripPanel(*panel);
        }
        if (Document_.HasBuiltInSchema() == true && cid == QStringLiteral("light"))
        {
            // The light shows the World's shared Earth date, time and location. The first Earth preset of a
            // World starts at the current time rather than at the epoch.
            const bool hasEarthObserver = GetWorldEarthObserver(Document_.Draft()).isEmpty() == false;
            const bool isEarthLight = IsWorldEarthLight(values);
            values = MakeWorldLightValues(values, Document_.Draft());
            if (hasEarthObserver == false && isEarthLight == false)
            {
                values.insert(WORLD_CELESTIAL_TIME, WorldEarthTimeField::GetCurrentDaysSinceEpoch());
            }
        }
        // Three numbers that belong together (a transform's position, rotation or scale, or a colour's red,
        // green and blue) share one compact row; their fields keep the names and signals they always had.
        struct VectorGroup final
        {
            QString Title;
            QString Unit;
            QString StepUnit;
            QStringList Members;
            QVector<VectorComponent> Components;
            QVector<QString> AxisNames;
            QStringList DefaultTexts; ///< The schema defaults as the fields show them; incomplete when one is missing.
            bool IsColour = false;
        };
        QVector<VectorGroup> vectorGroups;
        // Position, Rotation and Scale share one grid, which takes the place of the first of them to complete.
        TransformGrid* transformGridOrNull = nullptr;
        const QJsonArray properties = component.value(QLatin1StringView("properties")).toArray();
        const QJsonObject binding = Document_.Schema().value(QStringLiteral("scene_transform")).toObject();
        if (binding.value(QStringLiteral("component")).toString() == cid)
        {
            const QVector<QPair<QString, QPair<QString, QString>>> kinds{
                {QStringLiteral("position"), {QStringLiteral("Position"), QStringLiteral("m")}},
                {QStringLiteral("rotation"), {QStringLiteral("Rotation"), QStringLiteral("°")}},
                {QStringLiteral("scale"), {QStringLiteral("Scale"), QStringLiteral("×")}}};
            for (const QPair<QString, QPair<QString, QString>>& kind : kinds)
            {
                const QJsonArray ids = binding.value(kind.first).toArray();
                if (ids.size() != VECTOR_COMPONENT_COUNT)
                {
                    continue;
                }
                vectorGroups.append(
                {
                    .Title = kind.second.first,
                    .Unit = kind.first == QStringLiteral("scale") ? QString() : kind.second.second,
                    .StepUnit = kind.second.second,
                    .Members = {ids[0].toString(), ids[1].toString(), ids[2].toString()},
                    .Components = {},
                    .AxisNames = {QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")},
                    .DefaultTexts = {},
                });
            }
        }
        else
        {
            // Without a scene binding, x/y/z, rx/ry/rz and sx/sy/sz numbers still read as one Position, Rotation and
            // Scale row each rather than nine separate rows.
            struct AxisTriple final
            {
                QString Prefix;
                QString Title;
                QString StepUnit;
            };
            const QVector<AxisTriple> triples{{QString(), QStringLiteral("Position"), QStringLiteral("m")},
                                              {QStringLiteral("r"), QStringLiteral("Rotation"), QStringLiteral("°")},
                                              {QStringLiteral("s"), QStringLiteral("Scale"), QStringLiteral("×")}};
            for (const AxisTriple& triple : triples)
            {
                const QStringList members{triple.Prefix + QStringLiteral("x"),
                                          triple.Prefix + QStringLiteral("y"),
                                          triple.Prefix + QStringLiteral("z")};
                QString unit;
                qsizetype found = 0;
                for (const QJsonValue candidate : properties)
                {
                    const QJsonObject property = candidate.toObject();
                    if (members.contains(property.value(QStringLiteral("id")).toString()) == true &&
                        property.value(QStringLiteral("type")).toString() == QStringLiteral("number"))
                    {
                        unit = property.value(QStringLiteral("unit")).toString();
                        ++found;
                    }
                }
                if (found != VECTOR_COMPONENT_COUNT)
                {
                    continue;
                }
                vectorGroups.append(
                {
                    .Title = triple.Title,
                    .Unit = unit,
                    .StepUnit = triple.StepUnit,
                    .Members = members,
                    .Components = {},
                    .AxisNames = {QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")},
                    .DefaultTexts = {},
                });
            }
        }
        const QStringList colourMembers{QStringLiteral("r"), QStringLiteral("g"), QStringLiteral("b")};
        bool hasColour = true;
        for (const QString& member : colourMembers)
        {
            bool hasMember = false;
            for (const QJsonValue candidate : properties)
            {
                hasMember = hasMember == true ||
                            (candidate.toObject().value(QStringLiteral("id")).toString() == member &&
                             candidate.toObject().value(QStringLiteral("type")).toString() == QStringLiteral("number"));
            }
            hasColour = hasColour == true && hasMember == true;
        }
        if (hasColour == true)
        {
            vectorGroups.append(
            {
                .Title = QStringLiteral("Colour"),
                .Unit = QString(),
                .StepUnit = QString(),
                .Members = colourMembers,
                .Components = {},
                .AxisNames = {QStringLiteral("R"), QStringLiteral("G"), QStringLiteral("B")},
                .DefaultTexts = {},
                .IsColour = true,
            });
        }
        for (const QJsonValue value : properties)
        {
            const QJsonObject property = value.toObject();
            const QString propertyId = property.value(QLatin1StringView("id")).toString();
            const QString type = property.value(QLatin1StringView("type")).toString();
            if (type == WORLD_NUMBER_LIST_TYPE || (hasConstruction == true && IsDirectMaskField(propertyId) == true))
            {
                continue;
            }
            const QJsonValue authored = values.value(propertyId);
            const QJsonValue fallback = property.value(QLatin1StringView("default"));
            const QJsonValue current = authored.isUndefined() == true ? fallback : authored;
            if (type == GetWorldCoveragePropertyType())
            {
                addCoverageRows(cid, propertyId, authored, *group, *rows);
                continue;
            }
            QWidget* field = nullptr;
            if (Document_.HasBuiltInSchema() == true && cid == QStringLiteral("light") &&
                propertyId == WORLD_CELESTIAL_TIME)
            {
                const QString timeZone =
                    values.value(WORLD_CELESTIAL_TIME_ZONE).toString(QString(WORLD_EARTH_UTC_TIME_ZONE));
                WorldEarthTimeField* time = new WorldEarthTimeField(current.toDouble(), timeZone, *group);
                time->setObjectName(QStringLiteral("worldField:") + FieldKey(cid, propertyId));
                connect(time, &WorldEarthTimeField::Edited, this, &WorldWorkspace::markInspectorPending);
                Fields_.insert(FieldKey(cid, propertyId), time);
                rows->addRow(time);
                continue;
            }
            if (Document_.HasBuiltInSchema() == true && cid == QStringLiteral("light") &&
                propertyId == WORLD_CELESTIAL_TIME_ZONE)
            {
                QComboBox* timeZone = MakeEarthTimeZoneField(current.toString(), *group);
                connect(timeZone, &QComboBox::currentIndexChanged, this, &WorldWorkspace::markInspectorPending);
                field = timeZone;
            }
            else if (type == QStringLiteral("boolean"))
            {
                auto* check = new QCheckBox(group);
                check->setChecked(current.toBool());
                connect(check, &QCheckBox::toggled, this, &WorldWorkspace::markInspectorPending);
                field = check;
            }
            else if (type == QStringLiteral("enum") || type == QStringLiteral("entity") ||
                     type == QStringLiteral("asset"))
            {
                auto* choices = new QComboBox(group);
                choices->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
                choices->setMinimumContentsLength(12);
                if (type == QStringLiteral("enum"))
                {
                    for (const QJsonValue choice : property.value(QStringLiteral("choices")).toArray())
                    {
                        choices->addItem(choice.toString(), choice.toString());
                    }
                }
                else
                {
                    choices->addItem(QStringLiteral("None"), QString());
                    const bool isAtmosphereLight =
                        Document_.HasBuiltInSchema() == true && IsWorldAtmosphereLightField(cid, propertyId);
                    const bool isFlashlight =
                        Document_.HasBuiltInSchema() == true && cid == QStringLiteral("flashlight");
                    const bool isSwitchLight = Document_.HasBuiltInSchema() == true &&
                                               cid == QStringLiteral("onInteract") &&
                                               propertyId == QStringLiteral("light");
                    const bool isFixtureMesh = Document_.HasBuiltInSchema() == true && cid == QStringLiteral("light") &&
                                               propertyId == WORLD_LIGHT_FIXTURE_MESH;
                    const auto candidates = type == QStringLiteral("entity")
                                                ? Document_.Draft().value(QStringLiteral("entities")).toArray()
                                                : Document_.Schema().value(QStringLiteral("assets")).toArray();
                    QStringList names;
                    QStringList labels;
                    QStringList keys;
                    for (const auto candidate : candidates)
                    {
                        const auto entry = candidate.toObject();
                        if (type == QStringLiteral("asset") &&
                            entry.value(QStringLiteral("kind")) != property.value(QStringLiteral("asset_kind")))
                        {
                            continue;
                        }
                        if (isFlashlight == true)
                        {
                            const QJsonObject parts = entry.value(QStringLiteral("components")).toObject();
                            if ((propertyId == QStringLiteral("player") &&
                                 parts.contains(QStringLiteral("firstPersonPlayer")) == false) ||
                                (propertyId == QStringLiteral("light") &&
                                 (CanToggleWorldLight(entry) == false ||
                                  parts.value(QStringLiteral("light"))
                                          .toObject()
                                          .value(QStringLiteral("kind"))
                                          .toString() != QStringLiteral("spot"))) ||
                                (propertyId == QStringLiteral("pickup") &&
                                 parts.contains(QStringLiteral("renderable")) == false))
                            {
                                continue;
                            }
                        }
                        if (isSwitchLight == true && CanToggleWorldLight(entry) == false)
                        {
                            continue;
                        }
                        if (isAtmosphereLight == true && IsWorldAtmosphereLight(entry) == false)
                        {
                            continue;
                        }
                        if (isFixtureMesh == true && ReadWorldSceneSlot(entry).value(QStringLiteral("emission_mode")) !=
                                                         QJsonValue(QStringLiteral("display_only")))
                        {
                            continue;
                        }
                        const bool isEntity = type == QStringLiteral("entity");
                        // Entity references store the entity key (a version-2 UUID); assets store their id. Both
                        // show the name a person gave them, and keep the key in the item's tooltip.
                        const QString key = isEntity == true ? Document_.GetEntityKey(entry)
                                                             : entry.value(QStringLiteral("id")).toString();
                        const QString referenceLabel = isEntity == true ? Document_.GetEntityLabel(entry) : key;
                        const QString name =
                            entry.value(isEntity == true ? QStringLiteral("name") : QStringLiteral("label")).toString();
                        names.append(name.isEmpty() == true ? referenceLabel : name);
                        labels.append(referenceLabel);
                        keys.append(key);
                    }
                    const QStringList choiceNames = MakeChoiceNames(names, labels);
                    for (qsizetype i = 0; i < keys.size(); ++i)
                    {
                        choices->addItem(choiceNames[i], keys[i]);
                        choices->setItemData(choices->count() - 1, keys[i], Qt::ToolTipRole);
                    }
                    const QString reference = current.toString();
                    if (isFlashlight == true && reference.isEmpty() == false && choices->findData(reference) < 0)
                    {
                        choices->addItem(QStringLiteral("Unavailable target · %1").arg(reference), reference);
                    }
                    if (isSwitchLight == true && reference.isEmpty() == false && choices->findData(reference) < 0)
                    {
                        choices->addItem(QStringLiteral("Unavailable light"), reference);
                        choices->setItemData(choices->count() - 1, reference, Qt::ToolTipRole);
                    }
                    if (isAtmosphereLight == true && reference.isEmpty() == false && choices->findData(reference) < 0)
                    {
                        choices->addItem(style()->standardIcon(QStyle::SP_MessageBoxWarning),
                                         QStringLiteral("Missing directional light"),
                                         reference);
                        choices->setItemData(
                            choices->count() - 1,
                            QStringLiteral("No directional light has the key %1. Choose another light, or None.")
                                .arg(reference),
                            Qt::ToolTipRole);
                    }
                }
                choices->setCurrentIndex(choices->findData(current.toString()));
                connect(choices, &QComboBox::currentIndexChanged, this, &WorldWorkspace::markInspectorPending);
                field = choices;
            }
            else
            {
                auto* text = new QLineEdit(Display(current), group);
                connect(text, &QLineEdit::textEdited, this, &WorldWorkspace::markInspectorPending);
                field = text;
            }
            field->setObjectName(QStringLiteral("worldField:") + FieldKey(cid, propertyId));
            field->setProperty("worldType", type);
            QString title = property.value(QLatin1StringView("label")).toString();
            field->setAccessibleName(title);
#if defined(Q_OS_WASM)
            if (cid == QStringLiteral("renderable") && propertyId == QStringLiteral("r") &&
                IsWorldEditMeasurementEnabled() != 0)
            {
                new WorldControlPointTrace(*field, "worldTintRedPoint");
            }
#endif
            const bool isInteger = type == QLatin1StringView("integer");
            const bool isNumber = isInteger == true || type == QLatin1StringView("number");
            const QJsonValue low = property.value(QLatin1StringView("min"));
            const QJsonValue high = property.value(QLatin1StringView("max"));
            QString tooltip = property.value(QLatin1StringView("help")).toString();
            if (isNumber == true)
            {
                tooltip += QStringLiteral("\nRange: %1 to %2").arg(Display(low), Display(high));
                // The field shows the number at the precision it was stored with; the tooltip keeps every digit.
                if (current.isDouble() == true && FormatStoredNumber(current.toDouble()) != Display(current))
                {
                    tooltip += QStringLiteral("\nStored value: %1").arg(FormatStoredNumber(current.toDouble()));
                }
            }
            field->setToolTip(tooltip);
            const QString unit = property.value(QStringLiteral("unit")).toString();
            if (unit.isEmpty() == false)
            {
                title += QStringLiteral(" (%1)").arg(unit);
            }
            Fields_.insert(FieldKey(cid, propertyId), field);
            if (isNumber == true || type == QLatin1StringView("boolean"))
            {
                addRenderVariableMenu(*field, cid, propertyId);
            }
            QLineEdit* textFieldOrNull = qobject_cast<QLineEdit*>(field);
            VectorGroup* groupOrNull = nullptr;
            for (VectorGroup& candidate : vectorGroups)
            {
                if (textFieldOrNull != nullptr && candidate.Members.contains(propertyId) == true)
                {
                    groupOrNull = &candidate;
                }
            }
            if (groupOrNull == nullptr)
            {
                QWidget* rowField = field;
                if (textFieldOrNull != nullptr && isNumber == true && low.isDouble() == true &&
                    high.isDouble() == true && ShouldUseSlider(low.toDouble(), high.toDouble(), unit) == true)
                {
                    const SliderMapping mapping = MakeSliderMapping(low.toDouble(),
                                                                    high.toDouble(),
                                                                    GetScrubStep(unit, low.toDouble(), high.toDouble()),
                                                                    isInteger);
                    rowField = MakeSliderRow(*textFieldOrNull, mapping, group);
                }
                AddInspectorRow(*rows, title, *rowField);
                continue;
            }
            const foundation::float64 minimum = low.toDouble();
            const foundation::float64 maximum = high.toDouble();
            const qsizetype axis = groupOrNull->Members.indexOf(propertyId);
            if (groupOrNull->IsColour == false)
            {
                // Position, Rotation and Scale read like a scene instance's: short numbers, X, Y and Z on one line.
                ShowCompactNumber(*textFieldOrNull, current, textFieldOrNull->toolTip());
            }
            if (fallback.isDouble() == true)
            {
                groupOrNull->DefaultTexts.append(FormatCompactInspectorNumber(fallback.toDouble()));
            }
            groupOrNull->Components.append(
            {
                .Name = groupOrNull->AxisNames.at(axis),
                .FieldOrNull = textFieldOrNull,
                .Settings =
                {
                    .Minimum = minimum,
                    .Maximum = maximum,
                    .Step = GetScrubStep(groupOrNull->StepUnit, minimum, maximum),
                },
            });
            if (groupOrNull->Components.size() < groupOrNull->Members.size())
            {
                continue;
            }
            if (groupOrNull->IsColour == false)
            {
                if (transformGridOrNull == nullptr)
                {
                    transformGridOrNull = new TransformGrid(group, [this]() { markInspectorPending(); });
                    rows->addRow(transformGridOrNull);
                }
                transformGridOrNull->AddRow(
                {
                    .Title = groupOrNull->Title,
                    .Unit = groupOrNull->Unit,
                    .Components = groupOrNull->Components,
                    .DefaultTexts = groupOrNull->DefaultTexts.size() == groupOrNull->Members.size()
                                        ? groupOrNull->DefaultTexts
                                        : QStringList(),
                });
                continue;
            }
            QWidget* vectorRow =
                MakeVectorRow(groupOrNull->Components, QString(), group, [this]() { markInspectorPending(); });
            if (groupOrNull->IsColour == true)
            {
                QWidget* colourRow = new QWidget(group);
                QHBoxLayout* colourLayout = new QHBoxLayout(colourRow);
                colourLayout->setContentsMargins(0, 0, 0, 0);
                ColourSwatch* swatch = new ColourSwatch(*groupOrNull->Components.at(0).FieldOrNull,
                                                        *groupOrNull->Components.at(1).FieldOrNull,
                                                        *groupOrNull->Components.at(2).FieldOrNull,
                                                        colourRow);
                connectColourSwatch(*swatch);
                colourLayout->addWidget(swatch);
                colourLayout->addWidget(vectorRow, 1);
                vectorRow = colourRow;
            }
            rows->addRow(MakeVectorBlock(groupOrNull->Title, groupOrNull->Unit, *vectorRow));
        }
        if (IsBuiltInWorld(Document_) == true && cid == QStringLiteral("light"))
        {
            QCheckBox* staticTransformOrNull =
                qobject_cast<QCheckBox*>(Fields_.value(FieldKey(cid, QStringLiteral("staticTransform"))));
            QCheckBox* bakeOrNull =
                qobject_cast<QCheckBox*>(Fields_.value(FieldKey(cid, QStringLiteral("bakeAlwaysOn"))));
            QCheckBox* enabledOrNull =
                qobject_cast<QCheckBox*>(Fields_.value(FieldKey(cid, QStringLiteral("enabled"))));
            QComboBox* kindOrNull = qobject_cast<QComboBox*>(Fields_.value(FieldKey(cid, QStringLiteral("kind"))));
            QComboBox* roleOrNull = qobject_cast<QComboBox*>(Fields_.value(FieldKey(cid, WORLD_CELESTIAL_ROLE)));
            if (staticTransformOrNull != nullptr && bakeOrNull != nullptr && enabledOrNull != nullptr)
            {
                QLabel* suggestion = new QLabel(
                    QStringLiteral("Static light. Enable Bake always-on lighting to precompute its diffuse light."),
                    group);
                suggestion->setObjectName(QStringLiteral("worldLightBakeSuggestion"));
                suggestion->setWordWrap(true);
                rows->addRow(suggestion);
                mLightFlickerEditorOrNull = new WorldLightFlickerEditor(values.value(WORLD_LIGHT_FLICKER),
                                                                        ComputeEntitySourceId(Selected_),
                                                                        *bakeOrNull,
                                                                        group);
                rows->addRow(mLightFlickerEditorOrNull);
                QCheckBox& flickerEnabled = mLightFlickerEditorOrNull->GetEnabledToggle();
                const QString bakeTooltip = bakeOrNull->toolTip();
                connect(mLightFlickerEditorOrNull,
                        &WorldLightFlickerEditor::DraftChanged,
                        this,
                        &WorldWorkspace::markInspectorPendingWithoutPreview);
                const auto refresh = [staticTransformOrNull,
                                      bakeOrNull,
                                      enabledOrNull,
                                      kindOrNull,
                                      roleOrNull,
                                      suggestion,
                                      rows,
                                      bakeTooltip,
                                      &flickerEnabled]() {
                    const bool isStatic = staticTransformOrNull->isChecked();
                    const bool isDynamicCelestial =
                        kindOrNull != nullptr &&
                        kindOrNull->currentData().toString() == QStringLiteral("directional") &&
                        roleOrNull != nullptr && roleOrNull->currentData().toString() == WORLD_CELESTIAL_DYNAMIC;
                    if (isStatic == false)
                    {
                        bakeOrNull->setChecked(false);
                    }
                    const bool hasOptedIn = bakeOrNull->isChecked();
                    rows->setRowVisible(bakeOrNull,
                                        isStatic == true && (isDynamicCelestial == false || hasOptedIn == true));
                    const bool hasFlicker = flickerEnabled.isChecked();
                    bakeOrNull->setEnabled(enabledOrNull->isChecked() == true && hasFlicker == false);
                    bakeOrNull->setToolTip(hasFlicker == true ? QStringLiteral("Turn off Flicker to bake this light.")
                                                              : bakeTooltip);
                    enabledOrNull->setEnabled(hasOptedIn == false);
                    suggestion->setVisible(isStatic == true && isDynamicCelestial == false && hasOptedIn == false &&
                                           hasFlicker == false);
                };
                connect(staticTransformOrNull, &QCheckBox::toggled, group, refresh);
                connect(bakeOrNull, &QCheckBox::toggled, group, refresh);
                connect(&flickerEnabled, &QCheckBox::toggled, group, refresh);
                connect(enabledOrNull, &QCheckBox::toggled, group, refresh);
                if (kindOrNull != nullptr)
                {
                    connect(kindOrNull, &QComboBox::currentIndexChanged, group, refresh);
                }
                if (roleOrNull != nullptr)
                {
                    connect(roleOrNull, &QComboBox::currentIndexChanged, group, refresh);
                }
                refresh();
            }
        }
        if (Document_.HasBuiltInSchema() == true && cid == QStringLiteral("light"))
        {
            configureFixtureGlowField(*group, *rows);
        }
        if (IsBuiltInWorld(Document_) == true && cid == RENDERABLE_COMPONENT)
        {
            addCoverageRows(cid, GetWorldCoverageKey(), values.value(GetWorldCoverageKey()), *group, *rows);
        }
        if (IsBuiltInWorld(Document_) == true && cid == GetGiProbeVolumeComponentId())
        {
            QCheckBox* enabledOrNull =
                qobject_cast<QCheckBox*>(Fields_.value(FieldKey(cid, QStringLiteral("enabled"))));
            if (enabledOrNull != nullptr)
            {
                addProbeBakeStatus(*rows, *enabledOrNull);
            }
            configureProbeVolumeFields(*group, *rows, cid, attached);
        }
        if (Document_.HasBuiltInSchema() == true && cid == GetAbsorbingMediumComponentId())
        {
            configureAbsorbingMediumFields(*group, *rows, cid);
        }
        addComponentActions(*section, component);
        if (transformGridOrNull != nullptr)
        {
            AddTransformResetActions(*section, *transformGridOrNull);
        }
        if (Document_.HasBuiltInSchema() == true && cid == QStringLiteral("light"))
        {
            QStringList otherEarthLights;
            for (const QJsonValue candidate : Document_.Draft().value(QStringLiteral("entities")).toArray())
            {
                const QJsonObject otherEntity = candidate.toObject();
                if (Document_.GetEntityKey(otherEntity) != Selected_ &&
                    IsWorldEarthLight(otherEntity.value(QStringLiteral("components"))
                                          .toObject()
                                          .value(QStringLiteral("light"))
                                          .toObject()) == true)
                {
                    otherEarthLights.append(otherEntity.value(QStringLiteral("name")).toString());
                }
            }
            ConfigureCelestialLightFields(*group, *rows, Fields_, otherEarthLights);
        }
        else if (Document_.HasBuiltInSchema() == true && cid == GetWorldAtmosphereComponentId())
        {
            ConfigureAtmosphereFields(*group, *rows, Fields_, Document_);
        }
        else
        {
            group->setMinimumHeight(rows->totalHeightForWidth(WORLD_PROPERTY_LAYOUT_WIDTH));
        }
        if (Document_.HasBuiltInSchema() == true && cid == QStringLiteral("onInteract"))
        {
            QComboBox* targetOrNull = qobject_cast<QComboBox*>(Fields_.value(FieldKey(cid, QStringLiteral("light"))));
            if (targetOrNull != nullptr)
            {
                addSwitchInspector(*rows, *targetOrNull);
            }
        }
        if (Document_.HasBuiltInSchema() == true &&
            (cid == QStringLiteral("interactBehavior") || cid == QStringLiteral("flashlight")))
        {
            QPushButton* openScript = new QPushButton(QStringLiteral("Open Behavior Script"), group);
            openScript->setObjectName(QStringLiteral("worldOpenBehaviorScript"));
            rows->addRow(openScript);
            connect(openScript, &QPushButton::clicked, this, [this, componentId = cid, entityId = Selected_]() {
                if (Apply() == true)
                {
                    const QJsonObject selectedEntity = Document_.Entity(entityId);
                    const QString asset = selectedEntity.value(QStringLiteral("components"))
                                              .toObject()
                                              .value(componentId)
                                              .toObject()
                                              .value(QStringLiteral("asset"))
                                              .toString();
                    Q_EMIT BehaviorScriptRequested(asset);
                }
            });
            QPushButton* showResult = new QPushButton(QStringLiteral("Show Last Play Result"), group);
            showResult->setObjectName(QStringLiteral("worldShowBehaviorResult"));
            rows->addRow(showResult);
            connect(showResult, &QPushButton::clicked, this, [this, entityId = Selected_]() {
                Q_EMIT BehaviorResultRequested(entityId);
            });
        }
        ConfigureConditionalFields(*rows, component, Fields_, [group, rows]() {
            group->setMinimumHeight(rows->totalHeightForWidth(WORLD_PROPERTY_LAYOUT_WIDTH));
        });
        Inspector_->addWidget(section);
    }
    mMetadataRowsOrNull = nullptr;
    Inspector_->removeWidget(metadata);
    Inspector_->addWidget(metadata);
    finishComponentMenu();
    addPropertyEditor();
    Inspector_->addStretch();
    refreshSwitchTrace();
    recordAppliedFields();
    mLabelColumn->Update();
}
void WorldWorkspace::addComponentChoice(const QString& label, const QString& component)
{
    QMenu* menu = mComponentMenu;
    QString title = label;
    if (Document_.GetProjectTags().contains(component) == true && label.contains(QLatin1Char('.')) == true)
    {
        const QString group = label.section(QLatin1Char('.'), 0, 0);
        title = label.section(QLatin1Char('.'), 1);
        QMenu* groupOrNull = mComponentMenu->findChild<QMenu*>(QStringLiteral("worldTagGroup:") + group);
        if (groupOrNull == nullptr)
        {
            groupOrNull = new QMenu(group, mComponentMenu);
            groupOrNull->setObjectName(QStringLiteral("worldTagGroup:") + group);
        }
        if (mComponentMenu->actions().contains(groupOrNull->menuAction()) == false)
        {
            mComponentMenu->addMenu(groupOrNull);
        }
        menu = groupOrNull;
    }
    QAction* action = menu->addAction(GetEditorIcon(GetComponentIcon(component)), title);
    action->setObjectName(QStringLiteral("worldAttach:") + component);
    action->setData(component);
}
void WorldWorkspace::finishComponentMenu()
{
    const QList<QAction*> choices = mComponentMenu->actions();
    if (choices.isEmpty() == true)
    {
        Attach_->setToolTip(QStringLiteral("Every component this project offers is already on the entity"));
    }
    else
    {
        Attach_->setToolTip(QStringLiteral("Add a component to the selected entity"));
    }
    if (choices.size() <= COMPONENT_MENU_SEARCH_THRESHOLD)
    {
        return;
    }
    // A long list gets a search field on top: typing narrows the components by name.
    QLineEdit* search = new QLineEdit(mComponentMenu);
    search->setObjectName(QStringLiteral("worldComponentSearch"));
    search->setPlaceholderText(QStringLiteral("Search components"));
    search->setAccessibleName(QStringLiteral("Search components"));
    search->setClearButtonEnabled(true);
    QWidgetAction* searchAction = new QWidgetAction(mComponentMenu);
    searchAction->setDefaultWidget(search);
    mComponentMenu->insertAction(choices.first(), searchAction);
    mComponentMenu->insertSeparator(choices.first());
    connect(search, &QLineEdit::textChanged, mComponentMenu, [choices](const QString& text) {
        for (QAction* choice : choices)
        {
            bool isMatch = choice->text().contains(text, Qt::CaseInsensitive);
            if (choice->menu() != nullptr)
            {
                for (QAction* child : choice->menu()->actions())
                {
                    const bool hasTag = child->data().toString().contains(text, Qt::CaseInsensitive);
                    child->setVisible(hasTag);
                    isMatch = isMatch == true || hasTag == true;
                }
            }
            choice->setVisible(isMatch);
        }
    });
    connect(mComponentMenu, &QMenu::aboutToShow, search, [search]() {
        search->clear();
        search->setFocus();
    });
}
void WorldWorkspace::addComponentActions(InspectorSection& inoutSection, const QJsonObject& component)
{
    const QString cid = component.value(QStringLiteral("id")).toString();
    QAction& reset =
        inoutSection.AddMenuAction(QStringLiteral("Reset to Defaults"), QStringLiteral("worldResetComponent:") + cid);
    // The Generated Human panel applies each choice itself, so there are no staged fields to reset.
    reset.setVisible(Document_.HasBuiltInSchema() == false || cid != GetGeneratedHumanComponentId());
    connect(&reset, &QAction::triggered, this, [this, component, cid]() {
        bool hasReset = false;
        for (const QJsonValue value : component.value(QStringLiteral("properties")).toArray())
        {
            const QJsonObject property = value.toObject();
            const QJsonValue fallback = property.value(QStringLiteral("default"));
            QWidget* fieldOrNull = Fields_.value(FieldKey(cid, property.value(QStringLiteral("id")).toString()));
            if (fieldOrNull != nullptr && fallback.isUndefined() == false)
            {
                SetFieldToValue(*fieldOrNull, fallback, Display(fallback));
                hasReset = true;
            }
        }
        if (hasReset == true)
        {
            markInspectorPending();
            Changed(QStringLiteral("Fields set to the project defaults. Apply Changes keeps them; Reset Fields "
                                   "returns to the last applied edit."));
        }
    });
    QAction& copy =
        inoutSection.AddMenuAction(QStringLiteral("Copy Values"), QStringLiteral("worldCopyComponent:") + cid);
    connect(&copy, &QAction::triggered, this, [this, cid]() {
        const QJsonObject values =
            Document_.Entity(Selected_).value(QStringLiteral("components")).toObject().value(cid).toObject();
        QGuiApplication::clipboard()->setText(QString::fromUtf8(QJsonDocument(values).toJson(QJsonDocument::Indented)));
        Changed(QStringLiteral("Applied values copied as JSON."));
    });
    if (component.value(QStringLiteral("required")).toBool() == true)
    {
        inoutSection.SetRequired(QStringLiteral("Required by this project, so it cannot be removed"));
        return;
    }
    QAction& remove =
        inoutSection.AddMenuAction(QStringLiteral("Remove Component"), QStringLiteral("worldDetach:") + cid);
    connect(&remove, &QAction::triggered, this, [this, cid]() {
        if (Pending_)
        {
            Changed(QStringLiteral("Apply or reset fields before removing a component."));
            return;
        }
        QString error;
        if (Document_.Detach(Selected_, error, cid) == false)
        {
            Changed(error);
            return;
        }
        Render();
        Snapshot();
        Changed(QStringLiteral("Component removed. Undo is available."));
    });
}
QString WorldWorkspace::readFieldState(const QWidget& field)
{
    if (const QCheckBox* checkOrNull = qobject_cast<const QCheckBox*>(&field); checkOrNull != nullptr)
    {
        return checkOrNull->isChecked() == true ? QStringLiteral("true") : QStringLiteral("false");
    }
    if (const QComboBox* choicesOrNull = qobject_cast<const QComboBox*>(&field); choicesOrNull != nullptr)
    {
        return QString::number(choicesOrNull->currentIndex());
    }
    if (const QLineEdit* textOrNull = qobject_cast<const QLineEdit*>(&field); textOrNull != nullptr)
    {
        return textOrNull->text();
    }
    if (const WorldEarthTimeField* timeOrNull = qobject_cast<const WorldEarthTimeField*>(&field); timeOrNull != nullptr)
    {
        return QString::number(timeOrNull->GetDaysSinceEpoch(), 'g', QLocale::FloatingPointShortest);
    }
    return {};
}
void WorldWorkspace::recordAppliedFields()
{
    mAppliedFields.clear();
    for (const QString& key : Fields_.keys())
    {
        mAppliedFields.insert(key, readFieldState(*Fields_.value(key)));
    }
    if (Name_ != nullptr)
    {
        mAppliedFields.insert(QStringLiteral("name"), Name_->text());
    }
}
foundation::int32 WorldWorkspace::countUnappliedFields() const
{
    foundation::int32 count = mPropertyEditorOrNull != nullptr ? mPropertyEditorOrNull->CountChangedFields() : 0;
    for (const QString& key : Fields_.keys())
    {
        const bool hasChanged =
            mAppliedFields.contains(key) == true && mAppliedFields.value(key) != readFieldState(*Fields_.value(key));
        count += hasChanged == true ? 1 : 0;
    }
    const bool hasNameChanged = Name_ != nullptr && mAppliedFields.contains(QStringLiteral("name")) == true &&
                                mAppliedFields.value(QStringLiteral("name")) != Name_->text();
    count += hasNameChanged == true ? 1 : 0;
    return count;
}
void WorldWorkspace::updateCommitFooter()
{
    if (Pending_ == false)
    {
        mCommitFooter->hide();
        return;
    }
    const foundation::int32 count = countUnappliedFields();
    mPendingSummary->setText(count == 1  ? QStringLiteral("1 unapplied change")
                             : count > 1 ? QStringLiteral("%1 unapplied changes").arg(count)
                                         : QStringLiteral("Unapplied changes"));
    mCommitFooter->show();
}
void WorldWorkspace::PickTint(const QString& id, const QJsonObject& binding)
{
    if (Pending_ || id != Selected_ || Document_.Entity(id).isEmpty())
    {
        return;
    }
    const QString component = binding.value(QStringLiteral("component")).toString();
    const QJsonObject properties = binding.value(QStringLiteral("properties")).toObject();
    const auto findField = [this, &component, &properties](const QString& channel) {
        return qobject_cast<QLineEdit*>(Fields_.value(FieldKey(component, properties.value(channel).toString())));
    };
    QLineEdit* redOrNull = findField(QStringLiteral("r"));
    QLineEdit* greenOrNull = findField(QStringLiteral("g"));
    QLineEdit* blueOrNull = findField(QStringLiteral("b"));
    if (redOrNull == nullptr || greenOrNull == nullptr || blueOrNull == nullptr)
    {
        Changed(QStringLiteral("Tint mapping no longer matches the inspector. Fields were preserved."));
        return;
    }
    // A project may map the tint to properties the inspector shows without a swatch, so Tint… brings its own, hidden
    // beside the fields. It previews and cancels like a visible one, and goes with the fields when the World changes.
    QWidget* rowOrNull = redOrNull->parentWidget();
    LUDUS_ASSERT(rowOrNull != nullptr);
    const QString name = QStringLiteral("worldTintSwatch");
    ColourSwatch* swatchOrNull = rowOrNull->findChild<ColourSwatch*>(name, Qt::FindDirectChildrenOnly);
    if (swatchOrNull == nullptr)
    {
        swatchOrNull = new ColourSwatch(*redOrNull, *greenOrNull, *blueOrNull, rowOrNull);
        swatchOrNull->setObjectName(name);
        swatchOrNull->hide();
        connectColourSwatch(*swatchOrNull);
    }
    swatchOrNull->OpenPicker(QStringLiteral("Tint — ") + Document_.Entity(id).value(QStringLiteral("name")).toString());
}
void WorldWorkspace::connectColourSwatch(ColourSwatch& inoutSwatch)
{
    connect(&inoutSwatch, &ColourSwatch::PickStarted, this, [this]() { mWasPendingBeforePick = Pending_; });
    connect(&inoutSwatch, &ColourSwatch::Picked, this, &WorldWorkspace::markInspectorPending);
    connect(&inoutSwatch, &ColourSwatch::PickReverted, this, &WorldWorkspace::revertPickedColour);
}
void WorldWorkspace::markInspectorPending()
{
    setInspectorPending(true);
}

void WorldWorkspace::markInspectorPendingWithoutPreview()
{
    setInspectorPending(false);
}

void WorldWorkspace::revertPickedColour()
{
    if (mWasPendingBeforePick == true)
    {
        // Other unapplied fields remain; the viewport returns to them.
        markInspectorPending();
        return;
    }
    Pending_ = false;
    DraftTimer_.start();
    Changed(QStringLiteral("Colour unchanged."));
}

void WorldWorkspace::setInspectorPending(bool shouldPreview)
{
    Pending_ = true;
    if (shouldPreview == true)
    {
        DraftTimer_.start();
    }
    Changed(QStringLiteral(
        "Unapplied fields. Apply Changes validates them together; Reset Fields keeps the last applied edit."));
}
void WorldWorkspace::Changed(const QString& message)
{
    if (message.isEmpty() == false)
    {
        Status_->setText(
            message +
            (RecoveryFailed_
                 ? QStringLiteral(" Recovery could not be written; Save World is required to preserve this edit.")
                 : QString()));
        Q_EMIT StatusMessage(Status_->text(), false);
    }
    const bool isBusy = SceneBusy();
    const bool hasPropertyDraft = mPropertyEditorOrNull != nullptr && mPropertyEditorOrNull->HasDraft() == true;
    const bool canEditSingleFields = hasPropertyDraft == false && (isBusy == false || DraftPreview_ == true);
    if (Name_ != nullptr)
    {
        Name_->setEnabled(canEditSingleFields);
    }
    const QString lightComponent = QStringLiteral("light");
    const QCheckBox* cycleOrNull =
        Document_.HasBuiltInSchema() == true
            ? qobject_cast<QCheckBox*>(Fields_.value(FieldKey(lightComponent, WORLD_DAY_NIGHT_CYCLE)))
            : nullptr;
    const QWidget* lengthOrNull =
        cycleOrNull != nullptr ? Fields_.value(FieldKey(lightComponent, WORLD_DAY_LENGTH)) : nullptr;
    const bool canEditDayLength = cycleOrNull == nullptr || cycleOrNull->isChecked() == true;
    const QWidget* glowOrNull = Fields_.value(FieldKey(lightComponent, QString(WORLD_LIGHT_FIXTURE_GLOW)));
    for (QWidget* field : Fields_)
    {
        field->setEnabled(canEditSingleFields == true && (field != lengthOrNull || canEditDayLength == true) &&
                          (field != glowOrNull || mCanDriveFixtureGlow == true));
    }
    if (mPropertyEditorOrNull != nullptr)
    {
        mPropertyEditorOrNull->setEnabled(isBusy == false && (Pending_ == false || hasPropertyDraft == true));
    }
    mEntities->setEnabled(Pending_ == false && isBusy == false);
    mEntitySearch->setEnabled(mEntities->isEnabled());
    mLightsPanel->setEnabled(Pending_ == false && isBusy == false);
    mMaterialsPanel->setEnabled(Pending_ == false && isBusy == false);
    mCameraPanel->setEnabled(Pending_ == false && isBusy == false);
    mEnvironmentPanel->setEnabled(Pending_ == false && isBusy == false);
    mComparisonPanel->setEnabled(Pending_ == false && isBusy == false);
    const bool isWorkerActive = isSceneWorkerActive();
    Import_->setEnabled(Document_.Loaded() && HasWorldDemoSchema(Document_) == false && Pending_ == false &&
                        isWorkerActive == false);
    PlayButton_->setEnabled(Document_.Loaded() && isBusy == false);
    CancelScene_->setVisible(isBusy);
    CancelScene_->setEnabled(Scene_->CanCancel());
    const qsizetype entityCount = Document_.Draft().value(QStringLiteral("entities")).toArray().size();
    mAddEntity->setEnabled(Document_.Loaded() == true && Pending_ == false &&
                           entityCount < WorldDocument::MAX_ENTITIES && isBusy == false);
    mDuplicateEntities->setEnabled(Selected_.isEmpty() == false && Pending_ == false &&
                                   entityCount + mSelectedEntities.size() <= WorldDocument::MAX_ENTITIES &&
                                   isBusy == false);
    mDeleteEntities->setEnabled(Selected_.isEmpty() == false && Pending_ == false && isBusy == false);
    mRenameEntity->setEnabled(mSelectedEntities.size() == 1 && Pending_ == false && isBusy == false);
    mFrameSelectedEntity->setEnabled(mSelectedEntities.size() == 1 && Pending_ == false && isBusy == false &&
                                     IsPlayingInViewport() == false);
    mShowRenderParticipation->setEnabled(mSelectedEntities.size() == 1);
    updateEntityVisibilityAction();
    // World presets exist only in a default World; a project schema never offers a menu of disabled items.
    const bool hasPresets = Document_.Loaded() == false || IsBuiltInWorld(Document_) == true;
    mAddObjectButton->setVisible(hasPresets);
    mAddObjectButton->setEnabled(mAddEntity->isEnabled());
    mAddObjectButton->menu()->menuAction()->setVisible(hasPresets);
    Attach_->setEnabled(mSelectedEntities.isEmpty() == false && Pending_ == false &&
                        mComponentMenu->actions().isEmpty() == false && isBusy == false);
    // A draft preview only shows the fields; Apply clicked during it waits for it (requestApply).
    Apply_->setEnabled(Pending_ && (isBusy == false || DraftPreview_ == true));
#if defined(Q_OS_WASM)
    TraceWorldApplyAvailability(Apply_->isEnabled() == true ? 1 : 0);
    TraceWorldSceneActions(CanSave() == true ? 1 : 0, Import_->isEnabled() == true ? 1 : 0);
#endif
    Reset_->setEnabled(Pending_ && isBusy == false);
    updateCommitFooter();
    QPushButton* mapOrNull = findChild<QPushButton*>(QStringLiteral("worldMapMaterial"));
    const QComboBox* replacementsOrNull = findChild<QComboBox*>(QStringLiteral("worldMaterialReplacement"));
    if (mapOrNull != nullptr && replacementsOrNull != nullptr)
    {
        mapOrNull->setEnabled(replacementsOrNull->isEnabled() == true && Pending_ == false && isBusy == false);
    }
    QPushButton* sharedCoatingOrNull = findChild<QPushButton*>(QStringLiteral("worldApplySharedCoating"));
    if (sharedCoatingOrNull != nullptr)
    {
        sharedCoatingOrNull->setEnabled(Pending_ == true && isBusy == false);
    }
    QPushButton* restoreCoatingOrNull = findChild<QPushButton*>(QStringLiteral("worldRestoreCoating"));
    if (restoreCoatingOrNull != nullptr)
    {
        restoreCoatingOrNull->setEnabled(Pending_ == false && isBusy == false);
    }
    for (const QString& name : {QStringLiteral("worldAssignProjectBrdf"),
                                QStringLiteral("worldRestoreProjectBrdf"),
                                QStringLiteral("worldRevealMaterial"),
                                QStringLiteral("worldEditMaterial")})
    {
        QAbstractButton* buttonOrNull = findChild<QAbstractButton*>(name);
        if (buttonOrNull != nullptr)
        {
            buttonOrNull->setEnabled(Pending_ == false && isBusy == false);
        }
    }
    const bool hasRecovery = Document_.Loaded() && Dirty() == false && Unsaved_ == false &&
                             QFileInfo::exists(Path_ + QStringLiteral(".ludus-recovery"));
    Recovery_->setVisible(hasRecovery);
    Recovery_->setEnabled(hasRecovery == true && isWorkerActive == false);
    // A breadcrumb of the World's folders and name; the file path and extension stay in the tooltip.
    PathLabel_->setText(Path_.isEmpty() ? QStringLiteral("No world open")
                                        : (Dirty() ? WORLD_UNSAVED_MARK.toString() : QString()) +
                                              MakeWorldBreadcrumb(QDir(Root_).relativeFilePath(Path_)));
    PathLabel_->setAccessibleName(
        Path_.isEmpty()
            ? QStringLiteral("No world open")
            : QStringLiteral("World %1%2")
                  .arg(QDir(Root_).relativeFilePath(Path_), Dirty() ? QStringLiteral(", unsaved changes") : QString()));
    PathLabel_->setToolTip((Path_.isEmpty() ? QString() : QDir::toNativeSeparators(Path_) + QStringLiteral("\n\n")) +
                           GetWorldIntroduction());
    Render_->SetSelection(Selected_, Pending_);
    updateViewportInteraction();
    updateWorldMap();
    updateTerrainActions();
    if (mVoxelPanelOrNull != nullptr && mVoxelPanelOrNull->IsOpen() == true)
    {
        mVoxelPanelOrNull->SetHistoryActions(CanUndo(), CanRedo());
    }
    Q_EMIT DocumentChanged();
}
bool WorldWorkspace::readProjectBrdfRoughness(QJsonObject& inoutScene, QString& outError, QWidget*& outInvalidOrNull)
{
    QLineEdit* fieldOrNull = qobject_cast<QLineEdit*>(Fields_.value(QStringLiteral("scene/project_brdf/roughness")));
    if (fieldOrNull == nullptr || fieldOrNull->text() == fieldOrNull->property("initialRoughnessText").toString())
    {
        return true;
    }
    QJsonValue roughness;
    if (WorldDocument::ParseValue(MakeProjectBrdfRoughnessProperty(), fieldOrNull->text(), roughness, outError) ==
        false)
    {
        outInvalidOrNull = fieldOrNull;
        return false;
    }
    QJsonObject binding = inoutScene.value(QStringLiteral("project_brdf")).toObject();
    if (binding.isEmpty() == true)
    {
        binding.insert(QStringLiteral("material"), Document_.GetInheritedMaterialId(inoutScene));
    }
    binding.insert(QStringLiteral("roughness"), roughness);
    inoutScene.insert(QStringLiteral("project_brdf"), binding);
    return true;
}

bool WorldWorkspace::readCoatingFields(QJsonObject& inoutScene, QString& outError, QWidget*& outInvalidOrNull)
{
    // The inspector shows a coated conductor's conductor fields too; a coated diffuse ends after its coat.
    const QString conductorKey =
        QStringLiteral("scene/coating/") + COATING_FIELDS[COATED_DIFFUSE_COATING_FIELD_COUNT].GetName();
    const bool hasConductor = Fields_.contains(conductorKey);
    QJsonObject coating;
    bool hasChanged = false;
    for (const CoatingField& property :
         GetCoatingFields(hasConductor == true ? content::scene_format::MaterialModel::CoatedConductor
                                               : content::scene_format::MaterialModel::CoatedDiffuse))
    {
        QLineEdit* fieldOrNull =
            qobject_cast<QLineEdit*>(Fields_.value(QStringLiteral("scene/coating/") + property.GetName()));
        if (fieldOrNull == nullptr)
        {
            return true;
        }
        QJsonValue value;
        bool hasFieldChanged = false;
        if (ReadCoatingInput(property, *fieldOrNull, value, hasFieldChanged, outError) == false)
        {
            outInvalidOrNull = fieldOrNull;
            return false;
        }
        hasChanged = hasChanged == true || hasFieldChanged == true;
        property.Write(value, coating);
    }
    if (hasChanged == true)
    {
        inoutScene.insert(QStringLiteral("coating"), coating);
    }
    return true;
}

bool WorldWorkspace::isPresentingAppliedWorld() const
{
    return Document_.Draft().contains(QStringLiteral("scene")) == true ? Scene_->IsPresentingWorld(Document_)
                                                                       : Render_->IsPresentingWorld();
}

void WorldWorkspace::addProbeBakeStatus(QFormLayout& inoutRows, const QCheckBox& enabled)
{
    QLabel* status = new QLabel(inoutRows.parentWidget());
    status->setObjectName(QStringLiteral("worldProbeBakeStatus"));
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    AddInspectorRow(inoutRows, QStringLiteral("Bake status"), *status);
    QLabel* usage = new QLabel(inoutRows.parentWidget());
    usage->setObjectName(QStringLiteral("worldProbeViewportUsage"));
    usage->setWordWrap(true);
    AddInspectorRow(inoutRows, QStringLiteral("Viewport use"), *usage);
    QPushButton* retry = new QPushButton(QStringLiteral("Retry bake"), inoutRows.parentWidget());
    retry->setObjectName(QStringLiteral("worldRetryProbeBake"));
    inoutRows.addRow(retry);
    inoutRows.setRowVisible(retry, false);

    const auto refresh = [this, status, usage, retry, &inoutRows, &enabled, entity = Selected_]() {
        const QJsonObject components = Document_.Entity(entity).value(QStringLiteral("components")).toObject();
        const bool isAppliedEnabled =
            components.value(GetGiProbeVolumeComponentId()).toObject().value(QStringLiteral("enabled")).toBool();
        const RenderPreview& preview = GetRenderPreview();
        QString message;
        QString viewportUse;
        bool canRetry = false;
        if (isAppliedEnabled == false)
        {
            message = QStringLiteral("Disabled.");
        }
        else if (isPresentingAppliedWorld() == false)
        {
            const bool hasScene = Document_.Draft().contains(QStringLiteral("scene"));
            const QString problem = hasScene == true ? SceneError_ : Render_->GetLoadError();
            if (problem.isEmpty() == false && SceneBusy() == false)
            {
                message = QStringLiteral("Waiting for the current World preview. %1").arg(problem);
            }
            else if (hasScene == false && RenderScene::GetSource(Root_, Document_) == RenderSceneSource::None)
            {
                message = QStringLiteral("Waiting for a scene. Add renderable geometry or import a scene.");
            }
            else
            {
                message = QStringLiteral("Waiting for the current World preview to finish loading.");
            }
        }
        else
        {
            switch (preview.GetProbeBakeStatus())
            {
                case WorldProbeBakeStatus::Disabled:
                case WorldProbeBakeStatus::WaitingForScene:
                    message = QStringLiteral("Waiting for a lit scene. Add renderable geometry or import a scene.");
                    break;
                case WorldProbeBakeStatus::WaitingForGeometry:
                    message = QStringLiteral("Waiting for geometry. Add a static mesh to the World.");
                    break;
                case WorldProbeBakeStatus::WaitingForLight:
                    message = QStringLiteral("Waiting for an always-on light. Turn on Bake always-on lighting in a "
                                             "static light’s Properties and "
                                             "apply the change.");
                    break;
                case WorldProbeBakeStatus::NeedsNativeViewport:
                    message = QStringLiteral("Waiting for a native Lit viewport. Open this World in the native Editor "
                                             "with render preview enabled.");
                    break;
                case WorldProbeBakeStatus::WaitingForViewport:
                    message = QStringLiteral("Waiting for the Lit viewport. Resume the viewport or switch to Lit.");
                    break;
                case WorldProbeBakeStatus::Queued:
                    message = QStringLiteral("Queued for the current World.");
                    break;
                case WorldProbeBakeStatus::Baking:
                    message = QStringLiteral("Baking the current World…");
                    break;
                case WorldProbeBakeStatus::Ready: {
                    message = QStringLiteral("Ready for the current World.");
                    const QString warning = preview.GetSurfaceBakeState().DescribeRejectedProbes(preview.Scene());
                    if (warning.isEmpty() == false)
                    {
                        message += QLatin1Char(' ') + warning;
                    }
                    viewportUse = describeProbeViewportUse();
                    break;
                }
                case WorldProbeBakeStatus::Failed:
                    message = preview.GetSurfaceBakeFailure();
                    canRetry = true;
                    break;
            }
        }
        if (enabled.isChecked() != isAppliedEnabled)
        {
            message += enabled.isChecked() == true ? QStringLiteral(" Choose Apply Changes to enable baked GI.")
                                                   : QStringLiteral(" Choose Apply Changes to disable baked GI.");
        }
        status->setText(message);
        usage->setText(viewportUse);
        inoutRows.setRowVisible(usage, viewportUse.isEmpty() == false);
        inoutRows.setRowVisible(retry, canRetry);
    };
    connect(&enabled, &QCheckBox::toggled, status, refresh);
    connect(this, &WorldWorkspace::DocumentChanged, status, refresh);
    connect(this, &WorldWorkspace::RenderPreviewChanged, status, refresh);
    connect(Render_, &RenderPanel::Loaded, status, refresh);
    connect(&Render_->Preview(), &RenderPreview::ProbeBakeChanged, status, refresh, Qt::QueuedConnection);
    connect(&Scene_->GetRenderPreview(), &RenderPreview::ProbeBakeChanged, status, refresh, Qt::QueuedConnection);
    connect(&Render_->GetViewport(), &PreviewViewport::ProbePresentationChanged, status, refresh, Qt::QueuedConnection);
    connect(&Scene_->GetViewport(), &PreviewViewport::ProbePresentationChanged, status, refresh, Qt::QueuedConnection);
    connect(retry, &QPushButton::clicked, status, [this]() {
        if (isPresentingAppliedWorld() == true)
        {
            GetRenderPreview().RetryProbeBake();
        }
    });
    refresh();
}

QString WorldWorkspace::describeProbeViewportUse()
{
    const bool hasScene = Document_.Draft().contains(QStringLiteral("scene"));
    const PreviewViewport& viewport = hasScene == true ? Scene_->GetViewport() : Render_->GetViewport();
    const RenderPreview& preview = GetRenderPreview();
    const WorldLightingFrame shown = viewport.GetPresentedWorldLightingFrame();
    const QSharedPointer<const WorldSurfaceBake> bake = preview.GetSurfaceBake();
    if (bake.isNull() == true || shown.BakeKey != bake->LightingKey || shown.BakeMode != bake->Mode)
    {
        return QStringLiteral("Waiting for the viewport to show the current bake. Resume the viewport if paused.");
    }
    if (shown.HasProbeLightingOutput == false)
    {
        return QStringLiteral(
            "Choose Final output in the renderer or Lit in the built-in viewport to check probe use.");
    }
    if (shown.ProbeReceiverDraws == 0)
    {
        return preview.Scene().GiProbeReceiverIds.isEmpty() == true
                   ? QStringLiteral("0 receiver draws. Add GI Probe Receiver to a renderable mesh and apply the edit.")
                   : QStringLiteral("0 receiver draws. Check that the active renderer supports baked probe GI and that "
                                    "the receiver meshes are renderable.");
    }
    return shown.ProbeReceiverDraws == 1
               ? QStringLiteral("Probe atlas bound to 1 receiver draw.")
               : QStringLiteral("Probe atlas bound to %1 receiver draws.").arg(shown.ProbeReceiverDraws);
}

void WorldWorkspace::configureProbeVolumeFields(QWidget& inoutGroup,
                                                QFormLayout& inoutRows,
                                                const QString& cid,
                                                const QJsonObject& components)
{
    QComboBox* layoutOrNull = qobject_cast<QComboBox*>(Fields_.value(FieldKey(cid, GetGiProbeLayoutKey())));
    if (layoutOrNull == nullptr)
    {
        return;
    }
    const GiProbeLayout authoredLayout = ReadWorldGiProbeLayout(components);
    {
        // A volume saved before the layout existed keeps its counts; show that without marking an edit.
        const QSignalBlocker blocker(layoutOrNull);
        layoutOrNull->setCurrentIndex(layoutOrNull->findData(GetGiProbeLayoutWord(authoredLayout)));
    }
    QVector<QWidget*> countFields;
    for (const QString& axis : {QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")})
    {
        QWidget* fieldOrNull = Fields_.value(FieldKey(cid, QStringLiteral("count") + axis));
        if (fieldOrNull != nullptr)
        {
            countFields.append(GetFormRowWidget(inoutRows, fieldOrNull));
        }
    }
    WorldGiProbeVolume volume;
    QString error;
    const bool hasVolume = ReadWorldGiProbeVolume(components, volume, error) == true && volume.Grid.Counts[0] != 0;
    QLabel* summary = new QLabel(&inoutGroup);
    summary->setObjectName(QStringLiteral("worldProbeSummary"));
    summary->setWordWrap(true);
    QPushButton* cover = new QPushButton(&inoutGroup);
    cover->setObjectName(QStringLiteral("worldProbeCoverSpacing"));
    const foundation::float64 coveringSpacing =
        hasVolume == true ? ComputeGiProbeSpacingCoveringSize(volume.SizeWorld) : 0;
    cover->setText(QStringLiteral("Use %1 m spacing").arg(FormatInspectorNumber(coveringSpacing)));
    connect(cover, &QPushButton::clicked, this, [this, coveringSpacing]() { coverProbeVolume(coveringSpacing); });
    inoutRows.addRow(summary);
    inoutRows.addRow(cover);
    QString volumeSummary;
    if (hasVolume == true && volume.Layout == GiProbeLayout::Volume)
    {
        volumeSummary = QStringLiteral("%1 × %2 × %3 probes at %7 m spacing. Volume size %4 × %5 × %6 m.")
                            .arg(volume.Grid.Counts[0])
                            .arg(volume.Grid.Counts[1])
                            .arg(volume.Grid.Counts[2])
                            .arg(FormatInspectorNumber(static_cast<foundation::float64>(volume.SizeWorld.X)),
                                 FormatInspectorNumber(static_cast<foundation::float64>(volume.SizeWorld.Y)),
                                 FormatInspectorNumber(static_cast<foundation::float64>(volume.SizeWorld.Z)),
                                 FormatInspectorNumber(static_cast<foundation::float64>(volume.Grid.Spacing)));
        if (volume.IsCoverageLimited() == true)
        {
            volumeSummary += QLatin1Char(' ') + DescribeWorldGiProbeCoverage(volume);
        }
    }
    const bool isCoverageLimited = hasVolume == true && volume.IsCoverageLimited() == true;
    const auto refresh =
        [layoutOrNull, countFields, summary, cover, volumeSummary, authoredLayout, isCoverageLimited, &inoutRows]() {
            const bool isCountsLayout =
                layoutOrNull->currentData().toString() == GetGiProbeLayoutWord(GiProbeLayout::Counts);
            for (QWidget* field : countFields)
            {
                inoutRows.setRowVisible(field, isCountsLayout);
            }
            const bool isAuthoredLayout = (authoredLayout == GiProbeLayout::Counts) == isCountsLayout;
            summary->setText(isAuthoredLayout == true
                                 ? volumeSummary
                                 : QStringLiteral("Click Apply Changes to enable volume resizing in the viewport."));
            inoutRows.setRowVisible(summary, isCountsLayout == false);
            inoutRows.setRowVisible(cover,
                                    isCountsLayout == false && isAuthoredLayout == true && isCoverageLimited == true);
        };
    connect(layoutOrNull, &QComboBox::currentIndexChanged, summary, refresh);
    refresh();
}

void WorldWorkspace::configureFixtureGlowField(QWidget& inoutGroup, QFormLayout& inoutRows)
{
    const QString light = QStringLiteral("light");
    QComboBox* fixtureOrNull =
        qobject_cast<QComboBox*>(Fields_.value(FieldKey(light, QString(WORLD_LIGHT_FIXTURE_MESH))));
    QCheckBox* glowOrNull = qobject_cast<QCheckBox*>(Fields_.value(FieldKey(light, QString(WORLD_LIGHT_FIXTURE_GLOW))));
    if (fixtureOrNull == nullptr || glowOrNull == nullptr)
    {
        return;
    }
    // Name of the other light that drives each lamp.
    QHash<QString, QString> otherDrivers;
    for (const QJsonValue entry : Document_.Draft().value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = entry.toObject();
        const QJsonObject values = entity.value(QStringLiteral("components")).toObject().value(light).toObject();
        if (Document_.GetEntityKey(entity) != Selected_ && values.value(WORLD_LIGHT_FIXTURE_GLOW).toBool() == true)
        {
            otherDrivers.insert(values.value(WORLD_LIGHT_FIXTURE_MESH).toString(),
                                entity.value(QStringLiteral("name")).toString());
        }
    }
    const QString help = glowOrNull->toolTip();
    QFormLayout* rows = &inoutRows;
    const auto refresh = [this, fixtureOrNull, glowOrNull, rows, otherDrivers, help]() {
        const QString fixture = fixtureOrNull->currentData().toString();
        const QString driver = fixture.isEmpty() == true ? QString() : otherDrivers.value(fixture);
        rows->setRowVisible(glowOrNull, fixture.isEmpty() == false);
        // A checked box stays enabled, so a conflict can be cleared here.
        mCanDriveFixtureGlow = driver.isEmpty() == true || glowOrNull->isChecked() == true;
        glowOrNull->setEnabled(mCanDriveFixtureGlow);
        glowOrNull->setToolTip(driver.isEmpty() == true
                                   ? help
                                   : QStringLiteral("“%1” already drives this lamp's glow. Clear Glow follows light on "
                                                    "that light to use this one.")
                                         .arg(driver));
    };
    connect(fixtureOrNull, &QComboBox::currentIndexChanged, &inoutGroup, refresh);
    connect(glowOrNull, &QCheckBox::toggled, &inoutGroup, refresh);
    refresh();
}

void WorldWorkspace::configureAbsorbingMediumFields(QWidget& inoutGroup, QFormLayout& inoutRows, const QString& cid)
{
    // One typed number of the box: its text field and the schema definition that parses it.
    struct MediumField final
    {
        QLineEdit* FieldOrNull = nullptr;
        QJsonObject Property;
    };
    const auto findField = [this](const QString& componentId, const QString& propertyId) {
        MediumField field;
        field.FieldOrNull = qobject_cast<QLineEdit*>(Fields_.value(FieldKey(componentId, propertyId)));
        for (const QJsonValue candidate :
             Document_.Component(componentId).value(QStringLiteral("properties")).toArray())
        {
            if (candidate.toObject().value(QStringLiteral("id")).toString() == propertyId)
            {
                field.Property = candidate.toObject();
            }
        }
        return field;
    };
    const QString transform = QStringLiteral("transform");
    // Absorption R, G and B, then each box extent with the Transform scale along its axis.
    const QVector<MediumField> absorption{findField(cid, QStringLiteral("absorptionR")),
                                          findField(cid, QStringLiteral("absorptionG")),
                                          findField(cid, QStringLiteral("absorptionB"))};
    const QVector<MediumField> extents{findField(cid, QStringLiteral("width")),
                                       findField(transform, QStringLiteral("sx")),
                                       findField(cid, QStringLiteral("height")),
                                       findField(transform, QStringLiteral("sy")),
                                       findField(cid, QStringLiteral("depth")),
                                       findField(transform, QStringLiteral("sz"))};
    QLabel* readout = new QLabel(&inoutGroup);
    readout->setObjectName(QStringLiteral("worldMediumReadout"));
    readout->setTextFormat(Qt::PlainText);
    readout->setWordWrap(true);
    QLabel* note = new QLabel(QStringLiteral("Raster and render graph views do not draw the medium; select it to see "
                                             "its outline. Reference… captures it with the CPU oracle or GPU "
                                             "compute traversal."),
                              &inoutGroup);
    note->setObjectName(QStringLiteral("worldMediumNote"));
    note->setTextFormat(Qt::PlainText);
    note->setWordWrap(true);
    inoutRows.addRow(readout);
    inoutRows.addRow(note);
    const auto read = [](const MediumField& field, foundation::float64& outValue) {
        QJsonValue value;
        QString error;
        if (field.FieldOrNull == nullptr ||
            WorldDocument::ParseValue(field.Property, field.FieldOrNull->text(), value, error) == false)
        {
            return false;
        }
        outValue = value.toDouble();
        return true;
    };
    const auto refresh = [absorption, extents, readout, read]() {
        foundation::math::Vector3d coefficients{};
        foundation::float64 smallestExtent = 0;
        bool isValid = read(absorption[0], coefficients.X) == true && read(absorption[1], coefficients.Y) == true &&
                       read(absorption[2], coefficients.Z) == true;
        for (qsizetype axis = 0; isValid == true && axis + 1 < extents.size(); axis += 2)
        {
            foundation::float64 size = 0;
            foundation::float64 scale = 0;
            isValid = read(extents[axis], size) == true && read(extents[axis + 1], scale) == true;
            const foundation::float64 extent = size * scale;
            smallestExtent = axis == 0 ? extent : foundation::math::Min(smallestExtent, extent);
        }
        readout->setText(isValid == true ? DescribeAbsorbingMedium(coefficients, smallestExtent)
                                         : QStringLiteral("Enter the absorption and box sizes within their ranges to "
                                                          "see the attenuation distance."));
    };
    for (const QVector<MediumField>* fields : {&absorption, &extents})
    {
        for (const MediumField& field : *fields)
        {
            if (field.FieldOrNull != nullptr)
            {
                connect(field.FieldOrNull, &QLineEdit::textChanged, readout, refresh);
            }
        }
    }
    refresh();
}

void WorldWorkspace::coverProbeVolume(foundation::float64 spacingMetres)
{
    if (Pending_ == true || SceneBusy() == true || mSelectedEntities.size() != 1)
    {
        Changed(QStringLiteral("Apply or reset fields before changing the probe spacing."));
        return;
    }
    const QJsonObject entity = Document_.Entity(Selected_);
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    WorldGiProbeVolume volume;
    QString error;
    if (components.contains(GetGiProbeVolumeComponentId()) == false ||
        ReadWorldGiProbeVolume(components, volume, error) == false)
    {
        return;
    }
    QMessageBox confirmation(
        QMessageBox::Question,
        QStringLiteral("Reach every edge of the GI Probe Volume"),
        QStringLiteral("Set Probe spacing from %1 m to %2 m? The limit of %3 probes per axis then reaches every "
                       "edge of the volume, with fewer, farther-apart probes.")
            .arg(FormatInspectorNumber(static_cast<foundation::float64>(volume.Grid.Spacing)),
                 FormatInspectorNumber(spacingMetres))
            .arg(graphics::renderer::MAX_GI_PROBE_AXIS_COUNT),
        QMessageBox::Cancel,
        this);
    confirmation.setTextFormat(Qt::PlainText);
    QPushButton* apply = confirmation.addButton(QStringLiteral("Set spacing"), QMessageBox::AcceptRole);
    apply->setObjectName(QStringLiteral("worldConfirmProbeSpacing"));
    confirmation.setDefaultButton(QMessageBox::Cancel);
    confirmation.exec();
    if (confirmation.clickedButton() != apply || Pending_ == true || SceneBusy() == true)
    {
        return;
    }
    WriteWorldGiProbeSpacing(components, spacingMetres);
    if (Document_.Edit(Selected_, components, entity.value(QStringLiteral("name")).toString(), error) == false)
    {
        Changed(error);
        return;
    }
    Render();
    Snapshot();
    Changed(QStringLiteral("Probe spacing set to %1 m. Undo restores it. Save World keeps the edit.")
                .arg(FormatInspectorNumber(spacingMetres)));
}

void WorldWorkspace::addCoverageRows(const QString& component,
                                     const QString& property,
                                     const QJsonValue& authored,
                                     QWidget& inoutGroup,
                                     QFormLayout& inoutRows)
{
    WorldCoverage coverage;
    QString error;
    if (authored.isUndefined() == false && ParseWorldCoverage(authored, coverage, error) == false)
    {
        // Validation admits only parseable coverage; keep the inspector usable if that ever changes.
        return;
    }
    QComboBox* mode = new QComboBox(&inoutGroup);
    mode->addItem(QStringLiteral("Opaque"), QStringLiteral("opaque"));
    mode->addItem(QStringLiteral("Masked"), QStringLiteral("masked"));
    mode->setCurrentIndex(coverage.Mode == WorldCoverageMode::Masked ? 1 : 0);
    const QString key = FieldKey(component, property);
    mode->setObjectName(QStringLiteral("worldField:") + key);
    mode->setAccessibleName(QStringLiteral("Coverage"));
    mode->setToolTip(QStringLiteral("Masked objects are drawn only by the render graph's DefaultStaticMasked "
                                    "techniques, which discard uncovered fragments."));
    connect(mode, &QComboBox::currentIndexChanged, this, &WorldWorkspace::markInspectorPending);
    Fields_.insert(key, mode);
    AddInspectorRow(inoutRows, QStringLiteral("Coverage"), *mode);
    for (const WorldCoverageValue& value : coverage.Values)
    {
        QWidget* row = new QWidget(&inoutGroup);
        QHBoxLayout* layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 0, 0, 0);
        for (qsizetype index = 0; index < value.Components.size(); ++index)
        {
            const QJsonValue stored = static_cast<foundation::float64>(value.Components[index]);
            QLineEdit* field = new QLineEdit(Display(stored), row);
            const QString valueKey = GetCoverageValueFieldKey(key, value.Name, index);
            field->setObjectName(QStringLiteral("worldField:") + valueKey);
            field->setAccessibleName(QStringLiteral("%1 component %2").arg(value.Name).arg(index + 1));
            field->setToolTip(
                QStringLiteral("Per-draw value %1, which the render graph reads by name.").arg(value.Name));
            connect(field, &QLineEdit::textEdited, this, &WorldWorkspace::markInspectorPending);
            Fields_.insert(valueKey, field);
            layout->addWidget(field, 1);
        }
        AddInspectorRow(inoutRows, value.Name, *row);
    }
}

bool WorldWorkspace::readCoverageRows(const QString& component,
                                      const QString& property,
                                      QJsonObject& inoutValues,
                                      QString& outError,
                                      QWidget*& outInvalidOrNull)
{
    const QString key = FieldKey(component, property);
    QComboBox* modeOrNull = qobject_cast<QComboBox*>(Fields_.value(key));
    if (modeOrNull == nullptr)
    {
        return true;
    }
    WorldCoverage coverage;
    const QJsonValue authored = inoutValues.value(property);
    if (authored.isUndefined() == false && ParseWorldCoverage(authored, coverage, outError) == false)
    {
        return false;
    }
    const WorldCoverage stored = coverage;
    coverage.Mode = modeOrNull->currentData().toString() == QStringLiteral("masked") ? WorldCoverageMode::Masked
                                                                                     : WorldCoverageMode::Opaque;
    for (WorldCoverageValue& value : coverage.Values)
    {
        for (qsizetype index = 0; index < value.Components.size(); ++index)
        {
            QLineEdit* fieldOrNull =
                qobject_cast<QLineEdit*>(Fields_.value(GetCoverageValueFieldKey(key, value.Name, index)));
            const QJsonValue current = static_cast<foundation::float64>(value.Components[index]);
            if (fieldOrNull == nullptr || IsShownUnchanged(*fieldOrNull, current) == true)
            {
                continue;
            }
            QJsonValue parsed;
            // Coverage values admit any finite float32, as ParseWorldCoverage does.
            const foundation::float64 largest =
                static_cast<foundation::float64>(std::numeric_limits<foundation::float32>::max());
            const QJsonObject definition{{QStringLiteral("type"), QStringLiteral("number")},
                                         {QStringLiteral("label"), value.Name},
                                         {QStringLiteral("min"), -largest},
                                         {QStringLiteral("max"), largest}};
            if (WorldDocument::ParseValue(definition, fieldOrNull->text(), parsed, outError) == false)
            {
                outInvalidOrNull = fieldOrNull;
                return false;
            }
            value.Components[index] = static_cast<foundation::float32>(parsed.toDouble());
        }
    }
    // An untouched renderable without coverage stays without it; anything authored is written back.
    if (authored.isUndefined() == false || coverage != stored)
    {
        inoutValues.insert(property, EncodeWorldCoverage(coverage));
    }
    return true;
}

bool WorldWorkspace::readDraft(WorldDocument& inoutDocument,
                               QString& outError,
                               QWidget*& outInvalidOrNull,
                               bool shouldReadMaterial,
                               bool* outHasInheritedEarthObserverOrNull)
{
    const QJsonObject entity = Document_.Entity(Selected_);
    const WorldRenderable meshSlot = ReadWorldRenderable(entity);
    const bool hasImportedMesh = meshSlot.Source == WorldRenderableSource::ImportedMesh;
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    for (QJsonObject::iterator c = components.begin(); c != components.end(); ++c)
    {
        if (Document_.HasBuiltInSchema() == true && c.key() == WORLD_TRANSFORM_PARENT)
        {
            continue;
        }
        if (hasImportedMesh == true && Document_.HasBuiltInSchema() == true && c.key() == RENDERABLE_COMPONENT)
        {
            // A redundant legacy component did not contribute a draw. Keep its saved values.
            continue;
        }
        if (Document_.HasBuiltInSchema() == true && c.key() == GetGeneratedHumanComponentId())
        {
            // The Generated Human panel commits its own choices and stages no fields.
            continue;
        }
        QJsonObject values = c.value().toObject();
        // A light's fields show the World's shared Earth observer; compare against those values.
        const QJsonObject shownValues = Document_.HasBuiltInSchema() == true && c.key() == QStringLiteral("light")
                                            ? MakeWorldLightValues(values, Document_.Draft())
                                            : values;
        for (const auto definition : Document_.Component(c.key()).value(QStringLiteral("properties")).toArray())
        {
            const auto p = definition.toObject();
            const auto pid = p.value(QStringLiteral("id")).toString();
            if (p.value(QStringLiteral("type")) == QJsonValue(WORLD_NUMBER_LIST_TYPE) ||
                (HasScreenConstruction(Document_, c.key(), values) == true && IsDirectMaskField(pid) == true))
            {
                continue;
            }
            if (p.value(QStringLiteral("type")).toString() == GetWorldCoveragePropertyType())
            {
                if (readCoverageRows(c.key(), pid, values, outError, outInvalidOrNull) == false)
                {
                    return false;
                }
                continue;
            }
            QWidget* fieldOrNull = Fields_.value(FieldKey(c.key(), pid));
            if (fieldOrNull != nullptr && fieldOrNull->isHidden() == true && Document_.HasBuiltInSchema() == true &&
                c.key() == QStringLiteral("light") && IsWorldCelestialProperty(pid) == true)
            {
                // A hidden driver's draft may be incomplete. Keep its last accepted settings.
                continue;
            }
            const QJsonValue authored = shownValues.value(pid);
            // A legacy probe volume's effective layout is counts, even though new volumes default to volume.
            const bool isLegacyProbeLayout = authored.isUndefined() == true && Document_.HasBuiltInSchema() == true &&
                                             c.key() == GetGiProbeVolumeComponentId() && pid == GetGiProbeLayoutKey();
            const QJsonValue defaultValue = isLegacyProbeLayout == true
                                                ? QJsonValue(GetGiProbeLayoutWord(GiProbeLayout::Counts))
                                                : p.value(QStringLiteral("default"));
            const QJsonValue current = authored.isUndefined() == true ? defaultValue : authored;
            QJsonValue candidate;
            if (QCheckBox* checkOrNull = qobject_cast<QCheckBox*>(fieldOrNull); checkOrNull != nullptr)
            {
                candidate = checkOrNull->isChecked();
            }
            else if (QComboBox* choiceOrNull = qobject_cast<QComboBox*>(fieldOrNull); choiceOrNull != nullptr)
            {
                candidate = choiceOrNull->currentData().toString();
            }
            else if (WorldEarthTimeField* timeOrNull = qobject_cast<WorldEarthTimeField*>(fieldOrNull);
                     timeOrNull != nullptr)
            {
                candidate = timeOrNull->GetDaysSinceEpoch();
            }
            else if (QLineEdit* textOrNull = qobject_cast<QLineEdit*>(fieldOrNull); textOrNull != nullptr)
            {
                // Preserve unchanged JSON numbers exactly rather than round them
                // through the float32 text converter during an unrelated edit.
                if (IsShownUnchanged(*textOrNull, current) == true)
                {
                    candidate = current;
                }
                else if (WorldDocument::ParseValue(p, textOrNull->text(), candidate, outError) == false)
                {
                    outInvalidOrNull = textOrNull;
                    return false;
                }
            }
            else
            {
                outError = QStringLiteral("Inspector no longer matches the selected entity.");
                return false;
            }
            // Leave absent optional fields absent until the user authors a non-default value.
            if (authored.isUndefined() == false || candidate != current)
            {
                values.insert(pid, candidate);
            }
        }
        if (Document_.HasBuiltInSchema() == true && c.key() == QStringLiteral("light") &&
            IsWorldEarthLight(values) == false)
        {
            // Only an Earth light writes the shared observer; other lights keep their own stored values.
            const QJsonObject stored = c.value().toObject();
            for (const QLatin1StringView property : WORLD_EARTH_OBSERVER_PROPERTIES)
            {
                if (IsWorldCustomOrbitLight(values) == true && property != WORLD_CELESTIAL_TIME)
                {
                    continue;
                }
                const QJsonValue value = stored.value(property);
                if (value.isUndefined() == true)
                {
                    values.remove(property);
                }
                else
                {
                    values.insert(property, value);
                }
            }
        }
        if (mLightFlickerEditorOrNull != nullptr && c.key() == QStringLiteral("light"))
        {
            const QJsonValue flicker = mLightFlickerEditorOrNull->Encode();
            if (flicker.isUndefined() == false)
            {
                values.insert(WORLD_LIGHT_FLICKER, flicker);
            }
        }
        if (IsBuiltInWorld(Document_) == true && c.key() == RENDERABLE_COMPONENT &&
            readCoverageRows(c.key(), GetWorldCoverageKey(), values, outError, outInvalidOrNull) == false)
        {
            return false;
        }
        c.value() = values;
    }
    if (Document_.HasBuiltInSchema() == true && components.contains(GetGiProbeVolumeComponentId()) == true)
    {
        // A layout change keeps the probes where they are: the other representation is written from the current one.
        SynchronizeWorldGiProbeLayout(Document_.Entity(Selected_).value(QStringLiteral("components")).toObject(),
                                      components);
    }
    QJsonObject scene = hasImportedMesh == true ? meshSlot.Properties : QJsonObject{};
    if (scene.isEmpty() == false && Document_.Schema().contains(QStringLiteral("scene_transform")) == false)
    {
        for (const auto& key : {QStringLiteral("position"), QStringLiteral("rotation"), QStringLiteral("scale")})
        {
            auto values = scene.value(key).toArray();
            for (foundation::int32 axis = 0; axis < 3; ++axis)
            {
                auto* field =
                    qobject_cast<QLineEdit*>(Fields_.value(QStringLiteral("scene/") + key + QString::number(axis)));
                if (field == nullptr)
                {
                    outError = QStringLiteral("Scene inspector is stale.");
                    return false;
                }
                if (IsShownUnchanged(*field, values[axis]) == true)
                {
                    continue;
                }
                const QJsonObject property{
                    {QStringLiteral("type"), QStringLiteral("number")},
                    {QStringLiteral("label"), key},
                    {QStringLiteral("min"),
                     key == QStringLiteral("scale")      ? SCENE_SCALE_MINIMUM
                     : key == QStringLiteral("rotation") ? -SCENE_ROTATION_LIMIT
                                                         : -SCENE_POSITION_LIMIT},
                    {QStringLiteral("max"),
                     key == QStringLiteral("rotation") ? SCENE_ROTATION_LIMIT : SCENE_POSITION_LIMIT}};
                QJsonValue value;
                if (WorldDocument::ParseValue(property, field->text(), value, outError) == false)
                {
                    outInvalidOrNull = field;
                    return false;
                }
                values[axis] = value;
            }
            scene.insert(key, values);
        }
    }
    if (shouldReadMaterial == true)
    {
        QLineEdit* repeatOrNull = qobject_cast<QLineEdit*>(Fields_.value(QStringLiteral("scene/cliff_repeat_metres")));
        if (repeatOrNull != nullptr && repeatOrNull->text() != repeatOrNull->property("initialRepeat").toString())
        {
            bool isNumber = false;
            const foundation::float64 width = repeatOrNull->text().toDouble(&isNumber);
            if (isNumber == false || foundation::math::IsFinite(width) == false || width < 0)
            {
                outError = QStringLiteral("Enter a positive cliff repeat in metres or zero for mesh UVs.");
                outInvalidOrNull = repeatOrNull;
                return false;
            }
            if (width == 0)
            {
                scene.remove(QStringLiteral("cliff_repeat_metres"));
            }
            else
            {
                scene.insert(QStringLiteral("cliff_repeat_metres"), width);
            }
        }
        const QComboBox* emissionModeOrNull =
            qobject_cast<QComboBox*>(Fields_.value(QStringLiteral("scene/emission_mode")));
        if (emissionModeOrNull != nullptr)
        {
            const QString mode = emissionModeOrNull->currentData().toString();
            if (mode.isEmpty() == true)
            {
                scene.remove(QStringLiteral("emission_mode"));
            }
            else
            {
                scene.insert(QStringLiteral("emission_mode"), mode);
            }
        }
    }
    if (shouldReadMaterial == true && (readCoatingFields(scene, outError, outInvalidOrNull) == false ||
                                       readProjectBrdfRoughness(scene, outError, outInvalidOrNull) == false ||
                                       readHairCardFields(scene, outError, outInvalidOrNull) == false ||
                                       readSkinFields(scene, outError, outInvalidOrNull) == false ||
                                       readEyeFields(scene, outError, outInvalidOrNull) == false))
    {
        return false;
    }
    if (Document_.HasBuiltInSchema() == true && components.contains(QStringLiteral("light")) == true)
    {
        const QJsonObject previousLight = Document_.Entity(Selected_)
                                              .value(QStringLiteral("components"))
                                              .toObject()
                                              .value(QStringLiteral("light"))
                                              .toObject();
        const QJsonObject light = components.value(QStringLiteral("light")).toObject();
        const QString oldFixture = previousLight.value(WORLD_LIGHT_FIXTURE_MESH).toString();
        const QString newFixture = light.value(WORLD_LIGHT_FIXTURE_MESH).toString();
        if (oldFixture != newFixture)
        {
            QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
            if (RebaseWorldLightTransform(Scene_->PreviewScene(),
                                          oldFixture,
                                          newFixture,
                                          light.value(QStringLiteral("kind")) == QJsonValue(QStringLiteral("spot")),
                                          transform,
                                          outError) == false)
            {
                outInvalidOrNull = Fields_.value(FieldKey(QStringLiteral("light"), QString(WORLD_LIGHT_FIXTURE_MESH)));
                return false;
            }
            components.insert(QStringLiteral("transform"), transform);
        }
    }
    if (inoutDocument
            .Edit(Selected_, components, Name_->text(), outError, scene.isEmpty() == true ? nullptr : &scene) == false)
    {
        return false;
    }
    if (outHasInheritedEarthObserverOrNull != nullptr)
    {
        const QJsonObject proposed = components.value(QStringLiteral("light")).toObject();
        const QJsonObject accepted = MakeWorldLightValues(inoutDocument.Entity(Selected_)
                                                              .value(QStringLiteral("components"))
                                                              .toObject()
                                                              .value(QStringLiteral("light"))
                                                              .toObject(),
                                                          inoutDocument.Draft());
        // Only an Earth light shows the shared observer; refresh it when the World kept different values.
        *outHasInheritedEarthObserverOrNull =
            IsWorldEarthLight(proposed) == true && AreWorldEarthObserversEqual(proposed, accepted) == false;
    }
    return true;
}
void WorldWorkspace::PreviewDraft()
{
    if (Document_.Loaded() == false || isTerrainAuthoringOpen() == true)
    {
        return;
    }
    const QJsonObject entity = Document_.Entity(Selected_);
    if (IsBuiltInWorld(Document_) == true &&
        IsStandaloneWorldGiProbeVolume(entity, entity.value(QStringLiteral("components")).toObject()) == true)
    {
        // Probe inspector edits affect the viewport when applied, through the same path as the gizmo.
        return;
    }
    if (isSceneWorkerActive() == true)
    {
        DraftTimer_.start();
        return;
    }
    auto draft = Document_;
    QString error;
    QWidget* invalid = nullptr;
    if (Pending_ && readDraft(draft, error, invalid, false) == false)
    {
        return;
    }
    // Variables follow the World that the next render draws.
    mDrawnDraft = Pending_ == true ? draft.Draft() : QJsonObject();
    Q_EMIT DrawnDraftChanged();
    if (draft.SceneLevel().isEmpty())
    {
        Render_->PreviewDraft(draft);
    }
    else
    {
        DraftPreview_ = true;
        SceneGeneration_ = DocumentGeneration_;
        Scene_->SetWorldSnapshot(draft);
        if (Scene_->Assemble(draft.SceneLevel()) == false)
        {
            DraftPreview_ = false;
        }
    }
}
QWidget* WorldWorkspace::TakeWorldLists(QWidget* newParent)
{
    LUDUS_REQUIRE(newParent != nullptr && mHierarchySectionsOrNull != nullptr &&
                  mWorldLists->parentWidget() == mHierarchySectionsOrNull);
    mWorldLists->setParent(newParent);
    // The hierarchy column now holds the entity list alone, so the section divider has nothing left to divide.
    mHierarchySectionsOrNull->setHandleWidth(0);
    return mWorldLists;
}
QWidget* WorldWorkspace::TakePropertiesPanel(QWidget* newParent)
{
    LUDUS_REQUIRE(newParent != nullptr && mPropertiesPanel->parentWidget() == Split_);
    mPropertiesPanel->setParent(newParent);
    return mPropertiesPanel;
}
void WorldWorkspace::SetViewportFocused(bool isFocused)
{
    Render_->GetViewport().SetViewportFocused(isFocused);
    Scene_->GetViewport().SetViewportFocused(isFocused);
}
void WorldWorkspace::SetChromeVisible(bool isVisible)
{
    if (isVisible == mIsChromeVisible)
    {
        return;
    }
    mIsChromeVisible = isVisible;
    if (isVisible == false)
    {
        mSplitterStateBeforeChromeHidden = Split_->saveState();
    }
    mHeader->setVisible(isVisible);
    mHierarchy->setVisible(isVisible);
    // A Properties tool window owns the inspector once taken; only an embedded one is chrome.
    if (mPropertiesPanel->parentWidget() == Split_)
    {
        mPropertiesPanel->setVisible(isVisible);
    }
    if (isVisible == true)
    {
        (void)Split_->restoreState(mSplitterStateBeforeChromeHidden);
        mSplitterStateBeforeChromeHidden.clear();
    }
}
QJsonObject WorldWorkspace::Session() const
{
    // Sessions saved while the viewport is focused record the arrangement it returns to.
    const QByteArray splitter = mIsChromeVisible == true ? Split_->saveState() : mSplitterStateBeforeChromeHidden;
    return {{QStringLiteral("world"), Path_.isEmpty() ? QString() : QDir(Root_).relativeFilePath(Path_)},
            {QStringLiteral("selection"), Selected_},
            {QStringLiteral("selections"), QJsonArray::fromStringList(mSelectedEntities)},
            {QStringLiteral("splitter"), QString::fromLatin1(splitter.toBase64())},
            {QStringLiteral("boundCamera"), Render_->Preview().Navigation()},
            {QStringLiteral("sceneCamera"), Scene_->Navigation()},
            {QStringLiteral("map"), getMapSession()}};
}
void WorldWorkspace::RestoreSession(const QJsonObject& state)
{
    const auto path = state.value(QStringLiteral("world")).toString();
    if (path.isEmpty() == false && QDir::isRelativePath(path))
    {
        const auto absolute = QDir(Root_).filePath(path);
        if (Inside(absolute, true))
        {
            (void)Open(absolute);
        }
    }
    Render_->Preview().RestoreNavigation(state.value(QStringLiteral("boundCamera")).toObject());
    Scene_->RestoreNavigation(state.value(QStringLiteral("sceneCamera")).toObject());
    Q_EMIT SessionNavigationRestored();
    const auto encoded = state.value(QStringLiteral("splitter")).toString().toLatin1();
    const auto bytes = QByteArray::fromBase64(encoded);
    if (bytes.size() <= 4096 && bytes.toBase64() == encoded)
    {
        if (Split_->restoreState(bytes) == true && mIsChromeVisible == false)
        {
            mSplitterStateBeforeChromeHidden = bytes;
        }
    }
    const QString selected = state.value(QStringLiteral("selection")).toString();
    mSelectedEntities.clear();
    for (const QJsonValue value : state.value(QStringLiteral("selections")).toArray())
    {
        const QString id = value.toString();
        if (Document_.Entity(id).isEmpty() == false && mSelectedEntities.contains(id) == false)
        {
            mSelectedEntities.append(id);
        }
    }
    if (mSelectedEntities.isEmpty() == true && Document_.Entity(selected).isEmpty() == false)
    {
        mSelectedEntities.append(selected);
    }
    Selected_ = mSelectedEntities.contains(selected) == true ? selected : mSelectedEntities.value(0);
    Render();
    Changed();
    restoreMapSession(state.value(QStringLiteral("map")).toObject());
}
bool WorldWorkspace::SelectEntity(const QString& id)
{
    return SelectEntities({id});
}
bool WorldWorkspace::SelectEntities(const QStringList& ids)
{
    QStringList existing;
    for (const QString& id : ids)
    {
        if (Document_.Entity(id).isEmpty() == false && existing.contains(id) == false)
        {
            existing.append(id);
        }
    }
    if (existing.isEmpty() == true)
    {
        return false;
    }
    for (const QString& id : existing)
    {
        mEntitySearch->RevealEntity(id);
    }
    mSelectedEntities = existing;
    Selected_ = existing.first();
    Render();
    QTreeWidgetItem* currentOrNull = mEntities->currentItem();
    if (currentOrNull != nullptr)
    {
        mEntities->scrollToItem(currentOrNull);
    }
    Changed();
    return true;
}
QString WorldWorkspace::RevealPowerMaterial(const QString& entityId)
{
    if (Pending_ == true || SceneBusy() == true)
    {
        return QStringLiteral(
            "Apply or reset the pending World edits and wait for preparation, then open the material.");
    }
    if (SelectEntity(entityId) == false)
    {
        return QStringLiteral("This renderable is generated or has been removed. Open the World and check its source.");
    }
    InspectorSection* materialOrNull = mPropertiesPanel->findChild<InspectorSection*>(QStringLiteral("worldMaterial"));
    if (materialOrNull == nullptr)
    {
        return QStringLiteral("This entity has no material slot. Open its World components or edit the source asset.");
    }
    Q_EMIT MaterialPropertiesRequested();
    materialOrNull->SetCollapsed(false);
    QScrollArea* scroll = mPropertiesPanel->findChild<QScrollArea*>(QStringLiteral("worldInspectorScroll"));
    LUDUS_REQUIRE(scroll != nullptr);
    scroll->ensureWidgetVisible(materialOrNull);
    window()->raise();
    window()->activateWindow();
    return {};
}

void WorldWorkspace::requestApply()
{
    if (DraftPreview_ == true && Pending_ == true && SceneBusy() == true)
    {
        mIsApplyQueued = true;
        Changed(QStringLiteral("Applying when the preview of these fields finishes…"));
        return;
    }
    static_cast<void>(Apply());
}
bool WorldWorkspace::Apply()
{
    if (SceneBusy())
    {
        return false;
    }
    if (Pending_ == false)
    {
        return Document_.Loaded();
    }
    if (mPropertyEditorOrNull != nullptr && mPropertyEditorOrNull->HasDraft() == true)
    {
        if (mPropertyEditorOrNull->Apply() == false)
        {
            Changed(mPropertyEditorOrNull->GetError());
            return false;
        }
        DraftTimer_.stop();
        Pending_ = false;
#if defined(Q_OS_WASM)
        TraceAcceptedWorldEdit();
#endif
        Render();
        Snapshot();
        Changed(QStringLiteral("Changes applied. Save World writes them to the project."));
        return true;
    }
    WorldDocument candidate = Document_;
    QString error;
    QWidget* invalid = nullptr;
    bool hasInheritedEarthObserver = false;
    if (readDraft(candidate, error, invalid, true, &hasInheritedEarthObserver) == false)
    {
        if (invalid != nullptr)
        {
            invalid->setFocus();
        }
        showHairCardError(invalid, error);
        showSkinError(invalid, error);
        showEyeError(invalid, error);
        Changed(error);
        return false;
    }
    showHairCardError(nullptr, {});
    showSkinError(nullptr, {});
    showEyeError(nullptr, {});
    const QJsonObject previousComponents = Document_.Entity(Selected_).value(QStringLiteral("components")).toObject();
    const QJsonObject appliedComponents = candidate.Entity(Selected_).value(QStringLiteral("components")).toObject();
    const QString probeComponent = GetGiProbeVolumeComponentId();
    const bool isProbeLayoutChanged =
        Document_.HasBuiltInSchema() == true && appliedComponents.contains(probeComponent) == true &&
        ReadWorldGiProbeLayout(previousComponents) != ReadWorldGiProbeLayout(appliedComponents);
    DraftTimer_.stop();
    Document_ = candidate;
    Pending_ = false;
#if defined(Q_OS_WASM)
    TraceAcceptedWorldEdit();
#endif
    const bool hasFixtureChanged =
        Document_.HasBuiltInSchema() == true &&
        previousComponents.value(QStringLiteral("light")).toObject().value(WORLD_LIGHT_FIXTURE_MESH) !=
            appliedComponents.value(QStringLiteral("light")).toObject().value(WORLD_LIGHT_FIXTURE_MESH);
    if (isProbeLayoutChanged == true || hasInheritedEarthObserver == true || hasFixtureChanged == true)
    {
        // These edits derive new values that the inspector needs to show.
        RenderInspector();
    }
    // Update labels in place so Save preserves the focused field's text buffer.
    mEntitySearch->UpdateLabels(Document_);
    renderLights();
    // An applied scatter recipe or entity edit changes the open room, so the Scatter tab stages from the draft.
    renderScatter();
    for (auto* field : Fields_)
    {
        auto* choice = qobject_cast<QComboBox*>(field);
        if (choice == nullptr || field->property("worldType").toString() != QStringLiteral("entity"))
        {
            continue;
        }
        for (foundation::int32 i = 1; i < choice->count(); ++i)
        {
            const auto id = choice->itemData(i).toString();
            choice->setItemText(i,
                                Document_.Entity(id).value(QStringLiteral("name")).toString() + QStringLiteral(" — ") +
                                    id);
        }
    }
    Snapshot();
    Changed(QStringLiteral("Changes applied. Save World writes them to the project."));
    return true;
}
bool WorldWorkspace::Save()
{
    if (Document_.Loaded() == false || Apply() == false)
    {
        return false;
    }
    if (HasWorldDemoSchema(Document_) == true)
    {
        const WorldDemoSupport* supportOrNull = GetWorldDemoSupportOrNull();
        QString error = DescribeWorldDemoUnavailable();
        if (supportOrNull == nullptr || supportOrNull->CheckWorld(Document_, error) == false)
        {
            Changed(error);
            return false;
        }
    }
    if (mVoxelPanelOrNull->IsDirty() == true && hasCurrentVoxelAsset() == false)
    {
        const QString error = QStringLiteral("The edited grid no longer belongs to this entity. Undo the World change "
                                             "or close the voxel editor to resolve the draft before saving.");
        mVoxelPanelOrNull->ShowError(error);
        Changed(error);
        return false;
    }
    if (settleOwnInterruptedSave() == false)
    {
        return false;
    }
    // A removed grid cannot pass scene validation, so offer the copy before it. A copy is a World edit, which waits
    // for a scene that is still being prepared.
    if (SceneBusy() == false && resolveGridConflict() == GridConflict::Unresolved)
    {
        return false;
    }
    const auto level = Document_.SceneLevel();
    const bool validated = SaveValidated_;
    SaveValidated_ = false;
    if (level.isEmpty() == false && validated == false)
    {
        if (isSceneWorkerActive() == false)
        {
            SceneGeneration_ = DocumentGeneration_;
            Scene_->SetWorldSnapshot(Document_);
            (void)Scene_->VerifyAssets(level);
        }
        // A background placement cook finishes first; placementValidationFinished then saves.
        if (isSceneWorkerActive() == false)
        {
            Changed(QStringLiteral("Scene validation could not start; World edits remain open."));
            return false;
        }
        SavePending_ = true;
        Changed(QStringLiteral("Saving World after scene asset validation finishes…"));
        return true;
    }
    const GridConflict conflict = resolveGridConflict();
    if (conflict != GridConflict::None)
    {
        // A copy leaves the panel clean and changes the World, which is validated again before it is written.
        return conflict == GridConflict::Copied && Save() == true;
    }
    QByteArray schema;
    WorldDocument definition;
    QString schemaError;
    if (loadProjectSchema(definition, schema, schemaError, HasWorldDemoSchema(Document_)) == false ||
        schema != SchemaDisk_ || definition.GetProjectTags() != Document_.GetProjectTags())
    {
        Changed(QStringLiteral("The project schema changed. Save was refused; keep this world open and reconcile the "
                               "schema before retrying."));
        return false;
    }
    bool canRetryBrowserSave = false;
#if defined(Q_OS_WASM)
    canRetryBrowserSave = mUnpublishedBrowserSave.isEmpty() == false && IsBrowserFolderWritable(Path_) == true;
#endif
    if (Inside(Path_, Unsaved_ == false || canRetryBrowserSave == true) == false ||
        QFileInfo(Path_ + QStringLiteral(".ludus-editor-lock")).isSymLink())
    {
        Changed(QStringLiteral("The world location changed or already exists. Save was refused."));
        return false;
    }
    QLockFile lock(Path_ + QStringLiteral(".ludus-editor-lock"));
    QByteArray current;
    const bool hasLock = lock.tryLock(0);
    const bool hasCurrent = hasLock == true && (Unsaved_ == false || canRetryBrowserSave == true) &&
                            Read(Path_, current, WorldDocument::MAX_BYTES) == true;
#if defined(Q_OS_WASM)
    const bool isPendingBrowserCopy =
        canRetryBrowserSave == true && hasCurrent == true && current == mUnpublishedBrowserSave;
#endif
    if (hasLock == false)
    {
        Changed(QStringLiteral("The World is locked. Close the other writer and retry Save."));
        return false;
    }
    const QByteArray bytes = Document_.Encode();
    const bool hasDestination = QFileInfo::exists(Path_) == true || QFileInfo(Path_).isSymLink() == true;
    const DestinationState destination =
        hasCurrent == true ? DestinationState::Readable
                           : (hasDestination == true ? DestinationState::Unreadable : DestinationState::Missing);
    const QByteArray* expectedOrNull = Unsaved_ == true ? nullptr : &Disk_;
    // The grid the open World edits is saved with it, or neither is.
    const bool shouldSaveGrid = mVoxelPanelOrNull->IsDirty() == true;
    QByteArray grid;
    QString gridError;
    if (shouldSaveGrid == true && mVoxelPanelOrNull->GetSession().CookWorkingGrid(grid, gridError) == false)
    {
        mVoxelPanelOrNull->ShowError(gridError);
        Changed(gridError);
        return false;
    }
    WorldGridSaveResult gridResult;
#if defined(Q_OS_WASM)
    if (isPendingBrowserCopy == true)
    {
        expectedOrNull = &mUnpublishedBrowserSave;
    }
#endif
    const DocumentSaveStatus status = PublishDocumentSave(expectedOrNull, destination, current, [&]() {
        if (shouldSaveGrid == true)
        {
            const VoxelEditSession& session = mVoxelPanelOrNull->GetSession();
            gridResult = SaveWorldAndGrid(
                {
                    .WorldPath = Path_,
                    .PreviousWorld = current,
                    .World = bytes,
                    .GridPath = session.GetAbsolutePath(),
                    .GridRelativePath = session.GetProjectRelativePath(),
                    .PreviousGridDigest = session.GetSavedDigest(),
                    .Grid = grid,
                },
                *mSaveWriter);
            return gridResult.Status == WorldGridSaveStatus::Saved;
        }
#if defined(Q_OS_WASM)
        if (isPendingBrowserCopy == true && current == bytes)
        {
            return FlushBrowserFolderWrites(Path_);
        }
#endif
        return Replace(Path_, bytes);
    });
    if (status != DocumentSaveStatus::Saved && status != DocumentSaveStatus::WriteFailed)
    {
        lock.unlock();
        if (status == DocumentSaveStatus::Changed)
        {
            const QString description = DescribeWorldParentConflict(Document_, current);
            if (description.isEmpty() == false)
            {
                inspectParentConflict(description);
                return false;
            }
        }
        Changed(QStringLiteral("The World on disk differs from the saved revision or cannot be read. "
                               "Keep your edits open and inspect the file before retrying Save."));
        return false;
    }
    if (status == DocumentSaveStatus::WriteFailed && shouldSaveGrid == true)
    {
        mHasInterruptedSave = gridResult.Status == WorldGridSaveStatus::Interrupted;
        const QString message =
            DescribeWorldAndGridSaveFailure(mVoxelPanelOrNull->GetSession().GetProjectRelativePath(), gridResult);
        mVoxelPanelOrNull->ShowError(message);
        Changed(message);
        return false;
    }
    if (status == DocumentSaveStatus::WriteFailed)
    {
#if defined(Q_OS_WASM)
        QByteArray session;
        if (IsBrowserFolderWritable(Path_) == true && Read(Path_, session, WorldDocument::MAX_BYTES) == true &&
            session == bytes)
        {
            mUnpublishedBrowserSave = bytes;
        }
#endif
        Changed(QStringLiteral("Could not atomically save the world. Your edits remain open. Check write access "
                               "and available space, then save again."));
        return false;
    }
    if (Unsaved_ == true)
    {
        Q_EMIT RenderTargetChanged(Path_);
    }
    Disk_ = bytes;
#if defined(Q_OS_WASM)
    mUnpublishedBrowserSave.clear();
#endif
    if (shouldSaveGrid == true)
    {
        mVoxelPanelOrNull->AcknowledgeSave(grid);
    }
    Unsaved_ = false;
    Document_.AcknowledgeSave();
    RecoveryFailed_ = false;
    (void)QFile::remove(Path_ + QStringLiteral(".ludus-recovery"));
    RenderPreview& preview = GetRenderPreview();
    preview.SetSurfaceBakeWorldPath(Path_);
    if (preview.SaveSurfaceBake() == false)
    {
        Changed(QStringLiteral("World saved. Baked lighting could not be saved beside the World. Check the folder's "
                               "permissions and available space, then save again."));
        return true;
    }
    Changed(SceneError_.isEmpty() ? QStringLiteral("World saved.")
                                  : QStringLiteral("World saved. Previous viewport retained: ") + SceneError_);
    return true;
}
void WorldWorkspace::inspectParentConflict(const QString& description)
{
    const QString path = Path_;
    const foundation::uint64 generation = DocumentGeneration_;
    const foundation::uint64 revision = Document_.GetHistory().Revision();
    QMessageBox inspection(QMessageBox::Warning,
                           QStringLiteral("World parent changes"),
                           description,
                           QMessageBox::Cancel,
                           this);
    inspection.setTextFormat(Qt::PlainText);
    inspection.setInformativeText(
        QStringLiteral("Cancel keeps your draft and undo history. Reload validates the current "
                       "World on disk before replacing your draft. Reapply a compatible parent edit after reloading."));
    QPushButton* reload = inspection.addButton(QStringLiteral("Reload"), QMessageBox::AcceptRole);
    inspection.setDefaultButton(QMessageBox::Cancel);
    inspection.exec();
    if (inspection.clickedButton() == reload && Path_ == path && DocumentGeneration_ == generation &&
        Document_.GetHistory().Revision() == revision)
    {
        static_cast<void>(openWorld(path, true));
    }
}
QByteArray WorldWorkspace::RecoveryHeader() const
{
    return QByteArrayLiteral("LUDUS-WORLD-RECOVERY-1\n") +
           QCryptographicHash::hash(SchemaDisk_ + '\n' + Disk_, QCryptographicHash::Sha256).toHex() + '\n';
}
void WorldWorkspace::Snapshot()
{
    checkTerrainBase();
    RefreshScene();
    Render_->WorldChanged();
    RecoveryFailed_ = Document_.Dirty() && Unsaved_ == false;
    if (Unsaved_ == false && Document_.Dirty() == false && Inside(Path_, true))
    {
        QByteArray old;
        if (Read(Path_ + QStringLiteral(".ludus-recovery"),
                 old,
                 WorldDocument::MAX_BYTES + MAX_RECOVERY_HEADER_BYTES) &&
            old.startsWith(RecoveryHeader()))
        {
            (void)QFile::remove(Path_ + QStringLiteral(".ludus-recovery"));
        }
    }
    if (Unsaved_ || Document_.Dirty() == false || Inside(Path_, true) == false)
    {
        return;
    }
    const auto recovery = Path_ + QStringLiteral(".ludus-recovery");
    const auto lockPath = Path_ + QStringLiteral(".ludus-editor-lock");
    if (QFileInfo(lockPath).isSymLink())
    {
        return;
    }
    QLockFile lock(lockPath);
    QByteArray disk;
    if (lock.tryLock(0) == false || Read(Path_, disk, WorldDocument::MAX_BYTES) == false || disk != Disk_)
    {
        return;
    }
    const auto bytes = Document_.Encode();
    RecoveryFailed_ = Replace(recovery,
                              RecoveryHeader() + QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex() +
                                  '\n' + bytes) == false;
}
bool WorldWorkspace::Recover()
{
    QByteArray envelope, current, schema;
    const auto header = RecoveryHeader();
    WorldDocument definition;
    QString schemaError;
    if (isSceneWorkerActive() || Dirty() || Unsaved_ || Inside(Path_, true) == false ||
        Read(Path_, current, WorldDocument::MAX_BYTES) == false || current != Disk_ ||
        loadProjectSchema(definition, schema, schemaError, HasWorldDemoSchema(Document_)) == false ||
        schema != SchemaDisk_ || definition.GetProjectTags() != Document_.GetProjectTags() ||
        Read(Path_ + QStringLiteral(".ludus-recovery"),
             envelope,
             WorldDocument::MAX_BYTES + MAX_RECOVERY_HEADER_BYTES) == false ||
        envelope.startsWith(header) == false)
    {
        Changed(QStringLiteral("Recovery is missing or belongs to a different saved World or schema. Reopen the "
                               "matching saved World and schema, or continue from the current saved revision."));
        return false;
    }
    const auto bytes = envelope.mid(header.size() + 65);
    if (envelope.mid(header.size(), 65) != QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex() + '\n')
    {
        Changed(QStringLiteral("The recovery snapshot is damaged. Restore a backup or continue from the saved World."));
        return false;
    }
    WorldDocument candidate;
    QString error;
    if (candidate.LoadSchema(SchemaDisk_, error, Root_) == false || candidate.Load(bytes, error) == false)
    {
        Changed(error);
        return false;
    }
    // Recovery is one undoable edit against the saved document.
    if (Document_.Restore(candidate.Draft(), error, "Restore Recovered World") == false)
    {
        Changed(error);
        return false;
    }
    Pending_ = false;
    Selected_.clear();
    mSelectedEntities.clear();
    Render();
    checkTerrainBase();
    RefreshScene();
    Render_->WorldChanged();
    Changed(QStringLiteral("Recovery restored for review. Save World to publish it."));
    return true;
}
WorldWorkspace::WorldCloseDecision WorldWorkspace::requestCloseDecision()
{
    if (mSequenceTimelineOrNull != nullptr && mSequenceTimelineOrNull->ConfirmDiscard() == false)
    {
        return WorldCloseDecision::Cancel;
    }
    WorldMaterialDocument* materialOrNull = mMaterialDocumentOrNull.data();
    if (materialOrNull != nullptr && materialOrNull->isVisible() == true && materialOrNull->HasUnappliedEdits() == true)
    {
        materialOrNull->ShowError(QStringLiteral("Apply or reset these fields before closing or changing the World."));
        materialOrNull->raise();
        materialOrNull->activateWindow();
        return WorldCloseDecision::Cancel;
    }
    if (SceneBusy() == true)
    {
        Changed(QStringLiteral("Wait for the scene operation to finish before closing or changing documents."));
        return WorldCloseDecision::Cancel;
    }
    if (Dirty() == false)
    {
        return WorldCloseDecision::Proceed;
    }
    QString message = QStringLiteral("Save changes to %1? Unapplied fields must pass validation before saving.")
                          .arg(QFileInfo(Path_).fileName());
    if (mVoxelPanelOrNull->IsDirty() == true)
    {
        message += QStringLiteral("\nDiscard also drops the unsaved cells in %1.")
                       .arg(mVoxelPanelOrNull->GetSession().GetProjectRelativePath());
    }
    const QMessageBox::StandardButton answer =
        QMessageBox::warning(this,
                             QStringLiteral("Unsaved World"),
                             message,
                             QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
                             QMessageBox::Cancel);
    if (answer == QMessageBox::Save)
    {
        const bool hasRequestedSave = Save();
        return hasRequestedSave == true && isSceneWorkerActive() == false && SavePending_ == false && Dirty() == false
                   ? WorldCloseDecision::Proceed
                   : WorldCloseDecision::Cancel;
    }
    return answer == QMessageBox::Discard ? WorldCloseDecision::Discard : WorldCloseDecision::Cancel;
}
void WorldWorkspace::removeDiscardedRecovery()
{
    if (mHasInterruptedSave == true)
    {
        // The discarded edits are partly on disk. When that cannot be undone, reopening the World asks again.
        static_cast<void>(settleOwnInterruptedSave());
    }
    // Discard only author-owned recovery for the same baseline.
    QByteArray envelope;
    if (Read(Path_ + QStringLiteral(".ludus-recovery"),
             envelope,
             WorldDocument::MAX_BYTES + MAX_RECOVERY_HEADER_BYTES) == true &&
        envelope.startsWith(RecoveryHeader()) == true)
    {
        (void)QFile::remove(Path_ + QStringLiteral(".ludus-recovery"));
    }
}
bool WorldWorkspace::ConfirmDiscard()
{
    const WorldCloseDecision decision = requestCloseDecision();
    if (decision == WorldCloseDecision::Discard)
    {
        Pending_ = false;
        mVoxelPanelOrNull->Reset();
        Document_.Discard();
        checkTerrainBase();
        RefreshScene();
        Render_->WorldChanged();
        removeDiscardedRecovery();
        Render();
        Changed(QStringLiteral("Changes discarded."));
    }
    return decision != WorldCloseDecision::Cancel;
}
void WorldWorkspace::UseProjectGraph(RendererWorkspace& inoutWorkspace)
{
    RendererWorkspace* workspace = &inoutWorkspace;
    const auto enterScripts = [this, workspace](const QString& path) {
        const QString relative = path.isEmpty() == true ? QString() : QDir(Root_).relativeFilePath(path);
        workspace->EnterScriptTarget({ .Kind = GraphBindingTarget::World, .Path = relative });
    };
    connect(this, &WorldWorkspace::RenderTargetChanged, workspace, enterScripts);
    enterScripts(Path_);
    connectRenderVariables(inoutWorkspace);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mSequenceTimelineOrNull != nullptr)
    {
        mSequenceTimelineOrNull->SetCaptureWorkspace(inoutWorkspace);
    }
    ViewportGraphBinding* binding = inoutWorkspace.GetViewportBindingOrNull();
    LUDUS_REQUIRE(binding != nullptr);
    connect(this, &WorldWorkspace::RenderTargetChanged, binding, [binding](const QString& path) {
        binding->Enter(path);
    });
    connect(this, &WorldWorkspace::SessionNavigationRestored, binding, [this, binding]() {
        if (binding->IsBound() == true)
        {
            Render_->Preview().SetForceRaster(false);
            Scene_->GetRenderPreview().SetForceRaster(false);
        }
    });
    binding->Enter(Path_);
#endif
    Render_->GetViewport().UseProjectGraph(inoutWorkspace);
    Scene_->GetViewport().UseProjectGraph(inoutWorkspace);
}
RenderPreview& WorldWorkspace::GetRenderPreview() noexcept
{
    return mShownRenderPreviewOrNull != nullptr ? *mShownRenderPreviewOrNull : Render_->Preview();
}
PlayViewportStartResult WorldWorkspace::beginPlayInViewport()
{
    mComparisonPanel->StopPreview();
    if (mSequenceTimelineOrNull != nullptr)
    {
        mSequenceTimelineOrNull->StopPreview();
    }
    if (Document_.Loaded() == true && Document_.HasBuiltInSchema() == true && Render_->isHidden() == true &&
        Scene_->PreviewRunning() == true)
    {
        return Render_->BeginPlayOn(Scene_->GetViewport(), Scene_->GetRenderPreview());
    }
    // The bound viewport hosts other Worlds, including the World Demo adapter.
    if (Document_.Loaded() == false || Document_.SceneLevel().isEmpty() == false || Render_->isHidden() == true)
    {
        return { .Reason = QStringLiteral("Play in the viewport needs this World shown in the World viewport.") };
    }
    if (Render_->Preview().Running() == false)
    {
        return { .Reason = QStringLiteral("Play in the viewport needs the World viewport running; it is paused.") };
    }
    return Render_->BeginPlay();
}
PlayMode WorldWorkspace::GetPlayMode() const noexcept
{
    return static_cast<PlayMode>(mPlayModeBox->currentData().toInt());
}
void WorldWorkspace::SetPlayMode(PlayMode mode)
{
    mPlayModeBox->setCurrentIndex(mPlayModeBox->findData(static_cast<int>(mode)));
    QSettings().setValue(GetPlayModeKey(),
                         mode == PlayMode::SeparateWindow ? GetSeparateWindowPlayModeValue()
                                                          : GetViewportPlayModeValue());
    hidePlayUnavailable();
}
PlayWindow WorldWorkspace::PreparePlay(PlayMode mode, QString& outAddress)
{
    hidePlayUnavailable();
    if (mode == PlayMode::SeparateWindow)
    {
        return PlayWindow::SeparateWindow;
    }
    PlayViewportStartResult started = beginPlayInViewport();
    if (started.Address.isEmpty() == true)
    {
        showPlayUnavailable(started.Reason);
        return PlayWindow::Unavailable;
    }
    outAddress = foundation::Move(started.Address);
    return PlayWindow::InViewport;
}
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool WorldWorkspace::getSavedBuiltInPlayWorld(QString& outWorld, QString& outError) const
{
    if (Document_.HasBuiltInSchema() == false || NeedsSavePath() == true)
    {
        outError = QStringLiteral("Save this built-in World before starting Play.");
        return false;
    }
    if (Pending_ == true)
    {
        outError = QStringLiteral("Apply or correct the pending inspector edit before starting Play.");
        return false;
    }
    const QString relative = QDir(Root_).relativeFilePath(Path_);
    if (QDir::isAbsolutePath(relative) == true || relative.startsWith(QStringLiteral("../")) == true)
    {
        outError = QStringLiteral("Save the World inside the project to play it.");
        return false;
    }
    outWorld = relative;
    return true;
}
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool WorldWorkspace::CheckBuiltInPlaySpawn(const QString& spawn, QString& outWorld, QString& outError) const
{
    QString relative;
    if (getSavedBuiltInPlayWorld(relative, outError) == false)
    {
        return false;
    }
    if (HasWorldFirstPersonPlayer(Document_, spawn) == false)
    {
        outError = QStringLiteral("This World has no First Person Player %1. Choose Play Settings... in the Play "
                                  "menu to choose the spawn.")
                       .arg(spawn);
        return false;
    }
    outWorld = foundation::Move(relative);
    return true;
}
bool WorldWorkspace::PlacePlayerSpawn()
{
    if (Document_.Loaded() == false || mAddEntity->isEnabled() == false || IsBuiltInWorld(Document_) == false)
    {
        Changed(QStringLiteral("Open a default World that can be edited, then place the First Person Player."));
        return false;
    }
    QString id;
    QString error;
    if (CreateWorldObject(Document_, mEntropy, QStringLiteral("First Person Player"), id, error) == false)
    {
        Changed(error);
        return false;
    }
    Selected_ = id;
    mSelectedEntities = {id};
    Render();
    Snapshot();
    Changed(QStringLiteral("First Person Player placed at the World's start view. Move it where the game should "
                           "start, save the World, then choose Play. Undo is available."));
    return true;
}
QString WorldWorkspace::GetPlayUnavailableText() const
{
    return mPlayUnavailableLabel->isHidden() == true ? QString() : mPlayUnavailableLabel->text();
}
void WorldWorkspace::SetPlayingElsewhere(bool isPlayingElsewhere)
{
    Render_->SetPlayingElsewhere(isPlayingElsewhere);
    // Either preview may restart while the game plays, as when the scene of a World Play just opened commits.
    Render_->Preview().SetPlayingElsewhere(isPlayingElsewhere);
    Scene_->GetRenderPreview().SetPlayingElsewhere(isPlayingElsewhere);
}
void WorldWorkspace::showPlayUnavailable(const QString& reason)
{
    mPlayUnavailableLabel->setText(reason + QStringLiteral(" The game was not started. Play it in a separate window "
                                                           "now, or choose In separate window to always do so."));
    mPlayUnavailableLabel->show();
    mPlayElsewhereButton->show();
}
void WorldWorkspace::hidePlayUnavailable()
{
    mPlayUnavailableLabel->hide();
    mPlayUnavailableLabel->clear();
    mPlayElsewhereButton->hide();
}
void WorldWorkspace::EndPlayInViewport() noexcept
{
    Render_->EndPlay();
}
void WorldWorkspace::RequestPlayClose() noexcept
{
    Render_->RequestPlayClose();
}
bool WorldWorkspace::IsPlayingInViewport() const noexcept
{
    return Render_->IsPlaying();
}
PlayViewportSource* WorldWorkspace::GetPlaySourceOrNull() const noexcept
{
    return Render_->GetPlaySourceOrNull();
}
bool WorldWorkspace::IsShowingPlayFrames() const noexcept
{
    return Render_->IsShowingPlayFrames();
}
bool WorldWorkspace::PreviewRunning() const noexcept
{
    return Render_->Preview().Running() || Scene_->PreviewRunning();
}
bool WorldWorkspace::IsPlayViewportReady() noexcept
{
    // The same choice of viewport as beginPlayInViewport.
    RenderPreview& preview =
        Document_.Loaded() == true && Document_.HasBuiltInSchema() == true && Render_->isHidden() == true
            ? Scene_->GetRenderPreview()
            : Render_->Preview();
    return preview.Running() == true && preview.HasDevice() == true;
}
bool WorldWorkspace::IsPreviewRunningOrStarting() const noexcept
{
    return PreviewRunning() == true || Render_->IsStarting() == true || mIsPreviewResumePending == true;
}
void WorldWorkspace::ResumePreview()
{
    mIsPreviewResumePending = false;
    if (Document_.Loaded() == false)
    {
        return;
    }
    if (SceneBusy() == true && (Scene_->IsAwaitingViewport() == false || mIsSceneRefreshDeferred == true))
    {
        // A game in its own window can end while the imported scene assembles or cooks; resume once it finishes.
        mIsPreviewResumePending = true;
        return;
    }
    if (Document_.SceneLevel().isEmpty())
    {
        (void)Render_->Refresh(true);
    }
    else
    {
        Scene_->ResumePreview();
    }
}
void WorldWorkspace::resumePendingPreview()
{
    if (mIsPreviewResumePending == true && SceneBusy() == false)
    {
        ResumePreview();
    }
}
void WorldWorkspace::PausePreview() noexcept
{
    stopViewports(true);
}
void WorldWorkspace::StopPreview() noexcept
{
    stopViewports(false);
}
void WorldWorkspace::stopViewports(bool shouldKeepSceneCandidate) noexcept
{
    mIsPreviewResumePending = false;
    mComparisonPanel->StopPreview();
    closeTerrainAuthoring(false);
    Render_->GetViewport().EndFirstPerson();
    Scene_->GetViewport().EndFirstPerson();
    Render_->Stop();
    if (shouldKeepSceneCandidate == true)
    {
        Scene_->PausePreview();
    }
    else
    {
        Scene_->StopPreview();
    }
}
bool WorldWorkspace::ApplyLuminaireRepair(const RenderGraphLuminaireCoverage& repair)
{
    if (repair.Repair == RenderGraphLuminaireRepair::None || Pending_ == true || SceneBusy() == true ||
        mAddEntity->isEnabled() == false)
    {
        Changed(QStringLiteral("The World cannot be edited now; try the luminaire repair again when it is ready."));
        return false;
    }
    QString id;
    QString error;
    if (repair.Repair == RenderGraphLuminaireRepair::AddLuminaire)
    {
        if (CreateWorldLuminaire(Document_, mEntropy, repair.Placement, id, error) == false)
        {
            Changed(error);
            return false;
        }
    }
    else
    {
        QJsonObject entity;
        for (const QJsonValue value : Document_.Draft().value(QStringLiteral("entities")).toArray())
        {
            const QJsonObject candidate = value.toObject();
            if (candidate.value(QStringLiteral("components")).toObject().contains(QStringLiteral("luminaire")) ==
                    true &&
                ComputeRenderSceneSourceId(Document_.GetEntityKey(candidate)) == repair.LuminaireSourceId)
            {
                entity = candidate;
            }
        }
        if (entity.isEmpty() == true || IsBuiltInWorld(Document_) == false)
        {
            Changed(QStringLiteral("The luminaire to fit is no longer in this default World."));
            return false;
        }
        id = Document_.GetEntityKey(entity);
        QJsonObject components = entity.value(QStringLiteral("components")).toObject();
        QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
        transform.insert(QStringLiteral("x"), static_cast<foundation::float64>(repair.Placement.PositionWorld.X));
        transform.insert(QStringLiteral("y"), static_cast<foundation::float64>(repair.Placement.PositionWorld.Y));
        transform.insert(QStringLiteral("z"), static_cast<foundation::float64>(repair.Placement.PositionWorld.Z));
        transform.insert(QStringLiteral("rx"), static_cast<foundation::float64>(repair.Placement.RotationDegrees.X));
        transform.insert(QStringLiteral("ry"), static_cast<foundation::float64>(repair.Placement.RotationDegrees.Y));
        transform.insert(QStringLiteral("rz"), static_cast<foundation::float64>(repair.Placement.RotationDegrees.Z));
        QJsonObject luminaire = components.value(QStringLiteral("luminaire")).toObject();
        luminaire.insert(QStringLiteral("halfExtent"),
                         static_cast<foundation::float64>(repair.Placement.HalfExtentWorld));
        components.insert(QStringLiteral("transform"), transform);
        components.insert(QStringLiteral("luminaire"), luminaire);
        if (Document_.Edit(id,
                           components,
                           entity.value(QStringLiteral("name")).toString(),
                           error,
                           nullptr,
                           "Repair Luminaire") == false)
        {
            Changed(error);
            return false;
        }
    }
    Selected_ = id;
    mSelectedEntities = {id};
    Render();
    Snapshot();
    Changed(repair.Repair == RenderGraphLuminaireRepair::AddLuminaire
                ? QStringLiteral("Luminaire added. Move it with the viewport gizmo or edit it in the inspector. Undo "
                                 "is available.")
                : QStringLiteral("Luminaire fitted to the World. Undo is available."));
    return true;
}
bool WorldWorkspace::ApplyUniformRepair(const RenderGraphUniformRepair& repair)
{
    if (repair.IsAvailable() == false || Pending_ == true || SceneBusy() == true || mAddEntity->isEnabled() == false)
    {
        Changed(QStringLiteral("The World cannot be edited now; try adding the per-draw values again when it is "
                               "ready."));
        return false;
    }
    RenderGraphUniformCompletion totals;
    QString error;
    if (ApplyWorldUniformRepair(Document_, repair, totals, error) == false)
    {
        Changed(error);
        return false;
    }
    Render();
    Snapshot();
    Changed(QStringLiteral("Added %1 per-draw values, set to 0. Edit them in each renderable's coverage. Undo is "
                           "available.")
                .arg(totals.Added));
    return true;
}
bool WorldWorkspace::ApplySunRepair(const WorldLightingCoverage& repair)
{
    if (repair.Repair != WorldLightingRepair::AddSun)
    {
        Changed(QStringLiteral("This World needs no sun."));
        return false;
    }
    return addSun(repair.Sun);
}
bool WorldWorkspace::addSun(const WorldSunPlacement& sun)
{
    if (Pending_ == true || SceneBusy() == true || mAddEntity->isEnabled() == false)
    {
        Changed(QStringLiteral("The World cannot be edited now; try adding the sun again when it is ready."));
        return false;
    }
    QString id;
    QString error;
    if (CreateWorldSun(Document_, mEntropy, sun, id, error) == false)
    {
        Changed(error);
        return false;
    }
    Selected_ = id;
    mSelectedEntities = {id};
    Render();
    Snapshot();
    Changed(QStringLiteral("Sun added. Turn it with the viewport gizmo or set its intensity in the inspector. Undo is "
                           "available."));
    return true;
}
bool WorldWorkspace::Dirty() const noexcept
{
    return Pending_ || Unsaved_ || Document_.Dirty() ||
           (mVoxelPanelOrNull != nullptr && mVoxelPanelOrNull->IsDirty() == true);
}
bool WorldWorkspace::HasUnsavedAppliedEdits() const noexcept
{
    return Document_.Loaded() == true && Document_.Dirty() == true;
}
bool WorldWorkspace::NeedsSavePath() const noexcept
{
    return Document_.Loaded() == true &&
           (Unsaved_ == true || Path_.isEmpty() == true || QFileInfo(Path_).isFile() == false);
}
QString WorldWorkspace::FocusPendingInspectorEdit()
{
    if (Pending_ == false)
    {
        return {};
    }
    if (mPropertyEditorOrNull != nullptr && mPropertyEditorOrNull->HasDraft() == true)
    {
        mPropertyEditorOrNull->setFocus();
        const QString message = QStringLiteral("Apply or reset the pending inspector edit before starting Play.");
        Changed(message);
        return message;
    }
    WorldDocument candidate = Document_;
    QString error;
    QWidget* invalidOrNull = nullptr;
    bool hasInheritedEarthObserver = false;
    if (readDraft(candidate, error, invalidOrNull, true, &hasInheritedEarthObserver) == false)
    {
        if (invalidOrNull != nullptr)
        {
            invalidOrNull->setFocus();
        }
        showHairCardError(invalidOrNull, error);
        showSkinError(invalidOrNull, error);
        showEyeError(invalidOrNull, error);
        const QString message =
            error.isEmpty() == true
                ? QStringLiteral("Correct or reset the incomplete inspector edit before starting Play.")
                : error;
        Changed(message);
        return message;
    }
    if (Apply_ != nullptr)
    {
        Apply_->setFocus();
    }
    const QString message = QStringLiteral("Apply or reset the pending inspector edit before starting Play.");
    Changed(message);
    return message;
}
bool WorldWorkspace::SetNewWorldSavePath(const QString& path, QString& outError)
{
    if (NeedsSavePath() == false)
    {
        outError = QStringLiteral("This World already has a saved file.");
        return false;
    }
    if (Inside(path, false) == false)
    {
        outError = QStringLiteral("Choose a new World path inside the project's source folder.");
        return false;
    }
    const QString absolutePath = QFileInfo(path).absoluteFilePath();
    Path_ = absolutePath;
    Document_.SetDirectory(QFileInfo(absolutePath).absolutePath());
    Q_EMIT RenderTargetChanged(Path_);
    Render();
    outError.clear();
    return true;
}
bool WorldWorkspace::CanUndo() const noexcept
{
    return Pending_ == false && SceneBusy() == false && Document_.CanUndo() == true;
}
bool WorldWorkspace::CanRedo() const noexcept
{
    return Pending_ == false && SceneBusy() == false && Document_.CanRedo() == true;
}

bool WorldWorkspace::hasCurrentVoxelAsset() const
{
    if (mVoxelPanelOrNull == nullptr || mVoxelPanelOrNull->BelongsTo(Epoch_, DocumentGeneration_) == false)
    {
        return false;
    }
    const VoxelEditSession& session = mVoxelPanelOrNull->GetSession();
    const QJsonObject components =
        Document_.Entity(session.GetEntityKey()).value(QStringLiteral("components")).toObject();
    const QString path = components.value(GetVoxelComponentId()).toObject().value(QStringLiteral("asset")).toString();
    return path == session.GetProjectRelativePath() && QDir(Root_).filePath(path) == session.GetAbsolutePath();
}

void WorldWorkspace::initializeVoxelAuthoring()
{
    WorldVoxelPanel* panel = new WorldVoxelPanel(Split_);
    mVoxelPanelOrNull = panel;
    Split_->setCollapsible(Split_->indexOf(panel), false);
    connect(panel, &WorldVoxelPanel::EditAccepted, this, [this](foundation::uint64 revision) {
        if (Document_.RecordVoxelEdit(revision) == false)
        {
            Changed(QStringLiteral("History revision exhausted. Save the grid and reopen the World."));
            return;
        }
        Changed();
    });
    connect(panel, &WorldVoxelPanel::PreviewSyncRequested, this, &WorldWorkspace::syncVoxelPanelToPreview);
    connect(panel, &WorldVoxelPanel::UndoRequested, this, &WorldWorkspace::Undo);
    connect(panel, &WorldVoxelPanel::RedoRequested, this, &WorldWorkspace::Redo);
    connect(panel, &WorldVoxelPanel::PrivateCopyRequested, this, [this]() {
        static_cast<void>(makePrivateVoxelCopy());
    });
    connect(panel, &WorldVoxelPanel::SaveRequested, this, [this]() { static_cast<void>(Save()); });
    connect(panel, &WorldVoxelPanel::CloseRequested, this, [this, panel]() {
        if (panel->ConfirmReplacement(QStringLiteral("closing the voxel editor"), false) == false)
        {
            return;
        }
        const bool shouldRestore = panel->IsDirty() == true || panel->GetSession().HasPendingRebuild() == true;
        Document_.DetachVoxelHistory();
        panel->Reset();
        if (shouldRestore == true)
        {
            Render_->WorldChanged();
            RefreshScene();
        }
        Changed(QStringLiteral("Voxel editor closed."));
    });
    connect(panel, &WorldVoxelPanel::ImportRequested, this, [this, panel]() {
        const foundation::uint64 revision = panel->GetSession().GetRequestedRevision();
        const QString source =
            QFileDialog::getOpenFileName(this,
                                         QStringLiteral("Import voxel source"),
                                         Root_,
                                         QStringLiteral("Voxel files (*.vox *.luvox.json *.json);;All files (*)"));
        if (source.isEmpty() == false && panel->GetSession().GetRequestedRevision() == revision)
        {
            importVoxelSource(source);
        }
    });
}

void WorldWorkspace::importVoxelSource(const QString& source)
{
    WorldVoxelPanel& panel = *mVoxelPanelOrNull;
    if (hasCurrentVoxelAsset() == false)
    {
        panel.ShowError(QStringLiteral("The voxel binding changed. Open the current grid before importing."));
        return;
    }
    constexpr foundation::uint32 DEFAULT_IMPORT_CELL_SIZE_MICROMETRES =
        content::voxel_format::CELL_SIZE_UNITS_PER_METRE / 10; // ludus-style: magic-number 0.1 m default
    VoxelEditSession candidate;
    QString error;
    if (candidate.PrepareImport(panel.GetSession(), source, DEFAULT_IMPORT_CELL_SIZE_MICROMETRES, error) == false)
    {
        panel.ShowError(error);
        Changed(error);
        return;
    }
    if (panel.ConfirmReplacement(QFileInfo(source).fileName(), true) == false)
    {
        Changed();
        return;
    }
    if (hasCurrentVoxelAsset() == false || Inside(candidate.GetAbsolutePath(), true) == false)
    {
        panel.ShowError(QStringLiteral("The voxel asset changed. Reopen the grid before importing."));
        return;
    }
    // Confirming can save the open cells first, which is then the revision to replace.
    candidate.ExpectSavedDigest(panel.GetSession().GetSavedDigest());
    if (candidate.Save(error, *mSaveWriter) == false)
    {
        panel.GetSession().ExpectSavedDigest(candidate.GetSavedDigest());
        panel.ShowError(error);
        Changed(error);
        return;
    }
    Document_.DetachVoxelHistory();
    panel.Accept(foundation::Move(candidate), panel.GetObjectToWorld(), Epoch_, DocumentGeneration_);
    syncVoxelPanelToPreview();
}

bool WorldWorkspace::OpenVoxelEditor(const QString& key, QString& outError)
{
    if (mVoxelPanelOrNull == nullptr || Document_.Loaded() == false || Root_.isEmpty() == true)
    {
        outError = QStringLiteral("Open a project World with a Voxel Grid entity before editing voxels.");
        return false;
    }
    const QJsonObject entity = Document_.Entity(key);
    const QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    const QJsonObject voxel = components.value(GetVoxelComponentId()).toObject();
    if (voxel.isEmpty() == true)
    {
        outError = QStringLiteral("Select an entity with a Voxel Grid component before editing voxels.");
        return false;
    }
    const QString relativePath = voxel.value(QStringLiteral("asset")).toString();
    if (relativePath.isEmpty() == true)
    {
        outError = QStringLiteral("Set a project-relative .luvox path on the Voxel Grid component first.");
        return false;
    }
    const QString absolutePath = QDir(Root_).filePath(relativePath);
    if (Inside(absolutePath, true) == false)
    {
        outError = QStringLiteral("Voxel asset %1 must exist inside the project directory.").arg(relativePath);
        return false;
    }
    foundation::math::Affine3 objectToWorld{};
    const QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
    if (transform.isEmpty() == false)
    {
        foundation::math::TransformTRS trs;
        trs.Translation = {static_cast<foundation::float32>(transform.value(QStringLiteral("x")).toDouble()),
                           static_cast<foundation::float32>(transform.value(QStringLiteral("y")).toDouble()),
                           static_cast<foundation::float32>(transform.value(QStringLiteral("z")).toDouble())};
        trs.Scale = {static_cast<foundation::float32>(transform.value(QStringLiteral("sx")).toDouble(1.0)),
                     static_cast<foundation::float32>(transform.value(QStringLiteral("sy")).toDouble(1.0)),
                     static_cast<foundation::float32>(transform.value(QStringLiteral("sz")).toDouble(1.0))};
        foundation::math::Quaternion rx;
        foundation::math::Quaternion ry;
        foundation::math::Quaternion rz;
        static_cast<void>(
            foundation::math::TryFromAxisAngle({1, 0, 0},
                                               foundation::math::DegreesToRadians(static_cast<foundation::float32>(
                                                   transform.value(QStringLiteral("rx")).toDouble())),
                                               rx));
        static_cast<void>(
            foundation::math::TryFromAxisAngle({0, 1, 0},
                                               foundation::math::DegreesToRadians(static_cast<foundation::float32>(
                                                   transform.value(QStringLiteral("ry")).toDouble())),
                                               ry));
        static_cast<void>(
            foundation::math::TryFromAxisAngle({0, 0, 1},
                                               foundation::math::DegreesToRadians(static_cast<foundation::float32>(
                                                   transform.value(QStringLiteral("rz")).toDouble())),
                                               rz));
        trs.Rotation = rz * ry * rx;
        constexpr foundation::float32 TOLERANCE = 1.0e-4F;
        if (foundation::math::TryToAffine3(trs, TOLERANCE, objectToWorld) != foundation::math::MathStatus::Success)
        {
            outError = QStringLiteral("Use finite, nonzero scales on the Voxel Grid Transform.");
            return false;
        }
    }
    const QString name = entity.value(QStringLiteral("name")).toString();
    WorldVoxelPanel& panel = *mVoxelPanelOrNull;
    if (hasCurrentVoxelAsset() == true && panel.GetSession().GetEntityKey() == key)
    {
        panel.SetObjectToWorld(objectToWorld);
        panel.show();
        return true;
    }
    const foundation::uint64 generation = DocumentGeneration_;
    if (panel.ConfirmReplacement(QStringLiteral("opening %1").arg(name), false) == false)
    {
        outError.clear();
        return false;
    }
    VoxelEditSession candidate;
    if (DocumentGeneration_ != generation || Document_.Entity(key) != entity || Inside(absolutePath, true) == false)
    {
        outError = QStringLiteral("The selected grid changed. Select the current entity and open its grid again.");
        return false;
    }
    if (candidate.LoadFromAsset(key, name, relativePath, absolutePath, panel.GetNextAssetRevision(), outError) == false)
    {
        panel.ShowError(outError);
        return false;
    }
    const bool shouldRestore = panel.IsDirty() == true;
    Document_.DetachVoxelHistory();
    panel.Accept(foundation::Move(candidate), objectToWorld, Epoch_, DocumentGeneration_);
    refreshVoxelSharing();
    if (shouldRestore == true)
    {
        Render_->WorldChanged();
        RefreshScene();
    }
    syncVoxelPanelToPreview();
    return true;
}
void WorldWorkspace::showVoxelAuthoring(const QString& key)
{
    QString error;
    if (OpenVoxelEditor(key, error) == false)
    {
        Changed(error);
    }
}
void WorldWorkspace::restoreVoxelPreview()
{
    if (hasCurrentVoxelAsset() == false)
    {
        return;
    }
    // World extraction reads the saved asset. Restore the published cells at the newly
    // extracted placement, including after a transform undo. Do not resurrect hidden grids.
    for (const PreviewVoxel& voxel : GetRenderPreview().Scene().Voxels)
    {
        if (voxel.Id == mVoxelPanelOrNull->GetSession().GetEntityKey())
        {
            mVoxelPanelOrNull->SetObjectToWorld(voxel.Instance.ObjectToWorld);
            syncVoxelPanelToPreview();
            return;
        }
    }
}

void WorldWorkspace::syncVoxelPanelToPreview()
{
    if (hasCurrentVoxelAsset() == false)
    {
        return;
    }
    QString error;
    RenderPreview& preview = GetRenderPreview();
    if (mVoxelPanelOrNull->SyncToPreview(preview, error) == false)
    {
        Changed(error);
        return;
    }
    Changed(mVoxelPanelOrNull->GetStatusText());
}
bool WorldWorkspace::moveWorldHistory(foundation::usize cursor)
{
    if (Pending_ == true || SceneBusy() == true)
    {
        return false;
    }
    if (mVoxelPanelOrNull->IsOpen() == false)
    {
        if (Document_.JumpToHistory(cursor) == false)
        {
            return false;
        }
        Render();
        Snapshot();
        return true;
    }
    WorldDocument candidate = Document_;
    QVector<foundation::uint64> revisions;
    if (candidate.JumpToHistory(cursor, &revisions) == false)
    {
        return false;
    }
    const bool isUndo = cursor < Document_.GetHistory().GetCursor();
    const bool hasWorldChange = candidate.Draft() != Document_.Draft();
    QString error;
    VoxelEditSession& session = mVoxelPanelOrNull->GetSession();
    if (revisions.isEmpty() == false && mVoxelPanelOrNull->ReplayEdits(revisions, isUndo, error) == false)
    {
        mVoxelPanelOrNull->ShowError(error);
        return false;
    }
    Document_ = foundation::Move(candidate);
    if (hasWorldChange == true)
    {
        followVoxelAsset();
        Render();
        Snapshot();
    }
    if (revisions.isEmpty() == false && session.GetRequestedRevision() != session.GetPublishedRevision())
    {
        static_cast<void>(mVoxelPanelOrNull->TryPublishRebuild(session.GetRequestedRevision(), error));
    }
    return true;
}

void WorldWorkspace::Undo()
{
    const char* nameOrNull = Document_.GetHistory().GetUndoNameOrNull();
    if (CanUndo() == true && moveWorldHistory(Document_.GetHistory().GetCursor() - 1) == true)
    {
        Changed(MakeUndoFeedbackText(QString::fromUtf8(nameOrNull != nullptr ? nameOrNull : UNNAMED_EDIT_NAME)) +
                QStringLiteral(". Redo brings it back."));
    }
}
void WorldWorkspace::Redo()
{
    const char* nameOrNull = Document_.GetHistory().GetRedoNameOrNull();
    if (CanRedo() == true && moveWorldHistory(Document_.GetHistory().GetCursor() + 1) == true)
    {
        Changed(MakeRedoFeedbackText(QString::fromUtf8(nameOrNull != nullptr ? nameOrNull : UNNAMED_EDIT_NAME)) +
                QStringLiteral(". Undo reverts it again."));
    }
}
bool WorldWorkspace::JumpToHistory(foundation::int32 cursor)
{
    const EditHistoryState before = MakeEditHistoryState(QStringLiteral("World"), Document_.GetHistory());
    if (cursor < 0 || moveWorldHistory(static_cast<foundation::usize>(cursor)) == false)
    {
        return false;
    }
    Changed(MakeHistoryJumpFeedbackText(before, cursor) + QLatin1Char('.'));
    return true;
}
} // namespace ludus::editor
