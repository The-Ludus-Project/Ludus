#include "internal/render_graph_lusl_record.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/tooling/shader_compiler/compiler.hpp>
#include <ludus/tooling/shader_language/diagnostic.hpp>
#include <ludus/tooling/shader_language/preprocessor.hpp>
#include <ludus/tooling/shader_language/semantic.hpp>
#include <ludus/tooling/shader_language/status.hpp>
#include <ludus/tooling/shader_language/syntax.hpp>

#include "internal/render_graph_shader_includes.h"

#include <string_view>

#include <QFileInfo>
#include <QSet>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace language = tooling::shader_language;
using tooling::shader_compiler::SourceFile;

[[nodiscard]] BorrowedView<const char> MakeView(const QByteArray& text) noexcept
{
    return BorrowedView<const char>(text.constData(), static_cast<usize>(text.size()));
}

[[nodiscard]] QString MakeString(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

/// The first error of a header that did not check.
[[nodiscard]] QString DescribeError(const language::PreprocessResult& preprocessed,
                                    const language::SyntaxTree& tree,
                                    const language::SemanticModel& model)
{
    for (const Array<language::Diagnostic>* list : {&preprocessed.Diagnostics, &tree.Diagnostics, &model.Diagnostics})
    {
        for (const language::Diagnostic& diagnostic : *list)
        {
            if (diagnostic.Level == language::Severity::Error)
            {
                return MakeString(diagnostic.Message.GetView());
            }
        }
    }
    return QStringLiteral("the header cannot be read");
}

/// Reads the structs of one checked header.
class RecordReader final
{
public:
    RecordReader(const language::PreprocessRequest& request,
                 const language::PreprocessResult& preprocessed,
                 const language::SemanticModel& model)
        : mRequest(request), mPreprocessed(preprocessed), mModel(model)
    {
    }

    /// The struct named `type`, or NO_SYMBOL.
    [[nodiscard]] uint32 FindStruct(const QString& type) const
    {
        for (usize index = 0; index < mModel.Symbols.GetSize(); ++index)
        {
            const language::Symbol& symbol = mModel.Symbols[index];
            if (symbol.Kind == language::SymbolKind::Struct && getName(symbol) == type)
            {
                return static_cast<uint32>(index);
            }
        }
        return language::NO_SYMBOL;
    }

    /// Append the struct `index` and the ones its fields name, those first. The checker rejects recursive structs.
    [[nodiscard]] bool
    ReadStruct(uint32 index, QList<RenderGraphLuslRecordStruct>& inoutStructs, QString& outError) const
    {
        const language::Symbol& symbol = mModel.Symbols[index];
        RenderGraphLuslRecordStruct record;
        record.Name = getName(symbol);
        if (symbol.IsExtern == true)
        {
            // Its LUSL declaration may leave out fields that the Slang definition has.
            outError =
                QStringLiteral("uses %1, which Slang defines. Declare its fields in a .luslh struct").arg(record.Name);
            return false;
        }
        for (const RenderGraphLuslRecordStruct& previous : inoutStructs)
        {
            if (previous.Name == record.Name)
            {
                return true;
            }
        }
        for (uint32 member = 0; member < symbol.MemberCount; ++member)
        {
            const language::Symbol& fieldSymbol = mModel.Symbols[mModel.Members[symbol.FirstMember + member]];
            if (fieldSymbol.Kind != language::SymbolKind::Field)
            {
                continue;
            }
            RenderGraphLuslRecordField field;
            field.Name = getName(fieldSymbol);
            uint32 type = fieldSymbol.Type;
            while (mModel.Types[type].Kind == language::TypeKind::Array)
            {
                field.Lengths.append(mModel.Types[type].Count);
                type = mModel.Types[type].Element;
            }
            const language::SemanticType& element = mModel.Types[type];
            field.IsStruct = element.Kind == language::TypeKind::Struct;
            if (field.IsStruct == true)
            {
                if (ReadStruct(element.Symbol, inoutStructs, outError) == false)
                {
                    return false;
                }
                field.Type = getName(mModel.Symbols[element.Symbol]);
            }
            else if (isStoredValue(element) == true)
            {
                const language::TypeNameText name = language::FormatTypeName(mModel, type, mRequest, mPreprocessed);
                field.Type = MakeString(name.GetView());
            }
            else
            {
                outError = QStringLiteral("has field %1.%2, which is not a 32-bit scalar, vector, struct or fixed "
                                          "array. Change the field's type")
                               .arg(record.Name, field.Name);
                return false;
            }
            record.Fields.append(Move(field));
        }
        inoutStructs.append(Move(record));
        return true;
    }

private:
    [[nodiscard]] QString getName(const language::Symbol& symbol) const
    {
        return symbol.NameToken == language::NO_TOKEN
                   ? QString()
                   : MakeString(
                         language::GetTokenSpelling(mRequest, mPreprocessed, mPreprocessed.Tokens[symbol.NameToken]));
    }

    [[nodiscard]] static bool isStoredValue(const language::SemanticType& type) noexcept
    {
        return (type.Kind == language::TypeKind::Scalar || type.Kind == language::TypeKind::Vector) &&
               (type.Scalar == language::ScalarKind::Float32 || type.Scalar == language::ScalarKind::Int32 ||
                type.Scalar == language::ScalarKind::Uint32);
    }

    const language::PreprocessRequest& mRequest;
    const language::PreprocessResult& mPreprocessed;
    const language::SemanticModel& mModel;
};
} // namespace

bool ReadRenderGraphLuslRecord(const QMap<QString, QByteArray>& files,
                               const QString& sdkDirectory,
                               const QString& source,
                               const QString& type,
                               QList<RenderGraphLuslRecordStruct>& outStructs,
                               QString& outError)
{
    outStructs.clear();
    if (files.contains(source) == false)
    {
        outError = QStringLiteral("is missing. Select an existing declaration in Buffer sizing");
        return false;
    }
    // The front end reads programs, so a program that only includes the header stands for it, as in the build.
    QSet<QString> closure;
    QSet<QString> provided;
    FindRenderGraphShaderClosure(files, source, closure, provided);
    QMap<QByteArray, QByteArray> snapshot;
    for (QMap<QString, QByteArray>::const_iterator file = files.cbegin(); file != files.cend(); ++file)
    {
        if (closure.contains(file.key()) == true || file.key().startsWith(sdkDirectory + QLatin1Char('/')) == true)
        {
            snapshot.insert(file.key().toUtf8(), file.value());
        }
    }
    const QByteArray program = (source + QStringLiteral(".lusl")).toUtf8();
    snapshot.insert(program, QStringLiteral("#include \"%1\"\n").arg(QFileInfo(source).fileName()).toUtf8());
    Array<SourceFile> views;
    for (QMap<QByteArray, QByteArray>::const_iterator file = snapshot.cbegin(); file != snapshot.cend(); ++file)
    {
        views.Add(SourceFile{ .Path = MakeView(file.key()), .Text = MakeView(file.value()) });
    }
    const QByteArray directory = sdkDirectory.toUtf8();
    const BorrowedView<const char> directoryView = MakeView(directory);
    language::PreprocessRequest request;
    request.Files = BorrowedView<const SourceFile>(views.GetData(), views.GetSize());
    request.Source = MakeView(program);
    request.IncludeDirectories = BorrowedView<const BorrowedView<const char>>(&directoryView, 1);
    language::PreprocessResult preprocessed;
    language::SyntaxTree tree;
    language::SemanticModel model;
    // Style findings do not change a layout, and the editor reports them in the header itself.
    language::CheckOptions options;
    options.Style = language::StyleSetting::Off;
    if (language::Preprocess(request, preprocessed) != language::Status::Ready ||
        language::Parse(request, preprocessed, tree) != language::Status::Ready ||
        language::Check(request, preprocessed, tree, options, model) != language::Status::Ready)
    {
        outError = QStringLiteral("does not check: %1. Fix the header").arg(DescribeError(preprocessed, tree, model));
        return false;
    }
    const RecordReader reader(request, preprocessed, model);
    const uint32 symbol = reader.FindStruct(type);
    if (symbol == language::NO_SYMBOL)
    {
        outError =
            QStringLiteral("declares no struct %1. Declare it, or select another type in Buffer sizing").arg(type);
        return false;
    }
    if (reader.ReadStruct(symbol, outStructs, outError) == false)
    {
        outStructs.clear();
        return false;
    }
    return true;
}
} // namespace ludus::editor
