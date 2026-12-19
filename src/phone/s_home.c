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
#include "core/discgenre.h"
#include "core/tmdb.h"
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
#define EX_CUR_MAX 4
static struct {
  int open, pickCat, pickGenre, genreTab, extraPick, loading, more, paging, skipAt, wide, catScrollSnap, subScrollSnap;
  unsigned gen;
  char types[16][16]; int nTypes, typeIdx;
  CatalogDef cats[EX_CAT_MAX]; char catAdd[EX_CAT_MAX][64]; int nCats, catIdx;
  char addNames[EX_ADD_MAX][64]; int addCnt[EX_ADD_MAX], nAdd, addIdx;
  /* Sub-catalog extras (genre, year, sort, language, ...) & Netflix curated genre collections */
  char exName[2][32], exVal[2][64], customGenre[64];
  int exReq[2], nEx, curGenre;
  char subOpt[199][64]; int nSubOpt, subOptReq;
  char allG[64][48]; int nAllG;
  CatalogDef curDefs[EX_CUR_MAX]; ItemList curParts[EX_CUR_MAX]; int curHas[EX_CUR_MAX], curNm;
  ItemList items;
  Scroll v, sType, sCatRail, sSub, sAdd, sCatList, sGenreList, sExtraList;
} EX;
static const char *ex_type_label(const char *t) {
  if (!strcmp(t, "movie")) return T("Movies");
  if (!strcmp(t, "series")) return T("Series");
  if (!strcmp(t, "anime")) return T("Anime");
  return t;
}
static const char *ex_extra_label(const char *nm) {
  if (!nm || !*nm) return "";
  if (!strcasecmp(nm, "genre")) return T("Genre");
  if (!strcasecmp(nm, "year")) return T("Year");
  if (!strcasecmp(nm, "sort")) return T("Sort");
  if (!strcasecmp(nm, "language") || !strcasecmp(nm, "lang")) return T("Language");
  if (!strcasecmp(nm, "country")) return T("Country");
  if (!strcasecmp(nm, "rating")) return T("Rating");
  if (!strcasecmp(nm, "network")) return T("Network");
  return T(nm);
}
static const char *ex_active_genre_name(void) {
  if (EX.curGenre >= 0 && EX.curGenre < DG_MAX) return T(DISC_GENRES[EX.curGenre].title);
  if (EX.curGenre == DG_MAX && EX.customGenre[0]) return T(EX.customGenre);
  return "";
}
static const char *ex_active_genre_query(void) {
  if (EX.curGenre >= 0 && EX.curGenre < DG_MAX) return DISC_GENRES[EX.curGenre].genre;
  if (EX.curGenre == DG_MAX && EX.customGenre[0]) return EX.customGenre;
  return "";
}
static int ex_cat_dup(int ci) {
  if (ci < 0 || ci >= EX.nCats) return 0;
  for (int i = 0; i < EX.nCats; i++) if (i != ci && !strcasecmp(EX.cats[i].title, EX.cats[ci].title)) return 1;
  return 0;
}
static void ex_load_grid(void);
static void ex_clear_cur_parts(void) {
  for (int i = 0; i < EX_CUR_MAX; i++) { itemlist_clear(&EX.curParts[i]); EX.curHas[i] = 0; }
  EX.curNm = 0;
}
static void ex_merge_cur_parts(void) {
  itemlist_clear(&EX.items);
  int total = 0;
  for (int i = 0; i < EX.curNm; i++) total += EX.curParts[i].n;
  if (total <= 0) { EX.loading = 0; EX.more = 0; return; }
  if (total > 200) total = 200;
  EX.items.items = calloc((size_t)total, sizeof(Item));
  if (!EX.items.items) { EX.loading = 0; return; }
  int idx = 0, used[EX_CUR_MAX] = { 0 };
  while (idx < total) {
    int any = 0;
    for (int p = 0; p < EX.curNm && idx < total; p++) {
      if (used[p] >= EX.curParts[p].n) continue;
      any = 1;
      const Item *it = &EX.curParts[p].items[used[p]++];
      if (!it->id[0]) continue;
      int dup = 0; for (int k = 0; k < idx && !dup; k++) dup = !strcmp(EX.items.items[k].id, it->id);
      if (!dup) EX.items.items[idx++] = *it;
    }
    if (!any) break;
  }
  EX.items.n = idx; EX.items.total = idx;
  int allDone = 1; for (int i = 0; i < EX.curNm; i++) if (!EX.curHas[i]) allDone = 0;
  if (allDone || EX.items.n > 0) EX.loading = 0;
  EX.more = 0;
}
static void ex_on_cur_part(ItemList *l, int cached, void *ud) {
  (void)cached;
  unsigned u = (unsigned)(uintptr_t)ud;
  unsigned gen = u >> 4; int pi = (int)(u & 15);
  if (gen != (EX.gen & 0x0fffffffu) || pi >= EX.curNm) { itemlist_free(l); return; }
  itemlist_clear(&EX.curParts[pi]);
  if (l) { taste_hide_list(l); EX.curParts[pi] = *l; free(l); }
  EX.curHas[pi] = 1;
  ex_merge_cur_parts();
}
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
  EX.more = (EX.curGenre < 0 && EX.catIdx >= 0 && EX.catIdx < EX.nCats && EX.cats[EX.catIdx].skip && EX.items.n > 0);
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
static void ex_sync_extras(void) {
  EX.nEx = 0; EX.nSubOpt = 0; EX.subOptReq = 0;
  if (EX.catIdx < 0 || EX.catIdx >= EX.nCats) return;
  EX.nEx = sb_disc_cat_extras(&EX.cats[EX.catIdx], EX.exName, EX.exReq, 2);
  for (int e = 0; e < EX.nEx; e++) {
    static char gg[199][64]; int req = 0, m = sb_disc_cat_extra_opts(&EX.cats[EX.catIdx], EX.exName[e], gg, 199, &req);
    if (EX.exVal[e][0]) {
      int ok = 0; for (int i = 0; i < m && !ok; i++) if (!strcasecmp(gg[i], EX.exVal[e])) { snprintf(EX.exVal[e], sizeof EX.exVal[0], "%s", gg[i]); ok = 1; }
      if (!ok) EX.exVal[e][0] = 0;
    }
    if (!EX.exVal[e][0] && req && m > 0) snprintf(EX.exVal[e], sizeof EX.exVal[0], "%s", gg[0]);
    if (e == 0) {
      for (int i = 0; i < m && i < 199; i++) snprintf(EX.subOpt[i], 64, "%s", gg[i]);
      EX.nSubOpt = m; EX.subOptReq = req;
    }
  }
  for (int e = EX.nEx; e < 2; e++) EX.exVal[e][0] = 0;
}
static void ex_save_pref(void) {
  if (EX.typeIdx >= 0 && EX.typeIdx < EX.nTypes) store_set("discType", EX.types[EX.typeIdx]);
  if (EX.catIdx >= 0 && EX.catIdx < EX.nCats) {
    char ck[192]; snprintf(ck, sizeof ck, "%s|%s", EX.cats[EX.catIdx].title, EX.catAdd[EX.catIdx]);
    store_set("discCatKey", ck);
  }
  store_set("discEx0", EX.exVal[0]);
  store_set("discEx1", EX.exVal[1]);
  if (EX.curGenre >= 0 && EX.curGenre < DG_MAX) {
    char gb[16]; snprintf(gb, sizeof gb, "%d", EX.curGenre);
    store_set("discCurGenre", gb);
    store_set("discCustomGenre", "");
  } else if (EX.curGenre == DG_MAX && EX.customGenre[0]) {
    store_set("discCurGenre", "custom");
    store_set("discCustomGenre", EX.customGenre);
  } else {
    store_set("discCurGenre", "");
    store_set("discCustomGenre", "");
  }
}
static void ex_load_grid(void) {
  EX.gen++; itemlist_clear(&EX.items); ex_clear_cur_parts(); memset(&EX.v, 0, sizeof EX.v);
  EX.loading = 1; EX.more = 0; EX.paging = 0; EX.skipAt = 0; EX.wide = 0;
  ex_sync_extras();
  ex_save_pref();
  const char *gq = ex_active_genre_query();
  if (gq[0]) {
    const char *tf = (EX.typeIdx >= 0 && EX.typeIdx < EX.nTypes) ? EX.types[EX.typeIdx] : "";
    int nm = sb_disc_defs_f(EX.curDefs, EX_CUR_MAX, tf, gq);
    if (nm > 0) {
      EX.curNm = nm;
      if (nm == 1) {
        sb_catalog_url(EX.curDefs[0].url, EX.curDefs[0].type, 100, ex_on_grid, (void *)(uintptr_t)EX.gen);
      } else {
        for (int i = 0; i < nm; i++)
          sb_catalog_url(EX.curDefs[i].url, EX.curDefs[i].type, 60, ex_on_cur_part, (void *)(uintptr_t)(((EX.gen & 0x0fffffffu) << 4) | (unsigned)i));
      }
      return;
    }
    EX.curGenre = -1; EX.customGenre[0] = 0;
  }
  if (EX.catIdx < 0 || EX.catIdx >= EX.nCats) { EX.loading = 0; return; }
  CatalogDef d = EX.cats[EX.catIdx];
  const char *nms[2]; const char *vls[2]; int cnt = 0;
  for (int e = 0; e < EX.nEx && e < 2; e++) if (EX.exVal[e][0]) { nms[cnt] = EX.exName[e]; vls[cnt] = EX.exVal[e]; cnt++; }
  sb_disc_with_extras(&d, nms, vls, cnt);
  EX.cats[EX.catIdx] = d;
  EX.wide = sb_disc_cat_shape(&d) == 1;
  sb_catalog_url(d.url, d.type, 100, ex_on_grid, (void *)(uintptr_t)EX.gen);
}
static void ex_select_type(int ti, int restoreCat, const char *preferCatTitle) {
  if (ti < 0 || ti >= EX.nTypes) ti = 0;
  EX.typeIdx = ti;
  EX.nCats = sb_disc_cats(EX.types[ti], EX.cats, EX.catAdd, EX_CAT_MAX);
  EX.nAllG = sb_disc_genres(EX.allG, 64, EX.types[ti]);
  EX.catIdx = 0;
  memset(&EX.sCatRail, 0, sizeof EX.sCatRail); memset(&EX.sSub, 0, sizeof EX.sSub);
  if (preferCatTitle && *preferCatTitle) {
    EX.curGenre = -1; EX.customGenre[0] = 0; EX.exVal[0][0] = EX.exVal[1][0] = 0;
    for (int i = 0; i < EX.nCats; i++) {
      if (!strcasecmp(EX.cats[i].title, preferCatTitle)) { EX.catIdx = i; break; }
    }
  } else if (restoreCat) {
    const char *ck = store_get("discCatKey", "");
    if (ck[0]) for (int i = 0; i < EX.nCats; i++) {
      char buf[192]; snprintf(buf, sizeof buf, "%s|%s", EX.cats[i].title, EX.catAdd[i]);
      if (!strcmp(buf, ck)) { EX.catIdx = i; break; }
    }
    const char *ex0 = store_get("discEx0", "");
    const char *ex1 = store_get("discEx1", "");
    if (ex0[0]) snprintf(EX.exVal[0], sizeof EX.exVal[0], "%s", ex0);
    if (ex1[0]) snprintf(EX.exVal[1], sizeof EX.exVal[1], "%s", ex1);
    const char *cg = store_get("discCurGenre", "");
    if (cg[0]) {
      if (!strcmp(cg, "custom")) {
        const char *cgn = store_get("discCustomGenre", "");
        if (cgn[0]) { EX.curGenre = DG_MAX; snprintf(EX.customGenre, sizeof EX.customGenre, "%s", cgn); }
      } else {
        int gi = atoi(cg);
        if (gi >= 0 && gi < DG_MAX) EX.curGenre = gi;
      }
    }
  } else {
    EX.exVal[0][0] = EX.exVal[1][0] = 0;
  }
  EX.catScrollSnap = 1; EX.subScrollSnap = 1;
  ex_rebuild_addons();
  ex_load_grid();
}
static void ex_type_act(int i, int b2) { (void)b2; if (i == EX.typeIdx) return; pplat_haptic_k(HK_TICK, 0.5f); EX.pickCat = 0; EX.pickGenre = 0; EX.extraPick = -1; ex_select_type(i, 0, NULL); }
static void ex_cat_toggle(int a, int b2) { (void)a; (void)b2; pplat_haptic_k(HK_TICK, 0.5f); EX.pickGenre = 0; EX.extraPick = -1; EX.pickCat = !EX.pickCat; memset(&EX.sCatList, 0, sizeof EX.sCatList); }
static void ex_genre_toggle(int a, int b2) { (void)a; (void)b2; pplat_haptic_k(HK_TICK, 0.5f); EX.pickCat = 0; EX.extraPick = -1; EX.pickGenre = !EX.pickGenre; EX.genreTab = (EX.curGenre == DG_MAX) ? 1 : 0; memset(&EX.sGenreList, 0, sizeof EX.sGenreList); }
static void ex_genre_tab_act(int i, int b2) { (void)b2; if (i == 0 || i == 1) { pplat_haptic_k(HK_TICK, 0.4f); EX.genreTab = i; memset(&EX.sGenreList, 0, sizeof EX.sGenreList); } }
static void ex_cur_genre_pick(int gi, int b2) {
  (void)b2; if (gi < 0 || gi >= DG_MAX) return;
  pplat_haptic_k(HK_PICK, 0.6f); EX.pickGenre = 0; EX.extraPick = -1;
  if (EX.curGenre != gi) { EX.curGenre = gi; EX.customGenre[0] = 0; EX.subScrollSnap = 1; ex_load_grid(); }
}
static void ex_custom_genre_pick(int gi, int b2) {
  (void)b2; if (gi < 0 || gi >= EX.nAllG) return;
  pplat_haptic_k(HK_PICK, 0.6f); EX.pickGenre = 0; EX.extraPick = -1;
  const char *gv = EX.allG[gi];
  /* If active catalog has a genre extra that supports this value, filter it directly! */
  if (EX.nEx > 0 && !strcasecmp(EX.exName[0], "genre")) {
    for (int i = 0; i < EX.nSubOpt; i++) if (!strcasecmp(EX.subOpt[i], gv)) {
      snprintf(EX.exVal[0], sizeof EX.exVal[0], "%s", EX.subOpt[i]);
      EX.curGenre = -1; EX.customGenre[0] = 0; EX.subScrollSnap = 1; ex_load_grid(); return;
    }
  }
  for (int i = 0; i < DG_MAX; i++) if (!strcasecmp(DISC_GENRES[i].genre, gv)) {
    EX.curGenre = i; EX.customGenre[0] = 0; EX.subScrollSnap = 1; ex_load_grid(); return;
  }
  EX.curGenre = DG_MAX; snprintf(EX.customGenre, sizeof EX.customGenre, "%s", gv); EX.subScrollSnap = 1; ex_load_grid();
}
static void ex_genre_clear(int a, int b2) {
  (void)a; (void)b2; pplat_haptic_k(HK_TICK, 0.5f);
  EX.curGenre = -1; EX.customGenre[0] = 0; EX.subScrollSnap = 1; ex_load_grid();
}
static void ex_extra_open(int e, int b2) { (void)b2; if (e < 0 || e >= EX.nEx) return; pplat_haptic_k(HK_TICK, 0.5f); EX.pickCat = 0; EX.pickGenre = 0; EX.extraPick = e; memset(&EX.sExtraList, 0, sizeof EX.sExtraList); }
static void ex_extra_pick_act(int i, int b2) {
  (void)b2; int e = EX.extraPick; if (e < 0 || e >= EX.nEx) { EX.extraPick = -1; return; }
  static char gg[199][64]; int req = 0, m = sb_disc_cat_extra_opts(&EX.cats[EX.catIdx], EX.exName[e], gg, 199, &req);
  const char *nv = (i < 0) ? "" : (i < m ? gg[i] : "");
  EX.extraPick = -1; pplat_haptic_k(HK_PICK, 0.5f);
  if (strcasecmp(EX.exVal[e], nv)) { snprintf(EX.exVal[e], sizeof EX.exVal[0], "%s", nv); EX.curGenre = -1; EX.customGenre[0] = 0; EX.subScrollSnap = 1; ex_load_grid(); }
}
static void ex_sub_opt_act(int i, int b2) {
  (void)b2; if (EX.nEx <= 0) return;
  const char *nv = (i < 0) ? "" : (i < EX.nSubOpt ? EX.subOpt[i] : "");
  pplat_haptic_k(HK_TICK, 0.5f);
  if (strcasecmp(EX.exVal[0], nv)) { snprintf(EX.exVal[0], sizeof EX.exVal[0], "%s", nv); EX.curGenre = -1; EX.customGenre[0] = 0; ex_load_grid(); }
}
static void ex_add_act(int i, int b2) { (void)b2; if (i >= 0 && i < EX.nAdd) { pplat_haptic_k(HK_TICK, 0.4f); EX.addIdx = i; memset(&EX.sCatList, 0, sizeof EX.sCatList); } }
static void ex_cat_pick(int i, int b2) {
  (void)b2; if (i < 0 || i >= EX.nCats) return;
  int wasPick = EX.pickCat; EX.pickCat = 0; EX.pickGenre = 0; EX.extraPick = -1;
  if (i == EX.catIdx && !wasPick && EX.curGenre < 0) return;
  pplat_haptic_k(HK_PICK, 0.6f); EX.catIdx = i; EX.curGenre = -1; EX.customGenre[0] = 0; EX.exVal[0][0] = EX.exVal[1][0] = 0;
  if (wasPick) EX.catScrollSnap = 1;
  EX.subScrollSnap = 1; ex_load_grid();
}
static void ex_retry_act(int a, int b2) { (void)a; (void)b2; pplat_haptic_k(HK_TICK, 0.5f); ex_load_grid(); }
static void ex_item_act(int tag, int i) {
  (void)tag; if (i < 0 || i >= EX.items.n) return;
  Item it = EX.items.items[i];
  ph_sheet_close();
  app_open_item(&it);
}
static void ex_close_act(int a, int b2) {
  (void)a; (void)b2;
  if (EX.pickCat) { EX.pickCat = 0; return; }
  if (EX.pickGenre) { EX.pickGenre = 0; return; }
  if (EX.extraPick >= 0) { EX.extraPick = -1; return; }
  ph_sheet_close();
}
static void ex_draw(float a) {
  float h = SB_H * 0.90f, y0 = sheet_panel(h, a), cw = SB_W - 2 * PAD;
  float y = y0 + 38;
  /* Subtle Netflix gradient wash at top of sheet when a curated genre collection is active */
  if (EX.curGenre >= 0 && EX.curGenre < DG_MAX && !EX.pickCat && !EX.pickGenre && EX.extraPick < 0) {
    uint32_t gc = DISC_GENRES[EX.curGenre].c1 | 0xff000000u;
    gfx_rrect_v(0, y0, SB_W, 240, 32, col_alpha(gc, 0.24f), col_alpha(gc, 0.0f));
  }
  /* Header: Title + Catalogs / Genres buttons or Back */
  int inSub = (EX.pickCat || EX.pickGenre || EX.extraPick >= 0);
  const char *hdr = EX.pickCat ? T("Catalogs")
                  : EX.pickGenre ? T("Genres")
                  : (EX.extraPick >= 0 && EX.extraPick < EX.nEx) ? ex_extra_label(EX.exName[EX.extraPick])
                  : T("Explore");
  text_draw(hdr, inSub ? SB_W / 2 : PAD + 4, y, F_H2, 800, TXT, -0.3f, cw - (inSub ? 200 : 320), inSub ? ALIGN_CENTER : ALIGN_START);
  if (inSub) {
    float bw = text_width(T("Back"), F_SMALL, 700, 0) + 34;
    gfx_rrect(PAD, y - 4, bw, 50, 25, WHITE_A(16)); gfx_ring(PAD, y - 4, bw, 50, 25, 1, WHITE_A(34));
    text_draw(T("Back"), PAD + bw * 0.5f, y + 21 - text_line_height(F_SMALL) * 0.5f, F_SMALL, 700, TXT, 0, 0, ALIGN_CENTER);
    hit_act(PAD, y - 4, bw, 50, ex_close_act, 0, 0);
  } else {
    float rx = SB_W - PAD;
    if (EX.nCats > 1) {
      char db[64]; snprintf(db, sizeof db, "%s (%d)", T("Catalogs"), EX.nCats);
      float dw = text_width(db, F_SMALL - 2, 700, 0) + 34, dx = rx - dw, dy = y - 4;
      float pk = press_k(dx, dy, dw, 48);
      gfx_rrect(dx, dy, dw, 48, 24, pk > 0 ? WHITE_A(26) : WHITE_A(14));
      gfx_ring(dx, dy, dw, 48, 24, 1, WHITE_A(32));
      text_draw(db, dx + dw * 0.5f, dy + 24 - text_line_height(F_SMALL - 2) * 0.5f, F_SMALL - 2, 700, TXT, 0, 0, ALIGN_CENTER);
      hit_act(dx - 4, dy - 4, dw + 8, 56, ex_cat_toggle, 0, 0);
      rx = dx - 10;
    }
    {
      const char *gb = T("Genres");
      float gw = text_width(gb, F_SMALL - 2, 700, 0) + 40, gx = rx - gw, dy = y - 4;
      int gOn = EX.curGenre >= 0;
      uint32_t gc = (EX.curGenre >= 0 && EX.curGenre < DG_MAX) ? (DISC_GENRES[EX.curGenre].c1 | 0xff000000u) : (ACC | 0xff000000u);
      float pk = press_k(gx, dy, gw, 48);
      gfx_rrect(gx, dy, gw, 48, 24, gOn ? col_alpha(gc, 0.36f + 0.1f * pk) : WHITE_A(pk > 0 ? 26 : 14));
      gfx_ring(gx, dy, gw, 48, 24, gOn ? 1.5f : 1.0f, gOn ? col_mix(gc, WHITE_A(255), 0.35f) : WHITE_A(32));
      gfx_circle(gx + 16, dy + 24, 4.5f, gOn ? col_mix(gc, WHITE_A(255), 0.5f) : ACC2);
      text_draw(gb, gx + 28, dy + 24 - text_line_height(F_SMALL - 2) * 0.5f, F_SMALL - 2, 700, TXT, 0, 0, ALIGN_START);
      hit_act(gx - 4, dy - 4, gw + 8, 56, ex_genre_toggle, 0, 0);
    }
  }
  y += 64;
  /* Row 1: Type chips (Movies, Series, Anime, ...) */
  if (EX.nTypes > 1 && EX.extraPick < 0) {
    float tx = PAD - EX.sType.pos, chH = 50;
    gfx_clip_push(0, y - 4, SB_W, chH + 8);
    float totalW = 0;
    for (int i = 0; i < EX.nTypes; i++) {
      float w = chip(tx, y, ex_type_label(EX.types[i]), i == EX.typeIdx, ex_type_act, i, 0);
      tx += w + 12; totalW += w + 12;
    }
    gfx_clip_pop();
    EX.sType.max = totalW - 12 + 2 * PAD - SB_W; if (EX.sType.max < 0) EX.sType.max = 0;
    scroll_tick(&EX.sType); ph_drag(0, y - 4, SB_W, chH + 8, &EX.sType, 0);
    y += chH + 12;
  }
  /* Sub-view: Extra Picker (e.g. Year / Sort / Country / full Genre list) */
  if (EX.extraPick >= 0 && EX.extraPick < EX.nEx) {
    int e = EX.extraPick;
    static char gg[199][64]; int req = 0, m = sb_disc_cat_extra_opts(&EX.cats[EX.catIdx], EX.exName[e], gg, 199, &req);
    int nvis = m + (req ? 0 : 1);
    float listTop = y + 6, listH = (y0 + h - INS_B - 16) - listTop; if (listH < 160) listH = 160;
    float rowH = 92;
    EX.sExtraList.max = nvis * rowH - listH + 24; if (EX.sExtraList.max < 0) EX.sExtraList.max = 0;
    scroll_tick(&EX.sExtraList); ph_drag(0, listTop, SB_W, listH, &EX.sExtraList, 1);
    gfx_clip_push(0, listTop, SB_W, listH);
    gfx_rrect(PAD, listTop - EX.sExtraList.pos, cw, nvis * rowH, 24, WHITE_A(10));
    gfx_ring(PAD, listTop - EX.sExtraList.pos, cw, nvis * rowH, 24, 1, WHITE_A(18));
    for (int k = 0; k < nvis; k++) {
      int oi = req ? k : k - 1;
      const char *lbl = oi < 0 ? T("All") : T(gg[oi]);
      int on = oi < 0 ? !EX.exVal[e][0] : (EX.exVal[e][0] && !strcasecmp(EX.exVal[e], gg[oi]));
      float ry = listTop + k * rowH - EX.sExtraList.pos;
      if (ry + rowH < listTop - 10 || ry > listTop + listH + 10) continue;
      float pk = press_k(PAD, ry, cw, rowH);
      if (pk > 0) gfx_rrect(PAD, ry, cw, rowH, k == 0 || k == nvis - 1 ? 24 : 0, WHITE_A((int)(20 * pk)));
      if (k) gfx_rect(PAD + 24, ry, cw - 48, 1, WHITE_A(14));
      text_draw(lbl, PAD + 26, ry + rowH * 0.5f - text_line_height(F_BODY) * 0.5f, F_BODY, on ? 800 : 600, on ? ACC2 : TXT, 0, cw - 110, ALIGN_START);
      if (on) icon_draw("ph_check", PAD + cw - 62, ry + rowH * 0.5f - 18, 36, ACC2);
      hit_act(PAD, ry, cw, rowH, ex_extra_pick_act, oi, 0);
    }
    gfx_clip_pop();
    return;
  }
  /* Sub-view: Netflix-Style Genres Overlay (Tab 0: Curated Gradient Collections, Tab 1: Catalog genres) */
  if (EX.pickGenre) {
    float tx = PAD, chH = 50;
    tx += chip(tx, y, T("Collections"), EX.genreTab == 0, ex_genre_tab_act, 0, 0) + 12;
    chip(tx, y, T("Catalog genres"), EX.genreTab == 1, ex_genre_tab_act, 1, 0);
    y += chH + 16;
    float listTop = y, listH = (y0 + h - INS_B - 16) - listTop; if (listH < 160) listH = 160;
    gfx_clip_push(0, listTop, SB_W, listH);
    if (EX.genreTab == 0) {
      int cols = SB_W >= 960 ? 3 : 2;
      float gap = 14, cardW = (cw - gap * (cols - 1)) / (float)cols, cardH = 132.0f;
      int rows = (DG_MAX + cols - 1) / cols;
      EX.sGenreList.max = rows * (cardH + gap) - listH + 24; if (EX.sGenreList.max < 0) EX.sGenreList.max = 0;
      scroll_tick(&EX.sGenreList); ph_drag(0, listTop, SB_W, listH, &EX.sGenreList, 1);
      for (int i = 0; i < DG_MAX; i++) {
        float cx = PAD + (i % cols) * (cardW + gap), cy = listTop + (i / cols) * (cardH + gap) - EX.sGenreList.pos;
        if (cy + cardH < listTop - 12 || cy > listTop + listH + 12) continue;
        int on = (EX.curGenre == i);
        float pk = press_k(cx, cy, cardW, cardH);
        uint32_t c1 = DISC_GENRES[i].c1 | 0xff000000u, c2 = DISC_GENRES[i].c2 | 0xff000000u;
        gfx_rrect_v(cx, cy, cardW, cardH, 22, col_alpha(c1, 0.84f + 0.12f * pk), col_alpha(c2, 0.96f));
        gfx_rrect_v(cx, cy, cardW, cardH * 0.45f, 22, WHITE_A(pk > 0 ? 44 : 24), WHITE_A(0));
        gfx_ring(cx, cy, cardW, cardH, 22, on ? 2.5f : 1.0f, on ? WHITE_A(245) : WHITE_A(40));
        text_draw_wrapped(T(DISC_GENRES[i].title), cx + 20, cy + 22, cardW - (on ? 60 : 36), 2, F_BODY, 800, WHITE_A(255), -0.3f, ALIGN_START, 32);
        text_draw(T(DISC_GENRES[i].sub), cx + 20, cy + cardH - 38, F_TINY + 1, 500, WHITE_A(205), 0, cardW - 36, ALIGN_START);
        if (on) icon_draw("ph_check", cx + cardW - 46, cy + 18, 28, WHITE_A(255));
        hit_act(cx, cy, cardW, cardH, ex_cur_genre_pick, i, 0);
      }
    } else {
      int ng = EX.nAllG > 0 ? EX.nAllG : DG_MAX;
      float rowH = 90;
      EX.sGenreList.max = ng * rowH - listH + 24; if (EX.sGenreList.max < 0) EX.sGenreList.max = 0;
      scroll_tick(&EX.sGenreList); ph_drag(0, listTop, SB_W, listH, &EX.sGenreList, 1);
      gfx_rrect(PAD, listTop - EX.sGenreList.pos, cw, ng * rowH, 24, WHITE_A(10));
      gfx_ring(PAD, listTop - EX.sGenreList.pos, cw, ng * rowH, 24, 1, WHITE_A(18));
      for (int i = 0; i < ng; i++) {
        const char *gv = EX.nAllG > 0 ? EX.allG[i] : DISC_GENRES[i].genre;
        int on = (EX.curGenre == DG_MAX && !strcasecmp(EX.customGenre, gv))
              || (EX.curGenre >= 0 && EX.curGenre < DG_MAX && !strcasecmp(DISC_GENRES[EX.curGenre].genre, gv))
              || (EX.curGenre < 0 && EX.nEx > 0 && !strcasecmp(EX.exName[0], "genre") && !strcasecmp(EX.exVal[0], gv));
        float ry = listTop + i * rowH - EX.sGenreList.pos;
        if (ry + rowH < listTop - 10 || ry > listTop + listH + 10) continue;
        float pk = press_k(PAD, ry, cw, rowH);
        if (pk > 0) gfx_rrect(PAD, ry, cw, rowH, i == 0 || i == ng - 1 ? 24 : 0, WHITE_A((int)(20 * pk)));
        if (i) gfx_rect(PAD + 24, ry, cw - 48, 1, WHITE_A(14));
        text_draw(T(gv), PAD + 26, ry + rowH * 0.5f - text_line_height(F_BODY) * 0.5f, F_BODY, on ? 800 : 600, on ? ACC2 : TXT, 0, cw - 110, ALIGN_START);
        if (on) icon_draw("ph_check", PAD + cw - 62, ry + rowH * 0.5f - 18, 36, ACC2);
        if (EX.nAllG > 0) hit_act(PAD, ry, cw, rowH, ex_custom_genre_pick, i, 0);
        else hit_act(PAD, ry, cw, rowH, ex_cur_genre_pick, i, 0);
      }
    }
    gfx_clip_pop();
    return;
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
      int on = (EX.curGenre < 0 && ci == EX.catIdx);
      float pk = press_k(PAD, ry, cw, rowH);
      if (pk > 0) gfx_rrect(PAD, ry, cw, rowH, k == 0 || k == nvis - 1 ? 26 : 0, WHITE_A((int)(20 * pk)));
      if (k) gfx_rect(PAD + 26, ry, cw - 52, 1, WHITE_A(14));
      text_draw(T(EX.cats[ci].title), PAD + 26, ry + (EX.catAdd[ci][0] ? 18 : 34), F_BODY, on ? 800 : 600, on ? ACC2 : TXT, 0, cw - 110, ALIGN_START);
      if (EX.catAdd[ci][0]) text_draw(EX.catAdd[ci], PAD + 26, ry + 58, F_SMALL - 2, 500, TXT3, 0, cw - 110, ALIGN_START);
      if (on) icon_draw("ph_check", PAD + cw - 62, ry + rowH * 0.5f - 18, 36, ACC2);
      hit_act(PAD, ry, cw, rowH, ex_cat_pick, ci, 0);
    }
    gfx_clip_pop();
    return;
  }
  /* Row 2: Direct Horizontal Liquid Glass Catalog Rail */
  if (EX.nCats > 0) {
    float pillH = 54, gap = 10;
    float pX[EX_CAT_MAX], pW[EX_CAT_MAX];
    char lbls[EX_CAT_MAX][128];
    float curX = 0;
    for (int i = 0; i < EX.nCats; i++) {
      if (ex_cat_dup(i) && EX.catAdd[i][0]) snprintf(lbls[i], sizeof lbls[i], "%s \xc2\xb7 %s", T(EX.cats[i].title), EX.catAdd[i]);
      else snprintf(lbls[i], sizeof lbls[i], "%s", T(EX.cats[i].title));
      int on = (EX.curGenre < 0 && i == EX.catIdx);
      float tw = text_width(lbls[i], F_SMALL - 1, on ? 700 : 600, 0);
      if (tw > SB_W * 0.56f) tw = SB_W * 0.56f;
      pX[i] = curX;
      pW[i] = tw + (on ? 50.0f : 36.0f);
      curX += pW[i] + gap;
    }
    EX.sCatRail.max = curX - gap + 2 * PAD - SB_W; if (EX.sCatRail.max < 0) EX.sCatRail.max = 0;
    if (EX.catScrollSnap && EX.catIdx >= 0 && EX.catIdx < EX.nCats) {
      float want = pX[EX.catIdx] + pW[EX.catIdx] * 0.5f + PAD - SB_W * 0.5f;
      if (want < 0) want = 0;
      if (want > EX.sCatRail.max) want = EX.sCatRail.max;
      EX.sCatRail.pos = want; EX.sCatRail.vel = 0; EX.catScrollSnap = 0;
    }
    scroll_tick(&EX.sCatRail); ph_drag(0, y - 4, SB_W, pillH + 8, &EX.sCatRail, 0);
    gfx_clip_push(0, y - 4, SB_W, pillH + 8);
    for (int i = 0; i < EX.nCats; i++) {
      float rx = PAD + pX[i] - EX.sCatRail.pos, rw = pW[i];
      if (rx + rw < -16 || rx > SB_W + 16) continue;
      int on = (EX.curGenre < 0 && i == EX.catIdx);
      float pk = press_k(rx, y, rw, pillH);
      uint32_t bg = on ? col_alpha(ACC, 0.24f + 0.08f * pk) : WHITE_A(pk > 0 ? 24 : 12);
      uint32_t bd = on ? col_alpha(ACC2, 0.72f) : WHITE_A(26);
      gfx_rrect(rx, y, rw, pillH, pillH * 0.5f, bg);
      gfx_ring(rx, y, rw, pillH, pillH * 0.5f, on ? 1.5f : 1.0f, bd);
      float tx = rx + 18;
      if (on) { gfx_rrect(rx + 16, y + pillH * 0.5f - 4.0f, 8, 8, 4.0f, ACC2); tx = rx + 32; }
      text_draw(lbls[i], tx, y + pillH * 0.5f - text_line_height(F_SMALL - 1) * 0.5f, F_SMALL - 1, on ? 700 : 600, on ? TXT : TXT2, 0, rw - (tx - rx) - 14, ALIGN_START);
      hit_act(rx, y, rw, pillH, ex_cat_pick, i, 0);
    }
    gfx_clip_pop();
    y += pillH + 10;
  }
  /* Row 3: Netflix-style Sub-Catalog Extras & Quick Curated Genre Rail */
  {
    float sh = 46, sx = PAD - EX.sSub.pos, totS = 0;
    if (EX.subScrollSnap) { EX.sSub.pos = 0; EX.sSub.vel = 0; EX.subScrollSnap = 0; sx = PAD; }
    gfx_clip_push(0, y - 4, SB_W, sh + 8);
    if (EX.curGenre >= 0) {
      /* Active curated/custom genre: Clear pill + quick-switch curated pills */
      char cl[64]; snprintf(cl, sizeof cl, "\xc3\x97 %s", T("Catalog view"));
      float clw = text_width(cl, F_TINY + 1, 700, 0) + 32;
      gfx_rrect(sx, y, clw, sh, sh * 0.5f, WHITE_A(22));
      gfx_ring(sx, y, clw, sh, sh * 0.5f, 1.0f, WHITE_A(50));
      text_draw(cl, sx + clw * 0.5f, y + sh * 0.5f - text_line_height(F_TINY + 1) * 0.5f, F_TINY + 1, 700, TXT, 0, 0, ALIGN_CENTER);
      hit_act(sx, y, clw, sh, ex_genre_clear, 0, 0);
      sx += clw + 10; totS += clw + 10;
      for (int i = 0; i < DG_MAX; i++) {
        int on = (EX.curGenre == i);
        uint32_t dc = DISC_GENRES[i].c1 | 0xff000000u;
        const char *gl = T(DISC_GENRES[i].title);
        float gw = text_width(gl, F_TINY + 1, on ? 700 : 600, 0) + 42;
        gfx_rrect(sx, y, gw, sh, sh * 0.5f, on ? col_alpha(dc, 0.42f) : WHITE_A(12));
        gfx_ring(sx, y, gw, sh, sh * 0.5f, on ? 1.5f : 1.0f, on ? col_mix(dc, WHITE_A(255), 0.4f) : WHITE_A(26));
        gfx_circle(sx + 16, y + sh * 0.5f, 4.5f, col_mix(dc, WHITE_A(255), on ? 0.5f : 0.25f));
        text_draw(gl, sx + 28, y + sh * 0.5f - text_line_height(F_TINY + 1) * 0.5f, F_TINY + 1, on ? 700 : 600, on ? WHITE_A(255) : TXT2, 0, 0, ALIGN_START);
        hit_act(sx, y, gw, sh, ex_cur_genre_pick, i, 0);
        sx += gw + 8; totS += gw + 8;
      }
    } else if (EX.nEx > 0) {
      /* Dropdown openers when catalog has 2+ extras or > 24 primary options */
      if (EX.nEx >= 2 || EX.nSubOpt > 24) {
        int showN = EX.nEx >= 2 ? EX.nEx : 1;
        for (int e = 0; e < showN; e++) {
          char eb[96];
          snprintf(eb, sizeof eb, "%s: %s \xe2\x96\xbe", ex_extra_label(EX.exName[e]), EX.exVal[e][0] ? T(EX.exVal[e]) : T("All"));
          int on = EX.exVal[e][0] != 0;
          float ew = text_width(eb, F_TINY + 1, 700, 0) + 30;
          gfx_rrect(sx, y, ew, sh, sh * 0.5f, on ? col_alpha(ACC, 0.26f) : WHITE_A(18));
          gfx_ring(sx, y, ew, sh, sh * 0.5f, 1.0f, on ? col_alpha(ACC2, 0.8f) : WHITE_A(38));
          text_draw(eb, sx + ew * 0.5f, y + sh * 0.5f - text_line_height(F_TINY + 1) * 0.5f, F_TINY + 1, 700, TXT, 0, 0, ALIGN_CENTER);
          hit_act(sx, y, ew, sh, ex_extra_open, e, 0);
          sx += ew + 8; totS += ew + 8;
        }
      }
      /* Direct 1-tap sub-catalog chips (All + primary extra options) */
      if (!EX.subOptReq && EX.nSubOpt > 0) {
        int on = !EX.exVal[0][0];
        float aw = text_width(T("All"), F_TINY + 1, 700, 0) + 28;
        gfx_rrect(sx, y, aw, sh, sh * 0.5f, on ? col_alpha(ACC, 0.28f) : WHITE_A(12));
        gfx_ring(sx, y, aw, sh, sh * 0.5f, on ? 1.5f : 1.0f, on ? col_alpha(ACC2, 0.82f) : WHITE_A(24));
        text_draw(T("All"), sx + aw * 0.5f, y + sh * 0.5f - text_line_height(F_TINY + 1) * 0.5f, F_TINY + 1, on ? 700 : 600, on ? TXT : TXT2, 0, 0, ALIGN_CENTER);
        hit_act(sx, y, aw, sh, ex_sub_opt_act, -1, 0);
        sx += aw + 8; totS += aw + 8;
      }
      int lim = EX.nSubOpt < 24 ? EX.nSubOpt : 24;
      for (int i = 0; i < lim; i++) {
        int on = (EX.exVal[0][0] && !strcasecmp(EX.exVal[0], EX.subOpt[i]));
        const char *ol = T(EX.subOpt[i]);
        float ow = text_width(ol, F_TINY + 1, on ? 700 : 600, 0) + 28;
        gfx_rrect(sx, y, ow, sh, sh * 0.5f, on ? col_alpha(ACC, 0.28f) : WHITE_A(12));
        gfx_ring(sx, y, ow, sh, sh * 0.5f, on ? 1.5f : 1.0f, on ? col_alpha(ACC2, 0.82f) : WHITE_A(24));
        text_draw(ol, sx + ow * 0.5f, y + sh * 0.5f - text_line_height(F_TINY + 1) * 0.5f, F_TINY + 1, on ? 700 : 600, on ? TXT : TXT2, 0, 0, ALIGN_CENTER);
        hit_act(sx, y, ow, sh, ex_sub_opt_act, i, 0);
        sx += ow + 8; totS += ow + 8;
      }
    } else {
      /* No addon extras: show Netflix curated quick-genre pills */
      for (int i = 0; i < DG_MAX; i++) {
        uint32_t dc = DISC_GENRES[i].c1 | 0xff000000u;
        const char *gl = T(DISC_GENRES[i].title);
        float gw = text_width(gl, F_TINY + 1, 600, 0) + 42;
        gfx_rrect(sx, y, gw, sh, sh * 0.5f, WHITE_A(12));
        gfx_ring(sx, y, gw, sh, sh * 0.5f, 1.0f, WHITE_A(26));
        gfx_circle(sx + 16, y + sh * 0.5f, 4.5f, col_mix(dc, WHITE_A(255), 0.3f));
        text_draw(gl, sx + 28, y + sh * 0.5f - text_line_height(F_TINY + 1) * 0.5f, F_TINY + 1, 600, TXT2, 0, 0, ALIGN_START);
        hit_act(sx, y, gw, sh, ex_cur_genre_pick, i, 0);
        sx += gw + 8; totS += gw + 8;
      }
    }
    gfx_clip_pop();
    EX.sSub.max = totS - 8 + 2 * PAD - SB_W; if (EX.sSub.max < 0) EX.sSub.max = 0;
    scroll_tick(&EX.sSub); ph_drag(0, y - 4, SB_W, sh + 8, &EX.sSub, 0);
    y += sh + 12;
  }
  /* Subtle active metadata strip: Collection/Catalog source on left, loaded title count on right */
  {
    char meta[192];
    if (EX.curGenre >= 0 && EX.curGenre < DG_MAX) {
      snprintf(meta, sizeof meta, "%s  \xc2\xb7  %s", T(DISC_GENRES[EX.curGenre].title), T(DISC_GENRES[EX.curGenre].sub));
    } else if (EX.curGenre == DG_MAX && EX.customGenre[0]) {
      snprintf(meta, sizeof meta, "%s", T(EX.customGenre));
    } else if (EX.catIdx >= 0 && EX.catIdx < EX.nCats) {
      const char *aname = EX.catAdd[EX.catIdx];
      if (aname[0]) snprintf(meta, sizeof meta, "%s  \xc2\xb7  %s", T(EX.cats[EX.catIdx].title), aname);
      else snprintf(meta, sizeof meta, "%s", T(EX.cats[EX.catIdx].title));
    } else meta[0] = 0;
    if (meta[0]) text_draw(meta, PAD + 4, y, F_TINY + 2, 600, TXT3, 0, cw - 90, ALIGN_START);
    if (EX.items.n > 0) {
      char nb[32]; snprintf(nb, sizeof nb, "%d", EX.items.n);
      text_draw(nb, SB_W - PAD - 4, y, F_TINY + 2, 700, TXT3, 0, 0, ALIGN_END);
    }
    y += 32;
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
    /* Featured highlight card at top of Explore (localized via tmdb_loc!) with top 3-4 starring actors */
    { const Item *fi = &EX.items.items[0];
      const cJSON *fm = sb_meta_cached(fi->type, fi->id);
      const TmdbLoc *fL = tmdb_wanted(fi->id) ? tmdb_loc(fi->type, fi->id, 1) : NULL;
      const char *fName = (fL && fL->name && fL->name[0]) ? fL->name : fi->name;
      const char *fDesc = (fL && fL->overview && fL->overview[0]) ? fL->overview : fi->description;
      char fcast[180]; home_cast_line(fi, fm, fcast, sizeof fcast);
      float fy = gridTop - EX.v.pos, fh = 186.0f;
      if (fy + fh >= gridTop - 16 && fy <= gridTop + gridH + 16) {
        float pk = press_k(PAD, fy, cw, fh);
        gfx_rrect(PAD, fy, cw, fh, 22, WHITE_A(pk > 0 ? 22 : 12));
        gfx_rrect_v(PAD, fy, cw, fh * 0.5f, 22, WHITE_A(12), WHITE_A(0));
        gfx_ring(PAD, fy, cw, fh, 22, 1.0f, WHITE_A(28));
        float pw = 104, ph = 156, px = PAD + 15, py = fy + 15;
        char pu[512];
        if (fL && fL->poster && fL->poster[0]) { snprintf(pu, sizeof pu, "%s", fL->poster); char *wp = strstr(pu, "/t/p/w500/"); if (wp) memcpy(wp, "/t/p/w342/", 10); }
        else sb_poster_of(fi, pu, sizeof pu);
        GLuint pt = pu[0] ? img_get_shaped(pu, (int)pw, (int)ph, 12, 0) : 0;
        if (!pt || !ph_picture(pt, px, py, pw, ph, 12, WHITE_A(255))) ph_box(px, py, pw, ph, 12);
        gfx_ring(px, py, pw, ph, 12, 1.0f, WHITE_A(36));
        float tx = px + pw + 18, tw = cw - (tx - PAD) - 18, ty = py + 2;
        text_draw(fName, tx, ty, F_BODY + 2, 700, TXT, -0.2f, tw, ALIGN_START); ty += text_line_height(F_BODY + 2) + 4;
        if (fi->metaLine[0]) { text_draw(fi->metaLine, tx, ty, F_TINY + 1, 500, TXT2, 0, tw, ALIGN_START); ty += text_line_height(F_TINY + 1) + 6; }
        if (fcast[0]) {
          char cl[240]; snprintf(cl, sizeof cl, "%s: %s", T("Starring"), fcast);
          text_draw_wrapped(cl, tx, ty, tw, 2, F_TINY + 1, 500, WHITE_A(212), 0, ALIGN_START, 26);
        } else if (fDesc[0]) {
          text_draw_wrapped(fDesc, tx, ty, tw, 2, F_TINY + 1, 400, TXT2, 0, ALIGN_START, 26);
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
static int ex_key(int k) {
  if (k == K_BACK) {
    if (EX.pickCat) { EX.pickCat = 0; return 1; }
    if (EX.pickGenre) { EX.pickGenre = 0; return 1; }
    if (EX.extraPick >= 0) { EX.extraPick = -1; return 1; }
  }
  return 0;
}
static void ex_on_close(void) { EX.open = 0; EX.pickCat = 0; EX.pickGenre = 0; EX.extraPick = -1; EX.gen++; ex_clear_cur_parts(); }
static const PhSheet exSheet = { ex_draw, ex_key, ex_on_close, 1120.0f, NULL };
static void explore_open(const char *preferType, const char *preferCatTitle) {
  EX.nTypes = sb_disc_types(EX.types, 16);
  if (EX.nTypes <= 0) return;
  EX.pickCat = 0; EX.pickGenre = 0; EX.extraPick = -1; EX.curGenre = -1; EX.customGenre[0] = 0; EX.open = 1;
  memset(&EX.sType, 0, sizeof EX.sType); memset(&EX.sAdd, 0, sizeof EX.sAdd); memset(&EX.sSub, 0, sizeof EX.sSub);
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
