#pragma once

#include "internal/code_navigation.h"
#include "internal/language_positions.h"

#include <QJsonObject>
#include <QJsonValue>
#include <QMap>

namespace ludus::editor
{
/// Trusted captured context source; File is empty for generated/rewritten read-only text.
struct CodeNavigationSource final
{
    QString File;
    QString Text;
    bool IsReadOnly = false;
};
/// Exact URI inventory captured by the compiler context provider; no arbitrary URI reads.
using CodeNavigationSources = QMap<QString, CodeNavigationSource>;

/// Resolves an on-demand URI in a project-owned or selected SDK source root.
/// Implementations validate the canonical path before reading it.
class CodeNavigationSourceResolver
{
public:
    virtual ~CodeNavigationSourceResolver() = default;
    [[nodiscard]] virtual CodeNavigationSource ResolveSource(const QString& uri, bool isEdit) const = 0;
};

/// Parse bounded LSP navigation results without disk access or editor mutation.
/// Unknown URIs, invalid ranges and generated symbols outside the editable span are
/// excluded from Go to Symbol. Definitions/references can inspect generated text read-only.
[[nodiscard]] QList<CodeNavigationTarget>
ReadCodeNavigationResults(CodeNavigationKind kind,
                          const QJsonValue& value,
                          const QString& uri,
                          const QString& unit,
                          const QString& prefix,
                          const QString& source,
                          const QString& file,
                          const CodeNavigationSources& sources,
                          QString& outMessage,
                          LanguagePositionEncoding encoding = LanguagePositionEncoding::Utf16,
                          const CodeNavigationSourceResolver* resolverOrNull = nullptr);
/// Strict zero-based UTF-16 protocol position, preserving outOffset on failure.
[[nodiscard]] bool
GetCodeProtocolOffset(const QString& text, const QJsonObject& position, foundation::int32& outOffset);
} // namespace ludus::editor
