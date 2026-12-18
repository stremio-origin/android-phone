/* Unit tests for src/core/setsync.c (real E2EE AES-256-GCM vault + LWW merge + TV<->Phone Handoff):
   - Backend config & detection (Cloud Vault, Google Drive Apps Script, GitHub Gist)
   - Zero-knowledge E2EE push (secrets never appear in plaintext in wire payload)
   - Cross-device pull & decryption (TV -> Phone) including v1.2.63 keys + handoffState
   - Whitelist enforcement (authKey never synced)
   - TV <-> Phone Handoff lifecycle (pipe/CR/LF sanitization, self-device filter, dismiss, 6h expiry)
   - Tampered ciphertext & wrong sync code rejection via AES-GCM tag verification */
#include "core/setsync.h"
#include "core/store.h"
#include "core/net.h"
#include "core/i18n.h"
#include "core/app.h"
#include "core/sbrand.h"
#include "platform/plat.h"
#include "cJSON.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_pass, g_fail;
#define CHECK(cond, msg) do { \
  if (cond) { g_pass++; } \
  else { g_fail++; fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); } \
} while (0)

/* ---- In-memory store mock (simulates 1 device at a time; reset between TV and Phone) ---- */
static cJSON *g_store;
static unsigned g_ser = 1;

static void mock_store_reset(void) {
  cJSON_Delete(g_store);
  g_store = cJSON_CreateObject();
  g_ser++;
}
const char *store_get(const char *k, const char *def) {
  const cJSON *v = g_store ? cJSON_GetObjectItemCaseSensitive(g_store, k) : NULL;
  return (v && cJSON_IsString(v) && v->valuestring) ? v->valuestring : def;
}
const char *store_kept(const char *k, const char *def) { return store_get(k, def); }
const char *store_root_get(const char *k, const char *def) { return store_get(k, def); }
void store_set(const char *k, const char *val) {
  if (!g_store) g_store = cJSON_CreateObject();
  cJSON_DeleteItemFromObjectCaseSensitive(g_store, k);
  cJSON_AddStringToObject(g_store, k, val ? val : "");
  g_ser++;
}
void store_root_set(const char *k, const char *val) { store_set(k, val); }
void store_root_remove(const char *k) { if (g_store) { cJSON_DeleteItemFromObjectCaseSensitive(g_store, k); g_ser++; } }
cJSON *store_node(const char *k) { return g_store ? cJSON_GetObjectItemCaseSensitive(g_store, k) : NULL; }
cJSON *store_root_node(const char *k) { return store_node(k); }
void store_set_node(const char *k, cJSON *node) {
  if (!g_store) g_store = cJSON_CreateObject();
  if (node && store_node(k) == node) { g_ser++; return; }
  cJSON_DeleteItemFromObjectCaseSensitive(g_store, k);
  if (node) cJSON_AddItemToObject(g_store, k, node);
  g_ser++;
}
void store_root_set_node(const char *k, cJSON *node) { store_set_node(k, node); }
unsigned store_serial(void) { return g_ser; }
void store_flush(void) {}

/* ---- Minimal runtime stubs ---- */
static double g_now = 1000.0;
double app_now(void) { return g_now; }
const char *plat_asset_dir(void) { return "."; }
int i18n_init(const char *dir, const char *lang) { (void)dir; (void)lang; return 1; }
int i18n_rtl(void) { return 0; }
void text_set_rtl(int rtl) { (void)rtl; }
void accent_apply(void) {}
void toast(const char *msg, int ms, const char *icon) { (void)msg; (void)ms; (void)icon; }
const char *T(const char *k) { return k; }
const char *T1(const char *k, const char *n, const char *v) { (void)n; (void)v; return k; }

static uint32_t g_rng = 0x12345678u;
int sb_random(void *buf, size_t n) {
  unsigned char *out = (unsigned char *)buf;
  for (size_t i = 0; i < n; i++) {
    g_rng = g_rng * 1664525u + 1013904223u;
    out[i] = (unsigned char)(g_rng >> 24);
  }
  return 1;
}

/* ---- In-memory mock Cloud Vault HTTP server ---- */
static int g_vault_exists;
static int g_vault_rev;
static long long g_vault_upd;
static char g_vault_blob[65536];
static char g_last_wire[65536];

typedef struct {
  char method[12], url[512];
  char *body;
  NetCb cb;
  void *ud;
} MockReq;
static MockReq g_q[8];
static int g_nq;

static unsigned enqueue_req(const char *method, const char *url, const char *body, size_t len, NetCb cb, void *ud) {
  if (g_nq < 8) {
    MockReq *r = &g_q[g_nq++];
    memset(r, 0, sizeof *r);
    snprintf(r->method, sizeof r->method, "%s", method);
    snprintf(r->url, sizeof r->url, "%s", url);
    if (body && len > 0) { r->body = malloc(len + 1); memcpy(r->body, body, len); r->body[len] = 0; }
    r->cb = cb; r->ud = ud;
  }
  return (unsigned)g_nq;
}

unsigned net_get(const char *url, NetCb cb, void *ud) { return enqueue_req("GET", url, NULL, 0, cb, ud); }
unsigned net_get_hdr(const char *url, const char *hdr, NetCb cb, void *ud) { (void)hdr; return enqueue_req("GET", url, NULL, 0, cb, ud); }
unsigned net_post_hdr_t(const char *url, const char *body, const char *ct, const char *hdr, int tmo, NetCb cb, void *ud) {
  (void)ct; (void)hdr; (void)tmo;
  return enqueue_req("POST", url, body, body ? strlen(body) : 0, cb, ud);
}
unsigned net_send(const char *method, const char *url, const char *hdr, const void *body, size_t len, int tmo, NetCb cb, void *ud) {
  (void)hdr; (void)tmo;
  return enqueue_req(method, url, (const char *)body, len, cb, ud);
}
void net_cancel(unsigned id) { (void)id; }
cJSON *net_json(const unsigned char *body) { return body ? cJSON_Parse((const char *)body) : NULL; }
void net_json_free(cJSON *j) { cJSON_Delete(j); }

static void pump_mock_net(void) {
  while (g_nq > 0) {
    MockReq r = g_q[0];
    memmove(&g_q[0], &g_q[1], (size_t)(g_nq - 1) * sizeof(MockReq));
    g_nq--;
    if (!strcmp(r.method, "GET")) {
      if (strstr(r.url, "/v1/caps")) {
        const char *resp = "{\"ok\":true,\"caps\":[\"v1\",\"v2\"]}";
        r.cb(200, (const unsigned char *)resp, strlen(resp), r.ud);
      } else if (!g_vault_exists) {
        const char *resp = "{\"ok\":false,\"code\":404,\"error\":\"not found\"}";
        r.cb(404, (const unsigned char *)resp, strlen(resp), r.ud);
      } else {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddTrueToObject(o, "ok");
        cJSON_AddNumberToObject(o, "v", 2);
        cJSON_AddNumberToObject(o, "rev", g_vault_rev);
        cJSON_AddNumberToObject(o, "updatedAt", (double)g_vault_upd);
        cJSON_AddStringToObject(o, "blob", g_vault_blob);
        char *s = cJSON_PrintUnformatted(o); cJSON_Delete(o);
        r.cb(200, (const unsigned char *)s, strlen(s), r.ud);
        free(s);
      }
    } else if (!strcmp(r.method, "PUT")) {
      snprintf(g_last_wire, sizeof g_last_wire, "%s", r.body ? r.body : "");
      cJSON *in = r.body ? cJSON_Parse(r.body) : NULL;
      const cJSON *bl = in ? cJSON_GetObjectItemCaseSensitive(in, "blob") : NULL;
      if (bl && cJSON_IsString(bl) && bl->valuestring) {
        g_vault_exists = 1;
        g_vault_rev++;
        g_vault_upd = (long long)time(NULL);
        snprintf(g_vault_blob, sizeof g_vault_blob, "%s", bl->valuestring);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddTrueToObject(o, "ok");
        cJSON_AddNumberToObject(o, "rev", g_vault_rev);
        cJSON_AddNumberToObject(o, "updatedAt", (double)g_vault_upd);
        char *s = cJSON_PrintUnformatted(o); cJSON_Delete(o);
        r.cb(200, (const unsigned char *)s, strlen(s), r.ud);
        free(s);
      } else {
        const char *resp = "{\"ok\":false,\"error\":\"bad body\"}";
        r.cb(400, (const unsigned char *)resp, strlen(resp), r.ud);
      }
      cJSON_Delete(in);
    }
    free(r.body);
  }
}

int main(void) {
  /* 1. Backend configuration & detection */
  mock_store_reset();
  setsync_init(0); /* TV device */
  CHECK(setsync_configured() == 0, "unconfigured initially");

  CHECK(setsync_set_config("https://script.google.com/macros/s/AKfycb123/exec", "alpha-beta-gamma-delta") == 1, "gdrive configured");
  CHECK(setsync_configured() == 1, "gdrive configured flag");
  CHECK(!strcmp(setsync_backend_name(), "Google Drive"), "backend name == Google Drive");

  CHECK(setsync_set_config("github", "ghp_dummy_token_1234567890") == 1, "gist configured");
  CHECK(setsync_configured() == 1, "gist configured flag");
  CHECK(!strcmp(setsync_backend_name(), "GitHub Gist"), "backend name == GitHub Gist");

  CHECK(setsync_set_config("https://vault.example", "short") == 0, "short sync code (<6) rejected");
  CHECK(setsync_set_config("https://vault.example", "alpha-beta-gamma-delta") == 1, "cloud vault configured");
  CHECK(setsync_configured() == 1, "cloud vault configured flag");

  /* QR pairing URI round-trip */
  char pairUri[512];
  CHECK(setsync_pair_uri(pairUri, sizeof pairUri) == 1 && strstr(pairUri, "alpha-beta-gamma-delta") != NULL, "pair URI generated");
  setsync_clear_config();
  CHECK(setsync_configured() == 0, "cleared config");
  CHECK(setsync_import_pair(pairUri) == 1 && setsync_configured() == 1, "pair URI imported cleanly");

  /* 2. Set TV preferences (including v1.2.63 keys + sensitive key + forbidden authKey) & Handoff */
  store_set("subsHdrBright", "70");
  store_set("subsPixelShift", "true");
  store_set("ambientSpeed", "dynamic");
  store_set("resumeBackSec", "5");
  store_set("confirmExitPlay", "true");
  store_set("streamsSortMode", "size");
  store_set("autoTryNext", "true");
  store_set("aiKey", "sk-secret-ai-key-999");
  store_set("authKey", "FORBIDDEN_STREMIO_AUTH_TOKEN");

  /* Handoff with pipe & newline chars to verify sanitization */
  setsync_handoff_send("series", "tt0944947", "tt0944947:1:3", "Game|of\nThrones", 1425.0, 3480.0, 0);
  SyncHandoff hf;
  CHECK(setsync_handoff_get(&hf) == 0, "own device does not show its own handoff");

  /* 3. Push E2EE vault from TV */
  setsync_push();
  pump_mock_net();
  CHECK(!setsync_busy(), "TV push completed");
  CHECK(g_vault_exists == 1 && g_vault_rev == 1, "cloud vault created at rev 1");
  CHECK(strlen(g_vault_blob) > 40, "encrypted blob populated");

  /* Zero-knowledge check: secrets & titles MUST NOT appear in plaintext on the wire */
  CHECK(strstr(g_last_wire, "sk-secret-ai-key-999") == NULL, "aiKey encrypted (no plaintext leak)");
  CHECK(strstr(g_last_wire, "FORBIDDEN_STREMIO_AUTH_TOKEN") == NULL, "authKey never uploaded");
  CHECK(strstr(g_last_wire, "tt0944947") == NULL, "handoffState encrypted (no plaintext leak)");

  /* 4. Simulate second device: fresh store, same sync code, pull E2EE vault */
  mock_store_reset();
  setsync_clear_config();
  CHECK(setsync_set_config("https://vault.example", "alpha-beta-gamma-delta") == 1, "Device B config set");
  setsync_pull();
  pump_mock_net();
  CHECK(!setsync_busy(), "Device B pull completed");

  CHECK(!strcmp(store_get("subsHdrBright", ""), "70"), "synced subsHdrBright == 70");
  CHECK(!strcmp(store_get("subsPixelShift", ""), "true"), "synced subsPixelShift == true");
  CHECK(!strcmp(store_get("ambientSpeed", ""), "dynamic"), "synced ambientSpeed == dynamic");
  CHECK(!strcmp(store_get("resumeBackSec", ""), "5"), "synced resumeBackSec == 5");
  CHECK(!strcmp(store_get("confirmExitPlay", ""), "true"), "synced confirmExitPlay == true");
  CHECK(!strcmp(store_get("streamsSortMode", ""), "size"), "synced streamsSortMode == size");
  CHECK(!strcmp(store_get("autoTryNext", ""), "true"), "synced autoTryNext == true");
  CHECK(!strcmp(store_get("aiKey", ""), "sk-secret-ai-key-999"), "synced E2EE aiKey decrypted intact");
  CHECK(!strcmp(store_get("authKey", "NONE"), "NONE"), "authKey was NOT synced across devices");

  /* 5. Verify Handoff decrypted cleanly (pipe/LF sanitized) and cross-device parsing works */
  const char *rawHf = store_get("handoffState", "");
  CHECK(strstr(rawHf, "|series|tt0944947|tt0944947:1:3|1425|3480|Game of Thrones") != NULL, "handoffState decrypted & pipe/newline sanitized");
  {
    /* Swap device prefix to another TV so same-process setsync_handoff_get treats it as remote */
    char remoteTv[256];
    const char *bar = strchr(rawHf, '|');
    snprintf(remoteTv, sizeof remoteTv, "tv-other99%s", bar ? bar : "");
    store_set("handoffState", remoteTv);
  }
  CHECK(setsync_handoff_get(&hf) == 1, "Remote TV handoff visible");
  CHECK(hf.valid == 1 && hf.fromPhone == 0, "handoff from TV (fromPhone == 0)");
  CHECK(!strcmp(hf.type, "series") && !strcmp(hf.id, "tt0944947") && !strcmp(hf.vid, "tt0944947:1:3"), "handoff ids match");
  CHECK(hf.pos == 1425.0 && hf.dur == 3480.0, "handoff pos/dur match");
  CHECK(!strcmp(hf.title, "Game of Thrones"), "pipe and newline sanitized to spaces");

  /* Dismiss hides the handoff; newer timestamp makes it reappear; >6h old expires */
  setsync_handoff_dismiss();
  CHECK(setsync_handoff_get(&hf) == 0, "dismissed handoff is hidden");
  {
    char newer[256];
    long long tNew = (long long)time(NULL) + 60;
    snprintf(newer, sizeof newer, "ph-other1|%lld|movie|tt1375666|tt1375666|600|8880|Inception", tNew);
    store_set("handoffState", newer);
    CHECK(setsync_handoff_get(&hf) == 1 && hf.fromPhone == 1 && !strcmp(hf.title, "Inception"), "newer phone handoff appears with fromPhone == 1");

    char stale[256];
    long long tOld = (long long)time(NULL) - 30000; /* > 6 hours old */
    snprintf(stale, sizeof stale, "tv-old1|%lld|movie|tt1375666|tt1375666|600|8880|OldFilm", tOld);
    store_set("handoffState", stale);
    CHECK(setsync_handoff_get(&hf) == 0, "handoff older than 6h expires");
  }

  /* 5b. Bidirectional 2-way merge (OP_SYNC): change one key locally without calling setsync_tick()
     first — verifies sync_scan_local_changes() captures fresh local edits before merging */
  store_set("ambientSpeed", "chill");
  setsync_now();
  pump_mock_net();
  CHECK(!setsync_busy() && g_vault_rev == 2, "2-way sync pushed merged vault at rev 2");
  CHECK(!strcmp(store_get("subsHdrBright", ""), "70") && !strcmp(store_get("ambientSpeed", ""), "chill"), "2-way sync preserved cloud keys and kept newer local change without prior tick");

  /* 5c. Long value (>256 bytes, e.g. 320-byte aiKey) round-trips intact without truncation */
  char longKey[324];
  memset(longKey, 'K', 320); longKey[320] = 0;
  store_set("aiKey", longKey);
  setsync_push();
  pump_mock_net();
  CHECK(!setsync_busy() && g_vault_rev == 3, "long value pushed at rev 3");
  store_set("aiKey", "short");
  setsync_pull();
  pump_mock_net();
  CHECK(!strcmp(store_get("aiKey", ""), longKey), "320-byte value restored intact (not truncated at 256)");

  /* 5d. Changing sync config while a sync request is in-flight cancels it cleanly */
  store_set("subsHdrBright", "55");
  setsync_pull();
  CHECK(setsync_busy() == 1, "pull in-flight before config change");
  CHECK(setsync_set_config("https://other-vault.example", "new-sync-code-5678") == 1, "reconfigure cancels in-flight sync");
  CHECK(setsync_busy() == 0, "busy cleared after config change");
  pump_mock_net(); /* stale response from old request arrives */
  CHECK(!strcmp(store_get("subsHdrBright", ""), "55"), "stale in-flight response ignored after config change");
  CHECK(setsync_set_config("https://vault.example", "alpha-beta-gamma-delta") == 1, "restore vault config");

  /* 6. Tampered ciphertext & wrong sync code rejected by AES-GCM */
  store_set("subsHdrBright", "85");
  char savedBlob[65536];
  snprintf(savedBlob, sizeof savedBlob, "%s", g_vault_blob);
  size_t blen = strlen(g_vault_blob);
  if (blen > 4) g_vault_blob[blen - 3] ^= 0x01; /* flip 1 bit in GCM tag */
  setsync_pull();
  pump_mock_net();
  CHECK(!strcmp(store_get("subsHdrBright", ""), "85"), "tampered vault rejected without corrupting local settings");
  char stBuf[128]; setsync_status(stBuf, sizeof stBuf);
  CHECK(strstr(stBuf, "Wrong sync code") != NULL, "tamper sets clear error status");

  /* Restore valid blob, try wrong sync code */
  snprintf(g_vault_blob, sizeof g_vault_blob, "%s", savedBlob);
  CHECK(setsync_set_config("https://vault.example", "wrong-sync-code-1234") == 1, "wrong sync code config set");
  setsync_pull();
  pump_mock_net();
  CHECK(!strcmp(store_get("subsHdrBright", ""), "85"), "wrong sync code rejected cleanly");

  cJSON_Delete(g_store); g_store = NULL;
  printf("setsync tests: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
