/* Who's watching? (see whos.h). One overlay with three faces of its own: the row of faces (and Manage), the lock's pad,
   a profile's editor; and a second, small one: the top bar's strip. Everything a profile is comes from
   core/profiles.c; this file only shows it and asks for changes. Words are names only. */
#include "core/stremio.h"
#include "screens/whos.h"
#include "screens/player.h"
#include "screens/welcome.h"
#include "core/profiles.h"
#include "core/app.h"
#include "core/keys.h"
#include "core/hit.h"
#include "core/i18n.h"
#include "core/store.h"
#include "core/anim.h"
#include "ui/gfx.h"
#include "ui/text.h"
#include "ui/face.h"
#include "ui/orbs.h"
#include "ui/icon.h"
#include "ui/osk.h"
#include "ui/sound.h"
#include "ui/widgets.h"
#include "platform/plat.h"
#include <SDL2/SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FD 220.0f        /* a face on the page */
#define FGAP 64.0f
#define ROWY 540.0f      /* the faces' centre line */
#define NAMEPX 32
#define ED_FACE 380.0f   /* the editor's face */
#define BARD 76.0f       /* the top bar's: as big as Settings' and Search's circles */

enum { M_PICK, M_LOCK, M_EDIT };
enum { LP_CHOOSE, LP_EDIT, LP_SET, LP_ACT };               /* what a right code opens (LP_ACT: an action asked for elsewhere, whos_lock_then) */
static void (*lockThen)(void); /* (LP_ACT: what the right code does, the page closed) */
enum { ER_NAME = -1, ER_FACE, ER_COL, ER_KIDS, ER_ORDER, ER_LOCK, ER_DEL, ER_N };  /* the editor's rows; ER_NAME: the name under the big face */
typedef struct { float s, v; } Spring;
static void spring_step(Spring *p, float to, float dt) { const float k = 210, c = 19; if (dt > 0.05f) dt = 0.05f; p->v += (k * (to - p->s) - c * p->v) * dt; p->s += p->v * dt; }
static struct {
  int open, closing, mode, manage, onManage, sel, from; double openAt, closeAt;
  Tween in, modeK, manK; Nudge nudge; Orbs co; float glow[3];
  Spring grow[PROF_MAX + 1]; double blinkAt[PROF_MAX + 1]; float blink[PROF_MAX + 1], look[PROF_MAX + 1];
  int holding; double okAt;
  /* the lock */
  char lockId[12]; int lockFor, nd, pad; char dig[5]; Timer1 shake; Tween squint;
  /* the editor */
  char edId[12]; int isNew, row, sub, gsel; double delArm, edAt; float efx, efy, efd; char name[64]; unsigned seed; int pal; Osk osk; int typing; double delAt; int delHold; Tween subK;
  /* choosing: the face flies to the top bar */
  int choosing; double chooseAt; float fx, fy, fd; char chosen[12];
  int prev; double modeAt; double lockAt; float lfx, lfy, lfd; /* the page before (crossfading out), since when; the lock's face from where it was */
  Tween fT[PROF_MAX + 1], fR[ER_N], fName, fC[FACE_KINDS], fK[12]; /* focus, each in its place: tiles, rows, the name, grid cells, pad keys */
  int startShown;
} W;
static Screen page, strip;

/* ---- the colours the glows take, gliding ---- */
static void glow_target(uint32_t c, float dt) { float t[3] = { (float)((c >> 16) & 255), (float)((c >> 8) & 255), (float)(c & 255) }, k = dt > 0 ? fminf(1, dt * 4) : 1; for (int i = 0; i < 3; i++) W.glow[i] += (t[i] - W.glow[i]) * k; }
static uint32_t glow_col(float m) { return RGBA((int)(W.glow[0] * m), (int)(W.glow[1] * m), (int)(W.glow[2] * m), 255); }
static uint32_t th_col(void) { uint32_t c = glow_col(1.0f); float l = (0.2126f * ((c >> 16) & 255) + 0.7152f * ((c >> 8) & 255) + 0.0722f * (c & 255)) / 255; return l < 0.55f ? col_mix(c, 0xffffffffu, 0.55f - l * 0.5f) : c; }
#define TH (th_col()) /* every highlight here: the face's colour, as the glows (a dark one lightened, so a ring shows on the page) */
static uint32_t th_a(float a) { return col_alpha(TH, a); }

/* ---- the tiles of the row: every profile, then Add when under five ---- */
static int tiles(void) { int n = profiles_count(); return n + (n < PROF_MAX ? 1 : 0); }
static int is_add(int i) { return i >= profiles_count(); }
static float tile_x(int i) { int n = tiles(); float tot = n * FD + (n - 1) * FGAP, x = SB_W / 2 - tot / 2 + FD / 2 + i * (FD + FGAP); return app_rtl() ? SB_W - x : x; }
static int index_of(const char *id) { for (int i = 0; i < profiles_count(); i++) if (!strcmp(profiles_at(i)->id, id)) return i; return 0; }
static const char *name_of(const Profile *p) { static char b[4][64]; static int k; k = (k + 1) & 3; if (!p->name[0]) return "\xe2\x80\xa2"; profiles_short(p->name, b[k], sizeof b[k]); return b[k]; } /* (8 characters at most: an older, longer one shown cut) */

/* ---- the pages: one at a time, crossfading (the one before fades out as the new one comes in) ---- */
#define XF 0.3 /* the crossfade */
static void set_mode(int m) { if (W.mode != m) { W.prev = W.mode; W.mode = m; W.modeAt = app_now(); } }
static float xf_t(void) { return ease_apply(EASE_CSS_EASE, clampf((float)((app_now() - W.modeAt) / XF), 0, 1)); }
static float fa(Tween *t, int on) { tween_to(t, on ? 1.0f : 0.0f, on ? 0.16f : 0.22f, EASE_OUT); tween_tick(t, app_dt()); return t->v; } /* (a focus, in place: in quickly, out a touch slower) */
/* ---- opening, closing ---- */
static void start_text(int on) { if (plat_text_input()) { if (on) SDL_StartTextInput(); else SDL_StopTextInput(); } else if (on) osk_open(&W.osk); else osk_close(&W.osk); W.typing = on; }
static void open_page(int mode) {
  if (!W.open) { memset(&W.grow, 0, sizeof W.grow); W.openAt = app_now(); tween_set(&W.in, 0); orbs_place(&W.co, 0, 1.8f); uint32_t g = face_glow(0, profiles_at(0)->pal); W.glow[0] = (g >> 16) & 255; W.glow[1] = (g >> 8) & 255; W.glow[2] = g & 255; }
  W.open = 1; W.closing = 0; W.choosing = 0; W.mode = W.prev = mode; W.modeAt = 0; W.holding = 0; tween_to(&W.in, 1, 0.45f, EASE_OUT); tween_set(&W.modeK, 0); tween_to(&W.modeK, 1, 0.4f, EASE_OUT);
  for (int i = 0; i <= PROF_MAX; i++) W.blinkAt[i] = app_now() + 1.5 + i * 0.7;
  app_overlay = &page; }
static void finish(void) { W.open = W.closing = W.choosing = 0; if (W.typing) start_text(0); if (app_overlay == &page) app_overlay = NULL; face_cache_clear(); }
static void close_page(void) { if (!W.open || W.closing) return; W.closing = 1; W.closeAt = app_now(); tween_to(&W.in, 0, 0.3f, EASE_CSS_EASE); orbs_push(&W.co, ORB_BACK, 0.6f); }
void whos_open(int manage) { (void)manage; if (player_open()) return; W.from = 1; W.sel = index_of(profiles_active()); W.onManage = 0; W.manage = 0; open_page(M_PICK); }
int whos_is_open(void) { return W.open; }
int whos_start_done(void) { return W.startShown; } /* (the start's Who's watching settled: shown, or not to be shown) */
int whos_covers(void) { return W.open && !W.closing && !W.choosing && W.in.v >= 0.999f; }

/* every start (and every sign-in): after the splash, before anything else asks for the screen (a phone's play goes first); one profile too */
static int rsPending; static void remote_switch_now(void); /* (a phone's switch waiting for the film to close) */
void whos_tick(void) {
  if (rsPending && !player_open() && !profiles_switching()) remote_switch_now(); /* (the film closed: the phone's switch now) */
  if (SCR == SCR_LOGIN) { W.startShown = 0; return; } /* (signing in: the page comes once Home is there, as at a start) */
  if (W.startShown || !app_splash_done) return;
  if (!profiles_on() || !profiles_ask_at_start()) { if (app_splash_done) W.startShown = 1; return; }
  if (app_launch_cast || player_open() || SCR == SCR_LOGIN || app_overlay || welcome_is_open()) { if (app_launch_cast || player_open()) W.startShown = 1; return; }
  W.startShown = 1; W.from = 0; W.sel = index_of(profiles_active()); W.onManage = 0; W.manage = 0; open_page(M_PICK); tween_set(&W.in, 1); W.openAt = app_now() + 0.45; } /* (the faces a moment later: the app's first busy second passes behind the still page) */

/* ---- choosing ---- */
void whos_bar_target(float *cx, float *cy, float *d) { app_clock_face_slot(cx, cy, d); } /* (in the clock's glass) */
static void choose(const char *id) {
  if (strcmp(id, profiles_active()) && !profiles_use(id)) return; /* (a switch already on its way) */
  int i = index_of(id); W.choosing = 1; W.chooseAt = 0; W.fx = tile_x(i); W.fy = ROWY; W.fd = FD * (W.grow[i].s ? W.grow[i].s : 1); snprintf(W.chosen, sizeof W.chosen, "%s", id);
  if (W.mode == M_LOCK) { W.fy = 300; W.fd = FD; }
  sound_play(SND_PROFILE); fprintf(stderr, "[whos] chose %s\n", id); } /* (the page goes once the switch is done: its one long frame, language and boards made again, hidden behind the page) */
static void choose_go(void) { W.chooseAt = app_now(); W.closing = 1; W.closeAt = app_now(); tween_to(&W.in, 0, 0.5f, EASE_IN_OUT); orbs_push(&W.co, ORB_DONE, 1);
  if (W.from == 0) app_reveal_start(); } /* (the cold start: the page rises in behind the face) */
static int may_skip_lock(const char *id, int forEdit) { (void)forEdit; return !profiles_locked(id); } /* (a locked profile asks for its code every time: to be chosen, to be edited, the one in use and main too) */
static void lock_open(const char *id, int forWhat) { W.lockAt = app_now(); W.lfx = W.mode == M_PICK ? tile_x(index_of(id)) : W.mode == M_EDIT ? (app_rtl() ? SB_W - 520 : 520) : SB_W / 2; W.lfy = W.mode == M_PICK ? ROWY : W.mode == M_EDIT ? 470 : 300; W.lfd = W.mode == M_EDIT ? ED_FACE : FD; snprintf(W.lockId, sizeof W.lockId, "%s", id); W.lockFor = forWhat; W.nd = 0; W.dig[0] = 0; W.pad = 4; set_mode(M_LOCK); tween_set(&W.squint, 0); }

/* ---- the editor ---- */
static void edit_open(const char *id) {
  if (profiles_kids_active() && (!id || strcmp(id, profiles_active()))) { toast(T("Switch to a parent profile to edit profiles"), 2800, NULL); return; } /* a child edits only their own face/name, never another profile or a new one */
  /* the face grows out of where it was (its tile, the lock's face, the Add tile) into the editor's */
  if (W.mode == M_LOCK) { W.efx = SB_W / 2; W.efy = 300; W.efd = FD; } else { int i = id ? index_of(id) : profiles_count(); W.efx = tile_x(i); W.efy = ROWY; W.efd = FD * (i <= PROF_MAX && W.grow[i].s > 0.5f ? W.grow[i].s : 1); }
  W.edAt = app_now(); W.isNew = !id; W.row = id ? ER_FACE : ER_NAME; W.sub = 0; W.delHold = 0; W.edId[0] = 0;
  if (id) { const Profile *p = profiles_get(id); if (!p) return; snprintf(W.edId, sizeof W.edId, "%s", id); profiles_short(p->name, W.name, sizeof W.name); W.seed = p->seed; W.pal = p->pal; }
  else { /* a new one: the next starter no one has, a palette no one has */
    W.name[0] = 0; W.seed = face_starters[0]; W.pal = 0;
    for (int s = 0; s < FACE_STARTERS; s++) { int used = 0; for (int i = 0; i < profiles_count(); i++) if (face_kind(profiles_at(i)->seed) == (int)face_starters[s]) used = 1; if (!used) { W.seed = face_starters[s]; break; } }
    for (int c = 0; c < FACE_PALETTES; c++) { int pc = (c * 7) % FACE_PALETTES, used = 0; for (int i = 0; i < profiles_count(); i++) if (profiles_at(i)->pal == pc) used = 1; if (!used) { W.pal = pc; break; } } } /* (7 and 20 share nothing: every colour comes in turn) */
  W.gsel = 0;
  set_mode(M_EDIT); tween_set(&W.subK, 0);
  if (W.isNew) start_text(1); }
static float fromX, fromY, fromD; /* (where Settings drew the face: the editor's grows out of it) */
void whos_edit_from(const char *id, float x, float y, float d) { fromX = x; fromY = y; fromD = d; whos_edit(id); fromD = 0; }
/* a locked profile chosen in the clock's strip: its code pad at once, over the page it was chosen on (Who's watching
   never shows on the way); the face rises from where it was in the strip */
void whos_lock_from(const char *id, float x, float y, float d) {
  if (player_open() || !profiles_get(id)) return; int fresh = !W.open;
  if (fresh) { W.from = 3; W.sel = index_of(id); W.manage = 0; open_page(M_PICK); }
  lock_open(id, LP_CHOOSE); if (fresh) { W.prev = W.mode; W.modeAt = 0; W.lfx = x; W.lfy = y; W.lfd = d; } }
/* a locked profile's code asked before an action elsewhere (Settings' Log out, main locked, another in use): its pad over
   the page it was asked on; the right code closes it and does the action, Back closes it and does nothing */
void whos_lock_then(const char *id, void (*then)(void)) {
  if (player_open() || !profiles_get(id) || W.open) return;
  W.from = 3; W.sel = index_of(id); W.manage = 0; open_page(M_PICK); lockThen = then; lock_open(id, LP_ACT); W.prev = W.mode; W.modeAt = 0; W.lfx = SB_W / 2; W.lfy = 300; W.lfd = FD; }
void whos_edit(const char *id) { if (player_open()) return; int fresh = !W.open;
  if (fresh) { W.from = 2; W.sel = id ? index_of(id) : profiles_count(); W.manage = 0; open_page(M_PICK); }
  if (id && !may_skip_lock(id, 1)) lock_open(id, LP_EDIT); else edit_open(id);
  /* from Settings: the editor (or its lock) is the page itself, fading in with the face already in its place; Who's
     watching is never drawn on the way (it flashed, whole screen, as the editor crossfaded in from it) */
  if (fresh) { W.prev = W.mode; W.modeAt = 0;
    if (W.mode == M_LOCK) { W.lfx = fromD > 0 ? fromX : SB_W / 2; W.lfy = fromD > 0 ? fromY : 300; W.lfd = fromD > 0 ? fromD : FD; }
    else { W.efx = fromD > 0 ? fromX : app_rtl() ? SB_W - 520 : 520; W.efy = fromD > 0 ? fromY : 470; W.efd = fromD > 0 ? fromD : ED_FACE; } } }
static int edit_rows(void) { return W.isNew ? 0 : !strcmp(W.edId, PROF_MAIN) ? ER_DEL : ER_N; } /* (a new one: its name first, the rows once it is made) */
static void edit_back(void) { if (W.typing) start_text(0); if (W.edId[0]) W.sel = index_of(W.edId); W.sub = 0; tween_set(&W.subK, 0);
  W.efx = tile_x(W.sel); W.efy = ROWY; W.efd = FD * 1.18f; /* (the face goes back into its tile as the page crossfades) */
  if (W.from == 2) { close_page(); return; } set_mode(M_PICK); }
static void name_done(void) {
  char nm[64]; snprintf(nm, sizeof nm, "%s", W.name); char *s = nm; while (*s == ' ') s++; size_t n = strlen(s); while (n && s[n - 1] == ' ') s[--n] = 0;
  if (!n) { nudge_start(&W.nudge, K_RIGHT); return; }
  start_text(0);
  if (W.isNew) { char id[12]; if (!profiles_add(s, W.seed, W.pal, id, sizeof id)) { edit_back(); return; } snprintf(W.edId, sizeof W.edId, "%s", id); W.isNew = 0; W.row = ER_FACE; W.edAt = app_now() - 0.5; orbs_push(&W.co, ORB_DONE, 1); } /* (its rows come in now) */
  else profiles_rename(W.edId, s); }
static int cps(const char *s) { int n = 0; for (; *s; s++) if (((unsigned char)*s & 0xc0) != 0x80) n++; return n; }
static void edit_text(const char *u) { if (!W.typing) return; size_t n = strlen(W.name); if (!strcmp(u, "\b")) { while (n && ((unsigned char)W.name[n - 1] & 0xc0) == 0x80) n--; if (n) n--; W.name[n] = 0; return; } /* (the TV keyboard's delete: #113) */ for (const char *p = u; *p; p++) { if ((unsigned char)*p < 0x20 || n >= 60) continue; if (((unsigned char)*p & 0xc0) != 0x80 && cps(W.name) >= PROF_NAME_MAX) { nudge_start(&W.nudge, K_RIGHT); break; } W.name[n++] = *p; W.name[n] = 0; } } /* (8 characters at most) */

/* Delete fills over 1.4 s of a held OK (twice the other holds): a quick press, or two, never gets there */
static float del_k(void) { float x = (float)((app_now() - W.delAt - 0.2) / 1.2); return x < 0 ? 0 : x > 1 ? 1 : x; }
static void del_now(void) { char id[12]; snprintf(id, sizeof id, "%s", W.edId); W.edId[0] = 0; W.delArm = 0; if (profiles_delete(id)) fprintf(stderr, "[whos] deleted %s\n", id); W.sel = 0; edit_back(); orbs_push(&W.co, ORB_DONE, 1); }
/* ---- keys ---- */
static void pick_ok(int i) {
  if (is_add(i)) { edit_open(NULL); return; }
  const Profile *p = profiles_at(i); if (!p) return;
  if (!p->kids && profiles_kids_active() && !profiles_locked(p->id)) { toast(T("Ask a parent to enter their PIN to leave Kids mode"), 3000, NULL); return; } /* (leaving Kids mode needs a locked parent profile) */
  if (may_skip_lock(p->id, 0)) choose(p->id); else lock_open(p->id, LP_CHOOSE); }
static void lock_digit(int d) {
  if (profiles_pin_wait() > 0 && W.lockFor != LP_SET) { nudge_start(&W.nudge, K_RIGHT); return; }
  if (W.nd >= 4) return; W.dig[W.nd++] = (char)('0' + d); W.dig[W.nd] = 0; if (W.nd < 4) return;
  if (W.lockFor == LP_SET) { profiles_set_pin(W.edId, W.dig); orbs_push(&W.co, ORB_DONE, 1); W.row = ER_LOCK; W.efx = SB_W / 2; W.efy = 300; W.efd = FD; W.edAt = app_now() - 0.3; set_mode(M_EDIT); return; }
  if (profiles_check_pin(W.lockId, W.dig)) { profiles_pin_right(); if (W.lockFor == LP_ACT) { void (*t)(void) = lockThen; lockThen = NULL; close_page(); if (t) t(); return; } if (W.lockFor == LP_CHOOSE) choose(W.lockId); else edit_open(W.lockId); return; }
  profiles_pin_wrong(); timer_start(&W.shake, 0.7f); tween_set(&W.squint, 1); tween_to(&W.squint, 0, 1.2f, EASE_IN_OUT); W.nd = 0; W.dig[0] = 0; }
static void lock_key_pad(void) { int r = W.pad / 3, c = W.pad % 3; if (r < 3) lock_digit(r * 3 + c + 1); else if (c == 1) lock_digit(0); else if (c == 2 && W.nd) W.dig[--W.nd] = 0; }
static int key(int k) {
  if (W.closing || W.choosing || app_now() - W.modeAt < XF * 0.6) return 1; /* (a key during a crossfade: let it land first) */
  if (W.mode == M_LOCK) {
    if (k == K_BACK) { lockThen = NULL; if (W.lockFor == LP_SET) { W.efx = SB_W / 2; W.efy = 300; W.efd = FD; W.edAt = app_now() - 0.3; set_mode(M_EDIT); } else if (W.from >= 2) close_page(); else set_mode(M_PICK); return 1; } /* (opened from Settings or the clock's strip: Back goes back there, never to Who's watching) */
    int r = W.pad / 3, c = W.pad % 3;
    if (k == K_LEFT && c > 0) W.pad--; else if (k == K_RIGHT && c < 2) W.pad++; else if (k == K_UP && r > 0) W.pad -= 3; else if (k == K_DOWN && r < 3) W.pad += 3;
    else if (k == K_OK) lock_key_pad(); else nudge_start(&W.nudge, k);
    return 1; }
  if (W.mode == M_EDIT) {
    if (W.typing && !plat_text_input()) { /* the TV's keyboard: Back leaves it (a new profile: not made), its own key erases; Done with no name leaves too */
      int empty = 1; for (const char *q = W.name; *q; q++) if (*q != ' ') empty = 0;
      if (k == K_BACK || (k == K_OK && W.osk.r == 4 && W.osk.c >= 3 && empty)) { if (W.isNew) edit_back(); else { start_text(0); const Profile *p = profiles_get(W.edId); if (p) snprintf(W.name, sizeof W.name, "%s", p->name); } return 1; }
      if (k == K_OK && W.osk.r < 4 && cps(W.name) >= PROF_NAME_MAX) { nudge_start(&W.nudge, K_RIGHT); return 1; } /* (8 characters at most) */
      if (osk_key(&W.osk, k, W.name, 61) == 2) name_done(); return 1; }
    if (W.typing) { if (k == K_OK) name_done();
      else if (k == K_BACK) { size_t n = strlen(W.name); if (n) { n--; while (n && (W.name[n] & 0xc0) == 0x80) n--; W.name[n] = 0; } /* (a letter erased, as the sign-in's fields) */
        else { start_text(0); if (W.isNew) edit_back(); } } /* (empty: Back leaves the name) */
      return 1; }
    if (W.sub) { /* the grid of faces (4 x 4) or of colours (4 x 3) */
      int n = W.row == ER_FACE ? FACE_KINDS : FACE_PALETTES, cols = 4, g = W.gsel;
      if (k == K_BACK) { W.sub = 0; tween_to(&W.subK, 0, 0.3f, EASE_OUT); return 1; }
      if (k == K_LEFT && g % cols) g--; else if (k == K_RIGHT && g % cols < cols - 1 && g + 1 < n) g++; else if (k == K_UP && g >= cols) g -= cols; else if (k == K_DOWN && g + cols < n) g += cols;
      else if (k == K_OK) {
        if (W.row == ER_FACE) W.seed = face_starters[g]; else W.pal = g; profiles_set_face(W.edId, W.seed, W.pal); W.sub = 0; tween_to(&W.subK, 0, 0.3f, EASE_OUT); orbs_push(&W.co, ORB_DONE, 0.8f); return 1; }
      else { nudge_start(&W.nudge, k); return 1; }
      W.gsel = g; return 1; }
    int n = edit_rows();
    if (k == K_BACK) { edit_back(); return 1; }
    if (W.row == ER_NAME) { if ((k == K_RIGHT || k == K_DOWN) && n) W.row = ER_FACE; else if (k == K_OK) start_text(1); else nudge_start(&W.nudge, k); return 1; } /* (the name under the face: OK to type) */
    if (W.row == ER_ORDER && (k == K_LEFT || k == K_RIGHT)) { /* (the order of the faces: moved a place at a time) */
      if (profiles_move(W.edId, k == K_RIGHT ? 1 : -1)) { W.sel = index_of(W.edId); orbs_push(&W.co, ORB_DONE, 0.7f); sound_play(SND_TOGGLE); }
      else nudge_start(&W.nudge, k);
      return 1; }
    if (k == K_LEFT || (k == K_UP && W.row == 0)) W.row = ER_NAME;
    else if (k == K_UP && W.row > 0) W.row--; else if (k == K_DOWN && W.row < n - 1) W.row++;
    else if (k == K_OK) {
      if (0) {}
      else if (W.row == ER_FACE || W.row == ER_COL) { W.sub = 1; W.gsel = W.row == ER_COL ? W.pal : face_kind(W.seed); tween_to(&W.subK, 1, 0.35f, EASE_OUT); }
      else if (W.row == ER_KIDS) { const Profile *p = profiles_get(W.edId); if (p) { int on = !p->kids; if (on && !profiles_other_locked(W.edId)) toast(T("Set a PIN on a parent profile first to lock Kids mode"), 3200, NULL); else if (profiles_set_kids(W.edId, on)) { sound_play(SND_TOGGLE); orbs_push(&W.co, on ? ORB_OK : ORB_BACK, 0.8f); } else toast(T("Only a parent profile can change Kids mode"), 2600, NULL); } }
      else if (W.row == ER_ORDER) nudge_start(&W.nudge, K_LEFT);
      else if (W.row == ER_LOCK) { if (profiles_locked(W.edId)) { profiles_set_pin(W.edId, NULL); orbs_push(&W.co, ORB_OK, 0.8f); } else lock_open(W.edId, LP_SET); /* (as every lock opens: the face rises from the editor, the pad comes in) */ }
      else if (W.row == ER_DEL) { W.delHold = 1; W.delAt = app_now(); sound_play(SND_HOLD); } } /* (only a long hold deletes: a press just shows how) */
    else nudge_start(&W.nudge, k);
    return 1; }
  /* the row of faces */
  int n = tiles();
  if (k == K_BACK) { if (W.from == 0 && profiles_locked(profiles_active())) return 1; close_page(); return 1; } /* (the start's page, a locked person in use: Back does not leave them in use without their code) */
  if (k == K_LEFT && W.sel > 0) W.sel--; else if (k == K_RIGHT && W.sel < n - 1) W.sel++;
  else if (k == K_OK) { if (is_add(W.sel)) pick_ok(W.sel); else { W.holding = 1; W.okAt = app_now(); } }
  else nudge_start(&W.nudge, k);
  return 1; }
static void text_in(const char *u) {
  if (W.mode == M_EDIT) { edit_text(u); return; }
  if (W.mode == M_LOCK) for (const char *p = u; *p; p++) if (*p >= '0' && *p <= '9') lock_digit(*p - '0'); } /* (the remote's number keys) */
static int origin(float *x, float *y) { if (W.mode == M_PICK) { *x = tile_x(W.sel); *y = ROWY; return 1; } if (W.mode == M_LOCK) { *x = (float)W.pad; *y = 700; return 1; } *x = (float)(W.row * 100 + W.gsel); *y = W.sub ? 1 : 0; return 1; }

static void tick(float dt) {
  if (W.choosing && W.chooseAt == 0 && !profiles_switching()) choose_go();
  tween_tick(&W.in, dt); tween_tick(&W.modeK, dt); tween_tick(&W.manK, dt); tween_tick(&W.squint, dt); tween_tick(&W.subK, dt); timer_tick(&W.shake, dt); nudge_tick(&W.nudge, dt); osk_tick(&W.osk, dt);
  orbs_step(&W.co, dt, 0, W.closing ? 1.6f : 1 + (1 - W.in.v) * 0.8f, 2.6f);
  int n = tiles(); double now = app_now();
  for (int i = 0; i < n && i <= PROF_MAX; i++) { int f = W.mode == M_PICK && i == W.sel; spring_step(&W.grow[i], f ? 1.18f : 1.0f, dt);
    if (now >= W.blinkAt[i]) { W.blink[i] = 1; W.blinkAt[i] = now + 2.4 + (double)((unsigned)(now * 977 + i * 131) % 2600) / 1000; } W.blink[i] = fmaxf(0, W.blink[i] - dt / 0.16f);
    float want = i == W.sel ? 0 : (tile_x(W.sel) > tile_x(i) ? 0.9f : -0.9f); W.look[i] += (want - W.look[i]) * fminf(1, dt * 7); }
  { const Profile *p = W.mode == M_PICK && !is_add(W.sel) ? profiles_at(W.sel) : profiles_get(W.mode == M_LOCK ? W.lockId : W.edId);
    glow_target(face_glow(0, W.mode == M_EDIT ? (W.sub && W.row == ER_COL ? W.gsel : W.pal) : p ? p->pal : 0), dt); } /* (choosing a colour: the page's glow follows the one the highlight is on) */
  if (W.holding) { float k = app_hold_k(W.okAt);
    if (W.mode != M_PICK) W.holding = 0;
    else if (!app_ok_down()) { W.holding = 0; if (k < 0.35f) pick_ok(W.sel); }
    else if (k >= 1) { W.holding = 0; const Profile *p = profiles_at(W.sel); if (p) { if (may_skip_lock(p->id, 1)) edit_open(p->id); else lock_open(p->id, LP_EDIT); } } }
  if (W.delHold) { float k = del_k();
    if (!app_ok_down()) { W.delHold = 0; if (k < 1) { W.delArm = app_now(); nudge_start(&W.nudge, K_RIGHT); } } /* (let go early: the row says Hold OK a moment; nothing is deleted) */
    else if (k >= 1) { W.delHold = 0; del_now(); } }
  if (W.delArm > 0 && (app_now() - W.delArm > 4 || W.row != ER_DEL || W.mode != M_EDIT)) W.delArm = 0;
  if (W.closing && now - W.closeAt > (W.choosing ? 0.62 : 0.32)) finish(); }
static float stag(double since, int i, float delay) { float e = (float)((app_now() - since - delay - 0.04 * i) / 0.26); return ease_apply(EASE_OUT, clampf(e, 0, 1)); } /* (each piece just after the one before: quiet) */

/* ---- drawing ---- */
static FaceLife life_of(int i, int focus) { FaceLife l = { 0 }; l.lookX = focus ? 0 : W.look[i]; l.lookY = focus ? 0.15f : 0.1f; l.blink = W.blink[i] > 0 ? sinf(W.blink[i] * 3.14159f) : 0; return l; }
static void dashed_disc(float cx, float cy, float r, uint32_t c) { for (int i = 0; i < 36; i++) { float a = i * 6.2832f / 36; gfx_circle(cx + cosf(a) * r, cy + sinf(a) * r, 2.6f, c); } }
static void hit_tile(int i, int b) { (void)b; if (W.mode == M_PICK) W.sel = i; }
static void hit_tile_act(int i, int b) { (void)b; if (W.mode == M_PICK && !W.closing) { W.sel = i; pick_ok(i); } }
/* the face in motion between pages: from (x0, y0, d0) to (x1, y1, d1) over the crossfade (or its own, slower, way) */
static float mv(double since, float dur) { return ease_apply(EASE_WEB, clampf((float)((app_now() - since) / dur), 0, 1)); }
static const char *ROWN[ER_N];
static void draw_row(float a, int hide) { /* hide: the tile whose face is moving elsewhere (-1 none) */
  int n = tiles(), rtl = app_rtl(); float hy = 300;
  { static unsigned warm; if (warm != i18n_gen() + 1 && app_now() > W.openAt + 0.8) { warm = i18n_gen() + 1; /* (the editor's words made now, invisibly, one frame: its first opening has nothing to make) */
      for (int r = 0; r < ER_N; r++) for (int w = 500; w <= 700; w += 200) text_draw(T(ROWN[r]), 0, 0, 32, w, 0x01ffffffu, 0, 300, ALIGN_LEFT);
      for (int i = 0; i < profiles_count(); i++) text_draw(name_of(profiles_at(i)), 0, 0, 40, 800, 0x01ffffffu, -0.3f, 560, ALIGN_CENTER); } }
  text_draw(T("Who's watching?"), SB_W / 2, hy - text_line_height(64) / 2.0f, 64, 800, WHITE_A(255), -0.5f, 0, ALIGN_CENTER);
  for (int i = 0; i < n; i++) {
    float cx = tile_x(i), s = W.grow[i].s > 0.5f ? W.grow[i].s : 1, d = FD * s, e = W.modeAt > 0 ? 1 : stag(W.openAt, i, 0.05f), up = 14 * (1 - e);
    int f = i == W.sel; float k = fa(&W.fT[i], f && W.mode == M_PICK), cy = ROWY + up + (f ? nudge_y(&W.nudge) : 0); cx += f ? nudge_x(&W.nudge) : 0;
    uint32_t nc = col_mix(WHITE_A(150), WHITE_A(255), k);
    gfx_opacity_push(e);
    if (is_add(i)) { uint32_t c = col_mix(WHITE_A(110), WHITE_A(235), k); dashed_disc(cx, cy, d / 2 - 4, c); gfx_rect(cx - 26, cy - 3, 52, 6, c); gfx_rect(cx - 3, cy - 26, 6, 52, c);
      text_draw(T("Add"), cx, ROWY + FD / 2 * 1.18f + 26, NAMEPX, k > 0.5f ? 700 : 500, nc, 0, FD + FGAP - 8, ALIGN_CENTER); }
    else if (i != hide) { const Profile *p = profiles_at(i); FaceLife l = life_of(i, f);
      if (k > 0.01f) gfx_ring_out(cx - d / 2 - 8, cy - d / 2 - 8, d + 16, d + 16, d / 2 + 8, 3, col_alpha(TH, k)); /* (the ring fades in on its own face) */
      gfx_shadow(cx - d / 2, cy - d / 2 + 14, d, d, d / 2, 40, BLACK_A(90));
      face_draw(p->seed, p->pal, cx, cy, d, &l, 1);
      if (f && W.holding) { float hp = app_hold_k(W.okAt); if (hp > 0) hold_trace_draw(cx - d / 2, cy - d / 2, d, d, d / 2, ease_apply(EASE_IN_OUT, hp)); }
      float ny = ROWY + FD / 2 * 1.18f + 26; text_draw(name_of(p), cx, ny, NAMEPX, k > 0.5f ? 700 : 500, nc, 0, FD + FGAP - 8, ALIGN_CENTER);
      if (p->kids) { const char *kl = T("KIDS"); float kw = text_width(kl, 16, 800, 0.8f) + 16; gfx_rrect(cx - kw / 2, ny + text_line_height(NAMEPX) + 10, kw, 24, 12, col_alpha(TH, 0.28f)); text_draw(kl, cx, ny + text_line_height(NAMEPX) + 10 + (24 - text_line_height(16)) / 2, 16, 800, TH, 0.8f, 0, ALIGN_CENTER); }
      if (profiles_locked(p->id)) icon_draw("pf_lock", cx - 13, ny + text_line_height(NAMEPX) + (p->kids ? 40 : 10), 26, col_mix(WHITE_A(120), WHITE_A(220), k)); }
    hit_add(cx - FD / 2, ROWY - FD / 2, FD, FD + 90, hit_tile, hit_tile_act, i, 0);
    gfx_opacity_pop(); }
  /* how to edit: hold OK on a face (the pencil, the remote's OK); it fades away on Add */
  { static Tween hA; float ha = fa(&hA, !is_add(W.sel)) * (W.modeAt > 0 ? 1 : stag(W.openAt, 0, 0.3f)); if (ha > 0.01f) { const char *hl = T("Hold OK"); float iw = 30, kw = key_hint(-9999, -9999, K_OK, hl, 0, 0), w = iw + 14 + kw, x = SB_W / 2 - w / 2, y = 880;
    gfx_opacity_push(0.8f * ha); icon_draw("pf_edit", rtl ? x + w - iw : x, y - iw / 2, iw, WHITE_A(200)); key_hint(rtl ? x + w - iw - 14 : x + iw + 14, y, K_OK, hl, WHITE_A(200), rtl); gfx_opacity_pop(); } }
  (void)a; }
static void hit_pad(int i, int b) { (void)b; W.pad = i; }
static void hit_pad_act(int i, int b) { (void)b; W.pad = i; lock_key_pad(); }
static void draw_lock(void) {
  const Profile *p = profiles_get(W.lockId); if (!p) return; float e = stag(W.lockAt, 0, 0.16f); /* (the dots after the face has risen; the keys one after another, below) */
  float kf = mv(W.lockAt, 0.42f), cx = W.lfx + (SB_W / 2 - W.lfx) * kf, cy = W.lfy + (300 - W.lfy) * kf; float hx = W.shake.on ? timer_x(&W.shake) : 1, turn = hx < 1 ? sinf(hx * 6.2832f * 2) * (1 - hx) * (1 - hx) : 0; /* a wrong code: the face shakes its head, twice, softer each way */
  FaceLife l = { turn * 0.9f, 0.2f, 0, W.squint.v, turn }; /* (from where it was up to the lock) */
  float fdd = W.lfd + (FD - W.lfd) * kf; face_draw(p->seed, p->pal, cx, cy, fdd, &l, 1); /* (and from its size there to the lock's) */
  text_draw(name_of(p), cx, cy + fdd / 2 + 18, NAMEPX, 700, WHITE_A(255), 0, 600, ALIGN_CENTER);
  cx = SB_W / 2; float wait = (float)profiles_pin_wait();
  gfx_opacity_push(e);
  for (int i = 0; i < 4; i++) { float dx = cx + (i - 1.5f) * 44, dy = 520; if (hx < 1) { float fo = 1 - ease_apply(EASE_OUT, clampf(hx / 0.6f, 0, 1)); gfx_ring(dx - 11, dy - 11, 22, 22, 11, 2, WHITE_A(150)); if (fo > 0) gfx_circle(dx, dy, 11 * (0.6f + 0.4f * fo), WHITE_A((int)(255 * fo))); continue; } /* (the dots empty softly, nothing shakes) */ if (i < W.nd) gfx_circle(dx, dy, 11, WHITE_A(wait > 0 ? 90 : 255)); else gfx_ring(dx - 11, dy - 11, 22, 22, 11, 2, WHITE_A(wait > 0 ? 60 : 150)); }
  if (wait > 0 && W.lockFor != LP_SET) { char b[16]; snprintf(b, sizeof b, "0:%02d", (int)ceilf(wait)); text_draw(b, cx, 548, 26, 600, WHITE_A(150), 0, 0, ALIGN_CENTER); }
  /* the pad: 1-9, then 0 and the backspace */
  const float bw = 108, bh = 76, g = 14; float px = cx - (3 * bw + 2 * g) / 2, py = 600;
  for (int i = 0; i < 12; i++) { if (i == 9) continue; int r = i / 3, c = i % 3; float x = px + c * (bw + g), y = py + r * (bh + g); int f = i == W.pad; if (app_rtl()) x = px + (2 - c) * (bw + g);
    float ki = stag(W.lockAt, i, 0.2f); y += 12 * (1 - ki); gfx_opacity_push(ki); /* (each key just after the one before) */
    float k = fa(&W.fK[i], f), s = (1 + 0.05f * k) * (0.94f + 0.06f * ki); if (f) { x += nudge_x(&W.nudge); y += nudge_y(&W.nudge); }
    gfx_scale_push(s, s, x + bw / 2, y + bh / 2); gfx_rrect(x, y, bw, bh, bh / 2, col_mix(WHITE_A(18), th_a(0.34f), k)); if (k > 0.01f) gfx_ring(x, y, bw, bh, bh / 2, 1.5f, col_alpha(TH, k)); /* (the key it is on grows a little and lights, in place) */
    if (i == 11) icon_draw("backspace", x + bw / 2 - 18, y + bh / 2 - 18, 36, WHITE_A(f ? 255 : 190));
    else { char d[4]; snprintf(d, sizeof d, "%d", i == 10 ? 0 : i + 1); text_draw(d, x + bw / 2, y + bh / 2 - text_line_height(36) / 2.0f, 36, 600, WHITE_A(f ? 255 : 210), 0, 0, ALIGN_CENTER); }
    gfx_scale_pop(); gfx_opacity_pop(); hit_add(x, y, bw, bh, hit_pad, hit_pad_act, i, 0); }
  gfx_opacity_pop(); }
static const char *ROWN[ER_N] = { "Face", "Colour", "Kids", "Order", "Lock", "Delete" };
/* a row's words: "Name" is a person's here (several languages say a title's name otherwise: its own key) */
static const char *row_t(int r) { if (r != ER_NAME) return T(ROWN[r]); /* (the name's own words, for the fit check) */ const char *t = T("Name (of a person)"); return strcmp(t, "Name (of a person)") ? t : "Name"; }
static int key(int k);
static void hit_row(int i, int b) { (void)b; if (W.mode == M_EDIT && !W.sub && !W.typing && i < edit_rows()) W.row = i; }
static void hit_row_act(int i, int b) { (void)b; if (W.mode != M_EDIT || W.sub || W.typing || i >= edit_rows()) return; W.row = i;
  if (i == ER_ORDER) { if (profiles_move(W.edId, 1)) { W.sel = index_of(W.edId); orbs_push(&W.co, ORB_DONE, 0.7f); } return; } /* (a tap on Order: one place later) */
  if (i == ER_DEL) return; /* (a tap only points at it: deleting stays a hold, as on the remote) */
  key(K_OK); }
static void hit_name(int i, int b) { (void)i; (void)b; if (W.mode == M_EDIT && !W.sub && !W.typing) W.row = ER_NAME; }
static void hit_name_act(int i, int b) { (void)i; (void)b; if (W.mode == M_EDIT && !W.sub && !W.typing) { W.row = ER_NAME; key(K_OK); } }
static void hit_cell(int i, int b) { (void)b; if (W.sub) W.gsel = i; }
static void hit_cell_act(int i, int b) { (void)b; if (W.sub) { W.gsel = i; key(K_OK); } }
static void draw_edit(int outgoing) {
  int rtl = app_rtl(); float lift = W.osk.a.v * (osk_height() + 40) * 0.55f;
  unsigned seed = W.sub && W.row == ER_FACE ? face_starters[W.gsel] : W.seed; int pal = W.sub && W.row == ER_COL ? W.gsel : W.pal; /* (the highlight shows it large at once) */
  float tx = rtl ? SB_W - 520 : 520, ty = 470 - lift, k = stag(W.edAt, 0, 0), kf = mv(W.edAt, 0.42f);
  float out = outgoing ? xf_t() : 0; if (outgoing) { kf = W.mode == M_LOCK ? 1 : 1 - mv(W.modeAt, (float)XF); k = 1 - out; } /* (going: the same way back, the face into its tile; to the lock: it stays, the lock takes it) */
  float fx = W.efx + (tx - W.efx) * kf, fy = W.efy + (ty - W.efy) * kf, fd = W.efd + (ED_FACE - W.efd) * kf; FaceLife l = { 0, 0.15f, 0, 0 }; /* (it grows out of its tile into its place) */
  float fa_ = outgoing && !W.edId[0] ? 1 - out : 1; /* (a new one left before it was made: it has no tile to land in, it fades as it goes) */
  if (outgoing && W.mode == M_LOCK) fa_ = 0; /* (going to the lock: the lock draws this face rising, from here) */
  if (fa_ > 0.001f) { gfx_shadow(fx - fd / 2, fy - fd / 2 + 18, fd, fd, fd / 2, 50, BLACK_A((int)(100 * kf * fa_))); face_draw(seed, pal, fx, fy, fd, &l, fa_); }
  /* the name under it: focused like a row (OK types), a pencil beside it */
  { const char *nm = W.name; float py = fy + fd / 2 + 36, ph = 72, tw = text_width(nm, 40, 800, -0.3f), pw = fmaxf(tw, 120) + 48 + 40, px = fx - pw / 2; int f = W.row == ER_NAME && !W.sub; float nk = fa(&W.fName, f || W.typing);
    gfx_opacity_push(k); if (f) px += nudge_x(&W.nudge); if (nk > 0.01f) { gfx_rrect(px, py, pw, ph, ph / 2, th_a(0.24f * nk)); gfx_ring(px, py, pw, ph, ph / 2, 1.5f, col_alpha(TH, nk)); }
    float nx = fx - 20 + (f ? nudge_x(&W.nudge) : 0); text_draw(nm, nx, py + ph / 2 - text_line_height(40) / 2.0f, 40, 800, WHITE_A(255), -0.3f, 560, ALIGN_CENTER);
    icon_draw("pf_edit", nx + fmaxf(tw, 120) / 2 + 16, py + ph / 2 - 14, 28, WHITE_A(f ? 255 : 150));
    if (W.typing && fmodf((float)app_now(), 1.0f) < 0.6f) gfx_rect(nx + tw / 2 + 4, py + 14, 3, ph - 28, TH);
    hit_add(px, py, pw, ph, hit_name, hit_name_act, 0, 0); gfx_opacity_pop(); }
  /* the rows (or, opened, the grid of faces / the colours), centred on the face's line */
  float rw = 600, rh = 88, rg = 14; int n = edit_rows(); float rx = rtl ? 180 : SB_W - 180 - rw, ry = ty - (n * rh + (n - 1) * rg) / 2;
  float sk = ease_apply(EASE_OUT, W.subK.v);
  if (sk < 0.99f) { gfx_opacity_push(1 - sk);
    for (int i = 0; i < n; i++) { float e = stag(W.edAt, i, 0.12f) * (1 - out); if (e <= 0.001f) continue; float y = ry + i * (rh + rg) + 10 * (1 - e); int f = i == W.row && !W.sub; float fk = fa(&W.fR[i], f && !outgoing), x = rx + (f ? nudge_x(&W.nudge) : 0); uint32_t red = RGB(0xff, 0x6b, 0x6b), tc = i == ER_DEL ? red : WHITE_A(255);
      gfx_opacity_push(e); float sc = 1 + 0.02f * fk; gfx_scale_push(sc, sc, x + rw / 2, y + rh / 2); /* (the row it is on lifts a little and lights, in place: nothing travels) */
      gfx_rrect(x, y, rw, rh, rh / 2, col_mix(WHITE_A(14), i == ER_DEL ? col_alpha(red, 0.22f) : th_a(0.24f), fk)); if (fk > 0.01f) gfx_ring(x, y, rw, rh, rh / 2, 1.5f, col_alpha(i == ER_DEL ? red : TH, fk));
      text_draw(row_t(i), rtl ? x + rw - 40 : x + 40, y + rh / 2 - text_line_height(32) / 2.0f, 32, fk > 0.5f ? 700 : 500, col_mix(col_alpha(tc, 0.75f), tc, fk), 0, rw * 0.5f, rtl ? ALIGN_RIGHT : ALIGN_LEFT);
      float vx = rtl ? x + 36 : x + rw - 36; /* what it is now, at the row's end */
      if (i == ER_FACE) face_draw(W.seed, W.pal, rtl ? vx + 26 : vx - 26, y + rh / 2, 56, NULL, 1);
      else if (i == ER_COL) { uint32_t g; face_colors(W.pal, &g, NULL); gfx_circle(rtl ? vx + 22 : vx - 22, y + rh / 2, 22, g); }
      else if (i == ER_KIDS) { const Profile *kp = W.edId[0] ? profiles_get(W.edId) : NULL; int on = kp && kp->kids;
        if (on) { const char *kl = T("KIDS"); float kw = text_width(kl, 20, 800, 1) + 20; gfx_rrect(rtl ? vx : vx - kw, y + rh / 2 - 15, kw, 30, 15, col_alpha(TH, 0.22f)); gfx_ring(rtl ? vx : vx - kw, y + rh / 2 - 15, kw, 30, 15, 1, col_alpha(TH, 0.55f)); text_draw(kl, (rtl ? vx : vx - kw) + kw / 2, y + rh / 2 - text_line_height(20) / 2, 20, 800, TH, 1, 0, ALIGN_CENTER); }
        else icon_draw("wn_people", rtl ? vx : vx - 34, y + rh / 2 - 17, 34, WHITE_A(120)); }
      else if (i == ER_ORDER) { icon_draw("lib_sort", rtl ? vx : vx - 34, y + rh / 2 - 17, 34, WHITE_A(185)); text_draw("\xe2\x80\xb9  \xe2\x80\xba", rtl ? vx + 28 : vx - 70, y + rh / 2 - text_line_height(26) / 2, 26, 700, WHITE_A(190), 0, 0, ALIGN_LEFT); }
      else if (i == ER_LOCK) icon_draw(W.edId[0] && profiles_locked(W.edId) ? "pf_lock" : "pf_unlock", rtl ? vx : vx - 34, y + rh / 2 - 17, 34, WHITE_A(profiles_locked(W.edId) ? 255 : 120));
      else if (i == ER_DEL) { if (W.delArm > 0) { key_hint(rtl ? x + rw - 40 : x + 40, y + rh + 34, K_OK, T("Hold OK"), WHITE_A(220), rtl); } /* (let go too early: Hold OK, a moment) */
        icon_draw("pf_delete", rtl ? vx : vx - 34, y + rh / 2 - 17, 34, red); if (W.delHold) { float hp = del_k(); if (hp > 0) hold_trace_draw(x, y, rw, rh, rh / 2, ease_apply(EASE_IN_OUT, hp)); } }
      gfx_scale_pop(); hit_add(x, y, rw, rh, hit_row, hit_row_act, i, 0); gfx_opacity_pop(); }
    gfx_opacity_pop(); }
  if (sk > 0.01f) { gfx_opacity_push(sk); int faces = W.row == ER_FACE, cnt = faces ? FACE_KINDS : FACE_PALETTES, rows = (cnt + 3) / 4; const float c = faces ? 112 : 84, g = faces ? 22 : 24; /* (twenty colours: five rows of four, as tall as the faces) */
    float gw = 4 * c + 3 * g, gh = rows * c + (rows - 1) * g, gx = rx + rw / 2 - gw / 2, gy = ty - gh / 2 + 16 * (1 - sk); /* (centred on the face's line) */
    for (int i = 0; i < cnt; i++) { int col = i % 4, r = i / 4; float x = gx + (rtl ? 3 - col : col) * (c + g) + c / 2, y = gy + r * (c + g) + c / 2; int f = i == W.gsel; if (f) { x += nudge_x(&W.nudge); y += nudge_y(&W.nudge); }
      float ck = fa(&W.fC[i], f && W.sub), cd = c * (1 + 0.1f * ck); /* (the cell it is on grows and rings, in place) */
      if (ck > 0.01f) gfx_ring_out(x - cd / 2 - 7, y - cd / 2 - 7, cd + 14, cd + 14, cd / 2 + 7, 3, col_alpha(TH, ck));
      if (faces) face_draw(face_starters[i], W.pal, x, y, cd, NULL, 1); else { uint32_t gc; face_colors(i, &gc, NULL); gfx_circle(x, y, cd / 2, gc); }
      hit_add(x - c / 2, y - c / 2, c, c, hit_cell, hit_cell_act, i, 0); }
    gfx_opacity_pop(); }
  if (W.osk.a.v > 0.001f) { float kw = 10 * 76 + 9 * 8; osk_draw(&W.osk, SB_W / 2 - kw / 2, SB_H - osk_height() - 50 + (1 - W.osk.a.v) * 40, kw); } }
static void draw_(void);
static void draw(void) { if (!W.open) return; int lv = gfx_live_shapes(1); draw_(); gfx_live_shapes(lv); } /* (its rings and shadows grow and move with the faces) */
static void draw_(void) {
  if (!W.open) return;
  float a = ease_apply(EASE_OUT, W.in.v);
  gfx_opacity_push(a); gfx_rect(0, 0, SB_W, SB_H, PAGE); orbs_draw_col(&W.co, 0.9f, glow_col(1.0f), glow_col(0.8f)); gfx_opacity_pop();
  if (!W.choosing || W.chooseAt == 0) { gfx_opacity_push(a);
    float t = W.modeAt > 0 ? xf_t() : 1; int moving = W.modeAt > 0 && app_now() - W.modeAt < XF; /* (the face still on its way between pages) */
    if (t < 1 && W.prev != W.mode) { gfx_opacity_push(1 - t); /* the page before, going */
      if (W.prev == M_PICK) draw_row(a, W.mode == M_EDIT ? (W.edId[0] ? index_of(W.edId) : -1) : W.mode == M_LOCK ? index_of(W.lockId) : -1);
      else if (W.prev == M_LOCK) draw_lock(); else if (W.prev == M_EDIT && W.mode != M_LOCK) { gfx_opacity_pop(); gfx_opacity_push(1); draw_edit(1); } else draw_edit(1);
      gfx_opacity_pop(); }
    gfx_opacity_push(t); float sc = 0.985f + 0.015f * t; gfx_scale_push(sc, sc, SB_W / 2, SB_H / 2);
    if (W.mode == M_PICK) draw_row(a, moving && W.prev == M_EDIT ? W.sel : -1); else if (W.mode == M_LOCK) draw_lock(); else draw_edit(0);
    gfx_scale_pop(); gfx_opacity_pop(); gfx_opacity_pop(); return; }
  /* chosen: the face flies to its place in the top bar while the page fades away under it */
  float t = clampf((float)((app_now() - W.chooseAt) / 0.55), 0, 1), k = ease_apply(EASE_IN_OUT, t); float tx, ty, td; whos_bar_target(&tx, &ty, &td);
  const Profile *p = profiles_get(W.chosen); if (!p) return; FaceLife l = { 0, 0.15f, 0, 0 };
  face_draw(p->seed, p->pal, W.fx + (tx - W.fx) * k, W.fy + (ty - W.fy) * k - sinf(k * 3.14159f) * 60, W.fd + (td - W.fd) * k, &l, 1 - 0.2f * fmaxf(0, t - 0.9f) * 10); }
static Screen page = { NULL, NULL, key, tick, draw, NULL, NULL, text_in, origin, NULL };

/* ---- the top bar's face and its strip ---- */
/* the face of the one watching in the top bar: as big as the corner circles, a soft rim, the accent's ring when focused;
   now and then it does something of its own (a hop, a look round, a double blink) so it reads as someone, not an icon */
static struct { int on, landed; double at, landAt; float sx, sy, sd; char id[12]; } X;
void whos_bar_face(float cx, float cy, float d, float focus) {
  if ((W.choosing && W.chooseAt > 0) || (X.on && !(X.landed && app_now() - X.landAt > 0.48))) return; /* (its own face is on its way there) */
  const Profile *p = profiles_get(profiles_active()); if (!p) return;
  /* now and then a look round or a double blink: alive, never moving from its place */
  static double funAt = 14, funGo; static int fun; double now = app_now(); if (now > funAt) { funGo = now; fun ^= 1; funAt = now + 24 + fmod(now * 7.3, 16); }
  float ft = (float)((now - funGo) / 1.3), lx = 0, bl = 0; if (ft >= 0 && ft < 1) { if (fun) lx = sinf(ft * 6.2832f) * 0.9f; else bl = (ft < 0.12f || (ft > 0.3f && ft < 0.42f)) ? 1 : 0; }
  float dd = d * (1 + 0.06f * focus); FaceLife l = { lx, 0.1f, bl, 0 }; face_draw(p->seed, p->pal, cx, cy, dd, &l, 1);
  if (focus > 0.01f) gfx_ring_out(cx - dd / 2 - 1, cy - dd / 2 - 1, dd + 2, dd + 2, dd / 2 + 1, 2.5f, col_alpha(0xffffffffu, 0.85f * focus)); }
/* ---- a switch from the clock: the face rises to the middle over a dimmed screen, the switch is made behind it, then
   it settles into the clock as the new person's page shows (a sound as it goes, a tap as it lands) ---- */
static Screen swapScr;
static int swap_key(int k) { (void)k; return 1; } /* (a moment: keys wait) */
static void swap_tick(float dt) { (void)dt; if (!X.on) return; double now = app_now();
  if (!X.landed && now - X.at > 0.55 && !profiles_switching()) { X.landed = 1; X.landAt = now; }
  if (X.landed && now - X.landAt > 0.5) { X.on = 0; if (app_overlay == &swapScr) app_overlay = NULL; } }
static void swap_draw_(void) {
  if (!X.on) return; double now = app_now(); const Profile *p = profiles_get(X.id); if (!p) { X.on = 0; return; }
  float in = mv(X.at, 0.45f), out = X.landed ? mv(X.landAt, 0.5f) : 0, veil = in * (1 - out);
  float bx, by, bd; whos_bar_target(&bx, &by, &bd); float mx = SB_W / 2, my = SB_H / 2 - 30, md = 300;
  gfx_rect(0, 0, SB_W, SB_H, col_alpha(PAGE, 0.92f * veil)); /* (the page dims behind the face) */
  float x = X.sx + (mx - X.sx) * in, y = X.sy + (my - X.sy) * in, d = X.sd + (md - X.sd) * in;
  if (X.landed) { x = mx + (bx - mx) * out; y = my + (by - my) * out - sinf(out * 3.14159f) * 40; d = md + (bd - md) * out; }
  float br = X.landed ? 0 : 0.5f + 0.5f * sinf((float)(now - X.at) * 5); /* (it breathes while the switch is made) */
  gfx_shadow(x - d / 2, y - d / 2 + 16, d, d, d / 2, 40 * veil + 1, BLACK_A((int)(120 * veil)));
  FaceLife l = { 0, 0.12f, 0, 0 }; face_draw(p->seed, p->pal, x, y, d * (1 + 0.015f * br), &l, 1);
  if (veil > 0.05f) text_draw(name_of(p), mx, my + md / 2 + 28 + (y - my), 40, 800, WHITE_A((int)(255 * veil)), -0.3f, 600, ALIGN_CENTER); }
static void swap_draw(void) { int lv = gfx_live_shapes(1); swap_draw_(); gfx_live_shapes(lv); }
static Screen swapScr = { NULL, NULL, swap_key, swap_tick, swap_draw, NULL, NULL, NULL, NULL, NULL };
static void swap_start(const char *id, float sx, float sy, float sd) {
  if (!profiles_use(id)) return; memset(&X, 0, sizeof X); X.on = 1; X.at = app_now(); X.sx = sx; X.sy = sy; X.sd = sd; snprintf(X.id, sizeof X.id, "%s", id);
  sound_play(SND_PROFILE); orbs_pulse(ORB_DONE, 1); app_overlay = &swapScr; } /* (its own chime as the face rises) */
/* ---- the quick switch: the other faces, floating under the clock (no panel), the pencil last for Who's watching ---- */
static struct { int open, closing, sel, n, idx[PROF_MAX + 1]; double at; Tween in, fS[PROF_MAX + 2]; Spring g[PROF_MAX + 2]; Nudge nudge; } S;
static void strip_close(void) { if (!S.open || S.closing) return; S.closing = 1; S.at = app_now(); tween_to(&S.in, 0, 0.18f, EASE_CSS_EASE); }
static int strip_key(int k) {
  if (S.closing) return 1; int rtl = app_rtl(); (void)rtl;
  if (k == K_BACK || k == K_UP) { strip_close(); return 1; }
  /* they run from the clock outward: Left goes further from it (Right, back toward it) */
  if (k == K_LEFT && S.sel < S.n) { S.sel++; sound_focus(); } else if (k == K_RIGHT && S.sel > 0) { S.sel--; sound_focus(); } else if (k == K_DOWN) { strip_close(); return 1; } /* (the tap of every move, as elsewhere) */
  else if (k == K_OK) { strip_close(); if (S.sel >= S.n) { whos_open(0); return 1; } const Profile *p = profiles_at(S.idx[S.sel]); if (!p) return 1;
    if (may_skip_lock(p->id, 0)) { float bx, by, bd; whos_bar_target(&bx, &by, &bd); float c = 84, g = 34, sx = app_rtl() ? bx + S.sel * (c + g) : bx - S.sel * (c + g), sy = by + bd / 2 + 26 + c / 2; S.open = S.closing = 0; if (app_overlay == &strip) app_overlay = NULL; swap_start(p->id, sx, sy, c); return 1; } else { float bx, by, bd; whos_bar_target(&bx, &by, &bd); float c = 84, g = 34, sx = app_rtl() ? bx + S.sel * (c + g) : bx - S.sel * (c + g), sy = by + bd / 2 + 26 + c / 2;
      strip_close(); whos_lock_from(p->id, sx, sy, c); } } /* (locked: its code pad straight away, the face rising from the strip; Back: where you were) */
  else nudge_start(&S.nudge, k);
  return 1; }
static void strip_tick(float dt) { tween_tick(&S.in, dt); nudge_tick(&S.nudge, dt); for (int i = 0; i <= S.n; i++) spring_step(&S.g[i], i == S.sel && !S.closing ? 1.12f : 1.0f, dt);
  if (S.closing && app_now() - S.at > 0.2) { S.open = S.closing = 0; if (app_overlay == &strip) app_overlay = NULL; } }
static void hit_strip(int i, int b) { (void)b; S.sel = i; }
static void strip_draw_(void);
static void strip_draw(void) { if (!S.open) return; int lv = gfx_live_shapes(1); strip_draw_(); gfx_live_shapes(lv); }
static void strip_draw_(void) {
  if (!S.open) return; int rtl = app_rtl(); float a = ease_apply(EASE_OUT, S.in.v), bx, by, bd; whos_bar_target(&bx, &by, &bd);
  const float c = 84, g = 34, cy0 = by + bd / 2 + 26 + c / 2; double t = app_now() - S.at;
  /* a soft shade under them, so names read over any backdrop (no box: it fades out at its edges) */
  { float w = (S.n + 1) * (c + g) + 80, x = rtl ? bx - bd / 2 - 40 : bx + bd / 2 + 40 - w; gfx_opacity_push(a * 0.9f); gfx_alpha_tex(gfx_radial_tex(), x - 60, cy0 - c, w + 120, c * 2 + 60, BLACK_A(150)); gfx_opacity_pop(); }
  for (int i = 0; i <= S.n; i++) { /* from the clock outward: 0 nearest */
    float cx = rtl ? bx + i * (c + g) : bx - i * (c + g), cy = cy0; int f = i == S.sel; if (f) cx += nudge_x(&S.nudge);
    float e = S.closing ? a : ease_apply(EASE_OUT_BACK, clampf((float)((t - 0.035 * i) / 0.26), 0, 1)), k = fa(&S.fS[i], f), d = c * (S.g[i].s > 0.5f ? S.g[i].s : 1) * (0.7f + 0.3f * e);
    gfx_opacity_push(clampf(e, 0, 1) * a);
    if (k > 0.01f) gfx_ring_out(cx - d / 2 - 1, cy - d / 2 - 1, d + 2, d + 2, d / 2 + 1, 3, col_alpha(0xffffffffu, 0.9f * k)); /* (on the circle itself) */
    if (i < S.n) { const Profile *p = profiles_at(S.idx[i]); gfx_shadow(cx - d / 2, cy - d / 2 + 8, d, d, d / 2, 22, BLACK_A(90)); face_draw(p->seed, p->pal, cx, cy, d, NULL, 1);
      text_draw(name_of(p), cx, cy0 + c / 2 + 12, 22, k > 0.5f ? 700 : 500, col_mix(WHITE_A(170), WHITE_A(255), k), 0, c + g - 6, ALIGN_CENTER);
      if (profiles_locked(p->id)) icon_draw("pf_lock", cx + d / 2 - 22, cy + d / 2 - 22, 22, WHITE_A(220)); }
    else { gfx_circle(cx, cy, d / 2, col_mix(WHITE_A(22), WHITE_A(48), k)); icon_draw("pf_edit", cx - 20, cy - 20, 40, col_mix(WHITE_A(180), WHITE_A(255), k)); } /* (the pencil: Who's watching, to change who and how) */
    hit_add(cx - c / 2, cy - c / 2, c, c + 40, hit_strip, NULL, i, 0); gfx_opacity_pop(); } }
static int strip_origin(float *x, float *y) { *x = (float)S.sel * 100; *y = 100; return 1; }
static Screen strip = { NULL, NULL, strip_key, strip_tick, strip_draw, NULL, NULL, NULL, strip_origin, NULL };
void whos_strip_open(void) { if (!profiles_on() || player_open()) return; S.n = 0; for (int i = 0; i < profiles_count() && S.n <= PROF_MAX; i++) if (strcmp(profiles_at(i)->id, profiles_active())) S.idx[S.n++] = i; /* (the one watching is in the clock already: only the others) */
  S.open = 1; S.closing = 0; S.sel = 0; S.at = app_now(); for (int i = 0; i <= PROF_MAX + 1; i++) { tween_set(&S.fS[i], i == 0); S.g[i].s = 1; S.g[i].v = 0; } tween_set(&S.in, 0); tween_to(&S.in, 1, 0.22f, EASE_OUT); app_overlay = &strip; }

/* ---- what a switch starts again: everything that keeps a person's state ---- */
void whos_person_refresh(void) {
  const char *lang = getenv("SB_LANG") ? getenv("SB_LANG") : store_get("uiLang", "auto"), *want = strcmp(lang, "auto") ? lang : i18n_tv_lang();
  if (strcmp(want, i18n_lang())) { i18n_init(plat_asset_dir(), lang); text_set_rtl(i18n_rtl()); text_gc(); topNav.laidOut = 0; } /* (this person's language against the one on screen: read again only when they differ; it once compared with what the switch before had set, and a language changed in Settings meanwhile stuck to the next person) */
  accent_apply(); app_refresh_boards();
  { static unsigned sig; unsigned s = sb_addons_sig(); if (sig && s != sig) { extern void board_addons_changed(void); board_addons_changed(); fprintf(stderr, "[profiles] this profile's addons differ: Home and Discover made again\n"); } sig = s; } } /* (addons on and off are a person's) */
void whos_init(void) { profiles_on_switch(whos_person_refresh); }
void profcarry_applied(void) { whos_person_refresh(); } /* (the account brought new preferences or profiles: the pages again, once) */
/* a cast that ended with nobody chosen: the page, the caster's face in focus (one OK; a locked one stays locked) */
/* a paired phone switched person (the phone asked for the code of a locked one already: the same key, so none here):
   the TV follows with the quick switch's motion from its clock, the chime and a word saying which phone; Who's
   watching open: that face chosen as if picked here; a film playing: it keeps its person, the switch waits for the
   player to close (the last asked for wins). Unknown or deleted: nothing (logged); the one in use: nothing */
static char rsId[12], rsPhone[48];
static void remote_switch_now(void) {
  rsPending = 0; const char *id = rsId; const Profile *p = profiles_get(id);
  if (!p || p->del) { fprintf(stderr, "[whos] a phone asked for an unknown person: nothing\n"); return; }
  if (!strcmp(id, profiles_active()) || profiles_switching()) return;
  char m[200]; snprintf(m, sizeof m, "%s", T2("{p} switched to {n}", "p", rsPhone[0] ? rsPhone : T("Your phone"), "n", name_of(p)));
  if (W.open && !W.closing && W.mode == M_PICK) { W.sel = index_of(id); choose(id); }
  else { if (S.open) { S.open = S.closing = 0; if (app_overlay == &strip) app_overlay = NULL; } if (app_overlay && app_overlay != &swapScr) app_overlay_close();
    float bx, by, bd; whos_bar_target(&bx, &by, &bd); swap_start(id, bx, by + bd / 2 + 60, bd * 1.4f); }
  fprintf(stderr, "[whos] the phone switched person: the TV follows\n"); toast(m, 2600, NULL); }
void whos_remote_switch(const char *id, const char *phone) {
  if (!id || !*id || strlen(id) >= sizeof rsId || !profiles_on()) return;
  snprintf(rsId, sizeof rsId, "%s", id); snprintf(rsPhone, sizeof rsPhone, "%s", phone ? phone : "");
  if (player_open()) { rsPending = 1; fprintf(stderr, "[whos] the phone switched person while a film plays: when it closes\n"); return; }
  remote_switch_now(); }
void whos_open_on(const char *id) { if (player_open() || !profiles_on()) return; W.from = 0; W.sel = index_of(id); W.onManage = 0; W.manage = 0; open_page(M_PICK); }
/* whose session it is, small in the player's corner for its first seconds (a cast as someone else) */
static struct { char id[12]; double at; } B;
void whos_cast_badge(const char *id) { snprintf(B.id, sizeof B.id, "%s", id ? id : ""); B.at = app_now(); }
void whos_player_badge(void) {
  if (!B.id[0] || !player_open()) return; double t = app_now() - B.at; if (t > 6.5) { B.id[0] = 0; return; }
  const Profile *p = profiles_get(B.id); if (!p || p->del) return;
  float a = (float)(t < 0.4 ? t / 0.4 : t > 5.8 ? (6.5 - t) / 0.7 : 1); a = clampf(a, 0, 1); int rtl = app_rtl();
  const float d = 72; float nw = text_width(name_of(p), 28, 700, 0), w = d + 20 + nw + 28, h = d + 16, x = rtl ? SB_W - 48 - w : 48, y = 48 - 10 * (1 - a);
  gfx_opacity_push(a); gfx_rrect(x, y, w, h, h / 2, RGBA(14, 12, 22, 190)); FaceLife l = { 0, 0.1f, 0, 0 };
  face_draw(p->seed, p->pal, rtl ? x + w - 8 - d / 2 : x + 8 + d / 2, y + h / 2, d, &l, 1);
  text_draw(name_of(p), rtl ? x + w - 8 - d - 20 : x + 8 + d + 20, y + h / 2 - text_line_height(28) / 2.0f, 28, 700, WHITE_A(240), 0, 0, rtl ? ALIGN_RIGHT : ALIGN_LEFT);
  gfx_opacity_pop(); }

/* development / test: SB_WHOS_FIT=1: every language's words measured against the pages (the heading on one line, a
   name under a face, Add, the Manage pill, the editor's row names, the strip's words), nothing cut at the top or
   bottom, every word translated; prints each that does not fit, then the count */
int whos_fit_check(const char *assetDir) {
  int bad = 0, n = i18n_lang_count();
  static const char *W[] = { "Who's watching?", "Profiles", "Add", "Manage", "Name (of a person)", "Face", "Colour", "Lock", "Delete", "Ask at start" };
  for (int i = 0; i < n; i++) { const char *lc = i18n_lang_code(i); i18n_init(assetDir, lc); char why[300] = ""; size_t wl = 0;
    if (text_width(T("Who's watching?"), 64, 800, -0.5f) > SB_W - 160) wl += (size_t)snprintf(why + wl, sizeof why - wl, " heading");
    if (text_width(T("Add"), NAMEPX, 700, 0) > FD + FGAP - 8) wl += (size_t)snprintf(why + wl, sizeof why - wl, " Add");
    for (int r = 0; r < ER_N; r++) if (text_width(row_t(r), 32, 700, 0) > 640 * 0.5f) wl += (size_t)snprintf(why + wl, sizeof why - wl, " %s", ROWN[r]);
    for (int k = 0; k < 10 && strcmp(lc, "en"); k++) if (!strcmp(T(W[k]), W[k])) { wl += (size_t)snprintf(why + wl, sizeof why - wl, " \"%s\" not translated", W[k]); break; }
    for (int k = 0; k < 10; k++) { int ab, be; if (text_ink_check(T(W[k]), 32, 700, &ab, &be)) { wl += (size_t)snprintf(why + wl, sizeof why - wl, " \"%s\" cut", W[k]); break; } }
    if (wl) { bad++; fprintf(stderr, "[fit] %s:%s\n", lc, why); } }
  fprintf(stderr, "[fit] profiles: %d of %d languages do not fit\n", bad, n); return bad; }
