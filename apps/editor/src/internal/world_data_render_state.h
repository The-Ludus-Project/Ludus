#pragma once

// What the graph preview takes from World Data and reports back (WD6). It names no renderer type, so the World Data
// window and its tests read it without a viewport device.

#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QString>

namespace ludus::editor
{
/// One complete packed version of one graph input.
struct WorldDataRecordSet final
{
    /// Qualified input name, such as `Main/edges`.
    QString Input;
    /// Shader target name that Key describes, such as `metal`.
    QString Target;
    /// Layout digest that packed Records.
    QByteArray Key;
    foundation::int64 Stride = 0;
    foundation::int64 Capacity = 0;
    foundation::int64 ActiveCount = 0;
    /// Version of the packed preview that produced the records.
    foundation::uint64 Version = 0;
    /// Active records only.
    QByteArray Records;

    [[nodiscard]] bool operator==(const WorldDataRecordSet&) const = default;
};

/// What the graph preview last drew for one input.
struct WorldDataRenderState final
{
    /// Whether the drawn graph read a publication of this input.
    bool IsAdmitted = false;
    /// Packed version that it read.
    foundation::uint64 Version = 0;
    foundation::int64 ActiveCount = 0;
    foundation::int64 UploadBytes = 0;
    /// Why the newest version is not drawn, or empty.
    QString Problem;
    /// Whether building the graph again repairs Problem.
    bool ShouldBuild = false;

    [[nodiscard]] bool operator==(const WorldDataRenderState&) const = default;
};
} // namespace ludus::editor
