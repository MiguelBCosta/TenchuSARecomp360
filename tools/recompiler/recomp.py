#!/usr/bin/env python3
"""CLI driver for statically recompiling Tenchu PS1 executables to portable C++17."""

import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from recompiler.cfg import discover_module, load_psx_exe
from recompiler.emitter_c import emit_module


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True, help="Path to PS-X EXE file")
    ap.add_argument("--name", required=True, help="Module name (e.g. slus, run, menu)")
    ap.add_argument("--out", required=True, help="Output directory for generated C++")
    ap.add_argument("--shard-size", type=int, default=150, help="Functions per .cpp shard")
    args = ap.parse_args()

    img = load_psx_exe(args.exe, args.name)
    funcs = discover_module(img)
    emit_module(img, funcs, args.out, shard_size=args.shard_size)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
