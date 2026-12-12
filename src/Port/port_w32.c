#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "types.h"
#include "globals.h"
#include "port_internal.h"
#include "port_input.h"

static SDL_Window* s_window = NULL;
static int s_win_w = 640;
static int s_win_h = 480;
static int s_quit = 0;
static int s_quit_code = 0;
static MSG s_pending_msg;
static int s_has_pending = 0;
static int s_mouse_x = 0;
static int s_mouse_y = 0;
static WNDPROC s_wndproc = NULL;
static HWND s_hwnd = (HWND)(uintptr_t)0x10001;
static HINSTANCE s_hinst = (HINSTANCE)(uintptr_t)0x400000;

SDL_Window* Port_GetSDLWindow(void) { return s_window; }
void Port_SetSDLWindow(SDL_Window* w) { s_window = w; }
int Port_GetWindowWidth(void) { return s_win_w; }
int Port_GetWindowHeight(void) { return s_win_h; }
void Port_SetWindowSize(int w, int h) { s_win_w = w; s_win_h = h; if (s_window) SDL_SetWindowSize(s_window, w, h); }

extern void port_gpu_window_changed(int surface_lost);
extern int port_gpu_window_to_frame(float wx, float wy, int frameW, int frameH, float* fx, float* fy);

/* A mouse position in the window (SDL's window coordinates) to the game's frame: the picture is
 * letterboxed into the window (port_gpu.c), the game sees its display mode's coordinates. */
static void window_to_game(float x, float y, int* gx, int* gy)
{
    float density = s_window ? SDL_GetWindowPixelDensity(s_window) : 1.0f;
    float fx, fy;
    if (density <= 0.0f) density = 1.0f;
    port_gpu_window_to_frame(x * density, y * density, s_win_w, s_win_h, &fx, &fy);
    *gx = (int)fx;
    *gy = (int)fy;
}

static void push_msg(UINT msg, WPARAM wp, LPARAM lp)
{
    s_pending_msg.hwnd = s_hwnd;
    s_pending_msg.message = msg;
    s_pending_msg.wParam = wp;
    s_pending_msg.lParam = lp;
    s_pending_msg.time = timeGetTime();
    s_pending_msg.pt.x = 0;
    s_pending_msg.pt.y = 0;
    s_has_pending = 1;
}

/* Gamepad/touch menu keys and touch-as-mouse (port_input.c) as window messages. */
static int push_input_message(void)
{
    int down;
    unsigned vk;
    Port_InputMouse m;
    if (Port_Input_NextKeyMessage(&down, &vk)) {
        push_msg(down ? WM_KEYDOWN : WM_KEYUP, vk, 0);
        return 1;
    }
    if (Port_Input_NextMouse(&m)) {
        float fx, fy;
        port_gpu_window_to_frame(m.x, m.y, s_win_w, s_win_h, &fx, &fy);
        int x = (int)fx, y = (int)fy;
        UINT msg = m.message == 1 ? WM_LBUTTONDOWN : m.message == 2 ? WM_LBUTTONUP : WM_MOUSEMOVE;
        s_mouse_x = x; s_mouse_y = y;
        s_pending_msg.hwnd = s_hwnd;
        s_pending_msg.message = msg;
        s_pending_msg.wParam = 0;
        s_pending_msg.lParam = (LPARAM)(((y & 0xFFFF) << 16) | (x & 0xFFFF));
        s_pending_msg.time = timeGetTime();
        s_pending_msg.pt.x = x; s_pending_msg.pt.y = y;
        s_has_pending = 1;
        return 1;
    }
    return 0;
}

void port_a3d_pump(void); /* port_a3d.c: mixes here in the single-threaded wasm build */

void Port_PumpSDLEvents(void)
{
    SDL_Event ev;
    port_a3d_pump();
    if (push_input_message()) return;
    while (SDL_PollEvent(&ev)) {
        Port_Input_HandleEvent(&ev);
        if (push_input_message()) return;
        switch (ev.type) {
        case SDL_EVENT_QUIT:
            fprintf(stderr, "[port] SDL_EVENT_QUIT (ignored during bringup)\n");
            /* ignore spurious quit during port bringup */
            return;
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            fprintf(stderr, "[port] SDL_EVENT_WINDOW_CLOSE_REQUESTED (ignored)\n");
            /* ignore spurious close during port bringup */
            return;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            push_msg(WM_ACTIVATEAPP, 1, 0);
            return;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            push_msg(WM_ACTIVATEAPP, 0, 0);
            return;
        case SDL_EVENT_WINDOW_RESIZED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            /* The window is only where the picture goes (letterboxed); the game keeps its display
             * mode's size (s_win_w/s_win_h, set through SetDisplayMode/SetWindowPos). */
            port_gpu_window_changed(0);
            break;
        case SDL_EVENT_DID_ENTER_FOREGROUND:
            /* Android gives the activity a new native window: the GPU swapchain must follow. */
            port_gpu_window_changed(1);
            break;
        case SDL_EVENT_MOUSE_MOTION: {
            int x, y;
            window_to_game(ev.motion.x, ev.motion.y, &x, &y);
            s_mouse_x = x; s_mouse_y = y;
            s_pending_msg.hwnd = s_hwnd;
            s_pending_msg.message = WM_MOUSEMOVE;
            s_pending_msg.wParam = 0;
            s_pending_msg.lParam = (LPARAM)(((y & 0xFFFF) << 16) | (x & 0xFFFF));
            s_pending_msg.pt.x = x; s_pending_msg.pt.y = y;
            s_has_pending = 1;
            return;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            int x, y;
            window_to_game(ev.button.x, ev.button.y, &x, &y);
            s_mouse_x = x; s_mouse_y = y;
            UINT msg = WM_LBUTTONDOWN;
            WPARAM wp = 0;
            if (ev.button.button == SDL_BUTTON_LEFT) msg = (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) ? WM_LBUTTONDOWN : WM_LBUTTONUP;
            else if (ev.button.button == SDL_BUTTON_RIGHT) msg = (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) ? WM_RBUTTONDOWN : WM_RBUTTONUP;
            else if (ev.button.button == SDL_BUTTON_MIDDLE) msg = (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) ? WM_MBUTTONDOWN : WM_MBUTTONUP;
            else break;
            s_pending_msg.hwnd = s_hwnd;
            s_pending_msg.message = msg;
            s_pending_msg.wParam = wp;
            s_pending_msg.lParam = (LPARAM)(((y & 0xFFFF) << 16) | (x & 0xFFFF));
            s_pending_msg.pt.x = x; s_pending_msg.pt.y = y;
            s_has_pending = 1;
            return;
        }
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            if (ev.type == SDL_EVENT_KEY_DOWN && ev.key.repeat) break;
            /* deliver minimal key messages; actual game input goes via stdControl SDL polling */
            UINT vk = 0;
            SDL_Keycode sym = ev.key.key;
            if (sym >= SDLK_A && sym <= SDLK_Z) vk = (UINT)('A' + (sym - SDLK_A));
            else if (sym >= SDLK_0 && sym <= SDLK_9) vk = (UINT)('0' + (sym - SDLK_0));
            else if (sym == SDLK_ESCAPE || sym == SDLK_AC_BACK) vk = VK_ESCAPE;
            else if (sym == SDLK_RETURN) vk = VK_RETURN;
            else if (sym == SDLK_SPACE) vk = VK_SPACE;
            else if (sym == SDLK_LEFT) vk = VK_LEFT;
            else if (sym == SDLK_RIGHT) vk = VK_RIGHT;
            else if (sym == SDLK_UP) vk = VK_UP;
            else if (sym == SDLK_DOWN) vk = VK_DOWN;
            else if (sym == SDLK_F1) vk = VK_F1;
            else if (sym == SDLK_F2) vk = VK_F2;
            else if (sym == SDLK_F3) vk = VK_F3;
            else if (sym == SDLK_F4) vk = VK_F4;
            if (vk) {
                push_msg(ev.type == SDL_EVENT_KEY_DOWN ? WM_KEYDOWN : WM_KEYUP, vk, 0);
                return;
            }
            break;
        }
        default:
            break;
        }
    }
}

/* ---- window / message API ---- */
ATOM RegisterClassExA(const WNDCLASSEXA *lpWndClass)
{
    if (lpWndClass) s_wndproc = lpWndClass->lpfnWndProc;
    return 1;
}
ATOM RegisterClassA(const WNDCLASSA *lpWndClass)
{
    if (lpWndClass) s_wndproc = lpWndClass->lpfnWndProc;
    return 1;
}

HWND CreateWindowExA(DWORD dwExStyle, LPCSTR lpClassName, LPCSTR lpWindowName, DWORD dwStyle,
                     int X, int Y, int nWidth, int nHeight, HWND hWndParent, HMENU hMenu,
                     HINSTANCE hInstance, LPVOID lpParam)
{
    (void)dwExStyle; (void)lpClassName; (void)dwStyle; (void)X; (void)Y;
    (void)hWndParent; (void)hMenu; (void)hInstance; (void)lpParam;
    if (nWidth > 0) s_win_w = nWidth;
    if (nHeight > 0) s_win_h = nHeight;
    if (!SDL_WasInit(SDL_INIT_VIDEO)) {
        Port_Input_Init();
        if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK)) {
            fprintf(stderr, "[port] SDL_Init failed: %s\n", SDL_GetError());
        }
    }
    if (!s_window) {
        Uint32 flags = SDL_WINDOW_RESIZABLE;
#ifdef __ANDROID__
        flags |= SDL_WINDOW_FULLSCREEN; /* immersive: no status or navigation bar */
#endif
        /* Try Vulkan window first; fall back to normal window for dummy/offscreen. */
        s_window = SDL_CreateWindow(lpWindowName ? lpWindowName : "SWE1R", s_win_w, s_win_h, flags | SDL_WINDOW_VULKAN);
        if (!s_window) {
            s_window = SDL_CreateWindow(lpWindowName ? lpWindowName : "SWE1R", s_win_w, s_win_h, flags);
        }
        if (!s_window) {
            fprintf(stderr, "[port] SDL_CreateWindow failed: %s\n", SDL_GetError());
        }
    }
    return s_hwnd;
}

HWND FindWindowA(LPCSTR lpClassName, LPCSTR lpWindowName)
{
    (void)lpClassName; (void)lpWindowName; return NULL;
}

BOOL ShowWindow(HWND hWnd, int nCmdShow) { (void)hWnd; (void)nCmdShow; if (s_window) SDL_ShowWindow(s_window); return 1; }
BOOL UpdateWindow(HWND hWnd) { (void)hWnd; return 1; }
BOOL DestroyWindow(HWND hWnd) { (void)hWnd; return 1; }
BOOL IsWindow(HWND hWnd) { (void)hWnd; return s_window != NULL; }
BOOL MoveWindow(HWND hWnd, int X, int Y, int nWidth, int nHeight, BOOL bRepaint)
{
    (void)hWnd; (void)X; (void)Y; (void)bRepaint;
    Port_SetWindowSize(nWidth, nHeight);
    return 1;
}
BOOL SetWindowPos(HWND hWnd, HWND hWndInsertAfter, int X, int Y, int cx, int cy, UINT uFlags)
{
    (void)hWnd; (void)hWndInsertAfter; (void)X; (void)Y; (void)uFlags;
    if (!(uFlags & SWP_NOSIZE) && cx > 0 && cy > 0) Port_SetWindowSize(cx, cy);
    return 1;
}
BOOL GetWindowRect(HWND hWnd, LPRECT lpRect)
{
    (void)hWnd;
    if (!lpRect) return 0;
    lpRect->left = 0; lpRect->top = 0; lpRect->right = s_win_w; lpRect->bottom = s_win_h;
    return 1;
}
BOOL GetClientRect(HWND hWnd, LPRECT lpRect)
{
    (void)hWnd;
    if (!lpRect) return 0;
    lpRect->left = 0; lpRect->top = 0; lpRect->right = s_win_w; lpRect->bottom = s_win_h;
    return 1;
}
BOOL ClientToScreen(HWND hWnd, LPPOINT lpPoint) { (void)hWnd; (void)lpPoint; return 1; }
BOOL ScreenToClient(HWND hWnd, LPPOINT lpPoint) { (void)hWnd; (void)lpPoint; return 1; }
HWND GetDesktopWindow(void) { return (HWND)(uintptr_t)0x10000; }
HWND GetForegroundWindow(void) { return s_hwnd; }
DWORD GetWindowThreadProcessId(HWND hWnd, LPDWORD lpdwProcessId) { (void)hWnd; if (lpdwProcessId) *lpdwProcessId = 1; return 1; }
LONG GetWindowLongA(HWND hWnd, int nIndex) { (void)hWnd; (void)nIndex; return 0; }
LONG SetWindowLongA(HWND hWnd, int nIndex, LONG dwNewLong) { (void)hWnd; (void)nIndex; return dwNewLong; }
UINT GetWindowTextA(HWND hWnd, LPSTR lpString, int nMaxCount) { (void)hWnd; if (lpString && nMaxCount>0) lpString[0]=0; return 0; }
BOOL IsIconic(HWND hWnd) { (void)hWnd; return 0; }
BOOL GetMenuItemInfoA(HMENU hmenu, UINT item, BOOL fByPosition, void* lpmii) { (void)hmenu; (void)item; (void)fByPosition; (void)lpmii; return 0; }
BOOL SetMenuItemInfoA(HMENU hmenu, UINT item, BOOL fByPositon, const void* lpmii) { (void)hmenu; (void)item; (void)fByPositon; (void)lpmii; return 0; }

BOOL PostQuitMessage(int nExitCode) { fprintf(stderr,"[port] PostQuitMessage(%d)\n", nExitCode); s_quit = 1; s_quit_code = nExitCode; push_msg(WM_QUIT, (WPARAM)nExitCode, 0); return 1; }

LRESULT DefWindowProcA(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam)
{
    (void)hWnd; (void)wParam; (void)lParam;
    switch (Msg) {
    case WM_CLOSE:
        fprintf(stderr, "[port] DefWindowProcA WM_CLOSE\n");
        PostQuitMessage(0);
        return 0;
    case WM_DESTROY:
        fprintf(stderr, "[port] DefWindowProcA WM_DESTROY\n");
        PostQuitMessage(0);
        return 0;
    default:
        return 0;
    }
}

BOOL PeekMessageA(LPMSG lpMsg, HWND hWnd, UINT wMsgFilterMin, UINT wMsgFilterMax, UINT wRemoveMsg)
{
    (void)hWnd; (void)wMsgFilterMin; (void)wMsgFilterMax;
    if (!s_has_pending) Port_PumpSDLEvents();
    if (!s_has_pending) return 0;
    if (lpMsg) *lpMsg = s_pending_msg;
    if (wRemoveMsg == PM_REMOVE) s_has_pending = 0;
    return 1;
}

BOOL GetMessageA(LPMSG lpMsg, HWND hWnd, UINT wMsgFilterMin, UINT wMsgFilterMax)
{
    (void)hWnd; (void)wMsgFilterMin; (void)wMsgFilterMax;
    for (;;) {
        if (!s_has_pending) Port_PumpSDLEvents();
        if (s_has_pending) {
            if (lpMsg) *lpMsg = s_pending_msg;
            s_has_pending = 0;
            if (s_pending_msg.message == WM_QUIT) return 0;
            return 1;
        }
        SDL_Delay(1);
        if (s_quit) {
            if (lpMsg) { memset(lpMsg, 0, sizeof(*lpMsg)); lpMsg->message = WM_QUIT; lpMsg->wParam = (WPARAM)s_quit_code; }
            return 0;
        }
    }
}

BOOL TranslateMessage(const MSG *lpMsg) { (void)lpMsg; return 0; }

LRESULT DispatchMessageA(const MSG *lpMsg)
{
    if (!lpMsg) return 0;
    if (lpMsg->message == WM_DESTROY || lpMsg->message == WM_CLOSE || lpMsg->message == WM_QUIT)
        fprintf(stderr, "[port] DispatchMessageA msg=%u (0x%x)\n", lpMsg->message, lpMsg->message);
    if (s_wndproc) return s_wndproc(lpMsg->hwnd, lpMsg->message, lpMsg->wParam, lpMsg->lParam);
    return DefWindowProcA(lpMsg->hwnd, lpMsg->message, lpMsg->wParam, lpMsg->lParam);
}

LRESULT SendMessageA(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam)
{
    if (s_wndproc) return s_wndproc(hWnd ? hWnd : s_hwnd, Msg, wParam, lParam);
    return 0;
}

BOOL PostMessageA(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam)
{
    (void)hWnd;
    fprintf(stderr, "[port] PostMessageA msg=%u (0x%x)\n", Msg, Msg);
    push_msg(Msg, wParam, lParam);
    return 1;
}

/* ---- dialog / control stubs (used by display settings dialog) ---- */
INT_PTR DialogBoxParamA(HINSTANCE hInstance, LPCSTR lpTemplateName, HWND hWndParent, DLGPROC lpDialogFunc, LPARAM dwInitParam)
{
    (void)hInstance; (void)lpTemplateName; (void)hWndParent; (void)lpDialogFunc; (void)dwInitParam;
    /* Skip display settings dialog on port; game will use defaults/config. */
    return 0;
}
BOOL EndDialog(HWND hDlg, INT_PTR nResult) { (void)hDlg; (void)nResult; return 1; }
HWND GetDlgItem(HWND hDlg, int nIDDlgItem) { (void)hDlg; return (HWND)(uintptr_t)(0x20000 + nIDDlgItem); }
BOOL CheckDlgButton(HWND hDlg, int nIDButton, UINT uCheck) { (void)hDlg; (void)nIDButton; (void)uCheck; return 1; }
UINT IsDlgButtonChecked(HWND hDlg, int nIDButton) { (void)hDlg; (void)nIDButton; return 0; }
BOOL SetDlgItemTextA(HWND hDlg, int nIDDlgItem, LPCSTR lpString) { (void)hDlg; (void)nIDDlgItem; (void)lpString; return 1; }
void InitCommonControls(void) {}

/* ---- GDI / cursor stubs ---- */
HICON LoadIconA(HINSTANCE hInstance, LPCSTR lpIconName) { (void)hInstance; (void)lpIconName; return (HICON)(uintptr_t)1; }
HCURSOR LoadCursorA(HINSTANCE hInstance, LPCSTR lpCursorName) { (void)hInstance; (void)lpCursorName; return (HCURSOR)(uintptr_t)1; }
HGDIOBJ GetStockObject(int i) { (void)i; return (HGDIOBJ)(uintptr_t)1; }
BOOL SetCursorPos(int X, int Y) { (void)X; (void)Y; return 1; }
BOOL GetCursorPos(LPPOINT lpPoint) { if (lpPoint) { lpPoint->x = s_mouse_x; lpPoint->y = s_mouse_y; } return 1; }
int ShowCursor(BOOL bShow) { if (bShow) SDL_ShowCursor(); else SDL_HideCursor(); return bShow ? 1 : -1; }
HCURSOR SetCursor(HCURSOR hCursor) { (void)hCursor; return (HCURSOR)(uintptr_t)1; }
HFONT CreateFontA(int cHeight, int cWidth, int cEscapement, int cOrientation, int cWeight, DWORD bItalic, DWORD bUnderline, DWORD bStrikeOut, DWORD iCharSet, DWORD iOutPrecision, DWORD iClipPrecision, DWORD iQuality, DWORD iPitchAndFamily, LPCSTR pszFaceName)
{ (void)cHeight; (void)cWidth; (void)cEscapement; (void)cOrientation; (void)cWeight; (void)bItalic; (void)bUnderline; (void)bStrikeOut; (void)iCharSet; (void)iOutPrecision; (void)iClipPrecision; (void)iQuality; (void)iPitchAndFamily; (void)pszFaceName; return (HFONT)(uintptr_t)1; }
BOOL DeleteObject(HGDIOBJ ho) { (void)ho; return 1; }
HDC GetDC(HWND hWnd) { (void)hWnd; return (HDC)(uintptr_t)1; }
int ReleaseDC(HWND hWnd, HDC hDC) { (void)hWnd; (void)hDC; return 1; }
int SetBkMode(HDC hdc, int mode) { (void)hdc; (void)mode; return 0; }
HGDIOBJ SelectObject(HDC hdc, HGDIOBJ h) { (void)hdc; (void)h; return (HGDIOBJ)(uintptr_t)1; }
COLORREF SetTextColor(HDC hdc, COLORREF color) { (void)hdc; (void)color; return 0; }
BOOL TextOutA(HDC hdc, int x, int y, LPCSTR lpString, int c)
{ (void)hdc; (void)x; (void)y; (void)lpString; (void)c; return 1; }

int GetSystemMetrics(int nIndex)
{
    switch (nIndex) {
    case SM_CXSCREEN: return s_win_w;
    case SM_CYSCREEN: return s_win_h;
    case SM_CXFRAME:
    case SM_CYFRAME:
    case SM_CYCAPTION:
    case SM_CXPADDEDBORDER:
        return 0;
    default: return 0;
    }
}

int GetDeviceCaps(HDC hdc, int index) { (void)hdc; (void)index; return 0; }
int GetObjectA(HANDLE h, int c, LPVOID pv) { (void)h; (void)c; (void)pv; return 0; }

/* ---- version / misc ---- */
DWORD GetFileVersionInfoSizeA(LPCSTR lptstrFilename, LPDWORD lpdwHandle)
{ (void)lptstrFilename; if (lpdwHandle) *lpdwHandle = 0; return 0; }
BOOL GetFileVersionInfoA(LPCSTR lptstrFilename, DWORD dwHandle, DWORD dwLen, LPVOID lpData)
{ (void)lptstrFilename; (void)dwHandle; (void)dwLen; (void)lpData; return 0; }
BOOL VerQueryValueA(LPCVOID pBlock, LPCSTR lpSubBlock, LPVOID *lplpBuffer, PUINT puLen)
{ (void)pBlock; (void)lpSubBlock; if (lplpBuffer) *lplpBuffer = NULL; if (puLen) *puLen = 0; return 0; }

int wsprintfA(LPSTR lpOut, LPCSTR lpFmt, ...)
{
    va_list ap;
    va_start(ap, lpFmt);
    int r = vsprintf(lpOut, lpFmt, ap);
    va_end(ap);
    return r;
}

UINT MapVirtualKeyA(UINT uCode, UINT uMapType) { (void)uCode; (void)uMapType; return 0; }
int GetKeyNameTextA(LONG lParam, LPSTR lpString, int cchSize)
{
    if (!lpString || cchSize <= 0) return 0;
    lpString[0] = 0;
    unsigned scan = ((unsigned)lParam >> 16) & 0xFF;
    int ext = ((unsigned)lParam >> 24) & 1;
    const char* name = NULL;
    char tmp[32];
    switch (scan) {
    case 0x01: name="ESCAPE"; break;
    case 0x02: name="1"; break; case 0x03: name="2"; break; case 0x04: name="3"; break; case 0x05: name="4"; break;
    case 0x06: name="5"; break; case 0x07: name="6"; break; case 0x08: name="7"; break; case 0x09: name="8"; break;
    case 0x0A: name="9"; break; case 0x0B: name="0"; break; case 0x0C: name="-"; break; case 0x0D: name="="; break;
    case 0x0E: name="BACKSPACE"; break; case 0x0F: name="TAB"; break;
    case 0x10: name="Q"; break; case 0x11: name="W"; break; case 0x12: name="E"; break; case 0x13: name="R"; break;
    case 0x14: name="T"; break; case 0x15: name="Y"; break; case 0x16: name="U"; break; case 0x17: name="I"; break;
    case 0x18: name="O"; break; case 0x19: name="P"; break; case 0x1A: name="["; break; case 0x1B: name="]"; break;
    case 0x1C: name = ext ? "NUMPAD ENTER" : "RETURN"; break;
    case 0x1D: name = ext ? "RIGHT CTRL" : "LEFT CTRL"; break;
    case 0x1E: name="A"; break; case 0x1F: name="S"; break; case 0x20: name="D"; break; case 0x21: name="F"; break;
    case 0x22: name="G"; break; case 0x23: name="H"; break; case 0x24: name="J"; break; case 0x25: name="K"; break;
    case 0x26: name="L"; break; case 0x27: name=";"; break; case 0x28: name="'"; break; case 0x29: name="`"; break;
    case 0x2A: name="LEFT SHIFT"; break; case 0x2B: name="\\"; break;
    case 0x2C: name="Z"; break; case 0x2D: name="X"; break; case 0x2E: name="C"; break; case 0x2F: name="V"; break;
    case 0x30: name="B"; break; case 0x31: name="N"; break; case 0x32: name="M"; break; case 0x33: name=","; break;
    case 0x34: name="."; break; case 0x35: name = ext ? "NUMPAD /" : "/"; break; case 0x36: name="RIGHT SHIFT"; break;
    case 0x37: name = ext ? "PRINT SCREEN" : "NUMPAD *"; break;
    case 0x38: name = ext ? "RIGHT ALT" : "LEFT ALT"; break;
    case 0x39: name="SPACE"; break; case 0x3A: name="CAPS LOCK"; break;
    case 0x3B: name="F1"; break; case 0x3C: name="F2"; break; case 0x3D: name="F3"; break; case 0x3E: name="F4"; break;
    case 0x3F: name="F5"; break; case 0x40: name="F6"; break; case 0x41: name="F7"; break; case 0x42: name="F8"; break;
    case 0x43: name="F9"; break; case 0x44: name="F10"; break;
    case 0x45: name="NUM LOCK"; break; case 0x46: name="SCROLL LOCK"; break;
    case 0x47: name = ext ? "HOME" : "NUMPAD 7"; break;
    case 0x48: name = ext ? "UP" : "NUMPAD 8"; break;
    case 0x49: name = ext ? "PAGE UP" : "NUMPAD 9"; break;
    case 0x4A: name="NUMPAD -"; break;
    case 0x4B: name = ext ? "LEFT" : "NUMPAD 4"; break;
    case 0x4C: name="NUMPAD 5"; break;
    case 0x4D: name = ext ? "RIGHT" : "NUMPAD 6"; break;
    case 0x4E: name="NUMPAD +"; break;
    case 0x4F: name = ext ? "END" : "NUMPAD 1"; break;
    case 0x50: name = ext ? "DOWN" : "NUMPAD 2"; break;
    case 0x51: name = ext ? "PAGE DOWN" : "NUMPAD 3"; break;
    case 0x52: name = ext ? "INSERT" : "NUMPAD 0"; break;
    case 0x53: name = ext ? "DELETE" : "NUMPAD ."; break;
    case 0x57: name="F11"; break; case 0x58: name="F12"; break;
    default:
        snprintf(tmp, sizeof(tmp), "KEY_%02X", scan);
        name = tmp;
        break;
    }
    strncpy(lpString, name, cchSize - 1);
    lpString[cchSize - 1] = 0;
    return (int)strlen(lpString);
}
SHORT GetAsyncKeyState(int vKey) { (void)vKey; return 0; }
