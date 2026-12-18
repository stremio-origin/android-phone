/* Home and Discover: the wordmark and the Settings gear, chips to narrow the rows (Series, Films, a list of the
   catalogs), a big card for one title, Continue Watching, then the catalogs of the installed addons as rows.
   Discover has the same rows without the big card. */
#include "core/profiles.h"
#include "ui/face.h"
#include "screens/whos.h"
#include "core/notify.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "phone/phone.h"
#include "core/taste.h"
#include "core/ai.h"
#include "core/keys.h"
#include "core/i18n.h"
#include "core/json.h"
#include "ui/text.h"
#include "ui/img.h"
#include "ui/icon.h"
#include "ui/widgets.h"
#include "ui/xline.h"
#include "ui/palette.h"
#include "core/live.h"
float ph_live_row(float y, Scroll *s, int rowIdx, HitFn focus, int focusedIdx); const Item *ph_live_band_item(int i); int ph_live_band(const Item **items);

#include "core/homeslots.h"
#include "core/setsync.h"
#include "screens/player.h"
#include "core/store.h"
#define MAXR 128 /* every catalog its row, as the TV's board (40 left the rest of an account with many addons out) */
typedef struct { CatalogDef def; ItemList list; int got, asked; Scroll s; int retries; double retryAt; int skipAt, skipAlt, more, paging; double pageAt; } HRow; /* skipAt..pageAt: the catalog's further pages, asked as the row is scrolled near its end (as the TVs') */ /* retryAt: no answer, asked again then (8, 20, 45 s) */
typedef struct { HRow rows[MAXR]; int n; ItemList cw, up; Scroll cws, ups, v; unsigned lib, gen; int filter, fr, fi; float lastY[MAXR + 2]; int heroRow; Timer1 in; Timer1 sw; int swDir; double loadAt; int waitTold; int ord[MAXR + 4], nord; unsigned ordKey; } Board; /* ord: the rows in the person's order (-2 Continue Watching, -5 Live TV, -4 Upcoming, i a catalog's row), hidden ones out */
static Board B[2]; /* Home, Discover */
/* Discover's spotlight: this year's films and the trending series, alternating, eight in all; it slides on by itself
   every 5 s (and by the finger), dots under it */
#define NFEAT 8
#include <time.h>
static struct { Item it[NFEAT]; int n, load, gotM, gotS; ItemList m, sr; Scroll s; int idx, dragged; double touchAt; Tween dotW[NFEAT]; } F;
/* the spotlight's picture kept while a page beside this one is shown (Settings, Library): swiped back to, it is there at
   once, never loaded again as it comes in (the pages' many posters would have pushed it out of the budget) */
static char keepUrl[600]; static int keepW, keepH, keepFit = 1;
void ph_home_keep(void) { if (keepUrl[0] && keepW > 0) img_get_shaped(keepUrl, keepW, keepH, 0, keepFit); }
static void home_handoff_go(int a, int b) { (void)a; (void)b; SyncHandoff hf; if (setsync_handoff_get(&hf)) { setsync_handoff_dismiss(); pplat_haptic_k(HK_POP, 0.8f); player_cast_best(hf.type, hf.id, hf.vid, hf.pos); } }
static void home_handoff_dis(int a, int b) { (void)a; (void)b; setsync_handoff_dismiss(); pplat_haptic_k(HK_TICK, 0.6f); }
static float home_handoff_draw(float y) {
  SyncHandoff hf;
  if (!setsync_handoff_get(&hf)) return 0;
  float bx = PAD, bw = SB_W - 2 * PAD, bh = 104.0f;
  int tot = hf.pos > 0 ? (int)hf.pos : 0, hh = tot / 3600, mm = (tot % 3600) / 60, ss = tot % 60;
  char sub[200], tm[24];
  if (hh > 0) snprintf(tm, sizeof tm, "%d:%02d:%02d", hh, mm, ss);
  else snprintf(tm, sizeof tm, "%d:%02d", mm, ss);
  snprintf(sub, sizeof sub, "%s  \xc2\xb7  %s", hf.title[0] ? hf.title : hf.id, tm);
  gfx_rrect_v(bx, y, bw, bh, 26, col_alpha(ACC, 0.24f), col_alpha(ACC, 0.10f));
  gfx_ring(bx, y, bw, bh, 26, 1.4f, col_alpha(ACC2, 0.78f));
  gfx_circle(bx + 44, y + bh / 2, 24, ACC | 0xff000000u);
  icon_draw("play", bx + 44 - 13, y + bh / 2 - 13, 26, ACC_FG);
  text_draw(hf.fromPhone ? T("Continue from Phone") : T("Continue from TV"), bx + 84, y + 20, F_SMALL, 800, ACC2, 0.2f, bw - 160, ALIGN_START);
  text_draw(sub, bx + 84, y + 54, F_BODY - 1, 700, TXT, 0, bw - 160, ALIGN_START);
  icon_draw("close", bx + bw - 56, y + bh / 2 - 14, 28, WHITE_A(170));
  hit_act(bx, y, bw - 74, bh, home_handoff_go, 0, 0);
  hit_act(bx + bw - 74, y, 74, bh, home_handoff_dis, 0, 0);
  return bh + 22.0f;
}
static int feat_keep(const Item *it) { return it->id[0] && (it->background[0] || it->poster[0]); }
static void feat_from_rows(Board *b) { /* the spotlight from Home's own catalogs: the first titles of its rows, in turn */
  if (F.n) return; int at[MAXR] = { 0 }, any = 1;
  while (F.n < NFEAT && any) { any = 0; for (int i = 0; i < b->n && F.n < NFEAT; i++) { HRow *r = &b->rows[i]; if (!r->got) continue; if (b->filter && strcmp(r->def.type, b->filter == 1 ? "series" : "movie")) continue; /* (Series or Movies chosen: only those) */
      while (at[i] < r->list.n && !feat_keep(&r->list.items[at[i]])) at[i]++;
      if (at[i] < r->list.n) { const Item *c = &r->list.items[at[i]++]; int dup = 0; for (int k = 0; k < F.n; k++) if (!strcmp(F.it[k].id, c->id)) dup = 1; if (!dup) F.it[F.n++] = *c; any = 1; } } }
  if (F.n) { F.touchAt = app_now(); for (int i = 0; i < NFEAT; i++) tween_set(&F.dotW[i], i == 0 ? 34 : 12); } }
static void feat_act(int a, int b2) { if (b2 < 0 || b2 >= F.n) return; Item it = F.it[b2];
  if (a == 1) { DetailParams p; memset(&p, 0, sizeof p); p.it = it; p.openStreams = 1; app_go(SCR_DETAIL, &p, 0); }
  else if (a == 2) { lib_toggle(&it); toast(lib_has(it.id) ? T("Added to Library") : T("Removed from Library"), 1600, NULL); app_refresh_boards(); }
  else app_open_item(&it); }
/* the spotlight, drawn at y: each title a page of the strip; returns its height */
/* a film's backdrop for other pages to show (Settings' previews): the spotlight's one, "" before it has any */
const char *ph_home_backdrop(char *out, size_t cap) { out[0] = 0; if (!F.n) return out; const Item *hi = &F.it[F.idx]; const cJSON *hm = sb_meta_cached(hi->type, hi->id); Item full; if (hm) sb_fill_item(&full, hm, hi->type); else full = *hi; const char *b = sb_bg_mid(&full, out, cap); if (b != out) snprintf(out, cap, "%s", b ? b : ""); return out; }
/* the titles of the spotlight, for Appearance's preview of "from the logo / artwork": i-th one's id, backdrop, logo, poster and name; the count */
int ph_home_demo(int i, Item *out, char *bg, size_t cap) { if (!F.n) return 0; i %= F.n; const Item *hi = &F.it[i]; const cJSON *hm = sb_meta_cached(hi->type, hi->id); Item full; if (hm) { sb_fill_item(&full, hm, hi->type); if (!full.poster[0]) snprintf(full.poster, sizeof full.poster, "%s", hi->poster); } else full = *hi;
  *out = full; const char *b = sb_bg_mid(&full, bg, cap); if (b != bg) snprintf(bg, cap, "%s", b ? b : ""); return F.n; }
static uint32_t disc_page(void) { return col_mix(PAGE | 0xff000000u, ACC | 0xff000000u, 0.18f); } /* Discover's page: tinted by the shown title's colour */
/* Series or Movies chosen (or All again): the spotlight's titles change; the picture shown stays until the new one's is
   in, then the new one comes over it, its words with it (no empty box, nothing popping in) */
static char swOld[600]; static double swReadyAt; static int swOn;
static void feat_switch(void) { if (F.n && keepUrl[0]) { snprintf(swOld, sizeof swOld, "%s", keepUrl); swOn = 1; swReadyAt = 0; } F.n = 0; F.idx = 0; F.s.pos = 0; F.s.vel = 0; F.touchAt = app_now(); }
static float sw_k(void) { if (!swOn) return 1; if (!swReadyAt) return 0; float k = (float)((app_now() - swReadyAt) / 0.4); if (k >= 1) { swOn = 0; swOld[0] = 0; return 1; } return k * k * (3 - 2 * k); }
static void home_meta_noop(cJSON *m, void *ud) { (void)m; (void)ud; }
static void home_cast_line(const Item *it, const cJSON *hm, char *out, size_t cap) {
  out[0] = 0; if (!it || !it->id[0] || live_type(it->type)) return;
  if (!hm) {
    static char askedId[SB_ID];
    if (strcmp(askedId, it->id)) { snprintf(askedId, sizeof askedId, "%s", it->id); sb_meta(it->type, it->id, home_meta_noop, NULL); }
    return;
  }
  int n = 0; size_t o = 0; const cJSON *e;
  cJSON_ArrayForEach(e, js_arr(hm, "cast")) {
    if (n >= 4) break;
    if (!cJSON_IsString(e) || !e->valuestring[0]) continue;
    char nb[128]; js_html_unescape(e->valuestring, nb, sizeof nb); if (!nb[0]) continue;
    o += (size_t)snprintf(out + o, cap - o, "%s%s", n ? ", " : "", nb);
    n++;
  }
  if (!n) cJSON_ArrayForEach(e, js_arr(hm, "links")) {
    if (n >= 4) break;
    if (strcasecmp(js_str(e, "category", ""), "Cast")) continue;
    const char *nm = js_str(e, "name", ""); if (!*nm) continue;
    char nb[128]; js_html_unescape(nm, nb, sizeof nb); if (!nb[0]) continue;
    o += (size_t)snprintf(out + o, cap - o, "%s%s", n ? ", " : "", nb);
    n++;
  }
}
static float feat_draw(float y) {
  float hh = SB_W * 1.02f + INS_T, W = SB_W; int wide = SB_W > SB_H, tab = ph_tabw(); if (wide) hh = SB_H * 0.74f; if (tab) hh = SB_H * 0.62f; /* (a tablet sideways: a big picture at the top; going down it slides away slower and dims, the rows come up over it) */
  float bh = tab ? W * 9 / 16 : hh, boff = tab ? clampf(bh * 0.35f - hh / 2, 0, bh - hh) : 0, py = tab && y < 0 ? y * 0.5f : y, gone = tab ? clampf(-y / (hh * 0.8f), 0, 1) : 0; /* (the band: the picture whole, framed a third of the way down where faces are, never cut through the middle) */ /* (sideways: shorter, its words up out of the bar's way) */ /* (sideways: the screen's height, not its width) */
  int ffit = wide && !tab ? 2 : 1; /* (a phone sideways: the poster's own top kept, cut from the bottom only; no notch on top there) */
  if (!F.n) { GLuint ot = swOn && swOld[0] ? img_get_shaped(swOld, (int)W, (int)bh, 0, ffit) : 0; gfx_clip_push(0, y, W, hh); if (ot) gfx_image(ot, 0, y - boff, W, bh, 0, WHITE_A(255), 0, 0, 1, 1); else ph_box(0, y, W, hh, 0); gfx_clip_pop(); return hh; } /* (the new titles not known yet: the picture shown before stays) */
  /* the strip: the finger moves it; let go, it settles on the page it was nearest (a flick goes one on); alone 5 s, it goes on */
  { static double drawnAt; if (drawnAt > 0 && app_now() - drawnAt > 0.3) F.touchAt += app_now() - drawnAt; drawnAt = app_now(); } /* (out of sight, its clock stops: back to it, as it was left, the one a page came from or goes back into still there) */
  ph_drag(0, y, W, hh - 120, &F.s, 0);
  if (F.s.drag) { F.dragged = 1; F.touchAt = app_now(); }
  else { if (F.dragged) { F.dragged = 0; float v = -F.s.vel; int to = (int)floorf(F.s.pos / W + 0.5f); if (v < -600 && F.s.pos / W < F.idx + 0.5f) to = F.idx + 1; else if (v > 600 && F.s.pos / W > F.idx - 0.5f) to = F.idx - 1; F.idx = to < 0 ? 0 : to >= F.n ? F.n - 1 : to; F.s.vel = 0; F.touchAt = app_now(); }
    if (app_now() - F.touchAt > 5) { F.idx = (F.idx + 1) % F.n; F.touchAt = app_now(); }
    float tgt = F.idx * W; F.s.pos += (tgt - F.s.pos) * clampf(phDt * 9, 0, 1); if (fabsf(tgt - F.s.pos) < 0.5f) F.s.pos = tgt; }
  F.s.max = (F.n - 1) * W;
  { const Item *c = &F.it[F.idx]; accent_scope(c->id, c->poster, c->logo); } /* (not while drawn as a picture under another page: that page keeps its colour) */ /* the shown title's colour, for the whole page (as the user's colour setting allows; it fades over) */
  /* the titles crossfade as they change (a picture moves a little, never cut by its neighbour's edge): the pictures, the nearest last */
  int ord[NFEAT], no = 0; for (int i = 0; i < F.n; i++) { float d = fabsf((i * W - F.s.pos) / W); if (d < 1) ord[no++] = i; } for (int a1 = 1; a1 < no; a1++) for (int b1 = a1; b1 > 0 && fabsf(ord[b1] * W - F.s.pos) > fabsf(ord[b1 - 1] * W - F.s.pos); b1--) { int tq = ord[b1]; ord[b1] = ord[b1 - 1]; ord[b1 - 1] = tq; }
  gfx_clip_push(0, y < 0 ? 0 : y, W, y < 0 ? hh + y : hh); /* (scrolled down: it ends where the spotlight ends, never below it) */
  float swk = 1; if (swOn) { /* the picture before, under the new one until it has come in */
    GLuint ot = swOld[0] ? img_get_shaped(swOld, (int)W, (int)bh, 0, ffit) : 0; if (ot) gfx_image(ot, 0, y - boff, W, bh, 0, WHITE_A(255), 0, 0, 1, 1);
    if (!swReadyAt) { const Item *hi = &F.it[F.idx]; const cJSON *hm = sb_meta_cached(hi->type, hi->id); Item full; if (hm) sb_fill_item(&full, hm, hi->type); else full = *hi; char nb[600]; const char *bg = sb_bg_mid(&full, nb, sizeof nb);
      if (!bg || !*bg || img_get_shaped(bg, (int)W, (int)bh, 0, ffit) || img_shaped_failed(bg, (int)W, (int)bh, 0, ffit)) swReadyAt = app_now(); }
    swk = sw_k(); }
  gfx_opacity_push(swk);
  { float f = clampf(F.s.pos / W, 0, (float)(F.n - 1)); int i0 = (int)floorf(f); if (i0 > F.n - 1) i0 = F.n - 1; float t = f - i0; t = t * t * (3 - 2 * t); /* the one going under, the next over it fading in: never an edge between them */
    for (int q = 0; q < 2; q++) { int i = i0 + q; if (i >= F.n || (q == 1 && t < 0.003f)) continue; const Item *hi = &F.it[i]; char buf[600];
      const cJSON *hm = sb_meta_cached(hi->type, hi->id); Item full; if (hm) { sb_fill_item(&full, hm, hi->type); if (!full.poster[0]) snprintf(full.poster, sizeof full.poster, "%s", hi->poster); } else full = *hi;
      const char *bg = sb_bg_mid(&full, buf, sizeof buf); GLuint tx = bg && *bg ? img_get_shaped(bg, (int)W, (int)bh, 0, ffit) : 0; if (i == F.idx && bg) { snprintf(keepUrl, sizeof keepUrl, "%s", bg); keepW = (int)W; keepH = (int)bh; keepFit = ffit; } float k = q ? 1.05f - 0.05f * t : 1 + 0.03f * t; /* the old one drifts a little closer, the new settles in */
      gfx_opacity_push(q ? t : 1); gfx_scale_push(k, k, W / 2, y + hh / 2); if (!tx || !ph_picture(tx, 0, py - boff, W, bh, 0, WHITE_A((int)(255 * (1 - 0.7f * gone))))) ph_box(0, y, W, hh, 0); gfx_scale_pop(); gfx_opacity_pop(); } }
  { int nx = (F.idx + 1) % F.n; if (nx != F.idx) { const Item *ni = &F.it[nx]; const cJSON *nm = sb_meta_cached(ni->type, ni->id); Item nf; if (nm) sb_fill_item(&nf, nm, ni->type); else nf = *ni; char nb[600]; const char *nbg = sb_bg_mid(&nf, nb, sizeof nb); if (nbg && *nbg) img_get_shaped(nbg, (int)W, (int)bh, 0, ffit); } } /* the next title's picture asked ahead: on a big screen it takes a moment, and it is there when its turn comes */
  gfx_opacity_pop();
  { int i = 0; float px = 0; (void)i; (void)px;
    gfx_rrect_v(0, y, W, INS_T + 120, 0, BLACK_A(120), BLACK_A(0)); { uint32_t pg = disc_page(); float g0 = y + hh * 0.30f, gh = hh * 0.62f; /* into the page: eased in eight steps (no edge where a straight fade ends, whatever the picture), solid for the last part */
      for (int q = 0; q < 8; q++) { float u0 = q / 8.0f, u1 = (q + 1) / 8.0f, e0 = u0 * u0 * (3 - 2 * u0), e1 = u1 * u1 * (3 - 2 * u1); gfx_rrect_v(0, g0 + gh * u0, W, gh * (u1 - u0), 0, col_alpha(pg, e0), col_alpha(pg, e1)); /* (edge to edge: an overlap would show as a line) */ }
      gfx_rect(0, g0 + gh, W, hh - (g0 + gh - y) + 2, pg); }
    if (wide) { uint32_t pg2 = disc_page(); for (int q = 0; q < 8; q++) { float u0 = q / 8.0f, u1 = (q + 1) / 8.0f, e0 = 1 - u0 * u0 * (3 - 2 * u0), e1 = 1 - u1 * u1 * (3 - 2 * u1); gfx_rrect_h(W * 0.62f * u0, y, W * 0.62f * (u1 - u0), hh, 0, col_alpha(pg2, 0.62f * e0), col_alpha(pg2, 0.62f * e1)); } } /* in the page's own colour: where it meets the page there is nothing to see */ /* sideways, as on the TV: a shade from the left that its words sit on */
  }
  /* its words: they move a little more and fade quicker */
  for (int q = 0; q < no; q++) { int i = ord[q]; float px = i * W - F.s.pos, al = clampf(1 - fabsf(px) / W * 1.6f, 0, 1); if (al <= 0.01f) continue; const Item *hi = &F.it[i]; char buf[600]; (void)buf;
    const cJSON *hm = sb_meta_cached(hi->type, hi->id); Item full; if (hm) { sb_fill_item(&full, hm, hi->type); if (!full.poster[0]) snprintf(full.poster, sizeof full.poster, "%s", hi->poster); } else full = *hi;
    gfx_opacity_push(al * swk); gfx_offset_push(px * 0.4f, 0);
    float lw = wide ? W * 0.34f : W * 0.64f, lh = wide ? 170 : 130, ly = wide ? y + hh - 96 - (lh + 60 + 3 * 32) : y + hh - 390, tw0 = wide ? W * 0.42f : W - 2 * PAD, cx = wide ? PAD + 20 : W / 2;
    if (tab) { lw = W * 0.30f; lh = 190; tw0 = W * 0.40f; cx = PAD + 36; ly = y + hh - 70 - (lh + 14 + 34 + 12 + 3 * 34); } /* a tablet sideways: a column of its own on the left, its words larger */ int al0 = wide ? ALIGN_START : ALIGN_CENTER; /* sideways: bottom left over the picture, as on the TV; upright: centred */ char lb[600]; const char *logo = sb_logo_of(&full, lb, sizeof lb); float asp = 0;
    GLuint lt = logo && *logo ? img_get(logo, (int)lw, (int)lh, &asp) : 0;
    if (lt && asp > 0) { float w = lw, h = w / asp; if (h > lh) { h = lh; w = h * asp; } gfx_image(lt, wide ? cx : W / 2 - w / 2, ly + lh - h, w, h, 0, WHITE_A(255), 0, 0, 1, 1); }
    else if (!(logo && *logo) || img_failed(logo)) text_draw_wrapped(hi->name, cx, ly + lh - 108, wide ? tw0 : W - 2 * PAD, 2, F_H1, 800, TXT, -0.6f, al0, 54); /* (the name only when there is no logo) */
    { char g[200]; const char *kind = !strcmp(hi->type, "series") ? T("Series") : T("Film"); snprintf(g, sizeof g, "%s  \xc2\xb7  %s", T("Trending now"), kind); const cJSON *gg; int k = 0; cJSON_ArrayForEach(gg, js_arr(hm, "genres")) if (cJSON_IsString(gg) && k < 2) { size_t l = strlen(g); snprintf(g + l, sizeof g - l, "  \xc2\xb7  %s", gg->valuestring); k++; }
      text_draw(g, cx, ly + lh + 12, tab ? F_SMALL + 3 : F_SMALL, 600, WHITE_A(212), 0.2f, tw0, al0); }
    { float dy0 = tab ? (ly + lh + 12 + 34 + 6) : (ly + lh + 48);
      char cast[180]; home_cast_line(hi, hm, cast, sizeof cast);
      if (cast[0]) {
        char cl[240]; snprintf(cl, sizeof cl, "%s: %s", T("Starring"), cast);
        int csz = tab ? F_SMALL + 1 : F_SMALL - 1;
        text_draw(cl, cx, dy0, csz, 500, WHITE_A(202), 0, tw0, al0);
        dy0 += text_line_height(csz) + 8.0f;
      }
      const char *d = js_str(hm, "description", hi->description);
      if (d && *d) {
        int fsz = tab ? F_BODY + 1 : F_BODY - 1; float lh0 = tab ? 38.0f : 34.0f;
        int lim = cast[0] ? 2 : 3;
        if (dy0 + lim * lh0 > y + hh - 46) lim = lim > 2 ? 2 : 1;
        text_draw_wrapped(d, cx, dy0, tw0, lim, fsz, 500, WHITE_A(240), 0, al0, lh0);
      } } /* starring cast + clean editorial synopsis over gradient scrim */
    if (i == F.idx) hit_act(0, y + INS_T + 60, W, hh - 120 - INS_T, feat_act, 0, i);
    gfx_offset_pop(); gfx_opacity_pop(); }
  gfx_clip_pop();
  /* the dots: the one shown long, the others small, gliding */
  { float dy = y + hh - 34, tot = 0; for (int i = 0; i < F.n; i++) { tween_to(&F.dotW[i], i == F.idx ? 34 : 12, 0.3f, EASE_WEB); tween_tick(&F.dotW[i], phDt); tot += F.dotW[i].v + 10; } tot -= 10;
    float dx = W / 2 - tot / 2; for (int i = 0; i < F.n; i++) { float w = F.dotW[i].v, on = clampf((w - 12) / 22, 0, 1); gfx_rrect(dx, dy, w, 12, 6, col_mix(WHITE_A(80), WHITE_A(240), on)); if (i == F.idx && app_now() - F.touchAt < 5 && !F.s.drag) { float f = (float)((app_now() - F.touchAt) / 5); gfx_clip_push(dx, dy - 1, w * f, 14); gfx_rrect(dx, dy, w, 12, 6, ACC2 | 0xff000000u); gfx_clip_pop(); } /* (the whole dot revealed from its start: never a rounded shape narrower than its rounding) */ dx += w + 10; } } /* (the one shown fills up until it moves on) */
  return hh;
}
static Board *me(void) { return &B[0]; } /* (one board: Home) */
/* a Home row's titles as Home has them now, by its slot (Arrange rows draws each row with its own posters): kind 0
   Continue Watching, 1 Upcoming, 2 Live TV, 3 a catalog by its key ("c:" + its catalog's key, as core/homeslots.c) */
int ph_home_slot_items(int kind, const char *key, const Item **items) { Board *b = &B[0]; *items = NULL;
  if (kind == 0) { *items = b->cw.items; return b->cw.n; } if (kind == 1) { *items = b->up.items; return b->up.n; }
  if (kind == 2) { extern int ph_live_band(const Item **); return ph_live_band(items); }
  if (kind == 4) { extern int ph_foryou_items(const Item **); return ph_foryou_items(items); }
  for (int i = 0; i < b->n; i++) { char k[80]; snprintf(k, sizeof k, "c:%.76s", b->rows[i].def.key[0] ? b->rows[i].def.key : b->rows[i].def.url); if (!strcmp(k, key)) { *items = b->rows[i].list.items; return b->rows[i].list.n; } }
  return 0; }
static void lib_rows(Board *b) { itemlist_clear(&b->cw); lib_cw_items(&b->cw); itemlist_clear(&b->up); notify_upcoming(&b->up); b->lib = lib_version(); } /* Continue Watching (new episodes too) and Upcoming: from the library */

static void got_row(ItemList *l, int cached, void *ud) { (void)cached; unsigned tag = (unsigned)(uintptr_t)ud; Board *b = &B[tag >> 24]; int i = (tag >> 8) & 255; if ((tag & 255) != (b->gen & 255) || i >= b->n || !l) { if (l) itemlist_free(l); return; }
  HRow *r = &b->rows[i]; if (getenv("SB_HOMEDBG")) fprintf(stderr, "[home] %s: %d titles came (total %d, skip %d)\n", r->def.title, l->n, l->total, r->def.skip); /* (development) */ if (l->n > 0) taste_hide_list(l); /* (Not for me: out of every row, as the TVs') */ if (!l->n && l->total < 0 && !r->list.n && r->retries < 3) { static const double W[3] = { 8, 20, 45 }; r->retryAt = app_now() + W[r->retries]; r->retries++; itemlist_free(l); fprintf(stderr, "[home] %s: no answer, asked again in %.0f s\n", r->def.title, W[r->retries - 1]); return; } /* (an addon that makes its lists on demand: a slow first answer is not the end of the row) */
  if (!l->n && !r->got) fprintf(stderr, "[home] %s: answered with nothing (row hidden)\n", r->def.title); /* (a catalog empty here: a region's, a service the account lacks) */
  if (l->n > 0 || !r->got) { int got = l->n; itemlist_clear(&r->list); r->list = *l; free(l); r->skipAt = got; r->skipAlt = r->list.total > got ? r->list.total : 0; r->more = r->def.skip && r->list.n > 0; r->paging = 0; } else itemlist_free(l); r->got = 1; }
/* a further page of a row's catalog (the first brought 16): added at its end, the titles already there skipped; a page
   that brings nothing new, or says there is no more, ends it; a failed one is asked again 10 s later */
static void on_page(ItemList *l, int more, void *ud) { unsigned tag = (unsigned)(uintptr_t)ud; Board *b = &B[tag >> 24]; int i = (tag >> 8) & 255;
  if ((tag & 255) != (b->gen & 255) || i >= b->n) { if (l) itemlist_free(l); return; }
  HRow *r = &b->rows[i]; if (!r->paging) { if (l) itemlist_free(l); return; } r->paging = 0; if (!l) { r->pageAt = app_now() + 10; return; }
  int got = l->n; taste_hide_list(l); int add = 0; Item *grow = realloc(r->list.items, (size_t)(r->list.n + l->n + 1) * sizeof(Item));
  if (grow) { r->list.items = grow; for (int k = 0; k < l->n; k++) { int dup = 0; for (int j = 0; j < r->list.n && !dup; j++) dup = !strcmp(r->list.items[j].id, l->items[k].id); if (!dup && l->items[k].id[0]) r->list.items[r->list.n++] = l->items[k], add++; } }
  if (!add && got && r->skipAlt > r->skipAt) { r->skipAt = r->skipAlt; r->skipAlt = 0; itemlist_free(l); r->paging = 1; sb_catalog_page(&r->def, r->skipAt, on_page, ud); return; } /* (the same titles again: this addon pages by its own size) */
  r->skipAlt = 0; r->skipAt += l->total > got ? l->total : got; if (!got || !add || more == 0 || r->list.n >= 1000) r->more = 0;
  if (getenv("SB_HOMEDBG")) fprintf(stderr, "[home] page of %s: %d new, %d in the row%s\n", r->def.title, add, r->list.n, r->more ? "" : " (the end)");
  itemlist_free(l); }
static void row_more(Board *b, int i) { HRow *r = &b->rows[i]; float view = SB_W; /* (scrolled to within a screen and a half of the row's end: its next page) */
  if (!r->more || r->paging || app_now() < r->pageAt || r->s.max <= 0 || r->s.pos < r->s.max - view * 1.5f) return;
  r->paging = 1; sb_catalog_page(&r->def, r->skipAt, on_page, (void *)(uintptr_t)(((unsigned)(b - B) << 24) | ((unsigned)i << 8) | (b->gen & 255))); }
/* the person's order of Home's rows (homeLayout, the same rule as the TVs': core/homeslots.c); none saved: the phone's
   own (Continue Watching, Live TV, Upcoming, then the catalogs) */
static unsigned lay_key(void) { const char *l = store_get("homeLayout", ""); unsigned h = 2166136261u; for (; *l; l++) h = (h ^ (unsigned char)*l) * 16777619u; return h ^ (unsigned)live_catalogs(); }
static void home_order(Board *b) { b->ordKey = lay_key(); b->nord = 0; const char *lay = store_get("homeLayout", "");
  if (b == &B[1] || !*lay) { b->ord[b->nord++] = -2; if (b == &B[0] && SB_TASTE_ROW) b->ord[b->nord++] = -6; b->ord[b->nord++] = -5; b->ord[b->nord++] = -4; for (int i = 0; i < b->n; i++) b->ord[b->nord++] = i; return; } /* (For you after Continue Watching: the phone's one new row) */
  static CatalogDef defs[MAXR]; static HomeSlot sl[MAXR + 3]; for (int i = 0; i < b->n; i++) defs[i] = b->rows[i].def;
  int n = home_slots(sl, MAXR + 3, defs, b->n, live_catalogs() > 0), live = 0;
  int fyIn = strstr(lay, "\"fy\"") != NULL; /* (For you: on on the phone unless the order says it is hidden; the TVs keep it off until turned on) */
  for (int i = 0; i < n && b->nord < MAXR + 4; i++) { if (sl[i].kind == 2) live = 1; if (sl[i].hidden && !(sl[i].kind == 4 && !fyIn)) continue; b->ord[b->nord++] = sl[i].kind == 0 ? -2 : sl[i].kind == 1 ? -4 : sl[i].kind == 2 ? -5 : sl[i].kind == 4 ? -6 : sl[i].d; }
  if (!live) { int hid = 0; for (int i = 0; i < n; i++) if (sl[i].kind == 2 && sl[i].hidden) hid = 1; if (!hid && b->nord < MAXR + 4) { if (b->nord > 1) memmove(b->ord + 2, b->ord + 1, sizeof(int) * (size_t)(b->nord - 1)); b->ord[b->nord > 0 ? 1 : 0] = -5; b->nord++; } } } /* (no live catalogs: its row asks for one) */
static unsigned adSig; /* (the addons on when the rows were last made) */
static void home_pump_cats(Board *b, int disc) { /* (#2: pace catalog fetches when 50+ catalogs exist so slowQ is never saturated) */
  int inflight = 0;
  for (int i = 0; i < b->n; i++) if (b->rows[i].asked && !b->rows[i].got && !b->rows[i].retryAt) inflight++;
  for (int i = 0; i < b->n && inflight < 10; i++) {
    if (b->rows[i].asked) continue;
    b->rows[i].asked = 1; inflight++;
    sb_catalog(&b->rows[i].def, got_row, (void *)(uintptr_t)((disc << 24) | (i << 8) | (b->gen & 255)));
  }
}
static void load(Board *b, int disc) { adSig = sb_addons_sig();
  static CatalogDef defs[MAXR]; int n = disc ? /* (static: 128 of them, each with its addon's whole address, too big for the stack) */ sb_disc_defs(defs, MAXR) : sb_home_defs(defs, MAXR);
  live_refresh(0); if (live_catalogs() > 0) { int k = 0; for (int i = 0; i < n; i++) if (!live_type(defs[i].type)) defs[k++] = defs[i]; n = k; } /* the live catalogs: in the Live TV row's All channels, not as rows of posters */
  for (int i = 0; i < b->n; i++) itemlist_clear(&b->rows[i].list); memset(b->rows, 0, sizeof b->rows); b->n = n; b->gen++;
  for (int i = 0; i < n; i++) { b->rows[i].def = defs[i]; b->rows[i].retries = 0; b->rows[i].retryAt = 0; b->rows[i].asked = 0; }
  home_pump_cats(b, disc);
  lib_rows(b); home_order(b); b->fr = -1; (void)disc; F.n = 0; b->loadAt = app_now(); b->waitTold = 0; fprintf(stderr, "[home] %d rows queued (paced)\n", n);
}
static const Item *hero_item(Board *b) { for (int i = 0; i < b->n; i++) if (b->rows[i].list.n > 0 && (b->filter == 0 || !strcmp(b->rows[i].def.type, b->filter == 1 ? "series" : "movie"))) { b->heroRow = i; return &b->rows[i].list.items[0]; } return NULL; }
static const Item *focused_item(void) { Board *b = me(); if (b->fr == -3) return hero_item(b); if (b->fi < 0) return NULL; if (b->fr == -6) { extern const Item *ph_foryou_item(int); return ph_foryou_item(b->fi); } if (b->fr == -5) return ph_live_band_item(b->fi); if (b->fr == -2) return b->fi < b->cw.n ? &b->cw.items[b->fi] : NULL; if (b->fr == -4) return b->fi < b->up.n ? &b->up.items[b->fi] : NULL; if (b->fr >= 0 && b->fr < b->n && b->fi < b->rows[b->fr].list.n) return &b->rows[b->fr].list.items[b->fi]; return NULL; }
static void focus(int r, int i) { Board *b = me(); b->fr = r; b->fi = i; const Item *it = focused_item(); if (it) { accent_tint_fetch(it->id, it->poster, it->logo); ph_logo_ahead(it); } } /* the title's colour is on its way before its page opens */
static void hero_act(int a, int b2) { (void)b2; Board *b = me(); const Item *it = hero_item(b); if (!it) return;
  if (a == 1) { if (!strcmp(it->type, "series")) { DetailParams p; memset(&p, 0, sizeof p); p.it = *it; p.openStreams = 1; app_go(SCR_DETAIL, &p, 0); } else ph_streams_show(it, it->id, NULL); }
  else if (a == 2) { lib_toggle(it); toast(lib_has(it->id) ? T("Added to Library") : T("Removed from Library"), 1600, NULL); app_refresh_boards(); }
  else { b->fr = -3; b->fi = 0; app_open_item(it); } }
static void filter_act(int a, int b2) { (void)b2; Board *b = me(); int nf = b->filter == a ? 0 : a; b->swDir = nf > b->filter ? 1 : -1; b->filter = nf; timer_start(&b->sw, 0.34f); } /* the rows slide in from the chip's side */
/* ---- Liquid Glass Catalog Explorer Sheet (Explore / See all): Type pills + Direct Catalog Rail + Addon Directory + paginated grid ---- */
#define EX_CAT_MAX 128
#define EX_ADD_MAX 32
static struct {
  int open, pickCat, loading, more, paging, skipAt, wide, catScrollSnap;
  unsigned gen;
  char types[16][16]; int nTypes, typeIdx;
  CatalogDef cats[EX_CAT_MAX]; char catAdd[EX_CAT_MAX][64]; int nCats, catIdx;
  char addNames[EX_ADD_MAX][64]; int addCnt[EX_ADD_MAX], nAdd, addIdx;
  ItemList items;
  Scroll v, sType, sCatRail, sAdd, sCatList;
} EX;
static const char *ex_type_label(const char *t) {
  if (!strcmp(t, "movie")) return T("Movies");
  if (!strcmp(t, "series")) return T("Series");
  if (!strcmp(t, "anime")) return T("Anime");
  return t;
}
static int ex_cat_dup(int ci) {
  if (ci < 0 || ci >= EX.nCats) return 0;
  for (int i = 0; i < EX.nCats; i++) if (i != ci && !strcasecmp(EX.cats[i].title, EX.cats[ci].title)) return 1;
  return 0;
}
static void ex_load_grid(void);
static void ex_on_page(ItemList *l, int more, void *ud) {
  if ((unsigned)(uintptr_t)ud != EX.gen) { itemlist_free(l); return; }
  EX.paging = 0;
  if (!l) { EX.more = 0; return; }
  int got = l->n, add = 0;
  taste_hide_list(l);
  Item *g = realloc(EX.items.items, (size_t)(EX.items.n + l->n + 1) * sizeof(Item));
  if (g) {
    EX.items.items = g;
    for (int i = 0; i < l->n; i++) {
      int dup = 0; for (int k = 0; k < EX.items.n && !dup; k++) dup = !strcmp(EX.items.items[k].id, l->items[i].id);
      if (!dup && l->items[i].id[0]) { EX.items.items[EX.items.n++] = l->items[i]; add++; }
    }
  }
  EX.skipAt += got;
  if (!got || !add || !more || EX.items.n >= 240) EX.more = 0;
  itemlist_free(l);
}
static void ex_on_grid(ItemList *l, int cached, void *ud) {
  (void)cached;
  if ((unsigned)(uintptr_t)ud != EX.gen) { itemlist_free(l); return; }
  EX.loading = 0;
  itemlist_clear(&EX.items);
  if (!l) { EX.more = 0; return; }
  taste_hide_list(l);
  EX.items = *l; free(l);
  EX.skipAt = EX.items.total > EX.items.n ? EX.items.total : EX.items.n;
  EX.more = (EX.catIdx >= 0 && EX.catIdx < EX.nCats && EX.cats[EX.catIdx].skip && EX.items.n > 0);
  int ln = 0; for (int i = 0; i < EX.items.n; i++) if (EX.items.items[i].shape == 1) ln++;
  if (EX.items.n > 0 && ln * 2 > EX.items.n) EX.wide = 1;
}
static void ex_rebuild_addons(void) {
  EX.nAdd = 0; EX.addIdx = 0;
  snprintf(EX.addNames[0], sizeof EX.addNames[0], "%s", T("All addons")); EX.addCnt[0] = EX.nCats; EX.nAdd = 1;
  for (int i = 0; i < EX.nCats; i++) {
    if (!EX.catAdd[i][0]) continue;
    int f = -1; for (int j = 1; j < EX.nAdd; j++) if (!strcmp(EX.addNames[j], EX.catAdd[i])) { f = j; break; }
    if (f >= 0) EX.addCnt[f]++;
    else if (EX.nAdd < EX_ADD_MAX) { snprintf(EX.addNames[EX.nAdd], sizeof EX.addNames[0], "%s", EX.catAdd[i]); EX.addCnt[EX.nAdd] = 1; EX.nAdd++; }
  }
}
static void ex_save_pref(void) {
  if (EX.typeIdx >= 0 && EX.typeIdx < EX.nTypes) store_set("discType", EX.types[EX.typeIdx]);
  if (EX.catIdx >= 0 && EX.catIdx < EX.nCats) {
    char ck[192]; snprintf(ck, sizeof ck, "%s|%s", EX.cats[EX.catIdx].title, EX.catAdd[EX.catIdx]);
    store_set("discCatKey", ck);
  }
}
static void ex_load_grid(void) {
  EX.gen++; itemlist_clear(&EX.items); memset(&EX.v, 0, sizeof EX.v);
  EX.loading = 1; EX.more = 0; EX.paging = 0; EX.skipAt = 0; EX.wide = 0;
  if (EX.catIdx < 0 || EX.catIdx >= EX.nCats) { EX.loading = 0; return; }
  const CatalogDef *d = &EX.cats[EX.catIdx];
  EX.wide = sb_disc_cat_shape(d) == 1;
  ex_save_pref();
  sb_catalog_url(d->url, d->type, 100, ex_on_grid, (void *)(uintptr_t)EX.gen);
}
static void ex_select_type(int ti, int restoreCat, const char *preferCatTitle) {
  if (ti < 0 || ti >= EX.nTypes) ti = 0;
  EX.typeIdx = ti;
  EX.nCats = sb_disc_cats(EX.types[ti], EX.cats, EX.catAdd, EX_CAT_MAX);
  EX.catIdx = 0;
  memset(&EX.sCatRail, 0, sizeof EX.sCatRail);
  if (preferCatTitle && *preferCatTitle) {
    for (int i = 0; i < EX.nCats; i++) {
      if (!strcasecmp(EX.cats[i].title, preferCatTitle)) { EX.catIdx = i; break; }
    }
  } else if (restoreCat) {
    const char *ck = store_get("discCatKey", "");
    if (ck[0]) for (int i = 0; i < EX.nCats; i++) {
      char buf[192]; snprintf(buf, sizeof buf, "%s|%s", EX.cats[i].title, EX.catAdd[i]);
      if (!strcmp(buf, ck)) { EX.catIdx = i; break; }
    }
  }
  EX.catScrollSnap = 1;
  ex_rebuild_addons();
  ex_load_grid();
}
static void ex_type_act(int i, int b2) { (void)b2; if (i == EX.typeIdx) return; pplat_haptic_k(HK_TICK, 0.5f); EX.pickCat = 0; ex_select_type(i, 0, NULL); }
static void ex_cat_toggle(int a, int b2) { (void)a; (void)b2; pplat_haptic_k(HK_TICK, 0.5f); EX.pickCat = !EX.pickCat; memset(&EX.sCatList, 0, sizeof EX.sCatList); }
static void ex_add_act(int i, int b2) { (void)b2; if (i >= 0 && i < EX.nAdd) { pplat_haptic_k(HK_TICK, 0.4f); EX.addIdx = i; memset(&EX.sCatList, 0, sizeof EX.sCatList); } }
static void ex_cat_pick(int i, int b2) { (void)b2; if (i < 0 || i >= EX.nCats) return; int wasPick = EX.pickCat; EX.pickCat = 0; if (i == EX.catIdx && !wasPick) return; pplat_haptic_k(HK_PICK, 0.6f); EX.catIdx = i; if (wasPick) EX.catScrollSnap = 1; ex_load_grid(); }
static void ex_retry_act(int a, int b2) { (void)a; (void)b2; pplat_haptic_k(HK_TICK, 0.5f); ex_load_grid(); }
static void ex_item_act(int tag, int i) {
  (void)tag; if (i < 0 || i >= EX.items.n) return;
  Item it = EX.items.items[i];
  ph_sheet_close();
  app_open_item(&it);
}
static void ex_close_act(int a, int b2) { (void)a; (void)b2; if (EX.pickCat) { EX.pickCat = 0; return; } ph_sheet_close(); }
static void ex_draw(float a) {
  float h = SB_H * 0.90f, y0 = sheet_panel(h, a), cw = SB_W - 2 * PAD;
  float y = y0 + 38;
  /* Header: Title + Catalog Directory button or Back */
  const char *hdr = EX.pickCat ? T("Catalogs") : T("Explore");
  text_draw(hdr, SB_W / 2, y, F_H2, 800, TXT, -0.3f, cw - 240, ALIGN_CENTER);
  if (EX.pickCat) {
    float bw = text_width(T("Back"), F_SMALL, 700, 0) + 34;
    gfx_rrect(PAD, y - 4, bw, 50, 25, WHITE_A(16)); gfx_ring(PAD, y - 4, bw, 50, 25, 1, WHITE_A(34));
    text_draw(T("Back"), PAD + bw * 0.5f, y + 21 - text_line_height(F_SMALL) * 0.5f, F_SMALL, 700, TXT, 0, 0, ALIGN_CENTER);
    hit_act(PAD, y - 4, bw, 50, ex_close_act, 0, 0);
  } else if (EX.nCats > 1) {
    char db[64]; snprintf(db, sizeof db, "%s (%d)", T("Catalogs"), EX.nCats);
    float dw = text_width(db, F_SMALL - 1, 700, 0) + 46, dx = SB_W - PAD - dw, dy = y - 4;
    float pk = press_k(dx, dy, dw, 50);
    gfx_rrect(dx, dy, dw, 50, 25, pk > 0 ? WHITE_A(26) : WHITE_A(14));
    gfx_ring(dx, dy, dw, 50, 25, 1, WHITE_A(32));
    text_draw(db, dx + 18, dy + 25 - text_line_height(F_SMALL - 1) * 0.5f, F_SMALL - 1, 700, TXT, 0, 0, ALIGN_START);
    icon_draw("ph_chev", dx + dw - 30, dy + 13, 24, WHITE_A(170));
    hit_act(dx - 6, dy - 6, dw + 12, 62, ex_cat_toggle, 0, 0);
  }
  y += 66;
  /* Row 1: Type chips (All installed manifest types: Movies, Series, Anime, etc.) */
  if (EX.nTypes > 1) {
    float tx = PAD - EX.sType.pos, chH = 54;
    gfx_clip_push(0, y - 4, SB_W, chH + 8);
    float totalW = 0;
    for (int i = 0; i < EX.nTypes; i++) {
      float w = chip(tx, y, ex_type_label(EX.types[i]), i == EX.typeIdx, ex_type_act, i, 0);
      tx += w + 12; totalW += w + 12;
    }
    gfx_clip_pop();
    EX.sType.max = totalW - 12 + 2 * PAD - SB_W; if (EX.sType.max < 0) EX.sType.max = 0;
    scroll_tick(&EX.sType); ph_drag(0, y - 4, SB_W, chH + 8, &EX.sType, 0);
    y += chH + 14;
  }
  /* Catalog Directory Sub-View (Addon filter chips + scrollable catalog list) */
  if (EX.pickCat) {
    if (EX.nAdd > 2) {
      float ax = PAD - EX.sAdd.pos, chH = 52, totA = 0;
      gfx_clip_push(0, y - 4, SB_W, chH + 8);
      for (int i = 0; i < EX.nAdd; i++) {
        char ab[96];
        if (i == 0) snprintf(ab, sizeof ab, "%s (%d)", EX.addNames[0], EX.addCnt[0]);
        else snprintf(ab, sizeof ab, "%s \xc2\xb7 %d", EX.addNames[i], EX.addCnt[i]);
        float w = chip(ax, y, ab, i == EX.addIdx, ex_add_act, i, 0);
        ax += w + 10; totA += w + 10;
      }
      gfx_clip_pop();
      EX.sAdd.max = totA - 10 + 2 * PAD - SB_W; if (EX.sAdd.max < 0) EX.sAdd.max = 0;
      scroll_tick(&EX.sAdd); ph_drag(0, y - 4, SB_W, chH + 8, &EX.sAdd, 0);
      y += chH + 16;
    }
    float listTop = y, listH = (y0 + h - INS_B - 16) - listTop; if (listH < 160) listH = 160;
    float rowH = 104;
    int vis[EX_CAT_MAX], nvis = 0;
    for (int i = 0; i < EX.nCats; i++) {
      if (EX.addIdx == 0 || !strcmp(EX.catAdd[i], EX.addNames[EX.addIdx])) vis[nvis++] = i;
    }
    EX.sCatList.max = nvis * rowH - listH + 24; if (EX.sCatList.max < 0) EX.sCatList.max = 0;
    scroll_tick(&EX.sCatList); ph_drag(0, listTop, SB_W, listH, &EX.sCatList, 1);
    gfx_clip_push(0, listTop, SB_W, listH);
    gfx_rrect(PAD, listTop - EX.sCatList.pos, cw, nvis * rowH, 26, WHITE_A(10));
    gfx_ring(PAD, listTop - EX.sCatList.pos, cw, nvis * rowH, 26, 1, WHITE_A(18));
    for (int k = 0; k < nvis; k++) {
      int ci = vis[k];
      float ry = listTop + k * rowH - EX.sCatList.pos;
      if (ry + rowH < listTop - 10 || ry > listTop + listH + 10) continue;
      int on = ci == EX.catIdx;
      float pk = press_k(PAD, ry, cw, rowH);
      if (pk > 0) gfx_rrect(PAD, ry, cw, rowH, k == 0 || k == nvis - 1 ? 26 : 0, WHITE_A((int)(20 * pk)));
      if (k) gfx_rect(PAD + 26, ry, cw - 52, 1, WHITE_A(14));
      text_draw(EX.cats[ci].title, PAD + 26, ry + (EX.catAdd[ci][0] ? 18 : 34), F_BODY, on ? 800 : 600, on ? ACC2 : TXT, 0, cw - 110, ALIGN_START);
      if (EX.catAdd[ci][0]) text_draw(EX.catAdd[ci], PAD + 26, ry + 58, F_SMALL - 2, 500, TXT3, 0, cw - 110, ALIGN_START);
      if (on) icon_draw("ph_check", PAD + cw - 62, ry + rowH * 0.5f - 18, 36, ACC2);
      hit_act(PAD, ry, cw, rowH, ex_cat_pick, ci, 0);
    }
    gfx_clip_pop();
    return;
  }
  /* Row 2: Direct Horizontal Liquid Glass Catalog Rail (one-tap switch across all catalogs) */
  if (EX.nCats > 0) {
    float pillH = 60, gap = 12;
    float pX[EX_CAT_MAX], pW[EX_CAT_MAX];
    char lbls[EX_CAT_MAX][128];
    float curX = 0;
    for (int i = 0; i < EX.nCats; i++) {
      if (ex_cat_dup(i) && EX.catAdd[i][0]) snprintf(lbls[i], sizeof lbls[i], "%s \xc2\xb7 %s", EX.cats[i].title, EX.catAdd[i]);
      else snprintf(lbls[i], sizeof lbls[i], "%s", EX.cats[i].title);
      int on = (i == EX.catIdx);
      float tw = text_width(lbls[i], F_SMALL, on ? 700 : 600, 0);
      if (tw > SB_W * 0.58f) tw = SB_W * 0.58f;
      pX[i] = curX;
      pW[i] = tw + (on ? 54.0f : 40.0f);
      curX += pW[i] + gap;
    }
    EX.sCatRail.max = curX - gap + 2 * PAD - SB_W; if (EX.sCatRail.max < 0) EX.sCatRail.max = 0;
    if (EX.catScrollSnap && EX.catIdx >= 0 && EX.catIdx < EX.nCats) {
      float want = pX[EX.catIdx] + pW[EX.catIdx] * 0.5f + PAD - SB_W * 0.5f;
      if (want < 0) want = 0;
      if (want > EX.sCatRail.max) want = EX.sCatRail.max;
      EX.sCatRail.pos = want;
      EX.sCatRail.vel = 0;
      EX.catScrollSnap = 0;
    }
    scroll_tick(&EX.sCatRail); ph_drag(0, y - 4, SB_W, pillH + 8, &EX.sCatRail, 0);
    gfx_clip_push(0, y - 4, SB_W, pillH + 8);
    for (int i = 0; i < EX.nCats; i++) {
      float rx = PAD + pX[i] - EX.sCatRail.pos, rw = pW[i];
      if (rx + rw < -16 || rx > SB_W + 16) continue;
      int on = (i == EX.catIdx);
      float pk = press_k(rx, y, rw, pillH);
      uint32_t bg = on ? col_alpha(ACC, 0.24f + 0.08f * pk) : WHITE_A(pk > 0 ? 24 : 12);
      uint32_t bd = on ? col_alpha(ACC2, 0.72f) : WHITE_A(26);
      gfx_rrect(rx, y, rw, pillH, pillH * 0.5f, bg);
      gfx_ring(rx, y, rw, pillH, pillH * 0.5f, on ? 1.5f : 1.0f, bd);
      float tx = rx + 20;
      if (on) {
        gfx_rrect(rx + 18, y + pillH * 0.5f - 4.5f, 9, 9, 4.5f, ACC2);
        tx = rx + 35;
      }
      text_draw(lbls[i], tx, y + pillH * 0.5f - text_line_height(F_SMALL) * 0.5f, F_SMALL, on ? 700 : 600, on ? TXT : TXT2, 0, rw - (tx - rx) - 16, ALIGN_START);
      hit_act(rx, y, rw, pillH, ex_cat_pick, i, 0);
    }
    gfx_clip_pop();
    y += pillH + 14;
    /* Subtle active catalog metadata strip: Addon source on left, loaded title count on right */
    if (EX.catIdx >= 0 && EX.catIdx < EX.nCats) {
      const char *aname = EX.catAdd[EX.catIdx];
      char meta[192];
      if (aname[0]) snprintf(meta, sizeof meta, "%s  \xc2\xb7  %s", EX.cats[EX.catIdx].title, aname);
      else snprintf(meta, sizeof meta, "%s", EX.cats[EX.catIdx].title);
      text_draw(meta, PAD + 4, y, F_TINY + 2, 600, TXT3, 0, cw - 110, ALIGN_START);
      if (EX.items.n > 0) {
        char nb[32]; snprintf(nb, sizeof nb, "%d", EX.items.n);
        text_draw(nb, SB_W - PAD - 4, y, F_TINY + 2, 700, TXT3, 0, 0, ALIGN_END);
      }
      y += 34;
    }
  }
  /* Body: Full-Height Paginated Poster / Landscape Grid */
  float gridTop = y, gridH = (y0 + h - INS_B - 12) - gridTop; if (gridH < 200) gridH = 200;
  gfx_clip_push(0, gridTop, SB_W, gridH);
  if (EX.loading && EX.items.n == 0) {
    static XLine xl, xlf; static WlSlot ws;
    float cy = gridTop + gridH * 0.42f; const char *flv = "";
    spinner(SB_W * 0.5f, cy, 24);
    const char *msg = xline_wait2(&ws, EX.gen, T("Loading catalog\xe2\x80\xa6"), 1, WL_FIND, WL_ACT_NONE, 0, &flv);
    xline_draw(&xl, msg, SB_W * 0.5f, cy + 46, F_SMALL + 2, TXT2, SB_W - 2 * PAD, ALIGN_CENTER);
    xline_draw(&xlf, flv ? flv : "", SB_W * 0.5f, cy + 46 + text_line_height(F_SMALL + 2) + 4, F_TINY + 1, TXT3, SB_W - 2 * PAD, ALIGN_CENTER);
  } else if (!EX.loading && EX.items.n == 0) {
    text_draw(T("No titles in this catalog"), SB_W * 0.5f, gridTop + gridH * 0.36f, F_BODY, 700, TXT, 0, cw, ALIGN_CENTER);
    button(SB_W * 0.5f - 130, gridTop + gridH * 0.36f + 64, 260, 72, NULL, T("Retry"), 1, ex_retry_act, 0, 0);
  } else {
    float contentH = 0, featH = 0;
    /* Featured catalog highlight card at top of Explore with top 3-4 starring actors */
    { const Item *fi = &EX.items.items[0];
      const cJSON *fm = sb_meta_cached(fi->type, fi->id);
      char fcast[180]; home_cast_line(fi, fm, fcast, sizeof fcast);
      float fy = gridTop - EX.v.pos, fh = 186.0f;
      if (fy + fh >= gridTop - 16 && fy <= gridTop + gridH + 16) {
        float pk = press_k(PAD, fy, cw, fh);
        gfx_rrect(PAD, fy, cw, fh, 22, WHITE_A(pk > 0 ? 22 : 12));
        gfx_rrect_v(PAD, fy, cw, fh * 0.5f, 22, WHITE_A(12), WHITE_A(0));
        gfx_ring(PAD, fy, cw, fh, 22, 1.0f, WHITE_A(28));
        float pw = 104, ph = 156, px = PAD + 15, py = fy + 15;
        char pu[512]; sb_poster_of(fi, pu, sizeof pu);
        GLuint pt = pu[0] ? img_get_shaped(pu, (int)pw, (int)ph, 12, 0) : 0;
        if (!pt || !ph_picture(pt, px, py, pw, ph, 12, WHITE_A(255))) ph_box(px, py, pw, ph, 12);
        gfx_ring(px, py, pw, ph, 12, 1.0f, WHITE_A(36));
        float tx = px + pw + 18, tw = cw - (tx - PAD) - 18, ty = py + 2;
        text_draw(fi->name, tx, ty, F_BODY + 2, 700, TXT, -0.2f, tw, ALIGN_START); ty += text_line_height(F_BODY + 2) + 4;
        if (fi->metaLine[0]) { text_draw(fi->metaLine, tx, ty, F_TINY + 1, 500, TXT2, 0, tw, ALIGN_START); ty += text_line_height(F_TINY + 1) + 6; }
        if (fcast[0]) {
          char cl[240]; snprintf(cl, sizeof cl, "%s: %s", T("Starring"), fcast);
          text_draw_wrapped(cl, tx, ty, tw, 2, F_TINY + 1, 500, WHITE_A(212), 0, ALIGN_START, 26);
        } else if (fi->description[0]) {
          text_draw_wrapped(fi->description, tx, ty, tw, 2, F_TINY + 1, 400, TXT2, 0, ALIGN_START, 26);
        }
        hit_act(PAD, fy, cw, fh, ex_item_act, 0, 0);
      }
      featH = fh + 18.0f;
    }
    if (EX.wide) {
      int cols = SB_W >= 1050 ? 3 : 2;
      float gap = 14, ww = (cw - gap * (cols - 1)) / (float)cols, wh = ww * 9.0f / 16.0f;
      for (int i = 0; i < EX.items.n; i++) {
        float ix = PAD + (i % cols) * (ww + gap), iy = gridTop + featH + (i / cols) * (wh + gap) - EX.v.pos;
        if (iy + wh < gridTop - 10 || iy > gridTop + gridH + 10) continue;
        card_at(&EX.items.items[i], ix, iy, ww, wh, 1, 1, lift_key(&EX.items, i), ph_pressed(ix, iy, ww, wh));
        hit_act(ix, iy, ww, wh, ex_item_act, 0, i);
      }
      contentH = featH + ((EX.items.n + cols - 1) / cols) * (wh + gap);
    } else {
      contentH = featH + poster_grid(&EX.items, gridTop + featH - EX.v.pos, ex_item_act, 0, -1);
    }
    if (EX.paging) { spinner(SB_W * 0.5f, gridTop + contentH - EX.v.pos + 36, 18); contentH += 76; }
    EX.v.max = contentH - gridH + 32; if (EX.v.max < 0) EX.v.max = 0;
    scroll_tick(&EX.v); ph_drag(0, gridTop, SB_W, gridH, &EX.v, 1);
    if (EX.more && !EX.paging && EX.v.max > 0 && EX.v.pos > EX.v.max - 360 && EX.catIdx >= 0 && EX.catIdx < EX.nCats) {
      EX.paging = 1;
      sb_catalog_page(&EX.cats[EX.catIdx], EX.skipAt, ex_on_page, (void *)(uintptr_t)EX.gen);
    }
  }
  gfx_clip_pop();
}
static int ex_key(int k) { if (k == K_BACK && EX.pickCat) { EX.pickCat = 0; return 1; } return 0; }
static void ex_on_close(void) { EX.open = 0; EX.pickCat = 0; }
static const PhSheet exSheet = { ex_draw, ex_key, ex_on_close, 1120.0f, NULL };
static void explore_open(const char *preferType, const char *preferCatTitle) {
  EX.nTypes = sb_disc_types(EX.types, 16);
  if (EX.nTypes <= 0) return;
  EX.pickCat = 0; EX.open = 1;
  memset(&EX.sType, 0, sizeof EX.sType); memset(&EX.sAdd, 0, sizeof EX.sAdd);
  int ti = 0;
  const char *wantT = (preferType && *preferType) ? preferType : store_get("discType", "");
  if (wantT[0]) for (int i = 0; i < EX.nTypes; i++) if (!strcmp(EX.types[i], wantT)) { ti = i; break; }
  ex_select_type(ti, !(preferCatTitle && *preferCatTitle), preferCatTitle);
  ph_sheet_open(&exSheet);
}
static void explore_row_act(int rowIdx, int b2) {
  (void)b2; Board *b = me();
  if (rowIdx < 0 || rowIdx >= b->n) return;
  pplat_haptic_k(HK_TICK, 0.5f);
  explore_open(b->rows[rowIdx].def.type, b->rows[rowIdx].def.title);
}
static void cats_act(int a, int b2) {
  (void)a; (void)b2; Board *b = me();
  const char *pt = b->filter == 1 ? "series" : b->filter == 2 ? "movie" : NULL;
  explore_open(pt, NULL);
}
static int fAll; /* (Series or Movies chosen: an "All" chip first, back to everything) */
static void filter_set(int i, int b2) { (void)b2; Board *b = me(); int nf = fAll ? i : i + 1; if (nf == b->filter) return; b->swDir = nf > b->filter ? 1 : -1; b->filter = nf; timer_start(&b->sw, 0.34f); }
static void ctx_act(int i, int b2) { Board *b = me(); int cats = b->n ? 1 : 0; if (fAll) { if (i == 0) { filter_set(0, b2); return; } i--; }
  if (i == 0 || i == 1) { filter_act(i + 1, b2); return; }
  int j = i - 2; if (cats && j == 0) { cats_act(0, 0); return; } if (ai_enabled() && j == cats) { ph_ai_show(); return; } }

static void enter(const void *params) { (void)params; Board *b = me(); bg_clear(); if (!b->n || b->lib != lib_version() || (adSig && sb_addons_sig() != adSig)) load(b, 0); /* (made with other addons on: a switch or a toggle while away, its catalogs asked again) */ else lib_rows(b); { extern int app_entered_by_swipe; if (app_entered_by_swipe) b->in.on = 0; else timer_start(&b->in, 0.4f); } } /* swiped back to: already in place */
static void leave(void) {}
static void tick(float dt) { (void)dt; { double now = app_now(); for (int k = 0; k < 2; k++) { Board *bb = &B[k]; home_pump_cats(bb, k); for (int i = 0; i < bb->n; i++) { HRow *r = &bb->rows[i]; if (r->retryAt > 0 && now >= r->retryAt) { r->retryAt = 0; r->asked = 1; sb_catalog(&r->def, got_row, (void *)(uintptr_t)((k << 24) | (i << 8) | (bb->gen & 255))); } } } } Board *b = me(); if (!b->waitTold && b->loadAt > 0 && app_now() - b->loadAt > 30) { b->waitTold = 1; int w = 0; char names[400] = ""; size_t k = 0; for (int i = 0; i < b->n; i++) if (!b->rows[i].got) { w++; if (k + 60 < sizeof names) k += (size_t)snprintf(names + k, sizeof names - k, "%s%s", k ? ", " : "", b->rows[i].def.title); } if (w) fprintf(stderr, "[home] after 30 s, %d of %d rows still unanswered: %s\n", w, b->n, names); } /* (a row that never answers: which) */ timer_tick(&b->sw, dt); if (b->lib != lib_version()) lib_rows(b); timer_tick(&b->in, dt); }
static void face_act(int a, int b) { (void)a; (void)b; pplat_haptic_k(HK_TICK, 0.5f); whos_open(0); }
static void draw(void) {
  Board *b = me(); int disc = 1; float in = ease_apply(EASE_OUT, timer_x(&b->in));
  b->v.stopTop = 1; ph_drag(0, 0, SB_W, SB_H - INS_B - BAR_H, &b->v, 1); scroll_tick(&b->v); /* (never pulled down past its top: nothing is there) */
  /* Home: the cover of one title across the top (under the status bar), its logo, its genres, Play and My List on it;
     Discover: its rows from the top. No wordmark: the page is the content. */
  float y = -b->v.pos; if (disc) gfx_rect(0, 0, SB_W, SB_H, disc_page()); /* the page in the shown title's colour */
  { static Tween allT; static int seen; if (!seen) { seen = 1; tween_set(&allT, b->filter != 0); } /* the All chip: grows in beside Series when one is chosen, shrinks away (lit, as chosen) when All is */
    tween_to(&allT, b->filter != 0 ? 1 : 0, 0.3f, EASE_WEB); tween_tick(&allT, phDt);
    fAll = b->filter != 0 || allT.v > 0.01f; ctx_row(ctx_act); if (fAll) ctx_add_k(T("All"), b->filter == 0, allT.v); }
  ctx_add(T("Series"), b->filter == 1); ctx_add(T("Movies"), b->filter == 2); if (b->n) ctx_add(T("Explore"), 0); if (ai_enabled()) ctx_add(T("Mood"), 0); ctx_slide(filter_set, fAll ? 3 : 2); ctx_scrolled(b->v.pos);
  const Item *hi = disc ? NULL : hero_item(b);
  if (!disc) {
    float hh = SB_W * 0.86f + INS_T; char buf[600];
    const cJSON *hm = hi ? sb_meta_cached(hi->type, hi->id) : NULL; Item full; if (hm) { sb_fill_item(&full, hm, hi->type); if (!full.poster[0]) snprintf(full.poster, sizeof full.poster, "%s", hi->poster); } else if (hi) full = *hi;
    const char *bg = hi ? sb_bg_mid(&full, buf, sizeof buf) : NULL; GLuint t = bg && *bg ? img_get_shaped(bg, (int)SB_W, (int)hh, 0, 1) : 0;
    float py = y < 0 ? y * 0.5f : y; /* the cover moves at half the speed */
    /* as the page goes up, the cover dims, darkens at its edges and draws back a little; it fades in when it arrives */
    float gone = clampf(b->v.pos / (hh * 0.8f), 0, 1); static GLuint lastT; static Tween heroIn; if (t && t != lastT) { lastT = t; tween_set(&heroIn, 0); tween_to(&heroIn, 1, 0.6f, EASE_OUT); } tween_tick(&heroIn, phDt);
    float zs = 1.06f - 0.06f * ease_apply(EASE_OUT, heroIn.v) + 0.05f * gone; gfx_scale_push(zs, zs, SB_W / 2, py + hh * 0.45f);
    if (!t || !ph_picture(t, 0, py, SB_W, hh, 0, WHITE_A((int)(255 * heroIn.v * (1 - 0.85f * gone))))) ph_box(0, py, SB_W, hh, 0);
    gfx_scale_pop();
    if (gone > 0) { uint32_t pg = PAGE | 0xff000000u; float e = SB_W * 0.35f; /* the vignette closes in from the sides as it goes */
      gfx_rrect_h(0, py, e, hh, 0, col_alpha(pg, 0.9f * gone), col_alpha(pg, 0)); gfx_rrect_h(SB_W - e, py, e, hh, 0, col_alpha(pg, 0), col_alpha(pg, 0.9f * gone)); gfx_rect(0, py, SB_W, hh, col_alpha(pg, 0.45f * gone)); }
    if (hi) hit_add(0, y, SB_W, hh - 150, focus, NULL, -3, 0);
    gfx_rrect_v(0, py, SB_W, INS_T + 90, 0, BLACK_A(110), BLACK_A(0));
    gfx_rrect_v(0, y + hh * 0.38f, SB_W, hh * 0.62f + 2, 0, col_alpha(PAGE | 0xff000000u, 0), PAGE | 0xff000000u);
    float ly = y + hh - 250; char lb[600]; const char *logo = hi ? sb_logo_of(&full, lb, sizeof lb) : NULL; float lw = SB_W * 0.62f, lh = 120, asp = 0;
    GLuint lt = logo && *logo ? img_get(logo, (int)lw, (int)lh, &asp) : 0;
    if (lt && asp > 0) { float w = lw, h = w / asp; if (h > lh) { h = lh; w = h * asp; } gfx_image(lt, SB_W / 2 - w / 2, ly + lh - h, w, h, 0, WHITE_A(255), 0, 0, 1, 1); }
    else if (hi) text_draw_wrapped(hi->name, SB_W / 2, ly + 20, SB_W - 2 * PAD, 2, F_H1, 800, TXT, -0.6f, ALIGN_CENTER, 54);
    if (hi) { char g[200] = ""; const cJSON *gg; int k = 0; cJSON_ArrayForEach(gg, js_arr(hm, "genres")) if (cJSON_IsString(gg) && k < 3) { size_t l = strlen(g); snprintf(g + l, sizeof g - l, "%s%s", k ? "  \xc2\xb7  " : "", gg->valuestring); k++; }
      if (g[0]) text_draw(g, SB_W / 2, ly + lh + 12, F_SMALL, 600, WHITE_A(200), 0.2f, SB_W - 2 * PAD, ALIGN_CENTER); }
    float by = y + hh - 88, bw = (SB_W - 2 * PAD - 16) / 2;
    button(PAD, by, bw, 76, "play", T("Play"), 2, hero_act, 1, 0); button(PAD + bw + 16, by, bw, 76, hi && lib_has(hi->id) ? "ph_lib" : "ph_plus", T("My List"), 0, hero_act, 2, 0);
    y += hh + 30; }
  else { int ready = 0, total = 0; for (int i = 0; i < b->n; i++) { total++; ready += b->rows[i].got; }
    { static int fWas; if (fWas != b->filter) { fWas = b->filter; feat_switch(); } } /* (another choice: the spotlight's titles taken again, of that kind) */
    if (!F.n && (ready >= 2 || (total && ready == total))) feat_from_rows(b); y += feat_draw(y) + 24; } /* the spotlight across the top, from the first rows that came */
  float sk = b->sw.on ? ease_apply(EASE_OUT, timer_x(&b->sw)) : 1; gfx_opacity_push((0.3f + 0.7f * in) * (0.2f + 0.8f * sk)); gfx_offset_push(110 * b->swDir * (1 - sk), 0);
  if (b == &B[0]) y += home_handoff_draw(y);
  if (b->ordKey != lay_key()) home_order(b); /* (the order changed: Settings, another device, a switch of profile) */
  int waiting = 0;
  for (int oi = 0; oi < b->nord; oi++) { int o = b->ord[oi];
    if (o == -2) { /* Continue Watching, always: with Series or Films picked, only that kind */
      static ItemList cwF; static int fKey = -1, fN = -1; static const Item *fP;
      if (fKey != b->filter || fN != b->cw.n || fP != b->cw.items) { fKey = b->filter; fN = b->cw.n; fP = b->cw.items; itemlist_clear(&cwF); cwF.items = calloc(b->cw.n ? b->cw.n : 1, sizeof(Item)); cwF.n = 0;
        for (int i = 0; i < b->cw.n; i++) if (b->filter == 0 || !strcmp(b->cw.items[i].type, b->filter == 1 ? "series" : "movie")) cwF.items[cwF.n++] = b->cw.items[i]; }
      { static float cwK = -1; if (cwF.n > 0) b->lastY[0] = y + b->v.pos; y += row_draw_k(T("Continue Watching"), b->filter ? &cwF : &b->cw, 1, y, &b->cws, -2, focus, b->fr == -2 ? b->fi : -1, &cwK); } continue; }
    if (o == -6) { extern float ph_foryou_row(float, HitFn, int, int, int); if (b == &B[0] && SB_TASTE_ROW) y += ph_foryou_row(y, focus, -6, b->fr == -6 ? b->fi : -1, b->filter); continue; } /* For you: Taste's picks for now */
    if (o == -5) { static Scroll lvS; if (!b->filter) y += ph_live_row(y, &lvS, -5, focus, b->fr == -5 ? b->fi : -1); continue; } /* a live addon on: its channels, All channels first */
    if (o == -4) { static float upK = -1; if (b->filter != 2) y += row_draw_k(T("Upcoming episodes"), &b->up, 1, y, &b->ups, -4, focus, b->fr == -4 ? b->fi : -1, &upK); continue; } /* the library's series airing in the next two weeks */
    if (o < 0 || o >= b->n) continue; int i = o; HRow *r = &b->rows[i]; b->lastY[i + 2] = y + b->v.pos - INS_T - 20;
    if (b->filter && strcmp(r->def.type, b->filter == 1 ? "series" : "movie")) continue;
    if (!r->got) { waiting++; continue; }
    char t[200]; snprintf(t, sizeof t, "%s", T(r->def.title)); float ry0 = y;
    y += row_draw(t, &r->list, 0, y, &r->s, i, focus, b->fr == i ? b->fi : -1); row_more(b, i);
    if (r->list.n > 0 && ry0 > -40 && ry0 < SB_H - 40) {
      const char *sa = T("See all"); float sw = text_width(sa, F_SMALL - 1, 700, 0) + 46, sx = SB_W - PAD - sw, sy = ry0 + 4;
      gfx_rrect(sx, sy, sw, 40, 20, WHITE_A(14)); gfx_ring(sx, sy, sw, 40, 20, 1, WHITE_A(28));
      text_draw(sa, sx + 16, sy + 20 - text_line_height(F_SMALL - 1) * 0.5f, F_SMALL - 1, 700, ACC2, 0, 0, ALIGN_START);
      icon_draw("ph_chev", sx + sw - 28, sy + 9, 22, ACC2);
      hit_act(sx - 8, sy - 6, sw + 16, 52, explore_row_act, i, 0);
    } }
  gfx_offset_pop();
  if (waiting) for (int k = 0; k < 2 && y < SB_H; k++) { ph_text(PAD, y + 10, 260, 1, F_H2 - 2, 40, ALIGN_START); for (int c = 0; c < 4; c++) ph_box(PAD + c * (POSTER_W + 14), y + 52, POSTER_W, POSTER_H, 14); y += 52 + POSTER_H + 36; }
  gfx_opacity_pop();
  b->v.max = y + b->v.pos - (SB_H - INS_B - BAR_H - ctx_room()) + 24;
  /* who is watching: their face at the top right, on the picture (it scrolls with it); a tap: Who's watching */
  if (0 && SCR == SCR_HOME && profiles_on()) { /* (now on the bar's profile button) */ const Profile *p = profiles_get(profiles_active()); float d = 64, cx = SB_W - PAD - d / 2, cy = -b->v.pos + INS_T + 52, pk = press_k(cx - d / 2 - 12, cy - d / 2 - 12, d + 24, d + 24), sc = 1 - 0.08f * pk;
    if (p && cy > -d) { gfx_scale_push(sc, sc, cx, cy); gfx_shadow(cx - d / 2, cy - d / 2 + 4, d, d, d / 2, 18, BLACK_A(110)); face_draw(p->seed, p->pal, cx, cy, d, NULL, 1); gfx_ring(cx - d / 2, cy - d / 2, d, d, d / 2, 2, WHITE_A(70)); gfx_scale_pop();
      hit_act(cx - d / 2 - 12, cy - d / 2 - 12, d + 24, d + 24, face_act, 0, 0); } }
  /* the top: a shade under the status bar once the page has moved; Discover's name */
  float hk = b->v.pos > 120 ? 1 : b->v.pos / 120; hk = hk * hk * (3 - 2 * hk); gfx_rrect_v(0, 0, SB_W, INS_T + 30, 0, BLACK_A((int)(60 * hk)), BLACK_A(0)); /* (no blur on top: nothing there needs glass; a faint shade behind the clock) */
}
static int key(int k) { Board *b = me();
  if (k == K_OK) { const Item *it = focused_item(); if (it) { if (b->fr == -6) { extern void ph_foryou_opened(int); ph_foryou_opened(b->fi); } app_open_item(it); } return 1; }
  if (k == K_CH_UP) { scroll_top(&b->v); return 1; }
  if (k == K_BACK) { if (b->v.pos > 20) { scroll_top(&b->v); return 1; } return 0; }
  return 0;
}
static const Item *focused(void) { return focused_item(); }
static int origin(float *x, float *y) { *x = SB_W / 2; *y = SB_H / 2; return 0; }
Screen phHome = { enter, leave, key, tick, draw, focused, NULL, NULL, origin };
/* the TV's boards' hooks the core calls when the library changed */
void board_invalidate(void) { B[0].lib = B[1].lib = ~0u; }
/* the row a card is in (live TV: the channels beside the one played, for the next and the previous) */
int board_row_items(const char *id, const Item **items) { Board *b = me(); *items = NULL;
  { const Item *bi; int n = ph_live_band(&bi); for (int i = 0; i < n; i++) if (!strcmp(bi[i].id, id)) { *items = bi; return n; } } /* a channel of the Live TV row: that row is its line-up */
  for (int r = 0; r < b->n; r++) for (int i = 0; i < b->rows[r].list.n; i++) if (!strcmp(b->rows[r].list.items[i].id, id)) { *items = b->rows[r].list.items; return b->rows[r].list.n; }
  return 0; }
void board_rebuild(void) { lib_rows(me()); }
void board_refresh_quiet(void) { /* (the addons on changed, a profile switched or one turned off: the catalog rows made again, as the TV's board_addons_changed) */
  if (adSig && sb_addons_sig() != adSig) { for (int d = 0; d < 2; d++) if (B[d].n) load(&B[d], d); fprintf(stderr, "[home] the addons on changed: rows made again\n"); return; } board_rebuild(); }
void board_from_bar(void) {}
void lib_from_bar(void) {}
void tabs_warm_tick(void) {}
/* the splash waits for Home's first rows; the screensaver and the background trailer ask the boards */
int board_home_ready(void) { Board *b = &B[0]; for (int i = 0; i < b->n; i++) if (b->rows[i].got) return 1; return b->n == 0; }
int board_spot_up(void) { return 0; }
int board_saver_items(Item *out, int max) { Board *b = &B[0]; int n = 0; for (int i = 0; i < b->n && n < max; i++) for (int k = 0; k < b->rows[i].list.n && n < max && k < 8; k++) out[n++] = b->rows[i].list.items[k]; return n; }
/* titles from Home's first poster rows (Discover's when Home has none) and the first row's name: the guide's and
   Settings' pictures */
int board_sample(Item *out, int max, char *rowTitle, int cap) { for (int d = 0; d < 2; d++) { Board *b = &B[d]; for (int i = 0; i < b->n; i++) if (b->rows[i].list.n > 0) {
      int n = 0; for (int k = 0; k < b->rows[i].list.n && n < max; k++) out[n++] = b->rows[i].list.items[k]; if (rowTitle && cap > 0) snprintf(rowTitle, cap, "%s", T(b->rows[i].def.title)); return n; } } return 0; }
/* rows from addresses starting so (Trakt's watchlist changed elsewhere: "trakt:w/") asked again, in place, as the TV's */
void board_reask_url_prefix(const char *pfx) { size_t n = strlen(pfx); for (int k = 0; k < 2; k++) { Board *bb = &B[k]; for (int i = 0; i < bb->n; i++) if (!strncmp(bb->rows[i].def.url, pfx, n)) { bb->rows[i].retryAt = 0; sb_catalog(&bb->rows[i].def, got_row, (void *)(uintptr_t)((k << 24) | (i << 8) | (bb->gen & 255))); } } }
