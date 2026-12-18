/* Everything that talks to Stremio and the addons: the account (sign-in, user, addon list,
   library sync), catalogs and metadata (with disk caches), streams from the addons, subtitles.
   Results come back on the main thread through callbacks. */
#ifndef SB_STREMIO_H
#define SB_STREMIO_H
#include "cJSON.h"

#define CINEMETA "https://v3-cinemeta.strem.io"
#define STREMIO_API "https://api.strem.io"

/* the longest title id and video id kept (#81: an addon's 64-character event id lost its last character in 64 bytes,
   and its streams were asked for under the cut id); a video id is the title's and ":season:episode" after it */
#define SB_ID 256
#define SB_VID 256
/* a catalog entry / library card */
typedef struct {
  char id[SB_ID], type[16], name[256], poster[512], background[512], logo[512], description[1024], metaLine[96];
  char videoId[SB_VID]; float progress, left; int cw;
  int ep; char epName[256];      /* an episode card on a title page: its menu offers the streams */
  int newEp; double airAt;       /* Continue Watching: new episodes out since it was watched; Upcoming: when it airs */
  int shape;                     /* the addon's posterShape: 0 poster (2:3), 1 landscape (16:9), 2 square (#116) */
} Item;
typedef struct { Item *items; int n; int total; /* total: the metas in the answer (a page may hold more than kept); -1: the source did not answer */ } ItemList;

/* url: the first page as asked (also the cache's name); path: the address before the extra part, extra: what the
   first page is asked with (a required property's first option, or none), skip: the catalog takes "skip" (pages) */
#include "core/addons.h"
typedef struct { char title[96], type[16], url[SB_ADDON_REQ + 256], key[48], path[SB_ADDON_REQ], extra[200], okey[16], q[SB_ADDON_Q]; int skip; } CatalogDef; /* key: stable (an installed catalog: h + a hash of addon id, type and catalog id); okey: its old position key (a<addon>_<catalog>), for layouts saved with it */

int  sb_init(void);
/* ---- account ---- */
int  sb_signed_in(void);
const char *sb_auth_key(void);
const char *sb_user_email(void);
const char *sb_user_id(void);
typedef void (*SbCb)(int ok, const char *err, void *ud);
void sb_login(const char *email, const char *password, SbCb cb, void *ud);
void sb_finish_login(const char *authKey, SbCb cb, void *ud);   /* QR sign-in: fetches the user */
void sb_logout(void);
int  sb_session_check(const cJSON *answer); /* an API answer saying the session no longer exists: signed out here (data kept); 1 when it said so */
int  sb_session_gone_take(void);           /* 1 once after the session was found gone: the app opens the sign-in */
void sb_forget_local(void);   /* this TV signs out (its kept account, addons, library), the session itself left alone */
void sb_profiles_init(void);   /* once, before the account is entered: what a switch of person starts again (core) */
int  sb_hidden_id(const char *id);   /* the app's own entries in the account (sealed, or plain from before): never a title in any list */
void sb_sync_addons(void (*cb)(int changed, void *ud), void *ud); /* changed: 1 the list changed, 0 the same, -1 the account didn't answer, -2 signed out */
int  sb_session_lost(void);        /* the account said this sign-in no longer exists: sign in again */
int  sb_addon_on_count(void);
void sb_streams_cancel(unsigned tok);
void sb_addon_sync_counts(int *added, int *removed); /* the last sync's addons in and out */
void sb_pull_library(void (*cb)(int changed, void *ud), void *ud);
void sb_sync_soon(int force);          /* pull if the last one was a while ago (core/sync.c: boards rebuild when it changed) */
unsigned sb_lib_sync_age(void);        /* ms since the last library pull began (huge when none yet) */
cJSON *sb_addons(void);                /* the installed addon list (array), including those off on this TV */
int  sb_addon_on(const cJSON *addon);  /* not switched off on this TV ("adOn_<key>") */
unsigned sb_addons_sig(void);                /* the addons on now for the profile in use, as one number (a switch: the rows that depend on them made again) */
void sb_addon_key(const cJSON *addon, char *out, size_t cap);  /* its manifest id, or its URL */
int  sb_addon_protected(const cJSON *addon);   /* Stremio's own (Cinemeta): not removed */
void sb_addon_remove(int i, void (*cb)(int ok, void *ud), void *ud);           /* from the account's list (kept at once, sent after) */
void sb_addon_move(int i, int to, void (*cb)(int ok, void *ud), void *ud);
void sb_addon_install(const char *link, void (*cb)(int ok, void *ud), void *ud); /* by its manifest link (https:// or stremio://) */
const char *sb_addon_configure_url(const cJSON *addon, char *out, size_t cap); /* its set-up page, "" when it has none */

/* ---- catalogs ---- */
int  sb_home_defs(CatalogDef *out, int max);
int  sb_disc_defs(CatalogDef *out, int max);
int  sb_disc_defs_f(CatalogDef *out, int max, const char *type, const char *genre); /* Discover filtered: type "" / movie / series, genre "" for any */
int  sb_disc_genres(char (*out)[48], int max, const char *type); /* the genres the installed catalogs of that type offer */
/* cached copy first (cb with cached=1), then the fresh one if it differs; the list is malloc'd for the callback owner */
void sb_catalog(const CatalogDef *def, void (*cb)(ItemList *list, int cached, void *ud), void *ud);
void sb_catalog_url(const char *url, const char *type, int n, void (*cb)(ItemList *list, int cached, void *ud), void *ud);
void sb_catalog_recheck(const char *url, const char *type, int n, void (*cb)(ItemList *list, int cached, void *ud), void *ud); /* a big list asked past cacheMaxAge: only a change or gone comes back */
/* the next page of a catalog that pages: everything from item `skip` on (never cached). list NULL: the request failed
   (it can be asked again); list->n 0: the end. more: the answer's hasMore (1 / 0), -1 when it did not say */
void sb_catalog_page(const CatalogDef *def, int skip, void (*cb)(ItemList *list, int more, void *ud), void *ud);
/* every installed catalog that searches (its other properties optional), asked for q; 0 when none (Cinemeta's then) */
int  sb_search_defs(const char *q, CatalogDef *out, int max);
void itemlist_free(ItemList *l);   /* a malloc'd list (catalog answers) */
void itemlist_clear(ItemList *l);  /* the items of a list kept elsewhere */

/* ---- metadata ---- */
void sb_meta(const char *type, const char *id, void (*cb)(cJSON *meta, void *ud), void *ud); /* meta belongs to the cache (do not free) */
cJSON *sb_meta_cached(const char *type, const char *id);
void sb_meta_tick(void); /* every frame: a title page whose addon is stuck gets Cinemeta's */
void sb_fill_item(Item *it, const cJSON *m, const char *type);
const char *sb_poster_of(const Item *it, char *buf, size_t cap);
const char *sb_bg_small(const Item *it, char *buf, size_t cap);
const char *sb_bg_mid(const Item *it, char *buf, size_t cap);
const char *sb_logo_of(const Item *it, char *buf, size_t cap);
int  sb_is_imdb(const char *id);
void sb_meta_line(const cJSON *m, char *out, size_t cap);
int  sb_runtime_min(const char *s);
void sb_fmt_runtime(int mn, char *out, size_t cap);

/* ---- library / Continue Watching / watched ---- */
cJSON *lib_get(const char *id);         /* the account's item or NULL (belongs to the store) */
int  lib_has(const char *id);           /* in the Library (not removed) */
void lib_toggle(const Item *it);
int  lib_cw_items(ItemList *out);       /* Continue Watching, newest first */
typedef struct { char vid[SB_VID]; float pct, leftMin; } CwInfo;
int  lib_cw_info(const Item *it, CwInfo *out);
float lib_trakt_resume(const char *id, const char *vid); /* Trakt's pause of that video, the newer than the library's: where (0..1), 0 none */
int  lib_item_watched(const Item *it);  /* the badge */
int  lib_is_marked_watched(const Item *it);
void lib_toggle_watched(const Item *it, const cJSON *videos);
void lib_set_watched(const Item *it, const cJSON *videos, int on); /* by hand: a film, a show (videoId empty or its id) or an episode; the rules and Continue Watching place in stremio.c */
void lib_episode_watched(const Item *it, const cJSON *videos); /* it->videoId and every aired one before it watched, the series' place on to the next aired one (videos NULL: the cached list) */
int  lib_movie_watched(const cJSON *lit);
int  lib_series_watched(const cJSON *lit, const cJSON *videos);
void lib_set_eps_watched(cJSON *lit, const cJSON *videos, const char **epIds, int n, int on);
void lib_set_movie_watched(cJSON *lit, int on);
#define WATCH_MAX 4096 /* the episodes a series' watched marks cover (One Piece is past 1100) */
void lib_ep_watched_map(const cJSON *lit, const cJSON *videos, int *outFlags);  /* flags[i] per videos[i], WATCH_MAX at most */
int  lib_ep_rank(const cJSON *videos, const char *vid, int *season); /* its place in (season, episode) order, -1 unknown */
int  lib_unwatch_after(cJSON *lit, const cJSON *videos, const char *vid); /* the episodes after it unwatched (specials kept); how many */
int  lib_mark_through(cJSON *lit, const cJSON *videos, const char *vid); /* vid and every aired episode before it watched (specials kept); how many */
int  lib_caught_up(cJSON *lit, const cJSON *videos, const char *vid); /* vid the newest aired episode: every aired one watched (specials kept); how many, 0 if not the newest */
cJSON *lib_new_item(const Item *it);
void lib_save(cJSON *lit);              /* mtime, store, push */
/* force = push to the account now (pause, close, end); otherwise at most once a minute */
void lib_set_progress(const char *id, const Item *it, const char *vid, double timeOffsetMs, double durationMs, int force);
void lib_invalidate(void);
unsigned lib_version(void);             /* bumps on every change: boards rebuild when it moves */

/* ---- streams ---- */
/* url: what plays ("p2p://<infoHash>/<fileIdx>?tr=..." for torrents, "ytid:<id>" for YouTube); ext: an externalUrl
   (opened on another device, never played); hdrs / rhdrs: proxyHeaders' request and response headers ("Name: value"
   lines) sent with every request for it; binge: behaviorHints.bingeGroup; size / hash: videoSize / videoHash */
#define SB_URL_MAX 4096 /* some addons' debrid links run past 2 KB (their whole setup sealed in the address) */
typedef struct { char addon[96], name[256], title[1024], url[SB_URL_MAX], filename[256]; int p2p;
  char ext[512], hdrs[512], rhdrs[256], binge[96], hash[24]; double size; int notWeb, nsubs; } Stream;
typedef struct { char name[96]; Stream *items; int n; } StreamGroup;
typedef void (*StreamPartCb)(StreamGroup *g, int groupIdx, void *ud);
typedef void (*StreamDoneCb)(int total, void *ud);
unsigned sb_streams(const char *type, const char *vid, StreamPartCb part, StreamDoneCb done, void *ud);
int sb_magnet_url(const char *magnet, char *out, size_t cap);
const char *sb_host_class(const char *url); /* an addon's address as the logs say it: cinemeta, strem.io, elfhosted, localhost, self-hosted (home network), hosted; never the address */ /* a magnet link as the engine's p2p:// address; 0 when it names no torrent */
/* the same, also told after each answer how many addons are still out of how many (the "waiting for N addons" line) */
typedef void (*StreamAnsCb)(int pending, int count, void *ud);
unsigned sb_streams_ex(const char *type, const char *vid, StreamPartCb part, StreamDoneCb done, StreamAnsCb ans, void *ud);
/* the addons that serve streams for this video, in the user's order (their names); then one of them alone, by that place */
int sb_stream_addons(const char *type, const char *vid, char (*names)[96], int max);
unsigned sb_streams_one(const char *type, const char *vid, int which, StreamPartCb part, StreamDoneCb done, void *ud);
unsigned sb_streams_probe(const char *type, const char *vid, int which, StreamPartCb part, StreamDoneCb done, void *ud); /* the same for Taste's check: the answer kept 10 minutes for the stream list */
void sb_stream_info(const Stream *s, char *out, size_t cap);
/* the last played stream of a title/episode */
int  sb_resume_stream(const char *id, const char *vid, Stream *out);
extern int (*sb_local_stream)(const char *id, const char *vid, Stream *out); /* (set by the phone: a finished download first) */
void sb_remember_stream(const char *id, const char *vid, const Stream *s);

/* ---- subtitles ---- */
/* from: where it came from (the stream itself, a subtitles addon, the OpenSubtitles fallback); addon: that source's
   name; label: the addon's own label for it ("" when none); order: the addon's place in the list */
enum { SUB_STREAM = 0, SUB_ADDON = 1, SUB_FALLBACK = 2 };
#define SB_SUB_URL 2048 /* a subtitle's address: an addon that keeps its setup in its own address (past 1 KB) gives subtitles under it (#30); 2 KB, not the 4 of an addon's own address: kept per entry (lists of hundreds, 128 streams' carried ones) */
typedef struct { char lang[24], name[64], url[SB_SUB_URL]; int n; char addon[64], label[96]; int from, order; char rel[96]; int hm, forced; double fps; } SubEntry; /* rel: the file's own name when told; hm: found by the video's hash; forced: only the lines in another language and the signs (its flag, else its name); fps: the frame rate it was timed for (0 unknown) */
/* the subtitles a stream object carried (stream.subtitles), kept from its addon's answer; *out malloc'd (NULL when none) */
int  sb_stream_subs(const Stream *s, SubEntry **out);

/* ---- search ---- */
void sb_suggest(const char *q, void (*cb)(ItemList *list, char names[6][128], int nnames, void *ud), void *ud);
/* Discover as the official app's: its types, a type's catalogs (the addon's name in addon[]), a catalog's genres/extras, the catalog asked with them */
int  sb_disc_types(char (*out)[16], int max);
int  sb_disc_cats(const char *type, CatalogDef *out, char (*addon)[64], int max);
int  sb_disc_cat_genres(const CatalogDef *d, char (*out)[48], int max, int *required);
void sb_disc_with_genre(CatalogDef *d, const char *genre);
int  sb_disc_cat_extras(const CatalogDef *d, char (*names)[32], int *req, int max);
int  sb_disc_cat_extra_opts(const CatalogDef *d, const char *extraName, char (*out)[64], int max, int *required);
void sb_disc_with_extras(CatalogDef *d, const char *const *names, const char *const *vals, int n);
int  sb_disc_cat_shape(const CatalogDef *d); /* 0 poster, 1 landscape, 2 square */

/* ---- addon health monitor & automatic circuit breaker ---- */
typedef struct { int avgMs, lastMs, okCount, failCount, fails, lastStatus, pausedSec; } AddonHealth;
void sb_addon_health_record(const char *name, int ok, int ms, int httpStatus);
int  sb_addon_health_paused(const char *name);
int  sb_addon_health_get(const char *name, AddonHealth *out);
void sb_addon_health_reset(void);
void sb_addon_health_probe_all(void (*onUpdate)(void *ud), void *ud);
int  sb_addon_health_probing(void);

/* ---- quick season management ---- */
void lib_season_watched(const char *id, const cJSON *videos, int season, int *outWatched, int *outTotal);
void lib_set_season_watched(const Item *show, const cJSON *videos, int season, int on);

/* ---- profile watch statistics ---- */
typedef struct { int movies, episodes, totalMin, libTotal; } WatchStats;
void sb_watch_stats(WatchStats *out);
#endif
