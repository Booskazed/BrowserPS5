/* Copyright (C) 2026 BrowserPS5 contributors

This program is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation; either version 3, or (at your option) any
later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; see the file COPYING. If not, see
<http://www.gnu.org/licenses/>.  */

// bgdl: the browser's downloads go on while it is closed (2026-12-07).
//
// The browser leaves as soon as the home screen is over it (title.cpp: a close from the system took the console
// down), and its downloads stopped with it: each one's map (main.cpp, multi_map_text()) said what its file had,
// for "Continuar" in the next session. Now the browser hands the ones that were running to this payload as it
// leaves (main.cpp, bgdl_hand_over(): the request in bgdl.h, the ELF to the payload loader, as play_after's), and
// this one goes on with them on its own, with the browser, its title and its WebKit gone, under a game too:
//   - it takes BGDL_PORT first: there is one of it, and the browser can tell it "stop" at any time;
//   - reads the request (once, and only while fresh), then waits until the browser's processes are gone (the
//     network process wrote into the same files);
//   - asks for every range each map says is missing, several connections at once (libcurl), each part's bytes at
//     their place in the file, written a few MiB at a time;
//   - every SAVE_MS, the file synced and its map written again ("bg 1": the browser goes on with it by itself);
//   - a download all in goes to its folder, as the browser's own would (unique name, its hidden folder removed),
//     and the screen says so; one it cannot finish (the server refuses it without the browser's cookies, the
//     drive is gone) is left to the browser with its map, and the screen says that too;
//   - "held" from the browser (it opens again): the downloads still running stay here (the browser downloading
//     them itself, in the tab shown, starved its screen and went at a quarter of the speed), the browser leaves
//     their files alone, and the screen says they go on; when it leaves again with downloads of its own, the new
//     bgdl takes these over too (take_over());
//   - "stop" (a bgdl with nothing running, or one before "held"): the bytes held are written, every map too,
//     "stopped N", and it leaves; the browser goes on from there.
// It sleeps in poll() between events (no spinning: payload threads are FIFO), below the other threads.

#define POC_NAME "bgdl"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#include <curl/curl.h>

#include "bgdl.h"
#include "bgmap.h"

#ifndef BGDL_HOST
#include "poc_log.h"
#define CA_BUNDLE "/user/homebrew/etc/ssl/cert.pem"  // the browser's (update_net.c)
#endif

#define JOBS       4
#define WORKERS    8              // a download's connections at most (the browser's MULTI_WORKERS)...
#define WORKERS_FAR 16            // ... and from a server FAR_MS away or more (far_enough())
#define FAR_MS     40
#define CONNS      24
#define HOLD       (2 << 20)      // what a connection holds before it writes: few, large writes (a USB drive's exFAT)
#define MIN_PIECE  (8LL << 20)    // no part is cut smaller
#define CUT_ALIGN  (1LL << 20)   // where a part is cut (not ALIGN: <sys/param.h> has one)
#define SAVE_MS    20000
#define SAY_MS     60000
#define WAIT_MS    30000          // for the browser's processes to be gone
#define LOOK_MS    200
#define HARD_MOST  3              // refusals in a row (403, no ranges...) with no byte between: left to the browser
#define ROOM_SPARE (1LL << 30)    // what a drive keeps free besides what a download still needs (room_for())

// In order on its folder's drive (2026-12-18). The browser's partial is in its own folder on the console's drive
// (/user/homebrew/browserps5-rn/data/partial), and a download for an external drive was all in there first, then
// copied (133 GB: a quarter of an hour more), and one larger than the room there (197 GB, 16 GB free) filled the
// console's drive and stopped. Written there at their places instead, the parts would go far apart on an exFAT
// drive, which fills what is between with zeros first (TorBox for PS5 met it: 2026-12-06). So a download whose
// folder is on another drive is written there in order, from its start, into "<dir>/.parcial/<N-T>.bgdl" (not a
// ".part" one: the browser's partial_clean() leaves it alone): what the partial already has is copied from it,
// what it misses comes in pieces of seq_chunk, several at once, each held until the bytes before it are written
// (SEQ_SLOTS of them at most: 384 MiB). The map says how far it is ("seq"); the partial and its "miss" lines stay
// as they were, for the browser to go on from if bgdl cannot. All in: the file is renamed into its folder (the
// same drive) and the partial removed.
// The writes are a thread's of their own (seq_writer()): written by the thread that reads the connections, the
// drive's time was the connections' too (2026-12-19: 22-33 MB/s, where the same server gave 36-46 into the
// console's drive). The thread syncs the file every SEQ_SYNC bytes or SEQ_SYNC_MS, and the map says only what was
// synced.
#define SEQ_SLOTS  12
#define SEQ_STEP   (8LL << 20)    // what is written (or copied from the partial) at once
#define SEQ_SYNC   (1LL << 30)
#define SEQ_SYNC_MS 10000
static long long seq_chunk = 32LL << 20;
static pthread_mutex_t seq_lock = PTHREAD_MUTEX_INITIALIZER;  // a job's cursor and chunks, between the two threads
static pthread_cond_t seq_wake = PTHREAD_COND_INITIALIZER;

enum { J_RUN, J_DONE, J_LEFT };
enum { T_START, T_DONE, T_KEPT, T_LEFT, T_DISK, T_STILL, T_ROOM, T_COUNT };

typedef struct chunk {  // a piece asked for in order (seq): [from, to), got bytes of it held, written of them out
  long long from, to, got, written;
  char* buf;
  int conn;             // its connection's index, or -1
  int used;
  int drained;          // all written while its connection was still there: free once it ends (conn_drop())
} chunk_t;

typedef struct job {
  bg_map_t map;
  char path[700];  // its map
  int fd;
  int state;
  int active;      // its connections
  int limit;       // how many the server takes (WORKERS until it refuses one: 429, 503)
  int trouble;     // connections failed: one at a time until bytes come again
  int hard;        // refusals in a row
  double hold_ms;  // no connection before this
  double bytes_ms; // its last bytes
  double trouble_ms;
  double rtt_ms;   // the server's round trip (a connect's time), 0: not known yet
  long long had;   // what its file had at the start
  long long said;  // and at the last line of the log
  double said_ms;
  int seq;               // written in order into seq_path (another drive): see SEQ_SLOTS
  int sfd;
  char seq_path[1200];
  long long cursor;      // its first bytes there
  long long next;        // the first byte no chunk has yet
  chunk_t ck[SEQ_SLOTS];
  pthread_t writer;      // seq_writer()
  int wrun, wstop, wdone;
  int wkind;             // what went wrong there (T_DISK, T_LEFT), 0: nothing
  char werr[200];
  long long synced;      // what of it is synced on its drive (the map says that much: save_map())
} job_t;

typedef struct conn {
  CURL* e;
  job_t* job;      // 0: free
  int seg;
  int ck;          // its chunk (seq), or -1
  char* hold;
  size_t fill;     // bytes held, from its part's from + got
  int checked, fine, capped, broke;
  long long asked;               // its range's first byte
  long long cr_from, cr_total;   // its Content-Range (-1: none; cr_total -2: "*")
  long long length;              // its Content-Length (-1: none)
  char why[120];
} conn_t;

static job_t jobs[JOBS];
static int job_count;
static conn_t conns[CONNS];
static CURLM* multi;
static int listen_fd = -1;
static int log_fd = -1;
static double start_ms;
static char data_dir[512] = BGDL_DATA_DIR;
static char partial_dir[600];
static char extra_root[512];  // (the PC's tests: their folders count as the console's)
static char ca_bundle[512];
static int port = BGDL_PORT;
static char lang[16] = "en";
static char agent[512] = "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) "
                         "Version/18.0 Safari/605.1.15";


static double
now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}


__attribute__((format(printf, 1, 2))) static void
say(const char* fmt, ...) {
  char line[1200];
  va_list args;

  int n = snprintf(line, sizeof(line), "%8.1f s: ", (now_ms() - start_ms) / 1e3);
  va_start(args, fmt);
  vsnprintf(line + n, sizeof(line) - (size_t)n - 1, fmt, args);
  va_end(args);
  size_t len = strlen(line);
  line[len++] = '\n';
  if(log_fd >= 0 && write(log_fd, line, len) < 0) {
    log_fd = -1;
  }
#ifdef BGDL_HOST
  fwrite(line, 1, len, stderr);
#else
  klog_printf("[bgdl] %.*s", (int)len, line);
#endif
}


// What the screen says, in the browser's language (en, fr, pt, es; the others in English).
static const char* const texts[4][T_COUNT] = {
  {"BrowserPS5: %d download(s) going on in the background",
   "Download complete: %s",
   "Download complete: %s (open BrowserPS5 to put it in its folder)",
   "%s: goes on when BrowserPS5 is opened",
   "%s: paused, the drive could not be written",
   "%s: still downloading in the background (%d %%)",
   "%s: paused, not enough room on the drive"},
  {"BrowserPS5 : %d téléchargement(s) continue(nt) en arrière-plan",
   "Téléchargement terminé : %s",
   "Téléchargement terminé : %s (ouvre BrowserPS5 pour le ranger)",
   "%s : reprendra à l'ouverture de BrowserPS5",
   "%s : en pause, impossible d'écrire sur le disque",
   "%s : toujours en téléchargement en arrière-plan (%d %%)",
   "%s : en pause, pas assez de place sur le disque"},
  {"BrowserPS5: %d transferência(s) a continuar em segundo plano",
   "Transferência concluída: %s",
   "Transferência concluída: %s (abre o BrowserPS5 para a guardar na pasta)",
   "%s: continua quando abrires o BrowserPS5",
   "%s: em pausa, não foi possível escrever no disco",
   "%s: continua a transferir em segundo plano (%d %%)",
   "%s: em pausa, não há espaço suficiente no disco"},
  {"BrowserPS5: %d descarga(s) siguen en segundo plano",
   "Descarga completada: %s",
   "Descarga completada: %s (abre BrowserPS5 para guardarla en su carpeta)",
   "%s: seguirá al abrir BrowserPS5",
   "%s: en pausa, no se pudo escribir en el disco",
   "%s: sigue descargándose en segundo plano (%d %%)",
   "%s: en pausa, no hay espacio suficiente en el disco"},
};

static void
tell(int what, ...) {
  const int l = !strcmp(lang, "fr") ? 1 : !strcmp(lang, "pt") ? 2 : !strcmp(lang, "es") ? 3 : 0;
  char text[700];
  va_list args;

  va_start(args, what);
  vsnprintf(text, sizeof(text), texts[l][what], args);
  va_end(args);
  say("on the screen: %s", text);
#ifndef BGDL_HOST
  poc_notify("%s", text);
#endif
}


static int
ends_with(const char* s, const char* end) {
  const size_t n = strlen(s), m = strlen(end);
  return n >= m && !strcmp(s + n - m, end);
}


static int
taken(const char* path) {
  struct stat st;
  return !stat(path, &st);
}


static void
mkdirs(const char* dir) {
  char path[600];

  snprintf(path, sizeof(path), "%s", dir);
  for(char* p = path + 1; *p; p++) {
    if(*p == '/') {
      *p = 0;
      mkdir(path, 0777);
      *p = '/';
    }
  }
  mkdir(path, 0777);
}


// A file read whole, at most most bytes (a larger one is not read), with a 0 after it; malloc'd.
static char*
read_text(const char* path, size_t most) {
  const int fd = open(path, O_RDONLY);
  char extra;
  size_t n = 0;

  if(fd < 0) {
    return 0;
  }
  char* text = (char*)malloc(most + 1);
  for(ssize_t r; text && n < most && (r = read(fd, text + n, most - n)) > 0;) {
    n += (size_t)r;
  }
  if(text && n == most && read(fd, &extra, 1) > 0) {
    free(text);
    text = 0;
  }
  close(fd);
  if(text) {
    text[n] = 0;
  }
  return text;
}


// The text into path, whole, under another name first (the browser's own way: ".tmp" is one it clears).
static int
put_file(const char* path, const char* text, size_t n) {
  char other[760];

  snprintf(other, sizeof(other), "%s.tmp", path);
  const int fd = open(other, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  int fine = fd >= 0 && write(fd, text, n) == (ssize_t)n;
  if(fd >= 0) {
    fine = !fsync(fd) && fine;
    fine = !close(fd) && fine;
  }
  if(fine && !rename(other, path)) {
    return 1;
  }
  unlink(other);
  return 0;
}


// What the job's file has now, synced first: the map never says more than the drive holds.
static int
save_map(job_t* j) {
  static char text[BG_HEAD + BG_SEGS * 48 + 256];

  if(j->seq) {  // (its partial is only read; its file is synced by its writer: seq_writer())
    pthread_mutex_lock(&seq_lock);
    j->map.seq_at = j->synced;
    pthread_mutex_unlock(&seq_lock);
  } else if(j->fd >= 0 && fsync(j->fd)) {
    say("%s: its file could not be synced (%s): its map stays as it was", j->map.name, strerror(errno));
    return 0;
  }
  const size_t n = bg_map_text(&j->map, text, sizeof(text));
  if(!n || !put_file(j->path, text, n)) {
    say("%s: its map could not be written (%s)", j->map.name, n ? strerror(errno) : "too long");
    return 0;
  }
  return 1;
}


// The bytes a connection holds, into the file at their place.
static int
flush(conn_t* c) {
  job_t* j = c->job;
  bg_seg_t* s = &j->map.seg[c->seg];
  const long long at = s->from + s->got;

  for(size_t done = 0; done < c->fill;) {
    const ssize_t w = pwrite(j->fd, c->hold + done, c->fill - done, (off_t)(at + (long long)done));
    if(w < 0 && errno == EINTR) {
      continue;
    }
    if(w <= 0) {
      snprintf(c->why, sizeof(c->why), "its file could not be written (%s)", w ? strerror(errno) : "nothing written");
      return 0;
    }
    done += (size_t)w;
  }
  s->got += (long long)c->fill;
  c->fill = 0;
  return 1;
}


// The console gives a TCP socket a receive buffer of 64 KiB, and the window never opens wider than it: one
// connection then brings 64 KiB per round trip (2.4 MB/s from a server 54 ms away). 512 KiB, the most it gives,
// asked for before the connect, as the engine's own connections do (webkit/security/CurlContext.cpp.patch).
static int
socket_made(void* arg, curl_socket_t socket, curlsocktype purpose) {
  (void)arg;
  if(purpose == CURLSOCKTYPE_IPCXN) {
    int receive = 512 * 1024, send = 256 * 1024;
    setsockopt(socket, SOL_SOCKET, SO_RCVBUF, &receive, sizeof(receive));
    setsockopt(socket, SOL_SOCKET, SO_SNDBUF, &send, sizeof(send));
  }
  return CURL_SOCKOPT_OK;
}


static size_t
on_header(char* data, size_t size, size_t count, void* arg) {
  conn_t* c = (conn_t*)arg;
  const size_t n = size * count;
  char line[256];
  const size_t k = n < sizeof(line) - 1 ? n : sizeof(line) - 1;

  memcpy(line, data, k);
  line[k] = 0;
  if(!strncasecmp(line, "HTTP/", 5)) {  // a response (another after a redirect): its own headers from here
    c->cr_from = c->cr_total = c->length = -1;
  } else if(!strncasecmp(line, "content-range:", 14)) {
    long long from, to;
    char all[32];
    const char* value = line + 14;
    while(*value == ' ' || *value == '\t') {
      value++;
    }
    if(sscanf(value, "bytes %lld-%lld/%31s", &from, &to, all) == 3) {
      c->cr_from = from;
      c->cr_total = all[0] == '*' ? -2 : atoll(all);
    }
  } else if(!strncasecmp(line, "content-length:", 15)) {
    c->length = atoll(line + 15);
  }
  return n;
}


// Is the response the range asked for, of this very file?
static int
response_fine(conn_t* c) {
  long code = 0;
  const long long total = c->job->map.total;

  curl_easy_getinfo(c->e, CURLINFO_RESPONSE_CODE, &code);
  if(code == 206 && c->cr_from == c->asked && (c->cr_total == total || c->cr_total == -2)) {
    return 1;
  }
  if(code == 200 && c->asked == 0 && (c->length < 0 || c->length == total)) {  // all of it, from its start
    return 1;
  }
  if(code == 206) {
    snprintf(c->why, sizeof(c->why), "HTTP 206 of another range or file (%lld of %lld)", c->cr_from, c->cr_total);
  } else if(code == 200) {
    snprintf(c->why, sizeof(c->why), "HTTP 200: the server gives no ranges");
  } else {
    snprintf(c->why, sizeof(c->why), "HTTP %ld", code);
  }
  return 0;
}


// A connection brings 512 KiB per round trip at most (socket_made()), so 8 of them from a server 88 ms away bring
// 47.7 MB/s at most (2026-12-09: a 222 GB file from OVH's Beauharnois, Canada, to a console in France: 38-44 MB/s
// with 8, where a nearer server gave 100 MB/s). Under FAR_MS, 8 bring 100 MB/s and more: they stay 8. The round
// trip is the first connect's time (a connection used again has none to time); a server that refuses some of
// them (429, 503) has its limit lowered as before (conn_end()).
static void
far_enough(conn_t* c) {
  job_t* j = c->job;
  curl_off_t looked = 0, connected = 0;

  if(j->rtt_ms > 0 || curl_easy_getinfo(c->e, CURLINFO_NAMELOOKUP_TIME_T, &looked) != CURLE_OK
     || curl_easy_getinfo(c->e, CURLINFO_CONNECT_TIME_T, &connected) != CURLE_OK || connected <= looked) {
    return;
  }
  j->rtt_ms = (double)(connected - looked) / 1e3;
  if(j->rtt_ms >= FAR_MS && j->limit == WORKERS) {
    j->limit = WORKERS_FAR;
    say("%s: the server is %.0f ms away: up to %d connections", j->map.name, j->rtt_ms, j->limit);
  } else {
    say("%s: the server is %.0f ms away", j->map.name, j->rtt_ms);
  }
}


static size_t
on_body(char* data, size_t size, size_t count, void* arg) {
  conn_t* c = (conn_t*)arg;
  job_t* j = c->job;
  const size_t n = size * count;
  bg_seg_t* s = c->ck < 0 ? &j->map.seg[c->seg] : 0;

  if(!c->checked) {
    c->checked = 1;
    c->fine = response_fine(c);
    if(c->fine) {
      far_enough(c);
    }
  }
  if(!c->fine) {
    return 0;
  }
  if(c->ck >= 0) {  // (seq) into its chunk, held until the bytes before it are written (seq_writer())
    chunk_t* k = &j->ck[c->ck];
    pthread_mutex_lock(&seq_lock);  // (its writer reads got; what is after it is this thread's alone)
    const long long left = k->to - k->from - k->got, got = k->got;
    char* buf = k->buf;
    pthread_mutex_unlock(&seq_lock);
    size_t take = n;
    if((long long)take >= left) {
      take = (size_t)left;
      c->capped = 1;
    }
    memcpy(buf + got, data, take);
    pthread_mutex_lock(&seq_lock);
    k->got += (long long)take;
    pthread_mutex_unlock(&seq_lock);
    j->bytes_ms = now_ms();
    j->hard = 0;
    if(j->trouble) {
      j->trouble = 0;
      say("%s: bytes again, %.0f s later", j->map.name, (j->bytes_ms - j->trouble_ms) / 1e3);
    }
    return c->capped ? 0 : n;
  }
  const long long room = s->to - s->reach;  // (its part may have been cut since: bg_split())
  size_t take = n;
  if(room <= 0) {
    c->capped = 1;
    return 0;
  }
  if((long long)take > room) {
    take = (size_t)room;
    c->capped = 1;
  }
  for(size_t at = 0; at < take;) {
    size_t k = HOLD - c->fill;
    if(k > take - at) {
      k = take - at;
    }
    memcpy(c->hold + c->fill, data + at, k);
    c->fill += k;
    s->reach += (long long)k;
    at += k;
    if(c->fill == HOLD && !flush(c)) {
      c->broke = 1;
      return 0;
    }
  }
  j->bytes_ms = now_ms();
  j->hard = 0;
  if(j->trouble) {
    j->trouble = 0;
    say("%s: bytes again, %.0f s later", j->map.name, (j->bytes_ms - j->trouble_ms) / 1e3);
  }
  return c->capped ? 0 : n;  // its part all in: what comes after it is another part's
}


// A connection failed: the next one after a wait, longer the longer no byte came (the browser's multi_trouble()).
static void
trouble(job_t* j) {
  const double now = now_ms();
  const double quiet = now - j->bytes_ms;
  const double wait = quiet < 10000 ? 1000 : quiet < 30000 ? 3000 : quiet < 120000 ? 10000 : 30000;

  if(!j->trouble) {
    j->trouble = 1;
    j->trouble_ms = now;
  }
  if(now + wait > j->hold_ms) {
    j->hold_ms = now + wait;
  }
}


// A connection for the part si, or (ck >= 0, seq) for the chunk ck.
static int
conn_start(job_t* j, int si, int ck) {
  conn_t* c = 0;
  bg_seg_t* s = ck < 0 ? &j->map.seg[si] : 0;
  chunk_t* k = ck >= 0 ? &j->ck[ck] : 0;
  char range[64];

  for(int i = 0; i < CONNS && !c; i++) {
    c = conns[i].job ? 0 : &conns[i];
  }
  if(!c) {
    return 0;
  }
  memset(c, 0, sizeof(*c));
  c->hold = k ? 0 : (char*)malloc(HOLD);
  c->e = curl_easy_init();
  if((!k && !c->hold) || !c->e) {
    free(c->hold);
    if(c->e) {
      curl_easy_cleanup(c->e);
    }
    memset(c, 0, sizeof(*c));
    return 0;
  }
  c->job = j;
  c->seg = si;
  c->ck = ck;
  if(k) {
    c->asked = k->from + k->got;
    snprintf(range, sizeof(range), "%lld-%lld", c->asked, k->to - 1);
  } else {
    c->asked = s->reach = s->from + s->got;
    snprintf(range, sizeof(range), "%lld-%lld", c->asked, s->to - 1);
  }
  c->cr_from = c->cr_total = c->length = -1;
  curl_easy_setopt(c->e, CURLOPT_URL, j->map.url);
  curl_easy_setopt(c->e, CURLOPT_RANGE, range);
  curl_easy_setopt(c->e, CURLOPT_USERAGENT, agent);
  if(j->map.cookie[0]) {  // the browser's page's, for a site that knows its visitor by them (Gofile)
    curl_easy_setopt(c->e, CURLOPT_COOKIE, j->map.cookie);
  }
  curl_easy_setopt(c->e, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(c->e, CURLOPT_MAXREDIRS, 10L);
  curl_easy_setopt(c->e, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(c->e, CURLOPT_CONNECTTIMEOUT, 30L);
  curl_easy_setopt(c->e, CURLOPT_LOW_SPEED_LIMIT, 1L);   // nothing for a minute: it is dropped
  curl_easy_setopt(c->e, CURLOPT_LOW_SPEED_TIME, 60L);
  curl_easy_setopt(c->e, CURLOPT_TCP_KEEPALIVE, 1L);
  curl_easy_setopt(c->e, CURLOPT_BUFFERSIZE, 512L * 1024);
  curl_easy_setopt(c->e, CURLOPT_SOCKOPTFUNCTION, socket_made);
  curl_easy_setopt(c->e, CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_1_1);  // a connection of its own per part
  curl_easy_setopt(c->e, CURLOPT_HEADERFUNCTION, on_header);
  curl_easy_setopt(c->e, CURLOPT_HEADERDATA, c);
  curl_easy_setopt(c->e, CURLOPT_WRITEFUNCTION, on_body);
  curl_easy_setopt(c->e, CURLOPT_WRITEDATA, c);
  curl_easy_setopt(c->e, CURLOPT_PRIVATE, c);
  if(ca_bundle[0]) {
    curl_easy_setopt(c->e, CURLOPT_CAINFO, ca_bundle);
  }
  if(curl_multi_add_handle(multi, c->e) != CURLM_OK) {
    curl_easy_cleanup(c->e);
    free(c->hold);
    memset(c, 0, sizeof(*c));
    return 0;
  }
  if(k) {
    k->conn = (int)(c - conns);
  } else {
    s->conn = (int)(c - conns);
  }
  j->active++;
  return 1;
}


// The connection ends here: what it holds is written (when it can be), its part is free again.
static int
conn_drop(conn_t* c) {
  job_t* j = c->job;
  int written = 1;

  if(c->ck >= 0) {  // (seq: its bytes stay in its chunk; one its writer is done with is free now)
    chunk_t* k = &j->ck[c->ck];
    pthread_mutex_lock(&seq_lock);
    k->conn = -1;
    if(k->drained) {
      free(k->buf);
      memset(k, 0, sizeof(*k));
      k->conn = -1;
    }
    pthread_mutex_unlock(&seq_lock);
  } else {
    bg_seg_t* s = &j->map.seg[c->seg];
    written = c->broke ? 0 : flush(c);
    s->conn = -1;
    s->reach = s->from + s->got;
  }
  curl_multi_remove_handle(multi, c->e);
  curl_easy_cleanup(c->e);
  free(c->hold);
  j->active--;
  return written;
}


// (seq) Every chunk's memory given back.
static void
seq_free(job_t* j) {
  for(int i = 0; i < SEQ_SLOTS; i++) {
    free(j->ck[i].buf);
    memset(&j->ck[i], 0, sizeof(j->ck[i]));
    j->ck[i].conn = -1;
  }
}


// (seq) Is the byte at x missing from the partial? *end: where that stops (a missing range's end, the ranges that
// touch made one), or else where the next missing range begins (the total when none does).
static int
miss_at(const job_t* j, long long x, long long* end) {
  const bg_map_t* m = &j->map;
  long long e = -1, next = m->total;

  for(int i = 0; i < m->segs; i++) {
    if(m->seg[i].from <= x && x < m->seg[i].to) {
      e = m->seg[i].to;
    } else if(m->seg[i].from > x && m->seg[i].from < next) {
      next = m->seg[i].from;
    }
  }
  if(e < 0) {
    *end = next;
    return 0;
  }
  for(int again = 1; again;) {  // (ranges that touch)
    again = 0;
    for(int i = 0; i < m->segs; i++) {
      if(m->seg[i].from <= e && m->seg[i].to > e) {
        e = m->seg[i].to;
        again = 1;
      }
    }
  }
  *end = e;
  return 1;
}


// What it has: its partial's bytes (all but its "miss" lines), or (seq) what is on its drive, what its chunks hold
// and what its partial has after that.
static long long
job_have(const job_t* j) {
  const bg_map_t* m = &j->map;

  if(!j->seq) {
    return m->total - bg_map_missing(m);
  }
  pthread_mutex_lock(&seq_lock);
  long long have = j->cursor;
  for(long long x = j->cursor, end; x < m->total; x = end) {
    if(!miss_at(j, x, &end)) {
      have += end - x;
    }
  }
  for(int i = 0; i < SEQ_SLOTS; i++) {
    if(j->ck[i].used) {
      have += j->ck[i].got - j->ck[i].written;
    }
  }
  pthread_mutex_unlock(&seq_lock);
  return have;
}


static void seq_stop(job_t* j);

static void
job_leave(job_t* j, int what, const char* why) {
  for(int i = 0; i < CONNS; i++) {
    if(conns[i].job == j) {
      conn_drop(&conns[i]);
      memset(&conns[i], 0, sizeof(conns[i]));
    }
  }
  seq_stop(j);  // (its writer done before its map says how far it is)
  if(j->seq && j->sfd >= 0 && !fsync(j->sfd)) {
    j->synced = j->cursor;
  }
  save_map(j);
  const long long have = job_have(j);
  if(j->fd >= 0) {
    close(j->fd);
    j->fd = -1;
  }
  if(j->seq) {
    if(j->sfd >= 0) {
      close(j->sfd);
      j->sfd = -1;
    }
    seq_free(j);
  }
  j->state = J_LEFT;
  say("%s: left to the browser: %s (%lld of %lld bytes in)", j->map.name, why, have, j->map.total);
  tell(what, j->map.name);
}


// rename(), and when the two are on two mounts of one disk (/data is /user/data through a mount of its own:
// EXDEV), the same with both under /user, as the browser's rename_same_disk() does. Otherwise errno is EXDEV.
static int
rename_same_disk(const char* from, const char* to) {
  char a[1200], b[1200];

  if(!rename(from, to)) {
    return 0;
  }
  if(errno != EXDEV) {
    return -1;
  }
  snprintf(a, sizeof(a), "%s%s", strncmp(from, "/data/", 6) ? "" : "/user", from);
  snprintf(b, sizeof(b), "%s%s", strncmp(to, "/data/", 6) ? "" : "/user", to);
  if((strcmp(a, from) || strcmp(b, to)) && !rename(a, b)) {
    return 0;
  }
  errno = EXDEV;
  return -1;
}


// Every part is in: the file goes to its folder, as the browser's download_move() puts it.
static void
job_finish(job_t* j) {
  bg_map_t* m = &j->map;
  struct stat st;
  char to[1200];

  const int synced = !fsync(j->fd);
  const int whole = !fstat(j->fd, &st) && st.st_size == m->total;
  close(j->fd);
  j->fd = -1;
  if(!synced || !whole) {
    j->state = J_LEFT;
    save_map(j);
    say("%s: every part is in, but its file is %s: left to the browser", m->name,
        synced ? "not the size it should be" : "not synced");
    tell(T_LEFT, m->name);
    return;
  }
  if(!m->dir[0] || !bg_dir_allowed(m->dir, extra_root)) {  // its folder was still to be chosen: the browser does it
    j->state = J_LEFT;
    save_map(j);
    say("%s: all in (%lld bytes); its folder is the browser's to choose", m->name, m->total);
    tell(T_KEPT, m->name);
    return;
  }
  mkdirs(m->dir);
  if(!bg_unique_path(m->dir, m->name, to, sizeof(to), taken) || rename_same_disk(m->file, to)) {
    const int err = errno;
    j->state = J_LEFT;
    save_map(j);  // (with nothing missing: the browser moves it, copying it to another drive if it has to)
    say("%s: all in (%lld bytes), not moved into %s (%s): left to the browser", m->name, m->total, m->dir, strerror(err));
    tell(T_KEPT, m->name);
    return;
  }
  unlink(j->path);
  char near[640];
  snprintf(near, sizeof(near), "%s", m->file);
  char* slash = strrchr(near, '/');
  if(slash) {
    *slash = 0;
    if(ends_with(near, "/" BGDL_NEAR)) {
      rmdir(near);  // (only when it was the last file in it)
    }
  }
  j->state = J_DONE;
  say("%s: all in: %s (%lld bytes, %lld of them since the browser left)", m->name, to, m->total, m->total - j->had);
  tell(T_DONE, m->name);
}


// (seq) The rest of a read or a write, at its place.
static int
pread_all(int fd, char* to, long long n, long long at) {
  for(long long done = 0; done < n;) {
    const ssize_t r = pread(fd, to + done, (size_t)(n - done), (off_t)(at + done));
    if(r < 0 && errno == EINTR) {
      continue;
    }
    if(r <= 0) {
      if(!r) {
        errno = EIO;  // (shorter than its map says)
      }
      return 0;
    }
    done += r;
  }
  return 1;
}

static int
pwrite_all(int fd, const char* from, long long n, long long at) {
  for(long long done = 0; done < n;) {
    const ssize_t w = pwrite(fd, from + done, (size_t)(n - done), (off_t)(at + done));
    if(w < 0 && errno == EINTR) {
      continue;
    }
    if(w <= 0) {
      if(!w) {
        errno = EIO;
      }
      return 0;
    }
    done += w;
  }
  return 1;
}


// (seq) Its writer: the next bytes in order onto its drive, from its partial where it has them, from the chunk
// there otherwise (once that holds SEQ_STEP of them, or all of its own), synced now and then (save_map() says only
// what is), until it is all there (wdone), something goes wrong (wkind) or it is told to stop (seq_stop()).
static void*
seq_writer(void* arg) {
  job_t* j = (job_t*)arg;
  char* copy = (char*)malloc(SEQ_STEP);
  long long unsynced = 0;
  double synced_ms = now_ms();

  pthread_mutex_lock(&seq_lock);
  if(!copy) {
    j->wkind = T_DISK;
    snprintf(j->werr, sizeof(j->werr), "no memory for its writer");
  }
  while(copy && !j->wstop && !j->wkind && !j->wdone) {
    const long long at = j->cursor, total = j->map.total;
    long long end, n = 0;
    int fine = 1;
    if(at >= total) {  // all there: synced once more, and done
      pthread_mutex_unlock(&seq_lock);
      fine = !fsync(j->sfd);
      pthread_mutex_lock(&seq_lock);
      if(fine) {
        j->synced = total;
        j->wdone = 1;
      } else {
        j->wkind = T_DISK;
        snprintf(j->werr, sizeof(j->werr), "its file on its drive could not be synced (%s)", strerror(errno));
      }
      break;
    }
    if(!miss_at(j, at, &end)) {  // its partial has it
      n = end - at < SEQ_STEP ? end - at : SEQ_STEP;
      pthread_mutex_unlock(&seq_lock);
      const int read = pread_all(j->fd, copy, n, at);
      const int err = errno;
      fine = read && pwrite_all(j->sfd, copy, n, at);
      pthread_mutex_lock(&seq_lock);
      if(!fine) {
        j->wkind = read ? T_DISK : T_LEFT;
        snprintf(j->werr, sizeof(j->werr), read ? "its file on its drive could not be written (%s)"
                                                : "its partial could not be read (%s)", strerror(read ? errno : err));
        break;
      }
      j->cursor = at + n;
    } else {
      chunk_t* k = 0;
      for(int i = 0; i < SEQ_SLOTS && !k; i++) {
        k = j->ck[i].used && !j->ck[i].drained && j->ck[i].from + j->ck[i].written == at ? &j->ck[i] : 0;
      }
      const long long size = k ? k->to - k->from : 0, held = k ? k->got - k->written : 0;
      if(!k || (held < SEQ_STEP && k->got < size) || held <= 0) {  // nothing to write yet
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_nsec += 20 * 1000 * 1000;
        if(until.tv_nsec >= 1000000000) {
          until.tv_sec++;
          until.tv_nsec -= 1000000000;
        }
        pthread_cond_timedwait(&seq_wake, &seq_lock, &until);
        continue;
      }
      n = held < SEQ_STEP ? held : SEQ_STEP;
      const char* from = k->buf + k->written;
      pthread_mutex_unlock(&seq_lock);
      fine = pwrite_all(j->sfd, from, n, at);
      pthread_mutex_lock(&seq_lock);
      if(!fine) {
        j->wkind = T_DISK;
        snprintf(j->werr, sizeof(j->werr), "its file on its drive could not be written (%s)", strerror(errno));
        break;
      }
      k->written += n;
      j->cursor = at + n;
      if(k->written == size) {  // its memory back; its slot too once its connection is gone
        if(k->conn < 0) {
          free(k->buf);
          memset(k, 0, sizeof(*k));
          k->conn = -1;
        } else {
          k->drained = 1;
        }
      }
    }
    unsynced += n;
    if(unsynced >= SEQ_SYNC || (unsynced && now_ms() - synced_ms >= SEQ_SYNC_MS)) {
      const long long upto = j->cursor;
      pthread_mutex_unlock(&seq_lock);
      fine = !fsync(j->sfd);
      pthread_mutex_lock(&seq_lock);
      if(!fine) {
        j->wkind = T_DISK;
        snprintf(j->werr, sizeof(j->werr), "its file on its drive could not be synced (%s)", strerror(errno));
        break;
      }
      j->synced = upto > j->synced ? upto : j->synced;
      unsynced = 0;
      synced_ms = now_ms();
    }
  }
  pthread_mutex_unlock(&seq_lock);
  free(copy);
  return 0;
}


static int
seq_start(job_t* j) {
  j->wstop = j->wdone = j->wkind = 0;
  j->synced = j->cursor;
  j->wrun = !pthread_create(&j->writer, 0, seq_writer, j);
  return j->wrun;
}


// Its writer told to stop and waited for (what it was writing is written).
static void
seq_stop(job_t* j) {
  if(!j->wrun) {
    return;
  }
  pthread_mutex_lock(&seq_lock);
  j->wstop = 1;
  pthread_cond_broadcast(&seq_wake);
  pthread_mutex_unlock(&seq_lock);
  pthread_join(j->writer, 0);
  j->wrun = 0;
}


static void seq_finish(job_t* j);

// (seq, from the loop) What its writer says: all there (and no connection left), or what went wrong.
static void
seq_check(job_t* j) {
  char why[200];

  if(!j->seq || j->state != J_RUN) {
    return;
  }
  pthread_mutex_lock(&seq_lock);
  const int kind = j->wkind, done = j->wdone;
  snprintf(why, sizeof(why), "%s", j->werr);
  pthread_mutex_unlock(&seq_lock);
  if(kind) {
    job_leave(j, kind, why);
  } else if(done && !j->active) {
    seq_finish(j);
  }
}


// (seq) Every byte is on its drive: the file into its folder there, its partial and map gone.
static void
seq_finish(job_t* j) {
  bg_map_t* m = &j->map;
  struct stat st;
  char to[1200];

  seq_stop(j);
  const int synced = !fsync(j->sfd);
  const int whole = !fstat(j->sfd, &st) && st.st_size == m->total;
  close(j->sfd);
  j->sfd = -1;
  seq_free(j);
  if(!synced || !whole || !bg_unique_path(m->dir, m->name, to, sizeof(to), taken) || rename(j->seq_path, to)) {
    const int err = errno;
    j->state = J_LEFT;
    save_map(j);
    say("%s: all in on its drive (%s), but %s: left to the browser", m->name, j->seq_path,
        !synced ? "not synced" : !whole ? "not the size it should be" : strerror(err));
    tell(T_LEFT, m->name);
    return;
  }
  close(j->fd);
  j->fd = -1;
  unlink(m->file);
  unlink(j->path);
  char near[1200];
  snprintf(near, sizeof(near), "%s", j->seq_path);
  char* slash = strrchr(near, '/');
  if(slash) {
    *slash = 0;
    rmdir(near);  // (only when it was the last file in it)
  }
  j->state = J_DONE;
  say("%s: all in: %s (%lld bytes, written in order on its drive)", m->name, to, m->total);
  tell(T_DONE, m->name);
}


// (seq) Connections for the chunks: one whose connection ended first (the earliest), then new ones, in order.
static void
seq_pump(job_t* j) {
  const double now = now_ms();
  int started = 0;

  pthread_mutex_lock(&seq_lock);  // (its writer frees the chunks it is done with)
  while(j->state == J_RUN && j->active < j->limit && now >= j->hold_ms && !(j->trouble && (j->active || started))) {
    int pick = -1, free_one = -1;
    for(int i = 0; i < SEQ_SLOTS; i++) {
      const chunk_t* k = &j->ck[i];
      if(!k->used) {
        free_one = free_one < 0 ? i : free_one;
      } else if(k->conn < 0 && k->got < k->to - k->from && (pick < 0 || k->from < j->ck[pick].from)) {
        pick = i;
      }
    }
    if(pick < 0 && free_one >= 0 && j->next < j->map.total) {
      long long a = j->next, b;
      if(!miss_at(j, a, &b)) {  // its partial has it: the next missing byte
        a = b;
        if(a >= j->map.total || !miss_at(j, a, &b)) {
          j->next = j->map.total;
          break;
        }
      }
      if(b - a > seq_chunk) {
        b = a + seq_chunk;
      }
      chunk_t* k = &j->ck[free_one];
      memset(k, 0, sizeof(*k));
      k->buf = (char*)malloc((size_t)(b - a));
      if(!k->buf) {
        k->conn = -1;
        j->hold_ms = now + 5000;
        break;
      }
      k->from = a;
      k->to = b;
      k->conn = -1;
      k->used = 1;
      j->next = b;
      pick = free_one;
    }
    if(pick < 0) {
      break;
    }
    if(!conn_start(j, -1, pick)) {
      if(!j->active) {
        j->hold_ms = now + 5000;
      }
      break;
    }
    started++;
  }
  pthread_mutex_unlock(&seq_lock);
}


static void
conn_end(conn_t* c, CURLcode result) {
  job_t* j = c->job;
  const int ck = c->ck;
  bg_seg_t* s = ck < 0 ? &j->map.seg[c->seg] : 0;
  long code = 0;

  curl_easy_getinfo(c->e, CURLINFO_RESPONSE_CODE, &code);
  if(!c->checked && result == CURLE_OK) {  // a response with no body
    c->checked = 1;
    c->fine = response_fine(c);
  }
  const int capped = c->capped, fine = c->fine;
  int broke = c->broke;
  char why[120];
  snprintf(why, sizeof(why), "%s", c->why);
  if(!conn_drop(c) && !broke) {
    broke = 1;
    snprintf(why, sizeof(why), "%s", c->why);
  }
  memset(c, 0, sizeof(*c));
  const chunk_t* k = ck >= 0 ? &j->ck[ck] : 0;
  const long long from = k ? k->from : s->from, to = k ? k->to : s->to, got = k ? k->got : s->got;
  const int all = got >= to - from;
  if(broke) {
    job_leave(j, T_DISK, why);
    return;
  }
  if(!all) {
    const int hard = !fine && (code == 200 || code == 206 || code == 401 || code == 403 || code == 404 || code == 410
                               || code == 416);
    if((code == 429 || code == 503) && j->active > 0 && j->limit > j->active) {
      j->limit = j->active;
      say("%s: the server takes %d connection(s) at once", j->map.name, j->limit);
    }
    j->hard = hard ? j->hard + 1 : 0;
    trouble(j);
    say("%s: a connection ended at %lld of its part [%lld, %lld): %s", j->map.name, from + got, from, to,
        why[0] ? why : result != CURLE_OK ? curl_easy_strerror(result) : "the server closed it early");
  } else if(!capped && result != CURLE_OK) {
    say("%s: a part is in (%s after it)", j->map.name, curl_easy_strerror(result));
  }
  if(j->state != J_RUN || j->active) {
    return;
  }
  if(j->seq) {  // (all in: seq_advance() ends it)
    if(j->hard >= HARD_MOST) {
      job_leave(j, T_LEFT, "the server refuses it here (it may want the browser's cookies)");
    }
  } else if(bg_map_done(&j->map)) {
    job_finish(j);
  } else if(j->hard >= HARD_MOST) {
    job_leave(j, T_LEFT, "the server refuses it here (it may want the browser's cookies)");
  }
}


static void
pump(job_t* j) {
  const double now = now_ms();
  int started = 0;

  if(j->seq) {
    seq_pump(j);
    return;
  }
  while(j->state == J_RUN && j->active < j->limit && now >= j->hold_ms && !(j->trouble && (j->active || started))) {
    int si = bg_free_seg(&j->map);
    if(si < 0) {
      si = bg_split(&j->map, MIN_PIECE, CUT_ALIGN);
    }
    if(si < 0) {
      break;
    }
    if(!conn_start(j, si, -1)) {
      if(!j->active) {
        j->hold_ms = now + 5000;
      }
      break;
    }
    started++;
  }
}


// The browser takes its downloads back (or bgdl ends): every connection's bytes written, every map too.
static int
stop_all(void) {
  int saved = 0;

  for(int i = 0; i < CONNS; i++) {
    if(conns[i].job) {
      conn_drop(&conns[i]);
      memset(&conns[i], 0, sizeof(conns[i]));
    }
  }
  for(int i = 0; i < job_count; i++) {
    job_t* j = &jobs[i];
    if(j->state == J_RUN) {
      if(j->seq) {  // what it was writing written and synced, then its map
        seq_stop(j);
        if(j->sfd >= 0 && !fsync(j->sfd)) {
          j->synced = j->cursor;
        }
      }
      saved += save_map(j);
      const long long have = job_have(j);
      close(j->fd);
      j->fd = -1;
      if(j->seq) {
        close(j->sfd);
        j->sfd = -1;
        seq_free(j);
      }
      j->state = J_LEFT;
      say("%s: handed back with %lld of %lld bytes in", j->map.name, have, j->map.total);
    }
  }
  return saved;
}


static void
leave(int code) {
  if(multi) {
    curl_multi_cleanup(multi);
  }
  curl_global_cleanup();
  if(listen_fd >= 0) {
    close(listen_fd);
  }
  say("done (%d)", code);
  exit(code);
}


// One line from whoever connected to BGDL_PORT: "stop", "held" or "status".
static void
control(void) {
  const int s = accept(listen_fd, 0, 0);
  struct timeval wait = {2, 0};
  char line[64];
  size_t n = 0;

  if(s < 0) {
    return;
  }
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &wait, sizeof(wait));
  while(n < sizeof(line) - 1 && recv(s, line + n, 1, 0) == 1 && line[n] != '\n') {
    n++;
  }
  line[n] = 0;
  if(!strcmp(line, "stop")) {
    say("\"stop\": the browser takes its downloads back");
    const int saved = stop_all();
    char answer[32];
    const int k = snprintf(answer, sizeof(answer), "stopped %d\n", saved);
    if(send(s, answer, (size_t)k, 0) != k) {
      say("the answer did not go");
    }
    close(s);
    leave(0);
  }
  // The browser opens and leaves the running downloads to bgdl (bgdl.h): their maps and files, then "end"; the
  // screen says they go on. Nothing changes here.
  if(!strcmp(line, "held")) {
    static char text[JOBS * (sizeof(jobs[0].path) + sizeof(jobs[0].map.file) + 8) + 8];
    size_t at = 0;
    int held = 0;
    for(int i = 0; i < job_count; i++) {
      const job_t* j = &jobs[i];
      if(j->state == J_RUN) {
        at += (size_t)snprintf(text + at, sizeof(text) - at, "job %s\t%s\n", j->path, j->map.file);
        held++;
      }
    }
    at += (size_t)snprintf(text + at, sizeof(text) - at, "end\n");
    if(send(s, text, at, 0) != (ssize_t)at) {
      say("the answer to \"held\" did not go");
    }
    close(s);
    say("\"held\": the browser is open and leaves %d download(s) here", held);
    for(int i = 0; i < job_count; i++) {
      const job_t* j = &jobs[i];
      if(j->state == J_RUN) {
        const long long have = job_have(j);
        tell(T_STILL, j->map.name, j->map.total > 0 ? (int)(100 * have / j->map.total) : 0);
      }
    }
    return;
  }
  if(!strcmp(line, "status")) {
    char text[2048];
    size_t at = 0;
    for(int i = 0; i < job_count && at < sizeof(text) - 400; i++) {
      const job_t* j = &jobs[i];
      at += (size_t)snprintf(text + at, sizeof(text) - at, "%s\t%d\t%lld\t%lld\t%d\n", j->map.name, j->state,
                             job_have(j), j->map.total, j->active);
    }
    at += (size_t)snprintf(text + at, sizeof(text) - at, "end\n");
    if(send(s, text, at, 0) < 0) {
      say("the status did not go");
    }
  }
  close(s);
}


static int
alive(int pid) {
  return pid > 1 && (!kill(pid, 0) || errno == EPERM);
}


// The one bgdl: its port, taken for as long as it runs (one still leaving has it for a moment: tried again).
static int
take_port(int tries) {
  struct sockaddr_in at;
  const int yes = 1;

  for(int i = 0; i < tries; i++) {
    if(i) {
      usleep(LOOK_MS * 1000);
    }
    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if(listen_fd < 0) {
      return 0;
    }
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    memset(&at, 0, sizeof(at));
    at.sin_family = AF_INET;
    at.sin_port = htons((unsigned short)port);
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if(!bind(listen_fd, (struct sockaddr*)&at, sizeof(at)) && !listen(listen_fd, 4)) {
      fcntl(listen_fd, F_SETFL, fcntl(listen_fd, F_GETFL) | O_NONBLOCK);
      return 1;
    }
    close(listen_fd);
    listen_fd = -1;
  }
  return 0;
}


// A request is used only while fresh: the browser wrote it as it left.
static int
ask_fresh(const struct stat* st) {
  const time_t now = time(0);
  return now - st->st_mtime < BGDL_FRESH_S && st->st_mtime - now < 5;
}


// The port is taken, and the browser has just left with a fresh request: it left a bgdl running while it was open
// (main.cpp, bgdl_take_back(): "held"), and that one's downloads are in the request too, with the browser's own.
// It gives them back first ("stop": every map written), as it would to the browser, and leaves.
static void
take_over(void) {
  struct sockaddr_in to;
  struct timeval wait = {BGDL_STOP_MS / 1000, 0};
  char answer[64] = {0};
  size_t n = 0;
  const int s = socket(AF_INET, SOCK_STREAM, 0);

  if(s < 0) {
    return;
  }
  memset(&to, 0, sizeof(to));
  to.sin_family = AF_INET;
  to.sin_port = htons((unsigned short)port);
  to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &wait, sizeof(wait));
  if(!connect(s, (struct sockaddr*)&to, sizeof(to)) && send(s, "stop\n", 5, 0) == 5) {
    for(ssize_t r; n < sizeof(answer) - 1 && (r = recv(s, answer + n, sizeof(answer) - 1 - n, 0)) > 0;) {
      n += (size_t)r;
    }
  }
  close(s);
  answer[strcspn(answer, "\r\n")] = 0;
  say("a bgdl before was running, and the browser handed over again: it answered %s", answer[0] ? answer : "NOTHING");
}


static int
map_path_fine(const char* path) {
  const size_t n = strlen(partial_dir);
  return !strncmp(path, partial_dir, n) && path[n] == '/' && !strchr(path + n + 1, '/') && ends_with(path, ".map")
         && strlen(path) < sizeof(jobs[0].path);
}


static void
job_load(const char* path) {
  job_t* j = &jobs[job_count];
  struct stat st;
  const char* why = 0;

  memset(j, 0, sizeof(*j));
  j->fd = j->sfd = -1;
  char* text = read_text(path, 64 << 10);  // (the browser's own bound: multi_map_load())
  why = text ? bg_map_parse(&j->map, text, partial_dir, BGDL_NEAR) : "it could not be read";
  free(text);
  if(!why && j->map.dir[0] && !bg_dir_allowed(j->map.dir, extra_root)) {
    why = "its folder is not one a download may go to";
  }
  if(!why && (stat(j->map.file, &st) || !S_ISREG(st.st_mode))) {
    why = "its file is not there";
  }
  if(!why && (j->fd = open(j->map.file, O_RDWR)) < 0) {
    why = "its file could not be opened";
  }
  if(why) {
    say("map %s: left as it is: %s", path, why);
    memset(j, 0, sizeof(*j));
    return;
  }
  snprintf(j->path, sizeof(j->path), "%s", path);
  j->state = J_RUN;
  j->limit = WORKERS;
  j->had = j->said = j->map.total - bg_map_missing(&j->map);
  j->bytes_ms = j->said_ms = now_ms();
  say("%s: %lld of %lld bytes in, %d range(s) missing, into %s, %s", j->map.name, j->had, j->map.total, j->map.segs,
      j->map.dir[0] ? j->map.dir : "(its folder is still to be chosen)",
      j->map.cookie[0] ? "with the page's cookies" : "with no cookies");
  for(int i = 0; i < SEQ_SLOTS; i++) {
    j->ck[i].conn = -1;
  }
  job_count++;
}


// The room on the drive of path, in bytes (-1: not known).
static long long
room_at(const char* path) {
  struct statvfs v;
  return statvfs(path, &v) ? -1 : (long long)v.f_bavail * (long long)v.f_frsize;
}


// Is its folder on another drive than its partial (an external one), to be written in order there? On the PC's
// tests, BGDL_SEQ says so.
static int
seq_wanted(const job_t* j) {
  struct stat a, b;

  if(!j->map.dir[0]) {
    return 0;
  }
#ifdef BGDL_HOST
  if(getenv("BGDL_SEQ")) {
    return 1;
  }
#endif
  return !strncmp(j->map.dir, "/mnt/", 5) && !stat(j->map.dir, &a) && !fstat(j->fd, &b) && a.st_dev != b.st_dev;
}


// Once the browser is gone: each download written in order on its folder's drive when that is another one, and
// only when the drive it is written on has room for what it still needs (the console's drive filled: 2026-12-18).
static void
jobs_prepare(void) {
  for(int i = 0; i < job_count; i++) {
    job_t* j = &jobs[i];
    bg_map_t* m = &j->map;
    char why[200];
    if(j->state != J_RUN) {
      continue;
    }
    if(m->dir[0]) {
      mkdirs(m->dir);
    }
    if(!seq_wanted(j)) {
      char where[640];
      snprintf(where, sizeof(where), "%s", m->file);
      char* slash = strrchr(where, '/');
      if(slash) {
        *slash = 0;
      }
      const long long room = room_at(where), need = bg_map_missing(m);
      if(room >= 0 && room < need + ROOM_SPARE) {
        snprintf(why, sizeof(why), "not enough room for it (%lld MB free, %lld MB still to come)", room >> 20, need >> 20);
        job_leave(j, T_ROOM, why);
      }
      continue;
    }
    // "<dir>/.parcial/<N-T>.bgdl", from "N-T.part.multi"
    const char* base = strrchr(m->file, '/');
    base = base ? base + 1 : m->file;
    char near[600];
    snprintf(near, sizeof(near), "%s/" BGDL_NEAR, m->dir);
    mkdirs(near);
    snprintf(j->seq_path, sizeof(j->seq_path), "%s/%.*s.bgdl", near, (int)(strlen(base) - strlen(".part.multi")), base);
    long long at = m->seq ? m->seq_at : 0;
    j->sfd = open(j->seq_path, O_RDWR | O_CREAT, 0644);
    struct stat st;
    if(j->sfd >= 0 && !fstat(j->sfd, &st) && st.st_size < at) {
      say("%s: its file on its drive has %lld bytes, its map said %lld: from its start again", m->name,
          (long long)st.st_size, at);
      at = 0;
    }
    if(j->sfd < 0 || ftruncate(j->sfd, at)) {
      snprintf(why, sizeof(why), "its file on its drive could not be made (%s)", strerror(errno));
      if(j->sfd >= 0) {
        close(j->sfd);
        j->sfd = -1;
      }
      job_leave(j, T_DISK, why);
      continue;
    }
    const long long room = room_at(m->dir), need = m->total - at;
    j->seq = m->seq = 1;
    j->cursor = j->next = m->seq_at = at;
    if(room >= 0 && room < need + ROOM_SPARE) {
      snprintf(why, sizeof(why), "not enough room on its drive (%lld MB free, %lld MB still to write)", room >> 20,
               need >> 20);
      job_leave(j, T_ROOM, why);
      continue;
    }
    if(!seq_start(j)) {
      job_leave(j, T_DISK, "its writer could not start");
      continue;
    }
    j->had = j->said = job_have(j);  // (counted from where it is on its drive: the log's first rate)
    say("%s: written in order into %s, from %lld (%lld MB free there)", m->name, j->seq_path, at, room >> 20);
  }
}


// The request (bgdl.h), read once: used only while fresh, removed whatever it says.
static int
read_ask(int* ui, int* launcher) {
  char path[600], maps[JOBS][700];
  struct stat st;
  int count = 0, first = 1, ended = 0;

  snprintf(path, sizeof(path), "%s/" BGDL_ASK_NAME, data_dir);
  if(stat(path, &st)) {
    say("no request (%s): nothing to do", path);
    return 0;
  }
  const int fresh = ask_fresh(&st);
  char* text = read_text(path, 64 << 10);
  unlink(path);
  if(!text || !fresh) {
    say("a request that is %s: nothing done", text ? "old" : "not readable");
    free(text);
    return 0;
  }
  for(char* line = text; line && *line;) {
    char* next = strchr(line, '\n');
    if(next) {
      *next++ = 0;
    }
    if(first) {
      first = 0;
      if(strcmp(line, "bgdl 1")) {
        break;
      }
    } else if(!strncmp(line, "pids ", 5)) {
      sscanf(line + 5, "%d %d", ui, launcher);
    } else if(!strncmp(line, "lang ", 5)) {
      snprintf(lang, sizeof(lang), "%s", line + 5);
    } else if(!strncmp(line, "agent ", 6)) {
      snprintf(agent, sizeof(agent), "%s", line + 6);
    } else if(!strncmp(line, "map ", 4) && count < JOBS) {
      snprintf(maps[count++], sizeof(maps[0]), "%s", line + 4);
    } else if(!strcmp(line, "end")) {
      ended = 1;
      break;
    }
    line = next;
  }
  free(text);
  if(!ended) {
    say("a request that is not whole: nothing done");
    return 0;
  }
  for(int i = 0; i < count; i++) {
    if(map_path_fine(maps[i])) {
      job_load(maps[i]);
    } else {
      say("map %s: not one of the browser's: left as it is", maps[i]);
    }
  }
  return job_count;
}


static void
wait_control(int ms) {
  struct pollfd p = {listen_fd, POLLIN, 0};
  if(poll(&p, 1, ms) > 0 && (p.revents & POLLIN)) {
    control();
  }
}


static void
say_progress(void) {
  const double now = now_ms();
  for(int i = 0; i < job_count; i++) {
    job_t* j = &jobs[i];
    if(j->state != J_RUN) {
      continue;
    }
    const long long have = job_have(j);
    const double rate = now > j->said_ms ? (double)(have - j->said) / ((now - j->said_ms) / 1e3) : 0;
    say("%s: %lld of %lld bytes in (%.1f %%), %.2f MB/s, %d connection(s)", j->map.name, have, j->map.total,
        100.0 * (double)have / (double)j->map.total, rate / 1e6, j->active);
    j->said = have;
    j->said_ms = now;
  }
}


int
main(void) {
  char path[700];
  int ui = 0, launcher = 0;

  start_ms = now_ms();
  signal(SIGPIPE, SIG_IGN);
#ifdef BGDL_HOST
  if(getenv("BGDL_DATA")) {
    snprintf(data_dir, sizeof(data_dir), "%s", getenv("BGDL_DATA"));
    snprintf(extra_root, sizeof(extra_root), "%s", getenv("BGDL_DATA"));
  }
  if(getenv("BGDL_PORT")) {
    port = atoi(getenv("BGDL_PORT"));
  }
  if(getenv("BGDL_SEQ_CHUNK")) {  // (smaller pieces for the test's small file)
    seq_chunk = atoll(getenv("BGDL_SEQ_CHUNK"));
  }
#else
  snprintf(ca_bundle, sizeof(ca_bundle), "%s", CA_BUNDLE);
#endif
  snprintf(partial_dir, sizeof(partial_dir), "%s/partial", data_dir);
  snprintf(path, sizeof(path), "%s/" BGDL_LOG_NAME, data_dir);
  char before[720];
  snprintf(before, sizeof(before), "%s.1", path);
  rename(path, before);
  log_fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
#ifndef BGDL_HOST
  if(log_fd >= 0) {  // (the payload loader's socket is gone: nothing goes there)
    dup2(log_fd, 1);
    dup2(log_fd, 2);
  }
  {  // below the other threads (a bigger number is a lower priority: FIFO, as the browser's copies)
    struct sched_param param;
    int policy;
    if(!pthread_getschedparam(pthread_self(), &policy, &param)) {
      param.sched_priority = 760;
      pthread_setschedparam(pthread_self(), policy, &param);
    }
  }
#endif
  say("bgdl %s, pid %d", __DATE__, (int)getpid());
  struct stat st;
  snprintf(path, sizeof(path), "%s/" BGDL_ASK_NAME, data_dir);
  if(!take_port(1) && !stat(path, &st) && ask_fresh(&st)) {
    take_over();
  }
  if(listen_fd < 0 && !take_port(50)) {
    say("port %d is taken (another bgdl?): nothing done", port);
    return 1;
  }
  if(curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK || !(multi = curl_multi_init())) {
    say("libcurl could not start: nothing done");
    leave(1);
  }
  curl_multi_setopt(multi, CURLMOPT_PIPELINING, (long)CURLPIPE_NOTHING);  // never two parts on one connection
  if(!read_ask(&ui, &launcher)) {
    leave(0);
  }

  const double from = now_ms();
  while((alive(ui) || alive(launcher)) && now_ms() - from < WAIT_MS) {
    wait_control(LOOK_MS);
  }
  if(alive(ui) || alive(launcher)) {
    say("the browser (%d, %d) is still there after %d s: its downloads are left to it", ui, launcher, WAIT_MS / 1000);
    for(int i = 0; i < job_count; i++) {
      close(jobs[i].fd);
    }
    leave(1);
  }
  jobs_prepare();
  int going = 0;
  for(int i = 0; i < job_count; i++) {
    going += jobs[i].state == J_RUN;
  }
  say("the browser's processes are gone: %d download(s) go on", going);
  if(going) {
    tell(T_START, going);
  }

  double saved_ms = now_ms(), said_ms = now_ms();
  for(;;) {
    int running = 0, seq = 0;
    for(int i = 0; i < job_count; i++) {
      job_t* j = &jobs[i];
      if(j->state == J_RUN && !j->seq && !j->active && bg_map_done(&j->map)) {
        job_finish(j);
      }
      seq_check(j);
      seq = seq || (j->seq && j->state == J_RUN);
      if(j->state == J_RUN) {
        pump(j);
        running++;
      }
    }
    if(!running) {
      break;
    }
    struct curl_waitfd extra = {listen_fd, CURL_WAIT_POLLIN, 0};
    int ready = 0;
    curl_multi_poll(multi, &extra, 1, seq ? 100 : 1000, &ready);  // (a writer frees chunks: their slots soon)
    if(extra.revents & CURL_WAIT_POLLIN) {
      control();
    }
    int still = 0;
    curl_multi_perform(multi, &still);
    CURLMsg* msg;
    int left;
    while((msg = curl_multi_info_read(multi, &left))) {
      if(msg->msg == CURLMSG_DONE) {
        char* own = 0;
        curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, &own);
        conn_t* c = (conn_t*)own;
        if(c && c->job) {
          conn_end(c, msg->data.result);
        }
      }
    }
    const double now = now_ms();
    if(now - saved_ms >= SAVE_MS) {
      saved_ms = now;
      for(int i = 0; i < job_count; i++) {
        if(jobs[i].state == J_RUN) {
          save_map(&jobs[i]);
        }
      }
    }
    if(now - said_ms >= SAY_MS) {
      said_ms = now;
      say_progress();
    }
  }
  leave(0);
  return 0;
}
