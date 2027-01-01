#include "scroll_headers.hpp"

#include <QApplication>
#include <QDir>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWheelEvent>
#include <QWidget>

namespace
{
using namespace trials;
constexpr int INITIAL_WIDTH = 840;
constexpr int INITIAL_HEIGHT = 448;
constexpr int MIN_WIDTH = 680;
constexpr int MIN_HEIGHT = 320;
constexpr int MAX_HEIGHT = 960;
constexpr int FOOTER = 42;
constexpr int TITLE = 22;
constexpr int BODY = 14;
constexpr int CAPTION = 12;
constexpr int GUTTER = 8;
constexpr int RADIUS = 9;
constexpr float32 WHEEL_UNITS = 120;
constexpr float32 WHEEL_STEP = 40;
constexpr float64 ROW_LABEL_WIDTH = 60;
constexpr float64 TEXT_HEIGHT = 30;
constexpr float32 HALF_PROGRESS = 0.5f;
constexpr usize ITEM_COUNT = 6;
constexpr ludus::foundation::StaticArray<const char*, ITEM_COUNT> ITEMS{"Beacon",
                                                                        "Compass",
                                                                        "Fuel cell",
                                                                        "Med kit",
                                                                        "Radio",
                                                                        "Scanner"};
constexpr ludus::foundation::StaticArray<const char*, ITEM_COUNT> SKILLS{"Navigation",
                                                                         "Field repair",
                                                                         "Tracking",
                                                                         "Medicine",
                                                                         "Comms",
                                                                         "Surveying"};

QRectF ToRectangle(Rect bounds)
{
    return {static_cast<float64>(bounds.X),
            static_cast<float64>(bounds.Y),
            static_cast<float64>(bounds.Width),
            static_cast<float64>(bounds.Height)};
}

void DrawText(QPainter& inoutPainter,
              QRectF bounds,
              const QString& text,
              int size,
              const QColor& color,
              Qt::Alignment alignment = Qt::AlignLeft)
{
    QFont font = inoutPainter.font();
    font.setPixelSize(size);
    font.setWeight(size == TITLE ? QFont::Bold : QFont::Medium);
    inoutPainter.setFont(font);
    inoutPainter.setPen(color);
    inoutPainter.drawText(bounds, static_cast<int>(Qt::AlignVCenter | alignment), text);
}

// Draw an original pilot badge in a fixed design space so the portrait scales as one unit.
void DrawPilot(QPainter& inoutPainter, QRectF bounds)
{
    constexpr int SIZE = 100;
    constexpr QRect HELMET{17, 12, 66, 70};
    constexpr QRect VISOR{22, 29, 56, 42};
    constexpr QRect REFLECTION{30, 36, 23, 6};
    constexpr QRect SUIT{9, 75, 82, 52};
    constexpr QRect EARPIECE{10, 40, 10, 21};
    constexpr QRect COLLAR{34, 74, 32, 10};
    constexpr int CORNER = 4;
    inoutPainter.save();
    inoutPainter.translate(bounds.topLeft());
    inoutPainter.scale(bounds.width() / SIZE, bounds.height() / SIZE);
    QPainterPath circle;
    circle.addEllipse(QRect(0, 0, SIZE, SIZE));
    inoutPainter.setClipPath(circle, Qt::IntersectClip);
    inoutPainter.setPen(Qt::NoPen);
    inoutPainter.fillPath(circle, QColor("#ffb46e"));
    inoutPainter.setBrush(QColor("#cb593c"));
    inoutPainter.drawEllipse(SUIT);
    inoutPainter.setBrush(QColor("#153542"));
    inoutPainter.drawRoundedRect(COLLAR, CORNER, CORNER);
    inoutPainter.drawRoundedRect(EARPIECE, CORNER, CORNER);
    inoutPainter.drawRoundedRect(EARPIECE.translated(SIZE - 2 * EARPIECE.x() - EARPIECE.width(), 0), CORNER, CORNER);
    inoutPainter.setBrush(QColor("#f9edce"));
    inoutPainter.drawEllipse(HELMET);
    inoutPainter.setBrush(QColor("#173648"));
    inoutPainter.drawRoundedRect(VISOR, RADIUS * 2, RADIUS * 2);
    inoutPainter.setBrush(QColor("#88d9db"));
    inoutPainter.drawRoundedRect(REFLECTION, CORNER, CORNER);
    inoutPainter.restore();
}

void DrawRows(QPainter& inoutPainter, const VirtualList& list, QRectF area, bool isInventory, bool isDescending)
{
    inoutPainter.save();
    inoutPainter.setClipRect(area, Qt::IntersectClip);
    for (const VisibleSlot& slot : list.GetVisibleSlots())
    {
        const QRectF row = ToRectangle(slot.Bounds).translated(area.topLeft());
        inoutPainter.fillRect(row, QColor("#1e2b3a"));
        const usize index = isDescending == true ? TOTAL_ROWS - slot.RowIndex - 1 : slot.RowIndex;
        const char* label = (isInventory == true ? ITEMS : SKILLS)[index % ITEM_COUNT];
        DrawText(inoutPainter,
                 row.adjusted(INSET, 0, -ROW_LABEL_WIDTH, 0),
                 QString::fromUtf8(label),
                 BODY,
                 QColor("#e6edf7"));
        DrawText(inoutPainter,
                 row.adjusted(0, 0, -INSET, 0),
                 QString::number(index + 1),
                 CAPTION,
                 QColor("#a9bcd1"),
                 Qt::AlignRight);
    }
    inoutPainter.restore();
}

void DrawProfile(QPainter& inoutPainter, const HeaderScreen& screen, QRectF area)
{
    const float64 size = static_cast<float64>(PORTRAIT_SIZE * screen.Character.PortraitScale);
    DrawPilot(inoutPainter, QRectF(area.left() + INSET, area.top() + INSET, size, size));
    const QRectF label(area.left() + size + 2 * INSET,
                       area.top() + static_cast<float64>(screen.GetProfileHeight()) * 0.5 - TEXT_HEIGHT,
                       area.width() - size - 2 * INSET,
                       TEXT_HEIGHT);
    inoutPainter.setOpacity(static_cast<float64>(screen.Character.NameOpacity));
    DrawText(inoutPainter, label, "Mira Chen", TITLE, QColor("#f9edce"));
    inoutPainter.setOpacity(1);
    DrawText(inoutPainter, label.translated(0, TEXT_HEIGHT), "PILOT   /   LEVEL 12", CAPTION, QColor("#ffb46e"));
    DrawRows(inoutPainter,
             screen.Profile,
             area.adjusted(0, static_cast<float64>(screen.GetProfileHeight()), 0, 0),
             false,
             false);
}

void DrawInventory(QPainter& inoutPainter, const HeaderScreen& screen, QRectF area, bool hasDetails, bool isDescending)
{
    const QRectF title = QRectF(area.left() + INSET, area.top(), area.width() - 2 * INSET, COMPACT_HEIGHT);
    DrawText(inoutPainter, title, "Inventory", TITLE, QColor("#e6edf7"));
    DrawText(inoutPainter, title, "1,024 / 1,200 slots", BODY, QColor("#83e1c1"), Qt::AlignRight);
    const QRectF summary(title.left(),
                         area.top() + COMPACT_HEIGHT,
                         title.width() - static_cast<float64>(BUTTON_WIDTH),
                         BUTTON_HEIGHT);
    const QRectF bar(area.left(), area.top() + static_cast<float64>(screen.Items.Height), area.width(), BUTTON_HEIGHT);
    inoutPainter.save();
    inoutPainter.setClipRect(QRectF(area.topLeft(), QSizeF(area.width(), static_cast<float64>(screen.Items.Height))),
                             Qt::IntersectClip);
    inoutPainter.setOpacity(static_cast<float64>(screen.Items.SummaryOpacity));
    DrawText(inoutPainter,
             summary,
             hasDetails == true ? "6 types  /  176 free slots" : "Field equipment",
             BODY,
             QColor("#c2d6e8"));
    inoutPainter.restore();
    DrawText(inoutPainter, bar.adjusted(INSET, 0, 0, 0), "ITEMS   /   BY NUMBER", CAPTION, QColor("#a9bcd1"));
    for (const LayoutBox& box : screen.Actions.GetLayout())
    {
        if (box.Visible == false || box.SemanticRole != Role::Button)
        {
            continue;
        }
        inoutPainter.save();
        inoutPainter.setClipRect(ToRectangle(box.Clip), Qt::IntersectClip);
        if (box.Id == DETAILS)
        {
            inoutPainter.setOpacity(static_cast<float64>(screen.Items.SummaryOpacity));
        }
        const QRectF button = ToRectangle(box.Bounds).adjusted(1, 1, -1, -1);
        const bool isFocused = screen.Actions.GetFocused() == box.Id;
        inoutPainter.setPen(isFocused == true ? QPen(QColor("#ffb46e"), 2) : QPen(Qt::NoPen));
        inoutPainter.setBrush(QColor(screen.Actions.GetHeld() == box.Id ? "#55b397" : "#9de6cf"));
        inoutPainter.drawRoundedRect(button, RADIUS, RADIUS);
        const QString label = box.Id == DETAILS ? (hasDetails == true ? "Summary" : "Details")
                                                : (isDescending == true ? "Sort ↑" : "Sort ↓");
        DrawText(inoutPainter, button, label, BODY, QColor("#112c30"), Qt::AlignHCenter);
        inoutPainter.restore();
    }
    DrawRows(inoutPainter,
             screen.Inventory,
             area.adjusted(0, static_cast<float64>(screen.Items.Height) + BUTTON_HEIGHT + ROW_INSET, 0, 0),
             true,
             isDescending);
}

class HeaderWindow final : public QWidget
{
public:
    bool Initialize()
    {
        setWindowTitle("Ludus · Scroll-linked headers");
        setMinimumSize(MIN_WIDTH, MIN_HEIGHT);
        setMaximumHeight(MAX_HEIGHT);
        resize(INITIAL_WIDTH, INITIAL_HEIGHT);
        setFocusPolicy(Qt::StrongFocus);
        return mScreen.Initialize() == true && refresh() == true;
    }

    bool Capture(const QDir& directory)
    {
        const auto save = [&](float32 fraction, const QString& name) {
            mScreen.Profile.SetScrollOffset(PROFILE_RANGE.StartOffset +
                                            (PROFILE_RANGE.EndOffset - PROFILE_RANGE.StartOffset) * fraction);
            mScreen.Inventory.SetScrollOffset(INVENTORY_RANGE.StartOffset +
                                              (INVENTORY_RANGE.EndOffset - INVENTORY_RANGE.StartOffset) * fraction);
            return refresh() == true && grab().save(directory.filePath(name)) == true;
        };
        return save(0, "expanded.png") == true && save(HALF_PROGRESS, "midway.png") == true &&
               save(1, "collapsed.png") == true;
    }

protected:
    void resizeEvent(QResizeEvent*) override
    {
        refresh();
    }

    void wheelEvent(QWheelEvent* event) override
    {
        LUDUS_ASSERT(event != nullptr);
        const QPointF position = event->position();
        const float32 pixels = event->pixelDelta().isNull() == true
                                   ? static_cast<float32>(event->angleDelta().y()) * WHEEL_STEP / WHEEL_UNITS
                                   : static_cast<float32>(event->pixelDelta().y());
        Event scroll{EventKind::Scroll, static_cast<float32>(position.x()), static_cast<float32>(position.y())};
        scroll.ScrollDelta = -pixels;
        if (mScreen.Scroll(scroll) == false)
        {
            event->ignore();
            return;
        }
        refresh();
        event->accept();
    }

    bool focusNextPrevChild(bool isForward) override // ludus-style: abbreviation Qt virtual method name
    {
        route({isForward == true ? EventKind::FocusNext : EventKind::FocusPrevious});
        return true;
    }

    void keyPressEvent(QKeyEvent* event) override
    {
        LUDUS_ASSERT(event != nullptr);
        switch (event->key())
        {
            case Qt::Key_M:
                mMotion = mMotion == MotionMode::Standard ? MotionMode::Reduced : MotionMode::Standard;
                refresh();
                break;
            case Qt::Key_Up:
                route({EventKind::FocusUp});
                break;
            case Qt::Key_Down:
                route({EventKind::FocusDown});
                break;
            case Qt::Key_Return:
            case Qt::Key_Space:
                route({EventKind::Activate});
                break;
            default:
                QWidget::keyPressEvent(event);
                break;
        }
    }

    void focusOutEvent(QFocusEvent*) override
    {
        route({EventKind::FocusLost});
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        LUDUS_ASSERT(event != nullptr);
        pointer(*event, EventKind::PointerDown);
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        LUDUS_ASSERT(event != nullptr);
        pointer(*event, EventKind::PointerUp);
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.fillRect(rect(), QColor("#0e1620"));
        if (mIsReady == false)
        {
            painter.drawText(rect(), Qt::AlignCenter, "Layout failed. Enlarge the window or restart the example.");
            return;
        }
        const QRectF profile = ToRectangle(mProfile.Bounds);
        const QRectF inventory = ToRectangle(mInventory.Bounds);
        painter.fillRect(profile, QColor("#162231"));
        painter.fillRect(inventory, QColor("#162231"));
        DrawProfile(painter, mScreen, profile);
        DrawInventory(painter, mScreen, inventory, mHasDetails, mIsDescending);
        const QRectF footer(INSET, height() - FOOTER, width() - 2 * INSET, FOOTER);
        DrawText(painter,
                 footer,
                 "Scroll either panel     ·     Tab or ↑ ↓ to focus     ·     Return to activate",
                 CAPTION,
                 QColor("#a9bcd1"));
        DrawText(painter,
                 footer,
                 mMotion == MotionMode::Reduced ? "M   Reduced motion" : "M   Standard motion",
                 CAPTION,
                 QColor("#83e1c1"),
                 Qt::AlignRight);
    }

private:
    bool refresh()
    {
        const float32 panelWidth = (static_cast<float32>(width()) - INSET * 2 - GUTTER) * 0.5f;
        mProfile.Bounds = {INSET, INSET, panelWidth, static_cast<float32>(height()) - FOOTER - INSET};
        mInventory.Bounds = mProfile.Bounds;
        mInventory.Bounds.X += panelWidth + GUTTER;
        mIsReady = mScreen.Update(mProfile, mInventory, mMotion);
        update();
        return mIsReady;
    }

    void pointer(const QMouseEvent& event, EventKind kind)
    {
        if (event.button() == Qt::LeftButton)
        {
            route({kind, static_cast<float32>(event.position().x()), static_cast<float32>(event.position().y()), 1});
        }
    }

    void route(Event event)
    {
        const WidgetId action = mScreen.Actions.Route(event).Activated;
        if (action == DETAILS)
        {
            mHasDetails = mHasDetails == false;
        }
        if (action == SORT)
        {
            mIsDescending = mIsDescending == false;
        }
        update();
    }

    HeaderScreen mScreen;
    Viewport mProfile;
    Viewport mInventory;
    MotionMode mMotion = MotionMode::Standard;
    bool mHasDetails = false;
    bool mIsDescending = false;
    bool mIsReady = false;
};
} // namespace

int main(int count, char** arguments)
{
    QApplication application(count, arguments);
    HeaderWindow window;
    if (window.Initialize() == false)
    {
        return 1;
    }
    if (application.arguments().value(1) == "--capture")
    {
        const QString destination = application.arguments().value(2);
        return destination.isEmpty() == false && window.Capture(QDir(destination)) == true ? 0 : 1;
    }
    window.show();
    return application.exec();
}
