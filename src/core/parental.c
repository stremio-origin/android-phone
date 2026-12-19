#include "core/parental.h"
#include "core/net.h"
#include "core/json.h"
#include "core/i18n.h"
#include "core/store.h"
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PG_URL "https://api.tiffara.com/titles/%s/parentsGuide"
#define PG_CACHE_AGE (30 * 86400L)
#define KEEP 60
static const char *CAT_KEY[PG_CATS] = { "SEXUAL_CONTENT", "VIOLENCE", "PROFANITY", "ALCOHOL_DRUGS", "FRIGHTENING_INTENSE_SCENES" };
static const char *CAT_NAME[PG_CATS] = { "Nudity & sex", "Violence & gore", "Profanity & language", "Alcohol, drugs & smoking", "Frightening & intense" };
static const char *LVL_KEY[4] = { "none", "mild", "moderate", "severe" };
static const char *LVL_NAME[4] = { "None", "Mild", "Moderate", "Severe" };

typedef struct { char id[16]; ParGuide g; } Kept;
static Kept kept[KEEP]; static int keptN, keptNext;

/* the votes and examples into the guide; 1 when it has anything (a category with no votes stays at none) */
static int parse_guide(const cJSON *root, ParGuide *g) {
  memset(g, 0, sizeof *g);
  const cJSON *list = js_arr(root, "parentsGuide"); if (!list) return 0;
  int any = 0;
  for (int k = 0; k < PG_CATS; k++) {
    ParCat *c = &g->c[k]; c->cat = k;
    const cJSON *e, *cat = NULL;
    cJSON_ArrayForEach(e, list) if (!strcmp(js_str(e, "category", ""), CAT_KEY[k])) { cat = e; break; }
    if (!cat) continue;
    cJSON_ArrayForEach(e, js_arr(cat, "severityBreakdowns")) {
      const char *s = js_str(e, "severityLevel", ""); int v = (int)js_num(e, "voteCount", 0);
      for (int q = 0; q < 4; q++) if (!strcmp(s, LVL_KEY[q])) { c->votes[q] += v; c->total += v; break; } }
    if (c->total <= 0) continue;
    any = 1; g->votes += c->total;
    int best = 0, none = c->votes[0];
    for (int q = 1; q < 4; q++) if (c->votes[q] > best) best = c->votes[q];
    if (best > none) for (int q = 3; q >= 1; q--) if (c->votes[q] == best) { c->lvl = q; break; }
    c->score = (c->votes[1] * 2.5f + c->votes[2] * 6.0f + c->votes[3] * 9.5f) / (float)c->total;
    cJSON_ArrayForEach(e, js_arr(cat, "reviews")) {
      if (c->nex >= PG_EXAMPLES) break;
      const char *t = js_str(e, "text", ""); if (!t || !*t) continue;
      PgExample *x = &c->ex[c->nex++]; snprintf(x->t, sizeof x->t, "%s", t); x->spoiler = js_bool(e, "isSpoiler", 0) ? 1 : 0;
    }
  }
  if (!any) return 0;
  int sev = 0, mod = 0, mild = 0;
  for (int k = 0; k < PG_CATS; k++) { int lv = g->c[k].lvl; sev += lv == PG_SEVERE; mod += lv == PG_MODERATE; mild += lv == PG_MILD; }
  g->age = sev >= 3 ? 18 : sev ? 16 : mod ? 13 : mild ? 7 : 0; /* (the community's levels, as the notice has always read them) */
  g->n = PG_CATS;
  return 1;
}

static void keep(const char *id, const ParGuide *g) { for (int i = 0; i < keptN; i++) if (!strcmp(kept[i].id, id)) { kept[i].g = *g; return; }
  Kept *e = &kept[keptNext]; keptNext = (keptNext + 1) % KEEP; if (keptN < KEEP) keptN++; snprintf(e->id, sizeof e->id, "%s", id); e->g = *g; }
typedef struct Ask { char id[16]; int nw; ParGuideCb cb[4]; void *ud[4]; struct Ask *next; } Ask; /* waiters on one request */
static Ask *flying; /* the requests on their way: a second ask for one joins it */
static void unlink_ask(Ask *a) { for (Ask **pp = &flying; *pp; pp = &(*pp)->next) if (*pp == a) { *pp = a->next; break; } }
static void on_net(int st, const unsigned char *body, size_t len, void *ud) {
  Ask *a = ud; if (st == -1) { unlink_ask(a); free(a); return; }
  ParGuide g; memset(&g, 0, sizeof g); int got = 0; cJSON *j = st == 200 ? net_json(body) : NULL;
  int okJson = (j != NULL);
  if (j) got = parse_guide(j, &g); net_json_free(j);
  fprintf(stderr, "[parental] %s: status %d, %d votes, age %d\n", a->id, st, got ? g.votes : 0, got ? g.age : 0);
  if (st == 200 && okJson) { keep(a->id, &g); if (len) { char k[48]; snprintf(k, sizeof k, "pg2:%s", a->id); cache_write(k, body, len); } } /* (a failure or bad JSON is not kept: asked again next time) */
  unlink_ask(a);
  for (int i = 0; i < a->nw; i++) if (a->cb[i]) a->cb[i](&g, a->ud[i]); free(a);
}
void parental_get(const char *id, ParGuideCb cb, void *ud) {
  char t[16]; size_t n = 0; if (!id || strncmp(id, "tt", 2)) return; while (id[n] && id[n] != ':' && n + 1 < sizeof t) { t[n] = id[n]; n++; } t[n] = 0; /* (an episode: its show's guide) */
  for (int i = 0; i < keptN; i++) if (!strcmp(kept[i].id, t)) { if (cb) cb(&kept[i].g, ud); return; }
  { char k[48]; snprintf(k, sizeof k, "pg2:%s", t); size_t len = 0; unsigned char *d = cache_read(k, PG_CACHE_AGE, &len); if (d) { cJSON *j = cJSON_ParseWithLength((const char *)d, len); free(d); ParGuide g; memset(&g, 0, sizeof g); if (j) { int ok = parse_guide(j, &g); cJSON_Delete(j); if (ok) { keep(t, &g); if (cb) cb(&g, ud); return; } } } }
  for (Ask *f = flying; f; f = f->next) if (!strcmp(f->id, t)) { if (cb && f->nw < 4) { f->cb[f->nw] = cb; f->ud[f->nw] = ud; f->nw++; } return; } /* (already on its way) */
  Ask *a = calloc(1, sizeof *a); if (!a) return; snprintf(a->id, sizeof a->id, "%s", t); if (cb) { a->cb[0] = cb; a->ud[0] = ud; a->nw = 1; }
  char url[160]; snprintf(url, sizeof url, PG_URL, t); if (!net_get(url, on_net, a)) { free(a); return; } a->next = flying; flying = a;
}
const char *parental_cat_name(int cat) { return cat >= 0 && cat < PG_CATS ? T(CAT_NAME[cat]) : ""; }
const char *parental_level_name(int lvl) { return lvl >= 0 && lvl < 4 ? T(LVL_NAME[lvl]) : ""; }
