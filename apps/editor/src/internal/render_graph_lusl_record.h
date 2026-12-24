#pragma once

#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QString>

namespace ludus::editor
{
/// One field of a Buffer record struct.
struct RenderGraphLuslRecordField final
{
    QString Name;
    /// The LUSL spelling of the element type: a scalar, a vector or the name of another struct of the record.
    QString Type;
    /// The array lengths, outermost first; empty for a single value.
    QList<foundation::uint32> Lengths;
    /// Type names a struct.
    bool IsStruct = false;
};

/// One struct of a Buffer record.
struct RenderGraphLuslRecordStruct final
{
    QString Name;
    QList<RenderGraphLuslRecordField> Fields;
};

/// Read Buffer record struct `type` of the `.luslh` header `source` with the LUSL front end, as the build reads its
/// fields from shader reflection. `files` holds the package draft and the SDK headers below `sdkDirectory`.
/// outStructs receives the record last and the structs its fields name before it.
///
/// The build admits 32-bit float, int and uint scalars and vectors, structs of them and fixed arrays. False, with a
/// clause in outError that names the repair, for any other field or a header that does not check. outStructs is then
/// empty.
[[nodiscard]] bool ReadRenderGraphLuslRecord(const QMap<QString, QByteArray>& files,
                                             const QString& sdkDirectory,
                                             const QString& source,
                                             const QString& type,
                                             QList<RenderGraphLuslRecordStruct>& outStructs,
                                             QString& outError);
} // namespace ludus::editor
