#include "trial.hpp"

#include <QApplication>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWidget>

namespace
{
using namespace trials;
constexpr int FRAME_INTERVAL_MS = 16;
constexpr int SIGNIFICANT_DIGITS = 17;
constexpr int TEXT_INSET = 18;
constexpr int ANGLE_UNIT = 3;
constexpr float64 ANGLE_UNITS_PER_NOTCH = 120;
constexpr float64 PIXELS_PER_NOTCH = 60;

class TrialViewport final : public QWidget
{
public:
    Trial Session;
    QByteArray Records;
    QLabel Frame;
    bool IsRunning = false;
    bool HasSyntheticInput = false;
    bool HasPendingInput = false;

protected:
    void wheelEvent(QWheelEvent* event) override
    {
        LUDUS_ASSERT(event != nullptr);
        if (IsRunning == false)
        {
            return;
        }
        const bool hasPixels = event->pixelDelta().isNull() == false;
        const float64 raw = hasPixels == true ? event->pixelDelta().y() : event->angleDelta().y();
        const float64 pixels = hasPixels == true ? -raw : -raw * PIXELS_PER_NOTCH / ANGLE_UNITS_PER_NOTCH;
        HasSyntheticInput = HasSyntheticInput == true || event->spontaneous() == false;
        HasPendingInput = true;
        append(Session.Scroll(
            {static_cast<float64>(event->timestamp()), raw, hasPixels == true ? 0 : ANGLE_UNIT, pixels}));
        event->accept();
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), QColor("#101823"));
        if (IsRunning == false)
        {
            return;
        }
        Sample sample;
        if (Session.PrepareFrame(sample) == false)
        {
            IsRunning = false;
            Frame.setText("Frame failed. Restart the trial.");
            return;
        }
        Session.DrawRows([&painter](const char* label, usize number, float32 y, float32 height, int highlight) {
            const QRectF row(0,
                             static_cast<float64>(y),
                             static_cast<float64>(VIEWPORT_WIDTH),
                             static_cast<float64>(height));
            painter.fillRect(row, QColor(highlight != 0 ? "#9ce0ce" : "#253446"));
            painter.setPen(QColor(highlight != 0 ? "#112923" : "#e7edf4"));
            QString text = QString::fromUtf8(label);
            if (number != 0)
            {
                text += QString("   /   %1").arg(number);
            }
            painter.drawText(row.adjusted(TEXT_INSET, 0, 0, 0), Qt::AlignVCenter, text);
        });
        Frame.setText(QString("Frame %1").arg(sample[1]));
        append(sample);
        HasPendingInput = false;
    }

private:
    void append(const Sample& sample)
    {
        for (usize index = 0; index < sample.GetSize(); ++index)
        {
            if (index != 0)
            {
                Records += ',';
            }
            Records += QByteArray::number(sample[index], 'g', SIGNIFICANT_DIGITS);
        }
        Records += '\n';
    }
};
} // namespace

int main(int count, char** arguments)
{
    QApplication application(count, arguments);
    QWidget window;
    window.setWindowTitle("Ludus · U4 player trials");
    QVBoxLayout layout(&window);
    QHBoxLayout controls;
    QComboBox device;
    device.addItems({"Wheel", "Trackpad"});
    QComboBox condition;
    condition.addItems({"Trace", "Baseline", "Slowdown", "Overview"});
    QComboBox task;
    task.addItems({"Down to Graphics", "Up to Graphics", "Down to Privacy", "Up to Controls"});
    controls.addWidget(&device);
    controls.addWidget(&condition);
    controls.addWidget(&task);
    layout.addLayout(&controls);
    QLabel instruction("Choose a device and condition, then press Start.");
    instruction.setWordWrap(true);
    layout.addWidget(&instruction);
    TrialViewport viewport;
    viewport.setFixedSize(static_cast<int>(VIEWPORT_WIDTH), static_cast<int>(VIEWPORT_HEIGHT));
    layout.addWidget(&viewport);
    QHBoxLayout actions;
    QPushButton start("Start");
    QPushButton finish("Finish and save");
    finish.setEnabled(false);
    actions.addWidget(&start);
    actions.addWidget(&viewport.Frame);
    actions.addWidget(&finish);
    layout.addLayout(&actions);
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, &viewport, [&viewport] { viewport.update(); });
    const auto setRunning = [&](bool isRunning) {
        viewport.IsRunning = isRunning;
        device.setDisabled(isRunning);
        condition.setDisabled(isRunning);
        task.setDisabled(isRunning);
        start.setDisabled(isRunning);
        finish.setEnabled(isRunning);
    };
    bool hasSaved = false;
    QObject::connect(&start, &QPushButton::clicked, [&] {
        const Condition selection = static_cast<Condition>(condition.currentIndex());
        if (viewport.Session.Start(selection, static_cast<usize>(task.currentIndex())) == false)
        {
            instruction.setText("Unable to allocate the menu. Close other programs and restart.");
            return;
        }
        viewport.Records = HEADER;
        viewport.HasSyntheticInput = false;
        viewport.HasPendingInput = false;
        hasSaved = false;
        instruction.setText(selection == Condition::Trace ? "Scroll quickly, pause, then reverse."
                                                          : "Align row 1 at the top. " + task.currentText());
        setRunning(true);
        timer.start(FRAME_INTERVAL_MS);
        viewport.repaint();
    });
    QObject::connect(&finish, &QPushButton::clicked, [&] {
        timer.stop();
        viewport.repaint();
        if (viewport.IsRunning == false)
        {
            setRunning(false);
            return;
        }
        setRunning(false);
        if (viewport.HasPendingInput == true)
        {
            instruction.setText("The last input was never drawn. Keep the window visible and repeat.");
            return;
        }
        const QString name = QString("native-%1-%2-%3-%4-%5.csv")
                                 .arg(device.currentText(), condition.currentText())
                                 .arg(task.currentIndex())
                                 .arg(viewport.HasSyntheticInput == true ? "synthetic" : "session")
                                 .arg(QDateTime::currentMSecsSinceEpoch());
        QFile file(name);
        if (file.open(QIODevice::WriteOnly | QIODevice::NewOnly) == false ||
            file.write(viewport.Records) != viewport.Records.size() || file.flush() == false)
        {
            instruction.setText("Save failed. Check free space and write permission in " + QDir::currentPath() +
                                " and repeat.");
            return;
        }
        hasSaved = true;
        instruction.setText("Saved " + file.fileName() + " in " + QDir::currentPath());
    });
    window.show();
    if (application.arguments().contains("--replay") == true)
    {
        QTimer::singleShot(FRAME_INTERVAL_MS, &window, [&] {
            start.click();
            const auto sendWheel = [&](QPoint pixels, QPoint angle) {
                QWheelEvent wheel({}, {}, pixels, angle, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
                QApplication::sendEvent(&viewport, &wheel);
            };
            constexpr int NOTCH = static_cast<int>(ANGLE_UNITS_PER_NOTCH);
            constexpr int DISPLACEMENT = static_cast<int>(PIXELS_PER_NOTCH);
            sendWheel({}, QPoint(0, -NOTCH));
            sendWheel(QPoint(0, -DISPLACEMENT), {});
            sendWheel(QPoint(0, DISPLACEMENT), {});
            finish.click();
            application.exit(hasSaved == true && viewport.HasSyntheticInput == true ? 0 : 1);
        });
    }
    return application.exec();
}
