#!/usr/bin/env python3
"""Generate C byte-array header from GCC-compiled Ring-3 ELF64 userland binaries."""
import os
import sys


def main():
    if len(sys.argv) < 3:
        print("usage: gen_user_bins.py <out.h> <name=path> ...", file=sys.stderr)
        sys.exit(1)
    out_path = sys.argv[1]
    entries = []
    for arg in sys.argv[2:]:
        name, path = arg.split("=", 1)
        with open(path, "rb") as f:
            data = f.read()
        entries.append((name, data))

    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "w", encoding="ascii") as out:
        out.write("#ifndef NCOS_USER_BINS_GEN_H\n#define NCOS_USER_BINS_GEN_H\n\n")
        out.write("#include <stddef.h>\n#include <stdint.h>\n\n")
        for name, data in entries:
            out.write(f"static const uint8_t g_user_bin_{name}[] = {{\n")
            for i in range(0, len(data), 16):
                chunk = ", ".join(f"0x{b:02X}U" for b in data[i : i + 16])
                out.write(f"    {chunk},\n")
            out.write("};\n")
            out.write(f"static const size_t g_user_bin_{name}_len = {len(data)}U;\n\n")
        out.write("#endif /* NCOS_USER_BINS_GEN_H */\n")


if __name__ == "__main__":
    main()
