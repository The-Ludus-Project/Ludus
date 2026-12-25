#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/ui/document.hpp>

#include <QByteArray>
#include <QColor>
#include <QFont>
#include <QString>
#include <QWidget>

class QPainter;

namespace ludus::settings
{
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::usize;

inline constexpr ui::WidgetId HIGH = 101;
inline constexpr ui::WidgetId RESET = 102;
inline constexpr usize FIRST_GROUP = 2;
inline constexpr usize FIRST_BUTTON = 3;
inline constexpr usize LAST_GROUP = 4;
inline constexpr usize LAST_BUTTON = 5;
inline constexpr usize PANEL_SIZE = LAST_BUTTON + 1;
inline constexpr float32 INSET = 16;
inline constexpr float32 MINIMUM_GAP = 8;
inline constexpr float64 TEXT_TARGET = 4.5;
inline constexpr float64 RING_TARGET = 3;
inline constexpr int32 DEFAULT_WIDTH = 620;
inline constexpr int32 DEFAULT_HEIGHT = 340;

struct Selection final
{
    bool IsHigh = false;
    bool IsExpanded = false;
};

struct Fit final
{
    float32 RowWidth = 0;
    float32 RequiredWidth = 0;
    float32 Gap = 0;
    bool IsStacked = false;
};

QColor EncodeColor(ui::Color color);
float64 MeasureContrast(ui::Color foreground, ui::Color background) noexcept;
QString GetLabel(const ui::DocumentNode& node);
QFont GetPanelFont();

// One context per surface. Preview and player never share focus or accepted data.
class Panel final : public QWidget
{
public:
    explicit Panel(QWidget* parentOrNull = nullptr);
    bool Reload(const QByteArray& source, Selection selection, ui::Viewport viewport);
    ui::InputResult Route(ui::Event event);
    QString Inspect() const;
    const ui::Document& GetDocument() const noexcept;
    const ui::Context& GetContext() const noexcept;
    const Fit& GetFit() const noexcept;
    QString GetError() const;
    void Draw(QPainter& inoutPainter) const;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    ui::Context mContext;
    ui::Document mDocument;
    Fit mFit;
    QString mError;
    bool mIsReady = false;
};
} // namespace ludus::settings
