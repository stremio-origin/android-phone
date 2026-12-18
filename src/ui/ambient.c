/* Shared Cinema Ambient Light Engine (webOS TV + Android Phone). */
#include "ui/ambient.h"
#include "core/app.h"
#include "core/store.h"
#include "core/video.h"
#include "ui/gfx.h"
#include "ui/img.h"
#include "ui/palette.h"
#ifndef SB_PHONE
#include "core/seekprev.h"
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AMB_GW 16
#define AMB_GH 9

static struct {
  char forId[SB_ID];
  float tgt[AMB_GW * AMB_GH][3];
  float cur[AMB_GW * AMB_GH][3];
  unsigned char up[AMB_GW * AMB_GH * 4];
  int hasCur, hasScene, hasLive, palReady, wantSample;
  float pal[4][3];
  float barT, barB, barL, barR;
  double lastSampleAt, snapAt, lastSeek;
  char lastAgMode[16];
  GLuint srcTex;
  GfxTarget blur[2];
  int fboTried, fboOk;
} AMB;

void ambient_free(void) {
  if (AMB.srcTex) { gfx_tex_free(AMB.srcTex); AMB.srcTex = 0; }
  for (int i = 0; i < 2; i++) if (AMB.blur[i].fbo) gfx_target_free(&AMB.blur[i]);
  memset(&AMB, 0, sizeof AMB);
}

static void amb_grade(float r, float g, float b, float satBoost, int warmBias, float out[3]) {
  float lum = 0.299f * r + 0.587f * g + 0.114f * b;
  float fk = clampf((lum - 0.02f) / 0.06f, 0.0f, 1.0f);
  fk = fk * fk * (3.0f - 2.0f * fk); /* OLED true-black floor */
  if (warmBias) {
    float v = (0.36f + 0.60f * powf(clampf(lum, 0.0f, 1.0f), 0.72f)) * fk;
    out[0] = v; out[1] = v * 0.955f; out[2] = v * 0.875f;
    return;
  }
  r = clampf(lum + (r - lum) * satBoost, 0.0f, 1.0f);
  g = clampf(lum + (g - lum) * satBoost, 0.0f, 1.0f);
  b = clampf(lum + (b - lum) * satBoost, 0.0f, 1.0f);
  out[0] = powf(r, 0.92f) * fk;
  out[1] = powf(g, 0.92f) * fk;
  out[2] = powf(b, 0.92f) * fk;
}

static void amb_project(float W, float H, float dt, float rate, float baseA, float botMul,
                        float leftW, float rightX, float rightW, float topH, float botY, float botH,
                        int skipFbo, int outerA, int innerA, int botOuterA, int botInnerA) {
  float lk = AMB.hasCur ? (1.0f - expf(-dt * rate)) : 1.0f;
  AMB.hasCur = 1;
  for (int i = 0; i < AMB_GW * AMB_GH; i++) {
    for (int c = 0; c < 3; c++) AMB.cur[i][c] += (AMB.tgt[i][c] - AMB.cur[i][c]) * lk;
    AMB.up[i * 4 + 0] = (unsigned char)(clampf(AMB.cur[i][0], 0.0f, 1.0f) * 255.0f + 0.5f);
    AMB.up[i * 4 + 1] = (unsigned char)(clampf(AMB.cur[i][1], 0.0f, 1.0f) * 255.0f + 0.5f);
    AMB.up[i * 4 + 2] = (unsigned char)(clampf(AMB.cur[i][2], 0.0f, 1.0f) * 255.0f + 0.5f);
    AMB.up[i * 4 + 3] = 255;
  }
  if (!AMB.srcTex) AMB.srcTex = gfx_tex_create(AMB.up, AMB_GW, AMB_GH, 4, 1);
  else gfx_tex_update(AMB.srcTex, AMB.up, 0, 0, AMB_GW, AMB_GH, 4);
  if (!AMB.srcTex) return;

  if (!AMB.fboTried && !skipFbo) {
    AMB.fboTried = 1;
    AMB.fboOk = gfx_target_create(&AMB.blur[0], 64, 36) && gfx_target_create(&AMB.blur[1], 64, 36);
    if (!AMB.fboOk) {
      for (int i = 0; i < 2; i++) if (AMB.blur[i].fbo) gfx_target_free(&AMB.blur[i]);
    }
  }
  GLuint drawTex = AMB.srcTex;
  int flipped = 0;
  if (AMB.fboOk) {
    if (!skipFbo) {
      float lh = 36.0f * W / 64.0f;
      gfx_target_begin(&AMB.blur[0], 0xff000000u);
      gfx_image(AMB.srcTex, 0, 0, W, lh, 0, WHITE_A(255), 0, 0, 1, 1);
      gfx_target_end();
      static const float sp2[2] = { 1.6f, 2.8f };
      for (int p = 0; p < 2; p++) {
        gfx_blur_pass(&AMB.blur[1], AMB.blur[0].tex, 64, 36, 0, sp2[p]);
        gfx_blur_pass(&AMB.blur[0], AMB.blur[1].tex, 64, 36, 1, sp2[p]);
      }
    }
    drawTex = AMB.blur[0].tex;
    flipped = 1;
  }

  if (baseA <= 0.005f) return;
  int alphaI = (int)(255.0f * clampf(baseA, 0.0f, 0.96f));
  int botAlphaI = (int)(255.0f * clampf(baseA * botMul, 0.0f, 0.96f));

  if (topH >= 6.0f) {
    gfx_clip_push(0, 0, W, topH);
    float v0 = flipped ? 0.84f : 0.16f, v1 = flipped ? 1.0f : 0.0f;
    gfx_image(drawTex, 0, 0, W, topH, 0, WHITE_A(alphaI), 0.0f, v0, 1.0f, v1);
    gfx_rrect_v(0, 0, W, topH, 0, BLACK_A(outerA), BLACK_A(innerA));
    gfx_rrect_v(0, topH - 5.0f, W, 5.0f, 0, BLACK_A(0), BLACK_A(76));
    gfx_clip_pop();
  }
  if (botH >= 6.0f) {
    gfx_clip_push(0, botY, W, botH);
    float v0 = flipped ? 0.0f : 1.0f, v1 = flipped ? 0.16f : 0.84f;
    gfx_image(drawTex, 0, botY, W, botH, 0, WHITE_A(botAlphaI), 0.0f, v0, 1.0f, v1);
    gfx_rrect_v(0, botY, W, botH, 0, BLACK_A(botInnerA), BLACK_A(botOuterA));
    gfx_rrect_v(0, botY, W, 5.0f, 0, BLACK_A(76), BLACK_A(0));
    gfx_clip_pop();
  }
  float midY = topH >= 6.0f ? topH : 0.0f;
  float midH = (botH >= 6.0f ? botY : H) - midY;
  if (midH > 4.0f) {
    float mv0 = flipped ? 1.0f : 0.0f, mv1 = flipped ? 0.0f : 1.0f;
    if (leftW >= 6.0f) {
      gfx_clip_push(0, midY, leftW, midH);
      gfx_image(drawTex, 0, midY, leftW, midH, 0, WHITE_A(alphaI), 0.16f, mv0, 0.0f, mv1);
      gfx_rrect_h(0, midY, leftW, midH, 0, BLACK_A(outerA), BLACK_A(innerA));
      gfx_rrect_h(leftW - 5.0f, midY, 5.0f, midH, 0, BLACK_A(0), BLACK_A(76));
      gfx_clip_pop();
    }
    if (rightW >= 6.0f) {
      gfx_clip_push(rightX, midY, rightW, midH);
      gfx_image(drawTex, rightX, midY, rightW, midH, 0, WHITE_A(alphaI), 1.0f, mv0, 0.84f, mv1);
      gfx_rrect_h(rightX, midY, rightW, midH, 0, BLACK_A(innerA), BLACK_A(outerA));
      gfx_rrect_h(rightX, midY, 5.0f, midH, 0, BLACK_A(76), BLACK_A(0));
      gfx_clip_pop();
    }
  }
}

#ifndef SB_PHONE

static void amb_rgb_f(uint32_t c, float out[3]) {
  out[0] = ((c >> 16) & 255) / 255.0f;
  out[1] = ((c >> 8) & 255) / 255.0f;
  out[2] = (c & 255) / 255.0f;
}

void ambient_draw_tv(float W, float H, const char *mediaId, const char *artUrl,
                     double now, float dt, float dimV, int subsActive, int inSnap) {
  const char *ag = store_get("ambientGlow", "cinema");
  if (!strcmp(ag, "off")) return;
  int vw = video_width(), vh = video_height();
  if (vw <= 0 || vh <= 0) return;

  if (mediaId && strcmp(AMB.forId, mediaId) != 0) {
    snprintf(AMB.forId, sizeof AMB.forId, "%s", mediaId);
    AMB.palReady = 0; AMB.hasScene = 0; AMB.barT = 0; AMB.barB = 0; AMB.lastSampleAt = 0;
    amb_rgb_f(ACC2 | 0xff000000u, AMB.pal[0]);
    amb_rgb_f(ACC | 0xff000000u, AMB.pal[1]);
    amb_rgb_f(col_mix(ACC | 0xff000000u, RGB(28, 36, 62), 0.45f), AMB.pal[2]);
    amb_rgb_f(col_mix(ACC2 | 0xff000000u, RGB(24, 20, 46), 0.45f), AMB.pal[3]);
  }

  int warmBias = !strcmp(ag, "warm"), vivid = !strcmp(ag, "vivid"), cinema = !strcmp(ag, "cinema");
  float satBoost = vivid ? 1.56f : cinema ? 1.38f : 1.24f;
  float presetA = warmBias ? 0.42f : vivid ? 0.72f : cinema ? 0.50f : 0.34f;
  const char *sp = store_get("ambientSpeed", "balanced");
  float rate = !strcmp(sp, "dynamic") ? 4.8f : !strcmp(sp, "calm") ? 0.85f : 2.0f;

  /* 1. Scene-reactive sampling from seekprev keyframes (zero extra network/decode) */
  if (now - AMB.lastSampleAt >= 0.25) {
    AMB.lastSampleAt = now;
    unsigned char grid[AMB_GW * AMB_GH * 3];
    float bt = 0.0f, bb = 0.0f;
    if (sp_ambient_sample(video_time(), grid, &bt, &bb)) {
      AMB.hasScene = 1;
      AMB.barT += (bt - AMB.barT) * 0.35f;
      AMB.barB += (bb - AMB.barB) * 0.35f;
      for (int i = 0; i < AMB_GW * AMB_GH; i++)
        amb_grade(grid[i * 3] / 255.0f, grid[i * 3 + 1] / 255.0f, grid[i * 3 + 2] / 255.0f, satBoost, warmBias, AMB.tgt[i]);
    } else {
      AMB.hasScene = 0;
    }
  }

  /* 2. Artwork 4-tone cinema mood fallback when seekprev isn't active yet */
  if (!AMB.hasScene) {
    if (!AMB.palReady && artUrl && artUrl[0]) {
      Palette pal;
      if (img_palette(artUrl, 320, 180, 0, &pal) == 1) {
        AMB.palReady = 1;
        Swatch s0 = pal.vibrant.ok ? pal.vibrant : pal.light.ok ? pal.light : pal.muted;
        Swatch s1 = pal.muted.ok && fabsf(pal.muted.h - s0.h) > 16.0f ? pal.muted : (pal.dark.ok ? pal.dark : s0);
        Swatch s2 = pal.light.ok && fabsf(pal.light.h - s0.h) > 18.0f ? pal.light : s1;
        Swatch s3 = pal.dark.ok ? pal.dark : s0;
        if (s0.ok) {
          amb_rgb_f(hsl2rgb(s0.h, clampf(s0.s * 1.15f, 0.36f, 0.88f), clampf(s0.l, 0.36f, 0.60f)), AMB.pal[0]);
          amb_rgb_f(hsl2rgb(s1.ok ? s1.h : fmodf(s0.h + 40.0f, 360.0f), clampf((s1.ok ? s1.s : s0.s) * 1.05f, 0.28f, 0.82f), clampf(s1.ok ? s1.l : 0.44f, 0.30f, 0.56f)), AMB.pal[1]);
          amb_rgb_f(hsl2rgb(s2.ok ? s2.h : fmodf(s0.h + 150.0f, 360.0f), clampf((s2.ok ? s2.s : s0.s) * 0.95f, 0.24f, 0.78f), clampf(s2.ok ? s2.l : 0.40f, 0.28f, 0.54f)), AMB.pal[2]);
          amb_rgb_f(hsl2rgb(s3.ok ? s3.h : fmodf(s0.h + 210.0f, 360.0f), clampf((s3.ok ? s3.s : s0.s) * 0.90f, 0.22f, 0.74f), clampf(s3.ok ? s3.l : 0.34f, 0.26f, 0.48f)), AMB.pal[3]);
        }
      }
    }
    float tm = (float)now;
    float w1 = 0.5f + 0.5f * sinf(tm * 0.23f), w2 = 0.5f + 0.5f * cosf(tm * 0.17f);
    for (int gy = 0; gy < AMB_GH; gy++) {
      float fy0 = (float)gy / (float)(AMB_GH - 1);
      for (int gx = 0; gx < AMB_GW; gx++) {
        float fx0 = (float)gx / (float)(AMB_GW - 1);
        float u = clampf(fx0 + 0.14f * sinf(tm * 0.21f + fy0 * 2.2f), 0.0f, 1.0f);
        float v = clampf(fy0 + 0.14f * cosf(tm * 0.19f + fx0 * 2.4f), 0.0f, 1.0f);
        float r = (1 - u) * (1 - v) * AMB.pal[0][0] + u * (1 - v) * AMB.pal[1][0] + (1 - u) * v * AMB.pal[2][0] + u * v * AMB.pal[3][0];
        float g = (1 - u) * (1 - v) * AMB.pal[0][1] + u * (1 - v) * AMB.pal[1][1] + (1 - u) * v * AMB.pal[2][1] + u * v * AMB.pal[3][1];
        float b = (1 - u) * (1 - v) * AMB.pal[0][2] + u * (1 - v) * AMB.pal[1][2] + (1 - u) * v * AMB.pal[2][2] + u * v * AMB.pal[3][2];
        float br = 0.86f + 0.14f * (w1 * (1.0f - fx0) + w2 * fx0);
        amb_grade(r * br, g * br, b * br, satBoost * 0.92f, warmBias, AMB.tgt[gy * AMB_GW + gx]);
      }
    }
  }

  /* 3. Active video bounds (container fit + detected baked-in cinema letterbox) */
  float fit = fminf(W / (float)vw, H / (float)vh);
  float fw = vw * fit, fh = vh * fit;
  float fx = (W - fw) * 0.5f, fy = (H - fh) * 0.5f;
  float ay = fy, ab = fy + fh;
  if (fx < 8.0f && fy < 8.0f && AMB.barT >= 0.045f && AMB.barB >= 0.045f) {
    float btPx = fh * AMB.barT - 4.0f; if (btPx < 0.0f) btPx = 0.0f;
    float bbPx = fh * AMB.barB - 4.0f; if (bbPx < 0.0f) bbPx = 0.0f;
    ay = fy + btPx;
    ab = fy + fh - bbPx;
  }
  float leftW = fx, rightW = W - (fx + fw), topH = ay, botH = H - ab;
  if (leftW < 6.0f && rightW < 6.0f && topH < 6.0f && botH < 6.0f) return;

  float dimF = 1.0f - 0.55f * dimV;
  float oledF = 1.0f - clampf(atoi(store_get("oledDim", "0")) / 100.0f, 0.0f, 0.65f);
  amb_project(W, H, clampf(dt, 0.001f, 0.1f), rate, presetA * dimF * oledF, subsActive ? 0.74f : 0.86f,
              leftW, fx + fw, rightW, topH, ab, botH, inSnap, 234, 16, 240, 18);
}

#else

void ambient_feed_rgba(const unsigned char *px, int sw, int sh) {
  if (!px || sw < 16 || sh < 9) return;
  const char *ag = store_get("ambientGlow", "cinema");
  int warmBias = !strcmp(ag, "warm"), vivid = !strcmp(ag, "vivid"), cinema = !strcmp(ag, "cinema");
  float satBoost = vivid ? 1.56f : cinema ? 1.38f : 1.24f;

  /* 1. Detect baked-in letterbox & pillarbox bars (max 22% per side, ignored on dark frames) */
  int maxY = (sh * 22) / 100, maxX = (sw * 22) / 100;
  int dt = 0, db = 0, dl = 0, dr = 0;
  int brightTotal = 0, sampleTotal = 0;
  for (int y = 0; y < sh; y += 2) {
    const unsigned char *row = px + (size_t)y * (size_t)sw * 4;
    for (int x = 0; x < sw; x += 2) {
      int m = row[x * 4]; if (row[x * 4 + 1] > m) m = row[x * 4 + 1]; if (row[x * 4 + 2] > m) m = row[x * 4 + 2];
      if (m >= 18) brightTotal++;
      sampleTotal++;
    }
  }
  if (sampleTotal > 0 && brightTotal * 10 > sampleTotal) {
    for (int y = 0; y < maxY; y++) {
      const unsigned char *row = px + (size_t)y * (size_t)sw * 4;
      int dark = 0, n = 0;
      for (int x = 2; x < sw - 2; x += 2) {
        int m = row[x * 4]; if (row[x * 4 + 1] > m) m = row[x * 4 + 1]; if (row[x * 4 + 2] > m) m = row[x * 4 + 2];
        if (m < 16) dark++; n++;
      }
      if (n > 0 && dark * 100 >= n * 92) dt++; else break;
    }
    for (int y = sh - 1; y >= sh - maxY; y--) {
      const unsigned char *row = px + (size_t)y * (size_t)sw * 4;
      int dark = 0, n = 0;
      for (int x = 2; x < sw - 2; x += 2) {
        int m = row[x * 4]; if (row[x * 4 + 1] > m) m = row[x * 4 + 1]; if (row[x * 4 + 2] > m) m = row[x * 4 + 2];
        if (m < 16) dark++; n++;
      }
      if (n > 0 && dark * 100 >= n * 92) db++; else break;
    }
    for (int x = 0; x < maxX; x++) {
      int dark = 0, n = 0;
      for (int y = 2; y < sh - 2; y += 2) {
        const unsigned char *p = px + ((size_t)y * (size_t)sw + (size_t)x) * 4;
        int m = p[0]; if (p[1] > m) m = p[1]; if (p[2] > m) m = p[2];
        if (m < 16) dark++; n++;
      }
      if (n > 0 && dark * 100 >= n * 92) dl++; else break;
    }
    for (int x = sw - 1; x >= sw - maxX; x--) {
      int dark = 0, n = 0;
      for (int y = 2; y < sh - 2; y += 2) {
        const unsigned char *p = px + ((size_t)y * (size_t)sw + (size_t)x) * 4;
        int m = p[0]; if (p[1] > m) m = p[1]; if (p[2] > m) m = p[2];
        if (m < 16) dark++; n++;
      }
      if (n > 0 && dark * 100 >= n * 92) dr++; else break;
    }
    float ft = (float)dt / (float)sh, fb = (float)db / (float)sh;
    float fl = (float)dl / (float)sw, fr = (float)dr / (float)sw;
    if (ft < 0.045f || fb < 0.045f || fabsf(ft - fb) > 0.045f) { ft = 0.0f; fb = 0.0f; }
    if (fl < 0.045f || fr < 0.045f || fabsf(fl - fr) > 0.045f) { fl = 0.0f; fr = 0.0f; }
    AMB.barT = ft < AMB.barT ? ft : AMB.barT + (ft - AMB.barT) * 0.20f;
    AMB.barB = fb < AMB.barB ? fb : AMB.barB + (fb - AMB.barB) * 0.20f;
    AMB.barL = fl < AMB.barL ? fl : AMB.barL + (fl - AMB.barL) * 0.20f;
    AMB.barR = fr < AMB.barR ? fr : AMB.barR + (fr - AMB.barR) * 0.20f;
  }

  /* 2. Downsample strictly inside active picture bounds into the 16x9 color grid */
  int x0 = (int)(AMB.barL * sw + 0.5f), x1 = sw - (int)(AMB.barR * sw + 0.5f);
  int y0 = (int)(AMB.barT * sh + 0.5f), y1 = sh - (int)(AMB.barB * sh + 0.5f);
  if (x1 - x0 < AMB_GW) { x0 = 0; x1 = sw; }
  if (y1 - y0 < AMB_GH) { y0 = 0; y1 = sh; }
  int aw = x1 - x0, ah = y1 - y0;
  for (int gy = 0; gy < AMB_GH; gy++) {
    int py0 = y0 + (gy * ah) / AMB_GH, py1 = y0 + ((gy + 1) * ah) / AMB_GH;
    if (py1 <= py0) py1 = py0 + 1;
    if (py1 > y1) py1 = y1;
    for (int gx = 0; gx < AMB_GW; gx++) {
      int px0 = x0 + (gx * aw) / AMB_GW, px1 = x0 + ((gx + 1) * aw) / AMB_GW;
      if (px1 <= px0) px1 = px0 + 1;
      if (px1 > x1) px1 = x1;
      long sr = 0, sg = 0, sb = 0, cnt = 0;
      for (int y = py0; y < py1; y++) {
        const unsigned char *row = px + (size_t)y * (size_t)sw * 4;
        for (int x = px0; x < px1; x++) {
          sr += row[x * 4]; sg += row[x * 4 + 1]; sb += row[x * 4 + 2]; cnt++;
        }
      }
      if (cnt > 0) amb_grade((float)sr / (cnt * 255.0f), (float)sg / (cnt * 255.0f), (float)sb / (cnt * 255.0f), satBoost, warmBias, AMB.tgt[gy * AMB_GW + gx]);
      else { AMB.tgt[gy * AMB_GW + gx][0] = AMB.tgt[gy * AMB_GW + gx][1] = AMB.tgt[gy * AMB_GW + gx][2] = 0.0f; }
    }
  }
  AMB.hasLive = 1;
}

void ambient_draw_phone(int active, float W, float H, float dt, float uiAlpha) {
  AMB.wantSample = 0;
  if (!active) return;
  const char *ag = store_get("ambientGlow", "cinema");
  if (!strcmp(ag, "off")) return;
  int vw = video_width(), vh = video_height();
  if (vw <= 0 || vh <= 0) return;

  float fit = fminf(W / (float)vw, H / (float)vh);
  float fw = vw * fit, fh = vh * fit;
  float fx = (W - fw) * 0.5f, fy = (H - fh) * 0.5f;
  float al = fx + fmaxf(0.0f, fw * AMB.barL - 4.0f);
  float ar = fx + fw - fmaxf(0.0f, fw * AMB.barR - 4.0f);
  float at = fy + fmaxf(0.0f, fh * AMB.barT - 4.0f);
  float ab = fy + fh - fmaxf(0.0f, fh * AMB.barB - 4.0f);
  float leftW = al, rightW = W - ar, topH = at, botH = H - ab;
  if (leftW < 6.0f && rightW < 6.0f && topH < 6.0f && botH < 6.0f) {
    /* Probe once before first live sample to detect baked-in letterbox bars, then idle on full-screen video */
    if (!AMB.hasLive) AMB.wantSample = 1;
    return;
  }
  AMB.wantSample = 1;

  int warmBias = !strcmp(ag, "warm"), vivid = !strcmp(ag, "vivid"), cinema = !strcmp(ag, "cinema");
  if (!AMB.hasLive) {
    float c0[3] = { ((ACC2 >> 16) & 255) / 255.0f, ((ACC2 >> 8) & 255) / 255.0f, (ACC2 & 255) / 255.0f };
    float c1[3] = { ((ACC >> 16) & 255) / 255.0f, ((ACC >> 8) & 255) / 255.0f, (ACC & 255) / 255.0f };
    for (int i = 0; i < AMB_GW * AMB_GH; i++) {
      float u = (float)(i % AMB_GW) / (float)(AMB_GW - 1);
      amb_grade((c0[0] * (1 - u) + c1[0] * u) * 0.55f, (c0[1] * (1 - u) + c1[1] * u) * 0.55f, (c0[2] * (1 - u) + c1[2] * u) * 0.55f, 1.2f, warmBias, AMB.tgt[i]);
    }
  }
  const char *sp = store_get("ambientSpeed", "balanced");
  float rate = !strcmp(sp, "dynamic") ? 5.8f : !strcmp(sp, "calm") ? 1.0f : 2.6f;
  float presetA = warmBias ? 0.44f : vivid ? 0.78f : cinema ? 0.56f : 0.36f;
  float dimF = 1.0f - 0.55f * uiAlpha;
  float oledF = 1.0f - clampf(atoi(store_get("oledDim", "0")) / 100.0f, 0.0f, 0.65f);
  amb_project(W, H, clampf(dt, 0.001f, 0.1f), rate, presetA * dimF * oledF, 0.78f,
              leftW, ar, rightW, topH, ab, botH, 0, 232, 14, 238, 16);
}

int ambient_want_sample(void) { return AMB.wantSample; }

int ambient_should_snap(int playing, double seekAt, double now) {
  int seekPulse = seekAt != AMB.lastSeek && now - seekAt > 0.15;
  if (seekPulse) AMB.lastSeek = seekAt;
  const char *curAgMode = store_get("ambientGlow", "cinema");
  int agChanged = strcmp(AMB.lastAgMode, curAgMode) != 0;
  if (agChanged) snprintf(AMB.lastAgMode, sizeof AMB.lastAgMode, "%s", curAgMode);
  return AMB.wantSample && ((playing && (now - AMB.snapAt >= 0.12)) || seekPulse || agChanged || !AMB.hasLive);
}

void ambient_mark_snap(double now) { AMB.snapAt = now; }

#endif
