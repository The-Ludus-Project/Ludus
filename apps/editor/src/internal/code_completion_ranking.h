#pragma once

#include <ludus/foundation/base/types.h>

#include <QHash>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// A name a compiler context's generated surroundings declare beside the edited source
/// (code editor M7, #3039): a Raster program's `ConstantBuffer<Schema> name` binding.
struct CodeContextOperand final
{
    QString Name;
    /// The declared type, such as `ConstantBuffer<Material>`.
    QString Type;
    /// The type the operand passes as by implicit dereference, such as `Material`.
    QString ValueType;
    bool IsWritable = false;
};

/// One compiler context that compiles the edited source, with the operands it declares.
struct CodeCompletionContext final
{
    QString Identity;
    QList<CodeContextOperand> Operands;
};

/// Every context that compiles the edited source and which one the language server is
/// analyzing. A context whose generated surroundings are not known (a forward or ray
/// wrapper) is left out, so it never marks a name as missing.
struct CodeCompletionContexts final
{
    QString Selected;
    QList<CodeCompletionContext> Contexts;
};

/// The parameter a call argument at the caret is passed to, read from signature help.
struct CodeExpectedParameter final
{
    /// The parameter's declaration as the signature shows it, such as `inout Material surface`.
    QString Label;
    /// The type without modifiers or name, such as `Material`; empty when unknown.
    QString Type;
    /// True for an `out` or `inout` parameter, which needs a writable operand.
    bool ShouldBeWritable = false;
};

/// How a completion fits the expected parameter.
enum class CodeOperandFit : foundation::uint8
{
    /// Not a context operand, or no parameter is expected: ranked by the fuzzy score alone.
    Unknown,
    /// A context operand of the parameter's type and access.
    Compatible,
    /// A context operand of another type, or read-only for an `out`/`inout` parameter.
    Incompatible,
};

/// What the context operands say about one completion label.
struct CodeOperandAssessment final
{
    CodeOperandFit Fit = CodeOperandFit::Unknown;
    /// The operand's declared type, shown when the server sends no detail; empty otherwise.
    QString Type;
    /// A short note after the detail: the fit and the contexts that lack the name.
    QString Note;
    /// A sentence for the suggestion's tooltip that names the contexts lacking the name and
    /// the repair; empty when every known context declares it.
    QString Explanation;
};

/// Read the active parameter of a `textDocument/signatureHelp` reply. Parameter labels may be
/// strings or UTF-16 [start, end) offsets into the signature label. Leading `in`, `out`,
/// `inout`, `const` and `uniform` modifiers are dropped from the type, and the last word is
/// the parameter name. Returns false, leaving `outParameter` unchanged, for a null reply, no
/// signatures, an active parameter out of range or a label that names no type.
[[nodiscard]] bool ReadCodeExpectedParameter(const QJsonValue& signatureHelp, CodeExpectedParameter& outParameter);

/// The operands of the selected context, indexed for completion (code editor M7, #3039).
/// Ranks call arguments by expected type and access, after Perelman, Gulwani, Ball and
/// Grossman, "Type-Directed Completion of Partial Expressions", PLDI 2012, pp. 275-286,
/// introduction and §2, using the declarations the generated context already gives the
/// server. Marks, without hiding, names that some contexts compiling the source do not
/// declare: the build compiles the source in every context and would reject them there.
class CodeCompletionOperands final
{
public:
    CodeCompletionOperands() = default;
    explicit CodeCompletionOperands(const CodeCompletionContexts& contexts);

    /// True when the selected context declares no known operands; ranking then does nothing.
    [[nodiscard]] bool IsEmpty() const noexcept;
    /// Assess `label` for an argument of `expected` (an empty Type means no expectation).
    [[nodiscard]] CodeOperandAssessment Assess(const QString& label, const CodeExpectedParameter& expected) const;

private:
    struct Entry final
    {
        CodeContextOperand Operand;
        /// The known contexts compiling the source that do not declare this name.
        QStringList MissingFrom;
    };
    QHash<QString, Entry> mSelected;
};
} // namespace ludus::editor
