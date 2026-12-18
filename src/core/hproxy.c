#include "core/hproxy.h"
#include "core/net.h"
#include "core/sbdts.h"
#include "platform/plat.h"
#include "platform/mem.h"
#include <SDL2/SDL.h>
#include <dlfcn.h>
#include <time.h>
#include <sys/resource.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <pthread.h>
#include <unistd.h>
#include <math.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <poll.h>
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

/* the streams behind local addresses: a few at a time is plenty (the one playing, the next episode's) */
#define NENT 8
typedef struct { unsigned id; char url[4096], req[512], resp[256]; const HpTapOps *tap; void *tapUd; char fin[4096]; int own, lastSt, lastBad, lastOkSt, resumes; long long totalBytes; double mbps; Uint32 lastByteAt; } Ent; /* tap: the TV's own bytes looked at as they pass (hproxy_tap_url); fin: where its address led last (redirects), asked straight next time */
static Ent ents[NENT]; static int entAt; static unsigned nextId = 1;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static int paceN; static double paceLen, paceWall, paceRead; /* (under mu) */
void hls_conv_pace(int *made, double *len, double *wall, double *reading) { pthread_mutex_lock(&mu); *made = paceN; *len = paceLen; *wall = paceWall; *reading = paceRead; pthread_mutex_unlock(&mu); }
static int lsock = -1, port;

static int send_all(int fd, const void *p, size_t n) { const char *c = p; while (n) { ssize_t k = send(fd, c, n, MSG_NOSIGNAL); if (k <= 0) return 0; c += k; n -= (size_t)k; } return 1; }
/* one answer's head, kept until its end so it is sent once, for the last hop (redirects are followed here) */
typedef struct { int fd, head, sent, status, failed; char hdr[2048]; size_t hl; const Ent *e; unsigned entId;
  int pl, sniff, maybeBad, badPage, clientClosed, resuming, resOk, locTrunc; char base[4096]; unsigned char *buf; size_t bl, bc; char pend[3072]; int pendN;
  int viaFin, retry; long long at, end, cl, resAt, winBytes; Uint32 reqT0, winT0; void *tapSt; unsigned tapId; } Conn; /* at: the file offset of the next byte to the TV; end: expected exclusive end offset (-1 unknown); tapSt: its tap's state (NULL none) */
/* pl: an HLS playlist, kept whole to be rewritten; base: its address after redirects; sniff: its first bytes awaited
   (a playlist by its content though not by its address or type), its head (pend) held until they tell */
/* an address another one points to (a playlist's line, a redirect): absolute, from the root, or beside it */
static void url_resolve(const char *base, const char *ref, char *out, size_t cap) {
  if (strstr(ref, "://")) { snprintf(out, cap, "%s", ref); return; }
  const char *sch = strstr(base, "://"); if (!sch) { snprintf(out, cap, "%s", ref); return; }
  if (ref[0] == '/' && ref[1] == '/') { snprintf(out, cap, "%.*s%s", (int)(sch - base + 1), base, ref); return; }
  const char *host = sch + 3, *path = strchr(host, '/'); if (!path) path = host + strlen(host);
  if (ref[0] == '/') { snprintf(out, cap, "%.*s%s", (int)(path - base), base, ref); return; }
  const char *q = strpbrk(path, "?#"), *end = q ? q : path + strlen(path), *sl = end; while (sl > path && sl[-1] != '/') sl--;
  snprintf(out, cap, "%.*s%s", (int)(sl - base), base, ref);
}
static void pct_enc(const char *s, char *out, size_t cap) { size_t o = 0; static const char *H = "0123456789ABCDEF";
  for (; *s && o + 4 < cap; s++) { unsigned char c = (unsigned char)*s; if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("-_.~", c)) out[o++] = (char)c; else { out[o++] = '%'; out[o++] = H[c >> 4]; out[o++] = H[c & 15]; } } out[o] = 0; }
static void pct_dec(const char *s, char *out, size_t cap) { size_t o = 0; for (; *s && o + 1 < cap; s++) { if (*s == '%' && s[1] && s[2]) { char h[3] = { s[1], s[2], 0 }; out[o++] = (char)strtol(h, NULL, 16); s += 2; } else out[o++] = *s; } out[o] = 0; }
static int looks_playlist(const char *url) { const char *q = strpbrk(url, "?#"); size_t n = q ? (size_t)(q - url) : strlen(url); return (n > 5 && !strncasecmp(url + n - 5, ".m3u8", 5)) || (n > 4 && !strncasecmp(url + n - 4, ".m3u", 4)); }
/* the start of a playlist (after a byte order mark): 1 yes, 0 no, -1 too few bytes yet */
static int m3u_start(const unsigned char *b, size_t n) { size_t o = n >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF ? 3 : 0;
  if (n - o < 7) return n && memcmp(b + o, "#EXTM3U", n - o) ? 0 : -1; return !memcmp(b + o, "#EXTM3U", 7); }
static int buf_add(Conn *c, const unsigned char *p, size_t n) {
  if (c->bl + n + 1 > c->bc) { size_t nc = (c->bl + n + 1) * 2; unsigned char *nb = realloc(c->buf, nc); if (!nb) return 0; c->buf = nb; c->bc = nc; }
  memcpy(c->buf + c->bl, p, n); c->bl += n; c->buf[c->bl] = 0; return 1; }
static void tap_feed(Conn *c, const unsigned char *p, size_t n) { if (!n) return;
  if (c->tapId) { pthread_mutex_lock(&mu); for (int i = 0; i < NENT; i++) if (ents[i].id == c->tapId && ents[i].tap) c->tapSt = ents[i].tap->open(ents[i].tapUd, c->at); pthread_mutex_unlock(&mu); c->tapId = 0; } /* (at its first byte, where the answer says it starts; a tap let go meanwhile is not opened) */
  if (c->tapSt) c->e->tap->feed(c->tapSt, p, (long)n); }
static int client_gone(int fd) {
  struct pollfd pf = { fd, POLLIN | POLLERR | POLLHUP, 0 };
  if (poll(&pf, 1, 0) <= 0) return 0;
  if (pf.revents & (POLLERR | POLLHUP)) return 1;
  if (pf.revents & POLLIN) { char b; ssize_t r = recv(fd, &b, 1, MSG_PEEK | MSG_DONTWAIT); if (r == 0) return 1; }
  return 0;
}
/* the held head and what came so far, sent as they are: not a playlist after all */
static void stat_bytes(Conn *c, size_t n) {
  if (!n || !c->entId) return;
  Uint32 now = SDL_GetTicks();
  if (!c->winT0) c->winT0 = now;
  c->winBytes += (long long)n;
  Uint32 dt = now - c->winT0;
  if (dt >= 400 || c->winBytes >= (256 << 10)) {
    double inst = dt > 10 ? (double)c->winBytes * 8.0 / ((double)dt * 1000.0) : 0.0;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < NENT; i++) if (ents[i].id == c->entId) {
      ents[i].totalBytes += c->winBytes;
      ents[i].lastByteAt = now;
      if (c->status >= 200 && c->status < 300) ents[i].lastOkSt = c->status;
      if (inst > 0.01) ents[i].mbps = ents[i].mbps > 0.01 ? ents[i].mbps * 0.65 + inst * 0.35 : inst;
      break;
    }
    pthread_mutex_unlock(&mu);
    c->winBytes = 0; c->winT0 = now;
  }
}
static int sniff_pass(Conn *c) { c->sniff = 0; c->sent = 1; int ok = send_all(c->fd, c->pend, (size_t)c->pendN) && (!c->bl || send_all(c->fd, c->buf, c->bl)); if (ok) { tap_feed(c, c->buf, c->bl); c->at += (long long)c->bl; stat_bytes(c, c->bl); } else { c->clientClosed = 1; c->failed = 1; } c->bl = 0; return ok; }
static const char *const PASS[] = { "content-type:", "content-length:", "content-range:", "accept-ranges:", "last-modified:", "etag:", NULL };
static int overridden(const Ent *e, const char *line) { /* the addon's response headers win over the server's */
  const char *c = strchr(line, ':'); if (!c) return 0; size_t n = (size_t)(c - line);
  for (const char *p = e->resp; *p; ) { const char *nl = strchr(p, '\n'); const char *pc = strchr(p, ':'); if (pc && (!nl || pc < nl) && (size_t)(pc - p) == n && !strncasecmp(p, line, n)) return 1; if (!nl) break; p = nl + 1; }
  return 0;
}
/* binary video magic / non-ASCII check for servers that mislabel .mkv/.mp4 as text/plain */
static int looks_text_err(const unsigned char *b, size_t n) {
  if (!n) return 1;
  if (n >= 4 && b[0] == 0x1A && b[1] == 0x45 && b[2] == 0xDF && b[3] == 0xA3) return 0; /* EBML / MKV */
  if (n >= 8 && !memcmp(b + 4, "ftyp", 4)) return 0; /* MP4 / MOV */
  if (b[0] == 0x47 && (n < 189 || b[188] == 0x47)) return 0; /* MPEG-TS */
  if (n >= 4 && (!memcmp(b, "OggS", 4) || !memcmp(b, "RIFF", 4) || !memcmp(b, "FLV", 3))) return 0;
  size_t lim = n < 64 ? n : 64;
  for (size_t i = 0; i < lim; i++) if (b[i] < 0x09 || (b[i] >= 0x0E && b[i] < 0x20)) return 0; /* binary data */
  return 1;
}
static int bad_body_hdr(const char *h, int status, int *maybePlain) { /* an HTML/JSON/XML/empty answer where the video should be (a proxy's limit/error page): not the film */
  *maybePlain = 0; int hasRange = 0, zeroLen = 0;
  for (const char *p = h; p && *p; ) { const char *e = strstr(p, "\r\n"); size_t l = e ? (size_t)(e - p) : strlen(p);
    if (l > 13 && !strncasecmp(p, "content-type:", 13)) { const char *v = p + 13; size_t vl = l - 13; while (vl && (*v == ' ' || *v == '\t')) { v++; vl--; }
      if ((vl >= 9 && !strncasecmp(v, "text/html", 9)) || (vl >= 16 && !strncasecmp(v, "application/json", 16)) || (vl >= 15 && !strncasecmp(v, "application/xml", 15))) return 1;
      if (vl >= 10 && !strncasecmp(v, "text/plain", 10)) *maybePlain = 1; }
    if (l > 14 && !strncasecmp(p, "content-range:", 14)) hasRange = 1;
    if (l > 15 && !strncasecmp(p, "content-length:", 15)) { const char *v = p + 15; while (*v == ' ' || *v == '\t') v++; if (*v == '0' && (v[1] == '\r' || v[1] == '\n' || v[1] == 0)) zeroLen = 1; }
    if (!e) break; p = e + 2; }
  return zeroLen && status == 200 && !hasRange; }
static void on_hdr(const char *line, void *ud) {
  Conn *c = ud;
  if (c->resuming) {
    if (c->resOk || c->failed) return;
    int code; if (sscanf(line, "HTTP/%*s %d", &code) == 1) { c->status = code; c->at = -1; return; }
    if (!strncasecmp(line, "content-range:", 14)) { long long a; if (sscanf(line + 14, " bytes %lld-", &a) == 1 && a >= 0) c->at = a; }
    if (line[0] == '\r' || line[0] == '\n') {
      if (c->status < 200 || (c->status >= 300 && c->status < 400)) return;
      if (c->status == 206 && c->at == c->resAt) c->resOk = 1;
      else c->failed = 1;
    }
    return;
  }
  if (c->sent || c->sniff) return;
  int code; if (sscanf(line, "HTTP/%*s %d", &code) == 1) { c->status = code; c->hl = 0; c->end = -1; c->cl = -1; return; } /* a new hop */
  if (!strncasecmp(line, "location:", 9)) { char loc[4096], nb[4096]; const char *v = line + 9; while (*v == ' ') v++; size_t ll = strcspn(v, "\r\n"); if (ll >= sizeof loc - 8 || strlen(line) >= 4090) c->locTrunc = 1; snprintf(loc, sizeof loc, "%.*s", (int)(ll < sizeof loc - 1 ? ll : sizeof loc - 1), v); url_resolve(c->base, loc, nb, sizeof nb); snprintf(c->base, sizeof c->base, "%s", nb); } /* where the playlist really is: its own lines are beside it */
  if (!strncasecmp(line, "content-range:", 14)) { long long a = -1, b = -1; if (sscanf(line + 14, " bytes %lld-%lld", &a, &b) >= 1 && a >= 0) { c->at = a; if (b >= a) c->end = b + 1; } } /* (the TV's tap & mid-stream resume: where these bytes sit in the file) */
  if (!strncasecmp(line, "content-length:", 15)) { long long cl = atoll(line + 15); if (cl > 0) c->cl = cl; }
  if (line[0] == '\r' || line[0] == '\n') { if (c->status < 200 || (c->status >= 300 && c->status < 400)) return; /* the end of a redirect's head */
    if (c->viaFin && c->status >= 400) { c->retry = 1; c->sent = 1; c->failed = 1; return; } /* (the address it led to last no longer answers: asked again from the start, nothing sent yet) */
    if (c->status == 200) { c->at = 0; c->end = c->cl > 0 ? c->cl : -1; } /* (the whole file, whatever was asked) */
    else if (c->end < 0 && c->cl > 0) c->end = c->at + c->cl;
    if (c->status < 300 && !c->head && (c->pl || strcasestr(c->hdr, "mpegurl") || strcasestr(c->e->resp, "mpegurl"))) { c->pl = 1; c->sent = 1; return; } /* a playlist (by its address or its type): kept whole, rewritten, sent after */
    int maybePlain = 0;
    if (c->status < 300 && !c->head && bad_body_hdr(c->hdr, c->status, &maybePlain)) {
      if (c->viaFin) { c->retry = 1; c->sent = 1; c->failed = 1; return; }
      fprintf(stderr, "[hproxy] a non-video answer (a proxy's error or limit page): not passed to the TV\n"); c->badPage = 1; c->failed = 1; return; }
    c->maybeBad = maybePlain;
    const char *reason = c->status == 206 ? "Partial Content" : c->status < 300 ? "OK" : "Error";
    char head[3072]; int k = snprintf(head, sizeof head, "HTTP/1.1 %d %s\r\n%.*s", c->status, reason, (int)c->hl, c->hdr);
    for (const char *p = c->e->resp; *p && k < (int)sizeof head - 4; ) { const char *nl = strchr(p, '\n'); size_t l = nl ? (size_t)(nl - p) : strlen(p); k += snprintf(head + k, sizeof head - k, "%.*s\r\n", (int)l, p); if (!nl) break; p = nl + 1; }
    k += snprintf(head + k, sizeof head - k, "Connection: close\r\n\r\n");
    k = k < (int)sizeof head ? k : (int)sizeof head - 1;
    if (c->status < 300 && !c->head) { memcpy(c->pend, head, (size_t)k); c->pendN = k; c->sniff = 1; return; } /* its first bytes decide (nothing sent to TV yet) */
    c->sent = 1; if (!send_all(c->fd, head, (size_t)k)) { c->clientClosed = 1; c->failed = 1; } return; }
  for (int i = 0; PASS[i]; i++) if (!strncasecmp(line, PASS[i], strlen(PASS[i])) && !overridden(c->e, line)) { size_t l = strlen(line); if (c->hl + l < sizeof c->hdr) { memcpy(c->hdr + c->hl, line, l); c->hl += l; } }
}
static int on_body(const unsigned char *p, size_t n, void *ud) { Conn *c = ud; if (c->failed) return 0;
  if (!p) {
    if (client_gone(c->fd)) { c->clientClosed = 1; c->failed = 1; return 0; } /* TV abandoned this request: stop upstream immediately */
    if (c->resuming && !c->resOk && SDL_GetTicks() - c->reqT0 > 15000) { c->failed = 1; return 0; }
    if (!c->resuming && !c->sent && !c->sniff && SDL_GetTicks() - c->reqT0 > 25000) { c->failed = 1; return 0; } /* TTFB wait cap */
    return 1; }
  if (c->resuming) { if (!c->resOk) return 0; if (!send_all(c->fd, p, n)) { c->clientClosed = 1; c->failed = 1; return 0; } tap_feed(c, p, n); c->at += (long long)n; stat_bytes(c, n); return 1; }
  if (!c->sent && !c->sniff) return 1;
  if (c->sniff) { if (!buf_add(c, p, n)) { c->failed = 1; return 0; } int m = m3u_start(c->buf, c->bl); if (m < 0) return 1;
    if (m) { c->sniff = 0; c->pl = 1; c->sent = 1; return 1; }
    if (c->maybeBad) { if (c->bl < 16) return 1; if (looks_text_err(c->buf, c->bl)) { c->sniff = 0; c->badPage = 1; if (c->viaFin) c->retry = 1; c->failed = 1; fprintf(stderr, "[hproxy] text/plain error body rejected\n"); return 0; } c->maybeBad = 0; }
    return sniff_pass(c); } /* a playlist by its first line: kept whole as one */
  if (c->pl) { if (c->bl + n > 8u << 20) { c->failed = 1; return 0; } /* (a playlist is a few KB; 8 MB is not one) */
    if (!buf_add(c, p, n)) { c->failed = 1; return 0; } return 1; }
  if (!send_all(c->fd, p, n)) { c->clientClosed = 1; c->failed = 1; return 0; } tap_feed(c, p, n); c->at += (long long)n; stat_bytes(c, n); return 1; }
/* an HLS playlist through here: every address in it (variants, segments, keys, init sections, audio and subtitle
   renditions) made one of ours, so each is fetched with the stream's headers too. Before, the playlist came through
   with them and everything it named went straight to its server without: a stream whose server checks them played
   for some channels and not others */
static void send_playlist(Conn *c, unsigned id) {
  size_t cap = c->bl * 3 + 65536, o = 0; char *out = malloc(cap); int oom = !out;
  char abs[4096], enc[12300];
  #define PUT(s, n) do { size_t _n = (n); if (!oom) { if (o + _n >= cap) { size_t _nc = cap; while (_nc <= o + _n && _nc < (16u << 20)) _nc *= 2; if (_nc <= o + _n) { oom = 1; } else { char *_nb = realloc(out, _nc); if (!_nb) oom = 1; else { out = _nb; cap = _nc; } } } if (!oom) { memcpy(out + o, (s), _n); o += _n; } } } while (0)
  #define OURS(u) do { url_resolve(c->base, (u), abs, sizeof abs); pct_enc(abs, enc, sizeof enc); char _p[64]; int _k = snprintf(_p, sizeof _p, "http://127.0.0.1:%d/s/%u/u/", port, id); if (_k > 0) PUT(_p, (size_t)_k); PUT(enc, strlen(enc)); } while (0)
  for (char *ln = (char *)c->buf; !oom && ln && *ln; ) {
    char *nl = strchr(ln, '\n'); size_t L = nl ? (size_t)(nl - ln) : strlen(ln); size_t T = L; if (T && ln[T - 1] == '\r') T--;
    char save = ln[T]; ln[T] = 0;
    if (T && ln[0] != '#') OURS(ln); /* a variant or a segment */
    else { char *u = strstr(ln, "URI=\""); /* a key, an init section, a rendition */
      if (u) { u += 5; char *q = strchr(u, '"'); if (q) { *q = 0; PUT(ln, (size_t)(u - ln)); OURS(u); *q = '"'; PUT(q, strlen(q)); } else PUT(ln, T); }
      else PUT(ln, T); }
    ln[T] = save; PUT("\n", 1); ln = nl ? nl + 1 : NULL; }
  #undef OURS
  #undef PUT
  if (oom) { free(out); const char *b = "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"; send_all(c->fd, b, strlen(b)); return; }
  char head[256]; int k = snprintf(head, sizeof head, "HTTP/1.1 200 OK\r\nContent-Type: application/vnd.apple.mpegurl\r\nContent-Length: %zu\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n", o);
  if (send_all(c->fd, head, (size_t)k)) send_all(c->fd, out, o); free(out);
}
/* ---- a file's sound converted for the TV: a local HLS stream ----
   One conversion at a time (the film playing). Its reading goes through one kept-alive range connection with a ring of
   the last 4 to 16 MiB read (the demuxer steps back a little now and then; 16 where the TV has memory to spare); the library itself is loaded on the first
   conversion only. The playlist is the file's keyframes grouped into segments; each segment is made when the TV asks
   for it, on that request's own thread, and written through as it is made. A request arriving while another runs
   stops it (the TV moved on), then takes its place. */
#define RING (4 << 20)   /* the ring with little memory free (as before) */
#define RING_BIG (32 << 20)
/* #110: reading on, a request is about what the line brought in a second (2 to 8 MiB, at most half the ring): each one
   waits for its first byte (a third of a second on a debrid server), so 2 MiB requests held a fast line to 15-28
   Mbit/s and a 20 Mbit/s converted film was made only as fast as it played */
#define WANT_MIN (2 << 20)
#define WANT_MAX (8 << 20)
static int start(void);
static double mono_s(void);
/* reading on where one connection brings little (a far CDN: about 4 Mbit/s each, the window and the distance, while the
   line has 14 and the film needs 12): the next stretch read as three pieces on three connections at once, put in the
   ring in order; three at most */
#define LANES 3
#define LANE_BELOW (6 << 20) /* (#147: bytes/s below which reading on uses LANES at once — 48 Mbit/s so 20 Mbit/s single-conn debrid lines parallelize for 4K DV/DTS) */
typedef struct { char url[4096]; NetRange *net; long long size; unsigned char *ring; long long start; int len; volatile int *stop; int contig, cap; double rate; NetRange *lane[LANES]; int lanesSaid; pthread_t warm[LANES]; int warmOn[LANES]; } Reader; /* warm: a lane's connection opened (TLS and all) as the conversion opens, before it is needed */ /* cap: the ring's size; rate: bytes a second the last reading-on request came at */
static int ring_put(Reader *r, long long at, const unsigned char *b, int n) { /* appends at = start + len */
  for (int i = 0; i < n; ) { int o = (int)((at + i) % r->cap), k = n - i < r->cap - o ? n - i : r->cap - o; memcpy(r->ring + o, b + i, k); i += k; }
  r->len += n; if (r->len > r->cap) { r->start += r->len - r->cap; r->len = r->cap; } return n;
}
typedef struct { NetRange *net; const char *url; long long at; int want; unsigned char *b; long g; long long total; int e, st; } LaneJob;
static void *lane_run(void *x) { LaneJob *j = x; j->e = net_range_get(j->net, j->url, j->at, j->want, &j->b, &j->g, &j->total, &j->st, 15000); return NULL; }
/* the lanes' connections opened as the conversion opens (a one-core TV took 2 to 2.5 s for each one's TLS, on the first
   stretch that needed it): one small read each, the connection kept */
static void *lane_warm(void *x) { LaneJob *j = x; j->e = net_range_get(j->net, j->url, 0, 1, &j->b, &j->g, &j->total, &j->st, 15000); free(j->b); free(j); return NULL; }
static void lanes_warm(Reader *r) { if (!strncmp(r->url, "http://127.0.0.1", 16)) return; /* (a torrent's local stream: nothing to warm) */
  for (int k = 1; k < LANES; k++) { if (r->lane[k] || r->warmOn[k]) continue; r->lane[k] = net_range_new(); LaneJob *j = r->lane[k] ? calloc(1, sizeof *j) : NULL; if (!j) continue; j->net = r->lane[k]; j->url = r->url;
    r->warmOn[k] = !pthread_create(&r->warm[k], NULL, lane_warm, j); if (!r->warmOn[k]) free(j); } }
static void lanes_join(Reader *r) { for (int k = 1; k < LANES; k++) if (r->warmOn[k]) { pthread_join(r->warm[k], NULL); r->warmOn[k] = 0; } }
/* the next stretch on LANES connections at once: 1 put in the ring (at least the first piece), 0 the first piece failed */
static int lanes_read(Reader *r, long long at) {
  lanes_join(r); /* (their connections: opened as the conversion opened) */
  int per = (int)fmin(fmax(1 << 20, r->rate * 4), 4 << 20); if (per * LANES > r->cap / 2) per = r->cap / 2 / LANES; /* (each about four seconds of one connection, 1 to 4 MiB: a small piece is all round trip and the connection's slow start; 512 KiB pieces held three far connections to 6 Mbit/s where one long transfer made 14) */
  LaneJob J[LANES]; pthread_t th[LANES]; int up[LANES] = { 0 }; memset(J, 0, sizeof J);
  for (int k = 0; k < LANES; k++) { if (k && !r->lane[k]) r->lane[k] = net_range_new(); J[k].net = k ? r->lane[k] : r->net; J[k].url = r->url; J[k].at = at + (long long)k * per; J[k].want = per;
    if (r->size > 0 && J[k].at >= r->size) { J[k].net = NULL; continue; } if (k && J[k].net) up[k] = !pthread_create(&th[k], NULL, lane_run, &J[k]); }
  double t0 = mono_s(); lane_run(&J[0]); double dt = mono_s() - t0;
  for (int k = 1; k < LANES; k++) if (up[k]) pthread_join(th[k], NULL); else if (J[k].net) lane_run(&J[k]); /* (no thread: in turn) */
  if (J[0].g > 0 && dt > 0.05) r->rate = (double)J[0].g / dt; for (int k = 0; k < LANES; k++) if (J[k].total > 0) r->size = J[k].total;
  int ok = 0; long long want = at;
  for (int k = 0; k < LANES; k++) { if (J[k].g > 0 && J[k].at == want) { ring_put(r, want, J[k].b, (int)J[k].g); want += J[k].g; ok = 1; } else break; } /* (in order; a short piece ends it there) */
  for (int k = 0; k < LANES; k++) free(J[k].b);
  if (ok && !r->lanesSaid) { r->lanesSaid = 1; fprintf(stderr, "[dts] one connection brings %.1f Mbit/s: reading on %d at once\n", r->rate * 8 / 1e6, LANES); }
  return ok; }
static int rd_read(void *ud, long long pos, unsigned char *buf, int n) {
  Reader *r = ud; if (r->size > 0 && pos >= r->size) return 0;
  if (!(pos >= r->start && pos < r->start + r->len)) {
    long long end = r->start + r->len, at = pos;
    if (r->len && pos >= end && pos - end < (1 << 20)) at = end; else { r->start = pos; r->len = 0; } /* a short hop forward reads through */
    int want = 1 << 20; /* (#147: 1 MiB seek read instead of 512 KiB, and ramp on contig >= 1 to cut post-seek round-trips) */
    if (r->contig >= 1) { int top = WANT_MAX < r->cap / 2 ? WANT_MAX : r->cap / 2; double w = r->rate; want = w < WANT_MIN ? WANT_MIN : w > top ? top : (int)w; if (want < WANT_MIN) want = WANT_MIN; } /* reading on: about a second of what the line brings */
    static int oneLane = -1; if (oneLane < 0) oneLane = getenv("SB_DTS_ONE_LANE") != NULL; /* (development: one connection, as before, to compare) */
    if (!oneLane && r->contig >= 1 && r->rate > 0 && r->rate < LANE_BELOW && !(r->stop && *r->stop) && lanes_read(r, at)) goto got; /* (a slow connection: several at once) */
    for (int tries = 0;; tries++) {
      if (r->stop && *r->stop) return -1;
      unsigned char *b = NULL; long g = 0; long long total = -1; int st = 0;
      double t0 = mono_s(); int e = net_range_get(r->net, r->url, at, want, &b, &g, &total, &st, 15000); double dt = mono_s() - t0;
      if (g > 0 && r->contig >= 1 && dt > 0.05) r->rate = (double)g / dt; /* (what this one came at: the next one's size) */
      if (total > 0) r->size = total;
      if (g > 0) { ring_put(r, at, b, (int)g); free(b); break; }
      free(b);
      if (e == NR_OK || (r->size > 0 && at >= r->size)) return 0;
      if ((e != NR_NET && e != NR_TIMEOUT && e != NR_BUSY) || tries >= 3) { fprintf(stderr, "[dts] read at %lld failed (%d, HTTP %d)\n", at, e, st); return -1; }
      SDL_Delay(500u << tries);
    }
  got:
    r->contig = at == end ? r->contig + 1 : 0;
    if (!(pos >= r->start && pos < r->start + r->len)) return -1;
  }
  int k = (int)(r->start + r->len - pos); if (k > n) k = n;
  for (int i = 0; i < k; ) { int o = (int)((pos + i) % r->cap), m = k - i < r->cap - o ? k - i : r->cap - o; memcpy(buf + i, r->ring + o, m); i += m; }
  return k;
}
static const sbd_api *D; static pthread_once_t dtsOnce = PTHREAD_ONCE_INIT;
static void dts_load_once(void) { /* the converter library, beside the app */
  char *base = SDL_GetBasePath(), p[1200];
#ifdef __APPLE__
  snprintf(p, sizeof p, "%slibsbdts.dylib", base ? base : "");
#else
  snprintf(p, sizeof p, "%slibsbdts.so", base ? base : "");
#endif
  SDL_free(base);
  void *h = dlopen(p, RTLD_NOW | RTLD_LOCAL); if (!h) { fprintf(stderr, "[dts] no converter library: %s\n", dlerror()); return; }
  const sbd_api *(*get)(void) = (const sbd_api *(*)(void))dlsym(h, "sbd_get");
  if (!get || !get() || get()->api() != SBD_API_VERSION) { fprintf(stderr, "[dts] the converter library does not match\n"); return; }
  __atomic_store_n(&D, get(), __ATOMIC_RELEASE); fprintf(stderr, "[dts] converter %s\n", D->version());
}
static int dts_load(void) { pthread_once(&dtsOnce, dts_load_once); return __atomic_load_n(&D, __ATOMIC_ACQUIRE) != NULL; }
int hls_conv_available(void) {
  if (__atomic_load_n(&D, __ATOMIC_ACQUIRE)) return 1; char *base = SDL_GetBasePath(), p[1200];
#ifdef __APPLE__
  snprintf(p, sizeof p, "%slibsbdts.dylib", base ? base : "");
#else
  snprintf(p, sizeof p, "%slibsbdts.so", base ? base : "");
#endif
  SDL_free(base); return access(p, R_OK) == 0;
}
static double mono_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static int rss_mb(void) {
#ifdef __APPLE__
  struct rusage u; getrusage(RUSAGE_SELF, &u); return (int)(u.ru_maxrss >> 20); /* (the peak, on the Mac) */
#else
  FILE *f = fopen("/proc/self/statm", "r"); long a = 0, b = 0; if (f) { if (fscanf(f, "%ld %ld", &a, &b) != 2) b = 0; fclose(f); } return (int)(b * (sysconf(_SC_PAGESIZE) / 1024) / 1024);
#endif
}
typedef struct Conv { unsigned id, wantGen; int ord, flags, state, refs, running; volatile int stop, dead; char err[160]; Reader rd; SbdSrc *src; sbd_info info; pthread_mutex_t runMu; double t0; } Conv;
static Conv *conv; static unsigned convN; /* the current one, under mu */
static void conv_free_now(Conv *c) {
  if (c->src) D->close(c->src); lanes_join(&c->rd); net_range_free(c->rd.net); for (int k = 1; k < LANES; k++) net_range_free(c->rd.lane[k]); free(c->rd.ring); pthread_mutex_destroy(&c->runMu); free(c);
}
static void *conv_free_bg(void *a) { plat_thread_background(10); conv_free_now((Conv *)a); return NULL; }
static void conv_unref_ex(Conv *c, int allowBg) { /* the last holder frees it (the run in progress, the opening thread, the current slot) */
  pthread_mutex_lock(&mu); int last = --c->refs == 0; pthread_mutex_unlock(&mu); if (!last) return;
  if (allowBg) { pthread_t t; if (pthread_create(&t, NULL, conv_free_bg, c) == 0) { pthread_detach(t); return; } }
  conv_free_now(c);
}
static void conv_unref(Conv *c) { conv_unref_ex(c, 0); }
static Conv *conv_get(unsigned id) { pthread_mutex_lock(&mu); Conv *c = conv && conv->id == id ? conv : NULL; if (c) c->refs++; pthread_mutex_unlock(&mu); return c; }
static void *conv_open(void *a) {
  plat_thread_background(5); Conv *c = a; char err[160] = ""; SbdSrc *s = NULL;
  c->rd.net = net_range_new(); c->rd.stop = &c->dead;
  { int fr = plat_mem_free_mb(); c->rd.cap = fr >= 300 ? RING_BIG : fr >= 150 ? (16 << 20) : RING; /* (the TV's memory, before its player takes the film's: 32 MiB with plenty, 16 with some (three big pieces at once fit), 4 as before with little or when it can't say) */
    c->rd.ring = malloc((size_t)c->rd.cap); if (!c->rd.ring && c->rd.cap > RING) { c->rd.cap = RING; c->rd.ring = malloc(RING); }
    fprintf(stderr, "[dts] reading through a ring of %d MiB (TV free %d MB)\n", c->rd.cap >> 20, fr); }
  if (c->rd.ring && !getenv("SB_DTS_ONE_LANE")) lanes_warm(&c->rd); /* (the lanes' connections opened now, in case one connection proves slow) */
  if (!c->rd.net || !c->rd.ring) snprintf(err, sizeof err, "out of memory");
  else if (!dts_load()) snprintf(err, sizeof err, "no converter library");
  else { unsigned char b1; if (rd_read(&c->rd, 0, &b1, 1) < 1) snprintf(err, sizeof err, "the file can't be read"); /* (its first bytes, and its size with them) */
    else s = D->open(rd_read, &c->rd, c->rd.size, c->ord, c->flags, 2.0, &c->dead, err, sizeof err); }
  pthread_mutex_lock(&mu);
  if (s) { c->src = s; c->info = *D->info(s); c->state = 1; } else { c->state = -1; snprintf(c->err, sizeof c->err, "%s", err[0] ? err : "failed"); }
  pthread_mutex_unlock(&mu);
  if (s) fprintf(stderr, "[dts] path: converted, %s (%s %dx%d, %d %s), %d segments of %.0f s, opened in %.1f s, %d MB\n", c->info.path, c->info.vcodec, c->info.width, c->info.height,
                 c->info.inCh, c->info.acodec, c->info.nseg, c->info.dur, mono_s() - c->t0, rss_mb());
  else fprintf(stderr, "[dts] the converter can't take this file: %s\n", c->err);
  conv_unref(c); return NULL;
}
void hls_conv_start(const char *url, int audioOrd, int flags) {
  hls_conv_stop();
  pthread_mutex_lock(&mu); paceN = 0; paceLen = paceWall = paceRead = 0; pthread_mutex_unlock(&mu);
  Conv *c = calloc(1, sizeof *c); if (!c) return;
  snprintf(c->rd.url, sizeof c->rd.url, "%s", url); c->rd.size = -1; c->running = -100; c->ord = audioOrd; c->flags = (flags & HC_NOINDEX ? SBD_NOINDEX : 0) | (flags & HC_DV81 ? SBD_DV81 : 0) | (flags & HC_COPYAUDIO ? SBD_COPYAUDIO : 0); c->refs = 2; c->t0 = mono_s(); pthread_mutex_init(&c->runMu, NULL);
  if (!start()) { c->state = -1; snprintf(c->err, sizeof c->err, "no local server"); }
  pthread_mutex_lock(&mu); c->id = ++convN; conv = c; pthread_mutex_unlock(&mu);
  if (c->state < 0) { conv_unref(c); return; }
  pthread_t t; if (pthread_create(&t, NULL, conv_open, c)) { c->state = -1; snprintf(c->err, sizeof c->err, "thread"); conv_unref(c); return; } pthread_detach(t);
}
int hls_conv_poll(char *url, size_t cap, char *why, size_t whyCap, HlsConvInfo *info) {
  pthread_mutex_lock(&mu); Conv *c = conv; int st = c ? c->state : -1;
  if (c && st > 0) { if (c->info.indexed) snprintf(url, cap, "http://127.0.0.1:%d/h/%u/index.m3u8", port, c->id); else snprintf(url, cap, "http://127.0.0.1:%d/h/%u/all.ts", port, c->id);
    if (info) { memset(info, 0, sizeof *info); info->indexed = c->info.indexed; info->dur = c->info.dur; info->outCh = c->info.outCh; info->dvIn = c->info.dvIn; info->dvOut = c->info.dvOut;
      snprintf(info->vcodec, sizeof info->vcodec, "%s", c->info.vcodec); snprintf(info->path, sizeof info->path, "%s", c->info.path); } }
  if (st < 0 && why) snprintf(why, whyCap, "%s", c ? c->err : "none");
  pthread_mutex_unlock(&mu); return st;
}
void hls_conv_stop(void) {
  pthread_mutex_lock(&mu); Conv *c = conv; conv = NULL; if (c) { c->dead = 1; c->stop = 1; c->wantGen++; } pthread_mutex_unlock(&mu);
  if (c) { fprintf(stderr, "[dts] conversion ended (%d MB)\n", rss_mb()); conv_unref_ex(c, 1); } /* off-thread teardown: never block main UI on lane_warm join */
}
static int fd_write(void *ud, const unsigned char *p, int n) { /* one HTTP chunk per write (the muxer's 32 KB) */
  int fd = *(int *)ud; char h[16]; int hl = snprintf(h, sizeof h, "%x\r\n", n);
  return send_all(fd, h, (size_t)hl) && send_all(fd, p, (size_t)n) && send_all(fd, "\r\n", 2) ? n : -1; }
static void conv_serve(int fd, unsigned id, const char *path, int head) {
  Conv *c = conv_get(id); int seg = -1; double from = 0; const char *nm = strchr(path + 3, '/');
  if (!c || c->state <= 0 || !nm) { const char *b = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"; send_all(fd, b, strlen(b)); if (c) conv_unref(c); return; }
  nm++;
  if (!strncmp(nm, "index.m3u8", 10)) { /* the keyframe index as a VOD playlist */
    int n = c->info.nseg; size_t cap = 256 + (size_t)n * 48; char *pl = malloc(cap);
    if (!pl) { const char *b = "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"; send_all(fd, b, strlen(b)); conv_unref(c); return; }
    size_t k = 0; double mx = 1;
    for (int i = 0; i < n; i++) { double d = D->seg_dur(c->src, i); if (d > mx) mx = d; }
    int w = snprintf(pl + k, cap - k, "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:%d\n#EXT-X-MEDIA-SEQUENCE:0\n#EXT-X-PLAYLIST-TYPE:VOD\n", (int)ceil(mx));
    if (w > 0) k += (size_t)w < cap - k ? (size_t)w : cap - k - 1;
    for (int i = 0; i < n && k + 1 < cap; i++) {
      w = snprintf(pl + k, cap - k, "#EXTINF:%.3f,\n%d.ts\n", D->seg_dur(c->src, i), i);
      if (w <= 0) break;
      if ((size_t)w >= cap - k) { k = cap - 1; break; }
      k += (size_t)w;
    }
    if (k + 1 < cap) { w = snprintf(pl + k, cap - k, "#EXT-X-ENDLIST\n"); if (w > 0) k += (size_t)w < cap - k ? (size_t)w : cap - k - 1; }
    char h[200]; int hl = snprintf(h, sizeof h, "HTTP/1.1 200 OK\r\nContent-Type: application/vnd.apple.mpegurl\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n", k);
    send_all(fd, h, (size_t)hl); if (!head) send_all(fd, pl, k); free(pl); conv_unref(c); return;
  }
  if (sscanf(nm, "%d.ts", &seg) == 1) {
    if (seg < 0) { const char *b = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"; send_all(fd, b, strlen(b)); conv_unref(c); return; }
  } else {
    seg = -1; const char *t = strstr(nm, "t="); from = t ? atof(t + 2) : 0;
    if (strncmp(nm, "all.ts", 6)) { const char *b = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"; send_all(fd, b, strlen(b)); conv_unref(c); return; }
  }
  if (seg >= c->info.nseg || (seg >= 0 && !c->info.indexed)) { const char *b = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"; send_all(fd, b, strlen(b)); conv_unref(c); return; }
  /* the length is not known before the segment is made: sent in chunks, the last one saying it is complete */
  const char *h = "HTTP/1.1 200 OK\r\nContent-Type: video/mp2t\r\nCache-Control: no-cache\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n";
  if (head) { send_all(fd, h, strlen(h)); conv_unref(c); return; }
  /* the segment after the one being made waits for it (players fetch the next one ahead) and then continues it; any
     other stops the run in progress (a seek, or the same segment asked again) */
  /* (the head goes out at once: a player opening the next segment while still reading this one waits for it, and this
     one's run would wait for that player) */
  if (!send_all(fd, h, strlen(h))) { conv_unref(c); return; }
  pthread_mutex_lock(&mu);
  unsigned myGen = ++c->wantGen;
  int follows = seg >= 0 && c->running >= 0 && seg == c->running + 1;
  if (!follows) c->stop = 1;
  pthread_mutex_unlock(&mu);
  pthread_mutex_lock(&c->runMu);
  pthread_mutex_lock(&mu);
  int skip = c->dead || myGen != c->wantGen;
  c->stop = skip ? 1 : 0;
  if (!skip) c->running = seg;
  pthread_mutex_unlock(&mu);
  if (!skip) {
    sbd_stats st; char err[160] = ""; c->rd.stop = &c->stop;
    int r = D->run(c->src, seg, from, fd_write, &fd, &c->stop, &st, err, sizeof err);
    if (r == 0) send_all(fd, "0\r\n\r\n", 5); /* (a run cut short ends without it: the player sees it incomplete) */
    c->rd.stop = &c->dead;
    if (seg >= 0 && r == 0) { pthread_mutex_lock(&mu); paceN++; paceLen += D->seg_dur(c->src, seg); paceWall += st.wall; paceRead += st.readWait; pthread_mutex_unlock(&mu); } /* (the pace: was the converter ahead of real time, and what held it) */
    if (seg < 0) fprintf(stderr, "[dts] stream from %.0f s: %s, %.1f MB, cpu %.1f s over %.0f s\n", from, r == 0 ? "to the end" : r == -2 ? "stopped" : err, st.bytes / 1048576.0, st.cpu, st.wall);
    else fprintf(stderr, "[dts] segment %d%s: %.1f-%.1f s, %s, %.0f KB, cpu %.0f ms, wall %.0f ms (reading %.0f), queue %.1f MB, %d MB\n", seg, st.fresh ? " (seek)" : "", D->seg_start(c->src, seg), D->seg_start(c->src, seg) + D->seg_dur(c->src, seg),
                 r == 0 ? "done" : r == -2 ? "stopped" : err, st.bytes / 1024.0, st.cpu * 1000, st.wall * 1000, st.readWait * 1000, st.peakQueue / 1048576.0, rss_mb());
    if (st.rpuBad || (seg <= 0 && st.rpuOk)) fprintf(stderr, "[dv] segment %d: %ld RPUs converted, %ld left out, %ld enhancement-layer units dropped\n", seg, st.rpuOk, st.rpuBad, st.elDropped);
  }
  pthread_mutex_lock(&mu); c->running = -100; pthread_mutex_unlock(&mu);
  pthread_mutex_unlock(&c->runMu); conv_unref(c);
}

#define NBLOB 8
typedef struct { unsigned id; char ctype[64]; char *body; size_t len; } Blob;
static Blob blobs[NBLOB]; static int blobAt; static unsigned nextBlob = 1;
static void blob_serve(int fd, unsigned id, int head) {
  char ctype[64] = "application/octet-stream"; char *cp = NULL; size_t len = 0;
  pthread_mutex_lock(&mu);
  for (int i = 0; i < NBLOB; i++) if (blobs[i].id == id && blobs[i].body) {
    snprintf(ctype, sizeof ctype, "%s", blobs[i].ctype);
    len = blobs[i].len; cp = malloc(len + 1); if (cp) memcpy(cp, blobs[i].body, len); break;
  }
  pthread_mutex_unlock(&mu);
  if (!cp) { const char *b = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"; send_all(fd, b, strlen(b)); return; }
  char h[256]; int hl = snprintf(h, sizeof h, "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %zu\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n", ctype, len);
  send_all(fd, h, (size_t)hl); if (!head) send_all(fd, cp, len); free(cp);
}

static void *serve(void *a) {
  plat_thread_background(5);
  int fd = (int)(intptr_t)a; char req[8192]; size_t got = 0;
  while (got < sizeof req - 1) { ssize_t k = recv(fd, req + got, sizeof req - 1 - got, 0); if (k <= 0) break; got += (size_t)k; req[got] = 0; if (strstr(req, "\r\n\r\n")) break; }
  req[got] = 0; char method[8] = "", path[8192] = ""; unsigned id = 0; /* (a playlist's address of ours carries a whole address) */
  if (sscanf(req, "%7s %8191s", method, path) == 2 && sscanf(path, "/h/%u/", &id) == 1) { conv_serve(fd, id, path, !strcmp(method, "HEAD")); close(fd); return NULL; }
  if (sscanf(path, "/b/%u/", &id) == 1) { blob_serve(fd, id, !strcmp(method, "HEAD")); close(fd); return NULL; }
  if (sscanf(path, "/s/%u", &id) == 1) {
    Ent e; int found = 0; pthread_mutex_lock(&mu); for (int i = 0; i < NENT; i++) if (ents[i].id == id) { e = ents[i]; found = 1; } pthread_mutex_unlock(&mu);
    if (found) {
      char hdrs[1024]; snprintf(hdrs, sizeof hdrs, "%s", e.req);
      const char *rg = strcasestr(req, "\r\nrange:"); if (rg) { rg += 8; while (*rg == ' ') rg++; size_t l = strcspn(rg, "\r\n"); size_t hl = strlen(hdrs); snprintf(hdrs + hl, sizeof hdrs - hl, "Range: %.*s\n", (int)(l < 200 ? l : 200), rg); }
      /* /s/<id>/u/<address>: one an HLS playlist of this stream names (see send_playlist), else the stream itself */
      char target[4096]; const char *us = strchr(path + 3, '/'); if (us && !strncmp(us, "/u/", 3)) pct_dec(us + 3, target, sizeof target); else snprintf(target, sizeof target, "%s", e.url);
      long long rgAt = 0; if (rg) sscanf(rg, "bytes=%lld", &rgAt); if (rgAt < 0) rgAt = 0;
      int useFin = e.tap && e.fin[0] && !(us && !strncmp(us, "/u/", 3)); Conn c; int st = 0; Uint32 tq = SDL_GetTicks();
      for (int pass = 0; pass < 2; pass++) { /* (a tapped stream: where its address led last, then the address itself if that fails) */
        memset(&c, 0, sizeof c); c.fd = fd; c.e = &e; c.entId = id; c.head = !strcmp(method, "HEAD"); c.viaFin = useFin && !pass; c.at = rgAt; c.end = -1; c.reqT0 = SDL_GetTicks();
        const char *go = c.viaFin ? e.fin : target; snprintf(c.base, sizeof c.base, "%s", go); c.pl = looks_playlist(target);
        if (e.tap && !c.head && !c.pl) c.tapId = id;
        st = net_pipe_sync(go, hdrs, c.head, on_hdr, on_body, &c, c.pl ? 60 : 0);
        if (c.viaFin && !c.sent && !c.clientClosed && !c.retry) c.retry = 1; /* any pre-send drop on cached redirect: retry from start */
        if (!c.retry) break;
        if (c.tapSt) { e.tap->close(c.tapSt); c.tapSt = NULL; }
      if (c.winBytes > 0) {
        pthread_mutex_lock(&mu); for (int i = 0; i < NENT; i++) if (ents[i].id == id) { ents[i].totalBytes += c.winBytes; ents[i].lastByteAt = SDL_GetTicks(); if (c.status >= 200 && c.status < 300) ents[i].lastOkSt = c.status; break; } pthread_mutex_unlock(&mu);
        c.winBytes = 0;
      }
        free(c.buf); fprintf(stderr, "[hproxy] the address it led to answered %d: from the start again\n", c.status); pthread_mutex_lock(&mu); for (int i = 0; i < NENT; i++) if (ents[i].id == id) ents[i].fin[0] = 0; pthread_mutex_unlock(&mu); }
      /* transparent mid-stream upstream resume: if CDN/proxy dropped the connection while TV is still reading, resume at exact byte offset without closing TV's socket */
      if (c.sent && !c.head && !c.pl && !c.sniff && !c.clientClosed && c.end > 0 && c.at < c.end) {
        pthread_mutex_lock(&mu); for (int i = 0; i < NENT; i++) if (ents[i].id == id) ents[i].fin[0] = 0; pthread_mutex_unlock(&mu);
        for (int resTries = 0; resTries < 3 && !c.clientClosed && c.at < c.end; ) {
          Uint32 waitMs = 300u << resTries;
          for (Uint32 w = 0; w < waitMs; w += 50) { if (client_gone(fd)) { c.clientClosed = 1; break; } SDL_Delay(50); }
          if (c.clientClosed) break;
          char rh[1024]; snprintf(rh, sizeof rh, "%s", e.req); size_t rhl = strlen(rh);
          snprintf(rh + rhl, sizeof rh - rhl, "Range: bytes=%lld-%lld\n", c.at, c.end - 1);
          long long prevAt = c.at;
          c.resuming = 1; c.resAt = c.at; c.resOk = 0; c.failed = 0; c.reqT0 = SDL_GetTicks();
          fprintf(stderr, "[hproxy] upstream dropped at %lld/%lld: resuming (%d/3)\n", prevAt, c.end, resTries + 1);
          st = net_pipe_sync(target, rh, 0, on_hdr, on_body, &c, 0);
          c.resuming = 0;
          if (c.at > prevAt) {
            pthread_mutex_lock(&mu); for (int i = 0; i < NENT; i++) if (ents[i].id == id) { ents[i].resumes++; break; } pthread_mutex_unlock(&mu);
            resTries = 0;
          } else resTries++;
        }
      }
      if (c.tapSt) { e.tap->close(c.tapSt); c.tapSt = NULL; }
      if (c.winBytes > 0) {
        pthread_mutex_lock(&mu); for (int i = 0; i < NENT; i++) if (ents[i].id == id) { ents[i].totalBytes += c.winBytes; ents[i].lastByteAt = SDL_GetTicks(); if (c.status >= 200 && c.status < 300) ents[i].lastOkSt = c.status; break; } pthread_mutex_unlock(&mu);
        c.winBytes = 0;
      }
      if (e.tap && !c.failed && !c.locTrunc && c.sent && c.status >= 200 && c.status < 300 && strcmp(c.base, target) && strncmp(c.base, "http://127.0.0.1", 16) && strlen(c.base) < sizeof ents[0].fin - 1) { pthread_mutex_lock(&mu); for (int i = 0; i < NENT; i++) if (ents[i].id == id) snprintf(ents[i].fin, sizeof ents[i].fin, "%s", c.base); pthread_mutex_unlock(&mu); } /* (a debrid link's redirect: each seek asked it again, a second or two each) */
      if (getenv("SB_HPROXY_LOG")) { const char *q = strpbrk(target, "?"); const char *b2 = target; for (const char *p2 = target; *p2 && (!q || p2 < q); p2++) if (*p2 == '/') b2 = p2 + 1; int bl = (int)(q ? q - b2 : (long)strlen(b2)); fprintf(stderr, "[hproxy] %s %.*s -> %d (%s, %u ms)\n", c.head ? "HEAD" : "GET", bl > 60 ? 60 : bl, b2, c.status, c.pl ? "playlist" : "data", SDL_GetTicks() - tq); } /* (development: what the TV fetched through here) */
      if (c.sniff) { if (!c.failed && !(c.maybeBad && looks_text_err(c.buf, c.bl))) sniff_pass(&c); else { if (c.maybeBad && !c.failed) c.badPage = 1; const char *b = "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"; send_all(fd, b, strlen(b)); } } /* (it ended before its first line said anything) */
      if (c.pl && c.sent && !c.failed && c.bl > 3 && c.buf[0] == 0xEF && c.buf[1] == 0xBB && c.buf[2] == 0xBF) { memmove(c.buf, c.buf + 3, c.bl - 2); c.bl -= 3; } /* (its byte order mark: off) */
      if (c.pl && c.sent && !c.failed && c.bl && !strncmp((const char *)c.buf, "#EXTM3U", 7)) send_playlist(&c, id);
      else if (c.pl && c.sent && c.bl && !c.failed) { char b[160]; int k = snprintf(b, sizeof b, "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n", c.bl); if (send_all(fd, b, (size_t)k)) send_all(fd, c.buf, c.bl); } /* named like one, but not: as it came */
      else if (c.pl && c.sent) { const char *b = "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"; send_all(fd, b, strlen(b)); fprintf(stderr, "[hproxy] a playlist failed (HTTP %d)\n", st); } /* (nothing went out yet for it) */
      free(c.buf);
      if (!c.clientClosed) {
        pthread_mutex_lock(&mu);
        for (int i = 0; i < NENT; i++) if (ents[i].id == id) {
          if (c.sent && !c.failed && c.status >= 200 && c.status < 300) { ents[i].lastSt = 0; ents[i].lastBad = 0; }
          else if (!c.sent || c.failed || c.status >= 400 || c.badPage) { ents[i].lastSt = c.status > 0 ? c.status : (st > 0 ? st : 0); ents[i].lastBad = c.badPage; }
        }
        pthread_mutex_unlock(&mu);
      }
      if (!c.sent) { char b[128]; int k = snprintf(b, sizeof b, "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"); send_all(fd, b, (size_t)k); fprintf(stderr, "[hproxy] the source failed (HTTP %d, status %d%s)\n", st, c.status, c.badPage ? ", non-video page" : ""); }
    } else { const char *b = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"; send_all(fd, b, strlen(b)); } }
  close(fd); return NULL;
}
static void *accept_loop(void *a) {
  (void)a; plat_thread_background(5);
  for (;;) { int fd = accept(lsock, NULL, NULL); if (fd < 0) continue;
#ifdef SO_NOSIGPIPE
    int one = 1; setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    pthread_t t; if (pthread_create(&t, NULL, serve, (void *)(intptr_t)fd)) close(fd); else pthread_detach(t); }
  return NULL;
}
static int start(void) {
  if (lsock >= 0) return 1;
  int s = socket(AF_INET, SOCK_STREAM, 0); if (s < 0) return 0;
  struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = 0; /* this device only, any free port */
  socklen_t al = sizeof a;
  if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 16) || getsockname(s, (struct sockaddr *)&a, &al)) { close(s); return 0; }
  port = ntohs(a.sin_port); lsock = s;
  pthread_t t; if (pthread_create(&t, NULL, accept_loop, NULL)) { close(s); lsock = -1; return 0; } pthread_detach(t);
  fprintf(stderr, "[hproxy] on 127.0.0.1:%d\n", port); return 1;
}
static void ent_untap(Ent *e) { if (e->tap) { e->tap->ref(e->tapUd, -1); e->tap = NULL; e->tapUd = NULL; } } /* (under mu) */
int hproxy_tap_url(const char *url, const HpTapOps *ops, void *ud, char *out, size_t cap) {
  if (!start()) { snprintf(out, cap, "%s", url); return 0; }
  pthread_mutex_lock(&mu);
  Ent *e = &ents[entAt]; entAt = (entAt + 1) % NENT; ent_untap(e); memset(e, 0, sizeof *e); e->id = nextId++; e->own = 1; snprintf(e->url, sizeof e->url, "%s", url); /* (always its own: the reader's own reads never pass the TV's tap) */
  if (ops && ud) { e->tap = ops; e->tapUd = ud; ops->ref(ud, 1); }
  const char *q = strchr(url, '?'), *sl = url; for (const char *p = url; *p && (!q || p < q); p++) if (*p == '/') sl = p + 1;
  size_t nl = q ? (size_t)(q - sl) : strlen(sl); if (nl > 120) { sl += nl - 120; nl = 120; } /* (a long name: its end, the extension, stays) */
  { char seg[128], enc[400]; snprintf(seg, sizeof seg, "%.*s", (int)nl, sl); pct_enc(seg, enc, sizeof enc); snprintf(out, cap, "http://127.0.0.1:%d/s/%u/%s", port, e->id, enc); } /* (a space or an accent in a file's name: encoded, so the TV's player takes the address) */
  pthread_mutex_unlock(&mu); return 1;
}
void hproxy_tap_set(const char *localUrl, const HpTapOps *ops, void *ud) { unsigned id; const char *p = localUrl ? strstr(localUrl, "/s/") : NULL; if (!p || sscanf(p, "/s/%u", &id) != 1) return;
  pthread_mutex_lock(&mu); for (int i = 0; i < NENT; i++) if (ents[i].id == id && ents[i].own) { ent_untap(&ents[i]); if (ops && ud) { ents[i].tap = ops; ents[i].tapUd = ud; ops->ref(ud, 1); } } pthread_mutex_unlock(&mu); }
void hproxy_tap_off(const char *localUrl) { unsigned id; const char *p = localUrl ? strstr(localUrl, "/s/") : NULL; if (!p || sscanf(p, "/s/%u", &id) != 1) return;
  pthread_mutex_lock(&mu); for (int i = 0; i < NENT; i++) if (ents[i].id == id) ent_untap(&ents[i]); pthread_mutex_unlock(&mu); }
int hproxy_last_err(const char *localUrl, int *httpStatus, int *badPage) {
  if (httpStatus) *httpStatus = 0; if (badPage) *badPage = 0;
  unsigned id; const char *p = localUrl ? strstr(localUrl, "/s/") : NULL; if (!p || sscanf(p, "/s/%u", &id) != 1) return 0;
  int hit = 0; pthread_mutex_lock(&mu);
  for (int i = 0; i < NENT; i++) if (ents[i].id == id && (ents[i].lastSt || ents[i].lastBad)) {
    if (httpStatus) *httpStatus = ents[i].lastSt; if (badPage) *badPage = ents[i].lastBad; hit = 1; break;
  }
  pthread_mutex_unlock(&mu); return hit;
}
int hproxy_stats(const char *localUrl, double *mbps, long long *bytes, int *resumes, int *httpSt) {
  if (mbps) *mbps = 0; if (bytes) *bytes = 0; if (resumes) *resumes = 0; if (httpSt) *httpSt = 0;
  unsigned id; const char *p = localUrl ? strstr(localUrl, "/s/") : NULL; if (!p || sscanf(p, "/s/%u", &id) != 1) return 0;
  int hit = 0; Uint32 now = SDL_GetTicks();
  pthread_mutex_lock(&mu);
  for (int i = 0; i < NENT; i++) if (ents[i].id == id) {
    double r = ents[i].mbps;
    if (ents[i].lastByteAt && now - ents[i].lastByteAt > 3500) r = 0;
    if (mbps) *mbps = r;
    if (bytes) *bytes = ents[i].totalBytes;
    if (resumes) *resumes = ents[i].resumes;
    if (httpSt) *httpSt = ents[i].lastSt ? ents[i].lastSt : ents[i].lastOkSt;
    hit = 1; break;
  }
  pthread_mutex_unlock(&mu); return hit;
}
int hproxy_url(const char *url, const char *req, const char *resp, char *out, size_t cap) {
  if (!start()) { snprintf(out, cap, "%s", url); return 0; }
  pthread_mutex_lock(&mu);
  Ent *e = NULL; for (int i = 0; i < NENT; i++) if (ents[i].id && !ents[i].own && !strcmp(ents[i].url, url) && !strcmp(ents[i].req, req ? req : "") && !strcmp(ents[i].resp, resp ? resp : "")) e = &ents[i];
  if (!e) { e = &ents[entAt]; entAt = (entAt + 1) % NENT; ent_untap(e); memset(e, 0, sizeof *e); e->id = nextId++; snprintf(e->url, sizeof e->url, "%s", url); snprintf(e->req, sizeof e->req, "%s", req ? req : ""); snprintf(e->resp, sizeof e->resp, "%s", resp ? resp : ""); }
  else { e->lastSt = 0; e->lastBad = 0; }
  /* the file's name stays at the end: players and the subtitle reader guess the container from it */
  const char *q = strchr(url, '?'), *sl = url; for (const char *p = url; *p && (!q || p < q); p++) if (*p == '/') sl = p + 1;
  size_t nl = q ? (size_t)(q - sl) : strlen(sl); if (nl > 120) { sl += nl - 120; nl = 120; } /* (a long name: its end, the extension, stays) */
  { char seg[128], enc[400]; snprintf(seg, sizeof seg, "%.*s", (int)nl, sl); pct_enc(seg, enc, sizeof enc); snprintf(out, cap, "http://127.0.0.1:%d/s/%u/%s", port, e->id, enc); } /* (a space or an accent in a file's name: encoded, so the TV's player takes the address) */
  pthread_mutex_unlock(&mu); return 1;
}
int hproxy_blob(const char *name, const char *ctype, const char *body, size_t len, char *out, size_t cap) {
  if (!body || !len || !start()) { if (out && cap) out[0] = 0; return 0; }
  char *cp = malloc(len + 1); if (!cp) { if (out && cap) out[0] = 0; return 0; }
  memcpy(cp, body, len); cp[len] = 0;
  pthread_mutex_lock(&mu);
  Blob *b = &blobs[blobAt]; blobAt = (blobAt + 1) % NBLOB;
  free(b->body); b->id = nextBlob++; b->body = cp; b->len = len;
  snprintf(b->ctype, sizeof b->ctype, "%s", ctype && *ctype ? ctype : "application/octet-stream");
  snprintf(out, cap, "http://127.0.0.1:%d/b/%u/%s", port, b->id, name && *name ? name : "blob");
  pthread_mutex_unlock(&mu); return 1;
}
