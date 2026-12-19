/* Profiles ("Who's watching?"): several people on one Stremio account, each with a face, a name, an optional lock,
   their own preferences, library and Trakt link. The shared half (every platform takes it as it is): the list and its
   records, switching (the store routes a person's keys to their own file, core/store.c), the merge used by the phone
   link and the account carrier, the lock's hash, parking an account's profiles while another is signed in.
   Rules (never broken):
   1. Every signed-in account has its list, main at least (made the first time: an existing user's main, named from
      the account); Who's watching shows at start even with one (the owner's call, 2026-11-18, as Netflix does).
   2. One person's viewing never reaches another's library, Continue Watching or Trakt; nothing of an extra profile
      reaches the real Stremio library (that is main's, the root's "lib").
   3. A merge applied twice changes nothing, in any order (the higher revision wins, equal ones by the device id).
   Logs carry ids only, never a name or a lock. */
#ifndef SB_PROFILES_H
#define SB_PROFILES_H
#include "cJSON.h"

#define PROF_MAX 5          /* profiles on an account, main included */
#define PROF_NAME_MAX 8     /* a name: 1 to 8 characters (it shows whole in the clock's glass and under every face) */
#define PROF_PALETTES 20   /* a face's colours (ui/face.h FACE_PALETTES) */
#define PROF_MAIN "main"    /* the main profile: always there, never deleted; its library IS the account's */

typedef struct {
  char id[12], name[64], by[12];  /* name: up to PROF_NAME_MAX characters */
  unsigned seed; int pal;        /* the face: drawn from these (ui/face.c) */
  char pin[80];                  /* "salt$hash" (hex), "" when not locked */
  int ord, del, kids;            /* del: a deleted one (a tombstone, kept so a stale device cannot bring it back) */
  long long r;                   /* revision: a counter, never wall time */
} Profile;

/* the account in use (first 8 characters of its id; "" signed out): its list read (and brought back when it was
   parked), the person last in use put back. Call at start once the account is known, and on every sign-in */
void profiles_account_enter(const char *acct);
/* the account goes (log out, a phone signing the TV into another): its list and files parked under its id (two
   accounts kept at most, the oldest going first), main in use */
void profiles_account_leave(void);

int  profiles_on(void);                     /* this account has its list of profiles (signed in: always, main at least) */
int  profiles_count(void);                  /* profiles not deleted (main included; 1 with none made) */
const Profile *profiles_at(int i);          /* the i-th one not deleted, in their order (0: main) */
const Profile *profiles_get(const char *id);/* by id, deleted ones too; NULL unknown */
const char *profiles_active(void);          /* the one in use: PROF_MAIN or an extra profile's id */
int  profiles_is_main(void);                /* main in use */
int  profiles_ask_at_start(void);           /* show Who's watching at start (when profiles_on) */
void profiles_set_ask_at_start(int on);

/* changes made here (each takes a new revision); 0 when refused */
int  profiles_add(const char *name, unsigned seed, int pal, char *outId, size_t cap); /* refused: 5 already, a bad name, too little room */
int  profiles_rename(const char *id, const char *name);
void profiles_short(const char *in, char *out, size_t cap); /* a name cut to PROF_NAME_MAX characters (older, longer ones shown so) */
int  profiles_set_face(const char *id, unsigned seed, int pal);
int  profiles_set_kids(const char *id, int on);   /* a child's profile: adult-flagged catalogs and addons stay out */
int  profiles_move(const char *id, int dir);      /* -1 earlier, +1 later (main stays first); 0 at the ends */
int  profiles_kids_active(void);                  /* the profile in use is a child's */
int  profiles_set_pin(const char *id, const char *pin4);   /* pin4 NULL: unlocked */
int  profiles_check_pin(const char *id, const char *pin4); /* 1 right (or not locked) */
int  profiles_locked(const char *id);
int  profiles_other_locked(const char *id); /* another profile (not id) has a PIN: a parent's lock for Kids mode */
int  profiles_delete(const char *id);                      /* never main; the one in use: main takes over */
double profiles_pin_wait(void);  /* seconds the lock stays closed after five wrong codes (0: open); a wrong code counted with profiles_pin_wrong */
void profiles_pin_wrong(void);
void profiles_pin_right(void);

/* switching: refused while busy (a switch on its way). The person's file is read off the drawing thread and taken on
   the next profiles_tick; then each hook runs (language, accent, boards, Trakt...). *now: in use already (no wait) */
int  profiles_use(const char *id);
int  profiles_switching(void);
void profiles_tick(void);
void profiles_on_switch(void (*hook)(void));               /* run after every switch (up to 16 hooks) */

/* a person's file beside the store: "trakt.auth" -> "trakt.auth" for main, "trakt-<id>.auth" for an extra profile */
void profiles_person_file(const char *base, char *out, size_t cap);
const char *profiles_file_of(const char *id, char *out, size_t cap); /* an extra profile's state file */

/* the merge (the phone link, the account carrier): records by id, the higher r wins, equal r the greater device id;
   the local counter rises to the highest seen. Returns how many records changed here */
int    profiles_merge(const cJSON *list);
cJSON *profiles_list_json(void);     /* every record (deleted ones too), for the other side */
unsigned profiles_list_hash(void);   /* changes only when the list does */
const char *profiles_device(void);   /* this device's id in revisions (first 8 of castId) */
long long profiles_next_rev(void);   /* a new revision for a change made here */
void   profiles_saw_rev(long long r);/* the counter never below a revision seen */
#endif
