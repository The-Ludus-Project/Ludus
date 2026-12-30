#include "internal/render_logic_session.h"

#include "internal/render_graph_scripts.h"

#include <cstring>

namespace ludus::editor
{
using namespace foundation;
namespace callbacks = runtime::render_callbacks;
namespace variables = runtime::variables;
namespace
{
/// The live preview is one view; every viewport presents its frames.
constexpr int32 PREVIEW_VIEW = 1;
constexpr float64 MILLISECONDS_PER_SECOND = 1000;
constexpr float64 NANOSECONDS_PER_MILLISECOND = 1000000;
/// Changed sources named in one reason.
constexpr qsizetype MAX_NAMED_CHANGES = 3;
const QString VARIABLE_PREFIX = QStringLiteral("variable:");
const QString PORT_PREFIX = QStringLiteral("port:");
const QString COMPLETION = QStringLiteral("Completion");
const QString ACTIVATED = QStringLiteral("Activated");
const QString INPUTS_CHANGED = QStringLiteral("InputsChanged");
const QString HOST_FRAME = QStringLiteral("HostFrame");
const QString BEFORE_RENDER = QStringLiteral("BeforeRender");
const QString RESULTS_READY = QStringLiteral("ResultsReady");
const QString COMMITTED = QStringLiteral("Committed");
const QString REPLAY_HOST = QStringLiteral("replay");

[[nodiscard]] QJsonValue ToJson(uint32 value)
{
    return static_cast<qint64>(value);
}

[[nodiscard]] QJsonArray ToJson(const QVector<float64>& values)
{
    QJsonArray array;
    for (const float64 value : values)
    {
        array.append(value);
    }
    return array;
}

/// Phase in which the script host runs an operation of a schedule trigger.
[[nodiscard]] QString GetHostTrigger(const QString& trigger)
{
    return trigger == COMPLETION ? RESULTS_READY : trigger == QStringLiteral("RunOnce") ? INPUTS_CHANGED : trigger;
}

[[nodiscard]] QString DescribeFailure(const QString& status)
{
    if (status == QStringLiteral("Instructions"))
    {
        return QStringLiteral("The script exceeded its 10,000-step budget. Reduce its work, then run it again.");
    }
    if (status == QStringLiteral("Memory"))
    {
        return QStringLiteral("The script exceeded its 1 MiB heap. Keep less data, then run it again.");
    }
    if (status == QStringLiteral("InvalidValue"))
    {
        return QStringLiteral("The script used a value that is not finite or does not fit the output. Check its "
                              "divisions and ranges, then run it again.");
    }
    if (status == QStringLiteral("Denied"))
    {
        return QStringLiteral("The script wrote an output it was not granted, or wrote one twice. Write each listed "
                              "output once, by its number.");
    }
    if (status == QStringLiteral("Capacity"))
    {
        return QStringLiteral("The script reported more than 64 values. Report fewer, then run it again.");
    }
    if (status == QStringLiteral("InvalidPlan"))
    {
        return QStringLiteral("The provider rejected this script's inputs or outputs. Check the event's connections.");
    }
    return QStringLiteral("The script stopped with an error. Repair it with Go to Code, then run it again.");
}

[[nodiscard]] bool IsAccepted(const QString& status)
{
    return status == COMMITTED || status == QStringLiteral("Reused") || status == QStringLiteral("Previous") ||
           status == QStringLiteral("Ignored");
}

[[nodiscard]] bool IsSameRender(const RenderScriptRender& left, const RenderScriptRender& right)
{
    return left.Revision == right.Revision && left.Generation == right.Generation;
}

[[nodiscard]] BorrowedView<const uint8> MakeBytes(const QByteArray& bytes)
{
    return {reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())};
}

[[nodiscard]] QVector<int32> ReadIndices(const QJsonValue& value)
{
    QVector<int32> indices;
    for (const QJsonValueConstRef item : value.toArray())
    {
        indices.append(item.toInt(-1));
    }
    return indices;
}
} // namespace

QString DescribeRenderLogicState(RenderLogicState state)
{
    switch (state)
    {
        case RenderLogicState::Unset:
            return QStringLiteral("Not run yet");
        case RenderLogicState::Current:
            return QStringLiteral("Current");
        case RenderLogicState::Previous:
            return QStringLiteral("Previous");
        case RenderLogicState::Pending:
            return QStringLiteral("Pending");
        case RenderLogicState::Failed:
            return QStringLiteral("Failed");
        case RenderLogicState::Blocked:
            return QStringLiteral("Blocked");
    }
    return {};
}

QString GetRenderLogicStateName(RenderLogicState state)
{
    return state == RenderLogicState::Unset ? QStringLiteral("Unset") : DescribeRenderLogicState(state);
}

RenderLogicSession::RenderLogicSession(QObject* parentOrNull) : QObject(parentOrNull) {}

RenderLogicSession::~RenderLogicSession()
{
    // Sessions stop their run through this executor, so they end before the rest of the object.
    mCandidate.Reset();
    mLive.Reset();
}

void RenderLogicSession::BeginTarget()
{
    dropCandidate();
    const QStringList hosts = mHosts.keys();
    for (const QString& name : hosts)
    {
        sendHostRetire(name);
    }
    mHosts.clear();
    ReturnToLive();
    if (mLive.Get() != nullptr)
    {
        static_cast<void>(mLive->Session.Cancel());
    }
    // The values stay readable for the Project scope until the next plan replaces them.
    mShouldKeepOnlyProject = true;
    mAccepted = {};
    mDraftProblem = {};
    mFields.clear();
    mFieldOrigins.clear();
    mSerials.clear();
    mCauses.clear();
    mPendingChannels.clear();
    mActive = {};
    mStage = Stage::Idle;
    mRender = {};
    mNextRender = {};
    mHasNextRender = false;
    mShouldUpdate = false;
    mFinishing.clear();
    mResults.clear();
    mRunRequest.clear();
    mIsRenderFinished = false;
    mIsFollowNext = false;
    mShouldRequestRender = false;
    ++mTargetSerial;
    publish();
}

bool RenderLogicSession::readPlan(const QJsonObject& logic, Plan& outPlan)
{
    if (outPlan.Tables.Read(logic) == false)
    {
        return false;
    }
    outPlan.Digest = logic.value(QStringLiteral("digest")).toString().toLatin1();
    for (const QJsonValueConstRef channel : logic.value(QStringLiteral("channels")).toArray())
    {
        outPlan.Channels.append(channel.toString());
    }
    const QJsonArray slots = logic.value(QStringLiteral("slots")).toArray();
    for (const QJsonValueConstRef value : slots)
    {
        const QJsonObject row = value.toObject();
        Slot slot;
        slot.Id = row.value(QStringLiteral("id")).toString();
        slot.Name = row.value(QStringLiteral("name")).toString(slot.Id);
        slot.IsField = row.contains(QStringLiteral("field"));
        outPlan.Slots.append(slot);
    }
    for (const QJsonValueConstRef value : logic.value(QStringLiteral("operations")).toArray())
    {
        const QJsonObject row = value.toObject();
        Operation operation;
        operation.Report.Id = row.value(QStringLiteral("id")).toString();
        operation.Trigger = row.value(QStringLiteral("trigger")).toString();
        operation.Cadence = GetRenderScriptTrigger(row.value(QStringLiteral("cadence")));
        operation.IsNative = row.value(QStringLiteral("native")).toBool();
        operation.Channels =
            ReadIndices(row.value(QStringLiteral("channels")).toObject().value(QStringLiteral("inputs")));
        QVector<int32> packed = ReadIndices(row.value(QStringLiteral("outputs")));
        for (const QJsonValueConstRef item : row.value(QStringLiteral("writes")).toArray())
        {
            const QJsonObject write = item.toObject();
            const int32 slot = write.value(QStringLiteral("slot")).toInt(-1);
            operation.Writes.append(
            {
                .Target =
                {
                    .Script = operation.Report.Id,
                    .Producer = write.value(QStringLiteral("producer")).toString(),
                    .Pass = write.value(QStringLiteral("pass")).toString(),
                    .Port = write.value(QStringLiteral("port")).toString(),
                },
                .Slot = slot,
                .Port = write.value(QStringLiteral("id")).toString(),
            });
            packed.append(slot);
        }
        if (operation.IsNative == false)
        {
            const QVector<int32> reads =
                ReadIndices(row.value(QStringLiteral("inputs"))) + ReadIndices(row.value(QStringLiteral("previous")));
            for (const int32 slot : reads)
            {
                callbacks::LayoutKind kind = callbacks::LayoutKind::Float32;
                if (outPlan.Tables.GetScalarKind(slot, kind) == false)
                {
                    return false;
                }
                operation.Inputs.append(kind);
            }
            const QJsonObject script = row.value(QStringLiteral("luau")).toObject();
            for (const QJsonValueConstRef item : script.value(QStringLiteral("outputs")).toArray())
            {
                const int32 position = item.toArray().at(1).toInt(-1);
                Output output;
                if (position < 0 || position >= packed.size() ||
                    outPlan.Tables.GetScalarKind(packed.at(position), output.Kind) == false)
                {
                    return false;
                }
                output.Slot = packed.at(position);
                for (int32 index = 0; index < position; ++index)
                {
                    if (packed.at(index) < 0 || packed.at(index) >= slots.size())
                    {
                        return false;
                    }
                    output.Offset += slots.at(packed.at(index)).toObject().value(QStringLiteral("bytes")).toInt();
                }
                operation.Outputs.append(output);
            }
        }
        if (operation.Trigger != COMPLETION)
        {
            outPlan.Fed.append(ReadIndices(row.value(QStringLiteral("previous"))));
        }
        outPlan.Operations.append(operation);
    }
    const callbacks::SessionPlan plan = outPlan.Tables.GetPlan();
    for (uint32 index = 0; index < plan.Slots.GetSize(); ++index)
    {
        if (plan.Slots[index].CarryFrom != callbacks::NO_SLOT)
        {
            outPlan.Fed.append(static_cast<int32>(index));
        }
    }
    return true;
}

/// Names and the authored order of an otherwise equal plan. True when nothing needs to be loaded.
bool RenderLogicSession::relabel(const QJsonObject& logic)
{
    Plan* planOrNull = mCandidate.Get() != nullptr ? mCandidate.Get() : mLive.Get();
    if (planOrNull == nullptr || mAccepted.isEmpty() == true ||
        mAccepted.value(QStringLiteral("digest")) != logic.value(QStringLiteral("digest")))
    {
        return false;
    }
    QMap<QString, QString> scripts;
    for (const QJsonValueConstRef value : mAccepted.value(QStringLiteral("operations")).toArray())
    {
        const QJsonObject row = value.toObject();
        scripts.insert(row.value(QStringLiteral("id")).toString(), row.value(QStringLiteral("bytecode")).toString());
    }
    for (const QJsonValueConstRef value : logic.value(QStringLiteral("operations")).toArray())
    {
        const QJsonObject row = value.toObject();
        if (scripts.value(row.value(QStringLiteral("id")).toString()) !=
            row.value(QStringLiteral("bytecode")).toString())
        {
            return false;
        }
    }
    const QJsonArray slots = logic.value(QStringLiteral("slots")).toArray();
    for (qsizetype index = 0; index < slots.size() && index < planOrNull->Slots.size(); ++index)
    {
        planOrNull->Slots[index].Name =
            slots.at(index).toObject().value(QStringLiteral("name")).toString(planOrNull->Slots.at(index).Id);
    }
    return true;
}

void RenderLogicSession::Accept(const QJsonValue& logic)
{
    const QJsonObject document = logic.toObject();
    if (document.isEmpty() == true)
    {
        dropCandidate();
        mLive.Reset();
        mActive = {};
        mStage = Stage::Idle;
        mFinishing.clear();
        mAccepted = {};
        mDraftProblem = {};
        ReturnToLive();
        retireUnusedHosts();
        publish();
        return;
    }
    mDraftProblem = document.value(QStringLiteral("problem")).toObject();
    if (mDraftProblem.isEmpty() == false)
    {
        publish();
        return;
    }
    if (relabel(document) == true)
    {
        mAccepted = document;
        publish();
        return;
    }
    dropCandidate();
    Plan* created = new Plan;
    core::UniquePtr<Plan> candidate(created);
    if (readPlan(document, *candidate) == false)
    {
        mDraftProblem.insert(QStringLiteral("message"),
                             QStringLiteral("The project tools and this Editor disagree about the variable tables. "
                                            "Select this Editor's engine in Project > Set Up Project."));
        publish();
        return;
    }
    mAccepted = document;
    assignHosts(document, *candidate);
    mCandidate = Move(candidate);
    prepareCandidate();
    pump();
}

void RenderLogicSession::assignHosts(const QJsonObject& logic, Plan& inoutPlan)
{
    const QJsonArray rows = logic.value(QStringLiteral("operations")).toArray();
    for (qsizetype index = 0; index < inoutPlan.Operations.size(); ++index)
    {
        Operation& operation = inoutPlan.Operations[index];
        if (operation.IsNative == true)
        {
            continue;
        }
        Host host;
        host.Bytecode =
            QByteArray::fromBase64(rows.at(index).toObject().value(QStringLiteral("bytecode")).toString().toLatin1());
        host.Trigger = GetHostTrigger(operation.Trigger);
        for (const Output& output : operation.Outputs)
        {
            host.Outputs.append(output.Kind == callbacks::LayoutKind::UInt32 ? QStringLiteral("UInt32")
                                                                             : QStringLiteral("Float32"));
        }
        if (mLive.Get() != nullptr)
        {
            if (const int32 position = findOperation(operation.Report.Id); position >= 0)
            {
                const QMap<QString, Host>::const_iterator current =
                    mHosts.constFind(mLive->Operations.at(position).HostName);
                if (current != mHosts.constEnd() && current.value().Bytecode == host.Bytecode &&
                    current.value().Trigger == host.Trigger && current.value().Outputs == host.Outputs)
                {
                    operation.HostName = current.key();
                    continue;
                }
            }
        }
        ++mHostSerial;
        host.Name = QStringLiteral("%1:%2").arg(operation.Report.Id).arg(mHostSerial);
        operation.HostName = host.Name;
        mHosts.insert(host.Name, host);
    }
}

void RenderLogicSession::prepareCandidate()
{
    mLoading.clear();
    if (mCandidate.Get() == nullptr || mStopReason.isEmpty() == false)
    {
        return;
    }
    const QVector<Operation>& operations = mCandidate->Operations;
    for (const Operation& operation : operations)
    {
        const QMap<QString, Host>::iterator host = mHosts.find(operation.HostName);
        // An Activated script loads with its inputs. One without bytecode explains itself when it is due.
        if (host == mHosts.end() || host.value().IsLoaded == true || host.value().Trigger == ACTIVATED ||
            host.value().Bytecode.isEmpty() == true)
        {
            continue;
        }
        host.value().Generation = ++mGenerationSerial;
        mLoading.insert(send(makeApply(host.value(), 0, {}), host.key()), host.key());
    }
}

void RenderLogicSession::dropCandidate()
{
    mLoading.clear();
    if (mCandidate.Get() != nullptr)
    {
        mCandidate.Reset();
        retireUnusedHosts();
    }
}

void RenderLogicSession::retireUnusedHosts()
{
    QStringList used;
    for (const Plan* planOrNull : {mLive.Get(), mCandidate.Get()})
    {
        if (planOrNull != nullptr)
        {
            for (const Operation& operation : planOrNull->Operations)
            {
                used.append(operation.HostName);
            }
        }
    }
    const QStringList names = mHosts.keys();
    for (const QString& name : names)
    {
        if (used.contains(name) == false)
        {
            sendHostRetire(name);
            mHosts.remove(name);
        }
    }
}

void RenderLogicSession::sendHostRetire(const QString& name)
{
    if (mStopReason.isEmpty() == true)
    {
        Q_EMIT SendRequested({
            {QStringLiteral("type"), QStringLiteral("retire")},
            {QStringLiteral("id"), 0},
            {QStringLiteral("host"), name},
        });
    }
}

void RenderLogicSession::promoteCandidate()
{
    core::UniquePtr<Plan> previous = Move(mLive);
    mLive = Move(mCandidate);
    mStage = Stage::Update;
    mActive = {};
    Plan& plan = *mLive;
    if (plan.Session.Activate(plan.Tables.GetPlan(), *this) == callbacks::SessionStatus::InvalidPlan)
    {
        mLive = Move(previous);
        mStage = Stage::Idle;
        mDraftProblem.insert(QStringLiteral("message"),
                             QStringLiteral("The variable tables were rejected. Report this draft with Help > Report a "
                                            "Problem. The last accepted version stays live."));
        retireUnusedHosts();
        return;
    }
    ++mPlanCount;
    QStringList reads;
    if (previous.Get() != nullptr)
    {
        uint64 allowed = ~uint64{0};
        const QJsonArray slots = mAccepted.value(QStringLiteral("slots")).toArray();
        if (mShouldKeepOnlyProject == true)
        {
            allowed = 0;
            for (qsizetype index = 0; index < slots.size(); ++index)
            {
                const bool isProject =
                    slots.at(index).toObject().value(QStringLiteral("scope")).toString() == QStringLiteral("Project");
                allowed |= isProject == true ? uint64{1} << index : 0;
            }
        }
        const uint64 kept = plan.Session.Retain(previous->Session, allowed);
        for (qsizetype index = 0; index < plan.Slots.size(); ++index)
        {
            Slot& slot = plan.Slots[index];
            slot.IsKept = ((kept >> index) & 1) != 0;
            for (const Slot& old : previous->Slots)
            {
                if (slot.IsKept == true && old.Id == slot.Id)
                {
                    slot.Source = old.Source;
                    slot.Reason = old.Reason;
                }
            }
        }
        for (Operation& operation : plan.Operations)
        {
            for (const Operation& old : previous->Operations)
            {
                if (old.Report.Id == operation.Report.Id && mShouldKeepOnlyProject == false)
                {
                    const bool isSameShape = old.Inputs == operation.Inputs && old.Trigger == operation.Trigger &&
                                             old.Outputs.size() == operation.Outputs.size();
                    RenderLogicReport fresh;
                    fresh.Id = old.Report.Id;
                    operation.Report = isSameShape == true ? old.Report : fresh;
                    operation.Report.Runs = old.Report.Runs;
                    operation.Report.Message.clear();
                    if (operation.Trigger == COMPLETION && old.Report.Runs != 0)
                    {
                        reads.append(operation.Report.Id);
                    }
                }
            }
        }
    }
    for (const Operation& operation : plan.Operations)
    {
        if (operation.Trigger == COMPLETION && operation.Cadence != QStringLiteral("OnDemand") &&
            reads.contains(operation.Report.Id) == false)
        {
            reads.append(operation.Report.Id);
        }
    }
    mShouldKeepOnlyProject = false;
    mFinishing.clear();
    mResults.clear();
    mRunRequest.clear();
    mIsRenderFinished = false;
    applyFields();
    if (mHasNextRender == false && mRender.Frame != 0)
    {
        // An edit shows its effect at once, on the render that is already on screen.
        mNextRender = mRender;
        mHasNextRender = true;
        mNextCause = QStringLiteral("Edit applied");
    }
    if (mReplay.Id.isEmpty() == false && findOperation(mReplay.Id) < 0)
    {
        ReturnToLive();
    }
    previous.Reset();
    retireUnusedHosts();
    for (const QString& id : reads)
    {
        Q_EMIT ReadRequested(id, true);
    }
}

uint32 RenderLogicSession::send(QJsonObject request, const QString& host)
{
    ++mRequestSerial;
    request.insert(QStringLiteral("id"), ToJson(mRequestSerial));
    request.insert(QStringLiteral("host"), host);
    Q_EMIT SendRequested(request);
    return mRequestSerial;
}

QJsonObject RenderLogicSession::makeApply(const Host& host, uint32 capture, const QVector<float64>& inputs) const
{
    return {
        {QStringLiteral("type"), QStringLiteral("apply")},
        {QStringLiteral("target"), ToJson(mTargetSerial)},
        {QStringLiteral("generation"), ToJson(host.Generation)},
        {QStringLiteral("capture"), ToJson(capture)},
        {QStringLiteral("trigger"), host.Trigger},
        {QStringLiteral("ports"), QJsonArray::fromStringList(host.Outputs)},
        {QStringLiteral("inputs"), ToJson(inputs)},
        {QStringLiteral("bytecode"), QString::fromLatin1(host.Bytecode.toBase64())},
    };
}

/// The events that lead to the operation's own phase, as a player delivers them. A host accepts each serial once.
QJsonObject RenderLogicSession::makeDispatch(Host& inoutHost,
                                             const RenderScriptRender& render,
                                             const QVector<float64>& inputs,
                                             const QVector<float64>& results)
{
    ++inoutHost.Revision;
    QJsonObject event{
        {QStringLiteral("trigger"), inoutHost.Trigger},
        {QStringLiteral("inputs"), ToJson(inputs)},
    };
    QJsonArray events;
    if (inoutHost.Trigger == INPUTS_CHANGED)
    {
        event.insert(QStringLiteral("revision"), ToJson(inoutHost.Revision));
        events.append(event);
    }
    else
    {
        event.insert(QStringLiteral("trigger"), HOST_FRAME);
        event.insert(QStringLiteral("frame"), ToJson(inoutHost.Revision));
        event.insert(QStringLiteral("delta"), mFrameDelta);
        events.append(event);
        if (inoutHost.Trigger != HOST_FRAME)
        {
            event.insert(QStringLiteral("trigger"), BEFORE_RENDER);
            event.insert(QStringLiteral("view"), PREVIEW_VIEW);
            event.insert(QStringLiteral("render"), ToJson(inoutHost.Revision));
            event.insert(QStringLiteral("sample"), ToJson(render.Sample));
            event.insert(QStringLiteral("epoch"), ToJson(render.Epoch));
            events.append(event);
        }
        if (inoutHost.Trigger == RESULTS_READY)
        {
            event.insert(QStringLiteral("trigger"), QStringLiteral("Submitted"));
            event.insert(QStringLiteral("request"), ToJson(inoutHost.Revision));
            events.append(event);
            event.insert(QStringLiteral("trigger"), RESULTS_READY);
            event.insert(QStringLiteral("results"), ToJson(results));
            events.append(event);
        }
    }
    return {
        {QStringLiteral("type"), QStringLiteral("dispatch")},
        {QStringLiteral("generation"), ToJson(inoutHost.Generation)},
        {QStringLiteral("events"), events},
    };
}

uint64 RenderLogicSession::getSerial(const QString& channel) const
{
    if (channel.startsWith(VARIABLE_PREFIX) == true)
    {
        const QString id = channel.sliced(VARIABLE_PREFIX.size());
        for (qsizetype index = 0; index < mLive->Slots.size(); ++index)
        {
            if (mLive->Slots.at(index).Id == id)
            {
                return mLive->Session.GetSlotRecord(static_cast<uint32>(index)).Version;
            }
        }
    }
    return mSerials.value(channel);
}

QString RenderLogicSession::describeReason(Operation& inoutOperation, variables::Reason why)
{
    QStringList changes;
    for (const int32 index : inoutOperation.Channels)
    {
        const QString channel = mLive->Channels.value(index);
        const uint64 serial = getSerial(channel);
        if (inoutOperation.Seen.contains(channel) == true && inoutOperation.Seen.value(channel) != serial)
        {
            QString cause = mCauses.value(channel);
            if (channel.startsWith(VARIABLE_PREFIX) == true)
            {
                const QString id = channel.sliced(VARIABLE_PREFIX.size());
                for (const Slot& slot : mLive->Slots)
                {
                    cause = slot.Id != id          ? cause
                            : slot.IsField == true ? slot.Reason
                                                   : QStringLiteral("%1 changed").arg(slot.Name);
                }
            }
            changes.append(cause);
        }
        inoutOperation.Seen.insert(channel, serial);
    }
    changes.removeAll(QString());
    changes.removeDuplicates();
    switch (why)
    {
        case variables::Reason::FirstUse:
            return inoutOperation.Report.Runs == 0 ? QStringLiteral("First run") : QStringLiteral("Edit applied");
        case variables::Reason::ExplicitRun:
            return QStringLiteral("Run now");
        case variables::Reason::Presentation:
            return QStringLiteral("New frame");
        case variables::Reason::Render:
            return QStringLiteral("New render");
        case variables::Reason::Completion:
            return QStringLiteral("Render completed");
        case variables::Reason::Changed:
            break;
    }
    if (changes.isEmpty() == true)
    {
        return QStringLiteral("An input changed");
    }
    const qsizetype hidden = changes.size() - MAX_NAMED_CHANGES;
    return hidden > 0 ? QStringLiteral("%1 and %2 more")
                            .arg(changes.first(MAX_NAMED_CHANGES).join(QStringLiteral(", ")))
                            .arg(hidden)
                      : changes.join(QStringLiteral(", "));
}

bool RenderLogicSession::Start(const callbacks::Request& request,
                               BorrowedView<uint8>,
                               callbacks::Status& outStatus) noexcept
{
    Operation& operation = mLive->Operations[static_cast<qsizetype>(request.Operation)];
    operation.HasRunSinceRender = true;
    operation.Report.Reused = 0;
    operation.Report.SkipReason.clear();
    operation.Report.Reason = describeReason(operation, request.Context.Why);
    Active active;
    active.Run = request.Context.Run;
    active.Operation = static_cast<int32>(request.Operation);
    active.Context = request.Context;
    usize offset = 0;
    for (const callbacks::LayoutKind kind : operation.Inputs)
    {
        const usize bytes = GetLogicScalarBytes(kind);
        float64 number = 0;
        if (offset + bytes > request.Inputs.GetSize() ||
            ReadLogicScalar(kind, {request.Inputs.GetDataOrNull() + offset, bytes}, number) == false)
        {
            operation.Report.Message = QStringLiteral("An input could not be read. Check the event's variables.");
            outStatus = callbacks::Fail(callbacks::Outcome::InvalidInput, "An input could not be read.");
            return true;
        }
        active.Inputs.append(number);
        offset += bytes;
    }
    QString problem;
    const QMap<QString, Host>::const_iterator host = mHosts.constFind(operation.HostName);
    if (operation.IsNative == true)
    {
        problem = QStringLiteral("C++ callbacks run in View > Logic after Build & Apply, not in this preview. Other "
                                 "events use the variable's default or last value.");
    }
    else if (mStopReason.isEmpty() == false)
    {
        problem = mStopReason;
    }
    else if (host == mHosts.constEnd() || host.value().Bytecode.isEmpty() == true)
    {
        problem = QStringLiteral("This script has no compiled program. Set up the render script provider, then edit or "
                                 "run it again.");
    }
    else if (operation.Trigger == COMPLETION && mResults.contains(operation.Report.Id) == false)
    {
        problem = QStringLiteral("The rendered values were not ready. Run the event again after the render completes.");
    }
    if (problem.isEmpty() == false)
    {
        operation.Report.Message = Move(problem);
        outStatus = callbacks::Fail(callbacks::Outcome::Failed, "The event cannot run here.");
        return true;
    }
    active.Results = mResults.value(operation.Report.Id);
    active.Outputs = QByteArray(static_cast<qsizetype>(request.OutputBytes), '\0');
    // An output the script leaves out keeps its value.
    for (const Output& output : operation.Outputs)
    {
        const BorrowedView<const uint8> value = mLive->Session.GetValue(static_cast<uint32>(output.Slot));
        if (value.IsEmpty() == false)
        {
            std::memcpy(active.Outputs.data() + output.Offset, value.GetDataOrNull(), value.GetSize());
        }
    }
    operation.Report.Bytes = static_cast<uint32>(request.Inputs.GetSize()) + request.OutputBytes +
                             static_cast<uint32>(active.Results.size()) * static_cast<uint32>(sizeof(uint32));
    mActive = Move(active);
    ++mEvaluationCount;
    mRunTimer.start();
    if (host.value().IsLoaded == false || host.value().Trigger == ACTIVATED)
    {
        applyActive();
    }
    else
    {
        dispatchActive();
    }
    return false;
}

void RenderLogicSession::Stop(uint64 run) noexcept
{
    if (mActive.Run == run)
    {
        mActive = {};
    }
}

void RenderLogicSession::applyActive()
{
    Host& host = mHosts[mLive->Operations.at(mActive.Operation).HostName];
    host.Generation = ++mGenerationSerial;
    host.Revision = 0;
    mActive.IsApplying = true;
    mActive.Request =
        send(makeApply(host, 0, host.Trigger == ACTIVATED ? mActive.Inputs : QVector<float64>()), host.Name);
}

void RenderLogicSession::dispatchActive()
{
    Host& host = mHosts[mLive->Operations.at(mActive.Operation).HostName];
    mActive.IsApplying = false;
    const RenderScriptRender& render = mStage == Stage::Finish ? mResultRender : mRender;
    mActive.Request = send(makeDispatch(host, render, mActive.Inputs, mActive.Results), host.Name);
}

void RenderLogicSession::finishActive(const QString& failure, const QJsonArray& commands)
{
    Active active = Move(mActive);
    mActive = {};
    Operation& operation = mLive->Operations[active.Operation];
    RenderLogicReport& report = operation.Report;
    report.LatencyMilliseconds = static_cast<float64>(mRunTimer.nsecsElapsed()) / NANOSECONDS_PER_MILLISECOND;
    QString message = failure;
    QVector<float64> reports;
    QVector<bool> written(operation.Outputs.size(), false);
    for (const QJsonValueConstRef value : commands)
    {
        const qsizetype ordinal = value.toObject().value(QStringLiteral("port")).toInteger();
        const float64 number = value.toObject().value(QStringLiteral("value")).toDouble();
        if (ordinal <= 0 || ordinal > operation.Outputs.size())
        {
            reports.append(number);
            continue;
        }
        const Output& output = operation.Outputs.at(ordinal - 1);
        const QByteArray bytes = PackLogicScalar(output.Kind, number);
        if (bytes.isEmpty() == true)
        {
            message = QStringLiteral("Output %1 received %2, which its type cannot hold.").arg(ordinal).arg(number);
            break;
        }
        std::memcpy(active.Outputs.data() + output.Offset, bytes.constData(), static_cast<usize>(bytes.size()));
        written[ordinal - 1] = true;
    }
    QVector<float64> outputs;
    for (qsizetype index = 0; index < operation.Outputs.size() && message.isEmpty() == true; ++index)
    {
        const Output& output = operation.Outputs.at(index);
        if (written.at(index) == false && mLive->Session.GetValue(static_cast<uint32>(output.Slot)).IsEmpty() == true)
        {
            message = QStringLiteral("The script did not write %1, which has no value yet. Write output %2 or give the "
                                     "variable a default.")
                          .arg(mLive->Slots.at(output.Slot).Name)
                          .arg(index + 1);
            break;
        }
        const usize bytes = GetLogicScalarBytes(output.Kind);
        float64 number = 0;
        static_cast<void>(
            ReadLogicScalar(output.Kind,
                            MakeBytes(active.Outputs.sliced(output.Offset, static_cast<qsizetype>(bytes))),
                            number));
        outputs.append(number);
    }
    const callbacks::Status status = message.isEmpty() == true
                                         ? callbacks::Succeed()
                                         : callbacks::Fail(callbacks::Outcome::Failed, "The script event failed.");
    static_cast<void>(mLive->Session.Complete(active.Run, status, MakeBytes(active.Outputs)));
    const bool isReady =
        mLive->Session.GetOperationStatus(static_cast<uint32>(active.Operation)).Code == callbacks::Outcome::Ready;
    if (message.isEmpty() == true && isReady == false)
    {
        message = QStringLiteral("An output is outside its bounds or not finite. Change the script or the bounds.");
    }
    report.Message = Move(message);
    report.Inputs = active.Inputs;
    report.Results = active.Results;
    ++report.Runs;
    if (isReady == true)
    {
        report.Outputs = outputs;
        report.Reports = reports;
        report.Source = mStage == Stage::Finish ? mResultRender : mRender;
        if (reports.isEmpty() == false)
        {
            if (report.Log.size() == MAX_LOGGED_RUNS)
            {
                report.Log.removeFirst();
            }
            report.Log.append({ .Source = report.Source, .Reason = report.Reason, .Values = reports });
        }
    }
    else if (QMap<QString, Host>::iterator host = mHosts.find(operation.HostName); host != mHosts.end())
    {
        // A stopped script starts again from its accepted program when it is due next.
        host.value().IsLoaded = false;
    }
}

void RenderLogicSession::Receive(const QJsonObject& answer)
{
    const uint32 request = static_cast<uint32>(answer.value(QStringLiteral("id")).toInteger());
    if (request == 0)
    {
        return;
    }
    const QString status = answer.value(QStringLiteral("status")).toString();
    if (request == mReplayRequest)
    {
        receiveReplay(answer);
        return;
    }
    if (mLoading.contains(request) == true)
    {
        const QString name = mLoading.take(request);
        if (status != COMMITTED)
        {
            mDraftProblem = {
                {QStringLiteral("message"),
                 QStringLiteral("%1: %2").arg(name.section(QLatin1Char(':'), 0, 0), DescribeFailure(status))},
                {QStringLiteral("action"), QStringLiteral("GoToCode")},
                {QStringLiteral("subject"), name.section(QLatin1Char(':'), 0, 0)},
                {QStringLiteral("kind"), QStringLiteral("event")},
            };
            mAccepted = {};
            dropCandidate();
        }
        else if (QMap<QString, Host>::iterator host = mHosts.find(name); host != mHosts.end())
        {
            host.value().IsLoaded = true;
        }
        pump();
        return;
    }
    if (mLive.Get() == nullptr || mActive.Run == 0 || request != mActive.Request)
    {
        return;
    }
    Operation& operation = mLive->Operations[mActive.Operation];
    operation.Report.HeapBytes = answer.value(QStringLiteral("bytes")).toInteger();
    if (mActive.IsApplying == true && status == COMMITTED)
    {
        Host& host = mHosts[operation.HostName];
        host.IsLoaded = true;
        if (host.Trigger != ACTIVATED)
        {
            dispatchActive();
            return;
        }
    }
    finishActive(IsAccepted(status) == true ? QString() : DescribeFailure(status),
                 answer.value(QStringLiteral("commands")).toArray());
    pump();
}

void RenderLogicSession::StopProvider(const QString& reason)
{
    mStopReason = reason;
    mLoading.clear();
    for (Host& host : mHosts)
    {
        host.IsLoaded = false;
    }
    if (mReplay.IsRunning == true)
    {
        mReplay.IsRunning = false;
        mReplay.Message = reason;
        mReplayRequest = 0;
    }
    if (mActive.Run != 0)
    {
        finishActive(reason, {});
    }
    pump();
}

void RenderLogicSession::RestartProvider()
{
    mStopReason.clear();
    for (Host& host : mHosts)
    {
        host.IsLoaded = false;
    }
    prepareCandidate();
    if (mLive.Get() != nullptr && mRender.Frame != 0 && mHasNextRender == false && mShouldKeepOnlyProject == false)
    {
        for (qsizetype index = 0; index < mLive->Operations.size(); ++index)
        {
            static_cast<void>(mLive->Session.IsBusy() == false &&
                              mLive->Session.GetOperationState(static_cast<uint32>(index)) ==
                                  callbacks::OperationState::Failed &&
                              mLive->Session.RequestRetry(static_cast<uint32>(index)) == true);
        }
        mStage = mLive->Session.IsBusy() == true ? Stage::Run : mStage;
        mNextRender = mRender;
        mNextCause = QStringLiteral("Provider restarted");
        mHasNextRender = true;
    }
    pump();
}

void RenderLogicSession::SetFields(const QMap<QString, float64>& values, const QMap<QString, QString>& origins)
{
    mFieldOrigins = origins;
    if (values == mFields)
    {
        return;
    }
    mFields = values;
    mShouldUpdate = true;
}

void RenderLogicSession::applyFields()
{
    const callbacks::SessionPlan plan = mLive->Tables.GetPlan();
    for (qsizetype index = 0; index < mLive->Slots.size(); ++index)
    {
        Slot& slot = mLive->Slots[index];
        if (slot.IsField == false)
        {
            continue;
        }
        const uint32 position = static_cast<uint32>(index);
        const callbacks::SlotPlan& layout = plan.Slots[position];
        const bool hasField = mFields.contains(slot.Id);
        callbacks::LayoutKind kind = callbacks::LayoutKind::Float32;
        static_cast<void>(mLive->Tables.GetScalarKind(static_cast<int32>(index), kind));
        const QByteArray bytes = hasField == true ? PackLogicScalar(kind, mFields.value(slot.Id)) : QByteArray();
        const BorrowedView<const uint8> value =
            hasField == true ? MakeBytes(bytes)
                             : BorrowedView<const uint8>(plan.Defaults.GetDataOrNull() + layout.Offset, layout.Bytes);
        const uint64 version = mLive->Session.GetSlotRecord(position).Version;
        slot.Problem.clear();
        if (mLive->Session.SetValue(position, value) == false)
        {
            slot.Problem = QStringLiteral("%1 is %2, which does not fit this variable's type or bounds. Change the "
                                          "World field, or the type or bounds. The last value stays in use.")
                               .arg(mFieldOrigins.value(slot.Id, slot.Name))
                               .arg(mFields.value(slot.Id));
        }
        else if (mLive->Session.GetSlotRecord(position).Version != version)
        {
            slot.Reason = hasField == true ? QStringLiteral("%1 changed").arg(mFieldOrigins.value(slot.Id, slot.Name))
                                           : QStringLiteral("The World has no such field, so the default is used");
            slot.Source = mHasNextRender == true ? mNextRender : mRender;
        }
    }
}

void RenderLogicSession::Change(const QMap<QString, QString>& channels)
{
    for (QMap<QString, QString>::const_iterator channel = channels.constBegin(); channel != channels.constEnd();
         ++channel)
    {
        ++mSerials[channel.key()];
        mCauses.insert(channel.key(), channel.value());
        if (mPendingChannels.contains(channel.key()) == false)
        {
            mPendingChannels.append(channel.key());
        }
    }
    mShouldUpdate = mShouldUpdate == true || channels.isEmpty() == false;
}

void RenderLogicSession::Update()
{
    pump();
}

void RenderLogicSession::PrepareRender(const RenderScriptRender& render, const QString& cause)
{
    // Only the newest render matters to a session that is still busy with an older one.
    mNextRender = render;
    mNextCause = cause;
    mHasNextRender = true;
    pump();
}

bool RenderLogicSession::startStage()
{
    callbacks::Session& session = mLive->Session;
    if (mPendingChannels.isEmpty() == false)
    {
        QVector<uint32> changed;
        for (qsizetype index = 0; index < mLive->Channels.size(); ++index)
        {
            if (mPendingChannels.contains(mLive->Channels.at(index)) == true)
            {
                changed.append(static_cast<uint32>(index));
            }
        }
        mPendingChannels.clear();
        static_cast<void>(session.Change({changed.constData(), static_cast<usize>(changed.size())}));
    }
    applyFields();
    if (mRunRequest.isEmpty() == false)
    {
        const int32 position = findOperation(mRunRequest);
        mRunRequest.clear();
        if (position >= 0 && session.RequestRetry(static_cast<uint32>(position)) == true)
        {
            mIsRenderFinished = false;
            mStage = Stage::Run;
            return true;
        }
    }
    if (mHasNextRender == true)
    {
        mRender = mNextRender;
        mCause = mNextCause;
        mHasNextRender = false;
        mIsFollow = mIsFollowNext;
        mIsFollowNext = false;
        mShouldUpdate = false;
        mFrameDelta =
            mFrameTimer.isValid() == true ? static_cast<float64>(mFrameTimer.elapsed()) / MILLISECONDS_PER_SECOND : 0.0;
        mFrameTimer.start();
        for (Operation& operation : mLive->Operations)
        {
            operation.HasRunSinceRender = false;
        }
        mStage = Stage::Frame;
        return session.RequestFrame();
    }
    if (mFinishing.isEmpty() == false)
    {
        if (IsSameRender(mResultRender, mRender) == false)
        {
            // A newer render replaced the one these values belong to.
            mFinishing.clear();
            mResults.clear();
            return startStage();
        }
        // A further sample of one accumulation completes the same render again; its earlier events do not rerun.
        static_cast<void>(mIsRenderFinished == true && session.Reopen() == true);
        mStage = Stage::Finish;
        mCarryVersion = getCarryVersion();
        uint64 selection = 0;
        for (const QString& id : mFinishing)
        {
            if (const int32 position = findOperation(id); position >= 0)
            {
                selection |= uint64{1} << position;
            }
        }
        return session.RequestFinish(selection);
    }
    if (mShouldUpdate == true)
    {
        mShouldUpdate = false;
        mStage = Stage::Update;
        return session.RequestUpdate();
    }
    return false;
}

void RenderLogicSession::finishStage()
{
    callbacks::Session& session = mLive->Session;
    const Stage finished = mStage;
    mStage = Stage::Idle;
    if (finished == Stage::Frame)
    {
        mStage = Stage::Render;
        static_cast<void>(session.RequestRender());
        return;
    }
    if (finished == Stage::Render)
    {
        mIsRenderFinished = false;
        // A value from before the first render is dated by the render that first used it.
        for (Slot& slot : mLive->Slots)
        {
            slot.Source = slot.Source.Frame == 0 && slot.Reason.isEmpty() == false ? mRender : slot.Source;
        }
        for (Operation& operation : mLive->Operations)
        {
            if (operation.Report.Runs != 0 && operation.Report.Source.Frame == 0)
            {
                operation.Report.Source = mRender;
                for (RenderLogicEntry& entry : operation.Report.Log)
                {
                    entry.Source = mRender;
                }
            }
            if (operation.HasRunSinceRender == false && operation.Report.Runs != 0 && operation.Trigger != COMPLETION)
            {
                ++operation.Report.Reused;
                operation.Report.SkipReason = mCause;
            }
        }
        return;
    }
    if (finished == Stage::Finish)
    {
        mFinishing.clear();
        mResults.clear();
        mIsRenderFinished = true;
        mShouldRequestRender = mIsFollow == false && getCarryVersion() != mCarryVersion;
    }
}

/// Changes when any value does that the next render takes from this completion.
uint64 RenderLogicSession::getCarryVersion() const
{
    uint64 version = 0;
    for (const int32 slot : mLive->Fed)
    {
        version += mLive->Session.GetSlotRecord(static_cast<uint32>(slot)).Version;
    }
    return version;
}

void RenderLogicSession::pump()
{
    if (mIsPumping == true)
    {
        return;
    }
    mIsPumping = true;
    while (true)
    {
        const bool isIdle = mStage == Stage::Idle && mActive.Run == 0;
        if (isIdle == true && mCandidate.Get() != nullptr && mLoading.isEmpty() == true &&
            mStopReason.isEmpty() == true)
        {
            promoteCandidate();
        }
        if (mLive.Get() == nullptr || mShouldKeepOnlyProject == true)
        {
            break;
        }
        if (mStage == Stage::Idle && startStage() == false)
        {
            mStage = Stage::Idle;
            break;
        }
        if (mLive->Session.Advance() == callbacks::SessionStatus::Waiting)
        {
            break;
        }
        finishStage();
    }
    mIsPumping = false;
    publish();
    if (mShouldRequestRender == true)
    {
        mShouldRequestRender = false;
        mIsFollowNext = true;
        Q_EMIT RenderRequested();
    }
}

QVector<RenderScriptProgram> RenderLogicSession::GetReaders() const
{
    QVector<RenderScriptProgram> readers;
    if (mLive.Get() == nullptr || mShouldKeepOnlyProject == true)
    {
        return readers;
    }
    for (const Operation& operation : mLive->Operations)
    {
        if (operation.Trigger == COMPLETION)
        {
            RenderScriptProgram reader;
            reader.Id = operation.Report.Id;
            reader.Trigger = operation.Cadence;
            reader.IsReader = true;
            readers.append(reader);
        }
    }
    return readers;
}

QStringList RenderLogicSession::GetCompletionConsumers(const QStringList& events) const
{
    QStringList consumers;
    if (mLive.Get() == nullptr)
    {
        return consumers;
    }
    // Operations are in dependency order, so one pass follows a chain.
    QStringList written;
    for (const Operation& operation : mLive->Operations)
    {
        bool isDue = events.contains(operation.Report.Id);
        for (const int32 channel : operation.Channels)
        {
            isDue = isDue == true || written.contains(mLive->Channels.value(channel)) == true;
        }
        if (operation.Trigger != COMPLETION || isDue == false)
        {
            continue;
        }
        if (events.contains(operation.Report.Id) == false)
        {
            consumers.append(operation.Report.Id);
        }
        for (const Output& output : operation.Outputs)
        {
            written.append(VARIABLE_PREFIX + mLive->Slots.at(output.Slot).Id);
        }
    }
    return consumers;
}

bool RenderLogicSession::DeliverResults(const RenderScriptRender& producer, const RenderLogicResults& results)
{
    const RenderScriptRender& newest = mHasNextRender == true ? mNextRender : mRender;
    if (mLive.Get() == nullptr || mShouldKeepOnlyProject == true || IsFinishing() == true ||
        results.isEmpty() == true || IsSameRender(producer, newest) == false)
    {
        return false;
    }
    mResultRender = producer;
    mResults = results;
    mFinishing = results.keys();
    pump();
    return true;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the event, then what to show for it.
void RenderLogicSession::FailResult(const QString& id, const QString& message)
{
    if (mLive.Get() != nullptr)
    {
        if (const int32 position = findOperation(id); position >= 0)
        {
            mLive->Operations[position].Report.Message = message;
            publish();
        }
    }
}

bool RenderLogicSession::Run(const QString& id)
{
    const int32 position = mLive.Get() == nullptr || mShouldKeepOnlyProject == true ? -1 : findOperation(id);
    if (position < 0 || mRunRequest.isEmpty() == false || mActive.Run != 0 || mRender.Frame == 0)
    {
        return false;
    }
    if (mLive->Operations.at(position).Trigger == COMPLETION)
    {
        Q_EMIT ReadRequested(id, false);
        return true;
    }
    mRunRequest = id;
    pump();
    return true;
}

bool RenderLogicSession::Cancel()
{
    if (mLive.Get() == nullptr || mActive.Run == 0)
    {
        return false;
    }
    mLive->Operations[mActive.Operation].Report.Message =
        QStringLiteral("Cancelled. The last accepted value stays in use. Run it again when ready.");
    // The provider may still finish the request, so its script starts afresh next time.
    mHosts[mLive->Operations.at(mActive.Operation).HostName].IsLoaded = false;
    static_cast<void>(mLive->Session.Cancel());
    mActive = {};
    mStage = Stage::Idle;
    mFinishing.clear();
    mResults.clear();
    pump();
    return true;
}

bool RenderLogicSession::Replay(const QString& id)
{
    const int32 position = mLive.Get() == nullptr || mShouldKeepOnlyProject == true ? -1 : findOperation(id);
    if (position < 0 || mReplay.IsRunning == true || mStopReason.isEmpty() == false)
    {
        return false;
    }
    const Operation& operation = mLive->Operations.at(position);
    const QMap<QString, Host>::const_iterator host = mHosts.constFind(operation.HostName);
    if (operation.Report.Runs == 0 || operation.IsNative == true || host == mHosts.constEnd() ||
        operation.Report.Inputs.size() != operation.Inputs.size())
    {
        return false;
    }
    mReplay = {};
    mReplay.Id = id;
    mReplay.Source = operation.Report.Source;
    mReplay.Inputs = operation.Report.Inputs;
    mReplay.Results = operation.Report.Results;
    mReplay.IsRunning = true;
    mReplayHost = host.value();
    mReplayHost.Name = REPLAY_HOST;
    mReplayHost.Generation = ++mGenerationSerial;
    mReplayHost.Revision = 0;
    mIsReplayApplying = true;
    ++mCaptureSerial;
    mReplayRequest = send(
        makeApply(mReplayHost, mCaptureSerial, mReplayHost.Trigger == ACTIVATED ? mReplay.Inputs : QVector<float64>()),
        REPLAY_HOST);
    publish();
    return true;
}

void RenderLogicSession::receiveReplay(const QJsonObject& answer)
{
    const QString status = answer.value(QStringLiteral("status")).toString();
    if (mIsReplayApplying == true && status == COMMITTED && mReplayHost.Trigger != ACTIVATED)
    {
        mIsReplayApplying = false;
        mReplayRequest = send(makeDispatch(mReplayHost, mReplay.Source, mReplay.Inputs, mReplay.Results), REPLAY_HOST);
        return;
    }
    mReplayRequest = 0;
    mReplay.IsRunning = false;
    mReplay.Message = IsAccepted(status) == true ? QString() : DescribeFailure(status);
    const int32 position = mLive.Get() == nullptr ? -1 : findOperation(mReplay.Id);
    mReplay.Outputs = position < 0 ? QVector<float64>() : mLive->Operations.at(position).Report.Outputs;
    for (const QJsonValueConstRef value : answer.value(QStringLiteral("commands")).toArray())
    {
        const qsizetype ordinal = value.toObject().value(QStringLiteral("port")).toInteger();
        const float64 number = value.toObject().value(QStringLiteral("value")).toDouble();
        if (ordinal <= 0)
        {
            mReplay.Reports.append(number);
        }
        else if (ordinal <= mReplay.Outputs.size())
        {
            mReplay.Outputs[ordinal - 1] = number;
        }
    }
    sendHostRetire(REPLAY_HOST);
    publish();
}

void RenderLogicSession::ReturnToLive()
{
    if (mReplay.Id.isEmpty() == true)
    {
        return;
    }
    if (mReplay.IsRunning == true)
    {
        sendHostRetire(REPLAY_HOST);
    }
    mReplay = {};
    mReplayRequest = 0;
    publish();
}

void RenderLogicSession::SetBypassed(const QString& id, bool isBypassed)
{
    if (mBypassed.contains(id) == isBypassed)
    {
        return;
    }
    if (isBypassed == true)
    {
        mBypassed.append(id);
    }
    else
    {
        mBypassed.removeAll(id);
    }
    publish();
}

int32 RenderLogicSession::findOperation(const QString& id) const
{
    for (qsizetype index = 0; index < mLive->Operations.size(); ++index)
    {
        if (mLive->Operations.at(index).Report.Id == id)
        {
            return static_cast<int32>(index);
        }
    }
    return -1;
}

QVector<RenderScriptValue> RenderLogicSession::GetValues() const
{
    QVector<RenderScriptValue> values;
    if (mLive.Get() == nullptr || mShouldKeepOnlyProject == true)
    {
        return values;
    }
    for (const Operation& operation : mLive->Operations)
    {
        if (mBypassed.contains(operation.Report.Id) == true)
        {
            continue;
        }
        for (const Write& write : operation.Writes)
        {
            const uint32 slot = static_cast<uint32>(write.Slot);
            callbacks::LayoutKind kind = callbacks::LayoutKind::Float32;
            RenderScriptValue value = write.Target;
            // Before the event has run, the graph draws its authored value.
            if ((mLive->Session.GetSlotRecord(slot).Writer != callbacks::NO_WRITER ||
                 mLive->Slots.at(write.Slot).IsKept == true) &&
                mLive->Tables.GetScalarKind(write.Slot, kind) == true &&
                ReadLogicScalar(kind, mLive->Session.GetValue(slot), value.Value) == true)
            {
                values.append(value);
            }
        }
    }
    return values;
}

RenderLogicReport RenderLogicSession::describeEvent(int32 position) const
{
    const Operation& operation = mLive->Operations.at(position);
    RenderLogicReport report = operation.Report;
    switch (mLive->Session.GetOperationState(static_cast<uint32>(position)))
    {
        case callbacks::OperationState::NotRun:
            report.State = report.Runs == 0 ? RenderLogicState::Unset : RenderLogicState::Previous;
            break;
        case callbacks::OperationState::Running:
            report.State = RenderLogicState::Pending;
            break;
        case callbacks::OperationState::Ready:
            report.State = operation.Trigger == COMPLETION && IsSameRender(report.Source, mRender) == false
                               ? RenderLogicState::Previous
                               : RenderLogicState::Current;
            break;
        case callbacks::OperationState::Failed:
            report.State = RenderLogicState::Failed;
            break;
        case callbacks::OperationState::Blocked:
            report.State = RenderLogicState::Blocked;
            for (const int32 channel : operation.Channels)
            {
                const uint32 slot = mLive->Tables.GetPlan().ChannelSlots[static_cast<usize>(channel)];
                if (slot != callbacks::NO_SLOT && mLive->Session.GetSlotState(slot) == variables::State::Failed)
                {
                    report.Message =
                        QStringLiteral("%1 is unavailable because its event failed. Repair that event first.")
                            .arg(mLive->Slots.at(static_cast<qsizetype>(slot)).Name);
                }
            }
            break;
    }
    return report;
}

RenderLogicValue RenderLogicSession::describeValue(int32 position) const
{
    const Slot& slot = mLive->Slots.at(position);
    const uint32 index = static_cast<uint32>(position);
    const callbacks::SlotRecord record = mLive->Session.GetSlotRecord(index);
    const BorrowedView<const uint8> bytes = mLive->Session.GetValue(index);
    RenderLogicValue value;
    value.Id = slot.Id;
    value.Text = mLive->Tables.DescribeValue(position, bytes);
    value.Version = record.Version;
    value.Bytes = mLive->Tables.GetPlan().Slots[index].Bytes;
    value.Problem = slot.Problem;
    value.Source = slot.Source;
    value.Reason = slot.Reason.isEmpty() == true ? QStringLiteral("Default") : slot.Reason;
    bool isProduced = false;
    for (qsizetype writer = 0; writer < mLive->Operations.size(); ++writer)
    {
        for (const Output& output : mLive->Operations.at(writer).Outputs)
        {
            if (output.Slot != position)
            {
                continue;
            }
            const RenderLogicReport report = describeEvent(static_cast<int32>(writer));
            isProduced = true;
            value.Writer = report.Id;
            value.State = report.State == RenderLogicState::Blocked ? RenderLogicState::Failed : report.State;
            if (record.Writer != callbacks::NO_WRITER)
            {
                value.Reason = report.Reason;
                value.Source = report.Source;
            }
            else if (slot.IsKept == true && value.State != RenderLogicState::Pending)
            {
                value.State = RenderLogicState::Previous;
            }
        }
    }
    if (isProduced == false)
    {
        value.State = bytes.IsEmpty() == true ? RenderLogicState::Unset : RenderLogicState::Current;
        if (slot.IsField == false && record.Version != 0)
        {
            value.Reason = QStringLiteral("Carried from the last completed render");
        }
    }
    return value;
}

QVector<RenderLogicValue> RenderLogicSession::GetVariables() const
{
    QVector<RenderLogicValue> values;
    if (mLive.Get() != nullptr && mShouldKeepOnlyProject == false)
    {
        for (qsizetype index = 0; index < mLive->Slots.size(); ++index)
        {
            if (mLive->Slots.at(index).Id.startsWith(PORT_PREFIX) == false)
            {
                values.append(describeValue(static_cast<int32>(index)));
            }
        }
    }
    return values;
}

RenderLogicValue RenderLogicSession::GetVariable(const QString& id) const
{
    const QVector<RenderLogicValue> values = GetVariables();
    for (const RenderLogicValue& value : values)
    {
        if (value.Id == id)
        {
            return value;
        }
    }
    RenderLogicValue missing;
    missing.Id = id;
    return missing;
}

QByteArray RenderLogicSession::GetPackedValue(const QString& id) const
{
    if (mLive.Get() == nullptr)
    {
        return {};
    }
    for (qsizetype index = 0; index < mLive->Slots.size(); ++index)
    {
        if (mLive->Slots.at(index).Id == id)
        {
            const BorrowedView<const uint8> bytes = mLive->Session.GetValue(static_cast<uint32>(index));
            return QByteArray(reinterpret_cast<const char*>(bytes.GetDataOrNull()),
                              static_cast<qsizetype>(bytes.GetSize()));
        }
    }
    return {};
}

QVector<RenderLogicReport> RenderLogicSession::GetEvents() const
{
    QVector<RenderLogicReport> events;
    if (mLive.Get() != nullptr && mShouldKeepOnlyProject == false)
    {
        for (qsizetype index = 0; index < mLive->Operations.size(); ++index)
        {
            events.append(describeEvent(static_cast<int32>(index)));
        }
    }
    return events;
}

RenderLogicReport RenderLogicSession::GetEvent(const QString& id) const
{
    if (mLive.Get() != nullptr && mShouldKeepOnlyProject == false)
    {
        if (const int32 position = findOperation(id); position >= 0)
        {
            return describeEvent(position);
        }
    }
    RenderLogicReport missing;
    missing.Id = id;
    return missing;
}

QStringList RenderLogicSession::GetWatchedChannels() const
{
    QStringList channels;
    for (const Plan* planOrNull : {mLive.Get(), mCandidate.Get()})
    {
        if (planOrNull != nullptr)
        {
            for (const QString& channel : planOrNull->Channels)
            {
                if (channel.startsWith(VARIABLE_PREFIX) == false && channel.startsWith(PORT_PREFIX) == false &&
                    channels.contains(channel) == false)
                {
                    channels.append(channel);
                }
            }
        }
    }
    return channels;
}

void RenderLogicSession::publish()
{
    if (mIsPumping == true)
    {
        return;
    }
    const QVector<RenderScriptValue> values = GetValues();
    if ((values == mPublished) == false)
    {
        mPublished = values;
        Q_EMIT ValuesChanged();
    }
    Q_EMIT ReportsChanged();
}
} // namespace ludus::editor
