"""Build a selection-only NativeQuery plan for the Windows viewport test."""

import sys
from pathlib import Path

from ludus_tools.render_graph_execution import _runtime_contents, encode_runtime_package


def stage_native_selection(hybrid_package, destination):
    # Like the renderer activation test, provide no ray stages. The viewport must
    # select raster before GPU preparation. Never label software DXIL as DXR.
    contents = _runtime_contents(hybrid_package, 'Default')
    for render_pass in contents['passes']:
        if render_pass['Program'] == 'RayTracing':
            render_pass['Traversal'] = 'NativeQuery'
    contents['artifacts'] = {key: value for key, value in contents['artifacts'].items() if key[0] != 'RayTracing'}
    contents['recipe_keys'] = [entry for entry in contents['recipe_keys'] if entry['program'] != 'RayTracing']
    # These scene bindings belong to the removed compute stage.
    contents.update(atmosphere_sky=False, failure_summary=False)
    destination.write_bytes(encode_runtime_package(contents))


if __name__ == '__main__':
    stage_native_selection(Path(sys.argv[1]), Path(sys.argv[2]))
