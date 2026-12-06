"""Contract for the prebuilt SDKs Ludus publishes for promoted ``main`` commits.

When batch promotion advances ``main``, ``.github/workflows/sdk-publish.yml``
builds the variants named here for that exact commit and publishes them as
assets of release ``sdk-<commit>`` on the public Ludus repository, with a
manifest (``ludus-sdk-release.json``) that records the SHA-256 of every archive
and the exact compiler that built it. Generated project CI reads that manifest
for the commit in ``config/ludus-tools-revision.txt``. The publisher
(``scripts/python/sdk_release.py``) and the workflow generator
(``ci_setup``) share these names so the two cannot drift.

See docs/development/project-sdk-workflow.md#prebuilt-sdks-for-promoted-main-commits.
"""
from __future__ import annotations

import re
from typing import Optional

# The public repository whose releases carry the published SDKs.
PUBLISHING_REPOSITORY = "The-Ludus-Project/Ludus"
TAG_PREFIX = "sdk-"
MANIFEST_NAME = "ludus-sdk-release.json"
SCHEMA = "ludus.sdk-release/1"

# Platform -> (hosted runner, SDK target triple, preset family). Debug SDKs are not
# published: projects on a debug preset build the SDK from source.
PLATFORMS = {
    "linux-x64": ("ubuntu-24.04", "x86_64-linux-gnu", "linux"),
    "macos-arm64": ("macos-15", "arm64-apple-darwin", "macos"),
}
FLAVORS = ("Development", "Release")

# The same bound generated CI applies to an SDK archive named by repository variables.
MAX_ARCHIVE_BYTES = 4 * 1024 * 1024 * 1024
# An official LLVM release archive is about 1.2 GB; refuse anything far larger.
MAX_TOOLCHAIN_BYTES = 4 * 1024 * 1024 * 1024
MAX_MANIFEST_BYTES = 1024 * 1024

_COMMIT = re.compile(r"[0-9a-f]{40}")
# Official llvm-project release archives, the only compilers a manifest may name.
TOOLCHAIN_URL = re.compile(
    r"https://github\.com/llvm/llvm-project/releases/download/llvmorg-(\d+\.\d+\.\d+)/"
    r"(LLVM-\1-(?:Linux-X64|macOS-ARM64))\.tar\.zst")


def tag_for(commit: str) -> str:
    """Return the release tag that carries the SDKs of a full 40-character ``commit``."""
    if _COMMIT.fullmatch(commit) is None:
        raise ValueError(f"not a full commit: {commit!r}")
    return TAG_PREFIX + commit


def preset_for(platform: str, flavor: str) -> str:
    """Return the native preset that builds ``flavor`` for ``platform``, such as ``macos-clang-release``."""
    return f"{PLATFORMS[platform][2]}-clang-{flavor.lower()}"


def archive_name(platform: str, flavor: str) -> str:
    """Return the release asset name of one published SDK archive."""
    if platform not in PLATFORMS or flavor not in FLAVORS:
        raise ValueError(f"no published SDK for {platform} {flavor}")
    return f"ludus-sdk-{platform}-{flavor.lower()}.tar.gz"


def download_url(commit: str, name: str) -> str:
    """Return the public download URL of release asset ``name`` for ``commit``."""
    return f"https://github.com/{PUBLISHING_REPOSITORY}/releases/download/{tag_for(commit)}/{name}"


def toolchain_root(url: str) -> Optional[str]:
    """Return the top-level directory of an official LLVM archive URL, or ``None`` for any other URL."""
    match = TOOLCHAIN_URL.fullmatch(url)
    return None if match is None else match.group(2)
