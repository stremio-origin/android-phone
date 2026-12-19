/* Minimal SDL2 header stub for headless C unit tests (CI & host machines without SDL2 dev headers) */
#ifndef SB_TEST_SDL_STUB_H
#define SB_TEST_SDL_STUB_H
#include <stdint.h>
typedef uint32_t Uint32;
typedef struct SDL_Window SDL_Window;
typedef union SDL_Event SDL_Event;
typedef struct SDL_KeyboardEvent SDL_KeyboardEvent;
#endif
