#!/usr/bin/env python3
"""Turn a font file into a C header that holds it as a string literal.

Usage: embed_font_header.py <font file> <header file> <SYMBOL> [comment]

The header defines `const char SYMBOL[]` and `const size_t SYMBOL_LEN`, the same shape as
third_party/source_code_pro_regular_ttf.h. Every byte that is not a letter, a digit or a plain
punctuation mark is written as a three-digit octal escape, so a following digit never extends it.
Lines are continued with a backslash at the end of the line.
"""
import sys

BACKSLASH = chr(92)
SAFE = set(b"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 !#%&'()*+,-./:;<=>[]^_{|}~")


def main(argv):
    if len(argv) < 4:
        print(__doc__)
        return 2
    font_path, header_path, symbol = argv[1], argv[2], argv[3]
    comment = argv[4] if len(argv) > 4 else font_path.replace(BACKSLASH, "/").rsplit("/", 1)[-1]
    with open(font_path, "rb") as handle:
        data = handle.read()

    continuation = BACKSLASH + "\n"
    out = ["#include <stdlib.h>\n\n// " + comment + "\nconst char " + symbol + "[] =\n    \"" + continuation]
    line = []
    width = 0
    for byte in data:
        piece = chr(byte) if byte in SAFE else BACKSLASH + ("%03o" % byte)
        if width + len(piece) > 100:
            out.append("".join(line) + continuation)
            line = []
            width = 0
        line.append(piece)
        width += len(piece)
    out.append("".join(line) + "\";\n")
    out.append("const size_t " + symbol + "_LEN = sizeof(" + symbol + ") - 1;\n")
    with open(header_path, "w", newline="\n") as handle:
        handle.write("".join(out))
    print("wrote %s (%d bytes of font data)" % (header_path, len(data)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
