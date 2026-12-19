/* Unit tests for src/core/addonhealth.c:
   - EMA avgMs smoothing & ok/fail counters
   - 3-failure automatic circuit breaker & pause countdown
   - Recovery on subsequent success
   - 48-slot LRU eviction (touched slot survives, oldest evicted cleanly)
   - Concurrent manifest benchmark (sb_addon_health_probe_all + generation guard) */
#include "core/stremio.h"
#include "core/app.h"
#include "core/net.h"
#include "cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass, g_fail;
#define CHECK(cond, msg) do { \
  if (cond) { g_pass++; } \
  else { g_fail++; fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); } \
} while (0)

/* ---- Stubs for addonhealth.c ---- */
static double g_now = 100.0;
double app_now(void) { return g_now; }

static cJSON *g_addons;
cJSON *sb_addons(void) { return g_addons; }
int sb_addon_on(const cJSON *addon) {
  const cJSON *d = cJSON_GetObjectItemCaseSensitive(addon, "disabled");
  return !(d && cJSON_IsTrue(d));
}

typedef struct { char url[256]; NetCb cb; void *ud; } PendingReq;
static PendingReq g_reqs[16];
static int g_nreq;

unsigned net_get_timeout(const char *url, int timeoutMs, NetCb cb, void *ud) {
  (void)timeoutMs;
  if (g_nreq < 16) {
    snprintf(g_reqs[g_nreq].url, sizeof g_reqs[g_nreq].url, "%s", url);
    g_reqs[g_nreq].cb = cb;
    g_reqs[g_nreq].ud = ud;
    g_nreq++;
  }
  return (unsigned)g_nreq;
}

static int g_upd_calls;
static void on_upd(void *ud) { (void)ud; g_upd_calls++; }

static cJSON *make_addon(const char *name, const char *url, int disabled) {
  cJSON *a = cJSON_CreateObject();
  cJSON *m = cJSON_CreateObject();
  cJSON_AddStringToObject(m, "name", name);
  cJSON_AddItemToObject(a, "manifest", m);
  cJSON_AddStringToObject(a, "transportUrl", url);
  if (disabled) cJSON_AddTrueToObject(a, "disabled");
  return a;
}

int main(void) {
  AddonHealth h;

  /* 1. Unknown addon returns 0 and is not paused */
  sb_addon_health_reset();
  CHECK(sb_addon_health_get("Missing", &h) == 0, "unknown addon get == 0");
  CHECK(sb_addon_health_paused("Missing") == 0, "unknown addon paused == 0");

  /* 2. EMA latency smoothing and counters */
  sb_addon_health_record("Torrentio", 1, 200, 200);
  CHECK(sb_addon_health_get("Torrentio", &h) == 1, "Torrentio recorded");
  CHECK(h.avgMs == 200 && h.lastMs == 200 && h.okCount == 1 && h.failCount == 0 && h.lastStatus == 200, "first ok stats");
  sb_addon_health_record("Torrentio", 1, 400, 200);
  CHECK(sb_addon_health_get("Torrentio", &h) == 1 && h.avgMs == 250 && h.lastMs == 400 && h.okCount == 2, "EMA (200*3+400)/4 == 250");

  /* 3. Circuit breaker trips on 3 consecutive failures */
  sb_addon_health_record("Flaky", 0, 500, 503);
  sb_addon_health_record("Flaky", 0, 600, 503);
  CHECK(sb_addon_health_paused("Flaky") == 0, "not paused after 2 fails");
  sb_addon_health_record("Flaky", 0, 700, 504);
  CHECK(sb_addon_health_paused("Flaky") == 1, "paused after 3 consecutive fails");
  CHECK(sb_addon_health_get("Flaky", &h) == 1 && h.fails == 3 && h.failCount == 3 && h.lastStatus == 504 && h.pausedSec > 250, "pausedSec > 250");

  /* 4. Single success clears circuit breaker and consecutive fails, preserving total failCount */
  sb_addon_health_record("Flaky", 1, 120, 200);
  CHECK(sb_addon_health_paused("Flaky") == 0, "unpaused after recovery");
  CHECK(sb_addon_health_get("Flaky", &h) == 1 && h.fails == 0 && h.okCount == 1 && h.failCount == 3 && h.pausedSec == 0, "recovery keeps failCount");

  /* 5. 48-slot LRU eviction: keep recently touched addon, evict oldest */
  sb_addon_health_reset();
  for (int i = 0; i < 48; i++) {
    char nm[32]; snprintf(nm, sizeof nm, "Addon_%02d", i);
    sb_addon_health_record(nm, 1, 100 + i, 200);
  }
  /* Touch Addon_00 so Addon_01 becomes the true LRU */
  CHECK(sb_addon_health_get("Addon_00", &h) == 1 && h.avgMs == 100, "touch Addon_00");
  sb_addon_health_record("Addon_48", 1, 999, 200);
  CHECK(sb_addon_health_get("Addon_00", &h) == 1 && h.avgMs == 100, "touched Addon_00 survived LRU eviction");
  CHECK(sb_addon_health_get("Addon_01", &h) == 0, "untouched oldest Addon_01 was evicted");
  CHECK(sb_addon_health_get("Addon_48", &h) == 1 && h.avgMs == 999 && h.okCount == 1, "new Addon_48 has clean stats");

  /* 6. Live manifest benchmark: skips disabled/non-HTTP addons, tracks probing count & generation */
  sb_addon_health_reset();
  g_addons = cJSON_CreateArray();
  cJSON_AddItemToArray(g_addons, make_addon("FastAddon", "https://fast.example/manifest.json", 0));
  cJSON_AddItemToArray(g_addons, make_addon("BomAddon", "https://bom.example/manifest.json", 0));
  cJSON_AddItemToArray(g_addons, make_addon("BrokenAddon", "https://broken.example/manifest.json", 0));
  cJSON_AddItemToArray(g_addons, make_addon("DisabledAddon", "https://off.example/manifest.json", 1));
  cJSON_AddItemToArray(g_addons, make_addon("LocalAddon", "file:///local/manifest.json", 0));
  g_nreq = 0; g_upd_calls = 0; g_now = 500.0;

  sb_addon_health_probe_all(on_upd, NULL);
  CHECK(g_nreq == 3, "probed only 3 enabled HTTP addons");
  CHECK(sb_addon_health_probing() == 1, "probing == 1 while pending");

  g_now = 500.145; /* 145 ms */
  const unsigned char okBody[] = "{\"id\":\"fast\",\"name\":\"FastAddon\"}";
  g_reqs[0].cb(200, okBody, sizeof(okBody) - 1, g_reqs[0].ud);
  CHECK(sb_addon_health_probing() == 1, "still probing remaining");
  CHECK(sb_addon_health_get("FastAddon", &h) == 1 && h.okCount == 1 && h.lastMs == 145 && h.lastStatus == 200, "FastAddon 145 ms ok");

  g_now = 500.210; /* 210 ms, UTF-8 BOM + leading whitespace before '{' */
  const unsigned char bomBody[] = "\xEF\xBB\xBF \t\r\n{\"id\":\"bom\",\"name\":\"BomAddon\"}";
  g_reqs[1].cb(200, bomBody, sizeof(bomBody) - 1, g_reqs[1].ud);
  CHECK(sb_addon_health_get("BomAddon", &h) == 1 && h.okCount == 1 && h.failCount == 0 && h.lastMs == 210, "UTF-8 BOM + whitespace JSON accepted");

  g_now = 500.420; /* 420 ms, HTML error page with 200 should fail JSON check */
  const unsigned char badBody[] = "<html>502 Bad Gateway</html>";
  g_reqs[2].cb(200, badBody, sizeof(badBody) - 1, g_reqs[2].ud);
  CHECK(sb_addon_health_probing() == 0, "probing == 0 once all answered");
  CHECK(g_upd_calls == 3, "update callback invoked for each probe answer");
  CHECK(sb_addon_health_get("BrokenAddon", &h) == 1 && h.failCount == 1 && h.okCount == 0, "HTML body rejected as failure");

  cJSON_Delete(g_addons); g_addons = NULL;

  printf("addonhealth tests: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
