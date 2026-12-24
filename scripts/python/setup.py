"""Package the built-in render graph templates, which the renderer owns outside this directory."""
from pathlib import Path
import shutil

from setuptools import setup
from setuptools.command.build_py import build_py

TEMPLATES = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/render_graphs'


class BuildWithTemplates(build_py):
    """Copy the templates that `ludus render-graph new --template` reads into the installed package."""

    def run(self):
        super().run()
        if self.editable_mode:
            return  # The checkout's own templates are found first.
        if TEMPLATES.is_dir() is False:
            raise RuntimeError(f'{TEMPLATES} is missing; build ludus-tools from a Ludus checkout')
        target = Path(self.build_lib) / 'ludus_tools/render_graphs'
        shutil.rmtree(target, ignore_errors=True)
        shutil.copytree(TEMPLATES, target)


setup(cmdclass={'build_py': BuildWithTemplates})
