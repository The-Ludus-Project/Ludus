"""Offline still provenance, settings lookup and numeric review for detached captures."""

from __future__ import annotations

import base64
from html import escape
import json
import math
from pathlib import Path
import struct
import zlib

from . import graphics_capture as capture
from .errors import ToolingError

OUTPUT_FORMAT = 'ludus-capture-output'
REFERENCE_FORMAT = 'ludus-capture-still-reference'
INDEX_FORMAT = 'ludus-capture-index'
NOTE_FORMAT = 'ludus-capture-investigation'
VERSION = 1
MAX_PIXELS = 1024 * 1024
MAX_AXIS_VALUES = 8
LINEAR = 'scene-linear-f32le'
STILL = b'# ludus-capture '


def require(condition, message):
    if not condition:
        raise ToolingError('GraphicsCaptureEvidence', message)


def is_number(value):
    return type(value) in (int, float) and abs(value) <= 1e12 and math.isfinite(value)


def check_format(data, name):
    require(data.get('format') == name and type(data.get('version')) is int and data['version'] == VERSION,
            f'Expected {name} version {VERSION}.')


def document(path):
    return capture.load_document(path)[1]


def take_file(path, length):
    with path.open('rb') as stream:
        data = stream.read(length + 1)
    require(len(data) == length, f'{path.name}: expected exactly {length} pixel bytes.')
    return data


def view_path(root, relative, is_directory=False):
    path = root
    for part in capture.relative_path(relative).parts:
        path /= part
        require(not path.is_symlink(), f'{relative} crosses a symbolic link.')
    if is_directory:
        require(path.is_dir(), f'Missing detached bundle {relative}.')
    return path


class Bundle:
    """Verified producer attachments shared by SDK outputs and Editor viewport stills."""

    def __init__(self, bundle):
        self.bundle = bundle
        self.capture = capture.verify(bundle)
        raw, receipt = capture.load_document(bundle / capture.RECEIPT_NAME)
        require(capture.digest(raw) == self.capture['producerReceiptSha256'], 'Producer receipt changed during review.')
        self.files = {entry['path']: entry for entry in receipt['files']}

    def file(self, name, kind):
        require(type(name) is str and name in self.files and self.files[name]['kind'] == kind,
                f'Missing verified {kind} attachment {name!r}. Recover it from the original capture.')
        return capture.evidence_path(self.bundle / 'evidence', name)

    def read_pixels(self, name, kind, size):
        data = take_file(self.file(name, kind), size)
        require(capture.digest(data) == self.files[name]['sha256'], f'{name} changed during review.')
        return data

    def read_document(self, name, kind):
        data, parsed = capture.load_document(self.file(name, kind))
        require(capture.digest(data) == self.files[name]['sha256'], f'{name} changed during review.')
        return parsed


class Output(Bundle):
    """A selected output and the data verified with its native capture."""

    def __init__(self, bundle, name):
        super().__init__(bundle)
        self.name = name
        self.metadata = self.read_document(name, 'output')
        check_format(self.metadata, OUTPUT_FORMAT)
        self.sha256 = self.files[name]['sha256']
        for field in ('camera', 'stage', 'colorTransform'):
            require(type(self.metadata.get(field)) is str and self.metadata[field], f'Missing output {field}.')
        extent = self.metadata.get('extent')
        require(type(extent) is list and len(extent) == 2 and all(type(n) is int and n > 0 for n in extent)
                and extent[0] * extent[1] <= MAX_PIXELS, 'Invalid output extent.')
        self.width, self.height = extent
        require(is_number(self.metadata.get('exposure')) and self.metadata['exposure'] > 0,
                'Missing or invalid authored exposure.')
        require(self.metadata.get('encoding') == LINEAR, 'Expected scene-linear float32 encoding.')
        self.inputs = {}
        for field, kind in (('world', 'world'), ('graph', 'graph'), ('graphFamily', 'graph'),
                            ('recipe', 'recipe'), ('cameraInput', 'recipe')):
            relative = self.metadata.get(field)
            self.file(relative, kind)
            self.inputs[field] = self.files[relative]['sha256']
        self.display = self.read_pixels(self.metadata.get('display'), 'output', self.width * self.height * 3)
        self.linear = self.read_linear(self.metadata.get('linear'), 'output')

    def read_linear(self, name, kind):
        values = struct.unpack(f'<{self.width * self.height}f',
                               self.read_pixels(name, kind, self.width * self.height * 4))
        require(all(not math.isinf(value) for value in values), 'Linear output contains infinite samples.')
        return values

    def reference(self, bundle_name):
        capture.relative_path(bundle_name)
        return dict(format=REFERENCE_FORMAT, version=VERSION, bundle=bundle_name, captureId=self.capture['id'],
                    output=self.name, outputSha256=self.sha256, pixelSha256=self.pixel_digest(self.display))

    def pixel_digest(self, rgb):
        return capture.digest(struct.pack('<II', self.width, self.height) + rgb)

    def information(self):
        return dict(captureId=self.capture['id'], output=self.name, outputSha256=self.sha256,
                    viewerArtifact=self.capture['viewerArtifact'], shaders=self.capture['shaders'],
                    settings={key: self.metadata[key] for key in ('camera', 'exposure', 'extent', 'stage',
                                                                   'colorTransform', 'encoding')},
                    inputs=self.inputs)


def export_still(evidence_root, bundle_name, output_name, destination):
    """Write a P6 review still and return the reference that can accompany a stripped copy."""
    output = Output(view_path(evidence_root, bundle_name, True), output_name)
    reference = output.reference(bundle_name)
    with destination.open('xb') as stream:
        stream.write(b'P6\n' + STILL + capture.encode(reference) +
                     f'{output.width} {output.height}\n255\n'.encode() + output.display)
    return reference


def inspect_still(evidence_root, still, sidecar=None):
    with still.open('rb') as stream:
        require(stream.readline(4) == b'P6\n', 'Expected an exported P6 RGB still.')
        line = stream.readline(capture.MAX_JSON_BYTES + 1)
        embedded = None
        if line.startswith(STILL):
            try:
                embedded = json.loads(line[len(STILL):])
            except (ValueError, RecursionError) as error:
                raise ToolingError('GraphicsCaptureEvidence', 'Invalid embedded still reference.') from error
            require(type(embedded) is dict and line == STILL + capture.encode(embedded), 'Invalid embedded still reference.')
            line = stream.readline(64)
        supplied = document(sidecar) if sidecar is not None else None
        require(embedded is None or supplied is None or embedded == supplied,
                'Embedded and supplied references point to different captures.')
        reference = supplied if supplied is not None else embedded
        require(reference is not None, 'Still provenance is missing. Supply the original sidecar.')
        check_format(reference, REFERENCE_FORMAT)
        output = Output(view_path(evidence_root, reference.get('bundle'), True), reference.get('output'))
        require(line == f'{output.width} {output.height}\n'.encode() and stream.readline(5) == b'255\n',
                'Still extent or encoding differs from the recorded output.')
        length = len(output.display)
        rgb = stream.read(length + 1)
        require(reference == output.reference(reference['bundle']) and len(rgb) == length and
                reference['pixelSha256'] == output.pixel_digest(rgb),
                'Still pixels, output identity or capture identity do not match.')
    return {**output.information(), 'bundle': reference['bundle'], 'reference': 'sidecar' if supplied else 'embedded'}


def lookup(index_path, camera=None, exposure=None):
    index = document(index_path)
    check_format(index, INDEX_FORMAT)
    cameras, exposures, entries = index.get('cameras'), index.get('exposures'), index.get('entries')
    for axis, predicate in ((cameras, lambda v: type(v) is str and v),
                            (exposures, lambda v: is_number(v) and v > 0)):
        require(type(axis) is list and 1 <= len(axis) <= MAX_AXIS_VALUES and all(map(predicate, axis)) and
                len(set(axis)) == len(axis), 'Invalid or repeated index setting.')
    require(type(entries) is list and len(entries) <= len(cameras) * len(exposures), 'Invalid index entry count.')
    require((camera is None or camera in cameras) and (exposure is None or exposure in exposures),
            'Requested setting is outside the recorded index.')
    indexed = {}
    for entry in entries:
        require(type(entry) is dict and entry.get('camera') in cameras and entry.get('exposure') in exposures,
                'Index entry is outside the declared settings.')
        key = (entry['camera'], entry['exposure'])
        require(key not in indexed, 'Repeated camera and exposure in the index.')
        indexed[key] = entry
    result = []
    for current_camera in cameras if camera is None else (camera,):
        for current_exposure in exposures if exposure is None else (exposure,):
            entry = indexed.get((current_camera, current_exposure))
            if entry is None:
                result.append(dict(camera=current_camera, exposure=current_exposure, status='missing'))
                continue
            bundle = view_path(index_path.parent, entry.get('bundle'))
            if not (bundle / capture.BUNDLE_NAME).is_file():
                result.append(dict(camera=current_camera, exposure=current_exposure, status='missing', bundle=entry['bundle']))
                continue
            output = Output(bundle, entry.get('output'))
            require(entry == {**output.reference(entry['bundle']), 'camera': output.metadata['camera'],
                              'exposure': output.metadata['exposure']}, 'Index entry names a different captured output.')
            require(output.inputs['world'] == index.get('worldSha256') and
                    output.inputs['graphFamily'] == index.get('graphFamilySha256'),
                    'Index entry uses a different saved World or graph family.')
            result.append(dict(camera=current_camera, exposure=current_exposure, status='verified',
                               bundle=entry['bundle'], **output.information()))
    return result


def matched(left, right):
    for field in ('camera', 'extent', 'stage', 'colorTransform', 'encoding'):
        require(left.metadata[field] == right.metadata[field], f'Cannot subtract outputs with different {field}.')
    for field in ('world', 'cameraInput', 'graphFamily'):
        require(left.inputs[field] == right.inputs[field], f'Cannot subtract outputs with different {field} inputs.')


def sample_index(output, sample):
    require(len(sample) == 2 and all(type(v) is int for v in sample) and
            0 <= sample[0] < output.width and 0 <= sample[1] < output.height, 'Sample is outside the image extent.')
    return sample[1] * output.width + sample[0]


def signed_color(value, position, width, scale):
    if math.isnan(value):
        return (45, 45, 45) if (position // width + position % width) % 2 else (96, 96, 96)
    if value == 0:
        return (255, 255, 255)
    if abs(value) > scale:
        alternate = (position // width + position % width) % 2
        if value > 0:
            return (65, 24, 10) if alternate else (141, 39, 26)
        return (12, 35, 77) if alternate else (20, 65, 137)
    fraction = min(1, abs(value) / scale)
    endpoint = (186, 47, 32) if value > 0 else (25, 89, 183)
    return tuple(round(255 + (channel - 255) * max(fraction, 0.06)) for channel in endpoint)


def png(width, height, rgb):
    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))

    stride = width * 3
    data = b''.join(b'\0' + rgb[row:row + stride] for row in range(0, len(rgb), stride))
    header = struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0)
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', header) + chunk(b'IDAT', zlib.compress(data)) + chunk(b'IEND', b'')


def paired_recipes(left, right):
    recipes = [output.read_document(output.metadata['recipe'], 'recipe') for output in (left, right)]
    for recipe, output in zip(recipes, (left, right)):
        require(recipe.get('exposure') == output.metadata['exposure'] and recipe.get('camera') == output.metadata['camera'],
                'The recapture recipe is missing its recorded exposure or camera.')
    tolerance = recipes[0].get('tolerance')
    require(is_number(tolerance) and tolerance > 0 and tolerance == recipes[1].get('tolerance'),
            'The paired recipes must declare one positive review tolerance.')
    return recipes, tolerance


def compare(left, right, sample, scale=None, report=None):
    matched(left, right)
    if scale is None:
        _, tolerance = paired_recipes(left, right)
        scale = 4 * tolerance
    require(is_number(scale) and scale > 0, 'A positive shared scene-linear range is required.')
    index = sample_index(left, sample)
    delta = [after - before for before, after in zip(left.linear, right.linear)]
    finite = lambda value: value if math.isfinite(value) else None
    result = dict(left=left.information(), right=right.information(), scale=scale, sample=list(sample),
                  before=finite(left.linear[index]), after=finite(right.linear[index]), difference=finite(delta[index]),
                  counts=dict(positive=sum(value > 0 for value in delta), negative=sum(value < 0 for value in delta),
                              zero=sum(value == 0 for value in delta), masked=sum(math.isnan(value) for value in delta),
                              clipped=sum(abs(value) > scale for value in delta)))
    if report is not None:
        color = bytes(channel for offset, value in enumerate(delta)
                      for channel in signed_color(value, offset, left.width, scale))
        images = []
        for label, pixels in (('Before', left.display), ('After', right.display), ('After minus before', color)):
            source = base64.b64encode(png(left.width, left.height, pixels)).decode('ascii')
            images.append(f'<figure><img alt="{label}" src="data:image/png;base64,{source}"><figcaption>{label}</figcaption></figure>')
        with report.open('x', encoding='utf-8') as stream:
            stream.write('<!doctype html><meta charset="utf-8"><title>Captured output comparison</title>'
                         '<style>body{font:16px system-ui;margin:32px;background:#f7f7f7;color:#222}'
                         'section{display:flex;flex-wrap:wrap;gap:20px}figure{margin:0}img{width:256px;'
                         'border:1px solid #aaa;image-rendering:pixelated}pre{white-space:pre-wrap}</style>'
                         '<h1>Captured output comparison</h1>'
                         f'<p>Scene-linear scale −{scale:g} to +{scale:g}. Negative blue, positive red, exact zero white. '
                         'Striped colours mark clipped values. Grey checkerboard marks unavailable pixels.</p>'
                         f'<section>{"".join(images)}</section>'
                         f'<pre>{escape(json.dumps(result, indent=2, ensure_ascii=False))}</pre>')
    return result


def reproduce(left, right, sample):
    """Check a before-display exposure claim against the recorded intermediate, without a viewer."""
    matched(left, right)
    index = sample_index(left, sample)
    (first, second), tolerance = paired_recipes(left, right)
    intermediate = [output.read_linear(recipe.get('intermediate'), 'resource')[index]
                    for output, recipe in ((left, first), (right, second))]
    actual = [output.linear[index] for output in (left, right)]
    expected = [value * output.metadata['exposure'] for value, output in zip(intermediate, (left, right))]
    require(all(math.isfinite(value) for value in intermediate + actual), 'Deciding observation is unavailable.')
    require(abs(intermediate[0] - intermediate[1]) <= tolerance and
            all(abs(got - wanted) <= tolerance for got, wanted in zip(actual, expected)),
            'The recorded intermediate and output do not support the exposure explanation.')
    return dict(sample=list(sample), intermediate=intermediate, actual=actual, expected=expected, tolerance=tolerance)


def check_note(left, right, path):
    note = document(path)
    check_format(note, NOTE_FORMAT)
    require(note.get('captureIds') == [left.capture['id'], right.capture['id']],
            'Investigation note names a different capture generation.')
    for field in ('observation', 'explanation', 'alternative'):
        require(type(note.get(field)) is str and note[field], f'Missing investigation {field}.')
    sample = note.get('sample')
    require(type(sample) is list, 'Deciding observation is missing. The explanation remains unresolved.')
    return {'note': note, 'verifiedObservation': reproduce(left, right, sample)}
