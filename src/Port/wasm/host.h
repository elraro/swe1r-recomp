/* Native side of the 64-bit port (cmake/WasmPort.cmake): the game is wasm32, translated to C by
 * wasm2c (swe1r.h, generated), and these files give it what it imports. A guest pointer is a
 * 32-bit offset into the instance's linear memory. */
#ifndef SWR_WASM_HOST_H
#define SWR_WASM_HOST_H

#include <stddef.h>
#include <stdint.h>

#include "swe1r.h"

#ifdef __cplusplus
extern "C" {
#endif

struct w2c_env {
    int unused;
};
struct w2c_wasi__snapshot__preview1 {
    int unused;
};

extern w2c_swe1r* swrhost_instance;

/* Guest address -> native pointer (NULL stays NULL). */
static inline void* swrhost_ptr(uint32_t addr)
{
    return addr ? (void*)(swrhost_instance->w2c_memory.data + addr) : NULL;
}

/* host_wasi.c */
void swrhost_wasi_init(int argc, char** argv);
/* proc_exit jumps back here: swrhost_run returns the exit code. */
int swrhost_run(void (*entry)(w2c_swe1r*));

#ifdef __cplusplus
}
#endif

#endif
