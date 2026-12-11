#!/usr/bin/env python3
"""Finish a freshly packed V500 boot image before it enters the ROM."""

import argparse
from pathlib import Path


def postprocess_boot_image(image: Path) -> None:
    """Apply device-specific changes to this temporary image in place."""


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("staged", type=Path, help="temporary image consumed on success")
    parser.add_argument("output", type=Path, help="final product boot.img")
    parser.add_argument("partition_size", type=int, help="boot partition size in bytes")
    args = parser.parse_args()

    postprocess_boot_image(args.staged)
    size = args.staged.stat().st_size
    if not 0 < size <= args.partition_size:
        parser.exit(1, f"V500 boot image is {size} bytes; expected 1 to {args.partition_size}\n")

    args.staged.chmod(0o644)
    args.staged.replace(args.output)


if __name__ == "__main__":
    main()
