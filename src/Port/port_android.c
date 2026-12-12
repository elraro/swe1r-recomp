/* Android start-up shared by the 32-bit port (port_main.c) and the 64-bit wasm host
 * (wasm/host_main.c): orientation, logs, and finding the game data. */
#ifdef __ANDROID__
#include <SDL3/SDL.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

int port_android_setup(void);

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
 *    ("All files access" from Android 11; SetupActivity asks for it).
 * SetupActivity (Java) imports the game from its CD image into the first.
 * The log goes to the app's folder. Returns 0 when the game data is in neither place. */
int port_android_setup(void)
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
                 "Start the app again and choose the CD image of Star Wars Episode I: Racer "
                 "(PC): the game is copied from it into the app's folder,\n%s\n\n"
                 "Or copy the \"data\" folder and SWEP1RCR.EXE of an installed copy into\n%s\n"
                 "(with a file manager, over USB, or: adb push data SWEP1RCR.EXE %s/)\n"
                 "and allow the app to access all files.",
                 own, shared, shared);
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
