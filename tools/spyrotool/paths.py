"""Repo-root resolution: the nearest directory holding CMakeLists.txt + config/."""

from __future__ import annotations

from functools import lru_cache
from pathlib import Path


@lru_cache(maxsize=1)
def repo_root() -> Path:
    start = Path(__file__).resolve().parent
    for d in (start, *start.parents):
        if (d / "CMakeLists.txt").is_file() and (d / "config").is_dir():
            return d
    raise SystemExit("spyrotool: could not locate the repo root (CMakeLists.txt + config/)")
