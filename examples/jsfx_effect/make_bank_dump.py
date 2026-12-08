#!/usr/bin/env python3
"""Write a four-preset dump for the CELL JSFX bank example."""

import argparse
from pathlib import Path


def bank_dump(gains):
    return bytes((0xF0, 0x7D, 0x43, 0x4C, 1, *gains, sum(gains) & 0x7F, 0xF7))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--gains", type=int, nargs=4, default=(40, 72, 96, 112),
                        help="four gain numerators from 0 to 127, where 64 means unity")
    args = parser.parse_args()
    if any(not 0 <= gain <= 127 for gain in args.gains):
        parser.error("--gains entries must be between 0 and 127")
    args.output.write_bytes(bank_dump(args.gains))


if __name__ == "__main__":
    main()
