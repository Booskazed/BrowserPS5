#!/usr/bin/env bash
# Copyright (C) 2026 BrowserPS5 contributors
#
# This file is free software; you can redistribute it and/or modify it
# under the terms of the GNU General Public License as published by the
# Free Software Foundation; either version 3 of the License, or
# (at your option) any later version.
#
# CI: WebKit's public C API headers at the revision the engine was built from (poc/webkit/build-webkit.sh,
# WEBKIT_REV), laid out as a WebKit build directory has them (WebKit/Headers/WebKit, JavaScriptCore/Headers/
# JavaScriptCore: CMake copies them there, flattened), with the one declaration build-webkit.sh adds to them.
# Only those folders of WebKit are fetched (a sparse, blob-less clone of one commit).
#
#   webkit-headers.sh <build dir>
set -euo pipefail

OUT=${1:?usage: webkit-headers.sh <build dir>}
REV=$(sed -n 's/^WEBKIT_REV=\${WEBKIT_REV:-\([0-9a-f]*\)}$/\1/p' "$(dirname "$0")/../poc/webkit/build-webkit.sh")
[[ ${#REV} == 40 ]] || { echo "no WEBKIT_REV in build-webkit.sh" >&2; exit 1; }
SRC=${WEBKIT_HEADERS_SRC:-$RUNNER_TEMP/webkit-src}

if [[ ! -d $SRC/.git ]]; then
    git init -q "$SRC"
    git -C "$SRC" remote add origin https://github.com/WebKit/WebKit.git
    git -C "$SRC" sparse-checkout set --no-cone \
        '/Source/WebKit/UIProcess/API/C/*' '/Source/WebKit/Shared/API/c/*' '/Source/JavaScriptCore/API/*'
    git -C "$SRC" fetch -q --depth 1 --filter=blob:none origin "$REV"
    git -C "$SRC" checkout -q FETCH_HEAD
fi
[[ $(git -C "$SRC" rev-parse HEAD) == "$REV" ]] || { echo "WebKit is not at $REV" >&2; exit 1; }

mkdir -p "$OUT/WebKit/Headers/WebKit" "$OUT/JavaScriptCore/Headers/JavaScriptCore"
# The port's own headers (playstation/) after the shared ones, so that they win a name both have.
for dir in Source/WebKit/Shared/API/c Source/WebKit/UIProcess/API/C \
           Source/WebKit/Shared/API/c/playstation Source/WebKit/UIProcess/API/C/playstation; do
    [[ -d $SRC/$dir ]] || continue
    find "$SRC/$dir" -maxdepth 1 -name '*.h' -exec cp {} "$OUT/WebKit/Headers/WebKit/" \;
done
find "$SRC/Source/JavaScriptCore/API" -maxdepth 1 -name '*.h' -exec cp {} "$OUT/JavaScriptCore/Headers/JavaScriptCore/" \;

# build-webkit.sh: WKPageGetWebPageIDForBrowserPS5 (poc/webkit/gpu), exported by the engine's library.
H=$OUT/WebKit/Headers/WebKit/WKPagePrivatePlayStation.h
sed -i 's|^WK_EXPORT void WKPagePaint(.*);$|&\n\n// BrowserPS5: poc/webkit/gpu/bps5_layer.h\nWK_EXPORT uint64_t WKPageGetWebPageIDForBrowserPS5(WKPageRef);|' "$H"
grep -q WKPageGetWebPageIDForBrowserPS5 "$H" || { echo "WKPagePrivatePlayStation.h: the declaration was not added" >&2; exit 1; }
echo "WebKit headers at $REV: $(ls "$OUT/WebKit/Headers/WebKit" | wc -l) of WebKit, $(ls "$OUT/JavaScriptCore/Headers/JavaScriptCore" | wc -l) of JavaScriptCore"
