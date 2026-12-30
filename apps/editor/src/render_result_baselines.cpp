#include "internal/render_result_baselines.h"

#include "design_tokens.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSaveFile>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

#if !defined(Q_OS_WASM)
#    include <QProcess>
#    include <QProcessEnvironment>
#endif

#include <cmath>

namespace ludus::editor
{
using namespace foundation;
namespace
{
#if !defined(Q_OS_WASM)
constexpr int32 BASELINE_TOOL_TIMEOUT_MS = 30000;
constexpr int32 PROCESS_KILL_WAIT_MS = 1000;
constexpr int32 OVERRIDE_PRECISION = 15;
constexpr int32 EXIT_USAGE_ERROR = 2;
#endif
constexpr qint64 MAX_BASELINE_OUTPUT_BYTES = qint64{4} * 1024 * 1024;
constexpr int32 MAX_BASELINE_NAME_LENGTH = 64;
constexpr int32 MAX_METHOD_REVISION = 1'000'000;
constexpr int32 MAX_SEARCH_SUFFIX = 10'000;
constexpr int32 DIALOG_WIDTH = 680;
constexpr int32 COMPARE_OUTPUT_MIN_HEIGHT = 220;
constexpr int32 FIELD_TABLE_MIN_HEIGHT = 140;
constexpr int32 DEFAULT_RECORD_VERSION = 1;
constexpr int32 DEFAULT_SCHEMA_REVISION = 2;
constexpr int32 FLOAT_PRECISION = 6;

enum FieldColumn : int32
{
    IdColumn,
    ValueColumn,
    UnitColumn,
    UncertaintyColumn,
    AbsoluteToleranceColumn,
    RelativeToleranceColumn,
    MinimumDenominatorColumn,
    FieldColumnCount,
};

[[nodiscard]] QString SanitizeName(const QString& raw)
{
    QString cleaned;
    cleaned.reserve(raw.size());
    for (const QChar ch : raw)
    {
        if ((ch >= QLatin1Char('a') && ch <= QLatin1Char('z')) || (ch >= QLatin1Char('A') && ch <= QLatin1Char('Z')) ||
            (ch >= QLatin1Char('0') && ch <= QLatin1Char('9')) || ch == QLatin1Char('-') || ch == QLatin1Char('_'))
        {
            cleaned.append(ch);
        }
        else if (cleaned.isEmpty() == false && cleaned.endsWith(QLatin1Char('-')) == false)
        {
            cleaned.append(QLatin1Char('-'));
        }
    }
    while (cleaned.startsWith(QLatin1Char('-')) == true)
    {
        cleaned.remove(0, 1);
    }
    while (cleaned.endsWith(QLatin1Char('-')) == true)
    {
        cleaned.chop(1);
    }
    if (cleaned.isEmpty() == true)
    {
        cleaned = QStringLiteral("baseline");
    }
    return cleaned.left(MAX_BASELINE_NAME_LENGTH);
}

[[nodiscard]] QString ToRelativePath(const QString& projectRoot, const QString& path)
{
    if (path.isEmpty() == true)
    {
        return {};
    }
    const QFileInfo info(path);
    if (info.isAbsolute() == false)
    {
        return QDir::cleanPath(path).replace(QLatin1Char('\\'), QLatin1Char('/'));
    }
    if (projectRoot.isEmpty() == true)
    {
        return {};
    }
    const QString relative = QDir(projectRoot).relativeFilePath(info.absoluteFilePath());
    if (relative.startsWith(QStringLiteral("..")) == true || QFileInfo(relative).isAbsolute() == true)
    {
        return {};
    }
    return QDir::cleanPath(relative).replace(QLatin1Char('\\'), QLatin1Char('/'));
}

[[nodiscard]] bool ParseOptionalNumber(const QString& text, bool& outHasValue, float64& outValue, QString& outError)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() == true)
    {
        outHasValue = false;
        outValue = 0;
        return true;
    }
    bool isParsed = false;
    const float64 parsed = trimmed.toDouble(&isParsed);
    if (isParsed == false || std::isfinite(parsed) == false)
    {
        outError = QStringLiteral("Enter a finite number instead of '%1'.").arg(trimmed);
        return false;
    }
    outHasValue = true;
    outValue = parsed;
    return true;
}

[[nodiscard]] QString FormatNumber(float64 value)
{
    return QString::number(value, 'g', FLOAT_PRECISION);
}

[[nodiscard]] QString FormatSigned(float64 value)
{
    return (value >= 0 ? QStringLiteral("+") : QString()) + FormatNumber(value);
}

[[nodiscard]] QString DescribeStateKey(RenderLogicState state)
{
    switch (state)
    {
        case RenderLogicState::Unset:
            return QStringLiteral("Unset");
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
    return QStringLiteral("Unset");
}

[[nodiscard]] QString FormatJsonValue(const QJsonValue& value)
{
    if (value.isDouble() == true)
    {
        return FormatNumber(value.toDouble());
    }
    if (value.isBool() == true)
    {
        return value.toBool() == true ? QStringLiteral("true") : QStringLiteral("false");
    }
    if (value.isArray() == true)
    {
        QStringList parts;
        for (const QJsonValueConstRef item : value.toArray())
        {
            parts.append(FormatJsonValue(item));
        }
        return QStringLiteral("[") + parts.join(QStringLiteral(", ")) + QStringLiteral("]");
    }
    if (value.isNull() == true || value.isUndefined() == true)
    {
        return QStringLiteral("missing");
    }
    return value.toString();
}

#if !defined(Q_OS_WASM)
[[nodiscard]] bool RunBaselineCli(const ToolingPaths& tooling,
                                  const QStringList& arguments,
                                  const QByteArray& standardInput,
                                  int32& outExitCode,
                                  QJsonObject& outPayload,
                                  QString& outError)
{
    const QString package = QDir(tooling.ToolingRoot).filePath(QStringLiteral("scripts/python"));
    if (tooling.ToolingRoot.isEmpty() == true ||
        QFileInfo(QDir(package).filePath(QStringLiteral("ludus_tools/render_graph.py"))).isFile() == false)
    {
        outError = QStringLiteral("Project tools are unavailable. Check the SDK tooling directory.");
        outExitCode = -1;
        return false;
    }
    QProcess process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("PYTHONPATH"), package);
    environment.insert(QStringLiteral("PYTHONDONTWRITEBYTECODE"), QStringLiteral("1"));
    environment.insert(QStringLiteral("PYTHONIOENCODING"), QStringLiteral("utf-8"));
    process.setProcessEnvironment(environment);
    process.setProcessChannelMode(QProcess::SeparateChannels);
    const QString python = tooling.PythonPath.isEmpty() == false ? tooling.PythonPath : QStringLiteral("python3");
    QStringList fullArguments{QStringLiteral("-m"),
                              QStringLiteral("ludus_tools"),
                              QStringLiteral("--json"),
                              QStringLiteral("render-graph")};
    fullArguments += arguments;
    process.start(python, fullArguments);
    if (process.waitForStarted(BASELINE_TOOL_TIMEOUT_MS) == false)
    {
        outError = QStringLiteral("Could not start the project tooling process (%1).").arg(process.errorString());
        outExitCode = -1;
        return false;
    }
    if (standardInput.isEmpty() == false)
    {
        const int64 written = process.write(standardInput);
        if (written != standardInput.size())
        {
            process.kill();
            static_cast<void>(process.waitForFinished(PROCESS_KILL_WAIT_MS));
            outError = QStringLiteral("Could not send the baseline record to the tooling process.");
            outExitCode = -1;
            return false;
        }
    }
    process.closeWriteChannel();
    if (process.waitForFinished(BASELINE_TOOL_TIMEOUT_MS) == false)
    {
        process.kill();
        static_cast<void>(process.waitForFinished(PROCESS_KILL_WAIT_MS));
        outError = QStringLiteral("The baseline tooling command timed out.");
        outExitCode = -1;
        return false;
    }
    outExitCode = process.exitCode();
    const QByteArray output = process.readAllStandardOutput();
    if (output.size() > MAX_BASELINE_OUTPUT_BYTES)
    {
        outError = QStringLiteral("The baseline tooling output exceeded the safety limit.");
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument parsed = QJsonDocument::fromJson(output, &parseError);
    if (parseError.error != QJsonParseError::NoError || parsed.isObject() == false)
    {
        const QString stderrText = QString::fromUtf8(process.readAllStandardError()).trimmed();
        outError =
            stderrText.isEmpty() == true ? QStringLiteral("Baseline tool returned unreadable JSON.") : stderrText;
        return false;
    }
    outPayload = parsed.object();
    return true;
}
#endif
} // namespace

QString SuggestRenderBaselineName(const QString& eventId,
                                  const QVector<RenderBaselineEntry>& existing,
                                  const RenderScriptRender& source)
{
    QStringList taken;
    for (const RenderBaselineEntry& entry : existing)
    {
        taken.append(entry.Name);
    }
    const QString stem = SanitizeName(eventId.isEmpty() == true ? QStringLiteral("result") : eventId);
    const QString base = source.Frame > 0 ? SanitizeName(QStringLiteral("%1-f%2").arg(stem).arg(source.Frame)) : stem;
    if (taken.contains(base) == false)
    {
        return base;
    }
    for (int32 suffix = 2; suffix < MAX_SEARCH_SUFFIX; ++suffix)
    {
        const QString tail = QStringLiteral("-%1").arg(suffix);
        const QString candidate = base.left(MAX_BASELINE_NAME_LENGTH - tail.size()) + tail;
        if (taken.contains(candidate) == false)
        {
            return candidate;
        }
    }
    return base;
}

QVector<RenderBaselineField> BuildRenderBaselineFields(const RenderEvent& event,
                                                       const RenderLogicReport& report,
                                                       const QVector<RenderVariable>& variables)
{
    QVector<RenderBaselineField> fields;
    const QStringList writes = event.GetVariables(RenderVariableAccess::Write);
    for (qsizetype index = 0; index < report.Outputs.size(); ++index)
    {
        RenderBaselineField field;
        const qsizetype portOffset = event.Attachment.Ports.size();
        const qsizetype variableIndex = index - portOffset;
        if (variableIndex >= 0 && variableIndex < writes.size())
        {
            field.Id = writes.at(variableIndex);
            field.Label = field.Id;
            for (const RenderVariable& variable : variables)
            {
                if (variable.Id == field.Id)
                {
                    field.Label = variable.GetTitle();
                    field.Unit = variable.Unit;
                    field.Type =
                        variable.Type.isString() == true ? variable.Type.toString() : QStringLiteral("Float64");
                    break;
                }
            }
        }
        else
        {
            field.Id = QStringLiteral("%1.output_%2").arg(event.Attachment.Id).arg(index + 1);
            field.Label = QStringLiteral("Output %1").arg(index + 1);
        }
        field.Value = report.Outputs.at(index);
        fields.append(field);
    }
    if (fields.isEmpty() == true)
    {
        for (qsizetype index = 0; index < report.Reports.size(); ++index)
        {
            RenderBaselineField field;
            field.Id = QStringLiteral("%1.report_%2").arg(event.Attachment.Id).arg(index + 1);
            field.Label = QStringLiteral("Report %1").arg(index + 1);
            field.Value = report.Reports.at(index);
            fields.append(field);
        }
    }
    return fields;
}

bool BuildRenderBaselineRecord(const RenderScriptContext& context,
                               const RenderEvent& event,
                               const RenderLogicReport& report,
                               const QVector<RenderVariable>& variables,
                               const RenderBaselineMetadata& metadata,
                               bool isReplay,
                               bool isSavingBaseline,
                               QJsonObject& outRecord,
                               QString& outError)
{
    if (isSavingBaseline == true && isReplay == true)
    {
        outError = QStringLiteral("A replay cannot be saved as a baseline. Return to Live and save a completed run.");
        return false;
    }
    const bool isIncomplete = report.Runs == 0 || report.State == RenderLogicState::Unset ||
                              report.State == RenderLogicState::Pending || report.State == RenderLogicState::Failed ||
                              report.State == RenderLogicState::Blocked;
    if (isSavingBaseline == true && isIncomplete == true)
    {
        outError = QStringLiteral("Only a completed live run can be saved as a baseline.");
        return false;
    }
    const QVector<RenderBaselineField> fields =
        metadata.Fields.isEmpty() == true ? BuildRenderBaselineFields(event, report, variables) : metadata.Fields;
    if (fields.isEmpty() == true)
    {
        outError = QStringLiteral("This event has no recorded numeric outputs or reports to save.");
        return false;
    }
    QJsonArray jsonFields;
    for (const RenderBaselineField& field : fields)
    {
        if (std::isfinite(field.Value) == false)
        {
            outError = QStringLiteral("Field '%1' contains a nonfinite value and cannot be recorded.").arg(field.Id);
            return false;
        }
        QJsonObject entry{
            {QStringLiteral("id"), field.Id},
            {QStringLiteral("label"), field.Label.isEmpty() == true ? field.Id : field.Label},
            {QStringLiteral("type"), field.Type.isEmpty() == true ? QStringLiteral("Float64") : field.Type},
            {QStringLiteral("unit"), field.Unit},
            {QStringLiteral("value"), field.Value},
        };
        if (field.HasUncertainty == true)
        {
            if (std::isfinite(field.Uncertainty) == false || field.Uncertainty < 0)
            {
                outError = QStringLiteral("Uncertainty for '%1' must be a nonnegative finite number.").arg(field.Id);
                return false;
            }
            entry.insert(QStringLiteral("uncertainty"), field.Uncertainty);
        }
        if (field.HasUncertaintyUnresolved == true)
        {
            entry.insert(QStringLiteral("uncertaintyUnresolved"), true);
        }
        if (field.HasAbsoluteTolerance == true)
        {
            if (std::isfinite(field.AbsoluteTolerance) == false || field.AbsoluteTolerance < 0)
            {
                outError =
                    QStringLiteral("Absolute tolerance for '%1' must be a nonnegative finite number.").arg(field.Id);
                return false;
            }
            entry.insert(QStringLiteral("absoluteTolerance"), field.AbsoluteTolerance);
        }
        if (field.HasRelativeTolerance == true)
        {
            if (std::isfinite(field.RelativeTolerance) == false || field.RelativeTolerance < 0)
            {
                outError =
                    QStringLiteral("Relative tolerance for '%1' must be a nonnegative finite number.").arg(field.Id);
                return false;
            }
            entry.insert(QStringLiteral("relativeTolerance"), field.RelativeTolerance);
        }
        if (field.HasMinimumDenominator == true)
        {
            if (std::isfinite(field.MinimumDenominator) == false || field.MinimumDenominator <= 0)
            {
                outError =
                    QStringLiteral("Minimum denominator for '%1' must be a positive finite number.").arg(field.Id);
                return false;
            }
            entry.insert(QStringLiteral("minimumDenominator"), field.MinimumDenominator);
        }
        jsonFields.append(entry);
    }
    const QString name = metadata.Name.isEmpty() == true ? SanitizeName(event.Attachment.Id) : metadata.Name.trimmed();
    QJsonObject inputs{
        {QStringLiteral("sceneFingerprint"), metadata.SceneFingerprint.trimmed()},
        {QStringLiteral("domainFingerprint"), metadata.DomainFingerprint.trimmed()},
        {QStringLiteral("polarization"), metadata.Polarization.trimmed()},
        {QStringLiteral("quadrature"), metadata.Quadrature.trimmed()},
        {QStringLiteral("extra"), QJsonObject{}},
    };
    if (metadata.HasWavelengthNm == true)
    {
        inputs.insert(QStringLiteral("wavelengthNm"), metadata.WavelengthNm);
    }
    if (metadata.ReceiverExtent.isEmpty() == false)
    {
        QJsonArray extent;
        for (const float64 value : metadata.ReceiverExtent)
        {
            extent.append(value);
        }
        inputs.insert(QStringLiteral("receiverExtent"), extent);
    }
    if (metadata.HasSampleCount == true)
    {
        inputs.insert(QStringLiteral("sampleCount"), static_cast<qint64>(metadata.SampleCount));
    }
    if (metadata.HasSeed == true)
    {
        inputs.insert(QStringLiteral("seed"), static_cast<qint64>(metadata.Seed));
    }
    const QString targetKind =
        context.Target.Kind == GraphBindingTarget::Scene ? QStringLiteral("Scene") : QStringLiteral("World");
    const QString relativeTarget = ToRelativePath(context.ProjectRoot, context.Target.Path);
    const QString relativeGraph = ToRelativePath(context.ProjectRoot, context.Root);
    const QString relativeSource = ToRelativePath(context.ProjectRoot, event.Attachment.Source);
    const QJsonObject provenance{
        {QStringLiteral("targetKind"), targetKind},
        {QStringLiteral("target"), relativeTarget},
        {QStringLiteral("graph"), relativeGraph},
        {QStringLiteral("configuration"), context.Configuration},
        {QStringLiteral("eventId"), event.Attachment.Id},
        {QStringLiteral("source"), relativeSource},
        {QStringLiteral("planDigest"), QString{}},
        {QStringLiteral("frame"), static_cast<qint64>(report.Source.Frame)},
        {QStringLiteral("render"), static_cast<qint64>(report.Source.Render)},
        {QStringLiteral("revision"), static_cast<qint64>(report.Source.Revision)},
        {QStringLiteral("generation"), static_cast<qint64>(report.Source.Generation)},
        {QStringLiteral("sample"), static_cast<qint64>(report.Source.Sample)},
        {QStringLiteral("epoch"), static_cast<qint64>(report.Source.Epoch)},
        {QStringLiteral("isReplay"), isReplay},
        {QStringLiteral("isStale"), false},
        {QStringLiteral("state"), DescribeStateKey(report.State)},
    };
    const QString methodId =
        metadata.MethodId.trimmed().isEmpty() == true ? QStringLiteral("custom") : metadata.MethodId.trimmed();
    const QJsonObject method{
        {QStringLiteral("id"), methodId},
        {QStringLiteral("revision"), metadata.MethodRevision < 0 ? 0 : metadata.MethodRevision},
        {QStringLiteral("label"), metadata.MethodLabel.isEmpty() == true ? methodId : metadata.MethodLabel},
    };
    outRecord = QJsonObject{
        {QStringLiteral("format"), QStringLiteral("ludus-render-result-baseline")},
        {QStringLiteral("version"), DEFAULT_RECORD_VERSION},
        {QStringLiteral("id"), QStringLiteral("baseline-%1").arg(name)},
        {QStringLiteral("name"), name},
        {QStringLiteral("label"), metadata.Label.trimmed().isEmpty() == true ? name : metadata.Label.trimmed()},
        {QStringLiteral("note"), metadata.Note},
        {QStringLiteral("schemaRevision"), DEFAULT_SCHEMA_REVISION},
        {QStringLiteral("method"), method},
        {QStringLiteral("provenance"), provenance},
        {QStringLiteral("inputs"), inputs},
        {QStringLiteral("fields"), jsonFields},
    };
    return true;
}

bool SaveRenderResultBaseline(const ToolingPaths& tooling,
                              const QString& projectRoot,
                              const QJsonObject& record,
                              const QString& name,
                              bool shouldReplace,
                              const QString& captureManifest,
                              QString& outSavedPath,
                              QString& outError,
                              bool& outHasConflict)
{
    outHasConflict = false;
#if defined(Q_OS_WASM)
    static_cast<void>(tooling);
    static_cast<void>(projectRoot);
    static_cast<void>(record);
    static_cast<void>(name);
    static_cast<void>(shouldReplace);
    static_cast<void>(captureManifest);
    static_cast<void>(outSavedPath);
    outError = QStringLiteral("Saving render baselines requires the desktop Editor.");
    return false;
#else
    QStringList arguments{QStringLiteral("save-baseline"), QStringLiteral("--project"), projectRoot};
    if (name.trimmed().isEmpty() == false)
    {
        arguments << QStringLiteral("--name") << name.trimmed();
    }
    if (shouldReplace == true)
    {
        arguments.append(QStringLiteral("--replace"));
    }
    if (captureManifest.trimmed().isEmpty() == false)
    {
        arguments << QStringLiteral("--capture-manifest") << captureManifest.trimmed();
    }
    int32 exitCode = 0;
    QJsonObject payload;
    const QByteArray bytes = QJsonDocument(record).toJson(QJsonDocument::Compact);
    if (RunBaselineCli(tooling, arguments, bytes, exitCode, payload, outError) == false)
    {
        return false;
    }
    if (exitCode != 0 || payload.contains(QStringLiteral("error")) == true)
    {
        const QJsonObject error = payload.value(QStringLiteral("error")).toObject();
        outHasConflict = error.value(QStringLiteral("code")).toString() == QStringLiteral("Conflict");
        outError = error.value(QStringLiteral("message")).toString(QStringLiteral("Could not save baseline."));
        return false;
    }
    outSavedPath = payload.value(QStringLiteral("baseline")).toObject().value(QStringLiteral("path")).toString();
    return true;
#endif
}

bool ListRenderResultBaselines(const ToolingPaths& tooling,
                               const QString& projectRoot,
                               QVector<RenderBaselineEntry>& outEntries,
                               QString& outError)
{
    outEntries.clear();
#if defined(Q_OS_WASM)
    static_cast<void>(tooling);
    static_cast<void>(projectRoot);
    outError = QStringLiteral("Listing render baselines requires the desktop Editor.");
    return false;
#else
    int32 exitCode = 0;
    QJsonObject payload;
    if (RunBaselineCli(tooling,
                       {QStringLiteral("list-baselines"), QStringLiteral("--project"), projectRoot},
                       {},
                       exitCode,
                       payload,
                       outError) == false)
    {
        return false;
    }
    if (exitCode != 0 || payload.contains(QStringLiteral("error")) == true)
    {
        outError = payload.value(QStringLiteral("error"))
                       .toObject()
                       .value(QStringLiteral("message"))
                       .toString(QStringLiteral("Could not list baselines."));
        return false;
    }
    for (const QJsonValueConstRef item : payload.value(QStringLiteral("baselines")).toArray())
    {
        const QJsonObject object = item.toObject();
        RenderBaselineEntry entry;
        entry.Path = object.value(QStringLiteral("path")).toString();
        entry.Name = object.value(QStringLiteral("name")).toString();
        entry.Label = object.value(QStringLiteral("label")).toString();
        entry.IsValid = object.value(QStringLiteral("valid")).toBool();
        entry.Error = object.value(QStringLiteral("error")).toString();
        entry.EventId = object.value(QStringLiteral("eventId")).toString();
        entry.FieldCount = object.value(QStringLiteral("fieldCount")).toInt();
        entry.ContentSha256 = object.value(QStringLiteral("contentSha256")).toString();
        entry.HasCaptureComparison = object.value(QStringLiteral("hasCaptureComparison")).toBool();
        const QJsonObject method = object.value(QStringLiteral("method")).toObject();
        entry.MethodId = method.value(QStringLiteral("id")).toString();
        entry.MethodRevision = method.value(QStringLiteral("revision")).toInt();
        outEntries.append(entry);
    }
    return true;
#endif
}

RenderBaselineComparisonResult CompareRenderResultBaseline(const ToolingPaths& tooling,
                                                           const QString& projectRoot,
                                                           const QJsonObject& candidateRecord,
                                                           const RenderBaselineComparisonOptions& options)
{
    RenderBaselineComparisonResult result;
#if defined(Q_OS_WASM)
    static_cast<void>(tooling);
    static_cast<void>(projectRoot);
    static_cast<void>(candidateRecord);
    static_cast<void>(options);
    result.Error = QStringLiteral("Comparing render baselines requires the desktop Editor.");
    return result;
#else
    QStringList arguments{QStringLiteral("compare-baseline"),
                          QStringLiteral("--project"),
                          projectRoot,
                          QStringLiteral("--baseline"),
                          options.BaselineNameOrPath,
                          QStringLiteral("--candidate"),
                          options.CandidateFilePath.isEmpty() == true ? QStringLiteral("-")
                                                                      : options.CandidateFilePath};
    for (const QString& method : options.AllowedMethods)
    {
        if (method.trimmed().isEmpty() == false)
        {
            arguments << QStringLiteral("--allow-method") << method.trimmed();
        }
    }
    for (QMap<QString, float64>::const_iterator item = options.AbsoluteTolerances.constBegin();
         item != options.AbsoluteTolerances.constEnd();
         ++item)
    {
        arguments << QStringLiteral("--abs-tol")
                  << QStringLiteral("%1=%2").arg(item.key()).arg(item.value(), 0, 'g', OVERRIDE_PRECISION);
    }
    for (QMap<QString, float64>::const_iterator item = options.RelativeTolerances.constBegin();
         item != options.RelativeTolerances.constEnd();
         ++item)
    {
        arguments << QStringLiteral("--rel-tol")
                  << QStringLiteral("%1=%2").arg(item.key()).arg(item.value(), 0, 'g', OVERRIDE_PRECISION);
    }
    for (QMap<QString, float64>::const_iterator item = options.MinimumDenominators.constBegin();
         item != options.MinimumDenominators.constEnd();
         ++item)
    {
        arguments << QStringLiteral("--min-denom")
                  << QStringLiteral("%1=%2").arg(item.key()).arg(item.value(), 0, 'g', OVERRIDE_PRECISION);
    }
    if (options.ReportPath.isEmpty() == false)
    {
        arguments << QStringLiteral("--report") << options.ReportPath;
    }
    const QByteArray inputBytes = options.CandidateFilePath.isEmpty() == true
                                      ? QJsonDocument(candidateRecord).toJson(QJsonDocument::Compact)
                                      : QByteArray{};
    QJsonObject payload;
    if (RunBaselineCli(tooling, arguments, inputBytes, result.ExitCode, payload, result.Error) == false)
    {
        return result;
    }
    if (payload.contains(QStringLiteral("error")) == true || result.ExitCode >= EXIT_USAGE_ERROR)
    {
        result.Error = payload.value(QStringLiteral("error"))
                           .toObject()
                           .value(QStringLiteral("message"))
                           .toString(QStringLiteral("Could not compare against the selected baseline."));
        return result;
    }
    result.Report = payload.value(QStringLiteral("comparison")).toObject();
    result.Verdict = result.Report.value(QStringLiteral("verdict")).toString();
    result.SummaryText = FormatRenderBaselineComparison(result.Report);
    result.IsOk = result.Report.isEmpty() == false;
    return result;
#endif
}

QString FormatRenderBaselineComparison(const QJsonObject& report)
{
    const QJsonObject baseline = report.value(QStringLiteral("baseline")).toObject();
    const QJsonObject candidate = report.value(QStringLiteral("candidate")).toObject();
    const QJsonObject baseMethod = baseline.value(QStringLiteral("method")).toObject();
    const QJsonObject candMethod = candidate.value(QStringLiteral("method")).toObject();
    QStringList lines;
    lines.append(QStringLiteral("Verdict: %1").arg(report.value(QStringLiteral("verdict")).toString()));
    lines.append(
        QStringLiteral("Baseline: %1 (%2 r%3)")
            .arg(baseline.value(QStringLiteral("name")).toString(), baseMethod.value(QStringLiteral("id")).toString())
            .arg(baseMethod.value(QStringLiteral("revision")).toInt()));
    lines.append(
        QStringLiteral("Candidate: %1 (%2 r%3)")
            .arg(candidate.value(QStringLiteral("name")).toString(), candMethod.value(QStringLiteral("id")).toString())
            .arg(candMethod.value(QStringLiteral("revision")).toInt()));
    const QJsonArray incompatibilities = report.value(QStringLiteral("incompatibilities")).toArray();
    if (incompatibilities.isEmpty() == false)
    {
        lines.append(QStringLiteral("Incompatibilities:"));
        for (const QJsonValueConstRef item : incompatibilities)
        {
            const QJsonObject entry = item.toObject();
            lines.append(QStringLiteral("  - %1: %2 Repair: %3")
                             .arg(entry.value(QStringLiteral("field")).toString(),
                                  entry.value(QStringLiteral("message")).toString(),
                                  entry.value(QStringLiteral("repair")).toString()));
        }
    }
    lines.append(QStringLiteral("Fields:"));
    for (const QJsonValueConstRef item : report.value(QStringLiteral("fields")).toArray())
    {
        const QJsonObject field = item.toObject();
        const QString unit = field.value(QStringLiteral("unit")).toString();
        const QString unitText = unit.isEmpty() == true ? QString() : QLatin1Char(' ') + unit;
        QString line = QStringLiteral("  - %1%2: %3 (baseline=%4, candidate=%5")
                           .arg(field.value(QStringLiteral("id")).toString(),
                                unitText,
                                field.value(QStringLiteral("verdict")).toString(),
                                FormatJsonValue(field.value(QStringLiteral("baseline"))),
                                FormatJsonValue(field.value(QStringLiteral("candidate"))));
        if (field.contains(QStringLiteral("signedDifference")) == true)
        {
            line += QStringLiteral(", signed=%1, abs=%2")
                        .arg(FormatSigned(field.value(QStringLiteral("signedDifference")).toDouble()),
                             FormatNumber(field.value(QStringLiteral("absoluteDifference")).toDouble()));
            if (field.value(QStringLiteral("isRelativeAvailable")).toBool() == true &&
                field.value(QStringLiteral("relativeDifference")).isDouble() == true)
            {
                line += QStringLiteral(", rel=%1")
                            .arg(FormatSigned(field.value(QStringLiteral("relativeDifference")).toDouble()));
            }
            else if (field.value(QStringLiteral("relativeStatus")).toString() ==
                     QStringLiteral("guarded_zero_denominator"))
            {
                line += QStringLiteral(", rel=guarded");
            }
        }
        line.append(QLatin1Char(')'));
        lines.append(line);
        for (const QJsonValueConstRef reason : field.value(QStringLiteral("reasons")).toArray())
        {
            lines.append(QStringLiteral("      ") + reason.toString());
        }
    }
    const QJsonArray differences = report.value(QStringLiteral("differences")).toArray();
    if (differences.isEmpty() == false)
    {
        lines.append(QStringLiteral("Differences:"));
        for (const QJsonValueConstRef item : differences)
        {
            const QJsonObject diff = item.toObject();
            lines.append(QStringLiteral("  - [%1] %2")
                             .arg(diff.value(QStringLiteral("classification")).toString(),
                                  diff.value(QStringLiteral("message")).toString()));
        }
    }
    return lines.join(QLatin1Char('\n'));
}

RenderBaselineSaveDialog::RenderBaselineSaveDialog(const ToolingPaths& tooling,
                                                   const RenderScriptContext& context,
                                                   const RenderEvent& event,
                                                   const RenderLogicReport& report,
                                                   const QVector<RenderVariable>& variables,
                                                   bool isReplay,
                                                   QWidget* parentOrNull)
    : QDialog(parentOrNull), mTooling(tooling), mContext(context), mEvent(event), mReport(report),
      mVariables(variables), mIsReplay(isReplay), mName(new QLineEdit(this)), mLabel(new QLineEdit(this)),
      mNote(new QLineEdit(this)), mMethodId(new QLineEdit(QStringLiteral("custom"), this)),
      mMethodRevision(new QSpinBox(this)), mSceneFingerprint(new QLineEdit(this)),
      mDomainFingerprint(new QLineEdit(this)), mWavelengthNm(new QLineEdit(this)), mPolarization(new QLineEdit(this)),
      mReceiverExtent(new QLineEdit(this)), mQuadrature(new QLineEdit(this)), mSampleCount(new QLineEdit(this)),
      mSeed(new QLineEdit(this)), mCaptureManifest(new QLineEdit(this)), mFieldsTable(new QTableWidget(this)),
      mError(new QLabel(this)), mSaveButton(new QPushButton(QStringLiteral("Save Baseline"), this))
{
    setObjectName(QStringLiteral("renderBaselineSaveDialog"));
    setWindowTitle(QStringLiteral("Save Result as Baseline"));
    setMinimumWidth(DIALOG_WIDTH);
    QString listError;
    static_cast<void>(ListRenderResultBaselines(mTooling, mContext.ProjectRoot, mExisting, listError));
    mName->setObjectName(QStringLiteral("renderBaselineName"));
    mName->setText(SuggestRenderBaselineName(mEvent.Attachment.Id, mExisting, mReport.Source));
    mLabel->setObjectName(QStringLiteral("renderBaselineLabel"));
    mLabel->setText(mEvent.Attachment.Id);
    mNote->setObjectName(QStringLiteral("renderBaselineNote"));
    mMethodId->setObjectName(QStringLiteral("renderBaselineMethodId"));
    mMethodRevision->setObjectName(QStringLiteral("renderBaselineMethodRevision"));
    mMethodRevision->setRange(1, MAX_METHOD_REVISION);
    mMethodRevision->setValue(1);
    mSceneFingerprint->setObjectName(QStringLiteral("renderBaselineSceneFingerprint"));
    mDomainFingerprint->setObjectName(QStringLiteral("renderBaselineDomainFingerprint"));
    mWavelengthNm->setObjectName(QStringLiteral("renderBaselineWavelength"));
    mPolarization->setObjectName(QStringLiteral("renderBaselinePolarization"));
    mReceiverExtent->setObjectName(QStringLiteral("renderBaselineExtent"));
    mReceiverExtent->setPlaceholderText(QStringLiteral("e.g. 1.0, 1.0"));
    mQuadrature->setObjectName(QStringLiteral("renderBaselineQuadrature"));
    mSampleCount->setObjectName(QStringLiteral("renderBaselineSampleCount"));
    if (mReport.Source.Sample > 0)
    {
        mSampleCount->setText(QString::number(mReport.Source.Sample));
    }
    mSeed->setObjectName(QStringLiteral("renderBaselineSeed"));
    mCaptureManifest->setObjectName(QStringLiteral("renderBaselineCaptureManifest"));
    mCaptureManifest->setPlaceholderText(QStringLiteral("Optional project-relative comparison.json"));
    QPushButton* browseManifest = new QPushButton(QStringLiteral("Browse..."), this);
    browseManifest->setObjectName(QStringLiteral("renderBaselineBrowseManifest"));
    QHBoxLayout* manifestRow = new QHBoxLayout;
    manifestRow->addWidget(mCaptureManifest, 1);
    manifestRow->addWidget(browseManifest);

    QFormLayout* form = new QFormLayout;
    form->addRow(QStringLiteral("Name"), mName);
    form->addRow(QStringLiteral("Label"), mLabel);
    form->addRow(QStringLiteral("Note"), mNote);
    form->addRow(QStringLiteral("Method ID"), mMethodId);
    form->addRow(QStringLiteral("Method revision"), mMethodRevision);
    form->addRow(QStringLiteral("Scene fingerprint"), mSceneFingerprint);
    form->addRow(QStringLiteral("Domain fingerprint"), mDomainFingerprint);
    form->addRow(QStringLiteral("Wavelength (nm)"), mWavelengthNm);
    form->addRow(QStringLiteral("Polarization"), mPolarization);
    form->addRow(QStringLiteral("Receiver extent"), mReceiverExtent);
    form->addRow(QStringLiteral("Quadrature"), mQuadrature);
    form->addRow(QStringLiteral("Sample count"), mSampleCount);
    form->addRow(QStringLiteral("Seed"), mSeed);
    form->addRow(QStringLiteral("Capture comparison"), manifestRow);

    const QVector<RenderBaselineField> fields = BuildRenderBaselineFields(mEvent, mReport, mVariables);
    mFieldsTable->setObjectName(QStringLiteral("renderBaselineFields"));
    mFieldsTable->setColumnCount(FieldColumnCount);
    mFieldsTable->setHorizontalHeaderLabels({QStringLiteral("Field ID"),
                                             QStringLiteral("Value"),
                                             QStringLiteral("Unit"),
                                             QStringLiteral("Uncertainty"),
                                             QStringLiteral("Abs tol"),
                                             QStringLiteral("Rel tol"),
                                             QStringLiteral("Min denom")});
    mFieldsTable->setRowCount(static_cast<int32>(fields.size()));
    mFieldsTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    mFieldsTable->horizontalHeader()->setSectionResizeMode(IdColumn, QHeaderView::ResizeToContents);
    mFieldsTable->horizontalHeader()->setSectionResizeMode(ValueColumn, QHeaderView::ResizeToContents);
    mFieldsTable->horizontalHeader()->setSectionResizeMode(UnitColumn, QHeaderView::ResizeToContents);
    mFieldsTable->setMinimumHeight(FIELD_TABLE_MIN_HEIGHT);
    for (int32 row = 0; row < fields.size(); ++row)
    {
        const RenderBaselineField& field = fields.at(row);
        QTableWidgetItem* idItem = new QTableWidgetItem(field.Id);
        idItem->setFlags(idItem->flags() & ~Qt::ItemIsEditable);
        idItem->setData(Qt::UserRole, field.Label);
        idItem->setData(Qt::UserRole + 1, field.Type);
        QTableWidgetItem* valueItem = new QTableWidgetItem(FormatNumber(field.Value));
        valueItem->setFlags(valueItem->flags() & ~Qt::ItemIsEditable);
        valueItem->setData(Qt::UserRole, field.Value);
        mFieldsTable->setItem(row, IdColumn, idItem);
        mFieldsTable->setItem(row, ValueColumn, valueItem);
        mFieldsTable->setItem(row, UnitColumn, new QTableWidgetItem(field.Unit));
        mFieldsTable->setItem(row, UncertaintyColumn, new QTableWidgetItem);
        mFieldsTable->setItem(row, AbsoluteToleranceColumn, new QTableWidgetItem);
        mFieldsTable->setItem(row, RelativeToleranceColumn, new QTableWidgetItem);
        mFieldsTable->setItem(row, MinimumDenominatorColumn, new QTableWidgetItem);
    }

    mError->setObjectName(QStringLiteral("renderBaselineSaveError"));
    mError->setProperty("visualRole", QStringLiteral("error"));
    mError->setWordWrap(true);
    mError->setVisible(false);
    mSaveButton->setObjectName(QStringLiteral("renderBaselineSaveAccept"));
    mSaveButton->setDefault(true);
    QPushButton* cancel = new QPushButton(QStringLiteral("Cancel"), this);
    QHBoxLayout* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    buttons->addWidget(cancel);
    buttons->addWidget(mSaveButton);

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setSpacing(design::SPACING_SMALL);
    layout->addLayout(form);
    layout->addWidget(mFieldsTable, 1);
    layout->addWidget(mError);
    layout->addLayout(buttons);

    connect(browseManifest, &QPushButton::clicked, this, &RenderBaselineSaveDialog::browseCaptureManifest);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(mSaveButton, &QPushButton::clicked, this, &RenderBaselineSaveDialog::save);
}

void RenderBaselineSaveDialog::browseCaptureManifest()
{
    const QString chosen = QFileDialog::getOpenFileName(this,
                                                        QStringLiteral("Select Capture Comparison Manifest"),
                                                        mContext.ProjectRoot,
                                                        QStringLiteral("Comparison manifests (*.json)"));
    if (chosen.isEmpty() == true)
    {
        return;
    }
    const QString relative = ToRelativePath(mContext.ProjectRoot, chosen);
    if (relative.isEmpty() == true)
    {
        mError->setText(QStringLiteral("Choose a comparison.json located inside the project directory."));
        mError->setVisible(true);
        return;
    }
    mCaptureManifest->setText(relative);
    mError->setVisible(false);
}

bool RenderBaselineSaveDialog::readMetadata(RenderBaselineMetadata& outMetadata, QString& outError) const
{
    outMetadata.Name = mName->text().trimmed();
    outMetadata.Label = mLabel->text().trimmed();
    outMetadata.Note = mNote->text();
    outMetadata.MethodId = mMethodId->text().trimmed();
    outMetadata.MethodRevision = mMethodRevision->value();
    outMetadata.SceneFingerprint = mSceneFingerprint->text().trimmed();
    outMetadata.DomainFingerprint = mDomainFingerprint->text().trimmed();
    outMetadata.Polarization = mPolarization->text().trimmed();
    outMetadata.Quadrature = mQuadrature->text().trimmed();
    outMetadata.CaptureManifest = mCaptureManifest->text().trimmed();
    if (ParseOptionalNumber(mWavelengthNm->text(), outMetadata.HasWavelengthNm, outMetadata.WavelengthNm, outError) ==
        false)
    {
        return false;
    }
    const QString extentText = mReceiverExtent->text().trimmed();
    if (extentText.isEmpty() == false)
    {
        for (const QString& part : extentText.split(QLatin1Char(',')))
        {
            bool hasValue = false;
            float64 value = 0;
            if (ParseOptionalNumber(part, hasValue, value, outError) == false || hasValue == false || value <= 0)
            {
                outError = QStringLiteral("Receiver extent must list 1 to 3 positive comma-separated numbers.");
                return false;
            }
            outMetadata.ReceiverExtent.append(value);
        }
    }
    if (mSampleCount->text().trimmed().isEmpty() == false)
    {
        bool isOk = false;
        const uint32 samples = mSampleCount->text().trimmed().toUInt(&isOk);
        if (isOk == false)
        {
            outError = QStringLiteral("Sample count must be a nonnegative whole number.");
            return false;
        }
        outMetadata.HasSampleCount = true;
        outMetadata.SampleCount = samples;
    }
    if (mSeed->text().trimmed().isEmpty() == false)
    {
        bool isOk = false;
        const uint32 seed = mSeed->text().trimmed().toUInt(&isOk);
        if (isOk == false)
        {
            outError = QStringLiteral("Seed must be a nonnegative whole number.");
            return false;
        }
        outMetadata.HasSeed = true;
        outMetadata.Seed = seed;
    }
    for (int32 row = 0; row < mFieldsTable->rowCount(); ++row)
    {
        RenderBaselineField field;
        const QTableWidgetItem* idItem = mFieldsTable->item(row, IdColumn);
        const QTableWidgetItem* valueItem = mFieldsTable->item(row, ValueColumn);
        field.Id = idItem->text();
        field.Label = idItem->data(Qt::UserRole).toString();
        field.Type = idItem->data(Qt::UserRole + 1).toString();
        field.Value = valueItem->data(Qt::UserRole).toDouble();
        field.Unit = mFieldsTable->item(row, UnitColumn)->text().trimmed();
        if (ParseOptionalNumber(mFieldsTable->item(row, UncertaintyColumn)->text(),
                                field.HasUncertainty,
                                field.Uncertainty,
                                outError) == false ||
            ParseOptionalNumber(mFieldsTable->item(row, AbsoluteToleranceColumn)->text(),
                                field.HasAbsoluteTolerance,
                                field.AbsoluteTolerance,
                                outError) == false ||
            ParseOptionalNumber(mFieldsTable->item(row, RelativeToleranceColumn)->text(),
                                field.HasRelativeTolerance,
                                field.RelativeTolerance,
                                outError) == false ||
            ParseOptionalNumber(mFieldsTable->item(row, MinimumDenominatorColumn)->text(),
                                field.HasMinimumDenominator,
                                field.MinimumDenominator,
                                outError) == false)
        {
            return false;
        }
        outMetadata.Fields.append(field);
    }
    return true;
}

void RenderBaselineSaveDialog::save()
{
    mError->setVisible(false);
    RenderBaselineMetadata metadata;
    QString error;
    if (readMetadata(metadata, error) == false)
    {
        mError->setText(error);
        mError->setVisible(true);
        return;
    }
    QJsonObject record;
    if (BuildRenderBaselineRecord(mContext, mEvent, mReport, mVariables, metadata, mIsReplay, true, record, error) ==
        false)
    {
        mError->setText(error);
        mError->setVisible(true);
        return;
    }
    bool shouldReplace = false;
    bool hasConflict = false;
    QString savedPath;
    if (SaveRenderResultBaseline(mTooling,
                                 mContext.ProjectRoot,
                                 record,
                                 metadata.Name,
                                 false,
                                 metadata.CaptureManifest,
                                 savedPath,
                                 error,
                                 hasConflict) == false)
    {
        if (hasConflict == false)
        {
            mError->setText(error);
            mError->setVisible(true);
            return;
        }
        QMessageBox confirm(QMessageBox::Warning,
                            QStringLiteral("Replace Existing Baseline?"),
                            QStringLiteral("A baseline named '%1' already exists. Replacing it will overwrite the "
                                           "accepted reference record.")
                                .arg(metadata.Name),
                            QMessageBox::Yes | QMessageBox::Cancel,
                            this);
        confirm.button(QMessageBox::Yes)->setText(QStringLiteral("Replace"));
        confirm.setDefaultButton(QMessageBox::Cancel);
        if (confirm.exec() != QMessageBox::Yes)
        {
            return;
        }
        shouldReplace = true;
        if (SaveRenderResultBaseline(mTooling,
                                     mContext.ProjectRoot,
                                     record,
                                     metadata.Name,
                                     shouldReplace,
                                     metadata.CaptureManifest,
                                     savedPath,
                                     error,
                                     hasConflict) == false)
        {
            mError->setText(error);
            mError->setVisible(true);
            return;
        }
    }
    mSavedPath = savedPath;
    mSavedName = metadata.Name;
    accept();
}

RenderBaselineCompareDialog::RenderBaselineCompareDialog(const ToolingPaths& tooling,
                                                         const RenderScriptContext& context,
                                                         const RenderEvent& event,
                                                         const RenderLogicReport& report,
                                                         const QVector<RenderVariable>& variables,
                                                         bool isReplay,
                                                         QWidget* parentOrNull)
    : QDialog(parentOrNull), mTooling(tooling), mContext(context), mEvent(event), mReport(report),
      mVariables(variables), mIsReplay(isReplay), mBaselineCombo(new QComboBox(this)),
      mBaselineStatus(new QLabel(this)),
      mUseCurrent(new QRadioButton(QStringLiteral("Current completed result"), this)),
      mUseFile(new QRadioButton(QStringLiteral("Recorded candidate file"), this)), mCandidatePath(new QLineEdit(this)),
      mBrowseCandidate(new QPushButton(QStringLiteral("Browse..."), this)), mAllowedMethods(new QLineEdit(this)),
      mAbsoluteToleranceOverride(new QLineEdit(this)), mRelativeToleranceOverride(new QLineEdit(this)),
      mError(new QLabel(this)), mOutput(new QPlainTextEdit(this)),
      mCompareButton(new QPushButton(QStringLiteral("Compare"), this)),
      mExportButton(new QPushButton(QStringLiteral("Export Report..."), this))
{
    setObjectName(QStringLiteral("renderBaselineCompareDialog"));
    setWindowTitle(QStringLiteral("Compare Result Against Baseline"));
    setMinimumWidth(DIALOG_WIDTH);
    mBaselineCombo->setObjectName(QStringLiteral("renderBaselineSelect"));
    mBaselineStatus->setObjectName(QStringLiteral("renderBaselineStatus"));
    mBaselineStatus->setWordWrap(true);
    mUseCurrent->setObjectName(QStringLiteral("renderBaselineUseCurrent"));
    mUseFile->setObjectName(QStringLiteral("renderBaselineUseFile"));
    mUseCurrent->setChecked(mReport.Runs > 0);
    mUseFile->setChecked(mReport.Runs == 0);
    mCandidatePath->setObjectName(QStringLiteral("renderBaselineCandidatePath"));
    mBrowseCandidate->setObjectName(QStringLiteral("renderBaselineBrowseCandidate"));
    mAllowedMethods->setObjectName(QStringLiteral("renderBaselineAllowedMethods"));
    mAllowedMethods->setPlaceholderText(QStringLiteral("Optional comma-separated method IDs, e.g. slice"));
    mAbsoluteToleranceOverride->setObjectName(QStringLiteral("renderBaselineAbsTolOverride"));
    mAbsoluteToleranceOverride->setPlaceholderText(QStringLiteral("Display-only override (all fields)"));
    mRelativeToleranceOverride->setObjectName(QStringLiteral("renderBaselineRelTolOverride"));
    mRelativeToleranceOverride->setPlaceholderText(QStringLiteral("Display-only override (all fields)"));
    mError->setObjectName(QStringLiteral("renderBaselineCompareError"));
    mError->setProperty("visualRole", QStringLiteral("error"));
    mError->setWordWrap(true);
    mError->setVisible(false);
    mOutput->setObjectName(QStringLiteral("renderBaselineCompareOutput"));
    mOutput->setReadOnly(true);
    mOutput->setMinimumHeight(COMPARE_OUTPUT_MIN_HEIGHT);
    mCompareButton->setObjectName(QStringLiteral("renderBaselineCompareAccept"));
    mCompareButton->setDefault(true);
    mExportButton->setObjectName(QStringLiteral("renderBaselineExportReport"));
    mExportButton->setEnabled(false);

    QHBoxLayout* candidateRow = new QHBoxLayout;
    candidateRow->addWidget(mCandidatePath, 1);
    candidateRow->addWidget(mBrowseCandidate);
    QFormLayout* form = new QFormLayout;
    form->addRow(QStringLiteral("Baseline"), mBaselineCombo);
    form->addRow(QString(), mBaselineStatus);
    form->addRow(QStringLiteral("Candidate"), mUseCurrent);
    form->addRow(QString(), mUseFile);
    form->addRow(QStringLiteral("Candidate file"), candidateRow);
    form->addRow(QStringLiteral("Allowed methods"), mAllowedMethods);
    form->addRow(QStringLiteral("Abs tolerance"), mAbsoluteToleranceOverride);
    form->addRow(QStringLiteral("Rel tolerance"), mRelativeToleranceOverride);

    QPushButton* closeButton = new QPushButton(QStringLiteral("Close"), this);
    QHBoxLayout* buttons = new QHBoxLayout;
    buttons->addWidget(mExportButton);
    buttons->addStretch(1);
    buttons->addWidget(closeButton);
    buttons->addWidget(mCompareButton);

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setSpacing(design::SPACING_SMALL);
    layout->addLayout(form);
    layout->addWidget(mError);
    layout->addWidget(mOutput, 1);
    layout->addLayout(buttons);

    connect(mUseFile, &QRadioButton::toggled, this, [this](bool isFile) {
        mCandidatePath->setEnabled(isFile);
        mBrowseCandidate->setEnabled(isFile);
    });
    mCandidatePath->setEnabled(mUseFile->isChecked());
    mBrowseCandidate->setEnabled(mUseFile->isChecked());
    connect(mBaselineCombo, &QComboBox::currentIndexChanged, this, [this](int32 index) {
        if (index >= 0 && index < mEntries.size())
        {
            const RenderBaselineEntry& entry = mEntries.at(index);
            mBaselineStatus->setText(entry.IsValid == true ? QStringLiteral("%1 (%2 r%3, %4 field(s))")
                                                                 .arg(entry.Path, entry.MethodId)
                                                                 .arg(entry.MethodRevision)
                                                                 .arg(entry.FieldCount)
                                                           : QStringLiteral("Invalid baseline: %1").arg(entry.Error));
        }
    });
    connect(mBrowseCandidate, &QPushButton::clicked, this, &RenderBaselineCompareDialog::browseCandidate);
    connect(mCompareButton, &QPushButton::clicked, this, &RenderBaselineCompareDialog::runComparison);
    connect(mExportButton, &QPushButton::clicked, this, &RenderBaselineCompareDialog::exportReport);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::accept);
    reloadBaselines();
}

void RenderBaselineCompareDialog::reloadBaselines()
{
    mBaselineCombo->clear();
    QString error;
    if (ListRenderResultBaselines(mTooling, mContext.ProjectRoot, mEntries, error) == false)
    {
        mError->setText(error);
        mError->setVisible(true);
        return;
    }
    for (const RenderBaselineEntry& entry : mEntries)
    {
        mBaselineCombo->addItem(entry.IsValid == true ? entry.Name : QStringLiteral("%1 [Invalid]").arg(entry.Name),
                                entry.Name);
    }
    if (mEntries.isEmpty() == true)
    {
        mBaselineStatus->setText(QStringLiteral("No saved baselines in this project yet."));
    }
}

void RenderBaselineCompareDialog::browseCandidate()
{
    const QString chosen = QFileDialog::getOpenFileName(this,
                                                        QStringLiteral("Select Recorded Candidate"),
                                                        mContext.ProjectRoot,
                                                        QStringLiteral("Render results (*.luresult.json *.json)"));
    if (chosen.isEmpty() == false)
    {
        mCandidatePath->setText(chosen);
    }
}

void RenderBaselineCompareDialog::runComparison()
{
    mError->setVisible(false);
    mExportButton->setEnabled(false);
    const int32 index = mBaselineCombo->currentIndex();
    if (index < 0 || index >= mEntries.size())
    {
        mError->setText(QStringLiteral("Save or select a baseline first."));
        mError->setVisible(true);
        return;
    }
    RenderBaselineComparisonOptions options;
    options.BaselineNameOrPath = mEntries.at(index).Name;
    for (const QString& method : mAllowedMethods->text().split(QLatin1Char(',')))
    {
        if (method.trimmed().isEmpty() == false)
        {
            options.AllowedMethods.append(method.trimmed());
        }
    }
    QJsonObject candidateRecord;
    QString error;
    if (mUseFile->isChecked() == true)
    {
        options.CandidateFilePath = mCandidatePath->text().trimmed();
        if (options.CandidateFilePath.isEmpty() == true)
        {
            mError->setText(QStringLiteral("Choose a recorded candidate JSON file."));
            mError->setVisible(true);
            return;
        }
    }
    else
    {
        RenderBaselineMetadata metadata;
        metadata.Name = QStringLiteral("live-%1").arg(SanitizeName(mEvent.Attachment.Id));
        metadata.Fields = BuildRenderBaselineFields(mEvent, mReport, mVariables);
        if (BuildRenderBaselineRecord(mContext,
                                      mEvent,
                                      mReport,
                                      mVariables,
                                      metadata,
                                      mIsReplay,
                                      false,
                                      candidateRecord,
                                      error) == false)
        {
            mError->setText(error);
            mError->setVisible(true);
            return;
        }
    }
    bool hasAbs = false;
    float64 absTol = 0;
    bool hasRel = false;
    float64 relTol = 0;
    if (ParseOptionalNumber(mAbsoluteToleranceOverride->text(), hasAbs, absTol, error) == false ||
        ParseOptionalNumber(mRelativeToleranceOverride->text(), hasRel, relTol, error) == false)
    {
        mError->setText(error);
        mError->setVisible(true);
        return;
    }
    if (hasAbs == true || hasRel == true)
    {
        QStringList fieldIds;
        if (mUseFile->isChecked() == true)
        {
            QFile file(options.CandidateFilePath);
            if (file.open(QIODevice::ReadOnly) == true)
            {
                const QJsonObject candJson = QJsonDocument::fromJson(file.read(MAX_BASELINE_OUTPUT_BYTES)).object();
                for (const QJsonValueConstRef item : candJson.value(QStringLiteral("fields")).toArray())
                {
                    const QString id = item.toObject().value(QStringLiteral("id")).toString();
                    if (id.isEmpty() == false)
                    {
                        fieldIds.append(id);
                    }
                }
            }
        }
        else
        {
            for (const RenderBaselineField& field : BuildRenderBaselineFields(mEvent, mReport, mVariables))
            {
                fieldIds.append(field.Id);
            }
        }
        for (const QString& fieldId : fieldIds)
        {
            if (hasAbs == true)
            {
                options.AbsoluteTolerances.insert(fieldId, absTol);
            }
            if (hasRel == true)
            {
                options.RelativeTolerances.insert(fieldId, relTol);
            }
        }
    }
    mLastResult = CompareRenderResultBaseline(mTooling, mContext.ProjectRoot, candidateRecord, options);
    if (mLastResult.IsOk == false)
    {
        mError->setText(mLastResult.Error);
        mError->setVisible(true);
        mOutput->clear();
        return;
    }
    mOutput->setPlainText(mLastResult.SummaryText);
    mExportButton->setEnabled(true);
}

void RenderBaselineCompareDialog::exportReport()
{
    if (mLastResult.IsOk == false)
    {
        return;
    }
    const QString destination = QFileDialog::getSaveFileName(this,
                                                             QStringLiteral("Export Comparison Report"),
                                                             mContext.ProjectRoot,
                                                             QStringLiteral("JSON reports (*.json)"));
    if (destination.isEmpty() == true)
    {
        return;
    }
    QSaveFile file(destination);
    if (file.open(QIODevice::WriteOnly) == false ||
        file.write(QJsonDocument(mLastResult.Report).toJson(QJsonDocument::Indented)) < 0 || file.commit() == false)
    {
        mError->setText(QStringLiteral("Could not write comparison report '%1'.").arg(destination));
        mError->setVisible(true);
    }
}
} // namespace ludus::editor
