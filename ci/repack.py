#!/usr/bin/env python3
# Copyright (C) 2026 BrowserPS5 contributors
#
# This file is free software; you can redistribute it and/or modify it
# under the terms of the GNU General Public License as published by the
# Free Software Foundation; either version 3 of the License, or
# (at your option) any later version.
#
# CI: a release's pack (ci/unpack-release.py) with some of its files replaced, in the same order and with the
# same names, modes and times (install.c writes in the tar's order: param.json stays last). Each replacement
# must name a file the pack has.
#
#   repack.py <pack.tar in> <pack.tar out> <path in the pack>=<file> ...

import io
import sys
import tarfile


def main():
    if len(sys.argv) < 4:
        sys.exit("usage: repack.py <in.tar> <out.tar> <path>=<file> ...")
    wanted = {}
    for arg in sys.argv[3:]:
        path, _, file = arg.partition("=")
        wanted[path.lstrip("/")] = open(file, "rb").read()
    with tarfile.open(sys.argv[1], "r:") as src, \
            tarfile.open(sys.argv[2], "w:", format=tarfile.USTAR_FORMAT) as dst:
        for member in src.getmembers():
            data = src.extractfile(member).read() if member.isfile() else None
            if member.name in wanted:
                data = wanted.pop(member.name)
                member.size = len(data)
                print("replaced %s: %d bytes" % (member.name, len(data)))
            dst.addfile(member, io.BytesIO(data) if data is not None else None)
    if wanted:
        sys.exit("not in the pack: " + ", ".join(sorted(wanted)))


main()
