#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Write Module.symvers from a GKI ABI definition (android/abi_gki_*.xml).

The XML records the official CRC of every KMI symbol, so a module can be
built for a CONFIG_MODVERSIONS GKI kernel without building vmlinux. Any
symbol the module needs that is not on the KMI then fails modpost.
"""
import re
import sys

SYMBOL = re.compile(r"<elf-symbol name='([^']+)'[^>]*? crc='0x([0-9a-f]+)'")
# Namespaced exports the module uses; the XML does not record namespaces.
NAMESPACES = {"filp_open": "ANDROID_GKI_VFS_EXPORT_ONLY"}


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: gki_symvers.py ABI.xml Module.symvers")
    with open(sys.argv[1], encoding="utf-8") as f:
        symbols = dict(SYMBOL.findall(f.read()))
    if "module_layout" not in symbols:
        sys.exit("gki_symvers: no CRCs found in " + sys.argv[1])
    with open(sys.argv[2], "w", encoding="utf-8") as out:
        for name, crc in sorted(symbols.items()):
            out.write("0x%08x\t%s\tvmlinux\tEXPORT_SYMBOL\t%s\n"
                      % (int(crc, 16), name, NAMESPACES.get(name, "")))


if __name__ == "__main__":
    main()
