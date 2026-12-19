/* Trakt (ratings, reviews, scrobbling & lists): uses built-in app credentials if present in sbkeys.h,
   or user-provided Client ID (+ optional Client Secret) stored in settings / trakt.key and synced via Cloud Sync. */
#ifndef SB_TRAKT_H
#define SB_TRAKT_H
#include "core/net.h"

void        trakt_init(void);                 /* after store_init; otherwise done on first use */
int         trakt_has_key(void);              /* built-in or user-provided client id */
int         trakt_builtin(void);              /* 1 if built-in client id is compiled in */
int         trakt_has_secret(void);           /* 1 if client secret is available (built-in or user) */
void        trakt_key_clear(void);            /* removes user-provided credentials */
int         trakt_set_credentials(const char *clientId, const char *clientSecret); /* validates format & saves */
unsigned    trakt_generation(void);           /* bumps when credentials change */
const char *trakt_client_id(void);            /* active client id, or "" */
const char *trakt_client_secret(void);        /* active client secret, or "" */

/* a GET of api.trakt.tv<path> with the id's headers, the answer on the main thread; 0 when there is no id */
unsigned trakt_request(const char *path, NetCb cb, void *ud);
#endif
