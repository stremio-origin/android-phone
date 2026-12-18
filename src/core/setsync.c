/* Two-way cloud settings sync (LWW field-level merge) across LG webOS & Android Phone.
   Supports 3 cloud-hosted backends with zero Docker/VPS required:
     - Google Drive (via Google Apps Script Web App)
     - GitHub Secret Gist (zero deploy — just a GitHub gist token)
     - Cloudflare Workers + KV (/v1/vault REST API) */
#include "core/setsync.h"
#include "core/store.h"
#include "core/net.h"
#include "core/json.h"
#include "core/i18n.h"
#include "core/app.h"
#include "core/sbrand.h"
#include "platform/plat.h"
#include "sbcrypto.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

void text_set_rtl(int rtl); /* (ui/text.h: the UI direction, after a language synced in) */

__attribute__((weak)) void setsync_on_applied(void) {}
__attribute__((weak)) void board_invalidate(void) {}

#define GIST_FILE "stremio-origin-settings.json"

/* Whitelisted user preferences synced across devices (never authKey, user, library, hardware caps or UI scale) */
static const char *const SYNC_KEYS[] = {
  /* Playback */
  "autoBest", "seekStep", "bingeWatch", "enableNextVideo", "nextCard", "showChapters",
  "seekPreviews", "seekPreviewsWait", "skipIntro", "aspectMode", "sleepTimer", "watchedPct",
  "nextCountdown", "bingeLimit", "oledDim", "warmNight", "autoTryNext", "upcomingDays", "metaSource",
  "netCacheMs", "streamLangBoost", "addonTimeout", "seekLongStep", "playerPtr", "playFromHome",
  "dv7Convert", "p2pTcpOnly", "seekPreviewsTorrent", "secondClock", "playerOrient", "libQuickFilter",
  "resumeBackSec", "confirmExitPlay", "streamsSortMode",
  "colorRed", "colorGreen", "colorYellow", "colorBlue",
  /* Downloads (the phone: kept here too, so a reinstall brings them back) */
  "dlAuto", "dlQuality", "dlMaxRes", "dlRate", "dlHdr", "dlAtOnce", "dlMode", "dlWifi",
  /* Subtitles */
  "subsLang", "subsMode", "subsDualLang", "subsTrayFilter", "subsStripHi", "subsHiPref", "subtitleSize", "subsFont",
  "subsFontAr", "subsColor", "subsOutlineColor", "subsBgStyle", "subsBright", "subsHdrBright", "subsPixelShift", "subsPosPct",
  "subsPosition", "subsAssStyle", "subsOutlineW", "subsShadow", "subsAlign", "subDelayStep", "subsAutoSync",
  "pgNotice", "pgSpoilers", "pgMeter", "pgColors",
  /* Audio */
  "defaultAudioTrack", "enableDefaultAudioTrack", "audioMode", "audDelayMs", "dtsMode", "uiSoundVol",
  /* Appearance & UI */
  "uiLang", "accent", "uiGlass", "uiMotion", "uiFont", "menuGlow", "ambientGlow", "ambientSpeed", "clockFormat", "spoilers", "ssDelay", "bgTrailer", "bgTrailerVol",
  "trailerPlace", "bgTrailerDelay", "bgTrailerAutoFull", "trailerQuality", "uiSound", "libSort", "hideAdult", "playSpeed", "seekPrevSize",
  /* TV <-> Phone 1-Click Handoff */
  "handoffState",
  /* Trakt preferences (toggles only, never OAuth tokens) */
  "traktScrobble", "traktMarks", "traktCw", "traktRows",
  /* Optional TMDB, Trakt & AI assistant config synced end-to-end encrypted across TV & phone */
  "tmdbKey", "traktClientId", "traktClientSecret", "aiProvider", "aiKey", "aiModel", "aiUrl",
  NULL
};
#define NSYNC_KEYS ((int)(sizeof SYNC_KEYS / sizeof SYNC_KEYS[0]) - 1)

enum { OP_NONE = 0, OP_SYNC = 1, OP_PUSH = 2, OP_PULL = 3 };
enum { BK_CLOUD = 0, BK_GDRIVE = 1, BK_GIST = 2 };

static struct {
  int inited, isPhone, busy, op, silent, bootDone;
  unsigned serial, lastStoreSer, reqId;
  int rev;
  long long lastAt;
  double bootAt, dirtyAt;
  int dirty;
  char dev[24];
  char lastErr[128];
  char snap[NSYNC_KEYS][512];
  int snapHas[NSYNC_KEYS];
  /* Pending stats for 2-step GitHub Gist sync */
  int gistApplied, gistPushed, gistNextRev;
  long long gistNextAt;
  /* v2: one opaque, encrypted vault; the merge is here, the server only keeps the bytes and the revision (CAS) */
  int v2, stage, remoteV, remoteRev, remoteExists, writeTries, verify, legacy, pendingApplied, pendingPushed;
  long long remoteUpd;
  cJSON *remoteKeys; /* owned */
  uint8_t key[32], blobHash[32]; int blobHashSet; /* the gist's last blob, to see whether our write is the one there */
  char vid[33], tok[65];
} G;
static void v2_free_remote(void);
static int v2_parse_remote(const cJSON *j);
static void v2_after_read(void);

static int backend_kind(const char *url) {
  if (!url || !*url) return BK_CLOUD;
  if (strstr(url, "script.google.com") != NULL) return BK_GDRIVE;
  if (!strcasecmp(url, "github") || !strcasecmp(url, "gist") || strstr(url, "api.github.com") != NULL) return BK_GIST;
  return BK_CLOUD;
}

static void hex_encode(const uint8_t *in, size_t n, char *out) {
  static const char *H = "0123456789abcdef";
  for (size_t i = 0; i < n; i++) { out[i * 2] = H[in[i] >> 4]; out[i * 2 + 1] = H[in[i] & 15]; }
  out[n * 2] = 0;
}

/* HKDF-SHA256, one 32-byte block (RFC 5869): the sync code's own bytes never leave the device, and the vault's
   values are sealed with a key only the code's holders can make */
static void hkdf32(const uint8_t ikm[32], const char *salt, const char *info, uint8_t out[32]) {
  uint8_t prk[32], msg[96]; size_t il = strlen(info);
  sbc_hmac_sha256((const uint8_t *)salt, strlen(salt), ikm, 32, prk);
  if (il > sizeof msg - 1) il = sizeof msg - 1;
  memcpy(msg, info, il); msg[il] = 1;
  sbc_hmac_sha256(prk, 32, msg, il + 1, out);
}
static void derive_creds(const char *code, char vaultId[33], char token[65], uint8_t key[32]) {
  char buf[320]; uint8_t h[32];
  snprintf(buf, sizeof buf, "stremio-origin-sync-v1:vault:%s", code);
  sbc_sha256(buf, strlen(buf), h);
  hex_encode(h, 16, vaultId);
  snprintf(buf, sizeof buf, "stremio-origin-sync-v1:auth:%s", code);
  sbc_sha256(buf, strlen(buf), h);
  hex_encode(h, 32, token);
  if (key) { snprintf(buf, sizeof buf, "stremio-origin-sync-v2:enc:%s", code); sbc_sha256(buf, strlen(buf), h); hkdf32(h, "stremio-origin-sync-v2", "settings-blob", key); }
}
/* ---- base64, for the sealed vault (standard alphabet, no line breaks) ---- */
static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static char *b64e(const uint8_t *d, size_t n) {
  char *o = malloc((n + 2) / 3 * 4 + 1); if (!o) return NULL; size_t k = 0;
  for (size_t i = 0; i < n; i += 3) {
    uint32_t v = (uint32_t)d[i] << 16; if (i + 1 < n) v |= (uint32_t)d[i + 1] << 8; if (i + 2 < n) v |= d[i + 2];
    o[k++] = B64[(v >> 18) & 63]; o[k++] = B64[(v >> 12) & 63]; o[k++] = i + 1 < n ? B64[(v >> 6) & 63] : '='; o[k++] = i + 2 < n ? B64[v & 63] : '=';
  }
  o[k] = 0; return o;
}
static int b64v(char c) { const char *p = strchr(B64, c); return p ? (int)(p - B64) : -1; }
static uint8_t *b64d(const char *s, size_t *outN) {
  *outN = 0; if (!s) return NULL; size_t n = strlen(s); uint8_t *o = malloc(n / 4 * 3 + 3); if (!o) return NULL; uint32_t v = 0; int bits = 0; size_t k = 0;
  for (size_t i = 0; i < n; i++) { char c = s[i]; if (c == '=' || c == '\n' || c == '\r' || c == ' ' || c == '\t') continue; int q = b64v(c); if (q < 0) { free(o); return NULL; } v = (v << 6) | (uint32_t)q; bits += 6; if (bits >= 8) { bits -= 8; o[k++] = (uint8_t)((v >> bits) & 255); } }
  *outN = k; return o;
}
/* ---- the sealed vault: 12 random bytes of nonce, AES-256-GCM, the vault id (or the gist's name) as associated data ---- */
static char *seal_keys(cJSON *keys, const uint8_t key[32], const char *aad) {
  char *js = cJSON_PrintUnformatted(keys); if (!js) return NULL; size_t n = strlen(js);
  uint8_t iv[12]; if (!sb_random(iv, sizeof iv)) { free(js); return NULL; }
  uint8_t *buf = malloc(12 + n + 16); if (!buf) { free(js); return NULL; }
  memcpy(buf, iv, 12);
  sbc_gcm_encrypt(key, 256, iv, (const uint8_t *)aad, strlen(aad), (const uint8_t *)js, n, buf + 12, buf + 12 + n);
  free(js); char *out = b64e(buf, 12 + n + 16); free(buf); return out;
}
static cJSON *open_keys(const char *blob, const uint8_t key[32], const char *aad) {
  size_t n = 0; uint8_t *buf = b64d(blob, &n); if (!buf || n < 28) { free(buf); return NULL; }
  size_t cl = n - 28; uint8_t *pt = malloc(cl + 1); if (!pt) { free(buf); return NULL; }
  int ok = sbc_gcm_decrypt(key, 256, buf, (const uint8_t *)aad, strlen(aad), buf + 12, cl, buf + 12 + cl, pt);
  free(buf); if (!ok) { free(pt); return NULL; }
  pt[cl] = 0; cJSON *j = cJSON_ParseWithLength((const char *)pt, cl); free(pt);
  if (!cJSON_IsObject(j)) { cJSON_Delete(j); return NULL; } return j;
}
static const char *v2_aad(void) { return backend_kind(store_root_get("syncUrl", "")) == BK_GIST ? "stremio-origin-gist-v2" : G.vid; }

static cJSON *st_node(int create) {
  cJSON *n = store_root_node("syncSt");
  if (!cJSON_IsObject(n)) {
    if (!create) return NULL;
    n = cJSON_CreateObject();
    store_root_set_node("syncSt", n);
  }
  return n;
}

static cJSON *ts_node(int create) {
  cJSON *st = st_node(create); if (!st) return NULL;
  cJSON *ts = cJSON_GetObjectItemCaseSensitive(st, "ts");
  if (!cJSON_IsObject(ts)) {
    if (!create) return NULL;
    cJSON_DeleteItemFromObjectCaseSensitive(st, "ts");
    ts = cJSON_AddObjectToObject(st, "ts");
  }
  return ts;
}

static void ts_get(const char *key, long long *outTs, const char **outDev) {
  *outTs = 0; if (outDev) *outDev = "";
  const cJSON *ts = ts_node(0); if (!ts) return;
  const cJSON *a = cJSON_GetObjectItemCaseSensitive(ts, key);
  if (!cJSON_IsArray(a) || cJSON_GetArraySize(a) < 2) return;
  const cJSON *t = cJSON_GetArrayItem(a, 0), *d = cJSON_GetArrayItem(a, 1);
  if (cJSON_IsNumber(t)) *outTs = (long long)t->valuedouble;
  if (outDev && cJSON_IsString(d) && d->valuestring) *outDev = d->valuestring;
}

static void ts_put(const char *key, long long t, const char *dev) {
  cJSON *ts = ts_node(1); if (!ts) return;
  cJSON *a = cJSON_CreateArray();
  cJSON_AddItemToArray(a, cJSON_CreateNumber((double)t));
  cJSON_AddItemToArray(a, cJSON_CreateString(dev ? dev : ""));
  cJSON_DeleteItemFromObjectCaseSensitive(ts, key);
  cJSON_AddItemToObject(ts, key, a);
  store_root_set_node("syncSt", st_node(1));
}
/* Local edits advance past any prior timestamp on the key (Lamport step): prevents same-second edits or minor device clock skew from being overwritten on the next sync. */
static void ts_put_local(const char *key, long long now) {
  long long prevTs = 0;
  ts_get(key, &prevTs, NULL);
  if (now <= prevTs) now = prevTs + 1;
  ts_put(key, now, G.dev);
}

static void st_save_meta(void) {
  cJSON *st = st_node(1); if (!st) return;
  cJSON_DeleteItemFromObjectCaseSensitive(st, "dev"); cJSON_AddStringToObject(st, "dev", G.dev);
  cJSON_DeleteItemFromObjectCaseSensitive(st, "rev"); cJSON_AddNumberToObject(st, "rev", (double)G.rev);
  cJSON_DeleteItemFromObjectCaseSensitive(st, "last"); cJSON_AddNumberToObject(st, "last", (double)G.lastAt);
  store_root_set_node("syncSt", st);
}

static int is_newer(long long aTs, const char *aDev, long long bTs, const char *bDev) {
  if (aTs != bTs) return aTs > bTs;
  return strcmp(aDev ? aDev : "", bDev ? bDev : "") > 0;
}

static void snapshot_local(void) {
  for (int i = 0; i < NSYNC_KEYS; i++) {
    const char *v = store_kept(SYNC_KEYS[i], NULL);
    G.snapHas[i] = v != NULL;
    snprintf(G.snap[i], sizeof G.snap[i], "%s", v ? v : "");
  }
  G.lastStoreSer = store_serial();
}

static void ensure_dev_id(void) {
  cJSON *st = st_node(0);
  const char *d = st ? js_str(st, "dev", "") : "";
  if (d && strlen(d) >= 6 && strlen(d) < sizeof G.dev) {
    snprintf(G.dev, sizeof G.dev, "%s", d);
    G.rev = (int)js_num(st, "rev", 0);
    G.lastAt = (long long)js_num(st, "last", 0);
    return;
  }
  uint8_t h[32];
  if (!sb_random(h, 4)) {
    unsigned int seed = (unsigned int)time(NULL) ^ (unsigned int)(uintptr_t)&G;
    char raw[64];
    snprintf(raw, sizeof raw, "%s|%u|%lld", G.isPhone ? "ph" : "tv", seed, (long long)time(NULL));
    sbc_sha256(raw, strlen(raw), h);
  }
  snprintf(G.dev, sizeof G.dev, "%s-%02x%02x%02x%02x", G.isPhone ? "ph" : "tv", h[0], h[1], h[2], h[3]);
  st_save_meta();
}

void setsync_init(int isPhone) {
  if (G.inited) return;
  G.inited = 1; G.isPhone = isPhone ? 1 : 0;
  G.serial = 1; G.bootAt = app_now();
  ensure_dev_id();
  snapshot_local();
  G.legacy = !strcmp(store_root_get("syncCaps", ""), "v1"); /* (the server said it has no v2: show it in the status) */
}

int setsync_configured(void) {
  const char *u = store_root_get("syncUrl", ""), *c = store_root_get("syncCode", "");
  if (!u || !*u || !c || strlen(c) < 6) return 0;
  return strncmp(u, "http://", 7) == 0 || strncmp(u, "https://", 8) == 0 || !strcasecmp(u, "github") || !strcasecmp(u, "gist");
}

const char *setsync_backend_name(void) {
  if (!setsync_configured()) return "";
  int bk = backend_kind(store_root_get("syncUrl", ""));
  if (bk == BK_GDRIVE) return "Google Drive";
  if (bk == BK_GIST) return "GitHub Gist";
  return "Cloudflare / Custom";
}

int setsync_busy(void) { return G.busy; }
unsigned setsync_serial(void) { return G.serial; }
const char *setsync_device_id(void) { if (!G.inited) setsync_init(0); return G.dev; }
int setsync_rev(void) { return G.rev; }
long long setsync_last_at(void) { return G.lastAt; }

static void trim_copy(const char *src, char *dst, size_t cap) {
  if (!src) { dst[0] = 0; return; }
  while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n') src++;
  size_t n = strlen(src);
  while (n > 0 && (src[n - 1] == ' ' || src[n - 1] == '\t' || src[n - 1] == '\r' || src[n - 1] == '\n')) n--;
  if (n >= cap) n = cap - 1;
  memcpy(dst, src, n); dst[n] = 0;
}

int setsync_set_config(const char *url, const char *code) {
  if (!G.inited) setsync_init(0);
  char u[320], c[160];
  trim_copy(url, u, sizeof u);
  trim_copy(code, c, sizeof c);
  if (!strcasecmp(u, "github") || !strcasecmp(u, "gist")) {
    snprintf(u, sizeof u, "https://api.github.com/gists");
  }
  size_t ul = strlen(u);
  while (ul > 0 && u[ul - 1] == '/') u[--ul] = 0;
  if (strncmp(u, "http://", 7) != 0 && strncmp(u, "https://", 8) != 0) return 0;
  if (ul < 10 || strlen(c) < 6) return 0;
  const char *prevUrl = store_root_get("syncUrl", ""), *prevCode = store_root_get("syncCode", "");
  if (strcmp(prevUrl, u) != 0 || strcmp(prevCode, c) != 0) {
    if (G.busy && G.reqId) net_cancel(G.reqId); /* abort any in-flight sync against the previous vault */
    G.busy = 0; G.op = OP_NONE; G.reqId = 0; G.silent = 0;
    v2_free_remote(); G.v2 = 0; G.stage = 0; G.verify = 0; G.writeTries = 0;
    store_root_remove("syncGistId");
    store_root_remove("syncCaps"); /* (a new code or server: ask it again what it can do) */
    G.legacy = 0;
  }
  store_root_set("syncUrl", u);
  store_root_set("syncCode", c);
  if (!store_root_get("syncAuto", NULL)) store_root_set("syncAuto", "true");
  store_flush();
  G.lastErr[0] = 0;
  G.serial++;
  return 1;
}

void setsync_clear_config(void) {
  if (G.busy && G.reqId) net_cancel(G.reqId); /* (a request in flight: its answer never lands after the clear) */
  G.busy = 0; G.op = OP_NONE; G.reqId = 0; G.silent = 0;
  v2_free_remote(); G.v2 = 0; G.stage = 0; G.verify = 0; G.writeTries = 0; G.legacy = 0;
  store_root_remove("syncUrl");
  store_root_remove("syncCode");
  store_root_remove("syncGistId");
  store_root_remove("syncCaps");
  store_root_remove("syncSt");
  store_flush();
  G.rev = 0; G.lastAt = 0; G.lastErr[0] = 0; G.dirty = 0;
  ensure_dev_id();
  G.serial++;
}

void setsync_gen_code(char *out, size_t cap) {
  static const char *ALPHA = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  static unsigned counter;
  uint8_t h[32];
  if (!sb_random(h, 16)) {
    char seed[96];
    snprintf(seed, sizeof seed, "%s|%lld|%u|%p", G.dev, (long long)time(NULL), ++counter, (void *)out);
    sbc_sha256(seed, strlen(seed), h);
  }
  char tmp[16]; int k = 0;
  for (int i = 0; i < 12; i++) {
    if (i == 4 || i == 8) tmp[k++] = '-';
    tmp[k++] = ALPHA[h[i] & 31];
  }
  tmp[k] = 0;
  snprintf(out, cap, "%s", tmp);
}

static void pct_encode(const char *s, char *out, size_t cap) {
  static const char *H = "0123456789ABCDEF";
  size_t o = 0;
  for (; s && *s && o + 4 < cap; s++) {
    unsigned char c = (unsigned char)*s;
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~')
      out[o++] = (char)c;
    else { out[o++] = '%'; out[o++] = H[c >> 4]; out[o++] = H[c & 15]; }
  }
  out[o] = 0;
}

static int hex_val(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static void pct_decode(const char *s, size_t len, char *out, size_t cap) {
  size_t o = 0;
  for (size_t i = 0; i < len && o + 1 < cap; i++) {
    if (s[i] == '%' && i + 2 < len) {
      int a = hex_val(s[i + 1]), b = hex_val(s[i + 2]);
      if (a >= 0 && b >= 0) { out[o++] = (char)((a << 4) | b); i += 2; continue; }
    }
    out[o++] = (s[i] == '+') ? ' ' : s[i];
  }
  out[o] = 0;
}

int setsync_pair_uri(char *out, size_t cap) {
  if (out && cap) out[0] = 0;
  if (!setsync_configured() || !out || cap < 64) return 0;
  char eu[420], ec[220];
  pct_encode(store_root_get("syncUrl", ""), eu, sizeof eu);
  pct_encode(store_root_get("syncCode", ""), ec, sizeof ec);
  int n = snprintf(out, cap, "https://kbarni05.github.io/webos/sync.html#u=%s&c=%s", eu, ec);
  return n > 0 && (size_t)n < cap;
}

static int extract_kv(const char *q, const char *name, char *out, size_t cap) {
  out[0] = 0; size_t nl = strlen(name);
  for (const char *p = q; p && *p; ) {
    const char *amp = strchr(p, '&');
    size_t seg = amp ? (size_t)(amp - p) : strlen(p);
    if (seg > nl + 1 && !strncmp(p, name, nl) && p[nl] == '=') {
      pct_decode(p + nl + 1, seg - nl - 1, out, cap);
      return out[0] != 0;
    }
    p = amp ? amp + 1 : NULL;
  }
  return 0;
}

int setsync_import_pair(const char *text) {
  if (!text || !*text) return 0;
  char buf[1024]; trim_copy(text, buf, sizeof buf);
  if (!buf[0]) return 0;
  /* Format 1: JSON { "url": "...", "code": "..." } */
  if (buf[0] == '{') {
    cJSON *j = cJSON_Parse(buf);
    if (!cJSON_IsObject(j)) { cJSON_Delete(j); return 0; }
    const char *u = js_str(j, "url", js_str(j, "u", ""));
    const char *c = js_str(j, "code", js_str(j, "c", ""));
    int ok = setsync_set_config(u, c);
    cJSON_Delete(j);
    return ok;
  }
  /* Format 2: URL with #u=...&c=... or ?u=...&c=... (sync.html or sbsync://) */
  const char *q = strchr(buf, '#');
  if (!q) q = strchr(buf, '?');
  if (q && q[1]) {
    char u[320], c[160];
    if (extract_kv(q + 1, "u", u, sizeof u) && extract_kv(q + 1, "c", c, sizeof c))
      return setsync_set_config(u, c);
    if (extract_kv(q + 1, "url", u, sizeof u) && extract_kv(q + 1, "code", c, sizeof c))
      return setsync_set_config(u, c);
  }
  return 0;
}

static int apply_remote_keys(const cJSON *keys, int forceAll) {
  if (!cJSON_IsObject(keys)) return 0;
  int applied = 0, snapSaved = 0;
  char prevLang[32]; snprintf(prevLang, sizeof prevLang, "%s", store_kept("uiLang", "auto"));
  char prevAcc[32]; snprintf(prevAcc, sizeof prevAcc, "%s", store_kept("accent", "logo"));
  for (int i = 0; i < NSYNC_KEYS; i++) {
    const char *k = SYNC_KEYS[i];
    const cJSON *a = cJSON_GetObjectItemCaseSensitive(keys, k);
    if (!cJSON_IsArray(a) || cJSON_GetArraySize(a) < 3) continue;
    const cJSON *v = cJSON_GetArrayItem(a, 0), *t = cJSON_GetArrayItem(a, 1), *d = cJSON_GetArrayItem(a, 2);
    if (!cJSON_IsString(v) || !v->valuestring || !cJSON_IsNumber(t) || !cJSON_IsString(d)) continue;
    if (strlen(v->valuestring) >= sizeof G.snap[0]) continue;
    long long rTs = (long long)t->valuedouble;
    const char *rDev = d->valuestring ? d->valuestring : "";
    long long lTs = 0; const char *lDev = "";
    ts_get(k, &lTs, &lDev);
    const char *cur = store_kept(k, NULL);
    if (forceAll || !cur || is_newer(rTs, rDev, lTs, lDev)) {
      if (!cur || strcmp(cur, v->valuestring) != 0) {
        if (!snapSaved) { setsync_save_snapshot(); snapSaved = 1; }
        store_set(k, v->valuestring);
        applied++;
      }
      ts_put(k, rTs, rDev);
    }
  }
  /* Per-show smart memory (__showPrefs): merge show entries inside the same E2E encrypted blob */
  {
    const cJSON *spA = cJSON_GetObjectItemCaseSensitive(keys, "__showPrefs");
    if (cJSON_IsArray(spA) && cJSON_GetArraySize(spA) >= 3) {
      const cJSON *v = cJSON_GetArrayItem(spA, 0), *t = cJSON_GetArrayItem(spA, 1), *d = cJSON_GetArrayItem(spA, 2);
      if (cJSON_IsString(v) && v->valuestring && strlen(v->valuestring) < 16384 && cJSON_IsNumber(t) && cJSON_IsString(d)) {
        long long rTs = (long long)t->valuedouble, lTs = 0; const char *rDev = d->valuestring ? d->valuestring : "", *lDev = "";
        ts_get("__showPrefs", &lTs, &lDev);
        if (forceAll || is_newer(rTs, rDev, lTs, lDev)) {
          cJSON *rj = cJSON_Parse(v->valuestring);
          if (cJSON_IsObject(rj)) {
            cJSON *loc = store_node("showPrefs");
            if (!cJSON_IsObject(loc)) { loc = cJSON_CreateObject(); store_set_node("showPrefs", loc); }
            const cJSON *item;
            cJSON_ArrayForEach(item, rj) if (item->string && cJSON_IsObject(item)) {
              cJSON_DeleteItemFromObjectCaseSensitive(loc, item->string);
              cJSON_AddItemToObject(loc, item->string, cJSON_Duplicate(item, 1));
              applied++;
            }
            store_set_node("showPrefs", loc);
            ts_put("__showPrefs", rTs, rDev);
          }
          cJSON_Delete(rj);
        }
      }
    }
  }
  snapshot_local();
  if (applied) {
    if (strcmp(prevLang, store_kept("uiLang", "auto")) != 0)
      { i18n_init(plat_asset_dir(), store_kept("uiLang", "auto")); text_set_rtl(i18n_rtl()); }
    if (strcmp(prevAcc, store_kept("accent", "logo")) != 0)
      accent_apply();
    board_invalidate();
    setsync_on_applied();
    store_flush();
  }
  return applied;
}

static cJSON *build_local_keys_obj(int stampNow) {
  cJSON *keys = cJSON_CreateObject();
  long long now = (long long)time(NULL);
  if (now < 1000000000LL) now = 1765000000LL;
  for (int i = 0; i < NSYNC_KEYS; i++) {
    const char *k = SYNC_KEYS[i];
    const char *v = store_kept(k, NULL);
    if (!v) continue;
    long long t = 0; const char *d = "";
    ts_get(k, &t, &d);
    if (stampNow) { t = now; d = G.dev; ts_put(k, t, d); }
    else if (t <= 0) { t = 1; d = G.dev; }
    cJSON *a = cJSON_CreateArray();
    cJSON_AddItemToArray(a, cJSON_CreateString(v));
    cJSON_AddItemToArray(a, cJSON_CreateNumber((double)t));
    cJSON_AddItemToArray(a, cJSON_CreateString(d && *d ? d : G.dev));
    cJSON_AddItemToObject(keys, k, a);
  }
  /* Include per-show smart memory (__showPrefs, up to 24 shows / 6 KB) */
  {
    cJSON *sp = store_node("showPrefs");
    if (cJSON_IsObject(sp) && cJSON_GetArraySize(sp) > 0) {
      cJSON *trim = cJSON_CreateObject();
      int total = cJSON_GetArraySize(sp), skip = total > 24 ? total - 24 : 0, idx = 0;
      const cJSON *it;
      cJSON_ArrayForEach(it, sp) {
        if (idx++ < skip) continue;
        if (it->string && cJSON_IsObject(it)) cJSON_AddItemToObject(trim, it->string, cJSON_Duplicate(it, 1));
      }
      char *s = cJSON_PrintUnformatted(trim);
      cJSON_Delete(trim);
      if (s && strlen(s) < 6144) {
        long long t = 0; const char *d = ""; ts_get("__showPrefs", &t, &d);
        if (stampNow || t <= 0) { t = now; d = G.dev; ts_put("__showPrefs", t, d); }
        cJSON *a = cJSON_CreateArray();
        cJSON_AddItemToArray(a, cJSON_CreateString(s));
        cJSON_AddItemToArray(a, cJSON_CreateNumber((double)t));
        cJSON_AddItemToArray(a, cJSON_CreateString(d && *d ? d : G.dev));
        cJSON_AddItemToObject(keys, "__showPrefs", a);
      }
      free(s);
    }
  }
  return keys;
}

/* ---- Local encrypted/JSON restore points (last 3 snapshots) ---- */
int setsync_snapshot_count(void) {
  cJSON *arr = store_root_node("syncBackups");
  return cJSON_IsArray(arr) ? cJSON_GetArraySize(arr) : 0;
}
void setsync_snapshot_label(int idx, char *out, size_t cap) {
  if (!out || !cap) return; out[0] = 0;
  cJSON *arr = store_root_node("syncBackups");
  if (!cJSON_IsArray(arr) || idx < 0 || idx >= cJSON_GetArraySize(arr)) return;
  const cJSON *e = cJSON_GetArrayItem(arr, idx);
  time_t at = (time_t)js_num(e, "at", 0);
  int rev = (int)js_num(e, "rev", 0);
  struct tm lt; memset(&lt, 0, sizeof lt);
  if (at > 0) { struct tm *p = localtime(&at); if (p) lt = *p; }
  snprintf(out, cap, "%02d-%02d %02d:%02d (rev %d)", lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min, rev);
}
int setsync_save_snapshot(void) {
  cJSON *keys = cJSON_CreateObject();
  int cnt = 0;
  for (int i = 0; i < NSYNC_KEYS; i++) {
    const char *v = store_kept(SYNC_KEYS[i], NULL);
    if (v) { cJSON_AddStringToObject(keys, SYNC_KEYS[i], v); cnt++; }
  }
  if (!cnt) { cJSON_Delete(keys); return 0; }
  cJSON *entry = cJSON_CreateObject();
  cJSON_AddNumberToObject(entry, "at", (double)time(NULL));
  cJSON_AddNumberToObject(entry, "rev", (double)G.rev);
  cJSON_AddItemToObject(entry, "keys", keys);
  cJSON *arr = store_root_node("syncBackups");
  cJSON *next = cJSON_CreateArray();
  cJSON_AddItemToArray(next, entry);
  if (cJSON_IsArray(arr)) {
    int n = cJSON_GetArraySize(arr);
    for (int i = 0; i < n && i < 2; i++) cJSON_AddItemToArray(next, cJSON_Duplicate(cJSON_GetArrayItem(arr, i), 1));
  }
  store_root_set_node("syncBackups", next);
  return 1;
}
int setsync_restore_snapshot(int idx) {
  cJSON *arr = store_root_node("syncBackups");
  if (!cJSON_IsArray(arr) || idx < 0 || idx >= cJSON_GetArraySize(arr)) return 0;
  const cJSON *e = cJSON_GetArrayItem(arr, idx);
  const cJSON *keys = js_obj(e, "keys");
  if (!cJSON_IsObject(keys)) return 0;
  int applied = 0;
  long long now = (long long)time(NULL);
  if (now < 1000000000LL) now = 1765000000LL;
  char prevLang[32]; snprintf(prevLang, sizeof prevLang, "%s", store_kept("uiLang", "auto"));
  char prevAcc[32]; snprintf(prevAcc, sizeof prevAcc, "%s", store_kept("accent", "logo"));
  for (int i = 0; i < NSYNC_KEYS; i++) {
    const char *k = SYNC_KEYS[i];
    const char *v = js_str(keys, k, NULL);
    if (!v) continue;
    const char *cur = store_kept(k, NULL);
    if (!cur || strcmp(cur, v) != 0) { store_set(k, v); ts_put_local(k, now); applied++; }
  }
  if (applied) {
    snapshot_local();
    if (strcmp(prevLang, store_kept("uiLang", "auto")) != 0) { i18n_init(plat_asset_dir(), store_kept("uiLang", "auto")); text_set_rtl(i18n_rtl()); }
    if (strcmp(prevAcc, store_kept("accent", "logo")) != 0) accent_apply();
    board_invalidate();
    setsync_on_applied();
    store_flush();
    if (setsync_configured()) { G.dirty = 1; G.dirtyAt = app_now(); }
    G.serial++;
  }
  return applied;
}

static void finish_toast(int op, int silent, int applied, int pushed) {
  if (silent) return;
  char msg[160], nb[16];
  if (op == OP_PULL) {
    snprintf(nb, sizeof nb, "%d", applied);
    snprintf(msg, sizeof msg, "%s", applied ? T1("Restored {n} settings from cloud", "n", nb) : T("Settings already up to date"));
  } else if (op == OP_PUSH) {
    snprintf(nb, sizeof nb, "%d", pushed);
    snprintf(msg, sizeof msg, "%s", T1("Uploaded {n} settings to cloud", "n", nb));
  } else {
    if (applied && pushed) snprintf(msg, sizeof msg, "%s", T("Two-way sync complete"));
    else if (applied) { snprintf(nb, sizeof nb, "%d", applied); snprintf(msg, sizeof msg, "%s", T1("Updated {n} settings from cloud", "n", nb)); }
    else if (pushed) { snprintf(nb, sizeof nb, "%d", pushed); snprintf(msg, sizeof msg, "%s", T1("Uploaded {n} settings to cloud", "n", nb)); }
    else snprintf(msg, sizeof msg, "%s", T("Settings already up to date"));
  }
  toast(msg, 2400, NULL);
}

static void finish_fail(int silent, const char *err) {
  G.busy = 0; G.op = OP_NONE; G.reqId = 0; G.silent = 0;
  v2_free_remote(); G.v2 = 0; G.stage = 0; G.verify = 0; G.writeTries = 0;
  snprintf(G.lastErr, sizeof G.lastErr, "%s", err ? err : T("Sync server error"));
  if (!silent) toast(G.lastErr, 2800, NULL);
  G.serial++;
}

static int sync_scan_local_changes(void);

static void finish_ok(int op, int silent, int rev, long long upd, int applied, int pushed) {
  G.busy = 0; G.op = OP_NONE; G.reqId = 0; G.silent = 0;
  v2_free_remote(); G.v2 = 0; G.stage = 0; G.verify = 0; G.writeTries = 0;
  G.lastErr[0] = 0;
  G.rev = rev > 0 ? rev : G.rev + 1;
  G.lastAt = upd > 0 ? upd : (long long)time(NULL);
  st_save_meta();
  store_flush();
  G.serial++;
  finish_toast(op, silent, applied, pushed);
}

/* ---- Google Drive (Apps Script) & Cloudflare Workers response handler ---- */
static void on_cloud_resp(int st, const unsigned char *b, size_t n, void *ud) {
  (void)n; (void)ud;
  if (st < 0 || !G.busy) return; /* (cancelled, or sync cleared meanwhile) */
  int op = G.op, silent = G.silent;
  cJSON *j = (st >= 200 && st < 500 && b && *b) ? net_json(b) : NULL;
  int code = (cJSON_IsObject(j) && cJSON_GetObjectItemCaseSensitive(j, "code")) ? (int)js_num(j, "code", st) : st;

  if (code == 404 && op == OP_PULL) { net_json_free(j); finish_fail(silent, T("No cloud backup found for this code")); return; }
  if (code == 401) { net_json_free(j); finish_fail(silent, T("Sync code rejected by server")); return; }
  if (st != 200 || !cJSON_IsObject(j) || !js_bool(j, "ok", 0)) {
    const char *err = j ? js_str(j, "error", "") : "";
    char msg[128];
    if (err && *err) snprintf(msg, sizeof msg, "%s", err);
    else snprintf(msg, sizeof msg, "%s", st ? T("Sync server error") : T("Can\xe2\x80\x99t reach sync server"));
    net_json_free(j); finish_fail(silent, msg); return;
  }

  int rev = (int)js_num(j, "rev", G.rev);
  long long upd = (long long)js_num(j, "updatedAt", (double)time(NULL));
  int pushed = (int)js_num(j, "pushed", 0);
  sync_scan_local_changes();
  int applied = (op == OP_PUSH) ? 0 : apply_remote_keys(js_obj(j, "keys"), op == OP_PULL);
  net_json_free(j);
  finish_ok(op, silent, rev, upd, applied, pushed);
}

/* ---- GitHub Secret Gist backend (zero deployment, client-side LWW merge) ---- */
static void gist_headers(char *out, size_t cap) {
  const char *tok = store_root_get("syncCode", "");
  snprintf(out, cap, "Authorization: Bearer %s\nAccept: application/vnd.github+json\nX-GitHub-Api-Version: 2022-11-28\nContent-Type: application/json", tok);
}

static void on_gist_written(int st, const unsigned char *b, size_t n, void *ud) {
  (void)n; (void)ud;
  if (st < 0 || !G.busy) return; /* (cancelled, or sync cleared meanwhile) */
  int op = G.op, silent = G.silent;
  cJSON *j = (st >= 200 && st < 500 && b && *b) ? net_json(b) : NULL;
  if (st == 401 || st == 403) { net_json_free(j); finish_fail(silent, T("GitHub token invalid or missing gist scope")); return; }
  if ((st != 200 && st != 201) || !cJSON_IsObject(j)) { net_json_free(j); finish_fail(silent, st ? T("Sync server error") : T("Can\xe2\x80\x99t reach sync server")); return; }
  const char *gid = js_str(j, "id", "");
  if (gid && *gid) store_root_set("syncGistId", gid);
  net_json_free(j);
  finish_ok(op, silent, G.gistNextRev, G.gistNextAt, G.gistApplied, G.gistPushed);
}

static void gist_write_vault(const char *gistId, int rev, long long upd, cJSON *keysObj) {
  cJSON *doc = cJSON_CreateObject();
  cJSON_AddNumberToObject(doc, "v", 1);
  cJSON_AddNumberToObject(doc, "rev", (double)rev);
  cJSON_AddNumberToObject(doc, "updatedAt", (double)upd);
  cJSON_AddItemToObject(doc, "keys", keysObj);
  char *content = cJSON_PrintUnformatted(doc);
  cJSON_Delete(doc);
  if (!content) { finish_fail(G.silent, T("Sync server error")); return; }

  cJSON *req = cJSON_CreateObject();
  cJSON_AddStringToObject(req, "description", "Stremio Origin Settings Sync Vault");
  if (!gistId || !*gistId) cJSON_AddBoolToObject(req, "public", 0);
  cJSON *files = cJSON_AddObjectToObject(req, "files");
  cJSON *fobj = cJSON_AddObjectToObject(files, GIST_FILE);
  cJSON_AddStringToObject(fobj, "content", content);
  free(content);
  char *body = cJSON_PrintUnformatted(req);
  cJSON_Delete(req);
  if (!body) { finish_fail(G.silent, T("Sync server error")); return; }

  char url[256], hdr[360];
  gist_headers(hdr, sizeof hdr);
  if (gistId && *gistId) {
    snprintf(url, sizeof url, "https://api.github.com/gists/%s", gistId);
    G.reqId = net_send("PATCH", url, hdr, body, strlen(body), 15000, on_gist_written, NULL);
  } else {
    snprintf(url, sizeof url, "https://api.github.com/gists");
    G.reqId = net_post_hdr_t(url, body, NULL, hdr, 15000, on_gist_written, NULL);
  }
  free(body);
}

/* ---- the gist's v2 document: the same sealed blob, a revision and its time (GitHub has no conditional PATCH: after
   a sync write the document is read again, and a newer one from another device is merged and written once more) ---- */
static void on_gist_get(int st, const unsigned char *b, size_t n, void *ud);
static void v2_gist_read(const cJSON *doc, const char *gid) {
  if (gid && *gid) store_root_set("syncGistId", gid);
  if (!doc) {
    if (G.op == OP_PULL) { finish_fail(G.silent, T("No cloud backup found for this code")); return; }
    v2_free_remote(); G.remoteKeys = cJSON_CreateObject(); G.remoteExists = 0; G.remoteV = 2; G.remoteRev = 0; G.remoteUpd = 0; v2_after_read(); return;
  }
  int pr = v2_parse_remote(doc);
  if (pr == -2) { finish_fail(G.silent, T("Wrong sync code, or the cloud copy was changed")); return; }
  if (pr < 0) { finish_fail(G.silent, T("Sync server error")); return; }
  v2_after_read();
}
static void v2_gist_verify(const cJSON *doc) {
  if (!doc) { finish_ok(G.op, G.silent, G.gistNextRev, G.gistNextAt, G.pendingApplied, G.pendingPushed); return; }
  const char *blob = js_str(doc, "blob", "");
  int same = G.blobHashSet && blob[0];
  if (same) { uint8_t h[32]; sbc_sha256(blob, strlen(blob), h); same = !memcmp(h, G.blobHash, 32); }
  int rev = (int)js_num(doc, "rev", 0);
  if (same && rev <= G.gistNextRev) { finish_ok(G.op, G.silent, G.gistNextRev, G.gistNextAt, G.pendingApplied, G.pendingPushed); return; }
  int pr = v2_parse_remote(doc); /* (another device wrote after us: its keys merged and saved again) */
  if (pr < 0 || ++G.writeTries > 2) { finish_ok(G.op, G.silent, G.gistNextRev, G.gistNextAt, G.pendingApplied, G.pendingPushed); return; }
  G.verify = 0; G.stage = 1; v2_after_read();
}
static void on_gist_v2_written(int st, const unsigned char *b, size_t n, void *ud) {
  (void)n; (void)ud; if (st < 0 || !G.busy) return;
  cJSON *j = (st >= 200 && st < 500 && b && *b) ? net_json(b) : NULL;
  if (st == 401 || st == 403) { net_json_free(j); finish_fail(G.silent, T("GitHub token invalid or missing gist scope")); return; }
  if ((st != 200 && st != 201) || !cJSON_IsObject(j)) { net_json_free(j); finish_fail(G.silent, st ? T("Sync server error") : T("Can\xe2\x80\x99t reach sync server")); return; }
  const char *gid = js_str(j, "id", ""); if (gid && *gid) store_root_set("syncGistId", gid);
  net_json_free(j);
  const char *id = store_root_get("syncGistId", "");
  if (G.op == OP_SYNC && !G.verify && G.writeTries < 2 && id && *id) { /* (confirm it stuck: another device may have written at the same moment) */
    G.verify = 1; G.stage = 3;
    char hdr[360], url[256]; gist_headers(hdr, sizeof hdr);
    snprintf(url, sizeof url, "https://api.github.com/gists/%s", id);
    G.reqId = net_get_hdr(url, hdr, on_gist_get, NULL);
    return;
  }
  finish_ok(G.op, G.silent, G.gistNextRev, G.gistNextAt, G.pendingApplied, G.pendingPushed);
}
static void gist_write_v2(const char *blob) {
  G.blobHashSet = 1; sbc_sha256(blob, strlen(blob), G.blobHash);
  long long now = (long long)time(NULL); if (now < 1000000000LL) now = 1765000000LL;
  G.gistNextRev = G.remoteRev + 1; G.gistNextAt = now;
  cJSON *doc = cJSON_CreateObject();
  cJSON_AddNumberToObject(doc, "v", 2); cJSON_AddNumberToObject(doc, "rev", (double)G.gistNextRev);
  cJSON_AddNumberToObject(doc, "updatedAt", (double)now); cJSON_AddStringToObject(doc, "blob", blob);
  char *content = cJSON_PrintUnformatted(doc); cJSON_Delete(doc);
  if (!content) { finish_fail(G.silent, T("Sync server error")); return; }
  const char *gistId = store_root_get("syncGistId", "");
  cJSON *req = cJSON_CreateObject(); cJSON_AddStringToObject(req, "description", "Stremio Origin Settings Sync Vault");
  if (!gistId || !*gistId) cJSON_AddBoolToObject(req, "public", 0);
  cJSON *files = cJSON_AddObjectToObject(req, "files"); cJSON *fobj = cJSON_AddObjectToObject(files, GIST_FILE);
  cJSON_AddStringToObject(fobj, "content", content); free(content);
  char *body = cJSON_PrintUnformatted(req); cJSON_Delete(req);
  if (!body) { finish_fail(G.silent, T("Sync server error")); return; }
  char url[256], hdr[360]; gist_headers(hdr, sizeof hdr);
  if (gistId && *gistId) { snprintf(url, sizeof url, "https://api.github.com/gists/%s", gistId); G.reqId = net_send("PATCH", url, hdr, body, strlen(body), 15000, on_gist_v2_written, NULL); }
  else { snprintf(url, sizeof url, "https://api.github.com/gists"); G.reqId = net_post_hdr_t(url, body, NULL, hdr, 15000, on_gist_v2_written, NULL); }
  free(body);
}
static void gist_merge_and_save(const char *gistId, const cJSON *remoteDoc) {
  int op = G.op, silent = G.silent;
  int remRev = remoteDoc ? (int)js_num(remoteDoc, "rev", 0) : 0;
  long long remUpd = remoteDoc ? (long long)js_num(remoteDoc, "updatedAt", 0) : 0;
  const cJSON *remKeys = remoteDoc ? js_obj(remoteDoc, "keys") : NULL;
  long long now = (long long)time(NULL);
  if (now < 1000000000LL) now = 1765000000LL;

  if (op == OP_PULL) {
    if (!remKeys) { finish_fail(silent, T("No cloud backup found for this code")); return; }
    int applied = apply_remote_keys(remKeys, 1);
    finish_ok(op, silent, remRev > 0 ? remRev : 1, remUpd > 0 ? remUpd : now, applied, 0);
    return;
  }

  if (op == OP_PUSH) {
    cJSON *loc = build_local_keys_obj(1);
    G.gistApplied = 0; G.gistPushed = cJSON_GetArraySize(loc);
    G.gistNextRev = remRev + 1; G.gistNextAt = now;
    gist_write_vault(gistId, G.gistNextRev, G.gistNextAt, loc);
    return;
  }

  /* Two-way LWW merge */
  sync_scan_local_changes();
  cJSON *loc = build_local_keys_obj(0);
  cJSON *merged = cJSON_IsObject(remKeys) ? cJSON_Duplicate(remKeys, 1) : cJSON_CreateObject();
  int pushed = 0, needWrite = !gistId || !*gistId || !remoteDoc;
  const cJSON *e;
  cJSON_ArrayForEach(e, loc) {
    if (!e->string || !cJSON_IsArray(e) || cJSON_GetArraySize(e) < 3) continue;
    const cJSON *v = cJSON_GetArrayItem(e, 0), *t = cJSON_GetArrayItem(e, 1), *d = cJSON_GetArrayItem(e, 2);
    long long lTs = (long long)t->valuedouble; const char *lDev = d->valuestring ? d->valuestring : "";
    const cJSON *cur = cJSON_GetObjectItemCaseSensitive(merged, e->string);
    int take = 0;
    if (!cur || !cJSON_IsArray(cur) || cJSON_GetArraySize(cur) < 3) take = 1;
    else {
      long long rTs = (long long)cJSON_GetArrayItem(cur, 1)->valuedouble;
      const char *rDev = cJSON_GetArrayItem(cur, 2)->valuestring;
      if (is_newer(lTs, lDev, rTs, rDev)) {
        const char *rv = cJSON_GetArrayItem(cur, 0)->valuestring;
        if (!rv || strcmp(rv, v->valuestring) != 0 || lTs != rTs) take = 1;
      }
    }
    if (take) {
      cJSON_DeleteItemFromObjectCaseSensitive(merged, e->string);
      cJSON_AddItemToObject(merged, e->string, cJSON_Duplicate(e, 1));
      pushed++; needWrite = 1;
    }
  }
  cJSON_Delete(loc);

  int applied = apply_remote_keys(merged, 0);
  if (!needWrite) {
    cJSON_Delete(merged);
    finish_ok(op, silent, remRev > 0 ? remRev : 1, remUpd > 0 ? remUpd : now, applied, 0);
    return;
  }
  G.gistApplied = applied; G.gistPushed = pushed;
  G.gistNextRev = remRev + 1; G.gistNextAt = now;
  gist_write_vault(gistId, G.gistNextRev, G.gistNextAt, merged);
}

static void on_gist_get(int st, const unsigned char *b, size_t n, void *ud);
static void on_gist_list(int st, const unsigned char *b, size_t n, void *ud) {
  (void)n; (void)ud;
  if (st < 0 || !G.busy) return; /* (cancelled, or sync cleared meanwhile) */
  int silent = G.silent;
  cJSON *j = (st >= 200 && st < 500 && b && *b) ? net_json(b) : NULL;
  if (st == 401 || st == 403) { net_json_free(j); finish_fail(silent, T("GitHub token invalid or missing gist scope")); return; }
  if (st != 200 || !cJSON_IsArray(j)) { net_json_free(j); finish_fail(silent, st ? T("Sync server error") : T("Can\xe2\x80\x99t reach sync server")); return; }
  char foundId[80] = "";
  const cJSON *g;
  cJSON_ArrayForEach(g, j) {
    const cJSON *files = js_obj(g, "files");
    if (files && cJSON_GetObjectItemCaseSensitive(files, GIST_FILE)) {
      snprintf(foundId, sizeof foundId, "%s", js_str(g, "id", ""));
      break;
    }
  }
  net_json_free(j);
  if (foundId[0]) {
    store_root_set("syncGistId", foundId);
    char url[256], hdr[360];
    snprintf(url, sizeof url, "https://api.github.com/gists/%s", foundId);
    gist_headers(hdr, sizeof hdr);
    G.reqId = net_get_hdr(url, hdr, on_gist_get, NULL);
    return;
  }
  if (G.op == OP_PULL) { finish_fail(silent, T("No cloud backup found for this code")); return; }
  if (G.v2) v2_gist_read(NULL, ""); else gist_merge_and_save("", NULL);
}

static void on_gist_get(int st, const unsigned char *b, size_t n, void *ud) {
  (void)n; (void)ud;
  if (st < 0 || !G.busy) return; /* (cancelled, or sync cleared meanwhile) */
  int silent = G.silent;
  if (st == 404) {
    /* Cached gist ID was deleted remotely: rediscover via list */
    store_root_remove("syncGistId");
    G.stage = 1; G.verify = 0;
    char hdr[360]; gist_headers(hdr, sizeof hdr);
    G.reqId = net_get_hdr("https://api.github.com/gists?per_page=50", hdr, on_gist_list, NULL);
    return;
  }
  cJSON *j = (st >= 200 && st < 500 && b && *b) ? net_json(b) : NULL;
  if (st == 401 || st == 403) { net_json_free(j); finish_fail(silent, T("GitHub token invalid or missing gist scope")); return; }
  if (st != 200 || !cJSON_IsObject(j)) { net_json_free(j); finish_fail(silent, st ? T("Sync server error") : T("Can\xe2\x80\x99t reach sync server")); return; }
  const char *gid = js_str(j, "id", store_root_get("syncGistId", ""));
  const cJSON *f = js_obj(js_obj(j, "files"), GIST_FILE);
  const char *content = js_str(f, "content", "");
  cJSON *doc = (content && *content) ? cJSON_Parse(content) : NULL;
  char gidBuf[80]; snprintf(gidBuf, sizeof gidBuf, "%s", gid ? gid : "");
  net_json_free(j);
  if (G.v2) { if (G.stage == 3) v2_gist_verify(doc); else v2_gist_read(doc, gidBuf); }
  else gist_merge_and_save(gidBuf, doc);
  cJSON_Delete(doc);
}

/* ---- v2: one encrypted vault, merged here, written back with the revision it was read at (CAS) ---- */
static void v2_free_remote(void) { if (G.remoteKeys) { cJSON_Delete(G.remoteKeys); G.remoteKeys = NULL; } }
static void on_v2_resp(int st, const unsigned char *b, size_t n, void *ud);
static void start_v1(void);
static void start_v2(void);
static void v2_after_read(void);

static int v2_parse_remote(const cJSON *j) {
  v2_free_remote();
  G.remoteV = (int)js_num(j, "v", 1); G.remoteRev = (int)js_num(j, "rev", 0); G.remoteUpd = (long long)js_num(j, "updatedAt", 0);
  if (G.remoteV >= 2) {
    const char *blob = js_str(j, "blob", ""); if (!blob[0]) return -1;
    G.remoteKeys = open_keys(blob, G.key, v2_aad());
    if (!G.remoteKeys) return -2;
    G.remoteExists = 1; return 1;
  }
  const cJSON *keys = js_obj(j, "keys");
  G.remoteKeys = keys ? cJSON_Duplicate(keys, 1) : cJSON_CreateObject();
  G.remoteExists = keys != NULL;
  return 1;
}
static void v2_write(cJSON *keys); /* owns keys */
static void v2_after_read(void) {
  sync_scan_local_changes();
  if (!G.remoteKeys) { G.remoteKeys = cJSON_CreateObject(); G.remoteExists = 0; }
  if (G.op == OP_PULL) { int ap = apply_remote_keys(G.remoteKeys, 1); finish_ok(G.op, G.silent, G.remoteRev > 0 ? G.remoteRev : 1, G.remoteUpd, ap, 0); return; }
  if (G.op == OP_PUSH) { cJSON *loc = build_local_keys_obj(1); G.pendingApplied = 0; G.pendingPushed = cJSON_GetArraySize(loc); v2_write(loc); return; }
  /* sync: the newer value of every key wins, here; the server only keeps the sealed bytes */
  cJSON *loc = build_local_keys_obj(0);
  cJSON *merged = cJSON_Duplicate(G.remoteKeys, 1);
  int pushed = 0; const cJSON *e;
  cJSON_ArrayForEach(e, loc) {
    if (!e->string || !cJSON_IsArray(e) || cJSON_GetArraySize(e) < 3) continue;
    const cJSON *v = cJSON_GetArrayItem(e, 0), *t = cJSON_GetArrayItem(e, 1), *d = cJSON_GetArrayItem(e, 2);
    long long lTs = (long long)t->valuedouble; const char *lDev = d->valuestring ? d->valuestring : "";
    const cJSON *cur = cJSON_GetObjectItemCaseSensitive(merged, e->string);
    int take = 0;
    if (!cur || !cJSON_IsArray(cur) || cJSON_GetArraySize(cur) < 3) take = 1;
    else {
      long long rTs = (long long)cJSON_GetArrayItem(cur, 1)->valuedouble;
      const char *rDev = cJSON_GetArrayItem(cur, 2)->valuestring;
      if (is_newer(lTs, lDev, rTs, rDev)) { const char *rv = cJSON_GetArrayItem(cur, 0)->valuestring; if (!rv || strcmp(rv, v->valuestring) != 0 || lTs != rTs) take = 1; }
    }
    if (take) { cJSON_DeleteItemFromObjectCaseSensitive(merged, e->string); cJSON_AddItemToObject(merged, e->string, cJSON_Duplicate(e, 1)); pushed++; }
  }
  cJSON_Delete(loc);
  int applied = apply_remote_keys(merged, 0);
  G.pendingApplied = applied; G.pendingPushed = pushed;
  if (pushed || !G.remoteExists || G.remoteV < 2) v2_write(merged);
  else { cJSON_Delete(merged); finish_ok(G.op, G.silent, G.remoteRev > 0 ? G.remoteRev : 1, G.remoteUpd, applied, 0); }
}
static void gist_write_v2(const char *blob);
static void v2_write(cJSON *keys) {
  int bk = backend_kind(store_root_get("syncUrl", ""));
  char *blob = seal_keys(keys, G.key, v2_aad()); cJSON_Delete(keys);
  if (!blob) { finish_fail(G.silent, T("Sync server error")); return; }
  G.stage = 2;
  if (bk == BK_GIST) { gist_write_v2(blob); free(blob); return; }
  cJSON *root = cJSON_CreateObject();
  cJSON_AddNumberToObject(root, "v", 2); cJSON_AddNumberToObject(root, "expectedRev", G.remoteRev);
  cJSON_AddStringToObject(root, "device", G.dev); cJSON_AddStringToObject(root, "blob", blob);
  if (bk == BK_GDRIVE) { cJSON_AddStringToObject(root, "op", "push"); cJSON_AddStringToObject(root, "vaultId", G.vid); cJSON_AddStringToObject(root, "token", G.tok); }
  char *body = cJSON_PrintUnformatted(root); cJSON_Delete(root); free(blob);
  if (!body) { finish_fail(G.silent, T("Sync server error")); return; }
  const char *base = store_root_get("syncUrl", "");
  if (bk == BK_GDRIVE) G.reqId = net_post_hdr_t(base, body, "application/json", NULL, 25000, on_v2_resp, NULL);
  else {
    char url[384], hdr[200];
    snprintf(url, sizeof url, "%s/v1/vault/%s", base, G.vid);
    snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\nContent-Type: application/json", G.tok);
    G.reqId = net_send("PUT", url, hdr, body, strlen(body), 15000, on_v2_resp, NULL);
  }
  free(body);
}
static void v2_read_resp(const cJSON *j, int code) {
  if (code == 404) {
    if (G.op == OP_PULL) { finish_fail(G.silent, T("No cloud backup found for this code")); return; }
    v2_free_remote(); G.remoteKeys = cJSON_CreateObject(); G.remoteExists = 0; G.remoteV = 2; G.remoteRev = 0; G.remoteUpd = 0; v2_after_read(); return;
  }
  if (!j || !js_bool(j, "ok", 0)) { const char *err = j ? js_str(j, "error", "") : ""; finish_fail(G.silent, err && *err ? err : (code ? T("Sync server error") : T("Can\xe2\x80\x99t reach sync server"))); return; }
  int pr = v2_parse_remote(j);
  if (pr == -2) { finish_fail(G.silent, T("Wrong sync code, or the cloud copy was changed")); return; }
  if (pr < 0) { finish_fail(G.silent, T("Sync server error")); return; }
  v2_after_read();
}
static void v2_write_resp(const cJSON *j, int code) {
  if (code == 409) {
    if (!j || !cJSON_IsObject(j)) { finish_fail(G.silent, T("Sync server error")); return; }
    int pr = v2_parse_remote(j); /* (the server hands back what it has now) */
    if (pr < 0) { finish_fail(G.silent, pr == -2 ? T("Wrong sync code, or the cloud copy was changed") : T("Sync server error")); return; }
    if (++G.writeTries > 3) { finish_fail(G.silent, T("Sync conflict, try again")); return; }
    if (G.op == OP_PUSH) { cJSON *loc = build_local_keys_obj(1); G.pendingApplied = 0; G.pendingPushed = cJSON_GetArraySize(loc); v2_write(loc); } /* (overwrite: this device's values, at the revision the server has) */
    else v2_after_read();
    return;
  }
  if (!j || !js_bool(j, "ok", 0)) { const char *err = j ? js_str(j, "error", "") : ""; finish_fail(G.silent, err && *err ? err : (code ? T("Sync server error") : T("Can\xe2\x80\x99t reach sync server"))); return; }
  int rev = (int)js_num(j, "rev", G.remoteRev + 1); long long upd = (long long)js_num(j, "updatedAt", (double)time(NULL));
  finish_ok(G.op, G.silent, rev, upd, G.pendingApplied, G.pendingPushed);
}
static void on_v2_resp(int st, const unsigned char *b, size_t n, void *ud) {
  (void)n; (void)ud;
  if (st < 0 || !G.busy) return;
  cJSON *j = (st >= 200 && st < 500 && b && *b) ? net_json(b) : NULL;
  int code = (cJSON_IsObject(j) && cJSON_GetObjectItemCaseSensitive(j, "code")) ? (int)js_num(j, "code", st) : st;
  if (code == 401) { net_json_free(j); finish_fail(G.silent, T("Sync code rejected by server")); return; }
  if (G.stage == 1) v2_read_resp(j, code); else v2_write_resp(j, code);
  net_json_free(j);
}
static void start_v2(void) {
  const char *base = store_root_get("syncUrl", ""), *code = store_root_get("syncCode", "");
  int bk = backend_kind(base);
  G.v2 = 1; G.stage = 1; G.verify = 0; G.writeTries = 0; G.remoteV = 2; G.remoteRev = 0; G.remoteUpd = 0; G.remoteExists = 0; G.pendingApplied = G.pendingPushed = 0; G.blobHashSet = 0;
  v2_free_remote();
  derive_creds(code, G.vid, G.tok, G.key);
  if (bk == BK_GIST) {
    char hdr[360], url[256]; gist_headers(hdr, sizeof hdr);
    const char *gid = store_root_get("syncGistId", "");
    if (gid && *gid) { snprintf(url, sizeof url, "https://api.github.com/gists/%s", gid); G.reqId = net_get_hdr(url, hdr, on_gist_get, NULL); }
    else G.reqId = net_get_hdr("https://api.github.com/gists?per_page=50", hdr, on_gist_list, NULL);
    return;
  }
  if (bk == BK_GDRIVE) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "op", "pull"); cJSON_AddStringToObject(root, "vaultId", G.vid); cJSON_AddStringToObject(root, "token", G.tok);
    cJSON_AddNumberToObject(root, "v", 2);
    char *body = cJSON_PrintUnformatted(root); cJSON_Delete(root);
    if (!body) { finish_fail(G.silent, T("Sync server error")); return; }
    G.reqId = net_post_hdr_t(base, body, "application/json", NULL, 25000, on_v2_resp, NULL);
    free(body);
  } else {
    char url[384], hdr[200];
    snprintf(url, sizeof url, "%s/v1/vault/%s", base, G.vid); snprintf(hdr, sizeof hdr, "Authorization: Bearer %s", G.tok);
    G.reqId = net_get_hdr(url, hdr, on_v2_resp, NULL);
  }
}
static void start_v1(void) {
  const char *base = store_root_get("syncUrl", ""), *code = store_root_get("syncCode", "");
  int bk = backend_kind(base), op = G.op, silent = G.silent;
  char vid[33], tok[65]; derive_creds(code, vid, tok, NULL);
  if (bk == BK_GDRIVE) {
    /* Google Apps Script Web App: always clean POST (no CUSTOMREQUEST so 302 -> GET works in libcurl) */
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "op", op == OP_PULL ? "pull" : op == OP_PUSH ? "push" : "sync");
    cJSON_AddStringToObject(root, "vaultId", vid); cJSON_AddStringToObject(root, "token", tok);
    cJSON_AddNumberToObject(root, "v", 1); cJSON_AddStringToObject(root, "device", G.dev); cJSON_AddNumberToObject(root, "baseRev", (double)G.rev);
    if (op != OP_PULL) cJSON_AddItemToObject(root, "keys", build_local_keys_obj(op == OP_PUSH));
    char *body = cJSON_PrintUnformatted(root); cJSON_Delete(root);
    if (!body) { finish_fail(silent, T("Sync server error")); return; }
    G.reqId = net_post_hdr_t(base, body, "application/json", NULL, 25000, on_cloud_resp, NULL); free(body); return;
  }
  /* Cloudflare Workers + KV / custom REST backend */
  char url[384], hdr[200];
  if (op == OP_PULL) {
    snprintf(url, sizeof url, "%s/v1/vault/%s", base, vid); snprintf(hdr, sizeof hdr, "Authorization: Bearer %s", tok);
    G.reqId = net_get_hdr(url, hdr, on_cloud_resp, NULL);
  } else {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "v", 1); cJSON_AddStringToObject(root, "device", G.dev); cJSON_AddNumberToObject(root, "baseRev", (double)G.rev);
    cJSON_AddItemToObject(root, "keys", build_local_keys_obj(op == OP_PUSH));
    char *body = cJSON_PrintUnformatted(root); cJSON_Delete(root);
    if (!body) { finish_fail(silent, T("Sync server error")); return; }
    if (op == OP_SYNC) {
      snprintf(url, sizeof url, "%s/v1/vault/%s/sync", base, vid); snprintf(hdr, sizeof hdr, "Authorization: Bearer %s", tok);
      G.reqId = net_post_hdr_t(url, body, "application/json", hdr, 15000, on_cloud_resp, NULL);
    } else {
      snprintf(url, sizeof url, "%s/v1/vault/%s", base, vid); snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\nContent-Type: application/json", tok);
      G.reqId = net_send("PUT", url, hdr, body, strlen(body), 15000, on_cloud_resp, NULL);
    }
    free(body);
  }
}
static void on_probe(int st, const unsigned char *b, size_t n, void *ud) {
  (void)n; (void)ud; if (st < 0 || !G.busy) return;
  if (st == 0 || st >= 500) { finish_fail(G.silent, st ? T("Sync server error") : T("Can\xe2\x80\x99t reach sync server")); return; } /* (not a v1 server's answer: not cached, asked again) */
  cJSON *j = (st >= 200 && st < 500 && b && *b) ? net_json(b) : NULL; int v2 = 0;
  const cJSON *c; cJSON_ArrayForEach(c, js_arr(j, "caps")) if (cJSON_IsString(c) && !strcmp(c->valuestring, "v2")) v2 = 1;
  net_json_free(j);
  store_root_set("syncCaps", v2 ? "v2" : "v1"); store_flush(); G.legacy = !v2;
  if (v2) start_v2(); else start_v1();
}
static void probe_caps(void) {
  const char *base = store_root_get("syncUrl", ""); int bk = backend_kind(base);
  if (bk == BK_GDRIVE) {
    cJSON *root = cJSON_CreateObject(); cJSON_AddStringToObject(root, "op", "caps");
    char *body = cJSON_PrintUnformatted(root); cJSON_Delete(root);
    if (!body) { finish_fail(G.silent, T("Sync server error")); return; }
    G.reqId = net_post_hdr_t(base, body, "application/json", NULL, 15000, on_probe, NULL); free(body);
  } else {
    char url[384]; snprintf(url, sizeof url, "%s/v1/caps", base);
    G.reqId = net_get(url, on_probe, NULL);
  }
}
static void start_op(int op, int silent) {
  if (!G.inited) setsync_init(0);
  if (G.busy) return;
  if (!setsync_configured()) { if (!silent) toast(T("Set up cloud sync first"), 2400, NULL); return; }
  sync_scan_local_changes();
  G.busy = 1; G.op = op; G.silent = silent; G.dirty = 0; G.serial++;
  int bk = backend_kind(store_root_get("syncUrl", ""));
  if (bk == BK_GIST) { G.legacy = 0; start_v2(); return; }
  const char *caps = store_root_get("syncCaps", "");
  if (!strcmp(caps, "v2")) { G.legacy = 0; start_v2(); return; }
  if (!strcmp(caps, "v1")) { G.legacy = 1; start_v1(); return; }
  probe_caps();
}

void setsync_now(void) { store_root_remove("syncCaps"); start_op(OP_SYNC, 0); } /* (a manual sync asks the server again: it may have been updated) */
void setsync_push(void) { start_op(OP_PUSH, 0); }
void setsync_pull(void) { start_op(OP_PULL, 0); }

static int sync_scan_local_changes(void) {
  if (!G.inited || store_serial() == G.lastStoreSer) return 0;
  long long now = (long long)time(NULL);
  if (now < 1000000000LL) now = 1765000000LL;
  int changed = 0;
  for (int i = 0; i < NSYNC_KEYS; i++) {
    const char *k = SYNC_KEYS[i];
    const char *v = store_kept(k, NULL);
    int has = v != NULL;
    if (has != G.snapHas[i] || (has && strcmp(v, G.snap[i]) != 0)) {
      G.snapHas[i] = has;
      snprintf(G.snap[i], sizeof G.snap[i], "%s", v ? v : "");
      if (has) { ts_put_local(k, now); changed = 1; }
    }
  }
  G.lastStoreSer = store_serial();
  return changed;
}

void setsync_tick(void) {
  if (!G.inited) return;
  if (sync_scan_local_changes() && setsync_configured()) { G.dirty = 1; G.dirtyAt = app_now(); }

  if (!setsync_configured() || G.busy) return;
  if (strcmp(store_root_get("syncAuto", "true"), "true") != 0) return;

  double now = app_now();
  if (!G.bootDone && now - G.bootAt >= 2.5) {
    G.bootDone = 1;
    start_op(OP_SYNC, 1);
    return;
  }
  if (G.dirty && now - G.dirtyAt >= 5.0) {
    start_op(OP_SYNC, 1);
  }
}

void setsync_status(char *out, size_t cap) {
  if (!setsync_configured()) { snprintf(out, cap, "%s", T("Not configured")); return; }
  if (G.busy) { snprintf(out, cap, "%s", T("Syncing\xe2\x80\xa6")); return; }
  if (G.lastErr[0]) { snprintf(out, cap, "%s", G.lastErr); return; }
  const char *bk = setsync_backend_name();
  if (G.lastAt <= 0) { snprintf(out, cap, "%s  \xc2\xb7  %s", bk, T("Ready to sync")); return; }
  long long diff = (long long)time(NULL) - G.lastAt;
  if (diff < 0) diff = 0;
  char ago[32];
  if (diff < 60) snprintf(ago, sizeof ago, "%s", T("just now"));
  else if (diff < 3600) { char n[12]; snprintf(n, sizeof n, "%lld", diff / 60); snprintf(ago, sizeof ago, "%s", T1("{n}m ago", "n", n)); }
  else if (diff < 86400) { char n[12]; snprintf(n, sizeof n, "%lld", diff / 3600); snprintf(ago, sizeof ago, "%s", T1("{n}h ago", "n", n)); }
  else { char n[12]; snprintf(n, sizeof n, "%lld", diff / 86400); snprintf(ago, sizeof ago, "%s", T1("{n}d ago", "n", n)); }
  snprintf(out, cap, "%s  \xc2\xb7  rev %d  \xc2\xb7  %s%s", bk, G.rev, ago, G.legacy ? "  \xc2\xb7  " : ""); if (G.legacy) { size_t l = strlen(out); snprintf(out + l, cap > l ? cap - l : 0, "%s", T("not encrypted (update server)")); }
}

/* ---- TV <-> Phone 1-Click Handoff ("Continue on this device") ---- */
static void sanitize_pipe(const char *in, char *out, size_t cap) {
  size_t o = 0; if (!in) in = "";
  for (; *in && o + 1 < cap; in++) out[o++] = (*in == '|' || *in == '\n' || *in == '\r') ? ' ' : *in;
  out[o] = 0;
}
void setsync_handoff_send(const char *type, const char *id, const char *vid, const char *title, double pos, double dur, int pushNow) {
  if (!type || !*type || !id || !*id || !strcmp(type, "other") || !strcmp(type, "tv") || !strcmp(type, "channel")) return;
  if (!G.inited) setsync_init(0);
  long long now = (long long)time(NULL); if (now < 1000000000LL) now = 1765000000LL;
  char st[16], si[64], sv[128], sn[140], val[480];
  sanitize_pipe(type, st, sizeof st); sanitize_pipe(id, si, sizeof si);
  sanitize_pipe(vid && *vid ? vid : id, sv, sizeof sv); sanitize_pipe(title, sn, sizeof sn);
  snprintf(val, sizeof val, "%s|%lld|%s|%s|%s|%.0f|%.0f|%s", G.dev, now, st, si, sv, pos > 0 ? pos : 0, dur > 0 ? dur : 0, sn);
  store_set("handoffState", val);
  ts_put_local("handoffState", now);
  for (int i = 0; i < NSYNC_KEYS; i++) if (!strcmp(SYNC_KEYS[i], "handoffState")) { G.snapHas[i] = 1; snprintf(G.snap[i], sizeof G.snap[i], "%s", val); break; }
  G.lastStoreSer = store_serial();
  G.serial++;
  if (setsync_configured()) {
    if (pushNow && !G.busy) start_op(OP_SYNC, 0);
    else { G.dirty = 1; G.dirtyAt = app_now() - 3.5; } /* quick background sync within ~1.5s */
  }
}
int setsync_handoff_get(SyncHandoff *out) {
  if (out) memset(out, 0, sizeof *out);
  if (!G.inited) setsync_init(0);
  const char *raw = store_get("handoffState", "");
  if (!raw || !*raw) return 0;
  char buf[512]; snprintf(buf, sizeof buf, "%s", raw);
  char *f[8] = { 0 }; int nf = 0; char *p = buf;
  while (nf < 8) {
    f[nf++] = p;
    if (nf == 8) break;
    char *bar = strchr(p, '|'); if (!bar) break;
    *bar = 0; p = bar + 1;
  }
  if (nf < 8 || !f[0][0] || !f[2][0] || !f[3][0]) return 0;
  if (!strcmp(f[0], G.dev)) return 0; /* same device — not a cross-device handoff */
  long long at = atoll(f[1]);
  long long now = (long long)time(NULL);
  if (now > 1000000000LL && at > 0 && (now - at > 21600 || at - now > 3600)) return 0; /* older than 6 hours */
  long long dis = atoll(store_root_get("handoffDismissAt", "0"));
  if (dis >= at && at > 0) return 0;
  if (out) {
    out->valid = 1;
    snprintf(out->dev, sizeof out->dev, "%s", f[0]);
    out->at = at;
    snprintf(out->type, sizeof out->type, "%s", f[2]);
    snprintf(out->id, sizeof out->id, "%s", f[3]);
    snprintf(out->vid, sizeof out->vid, "%s", f[4]);
    out->pos = atof(f[5]);
    out->dur = atof(f[6]);
    snprintf(out->title, sizeof out->title, "%s", f[7]);
    out->fromPhone = !strncmp(f[0], "ph-", 3);
  }
  return 1;
}
void setsync_handoff_dismiss(void) {
  SyncHandoff h;
  if (setsync_handoff_get(&h) && h.at > 0) {
    char b[32]; snprintf(b, sizeof b, "%lld", h.at);
    store_root_set("handoffDismissAt", b);
    G.serial++;
  }
}
