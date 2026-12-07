/*   Copyright (C) 2026 BrowserPS5 contributors
 *
 * This file is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 *
 * "Extrair" for the archives unzip.c does not take (2026-12-07): 7z, RAR (4 and 5), tar and its compressions,
 * and archives in several volumes: "name.part1.rar" and on, "name.rar" with "name.r00", "name.7z.001" (and any
 * "name.001"), "name.zip" with "name.z01". With libarchive (BSD licence; its RAR reader is its own, not
 * unrar's). The same rules as unzip.c: everything inside a folder of its own, names cleaned by
 * unzip_safe_name(), no links. Reads the volumes 1 MiB at a time and writes on a thread of its own, 4 MiB at a
 * time: the decompression and the drive (a USB one's exFAT) work at once.
 */
#pragma once

#include <stddef.h>

#include "unzip.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { EXTRACT_NO = 0, EXTRACT_ZIP = 1, EXTRACT_ARCHIVE = 2 };

#define EXTRACT_VOLUMES_MAX 999
#define EXTRACT_PATH_MAX 1024

/* What "Extrair" does with a file of this name: nothing, unzip.c's extraction (a .zip), or this one's. Of a set
 * of volumes, only the first is offered (part1.rar, .001, .rar). */
int extract_kind(const char* name);

/* The volumes of the set path is in, in their order, as paths beside it (exists() says if one is there): their
 * count (1: an archive in one piece), or -1 when one is missing (its path in missing). */
int extract_volumes(const char* path, char (*out)[EXTRACT_PATH_MAX], int most, int (*exists)(const char* path),
                    char* missing, size_t missing_size);

/* The folder an archive goes into: its name without the volume's and the archive's endings, cleaned. */
void extract_folder_name(const char* name, char* out, size_t size);

/* The set path is in, extracted into dest_dir (made already, empty). As unzip_extract(): free_bytes the room on
 * its drive (-1: not known), UNZIP_OK or an UNZIP_ERR_, result what was done. result->total is the volumes'
 * size (what an archive holds is not known before it is read), progress is told in what was read of them. */
int extract_archive(const char* path, const char* dest_dir, long long free_bytes, unzip_progress_fn progress,
                    void* ctx, unzip_result_t* result);

/* What libarchive's copy that is linked (Makefile: ARCHIVE_UTF8_SYMS) asks in place of nl_langinfo() and
 * locale_charset(): the charset of "the current locale", into which it turns an entry's name. UTF-8, always. */
const char* extract_nl_langinfo(int item);
const char* extract_locale_charset(void);

#ifdef __cplusplus
}
#endif
