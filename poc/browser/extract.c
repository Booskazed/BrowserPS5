/*   Copyright (C) 2026 BrowserPS5 contributors
 *
 * This file is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 *
 * See extract.h. extract_test.c (make extract_test) checks it on the PC against archives made there.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/stat.h>

#include <archive.h>
#include <archive_entry.h>

#include "extract.h"

#define EX_READ    (1 << 20)      // read from the volumes at once
#define EX_HOLD    (4 << 20)      // written at once
#define EX_BUFFERS 3              // one filled, one written, one waiting
#define EX_QUEUE   16
#define EX_TELL    (8LL << 20)    // progress told every this many bytes written


static int
ends_ci(const char* s, size_t n, const char* end) {
  const size_t m = strlen(end);
  return n >= m && !strncasecmp(s + n - m, end, m);
}

static long
number_of(const char* digits, size_t n) {
  long v = 0;
  for(size_t i = 0; i < n; i++) {
    v = v < 100000 ? v * 10 + (digits[i] - '0') : v;
  }
  return v;
}

// "<stem>.partN.rar": where ".part" is in base, or -1; N's digits.
static long
part_rar(const char* base, size_t n, size_t* digits_at, size_t* digits) {
  if(!ends_ci(base, n, ".rar")) {
    return -1;
  }
  const size_t end = n - 4;
  size_t at = end;
  while(at > 0 && base[at - 1] >= '0' && base[at - 1] <= '9') {
    at--;
  }
  if(at == end || at < 5 || strncasecmp(base + at - 5, ".part", 5)) {
    return -1;
  }
  *digits_at = at;
  *digits = end - at;
  return (long)(at - 5);
}

// "<stem>.NNN" (three digits or more): where its dot is in base, or -1; NNN's digits.
static long
numbered(const char* base, size_t n, size_t* digits) {
  size_t at = n;
  while(at > 0 && base[at - 1] >= '0' && base[at - 1] <= '9') {
    at--;
  }
  if(n - at < 3 || at < 2 || base[at - 1] != '.') {
    return -1;
  }
  *digits = n - at;
  return (long)(at - 1);
}

static const char* const archive_ends[] = {".tar.gz", ".tar.xz", ".tar.bz2", ".tar.zst", ".7z", ".rar", ".tar", ".tgz",
                                           ".txz", ".tbz2", ".tbz", ".tzst", 0};

static const char*
base_of(const char* path) {
  const char* slash = strrchr(path, '/');
  return slash ? slash + 1 : path;
}

int
extract_kind(const char* name) {
  const char* base = base_of(name);
  const size_t n = strlen(base);
  size_t at, digits;

  if(part_rar(base, n, &at, &digits) >= 0) {
    return number_of(base + at, digits) == 1 ? EXTRACT_ARCHIVE : EXTRACT_NO;
  }
  if(numbered(base, n, &digits) >= 0) {
    return number_of(base + n - digits, digits) == 1 ? EXTRACT_ARCHIVE : EXTRACT_NO;
  }
  for(int i = 0; archive_ends[i]; i++) {
    if(ends_ci(base, n, archive_ends[i])) {
      return EXTRACT_ARCHIVE;
    }
  }
  return ends_ci(base, n, ".zip") ? EXTRACT_ZIP : EXTRACT_NO;
}

// libarchive turns an entry's name into the charset of "the current locale", which it asks nl_langinfo(CODESET)
// (or libcharset's locale_charset()) for. No locale is ever set in the browser: that is ASCII, and the name of a
// 7z (UTF-16) or a zip (UTF-8) with an "é" in it came out with a "?" and was skipped (seen on the PC, the CI's
// first run). The copy of libarchive that is linked asks these instead (Makefile: ARCHIVE_UTF8_SYMS): names
// come as UTF-8, which the console's drives take. Nothing else in the browser is changed.
const char*
extract_nl_langinfo(int item) {
  (void)item;  // (libarchive asks only for CODESET)
  return "UTF-8";
}

const char*
extract_locale_charset(void) {
  return "UTF-8";
}

// After the last volume found (number last, of first..), one further on: a volume is missing in the middle
// (part 2 failed, 3 and 4 are there), not the end of the set. A few past it are looked at.
#define EXTRACT_GAP_LOOK 16
static int
volume_after(const char* prefix, size_t prefix_n, size_t width, const char* suffix, int last, int (*exists)(const char*)) {
  char path[EXTRACT_PATH_MAX];

  for(int i = last + 2; i <= last + 1 + EXTRACT_GAP_LOOK && i < 1000; i++) {
    const int w = snprintf(path, sizeof(path), "%.*s%0*d%s", (int)prefix_n, prefix, (int)width, i, suffix);
    if(w > 0 && (size_t)w < sizeof(path) && exists(path)) {
      return 1;
    }
  }
  return 0;
}

// The paths "<prefix><N, width digits><suffix>" from 1 while they are there; their count. The one numbered
// wanted must be among them, and none further on (otherwise -1, and the first missing in missing).
static int
numbered_set(const char* prefix, size_t prefix_n, size_t width, const char* suffix, long wanted,
             char (*out)[EXTRACT_PATH_MAX], int most, int (*exists)(const char*), char* missing, size_t missing_size) {
  int count = 0;
  char path[EXTRACT_PATH_MAX];

  for(int i = 1; i <= most; i++) {
    const int w = snprintf(path, sizeof(path), "%.*s%0*d%s", (int)prefix_n, prefix, (int)width, i, suffix);
    if(w < 0 || (size_t)w >= sizeof(path) || !exists(path)) {
      break;
    }
    memcpy(out[count++], path, (size_t)w + 1);
  }
  if(!count || wanted > count || volume_after(prefix, prefix_n, width, suffix, count, exists)) {
    snprintf(missing, missing_size, "%.*s%0*d%s", (int)prefix_n, prefix, (int)width, count + 1, suffix);
    return -1;
  }
  return count;
}

int
extract_volumes(const char* path, char (*out)[EXTRACT_PATH_MAX], int most, int (*exists)(const char* path),
                char* missing, size_t missing_size) {
  const char* base = base_of(path);
  const size_t n = strlen(base), dir_n = (size_t)(base - path), all = strlen(path);
  size_t at, digits;
  long dot;
  char other[EXTRACT_PATH_MAX];

  missing[0] = 0;
  if(all >= EXTRACT_PATH_MAX || most < 1) {
    snprintf(missing, missing_size, "%s", path);
    return -1;
  }
  if((dot = part_rar(base, n, &at, &digits)) >= 0) {  // name.part1.rar, name.part2.rar...
    char suffix[8];
    snprintf(suffix, sizeof(suffix), "%s", base + n - 4);  // ".rar" as it is written
    return numbered_set(path, dir_n + at, digits, suffix, number_of(base + at, digits), out, most, exists, missing,
                        missing_size);
  }
  if((dot = numbered(base, n, &digits)) >= 0) {  // name.7z.001, name.zip.001, name.001...
    return numbered_set(path, all - digits, digits, "", number_of(base + n - digits, digits), out, most, exists, missing,
                        missing_size);
  }
  if(ends_ci(base, n, ".rar") || ends_ci(base, n, ".zip")) {  // name.rar with name.r00...; name.z01... with name.zip
    const char first = base[n - 3];  // 'r' or 'z', as it is written
    const int zip = first == 'z' || first == 'Z';
    snprintf(other, sizeof(other), "%.*s.%c%02d", (int)(all - 4), path, first, zip ? 1 : 0);
    if(exists(other)) {
      int count = 0;
      if(!zip) {
        memcpy(out[count++], path, all + 1);
      }
      for(int i = zip ? 1 : 0; i < 100 && count < most; i++) {
        snprintf(other, sizeof(other), "%.*s.%c%02d", (int)(all - 4), path, first, i);
        if(!exists(other)) {
          char after[EXTRACT_PATH_MAX];
          for(int k = i + 1; k < 100 && k <= i + EXTRACT_GAP_LOOK; k++) {  // a volume missing in the middle
            snprintf(after, sizeof(after), "%.*s.%c%02d", (int)(all - 4), path, first, k);
            if(exists(after)) {
              snprintf(missing, missing_size, "%s", other);
              return -1;
            }
          }
          break;
        }
        snprintf(out[count++], EXTRACT_PATH_MAX, "%s", other);
      }
      if(zip) {
        if(count >= most) {
          snprintf(missing, missing_size, "%s", path);
          return -1;
        }
        memcpy(out[count++], path, all + 1);  // the .zip is the last
      }
      return count;
    }
  }
  memcpy(out[0], path, all + 1);
  return 1;
}

void
extract_folder_name(const char* name, char* out, size_t size) {
  const char* base = base_of(name);
  size_t n = strlen(base), at, digits;
  long dot;
  char zip[600];

  if((dot = part_rar(base, n, &at, &digits)) >= 0 || (dot = numbered(base, n, &digits)) >= 0) {
    n = (size_t)dot;
  }
  for(int i = 0; archive_ends[i]; i++) {
    if(ends_ci(base, n, archive_ends[i])) {
      n -= strlen(archive_ends[i]);
      break;
    }
  }
  if(ends_ci(base, n, ".zip")) {
    n -= 4;
  }
  snprintf(zip, sizeof(zip), "%.*s.zip", (int)(n < 500 ? n : 500), base);
  unzip_folder_name(zip, out, size);  // (its cleaning, and "zip" when nothing is left)
}


// The writer: the pieces of the files, written at their place, on a thread of its own.
typedef struct piece {
  int fd;
  long long at;      // where its bytes go in its file
  size_t len;
  char* data;        // one of the buffers, or 0
  long long size;    // the last piece's: the file's size (-1: what was written)
  int last;          // its file is closed after it
} piece_t;

typedef struct writer {
  pthread_t thread;
  pthread_mutex_t lock;
  pthread_cond_t changed;
  piece_t queue[EX_QUEUE];
  int head, count;
  char* spare[EX_BUFFERS];
  int spares, buffers;
  int err;           // the first failed write's errno
  int quit;
} writer_t;

static void*
writer_main(void* arg) {
  writer_t* w = (writer_t*)arg;
  struct sched_param param;
  int policy;

  if(!pthread_getschedparam(pthread_self(), &policy, &param)) {  // as the extraction's (a bigger number is lower)
    param.sched_priority = 760;
    pthread_setschedparam(pthread_self(), policy, &param);
  }
  pthread_mutex_lock(&w->lock);
  for(;;) {
    while(!w->count && !w->quit) {
      pthread_cond_wait(&w->changed, &w->lock);
    }
    if(!w->count) {
      break;
    }
    const piece_t p = w->queue[w->head];
    w->head = (w->head + 1) % EX_QUEUE;
    w->count--;
    const int failed = w->err;
    pthread_mutex_unlock(&w->lock);
    int err = 0;
    for(size_t done = 0; !failed && !err && done < p.len;) {
      const ssize_t k = pwrite(p.fd, p.data + done, p.len - done, (off_t)(p.at + (long long)done));
      if(k < 0 && errno == EINTR) {
        continue;
      }
      if(k <= 0) {
        err = k < 0 ? errno : EIO;
      } else {
        done += (size_t)k;
      }
    }
    if(!failed && !err && p.last && p.size >= 0) {  // a file that ends in a hole (sparse): its whole size
      struct stat st;
      if(!fstat(p.fd, &st) && st.st_size < p.size && ftruncate(p.fd, (off_t)p.size)) {
        err = errno;
      }
    }
    if(p.last && close(p.fd) && !failed && !err) {
      err = errno ? errno : EIO;
    }
    pthread_mutex_lock(&w->lock);
    if(err && !w->err) {
      w->err = err;
    }
    if(p.data) {
      w->spare[w->spares++] = p.data;
    }
    pthread_cond_broadcast(&w->changed);
  }
  pthread_mutex_unlock(&w->lock);
  return 0;
}

static int
writer_start(writer_t* w) {
  pthread_attr_t attr;

  memset(w, 0, sizeof(*w));
  for(int i = 0; i < EX_BUFFERS; i++) {
    if((w->spare[w->spares] = (char*)malloc(EX_HOLD))) {
      w->spares++;
    }
  }
  w->buffers = w->spares;
  if(!w->spares) {
    return -1;
  }
  pthread_mutex_init(&w->lock, 0);
  pthread_cond_init(&w->changed, 0);
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, 256 << 10);  // the PS5 gives 64 KiB
  const int err = pthread_create(&w->thread, &attr, writer_main, w);
  pthread_attr_destroy(&attr);
  if(err) {
    for(int i = 0; i < w->spares; i++) {
      free(w->spare[i]);
    }
    pthread_mutex_destroy(&w->lock);
    pthread_cond_destroy(&w->changed);
    return -1;
  }
  return 0;
}

// Everything given is written (or not, after a failure) and every file closed: 0, or the first failure's errno.
static int
writer_end(writer_t* w) {
  pthread_mutex_lock(&w->lock);
  w->quit = 1;
  pthread_cond_broadcast(&w->changed);
  pthread_mutex_unlock(&w->lock);
  pthread_join(w->thread, 0);
  for(int i = 0; i < w->spares; i++) {
    free(w->spare[i]);
  }
  pthread_mutex_destroy(&w->lock);
  pthread_cond_destroy(&w->changed);
  return w->err;
}

// A free buffer, or 0 when a write failed.
static char*
writer_take(writer_t* w) {
  pthread_mutex_lock(&w->lock);
  while(!w->spares && !w->err) {
    pthread_cond_wait(&w->changed, &w->lock);
  }
  char* buffer = w->err ? 0 : w->spare[--w->spares];
  pthread_mutex_unlock(&w->lock);
  return buffer;
}

// The piece to the writer (always taken: its file is closed and its buffer freed after a failure too). 0 when a
// write failed.
static int
writer_give(writer_t* w, piece_t p) {
  pthread_mutex_lock(&w->lock);
  while(w->count == EX_QUEUE) {
    pthread_cond_wait(&w->changed, &w->lock);
  }
  w->queue[(w->head + w->count) % EX_QUEUE] = p;
  w->count++;
  pthread_cond_broadcast(&w->changed);
  const int fine = !w->err;
  pthread_mutex_unlock(&w->lock);
  return fine;
}


typedef struct run {
  struct archive* a;
  writer_t w;
  long long free_bytes;
  long long written, told, in_total;
  unzip_progress_fn progress;
  void* ctx;
} run_t;

static int
run_tell(run_t* r) {
  if(!r->progress) {
    return 0;
  }
  long long done = archive_filter_bytes(r->a, -1);
  if(done > r->in_total) {
    done = r->in_total;
  }
  return r->progress(r->ctx, done, r->in_total);
}

// An entry's bytes into fd (whose closing is the writer's from here).
static int
run_copy(run_t* r, int fd, long long size) {
  char* buffer = 0;
  size_t fill = 0;
  long long at = 0;  // where the buffer's bytes go
  int err = UNZIP_OK;

  for(;;) {
    const void* block;
    size_t len;
    la_int64_t offset;
    const int got = archive_read_data_block(r->a, &block, &len, &offset);
    if(got == ARCHIVE_EOF) {
      break;
    }
    if(got < ARCHIVE_WARN) {
      err = UNZIP_ERR_DATA;
      break;
    }
    if(offset != at + (long long)fill) {  // a hole (a sparse file): what is held goes first
      if(fill && !writer_give(&r->w, (piece_t){fd, at, fill, buffer, -1, 0})) {
        buffer = 0;
        err = UNZIP_ERR_WRITE;
        break;
      }
      if(fill) {
        buffer = 0;
      }
      fill = 0;
      at = offset;
    }
    r->written += (long long)len;
    const char* bytes = (const char*)block;
    while(len && !err) {
      if(!buffer && !(buffer = writer_take(&r->w))) {
        err = UNZIP_ERR_WRITE;
        break;
      }
      size_t k = EX_HOLD - fill;
      if(k > len) {
        k = len;
      }
      memcpy(buffer + fill, bytes, k);
      fill += k;
      bytes += k;
      len -= k;
      if(fill == EX_HOLD) {
        const int fine = writer_give(&r->w, (piece_t){fd, at, fill, buffer, -1, 0});
        buffer = 0;
        at += (long long)fill;
        fill = 0;
        err = fine ? UNZIP_OK : UNZIP_ERR_WRITE;
      }
    }
    if(err) {
      break;
    }
    if(r->free_bytes >= 0 && r->written + UNZIP_SPACE_MARGIN > r->free_bytes) {
      err = UNZIP_ERR_SPACE;
      break;
    }
    if(r->written - r->told >= EX_TELL) {
      r->told = r->written;
      if(run_tell(r)) {
        err = UNZIP_ERR_CANCELLED;
        break;
      }
    }
  }
  // The last piece closes the file (after a failure it writes nothing, and its buffer is freed).
  if(!writer_give(&r->w, (piece_t){fd, at, err ? 0 : fill, buffer, err ? -1 : size, 1}) && !err) {
    err = UNZIP_ERR_WRITE;
  }
  return err;
}

static int
make_dirs(const char* dir) {
  char path[2200];
  struct stat st;

  snprintf(path, sizeof(path), "%s", dir);
  for(char* p = path + 1; *p; p++) {
    if(*p == '/') {
      *p = 0;
      mkdir(path, 0777);
      *p = '/';
    }
  }
  return mkdir(path, 0777) && (errno != EEXIST || stat(path, &st) || !S_ISDIR(st.st_mode)) ? -1 : 0;
}

static int
file_there(const char* path) {
  struct stat st;
  return !stat(path, &st) && S_ISREG(st.st_mode);
}

int
extract_archive(const char* path, const char* dest_dir, long long free_bytes, unzip_progress_fn progress, void* ctx,
                unzip_result_t* result) {
  char missing[EXTRACT_PATH_MAX];
  char failed_file[2200] = "";
  run_t r;
  int err = UNZIP_OK;

  memset(result, 0, sizeof(*result));
  memset(&r, 0, sizeof(r));
  char (*volumes)[EXTRACT_PATH_MAX] = (char (*)[EXTRACT_PATH_MAX])malloc((size_t)EXTRACT_VOLUMES_MAX * EXTRACT_PATH_MAX);
  const char** names = (const char**)calloc(EXTRACT_VOLUMES_MAX + 1, sizeof(char*));
  if(!volumes || !names) {
    free(volumes);
    free(names);
    return UNZIP_ERR_OPEN;
  }
  const int count = extract_volumes(path, volumes, EXTRACT_VOLUMES_MAX, file_there, missing, sizeof(missing));
  if(count < 0) {
    snprintf(result->entry, sizeof(result->entry), "%s", base_of(missing));
    free(volumes);
    free(names);
    return UNZIP_ERR_VOLUME;
  }
  for(int i = 0; i < count; i++) {
    struct stat st;
    names[i] = volumes[i];
    r.in_total += stat(volumes[i], &st) ? 0 : (long long)st.st_size;
  }
  result->total = r.in_total;
  r.free_bytes = free_bytes;
  r.progress = progress;
  r.ctx = ctx;
  r.a = archive_read_new();
  const size_t first_n = strlen(volumes[0]);
  if(r.a) {
    archive_read_support_filter_all(r.a);
    if(ends_ci(volumes[0], first_n, ".z01")) {  // a zip in volumes: only read in order (its directory's places are each volume's)
      archive_read_support_format_zip_streamable(r.a);
    } else {
      archive_read_support_format_7zip(r.a);
      archive_read_support_format_rar(r.a);
      archive_read_support_format_rar5(r.a);
      archive_read_support_format_tar(r.a);
      archive_read_support_format_zip(r.a);
    }
  }
  if(!r.a || archive_read_open_filenames(r.a, names, EX_READ) != ARCHIVE_OK) {
    snprintf(result->entry, sizeof(result->entry), "%s", r.a && archive_error_string(r.a) ? archive_error_string(r.a) : "");
    if(r.a) {
      archive_read_free(r.a);
    }
    free(volumes);
    free(names);
    return UNZIP_ERR_OPEN;
  }
  if(writer_start(&r.w)) {
    archive_read_free(r.a);
    free(volumes);
    free(names);
    return UNZIP_ERR_WRITE;
  }
  for(int first = 1;; first = 0) {
    struct archive_entry* e;
    const int got = archive_read_next_header(r.a, &e);
    if(got == ARCHIVE_EOF) {
      break;
    }
    if(got < ARCHIVE_WARN) {
      err = first ? UNZIP_ERR_FORMAT : UNZIP_ERR_DATA;
      if(archive_error_string(r.a)) {
        snprintf(result->entry, sizeof(result->entry), "%s", archive_error_string(r.a));
      }
      break;
    }
    const char* name = archive_entry_pathname_utf8(e);
    if(!name) {
      name = archive_entry_pathname(e);
    }
    const unsigned type = (unsigned)archive_entry_filetype(e);
    char inside[1024], out[2200];
    snprintf(result->entry, sizeof(result->entry), "%s", name ? name : "");
    if(!name || unzip_safe_name(name, strlen(name), inside, sizeof(inside)) || (type != AE_IFREG && type != AE_IFDIR)
       || (type == AE_IFREG && archive_entry_is_encrypted(e))) {
      result->skipped++;  // a name that would leave the folder, a link, a device, a file with a password
      continue;
    }
    snprintf(out, sizeof(out), "%s/%s", dest_dir, inside);
    if(type == AE_IFDIR) {
      if(make_dirs(out)) {
        err = UNZIP_ERR_WRITE;
        break;
      }
      result->dirs++;
      continue;
    }
    const long long size = archive_entry_size_is_set(e) ? (long long)archive_entry_size(e) : -1;
    if(free_bytes >= 0 && size > 0 && r.written + size + UNZIP_SPACE_MARGIN > free_bytes) {
      err = UNZIP_ERR_SPACE;
      break;
    }
    char* slash = strrchr(out, '/');
    *slash = 0;
    const int parent = make_dirs(out);
    *slash = '/';
    const int fd = parent ? -1 : open(out, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if(fd < 0) {
      err = UNZIP_ERR_WRITE;
      break;
    }
    err = run_copy(&r, fd, size);
    if(err) {
      snprintf(failed_file, sizeof(failed_file), "%s", out);
      break;
    }
    result->files++;
  }
  const int write_err = writer_end(&r.w);
  if(!err && write_err) {
    err = UNZIP_ERR_WRITE;
  }
  if(err && err != UNZIP_ERR_FORMAT && failed_file[0]) {
    unlink(failed_file);  // (not the entry it happened in: as unzip_extract())
  }
  result->bytes = r.written;
  if(!err && progress) {
    progress(ctx, r.in_total, r.in_total);
  }
  archive_read_free(r.a);
  free(volumes);
  free(names);
  if(!err) {
    result->entry[0] = 0;
  }
  return err;
}
