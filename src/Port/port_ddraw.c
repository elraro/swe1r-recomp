#include <SDL3/SDL.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <stddef.h>
#include <math.h>

#include "types.h"
#include "globals.h"
#include "port_internal.h"

/* GUIDs referenced by game code */
const GUID IID_IDirectDraw4 = {0x9c59509a,0x39bd,0x11d1,{0x8c,0x4a,0x00,0xc0,0x4f,0xd9,0x30,0xc5}};
const GUID IID_IDirect3D3 = {0xbb223240,0xe72b,0x11d0,{0xa9,0xb4,0x00,0xaa,0x00,0xc0,0x99,0xee}};
const GUID IID_IDirect3DHALDevice = {0x84e63de0,0x46aa,0x11cf,{0x81,0x6f,0x00,0x00,0xc0,0x20,0x15,0x6e}};
const GUID IID_IDirect3DRGBDevice = {0xa4665c60,0x2673,0x11cf,{0xa3,0x1,0x0,0xaa,0x0,0xb9,0x33,0x56}};
const GUID IID_IDirect3DRampDevice = {0x5a9ad8a1,0x9b5,0x11d1,{0x8c,0x4f,0x0,0xc0,0x4f,0xd9,0x30,0xc5}};

#define FAKE_SURF_MAGIC 0x53575246u

typedef struct FakeSurface FakeSurface;
typedef struct FakeDD FakeDD;

struct FakeSurface {
    IDirectDrawSurface4 iface;
    uint32_t magic;
    IDirectDrawSurface4Vtbl* vtbl;
    FakeDD* dd;
    FakeSurface* attached; /* e.g. backbuffer, zbuffer */
    int width, height, pitch, bpp;
    uint32_t flags;
    uint32_t caps;
    DDPIXELFORMAT fmt;
    void* pixels;
    int is_zbuffer;
    int locked;
    /* color key */
    DDCOLORKEY colorkey;
    int has_colorkey;
    /* texture handle */
    IDirect3DTexture2 texIface;
    IDirect3DTexture2Vtbl* texVtbl;
    /* GPU texture cache */
    uint32_t vkTexId;
    uint32_t vkTexGen;
    /* software zbuffer */
    float* zbuf;
};

struct FakeDD {
    IDirectDraw4 iface;
    IDirectDraw4Vtbl* vtbl;
    IDirect3D3 d3dIface;
    IDirect3D3Vtbl* d3dVtbl;
    uint32_t ref;
    FakeSurface* primary;
    GUID deviceGuid;
};

static HRESULT __stdcall surf_QueryInterface(IDirectDrawSurface4* This, GUID* riid, void** ppvObject);
static ULONG __stdcall surf_AddRef(IDirectDrawSurface4* This);
static ULONG __stdcall surf_Release(IDirectDrawSurface4* This);

static HRESULT __stdcall surf_Blt(IDirectDrawSurface4* This, LPRECT lpDestRect, LPDIRECTDRAWSURFACE4 lpDDSrcSurface, LPRECT lpSrcRect, DWORD dwFlags, LPDDBLTFX lpDDBltFx);
static HRESULT __stdcall surf_Flip(IDirectDrawSurface4* This, LPDIRECTDRAWSURFACE4 lpDDSurfaceTargetOverride, DWORD dwFlags);
static HRESULT __stdcall surf_GetAttachedSurface(IDirectDrawSurface4* This, LPDDSCAPS2 lpDDSCaps, LPDIRECTDRAWSURFACE4* lplpDDAttachedSurface);
static HRESULT __stdcall surf_GetPixelFormat(IDirectDrawSurface4* This, LPDDPIXELFORMAT lpDDPixelFormat);
static HRESULT __stdcall surf_GetSurfaceDesc(IDirectDrawSurface4* This, LPDDSURFACEDESC2 lpDDSurfaceDesc);
static HRESULT __stdcall surf_Lock(IDirectDrawSurface4* This, LPRECT lpDestRect, LPDDSURFACEDESC2 lpDDSurfaceDesc, DWORD dwFlags, HANDLE hEvent);
static HRESULT __stdcall surf_Unlock(IDirectDrawSurface4* This, LPRECT lpRect);
static HRESULT __stdcall surf_Restore(IDirectDrawSurface4* This);
static HRESULT __stdcall surf_SetColorKey(IDirectDrawSurface4* This, DWORD dwFlags, LPDDCOLORKEY lpDDColorKey);
static HRESULT __stdcall surf_SetClipper(IDirectDrawSurface4* This, LPDIRECTDRAWCLIPPER lpDDClipper);
static HRESULT __stdcall surf_GetDC(IDirectDrawSurface4* This, HDC* lphDC);
static HRESULT __stdcall surf_ReleaseDC(IDirectDrawSurface4* This, HDC hDC);
static HRESULT __stdcall surf_IsLost(IDirectDrawSurface4* This);
static HRESULT __stdcall surf_AddAttachedSurface(IDirectDrawSurface4* This, LPDIRECTDRAWSURFACE4 lpDDSAttachedSurface);
static HRESULT __stdcall surf_DeleteAttachedSurface(IDirectDrawSurface4* This, DWORD dwFlags, LPDIRECTDRAWSURFACE4 lpDDSAttachedSurface);

static int g_noop_count = 0;
static HRESULT __stdcall generic_noop(void) { if (g_noop_count < 40) {  } return 0; }

static IDirectDrawSurface4Vtbl g_surfVtbl;

static FakeSurface* make_surface(FakeDD* dd, int w, int h, int bpp, uint32_t caps, const DDPIXELFORMAT* pf)
{
    FakeSurface* s = (FakeSurface*)calloc(1, sizeof(FakeSurface));
    s->vtbl = &g_surfVtbl;
    s->magic = FAKE_SURF_MAGIC;
    s->iface.lpVtbl = s->vtbl;
    s->dd = dd;
    s->width = w; s->height = h; s->bpp = bpp;
    s->pitch = w * (bpp / 8);
    s->caps = caps;
    s->fmt.dwSize = sizeof(DDPIXELFORMAT);
    if (pf && pf->dwSize && (pf->dwFlags & (DDPF_RGB|DDPF_ZBUFFER|DDPF_ALPHA|DDPF_ALPHAPIXELS))) {
        s->fmt = *pf;
        if (s->fmt.dwRGBBitCount) { bpp = (int)s->fmt.dwRGBBitCount; s->bpp = bpp; s->pitch = w * (bpp/8); }
        if (s->fmt.dwZBufferBitDepth) { bpp = (int)s->fmt.dwZBufferBitDepth; s->bpp = bpp; s->pitch = w * (bpp/8); }
    } else {
        s->fmt.dwFlags = (caps & DDSCAPS_ZBUFFER) ? DDPF_ZBUFFER : DDPF_RGB;
        s->fmt.dwRGBBitCount = bpp;
        if (!(caps & DDSCAPS_ZBUFFER)) {
            if (bpp == 16) { s->fmt.dwRBitMask = 0xF800; s->fmt.dwGBitMask = 0x07E0; s->fmt.dwBBitMask = 0x001F; s->fmt.dwRGBAlphaBitMask = 0; }
            else if (bpp == 32) { s->fmt.dwRBitMask = 0x00FF0000; s->fmt.dwGBitMask = 0x0000FF00; s->fmt.dwBBitMask = 0x000000FF; s->fmt.dwRGBAlphaBitMask = 0xFF000000; }
        } else {
            s->fmt.dwZBufferBitDepth = bpp;
            s->fmt.dwZBitMask = (bpp == 16) ? 0xFFFF : 0x00FFFFFF;
        }
    }
    if (caps & DDSCAPS_ZBUFFER) s->is_zbuffer = 1;
    size_t sz = (size_t)s->pitch * (size_t)h;
    if (sz < 4) sz = 4;
#ifdef __wasm__
    /* wasm memory has no page protection. */
    s->pixels = (uint8_t*)calloc(1, sz);
    return s;
#endif
    /* Guard page immediately after buffer end to catch overruns. */
    size_t pagesz = (size_t)sysconf(_SC_PAGESIZE);
    size_t data_pages = ((sz + pagesz - 1) / pagesz) * pagesz;
    size_t alloc = data_pages + pagesz;
    uint8_t* base = (uint8_t*)mmap(NULL, alloc, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) { base = (uint8_t*)calloc(1, sz); s->pixels = base; }
    else {
        mprotect(base + data_pages, pagesz, PROT_NONE);
        /* place buffer so its end is exactly at the guard page boundary */
        s->pixels = base + (data_pages - sz);
        /* zero the usable region */
        memset(s->pixels, 0, sz);
    }
    return s;
}

static int g_drawCountThisFrame = 0;
static int g_flipCount = 0;
static int port_no_colorkey(void){ static int v=-1; if(v<0){ const char* e=getenv("SWR_NO_COLORKEY"); v=(e&&e[0]=='1')?1:0;} return v; }
static int g_vkFrameActive = 0;
static int g_useVkDraw = 1;
static int g_useVkDrawInit = 0;
static int g_forceCpuPresent = 0;
static void* g_bgSnapshot = NULL;
static int g_bgSnapshotSize = 0;
static int g_bgSnapshotPitch = 0;
static int g_lastTriWritten=0, g_lastTriKeyed=0, g_lastTriDrawn=0;
#ifndef __wasm__
static SDL_Renderer* s_renderer = NULL;
static SDL_Texture* s_texture = NULL;

static void ensure_presenter(int w, int h)
{
    SDL_Window* win = Port_GetSDLWindow();
    if (!win) return;
    if (!s_renderer) {
        s_renderer = SDL_CreateRenderer(win, NULL);
    }
    if (s_renderer && (!s_texture)) {
        s_texture = SDL_CreateTexture(s_renderer, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, w, h);
    }
}
#endif

extern int port_gpu_init(SDL_Window* window);
extern void port_gpu_present_565(const void* pixels, int w, int h, int pitch);
extern uint32_t port_gpu_create_texture_rgba(const void* pixels, int w, int h, int pitchBytes);
extern void port_gpu_destroy_texture(uint32_t id);
extern int port_gpu_begin_frame(int w, int h, uint32_t clearRGBA);
extern int port_gpu_draw_indexed_tl(const void* verts, int vcount, const uint16_t* indices, int icount, uint32_t texId, int alphaBlend);
extern int port_gpu_end_frame_present(void);
extern void port_gpu_cancel_frame(void);

static uint32_t surface_to_vk_tex(FakeSurface* tex)
{
    if (!tex || !tex->pixels) return 0;
    uint32_t stamp = (uint32_t)(tex->width*131u + tex->height*17u) ^ (uint32_t)(tex->pitch*7u) ^ (uint32_t)tex->fmt.dwRGBAlphaBitMask ^ (uint32_t)tex->fmt.dwFlags;
    if (tex->vkTexId && tex->vkTexGen == stamp) return tex->vkTexId;

    if (tex->vkTexId) { extern void port_gpu_destroy_texture(uint32_t id); port_gpu_destroy_texture(tex->vkTexId); tex->vkTexId = 0; }
    int w = tex->width, h = tex->height;
    uint8_t* rgba = (uint8_t*)malloc((size_t)w*h*4);
    if (!rgba) return 0;
    for (int y=0;y<h;y++){
        uint8_t* rowBytes = (uint8_t*)tex->pixels + y*tex->pitch;
        for (int x=0;x<w;x++){
            uint8_t r,g,b,a=255;
            if (tex->fmt.dwRGBBitCount == 32) {
                uint32_t c = ((uint32_t*)rowBytes)[x];
                /* assume A8R8G8B8 or X8R8G8B8 */
                b = (uint8_t)(c & 0xFF);
                g = (uint8_t)((c >> 8) & 0xFF);
                r = (uint8_t)((c >> 16) & 0xFF);
                a = (tex->fmt.dwFlags & DDPF_ALPHAPIXELS) ? (uint8_t)((c >> 24) & 0xFF) : 255;
                if (tex->has_colorkey && !port_no_colorkey()) {
                    uint32_t lo=tex->colorkey.dwColorSpaceLowValue, hi=tex->colorkey.dwColorSpaceHighValue;
                    if (c>=lo && c<=hi) a = 0;
                }
            } else {
                uint16_t c = ((uint16_t*)rowBytes)[x];
                if ((tex->fmt.dwFlags & DDPF_ALPHAPIXELS) && tex->fmt.dwRGBAlphaBitMask == 0xF000) {
                    a = (uint8_t)(((c>>12)&0xF)*255/15);
                    r = (uint8_t)(((c>>8)&0xF)*255/15);
                    g = (uint8_t)(((c>>4)&0xF)*255/15);
                    b = (uint8_t)((c&0xF)*255/15);
                } else if ((tex->fmt.dwFlags & DDPF_ALPHAPIXELS) && tex->fmt.dwRGBAlphaBitMask == 0x8000) {
                    a = (c & 0x8000) ? 255 : 0;
                    r = (uint8_t)(((c>>10)&0x1F)*255/31);
                    g = (uint8_t)(((c>>5)&0x1F)*255/31);
                    b = (uint8_t)((c&0x1F)*255/31);

                } else {
                    r = (uint8_t)(((c>>11)&0x1F)*255/31);
                    g = (uint8_t)(((c>>5)&0x3F)*255/63);
                    b = (uint8_t)((c&0x1F)*255/31);
                    a = 255;
                }
                if (tex->has_colorkey && !port_no_colorkey()) {
                    uint16_t lo=(uint16_t)tex->colorkey.dwColorSpaceLowValue, hi=(uint16_t)tex->colorkey.dwColorSpaceHighValue;
                    if (c>=lo && c<=hi) a = 0;
                }
            }
            uint8_t* o = rgba + ((size_t)y*w+x)*4; o[0]=r; o[1]=g; o[2]=b; o[3]=a;
        }
    }
    /* Bleed RGB into transparent texels to avoid bilinear edge fringes. */
    if ((tex->fmt.dwFlags & DDPF_ALPHAPIXELS) || tex->has_colorkey) {
        uint8_t* tmp = (uint8_t*)malloc((size_t)w * h * 4);
        if (tmp) {
            for (int pass = 0; pass < 2; pass++) {
                int changed = 0;
                memcpy(tmp, rgba, (size_t)w * h * 4);
                for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
                    uint8_t* p = tmp + ((size_t)y * w + x) * 4;
                    if (p[3] != 0) continue;
                    int sr=0,sg=0,sb=0,c=0;
                    const int offs[4][2]={{1,0},{-1,0},{0,1},{0,-1}};
                    for (int k=0;k<4;k++){
                        int nx=x+offs[k][0], ny=y+offs[k][1];
                        if(nx<0||ny<0||nx>=w||ny>=h) continue;
                        uint8_t* q = tmp + ((size_t)ny * w + nx) * 4;
                        if(q[3]==0) continue;
                        sr+=q[0]; sg+=q[1]; sb+=q[2]; c++;
                    }
                    if (c) { uint8_t* d = rgba + ((size_t)y * w + x) * 4; d[0]=(uint8_t)(sr/c); d[1]=(uint8_t)(sg/c); d[2]=(uint8_t)(sb/c); changed=1; }
                }
                if (!changed) break;
            }
            free(tmp);
        }
    }
    tex->vkTexId = port_gpu_create_texture_rgba(rgba, w, h, w*4);
    free(rgba);
    tex->vkTexGen = stamp;
    return tex->vkTexId;
}

static uint32_t surface_to_vk_tex(FakeSurface* tex);
extern int port_gpu_draw_indexed_tl(const void* verts, int vcount, const uint16_t* indices, int icount, uint32_t texId, int alphaBlend);
static void vk_blit_surface_to_rt(FakeSurface* src, int sx0,int sy0,int sx1,int sy1, int dx0,int dy0,int dx1,int dy1)
{
    if (!g_vkFrameActive || !src || !src->pixels) return;
    uint32_t texId = surface_to_vk_tex(src);
    if (!texId) return;
    float sw = (float)src->width;
    float sh = (float)src->height;
    float u0 = (float)sx0 / sw, v0 = (float)sy0 / sh;
    float u1 = (float)sx1 / sw, v1 = (float)sy1 / sh;
    /* TLVERTEX: x,y,z,rhw,color,specular,tu,tv */
    typedef struct { float x,y,z,rhw; uint32_t color; uint32_t specular; float tu,tv; } TLV;
    TLV v[4];
    memset(v,0,sizeof(v));
    uint32_t c = 0xFFFFFFFFu;
    v[0].x=(float)dx0; v[0].y=(float)dy0; v[0].z=0; v[0].rhw=1.0f; v[0].color=c; v[0].tu=u0; v[0].tv=v0;
    v[1].x=(float)dx1; v[1].y=(float)dy0; v[1].z=0; v[1].rhw=1.0f; v[1].color=c; v[1].tu=u1; v[1].tv=v0;
    v[2].x=(float)dx1; v[2].y=(float)dy1; v[2].z=0; v[2].rhw=1.0f; v[2].color=c; v[2].tu=u1; v[2].tv=v1;
    v[3].x=(float)dx0; v[3].y=(float)dy1; v[3].z=0; v[3].rhw=1.0f; v[3].color=c; v[3].tu=u0; v[3].tv=v1;
    uint16_t idx[6] = {0,1,2, 0,2,3};
    port_gpu_draw_indexed_tl(v, 4, idx, 6, texId, 1);
}

static void present_surface(FakeSurface* s)
{
    if (!s) return;
    static int frameCount = 0;
    frameCount++;
    g_flipCount = frameCount;
    const char* dummy = getenv("SDL_VIDEODRIVER");
    if (dummy && strcmp(dummy, "dummy") == 0) { g_vkFrameActive = 0; g_drawCountThisFrame = 0; return; }

    static int vkTried = 0;
    static int vkOk = 0;
    if (!vkTried) {
        vkTried = 1;
        SDL_Window* w = Port_GetSDLWindow();
        if (w && port_gpu_init(w)) {
            vkOk = 1;
        } else {
        }
    }

    if (vkOk && g_useVkDraw && g_vkFrameActive) {
        if (g_forceCpuPresent) {
            port_gpu_cancel_frame();
            g_vkFrameActive = 0;
            /* fall through to CPU present (CPU backbuffer is in sync) */
        } else {
            port_gpu_end_frame_present();
            g_vkFrameActive = 0;
            g_drawCountThisFrame = 0;
            g_forceCpuPresent = 0;
            return;
        }
    }

    if (vkOk && s->pixels) {
        port_gpu_present_565(s->pixels, s->width, s->height, s->pitch);
        g_drawCountThisFrame = 0;
        g_forceCpuPresent = 0;
        return;
    }

#ifdef __wasm__
    /* The wasm build presents through port_gpu.c only. */
    g_drawCountThisFrame = 0;
    return;
#endif
    static SDL_Renderer* r = NULL;
    static SDL_Texture* t = NULL;
    static int tw=0, th=0;
    SDL_Window* w = Port_GetSDLWindow();
    if (!w) { g_drawCountThisFrame = 0; return; }
    if (!r) { r = SDL_CreateRenderer(w, NULL); SDL_SetRenderVSync(r, 0); }
    if (!r) { g_drawCountThisFrame = 0; return; }
    if (!t || tw != s->width || th != s->height) {
        if (t) SDL_DestroyTexture(t);
        t = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, s->width, s->height);
        tw = s->width; th = s->height;
    }
    if (!t) { g_drawCountThisFrame = 0; return; }
    SDL_UpdateTexture(t, NULL, s->pixels, s->pitch);
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
    SDL_RenderClear(r);
    SDL_RenderTexture(r, t, NULL, NULL);
    SDL_RenderPresent(r);
    g_drawCountThisFrame = 0;
}





/* Texture stubs */
static ULONG __stdcall tex_AddRef(IDirect3DTexture2* This) { (void)This; return 1; }
static ULONG __stdcall tex_Release(IDirect3DTexture2* This) { (void)This; return 0; }
static HRESULT __stdcall tex_GetHandle(IDirect3DTexture2* This, struct IDirect3DDevice2* lpDirect3DDevice2, D3DTEXTUREHANDLE* lpHandle)
{ (void)lpDirect3DDevice2; if (lpHandle) *lpHandle = (D3DTEXTUREHANDLE)(uintptr_t)This; return 0; }
static FakeSurface* surf_from_texiface(IDirect3DTexture2* t)
{
    if (!t) return NULL;
    FakeSurface* asTex = (FakeSurface*)((char*)t - offsetof(FakeSurface, texIface));
    if (asTex->magic == FAKE_SURF_MAGIC) return asTex;
    FakeSurface* asSurf = (FakeSurface*)t;
    if (asSurf->magic == FAKE_SURF_MAGIC) return asSurf;
    return asTex;
}

/* IID_IDirect3DTexture is 2CDCD9E0-..., IID_IDirect3DTexture2 93281502-...; anything else
   (IID_IDirectDrawSurface4, asked for by rdMaterial) gets the surface the texture belongs to. */
static int is_texture_iid(const GUID* riid)
{
    return riid && (riid->Data1 == 0x2CDCD9E0u || riid->Data1 == 0x93281502u);
}
static HRESULT __stdcall tex_QueryInterface(IDirect3DTexture2* This, GUID* riid, void** ppv)
{
    if (!ppv) return E_POINTER;
    FakeSurface* s = surf_from_texiface(This);
    *ppv = (is_texture_iid(riid) || !s || s->magic != FAKE_SURF_MAGIC) ? (void*)This : (void*)s;
    return 0;
}

static HRESULT __stdcall tex_Load(IDirect3DTexture2* This, LPDIRECT3DTEXTURE2 lpD3DTex)
{
    FakeSurface* dst = surf_from_texiface(This);
    FakeSurface* src = surf_from_texiface(lpD3DTex);
    if (dst && src && dst->pixels && src->pixels) {
        int h = dst->height < src->height ? dst->height : src->height;
        int w = dst->width < src->width ? dst->width : src->width;
        int bpp = dst->bpp ? dst->bpp : src->bpp;
        int bytes = w * (bpp/8);
        for (int y = 0; y < h; y++) {
            memcpy((uint8_t*)dst->pixels + y*dst->pitch, (uint8_t*)src->pixels + y*src->pitch, bytes);
        }
        /* the cache texture gets its key from SetColorKey; the system-memory source has none */
        if (src->has_colorkey) {
            dst->has_colorkey = 1;
            dst->colorkey = src->colorkey;
        }
        dst->vkTexGen = 0; /* force vk reupload */
    }
    return 0;
}
static HRESULT __stdcall tex_PaletteChanged(IDirect3DTexture2* This, DWORD dwStart, DWORD dwCount) { (void)This; (void)dwStart; (void)dwCount; return 0; }
static IDirect3DTexture2Vtbl g_texVtbl;

static void fill_noop(void* vtbl, size_t size)
{
    void** p = (void**)vtbl;
    for (size_t i = 0; i < size / sizeof(void*); i++) p[i] = (void*)generic_noop;
}


static HRESULT __stdcall surf_Restore(IDirectDrawSurface4* This) { (void)This; return 0; }
static HRESULT __stdcall surf_AddAttachedSurface(IDirectDrawSurface4* This, LPDIRECTDRAWSURFACE4 lpDDSAttachedSurface) { (void)This; (void)lpDDSAttachedSurface; return 0; }
static HRESULT __stdcall surf_DeleteAttachedSurface(IDirectDrawSurface4* This, DWORD dwFlags, LPDIRECTDRAWSURFACE4 lpDDSAttachedSurface) { (void)This; (void)dwFlags; (void)lpDDSAttachedSurface; return 0; }

static HRESULT __stdcall surf_IsLost(IDirectDrawSurface4* This) { (void)This; return 0; }

static HRESULT __stdcall surf_Lock(IDirectDrawSurface4* This, LPRECT lpDestRect, LPDDSURFACEDESC2 lpDDSurfaceDesc, DWORD dwFlags, HANDLE hEvent)
{
    (void)lpDestRect; (void)dwFlags; (void)hEvent;
    FakeSurface* s = (FakeSurface*)This;
    if (s->bpp==16 && s->width>=320 && s->height>=200) {
    }
    if (lpDDSurfaceDesc) {
        DWORD sz = lpDDSurfaceDesc->dwSize;
        memset(lpDDSurfaceDesc, 0, sz);
        lpDDSurfaceDesc->dwSize = sz;
        lpDDSurfaceDesc->dwFlags = DDSD_WIDTH|DDSD_HEIGHT|DDSD_PITCH|DDSD_PIXELFORMAT|DDSD_CAPS|DDSD_LPSURFACE;
        lpDDSurfaceDesc->dwWidth = s->width;
        lpDDSurfaceDesc->dwHeight = s->height;
        lpDDSurfaceDesc->lPitch = s->pitch;
        lpDDSurfaceDesc->lpSurface = s->pixels;
        lpDDSurfaceDesc->ddpfPixelFormat = s->fmt;
        lpDDSurfaceDesc->ddsCaps.dwCaps = s->caps;
    }
    s->locked = 1;
    return 0;
}
static HRESULT __stdcall surf_Unlock(IDirectDrawSurface4* This, LPRECT lpRect)
{
    (void)lpRect;
    FakeSurface* s = (FakeSurface*)This;
    s->locked = 0;
    /* if this is a texture surface, invalidate vk texture cache */
    s->vkTexGen = 0;
    if (s->bpp==16 && s->width>=320 && s->height>=200) {
    }

    return 0;
}
static HRESULT __stdcall surf_SetColorKey(IDirectDrawSurface4* This, DWORD dwFlags, LPDDCOLORKEY lpDDColorKey)
{
    (void)dwFlags;
    FakeSurface* s = (FakeSurface*)This;
    if (lpDDColorKey) { s->colorkey = *lpDDColorKey; s->has_colorkey = 1; }
    return 0;
}
static HRESULT __stdcall surf_SetClipper(IDirectDrawSurface4* This, LPDIRECTDRAWCLIPPER lpDDClipper) { (void)This; (void)lpDDClipper; return 0; }
static HRESULT __stdcall surf_GetDC(IDirectDrawSurface4* This, HDC* lphDC) { (void)This; if (lphDC) *lphDC = NULL; return 0; }
static HRESULT __stdcall surf_ReleaseDC(IDirectDrawSurface4* This, HDC hDC) { (void)This; (void)hDC; return 0; }

static HRESULT __stdcall surf_GetPixelFormat(IDirectDrawSurface4* This, LPDDPIXELFORMAT lpDDPixelFormat)
{
    FakeSurface* s = (FakeSurface*)This;
    if (lpDDPixelFormat) {
        if (lpDDPixelFormat->dwSize == sizeof(DDPIXELFORMAT)) *lpDDPixelFormat = s->fmt;
        else { DWORD sz=lpDDPixelFormat->dwSize; memset(lpDDPixelFormat,0,sz); lpDDPixelFormat->dwSize=sz; lpDDPixelFormat->dwFlags=s->fmt.dwFlags; lpDDPixelFormat->dwRGBBitCount=s->fmt.dwRGBBitCount; lpDDPixelFormat->dwRBitMask=s->fmt.dwRBitMask; lpDDPixelFormat->dwGBitMask=s->fmt.dwGBitMask; lpDDPixelFormat->dwBBitMask=s->fmt.dwBBitMask; lpDDPixelFormat->dwRGBAlphaBitMask=s->fmt.dwRGBAlphaBitMask; }
    }
    return 0;
}
static HRESULT __stdcall surf_GetSurfaceDesc(IDirectDrawSurface4* This, LPDDSURFACEDESC2 lpDDSurfaceDesc)
{
    FakeSurface* s = (FakeSurface*)This;
    if (lpDDSurfaceDesc) {
        DWORD sz = lpDDSurfaceDesc->dwSize; memset(lpDDSurfaceDesc,0,sz); lpDDSurfaceDesc->dwSize=sz;
        lpDDSurfaceDesc->dwFlags = DDSD_WIDTH|DDSD_HEIGHT|DDSD_PITCH|DDSD_PIXELFORMAT|DDSD_CAPS|DDSD_LPSURFACE;
        lpDDSurfaceDesc->dwWidth=s->width; lpDDSurfaceDesc->dwHeight=s->height; lpDDSurfaceDesc->lPitch=s->pitch;
        lpDDSurfaceDesc->lpSurface=s->pixels; lpDDSurfaceDesc->ddpfPixelFormat=s->fmt; lpDDSurfaceDesc->ddsCaps.dwCaps=s->caps;
    }
    return 0;
}
static HRESULT __stdcall surf_GetAttachedSurface(IDirectDrawSurface4* This, LPDDSCAPS2 lpDDSCaps, LPDIRECTDRAWSURFACE4* lplpDDAttachedSurface)
{
    FakeSurface* s = (FakeSurface*)This;
    if (lplpDDAttachedSurface) *lplpDDAttachedSurface = s->attached ? (LPDIRECTDRAWSURFACE4)s->attached : (LPDIRECTDRAWSURFACE4)s;
    return 0;
}
static HRESULT __stdcall surf_Blt(IDirectDrawSurface4* This, LPRECT lpDestRect, LPDIRECTDRAWSURFACE4 lpDDSrcSurface, LPRECT lpSrcRect, DWORD dwFlags, LPDDBLTFX lpDDBltFx)
{
    FakeSurface* dst = (FakeSurface*)This;
    if (!dst || !dst->pixels) return 0;
    /* color fill */
    if (((dwFlags & DDBLT_COLORFILL) || (!lpDDSrcSurface && lpDDBltFx)) && !lpDDSrcSurface) {
        uint32_t color = lpDDBltFx ? lpDDBltFx->dwFillColor : 0;
        uint16_t c16 = (uint16_t)color;
        int w = dst->width; if (w > dst->pitch/2) w = dst->pitch/2;
        for (int y=0;y<dst->height;y++){ uint16_t* row=(uint16_t*)((uint8_t*)dst->pixels+y*dst->pitch); for(int x=0;x<w;x++) row[x]=c16; }
        if (!dst->zbuf && dst->width > 0 && dst->height > 0) {
            dst->zbuf = (float*)malloc((size_t)dst->width * (size_t)dst->height * sizeof(float));
        }
        if (dst->zbuf) { for (int i=0;i<dst->width*dst->height;i++) dst->zbuf[i]=1.0f; }
        if (g_useVkDraw && dst->bpp == 16 && dst->width >= 320 && dst->height >= 200) {
            if (!g_vkFrameActive) {
                uint8_t rr=(uint8_t)(((c16>>11)&0x1F)*255/31);
                uint8_t gg=(uint8_t)(((c16>>5)&0x3F)*255/63);
                uint8_t bb=(uint8_t)((c16&0x1F)*255/31);
                uint32_t clearRGBA=(uint32_t)rr|((uint32_t)gg<<8)|((uint32_t)bb<<16)|(0xFFu<<24);
                g_vkFrameActive = port_gpu_begin_frame(dst->width,dst->height,clearRGBA)?1:0;
            }
        }
        return 0;
    }
    FakeSurface* src = (FakeSurface*)lpDDSrcSurface;
    /* garbled src workaround: some callers pass stack/rect in src slot and real src in destRect slot */
    if (src && src->magic != FAKE_SURF_MAGIC && lpDestRect) {
        FakeSurface* maybe = (FakeSurface*)lpDestRect;
        if (maybe->magic == FAKE_SURF_MAGIC) { src = maybe; lpDestRect = NULL; }
    }
    if (src && src->magic == FAKE_SURF_MAGIC && src->pixels) {
        int sx0 = lpSrcRect ? lpSrcRect->left : 0;
        int sy0 = lpSrcRect ? lpSrcRect->top : 0;
        int sx1 = lpSrcRect ? lpSrcRect->right : src->width;
        int sy1 = lpSrcRect ? lpSrcRect->bottom : src->height;
        int dx0 = lpDestRect ? lpDestRect->left : 0;
        int dy0 = lpDestRect ? lpDestRect->top : 0;
        int w = sx1-sx0; int h = sy1-sy0;
        if (dx0 < 0) { sx0 -= dx0; w += dx0; dx0 = 0; }
        if (dy0 < 0) { sy0 -= dy0; h += dy0; dy0 = 0; }
        if (sx0 < 0) { dx0 -= sx0; w += sx0; sx0 = 0; }
        if (sy0 < 0) { dy0 -= sy0; h += sy0; sy0 = 0; }
        if (dx0+w > dst->width) w = dst->width-dx0;
        if (dy0+h > dst->height) h = dst->height-dy0;
        if (sx0+w > src->width) w = src->width-sx0;
        if (sy0+h > src->height) h = src->height-sy0;
        if (w>0 && h>0) {
            int bpp = (dst->bpp?dst->bpp:16)/8;
            for(int y=0;y<h;y++){
                memcpy((uint8_t*)dst->pixels + (dy0+y)*dst->pitch + dx0*bpp,
                       (uint8_t*)src->pixels + (sy0+y)*src->pitch + sx0*bpp,
                       (size_t)w*bpp);
            }
            /* if blitting to texture, invalidate vk cache */
            dst->vkTexGen = 0;
            /* if blitting to backbuffer, composite into the GPU render target when possible */
            if (dst->width >= 320 && dst->height >= 200) {
                static int bn=0;
                if (g_vkFrameActive && g_useVkDraw) {
                    vk_blit_surface_to_rt(src, sx0,sy0,sx0+w,sy0+h, dx0,dy0,dx0+w,dy0+h);
                } else {
                    g_forceCpuPresent = 1;
                }
            }
        }
    }
    return 0;
}
static HRESULT __stdcall surf_Flip(IDirectDrawSurface4* This, LPDIRECTDRAWSURFACE4 lpDDSurfaceTargetOverride, DWORD dwFlags);
static HRESULT __stdcall surf_GetAttachedSurface(IDirectDrawSurface4* This, LPDDSCAPS2 lpDDSCaps, LPDIRECTDRAWSURFACE4* lplpDDAttachedSurface);
static HRESULT __stdcall surf_GetPixelFormat(IDirectDrawSurface4* This, LPDDPIXELFORMAT lpDDPixelFormat);
static HRESULT __stdcall surf_GetSurfaceDesc(IDirectDrawSurface4* This, LPDDSURFACEDESC2 lpDDSurfaceDesc);
static HRESULT __stdcall surf_Lock(IDirectDrawSurface4* This, LPRECT lpDestRect, LPDDSURFACEDESC2 lpDDSurfaceDesc, DWORD dwFlags, HANDLE hEvent);
static HRESULT __stdcall surf_Unlock(IDirectDrawSurface4* This, LPRECT lpRect);
static HRESULT __stdcall surf_Restore(IDirectDrawSurface4* This);
static HRESULT __stdcall surf_SetColorKey(IDirectDrawSurface4* This, DWORD dwFlags, LPDDCOLORKEY lpDDColorKey);
static HRESULT __stdcall surf_SetClipper(IDirectDrawSurface4* This, LPDIRECTDRAWCLIPPER lpDDClipper);
static HRESULT __stdcall surf_GetDC(IDirectDrawSurface4* This, HDC* lphDC);
static HRESULT __stdcall surf_ReleaseDC(IDirectDrawSurface4* This, HDC hDC);
static HRESULT __stdcall surf_IsLost(IDirectDrawSurface4* This);
static HRESULT __stdcall surf_AddAttachedSurface(IDirectDrawSurface4* This, LPDIRECTDRAWSURFACE4 lpDDSAttachedSurface);
static HRESULT __stdcall surf_DeleteAttachedSurface(IDirectDrawSurface4* This, DWORD dwFlags, LPDIRECTDRAWSURFACE4 lpDDSAttachedSurface);






extern int port_gpu_init(SDL_Window* window);
extern void port_gpu_present_565(const void* pixels, int w, int h, int pitch);
extern uint32_t port_gpu_create_texture_rgba(const void* pixels, int w, int h, int pitchBytes);
extern void port_gpu_destroy_texture(uint32_t id);
extern int port_gpu_begin_frame(int w, int h, uint32_t clearRGBA);
extern int port_gpu_draw_indexed_tl(const void* verts, int vcount, const uint16_t* indices, int icount, uint32_t texId, int alphaBlend);
extern int port_gpu_end_frame_present(void);
extern void port_gpu_cancel_frame(void);


static uint32_t surface_to_vk_tex(FakeSurface* tex);
extern int port_gpu_draw_indexed_tl(const void* verts, int vcount, const uint16_t* indices, int icount, uint32_t texId, int alphaBlend);






/* Texture stubs */






static HRESULT __stdcall surf_Flip(IDirectDrawSurface4* This, LPDIRECTDRAWSURFACE4 lpDDSurfaceTargetOverride, DWORD dwFlags)
{
    (void)lpDDSurfaceTargetOverride; (void)dwFlags;
    FakeSurface* s = (FakeSurface*)This;
    FakeSurface* back = s->attached ? s->attached : s;
    if (!g_useVkDrawInit) {
        g_useVkDrawInit = 1;
        const char* e = getenv("SWR_GPU_DRAW");
        if (e && e[0] == '0') { g_useVkDraw = 0; }
    }
    static int n=0; n++;
    present_surface(back);
    return 0;
}


static HRESULT __stdcall surf_QueryInterface(IDirectDrawSurface4* This, GUID* riid, void** ppvObject)
{
    FakeSurface* s = (FakeSurface*)This;
    if (!ppvObject) return E_POINTER;
    if (is_texture_iid(riid)) { *ppvObject = &s->texIface; return 0; }
    *ppvObject = This;
    return 0;
}
static ULONG __stdcall surf_AddRef(IDirectDrawSurface4* This) { (void)This; return 1; }
static ULONG __stdcall surf_Release(IDirectDrawSurface4* This) { (void)This; return 0; }
static void init_surface_vtbl(void)
{
    static int inited = 0;
    if (inited) return;
    inited = 1;
    memset(&g_surfVtbl, 0, sizeof(g_surfVtbl));
    fill_noop(&g_surfVtbl, sizeof(g_surfVtbl));
    memset(&g_texVtbl, 0, sizeof(g_texVtbl));
    fill_noop(&g_texVtbl, sizeof(g_texVtbl));
    g_texVtbl.QueryInterface = (void*)tex_QueryInterface; g_texVtbl.AddRef=(void*)tex_AddRef; g_texVtbl.Release=(void*)tex_Release;
    g_texVtbl.GetHandle=(void*)tex_GetHandle; g_texVtbl.PaletteChanged=(void*)tex_PaletteChanged; g_texVtbl.Load=(void*)tex_Load;
    g_surfVtbl.QueryInterface = (void*)surf_QueryInterface;
    g_surfVtbl.AddRef = (void*)surf_AddRef;
    g_surfVtbl.Release = (void*)surf_Release;
    g_surfVtbl.Blt = (void*)surf_Blt;
    g_surfVtbl.Flip = (void*)surf_Flip;
    g_surfVtbl.GetAttachedSurface = (void*)surf_GetAttachedSurface;
    g_surfVtbl.GetPixelFormat = (void*)surf_GetPixelFormat;
    g_surfVtbl.GetSurfaceDesc = (void*)surf_GetSurfaceDesc;
    g_surfVtbl.Lock = (void*)surf_Lock;
    g_surfVtbl.Unlock = (void*)surf_Unlock;
    g_surfVtbl.Restore = (void*)surf_Restore;
    g_surfVtbl.SetColorKey = (void*)surf_SetColorKey;
    g_surfVtbl.SetClipper = (void*)surf_SetClipper;
    g_surfVtbl.GetDC = (void*)surf_GetDC;
    g_surfVtbl.ReleaseDC = (void*)surf_ReleaseDC;
    g_surfVtbl.IsLost = (void*)surf_IsLost;
    g_surfVtbl.AddAttachedSurface = (void*)surf_AddAttachedSurface;
    g_surfVtbl.DeleteAttachedSurface = (void*)surf_DeleteAttachedSurface;
    /* many others left NULL => crash if called; we'll fill as needed */
}

/* ---- D3D device / viewport / d3d3 / dd4 ---- */
typedef struct FakeDevice {
    IDirect3DDevice3 iface;
    IDirect3DDevice3Vtbl* vtbl;
    FakeDD* dd;
    FakeSurface* target;
    DWORD renderState[256];
    FakeSurface* texture; /* bound at stage 0 */
    uint32_t tssAddressU; /* D3DTADDRESS_WRAP=1, CLAMP=2, etc. */
    uint32_t tssAddressV;
} FakeDevice;

static HRESULT __stdcall dev_QueryInterface(IDirect3DDevice3* This, GUID* riid, void** ppvObject) { (void)riid; if (ppvObject) *ppvObject = This; return 0; }
static ULONG __stdcall dev_AddRef(IDirect3DDevice3* This) { (void)This; return 1; }
static ULONG __stdcall dev_Release(IDirect3DDevice3* This) { (void)This; return 0; }
static HRESULT __stdcall dev_BeginScene(IDirect3DDevice3* This) { (void)This; return 0; }
static HRESULT __stdcall dev_EndScene(IDirect3DDevice3* This) { (void)This; return 0; }
static HRESULT __stdcall dev_SetRenderState(IDirect3DDevice3* This, D3DRENDERSTATETYPE dwRenderStateType, DWORD dwRenderState)
{
    FakeDevice* d = (FakeDevice*)This;
    if ((unsigned)dwRenderStateType < 256) d->renderState[dwRenderStateType] = dwRenderState;
    if (dwRenderStateType == 27 /* D3DRENDERSTATE_ALPHABLENDENABLE */) {
        extern void port_gpu_set_blend(int enable);
        port_gpu_set_blend(dwRenderState != 0);
    }
    {
        extern void port_gpu_set_depth(int test, int write);
        static int zEnable = 1;
        static int zWrite = 1;
        if (dwRenderStateType == 7 /* D3DRENDERSTATE_ZENABLE */) {
            zEnable = (dwRenderState != 0);
            port_gpu_set_depth(zEnable, zWrite && zEnable);
        } else if (dwRenderStateType == 14 /* D3DRENDERSTATE_ZWRITEENABLE */) {
            zWrite = (dwRenderState != 0);
            port_gpu_set_depth(zEnable, zWrite && zEnable);
        }
    }
    static int n=0;
    if (n < 300 && (dwRenderStateType == 27 || dwRenderStateType == 41 || dwRenderStateType == 19 || dwRenderStateType == 20 || dwRenderStateType == 1 || dwRenderStateType == 2 || dwRenderStateType == 60 || dwRenderStateType == 7 || dwRenderStateType == 14 || dwRenderStateType == 23)) {
        n++;
    }
    return 0;
}
static HRESULT __stdcall dev_GetRenderState(IDirect3DDevice3* This, D3DRENDERSTATETYPE dwRenderStateType, LPDWORD lpdwRenderState)
{ FakeDevice* d=(FakeDevice*)This; if(lpdwRenderState) *lpdwRenderState = ((unsigned)dwRenderStateType<256)?d->renderState[dwRenderStateType]:0; return 0; }
static HRESULT __stdcall dev_SetTexture(IDirect3DDevice3* This, DWORD dwStage, LPDIRECT3DTEXTURE2 lpTexture) {
    FakeDevice* d = (FakeDevice*)This;
    if (dwStage == 0) {
        if (!lpTexture) { d->texture = NULL; return 0; }
        FakeSurface* asTex = (FakeSurface*)((char*)lpTexture - offsetof(FakeSurface, texIface));
        FakeSurface* asSurf = (FakeSurface*)lpTexture;
        if (asTex->magic == FAKE_SURF_MAGIC) d->texture = asTex;
        else if (asSurf->magic == FAKE_SURF_MAGIC) d->texture = asSurf;
        else d->texture = asTex; /* best guess */
    }
    return 0;
}
static uint32_t g_tssAddressU = 1; /* D3DTADDRESS_WRAP */
static uint32_t g_tssAddressV = 1;
uint32_t port_ddraw_tss_address_u(void) { return g_tssAddressU; }
uint32_t port_ddraw_tss_address_v(void) { return g_tssAddressV; }

static HRESULT __stdcall dev_SetTextureStageState(IDirect3DDevice3* This, DWORD dwStage, D3DTEXTURESTAGESTATETYPE dwState, DWORD dwValue)
{
    FakeDevice* d = (FakeDevice*)This;
    (void)dwStage;
    /* D3DTSS_ADDRESS=12, ADDRESSU=13, ADDRESSV=14 */
    if (dwState == 12 /* ADDRESS */) { d->tssAddressU = dwValue; d->tssAddressV = dwValue; g_tssAddressU = dwValue; g_tssAddressV = dwValue; }
    else if (dwState == 13 /* ADDRESSU */) { d->tssAddressU = dwValue; g_tssAddressU = dwValue; }
    else if (dwState == 14 /* ADDRESSV */) { d->tssAddressV = dwValue; g_tssAddressV = dwValue; }
    return 0;
}
static HRESULT __stdcall dev_SetTransform(IDirect3DDevice3* This, D3DTRANSFORMSTATETYPE dtstTransformStateType, LPD3DMATRIX lpD3DMatrix)
{ (void)This; (void)dtstTransformStateType; (void)lpD3DMatrix; return 0; }
static inline uint16_t rgba_to_565(uint8_t r,uint8_t g,uint8_t b) {
    return (uint16_t)(((r>>3)<<11) | ((g>>2)<<5) | (b>>3));
}
static inline void decode_565(uint16_t c, uint8_t* r,uint8_t* g,uint8_t* b) {
    *r = (uint8_t)(((c>>11)&0x1F)*255/31);
    *g = (uint8_t)(((c>>5)&0x3F)*255/63);
    *b = (uint8_t)((c&0x1F)*255/31);
}

static inline void decode_texel_16(const FakeSurface* tex, uint16_t texel, uint8_t* tr, uint8_t* tg, uint8_t* tb, uint8_t* ta) {
    *ta = 255;
    if ((tex->fmt.dwFlags & DDPF_ALPHAPIXELS) && tex->fmt.dwRGBAlphaBitMask == 0xF000) {
        *ta = (uint8_t)(((texel>>12)&0xF)*255/15);
        *tr = (uint8_t)(((texel>>8)&0xF)*255/15);
        *tg = (uint8_t)(((texel>>4)&0xF)*255/15);
        *tb = (uint8_t)((texel&0xF)*255/15);
    } else if ((tex->fmt.dwFlags & DDPF_ALPHAPIXELS) && tex->fmt.dwRGBAlphaBitMask == 0x8000) {
        *ta = (texel & 0x8000) ? 255 : 0;
        *tr = (uint8_t)(((texel>>10)&0x1F)*255/31);
        *tg = (uint8_t)(((texel>>5)&0x1F)*255/31);
        *tb = (uint8_t)((texel&0x1F)*255/31);
    } else {
        decode_565(texel,tr,tg,tb);
    }
}

static void draw_tl_triangle(FakeDevice* d, const D3DTLVERTEX* v0, const D3DTLVERTEX* v1, const D3DTLVERTEX* v2)
{
    FakeSurface* dst = d->target;
    if (!dst || !dst->pixels) return;
    float x0=v0->sx, y0=v0->sy, x1=v1->sx, y1=v1->sy, x2=v2->sx, y2=v2->sy;
    float denom = (y1-y2)*(x0-x2) + (x2-x1)*(y0-y2);
    if (fabsf(denom) < 1e-6f) return;

    int minx = (int)floorf(fminf(x0,fminf(x1,x2)));
    int maxx = (int)ceilf(fmaxf(x0,fmaxf(x1,x2)));
    int miny = (int)floorf(fminf(y0,fminf(y1,y2)));
    int maxy = (int)ceilf(fmaxf(y0,fmaxf(y1,y2)));
    if (minx < 0) minx = 0; if (miny < 0) miny = 0;
    if (maxx >= dst->width) maxx = dst->width-1;
    if (maxy >= dst->height) maxy = dst->height-1;

    FakeSurface* tex = d->texture;
    int texOk = (tex && tex->pixels && tex->width>0 && tex->height>0);
    int useTex = texOk && (d->texture != NULL);

    int alphaBlend = d->renderState[27] ? 1 : 0; /* ALPHABLENDENABLE */
    DWORD srcBlend = d->renderState[19]; /* SRCBLEND */
    DWORD dstBlend = d->renderState[20]; /* DESTBLEND */
    int alphaTest = d->renderState[15] ? 1 : 0; /* ALPHATESTENABLE */
    DWORD alphaRef = d->renderState[24]; /* ALPHAREF */
    DWORD alphaFunc = d->renderState[25] ? d->renderState[25] : 8; /* ALPHAFUNC */

    int drawn = 0, keyed=0, written=0;
    /* Default on (D3D ZENABLE default TRUE) unless game sets Z states explicitly. */
    int zEnable = 1;
    int zWrite = 1;
    if (d->renderState[7] != 0 || d->renderState[14] != 0) {
        zEnable = (d->renderState[7] != 0);
        zWrite = (d->renderState[14] != 0);
    }
    if (dst && !dst->zbuf && dst->width > 0 && dst->height > 0) {
        dst->zbuf = (float*)malloc((size_t)dst->width * (size_t)dst->height * sizeof(float));
        if (dst->zbuf) for (int i=0;i<dst->width*dst->height;i++) dst->zbuf[i]=1.0f;
    }
    for (int py = miny; py <= maxy; py++) {
        for (int px = minx; px <= maxx; px++) {
            float pxp = px + 0.5f, pyp = py + 0.5f;
            float w0 = ((y1-y2)*(pxp-x2) + (x2-x1)*(pyp-y2)) / denom;
            float w1 = ((y2-y0)*(pxp-x2) + (x0-x2)*(pyp-y2)) / denom;
            float w2 = 1.0f - w0 - w1;
            if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;
            drawn++;
            float z = v0->sz*w0 + v1->sz*w1 + v2->sz*w2;
            int zi = py*dst->width + px;
            if (zEnable && dst->zbuf) {
                if (z > dst->zbuf[zi]) continue; /* depth test (LESS_OR_EQUAL) */
            }

            uint32_t c0c=v0->color, c1c=v1->color, c2c=v2->color;
            float a = ((c0c>>24)&0xFF)*w0 + ((c1c>>24)&0xFF)*w1 + ((c2c>>24)&0xFF)*w2;
            float r = ((c0c>>16)&0xFF)*w0 + ((c1c>>16)&0xFF)*w1 + ((c2c>>16)&0xFF)*w2;
            float g = ((c0c>>8)&0xFF)*w0  + ((c1c>>8)&0xFF)*w1  + ((c2c>>8)&0xFF)*w2;
            float b = (c0c&0xFF)*w0        + (c1c&0xFF)*w1        + (c2c&0xFF)*w2;

            if (useTex) {
                /* perspective-correct via rhw */
                float rhw0=v0->rhw, rhw1=v1->rhw, rhw2=v2->rhw;
                float q = rhw0*w0 + rhw1*w1 + rhw2*w2;
                if (q == 0.0f) q = 1e-6f;
                float tu = (v0->tu*rhw0*w0 + v1->tu*rhw1*w1 + v2->tu*rhw2*w2) / q;
                float tv = (v0->tv*rhw0*w0 + v1->tv*rhw1*w1 + v2->tv*rhw2*w2) / q;
                /* bilinear sample with wrap/clamp */
                float u = tu * tex->width - 0.5f;
                float v = tv * tex->height - 0.5f;
                int x0i = (int)floorf(u); int y0i = (int)floorf(v);
                float fx = u - (float)x0i; float fy = v - (float)y0i;
                int x1i = x0i + 1; int y1i = y0i + 1;
                int tw = tex->width, th = tex->height;
                uint32_t addrU = g_tssAddressU;
                uint32_t addrV = g_tssAddressV;
                if (addrU == 3 /* CLAMP */) {
                    if (x0i < 0) x0i = 0; if (x0i >= tw) x0i = tw-1;
                    if (x1i < 0) x1i = 0; if (x1i >= tw) x1i = tw-1;
                } else { /* WRAP */
                    x0i %= tw; if (x0i < 0) x0i += tw;
                    x1i %= tw; if (x1i < 0) x1i += tw;
                }
                if (addrV == 3 /* CLAMP */) {
                    if (y0i < 0) y0i = 0; if (y0i >= th) y0i = th-1;
                    if (y1i < 0) y1i = 0; if (y1i >= th) y1i = th-1;
                } else { /* WRAP */
                    y0i %= th; if (y0i < 0) y0i += th;
                    y1i %= th; if (y1i < 0) y1i += th;
                }
                uint16_t t00 = ((uint16_t*)((uint8_t*)tex->pixels + y0i*tex->pitch))[x0i];
                uint16_t t10 = ((uint16_t*)((uint8_t*)tex->pixels + y0i*tex->pitch))[x1i];
                uint16_t t01 = ((uint16_t*)((uint8_t*)tex->pixels + y1i*tex->pitch))[x0i];
                uint16_t t11 = ((uint16_t*)((uint8_t*)tex->pixels + y1i*tex->pitch))[x1i];
                /* color key: if any sample is keyed, use nearest to avoid bleeding */
                if (tex->has_colorkey && !port_no_colorkey()) {
                    uint32_t keyLow = tex->colorkey.dwColorSpaceLowValue;
                    uint32_t keyHigh = tex->colorkey.dwColorSpaceHighValue;
                    uint16_t nearest = ((fx+fy) < 1.0f) ? t00 : t11;
                    if ((uint32_t)t00 >= keyLow && (uint32_t)t00 <= keyHigh) { keyed++; continue; }
                    if ((uint32_t)t10 >= keyLow && (uint32_t)t10 <= keyHigh) { keyed++; continue; }
                    if ((uint32_t)t01 >= keyLow && (uint32_t)t01 <= keyHigh) { keyed++; continue; }
                    if ((uint32_t)t11 >= keyLow && (uint32_t)t11 <= keyHigh) { keyed++; continue; }
                    (void)nearest;
                }

                uint8_t r00,g00,b00,a00, r10,g10,b10,a10, r01,g01,b01,a01, r11,g11,b11,a11;
                decode_texel_16(tex,t00,&r00,&g00,&b00,&a00);
                decode_texel_16(tex,t10,&r10,&g10,&b10,&a10);
                decode_texel_16(tex,t01,&r01,&g01,&b01,&a01);
                decode_texel_16(tex,t11,&r11,&g11,&b11,&a11);
                float w00=(1.0f-fx)*(1.0f-fy), w10=fx*(1.0f-fy), w01=(1.0f-fx)*fy, w11=fx*fy;
                uint8_t tr = (uint8_t)(r00*w00 + r10*w10 + r01*w01 + r11*w11);
                uint8_t tg = (uint8_t)(g00*w00 + g10*w10 + g01*w01 + g11*w11);
                uint8_t tb = (uint8_t)(b00*w00 + b10*w10 + b01*w01 + b11*w11);
                uint8_t ta = (uint8_t)(a00*w00 + a10*w10 + a01*w01 + a11*w11);
                /* MODULATE */
                r = r * tr / 255.0f; g = g * tg / 255.0f; b = b * tb / 255.0f;
                a = a * ta / 255.0f;
            }

            if (r<0) r=0; if (r>255) r=255;
            if (g<0) g=0; if (g>255) g=255;
            if (b<0) b=0; if (b>255) b=255;
            if (a<0) a=0; if (a>255) a=255;

            /* Skip fully transparent texels (common for sprite sheets / composition). */
            if (useTex && (tex->fmt.dwFlags & DDPF_ALPHAPIXELS) && (uint8_t)a == 0)
                continue;


            if (alphaTest) {
                int pass = 1;
                uint8_t ref = (uint8_t)alphaRef;
                uint8_t av = (uint8_t)a;
                switch (alphaFunc) {
                    case 1: pass = 0; break; /* NEVER */
                    case 2: pass = av < ref; break;
                    case 3: pass = av == ref; break;
                    case 4: pass = av <= ref; break;
                    case 5: pass = av > ref; break;
                    case 6: pass = av != ref; break;
                    case 7: pass = av >= ref; break;
                    case 8: pass = 1; break; /* ALWAYS */
                    default: pass = av >= ref; break;
                }
                if (!pass) continue;
            }

            uint16_t* dstp = (uint16_t*)((uint8_t*)dst->pixels + py*dst->pitch) + px;
            if (alphaBlend) {
                uint8_t dr,dg,db; decode_565(*dstp,&dr,&dg,&db);
                float af = a/255.0f;
                float sa=af, da=1.0f-af;
                /* D3DBLEND: 1=ZERO 2=ONE 3=SRCCOLOR 4=INVSRCCOLOR 5=SRCALPHA 6=INVSRCALPHA */
                if (srcBlend == 1) sa = 0.0f;
                else if (srcBlend == 2) sa = 1.0f;
                else if (srcBlend == 5) sa = af;
                else if (srcBlend == 6) sa = 1.0f-af;
                if (dstBlend == 1) da = 0.0f;
                else if (dstBlend == 2) da = 1.0f;
                else if (dstBlend == 5) da = af;
                else if (dstBlend == 6) da = 1.0f-af;
                r = r*sa + dr*da;
                g = g*sa + dg*da;
                b = b*sa + db*da;
            }
            *dstp = rgba_to_565((uint8_t)r,(uint8_t)g,(uint8_t)b);
            if (zWrite && dst->zbuf) dst->zbuf[zi] = z;
            written++;
        }
    }
    g_lastTriDrawn = drawn; g_lastTriKeyed = keyed; g_lastTriWritten = written;
    static int tlog = 0;
}

static HRESULT __stdcall dev_DrawIndexedPrimitive(IDirect3DDevice3* This, D3DPRIMITIVETYPE d3dptPrimitiveType, DWORD dwVertexTypeDesc, LPVOID lpvVertices, DWORD dwVertexCount, LPWORD lpwIndices, DWORD dwIndexCount, DWORD dwFlags)
{
    (void)dwVertexTypeDesc; (void)dwFlags;
    FakeDevice* d = (FakeDevice*)This;
    const D3DTLVERTEX* verts = (const D3DTLVERTEX*)lpvVertices;
    if (!verts || !lpwIndices || dwIndexCount < 3) return 0;
    g_drawCountThisFrame++;

    /* GPU path */
    if (g_useVkDraw && !g_vkFrameActive && d->target) {
        g_vkFrameActive = port_gpu_begin_frame(d->target->width, d->target->height, 0xFF000000u) ? 1 : 0;
    }
    if (g_useVkDraw && g_vkFrameActive) {
        uint32_t texId = 0;
        if (d->texture) texId = surface_to_vk_tex(d->texture);
        int alphaBlend = d->renderState[27] ? 1 : 0; /* ALPHABLENDENABLE */
        if (d3dptPrimitiveType == 4 /* TRIANGLELIST */) {
            port_gpu_draw_indexed_tl(verts, (int)dwVertexCount, lpwIndices, (int)dwIndexCount, texId, alphaBlend);
        } else if (d3dptPrimitiveType == 3 /* TRIANGLESTRIP */) {
            uint16_t tmp[8192]; int n=0;
            for (DWORD i = 0; i + 2 < dwIndexCount && n+3 <= 8192; i++) {
                uint16_t i0=lpwIndices[i], i1=lpwIndices[i+1], i2=lpwIndices[i+2];
                if (i&1) { tmp[n++]=i1; tmp[n++]=i0; tmp[n++]=i2; }
                else { tmp[n++]=i0; tmp[n++]=i1; tmp[n++]=i2; }
            }
            if (n>0) port_gpu_draw_indexed_tl(verts, (int)dwVertexCount, tmp, n, texId, alphaBlend);
        } else if (d3dptPrimitiveType == 2 /* TRIANGLEFAN */) {
            uint16_t tmp[8192]; int n=0; uint16_t i0=lpwIndices[0];
            for (DWORD i = 1; i + 1 < dwIndexCount && n+3 <= 8192; i++) {
                tmp[n++]=i0; tmp[n++]=lpwIndices[i]; tmp[n++]=lpwIndices[i+1];
            }
            if (n>0) port_gpu_draw_indexed_tl(verts, (int)dwVertexCount, tmp, n, texId, alphaBlend);
        } else {
            /* fallback to cpu path below */
            goto cpu_path;
        }
        return 0;
    }
cpu_path:
    int totalWritten=0,totalDrawn=0,totalKeyed=0;
    if (d3dptPrimitiveType == 4 /* TRIANGLELIST */) {
        for (DWORD i = 0; i + 2 < dwIndexCount; i += 3) {
            WORD i0=lpwIndices[i], i1=lpwIndices[i+1], i2=lpwIndices[i+2];
            if (i0>=dwVertexCount||i1>=dwVertexCount||i2>=dwVertexCount) continue;
            draw_tl_triangle(d, &verts[i0], &verts[i1], &verts[i2]); totalWritten+=g_lastTriWritten; totalDrawn+=g_lastTriDrawn; totalKeyed+=g_lastTriKeyed;
        }
    } else if (d3dptPrimitiveType == 3 /* TRIANGLESTRIP */) {
        for (DWORD i = 0; i + 2 < dwIndexCount; i++) {
            WORD i0=lpwIndices[i], i1=lpwIndices[i+1], i2=lpwIndices[i+2];
            if (i0>=dwVertexCount||i1>=dwVertexCount||i2>=dwVertexCount) continue;
            if (i & 1) draw_tl_triangle(d, &verts[i1], &verts[i0], &verts[i2]);
            else draw_tl_triangle(d, &verts[i0], &verts[i1], &verts[i2]);
            totalWritten+=g_lastTriWritten; totalDrawn+=g_lastTriDrawn; totalKeyed+=g_lastTriKeyed;
        }
    } else if (d3dptPrimitiveType == 2 /* TRIANGLEFAN */) {
        WORD i0 = lpwIndices[0];
        if (i0 >= dwVertexCount) return 0;
        for (DWORD i = 1; i + 1 < dwIndexCount; i++) {
            WORD i1=lpwIndices[i], i2=lpwIndices[i+1];
            if (i1>=dwVertexCount||i2>=dwVertexCount) continue;
            draw_tl_triangle(d, &verts[i0], &verts[i1], &verts[i2]); totalWritten+=g_lastTriWritten; totalDrawn+=g_lastTriDrawn; totalKeyed+=g_lastTriKeyed;
        }
    }
    if (dwVertexCount <= 6 && ((g_flipCount >= 1 && g_flipCount <= 5) || (g_flipCount >= 118 && g_flipCount <= 122))) {
    }
    return 0;
}
static HRESULT __stdcall dev_DrawPrimitive(IDirect3DDevice3* This, D3DPRIMITIVETYPE dptPrimitiveType, DWORD dwVertexTypeDesc, LPVOID lpvVertices, DWORD dwVertexCount, DWORD dwFlags)
{
    (void)dwVertexTypeDesc; (void)dwFlags;
    FakeDevice* d = (FakeDevice*)This;
    const D3DTLVERTEX* verts = (const D3DTLVERTEX*)lpvVertices;
    if (!verts || dwVertexCount < 3) return 0;
    g_drawCountThisFrame++;

    if (g_useVkDraw && !g_vkFrameActive && d->target) {
        g_vkFrameActive = port_gpu_begin_frame(d->target->width, d->target->height, 0xFF000000u) ? 1 : 0;
    }
    if (g_useVkDraw && g_vkFrameActive) {
        uint32_t texId = 0;
        if (d->texture) texId = surface_to_vk_tex(d->texture);
        int alphaBlend = d->renderState[27] ? 1 : 0;
        unsigned count = dwVertexCount < 4096 ? dwVertexCount : 4096;
        if (dptPrimitiveType == 4 /* TRIANGLELIST */) {
            uint16_t idx[4096]; for (unsigned i=0;i<count;i++) idx[i]=(uint16_t)i;
            port_gpu_draw_indexed_tl(verts, (int)count, idx, (int)count, texId, alphaBlend);
        } else if (dptPrimitiveType == 3 /* STRIP */) {
            uint16_t tmp[8192]; int n=0;
            for (unsigned i=0;i+2<count && n+3<=8192;i++) {
                uint16_t i0=i,i1=i+1,i2=i+2;
                if (i&1) { tmp[n++]=i1; tmp[n++]=i0; tmp[n++]=i2; }
                else { tmp[n++]=i0; tmp[n++]=i1; tmp[n++]=i2; }
            }
            if (n>0) port_gpu_draw_indexed_tl(verts, (int)count, tmp, n, texId, alphaBlend);
        } else if (dptPrimitiveType == 2 /* FAN */) {
            uint16_t tmp[8192]; int n=0;
            for (unsigned i=1;i+1<count && n+3<=8192;i++) { tmp[n++]=0; tmp[n++]=(uint16_t)i; tmp[n++]=(uint16_t)(i+1); }
            if (n>0) port_gpu_draw_indexed_tl(verts, (int)count, tmp, n, texId, alphaBlend);
        }
        return 0;
    }

    /* CPU fallback */
cpu_path2:;
    uint16_t idx[4096];
    unsigned count = dwVertexCount < 4096 ? dwVertexCount : 4096;
    for (unsigned i=0;i<count;i++) idx[i]=(uint16_t)i;
    if (dptPrimitiveType == 4) {
        for (unsigned i=0;i+2<count;i+=3) draw_tl_triangle(d,&verts[idx[i]],&verts[idx[i+1]],&verts[idx[i+2]]);
    } else if (dptPrimitiveType == 3) {
        for (unsigned i=0;i+2<count;i++) { if(i&1) draw_tl_triangle(d,&verts[idx[i+1]],&verts[idx[i]],&verts[idx[i+2]]); else draw_tl_triangle(d,&verts[idx[i]],&verts[idx[i+1]],&verts[idx[i+2]]); }
    } else if (dptPrimitiveType == 2) {
        for (unsigned i=1;i+1<count;i++) draw_tl_triangle(d,&verts[idx[0]],&verts[idx[i]],&verts[idx[i+1]]);
    }
    return 0;
}
static HRESULT __stdcall dev_EnumTextureFormats(IDirect3DDevice3* This, LPD3DENUMPIXELFORMATSCALLBACK lpd3dEnumPixelProc, LPVOID lpArg)
{
    /* report common 16-bit and 32-bit formats */
    DDPIXELFORMAT fmt; memset(&fmt,0,sizeof(fmt)); fmt.dwSize = sizeof(fmt);
    fmt.dwFlags = DDPF_RGB; fmt.dwRGBBitCount = 16; fmt.dwRBitMask=0xF800; fmt.dwGBitMask=0x07E0; fmt.dwBBitMask=0x001F;
    if (lpd3dEnumPixelProc) lpd3dEnumPixelProc(&fmt, lpArg);
    memset(&fmt,0,sizeof(fmt)); fmt.dwSize=sizeof(fmt); fmt.dwFlags=DDPF_RGB|DDPF_ALPHAPIXELS; fmt.dwRGBBitCount=16; fmt.dwRBitMask=0x7C00; fmt.dwGBitMask=0x03E0; fmt.dwBBitMask=0x001F; fmt.dwRGBAlphaBitMask=0x8000;
    if (lpd3dEnumPixelProc) lpd3dEnumPixelProc(&fmt, lpArg);
    memset(&fmt,0,sizeof(fmt)); fmt.dwSize=sizeof(fmt); fmt.dwFlags=DDPF_RGB|DDPF_ALPHAPIXELS; fmt.dwRGBBitCount=16; fmt.dwRBitMask=0x0F00; fmt.dwGBitMask=0x00F0; fmt.dwBBitMask=0x000F; fmt.dwRGBAlphaBitMask=0xF000;
    if (lpd3dEnumPixelProc) lpd3dEnumPixelProc(&fmt, lpArg);
    return 0;
}
static HRESULT __stdcall dev_GetCaps(IDirect3DDevice3* This, LPD3DDEVICEDESC lpD3DHWDevDesc, LPD3DDEVICEDESC lpD3DHELDevDesc)
{
    (void)This;
    if (lpD3DHWDevDesc) {
        DWORD sz = lpD3DHWDevDesc->dwSize ? lpD3DHWDevDesc->dwSize : sizeof(*lpD3DHWDevDesc);
        if (sz > sizeof(*lpD3DHWDevDesc)) sz = sizeof(*lpD3DHWDevDesc);
        memset(lpD3DHWDevDesc,0,sz); lpD3DHWDevDesc->dwSize=sz;
        lpD3DHWDevDesc->dwFlags=0x1|0x4;
        lpD3DHWDevDesc->dcmColorModel = 1;
        lpD3DHWDevDesc->dwDeviceRenderBitDepth = 0x400;
        lpD3DHWDevDesc->dwDeviceZBufferBitDepth = 0x400;
        lpD3DHWDevDesc->dwMaxTextureRepeat = 1024; lpD3DHWDevDesc->dwMaxTextureAspectRatio = 1024;
        lpD3DHWDevDesc->dpcTriCaps.dwSize = sizeof(D3DPRIMCAPS);
        lpD3DHWDevDesc->dpcTriCaps.dwShadeCaps = D3DPSHADECAPS_COLORGOURAUDRGB|D3DPSHADECAPS_ALPHAFLATBLEND|D3DPSHADECAPS_ALPHAGOURAUDBLEND;
        lpD3DHWDevDesc->dpcTriCaps.dwTextureCaps = D3DPTEXTURECAPS_PERSPECTIVE|D3DPTEXTURECAPS_ALPHA;
        lpD3DHWDevDesc->dpcTriCaps.dwTextureFilterCaps = 0x3;
        lpD3DHWDevDesc->dpcTriCaps.dwTextureBlendCaps = D3DPTBLENDCAPS_MODULATE|D3DPTBLENDCAPS_MODULATEALPHA|D3DPTBLENDCAPS_COPY;
        lpD3DHWDevDesc->dpcTriCaps.dwTextureAddressCaps = 0x5;
        lpD3DHWDevDesc->dpcTriCaps.dwSrcBlendCaps = 0xFFFFFFFF;
        lpD3DHWDevDesc->dpcTriCaps.dwDestBlendCaps = 0xFFFFFFFF;
        lpD3DHWDevDesc->dpcTriCaps.dwZCmpCaps = 0xFF;
        lpD3DHWDevDesc->dpcTriCaps.dwRasterCaps = 0x10;
    }
    if (lpD3DHELDevDesc) {
        DWORD sz = lpD3DHELDevDesc->dwSize ? lpD3DHELDevDesc->dwSize : sizeof(*lpD3DHELDevDesc);
        if (sz > sizeof(*lpD3DHELDevDesc)) sz = sizeof(*lpD3DHELDevDesc);
        memset(lpD3DHELDevDesc,0,sz); lpD3DHELDevDesc->dwSize=sz;
    }
    return 0;
}
static HRESULT __stdcall dev_SetLightState(IDirect3DDevice3* This, D3DLIGHTSTATETYPE dwLightStateType, DWORD dwLightState) { (void)This; (void)dwLightStateType; (void)dwLightState; return 0; }

typedef struct FakeViewport {
    IDirect3DViewport3 iface;
    IDirect3DViewport3Vtbl* vtbl;
} FakeViewport;
static HRESULT __stdcall vp_QueryInterface(IDirect3DViewport3* This, GUID* riid, void** ppv) { (void)riid; if(ppv)*ppv=This; return 0; }
static ULONG __stdcall vp_AddRef(IDirect3DViewport3* This){(void)This; return 1;}
static ULONG __stdcall vp_Release(IDirect3DViewport3* This){(void)This; return 0;}
static HRESULT __stdcall vp_Initialize(IDirect3DViewport3* This, LPDIRECT3D lpDirect3D) { (void)This; (void)lpDirect3D; return 0; }
static HRESULT __stdcall vp_GetViewport(IDirect3DViewport3* This, LPD3DVIEWPORT lpData) { (void)This; if(lpData){ DWORD sz=lpData->dwSize?lpData->dwSize:sizeof(*lpData); if(sz>sizeof(*lpData)) sz=sizeof(*lpData); memset(lpData,0,sz); lpData->dwSize=sz; } return 0; }
static HRESULT __stdcall vp_SetViewport(IDirect3DViewport3* This, LPD3DVIEWPORT lpData) { (void)This; (void)lpData; return 0; }
static HRESULT __stdcall vp_GetViewport2(IDirect3DViewport3* This, LPD3DVIEWPORT2 lpData) { (void)This; if(lpData){ DWORD sz=lpData->dwSize?lpData->dwSize:sizeof(*lpData); if(sz>sizeof(*lpData)) sz=sizeof(*lpData); memset(lpData,0,sz); lpData->dwSize=sz; } return 0; }
static HRESULT __stdcall vp_SetViewport2(IDirect3DViewport3* This, LPD3DVIEWPORT2 lpData) { (void)This; (void)lpData; return 0; }
static IDirect3DViewport3Vtbl g_vpVtbl;
static FakeViewport g_viewport;

static HRESULT __stdcall dev_AddViewport(IDirect3DDevice3* This, IDirect3DViewport3* lpDirect3DViewport) { (void)This; (void)lpDirect3DViewport; return 0; }
static HRESULT __stdcall dev_DeleteViewport(IDirect3DDevice3* This, IDirect3DViewport3* lpDirect3DViewport) { (void)This; (void)lpDirect3DViewport; return 0; }
static HRESULT __stdcall dev_NextViewport(IDirect3DDevice3* This, IDirect3DViewport3* lpDirect3DViewport, IDirect3DViewport3** lplpAnotherViewport, DWORD dwFlags) { (void)This; (void)lpDirect3DViewport; (void)lplpAnotherViewport; (void)dwFlags; return 0; }
static HRESULT __stdcall dev_SetCurrentViewport(IDirect3DDevice3* This, IDirect3DViewport3* lpd3dViewport) { (void)This; (void)lpd3dViewport; return 0; }
static HRESULT __stdcall dev_GetCurrentViewport(IDirect3DDevice3* This, IDirect3DViewport3** lplpd3dViewport) { if(lplpd3dViewport) *lplpd3dViewport = &g_viewport.iface; (void)This; return 0; }

static IDirect3DDevice3Vtbl g_devVtbl;
static FakeDevice g_device;

static void init_device(void)
{
    static int inited=0; if (inited) return; inited=1;
    memset(&g_devVtbl,0,sizeof(g_devVtbl));
    fill_noop(&g_devVtbl,sizeof(g_devVtbl));
    g_devVtbl.QueryInterface=(void*)dev_QueryInterface;
    g_devVtbl.AddRef=(void*)dev_AddRef;
    g_devVtbl.Release=(void*)dev_Release;
    g_devVtbl.BeginScene=(void*)dev_BeginScene;
    g_devVtbl.EndScene=(void*)dev_EndScene;
    g_devVtbl.SetRenderState=(void*)dev_SetRenderState;
    g_devVtbl.GetRenderState=(void*)dev_GetRenderState;
    g_devVtbl.SetTexture=(void*)dev_SetTexture;
    g_devVtbl.SetTextureStageState=(void*)dev_SetTextureStageState;
    g_devVtbl.SetTransform=(void*)dev_SetTransform;
    g_devVtbl.DrawIndexedPrimitive=(void*)dev_DrawIndexedPrimitive;
    g_devVtbl.DrawPrimitive=(void*)dev_DrawPrimitive;
    g_devVtbl.EnumTextureFormats=(void*)dev_EnumTextureFormats;
    g_devVtbl.GetCaps=(void*)dev_GetCaps;
    g_devVtbl.SetLightState=(void*)dev_SetLightState;
    g_devVtbl.AddViewport=(void*)dev_AddViewport;
    g_devVtbl.DeleteViewport=(void*)dev_DeleteViewport;
    g_devVtbl.NextViewport=(void*)dev_NextViewport;
    g_devVtbl.SetCurrentViewport=(void*)dev_SetCurrentViewport;
    g_devVtbl.GetCurrentViewport=(void*)dev_GetCurrentViewport;

    memset(&g_device,0,sizeof(g_device));
    g_device.iface.lpVtbl = &g_devVtbl;
    g_device.vtbl = &g_devVtbl;
    g_device.texture = NULL;
    g_device.tssAddressU = 1; /* D3DTADDRESS_WRAP */
    g_device.tssAddressV = 1; /* D3DTADDRESS_WRAP */

    memset(&g_vpVtbl,0,sizeof(g_vpVtbl));
    fill_noop(&g_vpVtbl,sizeof(g_vpVtbl));
    g_vpVtbl.QueryInterface=(void*)vp_QueryInterface;
    g_vpVtbl.AddRef=(void*)vp_AddRef;
    g_vpVtbl.Release=(void*)vp_Release;
    g_vpVtbl.Initialize=(void*)vp_Initialize;
    g_vpVtbl.GetViewport=(void*)vp_GetViewport;
    g_vpVtbl.SetViewport=(void*)vp_SetViewport;
    g_vpVtbl.GetViewport2=(void*)vp_GetViewport2;
    g_vpVtbl.SetViewport2=(void*)vp_SetViewport2;
    memset(&g_viewport,0,sizeof(g_viewport));
    g_viewport.iface.lpVtbl = &g_vpVtbl;
    g_viewport.vtbl = &g_vpVtbl;
}


#ifndef DDCAPS_BLT
#define DDCAPS_BLT 0x00000040
#endif
#ifndef DDCAPS_BLTSTRETCH
#define DDCAPS_BLTSTRETCH 0x00040000
#endif
#ifndef DDCAPS_3D
#define DDCAPS_3D 0x00000001
#endif

/* ---- D3D3 ---- */
static HRESULT __stdcall d3d_QueryInterface(IDirect3D3* This, GUID* riid, void** ppvObject) { (void)riid; if(ppvObject)*ppvObject=This; return 0; }
static ULONG __stdcall d3d_AddRef(IDirect3D3* This){(void)This; return 1;}
static ULONG __stdcall d3d_Release(IDirect3D3* This){(void)This; return 0;}
static HRESULT __stdcall d3d_EnumDevices(IDirect3D3* This, LPD3DENUMDEVICESCALLBACK lpEnumDevicesCallback, LPVOID lpUserArg)
{
    (void)This;
    /* Minimal HAL software-ish device */
    static char name[] = "Port HAL";
    static char desc[] = "SWE1R Port HAL";
    D3DDEVICEDESC hal; memset(&hal,0,sizeof(hal)); hal.dwSize=sizeof(hal); hal.dwFlags = 0x1|0x4; /* D3DDD_DEVCAPS|D3DDD_TRICAPS */
    hal.dcmColorModel = 1; hal.dwDeviceRenderBitDepth = 0x00000400|0x00000100; hal.dwDeviceZBufferBitDepth = 0x00000400;
    hal.dpcTriCaps.dwSize=sizeof(D3DPRIMCAPS);
    hal.dpcTriCaps.dwShadeCaps = D3DPSHADECAPS_COLORGOURAUDRGB|D3DPSHADECAPS_ALPHAFLATBLEND|D3DPSHADECAPS_ALPHAGOURAUDBLEND;
    hal.dpcTriCaps.dwTextureCaps = D3DPTEXTURECAPS_PERSPECTIVE|D3DPTEXTURECAPS_ALPHA;
    hal.dpcTriCaps.dwTextureFilterCaps = 0x00000002|0x00000001;
    hal.dpcTriCaps.dwTextureBlendCaps = D3DPTBLENDCAPS_MODULATE|D3DPTBLENDCAPS_MODULATEALPHA|D3DPTBLENDCAPS_COPY;
    hal.dpcTriCaps.dwTextureAddressCaps = 0x00000001|0x00000004;
    hal.dpcTriCaps.dwSrcBlendCaps = 0xFFFFFFFF; hal.dpcTriCaps.dwDestBlendCaps = 0xFFFFFFFF;
    hal.dpcTriCaps.dwZCmpCaps = 0xFFFFFFFF; hal.dpcTriCaps.dwRasterCaps = 0x00000010;
    if (lpEnumDevicesCallback) lpEnumDevicesCallback((GUID*)&IID_IDirect3DHALDevice, desc, name, &hal, &hal, lpUserArg);
    return 0;
}
static HRESULT __stdcall d3d_EnumZBufferFormats(IDirect3D3* This, IID* riidDevice, LPD3DENUMPIXELFORMATSCALLBACK lpEnumCallback, LPVOID lpContext)
{
    (void)This; (void)riidDevice;
    DDPIXELFORMAT fmt; memset(&fmt,0,sizeof(fmt)); fmt.dwSize=sizeof(fmt); fmt.dwFlags=DDPF_ZBUFFER; fmt.dwZBufferBitDepth=16; fmt.dwZBitMask=0xFFFF;
    if (lpEnumCallback) lpEnumCallback(&fmt, lpContext);
    return 0;
}
static HRESULT __stdcall d3d_CreateDevice(IDirect3D3* This, GUID* rclsid, LPDIRECTDRAWSURFACE4 lpDDS, LPDIRECT3DDEVICE3* lplpD3DDevice, IUnknown* pUnkOuter)
{
    (void)This; (void)rclsid; (void)pUnkOuter;
    init_device();
    g_device.target = (FakeSurface*)lpDDS;
    if (lplpD3DDevice) *lplpD3DDevice = &g_device.iface;
    return 0;
}
static HRESULT __stdcall d3d_CreateViewport(IDirect3D3* This, IDirect3DViewport3** lplpD3DViewport, IUnknown* pUnkOuter)
{
    (void)This; (void)pUnkOuter; init_device();
    if (lplpD3DViewport) *lplpD3DViewport = &g_viewport.iface;
    return 0;
}
static HRESULT __stdcall d3d_FindDevice(IDirect3D3* This, LPD3DFINDDEVICESEARCH lpD3DFDS, LPD3DFINDDEVICERESULT lpD3DFDR) { (void)This; (void)lpD3DFDS; (void)lpD3DFDR; return 0; }

static IDirect3D3Vtbl g_d3dVtbl;
static void init_d3dvtbl(void)
{
    static int inited=0; if(inited) return; inited=1;
    memset(&g_d3dVtbl,0,sizeof(g_d3dVtbl));
    fill_noop(&g_d3dVtbl, sizeof(g_d3dVtbl));
    g_d3dVtbl.QueryInterface=(void*)d3d_QueryInterface; g_d3dVtbl.AddRef=(void*)d3d_AddRef; g_d3dVtbl.Release=(void*)d3d_Release;
    g_d3dVtbl.EnumDevices=(void*)d3d_EnumDevices; g_d3dVtbl.CreateDevice=(void*)d3d_CreateDevice;
    g_d3dVtbl.EnumZBufferFormats=(void*)d3d_EnumZBufferFormats; g_d3dVtbl.CreateViewport=(void*)d3d_CreateViewport;
    g_d3dVtbl.FindDevice=(void*)d3d_FindDevice;
}

/* ---- DD4 ---- */
static IDirectDraw4Vtbl g_ddVtbl;
static IDirectDrawVtbl g_dd1Vtbl;
static FakeDD g_dd;
static HRESULT __stdcall dd_QueryInterface(IDirectDraw4* This, GUID* riid, void** ppvObject)
{
    FakeDD* dd = (FakeDD*)This;
    if (!ppvObject) return E_POINTER;
    if (riid && (memcmp(riid, &IID_IDirect3D3, sizeof(GUID)) == 0 || riid->Data1 == IID_IDirect3D3.Data1)) {
        init_d3dvtbl(); dd->d3dIface.lpVtbl = &g_d3dVtbl; *ppvObject = &dd->d3dIface; return 0;
    }
    if (riid && (riid->Data1 == IID_IDirectDraw4.Data1)) {
        dd->iface.lpVtbl = &g_ddVtbl; *ppvObject = &dd->iface; return 0;
    }
    *ppvObject = This; return 0;
}
static ULONG __stdcall dd_AddRef(IDirectDraw4* This){ (void)This; return 1; }
static ULONG __stdcall dd_Release(IDirectDraw4* This){ (void)This; return 0; }
static HRESULT __stdcall dd_SetCooperativeLevel(IDirectDraw4* This, HWND hWnd, DWORD dwFlags) { (void)This; (void)hWnd; (void)dwFlags;  return 0; }
static HRESULT __stdcall dd_SetDisplayMode(IDirectDraw4* This, DWORD dwWidth, DWORD dwHeight, DWORD dwBPP, DWORD dwRefreshRate, DWORD dwFlags)
{ (void)This; (void)dwRefreshRate; (void)dwFlags; Port_SetWindowSize((int)dwWidth,(int)dwHeight); (void)dwBPP; return 0; }
static HRESULT __stdcall dd_RestoreDisplayMode(IDirectDraw4* This) { (void)This; return 0; }
static HRESULT __stdcall dd_GetCaps(IDirectDraw4* This, LPDDCAPS lpDDDriverCaps, LPDDCAPS lpDDHELCaps)
{
    (void)This;
    if (lpDDDriverCaps) {
        DWORD sz = lpDDDriverCaps->dwSize ? lpDDDriverCaps->dwSize : sizeof(*lpDDDriverCaps);
        if (sz > sizeof(*lpDDDriverCaps)) sz = sizeof(*lpDDDriverCaps);
        memset(lpDDDriverCaps, 0, sz);
        lpDDDriverCaps->dwSize = sz;
        lpDDDriverCaps->dwCaps = DDCAPS_BLT|DDCAPS_BLTSTRETCH|DDCAPS_3D;
        lpDDDriverCaps->dwCaps2 = 0x00000001;
        lpDDDriverCaps->dwVidMemTotal = 64*1024*1024;
        lpDDDriverCaps->dwVidMemFree = 64*1024*1024;
    }
    if (lpDDHELCaps) {
        DWORD sz = lpDDHELCaps->dwSize ? lpDDHELCaps->dwSize : sizeof(*lpDDHELCaps);
        if (sz > sizeof(*lpDDHELCaps)) sz = sizeof(*lpDDHELCaps);
        memset(lpDDHELCaps, 0, sz);
        lpDDHELCaps->dwSize = sz;
    }
    return 0;
}
static HRESULT __stdcall dd_EnumDisplayModes(IDirectDraw4* This, DWORD dwFlags, LPDDSURFACEDESC2 lpDDSurfaceDesc, LPVOID lpContext, LPDDENUMMODESCALLBACK2 lpEnumModesCallback)
{
    (void)This; (void)dwFlags; (void)lpDDSurfaceDesc;
    DDSURFACEDESC2 d; memset(&d,0,sizeof(d)); d.dwSize=sizeof(d);
    d.dwFlags = DDSD_WIDTH|DDSD_HEIGHT|DDSD_PIXELFORMAT;
    struct { int w,h; } modes[] = {{640,480},{800,600},{1024,768},{1280,720}};
    for (int i=0;i<4;i++) {
        d.dwWidth=modes[i].w; d.dwHeight=modes[i].h;
        d.ddpfPixelFormat.dwSize=sizeof(DDPIXELFORMAT);
        d.ddpfPixelFormat.dwFlags=DDPF_RGB; d.ddpfPixelFormat.dwRGBBitCount=16;
        d.ddpfPixelFormat.dwRBitMask=0xF800; d.ddpfPixelFormat.dwGBitMask=0x07E0; d.ddpfPixelFormat.dwBBitMask=0x001F;
        if (lpEnumModesCallback) lpEnumModesCallback(&d, lpContext);
    }
    return 0;
}
static HRESULT __stdcall dd_GetAvailableVidMem(IDirectDraw4* This, LPDDSCAPS2 lpDDSCaps, LPDWORD lpdwTotal, LPDWORD lpdwFree)
{ (void)This; (void)lpDDSCaps; if(lpdwTotal)*lpdwTotal=64*1024*1024; if(lpdwFree)*lpdwFree=64*1024*1024; return 0; }
static HRESULT __stdcall dd_GetDeviceIdentifier(IDirectDraw4* This, LPDDDEVICEIDENTIFIER lpdddi, DWORD dwFlags)
{
    (void)This; (void)dwFlags;
    if(lpdddi){
        /* DDDEVICEIDENTIFIER has no dwSize field; use our struct size but be conservative */
        memset(lpdddi,0,sizeof(*lpdddi));
        strncpy(lpdddi->szDescription,"Port Renderer", sizeof(lpdddi->szDescription)-1);
        strncpy(lpdddi->szDriver,"port", sizeof(lpdddi->szDriver)-1);
    }
    return 0;
}
static HRESULT __stdcall dd_CreateClipper(IDirectDraw4* This, DWORD dwFlags, LPDIRECTDRAWCLIPPER* lplpDDClipper, IUnknown* pUnkOuter)
{ (void)This; (void)dwFlags; (void)pUnkOuter; if(lplpDDClipper) *lplpDDClipper = (LPDIRECTDRAWCLIPPER)(uintptr_t)1; return 0; }
static HRESULT __stdcall dd_CreatePalette(IDirectDraw4* This, DWORD dwFlags, LPPALETTEENTRY lpColorTable, LPDIRECTDRAWPALETTE* lplpDDPalette, IUnknown* pUnkOuter)
{ (void)This; (void)dwFlags; (void)lpColorTable; (void)pUnkOuter; if(lplpDDPalette)*lplpDDPalette=(LPDIRECTDRAWPALETTE)(uintptr_t)1; return 0; }

static HRESULT __stdcall dd_CreateSurface(IDirectDraw4* This, LPDDSURFACEDESC2 lpDDSurfaceDesc, LPDIRECTDRAWSURFACE4* lplpDDSurface, IUnknown* pUnkOuter)
{
    (void)pUnkOuter;
    FakeDD* dd = (FakeDD*)This;
    init_surface_vtbl();
    int w = (lpDDSurfaceDesc && (lpDDSurfaceDesc->dwFlags & DDSD_WIDTH)) ? (int)lpDDSurfaceDesc->dwWidth : Port_GetWindowWidth();
    int h = (lpDDSurfaceDesc && (lpDDSurfaceDesc->dwFlags & DDSD_HEIGHT)) ? (int)lpDDSurfaceDesc->dwHeight : Port_GetWindowHeight();
    int bpp = 16;
    uint32_t caps = lpDDSurfaceDesc ? lpDDSurfaceDesc->ddsCaps.dwCaps : 0;
    if (caps & DDSCAPS_ZBUFFER) {
        bpp = (lpDDSurfaceDesc && (lpDDSurfaceDesc->dwFlags & DDSD_ZBUFFERBITDEPTH)) ? (int)lpDDSurfaceDesc->dwMipMapCount /* not right */ : 16;
        if (lpDDSurfaceDesc && (lpDDSurfaceDesc->dwFlags & DDSD_ZBUFFERBITDEPTH)) bpp = (int)*(DWORD*)((char*)lpDDSurfaceDesc + offsetof(DDSURFACEDESC2, dwRefreshRate) /* wrong field */);
        bpp = 16;
    } else {
        if (lpDDSurfaceDesc && (lpDDSurfaceDesc->dwFlags & DDSD_PIXELFORMAT)) bpp = lpDDSurfaceDesc->ddpfPixelFormat.dwRGBBitCount ? (int)lpDDSurfaceDesc->ddpfPixelFormat.dwRGBBitCount : 16;
    }
    const DDPIXELFORMAT* pf = (lpDDSurfaceDesc && (lpDDSurfaceDesc->dwFlags & DDSD_PIXELFORMAT)) ? &lpDDSurfaceDesc->ddpfPixelFormat : NULL;
    FakeSurface* s = make_surface(dd, w, h, bpp, caps, pf);
    s->texIface.lpVtbl = &g_texVtbl;
    if (caps & DDSCAPS_PRIMARYSURFACE) dd->primary = s;
    if (lplpDDSurface) *lplpDDSurface = &s->iface;

    /* if primary with backbuffer requested, create attached backbuffer */
    if ((caps & DDSCAPS_PRIMARYSURFACE) && lpDDSurfaceDesc && (lpDDSurfaceDesc->dwFlags & DDSD_BACKBUFFERCOUNT) && lpDDSurfaceDesc->dwBackBufferCount > 0) {
        FakeSurface* back = make_surface(dd, w, h, 16, DDSCAPS_BACKBUFFER, NULL);
        back->texIface.lpVtbl = &g_texVtbl;
        s->attached = back;
    }
    return 0;
}


HRESULT __stdcall DirectDrawCreate(GUID* lpGUID, LPDIRECTDRAW* lplpDD, IUnknown* pUnkOuter)
{
    (void)lpGUID; (void)pUnkOuter;
    static int inited = 0;
    if (!inited) {
        inited = 1;
        memset(&g_dd1Vtbl,0,sizeof(g_dd1Vtbl));
        fill_noop(&g_dd1Vtbl, sizeof(g_dd1Vtbl));
        g_dd1Vtbl.QueryInterface = (void*)dd_QueryInterface; g_dd1Vtbl.AddRef=(void*)dd_AddRef; g_dd1Vtbl.Release=(void*)dd_Release;
        g_dd1Vtbl.SetCooperativeLevel = (void*)dd_SetCooperativeLevel; g_dd1Vtbl.SetDisplayMode = (void*)dd_SetDisplayMode;
        g_dd1Vtbl.RestoreDisplayMode = (void*)dd_RestoreDisplayMode; g_dd1Vtbl.GetCaps = (void*)dd_GetCaps;
        g_dd1Vtbl.CreateSurface = (void*)dd_CreateSurface;
        memset(&g_ddVtbl,0,sizeof(g_ddVtbl));
        fill_noop(&g_ddVtbl, sizeof(g_ddVtbl));
        g_ddVtbl.QueryInterface = (void*)dd_QueryInterface; g_ddVtbl.AddRef=(void*)dd_AddRef; g_ddVtbl.Release=(void*)dd_Release;
        g_ddVtbl.SetCooperativeLevel = (void*)dd_SetCooperativeLevel; g_ddVtbl.SetDisplayMode = (void*)dd_SetDisplayMode;
        g_ddVtbl.RestoreDisplayMode = (void*)dd_RestoreDisplayMode; g_ddVtbl.GetCaps = (void*)dd_GetCaps;
        g_ddVtbl.EnumDisplayModes = (void*)dd_EnumDisplayModes; g_ddVtbl.GetAvailableVidMem = (void*)dd_GetAvailableVidMem;
        g_ddVtbl.GetDeviceIdentifier = (void*)dd_GetDeviceIdentifier; g_ddVtbl.CreateClipper = (void*)dd_CreateClipper;
        g_ddVtbl.CreatePalette = (void*)dd_CreatePalette; g_ddVtbl.CreateSurface = (void*)dd_CreateSurface;
        g_dd.iface.lpVtbl = &g_dd1Vtbl; g_dd.ref = 1;
        init_d3dvtbl(); g_dd.d3dIface.lpVtbl = &g_d3dVtbl;
    }
    if (lplpDD) *lplpDD = (LPDIRECTDRAW)&g_dd.iface;
    return DD_OK;
}

HRESULT __stdcall DirectDrawEnumerateA(LPDDENUMCALLBACKA lpCallback, LPVOID lpContext)
{
    if (lpCallback) {
        char desc[] = "Port Renderer";
        char name[] = "display";
        lpCallback(NULL, desc, name, lpContext);
    }
    return DD_OK;
}
