/* The wasm32 game's imports from SDL, port_gpu.c and port_input.c (src/Port/wasm/imports.txt):
 * guest pointers become native ones, SDL objects become small handles. */
#include "host.h"

#include <SDL3/SDL.h>
#include <string.h>

#include "Port/port_input.h"

/* port_gpu.c */
int port_gpu_init(SDL_Window* window);
void port_gpu_present_565(const void* pixels, int w, int h, int pitch);
uint32_t port_gpu_create_texture_rgba(const void* pixels, int w, int h, int pitchBytes);
void port_gpu_destroy_texture(uint32_t id);
int port_gpu_begin_frame(int w, int h, uint32_t clearRGBA);
int port_gpu_draw_indexed_tl(const void* verts, int vcount, const uint16_t* indices, int icount, uint32_t texId, int alphaBlend);
int port_gpu_end_frame_present(void);
void port_gpu_cancel_frame(void);
void port_gpu_set_blend(int enable);
void port_gpu_set_depth(int test, int write);
void port_gpu_window_changed(int surface_lost);
int port_gpu_window_to_frame(float wx, float wy, int frameW, int frameH, float* fx, float* fy);

/* ---- handles: the guest holds 32-bit values where SDL gives native pointers ---- */
#define MAX_HANDLES 64
static void* s_handles[MAX_HANDLES];

static u32 handle_of(void* p)
{
    int free_slot = -1;
    if (!p) return 0;
    for (int i = 0; i < MAX_HANDLES; i++) {
        if (s_handles[i] == p) return (u32)i + 1;
        if (!s_handles[i] && free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) {
        SDL_Log("swe1r: out of guest handles");
        return 0;
    }
    s_handles[free_slot] = p;
    return (u32)free_slot + 1;
}

static void* handle_get(u32 h) { return h && h <= MAX_HANDLES ? s_handles[h - 1] : NULL; }
static void handle_drop(u32 h)
{
    if (h && h <= MAX_HANDLES) s_handles[h - 1] = NULL;
}

/* A string in guest memory, made once and rewritten on each call. */
static u32 guest_string(const char* s)
{
    static u32 buf = 0;
    enum { SIZE = 512 };
    if (!buf) buf = w2c_swe1r_malloc(swrhost_instance, SIZE);
    if (!buf) return 0;
    SDL_strlcpy((char*)swrhost_ptr(buf), s ? s : "", SIZE);
    return buf;
}

/* ---- SDL: init, window, events ---- */
u32 w2c_env_SDL_Init(struct w2c_env* e, u32 flags) { (void)e; return SDL_Init(flags); }
u32 w2c_env_SDL_InitSubSystem(struct w2c_env* e, u32 flags) { (void)e; return SDL_InitSubSystem(flags); }
u32 w2c_env_SDL_WasInit(struct w2c_env* e, u32 flags) { (void)e; return SDL_WasInit(flags); }
u32 w2c_env_SDL_GetError(struct w2c_env* e) { (void)e; return guest_string(SDL_GetError()); }
void w2c_env_SDL_Delay(struct w2c_env* e, u32 ms) { (void)e; SDL_Delay(ms); }
u64 w2c_env_SDL_GetTicks(struct w2c_env* e) { (void)e; return SDL_GetTicks(); }
void w2c_env_SDL_PumpEvents(struct w2c_env* e) { (void)e; SDL_PumpEvents(); }

u32 w2c_env_SDL_CreateWindow(struct w2c_env* e, u32 title, u32 w, u32 h, u64 flags)
{
    (void)e;
#ifdef __ANDROID__
    /* Immersive, as port_w32.c asks for on Android: the guest is built for wasm32, where
     * __ANDROID__ is not defined, so it is added here. Without it the status and navigation
     * bars stay, and from Android 15 the game is drawn under them. */
    flags |= SDL_WINDOW_FULLSCREEN;
#endif
    return handle_of(SDL_CreateWindow((const char*)swrhost_ptr(title), (int)w, (int)h, (SDL_WindowFlags)flags));
}
u32 w2c_env_SDL_ShowWindow(struct w2c_env* e, u32 win) { (void)e; return SDL_ShowWindow((SDL_Window*)handle_get(win)); }
u32 w2c_env_SDL_SetWindowSize(struct w2c_env* e, u32 win, u32 w, u32 h)
{
    (void)e;
    return SDL_SetWindowSize((SDL_Window*)handle_get(win), (int)w, (int)h);
}
f32 w2c_env_SDL_GetWindowPixelDensity(struct w2c_env* e, u32 win)
{
    (void)e;
    return SDL_GetWindowPixelDensity((SDL_Window*)handle_get(win));
}
u32 w2c_env_SDL_ShowCursor(struct w2c_env* e) { (void)e; return SDL_ShowCursor(); }
u32 w2c_env_SDL_HideCursor(struct w2c_env* e) { (void)e; return SDL_HideCursor(); }

u32 w2c_env_SDL_GetRelativeMouseState(struct w2c_env* e, u32 x, u32 y)
{
    (void)e;
    return SDL_GetRelativeMouseState((float*)swrhost_ptr(x), (float*)swrhost_ptr(y));
}

u32 w2c_env_swrhost_keyboard_state(struct w2c_env* e, u32 state, u32 count)
{
    int n = 0;
    const bool* keys = SDL_GetKeyboardState(&n);
    (void)e;
    if ((int)count < n) n = (int)count;
    memcpy(swrhost_ptr(state), keys, (size_t)n);
    return (u32)n;
}

/* Events whose union member holds a pointer differ between wasm32 and here; the game's event
 * loop has no use for them. All others have the same layout on both sides. */
static int event_has_pointer(Uint32 type)
{
    return type == SDL_EVENT_TEXT_EDITING || type == SDL_EVENT_TEXT_EDITING_CANDIDATES ||
           type == SDL_EVENT_TEXT_INPUT || type == SDL_EVENT_CLIPBOARD_UPDATE ||
           (type >= SDL_EVENT_DROP_FILE && type <= SDL_EVENT_DROP_POSITION) || type >= SDL_EVENT_USER;
}

u32 w2c_env_SDL_PollEvent(struct w2c_env* e, u32 out)
{
    SDL_Event ev;
    (void)e;
    while (SDL_PollEvent(&ev)) {
        /* Gamepads and touch controls are native (port_input.c): they see every event first. */
        Port_Input_HandleEvent(&ev);
        if (event_has_pointer(ev.type)) continue;
        if (out) memcpy(swrhost_ptr(out), &ev, sizeof(ev));
        return 1;
    }
    return 0;
}

/* ---- SDL audio ---- */
u32 w2c_env_SDL_OpenAudioDevice(struct w2c_env* e, u32 dev, u32 spec)
{
    (void)e;
    return SDL_OpenAudioDevice((SDL_AudioDeviceID)dev, (const SDL_AudioSpec*)swrhost_ptr(spec));
}
void w2c_env_SDL_CloseAudioDevice(struct w2c_env* e, u32 dev) { (void)e; SDL_CloseAudioDevice(dev); }
u32 w2c_env_SDL_ResumeAudioDevice(struct w2c_env* e, u32 dev) { (void)e; return SDL_ResumeAudioDevice(dev); }

u32 w2c_env_SDL_CreateAudioStream(struct w2c_env* e, u32 src, u32 dst)
{
    (void)e;
    return handle_of(SDL_CreateAudioStream((const SDL_AudioSpec*)swrhost_ptr(src), (const SDL_AudioSpec*)swrhost_ptr(dst)));
}
void w2c_env_SDL_DestroyAudioStream(struct w2c_env* e, u32 stream)
{
    (void)e;
    SDL_DestroyAudioStream((SDL_AudioStream*)handle_get(stream));
    handle_drop(stream);
}
u32 w2c_env_SDL_BindAudioStream(struct w2c_env* e, u32 dev, u32 stream)
{
    (void)e;
    return SDL_BindAudioStream(dev, (SDL_AudioStream*)handle_get(stream));
}
u32 w2c_env_SDL_GetAudioStreamQueued(struct w2c_env* e, u32 stream)
{
    (void)e;
    return (u32)SDL_GetAudioStreamQueued((SDL_AudioStream*)handle_get(stream));
}
u32 w2c_env_SDL_PutAudioStreamData(struct w2c_env* e, u32 stream, u32 buf, u32 len)
{
    (void)e;
    return SDL_PutAudioStreamData((SDL_AudioStream*)handle_get(stream), swrhost_ptr(buf), (int)len);
}

/* ---- port_gpu.c ---- */
u32 w2c_env_port_gpu_init(struct w2c_env* e, u32 win) { (void)e; return (u32)port_gpu_init((SDL_Window*)handle_get(win)); }
void w2c_env_port_gpu_present_565(struct w2c_env* e, u32 px, u32 w, u32 h, u32 pitch)
{
    (void)e;
    port_gpu_present_565(swrhost_ptr(px), (int)w, (int)h, (int)pitch);
}
u32 w2c_env_port_gpu_create_texture_rgba(struct w2c_env* e, u32 px, u32 w, u32 h, u32 pitch)
{
    (void)e;
    return port_gpu_create_texture_rgba(swrhost_ptr(px), (int)w, (int)h, (int)pitch);
}
void w2c_env_port_gpu_destroy_texture(struct w2c_env* e, u32 id) { (void)e; port_gpu_destroy_texture(id); }
u32 w2c_env_port_gpu_begin_frame(struct w2c_env* e, u32 w, u32 h, u32 clear)
{
    (void)e;
    return (u32)port_gpu_begin_frame((int)w, (int)h, clear);
}
u32 w2c_env_port_gpu_draw_indexed_tl(struct w2c_env* e, u32 verts, u32 vcount, u32 indices, u32 icount, u32 tex, u32 blend)
{
    (void)e;
    return (u32)port_gpu_draw_indexed_tl(swrhost_ptr(verts), (int)vcount, (const uint16_t*)swrhost_ptr(indices),
                                        (int)icount, tex, (int)blend);
}
u32 w2c_env_port_gpu_end_frame_present(struct w2c_env* e) { (void)e; return (u32)port_gpu_end_frame_present(); }
void w2c_env_port_gpu_cancel_frame(struct w2c_env* e) { (void)e; port_gpu_cancel_frame(); }
void w2c_env_port_gpu_set_blend(struct w2c_env* e, u32 enable) { (void)e; port_gpu_set_blend((int)enable); }
void w2c_env_port_gpu_set_depth(struct w2c_env* e, u32 test, u32 write) { (void)e; port_gpu_set_depth((int)test, (int)write); }
void w2c_env_port_gpu_window_changed(struct w2c_env* e, u32 lost) { (void)e; port_gpu_window_changed((int)lost); }
u32 w2c_env_port_gpu_window_to_frame(struct w2c_env* e, f32 wx, f32 wy, u32 fw, u32 fh, u32 fx, u32 fy)
{
    (void)e;
    return (u32)port_gpu_window_to_frame(wx, wy, (int)fw, (int)fh, (float*)swrhost_ptr(fx), (float*)swrhost_ptr(fy));
}

/* port_gpu.c reads the game's texture address modes (port_ddraw.c, in the guest). */
uint32_t port_ddraw_tss_address_u(void) { return w2c_swe1r_port_ddraw_tss_address_u(swrhost_instance); }
uint32_t port_ddraw_tss_address_v(void) { return w2c_swe1r_port_ddraw_tss_address_v(swrhost_instance); }

/* ---- port_input.c ---- */
void w2c_env_Port_Input_Init(struct w2c_env* e) { (void)e; Port_Input_Init(); }
void w2c_env_Port_Input_Poll(struct w2c_env* e) { (void)e; Port_Input_Poll(); }
u32 w2c_env_Port_Input_KeyDown(struct w2c_env* e, u32 dik) { (void)e; return (u32)Port_Input_KeyDown((int)dik); }
f32 w2c_env_Port_Input_KeyAxis(struct w2c_env* e, u32 dik) { (void)e; return Port_Input_KeyAxis((int)dik); }
u32 w2c_env_Port_Input_MouseButtonDown(struct w2c_env* e) { (void)e; return (u32)Port_Input_MouseButtonDown(); }
u32 w2c_env_Port_Input_NextKeyMessage(struct w2c_env* e, u32 down, u32 vk)
{
    (void)e;
    return (u32)Port_Input_NextKeyMessage((int*)swrhost_ptr(down), (unsigned*)swrhost_ptr(vk));
}
u32 w2c_env_Port_Input_NextMouse(struct w2c_env* e, u32 out)
{
    (void)e;
    return (u32)Port_Input_NextMouse((Port_InputMouse*)swrhost_ptr(out));
}
