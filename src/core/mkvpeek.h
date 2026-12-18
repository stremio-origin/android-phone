/* Lightweight 1-shot MKV header peek (Stream Picker track inspector).
   Reads only the first 64 KB (plus Tracks element if relocated via SeekHead)
   over HTTP Range to inspect video codec/DV profile, embedded audio tracks
   (language, codec, channels), and subtitle languages before playback starts.
   Kept separate from core/mkvsubs.c to minimize upstream diff. */
#ifndef SB_MKVPEEK_H
#define SB_MKVPEEK_H

typedef struct {
  int state; /* 0 probing, 1 ok, -1 not MKV / failed */
  char vcodec[32];
  int dvProfile, dvEl;
  int naudio;
  char audio[8][48];
  int nsubs;
  char subs[16][24];
  double dur;
  long long size;
} MkvPeek;

void mkv_peek_start(const char *url);
int  mkv_peek_get(const char *url, MkvPeek *out);

#endif
