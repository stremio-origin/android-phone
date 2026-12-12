/* A title's people from TMDB: its whole cast with the part each plays (billing order), its directors and writers
   (a film's), each with a photo when TMDB has one. One find and one credits call per title, kept 3 days on disk.
   Main thread only; never blocks: a title not known yet is asked for and answered by a later frame. */
#ifndef SB_CREDITS_H
#define SB_CREDITS_H
enum { CRED_CAST = 0, CRED_DIRECTOR, CRED_WRITER };
typedef struct { char name[128], role[96], img[300]; int tid, kind; } Credit;   /* img: a TMDB photo address, "" none; tid: TMDB's person id */
/* the people of an IMDb title (type "movie" / "series"): their count when known (*out stays valid until the next call
   for another title), -1 while they are being asked for, 0 when TMDB has none (or there is no key) */
int  credits_get(const char *type, const char *imdbId, const Credit **out);
unsigned credits_gen(void);        /* moves when an answer comes in */
/* a TMDB person's IMDb id, asked for (cb on the main thread with "" when unknown) */
void credits_person_imdb(int tid, void (*cb)(const char *imdbId, void *ud), void *ud);
/* X-Ray actor profile & "Known for" filmography (non-blocking, disk-cached 7 days) */
typedef struct { char title[128], year[8], role[96], poster[240]; float rating; int isSeries, tmdbId; } PersonWork;
typedef struct { int tid, state; char bio[420], knownFor[48], birth[24], place[80]; PersonWork works[10]; int nworks; unsigned use; } CreditPerson;
/* 1 when known (*out valid until evicted), -1 while fetching, 0 when unavailable */
int  credits_person_info(int tid, const CreditPerson **out);
/* X-Ray 2.5: resolves a TMDB movie/TV id to an IMDb id (cb on main thread, "" if none) */
void credits_title_imdb(int tmdbId, int isSeries, void (*cb)(const char *imdbId, void *ud), void *ud);
/* X-Ray 3.0: Wikipedia biography fallback for actors when no TMDB key is configured */
const char *credits_wiki_bio(const char *name);
#endif
