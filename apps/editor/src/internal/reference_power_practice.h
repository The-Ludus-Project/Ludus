#pragma once

#include <QString>
#include <QTemporaryDir>

namespace ludus::editor
{
struct ReferencePowerPractice final
{
    QTemporaryDir Directory;
    QString Guide;
    QString MaskedFile;
    QString UnmaskedFile;
    QString PatternFile;
};

/// Prepares the bundled guide and disposable raw captures for one practice window.
[[nodiscard]] bool PrepareReferencePowerPractice(ReferencePowerPractice& inoutPractice, QString& outError);
} // namespace ludus::editor
