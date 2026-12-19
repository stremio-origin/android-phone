/* Curated Netflix-style genre collections shared between webOS TV and Android Phone Discover/Explore.
   Each collection maps to a standard Stremio/Cinemeta genre and carries a tasteful gradient pair
   plus a concise tagline (translated via T(...) at draw time). */
#ifndef SB_DISCGENRE_H
#define SB_DISCGENRE_H

#include <stdint.h>

typedef struct {
  const char *genre; /* Stremio/Cinemeta genre query value */
  const char *title; /* Curated Netflix-style collection title */
  const char *sub;   /* Short tagline */
  uint32_t c1;       /* Primary gradient RGB (0xRRGGBB) */
  uint32_t c2;       /* Deep secondary gradient RGB (0xRRGGBB) */
} DiscGenreCol;

#define DG_MAX 14

static const DiscGenreCol DISC_GENRES[DG_MAX] = {
  { "Action",      "Action & Adrenaline",    "High-octane picks",   0xb91c1cu, 0x3b0a12u },
  { "Sci-Fi",      "Sci-Fi Worlds",          "Beyond the stars",    0x0284c7u, 0x1e1b4bu },
  { "Thriller",    "Edge-of-Seat Thrillers", "Tense & gripping",    0xc2410cu, 0x1c1917u },
  { "Comedy",      "Laugh Out Loud",         "Pure comedy gold",    0xca8a04u, 0x422006u },
  { "Horror",      "Dark Horror & Chills",   "Late-night scares",   0x881337u, 0x18090eu },
  { "Crime",       "Crime & Noir",           "Heists & secrets",    0x334155u, 0x0f172au },
  { "Drama",       "Deep Drama",             "Powerful stories",    0x7e22ceu, 0x220d36u },
  { "Mystery",     "Mystery & Twists",       "Clues & surprises",   0x0f766eu, 0x0b2224u },
  { "Fantasy",     "Epic Fantasy",           "Myth & magic",        0x4f46e5u, 0x1e1640u },
  { "Family",      "Feel-Good Family",       "Fun for everyone",    0x0ea5e9u, 0x0f3b3cu },
  { "Animation",   "Animated Universes",     "Worlds in motion",    0xdb2777u, 0x311038u },
  { "Romance",     "Romance & Heart",        "Love & chemistry",    0xe11d48u, 0x3d0d1fu },
  { "Documentary", "True Stories",           "Real-world picks",    0x4d7c0fu, 0x182410u },
  { "Adventure",   "Great Adventures",       "Journeys & quests",   0xb45309u, 0x134e4au },
};

#endif
