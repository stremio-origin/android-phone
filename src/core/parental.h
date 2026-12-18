/* The parents guide of a title: IMDb's Parents Guide votes (nudity and sex, violence and gore, profanity and
   language, alcohol and drugs, frightening and intense scenes), each category as the community voted: the level
   most voted for (none, mild, moderate, severe), the votes behind it, a 0-10 intensity score, and the examples
   people wrote (some marked as spoilers). Asked once per title, kept in memory and on disk, and read by the player
   as an age and its reasons, and by the guide panel as cards. */
#ifndef SB_PARENTAL_H
#define SB_PARENTAL_H
#define PG_CATS 5
#define PG_EXAMPLES 3
enum { PG_NUDITY, PG_VIOLENCE, PG_PROFANITY, PG_DRUGS, PG_FRIGHT };
enum { PG_NONE = 0, PG_MILD, PG_MODERATE, PG_SEVERE }; /* (the levels' order, as IMDb's) */
typedef struct { char t[200]; unsigned char spoiler; } PgExample;
typedef struct {
  int cat;             /* PG_NUDITY..PG_FRIGHT */
  int lvl;             /* PG_NONE..PG_SEVERE: the level most voted for (none winning: none) */
  int votes[4];        /* none, mild, moderate, severe */
  int total;           /* all the votes of the category */
  float score;         /* 0-10, the votes' weighted average (2.5, 6, 9.5): the meter and the age */
  int nex;             /* how many examples are kept */
  PgExample ex[PG_EXAMPLES];
} ParCat;
typedef struct { int n; ParCat c[PG_CATS]; int age; int votes; } ParGuide; /* n 0: no guide; n 5: every category (some may have no votes) */
typedef void (*ParGuideCb)(const ParGuide *g, void *ud);
/* id: an IMDb id ("tt..."; an episode's "tt..:s:e" is the show's); cb on the main thread, at once when known (in
   memory or on disk); cb NULL: only fetched and kept, ahead of need (the title page asks as it opens) */
void parental_get(const char *id, ParGuideCb cb, void *ud);
const char *parental_cat_name(int cat);     /* translated */
const char *parental_level_name(int lvl);   /* translated: None, Mild, Moderate, Severe */
#endif
