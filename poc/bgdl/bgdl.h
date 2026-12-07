/* Copyright (C) 2026 BrowserPS5 contributors. GPL-3.0-or-later.

   bgdl: the downloads that were running when the browser closed go on without it (main.c says how). What the
   browser and bgdl share. */
#pragma once

#define BGDL_PORT      9057  // bgdl's own, on 127.0.0.1: "held", "stop" (the browser takes its downloads back), "status"
#define BGDL_DATA_DIR  "/user/homebrew/browserps5-rn/data"  // the browser's DATA_DIR (RN)
#define BGDL_ASK_NAME  "bgdl-ask.txt"             // what the browser hands over (below)
#define BGDL_LOG_NAME  "bgdl-log.txt"             // what bgdl did (the one before: .1)
#define BGDL_OFF_NAME  "no-background-downloads"  // this file there: the browser hands nothing over
#define BGDL_ASK       BGDL_DATA_DIR "/" BGDL_ASK_NAME
#define BGDL_OFF       BGDL_DATA_DIR "/" BGDL_OFF_NAME
#define BGDL_PARTIAL   BGDL_DATA_DIR "/partial"   // the browser's PARTIAL_DIR
#define BGDL_NEAR      ".parcial"                 // the browser's PARTIAL_NEAR
#define BGDL_FRESH_S   120                        // an older request is not used
#define BGDL_STOP_MS   10000                      // the browser waits this long for "stopped"

// The request (BGDL_ASK), written whole under another name first, then renamed:
//   bgdl 1
//   pids <the browser's pid> <its launcher's pid>     (bgdl begins once both are gone: their files are its own then)
//   lang <the browser's language code>               (what bgdl says on the screen)
//   agent <the browser's user agent>
//   map <a download's map, in BGDL_PARTIAL>           (one line each, at most 4)
//   end
// bgdl answers "stopped <maps written>\n" to "stop\n" once every map says what its file has (with "bg 1": the
// browser goes on with them by itself), and leaves.
// To "held\n" (the browser opens) it answers "job <map>\t<its file>\n" for each download it is still running,
// then "end\n", and goes on with them: the browser leaves those alone. A bgdl that finds its port taken and a fresh
// request (the browser left again with downloads of its own, and the held ones in the request too) tells the one
// running "stop" first, then takes the port.
