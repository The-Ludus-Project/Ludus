#pragma once

#include <QByteArray>
#include <QStringList>

namespace ludus::editor
{
/// Names of the top-level structs that a shader source defines, in source order. A picker offers them; the project
/// tools preprocess the source and verify the chosen struct's storage layout.
[[nodiscard]] QStringList FindDeclaredShaderStructs(const QByteArray& source);
} // namespace ludus::editor
