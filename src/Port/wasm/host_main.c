/* Entry point of the 64-bit port: sets up the platform, then runs the wasm32 game (wasm2c's C,
 * module "swe1r") until it exits. See cmake/WasmPort.cmake. */
#include "host.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#include "wasm-rt-exceptions.h"
#include "wasm-rt-impl.h"

#ifdef __ANDROID__
int port_android_setup(void); /* port_android.c */
#endif

/* patch_w2c.py: the game called function `index` of its table through a pointer of another type.
 * Reported once per function; the call goes ahead. */
void swrhost_indirect_type_mismatch(uint32_t index)
{
    static uint8_t seen[8192];
    if (index < sizeof(seen) * 8) {
        if (seen[index / 8] & (1u << (index % 8))) return;
        seen[index / 8] |= (uint8_t)(1u << (index % 8));
    }
    fprintf(stderr, "[port] indirect call to function %u with another type (called anyway)\n", index);
}

static struct w2c_env s_env;
static struct w2c_wasi__snapshot__preview1 s_wasi;
static w2c_swe1r s_instance;

typedef struct {
    int argc;
    char** argv;
    int result;
} RunArgs;

static void* run_game(void* arg)
{
    RunArgs* a = (RunArgs*)arg;
    wasm_rt_trap_t trap;

    wasm_rt_init();
    swrhost_wasi_init(a->argc, a->argv);
    wasm2c_swe1r_instantiate(&s_instance, &s_env, &s_wasi);
    swrhost_instance = &s_instance;
    /* a crash address minus this is the guest address */
    fprintf(stderr, "[port] guest memory at %p, %llu bytes\n", (void*)s_instance.w2c_memory.data,
            (unsigned long long)s_instance.w2c_memory.size);

    trap = wasm_rt_impl_try();
    if (trap == WASM_RT_TRAP_NONE) {
        a->result = swrhost_run(w2c_swe1r_0x5Fstart);
    } else {
        fprintf(stderr, "[port] the game stopped: wasm trap: %s\n", wasm_rt_strerror(trap));
        SDL_Log("swe1r: wasm trap: %s", wasm_rt_strerror(trap));
        a->result = 1;
    }
    fflush(stderr);
    return NULL;
}

int main(int argc, char** argv)
{
    RunArgs a = {argc, argv, 0};
    pthread_attr_t attr;
    pthread_t t;

#ifdef __ANDROID__
    if (!port_android_setup())
        return 1;
#endif
    fprintf(stderr, "[port] 64-bit host: running the game as wasm32 (wasm2c)\n");

    /* The translated game uses the native stack for its calls (its own stack lives in wasm
     * memory): give it a large one rather than relying on the caller's. */
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64u << 20);
    if (pthread_create(&t, &attr, run_game, &a) != 0) {
        fprintf(stderr, "[port] could not start the game thread; running it here\n");
        run_game(&a);
    } else {
        pthread_join(t, NULL);
    }
    pthread_attr_destroy(&attr);
    return a.result;
}
