#include "internal/render_graph_shader_interface.h"

#include <ludus/foundation/base/types.h>

#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QShortcut>
#include <QStringList>
#include <QStringView>
#include <QTextCursor>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
// These expressions index declarations in the bundled, renderer-owned Slang files.
// They are a source view, not a general Slang parser or compiler reflection.
QString ReadShaderApi(bool isScene)
{
    QFile file(isScene == true ? QStringLiteral(":/shader-api/scene_shader.slang")
                               : QStringLiteral(":/shader-api/ray_shader.slang"));
    if (file.open(QIODevice::ReadOnly) == false)
    {
        return {};
    }
    QString api = QString::fromUtf8(file.readAll());
    if (isScene == true)
    {
        const QStringList samplingResources{QStringLiteral(":/shader-api/multiple_importance.slang"),
                                            QStringLiteral(":/shader-api/complex.slang"),
                                            QStringLiteral(":/shader-api/double_float.slang"),
                                            QStringLiteral(":/shader-api/orthonormal_basis.slang"),
                                            QStringLiteral(":/shader-api/aperture.slang"),
                                            QStringLiteral(":/shader-api/prepared_categorical.slang"),
                                            QStringLiteral(":/shader-api/stochastic_pairwise_mis.slang"),
                                            QStringLiteral(":/shader-api/stochastic_reuse.slang"),
                                            QStringLiteral(":/shader-api/primary_hit_record.slang"),
                                            QStringLiteral(":/shader-api/scene_query.slang"),
                                            QStringLiteral(":/shader-api/scene_analytic.slang"),
                                            QStringLiteral(":/shader-api/scene_field.slang"),
                                            QStringLiteral(":/shader-api/emitter_chord.slang"),
                                            QStringLiteral(":/shader-api/spectral_sensor.slang"),
                                            QStringLiteral(":/shader-api/wave_field.slang"),
                                            QStringLiteral(":/shader-api/wave_utd_edge.slang"),
                                            QStringLiteral(":/shader-api/scene_edge_hit.slang"),
                                            QStringLiteral(":/shader-api/scene_edge_visibility.slang"),
                                            QStringLiteral(":/shader-api/scene_detector.slang"),
                                            QStringLiteral(":/shader-api/wave_sampling.slang"),
                                            QStringLiteral(":/shader-api/wave_polarization.slang"),
                                            QStringLiteral(":/shader-api/ray_triangle.slang"),
                                            QStringLiteral(":/shader-api/scene_triangle_queries.luslh"),
                                            QStringLiteral(":/shader-api/triangle_loop_queries.luslh"),
                                            QStringLiteral(":/shader-api/compute_bvh_queries.luslh"),
                                            QStringLiteral(":/shader-api/spatial_antialiasing.luslh")};
        for (const QString& resource : samplingResources)
        {
            QFile sampling(resource);
            if (sampling.open(QIODevice::ReadOnly) == false)
            {
                return {};
            }
            api += QLatin1Char('\n') + QString::fromUtf8(sampling.readAll());
        }
    }
    return api;
}

constexpr foundation::int32 BLOCK_INDENT_SPACES = 4;

/// Collapse clang-format hanging indentation from single-statement declarations so they wrap
/// naturally at word boundaries inside the narrow Shader API side panel.
[[nodiscard]] QString CollapseInlineDeclaration(const QString& declaration)
{
    return declaration.simplified();
}

/// Normalise indentation on multi-line struct, interface, and enum blocks so nested source
/// indentation and hanging parameter lists do not push tokens past the narrow panel edge.
[[nodiscard]] QString FormatBlockDeclaration(const QString& declaration)
{
    const QStringList rawLines = declaration.split(QLatin1Char('\n'));
    QStringList formatted;
    formatted.reserve(rawLines.size());
    foundation::int32 braceDepth = 0;
    foundation::int32 parenDepth = 0;
    for (const QString& rawLine : rawLines)
    {
        const QString trimmed = rawLine.trimmed();
        if (trimmed.isEmpty() == true)
        {
            continue;
        }
        if (parenDepth > 0 && formatted.isEmpty() == false)
        {
            formatted.last().append(QLatin1Char(' ') + trimmed);
            if (trimmed.startsWith(QStringLiteral("//")) == false)
            {
                const foundation::int32 delta =
                    static_cast<foundation::int32>(trimmed.count(QLatin1Char('(')) - trimmed.count(QLatin1Char(')')));
                parenDepth = parenDepth + delta > 0 ? parenDepth + delta : 0;
            }
            continue;
        }
        const bool isClosingBrace = trimmed.startsWith(QLatin1Char('}'));
        const foundation::int32 lineDepth = isClosingBrace == true && braceDepth > 0 ? braceDepth - 1 : braceDepth;
        formatted.append(QString(static_cast<qsizetype>(lineDepth) * BLOCK_INDENT_SPACES, QLatin1Char(' ')) + trimmed);
        if (trimmed.startsWith(QStringLiteral("//")) == false)
        {
            const foundation::int32 braceDelta =
                static_cast<foundation::int32>(trimmed.count(QLatin1Char('{')) - trimmed.count(QLatin1Char('}')));
            braceDepth = braceDepth + braceDelta > 0 ? braceDepth + braceDelta : 0;
            const foundation::int32 parenDelta =
                static_cast<foundation::int32>(trimmed.count(QLatin1Char('(')) - trimmed.count(QLatin1Char(')')));
            parenDepth = parenDepth + parenDelta > 0 ? parenDepth + parenDelta : 0;
        }
    }
    return formatted.join(QLatin1Char('\n'));
}

/// Descriptions by function name from the scene interface's LUSL header. The generated Slang view has no comments. The
/// header describes an overload set once, before its first declaration.
[[nodiscard]] QHash<QString, QString> ReadFunctionDescriptions()
{
    QHash<QString, QString> descriptions;
    QFile file(QStringLiteral(":/lusl-sdk/scene_shader.luslh"));
    if (file.open(QIODevice::ReadOnly) == false)
    {
        return descriptions;
    }
    const QString header = QString::fromUtf8(file.readAll());
    const QRegularExpression documented(QStringLiteral("((?:^ *///[^\\n]*\\n)+) *\\w+\\s+([A-Z]\\w*)\\("),
                                        QRegularExpression::MultilineOption);
    QRegularExpressionMatchIterator matches = documented.globalMatch(header);
    while (matches.hasNext() == true)
    {
        const QRegularExpressionMatch match = matches.next();
        descriptions.insert(match.captured(2), match.captured(1).remove(QStringLiteral("///")).simplified());
    }
    return descriptions;
}

QString GetStructDeclaration(const QString& source, QStringView name)
{
    const QRegularExpression expression(
        QStringLiteral("\\bstruct\\s+%1\\s*\\{[^}]*\\};").arg(QRegularExpression::escape(name.toString())));
    return FormatBlockDeclaration(expression.match(source).captured());
}

/// A callback belongs to the technique that names it; a scene compute kernel shares the ray technique's
/// scene interface without being one of its callbacks.
bool UsesTechnique(const QJsonObject& technique, const QJsonObject& program)
{
    const QString stage = program.value(QStringLiteral("stage")).toString();
    return stage == QStringLiteral("compute")
               ? technique.value(QStringLiteral("id")).toString() == QStringLiteral("RendererTriangles.RayTracing")
               : technique.value(stage).toString() == program.value(QStringLiteral("id")).toString();
}

QString DescribeRayInterface(const QJsonObject& program,
                             const QJsonArray& techniques,
                             const QMap<QString, QByteArray>& sources,
                             const QJsonArray& resources)
{
    const QString stage = program.value(QStringLiteral("stage")).toString();
    const QString input = program.value(QStringLiteral("input")).toString();
    const QString output = program.value(QStringLiteral("output")).toString();
    const QString function = program.value(QStringLiteral("function")).toString();
    const bool isScene = output == QStringLiteral("Radiance") || output == QStringLiteral("ScenePayload");
    const bool isLaunch = stage == QStringLiteral("ray_generation") || stage == QStringLiteral("compute");
    QString api = ReadShaderApi(isScene);
    for (const QJsonValueConstRef entry : techniques)
    {
        const QJsonObject technique = entry.toObject();
        if (UsesTechnique(technique, program) == true && technique.value(QStringLiteral("scene_interface"))
                                                                 .toObject()
                                                                 .value(QStringLiteral("visibility_buffer"))
                                                                 .toBool() == true)
        {
            QFile visibility(QStringLiteral(":/shader-api/visibility_buffer.slang"));
            if (visibility.open(QIODevice::ReadOnly) == true)
            {
                api += QString::fromUtf8(visibility.readAll());
            }
            break;
        }
    }
    if (api.isEmpty() == true)
    {
        return QStringLiteral(
            "Shader API unavailable: bundled shader declarations are missing; repair the editor installation.");
    }
    QStringList lines{QStringLiteral("// %1 (%2)").arg(program.value(QStringLiteral("id")).toString(), stage)};
    if (isScene == true)
    {
        lines.append(
            stage == QStringLiteral("compute")
                ? QStringLiteral("// Scene compute pass: one invocation per launch pixel in the ordered ray sequence.\n"
                                 "// Trace with TraceClosest or TestVisibility.\n"
                                 "// There are no hit or miss callbacks: TraceAndShade latches queries.HasFailed.\n"
                                 "// Sample earlier scene passes through read-only ColorTexture members in resources.\n"
                                 "// For example, port diffraction is resources.Diffraction.")
                : QStringLiteral(
                      "// Scene materials enabled.\n"
                      "// Closest-hit material access: MaterialSample material = EvaluateMaterial(scene, hit);\n"
                      "// Author lighting and bounce policy in your callbacks."));
        if (isLaunch == true)
        {
            lines.append(QStringLiteral(
                "// Return linear RGB for automatic color output, or zero for shader-only output.\n"
                "// Shader read/write textures appear by input port name in resources.\n"
                "// PositionPixel and ExtentPixel describe the dispatch. Query GetDimensions for the texture size."));
        }
        QString trailingParameters = isLaunch == true ? QString{} : QStringLiteral(",\n    inout ScenePayload payload");
        const QString source = program.value(QStringLiteral("source")).toString();
        const bool isLusl = source.endsWith(QStringLiteral(".lusl"));
        QJsonObject resourceContract;
        for (const QJsonValueConstRef item : resources)
        {
            if (item.toObject().value(QStringLiteral("program")) == program.value(QStringLiteral("id")))
            {
                resourceContract = item.toObject();
                break;
            }
        }
        const bool hasResources =
            resourceContract.isEmpty() == false || program.value(QStringLiteral("graph_resources")).toBool() == true ||
            (program.contains(QStringLiteral("graph_resources")) == false &&
             sources.value(source).contains((function + QStringLiteral("Resources")).toUtf8()) == true);
        if (isLaunch == true && hasResources == true)
        {
            trailingParameters = QStringLiteral(",\n    %1%2Resources resources")
                                     .arg(isLusl == true ? QStringLiteral("in ") : QString(), function);
            if (resourceContract.isEmpty() == false)
            {
                if (resourceContract.value(QStringLiteral("needs_upgrade")).toBool() == true)
                {
                    lines.append(QStringLiteral("// Choose Add Resource Access to use these connected resources."));
                }
                const QJsonArray fields = resourceContract.value(QStringLiteral("fields")).toArray();
                if (fields.isEmpty() == true)
                {
                    lines.append(QStringLiteral("// No connected named resources."));
                }
                for (const QJsonValueConstRef fieldValue : fields)
                {
                    const QJsonObject field = fieldValue.toObject();
                    const bool isWritable = field.value(QStringLiteral("writable")).toBool();
                    const QString type = field.value(QStringLiteral("type")).toString();
                    const bool isLegacyRaw = field.value(QStringLiteral("legacy_raw")).toBool();
                    const bool isTexture = field.value(QStringLiteral("texture")).toBool();
                    const bool isNativeStructured = field.value(QStringLiteral("native_structured")).toBool();
                    const QString operations =
                        isTexture == true
                            ? (isLusl == true
                                   ? (isWritable == true
                                          ? QStringLiteral(
                                                "Load(positionPixel), Store(positionPixel, value), GetDimensions()")
                                          : QStringLiteral("Load(positionPixel), GetDimensions()"))
                                   : (isWritable == true
                                          ? QStringLiteral("[positionPixel], GetDimensions(width, height)")
                                          : QStringLiteral(
                                                "Load(int3(positionPixel, 0)), GetDimensions(width, height)")))
                        : isNativeStructured == true ? QStringLiteral("[recordIndex].Field")
                        : isLegacyRaw == true
                            ? QStringLiteral("[index], GetDimensions(count, stride)")
                            : (isWritable == true ? QStringLiteral("GetCount(), Load(index), Store(index, value)")
                                                  : QStringLiteral("GetCount(), Load(index)"));
                    lines.append(
                        QStringLiteral("// resources.%1 · %2 · %3\n"
                                       "// %4")
                            .arg(field.value(QStringLiteral("name")).toString(),
                                 isLusl == true && type == QStringLiteral("uint4") ? QStringLiteral("uint32x4") : type,
                                 isWritable == true ? QStringLiteral("read/write") : QStringLiteral("read-only"),
                                 operations));
                    if (field.value(QStringLiteral("external")).toBool() == true)
                    {
                        // The host decides how many records are active; the capacity never bounds a loop over them.
                        lines.append(QStringLiteral("// External input published by the host. Bound loops with "
                                                    "GetActiveCount(); GetCount() is the capacity."));
                    }
                    if (field.value(QStringLiteral("byte_access")).toBool() == true)
                    {
                        lines.append(
                            isWritable == true
                                ? QStringLiteral("// GetByteSize(), LoadWord(byteOffset), StoreWord(byteOffset, word)")
                                : QStringLiteral("// GetByteSize(), LoadWord(byteOffset)"));
                    }
                    const QJsonArray recordArrays = field.value(QStringLiteral("record_arrays")).toArray();
                    for (const QJsonValueConstRef arrayValue : recordArrays)
                    {
                        const QJsonObject array = arrayValue.toObject();
                        const QString name = array.value(QStringLiteral("name")).toString();
                        lines.append(QStringLiteral("// %1 %2[%3] · Load%2(recordIndex, elementIndex)")
                                         .arg(array.value(QStringLiteral("element_type")).toString(), name)
                                         .arg(array.value(QStringLiteral("capacity")).toInt()));
                        if (isWritable == true)
                        {
                            lines.append(QStringLiteral("// Store%1(recordIndex, elementIndex, element)").arg(name));
                        }
                    }
                }
            }
            else
            {
                lines.append(QStringLiteral("// Connected Buffer and texture ports supply the Resources members."));
            }
        }
        lines.append(
            QStringLiteral("%1 %2(\n    %6SceneContext scene,\n    %6%3 %4,\n    inout RayQueryContext queries%5);")
                .arg(isLaunch == true ? (isLusl == true ? QStringLiteral("float32x3") : QStringLiteral("float3"))
                                      : QStringLiteral("void"),
                     function,
                     input,
                     isLaunch == true                  ? QStringLiteral("launch")
                     : stage == QStringLiteral("miss") ? QStringLiteral("ray")
                                                       : QStringLiteral("hit"),
                     trailingParameters,
                     isLusl == true ? QStringLiteral("in ") : QString()));
    }
    else
    {
        lines.append(QStringLiteral("%1 %2(%3 input);")
                         .arg(output == QStringLiteral("Ray") ? QStringLiteral("Ray") : QStringLiteral("float3"),
                              function,
                              input));
    }
    lines.append(GetStructDeclaration(api, input));
    if (isScene == false)
    {
        lines.append(
            QStringLiteral("// Legacy ray interface. Return linear RGB; no automatic lighting.\n"
                           "// For full material properties, right-click the RayTracingPipeline on the canvas\n"
                           "// and choose Enable Scene Materials. Original callbacks are preserved through adapters."));
        if (stage == QStringLiteral("closest_hit"))
        {
            lines.append(QStringLiteral("// Closest-hit material tint: return input.Color.xyz; Color.w is reserved."));
        }
        if (input != QStringLiteral("Ray"))
        {
            lines.append(GetStructDeclaration(api, QStringLiteral("Ray")));
        }
        return lines.join(QStringLiteral("\n\n"));
    }
    const QRegularExpression structures(
        QStringLiteral("\\b(?:struct|interface|enum(?:\\s+class)?)\\s+(\\w+)(?:\\s*:\\s*\\w+)?\\s*\\{[^}]*\\};"));
    QRegularExpressionMatchIterator structureMatches = structures.globalMatch(api);
    while (structureMatches.hasNext() == true)
    {
        const QRegularExpressionMatch match = structureMatches.next();
        if (match.captured(1) != input)
        {
            lines.append(FormatBlockDeclaration(match.captured()));
        }
    }
    QStringList payloadFiles;
    for (const QJsonValueConstRef entry : techniques)
    {
        const QJsonObject technique = entry.toObject();
        if (UsesTechnique(technique, program) == false)
        {
            continue;
        }
        const QJsonObject interface = technique.value(QStringLiteral("scene_interface")).toObject();
        const bool hasCustomPayload = interface.contains(QStringLiteral("payload"));
        const QString payload = hasCustomPayload == true
                                    ? QDir::cleanPath(interface.value(QStringLiteral("payload")).toString())
                                    : QStringLiteral(":/shader-api/scene_payload.slang");
        if (payloadFiles.contains(payload) == true)
        {
            continue;
        }
        payloadFiles.append(payload);
        QByteArray payloadSource = sources.value(payload);
        if (hasCustomPayload == false)
        {
            QFile file(payload);
            if (file.open(QIODevice::ReadOnly) == true)
            {
                payloadSource = file.readAll();
            }
        }
        const QString declaration =
            GetStructDeclaration(QString::fromUtf8(payloadSource), QStringLiteral("ScenePayload"));
        lines.append(
            declaration.isEmpty() == false
                ? QStringLiteral("// %1\n%2")
                      .arg(hasCustomPayload == true ? payload : QStringLiteral("Pipeline default payload"), declaration)
                : QStringLiteral("// ScenePayload declaration unavailable: %1").arg(payload));
    }
    if (payloadFiles.isEmpty() == true)
    {
        lines.append(
            QStringLiteral("// ScenePayload declaration unavailable: no scene_interface payload is assigned."));
    }
    QStringList functions{
        QStringLiteral("SceneQuery TraceAndShade(\n    SceneContext scene,\n    inout RayQueryContext queries,\n"
                       "    Ray ray,\n    inout ScenePayload payload);")};
    // The formatter moves a long return type onto its own line; list it beside the name.
    const QRegularExpression signatures(QStringLiteral("^(\\w+)[ \\n]([A-Z]\\w*(?:<[^>]+>)?\\([^)]*\\))(?=\\s*\\{)"),
                                        QRegularExpression::MultilineOption);
    QRegularExpressionMatchIterator signatureMatches = signatures.globalMatch(api);
    QHash<QString, QString> descriptions = ReadFunctionDescriptions();
    while (signatureMatches.hasNext() == true)
    {
        const QRegularExpressionMatch match = signatureMatches.next();
        const QString name = match.captured(2).section(QLatin1Char('('), 0, 0);
        const QString description = descriptions.take(name);
        if (description.isEmpty() == false)
        {
            functions.append(QStringLiteral("/// ") + description);
        }
        functions.append(
            CollapseInlineDeclaration(match.captured(1) + QLatin1Char(' ') + match.captured(2) + QLatin1Char(';')));
    }
    lines.append(functions.join(QLatin1Char('\n')));
    const QRegularExpression constants(QStringLiteral("^static const [^;]+;"), QRegularExpression::MultilineOption);
    QRegularExpressionMatchIterator constantMatches = constants.globalMatch(api);
    QStringList constantDeclarations;
    while (constantMatches.hasNext() == true)
    {
        constantDeclarations.append(CollapseInlineDeclaration(constantMatches.next().captured()));
    }
    lines.append(constantDeclarations.join(QLatin1Char('\n')));
    return lines.join(QStringLiteral("\n\n"));
}

QString DescribeSchema(const QJsonArray& schemas, const QString& identity)
{
    QStringList lines{identity};
    for (const QJsonValueConstRef entry : schemas)
    {
        const QJsonObject schema = entry.toObject();
        if (schema.value(QStringLiteral("id")).toString() != identity)
        {
            continue;
        }
        const QJsonArray fields = schema.value(QStringLiteral("fields")).toArray();
        for (const QJsonValueConstRef fieldEntry : fields)
        {
            const QJsonObject field = fieldEntry.toObject();
            QString line =
                QStringLiteral("  %1 : %2")
                    .arg(field.value(QStringLiteral("id")).toString(), field.value(QStringLiteral("type")).toString());
            if (schema.value(QStringLiteral("role")).toString() != QStringLiteral("Uniform"))
            {
                const QString semantic = field.value(QStringLiteral("semantic")).toString();
                line += semantic == QStringLiteral("SV_Position")
                            ? QStringLiteral("  [SV_Position, built-in]")
                            : QStringLiteral("  [%1, location %2]")
                                  .arg(semantic, field.value(QStringLiteral("location")).toVariant().toString());
            }
            lines.append(line);
        }
        return lines.join(QLatin1Char('\n'));
    }
    return identity + QStringLiteral("\n  Schema unavailable in this draft.");
}
} // namespace

QString DescribeShaderInterface(const QByteArray& manifest,
                                const QString& sourceFile,
                                const QMap<QString, QByteArray>& sources,
                                const QJsonArray& resources,
                                const QString& selectedProgram)
{
    const QJsonDocument document = QJsonDocument::fromJson(manifest);
    if (document.isObject() == false)
    {
        return QStringLiteral("Shader interface unavailable: the draft build manifest is missing or invalid.");
    }
    const QJsonObject root = document.object();
    const QJsonArray schemas = root.value(QStringLiteral("schemas")).toArray();
    const QJsonArray programs = root.value(QStringLiteral("programs")).toArray();
    QStringList descriptions;
    for (const QJsonValueConstRef entry : programs)
    {
        const QJsonObject program = entry.toObject();
        if ((selectedProgram.isEmpty() == false && program.value(QStringLiteral("id")) != selectedProgram) ||
            QDir::cleanPath(program.value(QStringLiteral("source")).toString()) != QDir::cleanPath(sourceFile))
        {
            continue;
        }
        const QString stage = program.value(QStringLiteral("stage")).toString();
        const QString output = program.value(QStringLiteral("output")).toString();
        if (stage == QStringLiteral("ray_generation") || stage == QStringLiteral("closest_hit") ||
            stage == QStringLiteral("miss") ||
            (stage == QStringLiteral("compute") && output == QStringLiteral("Radiance")))
        {
            descriptions.append(
                DescribeRayInterface(program, root.value(QStringLiteral("techniques")).toArray(), sources, resources));
            continue;
        }
        if (stage != QStringLiteral("vertex") && stage != QStringLiteral("fragment"))
        {
            descriptions.append(QStringLiteral("%1 — %2 (%3)\n"
                                               "Edit the stage interface in the shader source.\n"
                                               "This stage is an authoring draft; the current graph build profile "
                                               "does not execute it.")
                                    .arg(program.value(QStringLiteral("id")).toString(),
                                         program.value(QStringLiteral("function")).toString(),
                                         stage));
            continue;
        }
        QStringList lines{
            QStringLiteral("%1 — %2 (%3)")
                .arg(program.value(QStringLiteral("id")).toString(),
                     program.value(QStringLiteral("function")).toString(),
                     stage),
            QStringLiteral("Inputs"),
            DescribeSchema(schemas, program.value(QStringLiteral("input")).toString()),
            QStringLiteral("\nOutputs"),
        };
        if (stage == QStringLiteral("fragment") && output == QStringLiteral("Color"))
        {
            lines.append(QStringLiteral("Color : float4 → SV_Target0\n  Return RGBA color from the function."));
        }
        else if (stage == QStringLiteral("fragment") && output == QStringLiteral("Depth"))
        {
            lines.append(QStringLiteral(
                "Depth : fixed-function depth\n  The function returns void; rasterization supplies depth.\n"
                "  Depth writes depend on the pipeline recipe."));
        }
        else
        {
            lines.append(DescribeSchema(schemas, output));
        }
        lines.append(QStringLiteral("\nResource inputs (read-only uniforms)"));
        const QJsonArray bindings = program.value(QStringLiteral("bindings")).toArray();
        if (bindings.isEmpty() == true)
        {
            lines.append(QStringLiteral("None declared."));
        }
        for (const QJsonValueConstRef bindingEntry : bindings)
        {
            const QJsonObject binding = bindingEntry.toObject();
            lines.append(QStringLiteral("%1 — slot %2, set 0\n%3")
                             .arg(binding.value(QStringLiteral("id")).toString(),
                                  binding.value(QStringLiteral("slot")).toVariant().toString(),
                                  DescribeSchema(schemas, binding.value(QStringLiteral("schema")).toString())));
        }
        descriptions.append(lines.join(QLatin1Char('\n')));
    }
    return descriptions.isEmpty() == true
               ? QStringLiteral("No shader program declares this source in the draft build manifest.")
               : descriptions.join(QStringLiteral("\n\n"));
}
QWidget* CreateShaderInterfaceView(QPlainTextEdit* textView, QWidget* parent)
{
    QWidget* page = new QWidget(parent);
    QVBoxLayout* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(new QLabel(QStringLiteral("Shader API · Draft declarations"), page));
    page->setToolTip(QStringLiteral(
        "Declarations come from the package draft. Compiled reflection belongs to a specific build artifact."));
    QHBoxLayout* searchRow = new QHBoxLayout;
    QLineEdit* search = new QLineEdit(page);
    search->setObjectName(QStringLiteral("shaderApiSearch"));
    search->setPlaceholderText(QStringLiteral("Find type, field, or function"));
    search->setAccessibleName(QStringLiteral("Find in shader API"));
    search->setClearButtonEnabled(true);
    QPushButton* next = new QPushButton(QStringLiteral("Next"), page);
    next->setObjectName(QStringLiteral("shaderApiFindNext"));
    searchRow->addWidget(search, 1);
    searchRow->addWidget(next);
    layout->addLayout(searchRow);
    textView->setObjectName(QStringLiteral("renderGraphSourceInterface"));
    textView->setReadOnly(true);
    // The side panel is narrow: declarations wrap at its edge (long words anywhere) rather than run past it.
    textView->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    textView->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    textView->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    textView->setAccessibleName(QStringLiteral("Shader API declarations"));
    layout->addWidget(textView, 1);
    const auto find = [textView, search](bool shouldRestart) {
        if (shouldRestart == true)
        {
            textView->moveCursor(QTextCursor::Start);
        }
        search->setToolTip({});
        if (search->text().isEmpty() == true)
        {
            return;
        }
        if (textView->find(search->text()) == false)
        {
            textView->moveCursor(QTextCursor::Start);
            const bool hasMatch = textView->find(search->text());
            search->setToolTip(hasMatch == true ? QString{} : QStringLiteral("No matching declaration."));
        }
    };
    QObject::connect(search, &QLineEdit::textChanged, page, [find]() { find(true); });
    QObject::connect(search, &QLineEdit::returnPressed, page, [find]() { find(false); });
    QObject::connect(next, &QPushButton::clicked, page, [find]() { find(false); });
    QShortcut* shortcut = new QShortcut(QKeySequence::Find, page);
    shortcut->setContext(Qt::WidgetWithChildrenShortcut);
    QObject::connect(shortcut, &QShortcut::activated, page, [search]() {
        search->setFocus();
        search->selectAll();
    });
    return page;
}

void UpdateShaderInterfaceView(QPlainTextEdit& inoutTextView, const QString& source, const QString& declarations)
{
    const bool isSameSource = inoutTextView.property("shaderApiSource").toString() == source;
    if (isSameSource == true && inoutTextView.toPlainText() == declarations)
    {
        return;
    }
    const foundation::int32 verticalPosition = inoutTextView.verticalScrollBar()->value();
    const foundation::int32 horizontalPosition = inoutTextView.horizontalScrollBar()->value();
    inoutTextView.setPlainText(declarations);
    inoutTextView.setProperty("shaderApiSource", source);
    if (isSameSource == true)
    {
        inoutTextView.verticalScrollBar()->setValue(verticalPosition);
        inoutTextView.horizontalScrollBar()->setValue(horizontalPosition);
    }
}
} // namespace ludus::editor
