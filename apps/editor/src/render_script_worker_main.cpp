// Runs project render callbacks for the Editor's live preview (RS5) in their own process, so a provider fault or an
// exhausted budget cannot stop the viewport. It answers one JSON line per request line and has no device, project or
// file access. internal/render_script_session.h documents the messages and owns every scheduling decision.
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/runtime/render_scripts/host.hpp>

#include <QByteArray>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

#include <cstdio>
#include <new>

namespace
{
using namespace ludus::foundation;
namespace scripts = ludus::runtime::render_scripts;

/// One host per attachment, matching the sidecar's attachment limit.
constexpr usize MAX_HOSTS = 64;
/// A request carries at most one 128 KiB callback's bytecode and 32 results.
constexpr qint64 MAX_LINE_BYTES = qint64{4} * 1024 * 1024;
/// Scalar inputs one attachment can declare.
constexpr usize MAX_PORTS = 64;

struct Slot
{
    QString Name;
    UniquePtr<scripts::Host> Machine;
    scripts::Instance Owner;
};

struct PhaseName
{
    QLatin1StringView Name;
    scripts::Phase Phase;
};

constexpr PhaseName PHASES[] = {
    {QLatin1StringView("Activated"), scripts::Phase::Activated},
    {QLatin1StringView("InputsChanged"), scripts::Phase::InputsChanged},
    {QLatin1StringView("HostFrame"), scripts::Phase::HostFrame},
    {QLatin1StringView("BeforeRender"), scripts::Phase::BeforeRender},
    {QLatin1StringView("Submitted"), scripts::Phase::Submitted},
    {QLatin1StringView("ResultsReady"), scripts::Phase::ResultsReady},
};

bool FindPhase(const QString& name, scripts::Phase& outPhase)
{
    for (const PhaseName& entry : PHASES)
    {
        if (name == entry.Name)
        {
            outPhase = entry.Phase;
            return true;
        }
    }
    return false;
}

QString DescribeStatus(scripts::Status status)
{
    switch (status)
    {
        case scripts::Status::Committed:
            return QStringLiteral("Committed");
        case scripts::Status::Reused:
            return QStringLiteral("Reused");
        case scripts::Status::Ignored:
            return QStringLiteral("Ignored");
        case scripts::Status::Stale:
            return QStringLiteral("Stale");
        case scripts::Status::InvalidPlan:
            return QStringLiteral("InvalidPlan");
        case scripts::Status::InvalidValue:
            return QStringLiteral("InvalidValue");
        case scripts::Status::Denied:
            return QStringLiteral("Denied");
        case scripts::Status::Capacity:
            return QStringLiteral("Capacity");
        case scripts::Status::Instructions:
            return QStringLiteral("Instructions");
        case scripts::Status::Memory:
            return QStringLiteral("Memory");
        case scripts::Status::Fault:
            return QStringLiteral("Fault");
        case scripts::Status::Busy:
            return QStringLiteral("Busy");
        case scripts::Status::Previous:
            return QStringLiteral("Previous");
    }
    return QStringLiteral("Fault");
}

uint32 ReadWord(const QJsonObject& object, const QString& key)
{
    return static_cast<uint32>(object.value(key).toInteger());
}

/// Scalar inputs of one evaluation. False for more than a script can receive.
bool ReadInputs(const QJsonValue& value, StaticArray<float64, scripts::MAX_EVENT_INPUTS>& outInputs, uint32& outCount)
{
    outCount = 0;
    for (const QJsonValueConstRef input : value.toArray())
    {
        if (outCount == outInputs.GetSize())
        {
            return false;
        }
        outInputs[outCount] = input.toDouble();
        ++outCount;
    }
    return true;
}

void AppendCommands(const scripts::Batch& batch, QJsonArray& inoutCommands)
{
    for (const scripts::Command& command : batch)
    {
        inoutCommands.append(QJsonObject{
            {QStringLiteral("port"), static_cast<qint64>(command.Port)},
            {QStringLiteral("value"), command.Value},
        });
    }
}

class Worker final
{
public:
    QJsonObject Answer(const QJsonObject& request)
    {
        const QString type = request.value(QStringLiteral("type")).toString();
        const QString name = request.value(QStringLiteral("host")).toString();
        QJsonArray commands;
        scripts::Status status = scripts::Status::InvalidPlan;
        if (type == QStringLiteral("apply"))
        {
            status = apply(name, request, commands);
        }
        else if (Slot* slotOrNull = find(name); slotOrNull == nullptr)
        {
            status = scripts::Status::Stale;
        }
        else if (type == QStringLiteral("dispatch"))
        {
            status = dispatch(*slotOrNull, request, commands);
        }
        else if (type == QStringLiteral("retire"))
        {
            scripts::Batch batch;
            status = slotOrNull->Machine->Retire(slotOrNull->Owner, batch);
            AppendCommands(batch, commands);
            slotOrNull->Machine.Reset();
            slotOrNull->Name.clear();
        }
        const Slot* liveOrNull = find(name);
        return {
            {QStringLiteral("id"), request.value(QStringLiteral("id"))},
            {QStringLiteral("status"), DescribeStatus(status)},
            {QStringLiteral("commands"), commands},
            {QStringLiteral("bytes"),
             liveOrNull == nullptr ? qint64{0} : static_cast<qint64>(liveOrNull->Machine->GetLiveBytes())},
        };
    }

private:
    Slot* find(const QString& name) noexcept
    {
        for (Slot& slot : mSlots)
        {
            if (slot.Machine.Get() != nullptr && slot.Name == name)
            {
                return &slot;
            }
        }
        return nullptr;
    }

    Slot* take(const QString& name) noexcept
    {
        if (Slot* existingOrNull = find(name); existingOrNull != nullptr)
        {
            return existingOrNull;
        }
        for (Slot& slot : mSlots)
        {
            if (slot.Machine.Get() == nullptr)
            {
                slot.Machine.Reset(new (std::nothrow) scripts::Host);
                slot.Name = name;
                return slot.Machine.Get() == nullptr ? nullptr : &slot;
            }
        }
        return nullptr;
    }

    scripts::Status apply(const QString& name, const QJsonObject& request, QJsonArray& inoutCommands)
    {
        scripts::Program program;
        FixedArray<scripts::Kind, MAX_PORTS> ports;
        for (const QJsonValueConstRef port : request.value(QStringLiteral("ports")).toArray())
        {
            if (ports.TryAdd(port.toString() == QStringLiteral("UInt32") ? scripts::Kind::UInt32
                                                                         : scripts::Kind::Float32) == false)
            {
                return scripts::Status::Capacity;
            }
        }
        const QByteArray bytecode =
            QByteArray::fromBase64(request.value(QStringLiteral("bytecode")).toString().toLatin1());
        if (FindPhase(request.value(QStringLiteral("trigger")).toString(), program.Trigger) == false)
        {
            return scripts::Status::InvalidPlan;
        }
        program.Ports = {ports.GetData(), ports.GetSize()};
        program.Bytecode = {reinterpret_cast<const uint8*>(bytecode.constData()), static_cast<usize>(bytecode.size())};
        const scripts::Instance owner
        {
            .Session = 1,
            .Target = ReadWord(request, QStringLiteral("target")),
            .Graph = 1,
            .Generation = ReadWord(request, QStringLiteral("generation")),
            .Capture = ReadWord(request, QStringLiteral("capture")),
        };
        StaticArray<float64, scripts::MAX_EVENT_INPUTS> inputs{};
        uint32 inputCount = 0;
        Slot* slotOrNull = take(name);
        if (slotOrNull == nullptr || ReadInputs(request.value(QStringLiteral("inputs")), inputs, inputCount) == false)
        {
            return scripts::Status::Capacity;
        }
        scripts::Batch batch;
        const scripts::Status status =
            slotOrNull->Machine->Apply(owner, {&program, 1}, {}, batch, {inputs.GetData(), inputCount});
        if (status == scripts::Status::Committed)
        {
            slotOrNull->Owner = owner;
            AppendCommands(batch, inoutCommands);
        }
        return status;
    }

    /// Deliver the events in order. Only the last one decides the outcome of a reader's sequence, but a failure
    /// before it ends the request.
    static scripts::Status dispatch(Slot& inoutSlot, const QJsonObject& request, QJsonArray& inoutCommands)
    {
        scripts::Instance owner = inoutSlot.Owner;
        owner.Generation = ReadWord(request, QStringLiteral("generation"));
        scripts::Status status = scripts::Status::InvalidPlan;
        for (const QJsonValueConstRef value : request.value(QStringLiteral("events")).toArray())
        {
            const QJsonObject row = value.toObject();
            StaticArray<float64, scripts::MAX_RESULTS> results{};
            usize count = 0;
            for (const QJsonValueConstRef result : row.value(QStringLiteral("results")).toArray())
            {
                if (count == results.GetSize())
                {
                    return scripts::Status::Capacity;
                }
                results[count] = result.toDouble();
                ++count;
            }
            scripts::Event event{ .Owner = owner };
            if (FindPhase(row.value(QStringLiteral("trigger")).toString(), event.Trigger) == false)
            {
                return scripts::Status::InvalidPlan;
            }
            event.Revision = ReadWord(row, QStringLiteral("revision"));
            event.Frame = ReadWord(row, QStringLiteral("frame"));
            event.Delta = row.value(QStringLiteral("delta")).toDouble();
            event.View = ReadWord(row, QStringLiteral("view"));
            event.Render = ReadWord(row, QStringLiteral("render"));
            event.Sample = ReadWord(row, QStringLiteral("sample"));
            event.Epoch = ReadWord(row, QStringLiteral("epoch"));
            event.Request = ReadWord(row, QStringLiteral("request"));
            event.Results = {results.GetData(), count};
            if (ReadInputs(row.value(QStringLiteral("inputs")), event.Inputs, event.InputCount) == false)
            {
                return scripts::Status::Capacity;
            }
            scripts::Batch batch;
            status = inoutSlot.Machine->Dispatch(event, batch);
            if (status == scripts::Status::Committed || status == scripts::Status::Reused ||
                status == scripts::Status::Previous)
            {
                AppendCommands(batch, inoutCommands);
            }
            else if (status != scripts::Status::Ignored)
            {
                return status;
            }
        }
        return status;
    }

    StaticArray<Slot, MAX_HOSTS> mSlots{};
};
} // namespace

int main()
{
    QFile input;
    QFile output;
    if (input.open(stdin, QIODevice::ReadOnly) == false || output.open(stdout, QIODevice::WriteOnly) == false)
    {
        return 1;
    }
    UniquePtr<Worker> worker;
    worker.Reset(new (std::nothrow) Worker);
    if (worker.Get() == nullptr)
    {
        return 1;
    }
    while (true)
    {
        // A closed pipe ends the Editor's session.
        const QByteArray line = input.readLine(MAX_LINE_BYTES);
        if (line.isEmpty() == true)
        {
            return 0;
        }
        const QJsonObject answer = worker->Answer(QJsonDocument::fromJson(line).object());
        if (output.write(QJsonDocument(answer).toJson(QJsonDocument::Compact) + '\n') < 0 || output.flush() == false)
        {
            return 1;
        }
    }
}
