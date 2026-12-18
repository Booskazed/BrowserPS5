/* Copyright (C) 2026 BrowserPS5 contributors. GPL-3.0-or-later.

   bgdl's maps: the browser's map of a download in parts (main.cpp, multi_map_text() and multi_map_load()), read
   and written again here, and the parts it is cut into. No I/O but what the caller gives: tested on the PC
   (bgmap_test.c). */
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BG_SEGS 64                  // as the browser's MULTI_SEGS: its maps never have more "miss" lines
#define BG_MOST (1LL << 50)         // no file is larger (multi_map_load()'s bound)
#define BG_HEAD 16384               // the map's own lines, kept as they are (url, ask and cookie: 4096 + 4096 + 2048)

typedef struct bg_seg {
  long long from, to;  // the part: [from, to)
  long long got;       // what is in the file of it, from its start
  long long reach;     // its connection's next byte (from + got + what it holds in memory), or from + got
  int conn;            // its connection's index, or -1
} bg_seg_t;

typedef struct bg_map {
  char head[BG_HEAD];  // every line but "miss", "have", "bg" and "end", as read
  long long total;
  char file[640];      // the partial file ("...part.multi")
  char url[4096];      // what the parts ask for
  char name[256];
  char dir[512];       // its folder, or "" when the user had not chosen it yet
  char cookie[2048];   // the page's cookies for its site (main.cpp multi_cookie_take()), or "": sent with each request
  bg_seg_t seg[BG_SEGS];
  int segs;
  // bgdl writing it in order on its folder's drive (main.c, "seq"): its first seq_at bytes are there, in
  // "<dir>/.parcial/<the partial's name>.bgdl". The partial and its "miss" lines stay what they were (the
  // browser goes on from them if bgdl cannot): "seq <seq_at>", a line the browser does not read.
  int seq;
  long long seq_at;
} bg_map_t;

// The map's text read into m. 0: one bgdl may go on with; otherwise why not (a constant string). The partial file
// must be in partial_dir or in a "<folder>/<near>/" (as the browser's), and end in ".part.multi".
const char* bg_map_parse(bg_map_t* m, const char* text, const char* partial_dir, const char* near);

// The map's text again (the browser reads it: multi_map_load()), with "bg 1": bgdl had it. Its length, or 0 when
// it does not fit.
size_t bg_map_text(const bg_map_t* m, char* out, size_t size);

// Bytes still missing, of every part.
long long bg_map_missing(const bg_map_t* m);

// Is every part in?
int bg_map_done(const bg_map_t* m);

// A part with nobody on it and something missing, or -1.
int bg_free_seg(const bg_map_t* m);

// The part with the most left that another connection may share: its upper half becomes a part of its own (its
// index), each half at least min_piece, the cut on a multiple of align. -1: none worth it, or no room for one.
int bg_split(bg_map_t* m, long long min_piece, long long align);

// The folders a download may end in (settings.c's path_allowed(), and extra_root when given: the PC's tests).
int bg_dir_allowed(const char* path, const char* extra_root);

// dir/name, or "dir/name (2).ext" and on when it is taken (main.cpp's unique_path()); taken() says whether a path
// is. 0 when none was free.
int bg_unique_path(const char* dir, const char* name, char* out, size_t size, int (*taken)(const char* path));

#ifdef __cplusplus
}
#endif
