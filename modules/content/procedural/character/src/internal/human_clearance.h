#pragma once

#include "human_mesh.h"

namespace ludus::content::procedural::human
{
/// A skin triangle prepared for distance queries.
struct SkinFace final
{
    StaticArray<Vector3d, CORNERS> Points{};
    Vector3d Normal;
    /// Interior angles in radians.
    StaticArray<float64, CORNERS> Angles{};
    /// Bounding sphere.
    Vector3d Center;
    float64 Radius = 0;
};

bool TryPrepareSkin(const foundation::Array<Triangle>& triangles,
                    const foundation::Array<Vector3d>& skin,
                    foundation::Array<SkinFace>& outFaces) noexcept;
/// Signed distance to the skin in metres; negative under it. Sheets that touch, such as closed lips, are read together.
float64 MeasureSkinDistance(const foundation::Array<SkinFace>& faces, Vector3d query) noexcept;
} // namespace ludus::content::procedural::human
