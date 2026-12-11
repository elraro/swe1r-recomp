#include "Platform/stdControl.h"
#include "globals.h"
#include "engine_config.h"
#include <SDL3/SDL.h>
#include "port_input.h"
#include <string.h>

static int s_startup = 0;

static int dik_from_sdl_scancode(SDL_Scancode sc)
{
    switch (sc) {
    case SDL_SCANCODE_ESCAPE: return 0x01;
    case SDL_SCANCODE_AC_BACK: return 0x01; /* Android back button */
    case SDL_SCANCODE_1: return 0x02;
    case SDL_SCANCODE_2: return 0x03;
    case SDL_SCANCODE_3: return 0x04;
    case SDL_SCANCODE_4: return 0x05;
    case SDL_SCANCODE_5: return 0x06;
    case SDL_SCANCODE_6: return 0x07;
    case SDL_SCANCODE_7: return 0x08;
    case SDL_SCANCODE_8: return 0x09;
    case SDL_SCANCODE_9: return 0x0A;
    case SDL_SCANCODE_0: return 0x0B;
    case SDL_SCANCODE_MINUS: return 0x0C;
    case SDL_SCANCODE_EQUALS: return 0x0D;
    case SDL_SCANCODE_BACKSPACE: return 0x0E;
    case SDL_SCANCODE_TAB: return 0x0F;
    case SDL_SCANCODE_Q: return 0x10;
    case SDL_SCANCODE_W: return 0x11;
    case SDL_SCANCODE_E: return 0x12;
    case SDL_SCANCODE_R: return 0x13;
    case SDL_SCANCODE_T: return 0x14;
    case SDL_SCANCODE_Y: return 0x15;
    case SDL_SCANCODE_U: return 0x16;
    case SDL_SCANCODE_I: return 0x17;
    case SDL_SCANCODE_O: return 0x18;
    case SDL_SCANCODE_P: return 0x19;
    case SDL_SCANCODE_LEFTBRACKET: return 0x1A;
    case SDL_SCANCODE_RIGHTBRACKET: return 0x1B;
    case SDL_SCANCODE_RETURN: return 0x1C;
    case SDL_SCANCODE_LCTRL: return 0x1D;
    case SDL_SCANCODE_A: return 0x1E;
    case SDL_SCANCODE_S: return 0x1F;
    case SDL_SCANCODE_D: return 0x20;
    case SDL_SCANCODE_F: return 0x21;
    case SDL_SCANCODE_G: return 0x22;
    case SDL_SCANCODE_H: return 0x23;
    case SDL_SCANCODE_J: return 0x24;
    case SDL_SCANCODE_K: return 0x25;
    case SDL_SCANCODE_L: return 0x26;
    case SDL_SCANCODE_SEMICOLON: return 0x27;
    case SDL_SCANCODE_APOSTROPHE: return 0x28;
    case SDL_SCANCODE_GRAVE: return 0x29;
    case SDL_SCANCODE_LSHIFT: return 0x2A;
    case SDL_SCANCODE_BACKSLASH: return 0x2B;
    case SDL_SCANCODE_Z: return 0x2C;
    case SDL_SCANCODE_X: return 0x2D;
    case SDL_SCANCODE_C: return 0x2E;
    case SDL_SCANCODE_V: return 0x2F;
    case SDL_SCANCODE_B: return 0x30;
    case SDL_SCANCODE_N: return 0x31;
    case SDL_SCANCODE_M: return 0x32;
    case SDL_SCANCODE_COMMA: return 0x33;
    case SDL_SCANCODE_PERIOD: return 0x34;
    case SDL_SCANCODE_SLASH: return 0x35;
    case SDL_SCANCODE_RSHIFT: return 0x36;
    case SDL_SCANCODE_KP_MULTIPLY: return 0x37;
    case SDL_SCANCODE_LALT: return 0x38;
    case SDL_SCANCODE_SPACE: return 0x39;
    case SDL_SCANCODE_CAPSLOCK: return 0x3A;
    case SDL_SCANCODE_F1: return 0x3B;
    case SDL_SCANCODE_F2: return 0x3C;
    case SDL_SCANCODE_F3: return 0x3D;
    case SDL_SCANCODE_F4: return 0x3E;
    case SDL_SCANCODE_F5: return 0x3F;
    case SDL_SCANCODE_F6: return 0x40;
    case SDL_SCANCODE_F7: return 0x41;
    case SDL_SCANCODE_F8: return 0x42;
    case SDL_SCANCODE_F9: return 0x43;
    case SDL_SCANCODE_F10: return 0x44;
    case SDL_SCANCODE_NUMLOCKCLEAR: return 0x45;
    case SDL_SCANCODE_SCROLLLOCK: return 0x46;
    case SDL_SCANCODE_KP_7: return 0x47;
    case SDL_SCANCODE_KP_8: return 0x48;
    case SDL_SCANCODE_KP_9: return 0x49;
    case SDL_SCANCODE_KP_MINUS: return 0x4A;
    case SDL_SCANCODE_KP_4: return 0x4B;
    case SDL_SCANCODE_KP_5: return 0x4C;
    case SDL_SCANCODE_KP_6: return 0x4D;
    case SDL_SCANCODE_KP_PLUS: return 0x4E;
    case SDL_SCANCODE_KP_1: return 0x4F;
    case SDL_SCANCODE_KP_2: return 0x50;
    case SDL_SCANCODE_KP_3: return 0x51;
    case SDL_SCANCODE_KP_0: return 0x52;
    case SDL_SCANCODE_KP_PERIOD: return 0x53;
    case SDL_SCANCODE_F11: return 0x57;
    case SDL_SCANCODE_F12: return 0x58;
    case SDL_SCANCODE_KP_ENTER: return 0x9C;
    case SDL_SCANCODE_RCTRL: return 0x9D;
    case SDL_SCANCODE_RALT: return 0xB8;
    case SDL_SCANCODE_HOME: return 0xC7;
    case SDL_SCANCODE_UP: return 0xC8;
    case SDL_SCANCODE_PAGEUP: return 0xC9;
    case SDL_SCANCODE_LEFT: return 0xCB;
    case SDL_SCANCODE_RIGHT: return 0xCD;
    case SDL_SCANCODE_END: return 0xCF;
    case SDL_SCANCODE_DOWN: return 0xD0;
    case SDL_SCANCODE_PAGEDOWN: return 0xD1;
    case SDL_SCANCODE_INSERT: return 0xD2;
    case SDL_SCANCODE_DELETE: return 0xD3;
    default: return 0;
    }
}

int stdControl_Startup(void)
{
    if (stdControl_g_bStartup != 0) return 1;
    memset(stdControl_aKeyInfos, 0, sizeof(stdControl_aKeyInfos));
    memset(stdControl_aAxes, 0, sizeof(stdControl_aAxes));
    memset(stdControl_aAxisPos, 0, sizeof(stdControl_aAxisPos));
    stdControl_g_bStartup = 1;
    stdControl_bControlsActive = 1;
    s_startup = 1;
    return 0;
}
void stdControl_Shutdown(void) { stdControl_g_bStartup = 0; s_startup = 0; }
int stdControl_Open(void) { stdControl_g_bOpen = 1; stdControl_bControlsActive = 1; return 0; }
void stdControl_Close(void) { stdControl_bControlsActive = 0; stdControl_g_bOpen = 0; }
void stdControl_Reset(void) { memset(stdControl_aKeyInfos, 0, sizeof(stdControl_aKeyInfos)); memset(stdControl_aAxisPos, 0, sizeof(stdControl_aAxisPos)); }
int stdControl_EnableAxis(int axisID) { (void)axisID; return 1; }
void stdControl_EnableAxisRead(unsigned int axisID) { (void)axisID; }
void stdControl_RegisterAxis(int axisID, int min, int max, float scale) { (void)axisID; (void)min; (void)max; (void)scale; }
void stdControl_SetAxisDeadzone(float deadzone, int joystick, int axis) { (void)deadzone; (void)joystick; (void)axis; }
void stdControl_SetMouseRange(float xRange, float yRange) { (void)xRange; (void)yRange; }
int stdControl_SetActivation(int bActive) { stdControl_bControlsActive = bActive; return 0; }
void stdControl_InitJoysticks(void) {}
void stdControl_InitKeyboard(void) {}
void stdControl_InitMouse(void) {}

static void port_update_keyboard(void)
{
    int numkeys = 0;
    const bool* state = SDL_GetKeyboardState(&numkeys);
    if (!state) return;
    /* clear previous DIK states */
    /* keep 0x200+ mouse buttons */
    for (int i = 0; i < 256; i++) stdControl_aKeyInfos[i] = 0;
    for (int sc = 0; sc < numkeys; sc++) {
        if (!state[sc]) continue;
        int dik = dik_from_sdl_scancode((SDL_Scancode)sc);
        if (dik > 0 && dik < (int)(sizeof(stdControl_aKeyInfos)/sizeof(stdControl_aKeyInfos[0])))
            stdControl_aKeyInfos[dik] = 1;
    }
    /* gamepads and touch controls press the same keys */
    Port_Input_Poll();
    for (int i = 1; i < 256; i++)
        if (Port_Input_KeyDown(i)) stdControl_aKeyInfos[i] = 1;
}

static void port_update_mouse(void)
{
    float dx=0, dy=0;
    Uint32 buttons = SDL_GetRelativeMouseState(&dx, &dy);
    /* mouse axes */
    stdControl_aAxisPos[STDCONTROL_MOUSE_AXIS_BASE + 0] = (int)dx;
    stdControl_aAxisPos[STDCONTROL_MOUSE_AXIS_BASE + 1] = (int)dy;
    stdControl_aAxisPos[STDCONTROL_MOUSE_AXIS_BASE + 2] = 0;
    /* mouse buttons */
    int base = STDCONTROL_MOUSE_KEY_BASE;
    if (base + 3 < (int)(sizeof(stdControl_aKeyInfos)/sizeof(stdControl_aKeyInfos[0]))) {
        stdControl_aKeyInfos[base + 0] = ((buttons & SDL_BUTTON_LMASK) || Port_Input_MouseButtonDown()) ? 1 : 0;
        stdControl_aKeyInfos[base + 1] = (buttons & SDL_BUTTON_RMASK) ? 1 : 0;
        stdControl_aKeyInfos[base + 2] = (buttons & SDL_BUTTON_MMASK) ? 1 : 0;
        stdControl_aKeyInfos[base + 3] = (buttons & SDL_BUTTON_X1MASK) ? 1 : 0;
    }
}

void stdControl_ReadKeyboard(void) { port_update_keyboard(); }
void stdControl_ReadJoysticks(void) {}
void stdControl_ReadMouse(void) { port_update_mouse(); }

void stdControl_ReadControls(void)
{
    if (!stdControl_bControlsActive) return;
    SDL_PumpEvents();
    memset(stdControl_aKeyIdleTimes, 0, sizeof(stdControl_aKeyIdleTimes));
    memset(stdControl_g_aKeyPressCounter, 0, sizeof(stdControl_g_aKeyPressCounter));
    stdControl_bControlsIdle = 1;
    stdControl_curReadTime = SDL_GetTicks();
    stdControl_readDeltaTime = stdControl_curReadTime - stdControl_lastReadTime;
    if (stdControl_readDeltaTime == 0) stdControl_readDeltaTime = 1;
    /* don't clear mouse axes before reading; ReadMouse sets them */
    port_update_keyboard();
    port_update_mouse();
    /* mark not idle if any key/mouse button pressed or mouse moved */
    for (unsigned int i = 0; i < sizeof(stdControl_aKeyInfos)/sizeof(stdControl_aKeyInfos[0]); i++) {
        if (stdControl_aKeyInfos[i]) { stdControl_bControlsIdle = 0; stdControl_g_aKeyPressCounter[i] = stdControl_aKeyInfos[i]; }
    }
    if (stdControl_aAxisPos[STDCONTROL_MOUSE_AXIS_BASE + 0] != 0 || stdControl_aAxisPos[STDCONTROL_MOUSE_AXIS_BASE + 1] != 0)
        stdControl_bControlsIdle = 0;
    stdControl_lastReadTime = stdControl_curReadTime;
}

long double stdControl_ReadAxis(int controlId)
{
    if (controlId < 0) return 0.0;
    if (controlId >= (int)(sizeof(stdControl_aAxisPos)/sizeof(stdControl_aAxisPos[0]))) return 0.0;
    return (long double)stdControl_aAxisPos[controlId];
}
long double stdControl_ReadKeyAsAxis(unsigned int keyId)
{
    /* a stick held part way gives the arrow keys part of their travel */
    float analog = keyId < 256 ? Port_Input_KeyAxis((int)keyId) : 0.0f;
    if (analog > 0.0f && analog < 1.0f) return analog;
    return stdControl_ReadKey(keyId, NULL) ? 1.0 : 0.0;
}
int stdControl_ReadAxisAsKeyEx(int controlId) { (void)controlId; return 0; }
int stdControl_ReadKey(unsigned int keyNum, int* pNumPressed)
{
    unsigned int max = (unsigned int)(sizeof(stdControl_aKeyInfos)/sizeof(stdControl_aKeyInfos[0]));
    if (keyNum >= max) { if (pNumPressed) *pNumPressed = 0; return 0; }
    if (pNumPressed) *pNumPressed = stdControl_aKeyInfos[keyNum];
    return stdControl_aKeyInfos[keyNum] > 0;
}
