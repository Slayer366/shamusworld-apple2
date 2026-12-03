#ifndef OSK_H
#define OSK_H

#include <SDL2/SDL.h>

bool OSK_IsVisible();
void OSK_Toggle();
void OSK_Show();
void OSK_Hide();
void OSK_Cleanup();

bool OSK_HandleEvent(SDL_Event* event);

void OSK_Draw(SDL_Renderer* renderer);
void OSK_EndFrame(void);

#endif // OSK_H