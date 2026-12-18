#include "core/credits.h"
#include "core/tmdb.h"
#include "core/store.h"
#include "core/json.h"
#include "core/net.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MAXC 60
#define KEEP 6
#define DISK_AGE (3 * 86400)
typedef struct { char id[24], type[12]; int state; /* 0 asking, 1 known */ Credit c[MAXC]; int n; unsigned use; } Title;
static Title titles[KEEP]; static unsigned useN, gen;
unsigned credits_gen(void) { return gen; }

static Title *find(const char *id) { for (int i = 0; i < KEEP; i++) if (titles[i].id[0] && !strcmp(titles[i].id, id)) return &titles[i]; return NULL; }
static Title *slot(void) { Title *o = &titles[0]; for (int i = 0; i < KEEP; i++) { if (!titles[i].id[0]) return &titles[i]; if (titles[i].use < o->use) o = &titles[i]; } return o; }
static void put(Title *t, const char *name, const char *role, const char *path, int tid, int kind) {
  char nb[128], rb[96]; js_html_unescape(name, nb, sizeof nb); js_html_unescape(role ? role : "", rb, sizeof rb);
  if (t->n >= MAXC || !nb[0]) return;
  for (int i = 0; i < t->n; i++) { if (tid && t->c[i].tid == tid && t->c[i].kind == kind) return; if (t->c[i].kind == kind && !strcasecmp(t->c[i].name, nb)) return; } /* (the same person from two feeds, or one with an HTML entity in the name) */
  Credit *c = &t->c[t->n++]; memset(c, 0, sizeof *c); snprintf(c->name, sizeof c->name, "%s", nb); snprintf(c->role, sizeof c->role, "%s", rb);
  if (path && *path) snprintf(c->img, sizeof c->img, "https://image.tmdb.org/t/p/w185%s", path); c->tid = tid; c->kind = kind; }
/* a credits answer (a film's credits, a series' aggregate credits) into the title: directors and writers first (a film's), then the cast */
static void take(Title *t, const cJSON *j) {
  t->n = 0; const cJSON *x;
  if (strcmp(t->type, "series")) { int nd = 0, nw = 0;
    cJSON_ArrayForEach(x, js_arr(j, "crew")) { const char *job = js_str(x, "job", ""); int tid = (int)js_num(x, "id", 0);
      if (!strcmp(job, "Director") && nd < 2) { put(t, js_str(x, "name", ""), "", js_str(x, "profile_path", ""), tid, CRED_DIRECTOR); nd++; }
      else if ((!strcmp(job, "Screenplay") || !strcmp(job, "Writer")) && nw < 2) { put(t, js_str(x, "name", ""), "", js_str(x, "profile_path", ""), tid, CRED_WRITER); nw++; } } }
  cJSON_ArrayForEach(x, js_arr(j, "cast")) { const char *role = js_str(x, "character", NULL);
    if (!role) { const cJSON *r = cJSON_GetArrayItem(js_arr(x, "roles"), 0); role = js_str(r, "character", ""); } /* (a series: the first part they play) */
    put(t, js_str(x, "name", ""), role, js_str(x, "profile_path", ""), (int)js_num(x, "id", 0), CRED_CAST); }
}
static void done(Title *t, const unsigned char *body, size_t len, int ok) {
  t->state = 1; if (ok && body) { char k[64]; snprintf(k, sizeof k, "cred1:%s", t->id); cache_write(k, body, len); }
  gen++; fprintf(stderr, "[credits] %d people\n", t->n);
}
typedef struct { int i; char id[24]; } Req; /* a request's title, found again by its id (the slot may have gone to another) */
static Title *req_title(Req *q) { Title *t = &titles[q->i]; return strcmp(t->id, q->id) || t->state ? NULL : t; }
static Req *req_new(Title *t) { Req *q = malloc(sizeof *q); if (q) { q->i = (int)(t - titles); snprintf(q->id, sizeof q->id, "%s", t->id); } return q; }
static void cine_start(Title *t); /* (no TMDB key, or it failed: Cinemeta's names + Wikipedia portrait/bio enrichment) */
/* ---- Wikipedia REST summary portrait & bio fallback (zero API key, 14-day disk cache) ---- */
#define WKEEP 32
typedef struct { char name[128], img[300], bio[420]; int done; unsigned use; } WikiP;
static WikiP wpool[WKEEP]; static unsigned wUse;
static unsigned w_hash(const char *s) { unsigned h = 2166136261u; for (; *s; s++) { h ^= (unsigned char)*s; h *= 16777619u; } return h; }
static WikiP *w_find(const char *name) { for (int i = 0; i < WKEEP; i++) if (wpool[i].name[0] && !strcmp(wpool[i].name, name)) { wpool[i].use = ++wUse; return &wpool[i]; } return NULL; }
static WikiP *w_slot(void) { WikiP *o = &wpool[0]; for (int i = 0; i < WKEEP; i++) { if (!wpool[i].name[0]) return &wpool[i]; if (wpool[i].use < o->use) o = &wpool[i]; } return o; }
static void w_apply(const char *name, const char *img) {
  if (!img || !*img) return;
  for (int ti = 0; ti < KEEP; ti++) {
    if (!titles[ti].id[0]) continue;
    for (int ci = 0; ci < titles[ti].n; ci++)
      if (!titles[ti].c[ci].img[0] && !strcmp(titles[ti].c[ci].name, name)) { snprintf(titles[ti].c[ci].img, sizeof titles[ti].c[ci].img, "%s", img); gen++; }
  }
}
typedef struct { int wi; char name[128]; } WReq;
static void on_wiki(int st, const unsigned char *b, size_t n, void *ud) {
  WReq *q = ud; WikiP *w = (q->wi >= 0 && q->wi < WKEEP && !strcmp(wpool[q->wi].name, q->name)) ? &wpool[q->wi] : NULL;
  free(q); if (!w) return;
  cJSON *j = st == 200 ? net_json(b) : NULL;
  if (j) {
    const cJSON *th = js_obj(j, "thumbnail");
    const char *src = th ? js_str(th, "source", "") : "";
    const char *ext = js_str(j, "extract", "");
    if (src && *src) snprintf(w->img, sizeof w->img, "%s", src);
    if (ext && *ext) { snprintf(w->bio, sizeof w->bio, "%s", ext); for (char *c = w->bio; *c; c++) if (*c == '\n' || *c == '\r') *c = ' '; }
    if (b && n && (w->img[0] || w->bio[0])) { char k[48]; snprintf(k, sizeof k, "wph1:%08x", w_hash(w->name)); cache_write(k, b, n); }
    net_json_free(j);
  }
  w->done = 1;
  if (w->img[0]) w_apply(w->name, w->img);
}
static void wiki_fetch_name(const char *name) {
  if (!name || !*name) return;
  WikiP *w = w_find(name);
  if (w) { if (w->done && w->img[0]) w_apply(name, w->img); return; }
  w = w_slot(); memset(w, 0, sizeof *w); snprintf(w->name, sizeof w->name, "%s", name); w->use = ++wUse;
  char k[48]; snprintf(k, sizeof k, "wph1:%08x", w_hash(name)); size_t len = 0;
  unsigned char *d = cache_read(k, 14 * 86400, &len);
  if (d) {
    cJSON *j = cJSON_ParseWithLength((const char *)d, len); free(d);
    if (j) {
      const cJSON *th = js_obj(j, "thumbnail");
      const char *src = th ? js_str(th, "source", "") : "";
      const char *ext = js_str(j, "extract", "");
      if (src && *src) snprintf(w->img, sizeof w->img, "%s", src);
      if (ext && *ext) { snprintf(w->bio, sizeof w->bio, "%s", ext); for (char *c = w->bio; *c; c++) if (*c == '\n' || *c == '\r') *c = ' '; }
      cJSON_Delete(j); w->done = 1; if (w->img[0]) w_apply(name, w->img); return;
    }
  }
  char enc[256]; size_t o = 0;
  for (const unsigned char *p = (const unsigned char *)name; *p && o + 4 < sizeof enc; p++) {
    if (*p == ' ') enc[o++] = '_';
    else if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '.' || *p == '_') enc[o++] = (char)*p;
    else o += (size_t)snprintf(enc + o, sizeof enc - o, "%%%02X", *p);
  }
  enc[o] = 0;
  char u[360]; snprintf(u, sizeof u, "https://en.wikipedia.org/api/rest_v1/page/summary/%s", enc);
  WReq *q = malloc(sizeof *q); if (!q) { w->done = 1; return; }
  q->wi = (int)(w - wpool); snprintf(q->name, sizeof q->name, "%s", name);
  if (!net_get(u, on_wiki, q)) { free(q); w->done = 1; }
}
static void wiki_enrich_title(Title *t) {
  int lim = t->n < 12 ? t->n : 12;
  for (int i = 0; i < lim; i++) if (!t->c[i].img[0]) wiki_fetch_name(t->c[i].name);
}
const char *credits_wiki_bio(const char *name) {
  if (!name || !*name) return "";
  WikiP *w = w_find(name); if (!w) { wiki_fetch_name(name); return ""; }
  return w->bio;
}
static void on_credits(int st, const unsigned char *b, size_t n, void *ud) {
  Req *q = ud; Title *t = req_title(q); free(q); if (!t) return; cJSON *j = st == 200 ? net_json(b) : NULL;
  if (j) take(t, j);
  if (t->n > 0) { wiki_enrich_title(t); done(t, b, n, j != NULL); } else cine_start(t); /* (a broken answer: the names beside it, not an empty panel) */
  net_json_free(j);
}
static void on_find(int st, const unsigned char *b, size_t n, void *ud) {
  (void)n; Req *q = ud; Title *t = req_title(q); if (!t) { free(q); return; } cJSON *j = st == 200 ? net_json(b) : NULL; int series = !strcmp(t->type, "series");
  const cJSON *r = cJSON_GetArrayItem(js_arr(j, series ? "tv_results" : "movie_results"), 0); if (!r) r = cJSON_GetArrayItem(js_arr(j, series ? "movie_results" : "tv_results"), 0);
  int tid = (int)js_num(r, "id", 0); net_json_free(j);
  if (!tid) { free(q); cine_start(t); return; }
  char p[96]; snprintf(p, sizeof p, series ? "/tv/%d/aggregate_credits" : "/movie/%d/credits", tid);
  if (!tmdb_request(p, on_credits, q)) { free(q); cine_start(t); }
}
static void on_cine(int st, const unsigned char *b, size_t n, void *ud);
static void tiffara_start(Title *t);
static void imdb_thumb_url(const char *raw, char *out, size_t cap) {
  out[0] = 0; if (!raw || !*raw) return;
  const char *v1 = strstr(raw, "._V1_.");
  if (v1 && (size_t)(v1 - raw) + 20 < cap) {
    size_t pre = (size_t)(v1 - raw);
    snprintf(out, cap, "%.*s._V1_UX240_.%s", (int)pre, raw, v1 + 6);
  } else snprintf(out, cap, "%s", raw);
}
static void tiffara_role(const cJSON *x, char *out, size_t cap) {
  if (!out || !cap) return;
  out[0] = 0; const cJSON *ch = js_arr(x, "characters"), *e; int k = 0; size_t o = 0;
  cJSON_ArrayForEach(e, ch) {
    if (!cJSON_IsString(e) || !e->valuestring[0]) continue;
    if (k >= 2 || o + 1 >= cap) break;
    char cb[128]; js_html_unescape(e->valuestring, cb, sizeof cb);
    if (k) {
      if (o + 4 >= cap) break;
      int s = snprintf(out + o, cap - o, " / ");
      if (s < 0 || (size_t)s >= cap - o) { o = cap - 1; break; }
      o += (size_t)s;
    }
    int w = snprintf(out + o, cap - o, "%s", cb);
    if (w < 0) break;
    if ((size_t)w >= cap - o) { o = cap - 1; break; }
    o += (size_t)w;
    k++;
  }
}
static int has_person_ci(const Title *t, const char *name) {
  for (int i = 0; i < t->n; i++) if (!strcasecmp(t->c[i].name, name)) return i;
  return -1;
}
static void tiffara_apply(Title *t, const cJSON *j) {
  const cJSON *arr = js_arr(j, "credits"), *x; if (!arr) return;
  /* Pass 1: enrich existing Cinemeta directors/writers/stars with character roles & IMDb headshots */
  cJSON_ArrayForEach(x, arr) {
    const cJSON *nm = js_obj(x, "name"); const char *dname = nm ? js_str(nm, "displayName", "") : "";
    if (!dname || !*dname) continue;
    char dn[128]; js_html_unescape(dname, dn, sizeof dn); if (!dn[0]) continue;
    int idx = has_person_ci(t, dn);
    if (idx < 0) continue;
    char role[96], img[300];
    tiffara_role(x, role, sizeof role);
    const cJSON *pi = js_obj(nm, "primaryImage");
    imdb_thumb_url(pi ? js_str(pi, "url", "") : "", img, sizeof img);
    if (role[0] && !t->c[idx].role[0] && t->c[idx].kind == CRED_CAST) snprintf(t->c[idx].role, sizeof t->c[idx].role, "%s", role);
    if (img[0] && !t->c[idx].img[0]) snprintf(t->c[idx].img, sizeof t->c[idx].img, "%s", img);
  }
  /* If Cinemeta returned nothing, pull directors & writers from Tiffara too */
  if (t->n == 0 && strcmp(t->type, "series")) {
    int nd = 0, nw = 0;
    cJSON_ArrayForEach(x, arr) {
      const char *cat = js_str(x, "category", "");
      const cJSON *nm = js_obj(x, "name"); const char *dname = nm ? js_str(nm, "displayName", "") : "";
      if (!dname || !*dname) continue;
      char dn[128]; js_html_unescape(dname, dn, sizeof dn); if (!dn[0] || has_person_ci(t, dn) >= 0) continue;
      int kind = -1;
      if (!strcmp(cat, "director") && nd < 2) { kind = CRED_DIRECTOR; nd++; }
      else if (!strcmp(cat, "writer") && nw < 2) { kind = CRED_WRITER; nw++; }
      if (kind < 0) continue;
      put(t, dn, "", NULL, 0, kind);
      const cJSON *pi = js_obj(nm, "primaryImage");
      if (t->n > 0 && pi) imdb_thumb_url(js_str(pi, "url", ""), t->c[t->n - 1].img, sizeof t->c[t->n - 1].img);
    }
  }
  /* Pass 2: append additional cast members with character names (preferring those with portraits first) */
  for (int pass = 0; pass < 2; pass++) {
    cJSON_ArrayForEach(x, arr) {
      if (t->n >= 20) break;
      const char *cat = js_str(x, "category", "");
      if (strcmp(cat, "actor") && strcmp(cat, "actress")) continue;
      const cJSON *nm = js_obj(x, "name"); const char *dname = nm ? js_str(nm, "displayName", "") : "";
      if (!dname || !*dname) continue;
      char dn[128]; js_html_unescape(dname, dn, sizeof dn); if (!dn[0] || has_person_ci(t, dn) >= 0) continue;
      char role[96], img[300];
      tiffara_role(x, role, sizeof role);
      const cJSON *pi = js_obj(nm, "primaryImage");
      imdb_thumb_url(pi ? js_str(pi, "url", "") : "", img, sizeof img);
      if (pass == 0 && (!role[0] || !img[0])) continue;
      if (pass == 1 && !role[0]) continue;
      put(t, dn, role, NULL, 0, CRED_CAST);
      if (t->n > 0 && img[0]) snprintf(t->c[t->n - 1].img, sizeof t->c[t->n - 1].img, "%s", img);
    }
  }
}
static void on_tiffara(int st, const unsigned char *b, size_t n, void *ud) {
  Req *q = ud; Title *t = (q->i >= 0 && q->i < KEEP && !strcmp(titles[q->i].id, q->id)) ? &titles[q->i] : NULL;
  free(q); if (!t) return;
  cJSON *j = st == 200 ? net_json(b) : NULL;
  if (j) {
    tiffara_apply(t, j);
    if (b && n) { char k[64]; snprintf(k, sizeof k, "credt1:%s", t->id); cache_write(k, b, n); }
    net_json_free(j);
  }
  wiki_enrich_title(t);
  gen++;
  fprintf(stderr, "[credits] %s: %d people after Tiffara roles\n", t->id, t->n);
}
static void tiffara_start(Title *t) {
  char k[64]; snprintf(k, sizeof k, "credt1:%s", t->id); size_t len = 0;
  unsigned char *d = cache_read(k, 7 * 86400, &len);
  if (d) {
    cJSON *j = cJSON_ParseWithLength((const char *)d, len); free(d);
    if (j) { tiffara_apply(t, j); cJSON_Delete(j); wiki_enrich_title(t); gen++; return; }
  }
  char u[192]; snprintf(u, sizeof u, "https://api.tiffara.com/titles/%s/credits?pageSize=50", t->id);
  Req *q = req_new(t);
  if (!q || !net_get(u, on_tiffara, q)) { free(q); wiki_enrich_title(t); }
}
static void on_cine(int st, const unsigned char *b, size_t n, void *ud) {
  (void)n; Req *q = ud; Title *t = req_title(q); free(q); if (!t) return;
  cJSON *root = st == 200 ? net_json(b) : NULL; const cJSON *m = cJSON_GetObjectItemCaseSensitive(root, "meta");
  if (cJSON_IsObject(m)) {
    const cJSON *e; int nd = 0, nw = 0;
    cJSON_ArrayForEach(e, js_arr(m, "director")) { if (nd >= 2 || !cJSON_IsString(e) || !e->valuestring[0]) continue; put(t, e->valuestring, "", NULL, 0, CRED_DIRECTOR); nd++; }
    cJSON_ArrayForEach(e, js_arr(m, "writer")) { if (nw >= 2 || !cJSON_IsString(e) || !e->valuestring[0]) continue; put(t, e->valuestring, "", NULL, 0, CRED_WRITER); nw++; }
    cJSON_ArrayForEach(e, js_arr(m, "cast")) { if (!cJSON_IsString(e) || !e->valuestring[0]) continue; put(t, e->valuestring, "", NULL, 0, CRED_CAST); }
  }
  net_json_free(root); t->state = 1; gen++; fprintf(stderr, "[credits] %s: %d people from Cinemeta\n", t->id, t->n);
  tiffara_start(t);
}
static void cine_start(Title *t) {
  char u[192]; snprintf(u, sizeof u, "https://v3-cinemeta.strem.io/meta/%s/%s.json", !strcmp(t->type, "series") ? "series" : "movie", t->id);
  Req *q = req_new(t);
  if (!q || !net_get(u, on_cine, q)) { free(q); t->state = 1; gen++; }
}
int credits_get(const char *type, const char *imdbId, const Credit **out) {
  *out = NULL; if (!imdbId || strncmp(imdbId, "tt", 2) || !type || !*type) return 0;
  Title *t = find(imdbId); if (t) { t->use = ++useN; if (!t->state) return -1; *out = t->c; return t->n; }
  t = slot(); memset(t, 0, sizeof *t); snprintf(t->id, sizeof t->id, "%s", imdbId); snprintf(t->type, sizeof t->type, "%s", !strcmp(type, "series") ? "series" : "movie"); t->use = ++useN;
  if (!tmdb_has_key()) { cine_start(t); return -1; }
  char k[64]; snprintf(k, sizeof k, "cred1:%s", imdbId); size_t len = 0; unsigned char *d = cache_read(k, DISK_AGE, &len);
  if (d) { cJSON *j = cJSON_ParseWithLength((const char *)d, len); free(d); if (j) { take(t, j); cJSON_Delete(j); if (t->n > 0) { t->state = 1; *out = t->c; return t->n; } } }
  char p[96]; snprintf(p, sizeof p, "/find/%s?external_source=imdb_id", imdbId);
  Req *q = req_new(t); if (!q || !tmdb_request(p, on_find, q)) { free(q); cine_start(t); }
  return -1;
}
typedef struct { void (*cb)(const char *, void *); void *ud; } Ask;
static void on_ext(int st, const unsigned char *b, size_t n, void *ud) {
  (void)n; Ask *a = ud; cJSON *j = st == 200 ? net_json(b) : NULL; a->cb(js_str(j, "imdb_id", ""), a->ud); net_json_free(j); free(a); }
void credits_person_imdb(int tid, void (*cb)(const char *, void *), void *ud) {
  Ask *a = malloc(sizeof *a); if (!a) { cb("", ud); return; } a->cb = cb; a->ud = ud; char p[64]; snprintf(p, sizeof p, "/person/%d/external_ids", tid);
  if (!tmdb_request(p, on_ext, a)) { free(a); cb("", ud); }
}
void credits_title_imdb(int tmdbId, int isSeries, void (*cb)(const char *, void *), void *ud) {
  if (tmdbId <= 0 || !tmdb_has_key()) { cb("", ud); return; }
  Ask *a = malloc(sizeof *a); if (!a) { cb("", ud); return; } a->cb = cb; a->ud = ud;
  char p[64]; snprintf(p, sizeof p, isSeries ? "/tv/%d/external_ids" : "/movie/%d/external_ids", tmdbId);
  if (!tmdb_request(p, on_ext, a)) { free(a); cb("", ud); }
}
/* ---- X-Ray person bio + "Known for" combined credits ---- */
#define PKEEP 6
static CreditPerson people[PKEEP]; static unsigned pUse;
static CreditPerson *pfind(int tid) { for (int i = 0; i < PKEEP; i++) if (people[i].tid == tid) return &people[i]; return NULL; }
static CreditPerson *pslot(void) { CreditPerson *o = &people[0]; for (int i = 0; i < PKEEP; i++) { if (!people[i].tid) return &people[i]; if (people[i].use < o->use) o = &people[i]; } return o; }
static int p_is_talk(const cJSON *x) {
  const cJSON *ga = js_arr(x, "genre_ids"), *g;
  if (ga) cJSON_ArrayForEach(g, ga) { int id = (int)g->valuedouble; if (id == 10767 || id == 10763) return 1; }
  const char *ch = js_str(x, "character", "");
  if (ch && (!strncasecmp(ch, "self", 4) || strstr(ch, "Himself") || strstr(ch, "Herself"))) return 1;
  return 0;
}
static void ptake(CreditPerson *p, const cJSON *j) {
  p->nworks = 0;
  snprintf(p->bio, sizeof p->bio, "%s", js_str(j, "biography", ""));
  snprintf(p->knownFor, sizeof p->knownFor, "%s", js_str(j, "known_for_department", ""));
  snprintf(p->birth, sizeof p->birth, "%s", js_str(j, "birthday", ""));
  snprintf(p->place, sizeof p->place, "%s", js_str(j, "place_of_birth", ""));
  for (char *c = p->bio; *c; c++) if (*c == '\n' || *c == '\r') *c = ' ';
  const cJSON *cc = js_obj(j, "combined_credits"); if (!cc) return;
  typedef struct { PersonWork w; double score; } Cand;
  Cand cands[128]; int nc = 0;
  int dirDept = !strcmp(p->knownFor, "Directing") || !strcmp(p->knownFor, "Writing");
  const cJSON *arrs[2] = { js_arr(cc, dirDept ? "crew" : "cast"), js_arr(cc, dirDept ? "cast" : "crew") };
  for (int pass = 0; pass < 2; pass++) {
    const cJSON *x; if (!arrs[pass]) continue;
    int isCrew = (pass == 0) ? dirDept : !dirDept;
    cJSON_ArrayForEach(x, arrs[pass]) {
      if (nc >= 128) break;
      const char *mt = js_str(x, "media_type", "");
      int isTv = !strcmp(mt, "tv");
      const char *ttl = js_str(x, isTv ? "name" : "title", "");
      const char *pp = js_str(x, "poster_path", "");
      if (!ttl || !*ttl || !pp || !*pp) continue;
      if (!isCrew && p_is_talk(x)) continue;
      if (isCrew) { const char *jb = js_str(x, "job", ""); if (strcmp(jb, "Director") && strcmp(jb, "Writer") && strcmp(jb, "Screenplay")) continue; }
      int dup = 0; for (int k = 0; k < nc && !dup; k++) dup = !strcmp(cands[k].w.title, ttl);
      if (dup) continue;
      double vc = js_num(x, "vote_count", 0), va = js_num(x, "vote_average", 0), pop = js_num(x, "popularity", 0);
      double sc = vc * (0.4 + va / 10.0) + pop * 6.0;
      if (pass == 0) sc *= 1.35;
      Cand *cd = &cands[nc++]; memset(cd, 0, sizeof *cd);
      snprintf(cd->w.title, sizeof cd->w.title, "%s", ttl);
      const char *dt = js_str(x, isTv ? "first_air_date" : "release_date", "");
      if (dt && strlen(dt) >= 4) snprintf(cd->w.year, sizeof cd->w.year, "%.4s", dt);
      snprintf(cd->w.role, sizeof cd->w.role, "%s", js_str(x, isCrew ? "job" : "character", ""));
      snprintf(cd->w.poster, sizeof cd->w.poster, "https://image.tmdb.org/t/p/w185%s", pp);
      cd->w.rating = (float)va; cd->w.isSeries = isTv; cd->w.tmdbId = (int)js_num(x, "id", 0); cd->score = sc;
    }
  }
  for (int i = 0; i < nc && p->nworks < 10; i++) {
    int best = i; for (int k = i + 1; k < nc; k++) if (cands[k].score > cands[best].score) best = k;
    if (best != i) { Cand tmp = cands[i]; cands[i] = cands[best]; cands[best] = tmp; }
    p->works[p->nworks++] = cands[i].w;
  }
}
typedef struct { int idx, tid; } PReq;
static void on_person(int st, const unsigned char *b, size_t n, void *ud) {
  PReq *q = ud; CreditPerson *p = (q->idx >= 0 && q->idx < PKEEP && people[q->idx].tid == q->tid && !people[q->idx].state) ? &people[q->idx] : NULL;
  free(q); if (!p) return;
  cJSON *j = st == 200 ? net_json(b) : NULL;
  if (j) { ptake(p, j); if (b && n) { char k[48]; snprintf(k, sizeof k, "pers1:%d", p->tid); cache_write(k, b, n); } }
  p->state = 1; gen++; net_json_free(j);
}
int credits_person_info(int tid, const CreditPerson **out) {
  *out = NULL; if (tid <= 0 || !tmdb_has_key()) return 0;
  CreditPerson *p = pfind(tid);
  if (p) { p->use = ++pUse; if (!p->state) return -1; *out = p; return 1; }
  p = pslot(); memset(p, 0, sizeof *p); p->tid = tid; p->use = ++pUse;
  char k[48]; snprintf(k, sizeof k, "pers1:%d", tid); size_t len = 0; unsigned char *d = cache_read(k, 7 * 86400, &len);
  if (d) { cJSON *j = cJSON_ParseWithLength((const char *)d, len); free(d); if (j) { ptake(p, j); cJSON_Delete(j); p->state = 1; *out = p; return 1; } }
  char path[96]; snprintf(path, sizeof path, "/person/%d?append_to_response=combined_credits", tid);
  PReq *q = malloc(sizeof *q); if (!q) { p->state = 1; return 0; }
  q->idx = (int)(p - people); q->tid = tid;
  if (!tmdb_request(path, on_person, q)) { free(q); p->state = 1; return 0; }
  return -1;
}
