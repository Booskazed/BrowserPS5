/*   Copyright (C) 2026 BrowserPS5 contributors
 *
 * This file is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 *
 * extract.c on the PC (make extract_test; ci/extract-test.py makes the archives and checks what comes out):
 *   extract_test names                      the names: what is offered, the volumes of a set, the folder
 *   extract_test <archive> <dest> [free]    one extraction: "err files dirs skipped bytes total | entry"
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "extract.h"

static int failures;
static const char* const* there;

static void
check(int fine, const char* what) {
  printf("%s %s\n", fine ? "PASS" : "FAIL", what);
  failures += !fine;
}

static int
exists(const char* path) {
  for(int i = 0; there[i]; i++) {
    if(!strcmp(there[i], path)) {
      return 1;
    }
  }
  return 0;
}

static char vols[EXTRACT_VOLUMES_MAX][EXTRACT_PATH_MAX];
static char missing[EXTRACT_PATH_MAX];

static int
volumes(const char* path, const char* const* files) {
  there = files;
  return extract_volumes(path, vols, EXTRACT_VOLUMES_MAX, exists, missing, sizeof(missing));
}

static int
names(void) {
  check(extract_kind("/d/a.zip") == EXTRACT_ZIP && extract_kind("a.ZIP") == EXTRACT_ZIP, "a .zip is unzip.c's");
  check(extract_kind("a.7z") == EXTRACT_ARCHIVE && extract_kind("a.rar") == EXTRACT_ARCHIVE && extract_kind("a.tar.gz") == EXTRACT_ARCHIVE
            && extract_kind("a.TXZ") == EXTRACT_ARCHIVE && extract_kind("a.tar.zst") == EXTRACT_ARCHIVE, "7z, rar, tar and the like");
  check(extract_kind("a.part1.rar") == EXTRACT_ARCHIVE && extract_kind("a.part01.rar") == EXTRACT_ARCHIVE
            && extract_kind("a.part001.rar") == EXTRACT_ARCHIVE, "the first part of a RAR set");
  check(extract_kind("a.part2.rar") == EXTRACT_NO && extract_kind("a.part10.rar") == EXTRACT_NO && extract_kind("a.Part02.RAR") == EXTRACT_NO,
        "not the others");
  check(extract_kind("a.7z.001") == EXTRACT_ARCHIVE && extract_kind("a.zip.001") == EXTRACT_ARCHIVE && extract_kind("a.001") == EXTRACT_ARCHIVE,
        "a .001");
  check(extract_kind("a.7z.002") == EXTRACT_NO && extract_kind("a.r00") == EXTRACT_NO && extract_kind("a.z01") == EXTRACT_NO,
        "not a .002, .r00, .z01");
  check(extract_kind("a.pkg") == EXTRACT_NO && extract_kind("a.1") == EXTRACT_NO && extract_kind("movie.2024") == EXTRACT_NO
            && extract_kind("") == EXTRACT_NO && extract_kind("rar") == EXTRACT_NO, "nothing else");

  static const char* const rar[] = {"/d/G.part1.rar", "/d/G.part2.rar", "/d/G.part3.rar", 0};
  check(volumes("/d/G.part1.rar", rar) == 3 && !strcmp(vols[2], "/d/G.part3.rar"), "part1..3.rar");
  check(volumes("/d/G.part2.rar", rar) == 3 && !strcmp(vols[0], "/d/G.part1.rar"), "from any of them");
  static const char* const rar0[] = {"/d/G.part01.rar", "/d/G.part02.rar", 0};
  check(volumes("/d/G.part01.rar", rar0) == 2 && !strcmp(vols[1], "/d/G.part02.rar"), "part01, part02: their width");
  static const char* const gap[] = {"/d/G.part1.rar", "/d/G.part3.rar", 0};
  check(volumes("/d/G.part3.rar", gap) == -1 && !strcmp(missing, "/d/G.part2.rar"), "a part missing: its name");
  static const char* const late[] = {"/d/G.part2.rar", 0};
  check(volumes("/d/G.part2.rar", late) == -1 && !strcmp(missing, "/d/G.part1.rar"), "the first missing");
  static const char* const old[] = {"/d/G.rar", "/d/G.r00", "/d/G.r01", 0};
  check(volumes("/d/G.rar", old) == 3 && !strcmp(vols[0], "/d/G.rar") && !strcmp(vols[2], "/d/G.r01"), ".rar, .r00, .r01");
  static const char* const sevens[] = {"/d/x y.7z.001", "/d/x y.7z.002", 0};
  check(volumes("/d/x y.7z.001", sevens) == 2 && !strcmp(vols[1], "/d/x y.7z.002"), ".7z.001, .7z.002");
  static const char* const zips[] = {"/d/Z.z01", "/d/Z.z02", "/d/Z.zip", 0};
  check(volumes("/d/Z.zip", zips) == 3 && !strcmp(vols[0], "/d/Z.z01") && !strcmp(vols[2], "/d/Z.zip"), ".z01, .z02, then .zip");
  static const char* const sevens_gap[] = {"/d/s.7z.001", "/d/s.7z.003", "/d/s.7z.004", 0};
  check(volumes("/d/s.7z.001", sevens_gap) == -1 && !strcmp(missing, "/d/s.7z.002"), "a .002 missing, .003 there: its name");
  static const char* const old_gap[] = {"/d/G.rar", "/d/G.r00", "/d/G.r02", 0};
  check(volumes("/d/G.rar", old_gap) == -1 && !strcmp(missing, "/d/G.r01"), "a .r01 missing, .r02 there: its name");
  static const char* const zips_gap[] = {"/d/Z.z01", "/d/Z.z03", "/d/Z.zip", 0};
  check(volumes("/d/Z.zip", zips_gap) == -1 && !strcmp(missing, "/d/Z.z02"), "a .z02 missing, .z03 there: its name");
  static const char* const one[] = {"/d/one.7z", 0};
  check(volumes("/d/one.7z", one) == 1 && !strcmp(vols[0], "/d/one.7z"), "one piece");
  check(volumes("/d/one.rar", one) == 1, "a .rar alone");

  char folder[256];
  extract_folder_name("Game Name.part1.rar", folder, sizeof(folder));
  check(!strcmp(folder, "Game Name"), "folder: Game Name.part1.rar");
  extract_folder_name("x.7z.001", folder, sizeof(folder));
  check(!strcmp(folder, "x"), "folder: x.7z.001");
  extract_folder_name("a.b.tar.gz", folder, sizeof(folder));
  check(!strcmp(folder, "a.b"), "folder: a.b.tar.gz");
  extract_folder_name("data.zip.001", folder, sizeof(folder));
  check(!strcmp(folder, "data"), "folder: data.zip.001");
  extract_folder_name(".rar", folder, sizeof(folder));
  check(!strcmp(folder, "zip"), "folder: nothing left");
  printf("extract_test names: %s\n", failures ? "FAILED" : "all passed");
  return failures != 0;
}

static int
tell(void* ctx, long long done, long long total) {
  (void)ctx;
  if(done < 0 || (total > 0 && done > total)) {
    printf("progress out of its bounds: %lld of %lld\n", done, total);
    exit(3);
  }
  return 0;
}

int
main(int argc, char** argv) {
  if(argc == 2 && !strcmp(argv[1], "names")) {
    return names();
  }
  if(argc < 3) {
    fprintf(stderr, "usage: extract_test names | <archive> <dest> [free bytes]\n");
    return 2;
  }
  unzip_result_t r;
  const int err = extract_archive(argv[1], argv[2], argc > 3 ? atoll(argv[3]) : -1, tell, 0, &r);
  printf("%d %d %d %d %lld %lld | %s\n", err, r.files, r.dirs, r.skipped, r.bytes, r.total, r.entry);
  return 0;
}
