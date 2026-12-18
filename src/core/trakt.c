#include "core/trakt.h"
#include "core/store.h"
#ifndef SB_PHONE
#include "core/httpd.h"
#endif
#include "cJSON.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include "sbkeys.h" /* optional built-in Trakt credentials from private keys file */

#define TRAKT_API "https://api.trakt.tv"
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static char key[80], secret[80], builtin[80], builtinSecret[80], keyPath[1200];
static int inited;
static unsigned gen;
static char phoneKey[80], phoneSecret[80];
static unsigned phoneKeyGen, seenKeyGen; /* saved from TV phone page (server thread) */

static int key_ok(const char *k) {
  if (!k) return 0;
  size_t n = strlen(k);
  if (n < 32 || n > 72) return 0;
  for (const char *p = k; *p; p++)
    if (!isalnum((unsigned char)*p) && *p != '-' && *p != '_') return 0;
  return 1;
}

static void strip_ws(const char *in, char *out, size_t cap) {
  size_t o = 0;
  if (!in) { out[0] = 0; return; }
  for (; *in && o + 1 < cap; in++)
    if (!isspace((unsigned char)*in)) out[o++] = *in;
  out[o] = 0;
}

static void headers(const char *k, char *out, size_t cap) {
  snprintf(out, cap, "Content-Type: application/json\ntrakt-api-version: 2\ntrakt-api-key: %s", k);
}

static int write_file(const char *p, const char *data, size_t len) {
  static unsigned tmpSeq;
  unsigned seq = __atomic_add_fetch(&tmpSeq, 1, __ATOMIC_RELAXED);
  char tmp[1320]; snprintf(tmp, sizeof tmp, "%s.%u.tmp", p, seq);
  FILE *f = fopen(tmp, "wb"); if (!f) return 0;
  size_t w = fwrite(data, 1, len, f); fclose(f);
  if (w != len) { remove(tmp); return 0; }
  return rename(tmp, p) == 0;
}

#ifndef SB_PHONE
/* Phone page Save (server thread): payload is "<client_id>" or "<client_id>\n<client_secret>" */
static int key_from_phone(const char *raw) {
  if (!raw) return 0;
  char idRaw[128] = "", secRaw[128] = "";
  const char *nl = strchr(raw, '\n');
  if (nl) {
    size_t l = (size_t)(nl - raw); if (l >= sizeof idRaw) l = sizeof idRaw - 1;
    memcpy(idRaw, raw, l); idRaw[l] = 0;
    snprintf(secRaw, sizeof secRaw, "%s", nl + 1);
  } else {
    snprintf(idRaw, sizeof idRaw, "%s", raw);
  }
  char k[80], s[80];
  strip_ws(idRaw, k, sizeof k);
  strip_ws(secRaw, s, sizeof s);
  if (!key_ok(k)) return 0;
  if (s[0] && !key_ok(s)) return 0;

  char h[200]; headers(k, h, sizeof h);
  size_t len = 0; int st = 0;
  unsigned char *b = net_fetch_sync_hdr(TRAKT_API "/movies/trending?limit=1", h, &len, &st, 12000);
  free(b);
  if (st != 200) return 0;
  if (!write_file(keyPath, k, strlen(k))) return 0;
  pthread_mutex_lock(&mu);
  snprintf(phoneKey, sizeof phoneKey, "%s", k);
  snprintf(phoneSecret, sizeof phoneSecret, "%s", s);
  phoneKeyGen++;
  pthread_mutex_unlock(&mu);
  return 1;
}
#endif

static void drain(void) {
  if (!inited) trakt_init();
  pthread_mutex_lock(&mu);
  int kg = phoneKeyGen != seenKeyGen;
  if (kg) {
    seenKeyGen = phoneKeyGen;
    snprintf(key, sizeof key, "%s", phoneKey);
    snprintf(secret, sizeof secret, "%s", phoneSecret);
  }
  pthread_mutex_unlock(&mu);
  if (kg) {
    store_set("traktClientId", key);
    if (secret[0]) store_set("traktClientSecret", secret);
    gen++;
  }
  /* Also pick up credentials synced via Cloud Sync */
  const char *sk = store_get("traktClientId", "");
  const char *ss = store_get("traktClientSecret", "");
  if (sk && key_ok(sk) && strcmp(sk, key)) {
    snprintf(key, sizeof key, "%s", sk);
    write_file(keyPath, key, strlen(key));
    gen++;
  }
  if (ss && key_ok(ss) && strcmp(ss, secret)) {
    snprintf(secret, sizeof secret, "%s", ss);
    gen++;
  }
}

void trakt_init(void) {
  if (inited) return; inited = 1;
  snprintf(keyPath, sizeof keyPath, "%s/trakt.key", store_data_dir());
  /* Load from store first (Cloud Sync), fallback to legacy trakt.key file */
  const char *sk = store_get("traktClientId", "");
  const char *ss = store_get("traktClientSecret", "");
  if (sk && key_ok(sk)) snprintf(key, sizeof key, "%s", sk);
  if (ss && key_ok(ss)) snprintf(secret, sizeof secret, "%s", ss);
  if (!key[0]) {
    FILE *f = fopen(keyPath, "rb");
    if (f) {
      char t[200]; size_t n = fread(t, 1, sizeof t - 1, f); t[n] = 0; fclose(f);
      strip_ws(t, key, sizeof key);
      if (!key_ok(key)) key[0] = 0;
    }
  }
#ifndef SB_PHONE
  httpd_set_trakt_handler(key_from_phone);
#endif
  if (SBK_TRAKT_CLIENT_ID_LEN < sizeof builtin) {
    for (int i = 0; i < SBK_TRAKT_CLIENT_ID_LEN; i++)
      builtin[i] = (char)(SBK_TRAKT_CLIENT_ID[i] ^ SBK_TRAKT_CLIENT_ID_PAD[i % 32]);
    builtin[SBK_TRAKT_CLIENT_ID_LEN] = 0;
    if (!key_ok(builtin)) builtin[0] = 0;
  }
#ifdef SBK_TRAKT_CLIENT_SECRET_LEN
  if (SBK_TRAKT_CLIENT_SECRET_LEN < sizeof builtinSecret) {
    for (int i = 0; i < SBK_TRAKT_CLIENT_SECRET_LEN; i++)
      builtinSecret[i] = (char)(SBK_TRAKT_CLIENT_SECRET[i] ^ SBK_TRAKT_CLIENT_SECRET_PAD[i % 32]);
    builtinSecret[SBK_TRAKT_CLIENT_SECRET_LEN] = 0;
    if (!key_ok(builtinSecret)) builtinSecret[0] = 0;
  }
#endif
}

int trakt_builtin(void) { if (!inited) trakt_init(); return builtin[0] != 0; }
int trakt_has_key(void) { drain(); return key[0] || builtin[0]; }
int trakt_has_secret(void) { drain(); return (key[0] ? secret[0] : builtinSecret[0]) != 0; }

int trakt_set_credentials(const char *clientId, const char *clientSecret) {
  drain();
  char k[80], s[80];
  strip_ws(clientId, k, sizeof k);
  strip_ws(clientSecret, s, sizeof s);
  if (clientId && clientId[0]) {
    if (!key_ok(k)) return 0;
    snprintf(key, sizeof key, "%s", k);
    store_set("traktClientId", key);
    write_file(keyPath, key, strlen(key));
  }
  if (clientSecret) {
    if (s[0] && !key_ok(s)) return 0;
    snprintf(secret, sizeof secret, "%s", s);
    store_set("traktClientSecret", secret);
  }
  gen++;
  return 1;
}

void trakt_key_clear(void) {
  drain();
  remove(keyPath);
  key[0] = 0;
  secret[0] = 0;
  store_set("traktClientId", "");
  store_set("traktClientSecret", "");
  gen++;
}

unsigned trakt_generation(void) { drain(); return gen; }
const char *trakt_client_id(void) { drain(); return key[0] ? key : builtin; }
const char *trakt_client_secret(void) { drain(); return key[0] ? secret : builtinSecret; }

/* Trakt's "too many requests" (429): a minute with no calls */
static time_t pausedTo;
typedef struct { NetCb cb; void *ud; char path[96]; } Fwd;
static void on_answer(int st, const unsigned char *body, size_t len, void *ud) {
  Fwd f = *(Fwd *)ud; free(ud);
  if (st == 429) { pausedTo = time(NULL) + 60; fprintf(stderr, "[trakt] 429: no calls for a minute\n"); }
  else if (st != 200 && st != -1) fprintf(stderr, "[trakt] %s: %s %d\n", f.path, st ? "HTTP" : "no answer", st);
  f.cb(st, body, len, f.ud);
}

unsigned trakt_request(const char *path, NetCb cb, void *ud) {
  drain();
  const char *k = key[0] ? key : builtin;
  if (!k[0] || time(NULL) < pausedTo) return 0;
  char url[600], h[200]; snprintf(url, sizeof url, TRAKT_API "%s", path); headers(k, h, sizeof h);
  Fwd *f = malloc(sizeof *f); if (!f) return 0;
  f->cb = cb; f->ud = ud; snprintf(f->path, sizeof f->path, "%.*s", (int)strcspn(path, "?"), path);
  unsigned id = net_get_hdr(url, h, on_answer, f); if (!id) free(f); return id;
}
