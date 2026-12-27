#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

#include <QImage>
#include <QString>
#include <QVector>

namespace ludus::editor
{
/// Mesh and image data shared by terrain generation and scene extraction.
struct PreviewMesh final
{
    QString Id;
    QVector<foundation::math::Vector3> Positions;
    QVector<foundation::math::Vector2> Uvs;
    QVector<foundation::math::Vector3> Normals;
    QVector<foundation::uint32> Indices;
};
struct PreviewTexture final
{
    QString Id;
    QImage Pixels;
    /// Linear data (a cooked v6 surface map), uploaded as RGBA8 unorm rather than sRGB.
    bool IsLinear = false;
};
} // namespace ludus::editor
