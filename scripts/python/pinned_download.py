"""Download a pinned archive, retrying each source and keeping only bytes that match its SHA-256.

Shared by the scripts that acquire pinned build tools (scripts/shader-probe,
scripts/bootstrap-spirv-cross), so a transient server error such as a 403 from
an Ubuntu mirror or a 502 from GitHub's archive service gets another attempt.
"""
from __future__ import annotations

import hashlib
from pathlib import Path
import shutil
import time
import urllib.request

# The Ubuntu archive publishes each package at the same pool path on every mirror.
# security.ubuntu.com intermittently answers hosted CI runners with 403, so pinned
# packages fall back to other official mirrors; the SHA-256 pin decides acceptance.
UBUNTU_POOL = "/ubuntu/pool/"
UBUNTU_POOL_MIRRORS = (
    "http://azure.archive.ubuntu.com",
    "https://mirrors.edge.kernel.org",
    "http://archive.ubuntu.com",
)
LAUNCHPAD_FILES = "https://launchpad.net/ubuntu/+archive/primary/+files/"
DOWNLOAD_ATTEMPTS = 2
RETRY_DELAY_SECONDS = 5
DOWNLOAD_TIMEOUT_SECONDS = 120


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def download_sources(pin: dict) -> list[str]:
    """Return the pinned URL, preceded by a release API asset and followed by package mirrors."""
    url = pin["url"]
    sources = [pin["release_asset_api"]] if "release_asset_api" in pin else []
    sources.append(url)
    if UBUNTU_POOL in url:
        path = url[url.index(UBUNTU_POOL):]
        sources += [mirror + path for mirror in UBUNTU_POOL_MIRRORS if not url.startswith(mirror + UBUNTU_POOL)]
        sources.append(LAUNCHPAD_FILES + url.rsplit("/", 1)[1])
    return sources


def fetch(name: str, pin: dict, archive: Path, *, sleep=time.sleep) -> None:
    """Download a pinned archive unless the verified copy is already present.

    pin holds "url" and "sha256", and optionally "release_asset_api". Each source
    is tried twice; a source that fails or serves different bytes yields to the
    next. Only a copy matching the pinned SHA-256 is kept. Raises RuntimeError
    naming every failed source.
    """
    if archive.exists() and digest(archive) == pin["sha256"]:
        return
    temporary = archive.with_suffix(".download")
    failures = []
    try:
        for url in download_sources(pin):
            for attempt in range(DOWNLOAD_ATTEMPTS):
                if attempt > 0:
                    sleep(RETRY_DELAY_SECONDS)
                request = urllib.request.Request(url, headers={"Accept": "application/octet-stream"})
                try:
                    with urllib.request.urlopen(request, timeout=DOWNLOAD_TIMEOUT_SECONDS) as response, \
                            temporary.open("wb") as output:
                        shutil.copyfileobj(response, output)
                except OSError as error:
                    failures.append(f"{url}: {error}")
                    print(f"Download {name} from {url} failed: {error}.", flush=True)
                    continue
                if digest(temporary) != pin["sha256"]:
                    failures.append(f"{url}: integrity failure")
                    print(f"Download {name} from {url} does not match the pinned SHA-256.", flush=True)
                    break
                temporary.replace(archive)
                return
        raise RuntimeError(f"Download {name} failed from every source:\n  " + "\n  ".join(failures))
    finally:
        temporary.unlink(missing_ok=True)
