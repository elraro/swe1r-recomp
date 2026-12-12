/* Input the PC game never had: gamepads (SDL3) and, on Android, on-screen touch controls.
 *
 * Both act as the keyboard the game already understands: they press DirectInput keys from the
 * game's default keyboard bindings (swrControl_defaultBindingsKeyboard), which port_stdcontrol.c
 * merges into stdControl's key table, and give the arrow keys an analog value for steering and
 * pitch (stdControl_ReadKeyAsAxis). Menu navigation goes through window messages, so buttons that
 * matter in menus also post WM_KEYDOWN/WM_KEYUP (port_w32.c).
 *
 * The touch overlay is drawn by port_gpu.c into the bars left and right of the letterboxed
 * frame. Touches that miss every control act as the mouse in the game's frame. */
#include <SDL3/SDL.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "port_input.h"

/* DirectInput key codes (dinput.h) */
enum {
    K_ESCAPE = 0x01, K_TAB = 0x0F, K_R = 0x13, K_RETURN = 0x1C, K_S = 0x1F, K_GRAVE = 0x29,
    K_LSHIFT = 0x2A, K_W = 0x11, K_A = 0x1E, K_D = 0x20, K_SPACE = 0x39,
    K_UP = 0xC8, K_LEFT = 0xCB, K_RIGHT = 0xCD, K_DOWN = 0xD0,
};
/* Windows virtual keys for menu messages */
enum { VKC_RETURN = 0x0D, VKC_ESCAPE = 0x1B, VKC_SPACE = 0x20, VKC_LEFT = 0x25, VKC_UP = 0x26, VKC_RIGHT = 0x27, VKC_DOWN = 0x28 };

static uint8_t s_keys[256];     /* touch + gamepad, this read */
static float s_axisX, s_axisY;  /* -1..1: steer (right +), pitch (up +) */

/* ---- menu key messages ------------------------------------------------------------------- */

#define MSGQ 32
static struct { int down; unsigned vk; } s_msgq[MSGQ];
static int s_msgHead, s_msgCount;

static void queue_vk(int down, unsigned vk)
{
    if (s_msgCount >= MSGQ) return;
    s_msgq[(s_msgHead + s_msgCount) % MSGQ].down = down;
    s_msgq[(s_msgHead + s_msgCount) % MSGQ].vk = vk;
    s_msgCount++;
}

int Port_Input_NextKeyMessage(int* down, unsigned* vk)
{
    if (!s_msgCount) return 0;
    *down = s_msgq[s_msgHead].down;
    *vk = s_msgq[s_msgHead].vk;
    s_msgHead = (s_msgHead + 1) % MSGQ;
    s_msgCount--;
    return 1;
}

/* Arrow messages follow the analog direction, with hysteresis, so a stick or the touch stick can
 * walk through menus. */
static int s_dirHeld[4]; /* left, right, up, down */
static void update_direction_messages(float x, float y)
{
    static const unsigned vks[4] = { VKC_LEFT, VKC_RIGHT, VKC_UP, VKC_DOWN };
    float v[4] = { -x, x, y, -y };
    for (int i = 0; i < 4; i++) {
        if (!s_dirHeld[i] && v[i] > 0.6f) { s_dirHeld[i] = 1; queue_vk(1, vks[i]); }
        else if (s_dirHeld[i] && v[i] < 0.4f) { s_dirHeld[i] = 0; queue_vk(0, vks[i]); }
    }
}

/* ---- gamepads ---------------------------------------------------------------------------- */

#define MAX_PADS 4
static SDL_Gamepad* s_pads[MAX_PADS];

static int gamepad_count(void)
{
    int n = 0;
    for (int i = 0; i < MAX_PADS; i++) if (s_pads[i]) n++;
    return n;
}

static void open_pad(SDL_JoystickID id)
{
    for (int i = 0; i < MAX_PADS; i++) if (s_pads[i] && SDL_GetGamepadID(s_pads[i]) == id) return;
    for (int i = 0; i < MAX_PADS; i++) {
        if (!s_pads[i]) {
            s_pads[i] = SDL_OpenGamepad(id);
            if (s_pads[i]) fprintf(stderr, "[input] gamepad: %s\n", SDL_GetGamepadName(s_pads[i]));
            return;
        }
    }
}

static void close_pad(SDL_JoystickID id)
{
    for (int i = 0; i < MAX_PADS; i++) {
        if (s_pads[i] && SDL_GetGamepadID(s_pads[i]) == id) {
            SDL_CloseGamepad(s_pads[i]);
            s_pads[i] = NULL;
        }
    }
}

static const struct { SDL_GamepadButton button; uint8_t dik; unsigned vk; } s_padMap[] = {
    { SDL_GAMEPAD_BUTTON_SOUTH,          K_RETURN, VKC_RETURN },  /* thrust / menu select */
    { SDL_GAMEPAD_BUTTON_EAST,           K_ESCAPE, VKC_ESCAPE },  /* menu back */
    { SDL_GAMEPAD_BUTTON_WEST,           K_LSHIFT, 0 },           /* boost */
    { SDL_GAMEPAD_BUTTON_NORTH,          K_R,      0 },           /* repair */
    { SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,  K_SPACE,  0 },           /* slide */
    { SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, K_TAB,    0 },           /* look back */
    { SDL_GAMEPAD_BUTTON_BACK,           K_GRAVE,  0 },           /* camera */
    { SDL_GAMEPAD_BUTTON_START,          K_ESCAPE, VKC_ESCAPE },  /* pause */
    { SDL_GAMEPAD_BUTTON_DPAD_UP,        K_UP,     VKC_UP },
    { SDL_GAMEPAD_BUTTON_DPAD_DOWN,      K_DOWN,   VKC_DOWN },
    { SDL_GAMEPAD_BUTTON_DPAD_LEFT,      K_LEFT,   VKC_LEFT },
    { SDL_GAMEPAD_BUTTON_DPAD_RIGHT,     K_RIGHT,  VKC_RIGHT },
};

static float stick(Sint16 raw)
{
    float v = raw / 32767.0f;
    const float dead = 0.2f;
    if (v > -dead && v < dead) return 0.0f;
    v = (v > 0 ? v - dead : v + dead) / (1.0f - dead);
    return v < -1 ? -1 : v > 1 ? 1 : v;
}

/* ---- touch overlay ----------------------------------------------------------------------- */

enum { C_THRUST, C_BOOST, C_BRAKE, C_SLIDE, C_REPAIR, C_PAUSE, C_CAMERA, C_LOOK, C_COUNT };
static const struct { const char* label; uint8_t dik; unsigned vk; } s_ctl[C_COUNT] = {
    [C_THRUST] = { "THRUST", K_RETURN, VKC_RETURN },
    [C_BOOST]  = { "BOOST",  K_LSHIFT, 0 },
    [C_BRAKE]  = { "BRAKE",  K_S,      0 },
    [C_SLIDE]  = { "SLIDE",  K_SPACE,  0 },
    [C_REPAIR] = { "FIX",    K_R,      0 },
    [C_PAUSE]  = { "#",      K_ESCAPE, VKC_ESCAPE },
    [C_CAMERA] = { "CAM",    K_GRAVE,  0 },
    [C_LOOK]   = { "BACK",   K_TAB,    0 },
};
/* sprite slots in port_gpu.c: two per control (up, pressed), then the stick */
#define SLOT_CTL(c, pressed) ((c) * 2 + (pressed))
#define SLOT_STICK_BASE (C_COUNT * 2)
#define SLOT_STICK_KNOB (C_COUNT * 2 + 1)

typedef struct { float cx, cy, r; } Circle;
static Circle s_ctlPos[C_COUNT];
static Circle s_stickBase;
static float s_stickKnobR;
static int s_layoutW, s_layoutH; /* layout made for this swapchain size */
static int s_layoutSafe[4];        /* ... and this safe area (cutouts, system bars) */
static int s_screenW, s_screenH; /* swapchain size, last frame */
static int s_frame[4];           /* frame rect in swapchain pixels */
static int s_overlayOn = -1;     /* -1: not decided yet */

#define MAX_FINGERS 10
enum { F_NONE, F_CONTROL, F_STICK, F_MOUSE };
static struct { SDL_FingerID id; int kind, ctl; } s_fingers[MAX_FINGERS];
static int s_ctlDown[C_COUNT];
static float s_touchX, s_touchY; /* touch stick */
static int s_mouseDown;
static int s_hasMouseEvent;
static Port_InputMouse s_mouseEvent;

static int overlay_enabled(void)
{
#ifdef __ANDROID__
    if (s_overlayOn < 0) {
        const char* e = getenv("SWR_TOUCH_CONTROLS");
        s_overlayOn = !(e && e[0] == '0');
    }
    return s_overlayOn && gamepad_count() == 0;
#else
    return 0;
#endif
}

/* 5x7 glyphs, one byte per row, bit 4 = leftmost; '#' is the pause sign */
static const struct { char c; uint8_t rows[7]; } s_font[] = {
    {'A',{0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}}, {'B',{0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}},
    {'C',{0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}}, {'D',{0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}},
    {'E',{0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}}, {'F',{0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}},
    {'H',{0x11,0x11,0x11,0x1F,0x11,0x11,0x11}}, {'I',{0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}},
    {'K',{0x11,0x12,0x14,0x18,0x14,0x12,0x11}}, {'L',{0x10,0x10,0x10,0x10,0x10,0x10,0x1F}},
    {'M',{0x11,0x1B,0x15,0x15,0x11,0x11,0x11}}, {'O',{0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}},
    {'R',{0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}}, {'S',{0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}},
    {'T',{0x1F,0x04,0x04,0x04,0x04,0x04,0x04}}, {'U',{0x11,0x11,0x11,0x11,0x11,0x11,0x0E}},
    {'X',{0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}}, {'#',{0x1B,0x1B,0x1B,0x1B,0x1B,0x1B,0x1B}},
};

static const uint8_t* glyph(char c)
{
    for (size_t i = 0; i < sizeof(s_font) / sizeof(s_font[0]); i++)
        if (s_font[i].c == c) return s_font[i].rows;
    return NULL;
}

static void put(uint8_t* px, int size, int x, int y, uint8_t r, uint8_t g, uint8_t b)
{
    if (x < 0 || y < 0 || x >= size || y >= size) return;
    uint8_t* p = px + ((size_t)y * size + x) * 4;
    p[0] = r; p[1] = g; p[2] = b; p[3] = 255;
}

/* A round control on bg (black: the letterbox bars): filled disc, ring, label. */
static void render_circle_sprite(uint8_t* px, int size, float fill, float ring, uint8_t ringR,
                                 uint8_t ringG, uint8_t ringB, const uint8_t bg[3], const char* label)
{
    float c = (size - 1) * 0.5f, r = size * 0.5f - 1.0f;
    float ringW = size / 22.0f < 2.0f ? 2.0f : size / 22.0f;
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            float d = sqrtf((x - c) * (x - c) + (y - c) * (y - c));
            float inside = r - d + 0.5f;           /* coverage of the disc */
            inside = inside < 0 ? 0 : inside > 1 ? 1 : inside;
            float inRing = (d - (r - ringW)) + 0.5f; /* coverage of the ring band */
            inRing = inRing < 0 ? 0 : inRing > 1 ? 1 : inRing;
            float fr = 255.0f * fill, fb = 255.0f * fill * 1.15f;  /* fill, slightly blue */
            float rr = bg[0] + ((fr + (ringR * ring - fr) * inRing) - bg[0]) * inside;
            float gg = bg[1] + ((fr + (ringG * ring - fr) * inRing) - bg[1]) * inside;
            float bb = bg[2] + ((fb + (ringB * ring - fb) * inRing) - bg[2]) * inside;
            uint8_t* p = px + ((size_t)y * size + x) * 4;
            p[0] = (uint8_t)(rr > 255 ? 255 : rr); p[1] = (uint8_t)(gg > 255 ? 255 : gg);
            p[2] = (uint8_t)(bb > 255 ? 255 : bb); p[3] = 255;
        }
    }
    if (!label || !label[0]) return;
    int n = (int)strlen(label);
    int scale = (int)(size * 0.62f / (n * 6 - 1));
    int scaleH = (int)(size * 0.3f / 7);
    if (scale > scaleH) scale = scaleH;
    if (scale < 1) scale = 1;
    int tw = (n * 6 - 1) * scale, th = 7 * scale;
    int ox = (size - tw) / 2, oy = (size - th) / 2;
    for (int i = 0; i < n; i++) {
        const uint8_t* g = glyph(label[i]);
        if (!g) continue;
        for (int gy = 0; gy < 7; gy++)
            for (int gx = 0; gx < 5; gx++)
                if (g[gy] & (0x10 >> gx))
                    for (int sy = 0; sy < scale; sy++)
                        for (int sx = 0; sx < scale; sx++)
                            put(px, size, ox + (i * 6 + gx) * scale + sx, oy + gy * scale + sy, 235, 238, 245);
    }
}

extern int port_gpu_overlay_upload(int slot, const void* rgba, int w, int h);
extern void port_gpu_overlay_draw(int slot, int x, int y);

static void upload_circle(int slot, float r, float fill, float ring, uint8_t rr, uint8_t rg, uint8_t rb,
                          const uint8_t bg[3], const char* label)
{
    int size = (int)(r * 2.0f + 0.5f);
    if (size < 8) size = 8;
    uint8_t* px = (uint8_t*)malloc((size_t)size * size * 4);
    if (!px) return;
    render_circle_sprite(px, size, fill, ring, rr, rg, rb, bg, label);
    port_gpu_overlay_upload(slot, px, size, size);
    free(px);
}

/* Positions in units of 1% of the screen height, anchored to the left and right edges, so the
 * controls sit in the letterbox bars of any wide screen. */
/* Lays the controls out in the safe area (x0,y0)-(x1,y1) of a w x h screen. */
static void make_layout(int w, int h, int x0, int y0, int x1, int y1)
{
    float u = (y1 - y0) / 100.0f;
    float L = (float)x0, R = (float)x1, T = (float)y0;
    s_ctlPos[C_PAUSE]  = (Circle){ R - 8 * u,  T + 9 * u,  6.5f * u };
    s_ctlPos[C_REPAIR] = (Circle){ R - 25 * u, T + 9 * u,  6.5f * u };
    s_ctlPos[C_BRAKE]  = (Circle){ R - 29 * u, T + 31 * u, 9 * u };
    s_ctlPos[C_SLIDE]  = (Circle){ R - 11 * u, T + 42 * u, 8 * u };
    s_ctlPos[C_BOOST]  = (Circle){ R - 28.5f * u, T + 55 * u, 9.5f * u };
    s_ctlPos[C_THRUST] = (Circle){ R - 17 * u, T + 80 * u, 14 * u };
    s_ctlPos[C_CAMERA] = (Circle){ L + 8 * u,  T + 9 * u,  6.5f * u };
    s_ctlPos[C_LOOK]   = (Circle){ L + 25 * u, T + 9 * u,  6.5f * u };
    s_stickBase        = (Circle){ L + 20 * u, T + 70 * u, 17 * u };
    s_stickKnobR = 7 * u;

    static const uint8_t black[3] = { 0, 0, 0 };
    /* the knob moves over the stick's base: its corners take the base's fill */
    const float baseFill = 0.10f;
    const uint8_t baseBg[3] = { (uint8_t)(255 * baseFill), (uint8_t)(255 * baseFill), (uint8_t)(255 * baseFill * 1.15f) };
    for (int c = 0; c < C_COUNT; c++) {
        upload_circle(SLOT_CTL(c, 0), s_ctlPos[c].r, 0.16f, 0.75f, 255, 255, 255, black, s_ctl[c].label);
        upload_circle(SLOT_CTL(c, 1), s_ctlPos[c].r, 0.38f, 1.0f, 255, 190, 70, black, s_ctl[c].label);
    }
    upload_circle(SLOT_STICK_BASE, s_stickBase.r, baseFill, 0.6f, 255, 255, 255, black, NULL);
    upload_circle(SLOT_STICK_KNOB, s_stickKnobR, 0.55f, 0.95f, 255, 255, 255, baseBg, NULL);
    s_layoutW = w; s_layoutH = h;
    s_layoutSafe[0] = x0; s_layoutSafe[1] = y0; s_layoutSafe[2] = x1; s_layoutSafe[3] = y1;
}

void Port_Input_DrawOverlay(int extW, int extH, int sx0, int sy0, int sx1, int sy1,
                            int fx0, int fy0, int fx1, int fy1)
{
    s_frame[0] = fx0; s_frame[1] = fy0; s_frame[2] = fx1; s_frame[3] = fy1;
    /* touches need the screen size even while the overlay is hidden (touch-as-mouse) */
    s_screenW = extW; s_screenH = extH;
    if (!overlay_enabled()) return;
    if (extW != s_layoutW || extH != s_layoutH || sx0 != s_layoutSafe[0] || sy0 != s_layoutSafe[1] ||
        sx1 != s_layoutSafe[2] || sy1 != s_layoutSafe[3])
        make_layout(extW, extH, sx0, sy0, sx1, sy1);
    for (int c = 0; c < C_COUNT; c++) {
        const Circle* p = &s_ctlPos[c];
        int size = (int)(p->r * 2.0f + 0.5f);
        port_gpu_overlay_draw(SLOT_CTL(c, s_ctlDown[c] ? 1 : 0), (int)(p->cx - size * 0.5f), (int)(p->cy - size * 0.5f));
    }
    int bs = (int)(s_stickBase.r * 2.0f + 0.5f), ks = (int)(s_stickKnobR * 2.0f + 0.5f);
    float travel = s_stickBase.r - s_stickKnobR;
    port_gpu_overlay_draw(SLOT_STICK_BASE, (int)(s_stickBase.cx - bs * 0.5f), (int)(s_stickBase.cy - bs * 0.5f));
    port_gpu_overlay_draw(SLOT_STICK_KNOB, (int)(s_stickBase.cx + s_touchX * travel - ks * 0.5f),
                         (int)(s_stickBase.cy - s_touchY * travel - ks * 0.5f));
}

static int finger_slot(SDL_FingerID id, int create)
{
    for (int i = 0; i < MAX_FINGERS; i++) if (s_fingers[i].kind != F_NONE && s_fingers[i].id == id) return i;
    if (!create) return -1;
    for (int i = 0; i < MAX_FINGERS; i++) if (s_fingers[i].kind == F_NONE) { s_fingers[i].id = id; return i; }
    return -1;
}

static void stick_from(float px, float py)
{
    float dx = (px - s_stickBase.cx) / (s_stickBase.r - s_stickKnobR);
    float dy = (s_stickBase.cy - py) / (s_stickBase.r - s_stickKnobR);
    float len = sqrtf(dx * dx + dy * dy);
    if (len > 1.0f) { dx /= len; dy /= len; }
    if (len < 0.12f) { dx = 0; dy = 0; }
    s_touchX = dx; s_touchY = dy;
}

static void set_mouse(int message, float px, float py)
{
    s_mouseEvent.message = message;
    s_mouseEvent.x = px;
    s_mouseEvent.y = py;
    s_hasMouseEvent = 1;
}

int Port_Input_HandleEvent(const SDL_Event* ev)
{
    switch (ev->type) {
    case SDL_EVENT_GAMEPAD_ADDED:
        open_pad(ev->gdevice.which);
        return 0;
    case SDL_EVENT_GAMEPAD_REMOVED:
        close_pad(ev->gdevice.which);
        return 0;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        for (size_t i = 0; i < sizeof(s_padMap) / sizeof(s_padMap[0]); i++)
            if (s_padMap[i].button == ev->gbutton.button && s_padMap[i].vk)
                queue_vk(ev->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN, s_padMap[i].vk);
        return 0;
    default:
        break;
    }

#ifdef __ANDROID__
    if (ev->type != SDL_EVENT_FINGER_DOWN && ev->type != SDL_EVENT_FINGER_UP &&
        ev->type != SDL_EVENT_FINGER_MOTION && ev->type != SDL_EVENT_FINGER_CANCELED)
        return 0;
    /* finger positions are 0..1 over the window, the same area as the swapchain */
    float px = ev->tfinger.x * (float)s_screenW, py = ev->tfinger.y * (float)s_screenH;
    if (!s_screenW) return 0; /* nothing presented yet */
    int on = overlay_enabled() && s_layoutW == s_screenW && s_layoutH == s_screenH;

    if (ev->type == SDL_EVENT_FINGER_DOWN) {
        int f = finger_slot(ev->tfinger.fingerID, 1);
        if (f < 0) return 0;
        if (on) {
            for (int c = 0; c < C_COUNT; c++) {
                float dx = px - s_ctlPos[c].cx, dy = py - s_ctlPos[c].cy, r = s_ctlPos[c].r * 1.15f;
                if (dx * dx + dy * dy <= r * r) {
                    s_fingers[f].kind = F_CONTROL; s_fingers[f].ctl = c;
                    if (!s_ctlDown[c]++ && s_ctl[c].vk) queue_vk(1, s_ctl[c].vk);
                    return 0;
                }
            }
            /* the stick: anywhere in the lower left, left of the frame or near the stick */
            float dx = px - s_stickBase.cx, dy = py - s_stickBase.cy, r = s_stickBase.r * 1.6f;
            if (dx * dx + dy * dy <= r * r || (px < s_frame[0] && py > s_layoutH * 0.3f)) {
                s_fingers[f].kind = F_STICK;
                stick_from(px, py);
                return 0;
            }
        }
        if (s_mouseDown) { s_fingers[f].kind = F_NONE; return 0; } /* one mouse finger */
        s_fingers[f].kind = F_MOUSE;
        s_mouseDown = 1;
        set_mouse(1, px, py);
        return 1;
    }

    int f = finger_slot(ev->tfinger.fingerID, 0);
    if (f < 0) return 0;
    if (ev->type == SDL_EVENT_FINGER_MOTION) {
        if (s_fingers[f].kind == F_STICK) stick_from(px, py);
        else if (s_fingers[f].kind == F_MOUSE) { set_mouse(0, px, py); return 1; }
        return 0;
    }
    /* up or canceled */
    int kind = s_fingers[f].kind;
    s_fingers[f].kind = F_NONE;
    if (kind == F_CONTROL) {
        int c = s_fingers[f].ctl;
        if (s_ctlDown[c] > 0 && !--s_ctlDown[c] && s_ctl[c].vk) queue_vk(0, s_ctl[c].vk);
    } else if (kind == F_STICK) {
        s_touchX = s_touchY = 0;
    } else if (kind == F_MOUSE) {
        s_mouseDown = 0;
        set_mouse(2, px, py);
        return 1;
    }
#endif
    return 0;
}

int Port_Input_NextMouse(Port_InputMouse* out)
{
    if (!s_hasMouseEvent) return 0;
    *out = s_mouseEvent;
    s_hasMouseEvent = 0;
    return 1;
}

int Port_Input_MouseButtonDown(void) { return s_mouseDown; }

void Port_Input_Init(void)
{
#ifdef __ANDROID__
    /* touches are handled here (controls, or the mouse in the frame) instead of SDL's mouse */
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
#endif
}

void Port_Input_Poll(void)
{
    if (!SDL_WasInit(SDL_INIT_GAMEPAD)) return;
    static int scanned;
    if (!scanned) {
        int n = 0;
        SDL_JoystickID* ids = SDL_GetGamepads(&n);
        for (int i = 0; ids && i < n; i++) open_pad(ids[i]);
        SDL_free(ids);
        scanned = 1;
    }
    memset(s_keys, 0, sizeof(s_keys));
    float x = 0, y = 0;
    for (int p = 0; p < MAX_PADS; p++) {
        SDL_Gamepad* g = s_pads[p];
        if (!g) continue;
        for (size_t i = 0; i < sizeof(s_padMap) / sizeof(s_padMap[0]); i++)
            if (SDL_GetGamepadButton(g, s_padMap[i].button)) s_keys[s_padMap[i].dik] = 1;
        if (SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 8000) s_keys[K_W] = 1;  /* thrust */
        if (SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 8000) s_keys[K_S] = 1;   /* brake */
        float rx = stick(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHTX));
        if (rx < -0.5f) s_keys[K_A] = 1;  /* roll left */
        if (rx > 0.5f) s_keys[K_D] = 1;   /* roll right */
        float lx = stick(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX));
        float ly = -stick(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY));
        if (fabsf(lx) > fabsf(x)) x = lx;
        if (fabsf(ly) > fabsf(y)) y = ly;
    }
    for (int c = 0; c < C_COUNT; c++) if (s_ctlDown[c]) s_keys[s_ctl[c].dik] = 1;
    if (fabsf(s_touchX) > fabsf(x)) x = s_touchX;
    if (fabsf(s_touchY) > fabsf(y)) y = s_touchY;
    s_axisX = x; s_axisY = y;
    update_direction_messages(x, y);
}

int Port_Input_KeyDown(int dik)
{
    if (dik < 0 || dik > 255) return 0;
    if (s_keys[dik]) return 1;
    switch (dik) {
    case K_LEFT: return s_axisX < -0.5f;
    case K_RIGHT: return s_axisX > 0.5f;
    case K_UP: return s_axisY > 0.5f;
    case K_DOWN: return s_axisY < -0.5f;
    default: return 0;
    }
}

float Port_Input_KeyAxis(int dik)
{
    float v = 0;
    switch (dik) {
    case K_LEFT: v = -s_axisX; break;
    case K_RIGHT: v = s_axisX; break;
    case K_UP: v = s_axisY; break;
    case K_DOWN: v = -s_axisY; break;
    default: break;
    }
    if (v < 0) v = 0;
    if (s_keys[dik & 0xff] && v < 1) v = 1;
    return v;
}
