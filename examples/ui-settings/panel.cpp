#include "panel.hpp"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QFontMetrics>
#include <QPainter>

namespace ludus::settings
{
namespace
{
using foundation::math::Max;
using foundation::math::Min;
using namespace ui;
constexpr foundation::StaticArray<WidgetId, 2> ACTIONS{{HIGH, RESET}};
constexpr int32 FONT_PIXELS = 15;
constexpr float32 TITLE_HEIGHT = 36;
constexpr float32 HEADING_HEIGHT = 28;
constexpr float32 ACTION_HEIGHT = 44;
constexpr float32 GROUP_HEIGHT = HEADING_HEIGHT + ACTION_HEIGHT;
constexpr float64 FOCUS_WIDTH = 3;
constexpr float32 LABEL_MARGIN = 8;
constexpr usize LABEL = 1;
constexpr usize VARIANT_BYTES = sizeof("contrast") - 1;
constexpr usize LOCALE_BYTES = sizeof("de") - 1;
constexpr float64 RED_WEIGHT = 0.2126;
constexpr float64 GREEN_WEIGHT = 0.7152;
constexpr float64 BLUE_WEIGHT = 0.0722;
constexpr float64 FLARE = 0.05;

QString DescribeError(const DocumentDiagnostic& error)
{
    QString result = QString::fromUtf8(error.Repair);
    if (error.Index != kRoot)
    {
        result.prepend(QStringLiteral("nodes[%1] (id %2)  ").arg(error.Index).arg(error.Id));
    }
    if (error.Offset != kRoot)
    {
        result.prepend(QStringLiteral("Byte %1  ").arg(error.Offset));
    }
    return result;
}

bool IsPanel(const Document& document)
{
    const foundation::StaticArray<DocumentNode, MAX_DOCUMENT_NODES>& nodes = document.Nodes;
    if (document.Count != PANEL_SIZE || nodes[0].Kind != Role::Group || nodes[0].Parent != kRoot ||
        nodes[LABEL].Kind != Role::Text || nodes[LABEL].Parent != 0)
    {
        return false;
    }
    for (const usize index : {FIRST_BUTTON, LAST_BUTTON})
    {
        const DocumentNode& node = nodes[index];
        if (node.Kind != Role::Button || node.Parent != index - 1 || nodes[index - 1].Kind != Role::Group ||
            nodes[index - 1].Parent != 0 || node.LabelKey.GetView() != "apply" ||
            nodes[index - 1].LabelKey.GetView() != (node.Id == HIGH ? "high" : "reset") ||
            (node.Asset.IsEmpty() == false && node.Asset.GetView() != "contrast" && node.Asset.GetView() != "reset"))
        {
            return false;
        }
    }
    return true;
}

float32 MeasureWidth(const QFontMetrics& metrics, const DocumentNode& node)
{
    const QString label = GetLabel(node);
    return Max(node.Minimum, static_cast<float32>(metrics.horizontalAdvance(label)) + 2 * LABEL_MARGIN);
}

float32 MeasureGroup(const Document& document, usize button, const QFontMetrics& metrics)
{
    return Max(MeasureWidth(metrics, document.Nodes[button - 1]), MeasureWidth(metrics, document.Nodes[button]));
}

QString Arrange(Document& inoutDocument, Viewport viewport, Fit& outFit)
{
    if (IsPanel(inoutDocument) == false)
    {
        return QStringLiteral("Use a panel group, prompt text and two group/button pairs. Bind high/101 and reset/102 "
                              "to apply. Use contrast, reset or an empty asset.");
    }
    DocumentNode& panel = inoutDocument.Nodes[0];
    DocumentNode& label = inoutDocument.Nodes[LABEL];
    DocumentNode& first = inoutDocument.Nodes[FIRST_GROUP];
    DocumentNode& last = inoutDocument.Nodes[LAST_GROUP];
    const QFontMetrics metrics(GetPanelFont());
    const float32 available = Min(panel.Bounds.Width, viewport.Bounds.Width);
    const float32 text = MeasureWidth(metrics, label);
    const float32 leading = MeasureGroup(inoutDocument, FIRST_BUTTON, metrics);
    const float32 trailing = MeasureGroup(inoutDocument, LAST_BUTTON, metrics);
    const float32 title = MeasureWidth(metrics, panel);
    const float32 row = text + leading + trailing + 2 * MINIMUM_GAP + 2 * INSET;
    const float32 required = Max(panel.Minimum, Max(Max(title, text), Max(leading, trailing)) + 2 * INSET);
    const bool isStacked = available < row;
    const float32 height = 2 * INSET + TITLE_HEIGHT +
                           (isStacked == true ? label.Bounds.Height + 2 * (GROUP_HEIGHT + MINIMUM_GAP)
                                              : Max(GROUP_HEIGHT, label.Bounds.Height));
    if (available < required)
    {
        return QStringLiteral("Group %1 → actions %2 and %3 need %4 logical px, have %5. "
                              "Viewport %6, nodes[0].bounds width %7, panel minimum %8, measured prompt %9, "
                              "nodes[3].minimum %10, nodes[5].minimum %11, insets %12. %13")
            .arg(panel.Id)
            .arg(inoutDocument.Nodes[FIRST_BUTTON].Id)
            .arg(inoutDocument.Nodes[LAST_BUTTON].Id)
            .arg(static_cast<float64>(required))
            .arg(static_cast<float64>(available))
            .arg(static_cast<float64>(viewport.Bounds.Width))
            .arg(static_cast<float64>(panel.Bounds.Width))
            .arg(static_cast<float64>(panel.Minimum))
            .arg(static_cast<float64>(text))
            .arg(static_cast<float64>(inoutDocument.Nodes[FIRST_BUTTON].Minimum))
            .arg(static_cast<float64>(inoutDocument.Nodes[LAST_BUTTON].Minimum))
            .arg(static_cast<float64>(2 * INSET))
            .arg(panel.Bounds.Width < viewport.Bounds.Width
                     ? QStringLiteral("Increase the parent width or shorten its content.")
                     : QStringLiteral("Widen the viewport, shorten the label or reduce the blocking minimum."));
    }
    if (Min(viewport.Bounds.Height, panel.Bounds.Height) < height || label.Bounds.Height < metrics.height() ||
        metrics.height() > HEADING_HEIGHT)
    {
        return QStringLiteral("Group %1 needs %2 logical px height, has %3. Increase panel or viewport height and "
                              "allow %4 px for the prompt.")
            .arg(panel.Id)
            .arg(static_cast<float64>(height))
            .arg(static_cast<float64>(Min(viewport.Bounds.Height, panel.Bounds.Height)))
            .arg(metrics.height());
    }
    const float32 gap =
        isStacked == true ? MINIMUM_GAP : Min(Max(MINIMUM_GAP, panel.Gap), MINIMUM_GAP + (available - row) / 2);
    outFit = { .RowWidth = row, .RequiredWidth = required, .Gap = gap, .IsStacked = isStacked };
    const float32 top = INSET + TITLE_HEIGHT;
    const float32 content = available - 2 * INSET;
    panel.Bounds = {0, 0, available, height};
    label.Bounds = {INSET, top, text, label.Bounds.Height};
    if (isStacked == true)
    {
        first.Bounds = {INSET, top + label.Bounds.Height + gap, content, GROUP_HEIGHT};
        last.Bounds = {INSET, first.Bounds.Y + GROUP_HEIGHT + gap, content, GROUP_HEIGHT};
    }
    else
    {
        first.Bounds = {INSET + text + gap, top, content - text - trailing - 2 * gap, GROUP_HEIGHT};
        last.Bounds = {available - INSET - trailing, top, trailing, GROUP_HEIGHT};
    }
    for (const usize index : {FIRST_BUTTON, LAST_BUTTON})
    {
        inoutDocument.Nodes[index].Bounds = {0,
                                             HEADING_HEIGHT,
                                             inoutDocument.Nodes[index - 1].Bounds.Width,
                                             ACTION_HEIGHT};
    }
    return {};
}

QRectF GetRectangle(Rect bounds)
{
    return {static_cast<float64>(bounds.X),
            static_cast<float64>(bounds.Y),
            static_cast<float64>(bounds.Width),
            static_cast<float64>(bounds.Height)};
}
} // namespace

QColor EncodeColor(ui::Color color)
{
    using foundation::math::EncodeSrgb;
    return QColor::fromRgbF(EncodeSrgb(color.R), EncodeSrgb(color.G), EncodeSrgb(color.B), color.A);
}

// Thanks to W3C, WCAG 2.2, glossary entries "relative luminance" and "contrast ratio"
// https://www.w3.org/TR/WCAG22/#dfn-contrast-ratio . This fixture uses opaque fills only.
float64 MeasureContrast(ui::Color foreground, ui::Color background) noexcept
{
    const auto measure = [](ui::Color color) {
        return RED_WEIGHT * static_cast<float64>(color.R) + GREEN_WEIGHT * static_cast<float64>(color.G) +
               BLUE_WEIGHT * static_cast<float64>(color.B) + FLARE;
    };
    const float64 first = measure(foreground);
    const float64 second = measure(background);
    return Max(first, second) / Min(first, second);
}

QFont GetPanelFont()
{
    QFont font;
    font.setPixelSize(FONT_PIXELS);
    return font;
}

QString GetLabel(const ui::DocumentNode& node)
{
    QString label = QString::fromUtf8(node.Label.GetData(), static_cast<qsizetype>(node.Label.GetSize()));
    if (node.Asset.IsEmpty() == false)
    {
        label.prepend(node.Asset.GetView() == "contrast" ? QStringLiteral("◐  ") : QStringLiteral("↺  "));
    }
    return label;
}

Panel::Panel(QWidget* parentOrNull) : QWidget(parentOrNull)
{
    mIsReady = mContext.TryInitialize(ui::MAX_DOCUMENT_NODES) == ui::Status::Ok;
}

bool Panel::Reload(const QByteArray& source, Selection selection, ui::Viewport viewport)
{
    if (mIsReady == false)
    {
        mError = QStringLiteral("Could not allocate a UI context. Free memory and reopen the panel.");
        return false;
    }
    ui::Document candidate;
    ui::DocumentDiagnostic diagnostic;
    ui::DocumentBindings bindings{ .Actions = ACTIONS };
    if (selection.IsHigh == true)
    {
        bindings.Variant = {"contrast", VARIANT_BYTES};
    }
    if (selection.IsExpanded == true)
    {
        bindings.Locale = {"de", LOCALE_BYTES};
    }
    if (ui::ReadDocument({source.constData(), static_cast<usize>(source.size())}, bindings, candidate, diagnostic) !=
        ui::Status::Ok)
    {
        mError = DescribeError(diagnostic);
        return false;
    }
    Fit fit;
    mError = Arrange(candidate, viewport, fit);
    if (mError.isEmpty() == false)
    {
        return false;
    }
    if (ui::PublishDocument(mContext, candidate, viewport, diagnostic) != ui::Status::Ok)
    {
        mError = DescribeError(diagnostic);
        return false;
    }
    mFit = fit;
    mDocument = candidate;
    if (mContext.GetFocused() == 0)
    {
        (void)mContext.Route({ui::EventKind::FocusNext});
    }
    update();
    return true;
}

ui::InputResult Panel::Route(ui::Event event)
{
    const ui::InputResult result = mContext.Route(event);
    update();
    return result;
}

QString Panel::Inspect() const
{
    QString result =
        QStringLiteral("%1   %2   Row threshold %3 px   Gap %4 px   End inset %5 px   First action grows in row\n")
            .arg(QString::fromUtf8(mDocument.Variant.GetData()))
            .arg(mFit.IsStacked == true ? QStringLiteral("Stack") : QStringLiteral("Row"))
            .arg(static_cast<float64>(mFit.RowWidth))
            .arg(static_cast<float64>(mFit.Gap))
            .arg(static_cast<float64>(INSET));
    const foundation::BorrowedView<const ui::SemanticNode> semantics = mContext.GetSemanticNodes();
    for (usize i = 0; i < semantics.GetSize(); ++i)
    {
        const ui::SemanticNode& node = semantics[i];
        result += QStringLiteral("nodes[%1]  #%2  %3  parent #%4   (%5, %6)  %7 × %8")
                      .arg(i)
                      .arg(node.Id)
                      .arg(QString::fromUtf8(node.Name.GetDataOrNull(), static_cast<qsizetype>(node.Name.GetSize())))
                      .arg(node.Parent)
                      .arg(static_cast<float64>(node.Bounds.X))
                      .arg(static_cast<float64>(node.Bounds.Y))
                      .arg(static_cast<float64>(node.Bounds.Width))
                      .arg(static_cast<float64>(node.Bounds.Height));
        if (node.SemanticRole == ui::Role::Button)
        {
            result += QStringLiteral("   action %1  %2   focused from %3")
                          .arg(node.Id)
                          .arg(node.IsEnabled == true ? QStringLiteral("enabled") : QStringLiteral("disabled"))
                          .arg(mDocument.Nodes[i].HasFocusOverride == true ? QStringLiteral("local")
                                                                           : QStringLiteral("theme"));
        }
        result += QLatin1Char('\n');
    }
    return result;
}

const ui::Document& Panel::GetDocument() const noexcept
{
    return mDocument;
}
const ui::Context& Panel::GetContext() const noexcept
{
    return mContext;
}
const Fit& Panel::GetFit() const noexcept
{
    return mFit;
}
QString Panel::GetError() const
{
    return mError;
}

void Panel::Draw(QPainter& inoutPainter) const
{
    inoutPainter.setFont(GetPanelFont());
    const ui::DocumentTheme& theme = mDocument.Theme;
    for (usize i = 0; i < mDocument.Count; ++i)
    {
        const ui::DocumentNode& node = mDocument.Nodes[i];
        const ui::LayoutBox& box = mContext.GetLayout()[i];
        const bool isFocused = mContext.GetFocused() == node.Id;
        // Show the press itself, before the release applies it: a held button swaps its fill and label colors, which
        // keeps their contrast in every theme. Thanks to Design Spells, "Heart animation when liking posts on X"
        // (Spell 026, https://designspells.com/spells/heart-animation-when-liking-posts-on-x), whose button changes in
        // the frame of the click. Its burst and rolling count are left out.
        const bool isHeld = mContext.GetHeld() == node.Id;
        const QColor resting = EncodeColor(ui::ResolveFill(theme, node, box.Enabled, isFocused));
        const QColor label = EncodeColor(theme.Text);
        const QRectF bounds = GetRectangle(box.Bounds);
        inoutPainter.save();
        inoutPainter.setClipRect(GetRectangle(box.Clip), Qt::IntersectClip);
        inoutPainter.fillRect(bounds, isHeld == true ? label : resting);
        inoutPainter.setPen(EncodeColor(theme.Text));
        if (node.Kind == ui::Role::Button)
        {
            const float64 width = isFocused == true ? FOCUS_WIDTH : 1;
            const float64 inset = width / 2;
            QPen pen(EncodeColor(isFocused == true ? theme.Ring : theme.Text));
            pen.setWidthF(width);
            if (box.Enabled == false)
            {
                pen.setStyle(Qt::DashLine);
            }
            inoutPainter.setPen(pen);
            inoutPainter.drawRect(bounds.adjusted(inset, inset, -inset, -inset));
            inoutPainter.setPen(isHeld == true ? resting : label);
            inoutPainter.drawText(bounds, Qt::AlignCenter, GetLabel(node));
        }
        else
        {
            QRectF text = bounds;
            if (node.Kind == ui::Role::Group)
            {
                text.setHeight(static_cast<float64>(i == 0 ? TITLE_HEIGHT : HEADING_HEIGHT));
            }
            inoutPainter.drawText(
                text.adjusted(static_cast<float64>(LABEL_MARGIN), 0, -static_cast<float64>(LABEL_MARGIN), 0),
                Qt::AlignLeft | Qt::AlignVCenter,
                GetLabel(node));
        }
        inoutPainter.restore();
    }
}

void Panel::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    Draw(painter);
}
} // namespace ludus::settings
