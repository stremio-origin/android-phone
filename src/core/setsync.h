/* Two-way cloud settings sync (LWW field-level merge) across LG webOS & Android Phone.
   Cloud-hosted backends (auto-detected by URL):
     1. Google Drive (Google Apps Script Web App — https://script.google.com/macros/s/.../exec)
     2. GitHub Secret Gist (url = "github" or "https://api.github.com/gists", code = GitHub gist token)
     3. Cloudflare Workers + KV (https://...workers.dev or any /v1/vault REST server) */
#ifndef SB_SETSYNC_H
#define SB_SETSYNC_H
#include <stddef.h>

void setsync_init(int isPhone);
void setsync_tick(void);

int  setsync_configured(void);
int  setsync_busy(void);
unsigned setsync_serial(void); /* bumps on status / config / sync completion */

/* Saves normalized server URL & sync code (accepts "github", "gist", or http(s)://...; code >= 6 chars).
   Returns 1 on valid config saved, 0 on invalid input. */
int  setsync_set_config(const char *url, const char *code);
void setsync_clear_config(void);
void setsync_gen_code(char *out, size_t cap);

/* QR / 1-tap pairing URI (client-side URL hash fragment — never sent to GitHub Pages server) */
int  setsync_pair_uri(char *out, size_t cap);
int  setsync_import_pair(const char *text); /* parses sync.html#u=..&c=.., sbsync://.., or JSON */

/* Triggers async sync operations (callbacks run on main thread via net_pump) */
void setsync_now(void);   /* Two-way LWW merge */
void setsync_push(void);  /* Force upload local settings to cloud */
void setsync_pull(void);  /* Force restore settings from cloud */

/* Human-readable status, backend label ("Google Drive" / "GitHub Gist" / "Cloud Sync"), and metadata */
void setsync_status(char *out, size_t cap);
const char *setsync_backend_name(void);
const char *setsync_device_id(void);
int  setsync_rev(void);
long long setsync_last_at(void);

/* Restore points (last 3 automatic/manual snapshots of synced settings) */
int  setsync_snapshot_count(void);
void setsync_snapshot_label(int idx, char *out, size_t cap);
int  setsync_save_snapshot(void);
int  setsync_restore_snapshot(int idx);

/* TV <-> Phone 1-Click Handoff ("Continue on this device") via E2EE cloud sync */
typedef struct {
  int valid;
  char dev[24], type[16], id[64], vid[128], title[160];
  double pos, dur;
  long long at;
  int fromPhone;
} SyncHandoff;
void setsync_handoff_send(const char *type, const char *id, const char *vid, const char *title, double pos, double dur, int pushNow);
int  setsync_handoff_get(SyncHandoff *out);
void setsync_handoff_dismiss(void);

/* Optional platform hook called on main thread after remote settings are applied */
void setsync_on_applied(void);
#endif
