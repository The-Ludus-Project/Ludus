#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/tooling/shader_language/format_style.hpp>
#include <ludus/tooling/shader_language/formatter.hpp>

#include "internal/slang_formatting.h"

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
struct ShaderStyleFile final
{
    QString Path;
    QByteArray Bytes;
    QString Error;
    bool IsPresent = false;
    bool IsWritable = false;
};

struct ShaderStyleInput final
{
    SlangFormatRequest Paths;
    bool IsSlang = false;
    QByteArray Draft;
    QByteArray Source;
    QList<tooling::shader_language::FormatSpan> Selections;
};

struct ShaderStyleOption final
{
    QString Value;
    QString Origin;
    QStringList History;
};

struct ShaderStylePreview final
{
    QMap<QString, ShaderStyleOption> Options;
    QMap<QString, tooling::shader_language::StyleBinding> Bindings;
    foundation::Sha256Digest Revision;
    QString Warning;
    QString Error;
    QString Before;
    QString After;
    QString Difference;
    QString Base;
    QByteArray Expanded;
    bool IsResolved = false;
};

/// The only write target is the nearest shader layer beside the source. Parents are borrowed read-only.
[[nodiscard]] ShaderStyleFile ReadShaderStyleFile(const SlangFormatRequest& paths);
/// Revalidate the destination and inherited style and conditionally publish only the draft.
[[nodiscard]] QString
ApplyShaderStyle(const ShaderStyleInput& input, const ShaderStyleFile& original, const ShaderStylePreview& preview);
/// Operates only on captured bytes and paths. Safe to run on a worker.
[[nodiscard]] ShaderStylePreview PreviewShaderStyle(const ShaderStyleInput& input);
/// Encode a decoded option for a local assignment or a standalone export.
[[nodiscard]] QByteArray EncodeShaderStyleValue(const QString& key, const QString& value);
/// Change one parsed leaf, preserving unrelated comments and mapping entries. Empty resets the leaf.
[[nodiscard]] QByteArray
EditShaderStyle(const QByteArray& draft, const ShaderStylePreview& preview, const QString& key, const QString& value);
} // namespace ludus::editor
