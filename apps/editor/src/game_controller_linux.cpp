#include "internal/game_controller_mapping.h"

#include <ludus/foundation/time/timers.hpp>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>

#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace ludus::editor
{
using namespace foundation;
using namespace foundation::time;
using namespace Qt::StringLiterals;

namespace
{
static_assert(LINUX_KEY_SOUTH == BTN_GAMEPAD && LINUX_KEY_SOUTH == BTN_SOUTH && LINUX_KEY_EAST == BTN_EAST &&
              LINUX_KEY_NORTH == BTN_NORTH && LINUX_KEY_NORTH == BTN_X && LINUX_KEY_WEST == BTN_WEST &&
              LINUX_KEY_WEST == BTN_Y);
static_assert(LINUX_KEY_LEFT_SHOULDER == BTN_TL && LINUX_KEY_RIGHT_SHOULDER == BTN_TR &&
              LINUX_KEY_LEFT_TRIGGER == BTN_TL2 && LINUX_KEY_RIGHT_TRIGGER == BTN_TR2 &&
              LINUX_KEY_SELECT == BTN_SELECT && LINUX_KEY_START == BTN_START);
static_assert(LINUX_KEY_UP == BTN_DPAD_UP && LINUX_KEY_DOWN == BTN_DPAD_DOWN && LINUX_KEY_LEFT == BTN_DPAD_LEFT &&
              LINUX_KEY_RIGHT == BTN_DPAD_RIGHT && LINUX_KEY_COUNT == KEY_CNT);
static_assert(LINUX_AXIS_CODES[static_cast<usize>(LinuxAxis::X)] == ABS_X &&
              LINUX_AXIS_CODES[static_cast<usize>(LinuxAxis::Y)] == ABS_Y &&
              LINUX_AXIS_CODES[static_cast<usize>(LinuxAxis::Z)] == ABS_Z &&
              LINUX_AXIS_CODES[static_cast<usize>(LinuxAxis::Rx)] == ABS_RX &&
              LINUX_AXIS_CODES[static_cast<usize>(LinuxAxis::Rz)] == ABS_RZ &&
              LINUX_AXIS_CODES[static_cast<usize>(LinuxAxis::Gas)] == ABS_GAS &&
              LINUX_AXIS_CODES[static_cast<usize>(LinuxAxis::Brake)] == ABS_BRAKE &&
              LINUX_AXIS_CODES[static_cast<usize>(LinuxAxis::Hat0X)] == ABS_HAT0X &&
              LINUX_AXIS_CODES[static_cast<usize>(LinuxAxis::Hat0Y)] == ABS_HAT0Y &&
              LINUX_AXIS_CODES[static_cast<usize>(LinuxAxis::Hat2X)] == ABS_HAT2X &&
              LINUX_AXIS_CODES[static_cast<usize>(LinuxAxis::Hat2Y)] == ABS_HAT2Y);
// The kernel copies its bitmaps as arrays of long, which must be the words of LinuxKeyBits.
static_assert(sizeof(long) == sizeof(uint64));

constexpr int32 NO_DESCRIPTOR = -1;

/// One followed controller. The descriptors stay open until the controller or the Editor is gone.
struct OpenController final
{
    int32 Descriptor = NO_DESCRIPTOR;
    int32 EventNumber = 0;
    LinuxControllerDescription Description;
};

[[nodiscard]] QByteArray ReadAttribute(const QString& path)
{
    constexpr qint64 MAX_ATTRIBUTE_BYTES = 1024;
    QFile file(path);
    return file.open(QIODevice::ReadOnly) == true ? file.read(MAX_ATTRIBUTE_BYTES) : QByteArray();
}

[[nodiscard]] std::string_view GetView(const QByteArray& bytes) noexcept
{
    return {bytes.constData(), static_cast<usize>(bytes.size())};
}

[[nodiscard]] LinuxControllerDescription DescribeDevice(const QString& eventName)
{
    const QString device = u"/sys/class/input/%1/device/"_s.arg(eventName);
    const QByteArray keys = ReadAttribute(device + u"capabilities/key"_s);
    const QByteArray axes = ReadAttribute(device + u"capabilities/abs"_s);
    const QByteArray vendor = ReadAttribute(device + u"id/vendor"_s);
    const QByteArray driver = QFileInfo(QFile::symLinkTarget(device + u"device/driver"_s)).fileName().toUtf8();
    return DescribeLinuxController(
        { .Keys = GetView(keys), .Axes = GetView(axes), .Vendor = GetView(vendor), .Driver = GetView(driver) });
}

class EvdevReader final
{
public:
    [[nodiscard]] ControllerState Read()
    {
        constexpr uint64 SCAN_INTERVAL_SECONDS = 2;
        const Timestamp now = Now();
        if (mScan.IsArmed() == false || mScan.IsExpired(now) == true)
        {
            static_cast<void>(mScan.Arm(now, Seconds(SCAN_INTERVAL_SECONDS)));
            scan();
        }
        StaticArray<ControllerState, MAX_CONTROLLERS> states{};
        for (usize i = 0; i < MAX_CONTROLLERS; ++i)
        {
            states[i] = readController(mControllers[i]);
        }
        return mSelection.Choose(states);
    }

private:
    /// Open the controllers that are not followed yet. Devices are recognized through sysfs first, because closing an
    /// input device again makes the kernel wait.
    void scan()
    {
        const QStringList names =
            QDir(u"/sys/class/input"_s).entryList({u"event*"_s}, QDir::AllEntries | QDir::NoDotAndDotDot);
        for (const QString& name : names)
        {
            bool isNumber = false;
            const int32 number = QStringView(name).sliced(QStringView(u"event").size()).toInt(&isNumber);
            OpenController* const freeOrNull = findFreeOrNull(number);
            if (isNumber == false || freeOrNull == nullptr)
            {
                continue;
            }
            const LinuxControllerDescription description = DescribeDevice(name);
            if (description.IsController == false)
            {
                continue;
            }
            // The session may only get access a moment after the device appears; the next scan tries again.
            const QByteArray path = QFile::encodeName(u"/dev/input/"_s + name);
            const int32 descriptor = ::open(path.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (descriptor != NO_DESCRIPTOR)
            {
                *freeOrNull = { .Descriptor = descriptor, .EventNumber = number, .Description = description };
            }
        }
    }

    /// @return A place for the device, or null if it is followed already or every place is taken.
    [[nodiscard]] OpenController* findFreeOrNull(int32 eventNumber) noexcept
    {
        OpenController* freeOrNull = nullptr;
        for (OpenController& controller : mControllers)
        {
            if (controller.Descriptor == NO_DESCRIPTOR)
            {
                freeOrNull = freeOrNull == nullptr ? &controller : freeOrNull;
            }
            else if (controller.EventNumber == eventNumber)
            {
                return nullptr;
            }
        }
        return freeOrNull;
    }

    /// Ask for the current state. The queued events are not needed; the kernel drops them when the queue is full.
    [[nodiscard]] static ControllerState readController(OpenController& inoutController) noexcept
    {
        if (inoutController.Descriptor == NO_DESCRIPTOR)
        {
            return {};
        }
        LinuxControllerReading reading{ .HasLabelledFaceButtons = inoutController.Description.HasLabelledFaceButtons };
        bool isPresent =
            ::ioctl(inoutController.Descriptor, EVIOCGKEY(sizeof(reading.Keys)), reading.Keys.GetData()) >= 0;
        for (usize i = 0; i < LINUX_AXIS_COUNT && isPresent == true; ++i)
        {
            const uint8 code = LINUX_AXIS_CODES[i];
            if (((inoutController.Description.AxisBits >> code) & 1U) == 0)
            {
                continue;
            }
            input_absinfo axis{};
            isPresent = ::ioctl(inoutController.Descriptor, EVIOCGABS(code), &axis) >= 0;
            reading.Axes[i] = { .Value = axis.value, .Minimum = axis.minimum, .Maximum = axis.maximum };
        }
        if (isPresent == false)
        {
            // Unplugged, or the session lost its access.
            ::close(inoutController.Descriptor);
            inoutController = {};
            return {};
        }
        return MapLinuxController(reading);
    }

    StaticArray<OpenController, MAX_CONTROLLERS> mControllers{};
    ControllerSelection mSelection;
    Deadline mScan;
};
} // namespace

ControllerState ReadGameController()
{
    static EvdevReader reader;
    return reader.Read();
}
} // namespace ludus::editor
