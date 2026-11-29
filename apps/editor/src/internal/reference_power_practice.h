#pragma once

#include <QString>
#include <QTemporaryDir>

namespace ludus::editor
{
struct ReferencePowerPractice final
{
    QTemporaryDir Directory;
    QString MaskedFile;
    QString UnmaskedFile;
    QString PatternFile;
};

/// Prepares disposable raw captures for one practice window.
[[nodiscard]] bool PrepareReferencePowerPractice(ReferencePowerPractice& inoutPractice, QString& outError);
} // namespace ludus::editor
