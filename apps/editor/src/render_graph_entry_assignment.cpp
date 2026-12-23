#include "internal/render_graph_document.h"
#include "internal/render_graph_shader_creation.h"
#include "internal/render_graph_shader_edits.h"
#include "internal/render_graph_shader_entries.h"
#include "internal/render_graph_shader_includes.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

namespace ludus::editor
{
namespace
{
QJsonObject FindProgram(const QByteArray& bytes, const RenderGraphNodeStage& stage)
{
    QJsonObject result;
    for (const QJsonValueConstRef value :
         QJsonDocument::fromJson(bytes).object().value(QStringLiteral("programs")).toArray())
    {
        const QJsonObject program = value.toObject();
        if (program.value(QStringLiteral("id")) == stage.Program)
        {
            if (result.isEmpty() == false || program.value(QStringLiteral("stage")) != stage.Stage ||
                program.value(QStringLiteral("function")) != stage.Function ||
                ResolveRenderGraphSourcePath(stage.Manifest, program.value(QStringLiteral("source")).toString()) !=
                    stage.Source)
            {
                return {};
            }
            result = program;
        }
    }
    return result;
}

bool HasSameSource(const QString& manifest, const QJsonObject& program, const ShaderEntryEdit& edit)
{
    return ResolveRenderGraphSourcePath(manifest, program.value(QStringLiteral("source")).toString()) ==
               edit.Stage.Source &&
           program.value(QStringLiteral("function")) == edit.Function;
}

// A caller can be in a header, including one reached through another source in the package.
// Fail closed on a possible call or prototype, even if the currently selected build omits it.
bool CanDeleteEntry(const RenderGraphSnapshot& snapshot, const ShaderEntryEdit& edit, QString& outError)
{
    const QRegularExpression call(QStringLiteral("\\b%1\\s*\\(").arg(QRegularExpression::escape(edit.Function)));
    for (QMap<QString, QByteArray>::const_iterator file = snapshot.Files.constBegin();
         file != snapshot.Files.constEnd();
         ++file)
    {
        if (IsRenderGraphShaderSource(file.key()) == false || file.key() == edit.Stage.Source)
        {
            continue;
        }
        const QString text = MaskShaderComments(QString::fromLatin1(file.value()), true);
        // Independent source files frequently have their own ShaderMain.
        if (text.contains(call) == true && FindShaderDefinitionLine(file.value(), edit.Function) == 0)
        {
            outError = QStringLiteral("Check %1 for another declaration or call to %2. Remove the reference or keep "
                                      "the source and unassign this row.")
                           .arg(file.key(), edit.Function);
            return false;
        }
    }
    return true;
}

QString MakeProgramId(const QSet<QString>& taken, const QString& function)
{
    const QString prefix = QStringLiteral("Shader_") + function;
    QString name = prefix.left(RenderGraphDocument::MAX_IDENTIFIER_LENGTH);
    for (qsizetype number = 2; taken.contains(name) == true; ++number)
    {
        const QString suffix = QLatin1Char('_') + QString::number(number);
        name = prefix.left(RenderGraphDocument::MAX_IDENTIFIER_LENGTH - suffix.size()) + suffix;
    }
    return name;
}
} // namespace

ShaderEntryChoices ListShaderEntries(const RenderGraphDocument& document, const RenderGraphNodeStage& stage)
{
    const QJsonObject program = FindProgram(document.GetDraft(stage.Manifest), stage);
    if (program.isEmpty() == true || stage.Problem.isEmpty() == false)
    {
        return {{},
                stage.Problem.isEmpty() == false ? stage.Problem
                                                 : QStringLiteral("Choose a unique registered program.")};
    }
    return ListShaderEntries(document.GetDraft(stage.Source), program);
}

RenderGraphDocumentStatus PrepareEntryAssignment(RenderGraphSnapshot& inoutSnapshot,
                                                 QJsonObject& inoutNode,
                                                 const ShaderEntryEdit& edit,
                                                 QString& outError)
{
    const RenderGraphNodeStage& stage = edit.Stage;
    const QJsonObject original = FindProgram(inoutSnapshot.Files.value(stage.Manifest), stage);
    QJsonArray shaders = inoutNode.value(QStringLiteral("shaders")).toArray();
    qsizetype row = -1;
    for (qsizetype index = 0; index < shaders.size(); ++index)
    {
        if (shaders.at(index).toObject().value(QStringLiteral("id")) == stage.Slot)
        {
            if (row >= 0)
            {
                outError = QStringLiteral("Give each shader row a unique ID before editing entry points.");
                return RenderGraphDocumentStatus::Malformed;
            }
            row = index;
        }
    }
    if (stage.Variant.isEmpty() == false)
    {
        outError = QStringLiteral(
                       "An option controls %1. Change %2 in Options or remove that option before editing this slot.")
                       .arg(stage.Slot, stage.Variant);
        return RenderGraphDocumentStatus::Conflict;
    }
    if (row < 0 || original.isEmpty() == true ||
        shaders.at(row).toObject().value(QStringLiteral("program")) != stage.Program ||
        shaders.at(row).toObject().value(QStringLiteral("stage")) != stage.Stage ||
        inoutSnapshot.Files.contains(stage.Source) == false)
    {
        outError = QStringLiteral("Reselect the shader row and check that its program and source exist in %1.")
                       .arg(stage.Manifest);
        return RenderGraphDocumentStatus::Conflict;
    }
    if (edit.Action == ShaderEntryAction::Unassign)
    {
        shaders.removeAt(row);
        inoutNode.insert(QStringLiteral("shaders"), shaders);
        return RenderGraphDocumentStatus::Ok;
    }
    if (PrepareShaderEntrySource(inoutSnapshot.Files[stage.Source], original, edit, outError) == false)
    {
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    if (edit.Action == ShaderEntryAction::Delete)
    {
        if (edit.Function == stage.Function)
        {
            shaders.removeAt(row);
            inoutNode.insert(QStringLiteral("shaders"), shaders);
        }
        // The caller checks all remaining references after replacing this row in the candidate.
        return RenderGraphDocumentStatus::Ok;
    }
    QJsonObject manifest = QJsonDocument::fromJson(inoutSnapshot.Files.value(stage.Manifest)).object();
    QJsonArray programs = manifest.value(QStringLiteral("programs")).toArray();
    QJsonObject replacement = original;
    replacement.insert(QStringLiteral("function"), edit.Function);
    QString assignment;
    QSet<QString> taken;
    for (QMap<QString, QByteArray>::const_iterator file = inoutSnapshot.Files.constBegin();
         file != inoutSnapshot.Files.constEnd();
         ++file)
    {
        if (file.key().endsWith(QStringLiteral(".lushader.json")) == false)
        {
            continue;
        }
        const QJsonObject owner = QJsonDocument::fromJson(file.value()).object();
        if (owner.value(QStringLiteral("programs")).isArray() == false)
        {
            outError = QStringLiteral("Repair the program list in %1 before adding an entry.").arg(file.key());
            return RenderGraphDocumentStatus::Malformed;
        }
        QSet<QString> identifiers;
        for (const QJsonValueConstRef value : owner.value(QStringLiteral("programs")).toArray())
        {
            const QJsonObject program = value.toObject();
            const QString id = program.value(QStringLiteral("id")).toString();
            if (id.isEmpty() == true || identifiers.contains(id) == true)
            {
                outError = QStringLiteral("Give each program in %1 a unique ID before assigning an entry point.")
                               .arg(file.key());
                return RenderGraphDocumentStatus::Malformed;
            }
            identifiers.insert(id);
            taken.insert(id);
            if (HasSameSource(file.key(), program, edit) == false)
            {
                continue;
            }
            if (edit.Action == ShaderEntryAction::Add)
            {
                outError = QStringLiteral("%1 already registers %2 in %3. Choose another function name.")
                               .arg(file.key(), edit.Function, stage.Source);
                return RenderGraphDocumentStatus::Conflict;
            }
            if (file.key() == stage.Manifest)
            {
                replacement.insert(QStringLiteral("id"), id);
                if (program != replacement || assignment.isEmpty() == false)
                {
                    outError = QStringLiteral("The registration for %1 in %2 is ambiguous or uses a different "
                                              "interface. Assign its Program ID explicitly or add a new entry point.")
                                   .arg(edit.Function, stage.Manifest);
                    return RenderGraphDocumentStatus::Conflict;
                }
                assignment = id;
            }
        }
    }
    if (assignment.isEmpty() == true)
    {
        assignment = MakeProgramId(taken, edit.Function);
        replacement.insert(QStringLiteral("id"), assignment);
        programs.append(replacement);
        const RenderGraphDocumentStatus status =
            GrowShaderBudgets(manifest, programs.size(), stage.Manifest, &outError);
        if (status != RenderGraphDocumentStatus::Ok)
        {
            return status;
        }
        manifest.insert(QStringLiteral("programs"), programs);
        inoutSnapshot.Files.insert(stage.Manifest, EncodeCanonicalJson(manifest));
    }
    QJsonObject shader = shaders.at(row).toObject();
    shader.insert(QStringLiteral("program"), assignment);
    shaders.replace(row, shader);
    inoutNode.insert(QStringLiteral("shaders"), shaders);
    return RenderGraphDocumentStatus::Ok;
}

RenderGraphDocumentStatus
RemoveEntryRegistration(RenderGraphSnapshot& inoutSnapshot, const ShaderEntryEdit& edit, QString& outError)
{
    QStringList references;
    QMap<QString, QJsonObject> manifests;
    const RenderGraphDocumentStatus status = CollectShaderReferences(inoutSnapshot, references, manifests, outError);
    if (status != RenderGraphDocumentStatus::Ok)
    {
        return status;
    }
    if (CanDeleteEntry(inoutSnapshot, edit, outError) == false)
    {
        return RenderGraphDocumentStatus::Conflict;
    }
    QString removed;
    for (QMap<QString, QJsonObject>::const_iterator owner = manifests.constBegin(); owner != manifests.constEnd();
         ++owner)
    {
        QJsonObject manifest = owner.value();
        QJsonArray programs = manifest.value(QStringLiteral("programs")).toArray();
        for (qsizetype index = programs.size(); index > 0; --index)
        {
            const QJsonObject program = programs.at(index - 1).toObject();
            if (HasSameSource(owner.key(), program, edit) == false)
            {
                continue;
            }
            const QString id = program.value(QStringLiteral("id")).toString();
            if (owner.key() != edit.Stage.Manifest || removed.isEmpty() == false || references.contains(id) == true ||
                program.value(QStringLiteral("stage")) != edit.Stage.Stage)
            {
                outError = QStringLiteral(
                               "Cannot delete %1. Program %2 in %3 is shared or still referenced. Check Used By, "
                               "reassign other slots, options and techniques, or use Unassign to keep the function.")
                               .arg(edit.Function, id, owner.key());
                return RenderGraphDocumentStatus::Conflict;
            }
            removed = id;
            programs.removeAt(index - 1);
            manifest.insert(QStringLiteral("programs"), programs);
            inoutSnapshot.Files.insert(owner.key(), EncodeCanonicalJson(manifest));
        }
    }
    return RenderGraphDocumentStatus::Ok;
}
} // namespace ludus::editor
