/* Copyright (C) 2026 BrowserPS5 contributors. GPL-3.0-or-later.

   bgmap.c on the PC (make -C poc/browser bgdl_test): the browser's maps read and written again, refused when
   they should be, and the parts cut. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bgmap.h"

static int failures;

static void
check(int fine, const char* what) {
  printf("%s %s\n", fine ? "PASS" : "FAIL", what);
  failures += !fine;
}

#define HEAD "bps5map 1\ntotal 1000000000\nfile /p/7-1.part.multi\nname a file.pkg\nkind pkg\ndir /mnt/usb0/pkg\n" \
             "host example.com\nurl https://example.com/f?x=1 2\nask https://example.com/a\n"

static bg_map_t m;
static char text[20000];

static const char*
parse(const char* t) {
  return bg_map_parse(&m, t, "/p", ".parcial");
}

static int
names_taken(const char* path) {
  return !strcmp(path, "/d/a.b.pkg") || !strcmp(path, "/d/a.b (2).pkg") || !strcmp(path, "/d/noext");
}

int
main(void) {
  check(!parse(HEAD "miss 100 200\nmiss 500 1000000000\nhave 400\nend\n"), "the browser's map is read");
  check(m.total == 1000000000 && m.segs == 2 && m.seg[0].from == 100 && m.seg[1].to == 1000000000, "its facts and its parts");
  check(!strcmp(m.url, "https://example.com/f?x=1 2") && !strcmp(m.name, "a file.pkg") && !strcmp(m.dir, "/mnt/usb0/pkg"),
        "values with spaces, whole");
  check(bg_map_missing(&m) == 100 + 1000000000 - 500, "what is missing");
  size_t n = bg_map_text(&m, text, sizeof(text));
  check(n && !strcmp(text, HEAD "bg 1\nmiss 100 200\nmiss 500 1000000000\nhave 400\nend\n"),
        "written again as it was, with \"bg 1\"");
  check(!parse(text) && m.segs == 2, "and read again");

  // bgdl writing it in order on its drive (main.c, SEQ_SLOTS): "seq", read, written again, its misses the same.
  check(!parse(HEAD "bg 1\nseq 123456\nmiss 100 200\nhave 999999900\nend\n") && m.seq && m.seq_at == 123456 && m.segs == 1,
        "\"seq\" is read");
  m.seq_at = 654321;
  n = bg_map_text(&m, text, sizeof(text));
  check(n && !strcmp(text, HEAD "bg 1\nseq 654321\nmiss 100 200\nhave 999999900\nend\n"), "\"seq\" written again, once");
  check(parse(HEAD "seq 2000000000\nend\n") != 0, "a \"seq\" past its end is refused");
  check(parse(HEAD "seq x\nend\n") != 0, "a \"seq\" that is not a number is refused");
  check(!parse(HEAD "miss 1 2\nend\n") && !m.seq, "no \"seq\": not in order");
  parse(HEAD "miss 100 200\nmiss 500 1000000000\nhave 400\nend\n");  // (the map the next checks go on with)

  m.seg[0].got = 100;  // part 0 all in
  m.seg[1].got = 1000;
  bg_map_text(&m, text, sizeof(text));
  check(strstr(text, "miss 1500 1000000000\nhave 1500\nend\n") && !strstr(text, "miss 100"), "what came is no longer missing");

  parse(HEAD "miss 0 1000000000\nend\n");
  m.seg[0].conn = 0;
  m.seg[0].reach = 0;
  int k = bg_split(&m, 8 << 20, 1 << 20);
  check(k == 1 && m.seg[0].to == m.seg[1].from && m.seg[1].to == 1000000000 && m.seg[1].from % (1 << 20) == 0
            && m.seg[1].conn == -1, "a part shared: its upper half, on a MiB");
  check(bg_free_seg(&m) == 1, "the new part is free");
  m.seg[0].got = 300;
  bg_map_text(&m, text, sizeof(text));
  check(strstr(text, "\nmiss 300 1000000000\nhave 300\n") != 0, "a part cut in two is one range again in the map");
  parse(HEAD "miss 0 10000000\nend\n");
  m.seg[0].conn = 0;
  m.seg[0].reach = 5000000;
  check(bg_split(&m, 8 << 20, 1 << 20) < 0, "nothing smaller than the least piece");
  parse(HEAD "miss 0 1000000000\nend\n");
  check(bg_split(&m, 8 << 20, 1 << 20) < 0, "a part nobody is on is not cut (it is taken whole)");

  check(parse(HEAD "miss 100 200\n") != 0, "refused: not whole");
  check(parse(HEAD "miss 200 100\nend\n") != 0, "refused: a range backwards");
  check(parse(HEAD "miss 100 1000000001\nend\n") != 0, "refused: a range past its end");
  check(parse("bps5map 1\ntotal 0\nfile /p/7-1.part.multi\nname a\nurl https://e/\nend\n") != 0, "refused: no size");
  check(parse("bps5map 1\ntotal 10\nfile /p/7-1.part.multi\nname a\nurl file:///etc/x\nend\n") != 0, "refused: not the web");
  check(parse("bps5map 1\ntotal 10\nfile /etc/7-1.part.multi\nname a\nurl https://e/\nend\n") != 0, "refused: a file elsewhere");
  check(parse("bps5map 1\ntotal 10\nfile /p/x/7-1.part.multi\nname a\nurl https://e/\nend\n") != 0, "refused: a folder in the partials");
  check(!parse("bps5map 1\ntotal 10\nfile /mnt/usb0/pkg/.parcial/7-1.part.multi\nname a\nurl https://e/\nend\n"),
        "a partial beside its folder (.parcial)");
  check(parse("bps5map 1\ntotal 10\nfile /mnt/usb0/.parcial/../7-1.part.multi\nname a\nurl https://e/\nend\n") != 0,
        "refused: /../");
  check(parse("bps5map 1\ntotal 10\nfile /p/7-1.part\nname a\nurl https://e/\nend\n") != 0, "refused: not .part.multi");
  check(parse("bps5map 1\ntotal 10\nfile /p/7-1.part.multi\nname ../a\nurl https://e/\nend\n") != 0, "refused: a name with a folder");
  {
    char many[8000];
    size_t at = (size_t)snprintf(many, sizeof(many), "bps5map 1\ntotal 100000\nfile /p/7-1.part.multi\nname a\nurl https://e/\n");
    for(int i = 0; i < 65; i++) {
      at += (size_t)snprintf(many + at, sizeof(many) - at, "miss %d %d\n", i * 100, i * 100 + 50);
    }
    snprintf(many + at, sizeof(many) - at, "end\n");
    check(parse(many) != 0, "refused: more than 64 ranges");
  }

  check(bg_dir_allowed("/data/downloads", 0) && bg_dir_allowed("/mnt/usb0/a b", 0) && bg_dir_allowed("/mnt/ext1", 0),
        "the console's download folders");
  check(!bg_dir_allowed("/system/x", 0) && !bg_dir_allowed("/data/../x", 0) && !bg_dir_allowed("/mnt/usbx", 0)
            && !bg_dir_allowed("/datax", 0) && !bg_dir_allowed("relative", 0), "not others");
  check(bg_dir_allowed("/tmp/t/x", "/tmp/t") && !bg_dir_allowed("/tmp/tt", "/tmp/t"), "the tests' own folder");

  char out[300];
  check(bg_unique_path("/d", "a.b.pkg", out, sizeof(out), names_taken) && !strcmp(out, "/d/a.b (3).pkg"),
        "a name taken: \"(3)\" before its extension");
  check(bg_unique_path("/d", "noext", out, sizeof(out), names_taken) && !strcmp(out, "/d/noext (2)"), "no extension");
  check(bg_unique_path("/d", "free.bin", out, sizeof(out), names_taken) && !strcmp(out, "/d/free.bin"), "a free name as it is");

  printf("bgmap_test: %s\n", failures ? "FAILED" : "all passed");
  return failures != 0;
}
