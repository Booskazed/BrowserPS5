#!/usr/bin/env python3
# Copyright (C) 2026 BrowserPS5 contributors
#
# This file is free software; you can redistribute it and/or modify it
# under the terms of the GNU General Public License as published by the
# Free Software Foundation; either version 3 of the License, or
# (at your option) any later version.
#
# CI: extract.c (poc/browser/extract_test, built for the PC with its libarchive) against archives made here with
# the usual tools: tar (gz, xz, zst), 7z in one piece and in volumes (.7z.001), a zip cut in pieces (.zip.001), a
# zip in volumes (zip -s: .z01 ... .zip), RAR 5 (.part1.rar) and RAR 4 (.rar, .r00) in volumes when "rar" makes
# them. Every tree has a name with "é", "ü" and "名" in it.
# Each must come out byte for byte; a set with a volume missing, a drive too small and names that would leave
# the folder must not.
#
#   extract-test.py <extract_test>

import io
import os
import random
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile

failures = 0


def check(fine, what):
    global failures
    print(("PASS " if fine else "FAIL ") + what, flush=True)
    if not fine:
        failures += 1


def make_tree(src):
    rnd = random.Random(7)
    files = {
        "big.bin": rnd.randbytes(9 << 20),
        "text.txt": b"".join(b"line %d of a text that compresses well\n" % i for i in range(160000)),
        "empty": b"",
        "sub/dir/deep.bin": rnd.randbytes(1 << 20),
        "é ü 名.txt": "UTF-8 名\n".encode(),
    }
    for name, data in files.items():
        path = os.path.join(src, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(data)
    os.makedirs(os.path.join(src, "emptydir"), exist_ok=True)
    return files


def run(tool, *args):
    r = subprocess.run([tool, *args], capture_output=True)
    if r.returncode:
        print(r.stdout.decode(errors="replace")[-2000:], r.stderr.decode(errors="replace")[-2000:])
    return r.returncode == 0


def extract(archive, dest, free=None):
    os.makedirs(dest)
    args = [TOOL, archive, dest] + ([str(free)] if free is not None else [])
    out = subprocess.run(args, capture_output=True, text=True)
    line = out.stdout.strip().splitlines()[-1] if out.stdout.strip() else ""
    if out.returncode:
        print(out.stdout, out.stderr)
        return None, line
    head, _, entry = line.partition("|")
    return [int(x) for x in head.split()], entry.strip()


def same_tree(files, dest):
    for name, data in files.items():
        path = os.path.join(dest, name)
        if not os.path.isfile(path):
            there = sorted(os.path.relpath(os.path.join(d, f), dest) for d, _, fs in os.walk(dest) for f in fs)
            return "missing %r, there: %r" % (name, there)
        with open(path, "rb") as f:
            if f.read() != data:
                return "different " + name
    return None


def case(what, files, archive, work):
    dest = os.path.join(work, "out-" + what.replace(" ", "-").replace("/", "-"))
    numbers, entry = extract(archive, dest)
    if numbers is None:
        check(False, "%s: extract_test ran (%s)" % (what, entry))
        return
    err, n_files = numbers[0], numbers[1]
    check(err == 0, "%s: extracted (err %d, %s)" % (what, err, entry))
    wrong = same_tree(files, dest)
    check(wrong is None and n_files == len(files), "%s: every file byte for byte (%s, %d files)" % (what, wrong or "all", n_files))


def main():
    global TOOL
    TOOL = os.path.abspath(sys.argv[1])
    work = tempfile.mkdtemp(prefix="extract-")
    src = os.path.join(work, "src")
    files = make_tree(src)
    entries = sorted(os.listdir(src))
    have = {t: shutil.which(t) for t in ("7z", "zip", "rar", "zstd")}
    print("tools: " + ", ".join("%s %s" % (t, "yes" if p else "NO") for t, p in have.items()))

    # tar, three ways
    for mode, ext in (("w:gz", "tar.gz"), ("w:xz", "tar.xz")):
        path = os.path.join(work, "a." + ext)
        with tarfile.open(path, mode) as t:
            for e in entries:
                t.add(os.path.join(src, e), arcname=e)
        case(ext, files, path, work)
    if have["zstd"]:
        path = os.path.join(work, "a.tar.zst")
        if run("tar", "--zstd", "-cf", path, "-C", src, *entries):
            case("tar.zst", files, path, work)

    if have["7z"]:
        old = os.getcwd()
        os.chdir(src)
        one = os.path.join(work, "one.7z")
        run("7z", "a", "-bd", "-mx=1", one, *entries)
        case("7z", files, one, work)
        os.makedirs(os.path.join(work, "v7"))
        run("7z", "a", "-bd", "-mx=1", "-v3m", os.path.join(work, "v7", "set.7z"), *entries)
        volumes = sorted(os.listdir(os.path.join(work, "v7")))
        check(len(volumes) >= 3 and volumes[0] == "set.7z.001", "7z in volumes made (%s)" % volumes[:4])
        case("7z.001", files, os.path.join(work, "v7", "set.7z.001"), work)
        os.chdir(old)
        # a volume missing: told, nothing written
        os.makedirs(os.path.join(work, "gap"))
        for v in volumes:
            if v != "set.7z.002":
                shutil.copy(os.path.join(work, "v7", v), os.path.join(work, "gap", v))
        numbers, entry = extract(os.path.join(work, "gap", "set.7z.001"), os.path.join(work, "out-gap"))
        check(numbers is not None and numbers[0] == -7 and entry == "set.7z.002", "a volume missing: UNZIP_ERR_VOLUME, its name (%s)" % entry)
        check(not os.listdir(os.path.join(work, "out-gap")), "a volume missing: nothing written")
        # too little room
        numbers, entry = extract(one, os.path.join(work, "out-room"), free=1 << 20)
        check(numbers is not None and numbers[0] == -3, "no room: UNZIP_ERR_SPACE (%s)" % (numbers,))
    else:
        print("SKIPPED: 7z")

    # a zip cut in pieces as files are on the web (name.zip.001, .002...: the bytes of one zip, in order)
    one_zip = os.path.join(work, "whole.zip")
    with zipfile.ZipFile(one_zip, "w", zipfile.ZIP_DEFLATED, compresslevel=1) as z:
        for d, _, fs in os.walk(src):
            for f in fs:
                full = os.path.join(d, f)
                z.write(full, os.path.relpath(full, src))
    os.makedirs(os.path.join(work, "vz"))
    with open(one_zip, "rb") as f:
        for i, piece in enumerate(iter(lambda: f.read(3 << 20), b""), 1):
            with open(os.path.join(work, "vz", "set.zip.%03d" % i), "wb") as out:
                out.write(piece)
    check(len(os.listdir(os.path.join(work, "vz"))) >= 3, "zip in pieces made")
    case("zip.001", files, os.path.join(work, "vz", "set.zip.001"), work)

    if have["zip"]:
        os.makedirs(os.path.join(work, "zs"))
        old = os.getcwd()
        os.chdir(src)
        run("zip", "-q", "-r", "-1", "-s", "3m", os.path.join(work, "zs", "span.zip"), *entries)
        os.chdir(old)
        made = sorted(os.listdir(os.path.join(work, "zs")))
        check("span.z01" in made and "span.zip" in made, "zip in volumes made (%s)" % made)
        case("zip -s (.z01)", files, os.path.join(work, "zs", "span.zip"), work)
    else:
        print("SKIPPED: zip")

    if have["rar"]:
        old = os.getcwd()
        os.chdir(src)
        os.makedirs(os.path.join(work, "r5"))
        run("rar", "a", "-idq", "-m1", "-v3m", "-r", os.path.join(work, "r5", "game.rar"), *entries)
        os.makedirs(os.path.join(work, "r4"))
        run("rar", "a", "-idq", "-ma4", "-vn", "-m1", "-v3m", "-r", os.path.join(work, "r4", "old.rar"), *entries)
        os.chdir(old)
        made = sorted(os.listdir(os.path.join(work, "r5")))
        check("game.part1.rar" in made, "RAR 5 in volumes made (%s)" % made[:3])
        case("rar5 part1", files, os.path.join(work, "r5", "game.part1.rar"), work)
        made = sorted(os.listdir(os.path.join(work, "r4")))
        if "old.rar" in made and "old.r00" in made:
            case("rar4 .r00", files, os.path.join(work, "r4", "old.rar"), work)
        else:  # RAR 7 makes no RAR 4 any more (-ma4)
            print("SKIPPED: RAR 4 (this rar makes none: %s)" % made[:3])
    else:
        print("SKIPPED: rar (not installed)")

    # names that would leave the folder, a link: skipped, nothing outside
    evil = os.path.join(work, "evil.tar")
    with tarfile.open(evil, "w") as t:
        for name in ("../evil.txt", "/abs.txt", "fine.txt"):
            info = tarfile.TarInfo(name)
            info.size = 3
            t.addfile(info, io.BytesIO(b"bad" if name != "fine.txt" else b"yes"))
        link = tarfile.TarInfo("link")
        link.type = tarfile.SYMTYPE
        link.linkname = "/etc/passwd"
        t.addfile(link)
    numbers, entry = extract(evil, os.path.join(work, "jail", "out"))
    check(numbers is not None and numbers[0] == 0 and numbers[1] == 1 and numbers[3] == 3,
          "names that leave, a link: skipped (%s)" % (numbers,))
    check(not os.path.exists(os.path.join(work, "jail", "evil.txt")) and not os.path.lexists(os.path.join(work, "jail", "out", "link")),
          "nothing outside its folder, no link")
    check(open(os.path.join(work, "jail", "out", "fine.txt"), "rb").read() == b"yes", "the fine one is there")

    shutil.rmtree(work, ignore_errors=True)
    print("extract-test: %s" % ("all passed" if not failures else "%d FAILED" % failures))
    sys.exit(1 if failures else 0)


main()
