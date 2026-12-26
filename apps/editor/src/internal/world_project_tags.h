#pragma once

#include <QByteArray>
#include <QString>

namespace ludus::editor
{
/// Read the optional project extension. Only absence yields successful empty bytes.
[[nodiscard]] bool ReadProjectTags(const QString& root, QByteArray& outBytes, QString& outError);
} // namespace ludus::editor
