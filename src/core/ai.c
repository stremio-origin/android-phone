/* Built-in AI companion (BYOK: Google Gemini, OpenAI-compatible, or local Ollama/LM Studio). */
#include "core/ai.h"
#include "core/net.h"
#ifndef SB_PHONE
#include "core/httpd.h"
#endif
#include "core/store.h"
#include "core/json.h"
#include "core/i18n.h"
#include "core/taste.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define AI_TIMEOUT_MS 32000
#define TXT_CACHE_N 32
#define PICK_CACHE_N 10

/* Single source of truth for verified public AI presets (shared by TV QR, TV Settings, Android Settings) */
static const AiPreset PRESETS[] = {
  { "g4h",   "Gemini 4 Hydrogen",              "gemini", "gemini-4-hydrogen",            "" },
  { "g4n",   "Gemini 4 Neon",                  "gemini", "gemini-4-neon",                "" },
  { "g31p",  "Gemini 3.1 Pro",                 "gemini", "gemini-3.1-pro-preview",       "" },
  { "g3f",   "Gemini 3 Flash",                 "gemini", "gemini-3-flash-preview",       "" },
  { "oai",   "OpenAI (GPT-4o mini)",           "openai", "gpt-4o-mini",                  "" },
  { "or",    "OpenRouter",                     "openai", "openai/gpt-4o-mini",           "https://openrouter.ai/api/v1/chat/completions" },
  { "groq",  "Groq (Llama 3.3 70B)",           "openai", "llama-3.3-70b-versatile",      "https://api.groq.com/openai/v1/chat/completions" },
  { "mis",   "Mistral Small",                  "openai", "mistral-small-latest",         "https://api.mistral.ai/v1/chat/completions" },
  { "ds",    "DeepSeek Chat",                  "openai", "deepseek-chat",                "https://api.deepseek.com/v1/chat/completions" },
  { "xai",   "xAI (Grok 4)",                   "openai", "grok-4",                       "https://api.x.ai/api/v1/chat/completions" },
  { "lms",   "LM Studio (local)",              "ollama", "local-model",                  "http://127.0.0.1:1234/v1/chat/completions" },
  { "oll",   "Ollama (local)",                 "ollama", "llama3.2",                     "http://127.0.0.1:11434/v1/chat/completions" },
};
#define NPRESETS ((int)(sizeof PRESETS / sizeof PRESETS[0]))

static const char *prov_clean(const char *p) {
  if (!p || !*p) return "gemini";
  if (!strcasecmp(p, "openai") || !strcasecmp(p, "openrouter") || !strcasecmp(p, "groq") || !strcasecmp(p, "compat"))
    return "openai";
  if (!strcasecmp(p, "ollama") || !strcasecmp(p, "local") || !strcasecmp(p, "lmstudio")) return "ollama";
  return "gemini";
}

const char *ai_provider(void) { return prov_clean(store_get("aiProvider", "gemini")); }

const char *ai_provider_label(void) {
  int pi = ai_preset_active();
  if (pi >= 0) return PRESETS[pi].label;
  const char *p = ai_provider();
  if (!strcmp(p, "openai")) return "OpenAI / Compatible";
  if (!strcmp(p, "ollama")) return "Ollama (Local)";
  return "Gemini";
}

const char *ai_model(void) {
  const char *m = store_get("aiModel", "");
  if (m && *m) return m;
  const char *p = ai_provider();
  if (!strcmp(p, "openai")) return "gpt-4o-mini";
  if (!strcmp(p, "ollama")) return "llama3.2";
  return "gemini-4-hydrogen";
}

const char *ai_default_url(const char *provider) {
  const char *p = prov_clean(provider);
  if (!strcmp(p, "openai")) return "https://api.openai.com/v1/chat/completions";
  if (!strcmp(p, "ollama")) return "http://127.0.0.1:11434/v1/chat/completions";
  return "https://generativelanguage.googleapis.com/v1beta/models";
}

const char *ai_url(void) {
  const char *u = store_get("aiUrl", "");
  if (u && *u) return u;
  return ai_default_url(ai_provider());
}

int ai_has_key(void) {
  const char *k = store_get("aiKey", "");
  return k && strlen(k) >= 6;
}

int ai_enabled(void) {
  const char *p = ai_provider();
  if (!strcmp(p, "ollama")) {
    const char *u = store_get("aiUrl", "");
    return u && (!strncasecmp(u, "http://", 7) || !strncasecmp(u, "https://", 8));
  }
  return ai_has_key();
}

static void trim_copy(const char *in, char *out, size_t cap) {
  out[0] = 0;
  if (!in) return;
  while (*in && isspace((unsigned char)*in)) in++;
  size_t n = strlen(in);
  while (n > 0 && isspace((unsigned char)in[n - 1])) n--;
  if (n >= cap) n = cap - 1;
  memcpy(out, in, n);
  out[n] = 0;
}

/* Normalize bare local host URLs (e.g. "http://192.168.1.10:11434" -> ".../v1/chat/completions") */
static void normalize_endpoint(const char *prov, const char *in, char *out, size_t cap) {
  trim_copy(in, out, cap);
  if (!out[0] || !strcmp(prov, "gemini")) return;
  const char *scheme = strstr(out, "://");
  if (!scheme) return;
  const char *path = strchr(scheme + 3, '/');
  if (!path || (path[0] == '/' && path[1] == 0)) {
    size_t l = strlen(out);
    while (l > 0 && out[l - 1] == '/') out[--l] = 0;
    snprintf(out + l, cap - l, "/v1/chat/completions");
  }
}

/* RAM caches */
typedef struct { char key[208]; char text[2048]; int used; } TxtEnt;
static TxtEnt txtCache[TXT_CACHE_N];
static int txtCursor;

typedef struct { char key[208]; AiPickList list; int used; } PickEnt;
static PickEnt pickCache[PICK_CACHE_N];
static int pickCursor;

static void cache_clear_all(void) {
  memset(txtCache, 0, sizeof txtCache);
  memset(pickCache, 0, sizeof pickCache);
}

static unsigned aiGen = 1;
unsigned ai_generation(void) { return aiGen; }

void ai_set_config(const char *provider, const char *key, const char *model, const char *url) {
  char p[32], k[320], m[128], u[320];
  trim_copy(provider, p, sizeof p);
  const char *pc = prov_clean(p);
  trim_copy(key, k, sizeof k);
  trim_copy(model, m, sizeof m);
  normalize_endpoint(pc, url, u, sizeof u);
  store_set("aiProvider", pc);
  if (key) store_set("aiKey", k);
  if (model) store_set("aiModel", m);
  if (url) store_set("aiUrl", u);
  aiGen++;
  cache_clear_all();
}

void ai_clear(void) {
  store_set("aiKey", "");
  store_set("aiUrl", "");
  store_set("aiModel", "");
  aiGen++;
  cache_clear_all();
}

int ai_preset_count(void) { return NPRESETS; }
const AiPreset *ai_preset_get(int idx) { return (idx >= 0 && idx < NPRESETS) ? &PRESETS[idx] : NULL; }

int ai_preset_active(void) {
  const char *p = ai_provider(), *m = ai_model(), *u = ai_url();
  for (int i = 0; i < NPRESETS; i++) {
    const char *pu = PRESETS[i].url[0] ? PRESETS[i].url : ai_default_url(PRESETS[i].prov);
    if (!strcmp(PRESETS[i].prov, p) && !strcmp(PRESETS[i].model, m) && !strcmp(pu, u)) return i;
  }
  return -1;
}

void ai_apply_preset(int idx) {
  if (idx < 0 || idx >= NPRESETS) return;
  const AiPreset *pr = &PRESETS[idx];
  const char *newUrl = pr->url[0] ? pr->url : ai_default_url(pr->prov);
  /* Preserve API key only when staying on the same provider & endpoint (e.g. Gemini Flash <-> Pro) */
  int same = !strcmp(ai_provider(), pr->prov) && !strcmp(ai_url(), newUrl);
  ai_set_config(pr->prov, same ? store_get("aiKey", "") : "", pr->model, pr->url);
}

void ai_init(void) {
  /* Restore Gemini 4 Hydrogen if v1.2.41 migrated it to gemini-2.5-flash */
  const char *m = store_get("aiModel", "");
  if (!strcmp(ai_provider(), "gemini") && m && !strcasecmp(m, "gemini-2.5-flash")) {
    store_set("aiModel", "gemini-4-hydrogen");
    aiGen++;
  }
}

void ai_poll(void) {
#ifndef SB_PHONE
  char p[32], k[320], m[128], u[320];
  if (httpd_take_ai_cfg(p, sizeof p, k, sizeof k, m, sizeof m, u, sizeof u)) {
    /* If user left key empty on phone page while staying on same provider & endpoint, keep existing key */
    const char *pc = prov_clean(p);
    char nu[320];
    normalize_endpoint(pc, u, nu, sizeof nu);
    const char *effUrl = nu[0] ? nu : ai_default_url(pc);
    int same = !strcmp(ai_provider(), pc) && !strcmp(ai_url(), effUrl);
    ai_set_config(pc, k[0] ? k : (same ? store_get("aiKey", "") : ""), m, nu);
  }
#endif
}

static const char *txt_cache_get(const char *k) {
  for (int i = 0; i < TXT_CACHE_N; i++)
    if (txtCache[i].used && !strcmp(txtCache[i].key, k)) return txtCache[i].text;
  return NULL;
}

static void txt_cache_put(const char *k, const char *txt) {
  if (!k || !*k || !txt || !*txt) return;
  int slot = -1;
  for (int i = 0; i < TXT_CACHE_N; i++)
    if (txtCache[i].used && !strcmp(txtCache[i].key, k)) { slot = i; break; }
  if (slot < 0) { slot = txtCursor % TXT_CACHE_N; txtCursor++; }
  snprintf(txtCache[slot].key, sizeof txtCache[slot].key, "%s", k);
  snprintf(txtCache[slot].text, sizeof txtCache[slot].text, "%s", txt);
  txtCache[slot].used = 1;
}

static const AiPickList *pick_cache_get(const char *k) {
  for (int i = 0; i < PICK_CACHE_N; i++)
    if (pickCache[i].used && !strcmp(pickCache[i].key, k)) return &pickCache[i].list;
  return NULL;
}

static void pick_cache_put(const char *k, const AiPickList *l) {
  if (!k || !*k || !l || l->n <= 0) return;
  int slot = -1;
  for (int i = 0; i < PICK_CACHE_N; i++)
    if (pickCache[i].used && !strcmp(pickCache[i].key, k)) { slot = i; break; }
  if (slot < 0) { slot = pickCursor % PICK_CACHE_N; pickCursor++; }
  snprintf(pickCache[slot].key, sizeof pickCache[slot].key, "%s", k);
  pickCache[slot].list = *l;
  pickCache[slot].used = 1;
}

/* Language helper so AI replies naturally in the active UI language */
static const char *lang_directive(void) {
  const char *lc = i18n_lang();
  if (!lc || !*lc) return "English";
  if (!strncmp(lc, "hu", 2)) return "Hungarian (Magyar)";
  if (!strncmp(lc, "de", 2)) return "German";
  if (!strncmp(lc, "fr", 2)) return "French";
  if (!strncmp(lc, "es", 2)) return "Spanish";
  if (!strncmp(lc, "it", 2)) return "Italian";
  if (!strncmp(lc, "pt", 2)) return "Portuguese";
  if (!strncmp(lc, "pl", 2)) return "Polish";
  if (!strncmp(lc, "nl", 2)) return "Dutch";
  if (!strncmp(lc, "ro", 2)) return "Romanian";
  if (!strncmp(lc, "tr", 2)) return "Turkish";
  if (!strncmp(lc, "ar", 2)) return "Arabic";
  if (!strncmp(lc, "ru", 2)) return "Russian";
  if (!strncmp(lc, "cs", 2)) return "Czech";
  if (!strncmp(lc, "sk", 2)) return "Slovak";
  return "English";
}

/* Strip <think>...</think> blocks, markdown headings/bold, and normalize bullets to '• ' */
static void clean_reply(const char *in, char *out, size_t cap) {
  if (!in || !cap) { if (cap) out[0] = 0; return; }
  while (*in && isspace((unsigned char)*in)) in++;
  size_t o = 0;
  int lineStart = 1;
  for (const char *p = in; *p && o + 4 < cap; ) {
    if (!strncasecmp(p, "<think>", 7)) {
      const char *end = strcasestr(p + 7, "</think>");
      if (end) { p = end + 8; while (*p && isspace((unsigned char)*p)) p++; lineStart = 1; continue; }
      break;
    }
    if (*p == '\r') { p++; continue; }
    if (lineStart) {
      while (*p == ' ' || *p == '\t') p++;
      if (*p == '#') {
        while (*p == '#') p++;
        while (*p == ' ') p++;
        lineStart = 0;
        continue;
      }
      if ((*p == '*' || *p == '-') && p[1] == ' ') {
        out[o++] = '\xe2'; out[o++] = '\x80'; out[o++] = '\xa2'; out[o++] = ' ';
        p += 2;
        lineStart = 0;
        continue;
      }
      lineStart = 0;
    }
    if (p[0] == '*' && p[1] == '*') { p += 2; continue; }
    if (p[0] == '_' && p[1] == '_') { p += 2; continue; }
    if (*p == '`') { p++; continue; }
    if (*p == '\n') {
      if (o >= 2 && out[o - 1] == '\n' && out[o - 2] == '\n') { p++; lineStart = 1; continue; }
      out[o++] = '\n';
      p++;
      lineStart = 1;
      continue;
    }
    out[o++] = *p++;
  }
  while (o > 0 && isspace((unsigned char)out[o - 1])) o--;
  out[o] = 0;
}

/* ---- Active request tracking for clean cancellation ---- */
static unsigned nextTok = 1;

typedef struct AiJob {
  struct AiJob *next;
  unsigned tok;
  unsigned netId;
  unsigned cfgGen;
  int cancelled;
  int isPick;
  char cacheKey[208];
  AiTextCb textCb;
  AiPickCb pickCb;
  void *ud;
  struct {
    char title[128], type[16], reason[180];
    int year;
    unsigned netId;
    int done;
    int found;
    Item item;
  } cand[AI_MAX_PICKS];
  int ncand;
  int resolved;
} AiJob;

static AiJob *jobs;

static void job_unlink(AiJob *j) {
  AiJob **pp = &jobs;
  while (*pp) {
    if (*pp == j) { *pp = j->next; return; }
    pp = &(*pp)->next;
  }
}

void ai_cancel(unsigned tok) {
  if (!tok) return;
  for (AiJob *j = jobs; j; j = j->next) {
    if (j->tok == tok) {
      j->cancelled = 1;
      if (j->netId) { net_cancel(j->netId); j->netId = 0; }
      for (int i = 0; i < j->ncand; i++) {
        if (j->cand[i].netId) { net_cancel(j->cand[i].netId); j->cand[i].netId = 0; }
      }
      return;
    }
  }
}

static const char *finish_msg(const char *r) {
  if (!r || !*r) return NULL;
  if (!strcasecmp(r, "SAFETY") || !strcasecmp(r, "RECITATION") || !strcasecmp(r, "PROHIBITED_CONTENT") ||
      !strcasecmp(r, "BLOCKLIST") || !strcasecmp(r, "SPII")) return T("The AI blocked this answer");
  if (!strcasecmp(r, "MAX_TOKENS")) return T("The AI ran out of room. Try again");
  if (!strcasecmp(r, "MALFORMED_FUNCTION_CALL") || !strcasecmp(r, "UNEXPECTED_TOOL_CALL")) return T("Invalid AI response");
  return NULL;
}

/* Extract assistant text from Gemini or OpenAI-compatible JSON answer, skipping internal thought parts */
static int extract_ai_text(const cJSON *j, char *out, size_t cap, char *err, size_t ecap) {
  out[0] = 0; err[0] = 0;
  if (!j) { snprintf(err, ecap, "%s", T("Invalid AI response")); return 0; }
  const cJSON *er = js_obj(j, "error");
  if (er) {
    const char *msg = js_str(er, "message", "");
    int st = (int)js_num(er, "code", 0);
    if (st == 429 || strcasestr(msg, "quota") || strcasestr(msg, "rate limit")) snprintf(err, ecap, "%s", T("AI rate limit reached. Try again soon"));
    else if (strcasestr(msg, "API key") || strcasestr(msg, "API_KEY_INVALID") || strcasestr(msg, "permission") || strcasestr(msg, "unauthorized")) snprintf(err, ecap, "%s", T("Invalid API key"));
    else if (strcasestr(msg, "not found") || strcasestr(msg, "not supported") || strcasestr(msg, "does not exist")) snprintf(err, ecap, "%s", T("AI model not available. Check the model name"));
    else snprintf(err, ecap, "%s", *msg ? msg : T("AI request failed"));
    return 0;
  }
  const cJSON *pf = js_obj(j, "promptFeedback");
  const char *block = js_str(pf, "blockReason", "");
  if (*block) { snprintf(err, ecap, "%s", T("The AI blocked this request")); return 0; }

  const char *finish = "";
  const cJSON *cands = js_arr(j, "candidates");
  if (cands && cJSON_GetArraySize(cands) > 0) {
    const cJSON *c0 = cJSON_GetArrayItem(cands, 0);
    finish = js_str(c0, "finishReason", "");
    const cJSON *parts = js_arr(js_obj(c0, "content"), "parts");
    const cJSON *pt;
    size_t o = 0;
    cJSON_ArrayForEach(pt, parts) {
      if (js_bool(pt, "thought", 0)) continue; /* never leak internal thinking monologue into UI/JSON */
      const char *t = js_str(pt, "text", "");
      if (*t && o + 2 < cap) {
        int w = snprintf(out + o, cap - o, "%s%s", o ? "\n" : "", t);
        if (w > 0) { o += (size_t)w; if (o >= cap) { o = cap - 1; break; } }
      }
    }
    if (out[0]) return 1;
  }

  const cJSON *choices = js_arr(j, "choices");
  if (choices && cJSON_GetArraySize(choices) > 0) {
    const cJSON *ch0 = cJSON_GetArrayItem(choices, 0);
    const char *t = js_str(js_obj(ch0, "message"), "content", "");
    if (*t) { snprintf(out, cap, "%s", t); return 1; }
    finish = js_str(ch0, "finish_reason", finish);
  }

  const char *om = js_str(js_obj(j, "message"), "content", "");
  if (*om) { snprintf(out, cap, "%s", om); return 1; }

  const char *fm = finish_msg(finish);
  snprintf(err, ecap, "%s", fm ? fm : T("Empty AI response"));
  return 0;
}

static void url_enc(const char *s, char *out, size_t cap) {
  static const char *H = "0123456789ABCDEF";
  size_t o = 0;
  for (; *s && o + 4 < cap; s++) {
    unsigned char c = (unsigned char)*s;
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out[o++] = (char)c;
    else { out[o++] = '%'; out[o++] = H[c >> 4]; out[o++] = H[c & 15]; }
  }
  out[o] = 0;
}

/* ---- Discovery title resolution via Cinemeta ---- */
typedef struct { AiJob *job; int idx; } CandCtx;

static void finish_picks(AiJob *j) {
  if (j->cancelled) { job_unlink(j); free(j); return; }
  if (j->cfgGen != aiGen) {
    AiPickList er; memset(&er, 0, sizeof er);
    snprintf(er.err, sizeof er.err, "%s", T("AI request cancelled"));
    if (j->pickCb) j->pickCb(0, &er, j->ud);
    job_unlink(j); free(j); return;
  }
  AiPickList res;
  memset(&res, 0, sizeof res);
  for (int i = 0; i < j->ncand && res.n < AI_MAX_PICKS; i++) {
    if (!j->cand[i].found || !j->cand[i].item.id[0]) continue;
    cJSON *lb = lib_get(j->cand[i].item.id);
    const cJSON *lst = js_obj(lb, "state");
    if (lb && lst && (js_bool(lst, "flaggedWatched", 0) || js_num(lst, "timesWatched", 0) > 0 || js_num(lst, "overallTimeWatched", 0) > 15 * 60000.0)) continue;
    if (taste_hidden(j->cand[i].item.id)) continue;
    int dup = 0;
    for (int k = 0; k < res.n; k++)
      if (!strcmp(res.picks[k].item.id, j->cand[i].item.id)) { dup = 1; break; }
    if (dup) continue;
    res.picks[res.n].item = j->cand[i].item;
    snprintf(res.picks[res.n].reason, sizeof res.picks[res.n].reason, "%s", j->cand[i].reason);
    res.n++;
  }
  if (res.n > 0) {
    pick_cache_put(j->cacheKey, &res);
    if (j->pickCb) j->pickCb(1, &res, j->ud);
  } else {
    snprintf(res.err, sizeof res.err, "%s", T("No matching titles found"));
    if (j->pickCb) j->pickCb(0, &res, j->ud);
  }
  job_unlink(j);
  free(j);
}

static void on_cand_meta(int status, const unsigned char *body, size_t len, void *ud) {
  (void)len;
  CandCtx *cx = ud;
  AiJob *j = cx->job;
  int idx = cx->idx;
  free(cx);
  j->cand[idx].netId = 0;
  j->cand[idx].done = 1;
  j->resolved++;

  if (!j->cancelled && status >= 200 && status < 300 && body) {
    cJSON *root = net_json(body);
    const cJSON *metas = js_arr(root, "metas");
    const cJSON *best = NULL;
    int bestScore = -999;
    const cJSON *m;
    cJSON_ArrayForEach(m, metas) {
      const char *id = js_str(m, "id", "");
      if (!*id || taste_hidden(id)) continue;
      int sc = 0;
      const char *nm = js_str(m, "name", "");
      if (!strcasecmp(nm, j->cand[idx].title)) sc += 20;
      else if (strcasestr(nm, j->cand[idx].title)) sc += 8;
      if (j->cand[idx].year > 1900) {
        int y = atoi(js_str(m, "releaseInfo", js_str(m, "year", "0")));
        if (y == j->cand[idx].year) sc += 15;
        else if (y && abs(y - j->cand[idx].year) <= 1) sc += 8;
      }
      if (!strncmp(id, "tt", 2)) sc += 5;
      if (sc > bestScore) { bestScore = sc; best = m; }
    }
    if (best) {
      sb_fill_item(&j->cand[idx].item, best, j->cand[idx].type);
      j->cand[idx].found = 1;
    }
    net_json_free(root);
  }

  if (j->resolved >= j->ncand) finish_picks(j);
}

static void parse_and_resolve_picks(AiJob *j, const char *raw) {
  char stripped[4096];
  /* Strip any <think> block before searching for JSON array */
  const char *src = raw;
  while (*src && isspace((unsigned char)*src)) src++;
  if (!strncasecmp(src, "<think>", 7)) {
    const char *end = strcasestr(src + 7, "</think>");
    if (end) src = end + 8;
  }
  snprintf(stripped, sizeof stripped, "%s", src);

  const char *s = strchr(stripped, '[');
  const char *e = strrchr(stripped, ']');
  cJSON *arr = NULL;
  if (s && e && e > s) {
    size_t n = (size_t)(e - s + 1);
    char *tmp = malloc(n + 1);
    if (tmp) {
      memcpy(tmp, s, n); tmp[n] = 0;
      arr = cJSON_Parse(tmp);
      free(tmp);
    }
  }
  if (!cJSON_IsArray(arr) || cJSON_GetArraySize(arr) == 0) {
    cJSON_Delete(arr);
    AiPickList er; memset(&er, 0, sizeof er);
    snprintf(er.err, sizeof er.err, "%s", T("AI returned an unexpected format. Try again"));
    if (j->pickCb) j->pickCb(0, &er, j->ud);
    job_unlink(j); free(j);
    return;
  }

  const cJSON *el;
  cJSON_ArrayForEach(el, arr) {
    if (j->ncand >= AI_MAX_PICKS) break;
    const char *t = js_str(el, "t", js_str(el, "title", ""));
    const char *k = js_str(el, "k", js_str(el, "type", "movie"));
    const char *r = js_str(el, "r", js_str(el, "reason", ""));
    int y = (int)js_num(el, "y", js_num(el, "year", 0));
    if (!*t) continue;
    int i = j->ncand++;
    snprintf(j->cand[i].title, sizeof j->cand[i].title, "%s", t);
    snprintf(j->cand[i].type, sizeof j->cand[i].type, "%s", !strcasecmp(k, "series") || !strcasecmp(k, "tv") ? "series" : "movie");
    clean_reply(r, j->cand[i].reason, sizeof j->cand[i].reason);
    j->cand[i].year = y;
  }
  cJSON_Delete(arr);

  if (j->ncand == 0) {
    AiPickList er; memset(&er, 0, sizeof er);
    snprintf(er.err, sizeof er.err, "%s", T("No matching titles found"));
    if (j->pickCb) j->pickCb(0, &er, j->ud);
    job_unlink(j); free(j);
    return;
  }

  for (int i = 0; i < j->ncand; i++) {
    char enc[260], url[512];
    url_enc(j->cand[i].title, enc, sizeof enc);
    snprintf(url, sizeof url, "%s/catalog/%s/top/search=%s.json", CINEMETA, j->cand[i].type, enc);
    CandCtx *cx = malloc(sizeof *cx);
    if (!cx) { j->cand[i].done = 1; j->resolved++; continue; }
    cx->job = j; cx->idx = i;
    j->cand[i].netId = net_get(url, on_cand_meta, cx);
    if (!j->cand[i].netId) { free(cx); j->cand[i].done = 1; j->resolved++; }
  }
  if (j->resolved >= j->ncand) finish_picks(j);
}

static void on_ai_http(int status, const unsigned char *body, size_t len, void *ud) {
  (void)len;
  AiJob *j = ud;
  j->netId = 0;
  if (j->cancelled) { job_unlink(j); free(j); return; }
  if (j->cfgGen != aiGen) {
    char gone[64]; snprintf(gone, sizeof gone, "%s", T("AI request cancelled"));
    if (j->isPick) { AiPickList er; memset(&er, 0, sizeof er); snprintf(er.err, sizeof er.err, "%s", gone); if (j->pickCb) j->pickCb(0, &er, j->ud); }
    else if (j->textCb) j->textCb(0, gone, j->ud);
    job_unlink(j); free(j); return;
  }

  char err[160] = "";
  char raw[4096] = "";
  cJSON *root = body ? net_json(body) : NULL;

  int ok = 0;
  if (status >= 200 && status < 300 && root) {
    ok = extract_ai_text(root, raw, sizeof raw, err, sizeof err);
  } else {
    if (root) {
      char dummy[16];
      extract_ai_text(root, dummy, sizeof dummy, err, sizeof err);
    }
    if (!err[0]) {
      if (status == 400) snprintf(err, sizeof err, "%s", T("AI request failed"));
      else if (status == 401 || status == 403) snprintf(err, sizeof err, "%s", T("Invalid API key"));
      else if (status == 404) snprintf(err, sizeof err, "%s", T("AI model not available. Check the model name"));
      else if (status == 429) snprintf(err, sizeof err, "%s", T("AI rate limit reached. Try again soon"));
      else if (status == 0) snprintf(err, sizeof err, "%s", T("Couldn\xe2\x80\x99t reach AI service"));
      else if (status >= 500) snprintf(err, sizeof err, "%s", T("The AI service is busy. Try again in a moment"));
      else snprintf(err, sizeof err, "%s", T("AI request failed"));
    }
  }
  net_json_free(root);

  if (!ok) {
    if (j->isPick) {
      AiPickList er; memset(&er, 0, sizeof er);
      snprintf(er.err, sizeof er.err, "%s", err);
      if (j->pickCb) j->pickCb(0, &er, j->ud);
    } else if (j->textCb) {
      j->textCb(0, err, j->ud);
    }
    job_unlink(j); free(j);
    return;
  }

  if (j->isPick) {
    parse_and_resolve_picks(j, raw);
    return;
  }

  char cleaned[2048];
  clean_reply(raw, cleaned, sizeof cleaned);
  if (j->cacheKey[0]) txt_cache_put(j->cacheKey, cleaned);
  if (j->textCb) j->textCb(1, cleaned, j->ud);
  job_unlink(j); free(j);
}

enum { AI_THINK_LOW = 0, AI_THINK_MED = 1 };

static unsigned ai_send(const char *sysPrompt, const char *userPrompt, int maxTokens, int effort, int jsonMode,
                        const char *cacheKey, int isPick, AiTextCb textCb, AiPickCb pickCb, void *ud) {
  if (!ai_enabled()) {
    if (isPick && pickCb) { AiPickList er; memset(&er, 0, sizeof er); snprintf(er.err, sizeof er.err, "%s", T("Add an AI key in Settings")); pickCb(0, &er, ud); }
    else if (textCb) textCb(0, T("Add an AI key in Settings"), ud);
    return 0;
  }

  const char *prov = ai_provider();
  const char *model = ai_model();
  const char *key = store_get("aiKey", "");
  char url[640], hdr[480] = "";
  char *payload = NULL;

  if (!strcmp(prov, "gemini")) {
    char base[320];
    snprintf(base, sizeof base, "%s", ai_url());
    size_t bl = strlen(base);
    while (bl > 0 && base[bl - 1] == '/') base[--bl] = 0;
    const char *mp = model;
    if (!strncmp(mp, "models/", 7)) mp += 7;
    snprintf(url, sizeof url, "%s/%s:generateContent", base, mp);
    if (key && *key) snprintf(hdr, sizeof hdr, "x-goog-api-key: %s", key);

    cJSON *root = cJSON_CreateObject();
    cJSON *sys = cJSON_CreateObject();
    cJSON *sparts = cJSON_AddArrayToObject(sys, "parts");
    cJSON *sp0 = cJSON_CreateObject(); cJSON_AddStringToObject(sp0, "text", sysPrompt); cJSON_AddItemToArray(sparts, sp0);
    cJSON_AddItemToObject(root, "systemInstruction", sys);

    cJSON *contents = cJSON_AddArrayToObject(root, "contents");
    cJSON *u0 = cJSON_CreateObject();
    cJSON_AddStringToObject(u0, "role", "user");
    cJSON *uparts = cJSON_AddArrayToObject(u0, "parts");
    cJSON *up0 = cJSON_CreateObject(); cJSON_AddStringToObject(up0, "text", userPrompt); cJSON_AddItemToArray(uparts, up0);
    cJSON_AddItemToArray(contents, u0);

    cJSON *gc = cJSON_AddObjectToObject(root, "generationConfig");
    cJSON_AddNumberToObject(gc, "maxOutputTokens", maxTokens);
    if (jsonMode) cJSON_AddStringToObject(gc, "responseMimeType", "application/json");

    /* Model-appropriate thinking configuration for Gemini 4, Gemini 3, and Gemini 2.5 */
    if (!strncmp(mp, "gemini-4", 8)) {
      cJSON *tc = cJSON_AddObjectToObject(gc, "thinkingConfig");
      cJSON_AddStringToObject(tc, "thinkingLevel", effort >= AI_THINK_MED ? "MEDIUM" : "LOW");
    } else if (!strncmp(mp, "gemini-3", 8)) {
      cJSON *tc = cJSON_AddObjectToObject(gc, "thinkingConfig");
      cJSON_AddStringToObject(tc, "thinkingLevel", effort >= AI_THINK_MED ? "LOW" : "MINIMAL");
    } else if (!strncmp(mp, "gemini-2.5-flash", 16)) {
      cJSON *tc = cJSON_AddObjectToObject(gc, "thinkingConfig");
      cJSON_AddNumberToObject(tc, "thinkingBudget", effort >= AI_THINK_MED ? 256 : 0);
    } else {
      cJSON_AddNumberToObject(gc, "temperature", jsonMode ? 0.65 : 0.45);
    }

    cJSON *ss = cJSON_AddArrayToObject(root, "safetySettings");
    static const char *const CATS[4] = {
      "HARM_CATEGORY_HARASSMENT", "HARM_CATEGORY_HATE_SPEECH",
      "HARM_CATEGORY_SEXUALLY_EXPLICIT", "HARM_CATEGORY_DANGEROUS_CONTENT"
    };
    for (int i = 0; i < 4; i++) {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "category", CATS[i]);
      cJSON_AddStringToObject(s, "threshold", "BLOCK_ONLY_HIGH");
      cJSON_AddItemToArray(ss, s);
    }

    payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
  } else {
    /* OpenAI-compatible & local Ollama / LM Studio (/v1/chat/completions) */
    normalize_endpoint(prov, ai_url(), url, sizeof url);
    if (key && *key) snprintf(hdr, sizeof hdr, "Authorization: Bearer %s", key);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "model", model);
    cJSON_AddNumberToObject(root, "temperature", jsonMode ? 0.65 : 0.45);
    cJSON_AddNumberToObject(root, "max_tokens", maxTokens);
    cJSON_AddBoolToObject(root, "stream", 0);
    cJSON *msgs = cJSON_AddArrayToObject(root, "messages");
    cJSON *m0 = cJSON_CreateObject(); cJSON_AddStringToObject(m0, "role", "system"); cJSON_AddStringToObject(m0, "content", sysPrompt); cJSON_AddItemToArray(msgs, m0);
    cJSON *m1 = cJSON_CreateObject(); cJSON_AddStringToObject(m1, "role", "user"); cJSON_AddStringToObject(m1, "content", userPrompt); cJSON_AddItemToArray(msgs, m1);

    payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
  }

  if (!payload) return 0;

  AiJob *j = calloc(1, sizeof *j);
  if (!j) { free(payload); return 0; }
  j->tok = nextTok++;
  if (!j->tok) j->tok = nextTok++;
  j->isPick = isPick;
  j->cfgGen = aiGen;
  j->textCb = textCb;
  j->pickCb = pickCb;
  j->ud = ud;
  if (cacheKey) snprintf(j->cacheKey, sizeof j->cacheKey, "%s", cacheKey);
  j->next = jobs;
  jobs = j;

  j->netId = net_post_hdr_t(url, payload, "application/json", hdr[0] ? hdr : NULL, AI_TIMEOUT_MS, on_ai_http, j);
  free(payload);
  if (!j->netId) {
    job_unlink(j);
    if (isPick && pickCb) { AiPickList er; memset(&er, 0, sizeof er); snprintf(er.err, sizeof er.err, "%s", T("AI request failed")); pickCb(0, &er, ud); }
    else if (textCb) textCb(0, T("AI request failed"), ud);
    free(j); return 0;
  }
  return j->tok;
}

/* ---- Connection test ---- */
unsigned ai_test(AiTextCb cb, void *ud) {
  char sys[160];
  snprintf(sys, sizeof sys, "Reply with exactly one short sentence confirming connection in %s.", lang_directive());
  return ai_send(sys, "Say OK.", 512, AI_THINK_LOW, 0, NULL, 0, cb, NULL, ud);
}

/* Helper: append metadata facts (year, genres, cast, synopsis) to ground AI and eliminate wrong-title hallucinations */
static void append_title_grounding(const char *type, const char *id, int sn, int ep, int includeCurEp, char *out, size_t cap) {
  out[0] = 0;
  if (!id || !*id) return;
  const cJSON *m = sb_meta_cached(type && *type ? type : "movie", id);
  if (!m) m = sb_meta_cached("series", id);
  if (!m) m = sb_meta_cached("movie", id);
  if (!m) return;

  const char *yr = js_str(m, "releaseInfo", js_str(m, "year", ""));
  if (*yr) { size_t l = strlen(out); snprintf(out + l, cap - l, "Year: %.12s. ", yr); }

  const cJSON *gs = js_arr(m, "genres"); if (!gs) gs = js_arr(m, "genre");
  if (gs && cJSON_GetArraySize(gs) > 0) {
    size_t l = strlen(out); snprintf(out + l, cap - l, "Genres: ");
    const cJSON *g; int ng = 0;
    cJSON_ArrayForEach(g, gs) if (cJSON_IsString(g) && ng < 4) {
      l = strlen(out); snprintf(out + l, cap - l, "%s%s", ng ? ", " : "", g->valuestring); ng++;
    }
    l = strlen(out); snprintf(out + l, cap - l, ". ");
  }

  const cJSON *cast = js_arr(m, "cast");
  if (cast && cJSON_GetArraySize(cast) > 0) {
    size_t l = strlen(out); snprintf(out + l, cap - l, "Cast: ");
    const cJSON *c; int nc = 0;
    cJSON_ArrayForEach(c, cast) if (cJSON_IsString(c) && nc < 8) {
      l = strlen(out); snprintf(out + l, cap - l, "%s%s", nc ? ", " : "", c->valuestring); nc++;
    }
    l = strlen(out); snprintf(out + l, cap - l, ".\n");
  }

  const char *desc = js_str(m, "description", js_str(m, "overview", ""));
  if (desc && *desc) { size_t l = strlen(out); snprintf(out + l, cap - l, "Synopsis: %.420s\n", desc); }

  if (includeCurEp && sn > 0 && ep > 0) {
    const cJSON *vids = js_arr(m, "videos"), *v;
    cJSON_ArrayForEach(v, vids) {
      if ((int)js_num(v, "season", 0) == sn && (int)js_num(v, "episode", 0) == ep) {
        const char *en = js_str(v, "name", js_str(v, "title", ""));
        const char *eo = js_str(v, "overview", "");
        if (*en || *eo) {
          size_t l = strlen(out);
          snprintf(out + l, cap - l, "Current episode S%dE%d%s%s: %.280s\n", sn, ep, *en ? " - " : "", en, eo);
        }
        break;
      }
    }
  }
}

/* ---- Feature 2: Spoiler-Free "Previously On..." Recap ---- */
unsigned ai_recap(const char *title, const char *id, int sn, int ep, AiTextCb cb, void *ud) {
  if (!title || !*title) return 0;
  int isSeries = sn > 0 && ep > 0;
  if (sn < 1) sn = 1;
  if (ep < 1) ep = 1;
  char ck[208];
  snprintf(ck, sizeof ck, "recap:%s:%d:%d:%s:%s", id && *id ? id : title, isSeries ? sn : 0, isSeries ? ep : 0, ai_model(), i18n_lang());
  const char *hit = txt_cache_get(ck);
  if (hit) { if (cb) cb(1, hit, ud); return 0; }

  char ctx[1600] = "";
  append_title_grounding(isSeries ? "series" : "movie", id, sn, ep, 0, ctx, sizeof ctx);

  if (isSeries && id && *id) {
    const cJSON *m = sb_meta_cached("series", id);
    const cJSON *vids = m ? js_arr(m, "videos") : NULL, *v;
    char prev[3][360]; int np = 0;
    cJSON_ArrayForEach(v, vids) {
      int vs = (int)js_num(v, "season", 0), ve = (int)js_num(v, "episode", 0);
      if (vs <= 0 || ve <= 0 || (vs > sn) || (vs == sn && ve >= ep)) continue;
      const char *o = js_str(v, "overview", "");
      if (!o || !*o) continue;
      if (np < 3) { snprintf(prev[np], sizeof prev[np], "S%dE%d: %.260s", vs, ve, o); np++; }
      else { memmove(prev[0], prev[1], sizeof prev[0]); memmove(prev[1], prev[2], sizeof prev[1]); snprintf(prev[2], sizeof prev[2], "S%dE%d: %.260s", vs, ve, o); }
    }
    if (np) {
      size_t l = strlen(ctx);
      snprintf(ctx + l, sizeof ctx - l, "Recent previous episodes:\n%s\n%s\n%s", prev[0], np > 1 ? prev[1] : "", np > 2 ? prev[2] : "");
    }
  }

  char sys[512], usr[2400];
  snprintf(sys, sizeof sys,
           "You are a spoiler-free TV guide inside a streaming app. Reply strictly in %s. "
           "Write 3 to 4 concise bullet points (plain text, no markdown headers or bold). "
           "CRITICAL RULE: Summarize ONLY events that happened STRICTLY BEFORE the requested episode. "
           "NEVER mention, hint at, or spoil anything from the requested episode or any later episode/season.",
           lang_directive());
  if (!isSeries) {
    snprintf(usr, sizeof usr,
             "I am about to watch the film \"%s\". "
             "Give me a brief 3-bullet spoiler-free premise and main characters introduction, with no plot twists or endings.\n%s",
             title, ctx);
  } else if (ep > 1) {
    snprintf(usr, sizeof usr,
             "I am about to watch \"%s\" Season %d Episode %d. "
             "Give me a brief spoiler-free 'Previously on...' recap of what happened up through Season %d Episode %d.\n%s",
             title, sn, ep, sn, ep - 1, ctx);
  } else if (sn > 1) {
    snprintf(usr, sizeof usr,
             "I am about to start \"%s\" Season %d Episode 1. "
             "Give me a brief spoiler-free 'Previously on...' recap of the key plot threads and ending of Season %d.\n%s",
             title, sn, sn - 1, ctx);
  } else {
    snprintf(usr, sizeof usr,
             "I am about to start \"%s\" Season 1 Episode 1. "
             "Give me a brief 3-bullet spoiler-free premise and main characters introduction with zero plot spoilers.\n%s",
             title, ctx);
  }
  return ai_send(sys, usr, 1536, AI_THINK_LOW, 0, ck, 0, cb, NULL, ud);
}

/* ---- Feature 4: X-Ray AI Companion ---- */
const char *ai_xray_label(int mode) {
  switch (mode) {
    case AI_XR_CHARS:  return T("Characters so far");
    case AI_XR_STORY:  return T("Catch me up");
    case AI_XR_TRIVIA: return T("Trivia & Easter eggs");
    case AI_XR_THEMES: return T("Themes & details");
    case AI_XR_RECAP:  return T("Previously on");
    default:           return T("AI Companion");
  }
}

unsigned ai_xray(const char *title, const char *type, const char *id, int sn, int ep, int posMin, int mode, AiTextCb cb, void *ud) {
  if (!title || !*title) return 0;
  if (mode < 0 || mode >= AI_XR_N) mode = 0;
  int isSeries = type && !strcmp(type, "series") && sn > 0 && ep > 0;
  if (mode == AI_XR_RECAP) return isSeries ? ai_recap(title, id, sn, ep, cb, ud) : ai_recap(title, id, 0, 0, cb, ud);
  int bucket = posMin / 15;
  char ck[208];
  snprintf(ck, sizeof ck, "xr:%d:%s:%d:%d:%d:%s:%s", mode, id && *id ? id : title, isSeries ? sn : 0, isSeries ? ep : 0,
           bucket, ai_model(), i18n_lang());
  const char *hit = txt_cache_get(ck);
  if (hit) { if (cb) cb(1, hit, ud); return 0; }

  char ground[1100] = "";
  append_title_grounding(type, id, sn, ep, 1, ground, sizeof ground);

  char sys[512], usr[2048], where[128] = "";
  if (isSeries) snprintf(where, sizeof where, "Season %d Episode %d (around minute %d)", sn, ep, posMin > 0 ? posMin : 1);
  else if (posMin > 2) snprintf(where, sizeof where, "(around minute %d)", posMin);
  else snprintf(where, sizeof where, "(near the beginning)");

  snprintf(sys, sizeof sys,
           "You are a concise, spoiler-safe X-Ray movie/TV companion inside a video player. Reply strictly in %s. "
           "Keep it tight (4 short bullet points, plain text, no markdown headers or bold) so it fits cleanly on screen. "
           "Use the supplied metadata (year, cast, synopsis) to ensure you discuss the exact right film/show. "
           "NEVER spoil twists, deaths, or endings beyond the viewer's current timestamp.",
           lang_directive());

  if (mode == AI_XR_CHARS) {
    snprintf(usr, sizeof usr, "Viewer is watching %s \"%s\" %s. List 4-5 key characters introduced so far and their roles/relationships without spoiling future twists.\n%s",
             isSeries ? "the series" : "the film", title, where, ground);
  } else if (mode == AI_XR_STORY) {
    snprintf(usr, sizeof usr, "Viewer paused %s \"%s\" %s and wants a quick spoiler-free catch-up of what is happening up to this point.\n%s",
             isSeries ? "the series" : "the film", title, where, ground);
  } else if (mode == AI_XR_TRIVIA) {
    snprintf(usr, sizeof usr, "Viewer paused %s \"%s\" %s. Share 3-4 fun, spoiler-free behind-the-scenes trivia facts, filming details, or subtle Easter eggs.\n%s",
             isSeries ? "the series" : "the film", title, where, ground);
  } else {
    snprintf(usr, sizeof usr, "Viewer paused %s \"%s\" %s. Highlight 3-4 notable themes, visual motifs, or soundtrack/cinematography details without spoiling the ending.\n%s",
             isSeries ? "the series" : "the film", title, where, ground);
  }
  return ai_send(sys, usr, 2048, mode == AI_XR_STORY || mode == AI_XR_THEMES ? AI_THINK_MED : AI_THINK_LOW, 0, ck, 0, cb, NULL, ud);
}

/* ---- Feature 3: Mood / Natural-Language Discovery ---- */
const char *ai_mood_label(int mood) {
  switch (mood) {
    case AI_MOOD_SHORT: return T("Short & intense");
    case AI_MOOD_MIND:  return T("Mind-bending");
    case AI_MOOD_COZY:  return T("Cozy & funny");
    case AI_MOOD_GEMS:  return T("Hidden gems");
    case AI_MOOD_TASTE: return T("Like my favorites");
    case AI_MOOD_DARK:  return T("Dark thriller");
    default:            return T("AI Picks");
  }
}

const char *ai_mood_prompt(int mood) {
  switch (mood) {
    case AI_MOOD_SHORT: return "Tight, gripping films under 105 minutes with great pacing and zero filler";
    case AI_MOOD_MIND:  return "Mind-bending sci-fi, mysteries, or psychological twists that stay with you";
    case AI_MOOD_COZY:  return "Warm, witty, feel-good comedies or light-hearted series for relaxing";
    case AI_MOOD_GEMS:  return "Critically acclaimed hidden gems and underrated movies or series most people miss";
    case AI_MOOD_TASTE: return "Tailored picks closely matching my favorite watched titles and taste profile";
    case AI_MOOD_DARK:  return "Atmospheric dark thrillers, neo-noir, or gritty prestige crime dramas";
    default:            return "Great movies and series to watch tonight";
  }
}

static void build_taste_context(char *out, size_t cap) {
  char likes[700] = "", avoid[700] = "";
  int nLike = 0, nAvoid = 0;

  const cJSON *tm = store_node("tasteMarks");
  const cJSON *lib = store_node("lib");

  if (cJSON_IsObject(tm)) {
    const cJSON *e;
    cJSON_ArrayForEach(e, tm) {
      if (!e->string || !cJSON_IsObject(e)) continue;
      int m = (int)js_num(e, "m", 0);
      const char *ty = js_str(e, "ty", "movie");
      const cJSON *li = lib_get(e->string);
      const char *nm = li ? js_str(li, "name", "") : "";
      if (!*nm) {
        const cJSON *cm = sb_meta_cached(ty, e->string);
        if (cm) nm = js_str(cm, "name", "");
      }
      if (!*nm) continue;
      if ((m == TASTE_LOVE || m == TASTE_LIKE) && nLike < 10) {
        size_t l = strlen(likes);
        snprintf(likes + l, sizeof likes - l, "%s%s", nLike ? ", " : "", nm);
        nLike++;
      } else if (m == TASTE_NO && nAvoid < 12) {
        size_t l = strlen(avoid);
        snprintf(avoid + l, sizeof avoid - l, "%s%s", nAvoid ? ", " : "", nm);
        nAvoid++;
      }
    }
  }

  if (cJSON_IsObject(lib)) {
    const cJSON *it;
    cJSON_ArrayForEach(it, lib) {
      if (!cJSON_IsObject(it) || js_bool(it, "removed", 0)) continue;
      const char *nm = js_str(it, "name", "");
      const char *id = js_str(it, "_id", it->string ? it->string : "");
      if (!*nm || sb_hidden_id(id)) continue;
      const cJSON *st = js_obj(it, "state");
      int watched = st && (js_bool(st, "flaggedWatched", 0) || js_num(st, "timesWatched", 0) > 0);
      if (watched && nAvoid < 16) {
        if (!strstr(avoid, nm)) {
          size_t l = strlen(avoid);
          snprintf(avoid + l, sizeof avoid - l, "%s%s", nAvoid ? ", " : "", nm);
          nAvoid++;
        }
      }
      if (nLike < 10 && !strstr(likes, nm) && taste_mark(id) != TASTE_NO) {
        size_t l = strlen(likes);
        snprintf(likes + l, sizeof likes - l, "%s%s", nLike ? ", " : "", nm);
        nLike++;
      }
    }
  }

  out[0] = 0;
  if (likes[0]) {
    size_t l = strlen(out);
    snprintf(out + l, cap - l, "User enjoys: %s. ", likes);
  }
  if (avoid[0]) {
    size_t l = strlen(out);
    snprintf(out + l, cap - l, "Do NOT recommend these (already watched or disliked): %s.", avoid);
  }
}

unsigned ai_discover(const char *prompt, AiPickCb cb, void *ud) {
  if (!prompt || !*prompt) return 0;
  char ck[208];
  snprintf(ck, sizeof ck, "disc:%.120s:%u:%s:%s", prompt, lib_version(), ai_model(), i18n_lang());
  const AiPickList *hit = pick_cache_get(ck);
  if (hit) { if (cb) cb(1, hit, ud); return 0; }

  char tasteBuf[1500];
  build_taste_context(tasteBuf, sizeof tasteBuf);

  char sys[640], usr[2048];
  snprintf(sys, sizeof sys,
           "You are a film & TV curator inside Stremio. Return ONLY a valid JSON array of 8 real, well-known or acclaimed recommendations, "
           "with NO markdown fences or extra text. Schema per item: "
           "{\"t\":\"Exact English Title\",\"y\":2020,\"k\":\"movie\" or \"series\",\"r\":\"One crisp sentence in %s explaining why it fits\"}. "
           "Always use the exact official English title in \"t\" so catalog search resolves it accurately, and write \"r\" in %s.",
           lang_directive(), lang_directive());
  snprintf(usr, sizeof usr, "Request: %s\n%s", prompt, tasteBuf[0] ? tasteBuf : "Suggest a great diverse mix.");

  return ai_send(sys, usr, 3072, AI_THINK_MED, 1, ck, 1, NULL, cb, ud);
}
