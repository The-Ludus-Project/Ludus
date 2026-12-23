#include "internal/render_script_session.h"

#include <QJsonArray>

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// The live preview is one view; every viewport presents its frames.
constexpr int32 PREVIEW_VIEW = 1;
constexpr float64 MILLISECONDS_PER_SECOND = 1000;

QJsonValue ToJson(uint32 value)
{
    return static_cast<qint64>(value);
}

QJsonObject MakeEvent(const QString& trigger, const RenderScriptRender& render)
{
    return {
        {QStringLiteral("trigger"), trigger},
        {QStringLiteral("revision"), ToJson(render.Revision)},
        {QStringLiteral("frame"), ToJson(render.Frame)},
        {QStringLiteral("view"), PREVIEW_VIEW},
        {QStringLiteral("render"), ToJson(render.Render)},
        {QStringLiteral("sample"), ToJson(render.Sample)},
        {QStringLiteral("epoch"), ToJson(render.Epoch)},
    };
}

/// Cause and repair of a host status that rejected a version or a run.
QString DescribeFailure(const QString& status)
{
    if (status == QStringLiteral("Instructions"))
    {
        return QStringLiteral("The callback exceeded its 10,000-step budget. Reduce its work, then apply it again.");
    }
    if (status == QStringLiteral("Memory"))
    {
        return QStringLiteral("The callback exceeded its 1 MiB heap. Keep less data, then apply it again.");
    }
    if (status == QStringLiteral("InvalidValue"))
    {
        return QStringLiteral("The callback produced a value that is not finite or does not fit the input. Check its "
                              "divisions and ranges, then apply it again.");
    }
    if (status == QStringLiteral("Denied"))
    {
        return QStringLiteral("The callback wrote an input it was not granted, or wrote one twice. Write each listed "
                              "input once, by its number.");
    }
    if (status == QStringLiteral("Capacity"))
    {
        return QStringLiteral("The callback reported more than 64 values. Report fewer, then apply it again.");
    }
    if (status == QStringLiteral("InvalidPlan"))
    {
        return QStringLiteral("The provider rejected this script's inputs. Rebind them, then apply it again.");
    }
    return QStringLiteral("The callback stopped with an error. Repair it with Go to Code, then apply it again.");
}

bool IsAcceptedRun(const QString& status)
{
    return status == QStringLiteral("Committed") || status == QStringLiteral("Reused") ||
           status == QStringLiteral("Previous") || status == QStringLiteral("Ignored");
}

bool IsSameRender(const RenderScriptRender& left, const RenderScriptRender& right)
{
    return left.Revision == right.Revision && left.Generation == right.Generation;
}
} // namespace

QString DescribeRenderScriptState(RenderScriptState state)
{
    switch (state)
    {
        case RenderScriptState::Inactive:
            return QStringLiteral("Not selected here");
        case RenderScriptState::Problem:
            return QStringLiteral("Needs repair");
        case RenderScriptState::Pending:
            return QStringLiteral("Not run yet");
        case RenderScriptState::Live:
            return QStringLiteral("Live");
        case RenderScriptState::Previous:
            return QStringLiteral("Previous");
        case RenderScriptState::Suspended:
            return QStringLiteral("Stopped");
        case RenderScriptState::Bypassed:
            return QStringLiteral("Bypassed");
    }
    return {};
}

QString DescribeRenderScriptRender(const RenderScriptRender& render)
{
    return render.Render == 0 ? QString()
                              : QStringLiteral("render %1, World revision %2, graph %3")
                                    .arg(render.Render)
                                    .arg(render.Revision)
                                    .arg(render.Generation);
}

RenderScriptSession::RenderScriptSession(QObject* parentOrNull) : QObject(parentOrNull) {}

RenderScriptSession::Row* RenderScriptSession::find(const QString& id)
{
    for (Row& row : mRows)
    {
        if (row.Program.Id == id)
        {
            return &row;
        }
    }
    return nullptr;
}

const RenderScriptSession::Row* RenderScriptSession::find(const QString& id) const
{
    for (const Row& row : mRows)
    {
        if (row.Program.Id == id)
        {
            return &row;
        }
    }
    return nullptr;
}

void RenderScriptSession::send(Row& inoutRow, QJsonObject request)
{
    ++mRequestSerial;
    inoutRow.Request = mRequestSerial;
    request.insert(QStringLiteral("id"), ToJson(mRequestSerial));
    request.insert(QStringLiteral("host"), inoutRow.Program.Id);
    Q_EMIT SendRequested(request);
}

void RenderScriptSession::retire(const Row& row)
{
    if (mStopReason.isEmpty() == true && (row.Generation != 0 || row.CandidateGeneration != 0))
    {
        Q_EMIT SendRequested({
            {QStringLiteral("type"), QStringLiteral("retire")},
            {QStringLiteral("id"), 0},
            {QStringLiteral("host"), row.Program.Id},
        });
    }
}

void RenderScriptSession::apply(Row& inoutRow)
{
    if (mStopReason.isEmpty() == false || inoutRow.Program.Bytecode.isEmpty() == true)
    {
        return;
    }
    if (inoutRow.IsReading == true)
    {
        // The replacement reads again once it is accepted.
        inoutRow.IsReading = false;
        Q_EMIT ReadCancelled(inoutRow.Program.Id);
    }
    ++mGenerationSerial;
    inoutRow.CandidateGeneration = mGenerationSerial;
    inoutRow.Fault.clear();
    QJsonArray ports;
    if (inoutRow.Program.IsReader == false)
    {
        for (const RenderScriptPortPlan& port : inoutRow.Program.Ports)
        {
            ports.append(port.Type);
        }
    }
    send(inoutRow,
         {
             {QStringLiteral("type"), QStringLiteral("apply")},
             {QStringLiteral("target"), ToJson(mTargetSerial)},
             {QStringLiteral("generation"), ToJson(mGenerationSerial)},
             {QStringLiteral("trigger"),
              inoutRow.Program.IsReader == true ? QStringLiteral("ResultsReady") : inoutRow.Program.Trigger},
             {QStringLiteral("ports"), ports},
             {QStringLiteral("bytecode"), QString::fromLatin1(inoutRow.Program.Bytecode.toBase64())},
         });
}

void RenderScriptSession::dispatch(Row& inoutRow, const RenderScriptRender& render)
{
    inoutRow.Asked = render;
    inoutRow.HasNext = false;
    inoutRow.LastFrame = render.Frame;
    inoutRow.Report.Requested = render;
    QJsonObject frame = MakeEvent(QStringLiteral("HostFrame"), render);
    frame.insert(QStringLiteral("delta"),
                 mFrameTimer.isValid() == true ? static_cast<float64>(mFrameTimer.elapsed()) / MILLISECONDS_PER_SECOND
                                               : 0.0);
    send(inoutRow,
         {
             {QStringLiteral("type"), QStringLiteral("dispatch")},
             {QStringLiteral("generation"), ToJson(inoutRow.Generation)},
             {QStringLiteral("events"),
              QJsonArray{MakeEvent(QStringLiteral("InputsChanged"), render),
                         frame,
                         MakeEvent(QStringLiteral("BeforeRender"), render)}},
         });
}

void RenderScriptSession::updateState(Row& inoutRow) const
{
    RenderScriptReport& report = inoutRow.Report;
    report.IsRunning = inoutRow.Request != 0 || inoutRow.IsReading == true;
    report.Message.clear();
    if (mBypassed.contains(inoutRow.Program.Id) == true)
    {
        report.State = RenderScriptState::Bypassed;
        return;
    }
    if (inoutRow.Problem.isEmpty() == false)
    {
        report.State = RenderScriptState::Problem;
        report.Message = inoutRow.Problem;
        return;
    }
    if (inoutRow.Fault.isEmpty() == false)
    {
        report.State = RenderScriptState::Suspended;
        report.Message = inoutRow.Fault;
        return;
    }
    if (mStopReason.isEmpty() == false)
    {
        report.State = report.Runs == 0 ? RenderScriptState::Problem : RenderScriptState::Previous;
        report.Message = mStopReason;
        return;
    }
    if (report.Runs == 0)
    {
        report.State = RenderScriptState::Pending;
        return;
    }
    // An Activated script answers for the whole target; every other result belongs to one render.
    const bool isCurrent =
        report.IsRunning == false && inoutRow.HasNext == false &&
        (inoutRow.Accepted.Trigger == QStringLiteral("Activated") || IsSameRender(report.Producer, mNewest) == true);
    report.State = isCurrent == true ? RenderScriptState::Live : RenderScriptState::Previous;
}

void RenderScriptSession::publish(bool hasChangedValues)
{
    for (Row& row : mRows)
    {
        updateState(row);
    }
    if (hasChangedValues == true)
    {
        Q_EMIT ValuesChanged();
    }
    Q_EMIT ReportsChanged();
}

void RenderScriptSession::BeginTarget(const QString& target)
{
    const bool hasOldValues = GetValues().isEmpty() == false;
    for (const Row& row : mRows)
    {
        retire(row);
        if (row.IsReading == true)
        {
            Q_EMIT ReadCancelled(row.Program.Id);
        }
    }
    mRows.clear();
    mNewest = {};
    mTarget = target;
    ++mTargetSerial;
    publish(hasOldValues);
}

void RenderScriptSession::SetScripts(const QVector<RenderScriptProgram>& programs,
                                     const QVector<RenderScriptProblem>& problems)
{
    const QVector<RenderScriptValue> before = GetValues();
    QVector<Row> previous;
    previous.swap(mRows);
    for (const RenderScriptProgram& program : programs)
    {
        Row row;
        bool isUnchanged = false;
        for (qsizetype index = 0; index < previous.size(); ++index)
        {
            if (previous.at(index).Program.Id == program.Id)
            {
                row = previous.takeAt(index);
                isUnchanged = row.Program == program;
                break;
            }
        }
        row.Program = program;
        row.Report.Id = program.Id;
        // A repaired request or source ends its problem; an unchanged one keeps running with its state.
        row.Problem.clear();
        mRows.append(row);
        if (isUnchanged == false)
        {
            apply(mRows.last());
        }
    }
    for (const RenderScriptProblem& problem : problems)
    {
        Row row;
        for (qsizetype index = 0; index < previous.size(); ++index)
        {
            if (previous.at(index).Program.Id == problem.Id)
            {
                row = previous.takeAt(index);
                break;
            }
        }
        row.Program.Id = problem.Id;
        row.Report.Id = problem.Id;
        row.Problem = problem.Message;
        mRows.append(row);
    }
    for (const Row& row : previous)
    {
        retire(row);
        if (row.IsReading == true)
        {
            Q_EMIT ReadCancelled(row.Program.Id);
        }
    }
    publish((GetValues() == before) == false);
}

bool RenderScriptSession::BeginRead(const QString& id, const RenderScriptRender& producer)
{
    Row* rowOrNull = find(id);
    if (rowOrNull == nullptr || rowOrNull->Generation == 0 || rowOrNull->Accepted.IsReader == false ||
        rowOrNull->Request != 0 || rowOrNull->IsReading == true || rowOrNull->Fault.isEmpty() == false ||
        mBypassed.contains(id) == true)
    {
        return false;
    }
    rowOrNull->IsReading = true;
    rowOrNull->Report.Requested = producer;
    publish(false);
    return true;
}

RenderScriptRender RenderScriptSession::PrepareRender(const RenderScriptRender& render)
{
    ++mFrameSerial;
    mNewest = render;
    mNewest.Frame = mFrameSerial;
    mNewest.Render = mFrameSerial;
    if (mRows.isEmpty() == true)
    {
        return mNewest;
    }
    for (Row& row : mRows)
    {
        if (row.Program.IsReader == true || row.Generation == 0 || row.Fault.isEmpty() == false ||
            row.Accepted.Trigger == QStringLiteral("Activated") || mStopReason.isEmpty() == false ||
            mBypassed.contains(row.Program.Id) == true)
        {
            continue;
        }
        if (row.Request != 0)
        {
            row.Next = mNewest;
            row.HasNext = true;
            row.Report.Requested = mNewest;
        }
        else
        {
            dispatch(row, mNewest);
        }
    }
    mFrameTimer.start();
    publish(false);
    return mNewest;
}

void RenderScriptSession::DeliverResult(const QString& id,
                                        const RenderScriptRender& producer,
                                        const RenderScriptRender& current,
                                        const QVector<float64>& results)
{
    Row* rowOrNull = find(id);
    if (rowOrNull == nullptr || rowOrNull->IsReading == false || rowOrNull->Generation == 0 || rowOrNull->Request != 0)
    {
        ++mDiscardedAnswers;
        return;
    }
    Row& row = *rowOrNull;
    row.IsReading = false;
    row.Asked = producer;
    row.Results = results;
    RenderScriptRender render = producer;
    if (render.Frame <= row.LastFrame)
    {
        // The same completed render was read again: give the host a new presentation of it.
        ++mFrameSerial;
        render.Frame = mFrameSerial;
        render.Render = mFrameSerial;
    }
    row.LastFrame = render.Frame;
    QJsonArray values;
    for (const float64 result : results)
    {
        values.append(result);
    }
    QJsonObject submitted = MakeEvent(QStringLiteral("Submitted"), render);
    submitted.insert(QStringLiteral("request"), ToJson(render.Frame));
    QJsonObject ready = MakeEvent(QStringLiteral("ResultsReady"), render);
    ready.insert(QStringLiteral("request"), ToJson(render.Frame));
    ready.insert(QStringLiteral("results"), values);
    QJsonArray events{MakeEvent(QStringLiteral("InputsChanged"), render),
                      MakeEvent(QStringLiteral("HostFrame"), render),
                      MakeEvent(QStringLiteral("BeforeRender"), render),
                      submitted};
    if (IsSameRender(producer, current) == false)
    {
        // Commit the newer inputs first, so the host labels this delivery Previous and keeps the callback's state.
        RenderScriptRender newer = current;
        newer.Revision = newer.Revision > producer.Revision ? newer.Revision : producer.Revision + 1;
        events.append(MakeEvent(QStringLiteral("InputsChanged"), newer));
    }
    events.append(ready);
    send(row,
         {
             {QStringLiteral("type"), QStringLiteral("dispatch")},
             {QStringLiteral("generation"), ToJson(row.Generation)},
             {QStringLiteral("events"), events},
         });
    publish(false);
}

void RenderScriptSession::FailResult(const QString& id, const QString& message)
{
    if (Row* rowOrNull = find(id); rowOrNull != nullptr && rowOrNull->IsReading == true)
    {
        rowOrNull->IsReading = false;
        rowOrNull->Fault = message;
        publish(false);
    }
}

void RenderScriptSession::rerun(Row& inoutRow)
{
    if (mBypassed.contains(inoutRow.Program.Id) == true || mNewest.Frame == 0)
    {
        return;
    }
    if (inoutRow.Accepted.IsReader == true)
    {
        if (inoutRow.IsReading == false)
        {
            inoutRow.IsReading = true;
            inoutRow.Report.Requested = mNewest;
            Q_EMIT ReadRequested(inoutRow.Program.Id);
        }
        return;
    }
    if (inoutRow.Accepted.Trigger != QStringLiteral("Activated"))
    {
        // The host accepts each presentation once, so another run of the same inputs is a new one.
        ++mFrameSerial;
        mNewest.Frame = mFrameSerial;
        mNewest.Render = mFrameSerial;
        dispatch(inoutRow, mNewest);
    }
}

bool RenderScriptSession::Run(const QString& id)
{
    Row* rowOrNull = find(id);
    if (rowOrNull == nullptr || rowOrNull->Request != 0 || rowOrNull->IsReading == true ||
        mBypassed.contains(id) == true || mStopReason.isEmpty() == false ||
        rowOrNull->Program.Bytecode.isEmpty() == true)
    {
        return false;
    }
    const bool shouldApply = rowOrNull->Fault.isEmpty() == false || rowOrNull->Generation == 0 ||
                             (rowOrNull->Accepted == rowOrNull->Program) == false ||
                             rowOrNull->Program.Trigger == QStringLiteral("Activated");
    if (shouldApply == true)
    {
        apply(*rowOrNull);
    }
    else if (mNewest.Frame == 0)
    {
        return false;
    }
    else
    {
        rerun(*rowOrNull);
    }
    publish(false);
    return true;
}

bool RenderScriptSession::Cancel(const QString& id)
{
    Row* rowOrNull = find(id);
    // A version being applied finishes within its instruction budget; its host must stay in step with this session.
    if (rowOrNull == nullptr || rowOrNull->CandidateGeneration != 0 ||
        (rowOrNull->Request == 0 && rowOrNull->IsReading == false))
    {
        return false;
    }
    if (rowOrNull->IsReading == true)
    {
        rowOrNull->IsReading = false;
        Q_EMIT ReadCancelled(id);
    }
    rowOrNull->Request = 0;
    rowOrNull->HasNext = false;
    publish(false);
    return true;
}

void RenderScriptSession::SetBypassed(const QString& id, bool isBypassed)
{
    if (mBypassed.contains(id) == isBypassed)
    {
        return;
    }
    if (isBypassed == true)
    {
        static_cast<void>(Cancel(id));
        mBypassed.append(id);
    }
    else
    {
        mBypassed.removeAll(id);
        if (Row* rowOrNull = find(id); rowOrNull != nullptr && rowOrNull->Request == 0 && rowOrNull->Generation != 0 &&
                                       rowOrNull->Fault.isEmpty() == true && rowOrNull->Accepted.IsReader == false)
        {
            rerun(*rowOrNull);
        }
    }
    const Row* rowOrNull = find(id);
    publish(rowOrNull != nullptr && rowOrNull->Writes.isEmpty() == false);
}

bool RenderScriptSession::IsBypassed(const QString& id) const
{
    return mBypassed.contains(id);
}

bool RenderScriptSession::store(Row& inoutRow, const QJsonArray& commands)
{
    const QVector<RenderScriptValue> before = inoutRow.Writes;
    RenderScriptReport& report = inoutRow.Report;
    report.Reports.clear();
    for (const QJsonValueConstRef value : commands)
    {
        const QJsonObject command = value.toObject();
        const int64 ordinal = command.value(QStringLiteral("port")).toInteger();
        const float64 number = command.value(QStringLiteral("value")).toDouble();
        if (ordinal <= 0 || ordinal > inoutRow.Accepted.Ports.size())
        {
            report.Reports.append(number);
            continue;
        }
        const RenderScriptPortPlan& port = inoutRow.Accepted.Ports.at(ordinal - 1);
        const RenderScriptValue written
        {
            .Script = inoutRow.Program.Id,
            .Producer = port.Producer,
            .Pass = port.Pass,
            .Port = port.Port,
            .Value = number,
        };
        bool hasReplaced = false;
        for (RenderScriptValue& existing : inoutRow.Writes)
        {
            if (existing.Producer == written.Producer && existing.Port == written.Port)
            {
                existing = written;
                hasReplaced = true;
            }
        }
        if (hasReplaced == false)
        {
            inoutRow.Writes.append(written);
        }
    }
    if (inoutRow.Accepted.IsReader == true)
    {
        report.Values = inoutRow.Results;
    }
    else
    {
        report.Values.clear();
        for (const RenderScriptValue& written : inoutRow.Writes)
        {
            report.Values.append(written.Value);
        }
    }
    return (inoutRow.Writes == before) == false;
}

void RenderScriptSession::acceptApply(Row& inoutRow, const QString& status, const QJsonArray& commands)
{
    const uint32 candidate = inoutRow.CandidateGeneration;
    inoutRow.CandidateGeneration = 0;
    if (status != QStringLiteral("Committed"))
    {
        inoutRow.Fault = DescribeFailure(status);
        if (inoutRow.Generation != 0)
        {
            inoutRow.Fault += QStringLiteral(" The version before this edit stays in use.");
        }
        publish(false);
        return;
    }
    const bool hasRunBefore = inoutRow.Report.Runs != 0;
    const RenderScriptProgram previous = inoutRow.Accepted;
    inoutRow.Generation = candidate;
    inoutRow.Accepted = inoutRow.Program;
    inoutRow.LastFrame = 0;
    bool hasChangedValues = false;
    if ((previous.Ports == inoutRow.Accepted.Ports) == false)
    {
        // Values of inputs this version no longer writes return to the authored ones.
        QVector<RenderScriptValue> kept;
        for (const RenderScriptValue& written : inoutRow.Writes)
        {
            for (const RenderScriptPortPlan& port : inoutRow.Accepted.Ports)
            {
                if (port.Producer == written.Producer && port.Port == written.Port)
                {
                    RenderScriptValue moved = written;
                    moved.Pass = port.Pass;
                    kept.append(moved);
                }
            }
        }
        hasChangedValues = (kept == inoutRow.Writes) == false;
        inoutRow.Writes = kept;
    }
    if (inoutRow.Accepted.Trigger == QStringLiteral("Activated") && inoutRow.Accepted.IsReader == false)
    {
        hasChangedValues = store(inoutRow, commands) == true || hasChangedValues == true;
        ++inoutRow.Report.Runs;
        inoutRow.Report.Requested = mNewest;
        inoutRow.Report.Producer = mNewest;
    }
    else if (inoutRow.Accepted.IsReader == false || hasRunBefore == true ||
             inoutRow.Accepted.Trigger != QStringLiteral("OnDemand"))
    {
        // An edit shows its effect at once. A new On Run script waits for its first Run.
        rerun(inoutRow);
    }
    publish(hasChangedValues);
}

void RenderScriptSession::acceptRun(Row& inoutRow, const QString& status, const QJsonArray& commands)
{
    bool hasChangedValues = false;
    if (IsAcceptedRun(status) == true)
    {
        hasChangedValues = store(inoutRow, commands);
        ++inoutRow.Report.Runs;
        inoutRow.Report.Producer = inoutRow.Asked;
        if (inoutRow.HasNext == true && mBypassed.contains(inoutRow.Program.Id) == false)
        {
            dispatch(inoutRow, inoutRow.Next);
        }
    }
    else
    {
        inoutRow.HasNext = false;
        inoutRow.Fault = DescribeFailure(status);
        if (inoutRow.Writes.isEmpty() == false)
        {
            inoutRow.Fault += QStringLiteral(" The last accepted values stay in use.");
        }
    }
    publish(hasChangedValues);
}

void RenderScriptSession::Receive(const QJsonObject& answer)
{
    const uint32 request = static_cast<uint32>(answer.value(QStringLiteral("id")).toInteger());
    if (request == 0)
    {
        return;
    }
    for (Row& row : mRows)
    {
        if (row.Request == request)
        {
            row.Request = 0;
            row.Report.HeapBytes = answer.value(QStringLiteral("bytes")).toInteger();
            const QString status = answer.value(QStringLiteral("status")).toString();
            const QJsonArray commands = answer.value(QStringLiteral("commands")).toArray();
            if (row.CandidateGeneration != 0)
            {
                acceptApply(row, status, commands);
            }
            else
            {
                acceptRun(row, status, commands);
            }
            return;
        }
    }
    ++mDiscardedAnswers;
}

void RenderScriptSession::StopProvider(const QString& reason)
{
    mStopReason = reason.isEmpty() == true ? QStringLiteral("The script provider is not running.") : reason;
    for (Row& row : mRows)
    {
        row.Request = 0;
        row.CandidateGeneration = 0;
        row.Generation = 0;
        row.HasNext = false;
        if (row.IsReading == true)
        {
            row.IsReading = false;
            Q_EMIT ReadCancelled(row.Program.Id);
        }
    }
    publish(false);
}

void RenderScriptSession::RestartProvider()
{
    mStopReason.clear();
    for (Row& row : mRows)
    {
        apply(row);
    }
    publish(false);
}

QVector<RenderScriptValue> RenderScriptSession::GetValues() const
{
    QVector<RenderScriptValue> values;
    for (const Row& row : mRows)
    {
        if (mBypassed.contains(row.Program.Id) == false)
        {
            values.append(row.Writes);
        }
    }
    return values;
}

QVector<RenderScriptReport> RenderScriptSession::GetReports() const
{
    QVector<RenderScriptReport> reports;
    for (const Row& row : mRows)
    {
        reports.append(row.Report);
    }
    return reports;
}

RenderScriptReport RenderScriptSession::GetReport(const QString& id) const
{
    const Row* rowOrNull = find(id);
    if (rowOrNull != nullptr)
    {
        return rowOrNull->Report;
    }
    RenderScriptReport report;
    report.Id = id;
    return report;
}

QVector<RenderScriptProgram> RenderScriptSession::GetReaders() const
{
    QVector<RenderScriptProgram> readers;
    for (const Row& row : mRows)
    {
        if (row.Generation != 0 && row.Accepted.IsReader == true && row.Fault.isEmpty() == true &&
            mBypassed.contains(row.Program.Id) == false)
        {
            readers.append(row.Accepted);
        }
    }
    return readers;
}
} // namespace ludus::editor
