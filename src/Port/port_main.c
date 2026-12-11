#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "globals.h"
#include "hook_mode.h"
#include "main.h"
#include "swr_data_addr.h"
#include "standalone.h"
#include "standalone_owned.h"
#include "Win95/Window.h"

#ifdef __ANDROID__
#include <SDL3/SDL.h>
/* Renames main to SDL_main, which SDL's Java activity calls from libmain.so. */
#include <SDL3/SDL_main.h>
#include <dirent.h>
#include <strings.h>
#include <unistd.h>
#endif

/* Generated hook table */
void hook_generated(FILE* hook_log);
extern FILE* hook_log;
extern FILE* standalone_log;

#define RETAIL_BASE 0x00400000u
#define RETAIL_TEXT_LO 0x00401000u
#define RETAIL_TEXT_HI 0x004ac000u

__attribute__((aligned(4096))) char swr_data_image[SWR_DATA_HI - SWR_DATA_LO];

extern const uint32_t standalone_data_relocs[];
extern const int standalone_data_reloc_count;
extern const uint32_t standalone_code_relocs[];
extern const int standalone_code_reloc_count;

static const StandaloneOwnedGlobal* owned_at(unsigned a)
{
    int lo = 0, hi = standalone_owned_global_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        const StandaloneOwnedGlobal* g = &standalone_owned_globals[mid];
        if (a < g->retail)
            hi = mid - 1;
        else if (a >= g->retail + g->size)
            lo = mid + 1;
        else
            return g;
    }
    return NULL;
}

void* swr_data_ptr(unsigned a)
{
    const StandaloneOwnedGlobal* g = owned_at(a);
    if (g)
        return (char*)g->ours + (a - g->retail);
    return SWR_IMAGE_PTR(a);
}

static int in_converted(unsigned a)
{
    const StandaloneOwnedGlobal* g = owned_at(a);
    return g && g->converted;
}

static void load_exe_into_image(const char* path)
{
    FILE* f = fopen(path, "rb");
    if (!f)
        return;
    unsigned char hdr[0x1000];
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
        fclose(f);
        return;
    }
    /* Minimal PE section copy: copy raw sections whose VA falls in data image. */
    uint32_t peoff = *(uint32_t*)(hdr + 0x3c);
    if (peoff > sizeof(hdr) - 0x100) { fclose(f); return; }
    /* re-read headers properly */
    fseek(f, 0, SEEK_SET);
    unsigned char* buf = (unsigned char*)malloc(1024 * 1024);
    if (!buf) { fclose(f); return; }
    /* read full file (small, ~2MB) */
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 16 * 1024 * 1024) { free(buf); fclose(f); return; }
    unsigned char* file = (unsigned char*)malloc((size_t)sz);
    if (!file) { free(buf); fclose(f); return; }
    if (fread(file, 1, (size_t)sz, f) != (size_t)sz) { free(file); free(buf); fclose(f); return; }
    fclose(f);

    uint32_t pe = *(uint32_t*)(file + 0x3c);
    if (pe + 0xf8 > (uint32_t)sz) { free(file); free(buf); return; }
    uint16_t nsec = *(uint16_t*)(file + pe + 0x06);
    uint16_t opthdr = *(uint16_t*)(file + pe + 0x14);
    uint32_t secbase = pe + 0x18 + opthdr;
    for (uint16_t i = 0; i < nsec; i++) {
        uint32_t sh = secbase + i * 40;
        if (sh + 40 > (uint32_t)sz) break;
        uint32_t va = *(uint32_t*)(file + sh + 12);
        uint32_t vsize = *(uint32_t*)(file + sh + 8);
        uint32_t rawsize = *(uint32_t*)(file + sh + 16);
        uint32_t rawptr = *(uint32_t*)(file + sh + 20);
        uint32_t copy = rawsize < vsize ? rawsize : vsize;
        if (!copy) continue;
        uint32_t start = RETAIL_BASE + va;
        uint32_t end = start + copy;
        /* copy bytes that fall inside data image */
        for (uint32_t a = start; a < end; a++) {
            if (a < SWR_DATA_LO || a >= SWR_DATA_HI) continue;
            uint32_t off = a - start;
            if (rawptr + off >= (uint32_t)sz) continue;
            if (in_converted(a)) continue; /* src/data owns it */
            swr_data_image[a - SWR_DATA_LO] = (char)file[rawptr + off];
        }
    }
    free(file);
    free(buf);
    fprintf(stderr, "[port] loaded data image from %s\n", path);
}

static void relocate_data_pointers(void)
{
    for (int i = 0; i < standalone_data_reloc_count; i++) {
        uint32_t a = standalone_data_relocs[i];
        if (a < SWR_DATA_LO || a + 4 > SWR_DATA_HI) continue;
        if (in_converted(a)) continue;
        uint32_t* slot = (uint32_t*)(swr_data_image + (a - SWR_DATA_LO));
        uint32_t v = *slot;
        if (v >= SWR_DATA_LO && v < SWR_DATA_HI) {
            *slot = (uint32_t)(uintptr_t)swr_data_ptr(v);
        }
    }
}

static void relocate_code_pointers_in_range(uint8_t* p, uint32_t size, uint32_t retail_base_addr)
{
    /* scan dwords for retail code pointers and replace with our bodies */
    for (uint32_t off = 0; off + 4 <= size; off += 4) {
        uint32_t v = *(uint32_t*)(p + off);
        if (v >= RETAIL_TEXT_LO && v < RETAIL_TEXT_HI) {
            uint32_t body = standalone_body_of(v);
            if (body) {
                *(uint32_t*)(p + off) = body;
            }
        }
    }
    (void)retail_base_addr;
}

static uint32_t port_retail_of_native_ptr(uintptr_t native)
{
    uintptr_t base = (uintptr_t)swr_data_image;
    uintptr_t end = base + (uintptr_t)(SWR_DATA_HI - SWR_DATA_LO);
    if (native >= base && native < end)
        return (uint32_t)(SWR_DATA_LO + (native - base));
    /* owned globals */
    for (int i = 0; i < standalone_owned_global_count; i++) {
        const StandaloneOwnedGlobal* g = &standalone_owned_globals[i];
        uintptr_t ob = (uintptr_t)g->ours;
        if (!ob || !g->size) continue;
        if (native >= ob && native < ob + g->size)
            return (uint32_t)(g->retail + (native - ob));
    }
    return 0;
}

static int port_pe_va_to_file_offset(const unsigned char* file, size_t sz, uint32_t va, uint32_t* out_off)
{
    if (sz < 0x40) return 0;
    uint32_t pe = *(const uint32_t*)(file + 0x3c);
    if (pe + 0xf8 > sz) return 0;
    uint16_t nsec = *(const uint16_t*)(file + pe + 0x06);
    uint16_t opthdr = *(const uint16_t*)(file + pe + 0x14);
    uint32_t image_base = *(const uint32_t*)(file + pe + 0x34);
    uint32_t rva = (va >= image_base) ? (va - image_base) : va;
    uint32_t secbase = pe + 0x18 + (uint32_t)opthdr;
    for (uint16_t i = 0; i < nsec; i++) {
        uint32_t sh = secbase + (uint32_t)i * 40u;
        if (sh + 40 > sz) break;
        uint32_t sec_va = *(const uint32_t*)(file + sh + 12);
        uint32_t sec_vsize = *(const uint32_t*)(file + sh + 8);
        uint32_t sec_rawsz = *(const uint32_t*)(file + sh + 16);
        uint32_t sec_rawptr = *(const uint32_t*)(file + sh + 20);
        uint32_t span = sec_rawsz < sec_vsize ? sec_rawsz : sec_vsize;
        if (rva >= sec_va && rva < sec_va + span) {
            uint32_t off = sec_rawptr + (rva - sec_va);
            if (off < sz) { *out_off = off; return 1; }
        }
    }
    return 0;
}

static unsigned char* port_load_exe_file(size_t* out_sz)
{
    const char* env = getenv("SWR_EXE");
    const char* names[] = { env && env[0] ? env : NULL, "SWEP1RCR.EXE", "swep1rcr.exe", NULL };
    for (int i = 0; names[i]; i++) {
        FILE* f = fopen(names[i], "rb");
        long sz;
        unsigned char* buf;
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (sz <= 0 || sz > 32 * 1024 * 1024) { fclose(f); continue; }
        buf = (unsigned char*)malloc((size_t)sz);
        if (!buf) { fclose(f); continue; }
        if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); continue; }
        fclose(f);
        *out_sz = (size_t)sz;
        return buf;
    }
    *out_sz = 0;
    return NULL;
}

static void port_unrelocate_font_glyph_uvs(void)
{
    /* Fix false-positive data relocs in font glyph UV dwords.
     * gen_data_relocs treats any dword in data range as a pointer; glyph UV
     * pairs (u,v) can accidentally form such a value and get "relocated". */
    static const uint32_t font_base = 0x004bf7e0u; /* swrText_fonts[5] */
    uintptr_t img_base = (uintptr_t)swr_data_image;
    uintptr_t img_end = img_base + (uintptr_t)(SWR_DATA_HI - SWR_DATA_LO);
    size_t exe_sz = 0;
    unsigned char* exe = port_load_exe_file(&exe_sz);
    int f, gi;

    for (f = 0; f < 5; f++) {
        uint32_t fretail = font_base + (uint32_t)f * 0x68u;
        uint8_t* font = (uint8_t*)SWR_GLOBAL_PTR(fretail);
        uint8_t firstChar = *(uint8_t*)(font + 0x5a);
        uint8_t lastChar = *(uint8_t*)(font + 0x5b);
        uint32_t glyphs_ptr = *(uint32_t*)(font + 0x5c); /* may be retail VA or native ptr */
        uint32_t nGlyphs = (lastChar >= firstChar) ? (uint32_t)(lastChar - firstChar + 1) : 0;
        uint8_t* tbl = NULL;
        uint32_t tbl_retail = 0;

        if (!glyphs_ptr || !nGlyphs) continue;

        if (glyphs_ptr >= SWR_DATA_LO && glyphs_ptr < SWR_DATA_HI) {
            tbl_retail = glyphs_ptr;
            tbl = (uint8_t*)swr_data_ptr(glyphs_ptr);
        } else {
            uintptr_t np = (uintptr_t)glyphs_ptr;
            tbl = (uint8_t*)np;
            /* reverse native pointer to retail VA */
            if (np >= img_base && np < img_end)
                tbl_retail = (uint32_t)(SWR_DATA_LO + (np - img_base));
            else {
                for (int i = 0; i < standalone_owned_global_count; i++) {
                    const StandaloneOwnedGlobal* g = &standalone_owned_globals[i];
                    uintptr_t ob = (uintptr_t)g->ours;
                    if (!ob || !g->size) continue;
                    if (np >= ob && np < ob + g->size) { tbl_retail = (uint32_t)(g->retail + (np - ob)); break; }
                }
            }
        }

        for (gi = 0; gi < (int)nGlyphs; gi++) {
            uint16_t* g = (uint16_t*)(tbl + gi * 0x10);
            uint16_t u = g[4];
            uint16_t v = g[5];
            if (u == 0xFFFF && v == 0xFFFF) continue; /* intentional sentinel */
            if (u > 512 || v > 512) {
                uint32_t dword = ((uint32_t)v << 16) | (uint32_t)u;
                uint32_t retail = port_retail_of_native_ptr((uintptr_t)dword);
                if (retail) {
                    g[4] = (uint16_t)(retail & 0xFFFFu);
                    g[5] = (uint16_t)((retail >> 16) & 0xFFFFu);
                } else if (exe && tbl_retail) {
                    /* Fallback: read original UVs from EXE */
                    uint32_t glyph_retail = tbl_retail + (uint32_t)gi * 0x10u;
                    uint32_t off_u = 0, off_v = 0;
                    if (port_pe_va_to_file_offset(exe, exe_sz, glyph_retail + 8u, &off_u) && off_u + 2 <= exe_sz &&
                        port_pe_va_to_file_offset(exe, exe_sz, glyph_retail + 10u, &off_v) && off_v + 2 <= exe_sz) {
                        g[4] = *(const uint16_t*)(exe + off_u);
                        g[5] = *(const uint16_t*)(exe + off_v);
                    }
                }
            }
        }
    }

    if (exe) free(exe);
}

static void relocate_code_pointers(void)
{
    /* image */
    relocate_code_pointers_in_range((uint8_t*)swr_data_image, (uint32_t)(SWR_DATA_HI - SWR_DATA_LO), SWR_DATA_LO);
    /* owned globals */
    for (int i = 0; i < standalone_owned_global_count; i++) {
        StandaloneOwnedGlobal* g = &standalone_owned_globals[i];
        if (!g->ours || !g->size) continue;
        relocate_code_pointers_in_range((unsigned char*)g->ours, g->size, g->retail);
    }
}

static char* find_exe_path(int argc, char** argv)
{
    const char* env = getenv("SWR_EXE");
    if (env && env[0]) return strdup(env);
    /* common names in cwd */
    const char* names[] = {"SWEP1RCR.EXE", "swep1rcr.exe", "SWEP1RCR.EXE.exe", NULL};
    for (int i = 0; names[i]; i++) {
        FILE* f = fopen(names[i], "rb");
        if (f) { fclose(f); return strdup(names[i]); }
    }
    (void)argc; (void)argv;
    return NULL;
}

#include "Port/smush/smush_port.h"

static int stub_SmushStartup(void* hwnd, int unk) { (void)hwnd; (void)unk; return 0; }
static void stub_SmushSetVolume(int volume) { (void)volume; }
static int stub_SmushPlay(const char* file, int flags, int a,int b,int c,int w,int h,int g,int i2, void* cb, int j,int k,int l) {
    (void)flags;(void)a;(void)b;(void)c;(void)w;(void)h;(void)g;(void)i2;(void)j;(void)k;(void)l;
    fprintf(stderr, "[port] SmushPlay: %s\n", file ? file : "(null)");
    if (!file || !file[0]) return 1;
    typedef int (*SmushCb)(const SmushImagePort*);
    return port_smush_play(file, (SmushCb)cb);
}
static void stub_SmushShutdown(void) { }

static void patch_smush_iat(void)
{
    struct { unsigned addr; void* fn; } patches[] = {
        { 0x004ac1c8u, (void*)stub_SmushStartup },
        { 0x004ac1bcu, (void*)stub_SmushSetVolume },
        { 0x004ac1c0u, (void*)stub_SmushPlay },
        { 0x004ac1c4u, (void*)stub_SmushShutdown },
    };
    for (int i = 0; i < 4; i++) {
        void* p = swr_data_ptr(patches[i].addr);
        if (p) *(void**)p = patches[i].fn;
    }
}

#ifdef __ANDROID__
/* Holds the directory entry named `name` (any case) in `dir`, written into out. */
static int port_android_find_entry(const char* dir, const char* name, char* out, size_t out_size)
{
    DIR* d = opendir(dir);
    struct dirent* e;
    int found = 0;
    if (!d) return 0;
    while ((e = readdir(d)) != NULL) {
        if (strcasecmp(e->d_name, name) == 0) {
            snprintf(out, out_size, "%s", e->d_name);
            found = 1;
            break;
        }
    }
    closedir(d);
    return found;
}

/* A game directory: holds data/ and SWEP1RCR.EXE (any case; shared storage ignores case). */
static int port_android_has_game(const char* dir, char* exe, size_t exe_size)
{
    char entry[256];
    return port_android_find_entry(dir, "data", entry, sizeof(entry)) &&
           port_android_find_entry(dir, "SWEP1RCR.EXE", exe, exe_size);
}

/* The game reads its data from the working directory. On Android that is either
 *  - the app's own folder on shared storage, /storage/emulated/0/Android/data/<package>/files,
 *    which needs no permission (but which file managers and adb often cannot write), or
 *  - /storage/emulated/0/SWE1R, which anything can write, read with the storage permission
 *    ("All files access" from Android 11; RacerActivity asks for it).
 * The log goes to the app's folder. Returns 0 when the game data is in neither place. */
static int port_android_setup(void)
{
    const char* own;
    const char* dir = NULL;
    char shared[512];
    char exe[256];

    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    /* The back button arrives as a key (mapped to Escape) instead of closing the activity. */
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");

    own = SDL_GetAndroidExternalStoragePath();
    if (!own || chdir(own) != 0) {
        SDL_Log("swe1r: no external storage directory (%s)", SDL_GetError());
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Episode I Racer",
                                 "The app's storage folder is not available.", NULL);
        return 0;
    }

    /* stderr goes nowhere on Android: keep the port's log in the app's folder. */
    if (freopen("swe1r.log", "w", stderr))
        setvbuf(stderr, NULL, _IONBF, 0);
    if (freopen("swe1r_stdout.log", "w", stdout))
        setvbuf(stdout, NULL, _IOLBF, 0);

    snprintf(shared, sizeof(shared), "/storage/emulated/0/SWE1R");
    if (port_android_has_game(own, exe, sizeof(exe)))
        dir = own;
    else if (port_android_has_game(shared, exe, sizeof(exe)))
        dir = shared;

    if (!dir || chdir(dir) != 0) {
        char msg[1400];
        snprintf(msg, sizeof(msg),
                 "Game data not found.\n\n"
                 "Copy the \"data\" folder and SWEP1RCR.EXE from an installed copy of "
                 "Star Wars Episode I: Racer (PC) into a folder named SWE1R on the device's "
                 "storage:\n\n%s\n\n"
                 "(with a file manager, over USB, or: adb push data SWEP1RCR.EXE %s/)\n"
                 "and allow the app to access files when asked. Then start it again.\n\n"
                 "The app's own folder works too, without the permission:\n%s",
                 shared, shared, own);
        fprintf(stderr, "[port] android: %s\n", msg);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Episode I Racer", msg, NULL);
        return 0;
    }
    SDL_Log("swe1r: game directory %s (log: %s/swe1r.log)", dir, own);
    fprintf(stderr, "[port] android: game directory %s\n", dir);
    /* The EXE provides the retail data bytes src/data does not hold (load_exe_into_image). */
    setenv("SWR_EXE", exe, 0);
    return 1;
}
#endif

int main(int argc, char** argv)
{
#ifdef __ANDROID__
    if (!port_android_setup())
        return 1;
#endif
    standalone_log = stderr;
    hook_log = stderr;

    char* exe = find_exe_path(argc, argv);
    if (exe) {
        load_exe_into_image(exe);
        free(exe);
    } else {
        fprintf(stderr, "[port] SWEP1RCR.EXE not found in cwd; continuing with src/data + zeroed image (set SWR_EXE=...)\n");
    }

    hook_generated(hook_log);
    relocate_data_pointers();
    port_unrelocate_font_glyph_uvs();
    relocate_code_pointers();
    patch_smush_iat();

    /* Port init: disable CD check before Window_Main uses it. */
    Window_bCDCheckEnabled = 0;

    /* Call the original game entry. */
    return WinMain((HINSTANCE)0x400000, (HINSTANCE)0, (PSTR)"", 1);
}

int __stdcall WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, PSTR pCmdLine, int nCmdShow)
{
    Window_Main(hInstance, hPrevInstance, pCmdLine, nCmdShow, "Episode I Racer: Community Edition");
    return 0;
}
