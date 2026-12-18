#include "internal/code_completion_ranking.h"

#include <catch2/catch_test_macros.hpp>

#include <QJsonArray>
#include <QJsonObject>

using namespace ludus::editor;
using namespace ludus::foundation;

namespace
{
// The PLDI '12 fixture of code editor M7 (#3039): Color and Highlight compile one source, and
// each declares a Material operand and a similarly named MaterialSettings operand.
CodeCompletionContexts MakeSharedSourceContexts(const QString& selected)
{
    const auto operand = [](const QString& name, const QString& schema) {
        return CodeContextOperand
        {
            .Name = name,
            .Type = QStringLiteral("ConstantBuffer<%1>").arg(schema),
            .ValueType = schema,
            .IsWritable = false,
        };
    };
    CodeCompletionContext color{ .Identity = QStringLiteral("Color"), .Operands = {} };
    color.Operands.append(operand(QStringLiteral("material"), QStringLiteral("Material")));
    color.Operands.append(operand(QStringLiteral("materialSettings"), QStringLiteral("MaterialSettings")));
    color.Operands.append(operand(QStringLiteral("shared"), QStringLiteral("Material")));
    CodeCompletionContext highlight{ .Identity = QStringLiteral("Highlight"), .Operands = {} };
    highlight.Operands.append(operand(QStringLiteral("surface"), QStringLiteral("Material")));
    highlight.Operands.append(operand(QStringLiteral("surfaceSettings"), QStringLiteral("MaterialSettings")));
    highlight.Operands.append(operand(QStringLiteral("shared"), QStringLiteral("Material")));
    return { .Selected = selected, .Contexts = {color, highlight} };
}

QJsonObject MakeSignatureHelp(const QString& label, const QJsonArray& parameters, int32 active)
{
    return {{QStringLiteral("signatures"),
             QJsonArray{QJsonObject{{QStringLiteral("label"), label}, {QStringLiteral("parameters"), parameters}}}},
            {QStringLiteral("activeSignature"), 0},
            {QStringLiteral("activeParameter"), active}};
}
} // namespace

TEST_CASE("The expected parameter is read from signature help labels and offsets", "[editor][code-editor][assistance]")
{
    CodeExpectedParameter parameter;
    // Slang sends UTF-16 offsets into the signature label.
    REQUIRE(ReadCodeExpectedParameter(
                MakeSignatureHelp(QStringLiteral("Shade(Material parameters)"),
                                  QJsonArray{QJsonObject{{QStringLiteral("label"), QJsonArray{6, 25}}}},
                                  0),
                parameter) == true);
    CHECK(parameter.Label == QStringLiteral("Material parameters"));
    CHECK(parameter.Type == QStringLiteral("Material"));
    CHECK(parameter.ShouldBeWritable == false);

    REQUIRE(ReadCodeExpectedParameter(
                MakeSignatureHelp(QStringLiteral("Blend(float a, inout Texture2D<float4, 2> target)"),
                                  QJsonArray{QJsonObject{{QStringLiteral("label"), QStringLiteral("float a")}},
                                             QJsonObject{{QStringLiteral("label"),
                                                          QStringLiteral("inout Texture2D<float4, 2> target")}}},
                                  1),
                parameter) == true);
    CHECK(parameter.Type == QStringLiteral("Texture2D<float4, 2>"));
    CHECK(parameter.ShouldBeWritable == true);

    REQUIRE(ReadCodeExpectedParameter(
                MakeSignatureHelp(
                    QStringLiteral("Sum(const float values[4] = {})"),
                    QJsonArray{QJsonObject{{QStringLiteral("label"), QStringLiteral("const float values[4] = {}")}}},
                    0),
                parameter) == true);
    CHECK(parameter.Type == QStringLiteral("float[4]"));
    CHECK(parameter.ShouldBeWritable == false);

    // Failures leave the previous value.
    const CodeExpectedParameter kept = parameter;
    CHECK(ReadCodeExpectedParameter(QJsonValue(), parameter) == false);
    CHECK(ReadCodeExpectedParameter(MakeSignatureHelp(QStringLiteral("Draw()"), {}, 0), parameter) == false);
    CHECK(ReadCodeExpectedParameter(
              MakeSignatureHelp(QStringLiteral("Shade(Material parameters)"),
                                QJsonArray{QJsonObject{{QStringLiteral("label"), QJsonArray{6, 99}}}},
                                0),
              parameter) == false);
    CHECK(parameter.Label == kept.Label);
    CHECK(parameter.Type == kept.Type);
}

TEST_CASE("Context operands rank by expected type and access and name the contexts that lack them",
          "[editor][code-editor][assistance]")
{
    const CodeCompletionOperands color(MakeSharedSourceContexts(QStringLiteral("Color")));
    REQUIRE(color.IsEmpty() == false);
    const CodeExpectedParameter material
    {
        .Label = QStringLiteral("Material parameters"),
        .Type = QStringLiteral("Material"),
        .ShouldBeWritable = false,
    };

    const CodeOperandAssessment compatible = color.Assess(QStringLiteral("material"), material);
    CHECK(compatible.Fit == CodeOperandFit::Compatible);
    CHECK(compatible.Type == QStringLiteral("ConstantBuffer<Material>"));
    CHECK(compatible.Note == QStringLiteral("fits Material parameters · not declared in Highlight"));
    CHECK(compatible.Explanation.contains(QStringLiteral("Highlight does not declare material")) == true);
    CHECK(compatible.Explanation.contains(QStringLiteral("Add a material binding to Highlight")) == true);

    const CodeOperandAssessment wrongType = color.Assess(QStringLiteral("materialSettings"), material);
    CHECK(wrongType.Fit == CodeOperandFit::Incompatible);
    CHECK(wrongType.Note == QStringLiteral("parameter expects Material · not declared in Highlight"));

    // A name every context declares fits without a mark.
    const CodeOperandAssessment shared = color.Assess(QStringLiteral("shared"), material);
    CHECK(shared.Fit == CodeOperandFit::Compatible);
    CHECK(shared.Explanation.isEmpty() == true);
    CHECK(shared.Note == QStringLiteral("fits Material parameters"));

    // The declared type also fits, written with other spacing.
    CHECK(color
              .Assess(QStringLiteral("material"),
                      {
                          .Label = QStringLiteral("x"),
                          .Type = QStringLiteral("ConstantBuffer< Material >"),
                          .ShouldBeWritable = false,
                      })
              .Fit == CodeOperandFit::Compatible);

    // A read-only binding cannot be passed to an inout parameter.
    const CodeOperandAssessment written = color.Assess(QStringLiteral("material"),
                                                       {
                                                           .Label = QStringLiteral("inout Material surface"),
                                                           .Type = QStringLiteral("Material"),
                                                           .ShouldBeWritable = true,
                                                       });
    CHECK(written.Fit == CodeOperandFit::Incompatible);
    CHECK(written.Note.startsWith(QStringLiteral("read-only; inout Material surface is written")) == true);

    // Away from an argument the mark stays and nothing is ranked.
    const CodeOperandAssessment unexpected = color.Assess(QStringLiteral("material"), {});
    CHECK(unexpected.Fit == CodeOperandFit::Unknown);
    CHECK(unexpected.Note == QStringLiteral("not declared in Highlight"));

    // Names the context does not declare are left to the server and the fuzzy score.
    const CodeOperandAssessment local = color.Assess(QStringLiteral("parameters"), material);
    CHECK(local.Fit == CodeOperandFit::Unknown);
    CHECK(local.Note.isEmpty() == true);
    CHECK(local.Type.isEmpty() == true);
    CHECK(color.Assess(QStringLiteral("surface"), material).Fit == CodeOperandFit::Unknown);

    const CodeCompletionOperands highlight(MakeSharedSourceContexts(QStringLiteral("Highlight")));
    CHECK(highlight.Assess(QStringLiteral("surface"), material).Note ==
          QStringLiteral("fits Material parameters · not declared in Color"));
}

TEST_CASE("Contexts with unknown declarations never mark a name", "[editor][code-editor][assistance]")
{
    // A ray or forward context is left out of the export; only known contexts can lack a name.
    CodeCompletionContexts contexts = MakeSharedSourceContexts(QStringLiteral("Color"));
    contexts.Contexts.removeLast();
    const CodeCompletionOperands operands(contexts);
    CHECK(operands.Assess(QStringLiteral("material"), {}).Note.isEmpty() == true);
    // A selected context without known operands ranks nothing.
    CHECK(CodeCompletionOperands(MakeSharedSourceContexts(QStringLiteral("Trace"))).IsEmpty() == true);
    CHECK(CodeCompletionOperands().IsEmpty() == true);
}
