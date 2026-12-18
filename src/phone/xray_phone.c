/* X-Ray 2.5 panel for Android Phone. Extracted from phone/player_phone.c. */
#include "phone/xray_phone.h"
#include "phone/phone.h"
#include "screens/player.h"
#include "core/ai.h"
#include "core/credits.h"
#include "core/i18n.h"
#include "core/parental.h"
#include "core/store.h"
#include "core/tmdb.h"
#include "ui/gfx.h"
#include "ui/icon.h"
#include "ui/img.h"
#include "ui/text.h"
#include "ui/widgets.h"
#include <SDL2/SDL.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static XrayPhoneHost H;

static int xrTab, xrPersonOn, xrPersonTid, xrConfirmWork = -1;
static char xrPName[96], xrPRole[96], xrPImg[300];
static char xrCNames[12][96], xrCRoles[12][96], xrCImgs[12][300];
static int xrCKinds[12], xrCTids[12], xrCN;
static double xrSTimes[32];
static char xrSNames[32][96];
static int xrSKinds[32], xrSN, xrSCur;
static unsigned xrJumpTok;
static ParGuide xrPg;
static unsigned xrPgSess = 1, xrReveal;
static struct { char text[2048]; int mode, on, busy, failed; unsigned tok, sess; } xrAi;
static char xrQuoteQ[64];
static double xrQTimes[24];
static char xrQLines[24][120];
static int xrQN;

static void on_xrai(int ok, const char *text, void *ud) {
  if ((unsigned)(uintptr_t)ud != xrAi.sess) return;
  xrAi.busy = 0; xrAi.on = 1; xrAi.failed = !ok; xrAi.tok = 0;
  snprintf(xrAi.text, sizeof xrAi.text, "%s", (!ok && (!text || !*text)) ? T("AI request failed") : (text ? text : ""));
}

static void xr_ai_ask(int mode) {
  if (!ai_enabled()) {
    xrAi.mode = mode; xrAi.busy = 0; xrAi.on = 1; xrAi.failed = 1;
    snprintf(xrAi.text, sizeof xrAi.text, "%s", T("Add an AI key in Settings"));
    return;
  }
  if (xrAi.on && !xrAi.failed && xrAi.mode == mode && xrAi.text[0]) return;
  if (xrAi.tok) { ai_cancel(xrAi.tok); xrAi.tok = 0; }
  xrAi.mode = mode; xrAi.on = 0; xrAi.busy = 1; xrAi.failed = 0; xrAi.text[0] = 0; xrAi.sess++;
  xrAi.tok = ai_xray(player_name(), player_title_type(), player_title_id(), player_season(), player_episode(), (int)(player_time() / 60), mode, on_xrai, (void *)(uintptr_t)xrAi.sess);
}

static void on_xrpg(const ParGuide *g, void *ud) {
  if ((unsigned)(uintptr_t)ud != xrPgSess) return;
  if (g) xrPg = *g;
}

static void xr_pg_ask(void) {
  const char *id = player_title_id();
  if (!id || strncmp(id, "tt", 2)) return;
  xrPgSess++; xrPg.n = 0; xrReveal = 0;
  parental_get(id, on_xrpg, (void *)(uintptr_t)xrPgSess);
}

static uint32_t pn_col(int lvl) {
  if (!strcmp(store_get("pgColors", "severity"), "accent")) return lvl > 0 ? ACC2 : WHITE_A(120);
  switch (lvl) {
    case PG_SEVERE: return RGB(0xf8, 0x71, 0x71);
    case PG_MODERATE: return RGB(0xfb, 0x92, 0x3c);
    case PG_MILD: return RGB(0xf5, 0xc5, 0x42);
    default: return RGB(0x6e, 0xe7, 0xb7);
  }
}

static void pn_meter(float x, float y, float w, int lvl, float score, uint32_t col) {
  const char *m = store_get("pgMeter", "segments");
  if (!strcmp(m, "dots")) { for (int d = 0; d < 4; d++) gfx_circle(x + 8 + d * 20, y + 5, 6, d < lvl ? col : WHITE_A(42)); return; }
  if (!strcmp(m, "bar")) { gfx_rrect(x, y, w, 10, 5, WHITE_A(38)); float f = score / 10.0f; if (f > 0.02f) gfx_rrect(x, y, w * f, 10, 5, col); return; }
  float seg = (w - 3 * 8) / 4.0f;
  for (int d = 0; d < 4; d++) gfx_rrect(x + d * (seg + 8), y, seg, 10, 5, d < lvl ? col : WHITE_A(38));
}

typedef struct { unsigned tok; char type[16], name[128], year[8], poster[240]; int tmdbId; } XrJumpReq;

static void on_xr_jump_imdb(const char *imdbId, void *ud) {
  XrJumpReq *r = ud;
  if (!r) return;
  if (r->tok == xrJumpTok && player_open()) {
    char idBuf[48];
    if (imdbId && imdbId[0]) snprintf(idBuf, sizeof idBuf, "%s", imdbId);
    else if (r->tmdbId > 0) snprintf(idBuf, sizeof idBuf, "tmdb:%d", r->tmdbId);
    else { toast(T("Title details unavailable"), 2200, NULL); free(r); return; }
    xrPersonOn = 0; xrConfirmWork = -1;
    if (H.close_panel) H.close_panel(1);
    player_open_title(r->type, idBuf, r->name, r->year, r->poster);
  }
  free(r);
}

static void a_xrtab(int i, int b) { (void)b; xrTab = i; xrPersonOn = 0; xrConfirmWork = -1; if (H.reset_scroll) H.reset_scroll(); if (i == 3 && !xrPg.n) xr_pg_ask(); pplat_haptic_k(HK_TICK, 0.5f); if (H.keep) H.keep(); }
static void a_xrreveal(int i, int b) { (void)b; if (i >= 0 && i < PG_CATS) xrReveal ^= 1u << i; pplat_haptic_k(HK_TICK, 0.5f); if (H.keep) H.keep(); }
static void a_xrai(int m, int b) { (void)b; if (m >= 0 && m < AI_XR_N) xr_ai_ask(m); pplat_haptic_k(HK_TICK, 0.5f); if (H.keep) H.keep(); }
static void a_xractor(int i, int b) {
  (void)b;
  if (i < 0 || i >= xrCN) return;
  xrPersonOn = 1; xrConfirmWork = -1; xrPersonTid = xrCTids[i];
  snprintf(xrPName, sizeof xrPName, "%s", xrCNames[i]);
  snprintf(xrPRole, sizeof xrPRole, "%s", xrCRoles[i]);
  snprintf(xrPImg, sizeof xrPImg, "%s", xrCImgs[i]);
  if (H.reset_scroll) H.reset_scroll();
  pplat_haptic_k(HK_PICK, 0.7f);
  if (H.keep) H.keep();
}
static void a_xrwork(int i, int b) { (void)b; xrConfirmWork = (xrConfirmWork == i) ? -1 : i; pplat_haptic_k(HK_TICK, 0.5f); if (H.keep) H.keep(); }
static void a_xrwork_go(int i, int b) {
  (void)b;
  const CreditPerson *cp = NULL;
  if (credits_person_info(xrPersonTid, &cp) != 1 || !cp || i < 0 || i >= cp->nworks) return;
  const PersonWork *wk = &cp->works[i];
  if (wk->tmdbId <= 0) { toast(T("Title details unavailable"), 2000, NULL); return; }
  XrJumpReq *r = calloc(1, sizeof *r);
  if (!r) return;
  r->tok = ++xrJumpTok;
  snprintf(r->type, sizeof r->type, "%s", wk->isSeries ? "series" : "movie");
  snprintf(r->name, sizeof r->name, "%s", wk->title);
  snprintf(r->year, sizeof r->year, "%s", wk->year);
  snprintf(r->poster, sizeof r->poster, "%s", wk->poster);
  r->tmdbId = wk->tmdbId;
  xrConfirmWork = -1;
  pplat_haptic_k(HK_PICK, 0.8f);
  toast(T1("Opening {title}\xe2\x80\xa6", "title", wk->title), 1800, NULL);
  credits_title_imdb(wk->tmdbId, wk->isSeries, on_xr_jump_imdb, r);
}
static void a_xrwork_cancel(int a, int b) { (void)a; (void)b; xrConfirmWork = -1; pplat_haptic_k(HK_TICK, 0.4f); if (H.keep) H.keep(); }
static void a_xrscene(int i, int b) {
  (void)b;
  if (i < 0 || i >= xrSN) return;
  double to = xrSTimes[i];
  player_seek_to(to);
  if (H.mark_seek) H.mark_seek();
  pplat_haptic_k(HK_PICK, 0.8f);
  char ft[24], msg[140];
  if (H.fmt_time) H.fmt_time(to, ft, sizeof ft); else ft[0] = 0;
  snprintf(msg, sizeof msg, "%s  \xc2\xb7  %s", xrSNames[i], ft);
  toast(msg, 1800, NULL);
  if (H.close_panel) H.close_panel(0);
}
static void a_xrqpaste(int a, int b) {
  (void)a; (void)b;
  pplat_haptic_k(HK_PICK, 0.7f);
  if (H.keep) H.keep();
  char *cb = SDL_GetClipboardText();
  if (!cb || !*cb) {
    if (cb) SDL_free(cb);
    xrQuoteQ[0] = 0; xrQN = 0;
    toast(T("Copy a word or quote to clipboard first"), 2200, NULL);
    return;
  }
  snprintf(xrQuoteQ, sizeof xrQuoteQ, "%s", cb);
  SDL_free(cb);
  int n = player_sub_search(xrQuoteQ, 24, xrQTimes, xrQLines);
  xrQN = n > 0 ? n : 0;
  if (!xrQN) toast(T("No matching subtitle lines"), 2000, NULL);
}
static void a_xrqjump(int i, int b) {
  (void)b;
  if (i < 0 || i >= xrQN) return;
  player_seek_to(xrQTimes[i]);
  if (H.mark_seek) H.mark_seek();
  pplat_haptic_k(HK_PICK, 0.8f);
  if (H.close_panel) H.close_panel(0);
}

static void xray_initials(const char *name, char *out, size_t cap) {
  out[0] = 0;
  if (!name || !*name) return;
  const char *p = name;
  while (*p == ' ') p++;
  size_t o = 0;
  if (*p && o + 1 < cap) out[o++] = (char)((*p >= 'a' && *p <= 'z') ? *p - 32 : *p);
  const char *sp = strrchr(p, ' ');
  if (sp && sp[1] && o + 1 < cap) out[o++] = (char)((sp[1] >= 'a' && sp[1] <= 'z') ? sp[1] - 32 : sp[1]);
  out[o] = 0;
}

static float xray_actor_draw(float x, float y, float w, float lt) {
  const CreditPerson *cp = NULL;
  int pst = credits_person_info(xrPersonTid, &cp);
  int bPx = ph_font_px(24), rPx = ph_font_px(24), dPx = ph_font_px(23);
  char subLn[220] = "";
  if (xrPRole[0]) snprintf(subLn, sizeof subLn, "%s", xrPRole);
  if (cp && cp->birth[0]) { size_t o = strlen(subLn); snprintf(subLn + o, sizeof subLn - o, "%s%.4s%s%s", o ? "  \xc2\xb7  " : "", cp->birth, cp->place[0] ? " \xc2\xb7 " : "", cp->place); }
  const char *bioTxt = (cp && cp->bio[0]) ? cp->bio : credits_wiki_bio(xrPName);
  int nBio = (bioTxt && bioTxt[0]) ? text_wrap_count(bioTxt, w - 52, 6, dPx, 500, 0) : 0;
  float bioLh = text_line_height(dPx) + 5;
  float cardH = 24 + 96 + (nBio ? 18 + nBio * bioLh : 42) + 24;
  if (y + cardH > lt - 20 && y < SB_H) {
    gfx_rrect(x, y, w, cardH, 24, WHITE_A(10)); gfx_rrect_v(x, y, w, cardH, 24, WHITE_A(10), WHITE_A(0)); gfx_ring(x, y, w, cardH, 24, 1.2f, WHITE_A(26));
    float d = 96, ax = x + 26, ay = y + 24;
    if (!xrPImg[0]) { for (int ci = 0; ci < xrCN; ci++) if (xrCImgs[ci][0] && !strcmp(xrCNames[ci], xrPName)) { snprintf(xrPImg, sizeof xrPImg, "%s", xrCImgs[ci]); break; } }
    GLuint tex = xrPImg[0] ? img_get_shaped(xrPImg, (int)d, (int)d, (int)(d / 2), 2) : 0;
    if (tex) ph_picture(tex, ax, ay, d, d, d / 2, WHITE_A(255));
    else { gfx_circle(ax + d / 2, ay + d / 2, d / 2, col_alpha(ACC, 0.28f)); char ini[4]; xray_initials(xrPName, ini, sizeof ini); text_draw(ini, ax + d / 2, ay + d / 2 - text_line_height(30) / 2.0f, 30, 800, ACC2, 0, 0, ALIGN_CENTER); }
    gfx_ring(ax, ay, d, d, d / 2, 1.8f, col_alpha(ACC2, 0.72f));
    float tx = ax + d + 20, tw = w - (tx - x) - 24;
    text_draw(xrPName, tx, ay + 14, ph_font_px(30), 800, WHITE_A(252), -0.2f, tw, ALIGN_START);
    if (subLn[0]) text_draw_wrapped(subLn, tx, ay + 18 + text_line_height(ph_font_px(30)), tw, 2, rPx, 600, ACC2, 0, ALIGN_START, text_line_height(rPx) + 2);
    float by = ay + d + 18;
    if (nBio) text_draw_wrapped(bioTxt, x + 26, by, w - 52, 6, dPx, 500, WHITE_A(212), 0, ALIGN_START, bioLh);
    else if (pst < 0) text_draw(T("Loading biography\xe2\x80\xa6"), x + 26, by, bPx, 500, WHITE_A(155), 0, w - 52, ALIGN_START);
    else text_draw(T("No biography available"), x + 26, by, bPx, 500, WHITE_A(145), 0, w - 52, ALIGN_START);
  }
  y += cardH + 22;
  if (y + 54 > lt - 20 && y < SB_H) {
    text_draw(T("Known for"), x + 10, y + 6, ph_font_px(24), 800, ACC2, 1.2f, w * 0.45f, ALIGN_START);
    text_draw(T("Tap a title to open its page"), x + w - 10, y + 8, ph_font_px(19), 600, WHITE_A(135), 0, w * 0.52f, ALIGN_END);
    gfx_rect(x + 8, y + 44, w - 16, 1, WHITE_A(22));
  }
  y += 58;
  if (pst < 0) { spinner(x + w / 2, y + 42, 18); return y + 96; }
  int nw = cp ? cp->nworks : 0;
  if (nw == 0) { text_draw(T("No filmography available"), x + 14, y + 12, ph_font_px(24), 500, WHITE_A(150), 0, w - 28, ALIGN_START); return y + 64; }
  int tPx = ph_font_px(26), sPx = ph_font_px(22);
  for (int i = 0; i < nw; i++) {
    const PersonWork *wk = &cp->works[i];
    int exp = (i == xrConfirmWork);
    float rh = exp ? 204 : 128;
    if (y + rh > lt - 20 && y < SB_H) {
      float pk = H.ppress ? H.ppress(x, y, w, 128) : 0;
      gfx_rrect(x, y, w, rh, 20, exp ? col_alpha(ACC, 0.22f) : WHITE_A(pk > 0 ? (int)(16 + 18 * pk) : 10));
      gfx_ring(x, y, w, rh, 20, exp ? 1.5f : 1, exp ? col_alpha(ACC2, 0.78f) : WHITE_A(22));
      float pw2 = 72, ph2 = 104, px2 = x + 14, py2 = y + 12;
      GLuint pt = wk->poster[0] ? img_get_shaped(wk->poster, (int)pw2, (int)ph2, 10, 1) : 0;
      if (pt) ph_picture(pt, px2, py2, pw2, ph2, 10, WHITE_A(255));
      else gfx_rrect(px2, py2, pw2, ph2, 10, WHITE_A(14));
      float tx = px2 + pw2 + 18, rw = wk->rating >= 1.0f ? 84 : 0, tw = w - (tx - x) - rw - 22;
      text_draw(wk->title, tx, y + 22, tPx, 700, WHITE_A(250), 0, tw, ALIGN_START);
      char meta[140] = ""; snprintf(meta, sizeof meta, "%s%s%s", wk->year, wk->year[0] && wk->role[0] ? "  \xc2\xb7  " : "", wk->role);
      if (meta[0]) text_draw(meta, tx, y + 26 + text_line_height(tPx) + 4, sPx, 500, WHITE_A(168), 0, tw, ALIGN_START);
      if (wk->rating >= 1.0f) {
        char rt[12]; snprintf(rt, sizeof rt, "%.1f", wk->rating);
        float bw2 = 70, bh2 = 36, bx2 = x + w - 18 - bw2, by2 = y + 64 - bh2 / 2;
        gfx_rrect(bx2, by2, bw2, bh2, bh2 / 2, RGBA(245, 197, 24, 34)); gfx_ring(bx2, by2, bw2, bh2, bh2 / 2, 1, RGBA(245, 197, 24, 125));
        icon_draw("star", bx2 + 10, by2 + bh2 / 2 - 8, 16, RGB(0xf5, 0xc5, 0x18));
        text_draw(rt, bx2 + 30, by2 + bh2 / 2 - text_line_height(20) / 2.0f, 20, 800, RGB(0xf8, 0xd5, 0x52), 0, 0, ALIGN_LEFT);
      }
      if (H.phit) H.phit(x, y, w, 128, a_xrwork, i, 0);
      if (exp) {
        float by3 = y + 134, bh3 = 56, pad3 = 16, gap3 = 12, okW = (w - 2 * pad3 - gap3) * 0.62f, cnW = (w - 2 * pad3 - gap3) - okW;
        gfx_rrect(x + pad3, by3, okW, bh3, bh3 / 2, ACC);
        gfx_ring(x + pad3, by3, okW, bh3, bh3 / 2, 1.2f, WHITE_A(80));
        text_draw(T("Open details"), x + pad3 + okW / 2, by3 + bh3 / 2 - text_line_height(ph_font_px(23)) / 2.0f, ph_font_px(23), 800, ACC_FG, 0, okW - 16, ALIGN_CENTER);
        if (H.phit) H.phit(x + pad3, by3, okW, bh3, a_xrwork_go, i, 0);
        gfx_rrect(x + pad3 + okW + gap3, by3, cnW, bh3, bh3 / 2, WHITE_A(16));
        gfx_ring(x + pad3 + okW + gap3, by3, cnW, bh3, bh3 / 2, 1.2f, WHITE_A(36));
        text_draw(T("Cancel"), x + pad3 + okW + gap3 + cnW / 2, by3 + bh3 / 2 - text_line_height(ph_font_px(22)) / 2.0f, ph_font_px(22), 700, WHITE_A(230), 0, cnW - 12, ALIGN_CENTER);
        if (H.phit) H.phit(x + pad3 + okW + gap3, by3, cnW, bh3, a_xrwork_cancel, 0, 0);
      }
    }
    y += rh + 10;
  }
  return y + 12;
}

void xray_phone_bind(const XrayPhoneHost *host) { if (host) H = *host; }

void xray_phone_open(void) {
  xrPersonOn = 0; xrConfirmWork = -1; xrTab = 0; xrReveal = 0; xrPg.n = 0;
  xr_pg_ask();
  if (xrAi.tok) ai_cancel(xrAi.tok);
  xrAi.text[0] = 0; xrAi.on = 0; xrAi.busy = 0; xrAi.failed = 0; xrAi.tok = 0; xrAi.sess++;
}

static float xrNetHist[24]; static int xrNetHead; static double xrNetAt;
void xray_phone_reset(void) {
  xrJumpTok++;
  xrPgSess++; xrPg.n = 0;
  if (xrAi.tok) ai_cancel(xrAi.tok);
  xrAi.text[0] = 0; xrAi.on = 0; xrAi.busy = 0; xrAi.failed = 0; xrAi.tok = 0; xrAi.sess++;
  memset(xrNetHist, 0, sizeof xrNetHist); xrNetHead = 0; xrNetAt = 0;
  xrQuoteQ[0] = 0; xrQN = 0; xrPersonOn = 0; xrConfirmWork = -1;
}

int xray_phone_back(void) {
  if (xrPersonOn && xrConfirmWork >= 0) { xrConfirmWork = -1; pplat_haptic_k(HK_TICK, 0.4f); if (H.keep) H.keep(); return 1; }
  if (xrPersonOn) { xrPersonOn = 0; xrConfirmWork = -1; if (H.reset_scroll) H.reset_scroll(); pplat_haptic_k(HK_TICK, 0.5f); if (H.keep) H.keep(); return 1; }
  return 0;
}

void xray_phone_on_close(void) { xrPersonOn = 0; xrConfirmWork = -1; }
int xray_phone_in_person(void) { return xrPersonOn; }
const char *xray_phone_title(void) { return xrPersonOn ? xrPName : T("Info & Cast"); }
int xray_phone_nav_key(void) { return xrPersonOn * 50 + xrTab * 10; }

float xray_phone_draw_tabs(float x, float y, float w, float dt) {
  if (xrPersonOn) return y;
  float sw = w / 5.0f, sh = 68;
  static Tween xrSeg;
  tween_to(&xrSeg, (float)xrTab, 0.28f, EASE_WEB);
  tween_tick(&xrSeg, dt);
  gfx_rrect(x, y, w, sh, sh / 2, WHITE_A(14));
  gfx_ring(x, y, w, sh, sh / 2, 1.2f, WHITE_A(30));
  gfx_shadow(x + xrSeg.v * sw + 3, y + 6, sw - 6, sh - 6, (sh - 6) / 2, 12, BLACK_A(80));
  gfx_rrect(x + xrSeg.v * sw + 3, y + 3, sw - 6, sh - 6, (sh - 6) / 2, WHITE_A(242));
  const char *tl[5] = { T("Overview"), T("Scenes"), T("Stream"), T("Parents"), T("AI") };
  int tpx = ph_font_px(22);
  for (int i = 0; i < 5; i++) {
    float cx2 = x + i * sw, k = clampf(1 - fabsf(xrSeg.v - (float)i), 0, 1);
    text_draw(tl[i], cx2 + sw / 2, y + sh / 2 - text_line_height(tpx) / 2.0f, tpx, 800, col_mix(WHITE_A(222), RGB(14, 12, 20), k), 0, sw - 10, ALIGN_CENTER);
    if (H.phit) H.phit(cx2, y, sw, sh, a_xrtab, i, 0);
  }
  return y + 88;
}

float xray_phone_draw(float x, float y, float w, float lt) {
  if (xrPersonOn) return xray_actor_draw(x, y, w, lt);
  if (xrTab == 1) {
    xrSN = player_xray_scenes(32, xrSTimes, xrSNames, xrSKinds, &xrSCur);
    if (player_sub_search("", 0, NULL, NULL) > 0) {
      float qh = 84;
      if (y + qh > lt - 20 && y < SB_H) {
        float pk = H.ppress ? H.ppress(x, y, w, qh) : 0;
        gfx_rrect(x, y, w, qh, 20, col_alpha(ACC, pk > 0 ? 0.28f : 0.16f));
        gfx_ring(x, y, w, qh, 20, 1.2f, col_alpha(ACC2, 0.58f));
        text_draw(T("Jump to subtitle quote"), x + 22, y + 16, ph_font_px(24), 800, WHITE_A(250), 0, w - 44, ALIGN_START);
        text_draw(xrQuoteQ[0] ? xrQuoteQ : T("Tap to search clipboard word in subtitles"), x + 22, y + 48, ph_font_px(20), 600, ACC2, 0, w - 44, ALIGN_START);
        if (H.phit) H.phit(x, y, w, qh, a_xrqpaste, 0, 0);
      }
      y += qh + 12;
      int tsPx = ph_font_px(22), tPx = ph_font_px(24);
      for (int i = 0; i < xrQN; i++) {
        float rh = 90;
        if (y + rh > lt - 20 && y < SB_H) {
          float pk = H.ppress ? H.ppress(x, y, w, rh) : 0;
          gfx_rrect(x, y, w, rh, 18, WHITE_A(pk > 0 ? (int)(18 + 20 * pk) : 10));
          gfx_ring(x, y, w, rh, 18, 1, col_alpha(ACC2, 0.42f));
          char ft[24]; if (H.fmt_time) H.fmt_time(xrQTimes[i], ft, sizeof ft); else ft[0] = 0;
          float tw2 = text_width(ft, tsPx, 800, 0.3f) + 24, th2 = 38;
          gfx_rrect(x + 16, y + (rh - th2) / 2, tw2, th2, th2 / 2, col_alpha(ACC, 0.28f));
          text_draw(ft, x + 16 + tw2 / 2, y + rh / 2 - text_line_height(tsPx) / 2.0f, tsPx, 800, ACC2, 0.3f, 0, ALIGN_CENTER);
          float tx = x + 16 + tw2 + 14;
          text_draw_wrapped(xrQLines[i], tx, y + 14, w - (tx - x) - 18, 2, tPx, 600, WHITE_A(242), 0, ALIGN_START, text_line_height(tPx) + 2);
          if (H.phit) H.phit(x, y, w, rh, a_xrqjump, i, 0);
        }
        y += rh + 8;
      }
      if (xrQN > 0) y += 10;
    }
    if (y + 54 > lt - 20 && y < SB_H) {
      text_draw(T("Chapters & Scenes"), x + 10, y + 6, ph_font_px(24), 800, ACC2, 1.2f, w - 40, ALIGN_START);
      gfx_rect(x + 8, y + 44, w - 16, 1, WHITE_A(22));
    }
    y += 58;
    if (xrSN == 0) { text_draw_wrapped(T("No chapters or bookmarks found for this stream"), x + 14, y + 12, w - 28, 3, ph_font_px(24), 500, WHITE_A(155), 0, ALIGN_START, 34); return y + 84; }
    int tPx = ph_font_px(26), tsPx = ph_font_px(22);
    for (int i = 0; i < xrSN; i++) {
      float rh = 94; int on = i == xrSCur;
      if (y + rh > lt - 20 && y < SB_H) {
        float pk = H.ppress ? H.ppress(x, y, w, rh) : 0;
        gfx_rrect(x, y, w, rh, 20, on ? col_alpha(ACC, 0.24f) : WHITE_A(pk > 0 ? (int)(16 + 20 * pk) : 10));
        if (on) gfx_rrect_v(x, y, w, rh, 20, WHITE_A(14), WHITE_A(0));
        gfx_ring(x, y, w, rh, 20, on ? 1.5f : 1, on ? col_alpha(ACC2, 0.68f) : WHITE_A(22));
        char ft[24]; if (H.fmt_time) H.fmt_time(xrSTimes[i], ft, sizeof ft); else ft[0] = 0;
        float tw2 = text_width(ft, tsPx, 800, 0.3f) + 26, th2 = 40;
        gfx_rrect(x + 18, y + (rh - th2) / 2, tw2, th2, th2 / 2, on ? ACC : col_alpha(ACC, 0.24f));
        text_draw(ft, x + 18 + tw2 / 2, y + rh / 2 - text_line_height(tsPx) / 2.0f, tsPx, 800, on ? ACC_FG : ACC2, 0.3f, 0, ALIGN_CENTER);
        float tx = x + 18 + tw2 + 16, twMax = w - (tx - x) - (on ? 64 : 24);
        text_draw(xrSNames[i], tx, y + rh / 2 - text_line_height(tPx) / 2.0f, tPx, on ? 800 : 600, WHITE_A(on ? 255 : 235), 0, twMax, ALIGN_START);
        if (on) { float cx = x + w - 38, cy = y + rh / 2; gfx_circle(cx, cy, 18, ACC); icon_draw("play", cx - 9, cy - 9, 18, ACC_FG); }
        if (H.phit) H.phit(x, y, w, rh, a_xrscene, i, 0);
      }
      y += rh + 10;
    }
    return y + 12;
  }
  if (xrTab == 4) {
    if (y + 54 > lt - 20 && y < SB_H) { text_draw(T("AI companion"), x + 10, y + 6, ph_font_px(25), 800, ACC2, 1.2f, w - 40, ALIGN_START); gfx_rect(x + 8, y + 50, w - 16, 1, WHITE_A(22)); }
    y += 62;
    if (!ai_enabled()) { text_draw_wrapped(T("Add an AI key in Settings"), x + 14, y + 8, w - 28, 3, ph_font_px(23), 500, WHITE_A(155), 0, ALIGN_START, 34); return y + 80; }
    float cw = (w - 3 * 10) / 2, ch2 = 46;
    for (int i = 0; i < AI_XR_N; i++) {
      float x2 = x + 10 + (i % 2) * (cw + 10), y2 = y + (i / 2) * (ch2 + 8);
      int sel = i == xrAi.mode && (xrAi.busy || xrAi.on);
      gfx_rrect(x2, y2, cw, ch2, ch2 / 2, sel ? col_alpha(ACC, 0.85f) : WHITE_A(12));
      gfx_ring(x2, y2, cw, ch2, ch2 / 2, 1.1f, sel ? col_alpha(ACC2, 0.7f) : WHITE_A(28));
      text_draw(ai_xray_label(i), x2 + cw / 2, y2 + (ch2 - text_line_height(ph_font_px(20))) / 2, ph_font_px(20), 700, sel ? ACC_FG : WHITE_A(220), 0, cw - 12, ALIGN_CENTER);
      if (H.phit) H.phit(x2, y2, cw, ch2, a_xrai, i, 0);
    }
    y += ((AI_XR_N + 1) / 2) * (ch2 + 8) + 8;
    int aiPx = ph_font_px(24), aiLh = aiPx + 9;
    int aiNl = (xrAi.on && xrAi.text[0]) ? text_wrap_count(xrAi.text, w - 36, 20, aiPx, 500, 0) : 4;
    if (aiNl < 4) aiNl = 4;
    float boxH = aiNl * aiLh + 44.0f; if (boxH < 220.0f) boxH = 220.0f;
    gfx_rrect(x, y, w, boxH, 22, WHITE_A(10)); gfx_ring(x, y, w, boxH, 22, 1, WHITE_A(24));
    if (xrAi.busy) { spinner(x + w / 2, y + 80, 18); text_draw(T("Asking the AI\xe2\x80\xa6"), x + w / 2, y + 120, ph_font_px(21), 500, WHITE_A(150), 0, w - 40, ALIGN_CENTER); }
    else if (xrAi.on && xrAi.text[0]) text_draw_wrapped(xrAi.text, x + 18, y + 20, w - 36, 20, aiPx, 500, WHITE_A(232), 0, ALIGN_START, aiLh);
    else text_draw_wrapped(T("Tap a card above to ask about this moment"), x + 18, y + 20, w - 36, 3, ph_font_px(22), 500, WHITE_A(155), 0, ALIGN_START, 32);
    y += boxH + 12;
    if (xrAi.on && !xrAi.busy && xrAi.text[0]) {
      float fx = x + 6, fh = 42;
      for (int q = 1; q <= 3; q++) {
        int nm = (xrAi.mode + q) % AI_XR_N;
        const char *fl = ai_xray_label(nm);
        float fw = text_width(fl, ph_font_px(19), 700, 0) + 28;
        if (fx + fw > x + w - 4) { fx = x + 6; y += fh + 8; }
        gfx_rrect(fx, y, fw, fh, fh / 2, WHITE_A(14));
        gfx_ring(fx, y, fw, fh, fh / 2, 1.0f, col_alpha(ACC2, 0.55f));
        text_draw(fl, fx + fw / 2, y + (fh - text_line_height(ph_font_px(19))) / 2.0f, ph_font_px(19), 700, WHITE_A(230), 0, fw - 12, ALIGN_CENTER);
        if (H.phit) H.phit(fx, y, fw, fh, a_xrai, nm, 0);
        fx += fw + 10;
      }
      y += fh + 12;
    }
    return y;
  }
  if (xrTab == 3) {
    const ParGuide *g = &xrPg;
    if (y + 60 > lt - 20 && y < SB_H) {
      text_draw(T("Parents guide"), x + 10, y + 6, ph_font_px(26), 800, ACC2, 1.2f, w - 40, ALIGN_START);
      if (g->n) {
        char ag[16]; if (g->age > 0) snprintf(ag, sizeof ag, "%d+", g->age); else snprintf(ag, sizeof ag, "%s", T("All ages"));
        float aw = text_width(ag, ph_font_px(22), 800, 0) + 22;
        gfx_rrect(x + w - aw - 10, y + 2, aw, 38, 19, col_alpha(ACC, 0.3f));
        text_draw(ag, x + w - aw / 2 - 10, y + 2 + (38 - text_line_height(ph_font_px(22))) / 2, ph_font_px(22), 800, WHITE_A(255), 0, 0, ALIGN_CENTER);
      }
      gfx_rect(x + 8, y + 50, w - 16, 1, WHITE_A(22));
    }
    y += 62;
    if (!g->n) { text_draw_wrapped(T("No parents guide votes yet"), x + 14, y + 12, w - 28, 3, ph_font_px(24), 500, WHITE_A(155), 0, ALIGN_START, 34); return y + 84; }
    int tpx = ph_font_px(24), spx = ph_font_px(21), epx = ph_font_px(20);
    if (g->votes > 0) { char n[16], vb[64]; snprintf(n, sizeof n, "%d", g->votes); snprintf(vb, sizeof vb, "%s", T1("Based on {n} votes", "n", n)); text_draw(vb, x + 14, y + 2, spx, 500, WHITE_A(150), 0, w - 28, ALIGN_START); y += 38; }
    for (int i = 0; i < PG_CATS && i < g->n; i++) {
      const ParCat *pc = &g->c[i]; float rh = 194; uint32_t col = pn_col(pc->lvl);
      if (y + rh > lt - 20 && y < SB_H) {
        float pk = H.ppress ? H.ppress(x, y, w, rh) : 0;
        gfx_rrect(x, y, w, rh, 22, WHITE_A(pk > 0 ? 18 : 10)); gfx_rrect_v(x, y, w, rh, 22, WHITE_A(12), WHITE_A(0));
        gfx_ring(x, y, w, rh, 22, pc->lvl > 0 ? 1.4f : 1, pc->lvl > 0 ? col_alpha(col, 0.55f) : WHITE_A(24));
        text_draw(parental_cat_name(pc->cat), x + 20, y + 16, tpx, 700, WHITE_A(248), 0, w - 40, ALIGN_START);
        if (pc->total > 0) {
          const char *lv = parental_level_name(pc->lvl); float lw = text_width(lv, spx, 700, 0) + 22;
          gfx_rrect(x + 20, y + 50, lw, 32, 16, col_alpha(col, pc->lvl > 0 ? 0.26f : 0.12f)); gfx_ring(x + 20, y + 50, lw, 32, 16, 1, col_alpha(col, pc->lvl > 0 ? 0.7f : 0.3f));
          text_draw(lv, x + 20 + lw / 2, y + 50 + (32 - text_line_height(spx)) / 2, spx, 700, pc->lvl > 0 ? col : WHITE_A(190), 0, 0, ALIGN_CENTER);
          pn_meter(x + 20, y + 92, w - 40, pc->lvl, pc->score, col);
          char sb[64]; snprintf(sb, sizeof sb, "%.1f/10", pc->score); text_draw(sb, x + 20, y + 108, epx, 700, WHITE_A(190), 0, 0, ALIGN_START);
          int pct = (int)(100.0f * pc->votes[pc->lvl] / pc->total + 0.5f); snprintf(sb, sizeof sb, "%d%%", pct); text_draw(sb, x + w - 20, y + 108, epx, 600, WHITE_A(145), 0, 0, ALIGN_END);
          float ey = y + 136; int shown = 0;
          for (int e = 0; e < pc->nex && shown < 2 && ey < y + rh - 20; e++) {
            if (pc->ex[e].spoiler && !(xrReveal & (1u << i))) { if (e == 0) { gfx_rrect(x + 20, ey, w - 40, 30, 15, WHITE_A(16)); text_draw(T("Spoiler \xc2\xb7 tap to show"), x + 32, ey + (30 - text_line_height(epx)) / 2, epx, 600, WHITE_A(150), 0, 0, ALIGN_START); ey += 36; } continue; }
            int nl = text_draw_wrapped(pc->ex[e].t, x + 20, ey, w - 40, 2, epx, 500, WHITE_A(205), 0, ALIGN_START, epx + 5);
            ey += nl * (epx + 5) + 6; shown++;
          }
          if (!pc->nex) text_draw(T("No examples yet"), x + 20, y + 136, epx, 500, WHITE_A(120), 0, w - 40, ALIGN_START);
        } else text_draw(T("No votes yet"), x + 20, y + 60, spx, 500, WHITE_A(130), 0, w - 40, ALIGN_START);
        if (H.phit) H.phit(x, y, w, rh, a_xrreveal, i, 0);
      }
      y += rh + 12;
    }
    return y + 12;
  }
  if (xrTab == 2) {
    static char vI[180], aI[180], sI[180], nI[220];
    player_xray_stream(vI, sizeof vI, aI, sizeof aI, sI, sizeof sI, nI, sizeof nI);
    long long bps = 0; int pct = 0, cms = 1500; pplat_net_stats(&bps, &pct, &cms);
    if (bps > 1024) {
      size_t o = strlen(nI);
      if (bps >= 1000000) snprintf(nI + o, sizeof nI - o, "  \xc2\xb7  %.1f MB/s", bps / 1e6);
      else snprintf(nI + o, sizeof nI - o, "  \xc2\xb7  %.0f KB/s", bps / 1e3);
    }
    const char *cTit[4] = { T("Video"), T("Audio"), T("Subtitles"), T("Network & Buffer") };
    const char *cIcn[4] = { "p_asp", "p_spk", "p_cc", "p_src" };
    const char *cVal[4] = { vI, aI, sI, nI };
    int vPx = ph_font_px(25); float vLh = text_line_height(vPx) + 4;
    for (int i = 0; i < 4; i++) {
      int nl = text_wrap_count(cVal[i], w - 52, 3, vPx, 600, 0); if (nl < 1) nl = 1;
      float ch = 78 + nl * vLh + 22;
      if (y + ch > lt - 20 && y < SB_H) {
        gfx_rrect(x, y, w, ch, 22, WHITE_A(10)); gfx_rrect_v(x, y, w, ch, 22, WHITE_A(10), WHITE_A(0)); gfx_ring(x, y, w, ch, 22, 1.2f, WHITE_A(24));
        gfx_circle(x + 40, y + 38, 20, col_alpha(ACC, 0.24f)); gfx_ring(x + 20, y + 18, 40, 40, 20, 1, col_alpha(ACC2, 0.55f));
        icon_draw(cIcn[i], x + 29, y + 27, 22, ACC2);
        text_draw(cTit[i], x + 72, y + 38 - text_line_height(ph_font_px(23)) / 2.0f, ph_font_px(23), 800, ACC2, 1.0f, w - 96, ALIGN_START);
        gfx_rect(x + 22, y + 68, w - 44, 1, WHITE_A(18));
        text_draw_wrapped(cVal[i], x + 26, y + 82, w - 52, 3, vPx, 600, WHITE_A(238), 0, ALIGN_START, vLh);
        if (i == 3) {
          double tn = app_now();
          if (tn - xrNetAt >= 0.45) { xrNetAt = tn; xrNetHist[xrNetHead] = (float)(bps / 1e6); xrNetHead = (xrNetHead + 1) % 24; }
          float nPeak = 2.0f; for (int q = 0; q < 24; q++) if (xrNetHist[q] > nPeak) nPeak = xrNetHist[q];
          float gx = x + w - 26 - 24 * 8, gy = y + 20, gh = 34;
          for (int q = 0; q < 24; q++) {
            float v = xrNetHist[(xrNetHead + q) % 24];
            float bh = fmaxf(4.0f, fminf(gh, gh * v / nPeak));
            uint32_t bc = v >= 1.5f ? RGB(0x22, 0xc5, 0x5e) : v >= 0.4f ? RGB(0xf5, 0x9e, 0x0b) : RGB(0xef, 0x44, 0x44);
            gfx_rrect(gx + q * 8, gy + gh - bh, 5, bh, 2.5f, col_alpha(bc, 0.88f));
          }
        }
      }
      y += ch + 12;
    }
    return y + 12;
  }
  static char epLine[180], desc[1200], rating[24], runtime[40], genres[180];
  player_xray_info(epLine, sizeof epLine, desc, sizeof desc, rating, sizeof rating, runtime, sizeof runtime, genres, sizeof genres);
  const char *nm = player_name();
  int tPx = ph_font_px(32), epPx = ph_font_px(25), dPx = ph_font_px(25), mPx = ph_font_px(21);
  float tLh = text_line_height(tPx) + 2, dLh = text_line_height(dPx) + 6;
  int nNm = nm && *nm ? text_wrap_count(nm, w - 56, 2, tPx, 800, -0.2f) : 0;
  int nDesc = desc[0] ? text_wrap_count(desc, w - 56, 8, dPx, 500, 0) : 0;
  int hasMeta = rating[0] || runtime[0] || genres[0];
  Item curIt; char curVid[SB_VID]; const Stream *curSt;
  int stgX = player_now(&curIt, curVid, sizeof curVid, &curSt) ? tmdb_stingers(curIt.type, curIt.id) : 0;
  float cardH = 26 + nNm * tLh + (epLine[0] ? text_line_height(epPx) + 10 : 0) + (hasMeta ? 52 : 0) + (stgX > 0 ? 50 : 0) + (nDesc ? 12 + nDesc * dLh : 0) + 26;
  if (y + cardH > lt - 20 && y < SB_H) {
    gfx_rrect(x, y, w, cardH, 24, WHITE_A(10)); gfx_rrect_v(x, y, w, cardH, 24, WHITE_A(10), WHITE_A(0)); gfx_ring(x, y, w, cardH, 24, 1.2f, WHITE_A(26));
    float cy = y + 26;
    if (nNm) { text_draw_wrapped(nm, x + 28, cy, w - 56, 2, tPx, 800, WHITE_A(252), -0.2f, ALIGN_START, tLh); cy += nNm * tLh + 4; }
    if (epLine[0]) { text_draw(epLine, x + 28, cy, epPx, 700, ACC2, 0, w - 56, ALIGN_START); cy += text_line_height(epPx) + 12; }
    if (hasMeta) {
      float mx = x + 28, ph2 = 38;
      if (rating[0]) {
        float rw = 22 + 8 + text_width(rating, mPx, 800, 0) + 28;
        gfx_rrect(mx, cy, rw, ph2, ph2 / 2, RGBA(245, 197, 24, 38)); gfx_ring(mx, cy, rw, ph2, ph2 / 2, 1, RGBA(245, 197, 24, 130));
        icon_draw("star", mx + 12, cy + ph2 / 2 - 10, 20, RGB(0xf5, 0xc5, 0x18));
        text_draw(rating, mx + 36, cy + ph2 / 2 - text_line_height(mPx) / 2.0f, mPx, 800, RGB(0xf8, 0xd5, 0x52), 0, 0, ALIGN_LEFT);
        mx += rw + 10;
      }
      if (runtime[0]) {
        float rw = text_width(runtime, mPx, 700, 0) + 28;
        if (mx + rw < x + w - 24) {
          gfx_rrect(mx, cy, rw, ph2, ph2 / 2, WHITE_A(14)); gfx_ring(mx, cy, rw, ph2, ph2 / 2, 1, WHITE_A(30));
          text_draw(runtime, mx + rw / 2, cy + ph2 / 2 - text_line_height(mPx) / 2.0f, mPx, 700, WHITE_A(228), 0, 0, ALIGN_CENTER);
          mx += rw + 10;
        }
      }
      if (genres[0] && mx < x + w - 120) {
        float maxG = x + w - 28 - mx, gw2 = fminf(text_width(genres, mPx, 600, 0) + 26, maxG);
        gfx_rrect(mx, cy, gw2, ph2, ph2 / 2, WHITE_A(10)); gfx_ring(mx, cy, gw2, ph2, ph2 / 2, 1, WHITE_A(22));
        text_draw(genres, mx + 13, cy + ph2 / 2 - text_line_height(mPx) / 2.0f, mPx, 600, WHITE_A(195), 0, gw2 - 26, ALIGN_START);
      }
      cy += 50;
    }
    if (stgX > 0) {
      const char *sl = stgX == 3 ? T("Mid & Post-credits scenes") : stgX == 2 ? T("Post-credits scene") : T("Mid-credits scene");
      float sw = fminf(20 + 10 + text_width(sl, mPx, 800, 0) + 32, w - 56), sh = 38;
      gfx_rrect(x + 28, cy, sw, sh, sh / 2, RGBA(245, 185, 40, 34)); gfx_ring(x + 28, cy, sw, sh, sh / 2, 1.1f, RGBA(248, 200, 62, 145));
      icon_draw("star", x + 40, cy + sh / 2 - 10, 20, RGB(0xfb, 0xc7, 0x3b));
      text_draw(sl, x + 66, cy + sh / 2 - text_line_height(mPx) / 2.0f, mPx, 800, RGB(0xfd, 0xd8, 0x62), 0, sw - 46, ALIGN_LEFT);
      cy += 50;
    }
    if (nDesc) text_draw_wrapped(desc, x + 28, cy + 4, w - 56, 8, dPx, 500, WHITE_A(218), 0, ALIGN_START, dLh);
  }
  y += cardH + 22;
  int nc = player_xray_cast(12, xrCNames, xrCRoles, xrCImgs, xrCKinds, xrCTids);
  xrCN = nc > 0 ? nc : 0;
  if (y + 54 > lt - 20 && y < SB_H) {
    text_draw(T("Cast"), x + 10, y + 6, ph_font_px(24), 800, ACC2, 1.2f, w - 120, ALIGN_START);
    if (nc > 0) {
      char cnt[12]; snprintf(cnt, sizeof cnt, "%d", nc);
      float cw2 = text_width(cnt, 20, 800, 0) + 22, ch2 = 30, cx2 = x + w - 8 - cw2;
      gfx_rrect(cx2, y + 4, cw2, ch2, ch2 / 2, col_alpha(ACC, 0.24f)); gfx_ring(cx2, y + 4, cw2, ch2, ch2 / 2, 1, col_alpha(ACC2, 0.55f));
      text_draw(cnt, cx2 + cw2 / 2, y + 4 + ch2 / 2 - text_line_height(20) / 2.0f, 20, 800, ACC2, 0, 0, ALIGN_CENTER);
    }
    gfx_rect(x + 8, y + 44, w - 16, 1, WHITE_A(22));
  }
  y += 58;
  if (nc < 0) { spinner(x + w / 2, y + 42, 18); return y + 96; }
  if (nc == 0) { text_draw(T("No cast information available"), x + 14, y + 12, ph_font_px(24), 500, WHITE_A(150), 0, w - 28, ALIGN_START); return y + 64; }
  int cols = w >= 780 ? 2 : 1;
  float gap = 12, cw = (w - (cols - 1) * gap) / cols, rh = 104;
  int nmPx = ph_font_px(26), rlPx = ph_font_px(22);
  for (int i = 0; i < nc; i++) {
    int col = i % cols, row = i / cols;
    float cx = x + col * (cw + gap), cy = y + row * (rh + gap);
    if (cy + rh > lt - 20 && cy < SB_H) {
      float pk = H.ppress ? H.ppress(cx, cy, cw, rh) : 0;
      gfx_rrect(cx, cy, cw, rh, 20, WHITE_A(pk > 0 ? (int)(16 + 20 * pk) : 10));
      gfx_ring(cx, cy, cw, rh, 20, 1, WHITE_A(pk > 0 ? 44 : 22));
      float d = 72, ax = cx + 16, ay = cy + (rh - d) / 2;
      GLuint tex = xrCImgs[i][0] ? img_get_shaped(xrCImgs[i], (int)d, (int)d, (int)(d / 2), 2) : 0;
      if (tex) { ph_picture(tex, ax, ay, d, d, d / 2, WHITE_A(255)); }
      else {
        gfx_circle(ax + d / 2, ay + d / 2, d / 2, col_alpha(ACC, 0.24f));
        char ini[4]; xray_initials(xrCNames[i], ini, sizeof ini);
        text_draw(ini, ax + d / 2, ay + d / 2 - text_line_height(24) / 2.0f, 24, 800, ACC2, 0, 0, ALIGN_CENTER);
      }
      gfx_ring(ax, ay, d, d, d / 2, 1.2f, WHITE_A(44));
      float tx = ax + d + 16, tw = cw - (tx - cx) - 42;
      float l1 = text_line_height(nmPx), l2 = xrCRoles[i][0] ? text_line_height(rlPx) + 4 : 0;
      float ty = cy + (rh - l1 - l2) / 2;
      text_draw(xrCNames[i], tx, ty, nmPx, 700, WHITE_A(248), 0, tw, ALIGN_START);
      if (xrCRoles[i][0]) text_draw(xrCRoles[i], tx, ty + l1 + 4, rlPx, 600, xrCKinds[i] != 0 ? ACC2 : WHITE_A(162), 0, tw, ALIGN_START);
      text_draw("\xe2\x80\xba", cx + cw - 22, cy + rh / 2 - text_line_height(28) / 2.0f - 1, 28, 700, WHITE_A(120), 0, 0, ALIGN_CENTER);
      if (H.phit) H.phit(cx, cy, cw, rh, a_xractor, i, 0);
    }
  }
  int nrows = (nc + cols - 1) / cols;
  return y + nrows * (rh + gap) + 12;
}
