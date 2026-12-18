/* Copyright (C) 2026 BrowserPS5 contributors. GPL-3.0-or-later.

   See bgmap.h. */
#include "bgmap.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int
ends_with(const char* s, const char* end) {
  const size_t n = strlen(s), m = strlen(end);
  return n >= m && !strcmp(s + n - m, end);
}

// The value of one of the map's lines into out (whole, or the map is refused).
static int
take(char* out, size_t size, const char* value) {
  const size_t n = strlen(value);
  if(n >= size) {
    return 0;
  }
  memcpy(out, value, n + 1);
  return 1;
}

const char*
bg_map_parse(bg_map_t* m, const char* text, const char* partial_dir, const char* near) {
  size_t head = 0;
  int ended = 0, fine = 1;
  long long missing = 0;
  char line[4200];

  memset(m, 0, sizeof(*m));
  for(const char* at = text; at && *at;) {
    const char* next = strchr(at, '\n');
    const size_t n = next ? (size_t)(next - at) : strlen(at);
    if(n >= sizeof(line)) {
      return "a line is too long";
    }
    memcpy(line, at, n);
    line[n] = 0;
    at = next ? next + 1 : 0;
    if(ended || !n) {
      continue;
    }
    char* space = strchr(line, ' ');
    char* value = line + n;
    if(space) {
      *space = 0;
      value = space + 1;
    }
    if(!strcmp(line, "miss")) {
      bg_seg_t* s = &m->seg[m->segs < BG_SEGS ? m->segs : 0];
      long long from, to;
      if(m->segs < BG_SEGS && sscanf(value, "%lld %lld", &from, &to) == 2 && from >= 0 && from < to && to <= BG_MOST) {
        s->from = s->reach = from;
        s->to = to;
        s->conn = -1;
        missing += to - from;
        m->segs++;
      } else {
        fine = 0;
      }
      continue;
    }
    if(!strcmp(line, "end")) {
      ended = 1;
      continue;
    }
    if(!strcmp(line, "have") || !strcmp(line, "bg")) {  // (written again from the parts)
      continue;
    }
    if(!strcmp(line, "seq")) {  // (written again: bg_map_text())
      char* rest = 0;
      m->seq_at = strtoll(value, &rest, 10);
      m->seq = 1;
      fine = fine && rest != value && !*rest && m->seq_at >= 0;
      continue;
    }
    if(!strcmp(line, "total")) {
      char* rest = 0;
      m->total = strtoll(value, &rest, 10);
      fine = fine && rest != value && !*rest;
    } else if(!strcmp(line, "file")) {
      fine = fine && take(m->file, sizeof(m->file), value);
    } else if(!strcmp(line, "url")) {
      fine = fine && take(m->url, sizeof(m->url), value);
    } else if(!strcmp(line, "name")) {
      fine = fine && take(m->name, sizeof(m->name), value);
    } else if(!strcmp(line, "dir")) {
      fine = fine && take(m->dir, sizeof(m->dir), value);
    } else if(!strcmp(line, "cookie")) {  // (no line breaks: it goes into a request's header as it is)
      fine = fine && !strchr(value, '\r') && take(m->cookie, sizeof(m->cookie), value);
    }
    if(space) {  // the line as it was
      *space = ' ';
    }
    if(head + n + 2 > sizeof(m->head)) {
      return "its lines are too long";
    }
    memcpy(m->head + head, line, n);
    head += n;
    m->head[head++] = '\n';
    m->head[head] = 0;
  }
  if(!fine) {
    return "a line is not right";
  }
  if(!ended) {
    return "it is not whole";
  }
  if(m->total <= 0 || m->total > BG_MOST || missing > m->total || m->seq_at > m->total) {
    return "its size is not right";
  }
  for(int i = 0; i < m->segs; i++) {
    if(m->seg[i].to > m->total) {
      return "a part is past its end";
    }
  }
  if(strncmp(m->url, "http://", 7) && strncmp(m->url, "https://", 8)) {
    return "its address is not the web's";
  }
  if(!ends_with(m->file, ".part.multi") || strstr(m->file, "/../") || strstr(m->file, "/./")) {
    return "its file is not a partial's";
  }
  char near_part[64];
  snprintf(near_part, sizeof(near_part), "/%s/", near);
  const size_t dn = strlen(partial_dir);
  const int in_partial = !strncmp(m->file, partial_dir, dn) && m->file[dn] == '/' && !strchr(m->file + dn + 1, '/');
  if(!in_partial && !strstr(m->file, near_part)) {
    return "its file is not in a partials' folder";
  }
  if(!m->name[0] || strchr(m->name, '/') || !strcmp(m->name, ".") || !strcmp(m->name, "..")) {
    return "its name is not a file's";
  }
  return 0;
}

size_t
bg_map_text(const bg_map_t* m, char* out, size_t size) {
  size_t n = 0;
  long long missing = 0;
  long long from[BG_SEGS] = {0}, to[BG_SEGS] = {0};
  int count = 0;

  int w = snprintf(out, size, "%sbg 1\n", m->head);
  if(w < 0 || (size_t)w >= size) {
    return 0;
  }
  n = (size_t)w;
  if(m->seq) {
    w = snprintf(out + n, size - n, "seq %lld\n", m->seq_at);
    if(w < 0 || (size_t)w >= size - n) {
      return 0;
    }
    n += (size_t)w;
  }
  // What is missing of each part, in order, the ranges that touch made one (a part cut in two is one again).
  for(int i = 0; i < m->segs; i++) {
    const bg_seg_t* s = &m->seg[i];
    const long long all = s->to - s->from;
    const long long got = s->got > all ? all : s->got;
    if(got < all) {
      int k = count++;
      for(; k > 0 && from[k - 1] > s->from + got; k--) {
        from[k] = from[k - 1];
        to[k] = to[k - 1];
      }
      from[k] = s->from + got;
      to[k] = s->to;
    }
  }
  for(int i = 0; i < count;) {
    const long long a = from[i];
    long long b = to[i];
    for(i++; i < count && from[i] <= b; i++) {
      b = to[i] > b ? to[i] : b;
    }
    w = snprintf(out + n, size - n, "miss %lld %lld\n", a, b);
    if(w < 0 || (size_t)w >= size - n) {
      return 0;
    }
    n += (size_t)w;
    missing += b - a;
  }
  w = snprintf(out + n, size - n, "have %lld\nend\n", m->total - missing);
  if(w < 0 || (size_t)w >= size - n) {
    return 0;
  }
  return n + (size_t)w;
}

long long
bg_map_missing(const bg_map_t* m) {
  long long missing = 0;
  for(int i = 0; i < m->segs; i++) {
    const long long all = m->seg[i].to - m->seg[i].from;
    missing += m->seg[i].got < all ? all - m->seg[i].got : 0;
  }
  return missing;
}

int
bg_map_done(const bg_map_t* m) {
  return bg_map_missing(m) == 0;
}

int
bg_free_seg(const bg_map_t* m) {
  for(int i = 0; i < m->segs; i++) {
    if(m->seg[i].conn < 0 && m->seg[i].got < m->seg[i].to - m->seg[i].from) {
      return i;
    }
  }
  return -1;
}

int
bg_split(bg_map_t* m, long long min_piece, long long align) {
  int best = -1;
  long long most = 0;

  if(m->segs >= BG_SEGS || align <= 0) {
    return -1;
  }
  for(int i = 0; i < m->segs; i++) {
    const bg_seg_t* s = &m->seg[i];
    const long long left = s->to - s->reach;
    if(s->conn >= 0 && left > most) {
      most = left;
      best = i;
    }
  }
  if(best < 0) {
    return -1;
  }
  bg_seg_t* s = &m->seg[best];
  long long cut = s->reach + most / 2;
  cut = (cut + align - 1) / align * align;
  if(cut - s->reach < min_piece || s->to - cut < min_piece) {
    return -1;
  }
  bg_seg_t* piece = &m->seg[m->segs];
  memset(piece, 0, sizeof(*piece));
  piece->from = piece->reach = cut;
  piece->to = s->to;
  piece->conn = -1;
  s->to = cut;
  return m->segs++;
}

int
bg_dir_allowed(const char* path, const char* extra_root) {
  static const char* const roots[] = {"/data", "/mnt/usb", "/mnt/ext", 0};

  if(path[0] != '/' || strstr(path, "/../") || strstr(path, "/./") || strstr(path, "//")) {
    return 0;
  }
  const size_t n = strlen(path);
  if(n >= 3 && !strcmp(path + n - 3, "/..")) {
    return 0;
  }
  if(extra_root && extra_root[0]) {
    const size_t r = strlen(extra_root);
    if(!strncmp(path, extra_root, r) && (!path[r] || path[r] == '/')) {
      return 1;
    }
  }
  for(int i = 0; roots[i]; i++) {
    const size_t r = strlen(roots[i]);
    if(!strncmp(path, roots[i], r)) {
      const char* rest = path + r;
      if(r > 5 && *rest >= '0' && *rest <= '9') {  // /mnt/usb0, /mnt/ext1
        rest++;
      } else if(r > 5) {
        continue;
      }
      if(!*rest || *rest == '/') {
        return 1;
      }
    }
  }
  return 0;
}

int
bg_unique_path(const char* dir, const char* name, char* out, size_t size, int (*taken)(const char* path)) {
  int w = snprintf(out, size, "%s/%s", dir, name);
  if(w < 0 || (size_t)w >= size) {
    return 0;
  }
  if(!taken(out)) {
    return 1;
  }
  const char* dot = strrchr(name, '.');
  if(!dot || dot == name) {
    dot = name + strlen(name);
  }
  for(int i = 2; i < 1000; i++) {
    w = snprintf(out, size, "%s/%.*s (%d)%s", dir, (int)(dot - name), name, i, dot);
    if(w < 0 || (size_t)w >= size) {
      return 0;
    }
    if(!taken(out)) {
      return 1;
    }
  }
  return 0;
}
