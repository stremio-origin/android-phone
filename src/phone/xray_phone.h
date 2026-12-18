/* X-Ray 2.5 panel for Android Phone (Overview & Cast + Actor Filmography drill-down,
   Scenes & Subtitle Quote Search, Stream Telemetry + Live Bitrate Sparkline,
   Parents Guide, and BYOK AI Companion). Extracted from phone/player_phone.c. */
#ifndef SB_XRAY_PHONE_H
#define SB_XRAY_PHONE_H
#include <stddef.h>

typedef void (*XrayPhoneTapFn)(int a, int b);

typedef struct {
  void  (*phit)(float x, float y, float w, float h, XrayPhoneTapFn fn, int a, int b);
  float (*ppress)(float x, float y, float w, float h);
  void  (*keep)(void);
  void  (*close_panel)(int instant);
  void  (*reset_scroll)(void);
  void  (*mark_seek)(void);
  void  (*fmt_time)(double s, char *b, size_t n);
} XrayPhoneHost;

void        xray_phone_bind(const XrayPhoneHost *host);
void        xray_phone_open(void);
void        xray_phone_reset(void);
int         xray_phone_back(void);       /* 1 if handled internally (confirm/person), 0 to close panel */
void        xray_phone_on_close(void);
int         xray_phone_in_person(void);
const char *xray_phone_title(void);
int         xray_phone_nav_key(void);
float       xray_phone_draw_tabs(float x, float y, float w, float dt);
float       xray_phone_draw(float x, float y, float w, float lt);

#endif
