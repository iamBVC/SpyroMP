"""spyrotool: the native build's code generators (run by CMake).

    python -m spyrotool got-table <module_w.h> --module NAME -o OUT.c [--syms FILE]...
    python -m spyrotool data-image -o OUT.c
"""

from __future__ import annotations

import argparse
from pathlib import Path

from spyrotool import data_image, native


def main() -> None:
    p = argparse.ArgumentParser(prog="spyrotool")
    sub = p.add_subparsers(dest="cmd", required=True)

    got = sub.add_parser("got-table", help="resolve a wasm2c module's GOT.mem imports")
    got.add_argument("header", type=Path, help="wasm2c module header (<name>_w.h)")
    got.add_argument("--module", required=True, help="wasm2c module name")
    got.add_argument("-o", "--output", type=Path, required=True, help="C file to write")
    got.add_argument("--syms", type=Path, action="append", default=[],
                     help="extra `name = 0xADDR;` symbol files (overlays)")

    img = sub.add_parser("data-image", help="main + overlay data bytes from the data asm")
    img.add_argument("-o", "--output", type=Path, required=True, help="C file to write")

    a = p.parse_args()
    if a.cmd == "got-table":
        native.got_table(a.header, a.module, a.output, a.syms)
    else:
        data_image.write_c(a.output)


if __name__ == "__main__":
    main()
