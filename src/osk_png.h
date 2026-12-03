#ifndef OSK_PNG_H
#define OSK_PNG_H

#include <SDL2/SDL.h>

// Decodes the PNG embedded in osk_png.cpp into an SDL surface.
SDL_Surface *OSK_LoadEmbeddedPNG(void);

#endif
