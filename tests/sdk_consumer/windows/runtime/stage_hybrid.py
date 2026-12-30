"""Stage the same Windows hybrid template from the source tree or a relocated SDK."""

from pathlib import Path
import sys

from ludus_tools import render_graph, render_graph_templates


def stage_hybrid(destination):
    files = render_graph_templates.template_files('hybrid-shadows', ('dxil',), render_graph)
    for name, source in files.items():
        path = destination / name
        data = source.encode('utf-8')
        if not path.is_file() or path.read_bytes() != data:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)


if __name__ == '__main__':
    stage_hybrid(Path(sys.argv[1]))
