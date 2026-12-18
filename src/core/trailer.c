#include "core/trailer.h"
#include "core/net.h"
#include "core/json.h"
#include "core/best.h"
#include "core/store.h"
#include "core/i18n.h"
#include "core/tmdb.h"
#include "core/hproxy.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

/* YouTube extraction is dead in waves (every Piped mirror answers "Sign in to confirm you're not a bot",
   Innertube wants tokens), while IMDb hosts its own trailers on its CDN and every title shown already has an
   IMDb id: IMDb first, YouTube only as the fallback. IMDb's signed URLs live about two days. */
#define IMDB_GQL "https://api.graphql.imdb.com/"
#define YT_VER "20.10.38"
#define YT_UA "com.google.android.youtube/" YT_VER " (Linux; U; Android 14)"
#define WEB_UA "Mozilla/5.0 (Web0S; Linux) StremioOrigin"
static const char *PIPED[] = { "https://api.piped.private.coffee", "https://pipedapi.kavin.rocks", "https://pipedapi.ducks.party",
                               "https://pipedapi.reallyaweso.me", "https://pipedapi.adminforge.de" };
#define NPIPED 5
static int pipedGood = -1; static double pipedBad[NPIPED]; /* the mirror that worked last; failures cool down 3 min */
static int noImdb = -1;                                     /* SB_TRAILER_NOIMDB=1: tests the YouTube fallback */

static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void cpy(char *d, size_t cap, const char *s) { snprintf(d, cap, "%s", s ? s : ""); }

/* ---- small caches: a key, when, and a JSON value (owned) ------------------------------------- */
#define MEMO_N 24
typedef struct { char key[96]; double at; cJSON *v; } Memo;
static Memo imdbCache[MEMO_N], imdbFail[MEMO_N], ytCache[MEMO_N], ytFail[MEMO_N], ytCap[MEMO_N], cineYt[MEMO_N], trCache[MEMO_N], locCache[MEMO_N];
static cJSON *memo_get(Memo *m, const char *key, double maxAge) {
  double t = now_s();
  for (int i = 0; i < MEMO_N; i++) if (m[i].v && !strcmp(m[i].key, key)) return t - m[i].at < maxAge ? m[i].v : NULL;
  return NULL;
}
static void memo_put(Memo *m, const char *key, cJSON *v) {
  int k = -1; for (int i = 0; i < MEMO_N && k < 0; i++) if (m[i].v && !strcmp(m[i].key, key)) k = i;
  for (int i = 0; i < MEMO_N && k < 0; i++) if (!m[i].v) k = i;
  if (k < 0) { k = 0; for (int i = 1; i < MEMO_N; i++) if (m[i].at < m[k].at) k = i; }
  cJSON_Delete(m[k].v); cpy(m[k].key, sizeof m[k].key, key); m[k].at = now_s(); m[k].v = v;
}
static void memo_del(Memo *m, const char *key) { for (int i = 0; i < MEMO_N; i++) if (m[i].v && !strcmp(m[i].key, key)) { cJSON_Delete(m[i].v); m[i].v = NULL; } }

/* ---- languages --------------------------------------------------------------------------------- */
static const char *LANGS[][2] = { { "eng", "English" }, { "spa", "Spanish" }, { "fre", "French" }, { "fra", "French" }, { "ger", "German" }, { "deu", "German" },
  { "ita", "Italian" }, { "por", "Portuguese" }, { "rus", "Russian" }, { "ara", "Arabic" }, { "dut", "Dutch" }, { "nld", "Dutch" }, { "pol", "Polish" },
  { "tur", "Turkish" }, { "swe", "Swedish" }, { "rum", "Romanian" }, { "ron", "Romanian" }, { "gre", "Greek" }, { "heb", "Hebrew" }, { "hin", "Hindi" },
  { "kor", "Korean" }, { "jpn", "Japanese" }, { "chi", "Chinese" }, { "zho", "Chinese" }, { "cze", "Czech" }, { "dan", "Danish" }, { "fin", "Finnish" },
  { "nor", "Norwegian" }, { "hun", "Hungarian" }, { "bul", "Bulgarian" }, { "ukr", "Ukrainian" }, { "srp", "Serbian" }, { "hrv", "Croatian" },
  { "slo", "Slovak" }, { "slv", "Slovenian" }, { "spl", "Spanish (LA)" }, { "pob", "Portuguese (BR)" } };
static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
/* a caption's language: the "/en-US-…" part of its URL, else its display name, else English */
static void guess_lang(const char *name, const char *url, char *out) {
  static const char *two[][2] = { { "en", "eng" }, { "es", "spa" }, { "fr", "fre" }, { "de", "ger" }, { "it", "ita" }, { "pt", "por" }, { "ru", "rus" },
    { "ar", "ara" }, { "nl", "dut" }, { "pl", "pol" }, { "tr", "tur" }, { "sv", "swe" }, { "ro", "rum" }, { "el", "gre" }, { "he", "heb" },
    { "hi", "hin" }, { "ko", "kor" }, { "ja", "jpn" }, { "zh", "chi" },
    { "hu", "hun" }, { "cs", "cze" }, { "sk", "slo" }, { "uk", "ukr" }, { "bg", "bul" }, { "sr", "srp" }, { "hr", "hrv" }, { "da", "dan" }, { "no", "nor" },
    { "nb", "nor" }, { "fi", "fin" }, { "id", "ind" }, { "vi", "vie" }, { "fa", "per" } };
  for (const char *p = url ? strchr(url, '/') : NULL; p; p = strchr(p + 1, '/')) {
    int n = 0; while (n < 3 && lower(p[1 + n]) >= 'a' && lower(p[1 + n]) <= 'z') n++;
    for (int k = n; k >= 2; k--) { char c = p[1 + k]; if (c != '-' && c != '_') continue;
      char code[4] = { 0 }; for (int i = 0; i < k; i++) code[i] = (char)lower(p[1 + i]);
      for (size_t i = 0; i < sizeof two / sizeof two[0]; i++) if (!strcmp(code, two[i][0])) { strcpy(out, two[i][1]); return; }
      if (k == 3) { strcpy(out, code); return; }
      goto byname; } /* the first match decides, as the pattern would */
  }
byname:
  for (size_t i = 0; name && i < sizeof LANGS / sizeof LANGS[0]; i++) if (!strcasecmp(name, LANGS[i][1])) { strcpy(out, LANGS[i][0]); return; }
  strcpy(out, "eng");
}

static int valid_yt(const char *s) {
  size_t n = strlen(s); if (n < 6 || n > 16) return 0;
  for (size_t i = 0; i < n; i++) { char c = s[i]; if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return 0; }
  return 1;
}
static int valid_tt(const char *s, int minD, int maxD) {
  if (!s || s[0] != 't' || s[1] != 't') return 0; int n = 0; for (const char *p = s + 2; *p; p++, n++) if (*p < '0' || *p > '9') return 0;
  return n >= minD && n <= maxD;
}
static int is_yt_host(const char *url) {
  const char *h = strstr(url, "://"); if (!h) return 0; h += 3; const char *e = h + strcspn(h, "/:?#"); size_t n = (size_t)(e - h);
  static const char *d[] = { "youtube.com", "googlevideo.com", "ytimg.com" };
  for (int i = 0; i < 3; i++) { size_t l = strlen(d[i]); if (n >= l && !strncasecmp(e - l, d[i], l) && (n == l || e[-(long)l - 1] == '.')) return 1; }
  return 0;
}

/* ---- jobs: one trailer_find each; they live while any request or timer still points at them ---- */
typedef struct Job {
  unsigned tok; int lq, cancelled, sent, refs; char imdb[24], key[260], title[160], origTitle[160], year[8], lang[12];
  char yt[8][20]; int nyt;
  TrailerCb cb; void *ud;
  double deadline;
  cJSON *out; int deliver;           /* the answer, handed over on the next tick when it came at once */
  int got, need; cJSON *imdbList, *caps, *locRes;   /* IMDb, captioned YouTube cuts, and UI-language localized trailer */
  int imdbTry; double imdbRetryAt;
  int capsLeft, capsFired; double capsCapAt;
  int locFired; double locCapAt;
  int cineTi;
  unsigned cineNet, locNet;
  struct Job *next;
} Job;
static Job *jobs; static unsigned nextTok = 1;
static void job_unref(Job *j) {
  if (--j->refs > 0) return;
  for (Job **pp = &jobs; *pp; pp = &(*pp)->next) if (*pp == j) { *pp = j->next; break; }
  cJSON_Delete(j->imdbList); cJSON_Delete(j->caps); cJSON_Delete(j->locRes); cJSON_Delete(j->out); free(j);
}
static void deliver(Job *j) {
  cJSON *o = j->out; j->out = NULL; j->deliver = 0;
  if (j->cancelled || !j->cb) { cJSON_Delete(o); return; }
  const char *url = js_str(o, "url", "");
  if (!*url) { j->cb(NULL, js_str(o, "err", "unavailable"), j->ud); cJSON_Delete(o); return; }
  Trailer *t = calloc(1, sizeof *t); const char *hls = js_str(o, "hls", ""), *alt = js_str(o, "alt", "");
  int isDash = strstr(url, ".mpd") != NULL;
#ifdef SB_PHONE
  /* Localized DASH .mpd takes priority (with IMDb MP4 in alt/down); else HLS when Auto, or explicit MP4 */
  int explicitQ = strcmp(store_get("trailerQuality", "auto"), "auto") != 0;
  if (isDash) { cpy(t->url, sizeof t->url, url); if (*alt) cpy(t->alt, sizeof t->alt, alt); cpy(t->mime, sizeof t->mime, "application/dash+xml"); }
  else if (*hls && !j->lq && !explicitQ) { cpy(t->url, sizeof t->url, hls); cpy(t->alt, sizeof t->alt, url); cpy(t->mime, sizeof t->mime, "application/x-mpegurl"); }
  else { cpy(t->url, sizeof t->url, url); if (*alt) cpy(t->alt, sizeof t->alt, alt); else if (*hls) cpy(t->alt, sizeof t->alt, hls); cpy(t->mime, sizeof t->mime, "video/mp4"); }
#else
  /* (#161: prefer progressive MP4 over HLS on webOS — webOS 11.2 hangs on IMDb HLS streams; localized DASH .mpd keeps IMDb MP4 in alt/down) */
  if (*url) { cpy(t->url, sizeof t->url, url); if (*alt) cpy(t->alt, sizeof t->alt, alt); else if (*hls) cpy(t->alt, sizeof t->alt, hls); cpy(t->mime, sizeof t->mime, isDash ? "application/dash+xml" : "video/mp4"); }
  else { cpy(t->url, sizeof t->url, hls); cpy(t->mime, sizeof t->mime, "application/x-mpegurl"); }
#endif
  { int n = 0; const cJSON *d; cJSON_ArrayForEach(d, js_arr(o, "down")) if (n < 2 && cJSON_IsString(d) && *d->valuestring) cpy(t->down[n++], sizeof t->down[0], d->valuestring); }
  cpy(t->name, sizeof t->name, js_str(o, "name", "Trailer")); t->runtime = (int)js_num(o, "runtime", 0); cpy(t->source, sizeof t->source, js_str(o, "source", ""));
  const cJSON *s; cJSON_ArrayForEach(s, js_arr(o, "subs")) { if (t->nsubs >= TRAILER_MAX_SUBS) break; TrailerSub *d = &t->subs[t->nsubs++];
    cpy(d->url, sizeof d->url, js_str(s, "url", "")); cpy(d->lang, sizeof d->lang, js_str(s, "lang", "eng")); cpy(d->name, sizeof d->name, js_str(s, "name", "English")); cpy(d->kind, sizeof d->kind, js_str(s, "kind", "srt")); }
  j->cb(t, NULL, j->ud); free(t); cJSON_Delete(o);
}
static void send(Job *j, cJSON *o) {
  if (j->sent) { cJSON_Delete(o); return; }
  j->sent = 1;
  {
    const char *u = js_str(o, "url", "");
    /* Do not cache ephemeral hproxy /b/<id>/ .mpd blobs (8-slot ring evicts them); locCache already caches the YT stream metadata for 2 h. */
    if (*u && !strstr(u, "/b/")) memo_put(trCache, j->key, cJSON_Duplicate(o, 1));
  }
  fprintf(stderr, "[trailer] %s -> %s %s\n", j->imdb[0] ? j->imdb : (j->nyt ? j->yt[0] : "?"), js_str(o, "source", js_str(o, "err", "")), js_str(o, "name", ""));
  j->out = o; j->deliver = 1; j->refs++; /* delivered on the next tick: never inside trailer_find */
}

/* ---- the best variant of an HLS master ----------------------------------------------------------- */
/* IMDb's masters list 360p first and the TV starts on the first variant (blurry for seconds, sometimes for
   good): the player gets the best variant's own playlist, resolution first, then bitrate */
static void resolve_url(const char *base, const char *rel, char *out, size_t cap) {
  if (!strncmp(rel, "http://", 7) || !strncmp(rel, "https://", 8)) { cpy(out, cap, rel); return; }
  const char *sch = strstr(base, "://"); if (!sch) { cpy(out, cap, rel); return; }
  if (!strncmp(rel, "//", 2)) { snprintf(out, cap, "%.*s:%s", (int)(sch - base), base, rel); return; }
  const char *host = sch + 3, *path = host + strcspn(host, "/?#");
  if (rel[0] == '/') { snprintf(out, cap, "%.*s%s", (int)(path - base), base, rel); return; }
  const char *q = path + strcspn(path, "?#"), *slash = q; while (slash > path && slash[-1] != '/') slash--;
  if (slash == path) snprintf(out, cap, "%.*s/%s", (int)(path - base), base, rel);
  else snprintf(out, cap, "%.*s%s", (int)(slash - base), base, rel);
}
static int hls_top(const char *master, const char *txt, char *out, size_t cap) {
  double best = -1; out[0] = 0; const char *p = txt;
  while (p && *p) {
    const char *e = p + strcspn(p, "\r\n");
    if (!strncmp(p, "#EXT-X-STREAM-INF:", 18)) {
      char attrs[512]; snprintf(attrs, sizeof attrs, "%.*s", (int)(e - p - 18), p + 18);
      double bw = 0; long rw = 0, rh = 0; char *b = attrs;
      for (char *a = attrs; *a; a++) if ((a == attrs || a[-1] == ',') && !strncmp(a, "BANDWIDTH=", 10)) { bw = atof(a + 10); break; }
      if ((b = strstr(attrs, "RESOLUTION="))) sscanf(b + 11, "%ldx%ld", &rw, &rh);
      const char *n = e; char nx[1024] = "";
      while (*n) { n += strspn(n, "\r\n"); const char *ne = n + strcspn(n, "\r\n"); const char *s = n; while (s < ne && (*s == ' ' || *s == '\t')) s++;
        if (s < ne && *s != '#') { const char *t = ne; while (t > s && (t[-1] == ' ' || t[-1] == '\t')) t--; snprintf(nx, sizeof nx, "%.*s", (int)(t - s), s); break; } n = ne; }
      double score = (double)rw * rh * 1e5 + bw / 1000;
      if (nx[0] && score > best) { best = score; resolve_url(master, nx, out, cap); }
    }
    p = *e ? e + 1 : NULL;
  }
  return out[0] != 0;
}
typedef struct { Job *j; cJSON *o; } HlsReq;
static void on_hls(int st, const unsigned char *body, size_t len, void *ud) {
  HlsReq *r = ud; char top[2048] = "";
  if (st >= 200 && st < 300 && hls_top(js_str(r->o, "hls", ""), (const char *)body, top, sizeof top)) {
    cJSON_AddStringToObject(r->o, "master", js_str(r->o, "hls", "")); cJSON_ReplaceItemInObjectCaseSensitive(r->o, "hls", cJSON_CreateString(top)); }
  send(r->j, r->o); job_unref(r->j); free(r);
}
static void reply(Job *j, cJSON *o) {
  if (j->sent) { cJSON_Delete(o); return; }
#ifdef SB_PHONE
  if (*js_str(o, "hls", "") && !j->lq) { HlsReq *r = malloc(sizeof *r); r->j = j; r->o = o; j->refs++;
    net_get_timeout(js_str(o, "hls", ""), 4000, on_hls, r); return; }
#else
  if (!*js_str(o, "url", "") && *js_str(o, "hls", "") && !j->lq) { HlsReq *r = malloc(sizeof *r); r->j = j; r->o = o; j->refs++;
    net_get_timeout(js_str(o, "hls", ""), 4000, on_hls, r); return; }
#endif
  send(j, o);
}

/* ---- YouTube: Innertube's Android client (muxed + adaptive DASH), then Piped mirrors -------------- */
typedef void (*YtCb)(cJSON *res, void *ud);  /* res: {lo, hi, len, title, dash:{...}, subs} (owned by the callee) or NULL */
typedef struct { char vid[20], lang[12]; YtCb cb; void *ud; int k, order[NPIPED], n; } YtReq;
static void ui_lang2(char out[8]) {
  const char *l = i18n_lang();
  if (!l || !*l) { strcpy(out, "en"); return; }
  int n = 0; while (l[n] && l[n] != '-' && l[n] != '_' && n < 7) { out[n] = (char)lower(l[n]); n++; }
  out[n] = 0;
  if (!out[0]) strcpy(out, "en");
}
static void lang2_to_iso3(const char *l2, char out[8]) {
  char u[32]; snprintf(u, sizeof u, "/%s-XX", l2 && *l2 ? l2 : "en");
  guess_lang("", u, out);
}
static void xml_esc(const char *s, char *out, size_t cap) {
  size_t o = 0;
  for (; s && *s && o + 6 < cap; s++) {
    if (*s == '&') o += (size_t)snprintf(out + o, cap - o, "&amp;");
    else if (*s == '<') o += (size_t)snprintf(out + o, cap - o, "&lt;");
    else if (*s == '>') o += (size_t)snprintf(out + o, cap - o, "&gt;");
    else if (*s == '"') o += (size_t)snprintf(out + o, cap - o, "&quot;");
    else out[o++] = *s;
  }
  out[o] = 0;
}
static void extract_codecs(const char *mime, char *out, size_t cap) {
  out[0] = 0; const char *c = mime ? strstr(mime, "codecs=\"") : NULL;
  if (!c) return; c += 8; const char *e = strchr(c, '"');
  if (e && (size_t)(e - c) < cap) snprintf(out, cap, "%.*s", (int)(e - c), c);
}
static cJSON *adp_info(const cJSON *f) {
  const char *u = js_str(f, "url", "");
  const cJSON *ir = js_obj(f, "initRange"), *xr = js_obj(f, "indexRange");
  const char *is = js_str(ir, "start", ""), *ie = js_str(ir, "end", "");
  const char *xs = js_str(xr, "start", ""), *xe = js_str(xr, "end", "");
  if (!*u || !*is || !*ie || !*xs || !*xe) return NULL;
  char codecs[48]; extract_codecs(js_str(f, "mimeType", ""), codecs, sizeof codecs);
  cJSON *o = cJSON_CreateObject();
  cJSON_AddStringToObject(o, "url", u);
  cJSON_AddStringToObject(o, "codecs", codecs[0] ? codecs : "avc1.4D401F");
  cJSON_AddNumberToObject(o, "w", js_num(f, "width", 0));
  cJSON_AddNumberToObject(o, "h", js_num(f, "height", 0));
  cJSON_AddNumberToObject(o, "br", js_num(f, "bitrate", 1000000));
  char rg[48];
  snprintf(rg, sizeof rg, "%s-%s", is, ie); cJSON_AddStringToObject(o, "init", rg);
  snprintf(rg, sizeof rg, "%s-%s", xs, xe); cJSON_AddStringToObject(o, "idx", rg);
  return o;
}
static int yt_build_mpd(const cJSON *v, const cJSON *a, int durSec, char *outUrl, size_t cap) {
  if (!v || !a) return 0;
  const char *vu = js_str(v, "url", ""), *au = js_str(a, "url", "");
  if (!*vu || !*au) return 0;
  char *vEsc = malloc(strlen(vu) * 5 + 16), *aEsc = malloc(strlen(au) * 5 + 16);
  char *mpd = malloc(12288);
  if (!vEsc || !aEsc || !mpd) { free(vEsc); free(aEsc); free(mpd); return 0; }
  xml_esc(vu, vEsc, strlen(vu) * 5 + 16);
  xml_esc(au, aEsc, strlen(au) * 5 + 16);
  if (durSec <= 0) durSec = 120;
  int vw = (int)js_num(v, "w", 1280), vh = (int)js_num(v, "h", 720);
  int vbr = (int)js_num(v, "br", 1500000), abr = (int)js_num(a, "br", 128000);
  int n = snprintf(mpd, 12288,
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT%dS\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-on-demand:2011\">\n"
    " <Period duration=\"PT%dS\">\n"
    "  <AdaptationSet id=\"0\" mimeType=\"video/mp4\" segmentAlignment=\"true\" startWithSAP=\"1\">\n"
    "   <Representation id=\"v1\" codecs=\"%s\" width=\"%d\" height=\"%d\" bandwidth=\"%d\">\n"
    "    <BaseURL>%s</BaseURL>\n"
    "    <SegmentBase indexRange=\"%s\"><Initialization range=\"%s\"/></SegmentBase>\n"
    "   </Representation>\n"
    "  </AdaptationSet>\n"
    "  <AdaptationSet id=\"1\" mimeType=\"audio/mp4\" segmentAlignment=\"true\" startWithSAP=\"1\">\n"
    "   <Representation id=\"a1\" codecs=\"%s\" bandwidth=\"%d\">\n"
    "    <BaseURL>%s</BaseURL>\n"
    "    <SegmentBase indexRange=\"%s\"><Initialization range=\"%s\"/></SegmentBase>\n"
    "   </Representation>\n"
    "  </AdaptationSet>\n"
    " </Period>\n"
    "</MPD>\n",
    durSec, durSec,
    js_str(v, "codecs", "avc1.4D401F"), vw > 0 ? vw : 1280, vh > 0 ? vh : 720, vbr > 0 ? vbr : 1500000,
    vEsc, js_str(v, "idx", "0-1"), js_str(v, "init", "0-1"),
    js_str(a, "codecs", "mp4a.40.2"), abr > 0 ? abr : 128000,
    aEsc, js_str(a, "idx", "0-1"), js_str(a, "init", "0-1"));
  int ok = (n > 0 && n < 12288) && hproxy_blob("trailer.mpd", "application/dash+xml", mpd, (size_t)n, outUrl, cap);
  free(vEsc); free(aEsc); free(mpd);
  return ok;
}
static void on_innertube(int st, const unsigned char *body, size_t len, void *ud) {
  (void)len; YtReq *r = ud; cJSON *j = st > 0 ? net_json(body) : NULL, *out = NULL;
  if (j) {
    const char *lo = "", *hi = ""; const cJSON *f;
    cJSON_ArrayForEach(f, js_arr(js_obj(j, "streamingData"), "formats")) {
      const char *u = js_str(f, "url", ""); if (!*u || strncmp(js_str(f, "mimeType", ""), "video/mp4", 9)) continue;
      int itag = (int)js_num(f, "itag", 0);
      if (itag == 22) hi = u; else if (itag == 18) lo = u; else if (!*lo) lo = u;
    }
    /* Adaptive MP4 (avc1 video + mp4a audio) for MPEG-DASH playback when YouTube omits legacy muxed formats */
    const cJSON *v1080 = NULL, *v720 = NULL, *v480 = NULL, *aBest = NULL; int aScore = -1;
    cJSON_ArrayForEach(f, js_arr(js_obj(j, "streamingData"), "adaptiveFormats")) {
      const char *u = js_str(f, "url", ""), *mt = js_str(f, "mimeType", "");
      if (!*u) continue;
      if (!strncmp(mt, "video/mp4", 9) && strstr(mt, "avc1")) {
        int h = (int)js_num(f, "height", 0);
        if (h >= 1000 && !v1080) v1080 = f;
        else if (h >= 680 && h < 1000 && !v720) v720 = f;
        else if (h >= 360 && h < 680 && !v480) v480 = f;
      } else if (!strncmp(mt, "audio/mp4", 9) && strstr(mt, "mp4a")) {
        int sc = 1;
        const cJSON *at = js_obj(f, "audioTrack");
        if (at) {
          const char *aid = js_str(at, "id", "");
          if (r->lang[0] && !strncasecmp(aid, r->lang, strlen(r->lang))) sc = 10;
          else if (js_bool(at, "audioIsDefault", 0)) sc = 5;
        } else sc = 4;
        if (sc > aScore) { aScore = sc; aBest = f; }
      }
    }
    cJSON *dash = NULL;
    if (aBest && (v1080 || v720 || v480)) {
      cJSON *ai = adp_info(aBest);
      if (ai) {
        cJSON *d = cJSON_CreateObject();
        cJSON_AddItemToObject(d, "a", ai);
        cJSON *i1080 = v1080 ? adp_info(v1080) : NULL; if (i1080) cJSON_AddItemToObject(d, "full", i1080);
        cJSON *i720 = v720 ? adp_info(v720) : NULL; if (i720) cJSON_AddItemToObject(d, "hi", i720);
        cJSON *i480 = v480 ? adp_info(v480) : NULL; if (i480) cJSON_AddItemToObject(d, "lo", i480);
        if (i1080 || i720 || i480) dash = d; else cJSON_Delete(d);
      }
    }
    cJSON *subs = cJSON_CreateArray(); const cJSON *c;
    char want3[8] = ""; if (r->lang[0]) lang2_to_iso3(r->lang, want3);
    int hasWant = 0, enIsEng = 0; const char *enUrl = "";
    cJSON_ArrayForEach(c, js_arr(js_obj(js_obj(j, "captions"), "playerCaptionsTracklistRenderer"), "captionTracks")) {
      const char *bu = js_str(c, "baseUrl", ""); if (!*bu) continue;
      const cJSON *nm = js_obj(c, "name"), *runs = js_arr(nm, "runs"), *r0 = runs ? cJSON_GetArrayItem(runs, 0) : NULL;
      const char *snm = js_str(r0, "text", js_str(nm, "simpleText", "English")); if (!*snm) snm = "English";
      char lc[16]; cpy(lc, sizeof lc, js_str(c, "languageCode", "")); for (char *q = lc; *q; q++) *q = (char)lower(*q);
      char lang[8]; if (!strcmp(lc, "en")) strcpy(lang, "eng"); else if (strlen(lc) == 2) lang2_to_iso3(lc, lang); else cpy(lang, sizeof lang, lc);
      if (want3[0] && !strcmp(lang, want3)) hasWant = 1;
      if (!*enUrl || (!enIsEng && !strcmp(lang, "eng"))) { enUrl = bu; enIsEng = !strcmp(lang, "eng"); }
      cJSON *s = cJSON_CreateObject(); cJSON_AddStringToObject(s, "name", snm); cJSON_AddStringToObject(s, "lang", lang); cJSON_AddStringToObject(s, "url", bu); cJSON_AddStringToObject(s, "kind", "timedtext");
      cJSON_AddItemToArray(subs, s);
    }
    /* Synthesize a YouTube auto-translated UI-language caption track when captions exist without a native UI-language track */
    if (r->lang[0] && strcmp(r->lang, "en") && !hasWant && *enUrl && strlen(enUrl) < 1480) {
      char tu[1536]; snprintf(tu, sizeof tu, "%s&tlang=%s", enUrl, r->lang);
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "name", i18n_lang_name(r->lang));
      cJSON_AddStringToObject(s, "lang", want3);
      cJSON_AddStringToObject(s, "url", tu);
      cJSON_AddStringToObject(s, "kind", "timedtext");
      cJSON_AddItemToArray(subs, s);
    }
    if (*lo || *hi || dash || cJSON_GetArraySize(subs)) {
      out = cJSON_CreateObject(); cJSON_AddStringToObject(out, "lo", lo); cJSON_AddStringToObject(out, "hi", hi);
      cJSON_AddNumberToObject(out, "len", js_numstr(js_obj(j, "videoDetails"), "lengthSeconds", 0)); /* to match it against IMDb's cuts */
      cJSON_AddStringToObject(out, "title", js_str(js_obj(j, "videoDetails"), "title", ""));
      if (dash) cJSON_AddItemToObject(out, "dash", dash);
      cJSON_AddItemToObject(out, "subs", subs);
    } else { cJSON_Delete(dash); cJSON_Delete(subs); }
    net_json_free(j);
  }
  r->cb(out, r->ud); free(r);
}
static void yt_innertube(const char *vid, YtCb cb, void *ud) {
  YtReq *r = calloc(1, sizeof *r); cpy(r->vid, sizeof r->vid, vid); ui_lang2(r->lang); r->cb = cb; r->ud = ud;
  char gl[4] = "US"; if (strcmp(r->lang, "en") && strlen(r->lang) == 2) { gl[0] = (char)(r->lang[0] >= 'a' && r->lang[0] <= 'z' ? r->lang[0] - 32 : r->lang[0]); gl[1] = (char)(r->lang[1] >= 'a' && r->lang[1] <= 'z' ? r->lang[1] - 32 : r->lang[1]); gl[2] = 0; }
  char body[512]; snprintf(body, sizeof body, "{\"videoId\":\"%s\",\"context\":{\"client\":{\"clientName\":\"ANDROID\",\"clientVersion\":\"" YT_VER "\",\"androidSdkVersion\":34,\"hl\":\"%s\",\"gl\":\"%s\"}},\"contentCheckOk\":true,\"racyCheckOk\":true}", vid, r->lang, gl);
  net_post_hdr_t("https://www.youtube.com/youtubei/v1/player?prettyPrint=false", body, "application/json",
                 "User-Agent: " YT_UA "\nX-Youtube-Client-Name: 3\nX-Youtube-Client-Version: " YT_VER, 10000, on_innertube, r);
}
static void piped_try(YtReq *r);
static void on_piped(int st, const unsigned char *body, size_t len, void *ud) {
  YtReq *r = ud; int ii = r->order[r->k]; cJSON *j = st > 0 ? net_json(body) : NULL;
  const char *lo = "", *hi = ""; int hiQ = 0; const cJSON *v;
  cJSON_ArrayForEach(v, js_arr(j, "videoStreams")) {
    if (js_bool(v, "videoOnly", 0) || !*js_str(v, "url", "") || strncmp(js_str(v, "mimeType", ""), "video/mp4", 9)) continue;
    int q = atoi(js_str(v, "quality", "0"));
    if (q >= 480) { if (q > hiQ) { hi = js_str(v, "url", ""); hiQ = q; } } else if (!*lo) lo = js_str(v, "url", ""); /* (the sharpest one at 480 or more, whatever the list's order) */
  }
  if (*lo || *hi) {
    cJSON *out = cJSON_CreateObject(); cJSON_AddStringToObject(out, "lo", lo); cJSON_AddStringToObject(out, "hi", hi); cJSON_AddItemToObject(out, "subs", cJSON_CreateArray());
    pipedGood = ii; pipedBad[ii] = 0; fprintf(stderr, "[yt] piped ok via %s\n", PIPED[ii]);
    net_json_free(j); r->cb(out, r->ud); free(r); return;
  }
  if (!j) pipedBad[ii] = now_s(); /* network or parse failure: this mirror cools down */
  net_json_free(j); r->k++; piped_try(r);
}
static void piped_try(YtReq *r) {
  if (r->k >= r->n) { r->cb(NULL, r->ud); free(r); return; }
  char u[256]; snprintf(u, sizeof u, "%s/streams/%s", PIPED[r->order[r->k]], r->vid);
  net_get_hdr(u, "User-Agent: " WEB_UA "\nAccept: */*", on_piped, r);
}
static void yt_piped(const char *vid, YtCb cb, void *ud) {
  YtReq *r = calloc(1, sizeof *r); cpy(r->vid, sizeof r->vid, vid); r->cb = cb; r->ud = ud;
  double t = now_s(); int fresh[NPIPED], nf = 0, cool[NPIPED], nc = 0; /* throttled mirrors only as a last resort */
#define PUSH(i) do { if (pipedBad[i] && t - pipedBad[i] < 180) cool[nc++] = (i); else fresh[nf++] = (i); } while (0)
  if (pipedGood >= 0) PUSH(pipedGood);
  for (int i = 0; i < NPIPED; i++) if (i != pipedGood) PUSH(i);
#undef PUSH
  for (int i = 0; i < nf; i++) r->order[r->n++] = fresh[i];
  for (int i = 0; i < nc; i++) r->order[r->n++] = cool[i];
  piped_try(r);
}
/* one YouTube video: the low or high MP4 (cached 2 h; a dead one is left alone for 3 min) */
typedef void (*YtUrlCb)(Job *j, const char *url, const char *err);
typedef struct { Job *j; char vid[20]; YtUrlCb cb; } YtRes;
/* the background trailer: the sharpest MP4 there is (1080p, else 720p, else 480p), the low one first only on a connection
   measured slow (under 8 Mb/s: Settings, the best stream); the TV decodes the picture itself, the cost is the download */
static int bg_slow(void) { double m = best_net_mbps(); return m > 0 && m < 8; }
static int tr_qual_pref(void) {
  const char *q = store_get("trailerQuality", "auto");
  if (!strcmp(q, "480p")) return 480;
  if (!strcmp(q, "720p")) return 720;
  if (!strcmp(q, "1080p")) return 1080;
  return 0; /* auto */
}
static const char *yt_pick(const cJSON *c, int lq) {
  (void)lq;
  const char *lo = js_str(c, "lo", ""), *hi = js_str(c, "hi", "");
  int qp = tr_qual_pref();
  if (qp == 480) return *lo ? lo : hi;
  if (qp == 720 || qp == 1080) return *hi ? hi : lo;
  return bg_slow() ? (*lo ? lo : hi) : (*hi ? hi : lo);
}
static void yt_res_done(YtRes *r, cJSON *res) {
  if (res) { const char *u = yt_pick(res, r->j->lq); memo_put(ytCache, r->vid, res); r->cb(r->j, u, *u ? "" : "no format"); }
  else { memo_put(ytFail, r->vid, cJSON_CreateTrue()); fprintf(stderr, "[yt] %s unresolved\n", r->vid); r->cb(r->j, "", "unavailable"); }
  job_unref(r->j); free(r);
}
static void on_res_piped(cJSON *res, void *ud) { yt_res_done(ud, res); }
static void on_res_inner(cJSON *res, void *ud) { YtRes *r = ud; if (res) yt_res_done(r, res); else yt_piped(r->vid, on_res_piped, r); }
static void yt_resolve(Job *j, const char *vid, YtUrlCb cb) {
  if (!valid_yt(vid)) { cb(j, "", "bad id"); return; }
  const cJSON *c = memo_get(ytCache, vid, 2 * 3600);
  if (c) { const char *u = yt_pick(c, j->lq); cb(j, u, *u ? "" : "no format"); return; }
  if (memo_get(ytFail, vid, 180)) { cb(j, "", "unavailable"); return; } /* mirror outages recover: asked again after 3 min */
  YtRes *r = calloc(1, sizeof *r); r->j = j; j->refs++; cpy(r->vid, sizeof r->vid, vid); r->cb = cb;
  yt_innertube(vid, on_res_inner, r);
}

/* ---- IMDb ----------------------------------------------------------------------------------------- */
static int score(const cJSON *v) {
  const char *nm = js_str(v, "name", ""); int run = (int)js_num(v, "run", 0);
  char low[256]; size_t i = 0; for (; nm[i] && i < sizeof low - 1; i++) low[i] = (char)lower(nm[i]); low[i] = 0;
  return (js_bool(v, "trailer", 0) ? 100 : 0) + (strstr(low, "official") ? 20 : 0) + (strstr(low, "trailer") ? 10 : 0) + (run >= 50 ? 5 : 0) + (cJSON_GetArraySize(js_arr(v, "subs")) ? 15 : 0);
}
/* the videos worth playing, best first: real trailers, "official" ones, captions, a sane length (no 15 s teasers) */
static cJSON *imdb_list(const cJSON *j) {
  const cJSON *e; cJSON *list = cJSON_CreateArray();
  cJSON_ArrayForEach(e, js_arr(js_obj(js_obj(js_obj(j, "data"), "title"), "primaryVideos"), "edges")) {
    const cJSON *n = js_obj(e, "node"); if (!n) continue;
    const char *ct = js_str(js_obj(n, "contentType"), "id", "");
    cJSON *v = cJSON_CreateObject(), *subs = cJSON_CreateArray(); const cJSON *t;
    cJSON_ArrayForEach(t, js_arr(n, "timedTextTracks")) {
      const char *u = js_str(t, "url", ""); if (!*u) continue;
      const char *snm = js_str(js_obj(t, "displayName"), "value", "English"); char lang[8]; guess_lang(snm, u, lang);
      cJSON *s = cJSON_CreateObject(); cJSON_AddStringToObject(s, "name", snm); cJSON_AddStringToObject(s, "lang", lang); cJSON_AddStringToObject(s, "url", u); cJSON_AddStringToObject(s, "kind", "srt");
      cJSON_AddItemToArray(subs, s);
    }
    const char *lo = "", *hi = "", *full = "", *hls = ""; const cJSON *pu;
    cJSON_ArrayForEach(pu, js_arr(n, "playbackURLs")) {
      const char *d = js_str(pu, "videoDefinition", ""), *m = js_str(pu, "mimeType", ""), *u = js_str(pu, "url", "");
      /* IMDb's newer MP4s mark only ~2 keyframes per trailer, so every seek restarted it; their HLS is cut in ~12 s
         segments that each start on a keyframe, and webOS plays HLS itself. HLS first, the MP4 as the fallback */
      if (!strcmp(m, "application/x-mpegurl") && *u) { hls = u; continue; }
      if (strcmp(m, "video/mp4") || !*u) continue;
      if (!strcmp(d, "DEF_480p") || (!strcmp(d, "DEF_SD") && !*lo)) lo = u;
      else if (!strcmp(d, "DEF_720p")) hi = u;
      else if (!strcmp(d, "DEF_1080p")) full = u;
      else if (!strcmp(d, "DEF_240p") && !*lo) lo = u;
    }
    cJSON_AddStringToObject(v, "name", js_str(js_obj(n, "name"), "value", "Trailer")); cJSON_AddNumberToObject(v, "run", js_num(js_obj(n, "runtime"), "value", 0));
    cJSON_AddBoolToObject(v, "trailer", strstr(ct, "trailer") != NULL);
    cJSON_AddStringToObject(v, "lo", lo); cJSON_AddStringToObject(v, "hi", hi); cJSON_AddStringToObject(v, "full", full); cJSON_AddStringToObject(v, "hls", hls);
    cJSON_AddItemToObject(v, "subs", subs);
    if (*lo || *hi || *full) cJSON_AddItemToArray(list, v); else cJSON_Delete(v);
  }
  /* a stable sort (at most 10) */
  int n = cJSON_GetArraySize(list); if (n < 2) return list;
  cJSON **a = malloc(n * sizeof *a); int *sc = malloc(n * sizeof *sc);
  for (int i = 0; i < n; i++) { a[i] = cJSON_DetachItemFromArray(list, 0); sc[i] = score(a[i]); }
  for (int i = 1; i < n; i++) { cJSON *x = a[i]; int s = sc[i], k = i - 1; while (k >= 0 && sc[k] < s) { a[k + 1] = a[k]; sc[k + 1] = sc[k]; k--; } a[k + 1] = x; sc[k + 1] = s; }
  for (int i = 0; i < n; i++) cJSON_AddItemToArray(list, a[i]);
  free(a); free(sc); return list;
}
static void decide(Job *j);
static void imdb_done(Job *j, cJSON *list) { j->imdbList = list; if (++j->got == j->need) decide(j); }
static void imdb_ask(Job *j);
static void on_imdb(int st, const unsigned char *body, size_t len, void *ud) {
  Job *j = ud; cJSON *r = st > 0 ? net_json(body) : NULL;
  if (!r && ++j->imdbTry < 2) { j->imdbRetryAt = now_s() + 1.2; return; } /* a dropped request: asked once more (the ref stays for the retry) */
  cJSON *list = imdb_list(r); int n = cJSON_GetArraySize(list);
  if (n) { memo_put(imdbCache, j->imdb, cJSON_Duplicate(list, 1)); memo_del(imdbFail, j->imdb); }
  else if (js_obj(js_obj(r, "data"), "title")) memo_put(imdbFail, j->imdb, cJSON_CreateTrue()); /* a real "no videos", not a failed request */
  fprintf(stderr, "[trailer] imdb %s -> %d video(s)%s%s\n", j->imdb, n, n ? " best=" : "", n ? js_str(cJSON_GetArrayItem(list, 0), "name", "") : "");
  cJSON_Delete(r);
  if (!n) { cJSON_Delete(list); list = NULL; }
  imdb_done(j, list); job_unref(j);
}
static void imdb_ask(Job *j) {
  char q[512]; snprintf(q, sizeof q, "query{title(id:\"%s\"){primaryVideos(first:10){edges{node{name{value} runtime{value} contentType{id} playbackURLs{url mimeType videoDefinition} timedTextTracks{url type displayName{value}}}}}}}", j->imdb);
  cJSON *b = cJSON_CreateObject(); cJSON_AddStringToObject(b, "query", q); char *body = cJSON_PrintUnformatted(b); cJSON_Delete(b);
  net_post_hdr_t(IMDB_GQL, body, "application/json", "x-imdb-client-name: imdb-web-next\nUser-Agent: Mozilla/5.0", 10000, on_imdb, j);
  free(body);
}
static void imdb_trailers(Job *j) {
  if (noImdb < 0) { const char *e = getenv("SB_TRAILER_NOIMDB"); noImdb = e && *e && *e != '0'; }
  if (noImdb || !valid_tt(j->imdb, 5, 10)) { imdb_done(j, NULL); return; }
  const cJSON *c = memo_get(imdbCache, j->imdb, 3 * 3600);
  if (c) { imdb_done(j, cJSON_Duplicate(c, 1)); return; }
  if (memo_get(imdbFail, j->imdb, 600)) { imdb_done(j, NULL); return; }
  j->refs++; imdb_ask(j);
}

/* ---- YouTube cuts that have captions: [{id, len, subs}] (side by side, 6 s at most, cached 1 h: the
   caption URLs are signed and expire) ----------------------------------------------------------------- */
static void caps_fin(Job *j) {
  if (j->capsFired) return; j->capsFired = 1;
  if (++j->got == j->need) decide(j);
  job_unref(j); /* the 6 s timer's ref */
}
typedef struct { Job *j; char id[20]; } CapReq;
static void on_cap(cJSON *yd, void *ud) {
  CapReq *r = ud; Job *j = r->j; cJSON *v = NULL;
  if (yd && cJSON_GetArraySize(js_arr(yd, "subs")) && js_num(yd, "len", 0) > 0) {
    v = cJSON_CreateObject(); cJSON_AddStringToObject(v, "id", r->id); cJSON_AddNumberToObject(v, "len", js_num(yd, "len", 0)); cJSON_AddItemToObject(v, "subs", cJSON_Duplicate(js_arr(yd, "subs"), 1)); }
  memo_put(ytCap, r->id, v ? cJSON_Duplicate(v, 1) : cJSON_CreateNull());
  cJSON_Delete(yd);
  if (v) { if (!j->capsFired) cJSON_AddItemToArray(j->caps, v); else cJSON_Delete(v); }
  if (--j->capsLeft == 0) caps_fin(j);
  job_unref(j); free(r);
}
static void yt_captioned(Job *j) {
  int n = j->nyt < 5 ? j->nyt : 5; j->caps = cJSON_CreateArray(); j->capsLeft = n; j->capsFired = 0;
  j->refs++; j->capsCapAt = now_s() + 6;
  for (int i = 0; i < n; i++) {
    const cJSON *c = memo_get(ytCap, j->yt[i], 3600);
    if (c) { if (!cJSON_IsNull(c)) cJSON_AddItemToArray(j->caps, cJSON_Duplicate(c, 1)); j->capsLeft--; continue; }
    CapReq *r = calloc(1, sizeof *r); r->j = j; j->refs++; cpy(r->id, sizeof r->id, j->yt[i]);
    yt_innertube(j->yt[i], on_cap, r);
  }
  if (j->capsLeft == 0) caps_fin(j);
}

/* ---- Localized UI-language trailers via YouTube Innertube Search + Adaptive DASH ------------------ */
typedef struct { const char *lang, *gl, *kw, *req, *dub; } LocSpec;
static const LocSpec LOCS[] = {
  { "hu", "HU", "magyar elozetes",    "magyar|elozetes|előzetes|szinkron|feliratos",           "szinkron|magyar nyelv|magyarul" },
  { "de", "DE", "deutsch trailer",    "deutsch|german|trailer",                                "deutsch|german" },
  { "fr", "FR", "bande annonce vf",   "bande annonce|bande-annonce|vf|vostfr|français|francais", "vf|français|francais" },
  { "es", "ES", "trailer espanol",    "español|espanol|latino|castellano|tráiler|trailer",     "español|espanol|latino|castellano|doblado" },
  { "it", "IT", "trailer italiano",   "italiano|ita|trailer",                                  "italiano|ita" },
  { "pl", "PL", "zwiastun pl",        "zwiastun|polski|lektor|dubbing",                        "dubbing|lektor|polski" },
  { "pt", "BR", "trailer dublado",    "dublado|legendado|português|portugues|trailer",         "dublado|português|portugues" },
  { "ro", "RO", "trailer subtitrat",  "subtitrat|romana|română|dublat|trailer",                "dublat|romana|română" },
  { "cs", "CZ", "cz trailer",         "cz|dabing|česky|cesky|titulky|trailer",                 "dabing|česky|cesky" },
  { "sk", "SK", "sk trailer",         "sk|dabing|slovensky|trailer",                           "dabing|slovensky" },
  { "tr", "TR", "turkce fragman",     "fragman|türkçe|turkce|dublaj|altyaz",                   "dublaj|türkçe|turkce" },
  { "ru", "RU", "русский трейлер",    "трейлер|русск|дубляж",                                  "дубляж|русск" },
  { "uk", "UA", "український трейлер","трейлер|українськ|дубляж",                              "дубляж|українськ" },
  { "nl", "NL", "nederlands trailer", "nederlands|gesproken|trailer",                          "nederlands|gesproken" },
  { "ar", "SA", "إعلان مترجم",        "إعلان|اعلان|مترجم|مدبلج",                               "مدبلج|مترجم" },
  { "ja", "JP", "日本語 予告",         "予告|吹替|日本語",                                      "吹替|日本語" },
  { "ko", "KR", "한국어 예고편",       "예고편|한국어|더빙",                                    "더빙|한국어" },
  { "zh", "TW", "中文 预告",           "預告|预告|中文|國語|国语",                              "國語|国语|中文" },
};
static const LocSpec *loc_spec(const char *lang) {
  for (size_t i = 0; i < sizeof LOCS / sizeof LOCS[0]; i++) if (!strcmp(LOCS[i].lang, lang)) return &LOCS[i];
  return NULL;
}
static int has_any_tok(const char *low, const char *pipeList) {
  if (!low || !pipeList || !*pipeList) return 0;
  char buf[256]; cpy(buf, sizeof buf, pipeList);
  for (char *p = buf; p && *p; ) {
    char *bar = strchr(p, '|'); if (bar) *bar = 0;
    if (*p && strstr(low, p)) return 1;
    p = bar ? bar + 1 : NULL;
  }
  return 0;
}
static void to_lower_utf8(const char *s, char *out, size_t cap) {
  size_t i = 0;
  for (; s && s[i] && i + 1 < cap; i++) {
    unsigned char c = (unsigned char)s[i];
    out[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : (char)c;
  }
  out[i] = 0;
}
static int title_word_hits(const char *candLow, const char *title) {
  if (!title || !*title) return 0;
  char tl[200]; to_lower_utf8(title, tl, sizeof tl);
  int hits = 0;
  for (const char *p = tl; *p; ) {
    while (*p && ((unsigned char)*p < 0x80 && !((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9')))) p++;
    const char *s = p;
    while (*p && ((unsigned char)*p >= 0x80 || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9'))) p++;
    size_t len = (size_t)(p - s);
    if (len >= 3) {
      char w[64]; if (len >= sizeof w) len = sizeof w - 1;
      memcpy(w, s, len); w[len] = 0;
      if (strcmp(w, "the") && strcmp(w, "and") && strcmp(w, "for") && strstr(candLow, w)) hits++;
    }
  }
  return hits;
}
typedef struct { char vid[20]; int score; } LocCand;
static void loc_walk(const cJSON *node, const LocSpec *sp, const char *title, const char *origTitle, LocCand *best) {
  if (!node) return;
  if (cJSON_IsObject(node)) {
    const cJSON *vr = js_obj(node, "videoWithContextRenderer");
    if (!vr) vr = js_obj(node, "videoRenderer");
    if (!vr) vr = js_obj(node, "compactVideoRenderer");
    if (vr) {
      const char *vid = js_str(vr, "videoId", "");
      if (valid_yt(vid)) {
        char ttl[256] = ""; size_t o = 0;
        const cJSON *runs = js_arr(js_obj(vr, "headline"), "runs");
        if (!runs) runs = js_arr(js_obj(vr, "title"), "runs");
        const cJSON *r;
        cJSON_ArrayForEach(r, runs) { const char *t = js_str(r, "text", ""); if (*t && o + 2 < sizeof ttl) o += (size_t)snprintf(ttl + o, sizeof ttl - o, "%s", t); }
        if (!ttl[0]) cpy(ttl, sizeof ttl, js_str(js_obj(vr, "title"), "simpleText", ""));
        if (ttl[0]) {
          char low[256]; to_lower_utf8(ttl, low, sizeof low);
          static const char *NOISE = "reaction|review|kritika|elemz|explained|breakdown|ending|parody|paródia|gameplay|soundtrack|full movie|teljes film|behind the scenes|interview|interjú|clip|scene|jelenet";
          if (!has_any_tok(low, NOISE)) {
            int reqOk = sp ? has_any_tok(low, sp->req) : (strstr(low, "trailer") != NULL);
            int th = title_word_hits(low, title);
            if (!th && origTitle && *origTitle) th = title_word_hits(low, origTitle);
            if (reqOk && th > 0) {
              int sc = 50 + th * 15;
              if (sp && has_any_tok(low, sp->dub)) sc += 35;
              if (strstr(low, "official") || strstr(low, "hivatalos") || strstr(low, "új") || strstr(low, "végső")) sc += 15;
              if (strstr(low, "feliratos") || strstr(low, "vostfr") || strstr(low, "subtitrat")) sc -= 12;
              if (strstr(low, "teaser") || strstr(low, "ízelítő")) sc -= 5;
              if (sc > best->score) { best->score = sc; cpy(best->vid, sizeof best->vid, vid); }
            }
          }
        }
      }
    }
    for (const cJSON *c = node->child; c; c = c->next) loc_walk(c, sp, title, origTitle, best);
  } else if (cJSON_IsArray(node)) {
    for (const cJSON *c = node->child; c; c = c->next) loc_walk(c, sp, title, origTitle, best);
  }
}
static void loc_fin(Job *j, cJSON *res) {
  if (j->locFired) { cJSON_Delete(res); return; }
  j->locFired = 1; j->locRes = res;
  if (++j->got == j->need) decide(j);
  job_unref(j); /* the timer/task ref */
}
static void on_loc_yt(cJSON *res, void *ud) {
  Job *j = ud;
  if (j->cancelled) { cJSON_Delete(res); loc_fin(j, NULL); job_unref(j); return; }
  int len = res ? (int)js_num(res, "len", 0) : 0;
  int ok = res && len >= 35 && len <= 290 && (js_obj(res, "dash") || *js_str(res, "hi", "") || *js_str(res, "lo", ""));
  char ck[96]; snprintf(ck, sizeof ck, "%s|%s", j->imdb[0] ? j->imdb : j->title, j->lang);
  if (ok) memo_put(locCache, ck, cJSON_Duplicate(res, 1));
  else { memo_put(locCache, ck, cJSON_CreateNull()); cJSON_Delete(res); res = NULL; }
  fprintf(stderr, "[trailer] loc(%s) %s -> %s (%ds)\n", j->lang, j->title, ok ? js_str(res, "title", "ok") : "none", len);
  loc_fin(j, res);
  job_unref(j);
}
static void on_loc_search(int st, const unsigned char *body, size_t len, void *ud) {
  (void)len; Job *j = ud;
  j->locNet = 0;
  if (j->cancelled) { loc_fin(j, NULL); job_unref(j); return; }
  if (j->locFired) { job_unref(j); return; }
  cJSON *r = st == 200 ? net_json(body) : NULL;
  LocCand best; memset(&best, 0, sizeof best); best.score = -1;
  if (r) { loc_walk(r, loc_spec(j->lang), j->title, j->origTitle, &best); net_json_free(r); }
  if (best.vid[0]) {
    j->refs++;
    yt_innertube(best.vid, on_loc_yt, j);
  } else {
    char ck[96]; snprintf(ck, sizeof ck, "%s|%s", j->imdb[0] ? j->imdb : j->title, j->lang);
    memo_put(locCache, ck, cJSON_CreateNull());
    loc_fin(j, NULL);
  }
  job_unref(j);
}
static void loc_start(Job *j) {
  char ck[96]; snprintf(ck, sizeof ck, "%s|%s", j->imdb[0] ? j->imdb : j->title, j->lang);
  const cJSON *c = memo_get(locCache, ck, 2 * 3600);
  j->locFired = 0; j->refs++; j->locCapAt = now_s() + 4.5;
  if (c) { loc_fin(j, cJSON_IsNull(c) ? NULL : cJSON_Duplicate(c, 1)); return; }
  const LocSpec *sp = loc_spec(j->lang);
  const char *kw = sp ? sp->kw : "trailer";
  const char *gl = sp ? sp->gl : "US";
  char qraw[256]; snprintf(qraw, sizeof qraw, "%s %s %s", j->title, j->year, kw);
  cJSON *b = cJSON_CreateObject();
  cJSON_AddStringToObject(b, "query", qraw);
  cJSON *ctx = cJSON_AddObjectToObject(b, "context");
  cJSON *cl = cJSON_AddObjectToObject(ctx, "client");
  cJSON_AddStringToObject(cl, "clientName", "ANDROID");
  cJSON_AddStringToObject(cl, "clientVersion", YT_VER);
  cJSON_AddNumberToObject(cl, "androidSdkVersion", 34);
  cJSON_AddStringToObject(cl, "hl", j->lang);
  cJSON_AddStringToObject(cl, "gl", gl);
  char *body = cJSON_PrintUnformatted(b); cJSON_Delete(b);
  j->refs++;
  j->locNet = body ? net_post_hdr_t("https://www.youtube.com/youtubei/v1/search?prettyPrint=false", body, "application/json",
                                    "User-Agent: " YT_UA "\nX-Youtube-Client-Name: 3\nX-Youtube-Client-Version: " YT_VER, 4500, on_loc_search, j) : 0;
  if (!j->locNet) {
    free(body); job_unref(j); loc_fin(j, NULL); return;
  }
  free(body);
}
static int yt_pick_stream(const cJSON *res, char *outUrl, size_t cap) {
  outUrl[0] = 0; if (!res) return 0;
  const cJSON *dash = js_obj(res, "dash");
  if (dash) {
    const cJSON *a = js_obj(dash, "a"), *vfull = js_obj(dash, "full"), *vhi = js_obj(dash, "hi"), *vlo = js_obj(dash, "lo");
    int qp = tr_qual_pref();
    const cJSON *v = qp == 480 ? (vlo ? vlo : vhi ? vhi : vfull)
                   : qp == 720 ? (vhi ? vhi : vlo ? vlo : vfull)
                   : qp == 1080 ? (vfull ? vfull : vhi ? vhi : vlo)
                   : bg_slow() ? (vlo ? vlo : vhi ? vhi : vfull)
                   : (vfull ? vfull : vhi ? vhi : vlo);
    if (v && a && yt_build_mpd(v, a, (int)js_num(res, "len", 120), outUrl, cap)) return 1;
  }
  const char *u = yt_pick(res, 0);
  if (*u) { cpy(outUrl, cap, u); return 1; }
  return 0;
}

/* ---- the answer ------------------------------------------------------------------------------------ */
static const char *imdb_best_mp4(const cJSON *v) {
  const char *lo = js_str(v, "lo", ""), *hi = js_str(v, "hi", ""), *full = js_str(v, "full", "");
  int qp = tr_qual_pref();
  return qp == 480 ? (*lo ? lo : *hi ? hi : full)
       : qp == 720 ? (*hi ? hi : *lo ? lo : full)
       : qp == 1080 ? (*full ? full : *hi ? hi : lo)
       : bg_slow() ? (*lo ? lo : *hi ? hi : full)
       : (*full ? full : *hi ? hi : lo);
}
static void imdb_reply(Job *j, const cJSON *v, const cJSON *subs) {
  const char *lo = js_str(v, "lo", ""), *hi = js_str(v, "hi", ""), *full = js_str(v, "full", "");
  const char *u = imdb_best_mp4(v);
  cJSON *o = cJSON_CreateObject(); cJSON_AddStringToObject(o, "url", u); cJSON_AddStringToObject(o, "hls", js_str(v, "hls", ""));
  { /* always keep lower MP4 definitions sharpest-first so both background & fullscreen trailers can step down on error or stutter */
    cJSON *dn = cJSON_AddArrayToObject(o, "down"); const char *all[3] = { full, hi, lo }; int past = 0;
    for (int i = 0; i < 3; i++) { if (all[i] == u || (*u && !strcmp(all[i], u))) { past = 1; continue; } if (past && *all[i]) cJSON_AddItemToArray(dn, cJSON_CreateString(all[i])); } }
  cJSON_AddStringToObject(o, "name", js_str(v, "name", "Trailer")); cJSON_AddNumberToObject(o, "runtime", js_num(v, "run", 0)); cJSON_AddStringToObject(o, "source", "imdb");
  cJSON_AddItemToObject(o, "subs", subs ? cJSON_Duplicate(subs, 1) : cJSON_CreateArray());
  reply(j, o);
}
static cJSON *err_obj(const char *e) { cJSON *o = cJSON_CreateObject(); cJSON_AddStringToObject(o, "err", e); return o; }
static void on_yt_url(Job *j, const char *url, const char *err) {
  const cJSON *c = memo_get(ytCache, j->yt[0], 1e9), *subs = js_arr(c, "subs");
  char chosen[2048] = "";
  if (*url) cpy(chosen, sizeof chosen, url);
  else if (c) yt_pick_stream(c, chosen, sizeof chosen);
  if (!chosen[0]) { reply(j, err_obj(*err ? err : "unavailable")); return; }
  cJSON *o = cJSON_CreateObject(); cJSON_AddStringToObject(o, "url", chosen); cJSON_AddStringToObject(o, "name", "Trailer"); cJSON_AddStringToObject(o, "source", "youtube");
  { const char *lo = js_str(c, "lo", ""); if (*lo && strcmp(lo, chosen)) { cJSON *dn = cJSON_AddArrayToObject(o, "down"); cJSON_AddItemToArray(dn, cJSON_CreateString(lo)); } }
  cJSON_AddItemToObject(o, "subs", subs ? cJSON_Duplicate(subs, 1) : cJSON_CreateArray());
  reply(j, o);
}
static void decide(Job *j) {
  if (j->cancelled) { send(j, err_obj("cancelled")); return; }
  const cJSON *list = j->imdbList; int nl = cJSON_GetArraySize(list), nc = cJSON_GetArraySize(j->caps);
  /* Prefer UI-language localized trailer when available, with IMDb MP4 queued as automatic fallback */
  if (j->locRes) {
    char locUrl[2048];
    if (yt_pick_stream(j->locRes, locUrl, sizeof locUrl)) {
      cJSON *o = cJSON_CreateObject();
      cJSON_AddStringToObject(o, "url", locUrl);
      cJSON *dn = cJSON_AddArrayToObject(o, "down");
      if (nl) {
        const cJSON *v0 = cJSON_GetArrayItem(list, 0);
        const char *im = imdb_best_mp4(v0);
        const char *ilo = js_str(v0, "lo", "");
        if (*im) { cJSON_AddStringToObject(o, "alt", im); cJSON_AddItemToArray(dn, cJSON_CreateString(im)); }
        if (*ilo && strcmp(ilo, im)) cJSON_AddItemToArray(dn, cJSON_CreateString(ilo));
      }
      const char *nm = js_str(j->locRes, "title", "Trailer");
      cJSON_AddStringToObject(o, "name", *nm ? nm : "Trailer");
      cJSON_AddNumberToObject(o, "runtime", js_num(j->locRes, "len", 0));
      cJSON_AddStringToObject(o, "source", "ytloc");
      const cJSON *ls = js_arr(j->locRes, "subs");
      cJSON_AddItemToObject(o, "subs", ls ? cJSON_Duplicate(ls, 1) : cJSON_CreateArray());
      reply(j, o); return;
    }
  }
  if (nl) {
    const cJSON *v0 = cJSON_GetArrayItem(list, 0), *s0 = js_arr(v0, "subs");
    int hasUiSub = 0; char want3[8] = "";
    if (j->lang[0] && strcmp(j->lang, "en")) {
      lang2_to_iso3(j->lang, want3);
      const cJSON *sx; cJSON_ArrayForEach(sx, s0) if (!strcmp(js_str(sx, "lang", ""), want3)) { hasUiSub = 1; break; }
    } else hasUiSub = 1;
    if ((cJSON_GetArraySize(s0) && hasUiSub) || !nc) { imdb_reply(j, v0, s0); return; }
    /* IMDb's trailer lacks captions (or lacks UI-language captions): match a YouTube cut of the same length (±2 s) */
    const cJSON *v;
    cJSON_ArrayForEach(v, list) {
      int run = (int)js_num(v, "run", 0); if (!js_bool(v, "trailer", 0) || !run) continue;
      const cJSON *c; cJSON_ArrayForEach(c, j->caps) { double d = run - js_num(c, "len", 0); if (d <= 2 && d >= -2) { imdb_reply(j, v, js_arr(c, "subs")); return; } }
    }
    imdb_reply(j, v0, cJSON_GetArraySize(s0) ? s0 : NULL); return;
  }
  if (!j->nyt) { reply(j, err_obj("unavailable")); return; }
  yt_resolve(j, j->yt[0], on_yt_url);
}
static void with_yt(Job *j) {
  int wantLoc = j->title[0] && j->lang[0] && strcmp(j->lang, "en");
  j->got = 0; j->need = wantLoc ? 3 : 2;
  if (j->nyt && !j->lq) yt_captioned(j); else { j->caps = cJSON_CreateArray(); j->capsFired = 1; j->got++; } /* no captions to match: no timer either */
  if (wantLoc) loc_start(j);
  imdb_trailers(j);
}

/* ---- every YouTube trailer Cinemeta knows for a title (movie, then series) ------------------------- */
static int add_ids(Job *j, const cJSON *arr) {
  const cJSON *t; cJSON_ArrayForEach(t, arr) { if (j->nyt >= 5) break; const char *s = js_str(t, "source", ""); if (!*s) s = js_str(t, "ytId", "");
    if (!*s || !valid_yt(s)) continue; int dup = 0; for (int i = 0; i < j->nyt; i++) if (!strcmp(j->yt[i], s)) dup = 1;
    if (!dup) cpy(j->yt[j->nyt++], sizeof j->yt[0], s); }
  return j->nyt;
}
static void cine_next(Job *j);
static void on_cine(int st, const unsigned char *body, size_t len, void *ud) {
  (void)len; Job *j = ud; j->cineNet = 0;
  if (j->cancelled) { job_unref(j); return; }
  cJSON *r = st > 0 ? net_json(body) : NULL; const cJSON *m = js_obj(r, "meta");
  j->nyt = 0; add_ids(j, js_arr(m, "trailers")); add_ids(j, js_arr(m, "trailerStreams"));
  cJSON_Delete(r);
  if (j->nyt) { cJSON *ids = cJSON_CreateArray(); for (int i = 0; i < j->nyt; i++) cJSON_AddItemToArray(ids, cJSON_CreateString(j->yt[i])); memo_put(cineYt, j->imdb, ids); with_yt(j); }
  else cine_next(j);
  job_unref(j);
}
static void cine_next(Job *j) {
  static const char *types[] = { "movie", "series" };
  if (j->cancelled) return;
  if (j->cineTi >= 2) { with_yt(j); return; }
  char u[256]; snprintf(u, sizeof u, "https://v3-cinemeta.strem.io/meta/%s/%s.json", types[j->cineTi++], j->imdb);
  j->refs++; j->cineNet = net_get_hdr(u, "User-Agent: " WEB_UA "\nAccept: */*", on_cine, j);
  if (!j->cineNet) { job_unref(j); with_yt(j); }
}
static void cinemeta_yt(Job *j) {
  if (!valid_tt(j->imdb, 1, 20)) { with_yt(j); return; }
  const cJSON *c = memo_get(cineYt, j->imdb, 1e12), *s;
  if (c) { j->nyt = 0; cJSON_ArrayForEach(s, c) if (cJSON_IsString(s) && j->nyt < 8) cpy(j->yt[j->nyt++], sizeof j->yt[0], s->valuestring); with_yt(j); return; }
  cine_next(j);
}

/* ---- the API ----------------------------------------------------------------------------------------- */
static unsigned trailer_find_ex(const char *imdbId, const char *ytIds, const char *title, const char *origTitle, const char *year, int lowQuality, TrailerCb cb, void *ud) {
  Job *j = calloc(1, sizeof *j); j->tok = nextTok++; j->lq = !!lowQuality; j->cb = cb; j->ud = ud; j->refs = 1; j->next = jobs; jobs = j;
  ui_lang2(j->lang);
  cpy(j->imdb, sizeof j->imdb, imdbId);
  cpy(j->title, sizeof j->title, title);
  cpy(j->origTitle, sizeof j->origTitle, origTitle);
  cpy(j->year, sizeof j->year, year);
  snprintf(j->key, sizeof j->key, "%s|%s|%d|%s|%s", j->imdb, ytIds ? ytIds : "", j->lq, store_get("trailerQuality", "auto"), j->lang);
  j->deadline = now_s() + 20; /* the TV can be busy (app start): slow beats failed, but never a hang on a dead upstream */
  const cJSON *tc = memo_get(trCache, j->key, 1800);
  if (tc) { j->sent = 1; j->out = cJSON_Duplicate(tc, 1); j->deliver = 1; j->refs++; }
  else {
    char buf[200]; cpy(buf, sizeof buf, ytIds);
    for (char *s = strtok(buf, ","); s && j->nyt < 8; s = strtok(NULL, ",")) if (valid_yt(s)) cpy(j->yt[j->nyt++], sizeof j->yt[0], s);
    if (j->nyt || !j->imdb[0]) with_yt(j); else cinemeta_yt(j);
  }
  unsigned tok = j->tok; job_unref(j); /* the start's own ref */
  return tok;
}
unsigned trailer_find(const char *imdbId, const char *ytIds, int lowQuality, TrailerCb cb, void *ud) {
  return trailer_find_ex(imdbId, ytIds, "", "", "", lowQuality, cb, ud);
}
unsigned trailer_find_meta(const cJSON *meta, const char *id, int lowQuality, TrailerCb cb, void *ud) {
  /* an addon's trailer given as a plain video address (a stream with a url, not a YouTube id): played as it is */
  { const cJSON *ts = js_arr(meta, "trailerStreams"), *t; if (ts) cJSON_ArrayForEach(t, ts) { const char *u = js_str(t, "url", "");
      if (strncmp(u, "http://", 7) && strncmp(u, "https://", 8)) continue;
      Job *j = calloc(1, sizeof *j); j->tok = nextTok++; j->cb = cb; j->ud = ud; j->sent = 1; j->deliver = 1; j->refs = 1; j->next = jobs; jobs = j;
      cJSON *o = cJSON_CreateObject(); int hls = strstr(u, ".m3u8") != NULL;
      cJSON_AddStringToObject(o, hls ? "hls" : "url", u); if (hls) cJSON_AddStringToObject(o, "url", u);
      cJSON_AddStringToObject(o, "name", js_str(t, "title", js_str(t, "name", "Trailer"))); cJSON_AddStringToObject(o, "source", "addon");
      j->out = o; fprintf(stderr, "[trailer] %s -> the addon's own address\n", id ? id : ""); return j->tok; } }
  char imdb[24], yt[128]; trailer_imdb_id(meta, id, imdb, sizeof imdb); trailer_yt_ids(meta, yt, sizeof yt);
  if (!imdb[0] && !yt[0]) { /* nothing to look up: the answer still comes on a tick */
    Job *j = calloc(1, sizeof *j); j->tok = nextTok++; j->cb = cb; j->ud = ud; j->sent = 1; j->out = err_obj("unavailable"); j->deliver = 1; j->refs = 1; j->next = jobs; jobs = j;
    return j->tok; }
  const char *orig = js_str(meta, "name", "");
  const char *type = js_str(meta, "type", "movie");
  const TmdbLoc *L = (imdb[0] && type[0]) ? tmdb_loc(type, imdb, 0) : NULL;
  const char *title = (L && L->name && L->name[0]) ? L->name : orig;
  char yr[8] = ""; const char *ys = js_str(meta, "year", ""); if (!*ys) ys = js_str(meta, "releaseInfo", "");
  if (ys && strlen(ys) >= 4 && ys[0] >= '1' && ys[0] <= '2') snprintf(yr, sizeof yr, "%.4s", ys);
  return trailer_find_ex(imdb, yt, title, orig, yr, lowQuality, cb, ud);
}
void trailer_cancel(unsigned tok) {
  for (Job *j = jobs; j; j = j->next) if (j->tok == tok) {
    j->cancelled = 1;
    j->imdbRetryAt = 0;
    if (j->cineNet) { unsigned id = j->cineNet; j->cineNet = 0; net_cancel(id); }
    if (j->locNet) { unsigned id = j->locNet; j->locNet = 0; net_cancel(id); }
  }
}
void trailer_tick(void) {
  if (!jobs) return;
  double t = now_s();
  for (Job *j = jobs, *n; j; j = n) {
    j->refs++; /* nothing below may free it while it is looked at */
    if (j->deliver) { deliver(j); j->refs--; }  /* the ref send() took */
    if (j->cancelled) {
      j->imdbRetryAt = 0;
      if (j->caps && !j->capsFired) caps_fin(j);
      if (j->locCapAt > 0 && !j->locFired) loc_fin(j, NULL);
    } else {
      if (!j->sent && t >= j->deadline) { send(j, err_obj("timeout")); deliver(j); j->refs--; }
      if (j->imdbRetryAt && t >= j->imdbRetryAt) { j->imdbRetryAt = 0; imdb_ask(j); }
      if (j->caps && !j->capsFired && t >= j->capsCapAt) caps_fin(j);
      if (j->locCapAt > 0 && !j->locFired && t >= j->locCapAt) loc_fin(j, NULL);
    }
    n = j->next; job_unref(j);
  }
}

/* ---- what a title offers ------------------------------------------------------------------------------ */
const char *trailer_imdb_id(const cJSON *meta, const char *id, char *out, size_t cap) {
  const char *x = js_str(meta, "imdb_id", ""); if (!*x) x = id ? id : ""; if (!*x) x = js_str(meta, "id", "");
  char b[64]; cpy(b, sizeof b, x); char *c = strchr(b, ':'); if (c) *c = 0;
  cpy(out, cap, valid_tt(b, 1, 20) ? b : ""); return out;
}
const char *trailer_yt_ids(const cJSON *meta, char *out, size_t cap) {
  Job tmp; memset(&tmp, 0, sizeof tmp); add_ids(&tmp, js_arr(meta, "trailers")); add_ids(&tmp, js_arr(meta, "trailerStreams"));
  out[0] = 0; for (int i = 0; i < tmp.nyt; i++) { size_t l = strlen(out); snprintf(out + l, cap - l, "%s%s", i ? "," : "", tmp.yt[i]); }
  return out;
}
int trailer_available(const cJSON *meta, const char *id) {
  char b[24];
  return cJSON_GetArraySize(js_arr(meta, "trailers")) > 0 || cJSON_GetArraySize(js_arr(meta, "trailerStreams")) > 0 || *trailer_imdb_id(meta, id, b, sizeof b);
}

/* ---- captions ------------------------------------------------------------------------------------------ */
typedef struct { void (*cb)(Cue *, int, void *); void *ud; } SubReq;
static void on_sub(int st, const unsigned char *body, size_t len, void *ud) {
  SubReq *r = ud; Cue *c = NULL; int n = 0;
  if (st >= 200 && st < 300 && len) n = subs_parse_any((const char *)body, &c);
  if (st < 0) { free(r); return; }
  r->cb(c, n, r->ud); free(r);
}
unsigned trailer_sub_load(const TrailerSub *s, void (*cb)(Cue *, int, void *), void *ud) {
  SubReq *r = malloc(sizeof *r); r->cb = cb; r->ud = ud;
  return net_get_hdr(s->url, is_yt_host(s->url) ? "User-Agent: " YT_UA "\nAccept: */*" : "User-Agent: " WEB_UA "\nAccept: */*", on_sub, r);
}
