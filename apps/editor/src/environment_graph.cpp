#include "internal/environment_graph.h"
#include "design_tokens.h"

#include "internal/biome_files.h"

#include <ludus/content/procedural/biome/biome_source.h>
#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/parsing/parsing.hpp>

#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFont>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMap>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPen>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace content::procedural;
using foundation::float64;
using foundation::usize;

constexpr int WINDOW_WIDTH = 1160;
constexpr int WINDOW_HEIGHT = 760;
constexpr int MARGIN = design::SPACING_EXTRA_LARGE;
constexpr int COLUMN_GAP = 96;
constexpr int CANVAS_SPACE = 400;
constexpr int RULE_WIDTH = 382;
constexpr int FEEDBACK_WIDTH = RULE_WIDTH - 2 * MARGIN;
constexpr int ROUND_TRIP_DIGITS = 17;
constexpr int PORT_RADIUS = 4;
constexpr int MINIMUM_BEND = 42;
constexpr int FIELD_COLUMN = 0;
constexpr int CURVE_COLUMN = 1;

QString GetChannelName(EnvironmentFieldChannel channel)
{
    return ToQString(GetEnvironmentFieldChannelName(channel));
}

QString GetId(const BiomeDefinition& definition)
{
    return ToQString(definition.Id.GetView());
}

bool ReadNumber(const QLineEdit& field, float64& outValue)
{
    const QByteArray bytes = field.text().toUtf8();
    foundation::parsing::JsonDocument document;
    foundation::parsing::ParseError error;
    return document.Read(ToView(bytes), error) == foundation::parsing::ParseStatus::Ok &&
           document.Root().Number(outValue) == true;
}

QComboBox* MakeFields(QWidget* parent)
{
    QComboBox* fields = new QComboBox(parent);
    fields->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    for (usize i = 0; i < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++i)
    {
        const EnvironmentFieldChannel channel = static_cast<EnvironmentFieldChannel>(i);
        BiomeCurveUnits units{};
        if (TryGetBiomeCanonicalCurveUnits(GetEnvironmentFieldChannelUnits(channel), units) == true)
        {
            fields->addItem(GetChannelName(channel), static_cast<int>(channel));
        }
    }
    return fields;
}

QLabel* MakeFeedback(QWidget* parent)
{
    QLabel* feedback = new QLabel(parent);
    feedback->setObjectName(QStringLiteral("nodeDiagnostic"));
    feedback->setWordWrap(true);
    feedback->setMaximumWidth(FEEDBACK_WIDTH);
    feedback->setTextFormat(Qt::PlainText);
    feedback->setTextInteractionFlags(Qt::TextSelectableByMouse);
    feedback->hide();
    return feedback;
}

void ShowFailure(QLabel* feedback, const QString& error)
{
    feedback->setText(error);
    feedback->show();
    QWidget* node = feedback->parentWidget();
    node->adjustSize();
    if (node->isWindow() == false)
    {
        node->raise();
    }
}
} // namespace

/// Widgets are children of the canvas. Wires reference their live ports so they track a drag without editing rules.
class EnvironmentCanvas final : public QWidget
{
public:
    explicit EnvironmentCanvas(EnvironmentGraph& inoutGraph);

private:
    struct NodeLabel final
    {
        QString Key;
        QString Title;
    };

    struct CurveAddress final
    {
        usize Rule;
        usize Curve;
    };

    struct Connection final
    {
        QString Output;
        QWidget* Input;
        bool IsField;
        bool IsBase = false;
    };

    QVBoxLayout* makeNode(const NodeLabel& label);
    void placeNode(QWidget* node, QPoint fallback);
    void buildRule(usize index, QPoint position);
    void buildOutput(QPoint position);
    void addWeight(QVBoxLayout* layout, usize index, QLabel* feedback, bool isExposed);
    void editPoints(CurveAddress address);
    void finishEdit(bool isAccepted, QLabel* feedback);
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

    EnvironmentGraph& mGraph;
    EnvironmentGraphDocument& mDocument;
    QMap<QString, QWidget*> mOutputs;
    QList<Connection> mConnections;
    QWidget* mMovingOrNull = nullptr;
    QPoint mOffset;
    QPoint mStart;
};

QVBoxLayout* EnvironmentCanvas::makeNode(const NodeLabel& label)
{
    QFrame* node = new QFrame(this);
    node->setObjectName(label.Key);
    node->setAutoFillBackground(true);
    node->setFrameShape(QFrame::StyledPanel);
    QVBoxLayout* layout = new QVBoxLayout(node);
    QLabel* header = new QLabel(label.Title, node);
    header->setObjectName(QStringLiteral("dragHeader"));
    header->setTextFormat(Qt::PlainText);
    header->setCursor(Qt::OpenHandCursor);
    header->setForegroundRole(QPalette::HighlightedText);
    header->setBackgroundRole(QPalette::Highlight);
    header->setAutoFillBackground(true);
    QFont font = header->font();
    font.setBold(true);
    header->setFont(font);
    header->setMargin(design::SPACING_EXTRA_SMALL);
    layout->addWidget(header);
    mOutputs.insert(label.Key, header);
    return layout;
}

void EnvironmentCanvas::placeNode(QWidget* node, QPoint fallback)
{
    node->adjustSize();
    node->move(mDocument.GetPosition(node->objectName(), fallback));
    resize(size().expandedTo(QSize(node->geometry().right() + CANVAS_SPACE, node->geometry().bottom() + CANVAS_SPACE)));
}

EnvironmentCanvas::EnvironmentCanvas(EnvironmentGraph& inoutGraph) : mGraph(inoutGraph), mDocument(inoutGraph.mDocument)
{
    setAutoFillBackground(true);
    setBackgroundRole(QPalette::Base);
    QVBoxLayout* fields = makeNode({ .Key = QStringLiteral("@fields"), .Title = QStringLiteral("World samples") });
    for (usize i = 0; i < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++i)
    {
        const EnvironmentFieldChannel channel = static_cast<EnvironmentFieldChannel>(i);
        BiomeCurveUnits units{};
        if (TryGetBiomeCanonicalCurveUnits(GetEnvironmentFieldChannelUnits(channel), units) == false)
        {
            continue;
        }
        const QString name = GetChannelName(channel);
        QLabel* output = new QLabel(name, fields->parentWidget());
        output->setToolTip(ToQString(GetBiomeCurveUnitsName(units)));
        output->setForegroundRole(mDocument.GetClassifier().IsChannelUsed(channel) == true ? QPalette::Text
                                                                                           : QPalette::PlaceholderText);
        fields->addWidget(output);
        mOutputs.insert(QStringLiteral("@") + name, output);
    }
    placeNode(fields->parentWidget(), {MARGIN, MARGIN});
    const int x = MARGIN + fields->parentWidget()->width() + COLUMN_GAP;
    int y = MARGIN;
    for (usize i = 0; i < mDocument.GetDefinitions().GetSize(); ++i)
    {
        buildRule(i, {x, y});
        y += mOutputs.value(GetId(mDocument.GetDefinitions()[i]))->parentWidget()->height() + MARGIN;
    }
    buildOutput({x + RULE_WIDTH + COLUMN_GAP, MARGIN});
}

void EnvironmentCanvas::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    for (const Connection& connection : mConnections)
    {
        QWidget* output = mOutputs.value(connection.Output);
        QWidget* input = connection.Input;
        const QPoint from = output->mapTo(this, output->rect().center());
        const QPoint to = input->mapTo(this, input->rect().center());
        const QRect source = output->parentWidget()->geometry();
        const QPoint start(connection.IsBase == true ? source.left() - PORT_RADIUS : source.right() + PORT_RADIUS,
                           from.y());
        const QPoint end(input->parentWidget()->geometry().left() - PORT_RADIUS, to.y());
        const int bend = qMax(MINIMUM_BEND, (end.x() - start.x()) / 2);
        QPainterPath path(start);
        if (connection.IsBase == true)
        {
            // Base and derived rules share a column. Route inheritance outside both cards.
            const int left = qMin(start.x(), end.x()) - COLUMN_GAP / 2;
            path.cubicTo(QPoint(left, start.y()), QPoint(left, end.y()), end);
        }
        else
        {
            path.cubicTo(start + QPoint(bend, 0), end - QPoint(bend, 0), end);
        }
        const QColor color = palette().color(connection.IsField == true ? QPalette::Highlight : QPalette::Text);
        painter.setPen(QPen(color, 2, connection.IsBase == true ? Qt::DashLine : Qt::SolidLine));
        painter.drawPath(path);
        painter.setBrush(color);
        painter.drawEllipse(start, PORT_RADIUS, PORT_RADIUS);
        painter.drawEllipse(end, PORT_RADIUS, PORT_RADIUS);
        painter.setBrush(Qt::NoBrush);
    }
}

void EnvironmentCanvas::mousePressEvent(QMouseEvent* event)
{
    QWidget* headerOrNull = childAt(event->position().toPoint());
    if (event->button() == Qt::LeftButton && headerOrNull != nullptr &&
        headerOrNull->objectName() == QStringLiteral("dragHeader"))
    {
        mMovingOrNull = headerOrNull->parentWidget();
        mMovingOrNull->raise();
        mStart = mMovingOrNull->pos();
        mOffset = event->position().toPoint() - mStart;
    }
}

void EnvironmentCanvas::mouseMoveEvent(QMouseEvent* event)
{
    if (mMovingOrNull != nullptr)
    {
        const QPoint position = event->position().toPoint() - mOffset;
        mMovingOrNull->move(qBound(0, position.x(), width() - mMovingOrNull->width()),
                            qBound(0, position.y(), height() - mMovingOrNull->height()));
        update();
    }
}

void EnvironmentCanvas::mouseReleaseEvent(QMouseEvent* event)
{
    if (mMovingOrNull != nullptr && event->button() == Qt::LeftButton)
    {
        if (mStart != mMovingOrNull->pos())
        {
            mDocument.MoveNode(mMovingOrNull->objectName(), mMovingOrNull->pos());
            mGraph.updateActions();
        }
        mMovingOrNull = nullptr;
    }
}

void EnvironmentCanvas::finishEdit(bool isAccepted, QLabel* feedback)
{
    if (isAccepted == true)
    {
        mGraph.refresh();
    }
    else
    {
        ShowFailure(feedback, mDocument.GetError());
        update();
    }
}

void EnvironmentCanvas::addWeight(QVBoxLayout* layout, usize index, QLabel* feedback, bool isExposed)
{
    const BiomeDefinition& rule = mDocument.GetDefinitions()[index];
    QWidget* node = layout->parentWidget();
    QHBoxLayout* row = new QHBoxLayout;
    layout->addLayout(row);
    const QString id = GetId(rule);
    row->addWidget(new QLabel(isExposed == true ? id + QStringLiteral(".weight") : QStringLiteral("Weight"), node));
    const QString initial = QString::number(rule.Weight, 'g', ROUND_TRIP_DIGITS);
    QLineEdit* number = new QLineEdit(initial, node);
    number->setObjectName(QStringLiteral("weight.") + id);
    row->addWidget(number);
    connect(number, &QLineEdit::editingFinished, this, [this, index, feedback, number, initial]() {
        if (number->text() == initial)
        {
            return;
        }
        BiomeDefinition edited = mDocument.GetDefinitions()[index];
        const bool isNumber = ReadNumber(*number, edited.Weight);
        number->setText(initial);
        if (isNumber == false)
        {
            ShowFailure(feedback, QStringLiteral("Enter a finite weight using a decimal point."));
            return;
        }
        finishEdit(mDocument.SetRule(index, edited), feedback);
    });
    if (isExposed == false)
    {
        QCheckBox* expose = new QCheckBox(QStringLiteral("Expose"), node);
        expose->setChecked(mDocument.IsWeightExposed(id));
        row->addWidget(expose);
        connect(expose, &QCheckBox::clicked, this, [this, id, feedback](bool isChecked) {
            finishEdit(mDocument.ExposeWeight(id, isChecked), feedback);
        });
    }
}

void EnvironmentCanvas::buildRule(usize index, QPoint position)
{
    const BiomeDefinition& rule = mDocument.GetDefinitions()[index];
    const QString id = GetId(rule);
    QVBoxLayout* layout = makeNode({ .Key = id, .Title = id });
    QWidget* node = layout->parentWidget();
    node->setFixedWidth(RULE_WIDTH);
    QLabel* feedback = MakeFeedback(node);
    QComboBox* base = new QComboBox(node);
    base->setObjectName(QStringLiteral("base"));
    base->addItem(QStringLiteral("Reuse base…"));
    for (const BiomeDefinition& other : mDocument.GetDefinitions())
    {
        if (other.Id.GetView() != rule.Id.GetView())
        {
            base->addItem(GetId(other), GetId(other));
        }
    }
    if (rule.Base.IsEmpty() == false)
    {
        base->setItemText(0, QStringLiteral("Remove base"));
        const QString inherited = ToQString(rule.Base.GetView());
        base->setCurrentText(inherited);
        base->setItemText(base->currentIndex(), QStringLiteral("Base · ") + inherited);
        mConnections.append({inherited, base, false, true});
    }
    base->setToolTip(QStringLiteral("Inherit curves, transitions, slots and seasons. Local entries take precedence."));
    layout->addWidget(base);
    connect(base, &QComboBox::activated, this, [this, index, base, feedback, original = base->currentIndex()](int row) {
        BiomeDefinition edited = mDocument.GetDefinitions()[index];
        edited.Base = {};
        for (const BiomeDefinition& other : mDocument.GetDefinitions())
        {
            if (GetId(other) == base->itemData(row).toString())
            {
                edited.Base = other.Id;
                break;
            }
        }
        base->setCurrentIndex(original);
        finishEdit(mDocument.SetRule(index, edited), feedback);
    });
    addWeight(layout, index, feedback, false);
    for (usize i = 0; i < rule.Suitability.GetSize(); ++i)
    {
        const BiomeSuitabilityCurve& curve = rule.Suitability[i];
        const QString name = GetChannelName(curve.Channel);
        QHBoxLayout* row = new QHBoxLayout;
        layout->addLayout(row);
        QComboBox* input = MakeFields(node);
        input->setObjectName(name);
        input->setCurrentText(name);
        input->insertItem(0, QStringLiteral("Remove curve"));
        input->setToolTip(QStringLiteral("Replace field or remove this curve"));
        row->addWidget(input, 1);
        mConnections.append({QStringLiteral("@") + name, input, true});
        connect(input, &QComboBox::activated, this, [this, index, i, input, feedback, name](int selected) {
            BiomeDefinition edited = mDocument.GetDefinitions()[index];
            BiomeSuitabilityCurve& candidate = edited.Suitability[i];
            if (selected == 0)
            {
                edited.Suitability.RemoveAt(i);
            }
            else
            {
                candidate.Channel = static_cast<EnvironmentFieldChannel>(input->itemData(selected).toInt());
                if (IsBiomeCurveUnitsCompatible(candidate.Channel, candidate.Units) == false)
                {
                    ShowFailure(
                        feedback,
                        QStringLiteral("%1 cannot use %2. Choose another field in %2 or add a new curve.")
                            .arg(input->itemText(selected), ToQString(GetBiomeCurveUnitsName(candidate.Units))));
                    input->setCurrentText(name);
                    return;
                }
            }
            input->setCurrentText(name);
            finishEdit(mDocument.SetRule(index, edited), feedback);
        });
        QPushButton* points =
            new QPushButton(ToQString(GetBiomeCurveUnitsName(curve.Units)) + QStringLiteral("…"), node);
        points->setObjectName(QStringLiteral("points.") + name);
        points->setToolTip(QStringLiteral("Edit suitability points"));
        row->addWidget(points);
        connect(points, &QPushButton::clicked, this, [this, index, i]() { editPoints({ .Rule = index, .Curve = i }); });
    }
    QComboBox* add = MakeFields(node);
    add->setObjectName(QStringLiteral("connect"));
    add->insertItem(0, QStringLiteral("+ Connect field…"));
    add->setCurrentIndex(0);
    layout->addWidget(add);
    connect(add, &QComboBox::activated, this, [this, index, add, feedback](int selected) {
        if (selected == 0)
        {
            return;
        }
        BiomeDefinition edited = mDocument.GetDefinitions()[index];
        BiomeSuitabilityCurve curve;
        curve.Channel = static_cast<EnvironmentFieldChannel>(add->itemData(selected).toInt());
        add->setCurrentIndex(0);
        const float64 first = curve.Channel == EnvironmentFieldChannel::DrainageAccumulation ? 1 : 0;
        if (TryGetBiomeCanonicalCurveUnits(GetEnvironmentFieldChannelUnits(curve.Channel), curve.Units) == false ||
            curve.Points.TryAdd({first, 0}) == false || curve.Points.TryAdd({first + 1, 1}) == false ||
            edited.Suitability.TryAdd(curve) == false)
        {
            ShowFailure(feedback, QStringLiteral("Remove an existing curve before connecting this field."));
            return;
        }
        finishEdit(mDocument.SetRule(index, edited), feedback);
    });
    layout->addWidget(feedback);
    placeNode(node, position);
}

void EnvironmentCanvas::buildOutput(QPoint position)
{
    const BiomeClassificationRecipe& recipe = mDocument.GetRecipe();
    QVBoxLayout* layout = makeNode({ .Key = QStringLiteral("@recipe"), .Title = ToQString(recipe.Id.GetView()) });
    QWidget* node = layout->parentWidget();
    QLabel* feedback = MakeFeedback(node);
    layout->addWidget(new QLabel(QStringLiteral("Blended biome weights"), node));
    QComboBox* fallback = new QComboBox(node);
    fallback->setObjectName(QStringLiteral("fallback"));
    fallback->addItem(QStringLiteral("No fallback"));
    for (const BiomeDefinition& rule : mDocument.GetClassifier().GetBiomes())
    {
        QLabel* input = new QLabel(GetId(rule), node);
        layout->addWidget(input);
        mConnections.append({GetId(rule), input, false});
        fallback->addItem(GetId(rule));
    }
    if (recipe.Fallback.IsEmpty() == false)
    {
        fallback->setCurrentText(ToQString(recipe.Fallback.GetView()));
    }
    layout->addWidget(new QLabel(QStringLiteral("Fallback biome"), node));
    layout->addWidget(fallback);
    connect(fallback,
            &QComboBox::activated,
            this,
            [this, feedback, fallback, original = fallback->currentIndex()](int row) {
                BiomeClassificationRecipe edited = mDocument.GetRecipe();
                edited.Fallback = row == 0 ? BiomeIdentifier{}
                                           : mDocument.GetClassifier().GetBiomes()[static_cast<usize>(row - 1)].Id;
                fallback->setCurrentIndex(original);
                finishEdit(mDocument.SetRecipe(edited), feedback);
            });
    layout->addWidget(new QLabel(QStringLiteral("Flat aspect suitability"), node));
    const QString initial = recipe.HasFlatAspectSuitability == true
                                ? QString::number(recipe.FlatAspectSuitability, 'g', ROUND_TRIP_DIGITS)
                                : QString{};
    QLineEdit* flat = new QLineEdit(initial, node);
    flat->setObjectName(QStringLiteral("flatAspect"));
    flat->setPlaceholderText(QStringLiteral("Unset"));
    layout->addWidget(flat);
    connect(flat, &QLineEdit::editingFinished, this, [this, feedback, flat, initial]() {
        if (flat->text() == initial)
        {
            return;
        }
        BiomeClassificationRecipe edited = mDocument.GetRecipe();
        edited.HasFlatAspectSuitability = flat->text().isEmpty() == false;
        const bool isValid =
            edited.HasFlatAspectSuitability == false || ReadNumber(*flat, edited.FlatAspectSuitability) == true;
        flat->setText(initial);
        if (isValid == false)
        {
            ShowFailure(feedback, QStringLiteral("Enter a flat aspect suitability from 0 to 1."));
            return;
        }
        finishEdit(mDocument.SetRecipe(edited), feedback);
    });
    for (usize i = 0; i < mDocument.GetDefinitions().GetSize(); ++i)
    {
        if (mDocument.IsWeightExposed(GetId(mDocument.GetDefinitions()[i])) == true)
        {
            addWeight(layout, i, feedback, true);
        }
    }
    layout->addWidget(feedback);
    placeNode(node, position);
}

void EnvironmentCanvas::editPoints(CurveAddress address)
{
    QDialog dialog(this);
    BiomeDefinition edited = mDocument.GetDefinitions()[address.Rule];
    BiomeSuitabilityCurve& curve = edited.Suitability[address.Curve];
    dialog.setWindowTitle(GetId(edited) + QStringLiteral(" · ") + GetChannelName(curve.Channel));
    QGridLayout* grid = new QGridLayout(&dialog);
    grid->addWidget(new QLabel(ToQString(GetBiomeCurveUnitsName(curve.Units)), &dialog), 0, FIELD_COLUMN);
    grid->addWidget(new QLabel(QStringLiteral("Suitability (0–1)"), &dialog), 0, CURVE_COLUMN);
    QList<QLineEdit*> values;
    QList<QLineEdit*> factors;
    for (const BiomeCurvePoint& point : curve.Points)
    {
        const int row = grid->rowCount();
        values.append(new QLineEdit(QString::number(point.Value, 'g', ROUND_TRIP_DIGITS), &dialog));
        factors.append(new QLineEdit(QString::number(point.Suitability, 'g', ROUND_TRIP_DIGITS), &dialog));
        grid->addWidget(values.last(), row, FIELD_COLUMN);
        grid->addWidget(factors.last(), row, CURVE_COLUMN);
    }
    QLabel* feedback = MakeFeedback(&dialog);
    grid->addWidget(feedback, grid->rowCount(), 0, 1, 2);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    grid->addWidget(buttons, grid->rowCount(), 0, 1, 2);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&]() {
        for (qsizetype i = 0; i < values.size(); ++i)
        {
            BiomeCurvePoint& point = curve.Points[static_cast<usize>(i)];
            if (ReadNumber(*values[i], point.Value) == false || ReadNumber(*factors[i], point.Suitability) == false)
            {
                ShowFailure(feedback,
                            QStringLiteral("Enter two finite numbers in row %1. Use a decimal point.").arg(i + 1));
                return;
            }
        }
        if (mDocument.SetRule(address.Rule, edited) == false)
        {
            ShowFailure(feedback, mDocument.GetError());
            return;
        }
        dialog.accept();
    });
    if (dialog.exec() == QDialog::Accepted)
    {
        mGraph.refresh();
    }
}

EnvironmentGraph::EnvironmentGraph(QWidget* parentOrNull, const QString& root)
    : QDialog(parentOrNull), mRoot(root), mRecipes(new QComboBox(this)), mView(new QScrollArea(this)),
      mStatus(new QLabel(this)), mSave(new QPushButton(QStringLiteral("Save"), this)),
      mUndo(new QPushButton(QStringLiteral("Undo"), this)), mRedo(new QPushButton(QStringLiteral("Redo"), this))
{
    setWindowTitle(QStringLiteral("Environment Recipe Graph[*]"));
    resize(WINDOW_WIDTH, WINDOW_HEIGHT);
    QVBoxLayout* layout = new QVBoxLayout(this);
    QHBoxLayout* actions = new QHBoxLayout;
    actions->addWidget(mRecipes, 1);
    actions->addWidget(mUndo);
    actions->addWidget(mRedo);
    actions->addWidget(mSave);
    layout->addLayout(actions);
    layout->addWidget(mView, 1);
    mStatus->setWordWrap(true);
    mStatus->setTextFormat(Qt::PlainText);
    layout->addWidget(mStatus);
    mSave->setShortcut(QKeySequence::Save);
    mUndo->setShortcut(QKeySequence::Undo);
    mRedo->setShortcut(QKeySequence::Redo);
    for (QPushButton* button : {mSave, mUndo, mRedo})
    {
        button->setAutoDefault(false);
    }
    connect(mSave, &QPushButton::clicked, this, [this]() {
        const bool isSaved = mDocument.Save();
        updateActions();
        mStatus->setText(isSaved == true ? QStringLiteral("Saved project biome sources and graph layout.")
                                         : mDocument.GetError());
    });
    connect(mUndo, &QPushButton::clicked, this, [this]() {
        if (mDocument.Undo() == true)
        {
            refresh();
        }
        else
        {
            mStatus->setText(mDocument.GetError());
        }
    });
    connect(mRedo, &QPushButton::clicked, this, [this]() {
        if (mDocument.Redo() == true)
        {
            refresh();
        }
        else
        {
            mStatus->setText(mDocument.GetError());
        }
    });
    for (const QString& path : ListProjectSources(root, BIOME_RECIPE_SUFFIX))
    {
        mRecipes->addItem(QDir(root).relativeFilePath(path), path);
    }
    connect(mRecipes, &QComboBox::activated, this, &EnvironmentGraph::openRecipe);
    updateActions();
    if (mRecipes->count() == 0)
    {
        mStatus->setText(
            QStringLiteral("Add a *.biomerecipe.json and its *.biome.json definitions to the project, then reopen."));
    }
    else
    {
        openRecipe(0);
    }
}

const EnvironmentGraphDocument& EnvironmentGraph::GetDocument() const
{
    return mDocument;
}

bool EnvironmentGraph::canLeave()
{
    return mDocument.IsModified() == false ||
           QMessageBox::warning(this,
                                QStringLiteral("Unsaved recipe changes"),
                                QStringLiteral("Discard unsaved changes to the recipe, shared definitions and layout?"),
                                QMessageBox::Discard | QMessageBox::Cancel,
                                QMessageBox::Cancel) == QMessageBox::Discard;
}

void EnvironmentGraph::reject()
{
    if (canLeave() == true)
    {
        QDialog::reject();
    }
}

void EnvironmentGraph::openRecipe(int row)
{
    if (canLeave() == false)
    {
        mRecipes->setCurrentIndex(mSelected);
        return;
    }
    if (mDocument.Open(QDir(mRoot), mRecipes->itemData(row).toString()) == false)
    {
        mStatus->setText(mRecipes->itemText(row) + QStringLiteral(" — ") + mDocument.GetError());
        mRecipes->setCurrentIndex(mSelected);
        return;
    }
    mSelected = row;
    refresh();
}

void EnvironmentGraph::updateActions()
{
    setWindowModified(mDocument.IsModified());
    mUndo->setEnabled(mDocument.CanUndo());
    mRedo->setEnabled(mDocument.CanRedo());
    mSave->setEnabled(mDocument.IsModified());
}

void EnvironmentGraph::refresh()
{
    const int x = mView->horizontalScrollBar()->value();
    const int y = mView->verticalScrollBar()->value();
    QWidget* previousOrNull = mView->takeWidget();
    if (previousOrNull != nullptr)
    {
        previousOrNull->hide();
        previousOrNull->deleteLater();
    }
    mView->setWidget(new EnvironmentCanvas(*this));
    mView->horizontalScrollBar()->setValue(x);
    mView->verticalScrollBar()->setValue(y);
    updateActions();
    mStatus->setText(QStringLiteral("Drag headers to arrange. Select a field to replace or remove it. "
                                    "Save updates the shared biome definitions used by other recipes."));
}

void OpenEnvironmentGraph(QWidget& inoutParent, const QString& root)
{
    EnvironmentGraph* dialog = new EnvironmentGraph(&inoutParent, root);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
}
} // namespace ludus::editor
