"""Entry point:  python -P -m paradox_re <command> [options]   (see paradox_re/cli.py)"""
from __future__ import annotations

from .cli import FEATURE_MODULES, build_parser, main  # noqa: F401  (re-exported for scripts and tests)
from .util import run_main

if __name__ == "__main__":
    run_main(main)
