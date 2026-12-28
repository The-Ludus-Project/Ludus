"""Compiled shader stages shared by every render graph build that names one directory.

Each graph output tree already keeps its compiled stages, keyed by everything that decides them:
the program and its generated wrapper, every captured source, the target, and the hash of each
tool and helper. This store holds the same entries for all trees, so graphs that link the same
stage compile it once and a CI job can start from an earlier job's stages.

A build shares stages only when it names a directory (build_package's shared_stages, which the
engine's CMake option LUDUS_SHADER_STAGE_CACHE passes). The store never decides a build: a missing,
damaged or unwritable entry compiles normally.

Thanks to the Bazel authors, "Remote caching": an action's result is addressed by a digest of its
inputs, command and environment, and a cache failure falls back to local execution.
https://bazel.build/remote/caching
"""
import argparse
import os
from pathlib import Path
import shutil
import sys
import tempfile

# luslc's output is a captured source of the stage, so its text is already in the identity. The
# binary's own hash says nothing more, and it changes with every commit (it embeds the revision).
PROVENANCE_TOOLS = frozenset({'tool/luslc'})
ENTRY_FILE = 'cache.json'
TEMPORARY_PREFIX = '.stage-'
BYTES_PER_MEGABYTE = 1_000_000
# What a CI job keeps in its saved store, one per operating system.
DEFAULT_MEGABYTES = 400


def shared_identity(key_data):
    """Return the stage identity without tools that only produced its captured sources."""
    return {**key_data, 'tools': {name: value for name, value in key_data['tools'].items()
                                  if name not in PROVENANCE_TOOLS}}


class SharedStages:
    """One directory of stage entries. `build` is the render_graph_build module, which owns the entry format."""

    def __init__(self, directory, build):
        self.directory = Path(directory).resolve()
        self.build = build
        self.hits = 0

    def entry(self, key_data):
        shared = shared_identity(key_data)
        return self.directory / self.build.identity(shared), shared

    def load(self, key_data, destination):
        """Copy a verified entry to `destination` under the caller's own identity; return its result or None."""
        source, shared = self.entry(key_data)
        if self.build.checked_cache(source, shared) is None:
            return None
        try:
            with tempfile.TemporaryDirectory(prefix='.rg1-', dir=destination.parent) as temporary:
                copy = Path(temporary) / 'entry'
                shutil.copytree(source, copy)
                meta = self.build.document(self.build.read(copy / ENTRY_FILE), 'shared stage')
                (copy / ENTRY_FILE).write_bytes(self.build.encoded({**meta, 'identity': key_data}))
                # The copy is checked, not only its source: another build may have replaced the entry between.
                result = self.build.checked_cache(copy, key_data)
                if result is None:
                    return None
                if destination.exists():
                    shutil.rmtree(destination)
                os.replace(copy, destination)
        except (OSError, self.build.ToolingError):
            return None
        try:
            os.utime(source)
        except OSError:
            pass  # Only the pruning order is lost.
        self.hits += 1
        return result

    def store(self, artifacts, key_data):
        """Publish a finished local entry; return its shared path, or None when it was not written."""
        destination, shared = self.entry(key_data)
        if self.build.checked_cache(destination, shared) is not None:
            return None
        try:
            self.directory.mkdir(parents=True, exist_ok=True)
            with tempfile.TemporaryDirectory(prefix=TEMPORARY_PREFIX, dir=self.directory) as temporary:
                copy = Path(temporary) / 'entry'
                shutil.copytree(artifacts, copy)
                meta = self.build.document(self.build.read(copy / ENTRY_FILE), 'stage')
                (copy / ENTRY_FILE).write_bytes(self.build.encoded({**meta, 'identity': shared}))
                if destination.exists():
                    shutil.rmtree(destination)
                # Another build may publish the same stage first; replacing a non-empty directory then fails.
                os.replace(copy, destination)
        except (OSError, self.build.ToolingError):
            return None
        return destination


def entry_bytes(entry):
    return sum(path.stat().st_size for path in entry.iterdir() if path.is_file())


def prune(directory, max_bytes):
    """Remove the least recently used entries above max_bytes and unfinished copies. Run it between builds.

    Returns the number of entries and bytes kept, and the number of entries removed.
    """
    directory = Path(directory)
    if not directory.is_dir():
        return 0, 0, 0
    entries = []
    for path in directory.iterdir():
        if path.name.startswith(TEMPORARY_PREFIX):
            shutil.rmtree(path, ignore_errors=True)
        elif (path / ENTRY_FILE).is_file():
            entries.append((path.stat().st_mtime_ns, path.name, path))
    kept_count = kept_bytes = removed = 0
    for _, _, path in sorted(entries, reverse=True):
        size = entry_bytes(path)
        if removed or kept_bytes + size > max_bytes:
            shutil.rmtree(path, ignore_errors=True)
            removed += 1
            continue
        kept_count += 1
        kept_bytes += size
    return kept_count, kept_bytes, removed


def main(arguments=None):
    parser = argparse.ArgumentParser(description='Bound a shared shader stage cache.')
    parser.add_argument('directory')
    parser.add_argument('--max-megabytes', type=int, default=DEFAULT_MEGABYTES)
    options = parser.parse_args(arguments)
    if options.max_megabytes < 1:
        parser.error('--max-megabytes must be positive')
    count, size, removed = prune(options.directory, options.max_megabytes * BYTES_PER_MEGABYTE)
    print(f'Shared shader stages: {count} entries, {size / BYTES_PER_MEGABYTE:.0f} MB kept; {removed} removed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
