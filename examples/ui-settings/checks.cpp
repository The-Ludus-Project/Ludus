#include "panel.hpp"

#include <QApplication>
#include <QDebug>
#include <QFile>
#include <QFontMetrics>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QProcess>
#include <QSaveFile>
#include <QTemporaryDir>

namespace ludus::settings
{
namespace
{
using namespace ui;
constexpr int32 PLAYER_ARGUMENT = 1;
constexpr int32 DOCUMENT_ARGUMENT = 2;
constexpr int32 ARGUMENT_COUNT = 3;
constexpr int32 WIDE = 3440;
constexpr int32 PORTRAIT = 390;
constexpr int32 PORTRAIT_HEIGHT = 844;
constexpr int32 SAFE_X = 12;
constexpr int32 SAFE_Y = 24;
constexpr int32 PROBE_INSET = 6;
constexpr int32 SWEEP = 4;
constexpr float32 MINIMUM_CONTROL_WIDTH = 128;
constexpr int32 LABEL_PADDING = 16;
constexpr float32 EXTRA_WIDTH = 80;
constexpr float32 EXPECTED_INSET = 16;
constexpr float32 LINEAR_GREEN = 0.15592646F;
constexpr float32 LINEAR_TOLERANCE = 0.000001F;
constexpr float32 BLOCKED_WIDTH = 120;
constexpr float32 LARGE_MINIMUM = 480;
// Thanks to Alexei Boronine, "How does HSLuv work?", https://www.hsluv.org/math/.
// Reference conversion of (127.715 degrees, 100, 40), rounded to opaque sRGB for the picker trial.
constexpr int32 SHARED_GREEN = 110;
constexpr int32 LOCAL_BLUE = 99;
constexpr float64 EXPECTED_TEXT_RATIO = 6.500799;
constexpr float64 EXPECTED_RING_RATIO = 4.956770;
constexpr int32 CHANNEL_MAX = 255;
constexpr float64 WHITE_RATIO = 21;
constexpr float64 RATIO_ERROR = 0.001;
constexpr Viewport VIEW{{0, 0, DEFAULT_WIDTH, DEFAULT_HEIGHT}};
constexpr Viewport NARROW{{SAFE_X, SAFE_Y, PORTRAIT, PORTRAIT_HEIGHT}};

// Measure the rendered strings independently. The authored 128 px is a lower bound,
// and the host font can make either translated heading wider than that bound.
float32 ComputeExpectedWidth(const Document& document, usize group, usize button)
{
    const QFontMetrics metrics(GetPanelFont());
    const int32 headingWidth = metrics.horizontalAdvance(GetLabel(document.Nodes[group]));
    const int32 buttonWidth = metrics.horizontalAdvance(GetLabel(document.Nodes[button]));
    return qMax(MINIMUM_CONTROL_WIDTH, static_cast<float32>(qMax(headingWidth, buttonWidth) + LABEL_PADDING));
}

bool CheckFit(Panel& inoutPanel, const QByteArray& source)
{
    const Selection expanded{ .IsExpanded = true };
    if (inoutPanel.Reload(source, {}, NARROW) == false)
    {
        return false;
    }
    const float32 threshold = inoutPanel.GetFit().RowWidth;
    const Viewport fixed{{0, 0, threshold, DEFAULT_HEIGHT}};
    if (inoutPanel.Reload(source, {}, fixed) == false || inoutPanel.GetFit().IsStacked == true ||
        inoutPanel.GetFit().Gap != MINIMUM_GAP || inoutPanel.Reload(source, expanded, fixed) == false ||
        inoutPanel.GetFit().IsStacked == false)
    {
        return false;
    }
    const float32 translated = inoutPanel.GetFit().RowWidth;
    const float32 leading = ComputeExpectedWidth(inoutPanel.GetDocument(), FIRST_GROUP, FIRST_BUTTON);
    const float32 trailingWidth = ComputeExpectedWidth(inoutPanel.GetDocument(), LAST_GROUP, LAST_BUTTON);
    qInfo() << "Row thresholds (source, de)" << threshold << translated << "German group widths" << leading
            << trailingWidth;
    const float32 preferred = inoutPanel.GetDocument().Nodes[0].Gap;
    for (const float32 extra : {0.0F, EXTRA_WIDTH, 2 * EXTRA_WIDTH})
    {
        const float32 width = translated + extra;
        if (inoutPanel.Reload(source, expanded, {{SAFE_X, SAFE_Y, width, DEFAULT_HEIGHT}}) == false)
        {
            return false;
        }
        const Rect first = inoutPanel.GetContext().GetLayout()[FIRST_BUTTON].Bounds;
        const Rect last = inoutPanel.GetContext().GetLayout()[LAST_BUTTON].Bounds;
        const float32 spentOnGaps = extra == 0 ? 0 : 2 * (preferred - MINIMUM_GAP);
        if (first.Width != leading + extra - spentOnGaps || last.Width != trailingWidth ||
            last.X != SAFE_X + width - EXPECTED_INSET - trailingWidth)
        {
            return false;
        }
    }
    for (const int32 direction : {1, -1})
    {
        for (int32 i = -SWEEP; i <= SWEEP; ++i)
        {
            const float32 width = translated + static_cast<float32>(direction * i);
            if (inoutPanel.Reload(source, expanded, {{SAFE_X, SAFE_Y, width, DEFAULT_HEIGHT}}) == false ||
                inoutPanel.GetFit().IsStacked != (width < translated))
            {
                return false;
            }
            const LayoutBox& first = inoutPanel.GetContext().GetLayout()[FIRST_BUTTON];
            const LayoutBox& last = inoutPanel.GetContext().GetLayout()[LAST_BUTTON];
            if (first.Visible == false || last.Visible == false || first.Bounds.Width < leading ||
                last.Bounds.Width < trailingWidth || (last.Bounds.Y > first.Bounds.Y) != (width < translated) ||
                last.Bounds.X + last.Bounds.Width != SAFE_X + width - INSET ||
                inoutPanel.Route({EventKind::Activate}).Activated != HIGH ||
                inoutPanel.Route({EventKind::FocusNext}).Focused != RESET ||
                inoutPanel.Route({EventKind::Activate}).Activated != RESET ||
                inoutPanel.Route({EventKind::FocusNext}).Focused != HIGH)
            {
                return false;
            }
        }
    }
    const Viewport wide{{SAFE_X, SAFE_Y, WIDE, DEFAULT_HEIGHT}};
    if (inoutPanel.Reload(source, expanded, wide) == false ||
        inoutPanel.GetFit().Gap != inoutPanel.GetDocument().Nodes[0].Gap)
    {
        return false;
    }
    const Rect trailing = inoutPanel.GetContext().GetLayout()[LAST_BUTTON].Bounds;
    if (trailing.Width != trailingWidth ||
        trailing.X + trailing.Width != SAFE_X + inoutPanel.GetDocument().Nodes[0].Bounds.Width - INSET)
    {
        return false;
    }
    for (const int32 scale : {1, 2})
    {
        if (inoutPanel.Reload(source, expanded, NARROW) == false)
        {
            return false;
        }
        QImage image((PORTRAIT + SAFE_X) * scale, (PORTRAIT_HEIGHT + SAFE_Y) * scale, QImage::Format_RGBA8888);
        image.setDevicePixelRatio(scale);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        inoutPanel.Draw(painter);
        painter.end();
        const QString capture = qEnvironmentVariable("LUDUS_SETTINGS_CAPTURE");
        if (scale == 2 && capture.isEmpty() == false && image.save(capture) == false)
        {
            return false;
        }
        const Rect bounds = inoutPanel.GetContext().GetLayout()[LAST_BUTTON].Bounds;
        const QColor pixel = image.pixelColor((static_cast<int32>(bounds.X) + PROBE_INSET) * scale,
                                              (static_cast<int32>(bounds.Y) + PROBE_INSET) * scale);
        if (pixel != QColor(0, SHARED_GREEN, 0) || image.pixelColor(0, 0).alpha() != 0)
        {
            return false;
        }
    }
    return true;
}

QByteArray ReplaceNode(const QByteArray& source, usize index, const QString& key, const QJsonValue& value)
{
    QJsonObject root = QJsonDocument::fromJson(source).object();
    QJsonArray nodes = root.value(QStringLiteral("nodes")).toArray();
    const qsizetype position = static_cast<qsizetype>(index);
    QJsonObject node = nodes.at(position).toObject();
    node.insert(key, value);
    nodes.replace(position, node);
    root.insert(QStringLiteral("nodes"), nodes);
    return QJsonDocument(root).toJson();
}

bool CheckRejected(Panel& inoutPanel, const QByteArray& source)
{
    const Selection expanded{ .IsExpanded = true };
    const QString snapshot = inoutPanel.Inspect();
    for (const QByteArray& bad :
         {ReplaceNode(source, FIRST_BUTTON, QStringLiteral("parent"), 0),
          ReplaceNode(source, FIRST_BUTTON, QStringLiteral("id"), 1),
          ReplaceNode(source, LAST_BUTTON, QStringLiteral("label"), QStringLiteral("high")),
          ReplaceNode(source, FIRST_BUTTON, QStringLiteral("minimum"), LARGE_MINIMUM),
          ReplaceNode(source, 0, QStringLiteral("bounds"), QJsonArray{0, 0, BLOCKED_WIDTH, DEFAULT_HEIGHT})})
    {
        if (inoutPanel.Reload(bad, expanded, NARROW) == true || inoutPanel.GetError().isEmpty() == true ||
            inoutPanel.Inspect() != snapshot || inoutPanel.Route({EventKind::Activate}).Activated != HIGH)
        {
            return false;
        }
    }
    const QByteArray disabled = ReplaceNode(source, FIRST_BUTTON, QStringLiteral("enabled"), false);
    return inoutPanel.Reload(source, expanded, NARROW) == true && inoutPanel.GetError().isEmpty() == true &&
           inoutPanel.Reload(disabled, {}, VIEW) == true &&
           inoutPanel.GetContext().GetSemanticNodes()[FIRST_BUTTON].IsEnabled == false &&
           inoutPanel.Route({EventKind::FocusNext}).Focused == RESET &&
           inoutPanel.Route({EventKind::Activate}).Activated == RESET;
}

bool CheckCapture(const QByteArray& source)
{
    Panel panel;
    if (panel.Reload(source, {}, VIEW) == false)
    {
        return false;
    }
    Context live;
    if (live.TryInitialize(MAX_DOCUMENT_NODES) != Status::Ok)
    {
        return false;
    }
    const Document& accepted = panel.GetDocument();
    const Rect bounds = panel.GetContext().GetLayout()[FIRST_BUTTON].Bounds;
    const Event down{EventKind::PointerDown, bounds.X + PROBE_INSET, bounds.Y + PROBE_INSET, 1};
    const Event up{EventKind::PointerUp, down.X, down.Y, 1};
    DocumentDiagnostic error;
    for (const bool isMoved : {true, false})
    {
        if (PublishDocument(live, accepted, VIEW, error) != Status::Ok || live.Route(down).Consumed == false)
        {
            return false;
        }
        Document revision = accepted;
        revision.Nodes[LAST_GROUP].Bounds = accepted.Nodes[FIRST_GROUP].Bounds;
        if (isMoved == true)
        {
            revision.Nodes[FIRST_GROUP].Bounds = accepted.Nodes[LAST_GROUP].Bounds;
        }
        if (PublishDocument(live, revision, VIEW, error) != Status::Ok)
        {
            return false;
        }
        const InputResult release = live.Route(up);
        if (release.Consumed == false || release.Activated != (isMoved == true ? 0 : HIGH) ||
            live.Route(down).Consumed == false || live.Route(up).Activated != RESET)
        {
            return false;
        }
        qInfo() << "Capture moved" << isMoved << "release" << release.Activated << "fresh" << RESET;
    }
    return true;
}

QColor SampleButton(const Panel& panel, usize button)
{
    QImage image(DEFAULT_WIDTH, DEFAULT_HEIGHT, QImage::Format_RGBA8888);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    panel.Draw(painter);
    painter.end();
    const Rect bounds = panel.GetContext().GetLayout()[button].Bounds;
    return image.pixelColor(static_cast<int32>(bounds.X) + PROBE_INSET, static_cast<int32>(bounds.Y) + PROBE_INSET);
}

// A press on a button that already has focus must be visible, and must end with its gesture.
bool CheckHeld(const QByteArray& source)
{
    Panel panel;
    for (const bool isHigh : {false, true})
    {
        if (panel.Reload(source, { .IsHigh = isHigh }, VIEW) == false || panel.GetContext().GetFocused() != HIGH)
        {
            return false;
        }
        const Rect bounds = panel.GetContext().GetLayout()[FIRST_BUTTON].Bounds;
        const Event down{EventKind::PointerDown, bounds.X + PROBE_INSET, bounds.Y + PROBE_INSET, 1};
        const QColor held = EncodeColor(panel.GetDocument().Theme.Text);
        const QColor resting = SampleButton(panel, FIRST_BUTTON);
        const QColor other = SampleButton(panel, LAST_BUTTON);
        for (const EventKind ending : {EventKind::PointerUp, EventKind::PointerCancel, EventKind::FocusLost})
        {
            if (panel.Route(down).Activated != 0 || SampleButton(panel, FIRST_BUTTON).rgba() != held.rgba() ||
                SampleButton(panel, LAST_BUTTON) != other ||
                panel.Route({ending, down.X, down.Y, 1}).Activated != (ending == EventKind::PointerUp ? HIGH : 0) ||
                SampleButton(panel, FIRST_BUTTON) != resting)
            {
                return false;
            }
        }
        qInfo() << "Held fill" << held << "resting" << resting;
    }
    return true;
}

bool CheckSource(const QByteArray& source, const QString& path)
{
    Panel panel;
    if (panel.Reload(source, {}, VIEW) == false)
    {
        return false;
    }
    const Document original = panel.GetDocument();
    QJsonObject root = QJsonDocument::fromJson(source).object();
    QJsonObject words = root.value(QStringLiteral("source")).toObject();
    words.insert(QStringLiteral("apply"), QStringLiteral("Choose"));
    root.insert(QStringLiteral("source"), words);
    QJsonObject themes = root.value(QStringLiteral("themes")).toObject();
    QJsonObject theme = themes.value(QStringLiteral("harbor")).toObject();
    theme.insert(QStringLiteral("normal"), QJsonArray{0, SHARED_GREEN, 0});
    theme.insert(QStringLiteral("focused"), QJsonArray{CHANNEL_MAX, CHANNEL_MAX, CHANNEL_MAX});
    themes.insert(QStringLiteral("harbor"), theme);
    root.insert(QStringLiteral("themes"), themes);
    const QByteArray draft = QJsonDocument(root).toJson();
    Panel preview;
    if (preview.Reload(draft, {}, VIEW) == false || panel.GetDocument().Theme.Normal.R != original.Theme.Normal.R)
    {
        return false;
    }
    const Document& candidate = preview.GetDocument();
    if (MeasureContrast(candidate.Theme.Text, candidate.Nodes[FIRST_BUTTON].Focused) != 1 ||
        MeasureContrast(candidate.Theme.Text, candidate.Nodes[LAST_BUTTON].Focused) < TEXT_TARGET ||
        candidate.Nodes[LAST_BUTTON].Focused.R != original.Nodes[LAST_BUTTON].Focused.R ||
        MeasureContrast(candidate.Theme.Text, candidate.Theme.Normal) < TEXT_TARGET ||
        qAbs(MeasureContrast(candidate.Theme.Text, candidate.Theme.Normal) - EXPECTED_TEXT_RATIO) > RATIO_ERROR ||
        qAbs(MeasureContrast(candidate.Theme.Ring, candidate.Theme.Normal) - EXPECTED_RING_RATIO) > RATIO_ERROR)
    {
        return false;
    }
    theme.insert(QStringLiteral("focused"), QJsonArray{0, 0, 0});
    themes.insert(QStringLiteral("harbor"), theme);
    root.insert(QStringLiteral("themes"), themes);
    const QByteArray repaired =
        ReplaceNode(QJsonDocument(root).toJson(), FIRST_BUTTON, QStringLiteral("asset"), QStringLiteral(""));
    const QByteArray revision =
        ReplaceNode(repaired, LAST_BUTTON, QStringLiteral("focused"), QJsonArray{0, 0, LOCAL_BLUE});
    QSaveFile output(path);
    if (output.open(QIODevice::WriteOnly) == false || output.write(revision) != revision.size() ||
        output.commit() == false)
    {
        return false;
    }
    QFile reopened(path);
    if (reopened.open(QIODevice::ReadOnly) == false || panel.Reload(reopened.readAll(), {}, VIEW) == false)
    {
        return false;
    }
    const Document& live = panel.GetDocument();
    const DocumentNode& high = live.Nodes[FIRST_BUTTON];
    const DocumentNode& reset = live.Nodes[LAST_BUTTON];
    const foundation::BorrowedView<const SemanticNode> semantic = panel.GetContext().GetSemanticNodes();
    if (high.Id != HIGH || reset.Id != RESET || high.Label.GetView() != "Choose" || reset.Label.GetView() != "Choose" ||
        high.Asset.IsEmpty() == false || semantic[FIRST_BUTTON].Parent != live.Nodes[FIRST_GROUP].Id ||
        semantic[LAST_BUTTON].Parent != live.Nodes[LAST_GROUP].Id || reset.Focused.R != 0 || live.Theme.Normal.R != 0 ||
        live.Theme.Normal.B != 0 || live.Theme.Normal.A != 1 ||
        qAbs(live.Theme.Normal.G - LINEAR_GREEN) > LINEAR_TOLERANCE ||
        ResolveFill(live.Theme, high, true, false).G != ResolveFill(live.Theme, reset, true, false).G ||
        MeasureContrast(live.Theme.Text, high.Focused) < WHITE_RATIO - RATIO_ERROR ||
        MeasureContrast(live.Theme.Ring, high.Focused) < RING_TARGET)
    {
        return false;
    }
    // Exercise content wider than the authored minimum even on hosts with narrow fonts.
    QJsonObject wideRoot = QJsonDocument::fromJson(revision).object();
    QJsonObject translations = wideRoot.value(QStringLiteral("translations")).toObject();
    QJsonObject german = translations.value(QStringLiteral("de")).toObject();
    german.insert(QStringLiteral("high"), QStringLiteral("Hoher Kontrast aktiviert"));
    german.insert(QStringLiteral("reset"), QStringLiteral("Zum Standard zurück"));
    translations.insert(QStringLiteral("de"), german);
    wideRoot.insert(QStringLiteral("translations"), translations);
    if (CheckFit(panel, QJsonDocument(wideRoot).toJson()) == false || CheckFit(panel, revision) == false)
    {
        qCritical() << "Settings fit or pixel mismatch" << panel.GetError() << panel.Inspect();
        return false;
    }
    if (CheckRejected(panel, revision) == false)
    {
        qCritical() << "Settings rollback or disabled routing mismatch" << panel.GetError() << panel.Inspect();
        return false;
    }
    if (CheckHeld(source) == false)
    {
        qCritical() << "Settings held button mismatch";
        return false;
    }
    if (CheckCapture(revision) == false)
    {
        qCritical() << "Settings pointer routing mismatch";
        return false;
    }
    return true;
}
} // namespace
} // namespace ludus::settings

int main(int argumentCount, char** arguments)
{
    QApplication application(argumentCount, arguments);
    using namespace ludus::settings;
    const QStringList options = QApplication::arguments();
    if (options.size() != ARGUMENT_COUNT)
    {
        return 1;
    }
    QTemporaryDir directory;
    QFile fixture(options.at(DOCUMENT_ARGUMENT));
    const QString saved = directory.filePath(QStringLiteral("saved.ui.json"));
    if (directory.isValid() == false || fixture.open(QIODevice::ReadOnly) == false ||
        CheckSource(fixture.readAll(), saved) == false)
    {
        qCritical() << "Settings round trip failed";
        return 1;
    }
    // The enable process checks the fresh default before the first key.
    const QString profile = directory.filePath(QStringLiteral("player.ini"));
    for (const QString& step : {QStringLiteral("enable"), QStringLiteral("reset"), QStringLiteral("fresh")})
    {
        if (QProcess::execute(options.at(PLAYER_ARGUMENT), {saved, profile, step}) != 0)
        {
            qCritical() << "Keyboard profile journey failed" << step;
            return 1;
        }
    }
    // A new player follows the system's high contrast until they choose. The next process keeps their choice.
    const QString systemProfile = directory.filePath(QStringLiteral("system.ini"));
    for (const QString& step : {QStringLiteral("system"), QStringLiteral("system-kept")})
    {
        if (QProcess::execute(options.at(PLAYER_ARGUMENT), {saved, systemProfile, step}) != 0)
        {
            qCritical() << "System contrast journey failed" << step;
            return 1;
        }
    }
    return 0;
}
