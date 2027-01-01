"""Reuse the mixed-query CPU oracle with the shared-primary scene and its fixed center rays."""
from pathlib import Path

here = Path(__file__).resolve().parent
tests = here.parent / 'modules/graphics/renderer/tests'
source = (tests / 'mixed_query_oracle.cpp').read_text()
source = source.replace('#include "mixed_query_oracle.h"', '''#include "scene_query_oracle.h"
#include "shared_primary_scene.h"
#include <ludus/foundation/math/addressed_random.hpp>''')
header = (tests / 'mixed_query_oracle.h').read_text()
records = header[header.index('/// A hit'):header.index('/// Trace path item')]
source = source.replace('using namespace foundation;', 'using namespace foundation;\n' + records)
source = source.replace('MixedQueryScene', 'SharedPrimaryScene')
# The shared primary scene contains no Field or voxel. Keep its independent float64 triangle and sphere tests.
start = source.index('    for (usize index = 0; index < source.Inputs.Fields')
source = source[:start] + source[source.index('    return result;\n}', start):]
source = source.replace('const MixedPathStream& stream) noexcept\n{\n    MixedPathOracleSample',
                        'const MixedPathStream& stream, SceneQueryOracleRay ray) noexcept\n{\n    MixedPathOracleSample')
start = source.index('    const float64 column =')
source = source[:start] + source[source.index('    Vector3d throughput',start):]
source = source.replace('MIXED_PATH_', 'SHARED_PRIMARY_')
# Both mask texels have the same RGB. The CPU triangle oracle independently tests alpha at the actual UV.
source = source.replace('    result.Bsdf.BaseColor = material.BaseColor;', '''    result.Bsdf.BaseColor = material.BaseColor;
    if (isTriangle == true && material.IsAlphaMasked == true)
    {
        const internal::ReferenceTriangle& triangle = scene.Triangles[hit.Index];
        const math::Vector4 texel = internal::SampleReferenceTexture(scene.Instances[triangle.Instance], {});
        result.Bsdf.BaseColor = math::Hadamard(material.BaseColor, math::Vector3{texel.X, texel.Y, texel.Z});
    }''')
(here / 'primary_oracle.inc').write_text(source)
