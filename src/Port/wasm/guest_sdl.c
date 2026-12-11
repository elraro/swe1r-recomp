/* The wasm32 game's side of SDL (cmake/WasmPort.cmake).
 *
 * The game's port code calls SDL through SDL's own headers; the calls listed in imports.txt are
 * wasm imports, which host_sdl.c implements natively. What needs no native call is here: wasm32
 * has a single thread, so mutexes do nothing, and the keyboard state is copied in. */
#include <SDL3/SDL.h>

#include "Port/port_input.h"

SDL_Mutex* SDL_CreateMutex(void)
{
    static int dummy;
    return (SDL_Mutex*)&dummy;
}
void SDL_LockMutex(SDL_Mutex* mutex) { (void)mutex; }
void SDL_UnlockMutex(SDL_Mutex* mutex) { (void)mutex; }
void SDL_DestroyMutex(SDL_Mutex* mutex) { (void)mutex; }

/* host_sdl.c: copies SDL's keyboard state (bool per scancode) into state. */
int swrhost_keyboard_state(bool* state, int count);

const bool* SDL_GetKeyboardState(int* numkeys)
{
    static bool keys[SDL_SCANCODE_COUNT];
    swrhost_keyboard_state(keys, SDL_SCANCODE_COUNT);
    if (numkeys) *numkeys = SDL_SCANCODE_COUNT;
    return keys;
}

/* The native SDL_PollEvent gives every event to port_input.c before copying it in here. */
int Port_Input_HandleEvent(const union SDL_Event* ev)
{
    (void)ev;
    return 0;
}
