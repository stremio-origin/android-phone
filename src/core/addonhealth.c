/* Addon speed & health monitor, automatic circuit breaker (5-minute pause after 3 consecutive failures),
   and concurrent live manifest benchmark. Extracted from core/stremio.c to reduce upstream diff. */
#include "core/stremio.h"
#include "core/app.h"
#include "core/json.h"
#include "core/net.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define AH_MAX 48
static struct {
  char name[96];
  int avgMs, lastMs, okCount, failCount, fails, lastStatus;
  double pausedUntil;
  unsigned touch;
  int seen;
} AH[AH_MAX];
static unsigned ahTick;

static int ah_slot(const char *name, int create) {
  if (!name || !*name) return -1;
  for (int i = 0; i < AH_MAX; i++)
    if (AH[i].seen && !strcmp(AH[i].name, name)) { AH[i].touch = ++ahTick; return i; }
  if (!create) return -1;
  for (int i = 0; i < AH_MAX; i++) if (!AH[i].seen) {
    memset(&AH[i], 0, sizeof AH[i]); AH[i].seen = 1; AH[i].touch = ++ahTick;
    snprintf(AH[i].name, sizeof AH[i].name, "%s", name);
    return i;
  }
  int lru = 0;
  for (int i = 1; i < AH_MAX; i++) if (AH[i].touch < AH[lru].touch) lru = i;
  memset(&AH[lru], 0, sizeof AH[lru]); AH[lru].seen = 1; AH[lru].touch = ++ahTick;
  snprintf(AH[lru].name, sizeof AH[lru].name, "%s", name);
  return lru;
}

void sb_addon_health_record(const char *name, int ok, int ms, int httpStatus) {
  int i = ah_slot(name, 1);
  if (i < 0) return;
  AH[i].lastStatus = httpStatus;
  if (ms > 0) AH[i].lastMs = ms;
  if (ok) {
    AH[i].okCount++; AH[i].fails = 0; AH[i].pausedUntil = 0;
    if (ms > 0) AH[i].avgMs = AH[i].avgMs ? (AH[i].avgMs * 3 + ms) / 4 : ms;
  } else {
    AH[i].failCount++; AH[i].fails++;
    if (AH[i].fails >= 3) AH[i].pausedUntil = (double)time(NULL) + 300.0;
  }
}

int sb_addon_health_paused(const char *name) {
  int i = ah_slot(name, 0);
  if (i < 0 || AH[i].pausedUntil <= 0) return 0;
  if ((double)time(NULL) >= AH[i].pausedUntil) { AH[i].pausedUntil = 0; AH[i].fails = 0; return 0; }
  return 1;
}

int sb_addon_health_get(const char *name, AddonHealth *out) {
  int i = ah_slot(name, 0);
  if (i < 0) return 0;
  if (out) {
    double rem = AH[i].pausedUntil > 0 ? AH[i].pausedUntil - (double)time(NULL) : 0;
    if (rem <= 0) { rem = 0; if (AH[i].pausedUntil > 0) { AH[i].pausedUntil = 0; AH[i].fails = 0; } }
    out->avgMs = AH[i].avgMs; out->lastMs = AH[i].lastMs;
    out->okCount = AH[i].okCount; out->failCount = AH[i].failCount;
    out->fails = AH[i].fails; out->lastStatus = AH[i].lastStatus;
    out->pausedSec = (int)rem;
  }
  return 1;
}

void sb_addon_health_reset(void) { memset(AH, 0, sizeof AH); ahTick = 0; }

/* Live addon benchmark: pings every enabled addon's manifest.json concurrently and updates AddonHealth */
typedef struct { char name[96]; double t0; unsigned gen; } AhProbe;
static int ahProbePending;
static unsigned ahProbeGen;
static void (*ahProbeCb)(void *ud);
static void *ahProbeUd;

static void on_ah_probe(int st, const unsigned char *body, size_t len, void *ud) {
  AhProbe *p = ud;
  int ms = (int)((app_now() - p->t0) * 1000.0 + 0.5);
  if (ms < 1) ms = 1;
  int ok = 0;
  if (st >= 200 && st < 300 && body && len > 2) {
    size_t off = (len >= 3 && body[0] == 0xEF && body[1] == 0xBB && body[2] == 0xBF) ? 3 : 0;
    while (off < len && (body[off] == ' ' || body[off] == '\t' || body[off] == '\r' || body[off] == '\n')) off++;
    if (off < len && body[off] == '{') ok = 1;
  }
  sb_addon_health_record(p->name, ok, ms, st);
  if (p->gen == ahProbeGen) {
    if (ahProbePending > 0) ahProbePending--;
    if (ahProbeCb) ahProbeCb(ahProbeUd);
  }
  free(p);
}

void sb_addon_health_probe_all(void (*onUpdate)(void *ud), void *ud) {
  cJSON *l = sb_addons();
  ahProbeGen++; ahProbePending = 0; ahProbeCb = onUpdate; ahProbeUd = ud;
  if (!l) { if (onUpdate) onUpdate(ud); return; }
  const cJSON *a;
  cJSON_ArrayForEach(a, l) {
    if (!sb_addon_on(a)) continue;
    const char *tu = js_str(a, "transportUrl", "");
    const cJSON *m = js_obj(a, "manifest");
    const char *nm = js_str(m, "name", "");
    if (!*tu || !*nm || strncmp(tu, "http", 4)) continue;
    AhProbe *p = calloc(1, sizeof *p);
    if (!p) continue;
    snprintf(p->name, sizeof p->name, "%s", nm);
    p->t0 = app_now(); p->gen = ahProbeGen;
    ahProbePending++;
    net_get_timeout(tu, 8000, on_ah_probe, p);
  }
  if (!ahProbePending && onUpdate) onUpdate(ud);
}

int sb_addon_health_probing(void) { return ahProbePending > 0; }
