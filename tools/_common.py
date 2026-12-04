"""Shared helpers for the signature-pipeline tools (no third-party deps)."""

from __future__ import annotations

import hashlib
from pathlib import Path


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def platform_dir(kind: str) -> str:
    """Canonical platform directory consumed by PatternLoader's remote tier
    (see PatternLoader::GetSignaturePlatformDir) and by the collect step of
    signature-harvest.yml.
    """
    return {"pe": "windows-x64", "macho": "macos-universal", "elf": "linux-x64"}[kind]