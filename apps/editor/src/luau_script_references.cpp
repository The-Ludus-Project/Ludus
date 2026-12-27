#include "internal/luau_script_references.h"

#include "internal/code_editor.h"
#include "internal/content_types.h"

#include <ludus/foundation/base/core.h>

#include <algorithm>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

namespace ludus::editor
{
using foundation::int32;
using foundation::uint8;

namespace
{
/// Maximum number of programs allowed in a behavior package (docs/architecture/behavior-s4.md).
constexpr qsizetype MAX_BEHAVIOR_PACKAGE_PROGRAMS = 8;
/// Length of a behavior program asset ID (16 lowercase hex digits).
constexpr qsizetype BEHAVIOR_ASSET_ID_LENGTH = 16;
/// Number of parameters of a behavior handler: (config, state, event, api).
constexpr int32 HANDLER_API_PARAMETER_INDEX = 3;
/// Number of members in a `ludus.scripts.json` sidecar: version, name, contract, package.
constexpr qsizetype SCRIPT_SIDECAR_FIELD_COUNT = 4;
/// Maximum number of World files listed per entity in hover text before summarizing.
constexpr qsizetype MAX_HOVER_WORLDS = 3;
/// Prefix used in `CodeReference::Scope` for entity references.
constexpr QStringView ENTITY_SCOPE = u"entity";
/// Prefix used in `CodeReference::Scope` for asset references, followed by optional asset kind.
constexpr QStringView ASSET_SCOPE_PREFIX = u"asset:";
/// Maximum number of characters allowed in a reference ID (ludus/content/content.h).
constexpr qsizetype MAX_REFERENCE_ID_LENGTH = 128;
/// Token offset of `(` in `<api>.<Operation>(`.
constexpr int32 OPERATION_OPEN_PAREN_OFFSET = 3;
/// Token offset of the first argument in `<api>.<Operation>(<arg>`.
constexpr int32 OPERATION_FIRST_ARGUMENT_OFFSET = 4;
/// Token offset of `=` in `["key"] = <value>`.
constexpr int32 BRACKET_KEY_EQUALS_OFFSET = 3;
/// Token offset of `<value>` in `["key"] = <value>`.
constexpr int32 BRACKET_KEY_VALUE_OFFSET = 4;
/// Token count of a bracketed table lookup `["key"]`.
constexpr int32 BRACKET_LOOKUP_TOKEN_COUNT = 3;

const QStringList& GetValidAssetKinds()
{
    static const QStringList KINDS{
        QStringLiteral("lighting"),
        QStringLiteral("license"),
        QStringLiteral("material"),
        QStringLiteral("mesh"),
        QStringLiteral("scene"),
        QStringLiteral("texture"),
    };
    return KINDS;
}

[[nodiscard]] bool IsValidReferenceId(const QString& value)
{
    if (value.isEmpty() == true || value.size() > MAX_REFERENCE_ID_LENGTH)
    {
        return false;
    }
    static const QRegularExpression PATTERN(QStringLiteral("^[A-Za-z0-9](?:[A-Za-z0-9._/-]*[A-Za-z0-9])?$"));
    return PATTERN.match(value).hasMatch();
}

[[nodiscard]] bool IsWithinDirectory(const QString& root, const QString& relative, QString& outCanonical)
{
    outCanonical.clear();
    if (root.isEmpty() == true || relative.isEmpty() == true || QDir::isAbsolutePath(relative) == true)
    {
        return false;
    }
    const QFileInfo info(QDir(root).filePath(relative));
    if (info.isSymLink() == true)
    {
        return false;
    }
    const QString canonical = info.canonicalFilePath();
    const QString base = QFileInfo(root).canonicalFilePath();
    if (canonical.isEmpty() == true || base.isEmpty() == true || canonical.startsWith(base + QLatin1Char('/')) == false)
    {
        return false;
    }
    outCanonical = canonical;
    return true;
}

[[nodiscard]] QByteArray ReadBoundedFile(const QString& path)
{
    QFile file(path);
    const QFileInfo info(path);
    if (info.isFile() == false || info.isSymLink() == true || file.open(QIODevice::ReadOnly) == false ||
        file.size() > MAX_LUAU_REFERENCE_FILE_BYTES)
    {
        return {};
    }
    return file.readAll();
}

[[nodiscard]] bool IsValidAssetId(const QString& id)
{
    if (id.size() != BEHAVIOR_ASSET_ID_LENGTH)
    {
        return false;
    }
    for (const QChar character : id)
    {
        const bool isDigit = character >= QLatin1Char('0') && character <= QLatin1Char('9');
        const bool isHex = character >= QLatin1Char('a') && character <= QLatin1Char('f');
        if (isDigit == false && isHex == false)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] QString DescribeReferenceKind(const LuauContractReferenceType& type)
{
    if (type.Kind == LuauReferenceKind::WorldEntity)
    {
        return QStringLiteral("World entity");
    }
    if (type.AssetKind.isEmpty() == true)
    {
        return QStringLiteral("asset");
    }
    return type.AssetKind;
}

[[nodiscard]] QString EncodeReferenceScope(const LuauContractReferenceType& type)
{
    if (type.Kind == LuauReferenceKind::WorldEntity)
    {
        return ENTITY_SCOPE.toString();
    }
    return ASSET_SCOPE_PREFIX.toString() + type.AssetKind;
}

[[nodiscard]] QString DescribeCatalogRowBriefly(const ContentRow& row)
{
    return row.Label.isEmpty() == true ? row.Path : row.Label + QStringLiteral(" · ") + row.Path;
}

/// Map non-pending scene catalog rows to their catalog kind string; empty when no scene asset
/// is listed yet, so unknown references wait until the catalog loads.
[[nodiscard]] QHash<QString, QString> ReadSceneCatalogKinds(const QVector<ContentRow>& rows)
{
    QHash<QString, QString> kinds;
    for (const ContentRow& row : rows)
    {
        if (row.IsPending == true)
        {
            continue;
        }
        QString kind;
        if (TryGetSceneAssetKind(row.Type, kind) == true)
        {
            kinds.insert(row.Id, kind);
        }
    }
    return kinds;
}

[[nodiscard]] QString CheckAssetReference(const QString& value,
                                          const QString& expectedKind,
                                          bool isTerminated,
                                          const QHash<QString, QString>& catalogKinds)
{
    const QString noun = expectedKind.isEmpty() == true ? QStringLiteral("asset") : expectedKind;
    if (value.isEmpty() == true)
    {
        return QStringLiteral("Name a %1 from the content catalog. Press Ctrl+Space inside the quotes to choose "
                              "one.")
            .arg(noun);
    }
    if (catalogKinds.isEmpty() == true)
    {
        return {};
    }
    const QHash<QString, QString>::const_iterator found = catalogKinds.constFind(value);
    if (found != catalogKinds.constEnd() && (expectedKind.isEmpty() == true || found.value() == expectedKind))
    {
        return {};
    }
    if (found != catalogKinds.constEnd())
    {
        return QStringLiteral("\"%1\" is a %2, not a %3. Choose a %3 with Ctrl+Space.")
            .arg(value, found.value(), expectedKind);
    }
    if (isTerminated == true && IsValidReferenceId(value) == false)
    {
        return QStringLiteral("\"%1\" is not a valid %2 ID. Choose a %2 with Ctrl+Space, or import the asset in "
                              "the Content browser.")
            .arg(value, noun);
    }
    return QStringLiteral("\"%1\" is not in the project's content catalog. Choose a %2 with Ctrl+Space, or "
                          "import the asset in the Content browser.")
        .arg(value, noun);
}

[[nodiscard]] QString CheckEntityReference(const QString& value, bool hasProjectWorlds, const QSet<QString>& entityIds)
{
    if (value.isEmpty() == true)
    {
        return QStringLiteral("Name a World entity. Press Ctrl+Space inside the quotes to choose one.");
    }
    if (hasProjectWorlds == false)
    {
        return {};
    }
    if (entityIds.contains(value) == true)
    {
        return {};
    }
    return QStringLiteral("\"%1\" is not an entity in any project World. Choose one with Ctrl+Space, or add it "
                          "to a World.")
        .arg(value);
}

[[nodiscard]] int32 GetLineAt(QStringView text, int32 offset)
{
    const int32 bounded = qBound(0, offset, static_cast<int32>(text.size()));
    return static_cast<int32>(text.first(bounded).count(u'\n')) + 1;
}

[[nodiscard]] int32 GetColumnAt(QStringView text, int32 offset)
{
    const int32 bounded = qBound(0, offset, static_cast<int32>(text.size()));
    return bounded - static_cast<int32>(text.first(bounded).lastIndexOf(u'\n'));
}

// ---------------------------------------------------------------------------
// Lightweight Luau lexer and contract-typed reference resolver
// ---------------------------------------------------------------------------

enum class LuauTokenKind : uint8
{
    Identifier,
    String,
    Symbol,
    Other,
};

struct LuauToken final
{
    LuauTokenKind Kind = LuauTokenKind::Other;
    int32 Start = 0;
    int32 End = 0;
    QString Text;
    QChar Quote = QLatin1Char('"');
    bool IsTerminated = true;
    bool IsSimpleString = false;
    bool HasNewlineBefore = false;
};

[[nodiscard]] bool IsIdentifierStart(QChar character) noexcept
{
    return (character >= QLatin1Char('A') && character <= QLatin1Char('Z')) ||
           (character >= QLatin1Char('a') && character <= QLatin1Char('z')) || character == QLatin1Char('_');
}

[[nodiscard]] bool IsIdentifierPart(QChar character) noexcept
{
    return IsIdentifierStart(character) == true || (character >= QLatin1Char('0') && character <= QLatin1Char('9'));
}

/// If `text` at `index` starts a Lua long bracket (`[` + zero or more `=` + `[`), return its
/// level (number of `=` signs) and set `outAfterOpen` to the index after the opening `[`.
[[nodiscard]] int32 MatchLongBracket(QStringView text, int32 index, int32& outAfterOpen) noexcept
{
    const int32 length = static_cast<int32>(text.size());
    if (index >= length || text.at(index) != u'[')
    {
        return -1;
    }
    int32 cursor = index + 1;
    while (cursor < length && text.at(cursor) == u'=')
    {
        ++cursor;
    }
    if (cursor < length && text.at(cursor) == u'[')
    {
        outAfterOpen = cursor + 1;
        return cursor - index - 1;
    }
    return -1;
}

[[nodiscard]] int32 SkipLongBracket(QStringView text, int32 afterOpen, int32 level) noexcept
{
    const int32 length = static_cast<int32>(text.size());
    int32 cursor = afterOpen;
    while (cursor < length)
    {
        if (text.at(cursor) == u']')
        {
            int32 probe = cursor + 1;
            int32 equalsCount = 0;
            while (probe < length && text.at(probe) == u'=')
            {
                ++equalsCount;
                ++probe;
            }
            if (equalsCount == level && probe < length && text.at(probe) == u']')
            {
                return probe + 1;
            }
        }
        ++cursor;
    }
    return length;
}

[[nodiscard]] QList<LuauToken> TokenizeLuau(QStringView text)
{
    QList<LuauToken> tokens;
    const int32 length = static_cast<int32>(text.size());
    int32 index = 0;
    while (index < length)
    {
        const QChar current = text.at(index);
        if (current.isSpace() == true)
        {
            ++index;
            continue;
        }
        // Comments (-- line comment or --[=[ block comment ]=]).
        if (current == u'-' && index + 1 < length && text.at(index + 1) == u'-')
        {
            int32 afterOpen = 0;
            const int32 level = MatchLongBracket(text, index + 2, afterOpen);
            if (level >= 0)
            {
                index = SkipLongBracket(text, afterOpen, level);
            }
            else
            {
                index += 2;
                while (index < length && text.at(index) != u'\n')
                {
                    ++index;
                }
            }
            continue;
        }
        // Long string literal (ignored as a simple reference ID, skipped safely).
        if (current == u'[')
        {
            int32 afterOpen = 0;
            const int32 level = MatchLongBracket(text, index, afterOpen);
            if (level >= 0)
            {
                const int32 end = SkipLongBracket(text, afterOpen, level);
                tokens.append(
                {
                    .Kind = LuauTokenKind::Other,
                    .Start = index,
                    .End = end,
                    .Text = {},
                });
                index = end;
                continue;
            }
        }
        // Quoted string literal ("..." or '...'). Tolerate an unterminated string while editing.
        if (current == u'"' || current == u'\'')
        {
            const int32 contentStart = index + 1;
            int32 cursor = contentStart;
            bool isTerminated = false;
            bool hasEscape = false;
            while (cursor < length)
            {
                const QChar character = text.at(cursor);
                if (character == u'\n' || character == u'\r')
                {
                    break;
                }
                if (character == u'\\')
                {
                    hasEscape = true;
                    cursor +=
                        (cursor + 1 < length && text.at(cursor + 1) != u'\n' && text.at(cursor + 1) != u'\r') ? 2 : 1;
                    continue;
                }
                if (character == current)
                {
                    isTerminated = true;
                    break;
                }
                ++cursor;
            }
            const int32 contentEnd = cursor;
            tokens.append(
            {
                .Kind = LuauTokenKind::String,
                .Start = contentStart,
                .End = contentEnd,
                .Text = text.sliced(contentStart, contentEnd - contentStart).toString(),
                .Quote = current,
                .IsTerminated = isTerminated,
                .IsSimpleString = hasEscape == false,
            });
            index = isTerminated == true ? contentEnd + 1 : contentEnd;
            continue;
        }
        // Interpolated string (`...`) — skip without treating inner braces as code.
        if (current == u'`')
        {
            int32 cursor = index + 1;
            while (cursor < length)
            {
                const QChar character = text.at(cursor);
                if (character == u'\\')
                {
                    cursor += cursor + 1 < length ? 2 : 1;
                    continue;
                }
                if (character == u'`')
                {
                    ++cursor;
                    break;
                }
                ++cursor;
            }
            tokens.append(
            {
                .Kind = LuauTokenKind::Other,
                .Start = index,
                .End = cursor,
                .Text = {},
            });
            index = cursor;
            continue;
        }
        // Identifier or keyword.
        if (IsIdentifierStart(current) == true)
        {
            const int32 start = index;
            ++index;
            while (index < length && IsIdentifierPart(text.at(index)) == true)
            {
                ++index;
            }
            tokens.append(
            {
                .Kind = LuauTokenKind::Identifier,
                .Start = start,
                .End = index,
                .Text = text.sliced(start, index - start).toString(),
            });
            continue;
        }
        // Double colon `::` cast operator.
        if (current == u':' && index + 1 < length && text.at(index + 1) == u':')
        {
            tokens.append(
            {
                .Kind = LuauTokenKind::Symbol,
                .Start = index,
                .End = index + 2,
                .Text = QStringLiteral("::"),
            });
            index += 2;
            continue;
        }
        // String concatenation `..` operator (kept distinct from `.` field access).
        if (current == u'.' && index + 1 < length && text.at(index + 1) == u'.')
        {
            tokens.append(
            {
                .Kind = LuauTokenKind::Other,
                .Start = index,
                .End = index + 2,
                .Text = QStringLiteral(".."),
            });
            index += 2;
            continue;
        }
        // Single-character punctuation used in structure matching.
        if (current == u'(' || current == u')' || current == u'{' || current == u'}' || current == u'[' ||
            current == u']' || current == u'.' || current == u',' || current == u':' || current == u'=' ||
            current == u';')
        {
            tokens.append(
            {
                .Kind = LuauTokenKind::Symbol,
                .Start = index,
                .End = index + 1,
                .Text = QString(current),
            });
            ++index;
            continue;
        }
        // Numbers and operators.
        const int32 start = index;
        ++index;
        while (
            index < length && text.at(index).isSpace() == false &&
            (IsIdentifierStart(text.at(index)) == true || text.at(index).isDigit() == true || text.at(index) == u'.'))
        {
            ++index;
        }
        tokens.append(
        {
            .Kind = LuauTokenKind::Other,
            .Start = start,
            .End = index,
            .Text = text.sliced(start, index - start).toString(),
        });
    }
    for (qsizetype tokenIndex = 1; tokenIndex < tokens.size(); ++tokenIndex)
    {
        const int32 previousEnd = tokens.at(tokenIndex - 1).End;
        const int32 currentStart = tokens.at(tokenIndex).Start;
        if (currentStart > previousEnd)
        {
            tokens[tokenIndex].HasNewlineBefore =
                text.sliced(previousEnd, currentStart - previousEnd).contains(u'\n') == true;
        }
    }
    return tokens;
}

/// Source value tracked for a local variable or table field during a linear pass.
struct LocalBinding final
{
    int32 Id = -1;
    QString Name;
    QList<int32> DirectLiterals;
    QList<int32> LinkedBindings;
    QHash<QString, int32> TableFields;
};

struct RecordedReference final
{
    int32 TokenIndex = -1;
    LuauContractReferenceType Type;
    QString Operation;
    QString Argument;
    QString Field;
};

class LuauReferenceScanner final
{
public:
    LuauReferenceScanner(const LuauContractSchema& schema, const QList<LuauToken>& tokens)
        : mSchema(schema), mTokens(tokens)
    {
        mScopes.append(ScopeFrame{});
    }

    [[nodiscard]] QList<LuauScriptReference> Scan()
    {
        const int32 count = static_cast<int32>(mTokens.size());
        int32 index = 0;
        while (index < count)
        {
            const LuauToken& token = mTokens.at(index);
            if (isKeyword(index, u"function") == true)
            {
                const bool isReturnedHandler = index > 0 && isKeyword(index - 1, u"return") == true;
                index = parseFunctionHeader(index + 1, isReturnedHandler);
                continue;
            }
            if (isKeyword(index, u"do") == true || isKeyword(index, u"then") == true ||
                isKeyword(index, u"repeat") == true)
            {
                pushScope();
                ++index;
                continue;
            }
            if (isKeyword(index, u"elseif") == true || isKeyword(index, u"else") == true)
            {
                popScope();
                pushScope();
                ++index;
                continue;
            }
            if (isKeyword(index, u"end") == true || isKeyword(index, u"until") == true)
            {
                popScope();
                ++index;
                continue;
            }
            if (isKeyword(index, u"local") == true)
            {
                if (index + 1 < count && isKeyword(index + 1, u"function") == true)
                {
                    index = parseFunctionHeader(index + 2, false);
                    continue;
                }
                index = parseLocalStatement(index + 1);
                continue;
            }
            // Match `<api>.<Operation>(...)` calls.
            if (token.Kind == LuauTokenKind::Identifier && isApiName(token.Text) == true &&
                isSymbol(index + 1, u".") == true && index + 2 < count &&
                mTokens.at(index + 2).Kind == LuauTokenKind::Identifier &&
                isSymbol(index + OPERATION_OPEN_PAREN_OFFSET, u"(") == true)
            {
                const QString operationName = mTokens.at(index + 2).Text;
                const QHash<QString, QVector<LuauContractArgument>>::const_iterator found =
                    mSchema.Operations.constFind(operationName);
                if (found != mSchema.Operations.constEnd())
                {
                    index = parseOperationCall(index + OPERATION_FIRST_ARGUMENT_OFFSET, operationName, found.value());
                    continue;
                }
            }
            ++index;
        }
        return finalize();
    }

private:
    struct ScopeFrame final
    {
        QHash<QString, int32> Locals;
        QSet<QString> ApiNames;
    };

    [[nodiscard]] bool isKeyword(int32 index, QStringView keyword) const noexcept
    {
        return index >= 0 && index < mTokens.size() && mTokens.at(index).Kind == LuauTokenKind::Identifier &&
               mTokens.at(index).Text == keyword;
    }

    [[nodiscard]] bool isSymbol(int32 index, QStringView symbol) const noexcept
    {
        return index >= 0 && index < mTokens.size() && mTokens.at(index).Kind == LuauTokenKind::Symbol &&
               mTokens.at(index).Text == symbol;
    }

    [[nodiscard]] bool isApiName(const QString& name) const
    {
        for (qsizetype depth = mScopes.size() - 1; depth >= 0; --depth)
        {
            const ScopeFrame& frame = mScopes.at(depth);
            if (frame.ApiNames.contains(name) == true)
            {
                return true;
            }
            // Shadowed by a non-api local of the same name.
            if (frame.Locals.contains(name) == true)
            {
                return false;
            }
        }
        return false;
    }

    [[nodiscard]] int32 findLocalId(const QString& name) const
    {
        for (qsizetype depth = mScopes.size() - 1; depth >= 0; --depth)
        {
            const QHash<QString, int32>::const_iterator found = mScopes.at(depth).Locals.constFind(name);
            if (found != mScopes.at(depth).Locals.constEnd())
            {
                return found.value();
            }
        }
        return -1;
    }

    int32 createLocal(const QString& name)
    {
        LocalBinding binding;
        binding.Id = static_cast<int32>(mBindings.size());
        binding.Name = name;
        mBindings.append(binding);
        mScopes.last().Locals.insert(name, binding.Id);
        return binding.Id;
    }

    void pushScope()
    {
        mScopes.append(ScopeFrame{});
    }

    void popScope()
    {
        if (mScopes.size() > 1)
        {
            mScopes.removeLast();
        }
    }

    int32 parseFunctionHeader(int32 index, bool isReturnedHandler)
    {
        const int32 count = static_cast<int32>(mTokens.size());
        // Optional function name (e.g. `function Foo.Bar(...)`).
        while (index < count && isSymbol(index, u"(") == false)
        {
            ++index;
        }
        pushScope();
        if (isSymbol(index, u"(") == false)
        {
            return index;
        }
        ++index;
        int32 parameterIndex = 0;
        while (index < count && isSymbol(index, u")") == false)
        {
            if (mTokens.at(index).Kind == LuauTokenKind::Identifier)
            {
                const QString parameterName = mTokens.at(index).Text;
                ++index;
                bool isApiParameter = false;
                if (isSymbol(index, u":") == true)
                {
                    ++index;
                    if (index < count && mTokens.at(index).Kind == LuauTokenKind::Identifier)
                    {
                        isApiParameter = mTokens.at(index).Text == u"Api";
                        ++index;
                    }
                    // Skip complex type expressions until comma or closing parenthesis.
                    int32 braceDepth = 0;
                    int32 parenDepth = 0;
                    while (index < count)
                    {
                        if (braceDepth == 0 && parenDepth == 0 &&
                            (isSymbol(index, u",") == true || isSymbol(index, u")") == true))
                        {
                            break;
                        }
                        if (isSymbol(index, u"(") == true)
                        {
                            ++parenDepth;
                        }
                        else if (isSymbol(index, u")") == true)
                        {
                            --parenDepth;
                        }
                        else if (isSymbol(index, u"{") == true)
                        {
                            ++braceDepth;
                        }
                        else if (isSymbol(index, u"}") == true)
                        {
                            --braceDepth;
                        }
                        ++index;
                    }
                }
                if (isApiParameter == true ||
                    (isReturnedHandler == true && parameterIndex == HANDLER_API_PARAMETER_INDEX))
                {
                    mScopes.last().ApiNames.insert(parameterName);
                }
                ++parameterIndex;
                if (isSymbol(index, u",") == true)
                {
                    ++index;
                }
                continue;
            }
            ++index;
        }
        if (isSymbol(index, u")") == true)
        {
            ++index;
        }
        return index;
    }

    int32 parseLocalStatement(int32 index)
    {
        const int32 count = static_cast<int32>(mTokens.size());
        if (index >= count || mTokens.at(index).Kind != LuauTokenKind::Identifier)
        {
            return index;
        }
        const QString name = mTokens.at(index).Text;
        ++index;
        bool hasTypeAnnotation = false;
        LuauContractReferenceType annotatedType;
        if (isSymbol(index, u":") == true)
        {
            ++index;
            if (index < count && mTokens.at(index).Kind == LuauTokenKind::Identifier)
            {
                const QHash<QString, LuauContractReferenceType>::const_iterator found =
                    mSchema.Aliases.constFind(mTokens.at(index).Text);
                if (found != mSchema.Aliases.constEnd())
                {
                    hasTypeAnnotation = true;
                    annotatedType = found.value();
                }
                ++index;
            }
            // Skip remaining type expression until `=`, `,`, or end of declaration.
            while (index < count && isSymbol(index, u"=") == false && isSymbol(index, u",") == false &&
                   isSymbol(index, u";") == false && isKeyword(index, u"local") == false &&
                   isKeyword(index, u"return") == false && isKeyword(index, u"end") == false)
            {
                if (mTokens.at(index).Kind == LuauTokenKind::Identifier)
                {
                    break;
                }
                ++index;
            }
        }
        if (isSymbol(index, u"=") == false)
        {
            static_cast<void>(createLocal(name));
            return index;
        }
        ++index;
        const int32 bindingId = createLocal(name);
        // Check for a table literal `{ key = "value", ... }`.
        if (isSymbol(index, u"{") == true)
        {
            index = parseTableLiteral(index + 1, bindingId);
            return index;
        }
        QList<int32> literals;
        QList<int32> linked;
        const int32 nextIndex = collectExpressionSources(index, literals, linked);
        LocalBinding& binding = mBindings[bindingId];
        binding.DirectLiterals.append(literals);
        binding.LinkedBindings.append(linked);
        if (hasTypeAnnotation == true)
        {
            emitLiterals(literals, annotatedType, {}, name, name);
            emitLinkedBindings(linked, annotatedType, {}, name, name);
        }
        return nextIndex;
    }

    int32 parseTableLiteral(int32 index, int32 tableBindingId)
    {
        const int32 count = static_cast<int32>(mTokens.size());
        while (index < count && isSymbol(index, u"}") == false)
        {
            QString key;
            int32 valueStart = index;
            if (mTokens.at(index).Kind == LuauTokenKind::Identifier && isSymbol(index + 1, u"=") == true)
            {
                key = mTokens.at(index).Text;
                valueStart = index + 2;
            }
            else if (isSymbol(index, u"[") == true && index + 1 < count &&
                     mTokens.at(index + 1).Kind == LuauTokenKind::String &&
                     mTokens.at(index + 1).IsSimpleString == true && isSymbol(index + 2, u"]") == true &&
                     isSymbol(index + BRACKET_KEY_EQUALS_OFFSET, u"=") == true)
            {
                key = mTokens.at(index + 1).Text;
                valueStart = index + BRACKET_KEY_VALUE_OFFSET;
            }
            if (key.isEmpty() == false)
            {
                QList<int32> literals;
                QList<int32> linked;
                index = collectExpressionSources(valueStart, literals, linked);
                if (literals.isEmpty() == false || linked.isEmpty() == false)
                {
                    LocalBinding fieldBinding;
                    fieldBinding.Id = static_cast<int32>(mBindings.size());
                    fieldBinding.Name = key;
                    fieldBinding.DirectLiterals = literals;
                    fieldBinding.LinkedBindings = linked;
                    mBindings.append(fieldBinding);
                    mBindings[tableBindingId].TableFields.insert(key, fieldBinding.Id);
                }
            }
            else
            {
                // Skip element without field key, balancing nested braces/parens.
                int32 depth = 0;
                while (index < count)
                {
                    if (depth == 0 && (isSymbol(index, u",") == true || isSymbol(index, u";") == true ||
                                       isSymbol(index, u"}") == true))
                    {
                        break;
                    }
                    if (isSymbol(index, u"{") == true || isSymbol(index, u"(") == true || isSymbol(index, u"[") == true)
                    {
                        ++depth;
                    }
                    else if (isSymbol(index, u"}") == true || isSymbol(index, u")") == true ||
                             isSymbol(index, u"]") == true)
                    {
                        --depth;
                    }
                    ++index;
                }
            }
            if (isSymbol(index, u",") == true || isSymbol(index, u";") == true)
            {
                ++index;
            }
        }
        if (isSymbol(index, u"}") == true)
        {
            ++index;
        }
        return index;
    }

    int32 parseOperationCall(int32 index, const QString& operationName, const QVector<LuauContractArgument>& arguments)
    {
        const int32 count = static_cast<int32>(mTokens.size());
        int32 argumentIndex = 0;
        while (index < count && isSymbol(index, u")") == false)
        {
            QList<int32> literals;
            QList<int32> linked;
            const int32 start = index;
            index = collectExpressionSources(index, literals, linked);
            if (argumentIndex < arguments.size() && arguments.at(argumentIndex).HasReference == true)
            {
                const LuauContractArgument& argument = arguments.at(argumentIndex);
                const QString field = operationName + QStringLiteral(" · ") + argument.Name;
                emitLiterals(literals, argument.Reference, operationName, argument.Name, field);
                emitLinkedBindings(linked, argument.Reference, operationName, argument.Name, field);
            }
            if (isSymbol(index, u",") == true)
            {
                ++argumentIndex;
                ++index;
                continue;
            }
            if (index == start)
            {
                // Make sure malformed code cannot loop forever.
                ++index;
            }
        }
        if (isSymbol(index, u")") == true)
        {
            ++index;
        }
        return index;
    }

    /// Collect string literals and local/table references produced by the expression starting at
    /// `index`. Stops before `,`, `)`, `}`, `;`, or the start of the next statement.
    int32 collectExpressionSources(int32 index, QList<int32>& outLiterals, QList<int32>& outLinked)
    {
        const int32 count = static_cast<int32>(mTokens.size());
        if (index >= count)
        {
            return index;
        }
        // `if cond then expr1 elseif cond2 then expr2 else expr3` expression.
        if (isKeyword(index, u"if") == true)
        {
            ++index;
            while (index < count)
            {
                while (index < count && isKeyword(index, u"then") == false)
                {
                    if (isSymbol(index, u",") == true || isSymbol(index, u")") == true ||
                        isSymbol(index, u"}") == true || isSymbol(index, u";") == true)
                    {
                        return index;
                    }
                    ++index;
                }
                if (isKeyword(index, u"then") == false)
                {
                    return index;
                }
                ++index;
                index = collectExpressionSources(index, outLiterals, outLinked);
                if (isKeyword(index, u"elseif") == true)
                {
                    ++index;
                    continue;
                }
                if (isKeyword(index, u"else") == true)
                {
                    ++index;
                    index = collectExpressionSources(index, outLiterals, outLinked);
                    return index;
                }
                return index;
            }
            return index;
        }
        // Parenthesized expression.
        if (isSymbol(index, u"(") == true)
        {
            const int32 inner = collectExpressionSources(index + 1, outLiterals, outLinked);
            int32 cursor = inner;
            int32 depth = 1;
            while (cursor < count && depth > 0)
            {
                if (isSymbol(cursor, u"(") == true)
                {
                    ++depth;
                }
                else if (isSymbol(cursor, u")") == true)
                {
                    --depth;
                }
                ++cursor;
            }
            return cursor;
        }
        // Plain quoted string literal.
        if (mTokens.at(index).Kind == LuauTokenKind::String && mTokens.at(index).IsSimpleString == true)
        {
            const int32 stringIndex = index;
            ++index;
            // Skip any trailing cast `:: Type` or leave as-is (cook rejects casts).
            if (isSymbol(index, u"::") == true)
            {
                index += 2;
            }
            // Only record a standalone literal expression, not a concatenated one (`"a" .. "b"`).
            if (isOperatorContinuation(index) == false)
            {
                outLiterals.append(stringIndex);
                return index;
            }
            return skipExpressionTail(index);
        }
        // Local variable or table field lookup (`name` or `table.key` or `table["key"]`).
        if (mTokens.at(index).Kind == LuauTokenKind::Identifier && isReservedValueKeyword(index) == false)
        {
            const int32 localId = findLocalId(mTokens.at(index).Text);
            int32 cursor = index + 1;
            int32 resolvedId = localId;
            if (localId >= 0 && isSymbol(cursor, u".") == true && cursor + 1 < count &&
                mTokens.at(cursor + 1).Kind == LuauTokenKind::Identifier)
            {
                const QString fieldName = mTokens.at(cursor + 1).Text;
                resolvedId = mBindings.at(localId).TableFields.value(fieldName, -1);
                cursor += 2;
            }
            else if (localId >= 0 && isSymbol(cursor, u"[") == true && cursor + 1 < count &&
                     mTokens.at(cursor + 1).Kind == LuauTokenKind::String &&
                     mTokens.at(cursor + 1).IsSimpleString == true && isSymbol(cursor + 2, u"]") == true)
            {
                const QString fieldName = mTokens.at(cursor + 1).Text;
                resolvedId = mBindings.at(localId).TableFields.value(fieldName, -1);
                cursor += BRACKET_LOOKUP_TOKEN_COUNT;
            }
            if (resolvedId >= 0 && isOperatorContinuation(cursor) == false)
            {
                outLinked.append(resolvedId);
                return cursor;
            }
            return skipExpressionTail(cursor);
        }
        return skipExpressionTail(index);
    }

    [[nodiscard]] bool isReservedValueKeyword(int32 index) const noexcept
    {
        return isKeyword(index, u"true") == true || isKeyword(index, u"false") == true ||
               isKeyword(index, u"nil") == true || isKeyword(index, u"function") == true ||
               isKeyword(index, u"and") == true || isKeyword(index, u"or") == true ||
               isKeyword(index, u"not") == true || isKeyword(index, u"end") == true ||
               isKeyword(index, u"else") == true || isKeyword(index, u"elseif") == true ||
               isKeyword(index, u"then") == true || isKeyword(index, u"local") == true ||
               isKeyword(index, u"return") == true || isKeyword(index, u"do") == true;
    }

    [[nodiscard]] bool isOperatorContinuation(int32 index) const noexcept
    {
        if (index >= mTokens.size())
        {
            return false;
        }
        const LuauToken& token = mTokens.at(index);
        if (token.Kind == LuauTokenKind::Symbol)
        {
            return token.Text == u"." || token.Text == u"[" || token.Text == u"(" || token.Text == u":";
        }
        if (token.Kind == LuauTokenKind::Other)
        {
            return token.Text == u"..";
        }
        return false;
    }

    int32 skipExpressionTail(int32 index) const
    {
        const int32 count = static_cast<int32>(mTokens.size());
        const int32 initialIndex = index;
        int32 parenDepth = 0;
        int32 braceDepth = 0;
        int32 bracketDepth = 0;
        while (index < count)
        {
            if (parenDepth == 0 && braceDepth == 0 && bracketDepth == 0)
            {
                if (isSymbol(index, u",") == true || isSymbol(index, u")") == true || isSymbol(index, u"}") == true ||
                    isSymbol(index, u"]") == true || isSymbol(index, u";") == true ||
                    isKeyword(index, u"end") == true || isKeyword(index, u"else") == true ||
                    isKeyword(index, u"elseif") == true || isKeyword(index, u"local") == true ||
                    isKeyword(index, u"return") == true || isKeyword(index, u"until") == true)
                {
                    break;
                }
                if (index > initialIndex && mTokens.at(index).HasNewlineBefore == true &&
                    isOperatorContinuation(index) == false)
                {
                    const int32 previous = index - 1;
                    const bool isPreviousOperator =
                        mTokens.at(previous).Text == u".." || mTokens.at(previous).Text == u"+" ||
                        mTokens.at(previous).Text == u"-" || mTokens.at(previous).Text == u"*" ||
                        mTokens.at(previous).Text == u"/" || mTokens.at(previous).Text == u"=" ||
                        isKeyword(previous, u"and") == true || isKeyword(previous, u"or") == true ||
                        isKeyword(previous, u"not") == true;
                    if (isPreviousOperator == false)
                    {
                        break;
                    }
                }
            }
            if (isSymbol(index, u"(") == true)
            {
                ++parenDepth;
            }
            else if (isSymbol(index, u")") == true)
            {
                if (parenDepth == 0)
                {
                    break;
                }
                --parenDepth;
            }
            else if (isSymbol(index, u"{") == true)
            {
                ++braceDepth;
            }
            else if (isSymbol(index, u"}") == true)
            {
                if (braceDepth == 0)
                {
                    break;
                }
                --braceDepth;
            }
            else if (isSymbol(index, u"[") == true)
            {
                ++bracketDepth;
            }
            else if (isSymbol(index, u"]") == true)
            {
                if (bracketDepth == 0)
                {
                    break;
                }
                --bracketDepth;
            }
            ++index;
        }
        return index;
    }

    void emitLiterals(const QList<int32>& literals,
                      const LuauContractReferenceType& type,
                      const QString& operation,
                      const QString& argument,
                      const QString& field)
    {
        for (const int32 tokenIndex : literals)
        {
            mRecorded.append(
            {
                .TokenIndex = tokenIndex,
                .Type = type,
                .Operation = operation,
                .Argument = argument,
                .Field = field,
            });
        }
    }

    void emitLinkedBindings(const QList<int32>& initial,
                            const LuauContractReferenceType& type,
                            const QString& operation,
                            const QString& argument,
                            const QString& field)
    {
        QSet<int32> visited;
        QList<int32> pending = initial;
        while (pending.isEmpty() == false)
        {
            const int32 bindingId = pending.takeLast();
            if (bindingId < 0 || bindingId >= mBindings.size() || visited.contains(bindingId) == true)
            {
                continue;
            }
            visited.insert(bindingId);
            const LocalBinding& binding = mBindings.at(bindingId);
            emitLiterals(binding.DirectLiterals, type, operation, argument, field);
            pending.append(binding.LinkedBindings);
        }
    }

    [[nodiscard]] QList<LuauScriptReference> finalize() const
    {
        QList<RecordedReference> unique;
        QSet<int32> seenTokens;
        for (const RecordedReference& recorded : mRecorded)
        {
            if (seenTokens.contains(recorded.TokenIndex) == true)
            {
                continue;
            }
            seenTokens.insert(recorded.TokenIndex);
            unique.append(recorded);
        }
        std::sort(unique.begin(), unique.end(), [this](const RecordedReference& left, const RecordedReference& right) {
            return mTokens.at(left.TokenIndex).Start < mTokens.at(right.TokenIndex).Start;
        });
        QHash<QString, int32> occurrences;
        QList<LuauScriptReference> references;
        references.reserve(unique.size());
        for (const RecordedReference& recorded : unique)
        {
            const LuauToken& token = mTokens.at(recorded.TokenIndex);
            const QString occurrenceKey = recorded.Field + QLatin1Char('\0') + token.Text;
            const int32 occurrence = occurrences.value(occurrenceKey, 0);
            occurrences.insert(occurrenceKey, occurrence + 1);
            references.append(
            {
                .Start = token.Start,
                .End = token.End,
                .Value = token.Text,
                .Quote = token.Quote,
                .IsTerminated = token.IsTerminated,
                .Type = recorded.Type,
                .Operation = recorded.Operation,
                .Argument = recorded.Argument,
                .Field = recorded.Field,
                .Occurrence = occurrence,
            });
        }
        return references;
    }

    const LuauContractSchema& mSchema;
    const QList<LuauToken>& mTokens;
    QList<ScopeFrame> mScopes;
    QList<LocalBinding> mBindings;
    QList<RecordedReference> mRecorded;
};
} // namespace

bool TryGetSceneAssetKind(ContentType type, QString& outKind) noexcept
{
    switch (type)
    {
        case ContentType::Lighting:
            outKind = QStringLiteral("lighting");
            return true;
        case ContentType::License:
            outKind = QStringLiteral("license");
            return true;
        case ContentType::Material:
            outKind = QStringLiteral("material");
            return true;
        case ContentType::Mesh:
            outKind = QStringLiteral("mesh");
            return true;
        case ContentType::Scene:
            outKind = QStringLiteral("scene");
            return true;
        case ContentType::Texture:
            outKind = QStringLiteral("texture");
            return true;
        case ContentType::AudioSource:
        case ContentType::Sound:
        case ContentType::Music:
        case ContentType::CookedScene:
        case ContentType::Level:
        case ContentType::CookedGeometry:
            return false;
    }
    return false;
}

QString GetLuauAssetReferenceAlias(const QString& assetKind)
{
    if (assetKind.isEmpty() == true)
    {
        return QStringLiteral("AssetRef");
    }
    return assetKind.at(0).toUpper() + assetKind.sliced(1) + QStringLiteral("AssetRef");
}

LuauContractSchema ParseLuauContractSchema(const QByteArray& contractBytes)
{
    LuauContractSchema schema;
    if (contractBytes.isEmpty() == true || contractBytes.size() > MAX_LUAU_REFERENCE_FILE_BYTES)
    {
        return schema;
    }
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(contractBytes, &error);
    if (error.error != QJsonParseError::NoError || document.isObject() == false)
    {
        return schema;
    }
    const QJsonObject root = document.object();
    if (root.value(QStringLiteral("version")).toInt() != 1 ||
        root.value(QStringLiteral("operations")).isArray() == false)
    {
        return schema;
    }
    const auto parseType = [](const QJsonObject& field, LuauContractReferenceType& outType) -> bool {
        const QString typeName = field.value(QStringLiteral("type")).toString();
        if (typeName == u"WorldEntityRef")
        {
            outType =
            {
                .Kind = LuauReferenceKind::WorldEntity,
                .AssetKind = {},
                .Alias = QStringLiteral("WorldEntityRef"),
            };
            return true;
        }
        if (typeName == u"AssetRef")
        {
            const QString assetKind = field.value(QStringLiteral("kind")).toString();
            if (assetKind.isEmpty() == false && GetValidAssetKinds().contains(assetKind) == false)
            {
                return false;
            }
            outType =
            {
                .Kind = LuauReferenceKind::Asset,
                .AssetKind = assetKind,
                .Alias = GetLuauAssetReferenceAlias(assetKind),
            };
            return true;
        }
        return false;
    };
    const QJsonArray config = root.value(QStringLiteral("config")).toArray();
    for (const QJsonValue entry : config)
    {
        LuauContractReferenceType referenceType;
        if (parseType(entry.toObject(), referenceType) == true)
        {
            schema.Aliases.insert(referenceType.Alias, referenceType);
        }
    }
    const QJsonArray operations = root.value(QStringLiteral("operations")).toArray();
    for (const QJsonValue operationValue : operations)
    {
        const QJsonObject operation = operationValue.toObject();
        const QString name = operation.value(QStringLiteral("name")).toString();
        if (name.isEmpty() == true)
        {
            continue;
        }
        QVector<LuauContractArgument> parsedArguments;
        const QJsonArray arguments = operation.value(QStringLiteral("arguments")).toArray();
        parsedArguments.reserve(arguments.size());
        for (const QJsonValue argumentValue : arguments)
        {
            const QJsonObject argument = argumentValue.toObject();
            LuauContractArgument parsed;
            parsed.Name = argument.value(QStringLiteral("name")).toString();
            parsed.HasReference = parseType(argument, parsed.Reference);
            if (parsed.HasReference == true)
            {
                schema.Aliases.insert(parsed.Reference.Alias, parsed.Reference);
            }
            parsedArguments.append(parsed);
        }
        schema.Operations.insert(name, parsedArguments);
    }
    schema.IsValid = true;
    return schema;
}

ProjectBehaviorScripts ReadProjectBehaviorScripts(const QString& projectRoot)
{
    ProjectBehaviorScripts result;
    if (projectRoot.isEmpty() == true)
    {
        return result;
    }
    const QString sidecarPath = QDir(projectRoot).filePath(QStringLiteral("ludus.scripts.json"));
    const QByteArray sidecarBytes = ReadBoundedFile(sidecarPath);
    if (sidecarBytes.isEmpty() == true)
    {
        return result;
    }
    const QJsonObject sidecar = QJsonDocument::fromJson(sidecarBytes).object();
    if (sidecar.size() != SCRIPT_SIDECAR_FIELD_COUNT || sidecar.value(QStringLiteral("version")).toInt() != 1)
    {
        return result;
    }
    if (IsWithinDirectory(projectRoot, sidecar.value(QStringLiteral("contract")).toString(), result.ContractPath) ==
            false ||
        IsWithinDirectory(projectRoot, sidecar.value(QStringLiteral("package")).toString(), result.PackagePath) ==
            false)
    {
        return result;
    }
    result.Schema = ParseLuauContractSchema(ReadBoundedFile(result.ContractPath));
    if (result.Schema.IsValid == false)
    {
        return result;
    }
    const QJsonObject package = QJsonDocument::fromJson(ReadBoundedFile(result.PackagePath)).object();
    const QJsonArray programs = package.value(QStringLiteral("programs")).toArray();
    if (programs.size() > MAX_BEHAVIOR_PACKAGE_PROGRAMS)
    {
        return result;
    }
    const QString packageDir = QFileInfo(result.PackagePath).absolutePath();
    const QString base = QFileInfo(projectRoot).canonicalFilePath();
    for (const QJsonValue entry : programs)
    {
        const QJsonObject program = entry.toObject();
        const QString asset = program.value(QStringLiteral("asset")).toString();
        const QString source = program.value(QStringLiteral("source")).toString();
        if (source.isEmpty() == true || IsValidAssetId(asset) == false)
        {
            continue;
        }
        QString canonicalPath;
        if (IsWithinDirectory(packageDir, source, canonicalPath) == false)
        {
            continue;
        }
        const QString name = base.isEmpty() == true ? canonicalPath : QDir(base).relativeFilePath(canonicalPath);
        result.Scripts.append(
        {
            .Asset = asset,
            .Path = canonicalPath,
            .Name = name,
        });
    }
    result.IsValid = true;
    return result;
}

QList<LuauScriptReference> FindLuauScriptReferences(const LuauContractSchema& schema, QStringView text)
{
    if (schema.IsValid == false || schema.Aliases.isEmpty() == true || text.isEmpty() == true)
    {
        return {};
    }
    const QList<LuauToken> tokens = TokenizeLuau(text);
    LuauReferenceScanner scanner(schema, tokens);
    return scanner.Scan();
}

QList<ContentWorldUse> FindLuauScriptUses(const QString& id,
                                          const LuauContractSchema& schema,
                                          const BehaviorScriptFile& script,
                                          QStringView text)
{
    QList<ContentWorldUse> uses;
    if (id.isEmpty() == true || schema.IsValid == false || schema.Aliases.isEmpty() == true)
    {
        return uses;
    }
    for (const LuauScriptReference& reference : FindLuauScriptReferences(schema, text))
    {
        if (reference.Value != id)
        {
            continue;
        }
        ContentWorldUse use;
        use.World = script.Path;
        use.WorldName = script.Name;
        use.Pointer = QStringLiteral("%1/%2").arg(reference.Field).arg(reference.Occurrence);
        use.Field = reference.Field;
        use.Offset = reference.Start;
        use.Line = GetLineAt(text, reference.Start);
        use.Column = GetColumnAt(text, reference.Start);
        use.IsScript = true;
        use.ScriptAsset = script.Asset;
        use.Occurrence = reference.Occurrence;
        uses.append(use);
    }
    return uses;
}

LuauScriptReferences::LuauScriptReferences(LuauReferenceHost& inoutHost) : mHost(inoutHost) {}

void LuauScriptReferences::SetContract(const QByteArray& contractBytes)
{
    mSchema = ParseLuauContractSchema(contractBytes);
}

void LuauScriptReferences::SetSchema(const LuauContractSchema& schema)
{
    mSchema = schema;
}

bool LuauScriptReferences::IsEntityReference(const CodeReference& reference)
{
    return reference.Scope == ENTITY_SCOPE;
}

QString LuauScriptReferences::GetAssetKind(const CodeReference& reference)
{
    return reference.Scope.startsWith(ASSET_SCOPE_PREFIX) == true ? reference.Scope.sliced(ASSET_SCOPE_PREFIX.size())
                                                                  : QString();
}

QList<CodeReference> LuauScriptReferences::FindReferences(const QString& text) const
{
    if (mSchema.IsValid == false || mSchema.Aliases.isEmpty() == true)
    {
        return {};
    }
    const QList<LuauScriptReference> found = FindLuauScriptReferences(mSchema, text);
    if (found.isEmpty() == true)
    {
        return {};
    }
    const QHash<QString, QString> catalogKinds = ReadSceneCatalogKinds(mHost.GetCatalogRows());
    const bool hasProjectWorlds = mHost.HasProjectWorlds();
    QSet<QString> entityIds;
    bool hasLoadedEntities = false;
    QList<CodeReference> references;
    references.reserve(found.size());
    for (const LuauScriptReference& item : found)
    {
        CodeReference reference;
        reference.Start = item.Start;
        reference.End = item.End;
        reference.Value = item.Value;
        reference.Kind = DescribeReferenceKind(item.Type);
        reference.Scope = EncodeReferenceScope(item.Type);
        reference.IsTerminated = item.IsTerminated;
        if (item.Type.Kind == LuauReferenceKind::WorldEntity)
        {
            if (hasLoadedEntities == false)
            {
                for (const WorldEntityLocation& entity : mHost.FindWorldEntities())
                {
                    entityIds.insert(entity.Id);
                }
                hasLoadedEntities = true;
            }
            reference.Problem = CheckEntityReference(item.Value, hasProjectWorlds, entityIds);
        }
        else
        {
            reference.Problem = CheckAssetReference(item.Value, item.Type.AssetKind, item.IsTerminated, catalogKinds);
        }
        references.append(reference);
    }
    return references;
}

QList<CodeReferenceCandidate> LuauScriptReferences::ListCandidates(const CodeReference& reference) const
{
    QList<CodeReferenceCandidate> candidates;
    if (IsEntityReference(reference) == true)
    {
        QHash<QString, QStringList> worldNamesById;
        QHash<QString, QString> namesById;
        QStringList order;
        for (const WorldEntityLocation& entity : mHost.FindWorldEntities())
        {
            if (worldNamesById.contains(entity.Id) == false)
            {
                order.append(entity.Id);
                namesById.insert(entity.Id, entity.Name);
            }
            else if (namesById.value(entity.Id).isEmpty() == true && entity.Name.isEmpty() == false)
            {
                namesById.insert(entity.Id, entity.Name);
            }
            QStringList& worlds = worldNamesById[entity.Id];
            if (worlds.contains(entity.WorldName) == false)
            {
                worlds.append(entity.WorldName);
            }
        }
        for (const QString& id : order)
        {
            const QStringList& worlds = worldNamesById.value(id);
            const QString location = worlds.size() == 1 ? worlds.at(0) : QStringLiteral("%1 Worlds").arg(worlds.size());
            const QString name = namesById.value(id);
            candidates.append(
            {
                .Value = id,
                .Detail = name.isEmpty() == true ? location : name + QStringLiteral(" · ") + location,
            });
        }
        return candidates;
    }
    const QString requiredKind = GetAssetKind(reference);
    for (const ContentRow& row : mHost.GetCatalogRows())
    {
        if (row.IsPending == true)
        {
            continue;
        }
        QString rowKind;
        if (TryGetSceneAssetKind(row.Type, rowKind) == false)
        {
            continue;
        }
        if (requiredKind.isEmpty() == false && rowKind != requiredKind)
        {
            continue;
        }
        candidates.append(
        {
            .Value = row.Id,
            .Detail = DescribeCatalogRowBriefly(row),
        });
    }
    return candidates;
}

QString LuauScriptReferences::DescribeReference(const CodeReference& reference) const
{
    if (reference.Problem.isEmpty() == false)
    {
        return {};
    }
    if (IsEntityReference(reference) == true)
    {
        const QList<WorldEntityLocation> matches = findEntitiesNamed(reference.Value);
        if (matches.isEmpty() == true)
        {
            return {};
        }
        const WorldEntityLocation& first = matches.at(0);
        QStringList lines;
        lines.append(first.Name.isEmpty() == true ? QStringLiteral("Entity %1").arg(first.Id)
                                                  : QStringLiteral("Entity %1 (%2)").arg(first.Name, first.Id));
        const qsizetype shownCount = qMin(matches.size(), MAX_HOVER_WORLDS);
        for (qsizetype index = 0; index < shownCount; ++index)
        {
            const WorldEntityLocation& match = matches.at(index);
            lines.append(QStringLiteral("%1 · line %2").arg(match.WorldName).arg(match.Line));
        }
        if (matches.size() > MAX_HOVER_WORLDS)
        {
            lines.append(QStringLiteral("and %1 more Worlds").arg(matches.size() - MAX_HOVER_WORLDS));
        }
        lines.append(QStringLiteral("Ctrl+click to open in the World."));
        return lines.join(QLatin1Char('\n'));
    }
    const ContentRow* rowOrNull = findCatalogRowOrNull(reference.Value);
    if (rowOrNull == nullptr)
    {
        return {};
    }
    QStringList lines;
    const QString title = rowOrNull->Label.isEmpty() == true ? rowOrNull->Id : rowOrNull->Label;
    lines.append(QStringLiteral("%1: %2").arg(GetContentTypeName(rowOrNull->Type), title));
    lines.append(rowOrNull->Id);
    if (rowOrNull->Path.isEmpty() == false)
    {
        lines.append(rowOrNull->Path);
    }
    if (rowOrNull->Dependencies.isEmpty() == false)
    {
        lines.append(QStringLiteral("Uses %1").arg(rowOrNull->Dependencies.join(QStringLiteral(", "))));
    }
    lines.append(QStringLiteral("Ctrl+click to show in the Content browser."));
    return lines.join(QLatin1Char('\n'));
}

QImage LuauScriptReferences::GetReferencePreview(const CodeReference& reference) const
{
    if (reference.Problem.isEmpty() == false || IsEntityReference(reference) == true)
    {
        return {};
    }
    const ContentRow* rowOrNull = findCatalogRowOrNull(reference.Value);
    if (rowOrNull == nullptr)
    {
        return {};
    }
    return mHost.FindPreview(*rowOrNull);
}

bool LuauScriptReferences::OpenReference(const CodeReference& reference, QString& outMessage)
{
    if (IsEntityReference(reference) == true)
    {
        return mHost.OpenWorldEntity(reference.Value, outMessage);
    }
    return mHost.RevealContent(reference.Value, outMessage);
}

const ContentRow* LuauScriptReferences::findCatalogRowOrNull(const QString& id) const
{
    for (const ContentRow& row : mHost.GetCatalogRows())
    {
        if (row.IsPending == false && row.Id == id)
        {
            return &row;
        }
    }
    return nullptr;
}

QList<WorldEntityLocation> LuauScriptReferences::findEntitiesNamed(const QString& id) const
{
    QList<WorldEntityLocation> matches;
    for (const WorldEntityLocation& entity : mHost.FindWorldEntities())
    {
        if (entity.Id == id)
        {
            matches.append(entity);
        }
    }
    return matches;
}
} // namespace ludus::editor
