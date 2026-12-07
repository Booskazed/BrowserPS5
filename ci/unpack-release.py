#!/usr/bin/env python3
# Copyright (C) 2026 BrowserPS5 contributors
#
# This file is free software; you can redistribute it and/or modify it
# under the terms of the GNU General Public License as published by the
# Free Software Foundation; either version 3 of the License, or
# (at your option) any later version.
#
# CI: the pack a release's installer carries (poc/release-rn/install.c: one tar, packed with xz, after
# ".incbin"), out of BrowserPS5.elf, as a plain tar. The engine (libWebKitFull.so.SOVERSION, the WebProcess,
# the NetworkProcess) and the title come from there: they are built from WebKit, which takes a machine of its
# own; the browser itself (browser.elf) is built anew by ci/build-ui.sh and put back into the same pack.
#
#   unpack-release.py BrowserPS5.elf pack.tar

import hashlib
import lzma
import sys

XZ_MAGIC = b"\xfd7zXZ\x00"


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: unpack-release.py <BrowserPS5.elf> <pack.tar>")
    data = open(sys.argv[1], "rb").read()
    start = data.find(XZ_MAGIC)
    while start >= 0:
        decoder = lzma.LZMADecompressor(format=lzma.FORMAT_XZ)
        try:
            tar = decoder.decompress(data[start:])
        except lzma.LZMAError:
            start = data.find(XZ_MAGIC, start + 1)
            continue
        if decoder.eof and len(tar) > 1 << 20:
            open(sys.argv[2], "wb").write(tar)
            print("pack: %d bytes packed at offset %d, %d bytes of tar, sha256 %s"
                  % (len(data) - start - len(decoder.unused_data), start, len(tar),
                     hashlib.sha256(tar).hexdigest()))
            return
        start = data.find(XZ_MAGIC, start + 1)
    sys.exit("no xz pack in " + sys.argv[1])


main()
