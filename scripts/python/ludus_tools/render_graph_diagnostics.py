"""Bounded validation batches; callers stop between dependent validation phases."""
from contextlib import contextmanager
import hashlib
import json
import re

from .errors import ToolingError

_WHITESPACE = re.compile(r'[ \t\r\n]*')

MAX_DIAGNOSTICS = 32
MAX_DETAIL_CHARACTERS = 512
MAX_MESSAGE_BYTES = 4096
TRUNCATION_SUFFIX = b'... (truncated)'


def make_error(code, where, message, *, port=None, direction=None, field=None,
               expected=None, actual=None, repair=None, sites=(), group=None):
    diagnostic = f'{where}: {message}'.encode('utf-8', errors='backslashreplace')
    if len(diagnostic) > MAX_MESSAGE_BYTES:
        diagnostic = diagnostic[:MAX_MESSAGE_BYTES - len(TRUNCATION_SUFFIX)].decode('utf-8', errors='ignore').encode() + TRUNCATION_SUFFIX
    error = ToolingError('RenderGraph' + code, diagnostic.decode('utf-8'))
    error.sites = sites
    error.group = group
    error.where = where
    error.target = {key: value for key, value in
                    (('port', port), ('direction', direction), ('field', field)) if value is not None}
    error.details = {key: str(value)[:MAX_DETAIL_CHARACTERS] for key, value in
                     (('expected', expected), ('actual', actual), ('repair', repair)) if value is not None}
    return error


class DiagnosticBatch:
    """Collect independent failures in authored order without continuing unsafe work.

    The first error retains the stable legacy code/message. Structured diagnostics
    include it once; consumers can replace their legacy summary row with that list.
    One slot is reserved for an explicit limit notice when errors are omitted.
    """
    def __init__(self):
        self.errors = []
        self.is_truncated = False

    def add(self, error):
        for issue in getattr(error, 'issues', [error]):
            if len(self.errors) < MAX_DIAGNOSTICS - 1:
                self.errors.append(issue)
            else:
                self.is_truncated = True

    @contextmanager
    def capture(self):
        try:
            yield
        except ToolingError as error:
            self.add(error)

    def raise_if_any(self):
        if not self.errors:
            return
        if self.is_truncated:
            notice = make_error('DiagnosticLimit', self.errors[0].where,
                f'Further errors omitted after {MAX_DIAGNOSTICS - 1} diagnostics. Repair these issues and validate again.')
            notice.severity = 'note'
            self.errors.append(notice)
        first = self.errors[0]
        first.issues = self.errors.copy()
        raise first


class SourceLocations:
    """Locate requested JSON values in the immutable, strictly decoded UTF-8 input.

    Walk only the requested branches. The standard JSON decoder skips siblings and
    decodes escaped keys, so repeated spellings in strings or other records cannot
    supply an offset. Paths are retained even when a value cannot be located.
    """
    def __init__(self, data):
        self.text = data.decode('utf-8')
        self.digest = hashlib.sha256(data).hexdigest()
        self.decoder = json.JSONDecoder()
        self.range_cache = {}

    def _value(self, path):
        text = self.text
        start = _WHITESPACE.match(text).end()
        for part in path:
            delimiter = text[start]
            if delimiter not in '[{':
                return None
            index = 0
            start = _WHITESPACE.match(text, start + 1).end()
            while text[start] not in ']}':
                key = index
                if delimiter == '{':
                    key, end = self.decoder.raw_decode(text, start)
                    colon = _WHITESPACE.match(text, end).end()
                    start = _WHITESPACE.match(text, colon + 1).end()
                if key == part:
                    break
                _, end = self.decoder.raw_decode(text, start)
                comma = _WHITESPACE.match(text, end).end()
                if text[comma] != ',':
                    return None
                start = _WHITESPACE.match(text, comma + 1).end()
                index += 1
            else:
                return None
        _, end = self.decoder.raw_decode(text, start)
        prefix = text[:start]
        token = text[start:end]
        # CodeEditor accepts one-based Unicode scalar columns. Lossless slicing uses bytes.
        line_prefix = re.split(r'\r\n|\r|\n', prefix)
        return {'byteOffset': len(prefix.encode()), 'byteLength': len(token.encode()),
                'line': len(line_prefix), 'column': len(line_prefix[-1]) + 1}

    def site(self, source, path, label):
        if path not in self.range_cache:
            self.range_cache[path] = self._value(path)
        pointer = '/' + '/'.join(str(part).replace('~', '~0').replace('/', '~1') for part in path)
        return {'source': source, 'path': pointer, 'label': label, 'sha256': self.digest,
                **(self.range_cache[path] or {})}
