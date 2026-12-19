/* Small helpers over cJSON so screens read fields in one line. */
#ifndef SB_JSON_H
#define SB_JSON_H
#include "cJSON.h"
#include <stdlib.h>
#include <string.h>
static inline const char *js_str(const cJSON *o, const char *k, const char *def) {
  const cJSON *v = o ? cJSON_GetObjectItemCaseSensitive(o, k) : NULL; return cJSON_IsString(v) && v->valuestring ? v->valuestring : def; }
static inline double js_num(const cJSON *o, const char *k, double def) {
  const cJSON *v = o ? cJSON_GetObjectItemCaseSensitive(o, k) : NULL; return cJSON_IsNumber(v) ? v->valuedouble : def; }
static inline int js_bool(const cJSON *o, const char *k, int def) {
  const cJSON *v = o ? cJSON_GetObjectItemCaseSensitive(o, k) : NULL; return cJSON_IsBool(v) ? cJSON_IsTrue(v) : def; }
static inline const cJSON *js_obj(const cJSON *o, const char *k) {
  const cJSON *v = o ? cJSON_GetObjectItemCaseSensitive(o, k) : NULL; return cJSON_IsObject(v) ? v : NULL; }
static inline const cJSON *js_arr(const cJSON *o, const char *k) {
  const cJSON *v = o ? cJSON_GetObjectItemCaseSensitive(o, k) : NULL; return cJSON_IsArray(v) ? v : NULL; }
/* a number that may arrive as a string ("8.5") */
static inline double js_numstr(const cJSON *o, const char *k, double def) {
  const cJSON *v = o ? cJSON_GetObjectItemCaseSensitive(o, k) : NULL;
  if (cJSON_IsNumber(v)) return v->valuedouble; if (cJSON_IsString(v) && v->valuestring) { char *e; double d = strtod(v->valuestring, &e); return e != v->valuestring ? d : def; } return def; }
/* the HTML entities a feed leaves in names and words ("D&apos;Arcy" -> "D'Arcy"), decoded once as they are kept */
static inline void js_html_unescape(const char *s, char *out, size_t cap) {
  if (!out || !cap) return; if (!s) { out[0] = 0; return; }
  size_t o = 0;
  for (const char *p = s; *p && o + 1 < cap; ) {
    if (*p == '&') {
      const char *semi = strchr(p, ';');
      if (semi && semi > p + 1 && semi - p <= 9) {
        char e[10]; size_t n = (size_t)(semi - p - 1); memcpy(e, p + 1, n); e[n] = 0;
        const char *rep = NULL; char cbuf[8] = {0};
        if (e[0] == '#') {
          char *end = NULL; long cp = (e[1] == 'x' || e[1] == 'X') ? strtol(e + 2, &end, 16) : strtol(e + 1, &end, 10);
          if (end && !*end && cp > 0 && cp < 0x110000) {
            if (cp < 0x80) cbuf[0] = (char)cp;
            else if (cp < 0x800) { cbuf[0] = (char)(0xC0 | (cp >> 6)); cbuf[1] = (char)(0x80 | (cp & 0x3F)); }
            else if (cp < 0x10000) { cbuf[0] = (char)(0xE0 | (cp >> 12)); cbuf[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); cbuf[2] = (char)(0x80 | (cp & 0x3F)); }
            else { cbuf[0] = (char)(0xF0 | (cp >> 18)); cbuf[1] = (char)(0x80 | ((cp >> 12) & 0x3F)); cbuf[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); cbuf[3] = (char)(0x80 | (cp & 0x3F)); }
            rep = cbuf;
          }
        }
        else if (!strcmp(e, "amp")) rep = "&"; else if (!strcmp(e, "lt")) rep = "<"; else if (!strcmp(e, "gt")) rep = ">";
        else if (!strcmp(e, "quot")) rep = "\""; else if (!strcmp(e, "apos")) rep = "'"; else if (!strcmp(e, "nbsp")) rep = " ";
        else if (!strcmp(e, "rsquo") || !strcmp(e, "lsquo")) rep = "'"; else if (!strcmp(e, "ldquo") || !strcmp(e, "rdquo")) rep = "\"";
        else if (!strcmp(e, "ndash") || !strcmp(e, "mdash")) rep = "-"; else if (!strcmp(e, "hellip")) rep = "\xe2\x80\xa6";
        if (rep) { for (const char *r = rep; *r && o + 1 < cap; r++) out[o++] = *r; p = semi + 1; continue; }
      }
    }
    out[o++] = *p++;
  }
  out[o] = 0;
}
#endif
