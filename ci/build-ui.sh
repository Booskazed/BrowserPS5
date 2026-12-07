#!/usr/bin/env bash
# Copyright (C) 2026 BrowserPS5 contributors
#
# This file is free software; you can redistribute it and/or modify it
# under the terms of the GNU General Public License as published by the
# Free Software Foundation; either version 3 of the License, or
# (at your option) any later version.
#
# CI: the browser itself (browser.elf: WebKit's UIProcess, main.cpp and its parts), built the way
# poc/browser-rn/build-rn.sh and menus-full-rn.sh build RN's "full" one, against the engine of a release
# (ci/unpack-release.py) and WebKit's headers at its revision (ci/webkit-headers.sh). The same steps as
# build-rn.sh, in a copy of poc/browser, with the whole of make's output in the log.
#
#   build-ui.sh <WebKit build dir: lib/ and the headers> <out dir>
set -euo pipefail

WB=$(cd "${1:?usage: build-ui.sh <webkit build dir> <out dir>}" && pwd)
OUT=$(mkdir -p "${2:?}" && cd "$2" && pwd)
HERE=$(cd "$(dirname "$0")" && pwd)
POC=$(cd "$HERE/../poc" && pwd)
RNP=$POC/browser-rn
R=${RN_WORK:-$RUNNER_TEMP/rn}
ID=PPSA97024
export PS5_PAYLOAD_SDK=${PS5_PAYLOAD_SDK:-/opt/ps5-payload-sdk}

[[ -f $WB/lib/libWebKit.so.SOVERSION ]] || { echo "no engine library in $WB/lib" >&2; exit 1; }
rm -rf "$R"; mkdir -p "$R"
for d in bigapp_gl common gl_zink hello_page launcher play_after torrent update_after webkit bgdl; do
    [[ -d $POC/$d ]] && ln -sfn "$POC/$d" "$R/$d"
done
# build-rn.sh: the sources only, RN's pages over the browser's, its theme and texts at the end of the browser's.
rsync -a --delete --exclude '*.o' --exclude '*.elf' --exclude '*.tar' --exclude '*.built.html' \
      --exclude 'title/art' --exclude '*_test' "$POC/browser/" "$R/browser/"
cp -r "$RNP/pages/." "$R/browser/"
cat "$RNP/pages/theme-rn.css" >> "$R/browser/theme.css"
cat "$RNP/pages/lang-rn.js" >> "$R/browser/lang.js"
[[ -f $RNP/pages/lang-more.js ]] && cat "$RNP/pages/lang-more.js" >> "$R/browser/lang.js"
python3 "$RNP/pages/start-rn.py" "$R/browser/start.html" "$RNP/pages/start-rn.css" "$RNP/pages/start-rn.js" "$RNP/pages/patches-index.js"
grep -q "<b>BrowserPS5 <i>NK</i></b>" "$R/browser/settings.html" || { echo "settings.html: the name to change is not there" >&2; exit 1; }
sed -i "s|<b>BrowserPS5 <i>NK</i></b>|<b>BrowserPS5 <i>RN</i></b>|" "$R/browser/settings.html"
python3 "$RNP/pages/name-rn.py" "$R/browser"
cd "$R/browser"
echo "$ID" > .rn-title-id
# The cursors the release has (cursors_win.h, in the tree): make would make them again from the build machine's
# Windows folder, and with none here it would put overlay.c's own in their place. cur2c first, then the header
# newer than it.
make cur2c HOSTCC=gcc >/dev/null
touch cursors_win.h
make -j"$(nproc)" APP_RN=1 SW_ON=1 RN_TITLE_ID=$ID ENGINE_PLUS=1 ENGINE_DIR=full WEBKIT_BUILD="$WB" browser_gpu.elf
cp browser_gpu.elf "$OUT/browser.elf"
strings -a "$OUT/browser.elf" | grep -m1 'libWebKit.*SOVERSION' || { echo "browser.elf does not name the engine's library" >&2; exit 1; }
echo "browser.elf: $(stat -c %s "$OUT/browser.elf") bytes, sha256 $(sha256sum "$OUT/browser.elf" | cut -d' ' -f1)"
