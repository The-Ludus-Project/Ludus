#pragma once
// Authored masked coverage shared by the masked visibility and depth-only fragments.
// Fragments with mesh-space X below mask.Threshold are discarded, matching the alpha-masked quad texture.
void ApplyCoverage(RasterVarying value)
{
    if (value.PositionMesh.x < mask.Threshold)
    {
        discard;
    }
}
