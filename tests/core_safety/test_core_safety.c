/* Regression tests for src/core/parental.c and src/core/credits.c:
   - parental_get(): HTTP 500 and malformed JSON 200 deliver zero-initialized ParGuide (no UB)
     and do NOT poison memory/disk cache so subsequent calls retry cleanly.
   - parental_get(): valid JSON parses categories/age/votes and caches in memory.
   - credits_get(): Tiffara role formatting with two >100-byte character names must not overflow
     the 96-byte stack buffer (clamped snprintf) and returns valid cast entry. */
#include "core/parental.h"
#include "core/credits.h"
#include "core/net.h"
#include "core/json.h"
#include "core/store.h"
#include "core/i18n.h"
#include "core/tmdb.h"
#include "cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass, g_fail;
#define CHECK(cond, msg) do { \
  if (cond) { g_pass++; } \
  else { g_fail++; fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); } \
} while (0)

/* ---- Minimal stubs ---- */
const char *T(const char *k) { return k; }
int tmdb_has_key(void) { return 0; }
unsigned tmdb_request(const char *path, NetCb cb, void *ud) { (void)path; (void)cb; (void)ud; return 0; }

static int g_cache_writes;
unsigned char *cache_read(const char *key, long maxAge, size_t *len) { (void)key; (void)maxAge; if (len) *len = 0; return NULL; }
void cache_write(const char *key, const unsigned char *data, size_t len) { (void)key; (void)data; (void)len; g_cache_writes++; }

cJSON *net_json(const unsigned char *body) { return body ? cJSON_Parse((const char *)body) : NULL; }
void net_json_free(cJSON *j) { cJSON_Delete(j); }

typedef struct { char url[256]; NetCb cb; void *ud; } Req;
static Req g_reqs[16];
static int g_nreq;
static int g_total_reqs;

unsigned net_get(const char *url, NetCb cb, void *ud) {
  g_total_reqs++;
  if (g_nreq < 16) {
    snprintf(g_reqs[g_nreq].url, sizeof g_reqs[g_nreq].url, "%s", url);
    g_reqs[g_nreq].cb = cb;
    g_reqs[g_nreq].ud = ud;
    g_nreq++;
  }
  return (unsigned)g_total_reqs;
}

static Req pop_req(void) {
  Req r = g_reqs[0];
  memmove(&g_reqs[0], &g_reqs[1], (size_t)(g_nreq - 1) * sizeof(Req));
  g_nreq--;
  return r;
}

static int g_pg_calls;
static ParGuide g_last_pg;
static void on_pg(const ParGuide *g, void *ud) {
  (void)ud;
  g_pg_calls++;
  if (g) g_last_pg = *g;
}

int main(void) {
  /* 1. parental_get(): HTTP 500 delivers zeroed ParGuide and does NOT cache */
  memset(&g_last_pg, 0x5A, sizeof g_last_pg);
  g_pg_calls = 0; g_cache_writes = 0; g_nreq = 0;
  parental_get("tt0111161", on_pg, NULL);
  CHECK(g_nreq == 1, "parental HTTP 500 request queued");
  {
    Req r = pop_req();
    const char *err = "Internal Server Error";
    r.cb(500, (const unsigned char *)err, strlen(err), r.ud);
  }
  CHECK(g_pg_calls == 1, "parental cb called on 500");
  CHECK(g_last_pg.n == 0 && g_last_pg.age == 0 && g_last_pg.votes == 0, "parental 500 returned zero-initialized ParGuide");
  CHECK(g_cache_writes == 0, "parental 500 did not write disk cache");

  /* 2. parental_get(): HTTP 200 with malformed non-JSON body delivers zeroed ParGuide and does NOT cache */
  memset(&g_last_pg, 0x5A, sizeof g_last_pg);
  parental_get("tt0111161", on_pg, NULL);
  CHECK(g_nreq == 1, "parental retried after 500 (was not cached)");
  {
    Req r = pop_req();
    const char *bad = "<html>cloudflare challenge</html>";
    r.cb(200, (const unsigned char *)bad, strlen(bad), r.ud);
  }
  CHECK(g_pg_calls == 2, "parental cb called on bad JSON 200");
  CHECK(g_last_pg.n == 0 && g_last_pg.age == 0 && g_last_pg.votes == 0, "parental bad JSON 200 returned zero-initialized ParGuide");
  CHECK(g_cache_writes == 0, "parental bad JSON 200 did not write disk cache");

  /* 3. parental_get(): valid JSON parses and caches */
  parental_get("tt0111161", on_pg, NULL);
  CHECK(g_nreq == 1, "parental retried after bad JSON 200");
  {
    Req r = pop_req();
    const char *ok =
      "{\"parentsGuide\":["
      "{\"category\":\"VIOLENCE\",\"severityBreakdowns\":[{\"severityLevel\":\"severe\",\"voteCount\":40},{\"severityLevel\":\"mild\",\"voteCount\":5}]},"
      "{\"category\":\"PROFANITY\",\"severityBreakdowns\":[{\"severityLevel\":\"moderate\",\"voteCount\":20}]}"
      "]}";
    r.cb(200, (const unsigned char *)ok, strlen(ok), r.ud);
  }
  CHECK(g_pg_calls == 3 && g_last_pg.n == PG_CATS && g_last_pg.age == 16 && g_last_pg.votes == 65, "parental valid JSON parsed (age 16, 65 votes)");
  CHECK(g_cache_writes == 1, "parental valid JSON wrote disk cache");

  /* Subsequent call hits memory cache immediately without network */
  parental_get("tt0111161", on_pg, NULL);
  CHECK(g_nreq == 0 && g_pg_calls == 4 && g_last_pg.age == 16, "parental cached in memory on repeat");

  /* 4. credits_get(): Tiffara long role names (>96 bytes each) must not overflow stack in tiffara_role() */
  const Credit *list = NULL;
  int n = credits_get("movie", "tt0133093", &list);
  CHECK(n == -1 && g_nreq == 1, "credits_get starts Cinemeta request when no TMDB key");
  {
    Req r = pop_req();
    const char *cine = "{\"meta\":{\"cast\":[\"Keanu Reeves\"]}}";
    r.cb(200, (const unsigned char *)cine, strlen(cine), r.ud);
  }
  CHECK(g_nreq == 1 && strstr(g_reqs[0].url, "api.tiffara.com") != NULL, "Cinemeta triggers Tiffara enrichment");
  {
    Req r = pop_req();
    char long1[116], long2[116], json[1024];
    memset(long1, 'A', 110); long1[110] = 0;
    memset(long2, 'B', 110); long2[110] = 0;
    snprintf(json, sizeof json,
      "{\"credits\":[{\"category\":\"actor\",\"name\":{\"displayName\":\"Keanu Reeves\"},\"characters\":[\"%s\",\"%s\"]},"
      "{\"category\":\"actor\",\"name\":{\"displayName\":\"Laurence Fishburne\"},\"characters\":[\"Morpheus\",\"The Captain\"]}]}",
      long1, long2);
    r.cb(200, (const unsigned char *)json, strlen(json), r.ud);
  }
  n = credits_get("movie", "tt0133093", &list);
  CHECK(n >= 2 && list != NULL, "credits_get returns enriched cast after Tiffara");
  CHECK(!strcmp(list[0].name, "Keanu Reeves") && strlen(list[0].role) == 95 && list[0].role[0] == 'A', "long Tiffara role clamped cleanly to 95 chars without overflow");
  CHECK(!strcmp(list[1].name, "Laurence Fishburne") && !strcmp(list[1].role, "Morpheus / The Captain"), "normal two-part Tiffara role formatted cleanly");

  printf("core_safety tests: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
