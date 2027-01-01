#pragma once

#include <QByteArray>
#include <QString>

namespace ludus::editor
{
/// Read the optional project extension. Only absence yields successful empty bytes.
[[nodiscard]] bool ReadProjectTags(const QString& root, QByteArray& outBytes, QString& outError);

/// First bytes of a World's recovery snapshot, which bind it to the schema and saved World it was taken from.
[[nodiscard]] QByteArray MakeWorldRecoveryHeader(const QByteArray& schema, const QByteArray& savedWorld);
} // namespace ludus::editor
