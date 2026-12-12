#ifndef SWR_PORT_INPUT_H
#define SWR_PORT_INPUT_H

/* Gamepads and touch controls as keyboard input (port_input.c). */

#ifdef __cplusplus
extern "C" {
#endif

union SDL_Event;

typedef struct Port_InputMouse {
    int message; /* 0 move, 1 left button down, 2 left button up */
    float x, y;  /* swapchain pixels */
} Port_InputMouse;

void Port_Input_Init(void);
/* Takes gamepad and touch events; returns 1 when it produced a mouse event (Port_Input_NextMouse). */
int Port_Input_HandleEvent(const union SDL_Event* ev);
int Port_Input_NextMouse(Port_InputMouse* out);
/* A menu key message (WM_KEYDOWN/WM_KEYUP with a virtual key) waiting to be posted. */
int Port_Input_NextKeyMessage(int* down, unsigned* vk);
/* Once per stdControl read: samples gamepads and the touch stick. */
void Port_Input_Poll(void);
/* DirectInput key held by a gamepad or touch control. */
int Port_Input_KeyDown(int dik);
/* 0..1 for the arrow keys from a stick, else 0 or 1. */
float Port_Input_KeyAxis(int dik);
int Port_Input_MouseButtonDown(void);
/* port_gpu.c calls this while presenting: queues the touch overlay's sprites. */
void Port_Input_DrawOverlay(int extW, int extH, int sx0, int sy0, int sx1, int sy1,
                            int fx0, int fy0, int fx1, int fy1);

#ifdef __cplusplus
}
#endif

#endif
