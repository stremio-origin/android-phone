/* Shared Cinema Ambient Light Engine (webOS TV + Android Phone):
   16x9 color grid + OLED true-black floor + temporal filter + 2-pass 64x36 GPU Gaussian blur
   + optical bar-region projection strictly outside active video bounds. */
#ifndef SB_AMBIENT_H
#define SB_AMBIENT_H

void ambient_free(void);

#ifndef SB_PHONE
void ambient_draw_tv(float W, float H, const char *mediaId, const char *artUrl,
                     double now, float dt, float dimV, int subsActive, int inSnap);
#else
void ambient_feed_rgba(const unsigned char *px, int sw, int sh);
void ambient_draw_phone(int active, float W, float H, float dt, float uiAlpha);
int  ambient_want_sample(void);
int  ambient_should_snap(int playing, double seekAt, double now);
void ambient_mark_snap(double now);
#endif

#endif
