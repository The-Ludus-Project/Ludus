"""Stage the SDK proposal experiment as a resizable, camera-driven Editor project."""
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'scripts/python'))
from test_render_graph_operation_plan import make_study


def stage(project, profile):
    manifest = make_study(project, profile)
    (project / 'main.lushader.json').write_text(json.dumps(manifest))
    for file in ('main.lurender.json', 'transport.lurender.json'):
        path = project / file
        graph = json.loads(path.read_text())
        for configuration in graph['configurations']:
            for node in configuration['nodes']:
                if node['kind'] == 'Target':
                    node['extent'] = 'RenderSize'
                    configuration['nodes'].append(dict(id='renderSize', kind='RenderSize',
                                                       extent=dict(reference='View', scale=[1, 1])))
                    configuration['edges'].append({'from': 'renderSize.size', 'to': 'color.size'})
                if node['kind'] == 'ComputePipeline':
                    node['invocation']['dimensions'] = 'ColorTarget'
        path.write_text(json.dumps(graph))
    estimator = project / 'main_shaders/estimate.luslh'
    estimator.write_text((Path(__file__).parent / 'proposal_preview.luslh').read_text())


if __name__ == '__main__':
    stage(Path(sys.argv[1]), 'metal' if sys.platform == 'darwin' else 'spirv')
