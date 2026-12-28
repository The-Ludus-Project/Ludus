"""Round-trip native LUHDR01 captures through an offline tool and compare them with the renderer's copy API.

The renderer tests write NAME.luhdr with NAME.pixels (the CopyReferencePixels means and counts) and NAME.json (the
requested settings) when LUDUS_REFERENCE_HDR_DIRECTORY names a directory.

  check_reference_hdr.py reference-hdr --test-binary ludus_renderer_tests [--filter "[reference-hdr]"]
  check_reference_hdr.py compare-render --directory captures --max-rmse 0.001 [--pairs "GPU-compute_raw_AOVs*"]
      [--require-gpu-settings]

With --max-rmse, compare-render also compares the complete cpu_oracle and gpu_compute files of each request that
--pairs selects, and refuses pairs whose settings differ. --require-gpu-settings fails when those pairs miss a value
of an optical setting, an optical medium or a geometric capture, so a skipped case cannot pass unnoticed.
"""
import argparse
from contextlib import redirect_stderr, redirect_stdout
import fnmatch
import importlib.util
from importlib.machinery import SourceFileLoader
import io
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
from unittest import mock

from capture_hdr import OPTICAL_SETTINGS

SCRIPTS = Path(__file__).resolve().parents[1]
RECORD = struct.Struct('<fffI')
SKIPPED = 77  # The CTest SKIP_RETURN_CODE of the compare-render check.
CPU_SUFFIX = '.cpu_oracle'
GPU_SUFFIX = '.gpu_compute'
PARTIAL_SUFFIX = '.partial'  # Precedes the traversal in the name of an unfinished capture.


def load_tool(name):
    loader = SourceFileLoader(name.replace('-', '_'), str(SCRIPTS / name))
    spec = importlib.util.spec_from_loader(loader.name, loader)
    module = importlib.util.module_from_spec(spec)
    sys.modules[loader.name] = module  # dataclasses resolve annotations through the module table
    loader.exec_module(module)
    return module


def run_tool(tool, *arguments):
    """Run a tool's command-line entry point in this process and return its exit status and standard output.

    Its failure notice is dropped, because callers read the reported causes; a rejected file raises SystemExit.
    """
    output = io.StringIO()
    with mock.patch.object(sys, 'argv', [tool.__name__, *map(str, arguments)]), redirect_stdout(output), \
            redirect_stderr(io.StringIO()):
        status = tool.main()
    return status or 0, output.getvalue()


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def read_request(path):
    """Read the requested settings, with each float32 decoded from its bit pattern and listed by component."""
    expected = json.loads(path.read_text(encoding='utf-8'))
    for name, patterns in expected.pop('float32_bits').items():
        expected[name] = list(struct.unpack(f'<{len(patterns)}f', struct.pack(f'<{len(patterns)}I', *patterns)))
    return expected


def check_settings(name, metadata, expected):
    medium = metadata['medium']
    reported = dict(metadata, has_medium=medium is not None,
                    **{f'medium_{key}': value for key, value in (medium or {}).items()})
    lens = metadata['thin_lens']
    reported['has_lens'] = lens is not None
    for scalar in ('optical_wavelength_world', 'secondary_distance'):
        reported[scalar] = [reported[scalar]]
    if lens is not None:
        # The request writes an infinite focus as zero, as the file does.
        reported.update(lens_blade_count=lens['blade_count'],
                        lens_aperture_diameter_world=[lens['aperture_diameter_world']],
                        lens_focus_distance_world=[lens['focus_distance_world'] or 0.0],
                        lens_blade_rotation_radians=[lens['blade_rotation_radians']])
    different = {key: (value, reported[key]) for key, value in expected.items() if reported[key] != value}
    require(not different, f'{name}: requested and reported settings differ: {different}')
    is_polarimetric = expected['optical_polarization'] == 'polarimetric'
    require(bool(metadata['unrecorded_settings']) == is_polarimetric, f'{name}: wrong list of unrecorded settings')


def check_reference_export(tool, capture, records, expected, scratch):
    """reference-hdr: compare the manifest with the request and the PFM and count extrema with the copied pixels."""
    pfm, manifest = scratch / 'capture.pfm', scratch / 'capture.json'
    run_tool(tool, capture, '--pfm', pfm, '--manifest', manifest)
    metadata = json.loads(manifest.read_text(encoding='utf-8'))
    check_settings(capture.name, metadata, expected)
    width, height = metadata['width'], metadata['height']
    pixels = list(RECORD.iter_unpack(records))
    counts = [pixel[3] for pixel in pixels]
    require((metadata['minimum_samples'], metadata['maximum_samples']) == (min(counts), max(counts)),
            f'{capture.name}: committed counts differ from the copied pixels')
    rows = [b''.join(struct.pack('<fff', *pixel[:3]) for pixel in pixels[row * width:(row + 1) * width])
            for row in range(height - 1, -1, -1)]
    require(pfm.read_bytes() == f'PF\n{width} {height}\n-1.0\n'.encode('ascii') + b''.join(rows),
            f'{capture.name}: PFM radiance differs from the copied pixels')


def check_comparison(tool, capture, records, expected, scratch):
    """compare-render: check the pixels it measures, and that a file passes against itself only when it is complete
    and records every setting."""
    import numpy as np
    from PIL import Image, ImageCms, ImageOps

    image = tool.read_image(capture, np, Image, ImageCms, ImageOps)
    copied = np.frombuffer(records, dtype=[('rgb', '<f4', (3,)), ('samples', '<u4')])
    require(np.array_equal(image.rgb, copied['rgb']) and np.array_equal(image.samples, copied['samples']),
            f'{capture.name}: measured pixels differ from the copied pixels')
    status, output = run_tool(tool, capture, capture, '--max-rmse', 0, '-o', scratch / 'self.html')
    report = json.loads(output)
    check_settings(capture.name, report['candidate'], expected)
    can_pass = expected['partial'] is False and expected['optical_polarization'] != 'polarimetric'
    require((status == 0) == can_pass, f'{capture.name}: unexpected regression result {report["regression"]}')


def pair_traversals(captures, patterns):
    """Pair the complete CPU and GPU files of each selected request."""
    pairs = [(path, path.with_name(path.name.replace(CPU_SUFFIX, GPU_SUFFIX))) for path in captures
             if path.stem.endswith(CPU_SUFFIX) and not path.stem.endswith(PARTIAL_SUFFIX + CPU_SUFFIX)
             and any(fnmatch.fnmatchcase(path.name, pattern) for pattern in patterns)]
    return [(cpu, gpu) for cpu, gpu in pairs if gpu in captures]


def find_missing_settings(compared):
    """List the optical setting values, optical media and geometric captures that no compared pair covers."""
    wanted = {(setting, value) for setting, (default, values) in OPTICAL_SETTINGS.items()
              for value in (default, *values.values())}
    wanted |= {('optical_medium', True), ('optical_connection', None)}
    covered = {(setting, metadata[setting]) for metadata in compared for setting in OPTICAL_SETTINGS}
    covered |= {('optical_medium', metadata['medium'] is not None) for metadata in compared
                if metadata['optical_connection'] is not None}
    return sorted(f'{setting}={value}' for setting, value in wanted - covered)


def compare_traversals(tool, pairs, maximum_rmse, scratch):
    """Compare each CPU file with its GPU file and return the GPU metadata.

    A polarimetric pair is measured but never reported as parity.
    """
    require(pairs, 'No selected request has both a CPU-oracle and a GPU-compute capture')
    compared = []
    failures = []
    for index, (cpu, gpu) in enumerate(pairs):
        _, output = run_tool(tool, cpu, gpu, '--max-rmse', maximum_rmse, '-o', scratch / f'pair-{index}.html')
        report = json.loads(output)
        metadata = report['candidate']
        compared.append(metadata)
        result = 'parity' if report['regression']['passed'] else 'no parity'
        print(f"{cpu.name}: {metadata['optical_connection'] or 'geometric'}, RMSE {report['metrics']['rmse']:.3g}, "
              f"{result} {report['regression']['failures'] or ''}")
        is_unrecorded = metadata['optical_polarization'] == 'polarimetric'
        if report['regression']['passed'] is is_unrecorded or report['metrics']['rmse'] > maximum_rmse:
            failures.append(cpu.name)
    require(not failures, f'Traversal comparison failed for {failures}')
    return compared


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('tool', choices=('reference-hdr', 'compare-render'))
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument('--test-binary', type=Path, help='renderer test executable that writes the captures')
    source.add_argument('--directory', type=Path, help='captures written by an earlier test run')
    parser.add_argument('--filter', default='[reference-hdr]', help='Catch2 test filter for --test-binary')
    parser.add_argument('--pairs', nargs='+', default=['*'],
                        help='globs that select the CPU/GPU pairs by file name, which starts with the test name')
    parser.add_argument('--require-gpu-settings', action='store_true',
                        help='with --max-rmse: fail unless the pairs cover every optical setting')
    parser.add_argument('--max-rmse', type=float, help='compare-render only: tolerance between the two traversals')
    arguments = parser.parse_args()
    if arguments.max_rmse is not None and arguments.tool != 'compare-render':
        parser.error('--max-rmse needs compare-render')
    if arguments.require_gpu_settings and arguments.max_rmse is None:
        parser.error('--require-gpu-settings needs --max-rmse')
    if arguments.tool == 'compare-render' and any(importlib.util.find_spec(name) is None for name in ('numpy', 'PIL')):
        print('compare-render needs numpy and Pillow. Install both to run this check.')
        return SKIPPED
    tool = load_tool(arguments.tool)
    check = check_reference_export if arguments.tool == 'reference-hdr' else check_comparison
    with tempfile.TemporaryDirectory() as temporary:
        directory = arguments.directory or Path(temporary) / 'captures'
        if arguments.test_binary is not None:
            directory.mkdir()
            subprocess.run([str(arguments.test_binary), arguments.filter], check=True,
                           env=dict(os.environ, LUDUS_REFERENCE_HDR_DIRECTORY=str(directory)))
        captures = sorted(directory.glob('*.luhdr'))
        require(captures, f'{directory}: no captures')
        for index, capture in enumerate(captures):
            scratch = Path(temporary) / str(index)
            scratch.mkdir()
            check(tool, capture, capture.with_suffix('.pixels').read_bytes(),
                  read_request(capture.with_suffix('.json')), scratch)
        print(f'{arguments.tool}: {len(captures)} captures keep their settings, means and counts')
        if arguments.max_rmse is not None:
            pairs = pair_traversals(captures, arguments.pairs)
            compared = compare_traversals(tool, pairs, arguments.max_rmse, Path(temporary))
            print(f'{len(compared)} CPU/GPU pairs compared')
            if arguments.require_gpu_settings:
                missing = find_missing_settings(compared)
                require(not missing, f'No CPU/GPU pair covers {", ".join(missing)}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
